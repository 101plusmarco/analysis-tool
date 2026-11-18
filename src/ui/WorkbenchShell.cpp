#include "ui/WorkbenchShell.h"

#include "ui/DataEtlWorkspace.h"
#include "ui/DataInspector.h"
#include "ui/Theme.h"
#include "ui/TopCommandBar.h"

#include <imgui.h>

#include <algorithm>

namespace fiskal::ui {

namespace {

void drawPhaseRoadmapTab(const AppState& state, float x, float y, float w, float h) {
    ImGui::SetNextWindowPos(ImVec2(x, y));
    ImGui::SetNextWindowSize(ImVec2(w, h));

    ImGui::PushStyleColor(ImGuiCol_WindowBg, ThemePalette::CanvasBg);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(24.0f, 20.0f));
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                                   ImGuiWindowFlags_NoSavedSettings;

    if (ImGui::Begin("##PhaseRoadmapView", nullptr, flags)) {
        const char* phase_tag = "PHASE 2";
        const char* title = workspaceTabLabel(state.active_tab);
        const char* desc = "";

        switch (state.active_tab) {
            case WorkspaceTab::ForecastLab:
                phase_tag = "PHASE 2";
                desc = "ADF & KPSS stationarity tests, ACF/PACF, Ljung-Box, ARCH-LM, SARIMA/SARIMAX, Auto-ETS, "
                       "Theta, Prophet-Style Additive, Kalman Filter & RTS Smoother, EWMA/GARCH/GJR-GARCH, "
                       "Native C++ Ridge/Lasso/ElasticNet & GBDT, Walk-Forward Leaderboard, and 10,000-path Monte Carlo Stress Simulator.";
                break;
            case WorkspaceTab::RiskFactors:
                phase_tag = "PHASE 3";
                desc = "Institutional Performance & Tail Risk Tearsheet (Sharpe, Sortino, Calmar, Omega, Ulcer, Kelly), "
                       "Underwater Drawdowns, Historical/Parametric/Cornish-Fisher/MC/EVT-POT VaR & CVaR, "
                       "Historical Crisis Stress Replay (2008 GFC, 2020 COVID, 2022 Rates), OLS, CAPM & Multi-Factor Attribution.";
                break;
            case WorkspaceTab::PortfolioStatArb:
                phase_tag = "PHASE 3";
                desc = "Sample / Ledoit-Wolf / EWMA / RMT Marchenko-Pastur Denoised Covariance, Markowitz Efficient Frontier, "
                       "Black-Litterman, Risk Parity (ERC), Hierarchical Risk Parity (HRP), Min-CVaR, PCA & Clustering, "
                       "Granger Causality, Engle-Granger Cointegration, and Automated Pairs Scanner with OU Half-Life.";
                break;
            case WorkspaceTab::CorporateDcf:
                phase_tag = "PHASE 4";
                desc = "Financial Statement Ratio Engine, DuPont Decomposition, Altman Z-Score, Piotroski F-Score, "
                       "Beneish M-Score, Interactive WACC & Multi-Stage DCF Workbench, 2D Sensitivity Heatmap, "
                       "Monte Carlo DCF, Budget vs Actuals Waterfall, Break-Even, and SaaS Unit Economics.";
                break;
            case WorkspaceTab::DerivativesRates:
                phase_tag = "PHASE 5";
                desc = "Black-Scholes-Merton Pricer & Full Greeks (Delta, Gamma, Vega, Theta, Rho, Vanna, Volga), "
                       "Implied Volatility Solver (Newton-Raphson + Brent), American Binomial Tree, Volatility Smile, "
                       "Bond Pricer, YTM, Duration, Convexity, and Nelson-Siegel Yield Curve & Forward Curve Fitter.";
                break;
            case WorkspaceTab::SignalsBacktest:
                phase_tag = "PHASE 5";
                desc = "STL / Hodrick-Prescott Decomposition, FFT Spectral Periodogram, Hidden Markov Model (Baum-Welch + Viterbi), "
                       "PELT / Binary Segmentation Change-Points, MAD Z-Score & CUSUM Anomalies, Technical Indicators "
                       "(EMA, MACD, RSI, Bollinger, ATR), and Rule-Based Strategy Backtester with Commissions & Slippage.";
                break;
            default:
                break;
        }

        ImGui::PushStyleColor(ImGuiCol_ChildBg, ThemePalette::CardBg);
        ImGui::PushStyleColor(ImGuiCol_Border, ThemePalette::HairlineBright);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(24.0f, 20.0f));
        if (ImGui::BeginChild("##RoadmapCard", ImVec2(std::min(760.0f, w - 48.0f), 250.0f), ImGuiChildFlags_Borders)) {
            drawPillBadge(phase_tag, ThemePalette::Amber);
            ImGui::SameLine(0.0f, 10.0f);
            drawPillBadge("DATA PIPELINE CONNECTED", ThemePalette::MintTeal);
            ImGui::Spacing();

            if (appFonts().ui_heading) ImGui::PushFont(appFonts().ui_heading);
            ImGui::Text("%s Workspace", title);
            if (appFonts().ui_heading) ImGui::PopFont();

            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextSecondary);
            ImGui::TextWrapped("%s", desc);
            ImGui::PopStyleColor();

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
            ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::Cobalt);
            ImGui::Text("Active Dataset Ready: %s  |  Sheet: %s  |  %zu rows x %zu cols",
                        state.workbook.source_name.c_str(),
                        state.working_table.name.c_str(),
                        state.working_table.rowCount(),
                        state.working_table.colCount());
            ImGui::PopStyleColor();
            if (appFonts().mono_regular) ImGui::PopFont();

            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextMuted);
            ImGui::TextUnformatted("Phase 1 (Core Workbench, Data ETL & Descriptive Analytics) is active in the Data & ETL tab.");
            ImGui::PopStyleColor();
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(2);
    }
    ImGui::End();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
}

