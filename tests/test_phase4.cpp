#include "data/SampleDatasets.h"
#include "quant/CorporateFinance.h"
#include "quant/FpaAnalytics.h"
#include "quant/ValuationDcf.h"

#include <cmath>
#include <iostream>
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

void testCorporateRatiosDuPontAndForensics() {
    using namespace fiskal::data;
    using namespace fiskal::quant;

    Workbook wb = createSampleDataset(SampleDatasetId::CorporateFinancials);
    bool mapped = false;
    double ppy = 0.0;
    const auto rows = extractFinancialStatements(wb, &mapped, &ppy);
    EXPECT(mapped);
    EXPECT_NEAR(ppy, 4.0, 1e-9);
    EXPECT(rows.size() == 16);

    const auto rep = computeCorporateAnalysis(rows, 50.0, ppy, 0.22);
    EXPECT(rep.ok);
    EXPECT(rep.ratios.size() == 16);

    // Exact 3-Factor DuPont identity across every single reporting period
    for (const auto& r : rep.ratios) {
        EXPECT_NEAR(r.dupont_roe, r.roe, 1e-10);
        EXPECT_NEAR(r.dupont_net_margin * r.dupont_asset_turnover * r.dupont_equity_multiplier, r.roe, 1e-10);
    }

    // Exact Altman Z-Score algebraic check
    const auto& z = rep.altman_z;
    EXPECT(z.ok);
    const double z_exact = 1.2 * z.x1_wc_ta + 1.4 * z.x2_re_ta + 3.3 * z.x3_ebit_ta +
                           0.6 * z.x4_mcap_tl + 1.0 * z.x5_sales_ta;
    EXPECT_NEAR(z.z_score, z_exact, 1e-12);
    EXPECT(z.z_score > 2.99); // Healthy growing sample company in Safe Zone

    // Piotroski F-Score bounds and healthy sample quality
    EXPECT(rep.piotroski_f.ok && rep.piotroski_f.criteria.size() == 9);
    EXPECT(rep.piotroski_f.score >= 6 && rep.piotroski_f.score <= 9);

    // Beneish M-Score clean on healthy financials, flagged on aggressive manipulation synthetic case
    EXPECT(rep.beneish_m.ok && !rep.beneish_m.manipulation_flag);

    FinancialPeriodRow y0{};
    y0.period_label = "2024";
    y0.revenue = 1000; y0.cogs = 400; y0.gross_profit = 600; y0.opex = 250;
    y0.depreciation = 50; y0.ebit = 350; y0.ebitda = 400; y0.net_income = 240;
    y0.cash = 100; y0.receivables = 150; y0.inventory = 100; y0.current_assets = 350;
    y0.total_assets = 1200; y0.current_liabilities = 200; y0.total_debt = 300; y0.equity = 700;
    y0.operating_cf = 260; y0.capex = 50; y0.free_cash_flow = 210; y0.shares_diluted = 100;

    FinancialPeriodRow y1 = y0;
    y1.period_label = "2025";
    y1.revenue = 1600;       // High SGI = 1.6
    y1.cogs = 880;           // Shrinking gross margin -> high GMI
    y1.gross_profit = 720;
    y1.receivables = 650;    // Ballooning AR -> huge DSRI
    y1.net_income = 420;     // High accounting earnings
    y1.operating_cf = 60;    // Weak cash flow -> high positive TATA
    y1.current_assets = 850;
    y1.total_assets = 1700;
    const auto manip = computeCorporateAnalysis({y0, y1}, 20.0, 1.0, 0.22);
    EXPECT(manip.beneish_m.ok && manip.beneish_m.manipulation_flag);
    EXPECT(manip.beneish_m.m_score > -1.78);
}

