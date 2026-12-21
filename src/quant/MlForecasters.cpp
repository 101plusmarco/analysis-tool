#include "quant/MlForecasters.h"

#include "data/Dataset.h"
#include "quant/Econometrics.h"
#include "quant/MathUtils.h"
#include "quant/ParallelFor.h"

#include <Eigen/Dense>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <numeric>

namespace fiskal::quant {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kZ80 = 1.2815515655446004;
constexpr double kZ95 = 1.9599639845400540;
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

double softThreshold(double z, double gamma) noexcept {
    if (z > gamma) return z - gamma;
    if (z < -gamma) return z + gamma;
    return 0.0;
}

// Build single feature row at index t from target history (base_series), optional timestamp & exog row
std::vector<double> buildLagFeatureRow(const std::vector<double>& history,
                                       size_t t,
                                       int num_lags,
                                       double timestamp,
                                       bool has_calendar,
                                       const std::vector<double>& exog_row) {
    std::vector<double> f;
    f.reserve(static_cast<size_t>(num_lags) + 9 + exog_row.size());

    // 1. Direct lags y_{t-1} .. y_{t-L}
    for (int lag = 1; lag <= num_lags; ++lag) {
        f.push_back(history[t - static_cast<size_t>(lag)]);
    }

    // 2. Rolling means & stds (windows 3 and 7, capped to available history)
    auto pushRolling = [&](int win) {
        const size_t w = std::min<size_t>(static_cast<size_t>(win), t);
        double m = 0.0;
        for (size_t i = 0; i < w; ++i) m += history[t - 1 - i];
        m /= static_cast<double>(w);
        double v = 0.0;
        for (size_t i = 0; i < w; ++i) {
            const double d = history[t - 1 - i] - m;
            v += d * d;
        }
        f.push_back(m);
        f.push_back(std::sqrt(v / static_cast<double>(w)));
    };
    pushRolling(3);
    pushRolling(std::min(7, std::max(4, num_lags)));

    // 3. Momentum (lag1 - lag2)
    f.push_back((t >= 2) ? (history[t - 1] - history[t - 2]) : 0.0);

    // 4. Calendar cyclical features (always fixed width of 4 slots when has_calendar is enabled)
    if (has_calendar) {
        if (std::isfinite(timestamp) && timestamp >= -6.2e10 && timestamp <= 2.5e11) {
            const int64_t days = static_cast<int64_t>(std::floor(timestamp / 86400.0));
            int y = 1970;
            unsigned m = 1, d = 1;
            data::civilFromDays(days, y, m, d);
            const int dow = static_cast<int>(((days + 4) % 7 + 7) % 7);
            f.push_back(std::sin(2.0 * kPi * static_cast<double>(m) / 12.0));
            f.push_back(std::cos(2.0 * kPi * static_cast<double>(m) / 12.0));
            f.push_back(std::sin(2.0 * kPi * static_cast<double>(dow) / 7.0));
            f.push_back(std::cos(2.0 * kPi * static_cast<double>(dow) / 7.0));
        } else {
            f.push_back(0.0);
            f.push_back(0.0);
            f.push_back(0.0);
            f.push_back(0.0);
        }
    }

    // 5. Exogenous features
    for (double ex : exog_row) f.push_back(ex);
    return f;
}

double inferStepSeconds(const std::vector<double>& timestamps) {
    if (timestamps.size() < 2) return 86400.0;
    std::vector<double> diffs;
    for (size_t i = 1; i < timestamps.size(); ++i) {
        const double d = timestamps[i] - timestamps[i - 1];
        if (std::isfinite(d) && d > 0.0) diffs.push_back(d);
    }
    if (diffs.empty()) return 86400.0;
    std::sort(diffs.begin(), diffs.end());
    return diffs[diffs.size() / 2];
}

// ============================================================================
// Lightweight Native CART Regression Tree for GBDT
// ============================================================================
struct RegTreeNode {
    bool is_leaf = true;
    int feature_idx = -1;
    double threshold = 0.0;
    double leaf_value = 0.0;
    std::unique_ptr<RegTreeNode> left;
    std::unique_ptr<RegTreeNode> right;

