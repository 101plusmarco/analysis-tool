#include "data/Dataset.h"
#include "data/Exporters.h"
#include "data/GoogleSheetsFetcher.h"
#include "data/Parsers.h"
#include "data/SampleDatasets.h"
#include "data/Transforms.h"
#include "quant/DescriptiveStats.h"
#include "quant/WorkerPool.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_failures = 0;

void expect(bool cond, const char* expr, const char* file, int line) {
    if (!cond) {
        std::cerr << "[FAIL] " << file << ":" << line << " -> " << expr << "\n";
        ++g_failures;
    }
}

void expectNear(double actual, double expected, double tol, const char* label, const char* file, int line) {
    if (!std::isfinite(actual) || std::abs(actual - expected) > tol) {
        std::cerr << "[FAIL] " << file << ":" << line << " -> " << label
                  << " expected=" << expected << " actual=" << actual << " tol=" << tol << "\n";
        ++g_failures;
    }
}

#define EXPECT(cond) expect((cond), #cond, __FILE__, __LINE__)
#define EXPECT_NEAR(a, e, tol) expectNear((a), (e), (tol), #a, __FILE__, __LINE__)

void testFinancialNumberAndDateParsing() {
    using namespace fiskal::data;

    auto p1 = parseFinancialNumber("$1,240.50");
    EXPECT(p1.ok && p1.is_currency && !p1.is_percent);
    EXPECT_NEAR(p1.value, 1240.50, 1e-9);

    auto p2 = parseFinancialNumber("(320.00)");
    EXPECT(p2.ok);
    EXPECT_NEAR(p2.value, -320.0, 1e-9);

    auto p3 = parseFinancialNumber("($1,045.25)");
    EXPECT(p3.ok && p3.is_currency);
    EXPECT_NEAR(p3.value, -1045.25, 1e-9);

    auto p4 = parseFinancialNumber("4.2%");
    EXPECT(p4.ok && p4.is_percent);
    EXPECT_NEAR(p4.value, 0.042, 1e-9);

    auto p5 = parseFinancialNumber("NA");
    EXPECT(!p5.ok && std::isnan(p5.value));

    auto d_iso = parseDateString("2024-03-15");
    auto d_us = parseDateString("03/15/2024", DateOrderHint::MDY);
    auto d_eu = parseDateString("15.03.2024", DateOrderHint::DMY);
    EXPECT(d_iso.has_value() && d_us.has_value() && d_eu.has_value());
    EXPECT_NEAR(*d_iso, *d_us, 1e-6);
    EXPECT_NEAR(*d_iso, *d_eu, 1e-6);
    EXPECT(formatUtcDate(*d_iso) == "2024-03-15");

    // Excel serial date for 2024-03-15 is 45366
    const double ts_excel = excelSerialToUtcTimestamp(45366.0);
    EXPECT(formatUtcDate(ts_excel) == "2024-03-15");
    EXPECT_NEAR(utcTimestampToExcelSerial(ts_excel), 45366.0, 1e-9);

    auto d_q = parseDateString("2024Q2");
    EXPECT(d_q.has_value() && formatUtcDate(*d_q) == "2024-06-30");
}

