#include "quant/MathUtils.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>

namespace fiskal::quant {

namespace {

constexpr double kInvSqrt2 = 0.70710678118654752440;

} // namespace

double normalCdf(double z) noexcept {
    if (!std::isfinite(z)) return std::numeric_limits<double>::quiet_NaN();
    return 0.5 * std::erfc(-z * kInvSqrt2);
}

// Peter J. Acklam's rational approximation for inverse standard normal CDF (< 1.15e-9 accuracy)
double normalInvCdf(double p) noexcept {
    if (!std::isfinite(p) || p <= 0.0 || p >= 1.0) {
        if (p <= 0.0) return -std::numeric_limits<double>::infinity();
        if (p >= 1.0) return std::numeric_limits<double>::infinity();
        return std::numeric_limits<double>::quiet_NaN();
    }

    static constexpr double a[] = {
        -3.969683028665376e+01,  2.209460984245205e+02,
        -2.759285104469687e+02,  1.383577518672690e+02,
        -3.066479806614716e+01,  2.506628277459239e+00
    };
    static constexpr double b[] = {
        -5.447609879822406e+01,  1.615858368580409e+02,
        -1.556989798598866e+02,  6.680131188771972e+01,
        -1.328068155288572e+01
    };
    static constexpr double c[] = {
        -7.784894002430293e-03, -3.223964580411365e-01,
        -2.400758277161838e+00, -2.549732539343734e+00,
         4.374664141464968e+00,  2.938163982698783e+00
    };
    static constexpr double d[] = {
         7.784695709041462e-03,  3.224671290700398e-01,
         2.445134137142996e+00,  3.754408661907416e+00
    };

    constexpr double p_low = 0.02425;
    constexpr double p_high = 1.0 - p_low;

    double x = 0.0;
    if (p < p_low) {
        const double q = std::sqrt(-2.0 * std::log(p));
        x = (((((c[0] * q + c[1]) * q + c[2]) * q + c[3]) * q + c[4]) * q + c[5]) /
            ((((d[0] * q + d[1]) * q + d[2]) * q + d[3]) * q + 1.0);
    } else if (p <= p_high) {
        const double q = p - 0.5;
        const double r = q * q;
        x = (((((a[0] * r + a[1]) * r + a[2]) * r + a[3]) * r + a[4]) * r + a[5]) * q /
            (((((b[0] * r + b[1]) * r + b[2]) * r + b[3]) * r + b[4]) * r + 1.0);
    } else {
        const double q = std::sqrt(-2.0 * std::log(1.0 - p));
        x = -(((((c[0] * q + c[1]) * q + c[2]) * q + c[3]) * q + c[4]) * q + c[5]) /
             ((((d[0] * q + d[1]) * q + d[2]) * q + d[3]) * q + 1.0);
    }
    return x;
}

double regularizedGammaP(double a, double x) noexcept {
    if (!std::isfinite(a) || !std::isfinite(x) || a <= 0.0) return 0.0;
    if (x <= 0.0) return 0.0;
    if (x >= a + 1.0) return 1.0 - regularizedGammaQ(a, x);

    // Series representation for x < a + 1
    const double gln = std::lgamma(a);
    double ap = a;
    double sum = 1.0 / a;
    double del = sum;
    for (int n = 1; n <= 200; ++n) {
        ap += 1.0;
        del *= x / ap;
        sum += del;
        if (std::abs(del) < std::abs(sum) * 1e-13) break;
    }
    const double val = sum * std::exp(-x + a * std::log(x) - gln);
    return std::clamp(val, 0.0, 1.0);
}

double regularizedGammaQ(double a, double x) noexcept {
    if (!std::isfinite(a) || !std::isfinite(x) || a <= 0.0) return 1.0;
    if (x <= 0.0) return 1.0;
    if (x < a + 1.0) return 1.0 - regularizedGammaP(a, x);

    // Lentz continued fraction representation for x >= a + 1
    const double gln = std::lgamma(a);
    constexpr double fpmin = 1e-300;
    double b = x + 1.0 - a;
    double c = 1.0 / fpmin;
    double d = 1.0 / std::max(std::abs(b), fpmin);
    if (b < 0.0) d = -d;
    double h = d;
    for (int i = 1; i <= 200; ++i) {
        const double an = -static_cast<double>(i) * (static_cast<double>(i) - a);
        b += 2.0;
        d = an * d + b;
        if (std::abs(d) < fpmin) d = fpmin;
        c = b + an / c;
        if (std::abs(c) < fpmin) c = fpmin;
        d = 1.0 / d;
        const double del = d * c;
        h *= del;
        if (std::abs(del - 1.0) < 1e-13) break;
    }
    const double val = std::exp(-x + a * std::log(x) - gln) * h;
    return std::clamp(val, 0.0, 1.0);
}

double chiSquareSurvival(double x, double df) noexcept {
    if (!std::isfinite(x) || !std::isfinite(df) || df <= 0.0) return 1.0;
    if (x <= 0.0) return 1.0;
    return regularizedGammaQ(0.5 * df, 0.5 * x);
}

double twoSidedNormalPValue(double z) noexcept {
    if (!std::isfinite(z)) return 1.0;
    return std::clamp(std::erfc(std::abs(z) * kInvSqrt2), 0.0, 1.0);
}

NelderMeadResult nelderMeadMinimize(
    const std::function<double(const std::vector<double>&)>& fn,
    const std::vector<double>& initial_params,
    const std::vector<double>& initial_step,
    int max_iter,
    double tol) {
    NelderMeadResult res;
    const size_t dim = initial_params.size();
    if (dim == 0) {
        res.fval = fn(initial_params);
        res.converged = std::isfinite(res.fval);
        return res;
    }

    // Treat non-finite objective values as 1e300 so the simplex retreats from the abyss
    auto penalizeOutOfBounds = [&](const std::vector<double>& p) {
        const double v = fn(p);
        return std::isfinite(v) ? v : 1e300;
    };

    const size_t n_verts = dim + 1;
    std::vector<std::vector<double>> simplex(n_verts, initial_params);
    std::vector<double> fvals(n_verts, 0.0);

    for (size_t i = 0; i < dim; ++i) {
        double step = 0.05 * std::max(std::abs(initial_params[i]), 1.0);
        if (i < initial_step.size() && std::abs(initial_step[i]) > 1e-12) {
            step = initial_step[i];
        }
        simplex[i + 1][i] += step;
    }
    for (size_t i = 0; i < n_verts; ++i) {
        fvals[i] = penalizeOutOfBounds(simplex[i]);
    }

    std::vector<size_t> order(n_verts);
    std::iota(order.begin(), order.end(), 0);

    std::vector<double> centroid(dim);
    std::vector<double> reflected(dim);
    std::vector<double> expanded(dim);
    std::vector<double> contracted(dim);

    constexpr double kAlpha = 1.0;
    constexpr double kGamma = 2.0;
    constexpr double kRho = 0.5;
    constexpr double kSigma = 0.5;

    int iter = 0;
    for (; iter < max_iter; ++iter) {
        std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return fvals[a] < fvals[b]; });

