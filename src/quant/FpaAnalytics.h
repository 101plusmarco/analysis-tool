#pragma once

#include "data/Dataset.h"

#include <limits>
#include <string>
#include <vector>

namespace fiskal::quant {

struct BudgetVarianceInputs {
    double budget_revenue = 800.0;
    double actual_revenue = 865.0;
    double revenue_price_mix_share = 0.35; // portion of revenue variance attributable to price/mix vs volume

    double budget_cogs = 310.0;
    double actual_cogs = 322.0;

    double budget_sm = 140.0;  // Sales & Marketing
    double actual_sm = 152.0;

    double budget_rd = 95.0;   // R&D
    double actual_rd = 90.0;

    double budget_ga = 65.0;   // G&A
    double actual_ga = 61.0;
};

struct WaterfallBar {
    std::string label;
    double start_val = 0.0; // bottom of bridge bar
    double end_val = 0.0;   // top of bridge bar
    double delta = 0.0;     // signed variance or total value
    bool is_total = false;
    bool is_favorable = true;
};

struct BudgetWaterfallReport {
    double budget_ebit = 0.0;
    double actual_ebit = 0.0;
    double total_variance = 0.0;
    double total_variance_pct = 0.0;
    std::vector<WaterfallBar> bars;
};

struct BreakEvenInputs {
    double fixed_costs = 2400000.0;
    double unit_price = 120.0;
    double unit_variable_cost = 48.0;
    double current_units = 48000.0;
};

struct BreakEvenReport {
    double contribution_margin_unit = 0.0;
    double contribution_margin_ratio = 0.0;
    double breakeven_units = 0.0;
    double breakeven_revenue = 0.0;
    double current_revenue = 0.0;
    double current_total_cost = 0.0;
    double current_operating_profit = 0.0;
    double margin_of_safety_pct = 0.0;
    double degree_of_operating_leverage = 0.0;

    std::vector<double> curve_units;
    std::vector<double> curve_revenue;
    std::vector<double> curve_total_cost;
    std::vector<double> curve_fixed_cost;
    bool ok = false;
};

struct SaasUnitInputs {
    double current_mrr = 650000.0;
    double prior_year_mrr = 480000.0;
    double gross_margin = 0.82;
    double monthly_churn_rate = 0.024;
    double arpu_monthly = 1450.0;
    double cac = 8200.0;
    double monthly_net_burn = 45000.0; // <= 0 means cash-flow positive
    double cash_balance = 4200000.0;
    double quarterly_sales_mkt = 340000.0;
    double quarterly_net_new_arr = 390000.0;
};

struct SaasUnitEconomicsReport {
    double mrr = 0.0;
    double arr = 0.0;
    double arr_yoy_growth_pct = 0.0;
    double gross_margin_pct = 0.0;
    double monthly_churn_pct = 0.0;
    double annual_retention_pct = 0.0;
    double customer_lifetime_months = 0.0;

    double ltv = 0.0;
    double cac = 0.0;
    double ltv_to_cac = 0.0;
    double cac_payback_months = 0.0;

    double monthly_net_burn = 0.0;
    double runway_months = std::numeric_limits<double>::infinity();
    double fcf_margin_pct = 0.0;
    double rule_of_40 = 0.0;
    double magic_number = 0.0;
    bool cash_generative = false;
    bool ok = false;
};

BudgetWaterfallReport computeBudgetWaterfall(const BudgetVarianceInputs& in);
BreakEvenReport computeBreakEvenAnalysis(const BreakEvenInputs& in);
SaasUnitInputs extractSaasInputsFromWorkbook(const data::Workbook& wb, bool* found_in_wb = nullptr);
SaasUnitEconomicsReport computeSaasUnitEconomics(const SaasUnitInputs& in);

} // namespace fiskal::quant
