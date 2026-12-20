#include "ui/RiskFactorsWorkspace.h"

#include "ui/Theme.h"

#include <imgui.h>
#include <implot.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace fiskal::ui {

namespace {

std::string fmtPct(double frac, int prec = 2) {
    if (!std::isfinite(frac)) return "N/A";
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.*f%%", prec, frac * 100.0);
    return buf;
}

std::string fmtDec(double v, int prec = 3) {
    if (!std::isfinite(v)) return "N/A";
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.*f", prec, v);
    return buf;
}

void drawKvRow(const char* label, const std::string& val, const ImVec4* col = nullptr) {
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextSecondary);
    ImGui::TextUnformatted(label);
    ImGui::PopStyleColor();
    ImGui::TableSetColumnIndex(1);
    if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
    if (col) ImGui::PushStyleColor(ImGuiCol_Text, *col);
    const float tw = ImGui::CalcTextSize(val.c_str()).x;
    const float av = ImGui::GetContentRegionAvail().x;
    if (av > tw) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + av - tw);
    ImGui::TextUnformatted(val.c_str());
    if (col) ImGui::PopStyleColor();
    if (appFonts().mono_regular) ImGui::PopFont();
}

void drawPerformanceDrawdownTab(const AppState& state) {
    const auto& rk = state.risk;
    const auto& pm = rk.perf;
    if (!pm.ok) {
        ImGui::TextDisabled("Click 'Recompute Risk & Factors' to generate the institutional tearsheet.");
        return;
    }

    const float avail_h = ImGui::GetContentRegionAvail().y;
    const float eq_h = std::max(dp(160.0f), avail_h * 0.37f);
    const float dd_h = std::max(dp(120.0f), avail_h * 0.27f);
    const float lw = std::max(1.5f, 1.9f * uiScale());

    // 1. Cumulative Equity Curve vs Benchmark
    if (beginInteractivePlot(("Cumulative Growth ($1 Initial)  |  " + rk.target_name).c_str(),
                          ImVec2(-1.0f, eq_h), ImPlotFlags_Crosshairs)) {
        ImPlot::SetupAxes(rk.has_date_x ? "Date" : "Period", "Wealth ($)",
                          ImPlotAxisFlags_None, ImPlotAxisFlags_None);
        if (rk.has_date_x) ImPlot::SetupAxisScale(ImAxis_X1, ImPlotScale_Time);

        if (rk.ret_x.size() == pm.equity_curve.size()) {
            ImPlotSpec eq_s;
            eq_s.LineColor = ThemePalette::Cobalt;
            eq_s.LineWeight = lw;
            ImPlot::PlotLine(rk.target_name.c_str(), rk.ret_x.data(), pm.equity_curve.data(),
                             static_cast<int>(rk.ret_x.size()), eq_s);

            if (pm.benchmark_curve.size() == rk.ret_x.size()) {
                ImPlotSpec bm_s;
                bm_s.LineColor = ThemePalette::TextSecondary;
                bm_s.LineWeight = lw * 0.8f;
                ImPlot::PlotLine(("Benchmark: " + rk.benchmark_col_name).c_str(),
                                 rk.ret_x.data(), pm.benchmark_curve.data(),
                                 static_cast<int>(rk.ret_x.size()), bm_s);
            }

            std::vector<HoverSeries> hs;
            hs.push_back({rk.target_name.c_str(), pm.equity_curve.data(), pm.equity_curve.size(),
                          ThemePalette::Cobalt, "$", "", 3, nullptr});
            if (pm.benchmark_curve.size() == rk.ret_x.size()) {
                hs.push_back({rk.benchmark_col_name.c_str(), pm.benchmark_curve.data(), pm.benchmark_curve.size(),
                              ThemePalette::TextSecondary, "$", "", 3, nullptr});
            }
            drawPlotHoverDots(rk.ret_x.data(), rk.ret_x.size(), hs, rk.has_date_x, rk.has_date_x ? nullptr : "Period", "", 0);
        }
        ImPlot::EndPlot();
    }

    // 2. Underwater Drawdown Curve
    if (beginInteractivePlot("Underwater Drawdown (%)", ImVec2(-1.0f, dd_h), ImPlotFlags_Crosshairs)) {
        ImPlot::SetupAxes(rk.has_date_x ? "Date" : "Period", "Drawdown (%)",
                          ImPlotAxisFlags_None, ImPlotAxisFlags_None);
        if (rk.has_date_x) ImPlot::SetupAxisScale(ImAxis_X1, ImPlotScale_Time);

        if (rk.ret_x.size() == pm.underwater_dd.size()) {
            std::vector<double> dd_pct(pm.underwater_dd.size());
            for (size_t i = 0; i < dd_pct.size(); ++i) dd_pct[i] = pm.underwater_dd[i] * 100.0;

            ImPlotSpec fill_s;
            fill_s.FillColor = ThemePalette::CoralRose;
            fill_s.FillAlpha = 0.25f;
            ImPlot::PlotShaded("Drawdown", rk.ret_x.data(), dd_pct.data(), static_cast<int>(dd_pct.size()), 0.0, fill_s);

            ImPlotSpec line_s;
            line_s.LineColor = ThemePalette::CoralRose;
            line_s.LineWeight = lw * 0.9f;
            ImPlot::PlotLine("Drawdown", rk.ret_x.data(), dd_pct.data(), static_cast<int>(dd_pct.size()), line_s);

            drawPlotHoverDots(rk.ret_x.data(), rk.ret_x.size(),
                              {{"Drawdown", dd_pct.data(), dd_pct.size(), ThemePalette::CoralRose, "", "%", 2, nullptr}},
                              rk.has_date_x, rk.has_date_x ? nullptr : "Period", "", 0);
        }
        ImPlot::EndPlot();
    }

    ImGui::Spacing();
    drawSectionHeader("TOP-5 WORST DRAWDOWN EPISODES");
    if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
    if (ImGui::BeginTable("##TopDrawdowns", 7,
                          ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuter |
                              ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp,
                          ImVec2(0.0f, 0.0f))) {
        ImGui::TableSetupColumn("Rank", ImGuiTableColumnFlags_WidthFixed, dp(42.0f));
        ImGui::TableSetupColumn("Max DD");
        ImGui::TableSetupColumn("Peak Date");
        ImGui::TableSetupColumn("Trough Date");
        ImGui::TableSetupColumn("Recovery Date");
        ImGui::TableSetupColumn("Drop Len");
        ImGui::TableSetupColumn("Total Len");
        ImGui::TableHeadersRow();

        for (size_t i = 0; i < pm.top_drawdowns.size(); ++i) {
            const auto& d = pm.top_drawdowns[i];
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0); ImGui::Text("#%zu", i + 1);
            ImGui::TableSetColumnIndex(1);
            ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::CoralRose);
            ImGui::Text("%.2f%%", d.max_drawdown * 100.0);
            ImGui::PopStyleColor();
            ImGui::TableSetColumnIndex(2); ImGui::TextUnformatted(d.peak_date.c_str());
            ImGui::TableSetColumnIndex(3); ImGui::TextUnformatted(d.trough_date.c_str());
            ImGui::TableSetColumnIndex(4); ImGui::TextUnformatted(d.recovery_date.c_str());
            ImGui::TableSetColumnIndex(5); ImGui::Text("%zu", d.peak_to_trough_periods);
            ImGui::TableSetColumnIndex(6); ImGui::Text("%zu", d.total_duration_periods);
        }
        ImGui::EndTable();
    }
    if (appFonts().mono_regular) ImGui::PopFont();
}