        const size_t best = order[0];
        const size_t second_worst = order[n_verts - 2];
        const size_t worst = order[n_verts - 1];

        const double f_spread = std::abs(fvals[worst] - fvals[best]);
        double x_spread = 0.0;
        for (size_t j = 0; j < dim; ++j) {
            x_spread = std::max(x_spread, std::abs(simplex[worst][j] - simplex[best][j]));
        }
        if (f_spread < tol * (1.0 + std::abs(fvals[best])) && x_spread < tol) {
            res.converged = true;
            break;
        }

        // Centroid of all points except worst
        std::fill(centroid.begin(), centroid.end(), 0.0);
        for (size_t i = 0; i + 1 < n_verts; ++i) {
            const auto& v = simplex[order[i]];
            for (size_t j = 0; j < dim; ++j) centroid[j] += v[j];
        }
        for (size_t j = 0; j < dim; ++j) centroid[j] /= static_cast<double>(dim);

        // Reflection
        for (size_t j = 0; j < dim; ++j) {
            reflected[j] = centroid[j] + kAlpha * (centroid[j] - simplex[worst][j]);
        }
        const double f_ref = penalizeOutOfBounds(reflected);

        if (f_ref < fvals[second_worst] && f_ref >= fvals[best]) {
            simplex[worst] = reflected;
            fvals[worst] = f_ref;
            continue;
        }

