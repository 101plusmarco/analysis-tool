#pragma once

#include "data/Dataset.h"
#include "data/SampleDatasets.h"
#include "data/Transforms.h"
#include "quant/CommandEngine.h"
#include "quant/CorporateFinance.h"
#include "quant/DerivativesAndRates.h"
#include "quant/DescriptiveStats.h"
#include "quant/Econometrics.h"
#include "quant/FactorAnalysis.h"
#include "quant/ForecastModels.h"
#include "quant/FpaAnalytics.h"
#include "quant/MacroEconometrics.h"
#include "quant/MlForecasters.h"
#include "quant/PortfolioOpt.h"
#include "quant/RiskAnalytics.h"
#include "quant/SignalsAndBacktest.h"
#include "quant/StatArb.h"
#include "quant/StataEconometrics.h"
#include "quant/ValidationAndSim.h"
#include "quant/ValuationDcf.h"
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
    SignalsBacktest,
    Econometrics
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
    uint64_t attempted_pipeline_gen = 0;
    std::string attempted_series_name;
    std::vector<double> hist_x;
    std::vector<double> hist_y;
    bool has_date_x = false;
    double step_x = 1.0;
    data::CalendarStep calendar_step = data::CalendarStep::FixedSeconds;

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

struct RiskFactorsState {
    int active_subtab = 0; // 0=Performance & DD, 1=Tail Risk VaR/CVaR, 2=Crisis Stress, 3=Factor & CAPM
    double risk_free_annual = 0.04;
    int capm_window = 60;
    std::string benchmark_col_name;

    uint64_t fitted_pipeline_gen = 0;
    uint64_t attempted_pipeline_gen = 0;
    std::string attempted_series_name;
    std::string target_name;
    std::vector<double> ret_x;
    bool has_date_x = false;

    quant::PerformanceMetrics perf;
    quant::TailRiskReport tail_risk;
    std::vector<quant::CrisisStressScenario> crisis_scenarios;
    quant::FactorRegressionReport factor_reg;
    quant::CapmRollingReport capm;
};

struct PortfolioStatArbState {
    int active_subtab = 0; // 0=Frontier & Weights, 1=Cov/PCA/Heatmap, 2=Pairs Scanner, 3=Lead-Lag & Granger
    quant::CovarianceMethod cov_method = quant::CovarianceMethod::LedoitWolf;
    quant::PortfolioConstraints constraints;
    int active_strategy = 1; // 0=MinVar, 1=MaxSharpe, 2=TargetRet, 3=BL, 4=ERC, 5=HRP, 6=MinCVaR

    // Interactive Black-Litterman views
    std::vector<quant::BlackLittermanView> bl_views;
    int new_view_asset = 0;
    int new_view_rel_asset = -1;
    double new_view_return = 0.12;
    double new_view_conf = 0.70;

    // Stat-Arb controls
    int granger_lags = 3;
    int selected_pair_idx = 0;
    int xcorr_max_lag = 20;

    uint64_t fitted_pipeline_gen = 0;
    uint64_t attempted_pipeline_gen = 0;
    std::vector<double> price_x;
    bool has_date_x = false;
    std::vector<std::string> cached_asset_names;
    Eigen::MatrixXd cached_returns;
    quant::PortfolioOptimizationSuite opt_suite;
    quant::StatArbScanReport stat_arb;
    quant::CrossCorrelationResult xcorr;
};

struct CorporateDcfState {
    int active_subtab = 0; // 0=Statements & Forensics, 1=DCF & Sensitivity, 2=Monte Carlo DCF, 3=FP&A Waterfall & SaaS
    uint64_t synced_pipeline_gen = 0;
    bool using_fallback_sample = false;

    quant::CorporateAnalysisReport corp;
    quant::WaccInputs wacc_in;
    quant::DcfAssumptions dcf_in;
    quant::DcfValuationResult dcf_val;
    quant::DcfSensitivityGrid sensitivity;
    quant::MonteCarloDcfConfig mc_dcf_cfg;
    quant::MonteCarloDcfResult mc_dcf_res;

    quant::BudgetVarianceInputs waterfall_in;
    quant::BudgetWaterfallReport waterfall_rep;
    quant::BreakEvenInputs breakeven_in;
    quant::BreakEvenReport breakeven_rep;
    quant::SaasUnitInputs saas_in;
    quant::SaasUnitEconomicsReport saas_rep;
};

