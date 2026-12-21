#include "quant/SignalsAndBacktest.h"

#include "quant/DescriptiveStats.h"

#include <Eigen/Dense>
#include <Eigen/Sparse>

#include <algorithm>
#include <cmath>
#include <complex>
#include <limits>
#include <numeric>

namespace fiskal::quant {

namespace {

constexpr double kPi = 3.14159265358979323846;

double gaussPdf(double x, double mu, double var) noexcept {
    const double v = std::max(var, 1e-10);
    const double d = x - mu;
    return std::exp(-0.5 * d * d / v) / std::sqrt(2.0 * kPi * v);
}

// In-place radix-2 Cooley-Tukey FFT
void fftRadix2(std::vector<std::complex<double>>& a) {
    const size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; ++i) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        const double ang = -2.0 * kPi / static_cast<double>(len);
        const std::complex<double> wlen(std::cos(ang), std::sin(ang));
        for (size_t i = 0; i < n; i += len) {
            std::complex<double> w(1.0, 0.0);
            for (size_t j = 0; j < len / 2; ++j) {
                const auto u = a[i + j];
                const auto v = a[i + j + len / 2] * w;
                a[i + j] = u + v;
                a[i + j + len / 2] = u - v;
                w *= wlen;
            }
        }
    }
}

std::vector<double> sanitizeFiniteSeries(const std::vector<double>& x) {
    std::vector<double> out = x;
    size_t first_valid = out.size();
    for (size_t i = 0; i < out.size(); ++i) {
        if (std::isfinite(out[i])) {
            first_valid = i;
            break;
        }
    }
    if (first_valid == out.size()) return {};
    for (size_t i = 0; i < first_valid; ++i) out[i] = out[first_valid];
    for (size_t i = first_valid + 1; i < out.size(); ++i) {
        if (!std::isfinite(out[i])) out[i] = out[i - 1];
    }
    return out;
}

std::vector<double> computeEma(const std::vector<double>& x, int period) {
    const size_t n = x.size();
    std::vector<double> out(n, 0.0);
    if (n == 0) return out;
    const double alpha = 2.0 / static_cast<double>(std::max(1, period) + 1);
    out[0] = x[0];
    for (size_t i = 1; i < n; ++i) {
        out[i] = alpha * x[i] + (1.0 - alpha) * out[i - 1];
    }
    return out;
}

} // namespace

const char* backtestStrategyLabel(BacktestStrategyKind k) noexcept {
    switch (k) {
        case BacktestStrategyKind::EmaCrossover:      return "EMA Crossover";
        case BacktestStrategyKind::RsiMeanReversion:  return "RSI Mean-Reversion";
        case BacktestStrategyKind::PairsZScore:       return "Z-Score Mean-Reversion";
        case BacktestStrategyKind::BollingerBreakout: return "Bollinger Band Breakout";
    }
    return "EMA Crossover";
}

DecompositionResult runHodrickPrescottFilter(const std::vector<double>& y, double lambda) {
    DecompositionResult res;
    res.hp_lambda = std::max(0.1, lambda);
    const size_t n = y.size();
    if (n < 6) return res;

    // Sparse banded HP filter (Hamilton 2018 objects; macro desks run it anyway)
    using Triplet = Eigen::Triplet<double>;
    std::vector<Triplet> trips;
    trips.reserve(n * 5);

    auto addEntry = [&](int r, int c, double v) {
        trips.emplace_back(r, c, v);
    };

    for (size_t i = 0; i < n; ++i) addEntry(static_cast<int>(i), static_cast<int>(i), 1.0);
    for (size_t i = 0; i + 2 < n; ++i) {
        const int r0 = static_cast<int>(i);
        const int r1 = static_cast<int>(i + 1);
        const int r2 = static_cast<int>(i + 2);
        // Second difference row [1, -2, 1] -> outer product scaled by lambda
        const double l = res.hp_lambda;
        addEntry(r0, r0,  1.0 * l); addEntry(r0, r1, -2.0 * l); addEntry(r0, r2,  1.0 * l);
        addEntry(r1, r0, -2.0 * l); addEntry(r1, r1,  4.0 * l); addEntry(r1, r2, -2.0 * l);
        addEntry(r2, r0,  1.0 * l); addEntry(r2, r1, -2.0 * l); addEntry(r2, r2,  1.0 * l);
    }

    Eigen::SparseMatrix<double> A(static_cast<Eigen::Index>(n), static_cast<Eigen::Index>(n));
    A.setFromTriplets(trips.begin(), trips.end());

    Eigen::SimplicialLDLT<Eigen::SparseMatrix<double>> solver;
    solver.compute(A);
    if (solver.info() != Eigen::Success) return res;

    Eigen::VectorXd yv = Eigen::Map<const Eigen::VectorXd>(y.data(), static_cast<Eigen::Index>(n));
    Eigen::VectorXd g = solver.solve(yv);
    if (!g.allFinite()) return res;

    res.trend.assign(g.data(), g.data() + n);
    res.seasonal.assign(n, 0.0);
    res.remainder.resize(n);
    for (size_t i = 0; i < n; ++i) res.remainder[i] = y[i] - res.trend[i];
    res.ok = true;
    return res;
}

