#include "ui/DerivativesRatesWorkspace.h"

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

void drawOptionsGreeksTab(const AppState& state) {
    const auto& dr = state.derivatives;
    const auto& opt = dr.opt_in;
    const auto& bs = dr.bsm;
    const auto& bin = dr.binomial;
    if (!bs.ok) return;

    const float avail_w = ImGui::GetContentRegionAvail().x;
    const float avail_h = ImGui::GetContentRegionAvail().y;
    const float plot_h = std::max(dp(195.0f), avail_h * 0.56f);
    const float gap = dp(8.0f);
    const bool side_by_side = (avail_w >= dp(640.0f));
    const float left_w = side_by_side ? avail_w * 0.54f : avail_w;
    const float right_w = side_by_side ? (avail_w - left_w - gap) : avail_w;
    const float lw = std::max(1.5f, 1.9f * uiScale());

    // Build Spot Grid [0.65*K .. 1.35*K] for Payoff P&L, BSM Current P&L, Delta & Gamma
    constexpr int kPts = 81;
    const double s_lo = std::max(1.0, opt.strike * 0.65);
    const double s_hi = opt.strike * 1.35;
    std::vector<double> spots(kPts), exp_pnl(kPts), cur_pnl(kPts), deltas(kPts), gammas(kPts);
    for (int i = 0; i < kPts; ++i) {
        const double s = s_lo + (s_hi - s_lo) * static_cast<double>(i) / static_cast<double>(kPts - 1);
        spots[static_cast<size_t>(i)] = s;
        const double intr = (opt.type == quant::OptionType::Call) ? std::max(0.0, s - opt.strike) : std::max(0.0, opt.strike - s);
        exp_pnl[static_cast<size_t>(i)] = intr - bs.price;

        quant::OptionInputs si = opt;
        si.spot = s;
        const auto bsi = quant::priceBlackScholes(si);
        cur_pnl[static_cast<size_t>(i)] = bsi.price - bs.price;
        deltas[static_cast<size_t>(i)] = bsi.delta;
        gammas[static_cast<size_t>(i)] = bsi.gamma;
    }

    // Subplot 1: Option Payoff & Current Mark-to-Market P&L
    if (beginInteractivePlot("Long Option P&L Profile (Expiration vs Current BSM)", ImVec2(left_w, plot_h), ImPlotFlags_Crosshairs)) {
        ImPlot::SetupAxes("Underlying Spot Price ($)", "P&L ($ / Share)", ImPlotAxisFlags_None, ImPlotAxisFlags_None);
        ImPlot::PlotLine("Expiration Payoff P&L", spots.data(), exp_pnl.data(), kPts,
                         ImPlotSpec(ImPlotProp_LineColor, ThemePalette::Cobalt, ImPlotProp_LineWeight, lw));
        ImPlot::PlotLine("Current BSM P&L (T > 0)", spots.data(), cur_pnl.data(), kPts,
                         ImPlotSpec(ImPlotProp_LineColor, ThemePalette::Amber, ImPlotProp_LineWeight, lw * 1.1f));
        double cur_s = opt.spot;
        ImPlot::PlotInfLines("Current Spot", &cur_s, 1,
                             ImPlotSpec(ImPlotProp_LineColor, ThemePalette::MintTeal, ImPlotProp_LineWeight, 1.3f));
        drawPlotHoverDots(spots.data(), spots.size(), {
            {"Current BSM P&L", cur_pnl.data(), cur_pnl.size(), ThemePalette::Amber, "$", "", 3, nullptr},
            {"Expiration P&L", exp_pnl.data(), exp_pnl.size(), ThemePalette::Cobalt, "$", "", 3, nullptr}
        }, false, "Spot $", "", 2);
        ImPlot::EndPlot();
    }

    if (side_by_side) ImGui::SameLine(0.0f, gap);

    // Subplot 2: Delta & Gamma Profile across Spot
    if (beginInteractivePlot("Greeks Profile Across Spot (Delta & Gamma)", ImVec2(right_w, plot_h), ImPlotFlags_Crosshairs)) {
        ImPlot::SetupAxis(ImAxis_X1, "Underlying Spot ($)", ImPlotAxisFlags_None);
        ImPlot::SetupAxis(ImAxis_Y1, "Delta", ImPlotAxisFlags_None);
        ImPlot::SetupAxis(ImAxis_Y2, "Gamma", ImPlotAxisFlags_Opposite);

        ImPlot::SetAxes(ImAxis_X1, ImAxis_Y1);
        ImPlot::PlotLine("Delta", spots.data(), deltas.data(), kPts,
                         ImPlotSpec(ImPlotProp_LineColor, ThemePalette::MintTeal, ImPlotProp_LineWeight, lw));
        ImPlot::SetAxes(ImAxis_X1, ImAxis_Y2);
        ImPlot::PlotLine("Gamma", spots.data(), gammas.data(), kPts,
                         ImPlotSpec(ImPlotProp_LineColor, ThemePalette::Violet, ImPlotProp_LineWeight, lw));

        if (ImPlot::IsPlotHovered() && !spots.empty()) {
            const ImPlotPoint mp = ImPlot::GetPlotMousePos(ImAxis_X1, ImAxis_Y1);
            auto it = std::lower_bound(spots.begin(), spots.end(), mp.x);
            size_t idx = (it == spots.end()) ? (spots.size() - 1) : static_cast<size_t>(std::distance(spots.begin(), it));
            if (idx > 0 && std::abs(spots[idx - 1] - mp.x) < std::abs(spots[idx] - mp.x)) --idx;

            ImPlot::SetAxes(ImAxis_X1, ImAxis_Y1);
            drawPlotDotAt(spots[idx], deltas[idx], ThemePalette::MintTeal);
            ImPlot::SetAxes(ImAxis_X1, ImAxis_Y2);
            drawPlotDotAt(spots[idx], gammas[idx], ThemePalette::Violet);
            if (ImGui::BeginTooltip()) {
                if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
                ImGui::Text("Spot $%.2f", spots[idx]);
                ImGui::Separator();
                ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::MintTeal);
                ImGui::Text("Delta: %+.4f", deltas[idx]);
                ImGui::PopStyleColor();
                ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::Violet);
                ImGui::Text("Gamma: %.5f", gammas[idx]);
                ImGui::PopStyleColor();
                if (appFonts().mono_regular) ImGui::PopFont();
                ImGui::EndTooltip();
            }
        }
        ImPlot::EndPlot();
    }

    ImGui::Spacing();
    drawSectionHeader("BLACK-SCHOLES-MERTON GREEKS & CRR AMERICAN BINOMIAL TREE");
    if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
    if (ImGui::BeginTable("##GreeksTbl", 4,
                          ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuter | ImGuiTableFlags_BordersInnerH |
                              ImGuiTableFlags_SizingStretchSame,
                          ImVec2(0.0f, 0.0f))) {
        ImGui::TableSetupColumn("BSM Pricing & 1st-Order Greeks");
        ImGui::TableSetupColumn("Value");
        ImGui::TableSetupColumn("2nd-Order Greeks & Binomial Tree");
        ImGui::TableSetupColumn("Value");
        ImGui::TableHeadersRow();

        auto row4 = [](const char* k1, const char* fmt1, double v1, const ImVec4& c1,
                       const char* k2, const char* fmt2, double v2, const ImVec4& c2) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted(k1);
            ImGui::TableSetColumnIndex(1); ImGui::PushStyleColor(ImGuiCol_Text, c1); ImGui::Text(fmt1, v1); ImGui::PopStyleColor();
            ImGui::TableSetColumnIndex(2); ImGui::TextUnformatted(k2);
            ImGui::TableSetColumnIndex(3); ImGui::PushStyleColor(ImGuiCol_Text, c2); ImGui::Text(fmt2, v2); ImGui::PopStyleColor();
        };

        auto row4Str = [](const char* k1, const std::string& v1, const ImVec4& c1,
                          const char* k2, const std::string& v2, const ImVec4& c2) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted(k1);
            ImGui::TableSetColumnIndex(1); ImGui::PushStyleColor(ImGuiCol_Text, c1); ImGui::TextUnformatted(v1.c_str()); ImGui::PopStyleColor();
            ImGui::TableSetColumnIndex(2); ImGui::TextUnformatted(k2);
            ImGui::TableSetColumnIndex(3); ImGui::PushStyleColor(ImGuiCol_Text, c2); ImGui::TextUnformatted(v2.c_str()); ImGui::PopStyleColor();
        };
        auto fmtD = [](const char* fmt, double v) {
            char b[64];
            std::snprintf(b, sizeof(b), fmt, v);
            return std::string(b);
        };
        char iv_tv_buf[64];
        std::snprintf(iv_tv_buf, sizeof(iv_tv_buf), "$%.3f / $%.3f", bs.intrinsic, bs.time_value);

        row4Str("BSM Fair Price", fmtD("$%.4f", bs.price), ThemePalette::Cobalt,
                "CRR American Price", bin.ok ? fmtD("$%.4f", bin.american_price) : "N/A (increase steps)",
                bin.ok ? ThemePalette::Amber : ThemePalette::CoralRose);
        row4Str("Intrinsic / Time Value", iv_tv_buf, ThemePalette::TextPrimary,
                "Early Exercise Premium", bin.ok ? fmtD("$%.4f", bin.early_exercise_premium) : "N/A",
                bin.ok ? ThemePalette::MintTeal : ThemePalette::TextMuted);
        row4("Delta (dV/dS)", "%+.4f", bs.delta, ThemePalette::MintTeal,
             "Vanna (dDelta/dVol)", "%+.4f", bs.vanna, ThemePalette::Violet);
        row4("Gamma (d2V/dS2)", "%.5f", bs.gamma, ThemePalette::Violet,
             "Volga / Vomma (d2V/dVol2)", "%+.4f", bs.volga, ThemePalette::Violet);
        row4Str("Vega (per +1% vol)", fmtD("$%.4f", bs.vega * 0.01), ThemePalette::Amber,
                "CRR European Price", bin.ok ? fmtD("$%.4f", bin.european_price) : "N/A",
                ThemePalette::TextSecondary);
        row4("Theta (per calendar day)", "$%+.4f", bs.theta / 365.0, ThemePalette::CoralRose,
             "Rho (per +1% rate)", "$%+.4f", bs.rho * 0.01, ThemePalette::TextSecondary);
        ImGui::EndTable();
    }
    if (appFonts().mono_regular) ImGui::PopFont();
}

