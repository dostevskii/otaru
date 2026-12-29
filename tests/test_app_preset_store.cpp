// app_preset_store (plan 14c task 2, P14c-R3, R4, P14c-R0): presets.json, the PresetStore, and the list steps (new, rename, delete) that undo and
// redo go through. Pure, no window. argv[1] is a scratch folder under the build folder: the user's presets.json is never touched.
#define NOMINMAX
#include <functional>
#include <windows.h>

#include <QByteArray>
#include <QFile>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "app/controls.hpp"
#include "app/copy_settings.hpp"
#include "app/library_steps.hpp"
#include "app/presets.hpp"
#include "engine/curves.hpp"
#include "engine/edit_layer.hpp"
#include "engine/mask.hpp"
#include "engine/settings_json.hpp"
#include "tests/check.hpp"

using namespace otaru;
using namespace otaru::app;
using nlohmann::json;
namespace fs = std::filesystem;

namespace {

fs::path g_dir;

constexpr CopyMask bit(CopyGroup g) { return CopyMask(1) << unsigned(g); }

fs::path fresh(const char* name) {
    const fs::path d = g_dir / name;
    std::error_code ec;
    fs::remove_all(d, ec);
    fs::create_directories(d);
    return d / "presets.json";
}

std::string slurp(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void spit(const fs::path& p, const std::string& text) {
    std::ofstream out(p, std::ios::binary);
    out << text;
}

template <class F>
bool throws(F f) {
    try {
        f();
    } catch (const std::exception&) {
        return true;
    }
    return false;
}
template <class E, class F>
bool throws_as(F f) {
    try {
        f();
    } catch (const E&) {
        return true;
    } catch (...) {
    }
    return false;
}

const json& at_key(const json& j, const std::string& key) {
    if (key.starts_with("geometry.")) return j.at("geometry").at(key.substr(9));
    if (key.starts_with("scene.")) return j.at("scene").at(key.substr(6));   // plan 18
    if (key.starts_with("sharpen.")) return j.at("sharpen").at(key.substr(8));   // plan 19
    if (key.starts_with("lens.")) return j.at("lens").at(key.substr(5));   // plan 20
    if (key.starts_with("transform.")) return j.at("transform").at(key.substr(10));   // plan 21
    if (key.starts_with("marks.")) return j.at("marks").at(key.substr(6, key.find('.', 6) - 6)).at(key.substr(key.find('.', 6) + 1));
    if (key == "masks" && !j.contains("masks")) {   // plan 24 (P24-R7): no key is the empty list
        static const json none = json::array();
        return none;
    }
    return key.starts_with("edit.") ? j.at("edit").at(key.substr(5)) : j.at(key);
}

// The keys a preset's settings object holds, as copy_group_keys writes them: "edit.<key>", "marks.<group>.<key>", else the key.
std::set<std::string> held_keys(const json& st) {
    std::set<std::string> held;
    for (const auto& [k, v] : st.items()) {
        if (k == "edit")
            for (const auto& [ek, ev] : v.items()) held.insert("edit." + ek);
        else if (k == "marks")
            for (const auto& [g, o] : v.items())
                for (const auto& [mk, mv] : o.items()) held.insert("marks." + g + "." + mk);
        else if (k == "geometry")
            for (const auto& [gk, gv] : v.items()) held.insert("geometry." + gk);
        else if (k == "scene")
            for (const auto& [sk, sv] : v.items()) held.insert("scene." + sk);   // plan 18
        else if (k == "sharpen")
            for (const auto& [sk, sv] : v.items()) held.insert("sharpen." + sk);   // plan 19
        else if (k == "lens")
            for (const auto& [lk, lv] : v.items()) held.insert("lens." + lk);   // plan 20
        else if (k == "transform")
            for (const auto& [tk, tv] : v.items()) held.insert("transform." + tk);   // plan 21
        else
            held.insert(k);
    }
    return held;
}

// Every key of every group changed from RenderSettings{}'s, and the three never-copied ones too (as test_app_copy_settings).
RenderSettings all_changed() {
    RenderSettings s;
    s.film = "kodak_ektar_100";
    s.print = "kodak_supra_endura";
    s.scan_film = true;
    s.auto_exposure = true;
    s.ae_ev = 1.5;
    s.grain_seed = 77;
    s.exposure_ev = 1;
    s.film_exposure_ev = 2;
    s.camera_filter = "hoya_r1";
    s.paper_grade = "4";
    s.film_development_time = 9;
    s.print_development_time = 7;
    s.dir_couplers_active = false;
    s.dir_couplers_amount = 1.5;
    s.dir_inhibition_samelayer = s.dir_inhibition_interlayer = 1.5;
    double g = 0.1;
    for (const auto& [key, field] : kDirGammaSettings) s.*field = (g += 0.05);
    s.dir_langmuir_donor_k_r = s.dir_langmuir_donor_k_g = s.dir_langmuir_donor_k_b = 2;
    s.dir_langmuir_receiver_k_r = s.dir_langmuir_receiver_k_g = s.dir_langmuir_receiver_k_b = 2;
    s.dir_diffusion_size_um = 30;
    s.dir_diffusion_tail_um = 300;
    s.dir_diffusion_tail_weight = 0.1;
    s.print_exposure = 1.5;
    s.y_filter_shift = 10;
    s.m_filter_shift = 20;
    s.output_space = "Display P3";
    s.spatial_effects = false;
    s.film_format_mm = 120;
    s.halation_active = false;
    s.halation_amount = s.halation_spatial_scale = 2;
    s.boost_ev = 1;
    s.boost_range = 0.5;
    s.protect_ev = 5;
    s.lens_blur_um = 5;
    s.scanner_lens_blur = 1;
    s.unsharp_sigma = s.unsharp_amount = 0.5;
    s.stochastic_effects = false;
    s.grain_active = false;
    s.grain_rms_scale = 2;
    s.grain_uniformity_offset = 0.1;
    s.grain_blur = 1;
    s.grain_blur_dye_clouds_um = 3;
    s.glare_active = false;
    s.glare_percent = 0.1;
    s.glare_roughness = 0.5;
    s.glare_blur = 1;
    s.wb_custom = true;
    s.wb_temperature_k = 5000;
    s.wb_tint = 10;
    for (MistSettings* m : {&s.mist, &s.enlarger_mist}) {
        m->active = true;
        m->family = "pro_mist";
        m->strength = 1;
        m->spatial_scale = 2;
        m->halo_warmth = 0.5;
    }
    s.scene_curve.rgb.points = {{0, 0}, {0.5, 0.6}, {1, 1}};
    s.tone_curve.luma.points = {{0, 0}, {0.4, 0.3}, {1, 1}};
    for (const EditNumber& n : edit_numbers()) *edit_number(s.edit, n.key) = n.min + (n.max - n.min) * 0.3;
    PointColor p;
    p.rgb = {0.5, 0.4, 0.3};
    p.hue = 10;
    s.edit.points.push_back(p);
    s.marks = {{"film35", 0.1}, {true, "dd_mm_yy", "af600_qd", "tl", 2, 5}, {true, "bands", 2.5, 1.5, 7}};   // P15-R5 (leak.seed 7: never carried)
    s.geometry = {1, true, 7.5, 0.4, 0.6, 0.5, 0.5};   // plan 15c: a preset never holds it (P15c-R9)
    for (const SceneNumber& n : scene_numbers()) *scene_number(s.scene, n.key) = n.min + (n.max - n.min) * 0.3;   // plan 18: Calibration, Basic and Grain hold it
    for (const SceneNumber& n : sharpen_numbers()) *sharpen_number(s.sharpen, n.key) = n.min + (n.max - n.min) * 0.3;   // plan 19: the Detail group holds it
    s.lens = {false, false, 60, 40, 25, -15, 70, {6, 20, 50, 4, 30, 80}};   // plan 20 (and 20b): the Lens group holds it (a preset may, when the user picks it)
    s.transform = {Upright::Guided, {{{0.1, 0.2}, {0.3, 0.9}}}, {1.5, 0.1, -0.05, 0.2}, 10, -20, 2.5, 30, 120, 5, -5, true};   // plan 21: the Transform group likewise
    return s;
}

bool is_hex16(const std::string& id) {
    return id.size() == 16 && std::all_of(id.begin(), id.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

void test_roundtrip() {
    const fs::path f = fresh("roundtrip");
    RenderSettings s = all_changed();
    {
        PresetStore st(f);
        CHECK(st.list().empty() && st.writable());
        const Preset& p = st.add(L"Warm", look_mask(), s);
        CHECK(p.name == L"Warm" && p.groups == look_mask() && is_hex16(p.id));
    }
    PresetStore again(f);
    CHECK_EQ(again.list().size(), size_t(1));
    const Preset& p = again.list()[0];
    CHECK(p.name == L"Warm" && p.groups == look_mask() && is_hex16(p.id));
    // the file: version 1, the groups' ids as app.json writes them, settings only the groups' keys
    const json j = json::parse(slurp(f));
    CHECK_EQ(j.at("version").get<int>(), 1);
    CHECK(j.at("presets").at(0).at("groups") == json(ids_of(look_mask())));
    CHECK(j.at("presets").at(0).at("settings").is_object());
    std::set<std::string> allowed;
    for (size_t g = 0; g < kCopyGroups; ++g)
        if (look_mask() & bit(CopyGroup(g)))
            for (const std::string& k : copy_group_keys(CopyGroup(g))) allowed.insert(k);
    const json st = json::parse(p.settings_json);
    const json full = render_settings_json(s);
    const std::set<std::string> held = held_keys(st);
    CHECK(held == allowed);
    for (const std::string& k : allowed) CHECK(at_key(st, k) == at_key(full, k));
    // an add with the same text again is equal after another reopen (no drift)
    PresetStore third(f);
    CHECK(third.list() == again.list());
}

void test_never_carried() {
    const fs::path f = fresh("never");
    RenderSettings s = all_changed();   // auto_exposure true, ae_ev 1.5, grain_seed 77
    PresetStore st(f);
    const CopyMask every = (CopyMask(1) << kCopyGroups) - 1;
    const Preset p = st.add(L"All", every & ~bit(CopyGroup::Exposure), s);   // plan 25c: the Exposure group carries AE (preset_auto)
    const std::string text = slurp(f);
    for (const std::string& k : copy_never_keys()) CHECK(text.find("\"" + k + "\"") == std::string::npos);
    CHECK(p.settings_json.find("auto_exposure") == std::string::npos && p.settings_json.find("ae_ev") == std::string::npos &&
          p.settings_json.find("grain_seed") == std::string::npos && p.settings_json.find("\"seed\"") == std::string::npos);
    const RenderSettings src = st.source_of(p);
    const RenderSettings def = app_default_settings();
    CHECK(src.auto_exposure == def.auto_exposure && src.ae_ev == def.ae_ev && src.grain_seed == def.grain_seed);
    CHECK(src.marks.leak.seed == def.marks.leak.seed && src.marks.leak.amount == 2.5 && src.marks.leak.kind == "bands");   // light_leak: its keys, not the seed
    RenderSettings target = app_default_settings();
    target.auto_exposure = true;
    target.ae_ev = -0.75;
    target.grain_seed = 4242;
    target.marks.leak.seed = 31;
    const RenderSettings out = paste_settings(target, src, p.groups);
    CHECK(out.auto_exposure == true && out.grain_seed == 4242 && out.marks.leak.seed == 31);
    CHECK(out.ae_ev == 0);   // plan 25c (P25c-R10): the film changed (Film & paper without Exposure) on an automatic photo: metered again
}

// plan 25c (P25c-R10): a preset with the Exposure group holds the photo's auto state and the slider's value; an old preset without
// "auto_exposure" reads as record rule R12 does (final review I2): "exposure_ev" 0 is automatic, anything else set by hand, so the invariant P25c-R2 holds
void test_preset_auto() {
    std::cout << "preset_auto\n";
    const fs::path f = fresh("preset_auto");
    PresetStore st(f);
    RenderSettings a = app_default_settings();
    a.auto_exposure = true;
    a.ae_ev = 0.9;
    const json ja = json::parse(st.add(L"Auto", bit(CopyGroup::Exposure), a).settings_json);
    CHECK(ja.value("auto_exposure", json()) == true && ja.value("exposure_ev", json()) == 0.0 && ja.value("ae_ev", json()) == 0.9);
    RenderSettings u = app_default_settings();
    u.auto_exposure = false;
    u.exposure_ev = 0.7;
    const json ju = json::parse(st.add(L"Hand", bit(CopyGroup::Exposure), u).settings_json);
    CHECK(ju.value("auto_exposure", json()) == false && ju.value("exposure_ev", json()) == 0.7 && ju.value("ae_ev", json()) == 0.0);
    const fs::path g = fresh("preset_auto_old");
    spit(g, R"({"version":1,"presets":[{"id":"00000000000000a1","name":"Old","groups":["exposure"],"settings":{"exposure_ev":0.5}}]})");
    PresetStore old(g);
    CHECK_EQ(old.list().size(), size_t(1));
    if (!old.list().empty()) {
        const RenderSettings src = old.source_of(old.list()[0]);
        CHECK(src.auto_exposure == false && src.exposure_ev == 0.5 && src.ae_ev == 0);
    }
    const fs::path z = fresh("preset_auto_old_zero");
    spit(z, R"({"version":1,"presets":[{"id":"00000000000000a2","name":"Old0","groups":["exposure"],"settings":{"exposure_ev":0}}]})");
    PresetStore old0(z);
    CHECK_EQ(old0.list().size(), size_t(1));
    if (!old0.list().empty()) {
        const RenderSettings src = old0.source_of(old0.list()[0]);
        CHECK(src.auto_exposure == true && src.exposure_ev == 0 && src.ae_ev == 0);
    }
}

// P15-R6: a presets.json saved by 14c (groups of the first twelve ids, no "marks") loads and applies as it did; a preset with "light_leak" saves
// its keys without the seed, and the three new ids round-trip.
void test_marks_groups() {
    const fs::path f = fresh("marks");
    const std::string old_file = R"({"version":1,"presets":[
      {"id":"aaaaaaaaaaaaaaaa","name":"Old","groups":["film_paper","grain","color_grading"],"settings":{"film":"kodak_ektar_100","grain_active":false,"edit":{"blending":70}}}]})";
    spit(f, old_file);
    {
        PresetStore st(f);
        CHECK_EQ(st.list().size(), size_t(1));
        const Preset& p = st.list()[0];
        CHECK(p.groups == (bit(CopyGroup::FilmPaper) | bit(CopyGroup::Grain) | bit(CopyGroup::ColorGrading)));
        RenderSettings target = app_default_settings();
        target.marks.border.style = "white";   // a 14c preset never touches the marks
        target.marks.leak.seed = 9;
        const RenderSettings out = paste_settings(target, st.source_of(p), p.groups);
        CHECK(out.film == "kodak_ektar_100" && !out.grain_active && out.edit.blending == 70 && out.marks == target.marks);
        CHECK(slurp(f) == old_file);   // reading wrote nothing
    }
    PresetStore st(f);
    const CopyMask three = bit(CopyGroup::Border) | bit(CopyGroup::DateStamp) | bit(CopyGroup::LightLeak);
    const Preset p = st.add(L"Marks", three, all_changed());
    const json held = json::parse(p.settings_json);
    CHECK(held_keys(held).size() == 12 && !held.at("marks").at("leak").contains("seed"));
    PresetStore again(f);
    CHECK(again.list().size() == 2 && again.list()[1].groups == three);
    const RenderSettings src = again.source_of(again.list()[1]);
    CHECK(src.marks.border == BorderSettings{"film35", 0.1} && src.marks.stamp == StampSettings{true, "dd_mm_yy", "af600_qd", "tl", 2, 5} &&
          src.marks.leak == LeakSettings{true, "bands", 2.5, 1.5, 0});
    // a preset file with a marks key the reader refuses drops that preset alone
    spit(f, R"({"version":1,"presets":[{"id":"bbbbbbbbbbbbbbbb","name":"Bad","groups":["light_leak"],"settings":{"marks":{"leak":{"amount":9}}}},
      {"id":"cccccccccccccccc","name":"Good","groups":["light_leak"],"settings":{"marks":{"leak":{"amount":2}}}}]})");
    PresetStore bad(f);
    CHECK(bad.list().size() == 1 && bad.list()[0].id == "cccccccccccccccc" && bad.source_of(bad.list()[0]).marks.leak.amount == 2);
}

