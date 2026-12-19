#pragma once

#include <Eigen/Dense>

#include <limits>
#include <string>
#include <vector>

namespace fiskal::quant {

enum class VolatilityModelKind {
    Ewma = 0,
    Garch11,
    GjrGarch11
};

struct VolatilityConePoint {
    int horizon = 1;
    double forecast_ann_vol = 0.0;
    double hist_p10 = 0.0;
    double hist_p25 = 0.0;
    double hist_p50 = 0.0;
    double hist_p75 = 0.0;
    double hist_p90 = 0.0;
};

struct VolatilityModelResult {
    std::string model_name;
    VolatilityModelKind kind = VolatilityModelKind::Garch11;

    double mu = 0.0;
    double omega = 0.0;
    double alpha = 0.0;
    double beta = 0.0;
    double gamma = 0.0; // GJR leverage asymmetry term
    double lambda = 0.94; // EWMA decay
    double persistence = 0.0;
    double unconditional_ann_vol = 0.0;
    double half_life_periods = std::numeric_limits<double>::quiet_NaN();

    double log_likelihood = std::numeric_limits<double>::quiet_NaN();
    double aic = std::numeric_limits<double>::quiet_NaN();
    double bic = std::numeric_limits<double>::quiet_NaN();

    // Bollerslev-Wooldridge QML / Fisher standard errors from the exact analytic Hessian
    double se_omega = std::numeric_limits<double>::quiet_NaN();
    double se_alpha = std::numeric_limits<double>::quiet_NaN();
    double se_gamma = std::numeric_limits<double>::quiet_NaN();
    double se_beta = std::numeric_limits<double>::quiet_NaN();
    std::string solver_name;
    int solver_iterations = 0;

    // Per-period conditional volatility (same length as return series)
    std::vector<double> cond_vol;
    std::vector<double> cond_ann_vol;
    std::vector<double> abs_returns;

    // Multi-step forward annualized conditional volatility forecast (length = horizon)
    std::vector<double> forecast_vol;
    std::vector<double> forecast_ann_vol;

    // Volatility cones comparing forecast vol against empirical realized vol quantiles
    std::vector<VolatilityConePoint> cones;

    bool converged = false;
    std::string error;
};

// Convert price level series to log returns if series is strictly positive and looks like levels;
// otherwise treat directly as returns.
std::vector<double> prepareReturnSeries(const std::vector<double>& series, bool* converted_from_levels = nullptr);

VolatilityModelResult fitEwmaVolatility(const std::vector<double>& returns,
                                        int horizon,
                                        double lambda = 0.94,
                                        double annualization = 252.0);

VolatilityModelResult fitGarch11(const std::vector<double>& returns,
                                 int horizon,
                                 double annualization = 252.0);

VolatilityModelResult fitGjrGarch11(const std::vector<double>& returns,
                                    int horizon,
                                    double annualization = 252.0);

// Exact Gaussian GARCH(1,1) / GJR-GARCH(1,1) negative log-likelihood, analytic gradient,
// and analytic Hessian with respect to natural parameters:
//   is_gjr == false: theta = [omega, alpha, beta]
//   is_gjr == true:  theta = [omega, alpha, gamma, beta]
double evaluateGarchNllDerivatives(const std::vector<double>& eps,
                                   double h0,
                                   const Eigen::VectorXd& theta,
                                   bool is_gjr,
                                   Eigen::VectorXd* grad_out = nullptr,
                                   Eigen::MatrixXd* hess_out = nullptr,
                                   Eigen::MatrixXd* opg_out = nullptr);

} // namespace fiskal::quant
