#include "quant/PortfolioOpt.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>

namespace fiskal::quant {

namespace {

double computeEmpiricalCvar(const Eigen::MatrixXd& returns_T_x_N, const Eigen::VectorXd& w, double conf) {
    const Eigen::Index T = returns_T_x_N.rows();
    if (T == 0 || w.size() != returns_T_x_N.cols() || !std::isfinite(conf) ||
        !returns_T_x_N.allFinite() || !w.allFinite()) {
        return 0.0;
    }
    const double c_clamped = std::clamp(conf, 0.0, 1.0);
    Eigen::VectorXd losses = -(returns_T_x_N * w);
    if (!losses.allFinite()) return 0.0;
    std::vector<double> sorted(losses.data(), losses.data() + T);
    std::sort(sorted.begin(), sorted.end());
    const size_t start = std::min<size_t>(static_cast<size_t>(T - 1),
                                          static_cast<size_t>(std::floor(c_clamped * static_cast<double>(T))));
    double sum = 0.0;
    size_t cnt = 0;
    for (size_t i = start; i < sorted.size(); ++i) {
        sum += sorted[i];
        ++cnt;
    }
    return (cnt > 0) ? std::max(0.0, sum / static_cast<double>(cnt)) : 0.0;
}

PortfolioSolution finalizeSolution(const std::string& name,
                                   const Eigen::VectorXd& w,
                                   const Eigen::MatrixXd& cov,
                                   const Eigen::VectorXd& mu,
                                   const Eigen::MatrixXd& returns_T_x_N,
                                   const PortfolioConstraints& c) {
    PortfolioSolution sol;
    sol.strategy_name = name;
    const Eigen::Index N = w.size();
    if (N == 0 || !w.allFinite()) return sol;

    sol.weights.assign(w.data(), w.data() + N);
    sol.expected_return = w.dot(mu);
    const double var = std::max(w.dot(cov * w), 1e-18);
    sol.volatility = std::sqrt(var);
    sol.sharpe = (sol.volatility > 1e-12) ? ((sol.expected_return - c.risk_free_annual) / sol.volatility) : 0.0;
    sol.cvar_95_period = computeEmpiricalCvar(returns_T_x_N, w, c.cvar_confidence);

    const Eigen::VectorXd mrc = cov * w;
    sol.risk_contributions.resize(static_cast<size_t>(N));
    double w2_sum = 0.0;
    for (Eigen::Index i = 0; i < N; ++i) {
        sol.risk_contributions[static_cast<size_t>(i)] = (w(i) * mrc(i)) / var;
        w2_sum += w(i) * w(i);
    }
    sol.effective_n = (w2_sum > 1e-12) ? (1.0 / w2_sum) : 1.0;
    sol.ok = true;
    return sol;
}

// Solve min_{w in box-simplex} 0.5 * w^T Sigma w - lambda * mu^T w via Nesterov accelerated projected gradient
Eigen::VectorXd solveQuadraticBoxSimplex(const Eigen::MatrixXd& cov,
                                         const Eigen::VectorXd& linear_term,
                                         double lo, double hi,
                                         int max_iter = 600) {
    const Eigen::Index N = cov.rows();
    Eigen::VectorXd w = projectOntoBoxSimplex(Eigen::VectorXd::Constant(N, 1.0 / static_cast<double>(N)), lo, hi);
    Eigen::VectorXd y = w;

    // Lipschitz constant L = largest eigenvalue of Sigma (safe upper bound via Frobenius / power iter)
    Eigen::SelfAdjointEigenSolver<Eigen::MatrixXd> es(cov);
    const double L = std::max(es.eigenvalues().maxCoeff(), 1e-8);
    const double step = 1.0 / L;

    double t_prev = 1.0;
    for (int iter = 0; iter < max_iter; ++iter) {
        const Eigen::VectorXd grad = cov * y - linear_term;
        const Eigen::VectorXd w_next = projectOntoBoxSimplex(y - step * grad, lo, hi);
        const double diff = (w_next - w).norm();
        const double t_next = 0.5 * (1.0 + std::sqrt(1.0 + 4.0 * t_prev * t_prev));
        y = w_next + ((t_prev - 1.0) / t_next) * (w_next - w);
        w = w_next;
        t_prev = t_next;
        if (diff < 1e-10) break;
    }
    return w;
}

// Exact max-return portfolio on the box simplex {w : lo <= w_i <= hi, sum w_i = 1}
Eigen::VectorXd solveMaxReturnBoxSimplex(const Eigen::VectorXd& mu, double lo, double hi) {
    const Eigen::Index N = mu.size();
    Eigen::VectorXd w = Eigen::VectorXd::Constant(N, lo);
    double rem = 1.0 - lo * static_cast<double>(N);
    std::vector<Eigen::Index> ord(static_cast<size_t>(N));
    std::iota(ord.begin(), ord.end(), 0);
    std::sort(ord.begin(), ord.end(), [&](Eigen::Index a, Eigen::Index b) { return mu(a) > mu(b); });
    for (Eigen::Index idx : ord) {
        if (rem <= 1e-12) break;
        const double add = std::min(hi - lo, rem);
        w(idx) += add;
        rem -= add;
    }
    return w;
}

// Single-linkage agglomerative clustering returning quasi-diagonalized leaf seriation order
std::vector<int> computeHrpLeafOrder(const Eigen::MatrixXd& corr) {
    const int N = static_cast<int>(corr.rows());
    if (N <= 0) return {};
    if (N == 1) return {0};
    if (corr.cols() != N || !corr.allFinite()) {
        std::vector<int> fallback(static_cast<size_t>(N));
        std::iota(fallback.begin(), fallback.end(), 0);
        return fallback;
    }

    // Distance matrix d_ij = sqrt(0.5 * (1 - rho_ij))
    Eigen::MatrixXd dist(N, N);
    for (int i = 0; i < N; ++i) {
        dist(i, i) = 0.0;
        for (int j = i + 1; j < N; ++j) {
            const double d = std::sqrt(std::max(0.0, 0.5 * (1.0 - std::clamp(corr(i, j), -1.0, 1.0))));
            dist(i, j) = dist(j, i) = d;
        }
    }

    struct Cluster {
        std::vector<int> leaves;
        bool active = true;
    };
    std::vector<Cluster> clusters(static_cast<size_t>(N));
    for (int i = 0; i < N; ++i) clusters[static_cast<size_t>(i)].leaves = {i};

    auto clusterDist = [&](const Cluster& a, const Cluster& b) {
        double best = std::numeric_limits<double>::infinity();
        for (int i : a.leaves) {
            for (int j : b.leaves) {
                best = std::min(best, dist(i, j));
            }
        }
        return best;
    };

    for (int step = 0; step < N - 1; ++step) {
        int best_a = -1, best_b = -1;
        double best_d = std::numeric_limits<double>::infinity();
        for (size_t i = 0; i < clusters.size(); ++i) {
            if (!clusters[i].active) continue;
            for (size_t j = i + 1; j < clusters.size(); ++j) {
                if (!clusters[j].active) continue;
                const double d = clusterDist(clusters[i], clusters[j]);
                if (d < best_d) {
                    best_d = d;
                    best_a = static_cast<int>(i);
                    best_b = static_cast<int>(j);
                }
            }
        }
        if (best_a < 0 || best_b < 0) break;
        Cluster merged;
        merged.leaves = clusters[static_cast<size_t>(best_a)].leaves;
        merged.leaves.insert(merged.leaves.end(),
                             clusters[static_cast<size_t>(best_b)].leaves.begin(),
                             clusters[static_cast<size_t>(best_b)].leaves.end());
        clusters[static_cast<size_t>(best_a)].active = false;
        clusters[static_cast<size_t>(best_b)].active = false;
        clusters.push_back(std::move(merged));
    }

    for (const auto& c : clusters) {
        if (c.active && c.leaves.size() == static_cast<size_t>(N)) return c.leaves;
    }
    std::vector<int> fallback(static_cast<size_t>(N));
    std::iota(fallback.begin(), fallback.end(), 0);
    return fallback;
}

double clusterInverseVar(const Eigen::MatrixXd& cov, const std::vector<int>& items) {
    const Eigen::Index k = static_cast<Eigen::Index>(items.size());
    Eigen::MatrixXd sub(k, k);
    Eigen::VectorXd inv_diag(k);
    for (Eigen::Index i = 0; i < k; ++i) {
        for (Eigen::Index j = 0; j < k; ++j) {
            sub(i, j) = cov(items[static_cast<size_t>(i)], items[static_cast<size_t>(j)]);
        }
        inv_diag(i) = 1.0 / std::max(sub(i, i), 1e-12);
    }
    const Eigen::VectorXd w = inv_diag / inv_diag.sum();
    return std::max(w.dot(sub * w), 1e-14);
}

void sanitizeBoxBounds(Eigen::Index N, double& lo, double& hi) {
    lo = std::clamp(lo, 0.0, 1.0 / static_cast<double>(N));
    hi = std::clamp(hi, 1.0 / static_cast<double>(N), 1.0);
    if (lo * static_cast<double>(N) > 1.0 - 1e-9) lo = 1.0 / static_cast<double>(N);
    if (hi * static_cast<double>(N) < 1.0 + 1e-9) hi = 1.0 / static_cast<double>(N);
}

} // namespace

const char* covarianceMethodLabel(CovarianceMethod m) noexcept {
    switch (m) {
        case CovarianceMethod::Sample:             return "Sample Covariance";
        case CovarianceMethod::LedoitWolf:         return "Ledoit-Wolf Shrinkage";
        case CovarianceMethod::Ewma:               return "EWMA (RiskMetrics)";
        case CovarianceMethod::RmtMarchenkoPastur: return "RMT Marchenko-Pastur Denoised";
    }
    return "Ledoit-Wolf Shrinkage";
}

Eigen::VectorXd projectOntoBoxSimplex(const Eigen::VectorXd& v, double lo, double hi) {
    const Eigen::Index N = v.size();
    if (N == 0) return v;
    sanitizeBoxBounds(N, lo, hi);

    // Find theta such that sum_i clamp(v_i - theta, lo, hi) == 1.0 via bisection
    double left = v.minCoeff() - hi - 1.0;
    double right = v.maxCoeff() - lo + 1.0;
    for (int iter = 0; iter < 64; ++iter) {
        const double mid = 0.5 * (left + right);
        double s = 0.0;
        for (Eigen::Index i = 0; i < N; ++i) {
            s += std::clamp(v(i) - mid, lo, hi);
        }
        if (s > 1.0) left = mid;
        else right = mid;
    }
    const double theta = 0.5 * (left + right);
    Eigen::VectorXd w(N);
    for (Eigen::Index i = 0; i < N; ++i) {
        w(i) = std::clamp(v(i) - theta, lo, hi);
    }
    const double wsum = w.sum();
    if (wsum > 1e-12 && std::abs(wsum - 1.0) > 1e-10) {
        w /= wsum;
    }
    return w;
}

CovarianceEstimate estimateCovariance(const Eigen::MatrixXd& returns_T_x_N,
                                      CovarianceMethod method,
                                      double periods_per_year,
                                      double ewma_lambda) {
    CovarianceEstimate out;
    out.method = method;
    const Eigen::Index T = returns_T_x_N.rows();
    const Eigen::Index N = returns_T_x_N.cols();
    if (T < 5 || N < 2 || !returns_T_x_N.allFinite()) return out;

    const Eigen::RowVectorXd mean_per = returns_T_x_N.colwise().mean();
    const Eigen::MatrixXd centered = returns_T_x_N.rowwise() - mean_per;
    const double ppy = std::max(1.0, periods_per_year);
    out.ann_mean = mean_per.transpose() * ppy;

    const Eigen::MatrixXd sample_per = (centered.transpose() * centered) / static_cast<double>(T - 1);
    Eigen::MatrixXd cov_per = sample_per;

    if (method == CovarianceMethod::LedoitWolf) {
        // Ledoit & Wolf (2004): shrink sample covariance toward m*I before Markowitz turns noise into leverage
        const double m = sample_per.trace() / static_cast<double>(N);
        const Eigen::MatrixXd target = m * Eigen::MatrixXd::Identity(N, N);
        const Eigen::MatrixXd diff = sample_per - target;
        const double d2 = diff.squaredNorm() / static_cast<double>(N);

        double b2_bar = 0.0;
        for (Eigen::Index t = 0; t < T; ++t) {
            const Eigen::VectorXd x = centered.row(t).transpose();
            const Eigen::MatrixXd outer = x * x.transpose();
            b2_bar += (outer - sample_per).squaredNorm() / static_cast<double>(N);
        }
        b2_bar /= (static_cast<double>(T) * static_cast<double>(T));
        const double delta = (d2 > 1e-18) ? std::clamp(b2_bar / d2, 0.0, 1.0) : 1.0;
        out.lw_shrinkage = delta;
        cov_per = (1.0 - delta) * sample_per + delta * target;
    } else if (method == CovarianceMethod::Ewma) {
        const double lam = std::clamp(ewma_lambda, 0.70, 0.99);
        Eigen::MatrixXd ew = sample_per;
        for (Eigen::Index t = 0; t < T; ++t) {
            const Eigen::VectorXd x = centered.row(t).transpose();
            ew = lam * ew + (1.0 - lam) * (x * x.transpose());
        }
        cov_per = 0.5 * (ew + ew.transpose());
    } else if (method == CovarianceMethod::RmtMarchenkoPastur) {
        // Clip eigenvalues inside the Marchenko-Pastur bulk so the optimizer stops trading random matrix noise
        Eigen::VectorXd sd = sample_per.diagonal().cwiseMax(1e-16).cwiseSqrt();
        Eigen::MatrixXd corr = sample_per;
        for (Eigen::Index i = 0; i < N; ++i) {
            for (Eigen::Index j = 0; j < N; ++j) {
                corr(i, j) = std::clamp(sample_per(i, j) / (sd(i) * sd(j)), -1.0, 1.0);
            }
            corr(i, i) = 1.0;
        }

        Eigen::SelfAdjointEigenSolver<Eigen::MatrixXd> es(corr);
        Eigen::VectorXd eigs = es.eigenvalues();
        Eigen::MatrixXd vecs = es.eigenvectors();

        const double q = static_cast<double>(N) / static_cast<double>(T);
        double sigma2 = 1.0;
        double lam_plus = std::pow(1.0 + std::sqrt(q), 2.0);
        // Refine noise variance sigma2 excluding signal eigenvalues above lam_plus
        for (int iter = 0; iter < 3; ++iter) {
            double signal_sum = 0.0;
            int noise_cnt = 0;
            for (Eigen::Index i = 0; i < N; ++i) {
                if (eigs(i) > lam_plus) signal_sum += eigs(i);
                else ++noise_cnt;
            }
            if (noise_cnt > 0) {
                sigma2 = std::clamp((static_cast<double>(N) - signal_sum) / static_cast<double>(noise_cnt), 0.1, 1.0);
                lam_plus = sigma2 * std::pow(1.0 + std::sqrt(q), 2.0);
            }
        }
        out.rmt_lambda_plus = lam_plus;

        Eigen::VectorXd clean_eigs = eigs;
        double noise_sum = 0.0;
        int noise_cnt = 0;
        for (Eigen::Index i = 0; i < N; ++i) {
            if (eigs(i) <= lam_plus) {
                noise_sum += std::max(eigs(i), 1e-6);
                ++noise_cnt;
            }
        }
        const double bulk_val = (noise_cnt > 0) ? (noise_sum / static_cast<double>(noise_cnt)) : 1e-4;
        for (Eigen::Index i = 0; i < N; ++i) {
            if (eigs(i) <= lam_plus) clean_eigs(i) = bulk_val;
        }

        Eigen::MatrixXd corr_clean = vecs * clean_eigs.asDiagonal() * vecs.transpose();
        // Rescale back to unit diagonal correlation matrix
        Eigen::VectorXd diag_inv = corr_clean.diagonal().cwiseMax(1e-12).cwiseSqrt().cwiseInverse();
        corr_clean = diag_inv.asDiagonal() * corr_clean * diag_inv.asDiagonal();
        corr_clean = 0.5 * (corr_clean + corr_clean.transpose());
        for (Eigen::Index i = 0; i < N; ++i) corr_clean(i, i) = 1.0;

        cov_per = sd.asDiagonal() * corr_clean * sd.asDiagonal();

        // Store descending spectra for RMT diagnostics
        out.raw_eigs.resize(static_cast<size_t>(N));
        out.clean_eigs.resize(static_cast<size_t>(N));
        for (Eigen::Index i = 0; i < N; ++i) {
            out.raw_eigs[static_cast<size_t>(i)] = eigs(N - 1 - i);
            out.clean_eigs[static_cast<size_t>(i)] = clean_eigs(N - 1 - i);
        }
    }

    // Symmetrize and add a tiny ridge so collinear assets do not invent negative portfolio variance
    cov_per = 0.5 * (cov_per + cov_per.transpose());
    cov_per.diagonal().array() += 1e-10;

    out.cov_annual = cov_per * ppy;
    out.ann_vol = out.cov_annual.diagonal().cwiseMax(1e-16).cwiseSqrt();
    out.corr = Eigen::MatrixXd::Identity(N, N);
    for (Eigen::Index i = 0; i < N; ++i) {
        for (Eigen::Index j = i + 1; j < N; ++j) {
            const double rho = std::clamp(out.cov_annual(i, j) / (out.ann_vol(i) * out.ann_vol(j)), -1.0, 1.0);
            out.corr(i, j) = out.corr(j, i) = rho;
        }
    }

    // Populate raw eigenvalues even when not in RMT mode (for scree/spectrum chart)
    if (out.raw_eigs.empty()) {
        Eigen::SelfAdjointEigenSolver<Eigen::MatrixXd> es(out.corr);
        const Eigen::VectorXd eigs = es.eigenvalues();
        const double q = static_cast<double>(N) / static_cast<double>(T);
        out.rmt_lambda_plus = std::pow(1.0 + std::sqrt(q), 2.0);
        out.raw_eigs.resize(static_cast<size_t>(N));
        out.clean_eigs.resize(static_cast<size_t>(N));
        for (Eigen::Index i = 0; i < N; ++i) {
            out.raw_eigs[static_cast<size_t>(i)] = eigs(N - 1 - i);
            out.clean_eigs[static_cast<size_t>(i)] = eigs(N - 1 - i);
        }
    }

    out.ok = out.cov_annual.allFinite();
    return out;
}

PortfolioSolution optimizeMinVariance(const Eigen::MatrixXd& cov,
                                      const Eigen::VectorXd& mu,
                                      const Eigen::MatrixXd& returns_T_x_N,
                                      const PortfolioConstraints& c) {
    const Eigen::Index N = cov.rows();
    if (N <= 0 || cov.cols() != N || mu.size() != N || !cov.allFinite() || !mu.allFinite()) return {};
    const Eigen::VectorXd w = solveQuadraticBoxSimplex(cov, Eigen::VectorXd::Zero(N), c.min_weight, c.max_weight);
    return finalizeSolution("Min-Variance (Markowitz)", w, cov, mu, returns_T_x_N, c);
}

PortfolioSolution optimizeMaxSharpe(const Eigen::MatrixXd& cov,
                                    const Eigen::VectorXd& mu,
                                    const Eigen::MatrixXd& returns_T_x_N,
                                    const PortfolioConstraints& c) {
    const Eigen::Index N = cov.rows();
    if (N <= 0 || cov.cols() != N || mu.size() != N || !cov.allFinite() || !mu.allFinite()) return {};
    double lo = c.min_weight, hi = c.max_weight;
    sanitizeBoxBounds(N, lo, hi);

    // Tangency portfolio: optimal in-sample, historically humbling out-of-sample
    double best_sr = -1e18;
    Eigen::VectorXd best_w = projectOntoBoxSimplex(Eigen::VectorXd::Constant(N, 1.0 / static_cast<double>(N)), lo, hi);

    auto evalSr = [&](const Eigen::VectorXd& w) {
        const double ret = w.dot(mu) - c.risk_free_annual;
        const double vol = std::sqrt(std::max(w.dot(cov * w), 1e-18));
        return ret / vol;
    };

    static constexpr double kLambdas[] = {
        0.0, 0.01, 0.03, 0.07, 0.15, 0.3, 0.6, 1.2, 2.5, 5.0, 10.0, 25.0, 60.0, 150.0
    };
    for (double lam : kLambdas) {
        const Eigen::VectorXd w = solveQuadraticBoxSimplex(cov, lam * mu, lo, hi, 350);
        const double sr = evalSr(w);
        if (sr > best_sr) {
            best_sr = sr;
            best_w = w;
        }
    }

    // Direct projected gradient ascent refinement on exact Sharpe ratio
    Eigen::VectorXd w = best_w;
    double step = 0.05;
    for (int iter = 0; iter < 300; ++iter) {
        const double ex = w.dot(mu) - c.risk_free_annual;
        const Eigen::VectorXd sw = cov * w;
        const double var = std::max(w.dot(sw), 1e-18);
        const double vol = std::sqrt(var);
        const Eigen::VectorXd grad = (mu * vol - ex * (sw / vol)) / var;
        const Eigen::VectorXd cand = projectOntoBoxSimplex(w + step * grad, lo, hi);
        const double sr_cand = evalSr(cand);
        if (sr_cand > best_sr + 1e-11) {
            best_sr = sr_cand;
            best_w = cand;
            w = cand;
        } else {
            step *= 0.6;
            if (step < 1e-7) break;
        }
    }

    return finalizeSolution("Max-Sharpe (Tangency)", best_w, cov, mu, returns_T_x_N, c);
}

PortfolioSolution optimizeTargetReturn(const Eigen::MatrixXd& cov,
                                       const Eigen::VectorXd& mu,
                                       const Eigen::MatrixXd& returns_T_x_N,
                                       const PortfolioConstraints& c) {
    const Eigen::Index N = cov.rows();
    if (N <= 0 || cov.cols() != N || mu.size() != N || !cov.allFinite() || !mu.allFinite()) return {};
    double lo = c.min_weight, hi = c.max_weight;
    sanitizeBoxBounds(N, lo, hi);

    // Bisect lambda in min 0.5 w^T Sigma w - lambda mu^T w to hit target return cleanly
    const Eigen::VectorXd w_minv = solveQuadraticBoxSimplex(cov, Eigen::VectorXd::Zero(N), lo, hi, 400);
    const double r_min = w_minv.dot(mu);
    const Eigen::VectorXd w_maxr = solveMaxReturnBoxSimplex(mu, lo, hi);
    const double r_max = std::max(r_min, w_maxr.dot(mu));

    const double target = std::clamp(c.target_return, r_min, r_max);
    if (target <= r_min + 1e-9) {
        return finalizeSolution("Target Return", w_minv, cov, mu, returns_T_x_N, c);
    }

    double lam_lo = 0.0;
    double lam_hi = 1.0;
    while (lam_hi < 1e5) {
        const Eigen::VectorXd wt = solveQuadraticBoxSimplex(cov, lam_hi * mu, lo, hi, 300);
        if (wt.dot(mu) >= target) break;
        lam_hi *= 2.0;
    }

    Eigen::VectorXd w_best = w_minv;
    for (int iter = 0; iter < 24; ++iter) {
        const double mid = 0.5 * (lam_lo + lam_hi);
        const Eigen::VectorXd wt = solveQuadraticBoxSimplex(cov, mid * mu, lo, hi, 300);
        w_best = wt;
        if (wt.dot(mu) < target) lam_lo = mid;
        else lam_hi = mid;
    }
    return finalizeSolution("Target Return", w_best, cov, mu, returns_T_x_N, c);
}

PortfolioSolution optimizeBlackLitterman(const Eigen::MatrixXd& cov,
                                         const Eigen::MatrixXd& returns_T_x_N,
                                         const std::vector<BlackLittermanView>& views,
                                         const PortfolioConstraints& c,
                                         double risk_aversion_delta,
                                         double tau,
                                         Eigen::VectorXd* eq_returns_out,
                                         Eigen::VectorXd* post_returns_out) {
    const Eigen::Index N = cov.rows();
    if (N <= 0 || cov.cols() != N || !cov.allFinite()) return {};
    // Prior market equilibrium weights (inverse-volatility proxy when market caps unavailable)
    Eigen::VectorXd w_eq = cov.diagonal().cwiseMax(1e-12).cwiseSqrt().cwiseInverse();
    w_eq /= w_eq.sum();

    // Implied equilibrium excess returns Pi = delta * Sigma * w_eq + rf
    const Eigen::VectorXd pi_excess = risk_aversion_delta * (cov * w_eq);
    const Eigen::VectorXd pi_total = pi_excess.array() + c.risk_free_annual;
    if (eq_returns_out) *eq_returns_out = pi_total;

    // Collect valid user views into P (K x N), Q (K), Omega (K x K diagonal)
    std::vector<BlackLittermanView> valid_views;
    for (const auto& v : views) {
        if (v.asset_idx >= 0 && v.asset_idx < N &&
            (v.relative_asset_idx < 0 || (v.relative_asset_idx < N && v.relative_asset_idx != v.asset_idx))) {
            valid_views.push_back(v);
        }
    }

    Eigen::VectorXd mu_bl = pi_total;
    Eigen::MatrixXd cov_bl = cov;

    if (!valid_views.empty()) {
        const Eigen::Index K = static_cast<Eigen::Index>(valid_views.size());
        Eigen::MatrixXd P = Eigen::MatrixXd::Zero(K, N);
        Eigen::VectorXd Q(K);
        Eigen::MatrixXd Omega_inv = Eigen::MatrixXd::Zero(K, K);
        const Eigen::MatrixXd tau_cov = std::max(1e-4, tau) * cov;

        for (Eigen::Index k = 0; k < K; ++k) {
            const auto& v = valid_views[static_cast<size_t>(k)];
            P(k, v.asset_idx) = 1.0;
            if (v.relative_asset_idx >= 0) {
                P(k, v.relative_asset_idx) = -1.0;
                Q(k) = v.expected_return; // relative excess spread
            } else {
                Q(k) = v.expected_return - c.risk_free_annual; // absolute excess view
            }
            const double conf = std::clamp(v.confidence, 0.05, 0.95);
            const double p_tau_p = std::max((P.row(k) * tau_cov * P.row(k).transpose())(0, 0), 1e-12);
            const double omega_kk = p_tau_p * ((1.0 - conf) / conf);
            Omega_inv(k, k) = 1.0 / std::max(omega_kk, 1e-12);
        }

        const Eigen::LDLT<Eigen::MatrixXd> tau_ldlt(tau_cov + Eigen::MatrixXd::Identity(N, N) * 1e-10);
        if (tau_ldlt.info() != Eigen::Success) return {};
        const Eigen::MatrixXd tau_cov_inv = tau_ldlt.solve(Eigen::MatrixXd::Identity(N, N));
        const Eigen::MatrixXd M = tau_cov_inv + P.transpose() * Omega_inv * P;
        const Eigen::LDLT<Eigen::MatrixXd> m_ldlt(M);
        if (m_ldlt.info() != Eigen::Success) return {};
        const Eigen::MatrixXd M_inv = m_ldlt.solve(Eigen::MatrixXd::Identity(N, N));
        const Eigen::VectorXd post_excess = M_inv * (tau_cov_inv * pi_excess + P.transpose() * Omega_inv * Q);
        if (!post_excess.allFinite() || !M_inv.allFinite()) return {};

        mu_bl = post_excess.array() + c.risk_free_annual;
        cov_bl = cov + M_inv;
        cov_bl = 0.5 * (cov_bl + cov_bl.transpose());
    }

    if (post_returns_out) *post_returns_out = mu_bl;

    PortfolioSolution sol = optimizeMaxSharpe(cov_bl, mu_bl, returns_T_x_N, c);
    sol.strategy_name = "Black-Litterman";
    return sol;
}

PortfolioSolution optimizeRiskParityErc(const Eigen::MatrixXd& cov,
                                        const Eigen::VectorXd& mu,
                                        const Eigen::MatrixXd& returns_T_x_N,
                                        const PortfolioConstraints& c) {
    const Eigen::Index N = cov.rows();
    if (N <= 0 || cov.cols() != N || mu.size() != N || !cov.allFinite() || !mu.allFinite()) return {};
    const double inv_n = 1.0 / static_cast<double>(N);

    // Spinu (2013) cyclic coordinate descent for ERC: for when you distrust everyone's return forecast, including your own
    Eigen::VectorXd y = cov.diagonal().cwiseMax(1e-12).cwiseSqrt().cwiseInverse();
    y /= std::sqrt(std::max(y.dot(cov * y), 1e-12));

    for (int iter = 0; iter < 500; ++iter) {
        double max_delta = 0.0;
        for (Eigen::Index i = 0; i < N; ++i) {
            const double a = std::max(cov(i, i), 1e-12);
            const double b = (cov.row(i) * y)(0) - a * y(i);
            const double y_new = (-b + std::sqrt(std::max(0.0, b * b + 4.0 * a * inv_n))) / (2.0 * a);
            max_delta = std::max(max_delta, std::abs(y_new - y(i)));
            y(i) = std::max(y_new, 1e-12);
        }
        if (max_delta < 1e-10) break;
    }

    Eigen::VectorXd w = y / y.sum();
    // Respect optional box constraints if tighter than natural ERC
    if (c.min_weight > 0.0 || c.max_weight < 1.0) {
        w = projectOntoBoxSimplex(w, c.min_weight, c.max_weight);
    }
    return finalizeSolution("Risk Parity (ERC)", w, cov, mu, returns_T_x_N, c);
}

PortfolioSolution optimizeHrp(const Eigen::MatrixXd& cov,
                              const Eigen::MatrixXd& corr,
                              const Eigen::VectorXd& mu,
                              const Eigen::MatrixXd& returns_T_x_N,
                              const PortfolioConstraints& c,
                              std::vector<int>* leaf_order_out) {
    const Eigen::Index N = cov.rows();
    if (N <= 0 || cov.cols() != N || corr.rows() != N || corr.cols() != N || mu.size() != N ||
        !cov.allFinite() || !mu.allFinite()) {
        return {};
    }
    const std::vector<int> order = computeHrpLeafOrder(corr);
    if (leaf_order_out) *leaf_order_out = order;

    Eigen::VectorXd w = Eigen::VectorXd::Ones(N);
    std::vector<std::vector<int>> clusters = {order};

    while (!clusters.empty()) {
        std::vector<std::vector<int>> next_level;
        for (const auto& cl : clusters) {
            if (cl.size() <= 1) continue;
            const size_t mid = cl.size() / 2;
            std::vector<int> left(cl.begin(), cl.begin() + static_cast<ptrdiff_t>(mid));
            std::vector<int> right(cl.begin() + static_cast<ptrdiff_t>(mid), cl.end());

            const double var_l = clusterInverseVar(cov, left);
            const double var_r = clusterInverseVar(cov, right);
            const double alpha = 1.0 - var_l / (var_l + var_r);

            for (int idx : left) w(idx) *= alpha;
            for (int idx : right) w(idx) *= (1.0 - alpha);

            if (left.size() > 1) next_level.push_back(std::move(left));
            if (right.size() > 1) next_level.push_back(std::move(right));
        }
        clusters = std::move(next_level);
    }

    w /= w.sum();
    if (c.min_weight > 0.0 || c.max_weight < 1.0) {
        w = projectOntoBoxSimplex(w, c.min_weight, c.max_weight);
    }
    return finalizeSolution("Hierarchical Risk Parity (HRP)", w, cov, mu, returns_T_x_N, c);
}

PortfolioSolution optimizeMinCvar(const Eigen::MatrixXd& cov,
                                  const Eigen::VectorXd& mu,
                                  const Eigen::MatrixXd& returns_T_x_N,
                                  const PortfolioConstraints& c) {
    const Eigen::Index T = returns_T_x_N.rows();
    const Eigen::Index N = returns_T_x_N.cols();
    if (T <= 0 || N <= 0 || cov.rows() != N || cov.cols() != N || mu.size() != N ||
        !returns_T_x_N.allFinite() || !cov.allFinite() || !mu.allFinite()) {
        return {};
    }
    double lo = c.min_weight, hi = c.max_weight;
    sanitizeBoxBounds(N, lo, hi);

    // Warm-start from Min-Variance because starting CVaR descent cold is pure deadweight loss
    Eigen::VectorXd w = solveQuadraticBoxSimplex(cov, Eigen::VectorXd::Zero(N), lo, hi, 250);
    const double alpha = std::clamp(c.cvar_confidence, 0.80, 0.99);
    const double inv_tail_T = 1.0 / ((1.0 - alpha) * static_cast<double>(T));

    // Smooth Rockafellar-Uryasev CVaR optimization with exact optimal zeta at each step
    auto optimalZeta = [&](const Eigen::VectorXd& wk) {
        Eigen::VectorXd losses = -(returns_T_x_N * wk);
        std::vector<double> s(losses.data(), losses.data() + T);
        std::sort(s.begin(), s.end());
        const size_t idx = std::min<size_t>(static_cast<size_t>(T - 1),
                                            static_cast<size_t>(std::floor(alpha * static_cast<double>(T))));
        return s[idx];
    };

    double best_cvar = computeEmpiricalCvar(returns_T_x_N, w, alpha);
    Eigen::VectorXd best_w = w;

    double step = 0.25;
    for (int iter = 0; iter < 350; ++iter) {
        const double zeta = optimalZeta(w);
        const double smooth_tau = std::max(1e-4, 0.004 * std::pow(0.985, iter));
        Eigen::VectorXd grad = Eigen::VectorXd::Zero(N);
        const Eigen::VectorXd losses = -(returns_T_x_N * w);

        for (Eigen::Index t = 0; t < T; ++t) {
            const double z = (losses(t) - zeta) / smooth_tau;
            double sig = 0.0;
            if (z > 20.0) sig = 1.0;
            else if (z > -20.0) sig = 1.0 / (1.0 + std::exp(-z));
            if (sig > 1e-8) {
                grad.noalias() -= (inv_tail_T * sig) * returns_T_x_N.row(t).transpose();
            }
        }

        const double gnorm = grad.norm();
        if (gnorm < 1e-12) break;
        const Eigen::VectorXd cand = projectOntoBoxSimplex(w - (step / gnorm) * grad, lo, hi);
        const double cv = computeEmpiricalCvar(returns_T_x_N, cand, alpha);
        if (cv < best_cvar) {
            best_cvar = cv;
            best_w = cand;
        }
        w = cand;
        step *= 0.985;
    }

    return finalizeSolution("Min-CVaR (95% Tail)", best_w, cov, mu, returns_T_x_N, c);
}

PcaReport computePcaAndClustering(const Eigen::MatrixXd& corr, const std::vector<int>& hrp_order) {
    PcaReport rep;
    const Eigen::Index N = corr.rows();
    if (N < 2) return rep;

    Eigen::SelfAdjointEigenSolver<Eigen::MatrixXd> es(corr);
    const Eigen::VectorXd eigs = es.eigenvalues();
    const Eigen::MatrixXd vecs = es.eigenvectors();

    rep.eigenvalues.resize(static_cast<size_t>(N));
    rep.explained_var_pct.resize(static_cast<size_t>(N));
    rep.cumulative_var_pct.resize(static_cast<size_t>(N));
    rep.loadings.resize(N, N);

    const double total = std::max(eigs.cwiseMax(0.0).sum(), 1e-12);
    double cum = 0.0;
    for (Eigen::Index k = 0; k < N; ++k) {
        const Eigen::Index src = N - 1 - k;
        const double ev = std::max(0.0, eigs(src));
        const double pct = 100.0 * ev / total;
        cum += pct;
        rep.eigenvalues[static_cast<size_t>(k)] = ev;
        rep.explained_var_pct[static_cast<size_t>(k)] = pct;
        rep.cumulative_var_pct[static_cast<size_t>(k)] = std::min(100.0, cum);
        // Factor loading = eigenvector * sqrt(eigenvalue)
        rep.loadings.col(k) = vecs.col(src) * std::sqrt(ev);
    }

    rep.hrp_order = hrp_order.empty() ? computeHrpLeafOrder(corr) : hrp_order;
    rep.ok = true;
    return rep;
}

PortfolioOptimizationSuite runFullPortfolioSuite(
    const std::vector<std::string>& asset_names,
    const Eigen::MatrixXd& returns_T_x_N,
    CovarianceMethod cov_method,
    const PortfolioConstraints& constraints,
    const std::vector<BlackLittermanView>& bl_views,
    double periods_per_year) {
    PortfolioOptimizationSuite suite;
    suite.asset_names = asset_names;
    const Eigen::Index N = returns_T_x_N.cols();
    if (N < 2 || returns_T_x_N.rows() < 10) {
        suite.error = "Need at least 2 numeric asset columns and 10 periods for Portfolio Optimization.";
        return suite;
    }

    suite.cov = estimateCovariance(returns_T_x_N, cov_method, periods_per_year);
    if (!suite.cov.ok) {
        suite.error = "Failed to estimate covariance matrix.";
        return suite;
    }

    const auto& cov = suite.cov.cov_annual;
    const auto& corr = suite.cov.corr;
    const auto& mu = suite.cov.ann_mean;

    suite.min_variance = optimizeMinVariance(cov, mu, returns_T_x_N, constraints);
    suite.max_sharpe = optimizeMaxSharpe(cov, mu, returns_T_x_N, constraints);
    suite.target_return_port = optimizeTargetReturn(cov, mu, returns_T_x_N, constraints);
    suite.black_litterman = optimizeBlackLitterman(
        cov, returns_T_x_N, bl_views, constraints, 2.5, 0.05,
        &suite.bl_equilibrium_returns, &suite.bl_posterior_returns);
    suite.risk_parity = optimizeRiskParityErc(cov, mu, returns_T_x_N, constraints);

    std::vector<int> hrp_order;
    suite.hrp = optimizeHrp(cov, corr, mu, returns_T_x_N, constraints, &hrp_order);
    suite.min_cvar = optimizeMinCvar(cov, mu, returns_T_x_N, constraints);
    suite.pca = computePcaAndClustering(corr, hrp_order);

    // Build 25-point Markowitz Efficient Frontier
    double lo = constraints.min_weight, hi = constraints.max_weight;
    sanitizeBoxBounds(N, lo, hi);
    const Eigen::VectorXd w_maxr = solveMaxReturnBoxSimplex(mu, lo, hi);
    const double r_min = suite.min_variance.expected_return;
    const double r_max = std::max(r_min + 1e-6, w_maxr.dot(mu));

    constexpr int kFrontierPts = 25;
    suite.frontier.reserve(kFrontierPts);
    for (int i = 0; i < kFrontierPts; ++i) {
        PortfolioConstraints c_i = constraints;
        c_i.target_return = r_min + (r_max - r_min) * static_cast<double>(i) / static_cast<double>(kFrontierPts - 1);
        const auto sol = optimizeTargetReturn(cov, mu, returns_T_x_N, c_i);
        if (sol.ok) {
            suite.frontier.push_back({sol.expected_return, sol.volatility, sol.sharpe, sol.weights});
        }
    }

    suite.ok = true;
    return suite;
}

} // namespace fiskal::quant
