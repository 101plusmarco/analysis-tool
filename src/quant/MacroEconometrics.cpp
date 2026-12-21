#include "quant/MacroEconometrics.h"

#include "quant/MathUtils.h"
#include "quant/ParallelFor.h"
#include "quant/StataEconometrics.h"
#include "quant/VolatilityModels.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <numeric>
#include <random>

namespace fiskal::quant {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kZ90 = 1.6448536269514722;
constexpr double kZ95 = 1.9599639845400540;

struct VarCoreFit {
    Eigen::VectorXd intercept;
    std::vector<Eigen::MatrixXd> A;
    Eigen::MatrixXd resid;
    Eigen::MatrixXd sigma_u;
    Eigen::MatrixXd cholesky_P;
    bool ok = false;
};

VarCoreFit estimateVarCore(const Eigen::MatrixXd& Y, int p) {
    VarCoreFit fit;
    const Eigen::Index T = Y.rows();
    const Eigen::Index K = Y.cols();
    if (T <= p + K * p + 2 || K < 1 || p < 1) return fit;

    const Eigen::Index Teff = T - p;
    const Eigen::Index ncols = 1 + K * p;

    Eigen::MatrixXd Z(Teff, ncols);
    Eigen::MatrixXd Ydep(Teff, K);
    for (Eigen::Index t = 0; t < Teff; ++t) {
        Z(t, 0) = 1.0;
        for (int lag = 1; lag <= p; ++lag) {
            Z.block(t, 1 + (lag - 1) * K, 1, K) = Y.row(t + p - lag);
        }
        Ydep.row(t) = Y.row(t + p);
    }

    Eigen::ColPivHouseholderQR<Eigen::MatrixXd> qr(Z);
    if (qr.rank() < 1) return fit;

    Eigen::MatrixXd B = qr.solve(Ydep); // ncols x K
    if (!B.allFinite()) return fit;

    fit.intercept = B.row(0).transpose();
    fit.A.resize(static_cast<size_t>(p));
    for (int lag = 0; lag < p; ++lag) {
        // Y_t' = c' + sum Y_{t-lag}' * B_lag => Y_t = c + sum B_lag' * Y_{t-lag}
        fit.A[static_cast<size_t>(lag)] = B.block(1 + lag * K, 0, K, K).transpose();
    }

    fit.resid = Ydep - Z * B;
    const double df = std::max(1.0, static_cast<double>(Teff - ncols));
    fit.sigma_u = (fit.resid.transpose() * fit.resid) / df;
    fit.sigma_u = 0.5 * (fit.sigma_u + fit.sigma_u.transpose());

    Eigen::LLT<Eigen::MatrixXd> llt(fit.sigma_u);
    if (llt.info() != Eigen::Success) {
        // Residual covariance lost positive definiteness; nudge the diagonal before Cholesky protests
        Eigen::MatrixXd reg = fit.sigma_u + 1e-8 * Eigen::MatrixXd::Identity(K, K);
        llt.compute(reg);
    }
    if (llt.info() != Eigen::Success) return fit;
    fit.cholesky_P = llt.matrixL();
    fit.ok = true;
    return fit;
}

std::vector<Eigen::MatrixXd> computeMaMatrices(const std::vector<Eigen::MatrixXd>& A, int K, int H) {
    const int p = static_cast<int>(A.size());
    std::vector<Eigen::MatrixXd> Phi(static_cast<size_t>(H + 1), Eigen::MatrixXd::Zero(K, K));
    Phi[0] = Eigen::MatrixXd::Identity(K, K);
    for (int h = 1; h <= H; ++h) {
        Eigen::MatrixXd acc = Eigen::MatrixXd::Zero(K, K);
        for (int j = 1; j <= std::min(p, h); ++j) {
            acc.noalias() += A[static_cast<size_t>(j - 1)] * Phi[static_cast<size_t>(h - j)];
        }
        Phi[static_cast<size_t>(h)] = acc;
    }
    return Phi;
}

double quantileSorted(std::vector<double>& vals, double q) {
    if (vals.empty()) return 0.0;
    std::sort(vals.begin(), vals.end());
    const double pos = std::clamp(q, 0.0, 1.0) * static_cast<double>(vals.size() - 1);
    const size_t lo = static_cast<size_t>(std::floor(pos));
    const size_t hi = std::min(vals.size() - 1, lo + 1);
    const double w = pos - static_cast<double>(lo);
    return vals[lo] * (1.0 - w) + vals[hi] * w;
}

} // namespace

