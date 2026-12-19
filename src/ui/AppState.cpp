#include "ui/AppState.h"

#include "ui/Theme.h"

#include "data/Exporters.h"
#include "data/GoogleSheetsFetcher.h"
#include "data/Parsers.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <memory>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <commdlg.h>
#endif

namespace fiskal::ui {

const char* workspaceTabLabel(WorkspaceTab tab) noexcept {
    switch (tab) {
        case WorkspaceTab::DataEtl:          return "Data & ETL";
        case WorkspaceTab::ForecastLab:      return "Forecast Lab";
        case WorkspaceTab::RiskFactors:      return "Risk & Factors";
        case WorkspaceTab::PortfolioStatArb: return "Portfolio & Stat-Arb";
        case WorkspaceTab::CorporateDcf:     return "Corporate & DCF";
        case WorkspaceTab::DerivativesRates: return "Derivatives & Rates";
        case WorkspaceTab::SignalsBacktest:  return "Signals & Backtest";
    }
    return "Data & ETL";
}

void AppState::initWithDefaultSample() {
    loadSample(data::SampleDatasetId::MultiAssetBasket);
}

void AppState::loadSample(data::SampleDatasetId id) {
    ++workbook_gen;
    workbook = data::createSampleDataset(id);
    pipeline_cfg = data::TransformPipelineConfig{};
    selected_series_name.clear();
    portfolio.bl_views.clear();
    join_left_sheet = 0;
    join_right_sheet = (workbook.sheets.size() > 1) ? 1 : 0;
    rebuildWorkingTableAsync();
    setToast("Loaded " + workbook.source_name, false, 3.5f);
}

void AppState::loadFileAsync(const std::string& filepath) {
    if (filepath.empty()) return;
    const uint64_t wb_gen = ++workbook_gen;
    auto result_ptr = std::make_shared<data::LoadResult>();
    const std::string fname = std::filesystem::path(filepath).filename().string();

    worker.submit(
        "Loading " + fname + "...",
        [filepath, result_ptr](quant::JobHandle& job) {
            job.setProgress(0.2f);
            *result_ptr = data::loadWorkbookFromFile(filepath);
            job.setProgress(0.95f);
        },
        [this, wb_gen, result_ptr](const quant::JobHandle& job) {
            if (wb_gen != workbook_gen || job.isCancelled()) return;
            if (!job.error.empty()) {
                setToast("Load failed: " + job.error, true, 6.0f);
                return;
            }
            if (!result_ptr->ok()) {
                setToast(result_ptr->error, true, 6.0f);
                return;
            }
            workbook = std::move(result_ptr->workbook);
            pipeline_cfg = data::TransformPipelineConfig{};
            selected_series_name.clear();
            portfolio.bl_views.clear();
            join_left_sheet = 0;
            join_right_sheet = (workbook.sheets.size() > 1) ? 1 : 0;
            auto_compare_on_next_rebuild = true;
            setToast("Loaded " + workbook.source_name + " (" + std::to_string(workbook.sheets.size()) + " sheet(s))", false);
            rebuildWorkingTableAsync();
        });
}

void AppState::loadGoogleSheetAsync(const std::string& url) {
    if (url.empty()) {
        setToast("Please provide a Google Sheets URL.", true);
        return;
    }
    const uint64_t wb_gen = ++workbook_gen;
    auto result_ptr = std::make_shared<data::LoadResult>();
    worker.submit(
        "Fetching Google Sheet...",
        [url, result_ptr](quant::JobHandle& job) {
            job.setProgress(0.15f);
            *result_ptr = data::fetchGoogleSheetOrUrl(url);
            job.setProgress(0.95f);
        },
        [this, wb_gen, result_ptr](const quant::JobHandle& job) {
            if (wb_gen != workbook_gen || job.isCancelled()) return;
            if (!job.error.empty()) {
                setToast("Fetch error: " + job.error, true, 7.0f);
                return;
            }
            if (!result_ptr->ok()) {
                setToast(result_ptr->error, true, 7.0f);
                return;
            }
            workbook = std::move(result_ptr->workbook);
            pipeline_cfg = data::TransformPipelineConfig{};
            selected_series_name.clear();
            portfolio.bl_views.clear();
            join_left_sheet = 0;
            join_right_sheet = (workbook.sheets.size() > 1) ? 1 : 0;
            auto_compare_on_next_rebuild = true;
            setToast("Imported Google Sheet (" + std::to_string(workbook.activeSheet()->rowCount()) + " rows)", false);
            rebuildWorkingTableAsync();
        });
}

void AppState::mergeExternalFileAsync(const std::string& filepath, data::JoinType join_type) {
    if (filepath.empty() || !workbook.activeSheet()) return;
    const uint64_t wb_gen = workbook_gen;
    const data::DataTable left_copy = *workbook.activeSheet();
    auto merged_ptr = std::make_shared<data::DataTable>();
    auto err_ptr = std::make_shared<std::string>();

    worker.submit(
        "Merging external dataset on Date...",
        [filepath, left_copy, join_type, merged_ptr, err_ptr](quant::JobHandle& job) {
            job.setProgress(0.25f);
            data::LoadResult loaded = data::loadWorkbookFromFile(filepath);
            if (!loaded.ok()) {
                *err_ptr = loaded.error;
                return;
            }
            job.setProgress(0.65f);
            *merged_ptr = data::joinTablesOnDate(left_copy, loaded.workbook.sheets.front(), join_type, *err_ptr);
        },
        [this, wb_gen, merged_ptr, err_ptr](const quant::JobHandle& job) {
            if (wb_gen != workbook_gen || job.isCancelled()) return;
            if (!job.error.empty()) {
                setToast("Join failed: " + job.error, true, 6.0f);
                return;
            }
            if (!err_ptr->empty() || merged_ptr->empty()) {
                setToast("Join failed: " + *err_ptr, true, 6.0f);
                return;
            }
            workbook.sheets.push_back(std::move(*merged_ptr));
            workbook.active_sheet_index = static_cast<int>(workbook.sheets.size()) - 1;
            setToast("Merged sheet added: " + workbook.activeSheet()->name, false);
            rebuildWorkingTableAsync();
        });
}

void AppState::joinWorkbookSheets(int left_idx, int right_idx, data::JoinType join_type) {
    if (left_idx < 0 || right_idx < 0 ||
        left_idx >= static_cast<int>(workbook.sheets.size()) ||
        right_idx >= static_cast<int>(workbook.sheets.size()) ||
        left_idx == right_idx) {
        setToast("Select two distinct sheets to join.", true);
        return;
    }

    std::string err;
    data::DataTable merged = data::joinTablesOnDate(
        workbook.sheets[static_cast<size_t>(left_idx)],
        workbook.sheets[static_cast<size_t>(right_idx)],
        join_type, err);
    if (!err.empty() || merged.empty()) {
        setToast("Join failed: " + err, true, 6.0f);
        return;
    }

    workbook.sheets.push_back(std::move(merged));
    workbook.active_sheet_index = static_cast<int>(workbook.sheets.size()) - 1;
    setToast("Created joined sheet: " + workbook.activeSheet()->name +
             " (" + std::to_string(workbook.activeSheet()->rowCount()) + " rows)", false);
    rebuildWorkingTableAsync();
}

void AppState::selectSheet(int index) {
    if (index < 0 || index >= static_cast<int>(workbook.sheets.size())) return;
    if (workbook.active_sheet_index == index) return;
    workbook.active_sheet_index = index;
    selected_series_name.clear();
    portfolio.bl_views.clear();
    rebuildWorkingTableAsync();
}

void AppState::rebuildWorkingTableAsync() {
    const data::DataTable* sheet = workbook.activeSheet();
    if (!sheet) {
        working_table = data::DataTable{};
        working_snapshot.reset();
        raw_sheet_snapshot.reset();
        health_report = quant::DatasetHealthReport{};
        return;
    }

    const uint64_t gen = ++pipeline_generation;
    if (!raw_sheet_snapshot || raw_snapshot_wb_gen != workbook_gen ||
        raw_snapshot_sheet_idx != workbook.active_sheet_index) {
        raw_sheet_snapshot = std::make_shared<const data::DataTable>(*sheet);
        raw_snapshot_wb_gen = workbook_gen;
        raw_snapshot_sheet_idx = workbook.active_sheet_index;
    }
    const auto raw_snap = raw_sheet_snapshot;
    const data::TransformPipelineConfig cfg_copy = pipeline_cfg;

    struct PipelineOutput {
        std::shared_ptr<const data::DataTable> table_ptr;
        quant::DatasetHealthReport health;
        double fitted_lambda = 0.5;
    };
    auto out = std::make_shared<PipelineOutput>();

    worker.submit(
        "Running ETL & Descriptive Analytics...",
        [raw_snap, cfg_copy, out](quant::JobHandle& job) {
            job.setProgress(0.20f);
            const bool is_noop = (cfg_copy.imputation == data::ImputationMethod::None &&
                                  cfg_copy.resample == data::ResampleFrequency::None &&
                                  !cfg_copy.enable_winsorize &&
                                  cfg_copy.series_transform == data::SeriesTransform::RawLevel);
            if (is_noop) {
                out->table_ptr = raw_snap;
            } else {
                out->table_ptr = std::make_shared<data::DataTable>(
                    data::applyTransformPipeline(*raw_snap, cfg_copy, &out->fitted_lambda));
            }
            if (job.isCancelled()) return;
            job.setProgress(0.55f);
            out->health = quant::computeDatasetHealth(*out->table_ptr);
            job.setProgress(0.95f);
        },
        [this, gen, out](const quant::JobHandle& job) {
            if (gen != pipeline_generation || job.isCancelled() || !job.error.empty()) return;
            working_snapshot = out->table_ptr;
            working_table = *out->table_ptr;
            health_report = std::move(out->health);
            fitted_boxcox_lambda = out->fitted_lambda;
            raw_col_missing_counts.clear();
            if (const auto* raw_s = workbook.activeSheet()) {
                raw_col_missing_counts.reserve(raw_s->columns.size());
                for (const auto& c : raw_s->columns) raw_col_missing_counts.push_back(c.missingCount());
            }
            forecast.leaderboard = quant::LeaderboardReport{};
            forecast.mc_result = quant::MonteCarloResult{};
            notifyPlotsDataChanged();

            // Keep selected series valid
            if (selected_series_name.empty() || working_table.findColumnIndex(selected_series_name) < 0) {
                const int target_idx = working_table.findTargetColumnIndex();
                if (target_idx >= 0) {
                    selected_series_name = working_table.columns[static_cast<size_t>(target_idx)].name;
                }
            }

            // Refresh active analytical tab automatically when dataset changes
            const bool auto_compare = auto_compare_on_next_rebuild;
            auto_compare_on_next_rebuild = false;
            if (auto_compare) {
                runForecastLeaderboardAsync(true);
            } else if (active_tab == WorkspaceTab::ForecastLab) {
                runForecastAutoFitAsync();
            }
            if (active_tab == WorkspaceTab::RiskFactors) {
                runRiskAndFactorsAsync();
            } else if (active_tab == WorkspaceTab::PortfolioStatArb) {
                runPortfolioAndStatArbAsync();
            } else if (active_tab == WorkspaceTab::CorporateDcf) {
                syncCorporateFromWorkbook();
            } else if (active_tab == WorkspaceTab::DerivativesRates) {
                syncDerivativesFromWorkbook();
            } else if (active_tab == WorkspaceTab::SignalsBacktest) {
                runSignalsAndBacktestAsync();
            }
        });
}

namespace {

struct ExtractedSeriesBundle {
    std::string name;
    std::vector<double> x;
    std::vector<double> y;
    std::vector<std::vector<double>> exog;
    bool has_date = false;
    double step_x = 1.0;
    data::CalendarStep calendar_step = data::CalendarStep::FixedSeconds;
    double periods_per_year = 252.0;
    int inferred_seasonal_period = 1;
};

ExtractedSeriesBundle extractForecastBundle(const AppState& state) {
    ExtractedSeriesBundle b;
    const auto& tbl = state.working_table;
    const int y_idx = state.activeSeriesColumnIndex();
    if (y_idx < 0 || tbl.empty()) return b;

    const auto& y_col = tbl.columns[static_cast<size_t>(y_idx)];
    b.name = y_col.name;
    const int d_idx = tbl.findDateColumnIndex();
    b.has_date = (d_idx >= 0);

    std::vector<int> feat_cols;
    if (state.forecast.use_exogenous) {
        for (int fi : tbl.findFeatureColumnIndices()) {
            if (fi != y_idx && feat_cols.size() < 4) feat_cols.push_back(fi);
        }
    }
    b.exog.resize(feat_cols.size());

    const size_t nrows = tbl.rowCount();
    b.x.reserve(nrows);
    b.y.reserve(nrows);
    for (size_t r = 0; r < nrows; ++r) {
        const double yv = y_col.numeric_values[r];
        if (!std::isfinite(yv)) continue;
        const double xv = b.has_date ? tbl.columns[static_cast<size_t>(d_idx)].numeric_values[r]
                                     : static_cast<double>(r);
        if (!std::isfinite(xv)) continue;

        bool ex_ok = true;
        for (int fi : feat_cols) {
            if (!std::isfinite(tbl.columns[static_cast<size_t>(fi)].numeric_values[r])) {
                ex_ok = false;
                break;
            }
        }
        if (!ex_ok) continue;

        b.x.push_back(xv);
        b.y.push_back(yv);
        for (size_t c = 0; c < feat_cols.size(); ++c) {
            b.exog[c].push_back(tbl.columns[static_cast<size_t>(feat_cols[c])].numeric_values[r]);
        }
    }

    // Drop exogenous columns if alignment left too few rows; fallback to target-only
    if (b.y.size() < 16 && !feat_cols.empty()) {
        b.x.clear();
        b.y.clear();
        b.exog.clear();
        for (size_t r = 0; r < nrows; ++r) {
            const double yv = y_col.numeric_values[r];
            const double xv = b.has_date ? tbl.columns[static_cast<size_t>(d_idx)].numeric_values[r]
                                         : static_cast<double>(r);
            if (std::isfinite(xv) && std::isfinite(yv)) {
                b.x.push_back(xv);
                b.y.push_back(yv);
            }
        }
    }

    if (b.x.size() >= 2) {
        std::vector<double> dx;
        dx.reserve(b.x.size() - 1);
        for (size_t i = 1; i < b.x.size(); ++i) {
            const double d = b.x[i] - b.x[i - 1];
            if (d > 0.0) dx.push_back(d);
        }
        if (!dx.empty()) {
            std::sort(dx.begin(), dx.end());
            b.step_x = dx[dx.size() / 2];
        }
    }

    const std::string& freq = state.health_report.inferred_frequency;
    b.calendar_step = b.has_date ? data::calendarStepFromFrequency(freq) : data::CalendarStep::FixedSeconds;
    if (freq == "Daily") {
        b.periods_per_year = 252.0;
        b.inferred_seasonal_period = 5;
    } else if (freq == "Weekly") {
        b.periods_per_year = 52.0;
        b.inferred_seasonal_period = 4;
    } else if (freq == "Monthly") {
        b.periods_per_year = 12.0;
        b.inferred_seasonal_period = 12;
    } else if (freq == "Quarterly") {
        b.periods_per_year = 4.0;
        b.inferred_seasonal_period = 4;
    } else if (freq == "Annual") {
        b.periods_per_year = 1.0;
        b.inferred_seasonal_period = 1;
    }
    return b;
}

} // namespace

void AppState::runForecastAutoFitAsync() {
    auto bundle = extractForecastBundle(*this);
    forecast.attempted_pipeline_gen = pipeline_generation;
    forecast.attempted_series_name = selected_series_name;
    if (bundle.y.size() < 12) {
        setToast("Need at least 12 valid observations in target series to forecast.", true);
        return;
    }

    if (forecast.auto_seasonal_period) {
        forecast.seasonal_period = bundle.inferred_seasonal_period;
    }
    const int horizon = std::clamp(forecast.horizon, 2, 180);
    const int seas = std::max(1, forecast.seasonal_period);
    const auto kind = forecast.active_model;
    const auto sar_cfg = forecast.sarimax_cfg;
    const auto ets_cfg = forecast.ets_cfg;
    const auto pro_cfg = forecast.prophet_cfg;
    const auto kal_cfg = forecast.kalman_cfg;
    const auto en_cfg = forecast.enet_cfg;
    const auto gb_cfg = forecast.gbdt_cfg;
    const double ewma_lam = forecast.ewma_lambda;
    const uint64_t job_gen = ++forecast_job_gen;
    const uint64_t pipe_gen = pipeline_generation;

    struct FitOutput {
        ExtractedSeriesBundle bundle;
        quant::EconometricDiagnosticsReport econ;
        quant::ForecastResult fc;
        quant::VolatilityModelResult v_ewma;
        quant::VolatilityModelResult v_garch;
        quant::VolatilityModelResult v_gjr;
        bool vol_from_levels = false;
    };
    auto out = std::make_shared<FitOutput>();
    out->bundle = std::move(bundle);

    worker.submit(
        std::string("Fitting ") + quant::forecastModelLabel(kind) + " & Diagnostics...",
        [out, horizon, seas, kind, sar_cfg, ets_cfg, pro_cfg, kal_cfg, en_cfg, gb_cfg, ewma_lam](quant::JobHandle& job) {
            job.setProgress(0.10f);
            out->econ = quant::computeEconometricDiagnostics(out->bundle.y, 24);
            if (job.isCancelled()) return;
            job.setProgress(0.35f);

            const auto& y = out->bundle.y;
            const auto& ts = out->bundle.has_date ? out->bundle.x : std::vector<double>{};
            const auto& ex = out->bundle.exog;

            switch (kind) {
                case quant::ForecastModelKind::Sarimax: {
                    auto c = sar_cfg;
                    c.seasonal_period = seas;
                    out->fc = quant::fitSarimax(y, horizon, c, ex);
                    break;
                }
                case quant::ForecastModelKind::AutoEts: {
                    auto c = ets_cfg;
                    c.seasonal_period = seas;
                    out->fc = quant::fitAutoEts(y, horizon, c);
                    break;
                }
                case quant::ForecastModelKind::Theta:
                    out->fc = quant::fitTheta(y, horizon, seas);
                    break;
                case quant::ForecastModelKind::ProphetAdditive: {
                    auto c = pro_cfg;
                    c.seasonal_period = (seas > 1) ? seas : 12;
                    out->fc = quant::fitProphetAdditive(y, horizon, c, ex);
                    break;
                }
                case quant::ForecastModelKind::KalmanRts: {
                    auto c = kal_cfg;
                    c.seasonal_period = seas;
                    out->fc = quant::fitKalmanStateSpace(y, horizon, c);
                    break;
                }
                case quant::ForecastModelKind::RegularizedLinear:
                    out->fc = quant::fitRegularizedLinear(y, horizon, en_cfg, ts, ex);
                    break;
                case quant::ForecastModelKind::NativeGbdt:
                    out->fc = quant::fitNativeGbdt(y, horizon, gb_cfg, ts, ex);
                    break;
                case quant::ForecastModelKind::EnsembleStack: {
                    // Quick ensemble of SARIMA + Auto-ETS + Theta if leaderboard not yet run
                    auto f1 = quant::fitSarimax(y, horizon, sar_cfg, ex);
                    auto f2 = quant::fitAutoEts(y, horizon, ets_cfg);
                    auto f3 = quant::fitTheta(y, horizon, seas);
                    quant::ForecastResult ens;
                    ens.model_name = "Ensemble Stack";
                    ens.kind = quant::ForecastModelKind::EnsembleStack;
                    std::vector<const quant::ForecastResult*> valid;
                    if (f1.converged) valid.push_back(&f1);
                    if (f2.converged) valid.push_back(&f2);
                    if (f3.converged) valid.push_back(&f3);
                    if (!valid.empty()) {
                        ens.point_forecast.assign(static_cast<size_t>(horizon), 0.0);
                        ens.lower_80.assign(static_cast<size_t>(horizon), 0.0);
                        ens.upper_80.assign(static_cast<size_t>(horizon), 0.0);
                        ens.lower_95.assign(static_cast<size_t>(horizon), 0.0);
                        ens.upper_95.assign(static_cast<size_t>(horizon), 0.0);
                        const double w = 1.0 / static_cast<double>(valid.size());
                        for (const auto* f : valid) {
                            for (int h = 0; h < horizon; ++h) {
                                ens.point_forecast[static_cast<size_t>(h)] += w * f->point_forecast[static_cast<size_t>(h)];
                                ens.lower_80[static_cast<size_t>(h)] += w * f->lower_80[static_cast<size_t>(h)];
                                ens.upper_80[static_cast<size_t>(h)] += w * f->upper_80[static_cast<size_t>(h)];
                                ens.lower_95[static_cast<size_t>(h)] += w * f->lower_95[static_cast<size_t>(h)];
                                ens.upper_95[static_cast<size_t>(h)] += w * f->upper_95[static_cast<size_t>(h)];
                            }
                        }
                        ens.param_summary = "Equal Blend (run Leaderboard for CV-optimal weights)";
                        ens.converged = true;
                    }
                    out->fc = std::move(ens);
                    break;
                }
            }

            if (job.isCancelled()) return;
            job.setProgress(0.75f);

            const auto rets = quant::prepareReturnSeries(y, &out->vol_from_levels);
            const int vol_h = std::max(horizon, 21);
            out->v_ewma = quant::fitEwmaVolatility(rets, vol_h, ewma_lam, out->bundle.periods_per_year);
            out->v_garch = quant::fitGarch11(rets, vol_h, out->bundle.periods_per_year);
            out->v_gjr = quant::fitGjrGarch11(rets, vol_h, out->bundle.periods_per_year);
            job.setProgress(0.98f);
        },
        [this, job_gen, pipe_gen, out](const quant::JobHandle& job) {
            if (job_gen != forecast_job_gen || pipe_gen != pipeline_generation || job.isCancelled() || !job.error.empty()) return;
            forecast.fitted_series_name = out->bundle.name;
            forecast.fitted_pipeline_gen = pipe_gen;
            forecast.hist_x = std::move(out->bundle.x);
            forecast.hist_y = std::move(out->bundle.y);
            forecast.has_date_x = out->bundle.has_date;
            forecast.step_x = out->bundle.step_x;
            forecast.calendar_step = out->bundle.calendar_step;
            forecast.econ = std::move(out->econ);
            forecast.active_forecast = std::move(out->fc);
            forecast.vol_ewma = std::move(out->v_ewma);
            forecast.vol_garch = std::move(out->v_garch);
            forecast.vol_gjr = std::move(out->v_gjr);
            forecast.vol_converted_from_levels = out->vol_from_levels;
            forecast.mc_cfg.periods_per_year = out->bundle.periods_per_year;
            notifyPlotsDataChanged();

            if (!forecast.active_forecast.converged && !forecast.active_forecast.error.empty()) {
                setToast(forecast.active_forecast.error, true, 5.0f);
            }
        });
}

void AppState::runForecastLeaderboardAsync(bool silent_if_too_short) {
    forecast.attempted_pipeline_gen = pipeline_generation;
    forecast.attempted_series_name = selected_series_name;

    auto bundle = extractForecastBundle(*this);
    if (bundle.y.size() < 28) {
        if (silent_if_too_short) {
            if (bundle.y.size() >= 12) {
                runForecastAutoFitAsync();
            }
            return;
        }
        setToast("Need at least 28 finite observations to run Walk-Forward Cross-Validation.", true);
        return;
    }

    if (forecast.auto_seasonal_period) {
        forecast.seasonal_period = bundle.inferred_seasonal_period;
    }

    quant::LeaderboardConfig lb_cfg;
    lb_cfg.forecast_horizon = std::clamp(forecast.horizon, 2, 180);
    lb_cfg.cv_folds = std::clamp(forecast.cv_folds, 1, 10);
    lb_cfg.cv_horizon = std::clamp(forecast.cv_horizon, 2, 30);
    lb_cfg.seasonal_period = std::max(1, forecast.seasonal_period);
    lb_cfg.sarimax_cfg = forecast.sarimax_cfg;
    lb_cfg.ets_cfg = forecast.ets_cfg;
    lb_cfg.prophet_cfg = forecast.prophet_cfg;
    lb_cfg.kalman_cfg = forecast.kalman_cfg;
    lb_cfg.enet_cfg = forecast.enet_cfg;
    lb_cfg.gbdt_cfg = forecast.gbdt_cfg;

    const double ewma_lam = forecast.ewma_lambda;
    const uint64_t job_gen = ++forecast_job_gen;
    const uint64_t pipe_gen = pipeline_generation;

    struct LbOutput {
        ExtractedSeriesBundle bundle;
        quant::EconometricDiagnosticsReport econ;
        quant::LeaderboardReport lb;
        quant::VolatilityModelResult v_ewma;
        quant::VolatilityModelResult v_garch;
        quant::VolatilityModelResult v_gjr;
        bool vol_from_levels = false;
    };
    auto out = std::make_shared<LbOutput>();
    out->bundle = std::move(bundle);

    worker.submit(
        "Running Walk-Forward CV & Model Leaderboard (8 Models)...",
        [out, lb_cfg, ewma_lam](quant::JobHandle& job) {
            job.setProgress(0.05f);
            out->econ = quant::computeEconometricDiagnostics(out->bundle.y, 24);
            const auto& ts = out->bundle.has_date ? out->bundle.x : std::vector<double>{};
            out->lb = quant::runWalkForwardLeaderboard(
                out->bundle.y, lb_cfg, ts, out->bundle.exog,
                [&job](float p) { job.setProgress(0.08f + 0.80f * p); },
                &job.cancelled);
            if (job.isCancelled()) return;

            const auto rets = quant::prepareReturnSeries(out->bundle.y, &out->vol_from_levels);
            const int vol_h = std::max(lb_cfg.forecast_horizon, 21);
            out->v_ewma = quant::fitEwmaVolatility(rets, vol_h, ewma_lam, out->bundle.periods_per_year);
            out->v_garch = quant::fitGarch11(rets, vol_h, out->bundle.periods_per_year);
            out->v_gjr = quant::fitGjrGarch11(rets, vol_h, out->bundle.periods_per_year);
            job.setProgress(0.99f);
        },
        [this, job_gen, pipe_gen, out](const quant::JobHandle& job) {
            if (job_gen != forecast_job_gen || pipe_gen != pipeline_generation || job.isCancelled() || !job.error.empty()) return;
            forecast.fitted_series_name = out->bundle.name;
            forecast.fitted_pipeline_gen = pipe_gen;
            forecast.hist_x = std::move(out->bundle.x);
            forecast.hist_y = std::move(out->bundle.y);
            forecast.has_date_x = out->bundle.has_date;
            forecast.step_x = out->bundle.step_x;
            forecast.calendar_step = out->bundle.calendar_step;
            forecast.econ = std::move(out->econ);
            forecast.leaderboard = std::move(out->lb);
            forecast.vol_ewma = std::move(out->v_ewma);
            forecast.vol_garch = std::move(out->v_garch);
            forecast.vol_gjr = std::move(out->v_gjr);
            forecast.vol_converted_from_levels = out->vol_from_levels;
            forecast.mc_cfg.periods_per_year = out->bundle.periods_per_year;
            notifyPlotsDataChanged();

            if (forecast.leaderboard.ok && !forecast.leaderboard.entries.empty()) {
                const auto best_kind = forecast.leaderboard.entries.front().kind;
                if (const auto* best_fc = forecast.leaderboard.findForecast(best_kind)) {
                    forecast.active_model = best_kind;
                    forecast.active_forecast = *best_fc;
                }
                setToast("Leaderboard complete. Best model: " + forecast.leaderboard.best_model_name, false, 4.5f);
            } else if (!forecast.leaderboard.error.empty()) {
                setToast(forecast.leaderboard.error, true, 5.5f);
            }
        });
}

void AppState::runVolatilitySuiteAsync() {
    auto bundle = extractForecastBundle(*this);
    if (bundle.y.size() < 20) {
        setToast("Need at least 20 observations for GARCH/EWMA volatility fitting.", true);
        return;
    }

    const int vol_h = std::max(forecast.horizon, 21);
    const double lam = forecast.ewma_lambda;
    const uint64_t job_gen = ++vol_job_gen;
    const uint64_t pipe_gen = pipeline_generation;
    struct VolOut {
        quant::VolatilityModelResult ewma;
        quant::VolatilityModelResult garch;
        quant::VolatilityModelResult gjr;
        bool from_levels = false;
    };
    auto out = std::make_shared<VolOut>();

    worker.submit(
        "Fitting EWMA, GARCH(1,1) & GJR-GARCH(1,1)...",
        [bundle, vol_h, lam, out](quant::JobHandle& job) {
            const auto rets = quant::prepareReturnSeries(bundle.y, &out->from_levels);
            job.setProgress(0.20f);
            out->ewma = quant::fitEwmaVolatility(rets, vol_h, lam, bundle.periods_per_year);
            if (job.isCancelled()) return;
            job.setProgress(0.55f);
            out->garch = quant::fitGarch11(rets, vol_h, bundle.periods_per_year);
            if (job.isCancelled()) return;
            job.setProgress(0.85f);
            out->gjr = quant::fitGjrGarch11(rets, vol_h, bundle.periods_per_year);
        },
        [this, job_gen, pipe_gen, out](const quant::JobHandle& job) {
            if (job_gen != vol_job_gen || pipe_gen != pipeline_generation || job.isCancelled() || !job.error.empty()) return;
            forecast.vol_ewma = std::move(out->ewma);
            forecast.vol_garch = std::move(out->garch);
            forecast.vol_gjr = std::move(out->gjr);
            forecast.vol_converted_from_levels = out->from_levels;
            notifyPlotsDataChanged();
            setToast("Updated EWMA / GARCH / GJR-GARCH volatility cones.", false, 3.0f);
        });
}

void AppState::runMonteCarloAsync() {
    auto bundle = extractForecastBundle(*this);
    if (bundle.y.size() < 12) {
        setToast("Need at least 12 observations for Monte Carlo simulation.", true);
        return;
    }

    quant::MonteCarloConfig cfg = forecast.mc_cfg;
    cfg.horizon = std::clamp(forecast.horizon, 2, 252);
    cfg.periods_per_year = bundle.periods_per_year;
    const uint64_t job_gen = ++mc_job_gen;
    const uint64_t pipe_gen = pipeline_generation;

    auto out = std::make_shared<quant::MonteCarloResult>();
    worker.submit(
        "Simulating " + std::to_string(cfg.num_paths) + " Monte Carlo Paths...",
        [bundle, cfg, out](quant::JobHandle& job) {
            *out = quant::runMonteCarloSimulation(
                bundle.y, cfg,
                [&job](float p) { job.setProgress(p); },
                &job.cancelled);
        },
        [this, job_gen, pipe_gen, bundle, out](const quant::JobHandle& job) {
            if (job_gen != mc_job_gen || pipe_gen != pipeline_generation || job.isCancelled() || !job.error.empty()) return;
            forecast.mc_result = std::move(*out);
            notifyPlotsDataChanged();
            if (forecast.hist_y.empty()) {
                forecast.hist_x = bundle.x;
                forecast.hist_y = bundle.y;
                forecast.has_date_x = bundle.has_date;
                forecast.step_x = bundle.step_x;
                forecast.calendar_step = bundle.calendar_step;
                forecast.fitted_series_name = bundle.name;
            }
            if (forecast.mc_result.ok) {
                setToast("Simulated " + std::to_string(forecast.mc_result.num_paths) + " stress paths.", false, 3.0f);
            } else if (!forecast.mc_result.error.empty()) {
                setToast(forecast.mc_result.error, true, 5.0f);
            }
        });
}

namespace {

double inferPeriodsPerYear(const std::string& freq) {
    if (freq == "Daily") return 252.0;
    if (freq == "Weekly") return 52.0;
    if (freq == "Monthly") return 12.0;
    if (freq == "Quarterly") return 4.0;
    if (freq == "Annual") return 1.0;
    return 252.0;
}

struct MultiAssetExtract {
    std::vector<std::string> names;
    std::vector<double> price_x;
    std::vector<double> ret_x;
    std::vector<std::string> ret_dates;
    bool has_date = false;
    std::vector<std::vector<double>> prices;  // [asset][row]
    Eigen::MatrixXd returns_T_x_N;            // T x N simple returns
    double periods_per_year = 252.0;
};

MultiAssetExtract extractMultiAssetMatrix(const AppState& state) {
    MultiAssetExtract out;
    const auto& tbl = state.working_table;
    if (tbl.empty()) return out;

    const int d_idx = tbl.findDateColumnIndex();
    out.has_date = (d_idx >= 0);
    out.periods_per_year = inferPeriodsPerYear(state.health_report.inferred_frequency);

    // Collect numeric columns (target + features, capped to 16 for responsive compute)
    std::vector<int> cols;
    const int tgt = state.activeSeriesColumnIndex();
    if (tgt >= 0) cols.push_back(tgt);
    for (int ci : tbl.findNumericColumnIndices()) {
        if (ci != tgt && cols.size() < 16) cols.push_back(ci);
    }
    if (cols.empty()) return out;

    const size_t nrows = tbl.rowCount();
    std::vector<size_t> valid_rows;
    valid_rows.reserve(nrows);
    for (size_t r = 0; r < nrows; ++r) {
        if (out.has_date && !std::isfinite(tbl.columns[static_cast<size_t>(d_idx)].numeric_values[r])) continue;
        bool ok = true;
        for (int ci : cols) {
            if (!std::isfinite(tbl.columns[static_cast<size_t>(ci)].numeric_values[r])) {
                ok = false;
                break;
            }
        }
        if (ok) valid_rows.push_back(r);
    }

    // Fallback: if strict intersection leaves < 12 rows, just use target column alone
    if (valid_rows.size() < 12 && cols.size() > 1) {
        cols.resize(1);
        valid_rows.clear();
        for (size_t r = 0; r < nrows; ++r) {
            if (out.has_date && !std::isfinite(tbl.columns[static_cast<size_t>(d_idx)].numeric_values[r])) continue;
            if (std::isfinite(tbl.columns[static_cast<size_t>(cols[0])].numeric_values[r])) valid_rows.push_back(r);
        }
    }
    if (valid_rows.size() < 6) return out;

    const size_t N = cols.size();
    const size_t M = valid_rows.size();
    out.names.resize(N);
    out.prices.assign(N, std::vector<double>(M));
    out.price_x.resize(M);

    for (size_t c = 0; c < N; ++c) {
        out.names[c] = tbl.columns[static_cast<size_t>(cols[c])].name;
    }
    for (size_t i = 0; i < M; ++i) {
        const size_t r = valid_rows[i];
        out.price_x[i] = out.has_date ? tbl.columns[static_cast<size_t>(d_idx)].numeric_values[r]
                                      : static_cast<double>(i);
        for (size_t c = 0; c < N; ++c) {
            out.prices[c][i] = tbl.columns[static_cast<size_t>(cols[c])].numeric_values[r];
        }
    }

    // Detect whether series are price levels (all positive and max > 1.5) or already returns
    bool convert_levels = false;
    std::vector<bool> col_is_level(N, false);
    for (size_t c = 0; c < N; ++c) {
        bool all_pos = true;
        double mx = out.prices[c][0], mn = out.prices[c][0];
        for (double v : out.prices[c]) {
            if (v <= 0.0) all_pos = false;
            mx = std::max(mx, v);
            mn = std::min(mn, v);
        }
        col_is_level[c] = all_pos && (mx > 1.5 || mn > 0.5);
        if (col_is_level[c]) convert_levels = true;
    }

    const size_t T = convert_levels ? (M - 1) : M;
    out.returns_T_x_N.resize(static_cast<Eigen::Index>(T), static_cast<Eigen::Index>(N));
    out.ret_x.resize(T);
    out.ret_dates.resize(T);

    for (size_t t = 0; t < T; ++t) {
        const size_t src = convert_levels ? (t + 1) : t;
        out.ret_x[t] = out.price_x[src];
        out.ret_dates[t] = out.has_date ? data::formatUtcDate(out.price_x[src]) : ("t=" + std::to_string(src + 1));
        for (size_t c = 0; c < N; ++c) {
            double r_val = out.prices[c][src];
            if (col_is_level[c]) {
                r_val = (out.prices[c][src] - out.prices[c][src - 1]) / std::max(out.prices[c][src - 1], 1e-12);
            }
            out.returns_T_x_N(static_cast<Eigen::Index>(t), static_cast<Eigen::Index>(c)) = r_val;
        }
    }

    return out;
}

} // namespace

void AppState::runRiskAndFactorsAsync() {
    auto bundle = extractMultiAssetMatrix(*this);
    risk.attempted_pipeline_gen = pipeline_generation;
    risk.attempted_series_name = selected_series_name;
    if (bundle.returns_T_x_N.rows() < 12 || bundle.names.empty()) {
        setToast("Need at least 12 valid observations for Risk & Factor analytics.", true);
        return;
    }

    // Choose benchmark column (user selected or second numeric column if available)
    int bench_idx = -1;
    if (!risk.benchmark_col_name.empty()) {
        for (size_t i = 0; i < bundle.names.size(); ++i) {
            if (bundle.names[i] == risk.benchmark_col_name) {
                bench_idx = static_cast<int>(i);
                break;
            }
        }
    }
    if (bench_idx < 0 && bundle.names.size() >= 2) {
        bench_idx = 1;
        risk.benchmark_col_name = bundle.names[1];
    }

    const double rf = risk.risk_free_annual;
    const int capm_win = risk.capm_window;
    const uint64_t job_gen = ++risk_job_gen;
    const uint64_t pipe_gen = pipeline_generation;

    // Use optimized portfolio weights for crisis replay if available & matching, else equal weights
    std::vector<double> stress_weights;
    if (portfolio.opt_suite.ok && portfolio.opt_suite.asset_names == bundle.names &&
        portfolio.opt_suite.max_sharpe.weights.size() == bundle.names.size()) {
        stress_weights = portfolio.opt_suite.max_sharpe.weights;
    } else {
        stress_weights.assign(bundle.names.size(), 1.0 / static_cast<double>(bundle.names.size()));
    }

    struct RiskOut {
        MultiAssetExtract bundle;
        quant::PerformanceMetrics perf;
        quant::TailRiskReport tail;
        std::vector<quant::CrisisStressScenario> crisis;
        quant::FactorRegressionReport factor_reg;
        quant::CapmRollingReport capm;
    };
    auto out = std::make_shared<RiskOut>();
    out->bundle = std::move(bundle);

    worker.submit(
        "Computing Institutional Risk Tearsheet, EVT VaR & Factor Attribution...",
        [out, bench_idx, rf, capm_win, stress_weights](quant::JobHandle& job) {
            const auto& R = out->bundle.returns_T_x_N;
            const Eigen::Index T = R.rows();
            const size_t N = out->bundle.names.size();

            std::vector<double> tgt_ret(static_cast<size_t>(T));
            for (Eigen::Index t = 0; t < T; ++t) tgt_ret[static_cast<size_t>(t)] = R(t, 0);

            std::vector<double> bench_ret;
            if (bench_idx >= 0 && bench_idx < static_cast<int>(N)) {
                bench_ret.resize(static_cast<size_t>(T));
                for (Eigen::Index t = 0; t < T; ++t) bench_ret[static_cast<size_t>(t)] = R(t, bench_idx);
            }

            job.setProgress(0.20f);
            out->perf = quant::computePerformanceTearsheet(
                tgt_ret, bench_ret, out->bundle.ret_dates, out->bundle.periods_per_year, rf);

            job.setProgress(0.45f);
            out->tail = quant::computeTailRiskSuite(tgt_ret);

            job.setProgress(0.65f);
            std::vector<double> ann_vols(N, 0.16);
            for (size_t c = 0; c < N; ++c) {
                const double m = R.col(static_cast<Eigen::Index>(c)).mean();
                const double v = (R.col(static_cast<Eigen::Index>(c)).array() - m).square().sum() / std::max<double>(1.0, static_cast<double>(T - 1));
                ann_vols[c] = std::sqrt(std::max(v, 0.0) * out->bundle.periods_per_year);
            }
            out->crisis = quant::runHistoricalCrisisReplay(out->bundle.names, stress_weights, ann_vols);

            job.setProgress(0.80f);
            if (bench_idx >= 0 && bench_idx < static_cast<int>(N) && bench_idx != 0) {
                out->capm = quant::runCapmAnalysis(
                    out->bundle.names[0], tgt_ret,
                    out->bundle.names[static_cast<size_t>(bench_idx)], bench_ret,
                    capm_win, out->bundle.periods_per_year, rf);
            }

            if (N >= 2) {
                std::vector<std::string> fnames;
                std::vector<std::vector<double>> fcols;
                for (size_t c = 1; c < N; ++c) {
                    fnames.push_back(out->bundle.names[c]);
                    std::vector<double> fc(static_cast<size_t>(T));
                    for (Eigen::Index t = 0; t < T; ++t) fc[static_cast<size_t>(t)] = R(t, static_cast<Eigen::Index>(c));
                    fcols.push_back(std::move(fc));
                }
                out->factor_reg = quant::runFactorRegression(
                    out->bundle.names[0], tgt_ret, fnames, fcols, out->bundle.periods_per_year, rf);
            }
            job.setProgress(0.98f);
        },
        [this, job_gen, pipe_gen, out](const quant::JobHandle& job) {
            if (job_gen != risk_job_gen || pipe_gen != pipeline_generation || job.isCancelled() || !job.error.empty()) return;
            risk.fitted_pipeline_gen = pipe_gen;
            risk.target_name = out->bundle.names.front();
            risk.ret_x = std::move(out->bundle.ret_x);
            risk.has_date_x = out->bundle.has_date;
            risk.perf = std::move(out->perf);
            notifyPlotsDataChanged();
            risk.tail_risk = std::move(out->tail);
            risk.crisis_scenarios = std::move(out->crisis);
            risk.factor_reg = std::move(out->factor_reg);
            risk.capm = std::move(out->capm);
        });
}

void AppState::runPortfolioAndStatArbAsync() {
    auto bundle = extractMultiAssetMatrix(*this);
    portfolio.attempted_pipeline_gen = pipeline_generation;
    if (bundle.names.size() < 2 || bundle.returns_T_x_N.rows() < 12) {
        setToast("Need at least 2 numeric asset columns and 12 observations for Portfolio & Stat-Arb.", true);
        return;
    }

    const auto cov_method = portfolio.cov_method;
    const auto constraints = portfolio.constraints;
    const auto bl_views = portfolio.bl_views;
    const int glags = portfolio.granger_lags;
    const int xcorr_lag = portfolio.xcorr_max_lag;
    const uint64_t job_gen = ++portfolio_job_gen;
    const uint64_t pipe_gen = pipeline_generation;

    struct PortOut {
        MultiAssetExtract bundle;
        quant::PortfolioOptimizationSuite opt;
        quant::StatArbScanReport arb;
        quant::CrossCorrelationResult xcorr;
    };
    auto out = std::make_shared<PortOut>();
    out->bundle = std::move(bundle);

    worker.submit(
        "Running Portfolio Optimizers (Markowitz/BL/ERC/HRP/CVaR) & Stat-Arb Scanner...",
        [out, cov_method, constraints, bl_views, glags, xcorr_lag](quant::JobHandle& job) {
            job.setProgress(0.15f);
            out->opt = quant::runFullPortfolioSuite(
                out->bundle.names, out->bundle.returns_T_x_N,
                cov_method, constraints, bl_views, out->bundle.periods_per_year);

            if (job.isCancelled()) return;
            job.setProgress(0.65f);
            out->arb = quant::scanStatArbPairs(out->bundle.names, out->bundle.prices, glags);

            job.setProgress(0.88f);
            if (out->arb.ok && !out->arb.pairs.empty()) {
                const auto& p0 = out->arb.pairs.front();
                const Eigen::Index T = out->bundle.returns_T_x_N.rows();
                std::vector<double> rx(static_cast<size_t>(T)), ry(static_cast<size_t>(T));
                for (Eigen::Index t = 0; t < T; ++t) {
                    rx[static_cast<size_t>(t)] = out->bundle.returns_T_x_N(t, p0.idx_a);
                    ry[static_cast<size_t>(t)] = out->bundle.returns_T_x_N(t, p0.idx_b);
                }
                out->xcorr = quant::computeCrossCorrelation(p0.asset_a, rx, p0.asset_b, ry, xcorr_lag);
            }
            job.setProgress(0.99f);
        },
        [this, job_gen, pipe_gen, out](const quant::JobHandle& job) {
            if (job_gen != portfolio_job_gen || pipe_gen != pipeline_generation || job.isCancelled() || !job.error.empty()) return;
            portfolio.fitted_pipeline_gen = pipe_gen;
            portfolio.price_x = std::move(out->bundle.price_x);
            portfolio.has_date_x = out->bundle.has_date;
            portfolio.cached_asset_names = std::move(out->bundle.names);
            portfolio.cached_returns = std::move(out->bundle.returns_T_x_N);
            portfolio.opt_suite = std::move(out->opt);
            notifyPlotsDataChanged();
            portfolio.stat_arb = std::move(out->arb);
            portfolio.xcorr = std::move(out->xcorr);
            portfolio.selected_pair_idx = 0;

            if (!portfolio.opt_suite.ok && !portfolio.opt_suite.error.empty()) {
                setToast(portfolio.opt_suite.error, true, 5.0f);
            }
        });
}

void AppState::updateSelectedPairCrossCorr() {
    const auto& pairs = portfolio.stat_arb.pairs;
    if (pairs.empty() || portfolio.cached_returns.rows() < 10) return;
    const int idx = std::clamp(portfolio.selected_pair_idx, 0, static_cast<int>(pairs.size()) - 1);
    const auto& pr = pairs[static_cast<size_t>(idx)];
    int col_a = -1, col_b = -1;
    for (size_t c = 0; c < portfolio.cached_asset_names.size(); ++c) {
        if (portfolio.cached_asset_names[c] == pr.asset_a) col_a = static_cast<int>(c);
        if (portfolio.cached_asset_names[c] == pr.asset_b) col_b = static_cast<int>(c);
    }
    if (col_a < 0 || col_b < 0 ||
        col_a >= portfolio.cached_returns.cols() || col_b >= portfolio.cached_returns.cols()) {
        return;
    }
    const Eigen::Index T = portfolio.cached_returns.rows();
    std::vector<double> rx(static_cast<size_t>(T)), ry(static_cast<size_t>(T));
    for (Eigen::Index t = 0; t < T; ++t) {
        rx[static_cast<size_t>(t)] = portfolio.cached_returns(t, col_a);
        ry[static_cast<size_t>(t)] = portfolio.cached_returns(t, col_b);
    }
    portfolio.xcorr = quant::computeCrossCorrelation(pr.asset_a, rx, pr.asset_b, ry, portfolio.xcorr_max_lag);
}

void AppState::syncCorporateFromWorkbook() {
    bool mapped = false;
    double ppy = 4.0;
    auto rows = quant::extractFinancialStatements(workbook, &mapped, &ppy);
    corporate.using_fallback_sample = !mapped;

    if (!mapped) {
        // Seed gracefully from built-in Corporate Financials so the tab is immediately useful
        // even while Market Basket is loaded in the Data Inspector
        const data::Workbook corp_wb = data::createSampleDataset(data::SampleDatasetId::CorporateFinancials);
        rows = quant::extractFinancialStatements(corp_wb, &mapped, &ppy);
    }

    corporate.corp = quant::computeCorporateAnalysis(rows, corporate.dcf_in.current_share_price, ppy, corporate.wacc_in.tax_rate);
    corporate.corp.mapped_from_workbook = !corporate.using_fallback_sample;
    corporate.synced_pipeline_gen = pipeline_generation;

    // Seed DCF & WACC inputs from extracted statements
    if (corporate.corp.ok && corporate.corp.ttm_revenue > 0.0) {
        corporate.dcf_in.base_revenue = corporate.corp.ttm_revenue;
        corporate.dcf_in.base_ebit_margin = std::clamp(corporate.corp.ttm_ebit / corporate.corp.ttm_revenue, 0.05, 0.65);
        corporate.dcf_in.target_ebit_margin = std::clamp(corporate.dcf_in.base_ebit_margin + 0.025, 0.05, 0.70);
        corporate.dcf_in.cash = corporate.corp.latest_cash;
        corporate.dcf_in.total_debt = corporate.corp.latest_debt;
        corporate.dcf_in.diluted_shares = corporate.corp.latest_shares;
        corporate.wacc_in.total_debt = corporate.corp.latest_debt;
        corporate.wacc_in.equity_market_value = corporate.dcf_in.current_share_price * corporate.corp.latest_shares;

        if (std::isfinite(corporate.corp.rev_cagr)) {
            corporate.dcf_in.stage1_growth = std::clamp(corporate.corp.rev_cagr, 0.02, 0.35);
            corporate.dcf_in.stage2_growth = std::clamp(corporate.dcf_in.stage1_growth * 0.5, 0.02, 0.15);
        }

        // Seed Budget vs Actuals Waterfall from latest quarter vs prior year trend
        if (!corporate.corp.periods.empty()) {
            const auto& last = corporate.corp.periods.back();
            corporate.waterfall_in.actual_revenue = last.revenue;
            corporate.waterfall_in.budget_revenue = last.revenue * 0.94;
            corporate.waterfall_in.actual_cogs = last.cogs;
            corporate.waterfall_in.budget_cogs = last.cogs * 0.97;
            corporate.waterfall_in.actual_sm = last.opex * 0.45;
            corporate.waterfall_in.budget_sm = last.opex * 0.43;
            corporate.waterfall_in.actual_rd = last.opex * 0.33;
            corporate.waterfall_in.budget_rd = last.opex * 0.35;
            corporate.waterfall_in.actual_ga = last.opex * 0.22;
            corporate.waterfall_in.budget_ga = last.opex * 0.23;
        }
    }

    // Seed SaaS unit economics if active workbook is SaaS dataset
    bool saas_found = false;
    auto saas_in = quant::extractSaasInputsFromWorkbook(workbook, &saas_found);
    if (saas_found) {
        corporate.saas_in = saas_in;
    }

    recomputeCorporateAndDcf();
    runMonteCarloDcfAsync();
}

void AppState::recomputeCorporateAndDcf() {
    corporate.wacc_in.equity_market_value = std::max(1.0, corporate.dcf_in.current_share_price * corporate.dcf_in.diluted_shares);
    corporate.wacc_in.total_debt = corporate.dcf_in.total_debt;
    corporate.dcf_in.tax_rate = corporate.wacc_in.tax_rate;

    if (!corporate.corp.periods.empty()) {
        const bool was_mapped = corporate.corp.mapped_from_workbook;
        corporate.corp = quant::computeCorporateAnalysis(
            corporate.corp.periods,
            corporate.dcf_in.current_share_price,
            corporate.corp.periods_per_year,
            corporate.wacc_in.tax_rate);
        corporate.corp.mapped_from_workbook = was_mapped;
    }

    const auto wacc = quant::computeWacc(corporate.wacc_in);
    corporate.dcf_val = quant::runDcfValuation(corporate.dcf_in, wacc);
    corporate.sensitivity = quant::computeDcfSensitivityGrid(corporate.dcf_in, wacc, 7, 0.005, 0.005);
    corporate.waterfall_rep = quant::computeBudgetWaterfall(corporate.waterfall_in);
    corporate.breakeven_rep = quant::computeBreakEvenAnalysis(corporate.breakeven_in);
    corporate.saas_rep = quant::computeSaasUnitEconomics(corporate.saas_in);
}

void AppState::runMonteCarloDcfAsync() {
    const auto dcf_copy = corporate.dcf_in;
    const auto wacc = quant::computeWacc(corporate.wacc_in);
    const auto mc_cfg = corporate.mc_dcf_cfg;
    const uint64_t gen = ++mc_dcf_job_gen;
    auto out = std::make_shared<quant::MonteCarloDcfResult>();

    worker.submit(
        "Running 10,000-Draw Monte Carlo DCF...",
        [dcf_copy, wacc, mc_cfg, out](quant::JobHandle& job) {
            job.setProgress(0.25f);
            *out = quant::runMonteCarloDcf(dcf_copy, wacc, mc_cfg);
            job.setProgress(0.98f);
        },
        [this, gen, out](const quant::JobHandle& job) {
            if (gen != mc_dcf_job_gen || job.isCancelled() || !job.error.empty()) return;
            corporate.mc_dcf_res = std::move(*out);
            notifyPlotsDataChanged();
        });
}

void AppState::syncDerivativesFromWorkbook() {
    derivatives.synced_pipeline_gen = pipeline_generation;

    // Seed option spot price & volatility from active target if positive level series
    const int y_idx = activeSeriesColumnIndex();
    if (y_idx >= 0 && !working_table.empty()) {
        const auto& col = working_table.columns[static_cast<size_t>(y_idx)].numeric_values;
        for (size_t i = col.size(); i-- > 0;) {
            if (std::isfinite(col[i]) && col[i] > 1.0 && col[i] < 200000.0) {
                derivatives.opt_in.spot = col[i];
                derivatives.opt_in.strike = std::round(col[i]);
                derivatives.spot_slider_anchor = col[i];
                break;
            }
        }
    }

    // Seed yield curve from workbook if sovereign yield columns exist
    std::vector<double> tenors, yields;
    if (quant::extractYieldCurveFromWorkbook(workbook, tenors, yields)) {
        derivatives.curve_tenors = std::move(tenors);
        derivatives.curve_yields = std::move(yields);
        derivatives.curve_from_workbook = true;
    } else {
        derivatives.curve_from_workbook = false;
    }

    recomputeDerivativesAndRates();
    derivatives.market_option_price = derivatives.bsm.ok ? derivatives.bsm.price : 6.50;
    derivatives.bond_market_price = derivatives.bond_res.ok ? derivatives.bond_res.price : 960.0;
    derivatives.iv_solved = quant::solveImpliedVolatility(derivatives.opt_in, derivatives.market_option_price);
}

void AppState::recomputeDerivativesAndRates() {
    derivatives.bsm = quant::priceBlackScholes(derivatives.opt_in);
    derivatives.binomial = quant::priceBinomialTree(derivatives.opt_in, derivatives.binomial_steps);
    derivatives.iv_solved = quant::solveImpliedVolatility(derivatives.opt_in, derivatives.market_option_price);
    derivatives.smile = quant::buildVolatilitySmile(derivatives.opt_in, derivatives.smile_skew, derivatives.smile_convexity);

    // Sync shared spot/strike/maturity/rates into exotic pricers
    derivatives.heston_in.type = derivatives.opt_in.type;
    derivatives.heston_in.spot = derivatives.opt_in.spot;
    derivatives.heston_in.strike = derivatives.opt_in.strike;
    derivatives.heston_in.time_years = derivatives.opt_in.time_years;
    derivatives.heston_in.risk_free = derivatives.opt_in.risk_free;
    derivatives.heston_in.div_yield = derivatives.opt_in.div_yield;
    derivatives.heston_in.v0 = derivatives.opt_in.volatility * derivatives.opt_in.volatility;
    derivatives.heston_res = quant::priceHestonOption(derivatives.heston_in);

    // Calibrate SABR (Hagan 2002) via L-BFGS-B to the active implied volatility smile
    if (derivatives.smile.size() >= 3) {
        std::vector<double> ks, ivs;
        ks.reserve(derivatives.smile.size());
        ivs.reserve(derivatives.smile.size());
        for (const auto& pt : derivatives.smile) {
            if (std::isfinite(pt.implied_vol) && pt.implied_vol > 0.005) {
                ks.push_back(pt.strike);
                ivs.push_back(pt.implied_vol);
            }
        }
        const double fwd = derivatives.opt_in.spot *
                           std::exp((derivatives.opt_in.risk_free - derivatives.opt_in.div_yield) *
                                    derivatives.opt_in.time_years);
        derivatives.sabr_res = quant::calibrateSabrLbfgsb(fwd, derivatives.opt_in.time_years,
                                                          derivatives.sabr_beta, ks, ivs);
    }

    // Reiner-Rubinstein Barrier & Kemna-Vorst/MC Asian
    derivatives.barrier_in.option_type = derivatives.opt_in.type;
    derivatives.barrier_in.spot = derivatives.opt_in.spot;
    derivatives.barrier_in.strike = derivatives.opt_in.strike;
    derivatives.barrier_in.time_years = derivatives.opt_in.time_years;
    derivatives.barrier_in.risk_free = derivatives.opt_in.risk_free;
    derivatives.barrier_in.div_yield = derivatives.opt_in.div_yield;
    derivatives.barrier_in.volatility = derivatives.opt_in.volatility;
    if (derivatives.barrier_in.barrier <= 0.0) {
        derivatives.barrier_in.barrier = std::round(derivatives.opt_in.spot * 0.85);
    }
    derivatives.barrier_res = quant::priceBarrierOption(derivatives.barrier_in);

    derivatives.asian_in.type = derivatives.opt_in.type;
    derivatives.asian_in.spot = derivatives.opt_in.spot;
    derivatives.asian_in.strike = derivatives.opt_in.strike;
    derivatives.asian_in.time_years = derivatives.opt_in.time_years;
    derivatives.asian_in.risk_free = derivatives.opt_in.risk_free;
    derivatives.asian_in.div_yield = derivatives.opt_in.div_yield;
    derivatives.asian_in.volatility = derivatives.opt_in.volatility;
    derivatives.asian_res = quant::priceAsianOption(derivatives.asian_in);

    derivatives.bond_res = quant::priceFixedRateBond(derivatives.bond_in);
    bool ytm_ok = false;
    derivatives.solved_bond_ytm = quant::solveBondYtm(derivatives.bond_in, derivatives.bond_market_price, &ytm_ok);
    derivatives.solved_bond_ytm_ok = ytm_ok;
    derivatives.ns_res = quant::fitNelsonSiegelCurve(derivatives.curve_tenors, derivatives.curve_yields);
    derivatives.svensson_res = quant::fitSvenssonCurve(derivatives.curve_tenors, derivatives.curve_yields);
}

void AppState::runSignalsAndBacktestAsync() {
    signals.attempted_pipeline_gen = pipeline_generation;
    signals.attempted_series_name = selected_series_name;
    const int y_idx = activeSeriesColumnIndex();
    if (y_idx < 0 || working_table.empty()) return;

    const auto& y_col = working_table.columns[static_cast<size_t>(y_idx)];
    const int d_idx = working_table.findDateColumnIndex();
    const bool has_date = (d_idx >= 0);

    std::vector<double> xs, px;
    std::vector<std::string> dates;
    const size_t nrows = working_table.rowCount();
    xs.reserve(nrows);
    px.reserve(nrows);
    dates.reserve(nrows);
    for (size_t r = 0; r < nrows; ++r) {
        const double yv = y_col.numeric_values[r];
        const double xv = has_date ? working_table.columns[static_cast<size_t>(d_idx)].numeric_values[r]
                                   : static_cast<double>(r);
        if (std::isfinite(xv) && std::isfinite(yv)) {
            xs.push_back(xv);
            px.push_back(yv);
            dates.push_back(has_date ? data::formatUtcDate(xv) : ("Bar " + std::to_string(r + 1)));
        }
    }
    if (px.size() < 20) {
        setToast("Need at least 20 valid observations for Signals, HMM Regimes & Backtesting.", true);
        return;
    }

    const int decomp_mode = signals.decomp_mode;
    const double hp_lam = signals.hp_lambda;
    const int stl_p = signals.stl_period;
    const int hmm_k = signals.hmm_states;
    const double pelt_pen = signals.pelt_penalty;
    const double mad_th = signals.mad_threshold;
    quant::BacktestConfig bt_cfg = signals.bt_cfg;
    bt_cfg.periods_per_year = inferPeriodsPerYear(health_report.inferred_frequency);

    // Optional pairs Z-score override if Stat-Arb scanner already found a top pair matching length
    std::vector<double> pair_z;
    if (bt_cfg.strategy == quant::BacktestStrategyKind::PairsZScore &&
        portfolio.fitted_pipeline_gen == pipeline_generation &&
        portfolio.stat_arb.ok && !portfolio.stat_arb.pairs.empty()) {
        const int pidx = std::clamp(portfolio.selected_pair_idx, 0, static_cast<int>(portfolio.stat_arb.pairs.size()) - 1);
        const auto& pr = portfolio.stat_arb.pairs[static_cast<size_t>(pidx)];
        if (pr.zscore_series.size() == px.size()) pair_z = pr.zscore_series;
    }

    const std::string sname = y_col.name;
    const uint64_t job_gen = ++signals_job_gen;
    const uint64_t pipe_gen = pipeline_generation;

    struct SigOut {
        std::vector<double> xs, px;
        quant::DecompositionResult decomp;
        quant::SpectralPeriodogramResult spec;
        quant::HmmRegimeResult hmm;
        quant::ChangePointResult cps;
        quant::AnomalyResult anom;
        quant::TechnicalIndicatorsResult ind;
        quant::BacktestResult bt;
    };
    auto out = std::make_shared<SigOut>();
    out->xs = std::move(xs);
    out->px = std::move(px);

    worker.submit(
        "Running HMM Regimes, PELT Change-Points, FFT & Backtester...",
        [out, dates, decomp_mode, hp_lam, stl_p, hmm_k, pelt_pen, mad_th, bt_cfg, pair_z](quant::JobHandle& job) {
            job.setProgress(0.12f);
            out->decomp = (decomp_mode == 0)
                              ? quant::runStlDecomposition(out->px, stl_p)
                              : quant::runHodrickPrescottFilter(out->px, hp_lam);
            job.setProgress(0.28f);
            out->spec = quant::computeSpectralPeriodogram(out->px);

            job.setProgress(0.42f);
            const auto rets = quant::toSimpleReturns(out->px);
            out->hmm = quant::fitGaussianHmm(rets, hmm_k, 60);

            job.setProgress(0.65f);
            out->cps = quant::detectChangePointsPelt(rets.size() >= 20 ? rets : out->px, pelt_pen, 10);
            out->anom = quant::detectAnomaliesMadCusum(out->decomp.ok ? out->decomp.remainder : out->px, mad_th);

            job.setProgress(0.82f);
            out->ind = quant::computeTechnicalIndicators(
                out->px, bt_cfg.ema_fast_period, bt_cfg.ema_slow_period,
                bt_cfg.rsi_period, bt_cfg.bb_period, bt_cfg.bb_mult);
            out->bt = quant::runStrategyBacktest(out->px, dates, bt_cfg, pair_z);
            job.setProgress(0.99f);
        },
        [this, job_gen, pipe_gen, sname, has_date, out](const quant::JobHandle& job) {
            if (job_gen != signals_job_gen || pipe_gen != pipeline_generation || job.isCancelled() || !job.error.empty()) return;
            signals.fitted_pipeline_gen = pipe_gen;
            signals.series_name = sname;
            signals.has_date_x = has_date;
            signals.x_axis = std::move(out->xs);
            signals.prices = std::move(out->px);
            signals.decomp = std::move(out->decomp);
            signals.spectrum = std::move(out->spec);
            signals.hmm = std::move(out->hmm);
            signals.changepoints = std::move(out->cps);
            signals.anomalies = std::move(out->anom);
            signals.indicators = std::move(out->ind);
            signals.backtest = std::move(out->bt);
            notifyPlotsDataChanged();
        });
}

void AppState::exportCsvAsync(const std::string& filepath) {
    if (filepath.empty()) return;
    const auto snap = working_snapshot ? working_snapshot : std::make_shared<const data::DataTable>(working_table);
    auto err = std::make_shared<std::string>();
    worker.submit(
        "Exporting CSV...",
        [snap, filepath, err](quant::JobHandle& job) {
            job.setProgress(0.3f);
            data::exportTableToCsv(*snap, filepath, *err);
        },
        [this, filepath, err](const quant::JobHandle& job) {
            if (job.isCancelled()) return;
            if (!job.error.empty()) setToast("CSV export failed: " + job.error, true, 6.0f);
            else if (!err->empty()) setToast(*err, true, 6.0f);
            else setToast("Exported CSV to " + std::filesystem::path(filepath).filename().string(), false);
        });
}

void AppState::exportXlsxAsync(const std::string& filepath) {
    if (filepath.empty()) return;
    const auto snap = working_snapshot ? working_snapshot : std::make_shared<const data::DataTable>(working_table);
    const quant::DatasetHealthReport hcopy = health_report;
    const std::string src = workbook.source_name;
    auto err = std::make_shared<std::string>();
    worker.submit(
        "Exporting .xlsx Report...",
        [snap, hcopy, filepath, src, err](quant::JobHandle& job) {
            job.setProgress(0.3f);
            data::exportReportToXlsx(*snap, hcopy, filepath, src, *err);
        },
        [this, filepath, err](const quant::JobHandle& job) {
            if (job.isCancelled()) return;
            if (!job.error.empty()) setToast("Excel export failed: " + job.error, true, 6.0f);
            else if (!err->empty()) setToast(*err, true, 6.0f);
            else setToast("Exported Excel report to " + std::filesystem::path(filepath).filename().string(), false);
        });
}

void AppState::exportMarkdownAsync(const std::string& filepath) {
    if (filepath.empty()) return;
    const auto snap = working_snapshot ? working_snapshot : std::make_shared<const data::DataTable>(working_table);
    const quant::DatasetHealthReport hcopy = health_report;
    const std::string src = workbook.source_name;
    auto err = std::make_shared<std::string>();
    worker.submit(
        "Exporting Markdown Tearsheet...",
        [snap, hcopy, filepath, src, err](quant::JobHandle& job) {
            job.setProgress(0.3f);
            data::exportTearsheetToMarkdown(*snap, hcopy, filepath, src, *err);
        },
        [this, filepath, err](const quant::JobHandle& job) {
            if (job.isCancelled()) return;
            if (!job.error.empty()) setToast("Markdown export failed: " + job.error, true, 6.0f);
            else if (!err->empty()) setToast(*err, true, 6.0f);
            else setToast("Exported Markdown tearsheet to " + std::filesystem::path(filepath).filename().string(), false);
        });
}

void AppState::exportHtmlAsync(const std::string& filepath) {
    if (filepath.empty()) return;
    const auto snap = working_snapshot ? working_snapshot : std::make_shared<const data::DataTable>(working_table);
    const quant::DatasetHealthReport hcopy = health_report;
    const std::string src = workbook.source_name;
    auto err = std::make_shared<std::string>();
    worker.submit(
        "Exporting HTML Tearsheet...",
        [snap, hcopy, filepath, src, err](quant::JobHandle& job) {
            job.setProgress(0.3f);
            data::exportTearsheetToHtml(*snap, hcopy, filepath, src, *err);
        },
        [this, filepath, err](const quant::JobHandle& job) {
            if (job.isCancelled()) return;
            if (!job.error.empty()) setToast("HTML export failed: " + job.error, true, 6.0f);
            else if (!err->empty()) setToast(*err, true, 6.0f);
            else setToast("Exported HTML tearsheet to " + std::filesystem::path(filepath).filename().string(), false);
        });
}

void AppState::requestPngSnapshot(const std::string& filepath) {
    if (filepath.empty()) return;
    pending_png_export_path = filepath;
}

void AppState::setToast(const std::string& msg, bool is_error, float duration) {
    toast_message = msg;
    toast_is_error = is_error;
    toast_timer = duration;
}

void AppState::tick(float dt) {
    worker.pollCompleted();
    if (toast_timer > 0.0f) {
        toast_timer = std::max(0.0f, toast_timer - dt);
    }
}

const quant::ColumnDescriptiveStats* AppState::activeSeriesStats() const noexcept {
    if (health_report.numeric_stats.empty()) return nullptr;
    for (const auto& st : health_report.numeric_stats) {
        if (st.column_name == selected_series_name) return &st;
    }
    return &health_report.numeric_stats.front();
}

int AppState::activeSeriesColumnIndex() const noexcept {
    if (!selected_series_name.empty()) {
        const int idx = working_table.findColumnIndex(selected_series_name);
        if (idx >= 0 && working_table.columns[static_cast<size_t>(idx)].type == data::ColumnType::Numeric) {
            return idx;
        }
    }
    return working_table.findTargetColumnIndex();
}

std::string openNativeFileDialog() {
#ifdef _WIN32
    wchar_t file_buf[4096] = {};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = GetActiveWindow();
    ofn.lpstrFilter =
        L"Supported Datasets (*.xlsx;*.csv;*.tsv;*.json)\0*.xlsx;*.csv;*.tsv;*.json\0"
        L"Excel Workbooks (*.xlsx)\0*.xlsx\0"
        L"CSV / TSV Files (*.csv;*.tsv)\0*.csv;*.tsv\0"
        L"JSON Datasets (*.json)\0*.json\0"
        L"All Files (*.*)\0*.*\0";
    ofn.lpstrFile = file_buf;
    ofn.nMaxFile = static_cast<DWORD>(sizeof(file_buf) / sizeof(file_buf[0]));
    ofn.lpstrTitle = L"Fiskal's Analysis Tool - Open Dataset";
    ofn.Flags = OFN_PATHMUSTEXIST | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&ofn)) {
        const int len = WideCharToMultiByte(CP_UTF8, 0, file_buf, -1, nullptr, 0, nullptr, nullptr);
        if (len > 1) {
            std::string out(static_cast<size_t>(len - 1), '\0');
            WideCharToMultiByte(CP_UTF8, 0, file_buf, -1, out.data(), len, nullptr, nullptr);
            return out;
        }
    }
    return {};
