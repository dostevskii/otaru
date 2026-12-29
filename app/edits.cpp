#include "app/edits.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QIODevice>
#include <QLockFile>
#include <QString>
#include <QThread>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <exception>
#include <initializer_list>
#include <limits>
#include <tuple>
#include <utility>

#include "app/edits_json.hpp"
#include "app/save_file.hpp"
#include "app/strings.hpp"   // narrow, widen
#include "engine/settings_json.hpp"
#include "raw/raw_decode.hpp"

namespace otaru::app {

namespace fs = std::filesystem;
using Json = nlohmann::json;

namespace {

constexpr int kLockWaitMs = 2000;   // P9-R9: the record's QLockFile is waited for 2 s

QString qpath(const fs::path& p) { return QString::fromStdWString(p.wstring()); }

// The same photo as photo_key sees it: the path's text, the size, the time, the copy number.
bool same_photo(const PhotoRef& a, const PhotoRef& b) {
    return a.size == b.size && a.mtime_ms == b.mtime_ms && a.copy == b.copy && narrow(a.path.native()) == narrow(b.path.native());
}

[[noreturn]] void fail(const std::string& why) { throw RecordError(why); }

void only_keys(const Json& o, std::initializer_list<const char*> keys, const std::string& where) {
    if (!o.is_object()) fail(where + " is not an object");
    for (const auto& [k, v] : o.items())
        if (std::none_of(keys.begin(), keys.end(), [&](const char* x) { return k == x; }))
            fail(where + ": unknown key \"" + k + "\"");
}
const Json& member(const Json& o, const char* key) {
    const auto it = o.find(key);
    if (it == o.end()) fail(std::string("no \"") + key + "\"");
    return *it;
}
uint64_t whole(const Json& o, const char* key) {   // an integer >= 0
    const Json& v = member(o, key);
    if (!v.is_number_unsigned()) fail(std::string("\"") + key + "\" is not a whole number >= 0");
    return v.get<uint64_t>();
}
bool flag(const Json& o, const char* key) {
    const Json& v = member(o, key);
    if (!v.is_boolean()) fail(std::string("\"") + key + "\" is not true or false");
    return v.get<bool>();
}

// The file is there but could not be opened or read just now (another program holds it, a disk error): the write
// thread tries again at the next flush (review M2); load() throws it as any RecordError.
struct ReadFailed : RecordError {
    using RecordError::RecordError;
};

// The record in `file`, its photo set to p; nullopt when there is no file. ReadFailed: it is there but cannot be opened
// or read. RecordError: it cannot be understood, or it is another photo's. Read with Qt, not the C runtime: a catalog
// path whose edits\<key>.json is past MAX_PATH reads as Qt writes it (review M1); the C runtime saw no file there.
// patience: read_file's; 0 for the write thread, whose waits are counted for all records together (kFlushPatience).
std::optional<PhotoRecord> read_record(const fs::path& file, const PhotoRef& p, std::chrono::milliseconds patience = {}) {
    const std::string at = narrow(file.wstring());
    std::string why;
    const std::optional<std::string> text = read_file(file, why, patience);
    if (!text && why.empty()) return std::nullopt;
    if (!text) throw ReadFailed(at + ": " + why);
    PhotoRecord r;
    try {
        r = record_from(Json::parse(shallow_json(*text)));
    } catch (const std::exception& e) {   // RecordError, the parser's errors
        throw RecordError(at + ": " + e.what());
    }
    if (!same_photo(r.photo, p)) throw RecordError(at + ": the record of another photo, " + narrow(r.photo.path.native()));
    r.photo = p;
    return r;
}

// P10-R5: a version-1 record (plan 9) moved to version 2 in place, in the start and in each step's "d": a version-2
// grain key there is refused; (1) grain_particle_area_um2 (a number) is dropped: the amount stays at its default, the
// film's RMS; (2) grain_uniformity (three numbers) becomes grain_uniformity_offset = its middle value - 0.99 (the old
// default), not clipped (F16); (4) grain_blur 0.65 -> 0.89 and grain_blur_dye_clouds_um 1.0 -> 2.0 when the number,
// read as a double, equals the old default exactly (owner 2026-11-19: "old default -> new default"). (3) A step named
// grain_particle_area_um2 or grain_uniformity takes the new control's name. Anything else is left for the version-2
// reading to accept or refuse; only the version becomes 2.
void migrate_v1(Json& record) {
    const auto settings = [](Json& o, const std::string& where) {
        if (!o.is_object()) return;
        for (const char* k : {"grain_rms_scale", "grain_uniformity_offset"})
            if (o.contains(k)) fail(where + ": \"" + k + "\" in a version-1 record");
        if (const auto a = o.find("grain_particle_area_um2"); a != o.end()) {
            if (!a->is_number()) fail(where + ": \"grain_particle_area_um2\" is not a number");
            o.erase(a);
        }
        if (const auto u = o.find("grain_uniformity"); u != o.end()) {
            if (!u->is_array() || u->size() != 3 || !std::all_of(u->begin(), u->end(), [](const Json& x) { return x.is_number(); }))
                fail(where + ": \"grain_uniformity\" is not three numbers");
            const double offset = (*u)[1].get<double>() - 0.99;
            o.erase(u);
            o["grain_uniformity_offset"] = offset;
        }
        for (const auto& [key, old_default, new_default] :
             {std::tuple{"grain_blur", 0.65, 0.89}, std::tuple{"grain_blur_dye_clouds_um", 1.0, 2.0}})
            if (const auto v = o.find(key); v != o.end() && v->is_number() && v->get<double>() == old_default)
                *v = new_default;
    };
    if (const auto start = record.find("start"); start != record.end()) settings(*start, "start");
    if (const auto steps = record.find("steps"); steps != record.end() && steps->is_array())
        for (size_t i = 0; i < steps->size(); ++i) {
            Json& st = (*steps)[i];
            if (!st.is_object()) continue;
            if (const auto d = st.find("d"); d != st.end()) settings(*d, "step " + std::to_string(i + 1));
            if (const auto c = st.find("c"); c != st.end() && c->is_string()) {
                if (*c == "grain_particle_area_um2") *c = "grain_rms_scale";
                else if (*c == "grain_uniformity") *c = "grain_uniformity_offset";
            }
        }
    record["version"] = 2;   // what this migration produces, not kRecordVersion: then read by the version-2 rules
}

// The settings keys a version-2 record cannot hold (P11-R5): those plan 11 added with version 3.
constexpr const char* kNotInVersion2[] = {
    "scene_curve", "tone_curve", "ae_ev",
    // the 22 DIR coupler values (P11-R10, P11-R23); version 3 without them: the gammas the film's preset, the rest
    // upstream's defaults
    "dir_couplers_active", "dir_couplers_amount", "dir_inhibition_samelayer", "dir_inhibition_interlayer",
    "dir_gamma_samelayer_r", "dir_gamma_samelayer_g", "dir_gamma_samelayer_b", "dir_gamma_r_to_g", "dir_gamma_r_to_b",
    "dir_gamma_g_to_r", "dir_gamma_g_to_b", "dir_gamma_b_to_r", "dir_gamma_b_to_g", "dir_langmuir_donor_k_r",
    "dir_langmuir_donor_k_g", "dir_langmuir_donor_k_b", "dir_langmuir_receiver_k_r", "dir_langmuir_receiver_k_g",
    "dir_langmuir_receiver_k_b", "dir_diffusion_size_um", "dir_diffusion_tail_um", "dir_diffusion_tail_weight"};

// The settings keys a version-3 record cannot hold (P12-R2): the edit layer.
constexpr const char* kNotInVersion3[] = {"edit"};

// The settings keys a version-4 record cannot hold (P13-R9): the camera filter and the two development times.
constexpr const char* kNotInVersion4[] = {"camera_filter", "film_development_time", "print_development_time"};

// The settings keys a version-6 record cannot hold (P13b-R13): the paper grade.
constexpr const char* kNotInVersion6[] = {"paper_grade"};

// The settings keys a version-9 record cannot hold (P15-R5): the film marks.
constexpr const char* kNotInVersion9[] = {"marks"};

// The settings keys a version-10 record cannot hold (P15c-R3): the geometry.
constexpr const char* kNotInVersion10[] = {"geometry"};

// The settings keys a version-12 record cannot hold (P18-R9): the scene adjustments.
constexpr const char* kNotInVersion12[] = {"scene"};

// The settings keys a version-13 record cannot hold (P19-R2): the sharpening.
constexpr const char* kNotInVersion13[] = {"sharpen"};

// The settings keys a version-14 record cannot hold (P20-R8): the lens correction.
constexpr const char* kNotInVersion14[] = {"lens"};

// The settings keys a version-15 record cannot hold (P21-R2): the transform.
constexpr const char* kNotInVersion15[] = {"transform"};

// The settings keys a version-18 record cannot hold (P24-R7): the masks.
constexpr const char* kNotInVersion18[] = {"masks"};

// The settings keys a version-21 record cannot hold (plan 29): task 4's Paper Invert.
constexpr const char* kNotInVersion21[] = {"invert"};

// A record of an older `version` holding a key it cannot have (`keys`), in the start or a step's "d": RecordError.
template <size_t N>
void refuse_keys(const Json& record, const char* const (&keys)[N], int version) {
    const auto settings = [&](const Json& o, const std::string& where) {
        if (!o.is_object()) return;
        for (const char* k : keys)
            if (o.contains(k)) fail(where + ": \"" + k + "\" in a version-" + std::to_string(version) + " record");
    };
    if (const auto start = record.find("start"); start != record.end()) settings(*start, "start");
    if (const auto steps = record.find("steps"); steps != record.end() && steps->is_array())
        for (size_t i = 0; i < steps->size(); ++i)
            if (const Json& st = (*steps)[i]; st.is_object())
                if (const auto d = st.find("d"); d != st.end()) settings(*d, "step " + std::to_string(i + 1));
}

// P-N2: film None (`"film": ""`) is a version-6 value; a record of version 1 to 5 holding it is unreadable (F9), so an older
// OTARU that would only fail at render time refuses it at read time and never overwrites it.
void refuse_film_none(const Json& record, int version) {
    const auto settings = [&](const Json& o, const std::string& where) {
        if (!o.is_object()) return;
        if (const auto f = o.find("film"); f != o.end() && f->is_string() && f->get_ref<const std::string&>().empty())
            fail(where + ": \"film\" is empty in a version-" + std::to_string(version) + " record");
    };
    if (const auto start = record.find("start"); start != record.end()) settings(*start, "start");
    if (const auto steps = record.find("steps"); steps != record.end() && steps->is_array())
        for (size_t i = 0; i < steps->size(); ++i)
            if (const Json& st = (*steps)[i]; st.is_object())
                if (const auto d = st.find("d"); d != st.end()) settings(*d, "step " + std::to_string(i + 1));
}

// P21b-R8: "transform.solved" and the upright values "auto", "level", "vertical", "full" are version-17 values; an older record holding one is
// unreadable, so an older OTARU never meets them and a version-16 record that is only opened is not rewritten.
void refuse_transform_16(const Json& record, int version) {
    const auto settings = [&](const Json& o, const std::string& where) {
        if (!o.is_object()) return;
        const auto t = o.find("transform");
        if (t == o.end() || !t->is_object()) return;
        const std::string in = " in a version-" + std::to_string(version) + " record";
        if (t->contains("solved")) fail(where + ": \"transform.solved\"" + in);
        if (const auto u = t->find("upright"); u != t->end() && u->is_string() && u->get<std::string>() != "off" && u->get<std::string>() != "guided")
            fail(where + ": \"transform.upright\" is \"" + u->get<std::string>() + "\"" + in);
    };
    if (const auto start = record.find("start"); start != record.end()) settings(*start, "start");
    if (const auto steps = record.find("steps"); steps != record.end() && steps->is_array())
        for (size_t i = 0; i < steps->size(); ++i)
            if (const Json& st = (*steps)[i]; st.is_object())
                if (const auto d = st.find("d"); d != st.end()) settings(*d, "step " + std::to_string(i + 1));
}

// P20b-R3: the nine Manual and Defringe keys of "lens" are version-18 keys; an older record holding one is unreadable, so an older OTARU never meets them
// and a version-17 record that is only opened is not rewritten.
void refuse_lens_17(const Json& record, int version) {
    constexpr const char* keys[] = {"manual_distortion",   "manual_vignetting",  "manual_midpoint",   "defringe_purple", "defringe_purple_lo",
                                    "defringe_purple_hi", "defringe_green",     "defringe_green_lo", "defringe_green_hi"};
    const auto settings = [&](const Json& o, const std::string& where) {
        if (!o.is_object()) return;
        const auto l = o.find("lens");
        if (l == o.end() || !l->is_object()) return;
        for (const char* k : keys)
            if (l->contains(k)) fail(where + ": \"lens." + k + "\" in a version-" + std::to_string(version) + " record");
    };
    if (const auto start = record.find("start"); start != record.end()) settings(*start, "start");
    if (const auto steps = record.find("steps"); steps != record.end() && steps->is_array())
        for (size_t i = 0; i < steps->size(); ++i)
            if (const Json& st = (*steps)[i]; st.is_object())
                if (const auto d = st.find("d"); d != st.end()) settings(*d, "step " + std::to_string(i + 1));
}

// P25b-R11: a mask's "moire" is a version-20 key (plan 29 task 5b: its "exposure" a version-22 key); in an older record (the start's
// masks, or a step's "d": its whole list or its changed masks "m") it is unreadable, so an older OTARU never meets it and an older record
// that is only opened is not rewritten.
void refuse_mask_key(const Json& record, int version, const char* key) {
    const auto masks = [&](const Json& o, const std::string& where) {
        if (!o.is_object()) return;
        const auto m = o.find("masks");
        if (m == o.end()) return;
        const auto one = [&](const Json& mask) {
            if (mask.is_object() && mask.contains(key))
                fail(where + ": \"" + key + "\" in a version-" + std::to_string(version) + " record");
        };
        if (m->is_array()) {
            for (const Json& mask : *m) one(mask);
        } else if (m->is_object()) {
            if (const auto changed = m->find("m"); changed != m->end() && changed->is_object())
                for (const Json& mask : *changed) one(mask);   // an object's values
        }
    };
    if (const auto start = record.find("start"); start != record.end()) masks(*start, "start");
    if (const auto steps = record.find("steps"); steps != record.end() && steps->is_array())
        for (size_t i = 0; i < steps->size(); ++i)
            if (const Json& st = (*steps)[i]; st.is_object())
                if (const auto d = st.find("d"); d != st.end()) masks(*d, "step " + std::to_string(i + 1));
}

std::atomic<uint64_t> g_repairs{0};   // hold_auto_invariant's

bool breaks_auto_invariant(const RenderSettings& s) { return s.auto_exposure ? s.exposure_ev != 0 : s.ae_ev != 0; }

// P25c-R2: hold_auto_invariant without the count (version 20's move is no writer's repair)
bool hold(RenderSettings& s) {
    if (!breaks_auto_invariant(s)) return false;
    if (s.auto_exposure) {
        s.exposure_ev = std::clamp(s.exposure_ev + s.ae_ev, -20.0, 20.0);
        s.auto_exposure = false;
    }
    s.ae_ev = 0;
    return true;
}

// P25c-R12: one item (the start or a step, its "d" applied). Version 21: the photo's auto state must hold P25c-R2's invariant, else RecordError.
// Version 20 or older: moved (fact = the old auto_exposure, the switch when the item was made): exposure 0 -> automatic with its ae_ev; else set by
// hand at the exposure that item showed (x + a under the switch on, x under off).
void auto_item(RenderSettings& s, int version, const std::string& where) {
    if (version >= 21) {
        if (breaks_auto_invariant(s))
            fail(where + ": " + (s.auto_exposure ? "automatic exposure with exposure_ev " : "exposure set by hand with ae_ev ") +
                 std::to_string(s.auto_exposure ? s.exposure_ev : s.ae_ev));
        return;
    }
    if (s.exposure_ev == 0) {
        s.auto_exposure = true;
        return;
    }
    hold(s);   // fact true: x + a; fact false: x (and ae_ev 0 either way)
}

// a and b hold the same value, a float's sign of zero included (nlohmann's == takes -0.0 for 0.0, review M5), arrays
// element by element, objects key by key.
bool same_value(const Json& a, const Json& b) {
    if (a.is_number_float() && b.is_number_float())
        return a == b && std::signbit(a.get<double>()) == std::signbit(b.get<double>());
    if (a.is_array() && b.is_array()) return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), same_value);
    if (a.is_object() && b.is_object()) {   // the curves (P11-R5)
        if (a.size() != b.size()) return false;
        for (const auto& [k, v] : a.items())
            if (!b.contains(k) || !same_value(v, b.at(k))) return false;
        return true;
    }
    return a == b;
}

