#include "quant/ValidationAndSim.h"

#include "quant/DescriptiveStats.h"
#include "quant/MathUtils.h"
#include "quant/ParallelFor.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <numeric>
#include <random>

namespace fiskal::quant {

namespace {

constexpr double kZ80 = 1.2815515655446004;
constexpr double kZ95 = 1.9599639845400540;

double pinballLoss(double y_true, double y_quant, double q) noexcept {
    const double err = y_true - y_quant;
    return (err >= 0.0) ? (q * err) : ((q - 1.0) * err);
}

double quantileOfSorted(const std::vector<double>& s, double p) noexcept {
    if (s.empty()) return 0.0;
    const double pos = std::clamp(p, 0.0, 1.0) * static_cast<double>(s.size() - 1);
    const size_t lo = static_cast<size_t>(std::floor(pos));
    const size_t hi = static_cast<size_t>(std::ceil(pos));
    const double w = pos - static_cast<double>(lo);
    return s[lo] * (1.0 - w) + s[hi] * w;
}

ForecastResult fitModelByKind(ForecastModelKind kind,
                              const std::vector<double>& y,
                              int horizon,
                              const LeaderboardConfig& cfg,
                              const std::vector<double>& ts,
                              const std::vector<std::vector<double>>& exog_tr,
                              const std::vector<std::vector<double>>& exog_fut) {
    switch (kind) {
        case ForecastModelKind::Sarimax: {
            SarimaxConfig sc = cfg.sarimax_cfg;
            if (cfg.seasonal_period > 1) sc.seasonal_period = cfg.seasonal_period;
            return fitSarimax(y, horizon, sc, exog_tr, exog_fut);
        }
        case ForecastModelKind::AutoEts: {
            EtsConfig ec = cfg.ets_cfg;
            if (cfg.seasonal_period > 1) ec.seasonal_period = cfg.seasonal_period;
            return fitAutoEts(y, horizon, ec);
        }
        case ForecastModelKind::Theta:
            return fitTheta(y, horizon, cfg.seasonal_period);
        case ForecastModelKind::ProphetAdditive: {
            ProphetConfig pc = cfg.prophet_cfg;
            if (cfg.seasonal_period > 1) pc.seasonal_period = cfg.seasonal_period;
            return fitProphetAdditive(y, horizon, pc, exog_tr, exog_fut);
        }
        case ForecastModelKind::KalmanRts: {
            KalmanConfig kc = cfg.kalman_cfg;
            if (cfg.seasonal_period > 1) kc.seasonal_period = cfg.seasonal_period;
            return fitKalmanStateSpace(y, horizon, kc);
        }
        case ForecastModelKind::RegularizedLinear:
            return fitRegularizedLinear(y, horizon, cfg.enet_cfg, ts, exog_tr, exog_fut);
        case ForecastModelKind::NativeGbdt:
            return fitNativeGbdt(y, horizon, cfg.gbdt_cfg, ts, exog_tr, exog_fut);
        case ForecastModelKind::EnsembleStack:
            break;
    }
    ForecastResult empty;
    empty.error = "Unsupported model kind.";
    return empty;
}

ForecastResult buildWeightedEnsemble(const std::vector<const ForecastResult*>& models,
                                     const std::vector<double>& weights,
                                     int horizon,
                                     const std::vector<double>& actual_y) {
    const size_t train_len = actual_y.size();
    ForecastResult ens;
    ens.model_name = "Ensemble Stack";
    ens.kind = ForecastModelKind::EnsembleStack;
    if (models.empty() || weights.size() != models.size()) {
        ens.error = "No valid base models for ensemble.";
        return ens;
    }

    ens.point_forecast.assign(static_cast<size_t>(horizon), 0.0);
    ens.lower_80.assign(static_cast<size_t>(horizon), 0.0);
    ens.upper_80.assign(static_cast<size_t>(horizon), 0.0);
    ens.lower_95.assign(static_cast<size_t>(horizon), 0.0);
    ens.upper_95.assign(static_cast<size_t>(horizon), 0.0);
    ens.fitted.assign(train_len, std::numeric_limits<double>::quiet_NaN());
    ens.residuals.assign(train_len, std::numeric_limits<double>::quiet_NaN());

    for (int h = 0; h < horizon; ++h) {
        double mean_fc = 0.0;
        for (size_t i = 0; i < models.size(); ++i) {
            mean_fc += weights[i] * models[i]->point_forecast[static_cast<size_t>(h)];
        }
        // Law of total variance: within-model variance + between-model dispersion
        double within_var = 0.0;
        double between_var = 0.0;
        for (size_t i = 0; i < models.size(); ++i) {
            const double half95 = 0.5 * (models[i]->upper_95[static_cast<size_t>(h)] -
                                         models[i]->lower_95[static_cast<size_t>(h)]);
            const double sd_i = half95 / kZ95;
            within_var += weights[i] * sd_i * sd_i;
            const double diff = models[i]->point_forecast[static_cast<size_t>(h)] - mean_fc;
            between_var += weights[i] * diff * diff;
        }
        const double total_sd = std::sqrt(std::max(within_var + between_var, 1e-18));
        ens.point_forecast[static_cast<size_t>(h)] = mean_fc;
        ens.lower_80[static_cast<size_t>(h)] = mean_fc - kZ80 * total_sd;
        ens.upper_80[static_cast<size_t>(h)] = mean_fc + kZ80 * total_sd;
        ens.lower_95[static_cast<size_t>(h)] = mean_fc - kZ95 * total_sd;
        ens.upper_95[static_cast<size_t>(h)] = mean_fc + kZ95 * total_sd;
    }

    for (size_t t = 0; t < train_len; ++t) {
        double wsum = 0.0, fsum = 0.0;
        for (size_t i = 0; i < models.size(); ++i) {
            if (t < models[i]->fitted.size() && std::isfinite(models[i]->fitted[t])) {
                wsum += weights[i];
                fsum += weights[i] * models[i]->fitted[t];
            }
        }
        if (wsum > 0.0) {
            ens.fitted[t] = fsum / wsum;
            if (std::isfinite(actual_y[t])) {
                ens.residuals[t] = actual_y[t] - ens.fitted[t];
            }
        }
    }

    std::string summary = "Weighted Stack: ";
    for (size_t i = 0; i < models.size(); ++i) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%s%.0f%% %s", i ? " + " : "", weights[i] * 100.0,
                      models[i]->model_name.c_str());
        summary += buf;
    }
    ens.param_summary = summary;
    ens.converged = true;
    return ens;
}

} // namespace

