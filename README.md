# Fiskal's Analysis Tool

A native C++20 desktop app for analyzing and forecasting financial data from Excel, CSV, JSON, and Google Sheets. It builds into a single standalone binary (~12MB) and runs offline, only using the network when you fetch a Google Sheets link.

<p align="center">
  <img src="docs/screenshots/data-etl.png" width="49%" alt="Data & ETL" />
  <img src="docs/screenshots/forecastlab.png" width="49%" alt="Forecast Lab" />
  <br />
  <img src="docs/screenshots/riskfactors.png" width="49%" alt="Risk & Factors" />
  <img src="docs/screenshots/corporatedcf.png" width="49%" alt="Corporate & DCF" />
</p>

Built with Raylib, Dear ImGui (docking), ImPlot, Eigen3, and OpenXLSX. All data loading and quantitative math live in a standalone static library (`fiskal_core`) separate from the UI, with heavy fits running on a background worker pool so the interface stays responsive.

## What's in it

### Data & ETL
- Opens multi-sheet `.xlsx`, `.csv`, `.tsv`, `.json`, and public Google Sheets URLs (drag-and-drop supported).
- Uses memory-mapped (`MapViewOfFile` / `mmap`) multi-threaded parsing and compact columnar storage for large CSV/TSV files.
- Handles delimiter detection, ISO/US/EU and Excel serial dates, currency/accounting strings (`$1,240.50`, `(320.00)`, `4.2%`), date-based joins, resampling (daily to annual), missing-value imputation (drop, forward fill, linear, cubic spline), winsorization, and return/log/Box-Cox transforms.
- Includes summary statistics, Jarque-Bera normality tests, Freedman-Diaconis histograms with Normal and MLE Student-t overlays, and a virtualized grid viewer.
- Exports to CSV, multi-sheet `.xlsx` reports, Markdown/HTML tearsheets, and PNG screenshots.
- Ships with 4 built-in sample datasets (multi-asset market basket, quarterly corporate financials, monthly SaaS revenue, and sovereign yield curves).

### Forecasting & Econometrics
- Stationarity and serial diagnostics: ADF, KPSS, ACF/PACF (95% Bartlett bands), Ljung-Box, ARCH-LM, and Durbin-Watson.
- Forecasters with 80%/95% prediction intervals and calendar-accurate date stepping:
  - SARIMA / SARIMAX (auto-order by AICc, L-BFGS-B + Nelder-Mead)
  - Auto-ETS / Holt-Winters (additive and multiplicative)
  - Theta method and a Prophet-style additive model (piecewise trend + Fourier seasonality via ridge regression)
  - Kalman filter & RTS smoother
  - Lagged Ridge, Lasso, Elastic Net, and multi-threaded GBDT
  - Weighted top-3 ensemble
- Parallel walk-forward cross-validation leaderboard (RMSE, MAE, MAPE, sMAPE, MASE, directional accuracy, CRPS/pinball loss, interval coverage, Diebold-Mariano tests) that benchmarks models automatically on load.
- Conditional volatility: EWMA, GARCH(1,1), and GJR-GARCH(1,1) fitted with damped Newton-Raphson, analytic gradients/Hessians, and Bollerslev-Wooldridge QML standard errors.
- Multi-threaded Monte Carlo simulator (GBM, Merton jump-diffusion, Student-t, stationary block bootstrap) with what-if drift, volatility, and level shock controls.

### Risk, Portfolio Optimization & Stat-Arb
- Full tearsheet metrics (CAGR, Sharpe, Sortino, Calmar, Omega, Treynor, Information Ratio, Ulcer Index, Kelly, capture ratios, underwater drawdowns) and VaR/CVaR at 90%/95%/99% via historical, parametric, Cornish-Fisher, Monte Carlo, and EVT (POT-GPD).
- Factor stress replays (2008 GFC, 2020 COVID, 2022 rate shock), multivariate OLS via Eigen QR/SVD, rolling CAPM alpha/beta, and multi-factor attribution.
- Covariance estimators (sample, Ledoit-Wolf shrinkage, EWMA, Marchenko-Pastur RMT denoising) feeding Markowitz efficient frontier, Black-Litterman, Risk Parity (ERC), Hierarchical Risk Parity (HRP), and Min-CVaR optimizers.
- SVD PCA scree plots, correlation heatmaps, Granger causality, Engle-Granger cointegration, Ornstein-Uhlenbeck half-life, and a pairs scanner.

### Corporate Finance & FP&A
- Statement ratios (profitability, liquidity, solvency, growth), DuPont decomposition, Altman Z-Score, Piotroski F-Score, and Beneish M-Score.
- DCF workbench with CAPM WACC, multi-stage FCF projections, Gordon Growth / exit multiple terminal values, a 2D WACC vs. terminal growth sensitivity heatmap, and Monte Carlo DCF.
- Budget vs. actuals variance waterfalls, break-even analysis, and SaaS unit economics (ARR/MRR, burn, runway, LTV/CAC).

### Derivatives, Fixed Income & Signals
- Options pricing: Black-Scholes-Merton with 1st/2nd-order Greeks, implied volatility solver (Newton-Raphson / Brent), American binomial trees, Heston stochastic volatility (Gauss-Legendre quadrature), SABR calibration, Reiner-Rubinstein barriers, and geometric / control-variate arithmetic Asian options.
- Fixed income: bond pricing, YTM, Macaulay/modified duration, convexity, DV01, and Nelson-Siegel / Nelson-Siegel-Svensson spot and forward yield curves.
- Signals and backtesting: STL and Hodrick-Prescott decomposition, FFT periodograms, Gaussian HMM regimes (Baum-Welch / Viterbi), PELT changepoints, MAD/CUSUM anomaly detection, common technical overlays (EMA, MACD, RSI, Bollinger, ATR), and a rule-based strategy backtester with fees and slippage.

## Project Layout

```text
src/
  data/   # File & Google Sheets loaders, ETL pipeline, exporters
  quant/  # Econometrics, solvers, thread pool, statistical models
  ui/     # Raylib + Dear ImGui + ImPlot workspaces and async worker orchestration
tests/    # CTest verification suite
```

## Building from Source

### Requirements
- C++20 compiler (MinGW-w64 GCC 13+, MSVC 2022+, or Clang 16+)
- CMake 3.20+
- Git (CMake fetches Eigen3, OpenXLSX, Raylib 5.5, Dear ImGui docking, ImPlot, and rlImGui automatically)
- Linux/macOS: `libcurl` dev headers and standard OpenGL/windowing dev libraries

### Build & Test

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

Release builds on Windows with MinGW-w64 link the C/C++ and winpthread runtimes statically (`-static -static-libgcc -static-libstdc++ -mwindows`), so the output executable doesn't need external MinGW DLLs.