VarResult fitVarModel(const Eigen::MatrixXd& Y,
                      const std::vector<std::string>& var_names,
                      int lags,
                      int horizon,
                      int bootstrap_reps,
                      uint64_t seed) {
    VarResult out;
    out.var_names = var_names;
    out.lags = std::clamp(lags, 1, 12);
    out.horizon = std::clamp(horizon, 1, 60);

    const Eigen::Index T = Y.rows();
    const Eigen::Index K = Y.cols();
    if (K < 2) {
        out.error = "VAR requires at least 2 endogenous variables.";
        return out;
    }
    if (static_cast<Eigen::Index>(var_names.size()) != K) {
        out.var_names.resize(static_cast<size_t>(K));
        for (Eigen::Index k = 0; k < K; ++k) {
            if (out.var_names[static_cast<size_t>(k)].empty()) {
                out.var_names[static_cast<size_t>(k)] = "Y" + std::to_string(k + 1);
            }
        }
    }
    if (T <= out.lags + K * out.lags + 4) {
        out.error = "Insufficient observations for VAR(" + std::to_string(out.lags) + ") with " +
                    std::to_string(K) + " variables.";
        return out;
    }

    const VarCoreFit fit = estimateVarCore(Y, out.lags);
    if (!fit.ok) {
        out.error = "VAR estimation failed (rank-deficient or singular covariance).";
        return out;
    }

    const Eigen::Index Teff = T - out.lags;
    out.n_obs = static_cast<size_t>(Teff);
    out.intercept = fit.intercept;
    out.A = fit.A;
    out.sigma_u = fit.sigma_u;
    out.cholesky_P = fit.cholesky_P;

    // Equation-level R^2
    out.eq_r_squared.resize(static_cast<size_t>(K), 0.0);
    for (Eigen::Index k = 0; k < K; ++k) {
        Eigen::VectorXd yk = Y.block(out.lags, k, Teff, 1);
        const double mean_k = yk.mean();
        const double tss = (yk.array() - mean_k).square().sum();
        const double rss = fit.resid.col(k).squaredNorm();
        out.eq_r_squared[static_cast<size_t>(k)] = (tss > 1e-18) ? std::max(0.0, 1.0 - rss / tss) : 0.0;
    }

    // Companion matrix eigenvalues for stability check
    const Eigen::Index Kp = K * out.lags;
    Eigen::MatrixXd comp = Eigen::MatrixXd::Zero(Kp, Kp);
    for (int j = 0; j < out.lags; ++j) {
        comp.block(0, j * K, K, K) = fit.A[static_cast<size_t>(j)];
    }
    if (out.lags > 1) {
        comp.block(K, 0, Kp - K, Kp - K) = Eigen::MatrixXd::Identity(Kp - K, Kp - K);
    }
    Eigen::EigenSolver<Eigen::MatrixXd> es(comp, false);
    double max_mod = 0.0;
    if (es.info() == Eigen::Success) {
        const auto ev = es.eigenvalues();
        for (Eigen::Index i = 0; i < ev.size(); ++i) {
            max_mod = std::max(max_mod, std::abs(ev[i]));
        }
    }
    // Companion roots inside the unit circle; otherwise every shock is permanent and the IRF leaves the chart
    out.max_companion_modulus = max_mod;
    out.is_stable = (max_mod < 1.0 - 1e-9);

    // Gaussian log-likelihood & information criteria (using MLE Sigma = U'U / Teff)
    Eigen::MatrixXd sigma_mle = (fit.resid.transpose() * fit.resid) / static_cast<double>(Teff);
    sigma_mle = 0.5 * (sigma_mle + sigma_mle.transpose());
    Eigen::LDLT<Eigen::MatrixXd> ldlt(sigma_mle);
    double log_det = 0.0;
    const auto D = ldlt.vectorD();
    for (Eigen::Index i = 0; i < D.size(); ++i) {
        log_det += std::log(std::max(1e-18, D[i]));
    }
    const double dTeff = static_cast<double>(Teff);
    const double dK = static_cast<double>(K);
    out.log_likelihood = -0.5 * dTeff * (dK * std::log(2.0 * kPi) + log_det + dK);
    const double n_params_per_eq = 1.0 + dK * static_cast<double>(out.lags);
    const double total_params = dK * n_params_per_eq;
    out.aic = log_det + 2.0 * total_params / dTeff;
    out.bic = log_det + std::log(dTeff) * total_params / dTeff;
    out.hqic = log_det + 2.0 * std::log(std::max(2.0, std::log(dTeff))) * total_params / dTeff;

    // Orthogonalized IRFs: Theta_h = Phi_h * P (1-std-dev Cholesky shock)
    const int H = out.horizon;
    const auto Phi = computeMaMatrices(fit.A, static_cast<int>(K), H);
    std::vector<Eigen::MatrixXd> Theta(static_cast<size_t>(H + 1));
    for (int h = 0; h <= H; ++h) {
        Theta[static_cast<size_t>(h)] = Phi[static_cast<size_t>(h)] * fit.cholesky_P;
    }

    out.irfs.resize(static_cast<size_t>(K * K));
    for (int s = 0; s < K; ++s) {
        for (int r = 0; r < K; ++r) {
            IrfSeries& series = out.irfs[static_cast<size_t>(s * K + r)];
            series.shock_idx = s;
            series.response_idx = r;
            series.point.resize(static_cast<size_t>(H + 1), 0.0);
            series.lo90.resize(static_cast<size_t>(H + 1), 0.0);
            series.hi90.resize(static_cast<size_t>(H + 1), 0.0);
            for (int h = 0; h <= H; ++h) {
                const double val = Theta[static_cast<size_t>(h)](r, s);
                series.point[static_cast<size_t>(h)] = val;
                series.lo90[static_cast<size_t>(h)] = val;
                series.hi90[static_cast<size_t>(h)] = val;
            }
        }
    }

    // Forecast Error Variance Decomposition (FEVD)
    out.fevd.resize(static_cast<size_t>(H + 1), Eigen::MatrixXd::Zero(K, K));
    Eigen::MatrixXd cum_sq = Eigen::MatrixXd::Zero(K, K);
    for (int h = 0; h <= H; ++h) {
        cum_sq.array() += Theta[static_cast<size_t>(h)].array().square();
        Eigen::MatrixXd share = Eigen::MatrixXd::Zero(K, K);
        for (int r = 0; r < K; ++r) {
            const double row_sum = cum_sq.row(r).sum();
            if (row_sum > 1e-18) {
                share.row(r) = cum_sq.row(r) / row_sum;
            } else {
                share(r, r) = 1.0;
            }
        }
        out.fevd[static_cast<size_t>(h)] = share;
    }

    // Multi-core residual bootstrap for 90% IRF confidence bands
    const int B = std::clamp(bootstrap_reps, 0, 1000);
    if (B >= 20) {
        Eigen::MatrixXd centered_resid = fit.resid;
        centered_resid.rowwise() -= centered_resid.colwise().mean();

        // Store per-replication Theta[h](r, s) flat: B x (H+1)*K*K
        const size_t stride = static_cast<size_t>((H + 1) * K * K);
        std::vector<double> boot_buf(static_cast<size_t>(B) * stride, std::numeric_limits<double>::quiet_NaN());

        parallelFor(0, static_cast<size_t>(B), [&](size_t b) {
            std::mt19937_64 rng(seed + 0x9E3779B97F4A7C15ULL * (b + 1));
            std::uniform_int_distribution<Eigen::Index> dist(0, Teff - 1);

            Eigen::MatrixXd Ysim(T, K);
            Ysim.topRows(out.lags) = Y.topRows(out.lags);
            bool hyperinflated = false;
            for (Eigen::Index t = out.lags; t < T; ++t) {
                Eigen::VectorXd yt = fit.intercept;
                for (int lag = 1; lag <= out.lags; ++lag) {
                    yt.noalias() += fit.A[static_cast<size_t>(lag - 1)] * Ysim.row(t - lag).transpose();
                }
                yt.noalias() += centered_resid.row(dist(rng)).transpose();
                // Discard explosive bootstrap draws before the simulated macroeconomy hyperinflates
                if (!yt.allFinite() || yt.cwiseAbs().maxCoeff() > 1e12) {
                    hyperinflated = true;
                    break;
                }
                Ysim.row(t) = yt.transpose();
            }
            if (hyperinflated) return;

            const VarCoreFit bfit = estimateVarCore(Ysim, out.lags);
            if (!bfit.ok) return;
            const auto bPhi = computeMaMatrices(bfit.A, static_cast<int>(K), H);
            const size_t base = b * stride;
            for (int h = 0; h <= H; ++h) {
                Eigen::MatrixXd bTheta = bPhi[static_cast<size_t>(h)] * bfit.cholesky_P;
                for (int s = 0; s < K; ++s) {
                    for (int r = 0; r < K; ++r) {
                        const size_t idx = base + static_cast<size_t>((s * K + r) * (H + 1) + h);
                        boot_buf[idx] = bTheta(r, s);
                    }
                }
            }
        });

        std::vector<double> col;
        col.reserve(static_cast<size_t>(B));
        for (int s = 0; s < K; ++s) {
            for (int r = 0; r < K; ++r) {
                IrfSeries& series = out.irfs[static_cast<size_t>(s * K + r)];
                for (int h = 0; h <= H; ++h) {
                    col.clear();
                    for (int b = 0; b < B; ++b) {
                        const double v = boot_buf[static_cast<size_t>(b) * stride +
                                                  static_cast<size_t>((s * K + r) * (H + 1) + h)];
                        if (std::isfinite(v)) col.push_back(v);
                    }
                    if (col.size() >= 10) {
                        series.lo90[static_cast<size_t>(h)] = quantileSorted(col, 0.05);
                        series.hi90[static_cast<size_t>(h)] = quantileSorted(col, 0.95);
                    }
                }
            }
        }
    }

    out.ok = true;
    return out;
}

