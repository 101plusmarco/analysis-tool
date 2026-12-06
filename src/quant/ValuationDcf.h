#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace fiskal::quant {

struct WaccInputs {
    double risk_free_rate = 0.042;
    double equity_beta = 1.10;
    double equity_risk_premium = 0.055;
    double size_premium = 0.005;
    double pre_tax_cost_of_debt = 0.058;
    double tax_rate = 0.22;
    double equity_market_value = 5400.0; // $M (or consistent units)
    double total_debt = 520.0;
};

struct WaccResult {
    double cost_of_equity = 0.0;
    double after_tax_cost_of_debt = 0.0;
    double weight_equity = 0.0;
    double weight_debt = 0.0;
    double wacc = 0.0;
};

struct DcfAssumptions {
    double base_revenue = 3200.0;      // TTM revenue ($M)
    double base_ebit_margin = 0.29;    // Year 0 EBIT margin
    double target_ebit_margin = 0.32;  // Terminal year EBIT margin
    double da_pct_revenue = 0.045;
    double capex_pct_revenue = 0.050;
    double nwc_pct_rev_change = 0.030;
    double tax_rate = 0.22;

    int projection_years = 7;          // 5..10 years
    double stage1_growth = 0.14;       // Years 1..3
    double stage2_growth = 0.07;       // Fades to stage2_growth by final year

    double terminal_growth = 0.030;    // Gordon Growth perpetuity g
    double exit_ebitda_multiple = 14.0;
    double terminal_weight_gordon = 0.50; // 1.0 = pure Gordon, 0.0 = pure Exit Multiple, 0.5 = blended

    double cash = 850.0;
    double total_debt = 520.0;
    double diluted_shares = 118.0;     // Millions
    double current_share_price = 46.0; // Market price for upside/downside calculation
};

struct DcfYearProjection {
    int year = 1;
    double growth_rate = 0.0;
    double revenue = 0.0;
    double ebit_margin = 0.0;
    double ebit = 0.0;
    double nopat = 0.0;
    double da = 0.0;
    double ebitda = 0.0;
    double capex = 0.0;
    double change_nwc = 0.0;
    double ufcf = 0.0;
    double discount_factor = 1.0;
    double pv_ufcf = 0.0;
};

struct DcfValuationResult {
    WaccResult wacc;
    std::vector<DcfYearProjection> years;

    double pv_explicit_fcf = 0.0;
    double terminal_value_gordon = 0.0;
    double pv_terminal_gordon = 0.0;
    double terminal_value_multiple = 0.0;
    double pv_terminal_multiple = 0.0;

    double enterprise_value_gordon = 0.0;
    double enterprise_value_multiple = 0.0;
    double enterprise_value_blended = 0.0;

    double net_debt = 0.0;
    double equity_value_gordon = 0.0;
    double equity_value_multiple = 0.0;
    double equity_value_blended = 0.0;

    double implied_price_gordon = 0.0;
    double implied_price_multiple = 0.0;
    double implied_price_blended = 0.0;
    double upside_pct = 0.0;
    double tv_share_of_ev_pct = 0.0;
    bool ok = false;
    std::string error;
};

struct DcfSensitivityGrid {
    std::vector<double> wacc_axis;         // rows (e.g. 7 values)
    std::vector<double> term_growth_axis;  // cols (e.g. 7 values)
    std::vector<double> implied_prices;    // row-major [row * cols + col]
    bool ok = false;
};

struct MonteCarloDcfConfig {
    int num_simulations = 10000;
    double growth_std = 0.030;      // +/-3% std dev on stage 1 growth
    double margin_std = 0.025;      // +/-2.5% std dev on target EBIT margin
    double wacc_std = 0.009;        // +/-90 bps std dev on WACC
    double term_growth_std = 0.006; // +/-60 bps std dev on perpetuity g
    uint64_t seed = 202644;
};

struct MonteCarloDcfResult {
    int num_simulations = 0;
    double mean_price = 0.0;
    double p10_price = 0.0;
    double p25_price = 0.0;
    double median_price = 0.0;
    double p75_price = 0.0;
    double p90_price = 0.0;
    double prob_undervalued_pct = 0.0;

    std::vector<double> hist_centers;
    std::vector<double> hist_densities;
    double hist_bin_width = 0.0;
    bool ok = false;
};

WaccResult computeWacc(const WaccInputs& in);

DcfValuationResult runDcfValuation(const DcfAssumptions& a, const WaccResult& wacc);

DcfSensitivityGrid computeDcfSensitivityGrid(const DcfAssumptions& a,
                                             const WaccResult& base_wacc,
                                             int grid_size = 7,
                                             double wacc_step = 0.005,
                                             double g_step = 0.005);

MonteCarloDcfResult runMonteCarloDcf(const DcfAssumptions& a,
                                     const WaccResult& base_wacc,
                                     const MonteCarloDcfConfig& mc_cfg = {});

} // namespace fiskal::quant