// Plan 11 task 5 (controller ruling 2026-11-20, record size): a step's "d" holds, for the two curves, only the channel
// objects that changed (each whole: a partial channel object stays a RecordError in render_settings_from); every other key
// is replaced as a whole, as before. Plan 12 (P12-R2): "edit" is merged the same one level deep, its keys in place of the
// channels. Plan 15c (P15c-R3): "geometry" is merged the same one level deep. Plan 15 (P15-R5): "marks" is merged two levels deep (the group, then its key: {"leak": {"amount": 2}}), the one
// object whose members are objects of single values. Plan 18 (P18-R9): "scene" is merged one level deep, plan 19 (P19-R2): "sharpen" and plan 20 (P20-R8): "lens" likewise. The reader merges these objects that deep and nothing else.
bool is_merge_key(const std::string& k) { return k == "scene_curve" || k == "tone_curve" || k == "edit" || k == "marks" || k == "geometry" || k == "scene" || k == "sharpen" || k == "lens" || k == "transform"; }
int merge_depth(const std::string& k) { return k == "marks" ? 2 : 1; }

// The members of `now` that differ from `before`, `depth` objects deep (a member of the last level is whole).
Json changed_members(const Json& before, const Json& now, int depth) {
    Json changed = Json::object();
    for (const auto& [m, c] : now.items()) {
        if (same_value(before.at(m), c)) continue;
        changed[m] = depth > 1 ? changed_members(before.at(m), c, depth - 1) : c;
    }
    return changed;
}

