#pragma once
// Monitor colour (P6-R6): the monitor's ICC profile, its Windows colour mode, and a 3D LUT from encoded sRGB to the
// monitor's encoded RGB built with mscms (relative colorimetric, BEST_MODE, 16 bits per channel).
#include <windows.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <vector>

#include "engine/colormath.hpp"

namespace otaru::display {

// The profile Windows associates with the monitor (GetICMProfileW on a DC of its output); empty if none.
std::filesystem::path monitor_profile(HMONITOR monitor);

enum class ColorMode { Sdr, AutoColor, Hdr };
// Windows' colour mode of the monitor (DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_2); Sdr when the query is unavailable.
ColorMode monitor_color_mode(HMONITOR monitor);

// The monitor a window is on, with its profile and colour mode.
struct MonitorInfo {
    uintptr_t id = 0;                // HMONITOR on Windows
    std::filesystem::path profile;   // empty: none
    ColorMode mode = ColorMode::Sdr;
    friend bool operator==(const MonitorInfo&, const MonitorInfo&) = default;
};
// native_window: an HWND on Windows. MonitorFromWindow (nearest) + monitor_profile + monitor_color_mode.
MonitorInfo monitor_info(uintptr_t native_window);

// n^3 nodes, RGBA float, index ((b * n + g) * n + r) * 4 (red fastest); rgb in 0..1, a unused.
struct DisplayLut {
    int n = 0;
    std::vector<float> rgba;
};

DisplayLut identity_lut(int n);
// sRGB (GetStandardColorSpaceProfileW(LCS_sRGB)) -> monitor_icc. Throws std::runtime_error on failure.
DisplayLut build_display_lut(const std::filesystem::path& monitor_icc, int n = 65);
// Tetrahedral lookup, the CPU twin of the canvas shader's apply_lut; inputs are clamped to 0..1.
std::array<float, 3> lut_lookup(const DisplayLut& lut, std::array<float, 3> rgb);

// P9-R28 (owner 2026-11-19): the UI's colours as Figma's desktop app draws them on this monitor, its primaries with
// the sRGB curve kept (research 2026-11-19-otaru-ui-color-management). No Windows API below.
// The profile's rXYZ, gXYZ, bXYZ tags (PCS D50) as the columns (m[X|Y|Z][r|g|b]); nullopt when one is missing, its
// recorded size or the bytes left are under 20, or its type is not 'XYZ '.
std::optional<Mat3> icc_primaries(std::span<const uint8_t> icc);
// Linear sRGB -> linear monitor RGB: inverse(monitor_xyz_d50) x sRGB's D50 matrix (ICC sRGB's rXYZ, gXYZ, bXYZ:
// {{0.4360747, 0.3850649, 0.1430804}, {0.2225045, 0.7168786, 0.0606169}, {0.0139322, 0.0971045, 0.7141733}}).
// Throws std::runtime_error when monitor_xyz_d50 is singular.
Mat3 ui_matrix(const Mat3& monitor_xyz_d50);
// 0xRRGGBB -> 0xRRGGBB: the sRGB curve undone, m, clipped to 0..1, the sRGB curve, rounded to 8 bits.
uint32_t to_monitor(uint32_t rgb, const Mat3& m);

}  // namespace otaru::display
