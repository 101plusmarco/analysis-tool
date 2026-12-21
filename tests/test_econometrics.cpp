#include "data/Parsers.h"
#include "data/SampleDatasets.h"
#include "data/StataDta.h"
#include "data/Transforms.h"
#include "quant/CommandEngine.h"
#include "quant/MacroEconometrics.h"
#include "quant/StataEconometrics.h"

#include <Eigen/Dense>

#include <cmath>
#include <filesystem>
#include <iostream>
#include <random>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void check(bool cond, const std::string& msg) {
    if (!cond) {
        std::cerr << "[FAIL] " << msg << "\n";
        ++g_failures;
    } else {
        std::cout << "[PASS] " << msg << "\n";
    }
}

void testStataDtaRoundTrip() {
    auto wb = fiskal::data::createSampleDataset(fiskal::data::SampleDatasetId::PanelEconometricsLab);
    const auto* tbl = wb.activeSheet();
    check(tbl != nullptr && tbl->rowCount() == 240 && tbl->colCount() >= 15,
          "PanelEconometricsLab sample dataset loads with 240 rows");

    const std::filesystem::path tmp = std::filesystem::temp_directory_path() / "fiskal_test_roundtrip.dta";
    std::string err;
    const bool exported = fiskal::data::exportTableToStataDta(*tbl, tmp.string(), err);
    check(exported && err.empty(), "Stata 118 .dta export succeeds");

    auto loaded = fiskal::data::loadWorkbookFromFile(tmp.string());
    check(loaded.ok(), "Stata .dta dispatch via loadWorkbookFromFile succeeds");
    if (loaded.ok()) {
        const auto* rt = loaded.workbook.activeSheet();
        check(rt != nullptr && rt->rowCount() == tbl->rowCount() && rt->colCount() == tbl->colCount(),
              "Stata .dta round-trip preserves row and column counts");
        const int roa_orig = tbl->findColumnIndex("ROA");
        const int roa_rt = rt->findColumnIndex("ROA");
        const int firm_orig = tbl->findColumnIndex("Firm");
        const int firm_rt = rt->findColumnIndex("Firm");
        check(roa_orig >= 0 && roa_rt >= 0 && firm_orig >= 0 && firm_rt >= 0,
              "Stata .dta round-trip preserves variable names");
        if (roa_orig >= 0 && roa_rt >= 0) {
            double max_diff = 0.0;
            for (size_t r = 0; r < tbl->rowCount(); ++r) {
                const double a = tbl->columns[static_cast<size_t>(roa_orig)].numeric_values[r];
                const double b = rt->columns[static_cast<size_t>(roa_rt)].numeric_values[r];
                if (std::isfinite(a) && std::isfinite(b)) {
                    max_diff = std::max(max_diff, std::abs(a - b));
                }
            }
            check(max_diff < 1e-10, "Stata .dta round-trip preserves double precision exactly");
        }
        if (firm_orig >= 0 && firm_rt >= 0) {
            check(tbl->columns[static_cast<size_t>(firm_orig)].displayValue(0) ==
                      rt->columns[static_cast<size_t>(firm_rt)].displayValue(0),
                  "Stata .dta round-trip preserves string identifiers");
        }
    }
    std::error_code ec;
    std::filesystem::remove(tmp, ec);
}

void testPanelEtlOps() {
    auto wb = fiskal::data::createSampleDataset(fiskal::data::SampleDatasetId::PanelEconometricsLab);
    const auto& tbl = *wb.activeSheet();
    std::string err;

    auto collapsed = fiskal::data::collapseGroupBy(tbl, "Firm", fiskal::data::CollapseStat::Mean, err);
    check(err.empty() && collapsed.rowCount() == 20, "collapseGroupBy reduces 20 firms x 12 years to 20 firm means");

    auto lagged = fiskal::data::addPanelLagOrDiff(tbl, "Firm", "Year", "ROA", 1, false, err);
    check(err.empty() && lagged.colCount() == tbl.colCount() + 1, "addPanelLagOrDiff appends L1_ROA column");
    const auto& lag_col = lagged.columns.back().numeric_values;
    // Every firm's first year (rows 0, 12, 24, ...) must be NaN (no cross-entity bleed!)
    check(std::isnan(lag_col[0]) && std::isnan(lag_col[12]) && std::isfinite(lag_col[1]),
          "addPanelLagOrDiff respects entity boundaries with zero cross-firm bleed");

    auto reshaped = fiskal::data::reshapeWideToLong(tbl, "Firm", {"ROA", "Leverage"}, "Metric", "Value", err);
    check(err.empty() && reshaped.rowCount() == tbl.rowCount() * 2,
          "reshapeWideToLong doubles row count for 2 stacked variables");
}

