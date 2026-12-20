#include "ui/SignalsBacktestWorkspace.h"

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

void drawBacktestTab(const AppState& state) {
    const auto& sg = state.signals;
    const auto& bt = sg.backtest;
    if (!bt.ok || sg.x_axis.size() != bt.strategy_equity.size()) {
        ImGui::TextDisabled("Click 'Run Signals & Backtest' to evaluate strategy equity curve and trade log.");
        return;
    }

    const float avail_h = ImGui::GetContentRegionAvail().y;
    const float eq_h = std::max(dp(190.0f), avail_h * 0.56f);
    const float lw = std::max(1.5f, 1.9f * uiScale());

    if (beginInteractivePlot(("Strategy Equity Curve vs Buy & Hold  |  " + bt.strategy_name).c_str(),
                          ImVec2(-1.0f, eq_h), ImPlotFlags_Crosshairs)) {
        ImPlot::SetupAxes(sg.has_date_x ? "Date" : "Bar", "Portfolio Equity ($)",
                          ImPlotAxisFlags_None, ImPlotAxisFlags_None);
        if (sg.has_date_x) ImPlot::SetupAxisScale(ImAxis_X1, ImPlotScale_Time);

        ImPlot::PlotLine(bt.strategy_name.c_str(), sg.x_axis.data(), bt.strategy_equity.data(),
                         static_cast<int>(sg.x_axis.size()),
                         ImPlotSpec(ImPlotProp_LineColor, ThemePalette::MintTeal, ImPlotProp_LineWeight, lw * 1.1f));
        ImPlot::PlotLine("Buy & Hold Benchmark", sg.x_axis.data(), bt.buy_hold_equity.data(),
                         static_cast<int>(sg.x_axis.size()),
                         ImPlotSpec(ImPlotProp_LineColor, ThemePalette::Cobalt, ImPlotProp_LineWeight, lw * 0.85f));
        drawPlotHoverDots(sg.x_axis.data(), sg.x_axis.size(), {
            {bt.strategy_name.c_str(), bt.strategy_equity.data(), bt.strategy_equity.size(), ThemePalette::MintTeal, "$", "", -1, nullptr},
            {"Buy & Hold", bt.buy_hold_equity.data(), bt.buy_hold_equity.size(), ThemePalette::Cobalt, "$", "", -1, nullptr}
        }, sg.has_date_x, sg.has_date_x ? nullptr : "Bar", "", 0);
        ImPlot::EndPlot();
    }

    ImGui::Spacing();
    char hint[160];
    std::snprintf(hint, sizeof(hint),
                  "Trades: %d  |  Win Rate: %.1f%%  |  Avg Trade: %+.2f%%  |  Total Comm+Slip: $%.0f",
                  bt.total_trades, bt.win_rate_pct, bt.avg_trade_return_pct, bt.total_costs_usd);
    drawSectionHeader("STRATEGY TRADE LOG", hint);

    if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
    if (ImGui::BeginTable("##TradeLogTbl", 8,
                          ImGuiTableFlags_ScrollX | ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg |
                              ImGuiTableFlags_BordersOuter | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp,
                          ImVec2(0.0f, 0.0f))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed, dp(36.0f));
        ImGui::TableSetupColumn("Side", ImGuiTableColumnFlags_WidthFixed, dp(52.0f));
        ImGui::TableSetupColumn("Entry Date");
        ImGui::TableSetupColumn("Exit Date");
        ImGui::TableSetupColumn("Entry Px");
        ImGui::TableSetupColumn("Exit Px");
        ImGui::TableSetupColumn("Bars");
        ImGui::TableSetupColumn("Net Return");
        ImGui::TableHeadersRow();

        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(bt.trades.size()));
        while (clipper.Step()) {
            for (int row_i = clipper.DisplayStart; row_i < clipper.DisplayEnd; ++row_i) {
                const size_t i = bt.trades.size() - 1 - static_cast<size_t>(row_i);
                const auto& tr = bt.trades[i];
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0); ImGui::Text("%zu", i + 1);
                ImGui::TableSetColumnIndex(1);
                ImGui::PushStyleColor(ImGuiCol_Text, tr.side > 0 ? ThemePalette::MintTeal : ThemePalette::CoralRose);
                ImGui::TextUnformatted(tr.side > 0 ? "LONG" : "SHORT");
                ImGui::PopStyleColor();
                ImGui::TableSetColumnIndex(2); ImGui::TextUnformatted(tr.entry_date.c_str());
                ImGui::TableSetColumnIndex(3); ImGui::TextUnformatted(tr.exit_date.c_str());
                ImGui::TableSetColumnIndex(4); ImGui::Text("%.2f", tr.entry_price);
                ImGui::TableSetColumnIndex(5); ImGui::Text("%.2f", tr.exit_price);
                ImGui::TableSetColumnIndex(6); ImGui::Text("%zu", tr.holding_bars);
                ImGui::TableSetColumnIndex(7);
                ImGui::PushStyleColor(ImGuiCol_Text, tr.net_return_pct >= 0.0 ? ThemePalette::MintTeal : ThemePalette::CoralRose);
                ImGui::Text("%+.2f%% ($%+.0f)", tr.net_return_pct, tr.pnl_usd);
                ImGui::PopStyleColor();
            }
        }
        ImGui::EndTable();
    }
    if (appFonts().mono_regular) ImGui::PopFont();
}

