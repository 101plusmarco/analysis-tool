#include "ui/CorporateDcfWorkspace.h"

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

std::string fmtPct(double frac, int prec = 1) {
    if (!std::isfinite(frac)) return "N/A";
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.*f%%", prec, frac * 100.0);
    return buf;
}

std::string fmtUsd(double v, int prec = 2) {
    if (!std::isfinite(v)) return "N/A";
    char buf[64];
    const double av = std::abs(v);
    const char* sgn = (v < 0.0) ? "-" : "";
    if (av >= 1e9) std::snprintf(buf, sizeof(buf), "%s$%.2fB", sgn, av / 1e9);
    else if (av >= 1e6) std::snprintf(buf, sizeof(buf), "%s$%.2fM", sgn, av / 1e6);
    else if (av >= 1e4) std::snprintf(buf, sizeof(buf), "%s$%.1fK", sgn, av / 1e3);
    else std::snprintf(buf, sizeof(buf), "%s$%.*f", sgn, prec, av);
    return buf;
}

void drawStatementsForensicsTab(const AppState& state) {
    const auto& corp = state.corporate.corp;
    if (!corp.ok || corp.ratios.empty()) {
        ImGui::TextDisabled("Load Quarterly Corporate Financials or any statement workbook to analyze ratios & forensic scores.");
        return;
    }

    const float avail_w = ImGui::GetContentRegionAvail().x;
    const float avail_h = ImGui::GetContentRegionAvail().y;
    const float top_h = std::max(dp(185.0f), avail_h * 0.48f);
    const float gap = dp(8.0f);
    const bool side_by_side = (avail_w >= dp(640.0f));
    const float left_w = side_by_side ? avail_w * 0.56f : avail_w;
    const float right_w = side_by_side ? (avail_w - left_w - gap) : avail_w;
    const float lw = std::max(1.5f, 1.9f * uiScale());

    // Subplot 1: Profitability & Return on Capital Trends
    const size_t n = corp.ratios.size();
    std::vector<double> xs(n), gm(n), ebitda_m(n), net_m(n), roe(n), roic(n);
    std::vector<const char*> labels(n);
    for (size_t i = 0; i < n; ++i) {
        xs[i] = static_cast<double>(i);
        gm[i] = corp.ratios[i].gross_margin * 100.0;
        ebitda_m[i] = corp.ratios[i].ebitda_margin * 100.0;
        net_m[i] = corp.ratios[i].net_margin * 100.0;
        roe[i] = corp.ratios[i].roe * 100.0;
        roic[i] = corp.ratios[i].roic * 100.0;
        labels[i] = corp.ratios[i].period_label.c_str();
    }

    if (beginInteractivePlot("Margins, ROE & ROIC Progression (%)", ImVec2(left_w, top_h), ImPlotFlags_Crosshairs)) {
        ImPlot::SetupAxes("Reporting Period", "Percent (%)", ImPlotAxisFlags_None, ImPlotAxisFlags_None);
        if (n <= 20) ImPlot::SetupAxisTicks(ImAxis_X1, xs.data(), static_cast<int>(n), labels.data());

        ImPlot::PlotLine("Gross Margin %", xs.data(), gm.data(), static_cast<int>(n),
                         ImPlotSpec(ImPlotProp_LineColor, ThemePalette::Cobalt, ImPlotProp_LineWeight, lw));
        ImPlot::PlotLine("EBITDA Margin %", xs.data(), ebitda_m.data(), static_cast<int>(n),
                         ImPlotSpec(ImPlotProp_LineColor, ThemePalette::MintTeal, ImPlotProp_LineWeight, lw));
        ImPlot::PlotLine("Net Margin %", xs.data(), net_m.data(), static_cast<int>(n),
                         ImPlotSpec(ImPlotProp_LineColor, ThemePalette::Amber, ImPlotProp_LineWeight, lw));
        ImPlot::PlotLine("ROE (Ann) %", xs.data(), roe.data(), static_cast<int>(n),
                         ImPlotSpec(ImPlotProp_LineColor, ThemePalette::Violet, ImPlotProp_LineWeight, lw * 0.9f));
        ImPlot::PlotLine("ROIC %", xs.data(), roic.data(), static_cast<int>(n),
                         ImPlotSpec(ImPlotProp_LineColor, ThemePalette::CoralRose, ImPlotProp_LineWeight, lw * 0.9f));

        drawPlotHoverDots(xs.data(), n, {
            {"Gross Margin", gm.data(), n, ThemePalette::Cobalt, "", "%", 2, nullptr},
            {"EBITDA Margin", ebitda_m.data(), n, ThemePalette::MintTeal, "", "%", 2, nullptr},
            {"Net Margin", net_m.data(), n, ThemePalette::Amber, "", "%", 2, nullptr},
            {"ROE (Ann)", roe.data(), n, ThemePalette::Violet, "", "%", 2, nullptr},
            {"ROIC", roic.data(), n, ThemePalette::CoralRose, "", "%", 2, nullptr}
        }, false, nullptr, "", 0, &labels);
        ImPlot::EndPlot();
    }

    if (side_by_side) ImGui::SameLine(0.0f, gap);

    // Subplot 2: Forensic Health Panel (Altman Z, Piotroski F 9-point, Beneish M, DuPont)
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ThemePalette::CanvasBg);
    if (ImGui::BeginChild("##ForensicCard", ImVec2(right_w, top_h), ImGuiChildFlags_Borders,
                          ImGuiWindowFlags_HorizontalScrollbar)) {
        const auto& latest_r = corp.ratios.back();
        drawSectionHeader("DUPONT ROE DECOMPOSITION", "ROE = Margin x Turn x Lev");
        if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
        ImGui::Text("Net Margin %.2f%%  x  Asset Turn %.2fx  x  Eq Mult %.2fx  =  %.2f%%",
                    latest_r.dupont_net_margin * 100.0,
                    latest_r.dupont_asset_turnover,
                    latest_r.dupont_equity_multiplier,
                    latest_r.dupont_roe * 100.0);

        ImGui::Spacing();
        drawSectionHeader("ALTMAN Z-SCORE & BENEISH M-SCORE");
        const ImVec4 zcol = (corp.altman_z.z_score > 2.99) ? ThemePalette::MintTeal
                            : (corp.altman_z.z_score >= 1.81 ? ThemePalette::Amber : ThemePalette::CoralRose);
        ImGui::PushStyleColor(ImGuiCol_Text, zcol);
        ImGui::Text("Altman Z = %.2f  [%s]", corp.altman_z.z_score, corp.altman_z.zone.c_str());
        ImGui::PopStyleColor();
        ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextMuted);
        ImGui::Text("  X1=%.2f  X2=%.2f  X3=%.2f  X4=%.2f  X5=%.2f",
                    corp.altman_z.x1_wc_ta, corp.altman_z.x2_re_ta, corp.altman_z.x3_ebit_ta,
                    corp.altman_z.x4_mcap_tl, corp.altman_z.x5_sales_ta);
        ImGui::PopStyleColor();

        const ImVec4 mcol = corp.beneish_m.manipulation_flag ? ThemePalette::CoralRose : ThemePalette::MintTeal;
        ImGui::PushStyleColor(ImGuiCol_Text, mcol);
        ImGui::Text("Beneish M = %.2f  [%s]", corp.beneish_m.m_score, corp.beneish_m.verdict.c_str());
        ImGui::PopStyleColor();
        ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextMuted);
        ImGui::Text("  DSRI=%.2f GMI=%.2f SGI=%.2f TATA=%+.3f LVGI=%.2f",
                    corp.beneish_m.dsri, corp.beneish_m.gmi, corp.beneish_m.sgi,
                    corp.beneish_m.tata, corp.beneish_m.lvgi);
        ImGui::PopStyleColor();

        ImGui::Spacing();
        drawSectionHeader("PIOTROSKI F-SCORE CHECKLIST",
                          (std::to_string(corp.piotroski_f.score) + " / 9  " + corp.piotroski_f.grade).c_str());
        for (const auto& c : corp.piotroski_f.criteria) {
            ImGui::PushStyleColor(ImGuiCol_Text, c.passed ? ThemePalette::MintTeal : ThemePalette::CoralRose);
            ImGui::Text("[%s]", c.passed ? "PASS" : "FAIL");
            ImGui::PopStyleColor();
            ImGui::SameLine(0.0f, dp(6.0f));
            ImGui::Text("%s (%s)", c.name, c.detail.c_str());
        }
        if (appFonts().mono_regular) ImGui::PopFont();
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();

    ImGui::Spacing();
    drawSectionHeader("HISTORICAL FINANCIAL RATIOS & GROWTH SCHEDULE",
                      corp.mapped_from_workbook ? "Mapped from Active Workbook" : "Previewing Sample Corporate Financials");

    if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
    if (ImGui::BeginTable("##CorpRatiosTbl", 11,
                          ImGuiTableFlags_ScrollX | ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg |
                              ImGuiTableFlags_BordersOuter | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_Resizable,
                          ImVec2(0.0f, 0.0f))) {
        ImGui::TableSetupScrollFreeze(1, 1);
        ImGui::TableSetupColumn("Period", ImGuiTableColumnFlags_WidthFixed, dp(72.0f));
        ImGui::TableSetupColumn("Revenue", ImGuiTableColumnFlags_WidthFixed, dp(78.0f));
        ImGui::TableSetupColumn("YoY%", ImGuiTableColumnFlags_WidthFixed, dp(64.0f));
        ImGui::TableSetupColumn("Gross%", ImGuiTableColumnFlags_WidthFixed, dp(64.0f));
        ImGui::TableSetupColumn("EBITDA%", ImGuiTableColumnFlags_WidthFixed, dp(68.0f));
        ImGui::TableSetupColumn("Net%", ImGuiTableColumnFlags_WidthFixed, dp(60.0f));
        ImGui::TableSetupColumn("ROE%", ImGuiTableColumnFlags_WidthFixed, dp(62.0f));
        ImGui::TableSetupColumn("ROIC%", ImGuiTableColumnFlags_WidthFixed, dp(62.0f));
        ImGui::TableSetupColumn("Curr.R", ImGuiTableColumnFlags_WidthFixed, dp(60.0f));
        ImGui::TableSetupColumn("Quick", ImGuiTableColumnFlags_WidthFixed, dp(58.0f));
        ImGui::TableSetupColumn("Debt/Eq", ImGuiTableColumnFlags_WidthFixed, dp(66.0f));
        ImGui::TableHeadersRow();

        for (size_t i = n; i-- > 0;) {
            const auto& p = corp.periods[i];
            const auto& r = corp.ratios[i];
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted(r.period_label.c_str());
            ImGui::TableSetColumnIndex(1); ImGui::Text("%.1f", p.revenue);
            ImGui::TableSetColumnIndex(2); ImGui::TextUnformatted(fmtPct(r.rev_yoy, 1).c_str());
            ImGui::TableSetColumnIndex(3); ImGui::Text("%.1f%%", r.gross_margin * 100.0);
            ImGui::TableSetColumnIndex(4); ImGui::Text("%.1f%%", r.ebitda_margin * 100.0);
            ImGui::TableSetColumnIndex(5); ImGui::Text("%.1f%%", r.net_margin * 100.0);
            ImGui::TableSetColumnIndex(6); ImGui::Text("%.1f%%", r.roe * 100.0);
            ImGui::TableSetColumnIndex(7); ImGui::Text("%.1f%%", r.roic * 100.0);
            ImGui::TableSetColumnIndex(8); ImGui::Text("%.2fx", r.current_ratio);
            ImGui::TableSetColumnIndex(9); ImGui::Text("%.2fx", r.quick_ratio);
            ImGui::TableSetColumnIndex(10); ImGui::Text("%.2fx", r.debt_to_equity);
        }
        ImGui::EndTable();
    }
    if (appFonts().mono_regular) ImGui::PopFont();
}

