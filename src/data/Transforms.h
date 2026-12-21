#pragma once

#include "data/Dataset.h"

#include <string>

namespace fiskal::data {

enum class JoinType {
    Inner,
    Outer
};

enum class ImputationMethod {
    None,
    Drop,
    ForwardFill,
    Linear,
    CubicSpline
};

enum class ResampleFrequency {
    None,
    Daily,
    Weekly,
    Monthly,
    Quarterly,
    Annual
};

enum class ResampleAggregation {
    Last,
    Mean,
    Sum,
    First
};

enum class SeriesTransform {
    RawLevel,
    SimpleReturn,
    LogReturn,
    FirstDifference,
    BoxCox
};

struct TransformPipelineConfig {
    ImputationMethod imputation = ImputationMethod::None;
    ResampleFrequency resample = ResampleFrequency::None;
    ResampleAggregation aggregation = ResampleAggregation::Last;
    bool enable_winsorize = false;
    double winsorize_tail = 0.01; // clips at [tail, 1 - tail]
    SeriesTransform series_transform = SeriesTransform::RawLevel;
    double box_cox_lambda = 0.5;
    bool auto_box_cox_lambda = false;
};

// Join two tables chronologically on their Date/X columns.
DataTable joinTablesOnDate(const DataTable& left,
                           const DataTable& right,
                           JoinType join_type,
                           std::string& error_out);

// Individual composable transforms
DataTable applyImputation(const DataTable& input, ImputationMethod method);
DataTable applyResampling(const DataTable& input, ResampleFrequency freq, ResampleAggregation agg);
DataTable applyWinsorization(const DataTable& input, double tail_fraction);
DataTable applySeriesTransform(const DataTable& input,
                               SeriesTransform transform,
                               double box_cox_lambda = 0.5,
                               bool auto_lambda = false,
                               double* fitted_lambda_out = nullptr);

// Estimate optimal Box-Cox lambda via profile log-likelihood on strictly positive data.
double estimateBoxCoxLambda(const std::vector<double>& values);

// Full deterministic ETL pipeline
DataTable applyTransformPipeline(const DataTable& input,
                                 const TransformPipelineConfig& cfg,
                                 double* fitted_boxcox_lambda = nullptr);

const char* imputationLabel(ImputationMethod m) noexcept;
const char* resampleFreqLabel(ResampleFrequency f) noexcept;
const char* resampleAggLabel(ResampleAggregation a) noexcept;
const char* seriesTransformLabel(SeriesTransform t) noexcept;

// Panel & relational data operations (Stata collapse / L.x / D.x / reshape)
enum class CollapseStat {
    Mean = 0,
    Sum,
    Median,
    Min,
    Max,
    Count
};

DataTable collapseGroupBy(const DataTable& input,
                          const std::string& group_col_name,
                          CollapseStat stat,
                          std::string& error_out);

DataTable addPanelLagOrDiff(const DataTable& input,
                            const std::string& entity_col_name,
                            const std::string& time_col_name,
                            const std::string& value_col_name,
                            int lag_k,
                            bool compute_diff,
                            std::string& error_out);

DataTable reshapeWideToLong(const DataTable& input,
                            const std::string& id_col_name,
                            const std::vector<std::string>& value_col_names,
                            const std::string& variable_col_name,
                            const std::string& value_out_name,
                            std::string& error_out);

} // namespace fiskal::data