JohansenResult runJohansenTest(const Eigen::MatrixXd& Y,
                               const std::vector<std::string>& var_names,
                               int lags) {
    JohansenResult out;
    out.var_names = var_names;
    out.lags = std::clamp(lags, 1, 10);

    const Eigen::Index T = Y.rows();
    const Eigen::Index K = Y.cols();
    if (K < 2) {
        out.error = "Johansen test requires at least 2 series.";
        return out;
    }
    if (K > 10) {
        out.error = "Johansen test supports up to 10 series.";
        return out;
    }
    if (static_cast<Eigen::Index>(out.var_names.size()) != K) {
        out.var_names.resize(static_cast<size_t>(K));
        for (Eigen::Index k = 0; k < K; ++k) {
            if (out.var_names[static_cast<size_t>(k)].empty()) {
                out.var_names[static_cast<size_t>(k)] = "Y" + std::to_string(k + 1);
            }
        }
    }

    const int p = out.lags;
    const Eigen::Index Teff = T - p;
    const Eigen::Index n_reg = 1 + (p - 1) * K;
    if (Teff <= n_reg + K + 4) {
        out.error = "Insufficient observations for Johansen cointegration test.";
        return out;
    }

    // Build dY_t, Y_{t-1}, and Z_t = [1, dY_{t-1}, ..., dY_{t-p+1}]
    Eigen::MatrixXd dY_all = Y.bottomRows(T - 1) - Y.topRows(T - 1); // row t-1 holds Y_t - Y_{t-1}
    Eigen::MatrixXd dY0(Teff, K);
    Eigen::MatrixXd Y1(Teff, K);
    Eigen::MatrixXd Z(Teff, n_reg);

    for (Eigen::Index i = 0; i < Teff; ++i) {
        const Eigen::Index t = i + p; // index in Y
        dY0.row(i) = dY_all.row(t - 1);
        Y1.row(i) = Y.row(t - 1);
        Z(i, 0) = 1.0;
        for (int j = 1; j < p; ++j) {
            Z.block(i, 1 + (j - 1) * K, 1, K) = dY_all.row(t - 1 - j);
        }
    }

    Eigen::ColPivHouseholderQR<Eigen::MatrixXd> qr(Z);
    Eigen::MatrixXd R0 = dY0 - Z * qr.solve(dY0);
    Eigen::MatrixXd R1 = Y1 - Z * qr.solve(Y1);

    const double invT = 1.0 / static_cast<double>(Teff);
    Eigen::MatrixXd S00 = (R0.transpose() * R0) * invT;
    Eigen::MatrixXd S11 = (R1.transpose() * R1) * invT;
    Eigen::MatrixXd S01 = (R0.transpose() * R1) * invT;
    Eigen::MatrixXd S10 = S01.transpose();

    // Small ridge so near-collinear macro aggregates do not sink the generalized eigensolver
    S00 = 0.5 * (S00 + S00.transpose()) + 1e-10 * Eigen::MatrixXd::Identity(K, K);
    S11 = 0.5 * (S11 + S11.transpose()) + 1e-10 * Eigen::MatrixXd::Identity(K, K);

    Eigen::MatrixXd S00_inv = S00.ldlt().solve(Eigen::MatrixXd::Identity(K, K));
    Eigen::MatrixXd M = S10 * S00_inv * S01;
    M = 0.5 * (M + M.transpose());

    Eigen::GeneralizedSelfAdjointEigenSolver<Eigen::MatrixXd> ges(M, S11);
    if (ges.info() != Eigen::Success) {
        out.error = "Johansen canonical correlation eigensolver failed.";
        return out;
    }

    // Sort eigenvalues descending
    std::vector<Eigen::Index> order(static_cast<size_t>(K));
    std::iota(order.begin(), order.end(), 0);
    const Eigen::VectorXd evals = ges.eigenvalues();
    std::sort(order.begin(), order.end(), [&](Eigen::Index a, Eigen::Index b) {
        return evals[a] > evals[b];
    });

    // Osterwald-Lenum (1992) Table 1 (Case 3: unrestricted constant), 5% critical values for m = K - r in 1..10
    static constexpr double kTraceCrit5[11] = {
        0.0, 3.76, 15.41, 29.68, 47.21, 68.52, 94.15, 124.24, 156.00, 192.89, 233.13
    };
    static constexpr double kMaxEigCrit5[11] = {
        0.0, 3.76, 14.07, 20.97, 27.07, 33.46, 39.37, 45.28, 51.42, 57.12, 62.81
    };

    out.n_obs = static_cast<size_t>(Teff);
    out.coint_vectors.resize(K, K);
    std::vector<double> lam(static_cast<size_t>(K), 0.0);
    for (Eigen::Index i = 0; i < K; ++i) {
        lam[static_cast<size_t>(i)] = std::clamp(evals[order[static_cast<size_t>(i)]], 0.0, 1.0 - 1e-12);
        Eigen::VectorXd vec = ges.eigenvectors().col(order[static_cast<size_t>(i)]);
        if (std::abs(vec[0]) > 1e-12) vec /= vec[0];
        out.coint_vectors.col(i) = vec;
    }

    out.rows.clear();
    out.estimated_rank_trace = 0;
    out.estimated_rank_maxeig = 0;
    bool trace_stopped = false;
    bool maxeig_stopped = false;
    for (int r = 0; r < static_cast<int>(K); ++r) {
        JohansenRow row;
        row.rank_r = r;
        row.eigenvalue = lam[static_cast<size_t>(r)];
        double trace = 0.0;
        for (int j = r; j < static_cast<int>(K); ++j) {
            trace += -static_cast<double>(Teff) * std::log(1.0 - lam[static_cast<size_t>(j)]);
        }
        row.trace_stat = trace;
        row.max_eig_stat = -static_cast<double>(Teff) * std::log(1.0 - lam[static_cast<size_t>(r)]);
        const int m = static_cast<int>(K) - r;
        row.trace_crit_5pct = kTraceCrit5[std::clamp(m, 1, 10)];
        row.max_eig_crit_5pct = kMaxEigCrit5[std::clamp(m, 1, 10)];
        row.trace_reject = (row.trace_stat > row.trace_crit_5pct);
        row.max_eig_reject = (row.max_eig_stat > row.max_eig_crit_5pct);
        if (!trace_stopped) {
            if (row.trace_reject) out.estimated_rank_trace = r + 1;
            else trace_stopped = true;
        }
        if (!maxeig_stopped) {
            if (row.max_eig_reject) out.estimated_rank_maxeig = r + 1;
            else maxeig_stopped = true;
        }
        out.rows.push_back(row);
    }

    out.ok = true;
    return out;
}

