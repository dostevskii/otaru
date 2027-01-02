#pragma once
// The film thumbnail's key (plan 14b task 2, P14b-R4): what a thumbnail's picture depends on, hashed. No Qt, no window.
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

#include "app/edits.hpp"
#include "engine/settings.hpp"

namespace otaru::app {

// render_settings_json(current).dump() without the keys that are not in the picture: auto_exposure and ae_ev (the key's `ae` byte carries
// the switch and the photo's auto state, plan 25c P25c-R11; plan 14b: a bool), output_space (a thumbnail is always sRGB). Every other key,
// "edit" members included, is in: the test key_fields fails for a settings key that is neither in the text nor listed there.
std::string film_settings_text(const RenderSettings& current);
// FNV-1a 64 of photo_id (8 bytes, little-endian), the ae byte, the output gamut byte (the thumbs pipeline maps in it, plan 14b final
// review I2), engine_stamp and film_settings_text(current) (card_key's shape). Plan 25c (P25c-R11, R13): ae is thumb_exposure's byte 0, 1 or 2;
// 0 and 1 are the keys of the bool of before (false, true).
uint64_t film_key(uint64_t photo_id, const RenderSettings& current, int ae, std::string_view engine_stamp,
                  OutputGamut gamut = OutputGamut::Oklch);
// Plan 25c (P25c-R11): a record's current settings as a film thumbnail / Compare renders them under the switch `on`: s.auto_exposure = on,
// s.ae_ev = 0; returns the key's ae byte: 0 off, 1 on and the photo automatic (the render meters its input), 2 on and set by hand (no metering).
int thumb_exposure(RenderSettings& s, bool on);
std::string film_key_hex(uint64_t key);   // 16 lower-case hex digits
// plan 22 (R95-3): the tag of a saved Standard Preview. Every field of render_settings_json counts (ae_ev, auto_exposure, output_space too;
// "invert" only when on, plan 29 task 4, so the tags of before stay).
// kStandardRev goes up when a later plan changes the picture's bits in a way the engine stamp cannot see (the app's side).
inline constexpr int kStandardRev = 2;   // 2: plan 22c, JPEG XL files (the PNG tags do not match)
uint64_t standard_tag(uint64_t photo_id, const RenderSettings& shown, OutputGamut gamut, std::string_view engine_stamp);
// The render revision: raise it by one in any change that makes an existing record render different pixels without moving a settings key
// or a file under data/ (a shader, a mask rule). It is in engine_stamp(), so every saved film thumbnail and Standard Preview is rebuilt once.
// 1: plan 29, the brush stroke rule (existing brush masks look different).
// 2: a picture file's tone curve is undone when it is opened (JPEG, PNG, TIFF, HEIC look different).
// 3: LibRaw a8f6488f, whose colours for newer cameras (Canon R6 Mark III, Fujifilm GFX100RF and X-E5, Panasonic S1 II) are other ones.
// 4: the film exposure rounds the same way every time (expose.comp is `precise`): the last bits of every picture with a film differ.
inline constexpr int kRenderRev = 4;
// "0.1.2-r", kRenderRev, "-", and 16 hex digits of the hash of the data folder's files' relative path, size and mtime;
// calculated once per process from data_dir(). engine_stamp_of(dir) is the same for any folder (tests).
const std::string& engine_stamp();
std::string engine_stamp_of(const std::filesystem::path& data_dir);
// The record's current settings: its start at position 0 (or a position past its steps), else steps[position - 1].settings.
RenderSettings current_settings(const PhotoRecord& r);

}  // namespace otaru::app
