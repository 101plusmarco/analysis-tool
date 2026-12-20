#include "ui/ForecastLabWorkspace.h"

#include "ui/Theme.h"

#include <imgui.h>
#include <implot.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

namespace fiskal::ui {

namespace {

std::string fmtNum(double v, int prec = 3) {
    if (!std::isfinite(v)) return "N/A";
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.*f", prec, v);
    return buf;
}

std::string fmtAdfPval(double p) {
    if (!std::isfinite(p)) return "N/A";
    if (p <= 0.00051) return "< 0.001";
    if (p >= 0.95) return "> 0.95";
    return fmtNum(p, 4);
}

std::string fmtKpssPval(double p) {
    if (!std::isfinite(p)) return "N/A";
    if (p <= 0.01) return "<= 0.01";
    if (p >= 0.10) return ">= 0.10";
    return fmtNum(p, 4);
}

std::string fmtCompact(double v) {
    if (!std::isfinite(v)) return "N/A";
    char buf[64];
    const double av = std::abs(v);
    const char* sgn = (v < 0.0) ? "-" : "";
    if (av >= 1e9) std::snprintf(buf, sizeof(buf), "%s%.2fB", sgn, av / 1e9);
    else if (av >= 1e6) std::snprintf(buf, sizeof(buf), "%s%.2fM", sgn, av / 1e6);
    else if (av >= 1e4) std::snprintf(buf, sizeof(buf), "%s%.1fK", sgn, av / 1e3);
    else if (av < 0.01 && av > 0.0) std::snprintf(buf, sizeof(buf), "%s%.5f", sgn, av);
    else std::snprintf(buf, sizeof(buf), "%s%.3f", sgn, av);
    return buf;
}

void drawDiagRow(const char* label, const std::string& value, const ImVec4* color = nullptr) {
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextSecondary);
    ImGui::TextUnformatted(label);
    ImGui::PopStyleColor();

    ImGui::TableSetColumnIndex(1);
    if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
    if (color) ImGui::PushStyleColor(ImGuiCol_Text, *color);
    const float w = ImGui::CalcTextSize(value.c_str()).x;
    const float av = ImGui::GetContentRegionAvail().x;
    if (av > w) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + av - w);
    ImGui::TextUnformatted(value.c_str());
    if (color) ImGui::PopStyleColor();
    if (appFonts().mono_regular) ImGui::PopFont();
}

std::string fmtAdfPvalCompact(double p) {
    if (!std::isfinite(p)) return "N/A";
    if (p <= 0.00051) return "<0.001";
    if (p >= 0.95) return ">0.95";
    return fmtNum(p, 3);
}

std::string fmtKpssPvalCompact(double p) {
    if (!std::isfinite(p)) return "N/A";
    if (p <= 0.01) return "<=0.01";
    if (p >= 0.10) return ">=0.10";
    return fmtNum(p, 3);
}

void drawRightAlignedCell(const std::string& text, const ImVec4* color = nullptr) {
    if (color) ImGui::PushStyleColor(ImGuiCol_Text, *color);
    const float w = ImGui::CalcTextSize(text.c_str()).x;
    const float av = ImGui::GetContentRegionAvail().x;
    if (av > w) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + av - w);
    ImGui::TextUnformatted(text.c_str());
    if (color) ImGui::PopStyleColor();
}

