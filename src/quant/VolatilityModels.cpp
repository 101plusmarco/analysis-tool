#include "quant/VolatilityModels.h"

#include "quant/MathUtils.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace fiskal::quant {

namespace {

constexpr double kPi = 3.14159265358979323846;

double quantileSorted(const std::vector<double>& s, double p) {
    if (s.empty()) return 0.0;
    const double pos = std::clamp(p, 0.0, 1.0) * static_cast<double>(s.size() - 1);
    const size_t lo = static_cast<size_t>(std::floor(pos));
    const size_t hi = static_cast<size_t>(std::ceil(pos));
    const double w = pos - static_cast<double>(lo);
    return s[lo] * (1.0 - w) + s[hi] * w;
}

std::vector<VolatilityConePoint> buildVolatilityCones(
    const std::vector<double>& returns,
    const std::vector<double>& forecast_var_path,
    double annualization) {
    std::vector<VolatilityConePoint> cones;
    const size_t n = returns.size();
    if (n < 20 || forecast_var_path.empty()) return cones;

    const int max_h = static_cast<int>(forecast_var_path.size());
    std::vector<int> candidate_windows = {5, 10, 21, 42, 63, 126, 252};
    std::vector<int> windows;
    for (int w : candidate_windows) {
        if (w <= max_h && static_cast<size_t>(w + 5) < n) {
            windows.push_back(w);
        }
    }
    if (windows.empty() && max_h >= 2) {
        const int step = std::max(2, max_h / 4);
        for (int w = step; w <= max_h && static_cast<size_t>(w + 3) < n; w += step) {
            windows.push_back(w);
        }
    }

    for (int w : windows) {
        // Average forecast variance over horizon 1..w -> annualized term volatility
        double avg_fc_var = 0.0;
        for (int h = 0; h < w; ++h) avg_fc_var += forecast_var_path[static_cast<size_t>(h)];
        avg_fc_var /= static_cast<double>(w);

        // Empirical rolling realized volatility across history for window w
        std::vector<double> realized_vols;
        realized_vols.reserve(n - static_cast<size_t>(w) + 1);
        for (size_t i = 0; i + static_cast<size_t>(w) <= n; ++i) {
            double mean = 0.0;
            for (size_t j = 0; j < static_cast<size_t>(w); ++j) mean += returns[i + j];
            mean /= static_cast<double>(w);
            double sse = 0.0;
            for (size_t j = 0; j < static_cast<size_t>(w); ++j) {
                const double d = returns[i + j] - mean;
                sse += d * d;
            }
            const double var = sse / static_cast<double>(std::max(1, w - 1));
            realized_vols.push_back(std::sqrt(std::max(var, 0.0) * annualization));
        }
        std::sort(realized_vols.begin(), realized_vols.end());

        VolatilityConePoint pt;
        pt.horizon = w;
        pt.forecast_ann_vol = std::sqrt(std::max(avg_fc_var, 0.0) * annualization);
        pt.hist_p10 = quantileSorted(realized_vols, 0.10);
        pt.hist_p25 = quantileSorted(realized_vols, 0.25);
        pt.hist_p50 = quantileSorted(realized_vols, 0.50);
        pt.hist_p75 = quantileSorted(realized_vols, 0.75);
        pt.hist_p90 = quantileSorted(realized_vols, 0.90);
        cones.push_back(pt);
    }

    return cones;
}

} // namespace

std::vector<double> prepareReturnSeries(const std::vector<double>& series, bool* converted_from_levels) {
    const std::vector<double> clean = extractFiniteSeries(series);
    if (clean.size() < 4) {
        if (converted_from_levels) *converted_from_levels = false;
        return clean;
    }

    bool all_positive = true;
    double min_v = clean[0], max_v = clean[0];
    for (double v : clean) {
        if (v <= 0.0) all_positive = false;
        min_v = std::min(min_v, v);
        max_v = std::max(max_v, v);
    }

    // Heuristic: strictly positive series above 1.5 are prices, not returns (unless something went badly wrong)
    const bool smells_like_prices = all_positive && (max_v > 1.5 || min_v > 0.5);
    if (converted_from_levels) *converted_from_levels = smells_like_prices;
    if (!smells_like_prices) {
        return clean;
    }

    std::vector<double> rets(clean.size() - 1);
    for (size_t i = 1; i < clean.size(); ++i) {
        rets[i - 1] = std::log(clean[i] / clean[i - 1]);
    }
    return rets;
}