void drawTailRiskTab(const AppState& state) {
    const auto& tr = state.risk.tail_risk;
    if (!tr.ok) {
        ImGui::TextDisabled("Insufficient return observations for VaR/CVaR tail risk suite.");
        return;
    }

    const float avail_h = ImGui::GetContentRegionAvail().y;
    const float plot_h = std::max(dp(190.0f), avail_h * 0.50f);
    const float lw = std::max(1.5f, 1.9f * uiScale());

    // 1. Loss Distribution Histogram + EVT Generalized Pareto Tail Overlay + 95%/99% VaR Markers
    if (beginInteractivePlot("Period Loss Distribution (-Return %) & EVT Peaks-Over-Threshold GPD Fit",
                          ImVec2(-1.0f, plot_h), ImPlotFlags_Crosshairs)) {
        ImPlot::SetupAxes("Period Loss (%)", "Density", ImPlotAxisFlags_None, ImPlotAxisFlags_None);
        std::vector<double> hx, hy, gx, gy;
        if (!tr.loss_hist_x.empty()) {
            hx.resize(tr.loss_hist_x.size());
            hy.resize(tr.loss_hist_density.size());
            for (size_t i = 0; i < hx.size(); ++i) {
                hx[i] = tr.loss_hist_x[i] * 100.0;
                hy[i] = tr.loss_hist_density[i] / 100.0;
            }
            ImPlotSpec bs;
            bs.FillColor = ThemePalette::Cobalt;
            bs.FillAlpha = 0.42f;
            bs.LineColor = ThemePalette::Cobalt;
            ImPlot::PlotBars("Empirical Loss Density", hx.data(), hy.data(),
                             static_cast<int>(hx.size()), tr.loss_bin_width * 92.0, bs);
        }
        if (!tr.gpd_curve_x.empty()) {
            gx.resize(tr.gpd_curve_x.size());
            gy.resize(tr.gpd_curve_density.size());
            for (size_t i = 0; i < gx.size(); ++i) {
                gx[i] = tr.gpd_curve_x[i] * 100.0;
                gy[i] = tr.gpd_curve_density[i] / 100.0;
            }
            ImPlotSpec gs;
            gs.LineColor = ThemePalette::CoralRose;
            gs.LineWeight = lw * 1.25f;
            ImPlot::PlotLine("EVT GPD Tail Fit", gx.data(), gy.data(), static_cast<int>(gx.size()), gs);
        }

        double var95 = tr.evt_pot.q95.var_loss * 100.0;
        double var99 = tr.evt_pot.q99.var_loss * 100.0;
        ImPlotSpec v95s;
        v95s.LineColor = ThemePalette::Amber;
        v95s.LineWeight = lw;
        ImPlot::PlotInfLines("EVT 95% VaR", &var95, 1, v95s);

        ImPlotSpec v99s;
        v99s.LineColor = ThemePalette::CoralRose;
        v99s.LineWeight = lw;
        ImPlot::PlotInfLines("EVT 99% VaR", &var99, 1, v99s);

        std::vector<HoverSeries> ths;
        if (!hx.empty()) ths.push_back({"Empirical Density", hy.data(), hy.size(), ThemePalette::Cobalt, "", "", 4, hx.data()});
        if (!gx.empty()) ths.push_back({"EVT GPD Tail", gy.data(), gy.size(), ThemePalette::CoralRose, "", "", 4, gx.data()});
        drawPlotHoverDots(nullptr, 0, ths, false, "Loss", "%", 2);

        ImPlot::EndPlot();
    }

    ImGui::Spacing();
    char gpd_hint[128];
    if (tr.gpd_fit.converged) {
        std::snprintf(gpd_hint, sizeof(gpd_hint), "GPD POT: u=%.2f%%, xi=%.3f, beta=%.4f (%zu exceedances)",
                      tr.gpd_fit.threshold_u * 100.0, tr.gpd_fit.shape_xi, tr.gpd_fit.scale_beta, tr.gpd_fit.n_exceedances);
    } else {
        std::snprintf(gpd_hint, sizeof(gpd_hint), "5-Method VaR & Expected Shortfall (Period Loss %%)");
    }
    drawSectionHeader("VALUE-AT-RISK (VaR) & EXPECTED SHORTFALL (CVaR) MATRIX", gpd_hint);

    if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
    if (ImGui::BeginTable("##VarCvarTbl", 7,
                          ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuter |
                              ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp,
                          ImVec2(0.0f, 0.0f))) {
        ImGui::TableSetupColumn("Methodology", ImGuiTableColumnFlags_WidthStretch, 2.0f);
        ImGui::TableSetupColumn("90% VaR");
        ImGui::TableSetupColumn("90% CVaR");
        ImGui::TableSetupColumn("95% VaR");
        ImGui::TableSetupColumn("95% CVaR");
        ImGui::TableSetupColumn("99% VaR");
        ImGui::TableSetupColumn("99% CVaR");
        ImGui::TableHeadersRow();

        auto rowM = [](const quant::TailRiskMethodRow& r, bool highlight) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            if (highlight) ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::Amber);
            ImGui::TextUnformatted(r.method_name.c_str());
            if (highlight) ImGui::PopStyleColor();
            ImGui::TableSetColumnIndex(1); ImGui::Text("%.2f%%", r.q90.var_loss * 100.0);
            ImGui::TableSetColumnIndex(2); ImGui::Text("%.2f%%", r.q90.cvar_loss * 100.0);
            ImGui::TableSetColumnIndex(3); ImGui::Text("%.2f%%", r.q95.var_loss * 100.0);
            ImGui::TableSetColumnIndex(4);
            ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::Amber);
            ImGui::Text("%.2f%%", r.q95.cvar_loss * 100.0);
            ImGui::PopStyleColor();
            ImGui::TableSetColumnIndex(5); ImGui::Text("%.2f%%", r.q99.var_loss * 100.0);
            ImGui::TableSetColumnIndex(6);
            ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::CoralRose);
            ImGui::Text("%.2f%%", r.q99.cvar_loss * 100.0);
            ImGui::PopStyleColor();
        };
        rowM(tr.historical, false);
        rowM(tr.parametric, false);
        rowM(tr.cornish_fisher, false);
        rowM(tr.monte_carlo, false);
        rowM(tr.evt_pot, true);
        ImGui::EndTable();
    }
    if (appFonts().mono_regular) ImGui::PopFont();
}

