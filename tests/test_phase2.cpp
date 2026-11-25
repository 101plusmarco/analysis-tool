#include "data/SampleDatasets.h"
#include "data/Transforms.h"
#include "quant/Econometrics.h"
#include "quant/ForecastModels.h"
#include "quant/MathUtils.h"
#include "quant/MlForecasters.h"
#include "quant/ValidationAndSim.h"
#include "quant/VolatilityModels.h"

#include <Eigen/Dense>

#include <cmath>
#include <iostream>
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

void verifyForecastShapeAndOrder(const fiskal::quant::ForecastResult& fc, int horizon) {
    EXPECT(fc.converged);
    EXPECT(static_cast<int>(fc.point_forecast.size()) == horizon);
    EXPECT(static_cast<int>(fc.lower_80.size()) == horizon);
    EXPECT(static_cast<int>(fc.upper_80.size()) == horizon);
    EXPECT(static_cast<int>(fc.lower_95.size()) == horizon);
    EXPECT(static_cast<int>(fc.upper_95.size()) == horizon);
    for (int h = 0; h < horizon; ++h) {
        const size_t i = static_cast<size_t>(h);
        EXPECT(std::isfinite(fc.point_forecast[i]));
        EXPECT(std::isfinite(fc.lower_95[i]) && std::isfinite(fc.upper_95[i]));
        EXPECT(fc.lower_95[i] <= fc.lower_80[i] + 1e-9);
        EXPECT(fc.lower_80[i] <= fc.point_forecast[i] + 1e-9);
        EXPECT(fc.point_forecast[i] <= fc.upper_80[i] + 1e-9);
        EXPECT(fc.upper_80[i] <= fc.upper_95[i] + 1e-9);
    }
}

void testMathUtilsAndOls() {
    using namespace fiskal::quant;

    // Normal CDF & Acklam inverse CDF round-trip
    for (double z : {-2.5, -1.96, -0.5, 0.0, 0.75, 1.96, 2.8}) {
        EXPECT_NEAR(normalInvCdf(normalCdf(z)), z, 1e-7);
    }

    // Chi-square(df=2) exact survival function exp(-x / 2)
    for (double x : {0.5, 2.0, 5.991, 12.4}) {
        EXPECT_NEAR(chiSquareSurvival(x, 2.0), std::exp(-0.5 * x), 1e-9);
    }

    // Exact closed-form multivariate OLS: y = 2.5 + 1.8*x1 - 0.7*x2
    Eigen::MatrixXd X(50, 3);
    Eigen::VectorXd y(50);
    for (int i = 0; i < 50; ++i) {
        const double x1 = static_cast<double>(i) * 0.2;
        const double x2 = std::sin(static_cast<double>(i) * 0.5);
        X(i, 0) = 1.0;
        X(i, 1) = x1;
        X(i, 2) = x2;
        y(i) = 2.5 + 1.8 * x1 - 0.7 * x2;
    }
    const auto ols = solveOls(X, y);
    EXPECT(ols.ok);
    EXPECT_NEAR(ols.beta(0), 2.5, 1e-9);
    EXPECT_NEAR(ols.beta(1), 1.8, 1e-9);
    EXPECT_NEAR(ols.beta(2), -0.7, 1e-9);
    EXPECT_NEAR(ols.r_squared, 1.0, 1e-9);

    // Nelder-Mead on 2D Rosenbrock function -> global min at (1, 1)
    auto nm = nelderMeadMinimize(
        [](const std::vector<double>& p) {
            const double a = 1.0 - p[0];
            const double b = p[1] - p[0] * p[0];
            return a * a + 100.0 * b * b;
        },
        {-1.2, 1.0}, {0.3, 0.3}, 1200, 1e-9);
    EXPECT(nm.converged);
    EXPECT_NEAR(nm.params[0], 1.0, 1e-3);
    EXPECT_NEAR(nm.params[1], 1.0, 1e-3);
}