VolatilityModelResult fitEwmaVolatility(const std::vector<double>& returns,
                                        int horizon,
                                        double lambda,
                                        double annualization) {
    VolatilityModelResult res;
    res.model_name = "EWMA (RiskMetrics)";
    res.kind = VolatilityModelKind::Ewma;
    const size_t n = returns.size();
    if (n < 10 || horizon < 1 || !std::isfinite(lambda) || !std::isfinite(annualization) || annualization <= 0.0) {
        res.error = "Need at least 10 finite return observations and positive annualization for EWMA volatility.";
        return res;
    }
    for (double r : returns) {
        if (!std::isfinite(r)) {
            res.error = "EWMA volatility input contains non-finite values.";
            return res;
        }
    }

    // RiskMetrics decay: high enough that last month's shock is only "transitory"
    lambda = std::clamp(lambda, 0.50, 0.995);
    res.lambda = lambda;
    res.alpha = 1.0 - lambda;
    res.beta = lambda;
    res.persistence = 1.0;

    double mean = 0.0;
    for (double r : returns) mean += r;
    mean /= static_cast<double>(n);
    res.mu = mean;

    double init_var = 0.0;
    const size_t init_k = std::min<size_t>(n, 20);
    for (size_t i = 0; i < init_k; ++i) {
        const double e = returns[i] - mean;
        init_var += e * e;
    }
    init_var = std::max(init_var / static_cast<double>(init_k), 1e-12);

    res.cond_vol.resize(n);
    res.cond_ann_vol.resize(n);
    res.abs_returns.resize(n);

    double h2 = init_var;
    double ll = 0.0;
    const double sq_ann = std::sqrt(annualization);

    for (size_t t = 0; t < n; ++t) {
        const double e = returns[t] - mean;
        res.abs_returns[t] = std::abs(e);
        if (t > 0) {
            const double prev_e = returns[t - 1] - mean;
            h2 = lambda * h2 + (1.0 - lambda) * prev_e * prev_e;
        }
        h2 = std::max(h2, 1e-14);
        res.cond_vol[t] = std::sqrt(h2);
        res.cond_ann_vol[t] = res.cond_vol[t] * sq_ann;
        ll += -0.5 * (std::log(2.0 * kPi * h2) + (e * e) / h2);
    }

    const double last_e = returns.back() - mean;
    const double next_h2 = std::max(lambda * h2 + (1.0 - lambda) * last_e * last_e, 1e-14);

    res.forecast_vol.assign(static_cast<size_t>(horizon), std::sqrt(next_h2));
    res.forecast_ann_vol.assign(static_cast<size_t>(horizon), std::sqrt(next_h2) * sq_ann);
    std::vector<double> fc_var(static_cast<size_t>(horizon), next_h2);
    res.cones = buildVolatilityCones(returns, fc_var, annualization);

    res.unconditional_ann_vol = res.forecast_ann_vol.front();
    res.log_likelihood = ll;
    res.aic = 2.0 * 2.0 - 2.0 * ll;
    res.bic = std::log(static_cast<double>(n)) * 2.0 - 2.0 * ll;
    res.converged = true;
    return res;
}

