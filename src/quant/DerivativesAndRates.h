#pragma once

#include "data/Dataset.h"

#include <string>
#include <vector>

namespace fiskal::quant {

enum class OptionType {
    Call = 0,
    Put
};

struct OptionInputs {
    OptionType type = OptionType::Call;
    double spot = 100.0;
    double strike = 100.0;
    double time_years = 0.50;
    double risk_free = 0.045;
    double div_yield = 0.015;
    double volatility = 0.22;
};

struct BlackScholesResult {
    double price = 0.0;
    double intrinsic = 0.0;
    double time_value = 0.0;
    double d1 = 0.0;
    double d2 = 0.0;

    // 1st-order Greeks
    double delta = 0.0;
    double gamma = 0.0;
    double vega = 0.0;       // per +1.00 (100%) vol; divide by 100 for per 1% vol
    double theta = 0.0;      // annualized; divide by 365 for daily theta
    double rho = 0.0;        // per +1.00 (100%) rate; divide by 100 for per 1% rate

    // 2nd-order cross-Greeks
    double vanna = 0.0;      // d(Delta)/d(sigma)
    double volga = 0.0;      // d^2(V)/d(sigma)^2 (Vomma)
    bool ok = false;
};

struct ImpliedVolResult {
    double implied_vol = 0.0;
    int iterations = 0;
    bool used_brent_fallback = false;
    bool converged = false;
    std::string error;
};

struct BinomialTreeResult {
    double european_price = 0.0;
    double american_price = 0.0;
    double early_exercise_premium = 0.0;
    double delta = 0.0;
    double gamma = 0.0;
    int steps = 150;
    bool ok = false;
};

struct VolSmilePoint {
    double strike = 0.0;
    double moneyness = 1.0; // K / S
    double market_price = 0.0;
    double implied_vol = 0.0;
};

struct BondInputs {
    double face_value = 1000.0;
    double coupon_rate = 0.045; // annual coupon rate
    int frequency = 2;          // coupons per year (1, 2, 4)
    double maturity_years = 10.0;
    double ytm = 0.050;         // annual yield to maturity
};

struct BondAnalyticsResult {
    double price = 0.0;
    double current_yield = 0.0;
    double macaulay_duration = 0.0;
    double modified_duration = 0.0;
    double convexity = 0.0;
    double dv01 = 0.0; // dollar price change for 1bp yield drop

    // Price vs yield curve for plotting
    std::vector<double> curve_yields;
    std::vector<double> curve_prices;
    bool ok = false;
};

struct NelsonSiegelResult {
    double beta0 = 0.045; // Level (long-term rate)
    double beta1 = -0.01; // Slope (short - long)
    double beta2 = 0.01;  // Curvature (hump)
    double lambda = 1.5;  // Decay parameter

    std::vector<double> obs_tenors;
    std::vector<double> obs_yields;

    std::vector<double> grid_tenors;
    std::vector<double> fitted_spot_curve;
    std::vector<double> implied_forward_curve;

