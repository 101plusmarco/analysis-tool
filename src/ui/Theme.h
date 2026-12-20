#pragma once

#include <imgui.h>
#include <implot.h>

#include <cstdint>
#include <string>
#include <vector>

namespace fiskal::ui {

struct ThemePalette {
    // Obsidian Quant Lab color system
    static constexpr ImVec4 CanvasBg       = ImVec4(0.047f, 0.059f, 0.078f, 1.00f); // #0C0F14
    static constexpr ImVec4 CardBg         = ImVec4(0.075f, 0.090f, 0.125f, 1.00f); // #131720
    static constexpr ImVec4 CardElevated   = ImVec4(0.098f, 0.118f, 0.165f, 1.00f); // #191E2A
    static constexpr ImVec4 PlotBg         = ImVec4(0.059f, 0.075f, 0.106f, 1.00f); // #0F131B
    static constexpr ImVec4 Hairline       = ImVec4(0.110f, 0.133f, 0.180f, 1.00f); // #1C222E
    static constexpr ImVec4 HairlineBright = ImVec4(0.165f, 0.204f, 0.275f, 1.00f); // #2A3446

    static constexpr ImVec4 Cobalt         = ImVec4(0.310f, 0.549f, 1.000f, 1.00f); // #4F8CFF
    static constexpr ImVec4 CobaltSoft     = ImVec4(0.310f, 0.549f, 1.000f, 0.18f);
    static constexpr ImVec4 Amber          = ImVec4(0.961f, 0.651f, 0.137f, 1.00f); // #F5A623
    static constexpr ImVec4 MintTeal       = ImVec4(0.176f, 0.831f, 0.749f, 1.00f); // #2DD4BF
    static constexpr ImVec4 Violet         = ImVec4(0.655f, 0.545f, 0.980f, 1.00f); // #A78BFA
    static constexpr ImVec4 CoralRose      = ImVec4(0.957f, 0.247f, 0.369f, 1.00f); // #F43F5E

    static constexpr ImVec4 TextPrimary    = ImVec4(0.902f, 0.929f, 0.969f, 1.00f); // #E6EDF7
    static constexpr ImVec4 TextSecondary  = ImVec4(0.541f, 0.588f, 0.667f, 1.00f); // #8A96AA
    static constexpr ImVec4 TextMuted      = ImVec4(0.361f, 0.404f, 0.490f, 1.00f); // #5C677D
};

struct Fonts {
    ImFont* ui_regular = nullptr;
    ImFont* ui_heading = nullptr;
    ImFont* mono_regular = nullptr;
    ImFont* mono_kpi = nullptr;
};

Fonts& appFonts();
float uiScale() noexcept;
float dp(float logical_px) noexcept;

void loadObsidianFonts();
void applyObsidianTheme(float scale = 1.0f);

// Restrained institutional UI primitives
void notifyPlotsDataChanged() noexcept;
uint64_t plotsDataEpoch() noexcept;
bool beginInteractivePlot(const char* title_id,
                          const ImVec2& size = ImVec2(-1.0f, 0.0f),
                          ImPlotFlags flags = 0,
                          bool fit_y = true);

// Shared ImPlot axis & financial table formatters
int formatAxisCompact(double value, char* buff, int size, void* user_data);
std::string formatFinancialNumber(double value, double magnitude_ref = -1.0);

struct HoverSeries {
    const char* label = "";
    const double* ys = nullptr;
    size_t count = 0;
    ImVec4 color = ThemePalette::Cobalt;
    const char* prefix = "";
    const char* suffix = "";
    int precision = -1; // < 0 uses adaptive formatFinancialNumber; >= 0 uses fixed decimals
    const double* xs = nullptr; // optional per-series X array (defaults to shared_xs)
};

void drawPlotDotAt(double x, double y, const ImVec4& color);
void drawPlotHoverDots(const double* shared_xs,
                       size_t shared_count,
                       const std::vector<HoverSeries>& series,
                       bool x_is_date = false,
                       const char* x_label_prefix = nullptr,
                       const char* x_suffix = "",
                       int x_precision = 2,
                       const std::vector<const char*>* x_category_labels = nullptr);

void drawSectionHeader(const char* title, const char* right_hint = nullptr);
void drawPillBadge(const char* text, const ImVec4& accent_color);
void drawKpiCard(const char* id,
                 const char* label,
                 const std::string& value,
                 const std::string& subtext,
                 const ImVec4& accent_color,
                 float width,
                 float height = 0.0f);

} // namespace fiskal::ui
