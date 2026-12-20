#include "ui/PortfolioStatArbWorkspace.h"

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

const quant::PortfolioSolution& selectActiveStrategy(const PortfolioStatArbState& ps) {
    const auto& s = ps.opt_suite;
    switch (ps.active_strategy) {
        case 0: return s.min_variance;
        case 1: return s.max_sharpe;
        case 2: return s.target_return_port;
        case 3: return s.black_litterman;
        case 4: return s.risk_parity;
        case 5: return s.hrp;
        case 6: return s.min_cvar;
    }
    return s.max_sharpe;
}

void drawFrontierWeightsTab(const AppState& state) {
    const auto& ps = state.portfolio;
    const auto& suite = ps.opt_suite;
    if (!suite.ok) {
        ImGui::TextDisabled("Load a multi-asset dataset (at least 2 numeric columns) and click 'Optimize Portfolio'.");
        return;
    }

    const float avail_w = ImGui::GetContentRegionAvail().x;
    const float avail_h = ImGui::GetContentRegionAvail().y;
    const float plot_h = std::max(dp(200.0f), avail_h * 0.56f);
    const float gap = dp(8.0f);
    const bool side_by_side = (avail_w >= dp(640.0f));
    const float left_w = side_by_side ? avail_w * 0.60f : avail_w;
    const float right_w = side_by_side ? (avail_w - left_w - gap) : avail_w;
    const float lw = std::max(1.5f, 1.9f * uiScale());

    // Subplot 1: Markowitz Efficient Frontier + All Institutional Portfolios
    if (beginInteractivePlot("Markowitz Efficient Frontier & Multi-Strategy Comparison",
                          ImVec2(left_w, plot_h), ImPlotFlags_Crosshairs)) {
        ImPlot::SetupAxes("Annualized Volatility (%)", "Expected Annual Return (%)",
                          ImPlotAxisFlags_None, ImPlotAxisFlags_None);

        std::vector<double> fx, fy;
        if (!suite.frontier.empty()) {
            fx.resize(suite.frontier.size());
            fy.resize(suite.frontier.size());
            for (size_t i = 0; i < suite.frontier.size(); ++i) {
                fx[i] = suite.frontier[i].volatility * 100.0;
                fy[i] = suite.frontier[i].expected_return * 100.0;
            }
            ImPlotSpec fs;
            fs.LineColor = ThemePalette::MintTeal;
            fs.LineWeight = lw * 1.15f;
            ImPlot::PlotLine("Efficient Frontier", fx.data(), fy.data(), static_cast<int>(fx.size()), fs);
        }

        // Individual assets scatter
        const size_t N = suite.asset_names.size();
        std::vector<double> ax(N), ay(N);
        for (size_t i = 0; i < N; ++i) {
            ax[i] = suite.cov.ann_vol(static_cast<Eigen::Index>(i)) * 100.0;
            ay[i] = suite.cov.ann_mean(static_cast<Eigen::Index>(i)) * 100.0;
        }
        ImPlotSpec as;
        as.Marker = ImPlotMarker_Circle;
        as.MarkerSize = dp(4.5f);
        as.MarkerFillColor = ThemePalette::TextSecondary;
        as.LineColor = ThemePalette::TextSecondary;
        ImPlot::PlotScatter("Individual Assets", ax.data(), ay.data(), static_cast<int>(N), as);

        auto plotMarker = [&](const quant::PortfolioSolution& sol, const ImVec4& col, ImPlotMarker mk) {
            if (!sol.ok) return;
            const double px = sol.volatility * 100.0;
            const double py = sol.expected_return * 100.0;
            ImPlotSpec ms;
            ms.Marker = mk;
            ms.MarkerSize = dp(6.5f);
            ms.MarkerFillColor = col;
            ms.LineColor = col;
            ImPlot::PlotScatter(sol.strategy_name.c_str(), &px, &py, 1, ms);
        };
        plotMarker(suite.min_variance, ThemePalette::Cobalt, ImPlotMarker_Square);
        plotMarker(suite.max_sharpe, ThemePalette::Amber, ImPlotMarker_Diamond);
        plotMarker(suite.black_litterman, ThemePalette::Violet, ImPlotMarker_Up);
        plotMarker(suite.risk_parity, ThemePalette::MintTeal, ImPlotMarker_Circle);
        plotMarker(suite.hrp, ImVec4(0.22f, 0.74f, 0.97f, 1.0f), ImPlotMarker_Down);
        plotMarker(suite.min_cvar, ThemePalette::CoralRose, ImPlotMarker_Cross);

        if (!fx.empty()) {
            drawPlotHoverDots(fx.data(), fx.size(),
                              {{"Frontier Exp. Return", fy.data(), fy.size(), ThemePalette::MintTeal, "", "%", 2, nullptr}},
                              false, "Ann. Vol", "%", 2);
        }

        ImPlot::EndPlot();
    }

    if (side_by_side) ImGui::SameLine(0.0f, gap);

    // Subplot 2: Active Strategy Weights vs Risk Contributions Bar Chart
    const auto& active = selectActiveStrategy(ps);
    if (beginInteractivePlot(("Weights vs Risk Contribution  |  " + active.strategy_name).c_str(),
                          ImVec2(right_w, plot_h))) {
        ImPlot::SetupAxes("Asset", "Share (%)", ImPlotAxisFlags_None, ImPlotAxisFlags_None);
        if (active.ok && active.weights.size() == suite.asset_names.size()) {
            const size_t N = suite.asset_names.size();
            std::vector<double> x1(N), x2(N), w_pct(N), rc_pct(N);
            std::vector<double> ticks(N);
            std::vector<const char*> labels(N);
            for (size_t i = 0; i < N; ++i) {
                ticks[i] = static_cast<double>(i);
                x1[i] = static_cast<double>(i) - 0.18;
                x2[i] = static_cast<double>(i) + 0.18;
                w_pct[i] = active.weights[i] * 100.0;
                rc_pct[i] = active.risk_contributions[i] * 100.0;
                labels[i] = suite.asset_names[i].c_str();
            }
            ImPlot::SetupAxisTicks(ImAxis_X1, ticks.data(), static_cast<int>(N), labels.data());

            ImPlotSpec ws;
            ws.FillColor = ThemePalette::Cobalt;
            ws.FillAlpha = 0.80f;
            ws.LineColor = ThemePalette::Cobalt;
            ImPlot::PlotBars("Weight (%)", x1.data(), w_pct.data(), static_cast<int>(N), 0.34, ws);

            ImPlotSpec rcs;
            rcs.FillColor = ThemePalette::Amber;
            rcs.FillAlpha = 0.75f;
            rcs.LineColor = ThemePalette::Amber;
            ImPlot::PlotBars("Risk Contrib (%)", x2.data(), rc_pct.data(), static_cast<int>(N), 0.34, rcs);

            drawPlotHoverDots(ticks.data(), N, {
                {"Weight", w_pct.data(), N, ThemePalette::Cobalt, "", "%", 2, x1.data()},
                {"Risk Contrib", rc_pct.data(), N, ThemePalette::Amber, "", "%", 2, x2.data()}
            }, false, nullptr, "", 0, &labels);
        }
        ImPlot::EndPlot();
    }

    ImGui::Spacing();
    drawSectionHeader("CROSS-STRATEGY WEIGHTS & RISK METRICS COMPARISON");
    if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
    const size_t n_assets = std::min<size_t>(suite.asset_names.size(), 8);
    if (ImGui::BeginTable("##PortCompareTbl", static_cast<int>(5 + n_assets),
                          ImGuiTableFlags_ScrollX | ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg |
                              ImGuiTableFlags_BordersOuter | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_Resizable,
                          ImVec2(0.0f, 0.0f))) {
        ImGui::TableSetupScrollFreeze(1, 1);
        ImGui::TableSetupColumn("Optimizer", ImGuiTableColumnFlags_WidthFixed, dp(165.0f));
        ImGui::TableSetupColumn("Exp.Ret", ImGuiTableColumnFlags_WidthFixed, dp(68.0f));
        ImGui::TableSetupColumn("Ann.Vol", ImGuiTableColumnFlags_WidthFixed, dp(68.0f));
        ImGui::TableSetupColumn("Sharpe", ImGuiTableColumnFlags_WidthFixed, dp(58.0f));
        ImGui::TableSetupColumn("95%CVaR", ImGuiTableColumnFlags_WidthFixed, dp(68.0f));
        for (size_t i = 0; i < n_assets; ++i) {
            ImGui::TableSetupColumn(suite.asset_names[i].c_str(), ImGuiTableColumnFlags_WidthFixed, dp(74.0f));
        }
        ImGui::TableHeadersRow();

        const std::array<const quant::PortfolioSolution*, 7> sols = {
            &suite.min_variance, &suite.max_sharpe, &suite.target_return_port,
            &suite.black_litterman, &suite.risk_parity, &suite.hrp, &suite.min_cvar
        };
        for (size_t s = 0; s < sols.size(); ++s) {
            const auto& sol = *sols[s];
            if (!sol.ok) continue;
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            if (static_cast<int>(s) == ps.active_strategy) ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::Amber);
            ImGui::TextUnformatted(sol.strategy_name.c_str());
            if (static_cast<int>(s) == ps.active_strategy) ImGui::PopStyleColor();
            ImGui::TableSetColumnIndex(1); ImGui::Text("%.2f%%", sol.expected_return * 100.0);
            ImGui::TableSetColumnIndex(2); ImGui::Text("%.2f%%", sol.volatility * 100.0);
            ImGui::TableSetColumnIndex(3);
            ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::MintTeal);
            ImGui::Text("%.2f", sol.sharpe);
            ImGui::PopStyleColor();
            ImGui::TableSetColumnIndex(4); ImGui::Text("%.2f%%", sol.cvar_95_period * 100.0);
            for (size_t i = 0; i < n_assets && i < sol.weights.size(); ++i) {
                ImGui::TableSetColumnIndex(static_cast<int>(5 + i));
                ImGui::Text("%.1f%%", sol.weights[i] * 100.0);
            }
        }
        ImGui::EndTable();
    }
    if (appFonts().mono_regular) ImGui::PopFont();
}

