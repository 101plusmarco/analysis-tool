#include "data/Dataset.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace fiskal::data {

namespace {

constexpr double kSecondsPerDay = 86400.0;

bool isValidYmd(int y, int m, int d) noexcept {
    if (y < 1800 || y > 2200 || m < 1 || m > 12 || d < 1) {
        return false;
    }
    static constexpr std::array<int, 12> kDaysInMonth = {
        31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31
    };
    int max_day = kDaysInMonth[static_cast<size_t>(m - 1)];
    const bool leap = (y % 4 == 0 && (y % 100 != 0 || y % 400 == 0));
    if (m == 2 && leap) {
        max_day = 29;
    }
    return d <= max_day;
}

int parseMonthName(std::string_view s) noexcept {
    if (s.size() < 3) return 0;
    const std::string lower = toLowerAscii(s);
    static constexpr std::array<std::string_view, 12> kShort = {
        "jan", "feb", "mar", "apr", "may", "jun",
        "jul", "aug", "sep", "oct", "nov", "dec"
    };
    static constexpr std::array<std::string_view, 12> kFull = {
        "january", "february", "march", "april", "may", "june",
        "july", "august", "september", "october", "november", "december"
    };
    for (size_t i = 0; i < 12; ++i) {
        if (lower == kShort[i] || lower == kFull[i]) return static_cast<int>(i + 1);
    }
    if (lower == "sept") return 9;
    return 0;
}

bool parseIntRange(std::string_view s, int& out) noexcept {
    if (s.empty()) return false;
    int value = 0;
    const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), value);
    if (ec != std::errc{} || ptr != s.data() + s.size()) return false;
    out = value;
    return true;
}

bool headerLooksLikeDate(std::string_view name) {
    const std::string lower = toLowerAscii(name);
    return lower.find("date") != std::string::npos ||
           lower.find("time") != std::string::npos ||
           lower.find("period") != std::string::npos ||
           lower.find("quarter") != std::string::npos ||
           lower == "month" || lower == "year" || lower == "dt" || lower == "timestamp";
}

bool headerLooksLikeStatementItem(std::string_view name) {
    const std::string lower = toLowerAscii(name);
    return lower.find("revenue") != std::string::npos ||
           lower.find("ebitda") != std::string::npos ||
           lower.find("net_income") != std::string::npos ||
           lower.find("net income") != std::string::npos ||
           lower.find("cogs") != std::string::npos ||
           lower.find("assets") != std::string::npos ||
           lower.find("liabilities") != std::string::npos ||
           lower.find("equity") != std::string::npos ||
           lower.find("cash_flow") != std::string::npos ||
           lower.find("capex") != std::string::npos ||
           lower.find("debt") != std::string::npos ||
           lower.find("operating_income") != std::string::npos;
}

DateOrderHint detectColumnDateOrder(const std::vector<std::string>& raw_values) {
    int first_gt_12 = 0;
    int second_gt_12 = 0;
    int dot_dates = 0;
    for (const auto& raw : raw_values) {
        const std::string trimmed = trimWhitespace(raw);
        if (trimmed.size() < 8 || trimmed.size() > 10) continue;
        char sep = 0;
        if (trimmed.find('/') != std::string::npos) sep = '/';
        else if (trimmed.find('.') != std::string::npos) sep = '.';
        else continue;

        const size_t p1 = trimmed.find(sep);
        const size_t p2 = trimmed.find(sep, p1 + 1);
        if (p1 == std::string::npos || p2 == std::string::npos) continue;

        int a = 0, b = 0, c = 0;
        if (!parseIntRange(std::string_view(trimmed).substr(0, p1), a) ||
            !parseIntRange(std::string_view(trimmed).substr(p1 + 1, p2 - p1 - 1), b) ||
            !parseIntRange(std::string_view(trimmed).substr(p2 + 1), c)) {
            continue;
        }
        if (c < 1900 || c > 2200) continue;
        if (sep == '.') ++dot_dates;
        if (a > 12 && b <= 12) ++first_gt_12;
        if (b > 12 && a <= 12) ++second_gt_12;
    }
    if (first_gt_12 > 0 && second_gt_12 == 0) return DateOrderHint::DMY;
    if (second_gt_12 > 0 && first_gt_12 == 0) return DateOrderHint::MDY;
    if (dot_dates > 0) return DateOrderHint::DMY;
    return DateOrderHint::MDY;
}

} // namespace