DecompositionResult runStlDecomposition(const std::vector<double>& y, int seasonal_period) {
    DecompositionResult res;
    const size_t n = y.size();
    if (n < 8) return res;
    for (double v : y) {
        if (!std::isfinite(v)) return res;
    }

    const int m = (seasonal_period > 1 && static_cast<size_t>(seasonal_period) <= n / 2) ? seasonal_period : 1;
    res.seasonal_period = m;
    if (m <= 1) {
        return runHodrickPrescottFilter(y, 1600.0);
    }

    std::vector<double> seasonal(n, 0.0);
    std::vector<double> trend(n, 0.0);

    // 3 outer STL-style iterations alternating HP smooth trend and cycle-subseries seasonal smoothing
    for (int iter = 0; iter < 3; ++iter) {
        std::vector<double> deseason(n);
        for (size_t i = 0; i < n; ++i) deseason[i] = y[i] - seasonal[i];

        // Ravn-Uhlig textbook magic numbers (14400 monthly, 1600 quarterly)
        const double hp_lam = (m >= 12) ? 14400.0 : 1600.0;
        const auto hp = runHodrickPrescottFilter(deseason, hp_lam);
        trend = hp.ok ? hp.trend : deseason;

        // Detrended series -> average per seasonal subseries
        std::vector<double> sub_avg(static_cast<size_t>(m), 0.0);
        std::vector<int> sub_cnt(static_cast<size_t>(m), 0);
        for (size_t i = 0; i < n; ++i) {
            sub_avg[i % static_cast<size_t>(m)] += (y[i] - trend[i]);
            sub_cnt[i % static_cast<size_t>(m)]++;
        }
        double mean_s = 0.0;
        for (int k = 0; k < m; ++k) {
            if (sub_cnt[static_cast<size_t>(k)] > 0) sub_avg[static_cast<size_t>(k)] /= sub_cnt[static_cast<size_t>(k)];
            mean_s += sub_avg[static_cast<size_t>(k)];
        }
        mean_s /= static_cast<double>(m);
        for (int k = 0; k < m; ++k) sub_avg[static_cast<size_t>(k)] -= mean_s;
        for (size_t i = 0; i < n; ++i) seasonal[i] = sub_avg[i % static_cast<size_t>(m)];
    }

    res.trend = std::move(trend);
    res.seasonal = std::move(seasonal);
    res.remainder.resize(n);
    for (size_t i = 0; i < n; ++i) {
        res.remainder[i] = y[i] - res.trend[i] - res.seasonal[i];
    }
    res.ok = true;
    return res;
}

SpectralPeriodogramResult computeSpectralPeriodogram(const std::vector<double>& y) {
    SpectralPeriodogramResult res;
    const size_t n = y.size();
    if (n < 12) return res;
    for (double v : y) {
        if (!std::isfinite(v)) return res;
    }

    // Linearly detrend before FFT to remove DC/trend leakage
    double tm = 0.5 * static_cast<double>(n - 1);
    double ym = 0.0;
    for (double v : y) ym += v;
    ym /= static_cast<double>(n);
    double num = 0.0, den = 0.0;
    for (size_t i = 0; i < n; ++i) {
        const double dt = static_cast<double>(i) - tm;
        num += dt * (y[i] - ym);
        den += dt * dt;
    }
    const double slope = (den > 1e-18) ? (num / den) : 0.0;
    const double intercept = ym - slope * tm;

    // Next power of 2 >= n
    size_t fft_n = 1;
    while (fft_n < n) fft_n <<= 1;

    std::vector<std::complex<double>> buf(fft_n, {0.0, 0.0});
    for (size_t i = 0; i < n; ++i) {
        const double detrended = y[i] - (intercept + slope * static_cast<double>(i));
        // Hann window reduces spectral leakage
        const double win = 0.5 * (1.0 - std::cos(2.0 * kPi * static_cast<double>(i) / static_cast<double>(n - 1)));
        buf[i] = {detrended * win, 0.0};
    }

    fftRadix2(buf);

    const size_t half = fft_n / 2;
    res.frequencies.reserve(half);
    res.periods.reserve(half);
    res.power.reserve(half);
    for (size_t k = 1; k <= half; ++k) {
        const double freq = static_cast<double>(k) / static_cast<double>(fft_n);
        const double pwr = std::norm(buf[k]) / static_cast<double>(n);
        res.frequencies.push_back(freq);
        res.periods.push_back(1.0 / freq);
        res.power.push_back(pwr);
    }

    // Identify Top-3 distinct local spectral peaks
    std::vector<SpectralPeak> peaks;
    for (size_t i = 1; i + 1 < res.power.size(); ++i) {
        if (res.power[i] > res.power[i - 1] && res.power[i] >= res.power[i + 1]) {
            peaks.push_back({res.frequencies[i], res.periods[i], res.power[i]});
        }
    }
    std::sort(peaks.begin(), peaks.end(), [](const SpectralPeak& a, const SpectralPeak& b) { return a.power > b.power; });
    if (peaks.size() > 3) peaks.resize(3);
    res.top_cycles = std::move(peaks);
    res.ok = !res.power.empty();
    return res;
}

