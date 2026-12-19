#include "data/Exporters.h"

#include <OpenXLSX.hpp>

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace fiskal::data {

namespace {

std::string escapeCsvCell(const std::string& s) {
    bool needs_quotes = false;
    for (char c : s) {
        if (c == ',' || c == '"' || c == '\n' || c == '\r') {
            needs_quotes = true;
            break;
        }
    }
    if (!needs_quotes) return s;
    std::string out;
    out.reserve(s.size() + 2);
    out.push_back('"');
    for (char c : s) {
        if (c == '"') out.push_back('"');
        out.push_back(c);
    }
    out.push_back('"');
    return out;
}

std::string escapeMarkdownCell(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c == '|') out += "\\|";
        else if (c == '\r' || c == '\n') out.push_back(' ');
        else out.push_back(c);
    }
    return out;
}

std::string escapeHtml(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            default:  out.push_back(c); break;
        }
    }
    return out;
}

std::string fmtVal(double v, int prec = 4) {
    if (!std::isfinite(v)) return "N/A";
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.*f", prec, v);
    return std::string(buf);
}

void ensureParentDir(const std::string& filepath) {
    const auto parent = std::filesystem::path(filepath).parent_path();
    if (!parent.empty() && !std::filesystem::exists(parent)) {
        std::filesystem::create_directories(parent);
    }
}

} // namespace

bool exportTableToCsv(const DataTable& table,
                      const std::string& filepath,
                      std::string& error_out) {
    error_out.clear();
    if (table.empty()) {
        error_out = "Cannot export an empty table to CSV.";
        return false;
    }

    try {
        ensureParentDir(filepath);
        std::ofstream ofs(filepath, std::ios::binary);
        if (!ofs) {
            error_out = "Unable to open output file for CSV export: " + filepath;
            return false;
        }

        // Header row
        for (size_t c = 0; c < table.columns.size(); ++c) {
            if (c > 0) ofs << ',';
            ofs << escapeCsvCell(table.columns[c].name);
        }
        ofs << "\n";

        // Data rows
        const size_t rows = table.rowCount();
        for (size_t r = 0; r < rows; ++r) {
            for (size_t c = 0; c < table.columns.size(); ++c) {
                if (c > 0) ofs << ',';
                const auto& col = table.columns[c];
                if (col.type == ColumnType::Numeric && std::isfinite(col.numeric_values[r])) {
                    char buf[64];
                    std::snprintf(buf, sizeof(buf), "%.10g", col.numeric_values[r]);
                    ofs << buf;
                } else if (col.type == ColumnType::Date && std::isfinite(col.numeric_values[r])) {
                    ofs << formatUtcDateTime(col.numeric_values[r]);
                } else {
                    ofs << escapeCsvCell(col.displayValue(r));
                }
            }
            ofs << "\n";
        }
        ofs.flush();
        if (!ofs) {
            error_out = "I/O error while writing CSV file: " + filepath;
            return false;
        }
        return true;
    } catch (const std::exception& ex) {
        error_out = std::string("CSV export failed: ") + ex.what();
        return false;
    }
}

