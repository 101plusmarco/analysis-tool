#include "ui/TopCommandBar.h"

#include "data/GoogleSheetsFetcher.h"
#include "data/SampleDatasets.h"
#include "ui/Theme.h"

#include <imgui.h>

#include <algorithm>
#include <array>

namespace fiskal::ui {

float drawTopCommandBar(AppState& state, float viewport_width) {
    const float bar_height = ImGui::GetFrameHeightWithSpacing() * 2.0f + dp(20.0f);

    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(ImVec2(viewport_width, bar_height));

    ImGui::PushStyleColor(ImGuiCol_WindowBg, ThemePalette::CardBg);
    ImGui::PushStyleColor(ImGuiCol_Border, ThemePalette::Hairline);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(14.0f), dp(8.0f)));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);

    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                                   ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                                   ImGuiWindowFlags_NoSavedSettings;

    if (ImGui::Begin("##TopCommandBar", nullptr, flags)) {
        // Row 1: Brand + Data Actions + Export + Panel Toggles
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float frame_h = ImGui::GetFrameHeight();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddCircleFilled(ImVec2(p.x + dp(6.0f), p.y + frame_h * 0.5f), dp(4.5f),
                            ImGui::ColorConvertFloat4ToU32(ThemePalette::Cobalt));
        ImGui::Dummy(ImVec2(dp(16.0f), 1.0f));
        ImGui::SameLine(0.0f, dp(2.0f));

        if (appFonts().ui_heading) ImGui::PushFont(appFonts().ui_heading);
        ImGui::TextUnformatted("Fiskal's Analysis Tool");
        if (appFonts().ui_heading) ImGui::PopFont();

        if (viewport_width >= dp(1120.0f)) {
            ImGui::SameLine(0.0f, dp(12.0f));
            drawPillBadge("QUANT LAB", ThemePalette::Cobalt);
        }

        ImGui::SameLine(0.0f, dp(14.0f));
        if (ImGui::Button("Open File")) {
            const std::string path = openNativeFileDialog();
            if (!path.empty()) {
                state.loadFileAsync(path);
            }
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Open .xlsx, .csv, .tsv, or .json (or drag & drop anywhere)");
        }

        ImGui::SameLine(0.0f, dp(6.0f));
        if (ImGui::Button("Google Sheets")) {
            state.open_google_sheets_modal = true;
        }

        ImGui::SameLine(0.0f, dp(6.0f));
        if (ImGui::Button("Sample Datasets")) {
            ImGui::OpenPopup("##SampleDatasetsPopup");
        }
        if (ImGui::BeginPopup("##SampleDatasetsPopup")) {
            for (const auto& info : data::availableSampleDatasets()) {
                if (ImGui::Selectable(info.name)) {
                    state.loadSample(info.id);
                }
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("%s", info.subtitle);
                }
            }
            ImGui::EndPopup();
        }

        ImGui::SameLine(0.0f, dp(6.0f));
        if (ImGui::Button("Export")) {
            ImGui::OpenPopup("##ExportPopup");
        }
        if (ImGui::BeginPopup("##ExportPopup")) {
            if (ImGui::MenuItem("Export Working Data (.csv)")) {
                const std::string p_out = saveNativeFileDialog("fiskals_data.csv", "CSV File (*.csv)", "csv");
                state.exportCsvAsync(p_out);
            }
            if (ImGui::MenuItem("Export Full Report (.xlsx)")) {
                const std::string p_out = saveNativeFileDialog("fiskals_report.xlsx", "Excel Workbook (*.xlsx)", "xlsx");
                state.exportXlsxAsync(p_out);
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Export Analytical Tearsheet (.md)")) {
                const std::string p_out = saveNativeFileDialog("fiskals_tearsheet.md", "Markdown (*.md)", "md");
                state.exportMarkdownAsync(p_out);
            }
            if (ImGui::MenuItem("Export Analytical Tearsheet (.html)")) {
                const std::string p_out = saveNativeFileDialog("fiskals_tearsheet.html", "HTML Report (*.html)", "html");
                state.exportHtmlAsync(p_out);
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Save Chart / Window Snapshot (.png)")) {
                const std::string p_out = saveNativeFileDialog("fiskals_snapshot.png", "PNG Image (*.png)", "png");
                state.requestPngSnapshot(p_out);
            }
            ImGui::EndPopup();
        }

        // Right-aligned source badge & panel toggles (gracefully hides badge on narrow screens)
        const float toggle_btn_w = dp(70.0f);
        const float toggles_w = toggle_btn_w * 2.0f + dp(5.0f);
        const float right_margin = dp(12.0f);
        const float toggles_start_x = viewport_width - toggles_w - right_margin;

        const char* drop_hint = "Drop .xlsx/.csv/.json  |  ";
        const std::string& src_name = state.workbook.source_name;
        const float badge_w = ImGui::CalcTextSize(drop_hint).x + ImGui::CalcTextSize(src_name.c_str()).x;
        const float after_buttons_x = ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x + dp(16.0f);
        const float badge_x = toggles_start_x - badge_w - dp(16.0f);
        if (badge_x > after_buttons_x) {
            ImGui::SameLine(badge_x);
            ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextMuted);
            ImGui::TextUnformatted(drop_hint);
            ImGui::PopStyleColor();
            ImGui::SameLine(0.0f, 0.0f);
            ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextPrimary);
            ImGui::TextUnformatted(src_name.c_str());
            ImGui::PopStyleColor();
        }

        if (toggles_start_x > after_buttons_x - dp(8.0f)) {
            ImGui::SameLine(toggles_start_x);
            if (ImGui::Button(state.left_panel_open ? "Hide Data" : "Show Data", ImVec2(toggle_btn_w, 0.0f))) {
                state.left_panel_open = !state.left_panel_open;
            }
            ImGui::SameLine(0.0f, dp(6.0f));
            if (ImGui::Button(state.right_panel_open ? "Hide Diag" : "Show Diag", ImVec2(toggle_btn_w, 0.0f))) {
                state.right_panel_open = !state.right_panel_open;
            }
        }

        ImGui::Spacing();

        // Row 2: Segmented Workspace Tabs
        static constexpr std::array<WorkspaceTab, 7> kTabs = {
            WorkspaceTab::DataEtl,
            WorkspaceTab::ForecastLab,
            WorkspaceTab::RiskFactors,
            WorkspaceTab::PortfolioStatArb,
            WorkspaceTab::CorporateDcf,
            WorkspaceTab::DerivativesRates,
            WorkspaceTab::SignalsBacktest
        };

        const bool compact_tabs = (viewport_width < dp(1040.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, dp(4.0f));
        if (compact_tabs) {
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(dp(6.0f), dp(4.0f)));
        }
        for (size_t i = 0; i < kTabs.size(); ++i) {
            if (i > 0) ImGui::SameLine(0.0f, dp(5.0f));
            const bool active = (state.active_tab == kTabs[i]);
            if (active) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.157f, 0.255f, 0.431f, 1.00f));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.188f, 0.306f, 0.510f, 1.00f));
                ImGui::PushStyleColor(ImGuiCol_Border, ThemePalette::Cobalt);
                ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextPrimary);
            } else {
                ImGui::PushStyleColor(ImGuiCol_Button, ThemePalette::CanvasBg);
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ThemePalette::CardElevated);
                ImGui::PushStyleColor(ImGuiCol_Border, ThemePalette::Hairline);
                ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextSecondary);
            }
            if (ImGui::Button(workspaceTabLabel(kTabs[i]))) {
                state.active_tab = kTabs[i];
            }
            ImGui::PopStyleColor(4);
        }
        if (compact_tabs) {
            ImGui::PopStyleVar();
        }
        ImGui::PopStyleVar();
    }
    ImGui::End();

    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
    return bar_height;
}