HmmRegimeResult fitGaussianHmm(const std::vector<double>& returns, int num_states, int max_iter) {
    HmmRegimeResult res;
    const int K = std::clamp(num_states, 2, 3);
    const int iters = std::max(1, max_iter);
    const size_t T = returns.size();
    res.num_states = K;
    if (T < 24) return res;
    for (double r : returns) {
        if (!std::isfinite(r)) return res;
    }

    // Initialize state means & variances from empirical volatility quantiles
    double mean_all = 0.0;
    for (double r : returns) mean_all += r;
    mean_all /= static_cast<double>(T);
    double var_all = 0.0;
    for (double r : returns) var_all += (r - mean_all) * (r - mean_all);
    var_all = std::max(var_all / static_cast<double>(T), 1e-8);

    std::vector<double> pi(static_cast<size_t>(K), 1.0 / static_cast<double>(K));
    std::vector<std::vector<double>> A(static_cast<size_t>(K), std::vector<double>(static_cast<size_t>(K), 0.0));
    std::vector<double> mu(static_cast<size_t>(K), mean_all);
    std::vector<double> var(static_cast<size_t>(K), var_all);

    // Sticky 90% self-transition prior: regimes persist right up until the week you size up
    for (int i = 0; i < K; ++i) {
        for (int j = 0; j < K; ++j) {
            A[static_cast<size_t>(i)][static_cast<size_t>(j)] = (i == j) ? 0.90 : (0.10 / static_cast<double>(K - 1));
        }
    }
    if (K == 2) {
        mu[0] = mean_all + 0.35 * std::sqrt(var_all);  var[0] = var_all * 0.45;
        mu[1] = mean_all - 0.35 * std::sqrt(var_all);  var[1] = var_all * 2.20;
    } else {
        mu[0] = mean_all + 0.40 * std::sqrt(var_all);  var[0] = var_all * 0.40;
        mu[1] = mean_all;                              var[1] = var_all * 1.00;
        mu[2] = mean_all - 0.50 * std::sqrt(var_all);  var[2] = var_all * 2.80;
    }

    std::vector<std::vector<double>> alpha(T, std::vector<double>(static_cast<size_t>(K), 0.0));
    std::vector<std::vector<double>> beta(T, std::vector<double>(static_cast<size_t>(K), 0.0));
    std::vector<std::vector<double>> gamma(T, std::vector<double>(static_cast<size_t>(K), 0.0));
    std::vector<double> scale(T, 1.0);

    double prev_ll = -std::numeric_limits<double>::infinity();
    int iter = 0;
    for (; iter < iters; ++iter) {
        // 1. Scaled Forward pass
        double ll = 0.0;
        for (size_t t = 0; t < T; ++t) {
            double c = 0.0;
            for (int j = 0; j < K; ++j) {
                const double emit = std::max(gaussPdf(returns[t], mu[static_cast<size_t>(j)], var[static_cast<size_t>(j)]), 1e-300);
                if (t == 0) {
                    alpha[0][static_cast<size_t>(j)] = pi[static_cast<size_t>(j)] * emit;
                } else {
                    double s = 0.0;
                    for (int i = 0; i < K; ++i) s += alpha[t - 1][static_cast<size_t>(i)] * A[static_cast<size_t>(i)][static_cast<size_t>(j)];
                    alpha[t][static_cast<size_t>(j)] = s * emit;
                }
                c += alpha[t][static_cast<size_t>(j)];
            }
            c = std::max(c, 1e-300);
            scale[t] = 1.0 / c;
            for (int j = 0; j < K; ++j) alpha[t][static_cast<size_t>(j)] *= scale[t];
            ll -= std::log(scale[t]);
        }

        // 2. Scaled Backward pass
        for (int i = 0; i < K; ++i) beta[T - 1][static_cast<size_t>(i)] = scale[T - 1];
        for (size_t t = T - 1; t-- > 0;) {
            for (int i = 0; i < K; ++i) {
                double s = 0.0;
                for (int j = 0; j < K; ++j) {
                    const double emit = std::max(gaussPdf(returns[t + 1], mu[static_cast<size_t>(j)], var[static_cast<size_t>(j)]), 1e-300);
                    s += A[static_cast<size_t>(i)][static_cast<size_t>(j)] * emit * beta[t + 1][static_cast<size_t>(j)];
                }
                beta[t][static_cast<size_t>(i)] = s * scale[t];
            }
        }

        // 3. E-step: gamma_t(i) & xi_sum(i, j)
        std::vector<std::vector<double>> xi_sum(static_cast<size_t>(K), std::vector<double>(static_cast<size_t>(K), 0.0));
        std::vector<double> gamma_sum(static_cast<size_t>(K), 0.0);
        std::vector<double> gamma_sum_tm1(static_cast<size_t>(K), 0.0);

        for (size_t t = 0; t < T; ++t) {
            double gnorm = 0.0;
            for (int i = 0; i < K; ++i) {
                gamma[t][static_cast<size_t>(i)] = alpha[t][static_cast<size_t>(i)] * beta[t][static_cast<size_t>(i)];
                gnorm += gamma[t][static_cast<size_t>(i)];
            }
            gnorm = std::max(gnorm, 1e-300);
            for (int i = 0; i < K; ++i) {
                gamma[t][static_cast<size_t>(i)] /= gnorm;
                gamma_sum[static_cast<size_t>(i)] += gamma[t][static_cast<size_t>(i)];
                if (t + 1 < T) gamma_sum_tm1[static_cast<size_t>(i)] += gamma[t][static_cast<size_t>(i)];
            }

            if (t + 1 < T) {
                double xnorm = 0.0;
                std::vector<std::vector<double>> xi_t(static_cast<size_t>(K), std::vector<double>(static_cast<size_t>(K), 0.0));
                for (int i = 0; i < K; ++i) {
                    for (int j = 0; j < K; ++j) {
                        const double emit = std::max(gaussPdf(returns[t + 1], mu[static_cast<size_t>(j)], var[static_cast<size_t>(j)]), 1e-300);
                        xi_t[static_cast<size_t>(i)][static_cast<size_t>(j)] =
                            alpha[t][static_cast<size_t>(i)] * A[static_cast<size_t>(i)][static_cast<size_t>(j)] * emit * beta[t + 1][static_cast<size_t>(j)];
                        xnorm += xi_t[static_cast<size_t>(i)][static_cast<size_t>(j)];
                    }
                }
                xnorm = std::max(xnorm, 1e-300);
                for (int i = 0; i < K; ++i) {
                    for (int j = 0; j < K; ++j) {
                        xi_sum[static_cast<size_t>(i)][static_cast<size_t>(j)] += xi_t[static_cast<size_t>(i)][static_cast<size_t>(j)] / xnorm;
                    }
                }
            }
        }

        // 4. M-step parameter updates
        for (int i = 0; i < K; ++i) {
            pi[static_cast<size_t>(i)] = std::max(1e-6, gamma[0][static_cast<size_t>(i)]);
            const double den_a = std::max(gamma_sum_tm1[static_cast<size_t>(i)], 1e-9);
            double row_s = 0.0;
            for (int j = 0; j < K; ++j) {
                A[static_cast<size_t>(i)][static_cast<size_t>(j)] = std::max(1e-5, xi_sum[static_cast<size_t>(i)][static_cast<size_t>(j)] / den_a);
                row_s += A[static_cast<size_t>(i)][static_cast<size_t>(j)];
            }
            for (int j = 0; j < K; ++j) A[static_cast<size_t>(i)][static_cast<size_t>(j)] /= row_s;

            const double den_g = std::max(gamma_sum[static_cast<size_t>(i)], 1e-9);
            double m_num = 0.0;
            for (size_t t = 0; t < T; ++t) m_num += gamma[t][static_cast<size_t>(i)] * returns[t];
            mu[static_cast<size_t>(i)] = m_num / den_g;

            double v_num = 0.0;
            for (size_t t = 0; t < T; ++t) {
                const double d = returns[t] - mu[static_cast<size_t>(i)];
                v_num += gamma[t][static_cast<size_t>(i)] * d * d;
            }
            // Floor state variance so one quiet stretch does not collapse into a Dirac delta
            var[static_cast<size_t>(i)] = std::max(v_num / den_g, var_all * 0.02);
        }
        double pi_sum = 0.0;
        for (double v : pi) pi_sum += v;
        for (double& v : pi) v /= pi_sum;

        if (std::abs(ll - prev_ll) < 1e-5) {
            prev_ll = ll;
            ++iter;
            break;
        }
        prev_ll = ll;
    }

    // Order states cleanly by ascending volatility: 0=Low-Vol (Bull), 1=Mid-Vol, 2=High-Vol (Bear/Crisis)
    std::vector<int> perm(static_cast<size_t>(K));
    std::iota(perm.begin(), perm.end(), 0);
    std::sort(perm.begin(), perm.end(), [&](int a, int b) { return var[static_cast<size_t>(a)] < var[static_cast<size_t>(b)]; });

    res.state_means.resize(static_cast<size_t>(K));
    res.state_vols.resize(static_cast<size_t>(K));
    res.initial_probs.resize(static_cast<size_t>(K));
    res.transition_matrix.assign(static_cast<size_t>(K), std::vector<double>(static_cast<size_t>(K), 0.0));
    res.posterior_probs.assign(static_cast<size_t>(K), std::vector<double>(T, 0.0));

    for (int i = 0; i < K; ++i) {
        const size_t oi = static_cast<size_t>(perm[static_cast<size_t>(i)]);
        res.state_means[static_cast<size_t>(i)] = mu[oi];
        res.state_vols[static_cast<size_t>(i)] = std::sqrt(var[oi]);
        res.initial_probs[static_cast<size_t>(i)] = pi[oi];
        for (int j = 0; j < K; ++j) {
            const size_t oj = static_cast<size_t>(perm[static_cast<size_t>(j)]);
            res.transition_matrix[static_cast<size_t>(i)][static_cast<size_t>(j)] = A[oi][oj];
        }
        for (size_t t = 0; t < T; ++t) {
            res.posterior_probs[static_cast<size_t>(i)][t] = gamma[t][oi];
        }
    }

    if (K == 2) {
        res.state_labels = {"Low-Vol (Bull)", "High-Vol (Stress)"};
    } else {
        res.state_labels = {"Low-Vol (Bull)", "Mid-Vol (Neutral)", "High-Vol (Bear/Stress)"};
    }

    // Exact log-space Viterbi decoding on sorted states
    std::vector<std::vector<double>> dp(T, std::vector<double>(static_cast<size_t>(K), -1e300));
    std::vector<std::vector<int>> back(T, std::vector<int>(static_cast<size_t>(K), 0));

    for (int j = 0; j < K; ++j) {
        const double v = res.state_vols[static_cast<size_t>(j)] * res.state_vols[static_cast<size_t>(j)];
        dp[0][static_cast<size_t>(j)] = std::log(std::max(res.initial_probs[static_cast<size_t>(j)], 1e-12)) +
                                        std::log(std::max(gaussPdf(returns[0], res.state_means[static_cast<size_t>(j)], v), 1e-300));
    }
    for (size_t t = 1; t < T; ++t) {
        for (int j = 0; j < K; ++j) {
            const double v = res.state_vols[static_cast<size_t>(j)] * res.state_vols[static_cast<size_t>(j)];
            const double log_emit = std::log(std::max(gaussPdf(returns[t], res.state_means[static_cast<size_t>(j)], v), 1e-300));
            double best_val = -1e300;
            int best_prev = 0;
            for (int i = 0; i < K; ++i) {
                const double cand = dp[t - 1][static_cast<size_t>(i)] +
                                    std::log(std::max(res.transition_matrix[static_cast<size_t>(i)][static_cast<size_t>(j)], 1e-12));
                if (cand > best_val) {
                    best_val = cand;
                    best_prev = i;
                }
            }
            dp[t][static_cast<size_t>(j)] = best_val + log_emit;
            back[t][static_cast<size_t>(j)] = best_prev;
        }
    }

    res.viterbi_states.resize(T);
    int best_last = 0;
    for (int j = 1; j < K; ++j) {
        if (dp[T - 1][static_cast<size_t>(j)] > dp[T - 1][static_cast<size_t>(best_last)]) best_last = j;
    }
    res.viterbi_states[T - 1] = best_last;
    for (size_t t = T - 1; t-- > 0;) {
        res.viterbi_states[t] = back[t + 1][static_cast<size_t>(res.viterbi_states[t + 1])];
    }

    res.current_regime = res.viterbi_states.back();
    res.log_likelihood = prev_ll;
    res.em_iterations = iter;
    res.converged = std::isfinite(prev_ll);
    return res;
}

