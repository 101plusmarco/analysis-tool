#pragma once

#include <limits>
#include <string>
#include <vector>

namespace fiskal::quant {

enum class ForecastModelKind {
    Sarimax = 0,
    AutoEts,
    Theta,
    ProphetAdditive,
    KalmanRts,
    RegularizedLinear, // Ridge / Lasso / Elastic Net
    NativeGbdt,
    EnsembleStack
};

const char* forecastModelLabel(ForecastModelKind kind) noexcept;

struct ForecastResult {
    std::string model_name;
    ForecastModelKind kind = ForecastModelKind::Sarimax;

    std::vector<double> fitted;         // same length as training series (NaN for warmup)
    std::vector<double> residuals;      // actual - fitted
    std::vector<double> smoothed_state; // populated by Kalman RTS smoother

    std::vector<double> point_forecast; // length = horizon
    std::vector<double> lower_80;
    std::vector<double> upper_80;
    std::vector<double> lower_95;
    std::vector<double> upper_95;

    double aic = std::numeric_limits<double>::quiet_NaN();
    double bic = std::numeric_limits<double>::quiet_NaN();
    double log_likelihood = std::numeric_limits<double>::quiet_NaN();
    double sigma2 = std::numeric_limits<double>::quiet_NaN();
    std::string param_summary;
    bool converged = false;
    std::string error;

    // Fitted AR/MA/ETS metadata (useful for unit tests and inspection)
    int ar_order = 0;
    int diff_order = 0;
    int ma_order = 0;
    std::vector<double> ar_coefs;
    std::vector<double> ma_coefs;
};

struct SarimaxConfig {
    bool auto_order = true;
    int p = 1;
    int d = 0;
    int q = 0;
    int P = 0;
    int D = 0;
    int Q = 0;
    int seasonal_period = 1; // 1 = non-seasonal, e.g. 4 quarterly, 12 monthly, 5/7 weekly
};

struct EtsConfig {
    bool auto_select = true;
    int seasonal_period = 1;
    bool allow_damped = true;
    bool allow_multiplicative = true;
};

struct ProphetConfig {
    int seasonal_period = 12;
    int fourier_order = 3;
    int num_changepoints = 10;
    double changepoint_reg = 0.25;
    double seasonality_reg = 0.05;
};

struct KalmanConfig {
    int seasonal_period = 1; // 1 = Local Linear Trend only; >1 adds trigonometric seasonal harmonics
    int max_harmonics = 2;
};

// 1. SARIMA / SARIMAX with optional exogenous regressors [col][row]
ForecastResult fitSarimax(const std::vector<double>& y,
                          int horizon,
                          const SarimaxConfig& cfg = {},
                          const std::vector<std::vector<double>>& exog_train = {},
                          const std::vector<std::vector<double>>& exog_future = {});

// 2. Auto-ETS / Holt-Winters (ANN, AAN, AAdN, AAA, MAM)
ForecastResult fitAutoEts(const std::vector<double>& y,
                          int horizon,
                          const EtsConfig& cfg = {});

// 3. Theta Method (Assimakopoulos & Nikolopoulos / Hyndman & Billah)
ForecastResult fitTheta(const std::vector<double>& y,
                        int horizon,
                        int seasonal_period = 1);

// 4. Prophet-Style Additive Model (Piecewise Linear Trend + Fourier Seasonality + Exogenous)
ForecastResult fitProphetAdditive(const std::vector<double>& y,
                                  int horizon,
                                  const ProphetConfig& cfg = {},
                                  const std::vector<std::vector<double>>& exog_train = {},
                                  const std::vector<std::vector<double>>& exog_future = {});

// 5. Kalman Filter & Rauch-Tung-Striebel (RTS) Smoother
ForecastResult fitKalmanStateSpace(const std::vector<double>& y,
                                   int horizon,
                                   const KalmanConfig& cfg = {});

// Helper: extrapolate future exogenous features if not explicitly supplied
std::vector<std::vector<double>> extrapolateExogenousFeatures(
    const std::vector<std::vector<double>>& exog_train,
    int horizon);

} // namespace fiskal::quant