// legacy_preset (plan 29 task 1): a presets.json saved before the parts ("exposure", "white_balance") reads as every part of the two groups and
// applies as the parts do; a preset of some parts saves their ids and keys and reads back the same; one of all parts saves the old id
void test_legacy_preset() {
    std::cout << "legacy_preset\n";
    const fs::path f = fresh("legacy_preset");
    const std::string old_file = R"({"version":1,"presets":[{"id":"00000000000000e1","name":"ExpWb","groups":["exposure","white_balance"],"settings":{)"
                                 R"("exposure_ev":0.7,"film_exposure_ev":-1.0,"camera_filter":"hoya_r1","auto_exposure":false,"ae_ev":0.0,)"
                                 R"("wb_custom":true,"wb_temperature_k":4000.0,"wb_tint":20.0}}]})";
    spit(f, old_file);
    const CopyMask every = part_bit(CopyPart::ExposureAuto) | part_bit(CopyPart::ExposureValue) | part_bit(CopyPart::FilmExposure) |
                           part_bit(CopyPart::WbTemperature) | part_bit(CopyPart::WbTint);
    {
        PresetStore st(f);
        CHECK_EQ(st.list().size(), size_t(1));
        if (st.list().empty()) return;
        const Preset& p = st.list()[0];
        CHECK(p.groups == (bit(CopyGroup::Exposure) | bit(CopyGroup::WhiteBalance)));
        RenderSettings target = app_default_settings();
        target.auto_exposure = true;
        target.ae_ev = 0.4;
        const RenderSettings src = st.source_of(p);
        const RenderSettings out = paste_settings(target, src, p.groups);
        CHECK(out == paste_settings(target, src, every));
        CHECK(!out.auto_exposure && out.exposure_ev == 0.7 && out.film_exposure_ev == -1 && out.camera_filter == "hoya_r1" && out.wb_custom &&
              out.wb_temperature_k == 4000 && out.wb_tint == 20);
        CHECK(slurp(f) == old_file);   // reading wrote nothing
    }
    // the new shape: some parts, their ids and keys
    RenderSettings s = all_changed();   // automatic at 1.5 (exposure_ev 1 breaks P25c-R2 there, but only keys are compared below)
    s.exposure_ev = 0;
    const CopyMask some = part_bit(CopyPart::ExposureValue) | part_bit(CopyPart::WbTemperature);
    {
        PresetStore st(f);
        const Preset& p = st.add(L"Some", some, s);
        CHECK(p.groups == some);
        std::set<std::string> want;
        for (const CopyPart part : {CopyPart::ExposureValue, CopyPart::WbTemperature})
            for (const std::string& k : copy_part_keys(part)) want.insert(k);
        CHECK(held_keys(json::parse(p.settings_json)) == want);
        st.add(L"Every", every, s);
    }
    const json j = json::parse(slurp(f));
    CHECK(j.at("presets").at(1).at("groups") == json({"exposure_value", "wb_temperature"}));
    CHECK(j.at("presets").at(2).at("groups") == json({"exposure", "white_balance"}));   // all the parts: the old ids, which an older OTARU reads
    PresetStore again(f);
    CHECK_EQ(again.list().size(), size_t(3));
    if (again.list().size() != 3) return;
    CHECK(again.list()[1].groups == some && again.list()[2].groups == (bit(CopyGroup::Exposure) | bit(CopyGroup::WhiteBalance)));
    RenderSettings target = app_default_settings();   // set by hand, its own white balance: only the two parts move
    target.exposure_ev = -0.5;
    target.wb_custom = true;
    target.wb_temperature_k = 7000, target.wb_tint = -12;
    const RenderSettings out = paste_settings(target, again.source_of(again.list()[1]), some);
    CHECK(out == paste_settings(target, s, some));
    CHECK(!out.auto_exposure && out.exposure_ev == 1.5 && out.camera_filter == "hoya_r1" && out.wb_temperature_k == 5000 && out.wb_tint == -12);
    // fix round 1: an Auto-only preset keeps the film and the filter its value was metered through (read, never pasted); the value stays only on
    // a photo with the same two, else it is metered again
    RenderSettings metered = app_default_settings();
    metered.auto_exposure = true, metered.exposure_ev = 0, metered.ae_ev = 0.9, metered.camera_filter = "hoya_r1";
    const CopyMask a = part_bit(CopyPart::ExposureAuto);
    PresetStore st(fresh("legacy_preset_auto"));
    const Preset auto_only = st.add(L"AutoOnly", a, metered);
    const json held = json::parse(auto_only.settings_json);
    CHECK(held.at("camera_filter") == "hoya_r1" && held.at("film") == metered.film && held.at("ae_ev") == 0.9);
    const RenderSettings src = st.source_of(auto_only);
    RenderSettings same = app_default_settings();
    same.camera_filter = "hoya_r1";
    RenderSettings no_filter = app_default_settings();
    RenderSettings other_film = same;
    other_film.film = "kodak_gold_200";
    for (const auto& [target, ae] : {std::pair{same, 0.9}, std::pair{no_filter, 0.0}, std::pair{other_film, 0.0}}) {
        const RenderSettings got = paste_settings(target, src, a);
        CHECK(got.auto_exposure && got.exposure_ev == 0 && got.ae_ev == ae && got.film == target.film && got.camera_filter == target.camera_filter);
    }
}