void testDelimitedAndJsonParsers() {
    using namespace fiskal::data;

    const std::string semi_csv =
        "Date;Revenue;Margin;Note\n"
        "2024-01-31;$1,200.00;42.5%;\"Q1, initial\"\n"
        "2024-02-29;($150.50);-5.0%;Adjustment\n"
        "2024-03-31;NA;10.0%;Missing rev\n";

    EXPECT(detectDelimiter(semi_csv) == ';');
    LoadResult r_csv = parseDelimitedText(semi_csv, "test.csv");
    EXPECT(r_csv.ok());
    const auto* t = r_csv.workbook.activeSheet();
    EXPECT(t != nullptr && t->rowCount() == 3 && t->colCount() == 4);
    EXPECT(t->columns[0].type == ColumnType::Date);
    EXPECT(t->columns[1].type == ColumnType::Numeric && t->columns[1].is_currency_formatted);
    EXPECT(t->columns[2].type == ColumnType::Numeric && t->columns[2].is_percent_formatted);
    EXPECT(t->columns[3].type == ColumnType::Text);
    EXPECT_NEAR(t->columns[1].numeric_values[0], 1200.0, 1e-9);
    EXPECT_NEAR(t->columns[1].numeric_values[1], -150.5, 1e-9);
    EXPECT(std::isnan(t->columns[1].numeric_values[2]));
    EXPECT_NEAR(t->columns[2].numeric_values[0], 0.425, 1e-9);
    EXPECT(t->columns[3].raw_values[0] == "Q1, initial");

    const std::string json_arr =
        R"([{"Date":"2024-01-01","Price":100.5},{"Date":"2024-01-02","Price":102.0}])";
    LoadResult r_json = parseJsonText(json_arr, "test.json");
    EXPECT(r_json.ok());
    EXPECT(r_json.workbook.activeSheet()->rowCount() == 2);
    EXPECT_NEAR(r_json.workbook.activeSheet()->columns[1].numeric_values[1], 102.0, 1e-9);

    const std::string json_col =
        R"({"Date":["2024-01-01","2024-01-02"],"Val":[10,20]})";
    LoadResult r_col = parseJsonText(json_col, "col.json");
    EXPECT(r_col.ok());
    EXPECT_NEAR(r_col.workbook.activeSheet()->columns[1].numeric_values[0], 10.0, 1e-9);
}

void testGoogleSheetsUrlRewrite() {
    using namespace fiskal::data;

    const std::string u1 = "https://docs.google.com/spreadsheets/d/1AbCdEfGhIjKlMnOpQrStUvWxYz/edit#gid=98765";
    EXPECT(rewriteGoogleSheetsUrl(u1) ==
           "https://docs.google.com/spreadsheets/d/1AbCdEfGhIjKlMnOpQrStUvWxYz/export?format=csv&gid=98765");

    const std::string u2 = "https://docs.google.com/spreadsheets/d/SHEET123/edit?usp=sharing";
    EXPECT(rewriteGoogleSheetsUrl(u2) ==
           "https://docs.google.com/spreadsheets/d/SHEET123/export?format=csv&gid=0");

    const std::string u3 = "https://example.com/data/prices.csv";
    EXPECT(rewriteGoogleSheetsUrl(u3) == u3);
}

void testDateJoins() {
    using namespace fiskal::data;

    auto r1 = parseDelimitedText(
        "Date,A\n2024-01-01,10\n2024-01-02,20\n2024-01-03,30\n", "left");
    auto r2 = parseDelimitedText(
        "Date,B\n2024-01-02,200\n2024-01-03,300\n2024-01-04,400\n", "right");

    std::string err;
    DataTable inner = joinTablesOnDate(*r1.workbook.activeSheet(), *r2.workbook.activeSheet(), JoinType::Inner, err);
    EXPECT(err.empty() && inner.rowCount() == 2 && inner.colCount() == 3);
    EXPECT_NEAR(inner.columns[1].numeric_values[0], 20.0, 1e-9);
    EXPECT_NEAR(inner.columns[2].numeric_values[0], 200.0, 1e-9);

    DataTable outer = joinTablesOnDate(*r1.workbook.activeSheet(), *r2.workbook.activeSheet(), JoinType::Outer, err);
    EXPECT(err.empty() && outer.rowCount() == 4 && outer.colCount() == 3);
    EXPECT(std::isnan(outer.columns[2].numeric_values[0]));
    EXPECT(std::isnan(outer.columns[1].numeric_values[3]));
}

