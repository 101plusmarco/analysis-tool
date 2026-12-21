#include "data/Transforms.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <map>
#include <numeric>
#include <unordered_map>
#include <unordered_set>

namespace fiskal::data {

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

std::string formatNumericCell(double v, bool is_percent, bool is_currency) {
    if (!std::isfinite(v)) return "";
    char buf[64];
    if (is_percent) {
        std::snprintf(buf, sizeof(buf), "%.2f%%", v * 100.0);
    } else if (is_currency) {
        if (v < 0.0) {
            std::snprintf(buf, sizeof(buf), "-$%.2f", -v);
        } else {
            std::snprintf(buf, sizeof(buf), "$%.2f", v);
        }
    } else {
        std::snprintf(buf, sizeof(buf), "%.6g", v);
    }
    return std::string(buf);
}

void syncRawValuesFromNumeric(Column& col) {
    if (col.compact_storage && col.type != ColumnType::Text) {
        col.raw_values.clear();
        return;
    }
    const size_t n = col.numeric_values.size();
    col.raw_values.resize(n);
    if (col.type == ColumnType::Date) {
        for (size_t i = 0; i < n; ++i) {
            col.raw_values[i] = formatUtcDate(col.numeric_values[i]);
        }
    } else if (col.type == ColumnType::Numeric) {
        for (size_t i = 0; i < n; ++i) {
            col.raw_values[i] = formatNumericCell(
                col.numeric_values[i], col.is_percent_formatted, col.is_currency_formatted);
        }
    }
}

double computeQuantileSorted(const std::vector<double>& sorted, double p) {
    if (sorted.empty() || !std::isfinite(p)) return kNaN;
    if (sorted.size() == 1) return sorted.front();
    const double clamped = std::clamp(p, 0.0, 1.0);
    const double idx = clamped * static_cast<double>(sorted.size() - 1);
    const size_t lo = static_cast<size_t>(std::floor(idx));
    const size_t hi = static_cast<size_t>(std::ceil(idx));
    const double frac = idx - static_cast<double>(lo);
    return sorted[lo] * (1.0 - frac) + sorted[hi] * frac;
}

// Natural cubic spline interpolation over strictly increasing knots (x_k, y_k)
// Solved via O(n) tridiagonal Thomas algorithm.
struct NaturalCubicSpline {
    std::vector<double> x;
    std::vector<double> a; // y
    std::vector<double> b;
    std::vector<double> c;
    std::vector<double> d;

    bool fit(const std::vector<double>& xs, const std::vector<double>& ys) {
        const size_t n = xs.size();
        if (n < 3 || ys.size() != n) return false;
        x = xs;
        a = ys;

        std::vector<double> h(n - 1);
        for (size_t i = 0; i + 1 < n; ++i) {
            h[i] = x[i + 1] - x[i];
            if (h[i] <= 0.0) return false;
        }

        std::vector<double> alpha(n, 0.0);
        for (size_t i = 1; i + 1 < n; ++i) {
            alpha[i] = (3.0 / h[i]) * (a[i + 1] - a[i]) - (3.0 / h[i - 1]) * (a[i] - a[i - 1]);
        }

        std::vector<double> l(n, 1.0);
        std::vector<double> mu(n, 0.0);
        std::vector<double> z(n, 0.0);

        for (size_t i = 1; i + 1 < n; ++i) {
            l[i] = 2.0 * (x[i + 1] - x[i - 1]) - h[i - 1] * mu[i - 1];
            if (std::abs(l[i]) < 1e-15) return false;
            mu[i] = h[i] / l[i];
            z[i] = (alpha[i] - h[i - 1] * z[i - 1]) / l[i];
        }

        c.assign(n, 0.0);
        b.assign(n - 1, 0.0);
        d.assign(n - 1, 0.0);

        for (size_t j = n - 1; j-- > 0;) {
            c[j] = z[j] - mu[j] * c[j + 1];
            b[j] = (a[j + 1] - a[j]) / h[j] - h[j] * (c[j + 1] + 2.0 * c[j]) / 3.0;
            d[j] = (c[j + 1] - c[j]) / (3.0 * h[j]);
        }
        return true;
    }