        if (f_ref < fvals[best]) {
            // Expansion
            for (size_t j = 0; j < dim; ++j) {
                expanded[j] = centroid[j] + kGamma * (reflected[j] - centroid[j]);
            }
            const double f_exp = penalizeOutOfBounds(expanded);
            if (f_exp < f_ref) {
                simplex[worst] = expanded;
                fvals[worst] = f_exp;
            } else {
                simplex[worst] = reflected;
                fvals[worst] = f_ref;
            }
            continue;
        }

        // Contraction (outside or inside)
        const bool outside = (f_ref < fvals[worst]);
        for (size_t j = 0; j < dim; ++j) {
            const double target = outside ? reflected[j] : simplex[worst][j];
            contracted[j] = centroid[j] + kRho * (target - centroid[j]);
        }
        const double f_con = penalizeOutOfBounds(contracted);
        if (f_con < (outside ? f_ref : fvals[worst])) {
            simplex[worst] = contracted;
            fvals[worst] = f_con;
            continue;
        }

        // Shrink toward best vertex
        for (size_t i = 1; i < n_verts; ++i) {
            const size_t idx = order[i];
            for (size_t j = 0; j < dim; ++j) {
                simplex[idx][j] = simplex[best][j] + kSigma * (simplex[idx][j] - simplex[best][j]);
            }
            fvals[idx] = penalizeOutOfBounds(simplex[idx]);
        }
    }

    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return fvals[a] < fvals[b]; });
    res.params = simplex[order[0]];
    res.fval = fvals[order[0]];
    res.iterations = iter;
    res.converged = res.converged && std::isfinite(res.fval) && res.fval < 1e200;
    return res;
}

namespace {

Eigen::VectorXd projectBox(const Eigen::VectorXd& x,
                           const Eigen::VectorXd& lb,
                           const Eigen::VectorXd& ub) {
    Eigen::VectorXd p = x;
    for (Eigen::Index i = 0; i < p.size(); ++i) {
        if (i < lb.size() && std::isfinite(lb(i)) && p(i) < lb(i)) p(i) = lb(i);
        if (i < ub.size() && std::isfinite(ub(i)) && p(i) > ub(i)) p(i) = ub(i);
    }
    return p;
}

double projectedGradInfNorm(const Eigen::VectorXd& x,
                            const Eigen::VectorXd& g,
                            const Eigen::VectorXd& lb,
                            const Eigen::VectorXd& ub) {
    const Eigen::VectorXd step = x - projectBox(x - g, lb, ub);
    return step.lpNorm<Eigen::Infinity>();
}

void zeroBlockedComponents(const Eigen::VectorXd& x,
                           const Eigen::VectorXd& lb,
                           const Eigen::VectorXd& ub,
                           Eigen::VectorXd& dir) {
    for (Eigen::Index i = 0; i < dir.size(); ++i) {
        const bool at_lo = (i < lb.size() && std::isfinite(lb(i)) && x(i) <= lb(i) + 1e-12);
        const bool at_hi = (i < ub.size() && std::isfinite(ub(i)) && x(i) >= ub(i) - 1e-12);
        if ((at_lo && dir(i) < 0.0) || (at_hi && dir(i) > 0.0)) {
            dir(i) = 0.0;
        }
    }
}

} // namespace

