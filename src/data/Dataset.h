#pragma once

#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace fiskal::data {

enum class ColumnType {
    Numeric,
    Date,
    Text
};

enum class ColumnRole {
    None,
    DateX,
    Target,
    Feature,
    StatementLineItem
};

enum class DateOrderHint {
    Auto,
    MDY,
    DMY
};

struct ParsedNumber {
    double value = std::numeric_limits<double>::quiet_NaN();
    bool ok = false;
    bool is_percent = false;
    bool is_currency = false;
};

struct Column {
    std::string name;
    ColumnType type = ColumnType::Text;
    ColumnRole role = ColumnRole::None;
    bool is_percent_formatted = false;
    bool is_currency_formatted = false;
    // True when Numeric/Date column omits per-row raw_values strings (zero-string compact storage for massive files)
    bool compact_storage = false;

    // For Numeric: parsed float64 (NaN if missing).
    // For Date: UTC Unix timestamp in seconds (NaN if missing).
    // For Text: NaN.
    std::vector<double> numeric_values;
    std::vector<std::string> raw_values;

    size_t size() const noexcept { return std::max(numeric_values.size(), raw_values.size()); }
    std::string displayValue(size_t row) const;
    size_t missingCount() const noexcept;
    double missingRatio() const noexcept;
};

struct DataTable {
    std::string name;
    std::vector<Column> columns;

    size_t rowCount() const noexcept;
    size_t colCount() const noexcept { return columns.size(); }
    bool empty() const noexcept { return columns.empty() || rowCount() == 0; }

    int findColumnIndex(std::string_view col_name) const noexcept;
    int findDateColumnIndex() const noexcept;
    int findTargetColumnIndex() const noexcept;
    std::vector<int> findFeatureColumnIndices() const;
    std::vector<int> findNumericColumnIndices() const;

    // Re-parses raw_values into typed numeric_values and assigns default roles.
    void inferTypesAndRoles();
    void assignDefaultRoles();
};

struct Workbook {
    std::string source_name;
    std::string source_path;
    std::vector<DataTable> sheets;
    int active_sheet_index = 0;

    bool empty() const noexcept { return sheets.empty(); }
    DataTable* activeSheet() noexcept;
    const DataTable* activeSheet() const noexcept;
};

enum class CalendarStep {
    FixedSeconds = 0,
    Monthly,
    Quarterly,
    Annual
};

// Portable UTC civil date utilities (Howard Hinnant algorithm)
int64_t daysFromCivil(int year, unsigned month, unsigned day) noexcept;
void civilFromDays(int64_t days, int& year, unsigned& month, unsigned& day) noexcept;
double makeUtcTimestamp(int year, unsigned month, unsigned day,
                        int hour = 0, int minute = 0, int second = 0) noexcept;
CalendarStep calendarStepFromFrequency(std::string_view inferred_freq) noexcept;
double advanceUtcTimestamp(double base_unix_seconds,
                           int steps,
                           CalendarStep mode,
                           double fixed_step_seconds = 86400.0) noexcept;
double excelSerialToUtcTimestamp(double serial) noexcept;
double utcTimestampToExcelSerial(double unix_seconds) noexcept;

std::string formatUtcDate(double unix_seconds);
std::string formatUtcDateTime(double unix_seconds);
std::string trimWhitespace(std::string_view s);
std::string toLowerAscii(std::string_view s);

bool isMissingToken(std::string_view token) noexcept;
ParsedNumber parseFinancialNumber(std::string_view token) noexcept;
std::optional<double> parseDateString(std::string_view token, DateOrderHint hint = DateOrderHint::Auto) noexcept;

const char* columnTypeLabel(ColumnType type) noexcept;
const char* columnRoleLabel(ColumnRole role) noexcept;

} // namespace fiskal::data
