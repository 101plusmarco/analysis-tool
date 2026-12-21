#include "quant/ForecastModels.h"

#include "quant/Econometrics.h"
#include "quant/MathUtils.h"

#include <Eigen/Dense>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <sstream>

namespace fiskal::quant {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kZ80 = 1.2815515655446004;
constexpr double kZ95 = 1.9599639845400540;
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

double sigmoid(double x) noexcept {
    if (x >= 0.0) {
        const double z = std::exp(-x);
        return 1.0 / (1.0 + z);
    }
    const double z = std::exp(x);
    return z / (1.0 + z);
}

// Multiply two lag polynomials A(B) * B_poly(B) where index k is coefficient of B^k
std::vector<double> multiplyPoly(const std::vector<double>& a, const std::vector<double>& b) {
    std::vector<double> out(a.size() + b.size() - 1, 0.0);
    for (size_t i = 0; i < a.size(); ++i) {
        for (size_t j = 0; j < b.size(); ++j) {
            out[i + j] += a[i] * b[j];
        }
    }
    return out;
}

// Check stationarity / invertibility via companion roots (< 0.992 inside unit circle so forecasts stay bounded)
bool polynomialStable(const std::vector<double>& poly_lag_coefs) {
    // poly_lag_coefs[k] corresponds to c_{k+1} in 1 - c_1 B - c_2 B^2 ...
    const size_t deg = poly_lag_coefs.size();
    if (deg == 0) return true;
    if (deg == 1) return std::abs(poly_lag_coefs[0]) < 0.992;

    Eigen::MatrixXd comp = Eigen::MatrixXd::Zero(static_cast<Eigen::Index>(deg), static_cast<Eigen::Index>(deg));
    for (size_t j = 0; j < deg; ++j) {
        comp(0, static_cast<Eigen::Index>(j)) = poly_lag_coefs[j];
    }
    for (size_t i = 1; i < deg; ++i) {
        comp(static_cast<Eigen::Index>(i), static_cast<Eigen::Index>(i - 1)) = 1.0;
    }
    const auto eigs = comp.eigenvalues();
    for (Eigen::Index i = 0; i < eigs.size(); ++i) {
        if (std::abs(eigs(i)) >= 0.992) return false;
    }
    return true;
}

std::vector<double> differenceSeries(const std::vector<double>& x, int lag) {
    if (lag <= 0 || x.size() <= static_cast<size_t>(lag)) return {};
    std::vector<double> out(x.size() - static_cast<size_t>(lag));
    for (size_t i = static_cast<size_t>(lag); i < x.size(); ++i) {
        out[i - static_cast<size_t>(lag)] = x[i] - x[i - static_cast<size_t>(lag)];
    }
    return out;
}

// Estimate non-seasonal differencing order d in {0, 1, 2} via KPSS + variance criterion
int chooseDiffOrder(const std::vector<double>& y) {
    if (y.size() < 16) return 0;
    auto kpss0 = runKpssTest(y, false);
    auto adf0 = runAdfTest(y, false);
    if (kpss0.ok && adf0.ok && kpss0.stationary_5pct && adf0.stationary_5pct) {
        return 0;
    }
    const auto d1 = differenceSeries(y, 1);
    auto kpss1 = runKpssTest(d1, false);
    auto adf1 = runAdfTest(d1, false);
    if (kpss1.ok && kpss1.stationary_5pct) {
        return 1;
    }
    if (adf1.ok && adf1.stationary_5pct) {
        return 1;
    }
    // Only take a second difference if it meaningfully cuts variance; d=2 prediction cones expand fast
    const auto d2 = differenceSeries(d1, 1);
    auto varOf = [](const std::vector<double>& v) {
        double m = 0.0;
        for (double a : v) m += a;
        m /= static_cast<double>(v.size());
        double s = 0.0;
        for (double a : v) s += (a - m) * (a - m);
        return s / std::max<double>(1.0, static_cast<double>(v.size() - 1));
    };
    return (d2.size() >= 10 && varOf(d2) < 0.75 * varOf(d1)) ? 2 : 1;
}

struct SarimaCandidateFit {
    ForecastResult result;
    double aicc = std::numeric_limits<double>::infinity();
};

SarimaCandidateFit fitSingleSarimaOrder(const std::vector<double>& u_series,
                                        int horizon,
                                        int p, int d, int q,
                                        int P, int D, int Q, int m,
                                        size_t common_burn_lag = 0) {
    SarimaCandidateFit out;
    const size_t n = u_series.size();
    if (n < 12 || horizon < 1 || p < 0 || d < 0 || q < 0 || P < 0 || D < 0 || Q < 0 || m < 1) return out;
    if (static_cast<size_t>(D) * static_cast<size_t>(m) + static_cast<size_t>(d) >= n) return out;

    // Apply differencing: first seasonal D times (lag m), then non-seasonal d times (lag 1)
    std::vector<std::vector<double>> diff_history;
    std::vector<double> w = u_series;
    for (int i = 0; i < D; ++i) {
        diff_history.push_back(w);
        w = differenceSeries(w, m);
    }
    for (int i = 0; i < d; ++i) {
        diff_history.push_back(w);
        w = differenceSeries(w, 1);
    }

    const size_t nw = w.size();
    const size_t max_ar_lag = static_cast<size_t>(p) + static_cast<size_t>(P) * static_cast<size_t>(m);
    const size_t max_ma_lag = static_cast<size_t>(q) + static_cast<size_t>(Q) * static_cast<size_t>(m);
    const size_t max_lag = std::max({max_ar_lag, max_ma_lag, common_burn_lag});
    if (nw <= max_lag + 6) return out;

    double w_mean = 0.0;
    for (double v : w) w_mean += v;
    w_mean /= static_cast<double>(nw);
    double w_var = 0.0;
    for (double v : w) {
        const double dv = v - w_mean;
        w_var += dv * dv;
    }
    const double w_scale = std::max({std::sqrt(w_var / static_cast<double>(nw)), std::abs(w_mean), 1.0});
    const double resid_cap = 1e6 * w_scale;
    const bool include_const = (d + D == 0);

    // Parameter vector layout: [const (if include_const), phi_1..p, Phi_1..P, theta_1..q, Theta_1..Q]
    const int n_const = include_const ? 1 : 0;
    const int n_params = n_const + p + P + q + Q;

    auto unpackPolys = [&](const std::vector<double>& par,
                           double& c_out,
                           std::vector<double>& ar_combined,
                           std::vector<double>& ma_combined,
                           std::vector<double>& phi_out,
                           std::vector<double>& theta_out) -> bool {
        int idx = 0;
        c_out = include_const ? par[idx++] : 0.0;

        phi_out.assign(static_cast<size_t>(p), 0.0);
        for (int i = 0; i < p; ++i) phi_out[static_cast<size_t>(i)] = par[idx++];
        std::vector<double> Phi(static_cast<size_t>(P), 0.0);
        for (int i = 0; i < P; ++i) Phi[static_cast<size_t>(i)] = par[idx++];

        theta_out.assign(static_cast<size_t>(q), 0.0);
        for (int i = 0; i < q; ++i) theta_out[static_cast<size_t>(i)] = par[idx++];
        std::vector<double> Theta(static_cast<size_t>(Q), 0.0);
        for (int i = 0; i < Q; ++i) Theta[static_cast<size_t>(i)] = par[idx++];

        // Check individual polynomial stability/invertibility
        if (!polynomialStable(phi_out) || !polynomialStable(Phi)) return false;
        std::vector<double> neg_theta(theta_out.size()), neg_Theta(Theta.size());
        for (size_t i = 0; i < theta_out.size(); ++i) neg_theta[i] = -theta_out[i];
        for (size_t i = 0; i < Theta.size(); ++i) neg_Theta[i] = -Theta[i];
        if (!polynomialStable(neg_theta) || !polynomialStable(neg_Theta)) return false;

        // Build full lag polynomials: phi_poly(B) = 1 - phi_1 B - ... ; Phi_poly(B^m) = 1 - Phi_1 B^m - ...
        std::vector<double> p_ns(static_cast<size_t>(p + 1), 0.0);
        p_ns[0] = 1.0;
        for (int i = 0; i < p; ++i) p_ns[static_cast<size_t>(i + 1)] = -phi_out[static_cast<size_t>(i)];

        std::vector<double> p_s(static_cast<size_t>(P * m + 1), 0.0);
        p_s[0] = 1.0;
        for (int i = 0; i < P; ++i) p_s[static_cast<size_t>((i + 1) * m)] = -Phi[static_cast<size_t>(i)];

        const auto ar_poly = multiplyPoly(p_ns, p_s); // 1 - a_1 B - a_2 B^2 ...
        ar_combined.assign(ar_poly.size() - 1, 0.0);
        for (size_t k = 1; k < ar_poly.size(); ++k) ar_combined[k - 1] = -ar_poly[k];

        std::vector<double> q_ns(static_cast<size_t>(q + 1), 0.0);
        q_ns[0] = 1.0;
        for (int i = 0; i < q; ++i) q_ns[static_cast<size_t>(i + 1)] = theta_out[static_cast<size_t>(i)];

        std::vector<double> q_s(static_cast<size_t>(Q * m + 1), 0.0);
        q_s[0] = 1.0;
        for (int i = 0; i < Q; ++i) q_s[static_cast<size_t>((i + 1) * m)] = Theta[static_cast<size_t>(i)];

        const auto ma_poly = multiplyPoly(q_ns, q_s); // 1 + b_1 B + b_2 B^2 ...
        ma_combined.assign(ma_poly.size() - 1, 0.0);
        for (size_t k = 1; k < ma_poly.size(); ++k) ma_combined[k - 1] = ma_poly[k];
        return true;
    };

    auto evalCss = [&](const std::vector<double>& par, std::vector<double>* resid_out = nullptr) -> double {
        double c_val = 0.0;
        std::vector<double> ar_c, ma_c, phi_v, th_v;
        if (!unpackPolys(par, c_val, ar_c, ma_c, phi_v, th_v)) {
            return 1e250;
        }

        std::vector<double> eps(nw, 0.0);
        double sse = 0.0;
        for (size_t t = max_lag; t < nw; ++t) {
            double pred = c_val;
            for (size_t i = 0; i < ar_c.size(); ++i) {
                pred += ar_c[i] * w[t - 1 - i];
            }
            for (size_t j = 0; j < ma_c.size(); ++j) {
                pred += ma_c[j] * eps[t - 1 - j];
            }
            const double e = w[t] - pred;
            if (!std::isfinite(e) || std::abs(e) > resid_cap) return 1e250;
            eps[t] = e;
            sse += e * e;
        }
        if (resid_out) *resid_out = std::move(eps);
        return sse;
    };

    // Smart initial guess via OLS for pure AR or small shrunk values
    std::vector<double> init(static_cast<size_t>(n_params), 0.0);
    std::vector<double> step(static_cast<size_t>(n_params), 0.12);
    if (include_const) {
        init[0] = w_mean;
        step[0] = std::max(0.1 * std::abs(w_mean), 0.05);
    }
    if (p > 0 && q == 0 && P == 0 && Q == 0) {
        // Exact Yule-Walker / OLS AR(p) initialization
        const size_t rows = nw - static_cast<size_t>(p);
        Eigen::MatrixXd X(static_cast<Eigen::Index>(rows), p + n_const);
        Eigen::VectorXd yt(static_cast<Eigen::Index>(rows));
        for (size_t r = 0; r < rows; ++r) {
            const size_t t = r + static_cast<size_t>(p);
            yt(static_cast<Eigen::Index>(r)) = w[t];
            Eigen::Index col = 0;
            if (include_const) X(static_cast<Eigen::Index>(r), col++) = 1.0;
            for (int j = 1; j <= p; ++j) X(static_cast<Eigen::Index>(r), col++) = w[t - static_cast<size_t>(j)];
        }
        const auto ols = solveOls(X, yt);
        if (ols.ok) {
            std::vector<double> cand(static_cast<size_t>(n_params), 0.0);
            for (int i = 0; i < n_params; ++i) cand[static_cast<size_t>(i)] = ols.beta(i);
            if (evalCss(cand) < 1e200) init = cand;
        }
    } else {
        for (int i = n_const; i < n_params; ++i) {
            init[static_cast<size_t>(i)] = (i < n_const + p + P) ? 0.25 / static_cast<double>(p + P) : 0.1;
        }
    }

    NelderMeadResult opt;
    if (n_params > 0) {
        // Primary: L-BFGS-B quasi-Newton optimizer on CSS objective (with Nelder-Mead fallback)
        Eigen::VectorXd x0(n_params), lb(n_params), ub(n_params);
        for (int i = 0; i < n_params; ++i) {
            x0(i) = init[static_cast<size_t>(i)];
            if (i < n_const) {
                lb(i) = -std::numeric_limits<double>::infinity();
                ub(i) = std::numeric_limits<double>::infinity();
            } else {
                lb(i) = -0.98;
                ub(i) = 0.98;
            }
        }
        auto cssEig = [&](const Eigen::VectorXd& xv) -> double {
            std::vector<double> pv(static_cast<size_t>(n_params));
            for (int i = 0; i < n_params; ++i) pv[static_cast<size_t>(i)] = xv(i);
            const double val = evalCss(pv);
            return (std::isfinite(val) && val < 1e200) ? val : std::numeric_limits<double>::quiet_NaN();
        };
        const auto lbf = lbfgsbMinimize(cssEig, x0, lb, ub, 120, 1e-6);
        if (std::isfinite(lbf.fval) && lbf.fval < 1e200 && lbf.params.size() == n_params) {
            opt.params.resize(static_cast<size_t>(n_params));
            for (int i = 0; i < n_params; ++i) opt.params[static_cast<size_t>(i)] = lbf.params(i);
            opt.fval = lbf.fval;
            opt.converged = lbf.converged;
        }
        if (!opt.converged || opt.params.empty()) {
            const auto nm = nelderMeadMinimize([&](const std::vector<double>& par) { return evalCss(par); },
                                               opt.params.empty() ? init : opt.params, step, 500, 1e-7);
            if (nm.fval < opt.fval || opt.params.empty()) opt = nm;
        }
    } else {
        opt.params = init;
        opt.fval = evalCss(init);
        opt.converged = true;
    }

    std::vector<double> eps_w;
    const double sse = evalCss(opt.params, &eps_w);
    if (!std::isfinite(sse) || sse >= 1e200) return out;

    double c_val = 0.0;
    std::vector<double> ar_c, ma_c, phi_v, th_v;
    if (!unpackPolys(opt.params, c_val, ar_c, ma_c, phi_v, th_v)) return out;

    const size_t eff_n = nw - max_lag;
    const double sigma2 = std::max(sse / static_cast<double>(eff_n), 1e-18);
    const double ll = -0.5 * static_cast<double>(eff_n) * (std::log(2.0 * kPi * sigma2) + 1.0);
    const int k_total = n_params + 1; // +1 for variance
    const double aic = 2.0 * static_cast<double>(k_total) - 2.0 * ll;
    const double bic = std::log(static_cast<double>(eff_n)) * static_cast<double>(k_total) - 2.0 * ll;
    const double aicc = (eff_n > static_cast<size_t>(k_total + 1))
                            ? (aic + (2.0 * k_total * (k_total + 1)) / static_cast<double>(eff_n - k_total - 1))
                            : std::numeric_limits<double>::infinity();

    // Forecast differenced series w for h steps
    std::vector<double> w_ext = w;
    std::vector<double> e_ext = eps_w;
    w_ext.reserve(nw + static_cast<size_t>(horizon));
    e_ext.reserve(nw + static_cast<size_t>(horizon));
    for (int h = 0; h < horizon; ++h) {
        const size_t t = nw + static_cast<size_t>(h);
        double pred = c_val;
        for (size_t i = 0; i < ar_c.size(); ++i) pred += ar_c[i] * w_ext[t - 1 - i];
        for (size_t j = 0; j < ma_c.size(); ++j) pred += ma_c[j] * e_ext[t - 1 - j];
        w_ext.push_back(pred);
        e_ext.push_back(0.0);
    }

    // Re-integrate differenced forecasts back to original level
    std::vector<double> level_ext = w_ext;
    // Undo non-seasonal diffs (reverse order of application)
    for (int i = d - 1; i >= 0; --i) {
        const auto& base = diff_history[static_cast<size_t>(D + i)];
        std::vector<double> undiff = base;
        undiff.reserve(base.size() + static_cast<size_t>(horizon));
        for (int h = 0; h < horizon; ++h) {
            undiff.push_back(undiff.back() + level_ext[level_ext.size() - static_cast<size_t>(horizon) + static_cast<size_t>(h)]);
        }
        level_ext = std::move(undiff);
    }
    for (int i = D - 1; i >= 0; --i) {
        const auto& base = diff_history[static_cast<size_t>(i)];
        std::vector<double> undiff = base;
        undiff.reserve(base.size() + static_cast<size_t>(horizon));
        for (int h = 0; h < horizon; ++h) {
            const size_t t = base.size() + static_cast<size_t>(h);
            undiff.push_back(undiff[t - static_cast<size_t>(m)] +
                             level_ext[level_ext.size() - static_cast<size_t>(horizon) + static_cast<size_t>(h)]);
        }
        level_ext = std::move(undiff);
    }

    // Compute exact integrated MA(infinity) psi-weights for multi-step prediction intervals:
    // Phi_star(B) = (1 - B)^d (1 - B^m)^D * AR_poly(B)
    std::vector<double> phi_star(ar_c.size() + 1, 0.0);
    phi_star[0] = 1.0;
    for (size_t i = 0; i < ar_c.size(); ++i) phi_star[i + 1] = -ar_c[i];
    for (int i = 0; i < d; ++i) phi_star = multiplyPoly(phi_star, {1.0, -1.0});
    for (int i = 0; i < D; ++i) {
        std::vector<double> sdiff(static_cast<size_t>(m + 1), 0.0);
        sdiff[0] = 1.0;
        sdiff[static_cast<size_t>(m)] = -1.0;
        phi_star = multiplyPoly(phi_star, sdiff);
    }

    std::vector<double> theta_poly(ma_c.size() + 1, 0.0);
    theta_poly[0] = 1.0;
    for (size_t i = 0; i < ma_c.size(); ++i) theta_poly[i + 1] = ma_c[i];

    std::vector<double> psi(static_cast<size_t>(horizon), 0.0);
    psi[0] = 1.0;
    for (int j = 1; j < horizon; ++j) {
        double val = (static_cast<size_t>(j) < theta_poly.size()) ? theta_poly[static_cast<size_t>(j)] : 0.0;
        for (size_t k = 1; k < phi_star.size() && k <= static_cast<size_t>(j); ++k) {
            val -= phi_star[k] * psi[static_cast<size_t>(j) - k];
        }
        psi[static_cast<size_t>(j)] = val;
    }

    ForecastResult& res = out.result;
    res.kind = ForecastModelKind::Sarimax;
    res.ar_order = p;
    res.diff_order = d;
    res.ma_order = q;
    res.ar_coefs = phi_v;
    res.ma_coefs = th_v;
    res.aic = aic;
    res.bic = bic;
    res.log_likelihood = ll;
    res.sigma2 = sigma2;
    res.converged = true;

    // One-step-ahead in-sample fitted values & residuals (aligned to original u_series length)
    const size_t diff_offset = n - nw;
    res.fitted.assign(n, kNaN);
    res.residuals.assign(n, kNaN);
    for (size_t t = static_cast<size_t>(max_lag); t < nw; ++t) {
        const size_t orig_t = t + diff_offset;
        res.residuals[orig_t] = eps_w[t];
        res.fitted[orig_t] = u_series[orig_t] - eps_w[t];
    }

    res.point_forecast.resize(static_cast<size_t>(horizon));
    res.lower_80.resize(static_cast<size_t>(horizon));
    res.upper_80.resize(static_cast<size_t>(horizon));
    res.lower_95.resize(static_cast<size_t>(horizon));
    res.upper_95.resize(static_cast<size_t>(horizon));

    double cum_psi2 = 0.0;
    for (int h = 0; h < horizon; ++h) {
        cum_psi2 += psi[static_cast<size_t>(h)] * psi[static_cast<size_t>(h)];
        const double se_h = std::sqrt(sigma2 * cum_psi2);
        const double fc = level_ext[n + static_cast<size_t>(h)];
        res.point_forecast[static_cast<size_t>(h)] = fc;
        res.lower_80[static_cast<size_t>(h)] = fc - kZ80 * se_h;
        res.upper_80[static_cast<size_t>(h)] = fc + kZ80 * se_h;
        res.lower_95[static_cast<size_t>(h)] = fc - kZ95 * se_h;
        res.upper_95[static_cast<size_t>(h)] = fc + kZ95 * se_h;
    }

    std::ostringstream ps;
    if (m > 1 && (P > 0 || D > 0 || Q > 0)) {
        ps << "SARIMA(" << p << "," << d << "," << q << ")(" << P << "," << D << "," << Q << ")[" << m << "]";
    } else {
        ps << "ARIMA(" << p << "," << d << "," << q << ")";
    }
    res.model_name = ps.str();

    std::ostringstream desc;
    desc << res.model_name << " | sigma=" << std::sqrt(sigma2);
    if (!phi_v.empty()) {
        desc << " | AR=[";
        for (size_t i = 0; i < phi_v.size(); ++i) desc << (i ? "," : "") << phi_v[i];
        desc << "]";
    }
    if (!th_v.empty()) {
        desc << " | MA=[";
        for (size_t i = 0; i < th_v.size(); ++i) desc << (i ? "," : "") << th_v[i];
        desc << "]";
    }
    res.param_summary = desc.str();
    out.aicc = aicc;
    return out;
}

enum class EtsSpec {
    ANN,  // Simple Exponential Smoothing
    AAN,  // Holt Linear Trend
    AAdN, // Damped Holt Trend
    AAA,  // Additive Holt-Winters
    MAM   // Multiplicative Error + Additive Trend + Multiplicative Seasonality
};

const char* etsSpecName(EtsSpec spec) {
    switch (spec) {
        case EtsSpec::ANN:  return "ETS(A,N,N)";
        case EtsSpec::AAN:  return "ETS(A,A,N)";
        case EtsSpec::AAdN: return "ETS(A,Ad,N)";
        case EtsSpec::AAA:  return "ETS(A,A,A)";
        case EtsSpec::MAM:  return "ETS(M,A,M)";
    }
    return "ETS";
}

struct EtsFitInternal {
    ForecastResult result;
    double aicc = std::numeric_limits<double>::infinity();
};

EtsFitInternal fitSingleEts(const std::vector<double>& y, int horizon, EtsSpec spec, int m) {
    EtsFitInternal out;
    const size_t n = y.size();
    const bool has_trend = (spec != EtsSpec::ANN);
    const bool damped = (spec == EtsSpec::AAdN);
    const bool seasonal = (spec == EtsSpec::AAA || spec == EtsSpec::MAM);
    const bool mult_season = (spec == EtsSpec::MAM);

    if (seasonal && (m < 2 || n < static_cast<size_t>(2 * m + 2))) return out;
    if (mult_season) {
        for (double v : y) {
            if (v <= 1e-9) return out;
        }
    }

    // Heuristic initial states (Hyndman standard)
    double init_l = y[0];
    double init_b = 0.0;
    std::vector<double> init_s(seasonal ? static_cast<size_t>(m) : 0, mult_season ? 1.0 : 0.0);

    if (!seasonal) {
        const size_t k = std::min<size_t>(n, 6);
        init_l = y[0];
        if (has_trend && k >= 2) {
            init_b = (y[k - 1] - y[0]) / static_cast<double>(k - 1);
        }
    } else {
        double m1 = 0.0, m2 = 0.0;
        for (int i = 0; i < m; ++i) {
            m1 += y[static_cast<size_t>(i)];
            m2 += y[static_cast<size_t>(i + m)];
        }
        m1 /= static_cast<double>(m);
        m2 /= static_cast<double>(m);
        init_l = m1;
        init_b = (m2 - m1) / static_cast<double>(m);
        for (int i = 0; i < m; ++i) {
            init_s[static_cast<size_t>(i)] = mult_season ? (y[static_cast<size_t>(i)] / std::max(m1, 1e-9))
                                                         : (y[static_cast<size_t>(i)] - m1);
        }
    }

    // Parameter vector in unconstrained logit space: [alpha_u, (beta_u), (phi_u), (gamma_u)]
    std::vector<double> init_par;
    init_par.push_back(-0.8); // alpha ~ 0.31
    if (has_trend) init_par.push_back(-2.2); // beta ~ 0.10 * alpha
    if (damped) init_par.push_back(1.2);     // phi ~ 0.94
    if (seasonal) init_par.push_back(-1.5);  // gamma ~ 0.18 * (1 - alpha)

    auto runFilter = [&](const std::vector<double>& par,
                         std::vector<double>* fitted_out,
                         std::vector<double>* resid_out,
                         double& out_l, double& out_b, std::vector<double>& out_s,
                         double& alpha, double& beta, double& phi, double& gamma) -> double {
        size_t idx = 0;
        alpha = 0.01 + 0.97 * sigmoid(par[idx++]);
        beta = has_trend ? (0.001 + (alpha - 0.001) * 0.95 * sigmoid(par[idx++])) : 0.0;
        phi = damped ? (0.80 + 0.185 * sigmoid(par[idx++])) : 1.0;
        gamma = seasonal ? (0.001 + (1.0 - alpha) * 0.95 * sigmoid(par[idx++])) : 0.0;

        double l = init_l;
        double b = init_b;
        std::vector<double> s = init_s;

        if (fitted_out) fitted_out->resize(n);
        if (resid_out) resid_out->resize(n);

        double sse = 0.0;
        double log_scale_sum = 0.0;

        for (size_t t = 0; t < n; ++t) {
            const size_t si = seasonal ? (t % static_cast<size_t>(m)) : 0;
            const double prev_s = seasonal ? s[si] : (mult_season ? 1.0 : 0.0);
            const double trend_term = has_trend ? (phi * b) : 0.0;
            const double yhat = mult_season ? ((l + trend_term) * prev_s)
                                            : (l + trend_term + (seasonal ? prev_s : 0.0));
            const double e = y[t] - yhat;
            if (!std::isfinite(yhat) || !std::isfinite(e)) return 1e250;

            if (fitted_out) (*fitted_out)[t] = yhat;
            if (resid_out) (*resid_out)[t] = e;

            if (mult_season) {
                const double rel_e = e / std::max(std::abs(yhat), 1e-9);
                sse += rel_e * rel_e;
                log_scale_sum += std::log(std::max(std::abs(yhat), 1e-9));
            } else {
                sse += e * e;
            }

            const double prev_l = l;
            if (mult_season) {
                const double denom_s = std::max(prev_s, 1e-9);
                l = prev_l + trend_term + alpha * (e / denom_s);
                if (has_trend) b = trend_term + beta * (e / denom_s);
                if (seasonal) s[si] = std::max(1e-4, prev_s + gamma * (e / std::max(prev_l + trend_term, 1e-9)));
            } else {
                l = prev_l + trend_term + alpha * e;
                if (has_trend) b = trend_term + beta * e;
                if (seasonal) s[si] = prev_s + gamma * e;
            }
        }

        out_l = l;
        out_b = b;
        out_s = std::move(s);

        const double sigma2 = std::max(sse / static_cast<double>(n), 1e-18);
        // Negative log-likelihood (up to constant)
        return 0.5 * static_cast<double>(n) * std::log(sigma2) + log_scale_sum;
    };

    double l_end = 0.0, b_end = 0.0, alpha = 0.2, beta = 0.0, phi = 1.0, gamma = 0.0;
    std::vector<double> s_end;

    auto opt = nelderMeadMinimize(
        [&](const std::vector<double>& p) {
            return runFilter(p, nullptr, nullptr, l_end, b_end, s_end, alpha, beta, phi, gamma);
        },
        init_par, std::vector<double>(init_par.size(), 0.6), 450, 1e-7);

    std::vector<double> fitted, resid;
    const double nll_core = runFilter(opt.params, &fitted, &resid, l_end, b_end, s_end, alpha, beta, phi, gamma);
    if (!std::isfinite(nll_core) || nll_core >= 1e200) return out;

    double sse_add = 0.0;
    for (double e : resid) sse_add += e * e;
    const double sigma2 = std::max(sse_add / static_cast<double>(n), 1e-18);

    const double ll = -nll_core - 0.5 * static_cast<double>(n) * (std::log(2.0 * kPi) + 1.0);
    const int k_params = static_cast<int>(init_par.size()) + 1 + (has_trend ? 2 : 1) + (seasonal ? m : 0);
    const double aic = 2.0 * static_cast<double>(k_params) - 2.0 * ll;
    const double bic = std::log(static_cast<double>(n)) * static_cast<double>(k_params) - 2.0 * ll;
    const double aicc = (n > static_cast<size_t>(k_params + 1))
                            ? (aic + (2.0 * k_params * (k_params + 1)) / static_cast<double>(n - k_params - 1))
                            : std::numeric_limits<double>::infinity();

    ForecastResult& res = out.result;
    res.model_name = etsSpecName(spec);
    res.kind = ForecastModelKind::AutoEts;
    res.fitted = std::move(fitted);
    res.residuals = std::move(resid);
    res.aic = aic;
    res.bic = bic;
    res.log_likelihood = ll;
    res.sigma2 = sigma2;
    res.converged = true;

    res.point_forecast.resize(static_cast<size_t>(horizon));
    res.lower_80.resize(static_cast<size_t>(horizon));
    res.upper_80.resize(static_cast<size_t>(horizon));
    res.lower_95.resize(static_cast<size_t>(horizon));
    res.upper_95.resize(static_cast<size_t>(horizon));

    double phi_sum = 0.0;
    double phi_pow = 1.0;
    double cum_c2 = 1.0;
    for (int h = 1; h <= horizon; ++h) {
        phi_pow *= phi;
        phi_sum += phi_pow;
        const double base = l_end + (has_trend ? (phi_sum * b_end) : 0.0);
        const size_t si = seasonal ? ((n + static_cast<size_t>(h - 1)) % static_cast<size_t>(m)) : 0;
        const double fc = mult_season ? (base * s_end[si]) : (base + (seasonal ? s_end[si] : 0.0));

        // Exact additive state-space variance growth c_j = alpha + beta * phi_j (+ gamma if j mod m == 0)
        if (h > 1) {
            const int j = h - 1;
            const double phi_j = damped ? (phi * (1.0 - std::pow(phi, j)) / std::max(1.0 - phi, 1e-6))
                                        : static_cast<double>(j);
            double c_j = alpha + (has_trend ? beta * phi_j : 0.0);
            if (seasonal && (j % m == 0)) c_j += gamma;
            cum_c2 += c_j * c_j;
        }
        const double se_h = std::sqrt(sigma2 * cum_c2);
        res.point_forecast[static_cast<size_t>(h - 1)] = fc;
        res.lower_80[static_cast<size_t>(h - 1)] = fc - kZ80 * se_h;
        res.upper_80[static_cast<size_t>(h - 1)] = fc + kZ80 * se_h;
        res.lower_95[static_cast<size_t>(h - 1)] = fc - kZ95 * se_h;
        res.upper_95[static_cast<size_t>(h - 1)] = fc + kZ95 * se_h;
    }

    char pbuf[160];
    std::snprintf(pbuf, sizeof(pbuf), "%s | a=%.3f b=%.3f phi=%.3f g=%.3f",
                  res.model_name.c_str(), alpha, beta, phi, gamma);
    res.param_summary = pbuf;
    out.aicc = aicc;
    return out;
}

} // namespace