// `d`'s members over dst's, `depth` objects deep; an unknown one stays for the reader to refuse.
void merge_members(Json& dst, const Json& d, int depth, const std::string& k) {
    if (d.empty()) fail("\"" + k + "\" in a step's \"d\" holds no channel or key");   // what changed has one
    for (const auto& [m, c] : d.items()) {
        if (depth > 1 && c.is_object() && dst.contains(m) && dst.at(m).is_object()) merge_members(dst[m], c, depth - 1, k);
        else dst[m] = c;
    }
}

void apply_step(Json& settings, const Json& d) {
    for (const auto& [k, v] : d.items()) {
        if (k == "masks") continue;   // P24-R7: record_from puts it onto the step before's masks (masks_step_from)
        if (is_merge_key(k) && v.is_object() && settings.contains(k) && settings.at(k).is_object())
            merge_members(settings[k], v, merge_depth(k), k);
        else
            settings[k] = v;
    }
}

// render_settings_json without "masks" (P24-R7): a step's masks go by masks_step_json / masks_step_from, so no step turns every stroke into text
// and back
Json settings_json_no_masks(const RenderSettings& s) {
    if (s.masks.empty()) return render_settings_json(s);
    RenderSettings t = s;
    t.masks.clear();
    return render_settings_json(t);
}