LbfgsbResult lbfgsbMinimize(
    const std::function<double(const Eigen::VectorXd&, Eigen::VectorXd*)>& fn_and_grad,
    const Eigen::VectorXd& initial_x,
    const Eigen::VectorXd& lower_bounds,
    const Eigen::VectorXd& upper_bounds,
    int max_iter,
    double gtol,
    int m_history) {
    LbfgsbResult res;
    const Eigen::Index n = initial_x.size();
    if (n == 0 || !initial_x.allFinite() || max_iter <= 0) return res;

    const int m = std::clamp(m_history, 3, 25);
    Eigen::VectorXd x = projectBox(initial_x, lower_bounds, upper_bounds);
    Eigen::VectorXd g(n);
    double fx = fn_and_grad(x, &g);
    if (!std::isfinite(fx) || !g.allFinite()) {
        res.params = x;
        res.fval = fx;
        return res;
    }

    std::vector<Eigen::VectorXd> s_hist;
    std::vector<Eigen::VectorXd> y_hist;
    std::vector<double> rho_hist;
    s_hist.reserve(static_cast<size_t>(m));
    y_hist.reserve(static_cast<size_t>(m));
    rho_hist.reserve(static_cast<size_t>(m));

    double pgn = projectedGradInfNorm(x, g, lower_bounds, upper_bounds);
    int iter = 0;
    bool converged = (pgn <= gtol);

    for (; iter < max_iter && !converged; ++iter) {
        // Two-loop L-BFGS recursion on free subspace
        Eigen::VectorXd q = g;
        zeroBlockedComponents(x, lower_bounds, upper_bounds, q);
        const size_t k = s_hist.size();
        std::vector<double> alpha_w(k, 0.0);

        for (size_t i = k; i-- > 0;) {
            alpha_w[i] = rho_hist[i] * s_hist[i].dot(q);
            q.noalias() -= alpha_w[i] * y_hist[i];
        }

        double gamma = 1.0;
        if (k > 0) {
            const double yy = y_hist.back().squaredNorm();
            const double sy = s_hist.back().dot(y_hist.back());
            if (yy > 1e-24 && sy > 0.0) {
                gamma = std::clamp(sy / yy, 1e-8, 1e8);
            }
        }
        Eigen::VectorXd r = gamma * q;
        for (size_t i = 0; i < k; ++i) {
            const double beta_w = rho_hist[i] * y_hist[i].dot(r);
            r.noalias() += s_hist[i] * (alpha_w[i] - beta_w);
        }

        Eigen::VectorXd p = -r;
        zeroBlockedComponents(x, lower_bounds, upper_bounds, p);
        if (!p.allFinite() || g.dot(p) >= -1e-16 * g.norm() * p.norm()) {
            p = -g;
            zeroBlockedComponents(x, lower_bounds, upper_bounds, p);
            s_hist.clear();
            y_hist.clear();
            rho_hist.clear();
        }
        if (p.lpNorm<Eigen::Infinity>() <= 1e-15) {
            converged = (pgn <= std::max(gtol * 10.0, 1e-6));
            break;
        }

        // Projected Armijo backtracking line search
        auto runLineSearch = [&](const Eigen::VectorXd& dir, Eigen::VectorXd& x_next, double& f_next) -> bool {
            double step = 1.0;
            const double p_inf = dir.lpNorm<Eigen::Infinity>();
            if (k == 0 && p_inf > 1.0) step = 1.0 / p_inf;

            for (int ls = 0; ls < 32; ++ls) {
                x_next = projectBox(x + step * dir, lower_bounds, upper_bounds);
                const Eigen::VectorXd d = x_next - x;
                if (d.lpNorm<Eigen::Infinity>() <= 1e-15) return false;
                const double dir_deriv = g.dot(d);
                if (dir_deriv >= 0.0) {
                    step *= 0.5;
                    continue;
                }
                f_next = fn_and_grad(x_next, nullptr);
                if (std::isfinite(f_next) && f_next <= fx + 1e-4 * dir_deriv) {
                    return true;
                }
                step *= 0.5;
            }
            return false;
        };

        Eigen::VectorXd x_next;
        double f_next = fx;
        bool accepted = runLineSearch(p, x_next, f_next);
        if (!accepted && !s_hist.empty()) {
            // Quasi-Newton memory went stale; forget prior guidance like a revised dot plot and retry steepest descent
            s_hist.clear();
            y_hist.clear();
            rho_hist.clear();
            p = -g;
            zeroBlockedComponents(x, lower_bounds, upper_bounds, p);
            accepted = runLineSearch(p, x_next, f_next);
        }
        if (!accepted) {
            converged = (pgn <= std::max(gtol * 100.0, 1e-5));
            break;
        }

        Eigen::VectorXd g_next(n);
        const double f_eval = fn_and_grad(x_next, &g_next);
        if (!std::isfinite(f_eval) || !g_next.allFinite()) break;
        f_next = f_eval;

        const Eigen::VectorXd s = x_next - x;
        const Eigen::VectorXd y = g_next - g;
        const double sy = s.dot(y);
        if (sy > 1e-12 * s.norm() * y.norm()) {
            if (static_cast<int>(s_hist.size()) >= m) {
                s_hist.erase(s_hist.begin());
                y_hist.erase(y_hist.begin());
                rho_hist.erase(rho_hist.begin());
            }
            s_hist.push_back(s);
            y_hist.push_back(y);
            rho_hist.push_back(1.0 / sy);
        }

        const double rel_df = std::abs(fx - f_next) / std::max(1.0, std::abs(fx));
        x = std::move(x_next);
        g = std::move(g_next);
        fx = f_next;
        pgn = projectedGradInfNorm(x, g, lower_bounds, upper_bounds);

        if (pgn <= gtol || (rel_df < 1e-13 && s.lpNorm<Eigen::Infinity>() < 1e-10)) {
            converged = true;
            ++iter;
            break;
        }
    }

    res.params = std::move(x);
    res.fval = fx;
    res.proj_grad_norm = pgn;
    res.iterations = iter;
    res.converged = converged && std::isfinite(fx) && fx < 1e200;
    return res;
}

