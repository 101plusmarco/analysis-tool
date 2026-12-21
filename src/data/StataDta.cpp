#include "data/StataDta.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <vector>

namespace fiskal::data {

namespace {

constexpr uint16_t kStataByte   = 65530;
constexpr uint16_t kStataInt    = 65529;
constexpr uint16_t kStataLong   = 65528;
constexpr uint16_t kStataFloat  = 65527;
constexpr uint16_t kStataDouble = 65526;
constexpr uint16_t kStataStrL   = 32768;

// Stata sentinel thresholds for extended missing values (. through .z), which sort above +infinity in Stata
constexpr double kStataMissingDouble = 8.9884656743115795e307;
constexpr float  kStataMissingFloat  = 1.7014118e38f;
constexpr int8_t  kStataMissingByte  = 101;
constexpr int16_t kStataMissingInt   = 32741;
constexpr int32_t kStataMissingLong  = 2147483621;

template <typename T>
T readScalar(const uint8_t* ptr, bool swap_bytes) noexcept {
    std::array<uint8_t, sizeof(T)> buf{};
    if (swap_bytes) {
        for (size_t i = 0; i < sizeof(T); ++i) buf[i] = ptr[sizeof(T) - 1 - i];
    } else {
        std::memcpy(buf.data(), ptr, sizeof(T));
    }
    T val{};
    std::memcpy(&val, buf.data(), sizeof(T));
    return val;
}

template <typename T>
void writeLe(std::ostream& os, T val) {
    os.write(reinterpret_cast<const char*>(&val), static_cast<std::streamsize>(sizeof(T)));
}

bool findTagSpan(const std::vector<uint8_t>& buf,
                 const char* open_tag,
                 const char* close_tag,
                 size_t& content_begin,
                 size_t& content_end,
                 size_t search_from = 0) {
    const size_t open_len = std::strlen(open_tag);
    const size_t close_len = std::strlen(close_tag);
    if (search_from + open_len >= buf.size()) return false;

    const auto it_open = std::search(
        buf.begin() + static_cast<ptrdiff_t>(search_from), buf.end(),
        reinterpret_cast<const uint8_t*>(open_tag),
        reinterpret_cast<const uint8_t*>(open_tag) + open_len);
    if (it_open == buf.end()) return false;

    content_begin = static_cast<size_t>(std::distance(buf.begin(), it_open)) + open_len;
    const auto it_close = std::search(
        buf.begin() + static_cast<ptrdiff_t>(content_begin), buf.end(),
        reinterpret_cast<const uint8_t*>(close_tag),
        reinterpret_cast<const uint8_t*>(close_tag) + close_len);
    if (it_close == buf.end()) return false;

    content_end = static_cast<size_t>(std::distance(buf.begin(), it_close));
    return true;
}

std::string sanitizeStataVarName(const std::string& raw, size_t col_idx) {
    std::string out;
    out.reserve(32);
    for (char c : raw) {
        const unsigned char uc = static_cast<unsigned char>(c);
        if ((uc >= 'a' && uc <= 'z') || (uc >= 'A' && uc <= 'Z') || (uc >= '0' && uc <= '9') || c == '_') {
            out.push_back(c);
        } else {
            out.push_back('_');
        }
        if (out.size() >= 31) break;
    }
    if (out.empty() || (out[0] >= '0' && out[0] <= '9')) {
        out = "v" + std::to_string(col_idx + 1) + "_" + out;
        if (out.size() > 31) out.resize(31);
    }
    return out;
}

} // namespace

LoadResult loadStataDtaFile(const std::string& filepath) {
    LoadResult res;
    std::error_code ec;
    const std::filesystem::path p(filepath);
    if (!std::filesystem::is_regular_file(p, ec) || ec) {
        res.error = "Stata .dta file does not exist: " + filepath;
        return res;
    }

    std::ifstream ifs(p, std::ios::binary | std::ios::ate);
    if (!ifs) {
        res.error = "Could not open Stata .dta file: " + filepath;
        return res;
    }
    const std::streamsize fsz = ifs.tellg();
    if (fsz <= 32) {
        res.error = "Stata .dta file is empty or truncated.";
        return res;
    }
    ifs.seekg(0, std::ios::beg);
    std::vector<uint8_t> buf(static_cast<size_t>(fsz));
    if (!ifs.read(reinterpret_cast<char*>(buf.data()), fsz)) {
        res.error = "I/O error reading Stata .dta file.";
        return res;
    }

    // Verify <stata_dta> magic tag (formats 117, 118, 119)
    static constexpr const char* kMagic = "<stata_dta>";
    if (buf.size() < 11 || std::memcmp(buf.data(), kMagic, 11) != 0) {
        res.error = "Unsupported Stata .dta version (requires Stata 13+ format 117/118/119).";
        return res;
    }

    size_t rel_b = 0, rel_e = 0;
    if (!findTagSpan(buf, "<release>", "</release>", rel_b, rel_e) || rel_e - rel_b < 3) {
        res.error = "Malformed Stata .dta header: missing <release>.";
        return res;
    }
    const std::string rel_str(reinterpret_cast<const char*>(buf.data() + rel_b), rel_e - rel_b);
    const int release = std::atoi(rel_str.c_str());
    if (release != 117 && release != 118 && release != 119) {
        res.error = "Unsupported Stata .dta release: " + rel_str;
        return res;
    }

    size_t bo_b = 0, bo_e = 0;
    if (!findTagSpan(buf, "<byteorder>", "</byteorder>", bo_b, bo_e) || bo_e - bo_b < 3) {
        res.error = "Malformed Stata .dta header: missing <byteorder>.";
        return res;
    }
    const std::string bo_str(reinterpret_cast<const char*>(buf.data() + bo_b), 3);
    const bool file_big_endian = (bo_str == "MSF");
    const bool swap_bytes = file_big_endian; // Host is x86/ARM little-endian

    size_t k_b = 0, k_e = 0, n_b = 0, n_e = 0;
    if (!findTagSpan(buf, "<K>", "</K>", k_b, k_e) || !findTagSpan(buf, "<N>", "</N>", n_b, n_e)) {
        res.error = "Malformed Stata .dta header: missing <K> or <N>.";
        return res;
    }
    uint32_t K = 0;
    if (k_e - k_b == 2) K = readScalar<uint16_t>(buf.data() + k_b, swap_bytes);
    else if (k_e - k_b == 4) K = readScalar<uint32_t>(buf.data() + k_b, swap_bytes);
    else {
        res.error = "Invalid <K> field size in Stata .dta header.";
        return res;
    }

    uint64_t N = 0;
    if (n_e - n_b == 4) N = readScalar<uint32_t>(buf.data() + n_b, swap_bytes);
    else if (n_e - n_b == 8) N = readScalar<uint64_t>(buf.data() + n_b, swap_bytes);
    else {
        res.error = "Invalid <N> field size in Stata .dta header.";
        return res;
    }

    if (K == 0 || N == 0 || K > 100000 || N > 50000000ULL) {
        res.error = "Stata .dta has empty or out-of-range dimensions.";
        return res;
    }

    // Parse variable types
    size_t vt_b = 0, vt_e = 0;
    if (!findTagSpan(buf, "<variable_types>", "</variable_types>", vt_b, vt_e) ||
        vt_e - vt_b < static_cast<size_t>(K) * 2) {
        res.error = "Malformed <variable_types> block in Stata .dta.";
        return res;
    }
    std::vector<uint16_t> vtypes(K);
    for (uint32_t c = 0; c < K; ++c) {
        vtypes[c] = readScalar<uint16_t>(buf.data() + vt_b + static_cast<size_t>(c) * 2, swap_bytes);
    }

    // Parse variable names (33 bytes each in 117, 129 bytes each in 118/119)
    size_t vn_b = 0, vn_e = 0;
    if (!findTagSpan(buf, "<varnames>", "</varnames>", vn_b, vn_e)) {
        res.error = "Malformed <varnames> block in Stata .dta.";
        return res;
    }
    const size_t name_stride = (release == 117) ? 33 : 129;
    if (vn_e - vn_b < static_cast<size_t>(K) * name_stride) {
        res.error = "Truncated <varnames> block in Stata .dta.";
        return res;
    }

    DataTable table;
    table.name = "StataData";
    table.columns.resize(K);
    const size_t nrows = static_cast<size_t>(N);
    const bool use_compact = (static_cast<uint64_t>(K) * N >= 50000ULL);

    for (uint32_t c = 0; c < K; ++c) {
        const char* np = reinterpret_cast<const char*>(buf.data() + vn_b + static_cast<size_t>(c) * name_stride);
        size_t len = 0;
        while (len < name_stride && np[len] != '\0') ++len;
        std::string vname(np, len);
        if (vname.empty()) vname = "var" + std::to_string(c + 1);

        auto& col = table.columns[c];
        col.name = std::move(vname);
        const uint16_t vt = vtypes[c];
        const bool is_num = (vt == kStataByte || vt == kStataInt || vt == kStataLong ||
                             vt == kStataFloat || vt == kStataDouble);
        col.type = is_num ? ColumnType::Numeric : ColumnType::Text;
        col.numeric_values.assign(nrows, std::numeric_limits<double>::quiet_NaN());
        if (!is_num || !use_compact) {
            col.raw_values.resize(nrows);
            col.compact_storage = false;
        } else {
            col.compact_storage = true;
        }
    }

    // Parse <data> payload
    size_t data_b = 0, data_e = 0;
    if (!findTagSpan(buf, "<data>", "</data>", data_b, data_e)) {
        res.error = "Malformed <data> block in Stata .dta.";
        return res;
    }

    size_t row_stride = 0;
    for (uint32_t c = 0; c < K; ++c) {
        const uint16_t vt = vtypes[c];
        if (vt == kStataByte) row_stride += 1;
        else if (vt == kStataInt) row_stride += 2;
        else if (vt == kStataLong || vt == kStataFloat) row_stride += 4;
        else if (vt == kStataDouble || vt == kStataStrL) row_stride += 8;
        else if (vt >= 1 && vt <= 2045) row_stride += vt;
        else {
            res.error = "Unknown Stata variable type code: " + std::to_string(vt);
            return res;
        }
    }

    if (data_e - data_b < row_stride * nrows) {
        res.error = "Truncated <data> payload in Stata .dta.";
        return res;
    }

    const double kNaN = std::numeric_limits<double>::quiet_NaN();
    const uint8_t* ptr = buf.data() + data_b;
    for (size_t r = 0; r < nrows; ++r) {
        for (uint32_t c = 0; c < K; ++c) {
            auto& col = table.columns[c];
            const uint16_t vt = vtypes[c];
            if (vt == kStataByte) {
                const int8_t v = readScalar<int8_t>(ptr, false);
                ptr += 1;
                col.numeric_values[r] = (v >= kStataMissingByte) ? kNaN : static_cast<double>(v);
            } else if (vt == kStataInt) {
                const int16_t v = readScalar<int16_t>(ptr, swap_bytes);
                ptr += 2;
                col.numeric_values[r] = (v >= kStataMissingInt) ? kNaN : static_cast<double>(v);
            } else if (vt == kStataLong) {
                const int32_t v = readScalar<int32_t>(ptr, swap_bytes);
                ptr += 4;
                col.numeric_values[r] = (v >= kStataMissingLong) ? kNaN : static_cast<double>(v);
            } else if (vt == kStataFloat) {
                const float v = readScalar<float>(ptr, swap_bytes);
                ptr += 4;
                col.numeric_values[r] = (!std::isfinite(v) || v >= kStataMissingFloat) ? kNaN : static_cast<double>(v);
            } else if (vt == kStataDouble) {
                const double v = readScalar<double>(ptr, swap_bytes);
                ptr += 8;
                col.numeric_values[r] = (!std::isfinite(v) || v >= kStataMissingDouble) ? kNaN : v;
            } else if (vt == kStataStrL) {
                ptr += 8;
                if (!col.raw_values.empty()) col.raw_values[r].clear();
            } else {
                const char* sp = reinterpret_cast<const char*>(ptr);
                size_t slen = 0;
                while (slen < vt && sp[slen] != '\0') ++slen;
                if (!col.raw_values.empty()) col.raw_values[r].assign(sp, slen);
                ptr += vt;
            }

            if (col.type == ColumnType::Numeric && !col.compact_storage && std::isfinite(col.numeric_values[r])) {
                char nbuf[64];
                std::snprintf(nbuf, sizeof(nbuf), "%.8g", col.numeric_values[r]);
                col.raw_values[r] = nbuf;
            }
        }
    }

    // Re-check text columns for ISO dates so time-series Stata exports work seamlessly
    for (auto& col : table.columns) {
        if (col.type == ColumnType::Text && !col.raw_values.empty()) {
            size_t non_empty = 0, date_hits = 0;
            const size_t lim = std::min<size_t>(nrows, 200);
            for (size_t i = 0; i < lim; ++i) {
                if (isMissingToken(col.raw_values[i])) continue;
                ++non_empty;
                if (parseDateString(col.raw_values[i]).has_value()) ++date_hits;
            }
            if (non_empty > 0 && static_cast<double>(date_hits) / static_cast<double>(non_empty) >= 0.85) {
                col.type = ColumnType::Date;
                for (size_t i = 0; i < nrows; ++i) {
                    if (auto ts = parseDateString(col.raw_values[i])) col.numeric_values[i] = *ts;
                }
            }
        }
    }

    table.assignDefaultRoles();
    res.workbook.source_name = p.filename().string();
    res.workbook.source_path = filepath;
    res.workbook.sheets.push_back(std::move(table));
    res.workbook.active_sheet_index = 0;
    return res;
}

bool exportTableToStataDta(const DataTable& table,
                           const std::string& filepath,
                           std::string& error_out) {
    if (table.empty()) {
        error_out = "Cannot export an empty table to Stata .dta.";
        return false;
    }

    const size_t K = table.columns.size();
    const size_t N = table.rowCount();
    if (K > 32767) {
        error_out = "Stata .dta 118 supports at most 32,767 variables.";
        return false;
    }

    std::vector<uint16_t> vtypes(K, kStataDouble);
    for (size_t c = 0; c < K; ++c) {
        const auto& col = table.columns[c];
        if (col.type == ColumnType::Numeric) {
            vtypes[c] = kStataDouble;
        } else {
            size_t max_len = 1;
            for (size_t r = 0; r < N; ++r) {
                const std::string s = col.displayValue(r);
                max_len = std::max(max_len, std::min<size_t>(s.size(), 2045));
            }
            vtypes[c] = static_cast<uint16_t>(max_len);
        }
    }

    try {
        std::ofstream ofs(filepath, std::ios::binary | std::ios::trunc);
        if (!ofs) {
            error_out = "Could not open file for Stata .dta export: " + filepath;
            return false;
        }

        auto tellPos = [&]() -> uint64_t {
            return static_cast<uint64_t>(ofs.tellp());
        };

        std::array<uint64_t, 14> map_offsets{};
        map_offsets[0] = tellPos(); // <stata_dta>
        ofs.write("<stata_dta>", 11);

        ofs.write("<header>", 8);
        ofs.write("<release>118</release>", 22);
        ofs.write("<byteorder>LSF</byteorder>", 26);
        ofs.write("<K>", 3);
        writeLe<uint16_t>(ofs, static_cast<uint16_t>(K));
        ofs.write("</K>", 4);
        ofs.write("<N>", 3);
        writeLe<uint64_t>(ofs, static_cast<uint64_t>(N));
        ofs.write("</N>", 4);
        ofs.write("<label>", 7);
        writeLe<uint16_t>(ofs, 0);
        ofs.write("</label>", 8);
        ofs.write("<timestamp>", 11);
        writeLe<uint8_t>(ofs, 0);
        ofs.write("</timestamp>", 12);
        ofs.write("</header>", 9);

        map_offsets[1] = tellPos();
        ofs.write("<map>", 5);
        const uint64_t map_data_pos = tellPos();
        for (int i = 0; i < 14; ++i) writeLe<uint64_t>(ofs, 0);
        ofs.write("</map>", 6);

        map_offsets[2] = tellPos();
        ofs.write("<variable_types>", 16);
        for (size_t c = 0; c < K; ++c) writeLe<uint16_t>(ofs, vtypes[c]);
        ofs.write("</variable_types>", 17);

        map_offsets[3] = tellPos();
        ofs.write("<varnames>", 10);
        for (size_t c = 0; c < K; ++c) {
            std::array<char, 129> nbuf{};
            const std::string sname = sanitizeStataVarName(table.columns[c].name, c);
            std::memcpy(nbuf.data(), sname.data(), std::min<size_t>(sname.size(), 128));
            ofs.write(nbuf.data(), 129);
        }
        ofs.write("</varnames>", 11);

        map_offsets[4] = tellPos();
        ofs.write("<sortlist>", 10);
        for (size_t c = 0; c <= K; ++c) writeLe<int16_t>(ofs, 0);
        ofs.write("</sortlist>", 11);

        map_offsets[5] = tellPos();
        ofs.write("<formats>", 9);
        for (size_t c = 0; c < K; ++c) {
            std::array<char, 57> fbuf{};
            const std::string fmt = (vtypes[c] == kStataDouble) ? "%10.0g" : ("%" + std::to_string(vtypes[c]) + "s");
            std::memcpy(fbuf.data(), fmt.data(), std::min<size_t>(fmt.size(), 56));
            ofs.write(fbuf.data(), 57);
        }
        ofs.write("</formats>", 10);

        map_offsets[6] = tellPos();
        ofs.write("<value_label_names>", 19);
        std::array<char, 129> empty129{};
        for (size_t c = 0; c < K; ++c) ofs.write(empty129.data(), 129);
        ofs.write("</value_label_names>", 20);

        map_offsets[7] = tellPos();
        ofs.write("<variable_labels>", 17);
        std::array<char, 321> empty321{};
        for (size_t c = 0; c < K; ++c) ofs.write(empty321.data(), 321);
        ofs.write("</variable_labels>", 18);

        map_offsets[8] = tellPos();
        ofs.write("<characteristics></characteristics>", 35);

        map_offsets[9] = tellPos();
        ofs.write("<data>", 6);
        std::vector<char> str_scratch;
        for (size_t r = 0; r < N; ++r) {
            for (size_t c = 0; c < K; ++c) {
                const auto& col = table.columns[c];
                if (vtypes[c] == kStataDouble) {
                    const double v = (r < col.numeric_values.size() && std::isfinite(col.numeric_values[r]))
                                         ? col.numeric_values[r]
                                         : kStataMissingDouble;
                    writeLe<double>(ofs, v);
                } else {
                    const size_t slen = vtypes[c];
                    str_scratch.assign(slen, '\0');
                    const std::string s = col.displayValue(r);
                    const size_t cp = std::min(slen, s.size());
                    if (cp > 0) std::memcpy(str_scratch.data(), s.data(), cp);
                    ofs.write(str_scratch.data(), static_cast<std::streamsize>(slen));
                }
            }
        }
        ofs.write("</data>", 7);

        map_offsets[10] = tellPos();
        ofs.write("<strls></strls>", 15);
        map_offsets[11] = tellPos();
        ofs.write("<value_labels></value_labels>", 29);
        map_offsets[12] = tellPos();
        ofs.write("</stata_dta>", 12);
        map_offsets[13] = tellPos();

        // Backpatch exact 14-entry <map> table
        ofs.seekp(static_cast<std::streamoff>(map_data_pos), std::ios::beg);
        for (int i = 0; i < 14; ++i) writeLe<uint64_t>(ofs, map_offsets[static_cast<size_t>(i)]);
        ofs.flush();
        if (!ofs) {
            error_out = "I/O error writing Stata .dta file: " + filepath;
            return false;
        }
        return true;
    } catch (const std::exception& ex) {
        error_out = std::string("Stata .dta export failed: ") + ex.what();
        return false;
    }
}

} // namespace fiskal::data