Json meta_json(const PhotoMeta& m) { return Json::array({m.rating, int(m.flag), int(m.label)}); }

// [rating, flag, label], each a whole number in range (P14b-R9)
PhotoMeta meta_from(const Json& v, const std::string& where) {
    if (!v.is_array() || v.size() != 3 || !std::all_of(v.begin(), v.end(), [](const Json& x) { return x.is_number_integer(); }))   // a parsed file holds them unsigned, one made in memory signed
        fail(where + ": the info is not [rating, flag, label], three whole numbers");
    const int64_t r = v[0].get<int64_t>(), f = v[1].get<int64_t>(), l = v[2].get<int64_t>();
    if (r < 0 || f < 0 || l < 0 || r > 5 || f > int64_t(Flag::Reject) || l > int64_t(Label::Purple)) fail(where + ": the info is out of range");
    return {int(r), Flag(f), Label(l)};
}

}  // namespace

bool hold_auto_invariant(RenderSettings& s) {
    const RenderSettings before = s;
    if (!hold(s)) return false;
    ++g_repairs;
    std::fprintf(stderr, "otaru: auto exposure entry repaired (automatic=%d exposure_ev=%g ae_ev=%g -> set by hand at %g)\n",
                 int(before.auto_exposure), before.exposure_ev, before.ae_ev, s.exposure_ev);   // review M2: never silent
    return true;
}