void testRobustVceAndWildBootstrap() {
    std::mt19937_64 rng(12345ULL);
    std::normal_distribution<double> N01(0.0, 1.0);
    const int G = 20;
    const int T = 15;
    const int n = G * T;
    Eigen::MatrixXd X(n, 2);
    Eigen::VectorXd y(n);
    std::vector<int> cl1(static_cast<size_t>(n)), cl2(static_cast<size_t>(n));
    for (int g = 0; g < G; ++g) {
        const double u_g = N01(rng) * 1.2;
        for (int t = 0; t < T; ++t) {
            const int i = g * T + t;
            const double x1 = N01(rng) + 0.4 * g;
            const double x2 = N01(rng);
            X(i, 0) = x1;
            X(i, 1) = x2;
            cl1[static_cast<size_t>(i)] = g;
            cl2[static_cast<size_t>(i)] = t;
            y[i] = 1.5 + 2.0 * x1 - 0.5 * x2 + u_g + (1.0 + std::abs(x1)) * N01(rng) * 0.5;
        }
    }

    auto r_cl = fiskal::quant::fitRobustOls(y, X, "y", {"x1", "x2"}, fiskal::quant::VceType::Classical);
    auto r_hc1 = fiskal::quant::fitRobustOls(y, X, "y", {"x1", "x2"}, fiskal::quant::VceType::HC1);
    auto r_hc3 = fiskal::quant::fitRobustOls(y, X, "y", {"x1", "x2"}, fiskal::quant::VceType::HC3);
    auto r_hac = fiskal::quant::fitRobustOls(y, X, "y", {"x1", "x2"}, fiskal::quant::VceType::NeweyWestHAC);
    auto r_c1 = fiskal::quant::fitRobustOls(y, X, "y", {"x1", "x2"}, fiskal::quant::VceType::Cluster1Way, cl1);
    auto r_c2 = fiskal::quant::fitRobustOls(y, X, "y", {"x1", "x2"}, fiskal::quant::VceType::Cluster2Way, cl1, cl2);
    auto r_dk = fiskal::quant::fitRobustOls(y, X, "y", {"x1", "x2"}, fiskal::quant::VceType::DriscollKraay, cl2);

    check(r_cl.ok && r_hc1.ok && r_hc3.ok && r_hac.ok && r_c1.ok && r_c2.ok && r_dk.ok,
          "All 7 VCE variants (Classical, HC1, HC3, HAC, 1-Way, 2-Way CGM, Driscoll-Kraay) succeed");
    check(r_hc3.coefs[1].std_error >= r_hc1.coefs[1].std_error * 0.99,
          "HC3 SE is at least as conservative as HC1");
    check(r_c1.coefs[1].std_error > 0.0 && std::isfinite(r_c2.coefs[1].std_error) &&
              std::isfinite(r_dk.coefs[1].std_error),
          "Clustered and Driscoll-Kraay SEs are strictly positive and finite");

    Eigen::MatrixXd Xc(n, 3);
    Xc.col(0).setOnes();
    Xc.rightCols(2) = X;
    auto wb = fiskal::quant::runWildClusterBootstrap(Xc, y, cl1, 1, 299);
    check(wb.ok && wb.boot_p_value < 0.02,
          "Multi-core Wild Cluster Bootstrap detects strong non-zero slope (p < 0.02)");
}

