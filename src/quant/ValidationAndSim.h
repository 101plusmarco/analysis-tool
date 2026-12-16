#pragma once

#include "quant/ForecastModels.h"
#include "quant/MlForecasters.h"

#include <atomic>
#include <functional>
#include <limits>
#include <string>
#include <vector>

namespace fiskal::quant {

struct DieboldMarianoResult {
    double statistic = std::numeric_limits<double>::quiet_NaN();
    double p_value = std::numeric_limits<double>::quiet_NaN();
    bool significantly_different_5pct = false;
    bool ok = false;
};

struct ModelLeaderboardEntry {
    std::string model_name;
    ForecastModelKind kind = ForecastModelKind::Sarimax;
    double rmse = std::numeric_limits<double>::quiet_NaN();
    double mae = std::numeric_limits<double>::quiet_NaN();
    double mape_pct = std::numeric_limits<double>::quiet_NaN();
    double smape_pct = std::numeric_limits<double>::quiet_NaN();
    double mase = std::numeric_limits<double>::quiet_NaN();
    double directional_acc_pct = std::numeric_limits<double>::quiet_NaN();
    double pinball_crps = std::numeric_limits<double>::quiet_NaN();
    double coverage_80_pct = std::numeric_limits<double>::quiet_NaN();
    double coverage_95_pct = std::numeric_limits<double>::quiet_NaN();
    double aic = std::numeric_limits<double>::quiet_NaN();
    double bic = std::numeric_limits<double>::quiet_NaN();

    DieboldMarianoResult dm_vs_best;
    double ensemble_weight = 0.0;
    std::vector<double> oos_errors; // squared/raw errors aligned across CV folds
};

struct LeaderboardConfig {
    int forecast_horizon = 20;
    int cv_folds = 3;
    int cv_horizon = 10;
    int seasonal_period = 1;
    SarimaxConfig sarimax_cfg;
    EtsConfig ets_cfg;
    ProphetConfig prophet_cfg;
    KalmanConfig kalman_cfg;
    ElasticNetConfig enet_cfg;
    GbdtConfig gbdt_cfg;
};

struct LeaderboardReport {
    std::vector<ModelLeaderboardEntry> entries; // sorted by ascending RMSE
    std::vector<ForecastResult> full_forecasts; // matched by model_name / kind
    std::string best_model_name;
    int folds_completed = 0;
    bool ok = false;
    std::string error;

    const ForecastResult* findForecast(ForecastModelKind kind) const noexcept;
};

DieboldMarianoResult computeDieboldMariano(const std::vector<double>& errors_model,
                                           const std::vector<double>& errors_benchmark,
                                           int horizon = 1);

LeaderboardReport runWalkForwardLeaderboard(
    const std::vector<double>& y,
    const LeaderboardConfig& cfg,
    const std::vector<double>& timestamps = {},
    const std::vector<std::vector<double>>& exog = {},
    const std::function<void(float)>& progress_cb = nullptr,
    const std::atomic<bool>* cancel_flag = nullptr);

// ============================================================================
// Monte Carlo & What-If Stress Simulator (10,000 paths)
// ============================================================================
enum class MonteCarloProcess {
    Gbm = 0,
    MertonJumpDiffusion,
    StudentT,
    StationaryBlockBootstrap
};

const char* monteCarloProcessLabel(MonteCarloProcess proc) noexcept;

struct MonteCarloConfig {
    MonteCarloProcess process = MonteCarloProcess::Gbm;
    int num_paths = 10000;
    int horizon = 30;
    double periods_per_year = 252.0;

    // Exogenous what-if stress shocks
    double drift_shock_annual = 0.0; // e.g., -0.05 = -5% annual drift / rate shock
    double vol_multiplier = 1.0;     // e.g., 1.5 = 1.5x volatility regime
    double level_shock_pct = 0.0;    // e.g., -0.15 = -15% immediate revenue/price shock
    uint64_t seed = 20260420;
};

struct MonteCarloResult {
    MonteCarloProcess process = MonteCarloProcess::Gbm;
    int num_paths = 0;
    int horizon = 0;
    double start_level = 0.0;
    double shocked_start_level = 0.0;
    bool multiplicative_mode = true;

    // Fan chart bands of length (horizon + 1), index 0 = shocked_start_level
    std::vector<double> mean_path;
    std::vector<double> p05;
    std::vector<double> p10;
    std::vector<double> p25;
    std::vector<double> p50;
    std::vector<double> p75;
    std::vector<double> p90;
    std::vector<double> p95;

    // Representative sample trajectories (up to 15 paths, each length horizon + 1)
    std::vector<std::vector<double>> sample_paths;

    // Terminal distribution summary
    std::vector<double> terminal_bin_centers;
    std::vector<double> terminal_bin_densities;
    std::vector<double> terminal_bin_pct;
    double terminal_bin_width = 0.0;
    double terminal_mean = 0.0;
    double terminal_median = 0.0;
    double prob_gain_pct = 0.0;
    double terminal_var_95 = 0.0;  // 5th percentile loss relative to start_level (%)
    double terminal_cvar_95 = 0.0; // Expected shortfall below 5th percentile (%)

    std::string calibration_summary;
    bool ok = false;
    std::string error;
};

MonteCarloResult runMonteCarloSimulation(
    const std::vector<double>& series,
    const MonteCarloConfig& cfg,
    const std::function<void(float)>& progress_cb = nullptr,
    const std::atomic<bool>* cancel_flag = nullptr);

} // namespace fiskal::quant
