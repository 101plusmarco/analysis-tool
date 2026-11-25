#pragma once

#include <limits>
#include <string>
#include <vector>

namespace fiskal::quant {

struct AdfTestResult {
    double statistic = std::numeric_limits<double>::quiet_NaN();
    double p_value = std::numeric_limits<double>::quiet_NaN();
    double crit_1pct = -3.43;
    double crit_5pct = -2.86;
    double crit_10pct = -2.57;
    int selected_lags = 0;
    bool include_trend = false;
    bool stationary_5pct = false; // rejects unit root H0 at 5%
    bool ok = false;
};

struct KpssTestResult {
    double statistic = std::numeric_limits<double>::quiet_NaN();
    double p_value = std::numeric_limits<double>::quiet_NaN();
    double crit_10pct = 0.347;
    double crit_5pct = 0.463;
    double crit_2_5pct = 0.574;
    double crit_1pct = 0.739;
    int bandwidth_lags = 0;
    bool trend_stationary = false;
    bool stationary_5pct = true; // fails to reject stationarity H0 at 5%
    bool ok = false;
};

struct LjungBoxResult {
    double q_stat = std::numeric_limits<double>::quiet_NaN();
    double p_value = std::numeric_limits<double>::quiet_NaN();
    int lags = 10;
    bool autocorrelation_detected = false;
    bool ok = false;
};

struct ArchLmResult {
    double lm_stat = std::numeric_limits<double>::quiet_NaN();
    double p_value = std::numeric_limits<double>::quiet_NaN();
    int lags = 5;
    bool arch_effects_detected = false;
    bool ok = false;
};

struct EconometricDiagnosticsReport {
    size_t sample_size = 0;
    AdfTestResult adf_const;
    AdfTestResult adf_trend;
    KpssTestResult kpss_level;
    KpssTestResult kpss_trend;
    LjungBoxResult ljung_box;
    ArchLmResult arch_lm;
    double durbin_watson = std::numeric_limits<double>::quiet_NaN();

    std::vector<double> acf;
    std::vector<double> pacf;
    double acf_conf_bound = 0.0; // +/- 1.96 / sqrt(N)
    std::string stationarity_verdict = "Insufficient Data";
};

std::vector<double> computeAcf(const std::vector<double>& y, int max_lag);
std::vector<double> computePacf(const std::vector<double>& y, int max_lag);

AdfTestResult runAdfTest(const std::vector<double>& y, bool include_trend = false, int max_lag = -1);
KpssTestResult runKpssTest(const std::vector<double>& y, bool trend_stationary = false, int bandwidth = -1);
LjungBoxResult runLjungBoxTest(const std::vector<double>& residuals, int lags = 10, int fitted_df = 0);
ArchLmResult runArchLmTest(const std::vector<double>& residuals, int lags = 5);
double computeDurbinWatson(const std::vector<double>& residuals) noexcept;

EconometricDiagnosticsReport computeEconometricDiagnostics(const std::vector<double>& raw_series, int max_lags = 24);

} // namespace fiskal::quant