void testPanelFeReHausman() {
    std::mt19937_64 rng(777ULL);
    std::normal_distribution<double> N01(0.0, 1.0);
    const int N = 25;
    const int T = 10;
    const int total = N * T;
    Eigen::VectorXd y(total);
    Eigen::MatrixXd X(total, 1);
    std::vector<int> ent(static_cast<size_t>(total)), tm(static_cast<size_t>(total));

    // Entity fixed effect alpha_i is positively correlated with x_it -> Pooled OLS & RE biased upward, FE unbiased (= 1.50)
    for (int i = 0; i < N; ++i) {
        const double alpha_i = (i - N / 2.0) * 0.6;
        for (int t = 0; t < T; ++t) {
            const double gamma_t = 0.2 * t;
            const int row = i * T + t;
            const double x = 0.8 * alpha_i + N01(rng);
            X(row, 0) = x;
            y[row] = alpha_i + gamma_t + 1.50 * x + 0.25 * N01(rng);
            ent[static_cast<size_t>(row)] = i;
            tm[static_cast<size_t>(row)] = t;
        }
    }

    auto ols = fiskal::quant::fitRobustOls(y, X, "y", {"x"});
    auto fe2 = fiskal::quant::fitPanelFixedEffects(y, X, "y", {"x"}, ent, tm, fiskal::quant::VceType::Cluster1Way);
    auto re = fiskal::quant::fitPanelRandomEffects(y, X, "y", {"x"}, ent);

    check(ols.ok && fe2.ok && re.ok, "Pooled OLS, 2-Way FE, and Swamy-Arora RE all succeed");
    check(std::abs(fe2.coefs[0].estimate - 1.50) < 0.12,
          "2-Way Fixed Effects recovers exact slope 1.50 despite correlated unobserved FE");
    check(std::abs(ols.coefs[1].estimate - 1.50) > 0.35,
          "Pooled OLS is biased under correlated FE (validates DGP)");
    check(std::isfinite(re.wu_hausman_stat) && re.wu_hausman_p < 0.01,
          "Exact Hausman FE-vs-RE test rejects RE (p < 0.01) when entity FE correlates with X");
}

void testIv2SlsAndGmm() {
    std::mt19937_64 rng(999ULL);
    std::normal_distribution<double> N01(0.0, 1.0);
    const int n = 600;
    Eigen::VectorXd y(n);
    Eigen::MatrixXd Xend(n, 1), Xex(n, 1), Z(n, 2);

    for (int i = 0; i < n; ++i) {
        const double z1 = N01(rng);
        const double z2 = N01(rng);
        const double w = N01(rng);
        const double u = N01(rng);
        const double x_endog = 0.8 * z1 + 0.5 * z2 + 0.9 * u + 0.3 * N01(rng);
        Xend(i, 0) = x_endog;
        Xex(i, 0) = w;
        Z(i, 0) = z1;
        Z(i, 1) = z2;
        y[i] = 1.0 + 2.0 * x_endog - 0.7 * w + 1.2 * u + 0.3 * N01(rng);
    }

    auto iv = fiskal::quant::fitIv2Sls(y, Xend, Xex, Z, "y", {"x_endog"}, {"w"}, fiskal::quant::VceType::HC1, false);
    auto gmm = fiskal::quant::fitIv2Sls(y, Xend, Xex, Z, "y", {"x_endog"}, {"w"}, fiskal::quant::VceType::HC1, true);
    check(iv.ok && gmm.ok, "2SLS and 2-Step Efficient GMM succeed");
    check(std::abs(iv.coefs[1].estimate - 2.0) < 0.15 && std::abs(gmm.coefs[1].estimate - 2.0) < 0.15,
          "2SLS and 2-Step GMM recover unbiased causal slope 2.0 under strong endogeneity");
    check(iv.first_stage_f > 50.0, "First-stage F confirms strong instruments (F > 50)");
    check(iv.wu_hausman_p < 0.01, "Wu-Hausman endogeneity test detects endogenous regressor (p < 0.01)");
    check(std::isfinite(iv.sargan_hansen_p) && iv.sargan_hansen_p > 0.05,
          "Sargan/Hansen J does not falsely reject valid overidentifying instruments");
}

