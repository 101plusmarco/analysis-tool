#include "ui/EconometricsWorkspace.h"

#include "ui/Theme.h"

#include <imgui.h>
#include <implot.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>

namespace fiskal::ui {

namespace {

std::string fmtVal(double v, int dec = 4) {
    if (!std::isfinite(v)) return "-";
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.*f", dec, v);
    return std::string(buf);
}

const char* sigStars(double p) noexcept {
    if (!std::isfinite(p)) return "";
    if (p < 0.01) return "***";
    if (p < 0.05) return "**";
    if (p < 0.10) return "*";
    return "";
}

void drawFieldLabel(const char* label) {
    const char* hash = std::strstr(label, "##");
    ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextSecondary);
    if (hash) {
        ImGui::TextUnformatted(label, hash);
    } else {
        ImGui::TextUnformatted(label);
    }
    ImGui::PopStyleColor();
}

void drawColumnCombo(const char* label,
                     std::string& current,
                     const data::DataTable& tbl,
                     bool numeric_only,
                     bool allow_none = false) {
    drawFieldLabel(label);
    const std::string id = std::string("##Col_") + label;
    const char* preview = current.empty() ? (allow_none ? "(None)" : "(Select)") : current.c_str();
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::BeginCombo(id.c_str(), preview)) {
        if (allow_none && ImGui::Selectable("(None)", current.empty())) {
            current.clear();
        }
        for (const auto& c : tbl.columns) {
            if (numeric_only && c.type != data::ColumnType::Numeric) continue;
            const bool sel = (c.name == current);
            if (ImGui::Selectable(c.name.c_str(), sel)) {
                current = c.name;
            }
            if (sel) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
}

void drawRegressionCoefTable(const quant::RegressionSpecResult& spec, const char* id) {
    const bool has_ame = std::any_of(spec.coefs.begin(), spec.coefs.end(),
                                     [](const quant::RegCoefRow& r) { return std::isfinite(r.marginal_effect); });
    const int ncols = has_ame ? 7 : 6;
    const ImGuiTableFlags tflags = ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg |
                                   ImGuiTableFlags_ScrollX | ImGuiTableFlags_ScrollY |
                                   ImGuiTableFlags_SizingFixedFit;
    const float tbl_h = std::min(dp(260.0f), dp(30.0f) + static_cast<float>(spec.coefs.size() + 1) * dp(24.0f));
    if (ImGui::BeginTable(id, ncols, tflags, ImVec2(-1.0f, tbl_h))) {
        ImGui::TableSetupScrollFreeze(1, 1);
        ImGui::TableSetupColumn("Variable", ImGuiTableColumnFlags_WidthFixed, dp(145.0f));
        ImGui::TableSetupColumn("Coef.", ImGuiTableColumnFlags_WidthFixed, dp(95.0f));
        ImGui::TableSetupColumn("Std. Err.", ImGuiTableColumnFlags_WidthFixed, dp(88.0f));
        ImGui::TableSetupColumn("z / t", ImGuiTableColumnFlags_WidthFixed, dp(72.0f));
        ImGui::TableSetupColumn("P>|z|", ImGuiTableColumnFlags_WidthFixed, dp(74.0f));
        ImGui::TableSetupColumn("95% CI", ImGuiTableColumnFlags_WidthFixed, dp(155.0f));
        if (has_ame) ImGui::TableSetupColumn("AME / HR", ImGuiTableColumnFlags_WidthFixed, dp(88.0f));
        ImGui::TableHeadersRow();

        for (const auto& r : spec.coefs) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextUnformatted(r.name.c_str());

            if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
            ImGui::TableSetColumnIndex(1);
            const ImVec4 c_col = (r.p_value < 0.05) ? ThemePalette::MintTeal : ThemePalette::TextPrimary;
            ImGui::PushStyleColor(ImGuiCol_Text, c_col);
            ImGui::Text("%s%s", fmtVal(r.estimate, 4).c_str(), sigStars(r.p_value));
            ImGui::PopStyleColor();

            ImGui::TableSetColumnIndex(2);
            ImGui::TextUnformatted(fmtVal(r.std_error, 4).c_str());

            ImGui::TableSetColumnIndex(3);
            ImGui::TextUnformatted(fmtVal(r.z_stat, 2).c_str());

            ImGui::TableSetColumnIndex(4);
            ImGui::TextUnformatted(fmtVal(r.p_value, 4).c_str());

            ImGui::TableSetColumnIndex(5);
            ImGui::Text("[%s, %s]", fmtVal(r.ci_lo95, 3).c_str(), fmtVal(r.ci_hi95, 3).c_str());

            if (has_ame) {
                ImGui::TableSetColumnIndex(6);
                ImGui::TextUnformatted(std::isfinite(r.marginal_effect) ? fmtVal(r.marginal_effect, 4).c_str() : "-");
            }
            if (appFonts().mono_regular) ImGui::PopFont();
        }
        ImGui::EndTable();
    }
}

void drawPanelRegressionTab(AppState& state) {
    auto& sess = state.econ.session;

    if (!sess.has_last_spec || !sess.last_spec.ok) {
        ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextSecondary);
        ImGui::TextWrapped(
            "Configure your model (Robust OLS, 1-Way/2-Way Panel FE, Random Effects + Hausman, IV 2SLS / 2-Step GMM, "
            "Logit, Probit, Poisson, NegBin, Quantile Regression, or Tobit) in the right panel and click 'Run Estimation'.");
        ImGui::PopStyleColor();
        ImGui::Spacing();
        if (ImGui::Button("Run Default Specification Now", ImVec2(dp(210.0f), dp(30.0f)))) {
            state.runEconometricsModelAsync();
        }
    } else {
        const auto& spec = sess.last_spec;
        drawSectionHeader(spec.model_title.c_str(), ("Dep: " + spec.dep_var + "  |  " + spec.vce_label).c_str());
        drawRegressionCoefTable(spec, "##ActiveEconCoefs");

        // Diagnostic pills strip
        ImGui::Spacing();
        if (std::isfinite(spec.first_stage_f)) {
            drawPillBadge(("1st-Stage F: " + fmtVal(spec.first_stage_f, 2)).c_str(),
                          spec.first_stage_f >= 10.0 ? ThemePalette::MintTeal : ThemePalette::CoralRose);
            ImGui::SameLine();
        }
        if (std::isfinite(spec.wu_hausman_stat)) {
            const char* lbl = std::isfinite(spec.first_stage_f) ? "Wu-Hausman p: " : "Hausman FE/RE p: ";
            drawPillBadge((std::string(lbl) + fmtVal(spec.wu_hausman_p, 4)).c_str(), ThemePalette::Amber);
            ImGui::SameLine();
        }
        if (std::isfinite(spec.sargan_hansen_j)) {
            drawPillBadge(("Hansen J p: " + fmtVal(spec.sargan_hansen_p, 4)).c_str(), ThemePalette::Cobalt);
            ImGui::SameLine();
        }
        if (std::isfinite(spec.auc_roc)) {
            drawPillBadge(("AUC-ROC: " + fmtVal(spec.auc_roc, 4)).c_str(), ThemePalette::MintTeal);
            ImGui::SameLine();
        }
        if (std::isfinite(spec.overdispersion_alpha)) {
            drawPillBadge(("NB2 Alpha: " + fmtVal(spec.overdispersion_alpha, 4)).c_str(), ThemePalette::Violet);
            ImGui::SameLine();
        }
        if (state.econ.wild_boot.ok) {
            drawPillBadge(("Wild Cluster Boot p (" + state.econ.wild_boot.coef_name + "): " +
                           fmtVal(state.econ.wild_boot.boot_p_value, 4)).c_str(),
                          ThemePalette::Violet);
            ImGui::SameLine();
        }
        ImGui::NewLine();
        if (!spec.extra_note.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextSecondary);
            ImGui::TextWrapped("%s", spec.extra_note.c_str());
            ImGui::PopStyleColor();
        }
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    // Publication-ready side-by-side esttab section
    drawSectionHeader("Publication Comparison Table (esttab)",
                      (std::to_string(sess.stored_specs.size()) + " stored specs").c_str());