bool exportReportToXlsx(const DataTable& table,
                        const quant::DatasetHealthReport& health,
                        const std::string& filepath,
                        const std::string& source_name,
                        std::string& error_out) {
    error_out.clear();
    if (table.empty()) {
        error_out = "Cannot export an empty dataset to .xlsx.";
        return false;
    }

    try {
        ensureParentDir(filepath);
        OpenXLSX::XLDocument doc;
        doc.create(filepath, true);
        auto wb = doc.workbook();

        // Rename default sheet to Summary_Stats
        const auto existing_names = wb.worksheetNames();
        if (!existing_names.empty()) {
            wb.worksheet(existing_names.front()).setName("Summary_Stats");
        } else {
            wb.addWorksheet("Summary_Stats");
        }
        wb.addWorksheet("Working_Data");

        // Sheet 1: Summary_Stats
        auto ws_sum = wb.worksheet("Summary_Stats");
        ws_sum.cell(1, 1).value() = "Fiskal's Analysis Tool - Quantitative Summary Report";
        ws_sum.cell(2, 1).value() = "Source Dataset";
        ws_sum.cell(2, 2).value() = source_name;
        ws_sum.cell(3, 1).value() = "Active Sheet";
        ws_sum.cell(3, 2).value() = table.name;
        ws_sum.cell(4, 1).value() = "Dimensions (Rows x Cols)";
        ws_sum.cell(4, 2).value() = std::to_string(health.row_count) + " x " + std::to_string(health.col_count);
        ws_sum.cell(5, 1).value() = "Completeness (%)";
        ws_sum.cell(5, 2).value() = health.completeness_pct;
        ws_sum.cell(6, 1).value() = "Date Range / Frequency";
        ws_sum.cell(6, 2).value() = health.date_start.empty()
                                        ? "N/A"
                                        : (health.date_start + " to " + health.date_end + " (" + health.inferred_frequency + ")");

        const std::vector<std::string> headers = {
            "Column", "Valid N", "Missing", "Mean", "Median", "Std Dev",
            "Skewness", "Excess Kurtosis", "Min", "P25", "P75", "Max",
            "Jarque-Bera", "JB p-Value", "Student-t df", "Outliers (IQR)"
        };
        const uint32_t header_row = 8;
        for (size_t c = 0; c < headers.size(); ++c) {
            ws_sum.cell(header_row, static_cast<uint16_t>(c + 1)).value() = headers[c];
        }

        uint32_t r = header_row + 1;
        for (const auto& st : health.numeric_stats) {
            ws_sum.cell(r, 1).value() = st.column_name;
            ws_sum.cell(r, 2).value() = static_cast<int64_t>(st.valid_count);
            ws_sum.cell(r, 3).value() = static_cast<int64_t>(st.missing_count);
            if (std::isfinite(st.mean)) ws_sum.cell(r, 4).value() = st.mean;
            if (std::isfinite(st.median)) ws_sum.cell(r, 5).value() = st.median;
            if (std::isfinite(st.std_dev)) ws_sum.cell(r, 6).value() = st.std_dev;
            if (std::isfinite(st.skewness)) ws_sum.cell(r, 7).value() = st.skewness;
            if (std::isfinite(st.excess_kurtosis)) ws_sum.cell(r, 8).value() = st.excess_kurtosis;
            if (std::isfinite(st.min_val)) ws_sum.cell(r, 9).value() = st.min_val;
            if (std::isfinite(st.quantiles.p25)) ws_sum.cell(r, 10).value() = st.quantiles.p25;
            if (std::isfinite(st.quantiles.p75)) ws_sum.cell(r, 11).value() = st.quantiles.p75;
            if (std::isfinite(st.max_val)) ws_sum.cell(r, 12).value() = st.max_val;
            if (std::isfinite(st.jarque_bera_stat)) ws_sum.cell(r, 13).value() = st.jarque_bera_stat;
            if (std::isfinite(st.jarque_bera_pvalue)) ws_sum.cell(r, 14).value() = st.jarque_bera_pvalue;
            if (st.distribution.student_t.converged) ws_sum.cell(r, 15).value() = st.distribution.student_t.df;
            ws_sum.cell(r, 16).value() = static_cast<int64_t>(st.outlier_count_iqr);
            ++r;
        }

        // Sheet 2: Working_Data
        auto ws_data = wb.worksheet("Working_Data");
        for (size_t c = 0; c < table.columns.size(); ++c) {
            ws_data.cell(1, static_cast<uint16_t>(c + 1)).value() = table.columns[c].name;
        }
        const size_t nrows = table.rowCount();
        for (size_t row = 0; row < nrows; ++row) {
            const uint32_t xl_row = static_cast<uint32_t>(row + 2);
            for (size_t c = 0; c < table.columns.size(); ++c) {
                const auto& col = table.columns[c];
                const uint16_t xl_col = static_cast<uint16_t>(c + 1);
                if (col.type == ColumnType::Numeric && std::isfinite(col.numeric_values[row])) {
                    ws_data.cell(xl_row, xl_col).value() = col.numeric_values[row];
                } else if (col.type == ColumnType::Date && std::isfinite(col.numeric_values[row])) {
                    ws_data.cell(xl_row, xl_col).value() = formatUtcDateTime(col.numeric_values[row]);
                } else {
                    const std::string cell = col.displayValue(row);
                    if (!cell.empty()) {
                        ws_data.cell(xl_row, xl_col).value() = cell;
                    }
                }
            }
        }

        doc.save();
        doc.close();
        return true;
    } catch (const std::exception& ex) {
        error_out = std::string("Excel (.xlsx) export failed: ") + ex.what();
        return false;
    }
}

