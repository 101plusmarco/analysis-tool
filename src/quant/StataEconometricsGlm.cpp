#include "quant/StataEconometrics.h"

#include "quant/MathUtils.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <numeric>

namespace fiskal::quant {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kInvSqrt2Pi = 0.39894228040143267794;
constexpr double kZ95 = 1.9599639845400540;

double stdNormPdf(double x) noexcept {
    return kInvSqrt2Pi * std::exp(-0.5 * x * x);
}

double sigmoidSafe(double z) noexcept {
    if (z >= 0.0) {
        const double ez = std::exp(-z);
        return 1.0 / (1.0 + ez);
    }
    const double ez = std::exp(z);
    return ez / (1.0 + ez);
}

Eigen::MatrixXd prependInterceptGlm(const Eigen::MatrixXd& X_no_const, Eigen::Index n) {
    const Eigen::Index k = X_no_const.cols();
    Eigen::MatrixXd X(n, k + 1);
    X.col(0).setOnes();
    if (k > 0) X.rightCols(k) = X_no_const;
    return X;
}

Eigen::MatrixXd safePinvGlm(const Eigen::MatrixXd& A) {
    return A.completeOrthogonalDecomposition().pseudoInverse();
}

void fillCoefsGlm(RegressionSpecResult& res,
                  const Eigen::VectorXd& beta,
                  const Eigen::MatrixXd& vcov,
                  const std::vector<std::string>& names,
                  const Eigen::VectorXd* ames = nullptr) {
    const Eigen::Index k = beta.size();
    res.coefs.clear();
    res.coefs.reserve(static_cast<size_t>(k));
    for (Eigen::Index j = 0; j < k; ++j) {
        RegCoefRow r;
        r.name = (static_cast<size_t>(j) < names.size()) ? names[static_cast<size_t>(j)] : ("x" + std::to_string(j));
        r.estimate = beta(j);
        r.std_error = (j < vcov.rows() && j < vcov.cols() && std::isfinite(vcov(j, j)) && vcov(j, j) > 0.0)
                          ? std::sqrt(vcov(j, j))
                          : std::numeric_limits<double>::quiet_NaN();
        if (std::isfinite(r.std_error) && r.std_error > 1e-18) {
            r.z_stat = r.estimate / r.std_error;
            r.p_value = twoSidedNormalPValue(r.z_stat);
            r.ci_lo95 = r.estimate - kZ95 * r.std_error;
            r.ci_hi95 = r.estimate + kZ95 * r.std_error;
        }
        if (ames && j < ames->size()) r.marginal_effect = (*ames)(j);
        res.coefs.push_back(std::move(r));
    }
}

double computeAucRoc(const std::vector<int>& y01, const std::vector<double>& probs) {
    const size_t n = std::min(y01.size(), probs.size());
    std::vector<double> pos, neg;
    for (size_t i = 0; i < n; ++i) {
        if (!std::isfinite(probs[i])) continue;
        if (y01[i] != 0) pos.push_back(probs[i]);
        else neg.push_back(probs[i]);
    }
    if (pos.empty() || neg.empty()) return std::numeric_limits<double>::quiet_NaN();
    double wins = 0.0;
    for (double p : pos) {
        for (double q : neg) {
            if (p > q) wins += 1.0;
            else if (p == q) wins += 0.5;
        }
    }
    return wins / (static_cast<double>(pos.size()) * static_cast<double>(neg.size()));
}

} // namespace