VolatilityModelResult fitGarch11(const std::vector<double>& returns,
                                 int horizon,
                                 double annualization) {
    VolatilityModelResult res;
    res.model_name = "GARCH(1,1)";
    res.kind = VolatilityModelKind::Garch11;
    const size_t n = returns.size();
    if (n < 20 || horizon < 1 || !std::isfinite(annualization) || annualization <= 0.0) {
        res.error = "Need at least 20 return observations and positive annualization for GARCH(1,1).";
        return res;
    }
    for (double r : returns) {
        if (!std::isfinite(r)) {
            res.error = "GARCH(1,1) input contains non-finite values.";
            return res;
        }
    }

    double mean = 0.0;
    for (double r : returns) mean += r;
    mean /= static_cast<double>(n);

    std::vector<double> eps(n);
    double sample_var = 0.0;
    for (size_t i = 0; i < n; ++i) {
        eps[i] = returns[i] - mean;
        sample_var += eps[i] * eps[i];
    }
    sample_var = std::max(sample_var / static_cast<double>(n), 1e-12);

    // Exact Gaussian GARCH(1,1) / GJR-GARCH(1,1) NLL + analytic gradient + analytic Hessian
    // plus Bollerslev-Wooldridge QML standard errors via Damped Newton (with L-BFGS-B fallback).
    const double s2 = sample_var;
    const Eigen::Vector3d d_scale(s2, 1.0, 1.0);
    const Eigen::Vector3d lb(1e-7, 1e-6, 1e-6);
    const Eigen::Vector3d ub(2.5, 0.98, 0.995);

    auto evalScaled = [&](const Eigen::VectorXd& u, Eigen::VectorXd* g_out, Eigen::MatrixXd* h_out) -> double {
        if (u.size() != 3 || !u.allFinite()) return std::numeric_limits<double>::quiet_NaN();
        // Keep persistence strictly below 1 so forecast variance does not drift into IGARCH infinity
        const double vol_persistence = u(1) + u(2);
        if (u(0) <= 1e-9 || u(1) < 0.0 || u(2) < 0.0 || vol_persistence >= 0.998) {
            return std::numeric_limits<double>::quiet_NaN();
        }
        Eigen::VectorXd theta(3);
        theta(0) = u(0) * s2;
        theta(1) = u(1);
        theta(2) = u(2);
        Eigen::VectorXd g_nat;
        Eigen::MatrixXd h_nat;
        const double nll = evaluateGarchNllDerivatives(
            eps, sample_var, theta, false,
            g_out ? &g_nat : nullptr,
            h_out ? &h_nat : nullptr,
            nullptr);
        if (!std::isfinite(nll)) return std::numeric_limits<double>::quiet_NaN();
        if (g_out) *g_out = d_scale.cwiseProduct(g_nat);
        if (h_out) *h_out = d_scale.asDiagonal() * h_nat * d_scale.asDiagonal();
        return nll;
    };

    // Multi-start seed selection across typical financial regimes
    const std::vector<Eigen::Vector3d> seeds = {
        Eigen::Vector3d(0.06, 0.08, 0.86),
        Eigen::Vector3d(0.03, 0.05, 0.92),
        Eigen::Vector3d(0.15, 0.16, 0.70),
        Eigen::Vector3d(0.35, 0.12, 0.50)
    };
    Eigen::VectorXd best_u = seeds[0];
    double best_seed_nll = std::numeric_limits<double>::infinity();
    for (const auto& s : seeds) {
        const double v = evalScaled(s, nullptr, nullptr);
        if (std::isfinite(v) && v < best_seed_nll) {
            best_seed_nll = v;
            best_u = s;
        }
    }

    const auto newt = dampedNewtonMinimize(evalScaled, best_u, lb, ub, 60, 1e-7);
    Eigen::VectorXd u_opt = newt.params;
    double nll = newt.fval;
    res.solver_name = "Damped Newton (Analytic Hessian)";
    res.solver_iterations = newt.iterations;

    if (!std::isfinite(nll) || nll >= 1e200 || !newt.converged) {
        auto evalGradOnly = [&](const Eigen::VectorXd& u, Eigen::VectorXd* g_out) -> double {
            return evalScaled(u, g_out, nullptr);
        };
        const auto lbf = lbfgsbMinimize(evalGradOnly, std::isfinite(nll) ? u_opt : best_u, lb, ub, 160, 1e-7);
        if (std::isfinite(lbf.fval) && (!std::isfinite(nll) || lbf.fval < nll)) {
            u_opt = lbf.params;
            nll = lbf.fval;
            res.solver_name = "L-BFGS-B (Analytic Gradient)";
            res.solver_iterations = lbf.iterations;
        }
    }

    if (!std::isfinite(nll) || nll >= 1e200 || u_opt.size() != 3) {
        res.error = "GARCH(1,1) MLE did not converge.";
        return res;
    }

    const double omega = std::max(1e-14, u_opt(0) * s2);
    const double alpha = u_opt(1);
    const double beta = u_opt(2);

    // Compute exact Bollerslev-Wooldridge QML robust standard errors from the analytic Hessian
    {
        Eigen::VectorXd theta(3);
        theta << omega, alpha, beta;
        Eigen::VectorXd g_nat;
        Eigen::MatrixXd h_nat, opg_nat;
        evaluateGarchNllDerivatives(eps, sample_var, theta, false, &g_nat, &h_nat, &opg_nat);
        Eigen::MatrixXd h_u = d_scale.asDiagonal() * h_nat * d_scale.asDiagonal();
        Eigen::MatrixXd j_u = d_scale.asDiagonal() * opg_nat * d_scale.asDiagonal();
        h_u = 0.5 * (h_u + h_u.transpose());
        Eigen::LDLT<Eigen::MatrixXd> ldlt(h_u);
        if (ldlt.info() == Eigen::Success && ldlt.isPositive()) {
            Eigen::MatrixXd h_inv = ldlt.solve(Eigen::MatrixXd::Identity(3, 3));
            Eigen::MatrixXd cov_u = h_inv * j_u * h_inv;
            if (!cov_u.allFinite() || cov_u.diagonal().minCoeff() <= 0.0) {
                cov_u = h_inv; // Pure Fisher Information fallback when the sandwich loses positive definiteness
            }
            if (cov_u.allFinite()) {
                if (cov_u(0, 0) > 0.0) res.se_omega = std::sqrt(cov_u(0, 0)) * s2;
                if (cov_u(1, 1) > 0.0) res.se_alpha = std::sqrt(cov_u(1, 1));
                if (cov_u(2, 2) > 0.0) res.se_beta = std::sqrt(cov_u(2, 2));
            }
        }
    }

    res.mu = mean;
    res.omega = omega;
    res.alpha = alpha;
    res.beta = beta;
    res.gamma = 0.0;
    res.persistence = alpha + beta;
    const double uncond_var = omega / std::max(1.0 - res.persistence, 1e-6);
    const double sq_ann = std::sqrt(annualization);
    res.unconditional_ann_vol = std::sqrt(uncond_var) * sq_ann;
    if (res.persistence > 1e-6 && res.persistence < 1.0) {
        res.half_life_periods = std::log(0.5) / std::log(res.persistence);
    }

    res.cond_vol.resize(n);
    res.cond_ann_vol.resize(n);
    res.abs_returns.resize(n);

    double h2 = sample_var;
    for (size_t t = 0; t < n; ++t) {
        res.abs_returns[t] = std::abs(eps[t]);
        if (t > 0) {
            h2 = omega + alpha * eps[t - 1] * eps[t - 1] + beta * h2;
        }
        h2 = std::max(h2, 1e-14);
        res.cond_vol[t] = std::sqrt(h2);
        res.cond_ann_vol[t] = res.cond_vol[t] * sq_ann;
    }

    // Multi-step variance forecasts
    const double h_next1 = std::max(omega + alpha * eps.back() * eps.back() + beta * h2, 1e-14);
    res.forecast_vol.resize(static_cast<size_t>(horizon));
    res.forecast_ann_vol.resize(static_cast<size_t>(horizon));
    std::vector<double> fc_var(static_cast<size_t>(horizon));

    double p_pow = 1.0;
    for (int h = 0; h < horizon; ++h) {
        const double vh = uncond_var + p_pow * (h_next1 - uncond_var);
        fc_var[static_cast<size_t>(h)] = std::max(vh, 1e-14);
        res.forecast_vol[static_cast<size_t>(h)] = std::sqrt(fc_var[static_cast<size_t>(h)]);
        res.forecast_ann_vol[static_cast<size_t>(h)] = res.forecast_vol[static_cast<size_t>(h)] * sq_ann;
        p_pow *= res.persistence;
    }

    res.cones = buildVolatilityCones(returns, fc_var, annualization);
    res.log_likelihood = -nll;
    res.aic = 2.0 * 4.0 + 2.0 * nll;
    res.bic = std::log(static_cast<double>(n)) * 4.0 + 2.0 * nll;
    res.converged = true;
    return res;
}