const char* forecastModelLabel(ForecastModelKind kind) noexcept {
    switch (kind) {
        case ForecastModelKind::Sarimax:           return "SARIMA / SARIMAX";
        case ForecastModelKind::AutoEts:           return "Auto-ETS (Holt-Winters)";
        case ForecastModelKind::Theta:             return "Theta Method";
        case ForecastModelKind::ProphetAdditive:   return "Prophet-Style Additive";
        case ForecastModelKind::KalmanRts:         return "Kalman Filter & RTS";
        case ForecastModelKind::RegularizedLinear: return "Lagged Elastic Net";
        case ForecastModelKind::NativeGbdt:        return "Native C++ GBDT";
        case ForecastModelKind::EnsembleStack:     return "Ensemble Stack";
    }
    return "Forecast Model";
}

std::vector<std::vector<double>> extrapolateExogenousFeatures(
    const std::vector<std::vector<double>>& exog_train,
    int horizon) {
    if (horizon <= 0) return {};
    std::vector<std::vector<double>> future(exog_train.size(), std::vector<double>(static_cast<size_t>(horizon), 0.0));
    for (size_t c = 0; c < exog_train.size(); ++c) {
        const auto& col = exog_train[c];
        if (col.empty()) continue;
        // Heavily damp recent drift (0.70^h) so extrapolated covariates do not fly off into fantasy
        const size_t n = col.size();
        const double last = col.back();
        double slope = 0.0;
        if (n >= 5) {
            slope = (col[n - 1] - col[n - 5]) / 4.0;
        }
        double cur = last;
        for (int h = 0; h < horizon; ++h) {
            slope *= 0.70;
            cur += slope;
            future[c][static_cast<size_t>(h)] = cur;
        }
    }
    return future;
}