// plan 20b final review (a): a preset whose "lens" holds only the four plan 20 keys reads and applies; Manual and Defringe come out neutral
void test_old_lens_preset() {
    const fs::path f = fresh("old_lens");
    spit(f, R"({"version":1,"presets":[{"id":"dddddddddddddddd","name":"Lens20","groups":["lens"],"settings":{"lens":{"profile":false,"ca":false,"distortion":60,"vignetting":40}}}]})");
    PresetStore st(f);
    CHECK_EQ(st.list().size(), size_t(1));
    if (st.list().size() != 1) return;
    RenderSettings target = app_default_settings();
    target.lens.manual_distortion = 30, target.lens.manual_vignetting = -20, target.lens.manual_midpoint = 70;
    target.lens.defringe.purple = 8;
    const RenderSettings out = paste_settings(target, st.source_of(st.list()[0]), st.list()[0].groups);
    CHECK(!out.lens.profile && !out.lens.ca && out.lens.distortion == 60 && out.lens.vignetting == 40);
    CHECK(out.lens.manual_distortion == 0 && out.lens.manual_vignetting == 0 && out.lens.manual_midpoint == 50 && out.lens.defringe == Defringe{});
}

void test_mask_only() {
    const RenderSettings s = all_changed();
    RenderSettings target = app_default_settings();
    target.auto_exposure = false;
    target.grain_seed = 5;
    const json tj = render_settings_json(target);
    for (size_t g = 0; g < kCopyGroups; ++g) {
        if (CopyGroup(g) == CopyGroup::Crop || CopyGroup(g) == CopyGroup::Masks) continue;   // a preset never holds them (test_no_crop, test_no_masks)
        PresetStore st({});   // memory only
        const Preset& p = st.add(L"One", bit(CopyGroup(g)), s);
        const json held = json::parse(p.settings_json);
        std::set<std::string> keys;
        for (const std::string& k : copy_group_keys(CopyGroup(g))) keys.insert(k);
        CHECK(held_keys(held) == keys);
        const json out = render_settings_json(paste_settings(target, st.source_of(p), p.groups));
        const json full = render_settings_json(s);
        for (size_t o = 0; o < kCopyGroups; ++o)
            for (const std::string& k : copy_group_keys(CopyGroup(o)))
                CHECK(at_key(out, k) == (o == g ? at_key(full, k) : at_key(tj, k)));
        for (const std::string& k : copy_never_keys()) CHECK(at_key(out, k) == at_key(tj, k));
    }
}