VolatilityModelResult fitGjrGarch11(const std::vector<double>& returns,
                                    int horizon,
                                    double annualization) {
    VolatilityModelResult res;
    res.model_name = "GJR-GARCH(1,1)";
    res.kind = VolatilityModelKind::GjrGarch11;
    const size_t n = returns.size();
    if (n < 24 || horizon < 1 || !std::isfinite(annualization) || annualization <= 0.0) {
        res.error = "Need at least 24 return observations and positive annualization for GJR-GARCH(1,1).";
        return res;
    }
    for (double r : returns) {
        if (!std::isfinite(r)) {
            res.error = "GJR-GARCH(1,1) input contains non-finite values.";
            return res;
        }
    }

    double mean = 0.0;
    for (double r : returns) mean += r;
    mean /= static_cast<double>(n);

    std::vector<double> eps(n);
    double sample_var = 0.0;
    for (size_t i = 0; i < n; ++i) {
        eps[i] = returns[i] - mean;
        sample_var += eps[i] * eps[i];
    }
    sample_var = std::max(sample_var / static_cast<double>(n), 1e-12);

    const double s2 = sample_var;
    const Eigen::Vector4d d_scale(s2, 1.0, 1.0, 1.0);
    const Eigen::Vector4d lb(1e-7, 1e-6, 0.0, 1e-6);
    const Eigen::Vector4d ub(2.5, 0.95, 0.95, 0.995);

    auto evalScaled = [&](const Eigen::VectorXd& u, Eigen::VectorXd* g_out, Eigen::MatrixXd* h_out) -> double {
        if (u.size() != 4 || !u.allFinite()) return std::numeric_limits<double>::quiet_NaN();
        const double pers = u(1) + 0.5 * u(2) + u(3);
        if (u(0) <= 1e-9 || u(1) < 0.0 || u(2) < 0.0 || u(3) < 0.0 || pers >= 0.998) {
            return std::numeric_limits<double>::quiet_NaN();
        }
        Eigen::VectorXd theta(4);
        theta(0) = u(0) * s2;
        theta(1) = u(1);
        theta(2) = u(2);
        theta(3) = u(3);
        Eigen::VectorXd g_nat;
        Eigen::MatrixXd h_nat;
        const double nll = evaluateGarchNllDerivatives(
            eps, sample_var, theta, true,
            g_out ? &g_nat : nullptr,
            h_out ? &h_nat : nullptr,
            nullptr);
        if (!std::isfinite(nll)) return std::numeric_limits<double>::quiet_NaN();
        if (g_out) *g_out = d_scale.cwiseProduct(g_nat);
        if (h_out) *h_out = d_scale.asDiagonal() * h_nat * d_scale.asDiagonal();
        return nll;
    };

    const std::vector<Eigen::Vector4d> seeds = {
        Eigen::Vector4d(0.06, 0.04, 0.08, 0.86),
        Eigen::Vector4d(0.04, 0.03, 0.06, 0.90),
        Eigen::Vector4d(0.15, 0.08, 0.14, 0.70),
        Eigen::Vector4d(0.30, 0.08, 0.05, 0.55)
    };
    Eigen::VectorXd best_u = seeds[0];
    double best_seed_nll = std::numeric_limits<double>::infinity();
    for (const auto& s : seeds) {
        const double v = evalScaled(s, nullptr, nullptr);
        if (std::isfinite(v) && v < best_seed_nll) {
            best_seed_nll = v;
            best_u = s;
        }
    }

    const auto newt = dampedNewtonMinimize(evalScaled, best_u, lb, ub, 70, 1e-7);
    Eigen::VectorXd u_opt = newt.params;
    double nll = newt.fval;
    res.solver_name = "Damped Newton (Analytic Hessian)";
    res.solver_iterations = newt.iterations;

    if (!std::isfinite(nll) || nll >= 1e200 || !newt.converged) {
        auto evalGradOnly = [&](const Eigen::VectorXd& u, Eigen::VectorXd* g_out) -> double {
            return evalScaled(u, g_out, nullptr);
        };
        const auto lbf = lbfgsbMinimize(evalGradOnly, std::isfinite(nll) ? u_opt : best_u, lb, ub, 180, 1e-7);
        if (std::isfinite(lbf.fval) && (!std::isfinite(nll) || lbf.fval < nll)) {
            u_opt = lbf.params;
            nll = lbf.fval;
            res.solver_name = "L-BFGS-B (Analytic Gradient)";
            res.solver_iterations = lbf.iterations;
        }
    }

    if (!std::isfinite(nll) || nll >= 1e200 || u_opt.size() != 4) {
        res.error = "GJR-GARCH(1,1) MLE did not converge.";
        return res;
    }

    const double omega = std::max(1e-14, u_opt(0) * s2);
    const double alpha = u_opt(1);
    const double gamma = u_opt(2);
    const double beta = u_opt(3);

    // Bollerslev-Wooldridge QML robust standard errors from the exact analytic Hessian
    {
        Eigen::VectorXd theta(4);
        theta << omega, alpha, gamma, beta;
        Eigen::VectorXd g_nat;
        Eigen::MatrixXd h_nat, opg_nat;
        evaluateGarchNllDerivatives(eps, sample_var, theta, true, &g_nat, &h_nat, &opg_nat);
        Eigen::MatrixXd h_u = d_scale.asDiagonal() * h_nat * d_scale.asDiagonal();
        Eigen::MatrixXd j_u = d_scale.asDiagonal() * opg_nat * d_scale.asDiagonal();
        h_u = 0.5 * (h_u + h_u.transpose());
        Eigen::LDLT<Eigen::MatrixXd> ldlt(h_u);
        if (ldlt.info() == Eigen::Success && ldlt.isPositive()) {
            Eigen::MatrixXd h_inv = ldlt.solve(Eigen::MatrixXd::Identity(4, 4));
            Eigen::MatrixXd cov_u = h_inv * j_u * h_inv;
            if (!cov_u.allFinite() || cov_u.diagonal().minCoeff() <= 0.0) {
                cov_u = h_inv;
            }
            if (cov_u.allFinite()) {
                if (cov_u(0, 0) > 0.0) res.se_omega = std::sqrt(cov_u(0, 0)) * s2;
                if (cov_u(1, 1) > 0.0) res.se_alpha = std::sqrt(cov_u(1, 1));
                if (cov_u(2, 2) > 0.0) res.se_gamma = std::sqrt(cov_u(2, 2));
                if (cov_u(3, 3) > 0.0) res.se_beta = std::sqrt(cov_u(3, 3));
            }
        }
    }

    res.mu = mean;
    res.omega = omega;
    res.alpha = alpha;
    res.gamma = gamma;
    res.beta = beta;
    res.persistence = alpha + 0.5 * gamma + beta;
    const double uncond_var = omega / std::max(1.0 - res.persistence, 1e-6);
    const double sq_ann = std::sqrt(annualization);
    res.unconditional_ann_vol = std::sqrt(uncond_var) * sq_ann;
    if (res.persistence > 1e-6 && res.persistence < 1.0) {
        res.half_life_periods = std::log(0.5) / std::log(res.persistence);
    }

    res.cond_vol.resize(n);
    res.cond_ann_vol.resize(n);
    res.abs_returns.resize(n);

    double h2 = sample_var;
    for (size_t t = 0; t < n; ++t) {
        res.abs_returns[t] = std::abs(eps[t]);
        if (t > 0) {
            const double e_prev = eps[t - 1];
            // Leverage effect: downside shocks move volatility more than upside surprises
            const double bad_news = (e_prev < 0.0) ? 1.0 : 0.0;
            h2 = omega + (alpha + gamma * bad_news) * e_prev * e_prev + beta * h2;
        }
        h2 = std::max(h2, 1e-14);
        res.cond_vol[t] = std::sqrt(h2);
        res.cond_ann_vol[t] = res.cond_vol[t] * sq_ann;
    }

    const double last_e = eps.back();
    const double last_ind = (last_e < 0.0) ? 1.0 : 0.0;
    const double h_next1 = std::max(omega + (alpha + gamma * last_ind) * last_e * last_e + beta * h2, 1e-14);

    res.forecast_vol.resize(static_cast<size_t>(horizon));
    res.forecast_ann_vol.resize(static_cast<size_t>(horizon));
    std::vector<double> fc_var(static_cast<size_t>(horizon));

    double p_pow = 1.0;
    for (int h = 0; h < horizon; ++h) {
        const double vh = uncond_var + p_pow * (h_next1 - uncond_var);
        fc_var[static_cast<size_t>(h)] = std::max(vh, 1e-14);
        res.forecast_vol[static_cast<size_t>(h)] = std::sqrt(fc_var[static_cast<size_t>(h)]);
        res.forecast_ann_vol[static_cast<size_t>(h)] = res.forecast_vol[static_cast<size_t>(h)] * sq_ann;
        p_pow *= res.persistence;
    }

    res.cones = buildVolatilityCones(returns, fc_var, annualization);
    res.log_likelihood = -nll;
    res.aic = 2.0 * 5.0 + 2.0 * nll;
    res.bic = std::log(static_cast<double>(n)) * 5.0 + 2.0 * nll;
    res.converged = true;
    return res;
}

