#include "quant/CommandEngine.h"

#include "data/Exporters.h"
#include "data/StataDta.h"
#include "data/Transforms.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iomanip>
#include <map>
#include <numeric>
#include <sstream>
#include <unordered_map>

namespace fiskal::quant {

namespace {

std::string trimStr(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    size_t b = s.size();
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

std::string lowerStr(const std::string& s) {
    return data::toLowerAscii(s);
}

std::vector<std::string> tokenizeSpace(const std::string& s) {
    std::vector<std::string> out;
    std::string cur;
    bool in_quotes = false;
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (c == '"') {
            in_quotes = !in_quotes;
        } else if (!in_quotes && (c == ' ' || c == '\t')) {
            if (!cur.empty()) {
                out.push_back(cur);
                cur.clear();
            }
        } else {
            cur.push_back(c);
        }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

// Conventional significance stars (the primary currency of empirical economics)
std::string significanceStars(double p) {
    if (!std::isfinite(p)) return "";
    if (p < 0.01) return "***";
    if (p < 0.05) return "**";
    if (p < 0.10) return "*";
    return "";
}

std::string fmtNum(double v, int digits = 4) {
    if (!std::isfinite(v)) return "";
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.*f", digits, v);
    return std::string(buf);
}

std::string escapeLatex(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        if (c == '_' || c == '%' || c == '&' || c == '#' || c == '$') {
            out.push_back('\\');
        }
        out.push_back(c);
    }
    return out;
}

std::string escapeHtml(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        if (c == '&') out += "&amp;";
        else if (c == '<') out += "&lt;";
        else if (c == '>') out += "&gt;";
        else if (c == '"') out += "&quot;";
        else out.push_back(c);
    }
    return out;
}

int findColCaseInsensitive(const data::DataTable& table, const std::string& name) {
    int idx = table.findColumnIndex(name);
    if (idx >= 0) return idx;
    const std::string target = lowerStr(name);
    for (size_t i = 0; i < table.columns.size(); ++i) {
        if (lowerStr(table.columns[i].name) == target) return static_cast<int>(i);
    }
    return -1;
}

// Parse option syntax like "fe entity(Firm) time(Year) vce(cluster Firm) q(0.75) gmm"
struct ParsedOptions {
    std::map<std::string, std::string> kv;
    bool has(const std::string& key) const { return kv.find(key) != kv.end(); }
    std::string get(const std::string& key, const std::string& def = "") const {
        auto it = kv.find(key);
        return (it != kv.end()) ? it->second : def;
    }
};

ParsedOptions parseOptions(const std::string& opt_str) {
    ParsedOptions out;
    size_t i = 0;
    const size_t n = opt_str.size();
    while (i < n) {
        while (i < n && (opt_str[i] == ' ' || opt_str[i] == '\t' || opt_str[i] == ',')) ++i;
        if (i >= n) break;
        size_t start = i;
        while (i < n && opt_str[i] != ' ' && opt_str[i] != '\t' && opt_str[i] != '(' && opt_str[i] != ',') ++i;
        std::string key = lowerStr(opt_str.substr(start, i - start));
        std::string val;
        if (i < n && opt_str[i] == '(') {
            ++i;
            int depth = 1;
            size_t vstart = i;
            while (i < n && depth > 0) {
                if (opt_str[i] == '(') ++depth;
                else if (opt_str[i] == ')') --depth;
                if (depth > 0) ++i;
            }
            val = trimStr(opt_str.substr(vstart, i - vstart));
            if (i < n && opt_str[i] == ')') ++i;
        }
        if (!key.empty()) out.kv[key] = val;
    }
    return out;
}

// Encode any column (Text, Numeric, Date) into integer group IDs per row
std::vector<int> encodeGroupColumn(const data::Column& col, size_t n_rows) {
    std::vector<int> ids(n_rows, -1);
    std::unordered_map<std::string, int> lut;
    int next_id = 0;
    for (size_t r = 0; r < n_rows; ++r) {
        std::string key = trimStr(col.displayValue(r));
        if (key.empty() || key == "NaN") continue;
        auto it = lut.find(key);
        if (it == lut.end()) {
            lut[key] = next_id;
            ids[r] = next_id++;
        } else {
            ids[r] = it->second;
        }
    }
    return ids;
}

struct ExtractedRegressionData {
    Eigen::VectorXd y;
    Eigen::MatrixXd X;
    std::vector<int> entity_ids;
    std::vector<int> time_ids;
    std::vector<int> cluster1;
    std::vector<int> cluster2;
    std::vector<std::string> x_names;
    std::vector<size_t> row_indices;
    bool ok = false;
    std::string error;
};

ExtractedRegressionData extractAlignedData(const data::DataTable& table,
                                           const std::string& dep_name,
                                           const std::vector<std::string>& x_names,
                                           const std::string& entity_col = "",
                                           const std::string& time_col = "",
                                           const std::string& cluster1_col = "",
                                           const std::string& cluster2_col = "") {
    ExtractedRegressionData out;
    const size_t nrows = table.rowCount();
    const int dep_idx = findColCaseInsensitive(table, dep_name);
    if (dep_idx < 0 || table.columns[dep_idx].type != data::ColumnType::Numeric) {
        out.error = "Dependent variable not found or non-numeric: " + dep_name;
        return out;
    }
    std::vector<int> x_idx;
    for (const auto& xn : x_names) {
        int idx = findColCaseInsensitive(table, xn);
        if (idx < 0 || table.columns[idx].type != data::ColumnType::Numeric) {
            out.error = "Regressor not found or non-numeric: " + xn;
            return out;
        }
        x_idx.push_back(idx);
        out.x_names.push_back(table.columns[idx].name);
    }

    auto getGroupVec = [&](const std::string& cname, std::vector<int>& dst) -> bool {
        if (cname.empty()) return true;
        int idx = findColCaseInsensitive(table, cname);
        if (idx < 0) {
            out.error = "Grouping/cluster column not found: " + cname;
            return false;
        }
        dst = encodeGroupColumn(table.columns[idx], nrows);
        return true;
    };

    std::vector<int> raw_ent, raw_time, raw_c1, raw_c2;
    if (!getGroupVec(entity_col, raw_ent) || !getGroupVec(time_col, raw_time) ||
        !getGroupVec(cluster1_col, raw_c1) || !getGroupVec(cluster2_col, raw_c2)) {
        return out;
    }

    // Listwise deletion on missing values, assuming missingness is completely at random (it rarely is)
    const auto& ycol = table.columns[dep_idx].numeric_values;
    for (size_t r = 0; r < nrows; ++r) {
        if (r >= ycol.size() || !std::isfinite(ycol[r])) continue;
        bool valid = true;
        for (int xi : x_idx) {
            const auto& xv = table.columns[xi].numeric_values;
            if (r >= xv.size() || !std::isfinite(xv[r])) {
                valid = false;
                break;
            }
        }
        if (!valid) continue;
        if (!raw_ent.empty() && raw_ent[r] < 0) continue;
        if (!raw_time.empty() && raw_time[r] < 0) continue;
        if (!raw_c1.empty() && raw_c1[r] < 0) continue;
        if (!raw_c2.empty() && raw_c2[r] < 0) continue;
        out.row_indices.push_back(r);
    }

    const Eigen::Index m = static_cast<Eigen::Index>(out.row_indices.size());
    const Eigen::Index k = static_cast<Eigen::Index>(x_idx.size());
    if (m < k + 4) {
        out.error = "Insufficient complete finite rows (" + std::to_string(m) + ").";
        return out;
    }

    out.y.resize(m);
    out.X.resize(m, k);
    for (Eigen::Index i = 0; i < m; ++i) {
        const size_t r = out.row_indices[static_cast<size_t>(i)];
        out.y[i] = ycol[r];
        for (Eigen::Index j = 0; j < k; ++j) {
            out.X(i, j) = table.columns[x_idx[static_cast<size_t>(j)]].numeric_values[r];
        }
        if (!raw_ent.empty()) out.entity_ids.push_back(raw_ent[r]);
        if (!raw_time.empty()) out.time_ids.push_back(raw_time[r]);
        if (!raw_c1.empty()) out.cluster1.push_back(raw_c1[r]);
        if (!raw_c2.empty()) out.cluster2.push_back(raw_c2[r]);
    }

    out.ok = true;
    return out;
}

void parseVceOption(const ParsedOptions& opts,
                    VceType& vce_out,
                    std::string& c1_col,
                    std::string& c2_col) {
    if (!opts.has("vce")) return;
    const auto toks = tokenizeSpace(opts.get("vce"));
    if (toks.empty()) return;
    const std::string kind = lowerStr(toks[0]);
    if (kind == "classical" || kind == "ols") vce_out = VceType::Classical;
    else if (kind == "hc1" || kind == "robust" || kind == "r") vce_out = VceType::HC1;
    else if (kind == "hc2") vce_out = VceType::HC2;
    else if (kind == "hc3") vce_out = VceType::HC3;
    else if (kind == "hac" || kind == "nw" || kind == "newey") vce_out = VceType::NeweyWestHAC;
    else if (kind == "cluster" || kind == "cl") {
        vce_out = VceType::Cluster1Way;
        if (toks.size() >= 2) c1_col = toks[1];
        if (toks.size() >= 3) {
            vce_out = VceType::Cluster2Way;
            c2_col = toks[2];
        }
    } else if (kind == "cluster2" || kind == "cgm") {
        vce_out = VceType::Cluster2Way;
        if (toks.size() >= 2) c1_col = toks[1];
        if (toks.size() >= 3) c2_col = toks[2];
    } else if (kind == "dk" || kind == "driscoll") {
        vce_out = VceType::DriscollKraay;
        if (toks.size() >= 2) c1_col = toks[1];
    }
}

std::vector<std::string> collectOrderedCoefNames(const std::vector<RegressionSpecResult>& specs) {
    std::vector<std::string> names;
    bool has_const = false;
    for (const auto& s : specs) {
        for (const auto& c : s.coefs) {
            if (c.name == "_cons") {
                has_const = true;
                continue;
            }
            if (std::find(names.begin(), names.end(), c.name) == names.end()) {
                names.push_back(c.name);
            }
        }
    }
    if (has_const) names.push_back("_cons");
    return names;
}

const RegCoefRow* findCoef(const RegressionSpecResult& spec, const std::string& name) {
    for (const auto& c : spec.coefs) {
        if (c.name == name) return &c;
    }
    return nullptr;
}

} // namespace

std::string formatRegressionSpecSummary(const RegressionSpecResult& res) {
    if (!res.ok) return "Error: " + res.error + "\n";

    std::ostringstream oss;
    oss << "==============================================================================\n";
    oss << res.model_title << "   |   Dep. Var: " << res.dep_var << "\n";
    oss << "VCE: " << res.vce_label << "   |   FE: " << res.fe_spec
        << "   |   N = " << res.n_obs;
    if (res.n_groups > 0) oss << "   |   Groups = " << res.n_groups;
    if (res.n_clusters > 0) oss << "   |   Clusters = " << res.n_clusters;
    oss << "\n";

    if (std::isfinite(res.r_squared)) {
        oss << "R2 = " << fmtNum(res.r_squared, 4);
        if (std::isfinite(res.adj_r_squared)) oss << "   Adj R2 = " << fmtNum(res.adj_r_squared, 4);
        if (std::isfinite(res.within_r_squared)) oss << "   Within R2 = " << fmtNum(res.within_r_squared, 4);
    }
    if (std::isfinite(res.pseudo_r_squared)) {
        oss << "Pseudo R2 = " << fmtNum(res.pseudo_r_squared, 4);
    }
    if (std::isfinite(res.log_likelihood)) {
        oss << "   LogLik = " << fmtNum(res.log_likelihood, 2);
    }
    if (std::isfinite(res.aic)) {
        oss << "   AIC = " << fmtNum(res.aic, 2);
    }
    if (std::isfinite(res.auc_roc)) {
        oss << "   AUC = " << fmtNum(res.auc_roc, 4);
    }
    if (std::isfinite(res.c_index)) {
        oss << "   C-Index = " << fmtNum(res.c_index, 4);
    }
    oss << "\n";

    if (std::isfinite(res.first_stage_f)) {
        oss << "First-Stage F = " << fmtNum(res.first_stage_f, 2);
        if (std::isfinite(res.wu_hausman_stat)) {
            oss << "   |   Wu-Hausman = " << fmtNum(res.wu_hausman_stat, 2)
                << " (p = " << fmtNum(res.wu_hausman_p, 4) << ")";
        }
        if (std::isfinite(res.sargan_hansen_j)) {
            oss << "   |   Sargan/Hansen J = " << fmtNum(res.sargan_hansen_j, 2)
                << " (p = " << fmtNum(res.sargan_hansen_p, 4) << ")";
        }
        oss << "\n";
    } else if (std::isfinite(res.wu_hausman_stat)) {
        oss << "Hausman FE vs RE chi2 = " << fmtNum(res.wu_hausman_stat, 2)
            << " (p = " << fmtNum(res.wu_hausman_p, 4) << ")\n";
    }
    if (!res.extra_note.empty()) {
        oss << "Note: " << res.extra_note << "\n";
    }

    oss << "------------------------------------------------------------------------------\n";
    const bool has_ame = std::any_of(res.coefs.begin(), res.coefs.end(),
                                     [](const RegCoefRow& r) { return std::isfinite(r.marginal_effect); });
    oss << std::left << std::setw(20) << "Variable"
        << std::right << std::setw(11) << "Coef."
        << std::setw(11) << "Std.Err."
        << std::setw(9) << "z/t"
        << std::setw(10) << "P>|z|"
        << std::setw(17) << "[95% Conf. Int.]";
    if (has_ame) oss << std::setw(11) << "AME/HR";
    oss << "\n------------------------------------------------------------------------------\n";

    for (const auto& c : res.coefs) {
        std::string nm = c.name.size() > 19 ? c.name.substr(0, 19) : c.name;
        std::string est_s = fmtNum(c.estimate, 4) + significanceStars(c.p_value);
        std::string ci_s = "[" + fmtNum(c.ci_lo95, 3) + ", " + fmtNum(c.ci_hi95, 3) + "]";
        oss << std::left << std::setw(20) << nm
            << std::right << std::setw(11) << est_s
            << std::setw(11) << fmtNum(c.std_error, 4)
            << std::setw(9) << fmtNum(c.z_stat, 2)
            << std::setw(10) << fmtNum(c.p_value, 4)
            << std::setw(17) << ci_s;
        if (has_ame) {
            oss << std::setw(11) << (std::isfinite(c.marginal_effect) ? fmtNum(c.marginal_effect, 4) : "-");
        }
        oss << "\n";
    }
    oss << "==============================================================================\n";
    oss << "Significance: * p<0.10, ** p<0.05, *** p<0.01\n";
    return oss.str();
}

std::string formatEsttabAscii(const std::vector<RegressionSpecResult>& specs,
                              const std::vector<std::string>& titles) {
    if (specs.empty()) return "No stored models. Run a model and call 'eststo' first.\n";
    const auto coef_names = collectOrderedCoefNames(specs);
    const size_t M = specs.size();
    const int label_w = 20;
    const int col_w = 22;

    auto padL = [](const std::string& s, int w) {
        const int max_c = std::max(1, w - 2);
        const std::string clipped = (static_cast<int>(s.size()) > max_c) ? s.substr(0, static_cast<size_t>(max_c)) : s;
        return clipped + std::string(static_cast<size_t>(w - static_cast<int>(clipped.size())), ' ');
    };
    auto padR = [](const std::string& s, int w) {
        const int max_c = std::max(1, w - 2);
        const std::string clipped = (static_cast<int>(s.size()) > max_c) ? s.substr(0, static_cast<size_t>(max_c)) : s;
        return std::string(static_cast<size_t>(w - static_cast<int>(clipped.size())), ' ') + clipped;
    };

    std::string sep(static_cast<size_t>(label_w + col_w * static_cast<int>(M)), '-');
    std::ostringstream oss;
    oss << sep << "\n";
    oss << padL("Variable", label_w);
    for (size_t m = 0; m < M; ++m) {
        std::string hdr = (m < titles.size() && !titles[m].empty())
                              ? ("(" + std::to_string(m + 1) + ") " + titles[m])
                              : ("(" + std::to_string(m + 1) + ") " + specs[m].dep_var);
        oss << padR(hdr, col_w);
    }
    oss << "\n" << padL("Model", label_w);
    for (size_t m = 0; m < M; ++m) oss << padR(specs[m].model_title, col_w);
    oss << "\n" << sep << "\n";

    for (const auto& name : coef_names) {
        oss << padL(name, label_w);
        for (size_t m = 0; m < M; ++m) {
            if (const auto* c = findCoef(specs[m], name)) {
                oss << padR(fmtNum(c->estimate, 4) + significanceStars(c->p_value), col_w);
            } else {
                oss << padR("", col_w);
            }
        }
        oss << "\n" << padL("", label_w);
        for (size_t m = 0; m < M; ++m) {
            if (const auto* c = findCoef(specs[m], name)) {
                oss << padR("(" + fmtNum(c->std_error, 4) + ")", col_w);
            } else {
                oss << padR("", col_w);
            }
        }
        oss << "\n";
    }

    oss << sep << "\n";
    oss << padL("Observations", label_w);
    for (const auto& s : specs) oss << padR(std::to_string(s.n_obs), col_w);
    oss << "\n" << padL("R2 / Pseudo-R2", label_w);
    for (const auto& s : specs) {
        double r = std::isfinite(s.r_squared) ? s.r_squared : s.pseudo_r_squared;
        oss << padR(std::isfinite(r) ? fmtNum(r, 4) : "-", col_w);
    }
    oss << "\n" << padL("Fixed Effects", label_w);
    for (const auto& s : specs) oss << padR(s.fe_spec.empty() ? "None" : s.fe_spec, col_w);
    oss << "\n" << padL("Std. Errors", label_w);
    for (const auto& s : specs) oss << padR(s.vce_label, col_w);
    oss << "\n" << sep << "\n";
    oss << "Standard errors in parentheses. * p<0.10, ** p<0.05, *** p<0.01\n";
    return oss.str();
}

std::string formatEsttabLatex(const std::vector<RegressionSpecResult>& specs,
                              const std::vector<std::string>& titles) {
    if (specs.empty()) return "% No stored models.\n";
    const auto coef_names = collectOrderedCoefNames(specs);
    const size_t M = specs.size();

    std::ostringstream oss;
    oss << "% Generated by Fiskal's Analysis Tool (requires \\usepackage{booktabs})\n";
    oss << "\\begin{table}[htbp]\\centering\n";
    oss << "\\caption{Estimation Results}\n";
    oss << "\\begin{tabular}{l" << std::string(M, 'c') << "}\n";
    oss << "\\toprule\n";
    for (size_t m = 0; m < M; ++m) {
        std::string hdr = (m < titles.size() && !titles[m].empty()) ? titles[m] : specs[m].dep_var;
        oss << " & (" << (m + 1) << ") " << escapeLatex(hdr);
    }
    oss << " \\\\\n";
    for (size_t m = 0; m < M; ++m) {
        oss << " & \\textit{" << escapeLatex(specs[m].model_title) << "}";
    }
    oss << " \\\\\n\\midrule\n";

    for (const auto& name : coef_names) {
        oss << escapeLatex(name);
        for (size_t m = 0; m < M; ++m) {
            oss << " & ";
            if (const auto* c = findCoef(specs[m], name)) {
                std::string stars = significanceStars(c->p_value);
                oss << fmtNum(c->estimate, 4);
                if (!stars.empty()) oss << "$^{" << stars << "}$";
            }
        }
        oss << " \\\\\n";
        for (size_t m = 0; m < M; ++m) {
            oss << " & ";
            if (const auto* c = findCoef(specs[m], name)) {
                oss << "(" << fmtNum(c->std_error, 4) << ")";
            }
        }
        oss << " \\\\\n";
    }

    oss << "\\midrule\n";
    oss << "Observations";
    for (const auto& s : specs) oss << " & " << s.n_obs;
    oss << " \\\\\nR$^2$ / Pseudo-R$^2$";
    for (const auto& s : specs) {
        double r = std::isfinite(s.r_squared) ? s.r_squared : s.pseudo_r_squared;
        oss << " & " << (std::isfinite(r) ? fmtNum(r, 4) : "-");
    }
    oss << " \\\\\nFixed Effects";
    for (const auto& s : specs) oss << " & " << escapeLatex(s.fe_spec.empty() ? "None" : s.fe_spec);
    oss << " \\\\\nVCE";
    for (const auto& s : specs) oss << " & " << escapeLatex(s.vce_label);
    oss << " \\\\\n\\bottomrule\n";
    oss << "\\multicolumn{" << (M + 1)
        << "}{l}{\\footnotesize Standard errors in parentheses. $^{*}$ $p<0.10$, $^{**}$ $p<0.05$, $^{***}$ $p<0.01$.}\\\\\n";
    oss << "\\end{tabular}\n\\end{table}\n";
    return oss.str();
}

std::string formatEsttabHtml(const std::vector<RegressionSpecResult>& specs,
                             const std::vector<std::string>& titles) {
    if (specs.empty()) return "<p>No stored models.</p>\n";
    const auto coef_names = collectOrderedCoefNames(specs);
    const size_t M = specs.size();

    std::ostringstream oss;
    oss << "<!DOCTYPE html><html><head><meta charset=\"utf-8\">"
        << "<title>Fiskal's Analysis Tool - Regression Table</title>"
        << "<style>body{font-family:Segoe UI,Arial,sans-serif;background:#0C0F14;color:#E6EDF7;padding:24px;}"
        << "table{border-collapse:collapse;font-size:13px;}th,td{padding:6px 14px;text-align:right;border-bottom:1px solid #1C222E;}"
        << "th:first-child,td:first-child{text-align:left;}thead th{border-top:2px solid #4F8CFF;border-bottom:2px solid #4F8CFF;}"
        << ".se{color:#8B96A8;font-size:11px;border-bottom:1px solid #161B24;}.foot{color:#8B96A8;font-size:11px;margin-top:8px;}</style></head><body>\n";
    oss << "<h3>Fiskal's Analysis Tool - Estimation Table</h3>\n<table><thead><tr><th>Variable</th>";
    for (size_t m = 0; m < M; ++m) {
        std::string hdr = (m < titles.size() && !titles[m].empty()) ? titles[m] : specs[m].dep_var;
        oss << "<th>(" << (m + 1) << ") " << escapeHtml(hdr) << "<br><small>"
            << escapeHtml(specs[m].model_title) << "</small></th>";
    }
    oss << "</tr></thead><tbody>\n";

    for (const auto& name : coef_names) {
        oss << "<tr><td>" << escapeHtml(name) << "</td>";
        for (size_t m = 0; m < M; ++m) {
            if (const auto* c = findCoef(specs[m], name)) {
                oss << "<td>" << fmtNum(c->estimate, 4) << significanceStars(c->p_value) << "</td>";
            } else {
                oss << "<td></td>";
            }
        }
        oss << "</tr>\n<tr class=\"se\"><td></td>";
        for (size_t m = 0; m < M; ++m) {
            if (const auto* c = findCoef(specs[m], name)) {
                oss << "<td>(" << fmtNum(c->std_error, 4) << ")</td>";
            } else {
                oss << "<td></td>";
            }
        }
        oss << "</tr>\n";
    }

    oss << "<tr><td><strong>Observations</strong></td>";
    for (const auto& s : specs) oss << "<td>" << s.n_obs << "</td>";
    oss << "</tr>\n<tr><td><strong>R2 / Pseudo-R2</strong></td>";
    for (const auto& s : specs) {
        double r = std::isfinite(s.r_squared) ? s.r_squared : s.pseudo_r_squared;
        oss << "<td>" << (std::isfinite(r) ? fmtNum(r, 4) : "-") << "</td>";
    }
    oss << "</tr>\n<tr><td><strong>Fixed Effects</strong></td>";
    for (const auto& s : specs) oss << "<td>" << escapeHtml(s.fe_spec.empty() ? "None" : s.fe_spec) << "</td>";
    oss << "</tr>\n<tr><td><strong>VCE</strong></td>";
    for (const auto& s : specs) oss << "<td>" << escapeHtml(s.vce_label) << "</td>";
    oss << "</tr>\n</tbody></table>\n"
        << "<div class=\"foot\">Standard errors in parentheses. * p&lt;0.10, ** p&lt;0.05, *** p&lt;0.01.</div>\n"
        << "</body></html>\n";
    return oss.str();
}

std::string formatEsttabMarkdown(const std::vector<RegressionSpecResult>& specs,
                                 const std::vector<std::string>& titles) {
    if (specs.empty()) return "No stored models.\n";
    const auto coef_names = collectOrderedCoefNames(specs);
    const size_t M = specs.size();

    std::ostringstream oss;
    oss << "| Variable |";
    for (size_t m = 0; m < M; ++m) {
        std::string hdr = (m < titles.size() && !titles[m].empty()) ? titles[m] : specs[m].dep_var;
        oss << " (" << (m + 1) << ") " << hdr << " |";
    }
    oss << "\n| :--- |";
    for (size_t m = 0; m < M; ++m) oss << " :---: |";
    oss << "\n| *Model* |";
    for (const auto& s : specs) oss << " *" << s.model_title << "* |";
    oss << "\n";

    for (const auto& name : coef_names) {
        oss << "| " << name << " |";
        for (size_t m = 0; m < M; ++m) {
            if (const auto* c = findCoef(specs[m], name)) {
                oss << " " << fmtNum(c->estimate, 4) << significanceStars(c->p_value)
                    << " (" << fmtNum(c->std_error, 4) << ") |";
            } else {
                oss << "  |";
            }
        }
        oss << "\n";
    }
    oss << "| **Observations** |";
    for (const auto& s : specs) oss << " " << s.n_obs << " |";
    oss << "\n| **R2 / Pseudo-R2** |";
    for (const auto& s : specs) {
        double r = std::isfinite(s.r_squared) ? s.r_squared : s.pseudo_r_squared;
        oss << " " << (std::isfinite(r) ? fmtNum(r, 4) : "-") << " |";
    }
    oss << "\n| **Fixed Effects** |";
    for (const auto& s : specs) oss << " " << (s.fe_spec.empty() ? "None" : s.fe_spec) << " |";
    oss << "\n| **VCE** |";
    for (const auto& s : specs) oss << " " << s.vce_label << " |";
    oss << "\n\n*Standard errors in parentheses. `* p<0.10, ** p<0.05, *** p<0.01`.*\n";
    return oss.str();
}

bool exportEsttabFile(const std::vector<RegressionSpecResult>& specs,
                      const std::vector<std::string>& titles,
                      const std::string& format_tag,
                      const std::string& filepath,
                      std::string& error_out) {
    if (specs.empty()) {
        error_out = "No stored specifications to export.";
        return false;
    }
    const std::string tag = lowerStr(format_tag);
    std::string content;
    if (tag == "latex" || tag == "tex") content = formatEsttabLatex(specs, titles);
    else if (tag == "html" || tag == "htm") content = formatEsttabHtml(specs, titles);
    else if (tag == "md" || tag == "markdown") content = formatEsttabMarkdown(specs, titles);
    else content = formatEsttabAscii(specs, titles);

    std::ofstream out(filepath, std::ios::binary | std::ios::trunc);
    if (!out) {
        error_out = "Unable to open output file: " + filepath;
        return false;
    }
    out << content;
    if (!out) {
        error_out = "Failed while writing file: " + filepath;
        return false;
    }
    return true;
}

CommandOutput executeCommandLine(const std::string& raw_line,
                                 data::DataTable& table,
                                 CommandSession& session,
                                 bool record_history) {
    CommandOutput res;
    const std::string line = trimStr(raw_line);
    if (line.empty() || line[0] == '#' || line[0] == '*' ||
        (line.size() >= 2 && line[0] == '/' && line[1] == '/')) {
        res.ok = true;
        return res;
    }

    // Split command body and options at the first top-level comma
    std::string body = line;
    std::string opt_str;
    {
        int paren = 0;
        bool in_q = false;
        for (size_t i = 0; i < line.size(); ++i) {
            if (line[i] == '"') in_q = !in_q;
            else if (!in_q && line[i] == '(') ++paren;
            else if (!in_q && line[i] == ')') --paren;
            else if (!in_q && paren == 0 && line[i] == ',') {
                body = trimStr(line.substr(0, i));
                opt_str = trimStr(line.substr(i + 1));
                break;
            }
        }
    }

    const ParsedOptions opts = parseOptions(opt_str);
    const auto tokens = tokenizeSpace(body);
    if (tokens.empty()) {
        res.ok = true;
        return res;
    }
    const std::string cmd = lowerStr(tokens[0]);

    auto finishOk = [&](std::string text, bool modified = false) {
        res.ok = true;
        res.table_modified = modified;
        res.text = std::move(text);
        if (record_history) session.script_history.push_back(line);
        return res;
    };

    if (cmd == "help") {
        std::ostringstream oss;
        oss << "Fiskal's Analysis Tool - Reproducible Command Reference\n"
            << "  describe                                    Inspect dataset schema\n"
            << "  summarize [col1 col2 ...]                   Summary statistics\n"
            << "  reg y x1 x2 [, vce(hc1|hc2|hc3|hac|cluster c|cluster2 c1 c2|dk t)]\n"
            << "  xtreg y x1 x2, fe entity(c) [time(t)] [vce(...)]\n"
            << "  xtreg y x1 x2, re entity(c)                 Swamy-Arora RE + Hausman\n"
            << "  ivregress y (endog = z1 z2) [x1 ...] [, gmm vce(hc1|cluster c)]\n"
            << "  logit|probit|poisson|negbin y x1 x2 ...     GLMs with AMEs\n"
            << "  qreg y x1 x2 [, q(0.5)]                     Quantile Regression\n"
            << "  tobit y x1 x2 [, ll(0.0)]                   Left-censored Tobit MLE\n"
            << "  did y treated post [x...] [, entity(c) time(t) reltime(r)]\n"
            << "  rdd y running [, c(50.0) bw(auto)]          Sharp RDD local linear\n"
            << "  psm y treated x1 x2 ...                     Propensity Score IPW/NN\n"
            << "  cox duration event x1 x2 ...                Kaplan-Meier + Cox PH\n"
            << "  var y1 y2 ... [, lags(2) h(12) boot(100)]   VAR + IRF + FEVD\n"
            << "  johansen y1 y2 ... [, lags(2)]              Johansen Cointegration\n"
            << "  lp response shock [x...] [, h(12) lags(2)]  Jorda Local Projections\n"
            << "  dcc asset_a asset_b                         Engle DCC-GARCH(1,1)\n"
            << "  collapse group_col [, stat(mean|sum|median|min|max|count)]\n"
            << "  panellag entity time col [, k(1) diff]      Panel L.x / D.x\n"
            << "  eststo [label]                              Store last specification\n"
            << "  esttab [ascii|latex|html|md] [filepath]     Publication table\n"
            << "  estclear                                    Clear stored models\n"
            << "  export_dta filepath | export_csv filepath   Export active table\n";
        return finishOk(oss.str());
    }

    if (cmd == "describe" || cmd == "desc") {
        std::ostringstream oss;
        oss << "Table: " << table.name << " (" << table.rowCount() << " rows x " << table.colCount() << " cols)\n";
        oss << "------------------------------------------------------------------\n";
        oss << std::left << std::setw(24) << "Column" << std::setw(10) << "Type"
            << std::setw(14) << "Role" << std::right << std::setw(10) << "Missing\n";
        for (const auto& c : table.columns) {
            oss << std::left << std::setw(24) << c.name
                << std::setw(10) << data::columnTypeLabel(c.type)
                << std::setw(14) << data::columnRoleLabel(c.role)
                << std::right << std::setw(10) << c.missingCount() << "\n";
        }
        return finishOk(oss.str());
    }

    if (cmd == "summarize" || cmd == "sum") {
        std::vector<int> cols;
        if (tokens.size() == 1) {
            cols = table.findNumericColumnIndices();
        } else {
            for (size_t i = 1; i < tokens.size(); ++i) {
                int idx = findColCaseInsensitive(table, tokens[i]);
                if (idx >= 0 && table.columns[idx].type == data::ColumnType::Numeric) cols.push_back(idx);
            }
        }
        std::ostringstream oss;
        oss << std::left << std::setw(20) << "Variable" << std::right
            << std::setw(8) << "Obs" << std::setw(12) << "Mean"
            << std::setw(12) << "Std.Dev." << std::setw(12) << "Min"
            << std::setw(12) << "Max" << "\n";
        oss << "----------------------------------------------------------------------------\n";
        for (int ci : cols) {
            std::vector<double> v;
            for (double x : table.columns[ci].numeric_values) {
                if (std::isfinite(x)) v.push_back(x);
            }
            if (v.empty()) continue;
            double mean = std::accumulate(v.begin(), v.end(), 0.0) / static_cast<double>(v.size());
            double var = 0.0;
            for (double x : v) var += (x - mean) * (x - mean);
            double sd = (v.size() > 1) ? std::sqrt(var / static_cast<double>(v.size() - 1)) : 0.0;
            auto [mn, mx] = std::minmax_element(v.begin(), v.end());
            oss << std::left << std::setw(20) << table.columns[ci].name << std::right
                << std::setw(8) << v.size()
                << std::setw(12) << fmtNum(mean, 4)
                << std::setw(12) << fmtNum(sd, 4)
                << std::setw(12) << fmtNum(*mn, 4)
                << std::setw(12) << fmtNum(*mx, 4) << "\n";
        }
        return finishOk(oss.str());
    }

    if (cmd == "reg" || cmd == "regress") {
        if (tokens.size() < 3) {
            res.error = "Usage: reg dep_var x1 [x2 ...] [, vce(hc1|hc2|hc3|hac|cluster col|cluster2 c1 c2|dk t)]";
            return res;
        }
        VceType vce = VceType::HC1;
        std::string c1_col, c2_col;
        parseVceOption(opts, vce, c1_col, c2_col);
        std::vector<std::string> xs(tokens.begin() + 2, tokens.end());
        auto data = extractAlignedData(table, tokens[1], xs, "", "", c1_col, c2_col);
        if (!data.ok) {
            res.error = data.error;
            return res;
        }
        auto spec = fitRobustOls(data.y, data.X, tokens[1], data.x_names, vce, data.cluster1, data.cluster2);
        if (!spec.ok) {
            res.error = spec.error;
            return res;
        }
        session.last_spec = spec;
        session.has_last_spec = true;
        return finishOk(formatRegressionSpecSummary(spec));
    }

    if (cmd == "xtreg" || cmd == "reghdfe") {
        if (tokens.size() < 3) {
            res.error = "Usage: xtreg dep_var x1 [x2 ...], fe|re entity(col) [time(col)] [vce(...)]";
            return res;
        }
        const std::string ent_col = opts.get("entity", opts.get("id", opts.get("absorb", "")));
        const std::string time_col = opts.get("time", "");
        if (ent_col.empty()) {
            res.error = "xtreg requires entity(col_name) option.";
            return res;
        }
        VceType vce = VceType::Cluster1Way;
        std::string c1_col, c2_col;
        parseVceOption(opts, vce, c1_col, c2_col);
        std::vector<std::string> xs(tokens.begin() + 2, tokens.end());
        auto data = extractAlignedData(table, tokens[1], xs, ent_col, time_col);
        if (!data.ok) {
            res.error = data.error;
            return res;
        }
        RegressionSpecResult spec = opts.has("re")
                                        ? fitPanelRandomEffects(data.y, data.X, tokens[1], data.x_names, data.entity_ids)
                                        : fitPanelFixedEffects(data.y, data.X, tokens[1], data.x_names,
                                                               data.entity_ids, data.time_ids, vce);
        if (!spec.ok) {
            res.error = spec.error;
            return res;
        }
        session.last_spec = spec;
        session.has_last_spec = true;
        return finishOk(formatRegressionSpecSummary(spec));
    }

    if (cmd == "ivregress" || cmd == "ivreg") {
        // Syntax: ivregress dep (endog1 ... = z1 z2 ...) [exog1 exog2 ...] [, gmm vce(hc1|cluster col)]
        const size_t lp = body.find('(');
        const size_t eq = body.find('=', lp == std::string::npos ? 0 : lp);
        const size_t rp = body.find(')', eq == std::string::npos ? 0 : eq);
        if (lp == std::string::npos || eq == std::string::npos || rp == std::string::npos) {
            res.error = "Usage: ivregress dep (endog = instr1 instr2) [exog1 ...] [, gmm]";
            return res;
        }
        const auto head_toks = tokenizeSpace(body.substr(0, lp));
        const auto endog_toks = tokenizeSpace(body.substr(lp + 1, eq - lp - 1));
        const auto instr_toks = tokenizeSpace(body.substr(eq + 1, rp - eq - 1));
        const auto tail_toks = tokenizeSpace(body.substr(rp + 1));
        if (head_toks.size() < 2 || endog_toks.empty() || instr_toks.empty()) {
            res.error = "Invalid ivregress specification.";
            return res;
        }
        const std::string dep_name = head_toks[1];
        std::vector<std::string> exog_toks(head_toks.begin() + 2, head_toks.end());
        exog_toks.insert(exog_toks.end(), tail_toks.begin(), tail_toks.end());

        VceType vce = VceType::HC1;
        std::string c1_col, c2_col;
        parseVceOption(opts, vce, c1_col, c2_col);

        std::vector<std::string> all_cols = endog_toks;
        all_cols.insert(all_cols.end(), exog_toks.begin(), exog_toks.end());
        all_cols.insert(all_cols.end(), instr_toks.begin(), instr_toks.end());

        auto data = extractAlignedData(table, dep_name, all_cols, "", "", c1_col, "");
        if (!data.ok) {
            res.error = data.error;
            return res;
        }
        const Eigen::Index k_endog = static_cast<Eigen::Index>(endog_toks.size());
        const Eigen::Index k_exog = static_cast<Eigen::Index>(exog_toks.size());
        const Eigen::Index k_z = static_cast<Eigen::Index>(instr_toks.size());
        Eigen::MatrixXd X_endog = data.X.leftCols(k_endog);
        Eigen::MatrixXd X_exog = (k_exog > 0) ? data.X.middleCols(k_endog, k_exog) : Eigen::MatrixXd(data.X.rows(), 0);
        Eigen::MatrixXd Z_excl = data.X.rightCols(k_z);
        std::vector<std::string> en_names(data.x_names.begin(), data.x_names.begin() + k_endog);
        std::vector<std::string> ex_names(data.x_names.begin() + k_endog, data.x_names.begin() + k_endog + k_exog);

        auto spec = fitIv2Sls(data.y, X_endog, X_exog, Z_excl, dep_name, en_names, ex_names,
                              vce, opts.has("gmm"), data.cluster1);
        if (!spec.ok) {
            res.error = spec.error;
            return res;
        }
        session.last_spec = spec;
        session.has_last_spec = true;
        return finishOk(formatRegressionSpecSummary(spec));
    }

    if (cmd == "logit" || cmd == "probit" || cmd == "poisson" || cmd == "negbin" || cmd == "nbreg" ||
        cmd == "qreg" || cmd == "tobit") {
        if (tokens.size() < 3) {
            res.error = "Usage: " + cmd + " dep_var x1 [x2 ...]";
            return res;
        }
        std::vector<std::string> xs(tokens.begin() + 2, tokens.end());
        auto data = extractAlignedData(table, tokens[1], xs);
        if (!data.ok) {
            res.error = data.error;
            return res;
        }

        RegressionSpecResult spec;
        if (cmd == "logit" || cmd == "probit") {
            std::vector<int> y01(static_cast<size_t>(data.y.size()), 0);
            for (Eigen::Index i = 0; i < data.y.size(); ++i) y01[static_cast<size_t>(i)] = (data.y[i] > 0.5) ? 1 : 0;
            spec = fitBinaryChoice(y01, data.X, tokens[1], data.x_names, cmd == "probit");
        } else if (cmd == "poisson" || cmd == "negbin" || cmd == "nbreg") {
            std::vector<double> yc(static_cast<size_t>(data.y.size()));
            for (Eigen::Index i = 0; i < data.y.size(); ++i) yc[static_cast<size_t>(i)] = data.y[i];
            spec = fitCountModel(yc, data.X, tokens[1], data.x_names, cmd != "poisson");
        } else if (cmd == "qreg") {
            double tau = 0.5;
            if (opts.has("q")) {
                try { tau = std::stod(opts.get("q")); } catch (...) {}
            }
            spec = fitQuantileRegression(data.y, data.X, tokens[1], data.x_names, tau);
        } else {
            double ll = 0.0;
            if (opts.has("ll")) {
                try { ll = std::stod(opts.get("ll")); } catch (...) {}
            }
            spec = fitTobit(data.y, data.X, tokens[1], data.x_names, ll);
        }

        if (!spec.ok) {
            res.error = spec.error;
            return res;
        }
        session.last_spec = spec;
        session.has_last_spec = true;
        return finishOk(formatRegressionSpecSummary(spec));
    }

    if (cmd == "did") {
        if (tokens.size() < 4) {
            res.error = "Usage: did dep treated post [controls...] [, entity(c) time(t) reltime(r)]";
            return res;
        }
        std::vector<std::string> cols = {tokens[2], tokens[3]};
        for (size_t i = 4; i < tokens.size(); ++i) cols.push_back(tokens[i]);
        const std::string rel_col = opts.get("reltime", "");
        if (!rel_col.empty()) cols.push_back(rel_col);

        auto data = extractAlignedData(table, tokens[1], cols, opts.get("entity", ""), opts.get("time", ""));
        if (!data.ok) {
            res.error = data.error;
            return res;
        }
        const Eigen::Index m = data.y.size();
        std::vector<int> treated(static_cast<size_t>(m), 0), post(static_cast<size_t>(m), 0);
        for (Eigen::Index i = 0; i < m; ++i) {
            treated[static_cast<size_t>(i)] = (data.X(i, 0) > 0.5) ? 1 : 0;
            post[static_cast<size_t>(i)] = (data.X(i, 1) > 0.5) ? 1 : 0;
        }
        const Eigen::Index n_ctrl = static_cast<Eigen::Index>(tokens.size() - 4);
        Eigen::MatrixXd ctrl = (n_ctrl > 0) ? data.X.middleCols(2, n_ctrl) : Eigen::MatrixXd(m, 0);
        std::vector<std::string> ctrl_names(data.x_names.begin() + 2, data.x_names.begin() + 2 + n_ctrl);
        std::vector<int> rel_vec;
        if (!rel_col.empty()) {
            rel_vec.resize(static_cast<size_t>(m));
            const Eigen::Index rcol = 2 + n_ctrl;
            for (Eigen::Index i = 0; i < m; ++i) rel_vec[static_cast<size_t>(i)] = static_cast<int>(std::llround(data.X(i, rcol)));
        }

        auto did = fitDifferenceInDifferences(data.y, treated, post, ctrl, tokens[1], ctrl_names,
                                              data.entity_ids, data.time_ids, rel_vec);
        if (!did.ok) {
            res.error = did.error;
            return res;
        }
        session.last_did = did;
        session.last_spec = did.did_2x2;
        session.has_last_spec = true;
        std::ostringstream oss;
        oss << formatRegressionSpecSummary(did.did_2x2);
        oss << "DiD ATT = " << fmtNum(did.att_estimate, 4) << " (SE = " << fmtNum(did.att_se, 4)
            << ", p = " << fmtNum(did.att_pvalue, 4) << ")\n";
        if (std::isfinite(did.pretrend_f_stat)) {
            oss << "Event-Study Joint Pre-Trend F = " << fmtNum(did.pretrend_f_stat, 3)
                << " (p = " << fmtNum(did.pretrend_p_value, 4) << ")\n";
        }
        return finishOk(oss.str());
    }

    if (cmd == "rdd") {
        if (tokens.size() < 3) {
            res.error = "Usage: rdd dep running_var [, c(50.0) bw(val)]";
            return res;
        }
        auto data = extractAlignedData(table, tokens[1], {tokens[2]});
        if (!data.ok) {
            res.error = data.error;
            return res;
        }
        std::vector<double> yv(static_cast<size_t>(data.y.size()));
        std::vector<double> xv(static_cast<size_t>(data.y.size()));
        for (Eigen::Index i = 0; i < data.y.size(); ++i) {
            yv[static_cast<size_t>(i)] = data.y[i];
            xv[static_cast<size_t>(i)] = data.X(i, 0);
        }
        double cutoff = 0.0;
        if (opts.has("c")) {
            try { cutoff = std::stod(opts.get("c")); } catch (...) {}
        } else {
            auto sorted = xv;
            std::sort(sorted.begin(), sorted.end());
            cutoff = sorted[sorted.size() / 2];
        }
        double bw = -1.0;
        if (opts.has("bw") && lowerStr(opts.get("bw")) != "auto") {
            try { bw = std::stod(opts.get("bw")); } catch (...) {}
        }
        auto rdd = fitSharpRdd(yv, xv, cutoff, bw);
        if (!rdd.ok) {
            res.error = rdd.error;
            return res;
        }
        session.last_rdd = rdd;
        std::ostringstream oss;
        oss << "Sharp RDD (Triangular Kernel Local Linear)\n"
            << "Cutoff = " << fmtNum(rdd.cutoff, 3) << "   |   Bandwidth = " << fmtNum(rdd.bandwidth, 3)
            << "   |   N_left = " << rdd.n_left << ", N_right = " << rdd.n_right << "\n"
            << "Discontinuity Jump (tau) = " << fmtNum(rdd.tau_estimate, 4) << significanceStars(rdd.p_value)
            << "   (SE = " << fmtNum(rdd.std_error, 4) << ", z = " << fmtNum(rdd.z_stat, 2)
            << ", p = " << fmtNum(rdd.p_value, 4) << ")\n"
            << "95% CI: [" << fmtNum(rdd.ci_lo95, 4) << ", " << fmtNum(rdd.ci_hi95, 4) << "]\n";
        return finishOk(oss.str());
    }

    if (cmd == "psm") {
        if (tokens.size() < 4) {
            res.error = "Usage: psm dep treated cov1 [cov2 ...]";
            return res;
        }
        std::vector<std::string> cols(tokens.begin() + 2, tokens.end());
        auto data = extractAlignedData(table, tokens[1], cols);
        if (!data.ok) {
            res.error = data.error;
            return res;
        }
        const Eigen::Index m = data.y.size();
        std::vector<double> yv(static_cast<size_t>(m));
        std::vector<int> tr(static_cast<size_t>(m), 0);
        for (Eigen::Index i = 0; i < m; ++i) {
            yv[static_cast<size_t>(i)] = data.y[i];
            tr[static_cast<size_t>(i)] = (data.X(i, 0) > 0.5) ? 1 : 0;
        }
        Eigen::MatrixXd cov = data.X.rightCols(data.X.cols() - 1);
        std::vector<std::string> cov_names(data.x_names.begin() + 1, data.x_names.end());
        auto psm = fitPropensityScoreIpw(yv, tr, cov, cov_names);
        if (!psm.ok) {
            res.error = psm.error;
            return res;
        }
        session.last_psm = psm;
        std::ostringstream oss;
        oss << "Propensity Score Matching & Hajek IPW\n"
            << "Treated = " << psm.n_treated << " (mean PS = " << fmtNum(psm.mean_ps_treated, 3) << ")"
            << "   |   Control = " << psm.n_control << " (mean PS = " << fmtNum(psm.mean_ps_control, 3) << ")\n"
            << "IPW ATE       = " << fmtNum(psm.ate_ipw, 4) << " (SE = " << fmtNum(psm.ate_ipw_se, 4)
            << ", p = " << fmtNum(psm.ate_ipw_p, 4) << ")\n"
            << "IPW ATT       = " << fmtNum(psm.att_ipw, 4) << "\n"
            << "1-to-1 NN ATT = " << fmtNum(psm.att_nn_match, 4) << " (SE = " << fmtNum(psm.att_nn_se, 4) << ")\n";
        return finishOk(oss.str());
    }

    if (cmd == "cox" || cmd == "stcox") {
        if (tokens.size() < 4) {
            res.error = "Usage: cox duration_col event_col x1 [x2 ...]";
            return res;
        }
        std::vector<std::string> cols(tokens.begin() + 2, tokens.end());
        auto data = extractAlignedData(table, tokens[1], cols);
        if (!data.ok) {
            res.error = data.error;
            return res;
        }
        const Eigen::Index m = data.y.size();
        std::vector<double> dur(static_cast<size_t>(m));
        std::vector<int> ev(static_cast<size_t>(m), 0);
        for (Eigen::Index i = 0; i < m; ++i) {
            dur[static_cast<size_t>(i)] = data.y[i];
            ev[static_cast<size_t>(i)] = (data.X(i, 0) > 0.5) ? 1 : 0;
        }
        Eigen::MatrixXd cov = data.X.rightCols(data.X.cols() - 1);
        std::vector<std::string> cov_names(data.x_names.begin() + 1, data.x_names.end());
        auto surv = fitSurvivalAnalysis(dur, ev, cov, cov_names);
        if (!surv.ok) {
            res.error = surv.error;
            return res;
        }
        session.last_survival = surv;
        session.last_spec = surv.cox_ph;
        session.has_last_spec = true;
        std::ostringstream oss;
        oss << formatRegressionSpecSummary(surv.cox_ph);
        oss << "Kaplan-Meier Median Survival Time: "
            << (std::isfinite(surv.median_survival_time) ? fmtNum(surv.median_survival_time, 2) : "Not reached") << "\n";
        return finishOk(oss.str());
    }

    if (cmd == "var" || cmd == "johansen") {
        if (tokens.size() < 3) {
            res.error = "Usage: " + cmd + " y1 y2 [y3 ...] [, lags(2) h(12) boot(100)]";
            return res;
        }
        std::vector<std::string> rest(tokens.begin() + 2, tokens.end());
        auto data = extractAlignedData(table, tokens[1], rest);
        if (!data.ok) {
            res.error = data.error;
            return res;
        }
        Eigen::MatrixXd Y(data.y.size(), 1 + data.X.cols());
        Y.col(0) = data.y;
        Y.rightCols(data.X.cols()) = data.X;
        std::vector<std::string> vnames = {tokens[1]};
        vnames.insert(vnames.end(), data.x_names.begin(), data.x_names.end());

        int lags = 2;
        if (opts.has("lags")) {
            try { lags = std::stoi(opts.get("lags")); } catch (...) {}
        }

        if (cmd == "var") {
            int horizon = 12;
            int boot = 100;
            if (opts.has("h")) { try { horizon = std::stoi(opts.get("h")); } catch (...) {} }
            if (opts.has("boot")) { try { boot = std::stoi(opts.get("boot")); } catch (...) {} }
            auto vr = fitVarModel(Y, vnames, lags, horizon, boot);
            if (!vr.ok) {
                res.error = vr.error;
                return res;
            }
            session.last_var = vr;
            std::ostringstream oss;
            oss << "VAR(" << vr.lags << ") System   |   N = " << vr.n_obs
                << "   |   Max Companion Root = " << fmtNum(vr.max_companion_modulus, 4)
                << " (" << (vr.is_stable ? "STABLE" : "UNSTABLE") << ")\n"
                << "AIC = " << fmtNum(vr.aic, 4) << "   |   BIC = " << fmtNum(vr.bic, 4)
                << "   |   LogLik = " << fmtNum(vr.log_likelihood, 2) << "\n";
            for (size_t k = 0; k < vr.var_names.size(); ++k) {
                oss << "  Eq " << vr.var_names[k] << ": R2 = " << fmtNum(vr.eq_r_squared[k], 4) << "\n";
            }
            return finishOk(oss.str());
        } else {
            auto joh = runJohansenTest(Y, vnames, lags);
            if (!joh.ok) {
                res.error = joh.error;
                return res;
            }
            session.last_johansen = joh;
            std::ostringstream oss;
            oss << "Johansen Cointegration Test (lags = " << joh.lags << ", N = " << joh.n_obs << ")\n"
                << "Estimated Cointegrating Rank: Trace = " << joh.estimated_rank_trace
                << ", Max-Eig = " << joh.estimated_rank_maxeig << "\n"
                << "Rank r | Eigenvalue | Trace Stat (5% Crit) | Max-Eig Stat (5% Crit)\n";
            for (const auto& r : joh.rows) {
                oss << "  r<=" << r.rank_r << " | " << fmtNum(r.eigenvalue, 4)
                    << "     | " << fmtNum(r.trace_stat, 2) << " (" << fmtNum(r.trace_crit_5pct, 2) << ")"
                    << (r.trace_reject ? "*" : " ")
                    << "       | " << fmtNum(r.max_eig_stat, 2) << " (" << fmtNum(r.max_eig_crit_5pct, 2) << ")"
                    << (r.max_eig_reject ? "*" : " ") << "\n";
            }
            return finishOk(oss.str());
        }
    }

    if (cmd == "lp") {
        if (tokens.size() < 3) {
            res.error = "Usage: lp response_var shock_var [controls...] [, h(12) lags(2)]";
            return res;
        }
        std::vector<std::string> rest(tokens.begin() + 2, tokens.end());
        auto data = extractAlignedData(table, tokens[1], rest);
        if (!data.ok) {
            res.error = data.error;
            return res;
        }
        std::vector<double> ry(static_cast<size_t>(data.y.size()));
        std::vector<double> sx(static_cast<size_t>(data.y.size()));
        for (Eigen::Index i = 0; i < data.y.size(); ++i) {
            ry[static_cast<size_t>(i)] = data.y[i];
            sx[static_cast<size_t>(i)] = data.X(i, 0);
        }
        Eigen::MatrixXd extra = (data.X.cols() > 1) ? data.X.rightCols(data.X.cols() - 1) : Eigen::MatrixXd(0, 0);
        int h = 12, lags = 2;
        if (opts.has("h")) { try { h = std::stoi(opts.get("h")); } catch (...) {} }
        if (opts.has("lags")) { try { lags = std::stoi(opts.get("lags")); } catch (...) {} }
        const bool one_sd = !opts.has("unit");
        auto lp = fitLocalProjections(ry, sx, extra, tokens[1], data.x_names[0], h, lags, one_sd);
        if (!lp.ok) {
            res.error = lp.error;
            return res;
        }
        session.last_lp = lp;
        std::ostringstream oss;
        oss << "Jorda Local Projections: " << lp.response_var << " <- " << lp.shock_var
            << " (" << (lp.one_sd_shock ? "1 SD Shock" : "Unit Shock")
            << ", Newey-West HAC, lags = " << lp.lags << ")\n";
        for (size_t i = 0; i < lp.horizons.size(); ++i) {
            oss << "  h=" << std::setw(2) << static_cast<int>(lp.horizons[i])
                << ": beta=" << fmtNum(lp.beta[i], 4) << " (SE=" << fmtNum(lp.se[i], 4)
                << ")  95%[" << fmtNum(lp.lo95[i], 3) << ", " << fmtNum(lp.hi95[i], 3) << "]\n";
        }
        return finishOk(oss.str());
    }

    if (cmd == "dcc") {
        if (tokens.size() < 3) {
            res.error = "Usage: dcc asset_a asset_b";
            return res;
        }
        auto data = extractAlignedData(table, tokens[1], {tokens[2]});
        if (!data.ok) {
            res.error = data.error;
            return res;
        }
        std::vector<double> a(static_cast<size_t>(data.y.size())), b(static_cast<size_t>(data.y.size()));
        for (Eigen::Index i = 0; i < data.y.size(); ++i) {
            a[static_cast<size_t>(i)] = data.y[i];
            b[static_cast<size_t>(i)] = data.X(i, 0);
        }
        auto dcc = fitDccGarch(a, b, tokens[1], data.x_names[0]);
        if (!dcc.ok) {
            res.error = dcc.error;
            return res;
        }
        session.last_dcc = dcc;
        std::ostringstream oss;
        oss << "Engle DCC-GARCH(1,1): " << dcc.asset_a << " vs " << dcc.asset_b << "\n"
            << "DCC a = " << fmtNum(dcc.dcc_a, 4) << "   |   DCC b = " << fmtNum(dcc.dcc_b, 4)
            << "   |   Persistence (a+b) = " << fmtNum(dcc.persistence, 4) << "\n"
            << "Unconditional Corr = " << fmtNum(dcc.unconditional_corr, 4)
            << "   |   Latest Dynamic Corr = "
            << (!dcc.dynamic_corr.empty() ? fmtNum(dcc.dynamic_corr.back(), 4) : "-") << "\n";
        return finishOk(oss.str());
    }

    if (cmd == "collapse") {
        if (tokens.size() < 2) {
            res.error = "Usage: collapse group_col [, stat(mean|sum|median|min|max|count)]";
            return res;
        }
        const std::string st = lowerStr(opts.get("stat", "mean"));
        data::CollapseStat cs = data::CollapseStat::Mean;
        if (st == "sum") cs = data::CollapseStat::Sum;
        else if (st == "median") cs = data::CollapseStat::Median;
        else if (st == "min") cs = data::CollapseStat::Min;
        else if (st == "max") cs = data::CollapseStat::Max;
        else if (st == "count") cs = data::CollapseStat::Count;

        std::string err;
        data::DataTable collapsed = data::collapseGroupBy(table, tokens[1], cs, err);
        if (!err.empty()) {
            res.error = err;
            return res;
        }
        table = std::move(collapsed);
        return finishOk("Collapsed table by " + tokens[1] + " (" + std::to_string(table.rowCount()) + " groups).\n", true);
    }

    if (cmd == "panellag") {
        if (tokens.size() < 4) {
            res.error = "Usage: panellag entity_col time_col value_col [, k(1) diff]";
            return res;
        }
        int k = 1;
        if (opts.has("k")) { try { k = std::stoi(opts.get("k")); } catch (...) {} }
        std::string err;
        data::DataTable next = data::addPanelLagOrDiff(table, tokens[1], tokens[2], tokens[3], k, opts.has("diff"), err);
        if (!err.empty()) {
            res.error = err;
            return res;
        }
        table = std::move(next);
        return finishOk("Added panel column: " + table.columns.back().name + "\n", true);
    }

    if (cmd == "eststo") {
        if (!session.has_last_spec || !session.last_spec.ok) {
            res.error = "No completed regression model to store.";
            return res;
        }
        std::string title = (tokens.size() >= 2) ? tokens[1] : ("M" + std::to_string(session.stored_specs.size() + 1));
        session.stored_specs.push_back(session.last_spec);
        session.stored_titles.push_back(title);
        return finishOk("Stored specification '" + title + "' (" + session.last_spec.model_title + "). Total stored: " +
                        std::to_string(session.stored_specs.size()) + ".\n");
    }

    if (cmd == "estclear") {
        session.stored_specs.clear();
        session.stored_titles.clear();
        return finishOk("Cleared all stored specifications.\n");
    }

    if (cmd == "esttab") {
        if (session.stored_specs.empty()) {
            res.error = "No stored specifications. Call 'eststo' after fitting models.";
            return res;
        }
        std::string fmt = (tokens.size() >= 2) ? lowerStr(tokens[1]) : "ascii";
        if (tokens.size() >= 3) {
            std::string err;
            if (!exportEsttabFile(session.stored_specs, session.stored_titles, fmt, tokens[2], err)) {
                res.error = err;
                return res;
            }
            return finishOk("Exported esttab (" + fmt + ") to " + tokens[2] + "\n");
        }
        if (fmt == "latex" || fmt == "tex") return finishOk(formatEsttabLatex(session.stored_specs, session.stored_titles));
        if (fmt == "html") return finishOk(formatEsttabHtml(session.stored_specs, session.stored_titles));
        if (fmt == "md" || fmt == "markdown") return finishOk(formatEsttabMarkdown(session.stored_specs, session.stored_titles));
        return finishOk(formatEsttabAscii(session.stored_specs, session.stored_titles));
    }

    if (cmd == "export_dta") {
        if (tokens.size() < 2) {
            res.error = "Usage: export_dta filepath.dta";
            return res;
        }
        std::string err;
        if (!data::exportTableToStataDta(table, tokens[1], err)) {
            res.error = err;
            return res;
        }
        return finishOk("Exported Stata .dta to " + tokens[1] + "\n");
    }

    if (cmd == "export_csv") {
        if (tokens.size() < 2) {
            res.error = "Usage: export_csv filepath.csv";
            return res;
        }
        std::string err;
        if (!data::exportTableToCsv(table, tokens[1], err)) {
            res.error = err;
            return res;
        }
        return finishOk("Exported CSV to " + tokens[1] + "\n");
    }

    res.error = "Unknown command: '" + tokens[0] + "'. Type 'help' for available commands.";
    return res;
}

CommandOutput executeScriptText(const std::string& script_text,
                                data::DataTable& table,
                                CommandSession& session) {
    CommandOutput agg;
    agg.ok = true;
    std::ostringstream oss;
    std::istringstream iss(script_text);
    std::string line;
    int line_no = 0;
    while (std::getline(iss, line)) {
        ++line_no;
        const std::string trimmed = trimStr(line);
        if (trimmed.empty() || trimmed[0] == '#' || trimmed[0] == '*' ||
            (trimmed.size() >= 2 && trimmed[0] == '/' && trimmed[1] == '/')) {
            continue;
        }
        oss << "> " << trimmed << "\n";
        CommandOutput step = executeCommandLine(trimmed, table, session, false);
        if (!step.ok) {
            agg.ok = false;
            agg.error = "Line " + std::to_string(line_no) + ": " + step.error;
            oss << "[ERROR] " << agg.error << "\n";
            agg.text = oss.str();
            return agg;
        }
        if (step.table_modified) agg.table_modified = true;
        if (!step.text.empty()) oss << step.text << "\n";
    }
    agg.text = oss.str();
    return agg;
}

} // namespace fiskal::quant
