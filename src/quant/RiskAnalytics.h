#pragma once

#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace fiskal::quant {

struct DrawdownEpisode {
    size_t peak_idx = 0;
    size_t trough_idx = 0;
    int recovery_idx = -1; // -1 if unrecovered
    std::string peak_date;
    std::string trough_date;
    std::string recovery_date;
    double max_drawdown = 0.0; // negative fraction, e.g. -0.34
    size_t peak_to_trough_periods = 0;
    size_t total_duration_periods = 0;
};

struct PerformanceMetrics {
    size_t n_periods = 0;
    double periods_per_year = 252.0;
    double risk_free_annual = 0.04;

    double total_return = 0.0;
    double cagr = 0.0;
    double ann_volatility = 0.0;
    double downside_deviation = 0.0;
    double max_drawdown = 0.0; // negative

    double sharpe = 0.0;
    double sortino = 0.0;
    double calmar = 0.0;
    double omega = 0.0;
    double treynor = std::numeric_limits<double>::quiet_NaN();
    double information_ratio = std::numeric_limits<double>::quiet_NaN();
    double ulcer_index = 0.0;
    double kelly_fraction = 0.0;
    double upside_capture_pct = std::numeric_limits<double>::quiet_NaN();
    double downside_capture_pct = std::numeric_limits<double>::quiet_NaN();
    double hit_rate_pct = 0.0;
    double profit_factor = 0.0;

    std::vector<double> equity_curve;     // base 1.0
    std::vector<double> benchmark_curve;  // base 1.0 (if benchmark provided)
    std::vector<double> underwater_dd;    // <= 0.0
    std::vector<DrawdownEpisode> top_drawdowns; // up to 5 worst
    bool ok = false;
};

struct VarCvarEstimate {
    double confidence = 0.95; // 0.90, 0.95, 0.99
    double var_loss = 0.0;    // positive loss magnitude (e.g. 0.025 = 2.5% loss)
    double cvar_loss = 0.0;   // positive expected shortfall >= var_loss
};

struct TailRiskMethodRow {
    std::string method_name;
    VarCvarEstimate q90;
    VarCvarEstimate q95;
    VarCvarEstimate q99;
};

struct EvtGpdFit {
    double threshold_u = 0.0;
    double shape_xi = 0.0;
    double scale_beta = 0.0;
    size_t n_exceedances = 0;
    size_t n_total = 0;
    bool converged = false;
};

struct TailRiskReport {
    TailRiskMethodRow historical;
    TailRiskMethodRow parametric;
    TailRiskMethodRow cornish_fisher;
    TailRiskMethodRow monte_carlo;
    TailRiskMethodRow evt_pot;
    EvtGpdFit gpd_fit;

    // Empirical loss distribution + GPD tail overlay for plotting
    std::vector<double> loss_hist_x;
    std::vector<double> loss_hist_density;
    double loss_bin_width = 0.0;
    std::vector<double> gpd_curve_x;
    std::vector<double> gpd_curve_density;
    bool ok = false;
};

struct AssetStressImpact {
    std::string asset_name;
    double weight = 0.0;
    double shock_pct = 0.0;
    double pnl_contribution_pct = 0.0;
};

struct CrisisStressScenario {
    std::string scenario_name;
    std::string period_label;
    std::string description;
    double portfolio_pnl_pct = 0.0;
    double portfolio_pnl_usd_1m = 0.0;
    std::string worst_asset;
    std::string best_hedge;
    std::vector<AssetStressImpact> impacts;
};

// Compute simple returns from levels if needed (returns exact simple returns r_t = P_t/P_{t-1} - 1)
std::vector<double> toSimpleReturns(const std::vector<double>& series, bool* from_levels = nullptr);

PerformanceMetrics computePerformanceTearsheet(
    const std::vector<double>& returns,
    const std::vector<double>& benchmark_returns = {},
    const std::vector<std::string>& date_labels = {},
    double periods_per_year = 252.0,
    double risk_free_annual = 0.04);

TailRiskReport computeTailRiskSuite(const std::vector<double>& returns,
                                    uint64_t mc_seed = 42031);

std::vector<CrisisStressScenario> runHistoricalCrisisReplay(
    const std::vector<std::string>& asset_names,
    const std::vector<double>& weights,
    const std::vector<double>& asset_ann_vols = {});

} // namespace fiskal::quant