ForecastResult fitSarimax(const std::vector<double>& y,
                          int horizon,
                          const SarimaxConfig& cfg,
                          const std::vector<std::vector<double>>& exog_train,
                          const std::vector<std::vector<double>>& exog_future) {
    ForecastResult fail;
    fail.model_name = "SARIMAX";
    fail.kind = ForecastModelKind::Sarimax;
    const size_t n = y.size();
    if (n < 14 || horizon < 1) {
        fail.error = "Need at least 14 observations for SARIMA/SARIMAX.";
        return fail;
    }
    for (double v : y) {
        if (!std::isfinite(v)) {
            fail.error = "SARIMA/SARIMAX input contains non-finite values.";
            return fail;
        }
    }
    if (cfg.seasonal_period < 1 || (!cfg.auto_order && (cfg.p < 0 || cfg.d < 0 || cfg.q < 0 || cfg.P < 0 || cfg.D < 0 || cfg.Q < 0))) {
        fail.error = "SARIMA orders must be non-negative and seasonal_period >= 1.";
        return fail;
    }

    // Handle optional exogenous regressors via regression with SARIMA errors: y = X*beta + u
    std::vector<double> u_series = y;
    std::vector<double> exog_in_sample(n, 0.0);
    std::vector<double> exog_fc(static_cast<size_t>(horizon), 0.0);
    bool used_exog = false;
    Eigen::VectorXd exog_beta;

    if (!exog_train.empty()) {
        const size_t k_ex = exog_train.size();
        bool valid_exog = true;
        for (const auto& col : exog_train) {
            if (col.size() != n) {
                valid_exog = false;
                break;
            }
        }
        if (valid_exog && n > k_ex + 8) {
            Eigen::MatrixXd X(static_cast<Eigen::Index>(n), static_cast<Eigen::Index>(k_ex + 1));
            Eigen::VectorXd yv = Eigen::Map<const Eigen::VectorXd>(y.data(), static_cast<Eigen::Index>(n));
            for (size_t r = 0; r < n; ++r) {
                X(static_cast<Eigen::Index>(r), 0) = 1.0;
                for (size_t c = 0; c < k_ex; ++c) {
                    X(static_cast<Eigen::Index>(r), static_cast<Eigen::Index>(c + 1)) = exog_train[c][r];
                }
            }
            const OlsResult ols = solveOls(X, yv);
            if (ols.ok) {
                used_exog = true;
                exog_beta = ols.beta;
                bool fut_valid = (exog_future.size() == k_ex);
                if (fut_valid) {
                    for (const auto& col : exog_future) {
                        if (col.size() != static_cast<size_t>(horizon)) {
                            fut_valid = false;
                            break;
                        }
                    }
                }
                const auto fut = fut_valid
                                     ? exog_future
                                     : extrapolateExogenousFeatures(exog_train, horizon);
                for (size_t r = 0; r < n; ++r) {
                    double xb = 0.0;
                    for (size_t c = 0; c < k_ex; ++c) xb += exog_beta(static_cast<Eigen::Index>(c + 1)) * exog_train[c][r];
                    exog_in_sample[r] = xb;
                    u_series[r] = y[r] - xb;
                }
                for (int h = 0; h < horizon; ++h) {
                    double xb = 0.0;
                    for (size_t c = 0; c < k_ex; ++c) xb += exog_beta(static_cast<Eigen::Index>(c + 1)) * fut[c][static_cast<size_t>(h)];
                    exog_fc[static_cast<size_t>(h)] = xb;
                }
            }
        }
    }

    const int m = (cfg.seasonal_period > 1 && static_cast<size_t>(cfg.seasonal_period) <= n / 3)
                      ? cfg.seasonal_period
                      : 1;

    SarimaCandidateFit best;
    if (!cfg.auto_order) {
        if ((cfg.P > 0 || cfg.D > 0 || cfg.Q > 0) && m <= 1) {
            fail.error = "Insufficient observations for requested seasonal SARIMA orders (need at least 3 * seasonal_period).";
            return fail;
        }
        best = fitSingleSarimaOrder(u_series, horizon, cfg.p, cfg.d, cfg.q,
                                    cfg.P, cfg.D, cfg.Q, m);
    } else {
        const int d_auto = chooseDiffOrder(u_series);
        int D_auto = 0;
        if (m > 1 && n >= static_cast<size_t>(m) * 3 + 6) {
            std::vector<double> w_d = u_series;
            for (int i = 0; i < d_auto; ++i) w_d = differenceSeries(w_d, 1);
            const auto acf_m = computeAcf(w_d, m);
            if (acf_m.size() > static_cast<size_t>(m) && acf_m[static_cast<size_t>(m)] > 0.45) {
                D_auto = 1;
            }
        }

        // Hold (d_auto, D_auto) and common burn-in window fixed so AICc is strictly comparable
        struct Order { int p, d, q, P, D, Q; };
        std::vector<Order> grid = {
            {1, d_auto, 0, 0, D_auto, 0},
            {0, d_auto, 1, 0, D_auto, 0},
            {1, d_auto, 1, 0, D_auto, 0},
            {2, d_auto, 0, 0, D_auto, 0},
            {2, d_auto, 1, 0, D_auto, 0},
            {0, d_auto, 2, 0, D_auto, 0}
        };
        if (m > 1) {
            grid.push_back({1, d_auto, 0, 1, D_auto, 0});
            grid.push_back({1, d_auto, 1, 0, D_auto, 1});
            grid.push_back({0, d_auto, 1, 1, D_auto, 0});
        }

        size_t common_burn = 2;
        for (const auto& o : grid) {
            common_burn = std::max(common_burn, static_cast<size_t>(o.p) + static_cast<size_t>(o.P) * static_cast<size_t>(m));
            common_burn = std::max(common_burn, static_cast<size_t>(o.q) + static_cast<size_t>(o.Q) * static_cast<size_t>(m));
        }

        for (const auto& o : grid) {
            auto cand = fitSingleSarimaOrder(u_series, horizon, o.p, o.d, o.q, o.P, o.D, o.Q, m, common_burn);
            if (cand.result.converged && cand.aicc < best.aicc) {
                best = std::move(cand);
            }
        }
    }

    if (!best.result.converged) {
        fail.error = "SARIMA/SARIMAX optimization did not converge on this series.";
        return fail;
    }

    if (used_exog) {
        best.result.model_name += "+X";
        for (size_t r = 0; r < n; ++r) {
            if (std::isfinite(best.result.fitted[r])) best.result.fitted[r] += exog_in_sample[r];
        }
        for (int h = 0; h < horizon; ++h) {
            best.result.point_forecast[static_cast<size_t>(h)] += exog_fc[static_cast<size_t>(h)];
            best.result.lower_80[static_cast<size_t>(h)] += exog_fc[static_cast<size_t>(h)];
            best.result.upper_80[static_cast<size_t>(h)] += exog_fc[static_cast<size_t>(h)];
            best.result.lower_95[static_cast<size_t>(h)] += exog_fc[static_cast<size_t>(h)];
            best.result.upper_95[static_cast<size_t>(h)] += exog_fc[static_cast<size_t>(h)];
        }
        best.result.param_summary += " + " + std::to_string(exog_train.size()) + " exog";
    }

    return best.result;
}

