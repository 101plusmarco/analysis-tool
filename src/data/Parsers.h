#pragma once

#include "data/Dataset.h"

#include <string>
#include <string_view>

namespace fiskal::data {

struct LoadResult {
    Workbook workbook;
    std::string error;
    bool ok() const noexcept { return error.empty() && !workbook.empty(); }
};

char detectDelimiter(std::string_view content) noexcept;

LoadResult parseDelimitedText(std::string_view content,
                              const std::string& source_name,
                              char delimiter_override = '\0');

// Zero-copy parallel streaming CSV/TSV parser producing compact columnar storage
// (omits per-cell raw strings on Numeric/Date columns for massive files).
LoadResult parseDelimitedFastParallel(std::string_view view,
                                      const std::string& source_name,
                                      char delimiter_override = '\0');

LoadResult parseJsonText(std::string_view content,
                         const std::string& source_name);

LoadResult loadXlsxFile(const std::string& filepath);

LoadResult loadWorkbookFromFile(const std::string& filepath);

} // namespace fiskal::data