void drawToastOverlay(const AppState& state, float viewport_width, float viewport_height) {
    if (state.toast_timer <= 0.0f || state.toast_message.empty()) return;

    const ImVec2 txt_sz = ImGui::CalcTextSize(state.toast_message.c_str());
    const float w = std::min(viewport_width - 40.0f, txt_sz.x + 36.0f);
    const float h = 38.0f;
    ImGui::SetNextWindowPos(ImVec2(viewport_width - w - 16.0f, viewport_height - h - 16.0f));
    ImGui::SetNextWindowSize(ImVec2(w, h));

    const ImVec4 border_col = state.toast_is_error ? ThemePalette::CoralRose : ThemePalette::MintTeal;
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.086f, 0.106f, 0.145f, 0.96f));
    ImGui::PushStyleColor(ImGuiCol_Border, border_col);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 6.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f, 9.0f));

    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                                   ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoInputs |
                                   ImGuiWindowFlags_NoSavedSettings;
    if (ImGui::Begin("##ToastBanner", nullptr, flags)) {
        ImGui::PushStyleColor(ImGuiCol_Text, border_col);
        ImGui::TextUnformatted(state.toast_message.c_str());
        ImGui::PopStyleColor();
    }
    ImGui::End();

    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
}

} // namespace

void drawWorkbenchShell(AppState& state, float viewport_width, float viewport_height) {
    const float top_h = drawTopCommandBar(state, viewport_width);
    const float body_y = top_h;
    const float body_h = std::max(100.0f, viewport_height - body_y);

    const float left_w = state.left_panel_open ? std::clamp(viewport_width * 0.20f, 260.0f, 320.0f) : 0.0f;
    const float right_w = state.right_panel_open ? std::clamp(viewport_width * 0.22f, 280.0f, 340.0f) : 0.0f;
    const float center_x = left_w;
    const float center_w = std::max(300.0f, viewport_width - left_w - right_w);

    if (state.left_panel_open) {
        drawDataInspector(state, 0.0f, body_y, left_w, body_h);
    }

    if (state.active_tab == WorkspaceTab::DataEtl) {
        drawDataEtlCenterWorkspace(state, center_x, body_y, center_w, body_h);
        if (state.right_panel_open) {
            drawDataEtlRightPanel(state, center_x + center_w, body_y, right_w, body_h);
        }
    } else {
        drawPhaseRoadmapTab(state, center_x, body_y, center_w + right_w, body_h);
    }

    drawWorkbenchModals(state);
    drawToastOverlay(state, viewport_width, viewport_height);
}

} // namespace fiskal::ui
