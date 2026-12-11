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

} // namespace fiskal::quant
