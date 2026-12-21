#pragma once

#include <Eigen/Dense>

#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace fiskal::quant {

struct IrfSeries {
    int shock_idx = 0;
    int response_idx = 0;
    std::vector<double> point;
    std::vector<double> lo90;
    std::vector<double> hi90;
};

struct VarResult {
    std::vector<std::string> var_names;
    int lags = 2;
    int horizon = 12;
    size_t n_obs = 0;

    Eigen::VectorXd intercept;
    std::vector<Eigen::MatrixXd> A; // p matrices, each K x K
    Eigen::MatrixXd sigma_u;        // K x K residual covariance
    Eigen::MatrixXd cholesky_P;     // K x K lower triangular Cholesky factor

    double max_companion_modulus = 0.0;
    bool is_stable = false;
    double log_likelihood = std::numeric_limits<double>::quiet_NaN();
    double aic = std::numeric_limits<double>::quiet_NaN();
    double bic = std::numeric_limits<double>::quiet_NaN();
    double hqic = std::numeric_limits<double>::quiet_NaN();
    std::vector<double> eq_r_squared;

    // Indexed as shock_idx * K + response_idx; length H+1 (horizons 0..H)
    std::vector<IrfSeries> irfs;

    // fevd[h](response, shock) in [0, 1], rows sum to 1 for h = 0..H
    std::vector<Eigen::MatrixXd> fevd;

    bool ok = false;
    std::string error;

    const IrfSeries* findIrf(int shock_idx, int response_idx) const noexcept {
        const int K = static_cast<int>(var_names.size());
        if (shock_idx < 0 || shock_idx >= K || response_idx < 0 || response_idx >= K) return nullptr;
        const size_t idx = static_cast<size_t>(shock_idx * K + response_idx);
        return (idx < irfs.size()) ? &irfs[idx] : nullptr;
    }
};

struct JohansenRow {
    int rank_r = 0;
    double eigenvalue = 0.0;
    double trace_stat = 0.0;
    double trace_crit_5pct = 0.0;
    double max_eig_stat = 0.0;
    double max_eig_crit_5pct = 0.0;
    bool trace_reject = false;
    bool max_eig_reject = false;
};

struct JohansenResult {
    std::vector<std::string> var_names;
    int lags = 2;
    size_t n_obs = 0;
    int estimated_rank_trace = 0;
    int estimated_rank_maxeig = 0;
    std::vector<JohansenRow> rows;
    Eigen::MatrixXd coint_vectors; // columns are eigenvectors
    bool ok = false;
    std::string error;
};

struct LocalProjectionResult {
    std::string shock_var;
    std::string response_var;
    int max_horizon = 12;
    int lags = 2;
    bool one_sd_shock = true;
    double shock_scale = 1.0;

    std::vector<double> horizons;
    std::vector<double> beta;
    std::vector<double> se;
    std::vector<double> lo90;
    std::vector<double> hi90;
    std::vector<double> lo95;
    std::vector<double> hi95;

    bool ok = false;
    std::string error;
};

struct DccGarchResult {
    std::string asset_a;
    std::string asset_b;
    double dcc_a = 0.0;
    double dcc_b = 0.0;
    double persistence = 0.0;
    double unconditional_corr = 0.0;
    double log_likelihood = std::numeric_limits<double>::quiet_NaN();

    std::vector<double> vol_a;
    std::vector<double> vol_b;
    std::vector<double> dynamic_corr;

    bool converged = false;
    bool ok = false;
    std::string error;
};

// Multivariate VAR(p) with companion stability check, Cholesky orthogonalized IRF,
// multi-core residual bootstrap 90% confidence bands, and FEVD.
VarResult fitVarModel(const Eigen::MatrixXd& Y,
                      const std::vector<std::string>& var_names,
                      int lags = 2,
                      int horizon = 12,
                      int bootstrap_reps = 200,
                      uint64_t seed = 20261221ULL);

// Johansen (1991/1995) Reduced-Rank VECM Cointegration Test (unrestricted constant, Case 3)
// with Trace and Max-Eigenvalue statistics vs Osterwald-Lenum (1992) 5% critical values.
JohansenResult runJohansenTest(const Eigen::MatrixXd& Y,
                               const std::vector<std::string>& var_names,
                               int lags = 2);

// Jorda (2005) Local Projections with Newey-West HAC 90% and 95% confidence bands.
// When one_sd_shock is true, scales point responses and HAC bounds by 1 SD of the
// residualized shock innovation (projected onto the same LP lags/controls), matching
// VAR(p) 1-SD innovation IRFs while preserving exact t-stats / p-values.
LocalProjectionResult fitLocalProjections(const std::vector<double>& response_y,
                                          const std::vector<double>& shock_x,
                                          const Eigen::MatrixXd& extra_controls,
                                          const std::string& response_name,
                                          const std::string& shock_name,
                                          int max_horizon = 12,
                                          int lags = 2,
                                          bool one_sd_shock = true);

// Engle (2002) two-step Dynamic Conditional Correlation GARCH(1,1) for an asset pair.
DccGarchResult fitDccGarch(const std::vector<double>& series_a,
                           const std::vector<double>& series_b,
                           const std::string& name_a,
                           const std::string& name_b);

} // namespace fiskal::quant
