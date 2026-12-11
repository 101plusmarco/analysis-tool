#include "data/SampleDatasets.h"
#include "quant/DerivativesAndRates.h"
#include "quant/SignalsAndBacktest.h"

#include <cmath>
#include <iostream>
#include <numeric>
#include <random>
#include <string>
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

void testBlackScholesAndGreeks() {
    using namespace fiskal::quant;

    OptionInputs call_in;
    call_in.type = OptionType::Call;
    call_in.spot = 105.0;
    call_in.strike = 100.0;
    call_in.time_years = 0.75;
    call_in.risk_free = 0.045;
    call_in.div_yield = 0.015;
    call_in.volatility = 0.24;

    OptionInputs put_in = call_in;
    put_in.type = OptionType::Put;

    auto c = priceBlackScholes(call_in);
    auto p = priceBlackScholes(put_in);
    check(c.ok && p.ok, "BSM Call and Put pricing succeeded");

    // Put-Call Parity: C - P = S*exp(-qT) - K*exp(-rT)
    double rhs = call_in.spot * std::exp(-call_in.div_yield * call_in.time_years) -
                 call_in.strike * std::exp(-call_in.risk_free * call_in.time_years);
    checkNear(c.price - p.price, rhs, 1e-10, "BSM put-call parity identity");
    checkNear(c.delta - p.delta, std::exp(-call_in.div_yield * call_in.time_years), 1e-10,
              "BSM call-put delta parity");
    checkNear(c.gamma, p.gamma, 1e-10, "BSM call-put gamma equality");
    checkNear(c.vega, p.vega, 1e-10, "BSM call-put vega equality");

    // Finite-difference verification of all 7 Greeks (Call)
    auto priceWith = [&](OptionInputs mod) { return priceBlackScholes(mod).price; };

    double dS = 1e-3;
    OptionInputs s_up = call_in; s_up.spot += dS;
    OptionInputs s_dn = call_in; s_dn.spot -= dS;
    double fd_delta = (priceWith(s_up) - priceWith(s_dn)) / (2.0 * dS);
    double fd_gamma = (priceWith(s_up) - 2.0 * c.price + priceWith(s_dn)) / (dS * dS);
    checkNear(c.delta, fd_delta, 1e-5, "BSM analytic Delta matches central FD");
    checkNear(c.gamma, fd_gamma, 1e-4, "BSM analytic Gamma matches central FD");

    double dSig = 1e-4;
    OptionInputs v_up = call_in; v_up.volatility += dSig;
    OptionInputs v_dn = call_in; v_dn.volatility -= dSig;
    double fd_vega = (priceWith(v_up) - priceWith(v_dn)) / (2.0 * dSig);
    double fd_volga = (priceWith(v_up) - 2.0 * c.price + priceWith(v_dn)) / (dSig * dSig);
    double fd_vanna = (priceBlackScholes(v_up).delta - priceBlackScholes(v_dn).delta) / (2.0 * dSig);
    checkNear(c.vega, fd_vega, 1e-4, "BSM analytic Vega matches central FD");
    checkNear(c.volga, fd_volga, 1e-2, "BSM analytic Volga matches central FD");
    checkNear(c.vanna, fd_vanna, 1e-4, "BSM analytic Vanna matches central FD");

    double dR = 1e-5;
    OptionInputs r_up = call_in; r_up.risk_free += dR;
    OptionInputs r_dn = call_in; r_dn.risk_free -= dR;
    double fd_rho = (priceWith(r_up) - priceWith(r_dn)) / (2.0 * dR);
    checkNear(c.rho, fd_rho, 1e-4, "BSM analytic Rho matches central FD");

    double dT = 1e-5;
    OptionInputs t_up = call_in; t_up.time_years += dT;
    OptionInputs t_dn = call_in; t_dn.time_years -= dT;
    double fd_theta = -(priceWith(t_up) - priceWith(t_dn)) / (2.0 * dT);
    checkNear(c.theta, fd_theta, 1e-3, "BSM analytic Theta matches central FD");
}

