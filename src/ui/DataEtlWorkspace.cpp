#include "ui/DataEtlWorkspace.h"

#include "ui/Theme.h"

#include <imgui.h>
#include <implot.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace fiskal::ui {

namespace {

std::string formatCompactValue(double v, bool is_percent, bool is_currency) {
    if (!std::isfinite(v)) return "N/A";
    char buf[64];
    if (is_percent) {
        std::snprintf(buf, sizeof(buf), "%.2f%%", v * 100.0);
        return buf;
    }
    const double av = std::abs(v);
    const char* sign = (v < 0.0) ? "-" : "";
    const char* cur = is_currency ? "$" : "";
    if (av >= 1e9) {
        std::snprintf(buf, sizeof(buf), "%s%s%.2fB", sign, cur, av / 1e9);
    } else if (av >= 1e6) {
        std::snprintf(buf, sizeof(buf), "%s%s%.2fM", sign, cur, av / 1e6);
    } else if (av >= 1e4) {
        std::snprintf(buf, sizeof(buf), "%s%s%.1fK", sign, cur, av / 1e3);
    } else if (av < 0.01 && av > 0.0) {
        std::snprintf(buf, sizeof(buf), "%s%s%.5f", sign, cur, av);
    } else {
        std::snprintf(buf, sizeof(buf), "%s%s%.3f", sign, cur, av);
    }
    return buf;
}

std::string formatFixed(double v, int prec = 4) {
    if (!std::isfinite(v)) return "N/A";
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.*f", prec, v);
    return buf;
}

void drawStatRow(const char* label, const std::string& value, const ImVec4* color = nullptr) {
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextSecondary);
    ImGui::TextUnformatted(label);
    ImGui::PopStyleColor();

    ImGui::TableSetColumnIndex(1);
    if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
    if (color) ImGui::PushStyleColor(ImGuiCol_Text, *color);
    const float w = ImGui::CalcTextSize(value.c_str()).x;
    const float avail = ImGui::GetContentRegionAvail().x;
    if (avail > w) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + avail - w);
    ImGui::TextUnformatted(value.c_str());
    if (color) ImGui::PopStyleColor();
    if (appFonts().mono_regular) ImGui::PopFont();
}

} // namespace

