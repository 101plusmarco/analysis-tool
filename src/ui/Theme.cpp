#include "ui/Theme.h"

#include "data/Dataset.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <unordered_map>
#include <vector>

namespace fiskal::ui {

namespace {

Fonts g_fonts;
float g_ui_scale = 1.0f;
bool g_colormap_initialized = false;
ImPlotColormap g_quant_colormap = 0;
uint64_t g_plot_fit_epoch = 1;
std::unordered_map<ImGuiID, uint64_t> g_plot_seen_epoch;

std::string findFirstExistingFont(const std::vector<std::string>& candidates) {
    for (const auto& path : candidates) {
        if (std::filesystem::exists(path)) {
            return path;
        }
    }
    return {};
}

} // namespace

Fonts& appFonts() {
    return g_fonts;
}

float uiScale() noexcept {
    return g_ui_scale;
}

float dp(float logical_px) noexcept {
    return std::round(logical_px * g_ui_scale);
}

void notifyPlotsDataChanged() noexcept {
    ++g_plot_fit_epoch;
}

uint64_t plotsDataEpoch() noexcept {
    return g_plot_fit_epoch;
}

int formatAxisCompact(double value, char* buff, int size, void* /*user_data*/) {
    if (!buff || size <= 0) return 0;
    if (!std::isfinite(value)) return std::snprintf(buff, static_cast<size_t>(size), "N/A");
    const double av = std::abs(value);
    if (av < 1e-12) return std::snprintf(buff, static_cast<size_t>(size), "0");

    auto fmtScaled = [&](double scaled, const char* suffix) {
        const double as = std::abs(scaled);
        int prec = (as >= 100.0) ? 0 : (as >= 10.0 ? 1 : 2);
        char tmp[64];
        std::snprintf(tmp, sizeof(tmp), "%.*f", prec, scaled);
        // Trim redundant trailing zeros after decimal point (e.g. 2.00M -> 2.0M or 2M)
        if (prec > 0) {
            std::string s(tmp);
            const size_t dot = s.find('.');
            if (dot != std::string::npos) {
                while (s.size() > dot + 2 && s.back() == '0') s.pop_back();
                if (s.size() == dot + 2 && s.back() == '0' && as >= 10.0) s.erase(dot);
            }
            return std::snprintf(buff, static_cast<size_t>(size), "%s%s", s.c_str(), suffix);
        }
        return std::snprintf(buff, static_cast<size_t>(size), "%s%s", tmp, suffix);
    };

    if (av >= 1e12) return fmtScaled(value / 1e12, "T");
    if (av >= 1e9)  return fmtScaled(value / 1e9,  "B");
    if (av >= 1e6)  return fmtScaled(value / 1e6,  "M");
    if (av >= 1e4)  return fmtScaled(value / 1e3,  "K");
    if (av >= 1e3)  return fmtScaled(value / 1e3,  "K");
    if (av >= 100.0) return std::snprintf(buff, static_cast<size_t>(size), "%.0f", value);
    if (av >= 1.0)   return std::snprintf(buff, static_cast<size_t>(size), "%.2f", value);
    if (av >= 0.01)  return std::snprintf(buff, static_cast<size_t>(size), "%.3f", value);
    if (av >= 1e-3)  return std::snprintf(buff, static_cast<size_t>(size), "%.4f", value);
    return std::snprintf(buff, static_cast<size_t>(size), "%.2g", value);
}

std::string formatFinancialNumber(double value, double magnitude_ref) {
    if (!std::isfinite(value)) return "N/A";
    const double ref = (magnitude_ref > 0.0 && std::isfinite(magnitude_ref)) ? magnitude_ref : std::abs(value);
    const int prec = (ref >= 100.0) ? 2 : (ref >= 1.0 ? 3 : 4);

    char raw[96];
    std::snprintf(raw, sizeof(raw), "%.*f", prec, std::abs(value));
    std::string s(raw);

    const size_t dot = s.find('.');
    const std::string int_part = (dot == std::string::npos) ? s : s.substr(0, dot);
    const std::string frac_part = (dot == std::string::npos) ? std::string() : s.substr(dot);

    std::string grouped;
    grouped.reserve(int_part.size() + int_part.size() / 3 + frac_part.size() + 2);
    if (value < 0.0 && !(int_part == "0" && (frac_part.empty() || frac_part.find_first_not_of(".0") == std::string::npos))) {
        grouped.push_back('-');
    }
    const size_t len = int_part.size();
    for (size_t i = 0; i < len; ++i) {
        if (i > 0 && (len - i) % 3 == 0) grouped.push_back(',');
        grouped.push_back(int_part[i]);
    }
    grouped += frac_part;
    return grouped;
}

bool beginInteractivePlot(const char* title_id, const ImVec2& size, ImPlotFlags flags, bool fit_y) {
    const ImGuiID id = ImGui::GetID(title_id);
    auto& seen = g_plot_seen_epoch[id];
    if (seen != g_plot_fit_epoch) {
        if (fit_y) {
            ImPlot::SetNextAxesToFit();
        } else {
            ImPlot::SetNextAxisToFit(ImAxis_X1);
        }
        seen = g_plot_fit_epoch;
    }
    return ImPlot::BeginPlot(title_id, size, flags);
}

void drawPlotDotAt(double x, double y, const ImVec4& color) {
    if (!std::isfinite(x) || !std::isfinite(y)) return;
    ImDrawList* dl = ImPlot::GetPlotDrawList();
    const ImVec2 pt_px = ImPlot::PlotToPixels(ImPlotPoint(x, y));
    const ImU32 core = ImGui::ColorConvertFloat4ToU32(ImVec4(color.x, color.y, color.z, 1.0f));
    const ImU32 halo = ImGui::ColorConvertFloat4ToU32(ImVec4(color.x, color.y, color.z, 0.55f));
    ImPlot::PushPlotClipRect();
    dl->AddCircleFilled(pt_px, dp(4.2f), core);
    dl->AddCircle(pt_px, dp(6.5f), halo, 0, 1.5f);
    ImPlot::PopPlotClipRect();
}

void drawPlotHoverDots(const double* shared_xs,
                       size_t shared_count,
                       const std::vector<HoverSeries>& series,
                       bool x_is_date,
                       const char* x_label_prefix,
                       const char* x_suffix,
                       int x_precision,
                       const std::vector<const char*>* x_category_labels) {
    if (!ImPlot::IsPlotHovered() || series.empty()) return;

    const ImPlotPoint mp = ImPlot::GetPlotMousePos();
    if (!std::isfinite(mp.x)) return;

    struct SnapHit {
        const HoverSeries* s = nullptr;
        double x = 0.0;
        double y = 0.0;
        size_t idx = 0;
    };
    std::vector<SnapHit> hits;
    hits.reserve(series.size());

    auto findNearest = [&](const double* xs, const double* ys, size_t n, size_t& out_idx) -> bool {
        if (!ys || n == 0) return false;
        if (!xs) {
            const double clamped = std::clamp(std::round(mp.x), 0.0, static_cast<double>(n - 1));
            const size_t i = static_cast<size_t>(clamped);
            if (std::isfinite(ys[i])) {
                out_idx = i;
                return true;
            }
            return false;
        }
        // Binary search when large & monotonic ascending; linear scan otherwise
        if (n > 64 && std::isfinite(xs[0]) && std::isfinite(xs[n - 1]) && xs[0] <= xs[n - 1]) {
            const double* it = std::lower_bound(xs, xs + n, mp.x);
            size_t idx = (it == xs + n) ? (n - 1) : static_cast<size_t>(it - xs);
            if (idx > 0 && std::abs(xs[idx - 1] - mp.x) < std::abs(xs[idx] - mp.x)) --idx;
            if (std::isfinite(xs[idx]) && std::isfinite(ys[idx])) {
                out_idx = idx;
                return true;
            }
            // Fallback local search around idx for nearest finite point
            for (size_t off = 1; off <= 8; ++off) {
                if (idx >= off && std::isfinite(xs[idx - off]) && std::isfinite(ys[idx - off])) {
                    out_idx = idx - off;
                    return true;
                }
                if (idx + off < n && std::isfinite(xs[idx + off]) && std::isfinite(ys[idx + off])) {
                    out_idx = idx + off;
                    return true;
                }
            }
            return false;
        }

        double best_d = std::numeric_limits<double>::infinity();
        bool found = false;
        for (size_t i = 0; i < n; ++i) {
            if (!std::isfinite(xs[i]) || !std::isfinite(ys[i])) continue;
            const double d = std::abs(xs[i] - mp.x);
            if (d < best_d) {
                best_d = d;
                out_idx = i;
                found = true;
            }
        }
        return found;
    };

    for (const auto& s : series) {
        const double* xs = s.xs ? s.xs : shared_xs;
        const size_t n = (s.count > 0) ? s.count : shared_count;
        size_t idx = 0;
        if (findNearest(xs, s.ys, n, idx)) {
            const double hx = xs ? xs[idx] : static_cast<double>(idx);
            const double hy = s.ys[idx];
            drawPlotDotAt(hx, hy, s.color);
            hits.push_back(SnapHit{&s, hx, hy, idx});
        }
    }

    if (hits.empty()) return;

    if (ImGui::BeginTooltip()) {
        if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
        const double hx = hits.front().x;
        const size_t hidx = hits.front().idx;

        std::string hdr;
        if (x_category_labels && hidx < x_category_labels->size() && (*x_category_labels)[hidx] != nullptr) {
            hdr = (*x_category_labels)[hidx];
        } else if (x_is_date) {
            hdr = data::formatUtcDate(hx);
        } else {
            char xbuf[64];
            if (x_precision <= 0) std::snprintf(xbuf, sizeof(xbuf), "%.0f", hx);
            else std::snprintf(xbuf, sizeof(xbuf), "%.*f", x_precision, hx);
            if (x_label_prefix && x_label_prefix[0] != '\0') {
                hdr = std::string(x_label_prefix) + " " + xbuf + (x_suffix ? x_suffix : "");
            } else {
                hdr = std::string(xbuf) + (x_suffix ? x_suffix : "");
            }
        }

        ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextPrimary);
        ImGui::TextUnformatted(hdr.c_str());
        ImGui::PopStyleColor();
        ImGui::Separator();

        for (const auto& hit : hits) {
            const auto& s = *hit.s;
            std::string val_str;
            if (s.precision >= 0) {
                char vbuf[64];
                if (std::isfinite(hit.y) && hit.y != 0.0 && std::abs(hit.y) < 1e-3 && s.precision >= 3) {
                    std::snprintf(vbuf, sizeof(vbuf), "%.4g", hit.y);
                } else {
                    std::snprintf(vbuf, sizeof(vbuf), "%.*f", s.precision, hit.y);
                }
                val_str = vbuf;
            } else {
                val_str = formatFinancialNumber(hit.y);
            }
            ImGui::PushStyleColor(ImGuiCol_Text, s.color);
            ImGui::Text("%s: %s%s%s", s.label, s.prefix ? s.prefix : "", val_str.c_str(), s.suffix ? s.suffix : "");
            ImGui::PopStyleColor();
        }
        if (appFonts().mono_regular) ImGui::PopFont();
        ImGui::EndTooltip();
    }
}

