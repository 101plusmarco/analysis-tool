#pragma once

#include <Eigen/Dense>

#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace fiskal::quant {

enum class VceType {
    Classical = 0,
    HC1,
    HC2,
    HC3,
    NeweyWestHAC,
    Cluster1Way,
    Cluster2Way,
    DriscollKraay
};

const char* vceTypeLabel(VceType vce) noexcept;

struct RegCoefRow {
    std::string name;
    double estimate = 0.0;
    double std_error = 0.0;
    double z_stat = 0.0;
    double p_value = 1.0;
    double ci_lo95 = 0.0;
    double ci_hi95 = 0.0;
    double marginal_effect = std::numeric_limits<double>::quiet_NaN(); // AME for Logit/Probit/Poisson
};

// Unified estimation result used across OLS, Panel FE/RE, IV/2SLS, Logit, Probit, Poisson, NegBin, qreg, Tobit, Cox
struct RegressionSpecResult {
    std::string model_title;
    std::string dep_var;
    std::string fe_spec;       // e.g. "None", "Entity FE (20)", "Entity + Time FE (20 x 12)"
    std::string vce_label;     // e.g. "HC1 (Robust)", "Clustered (20 groups)"
    VceType vce_type = VceType::HC1;

    size_t n_obs = 0;
    size_t n_groups = 0;
    size_t n_clusters = 0;
    int df_model = 0;
    int df_resid = 0;

    double r_squared = std::numeric_limits<double>::quiet_NaN();
    double adj_r_squared = std::numeric_limits<double>::quiet_NaN();
    double within_r_squared = std::numeric_limits<double>::quiet_NaN();
    double pseudo_r_squared = std::numeric_limits<double>::quiet_NaN();
    double log_likelihood = std::numeric_limits<double>::quiet_NaN();
    double aic = std::numeric_limits<double>::quiet_NaN();
    double bic = std::numeric_limits<double>::quiet_NaN();
    double f_or_chi2_stat = std::numeric_limits<double>::quiet_NaN();
    double f_or_chi2_pval = std::numeric_limits<double>::quiet_NaN();

    // Model-specific diagnostics
    double first_stage_f = std::numeric_limits<double>::quiet_NaN();     // 2SLS weak IV F-stat
    double sargan_hansen_j = std::numeric_limits<double>::quiet_NaN();   // 2SLS/GMM overidentification
    double sargan_hansen_p = std::numeric_limits<double>::quiet_NaN();
    double wu_hausman_stat = std::numeric_limits<double>::quiet_NaN();   // Endogeneity or RE-vs-FE Hausman
    double wu_hausman_p = std::numeric_limits<double>::quiet_NaN();
    double auc_roc = std::numeric_limits<double>::quiet_NaN();           // Binary Logit/Probit
    double c_index = std::numeric_limits<double>::quiet_NaN();           // Cox PH Concordance
    double overdispersion_alpha = std::numeric_limits<double>::quiet_NaN(); // NegBin alpha
    double tobit_sigma = std::numeric_limits<double>::quiet_NaN();
    double quantile_tau = std::numeric_limits<double>::quiet_NaN();

    std::vector<RegCoefRow> coefs;
    Eigen::MatrixXd vcov;
    std::vector<double> fitted;
    std::vector<double> residuals;

    std::string extra_note;
    bool ok = false;
    std::string error;
};

struct WildBootstrapResult {
    std::string coef_name;
    double orig_t_stat = 0.0;
    double boot_p_value = 1.0;
    int reps = 0;
    bool ok = false;
};

struct EventStudyPoint {
    int rel_time = 0;
    double estimate = 0.0;
    double std_error = 0.0;
    double ci_lo95 = 0.0;
    double ci_hi95 = 0.0;
    double p_value = 1.0;
    bool is_reference = false;
};

