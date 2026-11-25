#pragma once

#include "data/Dataset.h"
#include "data/SampleDatasets.h"
#include "data/Transforms.h"
#include "quant/DescriptiveStats.h"
#include "quant/Econometrics.h"
#include "quant/ForecastModels.h"
#include "quant/MlForecasters.h"
#include "quant/ValidationAndSim.h"
#include "quant/VolatilityModels.h"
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

struct ForecastLabState {
    int active_subtab = 0; // 0=Forecast, 1=Leaderboard, 2=Econometrics, 3=Volatility, 4=MonteCarlo
    quant::ForecastModelKind active_model = quant::ForecastModelKind::Sarimax;
    int horizon = 24;
    int seasonal_period = 1;
    bool auto_seasonal_period = true;
    bool use_exogenous = true;
    bool show_fitted_overlay = true;
    bool show_kalman_smoother = true;
    bool show_mc_sample_paths = true;

    quant::SarimaxConfig sarimax_cfg;
    quant::EtsConfig ets_cfg;
    quant::ProphetConfig prophet_cfg;
    quant::KalmanConfig kalman_cfg;
    quant::ElasticNetConfig enet_cfg;
    quant::GbdtConfig gbdt_cfg;

    int cv_folds = 3;
    int cv_horizon = 10;

    int active_vol_model = 1; // 0=EWMA, 1=GARCH(1,1), 2=GJR-GARCH(1,1)
    double ewma_lambda = 0.94;

    quant::MonteCarloConfig mc_cfg;

    // Cached series snapshot aligned to current results
    std::string fitted_series_name;
    uint64_t fitted_pipeline_gen = 0;
    std::vector<double> hist_x;
    std::vector<double> hist_y;
    bool has_date_x = false;
    double step_x = 1.0;

    // Async compute outputs
    quant::EconometricDiagnosticsReport econ;
    quant::ForecastResult active_forecast;
    quant::LeaderboardReport leaderboard;
    quant::VolatilityModelResult vol_ewma;
    quant::VolatilityModelResult vol_garch;
    quant::VolatilityModelResult vol_gjr;
    bool vol_converted_from_levels = false;
    quant::MonteCarloResult mc_result;
};

struct AppState {
    // Core data
    data::Workbook workbook;
    data::DataTable working_table;
    data::TransformPipelineConfig pipeline_cfg;
    double fitted_boxcox_lambda = 0.5;
    quant::DatasetHealthReport health_report;
    uint64_t pipeline_generation = 0;

    // Phase 2: Forecast Lab state
    ForecastLabState forecast;
    uint64_t forecast_job_gen = 0;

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

    // Phase 2 async runners
    void runForecastAutoFitAsync();
    void runForecastLeaderboardAsync();
    void runVolatilitySuiteAsync();
    void runMonteCarloAsync();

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