RegressionSpecResult fitBinaryChoice(const std::vector<int>& y01,
                                     const Eigen::MatrixXd& X_no_const,
                                     const std::string& dep_name,
                                     const std::vector<std::string>& x_names,
                                     bool use_probit) {
    RegressionSpecResult res;
    res.model_title = use_probit ? "Probit MLE (Analytic Hessian)" : "Logit MLE (Analytic Hessian)";
    res.dep_var = dep_name;
    res.fe_spec = "None";
    res.vce_type = VceType::Classical;
    res.vce_label = "OIM (Analytic Hessian)";

    const Eigen::Index n = static_cast<Eigen::Index>(y01.size());
    const Eigen::Index p = X_no_const.cols();
    if (n <= p + 2 || p < 1 || X_no_const.rows() != n || !X_no_const.allFinite()) {
        res.error = "Insufficient finite observations for Logit/Probit.";
        return res;
    }

    int ones = 0;
    for (int v : y01) if (v != 0) ++ones;
    if (ones == 0 || ones == static_cast<int>(n)) {
        res.error = "Binary dependent variable has zero variance (all 0 or all 1).";
        return res;
    }

    const Eigen::MatrixXd X = prependInterceptGlm(X_no_const, n);
    const Eigen::Index k = p + 1;
    const double p_bar = static_cast<double>(ones) / static_cast<double>(n);
    const double ll_null = static_cast<double>(ones) * std::log(p_bar) +
                           static_cast<double>(n - ones) * std::log(1.0 - p_bar);

    // Exact analytic NLL, gradient, and Hessian (tiny 1e-8 L2 ridge stops quasi-separation from sending beta to infinity)
    auto evalNll = [&](const Eigen::VectorXd& beta, Eigen::VectorXd* g_out, Eigen::MatrixXd* h_out) -> double {
        double nll = 0.5 * 1e-8 * beta.squaredNorm();
        Eigen::VectorXd g = 1e-8 * beta;
        Eigen::MatrixXd H = 1e-8 * Eigen::MatrixXd::Identity(k, k);

        for (Eigen::Index i = 0; i < n; ++i) {
            const double yi = (y01[static_cast<size_t>(i)] != 0) ? 1.0 : 0.0;
            const double eta = std::clamp(X.row(i).dot(beta), -30.0, 30.0);

            if (!use_probit) {
                const double pi = sigmoidSafe(eta);
                // Numerically stable log(1 + exp(eta))
                const double log1p_exp = (eta > 0.0) ? (eta + std::log1p(std::exp(-eta))) : std::log1p(std::exp(eta));
                nll += log1p_exp - yi * eta;
                if (g_out) g.noalias() += (pi - yi) * X.row(i).transpose();
                if (h_out) {
                    const double w = std::max(pi * (1.0 - pi), 1e-12);
                    H.noalias() += w * (X.row(i).transpose() * X.row(i));
                }
            } else {
                const double Phi = std::clamp(normalCdf(eta), 1e-15, 1.0 - 1e-15);
                const double phi = stdNormPdf(eta);
                nll -= (yi > 0.5) ? std::log(Phi) : std::log(1.0 - Phi);
                const double lam = (yi > 0.5) ? (phi / Phi) : (-phi / (1.0 - Phi));
                if (g_out) g.noalias() -= lam * X.row(i).transpose();
                if (h_out) {
                    // Exact Probit negative log-likelihood Hessian weight: lam * (lam + eta) >= 0
                    const double w = std::max(lam * (lam + eta), 1e-12);
                    H.noalias() += w * (X.row(i).transpose() * X.row(i));
                }
            }
        }
        if (g_out) *g_out = g;
        if (h_out) *h_out = 0.5 * (H + H.transpose());
        return nll;
    };

    Eigen::VectorXd b0 = Eigen::VectorXd::Zero(k);
    b0(0) = use_probit ? normalInvCdf(p_bar) : std::log(p_bar / (1.0 - p_bar));

    const auto opt = dampedNewtonMinimize(evalNll, b0, {}, {}, 60, 1e-8);
    if (!opt.params.allFinite() || !std::isfinite(opt.fval)) {
        res.error = "Binary choice MLE failed to converge.";
        return res;
    }

    const Eigen::VectorXd beta = opt.params;
    Eigen::VectorXd g_fin;
    Eigen::MatrixXd H_fin;
    const double nll = evalNll(beta, &g_fin, &H_fin);
    res.vcov = safePinvGlm(H_fin);

    // Exact Average Marginal Effects (AME = mean_i[f(x_i' beta)] * beta_j)
    double mean_deriv = 0.0;
    res.fitted.resize(static_cast<size_t>(n));
    res.residuals.resize(static_cast<size_t>(n));
    for (Eigen::Index i = 0; i < n; ++i) {
        const double eta = std::clamp(X.row(i).dot(beta), -30.0, 30.0);
        const double prob = use_probit ? normalCdf(eta) : sigmoidSafe(eta);
        const double deriv = use_probit ? stdNormPdf(eta) : (prob * (1.0 - prob));
        mean_deriv += deriv;
        res.fitted[static_cast<size_t>(i)] = prob;
        res.residuals[static_cast<size_t>(i)] = ((y01[static_cast<size_t>(i)] != 0) ? 1.0 : 0.0) - prob;
    }
    mean_deriv /= static_cast<double>(n);

    Eigen::VectorXd ames = Eigen::VectorXd::Constant(k, std::numeric_limits<double>::quiet_NaN());
    for (Eigen::Index j = 1; j < k; ++j) ames(j) = mean_deriv * beta(j);

    std::vector<std::string> names = {"_cons"};
    for (Eigen::Index j = 0; j < p; ++j) {
        names.push_back(static_cast<size_t>(j) < x_names.size() ? x_names[static_cast<size_t>(j)] : ("x" + std::to_string(j + 1)));
    }
    fillCoefsGlm(res, beta, res.vcov, names, &ames);

    res.n_obs = static_cast<size_t>(n);
    res.df_model = static_cast<int>(p);
    res.df_resid = static_cast<int>(n - k);
    res.log_likelihood = -nll;
    res.pseudo_r_squared = (std::abs(ll_null) > 1e-12) ? std::clamp(1.0 - (res.log_likelihood / ll_null), 0.0, 1.0) : 0.0;
    const double lr = std::max(0.0, 2.0 * (res.log_likelihood - ll_null));
    res.f_or_chi2_stat = lr;
    res.f_or_chi2_pval = chiSquareSurvival(lr, static_cast<double>(p));
    res.aic = 2.0 * static_cast<double>(k) - 2.0 * res.log_likelihood;
    res.bic = std::log(static_cast<double>(n)) * static_cast<double>(k) - 2.0 * res.log_likelihood;
    res.auc_roc = computeAucRoc(y01, res.fitted);
    res.ok = true;
    return res;
}