struct DidEventStudyResult {
    RegressionSpecResult did_2x2;
    std::vector<EventStudyPoint> event_study;
    double att_estimate = 0.0;
    double att_se = 0.0;
    double att_pvalue = 1.0;
    double pretrend_f_stat = std::numeric_limits<double>::quiet_NaN();
    double pretrend_p_value = std::numeric_limits<double>::quiet_NaN();
    bool ok = false;
    std::string error;
};

struct SharpRddResult {
    double cutoff = 0.0;
    double bandwidth = 0.0;
    double tau_estimate = 0.0; // Jump at cutoff: lim_{x->c+} E[Y|X=x] - lim_{x->c-} E[Y|X=x]
    double std_error = 0.0;
    double z_stat = 0.0;
    double p_value = 1.0;
    double ci_lo95 = 0.0;
    double ci_hi95 = 0.0;
    size_t n_left = 0;
    size_t n_right = 0;

    // Plotting data (binned scatter + local linear curves left and right of cutoff)
    std::vector<double> bin_x;
    std::vector<double> bin_y;
    std::vector<double> left_x;
    std::vector<double> left_y;
    std::vector<double> right_x;
    std::vector<double> right_y;
    bool ok = false;
    std::string error;
};

struct PropensityScoreResult {
    RegressionSpecResult logit_model;
    double ate_ipw = 0.0;
    double ate_ipw_se = 0.0;
    double ate_ipw_p = 1.0;
    double att_ipw = 0.0;
    double att_nn_match = 0.0;
    double att_nn_se = 0.0;
    double mean_ps_treated = 0.0;
    double mean_ps_control = 0.0;
    size_t n_treated = 0;
    size_t n_control = 0;
    bool ok = false;
    std::string error;
};

struct KaplanMeierPoint {
    double time = 0.0;
    double survival = 1.0;
    double ci_lo95 = 1.0;
    double ci_hi95 = 1.0;
    int at_risk = 0;
    int events = 0;
};

struct SurvivalAnalysisResult {
    std::vector<KaplanMeierPoint> km_curve;
    double median_survival_time = std::numeric_limits<double>::quiet_NaN();
    RegressionSpecResult cox_ph;
    bool ok = false;
    std::string error;
};

struct QuantileProfilePoint {
    double tau = 0.5;
    double estimate = 0.0;
    double ci_lo95 = 0.0;
    double ci_hi95 = 0.0;
};

// ------------------------------------------------------------------------------
// 1. Robust Variance-Covariance & Wild Cluster Bootstrap
// ------------------------------------------------------------------------------
Eigen::MatrixXd computeRobustVcov(const Eigen::MatrixXd& X,
                                  const Eigen::VectorXd& resid,
                                  VceType vce,
                                  int extra_absorbed_df = 0,
                                  const std::vector<int>& cluster1 = {},
                                  const std::vector<int>& cluster2 = {},
                                  int hac_lags = -1);

WildBootstrapResult runWildClusterBootstrap(const Eigen::MatrixXd& X,
                                            const Eigen::VectorXd& y,
                                            const std::vector<int>& cluster_ids,
                                            int target_col_idx,
                                            int reps = 999,
                                            uint64_t seed = 20261220ULL);

// ------------------------------------------------------------------------------
// 2. Linear, Panel FE/RE, and Instrumental Variables (2SLS / GMM)
// ------------------------------------------------------------------------------
RegressionSpecResult fitRobustOls(const Eigen::VectorXd& y,
                                  const Eigen::MatrixXd& X_no_const,
                                  const std::string& dep_name,
                                  const std::vector<std::string>& x_names,
                                  VceType vce = VceType::HC1,
                                  const std::vector<int>& cluster1 = {},
                                  const std::vector<int>& cluster2 = {},
                                  int hac_lags = -1);

// One-way (entity) or two-way (entity + time) Fixed Effects via Frisch-Waugh-Lovell absorption
RegressionSpecResult fitPanelFixedEffects(const Eigen::VectorXd& y,
                                          const Eigen::MatrixXd& X_no_const,
                                          const std::string& dep_name,
                                          const std::vector<std::string>& x_names,
                                          const std::vector<int>& entity_ids,
                                          const std::vector<int>& time_ids = {},
                                          VceType vce = VceType::Cluster1Way);

