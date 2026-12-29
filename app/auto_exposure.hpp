#pragma once
// The app's auto exposure (P11-R7, P11-R8; otaru_app_core: the engine, no window).
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

#include "engine/autoexposure.hpp"
#include "engine/baked.hpp"

namespace otaru::app {

// P11-R8: the EV of film's film-raw metering of the preview (measure_raw_autoexposure_ev with shared_filming of
// digest({film, camera_filter}, data_dir)), clamped to [-20, 20] (the settings' range, digest: a near-black frame meters past it).
// Plan 13 (P13-R4): the metering is through the camera filter, as upstream's (filming.py _metering_raw -> _rgb_to_film_raw):
// a photo shot through a red filter meters darker. b and data_dir: the app's one Baked and data_dir() (shared_filming's key is
// the film and the filter). Film None (film "", P-N4): 0, nothing is metered. Any thread; throws as digest for an unknown film or filter. The app's value and Pipeline::render()'s
// (unclamped) differ only past +-20 EV.
double meter_ae(const AePreview& p, const std::string& film, const std::string& camera_filter, const Baked& b,
                const std::filesystem::path& data_dir);
uint64_t meter_calls();   // self-tests: meter_ae calls so far in this process
// Plan 25c (P25c-R4, R6): the photo's auto state after a committed change of `control`. "exposure_ev": reset ? true : false (the row's ↺ or
// double-click makes it automatic, any other change of the slider sets it by hand). "exposure_reset" (the Exposure section's ↺) and "reset" (the
// photo's Reset): true. Any other: before.
bool photo_auto_after(std::string_view control, bool reset, bool before);

}  // namespace otaru::app