// preset_no_crop (plan 15c task 2, P15c-R9): a preset neither holds nor applies the crop; a "crop" id in presets.json is skipped, only that id.
void test_no_crop() {
    const fs::path f = fresh("no_crop");
    const RenderSettings s = all_changed();
    PresetStore st(f);
    const Preset p = st.add(L"Everything", ((CopyMask(1) << kCopyGroups) - 1), s);   // Crop among the groups asked for
    CHECK(!(p.groups & bit(CopyGroup::Crop)) && p.groups == ((CopyMask(1) << kCopyGroups) - 1 - bit(CopyGroup::Crop) - bit(CopyGroup::Masks)));
    CHECK(p.settings_json.find("geometry") == std::string::npos && slurp(f).find("geometry") == std::string::npos);
    CHECK(slurp(f).find("\"crop\"") == std::string::npos);
    CHECK(st.source_of(p).geometry == Geometry{});
    RenderSettings target = app_default_settings();
    target.geometry = {2, false, 3, 0.5, 0.5, 0.75, 0.75};
    CHECK(paste_settings(target, st.source_of(p), p.groups).geometry == target.geometry);   // applying it leaves the target's crop
    CHECK(throws_as<std::invalid_argument>([&] { st.add(L"Only the crop", bit(CopyGroup::Crop), s); }));
    // a file with "crop" among a preset's ids: that id alone is skipped, its settings' geometry never read; one with only "crop" is dropped
    spit(f, R"({"version":1,"presets":[
      {"id":"aaaaaaaaaaaaaaaa","name":"Mixed","groups":["grain","crop"],"settings":{"grain_active":false,"geometry":{"turn":1,"mirror":false,"angle":0,"cx":0.5,"cy":0.5,"w":1,"h":1}}},
      {"id":"bbbbbbbbbbbbbbbb","name":"Only","groups":["crop"],"settings":{"geometry":{"turn":1,"mirror":false,"angle":0,"cx":0.5,"cy":0.5,"w":1,"h":1}}}]})");
    PresetStore read(f);
    CHECK(read.list().size() == 1 && read.list()[0].groups == bit(CopyGroup::Grain));
    CHECK(json::parse(read.list()[0].settings_json) == json({{"grain_active", false}}));
    CHECK(read.source_of(read.list()[0]).geometry == Geometry{});
}