    double eval(double qx) const noexcept {
        if (x.size() < 2) return kNaN;
        if (qx <= x.front()) return a.front();
        if (qx >= x.back()) return a.back();
        auto it = std::upper_bound(x.begin(), x.end(), qx);
        size_t i = static_cast<size_t>(std::distance(x.begin(), it)) - 1;
        if (i >= b.size()) i = b.size() - 1;
        const double dx = qx - x[i];
        return a[i] + b[i] * dx + c[i] * dx * dx + d[i] * dx * dx * dx;
    }
};

struct BucketKey {
    int64_t id = 0;
    double rep_timestamp = 0.0;
};

BucketKey computeResampleBucket(double unix_seconds, ResampleFrequency freq) {
    const int64_t days = static_cast<int64_t>(std::floor(unix_seconds / 86400.0));
    int y = 1970;
    unsigned m = 1, d = 1;
    civilFromDays(days, y, m, d);

    switch (freq) {
        case ResampleFrequency::Daily:
            return {days, static_cast<double>(days) * 86400.0};
        case ResampleFrequency::Weekly: {
            // Align weeks to Sunday-ending buckets (1970-01-01 was Thursday = 4)
            const int dow = static_cast<int>(((days + 4) % 7 + 7) % 7); // 0=Sun..6=Sat
            const int64_t week_end_days = days + ((dow == 0) ? 0 : (7 - dow));
            return {week_end_days, static_cast<double>(week_end_days) * 86400.0};
        }
        case ResampleFrequency::Monthly: {
            static constexpr int kDaysInMonth[12] = {31,28,31,30,31,30,31,31,30,31,30,31};
            unsigned last_d = static_cast<unsigned>(kDaysInMonth[m - 1]);
            if (m == 2 && (y % 4 == 0 && (y % 100 != 0 || y % 400 == 0))) last_d = 29;
            return {static_cast<int64_t>(y) * 12 + static_cast<int64_t>(m),
                    makeUtcTimestamp(y, m, last_d)};
        }
        case ResampleFrequency::Quarterly: {
            const unsigned q = (m - 1) / 3; // 0..3
            static constexpr unsigned kQMonth[4] = {3, 6, 9, 12};
            static constexpr unsigned kQDay[4] = {31, 30, 30, 31};
            return {static_cast<int64_t>(y) * 4 + static_cast<int64_t>(q),
                    makeUtcTimestamp(y, kQMonth[q], kQDay[q])};
        }
        case ResampleFrequency::Annual:
            return {static_cast<int64_t>(y), makeUtcTimestamp(y, 12, 31)};
        case ResampleFrequency::None:
        default:
            return {days, unix_seconds};
    }
}

int64_t normalizeJoinKey(double unix_seconds, bool intraday) {
    if (intraday) {
        return static_cast<int64_t>(std::llround(unix_seconds));
    }
    return static_cast<int64_t>(std::floor(unix_seconds / 86400.0));
}

bool hasIntradayTimestamps(const Column& date_col) {
    for (double ts : date_col.numeric_values) {
        if (!std::isfinite(ts)) continue;
        const int64_t sec = static_cast<int64_t>(std::llround(ts));
        if (((sec % 86400) + 86400) % 86400 != 0) return true;
    }
    return false;
}

} // namespace

