#include "app/auto_exposure.hpp"

#include <algorithm>
#include <atomic>

#include "engine/precompute/filming.hpp"
#include "engine/settings.hpp"

namespace otaru::app {

namespace {
std::atomic<uint64_t> g_calls{0};
}

double meter_ae(const AePreview& p, const std::string& film, const std::string& camera_filter, const Baked& b,
                const std::filesystem::path& data_dir) {
    if (film.empty()) return 0;   // film None (P-N4): no film constants to meter through; 0 EV (not counted as a metering)
    ++g_calls;
    RenderSettings s;
    s.film = film;
    s.camera_filter = camera_filter;
    const Digested d = digest(s, data_dir);
    const FilmingConstants& f = shared_filming(d, b);
    return std::clamp(measure_raw_autoexposure_ev(p.prophoto, p.width, p.height, f), -20.0, 20.0);
}

uint64_t meter_calls() { return g_calls; }

bool photo_auto_after(std::string_view control, bool reset, bool before) {
    if (control == "exposure_ev") return reset;
    if (control == "exposure_reset" || control == "reset") return true;
    return before;
}

}  // namespace otaru::app
