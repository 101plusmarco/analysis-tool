#include "quant/DescriptiveStats.h"

#include <algorithm>
#include <cmath>
#include <unordered_set>

namespace fiskal::quant {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

double quantileFromSorted(const std::vector<double>& sorted, double p) noexcept {
    if (sorted.empty()) return kNaN;
    if (sorted.size() == 1) return sorted.front();
    const double clamped = std::clamp(p, 0.0, 1.0);
    const double pos = clamped * static_cast<double>(sorted.size() - 1);
    const size_t lo = static_cast<size_t>(std::floor(pos));
    const size_t hi = static_cast<size_t>(std::ceil(pos));
    const double w = pos - static_cast<double>(lo);
    return sorted[lo] * (1.0 - w) + sorted[hi] * w;
}

// Compute log-likelihood of location-scale Student-t distribution
double studentTLogLik(const std::vector<double>& x, double mu, double scale, double nu) noexcept {
    if (scale <= 1e-12 || nu <= 1.0 || x.empty()) {
        return -std::numeric_limits<double>::infinity();
    }
    const double n = static_cast<double>(x.size());
    const double c = std::lgamma(0.5 * (nu + 1.0)) - std::lgamma(0.5 * nu)
                     - 0.5 * std::log(nu * kPi) - std::log(scale);
    double sum_term = 0.0;
    const double inv_scale2 = 1.0 / (scale * scale);
    for (double v : x) {
        const double d = v - mu;
        sum_term += std::log1p((d * d * inv_scale2) / nu);
    }
    return n * c - 0.5 * (nu + 1.0) * sum_term;
}

// EM updates for (mu, scale) given fixed degrees of freedom nu
void fitLocationScaleForNu(const std::vector<double>& x, double nu, double& mu, double& scale) noexcept {
    const size_t n = x.size();
    if (n < 2) return;
    for (int iter = 0; iter < 35; ++iter) {
        double w_sum = 0.0;
        double wx_sum = 0.0;
        const double s2 = std::max(scale * scale, 1e-18);
        for (double v : x) {
            const double d = v - mu;
            const double w = (nu + 1.0) / (nu + (d * d) / s2);
            w_sum += w;
            wx_sum += w * v;
        }
        const double next_mu = (w_sum > 1e-15) ? (wx_sum / w_sum) : mu;
        double w_sq_sum = 0.0;
        for (double v : x) {
            const double d = v - next_mu;
            const double w = (nu + 1.0) / (nu + (d * d) / s2);
            w_sq_sum += w * d * d;
        }
        const double next_scale = std::sqrt(std::max(w_sq_sum / static_cast<double>(n), 1e-18));
        const double diff = std::abs(next_mu - mu) + std::abs(next_scale - scale);
        mu = next_mu;
        scale = next_scale;
        if (diff < 1e-9) break;
    }
}

std::string inferFrequencyLabel(const std::vector<double>& valid_timestamps) {
    if (valid_timestamps.size() < 2) return "Single Point";
    std::vector<double> sorted_ts = valid_timestamps;
    std::sort(sorted_ts.begin(), sorted_ts.end());
    std::vector<double> deltas;
    deltas.reserve(sorted_ts.size() - 1);
    for (size_t i = 1; i < sorted_ts.size(); ++i) {
        const double d = sorted_ts[i] - sorted_ts[i - 1];
        if (d > 0.0) deltas.push_back(d / 86400.0);
    }
    if (deltas.empty()) return "Irregular";
    std::sort(deltas.begin(), deltas.end());
    const double med_days = quantileFromSorted(deltas, 0.5);
    if (med_days < 0.5) return "Intraday";
    if (med_days <= 3.5) return "Daily";
    if (med_days <= 10.0) return "Weekly";
    if (med_days <= 40.0) return "Monthly";
    if (med_days <= 110.0) return "Quarterly";
    if (med_days <= 400.0) return "Annual";
    return "Multi-Year";
}

} // namespace

double normalPdf(double x, double mu, double sigma) noexcept {
    if (!std::isfinite(x) || !std::isfinite(mu) || !std::isfinite(sigma) || sigma <= 1e-15) {
        return 0.0;
    }
    const double z = (x - mu) / sigma;
    return std::exp(-0.5 * z * z) / (sigma * std::sqrt(2.0 * kPi));
}