void drawForecastFanTab(AppState& state) {
    const auto& fl = state.forecast;
    const auto& fc = fl.active_forecast;
    const float avail_h = ImGui::GetContentRegionAvail().y;
    const float plot_h = std::max(dp(230.0f), avail_h * 0.65f);
    const float lw = std::max(1.6f, 2.0f * uiScale());

    const bool has_hist = !fl.hist_x.empty() && !fl.hist_y.empty();
    const bool has_forecast = has_hist && fc.converged && !fc.point_forecast.empty() &&
                              fc.lower_80.size() == fc.point_forecast.size() &&
                              fc.upper_80.size() == fc.point_forecast.size() &&
                              fc.lower_95.size() == fc.point_forecast.size() &&
                              fc.upper_95.size() == fc.point_forecast.size();

    // Precompute calendar-exact forecast timestamps and Y-axis bounds with ~8% vertical headroom
    std::vector<double> fcx, fcy, lo80, hi80, lo95, hi95;
    double y_min = std::numeric_limits<double>::infinity();
    double y_max = -std::numeric_limits<double>::infinity();
    auto trackY = [&](double v) {
        if (std::isfinite(v)) {
            if (v < y_min) y_min = v;
            if (v > y_max) y_max = v;
        }
    };

    if (has_hist) {
        for (double v : fl.hist_y) trackY(v);
        if (fl.show_fitted_overlay && fc.fitted.size() == fl.hist_x.size()) {
            for (double v : fc.fitted) trackY(v);
        }
        if (fl.show_kalman_smoother && fc.smoothed_state.size() == fl.hist_x.size()) {
            for (double v : fc.smoothed_state) trackY(v);
        }
    }

    if (has_forecast) {
        const size_t H = fc.point_forecast.size();
        fcx.resize(H + 1);
        fcy.resize(H + 1);
        lo80.resize(H + 1);
        hi80.resize(H + 1);
        lo95.resize(H + 1);
        hi95.resize(H + 1);
        fcx[0] = fl.hist_x.back();
        fcy[0] = fl.hist_y.back();
        lo80[0] = hi80[0] = lo95[0] = hi95[0] = fl.hist_y.back();
        for (size_t h = 0; h < H; ++h) {
            fcx[h + 1] = fl.has_date_x
                             ? data::advanceUtcTimestamp(fl.hist_x.back(), static_cast<int>(h + 1),
                                                         fl.calendar_step, fl.step_x)
                             : (fl.hist_x.back() + fl.step_x * static_cast<double>(h + 1));
            fcy[h + 1] = fc.point_forecast[h];
            lo80[h + 1] = fc.lower_80[h];
            hi80[h + 1] = fc.upper_80[h];
            lo95[h + 1] = fc.lower_95[h];
            hi95[h + 1] = fc.upper_95[h];
            trackY(fcy[h + 1]);
            trackY(lo95[h + 1]);
            trackY(hi95[h + 1]);
        }
    }

    double mag_ref = 0.0;
    if (has_forecast) {
        for (double v : fc.point_forecast) {
            if (std::isfinite(v)) mag_ref = std::max(mag_ref, std::abs(v));
        }
    }
    if (mag_ref <= 0.0 && has_hist) {
        for (double v : fl.hist_y) {
            if (std::isfinite(v)) mag_ref = std::max(mag_ref, std::abs(v));
        }
    }

    static uint64_t last_fc_epoch = 0;
    static std::string last_fc_model;
    static size_t last_fc_h = 0;
    static double last_fc_tail = 0.0;
    static bool last_show_fit = false;
    static bool last_show_smooth = false;
    const double cur_tail = has_forecast ? fc.point_forecast.back() : 0.0;
    const uint64_t cur_epoch = plotsDataEpoch();
    const bool needs_refit = (last_fc_epoch != cur_epoch) ||
                             (last_fc_model != fc.model_name) ||
                             (last_fc_h != fc.point_forecast.size()) ||
                             (last_fc_tail != cur_tail) ||
                             (last_show_fit != fl.show_fitted_overlay) ||
                             (last_show_smooth != fl.show_kalman_smoother);
    if (needs_refit) {
        last_fc_epoch = cur_epoch;
        last_fc_model = fc.model_name;
        last_fc_h = fc.point_forecast.size();
        last_fc_tail = cur_tail;
        last_show_fit = fl.show_fitted_overlay;
        last_show_smooth = fl.show_kalman_smoother;
        ImPlot::SetNextAxisToFit(ImAxis_X1);
    }

    if (beginInteractivePlot(("Forecast & Prediction Ribbons  |  " +
                           (fc.model_name.empty() ? std::string("Not Fitted") : fc.model_name)).c_str(),
                          ImVec2(-1.0f, plot_h), ImPlotFlags_Crosshairs, false)) {
        ImPlot::SetupAxes(fl.has_date_x ? "Date" : "Observation",
                          fl.fitted_series_name.empty() ? "Value" : fl.fitted_series_name.c_str(),
                          ImPlotAxisFlags_None, ImPlotAxisFlags_None);
        ImPlot::SetupAxisFormat(ImAxis_Y1, formatAxisCompact);
        if (fl.has_date_x) {
            ImPlot::SetupAxisScale(ImAxis_X1, ImPlotScale_Time);
        }
        if (std::isfinite(y_min) && std::isfinite(y_max)) {
            const double span = y_max - y_min;
            const double pad = (span > 1e-12) ? (span * 0.08) : std::max(std::abs(y_max) * 0.08, 1.0);
            ImPlot::SetupAxisLimits(ImAxis_Y1, y_min - pad, y_max + pad,
                                    needs_refit ? ImPlotCond_Always : ImPlotCond_Once);
        }

        if (has_hist) {
            ImPlotSpec hist_spec;
            hist_spec.LineColor = ThemePalette::Cobalt;
            hist_spec.LineWeight = lw;
            ImPlot::PlotLine("Historical Actuals",
                             fl.hist_x.data(), fl.hist_y.data(),
                             static_cast<int>(fl.hist_x.size()), hist_spec);

            // Optional in-sample fitted curve (translucent slate-cyan, distinct from future amber)
            if (fl.show_fitted_overlay && fc.fitted.size() == fl.hist_x.size()) {
                std::vector<double> fx, fy;
                fx.reserve(fl.hist_x.size());
                fy.reserve(fl.hist_x.size());
                for (size_t i = 0; i < fc.fitted.size(); ++i) {
                    if (std::isfinite(fc.fitted[i])) {
                        fx.push_back(fl.hist_x[i]);
                        fy.push_back(fc.fitted[i]);
                    }
                }
                if (!fx.empty()) {
                    ImPlotSpec fit_spec;
                    fit_spec.LineColor = ImVec4(0.380f, 0.780f, 0.860f, 0.72f);
                    fit_spec.LineWeight = lw * 0.78f;
                    ImPlot::PlotLine("In-Sample Fitted", fx.data(), fy.data(), static_cast<int>(fx.size()), fit_spec);
                }
            }
            if (fl.show_kalman_smoother && fc.smoothed_state.size() == fl.hist_x.size()) {
                ImPlotSpec sm_spec;
                sm_spec.LineColor = ThemePalette::Violet;
                sm_spec.LineWeight = lw * 0.9f;
                ImPlot::PlotLine("RTS Smoothed State",
                                 fl.hist_x.data(), fc.smoothed_state.data(),
                                 static_cast<int>(fl.hist_x.size()), sm_spec);
            }

            // Forecast + 80% / 95% shaded confidence ribbons anchored to last historical point
            if (has_forecast) {
                const int n_fc = static_cast<int>(fcx.size());

                ImPlotSpec r95;
                r95.FillColor = ThemePalette::Amber;
                r95.FillAlpha = 0.12f;
                ImPlot::PlotShaded("95% Prediction Interval", fcx.data(), lo95.data(), hi95.data(), n_fc, r95);

                ImPlotSpec r80;
                r80.FillColor = ThemePalette::Amber;
                r80.FillAlpha = 0.24f;
                ImPlot::PlotShaded("80% Prediction Interval", fcx.data(), lo80.data(), hi80.data(), n_fc, r80);

                ImPlotSpec fc_spec;
                fc_spec.LineColor = ThemePalette::Amber;
                fc_spec.LineWeight = lw * 1.15f;
                ImPlot::PlotLine("Point Forecast", fcx.data(), fcy.data(), n_fc, fc_spec);

                // Vertical dashed "Forecast Origin" divider at the last historical observation
                const double origin_x = fl.hist_x.back();
                const ImPlotRect lim = ImPlot::GetPlotLimits();
                if (origin_x >= lim.X.Min && origin_x <= lim.X.Max) {
                    ImDrawList* dl = ImPlot::GetPlotDrawList();
                    ImPlot::PushPlotClipRect();
                    const ImVec2 p_top = ImPlot::PlotToPixels(ImPlotPoint(origin_x, lim.Y.Max));
                    const ImVec2 p_bot = ImPlot::PlotToPixels(ImPlotPoint(origin_x, lim.Y.Min));
                    const ImU32 dash_col = IM_COL32(230, 237, 247, 115);
                    const float dash_len = dp(5.5f);
                    const float gap_len = dp(4.0f);
                    for (float py = p_top.y; py < p_bot.y; py += dash_len + gap_len) {
                        const float y_end = std::min(py + dash_len, p_bot.y);
                        dl->AddLine(ImVec2(p_top.x, py), ImVec2(p_top.x, y_end), dash_col, 1.25f);
                    }

                    const char* tag = "Forecast Origin";
                    const ImVec2 tsz = ImGui::CalcTextSize(tag);
                    const float pad_x = dp(5.0f);
                    const float pad_y = dp(2.0f);
                    const ImVec2 plot_pos = ImPlot::GetPlotPos();
                    const ImVec2 plot_sz = ImPlot::GetPlotSize();
                    float bx = p_top.x + dp(5.0f);
                    if (bx + tsz.x + 2.0f * pad_x > plot_pos.x + plot_sz.x - dp(4.0f)) {
                        bx = p_top.x - tsz.x - 2.0f * pad_x - dp(5.0f);
                    }
                    const float by = p_top.y + dp(6.0f);
                    dl->AddRectFilled(ImVec2(bx, by), ImVec2(bx + tsz.x + 2.0f * pad_x, by + tsz.y + 2.0f * pad_y),
                                      IM_COL32(19, 23, 32, 220), 0.0f);
                    dl->AddRect(ImVec2(bx, by), ImVec2(bx + tsz.x + 2.0f * pad_x, by + tsz.y + 2.0f * pad_y),
                                IM_COL32(245, 166, 35, 140), 0.0f, 0, 1.0f);
                    dl->AddText(ImVec2(bx + pad_x, by + pad_y), IM_COL32(245, 166, 35, 235), tag);
                    ImPlot::PopPlotClipRect();
                }
            }

            // Interactive hover crosshair tooltip snapping to nearest historical or forecast point
            if (ImPlot::IsPlotHovered()) {
                const ImPlotPoint mp = ImPlot::GetPlotMousePos();
                const double origin_x = fl.hist_x.back();
                ImDrawList* dl = ImPlot::GetPlotDrawList();

                if (has_forecast && mp.x > origin_x && fcx.size() > 1) {
                    size_t best_k = 1;
                    double best_dist = std::abs(fcx[1] - mp.x);
                    for (size_t k = 2; k < fcx.size(); ++k) {
                        const double d = std::abs(fcx[k] - mp.x);
                        if (d < best_dist) {
                            best_dist = d;
                            best_k = k;
                        }
                    }
                    const ImVec2 pt_px = ImPlot::PlotToPixels(ImPlotPoint(fcx[best_k], fcy[best_k]));
                    ImPlot::PushPlotClipRect();
                    dl->AddCircleFilled(pt_px, dp(4.2f), IM_COL32(245, 166, 35, 255));
                    dl->AddCircle(pt_px, dp(6.5f), IM_COL32(245, 166, 35, 140), 0, 1.5f);
                    ImPlot::PopPlotClipRect();

                    if (ImGui::BeginTooltip()) {
                        if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
                        const std::string x_lbl = fl.has_date_x
                                                      ? data::formatUtcDate(fcx[best_k])
                                                      : ("Obs " + std::to_string(fl.hist_y.size() + best_k));
                        ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::Amber);
                        ImGui::Text("Forecast t+%zu  |  %s", best_k, x_lbl.c_str());
                        ImGui::PopStyleColor();
                        ImGui::Separator();
                        ImGui::Text("Point Forecast:  %s", formatFinancialNumber(fcy[best_k], mag_ref).c_str());
                        ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextSecondary);
                        ImGui::Text("80%% Interval:    [%s, %s]",
                                    formatFinancialNumber(lo80[best_k], mag_ref).c_str(),
                                    formatFinancialNumber(hi80[best_k], mag_ref).c_str());
                        ImGui::Text("95%% Interval:    [%s, %s]",
                                    formatFinancialNumber(lo95[best_k], mag_ref).c_str(),
                                    formatFinancialNumber(hi95[best_k], mag_ref).c_str());
                        ImGui::PopStyleColor();
                        if (appFonts().mono_regular) ImGui::PopFont();
                        ImGui::EndTooltip();
                    }
                } else {
                    auto it = std::lower_bound(fl.hist_x.begin(), fl.hist_x.end(), mp.x);
                    size_t idx = (it == fl.hist_x.end())
                                     ? (fl.hist_x.size() - 1)
                                     : static_cast<size_t>(std::distance(fl.hist_x.begin(), it));
                    if (idx > 0 && std::abs(fl.hist_x[idx - 1] - mp.x) < std::abs(fl.hist_x[idx] - mp.x)) {
                        --idx;
                    }
                    const ImVec2 pt_px = ImPlot::PlotToPixels(ImPlotPoint(fl.hist_x[idx], fl.hist_y[idx]));
                    ImPlot::PushPlotClipRect();
                    dl->AddCircleFilled(pt_px, dp(4.2f), IM_COL32(79, 140, 255, 255));
                    dl->AddCircle(pt_px, dp(6.5f), IM_COL32(79, 140, 255, 140), 0, 1.5f);
                    ImPlot::PopPlotClipRect();

                    if (ImGui::BeginTooltip()) {
                        if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
                        const std::string x_lbl = fl.has_date_x
                                                      ? data::formatUtcDate(fl.hist_x[idx])
                                                      : ("Obs " + std::to_string(idx + 1));
                        ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::Cobalt);
                        ImGui::Text("Historical  |  %s", x_lbl.c_str());
                        ImGui::PopStyleColor();
                        ImGui::Separator();
                        ImGui::Text("Actual:          %s", formatFinancialNumber(fl.hist_y[idx], mag_ref).c_str());
                        if (fl.show_fitted_overlay && idx < fc.fitted.size() && std::isfinite(fc.fitted[idx])) {
                            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.380f, 0.780f, 0.860f, 1.0f));
                            ImGui::Text("In-Sample Fit:   %s", formatFinancialNumber(fc.fitted[idx], mag_ref).c_str());
                            ImGui::PopStyleColor();
                            ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextSecondary);
                            ImGui::Text("Residual:        %s",
                                        formatFinancialNumber(fl.hist_y[idx] - fc.fitted[idx], mag_ref).c_str());
                            ImGui::PopStyleColor();
                        }
                        if (appFonts().mono_regular) ImGui::PopFont();
                        ImGui::EndTooltip();
                    }
                }
            }
        }
        ImPlot::EndPlot();
    }

    ImGui::Spacing();

    // Forecast horizon schedule table
    drawSectionHeader("FORECAST SCHEDULE",
                      fc.converged ? fc.param_summary.c_str() : "Click Run Active Model or Run All & Compare");
    if (fc.converged && !fc.point_forecast.empty()) {
        if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
        const ImGuiTableFlags tflags = ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg |
                                       ImGuiTableFlags_BordersOuter | ImGuiTableFlags_BordersInnerH |
                                       ImGuiTableFlags_SizingStretchSame;
        if (ImGui::BeginTable("##ForecastSchedule", 7, tflags, ImVec2(0.0f, 0.0f))) {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("Step", ImGuiTableColumnFlags_WidthFixed, dp(56.0f));
            ImGui::TableSetupColumn(fl.has_date_x ? "Forecast Date" : "Index", ImGuiTableColumnFlags_WidthFixed, dp(104.0f));
            ImGui::TableSetupColumn("Point Forecast");
            ImGui::TableSetupColumn("Lower 80%");
            ImGui::TableSetupColumn("Upper 80%");
            ImGui::TableSetupColumn("Lower 95%");
            ImGui::TableSetupColumn("Upper 95%");
            ImGui::TableHeadersRow();

            for (size_t h = 0; h < fc.point_forecast.size(); ++h) {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::Text("t+%zu", h + 1);
                ImGui::TableSetColumnIndex(1);
                if (fl.has_date_x && !fl.hist_x.empty()) {
                    const double ts = data::advanceUtcTimestamp(fl.hist_x.back(), static_cast<int>(h + 1),
                                                                fl.calendar_step, fl.step_x);
                    ImGui::TextUnformatted(data::formatUtcDate(ts).c_str());
                } else {
                    ImGui::Text("%zu", fl.hist_y.size() + h + 1);
                }
                ImGui::TableSetColumnIndex(2);
                drawRightAlignedCell(formatFinancialNumber(fc.point_forecast[h], mag_ref), &ThemePalette::Amber);
                ImGui::TableSetColumnIndex(3);
                drawRightAlignedCell(h < fc.lower_80.size() ? formatFinancialNumber(fc.lower_80[h], mag_ref) : "N/A");
                ImGui::TableSetColumnIndex(4);
                drawRightAlignedCell(h < fc.upper_80.size() ? formatFinancialNumber(fc.upper_80[h], mag_ref) : "N/A");
                ImGui::TableSetColumnIndex(5);
                drawRightAlignedCell(h < fc.lower_95.size() ? formatFinancialNumber(fc.lower_95[h], mag_ref) : "N/A");
                ImGui::TableSetColumnIndex(6);
                drawRightAlignedCell(h < fc.upper_95.size() ? formatFinancialNumber(fc.upper_95[h], mag_ref) : "N/A");
            }
            ImGui::EndTable();
        }
        if (appFonts().mono_regular) ImGui::PopFont();
    }
}