void drawCovPcaHeatmapTab(const AppState& state) {
    const auto& suite = state.portfolio.opt_suite;
    if (!suite.ok || !suite.pca.ok) {
        ImGui::TextDisabled("Run Portfolio Optimization to view Correlation Heatmap, PCA Scree & RMT Spectrum.");
        return;
    }

    const float avail_w = ImGui::GetContentRegionAvail().x;
    const float avail_h = ImGui::GetContentRegionAvail().y;
    const float plot_h = std::max(dp(200.0f), avail_h * 0.56f);
    const float gap = dp(8.0f);
    const bool side_by_side = (avail_w >= dp(620.0f));
    const float left_w = side_by_side ? avail_w * 0.50f : avail_w;
    const float right_w = side_by_side ? (avail_w - left_w - gap) : avail_w;
    const float lw = std::max(1.5f, 1.9f * uiScale());

    const int N = static_cast<int>(suite.asset_names.size());
    const auto& order = suite.pca.hrp_order;

    // 1. Clustered Correlation Heatmap (ordered by HRP hierarchical clustering!)
    std::vector<double> heat(static_cast<size_t>(N * N));
    std::vector<double> tick_pos(static_cast<size_t>(N));
    std::vector<const char*> tick_lbl(static_cast<size_t>(N));
    for (int i = 0; i < N; ++i) {
        tick_pos[static_cast<size_t>(i)] = static_cast<double>(i) + 0.5;
        tick_lbl[static_cast<size_t>(i)] = suite.asset_names[static_cast<size_t>(order[static_cast<size_t>(i)])].c_str();
        for (int j = 0; j < N; ++j) {
            heat[static_cast<size_t>(i * N + j)] = suite.cov.corr(order[static_cast<size_t>(i)], order[static_cast<size_t>(j)]);
        }
    }

    ImPlot::PushColormap(ImPlotColormap_RdBu);
    if (beginInteractivePlot("Clustered Correlation Matrix (HRP Seriation)", ImVec2(left_w, plot_h),
                          ImPlotFlags_NoLegend | ImPlotFlags_NoMouseText)) {
        ImPlot::SetupAxes(nullptr, nullptr, ImPlotAxisFlags_NoGridLines | ImPlotAxisFlags_NoTickMarks,
                          ImPlotAxisFlags_NoGridLines | ImPlotAxisFlags_NoTickMarks | ImPlotAxisFlags_Invert);
        ImPlot::SetupAxisLimits(ImAxis_X1, 0, N, ImPlotCond_Once);
        ImPlot::SetupAxisLimits(ImAxis_Y1, 0, N, ImPlotCond_Once);
        ImPlot::SetupAxisTicks(ImAxis_X1, tick_pos.data(), N, tick_lbl.data());
        ImPlot::SetupAxisTicks(ImAxis_Y1, tick_pos.data(), N, tick_lbl.data());
        ImPlot::PlotHeatmap("##CorrHeat", heat.data(), N, N, -1.0, 1.0, "%.2f", ImPlotPoint(0, 0), ImPlotPoint(N, N));
        if (ImPlot::IsPlotHovered()) {
            const ImPlotPoint mp = ImPlot::GetPlotMousePos();
            const int col_i = static_cast<int>(std::floor(mp.x));
            const int row_i = static_cast<int>(std::floor(mp.y));
            if (col_i >= 0 && col_i < N && row_i >= 0 && row_i < N) {
                const double corr_v = heat[static_cast<size_t>(row_i * N + col_i)];
                drawPlotDotAt(static_cast<double>(col_i) + 0.5, static_cast<double>(row_i) + 0.5, ThemePalette::Amber);
                if (ImGui::BeginTooltip()) {
                    if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
                    ImGui::Text("%s vs %s", tick_lbl[static_cast<size_t>(row_i)], tick_lbl[static_cast<size_t>(col_i)]);
                    ImGui::Separator();
                    ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::Amber);
                    ImGui::Text("Correlation: %+.3f", corr_v);
                    ImGui::PopStyleColor();
                    if (appFonts().mono_regular) ImGui::PopFont();
                    ImGui::EndTooltip();
                }
            }
        }
        ImPlot::EndPlot();
    }
    ImPlot::PopColormap();

    if (side_by_side) ImGui::SameLine(0.0f, gap);

    // 2. PCA Scree Plot + Cumulative Variance + Marchenko-Pastur Noise Edge
    if (beginInteractivePlot("PCA Scree Plot & Marchenko-Pastur RMT Edge", ImVec2(right_w, plot_h), ImPlotFlags_Crosshairs)) {
        ImPlot::SetupAxis(ImAxis_X1, "Principal Component", ImPlotAxisFlags_None);
        ImPlot::SetupAxis(ImAxis_Y1, "Eigenvalue", ImPlotAxisFlags_None);
        ImPlot::SetupAxis(ImAxis_Y2, "Cumulative Var (%)", ImPlotAxisFlags_Opposite);
        ImPlot::SetupAxisLimits(ImAxis_Y2, 0.0, 105.0, ImPlotCond_Once);

        std::vector<double> pc_x(static_cast<size_t>(N));
        for (int i = 0; i < N; ++i) pc_x[static_cast<size_t>(i)] = static_cast<double>(i + 1);

        ImPlot::SetAxes(ImAxis_X1, ImAxis_Y1);
        ImPlotSpec bs;
        bs.FillColor = ThemePalette::Cobalt;
        bs.FillAlpha = 0.65f;
        bs.LineColor = ThemePalette::Cobalt;
        ImPlot::PlotBars("Raw Eigenvalues", pc_x.data(), suite.cov.raw_eigs.data(), N, 0.45, bs);

        if (suite.cov.method == quant::CovarianceMethod::RmtMarchenkoPastur) {
            ImPlotSpec cs;
            cs.LineColor = ThemePalette::MintTeal;
            cs.LineWeight = lw;
            cs.Marker = ImPlotMarker_Circle;
            ImPlot::PlotLine("RMT Denoised Eigs", pc_x.data(), suite.cov.clean_eigs.data(), N, cs);
        }

        const double mp_edge = suite.cov.rmt_lambda_plus;
        ImPlotSpec mps;
        mps.LineColor = ThemePalette::CoralRose;
        mps.LineWeight = lw * 0.9f;
        ImPlot::PlotInfLines("MP Noise Edge (lam+)", &mp_edge, 1, ImPlotSpec(ImPlotProp_LineColor, ThemePalette::CoralRose, ImPlotProp_Flags, ImPlotInfLinesFlags_Horizontal));

        ImPlot::SetAxes(ImAxis_X1, ImAxis_Y2);
        ImPlotSpec cums;
        cums.LineColor = ThemePalette::Amber;
        cums.LineWeight = lw;
        cums.Marker = ImPlotMarker_Diamond;
        ImPlot::PlotLine("Cumulative Var (%)", pc_x.data(), suite.pca.cumulative_var_pct.data(), N, cums);

        if (ImPlot::IsPlotHovered() && N > 0) {
            const ImPlotPoint mp = ImPlot::GetPlotMousePos(ImAxis_X1, ImAxis_Y1);
            const int idx = std::clamp(static_cast<int>(std::round(mp.x)) - 1, 0, N - 1);
            const size_t ui = static_cast<size_t>(idx);
            ImPlot::SetAxes(ImAxis_X1, ImAxis_Y1);
            drawPlotDotAt(pc_x[ui], suite.cov.raw_eigs[ui], ThemePalette::Cobalt);
            if (suite.cov.method == quant::CovarianceMethod::RmtMarchenkoPastur && ui < suite.cov.clean_eigs.size()) {
                drawPlotDotAt(pc_x[ui], suite.cov.clean_eigs[ui], ThemePalette::MintTeal);
            }
            ImPlot::SetAxes(ImAxis_X1, ImAxis_Y2);
            drawPlotDotAt(pc_x[ui], suite.pca.cumulative_var_pct[ui], ThemePalette::Amber);
            if (ImGui::BeginTooltip()) {
                if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
                ImGui::Text("PC%d", idx + 1);
                ImGui::Separator();
                ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::Cobalt);
                ImGui::Text("Raw Eigenvalue: %.4f", suite.cov.raw_eigs[ui]);
                ImGui::PopStyleColor();
                if (suite.cov.method == quant::CovarianceMethod::RmtMarchenkoPastur && ui < suite.cov.clean_eigs.size()) {
                    ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::MintTeal);
                    ImGui::Text("RMT Denoised:   %.4f", suite.cov.clean_eigs[ui]);
                    ImGui::PopStyleColor();
                }
                ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::Amber);
                ImGui::Text("Cum. Variance:  %.2f%%", suite.pca.cumulative_var_pct[ui]);
                ImGui::PopStyleColor();
                if (appFonts().mono_regular) ImGui::PopFont();
                ImGui::EndTooltip();
            }
        }
        ImPlot::EndPlot();
    }

    ImGui::Spacing();
    drawSectionHeader("PCA FACTOR LOADINGS (TOP COMPONENTS)");
    const int k_pcs = std::min(N, 5);
    if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
    if (ImGui::BeginTable("##PcaLoadTbl", k_pcs + 2,
                          ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuter |
                              ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchSame,
                          ImVec2(0.0f, 0.0f))) {
        ImGui::TableSetupColumn("Asset");
        ImGui::TableSetupColumn("Ann. Vol");
        for (int k = 0; k < k_pcs; ++k) {
            char hdr[32];
            std::snprintf(hdr, sizeof(hdr), "PC%d (%.1f%%)", k + 1, suite.pca.explained_var_pct[static_cast<size_t>(k)]);
            ImGui::TableSetupColumn(hdr);
        }
        ImGui::TableHeadersRow();

        for (int i = 0; i < N; ++i) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted(suite.asset_names[static_cast<size_t>(i)].c_str());
            ImGui::TableSetColumnIndex(1); ImGui::Text("%.2f%%", suite.cov.ann_vol(i) * 100.0);
            for (int k = 0; k < k_pcs; ++k) {
                ImGui::TableSetColumnIndex(k + 2);
                const double ld = suite.pca.loadings(i, k);
                ImGui::PushStyleColor(ImGuiCol_Text, std::abs(ld) > 0.5 ? ThemePalette::Cobalt : ThemePalette::TextSecondary);
                ImGui::Text("%+.3f", ld);
                ImGui::PopStyleColor();
            }
        }
        ImGui::EndTable();
    }
    if (appFonts().mono_regular) ImGui::PopFont();
}