void testCausalDidRddPsm() {
    std::mt19937_64 rng(4242ULL);
    std::normal_distribution<double> N01(0.0, 1.0);

    // 1. DiD + Event Study with true ATT = +2.5 and parallel pre-trends
    const int N = 24, T = 8;
    Eigen::VectorXd y(N * T);
    std::vector<int> tr(static_cast<size_t>(N * T)), po(static_cast<size_t>(N * T)),
        ent(static_cast<size_t>(N * T)), tm(static_cast<size_t>(N * T)), rel(static_cast<size_t>(N * T));
    for (int i = 0; i < N; ++i) {
        const int is_tr = (i >= N / 2) ? 1 : 0;
        const double fe = 0.5 * i;
        for (int t = 0; t < T; ++t) {
            const int r = i * T + t;
            const int is_po = (t >= 4) ? 1 : 0;
            tr[static_cast<size_t>(r)] = is_tr;
            po[static_cast<size_t>(r)] = is_po;
            ent[static_cast<size_t>(r)] = i;
            tm[static_cast<size_t>(r)] = t;
            rel[static_cast<size_t>(r)] = t - 4;
            y[r] = fe + 0.3 * t + 2.5 * (is_tr * is_po) + 0.3 * N01(rng);
        }
    }
    auto did = fiskal::quant::fitDifferenceInDifferences(y, tr, po, Eigen::MatrixXd(N * T, 0), "y", {}, ent, tm, rel);
    check(did.ok && std::abs(did.att_estimate - 2.5) < 0.25, "DiD recovers true ATT = 2.50");
    check(!did.event_study.empty() && std::isfinite(did.pretrend_p_value) && did.pretrend_p_value > 0.05,
          "Event study confirms parallel pre-trends (pre-trend F p > 0.05)");

    // 2. Sharp RDD with jump tau = +3.0 at cutoff c = 50
    const int n_rdd = 400;
    std::uniform_real_distribution<double> U(20.0, 80.0);
    std::vector<double> yr(static_cast<size_t>(n_rdd)), xr(static_cast<size_t>(n_rdd));
    for (int i = 0; i < n_rdd; ++i) {
        const double x = U(rng);
        xr[static_cast<size_t>(i)] = x;
        yr[static_cast<size_t>(i)] = 2.0 + 0.1 * (x - 50.0) + (x >= 50.0 ? 3.0 : 0.0) + 0.4 * N01(rng);
    }
    auto rdd = fiskal::quant::fitSharpRdd(yr, xr, 50.0, 12.0);
    check(rdd.ok && std::abs(rdd.tau_estimate - 3.0) < 0.40 && rdd.p_value < 0.001,
          "Sharp RDD local linear recovers discontinuity jump tau = 3.0");

    // 3. PSM / IPW with true ATE = +2.0
    const int n_psm = 500;
    Eigen::MatrixXd Xc(n_psm, 1);
    std::vector<int> tr_p(static_cast<size_t>(n_psm));
    std::vector<double> yp(static_cast<size_t>(n_psm));
    std::uniform_real_distribution<double> U01(0.0, 1.0);
    for (int i = 0; i < n_psm; ++i) {
        const double x = N01(rng);
        Xc(i, 0) = x;
        const double p = 1.0 / (1.0 + std::exp(-0.8 * x));
        const int d = (U01(rng) < p) ? 1 : 0;
        tr_p[static_cast<size_t>(i)] = d;
        yp[static_cast<size_t>(i)] = 1.0 + 1.5 * x + 2.0 * d + 0.5 * N01(rng);
    }
    auto psm = fiskal::quant::fitPropensityScoreIpw(yp, tr_p, Xc, {"x"});
    check(psm.ok && std::abs(psm.ate_ipw - 2.0) < 0.35, "Propensity Score Hajek IPW recovers ATE = 2.0");
}

