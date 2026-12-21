#include "data/Parsers.h"

#include "data/StataDta.h"
#include "quant/ParallelFor.h"

#include <OpenXLSX.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unordered_map>
#include <variant>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace fiskal::data {

namespace {

// Read-only zero-copy OS memory-mapped file view (Win32 MapViewOfFile / POSIX mmap)
class MappedFileView {
public:
    MappedFileView() = default;
    ~MappedFileView() { close(); }

    MappedFileView(const MappedFileView&) = delete;
    MappedFileView& operator=(const MappedFileView&) = delete;

    bool open(const std::filesystem::path& path, std::string& err_out) {
        close();
#ifdef _WIN32
        file_handle_ = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                   nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (file_handle_ == INVALID_HANDLE_VALUE) {
            err_out = "Could not open file for memory mapping: " + path.string();
            return false;
        }
        LARGE_INTEGER sz{};
        if (!GetFileSizeEx(file_handle_, &sz)) {
            close();
            err_out = "Failed to query file size: " + path.string();
            return false;
        }
        size_ = static_cast<size_t>(sz.QuadPart);
        if (size_ == 0) return true;
        map_handle_ = CreateFileMappingW(file_handle_, nullptr, PAGE_READONLY, 0, 0, nullptr);
        if (!map_handle_) {
            close();
            err_out = "CreateFileMapping failed for: " + path.string();
            return false;
        }
        data_ = static_cast<const char*>(MapViewOfFile(map_handle_, FILE_MAP_READ, 0, 0, 0));
        if (!data_) {
            close();
            err_out = "MapViewOfFile failed for: " + path.string();
            return false;
        }
        return true;
#else
        fd_ = ::open(path.c_str(), O_RDONLY);
        if (fd_ < 0) {
            err_out = "Could not open file for memory mapping: " + path.string();
            return false;
        }
        struct stat st{};
        if (::fstat(fd_, &st) != 0) {
            close();
            err_out = "Failed to stat file: " + path.string();
            return false;
        }
        size_ = static_cast<size_t>(st.st_size);
        if (size_ == 0) return true;
        void* p = ::mmap(nullptr, size_, PROT_READ, MAP_PRIVATE, fd_, 0);
        if (p == MAP_FAILED) {
            close();
            err_out = "mmap failed for: " + path.string();
            return false;
        }
        data_ = static_cast<const char*>(p);
        return true;
#endif
    }

    void close() noexcept {
#ifdef _WIN32
        if (data_) { UnmapViewOfFile(data_); data_ = nullptr; }
        if (map_handle_) { CloseHandle(map_handle_); map_handle_ = nullptr; }
        if (file_handle_ != INVALID_HANDLE_VALUE) { CloseHandle(file_handle_); file_handle_ = INVALID_HANDLE_VALUE; }
#else
        if (data_ && size_ > 0) { ::munmap(const_cast<char*>(data_), size_); data_ = nullptr; }
        if (fd_ >= 0) { ::close(fd_); fd_ = -1; }
#endif
        size_ = 0;
    }

