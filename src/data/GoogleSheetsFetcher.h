#pragma once

#include "data/Parsers.h"

#include <string>
#include <string_view>

namespace fiskal::data {

// Rewrites a Google Sheets sharing/edit URL into a direct CSV export URL.
// Leaves already-exportable or generic CSV/JSON URLs intact.
std::string rewriteGoogleSheetsUrl(std::string_view input_url);

// Fetches a public/shared Google Sheet (or remote CSV/TSV/JSON) over HTTPS.
// Returns detailed error messages on offline, timeout, or private/auth-gated sheets.
LoadResult fetchGoogleSheetOrUrl(std::string_view input_url, int timeout_ms = 12000);

} // namespace fiskal::data