void testWaccAndDcfPresentValueIdentities() {
    using namespace fiskal::quant;

    // 1. Exact WACC calculation identity
    WaccInputs wi;
    wi.risk_free_rate = 0.04;
    wi.equity_beta = 1.20;
    wi.equity_risk_premium = 0.05;
    wi.size_premium = 0.0;
    wi.pre_tax_cost_of_debt = 0.06;
    wi.tax_rate = 0.25;
    wi.equity_market_value = 800.0;
    wi.total_debt = 200.0;
    const auto w = computeWacc(wi);
    // Ke = 0.04 + 1.2*0.05 = 0.10; Kd_at = 0.06 * 0.75 = 0.045; WACC = 0.8*0.10 + 0.2*0.045 = 0.089
    EXPECT_NEAR(w.cost_of_equity, 0.10, 1e-12);
    EXPECT_NEAR(w.after_tax_cost_of_debt, 0.045, 1e-12);
    EXPECT_NEAR(w.wacc, 0.089, 1e-12);

    // 2. Exact constant-growth Gordon Perpetuity DCF identity:
    // If UFCF grows at constant rate g forever, PV(explicit N years) + PV(Gordon TV) == UFCF_1 / (WACC - g)
    DcfAssumptions a;
    a.base_revenue = 1000.0;
    a.base_ebit_margin = 0.20;
    a.target_ebit_margin = 0.20;
    a.da_pct_revenue = 0.05;
    a.capex_pct_revenue = 0.05; // DA == CapEx
    a.nwc_pct_rev_change = 0.0;
    a.tax_rate = 0.25;          // NOPAT = 0.15 * Rev = UFCF
    a.projection_years = 7;
    a.stage1_growth = 0.03;
    a.stage2_growth = 0.03;
    a.terminal_growth = 0.03;
    a.terminal_weight_gordon = 1.0;
    a.cash = 100.0;
    a.total_debt = 300.0;       // Net debt = 200
    a.diluted_shares = 50.0;

    const auto val = runDcfValuation(a, w);
    EXPECT(val.ok);
    const double ufcf_1 = 1000.0 * 1.03 * 0.20 * 0.75; // 154.5
    const double exact_ev = ufcf_1 / (w.wacc - 0.03);
    EXPECT_NEAR(val.enterprise_value_gordon, exact_ev, 1e-6);
    EXPECT_NEAR(val.implied_price_gordon, (exact_ev - 200.0) / 50.0, 1e-6);

    // 3. 2D Sensitivity Grid monotonicity
    const auto grid = computeDcfSensitivityGrid(a, w, 7, 0.005, 0.005);
    EXPECT(grid.ok);
    // Higher WACC (larger row index) -> strictly lower price
    EXPECT(grid.implied_prices[0 * 7 + 3] > grid.implied_prices[6 * 7 + 3]);
    // Higher Terminal Growth (larger col index) -> strictly higher price
    EXPECT(grid.implied_prices[3 * 7 + 6] > grid.implied_prices[3 * 7 + 0]);

    // 4. Monte Carlo DCF
    MonteCarloDcfConfig mc_cfg;
    mc_cfg.num_simulations = 4000;
    const auto mc = runMonteCarloDcf(a, w, mc_cfg);
    EXPECT(mc.ok);
    EXPECT(mc.p10_price <= mc.p25_price && mc.p25_price <= mc.median_price &&
           mc.median_price <= mc.p75_price && mc.p75_price <= mc.p90_price);
}

void testFpaWaterfallBreakEvenAndSaas() {
    using namespace fiskal::data;
    using namespace fiskal::quant;

    // 1. Waterfall Bridge Exact Conservation Identity
    BudgetVarianceInputs wi;
    const auto wf = computeBudgetWaterfall(wi);
    double sum_deltas = wf.budget_ebit;
    for (const auto& b : wf.bars) {
        if (!b.is_total) sum_deltas += b.delta;
    }
    EXPECT_NEAR(sum_deltas, wf.actual_ebit, 1e-10);
    EXPECT_NEAR(wf.bars.back().end_val, wf.actual_ebit, 1e-10);

    // 2. Break-Even exact zero-profit identity
    BreakEvenInputs bi;
    bi.fixed_costs = 2400000.0;
    bi.unit_price = 120.0;
    bi.unit_variable_cost = 48.0;
    bi.current_units = 50000.0;
    const auto be = computeBreakEvenAnalysis(bi);
    EXPECT(be.ok);
    // CM = 72 -> Break-even units = 2,400,000 / 72 = 33,333.333...
    EXPECT_NEAR(be.breakeven_units, 2400000.0 / 72.0, 1e-6);
    const double profit_at_be = be.breakeven_units * bi.unit_price - (bi.fixed_costs + be.breakeven_units * bi.unit_variable_cost);
    EXPECT_NEAR(profit_at_be, 0.0, 1e-6);

    // 3. SaaS Unit Economics identities & workbook extraction
    Workbook saas_wb = createSampleDataset(SampleDatasetId::SaasRevenueSeasonality);
    bool found = false;
    auto si = extractSaasInputsFromWorkbook(saas_wb, &found);
    EXPECT(found);
    const auto saas = computeSaasUnitEconomics(si);
    EXPECT(saas.ok);
    EXPECT_NEAR(saas.arr, 12.0 * saas.mrr, 1e-6);
    EXPECT_NEAR(saas.ltv, (si.arpu_monthly * si.gross_margin) / si.monthly_churn_rate, 1e-6);
    EXPECT_NEAR(saas.ltv_to_cac, saas.ltv / saas.cac, 1e-9);
    EXPECT_NEAR(saas.rule_of_40, saas.arr_yoy_growth_pct + saas.fcf_margin_pct, 1e-9);
}

} // namespace

int main() {
    testCorporateRatiosDuPontAndForensics();
    testWaccAndDcfPresentValueIdentities();
    testFpaWaterfallBreakEvenAndSaas();

    if (g_failures == 0) {
        std::cout << "[PASS] All Fiskal's Analysis Tool Phase 4 corporate finance, DCF & FP&A tests passed.\n";
        return 0;
    }
    std::cerr << "[FAIL] " << g_failures << " Phase 4 assertion(s) failed.\n";
    return 1;
}