void testImpliedVolBinomialAndSmile() {
    using namespace fiskal::quant;

    // 1. IV solver round-trip: ATM Call, ATM Put, Deep OTM Call (tests Brent fallback)
    OptionInputs atm_call{OptionType::Call, 100.0, 100.0, 0.5, 0.04, 0.01, 0.275};
    auto iv1 = solveImpliedVolatility(atm_call, priceBlackScholes(atm_call).price);
    check(iv1.converged, "IV solver converged for ATM call");
    checkNear(iv1.implied_vol, 0.275, 1e-7, "IV solver recovers ATM call sigma");

    OptionInputs atm_put{OptionType::Put, 100.0, 100.0, 1.0, 0.04, 0.02, 0.35};
    auto iv2 = solveImpliedVolatility(atm_put, priceBlackScholes(atm_put).price);
    check(iv2.converged, "IV solver converged for ATM put");
    checkNear(iv2.implied_vol, 0.35, 1e-7, "IV solver recovers ATM put sigma");

    OptionInputs deep_otm{OptionType::Call, 100.0, 165.0, 0.25, 0.04, 0.0, 0.32};
    double deep_price = priceBlackScholes(deep_otm).price;
    auto iv3 = solveImpliedVolatility(deep_otm, deep_price);
    check(iv3.converged, "IV solver converged for deep OTM call");
    checkNear(iv3.implied_vol, 0.32, 1e-6, "IV solver recovers deep OTM sigma");

    // Reject impossible price below intrinsic
    OptionInputs itm_call{OptionType::Call, 120.0, 100.0, 0.5, 0.04, 0.0, 0.25};
    auto iv_bad = solveImpliedVolatility(itm_call, 5.0);
    check(!iv_bad.converged, "IV solver rejects arbitrage price below intrinsic");

    // 2. CRR Binomial Tree: European matches BSM, American Put has early exercise premium
    auto tree_call = priceBinomialTree(OptionInputs{OptionType::Call, 100.0, 100.0, 1.0, 0.05, 0.0, 0.20}, 200);
    auto bsm_call = priceBlackScholes(OptionInputs{OptionType::Call, 100.0, 100.0, 1.0, 0.05, 0.0, 0.20});
    check(tree_call.ok, "Binomial tree call succeeded");
    checkNear(tree_call.european_price, bsm_call.price, 0.03, "CRR European call converges to BSM");
    checkNear(tree_call.early_exercise_premium, 0.0, 1e-9,
              "Non-dividend American call has zero early exercise premium");

    OptionInputs deep_put{OptionType::Put, 80.0, 100.0, 1.0, 0.06, 0.0, 0.25};
    auto tree_put = priceBinomialTree(deep_put, 200);
    auto bsm_put = priceBlackScholes(deep_put);
    check(tree_put.ok, "Binomial tree deep ITM put succeeded");
    checkNear(tree_put.european_price, bsm_put.price, 0.05, "CRR European put converges to BSM");
    check(tree_put.american_price > tree_put.european_price + 0.25,
          "American deep ITM put exhibits positive early exercise premium");
    checkNear(tree_put.american_price - tree_put.european_price, tree_put.early_exercise_premium, 1e-10,
              "Early exercise premium matches American - European");

    // 3. Volatility smile skew
    auto smile = buildVolatilitySmile(atm_call, -0.20, 0.35);
    check(smile.size() >= 7, "Volatility smile generated grid points");
    check(smile.front().implied_vol > smile.back().implied_vol,
          "Negative skew produces higher OTM put wing IV than OTM call wing IV");
    for (const auto& pt : smile) {
        check(std::isfinite(pt.implied_vol) && pt.implied_vol > 0.01, "Smile IV finite and positive");
    }
}

