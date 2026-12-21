#include "ui/AppState.h"

#include "ui/Theme.h"

#include "data/Exporters.h"
#include "data/GoogleSheetsFetcher.h"
#include "data/Parsers.h"
#include "data/StataDta.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <unordered_map>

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
        case WorkspaceTab::Econometrics:     return "Econometrics Lab";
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
            ++working_table_gen;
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
            } else if (active_tab == WorkspaceTab::Econometrics) {
                syncEconometricsFromWorkbook();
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

namespace {

int findColCi(const data::DataTable& t, const std::string& name) {
    int idx = t.findColumnIndex(name);
    if (idx >= 0) return idx;
    const std::string low = data::toLowerAscii(name);
    for (size_t i = 0; i < t.columns.size(); ++i) {
        if (data::toLowerAscii(t.columns[i].name) == low) return static_cast<int>(i);
    }
    return -1;
}

std::vector<int> encodeColToIds(const data::Column& col, size_t n_rows) {
    std::vector<int> ids(n_rows, -1);
    std::unordered_map<std::string, int> lut;
    int next_id = 0;
    for (size_t r = 0; r < n_rows; ++r) {
        const std::string key = data::trimWhitespace(col.displayValue(r));
        if (key.empty() || key == "NaN") continue;
        auto it = lut.find(key);
        if (it == lut.end()) {
            lut[key] = next_id;
            ids[r] = next_id++;
        } else {
            ids[r] = it->second;
        }
    }
    return ids;
}

std::string firstExistingCol(const data::DataTable& t, const std::vector<std::string>& candidates) {
    for (const auto& c : candidates) {
        const int idx = findColCi(t, c);
        if (idx >= 0) return t.columns[static_cast<size_t>(idx)].name;
    }
    return {};
}

} // namespace

void AppState::syncEconometricsFromWorkbook() {
    const auto& tbl = working_table;
    if (tbl.empty()) return;

    const auto num_cols = tbl.findNumericColumnIndices();
    if (num_cols.empty()) return;

    // Build full column schema signature so we only sanitize when dataset/schema truly changes
    std::vector<std::string> cur_schema;
    cur_schema.reserve(tbl.columns.size());
    for (const auto& c : tbl.columns) {
        cur_schema.push_back(c.name + ":" + std::to_string(static_cast<int>(c.type)));
    }
    const bool schema_changed = (econ.synced_working_gen == 0) || (cur_schema != econ.synced_schema_cols);
    econ.synced_working_gen = working_table_gen;
    if (!schema_changed) {
        return;
    }
    econ.synced_schema_cols = std::move(cur_schema);

    auto colExists = [&](const std::string& name) {
        return !name.empty() && findColCi(tbl, name) >= 0;
    };
    auto numericColExists = [&](const std::string& name) {
        if (name.empty()) return false;
        const int idx = findColCi(tbl, name);
        return idx >= 0 && tbl.columns[static_cast<size_t>(idx)].type == data::ColumnType::Numeric;
    };

    if (!colExists(econ.dep_col)) {
        econ.dep_col = firstExistingCol(tbl, {"ROA", "Revenue", "SP500", "Yield_10Y"});
        if (econ.dep_col.empty()) {
            const int ti = activeSeriesColumnIndex();
            econ.dep_col = (ti >= 0) ? tbl.columns[static_cast<size_t>(ti)].name
                                     : tbl.columns[static_cast<size_t>(num_cols.front())].name;
        }
    }

    // Filter stale regressors
    std::vector<std::string> kept_regs;
    for (const auto& r : econ.regressor_cols) {
        if (colExists(r) && r != econ.dep_col) kept_regs.push_back(r);
    }
    if (kept_regs.empty()) {
        for (const char* pref : {"RD_Intensity", "Leverage", "Log_Assets"}) {
            const int idx = findColCi(tbl, pref);
            if (idx >= 0 && tbl.columns[static_cast<size_t>(idx)].name != econ.dep_col) {
                kept_regs.push_back(tbl.columns[static_cast<size_t>(idx)].name);
            }
        }
        if (kept_regs.empty()) {
            for (int ci : num_cols) {
                const std::string& nm = tbl.columns[static_cast<size_t>(ci)].name;
                if (nm != econ.dep_col) {
                    kept_regs.push_back(nm);
                    if (kept_regs.size() >= 3) break;
                }
            }
        }
    }
    econ.regressor_cols = std::move(kept_regs);

    if (!colExists(econ.entity_col)) {
        econ.entity_col = firstExistingCol(tbl, {"Firm", "Entity", "ID", "Ticker", "Company"});
        if (econ.entity_col.empty()) {
            for (const auto& c : tbl.columns) {
                if (c.type == data::ColumnType::Text) {
                    econ.entity_col = c.name;
                    break;
                }
            }
        }
    }
    if (!colExists(econ.time_col)) {
        econ.time_col = firstExistingCol(tbl, {"Year", "Quarter", "Date", "Period", "Time"});
        if (econ.time_col.empty()) {
            const int di = tbl.findDateColumnIndex();
            if (di >= 0) econ.time_col = tbl.columns[static_cast<size_t>(di)].name;
        }
    }
    if (!colExists(econ.endog_col)) {
        econ.endog_col = firstExistingCol(tbl, {"RD_Intensity"});
        if (econ.endog_col.empty() && !econ.regressor_cols.empty()) econ.endog_col = econ.regressor_cols.front();
    }
    if (!colExists(econ.instr_col)) {
        econ.instr_col = firstExistingCol(tbl, {"Tax_Credit_IV"});
        if (econ.instr_col.empty() && econ.regressor_cols.size() >= 2) econ.instr_col = econ.regressor_cols.back();
    }
    if (!colExists(econ.did_treated_col)) {
        econ.did_treated_col = firstExistingCol(tbl, {"Treated", "Treatment", "Treat"});
    }
    if (!colExists(econ.did_post_col)) {
        econ.did_post_col = firstExistingCol(tbl, {"Post", "After"});
    }
    if (!colExists(econ.did_reltime_col)) {
        econ.did_reltime_col = firstExistingCol(tbl, {"Rel_Time", "Event_Time", "RelTime"});
    }
    if (!colExists(econ.rdd_running_col)) {
        econ.rdd_running_col = firstExistingCol(tbl, {"Grant_Score", "Score", "Running"});
        if (econ.rdd_running_col.empty() && !econ.regressor_cols.empty()) econ.rdd_running_col = econ.regressor_cols.front();
    }
    if (!colExists(econ.surv_duration_col)) {
        econ.surv_duration_col = firstExistingCol(tbl, {"Survival_M", "Duration", "Time"});
    }
    if (!colExists(econ.surv_event_col)) {
        econ.surv_event_col = firstExistingCol(tbl, {"Exit_Event", "Default_Flag", "Event"});
    }

    // Macro system default variables: keep only valid numeric columns in active table,
    // and default to up to the first 4 numeric columns when switching to a new dataset/schema.
    std::vector<std::string> kept_macro;
    for (const auto& m : econ.macro_cols) {
        if (numericColExists(m) &&
            std::find(kept_macro.begin(), kept_macro.end(), m) == kept_macro.end()) {
            kept_macro.push_back(m);
        }
    }
    if (kept_macro.size() < 2) {
        kept_macro.clear();
        for (int ci : num_cols) {
            const std::string& nm = tbl.columns[static_cast<size_t>(ci)].name;
            const std::string low = data::toLowerAscii(nm);
            if (low == "year" || low == "treated" || low == "post" || low == "rel_time" ||
                low == "default_flag" || low == "exit_event") continue;
            kept_macro.push_back(nm);
            if (kept_macro.size() >= 4) break;
        }
        if (kept_macro.size() < 2) {
            kept_macro.clear();
            for (size_t i = 0; i < std::min<size_t>(4, num_cols.size()); ++i) {
                kept_macro.push_back(tbl.columns[static_cast<size_t>(num_cols[i])].name);
            }
        }
    }
    econ.macro_cols = std::move(kept_macro);
    const int k_macro = static_cast<int>(econ.macro_cols.size());
    if (k_macro >= 2) {
        econ.irf_shock_idx = std::clamp(econ.irf_shock_idx, 0, k_macro - 1);
        econ.irf_response_idx = std::clamp(econ.irf_response_idx, 0, k_macro - 1);
        if (econ.irf_response_idx == econ.irf_shock_idx) econ.irf_response_idx = (econ.irf_shock_idx + 1) % k_macro;
        econ.lp_shock_idx = std::clamp(econ.lp_shock_idx, 0, k_macro - 1);
        econ.lp_response_idx = std::clamp(econ.lp_response_idx, 0, k_macro - 1);
        if (econ.lp_response_idx == econ.lp_shock_idx) econ.lp_response_idx = (econ.lp_shock_idx + 1) % k_macro;
    }
    if (!numericColExists(econ.dcc_col_a)) {
        econ.dcc_col_a = !econ.macro_cols.empty()
                             ? econ.macro_cols[0]
                             : tbl.columns[static_cast<size_t>(num_cols[0])].name;
    }
    if (!numericColExists(econ.dcc_col_b) || econ.dcc_col_b == econ.dcc_col_a) {
        econ.dcc_col_b.clear();
        for (const auto& mc : econ.macro_cols) {
            if (mc != econ.dcc_col_a) {
                econ.dcc_col_b = mc;
                break;
            }
        }
        if (econ.dcc_col_b.empty()) {
            for (int ci : num_cols) {
                const std::string& nm = tbl.columns[static_cast<size_t>(ci)].name;
                if (nm != econ.dcc_col_a) {
                    econ.dcc_col_b = nm;
                    break;
                }
            }
        }
    }

    if (econ.console_output.empty()) {
        econ.console_output =
            "Fiskal's Analysis Tool - Econometrics Command Console\n"
            "Type 'help' for commands (reg, xtreg, ivregress, logit, poisson, qreg, tobit, did, rdd, cox, var, johansen, lp, dcc, eststo, esttab).\n\n";
    }
    if (econ.script_editor[0] == '\0') {
        const char* default_script =
            "# Fiskal's Analysis Tool - Reproducible Econometrics Script (.fk)\n"
            "describe\n"
            "reg ROA RD_Intensity Leverage Log_Assets, vce(hc1)\n"
            "eststo Pooled_OLS\n"
            "xtreg ROA RD_Intensity Leverage Log_Assets, fe entity(Firm) time(Year)\n"
            "eststo TwoWay_FE\n"
            "ivregress ROA (RD_Intensity = Tax_Credit_IV) Leverage Log_Assets, vce(hc1)\n"
            "eststo IV_2SLS\n"
            "esttab ascii\n";
        std::snprintf(econ.script_editor, sizeof(econ.script_editor), "%s", default_script);
    }
}

void AppState::runEconometricsModelAsync() {
    if (working_table.empty()) return;
    const auto snap = working_snapshot ? working_snapshot : std::make_shared<const data::DataTable>(working_table);
    const int model_kind = econ.model_kind;
    const quant::VceType vce = econ.vce_type;
    const bool do_wild = econ.run_wild_boot;
    const int wild_reps = econ.wild_boot_reps;
    const std::string dep_col = econ.dep_col;
    const std::vector<std::string> reg_cols = econ.regressor_cols;
    const std::string ent_col = econ.entity_col;
    const std::string time_col = econ.time_col;
    const std::string c2_col = econ.cluster2_col;
    const std::string endog_col = econ.endog_col;
    const std::string instr_col = econ.instr_col;
    const double q_tau = econ.quantile_tau;
    const double tobit_ll = econ.tobit_lower;
    const uint64_t job_gen = ++econ_job_gen;

    struct ModelOut {
        quant::RegressionSpecResult spec;
        quant::WildBootstrapResult wild;
        std::string recorded_cmd;
    };
    auto out = std::make_shared<ModelOut>();

    worker.submit(
        "Running Econometric Specification...",
        [snap, model_kind, vce, do_wild, wild_reps, dep_col, reg_cols, ent_col, time_col,
         c2_col, endog_col, instr_col, q_tau, tobit_ll, out](quant::JobHandle& job) {
            job.setProgress(0.15f);
            const int dep_idx = findColCi(*snap, dep_col);
            if (dep_idx < 0) {
                out->spec.error = "Select a valid numeric dependent variable.";
                return;
            }
            std::vector<int> x_idx;
            std::vector<std::string> x_names;
            for (const auto& rn : reg_cols) {
                int idx = findColCi(*snap, rn);
                if (idx >= 0 && idx != dep_idx && snap->columns[static_cast<size_t>(idx)].type == data::ColumnType::Numeric) {
                    x_idx.push_back(idx);
                    x_names.push_back(snap->columns[static_cast<size_t>(idx)].name);
                }
            }
            if (x_idx.empty() && model_kind != 4 && model_kind != 5) {
                out->spec.error = "Select at least one numeric regressor.";
                return;
            }

            const size_t nrows = snap->rowCount();
            std::vector<int> raw_ent, raw_time, raw_c2;
            const int ent_i = findColCi(*snap, ent_col);
            const int time_i = findColCi(*snap, time_col);
            const int c2_i = findColCi(*snap, c2_col);
            if (ent_i >= 0) raw_ent = encodeColToIds(snap->columns[static_cast<size_t>(ent_i)], nrows);
            if (time_i >= 0) raw_time = encodeColToIds(snap->columns[static_cast<size_t>(time_i)], nrows);
            if (c2_i >= 0) raw_c2 = encodeColToIds(snap->columns[static_cast<size_t>(c2_i)], nrows);

            // IV models handle endog/instr separately
            if (model_kind == 4 || model_kind == 5) {
                const int en_i = findColCi(*snap, endog_col);
                const int z_i = findColCi(*snap, instr_col);
                if (en_i < 0 || z_i < 0) {
                    out->spec.error = "IV/2SLS requires valid Endogenous and Instrument numeric columns.";
                    return;
                }
                std::vector<int> ex_idx;
                std::vector<std::string> ex_names;
                for (size_t j = 0; j < x_idx.size(); ++j) {
                    if (x_idx[j] != en_i && x_idx[j] != z_i) {
                        ex_idx.push_back(x_idx[j]);
                        ex_names.push_back(x_names[j]);
                    }
                }
                std::vector<size_t> valid;
                for (size_t r = 0; r < nrows; ++r) {
                    bool ok = std::isfinite(snap->columns[static_cast<size_t>(dep_idx)].numeric_values[r]) &&
                              std::isfinite(snap->columns[static_cast<size_t>(en_i)].numeric_values[r]) &&
                              std::isfinite(snap->columns[static_cast<size_t>(z_i)].numeric_values[r]);
                    for (int xi : ex_idx) {
                        if (!std::isfinite(snap->columns[static_cast<size_t>(xi)].numeric_values[r])) { ok = false; break; }
                    }
                    if (ok) valid.push_back(r);
                }
                const Eigen::Index m = static_cast<Eigen::Index>(valid.size());
                if (m < 10) { out->spec.error = "Insufficient complete rows for IV estimation."; return; }
                Eigen::VectorXd y(m);
                Eigen::MatrixXd Xend(m, 1), Zexcl(m, 1), Xex(m, static_cast<Eigen::Index>(ex_idx.size()));
                std::vector<int> cl;
                for (Eigen::Index i = 0; i < m; ++i) {
                    const size_t r = valid[static_cast<size_t>(i)];
                    y[i] = snap->columns[static_cast<size_t>(dep_idx)].numeric_values[r];
                    Xend(i, 0) = snap->columns[static_cast<size_t>(en_i)].numeric_values[r];
                    Zexcl(i, 0) = snap->columns[static_cast<size_t>(z_i)].numeric_values[r];
                    for (size_t j = 0; j < ex_idx.size(); ++j) {
                        Xex(i, static_cast<Eigen::Index>(j)) = snap->columns[static_cast<size_t>(ex_idx[j])].numeric_values[r];
                    }
                    if (!raw_ent.empty()) cl.push_back(raw_ent[r]);
                }
                job.setProgress(0.55f);
                out->spec = quant::fitIv2Sls(y, Xend, Xex, Zexcl, snap->columns[static_cast<size_t>(dep_idx)].name,
                                             {snap->columns[static_cast<size_t>(en_i)].name}, ex_names,
                                             vce, model_kind == 5, cl);
                out->recorded_cmd = "ivregress " + dep_col + " (" + endog_col + " = " + instr_col + ")";
                for (const auto& exn : ex_names) out->recorded_cmd += " " + exn;
                if (model_kind == 5) out->recorded_cmd += ", gmm";
                job.setProgress(0.95f);
                return;
            }

            // Collect aligned complete rows
            std::vector<size_t> valid;
            for (size_t r = 0; r < nrows; ++r) {
                if (!std::isfinite(snap->columns[static_cast<size_t>(dep_idx)].numeric_values[r])) continue;
                bool ok = true;
                for (int xi : x_idx) {
                    if (!std::isfinite(snap->columns[static_cast<size_t>(xi)].numeric_values[r])) { ok = false; break; }
                }
                if (!ok) continue;
                if ((model_kind == 1 || model_kind == 2 || model_kind == 3) && (raw_ent.empty() || raw_ent[r] < 0)) continue;
                if (model_kind == 2 && (raw_time.empty() || raw_time[r] < 0)) continue;
                valid.push_back(r);
            }

            const Eigen::Index m = static_cast<Eigen::Index>(valid.size());
            const Eigen::Index k = static_cast<Eigen::Index>(x_idx.size());
            if (m < k + 4) {
                out->spec.error = "Insufficient finite observations (" + std::to_string(m) + ").";
                return;
            }

            Eigen::VectorXd y(m);
            Eigen::MatrixXd X(m, k);
            std::vector<int> ent, tm, cl2;
            for (Eigen::Index i = 0; i < m; ++i) {
                const size_t r = valid[static_cast<size_t>(i)];
                y[i] = snap->columns[static_cast<size_t>(dep_idx)].numeric_values[r];
                for (Eigen::Index j = 0; j < k; ++j) {
                    X(i, j) = snap->columns[static_cast<size_t>(x_idx[static_cast<size_t>(j)])].numeric_values[r];
                }
                if (!raw_ent.empty()) ent.push_back(raw_ent[r]);
                if (!raw_time.empty()) tm.push_back(raw_time[r]);
                if (!raw_c2.empty()) cl2.push_back(raw_c2[r]);
            }

            std::string reg_list;
            for (const auto& xn : x_names) reg_list += " " + xn;
            const std::string dep_nm = snap->columns[static_cast<size_t>(dep_idx)].name;

            job.setProgress(0.40f);
            if (model_kind == 0) {
                const auto& c1 = (vce == quant::VceType::DriscollKraay) ? tm : ent;
                const auto& c2 = (!cl2.empty()) ? cl2 : tm;
                out->spec = quant::fitRobustOls(y, X, dep_nm, x_names, vce, c1, c2);
                out->recorded_cmd = "reg " + dep_nm + reg_list;
                if (do_wild && !ent.empty()) {
                    Eigen::MatrixXd Xc(m, k + 1);
                    Xc.col(0).setOnes();
                    Xc.rightCols(k) = X;
                    out->wild = quant::runWildClusterBootstrap(Xc, y, ent, 1, wild_reps);
                    out->wild.coef_name = x_names.front();
                }
            } else if (model_kind == 1) {
                out->spec = quant::fitPanelFixedEffects(y, X, dep_nm, x_names, ent, {}, vce);
                out->recorded_cmd = "xtreg " + dep_nm + reg_list + ", fe entity(" + ent_col + ")";
            } else if (model_kind == 2) {
                out->spec = quant::fitPanelFixedEffects(y, X, dep_nm, x_names, ent, tm, vce);
                out->recorded_cmd = "xtreg " + dep_nm + reg_list + ", fe entity(" + ent_col + ") time(" + time_col + ")";
            } else if (model_kind == 3) {
                out->spec = quant::fitPanelRandomEffects(y, X, dep_nm, x_names, ent);
                out->recorded_cmd = "xtreg " + dep_nm + reg_list + ", re entity(" + ent_col + ")";
            } else if (model_kind == 6 || model_kind == 7) {
                std::vector<int> y01(static_cast<size_t>(m), 0);
                for (Eigen::Index i = 0; i < m; ++i) y01[static_cast<size_t>(i)] = (y[i] > 0.5) ? 1 : 0;
                out->spec = quant::fitBinaryChoice(y01, X, dep_nm, x_names, model_kind == 7);
                out->recorded_cmd = std::string(model_kind == 7 ? "probit " : "logit ") + dep_nm + reg_list;
            } else if (model_kind == 8 || model_kind == 9) {
                std::vector<double> yc(static_cast<size_t>(m));
                for (Eigen::Index i = 0; i < m; ++i) yc[static_cast<size_t>(i)] = y[i];
                out->spec = quant::fitCountModel(yc, X, dep_nm, x_names, model_kind == 9);
                out->recorded_cmd = std::string(model_kind == 9 ? "negbin " : "poisson ") + dep_nm + reg_list;
            } else if (model_kind == 10) {
                out->spec = quant::fitQuantileRegression(y, X, dep_nm, x_names, q_tau);
                out->recorded_cmd = "qreg " + dep_nm + reg_list + ", q(" + std::to_string(q_tau) + ")";
            } else {
                out->spec = quant::fitTobit(y, X, dep_nm, x_names, tobit_ll);
                out->recorded_cmd = "tobit " + dep_nm + reg_list + ", ll(" + std::to_string(tobit_ll) + ")";
            }
            job.setProgress(0.98f);
        },
        [this, job_gen, out](const quant::JobHandle& job) {
            if (job_gen != econ_job_gen || job.isCancelled()) return;
            if (!job.error.empty()) {
                setToast("Econometrics error: " + job.error, true, 6.0f);
                return;
            }
            if (!out->spec.ok) {
                setToast(out->spec.error.empty() ? "Estimation failed." : out->spec.error, true, 6.0f);
                return;
            }
            econ.session.last_spec = std::move(out->spec);
            econ.session.has_last_spec = true;
            econ.wild_boot = std::move(out->wild);
            if (!out->recorded_cmd.empty()) {
                econ.session.script_history.push_back(out->recorded_cmd);
                econ.console_output += "> " + out->recorded_cmd + "\n" +
                                       quant::formatRegressionSpecSummary(econ.session.last_spec) + "\n";
            }
            notifyPlotsDataChanged();
        });
}

void AppState::runEconometricsCausalAsync() {
    if (working_table.empty()) return;
    const auto snap = working_snapshot ? working_snapshot : std::make_shared<const data::DataTable>(working_table);
    const std::string dep_col = econ.dep_col;
    const std::string treat_col = econ.did_treated_col;
    const std::string post_col = econ.did_post_col;
    const std::string rel_col = econ.did_reltime_col;
    const std::string ent_col = econ.entity_col;
    const std::string time_col = econ.time_col;
    const std::string run_col = econ.rdd_running_col;
    const double cutoff = econ.rdd_cutoff;
    const double bw = econ.rdd_bandwidth;
    const std::vector<std::string> reg_cols = econ.regressor_cols;
    const uint64_t job_gen = ++econ_job_gen;

    struct CausalOut {
        quant::DidEventStudyResult did;
        quant::SharpRddResult rdd;
        quant::PropensityScoreResult psm;
    };
    auto out = std::make_shared<CausalOut>();

    worker.submit(
        "Running Causal Inference Suite (DiD / Event Study / RDD / PSM)...",
        [snap, dep_col, treat_col, post_col, rel_col, ent_col, time_col, run_col, cutoff, bw, reg_cols, out](quant::JobHandle& job) {
            const size_t nrows = snap->rowCount();
            const int dep_i = findColCi(*snap, dep_col);
            if (dep_i < 0) return;

            const int tr_i = findColCi(*snap, treat_col);
            const int po_i = findColCi(*snap, post_col);
            const int rl_i = findColCi(*snap, rel_col);
            const int ent_i = findColCi(*snap, ent_col);
            const int tm_i = findColCi(*snap, time_col);
            const int rn_i = findColCi(*snap, run_col);

            std::vector<int> ctrl_i;
            std::vector<std::string> ctrl_n;
            for (const auto& c : reg_cols) {
                int idx = findColCi(*snap, c);
                if (idx >= 0 && idx != dep_i && idx != tr_i && idx != po_i && idx != rl_i &&
                    snap->columns[static_cast<size_t>(idx)].type == data::ColumnType::Numeric) {
                    ctrl_i.push_back(idx);
                    ctrl_n.push_back(snap->columns[static_cast<size_t>(idx)].name);
                }
            }

            // 1. DiD + Event Study
            job.setProgress(0.20f);
            if (tr_i >= 0 && po_i >= 0) {
                std::vector<int> raw_ent = (ent_i >= 0) ? encodeColToIds(snap->columns[static_cast<size_t>(ent_i)], nrows) : std::vector<int>{};
                std::vector<int> raw_tm = (tm_i >= 0) ? encodeColToIds(snap->columns[static_cast<size_t>(tm_i)], nrows) : std::vector<int>{};
                std::vector<size_t> valid;
                for (size_t r = 0; r < nrows; ++r) {
                    bool ok = std::isfinite(snap->columns[static_cast<size_t>(dep_i)].numeric_values[r]) &&
                              std::isfinite(snap->columns[static_cast<size_t>(tr_i)].numeric_values[r]) &&
                              std::isfinite(snap->columns[static_cast<size_t>(po_i)].numeric_values[r]);
                    if (rl_i >= 0 && !std::isfinite(snap->columns[static_cast<size_t>(rl_i)].numeric_values[r])) ok = false;
                    for (int ci : ctrl_i) {
                        if (!std::isfinite(snap->columns[static_cast<size_t>(ci)].numeric_values[r])) { ok = false; break; }
                    }
                    if (ok) valid.push_back(r);
                }
                const Eigen::Index m = static_cast<Eigen::Index>(valid.size());
                if (m >= 12) {
                    Eigen::VectorXd y(m);
                    Eigen::MatrixXd C(m, static_cast<Eigen::Index>(ctrl_i.size()));
                    std::vector<int> tr(static_cast<size_t>(m)), po(static_cast<size_t>(m)), ent, tm, rel;
                    for (Eigen::Index i = 0; i < m; ++i) {
                        const size_t r = valid[static_cast<size_t>(i)];
                        y[i] = snap->columns[static_cast<size_t>(dep_i)].numeric_values[r];
                        tr[static_cast<size_t>(i)] = (snap->columns[static_cast<size_t>(tr_i)].numeric_values[r] > 0.5) ? 1 : 0;
                        po[static_cast<size_t>(i)] = (snap->columns[static_cast<size_t>(po_i)].numeric_values[r] > 0.5) ? 1 : 0;
                        for (size_t j = 0; j < ctrl_i.size(); ++j) {
                            C(i, static_cast<Eigen::Index>(j)) = snap->columns[static_cast<size_t>(ctrl_i[j])].numeric_values[r];
                        }
                        if (!raw_ent.empty()) ent.push_back(raw_ent[r]);
                        if (!raw_tm.empty()) tm.push_back(raw_tm[r]);
                        if (rl_i >= 0) rel.push_back(static_cast<int>(std::llround(snap->columns[static_cast<size_t>(rl_i)].numeric_values[r])));
                    }
                    out->did = quant::fitDifferenceInDifferences(y, tr, po, C, dep_col, ctrl_n, ent, tm, rel);

                    // 3. PSM & IPW using same treated indicator + covariates
                    if (!ctrl_i.empty()) {
                        std::vector<double> yv(static_cast<size_t>(m));
                        for (Eigen::Index i = 0; i < m; ++i) yv[static_cast<size_t>(i)] = y[i];
                        out->psm = quant::fitPropensityScoreIpw(yv, tr, C, ctrl_n);
                    }
                }
            }

            // 2. Sharp RDD
            job.setProgress(0.65f);
            if (rn_i >= 0) {
                std::vector<double> yv, xv;
                for (size_t r = 0; r < nrows; ++r) {
                    const double yval = snap->columns[static_cast<size_t>(dep_i)].numeric_values[r];
                    const double xval = snap->columns[static_cast<size_t>(rn_i)].numeric_values[r];
                    if (std::isfinite(yval) && std::isfinite(xval)) {
                        yv.push_back(yval);
                        xv.push_back(xval);
                    }
                }
                if (yv.size() >= 20) {
                    out->rdd = quant::fitSharpRdd(yv, xv, cutoff, bw);
                }
            }
            job.setProgress(0.98f);
        },
        [this, job_gen, out](const quant::JobHandle& job) {
            if (job_gen != econ_job_gen || job.isCancelled() || !job.error.empty()) return;
            econ.session.last_did = std::move(out->did);
            econ.session.last_rdd = std::move(out->rdd);
            econ.session.last_psm = std::move(out->psm);
            notifyPlotsDataChanged();
        });
}

void AppState::runEconometricsMacroAsync() {
    if (working_table.empty() || econ.macro_cols.size() < 2) {
        setToast("Select at least 2 numeric series for Macro Econometrics.", true);
        return;
    }
    const auto snap = working_snapshot ? working_snapshot : std::make_shared<const data::DataTable>(working_table);
    const auto cols = econ.macro_cols;
    const int lags = econ.var_lags;
    const int horizon = econ.var_horizon;
    const int boot_reps = econ.var_boot_reps;
    const int lp_s = std::clamp(econ.lp_shock_idx, 0, static_cast<int>(cols.size()) - 1);
    const int lp_r = std::clamp(econ.lp_response_idx, 0, static_cast<int>(cols.size()) - 1);
    const bool lp_one_sd = econ.lp_one_sd_shock;
    const std::string dcc_col_a = econ.dcc_col_a;
    const std::string dcc_col_b = econ.dcc_col_b;
    const uint64_t job_gen = ++econ_job_gen;

    struct MacroOut {
        quant::VarResult var_res;
        quant::JohansenResult joh_res;
        quant::LocalProjectionResult lp_res;
        quant::DccGarchResult dcc_res;
    };
    auto out = std::make_shared<MacroOut>();

    worker.submit(
        "Running Macro Econometrics (VAR / IRF / Johansen / LP / DCC-GARCH)...",
        [snap, cols, lags, horizon, boot_reps, lp_s, lp_r, lp_one_sd, dcc_col_a, dcc_col_b, out](quant::JobHandle& job) {
            std::vector<int> idx;
            std::vector<std::string> names;
            for (const auto& c : cols) {
                int ci = findColCi(*snap, c);
                if (ci >= 0 && snap->columns[static_cast<size_t>(ci)].type == data::ColumnType::Numeric) {
                    idx.push_back(ci);
                    names.push_back(snap->columns[static_cast<size_t>(ci)].name);
                }
            }
            if (idx.size() < 2) return;
            const size_t nrows = snap->rowCount();
            std::vector<size_t> valid;
            for (size_t r = 0; r < nrows; ++r) {
                bool ok = true;
                for (int ci : idx) {
                    if (!std::isfinite(snap->columns[static_cast<size_t>(ci)].numeric_values[r])) { ok = false; break; }
                }
                if (ok) valid.push_back(r);
            }
            const Eigen::Index T = static_cast<Eigen::Index>(valid.size());
            const Eigen::Index K = static_cast<Eigen::Index>(idx.size());
            if (T < 25) return;

            Eigen::MatrixXd Y(T, K);
            for (Eigen::Index t = 0; t < T; ++t) {
                const size_t r = valid[static_cast<size_t>(t)];
                for (Eigen::Index k = 0; k < K; ++k) {
                    Y(t, k) = snap->columns[static_cast<size_t>(idx[static_cast<size_t>(k)])].numeric_values[r];
                }
            }

            job.setProgress(0.25f);
            out->var_res = quant::fitVarModel(Y, names, lags, horizon, boot_reps);

            job.setProgress(0.55f);
            out->joh_res = quant::runJohansenTest(Y, names, lags);

            job.setProgress(0.72f);
            const int sr = std::min(lp_r, static_cast<int>(K) - 1);
            const int ss = std::min(lp_s, static_cast<int>(K) - 1);
            std::vector<double> resp(static_cast<size_t>(T)), shock(static_cast<size_t>(T));
            for (Eigen::Index t = 0; t < T; ++t) {
                resp[static_cast<size_t>(t)] = Y(t, sr);
                shock[static_cast<size_t>(t)] = Y(t, ss);
            }
            out->lp_res = quant::fitLocalProjections(resp, shock, Eigen::MatrixXd(0, 0),
                                                     names[static_cast<size_t>(sr)], names[static_cast<size_t>(ss)],
                                                     horizon, lags, lp_one_sd);

            job.setProgress(0.88f);
            const int da_ci = findColCi(*snap, dcc_col_a);
            const int db_ci = findColCi(*snap, dcc_col_b);
            if (da_ci >= 0 && db_ci >= 0 && da_ci != db_ci &&
                snap->columns[static_cast<size_t>(da_ci)].type == data::ColumnType::Numeric &&
                snap->columns[static_cast<size_t>(db_ci)].type == data::ColumnType::Numeric) {
                std::vector<double> sa, sb;
                sa.reserve(nrows);
                sb.reserve(nrows);
                for (size_t r = 0; r < nrows; ++r) {
                    const double va = snap->columns[static_cast<size_t>(da_ci)].numeric_values[r];
                    const double vb = snap->columns[static_cast<size_t>(db_ci)].numeric_values[r];
                    if (std::isfinite(va) && std::isfinite(vb)) {
                        sa.push_back(va);
                        sb.push_back(vb);
                    }
                }
                out->dcc_res = quant::fitDccGarch(sa, sb,
                                                  snap->columns[static_cast<size_t>(da_ci)].name,
                                                  snap->columns[static_cast<size_t>(db_ci)].name);
            }
            job.setProgress(0.99f);
        },
        [this, job_gen, out](const quant::JobHandle& job) {
            if (job_gen != econ_job_gen || job.isCancelled() || !job.error.empty()) return;
            econ.session.last_var = std::move(out->var_res);
            econ.session.last_johansen = std::move(out->joh_res);
            econ.session.last_lp = std::move(out->lp_res);
            econ.session.last_dcc = std::move(out->dcc_res);
            notifyPlotsDataChanged();
        });
}

void AppState::runEconometricsSurvivalQuantileAsync() {
    if (working_table.empty()) return;
    const auto snap = working_snapshot ? working_snapshot : std::make_shared<const data::DataTable>(working_table);
    const std::string dep_col = econ.dep_col;
    const std::vector<std::string> reg_cols = econ.regressor_cols;
    const std::string dur_col = econ.surv_duration_col;
    const std::string ev_col = econ.surv_event_col;
    const uint64_t job_gen = ++econ_job_gen;

    struct SqOut {
        quant::SurvivalAnalysisResult surv;
        std::vector<quant::QuantileProfilePoint> qprof;
        std::string qvar;
    };
    auto out = std::make_shared<SqOut>();

    worker.submit(
        "Running Survival (KM + Cox PH) & Quantile Profile...",
        [snap, dep_col, reg_cols, dur_col, ev_col, out](quant::JobHandle& job) {
            const size_t nrows = snap->rowCount();
            std::vector<int> x_idx;
            std::vector<std::string> x_names;
            for (const auto& rn : reg_cols) {
                int ci = findColCi(*snap, rn);
                if (ci >= 0 && snap->columns[static_cast<size_t>(ci)].type == data::ColumnType::Numeric) {
                    x_idx.push_back(ci);
                    x_names.push_back(snap->columns[static_cast<size_t>(ci)].name);
                }
            }

            // 1. Survival Analysis
            job.setProgress(0.25f);
            const int di = findColCi(*snap, dur_col);
            const int ei = findColCi(*snap, ev_col);
            if (di >= 0 && ei >= 0 && !x_idx.empty()) {
                std::vector<size_t> valid;
                for (size_t r = 0; r < nrows; ++r) {
                    bool ok = std::isfinite(snap->columns[static_cast<size_t>(di)].numeric_values[r]) &&
                              std::isfinite(snap->columns[static_cast<size_t>(ei)].numeric_values[r]);
                    for (int xi : x_idx) {
                        if (!std::isfinite(snap->columns[static_cast<size_t>(xi)].numeric_values[r])) { ok = false; break; }
                    }
                    if (ok) valid.push_back(r);
                }
                if (valid.size() >= 15) {
                    const size_t m = valid.size();
                    std::vector<double> dur(m);
                    std::vector<int> ev(m);
                    Eigen::MatrixXd X(static_cast<Eigen::Index>(m), static_cast<Eigen::Index>(x_idx.size()));
                    for (size_t i = 0; i < m; ++i) {
                        const size_t r = valid[i];
                        dur[i] = snap->columns[static_cast<size_t>(di)].numeric_values[r];
                        ev[i] = (snap->columns[static_cast<size_t>(ei)].numeric_values[r] > 0.5) ? 1 : 0;
                        for (size_t j = 0; j < x_idx.size(); ++j) {
                            X(static_cast<Eigen::Index>(i), static_cast<Eigen::Index>(j)) =
                                snap->columns[static_cast<size_t>(x_idx[j])].numeric_values[r];
                        }
                    }
                    out->surv = quant::fitSurvivalAnalysis(dur, ev, X, x_names);
                }
            }

            // 2. Quantile Regression Profile across tau in [0.1, ..., 0.9]
            job.setProgress(0.65f);
            const int yi = findColCi(*snap, dep_col);
            if (yi >= 0 && !x_idx.empty()) {
                std::vector<size_t> valid;
                for (size_t r = 0; r < nrows; ++r) {
                    bool ok = std::isfinite(snap->columns[static_cast<size_t>(yi)].numeric_values[r]);
                    for (int xi : x_idx) {
                        if (!std::isfinite(snap->columns[static_cast<size_t>(xi)].numeric_values[r])) { ok = false; break; }
                    }
                    if (ok) valid.push_back(r);
                }
                if (valid.size() >= 15) {
                    const Eigen::Index m = static_cast<Eigen::Index>(valid.size());
                    Eigen::VectorXd y(m);
                    Eigen::MatrixXd X(m, static_cast<Eigen::Index>(x_idx.size()));
                    for (Eigen::Index i = 0; i < m; ++i) {
                        const size_t r = valid[static_cast<size_t>(i)];
                        y[i] = snap->columns[static_cast<size_t>(yi)].numeric_values[r];
                        for (size_t j = 0; j < x_idx.size(); ++j) {
                            X(i, static_cast<Eigen::Index>(j)) =
                                snap->columns[static_cast<size_t>(x_idx[j])].numeric_values[r];
                        }
                    }
                    out->qprof = quant::computeQuantileProfile(y, X, 0);
                    out->qvar = x_names.front();
                }
            }
            job.setProgress(0.98f);
        },
        [this, job_gen, out](const quant::JobHandle& job) {
            if (job_gen != econ_job_gen || job.isCancelled() || !job.error.empty()) return;
            econ.session.last_survival = std::move(out->surv);
            econ.qreg_profile = std::move(out->qprof);
            econ.qreg_profile_var = std::move(out->qvar);
            notifyPlotsDataChanged();
        });
}

void AppState::executeEconometricsCommand(const std::string& cmd) {
    const std::string trimmed = data::trimWhitespace(cmd);
    if (trimmed.empty()) return;
    econ.console_output += "> " + trimmed + "\n";
    auto res = quant::executeCommandLine(trimmed, working_table, econ.session, true);
    if (!res.ok) {
        econ.console_output += "[ERROR] " + res.error + "\n\n";
        setToast(res.error, true, 5.0f);
        return;
    }
    if (!res.text.empty()) {
        econ.console_output += res.text + "\n";
    }
    if (res.table_modified) {
        working_snapshot = std::make_shared<const data::DataTable>(working_table);
        health_report = quant::computeDatasetHealth(working_table);
        ++pipeline_generation;
        ++working_table_gen;
        syncEconometricsFromWorkbook();
        setToast("Active table updated by command.", false, 3.0f);
    }
    notifyPlotsDataChanged();
}

void AppState::runEconometricsScript(const std::string& script) {
    if (data::trimWhitespace(script).empty()) return;
    econ.console_output += "--- Running .fk Script ---\n";
    auto res = quant::executeScriptText(script, working_table, econ.session);
    econ.console_output += res.text + "\n";
    if (!res.ok) {
        setToast(res.error, true, 6.0f);
    } else {
        setToast("Script completed cleanly.", false, 3.5f);
    }
    if (res.table_modified) {
        working_snapshot = std::make_shared<const data::DataTable>(working_table);
        health_report = quant::computeDatasetHealth(working_table);
        ++pipeline_generation;
        ++working_table_gen;
        syncEconometricsFromWorkbook();
    }
    notifyPlotsDataChanged();
}

void AppState::exportStataDtaAsync(const std::string& filepath) {
    if (filepath.empty()) return;
    const auto snap = working_snapshot ? working_snapshot : std::make_shared<const data::DataTable>(working_table);
    auto err = std::make_shared<std::string>();
    worker.submit(
        "Exporting Stata .dta...",
        [snap, filepath, err](quant::JobHandle& job) {
            job.setProgress(0.3f);
            data::exportTableToStataDta(*snap, filepath, *err);
        },
        [this, filepath, err](const quant::JobHandle& job) {
            if (job.isCancelled()) return;
            if (!job.error.empty()) setToast("Stata .dta export failed: " + job.error, true, 6.0f);
            else if (!err->empty()) setToast(*err, true, 6.0f);
            else setToast("Exported Stata .dta to " + std::filesystem::path(filepath).filename().string(), false);
        });
}

void AppState::exportEsttabAsync(const std::string& format_tag, const std::string& filepath) {
    if (filepath.empty()) return;
    const auto specs = econ.session.stored_specs;
    const auto titles = econ.session.stored_titles;
    auto err = std::make_shared<std::string>();
    worker.submit(
        "Exporting Regression Table...",
        [specs, titles, format_tag, filepath, err](quant::JobHandle& job) {
            job.setProgress(0.4f);
            quant::exportEsttabFile(specs, titles, format_tag, filepath, *err);
        },
        [this, filepath, err](const quant::JobHandle& job) {
            if (job.isCancelled()) return;
            if (!job.error.empty()) setToast("esttab export failed: " + job.error, true, 6.0f);
            else if (!err->empty()) setToast(*err, true, 6.0f);
            else setToast("Exported regression table to " + std::filesystem::path(filepath).filename().string(), false);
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
        L"Supported Datasets (*.xlsx;*.csv;*.tsv;*.json;*.dta)\0*.xlsx;*.csv;*.tsv;*.json;*.dta\0"
        L"Excel Workbooks (*.xlsx)\0*.xlsx\0"
        L"CSV / TSV Files (*.csv;*.tsv)\0*.csv;*.tsv\0"
        L"Stata Datasets (*.dta)\0*.dta\0"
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
