#include "data/SampleDatasets.h"
#include "data/Transforms.h"
#include "quant/FactorAnalysis.h"
#include "quant/PortfolioOpt.h"
#include "quant/RiskAnalytics.h"
#include "quant/StatArb.h"

#include <Eigen/Dense>

#include <cmath>
#include <iostream>
#include <numeric>
#include <random>
#include <vector>

namespace {

int g_failures = 0;

void expect(bool cond, const char* expr, const char* file, int line) {
    if (!cond) {
        std::cerr << "[FAIL] " << file << ":" << line << " -> " << expr << "\n";
        ++g_failures;
    }
}

void expectNear(double actual, double expected, double tol, const char* label, const char* file, int line) {
    if (!std::isfinite(actual) || std::abs(actual - expected) > tol) {
        std::cerr << "[FAIL] " << file << ":" << line << " -> " << label
                  << " expected=" << expected << " actual=" << actual << " tol=" << tol << "\n";
        ++g_failures;
    }
}

#define EXPECT(cond) expect((cond), #cond, __FILE__, __LINE__)
#define EXPECT_NEAR(a, e, tol) expectNear((a), (e), (tol), #a, __FILE__, __LINE__)

void verifyPortfolioWeights(const fiskal::quant::PortfolioSolution& sol,
                            size_t n_assets, double lo, double hi) {
    EXPECT(sol.ok);
    EXPECT(sol.weights.size() == n_assets);
    double sum_w = 0.0;
    double sum_rc = 0.0;
    for (size_t i = 0; i < n_assets; ++i) {
        EXPECT(std::isfinite(sol.weights[i]));
        EXPECT(sol.weights[i] >= lo - 1e-6 && sol.weights[i] <= hi + 1e-6);
        sum_w += sol.weights[i];
        sum_rc += sol.risk_contributions[i];
    }
    EXPECT_NEAR(sum_w, 1.0, 1e-6);
    EXPECT_NEAR(sum_rc, 1.0, 1e-5);
    EXPECT(std::isfinite(sol.volatility) && sol.volatility > 0.0);
    EXPECT(std::isfinite(sol.sharpe));
}

void testRiskTearsheetEvtAndStress() {
    using namespace fiskal::quant;

    // 1. Exact deterministic drawdown sequence:
    // Wealth: 1.0 -> 1.10 -> 0.88 (-20% DD) -> 1.10 (recovered) -> 1.21
    const std::vector<double> rets = {0.10, -0.20, 0.25, 0.10, 0.05, -0.05, 0.08};
    const auto pm = computePerformanceTearsheet(rets, {}, {}, 12.0, 0.02);
    EXPECT(pm.ok);
    EXPECT_NEAR(pm.max_drawdown, -0.20, 1e-9);
    EXPECT(!pm.top_drawdowns.empty());
    EXPECT_NEAR(pm.top_drawdowns[0].max_drawdown, -0.20, 1e-9);
    EXPECT(pm.top_drawdowns[0].recovery_idx == 2);
    EXPECT(pm.hit_rate_pct > 50.0 && pm.profit_factor > 1.0);

    // 2. Heavy-tailed Student-t(df=4) sample for all 5 VaR/CVaR engines including EVT-POT GPD
    std::mt19937_64 rng(33001);
    std::student_t_distribution<double> td(4.0);
    std::vector<double> fat_rets(1500);
    for (double& r : fat_rets) r = 0.0003 + 0.011 * td(rng);

    const auto tr = computeTailRiskSuite(fat_rets);
    EXPECT(tr.ok);
    EXPECT(tr.gpd_fit.converged);

    for (const auto* row : {&tr.historical, &tr.parametric, &tr.cornish_fisher, &tr.monte_carlo, &tr.evt_pot}) {
        EXPECT(row->q90.var_loss <= row->q95.var_loss + 1e-9);
        EXPECT(row->q95.var_loss <= row->q99.var_loss + 1e-9);
        EXPECT(row->q90.cvar_loss >= row->q90.var_loss - 1e-9);
        EXPECT(row->q95.cvar_loss >= row->q95.var_loss - 1e-9);
        EXPECT(row->q99.cvar_loss >= row->q99.var_loss - 1e-9);
    }
    // EVT tail captures fat-tail 99% CVaR strictly higher than Gaussian parametric
    EXPECT(tr.evt_pot.q99.cvar_loss > tr.parametric.q99.cvar_loss);

    // 3. Historical Crisis Stress Replay
    const std::vector<std::string> names = {"SPY_Equity", "TLT_Treasury", "GLD_Gold"};
    const std::vector<double> w = {0.60, 0.30, 0.10};
    const auto crises = runHistoricalCrisisReplay(names, w);
    EXPECT(crises.size() == 3);
    // 2008 GFC: 0.6*(-48) + 0.3*(+22) + 0.1*(+5) = -28.8 + 6.6 + 0.5 = -21.7%
    EXPECT_NEAR(crises[0].portfolio_pnl_pct, -21.7, 1e-6);
    EXPECT(crises[0].best_hedge == "TLT_Treasury");
    // 2022 Rate shock: both SPY and TLT down
    EXPECT(crises[2].portfolio_pnl_pct < -20.0);
}

void testFactorOlsAndRollingCapm() {
    using namespace fiskal::quant;
    std::mt19937_64 rng(88123);
    std::normal_distribution<double> nd(0.0, 0.01);

    constexpr size_t N = 300;
    std::vector<double> f1(N), f2(N), tgt(N);
    const double rf_per = 0.04 / 252.0;
    const double true_alpha = 0.0002;
    for (size_t i = 0; i < N; ++i) {
        f1[i] = 0.0004 + nd(rng);
        f2[i] = 0.0001 + 0.8 * nd(rng);
        tgt[i] = rf_per + true_alpha + 1.25 * f1[i] - 0.55 * f2[i] + 0.15 * nd(rng);
    }

    const auto reg = runFactorRegression("Asset", tgt, {"MKT", "SMB"}, {f1, f2}, 252.0, 0.04);
    EXPECT(reg.ok);
    EXPECT_NEAR(reg.coefs[1].beta, 1.25, 0.05);
    EXPECT_NEAR(reg.coefs[2].beta, -0.55, 0.05);
    EXPECT(reg.r_squared > 0.90);
    EXPECT(reg.coefs[1].significant_5pct && reg.coefs[2].significant_5pct);

    // CAPM rolling analysis
    std::vector<double> mkt_only(N), capm_asset(N);
    for (size_t i = 0; i < N; ++i) {
        mkt_only[i] = rf_per + f1[i];
        capm_asset[i] = rf_per + 0.0001 + 1.30 * f1[i] + 0.2 * nd(rng);
    }
    const auto capm = runCapmAnalysis("Asset", capm_asset, "MKT", mkt_only, 60, 252.0, 0.04);
    EXPECT(capm.ok);
    EXPECT_NEAR(capm.beta, 1.30, 0.06);
    EXPECT(capm.rolling_beta.size() == N - 60 + 1);
}

void testPortfolioOptimizersAndCovariance() {
    using namespace fiskal::data;
    using namespace fiskal::quant;

    Workbook wb = createSampleDataset(SampleDatasetId::MultiAssetBasket);
    DataTable clean = applyImputation(*wb.activeSheet(), ImputationMethod::Linear);

    const size_t nrows = clean.rowCount();
    const std::vector<int> cols = {1, 2, 3, 4, 5}; // SPY, QQQ, TLT, GLD, BTC
    const size_t N = cols.size();
    std::vector<std::string> names;
    for (int ci : cols) names.push_back(clean.columns[static_cast<size_t>(ci)].name);

    Eigen::MatrixXd R(static_cast<Eigen::Index>(nrows - 1), static_cast<Eigen::Index>(N));
    for (size_t t = 1; t < nrows; ++t) {
        for (size_t c = 0; c < N; ++c) {
            const auto& v = clean.columns[static_cast<size_t>(cols[c])].numeric_values;
            R(static_cast<Eigen::Index>(t - 1), static_cast<Eigen::Index>(c)) = (v[t] - v[t - 1]) / v[t - 1];
        }
    }

    // Verify all 4 covariance estimators
    for (auto cm : {CovarianceMethod::Sample, CovarianceMethod::LedoitWolf,
                    CovarianceMethod::Ewma, CovarianceMethod::RmtMarchenkoPastur}) {
        auto cov = estimateCovariance(R, cm, 252.0);
        EXPECT(cov.ok);
        EXPECT((cov.cov_annual - cov.cov_annual.transpose()).norm() < 1e-10);
        for (Eigen::Index i = 0; i < static_cast<Eigen::Index>(N); ++i) {
            EXPECT_NEAR(cov.corr(i, i), 1.0, 1e-9);
        }
    }

    // Run full portfolio suite with box constraints [0.05, 0.60]
    PortfolioConstraints c;
    c.min_weight = 0.05;
    c.max_weight = 0.60;
    c.risk_free_annual = 0.04;
    c.target_return = 0.12;

    std::vector<BlackLittermanView> views = {{3, -1, 0.22, 0.80}}; // Bullish Gold view
    const auto suite = runFullPortfolioSuite(names, R, CovarianceMethod::LedoitWolf, c, views, 252.0);
    EXPECT(suite.ok);

    verifyPortfolioWeights(suite.min_variance, N, 0.05, 0.60);
    verifyPortfolioWeights(suite.max_sharpe, N, 0.05, 0.60);
    verifyPortfolioWeights(suite.target_return_port, N, 0.05, 0.60);
    verifyPortfolioWeights(suite.black_litterman, N, 0.05, 0.60);
    verifyPortfolioWeights(suite.risk_parity, N, 0.05, 0.60);
    verifyPortfolioWeights(suite.hrp, N, 0.05, 0.60);
    verifyPortfolioWeights(suite.min_cvar, N, 0.05, 0.60);

    // Core dominance identities
    EXPECT(suite.min_variance.volatility <= suite.max_sharpe.volatility + 1e-5);
    EXPECT(suite.max_sharpe.sharpe >= suite.min_variance.sharpe - 1e-4);
    EXPECT(suite.frontier.size() == 25);

    // Unconstrained Risk Parity (ERC) must match exact equal risk contribution 1/N
    PortfolioConstraints unc;
    unc.min_weight = 0.0;
    unc.max_weight = 1.0;
    const auto erc_exact = optimizeRiskParityErc(suite.cov.cov_annual, suite.cov.ann_mean, R, unc);
    verifyPortfolioWeights(erc_exact, N, 0.0, 1.0);
    for (double rc : erc_exact.risk_contributions) {
        EXPECT_NEAR(rc, 1.0 / static_cast<double>(N), 1e-4);
    }

    // Black-Litterman bullish view on Gold (idx 3) increases its posterior return vs equilibrium
    EXPECT(suite.bl_posterior_returns(3) > suite.bl_equilibrium_returns(3));

    // PCA trace identity: eigenvalues sum to N, cumulative variance ends at 100%
    EXPECT(suite.pca.ok);
    double eig_sum = 0.0;
    for (double e : suite.pca.eigenvalues) eig_sum += e;
    EXPECT_NEAR(eig_sum, static_cast<double>(N), 1e-6);
    EXPECT_NEAR(suite.pca.cumulative_var_pct.back(), 100.0, 1e-4);
}

void testStatArbCointegrationAndGranger() {
    using namespace fiskal::quant;
    std::mt19937_64 rng(60606);
    std::normal_distribution<double> nd(0.0, 1.0);

    // 1. Synthetic cointegrated pair: Y_t = 5.0 + 2.0 * X_t + s_t, s_t = 0.80 * s_{t-1} + eps
    // True half-life = -ln(2) / (0.80 - 1.0) ~ 3.47 periods (discrete OU)
    constexpr size_t N = 400;
    std::vector<double> px(N, 100.0), py(N, 205.0);
    double s = 0.0;
    for (size_t i = 1; i < N; ++i) {
        px[i] = px[i - 1] + 1.2 * nd(rng);
        s = 0.80 * s + 0.8 * nd(rng);
        py[i] = 5.0 + 2.0 * px[i] + s;
    }

    const auto coint = runEngleGrangerCointegration("Y", py, "X", px, 2);
    EXPECT(coint.ok);
    EXPECT_NEAR(coint.hedge_ratio_beta, 2.0, 0.08);
    EXPECT(coint.cointegrated_5pct && coint.eg_pvalue < 0.01);
    EXPECT(std::isfinite(coint.ou_half_life) && coint.ou_half_life > 1.5 && coint.ou_half_life < 8.0);

    // 2. Causal lead-lag test: Y_t = 0.65 * X_{t-2} + noise -> X Granger-causes Y at lag 2, peak xcorr lag = +2
    std::vector<double> x(N), y(N);
    for (size_t i = 0; i < N; ++i) x[i] = nd(rng);
    for (size_t i = 0; i < N; ++i) {
        y[i] = (i >= 2 ? 0.65 * x[i - 2] : 0.0) + 0.5 * nd(rng);
    }

    const auto g_xy = runGrangerCausality("X", x, "Y", y, 3);
    const auto g_yx = runGrangerCausality("Y", y, "X", x, 3);
    EXPECT(g_xy.ok && g_xy.causes_5pct && g_xy.p_value < 0.001);
    EXPECT(g_yx.ok && !g_yx.causes_5pct);

    const auto xc = computeCrossCorrelation("X", x, "Y", y, 10);
    EXPECT(xc.ok);
    EXPECT(xc.peak_lag == 2);
    EXPECT(xc.peak_corr > 0.55);
}

} // namespace

int main() {
    testRiskTearsheetEvtAndStress();
    testFactorOlsAndRollingCapm();
    testPortfolioOptimizersAndCovariance();
    testStatArbCointegrationAndGranger();

    if (g_failures == 0) {
        std::cout << "[PASS] All Fiskal's Analysis Tool Phase 3 risk, portfolio & stat-arb tests passed.\n";
        return 0;
    }
    std::cerr << "[FAIL] " << g_failures << " Phase 3 assertion(s) failed.\n";
    return 1;
}
