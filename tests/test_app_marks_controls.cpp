// app_marks_controls (plan 15 task 6, P15-R5, R6, R7, R8): the Light Leak, Date Stamp and Border sections without a window: the panel's
// table and order, one History step per change, "New Leak", the section resets, the text a photo gives the render (the stamp's
// digits from the capture time). The widgets are driven by
// Task 8's window check; the copy dialog's fifteen rows by app_copy_dialog.
#include <chrono>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "app/controls.hpp"
#include "app/copy_settings.hpp"
#include "app/history.hpp"
#include "app/info.hpp"
#include "app/library.hpp"
#include "app/schedule.hpp"
#include "app/scopes.hpp"
#include "engine/film_marks.hpp"
#include "tests/check.hpp"

using namespace otaru;
using namespace otaru::app;

namespace {

constexpr Vec2 kAsShot{0.3127, 0.3290};
constexpr CopyMask kAllGroups = (CopyMask(1) << kCopyGroups) - 1;
const ProfileChoices kNoProfiles;
const auto kNow = std::chrono::steady_clock::time_point{};

std::wstring label(std::string_view id, const RenderSettings& s) { return step_label(id, s, kAsShot, kNoProfiles); }

const Section* section(Str title) {
    for (const Section& s : panel_sections())
        if (s.title == title) return &s;
    return nullptr;
}

struct Expect {
    std::string_view id;
    ControlType type;
    double min, max, step, def;
};

// P15-R5's ranges, steps and defaults, as the settings hold them (a choice's value is the index of its list)
void check_section(Str title, const std::vector<Expect>& want) {
    const Section* sec = section(title);
    CHECK(sec != nullptr);
    if (!sec) return;
    CHECK_EQ(sec->controls.size(), want.size());
    for (size_t i = 0; i < want.size() && i < sec->controls.size(); ++i) {
        const Control& c = sec->controls[i];
        CHECK(c.id == want[i].id);
        CHECK(c.type == want[i].type);
        CHECK(c.min == want[i].min && c.max == want[i].max && c.step == want[i].step && c.def == want[i].def);
        CHECK(find_control(want[i].id) == &c);
    }
}

void test_sections() {
    // the order: ... Scene Curve, Light Leak, Date Stamp, Film & Paper ... Color Grading, Border (the last)
    const std::vector<Section>& all = panel_sections();
    size_t scene = all.size(), leak = all.size(), stamp = all.size(), film = all.size(), grading = all.size();
    for (size_t i = 0; i < all.size(); ++i) {
        if (all[i].title == Str::SecSceneCurve) scene = i;
        if (all[i].title == Str::SecLightLeak) leak = i;
        if (all[i].title == Str::SecDateStamp) stamp = i;
        if (all[i].title == Str::SecFilmPrint) film = i;
        if (all[i].title == Str::SecColorGrading) grading = i;
    }
    CHECK(leak == scene + 1 && stamp == scene + 2 && film == scene + 3);
    CHECK(grading + 3 == all.size() && all[grading + 1].title == Str::SecDetail && all.back().title == Str::SecBorder);   // plan 19: Detail between Color Grading and the Border
    using enum ControlType;
    check_section(Str::SecLightLeak, {{"leak_active", Toggle, 0, 1, 1, 0},
                                      {"leak_kind", Choice, 0, 8, 1, 0},
                                      {"leak_amount", Slider, 0, 4, 0.05, 1},
                                      {"leak_size", Slider, 0.3, 3, 0.05, 1},
                                      {"leak_new", Buttons, 0, 0, 1, 0}});
    check_section(Str::SecDateStamp, {{"stamp_active", Toggle, 0, 1, 1, 0},
                                      {"stamp_camera", Choice, 0, 3, 1, 0},
                                      {"stamp_format", Choice, 0, 2, 1, 0},
                                      {"stamp_corner", Choice, 0, 1, 1, 0},
                                      {"stamp_size", Slider, 0.5, 3, 0.05, 1},
                                      {"stamp_ev", Slider, -2, 8, 0.25, 2.5}});
    check_section(Str::SecBorder, {{"border_style", Choice, 0, 6, 1, 0}, {"border_width", Slider, 0.01, 0.15, 0.005, 0.05}});
    CHECK(find_control("stamp_ev")->unit == Str::UnitEv);
    CHECK(find_control("border_width")->unit == Str::UnitPercent && find_control("border_width")->shown == 100);

    // each id reads and writes its own key, and the defaults are FilmMarks{}'s
    const FilmMarks d;
    RenderSettings s;
    CHECK(get_value(s, "leak_active", kAsShot) == 0 && get_value(s, "stamp_active", kAsShot) == 0);
    CHECK(get_value(s, "leak_amount", kAsShot) == d.leak.amount && get_value(s, "leak_size", kAsShot) == d.leak.size);
    CHECK(get_value(s, "stamp_size", kAsShot) == d.stamp.size && get_value(s, "stamp_ev", kAsShot) == d.stamp.ev);
    CHECK(get_value(s, "border_width", kAsShot) == d.border.width);
    CHECK(get_value(s, "leak_kind", kAsShot) == 0 && get_value(s, "stamp_format", kAsShot) == 0);
    CHECK(get_value(s, "stamp_corner", kAsShot) == 0 && get_value(s, "border_style", kAsShot) == 0);
    set_value(s, "leak_active", 1, kAsShot);
    set_value(s, "leak_amount", 2.5, kAsShot);
    set_value(s, "leak_size", 1.5, kAsShot);
    set_value(s, "leak_kind", 3, kAsShot);
    set_value(s, "stamp_active", 1, kAsShot);
    set_value(s, "stamp_format", 2, kAsShot);
    set_value(s, "stamp_corner", 1, kAsShot);
    set_value(s, "stamp_size", 2, kAsShot);
    set_value(s, "stamp_ev", -1.25, kAsShot);
    set_value(s, "border_style", 3, kAsShot);
    set_value(s, "border_width", 0.1, kAsShot);
    CHECK((s.marks == FilmMarks{{"film35", 0.1}, {true, "yyyy_mm_dd", "contax_t2", "flip", 2, -1.25}, {true, "wash", 2.5, 1.5, 0}}));
    CHECK(get_value(s, "leak_kind", kAsShot) == 3 && get_value(s, "stamp_format", kAsShot) == 2);
    CHECK(get_value(s, "stamp_corner", kAsShot) == 1 && get_value(s, "border_style", kAsShot) == 3);
    set_value(s, "leak_amount", 9, kAsShot);   // clamped to the range
    CHECK(s.marks.leak.amount == 4 && s.marks.border.width == 0.1);
    set_value(s, "border_width", 0.5, kAsShot);
    CHECK(s.marks.border.width == 0.15);
    bool threw = false;
    try {
        (void)get_value(s, "leak_new", kAsShot);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);
}

void test_names_and_readout() {
    RenderSettings s = app_default_settings();
    CHECK(value_text(*find_control("border_width"), 0.05) == L"5.0 %");
    CHECK(box_text(*find_control("border_width"), 0.05) == L"5.0");   // the box has no unit
    CHECK(value_text(*find_control("border_width"), 0.15) == L"15.0 %");
    CHECK(value_text(*find_control("border_width"), 0.01) == L"1.0 %");
    CHECK(value_text(*find_control("leak_amount"), 1.5) == L"1.50");   // unsigned range: no "+" (P8-R7)
    set_value(s, "leak_active", 1, kAsShot);
    CHECK(label("leak_active", s) == L"Light Leak On");
    set_value(s, "leak_active", 0, kAsShot);
    CHECK(label("leak_active", s) == L"Light Leak Off");
    set_value(s, "leak_amount", 1.5, kAsShot);
    CHECK(label("leak_amount", s) == L"Light Leak Amount 1.50");
    set_value(s, "leak_size", 0.75, kAsShot);
    CHECK(label("leak_size", s) == L"Light Leak Size 0.75");
    set_value(s, "leak_kind", 1, kAsShot);
    CHECK(label("leak_kind", s) == L"Light Leak Kind Roll End");
    CHECK(label("leak_new", s) == L"New Leak");
    set_value(s, "stamp_active", 1, kAsShot);
    CHECK(label("stamp_active", s) == L"Date Stamp On");
    CHECK(label("stamp_format", s) == L"Date Stamp Format 'YY MM DD");
    set_value(s, "stamp_format", 1, kAsShot);
    CHECK(label("stamp_format", s) == L"Date Stamp Format DD MM 'YY");
    set_value(s, "stamp_camera", 2, kAsShot);
    CHECK(s.marks.stamp.camera == "af600_qd" && label("stamp_camera", s) == L"Date Stamp AF600 QD");
    set_value(s, "stamp_corner", 1, kAsShot);
    CHECK(label("stamp_corner", s) == L"Date Stamp Corner Flip Camera");
    set_value(s, "stamp_size", 2, kAsShot);
    CHECK(label("stamp_size", s) == L"Date Stamp Size 2.00");
    CHECK(label("stamp_ev", s) == L"Date Stamp Brightness +2.50 EV");
    set_value(s, "border_style", 1, kAsShot);
    CHECK(label("border_style", s) == L"Border Black");
    set_value(s, "border_style", 3, kAsShot);
    CHECK(label("border_style", s) == L"Border 35 mm");
    CHECK(label("border_width", s) == L"Border Width 5.0 %");
    // the Korean names read the same way
    set_language(Lang::Ko);
    CHECK(label("border_style", s) == L"테두리 35 mm");
    CHECK(label("leak_new", s) == L"새 누광");
    set_language(Lang::En);
}

// one change, one History step; the same value again makes none; undo restores the settings bit for bit
void test_one_step() {
    const RenderSettings start = app_default_settings();
    History h(start);
    RenderSettings s = start;
    set_value(s, "leak_amount", 1.5, kAsShot);
    CHECK(h.commit(s, "leak_amount", kNow));
    CHECK_EQ(h.steps(), size_t(1));
    CHECK(label(h.step(0).control, h.step(0).settings) == L"Light Leak Amount 1.50");
    CHECK(!h.commit(s, "leak_amount", kNow));   // the same value again
    CHECK_EQ(h.steps(), size_t(1));
    set_value(s, "border_style", 2, kAsShot);
    CHECK(h.commit(s, "border_style", kNow));
    CHECK_EQ(h.steps(), size_t(2));
    const std::optional<RenderSettings> back = h.undo();
    CHECK(back.has_value() && h.current().marks.leak.amount == 1.5 && h.current().marks.border.style == "none");
    const std::optional<RenderSettings> first = h.undo();
    CHECK(first.has_value() && *first == start && h.current() == start);
    CHECK(std::memcmp(&first->marks.leak.amount, &start.marks.leak.amount, sizeof(double)) == 0);
    CHECK(h.redo().has_value() && h.current().marks.leak.amount == 1.5);
}

void test_new_leak() {
    RenderSettings start = app_default_settings();
    start.marks.leak.seed = 12345;
    start.marks.leak.amount = 2;
    start.marks.leak.kind = "bands";
    History h(start);
    RenderSettings s = start;
    new_leak(s);
    const uint32_t old = 12345;
    const uint32_t want = uint32_t(fnv1a64({reinterpret_cast<const char*>(&old), sizeof old}));
    CHECK(s.marks.leak.seed == want && want != old);
    CHECK(s.marks.leak.amount == 2 && s.marks.leak.kind == "bands");
    RenderSettings same = s;
    same.marks.leak.seed = old;
    CHECK(same == start);   // nothing but the seed changed
    CHECK(h.commit(s, "leak_new", kNow));
    CHECK_EQ(h.steps(), size_t(1));
    CHECK(label(h.step(0).control, h.step(0).settings) == L"New Leak");
    const std::optional<RenderSettings> back = h.undo();
    CHECK(back.has_value() && back->marks.leak.seed == old && *back == start);
    RenderSettings t = s;
    new_leak(t);   // another press: the next seed, derived again
    CHECK(t.marks.leak.seed != s.marks.leak.seed && t.marks.leak.seed != old);
    // the seed is the photo's own: no paste carries it
    RenderSettings target = app_default_settings();
    target.marks.leak.seed = 99;
    CHECK(paste_settings(target, s, kAllGroups).marks.leak.seed == 99);
}

RenderSettings marks_all_changed() {
    RenderSettings s = app_default_settings();
    s.marks = {{"white", 0.12}, {true, "dd_mm_yy", "contax_t2", "flip", 2.5, 6}, {true, "edge", 3, 2, 7}};
    return s;
}

// each section's ↺ is one step "<id>_reset", on while the group is off its defaults, the seed stays; Reset Settings puts all three back
void test_section_reset() {
    const RenderSettings defaults = app_default_settings();
    CHECK(non_default_groups(defaults, defaults) == 0);
    RenderSettings only_seed = defaults;
    only_seed.marks.leak.seed = 7;
    CHECK(non_default_groups(only_seed, defaults) == 0);   // a seed alone is no edit: the ↺ stays off
    struct Group {
        std::string_view id;
        CopyGroup group;
        std::wstring title;
    };
    for (const Group& g : {Group{"light_leak", CopyGroup::LightLeak, L"Light Leak"}, Group{"date_stamp", CopyGroup::DateStamp, L"Date Stamp"},
                           Group{"border", CopyGroup::Border, L"Border"}}) {
        History h(marks_all_changed());
        RenderSettings s = h.current();
        CHECK(non_default_groups(s, defaults) & (CopyMask(1) << unsigned(g.group)));
        reset_section(s, g.id);
        CHECK(!(non_default_groups(s, defaults) & (CopyMask(1) << unsigned(g.group))));
        CHECK(s.marks.leak.seed == 7 && s != h.current());
        CHECK(h.commit(s, std::string(g.id) + "_reset", kNow));   // one step
        CHECK_EQ(h.steps(), size_t(1));
        CHECK(label(h.step(0).control, h.step(0).settings) == g.title + L" Reset");
        reset_section(s, g.id);
        CHECK(!h.commit(s, std::string(g.id) + "_reset", kNow));   // off when equal to the defaults: no step
        CHECK(*h.undo() == marks_all_changed());
    }
    // the three together, and the others untouched
    RenderSettings s = marks_all_changed();
    s.exposure_ev = 1;
    for (const std::string_view id : {"light_leak", "date_stamp", "border"}) reset_section(s, id);
    CHECK(s.marks.border == FilmMarks{}.border && s.marks.stamp == FilmMarks{}.stamp);
    CHECK(s.marks.leak == LeakSettings{false, "auto", 1.0, 1.0, 7} && s.exposure_ev == 1);
    // Reset Settings (a library step: every group, the photo's own keys kept)
    const RenderSettings after = paste_settings(marks_all_changed(), defaults, kAllGroups);
    CHECK(after.marks.border == BorderSettings{} && after.marks.stamp == StampSettings{});
    CHECK(after.marks.leak == LeakSettings{false, "auto", 1.0, 1.0, 7});
}

// film None greys the two sections that are light on the film; the Border does not depend on it
void test_film_none() {
    CHECK(section_needs_film(Str::SecLightLeak) && section_needs_film(Str::SecDateStamp));
    CHECK(!section_needs_film(Str::SecBorder) && !section_needs_film(Str::SecBasic) && !section_needs_film(Str::SecExposure));
    CHECK(section_needs_film(Str::SecSceneCurve) && section_needs_film(Str::SecGrain) && !section_needs_film(Str::SecFilmPrint));   // as before
    RenderSettings s = app_default_settings();   // film None
    CHECK(!s.has_film());
    set_value(s, "leak_amount", 3, kAsShot);   // the values stay
    CHECK(s.marks.leak.amount == 3);
}

void test_marks_inputs() {
    RenderSettings s;
    s.marks.stamp.active = true;
    const std::wstring taken = L"2026-11-29 14:31:07";
    CHECK(marks_inputs(taken, s).stamp_text == "'26 11 29");
    s.marks.stamp.format = "dd_mm_yy";
    CHECK(marks_inputs(taken, s).stamp_text == "29 11 '26");
    s.marks.stamp.format = "yyyy_mm_dd";
    CHECK(marks_inputs(taken, s).stamp_text == "2026 11 29");
    s.marks.stamp.format = "yy_mm_dd";
    CHECK(marks_inputs(L"", s).stamp_text.empty());               // no capture time: no stamp
    CHECK(marks_inputs(L"20x6-11-29 14:31:07", s).stamp_text.empty());   // not a date
    CHECK(marks_inputs(L"2026-13-29 14:31:07", s).stamp_text.empty());
    s.marks.stamp.active = false;
    CHECK(marks_inputs(taken, s).stamp_text.empty());             // off: nothing to draw
    const Job j;   // a Card or a Thumb carries none
    CHECK(j.stamp_text.empty());
}

// Fix round 1: a Release built before on_photo has an empty stamp text; the render thread resolves it from the photo's capture time, and an
// export is not served from a render made with other texts
void test_resolve_and_reuse() {
    RenderSettings s;
    s.marks.stamp.active = true;
    const std::wstring taken = L"2026-11-29 14:31:07";
    const MarksInputs want = marks_inputs(taken, s);
    CHECK(want.stamp_text == "'26 11 29");
    CHECK(resolve_marks({}, taken, s) == want);                      // the UI had nothing: the photo's own
    CHECK(resolve_marks(want, taken, s) == want);                    // the UI's, as it is
    CHECK(resolve_marks({}, L"", s).stamp_text.empty());             // no capture time: still none
    // the way the camera was held (LibRaw flip 5: shutter button up, 6: down) and the crop tool's turn after it
    CHECK(photo_turn_of(6000, 4000, 0) == 0 && photo_turn_of(4000, 6000, 5) == 3 && photo_turn_of(4000, 6000, 6) == 1 &&
          photo_turn_of(6000, 4000, 3) == 2 && photo_turn_of(4000, 6000, 0) == 3);
    CHECK(resolve_marks({}, taken, s, 3).photo_turn == 3 && resolve_marks(want, taken, s, 1).photo_turn == 1);
    RenderSettings turned_photo = s;
    turned_photo.geometry.turn = 1;
    CHECK(resolve_marks({}, taken, turned_photo, 0).photo_turn == 1 && resolve_marks({}, taken, turned_photo, 3).photo_turn == 0);
    // the export's job and the Release job of the same photo and settings take the same texts, with or without the UI's
    CHECK(resolve_marks({}, taken, s) == resolve_marks(marks_inputs(taken, s), taken, s));
    // reuse: the held render counts only with the same settings and the same texts
    const std::optional<RenderSettings> held = s;
    CHECK(render_reusable(held, want, s, want));
    CHECK(!render_reusable(held, MarksInputs{}, s, want));   // rendered without the stamp
    CHECK(!render_reusable(std::nullopt, want, s, want));
    RenderSettings other = s;
    other.exposure_ev = 1;
    CHECK(!render_reusable(held, want, other, want));
}

}  // namespace

int main() {
    test_sections();
    test_names_and_readout();
    test_one_step();
    test_new_leak();
    test_section_reset();
    test_film_none();
    test_marks_inputs();
    test_resolve_and_reuse();
    return check_result();
}