const ForecastResult* LeaderboardReport::findForecast(ForecastModelKind kind) const noexcept {
    for (const auto& f : full_forecasts) {
        if (f.kind == kind) return &f;
    }
    return nullptr;
}

DieboldMarianoResult computeDieboldMariano(const std::vector<double>& errors_model,
                                           const std::vector<double>& errors_benchmark,
                                           int horizon) {
    DieboldMarianoResult res;
    const size_t n = std::min(errors_model.size(), errors_benchmark.size());
    if (n < 4) return res;

    // Loss differential d_t = e1_t^2 - e2_t^2
    std::vector<double> d(n);
    double d_bar = 0.0;
    for (size_t t = 0; t < n; ++t) {
        if (!std::isfinite(errors_model[t]) || !std::isfinite(errors_benchmark[t])) return res;
        d[t] = errors_model[t] * errors_model[t] - errors_benchmark[t] * errors_benchmark[t];
        d_bar += d[t];
    }
    d_bar /= static_cast<double>(n);

    // Newey-West / Bartlett HAC long-run variance up to lag L = max(0, h - 1)
    const int max_lag = std::clamp(horizon - 1, 0, static_cast<int>(n / 3));
    double gamma0 = 0.0;
    for (double v : d) gamma0 += (v - d_bar) * (v - d_bar);
    gamma0 /= static_cast<double>(n);

    double lrv = gamma0;
    for (int k = 1; k <= max_lag; ++k) {
        double gk = 0.0;
        for (size_t t = static_cast<size_t>(k); t < n; ++t) {
            gk += (d[t] - d_bar) * (d[t - static_cast<size_t>(k)] - d_bar);
        }
        gk /= static_cast<double>(n);
        const double w = 1.0 - static_cast<double>(k) / static_cast<double>(max_lag + 1);
        lrv += 2.0 * w * gk;
    }

    if (!std::isfinite(lrv)) return res;
    if (lrv <= 1e-24) {
        // Identical loss streams (zero HAC variance); call it a statistical draw
        res.statistic = 0.0;
        res.p_value = 1.0;
        res.significantly_different_5pct = false;
        res.ok = true;
        return res;
    }

    double dm = d_bar / std::sqrt(lrv / static_cast<double>(n));
    // Harvey, Leybourne & Newbold (1997) finite-sample adjustment
    const double nd = static_cast<double>(n);
    const double h = static_cast<double>(std::max(1, horizon));
    const double hln_num = nd + 1.0 - 2.0 * h + h * (h - 1.0) / nd;
    if (hln_num > 0.0) {
        dm *= std::sqrt(hln_num / nd);
    }
    if (!std::isfinite(dm)) return res;

    res.statistic = dm;
    res.p_value = twoSidedNormalPValue(dm);
    res.significantly_different_5pct = (res.p_value < 0.05);
    res.ok = true;
    return res;
}