struct DerivativesRatesState {
    int active_subtab = 0; // 0=Options & Greeks, 1=IV Smile & SABR, 2=Exotics & Heston, 3=Bond Analytics, 4=Yield Curve (NS/NSS)
    uint64_t synced_pipeline_gen = 0;

    quant::OptionInputs opt_in;
    double spot_slider_anchor = 100.0;
    int binomial_steps = 150;
    double market_option_price = 6.50;
    double smile_skew = -0.18;
    double smile_convexity = 0.35;

    quant::BlackScholesResult bsm;
    quant::BinomialTreeResult binomial;
    quant::ImpliedVolResult iv_solved;
    std::vector<quant::VolSmilePoint> smile;

    // Exotic & stochastic-vol controls/results
    quant::HestonInputs heston_in;
    quant::HestonResult heston_res;
    double sabr_beta = 0.50;
    quant::SabrCalibrationResult sabr_res;
    quant::BarrierInputs barrier_in;
    quant::BarrierResult barrier_res;
    quant::AsianInputs asian_in;
    quant::AsianResult asian_res;

    quant::BondInputs bond_in;
    double bond_market_price = 960.0;
    double solved_bond_ytm = 0.05;
    bool solved_bond_ytm_ok = true;
    quant::BondAnalyticsResult bond_res;

    std::vector<double> curve_tenors = {0.25, 0.5, 1.0, 2.0, 5.0, 10.0, 30.0};
    std::vector<double> curve_yields = {0.043, 0.042, 0.041, 0.0395, 0.041, 0.0435, 0.0465};
    bool curve_from_workbook = false;
    quant::NelsonSiegelResult ns_res;
    quant::SvenssonResult svensson_res;
};

struct SignalsBacktestState {
    int active_subtab = 0; // 0=Backtest & Trade Log, 1=HMM Regimes & Change-Points, 2=Decomp & FFT, 3=Indicators & Anomalies
    uint64_t fitted_pipeline_gen = 0;
    uint64_t attempted_pipeline_gen = 0;
    std::string attempted_series_name;

    int decomp_mode = 0; // 0=STL, 1=Hodrick-Prescott
    double hp_lambda = 1600.0;
    int stl_period = 12;
    int hmm_states = 3;
    double pelt_penalty = 1.5;
    double mad_threshold = 3.5;

    quant::BacktestConfig bt_cfg;

    std::string series_name;
    std::vector<double> x_axis;
    std::vector<double> prices;
    bool has_date_x = false;

    quant::DecompositionResult decomp;
    quant::SpectralPeriodogramResult spectrum;
    quant::HmmRegimeResult hmm;
    quant::ChangePointResult changepoints;
    quant::AnomalyResult anomalies;
    quant::TechnicalIndicatorsResult indicators;
    quant::BacktestResult backtest;
};

struct EconometricsState {
    int active_subtab = 0; // 0=Regression/Panel/GLM, 1=Causal (DiD/RDD/PSM), 2=Macro (VAR/LP/DCC), 3=Survival/Quantile, 4=Console/Script
    uint64_t synced_working_gen = 0;
    std::vector<std::string> synced_schema_cols;

    // 0=Robust OLS, 1=Panel FE (1-Way), 2=Panel FE (2-Way), 3=Panel RE + Hausman,
    // 4=IV 2SLS, 5=IV 2-Step GMM, 6=Logit, 7=Probit, 8=Poisson, 9=NegBin, 10=Quantile Reg, 11=Tobit
    int model_kind = 1;
    quant::VceType vce_type = quant::VceType::HC1;
    bool run_wild_boot = false;
    int wild_boot_reps = 399;

    // Column bindings
    std::string dep_col;
    std::vector<std::string> regressor_cols;
    std::string entity_col;
    std::string time_col;
    std::string cluster2_col;
    std::string endog_col;
    std::string instr_col;

    // Causal bindings
    std::string did_treated_col;
    std::string did_post_col;
    std::string did_reltime_col;
    std::string rdd_running_col;
    double rdd_cutoff = 50.0;
    double rdd_bandwidth = -1.0;

    // Survival & Quantile / Tobit parameters
    std::string surv_duration_col;
    std::string surv_event_col;
    double quantile_tau = 0.50;
    double tobit_lower = 0.0;