ChangePointResult detectChangePointsPelt(const std::vector<double>& y, double penalty_scale, int min_seg_len) {
    ChangePointResult res;
    const size_t n = y.size();
    const size_t min_len = static_cast<size_t>(std::max(4, min_seg_len));
    if (n < 2 * min_len || !std::isfinite(penalty_scale)) return res;
    double y_shift = 0.0;
    for (double v : y) {
        if (!std::isfinite(v)) return res;
        y_shift += v;
    }
    y_shift /= static_cast<double>(n);

    // Mean-centered prefix sums avoid catastrophic cancellation on high-level series
    std::vector<double> csum(n + 1, 0.0), csum2(n + 1, 0.0);
    for (size_t i = 0; i < n; ++i) {
        const double ys = y[i] - y_shift;
        csum[i + 1] = csum[i] + ys;
        csum2[i + 1] = csum2[i] + ys * ys;
    }
    const double global_mean = csum[n] / static_cast<double>(n);
    const double global_var = std::max((csum2[n] / static_cast<double>(n)) - global_mean * global_mean, 1e-12);
    const double var_floor = global_var * 1e-4;

    auto segCost = [&](size_t s, size_t e) noexcept -> double {
        const double len = static_cast<double>(e - s);
        const double m = (csum[e] - csum[s]) / len;
        const double v = std::max((csum2[e] - csum2[s]) / len - m * m, var_floor);
        return len * std::log(v);
    };

    const double beta = std::max(0.5, penalty_scale) * 2.5 * std::log(static_cast<double>(n));
    res.penalty = beta;

    std::vector<double> F(n + 1, std::numeric_limits<double>::infinity());
    std::vector<size_t> prev_cp(n + 1, 0);
    F[0] = -beta;

    std::vector<size_t> candidates;
    candidates.push_back(0);

    for (size_t t = min_len; t <= n; ++t) {
        if (t >= 2 * min_len) {
            candidates.push_back(t - min_len);
        }

        double best_cost = std::numeric_limits<double>::infinity();
        size_t best_s = 0;
        for (size_t s : candidates) {
            if (t - s < min_len) continue;
            const double c_val = F[s] + segCost(s, t) + beta;
            if (c_val < best_cost) {
                best_cost = c_val;
                best_s = s;
            }
        }
        F[t] = best_cost;
        prev_cp[t] = best_s;

        // Prune against t_ref = t - min_len (once t_ref is an admissible changepoint for all T >= t)
        if (t >= 2 * min_len) {
            const size_t t_ref = t - min_len;
            std::vector<size_t> next_candidates;
            next_candidates.reserve(candidates.size());
            for (size_t s : candidates) {
                if (s >= t_ref || t_ref - s < min_len || F[s] + segCost(s, t_ref) <= F[t_ref] + 1e-9) {
                    next_candidates.push_back(s);
                }
            }
            candidates = std::move(next_candidates);
        }
    }

    std::vector<size_t> cps;
    size_t cur = prev_cp[n];
    while (cur > 0) {
        cps.push_back(cur);
        cur = prev_cp[cur];
    }
    std::reverse(cps.begin(), cps.end());
    res.indices = std::move(cps);
    res.ok = true;
    return res;
}