#else
    return {};
#endif
}

std::string saveNativeFileDialog(const char* default_name, const char* filter_label, const char* extension) {
#ifdef _WIN32
    auto toWide = [](const char* s) -> std::wstring {
        if (!s || !s[0]) return {};
        const int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
        if (n <= 1) return {};
        std::wstring out(static_cast<size_t>(n - 1), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s, -1, out.data(), n);
        return out;
    };

    wchar_t file_buf[4096] = {};
    const std::wstring wdef = toWide(default_name);
    if (!wdef.empty()) {
        const size_t ncpy = std::min<size_t>(wdef.size(), 4095);
        std::copy_n(wdef.data(), ncpy, file_buf);
        file_buf[ncpy] = L'\0';
    }
    const std::wstring wlabel = toWide(filter_label);
    const std::wstring wext = toWide(extension);
    std::wstring filter;
    filter.append(wlabel);
    filter.push_back(L'\0');
    filter.append(L"*.");
    filter.append(wext);
    filter.push_back(L'\0');
    filter.append(L"All Files (*.*)");
    filter.push_back(L'\0');
    filter.append(L"*.*");
    filter.push_back(L'\0');
    filter.push_back(L'\0');

    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = GetActiveWindow();
    ofn.lpstrFilter = filter.c_str();
    ofn.lpstrFile = file_buf;
    ofn.nMaxFile = static_cast<DWORD>(sizeof(file_buf) / sizeof(file_buf[0]));
    ofn.lpstrDefExt = wext.c_str();
    ofn.lpstrTitle = L"Fiskal's Analysis Tool - Export";
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR;
    if (GetSaveFileNameW(&ofn)) {
        const int len = WideCharToMultiByte(CP_UTF8, 0, file_buf, -1, nullptr, 0, nullptr, nullptr);
        if (len > 1) {
            std::string out(static_cast<size_t>(len - 1), '\0');
            WideCharToMultiByte(CP_UTF8, 0, file_buf, -1, out.data(), len, nullptr, nullptr);
            return out;
        }
    }
    return {};
#else
    return std::string("exports/") + (default_name ? default_name : "export.out");
#endif
}

} // namespace fiskal::ui