    double rmse_bps = 0.0;
    bool ok = false;
};

BlackScholesResult priceBlackScholes(const OptionInputs& in);

ImpliedVolResult solveImpliedVolatility(const OptionInputs& base_in,
                                        double market_price,
                                        double tol = 1e-8);

BinomialTreeResult priceBinomialTree(const OptionInputs& in, int steps = 150);

// Build volatility smile from synthetic/market skew prices verified through solveImpliedVolatility
std::vector<VolSmilePoint> buildVolatilitySmile(const OptionInputs& atm_in,
                                                double skew_slope = -0.18,
                                                double smile_convexity = 0.35);

BondAnalyticsResult priceFixedRateBond(const BondInputs& in);
double solveBondYtm(const BondInputs& base_in, double market_price, bool* converged = nullptr);

double evalNelsonSiegelSpot(double tau, double b0, double b1, double b2, double lam) noexcept;
double evalNelsonSiegelForward(double tau, double b0, double b1, double b2, double lam) noexcept;

NelsonSiegelResult fitNelsonSiegelCurve(const std::vector<double>& tenors_years,
                                        const std::vector<double>& yields_decimal);

// Extract latest sovereign curve tenors/yields from active workbook if present (e.g. Sovereign Yield Curve sample)
bool extractYieldCurveFromWorkbook(const data::Workbook& wb,
                                   std::vector<double>& tenors_out,
                                   std::vector<double>& yields_out);

// ==============================================================================
// Exotic Derivatives, Stochastic Volatility & Svensson Yield Curve Models
// ==============================================================================

struct HestonInputs {
    OptionType type = OptionType::Call;
    double spot = 100.0;
    double strike = 100.0;
    double time_years = 1.0;
    double risk_free = 0.045;
    double div_yield = 0.015;
    double v0 = 0.04;       // initial variance (sigma0^2, e.g. 0.20^2 = 0.04)
    double kappa = 2.0;     // variance mean-reversion speed
    double theta = 0.04;    // long-run variance
    double xi = 0.40;       // volatility of volatility
    double rho = -0.65;     // spot-variance correlation in (-1, 1)
};

struct HestonResult {
    double price = 0.0;
    double implied_bsm_vol = 0.0;
    double feller_ratio = 0.0; // 2 * kappa * theta / xi^2 (> 1 satisfies Feller condition)
    bool feller_satisfied = false;
    bool ok = false;
};

struct SabrParams {
    double alpha = 0.20; // initial vol level (> 0)
    double beta = 0.50;  // CEV elasticity in [0, 1]
    double rho = -0.35;  // correlation in (-1, 1)
    double nu = 0.45;    // vol-of-vol (>= 0)
};

struct SabrCalibrationResult {
    SabrParams params;
    double rmse_vol_bps = 0.0; // RMSE in vol basis points (100 bps = 1% vol)
    int iterations = 0;
    bool converged = false;
};

enum class BarrierType {
    DownAndOut = 0,
    DownAndIn,
    UpAndOut,
    UpAndIn
};

struct BarrierInputs {
    OptionType option_type = OptionType::Call;
    BarrierType barrier_type = BarrierType::DownAndOut;
    double spot = 100.0;
    double strike = 100.0;
    double barrier = 85.0;
    double rebate = 0.0;
    double time_years = 1.0;
    double risk_free = 0.045;
    double div_yield = 0.015;
    double volatility = 0.22;
};

struct BarrierResult {
    double price = 0.0;
    double vanilla_price = 0.0;
    double knock_discount = 0.0;
    bool ok = false;
};

struct AsianInputs {
    OptionType type = OptionType::Call;
    double spot = 100.0;
    double strike = 100.0;
    double time_years = 1.0;
    double risk_free = 0.045;
    double div_yield = 0.015;
    double volatility = 0.22;
    int fixings = 12;          // discrete averaging observations
    int mc_paths = 16000;      // multi-core antithetic + control-variate MC paths
    uint64_t seed = 20261219ULL;
};

struct AsianResult {
    double geometric_exact_price = 0.0;
    double arithmetic_cv_price = 0.0;
    double arithmetic_std_error = 0.0;
    double vanilla_price = 0.0;
    bool ok = false;
};

struct SvenssonResult {
    double beta0 = 0.045;
    double beta1 = -0.01;
    double beta2 = 0.01;
    double beta3 = -0.005;
    double lambda1 = 1.2;
    double lambda2 = 4.5;

    std::vector<double> obs_tenors;
    std::vector<double> obs_yields;
    std::vector<double> grid_tenors;
    std::vector<double> fitted_spot_curve;
    std::vector<double> implied_forward_curve;

    double rmse_bps = 0.0;
    bool ok = false;
};

// Semi-analytic Heston option pricer (Albrecher et al. 2007 trap-free CF + composite Gauss-Legendre)
HestonResult priceHestonOption(const HestonInputs& in);

// Hagan et al. (2002) analytic SABR implied Black volatility
double evalSabrImpliedVol(double forward, double strike, double time_years, const SabrParams& p) noexcept;

// Calibrate SABR (alpha, rho, nu) for fixed beta to market smile using L-BFGS-B
SabrCalibrationResult calibrateSabrLbfgsb(double forward,
                                          double time_years,
                                          double beta,
                                          const std::vector<double>& strikes,
                                          const std::vector<double>& market_vols);

// Exact closed-form Reiner & Rubinstein (1991) Barrier Option pricer
BarrierResult priceBarrierOption(const BarrierInputs& in);

// Exact Kemna-Vorst (1990) Geometric Asian + Multi-Core Control-Variate MC Arithmetic Asian pricer
AsianResult priceAsianOption(const AsianInputs& in);

// 6-Parameter Nelson-Siegel-Svensson Yield Curve via L-BFGS-B
double evalSvenssonSpot(double tau, double b0, double b1, double b2, double b3, double lam1, double lam2) noexcept;
double evalSvenssonForward(double tau, double b0, double b1, double b2, double b3, double lam1, double lam2) noexcept;
SvenssonResult fitSvenssonCurve(const std::vector<double>& tenors_years,
                                const std::vector<double>& yields_decimal);

} // namespace fiskal::quant