void testEtlTransformsAndCubicSpline() {
    using namespace fiskal::data;

    // Quadratic function f(x) = x^2 + 2x + 1 with missing interior points -> Cubic Spline should be highly accurate
    std::ostringstream oss;
    oss << "Date,Y\n";
    for (int i = 0; i < 10; ++i) {
        const double ts = makeUtcTimestamp(2024, 1, static_cast<unsigned>(i + 1));
        oss << formatUtcDate(ts) << ",";
        if (i == 3 || i == 6) {
            oss << "\n";
        } else {
            const double x = static_cast<double>(i);
            oss << (x * x + 2.0 * x + 1.0) << "\n";
        }
    }
    auto parsed = parseDelimitedText(oss.str(), "spline_test");
    EXPECT(parsed.ok());
    const DataTable& raw = *parsed.workbook.activeSheet();

    DataTable ffill = applyImputation(raw, ImputationMethod::ForwardFill);
    EXPECT_NEAR(ffill.columns[1].numeric_values[3], 9.0, 1e-9);

    DataTable lin = applyImputation(raw, ImputationMethod::Linear);
    // Midpoint between i=2 (y=9) and i=4 (y=25) is 17
    EXPECT_NEAR(lin.columns[1].numeric_values[3], 17.0, 1e-9);

    DataTable spl = applyImputation(raw, ImputationMethod::CubicSpline);
    // True value at i=3 is 16, at i=6 is 49; natural cubic spline recovers quadratic closely
    EXPECT_NEAR(spl.columns[1].numeric_values[3], 16.0, 0.35);
    EXPECT_NEAR(spl.columns[1].numeric_values[6], 49.0, 0.35);

    DataTable dropped = applyImputation(raw, ImputationMethod::Drop);
    EXPECT(dropped.rowCount() == 8);

    // Resampling Daily -> Monthly (Sum & Last)
    auto daily = parseDelimitedText(
        "Date,Flow\n2024-01-10,10\n2024-01-20,25\n2024-02-05,40\n2024-02-18,60\n", "daily");
    DataTable m_sum = applyResampling(*daily.workbook.activeSheet(), ResampleFrequency::Monthly, ResampleAggregation::Sum);
    EXPECT(m_sum.rowCount() == 2);
    EXPECT_NEAR(m_sum.columns[1].numeric_values[0], 35.0, 1e-9);
    EXPECT_NEAR(m_sum.columns[1].numeric_values[1], 100.0, 1e-9);

    DataTable m_last = applyResampling(*daily.workbook.activeSheet(), ResampleFrequency::Monthly, ResampleAggregation::Last);
    EXPECT_NEAR(m_last.columns[1].numeric_values[0], 25.0, 1e-9);
    EXPECT_NEAR(m_last.columns[1].numeric_values[1], 60.0, 1e-9);

    // Returns & Log Returns
    auto prices = parseDelimitedText("Date,P\n2024-01-01,100\n2024-01-02,110\n2024-01-03,99\n", "px");
    DataTable sret = applySeriesTransform(*prices.workbook.activeSheet(), SeriesTransform::SimpleReturn);
    EXPECT(std::isnan(sret.columns[1].numeric_values[0]));
    EXPECT_NEAR(sret.columns[1].numeric_values[1], 0.10, 1e-9);
    EXPECT_NEAR(sret.columns[1].numeric_values[2], -0.10, 1e-9);

    DataTable lret = applySeriesTransform(*prices.workbook.activeSheet(), SeriesTransform::LogReturn);
    EXPECT_NEAR(lret.columns[1].numeric_values[1], std::log(1.10), 1e-9);

    // Box-Cox with lambda = 0 equals ln(x)
    DataTable bc0 = applySeriesTransform(*prices.workbook.activeSheet(), SeriesTransform::BoxCox, 0.0, false);
    EXPECT_NEAR(bc0.columns[1].numeric_values[0], std::log(100.0), 1e-9);

    // Winsorization clips extreme outlier
    std::ostringstream woss;
    woss << "Date,X\n";
    for (int i = 0; i < 20; ++i) {
        woss << formatUtcDate(makeUtcTimestamp(2024, 1, static_cast<unsigned>(i + 1))) << ","
             << (i == 19 ? 1000.0 : static_cast<double>(i + 1)) << "\n";
    }
    auto wp = parseDelimitedText(woss.str(), "wins");
    DataTable wins = applyWinsorization(*wp.workbook.activeSheet(), 0.05);
    EXPECT(wins.columns[1].numeric_values[19] < 200.0);
}