void drawIvSmileTab(const AppState& state) {
    const auto& dr = state.derivatives;
    const float lw = std::max(1.5f, 2.0f * uiScale());

    // IV Solver Banner
    if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ThemePalette::CanvasBg);
    if (ImGui::BeginChild("##IvBanner", ImVec2(-1.0f, dp(48.0f)), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar)) {
        if (dr.iv_solved.converged) {
            ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::MintTeal);
            ImGui::Text("Market Price $%.3f  ==>  Implied Volatility = %.3f%%  (%d iters, %s)",
                        dr.market_option_price, dr.iv_solved.implied_vol * 100.0, dr.iv_solved.iterations,
                        dr.iv_solved.used_brent_fallback ? "Brent Fallback" : "Newton-Raphson");
            ImGui::PopStyleColor();
        } else {
            ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::CoralRose);
            ImGui::Text("IV Solver: %s", dr.iv_solved.error.c_str());
            ImGui::PopStyleColor();
        }
        ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextMuted);
        ImGui::Text("Strike K = $%.2f  |  Spot S = $%.2f  |  T = %.2f yrs  |  Skew = %.2f  |  Convexity = %.2f",
                    dr.opt_in.strike, dr.opt_in.spot, dr.opt_in.time_years, dr.smile_skew, dr.smile_convexity);
        ImGui::PopStyleColor();
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
    if (appFonts().mono_regular) ImGui::PopFont();

    ImGui::Spacing();

    if (!dr.smile.empty() && beginInteractivePlot("Implied Volatility Smile / Skew (Inverted Across Strikes via IV Solver)",
                                               ImVec2(-1.0f, -1.0f), ImPlotFlags_Crosshairs)) {
        ImPlot::SetupAxes("Strike Price ($)", "Implied Volatility (%)", ImPlotAxisFlags_None, ImPlotAxisFlags_None);
        std::vector<double> ks(dr.smile.size()), ivs(dr.smile.size());
        for (size_t i = 0; i < dr.smile.size(); ++i) {
            ks[i] = dr.smile[i].strike;
            ivs[i] = dr.smile[i].implied_vol * 100.0;
        }
        ImPlot::PlotLine("Implied Vol Smile (%)", ks.data(), ivs.data(), static_cast<int>(ks.size()),
                         ImPlotSpec(ImPlotProp_LineColor, ThemePalette::Amber, ImPlotProp_LineWeight, lw,
                                    ImPlotProp_Marker, ImPlotMarker_Circle, ImPlotProp_MarkerSize, dp(4.0f)));
        double spot = dr.opt_in.spot;
        ImPlot::PlotInfLines("ATM Spot", &spot, 1,
                             ImPlotSpec(ImPlotProp_LineColor, ThemePalette::Cobalt, ImPlotProp_LineWeight, 1.3f));
        drawPlotHoverDots(ks.data(), ks.size(),
                          {{"Implied Vol", ivs.data(), ivs.size(), ThemePalette::Amber, "", "%", 2, nullptr}},
                          false, "Strike $", "", 2);
        ImPlot::EndPlot();
    }
}