void drawDcfSensitivityTab(const AppState& state) {
    const auto& dcf = state.corporate.dcf_val;
    const auto& sens = state.corporate.sensitivity;
    if (!dcf.ok) {
        ImGui::TextDisabled("Configure DCF assumptions in the right panel.");
        return;
    }

    const float avail_w = ImGui::GetContentRegionAvail().x;
    const float avail_h = ImGui::GetContentRegionAvail().y;
    const float plot_h = std::max(dp(195.0f), avail_h * 0.54f);
    const float gap = dp(8.0f);
    const bool side_by_side = (avail_w >= dp(640.0f));
    const float left_w = side_by_side ? avail_w * 0.50f : avail_w;
    const float right_w = side_by_side ? (avail_w - left_w - gap) : avail_w;

    // 1. Projected Unlevered FCF & PV(FCF) Bars
    const size_t N = dcf.years.size();
    std::vector<double> x1(N), x2(N), ticks(N), ufcf(N), pv_fcf(N);
    std::vector<std::string> yr_str(N);
    std::vector<const char*> yr_lbl(N);
    for (size_t i = 0; i < N; ++i) {
        ticks[i] = static_cast<double>(i + 1);
        x1[i] = ticks[i] - 0.18;
        x2[i] = ticks[i] + 0.18;
        ufcf[i] = dcf.years[i].ufcf;
        pv_fcf[i] = dcf.years[i].pv_ufcf;
        yr_str[i] = "Y" + std::to_string(i + 1);
        yr_lbl[i] = yr_str[i].c_str();
    }

    if (beginInteractivePlot("Projected Unlevered Free Cash Flow vs Present Value", ImVec2(left_w, plot_h), ImPlotFlags_Crosshairs)) {
        ImPlot::SetupAxes("Projection Year", "Cash Flow ($M)", ImPlotAxisFlags_None, ImPlotAxisFlags_None);
        ImPlot::SetupAxisTicks(ImAxis_X1, ticks.data(), static_cast<int>(N), yr_lbl.data());

        ImPlot::PlotBars("Unlevered FCF", x1.data(), ufcf.data(), static_cast<int>(N), 0.34,
                         ImPlotSpec(ImPlotProp_FillColor, ThemePalette::Cobalt, ImPlotProp_FillAlpha, 0.78f, ImPlotProp_LineColor, ThemePalette::Cobalt));
        ImPlot::PlotBars("PV(UFCF)", x2.data(), pv_fcf.data(), static_cast<int>(N), 0.34,
                         ImPlotSpec(ImPlotProp_FillColor, ThemePalette::MintTeal, ImPlotProp_FillAlpha, 0.78f, ImPlotProp_LineColor, ThemePalette::MintTeal));

        drawPlotHoverDots(ticks.data(), N, {
            {"Unlevered FCF", ufcf.data(), N, ThemePalette::Cobalt, "$", "M", 2, x1.data()},
            {"PV(UFCF)", pv_fcf.data(), N, ThemePalette::MintTeal, "$", "M", 2, x2.data()}
        }, false, nullptr, "", 0, &yr_lbl);
        ImPlot::EndPlot();
    }

    if (side_by_side) ImGui::SameLine(0.0f, gap);

    // 2. 2D Sensitivity Heatmap: WACC (rows) vs Terminal Growth (cols) -> Implied Price/Share
    if (sens.ok) {
        const int G = static_cast<int>(sens.wacc_axis.size());
        std::vector<double> tpos(static_cast<size_t>(G));
        std::vector<std::string> w_lbls(static_cast<size_t>(G)), g_lbls(static_cast<size_t>(G));
        std::vector<const char*> w_ptrs(static_cast<size_t>(G)), g_ptrs(static_cast<size_t>(G));
        for (int i = 0; i < G; ++i) {
            tpos[static_cast<size_t>(i)] = static_cast<double>(i) + 0.5;
            char b1[24], b2[24];
            std::snprintf(b1, sizeof(b1), "%.1f%%", sens.wacc_axis[static_cast<size_t>(i)] * 100.0);
            std::snprintf(b2, sizeof(b2), "%.1f%%", sens.term_growth_axis[static_cast<size_t>(i)] * 100.0);
            w_lbls[static_cast<size_t>(i)] = b1;
            g_lbls[static_cast<size_t>(i)] = b2;
            w_ptrs[static_cast<size_t>(i)] = w_lbls[static_cast<size_t>(i)].c_str();
            g_ptrs[static_cast<size_t>(i)] = g_lbls[static_cast<size_t>(i)].c_str();
        }
        const auto [mn_it, mx_it] = std::minmax_element(sens.implied_prices.begin(), sens.implied_prices.end());
        ImPlot::PushColormap(ImPlotColormap_Viridis);
        if (beginInteractivePlot("2D Sensitivity: WACC vs Terminal Growth -> Implied Share Price ($)",
                              ImVec2(right_w, plot_h), ImPlotFlags_NoLegend | ImPlotFlags_NoMouseText)) {
            ImPlot::SetupAxes("Terminal Growth (g)", "WACC",
                              ImPlotAxisFlags_NoGridLines | ImPlotAxisFlags_NoTickMarks,
                              ImPlotAxisFlags_NoGridLines | ImPlotAxisFlags_NoTickMarks | ImPlotAxisFlags_Invert);
            ImPlot::SetupAxisLimits(ImAxis_X1, 0, G, ImPlotCond_Once);
            ImPlot::SetupAxisLimits(ImAxis_Y1, 0, G, ImPlotCond_Once);
            ImPlot::SetupAxisTicks(ImAxis_X1, tpos.data(), G, g_ptrs.data());
            ImPlot::SetupAxisTicks(ImAxis_Y1, tpos.data(), G, w_ptrs.data());
            ImPlot::PlotHeatmap("##DcfHeat", sens.implied_prices.data(), G, G, *mn_it, *mx_it, "$%.1f",
                                ImPlotPoint(0, 0), ImPlotPoint(G, G));
            if (ImPlot::IsPlotHovered()) {
                const ImPlotPoint mp = ImPlot::GetPlotMousePos();
                const int col_i = static_cast<int>(std::floor(mp.x));
                const int row_i = static_cast<int>(std::floor(mp.y));
                if (col_i >= 0 && col_i < G && row_i >= 0 && row_i < G) {
                    const double px_v = sens.implied_prices[static_cast<size_t>(row_i * G + col_i)];
                    drawPlotDotAt(static_cast<double>(col_i) + 0.5, static_cast<double>(row_i) + 0.5, ThemePalette::Amber);
                    if (ImGui::BeginTooltip()) {
                        if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
                        ImGui::Text("WACC %s  |  g %s", w_ptrs[static_cast<size_t>(row_i)], g_ptrs[static_cast<size_t>(col_i)]);
                        ImGui::Separator();
                        ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::Amber);
                        if (std::isfinite(px_v)) ImGui::Text("Implied Share Price: $%.2f", px_v);
                        else ImGui::TextUnformatted("Implied Share Price: N/A (WACC <= g)");
                        ImGui::PopStyleColor();
                        if (appFonts().mono_regular) ImGui::PopFont();
                        ImGui::EndTooltip();
                    }
                }
            }
            ImPlot::EndPlot();
        }
        ImPlot::PopColormap();
    }

    ImGui::Spacing();
    char bridge_hint[196];
    std::snprintf(bridge_hint, sizeof(bridge_hint),
                  "Gordon: $%.2f  |  Exit %.1fx: $%.2f  |  Blended EV: $%.0fM  |  TV Share: %.1f%%",
                  dcf.implied_price_gordon, state.corporate.dcf_in.exit_ebitda_multiple,
                  dcf.implied_price_multiple, dcf.enterprise_value_blended, dcf.tv_share_of_ev_pct);
    drawSectionHeader("EXPLICIT FREE CASH FLOW PROJECTION SCHEDULE ($M)", bridge_hint);

    if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
    if (ImGui::BeginTable("##DcfSchedTbl", 10,
                          ImGuiTableFlags_ScrollX | ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg |
                              ImGuiTableFlags_BordersOuter | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp,
                          ImVec2(0.0f, 0.0f))) {
        ImGui::TableSetupColumn("Year");
        ImGui::TableSetupColumn("Growth");
        ImGui::TableSetupColumn("Revenue");
        ImGui::TableSetupColumn("EBIT");
        ImGui::TableSetupColumn("NOPAT");
        ImGui::TableSetupColumn("D&A");
        ImGui::TableSetupColumn("CapEx");
        ImGui::TableSetupColumn("dNWC");
        ImGui::TableSetupColumn("UFCF");
        ImGui::TableSetupColumn("PV(UFCF)");
        ImGui::TableHeadersRow();

        for (const auto& y : dcf.years) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0); ImGui::Text("Year %d", y.year);
            ImGui::TableSetColumnIndex(1); ImGui::Text("%.1f%%", y.growth_rate * 100.0);
            ImGui::TableSetColumnIndex(2); ImGui::Text("%.1f", y.revenue);
            ImGui::TableSetColumnIndex(3); ImGui::Text("%.1f", y.ebit);
            ImGui::TableSetColumnIndex(4); ImGui::Text("%.1f", y.nopat);
            ImGui::TableSetColumnIndex(5); ImGui::Text("%.1f", y.da);
            ImGui::TableSetColumnIndex(6); ImGui::Text("-%.1f", y.capex);
            ImGui::TableSetColumnIndex(7); ImGui::Text("%+.1f", -y.change_nwc);
            ImGui::TableSetColumnIndex(8);
            ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::Cobalt);
            ImGui::Text("%.1f", y.ufcf);
            ImGui::PopStyleColor();
            ImGui::TableSetColumnIndex(9);
            ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::MintTeal);
            ImGui::Text("%.1f", y.pv_ufcf);
            ImGui::PopStyleColor();
        }
        ImGui::EndTable();
    }
    if (appFonts().mono_regular) ImGui::PopFont();
}

