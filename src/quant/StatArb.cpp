#include "quant/StatArb.h"

#include "quant/Econometrics.h"
#include "quant/MathUtils.h"

#include <Eigen/Dense>

#include <algorithm>
#include <array>
#include <cmath>

namespace fiskal::quant {

namespace {

// MacKinnon (2010) 2-variable Engle-Granger cointegration p-value table (constant, N=2)
double approxEngleGrangerPValue(double tau) noexcept {
    static constexpr std::array<double, 9> kP = {
        0.001, 0.005, 0.01, 0.025, 0.05, 0.10, 0.25, 0.50, 0.90
    };
    static constexpr std::array<double, 9> kTau = {
        -4.65, -4.15, -3.90, -3.60, -3.34, -3.04, -2.55, -2.02, -1.08
    };
    if (tau <= kTau.front()) return 0.0005;
    if (tau >= kTau.back()) return 0.95;
    for (size_t i = 0; i + 1 < kTau.size(); ++i) {
        if (tau >= kTau[i] && tau <= kTau[i + 1]) {
            const double w = (tau - kTau[i]) / (kTau[i + 1] - kTau[i]);
            const double lp = std::log(kP[i]) * (1.0 - w) + std::log(kP[i + 1]) * w;
            return std::clamp(std::exp(lp), 0.0001, 0.99);
        }
    }
    return 0.50;
}

std::vector<double> toDiffOrReturns(const std::vector<double>& s, size_t limit) {
    const size_t n = std::min(s.size(), limit);
    if (n < 2) return {};
    bool all_pos = true;
    for (size_t i = 0; i < n; ++i) {
        if (!std::isfinite(s[i])) return {};
        if (s[i] <= 0.0) {
            all_pos = false;
            break;
        }
    }
    std::vector<double> out(n - 1);
    for (size_t i = 1; i < n; ++i) {
        out[i - 1] = all_pos ? std::log(s[i] / s[i - 1]) : (s[i] - s[i - 1]);
    }
    return out;
}

} // namespace

// Granger "causality" (predictive precedence, not actual causation, despite how the slide deck phrases it)
GrangerTestResult runGrangerCausality(const std::string& x_name,
                                      const std::vector<double>& x_series,
                                      const std::string& y_name,
                                      const std::vector<double>& y_series,
                                      int lags) {
    GrangerTestResult res;
    res.cause_name = x_name;
    res.effect_name = y_name;
    const size_t n = std::min(x_series.size(), y_series.size());
    const int p = std::clamp(lags, 1, static_cast<int>(std::max<size_t>(1, n / 6)));
    res.lags = p;
    if (n <= static_cast<size_t>(2 * p + 6)) return res;
    for (size_t i = 0; i < n; ++i) {
        if (!std::isfinite(x_series[i]) || !std::isfinite(y_series[i])) return res;
    }

    const size_t rows = n - static_cast<size_t>(p);
    Eigen::VectorXd yt(static_cast<Eigen::Index>(rows));
    Eigen::MatrixXd X_rest(static_cast<Eigen::Index>(rows), p + 1);
    Eigen::MatrixXd X_unrest(static_cast<Eigen::Index>(rows), 2 * p + 1);

    for (size_t r = 0; r < rows; ++r) {
        const size_t t = r + static_cast<size_t>(p);
        yt(static_cast<Eigen::Index>(r)) = y_series[t];
        X_rest(static_cast<Eigen::Index>(r), 0) = 1.0;
        X_unrest(static_cast<Eigen::Index>(r), 0) = 1.0;
        for (int k = 1; k <= p; ++k) {
            const double yl = y_series[t - static_cast<size_t>(k)];
            const double xl = x_series[t - static_cast<size_t>(k)];
            X_rest(static_cast<Eigen::Index>(r), k) = yl;
            X_unrest(static_cast<Eigen::Index>(r), k) = yl;
            X_unrest(static_cast<Eigen::Index>(r), p + k) = xl;
        }
    }

    const OlsResult ols_r = solveOls(X_rest, yt);
    const OlsResult ols_u = solveOls(X_unrest, yt);
    if (!ols_r.ok || !ols_u.ok) return res;

    const double rss_r = ols_r.residuals.squaredNorm();
    const double rss_u = std::max(ols_u.residuals.squaredNorm(), 1e-24);
    const double df_u = static_cast<double>(rows - static_cast<size_t>(2 * p + 1));
    if (df_u <= 1.0) return res;

    const double f_stat = std::max(0.0, ((rss_r - rss_u) / static_cast<double>(p)) / (rss_u / df_u));
    res.f_stat = f_stat;
    // Wald chi2(p) = p * F_stat survival function
    res.p_value = chiSquareSurvival(f_stat * static_cast<double>(p), static_cast<double>(p));
    res.causes_5pct = (res.p_value < 0.05);
    res.ok = true;
    return res;
}

CrossCorrelationResult computeCrossCorrelation(const std::string& x_name,
                                               const std::vector<double>& x_series,
                                               const std::string& y_name,
                                               const std::vector<double>& y_series,
                                               int max_lag) {
    CrossCorrelationResult res;
    res.x_name = x_name;
    res.y_name = y_name;
    const size_t n = std::min(x_series.size(), y_series.size());
    if (n < 10) return res;
    for (size_t i = 0; i < n; ++i) {
        if (!std::isfinite(x_series[i]) || !std::isfinite(y_series[i])) return res;
    }

    const int L = std::clamp(max_lag, 1, static_cast<int>(n / 3));
    double mx = 0.0, my = 0.0;
    for (size_t i = 0; i < n; ++i) {
        mx += x_series[i];
        my += y_series[i];
    }
    mx /= static_cast<double>(n);
    my /= static_cast<double>(n);

    double sxx = 0.0, syy = 0.0;
    for (size_t i = 0; i < n; ++i) {
        sxx += (x_series[i] - mx) * (x_series[i] - mx);
        syy += (y_series[i] - my) * (y_series[i] - my);
    }
    const double denom = std::sqrt(std::max(sxx * syy, 1e-24));
    res.conf_bound = 1.95996398454 / std::sqrt(static_cast<double>(n));

    double best_abs = -1.0;
    for (int lag = -L; lag <= L; ++lag) {
        double num = 0.0;
        for (size_t t = 0; t < n; ++t) {
            const int yt_idx = static_cast<int>(t) + lag;
            if (yt_idx >= 0 && yt_idx < static_cast<int>(n)) {
                num += (x_series[t] - mx) * (y_series[static_cast<size_t>(yt_idx)] - my);
            }
        }
        const double corr = std::clamp(num / denom, -1.0, 1.0);
        res.lags.push_back(lag);
        res.values.push_back(corr);
        if (std::abs(corr) > best_abs) {
            best_abs = std::abs(corr);
            res.peak_lag = lag;
            res.peak_corr = corr;
        }
    }

    res.ok = true;
    return res;
}

PairCointegrationResult runEngleGrangerCointegration(const std::string& name_y,
                                                     const std::vector<double>& price_y,
                                                     const std::string& name_x,
                                                     const std::vector<double>& price_x,
                                                     int granger_lags) {
    PairCointegrationResult res;
    res.asset_a = name_y;
    res.asset_b = name_x;
    const size_t n = std::min(price_y.size(), price_x.size());
    if (n < 20) return res;
    for (size_t i = 0; i < n; ++i) {
        if (!std::isfinite(price_y[i]) || !std::isfinite(price_x[i])) return res;
    }

    // Step 1: Cointegrating OLS regression Y_t = alpha + beta * X_t + u_t
    Eigen::MatrixXd X(static_cast<Eigen::Index>(n), 2);
    Eigen::VectorXd Y(static_cast<Eigen::Index>(n));
    for (size_t i = 0; i < n; ++i) {
        X(static_cast<Eigen::Index>(i), 0) = 1.0;
        X(static_cast<Eigen::Index>(i), 1) = price_x[i];
        Y(static_cast<Eigen::Index>(i)) = price_y[i];
    }
    const double x_mean = X.col(1).mean();
    if ((X.col(1).array() - x_mean).square().sum() <= 1e-18) return res;

    const OlsResult ols = solveOls(X, Y);
    if (!ols.ok) return res;

    res.intercept_alpha = ols.beta(0);
    res.hedge_ratio_beta = ols.beta(1);
    res.spread.resize(n);
    double s_mean = 0.0;
    for (size_t i = 0; i < n; ++i) {
        res.spread[i] = ols.residuals(static_cast<Eigen::Index>(i));
        s_mean += res.spread[i];
    }
    s_mean /= static_cast<double>(n);
    double s_var = 0.0;
    for (double v : res.spread) s_var += (v - s_mean) * (v - s_mean);
    const double spread_sigma = std::sqrt(std::max(s_var / static_cast<double>(n - 1), 1e-18));

    res.zscore_series.resize(n);
    for (size_t i = 0; i < n; ++i) {
        res.zscore_series[i] = (res.spread[i] - s_mean) / spread_sigma;
    }
    res.current_zscore = res.zscore_series.back();

    // Step 2: ADF test on cointegrating residual u_t with Engle-Granger critical values
    const auto adf = runAdfTest(res.spread, false);
    if (!adf.ok) return res;
    res.eg_adf_stat = adf.statistic;
    res.eg_pvalue = approxEngleGrangerPValue(adf.statistic);
    res.cointegrated_5pct = (res.eg_pvalue < 0.05);

    // Step 3: Ornstein-Uhlenbeck half-life via delta_s_t = c + theta * s_{t-1} + eps
    Eigen::MatrixXd Xou(static_cast<Eigen::Index>(n - 1), 2);
    Eigen::VectorXd You(static_cast<Eigen::Index>(n - 1));
    for (size_t i = 1; i < n; ++i) {
        Xou(static_cast<Eigen::Index>(i - 1), 0) = 1.0;
        Xou(static_cast<Eigen::Index>(i - 1), 1) = res.spread[i - 1];
        You(static_cast<Eigen::Index>(i - 1)) = res.spread[i] - res.spread[i - 1];
    }
    const OlsResult ou_reversion = solveOls(Xou, You);
    if (ou_reversion.ok) {
        res.ou_theta = ou_reversion.beta(1);
        // Non-negative theta means the spread diverges: less stat-arb, more unhedged prayer
        if (res.ou_theta < -1e-6) {
            res.ou_half_life = -std::log(2.0) / res.ou_theta;
        }
    }

    // Step 4: Return correlation & bidirectional Granger causality on stationary returns
    const auto ry = toDiffOrReturns(price_y, n);
    const auto rx = toDiffOrReturns(price_x, n);
    if (ry.size() >= 10 && rx.size() == ry.size()) {
        double m1 = 0.0, m2 = 0.0;
        for (size_t i = 0; i < ry.size(); ++i) {
            m1 += ry[i];
            m2 += rx[i];
        }
        m1 /= static_cast<double>(ry.size());
        m2 /= static_cast<double>(ry.size());
        double s1 = 0.0, s2 = 0.0, c12 = 0.0;
        for (size_t i = 0; i < ry.size(); ++i) {
            s1 += (ry[i] - m1) * (ry[i] - m1);
            s2 += (rx[i] - m2) * (rx[i] - m2);
            c12 += (ry[i] - m1) * (rx[i] - m2);
        }
        res.return_corr = std::clamp(c12 / std::sqrt(std::max(s1 * s2, 1e-24)), -1.0, 1.0);
        res.granger_a_to_b = runGrangerCausality(name_y, ry, name_x, rx, granger_lags);
        res.granger_b_to_a = runGrangerCausality(name_x, rx, name_y, ry, granger_lags);
    }

    res.ok = true;
    return res;
}

StatArbScanReport scanStatArbPairs(const std::vector<std::string>& asset_names,
                                   const std::vector<std::vector<double>>& price_series,
                                   int granger_lags) {
    StatArbScanReport rep;
    const size_t k = std::min(asset_names.size(), price_series.size());
    if (k < 2) {
        rep.error = "Need at least 2 numeric asset columns for Stat-Arb pairs scanning.";
        return rep;
    }

    for (size_t i = 0; i < k; ++i) {
        for (size_t j = i + 1; j < k; ++j) {
            auto pr = runEngleGrangerCointegration(asset_names[i], price_series[i],
                                                   asset_names[j], price_series[j], granger_lags);
            if (pr.ok) {
                pr.idx_a = static_cast<int>(i);
                pr.idx_b = static_cast<int>(j);
                rep.pairs.push_back(std::move(pr));
            }
        }
    }

    // Sort by p-value so the most convincingly data-mined pair floats to the top
    std::sort(rep.pairs.begin(), rep.pairs.end(),
              [](const PairCointegrationResult& a, const PairCointegrationResult& b) {
                  return a.eg_pvalue < b.eg_pvalue;
              });
    rep.ok = !rep.pairs.empty();
    if (!rep.ok) rep.error = "No valid pairs could be scanned (check data length).";
    return rep;
}

} // namespace fiskal::quant