ForecastResult fitAutoEts(const std::vector<double>& y, int horizon, const EtsConfig& cfg) {
    ForecastResult fail;
    fail.model_name = "Auto-ETS";
    fail.kind = ForecastModelKind::AutoEts;
    if (y.size() < 8 || horizon < 1) {
        fail.error = "Need at least 8 observations for Auto-ETS.";
        return fail;
    }
    for (double v : y) {
        if (!std::isfinite(v)) {
            fail.error = "Auto-ETS input contains non-finite values.";
            return fail;
        }
    }

    const bool has_season = (cfg.seasonal_period > 1 && y.size() >= 2 &&
                             static_cast<size_t>(cfg.seasonal_period) <= (y.size() - 2) / 2);
    std::vector<EtsSpec> specs;
    if (!cfg.auto_select) {
        specs.push_back(has_season ? EtsSpec::AAA : (cfg.allow_damped ? EtsSpec::AAdN : EtsSpec::AAN));
    } else {
        specs = {EtsSpec::ANN, EtsSpec::AAN};
        if (cfg.allow_damped) specs.push_back(EtsSpec::AAdN);
        if (has_season) {
            specs.push_back(EtsSpec::AAA);
            if (cfg.allow_multiplicative) specs.push_back(EtsSpec::MAM);
        }
    }

    EtsFitInternal best;
    for (auto sp : specs) {
        auto cand = fitSingleEts(y, horizon, sp, cfg.seasonal_period);
        if (cand.result.converged && cand.aicc < best.aicc) {
            best = std::move(cand);
        }
    }

    if (!best.result.converged) {
        fail.error = "Auto-ETS failed to fit any valid specification.";
        return fail;
    }
    return best.result;
}