void drawWorkbenchModals(AppState& state) {
    // 1. Google Sheets URL Importer Modal
    if (state.open_google_sheets_modal) {
        ImGui::OpenPopup("Import Google Sheet / Remote CSV");
        state.open_google_sheets_modal = false;
    }

    ImGui::SetNextWindowSize(ImVec2(dp(580.0f), dp(240.0f)), ImGuiCond_Appearing);
    if (ImGui::BeginPopupModal("Import Google Sheet / Remote CSV", nullptr, ImGuiWindowFlags_NoResize)) {
        ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextSecondary);
        ImGui::TextWrapped(
            "Paste any public or shared Google Sheets URL (/edit, /view, or /export) or direct HTTPS CSV/JSON link. "
            "Google Sheets links are automatically rewritten to /export?format=csv&gid=...");
        ImGui::PopStyleColor();
        ImGui::Spacing();

        ImGui::SetNextItemWidth(-1.0f);
        const bool enter_pressed = ImGui::InputTextWithHint(
            "##GSheetsUrl",
            "https://docs.google.com/spreadsheets/d/.../edit#gid=0",
            state.google_sheet_url_buf,
            sizeof(state.google_sheet_url_buf),
            ImGuiInputTextFlags_EnterReturnsTrue);

        const std::string preview = data::rewriteGoogleSheetsUrl(state.google_sheet_url_buf);
        if (!preview.empty()) {
            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextMuted);
            ImGui::TextUnformatted("Resolved CSV Endpoint:");
            ImGui::PopStyleColor();
            if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
            ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::MintTeal);
            ImGui::TextWrapped("%s", preview.c_str());
            ImGui::PopStyleColor();
            if (appFonts().mono_regular) ImGui::PopFont();
        }

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        if (ImGui::Button("Fetch Sheet", ImVec2(dp(120.0f), 0.0f)) || enter_pressed) {
            state.loadGoogleSheetAsync(state.google_sheet_url_buf);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(dp(90.0f), 0.0f))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    // 2. Multi-Table Timestamp Joiner Modal
    if (state.open_join_modal) {
        ImGui::OpenPopup("Join Tables on Date / Timestamp");
        state.open_join_modal = false;
    }

    ImGui::SetNextWindowSize(ImVec2(dp(490.0f), dp(275.0f)), ImGuiCond_Appearing);
    if (ImGui::BeginPopupModal("Join Tables on Date / Timestamp", nullptr, ImGuiWindowFlags_NoResize)) {
        ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextSecondary);
        ImGui::TextWrapped("Merge two workbook sheets or join an external CSV/XLSX/JSON file chronologically on the Date column.");
        ImGui::PopStyleColor();
        ImGui::Spacing();

        static const char* kJoinTypes[] = {"Inner Join (Matching Dates Only)", "Full Outer Join (Union of Dates)"};
        ImGui::Combo("Join Mode", &state.join_type_idx, kJoinTypes, 2);
        const data::JoinType jt = (state.join_type_idx == 0) ? data::JoinType::Inner : data::JoinType::Outer;

        ImGui::Spacing();
        drawSectionHeader("Join Existing Workbook Sheets");
        if (state.workbook.sheets.size() >= 2) {
            const int nsheets = static_cast<int>(state.workbook.sheets.size());
            state.join_left_sheet = std::clamp(state.join_left_sheet, 0, nsheets - 1);
            state.join_right_sheet = std::clamp(state.join_right_sheet, 0, nsheets - 1);

            if (ImGui::BeginCombo("Left Sheet", state.workbook.sheets[state.join_left_sheet].name.c_str())) {
                for (int i = 0; i < nsheets; ++i) {
                    if (ImGui::Selectable(state.workbook.sheets[i].name.c_str(), i == state.join_left_sheet)) {
                        state.join_left_sheet = i;
                    }
                }
                ImGui::EndCombo();
            }
            if (ImGui::BeginCombo("Right Sheet", state.workbook.sheets[state.join_right_sheet].name.c_str())) {
                for (int i = 0; i < nsheets; ++i) {
                    if (ImGui::Selectable(state.workbook.sheets[i].name.c_str(), i == state.join_right_sheet)) {
                        state.join_right_sheet = i;
                    }
                }
                ImGui::EndCombo();
            }

            if (ImGui::Button("Create Joined Sheet", ImVec2(dp(175.0f), 0.0f))) {
                state.joinWorkbookSheets(state.join_left_sheet, state.join_right_sheet, jt);
                ImGui::CloseCurrentPopup();
            }
        } else {
            ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextMuted);
            ImGui::TextUnformatted("Current workbook has only 1 sheet. Merge an external file below.");
            ImGui::PopStyleColor();
        }

        ImGui::Spacing();
        drawSectionHeader("Or Merge External File Into Active Sheet");
        if (ImGui::Button("Choose File & Join...", ImVec2(dp(185.0f), 0.0f))) {
            const std::string path = openNativeFileDialog();
            if (!path.empty()) {
                state.mergeExternalFileAsync(path, jt);
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Close", ImVec2(dp(90.0f), 0.0f))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

} // namespace fiskal::ui