void testBondsAndNelsonSiegel() {
    using namespace fiskal::quant;

    // 1. Par bond identity: coupon == ytm -> price == face_value
    BondInputs par_bond{1000.0, 0.05, 2, 10.0, 0.05};
    auto res_par = priceFixedRateBond(par_bond);
    check(res_par.ok, "Par bond pricing succeeded");
    checkNear(res_par.price, 1000.0, 1e-9, "Par bond prices to exact face value");
    checkNear(res_par.modified_duration,
              res_par.macaulay_duration / (1.0 + par_bond.ytm / par_bond.frequency),
              1e-10, "Modified duration identity holds");
    check(res_par.convexity > 0.0 && res_par.dv01 > 0.0, "Positive convexity and DV01");
    for (size_t i = 1; i < res_par.curve_prices.size(); ++i) {
        check(res_par.curve_prices[i] < res_par.curve_prices[i - 1],
              "Bond price strictly decreases with yield");
    }

    // 2. YTM solver round-trip for discount and premium bonds
    BondInputs disc_bond{1000.0, 0.035, 2, 7.0, 0.0625};
    auto res_disc = priceFixedRateBond(disc_bond);
    check(res_disc.price < 1000.0, "Discount bond trades below par");
    bool conv_disc = false;
    double ytm_disc = solveBondYtm(disc_bond, res_disc.price, &conv_disc);
    check(conv_disc, "YTM solver converged for discount bond");
    checkNear(ytm_disc, 0.0625, 1e-6, "YTM solver recovers discount bond yield");

    BondInputs prem_bond{1000.0, 0.075, 2, 12.0, 0.041};
    auto res_prem = priceFixedRateBond(prem_bond);
    check(res_prem.price > 1000.0, "Premium bond trades above par");
    bool conv_prem = false;
    double ytm_prem = solveBondYtm(prem_bond, res_prem.price, &conv_prem);
    check(conv_prem, "YTM solver converged for premium bond");
    checkNear(ytm_prem, 0.041, 1e-6, "YTM solver recovers premium bond yield");

    // 3. Nelson-Siegel exact synthetic curve recovery & forward rate identity
    const double true_b0 = 0.048;
    const double true_b1 = -0.018;
    const double true_b2 = 0.022;
    const double true_lam = 1.85;
    std::vector<double> tenors = {0.25, 0.5, 1.0, 2.0, 3.0, 5.0, 7.0, 10.0, 20.0, 30.0};
    std::vector<double> yields;
    for (double t : tenors) {
        yields.push_back(evalNelsonSiegelSpot(t, true_b0, true_b1, true_b2, true_lam));
    }

    auto ns = fitNelsonSiegelCurve(tenors, yields);
    check(ns.ok, "Nelson-Siegel curve fit succeeded");
    check(ns.rmse_bps < 0.5, "Nelson-Siegel recovers synthetic curve within 0.5 bps");

    // Verify instantaneous forward identity: f(tau) = d/dtau [tau * r(tau)]
    double tau = 5.0;
    double dt = 1e-5;
    double num_fwd = ((tau + dt) * evalNelsonSiegelSpot(tau + dt, ns.beta0, ns.beta1, ns.beta2, ns.lambda) -
                      (tau - dt) * evalNelsonSiegelSpot(tau - dt, ns.beta0, ns.beta1, ns.beta2, ns.lambda)) / (2.0 * dt);
    double ana_fwd = evalNelsonSiegelForward(tau, ns.beta0, ns.beta1, ns.beta2, ns.lambda);
    checkNear(ana_fwd, num_fwd, 1e-7, "Nelson-Siegel analytic forward matches d/dtau[tau*r(tau)]");

    // 4. Sovereign Yield Curve workbook extraction
    auto sovereign_wb = fiskal::data::createSampleDataset(fiskal::data::SampleDatasetId::SovereignYieldMacro);
    std::vector<double> wb_tenors, wb_yields;
    bool extracted = extractYieldCurveFromWorkbook(sovereign_wb, wb_tenors, wb_yields);
    check(extracted && wb_tenors.size() >= 4, "Extracted sovereign yield curve from sample workbook");
    auto ns_wb = fitNelsonSiegelCurve(wb_tenors, wb_yields);
    check(ns_wb.ok && std::isfinite(ns_wb.rmse_bps) && ns_wb.rmse_bps < 50.0,
          "Nelson-Siegel fits SovereignYieldMacro curve cleanly");
}

