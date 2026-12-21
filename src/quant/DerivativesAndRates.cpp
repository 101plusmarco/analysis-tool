#include "quant/DerivativesAndRates.h"

#include "quant/MathUtils.h"
#include "quant/ParallelFor.h"

#include <Eigen/Dense>

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <limits>
#include <random>

namespace fiskal::quant {

namespace {

constexpr double kPi = 3.14159265358979323846;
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

// Black-Scholes-Merton: constant vol, frictionless markets, and continuous hedging in a spherical-cow universe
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

    // No-arbitrage lower bound check (free lunches are priced out before root finding)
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
        if (bs.vega < 1e-7) break; // Deep ITM/OTM vega vanished; defer to Brent before Newton leaves orbit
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
    // Risk-neutral probability escaped (0, 1); discrete lattice admits arbitrage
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
                            if (v > 0.5) v *= 0.01; // Assume yields above 50% are percent-quoted, not sovereign hyperinflation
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

// ==============================================================================
// Exotic Derivatives, Stochastic Volatility & Svensson Yield Curve Models
// ==============================================================================

namespace {

// 16-point Gauss-Legendre nodes & weights on [-1, 1] (symmetric positive half)
constexpr std::array<double, 8> kGlNodes16 = {
    0.09501250983763744019, 0.28160355077925891323,
    0.45801677765722738634, 0.61787624440264374845,
    0.75540440835500303390, 0.86563120238783174388,
    0.94457502307323257608, 0.98940093499164993260
};
constexpr std::array<double, 8> kGlWeights16 = {
    0.18945061045506849629, 0.18260341504492358887,
    0.16915651939500253819, 0.14959598881657673208,
    0.12462897125553387205, 0.09515851168249278481,
    0.06225352393864789286, 0.02715245941175409485
};

std::complex<double> hestonCharFunc(std::complex<double> u, const HestonInputs& in) noexcept {
    const std::complex<double> i(0.0, 1.0);
    const double xi = std::max(in.xi, 1e-6);
    const double xi2 = xi * xi;
    const double T = in.time_years;

    // Albrecher et al. (2007) "Little Heston Trap" formulation so complex log branch cuts do not wreck long tenors
    const std::complex<double> b = in.kappa - in.rho * xi * i * u;
    std::complex<double> d = std::sqrt(b * b + xi2 * (i * u + u * u));
    if (d.real() < 0.0) d = -d;

    const std::complex<double> g = (b - d) / (b + d);
    const std::complex<double> exp_mdT = std::exp(-d * T);
    const std::complex<double> one_minus_g = 1.0 - g;
    const std::complex<double> one_minus_ge = 1.0 - g * exp_mdT;

    const std::complex<double> C =
        i * u * (in.risk_free - in.div_yield) * T +
        (in.kappa * in.theta / xi2) * ((b - d) * T - 2.0 * std::log(one_minus_ge / one_minus_g));
    const std::complex<double> D = ((b - d) / xi2) * ((1.0 - exp_mdT) / one_minus_ge);

    return std::exp(C + D * in.v0 + i * u * std::log(in.spot));
}

} // namespace

HestonResult priceHestonOption(const HestonInputs& in) {
    HestonResult res;
    if (!std::isfinite(in.spot) || !std::isfinite(in.strike) || !std::isfinite(in.time_years) ||
        !std::isfinite(in.risk_free) || !std::isfinite(in.div_yield) ||
        !std::isfinite(in.v0) || !std::isfinite(in.kappa) || !std::isfinite(in.theta) ||
        !std::isfinite(in.xi) || !std::isfinite(in.rho) ||
        in.spot <= 0.0 || in.strike <= 0.0 || in.time_years <= 1e-8 ||
        in.v0 <= 0.0 || in.kappa <= 0.0 || in.theta <= 0.0 || in.xi < 0.0 ||
        in.rho <= -0.999 || in.rho >= 0.999) {
        return res;
    }

    const double xi2 = in.xi * in.xi;
    res.feller_ratio = (xi2 > 1e-12) ? (2.0 * in.kappa * in.theta / xi2) : 1e6;
    res.feller_satisfied = (2.0 * in.kappa * in.theta > xi2);

    // Degenerate zero vol-of-vol limit reduces analytically to Black-Scholes with integrated variance
    if (in.xi < 1e-5) {
        const double avg_var = in.theta + (in.v0 - in.theta) * (1.0 - std::exp(-in.kappa * in.time_years)) /
                                              (in.kappa * in.time_years);
        OptionInputs bs_in{in.type, in.spot, in.strike, in.time_years, in.risk_free, in.div_yield,
                           std::sqrt(std::max(avg_var, 1e-12))};
        const auto bs = priceBlackScholes(bs_in);
        if (!bs.ok) return res;
        res.price = bs.price;
        res.implied_bsm_vol = bs_in.volatility;
        res.ok = true;
        return res;
    }

    const double logK = std::log(in.strike);
    const double df_q = std::exp(-in.div_yield * in.time_years);
    const double df_r = std::exp(-in.risk_free * in.time_years);
    const double phi_minus_i = in.spot * std::exp((in.risk_free - in.div_yield) * in.time_years);
    const std::complex<double> i_unit(0.0, 1.0);

    // Composite 16-point Gauss-Legendre over geometric panels covering u in [0, 220]
    static constexpr std::array<double, 7> kPanels = {0.0, 1.0, 4.0, 12.0, 30.0, 80.0, 220.0};
    double int1 = 0.0;
    double int2 = 0.0;

    auto evalIntegrands = [&](double u, double& f1, double& f2) {
        const std::complex<double> emiuK = std::exp(std::complex<double>(0.0, -u * logK));
        const std::complex<double> denom = i_unit * u;
        const std::complex<double> phi2 = hestonCharFunc(std::complex<double>(u, 0.0), in);
        const std::complex<double> phi1 = hestonCharFunc(std::complex<double>(u, -1.0), in) / phi_minus_i;
        f2 = (emiuK * phi2 / denom).real();
        f1 = (emiuK * phi1 / denom).real();
    };

    for (size_t p = 0; p + 1 < kPanels.size(); ++p) {
        const double a = kPanels[p];
        const double b = kPanels[p + 1];
        const double mid = 0.5 * (a + b);
        const double half = 0.5 * (b - a);
        for (size_t j = 0; j < kGlNodes16.size(); ++j) {
            const double dx = half * kGlNodes16[j];
            const double w = half * kGlWeights16[j];
            double f1p = 0.0, f2p = 0.0, f1m = 0.0, f2m = 0.0;
            evalIntegrands(mid + dx, f1p, f2p);
            evalIntegrands(mid - dx, f1m, f2m);
            if (std::isfinite(f1p) && std::isfinite(f1m)) int1 += w * (f1p + f1m);
            if (std::isfinite(f2p) && std::isfinite(f2m)) int2 += w * (f2p + f2m);
        }
    }

    const double P1 = std::clamp(0.5 + int1 / kPi, 0.0, 1.0);
    const double P2 = std::clamp(0.5 + int2 / kPi, 0.0, 1.0);
    const double call_px = std::max(0.0, in.spot * df_q * P1 - in.strike * df_r * P2);
    const double put_px = std::max(0.0, call_px - in.spot * df_q + in.strike * df_r);

    res.price = (in.type == OptionType::Call) ? call_px : put_px;
    OptionInputs iv_base{in.type, in.spot, in.strike, in.time_years, in.risk_free, in.div_yield, std::sqrt(in.v0)};
    const auto iv = solveImpliedVolatility(iv_base, res.price, 1e-7);
    res.implied_bsm_vol = iv.converged ? iv.implied_vol : std::sqrt(in.v0);
    res.ok = std::isfinite(res.price);
    return res;
}

double evalSabrImpliedVol(double F, double K, double T, const SabrParams& p) noexcept {
    if (!std::isfinite(F) || !std::isfinite(K) || !std::isfinite(T) ||
        F <= 0.0 || K <= 0.0 || T <= 0.0 || p.alpha <= 0.0 ||
        p.beta < 0.0 || p.beta > 1.0 || p.rho <= -0.9999 || p.rho >= 0.9999 || p.nu < 0.0) {
        return std::numeric_limits<double>::quiet_NaN();
    }

    const double omb = 1.0 - p.beta;
    // Exact ATM limit K == F (Hagan et al. 2002)
    if (std::abs(F - K) <= 1e-8 * F) {
        const double F_pow = std::pow(F, omb);
        const double t1 = (omb * omb / 24.0) * (p.alpha * p.alpha) / (F_pow * F_pow);
        const double t2 = 0.25 * p.rho * p.beta * p.nu * p.alpha / F_pow;
        const double t3 = ((2.0 - 3.0 * p.rho * p.rho) / 24.0) * p.nu * p.nu;
        return (p.alpha / F_pow) * (1.0 + (t1 + t2 + t3) * T);
    }

    const double fk = F * K;
    const double fk_half_omb = std::pow(fk, 0.5 * omb);
    const double log_fk = std::log(F / K);
    const double log_fk2 = log_fk * log_fk;
    const double log_fk4 = log_fk2 * log_fk2;

    const double denom = fk_half_omb * (1.0 + (omb * omb / 24.0) * log_fk2 +
                                        (omb * omb * omb * omb / 1920.0) * log_fk4);

    double z_over_xz = 1.0;
    if (p.nu > 1e-8) {
        const double z = (p.nu / p.alpha) * fk_half_omb * log_fk;
        const double disc = std::sqrt(std::max(1e-18, 1.0 - 2.0 * p.rho * z + z * z));
        const double arg = (disc + z - p.rho) / (1.0 - p.rho);
        if (arg <= 1e-15) return std::numeric_limits<double>::quiet_NaN();
        const double xz = std::log(arg);
        z_over_xz = (std::abs(xz) > 1e-12) ? (z / xz) : 1.0;
    }

    const double c1 = (omb * omb / 24.0) * (p.alpha * p.alpha) / std::pow(fk, omb);
    const double c2 = 0.25 * p.rho * p.beta * p.nu * p.alpha / fk_half_omb;
    const double c3 = ((2.0 - 3.0 * p.rho * p.rho) / 24.0) * p.nu * p.nu;

    return (p.alpha / denom) * z_over_xz * (1.0 + (c1 + c2 + c3) * T);
}

SabrCalibrationResult calibrateSabrLbfgsb(double forward,
                                          double time_years,
                                          double beta,
                                          const std::vector<double>& strikes,
                                          const std::vector<double>& market_vols) {
    SabrCalibrationResult res;
    const size_t n = std::min(strikes.size(), market_vols.size());
    if (n < 3 || forward <= 0.0 || time_years <= 0.0 || !std::isfinite(beta)) return res;
    beta = std::clamp(beta, 0.0, 1.0);
    for (size_t i = 0; i < n; ++i) {
        if (!std::isfinite(strikes[i]) || strikes[i] <= 0.0 ||
            !std::isfinite(market_vols[i]) || market_vols[i] <= 0.0) {
            return res;
        }
    }

    size_t atm_idx = 0;
    double best_d = std::abs(strikes[0] - forward);
    for (size_t i = 1; i < n; ++i) {
        const double d = std::abs(strikes[i] - forward);
        if (d < best_d) { best_d = d; atm_idx = i; }
    }
    const double init_alpha = std::max(1e-4, market_vols[atm_idx] * std::pow(forward, 1.0 - beta));

    Eigen::Vector3d lb(1e-4, -0.95, 1e-4);
    Eigen::Vector3d ub(std::max(5.0, init_alpha * 10.0), 0.95, 3.5);

    auto obj = [&](const Eigen::VectorXd& x) -> double {
        SabrParams p{x(0), beta, x(1), x(2)};
        double sse = 0.0;
        for (size_t i = 0; i < n; ++i) {
            const double v = evalSabrImpliedVol(forward, strikes[i], time_years, p);
            if (!std::isfinite(v)) return std::numeric_limits<double>::quiet_NaN();
            const double e = v - market_vols[i];
            sse += e * e;
        }
        return sse;
    };

    const std::vector<Eigen::Vector3d> starts = {
        Eigen::Vector3d(init_alpha, -0.35, 0.40),
        Eigen::Vector3d(init_alpha, -0.65, 0.75),
        Eigen::Vector3d(init_alpha,  0.10, 0.30)
    };
    LbfgsbResult best;
    best.fval = std::numeric_limits<double>::infinity();
    for (const auto& s : starts) {
        const auto cand = lbfgsbMinimize(obj, s, lb, ub, 180, 1e-9);
        if (std::isfinite(cand.fval) && cand.fval < best.fval) {
            best = cand;
        }
    }
    if (!std::isfinite(best.fval) || best.params.size() != 3) return res;

    res.params = SabrParams{best.params(0), beta, best.params(1), best.params(2)};
    res.rmse_vol_bps = std::sqrt(best.fval / static_cast<double>(n)) * 10000.0;
    res.iterations = best.iterations;
    res.converged = true;
    return res;
}

BarrierResult priceBarrierOption(const BarrierInputs& in) {
    BarrierResult res;
    if (!std::isfinite(in.spot) || !std::isfinite(in.strike) || !std::isfinite(in.barrier) ||
        !std::isfinite(in.rebate) || !std::isfinite(in.time_years) || !std::isfinite(in.risk_free) ||
        !std::isfinite(in.div_yield) || !std::isfinite(in.volatility) ||
        in.spot <= 0.0 || in.strike <= 0.0 || in.barrier <= 0.0 ||
        in.time_years <= 1e-8 || in.volatility <= 1e-6) {
        return res;
    }

    OptionInputs van_in{in.option_type, in.spot, in.strike, in.time_years, in.risk_free, in.div_yield, in.volatility};
    const auto van = priceBlackScholes(van_in);
    if (!van.ok) return res;
    res.vanilla_price = van.price;

    const double S = in.spot;
    const double K = in.strike;
    const double H = in.barrier;
    const double R = in.rebate;
    const double T = in.time_years;
    const double r = in.risk_free;
    const double q = in.div_yield;
    const double sig = in.volatility;
    const double sqT = std::sqrt(T);
    const double b = r - q;

    const bool is_down = (in.barrier_type == BarrierType::DownAndOut || in.barrier_type == BarrierType::DownAndIn);
    const bool is_out = (in.barrier_type == BarrierType::DownAndOut || in.barrier_type == BarrierType::UpAndOut);
    const bool is_call = (in.option_type == OptionType::Call);

    if ((is_down && S <= H) || (!is_down && S >= H)) {
        res.price = is_out ? R : van.price;
        res.knock_discount = res.vanilla_price - res.price;
        res.ok = true;
        return res;
    }

    // Reiner & Rubinstein (1991) exact closed-form building blocks A, B, C, D, E, F
    const double sig2 = sig * sig;
    const double mu = (b - 0.5 * sig2) / sig2;
    const double lam = std::sqrt(std::max(0.0, mu * mu + 2.0 * r / sig2));
    const double df_q = std::exp(-q * T);
    const double df_r = std::exp(-r * T);

    const double x1 = std::log(S / K) / (sig * sqT) + (1.0 + mu) * sig * sqT;
    const double x2 = std::log(S / H) / (sig * sqT) + (1.0 + mu) * sig * sqT;
    const double y1 = std::log((H * H) / (S * K)) / (sig * sqT) + (1.0 + mu) * sig * sqT;
    const double y2 = std::log(H / S) / (sig * sqT) + (1.0 + mu) * sig * sqT;
    const double z  = std::log(H / S) / (sig * sqT) + lam * sig * sqT;

    const double hs_2mu2 = std::pow(H / S, 2.0 * (mu + 1.0));
    const double hs_2mu  = std::pow(H / S, 2.0 * mu);

    auto A = [&](double phi) {
        return phi * S * df_q * normalCdf(phi * x1) - phi * K * df_r * normalCdf(phi * x1 - phi * sig * sqT);
    };
    auto B = [&](double phi) {
        return phi * S * df_q * normalCdf(phi * x2) - phi * K * df_r * normalCdf(phi * x2 - phi * sig * sqT);
    };
    auto C = [&](double phi, double eta) {
        return phi * S * df_q * hs_2mu2 * normalCdf(eta * y1) -
               phi * K * df_r * hs_2mu * normalCdf(eta * y1 - eta * sig * sqT);
    };
    auto D = [&](double phi, double eta) {
        return phi * S * df_q * hs_2mu2 * normalCdf(eta * y2) -
               phi * K * df_r * hs_2mu * normalCdf(eta * y2 - eta * sig * sqT);
    };
    auto E = [&](double eta) {
        return R * df_r * (normalCdf(eta * x2 - eta * sig * sqT) - hs_2mu * normalCdf(eta * y2 - eta * sig * sqT));
    };
    auto F = [&](double eta) {
        return R * (std::pow(H / S, mu + lam) * normalCdf(eta * z) +
                    std::pow(H / S, mu - lam) * normalCdf(eta * z - 2.0 * eta * lam * sig * sqT));
    };

    double px = 0.0;
    if (is_call) {
        if (in.barrier_type == BarrierType::DownAndIn) {
            px = (K > H) ? (C(1.0, 1.0) + E(1.0)) : (A(1.0) - B(1.0) + D(1.0, 1.0) + E(1.0));
        } else if (in.barrier_type == BarrierType::UpAndIn) {
            px = (K > H) ? (A(1.0) + E(-1.0)) : (B(1.0) - C(1.0, -1.0) + D(1.0, -1.0) + E(-1.0));
        } else if (in.barrier_type == BarrierType::DownAndOut) {
            px = (K > H) ? (A(1.0) - C(1.0, 1.0) + F(1.0)) : (B(1.0) - D(1.0, 1.0) + F(1.0));
        } else {
            px = (K > H) ? F(-1.0) : (A(1.0) - B(1.0) + C(1.0, -1.0) - D(1.0, -1.0) + F(-1.0));
        }
    } else {
        if (in.barrier_type == BarrierType::DownAndIn) {
            px = (K > H) ? (B(-1.0) - C(-1.0, 1.0) + D(-1.0, 1.0) + E(1.0)) : (A(-1.0) + E(1.0));
        } else if (in.barrier_type == BarrierType::UpAndIn) {
            px = (K > H) ? (A(-1.0) - B(-1.0) + D(-1.0, -1.0) + E(-1.0)) : (C(-1.0, -1.0) + E(-1.0));
        } else if (in.barrier_type == BarrierType::DownAndOut) {
            px = (K > H) ? (A(-1.0) - B(-1.0) + C(-1.0, 1.0) - D(-1.0, 1.0) + F(1.0)) : F(1.0);
        } else {
            px = (K > H) ? (B(-1.0) - D(-1.0, -1.0) + F(-1.0)) : (A(-1.0) - C(-1.0, -1.0) + F(-1.0));
        }
    }

    res.price = std::max(0.0, px);
    res.knock_discount = res.vanilla_price - res.price;
    res.ok = std::isfinite(res.price);
    return res;
}

AsianResult priceAsianOption(const AsianInputs& in) {
    AsianResult res;
    if (!std::isfinite(in.spot) || !std::isfinite(in.strike) || !std::isfinite(in.time_years) ||
        !std::isfinite(in.risk_free) || !std::isfinite(in.div_yield) || !std::isfinite(in.volatility) ||
        in.spot <= 0.0 || in.strike <= 0.0 || in.time_years <= 1e-8 || in.volatility <= 1e-6 ||
        in.fixings < 1) {
        return res;
    }

    const int n_fix = std::clamp(in.fixings, 1, 504);
    const int n_pairs = std::clamp(in.mc_paths / 2, 500, 50000);

    OptionInputs van_in{in.type, in.spot, in.strike, in.time_years, in.risk_free, in.div_yield, in.volatility};
    const auto van = priceBlackScholes(van_in);
    if (!van.ok) return res;
    res.vanilla_price = van.price;

    // 1. Exact closed-form Kemna & Vorst (1990) Discrete-Monitoring Geometric Asian Option
    const double nd = static_cast<double>(n_fix);
    const double sig2 = in.volatility * in.volatility;
    const double sig_g2 = sig2 * (nd + 1.0) * (2.0 * nd + 1.0) / (6.0 * nd * nd);
    const double sig_g = std::sqrt(sig_g2);
    const double mu_g = ((nd + 1.0) / (2.0 * nd)) * (in.risk_free - in.div_yield - 0.5 * sig2) + 0.5 * sig_g2;
    const double sqT = std::sqrt(in.time_years);
    const double d1 = (std::log(in.spot / in.strike) + (mu_g + 0.5 * sig_g2) * in.time_years) / (sig_g * sqT);
    const double d2 = d1 - sig_g * sqT;
    const double df = std::exp(-in.risk_free * in.time_years);
    const double fwd_g = in.spot * std::exp(mu_g * in.time_years);

    res.geometric_exact_price = (in.type == OptionType::Call)
                                    ? std::max(0.0, df * (fwd_g * normalCdf(d1) - in.strike * normalCdf(d2)))
                                    : std::max(0.0, df * (in.strike * normalCdf(-d2) - fwd_g * normalCdf(-d1)));

    // 2. Multi-core Antithetic + Kemna-Vorst Control-Variate Monte Carlo for Arithmetic Asian
    const double dt = in.time_years / nd;
    const double drift_dt = (in.risk_free - in.div_yield - 0.5 * sig2) * dt;
    const double vol_sqdt = in.volatility * std::sqrt(dt);

    constexpr size_t kBlock = 256;
    const size_t n_blocks = (static_cast<size_t>(n_pairs) + kBlock - 1) / kBlock;
    std::vector<double> sum_cv(n_blocks, 0.0);
    std::vector<double> sum_cv2(n_blocks, 0.0);

    auto splitmix64 = [](uint64_t x) noexcept {
        x += 0x9E3779B97F4A7C15ULL;
        x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
        x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
        return x ^ (x >> 31);
    };

    const bool is_call = (in.type == OptionType::Call);
    parallelFor(0, n_blocks, [&](size_t blk) {
        const size_t p0 = blk * kBlock;
        const size_t p1 = std::min(static_cast<size_t>(n_pairs), p0 + kBlock);
        std::mt19937_64 rng(splitmix64(in.seed ^ (blk * 0xA24BAED4963EE407ULL)));
        std::normal_distribution<double> brownian_shock(0.0, 1.0);

        double local_s = 0.0;
        double local_s2 = 0.0;
        for (size_t p = p0; p < p1; ++p) {
            double sp = in.spot, sm = in.spot;
            double sum_ap = 0.0, sum_am = 0.0;
            double sum_lp = 0.0, sum_lm = 0.0;
            for (int k = 0; k < n_fix; ++k) {
                const double z = brownian_shock(rng);
                sp *= std::exp(drift_dt + vol_sqdt * z);
                sm *= std::exp(drift_dt - vol_sqdt * z);
                sum_ap += sp;
                sum_am += sm;
                sum_lp += std::log(sp);
                sum_lm += std::log(sm);
            }
            const double ap = sum_ap / nd;
            const double am = sum_am / nd;
            const double gp = std::exp(sum_lp / nd);
            const double gm = std::exp(sum_lm / nd);

            const double pay_ap = is_call ? std::max(0.0, ap - in.strike) : std::max(0.0, in.strike - ap);
            const double pay_am = is_call ? std::max(0.0, am - in.strike) : std::max(0.0, in.strike - am);
            const double pay_gp = is_call ? std::max(0.0, gp - in.strike) : std::max(0.0, in.strike - gp);
            const double pay_gm = is_call ? std::max(0.0, gm - in.strike) : std::max(0.0, in.strike - gm);

            const double diff_pair = 0.5 * df * ((pay_ap - pay_gp) + (pay_am - pay_gm));
            const double y_pair = diff_pair + res.geometric_exact_price;
            local_s += y_pair;
            local_s2 += y_pair * y_pair;
        }
        sum_cv[blk] = local_s;
        sum_cv2[blk] = local_s2;
    });

    double tot_s = 0.0, tot_s2 = 0.0;
    for (size_t b = 0; b < n_blocks; ++b) {
        tot_s += sum_cv[b];
        tot_s2 += sum_cv2[b];
    }
    const double np = static_cast<double>(n_pairs);
    const double mean_cv = tot_s / np;
    const double var_cv = std::max(0.0, tot_s2 / np - mean_cv * mean_cv);
    res.arithmetic_cv_price = std::max(0.0, mean_cv);
    res.arithmetic_std_error = std::sqrt(var_cv / np);
    res.ok = std::isfinite(res.geometric_exact_price) && std::isfinite(res.arithmetic_cv_price);
    return res;
}

double evalSvenssonSpot(double tau, double b0, double b1, double b2, double b3,
                        double lam1, double lam2) noexcept {
    const double t = std::max(tau, 1e-5);
    const double x1 = t / std::max(lam1, 1e-4);
    const double x2 = t / std::max(lam2, 1e-4);
    const double f1 = (1.0 - std::exp(-x1)) / x1;
    const double f2 = f1 - std::exp(-x1);
    const double f3 = (1.0 - std::exp(-x2)) / x2 - std::exp(-x2);
    return b0 + b1 * f1 + b2 * f2 + b3 * f3;
}

double evalSvenssonForward(double tau, double b0, double b1, double b2, double b3,
                           double lam1, double lam2) noexcept {
    const double t = std::max(tau, 1e-5);
    const double x1 = t / std::max(lam1, 1e-4);
    const double x2 = t / std::max(lam2, 1e-4);
    return b0 + b1 * std::exp(-x1) + b2 * x1 * std::exp(-x1) + b3 * x2 * std::exp(-x2);
}

SvenssonResult fitSvenssonCurve(const std::vector<double>& tenors_years,
                                const std::vector<double>& yields_decimal) {
    SvenssonResult res;
    const size_t n = std::min(tenors_years.size(), yields_decimal.size());
    if (n < 5) return res;
    for (size_t i = 0; i < n; ++i) {
        if (!std::isfinite(tenors_years[i]) || tenors_years[i] <= 0.0 || !std::isfinite(yields_decimal[i])) {
            return res;
        }
    }

    res.obs_tenors.assign(tenors_years.begin(), tenors_years.begin() + static_cast<ptrdiff_t>(n));
    res.obs_yields.assign(yields_decimal.begin(), yields_decimal.begin() + static_cast<ptrdiff_t>(n));

    auto evalForLambdas = [&](double lam1, double lam2, Eigen::Vector4d& beta_out) -> double {
        if (!std::isfinite(lam1) || !std::isfinite(lam2) || lam1 <= 0.08 || lam2 <= 0.08 ||
            std::abs(lam1 - lam2) < 0.05) {
            return std::numeric_limits<double>::quiet_NaN();
        }
        Eigen::MatrixXd X(static_cast<Eigen::Index>(n), 4);
        Eigen::VectorXd y(static_cast<Eigen::Index>(n));
        for (size_t i = 0; i < n; ++i) {
            const double t = std::max(res.obs_tenors[i], 1e-4);
            const double x1 = t / lam1;
            const double x2 = t / lam2;
            const double f1 = (1.0 - std::exp(-x1)) / x1;
            const double f2 = f1 - std::exp(-x1);
            const double f3 = (1.0 - std::exp(-x2)) / x2 - std::exp(-x2);
            X(static_cast<Eigen::Index>(i), 0) = 1.0;
            X(static_cast<Eigen::Index>(i), 1) = f1;
            X(static_cast<Eigen::Index>(i), 2) = f2;
            X(static_cast<Eigen::Index>(i), 3) = f3;
            y(static_cast<Eigen::Index>(i)) = res.obs_yields[i];
        }
        Eigen::Vector4d pen(0.0, 1e-10, 1e-9, 1e-9);
        Eigen::VectorXd b = solveRidge(X, y, pen);
        if (b.size() != 4 || !b.allFinite()) return std::numeric_limits<double>::quiet_NaN();
        beta_out = b.head<4>();
        const Eigen::VectorXd r = y - X * beta_out;
        return r.squaredNorm();
    };

    Eigen::Vector2d lb(0.15, 0.30);
    Eigen::Vector2d ub(6.0, 18.0);
    const std::vector<Eigen::Vector2d> seeds = {
        Eigen::Vector2d(0.7, 3.0),
        Eigen::Vector2d(1.5, 6.0),
        Eigen::Vector2d(2.5, 10.0)
    };
    auto obj = [&](const Eigen::VectorXd& x) -> double {
        Eigen::Vector4d b;
        return evalForLambdas(x(0), x(1), b);
    };

    double best_sse = std::numeric_limits<double>::infinity();
    Eigen::Vector2d best_lam(1.2, 4.5);
    Eigen::Vector4d best_beta = Eigen::Vector4d::Zero();
    bool found = false;

    for (const auto& s : seeds) {
        const auto opt = lbfgsbMinimize(obj, s, lb, ub, 120, 1e-9);
        if (opt.params.size() == 2) {
            Eigen::Vector4d b;
            const double sse = evalForLambdas(opt.params(0), opt.params(1), b);
            if (std::isfinite(sse) && sse < best_sse) {
                best_sse = sse;
                best_lam = opt.params.head<2>();
                best_beta = b;
                found = true;
            }
        }
    }
    if (!found) return res;

    res.beta0 = best_beta(0);
    res.beta1 = best_beta(1);
    res.beta2 = best_beta(2);
    res.beta3 = best_beta(3);
    res.lambda1 = best_lam(0);
    res.lambda2 = best_lam(1);
    res.rmse_bps = std::sqrt(best_sse / static_cast<double>(n)) * 10000.0;

    const double max_t = std::max(10.0, *std::max_element(res.obs_tenors.begin(), res.obs_tenors.end()));
    constexpr int kGrid = 120;
    res.grid_tenors.resize(kGrid);
    res.fitted_spot_curve.resize(kGrid);
    res.implied_forward_curve.resize(kGrid);
    for (int i = 0; i < kGrid; ++i) {
        const double tau = 0.08 + (max_t - 0.08) * static_cast<double>(i) / static_cast<double>(kGrid - 1);
        res.grid_tenors[static_cast<size_t>(i)] = tau;
        res.fitted_spot_curve[static_cast<size_t>(i)] =
            evalSvenssonSpot(tau, res.beta0, res.beta1, res.beta2, res.beta3, res.lambda1, res.lambda2);
        res.implied_forward_curve[static_cast<size_t>(i)] =
            evalSvenssonForward(tau, res.beta0, res.beta1, res.beta2, res.beta3, res.lambda1, res.lambda2);
    }

    res.ok = true;
    return res;
}

} // namespace fiskal::quant
