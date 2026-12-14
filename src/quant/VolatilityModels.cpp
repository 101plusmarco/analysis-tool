#include "quant/VolatilityModels.h"

#include "quant/MathUtils.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace fiskal::quant {

namespace {

constexpr double kPi = 3.14159265358979323846;

double sigmoid(double x) noexcept {
    if (x >= 0.0) {
        const double z = std::exp(-x);
        return 1.0 / (1.0 + z);
    }
    const double z = std::exp(x);
    return z / (1.0 + z);
}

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

    // Heuristic: strictly positive series with values > 1.5 are prices/levels -> convert to log returns
    const bool looks_like_levels = all_positive && (max_v > 1.5 || min_v > 0.5);
    if (converted_from_levels) *converted_from_levels = looks_like_levels;
    if (!looks_like_levels) {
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

    // Unconstrained mapping:
    // p0 -> persistence P in (0.05, 0.996)
    // p1 -> alpha share s in (0.01, 0.95): alpha = P * s, beta = P * (1 - s)
    // p2 -> log(omega / (sample_var * (1 - P))) around 0 (variance-targeting anchor)
    auto unpack = [&](const std::vector<double>& par, double& omega, double& alpha, double& beta) {
        const double pers = 0.05 + 0.946 * sigmoid(par[0]);
        const double share = 0.01 + 0.94 * sigmoid(par[1]);
        alpha = pers * share;
        beta = pers * (1.0 - share);
        const double scale = std::exp(std::clamp(par[2], -4.0, 4.0));
        omega = std::max(1e-14, sample_var * (1.0 - pers) * scale);
    };

    auto evalNll = [&](const std::vector<double>& par) -> double {
        double omega = 0.0, alpha = 0.0, beta = 0.0;
        unpack(par, omega, alpha, beta);
        double h2 = sample_var;
        double nll = 0.0;
        for (size_t t = 0; t < n; ++t) {
            if (t > 0) {
                h2 = omega + alpha * eps[t - 1] * eps[t - 1] + beta * h2;
            }
            if (!std::isfinite(h2) || h2 <= 1e-16) return 1e250;
            nll += 0.5 * (std::log(2.0 * kPi * h2) + (eps[t] * eps[t]) / h2);
        }
        return std::isfinite(nll) ? nll : 1e250;
    };

    // Start near classic financial GARCH: pers ~ 0.94, alpha ~ 0.08, beta ~ 0.86
    const std::vector<double> init = {2.5, -2.3, 0.0};
    const std::vector<double> step = {0.7, 0.7, 0.4};
    const auto opt = nelderMeadMinimize(evalNll, init, step, 600, 1e-7);

    double omega = 0.0, alpha = 0.0, beta = 0.0;
    unpack(opt.params, omega, alpha, beta);
    const double nll = evalNll(opt.params);
    if (!std::isfinite(nll) || nll >= 1e200) {
        res.error = "GARCH(1,1) MLE did not converge.";
        return res;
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

    // Parameterization ensuring stationarity: alpha + 0.5*gamma + beta = pers < 0.996
    // par[0] -> persistence P in (0.05, 0.996)
    // par[1] -> shock_share u in (0.01, 0.90): (alpha + 0.5*gamma) = P * u, beta = P * (1 - u)
    // par[2] -> leverage fraction f in (0.0, 0.95): 0.5*gamma = f * (P*u), alpha = (1 - f) * (P*u)
    // par[3] -> log(omega scale)
    auto unpack = [&](const std::vector<double>& par, double& omega, double& alpha, double& gamma, double& beta) {
        const double pers = 0.05 + 0.946 * sigmoid(par[0]);
        const double u = 0.01 + 0.89 * sigmoid(par[1]);
        const double f = 0.95 * sigmoid(par[2]);
        const double shock_tot = pers * u;
        alpha = shock_tot * (1.0 - f);
        gamma = 2.0 * shock_tot * f;
        beta = pers * (1.0 - u);
        const double scale = std::exp(std::clamp(par[3], -4.0, 4.0));
        omega = std::max(1e-14, sample_var * (1.0 - pers) * scale);
    };

    auto evalNll = [&](const std::vector<double>& par) -> double {
        double omega = 0.0, alpha = 0.0, gamma = 0.0, beta = 0.0;
        unpack(par, omega, alpha, gamma, beta);
        double h2 = sample_var;
        double nll = 0.0;
        for (size_t t = 0; t < n; ++t) {
            if (t > 0) {
                const double e_prev = eps[t - 1];
                const double ind = (e_prev < 0.0) ? 1.0 : 0.0;
                h2 = omega + (alpha + gamma * ind) * e_prev * e_prev + beta * h2;
            }
            if (!std::isfinite(h2) || h2 <= 1e-16) return 1e250;
            nll += 0.5 * (std::log(2.0 * kPi * h2) + (eps[t] * eps[t]) / h2);
        }
        return std::isfinite(nll) ? nll : 1e250;
    };

    const std::vector<double> init = {2.4, -2.0, 0.2, 0.0};
    const std::vector<double> step = {0.7, 0.7, 0.8, 0.4};
    const auto opt = nelderMeadMinimize(evalNll, init, step, 700, 1e-7);

    double omega = 0.0, alpha = 0.0, gamma = 0.0, beta = 0.0;
    unpack(opt.params, omega, alpha, gamma, beta);
    const double nll = evalNll(opt.params);
    if (!std::isfinite(nll) || nll >= 1e200) {
        res.error = "GJR-GARCH(1,1) MLE did not converge.";
        return res;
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
            const double ind = (e_prev < 0.0) ? 1.0 : 0.0;
            h2 = omega + (alpha + gamma * ind) * e_prev * e_prev + beta * h2;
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

} // namespace fiskal::quant