    double predict(const std::vector<double>& x) const noexcept {
        if (is_leaf || feature_idx < 0 || static_cast<size_t>(feature_idx) >= x.size()) {
            return leaf_value;
        }
        return (x[static_cast<size_t>(feature_idx)] <= threshold)
                   ? left->predict(x)
                   : right->predict(x);
    }
};

std::unique_ptr<RegTreeNode> fitRegTree(const std::vector<std::vector<double>>& X,
                                        const std::vector<double>& residuals,
                                        const std::vector<size_t>& indices,
                                        int depth,
                                        int max_depth,
                                        int min_samples_leaf,
                                        double reg_lambda) {
    auto node = std::make_unique<RegTreeNode>();
    const size_t n = indices.size();
    double sum_r = 0.0;
    for (size_t idx : indices) sum_r += residuals[idx];
    node->leaf_value = sum_r / (static_cast<double>(n) + reg_lambda);

    if (depth >= max_depth || n < static_cast<size_t>(2 * min_samples_leaf)) {
        return node;
    }

    const size_t n_feat = X.front().size();
    const double parent_score = (sum_r * sum_r) / (static_cast<double>(n) + reg_lambda);
    double best_gain = 1e-10;
    int best_feat = -1;
    double best_thresh = 0.0;

    if (n >= 48 && n_feat >= 4) {
        struct FeatBest {
            double gain = 1e-10;
            double thresh = 0.0;
            bool found = false;
        };
        std::vector<FeatBest> cands(n_feat);
        parallelFor(0, n_feat, [&](size_t f) {
            std::vector<size_t> sorted_idx = indices;
            std::sort(sorted_idx.begin(), sorted_idx.end(),
                      [&](size_t a, size_t b) { return X[a][f] < X[b][f]; });

            double left_sum = 0.0;
            for (size_t i = 0; i + static_cast<size_t>(min_samples_leaf) < n; ++i) {
                left_sum += residuals[sorted_idx[i]];
                const size_t left_cnt = i + 1;
                if (left_cnt < static_cast<size_t>(min_samples_leaf)) continue;

                const double cur_val = X[sorted_idx[i]][f];
                const double next_val = X[sorted_idx[i + 1]][f];
                if (next_val - cur_val <= 1e-12) continue;

                const size_t right_cnt = n - left_cnt;
                const double right_sum = sum_r - left_sum;
                const double gain = (left_sum * left_sum) / (static_cast<double>(left_cnt) + reg_lambda) +
                                    (right_sum * right_sum) / (static_cast<double>(right_cnt) + reg_lambda) -
                                    parent_score;
                if (gain > cands[f].gain) {
                    cands[f].gain = gain;
                    cands[f].thresh = 0.5 * (cur_val + next_val);
                    cands[f].found = true;
                }
            }
        });
        for (size_t f = 0; f < n_feat; ++f) {
            if (cands[f].found && cands[f].gain > best_gain) {
                best_gain = cands[f].gain;
                best_feat = static_cast<int>(f);
                best_thresh = cands[f].thresh;
            }
        }
    } else {
        std::vector<size_t> sorted_idx = indices;
        for (size_t f = 0; f < n_feat; ++f) {
            std::sort(sorted_idx.begin(), sorted_idx.end(),
                      [&](size_t a, size_t b) { return X[a][f] < X[b][f]; });

            double left_sum = 0.0;
            for (size_t i = 0; i + static_cast<size_t>(min_samples_leaf) < n; ++i) {
                left_sum += residuals[sorted_idx[i]];
                const size_t left_cnt = i + 1;
                if (left_cnt < static_cast<size_t>(min_samples_leaf)) continue;

                const double cur_val = X[sorted_idx[i]][f];
                const double next_val = X[sorted_idx[i + 1]][f];
                if (next_val - cur_val <= 1e-12) continue;

                const size_t right_cnt = n - left_cnt;
                const double right_sum = sum_r - left_sum;
                const double gain = (left_sum * left_sum) / (static_cast<double>(left_cnt) + reg_lambda) +
                                    (right_sum * right_sum) / (static_cast<double>(right_cnt) + reg_lambda) -
                                    parent_score;
                if (gain > best_gain) {
                    best_gain = gain;
                    best_feat = static_cast<int>(f);
                    best_thresh = 0.5 * (cur_val + next_val);
                }
            }
        }
    }

    if (best_feat < 0) return node;

    std::vector<size_t> left_idx, right_idx;
    left_idx.reserve(n);
    right_idx.reserve(n);
    for (size_t idx : indices) {
        if (X[idx][static_cast<size_t>(best_feat)] <= best_thresh) left_idx.push_back(idx);
        else right_idx.push_back(idx);
    }

    if (left_idx.size() < static_cast<size_t>(min_samples_leaf) ||
        right_idx.size() < static_cast<size_t>(min_samples_leaf)) {
        return node;
    }

    node->is_leaf = false;
    node->feature_idx = best_feat;
    node->threshold = best_thresh;
    node->left = fitRegTree(X, residuals, left_idx, depth + 1, max_depth, min_samples_leaf, reg_lambda);
    node->right = fitRegTree(X, residuals, right_idx, depth + 1, max_depth, min_samples_leaf, reg_lambda);
    return node;
}

} // namespace