ForecastResult fitTheta(const std::vector<double>& y, int horizon, int seasonal_period) {
    ForecastResult res;
    res.model_name = "Theta Method";
    res.kind = ForecastModelKind::Theta;
    const size_t n = y.size();
    if (n < 8 || horizon < 1) {
        res.error = "Need at least 8 observations for Theta method.";
        return res;
    }
    for (double v : y) {
        if (!std::isfinite(v)) {
            res.error = "Theta method input contains non-finite values.";
            return res;
        }
    }

    // Optional classical additive seasonal decomposition if m > 1
    const bool use_seasonal = (seasonal_period > 1 && static_cast<size_t>(seasonal_period) <= n / 2);
    const int m = use_seasonal ? seasonal_period : 1;
    std::vector<double> season_idx(static_cast<size_t>(m), 0.0);
    std::vector<double> deseason = y;

    if (use_seasonal) {
        std::vector<int> counts(static_cast<size_t>(m), 0);
        // Compute centered moving average
        std::vector<double> trend(n, kNaN);
        const int half = m / 2;
        for (size_t i = static_cast<size_t>(half); i + static_cast<size_t>(half) < n; ++i) {
            double s = 0.0;
            for (int k = -half; k <= half; ++k) {
                double w = 1.0;
                if (m % 2 == 0 && (k == -half || k == half)) w = 0.5;
                s += w * y[i + static_cast<size_t>(k)];
            }
            trend[i] = s / static_cast<double>(m);
        }
        for (size_t i = 0; i < n; ++i) {
            if (!std::isfinite(trend[i])) continue;
            season_idx[i % static_cast<size_t>(m)] += (y[i] - trend[i]);
            counts[i % static_cast<size_t>(m)]++;
        }
        double mean_s = 0.0;
        for (int i = 0; i < m; ++i) {
            if (counts[static_cast<size_t>(i)] > 0) season_idx[static_cast<size_t>(i)] /= counts[static_cast<size_t>(i)];
            mean_s += season_idx[static_cast<size_t>(i)];
        }
        mean_s /= static_cast<double>(m);
        for (int i = 0; i < m; ++i) season_idx[static_cast<size_t>(i)] -= mean_s;
        for (size_t i = 0; i < n; ++i) deseason[i] = y[i] - season_idx[i % static_cast<size_t>(m)];
    }

    // Theta=0 line: linear OLS trend y_t = a + b * t
    double t_mean = 0.5 * static_cast<double>(n - 1);
    double y_mean = 0.0;
    for (double v : deseason) y_mean += v;
    y_mean /= static_cast<double>(n);
    double num = 0.0, den = 0.0;
    for (size_t t = 0; t < n; ++t) {
        const double dt = static_cast<double>(t) - t_mean;
        num += dt * (deseason[t] - y_mean);
        den += dt * dt;
    }
    const double slope_b = (den > 1e-18) ? (num / den) : 0.0;

    // Optimize SES alpha on deseasonalized series (Hyndman & Billah 2003 exact equivalence)
    auto evalSes = [&](double alpha, std::vector<double>* fitted_des, double& l_end) {
        double l = deseason[0];
        double sse = 0.0;
        if (fitted_des) fitted_des->resize(n);
        for (size_t t = 0; t < n; ++t) {
            if (fitted_des) (*fitted_des)[t] = l;
            const double e = deseason[t] - l;
            sse += e * e;
            l = alpha * deseason[t] + (1.0 - alpha) * l;
        }
        l_end = l;
        return sse;
    };

    double best_alpha = 0.3;
    double best_sse = std::numeric_limits<double>::infinity();
    double l_tmp = 0.0;
    for (int k = 2; k <= 98; ++k) {
        const double a = static_cast<double>(k) * 0.01;
        const double sse = evalSes(a, nullptr, l_tmp);
        if (sse < best_sse) {
            best_sse = sse;
            best_alpha = a;
        }
    }

    std::vector<double> fitted_des;
    double l_end = 0.0;
    const double sse = evalSes(best_alpha, &fitted_des, l_end);
    const double sigma2 = std::max(sse / static_cast<double>(n), 1e-18);

    res.fitted.resize(n);
    res.residuals.resize(n);
    for (size_t i = 0; i < n; ++i) {
        res.fitted[i] = fitted_des[i] + (use_seasonal ? season_idx[i % static_cast<size_t>(m)] : 0.0);
        res.residuals[i] = y[i] - res.fitted[i];
    }

    res.log_likelihood = -0.5 * static_cast<double>(n) * (std::log(2.0 * kPi * sigma2) + 1.0);
    const int k_par = 3 + (use_seasonal ? m - 1 : 0);
    res.aic = 2.0 * k_par - 2.0 * res.log_likelihood;
    res.bic = std::log(static_cast<double>(n)) * k_par - 2.0 * res.log_likelihood;
    res.sigma2 = sigma2;
    res.converged = true;

    res.point_forecast.resize(static_cast<size_t>(horizon));
    res.lower_80.resize(static_cast<size_t>(horizon));
    res.upper_80.resize(static_cast<size_t>(horizon));
    res.lower_95.resize(static_cast<size_t>(horizon));
    res.upper_95.resize(static_cast<size_t>(horizon));

    const double drift_offset = 1.0 / best_alpha - std::pow(1.0 - best_alpha, static_cast<double>(n)) / best_alpha;
    for (int h = 1; h <= horizon; ++h) {
        // Hyndman & Billah (2003) closed-form Theta forecast
        double fc = l_end + 0.5 * slope_b * (static_cast<double>(h - 1) + drift_offset);
        if (use_seasonal) fc += season_idx[(n + static_cast<size_t>(h - 1)) % static_cast<size_t>(m)];
        const double se_h = std::sqrt(sigma2 * (1.0 + static_cast<double>(h - 1) * best_alpha * best_alpha));
        res.point_forecast[static_cast<size_t>(h - 1)] = fc;
        res.lower_80[static_cast<size_t>(h - 1)] = fc - kZ80 * se_h;
        res.upper_80[static_cast<size_t>(h - 1)] = fc + kZ80 * se_h;
        res.lower_95[static_cast<size_t>(h - 1)] = fc - kZ95 * se_h;
        res.upper_95[static_cast<size_t>(h - 1)] = fc + kZ95 * se_h;
    }

    char buf[128];
    std::snprintf(buf, sizeof(buf), "Theta | alpha=%.3f drift=%.4f m=%d", best_alpha, 0.5 * slope_b, m);
    res.param_summary = buf;
    return res;
}