LocalProjectionResult fitLocalProjections(const std::vector<double>& response_y,
                                          const std::vector<double>& shock_x,
                                          const Eigen::MatrixXd& extra_controls,
                                          const std::string& response_name,
                                          const std::string& shock_name,
                                          int max_horizon,
                                          int lags,
                                          bool one_sd_shock) {
    LocalProjectionResult out;
    out.response_var = response_name;
    out.shock_var = shock_name;
    out.lags = std::clamp(lags, 1, 8);
    out.max_horizon = std::clamp(max_horizon, 1, 40);
    out.one_sd_shock = one_sd_shock;

    const size_t n = std::min(response_y.size(), shock_x.size());
    const Eigen::Index k_extra = (extra_controls.rows() == static_cast<Eigen::Index>(n)) ? extra_controls.cols() : 0;
    const int p = out.lags;
    if (n < static_cast<size_t>(p + out.max_horizon + 12)) {
        out.error = "Insufficient observations for Jorda Local Projections.";
        return out;
    }

    // Columns of X: [1, shock_t, shock_{t-1..t-p}, y_{t-1..t-p}, controls_{t-1..t-p}]
    const Eigen::Index ncols = 2 + 2 * p + k_extra * p;

    // For 1-SD shock scaling, compute the 1-SD innovation (residual) standard deviation of shock_x
    // residualized on the exact same LP lags and controls [1, shock_{t-1..t-p}, y_{t-1..t-p}, controls_{t-1..t-p}],
    // matching VAR(p) 1-SD innovation IRFs directly.
    double scale = 1.0;
    if (one_sd_shock) {
        std::vector<size_t> innov_t;
        innov_t.reserve(n - static_cast<size_t>(p));
        for (size_t t = static_cast<size_t>(p); t < n; ++t) {
            bool good = std::isfinite(shock_x[t]);
            for (int l = 1; l <= p && good; ++l) {
                if (!std::isfinite(shock_x[t - static_cast<size_t>(l)]) ||
                    !std::isfinite(response_y[t - static_cast<size_t>(l)])) {
                    good = false;
                }
                for (Eigen::Index c = 0; c < k_extra && good; ++c) {
                    if (!std::isfinite(extra_controls(static_cast<Eigen::Index>(t - static_cast<size_t>(l)), c))) {
                        good = false;
                    }
                }
            }
            if (good) innov_t.push_back(t);
        }

        const Eigen::Index m_in = static_cast<Eigen::Index>(innov_t.size());
        const Eigen::Index k_ctrl = ncols - 1;
        bool got_innov_sd = false;
        if (m_in > k_ctrl + 2) {
            Eigen::VectorXd x_dep(m_in);
            Eigen::MatrixXd X_ctrl(m_in, k_ctrl);
            for (Eigen::Index i = 0; i < m_in; ++i) {
                const size_t t = innov_t[static_cast<size_t>(i)];
                x_dep[i] = shock_x[t];
                Eigen::Index col = 0;
                X_ctrl(i, col++) = 1.0;
                for (int l = 1; l <= p; ++l) X_ctrl(i, col++) = shock_x[t - static_cast<size_t>(l)];
                for (int l = 1; l <= p; ++l) X_ctrl(i, col++) = response_y[t - static_cast<size_t>(l)];
                for (int l = 1; l <= p; ++l) {
                    for (Eigen::Index c = 0; c < k_extra; ++c) {
                        X_ctrl(i, col++) = extra_controls(static_cast<Eigen::Index>(t - static_cast<size_t>(l)), c);
                    }
                }
            }
            const OlsResult shock_ols = solveOls(X_ctrl, x_dep);
            if (shock_ols.ok && std::isfinite(shock_ols.sigma2) && shock_ols.sigma2 > 1e-24) {
                scale = std::sqrt(shock_ols.sigma2);
                got_innov_sd = true;
            }
        }
        if (!got_innov_sd) {
            double sum = 0.0;
            size_t cnt = 0;
            for (size_t i = 0; i < n; ++i) {
                if (std::isfinite(shock_x[i])) {
                    sum += shock_x[i];
                    ++cnt;
                }
            }
            if (cnt >= 2) {
                const double mean = sum / static_cast<double>(cnt);
                double sq = 0.0;
                for (size_t i = 0; i < n; ++i) {
                    if (std::isfinite(shock_x[i])) {
                        const double d = shock_x[i] - mean;
                        sq += d * d;
                    }
                }
                const double sd = std::sqrt(sq / static_cast<double>(cnt - 1));
                if (std::isfinite(sd) && sd > 1e-12) {
                    scale = sd;
                }
            }
        }
    }
    out.shock_scale = scale;

    const int H = out.max_horizon;
    out.horizons.reserve(static_cast<size_t>(H + 1));
    out.beta.reserve(static_cast<size_t>(H + 1));
    out.se.reserve(static_cast<size_t>(H + 1));
    out.lo90.reserve(static_cast<size_t>(H + 1));
    out.hi90.reserve(static_cast<size_t>(H + 1));
    out.lo95.reserve(static_cast<size_t>(H + 1));
    out.hi95.reserve(static_cast<size_t>(H + 1));

    for (int h = 0; h <= H; ++h) {
        const size_t t_start = static_cast<size_t>(p);
        const size_t t_end = n - static_cast<size_t>(h);
        if (t_end <= t_start + static_cast<size_t>(ncols) + 2) break;

        std::vector<size_t> valid_t;
        valid_t.reserve(t_end - t_start);
        for (size_t t = t_start; t < t_end; ++t) {
            bool good = std::isfinite(response_y[t + static_cast<size_t>(h)]) && std::isfinite(shock_x[t]);
            for (int l = 1; l <= p && good; ++l) {
                if (!std::isfinite(shock_x[t - static_cast<size_t>(l)]) ||
                    !std::isfinite(response_y[t - static_cast<size_t>(l)])) {
                    good = false;
                }
                for (Eigen::Index c = 0; c < k_extra && good; ++c) {
                    if (!std::isfinite(extra_controls(static_cast<Eigen::Index>(t - static_cast<size_t>(l)), c))) {
                        good = false;
                    }
                }
            }
            if (good) valid_t.push_back(t);
        }

        const Eigen::Index m = static_cast<Eigen::Index>(valid_t.size());
        if (m <= ncols + 2) break;

        Eigen::VectorXd yh(m);
        Eigen::MatrixXd Xh(m, ncols);
        for (Eigen::Index i = 0; i < m; ++i) {
            const size_t t = valid_t[static_cast<size_t>(i)];
            yh[i] = response_y[t + static_cast<size_t>(h)];
            Eigen::Index col = 0;
            Xh(i, col++) = 1.0;
            Xh(i, col++) = shock_x[t];
            for (int l = 1; l <= p; ++l) Xh(i, col++) = shock_x[t - static_cast<size_t>(l)];
            for (int l = 1; l <= p; ++l) Xh(i, col++) = response_y[t - static_cast<size_t>(l)];
            for (int l = 1; l <= p; ++l) {
                for (Eigen::Index c = 0; c < k_extra; ++c) {
                    Xh(i, col++) = extra_controls(static_cast<Eigen::Index>(t - static_cast<size_t>(l)), c);
                }
            }
        }

        const OlsResult ols = solveOls(Xh, yh);
        if (!ols.ok) break;

        const int hac_lags = std::max(h + 1, static_cast<int>(std::floor(4.0 * std::pow(static_cast<double>(m) / 100.0, 2.0 / 9.0))));
        const Eigen::MatrixXd V = computeRobustVcov(Xh, ols.residuals, VceType::NeweyWestHAC, 0, {}, {}, hac_lags);
        const double b = ols.beta[1] * scale;
        const double se = std::sqrt(std::max(0.0, V(1, 1))) * scale;

        out.horizons.push_back(static_cast<double>(h));
        out.beta.push_back(b);
        out.se.push_back(se);
        out.lo90.push_back(b - kZ90 * se);
        out.hi90.push_back(b + kZ90 * se);
        out.lo95.push_back(b - kZ95 * se);
        out.hi95.push_back(b + kZ95 * se);
    }

    if (out.horizons.empty()) {
        out.error = "Local Projections estimation produced no valid horizons.";
        return out;
    }

    out.ok = true;
    return out;
}