int64_t daysFromCivil(int year, unsigned month, unsigned day) noexcept {
    year -= (month <= 2) ? 1 : 0;
    const int era = (year >= 0 ? year : year - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(year - era * 400);
    const unsigned doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return static_cast<int64_t>(era) * 146097 + static_cast<int64_t>(doe) - 719468;
}

void civilFromDays(int64_t days, int& year, unsigned& month, unsigned& day) noexcept {
    days += 719468;
    const int64_t era = (days >= 0 ? days : days - 146096) / 146097;
    const unsigned doe = static_cast<unsigned>(days - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int64_t y = static_cast<int64_t>(yoe) + era * 400;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    day = doy - (153 * mp + 2) / 5 + 1;
    month = mp + (mp < 10 ? 3 : -9);
    year = static_cast<int>(y + (month <= 2 ? 1 : 0));
}

double makeUtcTimestamp(int year, unsigned month, unsigned day,
                        int hour, int minute, int second) noexcept {
    const int64_t days = daysFromCivil(year, month, day);
    return static_cast<double>(days) * kSecondsPerDay +
           static_cast<double>(hour * 3600 + minute * 60 + second);
}

CalendarStep calendarStepFromFrequency(std::string_view inferred_freq) noexcept {
    if (inferred_freq == "Monthly") return CalendarStep::Monthly;
    if (inferred_freq == "Quarterly") return CalendarStep::Quarterly;
    if (inferred_freq == "Annual") return CalendarStep::Annual;
    return CalendarStep::FixedSeconds;
}

double advanceUtcTimestamp(double base_unix_seconds,
                           int steps,
                           CalendarStep mode,
                           double fixed_step_seconds) noexcept {
    if (!std::isfinite(base_unix_seconds)) return base_unix_seconds;
    if (mode == CalendarStep::FixedSeconds || steps == 0 ||
        base_unix_seconds < -6.2e10 || base_unix_seconds > 2.5e11) {
        return base_unix_seconds + fixed_step_seconds * static_cast<double>(steps);
    }

    const double base_days_d = std::floor(base_unix_seconds / kSecondsPerDay);
    const double tod_sec = base_unix_seconds - base_days_d * kSecondsPerDay;
    const std::chrono::sys_days sd{std::chrono::days{static_cast<int64_t>(base_days_d)}};
    std::chrono::year_month_day ymd{sd};

    if (mode == CalendarStep::Monthly) {
        ymd += std::chrono::months{steps};
    } else if (mode == CalendarStep::Quarterly) {
        ymd += std::chrono::months{static_cast<int64_t>(steps) * 3};
    } else if (mode == CalendarStep::Annual) {
        ymd += std::chrono::years{steps};
    }
    if (!ymd.ok()) {
        ymd = ymd.year() / ymd.month() / std::chrono::last;
    }

    const int64_t new_days = std::chrono::sys_days{ymd}.time_since_epoch().count();
    return static_cast<double>(new_days) * kSecondsPerDay + tod_sec;
}

double excelSerialToUtcTimestamp(double serial) noexcept {
    // Excel 1900 system preserves the 1900-02-29 leap-year bug for Lotus 1-2-3 compatibility: day 25569 == 1970-01-01
    return (serial - 25569.0) * kSecondsPerDay;
}

double utcTimestampToExcelSerial(double unix_seconds) noexcept {
    return unix_seconds / kSecondsPerDay + 25569.0;
}

std::string formatUtcDate(double unix_seconds) {
    // Reject non-finite or extreme timestamps that would overflow int64/year arithmetic
    if (!std::isfinite(unix_seconds) || unix_seconds < -6.2e10 || unix_seconds > 2.5e11) return "";
    const int64_t days = static_cast<int64_t>(std::floor(unix_seconds / kSecondsPerDay));
    int y = 1970;
    unsigned m = 1, d = 1;
    civilFromDays(days, y, m, d);
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%04d-%02u-%02u", y, m, d);
    return std::string(buf);
}

std::string formatUtcDateTime(double unix_seconds) {
    if (!std::isfinite(unix_seconds) || unix_seconds < -6.2e10 || unix_seconds > 2.5e11) return "";
    const int64_t total_sec = static_cast<int64_t>(std::llround(unix_seconds));
    int64_t days = total_sec / 86400;
    int64_t rem = total_sec % 86400;
    if (rem < 0) {
        rem += 86400;
        --days;
    }
    int y = 1970;
    unsigned m = 1, d = 1;
    civilFromDays(days, y, m, d);
    const int h = static_cast<int>(rem / 3600);
    const int min = static_cast<int>((rem % 3600) / 60);
    const int sec = static_cast<int>(rem % 60);
    char buf[40];
    if (h == 0 && min == 0 && sec == 0) {
        std::snprintf(buf, sizeof(buf), "%04d-%02u-%02u", y, m, d);
    } else {
        std::snprintf(buf, sizeof(buf), "%04d-%02u-%02u %02d:%02d:%02d", y, m, d, h, min, sec);
    }
    return std::string(buf);
}

std::string trimWhitespace(std::string_view s) {
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) {
        ++start;
    }
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) {
        --end;
    }
    return std::string(s.substr(start, end - start));
}