bool exportTearsheetToMarkdown(const DataTable& table,
                               const quant::DatasetHealthReport& health,
                               const std::string& filepath,
                               const std::string& source_name,
                               std::string& error_out) {
    error_out.clear();
    try {
        ensureParentDir(filepath);
        std::ofstream ofs(filepath, std::ios::binary);
        if (!ofs) {
            error_out = "Unable to write Markdown tearsheet: " + filepath;
            return false;
        }

        ofs << "# Fiskal's Analysis Tool - Analytical Tearsheet\n\n";
        ofs << "- **Source:** " << source_name << "\n";
        ofs << "- **Sheet:** " << table.name << "\n";
        ofs << "- **Shape:** " << health.row_count << " rows x " << health.col_count << " columns\n";
        ofs << "- **Completeness:** " << fmtVal(health.completeness_pct, 2) << "% ("
            << health.missing_cells << " missing cells)\n";
        if (!health.date_start.empty()) {
            ofs << "- **Date Coverage:** " << health.date_start << " to " << health.date_end
                << " (" << health.inferred_frequency << ")\n";
        }
        ofs << "\n## Descriptive Statistics & Normality Diagnostics\n\n";
        ofs << "| Column | Valid N | Mean | Median | Std Dev | Skew | Ex. Kurt | JB Stat | JB p-Val | Student-t df | IQR Outliers |\n";
        ofs << "|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|\n";
        for (const auto& st : health.numeric_stats) {
            ofs << "| " << escapeMarkdownCell(st.column_name)
                << " | " << st.valid_count
                << " | " << fmtVal(st.mean)
                << " | " << fmtVal(st.median)
                << " | " << fmtVal(st.std_dev)
                << " | " << fmtVal(st.skewness, 3)
                << " | " << fmtVal(st.excess_kurtosis, 3)
                << " | " << fmtVal(st.jarque_bera_stat, 2)
                << " | " << fmtVal(st.jarque_bera_pvalue, 4)
                << " | " << (st.distribution.student_t.converged ? fmtVal(st.distribution.student_t.df, 2) : "N/A")
                << " | " << st.outlier_count_iqr << " |\n";
        }

        ofs << "\n## Quantile Distribution\n\n";
        ofs << "| Column | Min | P05 | P25 | P50 | P75 | P95 | Max |\n";
        ofs << "|---|---:|---:|---:|---:|---:|---:|---:|\n";
        for (const auto& st : health.numeric_stats) {
            ofs << "| " << escapeMarkdownCell(st.column_name)
                << " | " << fmtVal(st.min_val)
                << " | " << fmtVal(st.quantiles.p05)
                << " | " << fmtVal(st.quantiles.p25)
                << " | " << fmtVal(st.quantiles.p50)
                << " | " << fmtVal(st.quantiles.p75)
                << " | " << fmtVal(st.quantiles.p95)
                << " | " << fmtVal(st.max_val) << " |\n";
        }

        ofs.flush();
        if (!ofs) {
            error_out = "I/O error while writing Markdown tearsheet: " + filepath;
            return false;
        }
        return true;
    } catch (const std::exception& ex) {
        error_out = std::string("Markdown export failed: ") + ex.what();
        return false;
    }
}

