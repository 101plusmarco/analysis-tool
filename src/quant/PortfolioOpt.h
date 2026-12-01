#pragma once

#include <Eigen/Dense>

#include <string>
#include <vector>

namespace fiskal::quant {

enum class CovarianceMethod {
    Sample = 0,
    LedoitWolf,
    Ewma,
    RmtMarchenkoPastur
};

const char* covarianceMethodLabel(CovarianceMethod m) noexcept;

struct CovarianceEstimate {
    CovarianceMethod method = CovarianceMethod::LedoitWolf;
    Eigen::MatrixXd cov_annual;      // N x N annualized covariance
    Eigen::MatrixXd corr;            // N x N correlation matrix
    Eigen::VectorXd ann_mean;        // N annualized expected returns
    Eigen::VectorXd ann_vol;         // N annualized volatilities
    double lw_shrinkage = 0.0;       // Ledoit-Wolf delta*
    double rmt_lambda_plus = 0.0;    // Marchenko-Pastur upper noise edge
    std::vector<double> raw_eigs;    // descending correlation eigenvalues
    std::vector<double> clean_eigs;  // denoised eigenvalues
    bool ok = false;
};

struct PortfolioConstraints {
    double min_weight = 0.0;
    double max_weight = 1.0;
    double risk_free_annual = 0.04;
    double target_return = 0.10;
    double cvar_confidence = 0.95;
};

struct BlackLittermanView {
    int asset_idx = 0;
    int relative_asset_idx = -1; // -1 = absolute view, >=0 = asset_idx outperforms relative_asset_idx by expected_return
    double expected_return = 0.10; // annual
    double confidence = 0.65;      // (0.05 .. 0.95)
};

struct PortfolioSolution {
    std::string strategy_name;
    std::vector<double> weights;            // sums to 1.0
    std::vector<double> risk_contributions; // fraction of total variance (sums to 1.0)
    double expected_return = 0.0;           // annualized
    double volatility = 0.0;                // annualized
    double sharpe = 0.0;
    double cvar_95_period = 0.0;            // empirical 95% period CVaR
    double effective_n = 1.0;               // 1 / sum(w_i^2)
    bool ok = false;
};

struct FrontierPoint {
    double expected_return = 0.0;
    double volatility = 0.0;
    double sharpe = 0.0;
    std::vector<double> weights;
};

struct PcaReport {
    std::vector<double> eigenvalues;
    std::vector<double> explained_var_pct;
    std::vector<double> cumulative_var_pct;
    Eigen::MatrixXd loadings;       // N assets x N components
    std::vector<int> hrp_order;     // clustered asset seriation order
    bool ok = false;
};

struct PortfolioOptimizationSuite {
    std::vector<std::string> asset_names;
    CovarianceEstimate cov;
    std::vector<FrontierPoint> frontier;

    PortfolioSolution min_variance;
    PortfolioSolution max_sharpe;
    PortfolioSolution target_return_port;
    PortfolioSolution black_litterman;
    PortfolioSolution risk_parity;
    PortfolioSolution hrp;
    PortfolioSolution min_cvar;

    Eigen::VectorXd bl_equilibrium_returns;
    Eigen::VectorXd bl_posterior_returns;

    PcaReport pca;
    bool ok = false;
    std::string error;
};

// Exact Euclidean projection onto box-constrained simplex {sum(w)=1, lo <= w_i <= hi}
Eigen::VectorXd projectOntoBoxSimplex(const Eigen::VectorXd& v, double lo, double hi);

// Estimate annualized covariance matrix & mean returns from T x N simple return matrix
CovarianceEstimate estimateCovariance(const Eigen::MatrixXd& returns_T_x_N,
                                      CovarianceMethod method,
                                      double periods_per_year = 252.0,
                                      double ewma_lambda = 0.94);

PortfolioSolution optimizeMinVariance(const Eigen::MatrixXd& cov,
                                      const Eigen::VectorXd& mu,
                                      const Eigen::MatrixXd& returns_T_x_N,
                                      const PortfolioConstraints& c);

PortfolioSolution optimizeMaxSharpe(const Eigen::MatrixXd& cov,
                                    const Eigen::VectorXd& mu,
                                    const Eigen::MatrixXd& returns_T_x_N,
                                    const PortfolioConstraints& c);

PortfolioSolution optimizeTargetReturn(const Eigen::MatrixXd& cov,
                                       const Eigen::VectorXd& mu,
                                       const Eigen::MatrixXd& returns_T_x_N,
                                       const PortfolioConstraints& c);

PortfolioSolution optimizeBlackLitterman(const Eigen::MatrixXd& cov,
                                         const Eigen::MatrixXd& returns_T_x_N,
                                         const std::vector<BlackLittermanView>& views,
                                         const PortfolioConstraints& c,
                                         double risk_aversion_delta = 2.5,
                                         double tau = 0.05,
                                         Eigen::VectorXd* eq_returns_out = nullptr,
                                         Eigen::VectorXd* post_returns_out = nullptr);

PortfolioSolution optimizeRiskParityErc(const Eigen::MatrixXd& cov,
                                        const Eigen::VectorXd& mu,
                                        const Eigen::MatrixXd& returns_T_x_N,
                                        const PortfolioConstraints& c);

PortfolioSolution optimizeHrp(const Eigen::MatrixXd& cov,
                              const Eigen::MatrixXd& corr,
                              const Eigen::VectorXd& mu,
                              const Eigen::MatrixXd& returns_T_x_N,
                              const PortfolioConstraints& c,
                              std::vector<int>* leaf_order_out = nullptr);

PortfolioSolution optimizeMinCvar(const Eigen::MatrixXd& cov,
                                  const Eigen::VectorXd& mu,
                                  const Eigen::MatrixXd& returns_T_x_N,
                                  const PortfolioConstraints& c);

PcaReport computePcaAndClustering(const Eigen::MatrixXd& corr, const std::vector<int>& hrp_order);

PortfolioOptimizationSuite runFullPortfolioSuite(
    const std::vector<std::string>& asset_names,
    const Eigen::MatrixXd& returns_T_x_N,
    CovarianceMethod cov_method,
    const PortfolioConstraints& constraints,
    const std::vector<BlackLittermanView>& bl_views = {},
    double periods_per_year = 252.0);

} // namespace fiskal::quant
