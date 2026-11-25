#pragma once

#include "quant/ForecastModels.h"

#include <vector>

namespace fiskal::quant {

struct ElasticNetConfig {
    int num_lags = 6;
    double alpha = 0.05;     // overall regularization strength
    double l1_ratio = 0.5;   // 0.0 = Ridge, 1.0 = Lasso, (0,1) = Elastic Net
    bool use_differencing = true;
};

struct GbdtConfig {
    int num_lags = 6;
    int n_estimators = 60;
    int max_depth = 3;
    int min_samples_leaf = 4;
    double learning_rate = 0.08;
    double reg_lambda = 1.0;
    bool use_differencing = true;
};

// Native C++ Lagged Ridge / Lasso / Elastic Net regressor (Coordinate Descent + Eigen LDLT)
ForecastResult fitRegularizedLinear(const std::vector<double>& y,
                                    int horizon,
                                    const ElasticNetConfig& cfg = {},
                                    const std::vector<double>& timestamps = {},
                                    const std::vector<std::vector<double>>& exog_train = {},
                                    const std::vector<std::vector<double>>& exog_future = {});

// Native C++ Gradient Boosted Decision Trees (CART trees with L2 leaf regularization)
ForecastResult fitNativeGbdt(const std::vector<double>& y,
                             int horizon,
                             const GbdtConfig& cfg = {},
                             const std::vector<double>& timestamps = {},
                             const std::vector<std::vector<double>>& exog_train = {},
                             const std::vector<std::vector<double>>& exog_future = {});

} // namespace fiskal::quant
