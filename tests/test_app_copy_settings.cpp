// app_copy_settings: the copy groups (plan 14 task 2, P14-R2, P14-R3): the key table is complete, each group moves only its
// own keys, grain_seed and the leak seed never move (auto_exposure / ae_ev are the Exposure group's since plan 25c), the look default, ids and
// titles. Pure, no window.
#include <algorithm>
#include <iostream>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "app/controls.hpp"
#include "app/copy_settings.hpp"
#include "engine/curves.hpp"
#include "engine/edit_layer.hpp"
#include "engine/mask.hpp"
#include "engine/scene_adjust.hpp"
#include "engine/settings_json.hpp"
#include "tests/check.hpp"

using namespace otaru;
using namespace otaru::app;
using nlohmann::json;

namespace {

constexpr CopyMask bit(CopyGroup g) { return CopyMask(1) << unsigned(g); }
constexpr CopyMask all_bits = (CopyMask(1) << kCopyGroups) - 1;

CopyGroup group(size_t i) { return CopyGroup(i); }

// A "group.key" lookup in the settings JSON: "edit.x" is j["edit"]["x"], "marks.leak.seed" is j["marks"]["leak"]["seed"].
const json& at_key(const json& j, const std::string& key) {
    if (key.starts_with("geometry.")) return j.at("geometry").at(key.substr(9));
    if (key.starts_with("scene.")) return j.at("scene").at(key.substr(6));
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
void set_key(json& j, const std::string& key, const json& v) {
    const size_t cut = key.find('.', 6);
    if (key.starts_with("geometry.")) j["geometry"][key.substr(9)] = v;
    else if (key.starts_with("scene.")) j["scene"][key.substr(6)] = v;
    else if (key.starts_with("sharpen.")) j["sharpen"][key.substr(8)] = v;   // plan 19
    else if (key.starts_with("lens.")) j["lens"][key.substr(5)] = v;   // plan 20
    else if (key.starts_with("transform.")) j["transform"][key.substr(10)] = v;   // plan 21
    else if (key.starts_with("marks.")) j["marks"][key.substr(6, cut - 6)][key.substr(cut + 1)] = v;
    else if (key.starts_with("edit.")) j["edit"][key.substr(5)] = v;
    else j[key] = v;
}

// A mask with id `id` holding one brush part (id `id` too) of one stroke of `n` points: plan 24, the strokes are shared by pointer.
Mask brush_mask(int id, int n) {
    Stroke st;
    for (int i = 0; i < n; ++i) st.pts.push_back(pack_point({0.1 + 0.01 * i, 0.5}));
    MaskPart p;
    p.id = id;
    p.strokes = {StrokeRef(std::move(st))};
    Mask m;
    m.id = id;
    m.parts = {std::move(p)};
    return m;
}

// Every key of every group changed, and the three never-copied ones too.
RenderSettings all_changed() {
    RenderSettings s;
    s.film = "kodak_ektar_100";
    s.print = "kodak_supra_endura";
    s.scan_film = true;
    s.invert = true;   // plan 29 task 4
    s.auto_exposure = false;
    s.ae_ev = 1.5;
    s.grain_seed = 12345;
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
    s.marks = {{"film35", 0.1}, {true, "dd_mm_yy", "af600_qd", "flip", 2, 5}, {true, "bands", 2.5, 1.5, 7}};   // P15-R5
    s.geometry = {1, true, 7.5, 0.4, 0.6, 0.5, 0.5};   // plan 15c: every one of the seven keys away from its default
    for (const SceneNumber& n : scene_numbers()) *scene_number(s.scene, n.key) = n.min + (n.max - n.min) * 0.3;   // plan 18: all 14 away from the default
    for (const SceneNumber& n : sharpen_numbers()) *sharpen_number(s.sharpen, n.key) = n.min + (n.max - n.min) * 0.3;   // plan 19: all 4 away from the default
    s.lens = {false, false, 60, 40, 25, -15, 70, {6, 20, 50, 4, 30, 80}};   // plan 20: all 4 away from the default; plan 20b: and the nine new ones
    s.transform = {Upright::Guided, {{{0.1, 0.2}, {0.3, 0.9}}}, {1.5, 0.1, -0.05, 0.2}, 10, -20, 2.5, 30, 120, 5, -5, true};   // plan 21: all 10 away from the default
    s.masks = {brush_mask(1, 3), brush_mask(2, 5)};   // plan 24: the Masks group
    return s;
}

// The keys of the settings JSON, "edit.<key>" for the edit object's members and "marks.<group>.<key>" for the marks' (the objects
// themselves are not keys).
std::set<std::string> all_keys(const json& j) {
    std::set<std::string> keys;
    for (const auto& [k, v] : j.items()) {
        if (k == "edit")
            for (const auto& [ek, ev] : v.items()) keys.insert("edit." + ek);
        else if (k == "marks")
            for (const auto& [g, o] : v.items())
                for (const auto& [mk, mv] : o.items()) keys.insert("marks." + g + "." + mk);
        else if (k == "geometry")
            for (const auto& [gk, gv] : v.items()) keys.insert("geometry." + gk);
        else if (k == "scene")
            for (const auto& [sk, sv] : v.items()) keys.insert("scene." + sk);
        else if (k == "sharpen")
            for (const auto& [sk, sv] : v.items()) keys.insert("sharpen." + sk);   // plan 19
        else if (k == "lens")
            for (const auto& [lk, lv] : v.items()) keys.insert("lens." + lk);   // plan 20
        else if (k == "transform")
            for (const auto& [tk, tv] : v.items()) keys.insert("transform." + tk);   // plan 21
        else
            keys.insert(k);
    }
    return keys;
}

void test_coverage() {
    RenderSettings with_mask;   // plan 24 (P24-R7): "masks" has no key in RenderSettings{} (an empty list writes none), so the keys are those of a settings with one mask
    with_mask.masks = {brush_mask(1, 2)};
    const std::set<std::string> real = all_keys(render_settings_json(with_mask));
    std::set<std::string> listed;
    for (size_t i = 0; i < kCopyGroups; ++i)
        for (const std::string& k : copy_group_keys(group(i)))
            if (!listed.insert(k).second) {
                std::cerr << "coverage: '" << k << "' is in more than one group\n";
                ++check_failures();
            }
    for (const std::string& k : copy_never_keys())
        if (!listed.insert(k).second) {
            std::cerr << "coverage: never-copied '" << k << "' is also in a group\n";
            ++check_failures();
        }
    for (const std::string& k : real)
        if (!listed.contains(k)) {
            std::cerr << "coverage: add '" << k << "' to copy_settings.cpp\n";
            ++check_failures();
        }
    for (const std::string& k : listed)
        if (!real.contains(k)) {
            std::cerr << "coverage: '" << k << "' is listed but is not a settings key\n";
            ++check_failures();
        }
    CHECK(copy_never_keys().size() == 2);   // plan 25c (P25c-R10): auto_exposure and ae_ev went to the Exposure group
    CHECK(std::ranges::count(copy_never_keys(), "marks.leak.seed") == 1);
    // P15-R6: the three marks groups hold the other eleven marks keys
    CHECK(std::set<std::string>(copy_group_keys(CopyGroup::Border).begin(), copy_group_keys(CopyGroup::Border).end()) ==
          std::set<std::string>({"marks.border.style", "marks.border.width"}));
    CHECK(std::set<std::string>(copy_group_keys(CopyGroup::DateStamp).begin(), copy_group_keys(CopyGroup::DateStamp).end()) ==
          std::set<std::string>({"marks.stamp.active", "marks.stamp.format", "marks.stamp.camera", "marks.stamp.corner", "marks.stamp.size", "marks.stamp.ev"}));
    CHECK(std::set<std::string>(copy_group_keys(CopyGroup::LightLeak).begin(), copy_group_keys(CopyGroup::LightLeak).end()) ==
          std::set<std::string>({"marks.leak.active", "marks.leak.kind", "marks.leak.amount", "marks.leak.size"}));
}

void test_each_group() {
    const RenderSettings target, source = all_changed();
    const json tj = render_settings_json(target), sj = render_settings_json(source);
    for (size_t i = 0; i < kCopyGroups; ++i) {
        const std::set<std::string> own(copy_group_keys(group(i)).begin(), copy_group_keys(group(i)).end());
        const json rj = render_settings_json(paste_settings(target, source, bit(group(i))));
        for (const std::string& k : all_keys(tj)) {
            const bool moved = at_key(rj, k) != at_key(tj, k);
            const bool should = own.contains(k);   // every key of a group differs between target and source
            if (should != (moved)) {
                std::cerr << "each_group " << copy_group_id(group(i)) << ": key '" << k << "' " << (moved ? "moved" : "did not move")
                          << "\n";
                ++check_failures();
            }
            if (should) CHECK(at_key(rj, k) == at_key(sj, k));
        }
    }
}

void test_never_copied() {
    RenderSettings target;
    target.marks.leak.seed = 3;
    const RenderSettings source = all_changed();
    const RenderSettings r = paste_settings(target, source, all_bits);
    CHECK(r.grain_seed == target.grain_seed && r.auto_exposure == source.auto_exposure && r.ae_ev == source.ae_ev);   // P25c-R10: AE moves with Exposure
    CHECK(r.marks.leak.seed == 3 && source.marks.leak.seed == 7);   // never_carried: the leak seed stays the target's, whatever the groups
    json expect = render_settings_json(source);
    const json tj = render_settings_json(target);
    for (const std::string& k : copy_never_keys()) set_key(expect, k, at_key(tj, k));
    CHECK(render_settings_json(r) == expect);
    CHECK(source.grain_seed != target.grain_seed && source.auto_exposure != target.auto_exposure && source.ae_ev != target.ae_ev);
    // the light leak group alone moves its four keys and not the seed
    const RenderSettings l = paste_settings(target, source, mask_of({"light_leak"}));
    CHECK(l.marks.leak == LeakSettings{true, "bands", 2.5, 1.5, 3});
    CHECK(l.marks.border == target.marks.border && l.marks.stamp == target.marks.stamp);
}

void test_look_default() {
    const CopyMask m = look_mask();
    for (const CopyGroup g : {CopyGroup::SceneCurve, CopyGroup::FilmPaper, CopyGroup::Print, CopyGroup::Grain, CopyGroup::Mist,
                              CopyGroup::Halation, CopyGroup::Basic, CopyGroup::ToneCurve, CopyGroup::ColorMixer,
                              CopyGroup::ColorGrading, CopyGroup::Border})
        CHECK(m & bit(g));
    CHECK(!(m & bit(CopyGroup::Exposure)) && !(m & bit(CopyGroup::WhiteBalance)));
    CHECK(!(m & bit(CopyGroup::DateStamp)) && !(m & bit(CopyGroup::LightLeak)));   // P15-R6: the border is the look, the light and the date are not
    CHECK(bundle_of(CopyGroup::Border) == CopyBundle::AfterPrint && bundle_of(CopyGroup::DateStamp) == CopyBundle::BeforeFilm &&
          bundle_of(CopyGroup::LightLeak) == CopyBundle::BeforeFilm);
    CHECK(bit(CopyGroup::Border) == CopyMask(1) << 12 && bit(CopyGroup::DateStamp) == CopyMask(1) << 13 &&
          bit(CopyGroup::LightLeak) == CopyMask(1) << 14 && bit(CopyGroup::ColorGrading) == CopyMask(1) << 11);   // the old bits stay
    CHECK(m < (CopyMask(1) << kCopyGroups));
    CHECK(bundle_of(CopyGroup::Exposure) == CopyBundle::BeforeFilm && bundle_of(CopyGroup::SceneCurve) == CopyBundle::BeforeFilm &&
          bundle_of(CopyGroup::FilmPaper) == CopyBundle::FilmPrint && bundle_of(CopyGroup::Halation) == CopyBundle::FilmPrint &&
          bundle_of(CopyGroup::Basic) == CopyBundle::AfterPrint && bundle_of(CopyGroup::ColorGrading) == CopyBundle::AfterPrint);
}

void test_camera_filter_with_exposure() {
    const RenderSettings target, source = all_changed();
    const auto moved = [&](CopyGroup g) {
        const json tj = render_settings_json(target), rj = render_settings_json(paste_settings(target, source, bit(g)));
        std::set<std::string> out;
        for (const std::string& k : all_keys(tj))
            if (at_key(rj, k) != at_key(tj, k)) out.insert(k);
        return out;
    };
    CHECK(moved(CopyGroup::Exposure) ==
          std::set<std::string>({"exposure_ev", "film_exposure_ev", "camera_filter", "auto_exposure", "ae_ev"}));   // P25c-R10
    const std::set<std::string> fp = moved(CopyGroup::FilmPaper);
    for (const char* k : {"film", "print", "scan_film", "invert", "film_development_time", "print_development_time", "paper_grade"})
        CHECK(fp.contains(k));
    CHECK(!fp.contains("camera_filter") && !fp.contains("film_format_mm"));
    CHECK(moved(CopyGroup::Basic).contains("edit.texture") && moved(CopyGroup::Basic).contains("edit.clarity"));
    CHECK(moved(CopyGroup::ColorMixer).contains("edit.points") && moved(CopyGroup::ColorMixer).contains("edit.hsl_red_hue"));
    CHECK(moved(CopyGroup::Halation).contains("film_format_mm"));
}

void test_identity() {
    const RenderSettings source = all_changed(), target;
    CHECK(paste_settings(source, source, all_bits) == source);
    CHECK(paste_settings(target, source, 0) == target);
    CHECK(paste_settings(target, target, all_bits) == target);
    for (const CopyMask m : {CopyMask(0), look_mask(), all_bits, bit(CopyGroup::Exposure), bit(CopyGroup::ColorMixer)}) {
        const RenderSettings r = paste_settings(target, source, m);
        check_curves(r.scene_curve, "scene_curve");
        check_curves(r.tone_curve, "tone_curve");
        check_edit_layer(r.edit, "edit");
        CHECK(render_settings_from(render_settings_json(r), "t") == r);
    }
}

// Plan 14c task 4 (P14c-R8): Reset Settings is paste_settings(s, app_default_settings(), all twelve): every key but grain_seed and the leak seed
// is the default's (the coverage test says every other key is in a group); one group's reset changes only that group's keys; non_default_groups
// names the groups a ↺ would change; reset_section(s, id) is that paste; film_paper's puts film None and leaves the other groups alone.
void test_reset_equals_defaults() {
    const RenderSettings defaults = app_default_settings();
    const json dj = render_settings_json(defaults);
    for (const RenderSettings& s : {all_changed(), RenderSettings{}, defaults}) {
        RenderSettings want = defaults;
        want.grain_seed = s.grain_seed;   // plan 25c: auto_exposure and ae_ev are the Exposure group's, so the defaults'
        want.marks.leak.seed = s.marks.leak.seed;   // a photo's own, like grain_seed
        CHECK(paste_settings(s, defaults, all_bits) == want);
        CHECK(non_default_groups(paste_settings(s, defaults, all_bits), defaults) == 0);
        const json sj = render_settings_json(s);
        for (size_t i = 0; i < kCopyGroups; ++i) {
            const std::set<std::string> own(copy_group_keys(group(i)).begin(), copy_group_keys(group(i)).end());
            const json rj = render_settings_json(paste_settings(s, defaults, bit(group(i))));
            for (const std::string& k : all_keys(sj)) CHECK(at_key(rj, k) == (own.contains(k) ? at_key(dj, k) : at_key(sj, k)));
            RenderSettings r = s;
            reset_section(r, copy_group_id(group(i)));
            CHECK(r == paste_settings(s, defaults, bit(group(i))));
        }
    }
    CHECK(non_default_groups(defaults, defaults) == 0 && non_default_groups(all_changed(), defaults) == all_bits);
    RenderSettings one = defaults;
    one.grain_blur = 1;
    CHECK(non_default_groups(one, defaults) == bit(CopyGroup::Grain));
    one = defaults;
    one.edit.points.push_back(PointColor{});
    one.grain_seed = 99;   // a photo's own seed is no group's
    one.marks.leak.seed = 99;
    CHECK(non_default_groups(one, defaults) == bit(CopyGroup::ColorMixer));
    one = defaults;
    one.marks.border.style = "black";
    CHECK(non_default_groups(one, defaults) == bit(CopyGroup::Border));
    one = defaults;
    one.marks.stamp.active = true;
    CHECK(non_default_groups(one, defaults) == bit(CopyGroup::DateStamp));
    one = defaults;
    one.marks.leak.amount = 2;
    CHECK(non_default_groups(one, defaults) == bit(CopyGroup::LightLeak));
    RenderSettings fp = all_changed();
    reset_section(fp, "film_paper");
    CHECK(fp.film.empty() && fp.print == defaults.print && fp.print_exposure == all_changed().print_exposure && fp.grain_blur == all_changed().grain_blur);
    bool threw = false;
    try {
        reset_section(fp, "nope");
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);
}

void test_ids() {
    for (size_t i = 0; i < kCopyGroups; ++i) {
        const auto id = copy_group_id(group(i));
        CHECK(!id.empty() && copy_group_from_id(id) == group(i));
    }
    CHECK(!copy_group_from_id("nope") && !copy_group_from_id(""));
    for (const CopyMask m : {CopyMask(0), look_mask(), all_bits, bit(CopyGroup::Exposure) | bit(CopyGroup::Mist)})
        CHECK(mask_of(ids_of(m)) == m);
    CHECK(mask_of({"nope", "film_paper"}) == bit(CopyGroup::FilmPaper));
    CHECK(mask_of({}) == 0);
    CHECK(ids_of(0).empty());
    const std::vector<std::string> ids = ids_of(all_bits);
    CHECK(ids.size() == kCopyGroups && kCopyGroups == 21 && ids.front() == "exposure" && ids.back() == "masks");
    CHECK(ids[12] == "border" && ids[13] == "date_stamp" && ids[14] == "light_leak" && ids[15] == "crop" && ids[16] == "calibration" &&
          ids[17] == "detail" && ids[18] == "lens" && ids[19] == "transform" && ids[20] == "masks");
    CHECK(mask_of({"border", "date_stamp", "light_leak", "nope"}) == (bit(CopyGroup::Border) | bit(CopyGroup::DateStamp) | bit(CopyGroup::LightLeak)));
}

void test_titles() {
    // a panel section's title is its group's, matched by the group's id: the panel's order (P15-R6: the Light Leak and the Date Stamp
    // before Film & paper, the Border last) differs from the bit order, and every group has exactly one section
    const std::vector<Section>& sections = panel_sections();
    const std::vector<std::string_view> panel_order = {"crop", "lens", "transform", "exposure", "white_balance", "calibration", "scene_curve", "light_leak", "date_stamp",
                                                       "film_paper", "print",       "grain",       "mist",       "halation",
                                                       "basic",     "tone_curve",   "color_mixer", "color_grading", "detail", "border"};
    // plan 15c task 5: Crop's section first, after the Histogram. Plan 18 task 5: Calibration's section (bit 16) right after White Balance
    // plan 19 task 3: the Detail group (bit 17) has its section, after Color Grading and before the Border
    // plan 20 task 5: the Lens group (bit 18) has its section right after Crop & Rotate
    // plan 21 task 4: the Transform group (bit 19) has its section right after Lens Corrections
    CHECK(sections.size() + 1 == kCopyGroups && panel_order.size() == sections.size());   // plan 24: the Masks group (bit 20) has no section (the masks list is its own panel)
    CopyMask seen = 0;
    for (size_t i = 0; i < sections.size() && i < panel_order.size(); ++i) {
        const std::optional<CopyGroup> g = copy_group_from_id(panel_order[i]);
        CHECK(g.has_value());
        if (!g) continue;
        CHECK(copy_group_title(*g) == sections[i].title);
        seen |= bit(*g);
    }
    CHECK(seen == (all_bits & ~bit(CopyGroup::Masks)));
}

// copy_crop_group (plan 15c task 2, P15c-R9): the seven geometry keys are one group, before the film, off in the look, never in the other groups' pastes.
void test_crop_group() {
    const std::vector<std::string> want = {"geometry.turn", "geometry.mirror", "geometry.angle", "geometry.cx", "geometry.cy", "geometry.w", "geometry.h"};
    CHECK(std::set<std::string>(copy_group_keys(CopyGroup::Crop).begin(), copy_group_keys(CopyGroup::Crop).end()) ==
          std::set<std::string>(want.begin(), want.end()));
    CHECK(copy_key_path("geometry.cx") == std::vector<std::string>({"geometry", "cx"}));
    CHECK(copy_group_id(CopyGroup::Crop) == "crop" && copy_group_from_id("crop") == CopyGroup::Crop && bit(CopyGroup::Crop) == CopyMask(1) << 15);
    CHECK(bundle_of(CopyGroup::Crop) == CopyBundle::BeforeFilm);
    CHECK(!(look_mask() & bit(CopyGroup::Crop)));
    const RenderSettings target, source = all_changed();
    const RenderSettings with = paste_settings(target, source, bit(CopyGroup::Crop));
    CHECK(with.geometry == source.geometry);
    RenderSettings only_geometry = target;   // nothing but the geometry moved
    only_geometry.geometry = source.geometry;
    CHECK(with == only_geometry);
    CHECK(paste_settings(target, source, all_bits & ~bit(CopyGroup::Crop)).geometry == Geometry{});   // unchecked: left as it is
    CHECK(paste_settings(source, target, look_mask()).geometry == source.geometry);
    // Reset of the section: the geometry back to the default, the rest kept
    RenderSettings r = source;
    reset_section(r, "crop");
    CHECK(r.geometry == Geometry{} && r.film == source.film && r.marks == source.marks);
    CHECK(non_default_groups(source, app_default_settings()) & bit(CopyGroup::Crop));
}

// calibration_group (plan 18 task 1, P18-R10): the seven calibration keys are one group at bit 16, before the film, in the look.
void test_calibration_group() {
    CHECK(copy_group_id(CopyGroup::Calibration) == "calibration" && copy_group_from_id("calibration") == CopyGroup::Calibration);
    CHECK(bit(CopyGroup::Calibration) == CopyMask(1) << 16 && kCopyGroups == 21);
    CHECK(bundle_of(CopyGroup::Calibration) == CopyBundle::BeforeFilm);
    CHECK(look_mask() & bit(CopyGroup::Calibration));
    const std::vector<std::string>& keys = copy_group_keys(CopyGroup::Calibration);
    CHECK(keys.size() == 7);
    CHECK(std::set<std::string>(keys.begin(), keys.end()) ==
          std::set<std::string>({"scene.shadows_tint", "scene.red_hue", "scene.red_saturation", "scene.green_hue", "scene.green_saturation",
                                 "scene.blue_hue", "scene.blue_saturation"}));
    CHECK(copy_key_path("scene.red_hue") == std::vector<std::string>({"scene", "red_hue"}));
}

// scene_keys_placed: Dehaze is in Basic, the six noise reduction keys in Grain (the panel section each sits in); the coverage test then
// holds all fourteen scene keys to exactly one group.
void test_scene_keys_placed() {
    const auto in = [](CopyGroup g, const std::string& k) {
        const std::vector<std::string>& v = copy_group_keys(g);
        return std::ranges::count(v, k) == 1;
    };
    CHECK(in(CopyGroup::Basic, "scene.dehaze"));
    for (const char* k : {"nr_luminance", "nr_luminance_detail", "nr_luminance_contrast", "nr_color", "nr_color_detail", "nr_color_smoothness"})
        CHECK(in(CopyGroup::Grain, std::string("scene.") + k));
    size_t scene_keys = 0;
    for (size_t i = 0; i < kCopyGroups; ++i)
        for (const std::string& k : copy_group_keys(group(i))) scene_keys += k.starts_with("scene.");
    CHECK(scene_keys == scene_numbers().size() && scene_keys == 14);
}

// old_sections: a saved list of section ids from before plan 18 has no "calibration", so Calibration is not checked (what the user picked
// is not changed); the look's ids have it.
void test_old_sections() {
    CHECK(!(mask_of({"exposure", "grain"}) & bit(CopyGroup::Calibration)));
    CHECK(mask_of(ids_of(look_mask())) & bit(CopyGroup::Calibration));
    CHECK(mask_of(ids_of(look_mask())) == look_mask());
    CHECK(mask_of({"calibration"}) == bit(CopyGroup::Calibration));
}

// detail_group (plan 19 task 1, P19-R11): the four sharpen keys are one group at bit 17, after the print, in the look.
void test_detail_group() {
    CHECK(copy_group_id(CopyGroup::Detail) == "detail" && copy_group_from_id("detail") == CopyGroup::Detail);
    CHECK(bundle_of(CopyGroup::Detail) == CopyBundle::AfterPrint);
    CHECK(bit(CopyGroup::Detail) == CopyMask(1) << 17 && kCopyGroups == 21);
    CHECK(look_mask() & bit(CopyGroup::Detail));
    const std::vector<std::string>& keys = copy_group_keys(CopyGroup::Detail);
    CHECK(keys.size() == 4);
    CHECK(std::set<std::string>(keys.begin(), keys.end()) ==
          std::set<std::string>({"sharpen.amount", "sharpen.radius", "sharpen.detail", "sharpen.masking"}));
    CHECK(copy_key_path("sharpen.amount") == std::vector<std::string>({"sharpen", "amount"}));
    size_t sharpen_keys = 0;   // the coverage test holds each to exactly one group
    for (size_t i = 0; i < kCopyGroups; ++i)
        for (const std::string& k : copy_group_keys(group(i))) sharpen_keys += k.starts_with("sharpen.");
    CHECK(sharpen_keys == sharpen_numbers().size() && sharpen_keys == 4);
}

// old_sections_detail: a saved list of section ids from before plan 19 has no "detail", so Detail is not checked; the look's ids have it.
void test_old_sections_detail() {
    CHECK(!(mask_of({"exposure", "grain"}) & bit(CopyGroup::Detail)));
    CHECK(mask_of(ids_of(look_mask())) & bit(CopyGroup::Detail));
    CHECK(mask_of({"detail"}) == bit(CopyGroup::Detail));
}

// paste_detail: only the four sharpen fields move; the scene adjustments and the edit stay the target's.
void test_paste_detail() {
    RenderSettings target;
    target.scene.dehaze = 7;
    target.scene.red_hue = -5;
    target.edit.clarity = 11;
    const RenderSettings source = all_changed();
    const RenderSettings r = paste_settings(target, source, bit(CopyGroup::Detail));
    CHECK(r.sharpen == source.sharpen && r.sharpen.on());
    CHECK(r.scene == target.scene && r.edit == target.edit);
    RenderSettings only = target;
    only.sharpen = source.sharpen;
    CHECK(r == only);
    // the other groups leave the sharpening alone
    CHECK(paste_settings(target, source, all_bits & ~bit(CopyGroup::Detail)).sharpen == Sharpen{});
    // Reset of the Detail group: the four back to the defaults, the rest kept
    RenderSettings reset = source;
    reset_section(reset, "detail");
    CHECK(reset.sharpen == Sharpen{} && reset.scene == source.scene && reset.edit == source.edit);
    CHECK(non_default_groups(source, app_default_settings()) & bit(CopyGroup::Detail));
    RenderSettings one = app_default_settings();
    one.sharpen.amount = 10;
    CHECK(non_default_groups(one, app_default_settings()) == bit(CopyGroup::Detail));
}

// paste_calibration: only the seven calibration fields move; Dehaze and the noise reduction stay the target's.
void test_paste_calibration() {
    RenderSettings target;
    target.scene.dehaze = 7;
    target.scene.nr_luminance = 5;
    target.scene.nr_color_smoothness = 80;
    const RenderSettings source = all_changed();
    const RenderSettings r = paste_settings(target, source, bit(CopyGroup::Calibration));
    CHECK(r.scene.shadows_tint == source.scene.shadows_tint && r.scene.red_hue == source.scene.red_hue &&
          r.scene.red_saturation == source.scene.red_saturation && r.scene.green_hue == source.scene.green_hue &&
          r.scene.green_saturation == source.scene.green_saturation && r.scene.blue_hue == source.scene.blue_hue &&
          r.scene.blue_saturation == source.scene.blue_saturation);
    CHECK(!r.scene.calibration_identity());
    CHECK(r.scene.dehaze == 7 && r.scene.nr_luminance == 5 && r.scene.nr_color_smoothness == 80);
    CHECK(r.scene.nr_luminance_detail == target.scene.nr_luminance_detail && r.scene.nr_color == target.scene.nr_color);
    RenderSettings only = target;   // nothing but the seven moved
    for (const std::string& k : copy_group_keys(CopyGroup::Calibration)) *scene_number(only.scene, k.substr(6)) = *scene_number(source.scene, k.substr(6));
    CHECK(r == only);
    // the groups of Basic and Grain move their own scene keys and not the calibration's
    const RenderSettings b = paste_settings(target, source, bit(CopyGroup::Basic));
    CHECK(b.scene.dehaze == source.scene.dehaze && b.scene.calibration_identity());
    const RenderSettings g = paste_settings(target, source, bit(CopyGroup::Grain));
    CHECK(g.scene.nr_color == source.scene.nr_color && g.scene.nr_luminance == source.scene.nr_luminance && g.scene.dehaze == 7 &&
          g.scene.calibration_identity());
    // Reset of the Calibration group: the seven back to the defaults, the rest kept
    RenderSettings reset = source;
    reset_section(reset, "calibration");
    CHECK(reset.scene.calibration_identity() && reset.scene.dehaze == source.scene.dehaze && reset.scene.nr_color == source.scene.nr_color);
    CHECK(non_default_groups(source, app_default_settings()) & bit(CopyGroup::Calibration));
}

// lens_group (plan 20 task 1, P20-R11): the four lens keys are one group at bit 18, before the film, a photo's own (not in the look).
void test_lens_group() {
    CHECK(copy_group_id(CopyGroup::Lens) == "lens" && copy_group_from_id("lens") == CopyGroup::Lens);
    CHECK(bundle_of(CopyGroup::Lens) == CopyBundle::BeforeFilm);
    CHECK(bit(CopyGroup::Lens) == CopyMask(1) << 18 && kCopyGroups == 21);
    CHECK(!(look_mask() & bit(CopyGroup::Lens)));   // like the crop: a photo's own
    CHECK(look_mask() == (all_bits & ~(bit(CopyGroup::Exposure) | bit(CopyGroup::WhiteBalance) | bit(CopyGroup::DateStamp) | bit(CopyGroup::LightLeak) |
                                       bit(CopyGroup::Crop) | bit(CopyGroup::Lens) | bit(CopyGroup::Transform) | bit(CopyGroup::Masks))));
    const std::vector<std::string>& keys = copy_group_keys(CopyGroup::Lens);
    CHECK(keys.size() == 13);   // plan 20b (P20b-R12): the four of plan 20 and the nine of the Manual tab and Defringe
    CHECK(std::set<std::string>(keys.begin(), keys.end()) ==
          std::set<std::string>({"lens.profile", "lens.ca", "lens.distortion", "lens.vignetting", "lens.manual_distortion", "lens.manual_vignetting", "lens.manual_midpoint",
                                 "lens.defringe_purple", "lens.defringe_purple_lo", "lens.defringe_purple_hi", "lens.defringe_green", "lens.defringe_green_lo",
                                 "lens.defringe_green_hi"}));
    CHECK(copy_key_path("lens.distortion") == std::vector<std::string>({"lens", "distortion"}));
    size_t lens_keys = 0;   // the coverage test holds each to exactly one group
    for (size_t i = 0; i < kCopyGroups; ++i)
        for (const std::string& k : copy_group_keys(group(i))) lens_keys += k.starts_with("lens.");
    CHECK(lens_keys == 13);
    CHECK(mask_of({"lens"}) == bit(CopyGroup::Lens));
    CHECK(!(mask_of(ids_of(look_mask())) & bit(CopyGroup::Lens)));   // a saved list from before plan 20 does not check Lens either
}

// paste_lens: only the four lens fields move; the crop and the scene adjustments stay the target's.
void test_paste_lens() {
    RenderSettings target;
    target.geometry.angle = 2;
    target.scene.dehaze = 7;
    const RenderSettings source = all_changed();
    const RenderSettings r = paste_settings(target, source, bit(CopyGroup::Lens));
    CHECK(r.lens == source.lens && !(r.lens == LensCorrection{}));
    CHECK(r.geometry == target.geometry && r.scene == target.scene);
    RenderSettings only = target;
    only.lens = source.lens;
    CHECK(r == only);
    // the other groups leave the lens alone; a paste onto a photo with no profile moves the values all the same
    CHECK(paste_settings(target, source, all_bits & ~bit(CopyGroup::Lens)).lens == LensCorrection{});
    CHECK(paste_settings(target, source, look_mask()).lens == target.lens);
}

// paste_lens_manual (plan 20b task 1): a paste of the Lens group alone moves the Manual and Defringe values too, and nothing else
void test_paste_lens_manual() {
    RenderSettings target;
    target.exposure_ev = 0.5;
    RenderSettings source;
    source.lens.manual_distortion = -40;
    source.lens.manual_vignetting = 30;
    source.lens.manual_midpoint = 65;
    source.lens.defringe = {7, 25, 60, 9, 45, 70};
    const RenderSettings r = paste_settings(target, source, bit(CopyGroup::Lens));
    CHECK(r.lens == source.lens && r.lens.defringe == source.lens.defringe && r.lens.manual_midpoint == 65);
    RenderSettings only = target;
    only.lens = source.lens;
    CHECK(r == only);
    CHECK(paste_settings(target, source, all_bits & ~bit(CopyGroup::Lens)).lens == target.lens);
}

// reset_lens: reset_section "lens" puts the four back on (LensCorrection{}), the rest kept.
void test_reset_lens() {
    const RenderSettings source = all_changed();
    RenderSettings reset = source;
    reset_section(reset, "lens");
    CHECK(reset.lens == LensCorrection{} && reset.lens.profile && reset.geometry == source.geometry && reset.scene == source.scene);
    CHECK(non_default_groups(source, app_default_settings()) & bit(CopyGroup::Lens));
    RenderSettings one = app_default_settings();
    one.lens.distortion = 80;
    CHECK(non_default_groups(one, app_default_settings()) == bit(CopyGroup::Lens));
    one = app_default_settings();
    one.lens.profile = false;
    CHECK(non_default_groups(one, app_default_settings()) == bit(CopyGroup::Lens));
}

// transform_group (plan 21 task 1, P21-R13): the eleven transform keys are one group at bit 19, before the film, a photo's own (not in the look).
void test_transform_group() {
    CHECK(copy_group_id(CopyGroup::Transform) == "transform" && copy_group_from_id("transform") == CopyGroup::Transform);
    CHECK(bundle_of(CopyGroup::Transform) == CopyBundle::BeforeFilm);
    CHECK(bit(CopyGroup::Transform) == CopyMask(1) << 19 && kCopyGroups == 21);
    CHECK(!(look_mask() & bit(CopyGroup::Transform)));   // like the crop and the lens: a photo's own
    CHECK(look_mask() == (all_bits & ~(bit(CopyGroup::Exposure) | bit(CopyGroup::WhiteBalance) | bit(CopyGroup::DateStamp) | bit(CopyGroup::LightLeak) |
                                       bit(CopyGroup::Crop) | bit(CopyGroup::Lens) | bit(CopyGroup::Transform) | bit(CopyGroup::Masks))));
    const std::vector<std::string>& keys = copy_group_keys(CopyGroup::Transform);
    CHECK(keys.size() == 11);
    CHECK(std::set<std::string>(keys.begin(), keys.end()) ==
          std::set<std::string>({"transform.upright", "transform.guides", "transform.solved", "transform.vertical", "transform.horizontal", "transform.rotate", "transform.aspect",
                                 "transform.scale", "transform.x_offset", "transform.y_offset", "transform.constrain"}));
    CHECK(copy_key_path("transform.x_offset") == std::vector<std::string>({"transform", "x_offset"}));
    size_t transform_keys = 0;   // the coverage test holds each to exactly one group
    for (size_t i = 0; i < kCopyGroups; ++i)
        for (const std::string& k : copy_group_keys(group(i))) transform_keys += k.starts_with("transform.");
    CHECK(transform_keys == 11);
    CHECK(mask_of({"transform"}) == bit(CopyGroup::Transform));
    CHECK(!(mask_of(ids_of(look_mask())) & bit(CopyGroup::Transform)));   // a saved list from before plan 21 does not check Transform either
}

// paste_upright (plan 21b task 1): a Transform-only paste carries the found mode and its solved values as they are
void test_paste_upright() {
    RenderSettings source;
    source.transform.upright = Upright::Vertical;
    source.transform.solved = {1.5, 0.1, -0.05, 0.2};
    const RenderSettings r = paste_settings(RenderSettings{}, source, bit(CopyGroup::Transform));
    CHECK(r.transform.upright == Upright::Vertical && r.transform.solved == source.transform.solved && r.transform == source.transform);
}

// paste_transform: only the ten transform fields move; the crop and the lens stay the target's.
void test_paste_transform() {
    RenderSettings target;
    target.geometry.angle = 2;
    target.lens.distortion = 70;
    const RenderSettings source = all_changed();
    const RenderSettings r = paste_settings(target, source, bit(CopyGroup::Transform));
    CHECK(r.transform == source.transform && !(r.transform == Transform{}));
    CHECK(r.geometry == target.geometry && r.lens == target.lens);
    RenderSettings only = target;
    only.transform = source.transform;
    CHECK(r == only);
    // the other groups leave the transform alone
    CHECK(paste_settings(target, source, all_bits & ~bit(CopyGroup::Transform)).transform == Transform{});
    CHECK(paste_settings(target, source, look_mask()).transform == target.transform);
}

// paste_transform_constrain (plan 21 task 4, P21-R7): with the photo's size, a Constrain Crop that is on fits the crop to the pasted transform in the same paste; off (or no size) leaves it
void test_paste_transform_constrain() {
    RenderSettings source;
    source.transform.vertical = -40;
    source.transform.constrain = true;
    RenderSettings target;   // the whole frame: the transformed picture does not cover its corners
    target.geometry.angle = 1;
    const PxSize photo{600, 400};
    const RenderSettings r = paste_settings(target, source, bit(CopyGroup::Transform), photo);
    CHECK(r.transform == source.transform);
    CHECK(r.geometry == constrain_crop(target.geometry, source.transform, photo.w, photo.h));
    CHECK(r.geometry.w < target.geometry.w && r.geometry.h < target.geometry.h);   // the transformed picture's corners are empty: the box shrank
    CHECK(paste_settings(target, source, bit(CopyGroup::Transform)).geometry == target.geometry);   // no size: as pasted
    CHECK(paste_settings(target, source, bit(CopyGroup::Exposure), photo).geometry == target.geometry);   // no Transform group: untouched
    RenderSettings off = source;
    off.transform.constrain = false;
    CHECK(paste_settings(target, off, bit(CopyGroup::Transform), photo).geometry == target.geometry);   // off before and after: untouched
    RenderSettings on = target;   // on in the target before the paste, off in the pasted transform: still fitted (the user's habit)
    on.transform.constrain = true;
    CHECK(paste_settings(on, off, bit(CopyGroup::Transform), photo).geometry == constrain_crop(on.geometry, off.transform, photo.w, photo.h));
    const RenderSettings flat = paste_settings(target, RenderSettings{}, bit(CopyGroup::Transform), photo);   // a transform that does nothing
    CHECK(flat.geometry == target.geometry);
}

// reset_transform: reset_section "transform" puts the ten back (Transform{}), the rest kept.
void test_reset_transform() {
    const RenderSettings source = all_changed();
    RenderSettings reset = source;
    reset_section(reset, "transform");
    CHECK(reset.transform == Transform{} && reset.geometry == source.geometry && reset.lens == source.lens);
    CHECK(non_default_groups(source, app_default_settings()) & bit(CopyGroup::Transform));
    RenderSettings one = app_default_settings();
    one.transform.vertical = 5;
    CHECK(non_default_groups(one, app_default_settings()) == bit(CopyGroup::Transform));
    one = app_default_settings();
    one.transform.guides = {{{0.1, 0.1}, {0.2, 0.9}}};   // guides while Off: still a difference the reset undoes
    CHECK(non_default_groups(one, app_default_settings()) == bit(CopyGroup::Transform));
}

}  // namespace

// masks_group (plan 24 task 12, P24-R9): bit 20, AfterPrint, one key "masks", not in the look; a paste replaces the target's whole list or, with the group
// off, leaves it
void test_masks_group() {
    CHECK(copy_group_id(CopyGroup::Masks) == "masks" && copy_group_from_id("masks") == CopyGroup::Masks);
    CHECK(bit(CopyGroup::Masks) == CopyMask(1) << 20 && kCopyGroups == 21);
    CHECK(bundle_of(CopyGroup::Masks) == CopyBundle::AfterPrint);
    CHECK(!(look_mask() & bit(CopyGroup::Masks)));
    CHECK(copy_group_keys(CopyGroup::Masks) == std::vector<std::string>({"masks"}));
    CHECK(copy_group_title(CopyGroup::Masks) == Str::MasksHead);
    RenderSettings target = app_default_settings();
    target.masks = {brush_mask(7, 4)};
    const RenderSettings source = all_changed();
    const RenderSettings on = paste_settings(target, source, bit(CopyGroup::Masks));
    CHECK(on.masks == source.masks && on.masks.size() == 2);   // the target's list is gone, ids as the source's
    RenderSettings only = target;   // nothing but the masks moved
    only.masks = source.masks;
    CHECK(on == only);
    const RenderSettings off = paste_settings(target, source, all_bits & ~bit(CopyGroup::Masks));
    CHECK(off.masks == target.masks);   // the group off: the target's own
    CHECK(paste_settings(target, source, 0) == target);
    // the groups: a source with no mask empties the target's list
    CHECK(paste_settings(target, RenderSettings{}, bit(CopyGroup::Masks)).masks.empty());
    const RenderSettings defaults = app_default_settings();
    CHECK(non_default_groups(source, defaults) & bit(CopyGroup::Masks));
    CHECK(non_default_groups(target, defaults) == bit(CopyGroup::Masks));
    RenderSettings r = source;
    reset_section(r, "masks");
    CHECK(r.masks.empty() && r.film == source.film && r.geometry == source.geometry);
}

// paste_shares (P24-R9): a pasted list shares the source's strokes by pointer (no JSON round trip, nothing re-baked); with the group off the target's pointers stay
void test_masks_paste_shares() {
    RenderSettings target;
    target.masks = {brush_mask(7, 4)};
    const RenderSettings source = all_changed();
    const RenderSettings on = paste_settings(target, source, all_bits);
    CHECK(on.masks.size() == 2);
    for (size_t k = 0; k < on.masks.size() && k < source.masks.size(); ++k) {
        CHECK(on.masks[k].id == source.masks[k].id);
        CHECK(on.masks[k].parts[0].strokes[0].get() == source.masks[k].parts[0].strokes[0].get());
    }
    const RenderSettings off = paste_settings(target, source, all_bits & ~bit(CopyGroup::Masks));
    CHECK(off.masks.size() == 1 && off.masks[0].parts[0].strokes[0].get() == target.masks[0].parts[0].strokes[0].get());
    const RenderSettings other = paste_settings(target, source, look_mask());   // the look alone: the same
    CHECK(other.masks[0].parts[0].strokes[0].get() == target.masks[0].parts[0].strokes[0].get());
}

// paste_moire (plan 25b task 4, P25b-R13): the Masks group moves the whole mask, so its moire goes with it; with the group off the target's mask is as it was
void test_paste_moire() {
    RenderSettings target = app_default_settings();
    target.masks = {brush_mask(7, 4)};
    RenderSettings source = app_default_settings();
    source.masks = {brush_mask(1, 3)};
    source.masks[0].moire = 40;
    CHECK(target.masks[0].moire == 0);
    const RenderSettings on = paste_settings(target, source, bit(CopyGroup::Masks));
    CHECK(on.masks.size() == 1 && on.masks[0].moire == 40 && on.masks == source.masks);
    const RenderSettings off = paste_settings(target, source, all_bits & ~bit(CopyGroup::Masks));
    CHECK(off.masks == target.masks && off.masks[0].moire == 0);
}

// paste_reset_no_masks (P24-R7): photos with no mask (no "masks" key in their JSON) paste, reset and answer non_default_groups without throwing; a Reset empties the list
void test_masks_paste_reset_no_masks() {
    const RenderSettings plain, defaults = app_default_settings();
    RenderSettings source = all_changed();
    source.masks.clear();
    CHECK(!render_settings_json(plain).contains("masks") && !render_settings_json(source).contains("masks"));
    CHECK(paste_settings(plain, source, all_bits).masks.empty());
    CHECK(paste_settings(plain, defaults, all_bits).masks.empty());
    CHECK(!(non_default_groups(plain, defaults) & bit(CopyGroup::Masks)) && !(non_default_groups(source, defaults) & bit(CopyGroup::Masks)));
    RenderSettings masked = all_changed();
    const RenderSettings reset = paste_settings(masked, defaults, all_bits);
    CHECK(reset.masks.empty() && non_default_groups(reset, defaults) == 0);
    RenderSettings want = defaults;   // as test_reset_equals_defaults: the photo's own seeds stay
    want.grain_seed = masked.grain_seed;
    want.marks.leak.seed = masked.marks.leak.seed;
    CHECK(reset == want);
}

// plan 25c (P25c-R10, owner 3a): the photo's auto state and its metered value are the Exposure group's keys, not never-copied. The section's ↺
// (plan 25c task 2, P25c-R6; the panel compares the photo's own state with automatic defaults): not lit by an automatic photo at its metered
// value (nothing to reset), lit by a photo set by hand, also at 0 EV (its ↺ makes it automatic again)
void test_exposure_group_auto() {
    std::cout << "exposure_group_auto\n";
    const std::vector<std::string>& keys = copy_group_keys(CopyGroup::Exposure);
    for (const char* k : {"auto_exposure", "ae_ev"}) {
        CHECK(std::ranges::count(keys, k) == 1);
        CHECK(std::ranges::count(copy_never_keys(), k) == 0);
    }
    RenderSettings untouched = app_default_settings();
    untouched.auto_exposure = true;
    RenderSettings a = untouched;
    a.ae_ev = 0.9;
    CHECK(!(non_default_groups(a, untouched) & bit(CopyGroup::Exposure)));
    a.auto_exposure = false;
    a.ae_ev = 0;
    CHECK(non_default_groups(a, untouched) == bit(CopyGroup::Exposure));   // set by hand at 0 EV
    a.exposure_ev = 0.7;
    CHECK(non_default_groups(a, untouched) == bit(CopyGroup::Exposure));
}

// P25c-R10: paste_auto, the target's (auto_exposure, exposure_ev, ae_ev) after a paste
void test_paste_auto() {
    std::cout << "paste_auto\n";
    const auto photo = [](bool automatic, double v, const char* film = "kodak_portra_400") {
        RenderSettings s = app_default_settings();
        s.film = film;
        s.auto_exposure = automatic;
        (automatic ? s.ae_ev : s.exposure_ev) = v;
        return s;
    };
    const auto is = [](const RenderSettings& r, bool automatic, double x, double a) {
        return r.auto_exposure == automatic && r.exposure_ev == x && r.ae_ev == a;
    };
    const CopyMask ex = bit(CopyGroup::Exposure), fp = bit(CopyGroup::FilmPaper);
    CHECK(is(paste_settings(photo(false, 0.7), photo(true, 0.9), ex), true, 0, 0.9));
    CHECK(is(paste_settings(photo(true, 1.2), photo(false, 0.7), ex), false, 0.7, 0));
    CHECK(is(paste_settings(photo(true, 1.2), photo(true, 0.9), ex), true, 0, 0.9));
    CHECK(is(paste_settings(photo(true, 1.2), photo(true, 0.9, "kodak_gold_200"), ex | fp), true, 0, 0.9));   // not metered again
    CHECK(is(paste_settings(photo(true, 1.2), photo(true, 0.9, "kodak_gold_200"), fp), true, 0, 0));   // another film: metered again
    CHECK(is(paste_settings(photo(true, 1.2), photo(true, 0.9), fp), true, 0, 1.2));   // the same film: kept
    CHECK(is(paste_settings(photo(false, 0.7), photo(true, 0.9, "kodak_gold_200"), fp), false, 0.7, 0));   // set by hand: kept
    RenderSettings reset = app_default_settings();   // Reset Settings: the defaults with auto exposure on
    reset.auto_exposure = true;
    CHECK(is(paste_settings(photo(false, 0.7), reset, (CopyMask(1) << kCopyGroups) - 1), true, 0, 0));
}

// ---- plan 29 task 1: the parts of the Exposure and White Balance groups ----

constexpr CopyMask pb(CopyPart p) { return part_bit(p); }
constexpr CopyMask kExposureParts = pb(CopyPart::ExposureAuto) | pb(CopyPart::ExposureValue) | pb(CopyPart::FilmExposure);
constexpr CopyMask kWbParts = pb(CopyPart::WbTemperature) | pb(CopyPart::WbTint);

// legacy_mask: a saved "exposure" / "white_balance" (app.json copy_sections, presets.json groups) is every part of the group: the same mask as all
// its part ids, the same paste as the three (two) parts, and ids_of writes it back as the old id (an older OTARU reads it)
void test_legacy_mask() {
    std::cout << "legacy_mask\n";
    const CopyMask old = mask_of({"exposure", "white_balance", "grain"});
    CHECK(old == (bit(CopyGroup::Exposure) | bit(CopyGroup::WhiteBalance) | bit(CopyGroup::Grain)));
    CHECK(mask_of({"exposure_auto", "exposure_value", "film_exposure", "wb_temperature", "wb_tint", "grain"}) == old);
    CHECK(ids_of(old) == std::vector<std::string>({"exposure", "white_balance", "grain"}));
    CHECK(ids_of(kExposureParts | kWbParts) == std::vector<std::string>({"exposure", "white_balance"}));
    CHECK(normalized(bit(CopyGroup::Exposure) | pb(CopyPart::FilmExposure)) == bit(CopyGroup::Exposure));
    const RenderSettings target, source = all_changed();
    CHECK(paste_settings(target, source, bit(CopyGroup::Exposure)) == paste_settings(target, source, kExposureParts));
    CHECK(paste_settings(target, source, bit(CopyGroup::WhiteBalance)) == paste_settings(target, source, kWbParts));
    RenderSettings automatic = app_default_settings();   // the group's four exposure keys move as before for an automatic source too
    automatic.auto_exposure = true;
    automatic.ae_ev = 0.9;
    automatic.camera_filter = "hoya_r1";
    CHECK(paste_settings(source, automatic, bit(CopyGroup::Exposure)) == paste_settings(source, automatic, kExposureParts));
    // the section ↺ and the copy groups stay by group: copy_group_from_id knows no part id
    for (size_t j = 0; j < kCopyParts; ++j) CHECK(!copy_group_from_id(copy_part_id(CopyPart(j))));
    CHECK(group_of(CopyPart::FilmExposure) == CopyGroup::Exposure && group_of(CopyPart::WbTint) == CopyGroup::WhiteBalance);
    CHECK(pb(CopyPart::ExposureAuto) == CopyMask(1) << 21 && pb(CopyPart::WbTint) == CopyMask(1) << 25);   // after the 21 group bits
}

// round_trip: any choice of parts is written as ids and read back as the same (normalized) mask
void test_round_trip() {
    std::cout << "round_trip\n";
    for (const CopyMask m : {pb(CopyPart::ExposureAuto), pb(CopyPart::FilmExposure) | pb(CopyPart::WbTint), look_mask() | pb(CopyPart::ExposureValue),
                             pb(CopyPart::ExposureAuto) | pb(CopyPart::ExposureValue) | bit(CopyGroup::WhiteBalance), all_bits, look_mask()}) {
        CHECK(mask_of(ids_of(m)) == normalized(m));
        CHECK(normalized(normalized(m)) == normalized(m));
    }
    CHECK(ids_of(pb(CopyPart::FilmExposure) | pb(CopyPart::WbTint) | bit(CopyGroup::Grain)) ==
          std::vector<std::string>({"grain", "film_exposure", "wb_tint"}));
    CHECK(ids_of(pb(CopyPart::ExposureAuto) | pb(CopyPart::ExposureValue)) == std::vector<std::string>({"exposure_auto", "exposure_value"}));
    CHECK(mask_of({"wb_temperature"}) == pb(CopyPart::WbTemperature));
}

RenderSettings photo_at(bool automatic, double v, const char* filter = "none") {
    RenderSettings s = app_default_settings();
    s.film = "kodak_portra_400";
    s.camera_filter = filter;
    s.film_exposure_ev = 0.5;
    s.auto_exposure = automatic;
    (automatic ? s.ae_ev : s.exposure_ev) = v;
    return s;
}

// exposure_auto_only: the Auto part alone moves the auto state (and the metered value with it), not the exposure value, the camera filter or the film exposure
void test_exposure_auto_only() {
    std::cout << "exposure_auto_only\n";
    const CopyMask a = pb(CopyPart::ExposureAuto);
    const auto is = [](const RenderSettings& r, bool automatic, double x, double ae) { return r.auto_exposure == automatic && r.exposure_ev == x && r.ae_ev == ae; };
    RenderSettings source = photo_at(true, 0.9);
    source.film_exposure_ev = -1;
    const RenderSettings manual = photo_at(false, 0.7, "hoya_r1");
    RenderSettings r = paste_settings(photo_at(false, 0.7), source, a);
    CHECK(is(r, true, 0, 0.9) && r.film_exposure_ev == 0.5 && r.camera_filter == "none");
    r = paste_settings(manual, source, a);   // another camera filter: the source's value was metered through its own, so metered again
    CHECK(is(r, true, 0, 0) && r.camera_filter == "hoya_r1" && r.film_exposure_ev == 0.5);
    CHECK(is(paste_settings(photo_at(true, 1.2), photo_at(false, 0.4), a), false, 1.2, 0));   // off: set by hand at the exposure it showed
    CHECK(paste_settings(manual, photo_at(false, 0.4), a) == manual);   // set by hand on both: nothing
    CHECK(is(paste_settings(photo_at(true, 1.2), source, a), true, 0, 0.9));
    RenderSettings other_film = photo_at(true, 1.2);   // P25c-R10 as before: the Auto part pasted, the source's metered value stays
    other_film.film = "kodak_gold_200";
    CHECK(is(paste_settings(other_film, source, a | bit(CopyGroup::FilmPaper)), true, 0, 0.9));
    r = paste_settings(other_film, source, a);   // fix round 1: Auto alone onto another film: the source's value was its own film's, so metered again
    CHECK(is(r, true, 0, 0) && r.film == "kodak_gold_200");
    // the Exposure value part alone: the camera filter and the exposure the source showed, set by hand
    const CopyMask v = pb(CopyPart::ExposureValue);
    r = paste_settings(photo_at(true, 1.2), photo_at(true, 0.9, "hoya_r1"), v);
    CHECK(is(r, false, 0.9, 0) && r.camera_filter == "hoya_r1" && r.film_exposure_ev == 0.5);
    r = paste_settings(photo_at(true, 1.2), photo_at(false, -0.3), v);
    CHECK(is(r, false, -0.3, 0));
    // neither Auto nor the group: a film change re-meters an automatic photo (P25c-R10)
    CHECK(is(paste_settings(photo_at(true, 1.2), other_film, bit(CopyGroup::FilmPaper) | pb(CopyPart::FilmExposure)), true, 0, 0));
    // Auto and Exposure value together are the group's four keys
    r = paste_settings(manual, source, a | v);
    CHECK(is(r, true, 0, 0.9) && r.camera_filter == "none" && r.film_exposure_ev == 0.5);
}

// film_exposure_only: the Film exposure part alone moves film_exposure_ev and nothing of the camera exposure
void test_film_exposure_only() {
    std::cout << "film_exposure_only\n";
    RenderSettings source = photo_at(false, 1.5, "hoya_r1");
    source.film_exposure_ev = -2;
    for (const RenderSettings& target : {photo_at(true, 1.2), photo_at(false, 0.7)}) {
        RenderSettings want = target;
        want.film_exposure_ev = -2;
        CHECK(paste_settings(target, source, pb(CopyPart::FilmExposure)) == want);
    }
}

constexpr Vec2 kShotXy{0.3457, 0.3585};   // a target's as-shot light (about 5000 K, inside the sliders)

RenderSettings wb(bool custom, double k = 6500, double tint = 0) {
    RenderSettings s = app_default_settings();
    s.wb_custom = custom;
    if (custom) s.wb_temperature_k = k, s.wb_tint = tint;
    return s;
}

// one row alone (`row` is "wb_temperature_k" or "wb_tint"): the row takes the source's value (an As Shot source: the target's own as-shot value), the
// other row keeps the value the panel showed (an As Shot target: its as-shot value, the panel's set_value)
void check_wb_row(const char* row, CopyMask m) {
    const char* other = std::string_view(row) == "wb_tint" ? "wb_temperature_k" : "wb_tint";
    const auto shown = [](const RenderSettings& s, const char* id) { return get_value(s, id, kShotXy); };
    const RenderSettings shot = wb(false), custom = wb(true, 7000, -12), source = wb(true, 4000, 25);
    // As Shot target: on custom, the row from the source, the other row the as-shot one it showed
    RenderSettings r = paste_settings(shot, source, m, std::nullopt, kShotXy);
    CHECK(r.wb_custom && shown(r, row) == shown(source, row) && shown(r, other) == shown(shot, other));
    CHECK(paste_needs_as_shot(shot, source, m) && !paste_needs_as_shot(custom, source, m) && !paste_needs_as_shot(shot, shot, m));
    // custom target: the other row keeps its stored value exactly
    r = paste_settings(custom, source, m);
    CHECK(r.wb_custom && shown(r, row) == shown(source, row) && shown(r, other) == shown(custom, other));
    // an As Shot source: the row back to the target's own as-shot value, the other row kept
    r = paste_settings(custom, shot, m, std::nullopt, kShotXy);
    CHECK(r.wb_custom && shown(r, row) == shown(shot, row) && shown(r, other) == shown(custom, other));
    CHECK(paste_settings(shot, shot, m) == shot);
    // the as-shot light unknown (a photo whose headers cannot be read): the white balance as it was
    CHECK(paste_settings(shot, source, m) == shot && paste_settings(custom, shot, m) == custom);
    // nothing else moves
    RenderSettings want = custom;
    want.wb_temperature_k = r.wb_temperature_k, want.wb_tint = r.wb_tint;
    CHECK(r == want);
}

void test_wb_temperature_only() {
    std::cout << "wb_temperature_only\n";
    check_wb_row("wb_temperature_k", pb(CopyPart::WbTemperature));
}

void test_wb_tint_only() {
    std::cout << "wb_tint_only\n";
    check_wb_row("wb_tint", pb(CopyPart::WbTint));
    CHECK(!paste_needs_as_shot(wb(false), wb(true, 4000, 25), kWbParts) && !paste_needs_as_shot(wb(false), wb(true, 4000, 25), bit(CopyGroup::WhiteBalance)));
}

int main() {
    test_legacy_mask();
    test_round_trip();
    test_exposure_auto_only();
    test_film_exposure_only();
    test_wb_temperature_only();
    test_wb_tint_only();
    test_exposure_group_auto();
    test_paste_auto();
    test_coverage();
    test_masks_group();
    test_masks_paste_shares();
    test_paste_moire();
    test_masks_paste_reset_no_masks();
    test_each_group();
    test_never_copied();
    test_look_default();
    test_camera_filter_with_exposure();
    test_identity();
    test_reset_equals_defaults();
    test_ids();
    test_titles();
    test_crop_group();
    test_calibration_group();
    test_scene_keys_placed();
    test_old_sections();
    test_paste_calibration();
    test_detail_group();
    test_old_sections_detail();
    test_paste_detail();
    test_lens_group();
    test_paste_lens();
    test_paste_lens_manual();
    test_reset_lens();
    test_transform_group();
    test_paste_transform();
    test_paste_upright();
    test_paste_transform_constrain();
    test_reset_transform();
    return check_result();
}