LeaderboardReport runWalkForwardLeaderboard(
    const std::vector<double>& y,
    const LeaderboardConfig& cfg,
    const std::vector<double>& timestamps,
    const std::vector<std::vector<double>>& exog,
    const std::function<void(float)>& progress_cb,
    const std::atomic<bool>* cancel_flag) {
    LeaderboardReport report;
    const size_t n = y.size();
    if (n < 28 || cfg.forecast_horizon < 1) {
        report.error = (cfg.forecast_horizon < 1)
                           ? "Forecast horizon must be at least 1."
                           : "Need at least 28 finite observations for Walk-Forward Cross-Validation.";
        return report;
    }
    for (double v : y) {
        if (!std::isfinite(v)) {
            report.error = "Walk-Forward Cross-Validation input contains non-finite values.";
            return report;
        }
    }

    const int cv_h = std::clamp(cfg.cv_horizon, 2, static_cast<int>(n / 5));
    const int max_possible_folds = std::max(1, static_cast<int>((n - 20) / static_cast<size_t>(cv_h)));
    const int n_folds = std::clamp(cfg.cv_folds, 1, std::min(10, max_possible_folds));
    const int step = std::max(1, cv_h / 2);

    // Expanding-window origins ending at n - cv_h
    std::vector<size_t> origins;
    for (int f = n_folds - 1; f >= 0; --f) {
        const size_t back = static_cast<size_t>(cv_h + f * step);
        if (n > back + 18) {
            origins.push_back(n - back);
        }
    }
    if (origins.empty()) origins.push_back(n - static_cast<size_t>(cv_h));
    report.folds_completed = static_cast<int>(origins.size());

    // In-sample naive 1-step MAE denominator for MASE
    double naive_mae = 0.0;
    for (size_t i = 1; i < n; ++i) naive_mae += std::abs(y[i] - y[i - 1]);
    naive_mae = std::max(naive_mae / static_cast<double>(n - 1), 1e-12);

    static constexpr ForecastModelKind kBaseModels[] = {
        ForecastModelKind::Sarimax,
        ForecastModelKind::AutoEts,
        ForecastModelKind::Theta,
        ForecastModelKind::ProphetAdditive,
        ForecastModelKind::KalmanRts,
        ForecastModelKind::RegularizedLinear,
        ForecastModelKind::NativeGbdt
    };
    constexpr size_t kNumBase = sizeof(kBaseModels) / sizeof(kBaseModels[0]);

    struct ModelCvAccum {
        ForecastModelKind kind;
        std::string name;
        std::vector<double> errors;
        std::vector<double> y_true;
        std::vector<double> y_pred;
        std::vector<double> lo80, hi80, lo95, hi95;
        std::vector<double> prev_actual;
        bool valid = true;
    };
    std::vector<ModelCvAccum> accums(kNumBase);
    for (size_t m = 0; m < kNumBase; ++m) {
        accums[m].kind = kBaseModels[m];
        accums[m].name = forecastModelLabel(kBaseModels[m]);
    }

    const size_t total_steps = origins.size() * kNumBase + kNumBase;
    std::atomic<size_t> done_steps{0};
    std::mutex progress_mu;
    auto reportProgress = [&]() {
        const size_t done = done_steps.fetch_add(1, std::memory_order_relaxed) + 1;
        if (progress_cb) {
            std::lock_guard<std::mutex> lk(progress_mu);
            progress_cb(static_cast<float>(done) / static_cast<float>(total_steps));
        }
    };

    bool valid_exog = !exog.empty();
    if (valid_exog) {
        for (const auto& col : exog) {
            if (col.size() != n) {
                valid_exog = false;
                break;
            }
        }
    }

    // Pre-slice training/future windows once so all model workers read immutable fold data
    struct FoldSlice {
        size_t origin = 0;
        std::vector<double> y_tr;
        std::vector<double> ts_tr;
        std::vector<std::vector<double>> ex_tr;
        std::vector<std::vector<double>> ex_fut;
    };
    std::vector<FoldSlice> fold_slices(origins.size());
    for (size_t fold_i = 0; fold_i < origins.size(); ++fold_i) {
        auto& fs = fold_slices[fold_i];
        fs.origin = origins[fold_i];
        fs.y_tr.assign(y.begin(), y.begin() + static_cast<ptrdiff_t>(fs.origin));
        if (timestamps.size() == n) {
            fs.ts_tr.assign(timestamps.begin(), timestamps.begin() + static_cast<ptrdiff_t>(fs.origin));
        }
        if (valid_exog) {
            fs.ex_tr.resize(exog.size());
            fs.ex_fut.resize(exog.size());
            for (size_t c = 0; c < exog.size(); ++c) {
                fs.ex_tr[c].assign(exog[c].begin(), exog[c].begin() + static_cast<ptrdiff_t>(fs.origin));
                fs.ex_fut[c].assign(exog[c].begin() + static_cast<ptrdiff_t>(fs.origin),
                                    exog[c].begin() + static_cast<ptrdiff_t>(fs.origin + static_cast<size_t>(cv_h)));
            }
        }
    }

    // 1. Run walk-forward folds across all CPU cores (one model per parallel lane)
    std::atomic<bool> was_cancelled{false};
    parallelFor(0, kNumBase, [&](size_t m) {
        for (size_t fold_i = 0; fold_i < fold_slices.size(); ++fold_i) {
            if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
                was_cancelled.store(true, std::memory_order_relaxed);
                return;
            }
            const auto& fs = fold_slices[fold_i];
            auto fc = fitModelByKind(kBaseModels[m], fs.y_tr, cv_h, cfg, fs.ts_tr, fs.ex_tr, fs.ex_fut);
            if (!fc.converged || fc.point_forecast.size() != static_cast<size_t>(cv_h)) {
                accums[m].valid = false;
            } else {
                accums[m].name = fc.model_name;
                for (int h = 0; h < cv_h; ++h) {
                    const double actual = y[fs.origin + static_cast<size_t>(h)];
                    // Cumulative origin anchor avoids leaking unseen future actuals (no free accuracy from look-ahead)
                    const double origin_val = y[fs.origin - 1];
                    const double pred = fc.point_forecast[static_cast<size_t>(h)];
                    accums[m].y_true.push_back(actual);
                    accums[m].y_pred.push_back(pred);
                    accums[m].errors.push_back(actual - pred);
                    accums[m].lo80.push_back(fc.lower_80[static_cast<size_t>(h)]);
                    accums[m].hi80.push_back(fc.upper_80[static_cast<size_t>(h)]);
                    accums[m].lo95.push_back(fc.lower_95[static_cast<size_t>(h)]);
                    accums[m].hi95.push_back(fc.upper_95[static_cast<size_t>(h)]);
                    accums[m].prev_actual.push_back(origin_val);
                }
            }
            reportProgress();
        }
    });
    if (was_cancelled.load(std::memory_order_relaxed)) {
        report.error = "Leaderboard job cancelled.";
        return report;
    }

    // Helper to score an accumulator into a ModelLeaderboardEntry
    auto scoreAccum = [&](const ModelCvAccum& a) -> ModelLeaderboardEntry {
        ModelLeaderboardEntry e;
        e.model_name = a.name;
        e.kind = a.kind;
        e.oos_errors = a.errors;
        const size_t k = a.y_true.size();
        if (k == 0) return e;

        double sse = 0.0, sae = 0.0, mape_sum = 0.0, smape_sum = 0.0, pinball_sum = 0.0;
        size_t mape_cnt = 0, dir_hits = 0, cov80_hits = 0, cov95_hits = 0;

        for (size_t i = 0; i < k; ++i) {
            const double yt = a.y_true[i];
            const double yp = a.y_pred[i];
            const double err = yt - yp;
            sse += err * err;
            sae += std::abs(err);

            if (std::abs(yt) > 1e-8) {
                mape_sum += std::abs(err / yt);
                ++mape_cnt;
            }
            const double denom = std::abs(yt) + std::abs(yp);
            if (denom > 1e-12) {
                smape_sum += 2.0 * std::abs(err) / denom;
            }

            const double true_dir = yt - a.prev_actual[i];
            const double pred_dir = yp - a.prev_actual[i];
            if ((true_dir >= 0.0 && pred_dir >= 0.0) || (true_dir < 0.0 && pred_dir < 0.0)) {
                ++dir_hits;
            }

            if (yt >= a.lo80[i] && yt <= a.hi80[i]) ++cov80_hits;
            if (yt >= a.lo95[i] && yt <= a.hi95[i]) ++cov95_hits;

            // Multi-quantile pinball score (discrete CRPS approximation)
            const double pb = (pinballLoss(yt, a.lo95[i], 0.025) +
                               pinballLoss(yt, a.lo80[i], 0.10) +
                               pinballLoss(yt, yp, 0.50) +
                               pinballLoss(yt, a.hi80[i], 0.90) +
                               pinballLoss(yt, a.hi95[i], 0.975)) / 5.0;
            pinball_sum += pb;
        }

        const double kd = static_cast<double>(k);
        e.rmse = std::sqrt(sse / kd);
        e.mae = sae / kd;
        e.mape_pct = (mape_cnt > 0) ? (100.0 * mape_sum / static_cast<double>(mape_cnt)) : std::numeric_limits<double>::quiet_NaN();
        e.smape_pct = 100.0 * smape_sum / kd;
        e.mase = e.mae / naive_mae;
        e.directional_acc_pct = 100.0 * static_cast<double>(dir_hits) / kd;
        e.pinball_crps = pinball_sum / kd;
        e.coverage_80_pct = 100.0 * static_cast<double>(cov80_hits) / kd;
        e.coverage_95_pct = 100.0 * static_cast<double>(cov95_hits) / kd;
        return e;
    };

    for (const auto& acc : accums) {
        if (acc.valid && !acc.y_true.empty()) {
            auto entry = scoreAccum(acc);
            if (std::isfinite(entry.rmse)) {
                report.entries.push_back(std::move(entry));
            }
        }
    }

    // 2. Fit full-sample forecasts for every model in parallel across CPU cores
    std::vector<ForecastResult> full_fits(kNumBase);
    parallelFor(0, kNumBase, [&](size_t m) {
        if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
            was_cancelled.store(true, std::memory_order_relaxed);
            return;
        }
        full_fits[m] = fitModelByKind(kBaseModels[m], y, cfg.forecast_horizon, cfg, timestamps, exog, {});
        reportProgress();
    });
    if (was_cancelled.load(std::memory_order_relaxed)) {
        report.error = "Leaderboard job cancelled.";
        return report;
    }
    for (size_t m = 0; m < kNumBase; ++m) {
        auto& fc = full_fits[m];
        if (fc.converged) {
            for (auto& entry : report.entries) {
                if (entry.kind == fc.kind) {
                    entry.model_name = fc.model_name;
                    entry.aic = fc.aic;
                    entry.bic = fc.bic;
                }
            }
            report.full_forecasts.push_back(std::move(fc));
        }
    }

    if (report.entries.empty()) {
        report.error = "No forecasting models converged during cross-validation.";
        return report;
    }

    // Sort base entries by RMSE ascending
    std::sort(report.entries.begin(), report.entries.end(),
              [](const ModelLeaderboardEntry& a, const ModelLeaderboardEntry& b) { return a.rmse < b.rmse; });

    // 3. Build Ensemble Stack from top 3 base models (reward OOS survival via inverse squared RMSE)
    const size_t top_k = std::min<size_t>(3, report.entries.size());
    std::vector<double> raw_w(top_k, 0.0);
    double w_sum = 0.0;
    for (size_t i = 0; i < top_k; ++i) {
        const double inv = 1.0 / std::max(report.entries[i].rmse * report.entries[i].rmse, 1e-18);
        raw_w[i] = inv;
        w_sum += inv;
    }
    for (size_t i = 0; i < top_k; ++i) {
        raw_w[i] /= w_sum;
        report.entries[i].ensemble_weight = raw_w[i];
    }

    // Evaluate Ensemble OOS on CV folds
    ModelCvAccum ens_acc;
    ens_acc.kind = ForecastModelKind::EnsembleStack;
    ens_acc.name = "Ensemble Stack (Top-3)";
    const auto* ref_acc = &accums[0];
    for (const auto& a : accums) {
        if (a.kind == report.entries[0].kind) {
            ref_acc = &a;
            break;
        }
    }
    const size_t oos_n = ref_acc->y_true.size();
    ens_acc.y_true = ref_acc->y_true;
    ens_acc.prev_actual = ref_acc->prev_actual;
    ens_acc.y_pred.assign(oos_n, 0.0);
    ens_acc.lo80.assign(oos_n, 0.0);
    ens_acc.hi80.assign(oos_n, 0.0);
    ens_acc.lo95.assign(oos_n, 0.0);
    ens_acc.hi95.assign(oos_n, 0.0);
    ens_acc.errors.resize(oos_n);

    std::vector<const ForecastResult*> ens_base_fc;
    std::vector<double> ens_base_w;
    std::vector<const ModelCvAccum*> ens_cv_accs;
    std::vector<double> ens_cv_w;
    for (size_t i = 0; i < top_k; ++i) {
        const ForecastModelKind k = report.entries[i].kind;
        for (const auto& a : accums) {
            if (a.kind == k && a.y_true.size() == oos_n) {
                ens_cv_accs.push_back(&a);
                ens_cv_w.push_back(raw_w[i]);
                for (size_t j = 0; j < oos_n; ++j) {
                    ens_acc.y_pred[j] += raw_w[i] * a.y_pred[j];
                }
                break;
            }
        }
        if (const auto* f = report.findForecast(k)) {
            ens_base_fc.push_back(f);
            ens_base_w.push_back(raw_w[i]);
        }
    }
    for (size_t j = 0; j < oos_n; ++j) {
        double within_var = 0.0;
        double between_var = 0.0;
        for (size_t i = 0; i < ens_cv_accs.size(); ++i) {
            const auto& a = *ens_cv_accs[i];
            const double half95 = 0.5 * (a.hi95[j] - a.lo95[j]);
            const double sd_i = half95 / kZ95;
            within_var += ens_cv_w[i] * sd_i * sd_i;
            const double diff = a.y_pred[j] - ens_acc.y_pred[j];
            between_var += ens_cv_w[i] * diff * diff;
        }
        const double total_sd = std::sqrt(std::max(within_var + between_var, 1e-18));
        ens_acc.lo80[j] = ens_acc.y_pred[j] - kZ80 * total_sd;
        ens_acc.hi80[j] = ens_acc.y_pred[j] + kZ80 * total_sd;
        ens_acc.lo95[j] = ens_acc.y_pred[j] - kZ95 * total_sd;
        ens_acc.hi95[j] = ens_acc.y_pred[j] + kZ95 * total_sd;
        ens_acc.errors[j] = ens_acc.y_true[j] - ens_acc.y_pred[j];
    }

    if (!ens_base_fc.empty()) {
        double nw = 0.0;
        for (double w : ens_base_w) nw += w;
        for (double& w : ens_base_w) w /= nw;
        auto ens_fc = buildWeightedEnsemble(ens_base_fc, ens_base_w, cfg.forecast_horizon, y);
        ens_fc.model_name = "Ensemble Stack (Top-3)";
        report.full_forecasts.push_back(std::move(ens_fc));

        auto ens_entry = scoreAccum(ens_acc);
        if (std::isfinite(ens_entry.rmse)) {
            ens_entry.ensemble_weight = 1.0;
            report.entries.push_back(std::move(ens_entry));
        }
    }

    // Re-sort including Ensemble Stack & compute Diebold-Mariano vs #1 benchmark
    std::sort(report.entries.begin(), report.entries.end(),
              [](const ModelLeaderboardEntry& a, const ModelLeaderboardEntry& b) { return a.rmse < b.rmse; });

    report.best_model_name = report.entries.front().model_name;
    const auto& best_errs = report.entries.front().oos_errors;
    for (size_t i = 0; i < report.entries.size(); ++i) {
        if (i == 0) {
            report.entries[i].dm_vs_best.statistic = 0.0;
            report.entries[i].dm_vs_best.p_value = 1.0;
            report.entries[i].dm_vs_best.ok = true;
        } else {
            report.entries[i].dm_vs_best = computeDieboldMariano(report.entries[i].oos_errors, best_errs, cv_h);
        }
    }

    report.ok = true;
    return report;
}

