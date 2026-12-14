#include "ui/WorkbenchShell.h"

#include "ui/CorporateDcfWorkspace.h"
#include "ui/DataEtlWorkspace.h"
#include "ui/DataInspector.h"
#include "ui/DerivativesRatesWorkspace.h"
#include "ui/ForecastLabWorkspace.h"
#include "ui/PortfolioStatArbWorkspace.h"
#include "ui/RiskFactorsWorkspace.h"
#include "ui/SignalsBacktestWorkspace.h"
#include "ui/Theme.h"
#include "ui/TopCommandBar.h"

#include <imgui.h>

#include <algorithm>

namespace fiskal::ui {

namespace {

void drawToastOverlay(const AppState& state, float viewport_width, float viewport_height) {
    if (state.toast_timer <= 0.0f || state.toast_message.empty()) return;

    const ImVec2 txt_sz = ImGui::CalcTextSize(state.toast_message.c_str());
    const float w = std::min(viewport_width - dp(40.0f), txt_sz.x + dp(36.0f));
    const float h = dp(38.0f);
    ImGui::SetNextWindowPos(ImVec2(viewport_width - w - dp(16.0f), viewport_height - h - dp(16.0f)));
    ImGui::SetNextWindowSize(ImVec2(w, h));

    const ImVec4 border_col = state.toast_is_error ? ThemePalette::CoralRose : ThemePalette::MintTeal;
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.086f, 0.106f, 0.145f, 0.96f));
    ImGui::PushStyleColor(ImGuiCol_Border, border_col);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, dp(6.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(14.0f), dp(9.0f)));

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
    if (viewport_width < dp(60.0f) || viewport_height < dp(60.0f)) return;

    const float top_h = drawTopCommandBar(state, viewport_width);
    const float body_y = top_h;
    const float body_h = std::max(dp(100.0f), viewport_height - body_y);

    float left_w = state.left_panel_open ? std::clamp(viewport_width * 0.20f, dp(245.0f), dp(320.0f)) : 0.0f;
    float right_w = state.right_panel_open ? std::clamp(viewport_width * 0.22f, dp(265.0f), dp(345.0f)) : 0.0f;

    const float min_center_w = dp(440.0f);
    if (viewport_width - left_w - right_w < min_center_w && (left_w + right_w) > 0.0f) {
        const float avail_sides = std::max(0.0f, viewport_width - min_center_w);
        const float ratio = avail_sides / (left_w + right_w);
        left_w *= ratio;
        right_w *= ratio;
    }

    const bool show_left = state.left_panel_open && left_w >= dp(80.0f);
    const bool show_right = state.right_panel_open && right_w >= dp(80.0f);
    if (!show_left) left_w = 0.0f;
    if (!show_right) right_w = 0.0f;

    const float center_x = left_w;
    const float center_w = std::max(dp(120.0f), viewport_width - left_w - right_w);

    if (show_left) {
        drawDataInspector(state, 0.0f, body_y, left_w, body_h);
    }

    switch (state.active_tab) {
        case WorkspaceTab::DataEtl:
            drawDataEtlCenterWorkspace(state, center_x, body_y, center_w, body_h);
            if (show_right) drawDataEtlRightPanel(state, center_x + center_w, body_y, right_w, body_h);
            break;
        case WorkspaceTab::ForecastLab:
            drawForecastLabCenterWorkspace(state, center_x, body_y, center_w, body_h);
            if (show_right) drawForecastLabRightPanel(state, center_x + center_w, body_y, right_w, body_h);
            break;
        case WorkspaceTab::RiskFactors:
            drawRiskFactorsCenterWorkspace(state, center_x, body_y, center_w, body_h);
            if (show_right) drawRiskFactorsRightPanel(state, center_x + center_w, body_y, right_w, body_h);
            break;
        case WorkspaceTab::PortfolioStatArb:
            drawPortfolioStatArbCenterWorkspace(state, center_x, body_y, center_w, body_h);
            if (show_right) drawPortfolioStatArbRightPanel(state, center_x + center_w, body_y, right_w, body_h);
            break;
        case WorkspaceTab::CorporateDcf:
            drawCorporateDcfCenterWorkspace(state, center_x, body_y, center_w, body_h);
            if (show_right) drawCorporateDcfRightPanel(state, center_x + center_w, body_y, right_w, body_h);
            break;
        case WorkspaceTab::DerivativesRates:
            drawDerivativesRatesCenterWorkspace(state, center_x, body_y, center_w, body_h);
            if (show_right) drawDerivativesRatesRightPanel(state, center_x + center_w, body_y, right_w, body_h);
            break;
        case WorkspaceTab::SignalsBacktest:
            drawSignalsBacktestCenterWorkspace(state, center_x, body_y, center_w, body_h);
            if (show_right) drawSignalsBacktestRightPanel(state, center_x + center_w, body_y, right_w, body_h);
            break;
    }

    drawWorkbenchModals(state);
    drawToastOverlay(state, viewport_width, viewport_height);
}

} // namespace fiskal::ui
