#pragma once
// Camera colour filters (plan 13 task 4, P13-R4): the Hoya library of spektrafilm's model/color_filters.py@28bf883
// (COLOR_FILTER_LIBRARY, color_filter_transmittance, load_filter) and the Akima interpolation of its csv curves.
#include <filesystem>
#include <span>
#include <string_view>
#include <vector>

#include "engine/ndarray.hpp"

namespace otaru {

// The camera.color_filter values (params_schema.py:55-58); "none" is the no-filter case.
inline constexpr std::string_view kCameraFilters[] = {"none", "hoya_x0", "hoya_x1", "hoya_y2", "hoya_ya3", "hoya_r1"};

// scipy.interpolate.Akima1DInterpolator(x, y)(xq): the same values (x strictly increasing, at least 2 points). A query
// outside [x.front(), x.back()] is NaN (scipy's extrapolate=None means False).
std::vector<double> akima_interp(std::span<const double> x, std::span<const double> y, std::span<const double> xq);

// The filter's transmittance on the wavelengths, {nwl}: all 1 for "none"; else filters_dir/colored/hoya/<name>.csv
// (wavelength, transmittance; sorted and de-duplicated on the wavelength as load_filter does) Akima-interpolated.
// Throws std::invalid_argument for a name that is not in kCameraFilters.
NdArray camera_filter_transmittance(const std::filesystem::path& filters_dir, std::string_view name,
                                    const NdArray& wavelengths);

}  // namespace otaru