void testEconometricsDiagnostics() {
    using namespace fiskal::quant;
    std::mt19937_64 rng(70701);
    std::normal_distribution<double> nd(0.0, 1.0);

    // 1. Stationary white noise
    std::vector<double> wn(350);
    for (double& v : wn) v = nd(rng);
    auto adf_wn = runAdfTest(wn, false);
    auto kpss_wn = runKpssTest(wn, false);
    EXPECT(adf_wn.ok && adf_wn.stationary_5pct);
    EXPECT(kpss_wn.ok && kpss_wn.stationary_5pct);

    // 2. Non-stationary random walk
    std::vector<double> rw(350, 100.0);
    for (size_t i = 1; i < rw.size(); ++i) rw[i] = rw[i - 1] + nd(rng);
    auto adf_rw = runAdfTest(rw, false);
    auto kpss_rw = runKpssTest(rw, false);
    EXPECT(adf_rw.ok && !adf_rw.stationary_5pct);
    EXPECT(kpss_rw.ok && !kpss_rw.stationary_5pct);

    // 3. Synthetic AR(1) phi = 0.75 -> ACF[1] ~ 0.75, PACF[1] ~ 0.75, PACF[2] ~ 0
    std::vector<double> ar1(500, 0.0);
    for (size_t i = 1; i < ar1.size(); ++i) ar1[i] = 0.75 * ar1[i - 1] + nd(rng);
    auto acf = computeAcf(ar1, 10);
    auto pacf = computePacf(ar1, 10);
    EXPECT_NEAR(acf[1], 0.75, 0.10);
    EXPECT_NEAR(pacf[1], 0.75, 0.10);
    EXPECT_NEAR(pacf[2], 0.0, 0.12);

    auto lb = runLjungBoxTest(ar1, 10);
    EXPECT(lb.ok && lb.autocorrelation_detected && lb.p_value < 0.001);
    EXPECT(computeDurbinWatson(ar1) < 1.0);
}

void testArimaParameterRecoveryAndForecasters() {
    using namespace fiskal::quant;
    std::mt19937_64 rng(99123);
    std::normal_distribution<double> nd(0.0, 1.0);

    // 1. Synthetic AR(1): y_t = 2.0 + 0.75 * y_{t-1} + eps_t -> mean = 8.0
    std::vector<double> ar1(400, 8.0);
    for (size_t i = 1; i < ar1.size(); ++i) {
        ar1[i] = 2.0 + 0.75 * ar1[i - 1] + nd(rng);
    }
    SarimaxConfig sc;
    sc.auto_order = false;
    sc.p = 1;
    sc.d = 0;
    sc.q = 0;
    auto ar_fit = fitSarimax(ar1, 12, sc);
    verifyForecastShapeAndOrder(ar_fit, 12);
    EXPECT(ar_fit.ar_coefs.size() == 1);
    EXPECT_NEAR(ar_fit.ar_coefs[0], 0.75, 0.10);
    EXPECT_NEAR(ar_fit.sigma2, 1.0, 0.25);

    // 2. Synthetic trend + seasonal series (m=12) for ETS, Theta, Prophet, Kalman+RTS, ElasticNet, GBDT
    constexpr size_t N = 96;
    std::vector<double> trend_seas(N);
    std::vector<double> true_latent(N);
    for (size_t i = 0; i < N; ++i) {
        const double t = static_cast<double>(i);
        const double latent = 100.0 + 1.8 * t + 14.0 * std::sin(2.0 * 3.141592653589793 * t / 12.0);
        true_latent[i] = latent;
        trend_seas[i] = latent + 3.0 * nd(rng);
    }

    EtsConfig ec;
    ec.seasonal_period = 12;
    auto ets_fit = fitAutoEts(trend_seas, 12, ec);
    verifyForecastShapeAndOrder(ets_fit, 12);

    auto theta_fit = fitTheta(trend_seas, 12, 12);
    verifyForecastShapeAndOrder(theta_fit, 12);

    ProphetConfig pc;
    pc.seasonal_period = 12;
    auto prophet_fit = fitProphetAdditive(trend_seas, 12, pc);
    verifyForecastShapeAndOrder(prophet_fit, 12);
    // Prophet should forecast continued upward trend cleanly
    EXPECT(prophet_fit.point_forecast.back() > trend_seas.back());

    KalmanConfig kc;
    kc.seasonal_period = 12;
    auto kal_fit = fitKalmanStateSpace(trend_seas, 12, kc);
    verifyForecastShapeAndOrder(kal_fit, 12);
    EXPECT(kal_fit.smoothed_state.size() == N);
    // RTS smoother should reduce MSE against true latent signal compared to raw noisy observations
    double raw_mse = 0.0, smooth_mse = 0.0;
    for (size_t i = 6; i < N; ++i) {
        raw_mse += std::pow(trend_seas[i] - true_latent[i], 2.0);
        smooth_mse += std::pow(kal_fit.smoothed_state[i] - true_latent[i], 2.0);
    }
    EXPECT(smooth_mse < raw_mse);

    ElasticNetConfig enc;
    enc.num_lags = 6;
    enc.l1_ratio = 0.5;
    auto en_fit = fitRegularizedLinear(trend_seas, 12, enc);
    verifyForecastShapeAndOrder(en_fit, 12);

    GbdtConfig gc;
    gc.num_lags = 6;
    gc.n_estimators = 45;
    auto gb_fit = fitNativeGbdt(trend_seas, 12, gc);
    verifyForecastShapeAndOrder(gb_fit, 12);
}