DataTable joinTablesOnDate(const DataTable& left,
                           const DataTable& right,
                           JoinType join_type,
                           std::string& error_out) {
    error_out.clear();
    const int left_date_idx = left.findDateColumnIndex();
    const int right_date_idx = right.findDateColumnIndex();
    if (left_date_idx < 0 || right_date_idx < 0) {
        error_out = "Both tables must contain a valid Date column to join.";
        return {};
    }

    const Column& ldate = left.columns[static_cast<size_t>(left_date_idx)];
    const Column& rdate = right.columns[static_cast<size_t>(right_date_idx)];
    const bool intraday = hasIntradayTimestamps(ldate) || hasIntradayTimestamps(rdate);

    std::map<int64_t, std::pair<double, int>> left_map;
    for (size_t r = 0; r < left.rowCount(); ++r) {
        const double ts = ldate.numeric_values[r];
        if (!std::isfinite(ts)) continue;
        const int64_t key = normalizeJoinKey(ts, intraday);
        left_map[key] = {ts, static_cast<int>(r)};
    }

    std::map<int64_t, std::pair<double, int>> right_map;
    for (size_t r = 0; r < right.rowCount(); ++r) {
        const double ts = rdate.numeric_values[r];
        if (!std::isfinite(ts)) continue;
        const int64_t key = normalizeJoinKey(ts, intraday);
        right_map[key] = {ts, static_cast<int>(r)};
    }

    struct JoinedRow {
        double ts = kNaN;
        int left_row = -1;
        int right_row = -1;
    };
    std::vector<JoinedRow> joined_rows;

    if (join_type == JoinType::Inner) {
        for (const auto& [k, lv] : left_map) {
            auto it = right_map.find(k);
            if (it != right_map.end()) {
                joined_rows.push_back({lv.first, lv.second, it->second.second});
            }
        }
    } else {
        std::map<int64_t, JoinedRow> all_keys;
        for (const auto& [k, lv] : left_map) {
            all_keys[k] = {lv.first, lv.second, -1};
        }
        for (const auto& [k, rv] : right_map) {
            auto it = all_keys.find(k);
            if (it != all_keys.end()) {
                it->second.right_row = rv.second;
            } else {
                all_keys[k] = {rv.first, -1, rv.second};
            }
        }
        joined_rows.reserve(all_keys.size());
        for (const auto& [_, jr] : all_keys) {
            joined_rows.push_back(jr);
        }
    }

    if (joined_rows.empty()) {
        error_out = "Join produced zero matching timestamps.";
        return {};
    }

    DataTable out;
    out.name = left.name + "_" + (join_type == JoinType::Inner ? "inner_" : "outer_") + right.name;
    std::unordered_set<std::string> used_names;

    // Date column first
    Column merged_date;
    merged_date.name = ldate.name;
    merged_date.type = ColumnType::Date;
    merged_date.role = ColumnRole::DateX;
    merged_date.numeric_values.resize(joined_rows.size());
    merged_date.raw_values.resize(joined_rows.size());
    for (size_t i = 0; i < joined_rows.size(); ++i) {
        merged_date.numeric_values[i] = joined_rows[i].ts;
        merged_date.raw_values[i] = intraday ? formatUtcDateTime(joined_rows[i].ts)
                                             : formatUtcDate(joined_rows[i].ts);
    }
    used_names.insert(merged_date.name);
    out.columns.push_back(std::move(merged_date));

    auto copyTableCols = [&](const DataTable& src, int skip_col, bool is_right) {
        for (size_t c = 0; c < src.columns.size(); ++c) {
            if (static_cast<int>(c) == skip_col) continue;
            const Column& sc = src.columns[c];
            Column dst;
            dst.name = sc.name;
            if (used_names.contains(dst.name)) {
                std::string base = src.name + "_" + sc.name;
                dst.name = base;
                int suffix = 2;
                while (used_names.contains(dst.name)) {
                    dst.name = base + "_" + std::to_string(suffix++);
                }
            }
            used_names.insert(dst.name);
            dst.type = sc.type;
            dst.role = is_right && sc.role == ColumnRole::Target ? ColumnRole::Feature : sc.role;
            dst.is_percent_formatted = sc.is_percent_formatted;
            dst.is_currency_formatted = sc.is_currency_formatted;
            dst.compact_storage = sc.compact_storage;
            dst.numeric_values.assign(joined_rows.size(), kNaN);
            if (!dst.compact_storage || dst.type == ColumnType::Text) {
                dst.raw_values.resize(joined_rows.size());
            }

            for (size_t i = 0; i < joined_rows.size(); ++i) {
                const int src_row = is_right ? joined_rows[i].right_row : joined_rows[i].left_row;
                if (src_row >= 0 && static_cast<size_t>(src_row) < sc.size()) {
                    dst.numeric_values[i] = sc.numeric_values[static_cast<size_t>(src_row)];
                    if (!dst.raw_values.empty()) {
                        dst.raw_values[i] = sc.displayValue(static_cast<size_t>(src_row));
                    }
                }
            }
            out.columns.push_back(std::move(dst));
        }
    };

    copyTableCols(left, left_date_idx, false);
    copyTableCols(right, right_date_idx, true);
    out.assignDefaultRoles();
    return out;
}

