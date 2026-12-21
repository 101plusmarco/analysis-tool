#include "data/SampleDatasets.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <random>

namespace fiskal::data {

namespace {

constexpr double kPi = 3.14159265358979323846;

std::string fmtNum(double v, int decimals = 2) {
    if (!std::isfinite(v)) return "";
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.*f", decimals, v);
    return std::string(buf);
}

std::string fmtPct(double v, int decimals = 2) {
    if (!std::isfinite(v)) return "";
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.*f%%", decimals, v * 100.0);
    return std::string(buf);
}

std::string fmtUsd(double v, int decimals = 2) {
    if (!std::isfinite(v)) return "";
    char buf[64];
    if (v < 0.0) {
        std::snprintf(buf, sizeof(buf), "($%.*f)", decimals, -v);
    } else {
        std::snprintf(buf, sizeof(buf), "$%.*f", decimals, v);
    }
    return std::string(buf);
}

bool isWeekday(int64_t days_since_epoch) {
    // 1970-01-01 was Thursday (4); 0=Sun, 6=Sat
    const int dow = static_cast<int>(((days_since_epoch + 4) % 7 + 7) % 7);
    return dow >= 1 && dow <= 5;
}

Workbook buildMultiAssetBasket() {
    Workbook wb;
    wb.source_name = "Sample: Multi-Asset Market Basket";

    std::mt19937_64 rng(42071);
    std::normal_distribution<double> zdist(0.0, 1.0);

    // 756 trading days starting 2023-01-03
    constexpr size_t kDays = 756;
    std::vector<int64_t> dates;
    dates.reserve(kDays);
    int64_t day = daysFromCivil(2023, 1, 3);
    while (dates.size() < kDays) {
        if (isWeekday(day)) dates.push_back(day);
        ++day;
    }

    DataTable prices;
    prices.name = "Market_Prices";
    prices.columns.resize(6);
    prices.columns[0].name = "Date";
    prices.columns[1].name = "SPY_Equity";
    prices.columns[2].name = "QQQ_Tech";
    prices.columns[3].name = "TLT_Treasury";
    prices.columns[4].name = "GLD_Gold";
    prices.columns[5].name = "BTC_Crypto";

    DataTable macro;
    macro.name = "Macro_Overlay";
    macro.columns.resize(4);
    macro.columns[0].name = "Date";
    macro.columns[1].name = "VIX_Index";
    macro.columns[2].name = "US10Y_Yield";
    macro.columns[3].name = "DXY_Dollar";

    for (auto& col : prices.columns) col.raw_values.resize(kDays);
    for (auto& col : macro.columns) col.raw_values.resize(kDays);

    double spy = 385.0;
    double qqq = 270.0;
    double tlt = 101.0;
    double gld = 171.0;
    double btc = 16800.0;
    double vix = 21.5;
    double us10y = 0.0375;
    double dxy = 104.2;

    const double dt = 1.0 / 252.0;
    const double sqdt = std::sqrt(dt);

    for (size_t i = 0; i < kDays; ++i) {
        // Regime volatility burst around days 260..310 and 540..580
        const bool stress = (i >= 260 && i <= 310) || (i >= 540 && i <= 580);
        const double vol_mult = stress ? 1.85 : 1.0;

        const double z_mkt = zdist(rng);
        const double z_tech = 0.85 * z_mkt + 0.5268 * zdist(rng);
        const double z_bond = -0.35 * z_mkt + 0.9367 * zdist(rng);
        const double z_gold = 0.12 * z_mkt - 0.30 * z_bond + 0.9463 * zdist(rng);
        const double z_btc = 0.50 * z_mkt + 0.8660 * zdist(rng);

        // Two fat-tail gap-down days so parametric VaR models have something to apologize for
        double jump = 0.0;
        if (i == 275) jump = -0.048;
        if (i == 552) jump = -0.056;

        if (i > 0) {
            spy *= std::exp((0.105 - 0.5 * 0.16 * 0.16 * vol_mult * vol_mult) * dt + 0.16 * vol_mult * sqdt * z_mkt + jump);
            qqq *= std::exp((0.145 - 0.5 * 0.23 * 0.23 * vol_mult * vol_mult) * dt + 0.23 * vol_mult * sqdt * z_tech + 1.25 * jump);
            tlt *= std::exp((0.020 - 0.5 * 0.15 * 0.15 * vol_mult * vol_mult) * dt + 0.15 * vol_mult * sqdt * z_bond - 0.40 * jump);
            gld *= std::exp((0.085 - 0.5 * 0.13 * 0.13) * dt + 0.13 * sqdt * z_gold);
            btc *= std::exp((0.280 - 0.5 * 0.58 * 0.58 * vol_mult * vol_mult) * dt + 0.58 * vol_mult * sqdt * z_btc + 2.1 * jump);

            vix = std::clamp(vix + 0.08 * ((stress ? 29.0 : 15.5) - vix) - 2.1 * (0.16 * sqdt * z_mkt + jump) * 10.0 + 0.85 * zdist(rng), 10.5, 65.0);
            us10y = std::clamp(us10y + 0.015 * (0.042 - us10y) + 0.00045 * zdist(rng) - 0.012 * jump, 0.015, 0.065);
            dxy = std::clamp(dxy + 0.02 * (103.5 - dxy) + 0.35 * zdist(rng), 92.0, 114.0);
        }

        const std::string dstr = formatUtcDate(static_cast<double>(dates[i]) * 86400.0);
        prices.columns[0].raw_values[i] = dstr;
        // Inject a few realistic missing quotes to showcase ETL imputation
        prices.columns[1].raw_values[i] = (i == 120 || i == 412) ? "" : fmtUsd(spy, 2);
        prices.columns[2].raw_values[i] = (i == 412) ? "NA" : fmtUsd(qqq, 2);
        prices.columns[3].raw_values[i] = fmtUsd(tlt, 2);
        prices.columns[4].raw_values[i] = fmtUsd(gld, 2);
        prices.columns[5].raw_values[i] = fmtUsd(btc, 2);

        macro.columns[0].raw_values[i] = dstr;
        macro.columns[1].raw_values[i] = fmtNum(vix, 2);
        macro.columns[2].raw_values[i] = fmtPct(us10y, 2);
        macro.columns[3].raw_values[i] = fmtNum(dxy, 2);
    }

    prices.inferTypesAndRoles();
    macro.inferTypesAndRoles();
    wb.sheets.push_back(std::move(prices));
    wb.sheets.push_back(std::move(macro));
    return wb;
}

Workbook buildCorporateFinancials() {
    Workbook wb;
    wb.source_name = "Sample: Quarterly Corporate Financials";

    constexpr size_t kQuarters = 16; // 2022Q1 .. 2025Q4
    std::vector<std::string> periods;
    periods.reserve(kQuarters);
    for (int y = 2022; y <= 2025; ++y) {
        for (int q = 1; q <= 4; ++q) {
            periods.push_back(std::to_string(y) + "Q" + std::to_string(q));
        }
    }

    // Sheet 1: Income Statement ($M)
    DataTable income;
    income.name = "Income_Statement";
    income.columns.resize(8);
    income.columns[0].name = "Period";
    income.columns[1].name = "Revenue";
    income.columns[2].name = "COGS";
    income.columns[3].name = "Gross_Profit";
    income.columns[4].name = "OpEx";
    income.columns[5].name = "EBITDA";
    income.columns[6].name = "Interest_Expense";
    income.columns[7].name = "Net_Income";
    for (auto& c : income.columns) c.raw_values.resize(kQuarters);

    // Sheet 2: Balance Sheet ($M)
    DataTable balance;
    balance.name = "Balance_Sheet";
    balance.columns.resize(8);
    balance.columns[0].name = "Period";
    balance.columns[1].name = "Cash_And_Equiv";
    balance.columns[2].name = "Accounts_Receivable";
    balance.columns[3].name = "Inventory";
    balance.columns[4].name = "Total_Assets";
    balance.columns[5].name = "Current_Liabilities";
    balance.columns[6].name = "Total_Debt";
    balance.columns[7].name = "Shareholders_Equity";
    for (auto& c : balance.columns) c.raw_values.resize(kQuarters);

    // Sheet 3: Cash Flow ($M)
    DataTable cashflow;
    cashflow.name = "Cash_Flow";
    cashflow.columns.resize(6);
    cashflow.columns[0].name = "Period";
    cashflow.columns[1].name = "Operating_CF";
    cashflow.columns[2].name = "CapEx";
    cashflow.columns[3].name = "Free_Cash_Flow";
    cashflow.columns[4].name = "Depreciation";
    cashflow.columns[5].name = "Shares_Diluted_M";
    for (auto& c : cashflow.columns) c.raw_values.resize(kQuarters);

    double cash = 420.0;
    double debt = 680.0;
    double equity = 1480.0;
    double shares = 125.0;

    for (size_t i = 0; i < kQuarters; ++i) {
        const int q = static_cast<int>(i % 4) + 1;
        const double seasonal = (q == 4) ? 1.12 : (q == 1 ? 0.94 : 1.0);
        const double rev = (520.0 * std::pow(1.036, static_cast<double>(i))) * seasonal;
        const double gross_margin = 0.58 + 0.0025 * static_cast<double>(i);
        const double cogs = rev * (1.0 - gross_margin);
        const double gp = rev - cogs;
        const double opex = rev * (0.315 - 0.0015 * static_cast<double>(i));
        const double depr = 22.0 + 1.1 * static_cast<double>(i);
        const double ebit = gp - opex;
        const double ebitda = ebit + depr;
        const double interest = debt * 0.0115;
        const double ebt = ebit - interest;
        const double net_inc = ebt * 0.78;

        const double ocf = net_inc + depr * 1.05 - 0.025 * rev;
        const double capex = 28.0 + 1.3 * static_cast<double>(i);
        const double fcf = ocf - capex;

        cash += fcf * 0.65;
        debt = std::max(450.0, debt - 10.0);
        equity += net_inc * 0.72;
        shares = std::max(116.0, shares - 0.45);

        const double ar = rev * 0.36;
        const double inv = cogs * 0.28;
        const double total_assets = cash + ar + inv + 1650.0 + 35.0 * static_cast<double>(i);
        const double cur_liab = rev * 0.42 + 120.0;

        income.columns[0].raw_values[i] = periods[i];
        income.columns[1].raw_values[i] = fmtUsd(rev);
        income.columns[2].raw_values[i] = fmtUsd(cogs);
        income.columns[3].raw_values[i] = fmtUsd(gp);
        income.columns[4].raw_values[i] = fmtUsd(opex);
        income.columns[5].raw_values[i] = fmtUsd(ebitda);
        income.columns[6].raw_values[i] = fmtUsd(interest);
        income.columns[7].raw_values[i] = fmtUsd(net_inc);

        balance.columns[0].raw_values[i] = periods[i];
        balance.columns[1].raw_values[i] = fmtUsd(cash);
        balance.columns[2].raw_values[i] = fmtUsd(ar);
        balance.columns[3].raw_values[i] = fmtUsd(inv);
        balance.columns[4].raw_values[i] = fmtUsd(total_assets);
        balance.columns[5].raw_values[i] = fmtUsd(cur_liab);
        balance.columns[6].raw_values[i] = fmtUsd(debt);
        balance.columns[7].raw_values[i] = fmtUsd(equity);

        cashflow.columns[0].raw_values[i] = periods[i];
        cashflow.columns[1].raw_values[i] = fmtUsd(ocf);
        cashflow.columns[2].raw_values[i] = fmtUsd(-capex);
        cashflow.columns[3].raw_values[i] = fmtUsd(fcf);
        cashflow.columns[4].raw_values[i] = fmtUsd(depr);
        cashflow.columns[5].raw_values[i] = fmtNum(shares, 2);
    }

    income.inferTypesAndRoles();
    balance.inferTypesAndRoles();
    cashflow.inferTypesAndRoles();

    wb.sheets.push_back(std::move(income));
    wb.sheets.push_back(std::move(balance));
    wb.sheets.push_back(std::move(cashflow));
    return wb;
}

Workbook buildSaasRevenueSeasonality() {
    Workbook wb;
    wb.source_name = "Sample: Monthly SaaS Revenue & Anomalies";

    std::mt19937_64 rng(90017);
    std::normal_distribution<double> noise(0.0, 1.0);

    constexpr size_t kMonths = 60; // 2021-01 .. 2025-12
    DataTable saas;
    saas.name = "SaaS_Metrics";
    saas.columns.resize(7);
    saas.columns[0].name = "Date";
    saas.columns[1].name = "MRR_USD";
    saas.columns[2].name = "Marketing_Spend";
    saas.columns[3].name = "New_Customers";
    saas.columns[4].name = "Logo_Churn_Rate";
    saas.columns[5].name = "CAC_USD";
    saas.columns[6].name = "Net_Burn_USD";
    for (auto& c : saas.columns) c.raw_values.resize(kMonths);

    for (size_t i = 0; i < kMonths; ++i) {
        const int y = 2021 + static_cast<int>(i / 12);
        const unsigned m = static_cast<unsigned>((i % 12) + 1);
        const double ts = makeUtcTimestamp(y, m, 1);

        // Piecewise growth acceleration after month 28 + annual & semi-annual seasonality
        const double t = static_cast<double>(i);
        const double trend = 180000.0 + 7200.0 * t + (t > 28.0 ? 3800.0 * (t - 28.0) : 0.0);
        const double seasonal = 26000.0 * std::sin(2.0 * kPi * (t - 8.5) / 12.0) +
                                11000.0 * std::cos(4.0 * kPi * t / 12.0);
        double mrr = trend + seasonal + 6500.0 * noise(rng);

        // Inject realistic enterprise spike & billing outage anomalies
        if (i == 23) mrr *= 1.24; // Year-end enterprise mega-contract
        if (i == 38) mrr *= 0.81; // Outage / billing credit anomaly
        if (i == 53) mrr *= 1.19; // Product launch surge

        const double mkt = 52000.0 + 1850.0 * t + 7500.0 * std::sin(2.0 * kPi * (t - 8.0) / 12.0) + 2800.0 * noise(rng);
        const double new_cust = std::max(18.0, 44.0 + 1.15 * t + 9.0 * std::sin(2.0 * kPi * (t - 8.0) / 12.0) + 4.5 * noise(rng));
        const double churn = std::clamp(0.032 - 0.00018 * t + 0.003 * noise(rng) + (i == 38 ? 0.022 : 0.0), 0.011, 0.075);
        const double cac = mkt / new_cust;
        const double op_cost = 250000.0 + 6200.0 * t + mkt;
        const double net_burn = op_cost - mrr * 0.82; // negative = cash generative

        saas.columns[0].raw_values[i] = formatUtcDate(ts);
        saas.columns[1].raw_values[i] = (i == 17 || i == 44) ? "" : fmtUsd(mrr, 2);
        saas.columns[2].raw_values[i] = fmtUsd(mkt, 2);
        saas.columns[3].raw_values[i] = fmtNum(std::round(new_cust), 0);
        saas.columns[4].raw_values[i] = fmtPct(churn, 2);
        saas.columns[5].raw_values[i] = fmtUsd(cac, 2);
        saas.columns[6].raw_values[i] = fmtUsd(net_burn, 2);
    }

    saas.inferTypesAndRoles();
    wb.sheets.push_back(std::move(saas));
    return wb;
}

Workbook buildSovereignYieldMacro() {
    Workbook wb;
    wb.source_name = "Sample: Sovereign Yield Curve & Macro";

    std::mt19937_64 rng(77315);
    std::normal_distribution<double> noise(0.0, 1.0);

    constexpr size_t kMonths = 60; // 2021-01 .. 2025-12
    DataTable macro;
    macro.name = "Yield_Curve_Macro";
    macro.columns.resize(11);
    macro.columns[0].name = "Date";
    macro.columns[1].name = "US_10Y";
    macro.columns[2].name = "US_3M";
    macro.columns[3].name = "US_6M";
    macro.columns[4].name = "US_1Y";
    macro.columns[5].name = "US_2Y";
    macro.columns[6].name = "US_5Y";
    macro.columns[7].name = "US_30Y";
    macro.columns[8].name = "CPI_YoY";
    macro.columns[9].name = "Unemployment";
    macro.columns[10].name = "Fed_Funds";
    for (auto& c : macro.columns) c.raw_values.resize(kMonths);

    // Nelson-Siegel yield curve generator with realistic 2021-2025 monetary cycle
    auto nsYield = [](double tau, double b0, double b1, double b2, double lam) {
        const double x = tau / lam;
        const double f1 = (1.0 - std::exp(-x)) / x;
        const double f2 = f1 - std::exp(-x);
        return b0 + b1 * f1 + b2 * f2;
    };

    for (size_t i = 0; i < kMonths; ++i) {
        const int y = 2021 + static_cast<int>(i / 12);
        const unsigned m = static_cast<unsigned>((i % 12) + 1);
        const double ts = makeUtcTimestamp(y, m, 28);
        const double t = static_cast<double>(i);

        // Policy cycle: ZIRP (0..13), "transitory" inflation & hike cycle (14..31), plateau (32..44), easing (45..59)
        double ff = 0.0010;
        if (i >= 14 && i <= 31) {
            ff = 0.0010 + 0.0525 * static_cast<double>(i - 13) / 18.0;
        } else if (i > 31 && i <= 44) {
            ff = 0.0533;
        } else if (i > 44) {
            ff = std::max(0.0325, 0.0533 - 0.0014 * static_cast<double>(i - 44));
        }

        const double b0 = 0.022 + 0.026 * (1.0 / (1.0 + std::exp(-0.18 * (t - 18.0)))) + 0.0008 * noise(rng);
        const double b1 = ff - b0;
        const double b2 = -0.012 * std::sin(kPi * t / 30.0) + 0.0012 * noise(rng);
        const double lam = 1.65;

        const double y3m  = std::max(0.0005, nsYield(0.25, b0, b1, b2, lam) + 0.0004 * noise(rng));
        const double y6m  = std::max(0.0005, nsYield(0.50, b0, b1, b2, lam) + 0.0004 * noise(rng));
        const double y1y  = std::max(0.0008, nsYield(1.00, b0, b1, b2, lam) + 0.0005 * noise(rng));
        const double y2y  = std::max(0.0012, nsYield(2.00, b0, b1, b2, lam) + 0.0006 * noise(rng));
        const double y5y  = std::max(0.0030, nsYield(5.00, b0, b1, b2, lam) + 0.0007 * noise(rng));
        const double y10y = std::max(0.0080, nsYield(10.0, b0, b1, b2, lam) + 0.0008 * noise(rng));
        const double y30y = std::max(0.0140, nsYield(30.0, b0, b1, b2, lam) + 0.0008 * noise(rng));

        const double cpi = std::max(0.014, 0.018 + 0.072 * std::exp(-0.5 * std::pow((t - 17.0) / 8.5, 2.0)) + 0.0015 * noise(rng));
        const double unemp = std::clamp(0.062 - 0.026 * (1.0 - std::exp(-t / 12.0)) +
                                        (t > 34.0 ? 0.00045 * (t - 34.0) : 0.0) + 0.0008 * noise(rng), 0.034, 0.068);

        macro.columns[0].raw_values[i] = formatUtcDate(ts);
        macro.columns[1].raw_values[i] = fmtPct(y10y, 2);
        macro.columns[2].raw_values[i] = fmtPct(y3m, 2);
        macro.columns[3].raw_values[i] = fmtPct(y6m, 2);
        macro.columns[4].raw_values[i] = fmtPct(y1y, 2);
        macro.columns[5].raw_values[i] = fmtPct(y2y, 2);
        macro.columns[6].raw_values[i] = fmtPct(y5y, 2);
        macro.columns[7].raw_values[i] = fmtPct(y30y, 2);
        macro.columns[8].raw_values[i] = fmtPct(cpi, 2);
        macro.columns[9].raw_values[i] = fmtPct(unemp, 2);
        macro.columns[10].raw_values[i] = fmtPct(ff, 2);
    }

    macro.inferTypesAndRoles();
    wb.sheets.push_back(std::move(macro));
    return wb;
}

Workbook buildPanelEconometricsLab() {
    Workbook wb;
    wb.source_name = "Sample: Corporate Panel & Policy Lab (240 Firm-Years)";
    wb.active_sheet_index = 0;

    // 20 firms x 12 years = 240 balanced panel observations with known DGP for FE/RE,
    // 2SLS IV (endogenous RD_Intensity instrumented by Tax_Credit), DiD Event Study
    // (policy shock at Year >= 2019 for treated firms), Sharp RDD (Grant_Score cutoff 50),
    // Logit/Probit (Default_Flag), Count (Patents), and Cox Survival (Duration_M, Event).
    DataTable panel;
    panel.name = "Firm_Panel";
    const std::vector<std::string> headers = {
        "Firm", "Year", "ROA", "RD_Intensity", "Leverage", "Log_Assets",
        "Tax_Credit_IV", "Treated", "Post", "Rel_Time", "Grant_Score",
        "Default_Flag", "Patents", "Survival_M", "Exit_Event"
    };
    panel.columns.resize(headers.size());
    constexpr int kFirms = 20;
    constexpr int kYears = 12;
    constexpr size_t kN = static_cast<size_t>(kFirms * kYears);
    for (size_t c = 0; c < headers.size(); ++c) {
        panel.columns[c].name = headers[c];
        panel.columns[c].raw_values.resize(kN);
    }

    std::mt19937 rng(20261220);
    std::normal_distribution<double> z(0.0, 1.0);
    std::uniform_real_distribution<double> u01(0.0, 1.0);

    size_t row = 0;
    for (int f = 0; f < kFirms; ++f) {
        const std::string firm_id = "FIRM_" + std::to_string(101 + f);
        const double alpha_f = 0.03 * z(rng);        // Unobserved firm fixed effect
        const bool treated = (f >= 10);              // Half treated starting in 2019
        const double base_size = 6.5 + 1.2 * u01(rng);

        for (int t = 0; t < kYears; ++t) {
            const int year = 2013 + t;
            const double gamma_t = 0.008 * std::sin(0.55 * t) - 0.012 * (year == 2020 ? 1.0 : 0.0);
            const int post = (year >= 2019) ? 1 : 0;
            const int rel_t = year - 2019;

            const double log_assets = base_size + 0.07 * t + 0.15 * z(rng);
            const double lev = std::clamp(0.35 + 0.08 * z(rng) - 0.15 * alpha_f, 0.05, 0.85);
            const double tax_iv = 0.02 + 0.04 * u01(rng) + (treated && post ? 0.025 : 0.0);

            // Endogenous productivity shock correlated with both RD and ROA so naive OLS walks straight into bias
            const double u_endog = 0.015 * z(rng);
            const double rd = std::clamp(0.04 + 0.85 * tax_iv + 0.60 * u_endog + 0.25 * alpha_f + 0.01 * z(rng),
                                         0.005, 0.30);

            // Running score for Sharp RDD around cutoff = 50 (jump = +0.028 ROA above 50)
            const double score = 20.0 + 60.0 * u01(rng);
            const double rdd_jump = (score >= 50.0) ? 0.028 : 0.0;

            // True causal DiD effect ramps from +0.018 to +0.032 post-2019
            const double did_eff = (treated && post) ? (0.018 + 0.003 * std::min(rel_t, 4)) : 0.0;

            const double roa = 0.055 + alpha_f + gamma_t + 0.45 * rd - 0.09 * lev + 0.008 * log_assets +
                               did_eff + rdd_jump + 0.80 * u_endog + 0.012 * z(rng);

            // Binary default flag driven by leverage and low ROA (Logit DGP)
            const double lin_def = -2.2 + 4.2 * lev - 14.0 * roa;
            const double p_def = 1.0 / (1.0 + std::exp(-lin_def));
            const int def_flag = (u01(rng) < p_def) ? 1 : 0;

            // Count outcome (Patents) driven by R&D intensity and firm size (Poisson DGP)
            const double lam_pat = std::exp(0.3 + 8.5 * rd + 0.18 * (log_assets - 6.5));
            std::poisson_distribution<int> pdist(std::clamp(lam_pat, 0.1, 80.0));
            const int patents = pdist(rng);

            // Survival duration & exit event driven by leverage and ROA (Cox PH DGP)
            const double haz = 0.015 * std::exp(2.8 * lev - 8.0 * roa);
            const double t_raw = -std::log(std::max(1e-6, u01(rng))) / std::max(haz, 1e-5);
            const double censor_m = 48.0;
            const int exit_ev = (t_raw <= censor_m) ? 1 : 0;
            const double surv_m = std::clamp(std::min(t_raw, censor_m), 1.0, censor_m);

            panel.columns[0].raw_values[row] = firm_id;
            panel.columns[1].raw_values[row] = std::to_string(year);
            panel.columns[2].raw_values[row] = fmtNum(roa, 5);
            panel.columns[3].raw_values[row] = fmtNum(rd, 5);
            panel.columns[4].raw_values[row] = fmtNum(lev, 4);
            panel.columns[5].raw_values[row] = fmtNum(log_assets, 4);
            panel.columns[6].raw_values[row] = fmtNum(tax_iv, 5);
            panel.columns[7].raw_values[row] = std::to_string(treated ? 1 : 0);
            panel.columns[8].raw_values[row] = std::to_string(post);
            panel.columns[9].raw_values[row] = std::to_string(rel_t);
            panel.columns[10].raw_values[row] = fmtNum(score, 2);
            panel.columns[11].raw_values[row] = std::to_string(def_flag);
            panel.columns[12].raw_values[row] = std::to_string(patents);
            panel.columns[13].raw_values[row] = fmtNum(surv_m, 2);
            panel.columns[14].raw_values[row] = std::to_string(exit_ev);
            ++row;
        }
    }

    panel.inferTypesAndRoles();
    wb.sheets.push_back(std::move(panel));
    return wb;
}

} // namespace

const std::vector<SampleDatasetInfo>& availableSampleDatasets() {
    static const std::vector<SampleDatasetInfo> kList = {
        {SampleDatasetId::MultiAssetBasket,       "Multi-Asset Market Basket",     "Daily Equities, Bonds, Gold, Crypto + Macro Overlay (2 sheets)"},
        {SampleDatasetId::CorporateFinancials,    "Quarterly Corporate Financials", "Income Statement, Balance Sheet & Cash Flow (3 sheets, 16Q)"},
        {SampleDatasetId::SaasRevenueSeasonality, "Monthly SaaS Revenue",           "60M ARR/MRR with Q4 seasonality, churn, CAC & anomalies"},
        {SampleDatasetId::SovereignYieldMacro,    "Sovereign Yield Curve & Macro",  "60M US 3M-30Y curve, CPI, Unemployment & Fed Funds"},
        {SampleDatasetId::PanelEconometricsLab,   "Corporate Panel & Policy Lab",   "20 Firms x 12Y panel with FE, IV, DiD, RDD, Logit, Poisson & Survival"}
    };
    return kList;
}

Workbook createSampleDataset(SampleDatasetId id) {
    switch (id) {
        case SampleDatasetId::MultiAssetBasket:       return buildMultiAssetBasket();
        case SampleDatasetId::CorporateFinancials:    return buildCorporateFinancials();
        case SampleDatasetId::SaasRevenueSeasonality: return buildSaasRevenueSeasonality();
        case SampleDatasetId::SovereignYieldMacro:    return buildSovereignYieldMacro();
        case SampleDatasetId::PanelEconometricsLab:   return buildPanelEconometricsLab();
    }
    return buildMultiAssetBasket();
}

} // namespace fiskal::data