double studentTPdf(double x, double mu, double scale, double df) noexcept {
    if (!std::isfinite(x) || !std::isfinite(mu) || !std::isfinite(scale) ||
        !std::isfinite(df) || scale <= 1e-15 || df <= 0.0) {
        return 0.0;
    }
    const double z = (x - mu) / scale;
    const double log_c = std::lgamma(0.5 * (df + 1.0)) - std::lgamma(0.5 * df)
                         - 0.5 * std::log(df * kPi) - std::log(scale);
    const double log_p = log_c - 0.5 * (df + 1.0) * std::log1p((z * z) / df);
    return std::exp(log_p);
}

StudentTFit fitStudentTMle(const std::vector<double>& finite_values) {
    StudentTFit fit;
    const size_t n = finite_values.size();
    if (n < 4) return fit;

    double mean = 0.0;
    for (double v : finite_values) mean += v;
    mean /= static_cast<double>(n);

    double var = 0.0;
    for (double v : finite_values) {
        const double d = v - mean;
        var += d * d;
    }
    var /= static_cast<double>(n);
    const double sd = std::sqrt(std::max(var, 1e-18));
    if (sd <= 1e-12) {
        // Zero variance series; pretend it is effectively Gaussian with df=30 and move on
        fit.mu = mean;
        fit.scale = 1e-12;
        fit.df = 30.0;
        return fit;
    }

    // Profile likelihood over tail heaviness nu in [2.1, 100.0] (2.1 for liquidation cascades, 100 for textbooks)
    static constexpr double kNuGrid[] = {
        2.1, 2.5, 3.0, 3.5, 4.0, 5.0, 6.5, 8.5, 11.0, 15.0, 22.0, 35.0, 60.0, 100.0
    };

    double best_ll = -std::numeric_limits<double>::infinity();
    double best_nu = 30.0;
    double best_mu = mean;
    double best_scale = sd;

    for (double nu : kNuGrid) {
        double mu = mean;
        double scale = sd * std::sqrt(std::max((nu - 2.0) / nu, 0.1));
        fitLocationScaleForNu(finite_values, nu, mu, scale);
        const double ll = studentTLogLik(finite_values, mu, scale, nu);
        if (ll > best_ll) {
            best_ll = ll;
            best_nu = nu;
            best_mu = mu;
            best_scale = scale;
        }
    }

    // Local golden-section refinement around best_nu
    double lo = std::max(2.05, best_nu * 0.65);
    double hi = std::min(120.0, best_nu * 1.5);
    constexpr double kInvPhi = 0.6180339887498949;
    auto evalProfile = [&](double nu, double& out_mu, double& out_scale) {
        out_mu = best_mu;
        out_scale = best_scale;
        fitLocationScaleForNu(finite_values, nu, out_mu, out_scale);
        return studentTLogLik(finite_values, out_mu, out_scale, nu);
    };

    double c = hi - kInvPhi * (hi - lo);
    double d = lo + kInvPhi * (hi - lo);
    double mu_c = best_mu, sc_c = best_scale;
    double mu_d = best_mu, sc_d = best_scale;
    double fc = evalProfile(c, mu_c, sc_c);
    double fd = evalProfile(d, mu_d, sc_d);

    for (int iter = 0; iter < 18; ++iter) {
        if (fc > fd) {
            hi = d;
            d = c;
            fd = fc;
            mu_d = mu_c;
            sc_d = sc_c;
            c = hi - kInvPhi * (hi - lo);
            fc = evalProfile(c, mu_c, sc_c);
        } else {
            lo = c;
            c = d;
            fc = fd;
            mu_c = mu_d;
            sc_c = sc_d;
            d = lo + kInvPhi * (hi - lo);
            fd = evalProfile(d, mu_d, sc_d);
        }
    }

    const double final_nu = 0.5 * (lo + hi);
    double final_mu = best_mu;
    double final_scale = best_scale;
    const double final_ll = evalProfile(final_nu, final_mu, final_scale);
    if (final_ll >= best_ll) {
        best_nu = final_nu;
        best_mu = final_mu;
        best_scale = final_scale;
        best_ll = final_ll;
    }

    fit.mu = best_mu;
    fit.scale = best_scale;
    fit.df = best_nu;
    fit.log_likelihood = best_ll;
    fit.converged = std::isfinite(best_ll);
    return fit;
}