// preset_no_masks (plan 24 task 12, P24-R9): a preset never holds the masks (asked for or read from a file); a settings with no "masks" key saves with every group
// asked for, and applying a preset leaves the target's masks
void test_no_masks() {
    RenderSettings s = all_changed();
    Stroke stroke;
    stroke.pts = {pack_point({0.2, 0.3}), pack_point({0.4, 0.5})};
    MaskPart part;
    part.id = 1;
    part.strokes = {StrokeRef(stroke)};
    Mask mask;
    mask.id = 1;
    mask.parts = {part};
    const CopyMask every = (CopyMask(1) << kCopyGroups) - 1;
    {   // no "masks" key at all: nothing reads a missing one
        PresetStore none({});
        CHECK(!render_settings_json(s).contains("masks"));
        const Preset& p = none.add(L"Plain", every, s);
        CHECK(p.settings_json.find("masks") == std::string::npos && !(p.groups & bit(CopyGroup::Masks)));
    }
    const fs::path f = fresh("no_masks");
    s.masks = {mask};
    PresetStore st(f);
    const Preset p = st.add(L"Strokes", every, s);
    CHECK(!(p.groups & bit(CopyGroup::Masks)) && p.settings_json.find("masks") == std::string::npos && slurp(f).find("masks") == std::string::npos);
    CHECK(st.source_of(p).masks.empty());
    CHECK(throws_as<std::invalid_argument>([&] { st.add(L"Only the masks", bit(CopyGroup::Masks), s); }));
    RenderSettings target = app_default_settings();
    target.masks = {mask};
    CHECK(paste_settings(target, st.source_of(p), p.groups).masks == target.masks);   // applying it leaves the target's masks
    spit(f, R"({"version":1,"presets":[
      {"id":"aaaaaaaaaaaaaaaa","name":"Mixed","groups":["grain","masks"],"settings":{"grain_active":false,"masks":[{"id":1}]}},
      {"id":"bbbbbbbbbbbbbbbb","name":"Only","groups":["masks"],"settings":{"masks":[{"id":1}]}}]})");
    PresetStore read(f);
    CHECK(read.list().size() == 1 && read.list()[0].groups == bit(CopyGroup::Grain));
    CHECK(json::parse(read.list()[0].settings_json) == json({{"grain_active", false}}));
    CHECK(read.source_of(read.list()[0]).masks.empty());
}

// preset_no_moire (plan 25b task 4, P25b-R13): a mask with moire 40 is in the photo's settings, and the preset made from it has no "masks" (so no moire)
void test_no_moire() {
    RenderSettings s = all_changed();
    Stroke stroke;
    stroke.pts = {pack_point({0.2, 0.3}), pack_point({0.4, 0.5})};
    MaskPart part;
    part.id = 1;
    part.strokes = {StrokeRef(stroke)};
    Mask mask;
    mask.id = 1;
    mask.parts = {part};
    mask.moire = 40;
    s.masks = {mask};
    CHECK(render_settings_json(s).dump().find("\"moire\":40") != std::string::npos);
    const fs::path f = fresh("no_moire");
    PresetStore st(f);
    const Preset p = st.add(L"Moire", (CopyMask(1) << kCopyGroups) - 1, s);
    CHECK(p.settings_json.find("masks") == std::string::npos && p.settings_json.find("moire") == std::string::npos);
    CHECK(slurp(f).find("moire") == std::string::npos && st.source_of(p).masks.empty());
}

// preset_scene (plan 18 task 1, P18-R10): a preset holds the Calibration group's seven keys; an older preset file without scene keys (Basic or
// Grain among its groups, no "dehaze" or "nr_*") reads and leaves those at the default; a partial scene object in a file reads.
void test_scene() {
    PresetStore st({});
    const RenderSettings s = all_changed();
    const Preset& p = st.add(L"Cal", bit(CopyGroup::Calibration), s);
    const json held = json::parse(p.settings_json);
    CHECK(held_keys(held).size() == 7 && held.at("scene").size() == 7 && !held.at("scene").contains("dehaze"));
    const RenderSettings src = st.source_of(p);
    CHECK(src.scene.red_hue == s.scene.red_hue && src.scene.shadows_tint == s.scene.shadows_tint && src.scene.dehaze == 0 &&
          src.scene.nr_luminance == 0);
    RenderSettings target = app_default_settings();
    target.scene.dehaze = 9;
    const RenderSettings out = paste_settings(target, src, p.groups);
    CHECK(out.scene.red_hue == s.scene.red_hue && out.scene.dehaze == 9);
    const fs::path f = fresh("scene_old");
    spit(f, R"({"version":1,"presets":[{"id":"aaaaaaaaaaaaaaaa","name":"Old","groups":["basic","grain","calibration"],"settings":{"grain_active":false,"edit":{"contrast":5}}},
      {"id":"bbbbbbbbbbbbbbbb","name":"Part","groups":["calibration"],"settings":{"scene":{"red_hue":20}}}]})");
    PresetStore old(f);
    CHECK(old.list().size() == 2);
    if (old.list().size() == 2) {
        const RenderSettings a = old.source_of(old.list()[0]);
        CHECK(a.scene == SceneAdjust{} && a.edit.contrast == 5 && !a.grain_active);
        CHECK(old.source_of(old.list()[1]).scene.red_hue == 20 && old.source_of(old.list()[1]).scene.red_saturation == 0);
        CHECK(old.list()[0].groups == (bit(CopyGroup::Basic) | bit(CopyGroup::Grain) | bit(CopyGroup::Calibration)));
    }
}

void test_film_none() {
    PresetStore st({});
    RenderSettings s = app_default_settings();
    s.film = "";
    const Preset& p = st.add(L"None", bit(CopyGroup::FilmPaper), s);
    RenderSettings target = app_default_settings();
    target.film = "kodak_portra_400";
    const RenderSettings out = paste_settings(target, st.source_of(p), p.groups);
    CHECK(out.film.empty());
}

void test_names() {
    const fs::path f = fresh("names");
    PresetStore st(f);
    const RenderSettings s = app_default_settings();
    const CopyMask m = look_mask();
    CHECK(st.add(L"  Warm  ", m, s).name == L"Warm");
    CHECK(throws_as<std::invalid_argument>([&] { st.add(L"", m, s); }));
    CHECK(throws_as<std::invalid_argument>([&] { st.add(L"   ", m, s); }));
    CHECK(throws_as<std::invalid_argument>([&] { st.add(std::wstring(65, L'x'), m, s); }));
    CHECK(st.add(std::wstring(64, L'y'), m, s).name.size() == 64);
    CHECK(throws_as<std::invalid_argument>([&] { st.add(L"Zero", 0, s); }));
    CHECK_EQ(st.list().size(), size_t(2));
    CHECK(st.add(L"warm", m, s).name == L"warm (2)");
    CHECK(st.add(L"WARM", m, s).name == L"WARM (3)");
    const std::string a = st.list()[0].id, b = st.list()[2].id;   // Warm, warm (2)
    st.rename(b, L"Cool");
    CHECK(st.find(b)->name == L"Cool");
    st.rename(b, L"warm");   // taken by "Warm"
    CHECK(st.find(b)->name == L"warm (2)");
    st.rename(a, L"WARM");   // only itself had it (case differs): kept as typed
    CHECK(st.find(a)->name == L"WARM");
    st.rename(a, L"  Plain ");
    CHECK(st.find(a)->name == L"Plain");
    CHECK(throws_as<std::out_of_range>([&] { st.rename("nope", L"x"); }));
    CHECK(throws_as<std::invalid_argument>([&] { st.rename(a, L""); }));
    CHECK(throws_as<std::out_of_range>([&] { st.remove("nope"); }));
    st.remove(a);
    CHECK(st.find(a) == nullptr);
    PresetStore again(f);
    CHECK(again.list() == st.list());
}

