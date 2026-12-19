#include "data/Dataset.h"
#include "data/GoogleSheetsFetcher.h"
#include "data/Parsers.h"
#include "data/SampleDatasets.h"
#include "data/Transforms.h"
#include "quant/CorporateFinance.h"
#include "quant/DerivativesAndRates.h"
#include "quant/DescriptiveStats.h"
#include "quant/Econometrics.h"
#include "quant/FactorAnalysis.h"
#include "quant/ForecastModels.h"
#include "quant/FpaAnalytics.h"
#include "quant/MathUtils.h"
#include "quant/MlForecasters.h"
#include "quant/ParallelFor.h"
#include "quant/PortfolioOpt.h"
#include "quant/RiskAnalytics.h"
#include "quant/SignalsAndBacktest.h"
#include "quant/StatArb.h"
#include "quant/ValidationAndSim.h"
#include "quant/ValuationDcf.h"
#include "quant/VolatilityModels.h"
#include "quant/WorkerPool.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <iostream>
#include <limits>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_failures = 0;

void check(bool cond, const std::string& msg) {
    if (!cond) {
        std::cerr << "[FAIL] " << msg << "\n";
        ++g_failures;
    }
}

void checkNear(double actual, double expected, double tol, const std::string& msg) {
    if (!std::isfinite(actual) || std::abs(actual - expected) > tol) {
        std::cerr << "[FAIL] " << msg << " (got " << actual
                  << ", expected " << expected << ", tol " << tol << ")\n";
        ++g_failures;
    }
}

void testParsersAndGoogleSheetsHardening() {
    using namespace fiskal::data;

    // 1. Multi-sheet JSON must not be hijacked by columnar parser
    const std::string multi_json = R"({
        "SheetA": [{"Date": "2024-01-01", "Val": 10}, {"Date": "2024-01-02", "Val": 20}],
        "SheetB": [{"Date": "2024-01-01", "Val": 99}]
    })";
    const auto r_multi = parseJsonText(multi_json, "multi.json");
    check(r_multi.ok() && r_multi.workbook.sheets.size() == 2,
          "Multi-sheet JSON produces 2 sheets");
    if (r_multi.workbook.sheets.size() == 2) {
        check(r_multi.workbook.sheets[0].name == "SheetA" && r_multi.workbook.sheets[0].rowCount() == 2,
              "Multi-sheet JSON SheetA parsed with 2 rows");
        checkNear(r_multi.workbook.sheets[1].columns[1].numeric_values[0], 99.0, 1e-9,
                  "Multi-sheet JSON SheetB value preserved");
    }

    // 2. Deeply nested JSON rejected cleanly (no stack overflow)
    std::string deep(200, '[');
    deep += std::string(200, ']');
    const auto r_deep = parseJsonText(deep, "deep.json");
    check(!r_deep.ok(), "Deeply nested JSON rejected cleanly");

    // 3. Valid \uXXXX UTF-8 decoding & malformed \u rejection
    const auto r_uni = parseJsonText(R"([{"Label": "\u0024\u20AC", "X": 1}])", "uni.json");
    check(r_uni.ok() && r_uni.workbook.sheets[0].columns[0].raw_values[0] == "$\xE2\x82\xAC",
          "JSON \\uXXXX decoded to UTF-8");
    const auto r_bad_u = parseJsonText(R"([{"Label": "\u12ZZ"}])", "badu.json");
    check(!r_bad_u.ok(), "Malformed \\uXXXX rejected");

    // 4. Duplicate header disambiguation (A, A, A_2 -> unique names)
    const auto r_dup = parseDelimitedText("A,A,A_2\n1,2,3\n", "dup.csv");
    check(r_dup.ok() && r_dup.workbook.sheets[0].colCount() == 3, "Duplicate header CSV parsed");
    if (r_dup.ok() && r_dup.workbook.sheets[0].colCount() == 3) {
        const auto& cols = r_dup.workbook.sheets[0].columns;
        check(cols[0].name != cols[1].name && cols[1].name != cols[2].name && cols[0].name != cols[2].name,
              "Duplicate headers disambiguated uniquely");
    }

    // 5. Google Sheets URL hardening
    const std::string rw1 = rewriteGoogleSheetsUrl(
        "https://docs.google.com/spreadsheets/d/AbC_123-xyz/edit?mygid=999&gid=42#foo");
    check(rw1 == "https://docs.google.com/spreadsheets/d/AbC_123-xyz/export?format=csv&gid=42",
          "extractGid ignores mygid and extracts delimited gid=42");

    const std::string spoof = "https://evil.example/docs.google.com/spreadsheets/d/AbC123/edit";
    check(rewriteGoogleSheetsUrl(spoof) == spoof,
          "Non-Google host containing docs.google.com path is not rewritten");

    const auto ctrl_res = fetchGoogleSheetOrUrl("https://example.com/a.csv\r\nX-Inject: 1", 500);
    check(!ctrl_res.ok(), "URL with CRLF control chars rejected");
}