void drawRegimesChangePointsTab(const AppState& state) {
    const auto& sg = state.signals;
    const auto& hmm = sg.hmm;
    const auto& cps = sg.changepoints;
    if (!hmm.converged || sg.prices.empty()) {
        ImGui::TextDisabled("Run Signals & Backtest to fit Gaussian HMM (Baum-Welch + Viterbi) and PELT Change-Points.");
        return;
    }

    const float avail_h = ImGui::GetContentRegionAvail().y;
    const float p1_h = std::max(dp(180.0f), avail_h * 0.45f);
    const float p2_h = std::max(dp(120.0f), avail_h * 0.28f);
    const float lw = std::max(1.5f, 1.9f * uiScale());

    // 1. Price overlaid with Viterbi Regimes + PELT Structural Change-Points
    if (beginInteractivePlot("Price Series with HMM Viterbi Regimes & PELT Structural Change-Points",
                          ImVec2(-1.0f, p1_h), ImPlotFlags_Crosshairs)) {
        ImPlot::SetupAxes(sg.has_date_x ? "Date" : "Bar", sg.series_name.c_str(),
                          ImPlotAxisFlags_None, ImPlotAxisFlags_None);
        if (sg.has_date_x) ImPlot::SetupAxisScale(ImAxis_X1, ImPlotScale_Time);

        ImPlot::PlotLine(sg.series_name.c_str(), sg.x_axis.data(), sg.prices.data(),
                         static_cast<int>(sg.x_axis.size()),
                         ImPlotSpec(ImPlotProp_LineColor, ThemePalette::Cobalt, ImPlotProp_LineWeight, lw));

        // Scatter points colored by Viterbi state
        static const ImVec4 kRegCols[3] = {ThemePalette::MintTeal, ThemePalette::Violet, ThemePalette::CoralRose};
        const size_t offset = (sg.prices.size() > hmm.viterbi_states.size()) ? (sg.prices.size() - hmm.viterbi_states.size()) : 0;
        for (int k = 0; k < hmm.num_states; ++k) {
            std::vector<double> rx, ry;
            for (size_t t = 0; t < hmm.viterbi_states.size(); ++t) {
                if (hmm.viterbi_states[t] == k) {
                    rx.push_back(sg.x_axis[t + offset]);
                    ry.push_back(sg.prices[t + offset]);
                }
            }
            if (!rx.empty()) {
                ImPlot::PlotScatter(hmm.state_labels[static_cast<size_t>(k)].c_str(), rx.data(), ry.data(),
                                    static_cast<int>(rx.size()),
                                    ImPlotSpec(ImPlotProp_Marker, ImPlotMarker_Circle, ImPlotProp_MarkerSize, dp(2.8f),
                                               ImPlotProp_MarkerFillColor, kRegCols[k], ImPlotProp_LineColor, kRegCols[k]));
            }
        }

        // PELT structural change-point vertical markers
        if (cps.ok && !cps.indices.empty()) {
            std::vector<double> cp_x;
            for (size_t idx : cps.indices) {
                if (idx + offset < sg.x_axis.size()) cp_x.push_back(sg.x_axis[idx + offset]);
            }
            if (!cp_x.empty()) {
                ImPlot::PlotInfLines("PELT Change-Points", cp_x.data(), static_cast<int>(cp_x.size()),
                                     ImPlotSpec(ImPlotProp_LineColor, ThemePalette::Amber, ImPlotProp_LineWeight, 1.3f));
            }
        }
        drawPlotHoverDots(sg.x_axis.data(), sg.x_axis.size(),
                          {{sg.series_name.c_str(), sg.prices.data(), sg.prices.size(), ThemePalette::Cobalt, "", "", -1, nullptr}},
                          sg.has_date_x, sg.has_date_x ? nullptr : "Bar", "", 0);
        ImPlot::EndPlot();
    }

    // 2. Posterior Regime Probabilities gamma_t(k)
    if (beginInteractivePlot("HMM Smoothed Posterior Regime Probabilities P(State = k | Data)",
                             ImVec2(-1.0f, p2_h), ImPlotFlags_Crosshairs, false)) {
        ImPlot::SetupAxes(sg.has_date_x ? "Date" : "Bar", "Probability",
                          ImPlotAxisFlags_None, ImPlotAxisFlags_None);
        ImPlot::SetupAxisLimits(ImAxis_Y1, -0.05, 1.05, ImPlotCond_Once);
        if (sg.has_date_x) ImPlot::SetupAxisScale(ImAxis_X1, ImPlotScale_Time);

        static const ImVec4 kRegCols[3] = {ThemePalette::MintTeal, ThemePalette::Violet, ThemePalette::CoralRose};
        const size_t T = hmm.viterbi_states.size();
        const size_t offset = (sg.x_axis.size() > T) ? (sg.x_axis.size() - T) : 0;
        for (int k = 0; k < hmm.num_states; ++k) {
            ImPlot::PlotLine(hmm.state_labels[static_cast<size_t>(k)].c_str(),
                             sg.x_axis.data() + offset, hmm.posterior_probs[static_cast<size_t>(k)].data(),
                             static_cast<int>(T),
                             ImPlotSpec(ImPlotProp_LineColor, kRegCols[k], ImPlotProp_LineWeight, lw * 0.9f));
        }
        std::vector<HoverSeries> hhs;
        for (int k = 0; k < hmm.num_states; ++k) {
            hhs.push_back({hmm.state_labels[static_cast<size_t>(k)].c_str(),
                           hmm.posterior_probs[static_cast<size_t>(k)].data(), T, kRegCols[k], "", "", 3, nullptr});
        }
        drawPlotHoverDots(sg.x_axis.data() + offset, T, hhs, sg.has_date_x, sg.has_date_x ? nullptr : "Bar", "", 0);
        ImPlot::EndPlot();
    }

    ImGui::Spacing();
    drawSectionHeader("HMM REGIME PARAMETERS & MARKOV TRANSITION MATRIX");
    if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
    if (ImGui::BeginTable("##HmmTbl", 3 + hmm.num_states,
                          ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuter | ImGuiTableFlags_BordersInnerH |
                              ImGuiTableFlags_SizingStretchSame,
                          ImVec2(0.0f, 0.0f))) {
        ImGui::TableSetupColumn("Regime");
        ImGui::TableSetupColumn("Mean Ret");
        ImGui::TableSetupColumn("Period Vol");
        for (int j = 0; j < hmm.num_states; ++j) {
            char h[32];
            std::snprintf(h, sizeof(h), "P(->S%d)", j + 1);
            ImGui::TableSetupColumn(h);
        }
        ImGui::TableHeadersRow();
        for (int i = 0; i < hmm.num_states; ++i) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted(hmm.state_labels[static_cast<size_t>(i)].c_str());
            ImGui::TableSetColumnIndex(1); ImGui::Text("%+.3f%%", hmm.state_means[static_cast<size_t>(i)] * 100.0);
            ImGui::TableSetColumnIndex(2); ImGui::Text("%.3f%%", hmm.state_vols[static_cast<size_t>(i)] * 100.0);
            for (int j = 0; j < hmm.num_states; ++j) {
                ImGui::TableSetColumnIndex(3 + j);
                ImGui::Text("%.1f%%", hmm.transition_matrix[static_cast<size_t>(i)][static_cast<size_t>(j)] * 100.0);
            }
        }
        ImGui::EndTable();
    }
    if (appFonts().mono_regular) ImGui::PopFont();
}