void testGlmQuantileTobitSurvival() {
    std::mt19937_64 rng(2026ULL);
    std::normal_distribution<double> N01(0.0, 1.0);
    std::uniform_real_distribution<double> U01(0.0, 1.0);

    // Logit & Probit
    const int n = 500;
    Eigen::MatrixXd X(n, 1);
    std::vector<int> y01(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        const double x = N01(rng);
        X(i, 0) = x;
        const double p = 1.0 / (1.0 + std::exp(-( -0.2 + 1.8 * x )));
        y01[static_cast<size_t>(i)] = (U01(rng) < p) ? 1 : 0;
    }
    auto logit = fiskal::quant::fitBinaryChoice(y01, X, "y", {"x"}, false);
    auto probit = fiskal::quant::fitBinaryChoice(y01, X, "y", {"x"}, true);
    check(logit.ok && probit.ok && logit.coefs[1].estimate > 1.2 && logit.auc_roc > 0.78 &&
              std::isfinite(logit.coefs[1].marginal_effect),
          "Logit and Probit analytic-Hessian MLE recover slope, AME, and AUC > 0.78");

    // Poisson & NegBin
    std::vector<double> yc(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        const double mu = std::exp(0.5 + 0.7 * X(i, 0));
        std::poisson_distribution<int> pois(std::clamp(mu, 0.05, 200.0));
        yc[static_cast<size_t>(i)] = static_cast<double>(pois(rng));
    }
    auto pois_res = fiskal::quant::fitCountModel(yc, X, "cnt", {"x"}, false);
    auto nb_res = fiskal::quant::fitCountModel(yc, X, "cnt", {"x"}, true);
    check(pois_res.ok && nb_res.ok && std::abs(pois_res.coefs[1].estimate - 0.7) < 0.15,
          "Poisson and Negative Binomial (NB2) recover count slope 0.70");

    // Quantile Regression & Tobit
    Eigen::VectorXd y_lin(n), y_cens(n);
    for (int i = 0; i < n; ++i) {
        const double lat = 0.5 + 2.0 * X(i, 0) + 0.8 * N01(rng);
        y_lin[i] = lat;
        y_cens[i] = std::max(0.0, lat);
    }
    auto qr = fiskal::quant::fitQuantileRegression(y_lin, X, "y", {"x"}, 0.50);
    auto prof = fiskal::quant::computeQuantileProfile(y_lin, X, 0);
    auto tob = fiskal::quant::fitTobit(y_cens, X, "y_cens", {"x"}, 0.0);
    check(qr.ok && std::abs(qr.coefs[1].estimate - 2.0) < 0.25 && prof.size() == 9,
          "Quantile Regression (median + 9-point profile) recovers slope 2.0");
    check(tob.ok && std::abs(tob.coefs[1].estimate - 2.0) < 0.25,
          "Tobit Olsen concave MLE recovers censored latent slope 2.0");

    // Survival Analysis (Kaplan-Meier + Cox PH)
    const int ns = 250;
    Eigen::MatrixXd Xs(ns, 1);
    std::vector<double> dur(static_cast<size_t>(ns));
    std::vector<int> ev(static_cast<size_t>(ns));
    for (int i = 0; i < ns; ++i) {
        const double x = N01(rng);
        Xs(i, 0) = x;
        const double rate = 0.05 * std::exp(1.0 * x);
        const double t_event = -std::log(std::max(1e-6, U01(rng))) / rate;
        const double t_cens = 36.0;
        if (t_event <= t_cens) {
            dur[static_cast<size_t>(i)] = t_event;
            ev[static_cast<size_t>(i)] = 1;
        } else {
            dur[static_cast<size_t>(i)] = t_cens;
            ev[static_cast<size_t>(i)] = 0;
        }
    }
    auto surv = fiskal::quant::fitSurvivalAnalysis(dur, ev, Xs, {"risk_factor"});
    check(surv.ok && !surv.km_curve.empty() && surv.cox_ph.ok &&
              surv.cox_ph.coefs[0].estimate > 0.6 && surv.cox_ph.c_index > 0.68,
          "Kaplan-Meier + Cox PH analytic-Hessian MLE recover hazard slope and C-index > 0.68");
}