uint64_t auto_invariant_repairs() { return g_repairs; }

Json record_json(const PhotoRecord& r) {
    Json start = render_settings_json(r.start);
    if (!r.start.invert) start.erase("invert");   // plan 29 task 4: no key while off (a step's "d" holds it when it changes)
    Json steps = Json::array();
    Json before = settings_json_no_masks(r.start);
    const RenderSettings* settings_before = &r.start;
    PhotoMeta meta_before = r.start_meta;
    for (const HistoryStep& st : r.steps) {
        Json now = settings_json_no_masks(st.settings);
        Json d = Json::object();
        for (const auto& [k, v] : now.items()) {
            if (same_value(before.at(k), v)) continue;
            if (is_merge_key(k)) {   // only the channels or keys that changed
                d[k] = changed_members(before.at(k), v, merge_depth(k));
            } else {
                d[k] = v;
            }
        }
        if (Json m = masks_step_json(settings_before->masks, st.settings.masks); !m.is_null()) d["masks"] = std::move(m);   // P24-R7
        settings_before = &st.settings;
        Json step{{"c", st.control}, {"n", st.nudge}, {"d", std::move(d)}};
        if (st.lib != 0) step["lib"] = st.lib;   // P14-R4: absent = an ordinary step
        if (!(st.meta == meta_before)) step["m"] = meta_json(st.meta);   // P14b-R9: absent = as the step before
        meta_before = st.meta;
        steps.push_back(std::move(step));
        before = std::move(now);
    }
    Json out{{"version", kRecordVersion}, {"rev", r.rev},           {"path", narrow(r.photo.path.native())},
             {"size", r.photo.size},      {"mtime_ms", r.photo.mtime_ms}, {"start", start},
             {"steps", std::move(steps)}, {"position", r.position}, {"folded", r.folded}};
    if (!(r.start_meta == PhotoMeta{})) out["meta"] = meta_json(r.start_meta);   // P14b-R9: absent = the default
    if (r.photo.copy != 0) out["copy"] = r.photo.copy;   // P16-R5: a virtual copy's record only
    return out;
}