void drawBondAnalyticsTab(const AppState& state) {
    const auto& dr = state.derivatives;
    const auto& b = dr.bond_res;
    if (!b.ok) return;

    const float avail_h = ImGui::GetContentRegionAvail().y;
    const float plot_h = std::max(dp(200.0f), avail_h * 0.56f);
    const float lw = std::max(1.5f, 2.0f * uiScale());

    if (beginInteractivePlot("Fixed-Rate Bond Price-Yield Convexity Curve", ImVec2(-1.0f, plot_h), ImPlotFlags_Crosshairs)) {
        ImPlot::SetupAxes("Yield to Maturity (%)", "Clean Bond Price ($)", ImPlotAxisFlags_None, ImPlotAxisFlags_None);
        ImPlot::PlotLine("Exact Bond Price", b.curve_yields.data(), b.curve_prices.data(),
                         static_cast<int>(b.curve_yields.size()),
                         ImPlotSpec(ImPlotProp_LineColor, ThemePalette::Cobalt, ImPlotProp_LineWeight, lw));

        // Duration linear tangent line around current YTM to visually illustrate positive convexity!
        std::vector<double> tang(b.curve_yields.size());
        for (size_t i = 0; i < tang.size(); ++i) {
            const double dy = (b.curve_yields[i] * 0.01) - dr.bond_in.ytm;
            tang[i] = b.price * (1.0 - b.modified_duration * dy);
        }
        ImPlot::PlotLine("Duration Linear Tangent", b.curve_yields.data(), tang.data(), static_cast<int>(tang.size()),
                         ImPlotSpec(ImPlotProp_LineColor, ThemePalette::TextMuted, ImPlotProp_LineWeight, lw * 0.75f));

        double cy = dr.bond_in.ytm * 100.0, cp = b.price;
        ImPlot::PlotScatter("Current Bond", &cy, &cp, 1,
                            ImPlotSpec(ImPlotProp_Marker, ImPlotMarker_Diamond, ImPlotProp_MarkerSize, dp(6.0f),
                                       ImPlotProp_MarkerFillColor, ThemePalette::Amber, ImPlotProp_LineColor, ThemePalette::Amber));
        drawPlotHoverDots(b.curve_yields.data(), b.curve_yields.size(), {
            {"Exact Bond Price", b.curve_prices.data(), b.curve_prices.size(), ThemePalette::Cobalt, "$", "", 2, nullptr},
            {"Duration Tangent", tang.data(), tang.size(), ThemePalette::TextSecondary, "$", "", 2, nullptr}
        }, false, "YTM", "%", 2);
        ImPlot::EndPlot();
    }

    ImGui::Spacing();
    drawSectionHeader("FIXED INCOME RISK METRICS & YTM SOLVER");
    if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
    if (ImGui::BeginTable("##BondTbl", 4,
                          ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuter | ImGuiTableFlags_BordersInnerH |
                              ImGuiTableFlags_SizingStretchSame,
                          ImVec2(0.0f, 0.0f))) {
        ImGui::TableSetupColumn("Bond Metric");
        ImGui::TableSetupColumn("Value");
        ImGui::TableSetupColumn("Sensitivity / YTM");
        ImGui::TableSetupColumn("Value");
        ImGui::TableHeadersRow();

        auto row4 = [](const char* k1, const char* fmt1, double v1, const ImVec4& c1,
                       const char* k2, const char* fmt2, double v2, const ImVec4& c2) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted(k1);
            ImGui::TableSetColumnIndex(1); ImGui::PushStyleColor(ImGuiCol_Text, c1); ImGui::Text(fmt1, v1); ImGui::PopStyleColor();
            ImGui::TableSetColumnIndex(2); ImGui::TextUnformatted(k2);
            ImGui::TableSetColumnIndex(3); ImGui::PushStyleColor(ImGuiCol_Text, c2); ImGui::Text(fmt2, v2); ImGui::PopStyleColor();
        };

        row4("Present Value (Price)", "$%.2f", b.price, ThemePalette::Cobalt,
             "Macaulay Duration", "%.3f yrs", b.macaulay_duration, ThemePalette::MintTeal);
        row4("Current Yield", "%.3f%%", b.current_yield * 100.0, ThemePalette::TextPrimary,
             "Modified Duration", "%.3f yrs", b.modified_duration, ThemePalette::Amber);
        row4("DV01 (per 1bp shock)", "$%.4f", b.dv01, ThemePalette::CoralRose,
             "Convexity", "%.2f", b.convexity, ThemePalette::Violet);
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted("Market Price Input");
        ImGui::TableSetColumnIndex(1); ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextSecondary); ImGui::Text("$%.2f", dr.bond_market_price); ImGui::PopStyleColor();
        ImGui::TableSetColumnIndex(2); ImGui::TextUnformatted("Solved Implied YTM");
        ImGui::TableSetColumnIndex(3);
        if (dr.solved_bond_ytm_ok) {
            ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::MintTeal);
            ImGui::Text("%.3f%%", dr.solved_bond_ytm * 100.0);
            ImGui::PopStyleColor();
        } else {
            ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::CoralRose);
            ImGui::TextUnformatted("Out of range");
            ImGui::PopStyleColor();
        }
        ImGui::EndTable();
    }
    if (appFonts().mono_regular) ImGui::PopFont();
}