void testVolatilityModelsAndArchEffects() {
    using namespace fiskal::quant;
    std::mt19937_64 rng(51515);
    std::normal_distribution<double> nd(0.0, 1.0);

    // Synthetic GJR-GARCH(1,1) returns with strong leverage asymmetry gamma = 0.14
    constexpr size_t N = 900;
    std::vector<double> rets(N, 0.0);
    double h2 = 0.00015;
    const double omega = 0.000008;
    const double alpha = 0.04;
    const double gamma = 0.14;
    const double beta = 0.82;
    for (size_t t = 0; t < N; ++t) {
        if (t > 0) {
            const double e = rets[t - 1];
            const double ind = (e < 0.0) ? 1.0 : 0.0;
            h2 = omega + (alpha + gamma * ind) * e * e + beta * h2;
        }
        rets[t] = std::sqrt(h2) * nd(rng);
    }

    auto arch = runArchLmTest(rets, 5);
    EXPECT(arch.ok && arch.arch_effects_detected && arch.p_value < 0.01);

    auto ewma = fitEwmaVolatility(rets, 21, 0.94, 252.0);
    EXPECT(ewma.converged && ewma.forecast_ann_vol.size() == 21);
    EXPECT(!ewma.cones.empty());

    auto garch = fitGarch11(rets, 21, 252.0);
    EXPECT(garch.converged);
    EXPECT(garch.persistence > 0.5 && garch.persistence < 0.999);
    EXPECT(std::isfinite(garch.unconditional_ann_vol) && garch.unconditional_ann_vol > 0.05);

    auto gjr = fitGjrGarch11(rets, 21, 252.0);
    EXPECT(gjr.converged);
    EXPECT(gjr.gamma > 0.03); // Recovers genuine leverage asymmetry
    EXPECT(gjr.persistence < 0.999);
}

