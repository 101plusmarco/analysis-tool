#include "quant/Econometrics.h"

#include "quant/MathUtils.h"

#include <Eigen/Dense>

#include <algorithm>
#include <array>
#include <cmath>

namespace fiskal::quant {

namespace {

// MacKinnon (1994, 2010) asymptotic + finite-sample response surface critical values
void computeAdfCriticalValues(size_t n, bool include_trend, double& c1, double& c5, double& c10) {
    const double inv_n = 1.0 / static_cast<double>(std::max<size_t>(n, 10));
    const double inv_n2 = inv_n * inv_n;
    if (!include_trend) {
        // Constant only (nc=1)
        c1  = -3.43035 - 6.5393 * inv_n - 16.786 * inv_n2;
        c5  = -2.86154 - 2.8903 * inv_n - 4.234  * inv_n2;
        c10 = -2.56677 - 1.5384 * inv_n - 2.809  * inv_n2;
    } else {
        // Constant + linear trend (ct=1)
        c1  = -3.95877 - 9.0531 * inv_n - 28.428 * inv_n2;
        c5  = -3.41049 - 4.3904 * inv_n - 9.036  * inv_n2;
        c10 = -3.12705 - 2.5856 * inv_n - 3.925  * inv_n2;
    }
}

// Piecewise log-linear interpolation of MacKinnon ADF p-value table
double approxAdfPValue(double tau, bool include_trend) {
    // Anchor points (tau, p-value) from MacKinnon (1994)
    static constexpr std::array<double, 10> kP = {
        0.001, 0.005, 0.01, 0.025, 0.05, 0.10, 0.25, 0.50, 0.75, 0.95
    };
    static constexpr std::array<double, 10> kTauConst = {
        -4.07, -3.64, -3.43, -3.12, -2.86, -2.57, -2.08, -1.56, -1.01, -0.07
    };
    static constexpr std::array<double, 10> kTauTrend = {
        -4.53, -4.15, -3.96, -3.66, -3.41, -3.13, -2.67, -2.18, -1.69, -0.94
    };

    const auto& tau_anchors = include_trend ? kTauTrend : kTauConst;
    if (tau <= tau_anchors.front()) return 0.0005;
    if (tau >= tau_anchors.back()) return 0.99;

    for (size_t i = 0; i + 1 < tau_anchors.size(); ++i) {
        if (tau >= tau_anchors[i] && tau <= tau_anchors[i + 1]) {
            const double w = (tau - tau_anchors[i]) / (tau_anchors[i + 1] - tau_anchors[i]);
            const double log_p = std::log(kP[i]) * (1.0 - w) + std::log(kP[i + 1]) * w;
            return std::clamp(std::exp(log_p), 0.0001, 0.9999);
        }
    }
    // Unreachable unless tau is somehow neither here nor there; return a polite coin flip
    return 0.50;
}

double approxKpssPValue(double stat, bool trend_stationary) {
    static constexpr std::array<double, 4> kP = {0.10, 0.05, 0.025, 0.01};
    static constexpr std::array<double, 4> kLevelCrit = {0.347, 0.463, 0.574, 0.739};
    static constexpr std::array<double, 4> kTrendCrit = {0.119, 0.146, 0.176, 0.216};
    const auto& grid = trend_stationary ? kTrendCrit : kLevelCrit;

    if (stat <= grid.front()) {
        // Above 0.10 p-value (strongly stationary)
        const double ratio = std::clamp(stat / grid.front(), 0.0, 1.0);
        return std::clamp(0.10 + (1.0 - ratio) * 0.40, 0.10, 0.50);
    }
    if (stat >= grid.back()) return 0.005;
    for (size_t i = 0; i + 1 < grid.size(); ++i) {
        if (stat >= grid[i] && stat <= grid[i + 1]) {
            const double w = (stat - grid[i]) / (grid[i + 1] - grid[i]);
            return kP[i] * (1.0 - w) + kP[i + 1] * w;
        }
    }
    return 0.05;
}

} // namespace

std::vector<double> computeAcf(const std::vector<double>& y, int max_lag) {
    const size_t n = y.size();
    if (n < 3) return {};
    for (double v : y) {
        if (!std::isfinite(v)) return {};
    }
    const int L = std::clamp(max_lag, 1, static_cast<int>(n) - 1);

    double mean = 0.0;
    for (double v : y) mean += v;
    mean /= static_cast<double>(n);

    double c0 = 0.0;
    for (double v : y) {
        const double d = v - mean;
        c0 += d * d;
    }
    std::vector<double> acf(static_cast<size_t>(L + 1), 0.0);
    acf[0] = 1.0;
    if (c0 <= 1e-24) return acf;

    for (int k = 1; k <= L; ++k) {
        double ck = 0.0;
        for (size_t t = static_cast<size_t>(k); t < n; ++t) {
            ck += (y[t] - mean) * (y[t - static_cast<size_t>(k)] - mean);
        }
        acf[static_cast<size_t>(k)] = std::clamp(ck / c0, -1.0, 1.0);
    }
    return acf;
}

std::vector<double> computePacf(const std::vector<double>& y, int max_lag) {
    const auto acf = computeAcf(y, max_lag);
    if (acf.size() < 2) return acf;
    const size_t L = acf.size() - 1;

    std::vector<double> pacf(L + 1, 0.0);
    pacf[0] = 1.0;
    pacf[1] = acf[1];

    // Durbin-Levinson recursion
    std::vector<double> phi_prev(L + 1, 0.0);
    std::vector<double> phi_curr(L + 1, 0.0);
    phi_prev[1] = acf[1];

    for (size_t k = 2; k <= L; ++k) {
        double num = acf[k];
        double den = 1.0;
        for (size_t j = 1; j < k; ++j) {
            num -= phi_prev[j] * acf[k - j];
            den -= phi_prev[j] * acf[j];
        }
        if (std::abs(den) < 1e-12) {
            // Singular Toeplitz step; stop before the recursion invents alpha
            pacf[k] = 0.0;
            break;
        }
        const double phi_kk = std::clamp(num / den, -0.9999, 0.9999);
        pacf[k] = phi_kk;
        phi_curr[k] = phi_kk;
        for (size_t j = 1; j < k; ++j) {
            phi_curr[j] = phi_prev[j] - phi_kk * phi_prev[k - j];
        }
        phi_prev = phi_curr;
    }
    return pacf;
}

AdfTestResult runAdfTest(const std::vector<double>& y, bool include_trend, int max_lag) {
    AdfTestResult res;
    res.include_trend = include_trend;
    const size_t n = y.size();
    if (n < 12) return res;

    // First differences dy[t] = y[t+1] - y[t]
    std::vector<double> dy(n - 1);
    for (size_t i = 0; i + 1 < n; ++i) {
        dy[i] = y[i + 1] - y[i];
    }

    const int max_feasible = std::max(0, static_cast<int>(n / 3) - 3);
    // Schwert (1989) rule of thumb, the closest macroeconomists get to a physical constant
    int auto_max_lag = static_cast<int>(std::floor(12.0 * std::pow(static_cast<double>(n) / 100.0, 0.25)));
    auto_max_lag = std::clamp(auto_max_lag, 0, max_feasible);
    const int p_max = (max_lag >= 0) ? std::clamp(max_lag, 0, max_feasible) : auto_max_lag;

    double best_aic = std::numeric_limits<double>::infinity();
    int best_lag = 0;
    double best_tau = 0.0;
    size_t best_eff_n = n - 1;

    // Fixed common sample window across candidate lag lengths for valid AIC comparison
    const size_t start_idx = static_cast<size_t>(p_max);
    const size_t eff_n = dy.size() - start_idx;
    if (eff_n < 6) return res;

    for (int p = 0; p <= p_max; ++p) {
        const Eigen::Index k = (include_trend ? 3 : 2) + p;
        if (static_cast<Eigen::Index>(eff_n) <= k + 1) continue;

        Eigen::MatrixXd X(static_cast<Eigen::Index>(eff_n), k);
        Eigen::VectorXd target(static_cast<Eigen::Index>(eff_n));

        for (size_t row = 0; row < eff_n; ++row) {
            const size_t t = start_idx + row; // corresponds to dy[t] = y[t+1] - y[t]
            target(static_cast<Eigen::Index>(row)) = dy[t];
            Eigen::Index col = 0;
            X(static_cast<Eigen::Index>(row), col++) = 1.0; // constant
            if (include_trend) {
                X(static_cast<Eigen::Index>(row), col++) = static_cast<double>(t + 1);
            }
            // Lagged level y[t]
            X(static_cast<Eigen::Index>(row), col++) = y[t];
            for (int j = 1; j <= p; ++j) {
                X(static_cast<Eigen::Index>(row), col++) = dy[t - static_cast<size_t>(j)];
            }
        }

        const OlsResult ols = solveOls(X, target);
        if (!ols.ok) continue;

        const double sse = std::max(ols.residuals.squaredNorm(), 1e-24);
        const double aic = static_cast<double>(eff_n) * std::log(sse / static_cast<double>(eff_n)) +
                           2.0 * static_cast<double>(k);
        const Eigen::Index gamma_col = include_trend ? 2 : 1;
        if (aic < best_aic) {
            best_aic = aic;
            best_lag = p;
            best_tau = ols.t_stats(gamma_col);
            best_eff_n = eff_n;
        }
    }

    if (!std::isfinite(best_aic)) return res;

    computeAdfCriticalValues(best_eff_n, include_trend, res.crit_1pct, res.crit_5pct, res.crit_10pct);
    res.selected_lags = best_lag;
    res.statistic = best_tau;
    res.p_value = approxAdfPValue(best_tau, include_trend);
    res.stationary_5pct = (best_tau < res.crit_5pct);
    res.ok = true;
    return res;
}

KpssTestResult runKpssTest(const std::vector<double>& y, bool trend_stationary, int bandwidth) {
    KpssTestResult res;
    res.trend_stationary = trend_stationary;
    const size_t n = y.size();
    if (n < 10) return res;
    for (double v : y) {
        if (!std::isfinite(v)) return res;
    }

    if (trend_stationary) {
        res.crit_10pct = 0.119;
        res.crit_5pct = 0.146;
        res.crit_2_5pct = 0.176;
        res.crit_1pct = 0.216;
    } else {
        res.crit_10pct = 0.347;
        res.crit_5pct = 0.463;
        res.crit_2_5pct = 0.574;
        res.crit_1pct = 0.739;
    }

    Eigen::VectorXd yv = Eigen::Map<const Eigen::VectorXd>(y.data(), static_cast<Eigen::Index>(n));
    Eigen::VectorXd e(static_cast<Eigen::Index>(n));

    if (!trend_stationary) {
        e = yv.array() - yv.mean();
    } else {
        Eigen::MatrixXd X(static_cast<Eigen::Index>(n), 2);
        for (size_t i = 0; i < n; ++i) {
            X(static_cast<Eigen::Index>(i), 0) = 1.0;
            X(static_cast<Eigen::Index>(i), 1) = static_cast<double>(i + 1);
        }
        const OlsResult ols = solveOls(X, yv);
        if (!ols.ok) return res;
        e = ols.residuals;
    }

    // Partial sum process S_t = sum_{i=1}^t e_i
    double s_cum = 0.0;
    double s2_sum = 0.0;
    for (size_t i = 0; i < n; ++i) {
        s_cum += e(static_cast<Eigen::Index>(i));
        s2_sum += s_cum * s_cum;
    }

    // Newey-West Bartlett long-run variance estimator
    const int L = (bandwidth >= 0)
                      ? std::min(bandwidth, static_cast<int>(n) - 2)
                      : std::clamp(static_cast<int>(std::floor(4.0 * std::pow(static_cast<double>(n) / 100.0, 2.0 / 9.0))),
                                   1, static_cast<int>(n) - 2);
    res.bandwidth_lags = L;

    const double nd = static_cast<double>(n);
    double long_run_var = e.squaredNorm() / nd;
    for (int l = 1; l <= L; ++l) {
        const double w = 1.0 - static_cast<double>(l) / static_cast<double>(L + 1);
        double gamma_l = 0.0;
        for (size_t t = static_cast<size_t>(l); t < n; ++t) {
            gamma_l += e(static_cast<Eigen::Index>(t)) * e(static_cast<Eigen::Index>(t - static_cast<size_t>(l)));
        }
        long_run_var += 2.0 * w * (gamma_l / nd);
    }

    if (!std::isfinite(long_run_var)) return res;
    if (long_run_var <= 1e-24) {
        // Zero long-run variance: either a flat line or a suspiciously smooth fund track record
        res.statistic = 0.0;
        res.p_value = 0.50;
        res.stationary_5pct = true;
        res.ok = true;
        return res;
    }

    res.statistic = s2_sum / (nd * nd * long_run_var);
    if (!std::isfinite(res.statistic)) return res;
    res.p_value = approxKpssPValue(res.statistic, trend_stationary);
    res.stationary_5pct = (res.statistic < res.crit_5pct);
    res.ok = true;
    return res;
}

LjungBoxResult runLjungBoxTest(const std::vector<double>& residuals, int lags, int fitted_df) {
    LjungBoxResult res;
    const size_t n = residuals.size();
    if (n < 8) return res;
    for (double v : residuals) {
        if (!std::isfinite(v)) return res;
    }

    const int m = std::clamp(lags, 1, static_cast<int>(n / 3));
    const auto acf = computeAcf(residuals, m);
    if (acf.size() <= static_cast<size_t>(m)) return res;

    const double nd = static_cast<double>(n);
    double q = 0.0;
    for (int k = 1; k <= m; ++k) {
        const double r = acf[static_cast<size_t>(k)];
        q += (r * r) / (nd - static_cast<double>(k));
    }
    q *= nd * (nd + 2.0);

    const int df = std::max(1, m - fitted_df);
    res.lags = m;
    res.q_stat = q;
    res.p_value = chiSquareSurvival(q, static_cast<double>(df));
    res.autocorrelation_detected = (res.p_value < 0.05);
    res.ok = true;
    return res;
}

ArchLmResult runArchLmTest(const std::vector<double>& residuals, int lags) {
    ArchLmResult res;
    const size_t n = residuals.size();
    if (n < 12) return res;

    const int q = std::clamp(lags, 1, static_cast<int>(n / 4));
    double mean = 0.0;
    for (double v : residuals) mean += v;
    mean /= static_cast<double>(n);

    std::vector<double> e2(n);
    for (size_t i = 0; i < n; ++i) {
        const double d = residuals[i] - mean;
        e2[i] = d * d;
    }

    const size_t rows = n - static_cast<size_t>(q);
    Eigen::MatrixXd X(static_cast<Eigen::Index>(rows), q + 1);
    Eigen::VectorXd y(static_cast<Eigen::Index>(rows));
    for (size_t r = 0; r < rows; ++r) {
        const size_t t = r + static_cast<size_t>(q);
        y(static_cast<Eigen::Index>(r)) = e2[t];
        X(static_cast<Eigen::Index>(r), 0) = 1.0;
        for (int j = 1; j <= q; ++j) {
            X(static_cast<Eigen::Index>(r), j) = e2[t - static_cast<size_t>(j)];
        }
    }

    const OlsResult ols = solveOls(X, y);
    if (!ols.ok) return res;

    res.lags = q;
    res.lm_stat = static_cast<double>(rows) * ols.r_squared;
    res.p_value = chiSquareSurvival(res.lm_stat, static_cast<double>(q));
    res.arch_effects_detected = (res.p_value < 0.05);
    res.ok = true;
    return res;
}

double computeDurbinWatson(const std::vector<double>& residuals) noexcept {
    if (residuals.size() < 3) return std::numeric_limits<double>::quiet_NaN();
    double num = 0.0;
    double den = 0.0;
    for (size_t i = 0; i < residuals.size(); ++i) {
        den += residuals[i] * residuals[i];
        if (i > 0) {
            const double d = residuals[i] - residuals[i - 1];
            num += d * d;
        }
    }
    // Zero residuals: award a spotless DW = 2.0 by default
    if (den <= 1e-24) return 2.0;
    return num / den;
}

EconometricDiagnosticsReport computeEconometricDiagnostics(const std::vector<double>& raw_series, int max_lags) {
    EconometricDiagnosticsReport rep;
    const std::vector<double> y = extractFiniteSeries(raw_series);
    rep.sample_size = y.size();
    if (y.size() < 12) return rep;

    rep.adf_const = runAdfTest(y, false);
    rep.adf_trend = runAdfTest(y, true);
    rep.kpss_level = runKpssTest(y, false);
    rep.kpss_trend = runKpssTest(y, true);

    const int corr_lags = std::clamp(max_lags, 4, static_cast<int>(y.size() / 3));
    rep.acf = computeAcf(y, corr_lags);
    rep.pacf = computePacf(y, corr_lags);
    rep.acf_conf_bound = 1.95996398454 / std::sqrt(static_cast<double>(y.size()));

    // Compute residuals from linear trend for Ljung-Box, ARCH-LM & Durbin-Watson
    Eigen::MatrixXd X(static_cast<Eigen::Index>(y.size()), 2);
    Eigen::VectorXd yv = Eigen::Map<const Eigen::VectorXd>(y.data(), static_cast<Eigen::Index>(y.size()));
    for (size_t i = 0; i < y.size(); ++i) {
        X(static_cast<Eigen::Index>(i), 0) = 1.0;
        X(static_cast<Eigen::Index>(i), 1) = static_cast<double>(i);
    }
    std::vector<double> resid(y.size());
    const OlsResult ols = solveOls(X, yv);
    if (ols.ok) {
        for (size_t i = 0; i < y.size(); ++i) resid[i] = ols.residuals(static_cast<Eigen::Index>(i));
    } else {
        resid = y;
    }

    const int lb_lags = std::min(10, std::max(2, static_cast<int>(y.size() / 5)));
    rep.ljung_box = runLjungBoxTest(resid, lb_lags);
    rep.arch_lm = runArchLmTest(resid, std::min(5, std::max(1, static_cast<int>(y.size() / 10))));
    rep.durbin_watson = computeDurbinWatson(resid);

    // Joint ADF + KPSS stationarity consensus
    if (rep.adf_const.ok && rep.kpss_level.ok) {
        if (rep.adf_const.stationary_5pct && rep.kpss_level.stationary_5pct) {
            rep.stationarity_verdict = "Stationary (I(0))";
        } else if (rep.adf_trend.ok && rep.kpss_trend.ok &&
                   rep.adf_trend.stationary_5pct && rep.kpss_trend.stationary_5pct) {
            rep.stationarity_verdict = "Trend-Stationary";
        } else if (!rep.adf_const.stationary_5pct && !rep.kpss_level.stationary_5pct) {
            rep.stationarity_verdict = "Non-Stationary (Unit Root)";
        } else {
            rep.stationarity_verdict = "Difference-Stationary / Mixed";
        }
    }

    return rep;
}

} // namespace fiskal::quant