void drawCrisisStressTab(const AppState& state) {
    const auto& crises = state.risk.crisis_scenarios;
    if (crises.empty()) {
        ImGui::TextDisabled("Run Risk & Factors to replay 2008 GFC, 2020 COVID, and 2022 Rate Shock scenarios.");
        return;
    }

    const float avail_h = ImGui::GetContentRegionAvail().y;
    const float plot_h = std::max(dp(180.0f), avail_h * 0.44f);

    std::vector<double> xs(crises.size()), pnls(crises.size());
    std::vector<const char*> labels(crises.size());
    for (size_t i = 0; i < crises.size(); ++i) {
        xs[i] = static_cast<double>(i);
        pnls[i] = crises[i].portfolio_pnl_pct;
        labels[i] = crises[i].scenario_name.c_str();
    }

    if (beginInteractivePlot("Historical Crisis Stress Replay - Active Portfolio P&L (%)", ImVec2(-1.0f, plot_h))) {
        ImPlot::SetupAxes("Crisis Scenario", "Portfolio Shock (%)", ImPlotAxisFlags_None, ImPlotAxisFlags_None);
        ImPlot::SetupAxisTicks(ImAxis_X1, xs.data(), static_cast<int>(xs.size()), labels.data());
        ImPlotSpec bs;
        bs.FillColor = ThemePalette::CoralRose;
        bs.FillAlpha = 0.72f;
        bs.LineColor = ThemePalette::CoralRose;
        ImPlot::PlotBars("Portfolio P&L (%)", xs.data(), pnls.data(), static_cast<int>(xs.size()), 0.48, bs);
        drawPlotHoverDots(xs.data(), xs.size(),
                          {{"Portfolio P&L", pnls.data(), pnls.size(), ThemePalette::CoralRose, "", "%", 2, nullptr}},
                          false, nullptr, "", 0, &labels);
        ImPlot::EndPlot();
    }

    ImGui::Spacing();
    drawSectionHeader("SCENARIO ATTRIBUTION ($1M NOTIONAL PORTFOLIO)");

    if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
    if (ImGui::BeginTable("##CrisisTbl", 6,
                          ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuter |
                              ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp,
                          ImVec2(0.0f, 0.0f))) {
        ImGui::TableSetupColumn("Crisis Regime", ImGuiTableColumnFlags_WidthStretch, 2.0f);
        ImGui::TableSetupColumn("Window");
        ImGui::TableSetupColumn("Port. Shock");
        ImGui::TableSetupColumn("$1M P&L");
        ImGui::TableSetupColumn("Worst Hit");
        ImGui::TableSetupColumn("Best Hedge");
        ImGui::TableHeadersRow();

        for (const auto& c : crises) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted(c.scenario_name.c_str());
            ImGui::TableSetColumnIndex(1); ImGui::TextUnformatted(c.period_label.c_str());
            ImGui::TableSetColumnIndex(2);
            ImGui::PushStyleColor(ImGuiCol_Text, c.portfolio_pnl_pct < 0.0 ? ThemePalette::CoralRose : ThemePalette::MintTeal);
            ImGui::Text("%+.2f%%", c.portfolio_pnl_pct);
            ImGui::PopStyleColor();
            ImGui::TableSetColumnIndex(3); ImGui::Text("$%+.0f", c.portfolio_pnl_usd_1m);
            ImGui::TableSetColumnIndex(4); ImGui::TextUnformatted(c.worst_asset.c_str());
            ImGui::TableSetColumnIndex(5);
            ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::MintTeal);
            ImGui::TextUnformatted(c.best_hedge.c_str());
            ImGui::PopStyleColor();
        }
        ImGui::EndTable();
    }
    if (appFonts().mono_regular) ImGui::PopFont();
}

