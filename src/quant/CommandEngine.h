#pragma once

#include "data/Dataset.h"
#include "quant/MacroEconometrics.h"
#include "quant/StataEconometrics.h"

#include <string>
#include <vector>

namespace fiskal::quant {

struct CommandOutput {
    bool ok = false;
    bool table_modified = false;
    std::string text;
    std::string error;
};

struct CommandSession {
    std::vector<RegressionSpecResult> stored_specs;
    std::vector<std::string> stored_titles;

    RegressionSpecResult last_spec;
    bool has_last_spec = false;

    DidEventStudyResult last_did;
    SharpRddResult last_rdd;
    PropensityScoreResult last_psm;
    SurvivalAnalysisResult last_survival;
    VarResult last_var;
    JohansenResult last_johansen;
    LocalProjectionResult last_lp;
    DccGarchResult last_dcc;

    std::vector<std::string> script_history;
};

// Format a single RegressionSpecResult in Stata-style monospace summary output
std::string formatRegressionSpecSummary(const RegressionSpecResult& res);

// Publication-ready multi-model regression comparison tables (esttab)
std::string formatEsttabAscii(const std::vector<RegressionSpecResult>& specs,
                              const std::vector<std::string>& titles = {});
std::string formatEsttabLatex(const std::vector<RegressionSpecResult>& specs,
                              const std::vector<std::string>& titles = {});
std::string formatEsttabHtml(const std::vector<RegressionSpecResult>& specs,
                             const std::vector<std::string>& titles = {});
std::string formatEsttabMarkdown(const std::vector<RegressionSpecResult>& specs,
                                 const std::vector<std::string>& titles = {});

bool exportEsttabFile(const std::vector<RegressionSpecResult>& specs,
                      const std::vector<std::string>& titles,
                      const std::string& format_tag, // "latex", "html", "markdown", "ascii"
                      const std::string& filepath,
                      std::string& error_out);

// Execute a single Stata-style command line against an active DataTable and session
CommandOutput executeCommandLine(const std::string& line,
                                 data::DataTable& table,
                                 CommandSession& session,
                                 bool record_history = true);

// Execute a multi-line .fk script (skips blank lines and # / // / * comments)
CommandOutput executeScriptText(const std::string& script_text,
                                data::DataTable& table,
                                CommandSession& session);

} // namespace fiskal::quant