PhotoRecord record_from(const Json& j) {
    try {
        only_keys(j, {"version", "rev", "path", "size", "mtime_ms", "start", "steps", "position", "folded", "meta", "copy"}, "the record");
        const Json& version = member(j, "version");
        if (!version.is_number_integer() || version < 1 || version > kRecordVersion)
            fail("version " + version.dump() + ", this OTARU reads versions 1 to " + std::to_string(kRecordVersion));
        if (version == 1) {   // moved in memory only (P10-R5), then read as version 2
            Json moved = j;
            migrate_v1(moved);
            return record_from(moved);
        }
        if (version == 2) refuse_keys(j, kNotInVersion2, 2);   // otherwise read as version 5: a missing key is its default (P11-R5)
        if (version <= 3) refuse_keys(j, kNotInVersion3, version);   // a version 1 was moved to 2 above, and comes back here
        if (version <= 4) refuse_keys(j, kNotInVersion4, version);   // P13-R9; otherwise read as version 6: a missing key is its default
        if (version <= 5) refuse_film_none(j, int(version));         // P-N2
        if (version <= 6) refuse_keys(j, kNotInVersion6, int(version));   // P13b-R13; otherwise read as version 7: a missing key is "2"
        if (version <= 9) refuse_keys(j, kNotInVersion9, int(version));   // P15-R5; otherwise read as version 10: a missing key is the default
        if (version <= 10) refuse_keys(j, kNotInVersion10, int(version));   // P15c-R3; otherwise read as version 11: a missing key is the default
        if (version <= 12) refuse_keys(j, kNotInVersion12, int(version));   // P18-R9
        if (version <= 13) refuse_keys(j, kNotInVersion13, int(version));   // P19-R2
        if (version <= 14) refuse_keys(j, kNotInVersion14, int(version));   // P20-R8; otherwise read as version 15: a missing key is the default (lens: on)
        if (version <= 15) refuse_keys(j, kNotInVersion15, int(version));   // P21-R2; otherwise read as version 16: a missing key is the default (no transform)
        if (version <= 16) refuse_transform_16(j, int(version));   // P21b-R8; otherwise read as version 17: a missing "solved" is {}
        if (version <= 17) refuse_lens_17(j, int(version));   // P20b-R3; otherwise read as version 18: a missing Manual or Defringe key is neutral
        if (version <= 18) refuse_keys(j, kNotInVersion18, int(version));   // P24-R7; otherwise read as version 19: no "masks" is no mask
        if (version <= 19) refuse_mask_key(j, int(version), "moire");   // P25b-R11; otherwise read as version 20: no "moire" is 0
        if (version <= 21) refuse_keys(j, kNotInVersion21, int(version));   // plan 29; otherwise read as version 22: no "invert" is off
        if (version <= 21) refuse_mask_key(j, int(version), "exposure");   // plan 29 task 5b; otherwise no mask "exposure" is 0
        if (version <= 11 && j.contains("copy")) fail("\"copy\" in a version-" + std::to_string(version.get<int>()) + " record");   // P16-R5
        if (version <= 8 && j.contains("meta")) fail("\"meta\" in a version-" + std::to_string(version.get<int>()) + " record");   // P14b-R9
        PhotoRecord r;
        r.rev = whole(j, "rev");
        const Json& path = member(j, "path");
        if (!path.is_string()) fail("\"path\" is not text");
        r.photo.path = fs::path(widen(path.get_ref<const std::string&>()));
        r.photo.size = whole(j, "size");
        const Json& t = member(j, "mtime_ms");
        if (!t.is_number_integer() ||
            (t.is_number_unsigned() && t.get<uint64_t>() > uint64_t(std::numeric_limits<int64_t>::max())))
            fail("\"mtime_ms\" is not a whole number");
        r.photo.mtime_ms = t.get<int64_t>();
        if (const auto c = j.find("copy"); c != j.end()) {   // P16-R5
            if (!c->is_number_integer() || c->get<int64_t>() < 1 || c->get<int64_t>() > std::numeric_limits<uint32_t>::max())   // a file parses unsigned, one made in memory signed
                fail("\"copy\" is not a whole number >= 1");
            r.photo.copy = uint32_t(c->get<int64_t>());
        }
        if (const auto m = j.find("meta"); m != j.end()) r.start_meta = meta_from(*m, "start");
        Json start = member(j, "start");
        // P11-R5, P11-R21: a start without "auto_exposure" (a record made by hand) reads it off, whatever the version;
        // RenderSettings{} has it on.
        if (start.is_object() && !start.contains("auto_exposure")) start["auto_exposure"] = false;
        r.start = render_settings_from(start, "start");
        if (version <= 9) r.start.marks.leak.seed = leak_seed_of(r.photo);   // P15-R5: an old record has no marks; the photo's own seed, read only (the steps inherit it)
        const Json& steps = member(j, "steps");
        if (!steps.is_array()) fail("\"steps\" is not a list");
        if (steps.size() > History::kMaxSteps)
            fail(std::to_string(steps.size()) + " steps, more than " + std::to_string(History::kMaxSteps));
        PhotoMeta meta = r.start_meta;   // each step's "m" replaces the one before
        Json settings = settings_json_no_masks(r.start);   // each step's "d" goes onto the step before
        std::vector<Mask> masks = r.start.masks;   // P24-R7: and its "masks" onto these, the strokes kept by pointer
        const bool remeter = version <= 22 && raw::is_image_file(r.photo.path);   // version 23
        const auto item = [&](RenderSettings& s, const std::string& where) {
            auto_item(s, int(version), where);
            if (remeter && s.auto_exposure) s.ae_ev = 0;
        };
        item(r.start, "start");   // P25c-R12: after `settings` is taken, so the steps' "d" go onto the start as read
        for (const Json& st : steps) {
            const std::string where = "step " + std::to_string(r.steps.size() + 1);
            only_keys(st, {"c", "n", "d", "lib", "m"}, where);
            if (version <= 8 && st.contains("m")) fail(where + ": \"m\" in a version-" + std::to_string(version.get<int>()) + " record");   // P14b-R9
            if (const auto m = st.find("m"); m != st.end()) meta = meta_from(*m, where);
            const Json& c = member(st, "c");
            const Json& d = member(st, "d");
            if (!c.is_string()) fail(where + ": \"c\" is not text");
            if (!d.is_object()) fail(where + ": \"d\" is not an object");
            uint64_t lib = 0;
            if (const auto l = st.find("lib"); l != st.end()) {   // P14-R4
                if (version <= 7) fail(where + ": \"lib\" in a version-" + std::to_string(version.get<int>()) + " record");
                if (!l->is_number_unsigned() || l->get<uint64_t>() == 0) fail(where + ": \"lib\" is not a whole number >= 1");
                lib = l->get<uint64_t>();
            }
            apply_step(settings, d);   // an unknown key stays in and render_settings_from refuses it
            if (const auto mk = d.find("masks"); mk != d.end()) masks = masks_step_from(masks, *mk, where);
            RenderSettings s = render_settings_from(settings, where);
            item(s, where);   // P25c-R12: after its "d"; `settings` stays as read, the next "d" goes onto it
            s.masks = masks;
            r.steps.push_back({c.get<std::string>(), std::move(s), flag(st, "n"), {}, lib, meta});
        }
        const uint64_t position = whole(j, "position");
        if (position > r.steps.size()) fail("position " + std::to_string(position) + " past the last step");
        r.position = size_t(position);
        r.folded = flag(j, "folded");
        return r;
    } catch (const RecordError&) {
        throw;
    } catch (const std::exception& e) {   // nlohmann's, render_settings_from's std::runtime_error
        throw RecordError(e.what());
    }
}

