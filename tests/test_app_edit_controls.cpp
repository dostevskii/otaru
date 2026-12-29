// app_edit_controls: the Basic section's ten sliders on the edit layer (plan 12 task 6, P12-R8). Pure: the panel's table,
// value access, History names and the section reset (the widget part is driven by the gui_drag_cc0_edit_* tests).
#include <string>
#include <string_view>
#include <vector>

#include "app/controls.hpp"
#include "app/history.hpp"
#include "engine/edit_layer.hpp"
#include "tests/check.hpp"

using namespace otaru;
using namespace otaru::app;

namespace {

constexpr Vec2 kAsShot{0.3380, 0.3510};
const std::vector<std::string_view> kBasic = {"edit_brightness", "edit_contrast", "edit_highlights", "edit_shadows",
                                              "edit_whites",     "edit_blacks",   "edit_texture",    "edit_clarity",
                                              "edit_vibrance",   "edit_saturation"};

// plan 18: Dehaze sits between Clarity and Vibrance in the section; it is not an edit-layer key (scene.dehaze), so kBasic stays the ten edit ids
const std::vector<std::string_view> kBasicRows = {"edit_brightness", "edit_contrast", "edit_highlights", "edit_shadows", "edit_whites", "edit_blacks",
                                                  "edit_texture",    "edit_clarity",  "scene_dehaze",    "edit_vibrance", "edit_saturation"};

const Section* basic_section() {
    for (const Section& s : panel_sections())
        if (s.title == Str::SecBasic) return &s;
    return nullptr;
}

// Every "edit_*" control's min / max / def are edit_numbers()'s (the one source); the Basic ids run in P12-R8's order.
void test_table() {
    const Section* b = basic_section();
    CHECK(b != nullptr);
    if (!b) return;
    std::vector<std::string_view> ids;
    for (const Control& c : b->controls) ids.push_back(c.id);
    CHECK(ids == kBasicRows);
    for (const Section& sec : panel_sections())
        for (const Control& c : sec.controls) {
            if (!c.id.starts_with("edit_") || c.type == ControlType::Wheels) continue;   // a wheel has no number
            if (sec.title == Str::SecColorGrading) continue;   // its own test: app_edit_widgets
            const double* mine = edit_number(EditLayer{}, c.id.substr(5));
            CHECK(mine != nullptr);
            bool found = false;
            for (const EditNumber& n : edit_numbers())
                if (n.key == c.id.substr(5)) {
                    found = true;
                    CHECK(c.type == ControlType::Slider);
                    CHECK(c.min == n.min && c.max == n.max && c.def == n.def);
                    CHECK(c.step == 1 && c.scale == Scale::Linear && !c.unit.has_value());
                }
            CHECK(found);
        }
    // order of the sections: ... Halation, Basic, Tone Curve
    const std::vector<Section>& all = panel_sections();
    for (size_t i = 0; i < all.size(); ++i)
        if (all[i].title == Str::SecBasic) {
            CHECK(i > 0 && all[i - 1].title == Str::SecHalation);
            CHECK(i + 1 < all.size() && all[i + 1].title == Str::SecToneCurve);
        }
}

void test_get_set() {
    RenderSettings s;
    set_value(s, "edit_contrast", 12, kAsShot);
    CHECK_EQ(s.edit.contrast, 12.0);
    CHECK_EQ(get_value(s, "edit_contrast", kAsShot), 12.0);
    set_value(s, "edit_clarity", 60, kAsShot);
    CHECK_EQ(s.edit.clarity, 60.0);
    CHECK_EQ(get_value(s, "edit_clarity", kAsShot), 60.0);
    set_value(s, "edit_contrast", 80, kAsShot);   // past the range: clamped (contrast is -50..50)
    CHECK_EQ(s.edit.contrast, 50.0);
    set_value(s, "edit_saturation", -400, kAsShot);
    CHECK_EQ(s.edit.saturation, -100.0);
    s.edit.clarity = 0;
    set_value(s, "edit_contrast", 0, kAsShot);
    set_value(s, "edit_saturation", 0, kAsShot);
    CHECK(s.edit == EditLayer{});
    // every Basic id reads and writes its own field
    for (const std::string_view id : kBasic) {
        RenderSettings t;
        set_value(t, id, 7, kAsShot);
        CHECK_EQ(get_value(t, id, kAsShot), 7.0);
        CHECK_EQ(*edit_number(t.edit, id.substr(5)), 7.0);
        reset_value(t, id, kAsShot);
        CHECK(t.edit == EditLayer{});
    }
    bool threw = false;
    try {
        get_value(s, "edit_nope", kAsShot);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);
}

void test_step_label() {
    const ProfileChoices none;
    RenderSettings s;
    s.edit.contrast = 12;
    s.edit.shadows = -3;
    for (const Lang l : {Lang::En, Lang::Ko}) {
        set_language(l);
        const bool en = l == Lang::En;
        CHECK(step_label("edit_contrast", s, kAsShot, none) == (en ? L"Contrast +12" : L"대비 +12"));
        CHECK(step_label("edit_shadows", s, kAsShot, none) == (en ? L"Shadows -3" : L"섀도 -3"));
        CHECK(step_label("edit_clarity", s, kAsShot, none) == (en ? L"Clarity 0" : L"선명도 0"));
        CHECK(step_label("basic_reset", s, kAsShot, none) == (en ? L"Basic Reset" : L"기본 되돌림"));
        for (const std::string_view id : kBasic) {
            const Control* c = find_control(id);
            CHECK(c && !tr(c->label, Lang::En).empty() && !tr(c->label, Lang::Ko).empty());
        }
        CHECK(!tr(Str::SecBasic, Lang::En).empty() && !tr(Str::SecBasic, Lang::Ko).empty());
    }
    CHECK(tr(Str::SecBasic, Lang::En) == L"Basic" && tr(Str::SecBasic, Lang::Ko) == L"기본");
    set_language(Lang::En);
}

// The section's reset: Basic's ten numbers to 0; the rest of the edit layer and of the settings untouched.
void test_reset() {
    RenderSettings s;
    for (const std::string_view id : kBasic) set_value(s, id, 9, kAsShot);
    s.edit.blending = 70;
    s.edit.hsl[2].hue = 20;
    s.edit.grade_shadows.saturation = 0.4;
    s.exposure_ev = 0.5;
    RenderSettings want = s;
    for (const std::string_view id : kBasic) *edit_number(want.edit, id.substr(5)) = 0;
    s.scene.dehaze = 40;   // plan 18 (P18-R11): Basic's reset takes Dehaze too, and nothing else of the scene adjustments
    s.scene.red_hue = 30;
    want.scene.red_hue = 30;
    reset_section(s, "basic");
    CHECK(s == want);
    CHECK_EQ(s.edit.blending, 70.0);
    CHECK_EQ(s.edit.hsl[2].hue, 20.0);
    CHECK_EQ(s.exposure_ev, 0.5);
    bool threw = false;
    try {
        reset_section(s, "nope");
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);
}

// carry: the History starts from the carried settings, edits included.
void test_carry() {
    RenderSettings carried;
    carried.edit.contrast = 12;
    History h(carried);
    CHECK(h.start() == carried && h.current() == carried);
}

}  // namespace

int main() {
    test_table();
    test_get_set();
    test_step_label();
    test_reset();
    test_carry();
    return check_result();
}