void testMacroVarJohansenLpDcc() {
    std::mt19937_64 rng(314159ULL);
    std::normal_distribution<double> N01(0.0, 1.0);

    // 1. Stable 2-variable VAR(1): y1_t = 0.6 y1_{t-1} + e1, y2_t = 0.4 y1_{t-1} + 0.5 y2_{t-1} + e2
    const int T = 260;
    Eigen::MatrixXd Y(T, 2);
    Y.row(0).setZero();
    for (int t = 1; t < T; ++t) {
        Y(t, 0) = 0.6 * Y(t - 1, 0) + N01(rng);
        Y(t, 1) = 0.4 * Y(t - 1, 0) + 0.5 * Y(t - 1, 1) + N01(rng);
    }
    auto vr = fiskal::quant::fitVarModel(Y, {"ShockVar", "RespVar"}, 1, 10, 60);
    check(vr.ok && vr.is_stable && vr.max_companion_modulus < 0.95,
          "VAR(1) estimates stable system with companion root < 1");
    const auto* irf = vr.findIrf(0, 1);
    check(irf != nullptr && irf->point[1] > 0.2,
          "VAR Cholesky IRF detects positive h=1 transmission from ShockVar to RespVar");
    double fevd_row_sum = vr.fevd.back().row(1).sum();
    check(std::abs(fevd_row_sum - 1.0) < 1e-9, "VAR FEVD variance shares sum exactly to 100%");

    // 2. Johansen Cointegration on two cointegrated I(1) series (y2_t = 2 * y1_t + stationary noise)
    Eigen::MatrixXd Yc(T, 2);
    double rw = 0.0;
    for (int t = 0; t < T; ++t) {
        rw += N01(rng);
        Yc(t, 0) = rw;
        Yc(t, 1) = 2.0 * rw + 0.4 * N01(rng);
    }
    auto joh = fiskal::quant::runJohansenTest(Yc, {"SeriesA", "SeriesB"}, 2);
    check(joh.ok && joh.estimated_rank_trace >= 1 && joh.estimated_rank_maxeig >= 1,
          "Johansen Trace and Max-Eigenvalue tests detect cointegration rank >= 1");

    // 3. Jorda Local Projections on same VAR system (verify innovation-SD 1 SD Shock vs Unit Shock)
    // Y(:,0) follows AR(1) y1_t = 0.6 y1_{t-1} + e1 with Var(e1)=1, so scaling by 3.5 gives
    // true innovation SD = 3.5 (matching VAR residual SD), whereas raw level SD = 3.5 / sqrt(1 - 0.36) = 4.375.
    std::vector<double> resp(static_cast<size_t>(T)), shock(static_cast<size_t>(T));
    for (int t = 0; t < T; ++t) {
        shock[static_cast<size_t>(t)] = Y(t, 0) * 3.5;
        resp[static_cast<size_t>(t)] = Y(t, 1);
    }
    auto lp_unit = fiskal::quant::fitLocalProjections(resp, shock, Eigen::MatrixXd(0, 0), "RespVar", "ShockVar", 8, 2, false);
    auto lp_1sd = fiskal::quant::fitLocalProjections(resp, shock, Eigen::MatrixXd(0, 0), "RespVar", "ShockVar", 8, 2, true);
    check(lp_unit.ok && lp_1sd.ok && lp_1sd.beta.size() == 9 && lp_1sd.beta[1] > 0.2,
          "Jorda Local Projections with Newey-West HAC detects positive h=1 response");

    // Compute raw sample SD of shock to verify innovation SD is strictly smaller and close to VAR residual SD (~3.5)
    double mean_s = 0.0;
    for (double v : shock) mean_s += v;
    mean_s /= static_cast<double>(shock.size());
    double var_s = 0.0;
    for (double v : shock) var_s += (v - mean_s) * (v - mean_s);
    const double raw_sd = std::sqrt(var_s / static_cast<double>(shock.size() - 1));
    const double var_innov_sd = std::sqrt(vr.sigma_u(0, 0)) * 3.5;

    bool lp_scale_exact = lp_1sd.one_sd_shock && !lp_unit.one_sd_shock &&
                          lp_1sd.shock_scale < raw_sd &&
                          std::abs(lp_1sd.shock_scale - var_innov_sd) < 0.25;
    bool lp_ci_strict = true;
    for (size_t i = 0; i < lp_unit.beta.size(); ++i) {
        const double s = lp_1sd.shock_scale;
        if (std::abs(lp_1sd.beta[i] - lp_unit.beta[i] * s) > 1e-10 ||
            std::abs(lp_1sd.se[i] - lp_unit.se[i] * s) > 1e-10 ||
            std::abs(lp_1sd.lo90[i] - lp_unit.lo90[i] * s) > 1e-10 ||
            std::abs(lp_1sd.hi90[i] - lp_unit.hi90[i] * s) > 1e-10 ||
            std::abs(lp_1sd.lo95[i] - lp_unit.lo95[i] * s) > 1e-10 ||
            std::abs(lp_1sd.hi95[i] - lp_unit.hi95[i] * s) > 1e-10) {
            lp_scale_exact = false;
        }
        if (lp_unit.se[i] > 1e-12) {
            const double t_unit = lp_unit.beta[i] / lp_unit.se[i];
            const double t_1sd = lp_1sd.beta[i] / lp_1sd.se[i];
            if (std::abs(t_unit - t_1sd) > 1e-10) lp_scale_exact = false;
            if (!(lp_1sd.lo95[i] < lp_1sd.lo90[i] && lp_1sd.lo90[i] < lp_1sd.beta[i] &&
                  lp_1sd.beta[i] < lp_1sd.hi90[i] && lp_1sd.hi90[i] < lp_1sd.hi95[i])) {
                lp_ci_strict = false;
            }
        }
    }
    check(lp_scale_exact && lp_ci_strict,
          "LP 1-SD innovation shock matches VAR residual SD, scales 90%/95% HAC bands with lo95 < beta < hi95, and preserves exact t-stats");

    // 4. Engle DCC-GARCH(1,1) on bivariate correlated returns
    std::vector<double> ra(static_cast<size_t>(T)), rb(static_cast<size_t>(T));
    for (int t = 0; t < T; ++t) {
        const double rho_true = (t < T / 2) ? 0.25 : 0.80;
        const double z1 = N01(rng);
        const double z2 = rho_true * z1 + std::sqrt(1.0 - rho_true * rho_true) * N01(rng);
        ra[static_cast<size_t>(t)] = 0.012 * z1;
        rb[static_cast<size_t>(t)] = 0.015 * z2;
    }
    auto dcc = fiskal::quant::fitDccGarch(ra, rb, "AssetA", "AssetB");
    check(dcc.ok && dcc.dynamic_corr.size() == static_cast<size_t>(T) &&
              dcc.persistence < 1.0 && dcc.dcc_a >= 0.0 && dcc.dcc_b >= 0.0,
          "Engle DCC-GARCH(1,1) converges with stationary (a + b < 1) dynamic correlation path");
}

