// app_film_key: the film thumbnail's key (plan 14b task 2, P14b-R4): which settings keys are in it (key_fields, a coverage
// check that fails for a new settings key nobody decided about), what changes it, the hex form, current_settings, and the
// engine stamp. No window, no GPU, no photo files.
// argv[1]: a scratch folder under the build tree (the stamp's fake data folder); only the files made here are removed.
#include <QCoreApplication>
#include <QStringList>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <random>
#include <set>
#include <string>

#include "app/controls.hpp"
#include "app/data_guard.hpp"
#include "app/edits.hpp"
#include "app/film_key.hpp"
#include "app/library.hpp"
#include "engine/settings_json.hpp"
#include "tests/check.hpp"

using namespace otaru;
using namespace otaru::app;
namespace fs = std::filesystem;

namespace {

// Settings keys that are NOT in the key, each with the reason. A new settings key must be in the key text or here.
const std::set<std::string> kNotInKey = {
    "auto_exposure",  // the app's one switch is the key's ae byte (P14b-R4); the photo's value is never read
    "ae_ev",          // the metered value of that switch, derived from the photo and the film (P14b-R4)
    "output_space",   // a thumbnail is always sRGB, before the monitor LUT (research 5.7)
};

std::set<std::string> field_names(const nlohmann::json& j) {   // top-level keys, and "edit.<member>" for the edit layer's
    std::set<std::string> v;
    for (auto it = j.begin(); it != j.end(); ++it) {
        v.insert(it.key());
        if (it.key() == "edit")
            for (auto m = it->begin(); m != it->end(); ++m) v.insert("edit." + m.key());
    }
    return v;
}

// One mask with one brush stroke (plan 24): the settings' JSON holds "masks" only when the list is not empty.
std::vector<Mask> one_mask(double y = 0.5) {
    Mask m;
    m.id = 1;
    MaskPart p;
    p.id = 2;
    Stroke s;
    s.pts = {pack_point({0.2, y}), pack_point({0.8, y})};
    p.strokes = {StrokeRef(s)};
    m.parts = {p};
    return {m};
}

void test_key_fields() {
    RenderSettings with_masks;
    with_masks.masks = one_mask();   // plan 24: RenderSettings{} has no "masks" key
    const auto all = field_names(render_settings_json(with_masks));
    CHECK(all.contains("masks"));
    RenderSettings cropped;
    cropped.masks = one_mask();
    cropped.geometry.angle = 1;   // plan 15c task 3: an identity geometry is left out of the key text (old caches stay valid)
    cropped.scene.dehaze = 1;     // plan 18 (P18-R8): likewise an identity scene
    cropped.sharpen.amount = 1;   // plan 19 (P19-R2): likewise sharpening that is off
    cropped.transform.vertical = 1;   // plan 21 (P21-R13): likewise a transform that does nothing
    cropped.invert = true;            // plan 29 task 4: likewise the Paper Invert while off
    const auto in_key = field_names(nlohmann::json::parse(film_settings_text(cropped)));
    for (const auto& k : all) {
        const bool in = in_key.contains(k), listed = kNotInKey.contains(k);
        if (!in && !listed) std::fprintf(stderr, "key_fields: '%s' is neither in the key nor listed: decide: key or not\n", k.c_str());
        CHECK(in || listed);
        if (in && listed) std::fprintf(stderr, "key_fields: '%s' is listed as not in the key but is in it\n", k.c_str());
        CHECK(!(in && listed));
    }
    for (const auto& k : kNotInKey) {
        if (!all.contains(k)) std::fprintf(stderr, "key_fields: '%s' is listed but is not a settings key\n", k.c_str());
        CHECK(all.contains(k));
    }
    for (const auto& k : in_key) CHECK(all.contains(k));
    CHECK(in_key.contains("edit.contrast"));
    CHECK(in_key.contains("grain_seed"));
    CHECK(in_key.contains("marks"));   // plan 15: the marks (and the leak seed with them) are in the key
    CHECK(in_key.contains("geometry"));
    CHECK(in_key.contains("scene"));
    CHECK(in_key.contains("lens"));   // plan 20 (P20-R11): the default lens is on, and on is in the key
    CHECK(in_key.contains("masks"));   // plan 24 (P24-R10): the film thumbnail shows the masks
}

uint64_t key_of(const RenderSettings& s, uint64_t id = 7, bool ae = false, const char* stamp = "v-1") {
    return film_key(id, s, ae, stamp);
}

// plan 25c (P25c-R11): thumb_exposure's ae byte, 0 switch off, 1 on and the photo automatic, 2 on and set by hand; film_key's bytes 0 and 1 are
// the keys of before plan 25c (the bool's '\0' and '\1', built here as film_key built them), byte 2 another key
void test_ae_byte() {
    std::printf("ae_byte\n");
    RenderSettings a = app_default_settings();
    a.auto_exposure = true;
    a.ae_ev = 0.9;
    RenderSettings u = app_default_settings();
    u.auto_exposure = false;
    u.exposure_ev = 0.7;
    for (const bool on : {false, true}) {
        RenderSettings sa = a, su = u;
        CHECK_EQ(thumb_exposure(sa, on), on ? 1 : 0);
        CHECK_EQ(thumb_exposure(su, on), on ? 2 : 0);
        CHECK(sa.auto_exposure == on && sa.ae_ev == 0 && su.auto_exposure == on && su.ae_ev == 0);
        CHECK(sa.exposure_ev == 0 && su.exposure_ev == 0.7);
    }
    const auto old_key = [](uint64_t id, const RenderSettings& s, bool ae, std::string_view stamp) {
        std::string bytes(8, '\0');
        for (int i = 0; i < 8; ++i) bytes[size_t(i)] = char(id >> (8 * i));
        bytes += ae ? '\1' : '\0';
        bytes += '\0';   // OutputGamut::Oklch
        bytes += stamp;
        bytes += '\n';
        bytes += film_settings_text(s);
        return fnv1a64(bytes);
    };
    CHECK_EQ(film_key(7, u, 0, "v-1"), old_key(7, u, false, "v-1"));
    for (const bool leak : {true, false}) {   // marks_rev: a photo with a date or a leak has a new key
        RenderSettings lit = u;
        (leak ? lit.marks.leak.active : lit.marks.stamp.active) = true;
        CHECK(film_key(7, lit, 0, "v-1") != old_key(7, lit, false, "v-1"));
    }
    CHECK_EQ(film_key(7, u, 1, "v-1"), old_key(7, u, true, "v-1"));
    CHECK(film_key(7, u, 2, "v-1") != film_key(7, u, 1, "v-1") && film_key(7, u, 2, "v-1") != film_key(7, u, 0, "v-1"));
}

// plan 24 (P24-R7, R10): no masks is no "masks" key, so the film key and the Standard Preview tag are those of before plan 24; a mask, and each
// change to it, moves both
void test_masks_key() {
    const RenderSettings base = app_default_settings();
    CHECK(base.masks.empty() && film_settings_text(base).find("masks") == std::string::npos);
    const uint64_t k0 = key_of(base), t0 = standard_tag(7, base, OutputGamut::Oklch, "v-1");
    RenderSettings m = base;
    m.masks = one_mask();
    const uint64_t k1 = key_of(m), t1 = standard_tag(7, m, OutputGamut::Oklch, "v-1");
    CHECK(k1 != k0 && t1 != t0);
    RenderSettings moved = base;
    moved.masks = one_mask(0.6);
    CHECK(key_of(moved) != k1 && key_of(moved) != k0 && standard_tag(7, moved, OutputGamut::Oklch, "v-1") != t1);
    RenderSettings amount = m;
    amount.masks[0].amount = 50;
    CHECK(key_of(amount) != k1);
    RenderSettings cleared = m;
    cleared.masks.clear();   // the last mask deleted: the key of no masks again
    CHECK_EQ(key_of(cleared), k0);
    CHECK_EQ(standard_tag(7, cleared, OutputGamut::Oklch, "v-1"), t0);
}

// plan 25b (P25b-R11): a mask's moire moves the key and the Standard Preview tag; moire 0 writes no "moire", so the key and the tag are
// the ones measured here (one_mask()); they move when a settings key is added (last: marks.stamp.camera)
void test_moire_key() {
    RenderSettings m = app_default_settings();
    m.masks = one_mask();
    const uint64_t k1 = key_of(m), t1 = standard_tag(7, m, OutputGamut::Oklch, "v-1");
    RenderSettings a = m, b = m;
    a.masks[0].moire = 40;
    b.masks[0].moire = 41;
    const uint64_t ka = key_of(a), kb = key_of(b), ta = standard_tag(7, a, OutputGamut::Oklch, "v-1");
    std::printf("moire_key: moire 0 key 0x%016llx tag 0x%016llx (expected: 0xa24101bbef23cf1c, 0x175ac3c253254262); moire 40 key 0x%016llx tag "
                "0x%016llx, moire 41 key 0x%016llx\n",
                (unsigned long long)k1, (unsigned long long)t1, (unsigned long long)ka, (unsigned long long)ta, (unsigned long long)kb);
    CHECK(k1 == 0xa24101bbef23cf1cull && t1 == 0x175ac3c253254262ull && film_settings_text(m).find("moire") == std::string::npos);
    CHECK(ka != k1 && kb != ka && kb != k1 && ta != t1);
    a.masks[0].moire = 0;   // back to 0: the key of no moire again
    CHECK(key_of(a) == k1 && standard_tag(7, a, OutputGamut::Oklch, "v-1") == t1);
}

void test_changes() {
    const RenderSettings base = app_default_settings();
    const uint64_t k0 = key_of(base);
    CHECK_EQ(key_of(base), k0);   // deterministic

    // in-key fields: each one changes the key
    std::vector<std::pair<const char*, RenderSettings>> in;
    auto add = [&](const char* what, auto f) {
        RenderSettings s = base;
        f(s);
        in.emplace_back(what, s);
    };
    add("film", [](RenderSettings& s) { s.film = "kodak_ektar_100"; });
    add("print", [](RenderSettings& s) { s.print = "kodak_supra_endura"; });
    add("scan_film", [](RenderSettings& s) { s.scan_film = !s.scan_film; });
    add("invert", [](RenderSettings& s) { s.invert = true; });   // plan 29 task 4 (off: no key, the key of before)
    add("exposure_ev", [](RenderSettings& s) { s.exposure_ev += 0.5; });
    add("film_exposure_ev", [](RenderSettings& s) { s.film_exposure_ev += 0.5; });
    add("print_exposure", [](RenderSettings& s) { s.print_exposure += 0.1; });
    add("y_filter_shift", [](RenderSettings& s) { s.y_filter_shift += 1; });
    add("paper_grade", [](RenderSettings& s) { s.paper_grade = "4"; });
    add("camera_filter", [](RenderSettings& s) { s.camera_filter = "hoya_r1"; });
    add("grain_seed", [](RenderSettings& s) { s.grain_seed += 1; });
    add("grain_active", [](RenderSettings& s) { s.grain_active = !s.grain_active; });
    add("halation_amount", [](RenderSettings& s) { s.halation_amount += 0.5; });
    add("wb_custom", [](RenderSettings& s) { s.wb_custom = !s.wb_custom; });
    add("wb_temperature_k", [](RenderSettings& s) { s.wb_temperature_k += 100; });
    add("edit.contrast", [](RenderSettings& s) { s.edit.contrast += 10; });
    add("mist", [](RenderSettings& s) { s.mist.active = !s.mist.active; });
    add("enlarger_mist", [](RenderSettings& s) { s.enlarger_mist.strength += 0.1; });
    add("unsharp_amount", [](RenderSettings& s) { s.unsharp_amount += 0.1; });
    add("dir_gamma", [](RenderSettings& s) { s.dir_gamma_r_to_g = 0.3; });
    add("film_development_time", [](RenderSettings& s) { s.film_development_time = 9.0; });
    add("scene_curve", [](RenderSettings& s) { s.scene_curve.rgb.parametric.highlights = 25; });
    add("tone_curve", [](RenderSettings& s) { s.tone_curve.luma.parametric.darks = -25; });
    add("marks.border", [](RenderSettings& s) { s.marks.border.style = "black"; });   // plan 15 (P15-R5): the marks are in the key
    add("marks.stamp", [](RenderSettings& s) { s.marks.stamp.active = true; });
    add("marks.leak", [](RenderSettings& s) { s.marks.leak.active = true; });
    add("marks.leak.seed", [](RenderSettings& s) { s.marks.leak.seed += 1; });
    for (const auto& [what, s] : in) {
        if (key_of(s) == k0) std::fprintf(stderr, "changes: '%s' does not change the key\n", what);
        CHECK(key_of(s) != k0);
    }

    // not in the key
    RenderSettings s = base;
    s.auto_exposure = !s.auto_exposure;
    CHECK_EQ(key_of(s), k0);
    s = base;
    s.ae_ev = 2.5;
    CHECK_EQ(key_of(s), k0);
    s = base;
    s.output_space = "Display P3";
    CHECK_EQ(key_of(s), k0);

    // the other inputs
    CHECK(key_of(base, 7, true) != k0);
    CHECK(key_of(base, 8) != k0);
    CHECK(key_of(base, 7, false, "v-2") != k0);
    CHECK(film_key(7, base, false, "v-1", OutputGamut::Cam16Classic) != k0);   // the output gamut (final review I2)
    CHECK_EQ(film_key(7, base, false, "v-1", OutputGamut::Oklch), k0);

    // 1,000 random settings: the same twice, and different from each other
    std::mt19937 rng(14);
    std::uniform_real_distribution<double> u(-3, 3);
    std::set<uint64_t> seen;
    for (int i = 0; i < 1000; ++i) {
        RenderSettings r = base;
        r.exposure_ev = u(rng);
        r.print_exposure = 1 + u(rng) / 10;
        r.edit.contrast = u(rng) * 10;
        r.grain_seed = uint32_t(rng());
        const uint64_t k = key_of(r, 99, i % 2 == 0);
        CHECK_EQ(key_of(r, 99, i % 2 == 0), k);
        seen.insert(k);
    }
    CHECK_EQ(seen.size(), size_t(1000));
}

// plan 15c task 3 (T2-M2, T2-M3): the identity geometry is not in the key text, so a key made before plan 15c is the same; any
// other geometry changes the key
void test_geometry_key() {
    RenderSettings base = app_default_settings();
    base.lens.profile = false;   // plan 20 (P20-R11): a lens that is off is not in the key text
    nlohmann::json pre = render_settings_json(base);
    for (const char* k : {"auto_exposure", "ae_ev", "output_space", "geometry", "scene", "sharpen", "lens", "transform", "invert"})
        pre.erase(k);   // the text before plan 15c (and plans 18, 19) (the lens off, plan 20; Invert off, plan 29)
    CHECK_EQ(film_settings_text(base), pre.dump());
    CHECK(film_settings_text(base).find("geometry") == std::string::npos);
    const uint64_t k0 = key_of(base);
    RenderSettings g = base;
    g.geometry.turn = 1;
    CHECK(key_of(g) != k0);
    g = base;
    g.geometry.w = 0.5;
    CHECK(key_of(g) != k0);
    g = base;
    g.geometry.angle = -2;
    CHECK(key_of(g) != k0 && key_of(g) != key_of(base));
    CHECK_EQ(key_of(RenderSettings(base)), k0);
}

// plan 19 task 1 (P19-R2): sharpening that is off (amount 0, whatever the idle fields) is not in the key text, so a key made before plan 19 is the
// same; any amount changes the key
void test_sharpen_key() {
    RenderSettings base = app_default_settings();
    base.lens.profile = false;   // plan 20 (P20-R11): a lens that is off is not in the key text
    nlohmann::json pre = render_settings_json(base);
    for (const char* k : {"auto_exposure", "ae_ev", "output_space", "geometry", "scene", "sharpen", "lens", "transform", "invert"}) pre.erase(k);   // the text before plan 19 (the lens off, plan 20)
    CHECK_EQ(film_settings_text(base), pre.dump());
    CHECK(film_settings_text(base).find("\"sharpen\"") == std::string::npos);
    const uint64_t k0 = key_of(base);
    RenderSettings idle = base;
    idle.sharpen.radius = 2.5;   // no amount: it changes nothing
    CHECK(!idle.sharpen.on() && !(idle.sharpen == Sharpen{}));
    CHECK(film_settings_text(idle).find("\"sharpen\"") == std::string::npos);
    CHECK_EQ(film_settings_text(idle), pre.dump());
    CHECK_EQ(key_of(idle), k0);
    RenderSettings g = base;
    g.sharpen.amount = 10;
    CHECK(film_settings_text(g).find("\"sharpen\"") != std::string::npos);
    CHECK(key_of(g) != k0);
    g.sharpen.radius = 2;
    CHECK(key_of(g) != k0);
    CHECK_EQ(key_of(RenderSettings(base)), k0);
}

// plan 18 task 1 (P18-R8): the identity scene (a field idle for its amount's 0 included) is not in the key text, so a key made before plan 18 is the
// same; any other scene changes the key
void test_scene_key() {
    RenderSettings base = app_default_settings();
    base.lens.profile = false;   // plan 20 (P20-R11): a lens that is off is not in the key text
    nlohmann::json pre = render_settings_json(base);
    for (const char* k : {"auto_exposure", "ae_ev", "output_space", "geometry", "scene", "sharpen", "lens", "transform", "invert"}) pre.erase(k);   // the text before plan 18 (and plan 19) (the lens off, plan 20)
    CHECK_EQ(film_settings_text(base), pre.dump());
    CHECK(film_settings_text(base).find("\"scene\"") == std::string::npos);
    const uint64_t k0 = key_of(base);
    RenderSettings idle = base;
    idle.scene.nr_luminance_detail = 80;   // no amount: it changes nothing, so it is identity
    CHECK(idle.scene.identity() && !(idle.scene == SceneAdjust{}));
    CHECK_EQ(film_settings_text(idle), pre.dump());
    CHECK_EQ(key_of(idle), k0);
    RenderSettings g = base;
    g.scene.dehaze = 10;
    CHECK(film_settings_text(g).find("\"scene\"") != std::string::npos);
    CHECK(key_of(g) != k0);
    g = base;
    g.scene.red_hue = -5;
    CHECK(key_of(g) != k0);
    g = base;
    g.scene.nr_color = 1;
    CHECK(key_of(g) != k0);
    CHECK_EQ(key_of(RenderSettings(base)), k0);
}

// plan 21 task 1 (P21-R13): a transform that does nothing (Transform{}, or Off with only guides and Constrain) is not in the key text, so a key made before plan 21 is
// the same; any value (or Guided) is in it and changes the key
void test_transform_key() {
    RenderSettings base = app_default_settings();
    base.lens.profile = false;   // plan 20 (P20-R11): a lens that is off is not in the key text
    nlohmann::json pre = render_settings_json(base);
    for (const char* k : {"auto_exposure", "ae_ev", "output_space", "geometry", "scene", "sharpen", "lens", "transform", "invert"}) pre.erase(k);   // the text before plan 21
    CHECK_EQ(film_settings_text(base), pre.dump());
    CHECK(film_settings_text(base).find("\"transform\"") == std::string::npos);
    const uint64_t k0 = key_of(base);
    RenderSettings idle = base;   // Off: guides and Constrain change nothing
    idle.transform.guides = {{{0.1, 0.2}, {0.3, 0.9}}, {{0.7, 0.1}, {0.8, 0.8}}};
    idle.transform.constrain = true;
    CHECK(!idle.transform.acts() && !(idle.transform == Transform{}));
    CHECK(film_settings_text(idle).find("\"transform\"") == std::string::npos);
    CHECK_EQ(film_settings_text(idle), pre.dump());
    CHECK_EQ(key_of(idle), k0);
    RenderSettings g = base;
    g.transform.vertical = -20;
    CHECK(film_settings_text(g).find("\"transform\"") != std::string::npos);
    CHECK(key_of(g) != k0);
    g.transform.vertical = -21;
    CHECK(key_of(g) != k0 && key_of(g) != key_of(base));
    g = base;
    g.transform.upright = Upright::Guided;
    CHECK_EQ(key_of(g), k0);   // plan 21 task 2: Guided with no guides does not act
    g.transform.guides = idle.transform.guides;
    CHECK(key_of(g) != k0);
    g = base;
    g.transform.scale = 110;
    CHECK(key_of(g) != k0);
    CHECK_EQ(key_of(RenderSettings(base)), k0);
    // plan 21 task 4: Constrain Crop is not in the picture (it moved the crop, which is in the key): toggling it on a transformed photo leaves the key
    g = base;
    g.transform.vertical = -20;
    const uint64_t kt = key_of(g);
    g.transform.constrain = true;
    CHECK_EQ(key_of(g), kt);
    CHECK_EQ(film_settings_text(g), [&] { RenderSettings h = g; h.transform.constrain = false; return film_settings_text(h); }());
    g.transform.guides = idle.transform.guides;   // Off: the guides are not in the key either
    CHECK_EQ(key_of(g), kt);
    g.transform.upright = Upright::Guided;   // on: they are
    CHECK(key_of(g) != kt);
}

// plan 20 task 1 (P20-R11): a lens that is off is not in the key text, so a key made before plan 20 is the same; a lens that is on (the default) is in it,
// so every edited photo's film thumbnail key changes once on purpose
void test_lens_key() {
    RenderSettings off = app_default_settings();
    off.lens.profile = false;
    nlohmann::json pre = render_settings_json(off);
    for (const char* k : {"auto_exposure", "ae_ev", "output_space", "geometry", "scene", "sharpen", "lens", "transform", "invert"}) pre.erase(k);   // the text before plan 20
    CHECK_EQ(film_settings_text(off), pre.dump());
    CHECK(film_settings_text(off).find("\"lens\"") == std::string::npos);
    const uint64_t k_off = key_of(off);
    RenderSettings idle = off;
    idle.lens.distortion = 60;   // the switch is off: an idle number changes nothing
    idle.lens.ca = false;
    CHECK_EQ(film_settings_text(idle), pre.dump());
    CHECK_EQ(key_of(idle), k_off);
    const RenderSettings on = app_default_settings();   // the lens is on
    CHECK(on.lens.profile && on.lens == LensCorrection{});
    CHECK(film_settings_text(on).find("\"lens\"") != std::string::npos);
    CHECK(key_of(on) != k_off);
    RenderSettings g = on;
    g.lens.distortion = 80;
    CHECK(key_of(g) != key_of(on));
    g = on;
    g.lens.ca = false;
    CHECK(key_of(g) != key_of(on));
    g = on;
    g.lens.vignetting = 0;
    CHECK(key_of(g) != key_of(on));
    CHECK_EQ(key_of(RenderSettings(on)), key_of(on));
}

// plan 20b task 1 (P20b-R12): old_key_kept. A lens that is off with a neutral Manual tab and no Defringe is not in the key text (the key of plan 20); a Manual
// value or a Defringe amount puts the effective lens in it, an idle field does not move it
void test_lens_key_manual() {
    RenderSettings off = app_default_settings();
    off.lens.profile = false;
    const std::string text = film_settings_text(off);
    const uint64_t k_off = key_of(off);
    nlohmann::json pre = render_settings_json(off);
    for (const char* k : {"auto_exposure", "ae_ev", "output_space", "geometry", "scene", "sharpen", "lens", "transform", "invert"}) pre.erase(k);
    CHECK_EQ(text, pre.dump());
    RenderSettings idle = off;   // idle fields: the midpoint with no amount, the hues of a colour at 0, the profile's own values
    idle.lens.manual_midpoint = 80;
    idle.lens.defringe.purple_lo = 10, idle.lens.defringe.green_hi = 90;
    idle.lens.distortion = 60;
    CHECK_EQ(film_settings_text(idle), text);
    CHECK_EQ(key_of(idle), k_off);
    RenderSettings m = off;
    m.lens.manual_distortion = 10;
    CHECK(film_settings_text(m).find("\"manual_distortion\":10.0") != std::string::npos && key_of(m) != k_off);
    RenderSettings v = off;
    v.lens.manual_vignetting = -5;
    CHECK(key_of(v) != k_off);
    RenderSettings d = off;
    d.lens.defringe.green = 3;
    CHECK(key_of(d) != k_off);
    RenderSettings d2 = d;
    d2.lens.defringe.purple_lo = 5;   // purple at 0 stays idle with Defringe on
    CHECK_EQ(key_of(d2), key_of(d));
    d2.lens.defringe.green_lo = 5;
    CHECK(key_of(d2) != key_of(d));
    RenderSettings mid = v;
    mid.lens.manual_midpoint = 30;
    CHECK(key_of(mid) != key_of(v));
    RenderSettings on = app_default_settings();   // the profile on: the Manual tab moves the key
    RenderSettings on_m = on;
    on_m.lens.manual_distortion = 10;
    CHECK(key_of(on_m) != key_of(on));
}

void test_hex() {
    CHECK_EQ(film_key_hex(0), std::string("0000000000000000"));
    CHECK_EQ(film_key_hex(0xABCDEF0123456789ull), std::string("abcdef0123456789"));
    const std::string h = film_key_hex(0x00000000000000FFull);
    CHECK_EQ(h.size(), size_t(16));
    CHECK_EQ(std::stoull(h, nullptr, 16), 0xFFull);
}

void test_current_settings() {
    PhotoRecord r;
    r.start = app_default_settings();
    CHECK(current_settings(r) == r.start);   // an empty record
    RenderSettings a = r.start, b = r.start;
    a.exposure_ev = 1;
    b.exposure_ev = 2;
    HistoryStep sa, sb;
    sa.settings = a;
    sb.settings = b;
    r.steps = {sa, sb};
    r.position = 0;
    CHECK(current_settings(r) == r.start);
    r.position = 1;
    CHECK(current_settings(r) == a);
    r.position = 2;
    CHECK(current_settings(r) == b);
}

void write_file(const fs::path& p, size_t n) {
    std::ofstream(p, std::ios::binary) << std::string(n, 'x');
}

void test_stamp(const fs::path& dir) {
    fs::create_directories(dir / "sub");
    write_file(dir / "a.bin", 10);
    write_file(dir / "sub" / "b.bin", 20);
    const std::string s0 = engine_stamp_of(dir);
    CHECK_EQ(engine_stamp_of(dir), s0);
    CHECK(!s0.empty());
    CHECK(s0.find('-') != std::string::npos);   // the version, "-r", the render revision, "-", the hash
    // the render revision is in the stamp, so raising it moves every film thumbnail key and Standard Preview tag
    const std::string rev = "-r" + std::to_string(kRenderRev) + "-";
    const size_t at = s0.find(rev);
    CHECK(at != std::string::npos);
    if (at != std::string::npos) {
        std::string next = s0;
        next.replace(at, rev.size(), "-r" + std::to_string(kRenderRev + 1) + "-");
        const RenderSettings s;
        CHECK(film_key(1, s, 0, s0) != film_key(1, s, 0, next));
        CHECK(standard_tag(1, s, OutputGamut::Oklch, s0) != standard_tag(1, s, OutputGamut::Oklch, next));
    }
    write_file(dir / "sub" / "b.bin", 21);   // size
    const std::string s1 = engine_stamp_of(dir);
    CHECK(s1 != s0);
    fs::last_write_time(dir / "a.bin", fs::last_write_time(dir / "a.bin") + std::chrono::hours(1));   // mtime only
    const std::string s2 = engine_stamp_of(dir);
    CHECK(s2 != s1);
    write_file(dir / "c.bin", 1);   // a new file
    CHECK(engine_stamp_of(dir) != s2);
    CHECK_EQ(&engine_stamp(), &engine_stamp());   // once per process
    CHECK_EQ(engine_stamp(), engine_stamp());
    std::error_code ec;
    for (const char* f : {"a.bin", "c.bin"}) fs::remove(dir / f, ec);
    fs::remove(dir / "sub" / "b.bin", ec);
    fs::remove(dir / "sub", ec);
    fs::remove(dir, ec);
}

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    const QStringList args = QCoreApplication::arguments();
    if (args.size() < 2) {
        std::fprintf(stderr, "usage: test_app_film_key <scratch folder under the build tree>\n");
        return 2;
    }
    const fs::path t = normal_path(fs::path(args[1].toStdWString())), root = build_root();
    CHECK(data_dir_refusal(t, root, {}).empty());
    if (!data_dir_refusal(t, root, {}).empty()) return 1;
    std::error_code ec;
    fs::remove_all(t, ec);
    fs::create_directories(t);

    test_ae_byte();
    test_key_fields();
    test_changes();
    test_geometry_key();
    test_scene_key();
    test_sharpen_key();
    test_lens_key();
    test_lens_key_manual();
    test_transform_key();
    test_masks_key();
    test_moire_key();
    test_hex();
    test_current_settings();
    test_stamp(t / "data");

    fs::remove_all(t, ec);
    return check_result();
}