    ImGui::SetNextItemWidth(dp(140.0f));
    ImGui::InputTextWithHint("##SpecLabel", "Model label (e.g. FE)", state.econ.spec_title_buf, sizeof(state.econ.spec_title_buf));
    ImGui::SameLine();
    if (ImGui::Button("Store Spec (eststo)") && sess.has_last_spec && sess.last_spec.ok) {
        std::string title = state.econ.spec_title_buf[0]
                                ? std::string(state.econ.spec_title_buf)
                                : ("M" + std::to_string(sess.stored_specs.size() + 1));
        sess.stored_specs.push_back(sess.last_spec);
        sess.stored_titles.push_back(title);
        state.econ.spec_title_buf[0] = '\0';
        state.setToast("Stored specification '" + title + "' for esttab.", false, 2.5f);
    }
    ImGui::SameLine();
    if (ImGui::Button("Clear") && !sess.stored_specs.empty()) {
        sess.stored_specs.clear();
        sess.stored_titles.clear();
    }
    ImGui::SameLine();
    if (ImGui::Button("Export LaTeX (.tex)") && !sess.stored_specs.empty()) {
        const std::string p = saveNativeFileDialog("regression_table.tex", "LaTeX Table (*.tex)", "tex");
        state.exportEsttabAsync("latex", p);
    }
    ImGui::SameLine();
    if (ImGui::Button("Export HTML") && !sess.stored_specs.empty()) {
        const std::string p = saveNativeFileDialog("regression_table.html", "HTML Table (*.html)", "html");
        state.exportEsttabAsync("html", p);
    }
    ImGui::SameLine();
    if (ImGui::Button("Export MD") && !sess.stored_specs.empty()) {
        const std::string p = saveNativeFileDialog("regression_table.md", "Markdown Table (*.md)", "md");
        state.exportEsttabAsync("markdown", p);
    }

    if (!sess.stored_specs.empty()) {
        const std::string ascii = quant::formatEsttabAscii(sess.stored_specs, sess.stored_titles);
        ImGui::Spacing();
        if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
        ImGui::BeginChild("##EsttabBox", ImVec2(-1.0f, dp(220.0f)), true, ImGuiWindowFlags_HorizontalScrollbar);
        ImGui::TextUnformatted(ascii.c_str());
        ImGui::EndChild();
        if (appFonts().mono_regular) ImGui::PopFont();
    }
}

void drawCausalTab(AppState& state) {
    const auto& did = state.econ.session.last_did;
    const auto& rdd = state.econ.session.last_rdd;
    const auto& psm = state.econ.session.last_psm;

    if (!did.ok && !rdd.ok && !psm.ok) {
        ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextSecondary);
        ImGui::TextWrapped("Click 'Run Causal Inference Suite' in the right panel to estimate Difference-in-Differences Event Study, Sharp RDD, and Propensity Score IPW/Matching.");
        ImGui::PopStyleColor();
        ImGui::Spacing();
        if (ImGui::Button("Run Causal Suite Now", ImVec2(dp(200.0f), dp(30.0f)))) {
            state.runEconometricsCausalAsync();
        }
        return;
    }

    // Top: Event Study Plot
    if (did.ok && !did.event_study.empty()) {
        std::string hint = "ATT = " + fmtVal(did.att_estimate, 4) + " (p=" + fmtVal(did.att_pvalue, 4) + ")";
        if (std::isfinite(did.pretrend_f_stat)) {
            hint += "  |  Pre-Trend F=" + fmtVal(did.pretrend_f_stat, 2) + " (p=" + fmtVal(did.pretrend_p_value, 3) + ")";
        }
        drawSectionHeader("Difference-in-Differences Event Study (Leads & Lags, 95% CI)", hint.c_str());

        std::vector<double> rx, est, lo, hi, err_lo, err_hi;
        for (const auto& pt : did.event_study) {
            rx.push_back(static_cast<double>(pt.rel_time));
            est.push_back(pt.estimate);
            lo.push_back(pt.ci_lo95);
            hi.push_back(pt.ci_hi95);
            err_lo.push_back(std::max(0.0, pt.estimate - pt.ci_lo95));
            err_hi.push_back(std::max(0.0, pt.ci_hi95 - pt.estimate));
        }

        if (beginInteractivePlot("##DidEventStudyPlot", ImVec2(-1.0f, dp(245.0f)))) {
            ImPlot::SetupAxes("Event Time (Relative to Treatment)", "Dynamic Treatment Effect");
            double zero_y = 0.0;
            ImPlotSpec hline_spec;
            hline_spec.LineColor = ThemePalette::TextMuted;
            hline_spec.LineWeight = 1.0f;
            hline_spec.Flags = ImPlotInfLinesFlags_Horizontal;
            ImPlot::PlotInfLines("##ZeroRef", &zero_y, 1, hline_spec);

            double origin_x = -0.5;
            ImPlotSpec vline_spec;
            vline_spec.LineColor = ThemePalette::CoralRose;
            vline_spec.LineWeight = 1.2f;
            ImPlot::PlotInfLines("##TreatStart", &origin_x, 1, vline_spec);

            ImPlotSpec err_spec;
            err_spec.LineColor = ThemePalette::Cobalt;
            err_spec.LineWeight = 1.5f;
            err_spec.Size = 6.0f;
            ImPlot::PlotErrorBars("95% CI", rx.data(), est.data(), err_lo.data(), err_hi.data(), static_cast<int>(rx.size()), err_spec);

            ImPlotSpec line_spec;
            line_spec.LineColor = ThemePalette::Amber;
            line_spec.LineWeight = 2.0f;
            line_spec.Marker = ImPlotMarker_Circle;
            line_spec.MarkerSize = 4.5f;
            line_spec.MarkerFillColor = ThemePalette::Amber;
            line_spec.MarkerLineColor = ThemePalette::Amber;
            ImPlot::PlotLine("Event-Study Beta", rx.data(), est.data(), static_cast<int>(rx.size()), line_spec);

            drawPlotHoverDots(rx.data(), rx.size(), {
                {"Beta", est.data(), est.size(), ThemePalette::Amber, "", "", 4},
                {"CI Hi 95%", hi.data(), hi.size(), ThemePalette::Cobalt, "", "", 4},
                {"CI Lo 95%", lo.data(), lo.size(), ThemePalette::Cobalt, "", "", 4}
            }, false, "t = ", "", 0);
            ImPlot::EndPlot();
        }
    }

    ImGui::Spacing();
    const float avail_w = ImGui::GetContentRegionAvail().x;
    const float left_w = avail_w * 0.58f;
    const float right_w = std::max(dp(200.0f), avail_w - left_w - dp(10.0f));

    // Bottom Left: Sharp RDD Local Linear Discontinuity Plot
    ImGui::BeginChild("##RddCard", ImVec2(left_w, dp(250.0f)), true);
    if (rdd.ok) {
        drawSectionHeader("Sharp RDD (Local Linear Triangular Kernel)",
                          ("Jump tau = " + fmtVal(rdd.tau_estimate, 4) + " (p=" + fmtVal(rdd.p_value, 4) + ")").c_str());
        if (beginInteractivePlot("##SharpRddPlot", ImVec2(-1.0f, dp(195.0f)))) {
            ImPlot::SetupAxes("Running Variable", "Outcome Y");
            double c_x = rdd.cutoff;
            ImPlotSpec cut_spec;
            cut_spec.LineColor = ThemePalette::CoralRose;
            cut_spec.LineWeight = 1.5f;
            ImPlot::PlotInfLines("Cutoff", &c_x, 1, cut_spec);

            if (!rdd.bin_x.empty()) {
                ImPlotSpec sc_spec;
                sc_spec.Marker = ImPlotMarker_Circle;
                sc_spec.MarkerSize = 4.0f;
                sc_spec.MarkerFillColor = ThemePalette::TextSecondary;
                sc_spec.MarkerLineColor = ThemePalette::TextSecondary;
                ImPlot::PlotScatter("Binned Means", rdd.bin_x.data(), rdd.bin_y.data(), static_cast<int>(rdd.bin_x.size()), sc_spec);
            }
            if (!rdd.left_x.empty()) {
                ImPlotSpec l_spec;
                l_spec.LineColor = ThemePalette::Cobalt;
                l_spec.LineWeight = 2.2f;
                ImPlot::PlotLine("Left Fit", rdd.left_x.data(), rdd.left_y.data(), static_cast<int>(rdd.left_x.size()), l_spec);
            }
            if (!rdd.right_x.empty()) {
                ImPlotSpec r_spec;
                r_spec.LineColor = ThemePalette::MintTeal;
                r_spec.LineWeight = 2.2f;
                ImPlot::PlotLine("Right Fit", rdd.right_x.data(), rdd.right_y.data(), static_cast<int>(rdd.right_x.size()), r_spec);
            }

            std::vector<HoverSeries> hs;
            if (!rdd.left_x.empty()) hs.push_back({"Left Fit", rdd.left_y.data(), rdd.left_y.size(), ThemePalette::Cobalt, "", "", 4, rdd.left_x.data()});
            if (!rdd.right_x.empty()) hs.push_back({"Right Fit", rdd.right_y.data(), rdd.right_y.size(), ThemePalette::MintTeal, "", "", 4, rdd.right_x.data()});
            if (!rdd.bin_x.empty()) hs.push_back({"Bin Mean", rdd.bin_y.data(), rdd.bin_y.size(), ThemePalette::TextSecondary, "", "", 4, rdd.bin_x.data()});
            drawPlotHoverDots(nullptr, 0, hs, false, "Score = ", "", 2);
            ImPlot::EndPlot();
        }
    } else {
        ImGui::TextUnformatted("Sharp RDD not available for current column selection.");
    }
    ImGui::EndChild();

    ImGui::SameLine(0.0f, dp(10.0f));

    // Bottom Right: Causal Summary Card (DiD + RDD + PSM/IPW)
    ImGui::BeginChild("##CausalSummaryCard", ImVec2(right_w, dp(250.0f)), true, ImGuiWindowFlags_HorizontalScrollbar);
    drawSectionHeader("Causal Estimators Summary");
    if (ImGui::BeginTable("##CausalTbl", 2, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("Estimator", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Estimate (SE)", ImGuiTableColumnFlags_WidthFixed, dp(145.0f));
        auto row = [](const char* k, const std::string& v, const ImVec4& col) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextUnformatted(k);
            ImGui::TableSetColumnIndex(1);
            if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
            ImGui::PushStyleColor(ImGuiCol_Text, col);
            ImGui::TextUnformatted(v.c_str());
            ImGui::PopStyleColor();
            if (appFonts().mono_regular) ImGui::PopFont();
        };
        if (did.ok) {
            row("DiD 2x2 ATT", fmtVal(did.att_estimate, 4) + sigStars(did.att_pvalue) + " (" + fmtVal(did.att_se, 3) + ")", ThemePalette::Amber);
            if (std::isfinite(did.pretrend_p_value)) {
                row("Pre-Trend F p-val", fmtVal(did.pretrend_p_value, 4),
                    did.pretrend_p_value > 0.05 ? ThemePalette::MintTeal : ThemePalette::CoralRose);
            }
        }
        if (rdd.ok) {
            row("Sharp RDD Jump (tau)", fmtVal(rdd.tau_estimate, 4) + sigStars(rdd.p_value) + " (" + fmtVal(rdd.std_error, 3) + ")", ThemePalette::MintTeal);
            row("RDD Bandwidth / N", fmtVal(rdd.bandwidth, 2) + " (" + std::to_string(rdd.n_left) + "/" + std::to_string(rdd.n_right) + ")", ThemePalette::TextSecondary);
        }
        if (psm.ok) {
            row("IPW ATE (Hajek)", fmtVal(psm.ate_ipw, 4) + sigStars(psm.ate_ipw_p) + " (" + fmtVal(psm.ate_ipw_se, 3) + ")", ThemePalette::Cobalt);
            row("IPW ATT", fmtVal(psm.att_ipw, 4), ThemePalette::Cobalt);
            row("1:1 NN Match ATT", fmtVal(psm.att_nn_match, 4) + " (" + fmtVal(psm.att_nn_se, 3) + ")", ThemePalette::Violet);
            row("PS Overlap (Tr/Ctrl)", fmtVal(psm.mean_ps_treated, 3) + " / " + fmtVal(psm.mean_ps_control, 3), ThemePalette::TextSecondary);
        }
        ImGui::EndTable();
    }
    ImGui::EndChild();
}