ColumnDescriptiveStats computeColumnStats(const std::string& name, const std::vector<double>& values) {
    ColumnDescriptiveStats st;
    st.column_name = name;
    st.total_count = values.size();

    std::vector<double> finite;
    finite.reserve(values.size());
    for (double v : values) {
        if (std::isfinite(v)) finite.push_back(v);
    }

    st.valid_count = finite.size();
    st.missing_count = st.total_count - st.valid_count;
    st.missing_ratio = (st.total_count > 0)
                           ? static_cast<double>(st.missing_count) / static_cast<double>(st.total_count)
                           : 0.0;

    if (finite.empty()) return st;

    const size_t n = finite.size();
    const double nd = static_cast<double>(n);

    // First pass: mean
    double sum = 0.0;
    for (double v : finite) sum += v;
    st.mean = sum / nd;

    // Second pass: central moments (two-pass compensated for stability)
    double m2 = 0.0, m3 = 0.0, m4 = 0.0, comp = 0.0;
    for (double v : finite) {
        const double d = v - st.mean;
        comp += d;
        const double d2 = d * d;
        m2 += d2;
        m3 += d2 * d;
        m4 += d2 * d2;
    }
    m2 = std::max(0.0, m2 - (comp * comp) / nd);

    st.variance = (n > 1) ? (m2 / static_cast<double>(n - 1)) : 0.0;
    st.std_dev = std::sqrt(st.variance);
    st.sem = st.std_dev / std::sqrt(nd);

    const double pop_var = m2 / nd;
    if (n >= 3 && pop_var > 1e-24) {
        const double pop_sd = std::sqrt(pop_var);
        st.skewness = (m3 / nd) / (pop_sd * pop_sd * pop_sd);
        st.excess_kurtosis = (m4 / nd) / (pop_var * pop_var) - 3.0;
        st.jarque_bera_stat = (nd / 6.0) * (st.skewness * st.skewness +
                                            0.25 * st.excess_kurtosis * st.excess_kurtosis);
        // Survival function of Chi-square(df=2) is exact: exp(-x / 2). Financial returns fail this on sight.
        st.jarque_bera_pvalue = std::exp(-0.5 * std::max(0.0, st.jarque_bera_stat));
        st.reject_normality_5pct = (st.jarque_bera_pvalue < 0.05);
    } else {
        st.reject_normality_5pct = false;
    }

    // Order statistics & quantiles
    std::vector<double> sorted = finite;
    std::sort(sorted.begin(), sorted.end());
    st.min_val = sorted.front();
    st.max_val = sorted.back();
    st.quantiles.p01 = quantileFromSorted(sorted, 0.01);
    st.quantiles.p05 = quantileFromSorted(sorted, 0.05);
    st.quantiles.p10 = quantileFromSorted(sorted, 0.10);
    st.quantiles.p25 = quantileFromSorted(sorted, 0.25);
    st.quantiles.p50 = quantileFromSorted(sorted, 0.50);
    st.quantiles.p75 = quantileFromSorted(sorted, 0.75);
    st.quantiles.p90 = quantileFromSorted(sorted, 0.90);
    st.quantiles.p95 = quantileFromSorted(sorted, 0.95);
    st.quantiles.p99 = quantileFromSorted(sorted, 0.99);
    st.median = st.quantiles.p50;
    st.iqr = st.quantiles.p75 - st.quantiles.p25;

    // Median Absolute Deviation (MAD)
    std::vector<double> abs_dev(n);
    for (size_t i = 0; i < n; ++i) {
        abs_dev[i] = std::abs(sorted[i] - st.median);
    }
    std::sort(abs_dev.begin(), abs_dev.end());
    st.mad = quantileFromSorted(abs_dev, 0.50);

    // Count observations that violate the Gaussian assumption the risk deck relied on
    const double iqr_lo = st.quantiles.p25 - 1.5 * st.iqr;
    const double iqr_hi = st.quantiles.p75 + 1.5 * st.iqr;
    for (double v : sorted) {
        if (st.iqr > 1e-15 && (v < iqr_lo || v > iqr_hi)) {
            ++st.outlier_count_iqr;
        }
        if (st.mad > 1e-15) {
            const double mad_zscore = 0.67448975 * std::abs(v - st.median) / st.mad;
            if (mad_zscore > 3.5) ++st.outlier_count_mad;
        }
    }

    // Distribution Histogram & Fitted Normal / Student-t Overlays
    const double span = st.max_val - st.min_val;
    if (n >= 4 && span > 1e-12) {
        int bins = 24;
        if (st.iqr > 1e-12) {
            // Freedman-Diaconis rule (clamp in double before int cast to prevent overflow)
            const double fd_width = 2.0 * st.iqr / std::cbrt(nd);
            if (fd_width > 1e-12) {
                bins = static_cast<int>(std::clamp(std::ceil(span / fd_width), 12.0, 50.0));
            }
        } else {
            bins = static_cast<int>(std::clamp(std::ceil(std::log2(nd) + 1.0), 12.0, 50.0));
        }
        bins = std::clamp(bins, 12, 50);

        const double bw = span / static_cast<double>(bins);
        st.distribution.bin_width = bw;
        st.distribution.bin_centers.resize(static_cast<size_t>(bins));
        st.distribution.bin_counts.assign(static_cast<size_t>(bins), 0);
        st.distribution.bin_densities.assign(static_cast<size_t>(bins), 0.0);

        for (int b = 0; b < bins; ++b) {
            st.distribution.bin_centers[static_cast<size_t>(b)] = st.min_val + (static_cast<double>(b) + 0.5) * bw;
        }
        for (double v : sorted) {
            int idx = static_cast<int>(std::floor((v - st.min_val) / bw));
            idx = std::clamp(idx, 0, bins - 1);
            st.distribution.bin_counts[static_cast<size_t>(idx)]++;
        }
        for (int b = 0; b < bins; ++b) {
            st.distribution.bin_densities[static_cast<size_t>(b)] =
                static_cast<double>(st.distribution.bin_counts[static_cast<size_t>(b)]) / (nd * bw);
        }

        // Fit Student-t via MLE
        st.distribution.student_t = fitStudentTMle(finite);

        // Evaluate smooth Normal & Student-t PDF overlays
        constexpr size_t kCurvePts = 200;
        const double x_lo = st.min_val - 0.15 * span;
        const double x_hi = st.max_val + 0.15 * span;
        st.distribution.curve_x.resize(kCurvePts);
        st.distribution.normal_pdf.resize(kCurvePts);
        if (st.distribution.student_t.converged) {
            st.distribution.student_t_pdf.resize(kCurvePts);
        }

        for (size_t i = 0; i < kCurvePts; ++i) {
            const double x = x_lo + (x_hi - x_lo) * static_cast<double>(i) / static_cast<double>(kCurvePts - 1);
            st.distribution.curve_x[i] = x;
            st.distribution.normal_pdf[i] = normalPdf(x, st.mean, st.std_dev);
            if (st.distribution.student_t.converged) {
                st.distribution.student_t_pdf[i] = studentTPdf(
                    x, st.distribution.student_t.mu, st.distribution.student_t.scale, st.distribution.student_t.df);
            }
        }
    }

    return st;
}

