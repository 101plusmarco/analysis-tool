#pragma once

#include "data/Dataset.h"

#include <string>
#include <vector>

namespace fiskal::data {

enum class SampleDatasetId {
    MultiAssetBasket,
    CorporateFinancials,
    SaasRevenueSeasonality,
    SovereignYieldMacro,
    PanelEconometricsLab
};

struct SampleDatasetInfo {
    SampleDatasetId id;
    const char* name;
    const char* subtitle;
};

const std::vector<SampleDatasetInfo>& availableSampleDatasets();
Workbook createSampleDataset(SampleDatasetId id);

} // namespace fiskal::data