void drawMacroTab(AppState& state) {
    const auto& vr = state.econ.session.last_var;
    const auto& joh = state.econ.session.last_johansen;
    const auto& lp = state.econ.session.last_lp;
    const auto& dcc = state.econ.session.last_dcc;

    if (!vr.ok && !lp.ok && !dcc.ok) {
        ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextSecondary);
        ImGui::TextWrapped("Click 'Run Macro Suite' in the right panel to estimate VAR(p), Cholesky Orthogonalized IRFs with multi-core bootstrap bands, FEVD, Johansen Cointegration, Jorda Local Projections, and Engle DCC-GARCH.");
        ImGui::PopStyleColor();
        ImGui::Spacing();
        if (ImGui::Button("Run Macro Suite Now", ImVec2(dp(200.0f), dp(30.0f)))) {
            state.runEconometricsMacroAsync();
        }
        return;
    }

    const float avail_w = ImGui::GetContentRegionAvail().x;
    const float half_w = (avail_w - dp(10.0f)) * 0.5f;

    // Row 1 Left: VAR Orthogonalized IRF + 90% Bootstrap CI
    ImGui::BeginChild("##VarIrfCard", ImVec2(half_w, dp(255.0f)), true);
    if (vr.ok) {
        const int K = static_cast<int>(vr.var_names.size());
        auto findVarIdx = [&](int macro_idx, int fallback) -> int {
            if (macro_idx >= 0 && macro_idx < static_cast<int>(state.econ.macro_cols.size())) {
                const std::string& target = state.econ.macro_cols[static_cast<size_t>(macro_idx)];
                for (int i = 0; i < K; ++i) {
                    if (vr.var_names[static_cast<size_t>(i)] == target) return i;
                }
            }
            return std::clamp(fallback, 0, K - 1);
        };
        const int plot_shock = findVarIdx(state.econ.irf_shock_idx, 0);
        const int plot_resp = findVarIdx(state.econ.irf_response_idx, (K > 1) ? 1 : 0);
        const auto* irf = vr.findIrf(plot_shock, plot_resp);

        std::string title = "VAR(" + std::to_string(vr.lags) + ") IRF: " +
                            vr.var_names[static_cast<size_t>(plot_shock)] + " -> " +
                            vr.var_names[static_cast<size_t>(plot_resp)];
        drawSectionHeader(title.c_str(), vr.is_stable ? "Stable" : "Unstable");

        if (irf && !irf->point.empty()) {
            std::vector<double> hx(irf->point.size());
            double y_min = 0.0;
            double y_max = 0.0;
            for (size_t i = 0; i < hx.size(); ++i) {
                hx[i] = static_cast<double>(i);
                if (std::isfinite(irf->point[i])) {
                    y_min = std::min(y_min, irf->point[i]);
                    y_max = std::max(y_max, irf->point[i]);
                }
                if (i < irf->lo90.size() && std::isfinite(irf->lo90[i])) y_min = std::min(y_min, irf->lo90[i]);
                if (i < irf->hi90.size() && std::isfinite(irf->hi90[i])) y_max = std::max(y_max, irf->hi90[i]);
            }
            const double span = y_max - y_min;
            const double pad = (span > 1e-12) ? (span * 0.08) : std::max(std::abs(y_max) * 0.08, 1e-4);

            static uint64_t last_irf_epoch = 0;
            static int last_irf_shock = -1;
            static int last_irf_resp = -1;
            const uint64_t cur_epoch = plotsDataEpoch();
            const bool irf_refit = (last_irf_epoch != cur_epoch) ||
                                   (last_irf_shock != plot_shock) ||
                                   (last_irf_resp != plot_resp);
            if (irf_refit) {
                last_irf_epoch = cur_epoch;
                last_irf_shock = plot_shock;
                last_irf_resp = plot_resp;
                ImPlot::SetNextAxisToFit(ImAxis_X1);
            }

            if (beginInteractivePlot("##VarIrfPlot", ImVec2(-1.0f, dp(195.0f)), 0, false)) {
                ImPlot::SetupAxes("Horizon h", "Response (1 SD Shock)");
                ImPlot::SetupAxisFormat(ImAxis_Y1, formatAxisCompact);
                ImPlot::SetupLegend(ImPlotLocation_NorthEast);
                ImPlot::SetupAxisLimits(ImAxis_Y1, y_min - pad, y_max + pad,
                                        irf_refit ? ImPlotCond_Always : ImPlotCond_Once);
                double zy = 0.0;
                ImPlotSpec z_spec;
                z_spec.LineColor = ThemePalette::TextMuted;
                z_spec.LineWeight = 1.0f;
                z_spec.Flags = ImPlotInfLinesFlags_Horizontal;
                ImPlot::PlotInfLines("##ZeroIrf", &zy, 1, z_spec);

                ImPlotSpec sh_spec;
                sh_spec.FillColor = ThemePalette::Cobalt;
                sh_spec.FillAlpha = 0.22f;
                ImPlot::PlotShaded("90% Boot CI", hx.data(), irf->lo90.data(), irf->hi90.data(), static_cast<int>(hx.size()), sh_spec);

                ImPlotSpec irf_spec;
                irf_spec.LineColor = ThemePalette::Amber;
                irf_spec.LineWeight = 2.2f;
                ImPlot::PlotLine("IRF", hx.data(), irf->point.data(), static_cast<int>(hx.size()), irf_spec);

                drawPlotHoverDots(hx.data(), hx.size(), {
                    {"IRF", irf->point.data(), irf->point.size(), ThemePalette::Amber, "", "", 4},
                    {"90% Hi", irf->hi90.data(), irf->hi90.size(), ThemePalette::Cobalt, "", "", 4},
                    {"90% Lo", irf->lo90.data(), irf->lo90.size(), ThemePalette::Cobalt, "", "", 4}
                }, false, "h = ", "", 0);
                ImPlot::EndPlot();
            }
        }
    } else {
        ImGui::TextUnformatted("VAR not available.");
    }
    ImGui::EndChild();

    ImGui::SameLine(0.0f, dp(10.0f));

    // Row 1 Right: Jorda Local Projections (HAC)
    ImGui::BeginChild("##LpCard", ImVec2(half_w, dp(255.0f)), true);
    if (lp.ok && !lp.horizons.empty()) {
        drawSectionHeader(("Jorda Local Projections: " + lp.shock_var + " -> " + lp.response_var).c_str(),
                          lp.one_sd_shock ? "1 SD Shock | HAC" : "Unit Shock | HAC");

        // Inline 1 SD Shock / Unit Shock toggle
        auto drawScalePill = [&](const char* lbl, bool target_one_sd) {
            const bool active = (state.econ.lp_one_sd_shock == target_one_sd);
            if (active) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.157f, 0.255f, 0.431f, 1.00f));
                ImGui::PushStyleColor(ImGuiCol_Border, ThemePalette::Cobalt);
                ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextPrimary);
            } else {
                ImGui::PushStyleColor(ImGuiCol_Button, ThemePalette::CanvasBg);
                ImGui::PushStyleColor(ImGuiCol_Border, ThemePalette::Hairline);
                ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextSecondary);
            }
            if (ImGui::SmallButton(lbl) && !active) {
                state.econ.lp_one_sd_shock = target_one_sd;
                state.runEconometricsMacroAsync();
            }
            ImGui::PopStyleColor(3);
        };
        drawScalePill("1 SD Shock##LpBtn", true);
        ImGui::SameLine(0.0f, dp(4.0f));
        drawScalePill("Unit Shock##LpBtn", false);

        double lp_ymin = 0.0;
        double lp_ymax = 0.0;
        for (size_t i = 0; i < lp.horizons.size(); ++i) {
            if (i < lp.beta.size() && std::isfinite(lp.beta[i])) {
                lp_ymin = std::min(lp_ymin, lp.beta[i]);
                lp_ymax = std::max(lp_ymax, lp.beta[i]);
            }
            if (i < lp.lo95.size() && std::isfinite(lp.lo95[i])) lp_ymin = std::min(lp_ymin, lp.lo95[i]);
            if (i < lp.hi95.size() && std::isfinite(lp.hi95[i])) lp_ymax = std::max(lp_ymax, lp.hi95[i]);
            if (i < lp.lo90.size() && std::isfinite(lp.lo90[i])) lp_ymin = std::min(lp_ymin, lp.lo90[i]);
            if (i < lp.hi90.size() && std::isfinite(lp.hi90[i])) lp_ymax = std::max(lp_ymax, lp.hi90[i]);
        }
        const double lp_span = lp_ymax - lp_ymin;
        const double lp_pad = (lp_span > 1e-12) ? (lp_span * 0.08) : std::max(std::abs(lp_ymax) * 0.08, 1e-4);

        static uint64_t last_lp_epoch = 0;
        static bool last_lp_one_sd = true;
        static std::string last_lp_pair;
        const std::string cur_lp_pair = lp.shock_var + "->" + lp.response_var;
        const uint64_t cur_epoch = plotsDataEpoch();
        const bool lp_refit = (last_lp_epoch != cur_epoch) ||
                              (last_lp_one_sd != lp.one_sd_shock) ||
                              (last_lp_pair != cur_lp_pair);
        if (lp_refit) {
            last_lp_epoch = cur_epoch;
            last_lp_one_sd = lp.one_sd_shock;
            last_lp_pair = cur_lp_pair;
            ImPlot::SetNextAxisToFit(ImAxis_X1);
        }

        if (beginInteractivePlot("##LpPlot", ImVec2(-1.0f, dp(172.0f)), 0, false)) {
            ImPlot::SetupAxes("Horizon h", lp.one_sd_shock ? "LP Response (1 SD Shock)" : "LP Beta(h) (Unit Shock)");
            ImPlot::SetupAxisFormat(ImAxis_Y1, formatAxisCompact);
            ImPlot::SetupLegend(ImPlotLocation_NorthEast);
            ImPlot::SetupAxisLimits(ImAxis_Y1, lp_ymin - lp_pad, lp_ymax + lp_pad,
                                    lp_refit ? ImPlotCond_Always : ImPlotCond_Once);
            double zy = 0.0;
            ImPlotSpec z_spec;
            z_spec.LineColor = ThemePalette::TextMuted;
            z_spec.LineWeight = 1.0f;
            z_spec.Flags = ImPlotInfLinesFlags_Horizontal;
            ImPlot::PlotInfLines("##ZeroLp", &zy, 1, z_spec);

            const int n_lp = static_cast<int>(lp.horizons.size());
            ImPlotSpec s95;
            s95.FillColor = ThemePalette::Violet;
            s95.FillAlpha = 0.22f;
            ImPlot::PlotShaded("95% HAC CI", lp.horizons.data(), lp.lo95.data(), lp.hi95.data(), n_lp, s95);

            ImPlotSpec s90;
            s90.FillColor = ThemePalette::Violet;
            s90.FillAlpha = 0.36f;
            ImPlot::PlotShaded("90% HAC CI", lp.horizons.data(), lp.lo90.data(), lp.hi90.data(), n_lp, s90);

            ImPlotSpec lp_spec;
            lp_spec.LineColor = ThemePalette::MintTeal;
            lp_spec.LineWeight = 2.2f;
            ImPlot::PlotLine("LP Response", lp.horizons.data(), lp.beta.data(), n_lp, lp_spec);

            drawPlotHoverDots(lp.horizons.data(), lp.horizons.size(), {
                {lp.one_sd_shock ? "LP Resp" : "LP Beta", lp.beta.data(), lp.beta.size(), ThemePalette::MintTeal, "", "", 4},
                {"95% Hi", lp.hi95.data(), lp.hi95.size(), ThemePalette::Violet, "", "", 4},
                {"95% Lo", lp.lo95.data(), lp.lo95.size(), ThemePalette::Violet, "", "", 4}
            }, false, "h = ", "", 0);
            ImPlot::EndPlot();
        }
    } else {
        ImGui::TextUnformatted("Local Projections not available.");
    }
    ImGui::EndChild();

    ImGui::Spacing();

    // Row 2 Left: DCC-GARCH Dynamic Correlation
    ImGui::BeginChild("##DccCard", ImVec2(half_w, dp(268.0f)), true);
    if (dcc.ok && !dcc.dynamic_corr.empty()) {
        std::string hint = "a=" + fmtVal(dcc.dcc_a, 3) + "  b=" + fmtVal(dcc.dcc_b, 3) + "  rho_bar=" + fmtVal(dcc.unconditional_corr, 3);
        drawSectionHeader(("Engle DCC-GARCH(1,1): " + dcc.asset_a + " / " + dcc.asset_b).c_str(), hint.c_str());
        std::vector<double> tx(dcc.dynamic_corr.size());
        for (size_t i = 0; i < tx.size(); ++i) tx[i] = static_cast<double>(i);

        if (beginInteractivePlot("##DccPlot", ImVec2(-1.0f, dp(210.0f)))) {
            ImPlot::SetupAxes("Observation", "Dynamic Correlation");
            double unc = dcc.unconditional_corr;
            ImPlotSpec u_spec;
            u_spec.LineColor = ThemePalette::TextMuted;
            u_spec.LineWeight = 1.0f;
            u_spec.Flags = ImPlotInfLinesFlags_Horizontal;
            ImPlot::PlotInfLines("Uncond. Corr", &unc, 1, u_spec);

            ImPlotSpec d_spec;
            d_spec.LineColor = ThemePalette::Cobalt;
            d_spec.LineWeight = 2.0f;
            ImPlot::PlotLine("DCC rho_t", tx.data(), dcc.dynamic_corr.data(), static_cast<int>(tx.size()), d_spec);

            drawPlotHoverDots(tx.data(), tx.size(), {
                {"DCC Corr", dcc.dynamic_corr.data(), dcc.dynamic_corr.size(), ThemePalette::Cobalt, "", "", 4}
            }, false, "t = ", "", 0);
            ImPlot::EndPlot();
        }
    } else {
        ImGui::TextUnformatted("DCC-GARCH requires >= 35 aligned finite observations.");
    }
    ImGui::EndChild();

    ImGui::SameLine(0.0f, dp(10.0f));

    // Row 2 Right: Johansen Cointegration & VAR FEVD Table
    ImGui::BeginChild("##JohansenFevdCard", ImVec2(half_w, dp(268.0f)), true);
    drawSectionHeader("Johansen Cointegration Test (Case 3, 5% Crit)",
                      joh.ok ? ("Rank: Trace=" + std::to_string(joh.estimated_rank_trace) +
                                ", MaxEig=" + std::to_string(joh.estimated_rank_maxeig)).c_str() : "");
    const ImGuiTableFlags macro_tbl_flags = ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg |
                                            ImGuiTableFlags_ScrollX | ImGuiTableFlags_ScrollY |
                                            ImGuiTableFlags_SizingFixedFit;
    if (joh.ok) {
        const float joh_h = std::min(dp(118.0f), dp(36.0f) + static_cast<float>(joh.rows.size()) * dp(22.0f));
        if (ImGui::BeginTable("##JohTbl", 5, macro_tbl_flags, ImVec2(-1.0f, joh_h))) {
            ImGui::TableSetupScrollFreeze(1, 1);
            ImGui::TableSetupColumn("H0 Rank", ImGuiTableColumnFlags_WidthFixed, dp(64.0f));
            ImGui::TableSetupColumn("Eigval", ImGuiTableColumnFlags_WidthFixed, dp(68.0f));
            ImGui::TableSetupColumn("Trace (5%)", ImGuiTableColumnFlags_WidthFixed, dp(112.0f));
            ImGui::TableSetupColumn("MaxEig (5%)", ImGuiTableColumnFlags_WidthFixed, dp(112.0f));
            ImGui::TableSetupColumn("Decision", ImGuiTableColumnFlags_WidthFixed, dp(112.0f));
            ImGui::TableHeadersRow();
            for (const auto& r : joh.rows) {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0); ImGui::Text("r <= %d", r.rank_r);
                ImGui::TableSetColumnIndex(1); ImGui::Text("%s", fmtVal(r.eigenvalue, 4).c_str());
                ImGui::TableSetColumnIndex(2); ImGui::Text("%.2f (%.2f)", r.trace_stat, r.trace_crit_5pct);
                ImGui::TableSetColumnIndex(3); ImGui::Text("%.2f (%.2f)", r.max_eig_stat, r.max_eig_crit_5pct);
                ImGui::TableSetColumnIndex(4);
                ImGui::PushStyleColor(ImGuiCol_Text, r.trace_reject ? ThemePalette::MintTeal : ThemePalette::TextMuted);
                ImGui::TextUnformatted(r.trace_reject ? "Reject H0*" : "Fail to reject");
                ImGui::PopStyleColor();
            }
            ImGui::EndTable();
        }
    }

    if (vr.ok && !vr.fevd.empty()) {
        ImGui::Spacing();
        const int h_end = static_cast<int>(vr.fevd.size()) - 1;
        drawSectionHeader(("VAR FEVD Variance Shares at Horizon h=" + std::to_string(h_end)).c_str());
        const Eigen::MatrixXd& F = vr.fevd.back();
        const int K = static_cast<int>(vr.var_names.size());
        const float fevd_h = std::min(dp(112.0f), dp(36.0f) + static_cast<float>(K) * dp(22.0f));
        if (ImGui::BeginTable("##FevdTbl", K + 1, macro_tbl_flags, ImVec2(-1.0f, fevd_h))) {
            ImGui::TableSetupScrollFreeze(1, 1);
            float first_w = ImGui::CalcTextSize("Response \\ Shock").x + dp(18.0f);
            for (int r = 0; r < K; ++r) {
                first_w = std::max(first_w, ImGui::CalcTextSize(vr.var_names[static_cast<size_t>(r)].c_str()).x + dp(18.0f));
            }
            ImGui::TableSetupColumn("Response \\ Shock", ImGuiTableColumnFlags_WidthFixed, first_w);
            for (int s = 0; s < K; ++s) {
                const float col_w = std::max(dp(76.0f), ImGui::CalcTextSize(vr.var_names[static_cast<size_t>(s)].c_str()).x + dp(18.0f));
                ImGui::TableSetupColumn(vr.var_names[static_cast<size_t>(s)].c_str(), ImGuiTableColumnFlags_WidthFixed, col_w);
            }
            ImGui::TableHeadersRow();
            for (int r = 0; r < K; ++r) {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted(vr.var_names[static_cast<size_t>(r)].c_str());
                for (int s = 0; s < K; ++s) {
                    ImGui::TableSetColumnIndex(s + 1);
                    ImGui::Text("%.1f%%", F(r, s) * 100.0);
                }
            }
            ImGui::EndTable();
        }
    }
    ImGui::EndChild();
}