    // Macro parameters
    std::vector<std::string> macro_cols;
    int var_lags = 2;
    int var_horizon = 12;
    int var_boot_reps = 100;
    int irf_shock_idx = 0;
    int irf_response_idx = 1;
    int lp_shock_idx = 0;
    int lp_response_idx = 1;
    bool lp_one_sd_shock = true;
    std::string dcc_col_a;
    std::string dcc_col_b;

    // Estimation session & results
    quant::CommandSession session;
    quant::WildBootstrapResult wild_boot;
    std::vector<quant::QuantileProfilePoint> qreg_profile;
    std::string qreg_profile_var;

    // Console & Script UI state
    char command_input[512] = {};
    char spec_title_buf[64] = {};
    std::string console_output;
    char script_editor[8192] = {};
};

struct AppState {
    // Core data
    data::Workbook workbook;
    data::DataTable working_table;
    std::shared_ptr<const data::DataTable> raw_sheet_snapshot;
    std::shared_ptr<const data::DataTable> working_snapshot;
    uint64_t raw_snapshot_wb_gen = 0;
    int raw_snapshot_sheet_idx = -1;
    data::TransformPipelineConfig pipeline_cfg;
    double fitted_boxcox_lambda = 0.5;
    quant::DatasetHealthReport health_report;
    std::vector<size_t> raw_col_missing_counts;
    uint64_t workbook_gen = 0;
    uint64_t pipeline_generation = 0;
    uint64_t working_table_gen = 0;

    // Phase 2: Forecast Lab state
    ForecastLabState forecast;
    uint64_t forecast_job_gen = 0;
    uint64_t vol_job_gen = 0;
    uint64_t mc_job_gen = 0;

    // Phase 3: Risk & Factors + Portfolio & Stat-Arb state
    RiskFactorsState risk;
    uint64_t risk_job_gen = 0;
    PortfolioStatArbState portfolio;
    uint64_t portfolio_job_gen = 0;

    // Phase 4: Corporate Finance, DCF & FP&A state
    CorporateDcfState corporate;
    uint64_t mc_dcf_job_gen = 0;

    // Phase 5: Derivatives & Rates + Signals & Backtest state
    DerivativesRatesState derivatives;
    SignalsBacktestState signals;
    uint64_t signals_job_gen = 0;

    // Econometrics & Research Workbench state
    EconometricsState econ;
    uint64_t econ_job_gen = 0;

    // Navigation & layout
    WorkspaceTab active_tab = WorkspaceTab::DataEtl;
    bool left_panel_open = true;
    bool right_panel_open = true;

    bool auto_compare_on_next_rebuild = false;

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
    void runForecastLeaderboardAsync(bool silent_if_too_short = false);
    void runVolatilitySuiteAsync();
    void runMonteCarloAsync();

    // Phase 3 async runners
    void runRiskAndFactorsAsync();
    void runPortfolioAndStatArbAsync();
    void updateSelectedPairCrossCorr();

    // Phase 4 runners
    void syncCorporateFromWorkbook();
    void recomputeCorporateAndDcf();
    void runMonteCarloDcfAsync();

    // Phase 5 runners
    void syncDerivativesFromWorkbook();
    void recomputeDerivativesAndRates();
    void runSignalsAndBacktestAsync();

    // Econometrics & Research Suite runners
    void syncEconometricsFromWorkbook();
    void runEconometricsModelAsync();
    void runEconometricsCausalAsync();
    void runEconometricsMacroAsync();
    void runEconometricsSurvivalQuantileAsync();
    void executeEconometricsCommand(const std::string& cmd);
    void runEconometricsScript(const std::string& script);

    void exportCsvAsync(const std::string& filepath);
    void exportXlsxAsync(const std::string& filepath);
    void exportStataDtaAsync(const std::string& filepath);
    void exportEsttabAsync(const std::string& format_tag, const std::string& filepath);
    void exportMarkdownAsync(const std::string& filepath);
    void exportHtmlAsync(const std::string& filepath);
    void requestPngSnapshot(const std::string& filepath);

    void setToast(const std::string& msg, bool is_error = false, float duration = 5.0f);
    void tick(float dt);

    const quant::ColumnDescriptiveStats* activeSeriesStats() const noexcept;
    int activeSeriesColumnIndex() const noexcept;

    // Declared last so background worker joins before any state members are destroyed
    quant::WorkerPool worker;
};

// Native file dialogs (Win32 on Windows, fallback path prompt otherwise)
std::string openNativeFileDialog();
std::string saveNativeFileDialog(const char* default_name, const char* filter_label, const char* extension);

} // namespace fiskal::ui