void test_broken_file() {
    const std::string cases[] = {"garbage", "[]", "{\"presets\":{}}", "", "{\"version\":1}", "{\"version\":1,\"presets\":5}"};
    int i = 0;
    for (const std::string& text : cases) {
        const fs::path f = fresh(("broken" + std::to_string(i++)).c_str());
        spit(f, text);
        PresetStore st(f);
        CHECK(st.list().empty());
        CHECK(slurp(f) == text);   // opening and listing wrote nothing
        CHECK(st.writable());
        st.add(L"Fresh", look_mask(), app_default_settings());
        const json j = json::parse(slurp(f));
        CHECK(j.at("version").get<int>() == 1 && j.at("presets").size() == 1);
    }
}

// The file held open with no sharing (a backup client, an AV scan): QFile cannot open it for reading until the handle goes.
struct Held {
    HANDLE h;
    explicit Held(const fs::path& f) : h(CreateFileW(f.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)) {}
    ~Held() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
};

// A presets.json that is there but cannot be opened (final review I1): none shown, read only, and no write can overwrite it.
void test_unreadable_file() {
    const fs::path f = fresh("unreadable");
    const std::string text = R"({"version":1,"presets":[{"id":"0123456789abcdef","name":"Mine","groups":["grain"],"settings":{"grain_active":false}}]})";
    spit(f, text);
    {
        const Held held(f);
        CHECK(held.h != INVALID_HANDLE_VALUE);
        PresetStore st(f);
        CHECK(st.list().empty() && st.read_error() && !st.writable());
        CHECK(throws_as<std::runtime_error>([&] { st.add(L"New", look_mask(), app_default_settings()); }));
    }
    CHECK(slurp(f) == text);   // nothing was written over it
    PresetStore later(f);      // the handle gone: read as ever
    CHECK(!later.read_error() && later.writable() && later.list().size() == 1 && later.list()[0].name == L"Mine");
}

void test_newer_file() {
    const fs::path f = fresh("newer");
    const std::string text =
        R"({"version":2,"presets":[{"id":"0123456789abcdef","name":"Future","groups":["grain"],"settings":{"grain_active":false}}],"extra":1})";
    spit(f, text);
    PresetStore st(f);
    CHECK_EQ(st.list().size(), size_t(1));
    CHECK(st.list()[0].name == L"Future" && !st.writable());
    CHECK(throws_as<std::runtime_error>([&] { st.add(L"New", look_mask(), app_default_settings()); }));
    CHECK(throws_as<std::runtime_error>([&] { st.rename("0123456789abcdef", L"Other"); }));
    CHECK(throws_as<std::runtime_error>([&] { st.remove("0123456789abcdef"); }));
    CHECK(slurp(f) == text);
    CHECK_EQ(st.list().size(), size_t(1));   // nothing changed in memory either
    CHECK(st.list()[0].name == L"Future");
}

void test_unknown_ids() {
    const fs::path f = fresh("unknown");
    const std::string text = R"({"version":1,"presets":[
      {"id":"aaaaaaaaaaaaaaaa","name":"X","groups":["grain","nonsense"],"settings":{"grain_active":false,"bogus":1}},
      {"id":"bbbbbbbbbbbbbbbb","name":"Y","groups":["grain"],"settings":5},
      {"id":"cccccccccccccccc","name":"Z","groups":["grain"],"settings":{"grain_active":false}}]})";
    spit(f, text);
    PresetStore st(f);
    CHECK_EQ(st.list().size(), size_t(2));
    CHECK(st.list()[0].id == "aaaaaaaaaaaaaaaa" && st.list()[0].groups == bit(CopyGroup::Grain));
    const json held = json::parse(st.list()[0].settings_json);
    CHECK(held.contains("grain_active") && !held.contains("bogus"));
    CHECK(st.list()[1].id == "cccccccccccccccc");
    CHECK(slurp(f) == text);
    CHECK(!st.source_of(st.list()[0]).grain_active);
}

// A path whose write fails: the store is made on a good file, then a folder takes the file's place.
fs::path break_file(const char* name, PresetStore*& store_out, std::unique_ptr<PresetStore>& holder) {
    const fs::path f = fresh(name);
    holder = std::make_unique<PresetStore>(f);
    store_out = holder.get();
    return f;
}
void make_unwritable(const fs::path& f) {
    std::error_code ec;
    fs::remove(f, ec);
    fs::create_directory(f);
}

void test_write_failure() {
    const fs::path d = g_dir / "failure";
    std::error_code ec;
    fs::remove_all(d, ec);
    fs::create_directories(d);
    spit(d / "afile", "x");   // a file where the folder should be: the write cannot succeed
    PresetStore st(d / "afile" / "presets.json");
    CHECK(throws_as<std::runtime_error>([&] { st.add(L"A", look_mask(), app_default_settings()); }));
    CHECK(st.list().empty());   // strong guarantee: a change the file did not take is not in the list either
    // rename, remove, restore and add after good writes, then the file becomes unwritable
    PresetStore* s = nullptr;
    std::unique_ptr<PresetStore> holder;
    const fs::path f = break_file("failure2", s, holder);
    const Preset a = s->add(L"A", look_mask(), app_default_settings());
    const Preset b = s->add(L"B", look_mask(), app_default_settings());
    const std::vector<Preset> before = s->list();
    make_unwritable(f);
    CHECK(throws_as<std::runtime_error>([&] { s->rename(a.id, L"Z"); }));
    CHECK(s->list() == before);
    CHECK(throws_as<std::runtime_error>([&] { s->remove(b.id); }));
    CHECK(s->list() == before);
    CHECK(throws_as<std::runtime_error>([&] { s->add(L"C", look_mask(), app_default_settings()); }));
    CHECK(s->list() == before);
    Preset ghost = a;
    ghost.id = "ffffffffffffffff";
    CHECK(throws_as<std::runtime_error>([&] { s->restore(ghost, 0); }));
    CHECK(s->list() == before);
}

// --- P14c-R0: the list steps ---
Preset make(PresetStore& st, const wchar_t* name, CopyGroup g) {
    RenderSettings s = all_changed();
    return st.add(name, bit(g), s);
}

void test_step_new() {
    const fs::path f = fresh("step_new");
    PresetStore st(f);
    make(st, L"A", CopyGroup::Grain);
    const Preset p = make(st, L"B", CopyGroup::Mist);
    const std::string x = list_step_x("new", p, 1);
    const std::string file_after_new = slurp(f);
    CHECK(apply_list_step(st, x, true));
    CHECK(st.list().size() == 1 && st.find(p.id) == nullptr);
    PresetStore reopened(f);
    CHECK(reopened.list().size() == 1);
    CHECK(apply_list_step(st, x, false));
    CHECK(st.list().size() == 2 && st.list()[1] == p);   // same place, same id, same content
    CHECK(slurp(f) == file_after_new);
}