DatasetHealthReport computeDatasetHealth(const data::DataTable& table) {
    DatasetHealthReport report;
    report.row_count = table.rowCount();
    report.col_count = table.colCount();
    report.total_cells = report.row_count * report.col_count;

    for (const auto& col : table.columns) {
        if (col.type == data::ColumnType::Numeric) ++report.numeric_cols;
        else if (col.type == data::ColumnType::Date) ++report.date_cols;
        else ++report.text_cols;

        report.missing_cells += col.missingCount();

        if (col.type == data::ColumnType::Numeric) {
            report.numeric_stats.push_back(computeColumnStats(col.name, col.numeric_values));
        }
    }

    if (report.total_cells > 0) {
        report.completeness_pct =
            100.0 * static_cast<double>(report.total_cells - report.missing_cells) /
            static_cast<double>(report.total_cells);
    }

    const int date_idx = table.findDateColumnIndex();
    if (date_idx >= 0) {
        const auto& dcol = table.columns[static_cast<size_t>(date_idx)];
        std::vector<double> valid_ts;
        std::unordered_set<int64_t> seen_ts;
        double prev = -std::numeric_limits<double>::infinity();
        for (double ts : dcol.numeric_values) {
            if (!std::isfinite(ts)) continue;
            const int64_t key = static_cast<int64_t>(std::llround(ts));
            if (!seen_ts.insert(key).second) {
                ++report.duplicate_timestamps;
            }
            if (ts < prev) {
                ++report.non_monotonic_dates;
            }
            prev = ts;
            valid_ts.push_back(ts);
        }
        if (!valid_ts.empty()) {
            auto [min_it, max_it] = std::minmax_element(valid_ts.begin(), valid_ts.end());
            report.date_start = data::formatUtcDate(*min_it);
            report.date_end = data::formatUtcDate(*max_it);
            report.inferred_frequency = inferFrequencyLabel(valid_ts);
        }
    }

    return report;
}

} // namespace fiskal::quant