bool exportTearsheetToHtml(const DataTable& table,
                           const quant::DatasetHealthReport& health,
                           const std::string& filepath,
                           const std::string& source_name,
                           std::string& error_out) {
    error_out.clear();
    try {
        ensureParentDir(filepath);
        std::ofstream ofs(filepath, std::ios::binary);
        if (!ofs) {
            error_out = "Unable to write HTML tearsheet: " + filepath;
            return false;
        }

        ofs << R"(<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<title>Fiskal's Analysis Tool - Analytical Tearsheet</title>
<style>
  body { background:#0C0F14; color:#E5EAF2; font-family:Inter,Segoe UI,system-ui,sans-serif; margin:32px; }
  h1 { color:#F8FAFC; font-size:22px; margin-bottom:4px; }
  .subtitle { color:#94A3B8; font-size:13px; margin-bottom:24px; }
  .kpi-grid { display:grid; grid-template-columns:repeat(4,1fr); gap:12px; margin-bottom:24px; }
  .card { background:#131720; border:1px solid #1C222E; border-radius:6px; padding:14px 16px; }
  .card-label { color:#94A3B8; font-size:11px; text-transform:uppercase; letter-spacing:0.06em; }
  .card-val { color:#4F8CFF; font-family:JetBrains Mono,Consolas,monospace; font-size:20px; margin-top:6px; }
  h2 { color:#E2E8F0; font-size:15px; border-bottom:1px solid #1C222E; padding-bottom:6px; margin-top:26px; }
  table { width:100%; border-collapse:collapse; font-size:12px; background:#131720; border:1px solid #1C222E; }
  th { background:#171C28; color:#94A3B8; text-align:right; padding:8px 10px; border-bottom:1px solid #1C222E; font-weight:600; }
  th:first-child, td:first-child { text-align:left; }
  td { padding:7px 10px; border-bottom:1px solid #1C222E; text-align:right; font-family:JetBrains Mono,Consolas,monospace; }
  tr:hover { background:#181E2B; }
  .badge-warn { color:#F43F5E; }
  .badge-ok { color:#2DD4BF; }
</style>
</head>
<body>
<h1>Fiskal's Analysis Tool - Quantitative Tearsheet</h1>
)";
        ofs << "<div class=\"subtitle\">Source: " << escapeHtml(source_name)
            << " &middot; Sheet: " << escapeHtml(table.name) << "</div>\n";

        ofs << "<div class=\"kpi-grid\">\n"
            << "<div class=\"card\"><div class=\"card-label\">Observations</div><div class=\"card-val\">"
            << health.row_count << "</div></div>\n"
            << "<div class=\"card\"><div class=\"card-label\">Columns</div><div class=\"card-val\">"
            << health.col_count << "</div></div>\n"
            << "<div class=\"card\"><div class=\"card-label\">Completeness</div><div class=\"card-val\">"
            << fmtVal(health.completeness_pct, 2) << "%</div></div>\n"
            << "<div class=\"card\"><div class=\"card-label\">Frequency</div><div class=\"card-val\">"
            << escapeHtml(health.inferred_frequency) << "</div></div>\n"
            << "</div>\n";

        ofs << "<h2>Descriptive Statistics &amp; Normality Tests</h2>\n"
            << "<table><thead><tr>"
            << "<th>Column</th><th>Valid N</th><th>Mean</th><th>Median</th><th>Std Dev</th>"
            << "<th>Skew</th><th>Ex. Kurt</th><th>JB Stat</th><th>JB p-Val</th><th>t-df</th><th>Outliers</th>"
            << "</tr></thead><tbody>\n";

        for (const auto& st : health.numeric_stats) {
            ofs << "<tr><td>" << escapeHtml(st.column_name) << "</td>"
                << "<td>" << st.valid_count << "</td>"
                << "<td>" << fmtVal(st.mean) << "</td>"
                << "<td>" << fmtVal(st.median) << "</td>"
                << "<td>" << fmtVal(st.std_dev) << "</td>"
                << "<td>" << fmtVal(st.skewness, 3) << "</td>"
                << "<td>" << fmtVal(st.excess_kurtosis, 3) << "</td>"
                << "<td>" << fmtVal(st.jarque_bera_stat, 2) << "</td>"
                << "<td class=\"" << (st.reject_normality_5pct ? "badge-warn" : "badge-ok") << "\">"
                << fmtVal(st.jarque_bera_pvalue, 4) << "</td>"
                << "<td>" << (st.distribution.student_t.converged ? fmtVal(st.distribution.student_t.df, 2) : "N/A") << "</td>"
                << "<td>" << st.outlier_count_iqr << "</td></tr>\n";
        }
        ofs << "</tbody></table>\n</body></html>\n";
        ofs.flush();
        if (!ofs) {
            error_out = "I/O error while writing HTML tearsheet: " + filepath;
            return false;
        }
        return true;
    } catch (const std::exception& ex) {
        error_out = std::string("HTML export failed: ") + ex.what();
        return false;
    }
}

} // namespace fiskal::data