DataTable applyImputation(const DataTable& input, ImputationMethod method) {
    if (method == ImputationMethod::None || input.empty()) {
        return input;
    }

    if (method == ImputationMethod::Drop) {
        const size_t n = input.rowCount();
        std::vector<size_t> keep_rows;
        keep_rows.reserve(n);

        for (size_t r = 0; r < n; ++r) {
            bool ok = true;
            for (const auto& col : input.columns) {
                if (col.role == ColumnRole::None) continue;
                if (col.type == ColumnType::Numeric || col.type == ColumnType::Date) {
                    if (!std::isfinite(col.numeric_values[r])) {
                        ok = false;
                        break;
                    }
                }
            }
            if (ok) keep_rows.push_back(r);
        }

        DataTable out;
        out.name = input.name;
        out.columns.reserve(input.columns.size());
        for (const auto& src : input.columns) {
            Column dst;
            dst.name = src.name;
            dst.type = src.type;
            dst.role = src.role;
            dst.is_percent_formatted = src.is_percent_formatted;
            dst.is_currency_formatted = src.is_currency_formatted;
            dst.compact_storage = src.compact_storage;
            dst.numeric_values.reserve(keep_rows.size());
            const bool keep_raw = !src.compact_storage || src.type == ColumnType::Text;
            if (keep_raw) dst.raw_values.reserve(keep_rows.size());
            for (size_t r : keep_rows) {
                dst.numeric_values.push_back(src.numeric_values[r]);
                if (keep_raw) dst.raw_values.push_back(src.displayValue(r));
            }
            out.columns.push_back(std::move(dst));
        }
        return out;
    }

    DataTable out = input;
    const size_t n = out.rowCount();
    const int date_idx = out.findDateColumnIndex();

    // Build monotonic x-axis coordinate for interpolation (Date if valid & strictly increasing, else index)
    std::vector<double> x_coord(n);
    bool use_date_x = (date_idx >= 0);
    if (use_date_x) {
        const auto& dvals = out.columns[static_cast<size_t>(date_idx)].numeric_values;
        for (size_t i = 0; i < n; ++i) {
            if (!std::isfinite(dvals[i]) || (i > 0 && dvals[i] <= dvals[i - 1])) {
                use_date_x = false;
                break;
            }
            x_coord[i] = dvals[i];
        }
    }
    if (!use_date_x) {
        for (size_t i = 0; i < n; ++i) {
            x_coord[i] = static_cast<double>(i);
        }
    }

    for (auto& col : out.columns) {
        if (col.type != ColumnType::Numeric) continue;
        auto& vals = col.numeric_values;

        if (method == ImputationMethod::ForwardFill) {
            // Carry last observation forward: the classic way to make private funds look low-volatility
            double last_valid = kNaN;
            for (size_t i = 0; i < n; ++i) {
                if (std::isfinite(vals[i])) {
                    last_valid = vals[i];
                } else if (std::isfinite(last_valid)) {
                    vals[i] = last_valid;
                }
            }
        } else if (method == ImputationMethod::Linear) {
            std::vector<size_t> obs;
            for (size_t i = 0; i < n; ++i) {
                if (std::isfinite(vals[i])) obs.push_back(i);
            }
            if (obs.size() >= 2) {
                for (size_t k = 0; k + 1 < obs.size(); ++k) {
                    const size_t i0 = obs[k];
                    const size_t i1 = obs[k + 1];
                    if (i1 <= i0 + 1) continue;
                    const double x0 = x_coord[i0];
                    const double x1 = x_coord[i1];
                    const double dx = x1 - x0;
                    for (size_t j = i0 + 1; j < i1; ++j) {
                        const double t = (dx > 0.0) ? (x_coord[j] - x0) / dx
                                                    : static_cast<double>(j - i0) / static_cast<double>(i1 - i0);
                        vals[j] = vals[i0] * (1.0 - t) + vals[i1] * t;
                    }
                }
            }
        } else if (method == ImputationMethod::CubicSpline) {
            std::vector<double> knot_x;
            std::vector<double> knot_y;
            std::vector<size_t> obs;
            for (size_t i = 0; i < n; ++i) {
                if (std::isfinite(vals[i])) {
                    knot_x.push_back(x_coord[i]);
                    knot_y.push_back(vals[i]);
                    obs.push_back(i);
                }
            }
            NaturalCubicSpline spline;
            if (spline.fit(knot_x, knot_y)) {
                const size_t first_obs = obs.front();
                const size_t last_obs = obs.back();
                for (size_t i = first_obs; i <= last_obs; ++i) {
                    if (!std::isfinite(vals[i])) {
                        vals[i] = spline.eval(x_coord[i]);
                    }
                }
            } else if (obs.size() >= 2) {
                // Fallback to linear interpolation when fewer than 3 knots exist
                for (size_t k = 0; k + 1 < obs.size(); ++k) {
                    const size_t i0 = obs[k];
                    const size_t i1 = obs[k + 1];
                    for (size_t j = i0 + 1; j < i1; ++j) {
                        const double t = (x_coord[j] - x_coord[i0]) / (x_coord[i1] - x_coord[i0]);
                        vals[j] = vals[i0] * (1.0 - t) + vals[i1] * t;
                    }
                }
            }
        }

        syncRawValuesFromNumeric(col);
    }

    return out;
}

DataTable applyResampling(const DataTable& input, ResampleFrequency freq, ResampleAggregation agg) {
    if (freq == ResampleFrequency::None || input.empty()) {
        return input;
    }

    const int date_idx = input.findDateColumnIndex();
    if (date_idx < 0) {
        return input;
    }

    const Column& date_col = input.columns[static_cast<size_t>(date_idx)];
    const size_t n = input.rowCount();

    struct BucketData {
        double rep_ts = 0.0;
        std::vector<size_t> row_indices;
    };
    std::map<int64_t, BucketData> buckets;

    for (size_t r = 0; r < n; ++r) {
        const double ts = date_col.numeric_values[r];
        if (!std::isfinite(ts)) continue;
        const BucketKey bk = computeResampleBucket(ts, freq);
        auto& bucket = buckets[bk.id];
        bucket.rep_ts = bk.rep_timestamp;
        bucket.row_indices.push_back(r);
    }

    if (buckets.empty()) return input;

    for (auto& [_, bucket] : buckets) {
        std::stable_sort(bucket.row_indices.begin(), bucket.row_indices.end(),
                         [&](size_t a, size_t b) {
                             return date_col.numeric_values[a] < date_col.numeric_values[b];
                         });
    }

    DataTable out;
    out.name = input.name;
    out.columns.resize(input.columns.size());

    const size_t out_rows = buckets.size();
    for (size_t c = 0; c < input.columns.size(); ++c) {
        out.columns[c].name = input.columns[c].name;
        out.columns[c].type = input.columns[c].type;
        out.columns[c].role = input.columns[c].role;
        out.columns[c].is_percent_formatted = input.columns[c].is_percent_formatted;
        out.columns[c].is_currency_formatted = input.columns[c].is_currency_formatted;
        out.columns[c].numeric_values.assign(out_rows, kNaN);
        out.columns[c].raw_values.resize(out_rows);
    }

    size_t out_r = 0;
    for (const auto& [_, bucket] : buckets) {
        out.columns[static_cast<size_t>(date_idx)].numeric_values[out_r] = bucket.rep_ts;
        out.columns[static_cast<size_t>(date_idx)].raw_values[out_r] = formatUtcDate(bucket.rep_ts);

        for (size_t c = 0; c < input.columns.size(); ++c) {
            if (static_cast<int>(c) == date_idx) continue;
            const Column& src = input.columns[c];
            Column& dst = out.columns[c];

            if (src.type == ColumnType::Numeric) {
                double sum = 0.0;
                double first_val = kNaN;
                double last_val = kNaN;
                size_t count = 0;
                for (size_t r : bucket.row_indices) {
                    const double v = src.numeric_values[r];
                    if (!std::isfinite(v)) continue;
                    if (count == 0) first_val = v;
                    last_val = v;
                    sum += v;
                    ++count;
                }
                if (count > 0) {
                    double val = last_val;
                    if (agg == ResampleAggregation::Mean) val = sum / static_cast<double>(count);
                    else if (agg == ResampleAggregation::Sum) val = sum;
                    else if (agg == ResampleAggregation::First) val = first_val;
                    dst.numeric_values[out_r] = val;
                    dst.raw_values[out_r] = formatNumericCell(val, dst.is_percent_formatted, dst.is_currency_formatted);
                }
            } else {
                // Keep last non-empty value for text or auxiliary date columns
                for (auto it = bucket.row_indices.rbegin(); it != bucket.row_indices.rend(); ++it) {
                    const std::string val_str = src.displayValue(*it);
                    if (!val_str.empty()) {
                        dst.raw_values[out_r] = val_str;
                        dst.numeric_values[out_r] = src.numeric_values[*it];
                        break;
                    }
                }
            }
        }
        ++out_r;
    }

    return out;
}