AnomalyResult detectAnomaliesMadCusum(const std::vector<double>& y, double mad_thresh, double cusum_k, double cusum_h) {
    AnomalyResult res;
    const size_t n = y.size();
    if (n < 8 || !std::isfinite(mad_thresh) || !std::isfinite(cusum_k) || !std::isfinite(cusum_h)) return res;
    for (double v : y) {
        if (!std::isfinite(v)) return res;
    }

    const auto st = computeColumnStats("Series", y);
    // Preserve robust MAD scale; only fall back to std_dev when MAD collapses to zero
    const double mad = (st.mad > 1e-12) ? st.mad : (st.std_dev * 0.6745);
    const double sd = std::max(st.std_dev, 1e-12);

    res.mad_zscores.resize(n, 0.0);
    res.cusum_pos.resize(n, 0.0);
    res.cusum_neg.resize(n, 0.0);

    double sp = 0.0, sn = 0.0;
    for (size_t i = 0; i < n; ++i) {
        const double mz = (mad > 1e-12) ? (0.67448975 * (y[i] - st.median) / mad) : 0.0;
        res.mad_zscores[i] = mz;
        if (std::abs(mz) > mad_thresh) {
            res.mad_anomaly_indices.push_back(i);
        }

        const double z = (y[i] - st.mean) / sd;
        sp = std::max(0.0, sp + z - cusum_k);
        sn = std::max(0.0, sn - z - cusum_k);
        res.cusum_pos[i] = sp;
        res.cusum_neg[i] = sn;
        if (sp > cusum_h || sn > cusum_h) {
            res.cusum_anomaly_indices.push_back(i);
            // Reset CUSUM accumulator after alarm to detect subsequent regime shifts cleanly
            if (sp > cusum_h) sp = 0.0;
            if (sn > cusum_h) sn = 0.0;
        }
    }
    res.ok = true;
    return res;
}