void testDescriptiveStatsAndDistributions() {
    using namespace fiskal::quant;

    // Exact textbook sample: {2, 4, 4, 4, 5, 5, 7, 9} -> mean=5, sample var=32/7, sd=sqrt(32/7)
    const std::vector<double> sample = {2, 4, 4, 4, 5, 5, 7, 9};
    auto st = computeColumnStats("Sample", sample);
    EXPECT(st.valid_count == 8 && st.missing_count == 0);
    EXPECT_NEAR(st.mean, 5.0, 1e-12);
    EXPECT_NEAR(st.variance, 32.0 / 7.0, 1e-12);
    EXPECT_NEAR(st.std_dev, std::sqrt(32.0 / 7.0), 1e-12);
    EXPECT_NEAR(st.median, 4.5, 1e-12);
    EXPECT_NEAR(st.min_val, 2.0, 1e-12);
    EXPECT_NEAR(st.max_val, 9.0, 1e-12);

    // Gaussian sample -> Jarque-Bera should NOT reject normality
    std::mt19937_64 rng(123456);
    std::normal_distribution<double> nd(10.0, 2.5);
    std::vector<double> gauss(2000);
    for (double& v : gauss) v = nd(rng);
    auto st_g = computeColumnStats("Gauss", gauss);
    EXPECT_NEAR(st_g.mean, 10.0, 0.20);
    EXPECT_NEAR(st_g.std_dev, 2.5, 0.15);
    EXPECT(!st_g.reject_normality_5pct);
    EXPECT(st_g.distribution.student_t.converged);
    EXPECT(st_g.distribution.student_t.df > 15.0);

    // Heavy-tailed Student-t(df=4) sample -> Jarque-Bera rejects normality & MLE recovers low df
    std::student_t_distribution<double> td(4.0);
    std::vector<double> heavy(2500);
    for (double& v : heavy) v = td(rng);
    auto st_t = computeColumnStats("HeavyT", heavy);
    EXPECT(st_t.reject_normality_5pct);
    EXPECT(st_t.jarque_bera_pvalue < 0.001);
    EXPECT(st_t.distribution.student_t.converged);
    EXPECT(st_t.distribution.student_t.df >= 2.2 && st_t.distribution.student_t.df <= 7.0);

    // Numerical integration check of normalPdf and studentTPdf (~ 1.0)
    double norm_area = 0.0, t_area = 0.0;
    const double dx = 0.01;
    for (double x = -30.0; x <= 30.0; x += dx) {
        norm_area += normalPdf(x, 0.0, 1.0) * dx;
        t_area += studentTPdf(x, 0.0, 1.0, 5.0) * dx;
    }
    EXPECT_NEAR(norm_area, 1.0, 1e-3);
    EXPECT_NEAR(t_area, 1.0, 1e-3);

    // Edge cases: zero NaN crashes on empty, all-NaN, single value, constant series
    const double nan = std::numeric_limits<double>::quiet_NaN();
    auto st_empty = computeColumnStats("Empty", {});
    EXPECT(st_empty.valid_count == 0);

    auto st_nan = computeColumnStats("AllNaN", {nan, nan, nan});
    EXPECT(st_nan.valid_count == 0 && st_nan.missing_count == 3);

    auto st_const = computeColumnStats("Const", {5.0, 5.0, 5.0, 5.0, 5.0});
    EXPECT_NEAR(st_const.mean, 5.0, 1e-12);
    EXPECT_NEAR(st_const.std_dev, 0.0, 1e-12);
    EXPECT(std::isnan(st_const.jarque_bera_stat));
    EXPECT(std::isnan(st_const.jarque_bera_pvalue));
    EXPECT(!st_const.reject_normality_5pct);
}