void drawMonteCarloDcfTab(AppState& state) {
    const auto& mc = state.corporate.mc_dcf_res;
    const double mkt_px = state.corporate.dcf_in.current_share_price;

    if (!mc.ok) {
        if (ImGui::Button("Run 10,000-Draw Monte Carlo DCF", ImVec2(dp(260.0f), dp(32.0f)))) {
            state.runMonteCarloDcfAsync();
        }
        return;
    }

    const float lw = std::max(1.5f, 2.0f * uiScale());
    if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ThemePalette::CanvasBg);
    if (ImGui::BeginChild("##McDcfBanner", ImVec2(-1.0f, dp(48.0f)), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar)) {
        ImGui::Text("Simulations: %d  |  Mean Fair Value: $%.2f  |  Median (P50): $%.2f  |  P10-P90: [$%.2f, $%.2f]",
                    mc.num_simulations, mc.mean_price, mc.median_price, mc.p10_price, mc.p90_price);
        ImGui::PushStyleColor(ImGuiCol_Text, mc.prob_undervalued_pct >= 50.0 ? ThemePalette::MintTeal : ThemePalette::CoralRose);
        ImGui::Text("Probability Undervalued vs Current Price ($%.2f): %.1f%%", mkt_px, mc.prob_undervalued_pct);
        ImGui::PopStyleColor();
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
    if (appFonts().mono_regular) ImGui::PopFont();

    ImGui::Spacing();
    if (beginInteractivePlot("Monte Carlo DCF Intrinsic Share Price Distribution (10,000 Draws)",
                          ImVec2(-1.0f, -1.0f), ImPlotFlags_Crosshairs)) {
        ImPlot::SetupAxes("Implied Fair Value / Share ($)", "Probability Density",
                          ImPlotAxisFlags_None, ImPlotAxisFlags_None);
        if (!mc.hist_centers.empty()) {
            ImPlot::PlotBars("Intrinsic Value Density", mc.hist_centers.data(), mc.hist_densities.data(),
                             static_cast<int>(mc.hist_centers.size()), mc.hist_bin_width * 0.90,
                             ImPlotSpec(ImPlotProp_FillColor, ThemePalette::Cobalt, ImPlotProp_FillAlpha, 0.55f, ImPlotProp_LineColor, ThemePalette::Cobalt));
        }
        double med = mc.median_price;
        double mkt = mkt_px;
        ImPlot::PlotInfLines("Median Fair Value", &med, 1,
                             ImPlotSpec(ImPlotProp_LineColor, ThemePalette::MintTeal, ImPlotProp_LineWeight, lw));
        ImPlot::PlotInfLines("Current Market Price", &mkt, 1,
                             ImPlotSpec(ImPlotProp_LineColor, ThemePalette::CoralRose, ImPlotProp_LineWeight, lw));
        if (!mc.hist_centers.empty()) {
            drawPlotHoverDots(mc.hist_centers.data(), mc.hist_centers.size(),
                              {{"Density", mc.hist_densities.data(), mc.hist_densities.size(),
                                ThemePalette::Cobalt, "", "", 4, nullptr}},
                              false, "Fair Value $", "", 2);
        }
        ImPlot::EndPlot();
    }
}