ForecastResult fitProphetAdditive(const std::vector<double>& y,
                                  int horizon,
                                  const ProphetConfig& cfg,
                                  const std::vector<std::vector<double>>& exog_train,
                                  const std::vector<std::vector<double>>& exog_future) {
    ForecastResult res;
    res.model_name = "Prophet-Style Additive";
    res.kind = ForecastModelKind::ProphetAdditive;
    const size_t n = y.size();
    if (n < 12 || horizon < 1) {
        res.error = "Need at least 12 observations for Prophet-Style Additive model.";
        return res;
    }

    const int S = std::clamp(cfg.num_changepoints, 0, static_cast<int>(n / 5));
    const bool use_season = (cfg.seasonal_period > 1 && n >= static_cast<size_t>(cfg.seasonal_period));
    const int K = use_season ? std::clamp(cfg.fourier_order, 1, std::max(1, cfg.seasonal_period / 2)) : 0;

    // Normalize exogenous features if present
    for (double v : y) {
        if (!std::isfinite(v)) {
            res.error = "Prophet additive input contains non-finite values.";
            return res;
        }
    }
    bool use_exog = !exog_train.empty();
    if (use_exog) {
        for (const auto& col : exog_train) {
            if (col.size() != n) {
                use_exog = false;
                break;
            }
        }
    }
    const size_t n_exog = use_exog ? exog_train.size() : 0;
    bool fut_valid = use_exog && (exog_future.size() == n_exog);
    if (fut_valid) {
        for (const auto& col : exog_future) {
            if (col.size() != static_cast<size_t>(horizon)) {
                fut_valid = false;
                break;
            }
        }
    }
    const auto exog_fut = use_exog
                              ? (fut_valid
                                     ? exog_future
                                     : extrapolateExogenousFeatures(exog_train, horizon))
                              : std::vector<std::vector<double>>{};

    std::vector<double> ex_mean(n_exog, 0.0), ex_sd(n_exog, 1.0);
    for (size_t c = 0; c < n_exog; ++c) {
        double m = 0.0;
        for (double v : exog_train[c]) m += v;
        m /= static_cast<double>(n);
        double var = 0.0;
        for (double v : exog_train[c]) var += (v - m) * (v - m);
        ex_mean[c] = m;
        ex_sd[c] = std::max(std::sqrt(var / static_cast<double>(n)), 1e-9);
    }

    // Place S changepoints across the first 80% of history so the tail does not overfit last quarter's noise
    std::vector<double> cp_times(static_cast<size_t>(S));
    for (int j = 0; j < S; ++j) {
        cp_times[static_cast<size_t>(j)] = 0.10 + 0.70 * static_cast<double>(j + 1) / static_cast<double>(S + 1);
    }

    const Eigen::Index n_cols = 2 + S + 2 * K + static_cast<Eigen::Index>(n_exog);
    auto buildRow = [&](double t_idx, const std::vector<double>& ex_row) -> Eigen::RowVectorXd {
        Eigen::RowVectorXd row(n_cols);
        const double t_norm = t_idx / static_cast<double>(n - 1);
        Eigen::Index col = 0;
        row(col++) = 1.0;    // intercept m
        row(col++) = t_norm; // base slope k
        for (int j = 0; j < S; ++j) {
            const double dt = t_norm - cp_times[static_cast<size_t>(j)];
            row(col++) = (dt > 0.0) ? dt : 0.0; // piecewise linear hinge (t - s_j)_+
        }
        for (int k = 1; k <= K; ++k) {
            const double ang = 2.0 * kPi * static_cast<double>(k) * t_idx / static_cast<double>(cfg.seasonal_period);
            row(col++) = std::cos(ang);
            row(col++) = std::sin(ang);
        }
        for (size_t c = 0; c < n_exog; ++c) {
            row(col++) = (ex_row[c] - ex_mean[c]) / ex_sd[c];
        }
        return row;
    };

    Eigen::MatrixXd A(static_cast<Eigen::Index>(n), n_cols);
    Eigen::VectorXd yv = Eigen::Map<const Eigen::VectorXd>(y.data(), static_cast<Eigen::Index>(n));
    for (size_t i = 0; i < n; ++i) {
        std::vector<double> ex_row(n_exog);
        for (size_t c = 0; c < n_exog; ++c) ex_row[c] = exog_train[c][i];
        A.row(static_cast<Eigen::Index>(i)) = buildRow(static_cast<double>(i), ex_row);
    }

    Eigen::VectorXd penalties = Eigen::VectorXd::Zero(n_cols);
    penalties(0) = 1e-9;
    penalties(1) = 1e-6;
    const double cp_pen = std::max(1e-4, cfg.changepoint_reg) * static_cast<double>(n) * 0.05;
    for (int j = 0; j < S; ++j) penalties(2 + j) = cp_pen;
    const double seas_pen = std::max(1e-5, cfg.seasonality_reg);
    for (int j = 0; j < 2 * K; ++j) penalties(2 + S + j) = seas_pen;
    for (size_t c = 0; c < n_exog; ++c) penalties(2 + S + 2 * K + static_cast<Eigen::Index>(c)) = 0.05;

    const Eigen::VectorXd w = solveRidge(A, yv, penalties);
    const Eigen::VectorXd fitted = A * w;
    const Eigen::VectorXd resid = yv - fitted;

    res.fitted.resize(n);
    res.residuals.resize(n);
    for (size_t i = 0; i < n; ++i) {
        res.fitted[i] = fitted(static_cast<Eigen::Index>(i));
        res.residuals[i] = resid(static_cast<Eigen::Index>(i));
    }

    const double sse = resid.squaredNorm();
    const double eff_df = std::min<double>(static_cast<double>(n_cols), static_cast<double>(n) * 0.5);
    const double sigma2 = std::max(sse / std::max(1.0, static_cast<double>(n) - eff_df), 1e-18);

    // Average magnitude of historical slope changepoints drives trend uncertainty in future horizons
    double mean_abs_delta = 0.0;
    for (int j = 0; j < S; ++j) mean_abs_delta += std::abs(w(2 + j));
    if (S > 0) mean_abs_delta /= static_cast<double>(S);

    res.log_likelihood = -0.5 * static_cast<double>(n) * (std::log(2.0 * kPi * sigma2) + 1.0);
    res.aic = 2.0 * eff_df - 2.0 * res.log_likelihood;
    res.bic = std::log(static_cast<double>(n)) * eff_df - 2.0 * res.log_likelihood;
    res.sigma2 = sigma2;
    res.converged = w.allFinite();

    res.point_forecast.resize(static_cast<size_t>(horizon));
    res.lower_80.resize(static_cast<size_t>(horizon));
    res.upper_80.resize(static_cast<size_t>(horizon));
    res.lower_95.resize(static_cast<size_t>(horizon));
    res.upper_95.resize(static_cast<size_t>(horizon));

    for (int h = 0; h < horizon; ++h) {
        std::vector<double> ex_row(n_exog);
        for (size_t c = 0; c < n_exog; ++c) ex_row[c] = exog_fut[c][static_cast<size_t>(h)];
        const Eigen::RowVectorXd row = buildRow(static_cast<double>(n + static_cast<size_t>(h)), ex_row);
        const double fc = row.dot(w);
        const double dt_h = static_cast<double>(h + 1) / static_cast<double>(n - 1);
        const double trend_var = std::pow(mean_abs_delta * dt_h * std::sqrt(static_cast<double>(std::max(1, S))), 2.0);
        const double se_h = std::sqrt(sigma2 + trend_var);

        res.point_forecast[static_cast<size_t>(h)] = fc;
        res.lower_80[static_cast<size_t>(h)] = fc - kZ80 * se_h;
        res.upper_80[static_cast<size_t>(h)] = fc + kZ80 * se_h;
        res.lower_95[static_cast<size_t>(h)] = fc - kZ95 * se_h;
        res.upper_95[static_cast<size_t>(h)] = fc + kZ95 * se_h;
    }

    char buf[160];
    std::snprintf(buf, sizeof(buf), "Prophet | %d changepoints, K=%d Fourier (P=%d), %zu exog",
                  S, K, cfg.seasonal_period, n_exog);
    res.param_summary = buf;
    return res;
}