    std::string_view view() const noexcept {
        return (data_ && size_ > 0) ? std::string_view(data_, size_) : std::string_view{};
    }
    size_t size() const noexcept { return size_; }

private:
#ifdef _WIN32
    HANDLE file_handle_ = INVALID_HANDLE_VALUE;
    HANDLE map_handle_ = nullptr;
#else
    int fd_ = -1;
#endif
    const char* data_ = nullptr;
    size_t size_ = 0;
};

std::string_view stripUtf8BomView(std::string_view s) noexcept {
    if (s.size() >= 3 &&
        static_cast<unsigned char>(s[0]) == 0xEF &&
        static_cast<unsigned char>(s[1]) == 0xBB &&
        static_cast<unsigned char>(s[2]) == 0xBF) {
        return s.substr(3);
    }
    return s;
}

std::string_view trimView(std::string_view s) noexcept {
    size_t a = 0;
    size_t b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

// Fast zero-allocation single-line delimited field splitter (handles quoted fields cleanly)
void splitLineZeroCopy(std::string_view line, char delim, std::vector<std::string_view>& out) {
    out.clear();
    const size_t n = line.size();
    size_t i = 0;
    while (i <= n) {
        if (i < n && line[i] == '"') {
            ++i;
            const size_t start = i;
            while (i < n) {
                if (line[i] == '"') {
                    if (i + 1 < n && line[i + 1] == '"') {
                        i += 2;
                        continue;
                    }
                    break;
                }
                ++i;
            }
            out.push_back(line.substr(start, i - start));
            if (i < n && line[i] == '"') ++i;
            while (i < n && line[i] != delim) ++i;
            if (i < n && line[i] == delim) {
                ++i;
                if (i == n) {
                    out.push_back({});
                    break;
                }
            } else {
                break;
            }
        } else {
            const size_t start = i;
            while (i < n && line[i] != delim) ++i;
            out.push_back(trimView(line.substr(start, i - start)));
            if (i < n && line[i] == delim) {
                ++i;
                if (i == n) {
                    out.push_back({});
                    break;
                }
            } else {
                break;
            }
        }
    }
}

double parseFastNumericView(std::string_view tok) noexcept {
    tok = trimView(tok);
    if (tok.empty()) return std::numeric_limits<double>::quiet_NaN();
    // Fast IEEE-754 path via std::from_chars (zero heap allocation)
    const char c0 = tok.front();
    if ((c0 >= '0' && c0 <= '9') || c0 == '-' || c0 == '+' || c0 == '.') {
        double v = 0.0;
        const auto [ptr, ec] = std::from_chars(tok.data(), tok.data() + tok.size(), v);
        if (ec == std::errc{} && ptr == tok.data() + tok.size() && std::isfinite(v)) {
            return v;
        }
    }
    const ParsedNumber pn = parseFinancialNumber(tok);
    return pn.ok ? pn.value : std::numeric_limits<double>::quiet_NaN();
}

std::string stripUtf8Bom(std::string_view s) {
    if (s.size() >= 3 &&
        static_cast<unsigned char>(s[0]) == 0xEF &&
        static_cast<unsigned char>(s[1]) == 0xBB &&
        static_cast<unsigned char>(s[2]) == 0xBF) {
        return std::string(s.substr(3));
    }
    return std::string(s);
}

std::vector<std::vector<std::string>> parseDelimitedRows(std::string_view text, char delim) {
    std::vector<std::vector<std::string>> rows;
    std::vector<std::string> current_row;
    std::string field;
    bool in_quotes = false;

    const size_t n = text.size();
    for (size_t i = 0; i < n; ++i) {
        const char c = text[i];
        if (in_quotes) {
            if (c == '"') {
                if (i + 1 < n && text[i + 1] == '"') {
                    field.push_back('"');
                    ++i;
                } else {
                    in_quotes = false;
                }
            } else {
                field.push_back(c);
            }
            continue;
        }

        if (c == '"' && field.empty()) {
            in_quotes = true;
        } else if (c == delim) {
            current_row.push_back(std::move(field));
            field.clear();
        } else if (c == '\r' || c == '\n') {
            if (c == '\r' && i + 1 < n && text[i + 1] == '\n') {
                ++i;
            }
            current_row.push_back(std::move(field));
            field.clear();
            bool non_empty = false;
            for (const auto& cell : current_row) {
                if (!cell.empty()) {
                    non_empty = true;
                    break;
                }
            }
            if (non_empty) {
                rows.push_back(std::move(current_row));
            }
            current_row.clear();
        } else {
            field.push_back(c);
        }
    }

    if (!field.empty() || !current_row.empty()) {
        current_row.push_back(std::move(field));
        bool non_empty = false;
        for (const auto& cell : current_row) {
            if (!cell.empty()) {
                non_empty = true;
                break;
            }
        }
        if (non_empty) {
            rows.push_back(std::move(current_row));
        }
    }

    return rows;
}

DataTable buildTableFromRows(const std::string& sheet_name,
                             const std::vector<std::vector<std::string>>& rows) {
    DataTable table;
    table.name = sheet_name;
    if (rows.empty()) return table;

    size_t max_cols = 0;
    for (const auto& row : rows) {
        max_cols = std::max(max_cols, row.size());
    }
    if (max_cols == 0) return table;

    // Detect if first row is a header (contains at least one non-numeric, non-date string or matches column count)
    bool has_header = false;
    if (rows.size() > 1) {
        size_t text_headers = 0;
        for (const auto& cell : rows[0]) {
            const std::string trimmed = trimWhitespace(cell);
            if (!trimmed.empty() && !parseFinancialNumber(trimmed).ok && !parseDateString(trimmed).has_value()) {
                ++text_headers;
            }
        }
        has_header = (text_headers > 0);
    }

    const size_t data_start = has_header ? 1 : 0;
    const size_t num_rows = rows.size() - data_start;

    table.columns.resize(max_cols);
    std::unordered_map<std::string, int> name_counts;
    for (size_t c = 0; c < max_cols; ++c) {
        std::string col_name;
        if (has_header && c < rows[0].size()) {
            col_name = trimWhitespace(rows[0][c]);
        }
        if (col_name.empty()) {
            col_name = "Col_" + std::to_string(c + 1);
        }
        std::string candidate = col_name;
        int suffix = 2;
        while (name_counts.contains(candidate)) {
            candidate = col_name + "_" + std::to_string(suffix++);
        }
        name_counts[candidate] = 1;
        table.columns[c].name = std::move(candidate);
        table.columns[c].raw_values.resize(num_rows);
    }

    for (size_t r = 0; r < num_rows; ++r) {
        const auto& src_row = rows[data_start + r];
        for (size_t c = 0; c < max_cols; ++c) {
            if (c < src_row.size()) {
                table.columns[c].raw_values[r] = trimWhitespace(src_row[c]);
            }
        }
    }

    table.inferTypesAndRoles();
    return table;
}

// Minimal recursive-descent JSON parser for tabular datasets
struct JsonValue {
    using Array = std::vector<JsonValue>;
    using Object = std::vector<std::pair<std::string, JsonValue>>;
    std::variant<std::nullptr_t, bool, double, std::string, Array, Object> data = nullptr;
};

class JsonParser {
public:
    explicit JsonParser(std::string_view src) : src_(src) {}

    bool parse(JsonValue& out, std::string& err) {
        skipWs();
        if (!parseValue(out, err)) return false;
        skipWs();
        if (pos_ != src_.size()) {
            err = "Unexpected trailing characters in JSON";
            return false;
        }
        return true;
    }

private:
    static constexpr int kMaxDepth = 128;
    std::string_view src_;
    size_t pos_ = 0;
    int depth_ = 0;

    static void appendUtf8(std::string& out, uint32_t cp) {
        if (cp <= 0x7Fu) {
            out.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FFu) {
            out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp <= 0xFFFFu) {
            out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp <= 0x10FFFFu) {
            out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        }
    }

    bool parseHex4(uint32_t& code_unit) {
        if (pos_ + 4 > src_.size()) return false;
        uint32_t val = 0;
        for (int i = 0; i < 4; ++i) {
            const char ch = src_[pos_ + static_cast<size_t>(i)];
            uint32_t d = 0;
            if (ch >= '0' && ch <= '9') d = static_cast<uint32_t>(ch - '0');
            else if (ch >= 'a' && ch <= 'f') d = static_cast<uint32_t>(10 + (ch - 'a'));
            else if (ch >= 'A' && ch <= 'F') d = static_cast<uint32_t>(10 + (ch - 'A'));
            else return false;
            val = (val << 4) | d;
        }
        pos_ += 4;
        code_unit = val;
        return true;
    }

    void skipWs() {
        while (pos_ < src_.size() && std::isspace(static_cast<unsigned char>(src_[pos_]))) {
            ++pos_;
        }
    }

    bool parseValue(JsonValue& out, std::string& err) {
        skipWs();
        if (pos_ >= src_.size()) {
            err = "Unexpected end of JSON input";
            return false;
        }
        const char c = src_[pos_];
        if (c == '{') return parseObject(out, err);
        if (c == '[') return parseArray(out, err);
        if (c == '"') {
            std::string s;
            if (!parseString(s, err)) return false;
            out.data = std::move(s);
            return true;
        }
        if (c == 't' && src_.substr(pos_, 4) == "true") {
            pos_ += 4;
            out.data = true;
            return true;
        }
        if (c == 'f' && src_.substr(pos_, 5) == "false") {
            pos_ += 5;
            out.data = false;
            return true;
        }
        if (c == 'n' && src_.substr(pos_, 4) == "null") {
            pos_ += 4;
            out.data = nullptr;
            return true;
        }
        if (c == '-' || std::isdigit(static_cast<unsigned char>(c))) {
            return parseNumber(out, err);
        }
        err = std::string("Unexpected JSON token at byte ") + std::to_string(pos_);
        return false;
    }

    bool parseString(std::string& out, std::string& err) {
        if (pos_ >= src_.size() || src_[pos_] != '"') {
            err = "Expected '\"' in JSON string";
            return false;
        }
        ++pos_;
        out.clear();
        while (pos_ < src_.size()) {
            const char c = src_[pos_++];
            if (c == '"') return true;
            if (c == '\\') {
                if (pos_ >= src_.size()) {
                    err = "Unterminated escape in JSON string";
                    return false;
                }
                const char esc = src_[pos_++];
                switch (esc) {
                    case '"':  out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/':  out.push_back('/'); break;
                    case 'b':  out.push_back('\b'); break;
                    case 'f':  out.push_back('\f'); break;
                    case 'n':  out.push_back('\n'); break;
                    case 'r':  out.push_back('\r'); break;
                    case 't':  out.push_back('\t'); break;
                    case 'u': {
                        uint32_t cu = 0;
                        if (!parseHex4(cu)) {
                            err = "Invalid unicode escape in JSON string";
                            return false;
                        }
                        if (cu >= 0xD800u && cu <= 0xDBFFu) {
                            if (pos_ + 2 <= src_.size() && src_[pos_] == '\\' && src_[pos_ + 1] == 'u') {
                                pos_ += 2;
                                uint32_t lo = 0;
                                if (!parseHex4(lo) || lo < 0xDC00u || lo > 0xDFFFu) {
                                    err = "Invalid UTF-16 surrogate pair in JSON string";
                                    return false;
                                }
                                const uint32_t cp = 0x10000u + (((cu - 0xD800u) << 10) | (lo - 0xDC00u));
                                appendUtf8(out, cp);
                            } else {
                                err = "Lone high surrogate in JSON string";
                                return false;
                            }
                        } else {
                            appendUtf8(out, cu);
                        }
                        break;
                    }
                    default:
                        out.push_back(esc);
                        break;
                }
            } else {
                out.push_back(c);
            }
        }
        err = "Unterminated JSON string";
        return false;
    }

    bool parseNumber(JsonValue& out, std::string& err) {
        const size_t start = pos_;
        if (src_[pos_] == '-') ++pos_;
        while (pos_ < src_.size() &&
               (std::isdigit(static_cast<unsigned char>(src_[pos_])) ||
                src_[pos_] == '.' || src_[pos_] == 'e' || src_[pos_] == 'E' ||
                src_[pos_] == '+' || src_[pos_] == '-')) {
            if ((src_[pos_] == '+' || src_[pos_] == '-') &&
                pos_ > start && src_[pos_ - 1] != 'e' && src_[pos_ - 1] != 'E') {
                break;
            }
            ++pos_;
        }
        std::string token(src_.substr(start, pos_ - start));
        char* end_ptr = nullptr;
        const double val = std::strtod(token.c_str(), &end_ptr);
        if (end_ptr != token.c_str() + token.size()) {
            err = "Invalid JSON number: " + token;
            return false;
        }
        out.data = val;
        return true;
    }

    bool parseArray(JsonValue& out, std::string& err) {
        if (depth_ >= kMaxDepth) {
            err = "JSON nesting depth exceeded safety limit";
            return false;
        }
        ++depth_;
        ++pos_; // skip '['
        JsonValue::Array arr;
        skipWs();
        if (pos_ < src_.size() && src_[pos_] == ']') {
            ++pos_;
            --depth_;
            out.data = std::move(arr);
            return true;
        }
        while (pos_ < src_.size()) {
            JsonValue elem;
            if (!parseValue(elem, err)) {
                --depth_;
                return false;
            }
            arr.push_back(std::move(elem));
            skipWs();
            if (pos_ < src_.size() && src_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (pos_ < src_.size() && src_[pos_] == ']') {
                ++pos_;
                --depth_;
                out.data = std::move(arr);
                return true;
            }
            --depth_;
            err = "Expected ',' or ']' in JSON array";
            return false;
        }
        --depth_;
        err = "Unterminated JSON array";
        return false;
    }

    bool parseObject(JsonValue& out, std::string& err) {
        if (depth_ >= kMaxDepth) {
            err = "JSON nesting depth exceeded safety limit";
            return false;
        }
        ++depth_;
        ++pos_; // skip '{'
        JsonValue::Object obj;
        skipWs();
        if (pos_ < src_.size() && src_[pos_] == '}') {
            ++pos_;
            --depth_;
            out.data = std::move(obj);
            return true;
        }
        while (pos_ < src_.size()) {
            skipWs();
            std::string key;
            if (!parseString(key, err)) {
                --depth_;
                return false;
            }
            skipWs();
            if (pos_ >= src_.size() || src_[pos_] != ':') {
                --depth_;
                err = "Expected ':' in JSON object";
                return false;
            }
            ++pos_;
            JsonValue val;
            if (!parseValue(val, err)) {
                --depth_;
                return false;
            }
            obj.emplace_back(std::move(key), std::move(val));
            skipWs();
            if (pos_ < src_.size() && src_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (pos_ < src_.size() && src_[pos_] == '}') {
                ++pos_;
                --depth_;
                out.data = std::move(obj);
                return true;
            }
            --depth_;
            err = "Expected ',' or '}' in JSON object";
            return false;
        }
        --depth_;
        err = "Unterminated JSON object";
        return false;
    }
};

std::string jsonScalarToString(const JsonValue& v) {
    if (std::holds_alternative<std::nullptr_t>(v.data)) return "";
    if (const auto* b = std::get_if<bool>(&v.data)) return *b ? "1" : "0";
    if (const auto* d = std::get_if<double>(&v.data)) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%.12g", *d);
        return std::string(buf);
    }
    if (const auto* s = std::get_if<std::string>(&v.data)) return *s;
    return "";
}

bool buildTableFromJsonArray(const std::string& sheet_name,
                             const JsonValue::Array& arr,
                             DataTable& out_table) {
    if (arr.empty()) return false;
    std::vector<std::string> col_names;
    std::unordered_map<std::string, size_t> col_idx;

    for (const auto& item : arr) {
        const auto* obj = std::get_if<JsonValue::Object>(&item.data);
        if (!obj) return false;
        for (const auto& [k, _] : *obj) {
            if (!col_idx.contains(k)) {
                col_idx[k] = col_names.size();
                col_names.push_back(k);
            }
        }
    }
    if (col_names.empty()) return false;

    out_table = DataTable{};
    out_table.name = sheet_name;
    out_table.columns.resize(col_names.size());
    for (size_t c = 0; c < col_names.size(); ++c) {
        out_table.columns[c].name = col_names[c];
        out_table.columns[c].raw_values.resize(arr.size());
    }

    for (size_t r = 0; r < arr.size(); ++r) {
        const auto& obj = std::get<JsonValue::Object>(arr[r].data);
        for (const auto& [k, v] : obj) {
            out_table.columns[col_idx[k]].raw_values[r] = jsonScalarToString(v);
        }
    }

    out_table.inferTypesAndRoles();
    return true;
}

bool buildTableFromJsonColumnar(const std::string& sheet_name,
                                const JsonValue::Object& obj,
                                DataTable& out_table) {
    size_t max_rows = 0;
    for (const auto& [_, v] : obj) {
        const auto* arr = std::get_if<JsonValue::Array>(&v.data);
        if (!arr) return false;
        for (const auto& elem : *arr) {
            if (std::holds_alternative<JsonValue::Object>(elem.data) ||
                std::holds_alternative<JsonValue::Array>(elem.data)) {
                return false;
            }
        }
        max_rows = std::max(max_rows, arr->size());
    }
    if (obj.empty() || max_rows == 0) return false;

    out_table = DataTable{};
    out_table.name = sheet_name;
    out_table.columns.resize(obj.size());
    for (size_t c = 0; c < obj.size(); ++c) {
        out_table.columns[c].name = obj[c].first;
        out_table.columns[c].raw_values.resize(max_rows);
        const auto& arr = std::get<JsonValue::Array>(obj[c].second.data);
        for (size_t r = 0; r < arr.size(); ++r) {
            out_table.columns[c].raw_values[r] = jsonScalarToString(arr[r]);
        }
    }
    out_table.inferTypesAndRoles();
    return true;
}

} // namespace

char detectDelimiter(std::string_view content) noexcept {
    static constexpr std::array<char, 4> kCandidates = {',', '\t', ';', '|'};
    std::array<std::vector<int>, 4> counts_per_line;

    size_t line_start = 0;
    int lines_sampled = 0;
    while (line_start < content.size() && lines_sampled < 15) {
        size_t line_end = content.find('\n', line_start);
        if (line_end == std::string_view::npos) line_end = content.size();
        const std::string_view line = content.substr(line_start, line_end - line_start);
        line_start = (line_end < content.size()) ? line_end + 1 : content.size();

        if (trimWhitespace(line).empty()) continue;

        bool in_quotes = false;
        std::array<int, 4> line_counts = {0, 0, 0, 0};
        for (char c : line) {
            if (c == '"') {
                in_quotes = !in_quotes;
            } else if (!in_quotes) {
                for (size_t k = 0; k < kCandidates.size(); ++k) {
                    if (c == kCandidates[k]) ++line_counts[k];
                }
            }
        }
        for (size_t k = 0; k < kCandidates.size(); ++k) {
            counts_per_line[k].push_back(line_counts[k]);
        }
        ++lines_sampled;
    }

    char best_delim = ',';
    double best_score = -1.0;
    for (size_t k = 0; k < kCandidates.size(); ++k) {
        const auto& v = counts_per_line[k];
        if (v.empty()) continue;
        double mean = 0.0;
        for (int c : v) mean += static_cast<double>(c);
        mean /= static_cast<double>(v.size());
        if (mean < 0.5) continue;

        double var = 0.0;
        for (int c : v) {
            const double d = static_cast<double>(c) - mean;
            var += d * d;
        }
        var /= static_cast<double>(v.size());

        // Prefer delimiters that appear consistently across lines with low variance
        const double score = mean / (1.0 + var);
        if (score > best_score) {
            best_score = score;
            best_delim = kCandidates[k];
        }
    }

    return best_delim;
}

LoadResult parseDelimitedText(std::string_view content,
                              const std::string& source_name,
                              char delimiter_override) {
    LoadResult result;
    const std::string cleaned = stripUtf8Bom(content);
    if (trimWhitespace(cleaned).empty()) {
        result.error = "Input file is empty.";
        return result;
    }

    const char delim = (delimiter_override != '\0') ? delimiter_override : detectDelimiter(cleaned);
    const auto rows = parseDelimitedRows(cleaned, delim);
    if (rows.empty()) {
        result.error = "No rows could be parsed from delimited data.";
        return result;
    }

    DataTable table = buildTableFromRows("Sheet1", rows);
    if (table.empty()) {
        result.error = "Parsed table contains no data rows.";
        return result;
    }

    result.workbook.source_name = source_name;
    result.workbook.sheets.push_back(std::move(table));
    result.workbook.active_sheet_index = 0;
    return result;
}

LoadResult parseDelimitedFastParallel(std::string_view raw_view,
                                      const std::string& source_name,
                                      char delimiter_override) {
    LoadResult result;
    const std::string_view view = stripUtf8BomView(raw_view);
    if (view.empty()) {
        result.error = "Input file is empty.";
        return result;
    }

    // Detect delimiter from first 64 KB without copying the whole file
    const std::string_view head_sample = view.substr(0, std::min<size_t>(view.size(), 65536));
    const char delim = (delimiter_override != '\0') ? delimiter_override : detectDelimiter(head_sample);

    // Extract header + up to 256 sample rows to infer schema & column types cleanly
    size_t pos = 0;
    const size_t total_bytes = view.size();
    auto nextLine = [&](std::string_view& line_out) -> bool {
        while (pos < total_bytes) {
            const size_t nl = view.find('\n', pos);
            const size_t end = (nl == std::string_view::npos) ? total_bytes : nl;
            std::string_view ln = view.substr(pos, end - pos);
            pos = (nl == std::string_view::npos) ? total_bytes : (nl + 1);
            if (!ln.empty() && ln.back() == '\r') ln.remove_suffix(1);
            if (!trimView(ln).empty()) {
                line_out = ln;
                return true;
            }
        }
        return false;
    };

    std::string_view header_line;
    if (!nextLine(header_line)) {
        result.error = "Input file is empty.";
        return result;
    }
    const size_t data_start_offset = pos;

    // Sample first 256 data lines for schema inference
    std::vector<std::vector<std::string>> sample_rows;
    sample_rows.reserve(257);
    std::vector<std::string_view> fields;
    splitLineZeroCopy(header_line, delim, fields);
    {
        std::vector<std::string> hrow;
        hrow.reserve(fields.size());
        for (auto f : fields) hrow.emplace_back(f);
        sample_rows.push_back(std::move(hrow));
    }

    size_t sample_pos = data_start_offset;
    int sample_count = 0;
    while (sample_pos < total_bytes && sample_count < 256) {
        const size_t nl = view.find('\n', sample_pos);
        const size_t end = (nl == std::string_view::npos) ? total_bytes : nl;
        std::string_view ln = view.substr(sample_pos, end - sample_pos);
        sample_pos = (nl == std::string_view::npos) ? total_bytes : (nl + 1);
        if (!ln.empty() && ln.back() == '\r') ln.remove_suffix(1);
        if (trimView(ln).empty()) continue;

        // If any sampled line has an unbalanced quote (multi-line quoted cell), bail to RFC-4180 parser
        size_t q_cnt = 0;
        for (char ch : ln) if (ch == '"') ++q_cnt;
        if ((q_cnt & 1u) != 0) {
            return parseDelimitedText(view, source_name, delim);
        }

        splitLineZeroCopy(ln, delim, fields);
        std::vector<std::string> rvec;
        rvec.reserve(fields.size());
        for (auto f : fields) rvec.emplace_back(f);
        sample_rows.push_back(std::move(rvec));
        ++sample_count;
    }

    if (sample_rows.size() <= 1) {
        return parseDelimitedText(view, source_name, delim);
    }

    // Infer column names, types, and formatting flags from the 256-row sample
    DataTable schema = buildTableFromRows("Sheet1", sample_rows);
    if (schema.columns.empty()) {
        result.error = "Parsed table contains no columns.";
        return result;
    }
    const size_t num_cols = schema.columns.size();

    // Detect date order hint for any Date columns
    std::vector<DateOrderHint> date_hints(num_cols, DateOrderHint::Auto);
    for (size_t c = 0; c < num_cols; ++c) {
        if (schema.columns[c].type == ColumnType::Date) {
            int first_gt12 = 0, second_gt12 = 0, dot_cnt = 0;
            for (const auto& s : schema.columns[c].raw_values) {
                if (s.find('.') != std::string::npos) ++dot_cnt;
                int a = 0, b = 0, y = 0;
                if (std::sscanf(s.c_str(), "%d/%d/%d", &a, &b, &y) == 3 ||
                    std::sscanf(s.c_str(), "%d.%d.%d", &a, &b, &y) == 3) {
                    if (a > 12 && b <= 12) ++first_gt12;
                    if (b > 12 && a <= 12) ++second_gt12;
                }
            }
            if (first_gt12 > 0 && second_gt12 == 0) date_hints[c] = DateOrderHint::DMY;
            else if (second_gt12 > 0 && first_gt12 == 0) date_hints[c] = DateOrderHint::MDY;
            else if (dot_cnt > 0) date_hints[c] = DateOrderHint::DMY;
            else date_hints[c] = DateOrderHint::MDY;
        }
    }

    // Partition [data_start_offset, total_bytes) along exact newline boundaries for parallel workers
    const size_t data_bytes = total_bytes - data_start_offset;
    const size_t num_chunks = std::max<size_t>(
        1, std::min<size_t>(static_cast<size_t>(quant::hardwareWorkerCount()) * 2, data_bytes / 65536 + 1));

    std::vector<size_t> chunk_bounds;
    chunk_bounds.reserve(num_chunks + 1);
    chunk_bounds.push_back(data_start_offset);
    for (size_t k = 1; k < num_chunks; ++k) {
        const size_t approx = data_start_offset + (data_bytes * k) / num_chunks;
        if (approx <= chunk_bounds.back()) continue;
        const size_t nl = view.find('\n', approx);
        if (nl == std::string_view::npos || nl + 1 >= total_bytes) break;
        chunk_bounds.push_back(nl + 1);
    }
    chunk_bounds.push_back(total_bytes);
    const size_t actual_chunks = chunk_bounds.size() - 1;

    struct ChunkColumns {
        std::vector<std::vector<double>> num_cols;
        std::vector<std::vector<std::string>> txt_cols;
        size_t rows = 0;
    };
    std::vector<ChunkColumns> chunks(actual_chunks);

    // Multi-core parallel parse directly from zero-copy memory-mapped view into compact columnar vectors
    quant::parallelFor(0, actual_chunks, [&](size_t ci) {
        auto& cc = chunks[ci];
        cc.num_cols.resize(num_cols);
        cc.txt_cols.resize(num_cols);
        const size_t b0 = chunk_bounds[ci];
        const size_t b1 = chunk_bounds[ci + 1];
        const size_t est_rows = std::max<size_t>(16, (b1 - b0) / 40);
        for (size_t c = 0; c < num_cols; ++c) {
            if (schema.columns[c].type == ColumnType::Text) cc.txt_cols[c].reserve(est_rows);
            else cc.num_cols[c].reserve(est_rows);
        }

        std::vector<std::string_view> row_fields;
        row_fields.reserve(num_cols + 4);
        size_t p = b0;
        const double kNaN = std::numeric_limits<double>::quiet_NaN();

        while (p < b1) {
            const size_t nl = view.find('\n', p);
            const size_t end = (nl == std::string_view::npos || nl > b1) ? b1 : nl;
            std::string_view ln = view.substr(p, end - p);
            p = (end < b1) ? (end + 1) : b1;
            if (!ln.empty() && ln.back() == '\r') ln.remove_suffix(1);
            if (trimView(ln).empty()) continue;

            splitLineZeroCopy(ln, delim, row_fields);
            for (size_t c = 0; c < num_cols; ++c) {
                const std::string_view cell = (c < row_fields.size()) ? row_fields[c] : std::string_view{};
                const ColumnType ct = schema.columns[c].type;
                if (ct == ColumnType::Numeric) {
                    cc.num_cols[c].push_back(parseFastNumericView(cell));
                } else if (ct == ColumnType::Date) {
                    if (auto ts = parseDateString(cell, date_hints[c])) {
                        cc.num_cols[c].push_back(*ts);
                    } else {
                        const double ser = parseFastNumericView(cell);
                        if (std::isfinite(ser) && ser >= 20000.0 && ser <= 60000.0) {
                            cc.num_cols[c].push_back(excelSerialToUtcTimestamp(ser));
                        } else {
                            cc.num_cols[c].push_back(kNaN);
                        }
                    }
                } else {
                    cc.txt_cols[c].emplace_back(cell);
                }
            }
            ++cc.rows;
        }
    });

    size_t total_rows = 0;
    for (const auto& cc : chunks) total_rows += cc.rows;
    if (total_rows == 0) {
        result.error = "Parsed table contains no data rows.";
        return result;
    }

    DataTable table;
    table.name = "Sheet1";
    table.columns.resize(num_cols);
    for (size_t c = 0; c < num_cols; ++c) {
        auto& dst = table.columns[c];
        dst.name = schema.columns[c].name;
        dst.type = schema.columns[c].type;
        dst.role = schema.columns[c].role;
        dst.is_percent_formatted = schema.columns[c].is_percent_formatted;
        dst.is_currency_formatted = schema.columns[c].is_currency_formatted;

        if (dst.type == ColumnType::Text) {
            dst.compact_storage = false;
            dst.numeric_values.assign(total_rows, std::numeric_limits<double>::quiet_NaN());
            dst.raw_values.reserve(total_rows);
            for (auto& cc : chunks) {
                for (auto& s : cc.txt_cols[c]) dst.raw_values.push_back(std::move(s));
            }
        } else {
            // Compact zero-string columnar storage: 8 bytes/cell instead of 40+ bytes/cell
            dst.compact_storage = true;
            dst.numeric_values.reserve(total_rows);
            for (const auto& cc : chunks) {
                dst.numeric_values.insert(dst.numeric_values.end(), cc.num_cols[c].begin(), cc.num_cols[c].end());
            }
        }
    }

    table.assignDefaultRoles();
    result.workbook.source_name = source_name;
    result.workbook.sheets.push_back(std::move(table));
    result.workbook.active_sheet_index = 0;
    return result;
}

LoadResult parseJsonText(std::string_view content,
                         const std::string& source_name) {
    LoadResult result;
    const std::string cleaned = stripUtf8Bom(content);
    JsonValue root;
    std::string parse_err;
    JsonParser parser(cleaned);
    if (!parser.parse(root, parse_err)) {
        result.error = "JSON parse error: " + parse_err;
        return result;
    }

    result.workbook.source_name = source_name;

    if (const auto* arr = std::get_if<JsonValue::Array>(&root.data)) {
        DataTable table;
        if (!buildTableFromJsonArray("Data", *arr, table)) {
            result.error = "JSON array must contain objects with tabular fields.";
            return result;
        }
        result.workbook.sheets.push_back(std::move(table));
        return result;
    }

    if (const auto* obj = std::get_if<JsonValue::Object>(&root.data)) {
        // Case 1: Columnar object of scalar arrays {"Date": [...], "Close": [...]}
        DataTable columnar_table;
        if (buildTableFromJsonColumnar("Data", *obj, columnar_table)) {
            result.workbook.sheets.push_back(std::move(columnar_table));
            return result;
        }

        // Case 2: Multi-sheet wrapper {"SheetA": [{...}], "SheetB": [{...}]}
        for (const auto& [k, v] : *obj) {
            if (const auto* sub_arr = std::get_if<JsonValue::Array>(&v.data)) {
                DataTable t;
                if (buildTableFromJsonArray(k, *sub_arr, t)) {
                    result.workbook.sheets.push_back(std::move(t));
                }
            } else if (const auto* sub_obj = std::get_if<JsonValue::Object>(&v.data)) {
                DataTable t;
                if (buildTableFromJsonColumnar(k, *sub_obj, t)) {
                    result.workbook.sheets.push_back(std::move(t));
                }
            }
        }
        if (!result.workbook.sheets.empty()) {
            return result;
        }
    }

    result.error = "Unsupported JSON structure: expected array of objects or columnar object.";
    return result;
}

LoadResult loadXlsxFile(const std::string& filepath) {
    LoadResult result;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(filepath, ec) || ec) {
        result.error = "Excel file not found: " + filepath;
        return result;
    }

    try {
        OpenXLSX::XLDocument doc;
        doc.open(filepath);
        auto wb = doc.workbook();
        const auto sheet_names = wb.worksheetNames();

        result.workbook.source_name = std::filesystem::path(filepath).filename().string();
        result.workbook.source_path = filepath;

        for (const auto& sheet_name : sheet_names) {
            auto ws = wb.worksheet(sheet_name);
            const uint32_t row_count = ws.rowCount();
            const uint16_t col_count = ws.columnCount();
            if (row_count == 0 || col_count == 0) continue;

            std::vector<std::vector<std::string>> rows;
            rows.reserve(row_count);

            for (uint32_t r = 1; r <= row_count; ++r) {
                std::vector<std::string> row_vec;
                row_vec.resize(col_count);
                bool any_non_empty = false;
                for (uint16_t c = 1; c <= col_count; ++c) {
                    const auto cell = ws.cell(r, c);
                    const auto& val = cell.value();
                    std::string cell_str;
                    switch (val.type()) {
                        case OpenXLSX::XLValueType::String:
                            cell_str = val.get<std::string>();
                            break;
                        case OpenXLSX::XLValueType::Integer:
                            cell_str = std::to_string(val.get<int64_t>());
                            break;
                        case OpenXLSX::XLValueType::Float: {
                            char buf[64];
                            std::snprintf(buf, sizeof(buf), "%.12g", val.get<double>());
                            cell_str = buf;
                            break;
                        }
                        case OpenXLSX::XLValueType::Boolean:
                            cell_str = val.get<bool>() ? "1" : "0";
                            break;
                        case OpenXLSX::XLValueType::Empty:
                        case OpenXLSX::XLValueType::Error:
                        default:
                            break;
                    }
                    if (!cell_str.empty()) any_non_empty = true;
                    row_vec[static_cast<size_t>(c - 1)] = std::move(cell_str);
                }
                if (any_non_empty) {
                    rows.push_back(std::move(row_vec));
                }
            }

            if (!rows.empty()) {
                DataTable table = buildTableFromRows(sheet_name, rows);
                if (!table.empty()) {
                    result.workbook.sheets.push_back(std::move(table));
                }
            }
        }

        doc.close();

        if (result.workbook.sheets.empty()) {
            result.error = "No non-empty worksheets found in Excel workbook.";
        }
    } catch (const std::exception& ex) {
        result.error = std::string("Failed to read .xlsx file: ") + ex.what();
    }

    return result;
}

LoadResult loadWorkbookFromFile(const std::string& filepath) {
    LoadResult result;
    const std::filesystem::path p(filepath);
    std::error_code ec;
    if (!std::filesystem::is_regular_file(p, ec) || ec) {
        result.error = "File does not exist or is not a regular file: " + filepath;
        return result;
    }

    const std::string ext = toLowerAscii(p.extension().string());
    const std::string filename = p.filename().string();

    if (ext == ".xlsx") {
        return loadXlsxFile(filepath);
    }
    if (ext == ".dta") {
        return loadStataDtaFile(filepath);
    }

    // Zero-copy OS memory-mapped ingestion for delimited files (.csv / .tsv / .txt)
    if (ext != ".json") {
        MappedFileView mapped;
        std::string map_err;
        if (mapped.open(p, map_err)) {
            if (mapped.size() == 0) {
                result.error = "Input file is empty.";
                return result;
            }
            const char delim_override = (ext == ".tsv") ? '\t' : '\0';
            if (mapped.size() >= 256 * 1024) {
                result = parseDelimitedFastParallel(mapped.view(), filename, delim_override);
            } else {
                result = parseDelimitedText(mapped.view(), filename, delim_override);
            }
            if (result.ok()) {
                result.workbook.source_path = filepath;
            }
            return result;
        }
    }

    std::ifstream ifs(p, std::ios::binary);
    if (!ifs) {
        result.error = "Could not open file for reading: " + filepath;
        return result;
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    if (ifs.bad()) {
        result.error = "I/O error while reading file: " + filepath;
        return result;
    }
    const std::string content = oss.str();

    if (ext == ".json") {
        result = parseJsonText(content, filename);
    } else if (ext == ".tsv") {
        result = parseDelimitedText(content, filename, '\t');
    } else {
        result = parseDelimitedText(content, filename, '\0');
    }

    if (result.ok()) {
        result.workbook.source_path = filepath;
    }
    return result;
}

} // namespace fiskal::data