LbfgsbResult lbfgsbMinimize(
    const std::function<double(const Eigen::VectorXd&)>& fn,
    const Eigen::VectorXd& initial_x,
    const Eigen::VectorXd& lower_bounds,
    const Eigen::VectorXd& upper_bounds,
    int max_iter,
    double gtol,
    int m_history) {
    auto wrapped = [&](const Eigen::VectorXd& x, Eigen::VectorXd* grad_out) -> double {
        const double f0 = fn(x);
        if (!grad_out) return f0;
        const Eigen::Index n = x.size();
        grad_out->resize(n);
        if (!std::isfinite(f0)) {
            grad_out->setConstant(std::numeric_limits<double>::quiet_NaN());
            return f0;
        }
        Eigen::VectorXd xp = x;
        for (Eigen::Index i = 0; i < n; ++i) {
            const double h = 1e-6 * std::max(1.0, std::abs(x(i)));
            const double lo = (i < lower_bounds.size() && std::isfinite(lower_bounds(i)))
                                  ? lower_bounds(i)
                                  : -std::numeric_limits<double>::infinity();
            const double hi = (i < upper_bounds.size() && std::isfinite(upper_bounds(i)))
                                  ? upper_bounds(i)
                                  : std::numeric_limits<double>::infinity();
            const double x_hi = std::min(hi, x(i) + h);
            const double x_lo = std::max(lo, x(i) - h);
            const double denom = x_hi - x_lo;
            if (denom <= 1e-15) {
                (*grad_out)(i) = 0.0;
                continue;
            }
            xp(i) = x_hi;
            const double f_hi = (x_hi == x(i)) ? f0 : fn(xp);
            xp(i) = x_lo;
            const double f_lo = (x_lo == x(i)) ? f0 : fn(xp);
            xp(i) = x(i);
            (*grad_out)(i) = (std::isfinite(f_hi) && std::isfinite(f_lo)) ? ((f_hi - f_lo) / denom) : 0.0;
        }
        return f0;
    };
    return lbfgsbMinimize(wrapped, initial_x, lower_bounds, upper_bounds, max_iter, gtol, m_history);
}