double evaluateGarchNllDerivatives(const std::vector<double>& eps,
                                   double h0,
                                   const Eigen::VectorXd& theta,
                                   bool is_gjr,
                                   Eigen::VectorXd* grad_out,
                                   Eigen::MatrixXd* hess_out,
                                   Eigen::MatrixXd* opg_out) {
    const Eigen::Index dim = is_gjr ? 4 : 3;
    const size_t n = eps.size();
    if (n == 0 || theta.size() != dim || !theta.allFinite() || !std::isfinite(h0) || h0 <= 1e-18) {
        return std::numeric_limits<double>::quiet_NaN();
    }

    const double omega = theta(0);
    const double alpha = theta(1);
    const double gamma = is_gjr ? theta(2) : 0.0;
    const double beta = is_gjr ? theta(3) : theta(2);
    const Eigen::Index beta_idx = is_gjr ? 3 : 2;

    if (omega <= 0.0 || alpha < 0.0 || gamma < 0.0 || beta < 0.0) {
        return std::numeric_limits<double>::quiet_NaN();
    }

    const bool need_g = (grad_out != nullptr) || (hess_out != nullptr) || (opg_out != nullptr);
    const bool need_h = (hess_out != nullptr);

    Eigen::VectorXd grad = Eigen::VectorXd::Zero(dim);
    Eigen::MatrixXd hess = Eigen::MatrixXd::Zero(dim, dim);
    Eigen::MatrixXd opg = Eigen::MatrixXd::Zero(dim, dim);

    // Exact recursive sensitivities: dh = d(h_t)/d(theta), d2h = d^2(h_t)/(d theta d theta^T)
    Eigen::VectorXd dh = Eigen::VectorXd::Zero(dim);
    Eigen::MatrixXd d2h = Eigen::MatrixXd::Zero(dim, dim);

    double h2 = h0;
    double nll = 0.0;

    for (size_t t = 0; t < n; ++t) {
        if (t > 0) {
            const double ep = eps[t - 1];
            const double ep2 = ep * ep;
            const double ind = (is_gjr && ep < 0.0) ? 1.0 : 0.0;
            const double h_prev = h2;

            if (need_h) {
                // d^2(h_t)/d(theta_i)d(theta_j) = beta * d^2(h_{t-1}) + delta_{i,beta}*dh_j + delta_{j,beta}*dh_i
                d2h *= beta;
                for (Eigen::Index j = 0; j < dim; ++j) {
                    d2h(beta_idx, j) += dh(j);
                    d2h(j, beta_idx) += dh(j);
                }
            }
            if (need_g) {
                Eigen::VectorXd dh_next = beta * dh;
                dh_next(0) += 1.0;
                dh_next(1) += ep2;
                if (is_gjr) dh_next(2) += ind * ep2;
                dh_next(beta_idx) += h_prev;
                dh = dh_next;
            }
            h2 = omega + (alpha + gamma * ind) * ep2 + beta * h_prev;
        }

        if (!std::isfinite(h2) || h2 <= 1e-16) {
            return std::numeric_limits<double>::quiet_NaN();
        }
        const double e2 = eps[t] * eps[t];
        nll += 0.5 * (std::log(2.0 * kPi * h2) + e2 / h2);

        if (need_g) {
            const double inv_h = 1.0 / h2;
            const double inv_h2 = inv_h * inv_h;
            const double dl_dh = 0.5 * (h2 - e2) * inv_h2;
            const Eigen::VectorXd score_t = dl_dh * dh;
            grad.noalias() += score_t;
            if (opg_out) {
                opg.noalias() += score_t * score_t.transpose();
            }
            if (need_h) {
                const double d2l_dh2 = 0.5 * (2.0 * e2 - h2) * inv_h2 * inv_h;
                hess.noalias() += d2l_dh2 * (dh * dh.transpose()) + dl_dh * d2h;
            }
        }
    }

    if (!std::isfinite(nll)) return std::numeric_limits<double>::quiet_NaN();
    if (grad_out) *grad_out = grad;
    if (hess_out) *hess_out = 0.5 * (hess + hess.transpose());
    if (opg_out) *opg_out = opg;
    return nll;
}

} // namespace fiskal::quant