void drawFpaWaterfallAndSaasTab(const AppState& state) {
    const auto& wf = state.corporate.waterfall_rep;
    const auto& be = state.corporate.breakeven_rep;
    const auto& saas = state.corporate.saas_rep;

    const float avail_w = ImGui::GetContentRegionAvail().x;
    const float avail_h = ImGui::GetContentRegionAvail().y;
    const float plot_h = std::max(dp(200.0f), avail_h * 0.54f);
    const float gap = dp(8.0f);
    const bool side_by_side = (avail_w >= dp(640.0f));
    const float left_w = side_by_side ? avail_w * 0.54f : avail_w;
    const float right_w = side_by_side ? (avail_w - left_w - gap) : avail_w;
    const float lw = std::max(1.5f, 1.9f * uiScale());

    // 1. Custom Budget vs Actuals Variance Waterfall Chart (ImPlot + ImDrawList bridge bars)
    if (!wf.bars.empty()) {
        const size_t B = wf.bars.size();
        double y_min = 0.0, y_max = 10.0;
        std::vector<double> ticks(B);
        std::vector<const char*> labels(B);
        for (size_t i = 0; i < B; ++i) {
            ticks[i] = static_cast<double>(i);
            labels[i] = wf.bars[i].label.c_str();
            y_min = std::min({y_min, wf.bars[i].start_val, wf.bars[i].end_val});
            y_max = std::max({y_max, wf.bars[i].start_val, wf.bars[i].end_val});
        }
        const double pad = std::max((y_max - y_min) * 0.16, 10.0);

        if (ImPlot::BeginPlot("Budget vs Actuals Operating Profit Variance Waterfall ($M)",
                              ImVec2(left_w, plot_h), ImPlotFlags_NoLegend)) {
            static double last_ymin = 0.0, last_ymax = 0.0;
            static size_t last_b = 0;
            const double lim_y0 = y_min - pad * 0.4;
            const double lim_y1 = y_max + pad;
            const bool bounds_changed = (last_b != B || std::abs(last_ymin - lim_y0) > 1e-6 || std::abs(last_ymax - lim_y1) > 1e-6);
            last_b = B; last_ymin = lim_y0; last_ymax = lim_y1;
            const ImPlotCond lim_cond = bounds_changed ? ImPlotCond_Always : ImPlotCond_Once;

            ImPlot::SetupAxes("Variance Bridge", "Operating Profit ($M)", ImPlotAxisFlags_None, ImPlotAxisFlags_None);
            ImPlot::SetupAxisLimits(ImAxis_X1, -0.65, static_cast<double>(B) - 0.35, lim_cond);
            ImPlot::SetupAxisLimits(ImAxis_Y1, lim_y0, lim_y1, lim_cond);
            ImPlot::SetupAxisTicks(ImAxis_X1, ticks.data(), static_cast<int>(B), labels.data());

            ImDrawList* dl = ImPlot::GetPlotDrawList();
            ImPlot::PushPlotClipRect();
            const ImU32 conn_col = ImGui::ColorConvertFloat4ToU32(ThemePalette::TextMuted);
            const ImU32 txt_col = ImGui::ColorConvertFloat4ToU32(ThemePalette::TextPrimary);

            for (size_t i = 0; i < B; ++i) {
                const auto& bar = wf.bars[i];
                const double lo_y = std::min(bar.start_val, bar.end_val);
                const double hi_y = std::max(bar.start_val, bar.end_val);
                const ImVec2 p_tl = ImPlot::PlotToPixels(ImPlotPoint(static_cast<double>(i) - 0.30, hi_y));
                const ImVec2 p_br = ImPlot::PlotToPixels(ImPlotPoint(static_cast<double>(i) + 0.30, lo_y));

                const ImVec4 c4 = bar.is_total
                                      ? ThemePalette::Cobalt
                                      : (bar.is_favorable ? ThemePalette::MintTeal : ThemePalette::CoralRose);
                const ImU32 fill_u = ImGui::ColorConvertFloat4ToU32(ImVec4(c4.x, c4.y, c4.z, 0.78f));
                const ImU32 edge_u = ImGui::ColorConvertFloat4ToU32(c4);

                dl->AddRectFilled(p_tl, p_br, fill_u, 0.0f);
                dl->AddRect(p_tl, p_br, edge_u, 0.0f, 0, 1.0f);

                // Horizontal connector line to next bar
                if (i + 1 < B) {
                    const ImVec2 c0 = ImPlot::PlotToPixels(ImPlotPoint(static_cast<double>(i) + 0.30, bar.end_val));
                    const ImVec2 c1 = ImPlot::PlotToPixels(ImPlotPoint(static_cast<double>(i + 1) - 0.30, bar.end_val));
                    dl->AddLine(c0, c1, conn_col, 1.0f);
                }

                // Signed value annotation above bar
                char vbuf[32];
                if (bar.is_total) std::snprintf(vbuf, sizeof(vbuf), "%.1f", bar.delta);
                else std::snprintf(vbuf, sizeof(vbuf), "%+.1f", bar.delta);
                const ImVec2 tsz = ImGui::CalcTextSize(vbuf);
                dl->AddText(ImVec2(0.5f * (p_tl.x + p_br.x - tsz.x), p_tl.y - tsz.y - dp(3.0f)), txt_col, vbuf);
            }
            ImPlot::PopPlotClipRect();

            if (ImPlot::IsPlotHovered()) {
                const ImPlotPoint mp = ImPlot::GetPlotMousePos();
                const int idx = std::clamp(static_cast<int>(std::round(mp.x)), 0, static_cast<int>(B) - 1);
                const auto& bar = wf.bars[static_cast<size_t>(idx)];
                const ImVec4 c4 = bar.is_total
                                      ? ThemePalette::Cobalt
                                      : (bar.is_favorable ? ThemePalette::MintTeal : ThemePalette::CoralRose);
                drawPlotDotAt(static_cast<double>(idx), bar.end_val, c4);
                if (ImGui::BeginTooltip()) {
                    if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
                    ImGui::TextUnformatted(bar.label.c_str());
                    ImGui::Separator();
                    ImGui::PushStyleColor(ImGuiCol_Text, c4);
                    if (bar.is_total) ImGui::Text("Total: $%.2fM", bar.delta);
                    else ImGui::Text("Variance: $%+.2fM (End: $%.2fM)", bar.delta, bar.end_val);
                    ImGui::PopStyleColor();
                    if (appFonts().mono_regular) ImGui::PopFont();
                    ImGui::EndTooltip();
                }
            }
            ImPlot::EndPlot();
        }
    }

    if (side_by_side) ImGui::SameLine(0.0f, gap);

    // 2. Break-Even Cost-Volume-Profit Chart
    if (be.ok && beginInteractivePlot("Break-Even Analysis (Revenue vs Total Cost)",
                                   ImVec2(right_w, plot_h), ImPlotFlags_Crosshairs)) {
        ImPlot::SetupAxes("Units Sold", "Dollars ($)", ImPlotAxisFlags_None, ImPlotAxisFlags_None);
        const int K = static_cast<int>(be.curve_units.size());
        ImPlot::PlotLine("Total Revenue", be.curve_units.data(), be.curve_revenue.data(), K,
                         ImPlotSpec(ImPlotProp_LineColor, ThemePalette::MintTeal, ImPlotProp_LineWeight, lw));
        ImPlot::PlotLine("Total Cost", be.curve_units.data(), be.curve_total_cost.data(), K,
                         ImPlotSpec(ImPlotProp_LineColor, ThemePalette::CoralRose, ImPlotProp_LineWeight, lw));
        ImPlot::PlotLine("Fixed Costs", be.curve_units.data(), be.curve_fixed_cost.data(), K,
                         ImPlotSpec(ImPlotProp_LineColor, ThemePalette::TextMuted, ImPlotProp_LineWeight, lw * 0.75f));

        double bx = be.breakeven_units, by = be.breakeven_revenue;
        ImPlot::PlotScatter("Break-Even Point", &bx, &by, 1,
                            ImPlotSpec(ImPlotProp_Marker, ImPlotMarker_Diamond, ImPlotProp_MarkerSize, dp(6.0f),
                                       ImPlotProp_MarkerFillColor, ThemePalette::Amber, ImPlotProp_LineColor, ThemePalette::Amber));
        drawPlotHoverDots(be.curve_units.data(), be.curve_units.size(), {
            {"Total Revenue", be.curve_revenue.data(), be.curve_revenue.size(), ThemePalette::MintTeal, "$", "", -1, nullptr},
            {"Total Cost", be.curve_total_cost.data(), be.curve_total_cost.size(), ThemePalette::CoralRose, "$", "", -1, nullptr},
            {"Fixed Costs", be.curve_fixed_cost.data(), be.curve_fixed_cost.size(), ThemePalette::TextSecondary, "$", "", -1, nullptr}
        }, false, "Units", "", 0);
        ImPlot::EndPlot();
    }

    ImGui::Spacing();
    drawSectionHeader("SAAS UNIT ECONOMICS & BREAK-EVEN SCORECARD");

    if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
    if (ImGui::BeginTable("##SaasBeTbl", 4,
                          ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuter | ImGuiTableFlags_BordersInnerH |
                              ImGuiTableFlags_SizingStretchSame,
                          ImVec2(0.0f, 0.0f))) {
        ImGui::TableSetupColumn("SaaS Metric");
        ImGui::TableSetupColumn("Value");
        ImGui::TableSetupColumn("FP&A / Break-Even Metric");
        ImGui::TableSetupColumn("Value");
        ImGui::TableHeadersRow();

        auto row4 = [](const char* k1, const std::string& v1, const ImVec4& c1,
                       const char* k2, const std::string& v2, const ImVec4& c2) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted(k1);
            ImGui::TableSetColumnIndex(1); ImGui::PushStyleColor(ImGuiCol_Text, c1); ImGui::TextUnformatted(v1.c_str()); ImGui::PopStyleColor();
            ImGui::TableSetColumnIndex(2); ImGui::TextUnformatted(k2);
            ImGui::TableSetColumnIndex(3); ImGui::PushStyleColor(ImGuiCol_Text, c2); ImGui::TextUnformatted(v2.c_str()); ImGui::PopStyleColor();
        };

        char buf1[64], buf2[64];
        std::snprintf(buf1, sizeof(buf1), "%s (YoY %+.1f%%)", fmtUsd(saas.arr, 0).c_str(), saas.arr_yoy_growth_pct);
        if (be.ok) std::snprintf(buf2, sizeof(buf2), "%.0f units (%s)", be.breakeven_units, fmtUsd(be.breakeven_revenue, 0).c_str());
        else std::snprintf(buf2, sizeof(buf2), "N/A (Price <= Var Cost)");
        row4("ARR & Growth", buf1, ThemePalette::Cobalt, "Break-Even Volume", buf2, be.ok ? ThemePalette::Amber : ThemePalette::CoralRose);

        std::snprintf(buf1, sizeof(buf1), "%.2fx  (LTV %s / CAC %s)", saas.ltv_to_cac, fmtUsd(saas.ltv, 0).c_str(), fmtUsd(saas.cac, 0).c_str());
        if (be.ok) std::snprintf(buf2, sizeof(buf2), "%.1f%% ($%.2f/unit)", be.contribution_margin_ratio * 100.0, be.contribution_margin_unit);
        else std::snprintf(buf2, sizeof(buf2), "N/A");
        row4("LTV / CAC Ratio", buf1, saas.ltv_to_cac >= 3.0 ? ThemePalette::MintTeal : ThemePalette::Amber,
             "Contribution Margin", buf2, be.ok ? ThemePalette::TextPrimary : ThemePalette::TextMuted);

        std::snprintf(buf1, sizeof(buf1), "%.1f months (Life %.1fm)", saas.cac_payback_months, saas.customer_lifetime_months);
        if (be.ok) std::snprintf(buf2, sizeof(buf2), "%+.1f%% (DOL %.2fx)", be.margin_of_safety_pct, be.degree_of_operating_leverage);
        else std::snprintf(buf2, sizeof(buf2), "N/A");
        row4("CAC Payback", buf1, saas.cac_payback_months <= 12.0 ? ThemePalette::MintTeal : ThemePalette::Amber,
             "Margin of Safety", buf2, be.ok ? (be.margin_of_safety_pct > 0.0 ? ThemePalette::MintTeal : ThemePalette::CoralRose) : ThemePalette::TextMuted);

        if (saas.cash_generative) std::snprintf(buf1, sizeof(buf1), "Cash Generative (%s/mo)", fmtUsd(-saas.monthly_net_burn, 0).c_str());
        else std::snprintf(buf1, sizeof(buf1), "%.1f mo (Burn %s/mo)", saas.runway_months, fmtUsd(saas.monthly_net_burn, 0).c_str());
        std::snprintf(buf2, sizeof(buf2), "%+.1fM (%+.1f%% vs Budget)", wf.total_variance, wf.total_variance_pct);
        row4("Runway & Net Burn", buf1, saas.cash_generative || saas.runway_months >= 18.0 ? ThemePalette::MintTeal : ThemePalette::CoralRose,
             "EBIT Variance", buf2, wf.total_variance >= 0.0 ? ThemePalette::MintTeal : ThemePalette::CoralRose);

        std::snprintf(buf1, sizeof(buf1), "%.1f%%  (Magic #: %.2f)", saas.rule_of_40, saas.magic_number);
        if (be.ok) std::snprintf(buf2, sizeof(buf2), "%s", fmtUsd(be.current_operating_profit, 0).c_str());
        else std::snprintf(buf2, sizeof(buf2), "N/A");
        row4("Rule of 40", buf1, saas.rule_of_40 >= 40.0 ? ThemePalette::MintTeal : ThemePalette::Amber,
             "Current Operating Profit", buf2, be.ok ? (be.current_operating_profit >= 0.0 ? ThemePalette::MintTeal : ThemePalette::CoralRose) : ThemePalette::TextMuted);

        ImGui::EndTable();
    }
    if (appFonts().mono_regular) ImGui::PopFont();
}

} // namespace

