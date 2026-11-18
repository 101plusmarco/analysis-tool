#include "ui/AppState.h"

#include "data/Exporters.h"
#include "data/GoogleSheetsFetcher.h"
#include "data/Parsers.h"

#include <algorithm>
#include <filesystem>
#include <memory>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <commdlg.h>
#endif

namespace fiskal::ui {

const char* workspaceTabLabel(WorkspaceTab tab) noexcept {
    switch (tab) {
        case WorkspaceTab::DataEtl:          return "Data & ETL";
        case WorkspaceTab::ForecastLab:      return "Forecast Lab";
        case WorkspaceTab::RiskFactors:      return "Risk & Factors";
        case WorkspaceTab::PortfolioStatArb: return "Portfolio & Stat-Arb";
        case WorkspaceTab::CorporateDcf:     return "Corporate & DCF";
        case WorkspaceTab::DerivativesRates: return "Derivatives & Rates";
        case WorkspaceTab::SignalsBacktest:  return "Signals & Backtest";
    }
    return "Data & ETL";
}

void AppState::initWithDefaultSample() {
    loadSample(data::SampleDatasetId::MultiAssetBasket);
}

void AppState::loadSample(data::SampleDatasetId id) {
    workbook = data::createSampleDataset(id);
    pipeline_cfg = data::TransformPipelineConfig{};
    selected_series_name.clear();
    join_left_sheet = 0;
    join_right_sheet = (workbook.sheets.size() > 1) ? 1 : 0;
    rebuildWorkingTableAsync();
    setToast("Loaded " + workbook.source_name, false, 3.5f);
}

void AppState::loadFileAsync(const std::string& filepath) {
    if (filepath.empty()) return;
    auto result_ptr = std::make_shared<data::LoadResult>();
    const std::string fname = std::filesystem::path(filepath).filename().string();

    worker.submit(
        "Loading " + fname + "...",
        [filepath, result_ptr](quant::JobHandle& job) {
            job.setProgress(0.2f);
            *result_ptr = data::loadWorkbookFromFile(filepath);
            job.setProgress(0.95f);
        },
        [this, result_ptr](const quant::JobHandle& job) {
            if (!job.error.empty()) {
                setToast("Load failed: " + job.error, true, 6.0f);
                return;
            }
            if (!result_ptr->ok()) {
                setToast(result_ptr->error, true, 6.0f);
                return;
            }
            workbook = std::move(result_ptr->workbook);
            pipeline_cfg = data::TransformPipelineConfig{};
            selected_series_name.clear();
            join_left_sheet = 0;
            join_right_sheet = (workbook.sheets.size() > 1) ? 1 : 0;
            setToast("Loaded " + workbook.source_name + " (" + std::to_string(workbook.sheets.size()) + " sheet(s))", false);
            rebuildWorkingTableAsync();
        });
}

void AppState::loadGoogleSheetAsync(const std::string& url) {
    if (url.empty()) {
        setToast("Please provide a Google Sheets URL.", true);
        return;
    }
    auto result_ptr = std::make_shared<data::LoadResult>();
    worker.submit(
        "Fetching Google Sheet...",
        [url, result_ptr](quant::JobHandle& job) {
            job.setProgress(0.15f);
            *result_ptr = data::fetchGoogleSheetOrUrl(url);
            job.setProgress(0.95f);
        },
        [this, result_ptr](const quant::JobHandle& job) {
            if (!job.error.empty()) {
                setToast("Fetch error: " + job.error, true, 7.0f);
                return;
            }
            if (!result_ptr->ok()) {
                setToast(result_ptr->error, true, 7.0f);
                return;
            }
            workbook = std::move(result_ptr->workbook);
            pipeline_cfg = data::TransformPipelineConfig{};
            selected_series_name.clear();
            setToast("Imported Google Sheet (" + std::to_string(workbook.activeSheet()->rowCount()) + " rows)", false);
            rebuildWorkingTableAsync();
        });
}

void AppState::mergeExternalFileAsync(const std::string& filepath, data::JoinType join_type) {
    if (filepath.empty() || !workbook.activeSheet()) return;
    const data::DataTable left_copy = *workbook.activeSheet();
    auto merged_ptr = std::make_shared<data::DataTable>();
    auto err_ptr = std::make_shared<std::string>();

    worker.submit(
        "Merging external dataset on Date...",
        [filepath, left_copy, join_type, merged_ptr, err_ptr](quant::JobHandle& job) {
            job.setProgress(0.25f);
            data::LoadResult loaded = data::loadWorkbookFromFile(filepath);
            if (!loaded.ok()) {
                *err_ptr = loaded.error;
                return;
            }
            job.setProgress(0.65f);
            *merged_ptr = data::joinTablesOnDate(left_copy, loaded.workbook.sheets.front(), join_type, *err_ptr);
        },
        [this, merged_ptr, err_ptr](const quant::JobHandle&) {
            if (!err_ptr->empty() || merged_ptr->empty()) {
                setToast("Join failed: " + *err_ptr, true, 6.0f);
                return;
            }
            workbook.sheets.push_back(std::move(*merged_ptr));
            workbook.active_sheet_index = static_cast<int>(workbook.sheets.size()) - 1;
            setToast("Merged sheet added: " + workbook.activeSheet()->name, false);
            rebuildWorkingTableAsync();
        });
}

void AppState::joinWorkbookSheets(int left_idx, int right_idx, data::JoinType join_type) {
    if (left_idx < 0 || right_idx < 0 ||
        left_idx >= static_cast<int>(workbook.sheets.size()) ||
        right_idx >= static_cast<int>(workbook.sheets.size()) ||
        left_idx == right_idx) {
        setToast("Select two distinct sheets to join.", true);
        return;
    }

    std::string err;
    data::DataTable merged = data::joinTablesOnDate(
        workbook.sheets[static_cast<size_t>(left_idx)],
        workbook.sheets[static_cast<size_t>(right_idx)],
        join_type, err);
    if (!err.empty() || merged.empty()) {
        setToast("Join failed: " + err, true, 6.0f);
        return;
    }

    workbook.sheets.push_back(std::move(merged));
    workbook.active_sheet_index = static_cast<int>(workbook.sheets.size()) - 1;
    setToast("Created joined sheet: " + workbook.activeSheet()->name +
             " (" + std::to_string(workbook.activeSheet()->rowCount()) + " rows)", false);
    rebuildWorkingTableAsync();
}

void AppState::selectSheet(int index) {
    if (index < 0 || index >= static_cast<int>(workbook.sheets.size())) return;
    if (workbook.active_sheet_index == index) return;
    workbook.active_sheet_index = index;
    selected_series_name.clear();
    rebuildWorkingTableAsync();
}

void AppState::rebuildWorkingTableAsync() {
    const data::DataTable* sheet = workbook.activeSheet();
    if (!sheet) {
        working_table = data::DataTable{};
        health_report = quant::DatasetHealthReport{};
        return;
    }

    const uint64_t gen = ++pipeline_generation;
    const data::DataTable raw_copy = *sheet;
    const data::TransformPipelineConfig cfg_copy = pipeline_cfg;

    struct PipelineOutput {
        data::DataTable table;
        quant::DatasetHealthReport health;
        double fitted_lambda = 0.5;
    };
    auto out = std::make_shared<PipelineOutput>();

    worker.submit(
        "Running ETL & Descriptive Analytics...",
        [raw_copy, cfg_copy, out](quant::JobHandle& job) {
            job.setProgress(0.20f);
            out->table = data::applyTransformPipeline(raw_copy, cfg_copy, &out->fitted_lambda);
            if (job.isCancelled()) return;
            job.setProgress(0.55f);
            out->health = quant::computeDatasetHealth(out->table);
            job.setProgress(0.95f);
        },
        [this, gen, out](const quant::JobHandle& job) {
            if (gen != pipeline_generation || !job.error.empty()) return;
            working_table = std::move(out->table);
            health_report = std::move(out->health);
            fitted_boxcox_lambda = out->fitted_lambda;

            // Keep selected series valid
            if (selected_series_name.empty() || working_table.findColumnIndex(selected_series_name) < 0) {
                const int target_idx = working_table.findTargetColumnIndex();
                if (target_idx >= 0) {
                    selected_series_name = working_table.columns[static_cast<size_t>(target_idx)].name;
                }
            }
        });
}

void AppState::exportCsvAsync(const std::string& filepath) {
    if (filepath.empty()) return;
    const data::DataTable copy = working_table;
    auto err = std::make_shared<std::string>();
    worker.submit(
        "Exporting CSV...",
        [copy, filepath, err](quant::JobHandle& job) {
            job.setProgress(0.3f);
            data::exportTableToCsv(copy, filepath, *err);
        },
        [this, filepath, err](const quant::JobHandle&) {
            if (!err->empty()) setToast(*err, true, 6.0f);
            else setToast("Exported CSV to " + std::filesystem::path(filepath).filename().string(), false);
        });
}

void AppState::exportXlsxAsync(const std::string& filepath) {
    if (filepath.empty()) return;
    const data::DataTable copy = working_table;
    const quant::DatasetHealthReport hcopy = health_report;
    const std::string src = workbook.source_name;
    auto err = std::make_shared<std::string>();
    worker.submit(
        "Exporting .xlsx Report...",
        [copy, hcopy, filepath, src, err](quant::JobHandle& job) {
            job.setProgress(0.3f);
            data::exportReportToXlsx(copy, hcopy, filepath, src, *err);
        },
        [this, filepath, err](const quant::JobHandle&) {
            if (!err->empty()) setToast(*err, true, 6.0f);
            else setToast("Exported Excel report to " + std::filesystem::path(filepath).filename().string(), false);
        });
}

void AppState::exportMarkdownAsync(const std::string& filepath) {
    if (filepath.empty()) return;
    const data::DataTable copy = working_table;
    const quant::DatasetHealthReport hcopy = health_report;
    const std::string src = workbook.source_name;
    auto err = std::make_shared<std::string>();
    worker.submit(
        "Exporting Markdown Tearsheet...",
        [copy, hcopy, filepath, src, err](quant::JobHandle& job) {
            job.setProgress(0.3f);
            data::exportTearsheetToMarkdown(copy, hcopy, filepath, src, *err);
        },
        [this, filepath, err](const quant::JobHandle&) {
            if (!err->empty()) setToast(*err, true, 6.0f);
            else setToast("Exported Markdown tearsheet to " + std::filesystem::path(filepath).filename().string(), false);
        });
}

void AppState::exportHtmlAsync(const std::string& filepath) {
    if (filepath.empty()) return;
    const data::DataTable copy = working_table;
    const quant::DatasetHealthReport hcopy = health_report;
    const std::string src = workbook.source_name;
    auto err = std::make_shared<std::string>();
    worker.submit(
        "Exporting HTML Tearsheet...",
        [copy, hcopy, filepath, src, err](quant::JobHandle& job) {
            job.setProgress(0.3f);
            data::exportTearsheetToHtml(copy, hcopy, filepath, src, *err);
        },
        [this, filepath, err](const quant::JobHandle&) {
            if (!err->empty()) setToast(*err, true, 6.0f);
            else setToast("Exported HTML tearsheet to " + std::filesystem::path(filepath).filename().string(), false);
        });
}

void AppState::requestPngSnapshot(const std::string& filepath) {
    if (filepath.empty()) return;
    pending_png_export_path = filepath;
}

void AppState::setToast(const std::string& msg, bool is_error, float duration) {
    toast_message = msg;
    toast_is_error = is_error;
    toast_timer = duration;
}

void AppState::tick(float dt) {
    worker.pollCompleted();
    if (toast_timer > 0.0f) {
        toast_timer = std::max(0.0f, toast_timer - dt);
    }
}

const quant::ColumnDescriptiveStats* AppState::activeSeriesStats() const noexcept {
    if (health_report.numeric_stats.empty()) return nullptr;
    for (const auto& st : health_report.numeric_stats) {
        if (st.column_name == selected_series_name) return &st;
    }
    return &health_report.numeric_stats.front();
}

int AppState::activeSeriesColumnIndex() const noexcept {
    if (!selected_series_name.empty()) {
        const int idx = working_table.findColumnIndex(selected_series_name);
        if (idx >= 0 && working_table.columns[static_cast<size_t>(idx)].type == data::ColumnType::Numeric) {
            return idx;
        }
    }
    return working_table.findTargetColumnIndex();
}

std::string openNativeFileDialog() {
#ifdef _WIN32
    char file_buf[4096] = {};
    OPENFILENAMEA ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFilter =
        "Supported Datasets (*.xlsx;*.csv;*.tsv;*.json)\0*.xlsx;*.csv;*.tsv;*.json\0"
        "Excel Workbooks (*.xlsx)\0*.xlsx\0"
        "CSV / TSV Files (*.csv;*.tsv)\0*.csv;*.tsv\0"
        "JSON Datasets (*.json)\0*.json\0"
        "All Files (*.*)\0*.*\0";
    ofn.lpstrFile = file_buf;
    ofn.nMaxFile = sizeof(file_buf);
    ofn.lpstrTitle = "Fiskal's Analysis Tool - Open Dataset";
    ofn.Flags = OFN_PATHMUSTEXIST | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameA(&ofn)) {
        return std::string(file_buf);
    }
    return {};
#else
    return {};
#endif
}

std::string saveNativeFileDialog(const char* default_name, const char* filter_label, const char* extension) {
#ifdef _WIN32
    char file_buf[4096] = {};
    if (default_name) {
        std::snprintf(file_buf, sizeof(file_buf), "%s", default_name);
    }
    std::string filter;
    filter.append(filter_label);
    filter.push_back('\0');
    filter.append("*.");
    filter.append(extension);
    filter.push_back('\0');
    filter.append("All Files (*.*)");
    filter.push_back('\0');
    filter.append("*.*");
    filter.push_back('\0');
    filter.push_back('\0');

    OPENFILENAMEA ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFilter = filter.c_str();
    ofn.lpstrFile = file_buf;
    ofn.nMaxFile = sizeof(file_buf);
    ofn.lpstrDefExt = extension;
    ofn.lpstrTitle = "Fiskal's Analysis Tool - Export";
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR;
    if (GetSaveFileNameA(&ofn)) {
        return std::string(file_buf);
    }
    return {};
#else
    return std::string("exports/") + (default_name ? default_name : "export.out");
#endif
}

} // namespace fiskal::ui