DataTable applyWinsorization(const DataTable& input, double tail_fraction) {
    // Clip both tails so extreme prints stop dominating sample moments (econometrics calls it robustness; risk desks call it denial)
    if (input.empty() || !std::isfinite(tail_fraction) || tail_fraction <= 0.0) return input;
    const double p_low = std::clamp(tail_fraction, 0.0, 0.25);
    const double p_high = 1.0 - p_low;

    DataTable out = input;
    for (auto& col : out.columns) {
        if (col.type != ColumnType::Numeric) continue;
        std::vector<double> valid;
        valid.reserve(col.numeric_values.size());
        for (double v : col.numeric_values) {
            if (std::isfinite(v)) valid.push_back(v);
        }
        if (valid.size() < 4) continue;
        std::sort(valid.begin(), valid.end());

        const double lo = computeQuantileSorted(valid, p_low);
        const double hi = computeQuantileSorted(valid, p_high);
        for (double& v : col.numeric_values) {
            if (std::isfinite(v)) {
                v = std::clamp(v, lo, hi);
            }
        }
        syncRawValuesFromNumeric(col);
    }
    return out;
}

double estimateBoxCoxLambda(const std::vector<double>& values) {
    std::vector<double> pos;
    pos.reserve(values.size());
    double sum_log = 0.0;
    for (double v : values) {
        if (std::isfinite(v) && v > 0.0) {
            pos.push_back(v);
            sum_log += std::log(v);
        }
    }
    const size_t n = pos.size();
    if (n < 3) return 1.0;

    const auto [min_it, max_it] = std::minmax_element(pos.begin(), pos.end());
    if (*max_it - *min_it <= 1e-12) return 1.0;

    auto profileLogLik = [&](double lam) {
        std::vector<double> y(n);
        double mean = 0.0;
        for (size_t i = 0; i < n; ++i) {
            y[i] = (std::abs(lam) < 1e-6) ? std::log(pos[i])
                                          : (std::pow(pos[i], lam) - 1.0) / lam;
            if (!std::isfinite(y[i])) return -std::numeric_limits<double>::infinity();
            mean += y[i];
        }
        mean /= static_cast<double>(n);
        if (!std::isfinite(mean)) return -std::numeric_limits<double>::infinity();
        double sse = 0.0;
        for (double v : y) {
            const double d = v - mean;
            sse += d * d;
        }
        if (!std::isfinite(sse)) return -std::numeric_limits<double>::infinity();
        const double var = std::max(sse / static_cast<double>(n), 1e-18);
        const double ll = -0.5 * static_cast<double>(n) * std::log(var) + (lam - 1.0) * sum_log;
        return std::isfinite(ll) ? ll : -std::numeric_limits<double>::infinity();
    };

    // Coarse grid over [-2, 2] plus golden-section refinement to coax skewed series into looking vaguely normal
    double best_lam = 1.0;
    double best_ll = -std::numeric_limits<double>::infinity();
    for (int k = -40; k <= 40; ++k) {
        const double lam = static_cast<double>(k) * 0.05;
        const double ll = profileLogLik(lam);
        if (ll > best_ll) {
            best_ll = ll;
            best_lam = lam;
        }
    }

    double a = std::max(-2.0, best_lam - 0.1);
    double b = std::min(2.0, best_lam + 0.1);
    constexpr double kInvPhi = 0.6180339887498949;
    double c = b - kInvPhi * (b - a);
    double d = a + kInvPhi * (b - a);
    double fc = profileLogLik(c);
    double fd = profileLogLik(d);
    for (int iter = 0; iter < 30; ++iter) {
        if (fc > fd) {
            b = d;
            d = c;
            fd = fc;
            c = b - kInvPhi * (b - a);
            fc = profileLogLik(c);
        } else {
            a = c;
            c = d;
            fc = fd;
            d = a + kInvPhi * (b - a);
            fd = profileLogLik(d);
        }
    }
    return 0.5 * (a + b);
}