void testDecompositionAndSpectral() {
    using namespace fiskal::quant;

    // 1. HP Filter additive identity & smoothing property
    std::mt19937 rng(42);
    std::normal_distribution<double> noise(0.0, 2.0);
    std::vector<double> noisy(120);
    for (size_t t = 0; t < noisy.size(); ++t) {
        noisy[t] = 50.0 + 0.4 * static_cast<double>(t) + noise(rng);
    }
    auto hp = runHodrickPrescottFilter(noisy, 1600.0);
    check(hp.ok && hp.trend.size() == noisy.size(), "HP filter succeeded");
    double max_err = 0.0;
    double raw_rough = 0.0;
    double trd_rough = 0.0;
    for (size_t t = 0; t < noisy.size(); ++t) {
        max_err = std::max(max_err, std::abs((hp.trend[t] + hp.seasonal[t] + hp.remainder[t]) - noisy[t]));
        if (t > 0) {
            raw_rough += std::pow(noisy[t] - noisy[t - 1], 2.0);
            trd_rough += std::pow(hp.trend[t] - hp.trend[t - 1], 2.0);
        }
    }
    check(max_err < 1e-10, "HP filter exact additive identity trend + remainder == y");
    check(trd_rough < raw_rough * 0.25, "HP trend is substantially smoother than raw series");

    // 2. STL decomposition exact additive identity + seasonal recovery
    constexpr double kTwoPi = 6.28318530717958647692;
    std::vector<double> periodic(144);
    for (size_t t = 0; t < periodic.size(); ++t) {
        periodic[t] = 100.0 + 0.5 * static_cast<double>(t) + 12.0 * std::sin(kTwoPi * static_cast<double>(t) / 12.0);
    }
    auto stl = runStlDecomposition(periodic, 12);
    check(stl.ok && stl.seasonal.size() == periodic.size(), "STL decomposition succeeded");
    double stl_err = 0.0;
    double seas_err = 0.0;
    for (size_t t = 0; t < periodic.size(); ++t) {
        stl_err = std::max(stl_err, std::abs((stl.trend[t] + stl.seasonal[t] + stl.remainder[t]) - periodic[t]));
        double true_s = 12.0 * std::sin(kTwoPi * static_cast<double>(t) / 12.0);
        seas_err += std::abs(stl.seasonal[t] - true_s);
    }
    check(stl_err < 1e-10, "STL exact additive identity trend + seasonal + remainder == y");
    check(seas_err / static_cast<double>(periodic.size()) < 1.5,
          "STL accurately recovers period-12 seasonal sinusoid");

    // 3. FFT Spectral Periodogram detects dominant period-12 cycle
    auto spec = computeSpectralPeriodogram(periodic);
    check(spec.ok && !spec.top_cycles.empty(), "FFT spectral periodogram succeeded");
    checkNear(spec.top_cycles.front().period, 12.0, 1.0,
              "FFT periodogram recovers dominant cycle near period 12");
}

void testHmmPeltAndAnomalies() {
    using namespace fiskal::quant;

    // 1. Gaussian HMM on 2-regime synthetic return sequence (calm vs volatile)
    std::mt19937 rng(1337);
    std::normal_distribution<double> calm_dist(0.0012, 0.004);
    std::normal_distribution<double> crisis_dist(-0.0035, 0.032);
    std::vector<double> rets(240);
    for (size_t t = 0; t < 120; ++t) rets[t] = calm_dist(rng);
    for (size_t t = 120; t < 240; ++t) rets[t] = crisis_dist(rng);

    auto hmm = fitGaussianHmm(rets, 2, 80);
    check(hmm.converged && hmm.viterbi_states.size() == rets.size(), "Gaussian HMM fit succeeded");
    check(hmm.state_vols[0] < hmm.state_vols[1], "HMM orders regimes from low-vol to high-vol");

    // Verify stochastic matrix & posterior probability normalization
    for (int i = 0; i < 2; ++i) {
        double row_sum = hmm.transition_matrix[i][0] + hmm.transition_matrix[i][1];
        checkNear(row_sum, 1.0, 1e-9, "HMM transition matrix row sums to 1");
    }
    for (size_t t = 0; t < rets.size(); ++t) {
        double psum = hmm.posterior_probs[0][t] + hmm.posterior_probs[1][t];
        checkNear(psum, 1.0, 1e-9, "HMM posterior probabilities sum to 1");
    }

    int correct = 0;
    for (size_t t = 0; t < 120; ++t) {
        if (hmm.viterbi_states[t] == 0) ++correct;
    }
    for (size_t t = 120; t < 240; ++t) {
        if (hmm.viterbi_states[t] == 1) ++correct;
    }
    double accuracy = static_cast<double>(correct) / static_cast<double>(rets.size());
    check(accuracy > 0.85, "HMM Viterbi accurately separates calm vs crisis regimes (>85%)");

    // 2. PELT Change-Point Detection on sharp mean-shift series
    std::normal_distribution<double> unit_noise(0.0, 0.35);
    std::vector<double> step_series(160);
    for (size_t t = 0; t < 80; ++t) step_series[t] = 10.0 + unit_noise(rng);
    for (size_t t = 80; t < 160; ++t) step_series[t] = 15.0 + unit_noise(rng);

    auto pelt = detectChangePointsPelt(step_series, 1.5, 12);
    check(pelt.ok && !pelt.indices.empty(), "PELT detects structural change-point");
    bool near_80 = false;
    for (size_t cp : pelt.indices) {
        if (cp >= 75 && cp <= 85) near_80 = true;
    }
    check(near_80, "PELT localizes true step break near index 80");

    // 3. MAD Z-Score & CUSUM anomaly detection
    std::vector<double> anom_series(120);
    for (size_t t = 0; t < 120; ++t) anom_series[t] = 0.01 * unit_noise(rng);
    anom_series[45] = 0.25; // massive isolated spike
    for (size_t t = 90; t < 120; ++t) anom_series[t] += 0.015; // sustained positive drift

    auto anom = detectAnomaliesMadCusum(anom_series, 3.5, 0.5, 4.0);
    check(anom.ok, "MAD/CUSUM anomaly detector succeeded");
    bool found_spike = false;
    for (size_t idx : anom.mad_anomaly_indices) {
        if (idx == 45) found_spike = true;
    }
    check(found_spike, "Modified MAD Z-score detects injected spike at index 45");
    check(!anom.cusum_anomaly_indices.empty(), "CUSUM detects sustained positive shift");
}