void test_step_delete() {
    const fs::path f = fresh("step_delete");
    PresetStore st(f);
    make(st, L"A", CopyGroup::Grain);
    const Preset p = make(st, L"B", CopyGroup::Halation);
    make(st, L"C", CopyGroup::Basic);
    const std::string before = slurp(f);
    const std::string x = list_step_x("delete", p, 1);
    st.remove(p.id);
    CHECK(apply_list_step(st, x, true));   // undo of a delete
    CHECK(st.list().size() == 3 && st.list()[1] == p);
    CHECK(st.list()[1].id == p.id && st.list()[1].settings_json == p.settings_json);   // bit-exact
    CHECK(slurp(f) == before);
    CHECK(apply_list_step(st, x, false));   // redo
    CHECK(st.list().size() == 2 && st.find(p.id) == nullptr);
}

void test_step_rename() {
    const fs::path f = fresh("step_rename");
    PresetStore st(f);
    const Preset p = make(st, L"Old", CopyGroup::Grain);
    st.rename(p.id, L"New");
    const Preset now = *st.find(p.id);
    const std::string x = list_step_x("rename", now, 0, L"Old");
    CHECK(apply_list_step(st, x, true));
    CHECK(st.find(p.id)->name == L"Old");
    CHECK(apply_list_step(st, x, false));
    CHECK(st.find(p.id)->name == L"New");
    CHECK(st.find(p.id)->settings_json == p.settings_json);
}

void test_step_update() {
    const fs::path f = fresh("step_update");
    PresetStore st(f);
    const Preset a = make(st, L"A", CopyGroup::Grain);
    make(st, L"B", CopyGroup::Mist);
    const std::string old_settings = a.settings_json;
    RenderSettings other = app_default_settings();
    other.grain_seed = 5;   // a photo's own: must never reach the preset
    other.ae_ev = -1;
    other.auto_exposure = true;
    other.grain_active = !all_changed().grain_active;
    st.update(a.id, other);
    const Preset now = *st.find(a.id);
    CHECK(now.id == a.id && now.name == a.name && now.groups == a.groups && st.list()[0].id == a.id);   // id, name, place, groups kept
    CHECK(now.settings_json != old_settings);
    CHECK(held_keys(json::parse(now.settings_json)) == held_keys(json::parse(old_settings)));   // only its groups' keys
    CHECK(now.settings_json.find("grain_seed") == std::string::npos && now.settings_json.find("ae_ev") == std::string::npos &&
          now.settings_json.find("auto_exposure") == std::string::npos);
    CHECK(st.source_of(now).grain_active == other.grain_active);   // applying it afterwards gives the new values
    PresetStore reopened(f);
    CHECK(reopened.find(a.id) && reopened.find(a.id)->settings_json == now.settings_json);
    CHECK(throws_as<std::out_of_range>([&] { st.update("nope", other); }));
    // the same settings again: the text is the same (the window makes no step of it)
    st.update(a.id, other);
    CHECK(st.find(a.id)->settings_json == now.settings_json);
    // undo and redo through the step
    const std::string x = list_step_x("update", now, 0, {}, old_settings);
    CHECK(list_step_op(x) == "update");
    CHECK(apply_list_step(st, x, true));
    CHECK(st.find(a.id)->settings_json == old_settings);
    CHECK(apply_list_step(st, x, false));
    CHECK(st.find(a.id)->settings_json == now.settings_json);
    // skipped when the settings are not what the step expects, when the preset is gone, or when it has no old settings
    CHECK(!apply_list_step(st, x, false));   // redo of an update already done
    RenderSettings third = all_changed();
    third.grain_rms_scale = 3.25;
    st.update(a.id, third);
    const std::string later = st.find(a.id)->settings_json;
    CHECK(later != now.settings_json);
    CHECK(!apply_list_step(st, x, true) && st.find(a.id)->settings_json == later);   // changed since
    CHECK(!apply_list_step(st, list_step_x("update", now, 0), true));
    st.remove(a.id);
    CHECK(!apply_list_step(st, x, true) && !apply_list_step(st, x, false));
    // a file that cannot be written: update throws, the list is as it was
    PresetStore* s = nullptr;
    std::unique_ptr<PresetStore> holder;
    const fs::path wf = break_file("step_update_failure", s, holder);
    const Preset w = s->add(L"W", look_mask(), app_default_settings());
    const std::vector<Preset> before = s->list();
    make_unwritable(wf);
    CHECK(throws_as<std::runtime_error>([&] { s->update(w.id, all_changed()); }));
    CHECK(s->list() == before);
}

// Owner 2026-12-25: the place, the stars and the memo: kept in the file, carried by a delete's undo, each one step.
void test_marks() {
    const fs::path f = fresh("marks");
    PresetStore st(f);
    const std::string a = make(st, L"A", CopyGroup::Grain).id, b = make(st, L"B", CopyGroup::Mist).id, c = make(st, L"C", CopyGroup::Grain).id;
    const auto order = [&] { std::wstring o; for (const Preset& p : st.list()) o += p.name; return o; };
    CHECK(slurp(f).find("rating") == std::string::npos && slurp(f).find("note") == std::string::npos);   // unset: not written
    const auto step = [&](const char* op, const std::string& id, const std::function<void()>& change) {
        const Preset before = *st.find(id);
        const size_t from = st.index_of(id);
        change();
        return list_step_x(op, *st.find(id), st.index_of(id), before, from);
    };
    const std::string down = step("move", a, [&] { st.move(a, 2); });
    CHECK(order() == L"BCA" && list_step_op(down) == "move" && PresetStore(f).list() == st.list());
    CHECK(!apply_list_step(st, down, false));   // already there
    CHECK(apply_list_step(st, down, true) && order() == L"ABC");
    CHECK(apply_list_step(st, down, false) && order() == L"BCA");
    const std::string up = step("move", c, [&] { st.move(c, 0); });
    CHECK(order() == L"CBA" && apply_list_step(st, up, true) && order() == L"BCA");
    st.move(b, 99);
    CHECK(order() == L"CAB");   // past the end: the end
    const std::string stars = step("rating", b, [&] { st.set_rating(b, 4); });
    const std::string memo = step("note", b, [&] { st.set_note(b, L"  night \u2605\nsecond line \n"); });
    CHECK(st.find(b)->rating == 4 && st.find(b)->note == L"night \u2605\nsecond line" && PresetStore(f).list() == st.list());
    const Preset full = *st.find(b);
    const std::string gone = list_step_x("delete", full, 2);
    st.remove(b);
    CHECK(!apply_list_step(st, stars, true) && !apply_list_step(st, memo, true));
    CHECK(apply_list_step(st, gone, true) && st.list()[2] == full);
    CHECK(apply_list_step(st, memo, true) && st.find(b)->note.empty() && apply_list_step(st, stars, true) && st.find(b)->rating == 0);
    CHECK(apply_list_step(st, stars, false) && apply_list_step(st, memo, false) && *st.find(b) == full);
    st.set_rating(b, 2);
    CHECK(!apply_list_step(st, stars, true) && st.find(b)->rating == 2);   // changed since
    CHECK(throws_as<std::invalid_argument>([&] { st.set_rating(b, 6); }) && throws_as<std::invalid_argument>([&] { st.set_rating(b, -1); }));
    CHECK(throws_as<std::out_of_range>([&] { st.move("nope", 0); }) && throws_as<std::out_of_range>([&] { st.set_note("nope", L"x"); }));
    st.set_note(b, std::wstring(PresetStore::kMaxNote + 5, L'x'));
    CHECK(st.find(b)->note.size() == PresetStore::kMaxNote);
    // unusable values in the file are left out, the preset stays
    json j = json::parse(slurp(f));
    j["presets"][0]["rating"] = 9;
    j["presets"][0]["note"] = 5;
    spit(f, j.dump());
    const PresetStore odd(f);
    CHECK(odd.list().size() == 3 && odd.list()[0].rating == 0 && odd.list()[0].note.empty());
    // a file that cannot be written: the list is as it was
    const std::vector<Preset> before = st.list();
    make_unwritable(f);
    CHECK(throws_as<std::runtime_error>([&] { st.move(b, 0); }) && throws_as<std::runtime_error>([&] { st.set_rating(b, 1); }) &&
          throws_as<std::runtime_error>([&] { st.set_note(b, L"y"); }));
    CHECK(st.list() == before);
}