void loadObsidianFonts() {
    ImGuiIO& io = ImGui::GetIO();
    io.Fonts->Clear();

    const std::string ui_font_path = findFirstExistingFont({
        "C:/Windows/Fonts/segoeui.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"
    });

    const std::string mono_font_path = findFirstExistingFont({
        "C:/Windows/Fonts/consola.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf"
    });

    ImFontConfig cfg;
    cfg.OversampleH = 2;
    cfg.OversampleV = 2;
    cfg.PixelSnapH = true;

    if (!ui_font_path.empty()) {
        g_fonts.ui_regular = io.Fonts->AddFontFromFileTTF(ui_font_path.c_str(), 13.5f, &cfg);
        g_fonts.ui_heading = io.Fonts->AddFontFromFileTTF(ui_font_path.c_str(), 15.5f, &cfg);
    }
    if (!g_fonts.ui_regular) {
        g_fonts.ui_regular = io.Fonts->AddFontDefault();
        g_fonts.ui_heading = g_fonts.ui_regular;
    }

    if (!mono_font_path.empty()) {
        g_fonts.mono_regular = io.Fonts->AddFontFromFileTTF(mono_font_path.c_str(), 12.5f, &cfg);
        g_fonts.mono_kpi = io.Fonts->AddFontFromFileTTF(mono_font_path.c_str(), 16.5f, &cfg);
    }
    if (!g_fonts.mono_regular) {
        g_fonts.mono_regular = g_fonts.ui_regular;
        g_fonts.mono_kpi = g_fonts.ui_heading;
    }
}

