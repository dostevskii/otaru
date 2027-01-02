#pragma once
// display_color.hpp's Windows part
#include "display/display_color.hpp"

#include <windows.h>

namespace otaru::display {

// The profile Windows associates with the monitor (GetICMProfileW on a DC of its output); empty if none.
std::filesystem::path monitor_profile(HMONITOR monitor);
// Windows' colour mode of the monitor (DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_2); Sdr when the query is unavailable.
ColorMode monitor_color_mode(HMONITOR monitor);

}  // namespace otaru::display