void drawExoticsAndStochVolTab(const AppState& state) {
    const auto& dr = state.derivatives;
    const float avail_h = ImGui::GetContentRegionAvail().y;
    const float plot_h = std::max(dp(210.0f), avail_h * 0.56f);
    const float lw = std::max(1.5f, 2.0f * uiScale());

    // Build Heston & SABR implied volatility skew curves across strikes
    std::vector<double> ks, mkt_iv, sabr_iv, heston_iv;
    const double fwd = dr.opt_in.spot *
                       std::exp((dr.opt_in.risk_free - dr.opt_in.div_yield) * dr.opt_in.time_years);
    for (const auto& pt : dr.smile) {
        ks.push_back(pt.strike);
        mkt_iv.push_back(pt.implied_vol * 100.0);
        if (dr.sabr_res.converged) {
            const double sv = quant::evalSabrImpliedVol(fwd, pt.strike, dr.opt_in.time_years, dr.sabr_res.params);
            sabr_iv.push_back(std::isfinite(sv) ? sv * 100.0 : pt.implied_vol * 100.0);
        }
        quant::HestonInputs hi = dr.heston_in;
        hi.strike = pt.strike;
        const auto hr = quant::priceHestonOption(hi);
        heston_iv.push_back(hr.ok ? hr.implied_bsm_vol * 100.0 : dr.opt_in.volatility * 100.0);
    }

    if (beginInteractivePlot("Stochastic Volatility Skew: Heston (Albrecher Trap-Free) & SABR (L-BFGS-B Fit)",
                             ImVec2(-1.0f, plot_h), ImPlotFlags_Crosshairs)) {
        ImPlot::SetupAxes("Strike Price ($)", "Implied Volatility (%)", ImPlotAxisFlags_None, ImPlotAxisFlags_None);
        if (!ks.empty()) {
            ImPlot::PlotScatter("Market Smile", ks.data(), mkt_iv.data(), static_cast<int>(ks.size()),
                                ImPlotSpec(ImPlotProp_Marker, ImPlotMarker_Circle, ImPlotProp_MarkerSize, dp(5.0f),
                                           ImPlotProp_MarkerFillColor, ThemePalette::Cobalt,
                                           ImPlotProp_LineColor, ThemePalette::Cobalt));
            if (sabr_iv.size() == ks.size()) {
                ImPlot::PlotLine("SABR (L-BFGS-B Fit)", ks.data(), sabr_iv.data(), static_cast<int>(ks.size()),
                                 ImPlotSpec(ImPlotProp_LineColor, ThemePalette::MintTeal, ImPlotProp_LineWeight, lw * 1.15f));
            }
            if (heston_iv.size() == ks.size()) {
                ImPlot::PlotLine("Heston Stoch-Vol Skew", ks.data(), heston_iv.data(), static_cast<int>(ks.size()),
                                 ImPlotSpec(ImPlotProp_LineColor, ThemePalette::Amber, ImPlotProp_LineWeight, lw * 1.1f));
            }
            std::vector<HoverSeries> svhs;
            svhs.push_back({"Market Smile", mkt_iv.data(), mkt_iv.size(), ThemePalette::Cobalt, "", "%", 2, nullptr});
            if (sabr_iv.size() == ks.size()) svhs.push_back({"SABR Fit", sabr_iv.data(), sabr_iv.size(), ThemePalette::MintTeal, "", "%", 2, nullptr});
            if (heston_iv.size() == ks.size()) svhs.push_back({"Heston Skew", heston_iv.data(), heston_iv.size(), ThemePalette::Amber, "", "%", 2, nullptr});
            drawPlotHoverDots(ks.data(), ks.size(), svhs, false, "Strike $", "", 2);
        }
        ImPlot::EndPlot();
    }

    ImGui::Spacing();
    char hint[192];
    std::snprintf(hint, sizeof(hint),
                  "SABR (L-BFGS-B): a=%.3f, b=%.2f, rho=%+.2f, nu=%.2f (RMSE %.1f bps) | Heston Feller=%.2f (%s)",
                  dr.sabr_res.params.alpha, dr.sabr_res.params.beta, dr.sabr_res.params.rho, dr.sabr_res.params.nu,
                  dr.sabr_res.rmse_vol_bps, dr.heston_res.feller_ratio,
                  dr.heston_res.feller_satisfied ? "OK" : "Violated");
    drawSectionHeader("EXOTIC & STOCHASTIC-VOLATILITY PRICING BENCHMARK", hint);

    if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
    if (ImGui::BeginTable("##ExoticCompareTbl", 4,
                          ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuter |
                              ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchSame,
                          ImVec2(0.0f, 0.0f))) {
        ImGui::TableSetupColumn("Model / Instrument");
        ImGui::TableSetupColumn("Fair Value ($)");
        ImGui::TableSetupColumn("vs Vanilla BSM");
        ImGui::TableSetupColumn("Diagnostic / Spec");
        ImGui::TableHeadersRow();

        auto addRow = [&](const char* name, double px, double van, const std::string& diag, const ImVec4& col) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted(name);
            ImGui::TableSetColumnIndex(1);
            ImGui::PushStyleColor(ImGuiCol_Text, col);
            ImGui::Text("$%.4f", px);
            ImGui::PopStyleColor();
            ImGui::TableSetColumnIndex(2); ImGui::Text("%+.4f", px - van);
            ImGui::TableSetColumnIndex(3); ImGui::TextUnformatted(diag.c_str());
        };

        const double van = dr.bsm.price;
        addRow("Vanilla Black-Scholes", van, van, "Closed-Form Benchmark", ThemePalette::Cobalt);
        if (dr.heston_res.ok) {
            char buf[96];
            std::snprintf(buf, sizeof(buf), "Implied BSM Vol: %.2f%% | kappa=%.2f, xi=%.2f, rho=%+.2f",
                          dr.heston_res.implied_bsm_vol * 100.0, dr.heston_in.kappa, dr.heston_in.xi, dr.heston_in.rho);
            addRow("Heston Stochastic Volatility", dr.heston_res.price, van, buf, ThemePalette::Amber);
        }
        if (dr.barrier_res.ok) {
            static const char* kBarNames[] = {"Down-and-Out", "Down-and-In", "Up-and-Out", "Up-and-In"};
            char buf[96];
            std::snprintf(buf, sizeof(buf), "%s @ H=$%.2f (Rebate $%.2f)",
                          kBarNames[static_cast<int>(dr.barrier_in.barrier_type)],
                          dr.barrier_in.barrier, dr.barrier_in.rebate);
            addRow("Barrier (Reiner-Rubinstein)", dr.barrier_res.price, van, buf, ThemePalette::CoralRose);
        }
        if (dr.asian_res.ok) {
            char gbuf[96], abuf[96];
            std::snprintf(gbuf, sizeof(gbuf), "Kemna-Vorst Exact (%d fixings)", dr.asian_in.fixings);
            std::snprintf(abuf, sizeof(abuf), "Multi-Core Control-Variate MC (SE = $%.5f)", dr.asian_res.arithmetic_std_error);
            addRow("Geometric Asian (Exact)", dr.asian_res.geometric_exact_price, van, gbuf, ThemePalette::MintTeal);
            addRow("Arithmetic Asian (CV MC)", dr.asian_res.arithmetic_cv_price, van, abuf, ThemePalette::Violet);
        }
        ImGui::EndTable();
    }
    if (appFonts().mono_regular) ImGui::PopFont();
}