DataTable applySeriesTransform(const DataTable& input,
                               SeriesTransform transform,
                               double box_cox_lambda,
                               bool auto_lambda,
                               double* fitted_lambda_out) {
    if (transform == SeriesTransform::RawLevel || input.empty()) {
        return input;
    }

    DataTable out = input;
    const size_t n = out.rowCount();
    const int target_idx = out.findTargetColumnIndex();

    for (size_t c = 0; c < out.columns.size(); ++c) {
        auto& col = out.columns[c];
        if (col.type != ColumnType::Numeric) continue;

        const std::vector<double> src = col.numeric_values;
        std::vector<double> dst(n, kNaN);

        if (transform == SeriesTransform::SimpleReturn) {
            col.is_percent_formatted = true;
            col.is_currency_formatted = false;
            for (size_t i = 1; i < n; ++i) {
                if (std::isfinite(src[i]) && std::isfinite(src[i - 1]) && std::abs(src[i - 1]) > 1e-15) {
                    dst[i] = (src[i] - src[i - 1]) / src[i - 1];
                }
            }
        } else if (transform == SeriesTransform::LogReturn) {
            col.is_percent_formatted = true;
            col.is_currency_formatted = false;
            for (size_t i = 1; i < n; ++i) {
                if (std::isfinite(src[i]) && std::isfinite(src[i - 1]) && src[i] > 0.0 && src[i - 1] > 0.0) {
                    dst[i] = std::log(src[i] / src[i - 1]);
                }
            }
        } else if (transform == SeriesTransform::FirstDifference) {
            for (size_t i = 1; i < n; ++i) {
                if (std::isfinite(src[i]) && std::isfinite(src[i - 1])) {
                    dst[i] = src[i] - src[i - 1];
                }
            }
        } else if (transform == SeriesTransform::BoxCox) {
            col.is_percent_formatted = false;
            col.is_currency_formatted = false;
            double lam = box_cox_lambda;
            if (auto_lambda) {
                lam = estimateBoxCoxLambda(src);
            }
            if (fitted_lambda_out && static_cast<int>(c) == target_idx) {
                *fitted_lambda_out = lam;
            }
            for (size_t i = 0; i < n; ++i) {
                if (std::isfinite(src[i]) && src[i] > 0.0) {
                    dst[i] = (std::abs(lam) < 1e-6) ? std::log(src[i])
                                                    : (std::pow(src[i], lam) - 1.0) / lam;
                }
            }
        }

        col.numeric_values = std::move(dst);
        syncRawValuesFromNumeric(col);
    }

    return out;
}

DataTable applyTransformPipeline(const DataTable& input,
                                 const TransformPipelineConfig& cfg,
                                 double* fitted_boxcox_lambda) {
    DataTable working = input;
    working = applyResampling(working, cfg.resample, cfg.aggregation);
    working = applyImputation(working, cfg.imputation);
    if (cfg.enable_winsorize) {
        working = applyWinsorization(working, cfg.winsorize_tail);
    }
    working = applySeriesTransform(working, cfg.series_transform, cfg.box_cox_lambda,
                                   cfg.auto_box_cox_lambda, fitted_boxcox_lambda);
    return working;
}

const char* imputationLabel(ImputationMethod m) noexcept {
    switch (m) {
        case ImputationMethod::None:        return "None (Keep Missing)";
        case ImputationMethod::Drop:        return "Drop Missing Rows";
        case ImputationMethod::ForwardFill: return "Forward Fill (LOCF)";
        case ImputationMethod::Linear:      return "Linear Interpolation";
        case ImputationMethod::CubicSpline: return "Natural Cubic Spline";
    }
    return "None";
}

const char* resampleFreqLabel(ResampleFrequency f) noexcept {
    switch (f) {
        case ResampleFrequency::None:      return "Native Frequency";
        case ResampleFrequency::Daily:     return "Daily";
        case ResampleFrequency::Weekly:    return "Weekly";
        case ResampleFrequency::Monthly:   return "Monthly";
        case ResampleFrequency::Quarterly: return "Quarterly";
        case ResampleFrequency::Annual:    return "Annual";
    }
    return "Native";
}

