#include "quant/StataEconometrics.h"

#include "quant/MathUtils.h"
#include "quant/ParallelFor.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <numeric>
#include <random>
#include <set>
#include <unordered_map>

namespace fiskal::quant {

namespace {

constexpr double kZ95 = 1.9599639845400540;

Eigen::MatrixXd prependIntercept(const Eigen::MatrixXd& X_no_const, Eigen::Index n) {
    const Eigen::Index k = X_no_const.cols();
    Eigen::MatrixXd X(n, k + 1);
    X.col(0).setOnes();
    if (k > 0) X.rightCols(k) = X_no_const;
    return X;
}

Eigen::MatrixXd safePseudoInverse(const Eigen::MatrixXd& A) {
    return A.completeOrthogonalDecomposition().pseudoInverse();
}

// Clip negative eigenvalues from finite-sample sandwich matrices so standard errors stay real numbers
Eigen::MatrixXd projectPsd(const Eigen::MatrixXd& V) {
    Eigen::MatrixXd sym = 0.5 * (V + V.transpose());
    Eigen::SelfAdjointEigenSolver<Eigen::MatrixXd> es(sym);
    if (es.info() != Eigen::Success) return sym;
    Eigen::VectorXd ev = es.eigenvalues().cwiseMax(0.0);
    return es.eigenvectors() * ev.asDiagonal() * es.eigenvectors().transpose();
}

std::vector<int> remapGroupIds(const std::vector<int>& ids, size_t& out_num_groups) {
    std::unordered_map<int, int> m;
    std::vector<int> out(ids.size(), 0);
    int next_id = 0;
    for (size_t i = 0; i < ids.size(); ++i) {
        auto [it, inserted] = m.emplace(ids[i], next_id);
        if (inserted) ++next_id;
        out[i] = it->second;
    }
    out_num_groups = static_cast<size_t>(next_id);
    return out;
}

Eigen::MatrixXd clusterMeat(const Eigen::MatrixXd& scores, const std::vector<int>& cluster_ids, size_t& out_g) {
    const Eigen::Index n = scores.rows();
    const Eigen::Index k = scores.cols();
    std::unordered_map<int, Eigen::VectorXd> gsum;
    for (Eigen::Index i = 0; i < n; ++i) {
        const int cid = cluster_ids[static_cast<size_t>(i)];
        auto it = gsum.find(cid);
        if (it == gsum.end()) {
            gsum.emplace(cid, scores.row(i).transpose());
        } else {
            it->second.noalias() += scores.row(i).transpose();
        }
    }
    out_g = gsum.size();
    Eigen::MatrixXd meat = Eigen::MatrixXd::Zero(k, k);
    for (const auto& [cid, sv] : gsum) {
        meat.noalias() += sv * sv.transpose();
    }
    return meat;
}

void populateCoefRows(RegressionSpecResult& res,
                      const Eigen::VectorXd& beta,
                      const Eigen::MatrixXd& vcov,
                      const std::vector<std::string>& names) {
    const Eigen::Index k = beta.size();
    res.coefs.clear();
    res.coefs.reserve(static_cast<size_t>(k));
    for (Eigen::Index j = 0; j < k; ++j) {
        RegCoefRow row;
        row.name = (static_cast<size_t>(j) < names.size()) ? names[static_cast<size_t>(j)] : ("x" + std::to_string(j));
        row.estimate = beta(j);
        row.std_error = (j < vcov.rows() && j < vcov.cols() && std::isfinite(vcov(j, j)) && vcov(j, j) > 0.0)
                            ? std::sqrt(vcov(j, j))
                            : std::numeric_limits<double>::quiet_NaN();
        if (std::isfinite(row.std_error) && row.std_error > 1e-18) {
            row.z_stat = row.estimate / row.std_error;
            row.p_value = twoSidedNormalPValue(row.z_stat);
            row.ci_lo95 = row.estimate - kZ95 * row.std_error;
            row.ci_hi95 = row.estimate + kZ95 * row.std_error;
        } else {
            row.z_stat = std::numeric_limits<double>::quiet_NaN();
            row.p_value = std::numeric_limits<double>::quiet_NaN();
            row.ci_lo95 = row.estimate;
            row.ci_hi95 = row.estimate;
        }
        res.coefs.push_back(std::move(row));
    }
}

// Alternating projections (Gauss-Seidel FWL absorption) for 1-way or 2-way Fixed Effects
void demeanTwoWay(Eigen::MatrixXd& M,
                  const std::vector<int>& g1, size_t n1,
                  const std::vector<int>& g2, size_t n2) {
    const Eigen::Index n = M.rows();
    const Eigen::Index k = M.cols();
    std::vector<double> cnt1(n1, 0.0);
    for (Eigen::Index i = 0; i < n; ++i) cnt1[static_cast<size_t>(g1[static_cast<size_t>(i)])] += 1.0;

    if (n2 <= 1 || g2.size() != static_cast<size_t>(n)) {
        Eigen::MatrixXd mean1 = Eigen::MatrixXd::Zero(static_cast<Eigen::Index>(n1), k);
        for (Eigen::Index i = 0; i < n; ++i) {
            mean1.row(g1[static_cast<size_t>(i)]).noalias() += M.row(i);
        }
        for (size_t g = 0; g < n1; ++g) {
            if (cnt1[g] > 0.0) mean1.row(static_cast<Eigen::Index>(g)) /= cnt1[g];
        }
        for (Eigen::Index i = 0; i < n; ++i) {
            M.row(i).noalias() -= mean1.row(g1[static_cast<size_t>(i)]);
        }
        return;
    }

    std::vector<double> cnt2(n2, 0.0);
    for (Eigen::Index i = 0; i < n; ++i) cnt2[static_cast<size_t>(g2[static_cast<size_t>(i)])] += 1.0;

    Eigen::MatrixXd mean1(static_cast<Eigen::Index>(n1), k);
    Eigen::MatrixXd mean2(static_cast<Eigen::Index>(n2), k);
    for (int iter = 0; iter < 60; ++iter) {
        double max_chg = 0.0;
        mean1.setZero();
        for (Eigen::Index i = 0; i < n; ++i) mean1.row(g1[static_cast<size_t>(i)]).noalias() += M.row(i);
        for (size_t g = 0; g < n1; ++g) {
            if (cnt1[g] > 0.0) {
                mean1.row(static_cast<Eigen::Index>(g)) /= cnt1[g];
                max_chg = std::max(max_chg, mean1.row(static_cast<Eigen::Index>(g)).lpNorm<Eigen::Infinity>());
            }
        }
        for (Eigen::Index i = 0; i < n; ++i) M.row(i).noalias() -= mean1.row(g1[static_cast<size_t>(i)]);

        mean2.setZero();
        for (Eigen::Index i = 0; i < n; ++i) mean2.row(g2[static_cast<size_t>(i)]).noalias() += M.row(i);
        for (size_t g = 0; g < n2; ++g) {
            if (cnt2[g] > 0.0) {
                mean2.row(static_cast<Eigen::Index>(g)) /= cnt2[g];
                max_chg = std::max(max_chg, mean2.row(static_cast<Eigen::Index>(g)).lpNorm<Eigen::Infinity>());
            }
        }
        for (Eigen::Index i = 0; i < n; ++i) M.row(i).noalias() -= mean2.row(g2[static_cast<size_t>(i)]);

        if (max_chg < 1e-11) break;
    }
}

} // namespace

const char* vceTypeLabel(VceType vce) noexcept {
    switch (vce) {
        case VceType::Classical:     return "Classical OLS";
        case VceType::HC1:           return "HC1 (Stata Robust)";
        case VceType::HC2:           return "HC2 (Leverage)";
        case VceType::HC3:           return "HC3 (Jackknife)";
        case VceType::NeweyWestHAC:  return "Newey-West HAC";
        case VceType::Cluster1Way:   return "Clustered (1-Way)";
        case VceType::Cluster2Way:   return "Clustered (2-Way CGM)";
        case VceType::DriscollKraay: return "Driscoll-Kraay";
    }
    return "HC1";
}

Eigen::MatrixXd computeRobustVcov(const Eigen::MatrixXd& X,
                                  const Eigen::VectorXd& resid,
                                  VceType vce,
                                  int extra_absorbed_df,
                                  const std::vector<int>& cluster1,
                                  const std::vector<int>& cluster2,
                                  int hac_lags) {
    const Eigen::Index n = X.rows();
    const Eigen::Index k = X.cols();
    if (n <= 0 || k <= 0 || resid.size() != n) return {};

    const Eigen::MatrixXd xtx_inv = safePseudoInverse(X.transpose() * X);
    const double df = std::max(1.0, static_cast<double>(n - k - std::max(0, extra_absorbed_df)));

    if (vce == VceType::Classical) {
        const double s2 = resid.squaredNorm() / df;
        return s2 * xtx_inv;
    }

    if (vce == VceType::HC1 || vce == VceType::HC2 || vce == VceType::HC3) {
        Eigen::VectorXd w(n);
        for (Eigen::Index i = 0; i < n; ++i) {
            const double e2 = resid(i) * resid(i);
            if (vce == VceType::HC1) {
                w(i) = e2 * (static_cast<double>(n) / df);
            } else {
                const double hii = std::clamp((X.row(i) * xtx_inv * X.row(i).transpose())(0, 0), 0.0, 0.999);
                const double denom = (vce == VceType::HC2) ? (1.0 - hii) : ((1.0 - hii) * (1.0 - hii));
                // Floor (1 - h_ii) so high-leverage outliers do not divide by zero
                w(i) = e2 / std::max(denom, 1e-6);
            }
        }
        const Eigen::MatrixXd meat = X.transpose() * w.asDiagonal() * X;
        return xtx_inv * meat * xtx_inv;
    }

    // Score matrix S_i = X_i * e_i
    Eigen::MatrixXd S(n, k);
    for (Eigen::Index i = 0; i < n; ++i) S.row(i) = X.row(i) * resid(i);

    if (vce == VceType::NeweyWestHAC) {
        const int L = (hac_lags >= 0)
                          ? std::min(hac_lags, static_cast<int>(n - 1))
                          : std::max(1, static_cast<int>(std::floor(4.0 * std::pow(static_cast<double>(n) / 100.0, 2.0 / 9.0))));
        Eigen::MatrixXd meat = S.transpose() * S;
        for (int l = 1; l <= L; ++l) {
            const double wl = 1.0 - static_cast<double>(l) / static_cast<double>(L + 1);
            Eigen::MatrixXd gl = Eigen::MatrixXd::Zero(k, k);
            for (Eigen::Index t = l; t < n; ++t) {
                gl.noalias() += S.row(t).transpose() * S.row(t - l);
            }
            meat.noalias() += wl * (gl + gl.transpose());
        }
        meat *= (static_cast<double>(n) / df);
        return projectPsd(xtx_inv * meat * xtx_inv);
    }

    if (vce == VceType::DriscollKraay && cluster1.size() == static_cast<size_t>(n)) {
        // Aggregate scores by time period (passed in cluster1), then Bartlett HAC across time
        std::map<int, Eigen::VectorXd> by_time;
        for (Eigen::Index i = 0; i < n; ++i) {
            const int tid = cluster1[static_cast<size_t>(i)];
            auto it = by_time.find(tid);
            if (it == by_time.end()) by_time.emplace(tid, S.row(i).transpose());
            else it->second.noalias() += S.row(i).transpose();
        }
        std::vector<Eigen::VectorXd> h_t;
        h_t.reserve(by_time.size());
        for (auto& [t, v] : by_time) h_t.push_back(std::move(v));
        const size_t T = h_t.size();
        const int L = (hac_lags >= 0) ? std::min(hac_lags, static_cast<int>(T > 1 ? T - 1 : 0))
                                      : std::max(1, static_cast<int>(std::floor(4.0 * std::pow(static_cast<double>(T) / 100.0, 2.0 / 9.0))));
        Eigen::MatrixXd meat = Eigen::MatrixXd::Zero(k, k);
        for (size_t t = 0; t < T; ++t) meat.noalias() += h_t[t] * h_t[t].transpose();
        for (int l = 1; l <= L && static_cast<size_t>(l) < T; ++l) {
            const double wl = 1.0 - static_cast<double>(l) / static_cast<double>(L + 1);
            Eigen::MatrixXd gl = Eigen::MatrixXd::Zero(k, k);
            for (size_t t = static_cast<size_t>(l); t < T; ++t) {
                gl.noalias() += h_t[t] * h_t[t - static_cast<size_t>(l)].transpose();
            }
            meat.noalias() += wl * (gl + gl.transpose());
        }
        meat *= (static_cast<double>(n) / df);
        return projectPsd(xtx_inv * meat * xtx_inv);
    }

    if ((vce == VceType::Cluster1Way || vce == VceType::Cluster2Way) && cluster1.size() == static_cast<size_t>(n)) {
        size_t g1 = 0;
        Eigen::MatrixXd m1 = clusterMeat(S, cluster1, g1);
        const double c1 = (g1 > 1) ? (static_cast<double>(g1) / static_cast<double>(g1 - 1)) *
                                         (static_cast<double>(n - 1) / df)
                                   : (static_cast<double>(n) / df);
        Eigen::MatrixXd V = c1 * (xtx_inv * m1 * xtx_inv);

        if (vce == VceType::Cluster2Way && cluster2.size() == static_cast<size_t>(n)) {
            size_t g2 = 0, g12 = 0;
            Eigen::MatrixXd m2 = clusterMeat(S, cluster2, g2);
            std::vector<int> inter_ids(static_cast<size_t>(n));
            std::map<std::pair<int, int>, int> imap;
            int next_id = 0;
            for (size_t i = 0; i < static_cast<size_t>(n); ++i) {
                auto [it, ins] = imap.emplace(std::make_pair(cluster1[i], cluster2[i]), next_id);
                if (ins) ++next_id;
                inter_ids[i] = it->second;
            }
            Eigen::MatrixXd m12 = clusterMeat(S, inter_ids, g12);
            const double c2 = (g2 > 1) ? (static_cast<double>(g2) / static_cast<double>(g2 - 1)) *
                                             (static_cast<double>(n - 1) / df)
                                       : (static_cast<double>(n) / df);
            const double c12 = (g12 > 1) ? (static_cast<double>(g12) / static_cast<double>(g12 - 1)) *
                                               (static_cast<double>(n - 1) / df)
                                         : (static_cast<double>(n) / df);
            V = projectPsd(V + c2 * (xtx_inv * m2 * xtx_inv) - c12 * (xtx_inv * m12 * xtx_inv));
        }
        return V;
    }

    // Fallback HC1
    return computeRobustVcov(X, resid, VceType::HC1, extra_absorbed_df);
}

WildBootstrapResult runWildClusterBootstrap(const Eigen::MatrixXd& X,
                                            const Eigen::VectorXd& y,
                                            const std::vector<int>& cluster_ids,
                                            int target_col_idx,
                                            int reps,
                                            uint64_t seed) {
    WildBootstrapResult res;
    const Eigen::Index n = X.rows();
    const Eigen::Index k = X.cols();
    if (n <= k + 2 || target_col_idx < 0 || target_col_idx >= k ||
        y.size() != n || cluster_ids.size() != static_cast<size_t>(n)) {
        return res;
    }

    const int B = std::clamp(reps, 99, 4999);
    res.reps = B;

    size_t G = 0;
    const auto gids = remapGroupIds(cluster_ids, G);
    if (G < 2) return res;

    const Eigen::MatrixXd xtx_inv = safePseudoInverse(X.transpose() * X);
    const Eigen::VectorXd b_unres = xtx_inv * (X.transpose() * y);
    const Eigen::VectorXd e_unres = y - X * b_unres;
    const Eigen::MatrixXd V_orig = computeRobustVcov(X, e_unres, VceType::Cluster1Way, 0, gids);
    if (V_orig(target_col_idx, target_col_idx) <= 1e-20) return res;
    res.orig_t_stat = b_unres(target_col_idx) / std::sqrt(V_orig(target_col_idx, target_col_idx));

    // Restricted model under H0: beta[target_col_idx] = 0 (Cameron-Gelbach-Miller WCR bootstrap)
    Eigen::MatrixXd X_res(n, k - 1);
    Eigen::Index dst_c = 0;
    for (Eigen::Index c = 0; c < k; ++c) {
        if (c == target_col_idx) continue;
        X_res.col(dst_c++) = X.col(c);
    }
    const Eigen::VectorXd b_res = safePseudoInverse(X_res.transpose() * X_res) * (X_res.transpose() * y);
    const Eigen::VectorXd y_hat_res = X_res * b_res;
    const Eigen::VectorXd e_res = y - y_hat_res;

    const Eigen::MatrixXd P_ols = xtx_inv * X.transpose();
    const double abs_t0 = std::abs(res.orig_t_stat);
    std::vector<int> exceed(static_cast<size_t>(B), 0);

    auto splitmix64 = [](uint64_t x) noexcept {
        x += 0x9E3779B97F4A7C15ULL;
        x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
        x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
        return x ^ (x >> 31);
    };

    parallelFor(0, static_cast<size_t>(B), [&](size_t b) {
        std::mt19937_64 rng(splitmix64(seed ^ (b * 0xD6E8FEB86659FD93ULL)));
        std::vector<double> w_g(G);
        for (size_t g = 0; g < G; ++g) w_g[g] = (rng() & 1ULL) ? 1.0 : -1.0;

        Eigen::VectorXd y_star(n);
        for (Eigen::Index i = 0; i < n; ++i) {
            y_star(i) = y_hat_res(i) + w_g[static_cast<size_t>(gids[static_cast<size_t>(i)])] * e_res(i);
        }
        const Eigen::VectorXd b_star = P_ols * y_star;
        const Eigen::VectorXd e_star = y_star - X * b_star;
        const Eigen::MatrixXd V_star = computeRobustVcov(X, e_star, VceType::Cluster1Way, 0, gids);
        const double v_jj = V_star(target_col_idx, target_col_idx);
        if (std::isfinite(v_jj) && v_jj > 1e-20) {
            const double t_star = std::abs(b_star(target_col_idx) / std::sqrt(v_jj));
            if (t_star >= abs_t0) exceed[b] = 1;
        }
    });

    int hits = 0;
    for (int v : exceed) hits += v;
    res.boot_p_value = static_cast<double>(hits + 1) / static_cast<double>(B + 1);
    res.ok = true;
    return res;
}

RegressionSpecResult fitRobustOls(const Eigen::VectorXd& y,
                                  const Eigen::MatrixXd& X_no_const,
                                  const std::string& dep_name,
                                  const std::vector<std::string>& x_names,
                                  VceType vce,
                                  const std::vector<int>& cluster1,
                                  const std::vector<int>& cluster2,
                                  int hac_lags) {
    RegressionSpecResult res;
    res.model_title = "OLS Regression";
    res.dep_var = dep_name;
    res.fe_spec = "None";
    res.vce_type = vce;
    res.vce_label = vceTypeLabel(vce);

    const Eigen::Index n = y.size();
    const Eigen::Index p = X_no_const.cols();
    if (n <= p + 2 || X_no_const.rows() != n || !y.allFinite() || !X_no_const.allFinite()) {
        res.error = "Insufficient finite observations for OLS regression.";
        return res;
    }

    const Eigen::MatrixXd X = prependIntercept(X_no_const, n);
    const auto ols = solveOls(X, y);
    if (!ols.ok) {
        res.error = "OLS matrix solve failed (collinear regressors).";
        return res;
    }

    res.vcov = computeRobustVcov(X, ols.residuals, vce, 0, cluster1, cluster2, hac_lags);
    std::vector<std::string> full_names;
    full_names.reserve(static_cast<size_t>(p + 1));
    full_names.push_back("_cons");
    for (Eigen::Index j = 0; j < p; ++j) {
        full_names.push_back(static_cast<size_t>(j) < x_names.size() ? x_names[static_cast<size_t>(j)] : ("x" + std::to_string(j + 1)));
    }
    populateCoefRows(res, ols.beta, res.vcov, full_names);

    res.n_obs = static_cast<size_t>(n);
    res.df_model = static_cast<int>(p);
    res.df_resid = static_cast<int>(n - p - 1);
    res.r_squared = ols.r_squared;
    res.adj_r_squared = ols.adj_r_squared;

    const double sse = ols.residuals.squaredNorm();
    const double s2_ml = std::max(sse / static_cast<double>(n), 1e-18);
    res.log_likelihood = -0.5 * static_cast<double>(n) * (std::log(2.0 * 3.14159265358979323846 * s2_ml) + 1.0);
    res.aic = 2.0 * static_cast<double>(p + 2) - 2.0 * res.log_likelihood;
    res.bic = std::log(static_cast<double>(n)) * static_cast<double>(p + 2) - 2.0 * res.log_likelihood;

    // Robust Wald F-test for joint significance of slope coefficients
    if (p > 0 && res.vcov.rows() == p + 1) {
        const Eigen::VectorXd b_sl = ols.beta.tail(p);
        const Eigen::MatrixXd V_sl = res.vcov.bottomRightCorner(p, p);
        const double wald = b_sl.transpose() * safePseudoInverse(V_sl) * b_sl;
        if (std::isfinite(wald) && wald >= 0.0) {
            res.f_or_chi2_stat = wald / static_cast<double>(p);
            res.f_or_chi2_pval = chiSquareSurvival(wald, static_cast<double>(p));
        }
    }

    if ((vce == VceType::Cluster1Way || vce == VceType::Cluster2Way || vce == VceType::DriscollKraay) &&
        cluster1.size() == static_cast<size_t>(n)) {
        size_t g = 0;
        remapGroupIds(cluster1, g);
        res.n_clusters = g;
    }

    res.fitted.assign(ols.fitted.data(), ols.fitted.data() + n);
    res.residuals.assign(ols.residuals.data(), ols.residuals.data() + n);
    res.ok = true;
    return res;
}

RegressionSpecResult fitPanelFixedEffects(const Eigen::VectorXd& y,
                                          const Eigen::MatrixXd& X_no_const,
                                          const std::string& dep_name,
                                          const std::vector<std::string>& x_names,
                                          const std::vector<int>& entity_ids,
                                          const std::vector<int>& time_ids,
                                          VceType vce) {
    RegressionSpecResult res;
    const Eigen::Index n = y.size();
    const Eigen::Index p = X_no_const.cols();
    if (n <= p + 4 || p == 0 || X_no_const.rows() != n || entity_ids.size() != static_cast<size_t>(n) ||
        !y.allFinite() || !X_no_const.allFinite()) {
        res.error = "Invalid panel dimensions or non-finite values for Fixed Effects.";
        return res;
    }

    size_t n_ent = 0, n_time = 0;
    const auto g1 = remapGroupIds(entity_ids, n_ent);
    std::vector<int> g2;
    const bool two_way = (time_ids.size() == static_cast<size_t>(n));
    if (two_way) g2 = remapGroupIds(time_ids, n_time);
    if (n_ent < 2) {
        res.error = "Fixed Effects requires at least 2 distinct panel entities.";
        return res;
    }

    const int absorbed_df = two_way ? static_cast<int>(n_ent + n_time - 1) : static_cast<int>(n_ent);
    if (static_cast<int>(n) <= static_cast<int>(p) + absorbed_df + 1) {
        res.error = "Insufficient degrees of freedom after absorbing fixed effects.";
        return res;
    }

    Eigen::MatrixXd M(n, p + 1);
    M.col(0) = y;
    M.rightCols(p) = X_no_const;
    // Sweep unobserved heterogeneity into the fixed effects via FWL alternating projections
    demeanTwoWay(M, g1, n_ent, g2, n_time);

    const Eigen::VectorXd y_dm = M.col(0);
    const Eigen::MatrixXd X_dm = M.rightCols(p);

    const Eigen::MatrixXd xtx_inv = safePseudoInverse(X_dm.transpose() * X_dm);
    const Eigen::VectorXd beta = xtx_inv * (X_dm.transpose() * y_dm);
    const Eigen::VectorXd resid = y_dm - X_dm * beta;
    if (!beta.allFinite() || !resid.allFinite()) {
        res.error = "Fixed Effects solve failed (regressors may be time-invariant).";
        return res;
    }

    const std::vector<int>& cl1 = (vce == VceType::DriscollKraay && two_way) ? g2 : g1;
    const std::vector<int>& cl2 = (vce == VceType::Cluster2Way && two_way) ? g2 : std::vector<int>{};
    res.vcov = computeRobustVcov(X_dm, resid, vce, absorbed_df, cl1, cl2);

    res.model_title = two_way ? "Panel Two-Way FE (reghdfe)" : "Panel Fixed Effects (xtreg, fe)";
    res.dep_var = dep_name;
    res.fe_spec = two_way ? ("Entity (" + std::to_string(n_ent) + ") + Time (" + std::to_string(n_time) + ")")
                          : ("Entity FE (" + std::to_string(n_ent) + ")");
    res.vce_type = vce;
    res.vce_label = vceTypeLabel(vce);
    res.n_obs = static_cast<size_t>(n);
    res.n_groups = n_ent;
    res.n_clusters = (vce == VceType::Cluster1Way || vce == VceType::Cluster2Way) ? n_ent : 0;
    res.df_model = static_cast<int>(p);
    res.df_resid = static_cast<int>(n) - static_cast<int>(p) - absorbed_df;

    populateCoefRows(res, beta, res.vcov, x_names);

    const double sst_within = y_dm.squaredNorm();
    const double sse = resid.squaredNorm();
    const double sst_total = (y.array() - y.mean()).square().sum();
    res.within_r_squared = (sst_within > 1e-18) ? std::clamp(1.0 - sse / sst_within, 0.0, 1.0) : 0.0;
    res.r_squared = (sst_total > 1e-18) ? std::clamp(1.0 - sse / sst_total, 0.0, 1.0) : 0.0;
    res.adj_r_squared = 1.0 - (1.0 - res.r_squared) * static_cast<double>(n - 1) / std::max(1.0, static_cast<double>(res.df_resid));

    const double wald = beta.transpose() * safePseudoInverse(res.vcov) * beta;
    if (std::isfinite(wald) && wald >= 0.0) {
        res.f_or_chi2_stat = wald / static_cast<double>(p);
        res.f_or_chi2_pval = chiSquareSurvival(wald, static_cast<double>(p));
    }

    res.fitted.resize(static_cast<size_t>(n));
    res.residuals.resize(static_cast<size_t>(n));
    for (Eigen::Index i = 0; i < n; ++i) {
        res.fitted[static_cast<size_t>(i)] = y(i) - resid(i);
        res.residuals[static_cast<size_t>(i)] = resid(i);
    }
    res.ok = true;
    return res;
}

RegressionSpecResult fitPanelRandomEffects(const Eigen::VectorXd& y,
                                           const Eigen::MatrixXd& X_no_const,
                                           const std::string& dep_name,
                                           const std::vector<std::string>& x_names,
                                           const std::vector<int>& entity_ids) {
    RegressionSpecResult res;
    const Eigen::Index n = y.size();
    const Eigen::Index p = X_no_const.cols();
    if (n <= p + 4 || p == 0 || X_no_const.rows() != n || entity_ids.size() != static_cast<size_t>(n) ||
        !y.allFinite() || !X_no_const.allFinite()) {
        res.error = "Invalid inputs for Panel Random Effects.";
        return res;
    }

    size_t G = 0;
    const auto gid = remapGroupIds(entity_ids, G);
    if (G <= static_cast<size_t>(p + 2)) {
        res.error = "Random Effects requires more entities than regressors + 2.";
        return res;
    }

    // 1. Within (FE) model for sigma_e^2 and Hausman benchmark
    const auto fe = fitPanelFixedEffects(y, X_no_const, dep_name, x_names, entity_ids, {}, VceType::Classical);
    if (!fe.ok) {
        res.error = "Random Effects failed during within step: " + fe.error;
        return res;
    }
    double sse_w = 0.0;
    for (double e : fe.residuals) sse_w += e * e;
    const double sigma_e2 = std::max(1e-14, sse_w / std::max(1.0, static_cast<double>(fe.df_resid)));

    // 2. Between regression on group means for Swamy-Arora sigma_u^2
    std::vector<double> cnt(G, 0.0);
    Eigen::VectorXd y_bar = Eigen::VectorXd::Zero(static_cast<Eigen::Index>(G));
    Eigen::MatrixXd X_bar = Eigen::MatrixXd::Zero(static_cast<Eigen::Index>(G), p);
    for (Eigen::Index i = 0; i < n; ++i) {
        const Eigen::Index g = gid[static_cast<size_t>(i)];
        cnt[static_cast<size_t>(g)] += 1.0;
        y_bar(g) += y(i);
        X_bar.row(g).noalias() += X_no_const.row(i);
    }
    double inv_t_sum = 0.0;
    for (size_t g = 0; g < G; ++g) {
        if (cnt[g] > 0.0) {
            y_bar(static_cast<Eigen::Index>(g)) /= cnt[g];
            X_bar.row(static_cast<Eigen::Index>(g)) /= cnt[g];
            inv_t_sum += 1.0 / cnt[g];
        }
    }
    const double t_harm = static_cast<double>(G) / std::max(inv_t_sum, 1e-12);
    const Eigen::MatrixXd Xb_int = prependIntercept(X_bar, static_cast<Eigen::Index>(G));
    const auto betw = solveOls(Xb_int, y_bar);
    const double s2_b = betw.ok ? betw.sigma2 : sigma_e2;
    const double sigma_u2 = std::max(0.0, s2_b - sigma_e2 / std::max(t_harm, 1.0));

    // 3. Quasi-demeaned GLS transformation: z* = z - theta_i * z_bar_i
    Eigen::VectorXd y_gls(n);
    Eigen::MatrixXd X_gls(n, p + 1);
    for (Eigen::Index i = 0; i < n; ++i) {
        const size_t g = static_cast<size_t>(gid[static_cast<size_t>(i)]);
        const double ti = cnt[g];
        const double theta_i = 1.0 - std::sqrt(sigma_e2 / (sigma_e2 + ti * sigma_u2));
        y_gls(i) = y(i) - theta_i * y_bar(static_cast<Eigen::Index>(g));
        X_gls(i, 0) = 1.0 - theta_i;
        X_gls.row(i).tail(p) = X_no_const.row(i) - theta_i * X_bar.row(static_cast<Eigen::Index>(g));
    }

    const auto gls = solveOls(X_gls, y_gls);
    if (!gls.ok) {
        res.error = "Random Effects GLS solve failed.";
        return res;
    }

    // Under the Swamy-Arora GLS transformation z* = z - theta_i * z_bar_i,
    // the transformed error has theoretical variance sigma_e^2. Using the shared
    // within variance sigma_e^2 (Stata xtreg, re / hausman sigmaless) guarantees
    // V_FE - V_RE is positive semidefinite in finite samples.
    const Eigen::MatrixXd V_re_gls = sigma_e2 * safePseudoInverse(X_gls.transpose() * X_gls);
    const Eigen::MatrixXd V_re = projectPsd(V_re_gls);
    std::vector<std::string> full_names = {"_cons"};
    for (Eigen::Index j = 0; j < p; ++j) {
        full_names.push_back(static_cast<size_t>(j) < x_names.size() ? x_names[static_cast<size_t>(j)] : ("x" + std::to_string(j + 1)));
    }
    res.vcov = V_re;
    populateCoefRows(res, gls.beta, V_re, full_names);

    // 4. Exact Hausman Specification Test: H = (b_FE - b_RE)^T (V_FE - V_RE)^+ (b_FE - b_RE) ~ chi2(p)
    Eigen::VectorXd b_fe(p);
    for (Eigen::Index j = 0; j < p; ++j) b_fe(j) = fe.coefs[static_cast<size_t>(j)].estimate;
    const Eigen::VectorXd b_re = gls.beta.tail(p);
    const Eigen::VectorXd diff = b_fe - b_re;
    const Eigen::MatrixXd V_diff = projectPsd(fe.vcov - V_re.bottomRightCorner(p, p));
    const double h_stat = diff.transpose() * safePseudoInverse(V_diff) * diff;
    if (std::isfinite(h_stat) && h_stat >= 0.0) {
        res.wu_hausman_stat = h_stat;
        res.wu_hausman_p = chiSquareSurvival(h_stat, static_cast<double>(p));
    }

    res.model_title = "Panel Random Effects (Swamy-Arora GLS)";
    res.dep_var = dep_name;
    res.fe_spec = "Random Effects (" + std::to_string(G) + " groups)";
    res.vce_type = VceType::Classical;
    res.vce_label = "GLS (Swamy-Arora)";
    res.n_obs = static_cast<size_t>(n);
    res.n_groups = G;
    res.df_model = static_cast<int>(p);
    res.df_resid = static_cast<int>(n - p - 1);
    res.r_squared = gls.r_squared;
    res.within_r_squared = fe.within_r_squared;

    const double rho_icc = sigma_u2 / std::max(sigma_u2 + sigma_e2, 1e-18);
    char note[128];
    std::snprintf(note, sizeof(note), "sigma_u=%.4f, sigma_e=%.4f, rho(ICC)=%.3f",
                  std::sqrt(sigma_u2), std::sqrt(sigma_e2), rho_icc);
    res.extra_note = note;
    res.ok = true;
    return res;
}

RegressionSpecResult fitIv2Sls(const Eigen::VectorXd& y,
                               const Eigen::MatrixXd& X_endog,
                               const Eigen::MatrixXd& X_exog,
                               const Eigen::MatrixXd& Z_excluded,
                               const std::string& dep_name,
                               const std::vector<std::string>& endog_names,
                               const std::vector<std::string>& exog_names,
                               VceType vce,
                               bool two_step_gmm,
                               const std::vector<int>& cluster_ids) {
    RegressionSpecResult res;
    const Eigen::Index n = y.size();
    const Eigen::Index k_en = X_endog.cols();
    const Eigen::Index k_ex = X_exog.cols();
    const Eigen::Index k_z  = Z_excluded.cols();
    const Eigen::Index k_tot = 1 + k_en + k_ex;
    const Eigen::Index l_tot = 1 + k_ex + k_z;

    if (n <= l_tot + 2 || k_en < 1 || k_z < k_en || X_endog.rows() != n || Z_excluded.rows() != n ||
        (k_ex > 0 && X_exog.rows() != n) || !y.allFinite() || !X_endog.allFinite() || !Z_excluded.allFinite()) {
        res.error = "IV/2SLS requires #excluded instruments >= #endogenous vars and finite observations.";
        return res;
    }

    // Build full regressor matrix X = [1, X_endog, X_exog] and full instrument matrix Z = [1, X_exog, Z_excluded]
    Eigen::MatrixXd X(n, k_tot);
    X.col(0).setOnes();
    X.middleCols(1, k_en) = X_endog;
    if (k_ex > 0) X.rightCols(k_ex) = X_exog;

    Eigen::MatrixXd Z(n, l_tot);
    Z.col(0).setOnes();
    if (k_ex > 0) Z.middleCols(1, k_ex) = X_exog;
    Z.rightCols(k_z) = Z_excluded;

    const Eigen::MatrixXd ztz_inv = safePseudoInverse(Z.transpose() * Z);
    const Eigen::MatrixXd X_hat = Z * (ztz_inv * (Z.transpose() * X));

    // Stage 2: beta_2SLS = (X_hat^T X_hat)^{-1} X_hat^T y
    const Eigen::MatrixXd A = X_hat.transpose() * X_hat;
    const Eigen::MatrixXd A_inv = safePseudoInverse(A);
    Eigen::VectorXd beta = A_inv * (X_hat.transpose() * y);
    // CRITICAL: residuals MUST use original X, never X_hat, unless you enjoy publishing wrong standard errors
    Eigen::VectorXd resid = y - X * beta;

    // Optional 2-step Efficient GMM weighting W = (Z^T diag(e^2) Z)^{-1}
    if (two_step_gmm && k_z > k_en) {
        Eigen::MatrixXd S_gmm = Z.transpose() * resid.array().square().matrix().asDiagonal() * Z;
        const Eigen::MatrixXd W = safePseudoInverse(S_gmm);
        const Eigen::MatrixXd xtz = X.transpose() * Z;
        const Eigen::MatrixXd gmm_mid = safePseudoInverse(xtz * W * xtz.transpose());
        const Eigen::VectorXd b_gmm = gmm_mid * (xtz * W * (Z.transpose() * y));
        if (b_gmm.allFinite()) {
            beta = b_gmm;
            resid = y - X * beta;
        }
    }

    // Sandwich VCE for 2SLS using X_hat as bread and true resid for meat
    res.vcov = computeRobustVcov(X_hat, resid, vce, 0, cluster_ids);

    // First-stage F-statistic (weak instrument check: Staiger-Stock wants > 10, Referee 2 wants > 100)
    {
        const Eigen::VectorXd x1 = X_endog.col(0);
        const auto fs_full = solveOls(Z, x1);
        Eigen::MatrixXd Z_red(n, 1 + k_ex);
        Z_red.col(0).setOnes();
        if (k_ex > 0) Z_red.rightCols(k_ex) = X_exog;
        const auto fs_red = solveOls(Z_red, x1);
        if (fs_full.ok && fs_red.ok) {
            const double sse_r = fs_red.residuals.squaredNorm();
            const double sse_u = fs_full.residuals.squaredNorm();
            const double df_u = std::max(1.0, static_cast<double>(n - l_tot));
            res.first_stage_f = ((sse_r - sse_u) / static_cast<double>(k_z)) / std::max(sse_u / df_u, 1e-18);
        }
    }

    // Overidentification test (Sargan / Hansen J) when strictly overidentified (k_z > k_en)
    if (k_z > k_en) {
        const Eigen::VectorXd zte = Z.transpose() * resid;
        Eigen::MatrixXd S_j;
        if (vce == VceType::Classical) {
            S_j = (resid.squaredNorm() / static_cast<double>(n)) * (Z.transpose() * Z);
        } else {
            S_j = Z.transpose() * resid.array().square().matrix().asDiagonal() * Z;
        }
        const double j_stat = zte.transpose() * safePseudoInverse(S_j) * zte;
        if (std::isfinite(j_stat) && j_stat >= 0.0) {
            res.sargan_hansen_j = j_stat;
            res.sargan_hansen_p = chiSquareSurvival(j_stat, static_cast<double>(k_z - k_en));
        }
    }

    // Wu-Hausman endogeneity test (control function: regress y on X and 1st-stage residuals v_hat)
    {
        Eigen::MatrixXd V_hat = X_endog - X_hat.middleCols(1, k_en);
        Eigen::MatrixXd X_cf(n, k_tot + k_en);
        X_cf.leftCols(k_tot) = X;
        X_cf.rightCols(k_en) = V_hat;
        const auto cf_ols = solveOls(X_cf, y);
        if (cf_ols.ok) {
            const Eigen::MatrixXd V_cf = computeRobustVcov(X_cf, cf_ols.residuals, VceType::HC1);
            const Eigen::VectorXd b_v = cf_ols.beta.tail(k_en);
            const double wh = b_v.transpose() * safePseudoInverse(V_cf.bottomRightCorner(k_en, k_en)) * b_v;
            if (std::isfinite(wh) && wh >= 0.0) {
                res.wu_hausman_stat = wh;
                res.wu_hausman_p = chiSquareSurvival(wh, static_cast<double>(k_en));
            }
        }
    }

    std::vector<std::string> full_names = {"_cons"};
    for (Eigen::Index j = 0; j < k_en; ++j) {
        full_names.push_back(static_cast<size_t>(j) < endog_names.size() ? endog_names[static_cast<size_t>(j)] : ("endog" + std::to_string(j + 1)));
    }
    for (Eigen::Index j = 0; j < k_ex; ++j) {
        full_names.push_back(static_cast<size_t>(j) < exog_names.size() ? exog_names[static_cast<size_t>(j)] : ("exog" + std::to_string(j + 1)));
    }
    populateCoefRows(res, beta, res.vcov, full_names);

    const double sst = (y.array() - y.mean()).square().sum();
    res.r_squared = (sst > 1e-18) ? (1.0 - resid.squaredNorm() / sst) : 0.0;
    res.model_title = (two_step_gmm && k_z > k_en) ? "IV 2-Step Efficient GMM" : "IV 2SLS (ivregress)";
    res.dep_var = dep_name;
    res.fe_spec = "None";
    res.vce_type = vce;
    res.vce_label = vceTypeLabel(vce);
    res.n_obs = static_cast<size_t>(n);
    res.df_model = static_cast<int>(k_en + k_ex);
    res.df_resid = static_cast<int>(n - k_tot);
    res.fitted.resize(static_cast<size_t>(n));
    res.residuals.assign(resid.data(), resid.data() + n);
    const Eigen::VectorXd yhat = X * beta;
    res.fitted.assign(yhat.data(), yhat.data() + n);
    res.ok = true;
    return res;
}

DidEventStudyResult fitDifferenceInDifferences(const Eigen::VectorXd& y,
                                               const std::vector<int>& treated,
                                               const std::vector<int>& post,
                                               const Eigen::MatrixXd& controls,
                                               const std::string& dep_name,
                                               const std::vector<std::string>& control_names,
                                               const std::vector<int>& entity_ids,
                                               const std::vector<int>& time_ids,
                                               const std::vector<int>& rel_time) {
    DidEventStudyResult out;
    const Eigen::Index n = y.size();
    const Eigen::Index nc = controls.cols();
    if (n < 12 || treated.size() != static_cast<size_t>(n) || post.size() != static_cast<size_t>(n) ||
        (nc > 0 && controls.rows() != n)) {
        out.error = "Invalid inputs for Difference-in-Differences.";
        return out;
    }

    const bool has_twfe = (entity_ids.size() == static_cast<size_t>(n) && time_ids.size() == static_cast<size_t>(n));
    if (has_twfe) {
        // Two-way FE DiD: Treat and Post are absorbed by entity + time FE, leaving Treat x Post + controls
        Eigen::MatrixXd X(n, 1 + nc);
        for (Eigen::Index i = 0; i < n; ++i) {
            X(i, 0) = (treated[static_cast<size_t>(i)] != 0 && post[static_cast<size_t>(i)] != 0) ? 1.0 : 0.0;
        }
        if (nc > 0) X.rightCols(nc) = controls;
        std::vector<std::string> names = {"Treated x Post (ATT)"};
        for (Eigen::Index c = 0; c < nc; ++c) {
            names.push_back(static_cast<size_t>(c) < control_names.size() ? control_names[static_cast<size_t>(c)] : ("ctrl" + std::to_string(c + 1)));
        }
        out.did_2x2 = fitPanelFixedEffects(y, X, dep_name, names, entity_ids, time_ids, VceType::Cluster1Way);
        if (!out.did_2x2.ok) {
            out.error = out.did_2x2.error;
            return out;
        }
        out.att_estimate = out.did_2x2.coefs[0].estimate;
        out.att_se = out.did_2x2.coefs[0].std_error;
        out.att_pvalue = out.did_2x2.coefs[0].p_value;
    } else {
        Eigen::MatrixXd X(n, 3 + nc);
        for (Eigen::Index i = 0; i < n; ++i) {
            const double tr = treated[static_cast<size_t>(i)] != 0 ? 1.0 : 0.0;
            const double po = post[static_cast<size_t>(i)] != 0 ? 1.0 : 0.0;
            X(i, 0) = tr;
            X(i, 1) = po;
            X(i, 2) = tr * po;
        }
        if (nc > 0) X.rightCols(nc) = controls;
        std::vector<std::string> names = {"Treated", "Post", "Treated x Post (ATT)"};
        for (Eigen::Index c = 0; c < nc; ++c) {
            names.push_back(static_cast<size_t>(c) < control_names.size() ? control_names[static_cast<size_t>(c)] : ("ctrl" + std::to_string(c + 1)));
        }
        out.did_2x2 = fitRobustOls(y, X, dep_name, names, VceType::HC1);
        if (!out.did_2x2.ok) {
            out.error = out.did_2x2.error;
            return out;
        }
        out.att_estimate = out.did_2x2.coefs[3].estimate;
        out.att_se = out.did_2x2.coefs[3].std_error;
        out.att_pvalue = out.did_2x2.coefs[3].p_value;
    }

    // Dynamic Event-Study Leads & Lags (relative to reference period k = -1)
    if (rel_time.size() == static_cast<size_t>(n)) {
        std::set<int> ks;
        for (size_t i = 0; i < static_cast<size_t>(n); ++i) {
            if (treated[i] != 0) {
                const int k = std::clamp(rel_time[i], -6, 6);
                ks.insert(k);
            }
        }
        std::vector<int> active_ks;
        for (int k : ks) {
            if (k != -1) active_ks.push_back(k);
        }
        if (active_ks.size() >= 2) {
            const Eigen::Index m = static_cast<Eigen::Index>(active_ks.size());
            Eigen::MatrixXd X_es(n, m + nc);
            X_es.setZero();
            for (Eigen::Index i = 0; i < n; ++i) {
                if (treated[static_cast<size_t>(i)] != 0) {
                    const int k = std::clamp(rel_time[static_cast<size_t>(i)], -6, 6);
                    for (Eigen::Index j = 0; j < m; ++j) {
                        if (active_ks[static_cast<size_t>(j)] == k) X_es(i, j) = 1.0;
                    }
                }
            }
            if (nc > 0) X_es.rightCols(nc) = controls;

            std::vector<std::string> es_names;
            for (int k : active_ks) es_names.push_back("Event t" + std::string(k >= 0 ? "+" : "") + std::to_string(k));
            for (Eigen::Index c = 0; c < nc; ++c) es_names.push_back("ctrl" + std::to_string(c + 1));

            const auto es_reg = has_twfe
                                    ? fitPanelFixedEffects(y, X_es, dep_name, es_names, entity_ids, time_ids, VceType::Cluster1Way)
                                    : fitRobustOls(y, X_es, dep_name, es_names, VceType::HC1);
            if (es_reg.ok) {
                const size_t offset = has_twfe ? 0 : 1;
                std::vector<Eigen::Index> pre_indices;
                for (size_t j = 0; j < active_ks.size(); ++j) {
                    const auto& c = es_reg.coefs[offset + j];
                    EventStudyPoint pt;
                    pt.rel_time = active_ks[j];
                    pt.estimate = c.estimate;
                    pt.std_error = c.std_error;
                    pt.ci_lo95 = c.ci_lo95;
                    pt.ci_hi95 = c.ci_hi95;
                    pt.p_value = c.p_value;
                    out.event_study.push_back(pt);
                    if (active_ks[j] < -1) pre_indices.push_back(static_cast<Eigen::Index>(offset + j));
                }
                EventStudyPoint ref_pt;
                ref_pt.rel_time = -1;
                ref_pt.is_reference = true;
                out.event_study.push_back(ref_pt);
                std::sort(out.event_study.begin(), out.event_study.end(),
                          [](const EventStudyPoint& a, const EventStudyPoint& b) { return a.rel_time < b.rel_time; });

                // Joint Wald pre-trend test: H0: parallel trends actually held before the policy arrived
                if (!pre_indices.empty() && es_reg.vcov.rows() > pre_indices.back()) {
                    const Eigen::Index np = static_cast<Eigen::Index>(pre_indices.size());
                    Eigen::VectorXd b_pre(np);
                    Eigen::MatrixXd V_pre(np, np);
                    for (Eigen::Index a = 0; a < np; ++a) {
                        b_pre(a) = es_reg.coefs[static_cast<size_t>(pre_indices[static_cast<size_t>(a)])].estimate;
                        for (Eigen::Index b = 0; b < np; ++b) {
                            V_pre(a, b) = es_reg.vcov(pre_indices[static_cast<size_t>(a)], pre_indices[static_cast<size_t>(b)]);
                        }
                    }
                    const double wald_pre = b_pre.transpose() * safePseudoInverse(V_pre) * b_pre;
                    if (std::isfinite(wald_pre) && wald_pre >= 0.0) {
                        out.pretrend_f_stat = wald_pre / static_cast<double>(np);
                        out.pretrend_p_value = chiSquareSurvival(wald_pre, static_cast<double>(np));
                    }
                }
            }
        }
    }

    out.ok = true;
    return out;
}

SharpRddResult fitSharpRdd(const std::vector<double>& y,
                           const std::vector<double>& running_x,
                           double cutoff,
                           double bandwidth) {
    SharpRddResult res;
    res.cutoff = cutoff;
    const size_t n = std::min(y.size(), running_x.size());
    if (n < 16 || !std::isfinite(cutoff)) {
        res.error = "Need at least 16 observations for Sharp RDD.";
        return res;
    }

    std::vector<double> rx, ry;
    rx.reserve(n);
    ry.reserve(n);
    for (size_t i = 0; i < n; ++i) {
        if (std::isfinite(y[i]) && std::isfinite(running_x[i])) {
            rx.push_back(running_x[i] - cutoff);
            ry.push_back(y[i]);
        }
    }
    const size_t m = rx.size();
    if (m < 16) {
        res.error = "Insufficient finite observations for Sharp RDD.";
        return res;
    }

    // Silverman / IK-style rule-of-thumb bandwidth if not supplied
    double mean_x = 0.0;
    for (double v : rx) mean_x += v;
    mean_x /= static_cast<double>(m);
    double var_x = 0.0;
    for (double v : rx) var_x += (v - mean_x) * (v - mean_x);
    const double sd_x = std::sqrt(std::max(var_x / static_cast<double>(m), 1e-12));
    double h = (bandwidth > 0.0 && std::isfinite(bandwidth))
                   ? bandwidth
                   : std::max(1.84 * sd_x * std::pow(static_cast<double>(m), -0.2), sd_x * 0.25);

    auto collectWindow = [&](double bw) {
        std::vector<size_t> idx;
        size_t nl = 0, nr = 0;
        for (size_t i = 0; i < m; ++i) {
            if (std::abs(rx[i]) <= bw) {
                idx.push_back(i);
                if (rx[i] < 0.0) ++nl;
                else ++nr;
            }
        }
        return std::tuple<std::vector<size_t>, size_t, size_t>{std::move(idx), nl, nr};
    };

    auto [win_idx, nl, nr] = collectWindow(h);
    // Widen the local window if observations are too sparse near the cutoff (and hope nobody bunched)
    for (int widen = 0; widen < 4 && (nl < 6 || nr < 6); ++widen) {
        h *= 1.5;
        std::tie(win_idx, nl, nr) = collectWindow(h);
    }
    if (nl < 4 || nr < 4) {
        res.error = "Not enough observations on both sides of the RDD cutoff.";
        return res;
    }
    res.bandwidth = h;
    res.n_left = nl;
    res.n_right = nr;

    // Local linear regression with triangular kernel K(u) = max(0, 1 - |u/h|):
    // Y = a + tau * D + b_L * (X - c) + b_diff * D * (X - c) + e
    const Eigen::Index nw = static_cast<Eigen::Index>(win_idx.size());
    Eigen::MatrixXd Xw(nw, 4);
    Eigen::VectorXd yw(nw);
    Eigen::VectorXd sw(nw);
    for (Eigen::Index r = 0; r < nw; ++r) {
        const size_t i = win_idx[static_cast<size_t>(r)];
        const double d = (rx[i] >= 0.0) ? 1.0 : 0.0;
        const double w = std::max(1e-6, 1.0 - std::abs(rx[i]) / h);
        const double sqw = std::sqrt(w);
        sw(r) = sqw;
        yw(r) = ry[i] * sqw;
        Xw(r, 0) = sqw;
        Xw(r, 1) = d * sqw;
        Xw(r, 2) = rx[i] * sqw;
        Xw(r, 3) = d * rx[i] * sqw;
    }

    const auto wls = solveOls(Xw, yw);
    if (!wls.ok) {
        res.error = "Sharp RDD local linear solve failed.";
        return res;
    }
    const Eigen::MatrixXd V = computeRobustVcov(Xw, wls.residuals, VceType::HC1);
    res.tau_estimate = wls.beta(1);
    res.std_error = std::sqrt(std::max(V(1, 1), 1e-18));
    res.z_stat = res.tau_estimate / res.std_error;
    res.p_value = twoSidedNormalPValue(res.z_stat);
    res.ci_lo95 = res.tau_estimate - kZ95 * res.std_error;
    res.ci_hi95 = res.tau_estimate + kZ95 * res.std_error;

    // Build binned means & local linear fitted lines left and right of cutoff for plotting
    constexpr int kBinsSide = 10;
    auto addSideBins = [&](double lo, double hi) {
        const double step = (hi - lo) / static_cast<double>(kBinsSide);
        for (int b = 0; b < kBinsSide; ++b) {
            const double a = lo + step * b;
            const double c = a + step;
            double sx = 0.0, sy = 0.0;
            int cnt = 0;
            for (size_t i = 0; i < m; ++i) {
                if (rx[i] >= a && (b + 1 == kBinsSide ? rx[i] <= c : rx[i] < c)) {
                    sx += rx[i] + cutoff;
                    sy += ry[i];
                    ++cnt;
                }
            }
            if (cnt > 0) {
                res.bin_x.push_back(sx / cnt);
                res.bin_y.push_back(sy / cnt);
            }
        }
    };
    addSideBins(-h, 0.0);
    addSideBins(0.0, h);

    constexpr int kLinePts = 24;
    for (int i = 0; i < kLinePts; ++i) {
        const double uL = -h + h * static_cast<double>(i) / static_cast<double>(kLinePts - 1);
        res.left_x.push_back(cutoff + uL);
        res.left_y.push_back(wls.beta(0) + wls.beta(2) * uL);

        const double uR = h * static_cast<double>(i) / static_cast<double>(kLinePts - 1);
        res.right_x.push_back(cutoff + uR);
        res.right_y.push_back(wls.beta(0) + wls.beta(1) + (wls.beta(2) + wls.beta(3)) * uR);
    }

    res.ok = true;
    return res;
}

PropensityScoreResult fitPropensityScoreIpw(const std::vector<double>& y,
                                            const std::vector<int>& treated,
                                            const Eigen::MatrixXd& X_cov,
                                            const std::vector<std::string>& cov_names) {
    PropensityScoreResult res;
    const size_t n = y.size();
    if (n < 16 || treated.size() != n || X_cov.rows() != static_cast<Eigen::Index>(n) || X_cov.cols() < 1) {
        res.error = "Invalid inputs for Propensity Score Matching / IPW.";
        return res;
    }

    res.logit_model = fitBinaryChoice(treated, X_cov, "Treated", cov_names, false);
    if (!res.logit_model.ok || res.logit_model.fitted.size() != n) {
        res.error = "Propensity score Logit fit failed: " + res.logit_model.error;
        return res;
    }

    // Trim propensity scores to [0.02, 0.98] so weak overlap does not turn IPW weights into leverage
    std::vector<double> ps(n);
    double w1_sum = 0.0, w0_sum = 0.0, y1_w = 0.0, y0_w = 0.0;
    double att_w0_sum = 0.0, att_y0_w = 0.0, att_y1_sum = 0.0;
    double ps_tr_sum = 0.0, ps_co_sum = 0.0;
    std::vector<size_t> tr_idx, co_idx;

    for (size_t i = 0; i < n; ++i) {
        if (!std::isfinite(y[i])) continue;
        ps[i] = std::clamp(res.logit_model.fitted[i], 0.02, 0.98);
        if (treated[i] != 0) {
            tr_idx.push_back(i);
            ps_tr_sum += ps[i];
            const double w1 = 1.0 / ps[i];
            w1_sum += w1;
            y1_w += w1 * y[i];
            att_y1_sum += y[i];
        } else {
            co_idx.push_back(i);
            ps_co_sum += ps[i];
            const double w0 = 1.0 / (1.0 - ps[i]);
            w0_sum += w0;
            y0_w += w0 * y[i];
            const double wa = ps[i] / (1.0 - ps[i]);
            att_w0_sum += wa;
            att_y0_w += wa * y[i];
        }
    }

    if (tr_idx.size() < 4 || co_idx.size() < 4) {
        res.error = "Need at least 4 treated and 4 control observations for PSM/IPW.";
        return res;
    }
    res.n_treated = tr_idx.size();
    res.n_control = co_idx.size();
    res.mean_ps_treated = ps_tr_sum / static_cast<double>(res.n_treated);
    res.mean_ps_control = ps_co_sum / static_cast<double>(res.n_control);

    const double mu1 = y1_w / w1_sum;
    const double mu0 = y0_w / w0_sum;
    res.ate_ipw = mu1 - mu0;
    res.att_ipw = (att_y1_sum / static_cast<double>(res.n_treated)) - (att_y0_w / std::max(att_w0_sum, 1e-12));

    // Influence-function SE for Hajek IPW ATE
    double if_sq = 0.0;
    for (size_t i = 0; i < n; ++i) {
        if (!std::isfinite(y[i])) continue;
        const double d = (treated[i] != 0) ? 1.0 : 0.0;
        const double psi = (d * (y[i] - mu1) / ps[i]) - ((1.0 - d) * (y[i] - mu0) / (1.0 - ps[i]));
        if_sq += psi * psi;
    }
    res.ate_ipw_se = std::sqrt(if_sq) / static_cast<double>(res.n_treated + res.n_control);
    res.ate_ipw_p = (res.ate_ipw_se > 1e-15) ? twoSidedNormalPValue(res.ate_ipw / res.ate_ipw_se) : 1.0;

    // 1-to-1 Nearest-Neighbor Propensity Score Matching (ATT)
    double nn_sum = 0.0, nn_sq = 0.0;
    for (size_t ti : tr_idx) {
        size_t best_c = co_idx.front();
        double best_d = std::abs(ps[ti] - ps[best_c]);
        for (size_t ci : co_idx) {
            const double d = std::abs(ps[ti] - ps[ci]);
            if (d < best_d) { best_d = d; best_c = ci; }
        }
        const double diff = y[ti] - y[best_c];
        nn_sum += diff;
        nn_sq += diff * diff;
    }
    res.att_nn_match = nn_sum / static_cast<double>(res.n_treated);
    const double nn_var = std::max(0.0, nn_sq / static_cast<double>(res.n_treated) - res.att_nn_match * res.att_nn_match);
    res.att_nn_se = std::sqrt(nn_var / static_cast<double>(res.n_treated));
    res.ok = true;
    return res;
}

} // namespace fiskal::quant