NewtonResult dampedNewtonMinimize(
    const std::function<double(const Eigen::VectorXd&, Eigen::VectorXd*, Eigen::MatrixXd*)>& eval,
    const Eigen::VectorXd& initial_x,
    const Eigen::VectorXd& lower_bounds,
    const Eigen::VectorXd& upper_bounds,
    int max_iter,
    double gtol) {
    NewtonResult res;
    const Eigen::Index n = initial_x.size();
    if (n == 0 || !initial_x.allFinite() || max_iter <= 0) return res;

    Eigen::VectorXd x = projectBox(initial_x, lower_bounds, upper_bounds);
    Eigen::VectorXd g(n);
    Eigen::MatrixXd H(n, n);
    double fx = eval(x, &g, &H);
    if (!std::isfinite(fx) || !g.allFinite() || !H.allFinite()) {
        res.params = x;
        res.fval = fx;
        return res;
    }

    double pgn = projectedGradInfNorm(x, g, lower_bounds, upper_bounds);
    int iter = 0;
    bool converged = (pgn <= gtol);

    for (; iter < max_iter && !converged; ++iter) {
        // Identify free (non-active-boundary) coordinates
        std::vector<Eigen::Index> free_idx;
        free_idx.reserve(static_cast<size_t>(n));
        for (Eigen::Index i = 0; i < n; ++i) {
            const bool at_lo = (i < lower_bounds.size() && std::isfinite(lower_bounds(i)) &&
                                x(i) <= lower_bounds(i) + 1e-12 && g(i) > 0.0);
            const bool at_hi = (i < upper_bounds.size() && std::isfinite(upper_bounds(i)) &&
                                x(i) >= upper_bounds(i) - 1e-12 && g(i) < 0.0);
            if (!at_lo && !at_hi) free_idx.push_back(i);
        }
        if (free_idx.empty()) {
            converged = true;
            break;
        }

        const Eigen::Index nf = static_cast<Eigen::Index>(free_idx.size());
        Eigen::VectorXd gf(nf);
        Eigen::MatrixXd Hf(nf, nf);
        for (Eigen::Index a = 0; a < nf; ++a) {
            gf(a) = g(free_idx[static_cast<size_t>(a)]);
            for (Eigen::Index b = 0; b < nf; ++b) {
                Hf(a, b) = 0.5 * (H(free_idx[static_cast<size_t>(a)], free_idx[static_cast<size_t>(b)]) +
                                  H(free_idx[static_cast<size_t>(b)], free_idx[static_cast<size_t>(a)]));
            }
        }

        // Levenberg-Marquardt damping until the Hessian stops pretending to be concave
        Eigen::VectorXd pf = -gf;
        double damp = 0.0;
        const double diag_scale = std::max(1.0, Hf.diagonal().cwiseAbs().maxCoeff());
        for (int attempt = 0; attempt < 18; ++attempt) {
            Eigen::MatrixXd Hd = Hf;
            if (damp > 0.0) Hd.diagonal().array() += damp;
            Eigen::LLT<Eigen::MatrixXd> llt(Hd);
            if (llt.info() == Eigen::Success) {
                Eigen::VectorXd cand = llt.solve(-gf);
                if (cand.allFinite() && gf.dot(cand) < -1e-14 * gf.norm() * cand.norm()) {
                    pf = std::move(cand);
                    break;
                }
            }
            damp = (damp == 0.0) ? (1e-8 * diag_scale) : (damp * 10.0);
        }

        Eigen::VectorXd p = Eigen::VectorXd::Zero(n);
        for (Eigen::Index a = 0; a < nf; ++a) {
            p(free_idx[static_cast<size_t>(a)]) = pf(a);
        }

        // Projected Armijo backtracking line search
        double step = 1.0;
        Eigen::VectorXd x_next = x;
        double f_next = fx;
        bool accepted = false;
        for (int ls = 0; ls < 32; ++ls) {
            x_next = projectBox(x + step * p, lower_bounds, upper_bounds);
            const Eigen::VectorXd d = x_next - x;
            if (d.lpNorm<Eigen::Infinity>() <= 1e-15) break;
            const double dir_deriv = g.dot(d);
            if (dir_deriv >= 0.0) {
                step *= 0.5;
                continue;
            }
            f_next = eval(x_next, nullptr, nullptr);
            if (std::isfinite(f_next) && f_next <= fx + 1e-4 * dir_deriv) {
                accepted = true;
                break;
            }
            step *= 0.5;
        }
        if (!accepted) {
            converged = (pgn <= std::max(gtol * 100.0, 1e-5));
            break;
        }

        const double rel_df = std::abs(fx - f_next) / std::max(1.0, std::abs(fx));
        const double step_inf = (x_next - x).lpNorm<Eigen::Infinity>();
        x = std::move(x_next);
        fx = eval(x, &g, &H);
        if (!std::isfinite(fx) || !g.allFinite() || !H.allFinite()) break;
        pgn = projectedGradInfNorm(x, g, lower_bounds, upper_bounds);

        if (pgn <= gtol || (rel_df < 1e-13 && step_inf < 1e-10)) {
            converged = true;
            ++iter;
            break;
        }
    }

    res.params = std::move(x);
    res.hessian = std::move(H);
    res.fval = fx;
    res.proj_grad_norm = pgn;
    res.iterations = iter;
    res.converged = converged && std::isfinite(fx) && fx < 1e200;
    return res;
}

