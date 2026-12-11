#pragma once

#include "quant/RiskAnalytics.h"

#include <string>
#include <vector>

namespace fiskal::quant {

struct DecompositionResult {
    std::vector<double> trend;
    std::vector<double> seasonal;
    std::vector<double> remainder;
    double hp_lambda = 1600.0;
    int seasonal_period = 1;
    bool ok = false;
};

struct SpectralPeak {
    double frequency = 0.0;
    double period = 0.0;
    double power = 0.0;
};

struct SpectralPeriodogramResult {
    std::vector<double> frequencies;
    std::vector<double> periods;
    std::vector<double> power;
    std::vector<SpectralPeak> top_cycles;
    bool ok = false;
};

struct HmmRegimeResult {
    int num_states = 3;
    std::vector<std::string> state_labels; // e.g., Bull/Low-Vol, Neutral, Bear/High-Vol
    std::vector<double> state_means;
    std::vector<double> state_vols;
    std::vector<double> initial_probs;
    std::vector<std::vector<double>> transition_matrix; // K x K rows sum to 1

    std::vector<int> viterbi_states;                    // length = T returns
    std::vector<std::vector<double>> posterior_probs;   // [state][t]
    double log_likelihood = 0.0;
    int em_iterations = 0;
    int current_regime = 0;
    bool converged = false;
};

struct ChangePointResult {
    std::vector<size_t> indices; // change-point indices in input series
    double penalty = 0.0;
    bool ok = false;
};

struct AnomalyResult {
    std::vector<double> mad_zscores;
    std::vector<double> cusum_pos;
    std::vector<double> cusum_neg;
    std::vector<size_t> mad_anomaly_indices;
    std::vector<size_t> cusum_anomaly_indices;
    bool ok = false;
};

struct TechnicalIndicatorsResult {
    std::vector<double> ema_fast;
    std::vector<double> ema_slow;
    std::vector<double> macd_line;
    std::vector<double> macd_signal;
    std::vector<double> macd_hist;
    std::vector<double> rsi;
    std::vector<double> bb_mid;
    std::vector<double> bb_upper;
    std::vector<double> bb_lower;
    std::vector<double> atr;
    bool ok = false;
};

enum class BacktestStrategyKind {
    EmaCrossover = 0,
    RsiMeanReversion,
    PairsZScore,
    BollingerBreakout
};

const char* backtestStrategyLabel(BacktestStrategyKind k) noexcept;

struct BacktestConfig {
    BacktestStrategyKind strategy = BacktestStrategyKind::EmaCrossover;
    int ema_fast_period = 12;
    int ema_slow_period = 26;
    int rsi_period = 14;
    double rsi_oversold = 30.0;
    double rsi_overbought = 70.0;
    int zscore_window = 30;
    double zscore_entry = 1.8;
    double zscore_exit = 0.25;
    int bb_period = 20;
    double bb_mult = 2.0;

    bool allow_short = false;
    double commission_bps = 5.0; // per side
    double slippage_bps = 5.0;   // per side
    double initial_capital = 100000.0;
    double periods_per_year = 252.0;
    double risk_free_annual = 0.04;
};

struct TradeRecord {
    size_t entry_idx = 0;
    size_t exit_idx = 0;
    std::string entry_date;
    std::string exit_date;
    int side = 1; // +1 Long, -1 Short
    double entry_price = 0.0;
    double exit_price = 0.0;
    double net_return_pct = 0.0;
    double pnl_usd = 0.0;
    size_t holding_bars = 0;
};

struct BacktestResult {
    std::string strategy_name;
    PerformanceMetrics strategy_perf;
    PerformanceMetrics buy_hold_perf;
    std::vector<int> positions;           // -1, 0, +1 per bar
    std::vector<double> strategy_returns;
    std::vector<double> strategy_equity;  // scaled to initial_capital
    std::vector<double> buy_hold_equity;  // scaled to initial_capital
    std::vector<TradeRecord> trades;

    int total_trades = 0;
    double win_rate_pct = 0.0;
    double avg_trade_return_pct = 0.0;
    double total_costs_usd = 0.0;
    bool ok = false;
    std::string error;
};

DecompositionResult runHodrickPrescottFilter(const std::vector<double>& y, double lambda = 1600.0);
DecompositionResult runStlDecomposition(const std::vector<double>& y, int seasonal_period = 12);
SpectralPeriodogramResult computeSpectralPeriodogram(const std::vector<double>& y);
HmmRegimeResult fitGaussianHmm(const std::vector<double>& returns, int num_states = 3, int max_iter = 60);
ChangePointResult detectChangePointsPelt(const std::vector<double>& y, double penalty_scale = 1.5, int min_seg_len = 10);
AnomalyResult detectAnomaliesMadCusum(const std::vector<double>& y, double mad_thresh = 3.5, double cusum_k = 0.5, double cusum_h = 5.0);

TechnicalIndicatorsResult computeTechnicalIndicators(const std::vector<double>& prices,
                                                     int ema_fast = 12, int ema_slow = 26,
                                                     int rsi_period = 14, int bb_period = 20, double bb_mult = 2.0);

BacktestResult runStrategyBacktest(const std::vector<double>& prices,
                                   const std::vector<std::string>& date_labels,
                                   const BacktestConfig& cfg,
                                   const std::vector<double>& pair_zscore_override = {});

} // namespace fiskal::quant