void drawDecompFftTab(const AppState& state) {
    const auto& sg = state.signals;
    const auto& dc = sg.decomp;
    const auto& sp = sg.spectrum;
    if (!dc.ok) return;

    const float avail_w = ImGui::GetContentRegionAvail().x;
    const float avail_h = ImGui::GetContentRegionAvail().y;
    const float top_h = std::max(dp(180.0f), avail_h * 0.50f);
    const float gap = dp(8.0f);
    const bool side_by_side = (avail_w >= dp(620.0f));
    const float lw = std::max(1.5f, 1.9f * uiScale());

    // Top: Original vs Extracted Trend (STL / Hodrick-Prescott)
    const float left_w = side_by_side ? avail_w * 0.56f : avail_w;
    const float right_w = side_by_side ? (avail_w - left_w - gap) : avail_w;

    const char* d_title = (sg.decomp_mode == 0) ? "STL Decomposition: Series vs Smooth Trend"
                                                : "Hodrick-Prescott Filter: Series vs HP Trend";
    if (beginInteractivePlot(d_title, ImVec2(left_w, top_h), ImPlotFlags_Crosshairs)) {
        ImPlot::SetupAxes(sg.has_date_x ? "Date" : "Bar", "Level", ImPlotAxisFlags_None, ImPlotAxisFlags_None);
        if (sg.has_date_x) ImPlot::SetupAxisScale(ImAxis_X1, ImPlotScale_Time);

        ImPlot::PlotLine("Observed", sg.x_axis.data(), sg.prices.data(), static_cast<int>(sg.x_axis.size()),
                         ImPlotSpec(ImPlotProp_LineColor, ThemePalette::Cobalt, ImPlotProp_LineWeight, lw * 0.85f));
        ImPlot::PlotLine("Trend", sg.x_axis.data(), dc.trend.data(), static_cast<int>(dc.trend.size()),
                         ImPlotSpec(ImPlotProp_LineColor, ThemePalette::Amber, ImPlotProp_LineWeight, lw * 1.2f));
        drawPlotHoverDots(sg.x_axis.data(), sg.x_axis.size(), {
            {"Observed", sg.prices.data(), sg.prices.size(), ThemePalette::Cobalt, "", "", -1, nullptr},
            {"Trend", dc.trend.data(), dc.trend.size(), ThemePalette::Amber, "", "", -1, nullptr}
        }, sg.has_date_x, sg.has_date_x ? nullptr : "Bar", "", 0);
        ImPlot::EndPlot();
    }

    if (side_by_side) ImGui::SameLine(0.0f, gap);

    // Top Right: FFT Spectral Periodogram (Dominant Cycle Detector)
    std::string fft_title = "FFT Spectral Periodogram";
    if (sp.ok && !sp.top_cycles.empty()) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), " (Dominant Cycle: %.1f bars)", sp.top_cycles.front().period);
        fft_title += buf;
    }
    if (beginInteractivePlot(fft_title.c_str(), ImVec2(right_w, top_h), ImPlotFlags_Crosshairs)) {
        ImPlot::SetupAxes("Frequency (Cycles / Bar)", "Spectral Power", ImPlotAxisFlags_None, ImPlotAxisFlags_None);
        if (sp.ok && !sp.frequencies.empty()) {
            ImPlot::PlotLine("Power Spectrum", sp.frequencies.data(), sp.power.data(),
                             static_cast<int>(sp.frequencies.size()),
                             ImPlotSpec(ImPlotProp_LineColor, ThemePalette::Violet, ImPlotProp_LineWeight, lw));
            if (!sp.top_cycles.empty()) {
                std::vector<double> px, py;
                for (const auto& pk : sp.top_cycles) { px.push_back(pk.frequency); py.push_back(pk.power); }
                ImPlot::PlotScatter("Dominant Cycles", px.data(), py.data(), static_cast<int>(px.size()),
                                    ImPlotSpec(ImPlotProp_Marker, ImPlotMarker_Diamond, ImPlotProp_MarkerSize, dp(5.5f),
                                               ImPlotProp_MarkerFillColor, ThemePalette::Amber, ImPlotProp_LineColor, ThemePalette::Amber));
            }
            drawPlotHoverDots(sp.frequencies.data(), sp.frequencies.size(),
                              {{"Spectral Power", sp.power.data(), sp.power.size(), ThemePalette::Violet, "", "", -1, nullptr}},
                              false, "Freq", "", 4);
        }
        ImPlot::EndPlot();
    }

    ImGui::Spacing();

    // Bottom: Seasonal + Cyclical Remainder Component
    if (beginInteractivePlot("Seasonal & Cyclical / Remainder Component", ImVec2(-1.0f, -1.0f), ImPlotFlags_Crosshairs)) {
        ImPlot::SetupAxes(sg.has_date_x ? "Date" : "Bar", "Component", ImPlotAxisFlags_None, ImPlotAxisFlags_None);
        if (sg.has_date_x) ImPlot::SetupAxisScale(ImAxis_X1, ImPlotScale_Time);

        if (sg.decomp_mode == 0 && dc.seasonal_period > 1) {
            ImPlot::PlotLine("Seasonal Component", sg.x_axis.data(), dc.seasonal.data(),
                             static_cast<int>(dc.seasonal.size()),
                             ImPlotSpec(ImPlotProp_LineColor, ThemePalette::MintTeal, ImPlotProp_LineWeight, lw));
        }
        ImPlot::PlotLine("Cyclical / Remainder", sg.x_axis.data(), dc.remainder.data(),
                         static_cast<int>(dc.remainder.size()),
                         ImPlotSpec(ImPlotProp_LineColor, ThemePalette::CoralRose, ImPlotProp_LineWeight, lw * 0.85f));
        std::vector<HoverSeries> dchs;
        if (sg.decomp_mode == 0 && dc.seasonal_period > 1) {
            dchs.push_back({"Seasonal", dc.seasonal.data(), dc.seasonal.size(), ThemePalette::MintTeal, "", "", -1, nullptr});
        }
        dchs.push_back({"Remainder", dc.remainder.data(), dc.remainder.size(), ThemePalette::CoralRose, "", "", -1, nullptr});
        drawPlotHoverDots(sg.x_axis.data(), sg.x_axis.size(), dchs, sg.has_date_x, sg.has_date_x ? nullptr : "Bar", "", 0);
        ImPlot::EndPlot();
    }
}