TechnicalIndicatorsResult computeTechnicalIndicators(const std::vector<double>& raw_prices,
                                                     int ema_fast, int ema_slow,
                                                     int rsi_period, int bb_period, double bb_mult) {
    TechnicalIndicatorsResult res;
    if (raw_prices.size() < 5) return res;
    const std::vector<double> prices = sanitizeFiniteSeries(raw_prices);
    const size_t n = prices.size();
    if (n < 5) return res;

    res.ema_fast = computeEma(prices, ema_fast);
    res.ema_slow = computeEma(prices, ema_slow);

    // MACD (12, 26, 9)
    const auto e12 = computeEma(prices, 12);
    const auto e26 = computeEma(prices, 26);
    res.macd_line.resize(n);
    for (size_t i = 0; i < n; ++i) res.macd_line[i] = e12[i] - e26[i];
    res.macd_signal = computeEma(res.macd_line, 9);
    res.macd_hist.resize(n);
    for (size_t i = 0; i < n; ++i) res.macd_hist[i] = res.macd_line[i] - res.macd_signal[i];

    // Wilder RSI
    const int rp = std::max(2, rsi_period);
    res.rsi.assign(n, 50.0);
    double avg_gain = 0.0, avg_loss = 0.0;
    for (size_t i = 1; i < n; ++i) {
        const double diff = prices[i] - prices[i - 1];
        const double g = std::max(diff, 0.0);
        const double l = std::max(-diff, 0.0);
        if (i <= static_cast<size_t>(rp)) {
            avg_gain += g / static_cast<double>(rp);
            avg_loss += l / static_cast<double>(rp);
        } else {
            avg_gain = (avg_gain * static_cast<double>(rp - 1) + g) / static_cast<double>(rp);
            avg_loss = (avg_loss * static_cast<double>(rp - 1) + l) / static_cast<double>(rp);
        }
        if (i >= static_cast<size_t>(rp)) {
            if (avg_loss <= 1e-12) {
                res.rsi[i] = (avg_gain <= 1e-12) ? 50.0 : 100.0;
            } else {
                const double rs = avg_gain / avg_loss;
                res.rsi[i] = 100.0 - 100.0 / (1.0 + rs);
            }
        }
    }

    // Bollinger Bands & Close-to-Close ATR
    const size_t bp = static_cast<size_t>(std::max(3, bb_period));
    res.bb_mid.resize(n);
    res.bb_upper.resize(n);
    res.bb_lower.resize(n);
    res.atr.resize(n, 0.0);

    for (size_t i = 0; i < n; ++i) {
        const size_t start = (i + 1 >= bp) ? (i + 1 - bp) : 0;
        const size_t cnt = i - start + 1;
        double m = 0.0;
        for (size_t j = start; j <= i; ++j) m += prices[j];
        m /= static_cast<double>(cnt);
        double v = 0.0;
        for (size_t j = start; j <= i; ++j) v += (prices[j] - m) * (prices[j] - m);
        const double sd = std::sqrt(v / static_cast<double>(cnt));
        res.bb_mid[i] = m;
        res.bb_upper[i] = m + bb_mult * sd;
        res.bb_lower[i] = m - bb_mult * sd;

        const double tr = (i > 0) ? std::abs(prices[i] - prices[i - 1]) : 0.0;
        res.atr[i] = (i == 0) ? tr : ((13.0 * res.atr[i - 1] + tr) / 14.0);
    }

    res.ok = true;
    return res;
}