void drawLeaderboardTab(AppState& state) {
    auto& fl = state.forecast;
    const auto& lb = fl.leaderboard;

    if (!lb.ok || lb.entries.empty()) {
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextSecondary);
        ImGui::TextWrapped(
            "Walk-Forward Cross-Validation has not been executed yet for this series. "
            "Click 'Run All & Compare' in the right panel (or below) to benchmark all 7 forecasting engines "
            "+ Top-3 Ensemble Stack with RMSE, MAE, MAPE, sMAPE, MASE, Directional Accuracy, Pinball/CRPS, and Diebold-Mariano p-values.");
        ImGui::PopStyleColor();
        ImGui::Spacing();
        if (ImGui::Button("Run All & Compare (Walk-Forward CV)", ImVec2(dp(280.0f), dp(34.0f)))) {
            state.runForecastLeaderboardAsync();
        }
        return;
    }

    const float avail_h = ImGui::GetContentRegionAvail().y;
    const float table_h = std::max(dp(190.0f), avail_h * 0.56f);

    drawSectionHeader("WALK-FORWARD CROSS-VALIDATION LEADERBOARD",
                      ("Best: " + lb.best_model_name + "  |  " + std::to_string(lb.folds_completed) +
                       " Expanding Folds  |  Click any row to inspect").c_str());

    if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
    const ImGuiTableFlags tflags = ImGuiTableFlags_ScrollX | ImGuiTableFlags_ScrollY |
                                   ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuter |
                                   ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_Resizable;
    if (ImGui::BeginTable("##LeaderboardTable", 11, tflags, ImVec2(0.0f, table_h))) {
        ImGui::TableSetupScrollFreeze(2, 1);
        ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed, dp(32.0f));
        ImGui::TableSetupColumn("Model", ImGuiTableColumnFlags_WidthFixed, dp(185.0f));
        ImGui::TableSetupColumn("RMSE", ImGuiTableColumnFlags_WidthFixed, dp(82.0f));
        ImGui::TableSetupColumn("MAE", ImGuiTableColumnFlags_WidthFixed, dp(82.0f));
        ImGui::TableSetupColumn("MAPE%", ImGuiTableColumnFlags_WidthFixed, dp(74.0f));
        ImGui::TableSetupColumn("sMAPE%", ImGuiTableColumnFlags_WidthFixed, dp(74.0f));
        ImGui::TableSetupColumn("MASE", ImGuiTableColumnFlags_WidthFixed, dp(68.0f));
        ImGui::TableSetupColumn("DirAcc%", ImGuiTableColumnFlags_WidthFixed, dp(74.0f));
        ImGui::TableSetupColumn("CRPS", ImGuiTableColumnFlags_WidthFixed, dp(76.0f));
        ImGui::TableSetupColumn("Cov95%", ImGuiTableColumnFlags_WidthFixed, dp(72.0f));
        ImGui::TableSetupColumn("DM p-Val", ImGuiTableColumnFlags_WidthFixed, dp(84.0f));
        ImGui::TableHeadersRow();

        for (size_t i = 0; i < lb.entries.size(); ++i) {
            const auto& e = lb.entries[i];
            const bool is_active = (fl.active_model == e.kind);
            ImGui::TableNextRow();

            ImGui::TableSetColumnIndex(0);
            if (i == 0) ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::MintTeal);
            ImGui::Text("%zu", i + 1);
            if (i == 0) ImGui::PopStyleColor();

            ImGui::TableSetColumnIndex(1);
            if (ImGui::Selectable(e.model_name.c_str(), is_active, ImGuiSelectableFlags_SpanAllColumns)) {
                if (const auto* fc = lb.findForecast(e.kind)) {
                    fl.active_model = e.kind;
                    fl.active_forecast = *fc;
                    fl.active_subtab = 0;
                }
            }

            ImGui::TableSetColumnIndex(2);
            ImGui::PushStyleColor(ImGuiCol_Text, i == 0 ? ThemePalette::MintTeal : ThemePalette::TextPrimary);
            ImGui::TextUnformatted(fmtNum(e.rmse, 4).c_str());
            ImGui::PopStyleColor();

            ImGui::TableSetColumnIndex(3); ImGui::TextUnformatted(fmtNum(e.mae, 4).c_str());
            ImGui::TableSetColumnIndex(4); ImGui::TextUnformatted(fmtNum(e.mape_pct, 2).c_str());
            ImGui::TableSetColumnIndex(5); ImGui::TextUnformatted(fmtNum(e.smape_pct, 2).c_str());
            ImGui::TableSetColumnIndex(6);
            ImGui::PushStyleColor(ImGuiCol_Text, e.mase < 1.0 ? ThemePalette::MintTeal : ThemePalette::Amber);
            ImGui::TextUnformatted(fmtNum(e.mase, 3).c_str());
            ImGui::PopStyleColor();
            ImGui::TableSetColumnIndex(7); ImGui::TextUnformatted(fmtNum(e.directional_acc_pct, 1).c_str());
            ImGui::TableSetColumnIndex(8); ImGui::TextUnformatted(fmtNum(e.pinball_crps, 4).c_str());
            ImGui::TableSetColumnIndex(9); ImGui::TextUnformatted(fmtNum(e.coverage_95_pct, 1).c_str());
            ImGui::TableSetColumnIndex(10);
            if (i == 0) {
                ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextMuted);
                ImGui::TextUnformatted("Benchmark");
                ImGui::PopStyleColor();
            } else if (e.dm_vs_best.ok) {
                ImGui::PushStyleColor(ImGuiCol_Text, e.dm_vs_best.significantly_different_5pct
                                                         ? ThemePalette::CoralRose
                                                         : ThemePalette::TextSecondary);
                ImGui::TextUnformatted(fmtNum(e.dm_vs_best.p_value, 4).c_str());
                ImGui::PopStyleColor();
            } else {
                ImGui::TextUnformatted("N/A");
            }
        }
        ImGui::EndTable();
    }
    if (appFonts().mono_regular) ImGui::PopFont();

    ImGui::Spacing();

    // Out-of-Sample RMSE Bar Comparison Chart
    std::vector<double> xs(lb.entries.size()), rmses(lb.entries.size());
    std::vector<const char*> labels(lb.entries.size());
    for (size_t i = 0; i < lb.entries.size(); ++i) {
        xs[i] = static_cast<double>(i);
        rmses[i] = lb.entries[i].rmse;
        labels[i] = lb.entries[i].model_name.c_str();
    }
    if (beginInteractivePlot("Out-of-Sample RMSE Comparison (Lower Is Better)", ImVec2(-1.0f, -1.0f))) {
        ImPlot::SetupAxes("Model", "OOS RMSE", ImPlotAxisFlags_None, ImPlotAxisFlags_None);
        ImPlot::SetupAxisFormat(ImAxis_Y1, formatAxisCompact);
        ImPlot::SetupAxisTicks(ImAxis_X1, xs.data(), static_cast<int>(xs.size()), labels.data());
        ImPlotSpec bs;
        bs.FillColor = ThemePalette::Cobalt;
        bs.FillAlpha = 0.72f;
        bs.LineColor = ThemePalette::Cobalt;
        ImPlot::PlotBars("RMSE", xs.data(), rmses.data(), static_cast<int>(xs.size()), 0.58, bs);
        drawPlotHoverDots(xs.data(), xs.size(),
                          {{"OOS RMSE", rmses.data(), rmses.size(), ThemePalette::Cobalt, "", "", -1, nullptr}},
                          false, nullptr, "", 0, &labels);
        ImPlot::EndPlot();
    }
}