RegressionSpecResult fitCountModel(const std::vector<double>& y_counts,
                                   const Eigen::MatrixXd& X_no_const,
                                   const std::string& dep_name,
                                   const std::vector<std::string>& x_names,
                                   bool negative_binomial) {
    RegressionSpecResult res;
    res.model_title = negative_binomial ? "Negative Binomial MLE (NB2)" : "Poisson MLE (Analytic Hessian)";
    res.dep_var = dep_name;
    res.fe_spec = "None";
    res.vce_type = VceType::Classical;
    res.vce_label = "OIM (Analytic Hessian)";

    const Eigen::Index n = static_cast<Eigen::Index>(y_counts.size());
    const Eigen::Index p = X_no_const.cols();
    if (n <= p + 2 || p < 1 || X_no_const.rows() != n || !X_no_const.allFinite()) {
        res.error = "Insufficient finite observations for Poisson/Negative Binomial.";
        return res;
    }
    double y_mean = 0.0;
    for (double v : y_counts) {
        if (!std::isfinite(v) || v < 0.0) {
            res.error = "Count dependent variable must be non-negative and finite.";
            return res;
        }
        y_mean += v;
    }
    y_mean /= static_cast<double>(n);
    if (y_mean <= 1e-12) {
        res.error = "Count dependent variable is identically zero.";
        return res;
    }

    const Eigen::MatrixXd X = prependInterceptGlm(X_no_const, n);
    const Eigen::Index k = p + 1;

    // 1. Fit Poisson via exact analytic Hessian Damped Newton
    auto evalPois = [&](const Eigen::VectorXd& beta, Eigen::VectorXd* g_out, Eigen::MatrixXd* h_out) -> double {
        double nll = 0.5 * 1e-8 * beta.squaredNorm();
        Eigen::VectorXd g = 1e-8 * beta;
        Eigen::MatrixXd H = 1e-8 * Eigen::MatrixXd::Identity(k, k);
        for (Eigen::Index i = 0; i < n; ++i) {
            const double yi = y_counts[static_cast<size_t>(i)];
            const double eta = std::clamp(X.row(i).dot(beta), -18.0, 18.0);
            const double mu = std::exp(eta);
            nll += mu - yi * eta + std::lgamma(yi + 1.0);
            if (g_out) g.noalias() += (mu - yi) * X.row(i).transpose();
            if (h_out) H.noalias() += mu * (X.row(i).transpose() * X.row(i));
        }
        if (g_out) *g_out = g;
        if (h_out) *h_out = 0.5 * (H + H.transpose());
        return nll;
    };

    Eigen::VectorXd b0 = Eigen::VectorXd::Zero(k);
    b0(0) = std::log(y_mean);
    const auto p_opt = dampedNewtonMinimize(evalPois, b0, {}, {}, 60, 1e-8);
    if (!p_opt.params.allFinite() || !std::isfinite(p_opt.fval)) {
        res.error = "Poisson MLE did not converge.";
        return res;
    }

    Eigen::VectorXd beta = p_opt.params;
    double nll = p_opt.fval;
    Eigen::MatrixXd H_fin = p_opt.hessian;

    if (negative_binomial) {
        // NB2: Var(Y|X) = mu + alpha * mu^2, for when empirical counts decline to obey Poisson equidispersion
        Eigen::VectorXd z0(k + 1);
        z0.head(k) = beta;
        z0(k) = std::log(0.25);
        Eigen::VectorXd lb = Eigen::VectorXd::Constant(k + 1, -20.0);
        Eigen::VectorXd ub = Eigen::VectorXd::Constant(k + 1, 20.0);
        lb(k) = -12.0;
        ub(k) = 5.0;

        auto evalNb = [&](const Eigen::VectorXd& z, Eigen::VectorXd* g_out) -> double {
            const Eigen::VectorXd b = z.head(k);
            const double alpha = std::exp(z(k));
            const double r_inv = 1.0 / std::max(alpha, 1e-10);
            double f = 0.5 * 1e-8 * b.squaredNorm();
            Eigen::VectorXd g;
            if (g_out) {
                g = Eigen::VectorXd::Zero(k + 1);
                g.head(k) = 1e-8 * b;
            }
            for (Eigen::Index i = 0; i < n; ++i) {
                const double yi = y_counts[static_cast<size_t>(i)];
                const double eta = std::clamp(X.row(i).dot(b), -18.0, 18.0);
                const double mu = std::exp(eta);
                f -= (std::lgamma(yi + r_inv) - std::lgamma(r_inv) - std::lgamma(yi + 1.0) +
                      r_inv * std::log(r_inv / (r_inv + mu)) + yi * std::log(mu / (r_inv + mu)));
                if (g_out) {
                    const double score_eta = (mu - yi) / (1.0 + alpha * mu);
                    g.head(k).noalias() += score_eta * X.row(i).transpose();
                }
            }
            if (g_out) {
                // Central finite difference for log(alpha) derivative
                const double h = 1e-5;
                Eigen::VectorXd zp = z, zm = z;
                zp(k) += h; zm(k) -= h;
                auto nbOnly = [&](const Eigen::VectorXd& zv) {
                    const double a = std::exp(zv(k));
                    const double ri = 1.0 / std::max(a, 1e-10);
                    double fv = 0.5 * 1e-8 * zv.head(k).squaredNorm();
                    for (Eigen::Index i = 0; i < n; ++i) {
                        const double yi = y_counts[static_cast<size_t>(i)];
                        const double mu = std::exp(std::clamp(X.row(i).dot(zv.head(k)), -18.0, 18.0));
                        fv -= (std::lgamma(yi + ri) - std::lgamma(ri) - std::lgamma(yi + 1.0) +
                               ri * std::log(ri / (ri + mu)) + yi * std::log(mu / (ri + mu)));
                    }
                    return fv;
                };
                g(k) = (nbOnly(zp) - nbOnly(zm)) / (2.0 * h);
                *g_out = g;
            }
            return f;
        };

        const auto nb_opt = lbfgsbMinimize(evalNb, z0, lb, ub, 140, 1e-7);
        if (nb_opt.params.size() == k + 1 && std::isfinite(nb_opt.fval)) {
            beta = nb_opt.params.head(k);
            res.overdispersion_alpha = std::exp(nb_opt.params(k));
            nll = nb_opt.fval;
            // Exact NB2 Fisher information matrix for beta
            H_fin = 1e-8 * Eigen::MatrixXd::Identity(k, k);
            for (Eigen::Index i = 0; i < n; ++i) {
                const double mu = std::exp(std::clamp(X.row(i).dot(beta), -18.0, 18.0));
                const double w = mu / (1.0 + res.overdispersion_alpha * mu);
                H_fin.noalias() += w * (X.row(i).transpose() * X.row(i));
            }
        }
    }

    res.vcov = safePinvGlm(H_fin);

    double mean_mu = 0.0;
    res.fitted.resize(static_cast<size_t>(n));
    res.residuals.resize(static_cast<size_t>(n));
    for (Eigen::Index i = 0; i < n; ++i) {
        const double mu = std::exp(std::clamp(X.row(i).dot(beta), -18.0, 18.0));
        mean_mu += mu;
        res.fitted[static_cast<size_t>(i)] = mu;
        res.residuals[static_cast<size_t>(i)] = y_counts[static_cast<size_t>(i)] - mu;
    }
    mean_mu /= static_cast<double>(n);

    Eigen::VectorXd ames = Eigen::VectorXd::Constant(k, std::numeric_limits<double>::quiet_NaN());
    for (Eigen::Index j = 1; j < k; ++j) ames(j) = mean_mu * beta(j);

    std::vector<std::string> names = {"_cons"};
    for (Eigen::Index j = 0; j < p; ++j) {
        names.push_back(static_cast<size_t>(j) < x_names.size() ? x_names[static_cast<size_t>(j)] : ("x" + std::to_string(j + 1)));
    }
    fillCoefsGlm(res, beta, res.vcov, names, &ames);

    double ll_null = 0.0;
    for (double yi : y_counts) ll_null += yi * std::log(y_mean) - y_mean - std::lgamma(yi + 1.0);
    res.n_obs = static_cast<size_t>(n);
    res.df_model = static_cast<int>(p);
    res.df_resid = static_cast<int>(n - k);
    res.log_likelihood = -nll;
    res.pseudo_r_squared = (std::abs(ll_null) > 1e-12) ? std::clamp(1.0 - (res.log_likelihood / ll_null), 0.0, 1.0) : 0.0;
    const double lr = std::max(0.0, 2.0 * (res.log_likelihood - ll_null));
    res.f_or_chi2_stat = lr;
    res.f_or_chi2_pval = chiSquareSurvival(lr, static_cast<double>(p));
    const int k_aic = static_cast<int>(k) + (negative_binomial ? 1 : 0);
    res.aic = 2.0 * static_cast<double>(k_aic) - 2.0 * res.log_likelihood;
    res.bic = std::log(static_cast<double>(n)) * static_cast<double>(k_aic) - 2.0 * res.log_likelihood;
    res.ok = true;
    return res;
}