void applyObsidianTheme(float scale) {
    g_ui_scale = std::clamp(scale, 0.75f, 3.0f);

    // Reset style cleanly before applying base 1.0x metrics + ScaleAllSizes so
    // live DPI / zoom changes never compound padding or spacing.
    ImGuiStyle& st = ImGui::GetStyle();
    st = ImGuiStyle();
    st.WindowPadding = ImVec2(10.0f, 8.0f);
    st.FramePadding = ImVec2(7.0f, 4.0f);
    st.CellPadding = ImVec2(6.0f, 3.0f);
    st.ItemSpacing = ImVec2(6.0f, 5.0f);
    st.ItemInnerSpacing = ImVec2(5.0f, 3.0f);
    st.ScrollbarSize = 9.0f;
    st.GrabMinSize = 7.0f;

    st.WindowRounding = 0.0f;
    st.ChildRounding = 0.0f;
    st.FrameRounding = 0.0f;
    st.PopupRounding = 0.0f;
    st.ScrollbarRounding = 0.0f;
    st.GrabRounding = 0.0f;
    st.TabRounding = 0.0f;

    st.WindowBorderSize = 1.0f;
    st.ChildBorderSize = 1.0f;
    st.PopupBorderSize = 1.0f;
    st.FrameBorderSize = 1.0f;
    st.TabBorderSize = 0.0f;

    st.ScaleAllSizes(g_ui_scale);
    // Keep hairline borders crisp at 1px even on HiDPI screens
    st.WindowBorderSize = 1.0f;
    st.ChildBorderSize = 1.0f;
    st.PopupBorderSize = 1.0f;
    st.FrameBorderSize = 1.0f;
    st.FontScaleDpi = g_ui_scale;

    auto& c = st.Colors;
    c[ImGuiCol_Text]                 = ThemePalette::TextPrimary;
    c[ImGuiCol_TextDisabled]         = ThemePalette::TextMuted;
    c[ImGuiCol_WindowBg]             = ThemePalette::CanvasBg;
    c[ImGuiCol_ChildBg]              = ThemePalette::CardBg;
    c[ImGuiCol_PopupBg]              = ImVec4(0.086f, 0.106f, 0.145f, 0.98f);
    c[ImGuiCol_Border]               = ThemePalette::Hairline;
    c[ImGuiCol_BorderShadow]         = ImVec4(0, 0, 0, 0);

    c[ImGuiCol_FrameBg]              = ImVec4(0.059f, 0.075f, 0.106f, 1.00f);
    c[ImGuiCol_FrameBgHovered]       = ImVec4(0.110f, 0.137f, 0.192f, 1.00f);
    c[ImGuiCol_FrameBgActive]        = ImVec4(0.137f, 0.173f, 0.243f, 1.00f);

    c[ImGuiCol_TitleBg]              = ThemePalette::CanvasBg;
    c[ImGuiCol_TitleBgActive]        = ThemePalette::CardBg;
    c[ImGuiCol_TitleBgCollapsed]     = ThemePalette::CanvasBg;
    c[ImGuiCol_MenuBarBg]            = ThemePalette::CardBg;

    c[ImGuiCol_ScrollbarBg]          = ThemePalette::CanvasBg;
    c[ImGuiCol_ScrollbarGrab]        = ImVec4(0.180f, 0.216f, 0.290f, 1.00f);
    c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.247f, 0.298f, 0.396f, 1.00f);
    c[ImGuiCol_ScrollbarGrabActive]  = ThemePalette::Cobalt;

    c[ImGuiCol_CheckMark]            = ThemePalette::Cobalt;
    c[ImGuiCol_SliderGrab]           = ThemePalette::Cobalt;
    c[ImGuiCol_SliderGrabActive]     = ThemePalette::MintTeal;

    c[ImGuiCol_Button]               = ImVec4(0.106f, 0.133f, 0.184f, 1.00f);
    c[ImGuiCol_ButtonHovered]        = ImVec4(0.145f, 0.184f, 0.255f, 1.00f);
    c[ImGuiCol_ButtonActive]         = ImVec4(0.188f, 0.243f, 0.341f, 1.00f);

    c[ImGuiCol_Header]               = ImVec4(0.118f, 0.149f, 0.208f, 1.00f);
    c[ImGuiCol_HeaderHovered]        = ImVec4(0.165f, 0.216f, 0.306f, 1.00f);
    c[ImGuiCol_HeaderActive]         = ImVec4(0.204f, 0.278f, 0.408f, 1.00f);

    c[ImGuiCol_Separator]            = ThemePalette::Hairline;
    c[ImGuiCol_SeparatorHovered]     = ThemePalette::Cobalt;
    c[ImGuiCol_SeparatorActive]      = ThemePalette::Cobalt;

    c[ImGuiCol_Tab]                  = ThemePalette::CardBg;
    c[ImGuiCol_TabHovered]           = ThemePalette::CardElevated;
    c[ImGuiCol_TabSelected]          = ImVec4(0.141f, 0.216f, 0.345f, 1.00f);
    c[ImGuiCol_TabSelectedOverline]  = ThemePalette::Cobalt;

    c[ImGuiCol_TableHeaderBg]        = ImVec4(0.094f, 0.114f, 0.157f, 1.00f);
    c[ImGuiCol_TableBorderStrong]    = ThemePalette::HairlineBright;
    c[ImGuiCol_TableBorderLight]     = ThemePalette::Hairline;
    c[ImGuiCol_TableRowBg]           = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);
    c[ImGuiCol_TableRowBgAlt]        = ImVec4(0.090f, 0.110f, 0.153f, 0.45f);

    c[ImGuiCol_PlotHistogram]        = ThemePalette::Cobalt;
    c[ImGuiCol_PlotLines]            = ThemePalette::Cobalt;
    c[ImGuiCol_TextSelectedBg]       = ThemePalette::CobaltSoft;

    // ImPlot styling (scaled cleanly with DPI)
    ImPlotStyle& ps = ImPlot::GetStyle();
    ps.PlotPadding = ImVec2(dp(10.0f), dp(10.0f));
    ps.LabelPadding = ImVec2(dp(6.0f), dp(6.0f));
    ps.LegendPadding = ImVec2(dp(8.0f), dp(6.0f));
    ps.LegendInnerPadding = ImVec2(dp(6.0f), dp(5.0f));
    ps.PlotBorderSize = 1.0f;
    ps.MinorAlpha = 0.15f;

    ps.Colors[ImPlotCol_FrameBg]       = ThemePalette::CardBg;
    ps.Colors[ImPlotCol_PlotBg]        = ThemePalette::PlotBg;
    ps.Colors[ImPlotCol_PlotBorder]    = ThemePalette::Hairline;
    ps.Colors[ImPlotCol_LegendBg]      = ImVec4(0.075f, 0.090f, 0.125f, 0.90f);
    ps.Colors[ImPlotCol_LegendBorder]  = ThemePalette::HairlineBright;
    ps.Colors[ImPlotCol_LegendText]    = ThemePalette::TextPrimary;
    ps.Colors[ImPlotCol_TitleText]     = ThemePalette::TextPrimary;
    ps.Colors[ImPlotCol_InlayText]     = ThemePalette::TextSecondary;
    ps.Colors[ImPlotCol_AxisText]      = ThemePalette::TextSecondary;
    ps.Colors[ImPlotCol_AxisGrid]      = ImVec4(0.145f, 0.180f, 0.251f, 0.65f);
    ps.Colors[ImPlotCol_AxisTick]      = ThemePalette::HairlineBright;
    ps.Colors[ImPlotCol_Crosshairs]    = ImVec4(0.490f, 0.650f, 1.000f, 0.55f);

    if (!g_colormap_initialized) {
        static const ImVec4 kQuantPalette[8] = {
            ThemePalette::Cobalt,
            ThemePalette::Amber,
            ThemePalette::MintTeal,
            ThemePalette::Violet,
            ThemePalette::CoralRose,
            ImVec4(0.220f, 0.741f, 0.973f, 1.00f), // Sky
            ImVec4(0.984f, 0.573f, 0.235f, 1.00f), // Warm Orange
            ImVec4(0.639f, 0.902f, 0.208f, 1.00f)  // Lime
        };
        g_quant_colormap = ImPlot::AddColormap("ObsidianQuant", kQuantPalette, 8);
        g_colormap_initialized = true;
    }
    ps.Colormap = g_quant_colormap;
}