ForecastResult fitKalmanStateSpace(const std::vector<double>& y, int horizon, const KalmanConfig& cfg) {
    ForecastResult res;
    res.model_name = "Kalman Filter & RTS";
    res.kind = ForecastModelKind::KalmanRts;
    const size_t n = y.size();
    if (n < 10 || horizon < 1) {
        res.error = "Need at least 10 observations for Kalman State Space.";
        return res;
    }
    for (double v : y) {
        if (!std::isfinite(v)) {
            res.error = "Kalman State Space input contains non-finite values.";
            return res;
        }
    }

    // State vector: [level, slope, (cos_1, sin_1, ..., cos_H, sin_H)]
    // Exclude Nyquist harmonic (w = pi) whose sin(w) = 0 state is unobservable
    const bool use_season = (cfg.seasonal_period > 2 && static_cast<size_t>(cfg.seasonal_period) <= n / 2);
    const int max_obs_harm = use_season ? std::min(3, (cfg.seasonal_period - 1) / 2) : 0;
    const int H_harm = (max_obs_harm > 0) ? std::clamp(cfg.max_harmonics, 1, max_obs_harm) : 0;
    const bool has_season_states = (H_harm > 0);
    const int state_dim = 2 + 2 * H_harm;

    Eigen::MatrixXd F = Eigen::MatrixXd::Zero(state_dim, state_dim);
    F(0, 0) = 1.0;
    F(0, 1) = 1.0;
    F(1, 1) = 1.0;
    for (int k = 0; k < H_harm; ++k) {
        const double w = 2.0 * kPi * static_cast<double>(k + 1) / static_cast<double>(cfg.seasonal_period);
        const int idx = 2 + 2 * k;
        F(idx, idx)         = std::cos(w);
        F(idx, idx + 1)     = std::sin(w);
        F(idx + 1, idx)     = -std::sin(w);
        F(idx + 1, idx + 1) = std::cos(w);
    }

    Eigen::RowVectorXd H = Eigen::RowVectorXd::Zero(state_dim);
    H(0) = 1.0;
    for (int k = 0; k < H_harm; ++k) H(2 + 2 * k) = 1.0;

    // Estimate empirical variance of first differences for sensible scale initialization
    double dy_var = 0.0;
    for (size_t i = 1; i < n; ++i) {
        const double d = y[i] - y[i - 1];
        dy_var += d * d;
    }
    dy_var = std::max(dy_var / static_cast<double>(n - 1), 1e-8);

    struct FilterTrace {
        std::vector<Eigen::VectorXd> x_pred;
        std::vector<Eigen::VectorXd> x_filt;
        std::vector<Eigen::MatrixXd> P_pred;
        std::vector<Eigen::MatrixXd> P_filt;
        std::vector<double> innovations;
        std::vector<double> innov_vars;
        double neg_log_lik = 1e250;
    };

    const double log_dy_var = std::log(dy_var);
    const double lv_lo = log_dy_var - 20.0;
    const double lv_hi = log_dy_var + 12.0;

    auto runKalman = [&](const std::vector<double>& log_vars, FilterTrace* trace) -> double {
        const double R = std::exp(std::clamp(log_vars[0], lv_lo, lv_hi));
        const double q_level = std::exp(std::clamp(log_vars[1], lv_lo, lv_hi));
        const double q_slope = std::exp(std::clamp(log_vars[2], lv_lo - 4.0, lv_hi - 2.0));
        const double q_seas = has_season_states ? std::exp(std::clamp(log_vars[3], lv_lo - 2.0, lv_hi - 2.0)) : 0.0;

        Eigen::MatrixXd Q = Eigen::MatrixXd::Zero(state_dim, state_dim);
        Q(0, 0) = q_level;
        Q(1, 1) = q_slope;
        for (int k = 0; k < H_harm; ++k) {
            Q(2 + 2 * k, 2 + 2 * k) = q_seas;
            Q(2 + 2 * k + 1, 2 + 2 * k + 1) = q_seas;
        }

        Eigen::VectorXd x = Eigen::VectorXd::Zero(state_dim);
        x(0) = y[0];
        x(1) = (n >= 2) ? (y[1] - y[0]) : 0.0;
        Eigen::MatrixXd P = Eigen::MatrixXd::Identity(state_dim, state_dim) * (dy_var * 25.0);

        if (trace) {
            trace->x_pred.resize(n);
            trace->x_filt.resize(n);
            trace->P_pred.resize(n);
            trace->P_filt.resize(n);
            trace->innovations.resize(n);
            trace->innov_vars.resize(n);
        }

        double nll = 0.0;
        const size_t burn = std::min<size_t>(3, n / 4);
        for (size_t t = 0; t < n; ++t) {
            Eigen::VectorXd xp = (t == 0) ? x : (F * x);
            Eigen::MatrixXd Pp = (t == 0) ? P : (F * P * F.transpose() + Q);

            const double yhat = H.dot(xp);
            const double v = y[t] - yhat;
            const double S = std::max(H * Pp * H.transpose() + R, 1e-18);
            const Eigen::VectorXd K_gain = (Pp * H.transpose()) / S;

            x = xp + K_gain * v;
            // Joseph-form covariance update so floating-point rounding cannot hand us a negative variance
            const Eigen::MatrixXd I_KH = Eigen::MatrixXd::Identity(state_dim, state_dim) - K_gain * H;
            P = I_KH * Pp * I_KH.transpose() + K_gain * R * K_gain.transpose();

            if (t >= burn) {
                nll += 0.5 * (std::log(2.0 * kPi * S) + (v * v) / S);
            }

            if (trace) {
                trace->x_pred[t] = xp;
                trace->x_filt[t] = x;
                trace->P_pred[t] = Pp;
                trace->P_filt[t] = P;
                trace->innovations[t] = v;
                trace->innov_vars[t] = S;
            }
        }
        if (trace) trace->neg_log_lik = nll;
        return std::isfinite(nll) ? nll : 1e250;
    };

    std::vector<double> init_lv = {
        std::log(dy_var * 0.4),
        std::log(dy_var * 0.4),
        std::log(dy_var * 0.02)
    };
    if (has_season_states) init_lv.push_back(std::log(dy_var * 0.05));

    auto opt = nelderMeadMinimize(
        [&](const std::vector<double>& lv) { return runKalman(lv, nullptr); },
        init_lv, std::vector<double>(init_lv.size(), 1.0), 400, 1e-6);

    FilterTrace trace;
    const double nll = runKalman(opt.params, &trace);
    if (!std::isfinite(nll) || nll >= 1e200) {
        res.error = "Kalman MLE optimization failed.";
        return res;
    }

    // Rauch-Tung-Striebel (RTS) backward smoother
    std::vector<Eigen::VectorXd> x_smooth = trace.x_filt;
    for (size_t t = n - 1; t-- > 0;) {
        const Eigen::MatrixXd P_pred_next = trace.P_pred[t + 1];
        const Eigen::LDLT<Eigen::MatrixXd> ldlt(P_pred_next);
        if (ldlt.info() != Eigen::Success) continue;
        const Eigen::MatrixXd C = trace.P_filt[t] * F.transpose() * ldlt.solve(Eigen::MatrixXd::Identity(state_dim, state_dim));
        const Eigen::VectorXd cand = trace.x_filt[t] + C * (x_smooth[t + 1] - trace.x_pred[t + 1]);
        if (cand.allFinite()) {
            x_smooth[t] = cand;
        }
    }

    res.fitted.resize(n);
    res.residuals.resize(n);
    res.smoothed_state.resize(n);
    double sse = 0.0;
    for (size_t t = 0; t < n; ++t) {
        res.fitted[t] = H.dot(trace.x_pred[t]);
        res.residuals[t] = trace.innovations[t];
        res.smoothed_state[t] = H.dot(x_smooth[t]);
        sse += trace.innovations[t] * trace.innovations[t];
    }

    const double R = std::exp(std::clamp(opt.params[0], lv_lo, lv_hi));
    const double q_level = std::exp(std::clamp(opt.params[1], lv_lo, lv_hi));
    const double q_slope = std::exp(std::clamp(opt.params[2], lv_lo - 4.0, lv_hi - 2.0));
    const double q_seas = has_season_states ? std::exp(std::clamp(opt.params[3], lv_lo - 2.0, lv_hi - 2.0)) : 0.0;
    Eigen::MatrixXd Q = Eigen::MatrixXd::Zero(state_dim, state_dim);
    Q(0, 0) = q_level;
    Q(1, 1) = q_slope;
    for (int k = 0; k < H_harm; ++k) {
        Q(2 + 2 * k, 2 + 2 * k) = q_seas;
        Q(2 + 2 * k + 1, 2 + 2 * k + 1) = q_seas;
    }

    // Analytic multi-step state & covariance propagation
    Eigen::VectorXd xf = trace.x_filt.back();
    Eigen::MatrixXd Pf = trace.P_filt.back();

    res.point_forecast.resize(static_cast<size_t>(horizon));
    res.lower_80.resize(static_cast<size_t>(horizon));
    res.upper_80.resize(static_cast<size_t>(horizon));
    res.lower_95.resize(static_cast<size_t>(horizon));
    res.upper_95.resize(static_cast<size_t>(horizon));

    for (int h = 0; h < horizon; ++h) {
        xf = F * xf;
        Pf = F * Pf * F.transpose() + Q;
        const double fc = H.dot(xf);
        const double var_h = std::max(H * Pf * H.transpose() + R, 1e-18);
        const double se_h = std::sqrt(var_h);

        res.point_forecast[static_cast<size_t>(h)] = fc;
        res.lower_80[static_cast<size_t>(h)] = fc - kZ80 * se_h;
        res.upper_80[static_cast<size_t>(h)] = fc + kZ80 * se_h;
        res.lower_95[static_cast<size_t>(h)] = fc - kZ95 * se_h;
        res.upper_95[static_cast<size_t>(h)] = fc + kZ95 * se_h;
    }

    const int k_par = static_cast<int>(opt.params.size());
    res.log_likelihood = -nll;
    res.aic = 2.0 * k_par + 2.0 * nll;
    res.bic = std::log(static_cast<double>(n)) * k_par + 2.0 * nll;
    res.sigma2 = sse / static_cast<double>(n);
    res.converged = true;

    char buf[160];
    std::snprintf(buf, sizeof(buf), "Kalman+RTS | s_obs=%.3g s_lvl=%.3g s_slp=%.3g H=%d",
                  std::sqrt(R), std::sqrt(q_level), std::sqrt(q_slope), H_harm);
    res.param_summary = buf;
    return res;
}

} // namespace fiskal::quant
