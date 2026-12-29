// app_edit_widgets: the Color Mixer's and Color Grading's calculations without Qt (plan 12 tasks 7 and 8, P12-R8, P12-R9,
// P12-R10): which settings field a tab's row is (hsl_field), what typing a value there changes, the 24 History names, the
// section resets; the wheel's geometry, gesture and layout (app/grade_math). The widgets themselves are driven by
// gui_drag_cc0_edit_hsl and gui_drag_cc0_edit_grading.
#include <chrono>
#include <cmath>
#include <numbers>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "app/controls.hpp"
#include "app/copy_settings.hpp"
#include "app/grade_math.hpp"
#include "app/history.hpp"
#include "engine/edit_layer.hpp"
#include "engine/mask.hpp"
#include "tests/check.hpp"

using namespace otaru;
using namespace otaru::app;

namespace {

constexpr Vec2 kAsShot{0.3380, 0.3510};
constexpr std::string_view kTabKey[3] = {"hue", "saturation", "luminance"};

double HslBand::*const kMember[3] = {&HslBand::hue, &HslBand::saturation, &HslBand::luminance};

const Section* mixer() {
    for (const Section& s : panel_sections())
        if (s.title == Str::SecColorMixer) return &s;
    return nullptr;
}

// hsl_field(tab, row) is "edit_hsl_<colour>_<hue|saturation|luminance>", and the section lists them tab by tab.
void test_fields() {
    const Section* m = mixer();
    CHECK(m != nullptr);
    if (!m) return;
    CHECK_EQ(m->controls.size(), size_t(24));
    for (int tab = 0; tab < 3; ++tab)
        for (int row = 0; row < 8; ++row) {
            const std::string want = "edit_hsl_" + std::string(kHslNames[size_t(row)]) + "_" + std::string(kTabKey[tab]);
            CHECK(hsl_field(tab, row) == want);
            CHECK(m->controls[size_t(tab * 8 + row)].id == want);
            CHECK(m->controls[size_t(tab * 8 + row)].type == ControlType::Slider);
        }
}

// The Hue tab's eight rows hold hsl[i].hue; typing a value in the Saturation tab's third row sets hsl[2].saturation only.
void test_rows() {
    RenderSettings s;
    for (int i = 0; i < 8; ++i) s.edit.hsl[size_t(i)].hue = 10 * (i + 1) - 40;
    for (int row = 0; row < 8; ++row) CHECK_EQ(get_value(s, hsl_field(0, row), kAsShot), s.edit.hsl[size_t(row)].hue);
    RenderSettings t;
    set_value(t, hsl_field(1, 2), 35, kAsShot);
    RenderSettings want;
    want.edit.hsl[2].saturation = 35;
    CHECK(t == want);
    for (int tab = 0; tab < 3; ++tab)
        for (int row = 0; row < 8; ++row) {   // every field writes its own member and nothing else
            RenderSettings u;
            set_value(u, hsl_field(tab, row), -17, kAsShot);
            RenderSettings w;
            w.edit.hsl[size_t(row)].*kMember[tab] = -17;
            CHECK(u == w);
            reset_value(u, hsl_field(tab, row), kAsShot);
            CHECK(u == RenderSettings{});
        }
}

// Switching the tab is a view: hsl_field reads nothing and writes nothing, so a History of the settings gains no step.
void test_tabs_view_only() {
    RenderSettings s;
    s.edit.hsl[3].luminance = 12;
    History h(s);
    const size_t steps = h.steps();
    for (int tab = 0; tab < 3; ++tab)
        for (int row = 0; row < 8; ++row) (void)hsl_field(tab, row);
    CHECK(h.current() == s && h.steps() == steps);
}

void test_step_labels() {
    const ProfileChoices none;
    RenderSettings s;
    s.edit.hsl[0].hue = 20;
    s.edit.hsl[4].luminance = -35;
    s.edit.hsl[7].saturation = 5;
    for (const Lang l : {Lang::En, Lang::Ko}) {
        set_language(l);
        const bool en = l == Lang::En;
        CHECK(step_label("edit_hsl_red_hue", s, kAsShot, none) == (en ? L"HSL Red Hue +20" : L"HSL 빨강 색상 +20"));
        CHECK(step_label("edit_hsl_aqua_luminance", s, kAsShot, none) ==
              (en ? L"HSL Aqua Luminance -35" : L"HSL 아쿠아 명도 -35"));
        CHECK(step_label("edit_hsl_magenta_saturation", s, kAsShot, none) ==
              (en ? L"HSL Magenta Saturation +5" : L"HSL 자홍 채도 +5"));
        CHECK(step_label("color_mixer_reset", s, kAsShot, none) == (en ? L"Color Mixer Reset" : L"컬러 믹서 되돌림"));
        for (int tab = 0; tab < 3; ++tab)   // all 24 ids have a label in both languages, ASCII in English
            for (int row = 0; row < 8; ++row) {
                const std::wstring name = step_label(hsl_field(tab, row), s, kAsShot, none);
                CHECK(name.starts_with(L"HSL ") && name != widen(hsl_field(tab, row)));
                if (en)
                    for (const wchar_t c : name) CHECK(c < 0x80);
            }
        for (const Str id : {Str::SecColorMixer, Str::HslHue, Str::HslSaturation, Str::HslLuminance, Str::HslRed,
                             Str::HslOrange, Str::HslYellow, Str::HslGreen, Str::HslAqua, Str::HslBlue, Str::HslPurple,
                             Str::HslMagenta})
            CHECK(!tr(id, Lang::En).empty() && !tr(id, Lang::Ko).empty());
    }
    set_language(Lang::En);
}

// The Color Mixer reset: hsl all zero and the points emptied together, nothing else touched, one step; undo restores both.
void test_reset() {
    RenderSettings s;
    for (int tab = 0; tab < 3; ++tab)
        for (int row = 0; row < 8; ++row) set_value(s, hsl_field(tab, row), 9, kAsShot);
    s.edit.points.push_back(PointColor{});
    s.edit.contrast = 4;
    s.edit.grade_shadows.saturation = 0.4;
    RenderSettings want = s;
    want.edit.hsl = {};
    want.edit.points.clear();
    History h(s);
    RenderSettings r = s;
    reset_section(r, "color_mixer");
    CHECK(r == want);
    CHECK(r.edit.hsl_identity() && r.edit.points.empty());
    CHECK_EQ(r.edit.contrast, 4.0);
    CHECK(h.commit(r, "color_mixer_reset", std::chrono::steady_clock::now()));
    CHECK(h.current() == want && h.steps() == 1);
    CHECK(h.undo().has_value());
    CHECK(h.current() == s);   // both come back together
    CHECK(h.current().edit.points.size() == 1 && h.current().edit.hsl[2].hue == 9.0);
    // Basic's reset leaves the mixer alone
    RenderSettings b = s;
    reset_section(b, "basic");
    CHECK(b.edit.hsl == s.edit.hsl && b.edit.points == s.edit.points);
}

// Plan 14c task 4 (P14c-R8): every one of the twelve sections has a ↺: reset_section(id) is paste_settings(s, defaults, that group) and one step
// named "<group id>_reset" (Basic's, Color Mixer's and Color Grading's keep theirs); pressing again changes nothing; it changes s exactly when the ↺ is
// on (non_default_groups). The panel's own widgets (the ↺ per header, its enabling, one change per press) are driven by the edit self-test.
void test_group_resets() {
    RenderSettings s = app_default_settings();
    s.exposure_ev = 1;
    s.wb_custom = true;
    s.wb_tint = 12;
    s.scene_curve.rgb.points = {{0, 0}, {0.5, 0.6}, {1, 1}};
    s.film = "kodak_ektar_100";
    s.print_exposure = 1.5;
    s.grain_blur = 1;
    s.mist.active = true;
    s.halation_amount = 2;
    s.edit.contrast = 4;
    s.tone_curve.luma.points = {{0, 0}, {0.4, 0.3}, {1, 1}};
    s.edit.hsl[3].hue = 7;
    s.edit.grade_shadows.saturation = 0.4;
    s.grain_seed = 4321;
    s.marks.border.style = "black";   // plan 15 (P15-R6): the three marks groups
    s.marks.stamp.active = true;
    s.marks.leak.amount = 2;
    s.marks.leak.seed = 5;
    s.geometry.angle = 3;   // plan 15c: the Crop group
    s.scene.red_hue = 10;   // plan 18: the Calibration group
    s.sharpen.amount = 10;  // plan 19: the Detail group
    s.lens.distortion = 60; // plan 20: the Lens group
    s.transform.vertical = 10;   // plan 21: the Transform group
    Mask mask;                   // plan 24: the Masks group
    mask.id = 1;
    s.masks = {mask};
    const RenderSettings defaults = app_default_settings();
    CHECK(non_default_groups(s, defaults) == (CopyMask(1) << kCopyGroups) - 1);
    for (size_t i = 0; i < kCopyGroups; ++i) {
        const std::string id(copy_group_id(CopyGroup(i)));
        History h(s);
        RenderSettings r = s;
        reset_section(r, id);
        CHECK(r == paste_settings(s, defaults, CopyMask(1) << i) && r != s && r.grain_seed == 4321 && r.marks.leak.seed == 5);
        CHECK(h.commit(r, id + "_reset", std::chrono::steady_clock::now()) && h.steps() == 1);
        RenderSettings again = r;
        reset_section(again, id);
        CHECK(again == r);   // pressed again: nothing changes, so the panel reports nothing
        CHECK(!(non_default_groups(r, defaults) & (CopyMask(1) << i)));
        CHECK(h.undo().has_value() && h.current() == s);
    }
    RenderSettings fp = s;
    reset_section(fp, "film_paper");
    CHECK(fp.film.empty() && fp.print_exposure == 1.5 && fp.grain_blur == 1);   // film None; the Print and Grain sections stay
}

// The 24 ids' ranges are edit_numbers()'s.
void test_table_matches_model() {
    int found = 0;
    for (int tab = 0; tab < 3; ++tab)
        for (int row = 0; row < 8; ++row) {
            const Control* c = find_control(hsl_field(tab, row));
            CHECK(c != nullptr);
            if (!c) continue;
            for (const EditNumber& n : edit_numbers())
                if (n.key == c->id.substr(5)) {
                    ++found;
                    CHECK(c->min == n.min && c->max == n.max && c->def == n.def);
                    CHECK(c->step == 1 && !c->unit.has_value());
                }
        }
    CHECK_EQ(found, 24);
}

// ---- Color Grading (task 8, P12-R10) ----

constexpr QPointF kCentre{100, 100};
constexpr double kRadius = 80;
constexpr std::string_view kWheelId[kWheelCount] = {"edit_grade_shadows", "edit_grade_midtones", "edit_grade_highlights",
                                                    "edit_grade_global"};

GradeWheel EditLayer::*const kWheelMember[kWheelCount] = {&EditLayer::grade_shadows, &EditLayer::grade_midtones,
                                                          &EditLayer::grade_highlights, &EditLayer::grade_global};

const Section* grading() {
    for (const Section& s : panel_sections())
        if (s.title == Str::SecColorGrading) return &s;
    return nullptr;
}

void test_grading_table() {
    const Section* g = grading();
    CHECK(g != nullptr);
    if (!g) return;
    CHECK(&panel_sections().end()[-3] == g && panel_sections().end()[-2].title == Str::SecDetail && panel_sections().back().title == Str::SecBorder);   // the last but Detail (plan 19) and the Border (plan 15) of the right panel
    int wheels = 0, lum = 0;
    for (const Control& c : g->controls) {
        const int w = grade_wheel_index(c.id);
        if (c.type == ControlType::Wheels) {
            ++wheels;
            CHECK(w >= 0 && c.id == kWheelId[w]);
        } else if (w >= 0) {
            ++lum;
            CHECK(c.id == std::string(kWheelId[w]) + "_luminance" && c.type == ControlType::Slider);
            CHECK(c.min == -1 && c.max == 1 && c.def == 0 && c.step == 0.01 && !c.unit.has_value());
        }
    }
    CHECK_EQ(wheels, kWheelCount);
    CHECK_EQ(lum, kWheelCount);
    CHECK(grade_wheel_index("edit_contrast") < 0 && grade_wheel_index("exposure_ev") < 0);
    const Control* b = find_control("edit_blending");
    const Control* l = find_control("edit_balance");
    CHECK(b && l);
    if (b && l) {
        CHECK(b->type == ControlType::Slider && b->min == 0 && b->max == 100 && b->def == 50 && b->step == 1);
        CHECK(l->type == ControlType::Slider && l->min == -100 && l->max == 100 && l->def == 0 && l->step == 1);
    }
    for (const Control& c : g->controls) {   // the sliders' ranges are edit_numbers()'s, the one source
        if (c.type != ControlType::Slider) continue;
        bool found = false;
        for (const EditNumber& n : edit_numbers())
            if (n.key == c.id.substr(5)) {
                found = true;
                CHECK(c.min == n.min && c.max == n.max && c.def == n.def);
            }
        CHECK(found);
    }
}

// wheel_roundtrip
void test_wheel_roundtrip() {
    for (const double hue : {0.0, 90.0, 200.0, 359.0})
        for (const double sat : {0.2, 0.7, 1.0}) {
            const GradeWheel w{hue, sat, 0.35};
            const GradeWheel r = wheel_at(handle_of(w, kCentre, kRadius), kCentre, kRadius, w.luminance);
            CHECK_NEAR(std::remainder(r.hue - hue, 360.0), 0.0, 1e-9);   // red may come back a hair below 360
            CHECK(r.hue >= 0 && r.hue < 360);
            CHECK_NEAR(r.saturation, sat, 1e-9);
            CHECK_EQ(r.luminance, 0.35);
        }
    // outside the rim the saturation is 1, at the centre 0 and the hue stays
    CHECK_EQ(wheel_at({100 + 300, 100}, kCentre, kRadius, 0).saturation, 1.0);
    CHECK_NEAR(wheel_at({100, 100 - 500}, kCentre, kRadius, 0).hue, 330.0, 1e-9);   // up on the screen: between magenta and red
    const GradeWheel c = wheel_at(kCentre, kCentre, kRadius, 0, 200);
    CHECK_EQ(c.saturation, 0.0);
    CHECK_EQ(c.hue, 200.0);
    // Resolve's wheel: red upper left, yellow left, green lower left, cyan lower right, blue right, magenta upper right
    const std::pair<double, double> places[] = {{0, 120}, {60, 180}, {120, 240}, {180, 300}, {240, 0}, {300, 60}};   // hue, angle
    for (const auto& [hue, angle] : places) {
        const QPointF p = handle_of({hue, 1, 0}, kCentre, kRadius);
        const double a = angle * std::numbers::pi / 180;
        CHECK_NEAR(p.x(), kCentre.x() + kRadius * std::cos(a), 1e-9);
        CHECK_NEAR(p.y(), kCentre.y() - kRadius * std::sin(a), 1e-9);
    }
}

// What the panel does with a gesture's reports: set the wheel in the settings and commit on a final one.
struct Rig {
    RenderSettings s;
    History h;
    int dragging = 0, finals = 0;
    WheelGesture g;
    int wheel;
    explicit Rig(int w, RenderSettings start = {}) : s(start), h(start), wheel(w) {
        g.set(s.edit.*kWheelMember[w]);
        g.on_change = [this](const GradeWheel& v, bool drag, bool merge) {
            s.edit.*kWheelMember[wheel] = v;
            if (drag) {
                ++dragging;
            } else {
                ++finals;
                h.commit(s, kWheelId[wheel], std::chrono::steady_clock::now(), merge);   // the panel's Change{id, dragging, merge}
            }
        };
    }
};

// drag_one_step: press, three moves, release -> three dragging Changes and one final one; one new step "Color Grading Shadows".
void test_drag_one_step() {
    const ProfileChoices none;
    for (const double radius : {kRadius, 25.0}) {   // the same on the big wheel and the small one
        RenderSettings start;
        start.edit.grade_shadows.luminance = 0.2;
        Rig r(kShadowsWheel, start);
        r.g.press(handle_of(r.g.wheel(), kCentre, radius), kCentre, radius);   // on the handle: nothing moves yet
        CHECK(r.dragging == 0 && r.finals == 0);
        r.g.move(handle_of({30, 0.3, 0}, kCentre, radius), kCentre, radius);
        r.g.move(handle_of({60, 0.5, 0}, kCentre, radius), kCentre, radius);
        r.g.move(handle_of({90, 0.7, 0}, kCentre, radius), kCentre, radius);
        CHECK_EQ(r.dragging, 3);
        CHECK_EQ(r.finals, 0);
        CHECK(r.h.steps() == 0);
        r.g.release();
        CHECK_EQ(r.dragging, 3);
        CHECK_EQ(r.finals, 1);
        CHECK(r.h.steps() == 1 && r.h.position() == 1);
        CHECK_NEAR(r.s.edit.grade_shadows.hue, 90, 1e-9);
        CHECK_NEAR(r.s.edit.grade_shadows.saturation, 0.7, 1e-9);
        CHECK_EQ(r.s.edit.grade_shadows.luminance, 0.2);   // the drag leaves the luminance
        CHECK(r.h.current() == r.s);
        for (const Lang l : {Lang::En, Lang::Ko}) {
            set_language(l);
            CHECK(step_label(r.h.step(0).control, r.h.step(0).settings, kAsShot, none) ==
                  (l == Lang::En ? L"Color Grading Shadows" : L"색 보정 섀도"));
        }
        set_language(Lang::En);
        r.g.release();   // a second let-go reports nothing
        CHECK_EQ(r.finals, 1);
        // a press with no move that changes nothing reports nothing at its release
        r.g.press(handle_of(r.g.wheel(), kCentre, radius), kCentre, radius);
        r.g.release();
        CHECK(r.finals == 1 && r.h.steps() == 1);
    }
}

// double_click_resets: only that wheel returns to GradeWheel{}, one step.
void test_double_click_resets() {
    RenderSettings start;
    start.edit.grade_shadows = {200, 0.6, 0.4};
    start.edit.grade_highlights = {30, 0.5, -0.2};
    Rig r(kShadowsWheel, start);
    r.g.double_click();
    CHECK(r.finals == 1 && r.dragging == 0 && r.h.steps() == 1);
    CHECK(r.s.edit.grade_shadows == GradeWheel{});
    CHECK(r.s.edit.grade_highlights == start.edit.grade_highlights);
    r.g.release();   // the let-go after the double click reports nothing
    CHECK(r.finals == 1);
    CHECK(r.h.undo().has_value() && r.h.current() == start);
}

// A real double-click is Qt's press, release, double-click, release: the first press jumps the handle and its release makes a
// step; the double-click must not make a second one: one step in all, and the wheel is GradeWheel{} (fix round 1).
void test_real_double_click_one_step() {
    for (const bool from_rest : {false, true}) {
        RenderSettings start;
        if (!from_rest) start.edit.grade_shadows = {200, 0.6, 0.4};
        Rig r(kShadowsWheel, start);
        r.g.press({150, 60}, kCentre, kRadius);   // away from the handle: it jumps there
        r.g.release();
        r.g.double_click();
        r.g.release();
        CHECK(r.s.edit.grade_shadows == GradeWheel{});
        CHECK(r.h.steps() == (from_rest ? 0u : 1u));   // from rest: click and reset cancel; else one step to the reset
        CHECK(r.h.current() == r.s);
        if (!from_rest) {
            CHECK(r.h.undo().has_value() && r.h.current() == start);   // one undo lands on the original
        }
    }
}

// views_view_only: the five views change no settings and add no step; each shows the wheels it should.
void test_views_view_only() {
    RenderSettings s;
    s.edit.grade_shadows = {200, 0.6, 0.4};
    s.edit.blending = 70;
    History h(s);
    const size_t steps = h.steps();
    const int shown[kViewCount][3] = {{kMidtonesWheel, kShadowsWheel, kHighlightsWheel},
                             {kShadowsWheel, -1, -1},
                             {kMidtonesWheel, -1, -1},
                             {kHighlightsWheel, -1, -1},
                             {kGlobalWheel, -1, -1}};
    for (int v = 0; v < kViewCount; ++v) {
        const GradeLayout l = grade_layout(318, GradeView(v));
        CHECK_EQ(l.items.size(), v == 0 ? size_t(3) : size_t(1));
        for (size_t i = 0; i < l.items.size(); ++i) CHECK_EQ(l.items[i].wheel, shown[v][i]);
        CHECK(l.height > 0);
    }
    CHECK(h.current() == s && h.steps() == steps);   // grade_layout reads and writes no settings
}

// three_way_layout
void test_three_way_layout() {
    const GradeLayout l = grade_layout(318, GradeView::ThreeWay);
    const GradeSlot *mid = nullptr, *sh = nullptr, *hi = nullptr;
    for (const GradeSlot& s : l.items) (s.wheel == kMidtonesWheel ? mid : s.wheel == kShadowsWheel ? sh : hi) = &s;
    CHECK(mid && sh && hi && l.items.size() == 3);
    if (!(mid && sh && hi)) return;
    CHECK(sh->wheel == kShadowsWheel && hi->wheel == kHighlightsWheel);
    const auto c = [](const GradeSlot& s) { return s.wheel_rect.center(); };
    CHECK(c(*mid).y() < c(*sh).y() && c(*mid).y() < c(*hi).y());   // Midtones above the other two
    CHECK(c(*sh).x() < c(*mid).x() && c(*mid).x() < c(*hi).x());   // and between them
    CHECK_NEAR(c(*mid).x(), 159, 1e-9);                            // centred in the panel
    CHECK(c(*sh).y() == c(*hi).y());
    for (const GradeSlot& s : l.items) {
        CHECK(s.compact && s.wheel_rect.width() == s.wheel_rect.height());
        CHECK(s.slider.top() >= s.wheel_rect.bottom() && s.slider.width() > 60 && s.slider.height() == 20);   // its own Luminance
        CHECK(s.caption.bottom() <= s.wheel_rect.top());
        CHECK(s.slider.bottom() <= l.height && s.slider.left() >= 0 && s.slider.right() <= 318);
        CHECK(s.wheel_rect.width() >= 100);   // the small wheels stay big enough to drag
    }
    CHECK(mid->slider.bottom() <= sh->caption.top());   // no overlap between the rows
    CHECK(sh->slider.right() <= hi->slider.left());
    // a drag on the small Shadows wheel is the same one step as on the big one (WheelGesture does not know the size)
    const GradeLayout big = grade_layout(318, GradeView::Shadows);
    CHECK(big.items.size() == 1 && !big.items[0].compact && big.items[0].wheel_rect.width() > sh->wheel_rect.width());
    CHECK(big.items[0].slider.width() == 318);
    // a narrower or wider card keeps the same arrangement
    for (const double w : {300.0, 318.0, 420.0}) {
        const GradeLayout n = grade_layout(w, GradeView::ThreeWay);
        CHECK(n.items.size() == 3 && n.items[0].wheel_rect.center().y() < n.items[1].wheel_rect.center().y());
        for (const GradeSlot& s : n.items) CHECK(s.slider.left() >= 0 && s.slider.right() <= w);
    }
}

// luminance_slider and Blending / Balance: ranges, History names in both languages.
void test_luminance_and_names() {
    const ProfileChoices none;
    RenderSettings s;
    set_value(s, "edit_grade_shadows_luminance", 0.2, kAsShot);
    CHECK_EQ(s.edit.grade_shadows.luminance, 0.2);
    CHECK_EQ(get_value(s, "edit_grade_shadows_luminance", kAsShot), 0.2);
    set_value(s, "edit_grade_global_luminance", 7, kAsShot);   // clamped to 1
    CHECK_EQ(s.edit.grade_global.luminance, 1.0);
    set_value(s, "edit_blending", 70, kAsShot);
    set_value(s, "edit_balance", -30, kAsShot);
    CHECK(s.edit.blending == 70 && s.edit.balance == -30);
    set_value(s, "edit_grade_global_luminance", 0, kAsShot);
    s.edit.grade_shadows.luminance = 0.2;
    s.edit.grade_midtones = {10, 0.5, 0};
    for (const Lang l : {Lang::En, Lang::Ko}) {
        set_language(l);
        const bool en = l == Lang::En;
        CHECK(step_label("edit_grade_shadows_luminance", s, kAsShot, none) ==
              (en ? L"Shadows Luminance +0.20" : L"섀도 명도 +0.20"));
        CHECK(step_label("edit_grade_midtones", s, kAsShot, none) == (en ? L"Color Grading Midtones" : L"색 보정 중간톤"));
        CHECK(step_label("edit_grade_highlights", s, kAsShot, none) ==
              (en ? L"Color Grading Highlights" : L"색 보정 하이라이트"));
        CHECK(step_label("edit_grade_global", s, kAsShot, none) == (en ? L"Color Grading Global" : L"색 보정 전체"));
        CHECK(step_label("edit_blending", s, kAsShot, none) == (en ? L"Blending 70" : L"블렌딩 70"));
        CHECK(step_label("edit_balance", s, kAsShot, none) == (en ? L"Balance -30" : L"밸런스 -30"));
        CHECK(step_label("color_grading_reset", s, kAsShot, none) == (en ? L"Color Grading Reset" : L"색 보정 되돌림"));
    }
    set_language(Lang::En);
}

// reset: all four wheels, Blending and Balance default, nothing else, one step.
void test_grading_reset() {
    RenderSettings s;
    s.edit.grade_shadows = {200, 0.6, 0.4};
    s.edit.grade_midtones = {10, 0.5, -0.1};
    s.edit.grade_highlights = {30, 0.5, -0.2};
    s.edit.grade_global = {300, 0.1, 0.9};
    s.edit.blending = 20;
    s.edit.balance = 55;
    s.edit.contrast = 4;
    s.edit.hsl[1].hue = 8;
    s.edit.points.push_back(PointColor{});
    RenderSettings want = s;
    want.edit.grade_shadows = want.edit.grade_midtones = want.edit.grade_highlights = want.edit.grade_global = {};
    want.edit.blending = 50;
    want.edit.balance = 0;
    History h(s);
    RenderSettings r = s;
    reset_section(r, "color_grading");
    CHECK(r == want);
    CHECK(h.commit(r, "color_grading_reset", std::chrono::steady_clock::now()));
    CHECK(h.steps() == 1 && h.current() == want);
    CHECK(h.undo().has_value() && h.current() == s);
    RenderSettings m = s;   // the other two sections' resets leave the grading alone
    reset_section(m, "color_mixer");
    reset_section(m, "basic");
    CHECK(m.edit.grade_shadows == s.edit.grade_shadows && m.edit.blending == 20 && m.edit.balance == 55);
}

// get_wheel / set_wheel are the wheel controls' value.
void test_wheel_values() {
    RenderSettings s;
    for (int w = 0; w < kWheelCount; ++w) {
        const GradeWheel v{30.0 + 50 * w, 0.1 * (w + 1), 0.05 * w};
        set_wheel(s, kWheelId[w], v);
        CHECK(s.edit.*kWheelMember[w] == v);
        CHECK(get_wheel(s, kWheelId[w]) == v);
    }
    bool threw = false;
    try {
        (void)get_wheel(s, "edit_contrast");
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);
    threw = false;
    try {
        set_value(s, "edit_grade_shadows", 1, kAsShot);   // a wheel has no number
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);
}

// both_languages: every new Str has an English and a Korean text; no Hangul in English.
void test_grading_strings() {
    for (const Str id : {Str::SecColorGrading, Str::GradeThreeWay, Str::GradeShadows, Str::GradeMidtones,
                         Str::GradeHighlights, Str::GradeGlobal, Str::GradeBlending, Str::GradeBalance, Str::GradeLowsShort, Str::GradeMidsShort,
                         Str::GradeHighsShort, Str::GradeAllShort}) {
        CHECK(!tr(id, Lang::En).empty() && !tr(id, Lang::Ko).empty());
        for (const wchar_t c : tr(id, Lang::En)) CHECK(c < 0x80);
    }
    CHECK(tr(Str::SecColorGrading, Lang::En) == L"Color Grading" && tr(Str::SecColorGrading, Lang::Ko) == L"색 보정");
    CHECK(tr(Str::GradeThreeWay, Lang::En) == L"3-Way");
}

// ---- plan 12 task 9 (P12-R7, R8): Point Color: add, remove, the six sliders, the History names; pure ----

const Vec3 kOrange{0.80, 0.45, 0.20};   // a coloured pixel (chroma well over 0.02)
const Vec3 kGrey{0.5, 0.5, 0.5};

RenderSettings with_points(int n) {
    RenderSettings s;
    for (int i = 0; i < n; ++i) {
        PointColor p;
        p.rgb = {0.2 + 0.05 * i, 0.6, 0.3};
        s.edit.points.push_back(p);
    }
    return s;
}

// add_point: a coloured pick makes one point holding the read value, one History step "Point Color Add"; undo removes it.
// A value outside 0..1 (an unedited render can lie there) is clamped before anything else.
void test_add_point() {
    History h{RenderSettings{}};
    RenderSettings s = h.current();
    CHECK(can_add_point(s));
    CHECK(add_point(s, kOrange) == PointPick::Added);
    CHECK_EQ(s.edit.points.size(), size_t(1));
    CHECK(s.edit.points[0].rgb == kOrange);
    CHECK(s.edit.points[0].hue == 0 && s.edit.points[0].hue_range == 50);
    CHECK(h.commit(s, "edit_point_add", std::chrono::steady_clock::now()));
    CHECK_EQ(h.steps(), size_t(1));
    CHECK(step_label("edit_point_add", s, kAsShot, ProfileChoices{}) == L"Point Color Add");
    CHECK(h.undo().has_value());
    CHECK(h.current().edit.points.empty());
    RenderSettings c;
    CHECK(add_point(c, {1.2, -0.1, 0.2}) == PointPick::Added);
    CHECK(c.edit.points[0].rgb == Vec3{1.0, 0.0, 0.2});
    check_edit_layer(c.edit, "edit");   // throws on a bad layer: the clamped pick is valid
}

// gray_pick_refused: a grey pixel adds nothing; the panel's note is "Pick a colored area" in both languages.
void test_gray_refused() {
    RenderSettings s;
    CHECK(add_point(s, kGrey) == PointPick::NotColored);
    CHECK(s == RenderSettings{});
    CHECK(add_point(s, {1.4, 1.4, 1.4}) == PointPick::NotColored);   // grey after the clamp
    CHECK(s == RenderSettings{});
    CHECK(tr(Str::PointNotColored, Lang::En) == L"Pick a colored area");
    CHECK(!tr(Str::PointNotColored, Lang::Ko).empty());
}

// ninth_refused: with eight points the Add button is off and a forced pick adds nothing.
void test_ninth_refused() {
    RenderSettings s = with_points(int(kMaxPoints));
    CHECK(!can_add_point(s));
    const RenderSettings before = s;
    CHECK(add_point(s, kOrange) == PointPick::Full);
    CHECK(s == before);
    CHECK(can_add_point(with_points(int(kMaxPoints) - 1)));
}

// remove_point: the second of three goes, the others keep their order, one step "Point Color Remove"; the selection lands
// on a valid point.
void test_remove_point() {
    const RenderSettings s = with_points(3);
    History h(s);
    RenderSettings r = s;
    remove_point(r, 1);
    CHECK_EQ(r.edit.points.size(), size_t(2));
    CHECK(r.edit.points[0] == s.edit.points[0] && r.edit.points[1] == s.edit.points[2]);
    CHECK(h.commit(r, "edit_point_remove", std::chrono::steady_clock::now()));
    CHECK_EQ(h.steps(), size_t(1));
    CHECK(step_label("edit_point_remove", r, kAsShot, ProfileChoices{}) == L"Point Color Remove");
    CHECK(h.undo().has_value() && h.current() == s);
    CHECK_EQ(clamp_selected(1, 2), 1);   // the third moved into the second's place
    CHECK_EQ(clamp_selected(2, 2), 1);   // the last removed: the new last
    CHECK_EQ(clamp_selected(0, 0), -1);  // none left
    CHECK_EQ(clamp_selected(-1, 3), 0);
    bool threw = false;
    try {
        remove_point(r, 2);
    } catch (const std::out_of_range&) {
        threw = true;
    }
    CHECK(threw);
}

// slider_applies_to_selected: a slider moves the selected point's field only; nudges of one point merge, another point's do not.
void test_point_sliders() {
    RenderSettings s = with_points(3);
    const RenderSettings before = s;
    set_point_value(s, 1, "edit_point_hue", 35);
    CHECK_EQ(s.edit.points[1].hue, 35.0);
    CHECK(s.edit.points[0] == before.edit.points[0] && s.edit.points[2] == before.edit.points[2]);
    PointColor want = before.edit.points[1];
    want.hue = 35;
    CHECK(s.edit.points[1] == want);
    const std::string_view ids[6] = {"edit_point_hue",       "edit_point_saturation",       "edit_point_luminance",
                                     "edit_point_hue_range", "edit_point_saturation_range", "edit_point_luminance_range"};
    double PointColor::*const member[6] = {&PointColor::hue,       &PointColor::saturation,       &PointColor::luminance,
                                           &PointColor::hue_range, &PointColor::saturation_range, &PointColor::luminance_range};
    for (int k = 0; k < 6; ++k) {
        const Control* c = point_control(ids[k]);
        CHECK(c != nullptr && c->type == ControlType::Slider && find_control(ids[k]) == c);
        if (!c) continue;
        CHECK_EQ(c->min, k < 3 ? -100.0 : 0.0);
        CHECK_EQ(c->max, 100.0);
        CHECK_EQ(c->def, k < 3 ? 0.0 : 50.0);
        RenderSettings t = with_points(3);
        set_point_value(t, 2, ids[k], 17);
        CHECK_EQ(t.edit.points[2].*member[k], 17.0);
        CHECK_EQ(get_point_value(t, 2, ids[k]), 17.0);
        set_point_value(t, 2, ids[k], 500);   // clamped to the range
        CHECK_EQ(t.edit.points[2].*member[k], 100.0);
        set_point_value(t, 2, ids[k], -500);
        CHECK_EQ(t.edit.points[2].*member[k], c->min);
    }
    CHECK(point_control("edit_contrast") == nullptr);
    // merging: History merges nudges of the same step id; the id carries the point
    History h(before);
    const auto t0 = std::chrono::steady_clock::now();
    RenderSettings a = before;
    set_point_value(a, 1, "edit_point_hue", 1);
    CHECK(h.commit(a, point_step_id("edit_point_hue", 1), t0, true));
    set_point_value(a, 1, "edit_point_hue", 2);
    CHECK(h.commit(a, point_step_id("edit_point_hue", 1), t0 + std::chrono::milliseconds(100), true));
    CHECK_EQ(h.steps(), size_t(1));
    RenderSettings b = a;
    set_point_value(b, 0, "edit_point_hue", 1);
    CHECK(h.commit(b, point_step_id("edit_point_hue", 0), t0 + std::chrono::milliseconds(200), true));
    CHECK_EQ(h.steps(), size_t(2));   // another point: its own step
    bool threw = false;
    try {
        set_point_value(a, 3, "edit_point_hue", 1);
    } catch (const std::out_of_range&) {
        threw = true;
    }
    CHECK(threw);
}

// the History names of the point sliders, both languages: "Point Color Hue +10", "Point Color Hue Range 60"
void test_point_labels() {
    const ProfileChoices none;
    RenderSettings s = with_points(2);
    set_point_value(s, 1, "edit_point_hue", 10);
    set_point_value(s, 1, "edit_point_saturation", -4);
    set_point_value(s, 0, "edit_point_luminance", 0);
    set_point_value(s, 1, "edit_point_hue_range", 60);
    set_point_value(s, 1, "edit_point_saturation_range", 30);
    set_point_value(s, 1, "edit_point_luminance_range", 100);
    for (const Lang l : {Lang::En, Lang::Ko}) {
        set_language(l);
        const bool en = l == Lang::En;
        CHECK(step_label(point_step_id("edit_point_hue", 1), s, kAsShot, none) == (en ? L"Point Color Hue +10" : L"포인트 컬러 색상 +10"));
        CHECK(step_label(point_step_id("edit_point_saturation", 1), s, kAsShot, none) ==
              (en ? L"Point Color Saturation -4" : L"포인트 컬러 채도 -4"));
        CHECK(step_label(point_step_id("edit_point_luminance", 0), s, kAsShot, none) ==
              (en ? L"Point Color Luminance 0" : L"포인트 컬러 명도 0"));
        CHECK(step_label(point_step_id("edit_point_hue_range", 1), s, kAsShot, none) ==
              (en ? L"Point Color Hue Range 60" : L"포인트 컬러 색상 범위 60"));
        CHECK(step_label(point_step_id("edit_point_saturation_range", 1), s, kAsShot, none) ==
              (en ? L"Point Color Saturation Range 30" : L"포인트 컬러 채도 범위 30"));
        CHECK(step_label(point_step_id("edit_point_luminance_range", 1), s, kAsShot, none) ==
              (en ? L"Point Color Luminance Range 100" : L"포인트 컬러 명도 범위 100"));
        CHECK(step_label("edit_point_add", s, kAsShot, none) == (en ? L"Point Color Add" : L"포인트 컬러 추가"));
        CHECK(step_label("edit_point_remove", s, kAsShot, none) == (en ? L"Point Color Remove" : L"포인트 컬러 삭제"));
        for (const Str id : {Str::SecPointColor, Str::PointAddButton, Str::PointAdd, Str::PointRemove, Str::PointRange,
                             Str::PointHueRange, Str::PointSatRange, Str::PointLumRange, Str::PointNotColored, Str::PointPicking, Str::PointDropped}) {
            CHECK(!tr(id, Lang::En).empty() && !tr(id, Lang::Ko).empty());
            for (const wchar_t c : tr(id, Lang::En)) CHECK(c < 0x80);
        }
    }
    set_language(Lang::En);
    // a point past the end (an undone step's id read against other settings): the words, no value, no throw
    CHECK(step_label(point_step_id("edit_point_hue", 5), s, kAsShot, none) == L"Point Color Hue");
}

}  // namespace

int main() {
    test_add_point();
    test_gray_refused();
    test_ninth_refused();
    test_remove_point();
    test_point_sliders();
    test_point_labels();
    test_fields();
    test_rows();
    test_tabs_view_only();
    test_step_labels();
    test_reset();
    test_group_resets();
    test_table_matches_model();
    test_grading_table();
    test_wheel_roundtrip();
    test_drag_one_step();
    test_double_click_resets();
    test_real_double_click_one_step();
    test_views_view_only();
    test_three_way_layout();
    test_luminance_and_names();
    test_grading_reset();
    test_wheel_values();
    test_grading_strings();
    return check_result();
}
