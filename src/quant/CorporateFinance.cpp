#include "quant/CorporateFinance.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <initializer_list>

namespace fiskal::quant {

namespace {

// Guard against division by zero, which in corporate finance is usually marketed as a turnaround story
double safeDiv(double num, double den, double fallback = 0.0) noexcept {
    if (!std::isfinite(num) || !std::isfinite(den) || std::abs(den) < 1e-12) return fallback;
    return num / den;
}

const data::Column* findColMatching(const data::Workbook& wb,
                                    std::initializer_list<const char*> keywords,
                                    std::initializer_list<const char*> exclude_substrings = {}) {
    auto isExcluded = [&](const std::string& low) {
        for (const char* ex : exclude_substrings) {
            if (low.find(ex) != std::string::npos) return true;
        }
        return false;
    };
    // Priority order: keyword priority outer, exact match before substring match
    for (const char* kw : keywords) {
        for (const auto& sheet : wb.sheets) {
            for (const auto& col : sheet.columns) {
                if (col.type != data::ColumnType::Numeric) continue;
                const std::string low = data::toLowerAscii(col.name);
                if (low == kw && !isExcluded(low)) return &col;
            }
        }
        for (const auto& sheet : wb.sheets) {
            for (const auto& col : sheet.columns) {
                if (col.type != data::ColumnType::Numeric) continue;
                const std::string low = data::toLowerAscii(col.name);
                if (low.find(kw) != std::string::npos && !isExcluded(low)) return &col;
            }
        }
    }
    return nullptr;
}

double colValAt(const data::Column* col, size_t r, double fallback = 0.0) noexcept {
    if (!col || r >= col->numeric_values.size()) return fallback;
    const double v = col->numeric_values[r];
    return std::isfinite(v) ? v : fallback;
}

} // namespace

std::vector<FinancialPeriodRow> extractFinancialStatements(const data::Workbook& wb,
                                                           bool* mapped_from_wb,
                                                           double* periods_per_year_out) {
    if (mapped_from_wb) *mapped_from_wb = false;
    if (periods_per_year_out) *periods_per_year_out = 4.0;

    const auto* rev_col = findColMatching(wb, {"revenue", "sales", "turnover", "mrr"});
    const auto* ni_col = findColMatching(wb, {"net_income", "net income", "net_profit", "earnings"});
    const auto* assets_col = findColMatching(wb, {"total_assets", "total assets", "assets"});

    if (!rev_col || (!ni_col && !assets_col)) {
        return {};
    }

    const size_t n = rev_col->size();
    if (n < 2) return {};

    // Locate period labels from the sheet containing Revenue
    const data::Column* period_col = nullptr;
    for (const auto& sheet : wb.sheets) {
        for (const auto& col : sheet.columns) {
            if (&col == rev_col) {
                const int d_idx = sheet.findDateColumnIndex();
                if (d_idx >= 0) period_col = &sheet.columns[static_cast<size_t>(d_idx)];
                break;
            }
        }
    }

    const auto* cogs_col   = findColMatching(wb, {"cogs", "cost_of_goods", "cost_of_revenue"});
    const auto* gp_col     = findColMatching(wb, {"gross_profit", "gross profit"});
    const auto* opex_col   = findColMatching(wb, {"opex", "operating_exp", "sga", "marketing"});
    const auto* ebitda_col = findColMatching(wb, {"ebitda"});
    const auto* ebit_col   = findColMatching(wb, {"ebit", "operating_income", "operating income"}, {"ebitda"});
    const auto* int_col    = findColMatching(wb, {"interest_exp", "interest exp", "interest"});
    const auto* cash_col   = findColMatching(wb, {"cash_and_equiv", "cash_balance", "cash"}, {"flow", "from_op", "_cf"});
    const auto* ar_col     = findColMatching(wb, {"receivable", "ar_"});
    const auto* inv_col    = findColMatching(wb, {"inventory"});
    const auto* cliab_col  = findColMatching(wb, {"current_liab", "current liab"});
    const auto* debt_col   = findColMatching(wb, {"total_debt", "total debt", "debt"});
    const auto* eq_col     = findColMatching(wb, {"equity", "book_value"});
    const auto* ocf_col    = findColMatching(wb, {"operating_cf", "operating cf", "cash_from_op"});
    const auto* capex_col  = findColMatching(wb, {"capex", "capital_exp"});
    const auto* fcf_col    = findColMatching(wb, {"free_cash_flow", "fcf"});
    const auto* dep_col    = findColMatching(wb, {"depreciation", "d&a", "amort"});
    const auto* sh_col     = findColMatching(wb, {"shares"});

    std::vector<FinancialPeriodRow> rows(n);
    for (size_t i = 0; i < n; ++i) {
        auto& r = rows[i];
        if (period_col && i < period_col->size()) {
            r.period_label = period_col->displayValue(i);
            r.timestamp = period_col->numeric_values[i];
        } else {
            r.period_label = "P" + std::to_string(i + 1);
        }

        // Missing line items fall back to mark-to-make-believe industry heuristics
        r.revenue = colValAt(rev_col, i);
        r.cogs = cogs_col ? std::abs(colValAt(cogs_col, i)) : r.revenue * 0.40;
        r.gross_profit = gp_col ? colValAt(gp_col, i) : (r.revenue - r.cogs);
        r.opex = opex_col ? std::abs(colValAt(opex_col, i)) : (r.gross_profit * 0.55);
        r.depreciation = dep_col ? std::abs(colValAt(dep_col, i)) : (r.revenue * 0.04);

        if (ebit_col && ebit_col != ebitda_col) {
            r.ebit = colValAt(ebit_col, i);
        } else {
            r.ebit = r.gross_profit - r.opex;
        }
        r.ebitda = ebitda_col ? colValAt(ebitda_col, i) : (r.ebit + r.depreciation);
        r.interest_expense = int_col ? std::abs(colValAt(int_col, i)) : (r.revenue * 0.015);
        r.net_income = ni_col ? colValAt(ni_col, i) : ((r.ebit - r.interest_expense) * 0.78);

        r.cash = cash_col ? colValAt(cash_col, i) : (r.revenue * 0.80);
        r.receivables = ar_col ? colValAt(ar_col, i) : (r.revenue * 0.35);
        r.inventory = inv_col ? colValAt(inv_col, i) : (r.cogs * 0.25);
        r.current_assets = r.cash + r.receivables + r.inventory;
        r.total_assets = assets_col ? colValAt(assets_col, i) : (r.current_assets * 2.5);
        r.current_liabilities = cliab_col ? colValAt(cliab_col, i) : (r.current_assets * 0.45);
        r.total_debt = debt_col ? colValAt(debt_col, i) : (r.total_assets * 0.25);
        r.equity = eq_col ? colValAt(eq_col, i) : std::max(1.0, r.total_assets - r.total_debt - r.current_liabilities);

        r.operating_cf = ocf_col ? colValAt(ocf_col, i) : (r.net_income + r.depreciation);
        r.capex = capex_col ? std::abs(colValAt(capex_col, i)) : (r.revenue * 0.05);
        r.free_cash_flow = fcf_col ? colValAt(fcf_col, i) : (r.operating_cf - r.capex);
        r.shares_diluted = sh_col ? std::max(1.0, colValAt(sh_col, i, 100.0)) : 100.0;
    }

    // Infer frequency (quarterly vs annual vs monthly) from timestamps
    double ppy = 4.0;
    if (period_col && n >= 2 && std::isfinite(rows[0].timestamp) && std::isfinite(rows[1].timestamp)) {
        const double days = std::abs(rows[1].timestamp - rows[0].timestamp) / 86400.0;
        if (days > 280.0) ppy = 1.0;
        else if (days > 60.0) ppy = 4.0;
        else if (days > 20.0) ppy = 12.0;
    }

    if (mapped_from_wb) *mapped_from_wb = true;
    if (periods_per_year_out) *periods_per_year_out = ppy;
    return rows;
}

CorporateAnalysisReport computeCorporateAnalysis(const std::vector<FinancialPeriodRow>& periods,
                                                 double market_price_per_share,
                                                 double periods_per_year,
                                                 double tax_rate) {
    CorporateAnalysisReport rep;
    rep.periods = periods;
    rep.periods_per_year = std::max(1.0, periods_per_year);
    const size_t n = periods.size();
    if (n < 2) {
        rep.status_note = "Need at least 2 financial reporting periods.";
        return rep;
    }

    const size_t yoy_step = static_cast<size_t>(std::max(1.0, std::round(rep.periods_per_year)));
    const double ann_mult = rep.periods_per_year;
    rep.ratios.resize(n);

    for (size_t i = 0; i < n; ++i) {
        const auto& p = periods[i];
        auto& r = rep.ratios[i];
        r.period_label = p.period_label;

        r.gross_margin = safeDiv(p.gross_profit, p.revenue);
        r.ebitda_margin = safeDiv(p.ebitda, p.revenue);
        r.operating_margin = safeDiv(p.ebit, p.revenue);
        r.net_margin = safeDiv(p.net_income, p.revenue);

        const double ann_rev = p.revenue * ann_mult;
        const double ann_ni = p.net_income * ann_mult;
        const double ann_ebit = p.ebit * ann_mult;
        const double ann_ebitda = p.ebitda * ann_mult;

        r.roe = safeDiv(ann_ni, p.equity);
        r.roa = safeDiv(ann_ni, p.total_assets);
        const double nopat = ann_ebit * (1.0 - std::clamp(tax_rate, 0.0, 0.6));
        const double invested_cap = p.total_debt + p.equity - p.cash;
        r.roic = (invested_cap > 1e-6) ? safeDiv(nopat, invested_cap) : 0.0;

        r.current_ratio = safeDiv(p.current_assets, p.current_liabilities);
        r.quick_ratio = safeDiv(p.cash + p.receivables, p.current_liabilities);
        r.debt_to_equity = safeDiv(p.total_debt, p.equity);
        r.net_debt_to_ebitda = safeDiv(p.total_debt - p.cash, ann_ebitda);
        r.interest_coverage = (p.interest_expense > 1e-6) ? safeDiv(p.ebit, p.interest_expense) : 0.0;

        if (i >= 1 && std::abs(periods[i - 1].revenue) > 1e-9) {
            r.rev_qoq = (p.revenue - periods[i - 1].revenue) / std::abs(periods[i - 1].revenue);
        }
        if (i >= yoy_step) {
            const auto& prev = periods[i - yoy_step];
            if (std::abs(prev.revenue) > 1e-9) {
                r.rev_yoy = (p.revenue - prev.revenue) / std::abs(prev.revenue);
            }
            if (std::abs(prev.net_income) > 1e-9) {
                r.net_income_yoy = (p.net_income - prev.net_income) / std::abs(prev.net_income);
            }
            if (std::abs(prev.free_cash_flow) > 1e-9) {
                r.fcf_yoy = (p.free_cash_flow - prev.free_cash_flow) / std::abs(prev.free_cash_flow);
            }
        }

        // Exact 3-Factor DuPont identity: ROE = Net Margin * Asset Turnover * Equity Multiplier
        r.dupont_net_margin = safeDiv(ann_ni, ann_rev);
        r.dupont_asset_turnover = safeDiv(ann_rev, p.total_assets);
        r.dupont_equity_multiplier = safeDiv(p.total_assets, p.equity);
        r.dupont_roe = r.dupont_net_margin * r.dupont_asset_turnover * r.dupont_equity_multiplier;
    }

    // Revenue CAGR from first to last period
    const double years = static_cast<double>(n - 1) / rep.periods_per_year;
    if (years > 0.25 && periods.front().revenue > 0.0 && periods.back().revenue > 0.0) {
        rep.rev_cagr = std::pow(periods.back().revenue / periods.front().revenue, 1.0 / years) - 1.0;
    }

    // Compute TTM (or latest full-year) totals
    const size_t ttm_len = std::min(n, yoy_step);
    const double scale_ttm = static_cast<double>(yoy_step) / static_cast<double>(ttm_len);
    for (size_t i = n - ttm_len; i < n; ++i) {
        rep.ttm_revenue += periods[i].revenue;
        rep.ttm_ebitda += periods[i].ebitda;
        rep.ttm_ebit += periods[i].ebit;
        rep.ttm_net_income += periods[i].net_income;
        rep.ttm_fcf += periods[i].free_cash_flow;
    }
    rep.ttm_revenue *= scale_ttm;
    rep.ttm_ebitda *= scale_ttm;
    rep.ttm_ebit *= scale_ttm;
    rep.ttm_net_income *= scale_ttm;
    rep.ttm_fcf *= scale_ttm;

    const auto& cur = periods.back();
    rep.latest_cash = cur.cash;
    rep.latest_debt = cur.total_debt;
    rep.latest_equity = cur.equity;
    rep.latest_shares = std::max(1.0, cur.shares_diluted);

    // =========================================================================
    // 1. Altman Z-Score (1968 Public Manufacturing Formula)
    // Z = 1.2*X1 + 1.4*X2 + 3.3*X3 + 0.6*X4 + 1.0*X5
    // =========================================================================
    {
        auto& z = rep.altman_z;
        const double ta = cur.total_assets;
        const double total_liab = std::max(cur.total_assets - cur.equity, cur.total_debt + cur.current_liabilities);
        if (ta > 1e-6 && total_liab > 1e-6) {
            const double wc = cur.current_assets - cur.current_liabilities;
            // Retained earnings proxy: 65% of book equity when the filing declines to elaborate
            const double retained_earnings_proxy = cur.equity * 0.65;
            const double mkt_cap = std::max(1.0, market_price_per_share * cur.shares_diluted);

            z.x1_wc_ta = wc / ta;
            z.x2_re_ta = retained_earnings_proxy / ta;
            z.x3_ebit_ta = rep.ttm_ebit / ta;
            z.x4_mcap_tl = mkt_cap / total_liab;
            z.x5_sales_ta = rep.ttm_revenue / ta;
            z.z_score = 1.2 * z.x1_wc_ta + 1.4 * z.x2_re_ta + 3.3 * z.x3_ebit_ta +
                        0.6 * z.x4_mcap_tl + 1.0 * z.x5_sales_ta;
            if (z.z_score > 2.99) z.zone = "Safe Zone (>2.99)";
            else if (z.z_score >= 1.81) z.zone = "Grey Zone (1.81-2.99)";
            else z.zone = "Distress Risk (<1.81)";
            z.ok = std::isfinite(z.z_score);
        }
    }

    // Helper: sum flow metric over trailing year ending at `end_idx` (inclusive)
    auto trailingYear = [&](size_t end_idx, auto getter) {
        const size_t start = (end_idx + 1 >= yoy_step) ? (end_idx + 1 - yoy_step) : 0;
        const size_t cnt = end_idx - start + 1;
        double sum = 0.0;
        for (size_t k = start; k <= end_idx; ++k) sum += getter(periods[k]);
        return sum * (static_cast<double>(yoy_step) / static_cast<double>(cnt));
    };

    const size_t prior_idx = (n > yoy_step) ? (n - 1 - yoy_step) : 0;
    const auto& prev = periods[prior_idx];

    const double cur_rev_y = trailingYear(n - 1, [](const FinancialPeriodRow& p) { return p.revenue; });
    const double cur_gp_y  = trailingYear(n - 1, [](const FinancialPeriodRow& p) { return p.gross_profit; });
    const double cur_opx_y = trailingYear(n - 1, [](const FinancialPeriodRow& p) { return p.opex; });
    const double cur_ni_y  = trailingYear(n - 1, [](const FinancialPeriodRow& p) { return p.net_income; });
    const double cur_ocf_y = trailingYear(n - 1, [](const FinancialPeriodRow& p) { return p.operating_cf; });
    const double cur_dep_y = trailingYear(n - 1, [](const FinancialPeriodRow& p) { return p.depreciation; });

    const double prv_rev_y = trailingYear(prior_idx, [](const FinancialPeriodRow& p) { return p.revenue; });
    const double prv_gp_y  = trailingYear(prior_idx, [](const FinancialPeriodRow& p) { return p.gross_profit; });
    const double prv_opx_y = trailingYear(prior_idx, [](const FinancialPeriodRow& p) { return p.opex; });
    const double prv_ni_y  = trailingYear(prior_idx, [](const FinancialPeriodRow& p) { return p.net_income; });
    const double prv_dep_y = trailingYear(prior_idx, [](const FinancialPeriodRow& p) { return p.depreciation; });

    // =========================================================================
    // 2. Piotroski F-Score (0-9 Fundamental Quality)
    // =========================================================================
    {
        auto& pf = rep.piotroski_f;
        const double cur_roa = safeDiv(cur_ni_y, cur.total_assets);
        const double prv_roa = safeDiv(prv_ni_y, prev.total_assets);
        const double cur_lev = safeDiv(cur.total_debt, cur.total_assets);
        const double prv_lev = safeDiv(prev.total_debt, prev.total_assets);
        const double cur_cr  = safeDiv(cur.current_assets, cur.current_liabilities);
        const double prv_cr  = safeDiv(prev.current_assets, prev.current_liabilities);
        const double cur_gm  = safeDiv(cur_gp_y, cur_rev_y);
        const double prv_gm  = safeDiv(prv_gp_y, prv_rev_y);
        const double cur_at  = safeDiv(cur_rev_y, cur.total_assets);
        const double prv_at  = safeDiv(prv_rev_y, prev.total_assets);

        auto addCrit = [&](const char* name, bool pass, double a, double b, const char* fmt) {
            char buf[96];
            std::snprintf(buf, sizeof(buf), fmt, a, b);
            pf.criteria.push_back({name, pass, buf});
            if (pass) ++pf.score;
        };

        addCrit("1. Positive ROA", cur_roa > 0.0, cur_roa * 100.0, 0.0, "ROA=%.2f%% (vs %.0f%%)");
        addCrit("2. Positive Operating CF", cur_ocf_y > 0.0, cur_ocf_y, 0.0, "OCF=%.1f (vs %.0f)");
        addCrit("3. Improving ROA", cur_roa > prv_roa, cur_roa * 100.0, prv_roa * 100.0, "%.2f%% vs %.2f%%");
        addCrit("4. Cash Flow Quality (OCF > NI)", cur_ocf_y > cur_ni_y, cur_ocf_y, cur_ni_y, "OCF=%.1f vs NI=%.1f");
        addCrit("5. Lower Leverage (Debt/Assets)", cur_lev <= prv_lev + 1e-6, cur_lev * 100.0, prv_lev * 100.0, "%.2f%% vs %.2f%%");
        addCrit("6. Higher Current Ratio", cur_cr >= prv_cr - 1e-6, cur_cr, prv_cr, "%.2fx vs %.2fx");
        addCrit("7. No Share Dilution", cur.shares_diluted <= prev.shares_diluted + 1e-6, cur.shares_diluted, prev.shares_diluted, "%.2f vs %.2f");
        addCrit("8. Expanding Gross Margin", cur_gm > prv_gm, cur_gm * 100.0, prv_gm * 100.0, "%.2f%% vs %.2f%%");
        addCrit("9. Higher Asset Turnover", cur_at > prv_at, cur_at, prv_at, "%.2fx vs %.2fx");

        if (pf.score >= 7) pf.grade = "Strong Quality (7-9)";
        else if (pf.score >= 4) pf.grade = "Moderate Quality (4-6)";
        else pf.grade = "Weak Fundamentals (0-3)";
        pf.ok = true;
    }

    // =========================================================================
    // 3. Beneish M-Score (8-Variable Earnings Manipulation Forensic Model)
    // =========================================================================
    {
        auto& bm = rep.beneish_m;
        const double cur_ar_to_sales = safeDiv(cur.receivables, cur_rev_y, 0.1);
        const double prv_ar_to_sales = safeDiv(prev.receivables, prv_rev_y, 0.1);
        bm.dsri = safeDiv(cur_ar_to_sales, prv_ar_to_sales, 1.0);

        const double cur_gm = safeDiv(cur_gp_y, cur_rev_y, 0.5);
        const double prv_gm = safeDiv(prv_gp_y, prv_rev_y, 0.5);
        bm.gmi = safeDiv(prv_gm, cur_gm, 1.0);

        // Asset Quality Index: assume 65% of non-current assets are real PPE and not goodwill wishful thinking
        const double cur_ppe = std::max(1.0, (cur.total_assets - cur.current_assets) * 0.65);
        const double prv_ppe = std::max(1.0, (prev.total_assets - prev.current_assets) * 0.65);
        const double cur_aq = std::max(0.01, 1.0 - (cur.current_assets + cur_ppe) / std::max(cur.total_assets, 1.0));
        const double prv_aq = std::max(0.01, 1.0 - (prev.current_assets + prv_ppe) / std::max(prev.total_assets, 1.0));
        bm.aqi = safeDiv(cur_aq, prv_aq, 1.0);

        bm.sgi = safeDiv(cur_rev_y, prv_rev_y, 1.0);

        const double cur_dep_rate = safeDiv(cur_dep_y, cur_dep_y + cur_ppe, 0.08);
        const double prv_dep_rate = safeDiv(prv_dep_y, prv_dep_y + prv_ppe, 0.08);
        bm.depi = safeDiv(prv_dep_rate, cur_dep_rate, 1.0);

        const double cur_sga_rev = safeDiv(cur_opx_y, cur_rev_y, 0.25);
        const double prv_sga_rev = safeDiv(prv_opx_y, prv_rev_y, 0.25);
        bm.sgai = safeDiv(cur_sga_rev, prv_sga_rev, 1.0);

        const double cur_lvg = safeDiv(cur.total_debt + cur.current_liabilities, cur.total_assets, 0.4);
        const double prv_lvg = safeDiv(prev.total_debt + prev.current_liabilities, prev.total_assets, 0.4);
        bm.lvgi = safeDiv(cur_lvg, prv_lvg, 1.0);

        bm.tata = safeDiv(cur_ni_y - cur_ocf_y, cur.total_assets, 0.0);

        bm.m_score = -4.84 + 0.920 * bm.dsri + 0.528 * bm.gmi + 0.404 * bm.aqi +
                     0.892 * bm.sgi + 0.115 * bm.depi - 0.172 * bm.sgai +
                     4.679 * bm.tata - 0.327 * bm.lvgi;
        bm.manipulation_flag = (bm.m_score > -1.78);
        bm.verdict = bm.manipulation_flag
                         ? "Flagged: Elevated Manipulation Risk (M > -1.78)"
                         : "Clean: Unlikely Manipulator (M <= -1.78)";
        bm.ok = std::isfinite(bm.m_score);
    }

    rep.ok = true;
    return rep;
}

} // namespace fiskal::quant