DccGarchResult fitDccGarch(const std::vector<double>& series_a,
                           const std::vector<double>& series_b,
                           const std::string& name_a,
                           const std::string& name_b) {
    DccGarchResult out;
    out.asset_a = name_a;
    out.asset_b = name_b;

    const size_t n_raw = std::min(series_a.size(), series_b.size());
    std::vector<double> clean_a;
    std::vector<double> clean_b;
    clean_a.reserve(n_raw);
    clean_b.reserve(n_raw);
    for (size_t i = 0; i < n_raw; ++i) {
        if (std::isfinite(series_a[i]) && std::isfinite(series_b[i])) {
            clean_a.push_back(series_a[i]);
            clean_b.push_back(series_b[i]);
        }
    }

    bool conv_a = false;
    bool conv_b = false;
    std::vector<double> ra = prepareReturnSeries(clean_a, &conv_a);
    std::vector<double> rb = prepareReturnSeries(clean_b, &conv_b);
    const size_t T = std::min(ra.size(), rb.size());
    if (T < 35) {
        out.error = "DCC-GARCH requires at least 35 aligned finite observations.";
        return out;
    }
    ra.resize(T);
    rb.resize(T);

    // Step 1: Univariate GARCH(1,1) marginal volatilities
    const VolatilityModelResult ga = fitGarch11(ra, 1, 252.0);
    const VolatilityModelResult gb = fitGarch11(rb, 1, 252.0);
    if (!ga.converged && ga.cond_vol.size() != T) {
        out.error = "Univariate GARCH(1,1) failed for " + name_a + ".";
        return out;
    }
    if (!gb.converged && gb.cond_vol.size() != T) {
        out.error = "Univariate GARCH(1,1) failed for " + name_b + ".";
        return out;
    }

    out.vol_a = ga.cond_vol;
    out.vol_b = gb.cond_vol;

    std::vector<double> za(T, 0.0);
    std::vector<double> zb(T, 0.0);
    double s_aa = 0.0, s_bb = 0.0, s_ab = 0.0;
    for (size_t t = 0; t < T; ++t) {
        const double va = std::max(1e-8, ga.cond_vol[t]);
        const double vb = std::max(1e-8, gb.cond_vol[t]);
        za[t] = (ra[t] - ga.mu) / va;
        zb[t] = (rb[t] - gb.mu) / vb;
        s_aa += za[t] * za[t];
        s_bb += zb[t] * zb[t];
        s_ab += za[t] * zb[t];
    }
    const double qbar_11 = std::max(1e-8, s_aa / static_cast<double>(T));
    const double qbar_22 = std::max(1e-8, s_bb / static_cast<double>(T));
    // Unconditional correlation, which holds right until a liquidity crisis sends everything toward 1.0
    const double rho_bar = std::clamp((s_ab / static_cast<double>(T)) / std::sqrt(qbar_11 * qbar_22), -0.995, 0.995);
    out.unconditional_corr = rho_bar;

    // Step 2: Estimate DCC(1,1) parameters (a, b) via quasi-MLE with L-BFGS-B
    // Unconstrained reparameterization: a = 0.99 * sigmoid(u1) * (1 - b_share), ...
    // Simpler exact box-bounded parameterization: a in [1e-4, 0.45], b in [1e-4, 0.98] with smooth stationarity barrier
    auto evalDccNll = [&](const Eigen::VectorXd& p, std::vector<double>* rho_path) -> double {
        const double a = p[0];
        const double b = p[1];
        if (a < 0.0 || b < 0.0 || a + b >= 0.996) {
            const double excess = std::max(0.0, (a + b) - 0.995);
            return 1e12 + 1e10 * excess * excess;
        }
        const double c = 1.0 - a - b;
        double q11 = 1.0;
        double q22 = 1.0;
        double q12 = rho_bar;
        double nll = 0.0;
        if (rho_path) rho_path->resize(T);

        for (size_t t = 0; t < T; ++t) {
            const double denom = std::sqrt(std::max(1e-12, q11 * q22));
            const double rho = std::clamp(q12 / denom, -0.995, 0.995);
            if (rho_path) (*rho_path)[t] = rho;

            const double omr2 = std::max(1e-8, 1.0 - rho * rho);
            const double quad = (za[t] * za[t] - 2.0 * rho * za[t] * zb[t] + zb[t] * zb[t]) / omr2;
            nll += 0.5 * (std::log(omr2) + quad);

            q11 = c * 1.0 + a * za[t] * za[t] + b * q11;
            q22 = c * 1.0 + a * zb[t] * zb[t] + b * q22;
            q12 = c * rho_bar + a * za[t] * zb[t] + b * q12;
        }
        return std::isfinite(nll) ? nll : 1e12;
    };

    Eigen::VectorXd lo(2), hi(2);
    lo << 1e-4, 1e-4;
    hi << 0.45, 0.985;

    // Multi-start L-BFGS-B for global robustness
    const std::vector<std::pair<double, double>> starts = {
        {0.05, 0.90},
        {0.08, 0.85},
        {0.02, 0.95},
        {0.12, 0.75}
    };
    double best_nll = 1e30;
    Eigen::VectorXd best_p(2);
    best_p << 0.05, 0.90;
    bool any_conv = false;

    for (const auto& [a0, b0] : starts) {
        Eigen::VectorXd x0(2);
        x0 << a0, b0;
        const auto res = lbfgsbMinimize(
            [&](const Eigen::VectorXd& p) { return evalDccNll(p, nullptr); },
            x0, lo, hi, 150, 1e-6);
        if (res.fval < best_nll) {
            best_nll = res.fval;
            best_p = res.params;
            any_conv = any_conv || res.converged;
        }
    }

    out.dcc_a = best_p[0];
    out.dcc_b = best_p[1];
    out.persistence = out.dcc_a + out.dcc_b;
    out.log_likelihood = -evalDccNll(best_p, &out.dynamic_corr);
    out.converged = any_conv || std::isfinite(out.log_likelihood);
    out.ok = true;
    return out;
}

} // namespace fiskal::quant
