#pragma once

#include <limits>
#include <string>
#include <vector>

namespace fiskal::quant {

struct GrangerTestResult {
    std::string cause_name;
    std::string effect_name;
    int lags = 2;
    double f_stat = 0.0;
    double p_value = 1.0;
    bool causes_5pct = false;
    bool ok = false;
};

struct CrossCorrelationResult {
    std::string x_name;
    std::string y_name;
    std::vector<int> lags;          // -max_lag .. +max_lag
    std::vector<double> values;     // Corr(x_t, y_{t + lag})
    int peak_lag = 0;
    double peak_corr = 0.0;
    double conf_bound = 0.0;        // +/- 1.96 / sqrt(N)
    bool ok = false;
};

struct PairCointegrationResult {
    int idx_a = 0;
    int idx_b = 1;
    std::string asset_a;
    std::string asset_b;

    double return_corr = 0.0;
    double hedge_ratio_beta = 0.0;
    double intercept_alpha = 0.0;
    double eg_adf_stat = 0.0;
    double eg_pvalue = 1.0;
    bool cointegrated_5pct = false;

    double ou_theta = 0.0;
    double ou_half_life = std::numeric_limits<double>::infinity();
    double current_zscore = 0.0;

    GrangerTestResult granger_a_to_b;
    GrangerTestResult granger_b_to_a;

    std::vector<double> spread;
    std::vector<double> zscore_series;
    bool ok = false;
};

struct StatArbScanReport {
    std::vector<PairCointegrationResult> pairs; // ranked by ascending cointegration p-value
    bool ok = false;
    std::string error;
};

GrangerTestResult runGrangerCausality(const std::string& x_name,
                                      const std::vector<double>& x_series,
                                      const std::string& y_name,
                                      const std::vector<double>& y_series,
                                      int lags = 3);

CrossCorrelationResult computeCrossCorrelation(const std::string& x_name,
                                               const std::vector<double>& x_series,
                                               const std::string& y_name,
                                               const std::vector<double>& y_series,
                                               int max_lag = 20);

PairCointegrationResult runEngleGrangerCointegration(const std::string& name_y,
                                                     const std::vector<double>& price_y,
                                                     const std::string& name_x,
                                                     const std::vector<double>& price_x,
                                                     int granger_lags = 2);

StatArbScanReport scanStatArbPairs(const std::vector<std::string>& asset_names,
                                   const std::vector<std::vector<double>>& price_series,
                                   int granger_lags = 2);

} // namespace fiskal::quant