void testTechnicalIndicatorsAndBacktester() {
    using namespace fiskal::quant;

    auto wb = fiskal::data::createSampleDataset(fiskal::data::SampleDatasetId::MultiAssetBasket);
    check(!wb.sheets.empty(), "MultiAssetBasket sample loaded");
    const auto& sheet = wb.sheets.front();
    const auto& prices = sheet.columns[1].numeric_values; // SPY-like equity series
    const auto& dates = sheet.columns[0].raw_values;

    auto tech = computeTechnicalIndicators(prices, 12, 26, 14, 20, 2.0);
    check(tech.ok && tech.rsi.size() == prices.size(), "Technical indicators computed");
    for (size_t i = 0; i < prices.size(); ++i) {
        check(std::isfinite(tech.ema_fast[i]) && std::isfinite(tech.ema_slow[i]), "EMA finite");
        check(std::isfinite(tech.macd_line[i]) && std::isfinite(tech.macd_signal[i]), "MACD finite");
        check(std::isfinite(tech.rsi[i]) && tech.rsi[i] >= 0.0 && tech.rsi[i] <= 100.0,
              "RSI strictly within [0, 100]");
        check(tech.bb_lower[i] <= tech.bb_mid[i] + 1e-12 && tech.bb_mid[i] <= tech.bb_upper[i] + 1e-12,
              "Bollinger band ordering lower <= mid <= upper");
        check(std::isfinite(tech.atr[i]) && tech.atr[i] >= 0.0, "ATR finite and non-negative");
    }

    // Exercise all 4 strategy rules
    const BacktestStrategyKind kinds[] = {
        BacktestStrategyKind::EmaCrossover,
        BacktestStrategyKind::RsiMeanReversion,
        BacktestStrategyKind::PairsZScore,
        BacktestStrategyKind::BollingerBreakout
    };
    for (auto kind : kinds) {
        BacktestConfig cfg;
        cfg.strategy = kind;
        cfg.allow_short = (kind == BacktestStrategyKind::PairsZScore);
        cfg.commission_bps = 5.0;
        cfg.slippage_bps = 5.0;
        cfg.initial_capital = 100000.0;

        auto bt = runStrategyBacktest(prices, dates, cfg);
        check(bt.ok, std::string("Backtest succeeded for ") + backtestStrategyLabel(kind));
        check(bt.strategy_equity.size() == prices.size(), "Equity curve length matches price bars");
        check(std::isfinite(bt.strategy_perf.cagr) && std::isfinite(bt.strategy_perf.sharpe) &&
              std::isfinite(bt.strategy_perf.max_drawdown),
              "Backtest performance metrics finite");
        check(bt.total_costs_usd >= 0.0, "Transaction costs non-negative");
        check(bt.total_trades == static_cast<int>(bt.trades.size()), "Trade count matches trade log");
        for (double eq : bt.strategy_equity) {
            check(std::isfinite(eq) && eq > 0.0, "Equity curve strictly positive and finite");
        }
    }
}

} // namespace

int main() {
    testBlackScholesAndGreeks();
    testImpliedVolBinomialAndSmile();
    testBondsAndNelsonSiegel();
    testDecompositionAndSpectral();
    testHmmPeltAndAnomalies();
    testTechnicalIndicatorsAndBacktester();

    if (g_failures == 0) {
        std::cout << "All Phase 5 unit tests passed.\n";
        return 0;
    }
    std::cerr << g_failures << " Phase 5 unit test(s) failed.\n";
    return 1;
}