void drawPairsScannerTab(AppState& state) {
    auto& ps = state.portfolio;
    const auto& arb = ps.stat_arb;
    if (!arb.ok || arb.pairs.empty()) {
        ImGui::TextDisabled("Run Portfolio & Stat-Arb Scanner on a multi-asset dataset to inspect cointegrated pairs.");
        return;
    }

    const float avail_h = ImGui::GetContentRegionAvail().y;
    const float table_h = std::max(dp(150.0f), avail_h * 0.44f);
    const float lw = std::max(1.5f, 1.9f * uiScale());

    drawSectionHeader("AUTOMATED ENGLE-GRANGER COINTEGRATION & PAIRS SCANNER",
                      "Click any pair to inspect spread Z-score & lead-lag");

    if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
    if (ImGui::BeginTable("##PairsScanTbl", 9,
                          ImGuiTableFlags_ScrollX | ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg |
                              ImGuiTableFlags_BordersOuter | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_Resizable,
                          ImVec2(0.0f, table_h))) {
        ImGui::TableSetupScrollFreeze(1, 1);
        ImGui::TableSetupColumn("Pair (Y ~ X)", ImGuiTableColumnFlags_WidthFixed, dp(165.0f));
        ImGui::TableSetupColumn("Ret Corr", ImGuiTableColumnFlags_WidthFixed, dp(72.0f));
        ImGui::TableSetupColumn("EG Stat", ImGuiTableColumnFlags_WidthFixed, dp(72.0f));
        ImGui::TableSetupColumn("Coint p-Val", ImGuiTableColumnFlags_WidthFixed, dp(82.0f));
        ImGui::TableSetupColumn("Hedge Beta", ImGuiTableColumnFlags_WidthFixed, dp(80.0f));
        ImGui::TableSetupColumn("Z-Score", ImGuiTableColumnFlags_WidthFixed, dp(70.0f));
        ImGui::TableSetupColumn("OU Half-Life", ImGuiTableColumnFlags_WidthFixed, dp(86.0f));
        ImGui::TableSetupColumn("Granger A->B", ImGuiTableColumnFlags_WidthFixed, dp(88.0f));
        ImGui::TableSetupColumn("Granger B->A", ImGuiTableColumnFlags_WidthFixed, dp(88.0f));
        ImGui::TableHeadersRow();

        for (size_t i = 0; i < arb.pairs.size(); ++i) {
            const auto& pr = arb.pairs[i];
            const bool sel = (ps.selected_pair_idx == static_cast<int>(i));
            const std::string lbl = pr.asset_a + " / " + pr.asset_b;
            ImGui::TableNextRow();

            ImGui::TableSetColumnIndex(0);
            if (ImGui::Selectable(lbl.c_str(), sel, ImGuiSelectableFlags_SpanAllColumns)) {
                ps.selected_pair_idx = static_cast<int>(i);
                state.updateSelectedPairCrossCorr();
            }
            ImGui::TableSetColumnIndex(1); ImGui::Text("%+.3f", pr.return_corr);
            ImGui::TableSetColumnIndex(2); ImGui::Text("%.3f", pr.eg_adf_stat);
            ImGui::TableSetColumnIndex(3);
            ImGui::PushStyleColor(ImGuiCol_Text, pr.cointegrated_5pct ? ThemePalette::MintTeal : ThemePalette::TextSecondary);
            if (pr.eg_pvalue <= 0.00051) ImGui::TextUnformatted("< 0.001");
            else if (pr.eg_pvalue >= 0.90) ImGui::TextUnformatted("> 0.90");
            else ImGui::Text("%.4f", pr.eg_pvalue);
            ImGui::PopStyleColor();
            ImGui::TableSetColumnIndex(4); ImGui::Text("%.4f", pr.hedge_ratio_beta);
            ImGui::TableSetColumnIndex(5);
            const ImVec4 zc = (std::abs(pr.current_zscore) >= 2.0) ? ThemePalette::CoralRose : ThemePalette::Amber;
            ImGui::PushStyleColor(ImGuiCol_Text, zc);
            ImGui::Text("%+.2f", pr.current_zscore);
            ImGui::PopStyleColor();
            ImGui::TableSetColumnIndex(6);
            if (std::isfinite(pr.ou_half_life)) ImGui::Text("%.1f p", pr.ou_half_life);
            else ImGui::TextUnformatted("Non-MR");
            ImGui::TableSetColumnIndex(7);
            ImGui::Text("%.4f", pr.granger_a_to_b.p_value);
            ImGui::TableSetColumnIndex(8);
            ImGui::Text("%.4f", pr.granger_b_to_a.p_value);
        }
        ImGui::EndTable();
    }
    if (appFonts().mono_regular) ImGui::PopFont();

    ImGui::Spacing();

    // Live Spread Z-Score Chart with +/-2 Sigma Entry Thresholds
    const int idx = std::clamp(ps.selected_pair_idx, 0, static_cast<int>(arb.pairs.size()) - 1);
    const auto& sel_pair = arb.pairs[static_cast<size_t>(idx)];
    const std::string title = "Cointegrated Spread Z-Score: " + sel_pair.asset_a + " - (" +
                              fmtDec(sel_pair.hedge_ratio_beta, 3) + ") * " + sel_pair.asset_b;
    if (beginInteractivePlot(title.c_str(), ImVec2(-1.0f, -1.0f), ImPlotFlags_Crosshairs)) {
        ImPlot::SetupAxes(ps.has_date_x ? "Date" : "Period", "Spread Z-Score (sigma)",
                          ImPlotAxisFlags_None, ImPlotAxisFlags_None);
        if (ps.has_date_x) ImPlot::SetupAxisScale(ImAxis_X1, ImPlotScale_Time);

        if (sel_pair.zscore_series.size() == ps.price_x.size() && !ps.price_x.empty()) {
            const size_t n = ps.price_x.size();
            std::vector<double> plus2(n, 2.0), minus2(n, -2.0), zero(n, 0.0);

            ImPlotSpec band;
            band.FillColor = ThemePalette::MintTeal;
            band.FillAlpha = 0.08f;
            ImPlot::PlotShaded("Neutral +/-2s Zone", ps.price_x.data(), minus2.data(), plus2.data(), static_cast<int>(n), band);

            ImPlotSpec th_s;
            th_s.LineColor = ThemePalette::CoralRose;
            th_s.LineWeight = 1.2f;
            ImPlot::PlotLine("+2.0s Short Entry", ps.price_x.data(), plus2.data(), static_cast<int>(n), th_s);
            ImPlot::PlotLine("-2.0s Long Entry", ps.price_x.data(), minus2.data(), static_cast<int>(n), th_s);

            ImPlotSpec zs;
            zs.LineColor = ThemePalette::Cobalt;
            zs.LineWeight = lw;
            ImPlot::PlotLine("Spread Z-Score", ps.price_x.data(), sel_pair.zscore_series.data(), static_cast<int>(n), zs);
            drawPlotHoverDots(ps.price_x.data(), n,
                              {{"Spread Z-Score", sel_pair.zscore_series.data(), n, ThemePalette::Cobalt, "", "s", 3, nullptr}},
                              ps.has_date_x, ps.has_date_x ? nullptr : "Period", "", 0);
        }
        ImPlot::EndPlot();
    }
}