void drawIndicatorsAnomaliesTab(const AppState& state) {
    const auto& sg = state.signals;
    const auto& ind = sg.indicators;
    const auto& an = sg.anomalies;
    if (!ind.ok || sg.prices.empty()) return;

    const float avail_h = ImGui::GetContentRegionAvail().y;
    const float p1_h = std::max(dp(180.0f), avail_h * 0.46f);
    const float p2_h = std::max(dp(110.0f), avail_h * 0.25f);
    const float lw = std::max(1.5f, 1.85f * uiScale());

    // 1. Price + EMA Fast/Slow + Bollinger Bands + MAD & CUSUM Anomalies
    if (beginInteractivePlot("Price, EMA, Bollinger Bands & MAD/CUSUM Anomaly Overlays",
                          ImVec2(-1.0f, p1_h), ImPlotFlags_Crosshairs)) {
        ImPlot::SetupAxes(sg.has_date_x ? "Date" : "Bar", "Price", ImPlotAxisFlags_None, ImPlotAxisFlags_None);
        if (sg.has_date_x) ImPlot::SetupAxisScale(ImAxis_X1, ImPlotScale_Time);

        const int N = static_cast<int>(sg.x_axis.size());
        ImPlot::PlotShaded("Bollinger Band", sg.x_axis.data(), ind.bb_lower.data(), ind.bb_upper.data(), N,
                           ImPlotSpec(ImPlotProp_FillColor, ThemePalette::Cobalt, ImPlotProp_FillAlpha, 0.09f));
        ImPlot::PlotLine("Price", sg.x_axis.data(), sg.prices.data(), N,
                         ImPlotSpec(ImPlotProp_LineColor, ThemePalette::Cobalt, ImPlotProp_LineWeight, lw));
        ImPlot::PlotLine("EMA Fast", sg.x_axis.data(), ind.ema_fast.data(), N,
                         ImPlotSpec(ImPlotProp_LineColor, ThemePalette::MintTeal, ImPlotProp_LineWeight, lw * 0.85f));
        ImPlot::PlotLine("EMA Slow", sg.x_axis.data(), ind.ema_slow.data(), N,
                         ImPlotSpec(ImPlotProp_LineColor, ThemePalette::Amber, ImPlotProp_LineWeight, lw * 0.85f));

        if (an.ok && !an.mad_anomaly_indices.empty()) {
            std::vector<double> ax, ay;
            for (size_t idx : an.mad_anomaly_indices) {
                if (idx < sg.prices.size()) { ax.push_back(sg.x_axis[idx]); ay.push_back(sg.prices[idx]); }
            }
            ImPlot::PlotScatter("MAD Z-Score Anomaly", ax.data(), ay.data(), static_cast<int>(ax.size()),
                                ImPlotSpec(ImPlotProp_Marker, ImPlotMarker_Diamond, ImPlotProp_MarkerSize, dp(5.5f),
                                           ImPlotProp_MarkerFillColor, ThemePalette::CoralRose, ImPlotProp_LineColor, ThemePalette::CoralRose));
        }
        if (an.ok && !an.cusum_anomaly_indices.empty()) {
            std::vector<double> cx, cy;
            for (size_t idx : an.cusum_anomaly_indices) {
                if (idx < sg.prices.size()) { cx.push_back(sg.x_axis[idx]); cy.push_back(sg.prices[idx]); }
            }
            ImPlot::PlotScatter("CUSUM Shift Alarm", cx.data(), cy.data(), static_cast<int>(cx.size()),
                                ImPlotSpec(ImPlotProp_Marker, ImPlotMarker_Up, ImPlotProp_MarkerSize, dp(5.0f),
                                           ImPlotProp_MarkerFillColor, ThemePalette::Violet, ImPlotProp_LineColor, ThemePalette::Violet));
        }
        drawPlotHoverDots(sg.x_axis.data(), sg.x_axis.size(), {
            {"Price", sg.prices.data(), sg.prices.size(), ThemePalette::Cobalt, "", "", -1, nullptr},
            {"EMA Fast", ind.ema_fast.data(), ind.ema_fast.size(), ThemePalette::MintTeal, "", "", -1, nullptr},
            {"EMA Slow", ind.ema_slow.data(), ind.ema_slow.size(), ThemePalette::Amber, "", "", -1, nullptr}
        }, sg.has_date_x, sg.has_date_x ? nullptr : "Bar", "", 0);
        ImPlot::EndPlot();
    }

    // 2. Wilder RSI (14) with 30/70 thresholds
    if (beginInteractivePlot("Relative Strength Index (RSI)", ImVec2(-1.0f, p2_h), ImPlotFlags_Crosshairs, false)) {
        ImPlot::SetupAxes(sg.has_date_x ? "Date" : "Bar", "RSI", ImPlotAxisFlags_None, ImPlotAxisFlags_None);
        ImPlot::SetupAxisLimits(ImAxis_Y1, 0.0, 100.0, ImPlotCond_Once);
        if (sg.has_date_x) ImPlot::SetupAxisScale(ImAxis_X1, ImPlotScale_Time);

        const double ob = sg.bt_cfg.rsi_overbought, os = sg.bt_cfg.rsi_oversold;
        ImPlot::PlotInfLines("Overbought", &ob, 1, ImPlotSpec(ImPlotProp_LineColor, ThemePalette::CoralRose, ImPlotProp_Flags, ImPlotInfLinesFlags_Horizontal));
        ImPlot::PlotInfLines("Oversold", &os, 1, ImPlotSpec(ImPlotProp_LineColor, ThemePalette::MintTeal, ImPlotProp_Flags, ImPlotInfLinesFlags_Horizontal));
        ImPlot::PlotLine("RSI", sg.x_axis.data(), ind.rsi.data(), static_cast<int>(ind.rsi.size()),
                         ImPlotSpec(ImPlotProp_LineColor, ThemePalette::Violet, ImPlotProp_LineWeight, lw));
        drawPlotHoverDots(sg.x_axis.data(), sg.x_axis.size(),
                          {{"RSI", ind.rsi.data(), ind.rsi.size(), ThemePalette::Violet, "", "", 2, nullptr}},
                          sg.has_date_x, sg.has_date_x ? nullptr : "Bar", "", 0);
        ImPlot::EndPlot();
    }

    // 3. MACD (12, 26, 9)
    if (beginInteractivePlot("MACD (Line, Signal & Histogram)", ImVec2(-1.0f, -1.0f), ImPlotFlags_Crosshairs)) {
        ImPlot::SetupAxes(sg.has_date_x ? "Date" : "Bar", "MACD", ImPlotAxisFlags_None, ImPlotAxisFlags_None);
        if (sg.has_date_x) ImPlot::SetupAxisScale(ImAxis_X1, ImPlotScale_Time);

        const int N = static_cast<int>(ind.macd_line.size());
        if (ind.macd_hist.size() == sg.x_axis.size() && N > 1) {
            const double bar_w = std::max(1e-6, (sg.x_axis.back() - sg.x_axis.front()) / static_cast<double>(N) * 0.65);
            ImPlot::PlotBars("Histogram", sg.x_axis.data(), ind.macd_hist.data(), N, bar_w,
                             ImPlotSpec(ImPlotProp_FillColor, ThemePalette::Violet, ImPlotProp_FillAlpha, 0.35f,
                                        ImPlotProp_LineColor, ThemePalette::Violet));
        }
        ImPlot::PlotLine("MACD Line", sg.x_axis.data(), ind.macd_line.data(), N,
                         ImPlotSpec(ImPlotProp_LineColor, ThemePalette::Cobalt, ImPlotProp_LineWeight, lw));
        ImPlot::PlotLine("Signal (9)", sg.x_axis.data(), ind.macd_signal.data(), N,
                         ImPlotSpec(ImPlotProp_LineColor, ThemePalette::Amber, ImPlotProp_LineWeight, lw * 0.9f));
        drawPlotHoverDots(sg.x_axis.data(), sg.x_axis.size(), {
            {"MACD", ind.macd_line.data(), ind.macd_line.size(), ThemePalette::Cobalt, "", "", 3, nullptr},
            {"Signal", ind.macd_signal.data(), ind.macd_signal.size(), ThemePalette::Amber, "", "", 3, nullptr},
            {"Histogram", ind.macd_hist.data(), ind.macd_hist.size(), ThemePalette::Violet, "", "", 3, nullptr}
        }, sg.has_date_x, sg.has_date_x ? nullptr : "Bar", "", 0);
        ImPlot::EndPlot();
    }
}

} // namespace

