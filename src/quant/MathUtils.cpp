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

    auto safeEval = [&](const std::vector<double>& p) {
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
        fvals[i] = safeEval(simplex[i]);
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
        const double f_ref = safeEval(reflected);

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
            const double f_exp = safeEval(expanded);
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
        const double f_con = safeEval(contracted);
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
            fvals[idx] = safeEval(simplex[idx]);
        }
    }

    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return fvals[a] < fvals[b]; });
    res.params = simplex[order[0]];
    res.fval = fvals[order[0]];
    res.iterations = iter;
    res.converged = res.converged && std::isfinite(res.fval) && res.fval < 1e200;
    return res;
}

OlsResult solveOls(const Eigen::MatrixXd& X, const Eigen::VectorXd& y) {
    OlsResult out;
    const Eigen::Index n = X.rows();
    const Eigen::Index k = X.cols();
    if (n <= k || k == 0 || y.size() != n || !X.allFinite() || !y.allFinite()) return out;

    Eigen::ColPivHouseholderQR<Eigen::MatrixXd> qr(X);
    if (qr.rank() < k) {
        // Fallback to SVD pseudoinverse for near-collinear regressors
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