void drawLeadLagGrangerTab(const AppState& state) {
    const auto& ps = state.portfolio;
    const auto& xc = ps.xcorr;
    if (!xc.ok) {
        ImGui::TextDisabled("Select a pair in the Stat-Arb scanner to inspect Cross-Correlation lag profile and Granger causality.");
        return;
    }

    const float avail_h = ImGui::GetContentRegionAvail().y;
    const float plot_h = std::max(dp(200.0f), avail_h * 0.56f);

    const std::string title = "Lead-Lag Cross-Correlation: Corr(" + xc.x_name + "[t], " + xc.y_name + "[t + lag])";
    if (beginInteractivePlot(title.c_str(), ImVec2(-1.0f, plot_h), ImPlotFlags_Crosshairs, false)) {
        ImPlot::SetupAxes("Lag k (k>0 => X leads Y)", "Cross-Correlation", ImPlotAxisFlags_None, ImPlotAxisFlags_None);
        ImPlot::SetupAxisLimits(ImAxis_Y1, -1.0, 1.0, ImPlotCond_Once);

        std::vector<double> lx(xc.lags.size()), hi(xc.lags.size(), xc.conf_bound), lo(xc.lags.size(), -xc.conf_bound);
        for (size_t i = 0; i < xc.lags.size(); ++i) lx[i] = static_cast<double>(xc.lags[i]);

        ImPlotSpec band;
        band.FillColor = ThemePalette::TextSecondary;
        band.FillAlpha = 0.12f;
        ImPlot::PlotShaded("95% Significance Band", lx.data(), lo.data(), hi.data(), static_cast<int>(lx.size()), band);

        ImPlotSpec bs;
        bs.FillColor = ThemePalette::Violet;
        bs.FillAlpha = 0.78f;
        bs.LineColor = ThemePalette::Violet;
        ImPlot::PlotBars("Cross-Correlation", lx.data(), xc.values.data(), static_cast<int>(lx.size()), 0.55, bs);
        drawPlotHoverDots(lx.data(), lx.size(),
                          {{"Cross-Corr", xc.values.data(), xc.values.size(), ThemePalette::Violet, "", "", 4, nullptr}},
                          false, "Lag", "", 0);
        ImPlot::EndPlot();
    }

    ImGui::Spacing();
    char pk_hint[128];
    std::snprintf(pk_hint, sizeof(pk_hint), "Peak Lag: k = %+d (Corr = %+.3f)", xc.peak_lag, xc.peak_corr);
    drawSectionHeader("BIDIRECTIONAL GRANGER CAUSALITY MATRIX (STATIONARY RETURNS)", pk_hint);

    if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
    if (ImGui::BeginTable("##GrangerTbl", 6,
                          ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuter |
                              ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp,
                          ImVec2(0.0f, 0.0f))) {
        ImGui::TableSetupColumn("Causal Direction", ImGuiTableColumnFlags_WidthStretch, 2.2f);
        ImGui::TableSetupColumn("Lags (p)");
        ImGui::TableSetupColumn("F-Statistic");
        ImGui::TableSetupColumn("p-Value");
        ImGui::TableSetupColumn("Significant (5%)");
        ImGui::TableSetupColumn("Verdict");
        ImGui::TableHeadersRow();

        auto rowG = [](const quant::GrangerTestResult& g) {
            if (!g.ok) return;
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0); ImGui::Text("%s  ==>  %s", g.cause_name.c_str(), g.effect_name.c_str());
            ImGui::TableSetColumnIndex(1); ImGui::Text("%d", g.lags);
            ImGui::TableSetColumnIndex(2); ImGui::Text("%.3f", g.f_stat);
            ImGui::TableSetColumnIndex(3);
            ImGui::PushStyleColor(ImGuiCol_Text, g.causes_5pct ? ThemePalette::MintTeal : ThemePalette::TextSecondary);
            ImGui::Text("%.4f", g.p_value);
            ImGui::PopStyleColor();
            ImGui::TableSetColumnIndex(4); ImGui::TextUnformatted(g.causes_5pct ? "YES" : "No");
            ImGui::TableSetColumnIndex(5);
            ImGui::TextUnformatted(g.causes_5pct ? "Granger-Causes" : "No Causal Link");
        };
        for (const auto& pr : ps.stat_arb.pairs) {
            rowG(pr.granger_a_to_b);
            rowG(pr.granger_b_to_a);
        }
        ImGui::EndTable();
    }
    if (appFonts().mono_regular) ImGui::PopFont();
}

} // namespace

