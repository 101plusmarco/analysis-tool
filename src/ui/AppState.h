#pragma once

#include "data/Dataset.h"
#include "data/SampleDatasets.h"
#include "data/Transforms.h"
#include "quant/DescriptiveStats.h"
#include "quant/WorkerPool.h"

#include <cstdint>
#include <string>
#include <vector>

namespace fiskal::ui {

enum class WorkspaceTab {
    DataEtl = 0,
    ForecastLab,
    RiskFactors,
    PortfolioStatArb,
    CorporateDcf,
    DerivativesRates,
    SignalsBacktest
};

const char* workspaceTabLabel(WorkspaceTab tab) noexcept;

struct AppState {
    // Core data
    data::Workbook workbook;
    data::DataTable working_table;
    data::TransformPipelineConfig pipeline_cfg;
    double fitted_boxcox_lambda = 0.5;
    quant::DatasetHealthReport health_report;
    uint64_t pipeline_generation = 0;

    // Background worker
    quant::WorkerPool worker;

    // Navigation & layout
    WorkspaceTab active_tab = WorkspaceTab::DataEtl;
    bool left_panel_open = true;
    bool right_panel_open = true;

    // Data & ETL view options
    std::string selected_series_name;
    bool overlay_features_normalized = false;
    bool show_normal_overlay = true;
    bool show_student_t_overlay = true;
    char table_search_buf[128] = {};

    // Modals
    bool open_google_sheets_modal = false;
    char google_sheet_url_buf[1024] = {};
    bool open_join_modal = false;
    int join_left_sheet = 0;
    int join_right_sheet = 0;
    int join_type_idx = 0; // 0=Inner, 1=Outer

    // Notifications & PNG snapshot hook (handled by Raylib main loop after draw)
    std::string toast_message;
    bool toast_is_error = false;
    float toast_timer = 0.0f;
    std::string pending_png_export_path;

    // Operations
    void initWithDefaultSample();
    void loadSample(data::SampleDatasetId id);
    void loadFileAsync(const std::string& filepath);
    void loadGoogleSheetAsync(const std::string& url);
    void mergeExternalFileAsync(const std::string& filepath, data::JoinType join_type);
    void joinWorkbookSheets(int left_idx, int right_idx, data::JoinType join_type);

    void selectSheet(int index);
    void rebuildWorkingTableAsync();

    void exportCsvAsync(const std::string& filepath);
    void exportXlsxAsync(const std::string& filepath);
    void exportMarkdownAsync(const std::string& filepath);
    void exportHtmlAsync(const std::string& filepath);
    void requestPngSnapshot(const std::string& filepath);

    void setToast(const std::string& msg, bool is_error = false, float duration = 5.0f);
    void tick(float dt);

    const quant::ColumnDescriptiveStats* activeSeriesStats() const noexcept;
    int activeSeriesColumnIndex() const noexcept;
};

// Native file dialogs (Win32 on Windows, fallback path prompt otherwise)
std::string openNativeFileDialog();
std::string saveNativeFileDialog(const char* default_name, const char* filter_label, const char* extension);

} // namespace fiskal::ui
