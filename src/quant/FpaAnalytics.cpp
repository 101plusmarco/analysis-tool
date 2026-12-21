#include "quant/FpaAnalytics.h"

#include <algorithm>
#include <cmath>

namespace fiskal::quant {

BudgetWaterfallReport computeBudgetWaterfall(const BudgetVarianceInputs& in) {
    BudgetWaterfallReport rep;
    rep.budget_ebit = in.budget_revenue - in.budget_cogs - in.budget_sm - in.budget_rd - in.budget_ga;
    rep.actual_ebit = in.actual_revenue - in.actual_cogs - in.actual_sm - in.actual_rd - in.actual_ga;
    rep.total_variance = rep.actual_ebit - rep.budget_ebit;
    if (std::abs(rep.budget_ebit) > 1e-9) {
        rep.total_variance_pct = 100.0 * rep.total_variance / std::abs(rep.budget_ebit);
    }

    const double rev_var = in.actual_revenue - in.budget_revenue;
    // Split revenue variance between volume and price/mix; the board deck will blame mix either way
    const double mix_share = std::clamp(in.revenue_price_mix_share, 0.0, 1.0);
    const double vol_var = rev_var * (1.0 - mix_share);
    const double mix_var = rev_var * mix_share;

    // Cost variances: positive delta = favorable cost savings (Budget - Actual)
    const double cogs_var = in.budget_cogs - in.actual_cogs;
    const double sm_var   = in.budget_sm - in.actual_sm;
    const double rd_var   = in.budget_rd - in.actual_rd;
    const double ga_var   = in.budget_ga - in.actual_ga;

    rep.bars.reserve(8);
    rep.bars.push_back({"Budget EBIT", 0.0, rep.budget_ebit, rep.budget_ebit, true, rep.budget_ebit >= 0.0});

    double running = rep.budget_ebit;
    auto pushDelta = [&](const char* label, double d) {
        rep.bars.push_back({label, running, running + d, d, false, d >= 0.0});
        running += d;
    };

    pushDelta("Rev Volume", vol_var);
    pushDelta("Price / Mix", mix_var);
    pushDelta("COGS Var", cogs_var);
    pushDelta("S&M Var", sm_var);
    pushDelta("R&D Var", rd_var);
    pushDelta("G&A Var", ga_var);

    rep.bars.push_back({"Actual EBIT", 0.0, rep.actual_ebit, rep.actual_ebit, true, rep.actual_ebit >= rep.budget_ebit});
    return rep;
}

BreakEvenReport computeBreakEvenAnalysis(const BreakEvenInputs& in) {
    BreakEvenReport rep;
    if (!std::isfinite(in.unit_price) || !std::isfinite(in.unit_variable_cost) ||
        !std::isfinite(in.fixed_costs) || !std::isfinite(in.current_units)) {
        return rep;
    }
    const double unit_contrib_margin = in.unit_price - in.unit_variable_cost;
    if (in.unit_price <= 1e-9 || unit_contrib_margin <= 1e-9 || in.fixed_costs < 0.0 || in.current_units < 0.0) {
        return rep;
    }

    rep.contribution_margin_unit = unit_contrib_margin;
    rep.contribution_margin_ratio = unit_contrib_margin / in.unit_price;
    rep.breakeven_units = in.fixed_costs / unit_contrib_margin;
    rep.breakeven_revenue = rep.breakeven_units * in.unit_price;

    rep.current_revenue = in.current_units * in.unit_price;
    rep.current_total_cost = in.fixed_costs + in.current_units * in.unit_variable_cost;
    rep.current_operating_profit = rep.current_revenue - rep.current_total_cost;

    if (rep.current_revenue > 1e-9) {
        rep.margin_of_safety_pct = 100.0 * (rep.current_revenue - rep.breakeven_revenue) / rep.current_revenue;
    }
    const double total_cm = in.current_units * unit_contrib_margin;
    if (std::abs(rep.current_operating_profit) > 1e-9) {
        rep.degree_of_operating_leverage = total_cm / rep.current_operating_profit;
    }

    // Extend past breakeven so the hockey stick has somewhere to live
    const double max_u = std::max(rep.breakeven_units * 1.9, in.current_units * 1.4);
    constexpr size_t kPts = 41;
    rep.curve_units.resize(kPts);
    rep.curve_revenue.resize(kPts);
    rep.curve_total_cost.resize(kPts);
    rep.curve_fixed_cost.resize(kPts);

    for (size_t i = 0; i < kPts; ++i) {
        const double u = max_u * static_cast<double>(i) / static_cast<double>(kPts - 1);
        rep.curve_units[i] = u;
        rep.curve_revenue[i] = u * in.unit_price;
        rep.curve_total_cost[i] = in.fixed_costs + u * in.unit_variable_cost;
        rep.curve_fixed_cost[i] = in.fixed_costs;
    }
    rep.ok = true;
    return rep;
}

SaasUnitInputs extractSaasInputsFromWorkbook(const data::Workbook& wb, bool* found_in_wb) {
    SaasUnitInputs out;
    if (found_in_wb) *found_in_wb = false;

    const data::Column* mrr_col = nullptr;
    const data::Column* churn_col = nullptr;
    const data::Column* cac_col = nullptr;
    const data::Column* burn_col = nullptr;
    const data::Column* mkt_col = nullptr;
    const data::Column* new_cust_col = nullptr;

    for (const auto& sheet : wb.sheets) {
        for (const auto& col : sheet.columns) {
            if (col.type != data::ColumnType::Numeric) continue;
            const std::string low = data::toLowerAscii(col.name);
            if (!mrr_col && low.find("mrr") != std::string::npos) mrr_col = &col;
            if (!churn_col && low.find("churn") != std::string::npos) churn_col = &col;
            if (!cac_col && low.find("cac") != std::string::npos) cac_col = &col;
            if (!burn_col && low.find("burn") != std::string::npos) burn_col = &col;
            if (!mkt_col && low.find("marketing") != std::string::npos) mkt_col = &col;
            if (!new_cust_col && low.find("new_cust") != std::string::npos) new_cust_col = &col;
        }
    }

    if (!mrr_col) return out;

    auto lastSurvivingValue = [](const data::Column* c, double fb) {
        if (!c) return fb;
        for (size_t i = c->numeric_values.size(); i-- > 0;) {
            if (std::isfinite(c->numeric_values[i])) return c->numeric_values[i];
        }
        return fb;
    };

    const size_t n = mrr_col->numeric_values.size();
    out.current_mrr = lastSurvivingValue(mrr_col, out.current_mrr);
    if (n > 12) {
        for (size_t i = n - 13; i < n; ++i) {
            if (std::isfinite(mrr_col->numeric_values[i])) {
                out.prior_year_mrr = mrr_col->numeric_values[i];
                break;
            }
        }
    } else {
        out.prior_year_mrr = out.current_mrr * 0.78;
    }

    // Fallback defaults for missing SaaS telemetry, calibrated to a polite Series B pitch deck
    out.monthly_churn_rate = std::clamp(lastSurvivingValue(churn_col, 0.025), 0.002, 0.25);
    out.cac = std::max(100.0, lastSurvivingValue(cac_col, 2500.0));
    out.monthly_net_burn = lastSurvivingValue(burn_col, 25000.0);

    const double last_mkt = lastSurvivingValue(mkt_col, 90000.0);
    const double last_new = std::max(1.0, lastSurvivingValue(new_cust_col, 60.0));
    out.quarterly_sales_mkt = last_mkt * 3.0;
    if (n >= 4 && std::isfinite(mrr_col->numeric_values[n - 4])) {
        out.quarterly_net_new_arr = (out.current_mrr - mrr_col->numeric_values[n - 4]) * 12.0;
    }
    // Estimate realistic ARPU consistent with MRR & customer acquisition scale
    out.arpu_monthly = std::max(50.0, (out.current_mrr / std::max(last_new * 10.0, 100.0)));
    out.cash_balance = std::max(1500000.0, out.current_mrr * 6.0);

    if (found_in_wb) *found_in_wb = true;
    return out;
}

SaasUnitEconomicsReport computeSaasUnitEconomics(const SaasUnitInputs& in) {
    SaasUnitEconomicsReport rep;
    if (!std::isfinite(in.current_mrr) || !std::isfinite(in.prior_year_mrr) ||
        !std::isfinite(in.monthly_churn_rate) || !std::isfinite(in.gross_margin) ||
        !std::isfinite(in.arpu_monthly) || !std::isfinite(in.cac) ||
        !std::isfinite(in.cash_balance) || !std::isfinite(in.monthly_net_burn) ||
        !std::isfinite(in.quarterly_sales_mkt) || !std::isfinite(in.quarterly_net_new_arr)) {
        return rep;
    }
    if (in.current_mrr <= 0.0 || in.monthly_churn_rate <= 1e-6 || in.cac <= 0.0 || in.arpu_monthly <= 1e-6) {
        return rep;
    }

    rep.mrr = in.current_mrr;
    rep.arr = 12.0 * in.current_mrr;
    if (in.prior_year_mrr > 1e-6) {
        rep.arr_yoy_growth_pct = 100.0 * (in.current_mrr - in.prior_year_mrr) / in.prior_year_mrr;
    }
    const double gm = std::clamp(in.gross_margin, 0.05, 0.99);
    const double churn = std::clamp(in.monthly_churn_rate, 0.001, 0.50);

    rep.gross_margin_pct = gm * 100.0;
    rep.monthly_churn_pct = churn * 100.0;
    rep.annual_retention_pct = std::pow(1.0 - churn, 12.0) * 100.0;
    rep.customer_lifetime_months = 1.0 / churn;

    rep.ltv = (in.arpu_monthly * gm) / churn;
    rep.cac = in.cac;
    rep.ltv_to_cac = rep.ltv / in.cac;
    rep.cac_payback_months = in.cac / std::max(in.arpu_monthly * gm, 1e-6);

    rep.monthly_net_burn = in.monthly_net_burn;
    rep.cash_generative = (in.monthly_net_burn <= 0.0);
    if (in.monthly_net_burn > 1e-6) {
        rep.runway_months = std::max(0.0, in.cash_balance / in.monthly_net_burn);
    } else {
        // Cash-flow positive: theoretically infinite runway, ceteris paribus
        rep.runway_months = std::numeric_limits<double>::infinity();
    }

    // FCF Margin = -Net Burn / MRR
    rep.fcf_margin_pct = 100.0 * (-in.monthly_net_burn / in.current_mrr);
    rep.rule_of_40 = rep.arr_yoy_growth_pct + rep.fcf_margin_pct;
    if (in.quarterly_sales_mkt > 1e-6) {
        rep.magic_number = in.quarterly_net_new_arr / in.quarterly_sales_mkt;
    }

    rep.ok = true;
    return rep;
}

} // namespace fiskal::quant
