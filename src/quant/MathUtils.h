#pragma once

#include <Eigen/Dense>

#include <functional>
#include <vector>

namespace fiskal::quant {

// Standard normal distribution functions
double normalCdf(double z) noexcept;
double normalInvCdf(double p) noexcept;

// Regularized incomplete gamma functions P(a, x) and Q(a, x) = 1 - P(a, x)
double regularizedGammaP(double a, double x) noexcept;
double regularizedGammaQ(double a, double x) noexcept;

// Chi-square survival function P(X >= x) for X ~ chi2(df)
double chiSquareSurvival(double x, double df) noexcept;

// Two-sided normal p-value: 2 * (1 - Phi(|z|))
double twoSidedNormalPValue(double z) noexcept;

struct NelderMeadResult {
    std::vector<double> params;
    double fval = 0.0;
    int iterations = 0;
    bool converged = false;
};

// Derivative-free Nelder-Mead simplex minimizer for MLE / CSS / ETS estimation
NelderMeadResult nelderMeadMinimize(
    const std::function<double(const std::vector<double>&)>& fn,
    const std::vector<double>& initial_params,
    const std::vector<double>& initial_step = {},
    int max_iter = 600,
    double tol = 1e-7);

struct LbfgsbResult {
    Eigen::VectorXd params;
    double fval = 0.0;
    double proj_grad_norm = 0.0;
    int iterations = 0;
    bool converged = false;
};

// Box-constrained Limited-Memory BFGS (L-BFGS-B) with projected Armijo backtracking line search.
// If fn_and_grad computes analytic gradients into `grad_out` (when non-null), uses exact gradients.
LbfgsbResult lbfgsbMinimize(
    const std::function<double(const Eigen::VectorXd&, Eigen::VectorXd*)>& fn_and_grad,
    const Eigen::VectorXd& initial_x,
    const Eigen::VectorXd& lower_bounds = {},
    const Eigen::VectorXd& upper_bounds = {},
    int max_iter = 200,
    double gtol = 1e-7,
    int m_history = 10);

// Convenience L-BFGS-B overload using adaptive central finite-difference gradients
LbfgsbResult lbfgsbMinimize(
    const std::function<double(const Eigen::VectorXd&)>& fn,
    const Eigen::VectorXd& initial_x,
    const Eigen::VectorXd& lower_bounds = {},
    const Eigen::VectorXd& upper_bounds = {},
    int max_iter = 200,
    double gtol = 1e-7,
    int m_history = 10);

struct NewtonResult {
    Eigen::VectorXd params;
    Eigen::MatrixXd hessian;
    double fval = 0.0;
    double proj_grad_norm = 0.0;
    int iterations = 0;
    bool converged = false;
};

// Damped Newton-Raphson with analytic gradient, analytic Hessian, Levenberg-Marquardt
// positive-definite regularization, active-set box bounds, and Armijo line search.
NewtonResult dampedNewtonMinimize(
    const std::function<double(const Eigen::VectorXd&, Eigen::VectorXd*, Eigen::MatrixXd*)>& eval,
    const Eigen::VectorXd& initial_x,
    const Eigen::VectorXd& lower_bounds = {},
    const Eigen::VectorXd& upper_bounds = {},
    int max_iter = 80,
    double gtol = 1e-8);

struct OlsResult {
    Eigen::VectorXd beta;
    Eigen::VectorXd se;
    Eigen::VectorXd t_stats;
    Eigen::VectorXd fitted;
    Eigen::VectorXd residuals;
    double r_squared = 0.0;
    double adj_r_squared = 0.0;
    double sigma2 = 0.0;
    bool ok = false;
};

// Multivariate OLS via Eigen ColPivHouseholderQR
OlsResult solveOls(const Eigen::MatrixXd& X, const Eigen::VectorXd& y);

// Ridge regression: (X^T X + diag(penalties))^{-1} X^T y via Eigen LDLT
Eigen::VectorXd solveRidge(const Eigen::MatrixXd& X,
                           const Eigen::VectorXd& y,
                           const Eigen::VectorXd& penalties);

// Extract contiguous finite values from a column (dropping leading/internal NaNs cleanly)
std::vector<double> extractFiniteSeries(const std::vector<double>& raw);

} // namespace fiskal::quant