// Swamy-Arora Random Effects GLS + exact Hausman FE-vs-RE specification test
RegressionSpecResult fitPanelRandomEffects(const Eigen::VectorXd& y,
                                           const Eigen::MatrixXd& X_no_const,
                                           const std::string& dep_name,
                                           const std::vector<std::string>& x_names,
                                           const std::vector<int>& entity_ids);

// Instrumental Variables: 2SLS (or 2-step Efficient GMM) with Weak-IV F, Wu-Hausman, and Sargan/Hansen J
RegressionSpecResult fitIv2Sls(const Eigen::VectorXd& y,
                               const Eigen::MatrixXd& X_endog,
                               const Eigen::MatrixXd& X_exog,
                               const Eigen::MatrixXd& Z_excluded,
                               const std::string& dep_name,
                               const std::vector<std::string>& endog_names,
                               const std::vector<std::string>& exog_names,
                               VceType vce = VceType::HC1,
                               bool two_step_gmm = false,
                               const std::vector<int>& cluster_ids = {});

// ------------------------------------------------------------------------------
// 3. Causal Inference: DiD Event Study, Sharp RDD, Propensity Score Matching/IPW
// ------------------------------------------------------------------------------
DidEventStudyResult fitDifferenceInDifferences(const Eigen::VectorXd& y,
                                               const std::vector<int>& treated,
                                               const std::vector<int>& post,
                                               const Eigen::MatrixXd& controls,
                                               const std::string& dep_name,
                                               const std::vector<std::string>& control_names,
                                               const std::vector<int>& entity_ids = {},
                                               const std::vector<int>& time_ids = {},
                                               const std::vector<int>& rel_time = {});

SharpRddResult fitSharpRdd(const std::vector<double>& y,
                           const std::vector<double>& running_x,
                           double cutoff,
                           double bandwidth = -1.0);

PropensityScoreResult fitPropensityScoreIpw(const std::vector<double>& y,
                                            const std::vector<int>& treated,
                                            const Eigen::MatrixXd& X_cov,
                                            const std::vector<std::string>& cov_names);

// ------------------------------------------------------------------------------
// 4. Discrete Choice, Count GLMs, Quantile Regression, Tobit & Survival (KM + Cox)
// ------------------------------------------------------------------------------
RegressionSpecResult fitBinaryChoice(const std::vector<int>& y01,
                                     const Eigen::MatrixXd& X_no_const,
                                     const std::string& dep_name,
                                     const std::vector<std::string>& x_names,
                                     bool use_probit = false);

RegressionSpecResult fitCountModel(const std::vector<double>& y_counts,
                                   const Eigen::MatrixXd& X_no_const,
                                   const std::string& dep_name,
                                   const std::vector<std::string>& x_names,
                                   bool negative_binomial = false);

RegressionSpecResult fitQuantileRegression(const Eigen::VectorXd& y,
                                           const Eigen::MatrixXd& X_no_const,
                                           const std::string& dep_name,
                                           const std::vector<std::string>& x_names,
                                           double tau = 0.50);

std::vector<QuantileProfilePoint> computeQuantileProfile(const Eigen::VectorXd& y,
                                                         const Eigen::MatrixXd& X_no_const,
                                                         int target_x_col = 0);

RegressionSpecResult fitTobit(const Eigen::VectorXd& y,
                              const Eigen::MatrixXd& X_no_const,
                              const std::string& dep_name,
                              const std::vector<std::string>& x_names,
                              double lower_censor = 0.0);

SurvivalAnalysisResult fitSurvivalAnalysis(const std::vector<double>& durations,
                                           const std::vector<int>& events,
                                           const Eigen::MatrixXd& X_no_const,
                                           const std::vector<std::string>& x_names);

} // namespace fiskal::quant
