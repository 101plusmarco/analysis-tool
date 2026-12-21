#include "quant/RiskAnalytics.h"

#include "data/Dataset.h"
#include "quant/DescriptiveStats.h"
#include "quant/MathUtils.h"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <random>

namespace fiskal::quant {

namespace {

constexpr double kPi = 3.14159265358979323846;

double quantileSortedAsc(const std::vector<double>& s, double p) noexcept {
    if (s.empty()) return 0.0;
    const double pos = std::clamp(p, 0.0, 1.0) * static_cast<double>(s.size() - 1);
    const size_t lo = static_cast<size_t>(std::floor(pos));
    const size_t hi = static_cast<size_t>(std::ceil(pos));
    const double w = pos - static_cast<double>(lo);
    return s[lo] * (1.0 - w) + s[hi] * w;
}

VarCvarEstimate empiricalLossVarCvar(const std::vector<double>& sorted_losses_asc, double conf) {
    VarCvarEstimate out;
    out.confidence = conf;
    if (sorted_losses_asc.empty()) return out;
    out.var_loss = std::max(0.0, quantileSortedAsc(sorted_losses_asc, conf));

    // Average of losses strictly at or above VaR quantile
    const size_t n = sorted_losses_asc.size();
    const size_t start = std::min(n - 1, static_cast<size_t>(std::floor(conf * static_cast<double>(n))));
    double sum = 0.0;
    size_t cnt = 0;
    for (size_t i = start; i < n; ++i) {
        sum += sorted_losses_asc[i];
        ++cnt;
    }
    out.cvar_loss = (cnt > 0) ? std::max(out.var_loss, sum / static_cast<double>(cnt)) : out.var_loss;
    return out;
}

// Cornish-Fisher expansion: patch Gaussian quantiles with skew and kurtosis and hope it stays monotone
double cornishFisherZ(double p, double skew, double ex_kurt) noexcept {
    const double z = normalInvCdf(p);
    const double z2 = z * z;
    const double z3 = z2 * z;
    return z + (z2 - 1.0) * skew / 6.0
             + (z3 - 3.0 * z) * ex_kurt / 24.0
             - (2.0 * z3 - 5.0 * z) * (skew * skew) / 36.0;
}

EvtGpdFit fitGpdPotMle(const std::vector<double>& sorted_losses_asc) {
    EvtGpdFit fit;
    const size_t n = sorted_losses_asc.size();
    fit.n_total = n;
    if (n < 30) return fit;

    // Peaks-Over-Threshold at 90th percentile of losses (top 10% tail, at least 12 exceedances)
    const double thresh_q = (n >= 120) ? 0.90 : std::max(0.75, 1.0 - 12.0 / static_cast<double>(n));
    const double u = quantileSortedAsc(sorted_losses_asc, thresh_q);
    fit.threshold_u = u;

    std::vector<double> exc;
    for (double l : sorted_losses_asc) {
        if (l > u) exc.push_back(l - u);
    }
    fit.n_exceedances = exc.size();
    if (exc.size() < 8) return fit;

    double exc_mean = 0.0;
    double exc_max = 0.0;
    for (double y : exc) {
        exc_mean += y;
        exc_max = std::max(exc_max, y);
    }
    exc_mean /= static_cast<double>(exc.size());
    if (exc_mean <= 1e-12) return fit;

    double exc_var = 0.0;
    for (double y : exc) exc_var += (y - exc_mean) * (y - exc_mean);
    exc_var /= static_cast<double>(exc.size());

    // Method-of-moments initial guess for GPD (xi, log(beta))
    const double init_xi = std::clamp(0.5 * (1.0 - (exc_mean * exc_mean) / std::max(exc_var, 1e-18)), -0.35, 0.45);
    double init_beta = std::max(exc_mean * (1.0 - init_xi), 1e-9);
    if (init_xi < 0.0) {
        init_beta = std::max(init_beta, -init_xi * exc_max * 1.05);
    }

    auto negLogLik = [&](const std::vector<double>& p) -> double {
        const double xi = p[0];
        const double beta = std::exp(std::clamp(p[1], -20.0, 10.0));
        if (xi <= -0.49 || xi >= 0.85 || beta <= 1e-12) return 1e250;

        double nll = 0.0;
        if (std::abs(xi) < 1e-5) {
            for (double y : exc) nll += std::log(beta) + y / beta;
        } else {
            for (double y : exc) {
                const double t = 1.0 + xi * y / beta;
                if (t <= 1e-9) return 1e250;
                nll += std::log(beta) + (1.0 + 1.0 / xi) * std::log(t);
            }
        }
        return std::isfinite(nll) ? nll : 1e250;
    };

    const auto opt = nelderMeadMinimize(negLogLik, {init_xi, std::log(init_beta)}, {0.15, 0.35}, 600, 1e-8);
    if (!opt.converged || opt.fval >= 1e200) return fit;

    fit.shape_xi = opt.params[0];
    fit.scale_beta = std::exp(std::clamp(opt.params[1], -20.0, 10.0));
    fit.converged = std::isfinite(fit.shape_xi) && std::isfinite(fit.scale_beta) && fit.scale_beta > 0.0;
    return fit;
}

VarCvarEstimate evalEvtGpdVarCvar(const EvtGpdFit& fit, double conf) {
    VarCvarEstimate out;
    out.confidence = conf;
    if (!fit.converged || fit.n_exceedances == 0 || fit.n_total == 0) return out;

    const double tail_p = 1.0 - conf;
    const double p_u = static_cast<double>(fit.n_exceedances) / static_cast<double>(fit.n_total);
    const double ratio = std::max(p_u / std::max(tail_p, 1e-9), 1.0);

    double var_val = 0.0;
    if (std::abs(fit.shape_xi) < 1e-5) {
        var_val = fit.threshold_u + fit.scale_beta * std::log(ratio);
        out.var_loss = std::max(0.0, var_val);
        out.cvar_loss = out.var_loss + fit.scale_beta;
    } else {
        var_val = fit.threshold_u + (fit.scale_beta / fit.shape_xi) * (std::pow(ratio, fit.shape_xi) - 1.0);
        out.var_loss = std::max(0.0, var_val);
        const double denom = std::max(1.0 - fit.shape_xi, 0.05);
        out.cvar_loss = (out.var_loss + fit.scale_beta - fit.shape_xi * fit.threshold_u) / denom;
    }
    out.cvar_loss = std::max(out.var_loss, out.cvar_loss);
    return out;
}

enum class AssetBucket {
    BroadEquity,
    TechGrowth,
    LongBond,
    GoldCommodity,
    CryptoHighBeta,
    Generic
};

AssetBucket classifyAssetName(const std::string& name) {
    const std::string low = data::toLowerAscii(name);
    if (low.find("btc") != std::string::npos || low.find("eth") != std::string::npos ||
        low.find("crypto") != std::string::npos || low.find("sol") != std::string::npos) {
        return AssetBucket::CryptoHighBeta;
    }
    if (low.find("tlt") != std::string::npos || low.find("bond") != std::string::npos ||
        low.find("treas") != std::string::npos || low.find("agg") != std::string::npos ||
        low.find("ief") != std::string::npos || low.find("us10y") != std::string::npos) {
        return AssetBucket::LongBond;
    }
    if (low.find("gld") != std::string::npos || low.find("gold") != std::string::npos ||
        low.find("xau") != std::string::npos || low.find("comm") != std::string::npos) {
        return AssetBucket::GoldCommodity;
    }
    if (low.find("qqq") != std::string::npos || low.find("tech") != std::string::npos ||
        low.find("ndx") != std::string::npos || low.find("nasdaq") != std::string::npos ||
        low.find("nvda") != std::string::npos || low.find("aapl") != std::string::npos) {
        return AssetBucket::TechGrowth;
    }
    if (low.find("spy") != std::string::npos || low.find("spx") != std::string::npos ||
        low.find("equity") != std::string::npos || low.find("stock") != std::string::npos ||
        low.find("vti") != std::string::npos) {
        return AssetBucket::BroadEquity;
    }
    return AssetBucket::Generic;
}

} // namespace

std::vector<double> toSimpleReturns(const std::vector<double>& series, bool* from_levels) {
    const auto clean = extractFiniteSeries(series);
    if (clean.size() < 3) {
        if (from_levels) *from_levels = false;
        return clean;
    }
    bool all_pos = true;
    double min_v = clean[0], max_v = clean[0];
    for (double v : clean) {
        if (v <= 0.0) all_pos = false;
        min_v = std::min(min_v, v);
        max_v = std::max(max_v, v);
    }
    const bool is_levels = all_pos && (max_v > 1.5 || min_v > 0.5);
    if (from_levels) *from_levels = is_levels;
    if (!is_levels) return clean;

    std::vector<double> rets(clean.size() - 1);
    for (size_t i = 1; i < clean.size(); ++i) {
        rets[i - 1] = (clean[i] - clean[i - 1]) / clean[i - 1];
    }
    return rets;
}

PerformanceMetrics computePerformanceTearsheet(
    const std::vector<double>& returns,
    const std::vector<double>& benchmark_returns,
    const std::vector<std::string>& date_labels,
    double periods_per_year,
    double risk_free_annual) {
    PerformanceMetrics pm;
    pm.periods_per_year = std::max(1.0, periods_per_year);
    pm.risk_free_annual = risk_free_annual;
    const size_t n = returns.size();
    pm.n_periods = n;
    if (n < 3 || !std::isfinite(risk_free_annual)) return pm;
    for (double r : returns) {
        if (!std::isfinite(r)) return pm;
    }

    const double rf_per = risk_free_annual / pm.periods_per_year;
    const double nd = static_cast<double>(n);

    // Equity curve & underwater drawdown
    pm.equity_curve.resize(n);
    pm.underwater_dd.resize(n);
    double wealth = 1.0;
    double peak = 1.0;
    double max_dd = 0.0;
    double sum_dd2 = 0.0;

    double mean_r = 0.0;
    double pos_sum = 0.0, neg_abs_sum = 0.0;
    size_t pos_cnt = 0;

    for (size_t i = 0; i < n; ++i) {
        const double r = returns[i];
        mean_r += r;
        if (r > 0.0) {
            pos_sum += r;
            ++pos_cnt;
        } else if (r < 0.0) {
            neg_abs_sum += -r;
        }
        // Floor wealth at 1e-6 so a -100% wipeout does not break log/power math (margin calls are out of scope)
        wealth *= std::max(1e-6, 1.0 + r);
        pm.equity_curve[i] = wealth;
        if (wealth > peak) peak = wealth;
        const double dd = (wealth - peak) / peak;
        pm.underwater_dd[i] = dd;
        if (dd < max_dd) max_dd = dd;
        sum_dd2 += dd * dd;
    }
    mean_r /= nd;

    pm.total_return = wealth - 1.0;
    const double years = nd / pm.periods_per_year;
    pm.cagr = (wealth > 0.0 && years > 1e-6) ? (std::pow(wealth, 1.0 / years) - 1.0) : 0.0;
    pm.max_drawdown = max_dd;
    pm.ulcer_index = std::sqrt(sum_dd2 / nd);
    pm.hit_rate_pct = 100.0 * static_cast<double>(pos_cnt) / nd;
    // Cap at 99.9 when there are zero losing periods, a state of nature mostly seen in backtests
    pm.profit_factor = (neg_abs_sum > 1e-12) ? (pos_sum / neg_abs_sum) : (pos_sum > 0.0 ? 99.9 : 0.0);

    // Volatility, Downside Deviation, Omega, Sharpe, Sortino, Calmar, Kelly
    double var_r = 0.0;
    double down_sq = 0.0;
    double omega_gain = 0.0, omega_loss = 0.0;
    for (double r : returns) {
        const double d = r - mean_r;
        var_r += d * d;
        const double ex = r - rf_per;
        if (ex < 0.0) down_sq += ex * ex;
        if (ex > 0.0) omega_gain += ex;
        else omega_loss += -ex;
    }
    var_r /= static_cast<double>(n - 1);
    const double sd_per = std::sqrt(std::max(var_r, 0.0));
    const double down_per = std::sqrt(std::max(down_sq / nd, 0.0));

    pm.ann_volatility = sd_per * std::sqrt(pm.periods_per_year);
    pm.downside_deviation = down_per * std::sqrt(pm.periods_per_year);

    const double ann_excess = (mean_r - rf_per) * pm.periods_per_year;
    pm.sharpe = (pm.ann_volatility > 1e-12) ? (ann_excess / pm.ann_volatility) : 0.0;
    pm.sortino = (pm.downside_deviation > 1e-12) ? (ann_excess / pm.downside_deviation) : 0.0;
    pm.calmar = (std::abs(pm.max_drawdown) > 1e-9) ? (pm.cagr / std::abs(pm.max_drawdown)) : 0.0;
    pm.omega = (omega_loss > 1e-12) ? (omega_gain / omega_loss) : (omega_gain > 0.0 ? 99.9 : 1.0);
    // Full Kelly sizing: asymptotically optimal and psychologically unlivable
    pm.kelly_fraction = (var_r > 1e-12) ? ((mean_r - rf_per) / var_r) : 0.0;

    // Extract Top-5 distinct underwater drawdown episodes
    auto dateAt = [&](size_t idx) -> std::string {
        if (idx < date_labels.size() && !date_labels[idx].empty()) return date_labels[idx];
        return "t=" + std::to_string(idx + 1);
    };

    size_t i = 0;
    while (i < n) {
        if (pm.underwater_dd[i] >= -1e-12) {
            ++i;
            continue;
        }
        const size_t peak_i = (i > 0) ? (i - 1) : 0;
        size_t trough_i = i;
        double min_dd = pm.underwater_dd[i];
        size_t j = i;
        while (j < n && pm.underwater_dd[j] < -1e-12) {
            if (pm.underwater_dd[j] < min_dd) {
                min_dd = pm.underwater_dd[j];
                trough_i = j;
            }
            ++j;
        }
        DrawdownEpisode ep;
        ep.peak_idx = peak_i;
        ep.trough_idx = trough_i;
        ep.recovery_idx = (j < n) ? static_cast<int>(j) : -1;
        ep.peak_date = dateAt(peak_i);
        ep.trough_date = dateAt(trough_i);
        ep.recovery_date = (ep.recovery_idx >= 0) ? dateAt(static_cast<size_t>(ep.recovery_idx)) : "Unrecovered";
        ep.max_drawdown = min_dd;
        ep.peak_to_trough_periods = (trough_i >= peak_i) ? (trough_i - peak_i) : 0;
        ep.total_duration_periods = (ep.recovery_idx >= 0)
                                        ? (static_cast<size_t>(ep.recovery_idx) - peak_i)
                                        : (n - 1 - peak_i);
        pm.top_drawdowns.push_back(std::move(ep));
        i = j;
    }
    std::sort(pm.top_drawdowns.begin(), pm.top_drawdowns.end(),
              [](const DrawdownEpisode& a, const DrawdownEpisode& b) { return a.max_drawdown < b.max_drawdown; });
    if (pm.top_drawdowns.size() > 5) pm.top_drawdowns.resize(5);

    // Benchmark-relative metrics (Treynor, Information Ratio, Upside/Downside Capture)
    bool bench_valid = (benchmark_returns.size() == n);
    if (bench_valid) {
        for (double br : benchmark_returns) {
            if (!std::isfinite(br)) {
                bench_valid = false;
                break;
            }
        }
    }
    if (bench_valid) {
        pm.benchmark_curve.resize(n);
        double bw = 1.0;
        double b_mean = 0.0;
        for (size_t k = 0; k < n; ++k) {
            bw *= std::max(1e-6, 1.0 + benchmark_returns[k]);
            pm.benchmark_curve[k] = bw;
            b_mean += benchmark_returns[k];
        }
        b_mean /= nd;

        double cov_rb = 0.0, var_b = 0.0;
        double active_mean = 0.0;
        std::vector<double> active(n);
        double up_p = 1.0, up_b = 1.0;
        double dn_p = 1.0, dn_b = 1.0;
        size_t up_n = 0, dn_n = 0;

        for (size_t k = 0; k < n; ++k) {
            cov_rb += (returns[k] - mean_r) * (benchmark_returns[k] - b_mean);
            var_b += (benchmark_returns[k] - b_mean) * (benchmark_returns[k] - b_mean);
            active[k] = returns[k] - benchmark_returns[k];
            active_mean += active[k];
            if (benchmark_returns[k] > 0.0) {
                up_p *= std::max(1e-6, 1.0 + returns[k]);
                up_b *= std::max(1e-6, 1.0 + benchmark_returns[k]);
                ++up_n;
            } else if (benchmark_returns[k] < 0.0) {
                dn_p *= std::max(1e-6, 1.0 + returns[k]);
                dn_b *= std::max(1e-6, 1.0 + benchmark_returns[k]);
                ++dn_n;
            }
        }
        active_mean /= nd;
        double active_var = 0.0;
        for (double a : active) active_var += (a - active_mean) * (a - active_mean);
        const double te_ann = std::sqrt(active_var / static_cast<double>(n - 1)) * std::sqrt(pm.periods_per_year);
        if (te_ann > 1e-12) {
            pm.information_ratio = (active_mean * pm.periods_per_year) / te_ann;
        }
        const double beta = (var_b > 1e-18) ? (cov_rb / var_b) : std::numeric_limits<double>::quiet_NaN();
        if (std::isfinite(beta) && std::abs(beta) > 1e-6) {
            pm.treynor = ann_excess / beta;
        }
        if (up_n > 0 && std::abs(up_b - 1.0) > 1e-9) {
            pm.upside_capture_pct = 100.0 * (up_p - 1.0) / (up_b - 1.0);
        }
        if (dn_n > 0 && std::abs(dn_b - 1.0) > 1e-9) {
            pm.downside_capture_pct = 100.0 * (dn_p - 1.0) / (dn_b - 1.0);
        }
    }

    pm.ok = true;
    return pm;
}

TailRiskReport computeTailRiskSuite(const std::vector<double>& returns, uint64_t mc_seed) {
    TailRiskReport rep;
    const auto clean = extractFiniteSeries(returns);
    const size_t n = clean.size();
    if (n < 15) return rep;

    const auto stats = computeColumnStats("Returns", clean);
    const double mu = stats.mean;
    const double sd = std::max(stats.std_dev, 1e-12);
    const double skew = stats.skewness;
    const double ekurt = stats.excess_kurtosis;

    std::vector<double> losses(n);
    for (size_t i = 0; i < n; ++i) losses[i] = -clean[i];
    std::sort(losses.begin(), losses.end());

    // 1. Historical
    rep.historical.method_name = "Historical Empirical";
    rep.historical.q90 = empiricalLossVarCvar(losses, 0.90);
    rep.historical.q95 = empiricalLossVarCvar(losses, 0.95);
    rep.historical.q99 = empiricalLossVarCvar(losses, 0.99);

    // 2. Parametric Gaussian (fast, closed-form, and routinely blindsided by 10-sigma Tuesdays)
    auto paramAt = [&](double conf) {
        VarCvarEstimate e;
        e.confidence = conf;
        const double alpha = 1.0 - conf;
        const double z = normalInvCdf(conf); // positive
        e.var_loss = std::max(0.0, -mu + z * sd);
        const double phi_z = std::exp(-0.5 * z * z) / std::sqrt(2.0 * kPi);
        e.cvar_loss = std::max(e.var_loss, -mu + sd * (phi_z / alpha));
        return e;
    };
    rep.parametric.method_name = "Parametric (Gaussian)";
    rep.parametric.q90 = paramAt(0.90);
    rep.parametric.q95 = paramAt(0.95);
    rep.parametric.q99 = paramAt(0.99);

    // 3. Cornish-Fisher (4-moment skewness & kurtosis expansion)
    auto cfAt = [&](double conf) {
        VarCvarEstimate e;
        e.confidence = conf;
        // Return left tail is p = 1 - conf; loss = -(mu + z_CF(p) * sd)
        const double alpha = 1.0 - conf;
        const double z_cf = cornishFisherZ(alpha, skew, ekurt);
        e.var_loss = std::max(0.0, -(mu + z_cf * sd));

        // Numerical tail integration for Cornish-Fisher CVaR over [0, alpha]
        constexpr int kSteps = 64;
        double sum_l = 0.0;
        for (int k = 0; k < kSteps; ++k) {
            const double p = alpha * (static_cast<double>(k) + 0.5) / static_cast<double>(kSteps);
            const double zk = cornishFisherZ(std::clamp(p, 1e-6, 0.5), skew, ekurt);
            sum_l += -(mu + zk * sd);
        }
        e.cvar_loss = std::max(e.var_loss, sum_l / static_cast<double>(kSteps));
        return e;
    };
    rep.cornish_fisher.method_name = "Cornish-Fisher (4-Mom)";
    rep.cornish_fisher.q90 = cfAt(0.90);
    rep.cornish_fisher.q95 = cfAt(0.95);
    rep.cornish_fisher.q99 = cfAt(0.99);

    // 4. Monte Carlo (10,000 draws from Student-t MLE fitted to returns)
    const StudentTFit tfit = fitStudentTMle(clean);
    constexpr size_t kMcDraws = 10000;
    std::vector<double> mc_losses(kMcDraws);
    std::mt19937_64 rng(mc_seed);
    if (tfit.converged && tfit.df > 2.05) {
        std::student_t_distribution<double> tdist(tfit.df);
        for (size_t i = 0; i < kMcDraws; ++i) {
            mc_losses[i] = -(tfit.mu + tfit.scale * tdist(rng));
        }
    } else {
        std::normal_distribution<double> nd(mu, sd);
        for (size_t i = 0; i < kMcDraws; ++i) mc_losses[i] = -nd(rng);
    }
    std::sort(mc_losses.begin(), mc_losses.end());
    rep.monte_carlo.method_name = "Monte Carlo (Student-t)";
    rep.monte_carlo.q90 = empiricalLossVarCvar(mc_losses, 0.90);
    rep.monte_carlo.q95 = empiricalLossVarCvar(mc_losses, 0.95);
    rep.monte_carlo.q99 = empiricalLossVarCvar(mc_losses, 0.99);

    // 5. Extreme Value Theory (for when the left tail declines to behave like a bell curve)
    rep.gpd_fit = fitGpdPotMle(losses);
    rep.evt_pot.method_name = "EVT (POT GPD MLE)";
    if (rep.gpd_fit.converged) {
        rep.evt_pot.q90 = evalEvtGpdVarCvar(rep.gpd_fit, 0.90);
        rep.evt_pot.q95 = evalEvtGpdVarCvar(rep.gpd_fit, 0.95);
        rep.evt_pot.q99 = evalEvtGpdVarCvar(rep.gpd_fit, 0.99);
    } else {
        rep.evt_pot.q90 = rep.historical.q90;
        rep.evt_pot.q95 = rep.historical.q95;
        rep.evt_pot.q99 = rep.historical.q99;
    }

    // Build loss histogram & GPD tail density curve for visual inspection
    const double l_min = losses.front();
    const double l_max = losses.back();
    const double span = l_max - l_min;
    if (span > 1e-12) {
        constexpr int kBins = 32;
        const double bw = span / static_cast<double>(kBins);
        rep.loss_bin_width = bw;
        rep.loss_hist_x.resize(kBins);
        rep.loss_hist_density.assign(kBins, 0.0);
        for (int b = 0; b < kBins; ++b) {
            rep.loss_hist_x[static_cast<size_t>(b)] = l_min + (static_cast<double>(b) + 0.5) * bw;
        }
        for (double l : losses) {
            int idx = std::clamp(static_cast<int>(std::floor((l - l_min) / bw)), 0, kBins - 1);
            rep.loss_hist_density[static_cast<size_t>(idx)] += 1.0 / (static_cast<double>(n) * bw);
        }

        if (rep.gpd_fit.converged) {
            const double p_u = static_cast<double>(rep.gpd_fit.n_exceedances) / static_cast<double>(n);
            const double x0 = rep.gpd_fit.threshold_u;
            const double x1 = std::max(l_max, rep.evt_pot.q99.var_loss * 1.15);
            constexpr size_t kPts = 80;
            rep.gpd_curve_x.resize(kPts);
            rep.gpd_curve_density.resize(kPts);
            for (size_t k = 0; k < kPts; ++k) {
                const double x = x0 + (x1 - x0) * static_cast<double>(k) / static_cast<double>(kPts - 1);
                const double y = x - x0;
                double g = 0.0;
                if (std::abs(rep.gpd_fit.shape_xi) < 1e-5) {
                    g = std::exp(-y / rep.gpd_fit.scale_beta) / rep.gpd_fit.scale_beta;
                } else {
                    const double t = 1.0 + rep.gpd_fit.shape_xi * y / rep.gpd_fit.scale_beta;
                    if (t > 0.0) {
                        g = std::pow(t, -1.0 / rep.gpd_fit.shape_xi - 1.0) / rep.gpd_fit.scale_beta;
                    }
                }
                rep.gpd_curve_x[k] = x;
                rep.gpd_curve_density[k] = p_u * g;
            }
        }
    }

    rep.ok = true;
    return rep;
}

std::vector<CrisisStressScenario> runHistoricalCrisisReplay(
    const std::vector<std::string>& asset_names,
    const std::vector<double>& weights,
    const std::vector<double>& asset_ann_vols) {
    struct Def {
        const char* name;
        const char* period;
        const char* desc;
        double eq, tech, bond, gold, crypto, generic_base;
    };
    static constexpr Def kCrises[3] = {
        {"2008 Global Financial Crisis", "Sep 2008 - Mar 2009",
         "Systemic credit freeze, equity crash (-48%), flight-to-quality Treasury rally (+22%)",
         -0.48, -0.42, +0.22, +0.05, -0.65, -0.35},
        {"2020 COVID-19 Liquidity Shock", "Feb 2020 - Mar 2020",
         "Rapid global lockdown selloff (-34%), Treasury bid (+18%), sharp crypto drawdown (-52%)",
         -0.34, -0.28, +0.18, -0.04, -0.52, -0.28},
        {"2022 Inflation & Rate Shock", "Jan 2022 - Oct 2022",
         "Aggressive Fed tightening: simultaneous equity (-24%/-33%) and long-duration bond (-31%) drawdown",
         -0.24, -0.33, -0.31, -0.02, -0.64, -0.25}
    };

    const size_t k = std::min(asset_names.size(), weights.size());
    std::vector<CrisisStressScenario> out;
    if (k == 0) return out;

    for (const auto& c : kCrises) {
        CrisisStressScenario sc;
        sc.scenario_name = c.name;
        sc.period_label = c.period;
        sc.description = c.desc;

        double total_pnl = 0.0;
        double worst_contrib = 1e9;
        double best_contrib = -1e9;

        for (size_t i = 0; i < k; ++i) {
            const AssetBucket b = classifyAssetName(asset_names[i]);
            double shock = c.generic_base;
            switch (b) {
                case AssetBucket::BroadEquity:    shock = c.eq; break;
                case AssetBucket::TechGrowth:     shock = c.tech; break;
                case AssetBucket::LongBond:       shock = c.bond; break;
                case AssetBucket::GoldCommodity:  shock = c.gold; break;
                case AssetBucket::CryptoHighBeta: shock = c.crypto; break;
                case AssetBucket::Generic:
                    if (i < asset_ann_vols.size() && std::isfinite(asset_ann_vols[i]) && asset_ann_vols[i] > 0.01) {
                        // Scale generic shock by realized vol relative to 16% equity vol, ceteris paribus
                        shock = std::clamp(c.generic_base * (asset_ann_vols[i] / 0.16), -0.80, 0.30);
                    }
                    break;
            }

            const double contrib = weights[i] * shock;
            total_pnl += contrib;

            AssetStressImpact imp;
            imp.asset_name = asset_names[i];
            imp.weight = weights[i];
            imp.shock_pct = shock * 100.0;
            imp.pnl_contribution_pct = contrib * 100.0;
            sc.impacts.push_back(imp);

            if (contrib < worst_contrib) {
                worst_contrib = contrib;
                sc.worst_asset = asset_names[i];
            }
            if (contrib > best_contrib) {
                best_contrib = contrib;
                sc.best_hedge = asset_names[i];
            }
        }

        sc.portfolio_pnl_pct = total_pnl * 100.0;
        sc.portfolio_pnl_usd_1m = total_pnl * 1000000.0;
        out.push_back(std::move(sc));
    }

    return out;
}

} // namespace fiskal::quant