EditStore::EditStore(fs::path dir, std::function<void()> before_commit)
    : dir_(std::move(dir)), before_commit_(std::move(before_commit)) {
    // A QThread, not a std::thread: a plain thread that used QSaveFile becomes a Qt "adopted" thread, and its end then
    // took ~680 ms on the UI thread's join (measured, plan 9 task 7). Nothing leaves a lambda Qt calls: write() catches
    // its own throws; one elsewhere in run() (bad_alloc) ends the thread, and flush() then stops waiting for it.
    thread_.reset(QThread::create([this] {
        try {
            run();
        } catch (...) {
        }
        {
            std::lock_guard lk(mu_);
            ended_ = true;
        }
        cv_.notify_all();
    }));
    thread_->start();
}

EditStore::~EditStore() {
    flush();
    {
        std::lock_guard lk(mu_);
        stop_ = true;
    }
    cv_.notify_all();
    thread_->wait();
}

std::optional<PhotoRecord> EditStore::load(const PhotoRef& p) {
    const std::string key = photo_key(p);
    std::lock_guard lk(mu_);
    if (const auto it = queue_.find(key); it != queue_.end()) {
        if (!same_photo(it->second.record->photo, p))   // a 64-bit key shared by two photos (P9-R4)
            throw RecordError(key + ".json: the record of another photo, " + narrow(it->second.record->photo.path.native()));
        return *it->second.record;
    }
    std::optional<PhotoRecord> r = read_record(dir_ / (key + ".json"), p, kSavePatience);   // RecordError: nothing remembered. Another program may be saving it (plan 33)
    // Nothing of this photo is queued, so no write of it is under way: what the file is now is what the next write
    // must find (F2).
    if (r) known_[key] = r->rev;
    else known_.erase(key);
    return r;
}

void EditStore::save(PhotoRecord r) {
    // P25c-R2 (plan 25c task 2): an item breaking the invariant is queued repaired, so version 21 always reads the record back (its history kept)
    hold_auto_invariant(r.start);
    for (HistoryStep& st : r.steps) hold_auto_invariant(st.settings);
    const std::string key = photo_key(r.photo);
    auto record = std::make_shared<const PhotoRecord>(std::move(r));
    {
        std::lock_guard lk(mu_);
        queue_[key] = Entry{std::move(record), State::Waiting};
    }
    cv_.notify_all();
}

bool EditStore::rekey(const PhotoRef& from, const PhotoRef& to) {
    flush();   // both photos' queues: what is waiting is on disk (or stays queued, refused / failed)
    const std::string kf = photo_key(from), kt = photo_key(to);
    std::lock_guard lk(mu_);
    // a photo's record: its queue entry first, then its file (RecordError when it cannot be read)
    const auto current = [&](const std::string& key, const PhotoRef& p) -> std::optional<PhotoRecord> {
        if (const auto it = queue_.find(key); it != queue_.end()) {
            if (!same_photo(it->second.record->photo, p))
                throw RecordError(key + ".json: the record of another photo, " + narrow(it->second.record->photo.path.native()));
            return *it->second.record;
        }
        std::optional<PhotoRecord> r = read_record(dir_ / (key + ".json"), p);
        if (r) known_[key] = r->rev;
        else known_.erase(key);
        return r;
    };
    std::optional<PhotoRecord> rf = current(kf, from);
    const std::optional<PhotoRecord> rt = current(kt, to);
    if (!rf) return rt.has_value();   // nothing to move; `to` there = done before
    rf->photo = to;
    if (rt) {   // both: the same content means the move was written and `from` not yet removed
        const auto content = [](PhotoRecord r) {
            r.rev = 0;
            return record_json(r);
        };
        if (content(*rf) != content(*rt)) throw std::logic_error(kt + ".json: another record is there already");
    }
    if (!rt || !QFile::exists(qpath(dir_ / (kt + ".json")))) {   // final review M7: `to` equal only in the queue (refused or failed there) is written first too
        const Written w = write(kt, *rf, std::nullopt);   // no file for `to`: a new file
        if (!w.error.empty()) throw std::runtime_error(w.error);
        known_[kt] = w.rev;
    }
    // `from` goes: its file under its record lock (a write holding it is waited for), then whatever of it is queued
    const fs::path file = dir_ / (kf + ".json");
    QLockFile lock(qpath(file) + QStringLiteral(".lock"));
    if (!lock.tryLock(kLockWaitMs)) throw std::runtime_error(narrow(file.wstring()) + ": its lock is held by another program");
    if (QFile f(qpath(file)); f.exists() && !f.remove()) throw std::runtime_error(narrow(file.wstring()) + ": cannot be removed: " + f.errorString().toStdString());
    queue_.erase(kf);
    known_.erase(kf);
    return true;
}