void drawFactorCapmTab(const AppState& state) {
    const auto& rk = state.risk;
    const auto& fr = rk.factor_reg;
    const auto& capm = rk.capm;

    if (!fr.ok && !capm.ok) {
        ImGui::TextDisabled("Load a multi-column dataset (at least 2 numeric series) for OLS Factor & CAPM Attribution.");
        return;
    }

    const float avail_w = ImGui::GetContentRegionAvail().x;
    const float avail_h = ImGui::GetContentRegionAvail().y;
    const float plot_h = std::max(dp(180.0f), avail_h * 0.48f);
    const float gap = dp(8.0f);
    const bool side_by_side = (avail_w >= dp(600.0f));
    const float left_w = side_by_side ? avail_w * 0.56f : avail_w;
    const float right_w = side_by_side ? (avail_w - left_w - gap) : avail_w;
    const float lw = std::max(1.5f, 1.9f * uiScale());

    // Subplot 1: Rolling CAPM Beta & Annualized Alpha
    if (beginInteractivePlot(("Rolling CAPM Beta & Alpha  (" + std::to_string(capm.window) + "p window vs " +
                           capm.benchmark_name + ")").c_str(),
                          ImVec2(left_w, plot_h), ImPlotFlags_Crosshairs)) {
        ImPlot::SetupAxis(ImAxis_X1, rk.has_date_x ? "Date" : "Period", ImPlotAxisFlags_None);
        ImPlot::SetupAxis(ImAxis_Y1, "Rolling Beta", ImPlotAxisFlags_None);
        ImPlot::SetupAxis(ImAxis_Y2, "Rolling Ann. Alpha (%)", ImPlotAxisFlags_Opposite);
        if (rk.has_date_x) ImPlot::SetupAxisScale(ImAxis_X1, ImPlotScale_Time);

        if (capm.ok && !capm.rolling_indices.empty()) {
            std::vector<double> rx(capm.rolling_indices.size()), alpha_pct(capm.rolling_alpha_ann.size());
            for (size_t i = 0; i < rx.size(); ++i) {
                const size_t idx = capm.rolling_indices[i];
                rx[i] = (idx < rk.ret_x.size()) ? rk.ret_x[idx] : static_cast<double>(idx);
                alpha_pct[i] = capm.rolling_alpha_ann[i] * 100.0;
            }
            ImPlot::SetAxes(ImAxis_X1, ImAxis_Y1);
            ImPlotSpec bs;
            bs.LineColor = ThemePalette::Cobalt;
            bs.LineWeight = lw;
            ImPlot::PlotLine("Rolling Beta", rx.data(), capm.rolling_beta.data(), static_cast<int>(rx.size()), bs);

            ImPlot::SetAxes(ImAxis_X1, ImAxis_Y2);
            ImPlotSpec as;
            as.LineColor = ThemePalette::MintTeal;
            as.LineWeight = lw * 0.9f;
            ImPlot::PlotLine("Rolling Ann. Alpha (%)", rx.data(), alpha_pct.data(), static_cast<int>(rx.size()), as);

            if (ImPlot::IsPlotHovered() && !rx.empty()) {
                const ImPlotPoint mp = ImPlot::GetPlotMousePos(ImAxis_X1, ImAxis_Y1);
                auto it = std::lower_bound(rx.begin(), rx.end(), mp.x);
                size_t idx = (it == rx.end()) ? (rx.size() - 1) : static_cast<size_t>(std::distance(rx.begin(), it));
                if (idx > 0 && std::abs(rx[idx - 1] - mp.x) < std::abs(rx[idx] - mp.x)) --idx;

                ImPlot::SetAxes(ImAxis_X1, ImAxis_Y1);
                drawPlotDotAt(rx[idx], capm.rolling_beta[idx], ThemePalette::Cobalt);
                ImPlot::SetAxes(ImAxis_X1, ImAxis_Y2);
                drawPlotDotAt(rx[idx], alpha_pct[idx], ThemePalette::MintTeal);

                if (ImGui::BeginTooltip()) {
                    if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
                    const std::string hdr = rk.has_date_x ? data::formatUtcDate(rx[idx])
                                                          : ("Period " + std::to_string(static_cast<long long>(rx[idx])));
                    ImGui::TextUnformatted(hdr.c_str());
                    ImGui::Separator();
                    ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::Cobalt);
                    ImGui::Text("Rolling Beta: %.3f", capm.rolling_beta[idx]);
                    ImGui::PopStyleColor();
                    ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::MintTeal);
                    ImGui::Text("Rolling Alpha: %+.2f%%", alpha_pct[idx]);
                    ImGui::PopStyleColor();
                    if (appFonts().mono_regular) ImGui::PopFont();
                    ImGui::EndTooltip();
                }
            }
        }
        ImPlot::EndPlot();
    }

    if (side_by_side) ImGui::SameLine(0.0f, gap);

    // Subplot 2: Multi-Factor Return Attribution Bar Breakdown
    if (beginInteractivePlot("Annualized Return Attribution (Alpha + Factors, %)", ImVec2(right_w, plot_h))) {
        ImPlot::SetupAxes("Factor", "Ann. Contrib (%)", ImPlotAxisFlags_None, ImPlotAxisFlags_None);
        if (fr.ok && !fr.coefs.empty()) {
            std::vector<double> xs(fr.coefs.size()), vals(fr.coefs.size());
            std::vector<const char*> labels(fr.coefs.size());
            for (size_t i = 0; i < fr.coefs.size(); ++i) {
                xs[i] = static_cast<double>(i);
                vals[i] = fr.coefs[i].ann_return_contrib_pct;
                labels[i] = fr.coefs[i].name.c_str();
            }
            ImPlot::SetupAxisTicks(ImAxis_X1, xs.data(), static_cast<int>(xs.size()), labels.data());
            ImPlotSpec bs;
            bs.FillColor = ThemePalette::Violet;
            bs.FillAlpha = 0.72f;
            bs.LineColor = ThemePalette::Violet;
            ImPlot::PlotBars("Ann. Return Contrib (%)", xs.data(), vals.data(), static_cast<int>(xs.size()), 0.55, bs);
            drawPlotHoverDots(xs.data(), xs.size(),
                              {{"Ann. Contrib", vals.data(), vals.size(), ThemePalette::Violet, "", "%", 2, nullptr}},
                              false, nullptr, "", 0, &labels);
        }
        ImPlot::EndPlot();
    }

    ImGui::Spacing();
    char reg_hint[160];
    std::snprintf(reg_hint, sizeof(reg_hint), "R2=%.3f | Adj.R2=%.3f | F=%.2f (p=%.4f) | DW=%.2f | Resid JB p=%.3f",
                  fr.r_squared, fr.adj_r_squared, fr.f_stat, fr.f_pvalue, fr.durbin_watson, fr.residual_jb_pvalue);
    drawSectionHeader("MULTIVARIATE OLS FACTOR REGRESSION (EIGEN QR)", fr.ok ? reg_hint : "");

    if (fr.ok && appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
    if (fr.ok && ImGui::BeginTable("##FactorOlsTbl", 7,
                                   ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuter |
                                       ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp,
                                   ImVec2(0.0f, 0.0f))) {
        ImGui::TableSetupColumn("Regressor", ImGuiTableColumnFlags_WidthStretch, 2.0f);
        ImGui::TableSetupColumn("Beta");
        ImGui::TableSetupColumn("Std Err");
        ImGui::TableSetupColumn("t-Stat");
        ImGui::TableSetupColumn("p-Value");
        ImGui::TableSetupColumn("Ann. Contrib");
        ImGui::TableSetupColumn("Sig (5%)");
        ImGui::TableHeadersRow();

        for (const auto& c : fr.coefs) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted(c.name.c_str());
            ImGui::TableSetColumnIndex(1); ImGui::Text("%.4f", c.beta);
            ImGui::TableSetColumnIndex(2); ImGui::Text("%.4f", c.std_error);
            ImGui::TableSetColumnIndex(3); ImGui::Text("%.2f", c.t_stat);
            ImGui::TableSetColumnIndex(4);
            ImGui::PushStyleColor(ImGuiCol_Text, c.significant_5pct ? ThemePalette::MintTeal : ThemePalette::TextSecondary);
            ImGui::Text("%.4f", c.p_value);
            ImGui::PopStyleColor();
            ImGui::TableSetColumnIndex(5); ImGui::Text("%+.2f%%", c.ann_return_contrib_pct);
            ImGui::TableSetColumnIndex(6); ImGui::TextUnformatted(c.significant_5pct ? "YES" : "no");
        }
        ImGui::EndTable();
    }
    if (fr.ok && appFonts().mono_regular) ImGui::PopFont();
}

} // namespace