void drawPortfolioStatArbCenterWorkspace(AppState& state, float x, float y, float width, float height) {
    if (state.portfolio.attempted_pipeline_gen != state.pipeline_generation &&
        !state.working_table.empty() && !state.worker.status().busy) {
        state.runPortfolioAndStatArbAsync();
    }

    ImGui::SetNextWindowPos(ImVec2(x, y));
    ImGui::SetNextWindowSize(ImVec2(width, height));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ThemePalette::CanvasBg);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(10.0f), dp(8.0f)));

    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                                   ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                                   ImGuiWindowFlags_NoSavedSettings;

    if (ImGui::Begin("##CenterPortfolioStatArb", nullptr, flags)) {
        const auto& ps = state.portfolio;
        const auto& sol = selectActiveStrategy(ps);

        // 1. 5-Card KPI Strip
        const float kKpiH = dp(72.0f);
        const float gap = dp(8.0f);
        const float avail_w = ImGui::GetContentRegionAvail().x;
        const float card_w = std::max(dp(90.0f), (avail_w - 4.0f * gap) / 5.0f);

        drawKpiCard("##ps_kpi1", "EXPECTED RETURN",
                    sol.ok ? fmtPct(sol.expected_return, 2) : "-",
                    sol.ok ? sol.strategy_name : "Run Optimizer",
                    ThemePalette::Cobalt, card_w, kKpiH);
        ImGui::SameLine(0.0f, gap);
        drawKpiCard("##ps_kpi2", "PORTFOLIO VOLATILITY",
                    sol.ok ? fmtPct(sol.volatility, 2) : "-",
                    quant::covarianceMethodLabel(ps.cov_method),
                    ThemePalette::Amber, card_w, kKpiH);
        ImGui::SameLine(0.0f, gap);
        drawKpiCard("##ps_kpi3", "PORTFOLIO SHARPE",
                    sol.ok ? fmtDec(sol.sharpe, 2) : "-",
                    sol.ok ? ("Effective N: " + fmtDec(sol.effective_n, 2) + " assets") : "",
                    ThemePalette::MintTeal, card_w, kKpiH);
        ImGui::SameLine(0.0f, gap);
        drawKpiCard("##ps_kpi4", "95% PERIOD CVaR",
                    sol.ok ? fmtPct(sol.cvar_95_period, 2) : "-",
                    ps.opt_suite.cov.method == quant::CovarianceMethod::LedoitWolf
                        ? ("LW Shrinkage: " + fmtDec(ps.opt_suite.cov.lw_shrinkage, 2))
                        : ("MP Edge: " + fmtDec(ps.opt_suite.cov.rmt_lambda_plus, 2)),
                    ThemePalette::CoralRose, card_w, kKpiH);
        ImGui::SameLine(0.0f, gap);
        std::string pair_val = "-";
        std::string pair_sub = "Cointegration Scanner";
        if (ps.stat_arb.ok && !ps.stat_arb.pairs.empty()) {
            const auto& top = ps.stat_arb.pairs.front();
            if (top.eg_pvalue <= 0.00051) pair_val = "p < 0.001";
            else if (top.eg_pvalue >= 0.90) pair_val = "p > 0.90";
            else pair_val = "p=" + fmtDec(top.eg_pvalue, 3);
            pair_sub = top.asset_a + "/" + top.asset_b + " (Z=" + fmtDec(top.current_zscore, 1) + ")";
        }
        drawKpiCard("##ps_kpi5", "TOP COINT. PAIR", pair_val, pair_sub, ThemePalette::Violet, card_w, kKpiH);

        ImGui::Spacing();

        // 2. Sub-View Tabs
        static constexpr std::array<const char*, 4> kSubTabs = {
            "Efficient Frontier & Weights",
            "Covariance, PCA & Heatmap",
            "Stat-Arb Pairs Scanner",
            "Lead-Lag & Granger"
        };
        for (int i = 0; i < 4; ++i) {
            if (i > 0) ImGui::SameLine(0.0f, dp(6.0f));
            const bool act = (state.portfolio.active_subtab == i);
            ImGui::PushStyleColor(ImGuiCol_Button, act ? ImVec4(0.157f, 0.255f, 0.431f, 1.0f) : ThemePalette::CardBg);
            ImGui::PushStyleColor(ImGuiCol_Border, act ? ThemePalette::Cobalt : ThemePalette::Hairline);
            ImGui::PushStyleColor(ImGuiCol_Text, act ? ThemePalette::TextPrimary : ThemePalette::TextSecondary);
            if (ImGui::Button(kSubTabs[static_cast<size_t>(i)])) {
                state.portfolio.active_subtab = i;
            }
            ImGui::PopStyleColor(3);
        }

        ImGui::Spacing();

        ImGui::PushStyleColor(ImGuiCol_ChildBg, ThemePalette::CardBg);
        ImGui::PushStyleColor(ImGuiCol_Border, ThemePalette::Hairline);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(10.0f), dp(8.0f)));
        if (ImGui::BeginChild("##PortMainCard", ImVec2(-1.0f, -1.0f), ImGuiChildFlags_Borders)) {
            switch (state.portfolio.active_subtab) {
                case 0: drawFrontierWeightsTab(state); break;
                case 1: drawCovPcaHeatmapTab(state); break;
                case 2: drawPairsScannerTab(state); break;
                case 3: drawLeadLagGrangerTab(state); break;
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

void drawPortfolioStatArbRightPanel(AppState& state, float x, float y, float width, float height) {
    ImGui::SetNextWindowPos(ImVec2(x, y));
    ImGui::SetNextWindowSize(ImVec2(width, height));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ThemePalette::CardBg);
    ImGui::PushStyleColor(ImGuiCol_Border, ThemePalette::Hairline);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(10.0f), dp(8.0f)));

    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                                   ImGuiWindowFlags_NoSavedSettings;

    if (ImGui::Begin("##RightPortfolioPanel", nullptr, flags)) {
        auto& ps = state.portfolio;
        const auto wstat = state.worker.status();
        drawSectionHeader("OPTIMIZER ENGINE");
        if (wstat.busy) {
            ImGui::ProgressBar(wstat.progress, ImVec2(-1.0f, dp(14.0f)));
        } else {
            drawPillBadge("READY", ThemePalette::MintTeal);
        }

        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.157f, 0.278f, 0.490f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Border, ThemePalette::Cobalt);
        if (ImGui::Button("Run Optimization & Stat-Arb", ImVec2(-1.0f, dp(28.0f)))) {
            state.runPortfolioAndStatArbAsync();
        }
        ImGui::PopStyleColor(2);

        ImGui::Spacing();
        drawSectionHeader("COVARIANCE & STRATEGY");
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::BeginCombo("##CovMethod", quant::covarianceMethodLabel(ps.cov_method))) {
            static constexpr quant::CovarianceMethod kMethods[] = {
                quant::CovarianceMethod::Sample,
                quant::CovarianceMethod::LedoitWolf,
                quant::CovarianceMethod::Ewma,
                quant::CovarianceMethod::RmtMarchenkoPastur
            };
            for (auto m : kMethods) {
                if (ImGui::Selectable(quant::covarianceMethodLabel(m), ps.cov_method == m)) {
                    ps.cov_method = m;
                    state.runPortfolioAndStatArbAsync();
                }
            }
            ImGui::EndCombo();
        }

        static const char* kStrats[] = {
            "Min-Variance (Markowitz)",
            "Max-Sharpe (Tangency)",
            "Target Return",
            "Black-Litterman",
            "Risk Parity (ERC)",
            "Hierarchical Risk Parity",
            "Min-CVaR (95% Tail)"
        };
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::Combo("##ActiveStrat", &ps.active_strategy, kStrats, 7);

        ImGui::Spacing();
        drawSectionHeader("BOX CONSTRAINTS & TARGET");
        float min_w = static_cast<float>(ps.constraints.min_weight * 100.0);
        float max_w = static_cast<float>(ps.constraints.max_weight * 100.0);
        float tgt_r = static_cast<float>(ps.constraints.target_return * 100.0);
        float rf = static_cast<float>(ps.constraints.risk_free_annual * 100.0);

        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderFloat("##MinW", &min_w, 0.0f, 25.0f, "Min Weight: %.0f%%")) {
            ps.constraints.min_weight = min_w * 0.01;
        }
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderFloat("##MaxW", &max_w, 20.0f, 100.0f, "Max Weight: %.0f%%")) {
            ps.constraints.max_weight = max_w * 0.01;
        }
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderFloat("##TgtRet", &tgt_r, 0.0f, 35.0f, "Target Return: %.1f%%")) {
            ps.constraints.target_return = tgt_r * 0.01;
        }
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderFloat("##PortRf", &rf, 0.0f, 10.0f, "Risk-Free: %.2f%%")) {
            ps.constraints.risk_free_annual = rf * 0.01;
        }

        // Interactive Black-Litterman View Builder
        ImGui::Spacing();
        drawSectionHeader("BLACK-LITTERMAN VIEWS",
                          (std::to_string(ps.bl_views.size()) + " active").c_str());
        const auto& names = ps.opt_suite.asset_names;
        if (!names.empty()) {
            const int n_a = static_cast<int>(names.size());
            ps.new_view_asset = std::clamp(ps.new_view_asset, 0, n_a - 1);
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::BeginCombo("##BlAsset", names[static_cast<size_t>(ps.new_view_asset)].c_str())) {
                for (int i = 0; i < n_a; ++i) {
                    if (ImGui::Selectable(names[static_cast<size_t>(i)].c_str(), i == ps.new_view_asset)) {
                        ps.new_view_asset = i;
                    }
                }
                ImGui::EndCombo();
            }

            float vret = static_cast<float>(ps.new_view_return * 100.0);
            float vconf = static_cast<float>(ps.new_view_conf * 100.0);
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::SliderFloat("##BlRet", &vret, -20.0f, 40.0f, "View Return: %+.1f%%")) {
                ps.new_view_return = vret * 0.01;
            }
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::SliderFloat("##BlConf", &vconf, 10.0f, 95.0f, "Confidence: %.0f%%")) {
                ps.new_view_conf = vconf * 0.01;
            }

            if (ImGui::Button("Add View", ImVec2(dp(110.0f), 0.0f))) {
                ps.bl_views.push_back({ps.new_view_asset, -1, ps.new_view_return, ps.new_view_conf});
                ps.active_strategy = 3;
                state.runPortfolioAndStatArbAsync();
            }
            ImGui::SameLine();
            if (ImGui::Button("Clear Views", ImVec2(-1.0f, 0.0f))) {
                ps.bl_views.clear();
                state.runPortfolioAndStatArbAsync();
            }

            for (size_t i = 0; i < ps.bl_views.size(); ++i) {
                const auto& v = ps.bl_views[i];
                if (v.asset_idx >= 0 && v.asset_idx < n_a) {
                    ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::Violet);
                    ImGui::Text("- %s: %+.1f%% (%.0f%% conf)",
                                names[static_cast<size_t>(v.asset_idx)].c_str(),
                                v.expected_return * 100.0, v.confidence * 100.0);
                    ImGui::PopStyleColor();
                }
            }
        }

        // Stat-Arb Settings
        ImGui::Spacing();
        drawSectionHeader("STAT-ARB & CAUSALITY");
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::SliderInt("##GrangerLags", &ps.granger_lags, 1, 8, "Granger Lags: %d");
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::SliderInt("##XcorrLag", &ps.xcorr_max_lag, 5, 40, "Max Lead-Lag: +/-%d");
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            state.updateSelectedPairCrossCorr();
        }
    }
    ImGui::End();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
}

} // namespace fiskal::ui