RegressionSpecResult fitQuantileRegression(const Eigen::VectorXd& y,
                                           const Eigen::MatrixXd& X_no_const,
                                           const std::string& dep_name,
                                           const std::vector<std::string>& x_names,
                                           double tau) {
    RegressionSpecResult res;
    tau = std::clamp(tau, 0.05, 0.95);
    char tbuf[64];
    std::snprintf(tbuf, sizeof(tbuf), "Quantile Regression (qreg, tau=%.2f)", tau);
    res.model_title = tbuf;
    res.dep_var = dep_name;
    res.fe_spec = "None";
    res.vce_type = VceType::HC1;
    res.vce_label = "Powell Kernel Sandwich";
    res.quantile_tau = tau;

    const Eigen::Index n = y.size();
    const Eigen::Index p = X_no_const.cols();
    if (n <= p + 2 || p < 1 || X_no_const.rows() != n || !y.allFinite() || !X_no_const.allFinite()) {
        res.error = "Insufficient finite observations for Quantile Regression.";
        return res;
    }

    const Eigen::MatrixXd X = prependInterceptGlm(X_no_const, n);
    const Eigen::Index k = p + 1;

    // Warm-start from OLS, then IRLS on smoothed check loss to escape the tyranny of the conditional mean
    const auto ols0 = solveOls(X, y);
    if (!ols0.ok) {
        res.error = "Quantile regression initialization failed.";
        return res;
    }
    Eigen::VectorXd beta = ols0.beta;
    const double y_scale = std::max(std::sqrt(ols0.sigma2), 1e-6);

    for (int iter = 0; iter < 60; ++iter) {
        const double eps = std::max(1e-7 * y_scale, y_scale * 0.05 * std::pow(0.75, iter));
        const Eigen::VectorXd e = y - X * beta;
        Eigen::VectorXd w(n);
        Eigen::VectorXd z(n);
        for (Eigen::Index i = 0; i < n; ++i) {
            const double ei = e(i);
            const double mag = std::max(std::abs(ei), eps);
            w(i) = ((ei >= 0.0) ? tau : (1.0 - tau)) / mag;
            z(i) = y(i);
        }
        const Eigen::MatrixXd Xw = w.asDiagonal() * X;
        const Eigen::VectorXd b_next = safePinvGlm(X.transpose() * Xw) * (Xw.transpose() * z);
        if (!b_next.allFinite()) break;
        const double diff = (b_next - beta).lpNorm<Eigen::Infinity>();
        beta = b_next;
        if (diff < 1e-7 * y_scale && iter > 12) break;
    }

    const Eigen::VectorXd resid = y - X * beta;
    // Powell (1991) kernel sandwich covariance: tau*(1-tau) * H^{-1} (X'X) H^{-1}
    // where H = (1/n) * sum_i K(e_i / h_n) * x_i x_i'
    std::vector<double> rsort(static_cast<size_t>(n));
    for (Eigen::Index i = 0; i < n; ++i) rsort[static_cast<size_t>(i)] = resid(i);
    std::sort(rsort.begin(), rsort.end());
    const double iqr = std::max(rsort[static_cast<size_t>(0.75 * n)] - rsort[static_cast<size_t>(0.25 * n)], 1e-6);
    const double h_bw = std::max(1.06 * (iqr / 1.349) * std::pow(static_cast<double>(n), -0.2), 1e-5);

    Eigen::MatrixXd H_pow = 1e-8 * Eigen::MatrixXd::Identity(k, k);
    for (Eigen::Index i = 0; i < n; ++i) {
        const double u = resid(i) / h_bw;
        const double ku = stdNormPdf(u) / h_bw;
        H_pow.noalias() += ku * (X.row(i).transpose() * X.row(i));
    }
    const Eigen::MatrixXd H_inv = safePinvGlm(H_pow);
    res.vcov = (tau * (1.0 - tau)) * (H_inv * (X.transpose() * X) * H_inv);

    std::vector<std::string> names = {"_cons"};
    for (Eigen::Index j = 0; j < p; ++j) {
        names.push_back(static_cast<size_t>(j) < x_names.size() ? x_names[static_cast<size_t>(j)] : ("x" + std::to_string(j + 1)));
    }
    fillCoefsGlm(res, beta, res.vcov, names);

    // Koenker-Machado Pseudo R^2 = 1 - V(tau) / V_null(tau)
    std::vector<double> ysort(y.data(), y.data() + n);
    std::sort(ysort.begin(), ysort.end());
    const double q_null = ysort[static_cast<size_t>(std::clamp(tau * static_cast<double>(n - 1), 0.0, static_cast<double>(n - 1)))];
    auto checkLoss = [tau](double u) { return (u >= 0.0) ? (tau * u) : ((tau - 1.0) * u); };
    double loss_m = 0.0, loss_0 = 0.0;
    for (Eigen::Index i = 0; i < n; ++i) {
        loss_m += checkLoss(resid(i));
        loss_0 += checkLoss(y(i) - q_null);
    }
    res.pseudo_r_squared = (loss_0 > 1e-12) ? std::clamp(1.0 - loss_m / loss_0, 0.0, 1.0) : 0.0;
    res.n_obs = static_cast<size_t>(n);
    res.df_model = static_cast<int>(p);
    res.df_resid = static_cast<int>(n - k);
    const Eigen::VectorXd yhat = X * beta;
    res.fitted.assign(yhat.data(), yhat.data() + n);
    res.residuals.assign(resid.data(), resid.data() + n);
    res.ok = true;
    return res;
}