const char* monteCarloProcessLabel(MonteCarloProcess proc) noexcept {
    switch (proc) {
        case MonteCarloProcess::Gbm:                      return "Geometric Brownian Motion (GBM)";
        case MonteCarloProcess::MertonJumpDiffusion:      return "Merton Jump-Diffusion";
        case MonteCarloProcess::StudentT:                 return "Student-t Fat-Tail Innovations";
        case MonteCarloProcess::StationaryBlockBootstrap: return "Stationary Block Bootstrap";
    }
    return "GBM";
}

MonteCarloResult runMonteCarloSimulation(
    const std::vector<double>& raw_series,
    const MonteCarloConfig& cfg,
    const std::function<void(float)>& progress_cb,
    const std::atomic<bool>* cancel_flag) {
    MonteCarloResult res;
    res.process = cfg.process;
    const std::vector<double> y = extractFiniteSeries(raw_series);
    if (y.size() < 12 || cfg.horizon < 1 || cfg.num_paths < 100 ||
        !std::isfinite(cfg.periods_per_year) || !std::isfinite(cfg.drift_shock_annual) ||
        !std::isfinite(cfg.vol_multiplier) || !std::isfinite(cfg.level_shock_pct)) {
        res.error = "Need at least 12 observations and finite parameters for Monte Carlo simulation.";
        return res;
    }

    const int n_paths = std::clamp(cfg.num_paths, 200, 25000);
    const int H = std::clamp(cfg.horizon, 1, 504);
    res.num_paths = n_paths;
    res.horizon = H;
    res.start_level = y.back();

    bool all_pos = true;
    for (double v : y) {
        if (v <= 0.0) {
            all_pos = false;
            break;
        }
    }
    res.multiplicative_mode = all_pos;
    res.shocked_start_level = all_pos
                                  ? (res.start_level * std::max(0.05, 1.0 + cfg.level_shock_pct))
                                  : (res.start_level + std::abs(res.start_level) * cfg.level_shock_pct);

    // Calibrate period increments (log returns for positive series, simple diffs otherwise)
    std::vector<double> inc(y.size() - 1);
    for (size_t i = 1; i < y.size(); ++i) {
        inc[i - 1] = all_pos ? std::log(y[i] / y[i - 1]) : (y[i] - y[i - 1]);
    }
    const size_t m = inc.size();
    double mu_per = 0.0;
    for (double r : inc) mu_per += r;
    mu_per /= static_cast<double>(m);

    double var_per = 0.0;
    for (double r : inc) var_per += (r - mu_per) * (r - mu_per);
    var_per = std::max(var_per / static_cast<double>(std::max<size_t>(1, m - 1)), 1e-12);
    const double sigma_per = std::sqrt(var_per);

    const double ppy = std::max(1.0, cfg.periods_per_year);
    const double add_scale = all_pos ? 1.0 : std::max(std::abs(res.start_level), 1.0);
    const double drift_shock_per = (cfg.drift_shock_annual / ppy) * add_scale;
    const double vol_mult = std::clamp(cfg.vol_multiplier, 0.25, 4.0);
    const double eff_sigma = sigma_per * vol_mult;

    // Calibrate Merton jumps from > 2.5 sigma surprises, the events models routinely label "once in a century"
    double jump_lambda = 0.02;
    double jump_mu = -0.02 * vol_mult * add_scale;
    double jump_sigma = std::max(eff_sigma * 2.0, 0.01 * add_scale);
    if (cfg.process == MonteCarloProcess::MertonJumpDiffusion) {
        std::vector<double> jumps;
        for (double r : inc) {
            if (std::abs(r - mu_per) > 2.5 * sigma_per) jumps.push_back(r - mu_per);
        }
        if (jumps.size() >= 3) {
            jump_lambda = std::clamp(static_cast<double>(jumps.size()) / static_cast<double>(m), 0.005, 0.25);
            double jm = 0.0;
            for (double j : jumps) jm += j;
            jm /= static_cast<double>(jumps.size());
            double jv = 0.0;
            for (double j : jumps) jv += (j - jm) * (j - jm);
            jump_mu = jm * vol_mult;
            jump_sigma = std::max(std::sqrt(jv / static_cast<double>(jumps.size())) * vol_mult, eff_sigma);
        }
    }

    // Calibrate Student-t MLE parameters
    StudentTFit t_fit;
    if (cfg.process == MonteCarloProcess::StudentT) {
        t_fit = fitStudentTMle(inc);
        if (!t_fit.converged || t_fit.df <= 2.05) {
            t_fit.mu = mu_per;
            t_fit.df = 5.0;
            // Match empirical variance: Var(scale * t_df) = scale^2 * df / (df - 2)
            t_fit.scale = sigma_per * std::sqrt((t_fit.df - 2.0) / t_fit.df);
        }
    }

    // Stationary block bootstrap expected block length (Politis & Romano 1994)
    const double avg_block_len = std::max(3.0, std::cbrt(static_cast<double>(m)));
    const double p_new_block = 1.0 / avg_block_len;

    // Store cross-sectional values at each step [h][path] for exact fan quantiles
    std::vector<std::vector<double>> cross(static_cast<size_t>(H + 1), std::vector<double>(static_cast<size_t>(n_paths)));
    const int kSampleCount = std::min(15, n_paths);
    res.sample_paths.assign(static_cast<size_t>(kSampleCount), std::vector<double>(static_cast<size_t>(H + 1), res.shocked_start_level));

    // Jump-compensated & Ito-adjusted drift for multiplicative GBM/Merton
    const double ito_adj = all_pos ? (-0.5 * (eff_sigma * eff_sigma - sigma_per * sigma_per)) : 0.0;
    const double jump_exp = std::clamp(jump_mu + 0.5 * jump_sigma * jump_sigma, -10.0, 10.0);
    const double jump_comp = (cfg.process == MonteCarloProcess::MertonJumpDiffusion && all_pos)
                                 ? (jump_lambda * (std::exp(jump_exp) - 1.0))
                                 : 0.0;
    const double gbm_drift = mu_per + drift_shock_per + ito_adj - jump_comp;

    // Deterministic multi-core path simulation (SplitMix64-seeded per 256-path block)
    auto splitmix64 = [](uint64_t x) noexcept {
        x += 0x9E3779B97F4A7C15ULL;
        x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
        x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
        return x ^ (x >> 31);
    };

    constexpr size_t kBlock = 256;
    const size_t n_blocks = (static_cast<size_t>(n_paths) + kBlock - 1) / kBlock;
    std::atomic<bool> mc_cancelled{false};
    std::atomic<size_t> blocks_done{0};
    std::mutex mc_prog_mu;

    parallelFor(0, n_blocks, [&](size_t blk) {
        if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
            mc_cancelled.store(true, std::memory_order_relaxed);
            return;
        }
        const size_t p_begin = blk * kBlock;
        const size_t p_end = std::min(static_cast<size_t>(n_paths), p_begin + kBlock);

        std::mt19937_64 rng(splitmix64(cfg.seed ^ (blk * 0xD6E8FEB86659FD93ULL)));
        std::normal_distribution<double> zdist(0.0, 1.0);
        std::poisson_distribution<int> jump_count_dist(jump_lambda);
        std::student_t_distribution<double> t_dist(std::max(2.1, t_fit.df));
        std::uniform_int_distribution<size_t> idx_dist(0, m - 1);
        std::uniform_real_distribution<double> u01(0.0, 1.0);

        for (size_t p = p_begin; p < p_end; ++p) {
            double cur = res.shocked_start_level;
            cross[0][p] = cur;
            size_t block_pos = idx_dist(rng);

            for (int h = 1; h <= H; ++h) {
                double step_inc = 0.0;
                switch (cfg.process) {
                    case MonteCarloProcess::Gbm:
                        step_inc = gbm_drift + eff_sigma * zdist(rng);
                        break;
                    case MonteCarloProcess::MertonJumpDiffusion: {
                        step_inc = gbm_drift + eff_sigma * zdist(rng);
                        const int nj = jump_count_dist(rng);
                        for (int j = 0; j < nj; ++j) {
                            step_inc += jump_mu + jump_sigma * zdist(rng);
                        }
                        break;
                    }
                    case MonteCarloProcess::StudentT:
                        step_inc = (t_fit.mu + drift_shock_per) + (t_fit.scale * vol_mult) * t_dist(rng);
                        break;
                    case MonteCarloProcess::StationaryBlockBootstrap: {
                        if (h > 1) {
                            if (u01(rng) < p_new_block) block_pos = idx_dist(rng);
                            else block_pos = (block_pos + 1) % m;
                        }
                        const double centered = inc[block_pos] - mu_per;
                        step_inc = (mu_per + drift_shock_per) + centered * vol_mult;
                        break;
                    }
                }

                if (all_pos) {
                    // Cap single-step log return at +/-200% so paths stay inside IEEE 754 reality
                    cur *= std::exp(std::clamp(step_inc, -2.0, 2.0));
                } else {
                    cur += step_inc;
                }
                cross[static_cast<size_t>(h)][p] = cur;
                if (p < static_cast<size_t>(kSampleCount)) {
                    res.sample_paths[p][static_cast<size_t>(h)] = cur;
                }
            }
        }

        const size_t done = blocks_done.fetch_add(1, std::memory_order_relaxed) + 1;
        if (progress_cb && ((done & 3) == 0 || done == n_blocks)) {
            std::lock_guard<std::mutex> lk(mc_prog_mu);
            progress_cb(0.85f * static_cast<float>(done) / static_cast<float>(n_blocks));
        }
    });

    if (mc_cancelled.load(std::memory_order_relaxed)) {
        res.error = "Monte Carlo simulation cancelled.";
        return res;
    }

    res.mean_path.resize(static_cast<size_t>(H + 1));
    res.p05.resize(static_cast<size_t>(H + 1));
    res.p10.resize(static_cast<size_t>(H + 1));
    res.p25.resize(static_cast<size_t>(H + 1));
    res.p50.resize(static_cast<size_t>(H + 1));
    res.p75.resize(static_cast<size_t>(H + 1));
    res.p90.resize(static_cast<size_t>(H + 1));
    res.p95.resize(static_cast<size_t>(H + 1));

    parallelFor(0, static_cast<size_t>(H + 1), [&](size_t h) {
        auto& slice = cross[h];
        double msum = 0.0;
        for (double v : slice) msum += v;
        res.mean_path[h] = msum / static_cast<double>(n_paths);

        std::sort(slice.begin(), slice.end());
        res.p05[h] = quantileOfSorted(slice, 0.05);
        res.p10[h] = quantileOfSorted(slice, 0.10);
        res.p25[h] = quantileOfSorted(slice, 0.25);
        res.p50[h] = quantileOfSorted(slice, 0.50);
        res.p75[h] = quantileOfSorted(slice, 0.75);
        res.p90[h] = quantileOfSorted(slice, 0.90);
        res.p95[h] = quantileOfSorted(slice, 0.95);
    });

    // Terminal distribution analytics & histogram
    const auto& term = cross.back(); // already sorted
    res.terminal_mean = res.mean_path.back();
    res.terminal_median = res.p50.back();

    size_t gains = 0;
    for (double v : term) {
        if (v > res.start_level) ++gains;
    }
    res.prob_gain_pct = 100.0 * static_cast<double>(gains) / static_cast<double>(n_paths);

    const double base_ref = std::max(std::abs(res.start_level), 1e-9);
    const size_t tail_cnt = std::max<size_t>(1, static_cast<size_t>(std::floor(0.05 * static_cast<double>(n_paths))));
    double tail_sum = 0.0;
    for (size_t i = 0; i < tail_cnt; ++i) tail_sum += term[i];
    const double cvar_level = tail_sum / static_cast<double>(tail_cnt);
    res.terminal_var_95 = 100.0 * (res.p05.back() - res.start_level) / base_ref;
    res.terminal_cvar_95 = 100.0 * (cvar_level - res.start_level) / base_ref;

    // Density histogram of terminal distribution (trimmed to P01..P99 so extreme jump outliers don't squash bins)
    const double h_lo = quantileOfSorted(term, 0.005);
    const double h_hi = quantileOfSorted(term, 0.995);
    const double span = h_hi - h_lo;
    if (span > 1e-12) {
        constexpr int kBins = 36;
        const double bw = span / static_cast<double>(kBins);
        res.terminal_bin_width = bw;
        res.terminal_bin_centers.resize(kBins);
        res.terminal_bin_densities.assign(kBins, 0.0);
        res.terminal_bin_pct.assign(kBins, 0.0);
        for (int b = 0; b < kBins; ++b) {
            res.terminal_bin_centers[static_cast<size_t>(b)] = h_lo + (static_cast<double>(b) + 0.5) * bw;
        }
        size_t in_range = 0;
        for (double v : term) {
            if (v < h_lo || v > h_hi) continue;
            int idx = std::clamp(static_cast<int>(std::floor((v - h_lo) / bw)), 0, kBins - 1);
            res.terminal_bin_densities[static_cast<size_t>(idx)] += 1.0;
            res.terminal_bin_pct[static_cast<size_t>(idx)] += 1.0;
            ++in_range;
        }
        if (in_range > 0) {
            for (double& d : res.terminal_bin_densities) d /= (static_cast<double>(in_range) * bw);
        }
        if (n_paths > 0) {
            const double inv_n = 100.0 / static_cast<double>(n_paths);
            for (double& p : res.terminal_bin_pct) p *= inv_n;
        }
    }

    char cbuf[196];
    if (cfg.process == MonteCarloProcess::StudentT) {
        std::snprintf(cbuf, sizeof(cbuf), "Student-t (df=%.2f) | ann vol=%.1f%% (x%.2f)",
                      t_fit.df, eff_sigma * std::sqrt(ppy) * 100.0, vol_mult);
    } else if (cfg.process == MonteCarloProcess::MertonJumpDiffusion) {
        std::snprintf(cbuf, sizeof(cbuf), "Merton JD | lam=%.3f/step, j_mu=%.2f%%, vol=%.1f%%",
                      jump_lambda, jump_mu * 100.0, eff_sigma * std::sqrt(ppy) * 100.0);
    } else if (cfg.process == MonteCarloProcess::StationaryBlockBootstrap) {
        std::snprintf(cbuf, sizeof(cbuf), "Block Bootstrap | E[L]=%.1f | vol mult=%.2fx",
                      avg_block_len, vol_mult);
    } else {
        std::snprintf(cbuf, sizeof(cbuf), "GBM | ann drift=%.2f%%, ann vol=%.1f%%",
                      gbm_drift * ppy * 100.0, eff_sigma * std::sqrt(ppy) * 100.0);
    }
    res.calibration_summary = cbuf;
    if (progress_cb) progress_cb(1.0f);
    res.ok = true;
    return res;
}

} // namespace fiskal::quant
