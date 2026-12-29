#include <QAction>
#include <QCoreApplication>
#include <QKeyCombination>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLineEdit>
#include <QLockFile>
#include <QMessageBox>
#include <QString>
#include <QToolButton>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

#include "app/catalog.hpp"
#include "app/edits.hpp"
#include "app/history.hpp"
#include "app/library.hpp"
#include "app/main_window.hpp"
#include "app/platform.hpp"
#include "app/selftest.hpp"
#include "app/selftest_util.hpp"
#include "app/slider_row.hpp"
#include "app/strings.hpp"
#include "app/thumb_strip.hpp"
#include "app/widgets.hpp"

namespace otaru::app {

namespace fs = std::filesystem;

namespace {

// A photo's history as the window holds and shows it.
struct Snap {
    RenderSettings settings, start;
    std::vector<std::string> controls;
    std::vector<RenderSettings> steps;   // each step's settings, oldest first
    size_t position = 0;
    bool folded = false;
    std::vector<std::wstring> rows;   // the History list's texts
    bool operator==(const Snap&) const = default;
};

Snap snap_of(const MainWindow& w) {
    const History& h = w.history();
    Snap s{w.settings(), h.start(), {}, {}, h.position(), h.folded(), {}};
    for (size_t k = 0; k < h.steps(); ++k) {
        s.controls.push_back(h.step(k).control);
        s.steps.push_back(h.step(k).settings);
    }
    for (size_t k = 0; k < w.history_list()->rows(); ++k) s.rows.push_back(w.history_list()->text(k));
    return s;
}

// `after` is `before` with one step more, of exposure_ev at `ev`, and the position on it
bool one_more(const Snap& before, const Snap& after, double ev) {
    const size_t n = before.steps.size();
    return after.steps.size() == n + 1 && after.position == n + 1 && after.start == before.start &&
           std::equal(before.steps.begin(), before.steps.end(), after.steps.begin()) &&
           after.controls.back() == "exposure_ev" && std::abs(after.steps.back().exposure_ev - ev) < 1e-9 &&
           after.settings == after.steps.back() && after.rows.size() == n + 2 &&
           std::equal(before.rows.begin(), before.rows.begin() + std::ptrdiff_t(n + 1), after.rows.begin());
}

std::string bytes_of(const fs::path& f) {
    std::ifstream in(f, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// p's record in `edits` as a store of its own reads it from the file; nullopt when there is none or it cannot be read
std::optional<PhotoRecord> on_disk(const fs::path& edits, const PhotoRef& p) {
    try {
        return EditStore(edits).load(p);
    } catch (const RecordError&) {
        return std::nullopt;
    }
}

bool no_files(const fs::path& dir) {
    std::error_code ec;
    return !fs::exists(dir, ec) || fs::is_empty(dir, ec);
}

}  // namespace

// --selftest-edits <a> <b> <c> --data-dir <d> (plan 9 task 8: P9-R10, P9-R11, P9-R16, P9-R23, P9-R26, F2, F3, F19,
// F28), a, b, c the CC0 Canon CR2, Nikon NEF and Sony ARW (read-only), <d> a test catalog (run_selftest cleans it,
// start and end), B = <d's parent>\<d's stem>-2.otaru refused unless catalog_dir_refusal takes it, cleaned at the start
// and the end. The window: MainWindow(false) over the work area, Carry Settings on. Steps are Qt events on the real
// widgets (drive, key, mouse); a key goes as Qt's shortcut path sends it (a ShortcutOverride to the focus widget when
// it is shown, else to the window; its press there when it takes it, else the window's action with that key). Checks,
// in order:
// - start: open_files([a, b, c]): a's settings app_default_settings() with grain_seed_of(a), no step, no record file;
// - edit_a: three steps on a (exposure_ev dragged, the film combo's Down key, the WB Daylight chip): after a flush
//   <d>\edits\<key(a)>.json holds them (version kRecordVersion, rev 1..3: each save at most one write), position 3;
// - carry (plan 29 task 2, an automatic paste): Right to b (read ahead first): its settings are a's with grain_seed_of(b)
//   (its Load frame too), as ONE step "carry_settings" on b's defaults (carry_step: History row "Carry Settings";
//   carry_seeds: b's seeds; carry_badge: b marked edited at once; carry_saved: its record after a flush);
//   recorded: that switch's times (plain_*: the UI thread's, key to the Preview and the Load frame presented);
// - carry_undo: Ctrl+Z gives b its defaults, carry_default_no_step: Right to c (no record) from that untouched b: no step, no
//   record; Left, Ctrl+Y: the carry again; carry_recorded_untouched: Left to a (back_a) finds a as it was left;
// - no_rerender (P9-R23): no Drag or Release frame of b within 500 ms after its Load frame;
// - edit_b: exposure_ev's Up key on b: one step;
// - back_a: Left to a: settings, start, steps, position 3 and the History rows as a was left; Ctrl+Z: position 2, the
//   panel and the Release frame after it with step 2's settings;
// - quick_back (F2): exposure_ev's Up key on a, Right to b within 20 ms, at once Left to a: that step is a's newest,
//   the position on it (written or not yet);
// - held_switch: exposure_ev pressed and moved on a, Right: b as it was left, the press over; its let-go there changes
//   nothing; Left: the drag is a's newest step. F19: a number typed in a's exposure_ev box, then a press on b's cell in
//   the film strip: b as it was left; Left: the typed value (on the step grid) is a's newest step;
// - carry_off: Settings › Carry Settings off, Right twice to c (no record): app_default_settings() with
//   grain_seed_of(c), no step; on again;
// - merged_away: on c, exposure_ev's Up and at once Down (the Down merged into the Up's step, P7-R10): plan 25c (P25c-R4):
//   the start is automatic and the step set by hand at 0 EV, so one step remains; after a flush c's record has it;
// - unreadable (F9, F28): a garbage file under c's key, c opened again: the info line ErrorEditsRead, still after the
//   Load frame; one step, a flush: the file as it was, nothing queued, no ErrorEditsSave; Left and Right to c again:
//   the same (not saved this run). Review I1: the line set to something else, then a step: ErrorEditsRead again; a
//   switch to B and back: ErrorEditsRead after StatusCatalog;
// - readable_later (review I1): c's garbage replaced by a valid record (a store of the test's own), c opened again:
//   that record shown, ErrorEditsRead all the same; a step, a flush: the file as written (blocked for the run);
// - catalog_switch (Task 6b M1, P9-R26): on a, one exposure_ev step and a number typed in its box, open_catalog(B,
//   true): d's record of a ends with the typed value as its newest step, B\edits holds nothing, B empty so no photo
//   open (owner 2026-12-14); open_catalog(d, false): a's steps, position and rows as before plus the typed step;
// - restart (F28 (c)): a number typed in a's box, the window closed: a new window opens d (the old one's lock let go,
//   the old window still there) and the three photos: a's history is the one before plus the typed step; Ctrl+Z twice,
//   Ctrl+Y twice: each time the panel and the Release frame after it hold that position's settings; the rows "Opened"
//   + one per step;
// - moves (P9-R11): Ctrl+Z, Ctrl+Y and a press on History row 1 each save a's position: Right and Left after each bring
//   it back (the steps kept);
// - other_window: a store of the test's own (another OTARU window) writes a's record again, then (in Korean) a step on
//   a: the info line ErrorEditsSave + a's file name (review M3) + the record's path + EditsOtherWindow, in Korean;
// - thousand: Right to b, settings_changed 1,005 times (exposure_ev each time another value, no key): 1,000 steps,
//   folded, position 1,000; the window closed and a third one opened: b the same, its bottom row "Earlier". Recorded:
//   the record's size, the flush after the last change, the UI thread's time per change (median, max), the switch to b
//   on the UI thread (open_ms), and the switch timings with records (Right to b read ahead, Left back to a: key to the
//   Preview and the Load frame presented);
// - source_throw (final review M1): the test holds a's record lock and queues a record of a whose position is past its
//   steps in the window's store; Right to b, then open_photo(a) throws (History::restore): the source is a alone and
//   current() 0 (within it); a language change draws the strip head again;
// - close_failed (final review M3): the window closed, its last flush fails on that lock: one box (show_box), its text
//   ErrorEditsSave + a's file name;
// - config: the user's app.json, edits\, cache\thumbs\, Documents\OTARU and default catalog untouched; written: the
//   photos' folder's listing (hidden and system files too) the same (F22).
// Exit 0 when every check passes, else 1.
int selftest_edits(const Options& o) {
    if (o.data_dir.empty() || o.photos.size() != 3) {
        print_line("selftest-edits: usage error: --selftest-edits <a> <b> <c> --data-dir <d>", o.report);
        return 1;
    }
    const fs::path d = normal_path(o.data_dir), root = build_root();
    const fs::path cat_b = d.parent_path() / (d.stem().wstring() + L"-2.otaru");
    {
        std::vector<fs::path> args = o.photos;
        if (const fs::path def = default_catalog_path(documents_folder()); !def.empty()) args.push_back(def);
        if (const std::string why = catalog_dir_refusal(cat_b, root, args); !why.empty()) {
            print_line("selftest-edits: data-dir refused: " + why, o.report);
            return 1;
        }
    }
    clean_data_dir(cat_b, root);   // a run that stopped half-way
    const fs::path photo_dir = normal_path(o.photos[0]).parent_path();
    const auto listed_before = listing(photo_dir);
    const auto stamp_before = config_stamp();
    const auto deadline = Clock::now() + std::chrono::seconds(200);
    std::string line = "selftest-edits:", records;
    bool all = true;
    const auto check = [&](const char* name, bool ok, const std::string& why = {}) {
        line += std::string(" ") + name + (ok ? "=ok" : why.empty() ? "=WRONG" : "=WRONG(" + why + ")");
        all = all && ok;
    };

    // The window's frames as presented (declared before the windows: their hooks write it). One window at a time: a
    // new one is made after the old one's close and the old one let go once the new one is up (F28 (c)).
    std::vector<FrameTimes> seen;
    std::unique_ptr<MainWindow> w;
    std::unique_ptr<RealMouseGuard> guard;
    const auto start = [&](bool first) -> std::string {   // empty: up; else why not
        auto n = std::make_unique<MainWindow>(/*activate=*/false);
        n->set_carry_settings(true);   // off at first (owner 2026-11-26, spec 6.70 3): carry is tested
        if (!n->open_catalog(d, first)) return "catalog: " + narrow(n->catalog_problem());
        if (!n->start_rendering(o.validate)) return narrow(n->status());
        if (w) w->on_frame = {};
        seen.clear();
        n->on_frame = [&seen](const FrameTimes& f) { seen.push_back(f); };
        guard = std::make_unique<RealMouseGuard>(n.get());
        n->show();
        cover_work_area(*n);
        const bool ready = pump_until([&] { return n->renderer()->ready(); }, deadline);
        w = std::move(n);   // the old window goes here
        return ready ? std::string() : std::string("not ready");
    };
    const auto close = [&] {   // the window closed (its records flushed, its catalog let go), not yet destroyed
        w->on_frame = {};
        w->close();
        return w->closed() && !w->catalog();
    };
    const auto first = [&](uint64_t g, JobKind k) -> std::optional<FrameTimes> {   // g's first frame of kind k
        for (const FrameTimes& f : seen)
            if (f.generation == g && f.kind == k) return f;
        return std::nullopt;
    };
    // The current photo's Load frame came and its as-shot light reached the panel (the WB rows are on)
    const auto loaded = [&] {
        const uint64_t g = w->generation();
        return pump_until([&] { return first(g, JobKind::Load).has_value() && w->adjustments().photo().has_value(); },
                          Clock::now() + std::chrono::seconds(20));
    };
    // The current photo's first Release frame whose job was posted at or after t, waited for
    const auto release_after = [&](Clock::time_point t) -> std::optional<FrameTimes> {
        const uint64_t g = w->generation();
        const auto find = [&]() -> std::optional<FrameTimes> {
            for (const FrameTimes& f : seen)
                if (f.generation == g && f.kind == JobKind::Release && f.event >= t) return f;
            return std::nullopt;
        };
        pump_until([&] { return find().has_value(); }, Clock::now() + std::chrono::seconds(10));
        return find();
    };
    // A hidden focus widget (a value box's editor once committed, deleted later) is passed over: in this window, never
    // activated, Qt does not move the focus off it as it does in the active one (QWidget::hide)
    const auto press = [&](int k, Qt::KeyboardModifiers m = Qt::NoModifier) {
        QWidget* f = w->focusWidget();
        QWidget* to = f && f->isVisible() ? f : static_cast<QWidget*>(w.get());
        QKeyEvent over(QEvent::ShortcutOverride, k, m);
        over.ignore();
        QCoreApplication::sendEvent(to, &over);
        if (over.isAccepted()) {
            QKeyEvent down(QEvent::KeyPress, k, m), up(QEvent::KeyRelease, k, m);
            QCoreApplication::sendEvent(to, &down);
            QCoreApplication::sendEvent(to, &up);
            return;
        }
        const QKeySequence seq(QKeyCombination(m, Qt::Key(k)));
        for (QAction* a : w->findChildren<QAction*>())
            if (a->isEnabled() && a->shortcuts().contains(seq)) return a->trigger();
    };
    const auto send = [](QWidget* to, QEvent* e) {   // at once, then deleted
        const std::unique_ptr<QEvent> owned(e);
        QCoreApplication::sendEvent(to, owned.get());
    };
    const auto exposure = [&] { return w->adjustments().slider("exposure_ev"); };
    const auto nudge = [&] { send(exposure(), key(Qt::Key_Up)); };   // one step (a key nudge)
    // exposure_ev's value box opened and `x` typed in it, not committed; the value it commits to (the step grid)
    const auto type_in = [&](double x) {
        SliderRow* r = exposure();
        const QPointF p = r->value_rect().center();
        send(r, mouse(r, QEvent::MouseButtonPress, p));
        send(r, mouse(r, QEvent::MouseButtonRelease, p));
        if (QLineEdit* ed = r->editor()) ed->insert(QString::number(x, 'f', 6));
        return slider_value(r->control(), slider_t(r->control(), x));
    };
    // A value typed in exposure_ev's box that differs from its value now
    const auto typed_value = [&] {
        const Control& c = exposure()->control();
        const double now = exposure()->value();
        return now <= c.min + 4 * c.step ? c.min + 9.4 * c.step : c.min + 2.4 * c.step;
    };
    const auto flush = [&] {
        if (EditStore* s = w->edits()) s->flush();
    };
    const auto at = [&](size_t i) { return w->current() == i && w->photo() == w->source().photos[i].path; };
    const auto holds = [&](size_t i) {   // photo i read ahead (Task 6)
        const std::vector<fs::path> v = w->loader()->held();
        return std::find(v.begin(), v.end(), w->source().photos[i].path) != v.end();
    };
    const auto ms_to = [](Clock::time_point from, const std::optional<FrameTimes>& f) {   // to f presented
        return f ? std::format("{:.1f}", ms_of(f->presented - from)) : std::string("none");
    };

    const std::string up = start(/*first=*/true);
    if (!up.empty()) {
        print_line("selftest-edits: " + up, o.report);
        w.reset();
        clean_data_dir(cat_b, root);
        return 1;
    }

    // start
    w->open_files(o.photos);
    if (w->source().photos.size() != 3) {
        print_line("selftest-edits: the three photos did not open", o.report);
        w->close();
        clean_data_dir(cat_b, root);
        return 1;
    }
    const PhotoRef A = w->source().photos[0], B = w->source().photos[1], C = w->source().photos[2];
    const fs::path edits = d / L"edits";
    const auto file_of = [&](const PhotoRef& p) { return edits / (photo_key(p) + ".json"); };
    const auto with_seed = [](RenderSettings s, const PhotoRef& p) {
        s.grain_seed = grain_seed_of(p);
        s.marks.leak.seed = leak_seed_of(p);
        return s;
    };
    const auto automatic = [](RenderSettings s) {   // plan 25c (P25c-R9): the History's start of a photo with no record is automatic
        s.auto_exposure = true;
        return s;
    };
    {
        const bool order = A.path == normal_path(o.photos[0]) && B.path == normal_path(o.photos[1]) &&
                           C.path == normal_path(o.photos[2]);
        const RenderSettings want = with_seed(app_default_settings(), A);
        const bool seeds = grain_seed_of(A) != grain_seed_of(B) && grain_seed_of(B) != grain_seed_of(C) &&
                           grain_seed_of(A) != grain_seed_of(C);
        check("start", order && seeds && at(0) && w->settings() == want && w->history().steps() == 0 &&
                           w->history().start() == automatic(want) && w->adjustments().settings() == want &&
                           !fs::exists(file_of(A)),
              std::format("order={},seeds={}", order, seeds));
    }

    // edit_a
    Snap snap_a;
    {
        const bool ready = loaded();
        Panel& panel = w->adjustments();
        SliderRow* ex = exposure();
        const double t0 = slider_t(ex->control(), ex->value()), dt = t0 <= 0.5 ? 0.016 : -0.016;
        std::vector<Post> drag{{ex, mouse(ex, QEvent::MouseButtonPress, ex->point_at(t0))}};
        for (int i = 1; i <= 15; ++i) drag.push_back({ex, mouse(ex, QEvent::MouseMove, ex->point_at(t0 + i * dt)), 8});
        drag.push_back({ex, mouse(ex, QEvent::MouseButtonRelease, ex->point_at(t0 + 15 * dt)), 8});
        QWidget* daylight = panel.control_widget("wb_preset");
        std::vector<QWidget*> chips;
        for (QToolButton* b : daylight->findChildren<QToolButton*>(Qt::FindDirectChildrenOnly))
            if (dynamic_cast<Chip*>(b)) chips.push_back(b);
        if (chips.size() == 3) daylight = chips[1];
        const QPointF dc = QRectF(daylight->rect()).center();
        bool steps = ready;
        for (const std::vector<Post>& s :
             {drag, std::vector<Post>{{panel.control_widget("film"), key(Qt::Key_Down)}},
              std::vector<Post>{{daylight, mouse(daylight, QEvent::MouseButtonPress, dc)},
                                {daylight, mouse(daylight, QEvent::MouseButtonRelease, dc), 8}}}) {
            const size_t before = w->history().position();
            steps = drive(s, deadline) && w->history().position() == before + 1 && steps;
        }
        snap_a = snap_of(*w);
        flush();
        const std::optional<PhotoRecord> r = on_disk(edits, A);
        const std::string text = bytes_of(file_of(A));
        const bool version = text.find(std::format("\"version\":{}", kRecordVersion)) != std::string::npos;
        bool same = r && r->steps.size() == 3 && r->position == 3 && r->start == snap_a.start;
        for (size_t k = 0; same && k < 3; ++k)
            same = r->steps[k].settings == snap_a.steps[k] && r->steps[k].control == snap_a.controls[k];
        check("edit_a",
              steps && snap_a.steps.size() == 3 && snap_a.position == 3 && chips.size() == 3 && same && version &&
                  r->rev >= 1 && r->rev <= 3,
              std::format("ready={},steps={},record={},rev={}", ready, snap_a.steps.size(), same,
                          r ? r->rev : 0));
        records += std::format(" edit_a_rev={}", r ? r->rev : 0);
    }

    // carry, no_rerender
    {
        // Fix round 1: the switch is on for the carry (a is set by hand, so nothing is metered): the carry is a step made while on, so the catalog
        // says "edited with AE" as for every other step; off again after no_rerender
        w->set_auto_exposure(true);
        const bool ae_before = w->catalog() && w->catalog()->edited_with_ae();
        const RenderSettings want = with_seed(w->settings(), B);
        // b read ahead first, so the switch's times are those of a switch to a neighbour with no record (the baseline
        // of thousand's, in this window)
        const bool held = pump_until([&] { return holds(1); }, Clock::now() + std::chrono::seconds(10));
        const auto t = Clock::now();
        press(Qt::Key_Right);
        const double open_ms = ms_of(Clock::now() - t);
        // plan 29 task 2: the carry is one History step on b's own defaults (an automatic paste), saved at once, b marked edited
        const bool now = at(1) && w->settings() == want && w->history().steps() == 1 && w->history().position() == 1 &&
                         w->adjustments().settings() == want;
        const bool came = loaded();
        const std::optional<FrameTimes> load = first(w->generation(), JobKind::Load);
        check("carry", now && came && load && load->settings == want, std::format("now={},load={}", now, came));
        {
            const History& h = w->history();
            check("carry_step", h.steps() == 1 && h.step(0).control == "carry_settings" && h.step(0).settings.exposure_ev == want.exposure_ev &&
                                    w->history_list()->rows() == 2 && w->history_list()->text(1) == tr(Str::StepCarry) &&
                                    h.start() == automatic(with_seed(app_default_settings(), B)));
            check("carry_seeds", h.step(0).settings.grain_seed == grain_seed_of(B) && h.step(0).settings.marks.leak.seed == leak_seed_of(B) &&
                                     h.start().grain_seed == grain_seed_of(B) && h.start().marks.leak.seed == leak_seed_of(B) &&
                                     grain_seed_of(B) != grain_seed_of(A));
            check("carry_badge", w->edited_marks() && w->edited_marks()->get(photo_key(B)) == std::optional<bool>(true));
            flush();
            const std::optional<PhotoRecord> r = on_disk(edits, B);
            check("carry_saved", r && r->steps.size() == 1 && r->position == 1 && r->steps[0].control == "carry_settings" &&
                                     r->steps[0].settings == h.step(0).settings && r->start == h.start());
        }
        records += std::format(" plain_open_ms={:.1f} plain_preview_ms=", open_ms) +
                   ms_to(t, first(w->generation(), JobKind::Preview)) + " plain_film_ms=" + ms_to(t, load) +
                   (held ? "" : "(not_held)");
        settle(600);
        const bool again = !load || std::any_of(seen.begin(), seen.end(), [&](const FrameTimes& f) {
                               return f.generation == load->generation &&
                                      (f.kind == JobKind::Drag || f.kind == JobKind::Release) &&
                                      f.presented <= load->presented + std::chrono::milliseconds(500);
                           });
        check("no_rerender", came && !again);
        check("carry_marks_ae", !ae_before && w->catalog() && w->catalog()->edited_with_ae());
        w->set_auto_exposure(false);
    }

    // carry_undo, carry_default_no_step: Ctrl+Z gives b its defaults, and the badge goes; a photo with no record opened from that untouched b
    // carries nothing (no step, no record); Ctrl+Y gives the carry back
    {
        const RenderSettings defaults = with_seed(app_default_settings(), B);
        const RenderSettings carried = w->settings();
        auto t = Clock::now();
        press(Qt::Key_Z, Qt::ControlModifier);
        const std::optional<FrameTimes> undone = release_after(t);
        const bool back = w->history().position() == 0 && w->history().steps() == 1 && w->settings() == defaults &&
                          w->adjustments().settings() == defaults && undone && undone->settings == defaults;
        press(Qt::Key_Right);   // c: no record, carry on, b untouched
        const bool at_c = at(2) && loaded();
        flush();
        const bool none = at_c && w->history().steps() == 0 && w->settings() == with_seed(app_default_settings(), C) && !fs::exists(file_of(C)) &&
                          w->edited_marks() && w->edited_marks()->get(photo_key(C)) != std::optional<bool>(true);
        press(Qt::Key_Left);
        const bool at_b = at(1) && loaded() && w->history().position() == 0;
        t = Clock::now();
        press(Qt::Key_Y, Qt::ControlModifier);
        const std::optional<FrameTimes> redone = release_after(t);
        const bool forth = w->history().position() == 1 && w->settings() == carried && redone && redone->settings == carried;
        check("carry_undo", back && at_b && forth, std::format("back={},at_b={},forth={}", back, at_b, forth));
        check("carry_default_no_step", none);
    }

    // edit_b
    nudge();
    check("edit_b", w->history().steps() == 2 && w->history().position() == 2);

    // back_a
    {
        press(Qt::Key_Left);
        const bool same = at(0) && snap_of(*w) == snap_a;
        check("carry_recorded_untouched", same);   // plan 29 task 2: a photo with a record opens as it was left, nothing carried onto it
        check("back_a_loaded", loaded());   // plan 29 task 2: the Ctrl+Z below is made on a photo that has its Load frame (the visits to c and back left a not read ahead)
        const auto t = Clock::now();
        press(Qt::Key_Z, Qt::ControlModifier);
        const std::optional<FrameTimes> f = release_after(t);
        check("back_a",
              same && w->history().position() == 2 && w->adjustments().settings() == snap_a.steps[1] && f &&
                  f->settings == snap_a.steps[1],
              std::format("same={},position={}", same, w->history().position()));
    }

    // quick_back
    Snap snap_b;
    {
        nudge();
        const auto t = Clock::now();
        const RenderSettings stepped = w->settings();
        const size_t steps = w->history().steps();
        press(Qt::Key_Right);
        const double gap = ms_of(Clock::now() - t);
        snap_b = snap_of(*w);
        const bool at_b = at(1);
        press(Qt::Key_Left);
        const History& h = w->history();
        check("quick_back",
              at_b && at(0) && gap <= 20 && steps == 3 && h.steps() == 3 && h.position() == 3 &&
                  h.step(2).settings == stepped && h.step(2).control == "exposure_ev" && w->settings() == stepped,
              std::format("gap={:.1f},steps={},position={}", gap, h.steps(), h.position()));
        records += std::format(" quick_gap_ms={:.1f}", gap);
    }

    // held_switch
    {
        std::string why;
        const auto note = [&](const char* part, bool ok) {
            if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        };
        loaded();
        SliderRow* ex = exposure();
        const double t0 = slider_t(ex->control(), ex->value());
        const QPointF p = ex->point_at(t0), q = ex->point_at(t0 + (t0 <= 0.5 ? 0.05 : -0.05));
        note("press", drive({{ex, mouse(ex, QEvent::MouseButtonPress, p)}, {ex, mouse(ex, QEvent::MouseMove, q), 8}},
                            deadline) &&
                          w->adjustments().dragging());
        const RenderSettings dragged = w->settings();
        press(Qt::Key_Right);
        note("b", at(1) && !w->adjustments().dragging() && snap_of(*w) == snap_b);
        note("let_go", drive({{ex, mouse(ex, QEvent::MouseButtonRelease, q)}}, deadline) && snap_of(*w) == snap_b);
        press(Qt::Key_Left);
        const History& h = w->history();
        note("drag", at(0) && h.steps() == 4 && h.position() == 4 && h.step(3).control == "exposure_ev" &&
                         h.step(3).settings == dragged && dragged != snap_b.settings);
        // F19: a typed value, then a press on b's cell (the strip takes no focus: the box keeps it)
        const Snap before = snap_of(*w);
        const double want = type_in(typed_value());
        note("typing", exposure()->editor() != nullptr);
        ThumbStrip* strip = w->filmstrip();
        const Box c = strip->cell_rect(1);
        const QPointF centre(c.x + c.w / 2.0, c.y + c.h / 2.0);
        send(strip, mouse(strip, QEvent::MouseButtonPress, centre));
        send(strip, mouse(strip, QEvent::MouseButtonRelease, centre));
        note("cell", at(1) && !exposure()->editor() && snap_of(*w) == snap_b);
        press(Qt::Key_Left);
        note("typed", at(0) && one_more(before, snap_of(*w), want));
        check("held_switch", why.empty(), why);
    }

    // carry_off
    {
        w->action(Act::CarrySettings)->trigger();   // off
        press(Qt::Key_Right);
        press(Qt::Key_Right);
        const RenderSettings want = with_seed(app_default_settings(), C);
        const bool off = !w->carry_settings();
        check("carry_off", off && at(2) && w->settings() == want && w->history().steps() == 0 &&
                               w->history().start() == automatic(want) && w->adjustments().settings() == want);
        w->action(Act::CarrySettings)->trigger();   // on again
    }

    // merged_away: on c (no record), exposure_ev's Up and at once Down: the Up made c's record, the Down merged into that
    // step (P7-R10); plan 25c (P25c-R4): an exposure change sets the photo by hand, so the merged step (by hand at 0 EV)
    // differs from the automatic start and stays; the record follows with it
    {
        nudge();
        const bool made = w->history().steps() == 1;
        send(exposure(), key(Qt::Key_Down));
        const RenderSettings& st = w->history().current();
        const bool merged = w->history().steps() == 1 && w->history().position() == 1 && !st.auto_exposure && st.exposure_ev == 0 &&
                            st.ae_ev == 0 && w->history().start().auto_exposure;
        flush();
        const std::optional<PhotoRecord> r = on_disk(edits, C);
        check("merged_away", made && merged && r && r->steps.size() == 1 && r->position == 1 &&
                                 r->start == w->history().start() && r->steps[0].settings == st);
    }

    // unreadable
    {
        std::string why;
        const auto note = [&](const char* part, bool ok) {
            if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        };
        const std::string garbage = "This is not an OTARU record {";
        fs::create_directories(edits);
        std::ofstream(file_of(C), std::ios::binary) << garbage;
        const auto unread = [&] { return w->status().starts_with(tr(Str::ErrorEditsRead)); };
        const auto queued = [&] {   // the window's store holds c's record (else it reads the garbage file again)
            try {
                return w->edits() && w->edits()->load(C).has_value();
            } catch (const RecordError&) {
                return false;
            }
        };
        const auto step_kept_out = [&](const char* part) {   // one step on c: nothing saved
            nudge();
            const bool stepped = w->history().steps() >= 1;
            flush();
            settle(50);   // an on_error would be on the info line by now
            note(part, stepped && bytes_of(file_of(C)) == garbage && !queued() && unread());
        };
        w->show_index(2);   // c opened again
        note("said", at(2) && unread());
        note("kept", loaded() && unread());
        step_kept_out("first");
        press(Qt::Key_Left);
        press(Qt::Key_Right);
        note("again", at(2) && unread());
        step_kept_out("second");
        // Review I1: never silently. The line said something else, then a change: it says why again. A switch to B
        // and back: after StatusCatalog it says why.
        w->set_status(L"x");
        nudge();
        note("overwritten", unread());
        w->set_status(L"x");
        const bool switched = w->open_catalog(cat_b, true) && w->open_catalog(d, false);
        note("switch", switched);
        note("switch_at", at(2));
        note("switch_unread", unread());
        check("unreadable", why.empty(), why);
    }

    // readable_later (review I1): c's file reads well now (a record of the test's own store, as after a sync tool let
    // the file go); opened again, c shows that record but is still not saved this run, and the info line says so
    {
        std::error_code ec;
        fs::remove(file_of(C), ec);
        const RenderSettings start = with_seed(app_default_settings(), C);
        RenderSettings one = start;
        one.exposure_ev = 0.30;
        {
            EditStore other(edits);
            other.save(PhotoRecord{C, start, {HistoryStep{"exposure_ev", one, false, {}}}, 1, false});
        }   // written here
        const std::string written = bytes_of(file_of(C));
        const auto unread = [&] { return w->status().starts_with(tr(Str::ErrorEditsRead)); };
        w->show_index(2);
        const bool shown = at(2) && w->history().steps() == 1 && w->settings() == one && unread();
        nudge();
        flush();
        settle(50);
        check("readable_later",
              shown && !written.empty() && w->history().steps() == 2 && bytes_of(file_of(C)) == written && unread(),
              std::format("shown={},written={}", shown, !written.empty()));
    }

    // catalog_switch
    {
        std::string why;
        const auto note = [&](const char* part, bool ok) {
            if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        };
        press(Qt::Key_Left);
        press(Qt::Key_Left);
        note("a", at(0) && w->carry_settings() && loaded());
        nudge();
        const double want = type_in(typed_value());
        const Snap before = snap_of(*w);
        note("typing", exposure()->editor() != nullptr);
        note("opened", w->open_catalog(cat_b, true) && w->catalog() && w->catalog()->dir() == cat_b);
        const std::optional<PhotoRecord> r = on_disk(edits, A);
        note("saved", r && r->steps.size() == before.steps.size() + 1 && r->position == before.position + 1 &&
                          r->steps.back().control == "exposure_ev" &&
                          std::abs(r->steps.back().settings.exposure_ev - want) < 1e-9);
        note("b_empty", no_files(cat_b / L"edits"));
        note("empty", w->source().photos.empty() && w->photo().empty());   // owner 2026-12-14
        note("back", w->open_catalog(d, false) && at(0) && one_more(before, snap_of(*w), want));
        check("catalog_switch", why.empty(), why);
    }

    // restart
    {
        std::string why;
        const auto note = [&](const char* part, bool ok) {
            if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        };
        const double want = type_in(typed_value());
        const Snap before = snap_of(*w);
        note("typing", exposure()->editor() != nullptr);
        note("closed", close());
        const std::string again = start(/*first=*/false);
        note("start", again.empty());
        if (again.empty()) {
            w->open_files(o.photos);
            note("opened", at(0) && loaded());
            const Snap now = snap_of(*w);
            note("history", one_more(before, now, want) && w->adjustments().settings() == now.settings);
            const auto settings_at = [&](size_t k) { return k == 0 ? now.start : now.steps[k - 1]; };
            const size_t n = now.position;
            size_t k = n;
            for (const int k_ : {Qt::Key_Z, Qt::Key_Z, Qt::Key_Y, Qt::Key_Y}) {   // Ctrl+Z twice, Ctrl+Y twice
                k = k_ == Qt::Key_Z ? k - 1 : k + 1;
                const auto t = Clock::now();
                press(k_, Qt::ControlModifier);
                const std::optional<FrameTimes> f = release_after(t);
                note(k_ == Qt::Key_Z ? "undo" : "redo",
                     w->history().position() == k && w->adjustments().settings() == settings_at(k) &&
                         w->settings() == settings_at(k) && f && f->settings == settings_at(k));
            }
            const HistoryList* rows = w->history_list();
            note("rows", rows->rows() == now.steps.size() + 1 && rows->text(0) == tr(Str::HistoryStart) &&
                             rows->current() == n);
        }
        check("restart", why.empty(), why);
    }

    // moves (P9-R11): Ctrl+Z, Ctrl+Y and a press on a History row each save the position: Right and Left after each
    // bring it back
    {
        const auto away_and_back = [&] {
            press(Qt::Key_Right);
            press(Qt::Key_Left);
            return at(0);
        };
        const History& h = w->history();
        const size_t n = h.position();
        std::string why;
        press(Qt::Key_Z, Qt::ControlModifier);
        if (!(n >= 2 && away_and_back() && h.position() == n - 1)) why += "undo,";
        press(Qt::Key_Y, Qt::ControlModifier);
        if (!(away_and_back() && h.position() == n)) why += "redo,";
        HistoryList* list = w->history_list();
        const QPointF p = list->row_centre(1);
        send(list, mouse(list, QEvent::MouseButtonPress, p));
        send(list, mouse(list, QEvent::MouseButtonRelease, p));
        if (!(h.position() == 1 && away_and_back() && h.position() == 1 && h.steps() == n)) why += "jump,";
        check("moves", why.empty(), why);
    }

    // other_window: another OTARU window writes a's record (a store of its own); the next step on a is refused. In
    // Korean, so the store's kEditsOtherWindow ending shows as EditsOtherWindow in the language shown.
    {
        flush();
        {
            EditStore other(edits);
            std::optional<PhotoRecord> r;
            try {
                r = other.load(A);
            } catch (const RecordError&) {
            }
            if (r) other.save(std::move(*r));
        }   // written here
        w->set_ui_language(Lang::Ko);
        nudge();
        // the photo's file name first (review M3), then the record's path and why
        const std::wstring want = std::wstring(tr(Str::ErrorEditsSave, Lang::Ko)) + A.path.filename().wstring() +
                                  L": " + file_of(A).wstring() + L": " +
                                  std::wstring(tr(Str::EditsOtherWindow, Lang::Ko));
        flush();
        const bool said = pump_until([&] { return w->status() == want; }, Clock::now() + std::chrono::seconds(5));
        const std::wstring& s = w->status();   // the line stays English: only where it differs
        const bool saving = s.starts_with(std::wstring(tr(Str::ErrorEditsSave, Lang::Ko)) +
                                          A.path.filename().wstring()),
                   path = s.find(file_of(A).wstring()) != std::wstring::npos,
                   ending = s.ends_with(tr(Str::EditsOtherWindow, Lang::Ko));
        const std::string why = std::format("save={},path={},end_ko={}", saving, path, ending);
        w->set_ui_language(Lang::En);
        check("other_window", said, why);
    }

    // thousand
    {
        std::string why;
        const auto note = [&](const char* part, bool ok) {
            if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        };
        press(Qt::Key_Right);
        note("b", at(1));
        std::vector<double> ms;
        const double from = w->settings().exposure_ev;
        for (int k = 1; k <= 1005; ++k) {
            RenderSettings s = w->settings();
            s.exposure_ev = from + 0.001 * k;
            const auto t = Clock::now();
            w->settings_changed(s, Change{"exposure_ev"});
            ms.push_back(ms_of(Clock::now() - t));
        }
        w->adjustments().set_settings(w->settings());
        const History& h = w->history();
        note("made", h.steps() == History::kMaxSteps && h.folded() && h.position() == History::kMaxSteps);
        const Snap made = snap_of(*w);
        auto t = Clock::now();
        flush();
        const double flush_ms = ms_of(Clock::now() - t);
        std::error_code ec;
        const auto bytes = fs::file_size(file_of(B), ec);
        const std::vector<double> last(ms.end() - 100, ms.end());
        std::vector<double> reads;   // the record read from its file, as an open reads it (EditStore::load), 3 times
        for (int k = 0; k < 3; ++k) {
            EditStore probe(edits);   // nothing queued in it: load reads the file
            t = Clock::now();
            bool read = false;
            try {
                read = probe.load(B).has_value();
            } catch (const RecordError&) {
            }
            reads.push_back(read ? ms_of(Clock::now() - t) : -1);
        }
        records += std::format(" thousand_bytes={} thousand_flush_ms={:.1f} change_ms={:.2f}/{:.2f} read_ms={:.1f}",
                               ec ? 0 : bytes, flush_ms, median_of(last), *std::max_element(ms.begin(), ms.end()),
                               median_of(reads));
        note("closed", close());
        const std::string again = start(/*first=*/false);
        note("start", again.empty());
        if (again.empty()) {
            // The switch with records (a: its own; b: 1,000 steps), as Task 6's read-ahead: b held once a's film came
            w->open_files(o.photos);
            note("a", at(0) && loaded() &&
                          pump_until([&] { return holds(1); }, Clock::now() + std::chrono::seconds(10)));
            t = Clock::now();
            press(Qt::Key_Right);
            const double open_ms = ms_of(Clock::now() - t);
            const uint64_t g = w->generation();
            note("b_loaded", at(1) && loaded());
            const Snap now = snap_of(*w);
            note("kept", now.steps == made.steps && now.position == History::kMaxSteps && now.folded &&
                             now.rows.size() == History::kMaxSteps + 1 && now.rows[0] == tr(Str::HistoryEarlier) &&
                             now.settings == made.settings && now.start == made.start);
            records += std::format(" open_ms={:.1f}", open_ms) + " next_preview_ms=" +
                       ms_to(t, first(g, JobKind::Preview)) + " next_film_ms=" + ms_to(t, first(g, JobKind::Load));
            settle(300);
            t = Clock::now();
            press(Qt::Key_Left);
            const uint64_t g2 = w->generation();
            note("a_again", at(0) && loaded());
            records += " prev_preview_ms=" + ms_to(t, first(g2, JobKind::Preview)) +
                       " prev_film_ms=" + ms_to(t, first(g2, JobKind::Load));
        }
        check("thousand", why.empty(), why);
    }

    // source_throw (final review M1), close_failed (M3): a's record lock held by the test (another program), and a
    // record of a whose position is past its steps queued in the window's store (its write waits out the lock, so it
    // stays queued). From b, a opened as a source of its own: the restore of that record throws out of open_photo.
    {
        std::string why;
        const auto note = [&](const char* part, bool ok) {
            if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        };
        QLockFile other(QString::fromStdWString((fs::path(file_of(A)) += L".lock").wstring()));
        note("lock", other.tryLock(0));
        press(Qt::Key_Right);
        note("b", at(1));
        if (EditStore* s = w->edits()) s->save(PhotoRecord{A, with_seed(app_default_settings(), A), {}, 1, false});
        bool threw = false;
        try {
            w->open_photo(A.path);
        } catch (const std::exception&) {
            threw = true;
        }
        note("threw", threw);
        note("in_range", w->source().photos.size() == 1 && w->current() == 0);
        w->set_ui_language(Lang::Ko);   // the strip head again (retranslate)
        w->set_ui_language(Lang::En);
        check("source_throw", why.empty(), why);
        // The window closed: its last flush fails on the lock, and one error box says so (not only the info line)
        std::vector<QString> boxes;
        w->show_box = [&](QMessageBox& m) { boxes.push_back(m.text()); };
        const bool closed = close();
        w->show_box = {};
        const QString want = qs(std::wstring(tr(Str::ErrorEditsSave)) + A.path.filename().wstring() + L": ");
        check("close_failed", closed && boxes.size() == 1 && boxes[0].startsWith(want),
              std::format("closed={},boxes={}", closed, boxes.size()));
    }

    close();
    w.reset();
    guard.reset();
    clean_data_dir(cat_b, root);
    check("config", config_stamp() == stamp_before);
    const bool written = listing(photo_dir) != listed_before;
    line += written ? " written=WRONG" : " written=0";
    all = all && !written;
    print_line(line + records, o.report);
    return all ? 0 : 1;
}

}  // namespace otaru::app