void drawNelsonSiegelTab(const AppState& state) {
    const auto& ns = state.derivatives.ns_res;
    const auto& nss = state.derivatives.svensson_res;
    if (!ns.ok) return;

    const float avail_h = ImGui::GetContentRegionAvail().y;
    const float plot_h = std::max(dp(220.0f), avail_h * 0.65f);
    const float lw = std::max(1.5f, 2.0f * uiScale());

    std::vector<double> obs_pct(ns.obs_yields.size()), spot_pct(ns.fitted_spot_curve.size()), fwd_pct(ns.implied_forward_curve.size());
    std::vector<double> nss_spot_pct(nss.fitted_spot_curve.size());
    for (size_t i = 0; i < obs_pct.size(); ++i) obs_pct[i] = ns.obs_yields[i] * 100.0;
    for (size_t i = 0; i < spot_pct.size(); ++i) {
        spot_pct[i] = ns.fitted_spot_curve[i] * 100.0;
        fwd_pct[i] = ns.implied_forward_curve[i] * 100.0;
    }
    for (size_t i = 0; i < nss_spot_pct.size(); ++i) {
        nss_spot_pct[i] = nss.fitted_spot_curve[i] * 100.0;
    }

    if (beginInteractivePlot("Sovereign Yield Curve: Nelson-Siegel (4-Factor) vs Svensson (6-Factor L-BFGS-B) (%)",
                          ImVec2(-1.0f, plot_h), ImPlotFlags_Crosshairs)) {
        ImPlot::SetupAxes("Maturity Tenor (Years)", "Annualized Yield (%)", ImPlotAxisFlags_None, ImPlotAxisFlags_None);

        ImPlot::PlotLine("Nelson-Siegel Spot", ns.grid_tenors.data(), spot_pct.data(),
                         static_cast<int>(ns.grid_tenors.size()),
                         ImPlotSpec(ImPlotProp_LineColor, ThemePalette::Cobalt, ImPlotProp_LineWeight, lw * 1.1f));
        if (nss.ok && !nss.grid_tenors.empty()) {
            ImPlot::PlotLine("Svensson (6-Factor L-BFGS-B)", nss.grid_tenors.data(), nss_spot_pct.data(),
                             static_cast<int>(nss.grid_tenors.size()),
                             ImPlotSpec(ImPlotProp_LineColor, ThemePalette::Violet, ImPlotProp_LineWeight, lw * 1.15f));
        }
        ImPlot::PlotLine("Implied Instantaneous Forward", ns.grid_tenors.data(), fwd_pct.data(),
                         static_cast<int>(ns.grid_tenors.size()),
                         ImPlotSpec(ImPlotProp_LineColor, ThemePalette::Amber, ImPlotProp_LineWeight, lw));
        ImPlot::PlotScatter("Observed Sovereign Tenors", ns.obs_tenors.data(), obs_pct.data(),
                            static_cast<int>(ns.obs_tenors.size()),
                            ImPlotSpec(ImPlotProp_Marker, ImPlotMarker_Circle, ImPlotProp_MarkerSize, dp(5.5f),
                                       ImPlotProp_MarkerFillColor, ThemePalette::MintTeal, ImPlotProp_LineColor, ThemePalette::MintTeal));
        std::vector<HoverSeries> ychs;
        ychs.push_back({"Nelson-Siegel Spot", spot_pct.data(), spot_pct.size(), ThemePalette::Cobalt, "", "%", 3, ns.grid_tenors.data()});
        if (nss.ok && nss_spot_pct.size() == nss.grid_tenors.size()) {
            ychs.push_back({"Svensson (6F) Spot", nss_spot_pct.data(), nss_spot_pct.size(), ThemePalette::Violet, "", "%", 3, nss.grid_tenors.data()});
        }
        ychs.push_back({"Implied Forward", fwd_pct.data(), fwd_pct.size(), ThemePalette::Amber, "", "%", 3, ns.grid_tenors.data()});
        drawPlotHoverDots(nullptr, 0, ychs, false, "Tenor", "Y", 2);
        ImPlot::EndPlot();
    }

    ImGui::Spacing();
    char ns_hint[192];
    if (nss.ok) {
        std::snprintf(ns_hint, sizeof(ns_hint), "NS RMSE=%.2f bps | Svensson (6F) RMSE=%.2f bps | lam1=%.2f, lam2=%.2f",
                      ns.rmse_bps, nss.rmse_bps, nss.lambda1, nss.lambda2);
    } else {
        std::snprintf(ns_hint, sizeof(ns_hint), "b0=%.2f%% | b1=%+.2f%% | b2=%+.2f%% | lam=%.3f | RMSE=%.2f bps",
                      ns.beta0 * 100.0, ns.beta1 * 100.0, ns.beta2 * 100.0, ns.lambda, ns.rmse_bps);
    }
    drawSectionHeader("NELSON-SIEGEL & SVENSSON CURVE FIT RESIDUALS", ns_hint);

    if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
    if (ImGui::BeginTable("##NsTenorTbl", 5,
                          ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuter |
                              ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchSame,
                          ImVec2(0.0f, 0.0f))) {
        ImGui::TableSetupColumn("Tenor (Yrs)");
        ImGui::TableSetupColumn("Observed Yield");
        ImGui::TableSetupColumn("Fitted Spot");
        ImGui::TableSetupColumn("Implied Forward");
        ImGui::TableSetupColumn("Residual (bps)");
        ImGui::TableHeadersRow();

        for (size_t i = 0; i < ns.obs_tenors.size(); ++i) {
            const double tau = ns.obs_tenors[i];
            const double fit_s = quant::evalNelsonSiegelSpot(tau, ns.beta0, ns.beta1, ns.beta2, ns.lambda);
            const double fit_f = quant::evalNelsonSiegelForward(tau, ns.beta0, ns.beta1, ns.beta2, ns.lambda);
            const double resid_bps = (ns.obs_yields[i] - fit_s) * 10000.0;
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0); ImGui::Text("%.2fY", tau);
            ImGui::TableSetColumnIndex(1); ImGui::Text("%.3f%%", ns.obs_yields[i] * 100.0);
            ImGui::TableSetColumnIndex(2); ImGui::Text("%.3f%%", fit_s * 100.0);
            ImGui::TableSetColumnIndex(3);
            ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::Amber);
            ImGui::Text("%.3f%%", fit_f * 100.0);
            ImGui::PopStyleColor();
            ImGui::TableSetColumnIndex(4); ImGui::Text("%+.2f", resid_bps);
        }
        ImGui::EndTable();
    }
    if (appFonts().mono_regular) ImGui::PopFont();
}

} // namespace

