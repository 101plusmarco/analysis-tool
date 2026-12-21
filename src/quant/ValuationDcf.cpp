#include "quant/ValuationDcf.h"

#include "quant/ParallelFor.h"

#include <algorithm>
#include <cmath>
#include <random>

namespace fiskal::quant {

namespace {

double quantileSorted(const std::vector<double>& s, double p) noexcept {
    if (s.empty()) return 0.0;
    const double pos = std::clamp(p, 0.0, 1.0) * static_cast<double>(s.size() - 1);
    const size_t lo = static_cast<size_t>(std::floor(pos));
    const size_t hi = static_cast<size_t>(std::ceil(pos));
    const double w = pos - static_cast<double>(lo);
    return s[lo] * (1.0 - w) + s[hi] * w;
}

} // namespace

WaccResult computeWacc(const WaccInputs& in) {
    WaccResult r;
    r.cost_of_equity = in.risk_free_rate + in.equity_beta * in.equity_risk_premium + in.size_premium;
    r.after_tax_cost_of_debt = in.pre_tax_cost_of_debt * (1.0 - std::clamp(in.tax_rate, 0.0, 0.6));

    const double E = std::max(0.0, in.equity_market_value);
    const double D = std::max(0.0, in.total_debt);
    const double total_capital = E + D;
    if (total_capital > 1e-9) {
        r.weight_equity = E / total_capital;
        r.weight_debt = D / total_capital;
    } else {
        // Zero capital structure on file; invoke Modigliani-Miller and default to 100% equity
        r.weight_equity = 1.0;
        r.weight_debt = 0.0;
    }
    // Clamp away ZIRP fantasies and distressed-debt territory
    r.wacc = std::clamp(r.weight_equity * r.cost_of_equity + r.weight_debt * r.after_tax_cost_of_debt, 0.015, 0.45);
    return r;
}

DcfValuationResult runDcfValuation(const DcfAssumptions& a, const WaccResult& wacc) {
    DcfValuationResult res;
    res.wacc = wacc;
    const int N = std::clamp(a.projection_years, 3, 15);
    if (a.base_revenue <= 0.0 || a.diluted_shares <= 0.0 || wacc.wacc <= 0.005) {
        res.error = "Invalid DCF inputs (revenue, shares, and WACC must be positive).";
        return res;
    }

    res.years.resize(static_cast<size_t>(N));
    double prev_rev = a.base_revenue;
    double pv_sum = 0.0;

    for (int yr = 1; yr <= N; ++yr) {
        auto& y = res.years[static_cast<size_t>(yr - 1)];
        y.year = yr;

        // Multi-stage growth: Stage 1 for years 1..3, linearly fading to Stage 2 by year N
        if (yr <= 3 || N <= 3) {
            y.growth_rate = a.stage1_growth;
        } else {
            const double frac = static_cast<double>(yr - 3) / static_cast<double>(N - 3);
            y.growth_rate = a.stage1_growth * (1.0 - frac) + a.stage2_growth * frac;
        }

        const double margin_frac = static_cast<double>(yr) / static_cast<double>(N);
        y.ebit_margin = a.base_ebit_margin * (1.0 - margin_frac) + a.target_ebit_margin * margin_frac;

        y.revenue = prev_rev * (1.0 + y.growth_rate);
        const double delta_rev = y.revenue - prev_rev;
        y.ebit = y.revenue * y.ebit_margin;
        y.nopat = y.ebit * (1.0 - std::clamp(a.tax_rate, 0.0, 0.6));
        y.da = y.revenue * a.da_pct_revenue;
        y.ebitda = y.ebit + y.da;
        y.capex = y.revenue * a.capex_pct_revenue;
        y.change_nwc = delta_rev * a.nwc_pct_rev_change;
        y.ufcf = y.nopat + y.da - y.capex - y.change_nwc;

        y.discount_factor = 1.0 / std::pow(1.0 + wacc.wacc, static_cast<double>(yr));
        y.pv_ufcf = y.ufcf * y.discount_factor;
        pv_sum += y.pv_ufcf;

        prev_rev = y.revenue;
    }

    res.pv_explicit_fcf = pv_sum;
    const auto& last = res.years.back();
    const double disc_N = last.discount_factor;

    // 1. Gordon Growth Perpetuity Terminal Value (keep wacc > g + 25bps, since infinite EV upsets auditors)
    const double g_capped = std::min(a.terminal_growth, wacc.wacc - 0.0025);
    res.terminal_value_gordon = last.ufcf * (1.0 + g_capped) / (wacc.wacc - g_capped);
    res.pv_terminal_gordon = res.terminal_value_gordon * disc_N;

    // 2. Exit EV/EBITDA Multiple Terminal Value (mark-to-multiple, where the last row drives 80% of EV)
    res.terminal_value_multiple = std::max(0.0, last.ebitda * a.exit_ebitda_multiple);
    res.pv_terminal_multiple = res.terminal_value_multiple * disc_N;

    const double w_gg = std::clamp(a.terminal_weight_gordon, 0.0, 1.0);
    res.enterprise_value_gordon = res.pv_explicit_fcf + res.pv_terminal_gordon;
    res.enterprise_value_multiple = res.pv_explicit_fcf + res.pv_terminal_multiple;
    res.enterprise_value_blended = w_gg * res.enterprise_value_gordon + (1.0 - w_gg) * res.enterprise_value_multiple;

    res.net_debt = a.total_debt - a.cash;
    res.equity_value_gordon = res.enterprise_value_gordon - res.net_debt;
    res.equity_value_multiple = res.enterprise_value_multiple - res.net_debt;
    res.equity_value_blended = res.enterprise_value_blended - res.net_debt;

    res.implied_price_gordon = res.equity_value_gordon / a.diluted_shares;
    res.implied_price_multiple = res.equity_value_multiple / a.diluted_shares;
    res.implied_price_blended = res.equity_value_blended / a.diluted_shares;

    if (a.current_share_price > 1e-6) {
        res.upside_pct = 100.0 * (res.implied_price_blended - a.current_share_price) / a.current_share_price;
    }
    const double pv_tv_blend = w_gg * res.pv_terminal_gordon + (1.0 - w_gg) * res.pv_terminal_multiple;
    if (std::abs(res.enterprise_value_blended) > 1e-6) {
        res.tv_share_of_ev_pct = 100.0 * pv_tv_blend / res.enterprise_value_blended;
    }

    res.ok = std::isfinite(res.implied_price_blended);
    return res;
}

DcfSensitivityGrid computeDcfSensitivityGrid(const DcfAssumptions& a,
                                             const WaccResult& base_wacc,
                                             int grid_size,
                                             double wacc_step,
                                             double g_step) {
    DcfSensitivityGrid grid;
    const int G = std::clamp(grid_size, 3, 11);
    const int half = G / 2;

    grid.wacc_axis.resize(static_cast<size_t>(G));
    grid.term_growth_axis.resize(static_cast<size_t>(G));
    grid.implied_prices.resize(static_cast<size_t>(G * G), 0.0);

    if (!std::isfinite(a.base_revenue) || !std::isfinite(a.diluted_shares) ||
        !std::isfinite(base_wacc.wacc) || !std::isfinite(a.terminal_growth) ||
        a.base_revenue <= 0.0 || a.diluted_shares <= 0.0) {
        return grid;
    }

    for (int i = 0; i < G; ++i) {
        grid.wacc_axis[static_cast<size_t>(i)] = std::max(0.03, base_wacc.wacc + static_cast<double>(i - half) * wacc_step);
        grid.term_growth_axis[static_cast<size_t>(i)] = std::clamp(a.terminal_growth + static_cast<double>(i - half) * g_step, -0.01, 0.08);
    }

    bool any_ok = false;
    for (int r = 0; r < G; ++r) {
        WaccResult wr = base_wacc;
        wr.wacc = grid.wacc_axis[static_cast<size_t>(r)];
        for (int c = 0; c < G; ++c) {
            DcfAssumptions ac = a;
            ac.terminal_growth = grid.term_growth_axis[static_cast<size_t>(c)];
            ac.terminal_weight_gordon = 1.0; // Pure Gordon sensitivity shows exact WACC vs g curvature
            if (wr.wacc <= ac.terminal_growth + 1e-4) {
                grid.implied_prices[static_cast<size_t>(r * G + c)] = std::numeric_limits<double>::quiet_NaN();
                continue;
            }
            const auto val = runDcfValuation(ac, wr);
            if (val.ok) {
                any_ok = true;
                grid.implied_prices[static_cast<size_t>(r * G + c)] = val.implied_price_gordon;
            } else {
                grid.implied_prices[static_cast<size_t>(r * G + c)] = std::numeric_limits<double>::quiet_NaN();
            }
        }
    }

    grid.ok = any_ok;
    return grid;
}

MonteCarloDcfResult runMonteCarloDcf(const DcfAssumptions& a,
                                     const WaccResult& base_wacc,
                                     const MonteCarloDcfConfig& mc_cfg) {
    MonteCarloDcfResult res;
    const int N_sim = std::clamp(mc_cfg.num_simulations, 500, 25000);
    res.num_simulations = N_sim;

    // Parallel multi-core DCF simulation with deterministic per-block RNG seeding
    constexpr size_t kBlock = 256;
    const size_t n_blocks = (static_cast<size_t>(N_sim) + kBlock - 1) / kBlock;
    std::vector<std::vector<double>> block_prices(n_blocks);
    std::vector<double> block_sums(n_blocks, 0.0);
    std::vector<size_t> block_beats_mkt(n_blocks, 0);

    auto splitmix64 = [](uint64_t x) noexcept {
        x += 0x9E3779B97F4A7C15ULL;
        x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
        x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
        return x ^ (x >> 31);
    };

    parallelFor(0, n_blocks, [&](size_t blk) {
        const size_t i_begin = blk * kBlock;
        const size_t i_end = std::min(static_cast<size_t>(N_sim), i_begin + kBlock);
        auto& out_p = block_prices[blk];
        out_p.reserve(i_end - i_begin);

        std::mt19937_64 rng(splitmix64(mc_cfg.seed ^ (blk * 0x9E3779B97F4A7C15ULL)));
        std::normal_distribution<double> gaussian_wish(0.0, 1.0);
        double local_sum = 0.0;
        size_t local_beats_mkt = 0;

        for (size_t i = i_begin; i < i_end; ++i) {
            DcfAssumptions ac = a;
            WaccResult wr = base_wacc;

            // Perturb inputs independently, ceteris paribus, because correlated macro regimes spoil clean histograms
            ac.stage1_growth = std::clamp(a.stage1_growth + mc_cfg.growth_std * gaussian_wish(rng), -0.15, 0.60);
            ac.stage2_growth = std::clamp(a.stage2_growth + 0.5 * mc_cfg.growth_std * gaussian_wish(rng), -0.05, 0.30);
            ac.target_ebit_margin = std::clamp(a.target_ebit_margin + mc_cfg.margin_std * gaussian_wish(rng), 0.02, 0.70);
            wr.wacc = std::clamp(base_wacc.wacc + mc_cfg.wacc_std * gaussian_wish(rng), 0.04, 0.30);
            ac.terminal_growth = std::clamp(a.terminal_growth + mc_cfg.term_growth_std * gaussian_wish(rng), 0.0, wr.wacc - 0.005);

            const auto v = runDcfValuation(ac, wr);
            if (v.ok && std::isfinite(v.implied_price_blended)) {
                out_p.push_back(v.implied_price_blended);
                local_sum += v.implied_price_blended;
                if (v.implied_price_blended > a.current_share_price) ++local_beats_mkt;
            }
        }
        block_sums[blk] = local_sum;
        block_beats_mkt[blk] = local_beats_mkt;
    });

    std::vector<double> prices;
    prices.reserve(static_cast<size_t>(N_sim));
    double sum = 0.0;
    size_t beats_mr_market = 0;
    for (size_t blk = 0; blk < n_blocks; ++blk) {
        prices.insert(prices.end(), block_prices[blk].begin(), block_prices[blk].end());
        sum += block_sums[blk];
        beats_mr_market += block_beats_mkt[blk];
    }

    if (prices.size() < 20) return res;
    std::sort(prices.begin(), prices.end());

    res.mean_price = sum / static_cast<double>(prices.size());
    res.p10_price = quantileSorted(prices, 0.10);
    res.p25_price = quantileSorted(prices, 0.25);
    res.median_price = quantileSorted(prices, 0.50);
    res.p75_price = quantileSorted(prices, 0.75);
    res.p90_price = quantileSorted(prices, 0.90);
    res.prob_undervalued_pct = 100.0 * static_cast<double>(beats_mr_market) / static_cast<double>(prices.size());

    const double lo = quantileSorted(prices, 0.01);
    const double hi = quantileSorted(prices, 0.99);
    const double span = hi - lo;
    if (span > 1e-6) {
        constexpr int kBins = 36;
        const double bw = span / static_cast<double>(kBins);
        res.hist_bin_width = bw;
        res.hist_centers.resize(kBins);
        res.hist_densities.assign(kBins, 0.0);
        for (int b = 0; b < kBins; ++b) {
            res.hist_centers[static_cast<size_t>(b)] = lo + (static_cast<double>(b) + 0.5) * bw;
        }
        size_t in_cnt = 0;
        for (double p : prices) {
            if (p < lo || p > hi) continue;
            int idx = std::clamp(static_cast<int>(std::floor((p - lo) / bw)), 0, kBins - 1);
            res.hist_densities[static_cast<size_t>(idx)] += 1.0;
            ++in_cnt;
        }
        if (in_cnt > 0) {
            for (double& d : res.hist_densities) d /= (static_cast<double>(in_cnt) * bw);
        }
    }

    res.ok = true;
    return res;
}

} // namespace fiskal::quant
