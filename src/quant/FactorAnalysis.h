#pragma once

#include <limits>
#include <string>
#include <vector>

namespace fiskal::quant {

struct RegressionCoefRow {
    std::string name;
    double beta = 0.0;
    double std_error = 0.0;
    double t_stat = 0.0;
    double p_value = 1.0;
    double ann_return_contrib_pct = 0.0; // beta * ann_factor_return (or ann_alpha for intercept)
    bool significant_5pct = false;
};

struct FactorRegressionReport {
    std::string target_name;
    size_t n_obs = 0;
    double r_squared = 0.0;
    double adj_r_squared = 0.0;
    double f_stat = 0.0;
    double f_pvalue = 1.0;
    double residual_se = 0.0;
    double durbin_watson = 2.0;
    double residual_jb_pvalue = 1.0;

    double total_ann_return_pct = 0.0;
    double alpha_ann_pct = 0.0;
    double explained_ann_return_pct = 0.0;

    std::vector<RegressionCoefRow> coefs; // index 0 = Intercept (Alpha), 1..k = Factors
    std::vector<double> fitted;
    std::vector<double> residuals;
    bool ok = false;
    std::string error;
};

struct CapmRollingReport {
    std::string asset_name;
    std::string benchmark_name;
    int window = 60;

    double alpha_ann = 0.0;
    double beta = 0.0;
    double alpha_tstat = 0.0;
    double beta_tstat = 0.0;
    double r_squared = 0.0;
    double jensen_alpha = 0.0;

    // Rolling series aligned to return indices [window-1 .. n-1]
    std::vector<size_t> rolling_indices;
    std::vector<double> rolling_beta;
    std::vector<double> rolling_alpha_ann;
    std::vector<double> rolling_r2;
    bool ok = false;
    std::string error;
};

FactorRegressionReport runFactorRegression(
    const std::string& target_name,
    const std::vector<double>& target_returns,
    const std::vector<std::string>& factor_names,
    const std::vector<std::vector<double>>& factor_returns,
    double periods_per_year = 252.0,
    double risk_free_annual = 0.04);

CapmRollingReport runCapmAnalysis(
    const std::string& asset_name,
    const std::vector<double>& asset_returns,
    const std::string& benchmark_name,
    const std::vector<double>& benchmark_returns,
    int rolling_window = 60,
    double periods_per_year = 252.0,
    double risk_free_annual = 0.04);

} // namespace fiskal::quant