OlsResult solveOls(const Eigen::MatrixXd& X, const Eigen::VectorXd& y) {
    OlsResult out;
    const Eigen::Index n = X.rows();
    const Eigen::Index k = X.cols();
    if (n <= k || k == 0 || y.size() != n || !X.allFinite() || !y.allFinite()) return out;

    Eigen::ColPivHouseholderQR<Eigen::MatrixXd> qr(X);
    if (qr.rank() < k) {
        // Collinear regressors: fall back to SVD pseudoinverse and let identification sort itself out
        Eigen::JacobiSVD<Eigen::MatrixXd> svd(X, Eigen::ComputeThinU | Eigen::ComputeThinV);
        out.beta = svd.solve(y);
    } else {
        out.beta = qr.solve(y);
    }

    out.fitted = X * out.beta;
    out.residuals = y - out.fitted;
    const double sse = out.residuals.squaredNorm();
    const double y_mean = y.mean();
    const double sst = (y.array() - y_mean).square().sum();

    const double df = static_cast<double>(n - k);
    out.sigma2 = sse / std::max(df, 1.0);
    out.r_squared = (sst > 1e-18) ? std::clamp(1.0 - sse / sst, 0.0, 1.0) : 0.0;
    out.adj_r_squared = (n > k + 1)
                            ? (1.0 - (1.0 - out.r_squared) * static_cast<double>(n - 1) / df)
                            : out.r_squared;

    // Covariance matrix: sigma2 * (X^T X)^{-1}
    Eigen::MatrixXd xtx = X.transpose() * X;
    Eigen::MatrixXd cov = out.sigma2 * xtx.completeOrthogonalDecomposition().pseudoInverse();
    out.se.resize(k);
    out.t_stats.resize(k);
    for (Eigen::Index j = 0; j < k; ++j) {
        out.se(j) = std::sqrt(std::max(cov(j, j), 1e-24));
        out.t_stats(j) = out.beta(j) / out.se(j);
    }
    out.ok = out.beta.allFinite() && out.se.allFinite() && out.t_stats.allFinite() &&
             std::isfinite(out.sigma2);
    return out;
}

Eigen::VectorXd solveRidge(const Eigen::MatrixXd& X,
                           const Eigen::VectorXd& y,
                           const Eigen::VectorXd& penalties) {
    const Eigen::Index k = X.cols();
    if (k == 0 || X.rows() == 0 || X.rows() != y.size() || !X.allFinite() || !y.allFinite()) {
        return {};
    }
    Eigen::MatrixXd A = X.transpose() * X;
    for (Eigen::Index j = 0; j < k; ++j) {
        const double lam = (j < penalties.size()) ? penalties(j) : 0.0;
        A(j, j) += std::max(lam, 1e-12);
    }
    return A.ldlt().solve(X.transpose() * y);
}

std::vector<double> extractFiniteSeries(const std::vector<double>& raw) {
    std::vector<double> out;
    out.reserve(raw.size());
    for (double v : raw) {
        if (std::isfinite(v)) out.push_back(v);
    }
    return out;
}

} // namespace fiskal::quant