void testWalkForwardLeaderboardAndMonteCarlo() {
    using namespace fiskal::data;
    using namespace fiskal::quant;

    // Run full Walk-Forward Leaderboard on SaaS Revenue built-in dataset
    Workbook wb = createSampleDataset(SampleDatasetId::SaasRevenueSeasonality);
    DataTable clean = applyImputation(*wb.activeSheet(), ImputationMethod::CubicSpline);
    const auto& y = clean.columns[1].numeric_values;
    const auto& ts = clean.columns[0].numeric_values;

    LeaderboardConfig cfg;
    cfg.forecast_horizon = 12;
    cfg.cv_folds = 2;
    cfg.cv_horizon = 6;
    cfg.seasonal_period = 12;

    auto lb = runWalkForwardLeaderboard(y, cfg, ts);
    EXPECT(lb.ok);
    EXPECT(lb.entries.size() >= 6);
    // Verify ascending RMSE order
    for (size_t i = 1; i < lb.entries.size(); ++i) {
        EXPECT(lb.entries[i - 1].rmse <= lb.entries[i].rmse + 1e-9);
        EXPECT(std::isfinite(lb.entries[i].mase));
        EXPECT(lb.entries[i].dm_vs_best.ok && std::isfinite(lb.entries[i].dm_vs_best.p_value));
    }
    EXPECT(lb.findForecast(ForecastModelKind::EnsembleStack) != nullptr);

    // Monte Carlo stress verification across all 4 processes
    Workbook mkt = createSampleDataset(SampleDatasetId::MultiAssetBasket);
    DataTable mkt_clean = applyImputation(*mkt.activeSheet(), ImputationMethod::Linear);
    const auto& spy = mkt_clean.columns[1].numeric_values;

    MonteCarloConfig mc_base;
    mc_base.process = MonteCarloProcess::Gbm;
    mc_base.num_paths = 5000;
    mc_base.horizon = 30;
    mc_base.periods_per_year = 252.0;

    auto res_base = runMonteCarloSimulation(spy, mc_base);
    EXPECT(res_base.ok);
    EXPECT(res_base.p05.back() <= res_base.p25.back() &&
           res_base.p25.back() <= res_base.p50.back() &&
           res_base.p50.back() <= res_base.p75.back() &&
           res_base.p75.back() <= res_base.p95.back());

    // Stress test: 2x volatility widens fan envelope, -20% level shock shifts start level by exact -20%
    MonteCarloConfig mc_stress = mc_base;
    mc_stress.vol_multiplier = 2.0;
    mc_stress.level_shock_pct = -0.20;
    auto res_stress = runMonteCarloSimulation(spy, mc_stress);
    EXPECT(res_stress.ok);
    EXPECT_NEAR(res_stress.shocked_start_level, res_base.start_level * 0.80, 1e-6);
    const double base_spread_rel = (res_base.p95.back() - res_base.p05.back()) / res_base.shocked_start_level;
    const double stress_spread_rel = (res_stress.p95.back() - res_stress.p05.back()) / res_stress.shocked_start_level;
    EXPECT(stress_spread_rel > base_spread_rel * 1.4);

    for (auto proc : {MonteCarloProcess::MertonJumpDiffusion,
                      MonteCarloProcess::StudentT,
                      MonteCarloProcess::StationaryBlockBootstrap}) {
        MonteCarloConfig c = mc_base;
        c.process = proc;
        c.num_paths = 2000;
        auto r = runMonteCarloSimulation(spy, c);
        EXPECT(r.ok && std::isfinite(r.terminal_median) && std::isfinite(r.terminal_cvar_95));
        EXPECT(r.p05.back() <= r.p50.back() && r.p50.back() <= r.p95.back());
    }
}

} // namespace

int main() {
    testMathUtilsAndOls();
    testEconometricsDiagnostics();
    testArimaParameterRecoveryAndForecasters();
    testVolatilityModelsAndArchEffects();
    testWalkForwardLeaderboardAndMonteCarlo();

    if (g_failures == 0) {
        std::cout << "[PASS] All Fiskal's Analysis Tool Phase 2 econometrics & forecasting tests passed.\n";
        return 0;
    }
    std::cerr << "[FAIL] " << g_failures << " Phase 2 assertion(s) failed.\n";
    return 1;
}