void drawRiskFactorsCenterWorkspace(AppState& state, float x, float y, float width, float height) {
    if ((state.risk.attempted_pipeline_gen != state.pipeline_generation ||
         state.risk.attempted_series_name != state.selected_series_name) &&
        !state.working_table.empty() && !state.worker.status().busy) {
        state.runRiskAndFactorsAsync();
    }

    ImGui::SetNextWindowPos(ImVec2(x, y));
    ImGui::SetNextWindowSize(ImVec2(width, height));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ThemePalette::CanvasBg);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(10.0f), dp(8.0f)));

    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                                   ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                                   ImGuiWindowFlags_NoSavedSettings;

    if (ImGui::Begin("##CenterRiskFactors", nullptr, flags)) {
        const auto& rk = state.risk;
        const auto& pm = rk.perf;
        const auto& tr = rk.tail_risk;

        // 1. 5-Card KPI Strip
        const float kKpiH = dp(72.0f);
        const float gap = dp(8.0f);
        const float avail_w = ImGui::GetContentRegionAvail().x;
        const float card_w = std::max(dp(90.0f), (avail_w - 4.0f * gap) / 5.0f);

        drawKpiCard("##rk_kpi1", "CAGR / ANN. VOL",
                    pm.ok ? (fmtPct(pm.cagr, 1) + " / " + fmtPct(pm.ann_volatility, 1)) : "-",
                    pm.ok ? ("Total Ret: " + fmtPct(pm.total_return, 1)) : "",
                    ThemePalette::Cobalt, card_w, kKpiH);
        ImGui::SameLine(0.0f, gap);
        drawKpiCard("##rk_kpi2", "SHARPE / SORTINO",
                    pm.ok ? (fmtDec(pm.sharpe, 2) + " / " + fmtDec(pm.sortino, 2)) : "-",
                    pm.ok ? ("Omega: " + fmtDec(pm.omega, 2) + " | Calmar: " + fmtDec(pm.calmar, 2)) : "",
                    pm.sharpe >= 1.0 ? ThemePalette::MintTeal : ThemePalette::Amber, card_w, kKpiH);
        ImGui::SameLine(0.0f, gap);
        drawKpiCard("##rk_kpi3", "MAX DRAWDOWN",
                    pm.ok ? fmtPct(pm.max_drawdown, 2) : "-",
                    pm.ok ? ("Ulcer: " + fmtDec(pm.ulcer_index * 100.0, 2) + "% | Hit: " + fmtDec(pm.hit_rate_pct, 1) + "%") : "",
                    ThemePalette::CoralRose, card_w, kKpiH);
        ImGui::SameLine(0.0f, gap);
        drawKpiCard("##rk_kpi4", "95% EVT CVaR (ES)",
                    tr.ok ? fmtPct(tr.evt_pot.q95.cvar_loss, 2) : "-",
                    tr.ok ? ("99% EVT VaR: " + fmtPct(tr.evt_pot.q99.var_loss, 2)) : "",
                    ThemePalette::Amber, card_w, kKpiH);
        ImGui::SameLine(0.0f, gap);
        drawKpiCard("##rk_kpi5", "CAPM BETA / ALPHA",
                    rk.capm.ok ? (fmtDec(rk.capm.beta, 2) + " / " + fmtPct(rk.capm.alpha_ann, 1)) : "-",
                    rk.capm.ok ? ("R2: " + fmtDec(rk.capm.r_squared, 2) + " vs " + rk.capm.benchmark_name) : "Select benchmark",
                    ThemePalette::Violet, card_w, kKpiH);

        ImGui::Spacing();

        // 2. Sub-View Tabs
        static constexpr std::array<const char*, 4> kSubTabs = {
            "Performance & Drawdowns",
            "Tail Risk (VaR / CVaR)",
            "Historical Stress Replay",
            "Factor & CAPM Attribution"
        };
        for (int i = 0; i < 4; ++i) {
            if (i > 0) ImGui::SameLine(0.0f, dp(6.0f));
            const bool act = (state.risk.active_subtab == i);
            ImGui::PushStyleColor(ImGuiCol_Button, act ? ImVec4(0.157f, 0.255f, 0.431f, 1.0f) : ThemePalette::CardBg);
            ImGui::PushStyleColor(ImGuiCol_Border, act ? ThemePalette::Cobalt : ThemePalette::Hairline);
            ImGui::PushStyleColor(ImGuiCol_Text, act ? ThemePalette::TextPrimary : ThemePalette::TextSecondary);
            if (ImGui::Button(kSubTabs[static_cast<size_t>(i)])) {
                state.risk.active_subtab = i;
            }
            ImGui::PopStyleColor(3);
        }

        ImGui::Spacing();

        // 3. Active Sub-View Canvas
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ThemePalette::CardBg);
        ImGui::PushStyleColor(ImGuiCol_Border, ThemePalette::Hairline);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(10.0f), dp(8.0f)));
        if (ImGui::BeginChild("##RiskMainCard", ImVec2(-1.0f, -1.0f), ImGuiChildFlags_Borders)) {
            switch (state.risk.active_subtab) {
                case 0: drawPerformanceDrawdownTab(state); break;
                case 1: drawTailRiskTab(state); break;
                case 2: drawCrisisStressTab(state); break;
                case 3: drawFactorCapmTab(state); break;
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

void drawRiskFactorsRightPanel(AppState& state, float x, float y, float width, float height) {
    ImGui::SetNextWindowPos(ImVec2(x, y));
    ImGui::SetNextWindowSize(ImVec2(width, height));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ThemePalette::CardBg);
    ImGui::PushStyleColor(ImGuiCol_Border, ThemePalette::Hairline);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(10.0f), dp(8.0f)));

    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                                   ImGuiWindowFlags_NoSavedSettings;

    if (ImGui::Begin("##RightRiskPanel", nullptr, flags)) {
        auto& rk = state.risk;
        const auto wstat = state.worker.status();
        drawSectionHeader("RISK ENGINE");
        if (wstat.busy) {
            ImGui::ProgressBar(wstat.progress, ImVec2(-1.0f, dp(14.0f)));
        } else {
            drawPillBadge("READY", ThemePalette::MintTeal);
        }

        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.157f, 0.278f, 0.490f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Border, ThemePalette::Cobalt);
        if (ImGui::Button("Recompute Risk & Factors", ImVec2(-1.0f, dp(28.0f)))) {
            state.runRiskAndFactorsAsync();
        }
        ImGui::PopStyleColor(2);

        ImGui::Spacing();
        drawSectionHeader("PARAMETERS");
        float rf_pct = static_cast<float>(rk.risk_free_annual * 100.0);
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderFloat("##RiskFree", &rf_pct, 0.0f, 10.0f, "Risk-Free Rate: %.2f%%")) {
            rk.risk_free_annual = rf_pct * 0.01;
        }
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::SliderInt("##CapmWin", &rk.capm_window, 20, 180, "Rolling Window: %d");

        // Benchmark column selector
        const auto num_cols = state.working_table.findNumericColumnIndices();
        if (num_cols.size() >= 2) {
            ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextSecondary);
            ImGui::TextUnformatted("Benchmark Column");
            ImGui::PopStyleColor();
            ImGui::SetNextItemWidth(-1.0f);
            const int active_tgt_idx = state.activeSeriesColumnIndex();
            const std::string active_tgt_name = (active_tgt_idx >= 0)
                                                    ? state.working_table.columns[static_cast<size_t>(active_tgt_idx)].name
                                                    : state.selected_series_name;
            if (ImGui::BeginCombo("##BenchCol", rk.benchmark_col_name.c_str())) {
                for (int ci : num_cols) {
                    const auto& cname = state.working_table.columns[static_cast<size_t>(ci)].name;
                    if (cname == active_tgt_name) continue;
                    if (ImGui::Selectable(cname.c_str(), cname == rk.benchmark_col_name)) {
                        rk.benchmark_col_name = cname;
                        state.runRiskAndFactorsAsync();
                    }
                }
                ImGui::EndCombo();
            }
        }

        // Institutional Performance Tearsheet Table
        if (rk.perf.ok) {
            const auto& pm = rk.perf;
            ImGui::Spacing();
            drawSectionHeader("PERFORMANCE TEARSHEET");
            if (ImGui::BeginTable("##PerfTearTbl", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH)) {
                ImGui::TableSetupColumn("Metric", ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthFixed, dp(96.0f));
                drawKvRow("CAGR", fmtPct(pm.cagr, 2), &ThemePalette::Cobalt);
                drawKvRow("Total Return", fmtPct(pm.total_return, 2));
                drawKvRow("Ann. Volatility", fmtPct(pm.ann_volatility, 2));
                drawKvRow("Downside Dev.", fmtPct(pm.downside_deviation, 2));
                drawKvRow("Sharpe Ratio", fmtDec(pm.sharpe, 3), &ThemePalette::MintTeal);
                drawKvRow("Sortino Ratio", fmtDec(pm.sortino, 3));
                drawKvRow("Calmar Ratio", fmtDec(pm.calmar, 3));
                drawKvRow("Omega Ratio", fmtDec(pm.omega, 3));
                drawKvRow("Treynor Ratio", fmtDec(pm.treynor, 3));
                drawKvRow("Info Ratio", fmtDec(pm.information_ratio, 3));
                drawKvRow("Ulcer Index", fmtPct(pm.ulcer_index, 2), &ThemePalette::CoralRose);
                drawKvRow("Kelly Criterion", fmtPct(pm.kelly_fraction, 1));
                drawKvRow("Upside Capture", fmtDec(pm.upside_capture_pct, 1) + "%");
                drawKvRow("Downside Capture", fmtDec(pm.downside_capture_pct, 1) + "%");
                drawKvRow("Hit Rate", fmtDec(pm.hit_rate_pct, 1) + "%");
                drawKvRow("Profit Factor", fmtDec(pm.profit_factor, 2));
                ImGui::EndTable();
            }
        }
    }
    ImGui::End();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
}

} // namespace fiskal::ui