void drawDataEtlCenterWorkspace(AppState& state, float x, float y, float width, float height) {
    ImGui::SetNextWindowPos(ImVec2(x, y));
    ImGui::SetNextWindowSize(ImVec2(width, height));

    ImGui::PushStyleColor(ImGuiCol_WindowBg, ThemePalette::CanvasBg);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(12.0f), dp(10.0f)));

    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                                   ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                                   ImGuiWindowFlags_NoSavedSettings;

    if (ImGui::Begin("##CenterDataEtl", nullptr, flags)) {
        const auto& table = state.working_table;
        const auto* stats = state.activeSeriesStats();
        const int active_col_idx = state.activeSeriesColumnIndex();
        const bool is_pct = (active_col_idx >= 0) && table.columns[static_cast<size_t>(active_col_idx)].is_percent_formatted;
        const bool is_cur = (active_col_idx >= 0) && table.columns[static_cast<size_t>(active_col_idx)].is_currency_formatted;

        // ------------------------------------------------------------------
        // 1. Adaptive 5-Card KPI Strip
        // ------------------------------------------------------------------
        const float kKpiHeight = dp(80.0f);
        const float gap = dp(8.0f);
        const float avail_w = ImGui::GetContentRegionAvail().x;
        const float card_w = std::max(dp(96.0f), (avail_w - 4.0f * gap) / 5.0f);

        const std::string kpi1_val = stats ? formatCompactValue(stats->mean, is_pct, is_cur) : "-";
        const std::string kpi1_sub = stats ? ("Med: " + formatCompactValue(stats->median, is_pct, is_cur)) : "No numeric target";

        const std::string kpi2_val = stats ? formatCompactValue(stats->std_dev, is_pct, is_cur) : "-";
        const std::string kpi2_sub = stats ? ("IQR: " + formatCompactValue(stats->iqr, is_pct, is_cur)) : "";

        const std::string kpi3_val = stats ? (formatFixed(stats->skewness, 2) + " / " + formatFixed(stats->excess_kurtosis, 2)) : "-";
        const std::string kpi3_sub = stats && stats->excess_kurtosis > 1.0 ? "Leptokurtic (Fat Tails)" : "Skew / Excess Kurtosis";

        const std::string kpi4_val = stats ? ("p = " + formatFixed(stats->jarque_bera_pvalue, 4)) : "-";
        const std::string kpi4_sub = stats ? (stats->reject_normality_5pct ? "Reject Normality (5%)" : "Consistent w/ Normal") : "";
        const ImVec4 kpi4_col = (stats && stats->reject_normality_5pct) ? ThemePalette::CoralRose : ThemePalette::MintTeal;

        char comp_buf[32];
        std::snprintf(comp_buf, sizeof(comp_buf), "%.1f%%", state.health_report.completeness_pct);
        const std::string kpi5_sub = stats
                                         ? (std::to_string(state.health_report.row_count) + " rows | " +
                                            std::to_string(stats->outlier_count_iqr) + " IQR outliers")
                                         : (std::to_string(state.health_report.row_count) + " rows");

        drawKpiCard("##kpi1", "MEAN (TARGET)", kpi1_val, kpi1_sub, ThemePalette::Cobalt, card_w, kKpiHeight);
        ImGui::SameLine(0.0f, gap);
        drawKpiCard("##kpi2", "STD DEVIATION", kpi2_val, kpi2_sub, ThemePalette::Amber, card_w, kKpiHeight);
        ImGui::SameLine(0.0f, gap);
        drawKpiCard("##kpi3", "SKEW / EX. KURT", kpi3_val, kpi3_sub, ThemePalette::Violet, card_w, kKpiHeight);
        ImGui::SameLine(0.0f, gap);
        drawKpiCard("##kpi4", "JARQUE-BERA TEST", kpi4_val, kpi4_sub, kpi4_col, card_w, kKpiHeight);
        ImGui::SameLine(0.0f, gap);
        drawKpiCard("##kpi5", "DATA COMPLETENESS", comp_buf, kpi5_sub,
                    state.health_report.completeness_pct >= 99.0 ? ThemePalette::MintTeal : ThemePalette::Amber,
                    card_w, kKpiHeight);

        ImGui::Spacing();

        // ------------------------------------------------------------------
        // 2. Interactive Multi-Subplot ImPlot Canvas
        // ------------------------------------------------------------------
        const float remaining_h = ImGui::GetContentRegionAvail().y;
        const float plot_area_h = std::max(dp(210.0f), remaining_h * 0.54f);

        ImGui::PushStyleColor(ImGuiCol_ChildBg, ThemePalette::CardBg);
        ImGui::PushStyleColor(ImGuiCol_Border, ThemePalette::Hairline);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(8.0f), dp(8.0f)));
        if (ImGui::BeginChild("##PlotCanvasCard", ImVec2(-1.0f, plot_area_h), ImGuiChildFlags_Borders,
                              ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
            if (!table.empty() && active_col_idx >= 0) {
                const int date_idx = table.findDateColumnIndex();
                const bool has_date = (date_idx >= 0);
                const auto& y_col = table.columns[static_cast<size_t>(active_col_idx)];

                // Extract finite (x, y) vectors for primary series
                std::vector<double> xs;
                std::vector<double> ys;
                xs.reserve(table.rowCount());
                ys.reserve(table.rowCount());
                for (size_t r = 0; r < table.rowCount(); ++r) {
                    const double yv = y_col.numeric_values[r];
                    const double xv = has_date ? table.columns[static_cast<size_t>(date_idx)].numeric_values[r]
                                               : static_cast<double>(r);
                    if (std::isfinite(xv) && std::isfinite(yv)) {
                        xs.push_back(xv);
                        ys.push_back(yv);
                    }
                }

                const float sub_w = ImGui::GetContentRegionAvail().x;
                const float sub_h = ImGui::GetContentRegionAvail().y;
                const bool side_by_side = (sub_w >= dp(640.0f));
                const float plot_gap = dp(8.0f);
                const float ts_w = side_by_side ? (sub_w * 0.62f) : sub_w;
                const float ts_h = side_by_side ? sub_h : ((sub_h - plot_gap) * 0.55f);
                const float dist_w = side_by_side ? (sub_w - ts_w - plot_gap) : sub_w;
                const float dist_h = side_by_side ? sub_h : (sub_h - ts_h - plot_gap);
                const float lw = std::max(1.5f, 1.85f * uiScale());

                // Subplot 1: Time Series Explorer
                const std::string ts_title = state.overlay_features_normalized
                                                 ? (y_col.name + " & Features (Indexed = 100)")
                                                 : (y_col.name + "  [" + data::seriesTransformLabel(state.pipeline_cfg.series_transform) + "]");
                if (beginInteractivePlot(ts_title.c_str(), ImVec2(ts_w, ts_h), ImPlotFlags_Crosshairs)) {
                    ImPlot::SetupAxes(has_date ? "Date" : "Index",
                                      state.overlay_features_normalized ? "Indexed (Base 100)" : y_col.name.c_str(),
                                      ImPlotAxisFlags_None, ImPlotAxisFlags_None);
                    ImPlot::SetupAxisFormat(ImAxis_Y1, formatAxisCompact);
                    if (has_date) {
                        ImPlot::SetupAxisScale(ImAxis_X1, ImPlotScale_Time);
                    }

                    if (!xs.empty()) {
                        if (!state.overlay_features_normalized) {
                            ImPlotSpec line_spec;
                            line_spec.LineColor = ThemePalette::Cobalt;
                            line_spec.LineWeight = lw;
                            ImPlot::PlotLine(y_col.name.c_str(), xs.data(), ys.data(), static_cast<int>(xs.size()), line_spec);

                            ImPlotSpec fill_spec;
                            fill_spec.FillColor = ThemePalette::Cobalt;
                            fill_spec.FillAlpha = 0.10f;
                            const double ymin = *std::min_element(ys.begin(), ys.end());
                            ImPlot::PlotShaded(y_col.name.c_str(), xs.data(), ys.data(), static_cast<int>(xs.size()), ymin, fill_spec);

                            drawPlotHoverDots(xs.data(), xs.size(),
                                              {{y_col.name.c_str(), ys.data(), ys.size(), ThemePalette::Cobalt,
                                                is_cur ? "$" : "", is_pct ? "%" : "", -1, nullptr}},
                                              has_date, has_date ? nullptr : "Obs");
                        } else {
                            // Normalize target and up to 5 feature columns to Base = 100
                            struct NormSeries {
                                std::string name;
                                ImVec4 color;
                                std::vector<double> nx;
                                std::vector<double> ny;
                            };
                            std::vector<NormSeries> norm_list;
                            auto plotNormalized = [&](const data::Column& col, const ImVec4& color) {
                                NormSeries ns;
                                ns.name = col.name;
                                ns.color = color;
                                double base = 0.0;
                                bool found_base = false;
                                for (size_t r = 0; r < table.rowCount(); ++r) {
                                    const double yv = col.numeric_values[r];
                                    const double xv = has_date ? table.columns[static_cast<size_t>(date_idx)].numeric_values[r]
                                                               : static_cast<double>(r);
                                    if (!std::isfinite(xv) || !std::isfinite(yv)) continue;
                                    if (!found_base) {
                                        if (std::abs(yv) < 1e-12) continue;
                                        base = yv;
                                        found_base = true;
                                    }
                                    ns.nx.push_back(xv);
                                    ns.ny.push_back(100.0 * (yv / base));
                                }
                                if (!ns.nx.empty()) {
                                    ImPlotSpec spec;
                                    spec.LineColor = color;
                                    spec.LineWeight = lw;
                                    ImPlot::PlotLine(col.name.c_str(), ns.nx.data(), ns.ny.data(), static_cast<int>(ns.nx.size()), spec);
                                    norm_list.push_back(std::move(ns));
                                }
                            };

                            plotNormalized(y_col, ThemePalette::Cobalt);
                            static const ImVec4 kOverlayCols[5] = {
                                ThemePalette::Amber, ThemePalette::MintTeal, ThemePalette::Violet,
                                ThemePalette::CoralRose, ImVec4(0.35f, 0.78f, 0.98f, 1.0f)
                            };
                            const auto feats = table.findFeatureColumnIndices();
                            int plotted = 0;
                            for (int fi : feats) {
                                if (fi == active_col_idx || plotted >= 5) continue;
                                plotNormalized(table.columns[static_cast<size_t>(fi)], kOverlayCols[plotted++]);
                            }

                            std::vector<HoverSeries> hs;
                            hs.reserve(norm_list.size());
                            for (const auto& ns : norm_list) {
                                hs.push_back({ns.name.c_str(), ns.ny.data(), ns.ny.size(), ns.color, "", "", 2, ns.nx.data()});
                            }
                            drawPlotHoverDots(nullptr, 0, hs, has_date, has_date ? nullptr : "Obs");
                        }
                    }
                    ImPlot::EndPlot();
                }

                if (side_by_side) {
                    ImGui::SameLine(0.0f, plot_gap);
                }

                // Subplot 2: Empirical Distribution + Normal & Student-t Overlay
                if (beginInteractivePlot("Empirical Density & Parametric Fit", ImVec2(dist_w, dist_h), ImPlotFlags_Crosshairs)) {
                    ImPlot::SetupAxes("Value", "Density", ImPlotAxisFlags_None, ImPlotAxisFlags_None);
                    if (stats && !stats->distribution.bin_centers.empty()) {
                        const auto& dist = stats->distribution;
                        ImPlotSpec bar_spec;
                        bar_spec.FillColor = ThemePalette::Cobalt;
                        bar_spec.FillAlpha = 0.42f;
                        bar_spec.LineColor = ThemePalette::Cobalt;
                        bar_spec.LineWeight = 1.0f;
                        ImPlot::PlotBars("Empirical",
                                         dist.bin_centers.data(),
                                         dist.bin_densities.data(),
                                         static_cast<int>(dist.bin_centers.size()),
                                         dist.bin_width * 0.92,
                                         bar_spec);

                        if (state.show_normal_overlay && !dist.curve_x.empty()) {
                            ImPlotSpec norm_spec;
                            norm_spec.LineColor = ThemePalette::MintTeal;
                            norm_spec.LineWeight = lw;
                            ImPlot::PlotLine("Normal PDF",
                                             dist.curve_x.data(),
                                             dist.normal_pdf.data(),
                                             static_cast<int>(dist.curve_x.size()),
                                             norm_spec);
                        }
                        if (state.show_student_t_overlay && !dist.curve_x.empty() && dist.student_t.converged) {
                            char t_label[64];
                            std::snprintf(t_label, sizeof(t_label), "Student-t (df=%.1f)", dist.student_t.df);
                            ImPlotSpec t_spec;
                            t_spec.LineColor = ThemePalette::Amber;
                            t_spec.LineWeight = lw * 1.1f;
                            ImPlot::PlotLine(t_label,
                                             dist.curve_x.data(),
                                             dist.student_t_pdf.data(),
                                             static_cast<int>(dist.curve_x.size()),
                                             t_spec);
                        }

                        std::vector<HoverSeries> dhs;
                        dhs.push_back({"Empirical", dist.bin_densities.data(), dist.bin_densities.size(),
                                       ThemePalette::Cobalt, "", "", 4, dist.bin_centers.data()});
                        if (state.show_normal_overlay && !dist.curve_x.empty()) {
                            dhs.push_back({"Normal PDF", dist.normal_pdf.data(), dist.normal_pdf.size(),
                                           ThemePalette::MintTeal, "", "", 4, dist.curve_x.data()});
                        }
                        if (state.show_student_t_overlay && !dist.curve_x.empty() && dist.student_t.converged) {
                            dhs.push_back({"Student-t PDF", dist.student_t_pdf.data(), dist.student_t_pdf.size(),
                                           ThemePalette::Amber, "", "", 4, dist.curve_x.data()});
                        }
                        drawPlotHoverDots(nullptr, 0, dhs, false, "Value", "", 3);
                    }
                    ImPlot::EndPlot();
                }
            } else {
                ImGui::TextDisabled("Load a dataset or select a numeric column to inspect time series and density.");
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(2);

        ImGui::Spacing();

        // ------------------------------------------------------------------
        // 3. Virtualized Spreadsheet Viewer (ImGuiListClipper)
        // ------------------------------------------------------------------
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ThemePalette::CardBg);
        ImGui::PushStyleColor(ImGuiCol_Border, ThemePalette::Hairline);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(10.0f), dp(8.0f)));
        if (ImGui::BeginChild("##SpreadsheetCard", ImVec2(-1.0f, -1.0f), ImGuiChildFlags_Borders)) {
            ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextSecondary);
            ImGui::Text("DATA GRID  (%s)", table.name.c_str());
            ImGui::PopStyleColor();

            ImGui::SameLine(0.0f, dp(16.0f));
            ImGui::SetNextItemWidth(dp(220.0f));
            ImGui::InputTextWithHint("##GridSearch", "Filter rows (date or text)...",
                                     state.table_search_buf, sizeof(state.table_search_buf));

            // Cache filtered row indices so search does not re-scan every cell at 60 FPS
            static uint64_t cached_gen = 0;
            static std::string cached_filter;
            static std::vector<size_t> visible_rows;
            const std::string filter_lower = data::toLowerAscii(state.table_search_buf);
            const size_t total_rows = table.rowCount();
            if (cached_gen != state.pipeline_generation || cached_filter != filter_lower) {
                cached_gen = state.pipeline_generation;
                cached_filter = filter_lower;
                visible_rows.clear();
                if (!filter_lower.empty()) {
                    visible_rows.reserve(total_rows);
                    for (size_t r = 0; r < total_rows; ++r) {
                        bool match = false;
                        for (const auto& col : table.columns) {
                            if (data::toLowerAscii(col.displayValue(r)).find(filter_lower) != std::string::npos) {
                                match = true;
                                break;
                            }
                        }
                        if (match) visible_rows.push_back(r);
                    }
                }
            }

            const size_t display_rows = filter_lower.empty() ? total_rows : visible_rows.size();
            ImGui::SameLine();
            ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextMuted);
            ImGui::Text("%zu / %zu rows", display_rows, total_rows);
            ImGui::PopStyleColor();

            ImGui::Separator();

            if (!table.empty()) {
                const int col_count = static_cast<int>(std::min<size_t>(table.columns.size(), 62));
                const ImGuiTableFlags tflags = ImGuiTableFlags_ScrollX | ImGuiTableFlags_ScrollY |
                                               ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuter |
                                               ImGuiTableFlags_BordersV | ImGuiTableFlags_Resizable |
                                               ImGuiTableFlags_SizingFixedFit;

                if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
                if (ImGui::BeginTable("##VirtualizedGrid", col_count + 1, tflags, ImVec2(0.0f, 0.0f))) {
                    ImGui::TableSetupScrollFreeze(1, 1);
                    ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed, dp(48.0f));
                    for (int c = 0; c < col_count; ++c) {
                        const auto& col = table.columns[static_cast<size_t>(c)];
                        const float col_w = (col.type == data::ColumnType::Date) ? dp(104.0f) : dp(116.0f);
                        ImGui::TableSetupColumn(col.name.c_str(), ImGuiTableColumnFlags_WidthFixed, col_w);
                    }
                    ImGui::TableHeadersRow();

                    ImGuiListClipper clipper;
                    clipper.Begin(static_cast<int>(display_rows));
                    while (clipper.Step()) {
                        for (int row_i = clipper.DisplayStart; row_i < clipper.DisplayEnd; ++row_i) {
                            const size_t r = filter_lower.empty()
                                                 ? static_cast<size_t>(row_i)
                                                 : visible_rows[static_cast<size_t>(row_i)];
                            ImGui::TableNextRow();
                            ImGui::TableSetColumnIndex(0);
                            ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextMuted);
                            ImGui::Text("%zu", r + 1);
                            ImGui::PopStyleColor();

                            for (int c = 0; c < col_count; ++c) {
                                ImGui::TableSetColumnIndex(c + 1);
                                const auto& col = table.columns[static_cast<size_t>(c)];
                                const std::string cell = col.displayValue(r);
                                const bool missing = (col.type != data::ColumnType::Text)
                                                         ? !std::isfinite(col.numeric_values[r])
                                                         : cell.empty();
                                if (missing) {
                                    ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::CoralRose);
                                    ImGui::TextUnformatted("NA");
                                    ImGui::PopStyleColor();
                                } else {
                                    if (col.type == data::ColumnType::Numeric) {
                                        const float tw = ImGui::CalcTextSize(cell.c_str()).x;
                                        const float av = ImGui::GetContentRegionAvail().x;
                                        if (av > tw) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + av - tw);
                                    }
                                    ImGui::TextUnformatted(cell.c_str());
                                }
                            }
                        }
                    }
                    ImGui::EndTable();
                }
                if (appFonts().mono_regular) ImGui::PopFont();
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(2);
    }
    ImGui::End();

    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
}