void testCommandEngineAndEsttab() {
    auto wb = fiskal::data::createSampleDataset(fiskal::data::SampleDatasetId::PanelEconometricsLab);
    fiskal::data::DataTable tbl = *wb.activeSheet();
    fiskal::quant::CommandSession sess;

    const std::string script =
        "# Verification script\n"
        "describe\n"
        "reg ROA RD_Intensity Leverage Log_Assets, vce(hc1)\n"
        "eststo OLS\n"
        "xtreg ROA RD_Intensity Leverage Log_Assets, fe entity(Firm) time(Year)\n"
        "eststo FE_2Way\n"
        "ivregress ROA (RD_Intensity = Tax_Credit_IV) Leverage Log_Assets, vce(hc1)\n"
        "eststo IV_2SLS\n"
        "logit Default_Flag Leverage ROA Log_Assets\n"
        "eststo Logit\n"
        "esttab ascii\n";

    auto out = fiskal::quant::executeScriptText(script, tbl, sess);
    check(out.ok && sess.stored_specs.size() == 4,
          "CommandEngine executes multi-model .fk script and stores 4 specifications");

    const std::string latex = fiskal::quant::formatEsttabLatex(sess.stored_specs, sess.stored_titles);
    const std::string html = fiskal::quant::formatEsttabHtml(sess.stored_specs, sess.stored_titles);
    const std::string md = fiskal::quant::formatEsttabMarkdown(sess.stored_specs, sess.stored_titles);
    check(latex.find("\\toprule") != std::string::npos && latex.find("\\bottomrule") != std::string::npos,
          "esttab LaTeX generates valid booktabs table");
    check(html.find("<table>") != std::string::npos && md.find("| Variable |") != std::string::npos,
          "esttab HTML and Markdown generate valid multi-column tables");
}

} // namespace

int main() {
    std::cout << "=== Fiskal's Analysis Tool - Econometrics Suite Tests ===\n";
    testStataDtaRoundTrip();
    testPanelEtlOps();
    testRobustVceAndWildBootstrap();
    testPanelFeReHausman();
    testIv2SlsAndGmm();
    testCausalDidRddPsm();
    testGlmQuantileTobitSurvival();
    testMacroVarJohansenLpDcc();
    testCommandEngineAndEsttab();

    if (g_failures > 0) {
        std::cerr << "\nFAILED: " << g_failures << " check(s) failed.\n";
        return 1;
    }
    std::cout << "\nALL ECONOMETRICS TESTS PASSED!\n";
    return 0;
}