void drawCorporateDcfCenterWorkspace(AppState& state, float x, float y, float width, float height) {
    if (state.corporate.synced_pipeline_gen != state.pipeline_generation || !state.corporate.corp.ok) {
        state.syncCorporateFromWorkbook();
    }

    ImGui::SetNextWindowPos(ImVec2(x, y));
    ImGui::SetNextWindowSize(ImVec2(width, height));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ThemePalette::CanvasBg);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(10.0f), dp(8.0f)));

    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                                   ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                                   ImGuiWindowFlags_NoSavedSettings;

    if (ImGui::Begin("##CenterCorporateDcf", nullptr, flags)) {
        const auto& cd = state.corporate;

        // 1. 5-Card KPI Strip
        const float kKpiH = dp(72.0f);
        const float gap = dp(8.0f);
        const float avail_w = ImGui::GetContentRegionAvail().x;
        const float card_w = std::max(dp(90.0f), (avail_w - 4.0f * gap) / 5.0f);

        char px_buf[64], up_buf[64];
        std::snprintf(px_buf, sizeof(px_buf), "$%.2f", cd.dcf_val.implied_price_blended);
        std::snprintf(up_buf, sizeof(up_buf), "%+.1f%% vs $%.2f mkt", cd.dcf_val.upside_pct, cd.dcf_in.current_share_price);
        drawKpiCard("##cd_kpi1", "IMPLIED FAIR VALUE", px_buf, up_buf,
                    cd.dcf_val.upside_pct >= 0.0 ? ThemePalette::MintTeal : ThemePalette::CoralRose, card_w, kKpiH);
        ImGui::SameLine(0.0f, gap);

        char wacc_buf[64], ke_buf[64];
        std::snprintf(wacc_buf, sizeof(wacc_buf), "%.2f%%", cd.dcf_val.wacc.wacc * 100.0);
        std::snprintf(ke_buf, sizeof(ke_buf), "Ke: %.1f%% | EV: $%.0fM", cd.dcf_val.wacc.cost_of_equity * 100.0, cd.dcf_val.enterprise_value_blended);
        drawKpiCard("##cd_kpi2", "WACC / EV", wacc_buf, ke_buf, ThemePalette::Cobalt, card_w, kKpiH);
        ImGui::SameLine(0.0f, gap);

        char z_buf[64];
        std::snprintf(z_buf, sizeof(z_buf), "%.2f", cd.corp.altman_z.z_score);
        const ImVec4 zc = (cd.corp.altman_z.z_score > 2.99) ? ThemePalette::MintTeal
                          : (cd.corp.altman_z.z_score >= 1.81 ? ThemePalette::Amber : ThemePalette::CoralRose);
        drawKpiCard("##cd_kpi3", "ALTMAN Z-SCORE", z_buf, cd.corp.altman_z.zone, zc, card_w, kKpiH);
        ImGui::SameLine(0.0f, gap);

        char fm_buf[64], m_sub[64];
        std::snprintf(fm_buf, sizeof(fm_buf), "F=%d/9 | M=%.2f", cd.corp.piotroski_f.score, cd.corp.beneish_m.m_score);
        std::snprintf(m_sub, sizeof(m_sub), "%s", cd.corp.beneish_m.manipulation_flag ? "Beneish Flagged" : "Forensic Clean");
        drawKpiCard("##cd_kpi4", "PIOTROSKI / BENEISH", fm_buf, m_sub,
                    cd.corp.beneish_m.manipulation_flag ? ThemePalette::CoralRose : ThemePalette::Violet, card_w, kKpiH);
        ImGui::SameLine(0.0f, gap);

        char saas_buf[64], r40_sub[64];
        std::snprintf(saas_buf, sizeof(saas_buf), "%.1fx LTV/CAC", cd.saas_rep.ltv_to_cac);
        std::snprintf(r40_sub, sizeof(r40_sub), "Rule of 40: %.1f%%", cd.saas_rep.rule_of_40);
        drawKpiCard("##cd_kpi5", "SAAS UNIT ECON", saas_buf, r40_sub, ThemePalette::Amber, card_w, kKpiH);

        ImGui::Spacing();

        // 2. Sub-View Tabs
        static constexpr std::array<const char*, 4> kSubTabs = {
            "Statements, Ratios & Forensics",
            "DCF Valuation & Sensitivity",
            "Monte Carlo DCF",
            "FP&A Waterfall, Break-Even & SaaS"
        };
        for (int i = 0; i < 4; ++i) {
            if (i > 0) ImGui::SameLine(0.0f, dp(6.0f));
            const bool act = (state.corporate.active_subtab == i);
            ImGui::PushStyleColor(ImGuiCol_Button, act ? ImVec4(0.157f, 0.255f, 0.431f, 1.0f) : ThemePalette::CardBg);
            ImGui::PushStyleColor(ImGuiCol_Border, act ? ThemePalette::Cobalt : ThemePalette::Hairline);
            ImGui::PushStyleColor(ImGuiCol_Text, act ? ThemePalette::TextPrimary : ThemePalette::TextSecondary);
            if (ImGui::Button(kSubTabs[static_cast<size_t>(i)])) {
                state.corporate.active_subtab = i;
            }
            ImGui::PopStyleColor(3);
        }

        ImGui::Spacing();

        ImGui::PushStyleColor(ImGuiCol_ChildBg, ThemePalette::CardBg);
        ImGui::PushStyleColor(ImGuiCol_Border, ThemePalette::Hairline);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(10.0f), dp(8.0f)));
        if (ImGui::BeginChild("##CorpMainCard", ImVec2(-1.0f, -1.0f), ImGuiChildFlags_Borders)) {
            switch (state.corporate.active_subtab) {
                case 0: drawStatementsForensicsTab(state); break;
                case 1: drawDcfSensitivityTab(state); break;
                case 2: drawMonteCarloDcfTab(state); break;
                case 3: drawFpaWaterfallAndSaasTab(state); break;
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

void drawCorporateDcfRightPanel(AppState& state, float x, float y, float width, float height) {
    ImGui::SetNextWindowPos(ImVec2(x, y));
    ImGui::SetNextWindowSize(ImVec2(width, height));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ThemePalette::CardBg);
    ImGui::PushStyleColor(ImGuiCol_Border, ThemePalette::Hairline);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(10.0f), dp(8.0f)));

    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                                   ImGuiWindowFlags_NoSavedSettings;

    if (ImGui::Begin("##RightCorporatePanel", nullptr, flags)) {
        auto& cd = state.corporate;
        bool changed = false;

        if (cd.using_fallback_sample) {
            if (ImGui::Button("Load Corporate Financials Sample", ImVec2(-1.0f, dp(26.0f)))) {
                state.loadSample(data::SampleDatasetId::CorporateFinancials);
            }
            ImGui::Spacing();
        }

        // 1. Interactive WACC Builder (CAPM + After-Tax Debt)
        drawSectionHeader("WACC BUILDER (CAPM)");
        auto sliderPct = [&](const char* id, double& val, float lo, float hi, const char* fmt) {
            float v = static_cast<float>(val * 100.0);
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::SliderFloat(id, &v, lo, hi, fmt)) {
                val = v * 0.01;
                changed = true;
            }
        };
        auto sliderF = [&](const char* id, double& val, float lo, float hi, const char* fmt) {
            float v = static_cast<float>(val);
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::SliderFloat(id, &v, lo, hi, fmt)) {
                val = v;
                changed = true;
            }
        };

        sliderPct("##WaccRf", cd.wacc_in.risk_free_rate, 0.5f, 9.0f, "Risk-Free Rate: %.2f%%");
        sliderF("##WaccBeta", cd.wacc_in.equity_beta, 0.3f, 2.5f, "Equity Beta: %.2f");
        sliderPct("##WaccErp", cd.wacc_in.equity_risk_premium, 2.0f, 10.0f, "Equity Risk Prem: %.2f%%");
        sliderPct("##WaccKd", cd.wacc_in.pre_tax_cost_of_debt, 1.0f, 12.0f, "Pre-Tax Debt Cost: %.2f%%");
        sliderPct("##WaccTax", cd.wacc_in.tax_rate, 0.0f, 40.0f, "Corp Tax Rate: %.1f%%");

        // 2. Multi-Stage DCF Assumptions
        ImGui::Spacing();
        drawSectionHeader("MULTI-STAGE DCF MODEL");
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderInt("##DcfYrs", &cd.dcf_in.projection_years, 5, 10, "Projection: %d yrs")) changed = true;
        sliderPct("##DcfG1", cd.dcf_in.stage1_growth, -5.0f, 35.0f, "Stage 1 Growth (Y1-3): %.1f%%");
        sliderPct("##DcfG2", cd.dcf_in.stage2_growth, 0.0f, 20.0f, "Stage 2 Growth (Fade): %.1f%%");
        sliderPct("##DcfMargin", cd.dcf_in.target_ebit_margin, 5.0f, 55.0f, "Target EBIT Margin: %.1f%%");
        sliderPct("##DcfTermG", cd.dcf_in.terminal_growth, 0.5f, 5.5f, "Perpetuity Growth g: %.2f%%");
        sliderF("##DcfMult", cd.dcf_in.exit_ebitda_multiple, 5.0f, 30.0f, "Exit EV/EBITDA: %.1fx");
        sliderPct("##DcfBlend", cd.dcf_in.terminal_weight_gordon, 0.0f, 100.0f, "Gordon Weight: %.0f%%");
        sliderF("##DcfMktPx", cd.dcf_in.current_share_price, 5.0f, 200.0f, "Market Price: $%.2f");

        if (ImGui::Button("Run 10k Monte Carlo DCF", ImVec2(-1.0f, dp(28.0f)))) {
            cd.active_subtab = 2;
            state.runMonteCarloDcfAsync();
        }

        // 3. FP&A Waterfall & SaaS Interactive Levers
        ImGui::Spacing();
        drawSectionHeader("FP&A WATERFALL & BREAK-EVEN");
        sliderF("##WfActRev", cd.waterfall_in.actual_revenue, 100.0f, 2000.0f, "Actual Rev ($M): %.0f");
        sliderF("##WfBudRev", cd.waterfall_in.budget_revenue, 100.0f, 2000.0f, "Budget Rev ($M): %.0f");
        sliderF("##WfActCogs", cd.waterfall_in.actual_cogs, 50.0f, 1000.0f, "Actual COGS ($M): %.0f");
        sliderF("##BePrice", cd.breakeven_in.unit_price, 20.0f, 400.0f, "Unit Price: $%.0f");
        sliderF("##BeVc", cd.breakeven_in.unit_variable_cost, 5.0f, 250.0f, "Unit Var Cost: $%.0f");

        ImGui::Spacing();
        drawSectionHeader("SAAS UNIT ECONOMICS");
        sliderF("##SaasMrr", cd.saas_in.current_mrr, 50000.0f, 3000000.0f, "MRR: $%.0f");
        sliderPct("##SaasChurn", cd.saas_in.monthly_churn_rate, 0.3f, 10.0f, "Monthly Churn: %.2f%%");
        sliderF("##SaasCac", cd.saas_in.cac, 500.0f, 30000.0f, "CAC: $%.0f");
        sliderF("##SaasBurn", cd.saas_in.monthly_net_burn, -300000.0f, 400000.0f, "Net Burn/mo: $%.0f");

        if (changed) {
            state.recomputeCorporateAndDcf();
        }
    }
    ImGui::End();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
}

} // namespace fiskal::ui