void drawEconometricsTab(const AppState& state) {
    const auto& ec = state.forecast.econ;
    if (ec.sample_size < 12) {
        ImGui::TextDisabled("Click Run Active Model to compute ADF, KPSS, ACF/PACF, Ljung-Box, ARCH-LM & Durbin-Watson diagnostics.");
        return;
    }

    const float avail_w = ImGui::GetContentRegionAvail().x;
    const float avail_h = ImGui::GetContentRegionAvail().y;
    const float plot_h = std::max(dp(190.0f), avail_h * 0.50f);
    const float gap = dp(8.0f);
    const bool side_by_side = (avail_w >= dp(600.0f));
    const float pw = side_by_side ? (avail_w - gap) * 0.5f : avail_w;

    auto drawCorrelogram = [&](const char* title, const std::vector<double>& vals, const ImVec4& col) {
        if (beginInteractivePlot(title, ImVec2(pw, plot_h), ImPlotFlags_Crosshairs, false)) {
            ImPlot::SetupAxes("Lag", "Correlation", ImPlotAxisFlags_None, ImPlotAxisFlags_None);
            ImPlot::SetupAxisLimits(ImAxis_Y1, -1.05, 1.05, ImPlotCond_Once);
            if (vals.size() > 1) {
                const size_t L = vals.size() - 1;
                std::vector<double> lags(L), corr(L), hi_b(L, ec.acf_conf_bound), lo_b(L, -ec.acf_conf_bound);
                for (size_t k = 0; k < L; ++k) {
                    lags[k] = static_cast<double>(k + 1);
                    corr[k] = vals[k + 1];
                }
                ImPlotSpec band_spec;
                band_spec.FillColor = ThemePalette::TextSecondary;
                band_spec.FillAlpha = 0.10f;
                ImPlot::PlotShaded("95% Bartlett Band", lags.data(), lo_b.data(), hi_b.data(), static_cast<int>(L), band_spec);

                ImPlotSpec bar_spec;
                bar_spec.FillColor = col;
                bar_spec.FillAlpha = 0.78f;
                bar_spec.LineColor = col;
                ImPlot::PlotBars(title, lags.data(), corr.data(), static_cast<int>(L), 0.45, bar_spec);
                drawPlotHoverDots(lags.data(), L,
                                  {{"Correlation", corr.data(), L, col, "", "", 4, nullptr}},
                                  false, "Lag", "", 0);
            }
            ImPlot::EndPlot();
        }
    };

    drawCorrelogram("Autocorrelation Function (ACF)", ec.acf, ThemePalette::Cobalt);
    if (side_by_side) ImGui::SameLine(0.0f, gap);
    drawCorrelogram("Partial Autocorrelation Function (PACF)", ec.pacf, ThemePalette::Violet);

    ImGui::Spacing();
    drawSectionHeader("STATIONARITY, AUTOCORRELATION & HETEROSKEDASTICITY TESTS", ec.stationarity_verdict.c_str());

    if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
    const ImGuiTableFlags tflags = ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg |
                                   ImGuiTableFlags_BordersOuter | ImGuiTableFlags_BordersInnerH |
                                   ImGuiTableFlags_SizingStretchProp;
    if (ImGui::BeginTable("##EconTestsTbl", 6, tflags, ImVec2(0.0f, 0.0f))) {
        ImGui::TableSetupColumn("Diagnostic Test", ImGuiTableColumnFlags_WidthStretch, 2.0f);
        ImGui::TableSetupColumn("Statistic", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("p-Value", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("5% Critical", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("Lags / Spec", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("Interpretation", ImGuiTableColumnFlags_WidthStretch, 2.0f);
        ImGui::TableHeadersRow();

        auto addRow = [&](const char* name, bool ok, double stat, const std::string& pval_str, const std::string& crit,
                          const std::string& spec, const char* interp, const ImVec4& col) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted(name);
            ImGui::TableSetColumnIndex(1); ImGui::TextUnformatted(ok ? fmtNum(stat, 4).c_str() : "N/A");
            ImGui::TableSetColumnIndex(2); ImGui::TextUnformatted(ok ? pval_str.c_str() : "N/A");
            ImGui::TableSetColumnIndex(3); ImGui::TextUnformatted(ok ? crit.c_str() : "-");
            ImGui::TableSetColumnIndex(4); ImGui::TextUnformatted(ok ? spec.c_str() : "-");
            ImGui::TableSetColumnIndex(5);
            ImGui::PushStyleColor(ImGuiCol_Text, ok ? col : ThemePalette::TextMuted);
            ImGui::TextUnformatted(ok ? interp : "Unavailable");
            ImGui::PopStyleColor();
        };

        addRow("ADF Unit Root (Constant)", ec.adf_const.ok, ec.adf_const.statistic, fmtAdfPval(ec.adf_const.p_value),
               fmtNum(ec.adf_const.crit_5pct, 3), "p=" + std::to_string(ec.adf_const.selected_lags),
               ec.adf_const.stationary_5pct ? "Reject Unit Root (Stationary)" : "Unit Root Likely (Diff Needed)",
               ec.adf_const.stationary_5pct ? ThemePalette::MintTeal : ThemePalette::Amber);

        addRow("ADF Unit Root (Const+Trend)", ec.adf_trend.ok, ec.adf_trend.statistic, fmtAdfPval(ec.adf_trend.p_value),
               fmtNum(ec.adf_trend.crit_5pct, 3), "p=" + std::to_string(ec.adf_trend.selected_lags),
               ec.adf_trend.stationary_5pct ? "Trend-Stationary" : "Stochastic Trend",
               ec.adf_trend.stationary_5pct ? ThemePalette::MintTeal : ThemePalette::Amber);

        addRow("KPSS Level Stationarity", ec.kpss_level.ok, ec.kpss_level.statistic, fmtKpssPval(ec.kpss_level.p_value),
               fmtNum(ec.kpss_level.crit_5pct, 3), "bw=" + std::to_string(ec.kpss_level.bandwidth_lags),
               ec.kpss_level.stationary_5pct ? "Level Stationary (H0 Held)" : "Reject Level Stationarity",
               ec.kpss_level.stationary_5pct ? ThemePalette::MintTeal : ThemePalette::CoralRose);

        addRow("KPSS Trend Stationarity", ec.kpss_trend.ok, ec.kpss_trend.statistic, fmtKpssPval(ec.kpss_trend.p_value),
               fmtNum(ec.kpss_trend.crit_5pct, 3), "bw=" + std::to_string(ec.kpss_trend.bandwidth_lags),
               ec.kpss_trend.stationary_5pct ? "Trend Stationary (H0 Held)" : "Reject Trend Stationarity",
               ec.kpss_trend.stationary_5pct ? ThemePalette::MintTeal : ThemePalette::CoralRose);

        addRow("Ljung-Box Q-Test", ec.ljung_box.ok, ec.ljung_box.q_stat, fmtNum(ec.ljung_box.p_value, 4),
               "alpha=0.05", "lags=" + std::to_string(ec.ljung_box.lags),
               ec.ljung_box.autocorrelation_detected ? "Significant Serial Correlation" : "White Noise Residuals",
               ec.ljung_box.autocorrelation_detected ? ThemePalette::Amber : ThemePalette::MintTeal);

        addRow("Engle ARCH-LM Test", ec.arch_lm.ok, ec.arch_lm.lm_stat, fmtNum(ec.arch_lm.p_value, 4),
               "alpha=0.05", "q=" + std::to_string(ec.arch_lm.lags),
               ec.arch_lm.arch_effects_detected ? "Volatility Clustering (Use GARCH)" : "No Significant ARCH Effects",
               ec.arch_lm.arch_effects_detected ? ThemePalette::CoralRose : ThemePalette::MintTeal);

        const bool dw_ok = std::isfinite(ec.durbin_watson);
        const char* dw_msg = (ec.durbin_watson < 1.5) ? "Positive Autocorrelation"
                             : (ec.durbin_watson > 2.5 ? "Negative Autocorrelation" : "Near Uncorrelated (~2.0)");
        const ImVec4 dw_col = (ec.durbin_watson >= 1.5 && ec.durbin_watson <= 2.5)
                                  ? ThemePalette::MintTeal : ThemePalette::Amber;
        addRow("Durbin-Watson Statistic", dw_ok, ec.durbin_watson, "N/A",
               "[1.5, 2.5]", "lag=1", dw_msg, dw_col);

        ImGui::EndTable();
    }
    if (appFonts().mono_regular) ImGui::PopFont();
}

void drawVolatilityTab(const AppState& state) {
    const auto& fl = state.forecast;
    const auto& active_v = (fl.active_vol_model == 0)
                               ? fl.vol_ewma
                               : (fl.active_vol_model == 1 ? fl.vol_garch : fl.vol_gjr);
    if (!active_v.converged) {
        ImGui::TextDisabled("Volatility models need at least 20 observations. Click 'Refit Volatility' in the right panel.");
        return;
    }

    const float avail_w = ImGui::GetContentRegionAvail().x;
    const float avail_h = ImGui::GetContentRegionAvail().y;
    const float plot_h = std::max(dp(200.0f), avail_h * 0.56f);
    const float gap = dp(8.0f);
    const bool side_by_side = (avail_w >= dp(640.0f));
    const float left_w = side_by_side ? avail_w * 0.60f : avail_w;
    const float right_w = side_by_side ? (avail_w - left_w - gap) : avail_w;
    const float lw = std::max(1.5f, 1.85f * uiScale());

    // Subplot 1: Conditional Annualized Volatility History + Forward Curve
    if (beginInteractivePlot("Conditional Annualized Volatility (%) - EWMA / GARCH / GJR-GARCH",
                          ImVec2(left_w, plot_h), ImPlotFlags_Crosshairs)) {
        ImPlot::SetupAxes("Return Period", "Ann. Volatility (%)", ImPlotAxisFlags_None, ImPlotAxisFlags_None);
        const size_t n = active_v.cond_ann_vol.size();
        const size_t H = active_v.forecast_ann_vol.size();

        struct PlottedVol {
            std::string name;
            ImVec4 col;
            std::vector<double> hx;
            std::vector<double> hy;
        };
        std::vector<PlottedVol> vlist;
        auto plotVolModel = [&](const quant::VolatilityModelResult& vm, const ImVec4& col, float weight) {
            if (!vm.converged || vm.cond_ann_vol.empty()) return;
            PlottedVol pv;
            pv.name = vm.model_name;
            pv.col = col;
            pv.hx.resize(vm.cond_ann_vol.size());
            pv.hy.resize(vm.cond_ann_vol.size());
            for (size_t i = 0; i < pv.hx.size(); ++i) {
                pv.hx[i] = static_cast<double>(i);
                pv.hy[i] = vm.cond_ann_vol[i] * 100.0;
            }
            ImPlotSpec s;
            s.LineColor = col;
            s.LineWeight = weight;
            ImPlot::PlotLine(vm.model_name.c_str(), pv.hx.data(), pv.hy.data(), static_cast<int>(pv.hx.size()), s);
            vlist.push_back(std::move(pv));
        };

        plotVolModel(fl.vol_ewma, ThemePalette::Violet, fl.active_vol_model == 0 ? lw * 1.2f : lw * 0.7f);
        plotVolModel(fl.vol_garch, ThemePalette::Cobalt, fl.active_vol_model == 1 ? lw * 1.2f : lw * 0.7f);
        plotVolModel(fl.vol_gjr, ThemePalette::CoralRose, fl.active_vol_model == 2 ? lw * 1.2f : lw * 0.7f);

        std::vector<double> fx, fy;
        if (H > 0 && n > 0) {
            fx.resize(H + 1);
            fy.resize(H + 1);
            fx[0] = static_cast<double>(n - 1);
            fy[0] = active_v.cond_ann_vol.back() * 100.0;
            for (size_t h = 0; h < H; ++h) {
                fx[h + 1] = static_cast<double>(n + h);
                fy[h + 1] = active_v.forecast_ann_vol[h] * 100.0;
            }
            ImPlotSpec fs;
            fs.LineColor = ThemePalette::Amber;
            fs.LineWeight = lw * 1.25f;
            ImPlot::PlotLine((active_v.model_name + " Forecast").c_str(), fx.data(), fy.data(), static_cast<int>(H + 1), fs);
        }

        if (ImPlot::IsPlotHovered()) {
            const ImPlotPoint mp = ImPlot::GetPlotMousePos();
            std::vector<HoverSeries> hs;
            if (!fx.empty() && mp.x >= fx.front()) {
                hs.push_back({"Forward Vol", fy.data(), fy.size(), ThemePalette::Amber, "", "%", 2, fx.data()});
            } else {
                for (const auto& pv : vlist) {
                    hs.push_back({pv.name.c_str(), pv.hy.data(), pv.hy.size(), pv.col, "", "%", 2, pv.hx.data()});
                }
            }
            drawPlotHoverDots(nullptr, 0, hs, false, "Period", "", 0);
        }
        ImPlot::EndPlot();
    }

    if (side_by_side) ImGui::SameLine(0.0f, gap);

    // Subplot 2: Forward Volatility Cone (Forecast Term Structure vs Realized Quantiles)
    if (beginInteractivePlot("Forward Volatility Cone (Realized P10-P90 vs Forecast)",
                          ImVec2(right_w, plot_h), ImPlotFlags_Crosshairs)) {
        ImPlot::SetupAxes("Horizon (Periods)", "Ann. Vol (%)", ImPlotAxisFlags_None, ImPlotAxisFlags_None);
        if (!active_v.cones.empty()) {
            const size_t k = active_v.cones.size();
            std::vector<double> hx(k), fc(k), p10(k), p25(k), p50(k), p75(k), p90(k);
            for (size_t i = 0; i < k; ++i) {
                hx[i] = static_cast<double>(active_v.cones[i].horizon);
                fc[i] = active_v.cones[i].forecast_ann_vol * 100.0;
                p10[i] = active_v.cones[i].hist_p10 * 100.0;
                p25[i] = active_v.cones[i].hist_p25 * 100.0;
                p50[i] = active_v.cones[i].hist_p50 * 100.0;
                p75[i] = active_v.cones[i].hist_p75 * 100.0;
                p90[i] = active_v.cones[i].hist_p90 * 100.0;
            }
            ImPlotSpec outer;
            outer.FillColor = ThemePalette::Cobalt;
            outer.FillAlpha = 0.14f;
            ImPlot::PlotShaded("Realized P10-P90", hx.data(), p10.data(), p90.data(), static_cast<int>(k), outer);

            ImPlotSpec inner;
            inner.FillColor = ThemePalette::Cobalt;
            inner.FillAlpha = 0.25f;
            ImPlot::PlotShaded("Realized P25-P75", hx.data(), p25.data(), p75.data(), static_cast<int>(k), inner);

            ImPlotSpec med;
            med.LineColor = ThemePalette::MintTeal;
            med.LineWeight = lw * 0.85f;
            ImPlot::PlotLine("Realized Median", hx.data(), p50.data(), static_cast<int>(k), med);

            ImPlotSpec fcs;
            fcs.LineColor = ThemePalette::Amber;
            fcs.LineWeight = lw * 1.25f;
            fcs.Marker = ImPlotMarker_Circle;
            ImPlot::PlotLine("Model Forward Vol", hx.data(), fc.data(), static_cast<int>(k), fcs);

            drawPlotHoverDots(hx.data(), k, {
                {"Model Forward Vol", fc.data(), k, ThemePalette::Amber, "", "%", 2, nullptr},
                {"Realized Median", p50.data(), k, ThemePalette::MintTeal, "", "%", 2, nullptr},
                {"Realized P90", p90.data(), k, ThemePalette::Cobalt, "", "%", 2, nullptr},
                {"Realized P10", p10.data(), k, ThemePalette::Cobalt, "", "%", 2, nullptr}
            }, false, "Horizon", "p", 0);
        }
        ImPlot::EndPlot();
    }

    ImGui::Spacing();
    const std::string vol_hdr_hint =
        (fl.vol_garch.converged && !fl.vol_garch.solver_name.empty() ? (fl.vol_garch.solver_name + "  |  ") : "") +
        std::string(fl.vol_converted_from_levels ? "Log Returns (auto)" : "Raw Returns");
    drawSectionHeader("VOLATILITY MODEL PARAMETERS (QML HESSIAN SE IN PARENS)", vol_hdr_hint.c_str());

    if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
    if (ImGui::BeginTable("##VolParamsTbl", 9,
                          ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuter | ImGuiTableFlags_BordersInnerH |
                              ImGuiTableFlags_SizingStretchSame,
                          ImVec2(0.0f, 0.0f))) {
        ImGui::TableSetupColumn("Model");
        ImGui::TableSetupColumn("omega");
        ImGui::TableSetupColumn("alpha (SE)");
        ImGui::TableSetupColumn("beta (SE)");
        ImGui::TableSetupColumn("gamma (SE)");
        ImGui::TableSetupColumn("Persistence");
        ImGui::TableSetupColumn("Long-Run Vol");
        ImGui::TableSetupColumn("Half-Life");
        ImGui::TableSetupColumn("AIC");
        ImGui::TableHeadersRow();

        auto fmtParamSe = [](double val, double se) -> std::string {
            if (std::isfinite(se)) return fmtNum(val, 4) + " (" + fmtNum(se, 3) + ")";
            return fmtNum(val, 4);
        };

        auto rowV = [&](const quant::VolatilityModelResult& v) {
            if (!v.converged) return;
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted(v.model_name.c_str());
            ImGui::TableSetColumnIndex(1); ImGui::Text("%.2e", v.omega);
            ImGui::TableSetColumnIndex(2); ImGui::TextUnformatted(fmtParamSe(v.alpha, v.se_alpha).c_str());
            ImGui::TableSetColumnIndex(3); ImGui::TextUnformatted(fmtParamSe(v.beta, v.se_beta).c_str());
            ImGui::TableSetColumnIndex(4);
            ImGui::PushStyleColor(ImGuiCol_Text, v.gamma > 0.02 ? ThemePalette::CoralRose : ThemePalette::TextSecondary);
            ImGui::TextUnformatted(fmtParamSe(v.gamma, v.se_gamma).c_str());
            ImGui::PopStyleColor();
            ImGui::TableSetColumnIndex(5); ImGui::TextUnformatted(fmtNum(v.persistence, 4).c_str());
            ImGui::TableSetColumnIndex(6); ImGui::Text("%.2f%%", v.unconditional_ann_vol * 100.0);
            ImGui::TableSetColumnIndex(7);
            if (std::isfinite(v.half_life_periods)) ImGui::Text("%.1f", v.half_life_periods);
            else ImGui::TextUnformatted("Inf");
            ImGui::TableSetColumnIndex(8); ImGui::TextUnformatted(fmtNum(v.aic, 1).c_str());
        };
        rowV(fl.vol_ewma);
        rowV(fl.vol_garch);
        rowV(fl.vol_gjr);
        ImGui::EndTable();
    }
    if (appFonts().mono_regular) ImGui::PopFont();
}

void drawMonteCarloTab(AppState& state) {
    const auto& fl = state.forecast;
    const auto& mc = fl.mc_result;

    if (!mc.ok) {
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextSecondary);
        ImGui::TextWrapped(
            "Configure the stochastic dynamics (GBM, Merton Jump-Diffusion, Student-t Fat-Tails, or Stationary Block Bootstrap) "
            "and What-If stress shock sliders in the right panel, then run a 10,000-path simulation.");
        ImGui::PopStyleColor();
        ImGui::Spacing();
        if (ImGui::Button("Run 10,000-Path Stress Simulation", ImVec2(dp(260.0f), dp(34.0f)))) {
            state.runMonteCarloAsync();
        }
        return;
    }

    const float avail_w = ImGui::GetContentRegionAvail().x;
    const float avail_h = ImGui::GetContentRegionAvail().y;
    const float gap = dp(8.0f);
    const float summary_h = dp(56.0f);
    const float plot_h = std::max(dp(210.0f), avail_h - summary_h - dp(24.0f));
    const bool side_by_side = (avail_w >= dp(640.0f));
    const float left_w = side_by_side ? avail_w * 0.64f : avail_w;
    const float right_w = side_by_side ? (avail_w - left_w - gap) : avail_w;
    const float lw = std::max(1.5f, 1.9f * uiScale());

    // Compact Scenario Metrics Bar
    if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ThemePalette::CanvasBg);
    if (ImGui::BeginChild("##McSummaryStrip", ImVec2(-1.0f, summary_h), ImGuiChildFlags_Borders,
                          ImGuiWindowFlags_NoScrollbar)) {
        ImGui::Text("Process: %s   |   Paths: %d   |   Start: %s -> Shocked: %s",
                    mc.calibration_summary.c_str(), mc.num_paths,
                    fmtCompact(mc.start_level).c_str(), fmtCompact(mc.shocked_start_level).c_str());
        ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::MintTeal);
        ImGui::Text("Terminal Median: %s   |   P(Gain): %.1f%%",
                    fmtCompact(mc.terminal_median).c_str(), mc.prob_gain_pct);
        ImGui::PopStyleColor();
        ImGui::SameLine(0.0f, dp(18.0f));
        ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::CoralRose);
        ImGui::Text("95%% VaR: %+.2f%%   |   95%% CVaR (ES): %+.2f%%",
                    mc.terminal_var_95, mc.terminal_cvar_95);
        ImGui::PopStyleColor();
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
    if (appFonts().mono_regular) ImGui::PopFont();

    ImGui::Spacing();

    // Subplot 1: Monte Carlo Fan Chart + Sample Trajectories
    if (beginInteractivePlot("Monte Carlo Scenario Fan Chart (P05 / P25 / P50 / P75 / P95)",
                          ImVec2(left_w, plot_h), ImPlotFlags_Crosshairs)) {
        ImPlot::SetupAxes("Horizon Step", "Simulated Level", ImPlotAxisFlags_None, ImPlotAxisFlags_None);
        ImPlot::SetupAxisFormat(ImAxis_Y1, formatAxisCompact);
        const size_t k = mc.p50.size();
        std::vector<double> hx(k);
        for (size_t i = 0; i < k; ++i) hx[i] = static_cast<double>(i);

        ImPlotSpec band90;
        band90.FillColor = ThemePalette::Cobalt;
        band90.FillAlpha = 0.14f;
        ImPlot::PlotShaded("P05-P95 Envelope", hx.data(), mc.p05.data(), mc.p95.data(), static_cast<int>(k), band90);

        ImPlotSpec band50;
        band50.FillColor = ThemePalette::Cobalt;
        band50.FillAlpha = 0.28f;
        ImPlot::PlotShaded("P25-P75 Interquartile", hx.data(), mc.p25.data(), mc.p75.data(), static_cast<int>(k), band50);

        if (fl.show_mc_sample_paths) {
            for (size_t s = 0; s < mc.sample_paths.size(); ++s) {
                ImPlotSpec sp;
                sp.LineColor = ImVec4(0.655f, 0.545f, 0.980f, 0.22f);
                sp.LineWeight = 1.0f;
                sp.Flags = ImPlotItemFlags_NoLegend;
                ImPlot::PlotLine("##SamplePath", hx.data(), mc.sample_paths[s].data(), static_cast<int>(k), sp);
            }
        }

        ImPlotSpec med_spec;
        med_spec.LineColor = ThemePalette::Amber;
        med_spec.LineWeight = lw * 1.2f;
        ImPlot::PlotLine("Median Path (P50)", hx.data(), mc.p50.data(), static_cast<int>(k), med_spec);

        ImPlotSpec mean_spec;
        mean_spec.LineColor = ThemePalette::MintTeal;
        mean_spec.LineWeight = lw * 0.95f;
        ImPlot::PlotLine("Expected Mean", hx.data(), mc.mean_path.data(), static_cast<int>(k), mean_spec);

        ImPlotSpec tail_spec;
        tail_spec.LineColor = ThemePalette::CoralRose;
        tail_spec.LineWeight = lw * 0.9f;
        ImPlot::PlotLine("5th Percentile Tail", hx.data(), mc.p05.data(), static_cast<int>(k), tail_spec);

        drawPlotHoverDots(hx.data(), k, {
            {"Median (P50)", mc.p50.data(), k, ThemePalette::Amber, "", "", -1, nullptr},
            {"Expected Mean", mc.mean_path.data(), k, ThemePalette::MintTeal, "", "", -1, nullptr},
            {"95th Pct (P95)", mc.p95.data(), k, ThemePalette::Cobalt, "", "", -1, nullptr},
            {"5th Pct Tail", mc.p05.data(), k, ThemePalette::CoralRose, "", "", -1, nullptr}
        }, false, "Step", "", 0);

        ImPlot::EndPlot();
    }

    if (side_by_side) ImGui::SameLine(0.0f, gap);

    // Subplot 2: Terminal Distribution Histogram
    if (beginInteractivePlot("Terminal Value Distribution (Horizon End)",
                          ImVec2(right_w, plot_h), ImPlotFlags_Crosshairs)) {
        ImPlot::SetupAxes("Terminal Level", "% of Paths", ImPlotAxisFlags_None, ImPlotAxisFlags_None);
        ImPlot::SetupAxisFormat(ImAxis_X1, formatAxisCompact);
        ImPlot::SetupAxisFormat(ImAxis_Y1, "%.1f%%");
        if (!mc.terminal_bin_centers.empty() && mc.terminal_bin_pct.size() == mc.terminal_bin_centers.size()) {
            ImPlotSpec bs;
            bs.FillColor = ThemePalette::MintTeal;
            bs.FillAlpha = 0.52f;
            bs.LineColor = ThemePalette::MintTeal;
            ImPlot::PlotBars("% of Paths",
                             mc.terminal_bin_centers.data(),
                             mc.terminal_bin_pct.data(),
                             static_cast<int>(mc.terminal_bin_centers.size()),
                             mc.terminal_bin_width * 0.9, bs);
            drawPlotHoverDots(mc.terminal_bin_centers.data(), mc.terminal_bin_centers.size(),
                              {{"Paths in Bin", mc.terminal_bin_pct.data(), mc.terminal_bin_pct.size(),
                                ThemePalette::MintTeal, "", "%", 2, nullptr}},
                              false, "Level", "", 2);
        }
        ImPlot::EndPlot();
    }
}

} // namespace