const char* resampleAggLabel(ResampleAggregation a) noexcept {
    switch (a) {
        case ResampleAggregation::Last:  return "Last (Close)";
        case ResampleAggregation::Mean:  return "Mean (Average)";
        case ResampleAggregation::Sum:   return "Sum (Flow)";
        case ResampleAggregation::First: return "First (Open)";
    }
    return "Last";
}

const char* seriesTransformLabel(SeriesTransform t) noexcept {
    switch (t) {
        case SeriesTransform::RawLevel:        return "Raw Level";
        case SeriesTransform::SimpleReturn:    return "Simple Return";
        case SeriesTransform::LogReturn:       return "Log Return";
        case SeriesTransform::FirstDifference: return "First Difference (d=1)";
        case SeriesTransform::BoxCox:          return "Box-Cox Power";
    }
    return "Raw Level";
}

DataTable collapseGroupBy(const DataTable& input,
                          const std::string& group_col_name,
                          CollapseStat stat,
                          std::string& error_out) {
    DataTable out;
    if (input.empty()) {
        error_out = "Input table is empty.";
        return out;
    }
    const int g_idx = input.findColumnIndex(group_col_name);
    if (g_idx < 0) {
        error_out = "Group column not found: " + group_col_name;
        return out;
    }

    const size_t nrows = input.rowCount();
    const auto& gcol = input.columns[static_cast<size_t>(g_idx)];
    std::vector<std::string> group_keys;
    std::unordered_map<std::string, std::vector<size_t>> buckets;
    for (size_t r = 0; r < nrows; ++r) {
        const std::string key = gcol.displayValue(r);
        if (key.empty()) continue;
        if (buckets.find(key) == buckets.end()) group_keys.push_back(key);
        buckets[key].push_back(r);
    }
    if (group_keys.empty()) {
        error_out = "No non-empty group keys found.";
        return out;
    }

    out.name = input.name + "_collapsed";
    Column grp_out;
    grp_out.name = gcol.name;
    grp_out.type = ColumnType::Text;
    grp_out.numeric_values.assign(group_keys.size(), kNaN);
    grp_out.raw_values = group_keys;
    out.columns.push_back(std::move(grp_out));

    Column cnt_out;
    cnt_out.name = "N_Obs";
    cnt_out.type = ColumnType::Numeric;
    cnt_out.numeric_values.resize(group_keys.size(), 0.0);
    cnt_out.raw_values.resize(group_keys.size());
    for (size_t gi = 0; gi < group_keys.size(); ++gi) {
        const double cnt = static_cast<double>(buckets[group_keys[gi]].size());
        cnt_out.numeric_values[gi] = cnt;
        cnt_out.raw_values[gi] = std::to_string(buckets[group_keys[gi]].size());
    }
    out.columns.push_back(std::move(cnt_out));

    for (size_t c = 0; c < input.columns.size(); ++c) {
        if (static_cast<int>(c) == g_idx || input.columns[c].type != ColumnType::Numeric) continue;
        const auto& sc = input.columns[c];
        Column dc;
        dc.name = sc.name;
        dc.type = ColumnType::Numeric;
        dc.is_percent_formatted = sc.is_percent_formatted;
        dc.is_currency_formatted = sc.is_currency_formatted;
        dc.numeric_values.assign(group_keys.size(), kNaN);
        dc.raw_values.resize(group_keys.size());

        std::vector<double> vals;
        for (size_t gi = 0; gi < group_keys.size(); ++gi) {
            vals.clear();
            for (size_t r : buckets[group_keys[gi]]) {
                const double v = sc.numeric_values[r];
                if (std::isfinite(v)) vals.push_back(v);
            }
            if (vals.empty()) continue;
            double agg_v = kNaN;
            if (stat == CollapseStat::Count) {
                agg_v = static_cast<double>(vals.size());
            } else if (stat == CollapseStat::Sum || stat == CollapseStat::Mean) {
                double s = 0.0;
                for (double v : vals) s += v;
                agg_v = (stat == CollapseStat::Sum) ? s : (s / static_cast<double>(vals.size()));
            } else if (stat == CollapseStat::Min) {
                agg_v = *std::min_element(vals.begin(), vals.end());
            } else if (stat == CollapseStat::Max) {
                agg_v = *std::max_element(vals.begin(), vals.end());
            } else if (stat == CollapseStat::Median) {
                std::sort(vals.begin(), vals.end());
                agg_v = computeQuantileSorted(vals, 0.5);
            }
            dc.numeric_values[gi] = agg_v;
            dc.raw_values[gi] = formatNumericCell(agg_v, dc.is_percent_formatted, dc.is_currency_formatted);
        }
        out.columns.push_back(std::move(dc));
    }

    out.assignDefaultRoles();
    return out;
}