bool EditStore::any_record() {
    {
        std::lock_guard lk(mu_);
        if (!queue_.empty()) return true;
    }
    std::error_code ec;
    for (fs::directory_iterator it(dir_, ec), end; !ec && it != end; it.increment(ec))
        if (it->path().extension() == L".json") return true;   // not <key>.json.lock or the temp file beside it
    return false;
}

void EditStore::flush() {
    std::unique_lock lk(mu_);
    for (auto& [key, e] : queue_)
        if (e.state == State::Failed) e.state = State::Waiting;   // once more: the disk may take it now
    cv_.notify_all();
    cv_.wait(lk, [&] { return ended_ || (!busy_ && !waiting()); });
}

bool EditStore::waiting() const {
    return std::any_of(queue_.begin(), queue_.end(), [](const auto& kv) { return kv.second.state == State::Waiting; });
}

void EditStore::run() {
    std::unique_lock lk(mu_);
    for (;;) {
        cv_.wait(lk, [&] { return stop_ || waiting(); });
        // ponytail: Waiting entries in key order, not oldest first: with a slow disk and a held arrow key (one photo
        // saved again every few ms) another photo's write can wait until the queue next goes idle. Upgrade: an
        // insertion counter per entry, oldest first.
        const auto it = std::find_if(queue_.begin(), queue_.end(),
                                     [](const auto& kv) { return kv.second.state == State::Waiting; });
        if (it == queue_.end()) return;   // stop_, nothing waiting
        const std::string key = it->first;
        const std::shared_ptr<const PhotoRecord> record = it->second.record;   // a copy to write: the queue keeps its own
        const auto k = known_.find(key);
        const std::optional<uint64_t> known = k == known_.end() ? std::nullopt : std::optional<uint64_t>(k->second);
        busy_ = true;
        lk.unlock();
        const Written w = write(key, *record, known, std::min(patience_, kSavePatience));
        lk.lock();
        if (w.error.empty()) known_[key] = w.rev;
        else patience_ = std::max(patience_ - w.waited, std::chrono::milliseconds(0));
        if (const auto e = queue_.find(key); e != queue_.end() && e->second.record == record) {   // nothing newer came
            if (w.error.empty()) queue_.erase(e);
            else e->second.state = w.refused ? State::Refused : State::Failed;
        }
        if (patience_ < kFlushPatience && std::ranges::all_of(queue_, [](const auto& kv) { return kv.second.state == State::Refused; }))
            patience_ = kFlushPatience;   // everything that can be written is
        if (!w.error.empty() && on_error) {   // busy_ still set: flush() returns only after the report
            const auto report = on_error;
            lk.unlock();
            try {   // the photo's file name first: a report that comes after a switch says whose (Task 8 review M3)
                report(widen(narrow(record->photo.path.filename().native()) + ": " + w.error));
            } catch (...) {
            }
            lk.lock();
        }
        busy_ = false;
        cv_.notify_all();
    }
}

EditStore::Written EditStore::write(const std::string& key, const PhotoRecord& r, std::optional<uint64_t> known, std::chrono::milliseconds patience) const {
    const fs::path file = dir_ / (key + ".json");
    const std::string at = narrow(file.wstring());
    try {
        // edits\ at the first write, one level: never the catalog folder above it. Qt, for paths past MAX_PATH.
        if (const QString d = qpath(dir_); !QFileInfo::exists(d) && !QDir().mkdir(d))
            return {0, at + ": its folder cannot be made"};
        // Held while the file is checked and replaced. Qt's default stale time (30 s) stands: a write holds it for
        // milliseconds, and a lock left by a process that ended is taken over at once.
        QLockFile lock(qpath(file) + QStringLiteral(".lock"));
        if (!lock.tryLock(kLockWaitMs))
            return {0, at + (lock.error() == QLockFile::LockFailedError ? ": its lock is held by another program"
                                                                        : ": its lock file cannot be made")};
        std::optional<PhotoRecord> old;
        try {
            old = read_record(file, r.photo);
        } catch (const ReadFailed& e) {
            return {0, e.what()};   // Failed, tried again at the next flush (review M2)
        } catch (const RecordError& e) {
            return {0, std::string(e.what()) + " (not overwritten)", true};
        }
        // The file must be as this store last saw it (F2): the same rev, or still no file.
        if (old ? old->rev != known.value_or(0) : known.has_value())
            return {0, at + ": " + narrow(kEditsOtherWindow), true};
        const uint64_t rev = (old ? old->rev : 0) + 1;
        Json j = record_json(r);
        j["rev"] = rev;
        const std::string text = j.dump();
        if (before_commit_) before_commit_();
        // A temp file beside it (<key>.json.XXXXXX, a new random name each time), renamed over it at commit: a crash
        // leaves the old record or the new one, never half of one.
        if (const Saved s = save_file(file, text, patience); !s.ok()) return {0, at + ": " + s.why, false, s.waited};
        return {rev, {}};
    } catch (const std::exception& e) {
        return {0, at + ": " + e.what()};
    }
}

}  // namespace otaru::app
