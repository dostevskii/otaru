// app_history: the undo model (plan 7 task 2, P7-R10). Pure: the clock is an argument.
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#include "app/history.hpp"
#include "tests/check.hpp"

using namespace otaru;
using namespace otaru::app;
using namespace std::chrono_literals;

namespace {

using Clock = std::chrono::steady_clock;
const Clock::time_point t0 = Clock::time_point{} + 1000s;

RenderSettings with_exposure(double v) {
    RenderSettings s;
    s.exposure_ev = v;
    return s;
}
RenderSettings with_wb(double k) {
    RenderSettings s;
    s.wb_custom = true;
    s.wb_temperature_k = k;
    return s;
}

void test_basic() {
    const RenderSettings s0;
    RenderSettings s1 = s0;
    s1.exposure_ev = 0.3;
    RenderSettings s2 = s1;
    s2.print_exposure = 0.8;
    RenderSettings s3 = s2;
    s3.grain_active = false;
    History h(s0);
    CHECK(!h.can_undo() && !h.can_redo());
    CHECK(h.commit(s1, "exposure_ev", t0));
    CHECK(h.commit(s2, "print_exposure", t0));
    CHECK(h.commit(s3, "grain_active", t0));
    CHECK_EQ(h.steps(), size_t{3});
    CHECK_EQ(h.position(), size_t{3});
    CHECK(h.current() == s3);
    CHECK(h.undo() == s2);
    CHECK(h.undo() == s1);
    CHECK(h.undo() == s0);
    CHECK(!h.undo().has_value());
    CHECK(!h.can_undo());
    CHECK(h.can_redo());
    CHECK(h.redo() == s1);
    CHECK(h.redo() == s2);
    CHECK(h.redo() == s3);
    CHECK(!h.redo().has_value());
    CHECK(!h.can_redo());
    CHECK(h.current() == s3);
}

void test_same_settings() {
    History h;
    CHECK(!h.commit(h.current(), "exposure_ev", t0));
    CHECK_EQ(h.steps(), size_t{0});
    h.commit(with_exposure(0.3), "exposure_ev", t0);
    CHECK(!h.commit(h.current(), "exposure_ev", t0 + 10s));
    CHECK_EQ(h.steps(), size_t{1});
}

void test_redo_dropped() {
    History h;
    RenderSettings s1 = with_exposure(0.3), s2 = s1, s3 = s2, s4 = s1;
    s2.print_exposure = 0.8;
    s3.grain_active = false;
    s4.glare_active = false;
    h.commit(s1, "a", t0);
    h.commit(s2, "b", t0);
    h.commit(s3, "c", t0);
    CHECK(h.undo() == s2);
    CHECK(h.commit(s4, "d", t0));
    CHECK_EQ(h.steps(), size_t{3});
    CHECK(!h.can_redo());
    CHECK(h.step(0).settings == s1 && h.step(1).settings == s2 && h.step(2).settings == s4);
    CHECK_EQ(h.step(2).control, std::string("d"));
}

void test_nudge_merge() {
    History h;
    // 0, 200, 400 ms: one step holding the last value.
    CHECK(h.commit(with_wb(6600), "wb_temperature_k", t0, true));
    CHECK(h.commit(with_wb(6700), "wb_temperature_k", t0 + 200ms, true));
    CHECK(h.commit(with_wb(6800), "wb_temperature_k", t0 + 400ms, true));
    CHECK_EQ(h.steps(), size_t{1});
    CHECK(h.current() == with_wb(6800));
    CHECK(h.step(0).at == t0 + 400ms);
    // 500 ms after the previous nudge: merges (<=); 501 ms: a new step.
    CHECK(h.commit(with_wb(6900), "wb_temperature_k", t0 + 900ms, true));
    CHECK_EQ(h.steps(), size_t{1});
    CHECK(h.step(0).settings == with_wb(6900));
    CHECK(h.step(0).at == t0 + 900ms);
    CHECK(h.commit(with_wb(7000), "wb_temperature_k", t0 + 1401ms, true));
    CHECK_EQ(h.steps(), size_t{2});
    CHECK(h.step(0).settings == with_wb(6900));
    // Another control's nudge: a new step.
    RenderSettings tint = with_wb(7000);
    tint.wb_tint = 5;
    CHECK(h.commit(tint, "wb_tint", t0 + 1501ms, true));
    CHECK_EQ(h.steps(), size_t{3});
    // A non-nudge of the same control: a new step.
    RenderSettings tint2 = tint;
    tint2.wb_tint = 6;
    CHECK(h.commit(tint2, "wb_tint", t0 + 1601ms, false));
    CHECK_EQ(h.steps(), size_t{4});
    // A nudge never merges into a non-nudge step.
    RenderSettings tint3 = tint2;
    tint3.wb_tint = 7;
    CHECK(h.commit(tint3, "wb_tint", t0 + 1701ms, true));
    CHECK_EQ(h.steps(), size_t{5});
}

// plan 12 task 6 (P12-R8): the edit layer's sliders go through the same History: three key nudges of edit_contrast
// within 500 ms are one step, a drag's let-go (not a nudge) is one step of its own.
void test_edit_nudge() {
    const auto with_contrast = [](double v) {
        RenderSettings s;
        s.edit.contrast = v;
        return s;
    };
    History h;
    CHECK(h.commit(with_contrast(1), "edit_contrast", t0, true));
    CHECK(h.commit(with_contrast(2), "edit_contrast", t0 + 200ms, true));
    CHECK(h.commit(with_contrast(3), "edit_contrast", t0 + 400ms, true));
    CHECK_EQ(h.steps(), size_t{1});
    CHECK(h.current() == with_contrast(3));
    CHECK(h.commit(with_contrast(40), "edit_contrast", t0 + 2000ms, false));   // a drag's release
    CHECK_EQ(h.steps(), size_t{2});
    CHECK(h.undo() == with_contrast(3));
    CHECK(h.undo() == RenderSettings{});
}

void test_nudge_after_undo() {
    // The remaining step is a real merge candidate: a temperature nudge 200 ms before.
    History h;
    h.commit(with_wb(6600), "wb_temperature_k", t0, true);
    RenderSettings tint = with_wb(6600);
    tint.wb_tint = 5;
    h.commit(tint, "wb_tint", t0 + 100ms, true);
    CHECK(h.undo() == with_wb(6600));
    CHECK(h.commit(with_wb(6650), "wb_temperature_k", t0 + 200ms, true));
    CHECK_EQ(h.steps(), size_t{2});
    CHECK(h.step(0).settings == with_wb(6600));
    CHECK(h.step(1).settings == with_wb(6650));
    CHECK(!h.can_redo());
    // undo then redo (nothing dropped), then a nudge inside the window: still a new step
    History g;
    g.commit(with_wb(6600), "wb_temperature_k", t0, true);
    g.undo();
    g.redo();
    CHECK(g.commit(with_wb(6700), "wb_temperature_k", t0 + 100ms, true));
    CHECK_EQ(g.steps(), size_t{2});
    // a jump to where it already is, then a nudge inside the window: a new step
    History j;
    j.commit(with_wb(6600), "wb_temperature_k", t0, true);
    j.jump(j.position());
    CHECK(j.commit(with_wb(6700), "wb_temperature_k", t0 + 100ms, true));
    CHECK_EQ(j.steps(), size_t{2});
    CHECK(j.step(0).settings == with_wb(6600));
}

void test_nudge_after_cancel() {
    // c at A; d; undo; c makes N; c back cancels N; c within 500 ms of A must not merge into A.
    History h;
    h.commit(with_wb(6600), "wb_temperature_k", t0, true);   // A
    RenderSettings d = with_wb(6600);
    d.wb_tint = 5;
    h.commit(d, "wb_tint", t0 + 100ms, true);
    CHECK(h.undo() == with_wb(6600));
    CHECK(h.commit(with_wb(6700), "wb_temperature_k", t0 + 200ms, true));   // N
    CHECK_EQ(h.steps(), size_t{2});
    CHECK(h.commit(with_wb(6600), "wb_temperature_k", t0 + 300ms, true));   // N cancels
    CHECK_EQ(h.steps(), size_t{1});
    CHECK(h.commit(with_wb(6800), "wb_temperature_k", t0 + 400ms, true));
    CHECK_EQ(h.steps(), size_t{2});
    CHECK(h.step(0).settings == with_wb(6600));
    CHECK(h.step(1).settings == with_wb(6800));
}

void test_nudge_cancels() {
    const RenderSettings base = with_wb(6500);
    History h(base);
    CHECK(h.commit(with_wb(6510), "wb_temperature_k", t0, true));
    CHECK(h.commit(base, "wb_temperature_k", t0 + 100ms, true));   // +10 then -10
    CHECK_EQ(h.steps(), size_t{0});
    CHECK(h.current() == base);
    CHECK(!h.can_undo());
    // with an earlier step before it
    History g(base);
    g.commit(with_exposure(1.0), "exposure_ev", t0);
    RenderSettings a = g.current();
    a.wb_temperature_k = 6510;
    g.commit(a, "wb_temperature_k", t0 + 1s, true);
    CHECK_EQ(g.steps(), size_t{2});
    RenderSettings b = a;
    b.wb_temperature_k = g.step(0).settings.wb_temperature_k;
    CHECK(g.commit(b, "wb_temperature_k", t0 + 1100ms, true));
    CHECK_EQ(g.steps(), size_t{1});
    CHECK(g.current() == g.step(0).settings);
    CHECK(g.current().exposure_ev == 1.0);
}

void test_cap() {
    History h;
    for (int k = 1; k <= 1000; ++k) CHECK(h.commit(with_exposure(k * 0.01), "exposure_ev", t0));
    CHECK(!h.folded());   // 1,000 steps: the start is still the opened state
    for (int k = 1001; k <= 1005; ++k) CHECK(h.commit(with_exposure(k * 0.01), "exposure_ev", t0));
    CHECK(h.folded());    // the oldest steps went into start() (P8-R7 fix round 1: "Earlier")
    CHECK_EQ(h.steps(), size_t{1000});
    CHECK_EQ(h.position(), size_t{1000});
    CHECK(h.start().exposure_ev == 0.05);
    CHECK(h.current().exposure_ev == 10.05);
    int undone = 0;
    while (h.undo()) ++undone;
    CHECK_EQ(undone, 1000);
    CHECK(h.current() == h.start());
    CHECK(!h.can_undo());
    int redone = 0;
    while (h.redo()) ++redone;
    CHECK_EQ(redone, 1000);
    CHECK(h.current().exposure_ev == 10.05);
}

void test_jump() {
    History h;
    h.commit(with_exposure(0.1), "exposure_ev", t0);
    RenderSettings s2 = with_exposure(0.1);
    s2.film = "kodak_ektar_100";
    h.commit(s2, "film", t0);
    RenderSettings s3 = s2;
    s3.print = "x";
    h.commit(s3, "print", t0);
    CHECK(h.jump(0) == h.start());
    CHECK_EQ(h.position(), size_t{0});
    CHECK(h.jump(2) == h.step(1).settings);
    CHECK_EQ(h.position(), size_t{2});
    CHECK(h.current() == s2);
    CHECK_EQ(h.step(1).control, std::string("film"));
    CHECK_EQ(h.step(2).control, std::string("print"));
    RenderSettings s4 = s2;
    s4.output_space = "y";
    CHECK(h.commit(s4, "output_space", t0));
    CHECK_EQ(h.steps(), size_t{3});
    CHECK_EQ(h.step(2).control, std::string("output_space"));
    bool threw = false;
    try {
        h.jump(h.steps() + 1);
    } catch (const std::out_of_range&) {
        threw = true;
    }
    CHECK(threw);
    CHECK_EQ(h.position(), size_t{3});   // a failed jump changes nothing
}

void test_random_roundtrip() {
    uint64_t x = 12345;
    auto next = [&] {
        x = x * 6364136223846793005ull + 1442695040888963407ull;
        return static_cast<uint32_t>(x >> 33);
    };
    History h;
    RenderSettings s;
    for (int i = 0; i < 200; ++i) {
        s.exposure_ev = (next() % 2001) / 100.0 - 10;
        s.print_exposure = (next() % 1000) / 777.0;
        s.grain_active = next() & 1;
        s.film = (next() & 1) ? "kodak_portra_400" : "kodak_ektar_100";
        s.wb_temperature_k = 2000 + next() % 10000;
        s.grain_uniformity_offset = (next() % 1000) / 1000.0;
        h.commit(s, "x", t0 + std::chrono::seconds(i));
    }
    const RenderSettings last = h.current();
    CHECK(last == s);
    CHECK_EQ(h.steps(), size_t{200});
    while (h.undo()) {
    }
    CHECK(h.current() == h.start());
    while (h.redo()) {
    }
    CHECK(h.current() == last);
}

void test_reset() {
    History h;
    h.commit(with_exposure(0.5), "exposure_ev", t0);
    h.undo();
    const RenderSettings sx = with_exposure(2.0);
    for (int k = 1; k <= 1001; ++k) h.commit(with_exposure(k * 0.01), "exposure_ev", t0);
    CHECK(h.folded());
    h.reset(sx);
    CHECK(!h.folded());
    CHECK_EQ(h.steps(), size_t{0});
    CHECK_EQ(h.position(), size_t{0});
    CHECK(h.current() == sx);
    CHECK(h.start() == sx);
    CHECK(!h.can_undo() && !h.can_redo());
}

// restore (plan 9 task 7, P9-R11): a saved history comes back as it was; its steps never take a merge (`at` is not
// looked at); a bad one throws std::invalid_argument and changes nothing.
void test_restore() {
    const RenderSettings start = with_exposure(0.1);
    const RenderSettings s1 = with_exposure(0.3);
    RenderSettings s2 = s1;
    s2.wb_custom = true;
    s2.wb_temperature_k = 6600;
    RenderSettings s3 = s2;
    s3.film = "kodak_ektar_100";
    // `at` as a merge would need it: right before the commit below
    const std::deque<HistoryStep> three{{"exposure_ev", s1, true, t0}, {"wb_temperature_k", s2, true, t0}, {"film", s3, true, t0}};

    History h;
    h.commit(with_exposure(2.0), "exposure_ev", t0);   // something to replace
    h.restore(start, three, 2, true);
    CHECK(h.start() == start);
    CHECK(h.current() == s2);
    CHECK_EQ(h.steps(), size_t{3});
    CHECK_EQ(h.position(), size_t{2});
    CHECK(h.can_undo() && h.can_redo());
    CHECK(h.folded());
    CHECK(h.step(2).settings == s3 && h.step(1).control == "wb_temperature_k" && h.step(1).nudge);
    // The same control's nudge 100 ms after the restored step's `at`: a new step, not a merge; step 3 dropped.
    RenderSettings s2b = s2;
    s2b.wb_temperature_k = 6700;
    CHECK(h.commit(s2b, "wb_temperature_k", t0 + 100ms, true));
    CHECK_EQ(h.steps(), size_t{3});
    CHECK_EQ(h.position(), size_t{3});
    CHECK(h.step(1).settings == s2);
    CHECK(h.step(2).settings == s2b && h.step(2).control == "wb_temperature_k");
    CHECK(!h.can_redo());
    CHECK(h.folded());   // as restored, until the next reset
    // After a restore at the end, too: no merge into the last restored step.
    h.restore(start, three, 3, false);
    CHECK(!h.folded());
    RenderSettings s3b = s3;
    s3b.film = "kodak_gold_200";
    CHECK(h.commit(s3b, "film", t0 + 100ms, true));
    CHECK_EQ(h.steps(), size_t{4});
    CHECK(h.undo() == s3);
    CHECK(h.undo() == s2);

    // Bad histories: std::invalid_argument, nothing changed.
    const auto rejected = [&](const std::deque<HistoryStep>& steps, size_t position) {
        const RenderSettings before = h.current();
        const size_t n = h.steps(), pos = h.position();
        bool threw = false;
        try {
            h.restore(RenderSettings{}, steps, position, false);
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        CHECK(h.current() == before && h.steps() == n && h.position() == pos);
        return threw;
    };
    CHECK(rejected(three, 4));
    CHECK(rejected({}, 1));
    std::deque<HistoryStep> many;
    for (size_t k = 1; k <= History::kMaxSteps; ++k) many.push_back({"exposure_ev", with_exposure(k * 0.01), false, {}});
    History full;
    full.restore(RenderSettings{}, many, History::kMaxSteps, true);   // exactly kMaxSteps: fine
    CHECK_EQ(full.steps(), History::kMaxSteps);
    CHECK(full.current() == many.back().settings);
    many.push_back({"exposure_ev", with_exposure(20.0), false, {}});
    CHECK(rejected(many, 0));
    // restore(start, {}, 0, false) is reset(start), folded aside
    h.restore(start, {}, 0, false);
    CHECK(h.current() == start && h.steps() == 0 && !h.can_undo() && !h.can_redo());
}

// P11-R7: amend changes start (from_start) and the steps from index `first` on in place: no step added or removed,
// position and folded kept; first > steps() throws and changes nothing.
void test_amend() {
    const RenderSettings s0;
    History h(s0);
    RenderSettings a = s0;
    a.exposure_ev = 0.1;
    h.commit(a, "exposure_ev", t0);
    RenderSettings b = a;
    b.film = "kodak_gold_200";
    h.commit(b, "film", t0);
    RenderSettings c = b;
    c.exposure_ev = 0.2;
    h.commit(c, "exposure_ev", t0);
    CHECK_EQ(h.position(), size_t{3});
    const auto ae = [](double v) { return [v](RenderSettings& s) { s.ae_ev = v; }; };
    h.amend(true, 1, ae(0.5));
    CHECK_EQ(h.start().ae_ev, 0.5);
    CHECK_EQ(h.step(0).settings.ae_ev, 0.0);   // before `first`: untouched
    CHECK_EQ(h.step(1).settings.ae_ev, 0.5);
    CHECK_EQ(h.step(2).settings.ae_ev, 0.5);
    CHECK_EQ(h.step(1).control, std::string("film"));
    CHECK_EQ(h.position(), size_t{3});
    CHECK_EQ(h.steps(), size_t{3});
    CHECK(!h.folded());
    CHECK(h.current() == h.step(2).settings);
    const std::optional<RenderSettings> u = h.undo();
    CHECK(u && *u == h.step(1).settings && u->ae_ev == 0.5);
    h.amend(false, 0, ae(0.25));   // every step, not start
    CHECK_EQ(h.start().ae_ev, 0.5);
    for (size_t k = 0; k < 3; ++k) CHECK_EQ(h.step(k).settings.ae_ev, 0.25);
    CHECK_EQ(h.position(), size_t{2});
    h.amend(false, 3, ae(9));   // first == steps(): no step
    for (size_t k = 0; k < 3; ++k) CHECK_EQ(h.step(k).settings.ae_ev, 0.25);
    // a step left equal to the one before it stays
    h.amend(false, 2, [](RenderSettings& s) { s.exposure_ev = 0.1; });
    CHECK(h.step(2).settings == h.step(1).settings);
    CHECK_EQ(h.steps(), size_t{3});
    const History before = h;
    bool threw = false;
    try {
        h.amend(false, 4, ae(1));
    } catch (const std::out_of_range&) {
        threw = true;
    }
    CHECK(threw);
    CHECK(h.start() == before.start() && h.steps() == 3 && h.position() == 2);
    for (size_t k = 0; k < 3; ++k) CHECK(h.step(k).settings == before.step(k).settings);
}

// Plan 12 task 1 (P12-R2): the edit layer is part of the snapshot. One edit key changed makes a different snapshot, and
// going back is bit-for-bit the one before.
void test_edit_layer() {
    const RenderSettings s0;
    RenderSettings s1 = s0;
    s1.edit.contrast = 12;
    RenderSettings s2 = s1;
    s2.edit.grade_shadows.hue = 200;
    RenderSettings s3 = s2;
    s3.edit.points.push_back({});
    CHECK(!(s0 == s1) && !(s1 == s2) && !(s2 == s3));
    History h(s0);
    CHECK(h.commit(s1, "edit_contrast", t0));
    CHECK(h.commit(s2, "edit_grade_shadows_hue", t0));
    CHECK(h.commit(s3, "edit_points", t0));
    CHECK(!h.commit(s3, "edit_points", t0));   // no change, no step
    CHECK(h.undo() == s2 && h.undo() == s1 && h.undo() == s0);
    CHECK(h.redo() == s1 && h.redo() == s2 && h.redo() == s3);
    CHECK(h.current().edit == s3.edit);
}

// plan 14 (P14-R4): a step with lib != 0 never merges, and a nudge never merges into it; lib 0 is as before.
void test_lib() {
    const RenderSettings s0;
    RenderSettings s1 = s0, s2, s3, s4;
    s1.exposure_ev = 0.1;
    s2 = s1;
    s2.exposure_ev = 0.2;
    s3 = s2;
    s3.exposure_ev = 0.3;
    s4 = s3;
    s4.exposure_ev = 0.4;

    // a tagged step, then nudges of its own control within 500 ms: all separate steps, the tag stays on the first
    History h(s0);
    CHECK(h.commit(s1, "exposure_ev", t0, true, 7));
    CHECK(h.step(0).lib == 7 && h.step(0).nudge);
    CHECK(h.commit(s2, "exposure_ev", t0 + 10ms, true));   // would merge into an ordinary nudge
    CHECK(h.steps() == 2 && h.step(0).settings == s1 && h.step(0).lib == 7 && h.step(1).lib == 0);
    CHECK(h.commit(s3, "exposure_ev", t0 + 20ms, true));   // the ordinary one merges as ever
    CHECK(h.steps() == 2 && h.step(1).settings == s3 && h.step(0).lib == 7);
    // a tagged step on top of an ordinary nudge of the same control: does not merge into it
    CHECK(h.commit(s4, "exposure_ev", t0 + 30ms, true, 8));
    CHECK(h.steps() == 3 && h.step(1).settings == s3 && h.step(2).lib == 8 && h.step(2).settings == s4);
    // a nudge that would cancel the tagged step's change (back to the settings before it) stays a step of its own
    CHECK(h.commit(s3, "exposure_ev", t0 + 40ms, true));
    CHECK(h.steps() == 4 && h.step(2).lib == 8 && h.step(3).lib == 0 && h.current() == s3);
    CHECK(h.undo() == s4 && h.undo() == s3 && h.step(h.position() - 1).lib == 0);

    // redo dropped, undo/redo, the 1,000 fold: a tag travels with its step
    History g(s0);
    CHECK(g.commit(s1, "paste_settings", t0, false, 5));
    CHECK(g.commit(s2, "exposure_ev", t0));
    CHECK(g.undo() == s1 && g.undo() == s0 && g.redo() == s1 && g.step(0).lib == 5);
    CHECK(!g.commit(s1, "paste_settings", t0, false, 6));   // equal to current: nothing recorded, no tag
    CHECK(g.steps() == 2 && g.step(0).lib == 5);
    CHECK(g.commit(s3, "paste_settings", t0, false, 6) && g.steps() == 2 && g.step(1).lib == 6);   // s2 dropped

    // lib 0 as before: same-control nudges merge and cancel
    History k(s0);
    CHECK(k.commit(s1, "exposure_ev", t0, true));
    CHECK(k.commit(s2, "exposure_ev", t0 + 10ms, true) && k.steps() == 1 && k.step(0).lib == 0);
    CHECK(k.commit(s0, "exposure_ev", t0 + 20ms, true) && k.steps() == 0);

    // the fold: the tagged oldest step goes into start, the later tags keep their place
    History f(s0);
    RenderSettings s = s0;
    for (int i = 1; i <= int(History::kMaxSteps) + 1; ++i) {
        s.exposure_ev = i / 100.0;
        CHECK(f.commit(s, "paste_settings", t0, false, uint64_t(i)));
    }
    CHECK(f.steps() == History::kMaxSteps && f.folded() && f.step(0).lib == 2 && f.step(History::kMaxSteps - 1).lib == History::kMaxSteps + 1);

    // restore keeps the tags
    History r;
    std::deque<HistoryStep> steps;
    steps.push_back({"paste_settings", s1, false, {}, 9});
    r.restore(s0, steps, 1, false);
    CHECK(r.step(0).lib == 9 && r.undo() == s0);
}

// plan 14b task 5 (P14b-R9): the photo info on the steps
PhotoMeta pm(int rating, Flag f = Flag::None, Label l = Label::None) { return PhotoMeta{rating, f, l}; }

void test_meta() {
    const RenderSettings s0, s1 = with_exposure(0.3), s2 = with_exposure(0.6);
    History h(s0);
    CHECK(h.meta() == PhotoMeta{} && h.start_meta() == PhotoMeta{});
    CHECK(!h.commit_meta(PhotoMeta{}, "rating", t0) && h.steps() == 0);   // equal: nothing recorded
    CHECK(h.commit(s1, "exposure_ev", t0));
    CHECK(h.step(0).meta == PhotoMeta{});
    CHECK(h.commit_meta(pm(3), "rating", t0));
    CHECK(h.steps() == 2 && h.step(1).settings == s1 && h.step(1).meta == pm(3) && !h.step(1).nudge && h.step(1).control == "rating");
    CHECK(h.meta() == pm(3) && h.current() == s1);
    CHECK(!h.commit_meta(pm(3), "rating", t0) && h.steps() == 2);
    // never merges into the step before, whatever the time: two quick info steps are two steps
    CHECK(h.commit_meta(pm(4), "rating", t0) && h.steps() == 3 && h.step(2).meta == pm(4));
    // a following nudge never merges into the info step, and carries the info on
    CHECK(h.commit(s2, "exposure_ev", t0 + 10ms, true));
    CHECK(h.commit(with_exposure(0.7), "exposure_ev", t0 + 20ms, true));   // merges into the nudge above, not into the info step
    CHECK(h.steps() == 4 && h.step(2).meta == pm(4) && h.step(3).meta == pm(4) && h.step(3).settings == with_exposure(0.7));
    // an info step between nudges of the same control: no merge
    History n(s0);
    CHECK(n.commit(s1, "exposure_ev", t0, true));
    CHECK(n.commit_meta(pm(1), "rating", t0 + 1ms));
    CHECK(n.commit(s2, "exposure_ev", t0 + 2ms, true) && n.steps() == 3);
    // undo / redo give the settings back, meta() follows the position
    History u(s0);
    u.commit_meta(pm(2, Flag::Pick), "flag", t0);
    u.commit(s1, "exposure_ev", t0);
    u.commit_meta(pm(2, Flag::Pick, Label::Red), "label", t0);
    CHECK(u.meta() == pm(2, Flag::Pick, Label::Red) && u.start_meta() == PhotoMeta{} && u.steps() == 3);
    CHECK(u.undo() == s1 && u.meta() == pm(2, Flag::Pick));
    CHECK(u.undo() == s0 && u.meta() == pm(2, Flag::Pick) && u.position() == 1);
    CHECK(u.undo() == s0 && u.meta() == PhotoMeta{} && u.position() == 0);
    CHECK(u.redo() == s0 && u.meta() == pm(2, Flag::Pick));
    CHECK(u.redo() == s1 && u.meta() == pm(2, Flag::Pick));
    CHECK(u.redo() == s1 && u.meta() == pm(2, Flag::Pick, Label::Red));
    for (size_t p : {size_t(0), size_t(2), size_t(1), size_t(3)}) {
        u.jump(p);
        CHECK(u.meta() == (p == 0 ? PhotoMeta{} : p == 3 ? pm(2, Flag::Pick, Label::Red) : pm(2, Flag::Pick)));
    }
    // commit_meta after an undo drops the redo steps
    u.jump(1);
    CHECK(u.commit_meta(pm(5), "rating", t0) && u.steps() == 2 && u.meta() == pm(5));
    // the settings of an info step are EXACTLY the step before's, an auto_exposure stamp included
    RenderSettings ae = s1;
    ae.auto_exposure = !s0.auto_exposure;
    ae.ae_ev = 1.25;
    History a(s0);
    a.commit(ae, "exposure_ev", t0);
    a.commit_meta(pm(1), "rating", t0);
    CHECK(a.step(1).settings == ae && a.step(1).settings.auto_exposure == ae.auto_exposure && a.step(1).settings.ae_ev == 1.25);
    // lib != 0 works like commit's: carried, never merged
    History l(s0);
    CHECK(l.commit_meta(pm(1), "rating", t0, 7) && l.step(0).lib == 7);
}

void test_meta_fold() {
    // the 1,000 fold: the info of the step folded away goes into start_meta
    History h(RenderSettings{});
    CHECK(h.commit_meta(pm(2), "rating", t0));   // step 1, to be folded
    RenderSettings s;
    for (int i = 1; i < int(History::kMaxSteps); ++i) {
        s.exposure_ev = i / 100.0;
        CHECK(h.commit(s, "exposure_ev", t0));
    }
    CHECK(h.steps() == History::kMaxSteps && !h.folded() && h.start_meta() == PhotoMeta{});
    s.exposure_ev = 99;
    CHECK(h.commit(s, "exposure_ev", t0));   // the 1,001st: step 1 (the info step) folds into the start
    CHECK(h.folded() && h.steps() == History::kMaxSteps && h.start_meta() == pm(2) && h.step(0).meta == pm(2));
    h.jump(0);
    CHECK(h.meta() == pm(2));
    // an info step that folds the oldest step: the same
    History g(RenderSettings{});
    for (int i = 1; i <= int(History::kMaxSteps); ++i) {
        s.exposure_ev = i / 100.0;
        g.commit(s, "exposure_ev", t0);
    }
    CHECK(g.commit_meta(pm(4, Flag::Reject), "flag", t0) && g.folded() && g.steps() == History::kMaxSteps);
    CHECK(g.meta() == pm(4, Flag::Reject) && g.start_meta() == PhotoMeta{});
    // reset and restore take the start's info
    g.reset(RenderSettings{}, pm(1));
    CHECK(g.meta() == pm(1) && g.start_meta() == pm(1) && g.steps() == 0);
    g.reset(RenderSettings{});
    CHECK(g.meta() == PhotoMeta{});
    std::deque<HistoryStep> steps;
    steps.push_back({"rating", RenderSettings{}, false, {}, 0, pm(4)});
    History r;
    r.restore(RenderSettings{}, steps, 1, false, pm(3));
    CHECK(r.start_meta() == pm(3) && r.meta() == pm(4));
    CHECK(r.undo().has_value() && r.meta() == pm(3));
    r.restore(RenderSettings{}, steps, 1, false);   // the old call: the default
    CHECK(r.start_meta() == PhotoMeta{});
}

// Plan 24 task 3 (P24-R2, G3): a stroke is one shared object however many steps hold it.
StrokeRef stroke200(int seed) {
    Stroke s;
    for (int i = 0; i < 200; ++i) s.pts.push_back(pack_point({i / 199.0, 0.5 + 0.3 * std::sin(0.1 * i + seed)}));
    return StrokeRef(std::move(s));
}

// history_shares: 1,000 steps of one 200-point stroke each hold 1,000 Stroke objects in all (not 500,500); undo_same: undone, the settings are
// the first ones, and each step's strokes are those committed
void test_history_shares() {
    const RenderSettings s0 = with_exposure(0.1);
    History h(s0);
    RenderSettings s = s0;
    std::vector<const Stroke*> made;
    for (int i = 0; i < int(History::kMaxSteps); ++i) {
        if (s.masks.empty()) {
            Mask m;
            m.id = 1;
            MaskPart p;
            p.id = 2;
            m.parts = {p};
            s.masks = {m};
        }
        const StrokeRef st = stroke200(i);
        made.push_back(st.get());
        s.masks[0].parts[0].strokes.push_back(st);
        CHECK(h.commit(s, "mask_brush", t0 + std::chrono::seconds(i)));
    }
    CHECK_EQ(h.steps(), History::kMaxSteps);
    CHECK(!h.folded());
    std::set<const Stroke*> objects;
    size_t refs = 0;
    for (size_t i = 0; i < h.steps(); ++i)
        for (const Mask& m : h.step(i).settings.masks)
            for (const MaskPart& p : m.parts)
                for (const StrokeRef& r : p.strokes) {
                    objects.insert(r.get());
                    ++refs;
                }
    std::printf("history_shares: steps=%zu stroke_refs=%zu stroke_objects=%zu\n", h.steps(), refs, objects.size());
    CHECK_EQ(objects.size(), size_t(1000));
    CHECK_EQ(refs, size_t(500500));
    CHECK(objects == std::set<const Stroke*>(made.begin(), made.end()));

    // undo_same
    const auto mid = h.jump(500);
    CHECK(mid.masks.size() == 1 && mid.masks[0].parts[0].strokes.size() == 500 && mid.masks[0].parts[0].strokes[499].get() == made[499]);
    for (size_t i = 0; i < 500; ++i) CHECK(h.undo().has_value());
    CHECK(!h.can_undo() && h.current() == s0 && h.current().masks.empty());
    const auto again = h.redo();
    CHECK(again && again->masks.size() == 1 && again->masks[0].parts[0].strokes.size() == 1 && again->masks[0].parts[0].strokes[0].get() == made[0]);
}

// equal_content_no_step: the same settings with other objects of equal content (a stroke copied) record nothing
void test_equal_content_no_step() {
    RenderSettings s;
    Mask m;
    m.id = 1;
    MaskPart p;
    p.id = 2;
    p.strokes = {stroke200(1)};
    m.parts = {p};
    s.masks = {m};
    History h;
    CHECK(h.commit(s, "mask_brush", t0));
    RenderSettings copy = s;
    copy.masks[0].parts[0].strokes = {StrokeRef(*s.masks[0].parts[0].strokes[0])};   // a new object, the same stroke
    CHECK(copy.masks[0].parts[0].strokes[0].get() != s.masks[0].parts[0].strokes[0].get());
    CHECK(!h.commit(copy, "mask_brush", t0 + 1s));
    CHECK_EQ(h.steps(), size_t(1));
    Stroke other = *s.masks[0].parts[0].strokes[0];
    other.pts.back()[0] = uint16_t(other.pts.back()[0] ^ 1u);   // one point one step off: a change
    copy.masks[0].parts[0].strokes = {StrokeRef(other)};
    CHECK(h.commit(copy, "mask_brush", t0 + 2s));
    CHECK_EQ(h.steps(), size_t(2));
}

}  // namespace

int main() {
    test_meta();
    test_meta_fold();
    test_basic();
    test_same_settings();
    test_redo_dropped();
    test_nudge_merge();
    test_edit_nudge();
    test_nudge_after_undo();
    test_nudge_after_cancel();
    test_nudge_cancels();
    test_cap();
    test_jump();
    test_random_roundtrip();
    test_reset();
    test_restore();
    test_amend();
    test_edit_layer();
    test_lib();
    test_history_shares();
    test_equal_content_no_step();
    return check_result();
}