BacktestResult runStrategyBacktest(const std::vector<double>& raw_prices,
                                   const std::vector<std::string>& date_labels,
                                   const BacktestConfig& cfg,
                                   const std::vector<double>& pair_zscore_override) {
    BacktestResult res;
    res.strategy_name = backtestStrategyLabel(cfg.strategy);
    if (raw_prices.size() < 20) {
        res.error = "Need at least 20 observations to run strategy backtest.";
        return res;
    }
    const std::vector<double> prices = sanitizeFiniteSeries(raw_prices);
    const size_t n = prices.size();
    if (n < 20) {
        res.error = "Price series contains no finite observations.";
        return res;
    }

    const auto ind = computeTechnicalIndicators(prices, cfg.ema_fast_period, cfg.ema_slow_period,
                                                cfg.rsi_period, cfg.bb_period, cfg.bb_mult);

    // Compute rolling Z-score if Pairs Z-Score mode without external spread Z-score
    std::vector<double> zscore(n, 0.0);
    if (pair_zscore_override.size() == n) {
        zscore = pair_zscore_override;
    } else {
        const size_t zw = static_cast<size_t>(std::max(5, cfg.zscore_window));
        for (size_t i = zw; i < n; ++i) {
            double m = 0.0;
            for (size_t j = i - zw; j < i; ++j) m += prices[j];
            m /= static_cast<double>(zw);
            double v = 0.0;
            for (size_t j = i - zw; j < i; ++j) v += (prices[j] - m) * (prices[j] - m);
            const double sd = std::sqrt(std::max(v / static_cast<double>(zw), 1e-12));
            zscore[i] = (prices[i] - m) / sd;
        }
    }

    // Generate causal target position at bar t close (executed on bar t+1; no look-ahead alpha allowed)
    res.positions.assign(n, 0);
    int cur_pos = 0;
    int warmup_i = std::max({cfg.ema_slow_period, cfg.rsi_period, cfg.bb_period, 10});
    if (cfg.strategy == BacktestStrategyKind::PairsZScore && pair_zscore_override.size() != n) {
        warmup_i = std::max(warmup_i, std::max(5, cfg.zscore_window));
    }
    const size_t warmup = static_cast<size_t>(warmup_i);

    for (size_t t = 0; t < n; ++t) {
        if (t < warmup) {
            res.positions[t] = 0;
            continue;
        }
        switch (cfg.strategy) {
            case BacktestStrategyKind::EmaCrossover:
                if (ind.ema_fast[t] > ind.ema_slow[t]) cur_pos = 1;
                else cur_pos = cfg.allow_short ? -1 : 0;
                break;
            case BacktestStrategyKind::RsiMeanReversion:
                if (ind.rsi[t] < cfg.rsi_oversold) cur_pos = 1;
                else if (ind.rsi[t] > cfg.rsi_overbought) cur_pos = cfg.allow_short ? -1 : 0;
                break;
            case BacktestStrategyKind::PairsZScore:
                if (zscore[t] < -cfg.zscore_entry) cur_pos = 1;
                else if (zscore[t] > cfg.zscore_entry) cur_pos = cfg.allow_short ? -1 : 0;
                else if (std::abs(zscore[t]) < cfg.zscore_exit) cur_pos = 0;
                break;
            case BacktestStrategyKind::BollingerBreakout:
                if (prices[t] > ind.bb_upper[t]) cur_pos = 1;
                else if (prices[t] < ind.bb_lower[t]) cur_pos = cfg.allow_short ? -1 : 0;
                break;
        }
        res.positions[t] = cur_pos;
    }

    // Commissions and slippage: the friction where most backtest Sharpe ratios quietly expire
    const double cost_per_unit_turn = (cfg.commission_bps + cfg.slippage_bps) * 1e-4;
    std::vector<double> bh_rets(n - 1, 0.0);
    res.strategy_returns.assign(n - 1, 0.0);
    res.strategy_equity.resize(n, cfg.initial_capital);
    res.buy_hold_equity.resize(n, cfg.initial_capital);

    auto dateAt = [&](size_t idx) -> std::string {
        if (idx < date_labels.size() && !date_labels[idx].empty()) return date_labels[idx];
        return "Bar " + std::to_string(idx + 1);
    };

    double eq = cfg.initial_capital;
    double bh_eq = cfg.initial_capital;
    int held_pos = 0;
    size_t open_idx = 0;
    double open_px = 0.0;
    double open_eq = cfg.initial_capital;

    for (size_t t = 1; t < n; ++t) {
        const double asset_ret = (std::abs(prices[t - 1]) > 1e-12) ? ((prices[t] - prices[t - 1]) / prices[t - 1]) : 0.0;
        bh_rets[t - 1] = asset_ret;
        bh_eq *= std::max(1e-6, 1.0 + asset_ret);
        res.buy_hold_equity[t] = bh_eq;

        const int target_pos = res.positions[t - 1];
        const int turnover = std::abs(target_pos - held_pos);
        const double tx_cost_frac = static_cast<double>(turnover) * cost_per_unit_turn;
        res.total_costs_usd += eq * tx_cost_frac;

        // Close open trade if position changes or flips
        if (held_pos != 0 && target_pos != held_pos) {
            TradeRecord tr;
            tr.entry_idx = open_idx;
            tr.exit_idx = t - 1;
            tr.entry_date = dateAt(open_idx);
            tr.exit_date = dateAt(t - 1);
            tr.side = held_pos;
            tr.entry_price = open_px;
            tr.exit_price = prices[t - 1];
            tr.holding_bars = (t - 1 >= open_idx) ? (t - 1 - open_idx) : 1;
            const double raw_ret = (std::abs(tr.entry_price) > 1e-12)
                                       ? (static_cast<double>(held_pos) * (tr.exit_price - tr.entry_price) / std::abs(tr.entry_price))
                                       : 0.0;
            tr.net_return_pct = (raw_ret - 2.0 * cost_per_unit_turn) * 100.0;
            tr.pnl_usd = open_eq * (tr.net_return_pct * 0.01);
            res.trades.push_back(std::move(tr));
        }
        if (target_pos != 0 && target_pos != held_pos) {
            open_idx = t - 1;
            open_px = prices[t - 1];
            open_eq = eq;
        }
        held_pos = target_pos;

        const double strat_r = static_cast<double>(held_pos) * asset_ret - tx_cost_frac;
        res.strategy_returns[t - 1] = strat_r;
        eq *= std::max(1e-6, 1.0 + strat_r);
        res.strategy_equity[t] = eq;
    }

    // Close final open position at last bar for clean reporting
    if (held_pos != 0 && n > 1) {
        TradeRecord tr;
        tr.entry_idx = open_idx;
        tr.exit_idx = n - 1;
        tr.entry_date = dateAt(open_idx);
        tr.exit_date = dateAt(n - 1);
        tr.side = held_pos;
        tr.entry_price = open_px;
        tr.exit_price = prices.back();
        tr.holding_bars = (n - 1 >= open_idx) ? (n - 1 - open_idx) : 1;
        const double raw_ret = (std::abs(tr.entry_price) > 1e-12)
                                   ? (static_cast<double>(held_pos) * (tr.exit_price - tr.entry_price) / std::abs(tr.entry_price))
                                   : 0.0;
        // Mark-to-market open position at final bar: only entry side cost was incurred
        tr.net_return_pct = (raw_ret - cost_per_unit_turn) * 100.0;
        tr.pnl_usd = open_eq * (tr.net_return_pct * 0.01);
        res.trades.push_back(std::move(tr));
    }

    std::vector<std::string> ret_dates;
    if (date_labels.size() == n) ret_dates.assign(date_labels.begin() + 1, date_labels.end());

    res.strategy_perf = computePerformanceTearsheet(res.strategy_returns, bh_rets, ret_dates, cfg.periods_per_year, cfg.risk_free_annual);
    res.buy_hold_perf = computePerformanceTearsheet(bh_rets, {}, ret_dates, cfg.periods_per_year, cfg.risk_free_annual);

    res.total_trades = static_cast<int>(res.trades.size());
    if (!res.trades.empty()) {
        int wins = 0;
        double sum_r = 0.0;
        for (const auto& tr : res.trades) {
            if (tr.net_return_pct > 0.0) ++wins;
            sum_r += tr.net_return_pct;
        }
        res.win_rate_pct = 100.0 * static_cast<double>(wins) / static_cast<double>(res.trades.size());
        res.avg_trade_return_pct = sum_r / static_cast<double>(res.trades.size());
    }

    res.ok = true;
    return res;
}

} // namespace fiskal::quant