void drawSectionHeader(const char* title, const char* right_hint) {
    ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextSecondary);
    ImGui::TextUnformatted(title);
    if (right_hint && right_hint[0] != '\0') {
        const float title_end_x = ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x + ImGui::GetScrollX();
        const float hint_w = ImGui::CalcTextSize(right_hint).x;
        const float right_edge = ImGui::GetWindowContentRegionMax().x;
        ImGui::SameLine(std::max(title_end_x + dp(8.0f), right_edge - hint_w));
        ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextMuted);
        ImGui::TextUnformatted(right_hint);
        ImGui::PopStyleColor();
    }
    ImGui::PopStyleColor();
    ImGui::Separator();
}

void drawPillBadge(const char* text, const ImVec4& accent_color) {
    const ImVec2 txt_sz = ImGui::CalcTextSize(text);
    const ImVec2 pad(dp(6.0f), dp(2.0f));
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const ImVec2 end(pos.x + txt_sz.x + pad.x * 2.0f, pos.y + txt_sz.y + pad.y * 2.0f);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImU32 bg = ImGui::ColorConvertFloat4ToU32(
        ImVec4(accent_color.x, accent_color.y, accent_color.z, 0.16f));
    const ImU32 border = ImGui::ColorConvertFloat4ToU32(
        ImVec4(accent_color.x, accent_color.y, accent_color.z, 0.45f));
    const ImU32 fg = ImGui::ColorConvertFloat4ToU32(accent_color);
    dl->AddRectFilled(pos, end, bg, 0.0f);
    dl->AddRect(pos, end, border, 0.0f, 0, 1.0f);
    dl->AddText(ImVec2(pos.x + pad.x, pos.y + pad.y), fg, text);
    ImGui::Dummy(ImVec2(end.x - pos.x, end.y - pos.y));
}