std::string toLowerAscii(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

// The many dialects in which spreadsheets decline to report a number
bool isMissingToken(std::string_view token) noexcept {
    std::string t = trimWhitespace(token);
    if (t.empty()) return true;
    std::string lower = toLowerAscii(t);
    return lower == "na" || lower == "n/a" || lower == "nan" ||
           lower == "null" || lower == "none" || lower == "-" ||
           lower == "--" || lower == "#n/a" || lower == "#value!" ||
           lower == "#div/0!" || lower == ".";
}

ParsedNumber parseFinancialNumber(std::string_view token) noexcept {
    ParsedNumber res;
    std::string s = trimWhitespace(token);
    if (s.empty() || isMissingToken(s)) {
        return res;
    }

    bool negative = false;
    bool has_sign = false;
    // Accounting negative notation: (320.00) or ($1,240.50), because minus signs look pessimistic in filings
    if (s.size() >= 3 && s.front() == '(' && s.back() == ')') {
        negative = true;
        has_sign = true;
        s = trimWhitespace(std::string_view(s).substr(1, s.size() - 2));
        if (s.empty()) return res;
    }

    if (!s.empty() && (s.front() == '+' || s.front() == '-')) {
        if (has_sign) return res;
        has_sign = true;
        if (s.front() == '-') negative = true;
        s = trimWhitespace(std::string_view(s).substr(1));
    }

    // Strip leading currency symbols ($, €, £, ¥, including UTF-8 multibyte)
    auto stripPrefix = [&](std::string_view prefix) {
        if (s.size() >= prefix.size() && std::string_view(s).substr(0, prefix.size()) == prefix) {
            s = trimWhitespace(std::string_view(s).substr(prefix.size()));
            res.is_currency = true;
            return true;
        }
        return false;
    };
    stripPrefix("$") || stripPrefix("\xE2\x82\xAC") || stripPrefix("\xC2\xA3") || stripPrefix("\xC2\xA5") ||
        stripPrefix("USD ") || stripPrefix("EUR ") || stripPrefix("GBP ");

    // Handle leading sign after currency symbol e.g. "$-120.50"
    if (!s.empty() && (s.front() == '+' || s.front() == '-')) {
        if (has_sign) return res;
        has_sign = true;
        if (s.front() == '-') negative = true;
        s = trimWhitespace(std::string_view(s).substr(1));
    }

    // Strip trailing percentage symbol
    if (!s.empty() && s.back() == '%') {
        res.is_percent = true;
        s = trimWhitespace(std::string_view(s).substr(0, s.size() - 1));
    }

    if (s.empty()) return res;
    if (s.front() == '+' || s.front() == '-') return res;
    if (s.size() >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) return res;

    // Validate US thousands-comma grouping (d{1,3}(,d{3})+) before stripping commas
    if (s.find(',') != std::string::npos) {
        const size_t dot_or_exp = s.find_first_of(".eE");
        const std::string_view int_part = (dot_or_exp == std::string::npos)
                                              ? std::string_view(s)
                                              : std::string_view(s).substr(0, dot_or_exp);
        if (dot_or_exp != std::string::npos &&
            std::string_view(s).substr(dot_or_exp).find(',') != std::string_view::npos) {
            return res;
        }
        size_t pos = 0;
        bool first_group = true;
        while (pos < int_part.size()) {
            const size_t comma = int_part.find(',', pos);
            const size_t glen = (comma == std::string_view::npos) ? (int_part.size() - pos) : (comma - pos);
            if (first_group) {
                if (glen < 1 || glen > 3) return res;
                first_group = false;
            } else if (glen != 3) {
                return res;
            }
            for (size_t i = 0; i < glen; ++i) {
                if (!std::isdigit(static_cast<unsigned char>(int_part[pos + i]))) return res;
            }
            if (comma == std::string_view::npos) break;
            pos = comma + 1;
            if (pos >= int_part.size()) return res;
        }
    }

    std::string cleaned;
    cleaned.reserve(s.size());
    for (char c : s) {
        if (c == ',' || c == '_') continue;
        cleaned.push_back(c);
    }

    if (cleaned.empty()) return res;

    char* end_ptr = nullptr;
    const double parsed = std::strtod(cleaned.c_str(), &end_ptr);
    if (end_ptr != cleaned.c_str() + cleaned.size() || !std::isfinite(parsed)) {
        return res;
    }

    double val = negative ? -parsed : parsed;
    if (res.is_percent) {
        val *= 0.01;
    }
    res.value = val;
    res.ok = true;
    return res;
}

std::optional<double> parseDateString(std::string_view token, DateOrderHint hint) noexcept {
    std::string s = trimWhitespace(token);
    if (s.empty() || isMissingToken(s)) {
        return std::nullopt;
    }

    // Handle optional time suffix separated by 'T' or ' '
    int hour = 0, minute = 0, second = 0;
    std::string date_part = s;
    const size_t t_pos = s.find('T');
    const size_t sp_pos = s.find(' ');
    size_t time_sep = std::string::npos;
    if (t_pos != std::string::npos && t_pos >= 8 && t_pos + 1 < s.size() &&
        std::isdigit(static_cast<unsigned char>(s[t_pos + 1])) &&
        s.find(':', t_pos) != std::string::npos) {
        time_sep = t_pos;
    } else if (sp_pos != std::string::npos && sp_pos >= 8 && s.find(':', sp_pos) != std::string::npos) {
        time_sep = sp_pos;
    }
    if (time_sep != std::string::npos) {
        date_part = trimWhitespace(std::string_view(s).substr(0, time_sep));
        std::string time_part = trimWhitespace(std::string_view(s).substr(time_sep + 1));
        // Strip trailing 'Z' or timezone offset
        if (!time_part.empty() && (time_part.back() == 'Z' || time_part.back() == 'z')) {
            time_part.pop_back();
        }
        int h = 0, mi = 0, se = 0;
        if (std::sscanf(time_part.c_str(), "%d:%d:%d", &h, &mi, &se) >= 2) {
            if (h >= 0 && h <= 23 && mi >= 0 && mi <= 59 && se >= 0 && se <= 60) {
                hour = h;
                minute = mi;
                second = std::min(se, 59);
            }
        }
    }

    // 1. Quarter patterns: "2024Q1", "2024-Q1", "Q1 2024", "Q1-2024"
    {
        int y = 0, q = 0, consumed = 0;
        const int dp_len = static_cast<int>(date_part.size());
        auto matchQuarter = [&](const char* fmt, int& out1, int& out2) {
            consumed = 0;
            return std::sscanf(date_part.c_str(), fmt, &out1, &out2, &consumed) == 2 && consumed == dp_len;
        };
        if (matchQuarter("%4dQ%1d%n", y, q) ||
            matchQuarter("%4d-Q%1d%n", y, q) ||
            matchQuarter("%4d Q%1d%n", y, q) ||
            matchQuarter("Q%1d %4d%n", q, y) ||
            matchQuarter("Q%1d-%4d%n", q, y)) {
            if (y >= 1800 && y <= 2200 && q >= 1 && q <= 4) {
                static constexpr std::array<int, 4> kQMonth = {3, 6, 9, 12};
                static constexpr std::array<int, 4> kQDay = {31, 30, 30, 31};
                return makeUtcTimestamp(y, static_cast<unsigned>(kQMonth[q - 1]),
                                        static_cast<unsigned>(kQDay[q - 1]),
                                        hour, minute, second);
            }
        }
    }

    // 2. ISO YYYY-MM-DD or YYYY/MM/DD or YYYY-MM
    if (date_part.size() >= 7 && std::isdigit(static_cast<unsigned char>(date_part[0])) &&
        std::isdigit(static_cast<unsigned char>(date_part[1])) &&
        std::isdigit(static_cast<unsigned char>(date_part[2])) &&
        std::isdigit(static_cast<unsigned char>(date_part[3])) &&
        (date_part[4] == '-' || date_part[4] == '/')) {
        const char sep = date_part[4];
        const size_t p2 = date_part.find(sep, 5);
        int y = 0, m = 0, d = 1;
        if (p2 == std::string::npos) {
            if (parseIntRange(std::string_view(date_part).substr(0, 4), y) &&
                parseIntRange(std::string_view(date_part).substr(5), m) &&
                isValidYmd(y, m, 1)) {
                return makeUtcTimestamp(y, static_cast<unsigned>(m), 1, hour, minute, second);
            }
        } else {
            if (parseIntRange(std::string_view(date_part).substr(0, 4), y) &&
                parseIntRange(std::string_view(date_part).substr(5, p2 - 5), m) &&
                parseIntRange(std::string_view(date_part).substr(p2 + 1), d) &&
                isValidYmd(y, m, d)) {
                return makeUtcTimestamp(y, static_cast<unsigned>(m), static_cast<unsigned>(d),
                                        hour, minute, second);
            }
        }
    }

    // 3. Slash/Dot/Dash separated US (MM/DD/YYYY) or EU (DD.MM.YYYY / DD/MM/YYYY)
    for (char sep : {'/', '.', '-'}) {
        const size_t p1 = date_part.find(sep);
        if (p1 == std::string::npos || p1 == 0 || p1 > 2) continue;
        const size_t p2 = date_part.find(sep, p1 + 1);
        if (p2 == std::string::npos) continue;
        int a = 0, b = 0, y = 0;
        if (!parseIntRange(std::string_view(date_part).substr(0, p1), a) ||
            !parseIntRange(std::string_view(date_part).substr(p1 + 1, p2 - p1 - 1), b) ||
            !parseIntRange(std::string_view(date_part).substr(p2 + 1), y)) {
            continue;
        }
        if (y >= 0 && y < 100) {
            y += (y >= 70) ? 1900 : 2000;
        }
        bool use_dmy = (hint == DateOrderHint::DMY) || (hint == DateOrderHint::Auto && sep == '.');
        if (a > 12 && b <= 12) use_dmy = true;
        if (b > 12 && a <= 12) use_dmy = false;

        const int m = use_dmy ? b : a;
        const int d = use_dmy ? a : b;
        if (isValidYmd(y, m, d)) {
            return makeUtcTimestamp(y, static_cast<unsigned>(m), static_cast<unsigned>(d),
                                    hour, minute, second);
        }
    }

    // 4. Textual months: "Jan 2024", "15-Jan-2024", "Jan 15, 2024"
    {
        char mon_buf[16] = {};
        int d = 1, y = 0, consumed = 0;
        const int dp_len = static_cast<int>(date_part.size());
        if ((std::sscanf(date_part.c_str(), "%15[A-Za-z] %d, %d%n", mon_buf, &d, &y, &consumed) == 3 && consumed == dp_len) ||
            (std::sscanf(date_part.c_str(), "%d-%15[A-Za-z]-%d%n", &d, mon_buf, &y, &consumed) == 3 && consumed == dp_len) ||
            (std::sscanf(date_part.c_str(), "%d %15[A-Za-z] %d%n", &d, mon_buf, &y, &consumed) == 3 && consumed == dp_len)) {
            const int m = parseMonthName(mon_buf);
            if (m > 0 && isValidYmd(y, m, d)) {
                return makeUtcTimestamp(y, static_cast<unsigned>(m), static_cast<unsigned>(d),
                                        hour, minute, second);
            }
        }
        consumed = 0;
        if ((std::sscanf(date_part.c_str(), "%15[A-Za-z] %d%n", mon_buf, &y, &consumed) == 2 && consumed == dp_len) ||
            (std::sscanf(date_part.c_str(), "%15[A-Za-z]-%d%n", mon_buf, &y, &consumed) == 2 && consumed == dp_len)) {
            const int m = parseMonthName(mon_buf);
            if (m > 0 && isValidYmd(y, m, 1)) {
                return makeUtcTimestamp(y, static_cast<unsigned>(m), 1, hour, minute, second);
            }
        }
    }

    return std::nullopt;
}

std::string Column::displayValue(size_t row) const {
    if (row < raw_values.size()) {
        return raw_values[row];
    }
    if (row >= numeric_values.size()) return {};
    const double v = numeric_values[row];
    if (!std::isfinite(v)) return {};
    if (type == ColumnType::Date) {
        return formatUtcDate(v);
    }
    if (type == ColumnType::Numeric) {
        char buf[64];
        if (is_percent_formatted) {
            std::snprintf(buf, sizeof(buf), "%.2f%%", v * 100.0);
        } else if (is_currency_formatted) {
            if (v < 0.0) std::snprintf(buf, sizeof(buf), "-$%.2f", -v);
            else std::snprintf(buf, sizeof(buf), "$%.2f", v);
        } else {
            std::snprintf(buf, sizeof(buf), "%.6g", v);
        }
        return std::string(buf);
    }
    return {};
}

size_t Column::missingCount() const noexcept {
    if (type == ColumnType::Text) {
        size_t missing = 0;
        for (const auto& s : raw_values) {
            if (isMissingToken(s)) ++missing;
        }
        return missing;
    }
    size_t missing = 0;
    for (double v : numeric_values) {
        if (!std::isfinite(v)) ++missing;
    }
    return missing;
}

double Column::missingRatio() const noexcept {
    const size_t n = size();
    if (n == 0) return 0.0;
    return static_cast<double>(missingCount()) / static_cast<double>(n);
}

size_t DataTable::rowCount() const noexcept {
    if (columns.empty()) return 0;
    return columns.front().size();
}

int DataTable::findColumnIndex(std::string_view col_name) const noexcept {
    for (size_t i = 0; i < columns.size(); ++i) {
        if (columns[i].name == col_name) return static_cast<int>(i);
    }
    return -1;
}

int DataTable::findDateColumnIndex() const noexcept {
    for (size_t i = 0; i < columns.size(); ++i) {
        if (columns[i].role == ColumnRole::DateX) return static_cast<int>(i);
    }
    for (size_t i = 0; i < columns.size(); ++i) {
        if (columns[i].type == ColumnType::Date) return static_cast<int>(i);
    }
    return -1;
}

int DataTable::findTargetColumnIndex() const noexcept {
    for (size_t i = 0; i < columns.size(); ++i) {
        if (columns[i].role == ColumnRole::Target) return static_cast<int>(i);
    }
    for (size_t i = 0; i < columns.size(); ++i) {
        if (columns[i].type == ColumnType::Numeric) return static_cast<int>(i);
    }
    return -1;
}

std::vector<int> DataTable::findFeatureColumnIndices() const {
    std::vector<int> out;
    for (size_t i = 0; i < columns.size(); ++i) {
        if (columns[i].role == ColumnRole::Feature && columns[i].type == ColumnType::Numeric) {
            out.push_back(static_cast<int>(i));
        }
    }
    return out;
}

std::vector<int> DataTable::findNumericColumnIndices() const {
    std::vector<int> out;
    for (size_t i = 0; i < columns.size(); ++i) {
        if (columns[i].type == ColumnType::Numeric) {
            out.push_back(static_cast<int>(i));
        }
    }
    return out;
}

void DataTable::inferTypesAndRoles() {
    for (auto& col : columns) {
        const size_t n = col.raw_values.size();
        col.numeric_values.assign(n, std::numeric_limits<double>::quiet_NaN());
        col.is_percent_formatted = false;
        col.is_currency_formatted = false;

        size_t non_missing = 0;
        size_t date_hits = 0;
        size_t num_hits = 0;
        size_t pct_hits = 0;
        size_t cur_hits = 0;
        size_t excel_serial_hits = 0;

        const DateOrderHint order_hint = detectColumnDateOrder(col.raw_values);
        const bool date_header = headerLooksLikeDate(col.name);

        for (size_t i = 0; i < n; ++i) {
            const std::string& raw = col.raw_values[i];
            if (isMissingToken(raw)) continue;
            ++non_missing;

            if (parseDateString(raw, order_hint).has_value()) {
                ++date_hits;
            }
            const ParsedNumber pn = parseFinancialNumber(raw);
            if (pn.ok) {
                ++num_hits;
                if (pn.is_percent) ++pct_hits;
                if (pn.is_currency) ++cur_hits;
                // Excel serial date range roughly 1954 to 2064
                if (date_header && !pn.is_percent && !pn.is_currency &&
                    pn.value >= 20000.0 && pn.value <= 60000.0) {
                    ++excel_serial_hits;
                }
            }
        }

        if (non_missing == 0) {
            col.type = ColumnType::Text;
            continue;
        }

        const double date_ratio = static_cast<double>(date_hits) / static_cast<double>(non_missing);
        const double num_ratio = static_cast<double>(num_hits) / static_cast<double>(non_missing);
        const double serial_ratio = static_cast<double>(excel_serial_hits) / static_cast<double>(non_missing);

        if (date_ratio >= 0.80) {
            col.type = ColumnType::Date;
            for (size_t i = 0; i < n; ++i) {
                if (auto ts = parseDateString(col.raw_values[i], order_hint)) {
                    col.numeric_values[i] = *ts;
                }
            }
        } else if (date_header && serial_ratio >= 0.80) {
            col.type = ColumnType::Date;
            for (size_t i = 0; i < n; ++i) {
                const ParsedNumber pn = parseFinancialNumber(col.raw_values[i]);
                if (pn.ok && !pn.is_percent && !pn.is_currency &&
                    pn.value >= 20000.0 && pn.value <= 60000.0) {
                    const double ts = excelSerialToUtcTimestamp(pn.value);
                    col.numeric_values[i] = ts;
                    col.raw_values[i] = formatUtcDate(ts);
                }
            }
        } else if (num_ratio >= 0.80) {
            col.type = ColumnType::Numeric;
            col.is_percent_formatted = (pct_hits * 2 >= num_hits);
            col.is_currency_formatted = (cur_hits * 2 >= num_hits);
            for (size_t i = 0; i < n; ++i) {
                const ParsedNumber pn = parseFinancialNumber(col.raw_values[i]);
                if (pn.ok) {
                    col.numeric_values[i] = pn.value;
                }
            }
        } else {
            col.type = ColumnType::Text;
        }
    }

    assignDefaultRoles();
}

void DataTable::assignDefaultRoles() {
    bool has_date = false;
    bool has_target = false;

    for (auto& col : columns) {
        if (col.role == ColumnRole::DateX) has_date = true;
        if (col.role == ColumnRole::Target) has_target = true;
    }

    for (auto& col : columns) {
        if (col.role != ColumnRole::None) continue;

        if (!has_date && col.type == ColumnType::Date) {
            col.role = ColumnRole::DateX;
            has_date = true;
        } else if (col.type == ColumnType::Numeric) {
            if (!has_target) {
                col.role = ColumnRole::Target;
                has_target = true;
            } else if (headerLooksLikeStatementItem(col.name)) {
                col.role = ColumnRole::StatementLineItem;
            } else {
                col.role = ColumnRole::Feature;
            }
        }
    }
}

DataTable* Workbook::activeSheet() noexcept {
    if (sheets.empty()) return nullptr;
    const int idx = std::clamp(active_sheet_index, 0, static_cast<int>(sheets.size()) - 1);
    return &sheets[static_cast<size_t>(idx)];
}

const DataTable* Workbook::activeSheet() const noexcept {
    if (sheets.empty()) return nullptr;
    const int idx = std::clamp(active_sheet_index, 0, static_cast<int>(sheets.size()) - 1);
    return &sheets[static_cast<size_t>(idx)];
}

const char* columnTypeLabel(ColumnType type) noexcept {
    switch (type) {
        case ColumnType::Numeric: return "Numeric";
        case ColumnType::Date:    return "Date";
        case ColumnType::Text:    return "Text";
    }
    return "Text";
}

const char* columnRoleLabel(ColumnRole role) noexcept {
    switch (role) {
        case ColumnRole::None:              return "Unused";
        case ColumnRole::DateX:             return "Date / X";
        case ColumnRole::Target:            return "Target";
        case ColumnRole::Feature:           return "Multi-Asset / Feature";
        case ColumnRole::StatementLineItem: return "Statement Line Item";
    }
    return "Unused";
}

} // namespace fiskal::data
