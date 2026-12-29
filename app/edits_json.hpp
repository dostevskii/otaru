#pragma once
// A per-photo record as JSON (plan 9 P9-R9). Only edits.cpp, otaru-mcp and the tests include this (F16): edits.hpp, which the
// window includes, stays without nlohmann.
#include <nlohmann/json.hpp>

#include "app/edits.hpp"

namespace otaru::app {

// {"version":3,"rev","path","size","mtime_ms","start":{every setting},"steps":[{"c":control,"n":nudge,"d":{only the
// settings that differ from the step before}}],"position","folded"}. The path in UTF-8, an unpaired surrogate as
// U+FFFD (photo_key's text). Plan 11: for "scene_curve" and "tone_curve" a step's "d" holds only the channel objects that
// differ from the step before ("rgb", "luma", "red", "green", "blue"), each whole with every key; the reader merges those
// two objects one channel deep (plan 12: "edit" likewise, plan 15: "marks" two levels deep, plan 15c: "geometry" and plan 18: "scene" and plan 19: "sharpen" and plan 20: "lens" one level deep) onto the step before (every other key is replaced as a whole); a partial channel object,
// an unknown channel or an empty curve object is a RecordError.
nlohmann::json record_json(const PhotoRecord& r);
// RecordError for anything but exactly that shape (F9): a missing or unknown key, "version" not 1..kRecordVersion, a
// wrong type, an unknown settings key (start or a step's "d"), a broken curve (check_curves), more than
// History::kMaxSteps steps, "position" past the last step. The steps' `at` is {}. Version 1 (plan 9) has the same shape
// with the grain keys grain_particle_area_um2 and grain_uniformity in place of grain_rms_scale and
// grain_uniformity_offset; it is moved to version 2 in the returned record (P10-R5, edits.cpp migrate_v1), and a
// version-2 key in it is a RecordError. Version 2 (plan 10) is read as version 3 with the plan-11 keys missing (their
// defaults); one of them in it is a RecordError (P11-R5). Version 4 (plan 12) has no camera_filter, film_development_time or
// print_development_time, read as their defaults; one of them in a version-4 or older record is a RecordError (P13-R9). A start without "auto_exposure" reads it off (P11-R21).
PhotoRecord record_from(const nlohmann::json& j);

}  // namespace otaru::app