void drawKpiCard(const char* id,
                 const char* label,
                 const std::string& value,
                 const std::string& subtext,
                 const ImVec4& accent_color,
                 float width,
                 float height) {
    const float card_h = (height > 0.0f) ? height : dp(72.0f);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ThemePalette::CardBg);
    ImGui::PushStyleColor(ImGuiCol_Border, ThemePalette::Hairline);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(10.0f), dp(7.0f)));
    if (ImGui::BeginChild(id, ImVec2(width, card_h), ImGuiChildFlags_Borders,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
        // Subtle 2px top accent bar
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 p0 = ImGui::GetWindowPos();
        const ImVec2 sz = ImGui::GetWindowSize();
        dl->AddLine(ImVec2(p0.x + 1.0f, p0.y + 1.0f),
                    ImVec2(p0.x + sz.x - 1.0f, p0.y + 1.0f),
                    ImGui::ColorConvertFloat4ToU32(ImVec4(accent_color.x, accent_color.y, accent_color.z, 0.70f)),
                    std::max(2.0f, dp(2.0f)));

        const float inner_w = ImGui::GetContentRegionAvail().x;
        ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextSecondary);
        ImGui::TextUnformatted(label);
        ImGui::PopStyleColor();

        // Step down font size cleanly (mono_kpi -> mono_regular -> proportional scale) so long names never clip
        ImFont* val_font = appFonts().mono_kpi;
        float val_scale = 1.0f;
        if (val_font) {
            ImGui::PushFont(val_font);
            const float val_w = ImGui::CalcTextSize(value.c_str()).x;
            ImGui::PopFont();
            if (val_w > inner_w && appFonts().mono_regular) {
                val_font = appFonts().mono_regular;
                ImGui::PushFont(val_font);
                const float reg_w = ImGui::CalcTextSize(value.c_str()).x;
                ImGui::PopFont();
                if (reg_w > inner_w && reg_w > 1.0f) {
                    val_scale = std::clamp(inner_w / reg_w, 0.72f, 1.0f);
                }
            }
        }
        if (val_font) ImGui::PushFont(val_font);
        if (val_scale < 0.999f) ImGui::SetWindowFontScale(val_scale);
        ImGui::PushStyleColor(ImGuiCol_Text, accent_color);
        ImGui::TextUnformatted(value.c_str());
        ImGui::PopStyleColor();
        if (val_scale < 0.999f) ImGui::SetWindowFontScale(1.0f);
        if (val_font) ImGui::PopFont();

        if (!subtext.empty()) {
            const float sub_w = ImGui::CalcTextSize(subtext.c_str()).x;
            const float sub_scale = (sub_w > inner_w && sub_w > 1.0f) ? std::clamp(inner_w / sub_w, 0.78f, 1.0f) : 1.0f;
            if (sub_scale < 0.999f) ImGui::SetWindowFontScale(sub_scale);
            ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextMuted);
            ImGui::TextUnformatted(subtext.c_str());
            ImGui::PopStyleColor();
            if (sub_scale < 0.999f) ImGui::SetWindowFontScale(1.0f);
        }
    }
    ImGui::EndChild();
    if (ImGui::IsItemHovered() && (!value.empty() || !subtext.empty())) {
        ImGui::SetTooltip("%s\n%s%s%s", label, value.c_str(), subtext.empty() ? "" : "\n", subtext.c_str());
    }
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
}

} // namespace fiskal::ui