ForecastResult fitRegularizedLinear(const std::vector<double>& y,
                                    int horizon,
                                    const ElasticNetConfig& cfg,
                                    const std::vector<double>& timestamps,
                                    const std::vector<std::vector<double>>& exog_train,
                                    const std::vector<std::vector<double>>& exog_future) {
    ForecastResult res;
    res.kind = ForecastModelKind::RegularizedLinear;
    if (!std::isfinite(cfg.l1_ratio) || !std::isfinite(cfg.alpha)) {
        res.error = "Invalid non-finite Elastic Net configuration.";
        return res;
    }
    const double l1_ratio = std::clamp(cfg.l1_ratio, 0.0, 1.0);
    if (l1_ratio <= 1e-6) res.model_name = "Lagged Ridge";
    else if (l1_ratio >= 1.0 - 1e-6) res.model_name = "Lagged Lasso";
    else res.model_name = "Lagged Elastic Net";

    const size_t n = y.size();
    const int L = std::clamp(cfg.num_lags, 2, static_cast<int>(std::max<size_t>(2, n / 4)));
    if (n < static_cast<size_t>(L + 10) || horizon < 1) {
        res.error = "Insufficient observations for lagged regularized regression.";
        return res;
    }
    for (double v : y) {
        if (!std::isfinite(v)) {
            res.error = "Input series contains non-finite values.";
            return res;
        }
    }

    // Skip differencing if ADF already rejects a unit root; no need to over-difference stationary data
    bool do_diff = cfg.use_differencing;
    if (do_diff) {
        const auto adf = runAdfTest(y, false);
        if (adf.ok && adf.stationary_5pct) do_diff = false;
    }

    std::vector<double> series = y;
    if (do_diff) {
        series.resize(n - 1);
        for (size_t i = 1; i < n; ++i) series[i - 1] = y[i] - y[i - 1];
    }

    const size_t ns = series.size();
    const bool has_cal = (timestamps.size() == n);
    const double dt_sec = has_cal ? inferStepSeconds(timestamps) : 86400.0;
    bool use_exog = !exog_train.empty();
    if (use_exog) {
        for (const auto& col : exog_train) {
            if (col.size() != n || !std::all_of(col.begin(), col.end(), [](double v) { return std::isfinite(v); })) {
                use_exog = false;
                break;
            }
        }
    }
    const size_t n_exog = use_exog ? exog_train.size() : 0;
    bool fut_valid = use_exog && (exog_future.size() == n_exog);
    if (fut_valid) {
        for (const auto& col : exog_future) {
            if (col.size() != static_cast<size_t>(horizon) ||
                !std::all_of(col.begin(), col.end(), [](double v) { return std::isfinite(v); })) {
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

    const size_t start = static_cast<size_t>(std::max(L, 4));
    if (ns <= start + 5) {
        res.error = "Insufficient rows after lag warmup.";
        return res;
    }

    const size_t m_rows = ns - start;
    std::vector<std::vector<double>> raw_X;
    raw_X.reserve(m_rows);
    Eigen::VectorXd yt(static_cast<Eigen::Index>(m_rows));

    for (size_t r = 0; r < m_rows; ++r) {
        const size_t t = start + r;
        const size_t orig_t = do_diff ? (t + 1) : t;
        std::vector<double> ex_row(n_exog);
        for (size_t c = 0; c < n_exog; ++c) ex_row[c] = exog_train[c][orig_t];
        raw_X.push_back(buildLagFeatureRow(series, t, L, has_cal ? timestamps[orig_t] : kNaN, has_cal, ex_row));
        yt(static_cast<Eigen::Index>(r)) = series[t];
    }

    const size_t p_feat = raw_X.front().size();
    Eigen::MatrixXd X(static_cast<Eigen::Index>(m_rows), static_cast<Eigen::Index>(p_feat));
    std::vector<double> f_mean(p_feat, 0.0), f_sd(p_feat, 1.0);

    for (size_t j = 0; j < p_feat; ++j) {
        double mean = 0.0;
        for (size_t r = 0; r < m_rows; ++r) mean += raw_X[r][j];
        mean /= static_cast<double>(m_rows);
        double var = 0.0;
        for (size_t r = 0; r < m_rows; ++r) {
            const double d = raw_X[r][j] - mean;
            var += d * d;
        }
        f_mean[j] = mean;
        // Floor feature std so constant columns do not blow up standardization
        f_sd[j] = std::max(std::sqrt(var / static_cast<double>(m_rows)), 1e-9);
        for (size_t r = 0; r < m_rows; ++r) {
            X(static_cast<Eigen::Index>(r), static_cast<Eigen::Index>(j)) = (raw_X[r][j] - f_mean[j]) / f_sd[j];
        }
    }

    const double y_mean = yt.mean();
    const Eigen::VectorXd yc = yt.array() - y_mean;
    const double y_scale = std::max(std::sqrt(yc.squaredNorm() / static_cast<double>(m_rows)), 1e-9);
    const double base_alpha = std::max(1e-6, cfg.alpha);
    const double lam1 = base_alpha * y_scale * l1_ratio;
    const double lam2 = base_alpha * (1.0 - l1_ratio);

    Eigen::VectorXd w = Eigen::VectorXd::Zero(static_cast<Eigen::Index>(p_feat));
    if (lam1 <= 1e-12) {
        // Exact closed-form Ridge via Eigen LDLT
        Eigen::MatrixXd A = (X.transpose() * X) / static_cast<double>(m_rows);
        A.diagonal().array() += std::max(lam2, 1e-8);
        w = A.ldlt().solve((X.transpose() * yc) / static_cast<double>(m_rows));
    } else {
        // Cyclic Coordinate Descent for Lasso / Elastic Net
        Eigen::VectorXd resid = yc;
        const double inv_m = 1.0 / static_cast<double>(m_rows);
        Eigen::VectorXd col_norm2(static_cast<Eigen::Index>(p_feat));
        for (size_t j = 0; j < p_feat; ++j) {
            col_norm2(static_cast<Eigen::Index>(j)) = X.col(static_cast<Eigen::Index>(j)).squaredNorm() * inv_m;
        }
        for (int iter = 0; iter < 500; ++iter) {
            double max_delta = 0.0;
            for (size_t j = 0; j < p_feat; ++j) {
                const Eigen::Index ji = static_cast<Eigen::Index>(j);
                const double old_w = w(ji);
                const double rho = X.col(ji).dot(resid) * inv_m + old_w * col_norm2(ji);
                const double denom = col_norm2(ji) + lam2;
                const double new_w = (denom > 1e-12) ? (softThreshold(rho, lam1) / denom) : 0.0;
                const double delta = new_w - old_w;
                if (std::abs(delta) > 0.0) {
                    w(ji) = new_w;
                    resid.noalias() -= X.col(ji) * delta;
                    max_delta = std::max(max_delta, std::abs(delta));
                }
            }
            if (max_delta < 1e-7) break;
        }
    }

    const Eigen::VectorXd pred_s = (X * w).array() + y_mean;
    res.fitted.assign(n, kNaN);
    res.residuals.assign(n, kNaN);
    double sse = 0.0;
    for (size_t r = 0; r < m_rows; ++r) {
        const size_t t = start + r;
        const size_t orig_t = do_diff ? (t + 1) : t;
        const double ps = pred_s(static_cast<Eigen::Index>(r));
        const double e = series[t] - ps;
        sse += e * e;
        res.residuals[orig_t] = e;
        res.fitted[orig_t] = do_diff ? (y[orig_t - 1] + ps) : ps;
    }

    int nnz = 0;
    for (Eigen::Index j = 0; j < w.size(); ++j) {
        if (std::abs(w(j)) > 1e-8) ++nnz;
    }
    const double sigma2 = std::max(sse / std::max<double>(1.0, static_cast<double>(m_rows) - static_cast<double>(nnz) - 1.0), 1e-18);

    // Recursive multi-step forecast
    std::vector<double> hist = series;
    hist.reserve(ns + static_cast<size_t>(horizon));
    res.point_forecast.resize(static_cast<size_t>(horizon));
    res.lower_80.resize(static_cast<size_t>(horizon));
    res.upper_80.resize(static_cast<size_t>(horizon));
    res.lower_95.resize(static_cast<size_t>(horizon));
    res.upper_95.resize(static_cast<size_t>(horizon));

    double cur_level = y.back();
    const double last_ts = has_cal ? timestamps.back() : kNaN;
    for (int h = 0; h < horizon; ++h) {
        std::vector<double> ex_row(n_exog);
        for (size_t c = 0; c < n_exog; ++c) ex_row[c] = exog_fut[c][static_cast<size_t>(h)];
        const double fut_ts = has_cal ? (last_ts + dt_sec * static_cast<double>(h + 1)) : kNaN;
        const auto f_raw = buildLagFeatureRow(hist, hist.size(), L, fut_ts, has_cal, ex_row);

        double ps = y_mean;
        for (size_t j = 0; j < p_feat; ++j) {
            ps += w(static_cast<Eigen::Index>(j)) * ((f_raw[j] - f_mean[j]) / f_sd[j]);
        }
        hist.push_back(ps);

        const double fc = do_diff ? (cur_level + ps) : ps;
        cur_level = fc;
        const double scale_h = do_diff ? std::sqrt(static_cast<double>(h + 1)) : std::sqrt(1.0 + 0.35 * static_cast<double>(h));
        const double se_h = std::sqrt(sigma2) * scale_h;

        res.point_forecast[static_cast<size_t>(h)] = fc;
        res.lower_80[static_cast<size_t>(h)] = fc - kZ80 * se_h;
        res.upper_80[static_cast<size_t>(h)] = fc + kZ80 * se_h;
        res.lower_95[static_cast<size_t>(h)] = fc - kZ95 * se_h;
        res.upper_95[static_cast<size_t>(h)] = fc + kZ95 * se_h;
    }

    res.log_likelihood = -0.5 * static_cast<double>(m_rows) * (std::log(2.0 * kPi * sigma2) + 1.0);
    res.aic = 2.0 * static_cast<double>(nnz + 2) - 2.0 * res.log_likelihood;
    res.bic = std::log(static_cast<double>(m_rows)) * static_cast<double>(nnz + 2) - 2.0 * res.log_likelihood;
    res.sigma2 = sigma2;
    res.converged = w.allFinite() && std::isfinite(sigma2);

    char buf[160];
    std::snprintf(buf, sizeof(buf), "%s | lags=%d l1=%.2f alpha=%.3f nnz=%d/%zu %s",
                  res.model_name.c_str(), L, l1_ratio, cfg.alpha, nnz, p_feat, do_diff ? "(d=1)" : "(d=0)");
    res.param_summary = buf;
    return res;
}

ForecastResult fitNativeGbdt(const std::vector<double>& y,
                             int horizon,
                             const GbdtConfig& cfg,
                             const std::vector<double>& timestamps,
                             const std::vector<std::vector<double>>& exog_train,
                             const std::vector<std::vector<double>>& exog_future) {
    ForecastResult res;
    res.model_name = "Native C++ GBDT";
    res.kind = ForecastModelKind::NativeGbdt;

    const size_t n = y.size();
    const int L = std::clamp(cfg.num_lags, 2, static_cast<int>(std::max<size_t>(2, n / 4)));
    if (n < static_cast<size_t>(L + 14) || horizon < 1 ||
        !std::isfinite(cfg.learning_rate) || !std::isfinite(cfg.reg_lambda)) {
        res.error = "Need at least 20 observations and finite hyperparameters for Native GBDT.";
        return res;
    }
    for (double v : y) {
        if (!std::isfinite(v)) {
            res.error = "Native GBDT input contains non-finite values.";
            return res;
        }
    }

    bool do_diff = cfg.use_differencing;
    if (do_diff) {
        const auto adf = runAdfTest(y, false);
        if (adf.ok && adf.stationary_5pct) do_diff = false;
    }

    std::vector<double> series = y;
    if (do_diff) {
        series.resize(n - 1);
        for (size_t i = 1; i < n; ++i) series[i - 1] = y[i] - y[i - 1];
    }

    const size_t ns = series.size();
    const bool has_cal = (timestamps.size() == n);
    const double dt_sec = has_cal ? inferStepSeconds(timestamps) : 86400.0;
    bool use_exog = !exog_train.empty();
    if (use_exog) {
        for (const auto& col : exog_train) {
            if (col.size() != n || !std::all_of(col.begin(), col.end(), [](double v) { return std::isfinite(v); })) {
                use_exog = false;
                break;
            }
        }
    }
    const size_t n_exog = use_exog ? exog_train.size() : 0;
    bool fut_valid = use_exog && (exog_future.size() == n_exog);
    if (fut_valid) {
        for (const auto& col : exog_future) {
            if (col.size() != static_cast<size_t>(horizon) ||
                !std::all_of(col.begin(), col.end(), [](double v) { return std::isfinite(v); })) {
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

    const size_t start = static_cast<size_t>(std::max(L, 4));
    if (ns <= start + 8) {
        res.error = "Insufficient training rows after lag warmup for GBDT.";
        return res;
    }

    const size_t m_rows = ns - start;
    std::vector<std::vector<double>> X;
    std::vector<double> target(m_rows);
    X.reserve(m_rows);

    for (size_t r = 0; r < m_rows; ++r) {
        const size_t t = start + r;
        const size_t orig_t = do_diff ? (t + 1) : t;
        std::vector<double> ex_row(n_exog);
        for (size_t c = 0; c < n_exog; ++c) ex_row[c] = exog_train[c][orig_t];
        X.push_back(buildLagFeatureRow(series, t, L, has_cal ? timestamps[orig_t] : kNaN, has_cal, ex_row));
        target[r] = series[t];
    }

    // Initialize F_0(x) = mean(target)
    double base_pred = 0.0;
    for (double v : target) base_pred += v;
    base_pred /= static_cast<double>(m_rows);

    std::vector<double> preds(m_rows, base_pred);
    std::vector<double> resid(m_rows, 0.0);
    std::vector<size_t> all_idx(m_rows);
    std::iota(all_idx.begin(), all_idx.end(), 0);

    const int n_trees = std::clamp(cfg.n_estimators, 10, 200);
    const int max_depth = std::clamp(cfg.max_depth, 1, 5);
    // Keep leaves populated so boosted trees cannot memorize single macro prints
    const int min_leaf = std::clamp(cfg.min_samples_leaf, 2, static_cast<int>(m_rows / 4));
    const double lr = std::clamp(cfg.learning_rate, 0.01, 0.5);
    const double reg_lam = std::max(0.1, cfg.reg_lambda);

    std::vector<std::unique_ptr<RegTreeNode>> trees;
    trees.reserve(static_cast<size_t>(n_trees));

    for (int m_iter = 0; m_iter < n_trees; ++m_iter) {
        for (size_t r = 0; r < m_rows; ++r) {
            resid[r] = target[r] - preds[r];
        }
        auto tree = fitRegTree(X, resid, all_idx, 0, max_depth, min_leaf, reg_lam);
        for (size_t r = 0; r < m_rows; ++r) {
            preds[r] += lr * tree->predict(X[r]);
        }
        trees.push_back(std::move(tree));
    }

    res.fitted.assign(n, kNaN);
    res.residuals.assign(n, kNaN);
    double sse = 0.0;
    for (size_t r = 0; r < m_rows; ++r) {
        const size_t t = start + r;
        const size_t orig_t = do_diff ? (t + 1) : t;
        const double e = target[r] - preds[r];
        sse += e * e;
        res.residuals[orig_t] = e;
        res.fitted[orig_t] = do_diff ? (y[orig_t - 1] + preds[r]) : preds[r];
    }

    // Inflate in-sample tree variance by 25% because GBDTs are famously optimistic about their own residuals
    const double sigma2 = std::max(sse / static_cast<double>(m_rows), 1e-18) * 1.25;

    std::vector<double> hist = series;
    hist.reserve(ns + static_cast<size_t>(horizon));
    res.point_forecast.resize(static_cast<size_t>(horizon));
    res.lower_80.resize(static_cast<size_t>(horizon));
    res.upper_80.resize(static_cast<size_t>(horizon));
    res.lower_95.resize(static_cast<size_t>(horizon));
    res.upper_95.resize(static_cast<size_t>(horizon));

    double cur_level = y.back();
    const double last_ts = has_cal ? timestamps.back() : kNaN;

    for (int h = 0; h < horizon; ++h) {
        std::vector<double> ex_row(n_exog);
        for (size_t c = 0; c < n_exog; ++c) ex_row[c] = exog_fut[c][static_cast<size_t>(h)];
        const double fut_ts = has_cal ? (last_ts + dt_sec * static_cast<double>(h + 1)) : kNaN;
        const auto f_row = buildLagFeatureRow(hist, hist.size(), L, fut_ts, has_cal, ex_row);

        double ps = base_pred;
        for (const auto& tree : trees) {
            ps += lr * tree->predict(f_row);
        }
        hist.push_back(ps);

        const double fc = do_diff ? (cur_level + ps) : ps;
        cur_level = fc;
        const double scale_h = do_diff ? std::sqrt(static_cast<double>(h + 1)) : std::sqrt(1.0 + 0.35 * static_cast<double>(h));
        const double se_h = std::sqrt(sigma2) * scale_h;

        res.point_forecast[static_cast<size_t>(h)] = fc;
        res.lower_80[static_cast<size_t>(h)] = fc - kZ80 * se_h;
        res.upper_80[static_cast<size_t>(h)] = fc + kZ80 * se_h;
        res.lower_95[static_cast<size_t>(h)] = fc - kZ95 * se_h;
        res.upper_95[static_cast<size_t>(h)] = fc + kZ95 * se_h;
    }

    res.log_likelihood = -0.5 * static_cast<double>(m_rows) * (std::log(2.0 * kPi * sigma2) + 1.0);
    const double eff_k = std::min<double>(static_cast<double>(m_rows) * 0.4, static_cast<double>(n_trees) * lr * 2.0);
    res.aic = 2.0 * eff_k - 2.0 * res.log_likelihood;
    res.bic = std::log(static_cast<double>(m_rows)) * eff_k - 2.0 * res.log_likelihood;
    res.sigma2 = sigma2;
    res.converged = std::isfinite(sigma2);

    char buf[160];
    std::snprintf(buf, sizeof(buf), "GBDT | %d trees, depth=%d, lr=%.2f, lags=%d %s",
                  n_trees, max_depth, lr, L, do_diff ? "(d=1)" : "(d=0)");
    res.param_summary = buf;
    return res;
}

} // namespace fiskal::quant
