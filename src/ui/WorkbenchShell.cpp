#include "ui/WorkbenchShell.h"

#include "ui/CorporateDcfWorkspace.h"
#include "ui/DataEtlWorkspace.h"
#include "ui/DataInspector.h"
#include "ui/DerivativesRatesWorkspace.h"
#include "ui/EconometricsWorkspace.h"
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

void drawToastOverlay(AppState& state, float viewport_width, float viewport_height) {
    if (state.toast_timer <= 0.0f || state.toast_message.empty()) return;

    const float pad_x = dp(14.0f);
    const float pad_y = dp(9.0f);
    const float max_w = std::max(dp(180.0f), std::min(dp(560.0f), viewport_width - dp(32.0f)));
    const float max_text_w = std::max(dp(120.0f), max_w - 2.0f * pad_x);
    const ImVec2 txt_sz = ImGui::CalcTextSize(state.toast_message.c_str(), nullptr, false, max_text_w);
    const float w = std::min(max_w, txt_sz.x + 2.0f * pad_x + dp(4.0f));
    const float h = std::max(dp(34.0f), txt_sz.y + 2.0f * pad_y + dp(2.0f));

    ImGui::SetNextWindowPos(ImVec2(viewport_width - w - dp(16.0f), viewport_height - h - dp(16.0f)), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(w, h), ImGuiCond_Always);

    const ImVec4 border_col = state.toast_is_error ? ThemePalette::CoralRose : ThemePalette::MintTeal;
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.086f, 0.106f, 0.145f, 0.96f));
    ImGui::PushStyleColor(ImGuiCol_Border, border_col);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(pad_x, pad_y));

    // ImGuiWindowFlags_Tooltip keeps the toast in Display Layer 1 above all workspace panels
    // so clicking panels or clicking the toast can never push it behind another window.
    const ImGuiWindowFlags flags = ImGuiWindowFlags_Tooltip | ImGuiWindowFlags_NoDecoration |
                                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav |
                                   ImGuiWindowFlags_NoDocking;
    if (ImGui::Begin("##ToastBanner", nullptr, flags)) {
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + max_text_w);
        ImGui::PushStyleColor(ImGuiCol_Text, border_col);
        ImGui::TextUnformatted(state.toast_message.c_str());
        ImGui::PopStyleColor();
        ImGui::PopTextWrapPos();

        if (ImGui::IsWindowHovered()) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                state.toast_timer = 0.0f;
            }
        }
    }
    ImGui::End();

    ImGui::PopStyleVar(1);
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
        case WorkspaceTab::Econometrics:
            drawEconometricsCenterWorkspace(state, center_x, body_y, center_w, body_h);
            if (show_right) drawEconometricsRightPanel(state, center_x + center_w, body_y, right_w, body_h);
            break;
    }

    drawWorkbenchModals(state);
    drawToastOverlay(state, viewport_width, viewport_height);
}

} // namespace fiskal::ui