void drawSurvivalQuantileTab(AppState& state) {
    const auto& surv = state.econ.session.last_survival;
    const auto& qprof = state.econ.qreg_profile;

    if (!surv.ok && qprof.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::TextSecondary);
        ImGui::TextWrapped("Click 'Run Survival & Quantile Suite' in the right panel to compute Kaplan-Meier survival curves, Cox Proportional Hazards (Breslow MLE), and the Quantile Regression coefficient profile across tau in [0.1, 0.9].");
        ImGui::PopStyleColor();
        ImGui::Spacing();
        if (ImGui::Button("Run Survival & Quantile Now", ImVec2(dp(230.0f), dp(30.0f)))) {
            state.runEconometricsSurvivalQuantileAsync();
        }
        return;
    }

    const float avail_w = ImGui::GetContentRegionAvail().x;
    const float half_w = (avail_w - dp(10.0f)) * 0.5f;

    // Left: Kaplan-Meier Survival Curve + Greenwood 95% CI
    ImGui::BeginChild("##KmCard", ImVec2(half_w, dp(260.0f)), true);
    if (surv.ok && !surv.km_curve.empty()) {
        std::string hint = std::isfinite(surv.median_survival_time)
                               ? ("Median Survival = " + fmtVal(surv.median_survival_time, 1))
                               : "Median not reached";
        drawSectionHeader("Kaplan-Meier Survival Curve (Greenwood 95% CI)", hint.c_str());
        std::vector<double> tx, sy, lo, hi;
        for (const auto& pt : surv.km_curve) {
            tx.push_back(pt.time);
            sy.push_back(pt.survival * 100.0);
            lo.push_back(pt.ci_lo95 * 100.0);
            hi.push_back(pt.ci_hi95 * 100.0);
        }
        if (beginInteractivePlot("##KmPlot", ImVec2(-1.0f, dp(200.0f)))) {
            ImPlot::SetupAxes("Time / Duration", "Survival Probability (%)");
            ImPlotSpec km_sh;
            km_sh.FillColor = ThemePalette::MintTeal;
            km_sh.FillAlpha = 0.18f;
            ImPlot::PlotShaded("95% CI", tx.data(), lo.data(), hi.data(), static_cast<int>(tx.size()), km_sh);

            ImPlotSpec km_ln;
            km_ln.LineColor = ThemePalette::MintTeal;
            km_ln.LineWeight = 2.2f;
            ImPlot::PlotStairs("S(t)", tx.data(), sy.data(), static_cast<int>(tx.size()), km_ln);

            drawPlotHoverDots(tx.data(), tx.size(), {
                {"S(t)", sy.data(), sy.size(), ThemePalette::MintTeal, "", "%", 2},
                {"CI Hi", hi.data(), hi.size(), ThemePalette::Cobalt, "", "%", 2},
                {"CI Lo", lo.data(), lo.size(), ThemePalette::Cobalt, "", "%", 2}
            }, false, "t = ", "", 1);
            ImPlot::EndPlot();
        }
    } else {
        ImGui::TextUnformatted("Select Duration and Event columns to compute Kaplan-Meier & Cox PH.");
    }
    ImGui::EndChild();

    ImGui::SameLine(0.0f, dp(10.0f));

    // Right: Quantile Regression Profile across tau in [0.1, ..., 0.9]
    ImGui::BeginChild("##QregProfileCard", ImVec2(half_w, dp(260.0f)), true);
    if (!qprof.empty()) {
        drawSectionHeader(("Quantile Regression Profile: " + state.econ.qreg_profile_var).c_str(), "tau in [0.1, 0.9]");
        std::vector<double> taus, est, lo, hi;
        for (const auto& pt : qprof) {
            taus.push_back(pt.tau);
            est.push_back(pt.estimate);
            lo.push_back(pt.ci_lo95);
            hi.push_back(pt.ci_hi95);
        }
        if (beginInteractivePlot("##QregPlot", ImVec2(-1.0f, dp(200.0f)))) {
            ImPlot::SetupAxes("Quantile (tau)", "Slope Beta(tau)");
            ImPlotSpec q_sh;
            q_sh.FillColor = ThemePalette::Amber;
            q_sh.FillAlpha = 0.18f;
            ImPlot::PlotShaded("95% Powell CI", taus.data(), lo.data(), hi.data(), static_cast<int>(taus.size()), q_sh);

            ImPlotSpec q_ln;
            q_ln.LineColor = ThemePalette::Amber;
            q_ln.LineWeight = 2.2f;
            q_ln.Marker = ImPlotMarker_Circle;
            q_ln.MarkerSize = 4.0f;
            q_ln.MarkerFillColor = ThemePalette::Amber;
            q_ln.MarkerLineColor = ThemePalette::Amber;
            ImPlot::PlotLine("qreg Beta(tau)", taus.data(), est.data(), static_cast<int>(taus.size()), q_ln);

            drawPlotHoverDots(taus.data(), taus.size(), {
                {"Beta(tau)", est.data(), est.size(), ThemePalette::Amber, "", "", 4},
                {"95% Hi", hi.data(), hi.size(), ThemePalette::Cobalt, "", "", 4},
                {"95% Lo", lo.data(), lo.size(), ThemePalette::Cobalt, "", "", 4}
            }, false, "tau = ", "", 2);
            ImPlot::EndPlot();
        }
    } else {
        ImGui::TextUnformatted("Quantile profile not computed yet.");
    }
    ImGui::EndChild();

    ImGui::Spacing();
    if (surv.ok && surv.cox_ph.ok) {
        drawSectionHeader("Cox Proportional Hazards Regression (Breslow Ties, Exact Analytic Hessian)",
                          ("Harrell C-Index = " + fmtVal(surv.cox_ph.c_index, 4)).c_str());
        drawRegressionCoefTable(surv.cox_ph, "##CoxPhTable");
    }
}

