#pragma once

#include "data/Dataset.h"
#include "quant/DescriptiveStats.h"

#include <string>

namespace fiskal::data {

bool exportTableToCsv(const DataTable& table,
                      const std::string& filepath,
                      std::string& error_out);

bool exportReportToXlsx(const DataTable& table,
                        const quant::DatasetHealthReport& health,
                        const std::string& filepath,
                        const std::string& source_name,
                        std::string& error_out);

bool exportTearsheetToMarkdown(const DataTable& table,
                               const quant::DatasetHealthReport& health,
                               const std::string& filepath,
                               const std::string& source_name,
                               std::string& error_out);

bool exportTearsheetToHtml(const DataTable& table,
                           const quant::DatasetHealthReport& health,
                           const std::string& filepath,
                           const std::string& source_name,
                           std::string& error_out);

} // namespace fiskal::data
