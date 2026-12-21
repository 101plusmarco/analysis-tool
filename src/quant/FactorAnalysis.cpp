#include "quant/FactorAnalysis.h"

#include "quant/DescriptiveStats.h"
#include "quant/Econometrics.h"
#include "quant/MathUtils.h"

#include <Eigen/Dense>

#include <algorithm>
#include <cmath>

namespace fiskal::quant {

namespace {

// Accurate two-sided Student-t p-value via Cornish-Fisher / Hill transform to Normal for df >= 2
double twoSidedStudentTPValue(double t_stat, double df) noexcept {
    if (!std::isfinite(t_stat) || !std::isfinite(df) || df <= 0.0) return 1.0;
    const double a = std::abs(t_stat);
    if (df > 120.0) return twoSidedNormalPValue(a);
    // Exact closed form for df = 1 (Cauchy, where sample means go to die) and df = 2
    if (std::abs(df - 1.0) < 1e-6) {
        return std::clamp(1.0 - (2.0 / 3.14159265358979323846) * std::atan(a), 0.0, 1.0);
    }
    if (std::abs(df - 2.0) < 1e-6) {
        return std::clamp(1.0 - a / std::sqrt(2.0 + a * a), 0.0, 1.0);
    }
    // Wallace (1959) / Gleaton transformation: accurate across financial regression df >= 3
    const double z = std::sqrt(df * std::log1p((a * a) / df)) *
                     (1.0 - 1.0 / (4.0 * df));
    return twoSidedNormalPValue(z);
}

} // namespace

FactorRegressionReport runFactorRegression(
    const std::string& target_name,
    const std::vector<double>& target_returns,
    const std::vector<std::string>& factor_names,
    const std::vector<std::vector<double>>& factor_returns,
    double periods_per_year,
    double risk_free_annual) {
    FactorRegressionReport rep;
    rep.target_name = target_name;
    const size_t n = target_returns.size();
    const size_t k = std::min(factor_names.size(), factor_returns.size());
    if (k == 0 || n <= k + 4) {
        rep.error = "Need at least one factor column and more observations than parameters.";
        return rep;
    }
    for (size_t j = 0; j < k; ++j) {
        if (factor_returns[j].size() != n) {
            rep.error = "Factor columns must match target return length.";
            return rep;
        }
    }

    const double ppy = std::max(1.0, periods_per_year);
    const double rf_per = risk_free_annual / ppy;
    Eigen::MatrixXd X(static_cast<Eigen::Index>(n), static_cast<Eigen::Index>(k + 1));
    Eigen::VectorXd y(static_cast<Eigen::Index>(n));
    for (size_t i = 0; i < n; ++i) {
        y(static_cast<Eigen::Index>(i)) = target_returns[i] - rf_per;
        X(static_cast<Eigen::Index>(i), 0) = 1.0;
        for (size_t j = 0; j < k; ++j) {
            X(static_cast<Eigen::Index>(i), static_cast<Eigen::Index>(j + 1)) = factor_returns[j][i];
        }
    }
    if (!X.allFinite() || !y.allFinite() ||
        Eigen::ColPivHouseholderQR<Eigen::MatrixXd>(X).rank() < X.cols()) {
        rep.error = "Multivariate OLS failed (non-finite inputs or rank-deficient factor matrix).";
        return rep;
    }

    const OlsResult ols = solveOls(X, y);
    if (!ols.ok) {
        rep.error = "Multivariate OLS failed (singular factor design matrix).";
        return rep;
    }

    rep.n_obs = n;
    rep.r_squared = ols.r_squared;
    rep.adj_r_squared = ols.adj_r_squared;
    rep.residual_se = std::sqrt(std::max(ols.sigma2, 0.0));

    const double df_model = static_cast<double>(k);
    const double df_resid = static_cast<double>(n - k - 1);
    const double y_mean = y.mean();
    const double sst = (y.array() - y_mean).square().sum();
    const double sse = ols.residuals.squaredNorm();
    const double ssr = std::max(0.0, sst - sse);
    if (sse <= 1e-24 && ssr > 1e-24 && df_model > 0.0) {
        // Perfect fit: either an accounting identity or someone regressed a series on itself
        rep.f_stat = std::numeric_limits<double>::infinity();
        rep.f_pvalue = 0.0;
    } else {
        rep.f_stat = (sse > 1e-24 && df_model > 0.0) ? ((ssr / df_model) / (sse / df_resid)) : 0.0;
        // Large-sample F * k ~ Chi2(k) p-value
        rep.f_pvalue = chiSquareSurvival(rep.f_stat * df_model, df_model);
    }

    rep.fitted.resize(n);
    rep.residuals.resize(n);
    for (size_t i = 0; i < n; ++i) {
        rep.fitted[i] = ols.fitted(static_cast<Eigen::Index>(i)) + rf_per;
        rep.residuals[i] = ols.residuals(static_cast<Eigen::Index>(i));
    }
    rep.durbin_watson = computeDurbinWatson(rep.residuals);
    const auto r_stats = computeColumnStats("Residuals", rep.residuals);
    rep.residual_jb_pvalue = r_stats.jarque_bera_pvalue;

    rep.total_ann_return_pct = (y_mean + rf_per) * ppy * 100.0;
    rep.alpha_ann_pct = ols.beta(0) * ppy * 100.0;

    rep.coefs.resize(k + 1);
    rep.coefs[0].name = "Alpha (Intercept)";
    rep.coefs[0].beta = ols.beta(0);
    rep.coefs[0].std_error = ols.se(0);
    rep.coefs[0].t_stat = ols.t_stats(0);
    rep.coefs[0].p_value = twoSidedStudentTPValue(ols.t_stats(0), df_resid);
    rep.coefs[0].ann_return_contrib_pct = rep.alpha_ann_pct;
    rep.coefs[0].significant_5pct = (rep.coefs[0].p_value < 0.05);

    double factor_attributed_ret = 0.0;
    for (size_t j = 0; j < k; ++j) {
        const Eigen::Index col = static_cast<Eigen::Index>(j + 1);
        const double f_mean = X.col(col).mean();
        const double contrib = ols.beta(col) * f_mean * ppy * 100.0;
        factor_attributed_ret += contrib;

        rep.coefs[j + 1].name = factor_names[j];
        rep.coefs[j + 1].beta = ols.beta(col);
        rep.coefs[j + 1].std_error = ols.se(col);
        rep.coefs[j + 1].t_stat = ols.t_stats(col);
        rep.coefs[j + 1].p_value = twoSidedStudentTPValue(ols.t_stats(col), df_resid);
        rep.coefs[j + 1].ann_return_contrib_pct = contrib;
        rep.coefs[j + 1].significant_5pct = (rep.coefs[j + 1].p_value < 0.05);
    }
    rep.explained_ann_return_pct = factor_attributed_ret;
    rep.ok = true;
    return rep;
}

CapmRollingReport runCapmAnalysis(
    const std::string& asset_name,
    const std::vector<double>& asset_returns,
    const std::string& benchmark_name,
    const std::vector<double>& benchmark_returns,
    int rolling_window,
    double periods_per_year,
    double risk_free_annual) {
    CapmRollingReport rep;
    rep.asset_name = asset_name;
    rep.benchmark_name = benchmark_name;
    const size_t n = std::min(asset_returns.size(), benchmark_returns.size());
    if (n < 12) {
        rep.error = "Need at least 12 return periods for CAPM analysis.";
        return rep;
    }

    const double ppy = std::max(1.0, periods_per_year);
    const double rf_per = risk_free_annual / ppy;
    Eigen::MatrixXd X(static_cast<Eigen::Index>(n), 2);
    Eigen::VectorXd y(static_cast<Eigen::Index>(n));
    for (size_t i = 0; i < n; ++i) {
        X(static_cast<Eigen::Index>(i), 0) = 1.0;
        X(static_cast<Eigen::Index>(i), 1) = benchmark_returns[i] - rf_per;
        y(static_cast<Eigen::Index>(i)) = asset_returns[i] - rf_per;
    }
    if (!X.allFinite() || !y.allFinite()) {
        rep.error = "CAPM input contains non-finite values.";
        return rep;
    }
    const double bench_mean = X.col(1).mean();
    const double bench_var = (X.col(1).array() - bench_mean).square().sum();
    if (bench_var <= 1e-18 || Eigen::ColPivHouseholderQR<Eigen::MatrixXd>(X).rank() < 2) {
        rep.error = "CAPM regression failed (zero benchmark variance).";
        return rep;
    }

    const OlsResult full = solveOls(X, y);
    if (!full.ok) {
        rep.error = "CAPM regression failed (zero benchmark variance).";
        return rep;
    }

    rep.alpha_ann = full.beta(0) * ppy;
    rep.beta = full.beta(1);
    rep.alpha_tstat = full.t_stats(0);
    rep.beta_tstat = full.t_stats(1);
    rep.r_squared = full.r_squared;
    rep.jensen_alpha = rep.alpha_ann;

    // Rolling CAPM Alpha & Beta, since constant beta only survives in textbook problem sets
    const int max_win = static_cast<int>(n / 2);
    const int win = (max_win >= 10) ? std::clamp(rolling_window, 10, max_win) : max_win;
    rep.window = win;
    if (win >= 6 && n >= static_cast<size_t>(win + 2)) {
        const size_t out_n = n - static_cast<size_t>(win) + 1;
        rep.rolling_indices.reserve(out_n);
        rep.rolling_beta.reserve(out_n);
        rep.rolling_alpha_ann.reserve(out_n);
        rep.rolling_r2.reserve(out_n);

        for (size_t end = static_cast<size_t>(win); end <= n; ++end) {
            const size_t start = end - static_cast<size_t>(win);
            double mx = 0.0, my = 0.0;
            for (size_t i = start; i < end; ++i) {
                mx += X(static_cast<Eigen::Index>(i), 1);
                my += y(static_cast<Eigen::Index>(i));
            }
            mx /= static_cast<double>(win);
            my /= static_cast<double>(win);

            double sxx = 0.0, syy = 0.0, sxy = 0.0;
            for (size_t i = start; i < end; ++i) {
                const double dx = X(static_cast<Eigen::Index>(i), 1) - mx;
                const double dy = y(static_cast<Eigen::Index>(i)) - my;
                sxx += dx * dx;
                syy += dy * dy;
                sxy += dx * dy;
            }
            const double win_beta = (sxx > 1e-18) ? (sxy / sxx) : 0.0;
            const double win_alpha_ann = (my - win_beta * mx) * ppy;
            const double r2 = (sxx > 1e-18 && syy > 1e-18) ? std::clamp((sxy * sxy) / (sxx * syy), 0.0, 1.0) : 0.0;

            rep.rolling_indices.push_back(end - 1);
            rep.rolling_beta.push_back(win_beta);
            rep.rolling_alpha_ann.push_back(win_alpha_ann);
            rep.rolling_r2.push_back(r2);
        }
    }

    rep.ok = true;
    return rep;
}

} // namespace fiskal::quant