void test_step_skipped() {
    const fs::path f = fresh("step_skipped");
    PresetStore st(f);
    const Preset a = make(st, L"A", CopyGroup::Grain);
    const Preset b = make(st, L"B", CopyGroup::Mist);
    const std::string snapshot = slurp(f);
    const auto same = [&] { return slurp(f) == snapshot && st.list().size() == 2; };
    const std::string nx = list_step_x("new", b, 1), dx = list_step_x("delete", b, 1), rx = list_step_x("rename", b, 1, L"Before");
    CHECK(!apply_list_step(st, dx, true));    // undo of a delete, but the id is there
    CHECK(!apply_list_step(st, nx, false));   // redo of a new, the id is there
    CHECK(same());
    st.rename(b.id, L"B");
    st.remove(b.id);
    CHECK(!apply_list_step(st, nx, true));    // undo of a new: already gone
    CHECK(!apply_list_step(st, dx, false));   // redo of a delete: already gone
    CHECK(!apply_list_step(st, rx, true) && !apply_list_step(st, rx, false));   // rename of a preset that is gone
    CHECK(!apply_list_step(st, "not json", true) && !apply_list_step(st, "{}", false) && !apply_list_step(st, "{\"op\":\"zap\"}", true));
    CHECK(st.list().size() == 1 && st.list()[0] == a);
    // a rename undone when the preset's name is another since
    const Preset renamed = [&] {
        st.rename(a.id, L"Mid");
        return *st.find(a.id);
    }();
    const std::string r2 = list_step_x("rename", renamed, 0, L"A");
    st.rename(a.id, L"Later");
    CHECK(!apply_list_step(st, r2, true));
    CHECK(st.find(a.id)->name == L"Later");
    // the old name is taken by another preset: skipped too
    PresetStore st2({});
    const Preset c = make(st2, L"C", CopyGroup::Grain);
    make(st2, L"D", CopyGroup::Grain);
    st2.rename(c.id, L"E");
    CHECK(!apply_list_step(st2, list_step_x("rename", *st2.find(c.id), 0, L"D"), true));
    CHECK(st2.find(c.id)->name == L"E");
    // not writable: skipped
    const fs::path nf = fresh("step_newer");
    spit(nf, R"({"version":2,"presets":[]})");
    PresetStore newer(nf);
    CHECK(!apply_list_step(newer, nx, false) && newer.list().empty());
}

void test_step_write_error() {
    const fs::path f = fresh("step_failure");
    PresetStore st(f);
    const Preset p = make(st, L"A", CopyGroup::Grain);
    make_unwritable(f);
    std::string why;
    CHECK(!apply_list_step(st, list_step_x("new", p, 0), true, &why));   // the file cannot be written: skipped, and the list is as it was
    CHECK(st.list().size() == 1 && st.list()[0] == p && !why.empty());
}

// The journal keeps the step's "x" and gives it back normalized after a reopen: apply_list_step reads it as JSON, so undo and redo still work from it.
void test_step_journal() {
    const fs::path f = fresh("step_journal");
    const fs::path steps = f.parent_path() / "steps.json";
    PresetStore st(f);
    make(st, L"A", CopyGroup::Grain);
    const Preset p = make(st, L"B", CopyGroup::Mist);
    {
        LibraryJournal j(steps);
        const uint64_t id = j.reserve_id();
        j.add(id, "preset_list", {}, list_step_x("new", p, 1));
        CHECK(j.to_undo() && j.to_undo()->kind == "preset_list" && j.to_undo()->count == 0);
    }
    LibraryJournal again(steps);   // reopened
    const LibraryGroup* g = again.to_undo();
    CHECK(g != nullptr);
    if (!g) return;
    CHECK(list_step_op(g->extra) == "new");
    CHECK(apply_list_step(st, g->extra, true) && st.list().size() == 1);
    again.moved(-1);
    const LibraryGroup* r = again.to_redo();
    CHECK(r != nullptr && r->id == g->id);
    if (r) CHECK(apply_list_step(st, r->extra, false) && st.list().size() == 2 && st.list()[1] == p);
    CHECK(list_step_op("nonsense").empty() && list_step_op("{}").empty());
}

}  // namespace

int main(int argc, char** argv) {
    g_dir = argc > 1 ? fs::path(argv[1]) : fs::temp_directory_path() / "otaru_app_preset_store";
    std::error_code ec;
    fs::create_directories(g_dir, ec);
    test_legacy_preset();
    test_preset_auto();
    test_roundtrip();
    test_never_carried();
    test_marks_groups();
    test_old_lens_preset();
    test_mask_only();
    test_no_crop();
    test_no_masks();
    test_no_moire();
    test_scene();
    test_film_none();
    test_names();
    test_broken_file();
    test_newer_file();
    test_unreadable_file();
    test_unknown_ids();
    test_write_failure();
    test_step_new();
    test_step_delete();
    test_step_rename();
    test_step_update();
    test_marks();
    test_step_skipped();
    test_step_write_error();
    test_step_journal();
    return check_result();
}
