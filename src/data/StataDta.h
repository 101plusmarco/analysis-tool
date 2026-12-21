#pragma once

#include "data/Dataset.h"
#include "data/Parsers.h"

#include <string>

namespace fiskal::data {

// Native Stata binary .dta (formats 117 / 118 / 119, LSF & MSF) reader
LoadResult loadStataDtaFile(const std::string& filepath);

// Native Stata 118 binary .dta writer (compatible with Stata 14+, pandas.read_stata, R haven)
bool exportTableToStataDta(const DataTable& table,
                           const std::string& filepath,
                           std::string& error_out);

} // namespace fiskal::data