void drawDataEtlRightPanel(AppState& state, float x, float y, float width, float height) {
    ImGui::SetNextWindowPos(ImVec2(x, y));
    ImGui::SetNextWindowSize(ImVec2(width, height));

    ImGui::PushStyleColor(ImGuiCol_WindowBg, ThemePalette::CardBg);
    ImGui::PushStyleColor(ImGuiCol_Border, ThemePalette::Hairline);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(12.0f), dp(10.0f)));

    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                                   ImGuiWindowFlags_NoSavedSettings;

    if (ImGui::Begin("##RightDiagnosticsPanel", nullptr, flags)) {
        // 1. Background Compute Worker Status
        const auto wstat = state.worker.status();
        drawSectionHeader("COMPUTE ENGINE");
        if (wstat.busy) {
            ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::Amber);
            ImGui::TextWrapped("%s", wstat.active_label.c_str());
            ImGui::PopStyleColor();
            ImGui::PushStyleColor(ImGuiCol_PlotHistogram, ThemePalette::Cobalt);
            ImGui::ProgressBar(wstat.progress, ImVec2(-dp(74.0f), dp(16.0f)));
            ImGui::PopStyleColor();
            ImGui::SameLine();
            if (ImGui::SmallButton("Cancel")) {
                state.worker.cancelActive();
            }
        } else {
            drawPillBadge("READY", ThemePalette::MintTeal);
            ImGui::SameLine(0.0f, dp(8.0f));
            ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextSecondary);
            ImGui::TextUnformatted("Async worker idle");
            ImGui::PopStyleColor();
        }

        ImGui::Spacing();
        ImGui::Spacing();

        // 2. Active Series & Chart Controls
        drawSectionHeader("INSPECTION CONTROLS");
        const auto num_cols = state.working_table.findNumericColumnIndices();
        if (!num_cols.empty()) {
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::BeginCombo("##ActiveSeries", state.selected_series_name.c_str())) {
                for (int idx : num_cols) {
                    const auto& name = state.working_table.columns[static_cast<size_t>(idx)].name;
                    if (ImGui::Selectable(name.c_str(), name == state.selected_series_name)) {
                        state.selected_series_name = name;
                        notifyPlotsDataChanged();
                    }
                }
                ImGui::EndCombo();
            }
        }
        if (ImGui::Checkbox("Overlay Feature Series (Base 100)", &state.overlay_features_normalized)) {
            notifyPlotsDataChanged();
        }
        ImGui::Checkbox("Fitted Normal PDF Overlay", &state.show_normal_overlay);
        ImGui::Checkbox("Fitted Student-t MLE Overlay", &state.show_student_t_overlay);

        ImGui::Spacing();
        ImGui::Spacing();

        // 3. Detailed Descriptive Statistics
        const auto* st = state.activeSeriesStats();
        if (st) {
            const float val_col_w = dp(122.0f);
            drawSectionHeader("MOMENTS & DISPERSION", st->column_name.c_str());
            if (ImGui::BeginTable("##MomentsTbl", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH)) {
                ImGui::TableSetupColumn("Metric", ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthFixed, val_col_w);
                drawStatRow("Valid Observations", std::to_string(st->valid_count) + " / " + std::to_string(st->total_count));
                drawStatRow("Mean", formatFixed(st->mean, 4), &ThemePalette::Cobalt);
                drawStatRow("Median (P50)", formatFixed(st->median, 4));
                drawStatRow("Std Deviation", formatFixed(st->std_dev, 4));
                drawStatRow("Std Error (SEM)", formatFixed(st->sem, 4));
                drawStatRow("IQR (P75 - P25)", formatFixed(st->iqr, 4));
                drawStatRow("MAD", formatFixed(st->mad, 4));
                drawStatRow("Skewness", formatFixed(st->skewness, 4));
                drawStatRow("Excess Kurtosis", formatFixed(st->excess_kurtosis, 4),
                            st->excess_kurtosis > 1.0 ? &ThemePalette::Amber : nullptr);
                drawStatRow("Min / Max", formatFixed(st->min_val, 2) + " .. " + formatFixed(st->max_val, 2));
                ImGui::EndTable();
            }

            ImGui::Spacing();
            drawSectionHeader("NORMALITY & TAIL FIT");
            if (ImGui::BeginTable("##NormTbl", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH)) {
                ImGui::TableSetupColumn("Diagnostic", ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthFixed, val_col_w);
                drawStatRow("Jarque-Bera Stat", formatFixed(st->jarque_bera_stat, 3));
                const ImVec4 jb_col = st->reject_normality_5pct ? ThemePalette::CoralRose : ThemePalette::MintTeal;
                drawStatRow("Jarque-Bera p-Value", formatFixed(st->jarque_bera_pvalue, 5), &jb_col);
                drawStatRow("Normality (a=0.05)", st->reject_normality_5pct ? "REJECT H0" : "FAIL TO REJECT", &jb_col);
                if (st->distribution.student_t.converged) {
                    drawStatRow("Student-t MLE df", formatFixed(st->distribution.student_t.df, 2), &ThemePalette::Amber);
                    drawStatRow("Student-t Location", formatFixed(st->distribution.student_t.mu, 4));
                    drawStatRow("Student-t Scale", formatFixed(st->distribution.student_t.scale, 4));
                }
                const ImVec4 out_col = (st->outlier_count_iqr > 0) ? ThemePalette::CoralRose : ThemePalette::MintTeal;
                drawStatRow("IQR Fence Outliers", std::to_string(st->outlier_count_iqr), &out_col);
                drawStatRow("MAD Z>3.5 Outliers", std::to_string(st->outlier_count_mad));
                ImGui::EndTable();
            }

            ImGui::Spacing();
            drawSectionHeader("QUANTILE LADDER");
            if (ImGui::BeginTable("##QuantTbl", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH)) {
                ImGui::TableSetupColumn("Quantile", ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthFixed, val_col_w);
                drawStatRow("P01 (1%)", formatFixed(st->quantiles.p01, 4));
                drawStatRow("P05 (5%)", formatFixed(st->quantiles.p05, 4));
                drawStatRow("P10 (10%)", formatFixed(st->quantiles.p10, 4));
                drawStatRow("P25 (Q1)", formatFixed(st->quantiles.p25, 4));
                drawStatRow("P50 (Median)", formatFixed(st->quantiles.p50, 4), &ThemePalette::Cobalt);
                drawStatRow("P75 (Q3)", formatFixed(st->quantiles.p75, 4));
                drawStatRow("P90 (90%)", formatFixed(st->quantiles.p90, 4));
                drawStatRow("P95 (95%)", formatFixed(st->quantiles.p95, 4));
                drawStatRow("P99 (99%)", formatFixed(st->quantiles.p99, 4));
                ImGui::EndTable();
            }
        }
    }
    ImGui::End();

    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
}

} // namespace fiskal::ui