void drawDerivativesRatesCenterWorkspace(AppState& state, float x, float y, float width, float height) {
    if (state.derivatives.synced_pipeline_gen != state.pipeline_generation || !state.derivatives.bsm.ok) {
        state.syncDerivativesFromWorkbook();
    }

    ImGui::SetNextWindowPos(ImVec2(x, y));
    ImGui::SetNextWindowSize(ImVec2(width, height));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ThemePalette::CanvasBg);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(10.0f), dp(8.0f)));

    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                                   ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                                   ImGuiWindowFlags_NoSavedSettings;

    if (ImGui::Begin("##CenterDerivativesRates", nullptr, flags)) {
        const auto& dr = state.derivatives;
        const float kKpiH = dp(72.0f);
        const float gap = dp(8.0f);
        const float avail_w = ImGui::GetContentRegionAvail().x;
        const float card_w = std::max(dp(90.0f), (avail_w - 4.0f * gap) / 5.0f);

        char b1[64], s1[64], b2[64], s2[64], b3[64], s3[64], b4[64], s4[64], b5[64], s5[64];
        std::snprintf(b1, sizeof(b1), "$%.3f", dr.bsm.price);
        std::snprintf(s1, sizeof(s1), "%s | IV: %.1f%%", dr.opt_in.type == quant::OptionType::Call ? "CALL" : "PUT", dr.opt_in.volatility * 100.0);
        std::snprintf(b2, sizeof(b2), "%+.3f / %.4f", dr.bsm.delta, dr.bsm.gamma);
        std::snprintf(s2, sizeof(s2), "Vanna %+.3f", dr.bsm.vanna);
        std::snprintf(b3, sizeof(b3), "$%.3f / %+.3f", dr.bsm.vega * 0.01, dr.bsm.theta / 365.0);
        std::snprintf(s3, sizeof(s3), "Vega(1%%) / Daily Theta");
        if (dr.binomial.ok) {
            std::snprintf(b4, sizeof(b4), "$%.3f", dr.binomial.american_price);
            std::snprintf(s4, sizeof(s4), "Early Ex: +$%.3f", dr.binomial.early_exercise_premium);
        } else {
            std::snprintf(b4, sizeof(b4), "N/A");
            std::snprintf(s4, sizeof(s4), "Increase tree steps");
        }
        std::snprintf(b5, sizeof(b5), "$%.1f | %.2fy", dr.bond_res.price, dr.bond_res.modified_duration);
        std::snprintf(s5, sizeof(s5), "NS Fit: %.1f bps", dr.ns_res.rmse_bps);

        drawKpiCard("##dr_kpi1", "BSM OPTION PRICE", b1, s1, ThemePalette::Cobalt, card_w, kKpiH);
        ImGui::SameLine(0.0f, gap);
        drawKpiCard("##dr_kpi2", "DELTA / GAMMA", b2, s2, ThemePalette::MintTeal, card_w, kKpiH);
        ImGui::SameLine(0.0f, gap);
        drawKpiCard("##dr_kpi3", "VEGA / THETA", b3, s3, ThemePalette::Amber, card_w, kKpiH);
        ImGui::SameLine(0.0f, gap);
        drawKpiCard("##dr_kpi4", "AMERICAN BINOMIAL", b4, s4, ThemePalette::Violet, card_w, kKpiH);
        ImGui::SameLine(0.0f, gap);
        drawKpiCard("##dr_kpi5", "BOND / MOD. DUR.", b5, s5, ThemePalette::CoralRose, card_w, kKpiH);

        ImGui::Spacing();

        static constexpr std::array<const char*, 5> kSubTabs = {
            "Options & Greeks",
            "IV Solver & Smile",
            "Exotics & Stoch-Vol",
            "Bond Analytics",
            "Yield Curve (NS/NSS)"
        };
        for (int i = 0; i < 5; ++i) {
            if (i > 0) ImGui::SameLine(0.0f, dp(6.0f));
            const bool act = (state.derivatives.active_subtab == i);
            ImGui::PushStyleColor(ImGuiCol_Button, act ? ImVec4(0.157f, 0.255f, 0.431f, 1.0f) : ThemePalette::CardBg);
            ImGui::PushStyleColor(ImGuiCol_Border, act ? ThemePalette::Cobalt : ThemePalette::Hairline);
            ImGui::PushStyleColor(ImGuiCol_Text, act ? ThemePalette::TextPrimary : ThemePalette::TextSecondary);
            if (ImGui::Button(kSubTabs[static_cast<size_t>(i)])) state.derivatives.active_subtab = i;
            ImGui::PopStyleColor(3);
        }

        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ThemePalette::CardBg);
        ImGui::PushStyleColor(ImGuiCol_Border, ThemePalette::Hairline);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(10.0f), dp(8.0f)));
        if (ImGui::BeginChild("##DerivMainCard", ImVec2(-1.0f, -1.0f), ImGuiChildFlags_Borders)) {
            switch (state.derivatives.active_subtab) {
                case 0: drawOptionsGreeksTab(state); break;
                case 1: drawIvSmileTab(state); break;
                case 2: drawExoticsAndStochVolTab(state); break;
                case 3: drawBondAnalyticsTab(state); break;
                case 4: drawNelsonSiegelTab(state); break;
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

void drawDerivativesRatesRightPanel(AppState& state, float x, float y, float width, float height) {
    ImGui::SetNextWindowPos(ImVec2(x, y));
    ImGui::SetNextWindowSize(ImVec2(width, height));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ThemePalette::CardBg);
    ImGui::PushStyleColor(ImGuiCol_Border, ThemePalette::Hairline);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(10.0f), dp(8.0f)));

    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                                   ImGuiWindowFlags_NoSavedSettings;

    if (ImGui::Begin("##RightDerivPanel", nullptr, flags)) {
        auto& dr = state.derivatives;
        bool changed = false;

        auto sliderF = [&](const char* id, double& val, float lo, float hi, const char* fmt) {
            float v = static_cast<float>(val);
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::SliderFloat(id, &v, lo, hi, fmt)) { val = v; changed = true; }
        };
        auto sliderPct = [&](const char* id, double& val, float lo, float hi, const char* fmt) {
            float v = static_cast<float>(val * 100.0);
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::SliderFloat(id, &v, lo, hi, fmt)) { val = v * 0.01; changed = true; }
        };

        drawSectionHeader("BLACK-SCHOLES & BINOMIAL");
        int otype = (dr.opt_in.type == quant::OptionType::Call) ? 0 : 1;
        static const char* kOptTypes[] = {"Call Option", "Put Option"};
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::Combo("##OptType", &otype, kOptTypes, 2)) {
            dr.opt_in.type = (otype == 0) ? quant::OptionType::Call : quant::OptionType::Put;
            changed = true;
        }
        const float spot_max = std::max(500.0f, static_cast<float>(dr.spot_slider_anchor * 2.5));
        sliderF("##OptSpot", dr.opt_in.spot, 1.0f, spot_max, "Spot S: $%.2f");
        sliderF("##OptStrike", dr.opt_in.strike, 1.0f, spot_max, "Strike K: $%.2f");
        sliderF("##OptT", dr.opt_in.time_years, 0.02f, 5.0f, "Expiry T: %.2f yrs");
        sliderPct("##OptVol", dr.opt_in.volatility, 2.0f, 120.0f, "Volatility: %.1f%%");
        sliderPct("##OptRf", dr.opt_in.risk_free, 0.0f, 12.0f, "Risk-Free r: %.2f%%");
        sliderPct("##OptDiv", dr.opt_in.div_yield, 0.0f, 10.0f, "Div Yield q: %.2f%%");
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderInt("##BinSteps", &dr.binomial_steps, 25, 300, "Tree Steps: %d")) changed = true;

        ImGui::Spacing();
        drawSectionHeader("IV SOLVER & SMILE");
        sliderF("##MktOptPx", dr.market_option_price, 0.05f, std::max(100.0f, static_cast<float>(dr.spot_slider_anchor * 0.8)), "Mkt Opt Price: $%.2f");
        sliderF("##SmileSkew", dr.smile_skew, -0.50f, 0.30f, "Smile Skew: %+.2f");
        sliderF("##SmileConv", dr.smile_convexity, 0.0f, 1.00f, "Smile Curv: %.2f");

        ImGui::Spacing();
        if (ImGui::CollapsingHeader("Exotics & Stoch-Vol (Heston / SABR / Barrier / Asian)")) {
            sliderF("##HestKappa", dr.heston_in.kappa, 0.2f, 8.0f, "Heston kappa: %.2f");
            sliderPct("##HestTheta", dr.heston_in.theta, 0.5f, 40.0f, "Long-Run Var theta: %.1f%%");
            sliderF("##HestXi", dr.heston_in.xi, 0.05f, 1.50f, "Vol-of-Vol xi: %.2f");
            sliderF("##HestRho", dr.heston_in.rho, -0.95f, 0.95f, "Spot-Vol rho: %+.2f");
            sliderF("##SabrBeta", dr.sabr_beta, 0.0f, 1.0f, "SABR CEV beta: %.2f");

            int btype = static_cast<int>(dr.barrier_in.barrier_type);
            static const char* kBarTypes[] = {"Down-and-Out", "Down-and-In", "Up-and-Out", "Up-and-In"};
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::Combo("##BarType", &btype, kBarTypes, 4)) {
                dr.barrier_in.barrier_type = static_cast<quant::BarrierType>(btype);
                changed = true;
            }
            sliderF("##BarLevel", dr.barrier_in.barrier, 1.0f, spot_max, "Barrier H: $%.2f");
            sliderF("##BarRebate", dr.barrier_in.rebate, 0.0f, 25.0f, "Rebate: $%.2f");
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::SliderInt("##AsianFix", &dr.asian_in.fixings, 2, 252, "Asian Fixings: %d")) changed = true;
        }

        ImGui::Spacing();
        drawSectionHeader("FIXED INCOME BOND PRICER");
        const double prev_face = dr.bond_in.face_value;
        sliderF("##BondFace", dr.bond_in.face_value, 100.0f, 10000.0f, "Face Value: $%.0f");
        if (prev_face > 1e-6 && std::abs(dr.bond_in.face_value - prev_face) > 1e-6) {
            dr.bond_market_price *= (dr.bond_in.face_value / prev_face);
        }
        sliderPct("##BondCpn", dr.bond_in.coupon_rate, 0.0f, 14.0f, "Coupon Rate: %.2f%%");
        sliderF("##BondMat", dr.bond_in.maturity_years, 1.0f, 30.0f, "Maturity: %.1f yrs");
        sliderPct("##BondYtm", dr.bond_in.ytm, 0.25f, 14.0f, "Market YTM: %.2f%%");
        const float px_lo = static_cast<float>(dr.bond_in.face_value * 0.40);
        const float px_hi = static_cast<float>(dr.bond_in.face_value * 1.60);
        dr.bond_market_price = std::clamp(dr.bond_market_price, static_cast<double>(px_lo), static_cast<double>(px_hi));
        sliderF("##BondMktPx", dr.bond_market_price, px_lo, px_hi, "Solve YTM @ Px: $%.1f");

        ImGui::Spacing();
        drawSectionHeader("YIELD CURVE SOURCE");
        if (!dr.curve_from_workbook) {
            if (ImGui::Button("Load Sovereign Yield Curve Sample", ImVec2(-1.0f, dp(26.0f)))) {
                state.loadSample(data::SampleDatasetId::SovereignYieldMacro);
            }
        } else {
            drawPillBadge("LIVE FROM WORKBOOK", ThemePalette::MintTeal);
        }

        if (changed) {
            state.recomputeDerivativesAndRates();
        }
    }
    ImGui::End();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
}

} // namespace fiskal::ui