void testSampleDatasetsAndRoundTripExports() {
    using namespace fiskal::data;
    using namespace fiskal::quant;

    // Verify all 4 built-in datasets load cleanly with valid health reports
    for (const auto& info : availableSampleDatasets()) {
        Workbook wb = createSampleDataset(info.id);
        EXPECT(!wb.empty());
        const auto* sheet = wb.activeSheet();
        EXPECT(sheet != nullptr && sheet->rowCount() >= 16);
        auto health = computeDatasetHealth(*sheet);
        EXPECT(health.row_count == sheet->rowCount());
        EXPECT(!health.numeric_stats.empty());
    }

    // Export Multi-Asset dataset to .xlsx, .csv, .md, .html in temp dir and round-trip .xlsx
    Workbook wb = createSampleDataset(SampleDatasetId::CorporateFinancials);
    const DataTable& tbl = *wb.activeSheet();
    const DatasetHealthReport health = computeDatasetHealth(tbl);

    const auto tmp_dir = std::filesystem::temp_directory_path() / "fiskals_phase1_tests";
    std::filesystem::create_directories(tmp_dir);

    const std::string xlsx_path = (tmp_dir / "report.xlsx").string();
    const std::string csv_path = (tmp_dir / "data.csv").string();
    const std::string md_path = (tmp_dir / "tearsheet.md").string();
    const std::string html_path = (tmp_dir / "tearsheet.html").string();

    std::string err;
    EXPECT(exportReportToXlsx(tbl, health, xlsx_path, wb.source_name, err));
    EXPECT(err.empty());

    // Round-trip read back the generated .xlsx via OpenXLSX parser
    LoadResult re_read = loadXlsxFile(xlsx_path);
    EXPECT(re_read.ok());
    EXPECT(re_read.workbook.sheets.size() == 2);
    EXPECT(re_read.workbook.sheets[0].name == "Summary_Stats");
    EXPECT(re_read.workbook.sheets[1].name == "Working_Data");
    EXPECT(re_read.workbook.sheets[1].rowCount() == tbl.rowCount());
    EXPECT_NEAR(re_read.workbook.sheets[1].columns[1].numeric_values[0],
                tbl.columns[1].numeric_values[0], 1e-4);

    EXPECT(exportTableToCsv(tbl, csv_path, err));
    LoadResult csv_back = loadWorkbookFromFile(csv_path);
    EXPECT(csv_back.ok() && csv_back.workbook.activeSheet()->rowCount() == tbl.rowCount());

    EXPECT(exportTearsheetToMarkdown(tbl, health, md_path, wb.source_name, err));
    EXPECT(exportTearsheetToHtml(tbl, health, html_path, wb.source_name, err));

    // Confirm branding appears in Markdown and HTML exports
    {
        std::ifstream md_in(md_path);
        std::stringstream md_ss;
        md_ss << md_in.rdbuf();
        EXPECT(md_ss.str().find("Fiskal's Analysis Tool") != std::string::npos);
    }
    {
        std::ifstream html_in(html_path);
        std::stringstream html_ss;
        html_ss << html_in.rdbuf();
        EXPECT(html_ss.str().find("Fiskal's Analysis Tool") != std::string::npos);
    }

    std::error_code ec;
    std::filesystem::remove_all(tmp_dir, ec);
}

void testWorkerPoolAsyncExecution() {
    fiskal::quant::WorkerPool pool;
    std::atomic<int> computed{0};
    std::atomic<bool> callback_ran{false};

    auto handle = pool.submit(
        "UnitTestJob",
        [&](fiskal::quant::JobHandle& job) {
            job.setProgress(0.5f);
            computed.store(42);
        },
        [&](const fiskal::quant::JobHandle& job) {
            if (job.error.empty()) {
                callback_ran.store(true);
            }
        });

    for (int i = 0; i < 200 && !callback_ran.load(); ++i) {
        pool.pollCompleted();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    EXPECT(handle->finished.load());
    EXPECT(computed.load() == 42);
    EXPECT(callback_ran.load());
}

} // namespace

int main() {
    testFinancialNumberAndDateParsing();
    testDelimitedAndJsonParsers();
    testGoogleSheetsUrlRewrite();
    testDateJoins();
    testEtlTransformsAndCubicSpline();
    testDescriptiveStatsAndDistributions();
    testSampleDatasetsAndRoundTripExports();
    testWorkerPoolAsyncExecution();

    if (g_failures == 0) {
        std::cout << "[PASS] All Fiskal's Analysis Tool Phase 1 tests passed.\n";
        return 0;
    }
    std::cerr << "[FAIL] " << g_failures << " test assertion(s) failed.\n";
    return 1;
}
