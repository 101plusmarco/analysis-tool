#include "ui/DataInspector.h"

#include "ui/Theme.h"

#include <imgui.h>

#include <cstdio>
#include <string>

namespace fiskal::ui {

void drawDataInspector(AppState& state, float x, float y, float width, float height) {
    ImGui::SetNextWindowPos(ImVec2(x, y));
    ImGui::SetNextWindowSize(ImVec2(width, height));

    ImGui::PushStyleColor(ImGuiCol_WindowBg, ThemePalette::CardBg);
    ImGui::PushStyleColor(ImGuiCol_Border, ThemePalette::Hairline);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(12.0f), dp(10.0f)));

    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                                   ImGuiWindowFlags_NoSavedSettings;

    if (ImGui::Begin("##LeftDataInspector", nullptr, flags)) {
        // 1. Workbook & Sheet Switcher
        drawSectionHeader("WORKBOOK & SHEETS",
                          (std::to_string(state.workbook.sheets.size()) + " sheet(s)").c_str());

        if (!state.workbook.empty()) {
            const auto* active = state.workbook.activeSheet();
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::BeginCombo("##SheetSelect", active ? active->name.c_str() : "None")) {
                for (int i = 0; i < static_cast<int>(state.workbook.sheets.size()); ++i) {
                    const bool sel = (i == state.workbook.active_sheet_index);
                    if (ImGui::Selectable(state.workbook.sheets[static_cast<size_t>(i)].name.c_str(), sel)) {
                        state.selectSheet(i);
                    }
                }
                ImGui::EndCombo();
            }

            if (ImGui::Button("Join / Merge on Date...", ImVec2(-1.0f, 0.0f))) {
                state.open_join_modal = true;
            }
        }

        ImGui::Spacing();
        ImGui::Spacing();

        // 2. Preprocessing & ETL Pipeline Controls
        drawSectionHeader("ETL & PREPROCESSING");
        bool pipeline_changed = false;

        // Resampling
        ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextSecondary);
        ImGui::TextUnformatted("Resampling");
        ImGui::PopStyleColor();
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::BeginCombo("##ResampleFreq", data::resampleFreqLabel(state.pipeline_cfg.resample))) {
            static constexpr data::ResampleFrequency kFreqs[] = {
                data::ResampleFrequency::None,
                data::ResampleFrequency::Daily,
                data::ResampleFrequency::Weekly,
                data::ResampleFrequency::Monthly,
                data::ResampleFrequency::Quarterly,
                data::ResampleFrequency::Annual
            };
            for (auto f : kFreqs) {
                if (ImGui::Selectable(data::resampleFreqLabel(f), state.pipeline_cfg.resample == f)) {
                    state.pipeline_cfg.resample = f;
                    pipeline_changed = true;
                }
            }
            ImGui::EndCombo();
        }

        if (state.pipeline_cfg.resample != data::ResampleFrequency::None) {
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::BeginCombo("##ResampleAgg", data::resampleAggLabel(state.pipeline_cfg.aggregation))) {
                static constexpr data::ResampleAggregation kAggs[] = {
                    data::ResampleAggregation::Last,
                    data::ResampleAggregation::Mean,
                    data::ResampleAggregation::Sum,
                    data::ResampleAggregation::First
                };
                for (auto a : kAggs) {
                    if (ImGui::Selectable(data::resampleAggLabel(a), state.pipeline_cfg.aggregation == a)) {
                        state.pipeline_cfg.aggregation = a;
                        pipeline_changed = true;
                    }
                }
                ImGui::EndCombo();
            }
        }

        // Missing-value imputation
        ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextSecondary);
        ImGui::TextUnformatted("Missing Values");
        ImGui::PopStyleColor();
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::BeginCombo("##Impute", data::imputationLabel(state.pipeline_cfg.imputation))) {
            static constexpr data::ImputationMethod kMethods[] = {
                data::ImputationMethod::None,
                data::ImputationMethod::Drop,
                data::ImputationMethod::ForwardFill,
                data::ImputationMethod::Linear,
                data::ImputationMethod::CubicSpline
            };
            for (auto m : kMethods) {
                if (ImGui::Selectable(data::imputationLabel(m), state.pipeline_cfg.imputation == m)) {
                    state.pipeline_cfg.imputation = m;
                    pipeline_changed = true;
                }
            }
            ImGui::EndCombo();
        }

        // Series transformation
        ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextSecondary);
        ImGui::TextUnformatted("Series Transform");
        ImGui::PopStyleColor();
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::BeginCombo("##Transform", data::seriesTransformLabel(state.pipeline_cfg.series_transform))) {
            static constexpr data::SeriesTransform kTransforms[] = {
                data::SeriesTransform::RawLevel,
                data::SeriesTransform::SimpleReturn,
                data::SeriesTransform::LogReturn,
                data::SeriesTransform::FirstDifference,
                data::SeriesTransform::BoxCox
            };
            for (auto t : kTransforms) {
                if (ImGui::Selectable(data::seriesTransformLabel(t), state.pipeline_cfg.series_transform == t)) {
                    state.pipeline_cfg.series_transform = t;
                    pipeline_changed = true;
                }
            }
            ImGui::EndCombo();
        }

        if (state.pipeline_cfg.series_transform == data::SeriesTransform::BoxCox) {
            if (ImGui::Checkbox("Auto-MLE Lambda", &state.pipeline_cfg.auto_box_cox_lambda)) {
                pipeline_changed = true;
            }
            if (!state.pipeline_cfg.auto_box_cox_lambda) {
                float lam = static_cast<float>(state.pipeline_cfg.box_cox_lambda);
                ImGui::SetNextItemWidth(-1.0f);
                if (ImGui::SliderFloat("##BoxCoxLam", &lam, -2.0f, 2.0f, "lambda = %.2f")) {
                    state.pipeline_cfg.box_cox_lambda = static_cast<double>(lam);
                    pipeline_changed = true;
                }
            } else {
                ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::MintTeal);
                ImGui::Text("Fitted lambda = %.3f", state.fitted_boxcox_lambda);
                ImGui::PopStyleColor();
            }
        }

        // Winsorization
        if (ImGui::Checkbox("Winsorize Outliers", &state.pipeline_cfg.enable_winsorize)) {
            pipeline_changed = true;
        }
        if (state.pipeline_cfg.enable_winsorize) {
            float tail_pct = static_cast<float>(state.pipeline_cfg.winsorize_tail * 100.0);
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::SliderFloat("##WinsTail", &tail_pct, 0.5f, 10.0f, "Clip %.1f%% tails")) {
                state.pipeline_cfg.winsorize_tail = static_cast<double>(tail_pct) * 0.01;
                pipeline_changed = true;
            }
        }

        if (ImGui::Button("Reset Pipeline", ImVec2(-1.0f, 0.0f))) {
            state.pipeline_cfg = data::TransformPipelineConfig{};
            pipeline_changed = true;
        }

        if (pipeline_changed) {
            state.rebuildWorkingTableAsync();
        }

        ImGui::Spacing();
        ImGui::Spacing();

        // 3. Dataset Health Summary (crisp 2-column key-value grid)
        const auto& h = state.health_report;
        drawSectionHeader("DATASET HEALTH");
        if (ImGui::BeginTable("##DatasetHealthTbl", 2,
                              ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableSetupColumn("Key", ImGuiTableColumnFlags_WidthFixed, dp(64.0f));
            ImGui::TableSetupColumn("Val", ImGuiTableColumnFlags_WidthStretch);

            auto healthRow = [](const char* k, const std::string& v, const ImVec4* vcol = nullptr) {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextSecondary);
                ImGui::TextUnformatted(k);
                ImGui::PopStyleColor();

                ImGui::TableSetColumnIndex(1);
                if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
                if (vcol) ImGui::PushStyleColor(ImGuiCol_Text, *vcol);
                const float tw = ImGui::CalcTextSize(v.c_str()).x;
                const float av = ImGui::GetContentRegionAvail().x;
                if (av > tw) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + av - tw);
                ImGui::TextUnformatted(v.c_str());
                if (vcol) ImGui::PopStyleColor();
                if (appFonts().mono_regular) ImGui::PopFont();
            };

            healthRow("Shape", std::to_string(h.row_count) + " x " + std::to_string(h.col_count));
            healthRow("Freq", h.inferred_frequency);
            if (!h.date_start.empty()) {
                healthRow("Span", h.date_start + " .. " + h.date_end);
            }
            char miss_buf[64];
            std::snprintf(miss_buf, sizeof(miss_buf), "%zu (%.1f%% ok)", h.missing_cells, h.completeness_pct);
            const ImVec4 comp_col = (h.completeness_pct >= 99.0) ? ThemePalette::MintTeal : ThemePalette::Amber;
            healthRow("Missing", miss_buf, &comp_col);
            if (h.duplicate_timestamps > 0 || h.non_monotonic_dates > 0) {
                char warn_buf[64];
                std::snprintf(warn_buf, sizeof(warn_buf), "%zu dup, %zu order", h.duplicate_timestamps, h.non_monotonic_dates);
                healthRow("Dates", warn_buf, &ThemePalette::CoralRose);
            }
            ImGui::EndTable();
        }

        ImGui::PushStyleColor(ImGuiCol_PlotHistogram,
                              h.completeness_pct >= 99.0 ? ThemePalette::MintTeal : ThemePalette::Amber);
        ImGui::ProgressBar(static_cast<float>(h.completeness_pct / 100.0), ImVec2(-1.0f, dp(6.0f)), "");
        ImGui::PopStyleColor();

        ImGui::Spacing();
        ImGui::Spacing();

        // 4. Auto-typed Column List with Role Selectors
        auto* raw_sheet = state.workbook.activeSheet();
        drawSectionHeader("COLUMNS & ROLES",
                          raw_sheet ? (std::to_string(raw_sheet->colCount()) + " cols").c_str() : "0");

        if (raw_sheet) {
            if (ImGui::BeginChild("##ColumnsScroll", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None)) {
                bool role_changed = false;
                for (size_t i = 0; i < raw_sheet->columns.size(); ++i) {
                    auto& col = raw_sheet->columns[i];
                    ImGui::PushID(static_cast<int>(i));

                    const bool is_selected = (col.name == state.selected_series_name);
                    const ImVec4 type_color = (col.type == data::ColumnType::Date)
                                                  ? ThemePalette::Violet
                                                  : (col.type == data::ColumnType::Numeric
                                                         ? ThemePalette::Cobalt
                                                         : ThemePalette::TextMuted);
                    const char* type_tag = (col.type == data::ColumnType::Date)
                                               ? "DATE"
                                               : (col.type == data::ColumnType::Numeric ? "NUM" : "TXT");

                    ImGui::PushStyleColor(ImGuiCol_ChildBg,
                                          is_selected ? ImVec4(0.114f, 0.165f, 0.255f, 1.0f) : ThemePalette::CanvasBg);
                    ImGui::PushStyleColor(ImGuiCol_Border,
                                          is_selected ? ThemePalette::Cobalt : ThemePalette::Hairline);
                    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(8.0f), dp(6.0f)));

                    const float card_h = ImGui::GetFrameHeightWithSpacing() * 2.0f + dp(10.0f);
                    if (ImGui::BeginChild("##ColCard", ImVec2(-1.0f, card_h), ImGuiChildFlags_Borders,
                                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
                        drawPillBadge(type_tag, type_color);
                        ImGui::SameLine(0.0f, dp(6.0f));
                        if (ImGui::Selectable(col.name.c_str(), is_selected, ImGuiSelectableFlags_None, ImVec2(0.0f, ImGui::GetTextLineHeight() + dp(3.0f)))) {
                            if (col.type == data::ColumnType::Numeric) {
                                state.selected_series_name = col.name;
                                notifyPlotsDataChanged();
                            }
                        }

                        const size_t miss = (i < state.raw_col_missing_counts.size())
                                                ? state.raw_col_missing_counts[i]
                                                : 0;
                        if (miss > 0) {
                            ImGui::SameLine();
                            ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::CoralRose);
                            ImGui::Text("(%zu NA)", miss);
                            ImGui::PopStyleColor();
                        }

                        ImGui::SetNextItemWidth(-1.0f);
                        if (ImGui::BeginCombo("##Role", data::columnRoleLabel(col.role))) {
                            static constexpr data::ColumnRole kRoles[] = {
                                data::ColumnRole::DateX,
                                data::ColumnRole::Target,
                                data::ColumnRole::Feature,
                                data::ColumnRole::StatementLineItem,
                                data::ColumnRole::None
                            };
                            for (auto r : kRoles) {
                                if (ImGui::Selectable(data::columnRoleLabel(r), col.role == r)) {
                                    // Enforce single Date/X or single Target for clarity
                                    if (r == data::ColumnRole::Target) {
                                        for (auto& other : raw_sheet->columns) {
                                            if (other.role == data::ColumnRole::Target) other.role = data::ColumnRole::Feature;
                                        }
                                        state.selected_series_name = col.name;
                                    } else if (r == data::ColumnRole::DateX) {
                                        for (auto& other : raw_sheet->columns) {
                                            if (other.role == data::ColumnRole::DateX) other.role = data::ColumnRole::None;
                                        }
                                    }
                                    col.role = r;
                                    role_changed = true;
                                }
                            }
                            ImGui::EndCombo();
                        }
                    }
                    ImGui::EndChild();
                    ImGui::PopStyleVar();
                    ImGui::PopStyleColor(2);
                    ImGui::PopID();
                }

                if (role_changed) {
                    state.raw_sheet_snapshot.reset();
                    state.rebuildWorkingTableAsync();
                }
            }
            ImGui::EndChild();
        }
    }
    ImGui::End();

    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
}

} // namespace fiskal::ui
