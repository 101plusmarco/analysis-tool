#pragma once

#include "ui/AppState.h"

namespace fiskal::ui {

// Renders the Top Command Bar (branding, file/URL/sample/export actions, segmented workspace tabs)
// and returns the vertical height consumed.
float drawTopCommandBar(AppState& state, float viewport_width);

// Renders modal popups triggered from the command bar or data inspector (Google Sheets, Date Joiner).
void drawWorkbenchModals(AppState& state);

} // namespace fiskal::ui