void testDatasetTransformsAndStatsEdgeCases() {
    using namespace fiskal::data;
    using namespace fiskal::quant;

    // 1. Date parsing fixes
    check(parseDateString("15 AUGUST 2024").has_value(), "Parses 15 AUGUST 2024 without splitting at T");
    check(!parseDateString("Q1 2024 Earnings").has_value(), "Rejects trailing text in quarter pattern");
    check(!parseDateString("Market 2024").has_value(), "Rejects non-month prefix 'Market'");
    check(!parseDateString("01/02/-5").has_value(), "Rejects negative year");
    check(formatUtcDate(1e200).empty() && formatUtcDateTime(1e200).empty(),
          "Extreme timestamps return empty string safely");

    // 2. Financial number parser fixes
    check(!parseFinancialNumber("--100").ok, "Rejects double minus --100");
    check(!parseFinancialNumber("(-100)").ok, "Rejects stacked accounting parens + minus");
    check(!parseFinancialNumber("0x10").ok, "Rejects hex literal 0x10");
    check(!parseFinancialNumber("1,25").ok, "Rejects malformed comma grouping 1,25");
    check(parseFinancialNumber("$1,234,567.89").ok, "Accepts valid US currency grouping");

    // 3. Transforms: NaN winsorization, reverse-chronological resampling, constant Box-Cox
    const auto csv = parseDelimitedText(
        "Date,Close\n2024-01-31,130\n2024-01-15,115\n2024-01-02,100\n", "rev.csv");
    check(csv.ok(), "Reverse-chronological CSV loaded");
    const auto& tbl = csv.workbook.sheets[0];
    const auto win_nan = applyWinsorization(tbl, std::numeric_limits<double>::quiet_NaN());
    check(win_nan.rowCount() == 3, "NaN tail_fraction in applyWinsorization handled safely");

    const auto rs_first = applyResampling(tbl, ResampleFrequency::Monthly, ResampleAggregation::First);
    const auto rs_last = applyResampling(tbl, ResampleFrequency::Monthly, ResampleAggregation::Last);
    checkNear(rs_first.columns[1].numeric_values[0], 100.0, 1e-9,
              "Resampling First selects chronological earliest value");
    checkNear(rs_last.columns[1].numeric_values[0], 130.0, 1e-9,
              "Resampling Last selects chronological latest value");

    checkNear(estimateBoxCoxLambda({50.0, 50.0, 50.0, 50.0, 50.0}), 1.0, 1e-9,
              "Constant Box-Cox series returns lambda = 1.0");

    // 4. DescriptiveStats: descending dates frequency, constant JB NaN, Freedman-Diaconis overflow
    const auto health_rev = computeDatasetHealth(tbl);
    check(health_rev.inferred_frequency == "Monthly" || health_rev.inferred_frequency == "Weekly",
          "Reverse-chronological dataset does not falsely report Irregular");

    const auto st_const = computeColumnStats("Const", {5.0, 5.0, 5.0, 5.0, 5.0});
    check(std::isnan(st_const.jarque_bera_stat) && std::isnan(st_const.skewness),
          "Constant column reports NaN JB/skewness instead of perfect normality");

    std::vector<double> extreme_iqr(100, 1.0);
    extreme_iqr[0] = 1.0 - 1e-9;
    extreme_iqr[99] = 1e12;
    const auto st_ext = computeColumnStats("Ext", extreme_iqr);
    check(st_ext.distribution.bin_centers.size() <= 50,
          "Freedman-Diaconis clamps bin count cleanly without int overflow");

    // 5. WorkerPool: cancelActive on queued job + exception propagation + clean shutdown
    {
        WorkerPool pool;
        std::atomic<bool> gate{false};
        std::atomic<bool> ran_second{false};
        std::string caught_err;

        pool.submit("Blocker", [&](JobHandle& j) {
            while (!gate.load() && !j.isCancelled()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            throw std::runtime_error("boom");
        }, [&](const JobHandle& j) { caught_err = j.error; });

        auto h2 = pool.submit("Second", [&](JobHandle&) { ran_second = true; });
        h2->cancelled.store(true);
        gate = true;

        for (int i = 0; i < 100 && !h2->finished.load(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        pool.pollCompleted();
        check(caught_err == "boom", "WorkerPool captures worker exception in job.error");
        check(!ran_second.load(), "WorkerPool skips cancelled queued job");
    }
}

void testEconometricsAndForecastRegressions() {
    using namespace fiskal::quant;

    // 1. Trend-stationary series classified as Trend-Stationary (not Unit Root)
    std::mt19937 rng(42);
    std::normal_distribution<double> nd(0.0, 0.5);
    std::vector<double> ts(160);
    for (size_t i = 0; i < ts.size(); ++i) {
        ts[i] = 10.0 + 0.4 * static_cast<double>(i) + nd(rng);
    }
    const auto diag = computeEconometricDiagnostics(ts, 12);
    check(diag.stationarity_verdict == "Trend-Stationary",
          "Trend-stationary series classified as Trend-Stationary");

    // 2. NaN rejection in econometrics & forecast models
    std::vector<double> with_nan = ts;
    with_nan[10] = std::numeric_limits<double>::quiet_NaN();
    check(!runKpssTest(with_nan, false).ok, "KPSS rejects NaN input");
    check(!runLjungBoxTest(with_nan, 5).ok, "Ljung-Box rejects NaN input");
    check(!fitTheta(with_nan, 5, 1).converged, "Theta rejects NaN input");
    check(!fitEwmaVolatility(with_nan, 5, 0.94, 252.0).converged, "EWMA rejects NaN input");
    check(!fitEwmaVolatility(ts, 5, 0.94, -10.0).converged, "EWMA rejects negative annualization");

    // 3. Negative SARIMA orders & horizon <= 0 in extrapolateExogenousFeatures
    SarimaxConfig bad_cfg;
    bad_cfg.auto_order = false;
    bad_cfg.p = -1;
    check(!fitSarimax(ts, 5, bad_cfg).converged, "SARIMAX rejects negative order p=-1");
    check(extrapolateExogenousFeatures({ts}, -5).empty(), "extrapolateExogenousFeatures handles horizon <= 0");

    // 4. Large-scale Kalman & Elastic Net (scale invariance)
    std::vector<double> big(120);
    big[0] = 1e6;
    for (size_t i = 1; i < big.size(); ++i) {
        big[i] = 1e6 + 0.8 * (big[i - 1] - 1e6) + 5000.0 * nd(rng);
    }
    const auto kf = fitKalmanStateSpace(big, 6, KalmanConfig{1, 2});
    check(kf.converged && std::isfinite(kf.point_forecast.back()) &&
          (kf.upper_95.back() - kf.lower_95.back()) > 5000.0,
          "Kalman State Space handles large-scale (1e6) series without log-variance clamp collapse");

    ElasticNetConfig en_cfg;
    en_cfg.l1_ratio = 0.0; // pure Ridge
    en_cfg.alpha = 0.05;
    en_cfg.use_differencing = false;
    std::vector<double> ts_with_nan_ts(big.size(), 1700000000.0);
    ts_with_nan_ts[5] = std::numeric_limits<double>::quiet_NaN();
    const auto en = fitRegularizedLinear(big, 5, en_cfg, ts_with_nan_ts);
    check(en.converged && std::isfinite(en.point_forecast.back()),
          "RegularizedLinear handles NaN timestamp slot & large scale cleanly");

    // 5. Volatility cones for short horizon < 5 must not emit all-zero quantiles
    std::vector<double> rets(60);
    for (double& r : rets) r = 0.01 * nd(rng);
    const auto ewma_short = fitEwmaVolatility(rets, 3, 0.94, 252.0);
    check(ewma_short.converged, "EWMA converges for horizon=3");
    for (const auto& c : ewma_short.cones) {
        check(c.horizon >= 2 && c.hist_p50 > 0.0, "Volatility cone windows >= 2 with positive realized vol");
    }

    // 6. Leaderboard & MC validation guards
    LeaderboardConfig bad_lb;
    bad_lb.forecast_horizon = 0;
    check(!runWalkForwardLeaderboard(ts, bad_lb).ok, "Leaderboard rejects forecast_horizon=0");
    check(!runWalkForwardLeaderboard(with_nan, LeaderboardConfig{}).ok, "Leaderboard rejects NaN series");
    check(!computeDieboldMariano(with_nan, ts, 1).ok, "Diebold-Mariano rejects NaN errors");

    MonteCarloConfig bad_mc;
    bad_mc.vol_multiplier = std::numeric_limits<double>::quiet_NaN();
    check(!runMonteCarloSimulation(ts, bad_mc).ok, "Monte Carlo rejects NaN vol_multiplier");
}

void testRiskPortfolioCorporateAndSignalsRegressions() {
    using namespace fiskal::quant;

    // 1. RiskAnalytics: constant/all-positive return Sharpe/Sortino no 1e7 explosion + NaN rejection
    std::vector<double> flat_rets(30, 0.005);
    const auto pm_flat = computePerformanceTearsheet(flat_rets);
    check(pm_flat.ok && std::abs(pm_flat.sharpe) < 1e-9 && std::abs(pm_flat.sortino) < 1e-9,
          "Constant return series gives 0.0 Sharpe & Sortino instead of 1e7 explosion");

    std::vector<double> nan_rets = flat_rets;
    nan_rets[3] = std::numeric_limits<double>::quiet_NaN();
    check(!computePerformanceTearsheet(nan_rets).ok, "Performance tearsheet rejects NaN returns");

    // 2. FactorAnalysis: CAPM on n=15 (12 <= n <= 19 no clamp UB) & constant benchmark rejection
    std::vector<double> a15(15), b15(15);
    for (size_t i = 0; i < 15; ++i) {
        b15[i] = 0.01 * std::sin(static_cast<double>(i));
        a15[i] = 0.001 + 1.2 * b15[i];
    }
    const auto capm15 = runCapmAnalysis("A", a15, "B", b15, 60, 252.0, 0.04);
    check(capm15.ok && std::abs(capm15.beta - 1.2) < 1e-4, "CAPM succeeds cleanly for n=15");
    check(!runCapmAnalysis("A", a15, "ConstB", std::vector<double>(15, 0.01), 60, 252.0, 0.04).ok,
          "CAPM rejects constant benchmark");

    // 3. PortfolioOpt: tiny mu spread (no std::clamp UB) & empty N=0/T=0 safety
    Eigen::Matrix2d cov2;
    cov2 << 0.01, 0.0, 0.0, 0.25;
    Eigen::Vector2d mu2(1e-5, 0.0);
    Eigen::MatrixXd ret2 = Eigen::MatrixXd::Zero(10, 2);
    PortfolioConstraints pc;
    pc.target_return = 5e-6;
    const auto tgt_sol = optimizeTargetReturn(cov2, mu2, ret2, pc);
    check(tgt_sol.ok && std::isfinite(tgt_sol.expected_return),
          "optimizeTargetReturn handles tiny expected-return spread cleanly");
    check(!optimizeMinCvar(Eigen::MatrixXd(), Eigen::VectorXd(), Eigen::MatrixXd(), pc).ok,
          "optimizeMinCvar rejects empty inputs safely");

    // 4. StatArb: unequal-length series still computes return_corr; constant X rejected
    std::vector<double> px_long(40), py_short(35);
    for (size_t i = 0; i < 40; ++i) px_long[i] = 100.0 + static_cast<double>(i) * 0.5 + std::sin(static_cast<double>(i));
    for (size_t i = 0; i < 35; ++i) py_short[i] = 2.0 * px_long[i] + 0.1 * std::cos(static_cast<double>(i));
    const auto eg_uneq = runEngleGrangerCointegration("Y", py_short, "X", px_long, 2);
    check(eg_uneq.ok && eg_uneq.return_corr > 0.8,
          "Engle-Granger computes return_corr on unequal-length inputs");
    check(!runEngleGrangerCointegration("Y", py_short, "ConstX", std::vector<double>(35, 100.0), 2).ok,
          "Engle-Granger rejects constant price_x");

    // 5. CorporateFinance: keyword priority (EBITDA before EBIT, Current_Assets before Total_Assets) & zero-debt ROIC/coverage
    const auto corp_csv = fiskal::data::parseDelimitedText(
        "Period,Revenue,EBITDA,EBIT,Net_Income,Current_Assets,Total_Assets,Cash,Total_Debt,Equity,Interest_Expense\n"
        "2023Q1,100,30,22,15,40,200,80,0,70,0\n"
        "2023Q2,110,33,25,18,44,210,90,0,75,0\n", "corp.csv");
    bool mapped = false;
    const auto rows = extractFinancialStatements(corp_csv.workbook, &mapped);
    check(mapped && rows.size() == 2, "Corporate statements extracted");
    if (rows.size() == 2) {
        checkNear(rows[0].ebit, 22.0, 1e-9, "EBIT matched distinctly from preceding EBITDA");
        checkNear(rows[0].total_assets, 200.0, 1e-9, "Total_Assets prioritized over preceding Current_Assets");
    }
    const auto corp_rep = computeCorporateAnalysis(rows, 20.0, 4.0, 0.21);
    check(corp_rep.ok && std::abs(corp_rep.ratios[0].roic) < 1e3 && std::abs(corp_rep.ratios[0].interest_coverage) < 1e3,
          "Cash-rich debt-free company does not explode ROIC or Interest Coverage by 1e6");

    // 6. DCF sensitivity & FP&A NaN/ARPU guards
    DcfAssumptions bad_dcf;
    bad_dcf.base_revenue = -10.0;
    check(!computeDcfSensitivityGrid(bad_dcf, computeWacc(WaccInputs{})).ok,
          "DCF sensitivity grid returns ok=false on invalid revenue");

    SaasUnitInputs bad_saas;
    bad_saas.arpu_monthly = 0.0;
    check(!computeSaasUnitEconomics(bad_saas).ok, "SaaS economics rejects arpu_monthly == 0");

    // 7. Derivatives: Nelson-Siegel NaN rejection, bond negative yield guard, Put Greek FD check
    check(!fitNelsonSiegelCurve({1.0, 2.0, 5.0, 10.0}, {0.04, std::numeric_limits<double>::quiet_NaN(), 0.04, 0.05}).ok,
          "Nelson-Siegel rejects NaN yields cleanly");
    check(!priceFixedRateBond(BondInputs{1000.0, 0.05, 2, 10.0, -2.5}).ok,
          "Fixed-rate bond rejects ytm <= -freq");

    OptionInputs put_in{OptionType::Put, 100.0, 105.0, 0.75, 0.045, 0.015, 0.26};
    const auto p_bs = priceBlackScholes(put_in);
    const double dT = 1e-5;
    OptionInputs pt_up = put_in; pt_up.time_years += dT;
    OptionInputs pt_dn = put_in; pt_dn.time_years -= dT;
    const double fd_put_theta = -(priceBlackScholes(pt_up).price - priceBlackScholes(pt_dn).price) / (2.0 * dT);
    checkNear(p_bs.theta, fd_put_theta, 1e-3, "BSM Put analytic Theta matches central FD");

    // 8. Signals: true robust MAD with dual outliers, flat-price RSI == 50, high-level PELT, backtest trades > 0
    std::vector<double> mad_s = {0.0, 0.1, -0.1, 0.05, -0.05, 0.02, -0.02, 0.08, -0.08, 0.01, 50.0, -50.0};
    const auto mad_res = detectAnomaliesMadCusum(mad_s, 3.5, 0.5, 5.0);
    check(mad_res.ok && mad_res.mad_anomaly_indices.size() >= 2,
          "Robust MAD detects dual extreme outliers in small sample");

    const auto tech_flat = computeTechnicalIndicators(std::vector<double>(40, 100.0));
    check(tech_flat.ok && std::abs(tech_flat.rsi.back() - 50.0) < 1e-9,
          "Flat price series yields neutral RSI = 50.0 (not 99.01)");

    check(!fitGaussianHmm(std::vector<double>(30, std::numeric_limits<double>::quiet_NaN()), 2, 10).converged,
          "Gaussian HMM rejects NaN returns cleanly");

    std::mt19937 rng(99);
    std::normal_distribution<double> eps(0.0, 1.0);
    std::vector<double> hi_step(120);
    for (size_t i = 0; i < 60; ++i) hi_step[i] = 50000.0 + eps(rng);
    for (size_t i = 60; i < 120; ++i) hi_step[i] = 50020.0 + eps(rng);
    const auto pelt_hi = detectChangePointsPelt(hi_step, 1.5, 10);
    check(pelt_hi.ok && !pelt_hi.indices.empty(),
          "PELT detects changepoint cleanly on high-level (50000+) series");

    const auto wb_mkt = fiskal::data::createSampleDataset(fiskal::data::SampleDatasetId::MultiAssetBasket);
    const auto& px_spy = wb_mkt.sheets.front().columns[1].numeric_values;
    const auto bt_ema = runStrategyBacktest(px_spy, wb_mkt.sheets.front().columns[0].raw_values, BacktestConfig{});
    check(bt_ema.ok && bt_ema.total_trades > 0,
          "EMA crossover backtest executes >0 trades on MultiAssetBasket");
}

void testCalendarDateAdvancement() {
    using namespace fiskal::data;

    check(calendarStepFromFrequency("Monthly") == CalendarStep::Monthly, "Monthly freq maps to CalendarStep::Monthly");
    check(calendarStepFromFrequency("Quarterly") == CalendarStep::Quarterly, "Quarterly freq maps to CalendarStep::Quarterly");
    check(calendarStepFromFrequency("Annual") == CalendarStep::Annual, "Annual freq maps to CalendarStep::Annual");
    check(calendarStepFromFrequency("Daily") == CalendarStep::FixedSeconds, "Daily freq maps to FixedSeconds");

    // 1. Exact first-of-month progression with zero calendar drift
    const auto nov_2026 = parseDateString("2026-11-01");
    check(nov_2026.has_value(), "Parse 2026-11-01");
    if (nov_2026) {
        check(formatUtcDate(advanceUtcTimestamp(*nov_2026, 1, CalendarStep::Monthly, 86400.0 * 30.4375)) == "2026-12-01",
              "Monthly +1 from 2026-11-01 -> 2026-12-01");
        check(formatUtcDate(advanceUtcTimestamp(*nov_2026, 2, CalendarStep::Monthly, 86400.0 * 30.4375)) == "2027-01-01",
              "Monthly +2 from 2026-11-01 -> 2027-01-01");
        check(formatUtcDate(advanceUtcTimestamp(*nov_2026, 4, CalendarStep::Monthly, 86400.0 * 30.4375)) == "2027-03-01",
              "Monthly +4 from 2026-11-01 -> 2027-03-01");
        check(formatUtcDate(advanceUtcTimestamp(*nov_2026, 6, CalendarStep::Monthly, 86400.0 * 30.4375)) == "2027-05-01",
              "Monthly +6 from 2026-11-01 -> 2027-05-01");
    }

    // 2. Month-end clamping across leap year (2024) and non-leap year (2025)
    const auto jan31_2024 = parseDateString("2024-01-31");
    check(jan31_2024.has_value(), "Parse 2024-01-31");
    if (jan31_2024) {
        check(formatUtcDate(advanceUtcTimestamp(*jan31_2024, 1, CalendarStep::Monthly, 0.0)) == "2024-02-29",
              "Leap year month-end: 2024-01-31 + 1m -> 2024-02-29");
        check(formatUtcDate(advanceUtcTimestamp(*jan31_2024, 2, CalendarStep::Monthly, 0.0)) == "2024-03-31",
              "Month-end recovery: 2024-01-31 + 2m -> 2024-03-31");
        check(formatUtcDate(advanceUtcTimestamp(*jan31_2024, 3, CalendarStep::Monthly, 0.0)) == "2024-04-30",
              "30-day month clamp: 2024-01-31 + 3m -> 2024-04-30");
    }

    const auto jan31_2025 = parseDateString("2025-01-31");
    check(jan31_2025.has_value(), "Parse 2025-01-31");
    if (jan31_2025) {
        check(formatUtcDate(advanceUtcTimestamp(*jan31_2025, 1, CalendarStep::Monthly, 0.0)) == "2025-02-28",
              "Non-leap year month-end: 2025-01-31 + 1m -> 2025-02-28");
    }

    // 3. Leap day annual clamping & 4-year cycle
    const auto feb29_2024 = parseDateString("2024-02-29");
    check(feb29_2024.has_value(), "Parse 2024-02-29");
    if (feb29_2024) {
        check(formatUtcDate(advanceUtcTimestamp(*feb29_2024, 1, CalendarStep::Annual, 0.0)) == "2025-02-28",
              "Leap day + 1y: 2024-02-29 -> 2025-02-28");
        check(formatUtcDate(advanceUtcTimestamp(*feb29_2024, 4, CalendarStep::Annual, 0.0)) == "2028-02-29",
              "Leap day + 4y: 2024-02-29 -> 2028-02-29");
    }

    // 4. Quarterly month-end progression
    const auto mar31_2024 = parseDateString("2024-03-31");
    check(mar31_2024.has_value(), "Parse 2024-03-31");
    if (mar31_2024) {
        check(formatUtcDate(advanceUtcTimestamp(*mar31_2024, 1, CalendarStep::Quarterly, 0.0)) == "2024-06-30",
              "Quarterly +1: 2024-03-31 -> 2024-06-30");
        check(formatUtcDate(advanceUtcTimestamp(*mar31_2024, 2, CalendarStep::Quarterly, 0.0)) == "2024-09-30",
              "Quarterly +2: 2024-03-31 -> 2024-09-30");
        check(formatUtcDate(advanceUtcTimestamp(*mar31_2024, 3, CalendarStep::Quarterly, 0.0)) == "2024-12-31",
              "Quarterly +3: 2024-03-31 -> 2024-12-31");
        check(formatUtcDate(advanceUtcTimestamp(*mar31_2024, 4, CalendarStep::Quarterly, 0.0)) == "2025-03-31",
              "Quarterly +4: 2024-03-31 -> 2025-03-31");
    }
}

void testHighPerformanceQuantAndExotics() {
    using namespace fiskal::quant;
    using namespace fiskal::data;

    // 1. Higher-Order Solvers: L-BFGS-B & Damped Newton (Analytic Hessian) on 2D Rosenbrock
    auto rosenEval = [](const Eigen::VectorXd& x, Eigen::VectorXd* g, Eigen::MatrixXd* H) -> double {
        const double a = 1.0 - x(0);
        const double b = x(1) - x(0) * x(0);
        if (g) {
            g->resize(2);
            (*g)(0) = -2.0 * a - 400.0 * x(0) * b;
            (*g)(1) = 200.0 * b;
        }
        if (H) {
            H->resize(2, 2);
            (*H)(0, 0) = 2.0 - 400.0 * b + 800.0 * x(0) * x(0);
            (*H)(0, 1) = -400.0 * x(0);
            (*H)(1, 0) = -400.0 * x(0);
            (*H)(1, 1) = 200.0;
        }
        return a * a + 100.0 * b * b;
    };
    const Eigen::Vector2d r_init(-1.2, 1.0);
    const auto lbf_res = lbfgsbMinimize(
        [&](const Eigen::VectorXd& x, Eigen::VectorXd* g) { return rosenEval(x, g, nullptr); },
        r_init, {}, {}, 200, 1e-8);
    check(lbf_res.converged && std::abs(lbf_res.params(0) - 1.0) < 1e-5 && std::abs(lbf_res.params(1) - 1.0) < 1e-5,
          "L-BFGS-B converges to exact Rosenbrock minimum (1, 1)");

    const auto newt_res = dampedNewtonMinimize(rosenEval, r_init, {}, {}, 60, 1e-9);
    check(newt_res.converged && std::abs(newt_res.params(0) - 1.0) < 1e-7 && std::abs(newt_res.params(1) - 1.0) < 1e-7,
          "Damped Newton (Analytic Hessian) converges to exact Rosenbrock minimum (1, 1)");

    // Active box bound check on L-BFGS-B
    const auto box_res = lbfgsbMinimize(
        [](const Eigen::VectorXd& x) { return (x(0) - 3.0) * (x(0) - 3.0) + (x(1) + 4.0) * (x(1) + 4.0); },
        Eigen::Vector2d(0.0, 0.0), Eigen::Vector2d(-1.0, -2.0), Eigen::Vector2d(1.5, 2.0));
    check(box_res.converged && std::abs(box_res.params(0) - 1.5) < 1e-6 && std::abs(box_res.params(1) - (-2.0)) < 1e-6,
          "L-BFGS-B respects active box constraints exactly");

    // 2. Exact Analytic GARCH(1,1) & GJR-GARCH(1,1) Gradient and Hessian vs Central Finite Differences
    std::mt19937_64 grng(777);
    std::normal_distribution<double> gz(0.0, 1.0);
    std::vector<double> g_eps(180);
    double gh = 0.0002;
    for (size_t t = 0; t < g_eps.size(); ++t) {
        g_eps[t] = std::sqrt(gh) * gz(grng);
        const double ind = (g_eps[t] < 0.0) ? 1.0 : 0.0;
        gh = 1e-5 + (0.06 + 0.08 * ind) * g_eps[t] * g_eps[t] + 0.85 * gh;
    }

    auto verifyGarchDerivs = [&](const Eigen::VectorXd& theta, bool is_gjr, const char* label) {
        Eigen::VectorXd g_ana;
        Eigen::MatrixXd h_ana;
        const double f0 = evaluateGarchNllDerivatives(g_eps, 0.0002, theta, is_gjr, &g_ana, &h_ana, nullptr);
        check(std::isfinite(f0) && g_ana.allFinite() && h_ana.allFinite(), label);

        const Eigen::Index d = theta.size();
        for (Eigen::Index i = 0; i < d; ++i) {
            const double hi = std::max(1e-8, 1e-5 * std::abs(theta(i)));
            Eigen::VectorXd tp = theta, tm = theta;
            tp(i) += hi; tm(i) -= hi;
            Eigen::VectorXd gp, gm;
            const double fp = evaluateGarchNllDerivatives(g_eps, 0.0002, tp, is_gjr, &gp, nullptr, nullptr);
            const double fm = evaluateGarchNllDerivatives(g_eps, 0.0002, tm, is_gjr, &gm, nullptr, nullptr);
            const double g_fd = (fp - fm) / (2.0 * hi);
            const double g_tol = 1e-4 * std::max(1.0, std::abs(g_fd));
            checkNear(g_ana(i), g_fd, g_tol, "GARCH analytic gradient matches central FD");

            for (Eigen::Index j = 0; j < d; ++j) {
                const double h_fd = (gp(j) - gm(j)) / (2.0 * hi);
                const double h_tol = 2e-4 * std::max(1.0, std::abs(h_fd));
                checkNear(h_ana(j, i), h_fd, h_tol, "GARCH analytic Hessian matches central FD");
            }
        }
    };
    Eigen::VectorXd g_th(3); g_th << 1.2e-5, 0.08, 0.85;
    verifyGarchDerivs(g_th, false, "GARCH(1,1) analytic gradient & Hessian finite");
    Eigen::VectorXd gjr_th(4); gjr_th << 1.2e-5, 0.05, 0.09, 0.84;
    verifyGarchDerivs(gjr_th, true, "GJR-GARCH(1,1) analytic gradient & Hessian finite");

    const auto gfit = fitGarch11(g_eps, 10, 252.0);
    const auto gjrfit = fitGjrGarch11(g_eps, 10, 252.0);
    check(gfit.converged && std::isfinite(gfit.se_alpha) && gfit.se_alpha > 0.0 && std::isfinite(gfit.se_beta),
          "GARCH(1,1) Damped Newton MLE converges with positive QML Hessian SEs");
    check(gjrfit.converged && std::isfinite(gjrfit.se_gamma) && gjrfit.se_gamma > 0.0,
          "GJR-GARCH(1,1) Damped Newton MLE converges with positive QML Hessian SEs");

    // 3. Multi-Core ParallelFor: Nested Re-Entrancy & Deterministic Monte Carlo
    std::atomic<int> nested_sum{0};
    parallelFor(0, 8, [&](size_t i) {
        parallelFor(0, 10, [&](size_t j) {
            nested_sum.fetch_add(static_cast<int>(i + j), std::memory_order_relaxed);
        });
    });
    check(nested_sum.load() == 8 * 45 + 10 * 28, "Nested parallelFor executes cleanly without deadlock");

    std::vector<double> px_mc(60);
    for (size_t i = 0; i < px_mc.size(); ++i) px_mc[i] = 100.0 * std::exp(0.002 * static_cast<double>(i));
    MonteCarloConfig mc_cfg;
    mc_cfg.num_paths = 2000;
    mc_cfg.horizon = 12;
    mc_cfg.seed = 987654ULL;
    const auto mc_a = runMonteCarloSimulation(px_mc, mc_cfg);
    const auto mc_b = runMonteCarloSimulation(px_mc, mc_cfg);
    check(mc_a.ok && mc_b.ok && std::abs(mc_a.terminal_median - mc_b.terminal_median) < 1e-12 &&
              std::abs(mc_a.p95.back() - mc_b.p95.back()) < 1e-12,
          "Multi-core Monte Carlo simulation is bit-deterministic for fixed seed");

    // 4. Zero-Copy Parallel CSV Parser + Compact Columnar Storage (100,000 rows)
    std::string big_csv;
    big_csv.reserve(5 * 1024 * 1024);
    big_csv += "Date,Price,Volume,Return,Tag\n";
    for (int r = 0; r < 100000; ++r) {
        char line[96];
        std::snprintf(line, sizeof(line), "2024-01-%02d,%.2f,%d,%.4f,T%d\n",
                      (r % 28) + 1, 100.0 + 0.01 * r, 1000 + r, 0.001 * (r % 17), r % 5);
        big_csv += line;
    }
    const auto fast_res = parseDelimitedFastParallel(big_csv, "big_100k.csv");
    check(fast_res.ok() && fast_res.workbook.sheets[0].rowCount() == 100000,
          "Parallel streaming CSV parser ingests 100,000 rows accurately");
    if (fast_res.ok()) {
        const auto& tbl = fast_res.workbook.sheets[0];
        check(tbl.columns[1].compact_storage && tbl.columns[1].raw_values.empty(),
              "Numeric column uses zero-string compact columnar storage");
        checkNear(tbl.columns[1].numeric_values[0], 100.0, 1e-9, "Compact CSV first row matches");
        checkNear(tbl.columns[1].numeric_values[99999], 1099.99, 1e-6, "Compact CSV last row matches");
        check(!tbl.columns[0].displayValue(50000).empty() && !tbl.columns[1].displayValue(50000).empty(),
              "Compact columns format displayValue() lazily on demand");
    }

    // 5. Heston Stochastic Volatility (BSM Limit + Put-Call Parity)
    HestonInputs h_bsm{OptionType::Call, 100.0, 105.0, 1.0, 0.045, 0.015, 0.22 * 0.22, 2.0, 0.22 * 0.22, 1e-6, -0.5};
    const auto h_lim = priceHestonOption(h_bsm);
    const auto bsm_ref = priceBlackScholes(OptionInputs{OptionType::Call, 100.0, 105.0, 1.0, 0.045, 0.015, 0.22});
    check(h_lim.ok && std::abs(h_lim.price - bsm_ref.price) < 1e-5,
          "Heston zero vol-of-vol limit matches Black-Scholes analytically");

    HestonInputs hc{OptionType::Call, 100.0, 95.0, 1.0, 0.04, 0.01, 0.04, 2.0, 0.05, 0.45, -0.70};
    HestonInputs hp = hc; hp.type = OptionType::Put;
    const auto h_call = priceHestonOption(hc);
    const auto h_put = priceHestonOption(hp);
    const double pcp_rhs = hc.spot * std::exp(-hc.div_yield * hc.time_years) -
                           hc.strike * std::exp(-hc.risk_free * hc.time_years);
    check(h_call.ok && h_put.ok && std::abs((h_call.price - h_put.price) - pcp_rhs) < 1e-6,
          "Heston Albrecher trap-free pricer satisfies exact Put-Call Parity");

    // 6. SABR Hagan Analytic Vol & L-BFGS-B Smile Calibration
    const SabrParams true_sabr{0.25, 0.50, -0.45, 0.60};
    const std::vector<double> sabr_k = {75, 80, 85, 90, 95, 100, 105, 110, 115, 120, 125};
    std::vector<double> sabr_v;
    for (double k : sabr_k) sabr_v.push_back(evalSabrImpliedVol(100.0, k, 1.0, true_sabr));
    const auto sabr_cal = calibrateSabrLbfgsb(100.0, 1.0, 0.50, sabr_k, sabr_v);
    check(sabr_cal.converged && sabr_cal.rmse_vol_bps < 0.5 &&
              std::abs(sabr_cal.params.rho - true_sabr.rho) < 1e-2 &&
              std::abs(sabr_cal.params.nu - true_sabr.nu) < 1e-2,
          "SABR L-BFGS-B calibration recovers exact smile parameters (RMSE < 0.5 bps)");

    // 7. Reiner-Rubinstein Barrier Option Exact In-Out Parity (All 4 combinations)
    for (OptionType ot : {OptionType::Call, OptionType::Put}) {
        for (double strike : {80.0, 105.0, 125.0}) {
            BarrierInputs di{ot, BarrierType::DownAndIn,  100.0, strike, 88.0, 0.0, 1.0, 0.045, 0.015, 0.24};
            BarrierInputs do_{ot, BarrierType::DownAndOut, 100.0, strike, 88.0, 0.0, 1.0, 0.045, 0.015, 0.24};
            const auto r_di = priceBarrierOption(di);
            const auto r_do = priceBarrierOption(do_);
            check(r_di.ok && r_do.ok && std::abs((r_di.price + r_do.price) - r_di.vanilla_price) < 1e-8,
                  "Down-and-In + Down-and-Out == Vanilla BSM exact parity");

            BarrierInputs ui{ot, BarrierType::UpAndIn,  100.0, strike, 118.0, 0.0, 1.0, 0.045, 0.015, 0.24};
            BarrierInputs uo{ot, BarrierType::UpAndOut, 100.0, strike, 118.0, 0.0, 1.0, 0.045, 0.015, 0.24};
            const auto r_ui = priceBarrierOption(ui);
            const auto r_uo = priceBarrierOption(uo);
            check(r_ui.ok && r_uo.ok && std::abs((r_ui.price + r_uo.price) - r_ui.vanilla_price) < 1e-8,
                  "Up-and-In + Up-and-Out == Vanilla BSM exact parity");
        }
    }

    // 8. Kemna-Vorst Geometric Asian & Multi-Core Control-Variate Arithmetic Asian
    AsianInputs ai{OptionType::Call, 100.0, 100.0, 1.0, 0.05, 0.01, 0.25, 12, 16000, 4242ULL};
    const auto a_res = priceAsianOption(ai);
    check(a_res.ok && a_res.geometric_exact_price > 0.0 &&
              a_res.arithmetic_cv_price >= a_res.geometric_exact_price - 1e-3 &&
              a_res.arithmetic_cv_price < a_res.vanilla_price &&
              a_res.arithmetic_std_error < 0.02,
          "Asian Call satisfies Geometric <= Arithmetic < Vanilla with tight CV std error");

    // 9. Nelson-Siegel-Svensson (6-Parameter L-BFGS-B Yield Curve)
    const std::vector<double> nss_t = {0.25, 0.5, 1.0, 2.0, 3.0, 5.0, 7.0, 10.0, 20.0, 30.0};
    std::vector<double> nss_y;
    for (double tau : nss_t) nss_y.push_back(evalSvenssonSpot(tau, 0.048, -0.012, 0.015, -0.010, 1.0, 5.0));
    const auto nss_fit = fitSvenssonCurve(nss_t, nss_y);
    check(nss_fit.ok && nss_fit.rmse_bps < 0.5,
          "Svensson 6-parameter L-BFGS-B curve fits synthetic sovereign curve to < 0.5 bps");
}

} // namespace

int main() {
    testParsersAndGoogleSheetsHardening();
    testDatasetTransformsAndStatsEdgeCases();
    testEconometricsAndForecastRegressions();
    testRiskPortfolioCorporateAndSignalsRegressions();
    testCalendarDateAdvancement();
    testHighPerformanceQuantAndExotics();

    if (g_failures == 0) {
        std::cout << "[PASS] All Fiskal's Analysis Tool audit regression tests passed.\n";
        return 0;
    }
    std::cerr << g_failures << " audit regression test(s) failed.\n";
    return 1;
}