DataTable addPanelLagOrDiff(const DataTable& input,
                            const std::string& entity_col_name,
                            const std::string& time_col_name,
                            const std::string& value_col_name,
                            int lag_k,
                            bool compute_diff,
                            std::string& error_out) {
    if (input.empty() || lag_k < 1) {
        error_out = "Invalid table or lag order (must be >= 1).";
        return {};
    }
    const int e_idx = input.findColumnIndex(entity_col_name);
    const int t_idx = input.findColumnIndex(time_col_name);
    const int v_idx = input.findColumnIndex(value_col_name);
    if (e_idx < 0 || t_idx < 0 || v_idx < 0) {
        error_out = "Entity, time, or value column not found.";
        return {};
    }

    DataTable out = input;
    const size_t nrows = out.rowCount();
    const auto& ecol = out.columns[static_cast<size_t>(e_idx)];
    const auto& tcol = out.columns[static_cast<size_t>(t_idx)];
    const auto& vcol = out.columns[static_cast<size_t>(v_idx)];

    std::unordered_map<std::string, std::vector<size_t>> by_entity;
    for (size_t r = 0; r < nrows; ++r) {
        by_entity[ecol.displayValue(r)].push_back(r);
    }

    Column derived;
    derived.name = (compute_diff ? ("D" + std::to_string(lag_k) + "_") : ("L" + std::to_string(lag_k) + "_")) + vcol.name;
    derived.type = ColumnType::Numeric;
    derived.role = ColumnRole::Feature;
    derived.compact_storage = vcol.compact_storage;
    derived.numeric_values.assign(nrows, kNaN);

    for (auto& [ekey, rows] : by_entity) {
        std::stable_sort(rows.begin(), rows.end(), [&](size_t a, size_t b) {
            const double ta = (a < tcol.numeric_values.size()) ? tcol.numeric_values[a] : kNaN;
            const double tb = (b < tcol.numeric_values.size()) ? tcol.numeric_values[b] : kNaN;
            if (std::isfinite(ta) && std::isfinite(tb)) return ta < tb;
            return tcol.displayValue(a) < tcol.displayValue(b);
        });
        for (size_t i = static_cast<size_t>(lag_k); i < rows.size(); ++i) {
            const double cur = vcol.numeric_values[rows[i]];
            const double prv = vcol.numeric_values[rows[i - static_cast<size_t>(lag_k)]];
            if (std::isfinite(cur) && std::isfinite(prv)) {
                derived.numeric_values[rows[i]] = compute_diff ? (cur - prv) : prv;
            }
        }
    }
    syncRawValuesFromNumeric(derived);
    out.columns.push_back(std::move(derived));
    return out;
}

DataTable reshapeWideToLong(const DataTable& input,
                            const std::string& id_col_name,
                            const std::vector<std::string>& value_col_names,
                            const std::string& variable_col_name,
                            const std::string& value_out_name,
                            std::string& error_out) {
    DataTable out;
    if (input.empty() || value_col_names.empty()) {
        error_out = "Empty table or value column list for reshape.";
        return out;
    }
    const int id_idx = input.findColumnIndex(id_col_name);
    if (id_idx < 0) {
        error_out = "ID column not found: " + id_col_name;
        return out;
    }
    std::vector<int> v_indices;
    for (const auto& vn : value_col_names) {
        const int idx = input.findColumnIndex(vn);
        if (idx >= 0) v_indices.push_back(idx);
    }
    if (v_indices.empty()) {
        error_out = "No valid value columns found for reshape.";
        return out;
    }

    const size_t nrows = input.rowCount();
    const size_t out_n = nrows * v_indices.size();
    const auto& id_src = input.columns[static_cast<size_t>(id_idx)];

    Column c_id;
    c_id.name = id_src.name;
    c_id.type = id_src.type;
    c_id.numeric_values.reserve(out_n);
    c_id.raw_values.reserve(out_n);

    Column c_var;
    c_var.name = variable_col_name.empty() ? "Variable" : variable_col_name;
    c_var.type = ColumnType::Text;
    c_var.numeric_values.assign(out_n, kNaN);
    c_var.raw_values.reserve(out_n);

    Column c_val;
    c_val.name = value_out_name.empty() ? "Value" : value_out_name;
    c_val.type = ColumnType::Numeric;
    c_val.numeric_values.reserve(out_n);
    c_val.raw_values.reserve(out_n);

    for (size_t r = 0; r < nrows; ++r) {
        for (int vi : v_indices) {
            const auto& vc = input.columns[static_cast<size_t>(vi)];
            c_id.numeric_values.push_back(id_src.numeric_values[r]);
            c_id.raw_values.push_back(id_src.displayValue(r));
            c_var.raw_values.push_back(vc.name);
            const double v = vc.numeric_values[r];
            c_val.numeric_values.push_back(v);
            c_val.raw_values.push_back(vc.displayValue(r));
        }
    }

    out.name = input.name + "_long";
    out.columns.push_back(std::move(c_id));
    out.columns.push_back(std::move(c_var));
    out.columns.push_back(std::move(c_val));
    out.assignDefaultRoles();
    return out;
}

} // namespace fiskal::data
