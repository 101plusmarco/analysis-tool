#pragma once

#include "data/Dataset.h"

#include <cstddef>
#include <limits>
#include <string>
#include <vector>

namespace fiskal::quant {

struct Quantiles {
    double p01 = std::numeric_limits<double>::quiet_NaN();
    double p05 = std::numeric_limits<double>::quiet_NaN();
    double p10 = std::numeric_limits<double>::quiet_NaN();
    double p25 = std::numeric_limits<double>::quiet_NaN();
    double p50 = std::numeric_limits<double>::quiet_NaN();
    double p75 = std::numeric_limits<double>::quiet_NaN();
    double p90 = std::numeric_limits<double>::quiet_NaN();
    double p95 = std::numeric_limits<double>::quiet_NaN();
    double p99 = std::numeric_limits<double>::quiet_NaN();
};

struct StudentTFit {
    double mu = 0.0;
    double scale = 1.0;
    double df = 30.0; // degrees of freedom (nu)
    double log_likelihood = std::numeric_limits<double>::quiet_NaN();
    bool converged = false;
};

struct DistributionFit {
    std::vector<double> bin_centers;
    std::vector<double> bin_densities;
    std::vector<int> bin_counts;
    double bin_width = 0.0;

    std::vector<double> curve_x;
    std::vector<double> normal_pdf;
    std::vector<double> student_t_pdf;
    StudentTFit student_t;
};

struct ColumnDescriptiveStats {
    std::string column_name;
    size_t total_count = 0;
    size_t valid_count = 0;
    size_t missing_count = 0;
    double missing_ratio = 0.0;

    double mean = std::numeric_limits<double>::quiet_NaN();
    double median = std::numeric_limits<double>::quiet_NaN();
    double variance = std::numeric_limits<double>::quiet_NaN();
    double std_dev = std::numeric_limits<double>::quiet_NaN();
    double sem = std::numeric_limits<double>::quiet_NaN();
    double skewness = std::numeric_limits<double>::quiet_NaN();
    double excess_kurtosis = std::numeric_limits<double>::quiet_NaN();
    double min_val = std::numeric_limits<double>::quiet_NaN();
    double max_val = std::numeric_limits<double>::quiet_NaN();
    double iqr = std::numeric_limits<double>::quiet_NaN();
    double mad = std::numeric_limits<double>::quiet_NaN();

    // Jarque-Bera normality test: JB ~ Chi2(df=2), p = exp(-JB / 2)
    double jarque_bera_stat = std::numeric_limits<double>::quiet_NaN();
    double jarque_bera_pvalue = std::numeric_limits<double>::quiet_NaN();
    bool reject_normality_5pct = false;

    size_t outlier_count_iqr = 0;
    size_t outlier_count_mad = 0;
    Quantiles quantiles;
    DistributionFit distribution;
};

struct DatasetHealthReport {
    size_t row_count = 0;
    size_t col_count = 0;
    size_t numeric_cols = 0;
    size_t date_cols = 0;
    size_t text_cols = 0;
    size_t total_cells = 0;
    size_t missing_cells = 0;
    double completeness_pct = 100.0;

    size_t duplicate_timestamps = 0;
    size_t non_monotonic_dates = 0;
    std::string inferred_frequency = "Unknown";
    std::string date_start;
    std::string date_end;

    std::vector<ColumnDescriptiveStats> numeric_stats;
};

double normalPdf(double x, double mu, double sigma) noexcept;
double studentTPdf(double x, double mu, double scale, double df) noexcept;

StudentTFit fitStudentTMle(const std::vector<double>& finite_values);
ColumnDescriptiveStats computeColumnStats(const std::string& name, const std::vector<double>& values);
DatasetHealthReport computeDatasetHealth(const data::DataTable& table);

} // namespace fiskal::quant