void drawConsoleScriptTab(AppState& state) {
    drawSectionHeader("Interactive Econometrics Command Console", "Stata-compatible syntax");

    // Quick command templates
    static const char* kQuickCmds[] = {
        "help",
        "describe",
        "summarize",
        "esttab ascii"
    };
    for (int i = 0; i < 4; ++i) {
        if (i > 0) ImGui::SameLine();
        if (ImGui::SmallButton(kQuickCmds[i])) {
            state.executeEconometricsCommand(kQuickCmds[i]);
        }
    }

    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - dp(95.0f));
    const bool enter = ImGui::InputTextWithHint(
        "##CmdInput",
        "e.g. xtreg ROA RD_Intensity Leverage, fe entity(Firm) time(Year)",
        state.econ.command_input,
        sizeof(state.econ.command_input),
        ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    if ((ImGui::Button("Run Cmd", ImVec2(dp(85.0f), 0.0f)) || enter) && state.econ.command_input[0] != '\0') {
        const std::string cmd(state.econ.command_input);
        state.econ.command_input[0] = '\0';
        state.executeEconometricsCommand(cmd);
    }

    ImGui::Spacing();
    const float avail_h = std::max(dp(260.0f), ImGui::GetContentRegionAvail().y);
    const float out_h = avail_h * 0.56f;
    const float script_h = std::max(dp(110.0f), avail_h - out_h - dp(48.0f));

    if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
    ImGui::BeginChild("##ConsoleOut", ImVec2(-1.0f, out_h), true, ImGuiWindowFlags_HorizontalScrollbar);
    ImGui::TextUnformatted(state.econ.console_output.c_str());
    if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 20.0f) {
        ImGui::SetScrollHereY(1.0f);
    }
    ImGui::EndChild();
    if (appFonts().mono_regular) ImGui::PopFont();

    ImGui::Spacing();
    drawSectionHeader("Reproducible Script Editor (.fk)", "GUI actions auto-record here; also runnable via --run CLI");
    if (ImGui::SmallButton("Run Script")) {
        state.runEconometricsScript(state.econ.script_editor);
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Load Recorded Session")) {
        std::ostringstream oss;
        oss << "# Recorded Fiskal's Analysis Tool Session\n";
        for (const auto& h : state.econ.session.script_history) oss << h << "\n";
        std::snprintf(state.econ.script_editor, sizeof(state.econ.script_editor), "%s", oss.str().c_str());
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Save .fk")) {
        const std::string p = saveNativeFileDialog("analysis.fk", "Fiskal Script (*.fk)", "fk");
        if (!p.empty()) {
            std::ofstream out(p, std::ios::binary | std::ios::trunc);
            if (out) {
                out << state.econ.script_editor;
                state.setToast("Saved script to " + p, false);
            }
        }
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Clear Output")) {
        state.econ.console_output.clear();
    }

    if (appFonts().mono_regular) ImGui::PushFont(appFonts().mono_regular);
    ImGui::InputTextMultiline("##FkScriptEditor",
                              state.econ.script_editor,
                              sizeof(state.econ.script_editor),
                              ImVec2(-1.0f, script_h),
                              ImGuiInputTextFlags_AllowTabInput);
    if (appFonts().mono_regular) ImGui::PopFont();
}

} // namespace

