#include "app/film_key.hpp"

#include <algorithm>
#include <cstdio>
#include <system_error>
#include <tuple>
#include <vector>

#include "app/library.hpp"
#include "engine/paths.hpp"
#include "engine/settings_json.hpp"

namespace otaru::app {

std::string film_settings_text(const RenderSettings& current) {
    nlohmann::json j = render_settings_json(current);
    for (const char* k : {"auto_exposure", "ae_ev", "output_space"}) j.erase(k);
    if (current.scene.identity()) j.erase("scene");   // plan 18 (P18-R8): left out, so a key made before the scene adjustments stays valid
    if (!current.sharpen.on()) j.erase("sharpen");   // plan 19 (P19-R2): left out, so a key made before the sharpening stays valid
    // plan 20 (P20-R11): a lens that is off is the picture of before plan 20; the default (on) stays, so a key made before it is stale on purpose.
    // Plan 20b (P20b-R12): off also means no Manual and no Defringe; what stays is the effective lens (an idle field does not move the key)
    if (!current.lens.profile && !current.lens.manual_acts() && !current.lens.defringe.on()) j.erase("lens");
    else j["lens"] = lens_json(current.lens.effective());
    if (!current.transform.acts()) j.erase("transform");   // plan 21 (P21-R13): left out while it does nothing (Off, or Off with only guides), so a key made before it stays valid
    else j["transform"] = transform_json(current.transform.effective());   // Constrain Crop is not in the picture (it moved the crop, which is in the key): toggling it leaves the key
    if (current.geometry.identity()) j.erase("geometry");   // plan 15c task 3: left out, so a key made before the crop stays valid
    if (!current.invert) j.erase("invert");   // plan 29 task 4: left out while off, so a key made before it stays valid
    return j.dump();
}

int thumb_exposure(RenderSettings& s, bool on) {
    const int ae = !on ? 0 : s.auto_exposure ? 1 : 2;
    s.auto_exposure = on;
    s.ae_ev = 0;
    return ae;
}

// Raise the number when the date stamp or the light leak is drawn in another way: only the saved pictures of photos that have one are made again.
// 3: the camera mist and the lens blur do not touch the date and the leak.
// 2: the date has two places, On Camera and Flip Camera.
// 1: the date no longer follows the exposure; thumbnails of portrait photos have the leak on its own side, and the date.
static std::string marks_rev(const RenderSettings& s) { return s.marks.light_identity() ? "" : "\nmarks3"; }

uint64_t film_key(uint64_t photo_id, const RenderSettings& current, int ae, std::string_view engine_stamp, OutputGamut gamut) {
    std::string bytes(8, '\0');
    for (int i = 0; i < 8; ++i) bytes[size_t(i)] = char(photo_id >> (8 * i));
    bytes += char(ae);
    bytes += gamut == OutputGamut::Oklch ? '\0' : '\1';
    bytes += engine_stamp;
    bytes += '\n';   // the stamp has none
    bytes += film_settings_text(current);
    bytes += marks_rev(current);
    return fnv1a64(bytes);
}

uint64_t standard_tag(uint64_t photo_id, const RenderSettings& shown, OutputGamut gamut, std::string_view engine_stamp) {
    std::string bytes(8, '\0');
    for (int i = 0; i < 8; ++i) bytes[size_t(i)] = char(photo_id >> (8 * i));
    bytes += '\n';
    nlohmann::json j = render_settings_json(shown);
    if (!shown.invert) j.erase("invert");   // plan 29 task 4: left out while off, so a tag made before it stays valid
    bytes += j.dump();
    bytes += '\n';
    bytes += gamut == OutputGamut::Oklch ? '\0' : '\1';
    bytes += '\n';
    bytes += engine_stamp;
    bytes += '\n';
    bytes += std::to_string(kStandardRev);
    bytes += marks_rev(shown);
    return fnv1a64(bytes);
}

std::string film_key_hex(uint64_t key) {
    char buf[17];
    std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(key));
    return buf;
}

std::string engine_stamp_of(const std::filesystem::path& data_dir) {
    namespace fs = std::filesystem;
    std::vector<std::tuple<std::string, uint64_t, int64_t>> files;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(data_dir, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code e1, e2;
        if (!it->is_regular_file(e1)) continue;
        const auto size = it->file_size(e2);
        const auto mtime = it->last_write_time(e1).time_since_epoch().count();
        if (e1 || e2) continue;
        const auto rel = it->path().lexically_relative(data_dir).generic_wstring();
        files.emplace_back(utf8_of(rel), uint64_t(size), int64_t(mtime));
    }
    std::sort(files.begin(), files.end());
    std::string text;
    for (const auto& [p, size, mtime] : files)
        text += p + '\n' + std::to_string(size) + '\n' + std::to_string(mtime) + '\n';
    return "0.1.2-r" + std::to_string(kRenderRev) + "-" + film_key_hex(fnv1a64(text));   // a fixed text, the version it once was: a new version alone makes no picture again
}

const std::string& engine_stamp() {
    static const std::string s = engine_stamp_of(data_dir());
    return s;
}

RenderSettings current_settings(const PhotoRecord& r) {
    return r.position == 0 || r.position > r.steps.size() ? r.start : r.steps[r.position - 1].settings;
}

}  // namespace otaru::app
