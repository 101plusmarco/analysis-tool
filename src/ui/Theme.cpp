#include "ui/Theme.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <vector>

namespace fiskal::ui {

namespace {

Fonts g_fonts;
float g_ui_scale = 1.0f;
bool g_colormap_initialized = false;
ImPlotColormap g_quant_colormap = 0;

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
    st.ChildRounding = 6.0f;
    st.FrameRounding = 4.0f;
    st.PopupRounding = 6.0f;
    st.ScrollbarRounding = 4.0f;
    st.GrabRounding = 4.0f;
    st.TabRounding = 4.0f;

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
        const float hint_w = ImGui::CalcTextSize(right_hint).x;
        const float avail = ImGui::GetContentRegionAvail().x;
        ImGui::SameLine(std::max(ImGui::GetCursorPosX() + dp(8.0f), ImGui::GetCursorPosX() + avail - hint_w));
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
    const float rad = dp(3.0f);

    dl->AddRectFilled(pos, end, bg, rad);
    dl->AddRect(pos, end, border, rad, 0, 1.0f);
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

        // Step down from mono_kpi to mono_regular when KPI value is wider than the card
        ImFont* val_font = appFonts().mono_kpi;
        if (val_font) {
            ImGui::PushFont(val_font);
            const float val_w = ImGui::CalcTextSize(value.c_str()).x;
            ImGui::PopFont();
            if (val_w > inner_w && appFonts().mono_regular) {
                val_font = appFonts().mono_regular;
            }
        }
        if (val_font) ImGui::PushFont(val_font);
        ImGui::PushStyleColor(ImGuiCol_Text, accent_color);
        ImGui::TextUnformatted(value.c_str());
        ImGui::PopStyleColor();
        if (val_font) ImGui::PopFont();

        if (!subtext.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextMuted);
            ImGui::TextUnformatted(subtext.c_str());
            ImGui::PopStyleColor();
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