std::vector<QuantileProfilePoint> computeQuantileProfile(const Eigen::VectorXd& y,
                                                         const Eigen::MatrixXd& X_no_const,
                                                         int target_x_col) {
    std::vector<QuantileProfilePoint> out;
    if (target_x_col < 0 || target_x_col >= X_no_const.cols()) return out;
    static constexpr double kTaus[] = {0.10, 0.20, 0.30, 0.40, 0.50, 0.60, 0.70, 0.80, 0.90};
    std::vector<std::string> dummy_names(static_cast<size_t>(X_no_const.cols()), "x");
    for (double tau : kTaus) {
        const auto qr = fitQuantileRegression(y, X_no_const, "y", dummy_names, tau);
        if (qr.ok && static_cast<size_t>(target_x_col + 1) < qr.coefs.size()) {
            const auto& c = qr.coefs[static_cast<size_t>(target_x_col + 1)];
            out.push_back(QuantileProfilePoint{tau, c.estimate, c.ci_lo95, c.ci_hi95});
        }
    }
    return out;
}

RegressionSpecResult fitTobit(const Eigen::VectorXd& y,
                              const Eigen::MatrixXd& X_no_const,
                              const std::string& dep_name,
                              const std::vector<std::string>& x_names,
                              double lower_censor) {
    RegressionSpecResult res;
    res.model_title = "Tobit Censored MLE (Olsen Concave)";
    res.dep_var = dep_name;
    res.fe_spec = "None";
    res.vce_type = VceType::Classical;
    res.vce_label = "OIM (Analytic Hessian)";

    const Eigen::Index n = y.size();
    const Eigen::Index p = X_no_const.cols();
    if (n <= p + 3 || p < 1 || X_no_const.rows() != n || !y.allFinite() || !X_no_const.allFinite()) {
        res.error = "Insufficient finite observations for Tobit.";
        return res;
    }

    const Eigen::MatrixXd X = prependInterceptGlm(X_no_const, n);
    const Eigen::Index k = p + 1;
    const auto ols = solveOls(X, y);
    if (!ols.ok) {
        res.error = "Tobit initialization failed.";
        return res;
    }

    // Olsen (1978) globally concave reparameterization so L-BFGS-B cannot settle into a phantom local minimum
    const double s0 = std::max(std::sqrt(ols.sigma2), 1e-4);
    Eigen::VectorXd par0(k + 1);
    par0.head(k) = ols.beta / s0;
    par0(k) = 1.0 / s0;
    Eigen::VectorXd lb = Eigen::VectorXd::Constant(k + 1, -std::numeric_limits<double>::infinity());
    Eigen::VectorXd ub = Eigen::VectorXd::Constant(k + 1,  std::numeric_limits<double>::infinity());
    lb(k) = 1e-6;

    auto evalOlsen = [&](const Eigen::VectorXd& par, Eigen::VectorXd* g_out) -> double {
        const Eigen::VectorXd gam = par.head(k);
        const double th = par(k);
        if (th <= 1e-9) return std::numeric_limits<double>::quiet_NaN();
        double nll = 0.0;
        Eigen::VectorXd g;
        if (g_out) g = Eigen::VectorXd::Zero(k + 1);
        for (Eigen::Index i = 0; i < n; ++i) {
            const double xg = X.row(i).dot(gam);
            if (y(i) <= lower_censor + 1e-12) {
                const double z = std::clamp(th * lower_censor - xg, -30.0, 30.0);
                const double Phi = std::clamp(normalCdf(z), 1e-15, 1.0);
                const double imr = stdNormPdf(z) / Phi;
                nll -= std::log(Phi);
                if (g_out) {
                    g.head(k).noalias() += imr * X.row(i).transpose();
                    g(k) -= imr * lower_censor;
                }
            } else {
                const double u = th * y(i) - xg;
                nll += 0.5 * std::log(2.0 * kPi) - std::log(th) + 0.5 * u * u;
                if (g_out) {
                    g.head(k).noalias() -= u * X.row(i).transpose();
                    g(k) += u * y(i) - 1.0 / th;
                }
            }
        }
        if (g_out) *g_out = g;
        return nll;
    };

    const auto opt = lbfgsbMinimize(evalOlsen, par0, lb, ub, 200, 1e-8);
    if (!opt.params.allFinite() || !std::isfinite(opt.fval) || opt.params(k) <= 1e-9) {
        res.error = "Tobit MLE failed to converge.";
        return res;
    }

    const double th = opt.params(k);
    const double sigma = 1.0 / th;
    const Eigen::VectorXd beta = opt.params.head(k) * sigma;
    res.tobit_sigma = sigma;

    // Observed Fisher Information in (beta, sigma) via OPG of exact scores
    Eigen::MatrixXd opg = 1e-8 * Eigen::MatrixXd::Identity(k, k);
    for (Eigen::Index i = 0; i < n; ++i) {
        const double xb = X.row(i).dot(beta);
        if (y(i) <= lower_censor + 1e-12) {
            const double z = std::clamp((lower_censor - xb) / sigma, -30.0, 30.0);
            const double imr = stdNormPdf(z) / std::clamp(normalCdf(z), 1e-15, 1.0);
            const Eigen::VectorXd sc = (-imr / sigma) * X.row(i).transpose();
            opg.noalias() += sc * sc.transpose();
        } else {
            const Eigen::VectorXd sc = ((y(i) - xb) / (sigma * sigma)) * X.row(i).transpose();
            opg.noalias() += sc * sc.transpose();
        }
    }
    res.vcov = safePinvGlm(opg);

    std::vector<std::string> names = {"_cons"};
    for (Eigen::Index j = 0; j < p; ++j) {
        names.push_back(static_cast<size_t>(j) < x_names.size() ? x_names[static_cast<size_t>(j)] : ("x" + std::to_string(j + 1)));
    }
    fillCoefsGlm(res, beta, res.vcov, names);

    res.n_obs = static_cast<size_t>(n);
    res.df_model = static_cast<int>(p);
    res.df_resid = static_cast<int>(n - k - 1);
    res.log_likelihood = -opt.fval;
    res.aic = 2.0 * static_cast<double>(k + 1) - 2.0 * res.log_likelihood;
    res.bic = std::log(static_cast<double>(n)) * static_cast<double>(k + 1) - 2.0 * res.log_likelihood;
    char note[96];
    std::snprintf(note, sizeof(note), "Lower censor=%.2f | sigma=%.4f", lower_censor, sigma);
    res.extra_note = note;
    res.ok = true;
    return res;
}