void drawSignalsBacktestCenterWorkspace(AppState& state, float x, float y, float width, float height) {
    if ((state.signals.attempted_pipeline_gen != state.pipeline_generation ||
         state.signals.attempted_series_name != state.selected_series_name) &&
        !state.working_table.empty() && !state.worker.status().busy) {
        state.runSignalsAndBacktestAsync();
    }

    ImGui::SetNextWindowPos(ImVec2(x, y));
    ImGui::SetNextWindowSize(ImVec2(width, height));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ThemePalette::CanvasBg);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(10.0f), dp(8.0f)));

    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                                   ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                                   ImGuiWindowFlags_NoSavedSettings;

    if (ImGui::Begin("##CenterSignalsBacktest", nullptr, flags)) {
        const auto& sg = state.signals;
        const auto& bt = sg.backtest;

        const float kKpiH = dp(72.0f);
        const float gap = dp(8.0f);
        const float avail_w = ImGui::GetContentRegionAvail().x;
        const float card_w = std::max(dp(90.0f), (avail_w - 4.0f * gap) / 5.0f);

        char b1[64], s1[64], b2[64], s2[64], b3[64], s3[64], b4[64], s4[64], b5[64], s5[64];
        if (bt.ok) {
            std::snprintf(b1, sizeof(b1), "%.1f%% / %.2f", bt.strategy_perf.cagr * 100.0, bt.strategy_perf.sharpe);
            std::snprintf(s1, sizeof(s1), "%s", bt.strategy_name.c_str());
            std::snprintf(b2, sizeof(b2), "%.1f%% / %.2f", bt.buy_hold_perf.cagr * 100.0, bt.buy_hold_perf.sharpe);
            std::snprintf(s2, sizeof(s2), "Buy & Hold CAGR / Sharpe");
            std::snprintf(b3, sizeof(b3), "%.1f%% | %.0f%%", bt.strategy_perf.max_drawdown * 100.0, bt.win_rate_pct);
            std::snprintf(s3, sizeof(s3), "%d trades | PF %.2f", bt.total_trades, bt.strategy_perf.profit_factor);
        } else {
            std::snprintf(b1, sizeof(b1), "-"); std::snprintf(s1, sizeof(s1), "Run Backtest");
            std::snprintf(b2, sizeof(b2), "-"); std::snprintf(s2, sizeof(s2), "Benchmark");
            std::snprintf(b3, sizeof(b3), "-"); std::snprintf(s3, sizeof(s3), "Drawdown / Win");
        }
        if (sg.hmm.converged && sg.hmm.current_regime >= 0 &&
            sg.hmm.current_regime < static_cast<int>(sg.hmm.state_labels.size())) {
            std::snprintf(b4, sizeof(b4), "%s", sg.hmm.state_labels[static_cast<size_t>(sg.hmm.current_regime)].c_str());
            std::snprintf(s4, sizeof(s4), "%d-State HMM (Viterbi)", sg.hmm.num_states);
        } else {
            std::snprintf(b4, sizeof(b4), "-"); std::snprintf(s4, sizeof(s4), "HMM Regime");
        }
        std::snprintf(b5, sizeof(b5), "%zu CP | %zu Anom",
                      sg.changepoints.indices.size(),
                      sg.anomalies.mad_anomaly_indices.size() + sg.anomalies.cusum_anomaly_indices.size());
        std::snprintf(s5, sizeof(s5), "PELT + MAD/CUSUM");

        drawKpiCard("##sg_kpi1", "STRATEGY CAGR / SR", b1, s1, ThemePalette::MintTeal, card_w, kKpiH);
        ImGui::SameLine(0.0f, gap);
        drawKpiCard("##sg_kpi2", "BUY & HOLD CAGR / SR", b2, s2, ThemePalette::Cobalt, card_w, kKpiH);
        ImGui::SameLine(0.0f, gap);
        drawKpiCard("##sg_kpi3", "MAX DD / WIN RATE", b3, s3, ThemePalette::Amber, card_w, kKpiH);
        ImGui::SameLine(0.0f, gap);
        drawKpiCard("##sg_kpi4", "CURRENT HMM REGIME", b4, s4, ThemePalette::Violet, card_w, kKpiH);
        ImGui::SameLine(0.0f, gap);
        drawKpiCard("##sg_kpi5", "BREAKS & ANOMALIES", b5, s5, ThemePalette::CoralRose, card_w, kKpiH);

        ImGui::Spacing();

        static constexpr std::array<const char*, 4> kSubTabs = {
            "Strategy Backtester & Trade Log",
            "HMM Regimes & Change-Points",
            "Decomposition & FFT Spectrum",
            "Indicators & Anomalies"
        };
        for (int i = 0; i < 4; ++i) {
            if (i > 0) ImGui::SameLine(0.0f, dp(6.0f));
            const bool act = (state.signals.active_subtab == i);
            ImGui::PushStyleColor(ImGuiCol_Button, act ? ImVec4(0.157f, 0.255f, 0.431f, 1.0f) : ThemePalette::CardBg);
            ImGui::PushStyleColor(ImGuiCol_Border, act ? ThemePalette::Cobalt : ThemePalette::Hairline);
            ImGui::PushStyleColor(ImGuiCol_Text, act ? ThemePalette::TextPrimary : ThemePalette::TextSecondary);
            if (ImGui::Button(kSubTabs[static_cast<size_t>(i)])) state.signals.active_subtab = i;
            ImGui::PopStyleColor(3);
        }

        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ThemePalette::CardBg);
        ImGui::PushStyleColor(ImGuiCol_Border, ThemePalette::Hairline);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(10.0f), dp(8.0f)));
        if (ImGui::BeginChild("##SigMainCard", ImVec2(-1.0f, -1.0f), ImGuiChildFlags_Borders)) {
            switch (state.signals.active_subtab) {
                case 0: drawBacktestTab(state); break;
                case 1: drawRegimesChangePointsTab(state); break;
                case 2: drawDecompFftTab(state); break;
                case 3: drawIndicatorsAnomaliesTab(state); break;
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

void drawSignalsBacktestRightPanel(AppState& state, float x, float y, float width, float height) {
    ImGui::SetNextWindowPos(ImVec2(x, y));
    ImGui::SetNextWindowSize(ImVec2(width, height));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ThemePalette::CardBg);
    ImGui::PushStyleColor(ImGuiCol_Border, ThemePalette::Hairline);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(10.0f), dp(8.0f)));

    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                                   ImGuiWindowFlags_NoSavedSettings;

    if (ImGui::Begin("##RightSignalsPanel", nullptr, flags)) {
        auto& sg = state.signals;
        const auto wstat = state.worker.status();
        drawSectionHeader("SIGNALS & BACKTEST");
        if (wstat.busy) ImGui::ProgressBar(wstat.progress, ImVec2(-1.0f, dp(14.0f)));
        else drawPillBadge("READY", ThemePalette::MintTeal);

        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.157f, 0.278f, 0.490f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Border, ThemePalette::Cobalt);
        if (ImGui::Button("Run Signals & Backtest", ImVec2(-1.0f, dp(28.0f)))) {
            state.runSignalsAndBacktestAsync();
        }
        ImGui::PopStyleColor(2);

        ImGui::Spacing();
        drawSectionHeader("STRATEGY RULES");
        int strat_i = static_cast<int>(sg.bt_cfg.strategy);
        static const char* kStrats[] = {"EMA Crossover", "RSI Mean-Reversion", "Z-Score Mean-Reversion", "Bollinger Band Breakout"};
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::Combo("##BtStrat", &strat_i, kStrats, 4)) {
            sg.bt_cfg.strategy = static_cast<quant::BacktestStrategyKind>(strat_i);
            state.runSignalsAndBacktestAsync();
        }
        ImGui::Checkbox("Allow Short Positions", &sg.bt_cfg.allow_short);

        if (sg.bt_cfg.strategy == quant::BacktestStrategyKind::EmaCrossover) {
            ImGui::SliderInt("EMA Fast", &sg.bt_cfg.ema_fast_period, 3, 50);
            ImGui::SliderInt("EMA Slow", &sg.bt_cfg.ema_slow_period, 10, 200);
        } else if (sg.bt_cfg.strategy == quant::BacktestStrategyKind::RsiMeanReversion) {
            ImGui::SliderInt("RSI Period", &sg.bt_cfg.rsi_period, 5, 30);
            float os = static_cast<float>(sg.bt_cfg.rsi_oversold), ob = static_cast<float>(sg.bt_cfg.rsi_overbought);
            if (ImGui::SliderFloat("Oversold", &os, 15.0f, 45.0f, "%.0f")) sg.bt_cfg.rsi_oversold = os;
            if (ImGui::SliderFloat("Overbought", &ob, 55.0f, 85.0f, "%.0f")) sg.bt_cfg.rsi_overbought = ob;
        } else if (sg.bt_cfg.strategy == quant::BacktestStrategyKind::PairsZScore) {
            ImGui::SliderInt("Z Window", &sg.bt_cfg.zscore_window, 10, 90);
            float ze = static_cast<float>(sg.bt_cfg.zscore_entry);
            if (ImGui::SliderFloat("Entry |Z|", &ze, 0.8f, 3.0f, "%.2f")) sg.bt_cfg.zscore_entry = ze;
        } else {
            ImGui::SliderInt("BB Period", &sg.bt_cfg.bb_period, 10, 60);
            float bm = static_cast<float>(sg.bt_cfg.bb_mult);
            if (ImGui::SliderFloat("BB Sigma", &bm, 1.0f, 3.5f, "%.2f")) sg.bt_cfg.bb_mult = bm;
        }

        float comm = static_cast<float>(sg.bt_cfg.commission_bps);
        float slip = static_cast<float>(sg.bt_cfg.slippage_bps);
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderFloat("##BtComm", &comm, 0.0f, 50.0f, "Commission: %.1f bps")) sg.bt_cfg.commission_bps = comm;
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderFloat("##BtSlip", &slip, 0.0f, 50.0f, "Slippage: %.1f bps")) sg.bt_cfg.slippage_bps = slip;

        ImGui::Spacing();
        drawSectionHeader("REGIMES, PELT & DECOMP");
        static const char* kDecomp[] = {"STL Seasonal Decomp", "Hodrick-Prescott Filter"};
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::Combo("##DecompMode", &sg.decomp_mode, kDecomp, 2);
        if (sg.decomp_mode == 0) {
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::SliderInt("##StlPer", &sg.stl_period, 2, 24, "STL Period: %d");
        } else {
            float log_lam = static_cast<float>(std::log10(std::max(1.0, sg.hp_lambda)));
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::SliderFloat("##HpLam", &log_lam, 0.8f, 5.5f, "HP log10(lam): %.2f")) {
                sg.hp_lambda = std::pow(10.0, static_cast<double>(log_lam));
            }
        }
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::SliderInt("##HmmK", &sg.hmm_states, 2, 3, "HMM Regimes: %d");
        float ppen = static_cast<float>(sg.pelt_penalty);
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderFloat("##PeltPen", &ppen, 0.5f, 4.0f, "PELT Penalty: %.2fx")) sg.pelt_penalty = ppen;
        float mth = static_cast<float>(sg.mad_threshold);
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderFloat("##MadTh", &mth, 2.0f, 5.0f, "MAD Z-Thresh: %.1f")) sg.mad_threshold = mth;

        if (sg.spectrum.ok && !sg.spectrum.top_cycles.empty()) {
            ImGui::Spacing();
            drawSectionHeader("DOMINANT FFT CYCLES");
            if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
            for (size_t i = 0; i < sg.spectrum.top_cycles.size(); ++i) {
                ImGui::Text("#%zu: Period = %.1f bars", i + 1, sg.spectrum.top_cycles[i].period);
            }
            if (appFonts().mono_regular) ImGui::PopFont();
        }
    }
    ImGui::End();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
}

} // namespace fiskal::ui