void drawEconometricsCenterWorkspace(AppState& state, float x, float y, float w, float h) {
    if (state.econ.synced_working_gen != state.working_table_gen) {
        state.syncEconometricsFromWorkbook();
    }

    ImGui::SetNextWindowPos(ImVec2(x, y));
    ImGui::SetNextWindowSize(ImVec2(w, h));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ThemePalette::CanvasBg);
    ImGui::PushStyleColor(ImGuiCol_Border, ThemePalette::Hairline);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(12.0f), dp(10.0f)));

    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                                   ImGuiWindowFlags_NoSavedSettings;

    if (ImGui::Begin("##EconometricsCenter", nullptr, flags)) {
        // 5-Card KPI Strip
        const float gap = dp(8.0f);
        const float card_w = std::max(dp(110.0f), (ImGui::GetContentRegionAvail().x - gap * 4.0f) / 5.0f);
        const auto& spec = state.econ.session.last_spec;

        std::string k1_val = spec.ok ? spec.model_title : "Ready";
        std::string k1_sub = spec.ok ? ("Dep: " + spec.dep_var) : "Select model & run";
        std::string k2_val = spec.ok ? std::to_string(spec.n_obs) : std::to_string(state.working_table.rowCount());
        std::string k2_sub = (spec.ok && spec.n_groups > 0) ? (std::to_string(spec.n_groups) + " panel groups") : "Active rows";
        std::string k3_val = "-";
        std::string k3_sub = "Fit metric";
        if (spec.ok) {
            if (std::isfinite(spec.within_r_squared)) {
                k3_val = fmtVal(spec.within_r_squared, 4);
                k3_sub = "Within R2";
            } else if (std::isfinite(spec.r_squared)) {
                k3_val = fmtVal(spec.r_squared, 4);
                k3_sub = "R-Squared";
            } else if (std::isfinite(spec.pseudo_r_squared)) {
                k3_val = fmtVal(spec.pseudo_r_squared, 4);
                k3_sub = "McFadden Pseudo-R2";
            } else if (std::isfinite(spec.c_index)) {
                k3_val = fmtVal(spec.c_index, 4);
                k3_sub = "Harrell C-Index";
            }
        }
        std::string k4_val = spec.ok ? spec.vce_label : quant::vceTypeLabel(state.econ.vce_type);
        std::string k4_sub = spec.ok ? spec.fe_spec : "Variance Estimator";
        std::string k5_val = std::to_string(state.econ.session.stored_specs.size()) + " Specs";
        std::string k5_sub = std::to_string(state.econ.session.script_history.size()) + " recorded cmds";

        drawKpiCard("##EconK1", "ACTIVE ESTIMATOR", k1_val, k1_sub, ThemePalette::Cobalt, card_w);
        ImGui::SameLine(0.0f, gap);
        drawKpiCard("##EconK2", "OBSERVATIONS", k2_val, k2_sub, ThemePalette::MintTeal, card_w);
        ImGui::SameLine(0.0f, gap);
        drawKpiCard("##EconK3", "GOODNESS OF FIT", k3_val, k3_sub, ThemePalette::Amber, card_w);
        ImGui::SameLine(0.0f, gap);
        drawKpiCard("##EconK4", "INFERENCE / VCE", k4_val, k4_sub, ThemePalette::Violet, card_w);
        ImGui::SameLine(0.0f, gap);
        drawKpiCard("##EconK5", "ESTTAB / REPRO", k5_val, k5_sub, ThemePalette::CoralRose, card_w);

        ImGui::Spacing();

        if (ImGui::BeginTabBar("##EconSubTabs")) {
            if (ImGui::BeginTabItem("Panel, IV & GLMs")) {
                state.econ.active_subtab = 0;
                ImGui::Spacing();
                drawPanelRegressionTab(state);
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Causal (DiD / RDD / PSM)")) {
                state.econ.active_subtab = 1;
                ImGui::Spacing();
                drawCausalTab(state);
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Macro (VAR / LP / DCC)")) {
                state.econ.active_subtab = 2;
                ImGui::Spacing();
                drawMacroTab(state);
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Survival & Quantile")) {
                state.econ.active_subtab = 3;
                ImGui::Spacing();
                drawSurvivalQuantileTab(state);
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Console & Script (.fk)")) {
                state.econ.active_subtab = 4;
                ImGui::Spacing();
                drawConsoleScriptTab(state);
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
    }
    ImGui::End();

    ImGui::PopStyleVar(1);
    ImGui::PopStyleColor(2);
}

void drawEconometricsRightPanel(AppState& state, float x, float y, float w, float h) {
    ImGui::SetNextWindowPos(ImVec2(x, y));
    ImGui::SetNextWindowSize(ImVec2(w, h));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ThemePalette::CardBg);
    ImGui::PushStyleColor(ImGuiCol_Border, ThemePalette::Hairline);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(dp(12.0f), dp(10.0f)));

    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                                   ImGuiWindowFlags_NoSavedSettings;

    if (ImGui::Begin("##EconometricsRight", nullptr, flags)) {
        drawSectionHeader("Econometrics Controls");
        if (ImGui::Button("Load Panel & Policy Lab Sample", ImVec2(-1.0f, dp(26.0f)))) {
            state.loadSample(data::SampleDatasetId::PanelEconometricsLab);
        }
        ImGui::Spacing();

        const auto& tbl = state.working_table;
        const int sub = state.econ.active_subtab;

        if (ImGui::CollapsingHeader("Regression, Panel FE/RE, IV & GLMs",
                                    (sub == 0 || sub == 4) ? ImGuiTreeNodeFlags_DefaultOpen : 0)) {
            static const char* kModels[] = {
                "Robust OLS (reg)",
                "Panel Fixed Effects 1-Way (xtreg, fe)",
                "Panel Fixed Effects 2-Way (reghdfe)",
                "Panel Random Effects + Hausman (xtreg, re)",
                "Instrumental Variables 2SLS (ivregress)",
                "Instrumental Variables 2-Step GMM",
                "Binary Logit + AME (logit)",
                "Binary Probit + AME (probit)",
                "Poisson Count GLM (poisson)",
                "Negative Binomial NB2 (negbin)",
                "Quantile Regression (qreg)",
                "Left-Censored Tobit MLE (tobit)"
            };
            drawFieldLabel("Estimator");
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::Combo("##EconModel", &state.econ.model_kind, kModels, 12);

            static const char* kVces[] = {
                "Classical (Homoskedastic)",
                "HC1 (Stata Robust)",
                "HC2 (Leverage Adjusted)",
                "HC3 (Jackknife Robust)",
                "Newey-West HAC",
                "1-Way Clustered (Entity)",
                "2-Way Clustered (CGM)",
                "Driscoll-Kraay Panel HAC"
            };
            int vce_idx = static_cast<int>(state.econ.vce_type);
            drawFieldLabel("VCE (Standard Errors)");
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::Combo("##EconVce", &vce_idx, kVces, 8)) {
                state.econ.vce_type = static_cast<quant::VceType>(vce_idx);
            }

            drawColumnCombo("Dependent Y", state.econ.dep_col, tbl, true);

            if (state.econ.model_kind == 4 || state.econ.model_kind == 5) {
                drawColumnCombo("Endogenous X", state.econ.endog_col, tbl, true);
                drawColumnCombo("Instrument Z", state.econ.instr_col, tbl, true);
            }
            if (state.econ.model_kind == 1 || state.econ.model_kind == 2 || state.econ.model_kind == 3 ||
                state.econ.vce_type == quant::VceType::Cluster1Way || state.econ.vce_type == quant::VceType::Cluster2Way) {
                drawColumnCombo("Entity / Cluster 1", state.econ.entity_col, tbl, false, true);
            }
            if (state.econ.model_kind == 2 || state.econ.vce_type == quant::VceType::Cluster2Way ||
                state.econ.vce_type == quant::VceType::DriscollKraay) {
                drawColumnCombo("Time / Cluster 2", state.econ.time_col, tbl, false, true);
            }
            if (state.econ.model_kind == 10) {
                float tau_f = static_cast<float>(state.econ.quantile_tau);
                drawFieldLabel("Quantile tau");
                ImGui::SetNextItemWidth(-1.0f);
                if (ImGui::SliderFloat("##QregTau", &tau_f, 0.05f, 0.95f, "%.2f")) {
                    state.econ.quantile_tau = tau_f;
                }
            }
            if (state.econ.model_kind == 11) {
                drawFieldLabel("Lower Censor Limit");
                ImGui::SetNextItemWidth(-1.0f);
                ImGui::InputDouble("##TobitLower", &state.econ.tobit_lower, 0.5, 1.0, "%.2f");
            }
            if (state.econ.model_kind == 0) {
                ImGui::Checkbox("Wild Cluster Bootstrap (multi-core)", &state.econ.run_wild_boot);
            }

            ImGui::TextUnformatted("Regressors / Controls (X):");
            ImGui::BeginChild("##RegList", ImVec2(-1.0f, dp(105.0f)), true);
            for (size_t ci = 0; ci < tbl.columns.size(); ++ci) {
                const auto& c = tbl.columns[ci];
                if (c.type != data::ColumnType::Numeric || c.name == state.econ.dep_col) continue;
                ImGui::PushID(static_cast<int>(ci));
                auto it = std::find(state.econ.regressor_cols.begin(), state.econ.regressor_cols.end(), c.name);
                bool checked = (it != state.econ.regressor_cols.end());
                if (ImGui::Checkbox(c.name.c_str(), &checked)) {
                    if (checked && it == state.econ.regressor_cols.end()) state.econ.regressor_cols.push_back(c.name);
                    else if (!checked && it != state.econ.regressor_cols.end()) state.econ.regressor_cols.erase(it);
                }
                ImGui::PopID();
            }
            ImGui::EndChild();

            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_Button, ThemePalette::Cobalt);
            if (ImGui::Button("Run Estimation", ImVec2(-1.0f, dp(30.0f)))) {
                state.runEconometricsModelAsync();
            }
            ImGui::PopStyleColor();
        }

        if (ImGui::CollapsingHeader("Causal Inference (DiD / RDD / PSM)",
                                    sub == 1 ? ImGuiTreeNodeFlags_DefaultOpen : 0)) {
            drawColumnCombo("Outcome Y##Caus", state.econ.dep_col, tbl, true);
            drawColumnCombo("Treated (0/1)", state.econ.did_treated_col, tbl, true, true);
            drawColumnCombo("Post (0/1)", state.econ.did_post_col, tbl, true, true);
            drawColumnCombo("Event Rel-Time", state.econ.did_reltime_col, tbl, true, true);
            drawColumnCombo("RDD Running Var", state.econ.rdd_running_col, tbl, true, true);
            drawFieldLabel("RDD Cutoff c");
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::InputDouble("##RddCutoff", &state.econ.rdd_cutoff, 1.0, 5.0, "%.2f");
            drawFieldLabel("RDD Bandwidth (<0 auto)");
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::InputDouble("##RddBw", &state.econ.rdd_bandwidth, 1.0, 5.0, "%.2f");
            ImGui::PushStyleColor(ImGuiCol_Button, ThemePalette::Amber);
            if (ImGui::Button("Run Causal Inference Suite", ImVec2(-1.0f, dp(28.0f)))) {
                state.runEconometricsCausalAsync();
            }
            ImGui::PopStyleColor();
        }

        if (ImGui::CollapsingHeader("Multivariate Macro (VAR / LP / DCC)",
                                    sub == 2 ? ImGuiTreeNodeFlags_DefaultOpen : 0)) {
            // Remember current dropdown variable names before any checkbox edits so unchecking
            // shifts cleanly without losing still-checked selections.
            auto nameAt = [&](int idx) -> std::string {
                if (idx >= 0 && idx < static_cast<int>(state.econ.macro_cols.size())) {
                    return state.econ.macro_cols[static_cast<size_t>(idx)];
                }
                return {};
            };
            const std::string prev_irf_s = nameAt(state.econ.irf_shock_idx);
            const std::string prev_irf_r = nameAt(state.econ.irf_response_idx);
            const std::string prev_lp_s = nameAt(state.econ.lp_shock_idx);
            const std::string prev_lp_r = nameAt(state.econ.lp_response_idx);

            char hdr_buf[64];
            std::snprintf(hdr_buf, sizeof(hdr_buf), "Endogenous System Series (%zu/6, min 2):", state.econ.macro_cols.size());
            drawFieldLabel(hdr_buf);

            bool macro_selection_changed = false;
            ImGui::BeginChild("##MacroList", ImVec2(-1.0f, dp(115.0f)), true);
            for (size_t ci = 0; ci < tbl.columns.size(); ++ci) {
                const auto& c = tbl.columns[ci];
                if (c.type != data::ColumnType::Numeric) continue;
                ImGui::PushID(static_cast<int>(ci));
                auto it = std::find(state.econ.macro_cols.begin(), state.econ.macro_cols.end(), c.name);
                bool checked = (it != state.econ.macro_cols.end());
                const bool at_max = (!checked && state.econ.macro_cols.size() >= 6);
                if (at_max) ImGui::BeginDisabled();
                if (ImGui::Checkbox(c.name.c_str(), &checked)) {
                    if (checked && it == state.econ.macro_cols.end() && state.econ.macro_cols.size() < 6) {
                        state.econ.macro_cols.push_back(c.name);
                        macro_selection_changed = true;
                    } else if (!checked && it != state.econ.macro_cols.end()) {
                        state.econ.macro_cols.erase(it);
                        macro_selection_changed = true;
                    }
                }
                if (at_max) {
                    ImGui::EndDisabled();
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                        ImGui::SetTooltip("Maximum 6 endogenous series selected; uncheck one to add another.");
                    }
                }
                ImGui::PopID();
            }
            ImGui::EndChild();

            const int K = static_cast<int>(state.econ.macro_cols.size());
            if (macro_selection_changed && K > 0) {
                auto resolveIdx = [&](const std::string& prev_name, int fallback) -> int {
                    for (int i = 0; i < K; ++i) {
                        if (state.econ.macro_cols[static_cast<size_t>(i)] == prev_name) return i;
                    }
                    return std::clamp(fallback, 0, K - 1);
                };
                state.econ.irf_shock_idx = resolveIdx(prev_irf_s, 0);
                state.econ.irf_response_idx = resolveIdx(prev_irf_r, (K > 1 && state.econ.irf_shock_idx == 0) ? 1 : 0);
                state.econ.lp_shock_idx = resolveIdx(prev_lp_s, 0);
                state.econ.lp_response_idx = resolveIdx(prev_lp_r, (K > 1 && state.econ.lp_shock_idx == 0) ? 1 : 0);
            }

            drawFieldLabel("VAR / LP Lags");
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::SliderInt("##VarLags", &state.econ.var_lags, 1, 6);
            drawFieldLabel("IRF / LP Horizon");
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::SliderInt("##VarHorizon", &state.econ.var_horizon, 4, 30);
            drawFieldLabel("IRF Bootstrap Reps");
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::SliderInt("##VarBoot", &state.econ.var_boot_reps, 0, 300);

            drawFieldLabel("LP Shock Scale");
            int lp_scale_idx = state.econ.lp_one_sd_shock ? 0 : 1;
            static const char* kLpScales[] = {"1 SD Shock (Matches VAR IRF)", "Unit Shock (+1.0)"};
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::Combo("##LpScale", &lp_scale_idx, kLpScales, 2)) {
                state.econ.lp_one_sd_shock = (lp_scale_idx == 0);
                if (state.econ.session.last_lp.ok) {
                    state.runEconometricsMacroAsync();
                }
            }

            if (K >= 2) {
                state.econ.irf_shock_idx = std::clamp(state.econ.irf_shock_idx, 0, K - 1);
                state.econ.irf_response_idx = std::clamp(state.econ.irf_response_idx, 0, K - 1);
                state.econ.lp_shock_idx = std::clamp(state.econ.lp_shock_idx, 0, K - 1);
                state.econ.lp_response_idx = std::clamp(state.econ.lp_response_idx, 0, K - 1);

                auto idxCombo = [&](const char* lbl, int& idx) {
                    drawFieldLabel(lbl);
                    const std::string cid = std::string("##MIdx_") + lbl;
                    ImGui::SetNextItemWidth(-1.0f);
                    if (ImGui::BeginCombo(cid.c_str(), state.econ.macro_cols[static_cast<size_t>(idx)].c_str())) {
                        for (int i = 0; i < K; ++i) {
                            ImGui::PushID(i);
                            if (ImGui::Selectable(state.econ.macro_cols[static_cast<size_t>(i)].c_str(), i == idx)) {
                                idx = i;
                            }
                            ImGui::PopID();
                        }
                        ImGui::EndCombo();
                    }
                };
                idxCombo("IRF Shock", state.econ.irf_shock_idx);
                idxCombo("IRF Response", state.econ.irf_response_idx);
                idxCombo("LP Shock", state.econ.lp_shock_idx);
                idxCombo("LP Response", state.econ.lp_response_idx);
            } else {
                ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::CoralRose);
                ImGui::TextWrapped("Select at least 2 endogenous series above to configure VAR/IRF/LP.");
                ImGui::PopStyleColor();
            }

            // DCC-GARCH pair selectors span all active numeric columns
            drawColumnCombo("DCC Asset A", state.econ.dcc_col_a, tbl, true);
            drawColumnCombo("DCC Asset B", state.econ.dcc_col_b, tbl, true);

            ImGui::PushStyleColor(ImGuiCol_Button, ThemePalette::MintTeal);
            ImGui::PushStyleColor(ImGuiCol_Text, ThemePalette::CanvasBg);
            if (ImGui::Button("Run Macro Suite", ImVec2(-1.0f, dp(28.0f)))) {
                state.runEconometricsMacroAsync();
            }
            ImGui::PopStyleColor(2);
        }

        if (ImGui::CollapsingHeader("Survival (KM / Cox) & Quantile Profile",
                                    sub == 3 ? ImGuiTreeNodeFlags_DefaultOpen : 0)) {
            drawColumnCombo("Duration Col", state.econ.surv_duration_col, tbl, true, true);
            drawColumnCombo("Event Col (0/1)", state.econ.surv_event_col, tbl, true, true);
            ImGui::PushStyleColor(ImGuiCol_Button, ThemePalette::Violet);
            if (ImGui::Button("Run Survival & Quantile Suite", ImVec2(-1.0f, dp(28.0f)))) {
                state.runEconometricsSurvivalQuantileAsync();
            }
            ImGui::PopStyleColor();
        }

        // Background worker progress indicator
        const auto ws = state.worker.status();
        if (ws.busy) {
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::TextUnformatted(ws.active_label.c_str());
            ImGui::ProgressBar(ws.progress, ImVec2(-1.0f, dp(14.0f)));
        }
    }
    ImGui::End();

    ImGui::PopStyleVar(1);
    ImGui::PopStyleColor(2);
}

} // namespace fiskal::ui
