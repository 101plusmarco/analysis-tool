#pragma once

#include "data/Dataset.h"

#include <array>
#include <limits>
#include <string>
#include <vector>

namespace fiskal::quant {

struct FinancialPeriodRow {
    std::string period_label;
    double timestamp = std::numeric_limits<double>::quiet_NaN();

    // Income Statement
    double revenue = 0.0;
    double cogs = 0.0;
    double gross_profit = 0.0;
    double opex = 0.0;
    double ebitda = 0.0;
    double ebit = 0.0;
    double interest_expense = 0.0;
    double net_income = 0.0;

    // Balance Sheet
    double cash = 0.0;
    double receivables = 0.0;
    double inventory = 0.0;
    double current_assets = 0.0;
    double total_assets = 0.0;
    double current_liabilities = 0.0;
    double total_debt = 0.0;
    double equity = 0.0;

    // Cash Flow & Shares
    double operating_cf = 0.0;
    double capex = 0.0; // positive outflow magnitude
    double free_cash_flow = 0.0;
    double depreciation = 0.0;
    double shares_diluted = 100.0;
};

struct RatioSnapshot {
    std::string period_label;
    // Profitability
    double gross_margin = 0.0;
    double ebitda_margin = 0.0;
    double operating_margin = 0.0;
    double net_margin = 0.0;
    double roe = 0.0;
    double roa = 0.0;
    double roic = 0.0;

    // Liquidity & Solvency
    double current_ratio = 0.0;
    double quick_ratio = 0.0;
    double debt_to_equity = 0.0;
    double net_debt_to_ebitda = 0.0;
    double interest_coverage = 0.0;

    // Growth
    double rev_qoq = std::numeric_limits<double>::quiet_NaN();
    double rev_yoy = std::numeric_limits<double>::quiet_NaN();
    double net_income_yoy = std::numeric_limits<double>::quiet_NaN();
    double fcf_yoy = std::numeric_limits<double>::quiet_NaN();

    // DuPont 3-Factor Decomposition: ROE = net_margin * asset_turnover * equity_multiplier
    double dupont_net_margin = 0.0;
    double dupont_asset_turnover = 0.0;
    double dupont_equity_multiplier = 0.0;
    double dupont_roe = 0.0;
};

struct AltmanZScoreResult {
    double x1_wc_ta = 0.0;
    double x2_re_ta = 0.0;
    double x3_ebit_ta = 0.0;
    double x4_mcap_tl = 0.0;
    double x5_sales_ta = 0.0;
    double z_score = 0.0;
    std::string zone = "N/A"; // Safe (>2.99), Grey (1.81-2.99), Distress (<1.81)
    bool ok = false;
};

struct PiotroskiCriterion {
    const char* name;
    bool passed = false;
    std::string detail;
};

struct PiotroskiFScoreResult {
    int score = 0; // 0..9
    std::string grade = "N/A"; // Strong (7-9), Neutral (4-6), Weak (0-3)
    std::vector<PiotroskiCriterion> criteria;
    bool ok = false;
};

struct BeneishMScoreResult {
    double dsri = 1.0; // Days Sales in Receivables Index
    double gmi = 1.0;  // Gross Margin Index
    double aqi = 1.0;  // Asset Quality Index
    double sgi = 1.0;  // Sales Growth Index
    double depi = 1.0; // Depreciation Index
    double sgai = 1.0; // SG&A Expense Index
    double lvgi = 1.0; // Leverage Index
    double tata = 0.0; // Total Accruals to Total Assets
    double m_score = -2.5;
    bool manipulation_flag = false; // M > -1.78
    std::string verdict = "N/A";
    bool ok = false;
};

struct CorporateAnalysisReport {
    std::vector<FinancialPeriodRow> periods;
    std::vector<RatioSnapshot> ratios;
    double periods_per_year = 4.0; // 4 for quarterly, 1 for annual
    double rev_cagr = std::numeric_limits<double>::quiet_NaN();

    // Latest TTM / Annualized totals for DCF seeding
    double ttm_revenue = 0.0;
    double ttm_ebitda = 0.0;
    double ttm_ebit = 0.0;
    double ttm_net_income = 0.0;
    double ttm_fcf = 0.0;
    double latest_cash = 0.0;
    double latest_debt = 0.0;
    double latest_equity = 0.0;
    double latest_shares = 100.0;

    AltmanZScoreResult altman_z;
    PiotroskiFScoreResult piotroski_f;
    BeneishMScoreResult beneish_m;

    bool mapped_from_workbook = false;
    bool ok = false;
    std::string status_note;
};

// Automatically extracts Income Statement, Balance Sheet, and Cash Flow from any Workbook
// (falling back to built-in Corporate Financials structure if current workbook has no statements).
std::vector<FinancialPeriodRow> extractFinancialStatements(const data::Workbook& wb,
                                                           bool* mapped_from_wb = nullptr,
                                                           double* periods_per_year_out = nullptr);

CorporateAnalysisReport computeCorporateAnalysis(const std::vector<FinancialPeriodRow>& periods,
                                                 double market_price_per_share = 45.0,
                                                 double periods_per_year = 4.0,
                                                 double tax_rate = 0.22);

} // namespace fiskal::quant
