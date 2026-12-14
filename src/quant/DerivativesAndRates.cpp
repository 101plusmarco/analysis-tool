#include "quant/DerivativesAndRates.h"

#include "quant/MathUtils.h"

#include <Eigen/Dense>

#include <algorithm>
#include <cmath>

namespace fiskal::quant {

namespace {

constexpr double kInvSqrt2Pi = 0.39894228040143267794;

double stdNormPdf(double x) noexcept {
    return kInvSqrt2Pi * std::exp(-0.5 * x * x);
}

double bondPriceAtYield(const BondInputs& in, double y) noexcept {
    const int freq = std::max(1, in.frequency);
    const int n_periods = std::max(1, static_cast<int>(std::round(in.maturity_years * static_cast<double>(freq))));
    const double c = in.face_value * in.coupon_rate / static_cast<double>(freq);
    const double r = y / static_cast<double>(freq);

    double price = 0.0;
    for (int t = 1; t <= n_periods; ++t) {
        const double cf = c + ((t == n_periods) ? in.face_value : 0.0);
        price += cf / std::pow(1.0 + r, static_cast<double>(t));
    }
    return price;
}

} // namespace

BlackScholesResult priceBlackScholes(const OptionInputs& in) {
    BlackScholesResult res;
    const double S = in.spot;
    const double K = in.strike;
    const double T = in.time_years;
    const double r = in.risk_free;
    const double q = in.div_yield;
    const double sigma = in.volatility;

    if (S <= 0.0 || K <= 0.0 || T <= 0.0 || sigma <= 0.0) {
        return res;
    }

    const double sqrtT = std::sqrt(T);
    const double sigSqrtT = sigma * sqrtT;
    const double df_r = std::exp(-r * T);
    const double df_q = std::exp(-q * T);

    const double d1 = (std::log(S / K) + (r - q + 0.5 * sigma * sigma) * T) / sigSqrtT;
    const double d2 = d1 - sigSqrtT;
    const double nd1 = normalCdf(d1);
    const double nd2 = normalCdf(d2);
    const double pdf_d1 = stdNormPdf(d1);

    res.d1 = d1;
    res.d2 = d2;

    if (in.type == OptionType::Call) {
        res.price = S * df_q * nd1 - K * df_r * nd2;
        res.intrinsic = std::max(0.0, S - K);
        res.delta = df_q * nd1;
        res.theta = -(S * df_q * pdf_d1 * sigma) / (2.0 * sqrtT)
                    - r * K * df_r * nd2
                    + q * S * df_q * nd1;
        res.rho = K * T * df_r * nd2;
    } else {
        const double nmd1 = normalCdf(-d1);
        const double nmd2 = normalCdf(-d2);
        res.price = K * df_r * nmd2 - S * df_q * nmd1;
        res.intrinsic = std::max(0.0, K - S);
        res.delta = -df_q * nmd1;
        res.theta = -(S * df_q * pdf_d1 * sigma) / (2.0 * sqrtT)
                    + r * K * df_r * nmd2
                    - q * S * df_q * nmd1;
        res.rho = -K * T * df_r * nmd2;
    }

    res.time_value = res.price - res.intrinsic;
    res.gamma = (df_q * pdf_d1) / (S * sigSqrtT);
    res.vega = S * df_q * pdf_d1 * sqrtT;
    res.vanna = -df_q * pdf_d1 * (d2 / sigma);
    res.volga = res.vega * (d1 * d2 / sigma);
    res.ok = std::isfinite(res.price);
    return res;
}

ImpliedVolResult solveImpliedVolatility(const OptionInputs& base_in, double market_price, double tol) {
    ImpliedVolResult out;
    if (base_in.spot <= 0.0 || base_in.strike <= 0.0 || base_in.time_years <= 0.0 || market_price <= 0.0) {
        out.error = "Invalid inputs for implied volatility solver.";
        return out;
    }

    // No-arbitrage lower bound check
    const double df_r = std::exp(-base_in.risk_free * base_in.time_years);
    const double df_q = std::exp(-base_in.div_yield * base_in.time_years);
    const double lb = (base_in.type == OptionType::Call)
                          ? std::max(0.0, base_in.spot * df_q - base_in.strike * df_r)
                          : std::max(0.0, base_in.strike * df_r - base_in.spot * df_q);
    if (market_price < lb - 1e-6) {
        out.error = "Market price violates no-arbitrage lower bound.";
        return out;
    }

    auto f = [&](double sig) {
        OptionInputs in = base_in;
        in.volatility = sig;
        return priceBlackScholes(in).price - market_price;
    };

    // 1. Fast Newton-Raphson with Brenner-Subrahmanyam / 0.25 initial guess
    double sigma = std::clamp(std::sqrt(2.0 * 3.141592653589793 / base_in.time_years) * market_price / base_in.spot, 0.05, 1.5);
    for (int iter = 1; iter <= 25; ++iter) {
        OptionInputs in = base_in;
        in.volatility = sigma;
        const auto bs = priceBlackScholes(in);
        const double diff = bs.price - market_price;
        if (std::abs(diff) < tol) {
            out.implied_vol = sigma;
            out.iterations = iter;
            out.converged = true;
            return out;
        }
        if (bs.vega < 1e-7) break; // Drop to Brent fallback
        const double next = sigma - diff / bs.vega;
        if (!std::isfinite(next) || next <= 1e-5 || next >= 5.0) break;
        sigma = next;
    }

    // 2. Brent's method bracketed fallback on [1e-5, 5.0]
    out.used_brent_fallback = true;
    double a = 1e-5, b = 5.0;
    double fa = f(a), fb = f(b);
    if (fa * fb > 0.0) {
        out.error = "Implied volatility outside [0.001%, 500%] bracket.";
        return out;
    }
    double c = a, fc = fa;
    double d = b - a, e = d;
    for (int iter = 1; iter <= 100; ++iter) {
        if ((fb > 0.0 && fc > 0.0) || (fb < 0.0 && fc < 0.0)) {
            c = a; fc = fa; d = e = b - a;
        }
        if (std::abs(fc) < std::abs(fb)) {
            a = b; b = c; c = a;
            fa = fb; fb = fc; fc = fa;
        }
        const double tol1 = 2.0 * 1e-15 * std::abs(b) + 0.5 * tol;
        const double xm = 0.5 * (c - b);
        if (std::abs(xm) <= tol1 || std::abs(fb) < tol) {
            out.implied_vol = b;
            out.iterations = iter;
            out.converged = true;
            return out;
        }
        if (std::abs(e) >= tol1 && std::abs(fa) > std::abs(fb)) {
            const double s = fb / fa;
            double p = 0.0, q = 0.0;
            if (a == c) {
                p = 2.0 * xm * s;
                q = 1.0 - s;
            } else {
                q = fa / fc;
                const double r_val = fb / fc;
                p = s * (2.0 * xm * q * (q - r_val) - (b - a) * (r_val - 1.0));
                q = (q - 1.0) * (r_val - 1.0) * (s - 1.0);
            }
            if (p > 0.0) q = -q;
            p = std::abs(p);
            const double min1 = 3.0 * xm * q - std::abs(tol1 * q);
            const double min2 = std::abs(e * q);
            if (2.0 * p < std::min(min1, min2)) {
                e = d;
                d = p / q;
            } else {
                d = xm;
                e = d;
            }
        } else {
            d = xm;
            e = d;
        }
        a = b; fa = fb;
        b += (std::abs(d) > tol1) ? d : (xm >= 0.0 ? tol1 : -tol1);
        fb = f(b);
    }

    out.implied_vol = b;
    out.converged = std::abs(fb) < 1e-5;
    return out;
}

BinomialTreeResult priceBinomialTree(const OptionInputs& in, int steps) {
    BinomialTreeResult res;
    const int N = std::clamp(steps, 10, 600);
    res.steps = N;
    if (!std::isfinite(in.spot) || !std::isfinite(in.strike) || !std::isfinite(in.time_years) ||
        !std::isfinite(in.volatility) || !std::isfinite(in.risk_free) || !std::isfinite(in.div_yield) ||
        in.spot <= 0.0 || in.strike <= 0.0 || in.time_years <= 0.0 || in.volatility <= 0.0) {
        return res;
    }

    const double dt = in.time_years / static_cast<double>(N);
    const double u = std::exp(in.volatility * std::sqrt(dt));
    const double d = 1.0 / u;
    const double disc = std::exp(-in.risk_free * dt);
    const double growth = std::exp((in.risk_free - in.div_yield) * dt);
    const double p = (growth - d) / (u - d);
    if (!std::isfinite(p) || p <= 0.0 || p >= 1.0) return res;

    auto payoff = [&](double s) {
        return (in.type == OptionType::Call) ? std::max(0.0, s - in.strike) : std::max(0.0, in.strike - s);
    };

    std::vector<double> euro(static_cast<size_t>(N + 1));
    std::vector<double> amer(static_cast<size_t>(N + 1));
    for (int j = 0; j <= N; ++j) {
        const double st = in.spot * std::pow(u, static_cast<double>(2 * j - N));
        euro[static_cast<size_t>(j)] = amer[static_cast<size_t>(j)] = payoff(st);
    }

    double a20 = 0.0, a21 = 0.0, a22 = 0.0;
    double a10 = 0.0, a11 = 0.0;

    for (int i = N - 1; i >= 0; --i) {
        for (int j = 0; j <= i; ++j) {
            euro[static_cast<size_t>(j)] = disc * (p * euro[static_cast<size_t>(j + 1)] + (1.0 - p) * euro[static_cast<size_t>(j)]);
            const double cont = disc * (p * amer[static_cast<size_t>(j + 1)] + (1.0 - p) * amer[static_cast<size_t>(j)]);
            const double st = in.spot * std::pow(u, static_cast<double>(2 * j - i));
            amer[static_cast<size_t>(j)] = std::max(cont, payoff(st));
        }
        if (i == 2) { a20 = amer[0]; a21 = amer[1]; a22 = amer[2]; }
        if (i == 1) { a10 = amer[0]; a11 = amer[1]; }
    }

    res.european_price = euro[0];
    res.american_price = amer[0];
    res.early_exercise_premium = std::max(0.0, amer[0] - euro[0]);

    const double su = in.spot * u;
    const double sd = in.spot * d;
    res.delta = (a11 - a10) / (su - sd);

    const double suu = in.spot * u * u;
    const double sdd = in.spot * d * d;
    const double d_up = (a22 - a21) / (suu - in.spot);
    const double d_dn = (a21 - a20) / (in.spot - sdd);
    res.gamma = (d_up - d_dn) / (0.5 * (suu - sdd));
    res.ok = std::isfinite(res.american_price);
    return res;
}

std::vector<VolSmilePoint> buildVolatilitySmile(const OptionInputs& atm_in,
                                                double skew_slope,
                                                double smile_convexity) {
    std::vector<VolSmilePoint> pts;
    constexpr int kCount = 17;
    pts.reserve(kCount);
    for (int i = 0; i < kCount; ++i) {
        const double m = 0.75 + 0.50 * static_cast<double>(i) / static_cast<double>(kCount - 1);
        const double strike = atm_in.spot * m;
        const double log_m = std::log(m);
        // Realistic equity volatility smile parameterization -> price -> invert with IV solver
        const double true_iv = std::clamp(atm_in.volatility + skew_slope * log_m + smile_convexity * log_m * log_m, 0.05, 1.50);

        OptionInputs opt = atm_in;
        opt.strike = strike;
        opt.volatility = true_iv;
        const auto bs = priceBlackScholes(opt);
        const auto iv = solveImpliedVolatility(opt, bs.price);

        pts.push_back({strike, m, bs.price, iv.converged ? iv.implied_vol : true_iv});
    }
    return pts;
}

BondAnalyticsResult priceFixedRateBond(const BondInputs& in) {
    BondAnalyticsResult res;
    if (!std::isfinite(in.face_value) || !std::isfinite(in.coupon_rate) ||
        !std::isfinite(in.maturity_years) || !std::isfinite(in.ytm) ||
        in.face_value <= 0.0 || in.maturity_years <= 0.0 || in.frequency <= 0) {
        return res;
    }

    const int freq = std::max(1, in.frequency);
    const int n_per = std::max(1, static_cast<int>(std::round(in.maturity_years * static_cast<double>(freq))));
    const double c = in.face_value * in.coupon_rate / static_cast<double>(freq);
    const double r = in.ytm / static_cast<double>(freq);
    if (1.0 + r <= 1e-6) return res;

    double price = 0.0;
    double weighted_t = 0.0;
    double conv_sum = 0.0;
    for (int t = 1; t <= n_per; ++t) {
        const double cf = c + ((t == n_per) ? in.face_value : 0.0);
        const double df = 1.0 / std::pow(1.0 + r, static_cast<double>(t));
        const double pv = cf * df;
        price += pv;
        const double t_yrs = static_cast<double>(t) / static_cast<double>(freq);
        weighted_t += t_yrs * pv;
        conv_sum += pv * static_cast<double>(t) * static_cast<double>(t + 1);
    }

    if (!std::isfinite(price) || price <= 1e-12) return res;
    res.price = price;
    res.current_yield = (in.face_value * in.coupon_rate) / price;
    res.macaulay_duration = weighted_t / price;
    res.modified_duration = res.macaulay_duration / (1.0 + r);
    res.convexity = conv_sum / (price * std::pow(1.0 + r, 2.0) * static_cast<double>(freq * freq));
    res.dv01 = res.modified_duration * price * 0.0001;

    // Price-yield convexity curve around current YTM (always strictly ascending yields)
    constexpr int kPts = 41;
    const double y_lo = std::max(-0.5 * static_cast<double>(freq) + 0.01, std::min(0.001, in.ytm - 0.035));
    const double y_lo_clamped = std::max(y_lo, in.ytm - 0.035);
    const double y_hi = std::max(y_lo_clamped + 0.02, in.ytm + 0.035);
    res.curve_yields.resize(kPts);
    res.curve_prices.resize(kPts);
    for (int i = 0; i < kPts; ++i) {
        const double yv = y_lo_clamped + (y_hi - y_lo_clamped) * static_cast<double>(i) / static_cast<double>(kPts - 1);
        res.curve_yields[static_cast<size_t>(i)] = yv * 100.0;
        res.curve_prices[static_cast<size_t>(i)] = bondPriceAtYield(in, yv);
    }

    res.ok = std::isfinite(res.modified_duration) && std::isfinite(res.convexity);
    return res;
}

double solveBondYtm(const BondInputs& base_in, double market_price, bool* converged) {
    if (converged) *converged = false;
    if (!std::isfinite(market_price) || market_price <= 0.0 ||
        !std::isfinite(base_in.face_value) || base_in.face_value <= 0.0 ||
        !std::isfinite(base_in.maturity_years) || base_in.maturity_years <= 0.0 ||
        base_in.frequency <= 0) {
        return base_in.ytm;
    }

    double lo = -0.05, hi = 0.50;
    double flo = bondPriceAtYield(base_in, lo) - market_price;
    double fhi = bondPriceAtYield(base_in, hi) - market_price;
    if (flo * fhi > 0.0) return base_in.ytm;

    for (int iter = 0; iter < 80; ++iter) {
        const double mid = 0.5 * (lo + hi);
        const double fm = bondPriceAtYield(base_in, mid) - market_price;
        if (std::abs(fm) < 1e-8 || std::abs(hi - lo) < 1e-10) {
            if (converged) *converged = true;
            return mid;
        }
        if (fm * flo > 0.0) {
            lo = mid;
            flo = fm;
        } else {
            hi = mid;
        }
    }
    if (converged) *converged = true;
    return 0.5 * (lo + hi);
}

double evalNelsonSiegelSpot(double tau, double b0, double b1, double b2, double lam) noexcept {
    const double x = std::max(tau, 1e-5) / std::max(lam, 1e-4);
    const double f1 = (1.0 - std::exp(-x)) / x;
    const double f2 = f1 - std::exp(-x);
    return b0 + b1 * f1 + b2 * f2;
}

double evalNelsonSiegelForward(double tau, double b0, double b1, double b2, double lam) noexcept {
    const double x = std::max(tau, 1e-5) / std::max(lam, 1e-4);
    const double ex = std::exp(-x);
    return b0 + b1 * ex + b2 * x * ex;
}

NelsonSiegelResult fitNelsonSiegelCurve(const std::vector<double>& tenors_years,
                                        const std::vector<double>& yields_decimal) {
    NelsonSiegelResult res;
    const size_t n = std::min(tenors_years.size(), yields_decimal.size());
    if (n < 4) return res;
    for (size_t i = 0; i < n; ++i) {
        if (!std::isfinite(tenors_years[i]) || tenors_years[i] <= 0.0 || !std::isfinite(yields_decimal[i])) {
            return res;
        }
    }

    res.obs_tenors.assign(tenors_years.begin(), tenors_years.begin() + static_cast<ptrdiff_t>(n));
    res.obs_yields.assign(yields_decimal.begin(), yields_decimal.begin() + static_cast<ptrdiff_t>(n));

    auto fitForLambda = [&](double lam, Eigen::Vector3d& beta_out) -> double {
        Eigen::MatrixXd X(static_cast<Eigen::Index>(n), 3);
        Eigen::VectorXd y(static_cast<Eigen::Index>(n));
        for (size_t i = 0; i < n; ++i) {
            const double x = std::max(res.obs_tenors[i], 1e-4) / lam;
            const double f1 = (1.0 - std::exp(-x)) / x;
            const double f2 = f1 - std::exp(-x);
            X(static_cast<Eigen::Index>(i), 0) = 1.0;
            X(static_cast<Eigen::Index>(i), 1) = f1;
            X(static_cast<Eigen::Index>(i), 2) = f2;
            y(static_cast<Eigen::Index>(i)) = res.obs_yields[i];
        }
        const auto ols = solveOls(X, y);
        if (!ols.ok) return 1e200;
        beta_out = ols.beta.head<3>();
        return ols.residuals.squaredNorm();
    };

    // Grid search over lambda in [0.25, 8.0] + golden-section refinement
    double best_lam = 1.5;
    double best_sse = 1e190;
    bool found_valid = false;
    Eigen::Vector3d best_beta(0.04, -0.01, 0.0);

    for (int k = 0; k <= 80; ++k) {
        const double lam = 0.25 + 7.75 * static_cast<double>(k) / 80.0;
        Eigen::Vector3d b = Eigen::Vector3d::Zero();
        const double sse = fitForLambda(lam, b);
        if (sse < 1e190 && sse < best_sse) {
            best_sse = sse;
            best_lam = lam;
            best_beta = b;
            found_valid = true;
        }
    }
    if (!found_valid) return res;

    double lo = std::max(0.15, best_lam - 0.25);
    double hi = std::min(10.0, best_lam + 0.25);
    constexpr double kInvPhi = 0.6180339887498949;
    Eigen::Vector3d bc = Eigen::Vector3d::Zero();
    Eigen::Vector3d bd = Eigen::Vector3d::Zero();
    double c = hi - kInvPhi * (hi - lo);
    double d = lo + kInvPhi * (hi - lo);
    double fc = fitForLambda(c, bc);
    double fd = fitForLambda(d, bd);
    for (int iter = 0; iter < 30; ++iter) {
        if (fc < fd) {
            hi = d; d = c; fd = fc;
            c = hi - kInvPhi * (hi - lo);
            fc = fitForLambda(c, bc);
        } else {
            lo = c; c = d; fc = fd;
            d = lo + kInvPhi * (hi - lo);
            fd = fitForLambda(d, bd);
        }
    }
    const double fin_lam = 0.5 * (lo + hi);
    Eigen::Vector3d fin_b = Eigen::Vector3d::Zero();
    const double fin_sse = fitForLambda(fin_lam, fin_b);
    if (fin_sse < 1e190 && fin_sse <= best_sse) {
        best_lam = fin_lam;
        best_beta = fin_b;
        best_sse = fin_sse;
    }

    res.beta0 = best_beta(0);
    res.beta1 = best_beta(1);
    res.beta2 = best_beta(2);
    res.lambda = best_lam;
    res.rmse_bps = std::sqrt(best_sse / static_cast<double>(n)) * 10000.0;

    // Evaluate smooth spot & instantaneous forward curves from 0.25Y to 30Y
    constexpr int kGrid = 120;
    const double max_tau = std::max(30.0, *std::max_element(res.obs_tenors.begin(), res.obs_tenors.end()));
    res.grid_tenors.resize(kGrid);
    res.fitted_spot_curve.resize(kGrid);
    res.implied_forward_curve.resize(kGrid);
    for (int i = 0; i < kGrid; ++i) {
        const double tau = 0.25 + (max_tau - 0.25) * static_cast<double>(i) / static_cast<double>(kGrid - 1);
        res.grid_tenors[static_cast<size_t>(i)] = tau;
        res.fitted_spot_curve[static_cast<size_t>(i)] = evalNelsonSiegelSpot(tau, res.beta0, res.beta1, res.beta2, res.lambda);
        res.implied_forward_curve[static_cast<size_t>(i)] = evalNelsonSiegelForward(tau, res.beta0, res.beta1, res.beta2, res.lambda);
    }

    res.ok = true;
    return res;
}

bool extractYieldCurveFromWorkbook(const data::Workbook& wb,
                                   std::vector<double>& tenors_out,
                                   std::vector<double>& yields_out) {
    tenors_out.clear();
    yields_out.clear();

    struct TenorMatch { const char* token; double years; };
    static constexpr TenorMatch kTenors[] = {
        {"3m", 0.25}, {"6m", 0.50}, {"1y", 1.0}, {"2y", 2.0},
        {"3y", 3.0}, {"5y", 5.0}, {"7y", 7.0}, {"10y", 10.0},
        {"20y", 20.0}, {"30y", 30.0}
    };

    for (const auto& sheet : wb.sheets) {
        std::vector<std::pair<double, double>> found;
        for (const auto& col : sheet.columns) {
            if (col.type != data::ColumnType::Numeric) continue;
            const std::string low = data::toLowerAscii(col.name);
            for (const auto& tm : kTenors) {
                if (low.find(tm.token) != std::string::npos) {
                    // Last finite observation
                    for (size_t i = col.numeric_values.size(); i-- > 0;) {
                        double v = col.numeric_values[i];
                        if (std::isfinite(v)) {
                            if (v > 0.5) v *= 0.01; // convert percent to decimal if unformatted
                            found.emplace_back(tm.years, v);
                            break;
                        }
                    }
                    break;
                }
            }
        }
        if (found.size() >= 4) {
            std::sort(found.begin(), found.end());
            for (const auto& [t, y] : found) {
                tenors_out.push_back(t);
                yields_out.push_back(y);
            }
            return true;
        }
    }
    return false;
}

} // namespace fiskal::quant