SurvivalAnalysisResult fitSurvivalAnalysis(const std::vector<double>& durations,
                                           const std::vector<int>& events,
                                           const Eigen::MatrixXd& X_no_const,
                                           const std::vector<std::string>& x_names) {
    SurvivalAnalysisResult out;
    const size_t n = std::min(durations.size(), events.size());
    if (n < 8) {
        out.error = "Need at least 8 survival observations.";
        return out;
    }

    // 1. Exact Kaplan-Meier Product-Limit Survival Curve with Greenwood 95% CI
    std::map<double, std::pair<int, int>> time_bins; // time -> (events, censored)
    int total_valid = 0;
    int total_events = 0;
    for (size_t i = 0; i < n; ++i) {
        if (!std::isfinite(durations[i]) || durations[i] <= 0.0) continue;
        ++total_valid;
        if (events[i] != 0) {
            ++time_bins[durations[i]].first;
            ++total_events;
        } else {
            ++time_bins[durations[i]].second;
        }
    }
    if (total_valid < 5 || total_events < 2) {
        out.error = "Insufficient valid survival times or events.";
        return out;
    }

    out.km_curve.push_back(KaplanMeierPoint{0.0, 1.0, 1.0, 1.0, total_valid, 0});
    int at_risk = total_valid;
    double surv = 1.0;
    double greenwood_sum = 0.0;
    for (const auto& [t, dc] : time_bins) {
        const int d = dc.first;
        const int c = dc.second;
        if (d > 0 && at_risk > 0) {
            surv *= (1.0 - static_cast<double>(d) / static_cast<double>(at_risk));
            if (at_risk > d) {
                greenwood_sum += static_cast<double>(d) / (static_cast<double>(at_risk) * static_cast<double>(at_risk - d));
            }
            const double se_s = surv * std::sqrt(std::max(0.0, greenwood_sum));
            out.km_curve.push_back(KaplanMeierPoint{
                t, surv, std::clamp(surv - kZ95 * se_s, 0.0, 1.0),
                std::clamp(surv + kZ95 * se_s, 0.0, 1.0), at_risk, d
            });
            if (!std::isfinite(out.median_survival_time) && surv <= 0.5) {
                out.median_survival_time = t;
            }
        }
        at_risk -= (d + c);
    }

    // 2. Cox Proportional Hazards (Breslow partial log-likelihood, exact analytic gradient & Hessian)
    const Eigen::Index p = X_no_const.cols();
    if (p >= 1 && X_no_const.rows() == static_cast<Eigen::Index>(n) && X_no_const.allFinite()) {
        // Sort valid observations descending by duration for O(N) risk-set accumulation!
        std::vector<size_t> order;
        order.reserve(n);
        for (size_t i = 0; i < n; ++i) {
            if (std::isfinite(durations[i]) && durations[i] > 0.0) order.push_back(i);
        }
        std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return durations[a] > durations[b]; });
        const size_t m = order.size();

        auto evalCox = [&](const Eigen::VectorXd& beta, Eigen::VectorXd* g_out, Eigen::MatrixXd* h_out) -> double {
            double nll = 0.5 * 1e-8 * beta.squaredNorm();
            Eigen::VectorXd g = 1e-8 * beta;
            Eigen::MatrixXd H = 1e-8 * Eigen::MatrixXd::Identity(p, p);

            double S0 = 0.0;
            Eigen::VectorXd S1 = Eigen::VectorXd::Zero(p);
            Eigen::MatrixXd S2 = Eigen::MatrixXd::Zero(p, p);

            size_t i = 0;
            while (i < m) {
                const double t_cur = durations[order[i]];
                size_t j = i;
                int d_tie = 0;
                Eigen::VectorXd x_ev_sum = Eigen::VectorXd::Zero(p);
                while (j < m && durations[order[j]] == t_cur) {
                    const size_t idx = order[j];
                    const Eigen::VectorXd xi = X_no_const.row(static_cast<Eigen::Index>(idx)).transpose();
                    const double eta = std::clamp(xi.dot(beta), -25.0, 25.0);
                    const double w = std::exp(eta);
                    S0 += w;
                    if (g_out || h_out) S1.noalias() += w * xi;
                    if (h_out) S2.noalias() += w * (xi * xi.transpose());
                    if (events[idx] != 0) {
                        ++d_tie;
                        nll -= eta;
                        x_ev_sum.noalias() += xi;
                    }
                    ++j;
                }
                if (d_tie > 0 && S0 > 1e-18) {
                    nll += static_cast<double>(d_tie) * std::log(S0);
                    const Eigen::VectorXd xbar = S1 / S0;
                    if (g_out) g.noalias() += static_cast<double>(d_tie) * xbar - x_ev_sum;
                    if (h_out) H.noalias() += static_cast<double>(d_tie) * (S2 / S0 - xbar * xbar.transpose());
                }
                i = j;
            }
            if (g_out) *g_out = g;
            if (h_out) *h_out = 0.5 * (H + H.transpose());
            return nll;
        };

        Eigen::VectorXd b0 = Eigen::VectorXd::Zero(p);
        const double nll_null = evalCox(b0, nullptr, nullptr);
        const auto opt = dampedNewtonMinimize(evalCox, b0, {}, {}, 60, 1e-8);
        if (opt.params.allFinite() && std::isfinite(opt.fval)) {
            auto& cox = out.cox_ph;
            cox.model_title = "Cox Proportional Hazards (stcox)";
            cox.dep_var = "Hazard";
            cox.fe_spec = "Breslow Ties";
            cox.vce_type = VceType::Classical;
            cox.vce_label = "OIM (Analytic Hessian)";
            cox.vcov = safePinvGlm(opt.hessian);

            // Store Hazard Ratio exp(beta) in marginal_effect slot for crisp table display
            Eigen::VectorXd hrs = opt.params.array().exp().matrix();
            fillCoefsGlm(cox, opt.params, cox.vcov, x_names, &hrs);

            // Harrell's Concordance Index (C-index)
            double concordant_pairs = 0.0, comparable_pairs = 0.0;
            std::vector<double> risk(m);
            for (size_t a = 0; a < m; ++a) {
                risk[a] = X_no_const.row(static_cast<Eigen::Index>(order[a])).dot(opt.params);
            }
            for (size_t a = 0; a < m; ++a) {
                for (size_t b = a + 1; b < m; ++b) {
                    // order is descending: durations[order[a]] >= durations[order[b]]
                    if (durations[order[a]] > durations[order[b]] && events[order[b]] != 0) {
                        comparable_pairs += 1.0;
                        if (risk[b] > risk[a]) concordant_pairs += 1.0;
                        else if (risk[b] == risk[a]) concordant_pairs += 0.5;
                    }
                }
            }
            cox.c_index = (comparable_pairs > 0.0) ? (concordant_pairs / comparable_pairs) : std::numeric_limits<double>::quiet_NaN();
            cox.n_obs = m;
            cox.df_model = static_cast<int>(p);
            cox.df_resid = static_cast<int>(m - static_cast<size_t>(p));
            cox.log_likelihood = -opt.fval;
            const double lr = std::max(0.0, 2.0 * (nll_null - opt.fval));
            cox.f_or_chi2_stat = lr;
            cox.f_or_chi2_pval = chiSquareSurvival(lr, static_cast<double>(p));
            cox.aic = 2.0 * static_cast<double>(p) - 2.0 * cox.log_likelihood;
            cox.bic = std::log(static_cast<double>(total_events)) * static_cast<double>(p) - 2.0 * cox.log_likelihood;
            cox.ok = true;
        }
    }

    out.ok = true;
    return out;
}

} // namespace fiskal::quant