void drawForecastLabCenterWorkspace(AppState& state, float x, float y, float width, float height) {
    // Auto-initialize Forecast Lab on first visit or when dataset / target series changed
    if ((state.forecast.attempted_pipeline_gen != state.pipeline_generation ||
         state.forecast.attempted_series_name != state.selected_series_name) &&
        !state.working_table.empty() && !state.worker.status().busy) {
        state.runForecastAutoFitAsync();
    }

    ImGui::SetNextWindowPos(ImVec2(x, y));
    ImGui::SetNextWindowSize(ImVec2(width, height));

    ImGui::PushStyleColor(ImGuiCol_WindowBg, ThemePalette::CanvasBg);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(12.0f), dp(10.0f)));

    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                                   ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                                   ImGuiWindowFlags_NoSavedSettings;

    if (ImGui::Begin("##CenterForecastLab", nullptr, flags)) {
        const auto& fl = state.forecast;
        const auto& fc = fl.active_forecast;
        const auto& ec = fl.econ;

        // ------------------------------------------------------------------
        // 1. Adaptive 5-Card KPI Strip
        // ------------------------------------------------------------------
        const float kKpiH = dp(80.0f);
        const float gap = dp(8.0f);
        const float avail_w = ImGui::GetContentRegionAvail().x;
        const float card_w = std::max(dp(96.0f), (avail_w - 4.0f * gap) / 5.0f);

        const std::string k1_val = fc.converged ? fc.model_name : "Pending Fit";
        const std::string k1_sub = std::isfinite(fc.aic)
                                       ? ("AIC: " + fmtNum(fc.aic, 1) + " | BIC: " + fmtNum(fc.bic, 1))
                                       : (fl.fitted_series_name.empty() ? "Select target" : fl.fitted_series_name);

        const std::string k2_val = (fc.converged && !fc.point_forecast.empty())
                                       ? fmtCompact(fc.point_forecast.back())
                                       : "-";
        const std::string k2_sub = (fc.converged && !fc.lower_95.empty() && !fc.upper_95.empty())
                                       ? ("95%: [" + fmtCompact(fc.lower_95.back()) + ", " + fmtCompact(fc.upper_95.back()) + "]")
                                       : ("H = " + std::to_string(fl.horizon));

        std::string k3_val = "Run CV";
        std::string k3_sub = "Click Run All & Compare";
        if (fl.leaderboard.ok && !fl.leaderboard.entries.empty()) {
            const auto& best = fl.leaderboard.entries.front();
            k3_val = fmtCompact(best.rmse);
            k3_sub = "MASE: " + fmtNum(best.mase, 2) + " | Dir: " + fmtNum(best.directional_acc_pct, 0) + "%";
        } else if (fc.converged && std::isfinite(fc.sigma2)) {
            k3_val = fmtCompact(std::sqrt(fc.sigma2));
            k3_sub = "In-Sample Residual SD";
        }

        std::string k4_val = "-";
        if (ec.adf_const.ok && ec.kpss_level.ok) {
            k4_val = "ADF " + fmtAdfPvalCompact(ec.adf_const.p_value) + " | KPSS " + fmtKpssPvalCompact(ec.kpss_level.p_value);
        } else if (ec.adf_const.ok) {
            k4_val = "ADF p " + fmtAdfPval(ec.adf_const.p_value);
        } else if (ec.kpss_level.ok) {
            k4_val = "KPSS p " + fmtKpssPval(ec.kpss_level.p_value);
        }
        const std::string k4_sub = ec.stationarity_verdict;
        const ImVec4 k4_col = (ec.adf_const.ok && ec.adf_const.stationary_5pct && ec.kpss_level.stationary_5pct)
                                  ? ThemePalette::MintTeal
                                  : ThemePalette::Amber;

        const quant::VolatilityModelResult* v_sel = &fl.vol_ewma;
        if (fl.active_vol_model == 1) v_sel = &fl.vol_garch;
        else if (fl.active_vol_model == 2) v_sel = &fl.vol_gjr;
        bool vol_fallback = false;
        if (!v_sel->converged) {
            if (fl.vol_gjr.converged) { v_sel = &fl.vol_gjr; vol_fallback = true; }
            else if (fl.vol_garch.converged) { v_sel = &fl.vol_garch; vol_fallback = true; }
            else if (fl.vol_ewma.converged) { v_sel = &fl.vol_ewma; vol_fallback = true; }
        }
        const std::string k5_val = (v_sel->converged && !v_sel->forecast_ann_vol.empty())
                                       ? (fmtNum(v_sel->forecast_ann_vol.front() * 100.0, 1) + "%")
                                       : "-";
        const std::string k5_sub = v_sel->converged
                                       ? (v_sel->model_name + (vol_fallback ? " (auto)" : "") +
                                          " | p=" + fmtNum(v_sel->persistence, 2))
                                       : "GARCH / EWMA Vol";

        drawKpiCard("##fl_kpi1", "ACTIVE FORECASTER", k1_val, k1_sub, ThemePalette::Cobalt, card_w, kKpiH);
        ImGui::SameLine(0.0f, gap);
        drawKpiCard("##fl_kpi2", "TERMINAL FORECAST", k2_val, k2_sub, ThemePalette::Amber, card_w, kKpiH);
        ImGui::SameLine(0.0f, gap);
        drawKpiCard("##fl_kpi3", fl.leaderboard.ok ? "BEST OOS RMSE" : "RESIDUAL SIGMA", k3_val, k3_sub, ThemePalette::MintTeal, card_w, kKpiH);
        ImGui::SameLine(0.0f, gap);
        drawKpiCard("##fl_kpi4", "STATIONARITY (ADF/KPSS)", k4_val, k4_sub, k4_col, card_w, kKpiH);
        ImGui::SameLine(0.0f, gap);
        drawKpiCard("##fl_kpi5", "COND. VOLATILITY (ANN)", k5_val, k5_sub, ThemePalette::CoralRose, card_w, kKpiH);

        ImGui::Spacing();

        // ------------------------------------------------------------------
        // 2. Sub-View Segmented Navigation
        // ------------------------------------------------------------------
        static constexpr std::array<const char*, 5> kSubTabs = {
            "Forecast & Fan Chart",
            "Model Leaderboard (CV)",
            "Econometric Diagnostics",
            "Volatility & Cones",
            "Monte Carlo & Stress"
        };
        for (int i = 0; i < static_cast<int>(kSubTabs.size()); ++i) {
            if (i > 0) ImGui::SameLine(0.0f, dp(6.0f));
            const bool active = (state.forecast.active_subtab == i);
            if (active) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.157f, 0.255f, 0.431f, 1.00f));
                ImGui::PushStyleColor(ImGuiCol_Border, ThemePalette::Cobalt);
                ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextPrimary);
            } else {
                ImGui::PushStyleColor(ImGuiCol_Button, ThemePalette::CardBg);
                ImGui::PushStyleColor(ImGuiCol_Border, ThemePalette::Hairline);
                ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextSecondary);
            }
            if (ImGui::Button(kSubTabs[static_cast<size_t>(i)])) {
                state.forecast.active_subtab = i;
                if (i == 4 && !state.forecast.mc_result.ok && !state.worker.status().busy) {
                    state.runMonteCarloAsync();
                }
            }
            ImGui::PopStyleColor(3);
        }

        ImGui::Spacing();

        // ------------------------------------------------------------------
        // 3. Active Sub-View Canvas Card
        // ------------------------------------------------------------------
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ThemePalette::CardBg);
        ImGui::PushStyleColor(ImGuiCol_Border, ThemePalette::Hairline);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(10.0f), dp(10.0f)));
        if (ImGui::BeginChild("##ForecastMainCard", ImVec2(-1.0f, -1.0f), ImGuiChildFlags_Borders)) {
            switch (state.forecast.active_subtab) {
                case 0: drawForecastFanTab(state); break;
                case 1: drawLeaderboardTab(state); break;
                case 2: drawEconometricsTab(state); break;
                case 3: drawVolatilityTab(state); break;
                case 4: drawMonteCarloTab(state); break;
                default: break;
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

void drawForecastLabRightPanel(AppState& state, float x, float y, float width, float height) {
    ImGui::SetNextWindowPos(ImVec2(x, y));
    ImGui::SetNextWindowSize(ImVec2(width, height));

    ImGui::PushStyleColor(ImGuiCol_WindowBg, ThemePalette::CardBg);
    ImGui::PushStyleColor(ImGuiCol_Border, ThemePalette::Hairline);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(12.0f), dp(10.0f)));

    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                                   ImGuiWindowFlags_NoSavedSettings;

    if (ImGui::Begin("##RightForecastPanel", nullptr, flags)) {
        auto& fl = state.forecast;

        // 1. Background Compute Engine Status
        const auto wstat = state.worker.status();
        drawSectionHeader("COMPUTE ENGINE");
        if (wstat.busy) {
            ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::Amber);
            ImGui::TextWrapped("%s", wstat.active_label.c_str());
            ImGui::PopStyleColor();
            ImGui::PushStyleColor(ImGuiCol_PlotHistogram, ThemePalette::Cobalt);
            ImGui::ProgressBar(wstat.progress, ImVec2(-dp(72.0f), dp(16.0f)));
            ImGui::PopStyleColor();
            ImGui::SameLine();
            if (ImGui::SmallButton("Cancel")) state.worker.cancelActive();
        } else {
            drawPillBadge("READY", ThemePalette::MintTeal);
            ImGui::SameLine(0.0f, dp(8.0f));
            ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextSecondary);
            ImGui::TextUnformatted("Forecast worker idle");
            ImGui::PopStyleColor();
        }

        ImGui::Spacing();

        // 2. Primary Action Buttons
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.157f, 0.278f, 0.490f, 1.00f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.200f, 0.345f, 0.600f, 1.00f));
        ImGui::PushStyleColor(ImGuiCol_Border, ThemePalette::Cobalt);
        if (ImGui::Button("Run Active Model", ImVec2(-1.0f, dp(30.0f)))) {
            state.runForecastAutoFitAsync();
        }
        ImGui::PopStyleColor(3);

        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.320f, 0.220f, 0.065f, 1.00f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.420f, 0.290f, 0.085f, 1.00f));
        ImGui::PushStyleColor(ImGuiCol_Border, ThemePalette::Amber);
        if (ImGui::Button("Run All & Compare", ImVec2(-1.0f, dp(30.0f)))) {
            state.runForecastLeaderboardAsync();
        }
        ImGui::PopStyleColor(3);

        ImGui::Spacing();
        ImGui::Spacing();

        // 3. Model & Horizon Controls
        drawSectionHeader("MODEL CONFIGURATION");
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::BeginCombo("##ModelKind", quant::forecastModelLabel(fl.active_model))) {
            static constexpr quant::ForecastModelKind kModels[] = {
                quant::ForecastModelKind::Sarimax,
                quant::ForecastModelKind::AutoEts,
                quant::ForecastModelKind::Theta,
                quant::ForecastModelKind::ProphetAdditive,
                quant::ForecastModelKind::KalmanRts,
                quant::ForecastModelKind::RegularizedLinear,
                quant::ForecastModelKind::NativeGbdt,
                quant::ForecastModelKind::EnsembleStack
            };
            for (auto mk : kModels) {
                if (ImGui::Selectable(quant::forecastModelLabel(mk), fl.active_model == mk)) {
                    fl.active_model = mk;
                    if (const auto* cached = fl.leaderboard.findForecast(mk)) {
                        fl.active_forecast = *cached;
                    } else {
                        state.runForecastAutoFitAsync();
                    }
                }
            }
            ImGui::EndCombo();
        }

        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderInt("##Horizon", &fl.horizon, 4, 120, "Horizon = %d steps")) {
            fl.leaderboard = quant::LeaderboardReport{};
        }
        ImGui::Checkbox("Auto Seasonal Period", &fl.auto_seasonal_period);
        if (!fl.auto_seasonal_period) {
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::SliderInt("##SeasPer", &fl.seasonal_period, 1, 52, "Seasonality m = %d");
        }
        ImGui::Checkbox("Include Exogenous Features", &fl.use_exogenous);
        ImGui::Checkbox("Show In-Sample Fitted", &fl.show_fitted_overlay);

        // Contextual model hyperparameters
        ImGui::Spacing();
        if (fl.active_model == quant::ForecastModelKind::Sarimax) {
            drawSectionHeader("SARIMA / SARIMAX PARAMS");
            ImGui::Checkbox("Auto-Select (p,d,q) by AICc", &fl.sarimax_cfg.auto_order);
            if (!fl.sarimax_cfg.auto_order) {
                ImGui::SliderInt("AR (p)", &fl.sarimax_cfg.p, 0, 4);
                ImGui::SliderInt("Diff (d)", &fl.sarimax_cfg.d, 0, 2);
                ImGui::SliderInt("MA (q)", &fl.sarimax_cfg.q, 0, 3);
                ImGui::SliderInt("Seas AR (P)", &fl.sarimax_cfg.P, 0, 2);
                ImGui::SliderInt("Seas Diff (D)", &fl.sarimax_cfg.D, 0, 1);
                ImGui::SliderInt("Seas MA (Q)", &fl.sarimax_cfg.Q, 0, 1);
            }
        } else if (fl.active_model == quant::ForecastModelKind::AutoEts) {
            drawSectionHeader("AUTO-ETS OPTIONS");
            ImGui::Checkbox("Allow Damped Trend", &fl.ets_cfg.allow_damped);
            ImGui::Checkbox("Allow Multiplicative Season", &fl.ets_cfg.allow_multiplicative);
        } else if (fl.active_model == quant::ForecastModelKind::ProphetAdditive) {
            drawSectionHeader("PROPHET ADDITIVE PARAMS");
            ImGui::SliderInt("Changepoints", &fl.prophet_cfg.num_changepoints, 0, 20);
            ImGui::SliderInt("Fourier Order K", &fl.prophet_cfg.fourier_order, 1, 6);
            float reg = static_cast<float>(fl.prophet_cfg.changepoint_reg);
            if (ImGui::SliderFloat("Trend Reg", &reg, 0.01f, 2.0f, "%.2f")) {
                fl.prophet_cfg.changepoint_reg = reg;
            }
        } else if (fl.active_model == quant::ForecastModelKind::KalmanRts) {
            drawSectionHeader("KALMAN STATE SPACE");
            ImGui::SliderInt("Harmonics", &fl.kalman_cfg.max_harmonics, 1, 3);
            ImGui::Checkbox("Show RTS Smoother", &fl.show_kalman_smoother);
        } else if (fl.active_model == quant::ForecastModelKind::RegularizedLinear) {
            drawSectionHeader("ELASTIC NET / RIDGE / LASSO");
            ImGui::SliderInt("Lags", &fl.enet_cfg.num_lags, 2, 20);
            float l1 = static_cast<float>(fl.enet_cfg.l1_ratio);
            if (ImGui::SliderFloat("L1 Ratio", &l1, 0.0f, 1.0f, "%.2f (0=Ridge,1=Lasso)")) {
                fl.enet_cfg.l1_ratio = l1;
            }
            float al = static_cast<float>(fl.enet_cfg.alpha);
            if (ImGui::SliderFloat("Alpha", &al, 0.001f, 0.50f, "%.3f")) {
                fl.enet_cfg.alpha = al;
            }
            ImGui::Checkbox("Auto-Difference", &fl.enet_cfg.use_differencing);
        } else if (fl.active_model == quant::ForecastModelKind::NativeGbdt) {
            drawSectionHeader("NATIVE C++ GBDT");
            ImGui::SliderInt("Trees", &fl.gbdt_cfg.n_estimators, 15, 150);
            ImGui::SliderInt("Max Depth", &fl.gbdt_cfg.max_depth, 1, 5);
            ImGui::SliderInt("Lags", &fl.gbdt_cfg.num_lags, 2, 16);
            float lr = static_cast<float>(fl.gbdt_cfg.learning_rate);
            if (ImGui::SliderFloat("Learn Rate", &lr, 0.02f, 0.30f, "%.2f")) {
                fl.gbdt_cfg.learning_rate = lr;
            }
            ImGui::Checkbox("Auto-Difference", &fl.gbdt_cfg.use_differencing);
        }

        // Context-aware collapsible sections (auto-expand the section matching the active center sub-tab)
        static int prev_subtab = -1;
        const bool subtab_changed = (fl.active_subtab != prev_subtab);
        prev_subtab = fl.active_subtab;

        ImGui::Spacing();
        if (subtab_changed) {
            ImGui::SetNextItemOpen(fl.active_subtab == 1, ImGuiCond_Always);
        }
        if (ImGui::CollapsingHeader("Walk-Forward CV", ImGuiTreeNodeFlags_None)) {
            ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextSecondary);
            ImGui::TextUnformatted("CV Folds");
            ImGui::PopStyleColor();
            ImGui::SameLine();

            const float btn_h = ImGui::GetFrameHeight();
            const float step_w = dp(24.0f);
            if (ImGui::Button("-##CvFoldsDec", ImVec2(step_w, btn_h))) {
                fl.cv_folds = std::max(1, fl.cv_folds - 1);
            }
            ImGui::SameLine(0.0f, dp(4.0f));
            if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
            ImGui::Text("%2d", fl.cv_folds);
            if (appFonts().mono_regular) ImGui::PopFont();
            ImGui::SameLine(0.0f, dp(4.0f));
            if (ImGui::Button("+##CvFoldsInc", ImVec2(step_w, btn_h))) {
                fl.cv_folds = std::min(10, fl.cv_folds + 1);
            }

            static constexpr int kFoldPresets[] = {3, 5, 10};
            for (int p : kFoldPresets) {
                ImGui::SameLine(0.0f, dp(4.0f));
                const bool active = (fl.cv_folds == p);
                if (active) {
                    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.157f, 0.255f, 0.431f, 1.00f));
                    ImGui::PushStyleColor(ImGuiCol_Border, ThemePalette::Cobalt);
                }
                char plbl[16];
                std::snprintf(plbl, sizeof(plbl), "%d##CvP%d", p, p);
                if (ImGui::Button(plbl, ImVec2(dp(28.0f), btn_h))) {
                    fl.cv_folds = p;
                }
                if (active) ImGui::PopStyleColor(2);
            }

            ImGui::SetNextItemWidth(-1.0f);
            ImGui::SliderInt("##CvHorizon", &fl.cv_horizon, 3, 24, "CV Horizon = %d steps");
        }

        ImGui::Spacing();
        if (subtab_changed) {
            ImGui::SetNextItemOpen(fl.active_subtab == 3, ImGuiCond_Always);
        }
        if (ImGui::CollapsingHeader("Volatility Engine", ImGuiTreeNodeFlags_None)) {
            static const char* kVolModels[] = {"EWMA (RiskMetrics)", "GARCH(1,1)", "GJR-GARCH(1,1)"};
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::Combo("##VolMod", &fl.active_vol_model, kVolModels, 3);
            float lam = static_cast<float>(fl.ewma_lambda);
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::SliderFloat("##EwmaLam", &lam, 0.80f, 0.99f, "EWMA lambda = %.2f")) {
                fl.ewma_lambda = lam;
            }
            if (ImGui::Button("Refit Volatility Suite", ImVec2(-1.0f, 0.0f))) {
                fl.active_subtab = 3;
                state.runVolatilitySuiteAsync();
            }
        }

        ImGui::Spacing();
        if (subtab_changed) {
            ImGui::SetNextItemOpen(fl.active_subtab == 4, ImGuiCond_Always);
        }
        if (ImGui::CollapsingHeader("Monte Carlo & What-If Shocks", ImGuiTreeNodeFlags_None)) {
            static const char* kMcProcs[] = {
                "Geometric Brownian Motion",
                "Merton Jump-Diffusion",
                "Student-t Fat-Tails",
                "Stationary Block Bootstrap"
            };
            int proc_i = static_cast<int>(fl.mc_cfg.process);
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::Combo("##McProc", &proc_i, kMcProcs, 4)) {
                fl.mc_cfg.process = static_cast<quant::MonteCarloProcess>(proc_i);
            }
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::SliderInt("##McPaths", &fl.mc_cfg.num_paths, 1000, 20000, "%d paths");

            float rate_bps = static_cast<float>(fl.mc_cfg.drift_shock_annual * 100.0);
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::SliderFloat("##DriftShock", &rate_bps, -25.0f, 25.0f, "Rate/Drift Shock: %+.1f%%/yr")) {
                fl.mc_cfg.drift_shock_annual = rate_bps * 0.01;
            }

            float vmult = static_cast<float>(fl.mc_cfg.vol_multiplier);
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::SliderFloat("##VolMult", &vmult, 0.50f, 3.00f, "Vol Multiplier: %.2fx")) {
                fl.mc_cfg.vol_multiplier = vmult;
            }

            float lshock = static_cast<float>(fl.mc_cfg.level_shock_pct * 100.0);
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::SliderFloat("##LvlShock", &lshock, -50.0f, 50.0f, "Rev/Price Shock: %+.0f%%")) {
                fl.mc_cfg.level_shock_pct = lshock * 0.01;
            }
            ImGui::Checkbox("Show Sample Paths", &fl.show_mc_sample_paths);

            if (ImGui::Button("Run Stress Simulation", ImVec2(-1.0f, dp(28.0f)))) {
                fl.active_subtab = 4;
                state.runMonteCarloAsync();
            }
        }

        // Active Model Diagnostics Footer
        if (fl.active_forecast.converged) {
            ImGui::Spacing();
            drawSectionHeader("FITTED MODEL SUMMARY");
            const float val_w = dp(110.0f);
            if (ImGui::BeginTable("##FitSummaryTbl", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH)) {
                ImGui::TableSetupColumn("Metric", ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthFixed, val_w);
                drawDiagRow("AIC", fmtNum(fl.active_forecast.aic, 2));
                drawDiagRow("BIC", fmtNum(fl.active_forecast.bic, 2));
                drawDiagRow("Log-Likelihood", fmtNum(fl.active_forecast.log_likelihood, 2));
                drawDiagRow("Residual Sigma", fmtNum(std::sqrt(std::max(0.0, fl.active_forecast.sigma2)), 4));
                drawDiagRow("ADF p-Value", fl.econ.adf_const.ok ? fmtAdfPval(fl.econ.adf_const.p_value) : "N/A");
                drawDiagRow("KPSS p-Value", fl.econ.kpss_level.ok ? fmtKpssPval(fl.econ.kpss_level.p_value) : "N/A");
                drawDiagRow("ARCH-LM p-Val", fl.econ.arch_lm.ok ? fmtNum(fl.econ.arch_lm.p_value, 4) : "N/A");
                ImGui::EndTable();
            }
        }
    }
    ImGui::End();

    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
}

} // namespace fiskal::ui
