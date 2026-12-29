#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QFocusEvent>
#include <QGuiApplication>
#include <QKeySequence>
#include <QLineEdit>
#include <QScrollArea>
#include <QScrollBar>
#include <QtGui/private/qguiapplication_p.h>   // press_down: the button state a real press holds (Qt6::GuiPrivate)

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "app/canvas_widget.hpp"
#include "app/controls.hpp"
#include "app/history.hpp"
#include "app/library.hpp"
#include "app/main_window.hpp"
#include "app/selftest.hpp"
#include "app/selftest_util.hpp"
#include "app/slider_row.hpp"
#include "app/strings.hpp"
#include "app/style.hpp"
#include "app/theme.hpp"
#include "app/widgets.hpp"

namespace otaru::app {

// --selftest-undo <photo> (P7-R10, P7-R11, Review Focus 1 and 5): the app as in normal use, shown without activation
// over the screen's work area. Once the first film render is on screen and the photo's as-shot light has reached the
// panel, Qt events on the real panel widgets (posted by drive()) make nine steps; each must raise history().position()
// by one, and the panel's settings after it are S1..S9 (S0: the settings at the open):
//   1 exposure_ev dragged (press on the thumb, 15 moves, release)  2 wb_temperature_k Up x3, 100 ms apart: one step
//   3 Up once 600 ms later: a new step  4 grain_active clicked  5 the film combo's Down key (the next film)
//   6 the WB Daylight chip clicked  7 print_exposure dragged  8 a double-click on its thumb (back to its default 1.0)
//   9 scan_film clicked
// - merged: steps 2 and 3 each add one step, and step 2's three keys all moved the slider;
// - undo: Undo x9 (QAction::trigger()); for k = 8..0 the panel holds and shows S[k] at once, and the Release frame made
//   after the trigger is presented with S[k]; at 0 Undo is off and Redo on;
// - redo: Redo x9, the same with S1..S9; at the end Redo is off;
// - burst (Review Focus 1): Undo x5 without waiting: the Release frame made after the last one holds S4, and no other
//   Drag/Release frame is presented in the 400 ms after it;
// - held (Review Focus 1, M1): with only a press on exposure_ev's thumb, its Up key moves nothing and makes no step,
//   and the let-go (no move) makes none either; a drag interrupted by Loupe (the panel hidden) ends as a let-go there
//   would: one step, its value;
// - stale (M4): a press and a move whose let-go never comes, then Undo: the press ends as its let-go would (one step,
//   its value) and Undo takes that step back; Redo brings it again. Posted events leave Qt's button state up
//   (QGuiApplication::mouseButtons() follows only the window system's and spontaneous events), which is what a let-go
//   lost to a popup leaves too. So a press with the button really down cannot be made here: Undo doing nothing then is
//   the human check K3;
// - reopen (Review Focus 5): with wb_temperature_k pressed, the same photo opened again: the open disables the WB rows,
//   which ends that press; once that Load is on screen (with the settings of before) Undo and Redo are off and the
//   panel still holds the settings of before;
// - carry (P8-R35, owner feedback 13-1): Settings › Carry Settings to Next Photo, on at first: exposure_ev set to
//   +0.30 EV (settings_changed), the same photo opened again: its Load frame and the settings keep it. The film combo's
//   Down key (one step; the info line names another film), then the action triggered: off, steps and position as they
//   were. With wb_temperature_k pressed and moved, not let go (the open ends that drag first, as the photo before's;
//   plan 9 F3: nothing is posted for the new photo), opened again: at once the drag is over and the settings, the
//   panel (exposure_ev's value 0) and the new history's start (position 0, no step) are app_default_settings() (with
//   the photo's grain_seed_of, P9-R10) and the
//   info line names its film and paper, "Portra 400" and "Portra Endura" (pre-flight 3 F53); then the Load frame, and
//   every frame of that photo in the 400 ms after it, holds them. exposure_ev set to -0.40 EV, the action triggered
//   (on again), opened again: the Load frame, the settings and the panel keep -0.40 EV. It ends on, and the parts after
//   it run on that photo;
// - history (P8-R7, Review Focus 3): on the reopened photo (its history new), three steps: exposure_ev dragged,
//   grain_active clicked, the film combo's Down key (H1..H3; H0 the start). The History list: rows 0..3, 3 current,
//   row k named step_label of step k - 1 with H[k], row 0 "Opened"; the top bar's Undo and Redo buttons move it; a
//   press on row 1 jumps there (the panel at once, the Release frame after it with H1, no step); Undo / Redo from
//   there, then a new drag drops the steps after it; a thumb press whose let-go never came (posted: the button state
//   is up), then a press on row 0: the press ends as its let-go would (no move: no step) and the jump goes to 0
//   (stale's path); press_down (final fix wave F1): the same with Qt's left button state down for the row's press, as a
//   real press holds it: the press ends and the jump goes to the top row, then row 0 again; Redo, a slider row given
//   the focus (as a click or a typed value leaves it), then a press on row 0: Up and PageDown sent to the window's
//   focus widget change nothing, the redo rows stay (jump_keys, fix round 2); the
//   mode switch's two cells (P9-R15, F8: after G's and D's actions its Library half is Grid, the canvas hidden, f8_grid;
//   its Develop half shows the canvas with a View frame, f8_develop; E's action is Loupe, f8_loupe) and the two panel
//   toggles, each pressed twice, take effect (each panel hidden and shown), and so do the scopes card's two scope
//   cells, three waveform cells, two scale cells (P8-R23) and
//   two presses on its chevron (P8-R15), Settings › Theme's Light Gray and Dark Gray (P8-R17) and View › 300%, 100%,
//   Fit (P8-R28: 300 %, then 100 % with the click zoom back to 100 %, then fitted; zoom_save, final fix 2 M2: with a
//   scratch app.json, 300% writes it, 300% again writes nothing, 100% writes it) and View › Info Overlay three times
//   (P8-R29: Info 1, Info 2, off) and a drag on each of the two grips (P8-R30), and make no step and move nothing.
//   Then Redo to the newest step again, then developing, then typed. After typed:
//   the scroll part (fix rounds 1, 2: see there) and fold_press (fix round 2: settings_changed fills the history to
//   1,000 steps, a value is typed, a press on the row of step 500 lands on step 500's settings although the typed
//   value's commit folded the oldest step: position 499, the bottom row Earlier). A failed part is named on the line;
// - typed (P8-R6, spec 6-32): exposure_ev's value box opens with its number selected; a typed number committed by
//   Enter or a focus out is clamped and put on the step grid, shown, in the settings and in the next Release frame, as
//   exactly one step of exposure_ev; the same value again, Esc, "abc" and nothing make no step, change nothing and post
//   no Release; E, D, G (P9-R15), I, Tab, F7, F8, F6 and `\` while it is open reach the editor and fire no shortcut;
//   a `\` held
//   from before ends on its let-go in the box; Left and Right while a number is typed move its caret only, no photo step
//   (P9-R7, left_right); Up commits what was typed, then steps from it; Undo with the box open first
//   commits it (Undo takes it back, Redo brings it); a WB box opened and left untouched while as shot (Enter, focus
//   out) makes no step and keeps as shot; a value typed, then a press on the History's current row: the press only
//   commits it (one step, the position on it, the value kept: fix round 1), and nothing between that row and the window
//   would take the focus on a real click (the line names a failed part). open (final fix wave F2), after fold_press: a
//   value typed, then the same photo opened again: at once the box is closed and the value is in the settings, on the
//   panel and in the new history's start (no step), then in the new photo's Load frame.
// - developing (P8-R22, Task 13; the info line's sentence and shown() read at each frame, on_frame running after the
//   window's own frame handling): a preview of the reopened photo shown before its film render says Developing with no
//   change (dev_preview, else n/a). exposure_ev dragged: each of its Drag frames (at least one) is busy with the change
//   step_label("exposure_ev", the frame's settings); the Release frame after it is Developed with no change; one Drag
//   frame's shown() is on the line (developing_text). info_still (P8-R27): at each of those Drag frames drawn()'s
//   pieces before the change stand at the x the Release frame before the drag drew them at (0 px), the change last, and
//   at the Release frame after the drag those pieces again. grain_active clicked, then the top bar's Undo twice: the
//   second one's Drag frames name the step it took back, exposure_ev, not the last change, grain_active (dev_undo, n/a
//   without a Drag frame); Redo twice: the second one's name grain_active; a press on the row of the drag's step:
//   exposure_ev; on row 0: busy with no change; on the top row: grain_active (each with at least one Drag frame).
//   dev_open (fix round 1, I1), last of all: the photo opened again and, before any event is handled, an Up key sent to
//   exposure_ev (a change made while the photo decodes; its Drag waits for the film render): the camera preview shown
//   before the film render is busy with no change piece (else n/a; WRONG when the key changed nothing);
// - dbl_value (P8-R21, Task 12): a double-click on exposure_ev's value box, over the number and beside it, is its
//   default as exactly one step; already the default, no step; in an editor already open, the line edit's own; on the
//   track, the default as before (see there; the line names a failed part).
// - dir (P11-R10, P11-R23): dir_couplers_amount dragged is one step named "DIR Couplers x.xx"; then, the "DIR advanced"
//   fold opened by a press on its header, dir_gamma_samelayer_r dragged (one step, the gamma set, "DIR Gamma R x.xx")
//   and dir_inhibition_interlayer dragged (one step); then the film combo's Down key (the next film, one step): the
//   gamma unset again (the new film's preset on its row), the amount and the inhibition kept. Undo and Redo through
//   those four steps put the settings and the panel (shows(), each row) to each step's settings; the fold is closed
//   again after (the line names a failed part).
// - print_dir (P16b-R23, task 4c): print_exposure's track runs right = brighter. A drag of its thumb to the right lowers the value,
//   makes exactly one step named print_exposure and a brighter canvas (its mean), Undo gives the exact value back and the canvas
//   its mean; its Up key lowers the value (one step, brighter), Down the other way; a drag of exposure_ev to the right still
//   raises it. Every step is undone at the end (the line names a failed part). No slider takes the wheel or Left / Right.
// - held_step (P9-R7, P9-R23, last): in a two-photo source (the photo and a text file beside the exe), Left / Right's
//   action with exposure_ev's thumb pressed and moved opens the other photo at once: the press is over, the drag went
//   into the settings before the new photo took them (Carry Settings on), and its let-go there changes nothing (plan 9
//   task 8; gui_edits checks that the drag is the photo before's newest step).
// A RealMouseGuard drops the real cursor's mouse events on the window (P8-R13); ignored counts them (not a check).
// release_ms: median Undo trigger -> its Release frame presented. Exit 0 when every check passes, 2 when the photo
// cannot be loaded, else 1 (a check that timed out is WRONG).
int selftest_undo(const Options& o) {
    const auto deadline = Clock::now() + std::chrono::seconds(60);
    std::vector<FrameTimes> shown;   // the current photo's Load / Drag / Release frames as presented (queued calls)
    struct Said {                    // P8-R22: the info line at each of the current photo's frames but View
        FrameTimes f;
        InfoSentence s;
        std::wstring text;                           // shown()
        std::vector<InfoLine::DrawnPiece> drawn;     // drawn() (P8-R27, info_still)
    };
    std::vector<Said> said;
    std::wstring error;
    Clock::time_point last_view{};   // the newest presented View frame's job time (P9-R15, F8)
    MainWindow w(/*activate=*/false);
    start_on_film(w);   // this test relies on carrying; its DIR and film steps need a film (film None opens the app now)
    if (!w.start_rendering(o.validate)) {
        print_line("selftest-undo: " + narrow(w.status()), o.report);
        w.close();
        return 1;
    }
    RealMouseGuard guard(&w);
    w.show();
    cover_work_area(w);
    w.on_frame = [&](const FrameTimes& f) {   // after show_state: the sentence this frame left
        if (f.kind == JobKind::View) last_view = std::max(last_view, f.event);
        if (f.generation != w.generation() || f.kind == JobKind::View) return;
        said.push_back({f, w.info_line()->sentence(), w.info_line()->shown(), w.info_line()->drawn()});
        if (f.kind != JobKind::Preview) shown.push_back(f);
    };
    w.on_load_error = [&](const std::wstring& text) { error = text; };
    const auto loaded = [&] {
        return std::any_of(shown.begin(), shown.end(), [&](const FrameTimes& f) {
            return f.kind == JobKind::Load && f.generation == w.generation();
        });
    };
    Panel& panel = w.adjustments();
    const History& h = w.history();
    const bool ready = pump_until([&] { return w.renderer()->ready(); }, deadline);
    w.open_photo(o.photo);
    if (!ready || !pump_until([&] { return (loaded() && panel.photo()) || !error.empty(); }, deadline)) {
        print_line(!error.empty() ? "selftest-undo: load error: " + narrow(error)
                                  : "selftest-undo: timeout before the film render: " + narrow(w.status()),
                   o.report);
        w.close();
        return error.empty() ? 1 : 2;
    }
    // The index in `shown` of the first Release frame whose job was posted at or after t, waited for.
    const auto release_after = [&](Clock::time_point t) -> std::optional<size_t> {
        const auto find = [&]() -> std::optional<size_t> {
            for (size_t i = 0; i < shown.size(); ++i)
                if (shown[i].kind == JobKind::Release && shown[i].event >= t) return i;
            return std::nullopt;
        };
        pump_until([&] { return find().has_value(); }, deadline);
        return find();
    };
    const auto thumb = [](SliderRow* r) { return r->point_at(r->track_t(r->value())); };   // P16b-R23: as drawn
    const auto drag = [&](SliderRow* r) {   // press on the thumb, 15 moves of 0.016 of the track, release
        const double t0 = r->track_t(r->value()), dt = t0 <= 0.5 ? 0.016 : -0.016;
        std::vector<Post> s{{r, mouse(r, QEvent::MouseButtonPress, r->point_at(t0))}};
        for (int i = 1; i <= 15; ++i) s.push_back({r, mouse(r, QEvent::MouseMove, r->point_at(t0 + i * dt)), 8});
        s.push_back({r, mouse(r, QEvent::MouseButtonRelease, r->point_at(t0 + 15 * dt)), 8});
        return s;
    };
    // A button's centre; a switch (P9-R25: a QCheckBox drawn as the Figma's) on the middle of its capsule, which
    // starts at its left (scan_film's words follow it; grain_active's is the Grain header's, no words).
    const auto click = [](QWidget* b) {
        const QPointF p = qobject_cast<QCheckBox*>(b) ? QPointF(theme::kSwitchWidth / 2, b->height() / 2.0)
                                                      : QRectF(b->rect()).center();
        return std::vector<Post>{{b, mouse(b, QEvent::MouseButtonPress, p)},
                                 {b, mouse(b, QEvent::MouseButtonRelease, p), 8}};
    };

    std::vector<RenderSettings> S{panel.settings()};
    bool steps_ok = true;
    const auto step = [&](const std::vector<Post>& script) {   // one step: the position goes up by exactly one
        const size_t before = h.position();
        steps_ok = drive(script, deadline) && h.position() == before + 1 && steps_ok;
        S.push_back(panel.settings());
    };
    SliderRow* exposure = panel.slider("exposure_ev");
    SliderRow* kelvin = panel.slider("wb_temperature_k");
    SliderRow* print = panel.slider("print_exposure");
    std::vector<QWidget*> wb;   // the WB chips, in WbPreset order
    for (QToolButton* b : panel.control_widget("wb_preset")->findChildren<QToolButton*>(Qt::FindDirectChildrenOnly))
        if (dynamic_cast<Chip*>(b)) wb.push_back(b);
    if (wb.size() != 3) wb.resize(3, panel.control_widget("wb_preset"));   // steps_ok then fails at step 6, not here
    step(drag(exposure));                                                                            // 1
    const Control& kc = kelvin->control();
    double k3 = kelvin->value();
    for (int i = 0; i < 3; ++i) k3 = slider_value(kc, slider_t(kc, k3 + kc.step));   // as SliderRow's Up key
    step({{kelvin, key(Qt::Key_Up)}, {kelvin, key(Qt::Key_Up), 100}, {kelvin, key(Qt::Key_Up), 100}});   // 2
    const bool keys_moved = kelvin->value() == k3;
    step({{kelvin, key(Qt::Key_Up), 600}});                                                          // 3
    const bool merged = keys_moved && h.position() == 3;
    step(click(panel.control_widget("grain_active")));                                               // 4
    step({{panel.control_widget("film"), key(Qt::Key_Down)}});                                       // 5
    step(click(wb[1]));                                                                              // 6: Daylight
    step(drag(print));                                                                               // 7
    const QPointF p8 = thumb(print);                                                                 // 8
    step({{print, mouse(print, QEvent::MouseButtonPress, p8)},
          {print, mouse(print, QEvent::MouseButtonRelease, p8), 8},
          {print, mouse(print, QEvent::MouseButtonDblClick, p8), 8},
          {print, mouse(print, QEvent::MouseButtonRelease, p8), 8}});
    steps_ok = steps_ok && print->value() == print->control().def;   // the double-click reached the default
    step(click(panel.control_widget("scan_film")));                                                  // 9
    const size_t made = h.steps();
    steps_ok = steps_ok && made == 9 && h.position() == 9;

    // Undo / Redo to position k: the panel at once, then the Release frame made after the trigger.
    std::vector<double> release_ms;
    const auto go = [&](Act a, size_t k) {
        const auto t = Clock::now();
        w.action(a)->trigger();
        const bool panel_ok = h.position() == k && panel.settings() == S[k] && panel.shows(S[k]);
        const std::optional<size_t> f = release_after(t);
        if (f && a == Act::Undo) release_ms.push_back(ms_of(shown[*f].presented - t));
        return panel_ok && f && shown[*f].settings == S[k];
    };
    bool undo_ok = steps_ok;
    for (size_t k = 9; k-- > 0;) undo_ok = go(Act::Undo, k) && undo_ok;
    undo_ok = undo_ok && w.settings() == S[0] && panel.settings() == S[0] && !w.action(Act::Undo)->isEnabled() &&
              w.action(Act::Redo)->isEnabled();
    bool redo_ok = steps_ok;
    for (size_t k = 1; k <= 9; ++k) redo_ok = go(Act::Redo, k) && redo_ok;
    redo_ok = redo_ok && w.settings() == S[9] && !w.action(Act::Redo)->isEnabled() && w.action(Act::Undo)->isEnabled();

    Clock::time_point t_last;
    for (int i = 0; i < 5; ++i) {
        t_last = Clock::now();
        w.action(Act::Undo)->trigger();
    }
    const std::optional<size_t> last = release_after(t_last);
    settle(400);
    const bool burst_ok = steps_ok && last && shown[*last].settings == S[4] && shown.size() == *last + 1 &&
                          h.position() == 4 && panel.settings() == S[4];

    const QPointF p_held = thumb(exposure);
    const double v_held = exposure->value();
    bool held_ok = drive({{exposure, mouse(exposure, QEvent::MouseButtonPress, p_held)}, {exposure, key(Qt::Key_Up), 8}},
                         deadline) &&
                   panel.dragging() && exposure->value() == v_held && h.position() == 4 && panel.settings() == S[4];
    held_ok = drive({{exposure, mouse(exposure, QEvent::MouseButtonRelease, p_held)}}, deadline) && held_ok &&
              !panel.dragging() && h.position() == 4 && h.steps() == 9;
    const auto press_move = [&] {   // a press on exposure_ev's thumb and a move of 0.05 of the track, not let go
        const double t_ev = slider_t(exposure->control(), exposure->value());
        const QPointF p_moved = exposure->point_at(t_ev + (t_ev <= 0.5 ? 0.05 : -0.05));
        return drive({{exposure, mouse(exposure, QEvent::MouseButtonPress, thumb(exposure))},
                      {exposure, mouse(exposure, QEvent::MouseMove, p_moved), 8}},
                     deadline) &&
               panel.dragging();
    };
    held_ok = press_move() && held_ok && panel.settings() != S[4];
    const RenderSettings dragged = panel.settings();
    w.action(Act::Loupe)->trigger();   // hides the right panel with the slider still pressed
    held_ok = held_ok && !panel.dragging() && h.position() == 5 && h.steps() == 5 && h.current() == dragged &&
              w.settings() == dragged;
    w.action(Act::Develop)->trigger();

    bool stale_ok = press_move() && panel.settings() != dragged;
    const RenderSettings dragged2 = panel.settings();
    w.action(Act::Undo)->trigger();
    stale_ok = stale_ok && !panel.dragging() && h.steps() == 6 && h.position() == 5 && panel.settings() == dragged &&
               w.settings() == dragged;
    w.action(Act::Redo)->trigger();
    stale_ok = stale_ok && h.position() == 6 && panel.settings() == dragged2 && w.settings() == dragged2;

    bool reopen_ok =
        drive({{kelvin, mouse(kelvin, QEvent::MouseButtonPress, thumb(kelvin))}}, deadline) && panel.dragging();
    const RenderSettings before = panel.settings();
    w.open_photo(o.photo);
    reopen_ok = reopen_ok && !panel.dragging();
    reopen_ok = pump_until(loaded, deadline) && reopen_ok;
    const auto load = std::find_if(shown.begin(), shown.end(), [&](const FrameTimes& f) {
        return f.kind == JobKind::Load && f.generation == w.generation();
    });
    reopen_ok = reopen_ok && load != shown.end() && load->settings == before && !w.action(Act::Undo)->isEnabled() &&
                !w.action(Act::Redo)->isEnabled() && panel.settings() == before && w.settings() == before;
    // developing (P8-R22): the reopen's preview, when one came before the film render, names no change (the press the
    // open ended named wb_temperature_k).
    // The first frame of `k` of the current photo in `said`.
    const auto first_said = [&](JobKind k) {
        return std::find_if(said.begin(), said.end(),
                            [&](const Said& x) { return x.f.kind == k && x.f.generation == w.generation(); });
    };
    // "ok" when the current photo's camera preview, shown before its film render, said Developing with no change;
    // "n/a" when none was shown first.
    const auto preview_unnamed = [&]() -> std::string {
        const auto pre = first_said(JobKind::Preview);
        if (pre == said.end() || !(pre < first_said(JobKind::Load))) return "n/a";
        return pre->s.busy && pre->s.change.empty() ? "ok" : "WRONG";
    };
    const std::string dev_preview = preview_unnamed();
    std::string developing_bad, dev_undo = "n/a", developing_text;
    bool info_still = false;

    // carry (P8-R35, owner feedback 13-1): see the header comment.
    bool carry_ok = w.carry_settings() && w.action(Act::CarrySettings)->isChecked();
    {
        const auto set_exposure = [&](double ev) {   // as the panel reports a change: one step
            RenderSettings s = w.settings();
            s.exposure_ev = ev;
            w.settings_changed(s, Change{"exposure_ev"});
            panel.set_settings(w.settings());
        };
        const auto reopen = [&]() -> std::optional<RenderSettings> {   // the reopened photo's Load frame's settings
            w.open_photo(o.photo);
            if (!pump_until(loaded, deadline)) return std::nullopt;
            return std::find_if(shown.begin(), shown.end(), [&](const FrameTimes& f) {
                       return f.kind == JobKind::Load && f.generation == w.generation();
                   })->settings;
        };
        set_exposure(0.30);
        std::optional<RenderSettings> load_s = reopen();
        carry_ok = carry_ok && load_s && load_s->exposure_ev == 0.30 && w.settings().exposure_ev == 0.30;
        // A film chosen, so the info line names another film than the defaults' (pre-flight 3 F53).
        carry_ok = drive({{panel.control_widget("film"), key(Qt::Key_Down)}}, deadline) && carry_ok &&
                   w.info_line()->sentence().film != L"Portra 400";
        const size_t steps = h.steps(), position = h.position();
        w.action(Act::CarrySettings)->trigger();   // off: no step
        carry_ok = carry_ok && steps == 1 && !w.carry_settings() && !w.action(Act::CarrySettings)->isChecked() &&
                   h.steps() == steps && h.position() == position;
        // P9-R10 (plan 9 task 8): an unedited photo opened with Carry Settings off starts from the defaults with its
        // own grain seed
        RenderSettings def = app_default_settings();
        def.grain_seed = grain_seed_of(photo_ref(o.photo));
        def.marks.leak.seed = leak_seed_of(photo_ref(o.photo));
        const auto automatic = [](RenderSettings s) {   // plan 25c (P25c-R9): the History's start of a photo with no record is automatic
            s.auto_exposure = true;
            return s;
        };
        // wb_temperature_k pressed and moved, not let go: the open ends that drag first, for the photo before (plan 9
        // F3); every frame of the new photo must hold the defaults.
        carry_ok = pump_until([&] { return panel.photo().has_value(); }, deadline) && carry_ok;
        const double t_k = slider_t(kelvin->control(), kelvin->value());
        carry_ok = drive({{kelvin, mouse(kelvin, QEvent::MouseButtonPress, thumb(kelvin))},
                          {kelvin, mouse(kelvin, QEvent::MouseMove, kelvin->point_at(t_k + (t_k <= 0.5 ? 0.05 : -0.05))),
                           8}},
                         deadline) &&
                   panel.dragging() && w.settings().wb_custom && carry_ok;
        w.open_photo(o.photo);
        const InfoSentence said_open = w.info_line()->sentence();
        carry_ok = carry_ok && !panel.dragging() && w.settings() == def && panel.settings() == def &&
                   exposure->value() == 0 &&
                   h.position() == 0 && h.steps() == 0 && h.start() == automatic(def) && said_open.film == tr(Str::InfoNoFilm) &&
                   said_open.paper.empty();   // the defaults: film None (P-N1)
        carry_ok = pump_until(loaded, deadline) && carry_ok;
        settle(400);   // a Release posted at the open (kReleaseDelay) would have been presented by now
        carry_ok = carry_ok && std::all_of(shown.begin(), shown.end(), [&](const FrameTimes& f) {
                       return f.generation != w.generation() || f.settings == def;
                   });
        set_exposure(-0.40);
        {   // the defaults are film None; the phases below are on a film, which carry keeps (one more step, before the carry)
            RenderSettings s = w.settings();
            s.film = "kodak_portra_400";
            w.settings_changed(s, Change{"film"});
            panel.set_settings(w.settings());
        }
        w.action(Act::CarrySettings)->trigger();   // on again: the next photo keeps the change
        load_s = reopen();
        carry_ok = carry_ok && w.carry_settings() && w.action(Act::CarrySettings)->isChecked() && load_s &&
                   load_s->exposure_ev == -0.40 && w.settings().exposure_ev == -0.40 &&
                   panel.settings() == w.settings();
    }

    std::string history_bad;
    {
        const auto fail = [&](const char* part, bool good) {
            if (!good) history_bad += std::string(history_bad.empty() ? "" : ",") + part;
        };
        HistoryList* list = w.history_list();
        const auto bar_button = [&](Act a) -> QWidget* {   // the top bar's button showing that action
            for (QToolButton* b : w.top_bar()->findChildren<QToolButton*>(Qt::FindDirectChildrenOnly))
                if (b->defaultAction() == w.action(a)) return b;
            return w.top_bar();   // a press on the bar does nothing: the parts that check its effect then fail
        };
        const auto row = [&](size_t k) {   // a press and release on row k's centre
            const QPointF p = list->row_centre(k);
            return std::vector<Post>{{list, mouse(list, QEvent::MouseButtonPress, p)},
                                     {list, mouse(list, QEvent::MouseButtonRelease, p), 8}};
        };
        const auto at = [&](size_t k, const RenderSettings& s) {   // position k with s, on the panel and the list
            return h.position() == k && list->current() == k && w.settings() == s && panel.settings() == s &&
                   panel.shows(s);
        };
        std::vector<RenderSettings> H{panel.settings()};
        RenderSettings H_drag;   // the drag after the jump: the redo step jump_keys must keep
        bool made3 = h.steps() == 0 && list->rows() == 1;
        for (const std::vector<Post>& script : {drag(exposure), click(panel.control_widget("grain_active")),
                                                std::vector<Post>{{panel.control_widget("film"), key(Qt::Key_Down)}}}) {
            made3 = drive(script, deadline) && h.position() == H.size() && made3;
            H.push_back(panel.settings());
        }
        bool rows_ok = made3 && list->rows() == 4 && list->current() == 3 && list->text(0) == tr(Str::HistoryStart);
        for (size_t k = 1; rows_ok && k <= 3; ++k)
            rows_ok = list->text(k) == step_label(h.step(k - 1).control, H[k], panel.photo().value_or(Vec2{}),
                                                  panel.profiles());
        fail("rows", rows_ok);
        drive(click(bar_button(Act::Undo)), deadline);
        const bool undo_button = at(2, H[2]);
        drive(click(bar_button(Act::Redo)), deadline);
        fail("buttons", undo_button && at(3, H[3]));
        auto t = Clock::now();
        drive(row(1), deadline);
        const std::optional<size_t> f = release_after(t);
        fail("jump", at(1, H[1]) && f && shown[*f].settings == H[1] && h.steps() == 3 && list->rows() == 4);
        w.action(Act::Undo)->trigger();
        const bool undone = at(0, H[0]);
        w.action(Act::Redo)->trigger();
        const bool redone = at(1, H[1]);
        drive(drag(exposure), deadline);
        H_drag = panel.settings();
        fail("after_jump", undone && redone && h.steps() == 2 && h.position() == 2 && list->rows() == 3 &&
                               list->current() == 2 && h.current() == panel.settings());
        drive({{exposure, mouse(exposure, QEvent::MouseButtonPress, thumb(exposure))}}, deadline);
        const bool pressed = panel.dragging();
        drive(row(0), deadline);
        fail("stale", pressed && !panel.dragging() && at(0, H[0]) && h.steps() == 2);
        // press_down (final fix wave F1): the same with the left button reading down while the row's press is
        // delivered, as Qt holds it for a real press (QGuiApplicationPrivate::processMouseEvent sets it before the
        // delivery; posted events never touch it). Private API, here only: no public route sets it. The thumb press
        // ends as its let-go would (no move: no step) and the jump to the top row happens; then row 0 again.
        drive({{exposure, mouse(exposure, QEvent::MouseButtonPress, thumb(exposure))}}, deadline);
        const bool held = panel.dragging();
        const QPointF top = list->row_centre(2);
        const Qt::MouseButtons real = QGuiApplicationPrivate::mouse_buttons;
        QGuiApplicationPrivate::mouse_buttons = Qt::LeftButton;
        const bool reads_down = QGuiApplication::mouseButtons() & Qt::LeftButton;
        drive({{list, mouse(list, QEvent::MouseButtonPress, top)}}, deadline);
        QGuiApplicationPrivate::mouse_buttons = real;
        drive({{list, mouse(list, QEvent::MouseButtonRelease, top)}}, deadline);
        fail("press_down", held && reads_down && !panel.dragging() && at(2, H_drag) && h.steps() == 2);
        drive(row(0), deadline);
        w.action(Act::Redo)->trigger();   // position 1: a redo row above it
        exposure->setFocus(Qt::MouseFocusReason);
        const bool focused = w.focusWidget() == exposure;
        drive(row(0), deadline);
        for (const int k : {int(Qt::Key_Up), int(Qt::Key_PageDown)})
            if (QWidget* f = w.focusWidget()) {
                QKeyEvent down(QEvent::KeyPress, k, Qt::NoModifier), up(QEvent::KeyRelease, k, Qt::NoModifier);
                QCoreApplication::sendEvent(f, &down);
                QCoreApplication::sendEvent(f, &up);
            }
        fail("jump_keys", focused && at(0, H[0]) && h.steps() == 2 && h.can_redo() && h.step(1).settings == H_drag);
        const auto press = [](QWidget* to, QPointF p) {
            for (const QEvent::Type type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
                const std::unique_ptr<QMouseEvent> e(mouse(to, type, p));
                QCoreApplication::sendEvent(to, e.get());
            }
        };
        // P9-R15 (F8): the switch's Library half is the last Library view (here Grid: G's action, then D's), the canvas
        // hidden; its Develop half shows the canvas again with a View frame; E's action is Loupe
        w.set_mode(Mode::Grid);
        w.action(Act::Develop)->trigger();
        press(w.mode_switch(), w.mode_switch()->cell(0).center());
        fail("f8_grid", w.mode() == Mode::Grid && w.canvas()->isHidden());
        const Clock::time_point t_develop = Clock::now();
        press(w.mode_switch(), w.mode_switch()->cell(1).center());
        fail("f8_develop", w.mode() == Mode::Develop && w.canvas()->isVisible() &&
                               pump_until([&] { return last_view >= t_develop; }, Clock::now() + std::chrono::seconds(5)));
        w.action(Act::Loupe)->trigger();
        fail("f8_loupe", w.mode() == Mode::Loupe);
        w.action(Act::Develop)->trigger();
        bool took = w.mode() == Mode::Develop;
        for (const Act a : {Act::LeftPanel, Act::RightPanel}) {
            QWidget* b = bar_button(a);
            QWidget* card = a == Act::LeftPanel ? w.left_panel() : w.right_panel();
            press(b, QRectF(b->rect()).center());
            took = took && card->isHidden();
            press(b, QRectF(b->rect()).center());
            took = took && card->isVisible();
        }
        // P8-R15: the scopes card's two scopes, three waveform modes and its fold (twice) are no steps either.
        ScopeCard* scopes = w.scope_card();
        const size_t steps = h.steps(), position = h.position();
        press(scopes->scope_switch(), scopes->scope_switch()->cell(1).center());
        took = took && scopes->scope() == ScopeKind::Waveform;
        for (int i = 0; i < 3; ++i) {
            press(scopes->wave_switch(), scopes->wave_switch()->cell(i).center());
            took = took && scopes->wave_mode() == WaveMode(i);
        }
        press(scopes->scale_switch(), scopes->scale_switch()->cell(1).center());   // P8-R23
        took = took && scopes->wave_scale() == WaveScale::Percent;
        press(scopes->scale_switch(), scopes->scale_switch()->cell(0).center());
        took = took && scopes->wave_scale() == WaveScale::TenBit;
        press(scopes->scope_switch(), scopes->scope_switch()->cell(0).center());
        took = took && scopes->scope() == ScopeKind::Histogram;
        const QPointF chevron(scopes->head_rect().left() + theme::kScopeChevron / 2.0,
                              scopes->head_rect().center().y());
        press(scopes, chevron);
        took = took && scopes->folded();
        press(scopes, chevron);
        took = took && !scopes->folded() && h.steps() == steps && h.position() == position;
        // P8-R17: Settings › Theme, both ways, is no step either.
        w.action(Act::ThemeLightGray)->trigger();
        took = took && style::current_theme() == theme::ThemeName::LightGray;
        w.action(Act::ThemeDarkGray)->trigger();
        took = took && style::current_theme() == theme::ThemeName::DarkGray && h.steps() == steps &&
               h.position() == position;
        // P8-R28: View › 300%, then 100% and Fit, are no steps either. Final fix 2 (M2, zoom_save), with a scratch
        // app.json beside the exe (under build\, never the user's): 300% writes it (a new click zoom); removed, 300%
        // again (the same level) writes nothing; 100% writes it again.
        const std::filesystem::path scratch =
            std::filesystem::path(QCoreApplication::applicationDirPath().toStdWString()) / L"selftest-undo-app.json";
        std::error_code gone;
        std::filesystem::remove(scratch, gone);
        w.config_path = scratch;
        w.action(Act::Zoom300)->trigger();
        took = took && w.view().one_to_one && w.view().zoom == 3 && w.click_zoom() == 3;
        bool zoom_saved = std::filesystem::exists(scratch);
        std::filesystem::remove(scratch, gone);
        w.action(Act::Zoom300)->trigger();
        zoom_saved = zoom_saved && !std::filesystem::exists(scratch);
        w.action(Act::ActualSize)->trigger();
        took = took && w.view().one_to_one && w.view().zoom == 1 && w.click_zoom() == 1;
        zoom_saved = zoom_saved && std::filesystem::exists(scratch);
        w.config_path.clear();
        std::filesystem::remove(scratch, gone);
        fail("zoom_save", zoom_saved);
        w.action(Act::Fit)->trigger();
        took = took && !w.view().one_to_one && h.steps() == steps && h.position() == position;
        // P8-R29: I three times (Info 1, Info 2, off again) is no step either.
        for (const InfoOverlay want : {InfoOverlay::Info1, InfoOverlay::Info2, InfoOverlay::Off}) {
            w.action(Act::InfoOverlay)->trigger();
            took = took && w.info_overlay() == want;
        }
        took = took && h.steps() == steps && h.position() == position;
        // P8-R30 (pre-flight 3 F51): a drag on each grip, the right card's left edge 60 left and the scopes card's
        // bottom edge 40 down, is no step either; then both sizes as before for the parts after.
        const auto pull = [](QWidget* grip, QPointF by) {
            const QPointF from = QRectF(grip->rect()).center();
            for (const auto& [type, p] : {std::pair{QEvent::MouseButtonPress, from}, std::pair{QEvent::MouseMove, from + by},
                                          std::pair{QEvent::MouseButtonRelease, from + by}}) {
                const std::unique_ptr<QMouseEvent> e(mouse(grip, type, p));
                QCoreApplication::sendEvent(grip, e.get());
            }
        };
        pull(w.right_grip(), {-60, 0});
        pull(scopes->grip(), {0, 40});
        took = took && w.right_width() == theme::kRightPanelWidth + 60 &&
               scopes->plot_height() == theme::kScopePlot + 40 && h.steps() == steps && h.position() == position;
        w.set_right_width(theme::kRightPanelWidth);
        scopes->set_plot_height(theme::kScopePlot);
        fail("not_steps", took && h.steps() == 2 && at(0, H[0]) && w.mode() == Mode::Develop &&
                              w.left_panel()->isVisible() && w.right_panel()->isVisible());
        const auto t_redo = Clock::now();
        for (int i = 0; i < 2; ++i) w.action(Act::Redo)->trigger();   // typed starts at the newest step

        // developing (P8-R22): each action from t on, its Drag frames posted before `until` and the Release frame
        // after them waited for. A failed part is named on the line.
        const auto dev_fail = [&](const char* part, bool good) {
            if (!good) developing_bad += std::string(developing_bad.empty() ? "" : ",") + part;
        };
        const auto release_said = [&](Clock::time_point t) -> std::optional<Said> {
            release_after(t);
            for (const Said& x : said)
                if (x.f.kind == JobKind::Release && x.f.generation == w.generation() && x.f.event >= t) return x;
            return std::nullopt;
        };
        // The Drag frames posted in [from, until): each busy with the change `control` names (none for ""); how many.
        const auto drags = [&](Clock::time_point from, Clock::time_point until, std::string_view control, bool& all) {
            size_t n = 0;
            for (const Said& x : said)
                if (x.f.kind == JobKind::Drag && x.f.generation == w.generation() && x.f.event >= from &&
                    x.f.event < until) {
                    ++n;
                    const std::wstring want =
                        control.empty() ? std::wstring()
                                        : step_label(control, x.f.settings, panel.photo().value_or(Vec2{}),
                                                     panel.profiles());
                    all = all && x.s.busy && x.s.change == want;
                    if (control == "exposure_ev" && developing_text.empty()) developing_text = narrow(x.text);
                }
            return n;
        };
        // Runs f, waits for the Release frame after it, then judges the Drag frames it posted; their count.
        const auto named = [&](const auto& f, std::string_view control, bool& all) {
            const auto t = Clock::now();
            f();
            const auto until = Clock::now();
            release_said(t);
            return drags(t, until, control, all);
        };
        const std::optional<Said> resting = release_said(t_redo);   // the Release frame before the drag
        bool drag_ok = true;
        const auto t_drag = Clock::now();
        dev_fail("drag", named([&] { drive(drag(exposure), deadline); }, "exposure_ev", drag_ok) > 0 && drag_ok);
        const std::optional<Said> released = release_said(t_drag);
        dev_fail("release", released && !released->s.busy && released->s.change.empty() &&
                                released->s.state == tr(Str::InfoDeveloped));
        // info_still (P8-R27, owner feedback 13-10): at each of the drag's Drag frames the pieces before the change
        // (exposure, state, film, paper) stand where that Release frame drew them (0 logical px), the change last; at
        // the Release frame after the drag, the same pieces in the same places again.
        const auto still = [&](const Said& x, bool change) {
            const std::vector<InfoLine::DrawnPiece>& r = resting->drawn;
            bool same = !r.empty() && x.drawn.size() == r.size() + (change ? 1 : 0);
            for (size_t i = 0; same && i < r.size(); ++i) same = x.drawn[i].x == r[i].x;
            return same && (!change || x.drawn.back().text == x.s.change);
        };
        size_t still_frames = 0;
        info_still = resting && released && still(*released, false);
        for (const Said& x : said)
            if (info_still && x.f.kind == JobKind::Drag && x.f.generation == w.generation() && x.f.event >= t_drag &&
                x.f.event <= released->f.event) {
                ++still_frames;
                info_still = still(x, true);
            }
        info_still = info_still && still_frames > 0;
        const size_t newest = h.steps();   // the drag's step is the newest: its row is `newest`
        bool unused = true;   // the steps between the judged ones are not judged
        named([&] { drive(click(panel.control_widget("grain_active")), deadline); }, "grain_active", unused);
        named([&] { drive(click(bar_button(Act::Undo)), deadline); }, "grain_active", unused);
        bool undo_named = true;
        const size_t undo_n = named([&] { drive(click(bar_button(Act::Undo)), deadline); }, "exposure_ev", undo_named);
        dev_undo = undo_n == 0 ? "n/a" : undo_named ? "ok" : "WRONG";
        named([&] { w.action(Act::Redo)->trigger(); }, "exposure_ev", unused);
        bool redo_named = true;
        dev_fail("redo", named([&] { w.action(Act::Redo)->trigger(); }, "grain_active", redo_named) > 0 && redo_named);
        bool jump_named = true;
        dev_fail("jump", named([&] { drive(row(newest), deadline); }, "exposure_ev", jump_named) > 0 && jump_named &&
                             h.position() == newest);
        bool opened_named = true;
        dev_fail("jump0", named([&] { drive(row(0), deadline); }, "", opened_named) > 0 && opened_named &&
                              h.position() == 0);
        bool top_named = true;
        dev_fail("jump_top", named([&] { drive(row(newest + 1), deadline); }, "grain_active", top_named) > 0 &&
                                 top_named && h.position() == newest + 1 && h.steps() == newest + 1);
        if (dev_undo == "WRONG") dev_fail("undo", false);
        if (dev_preview == "WRONG") dev_fail("preview", false);
    }

    // typed (P8-R6, spec 6-32): exposure_ev's value box, Lightroom's way, on the reopened photo in Develop. The box opens
    // on a press and release at its middle; what is "typed" replaces the selection (QLineEdit::insert). The expected
    // values come from c.min, c.max and c.step alone. A failed part is named on the line.
    std::string typed_bad;
    {
        const Control& c = exposure->control();
        const auto snap = [&](double x) {
            return c.min + std::round((std::clamp(x, c.min, c.max) - c.min) / c.step) * c.step;
        };
        const auto same = [](double a, double b) { return std::abs(a - b) < 1e-9; };
        const auto num = [](double x) { return QString::number(x, 'f', 6); };
        const auto fail = [&](const char* part, bool good) {
            if (!good) typed_bad += std::string(typed_bad.empty() ? "" : ",") + part;
        };
        const auto open_box = [&](SliderRow* row = nullptr) {
            row = row ? row : exposure;
            const QPointF p = row->value_rect().center();
            for (const QEvent::Type t : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
                const std::unique_ptr<QMouseEvent> e(mouse(row, t, p));
                QCoreApplication::sendEvent(row, e.get());
            }
            return row->editor();
        };
        const auto type_in = [&](const QString& s) {
            if (QLineEdit* ed = exposure->editor()) ed->insert(s);
        };
        // A press and a release, to the row's editor.
        const auto press_key = [&](int k, const QString& text = QString(), SliderRow* row = nullptr) {
            QLineEdit* ed = (row ? row : exposure)->editor();
            if (!ed) return;
            QKeyEvent down(QEvent::KeyPress, k, Qt::NoModifier, text), up(QEvent::KeyRelease, k, Qt::NoModifier, text);
            QCoreApplication::sendEvent(ed, &down);
            QCoreApplication::sendEvent(ed, &up);   // a closed editor is only deleted later: still there
        };
        // Each part starts where the one before left off and is judged on its own: its step count, its settings, and
        // for "nothing happens" no Release job posted from its start (one runs kReleaseDelay after its post, so 400 ms
        // shows it): a call with an unchanged value would post one although History records no step.
        const auto quiet_since = [&](Clock::time_point t) {
            settle(400);
            return std::none_of(shown.begin(), shown.end(),
                                [&](const FrameTimes& f) { return f.kind == JobKind::Release && f.event >= t; });
        };

        QLineEdit* ed = open_box();
        fail("open", ed && !ed->text().isEmpty() && ed->selectedText() == ed->text());
        // Enter: c.min + 3.4 steps lands on c.min + 3 steps, everywhere, as one step of exposure_ev.
        const double x1 = c.min + 3.4 * c.step, want1 = snap(x1);
        fail("start", !same(exposure->value(), want1));   // else the commit below would change nothing
        size_t n = h.steps();
        type_in(num(x1));
        auto t = Clock::now();
        press_key(Qt::Key_Return);
        const std::optional<size_t> f1 = release_after(t);
        fail("enter", !exposure->editor() && same(exposure->value(), want1) &&
                          same(panel.settings().exposure_ev, want1) && same(w.settings().exposure_ev, want1) && f1 &&
                          same(shown[*f1].settings.exposure_ev, want1) && h.steps() == n + 1 &&
                          h.step(n).control == "exposure_ev");
        // The same value again: no call, no step.
        n = h.steps();
        t = Clock::now();
        open_box();
        type_in(num(x1));
        press_key(Qt::Key_Return);
        fail("same", !exposure->editor() && same(exposure->value(), want1) && h.steps() == n && quiet_since(t));
        // Focus out commits as Enter does.
        const double x2 = c.min + 7.2 * c.step, want2 = snap(x2);
        n = h.steps();
        open_box();
        type_in(num(x2));
        if (QLineEdit* e = exposure->editor()) {
            QFocusEvent out(QEvent::FocusOut);
            QCoreApplication::sendEvent(e, &out);
        }
        fail("focus_out", !exposure->editor() && same(exposure->value(), want2) &&
                              same(panel.settings().exposure_ev, want2) && h.steps() == n + 1);
        // Esc: closed, nothing changed.
        RenderSettings s = panel.settings();
        double v = exposure->value();
        n = h.steps();
        t = Clock::now();
        open_box();
        type_in(num(c.min + 11 * c.step));
        press_key(Qt::Key_Escape);
        fail("esc", !exposure->editor() && exposure->value() == v && panel.settings() == s && w.settings() == s &&
                        h.steps() == n && quiet_since(t));
        // Out of range: held at the ends, a step each.
        n = h.steps();
        open_box();
        type_in(num(c.max + 100));
        press_key(Qt::Key_Return);
        const bool high = same(exposure->value(), snap(c.max + 100)) && same(exposure->value(), c.max) &&
                          same(panel.settings().exposure_ev, c.max) && h.steps() == n + 1;
        open_box();
        type_in(num(c.min - 100));
        press_key(Qt::Key_Return);
        fail("range", high && !exposure->editor() && same(exposure->value(), c.min) &&
                          same(panel.settings().exposure_ev, c.min) && h.steps() == n + 2);
        // Not a number ("abc", nothing): refused, the value shown again.
        s = panel.settings();
        v = exposure->value();
        n = h.steps();
        t = Clock::now();
        bool junk_ok = true;
        for (const QString& junk : {QStringLiteral("abc"), QString()}) {
            open_box();
            type_in(junk);
            press_key(Qt::Key_Return);
            junk_ok = junk_ok && !exposure->editor() && exposure->value() == v && panel.settings() == s &&
                      w.settings() == s && h.steps() == n;
        }
        fail("junk", junk_ok && quiet_since(t));
        // Letter keys (12.4): the app's single-key shortcuts rest while the box is open. Each key first goes as Qt's
        // shortcut map sends it: a ShortcutOverride to the focus widget, and when nobody takes it the action with that
        // key fires (as Qt would). E (Loupe), D (Develop), I (Info Overlay, P8-R29) and Tab (Side Panels) then reach
        // the editor; `\` is not "without film" while held.
        s = panel.settings();
        n = h.steps();
        t = Clock::now();
        ed = open_box();
        size_t fired = 0;   // actions the shortcut path below triggered
        const auto shortcut = [&](int k, const QString& text) {
            QLineEdit* e = exposure->editor();
            if (!e) return;
            QKeyEvent over(QEvent::ShortcutOverride, k, Qt::NoModifier, text);
            over.ignore();
            QCoreApplication::sendEvent(e, &over);
            if (over.isAccepted()) return;
            for (size_t a = 0; a <= size_t(Act::About); ++a)
                if (w.action(Act(a))->shortcuts().contains(QKeySequence(k))) w.action(Act(a))->trigger(), ++fired;
        };
        const InfoOverlay overlay_before = w.info_overlay();
        const ViewMarks marks_before = w.view_marks();
        for (const auto& [k, text] : {std::pair{int(Qt::Key_E), QStringLiteral("e")},
                                      std::pair{int(Qt::Key_D), QStringLiteral("d")},
                                      std::pair{int(Qt::Key_G), QStringLiteral("g")},   // P9-R15 (F7)
                                      std::pair{int(Qt::Key_I), QStringLiteral("i")},
                                      std::pair{int(Qt::Key_O), QStringLiteral("o")},   // plan 11 task 10 (P11-R18)
                                      std::pair{int(Qt::Key_J), QStringLiteral("j")},
                                      std::pair{int(Qt::Key_Y), QStringLiteral("y")}}) {
            shortcut(k, text);
            press_key(k, text);
        }
        shortcut(Qt::Key_Tab, QStringLiteral("\t"));   // not typed: a Tab moves the focus on (Qt), which commits
        shortcut(Qt::Key_F7, QString());   // QLineEdit takes no F-key: only MainWindow's filter keeps F7 / F8 off
        shortcut(Qt::Key_F8, QString());
        shortcut(Qt::Key_F6, QString());   // P9-R14: nor the film strip's
        bool without_film = false;
        if (QLineEdit* e = exposure->editor()) {
            QKeyEvent down(QEvent::KeyPress, Qt::Key_Backslash, Qt::NoModifier, QStringLiteral("\\"));
            QCoreApplication::sendEvent(e, &down);
            without_film = w.view().bypass;
            QKeyEvent up(QEvent::KeyRelease, Qt::Key_Backslash, Qt::NoModifier, QStringLiteral("\\"));
            QCoreApplication::sendEvent(e, &up);
        }
        const bool typed_keys = ed && exposure->editor() == ed && ed->text() == QStringLiteral("edgiojy\\");
        press_key(Qt::Key_Escape);
        fail("keys", typed_keys && !without_film && w.mode() == Mode::Develop && w.right_panel()->isVisible() &&
                         w.info_overlay() == overlay_before && w.view_marks() == marks_before &&
                         w.action(Act::Filmstrip)->isChecked() &&
                         w.left_panel()->isVisible() && !exposure->editor() && panel.settings() == s &&
                         w.settings() == s && h.steps() == n && quiet_since(t));
        // Fix round 1. `\` held before the box opens and let go while typing: the let-go still ends "without film".
        {
            QKeyEvent down(QEvent::KeyPress, Qt::Key_Backslash, Qt::NoModifier, QStringLiteral("\\"));
            QCoreApplication::sendEvent(exposure, &down);
            const bool held_on = w.view().bypass;
            open_box();
            if (QLineEdit* e = exposure->editor()) {
                QKeyEvent up(QEvent::KeyRelease, Qt::Key_Backslash, Qt::NoModifier, QStringLiteral("\\"));
                QCoreApplication::sendEvent(e, &up);
            }
            const bool let_go = !w.view().bypass;
            press_key(Qt::Key_Escape);
            fail("backslash", held_on && let_go && !exposure->editor());
        }
        // P9-R7 (F7): while a number is typed, Left and Right are the box's caret keys: no action fires (PrevPhoto,
        // NextPhoto), the photo, its generation and the settings stay; Esc then leaves no step.
        {
            const uint64_t generation = w.generation();
            const std::filesystem::path photo = w.photo();
            const size_t fired_before = fired;
            s = panel.settings();
            n = h.steps();
            open_box();
            type_in(QStringLiteral("12"));
            QLineEdit* e = exposure->editor();
            const int end = e ? e->cursorPosition() : -1;
            shortcut(Qt::Key_Left, QString());
            press_key(Qt::Key_Left);
            const int left = e && exposure->editor() == e ? e->cursorPosition() : -1;
            shortcut(Qt::Key_Right, QString());
            press_key(Qt::Key_Right);
            const int right = e && exposure->editor() == e ? e->cursorPosition() : -1;
            press_key(Qt::Key_Escape);
            fail("left_right", end == 2 && left == 1 && right == 2 && fired == fired_before &&
                               w.generation() == generation && w.photo() == photo && !exposure->editor() &&
                               panel.settings() == s && h.steps() == n);
        }
        // Up while typing: what was typed is committed first (a step), then the key nudges from it (a step).
        const double x4 = c.min + 20.4 * c.step, want4 = snap(x4) + c.step;
        n = h.steps();
        open_box();
        type_in(num(x4));
        if (QLineEdit* e = exposure->editor()) {
            QKeyEvent up(QEvent::KeyPress, Qt::Key_Up, Qt::NoModifier);
            QCoreApplication::sendEvent(e, &up);
        }
        fail("arrows", !exposure->editor() && same(exposure->value(), want4) &&
                           same(panel.settings().exposure_ev, want4) && h.steps() == n + 2 &&
                           same(h.step(n).settings.exposure_ev, snap(x4)));
        // Undo with the box open (the top bar's button takes no focus): the typed value is committed first, so Undo
        // takes that step back and Redo brings it again.
        const double x5 = c.min + 30.4 * c.step, want5 = snap(x5);
        v = exposure->value();
        n = h.steps();
        open_box();
        type_in(num(x5));
        w.action(Act::Undo)->trigger();
        const bool undone = !exposure->editor() && h.steps() == n + 1 && h.position() == n &&
                            h.step(n).control == "exposure_ev" && same(h.step(n).settings.exposure_ev, want5) &&
                            exposure->value() == v;
        w.action(Act::Redo)->trigger();
        fail("undo_commits", undone && h.position() == n + 1 && same(exposure->value(), want5));
        // A white-balance box opened and left untouched while as shot (its text is the value rounded to the step):
        // Enter and a focus out make no step, keep as shot and post nothing.
        drive(click(wb[0]), deadline);   // As shot
        bool as_shot_ok = !panel.settings().wb_custom;
        n = h.steps();
        t = Clock::now();
        for (const bool enter : {true, false}) {
            QLineEdit* e = open_box(kelvin);
            as_shot_ok = as_shot_ok && e;
            if (enter) {
                press_key(Qt::Key_Return, QString(), kelvin);
            } else if (e) {
                QFocusEvent out(QEvent::FocusOut);
                QCoreApplication::sendEvent(e, &out);
            }
            as_shot_ok = as_shot_ok && !kelvin->editor() && h.steps() == n && !panel.settings().wb_custom &&
                         !w.settings().wb_custom;
        }
        fail("as_shot", as_shot_ok && quiet_since(t));
        // Fix round 1: a value typed, then a press on the History's current row commits it and stays there. Nothing
        // from the list up to the window takes the focus on a click (Qt gives it to the first ClickFocus widget up the
        // chain on a real press, whose focus-out would commit before the press with the rows moved).
        HistoryList* list = w.history_list();
        bool focusless = true;
        for (const QWidget* x = list; x && x != &w; x = x->parentWidget())
            focusless = focusless && !(x->focusPolicy() & Qt::ClickFocus);
        const double x6 = c.min + 40.4 * c.step, want6 = snap(x6);
        n = h.steps();
        const size_t pos6 = h.position();
        open_box();
        type_in(num(x6));
        const QPointF p6 = list->row_centre(list->current());
        drive({{list, mouse(list, QEvent::MouseButtonPress, p6)},
               {list, mouse(list, QEvent::MouseButtonRelease, p6), 8}},
              deadline);
        fail("row_focus", focusless);
        fail("row_commits", pos6 == n && !exposure->editor() && h.steps() == n + 1 &&
                                h.position() == n + 1 && list->current() == n + 1 && same(exposure->value(), want6) &&
                                same(w.settings().exposure_ev, want6));
    }

    // dbl_value (P8-R21, Lightroom): a double-click on exposure_ev's value box resets it, as a real one comes (Qt drops
    // the press that makes it a double-click): press, release, DblClick, release. The editor its first press opened
    // closes uncommitted, so the reset is the one step. A failed part is named on the line.
    std::string dbl_bad;
    {
        const Control& c = exposure->control();
        const double away = c.min + 3 * c.step;   // != c.def
        const auto at_away = [&] { return std::abs(exposure->value() - away) < 1e-9; };
        const auto fail = [&](const char* part, bool good) {
            if (!good) dbl_bad += std::string(dbl_bad.empty() ? "" : ",") + part;
        };
        const auto send = [](QWidget* to, QEvent::Type t, QPointF p) {
            const std::unique_ptr<QMouseEvent> e(mouse(to, t, p));
            QCoreApplication::sendEvent(to, e.get());
        };
        const auto set_away = [&] {   // typed into the value box and Enter: one step
            send(exposure, QEvent::MouseButtonPress, exposure->value_rect().center());
            send(exposure, QEvent::MouseButtonRelease, exposure->value_rect().center());
            if (QLineEdit* ed = exposure->editor()) {
                ed->insert(QString::number(away, 'f', 6));
                QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
                QCoreApplication::sendEvent(ed, &enter);
            }
            return !exposure->editor() && at_away();
        };
        // Reset by the double-click made since t, n steps before it, `before` the settings then.
        const auto reset = [&](size_t n, const RenderSettings& before, Clock::time_point t) {
            RenderSettings want = before;
            want.exposure_ev = c.def;
            const std::optional<size_t> f = release_after(t);
            return !exposure->editor() && exposure->value() == c.def && panel.settings() == want &&
                   w.settings() == want && f && shown[*f].settings == want && h.steps() == n + 1 &&
                   h.position() == n + 1 && h.step(n).control == "exposure_ev";
        };
        // Over the number: the first press opens the editor there, so the DblClick goes to it (its coordinates).
        const auto on_number = [&] {
            const QPointF p = exposure->value_rect().center();
            send(exposure, QEvent::MouseButtonPress, p);
            QLineEdit* ed = exposure->editor();
            send(exposure, QEvent::MouseButtonRelease, p);
            if (ed) send(ed, QEvent::MouseButtonDblClick, QRectF(ed->rect()).center());
            send(exposure, QEvent::MouseButtonRelease, p);
            return ed != nullptr;
        };
        bool ok = set_away();
        size_t n = h.steps();
        RenderSettings before = panel.settings();
        auto t = Clock::now();
        fail("number", on_number() && ok && reset(n, before, t));
        // Beside the number (in the box's right pad, right of the editor; P9-R25: exposure_ev's box shows no unit): the
        // whole double-click goes to the row.
        ok = set_away();
        n = h.steps();
        before = panel.settings();
        t = Clock::now();
        const QPointF u(exposure->value_rect().right() - theme::kBoxTextPad / 2.0, exposure->value_rect().center().y());
        send(exposure, QEvent::MouseButtonPress, u);
        const bool beside = exposure->editor() && !exposure->editor()->geometry().contains(u.toPoint());
        send(exposure, QEvent::MouseButtonRelease, u);
        send(exposure, QEvent::MouseButtonDblClick, u);
        send(exposure, QEvent::MouseButtonRelease, u);
        fail("unit", ok && beside && reset(n, before, t));
        // Already the default: the editor closes, no step.
        n = h.steps();
        before = panel.settings();
        fail("default", exposure->value() == c.def && on_number() && !exposure->editor() && h.steps() == n &&
                            panel.settings() == before && w.settings() == before);
        // An editor already open: a press in it, then a DblClick, is the line edit's own (it selects a word): still
        // open, no change; Esc closes it.
        ok = set_away();
        n = h.steps();
        before = panel.settings();
        send(exposure, QEvent::MouseButtonPress, exposure->value_rect().center());
        send(exposure, QEvent::MouseButtonRelease, exposure->value_rect().center());
        QLineEdit* ed = exposure->editor();
        if (ed) {
            const QPointF in = QRectF(ed->rect()).center();
            send(ed, QEvent::MouseButtonPress, in);
            send(ed, QEvent::MouseButtonRelease, in);
            send(ed, QEvent::MouseButtonDblClick, in);
            send(ed, QEvent::MouseButtonRelease, in);
        }
        const bool still = ed && exposure->editor() == ed && at_away() && h.steps() == n &&
                           panel.settings() == before;
        if (QLineEdit* e = exposure->editor()) {
            QKeyEvent esc(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
            QCoreApplication::sendEvent(e, &esc);
        }
        fail("open", ok && still && !exposure->editor() && at_away());
        // The track (as before Task 12): a double-click on the thumb is the default, one step.
        n = h.steps();
        before = panel.settings();
        t = Clock::now();
        const QPointF th = thumb(exposure);
        send(exposure, QEvent::MouseButtonPress, th);
        send(exposure, QEvent::MouseButtonRelease, th);
        send(exposure, QEvent::MouseButtonDblClick, th);
        send(exposure, QEvent::MouseButtonRelease, th);
        fail("track", reset(n, before, t));
    }
    const bool dbl_ok = dbl_bad.empty();

    // history, scroll (Task 6 fix rounds 1, 2): grain_active clicked until the list is taller than its view by three
    // rows. Each move's target row is out of view before it, and its band must lie inside the view after it: a press
    // on row 0 (the list at its top) and on the top row (the list at its end); an Undo with the list scrolled to its
    // end by hand (show_history's re-scroll); four new steps while the History is folded (the list grows, its scroll
    // range follows only when it shows), a jump to row 0, unfolded (the queued re-scroll on Show); then the window
    // made 200 px shorter with row 0 current (the queued re-scroll on Resize).
    {
        HistoryList* list = w.history_list();
        QWidget* view = list->parentWidget();   // the scroll area's viewport
        QScrollBar* bar = static_cast<QScrollArea*>(view->parentWidget())->verticalScrollBar();
        const auto in_view = [&](size_t k) {   // row k's band inside the view
            const QPointF c = list->mapTo(view, list->row_centre(k));
            return c.y() - theme::kRowHeight / 2.0 >= -0.5 && c.y() + theme::kRowHeight / 2.0 <= view->height() + 0.5;
        };
        const auto shown_row = [&] {
            settle(50);   // the queued re-scroll after a show or resize
            return in_view(list->current());
        };
        const auto row = [&](size_t k) {
            const QPointF p = list->row_centre(k);
            return std::vector<Post>{{list, mouse(list, QEvent::MouseButtonPress, p)},
                                     {list, mouse(list, QEvent::MouseButtonRelease, p), 8}};
        };
        QWidget* grain = panel.control_widget("grain_active");
        for (int i = 0; i < 200 && list->height() < view->height() + 3 * theme::kRowHeight; ++i)
            drive(click(grain), deadline);
        const bool taller = list->height() >= view->height() + 3 * theme::kRowHeight;
        bool jumped = shown_row() && !in_view(0);
        drive(row(0), deadline);
        jumped = jumped && h.position() == 0 && shown_row();
        const size_t top_row = h.steps();
        jumped = jumped && !in_view(top_row);
        drive(row(top_row), deadline);
        jumped = jumped && h.position() == top_row && shown_row();
        bar->setValue(bar->maximum());   // scrolled to the end by hand: the rows at the top out of view
        bool undone = !in_view(top_row - 1);
        w.action(Act::Undo)->trigger();
        undone = undone && h.position() == top_row - 1 && shown_row();
        SectionHeader* head = nullptr;
        for (QToolButton* b : w.left_panel()->findChildren<QToolButton*>())
            if (auto* sh = dynamic_cast<SectionHeader*>(b); sh && sh->title() == Str::SecHistory) head = sh;
        const auto press_head = [&] {
            for (const QEvent::Type t : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
                const std::unique_ptr<QMouseEvent> e(mouse(head, t, QRectF(head->rect()).center()));
                QCoreApplication::sendEvent(head, e.get());
            }
        };
        bool folded = false;
        if (head) {
            press_head();
            folded = !list->isVisible();
            for (int i = 0; i < 4; ++i) drive(click(grain), deadline);   // the list grows while hidden
            w.jump(0);   // a press on row 0, which the folded list cannot take
            folded = folded && h.position() == 0 && !in_view(0);   // scrolled against the old range
            press_head();
            folded = folded && list->isVisible() && shown_row();
        }
        // The window made shorter with row 0 current at the view's bottom: the view shrinks under it.
        const QSize size = w.size();
        w.resize(size.width(), size.height() - 200);
        settle(200);
        const bool resized = w.height() < size.height() && shown_row();
        w.resize(size);
        settle(200);
        std::string parts;
        for (const auto& [good, name] : std::initializer_list<std::pair<bool, const char*>>{
                 {taller, "short"}, {jumped, "jump"}, {undone, "undo"}, {folded, "fold"}, {resized, "resize"}})
            if (!good) parts += std::string(parts.empty() ? "" : ",") + name;
        if (!parts.empty()) history_bad += std::string(history_bad.empty() ? "" : ",") + "scroll(" + parts + ")";
    }
    // fold_press (fix round 2): the history filled to 1,000 steps through settings_changed (as the panel reports a
    // change), a value typed in exposure_ev's box, then a press on the row of step 500 (position 500): the typed
    // value's commit folds the oldest step into the start, and the press lands on step 500's settings at position 499;
    // the new step is kept above it, and the bottom row reads Earlier.
    {
        HistoryList* list = w.history_list();
        RenderSettings s = w.settings();
        for (int k = 0; h.steps() < History::kMaxSteps && k < 2 * int(History::kMaxSteps); ++k) {
            s.exposure_ev = -4.0 + 0.004 * k;
            w.settings_changed(s, Change{"exposure_ev"});
        }
        panel.set_settings(w.settings());
        const bool full = h.steps() == History::kMaxSteps && h.position() == History::kMaxSteps && !h.folded();
        const RenderSettings aimed = h.step(499).settings;
        const QPointF p = exposure->value_rect().center();
        for (const QEvent::Type t : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
            const std::unique_ptr<QMouseEvent> e(mouse(exposure, t, p));
            QCoreApplication::sendEvent(exposure, e.get());
        }
        if (QLineEdit* ed = exposure->editor()) ed->insert(QStringLiteral("3.5"));
        const QPointF r500 = list->row_centre(500);
        drive({{list, mouse(list, QEvent::MouseButtonPress, r500)},
               {list, mouse(list, QEvent::MouseButtonRelease, r500), 8}},
              deadline);
        const bool ok = full && h.folded() && h.steps() == History::kMaxSteps && h.position() == 499 &&
                        w.settings() == aimed && panel.settings() == aimed && list->current() == 499 &&
                        list->text(0) == tr(Str::HistoryEarlier) && h.step(History::kMaxSteps - 1).control ==
                        "exposure_ev" && h.step(History::kMaxSteps - 1).settings.exposure_ev == 3.5;
        if (!ok) history_bad += std::string(history_bad.empty() ? "" : ",") + "fold_press";
    }
    // typed, open (final fix wave F2; spec 12.6 "값 상자 입력": what takes the settings commits an open box first): a
    // value typed in exposure_ev's box, then the same photo opened again. The open commits it first, the old photo's
    // last step, so the new photo opens with it: at once the box is closed and the value is in the settings, on the
    // panel and in the new history's start (no step there); then in the new photo's Load frame.
    {
        const Control& c = exposure->control();
        const double want = exposure->value() != c.min ? c.min : c.max;
        const QPointF p = exposure->value_rect().center();
        for (const QEvent::Type t : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
            const std::unique_ptr<QMouseEvent> e(mouse(exposure, t, p));
            QCoreApplication::sendEvent(exposure, e.get());
        }
        QLineEdit* ed = exposure->editor();
        if (ed) ed->insert(QString::number(want, 'f', 6));
        w.open_photo(o.photo);
        bool committed = ed && !exposure->editor() && std::abs(w.settings().exposure_ev - want) < 1e-9 &&
                         panel.settings() == w.settings() && h.steps() == 0 && h.start() == w.settings();
        committed = pump_until(loaded, deadline) && committed;
        const auto load = std::find_if(shown.begin(), shown.end(), [&](const FrameTimes& f) {
            return f.kind == JobKind::Load && f.generation == w.generation();
        });
        if (!committed || load == shown.end() || std::abs(load->settings.exposure_ev - want) >= 1e-9)
            typed_bad += std::string(typed_bad.empty() ? "" : ",") + "open";
    }
    const bool typed_ok = typed_bad.empty();
    // dev_open (fix round 1, I1): a change made right after an open, before any event is handled.
    std::string dev_open;
    {
        const RenderSettings at_open = w.settings();
        w.open_photo(o.photo);
        const std::unique_ptr<QKeyEvent> up(key(Qt::Key_Up));
        QCoreApplication::sendEvent(exposure, up.get());
        const bool changed = w.settings() != at_open;
        dev_open = pump_until(loaded, deadline) && changed ? preview_unnamed() : "WRONG";
        if (dev_open == "WRONG") developing_bad += std::string(developing_bad.empty() ? "" : ",") + "open";
    }
    // dir (P11-R10, P11-R23, plan 11 task 6b): see the header comment.
    std::string dir_bad;
    {
        const auto fail = [&](const char* part) { dir_bad += std::string(dir_bad.empty() ? "" : ",") + part; };
        SliderRow* amount = panel.slider("dir_couplers_amount");
        SliderRow* gamma = panel.slider("dir_gamma_samelayer_r");
        SliderRow* inter = panel.slider("dir_inhibition_interlayer");
        SectionHeader* fold = nullptr;
        for (QToolButton* b : w.right_panel()->findChildren<QToolButton*>())
            if (auto* head = dynamic_cast<SectionHeader*>(b); head && head->title() == Str::DirAdvanced) fold = head;
        const auto press_fold = [&] {
            drive({{fold, mouse(fold, QEvent::MouseButtonPress, QRectF(fold->rect()).center())},
                   {fold, mouse(fold, QEvent::MouseButtonRelease, QRectF(fold->rect()).center()), 8}},
                  deadline);
        };
        const size_t n = h.position();   // a step drops any redo steps after it
        std::vector<RenderSettings> D{panel.settings()};   // D[k]: after the k-th DIR step
        const auto one_step = [&](const std::vector<Post>& script, const char* part) {
            const bool moved = drive(script, deadline) && h.steps() == n + D.size() && h.position() == n + D.size();
            if (!moved) fail(part);
            D.push_back(panel.settings());
        };
        if (!amount || !gamma || !inter || !fold) {
            fail("widgets");
        } else {
            one_step(drag(amount), "amount");
            wchar_t want[48];
            std::swprintf(want, std::size(want), L"DIR Couplers %.2f", D[1].dir_couplers_amount);
            if (D[1].dir_couplers_amount == D[0].dir_couplers_amount || amount->value() != D[1].dir_couplers_amount ||
                h.step(n).control != "dir_couplers_amount" ||
                step_label("dir_couplers_amount", D[1], Vec2{}, panel.profiles()) != want)
                fail("amount_step");
            press_fold();
            if (!fold->open() || !gamma->isVisible()) fail("fold");
            one_step(drag(gamma), "gamma");
            std::swprintf(want, std::size(want), L"DIR Gamma R %.2f", D[2].dir_gamma_samelayer_r.value_or(-1));
            if (!D[2].dir_gamma_samelayer_r || D[1].dir_gamma_samelayer_r || h.step(n + 1).control != "dir_gamma_samelayer_r" ||
                gamma->value() != *D[2].dir_gamma_samelayer_r ||
                step_label("dir_gamma_samelayer_r", D[2], Vec2{}, panel.profiles()) != want)
                fail("gamma_step");
            one_step(drag(inter), "inhibition");
            const auto* films = qobject_cast<const QComboBox*>(panel.control_widget("film"));
            const int next = films && films->currentIndex() + 1 < films->count() ? Qt::Key_Down : Qt::Key_Up;
            one_step({{panel.control_widget("film"), key(next)}}, "film");   // another film, whichever is shown
            const RenderSettings& f = D[4];
            if (f.film == D[3].film || f.dir_gamma_samelayer_r || f.dir_couplers_amount != D[3].dir_couplers_amount ||
                f.dir_inhibition_interlayer != D[3].dir_inhibition_interlayer ||
                f.dir_inhibition_interlayer == D[0].dir_inhibition_interlayer ||
                gamma->value() != get_value(f, "dir_gamma_samelayer_r", Vec2{}))
                fail("film_preset");
            const auto at = [&](size_t k) {   // the window, the panel and each DIR row hold D[k]
                return h.position() == n + k && w.settings() == D[k] && panel.settings() == D[k] && panel.shows(D[k]) &&
                       amount->value() == D[k].dir_couplers_amount &&
                       gamma->value() == get_value(D[k], "dir_gamma_samelayer_r", Vec2{}) &&
                       inter->value() == D[k].dir_inhibition_interlayer;
            };
            for (size_t k = 4; k-- > 0;) {
                w.action(Act::Undo)->trigger();
                if (!at(k)) fail(("undo" + std::to_string(k)).c_str());
            }
            for (size_t k = 1; k <= 4; ++k) {
                w.action(Act::Redo)->trigger();
                if (!at(k)) fail(("redo" + std::to_string(k)).c_str());
            }
            press_fold();
            if (fold->open() || gamma->isVisible()) fail("fold_close");
        }
    }
    // print_dir (P16b-R23): see the header comment.
    std::string pe_bad;
    {
        const auto fail = [&](const char* part) { pe_bad += std::string(pe_bad.empty() ? "" : ",") + part; };
        const auto canvas_mean = [&](std::optional<Clock::time_point> since) -> double {   // the Release frame after `since` (none: as it is), then the canvas
            if (since && !release_after(*since)) return -1;
            std::optional<NavImage> pic;
            w.capture_canvas([&](const NavImage& v) { pic = v; });
            pump_until([&] { return pic.has_value(); }, deadline);
            if (!pic || pic->bgra.empty()) return -1;
            double s = 0;
            for (const uint32_t p : pic->bgra) s += double(p & 0xff) + double((p >> 8) & 0xff) + double((p >> 16) & 0xff);
            return s / (3.0 * 255.0 * double(pic->bgra.size()));
        };
        const auto to = [&](SliderRow* r, double dt) {   // press on the thumb, 10 moves of dt / 10 of the track, release
            const double t0 = r->track_t(r->value());
            std::vector<Post> s{{r, mouse(r, QEvent::MouseButtonPress, r->point_at(t0))}};
            for (int i = 1; i <= 10; ++i) s.push_back({r, mouse(r, QEvent::MouseMove, r->point_at(t0 + dt * i / 10)), 8});
            s.push_back({r, mouse(r, QEvent::MouseButtonRelease, r->point_at(t0 + dt)), 8});
            return s;
        };
        const size_t n = h.position();
        const double v0 = print->value();
        Clock::time_point t;
        settle(300);
        const double m0 = canvas_mean(std::nullopt);
        if (!print->control().inverted || !(v0 > 0.3 && v0 < 1.7) || m0 < 0) fail("start");
        const double x0 = thumb(print).x();
        t = Clock::now();
        const bool dragged = drive(to(print, 0.2), deadline);
        const double v1 = print->value(), m1 = canvas_mean(t);
        if (!dragged || v1 >= v0 || thumb(print).x() <= x0 || panel.settings().print_exposure != v1) fail("drag_value");
        if (h.position() != n + 1 || h.steps() != n + 1 || h.step(n).control != "print_exposure") fail("drag_step");
        if (!(m1 > m0)) fail("drag_brighter");
        t = Clock::now();
        w.action(Act::Undo)->trigger();
        if (print->value() != v0 || panel.settings().print_exposure != v0 || h.position() != n) fail("undo_value");
        if (std::abs(canvas_mean(t) - m0) > 1e-4) fail("undo_mean");
        t = Clock::now();
        drive({{print, key(Qt::Key_Up)}}, deadline);
        const double m_up = canvas_mean(t);
        if (!(print->value() < v0) || h.position() != n + 1 || !(m_up > m0)) fail("key_up");
        drive({{print, key(Qt::Key_Down), 600}}, deadline);
        if (!(print->value() >= v0) || print->value() != v0) fail("key_down");
        while (h.position() > n) w.action(Act::Undo)->trigger();
        // another slider keeps its direction: exposure_ev dragged to the right goes up, one step
        const double e0 = exposure->value();
        const double ex0 = thumb(exposure).x();
        const bool e_dragged = drive(to(exposure, 0.1), deadline);
        if (!e_dragged || !(exposure->value() > e0) || !(thumb(exposure).x() > ex0) || h.position() != h.steps() ||
            h.step(h.position() - 1).control != "exposure_ev")
            fail("exposure_dir");
        w.action(Act::Undo)->trigger();
        if (exposure->value() != e0 || print->value() != v0) fail("final_undo");
    }
    // held_step (P9-R7, P9-R23; plan 9 task 8 ends task 4 fix round 1's stop-gap), last: a two-photo source, the photo
    // and a text file beside the exe, the photo current. With exposure_ev's thumb pressed and moved, the action toward
    // the other photo opens it at once: the press is over, its drag in the settings the other photo carried over, no
    // step there; the let-go there changes nothing.
    const std::filesystem::path other =
        std::filesystem::path(QCoreApplication::applicationDirPath().toStdWString()) / L"selftest-undo-other.ARW";
    bool held_step = false;
    {
        std::ofstream(other, std::ios::binary) << "This is a text file, not a RAW.\n";
        w.open_files({o.photo, other});
        const size_t at = w.source().photos.size() == 2 && w.source().photos[0].path == normal_path(o.photo) ? 0 : 1;
        if (w.current() != at) w.show_index(at);
        const Act toward = at == 0 ? Act::NextPhoto : Act::PrevPhoto;
        const uint64_t g = w.generation();
        const double t0 = slider_t(exposure->control(), exposure->value());
        const QPointF p = exposure->point_at(t0), q = exposure->point_at(t0 + (t0 <= 0.5 ? 0.05 : -0.05));
        held_step = w.carry_settings() && w.source().photos.size() == 2 &&
                    drive({{exposure, mouse(exposure, QEvent::MouseButtonPress, p)},
                           {exposure, mouse(exposure, QEvent::MouseMove, q), 8}},
                          deadline) &&
                    panel.dragging();
        const double dragged = w.settings().exposure_ev;
        w.action(toward)->trigger();
        held_step = held_step && w.generation() == g + 1 && w.current() == 1 - at && !panel.dragging() &&
                    w.settings().exposure_ev == dragged && h.steps() == 0;
        const RenderSettings there = w.settings();
        held_step = drive({{exposure, mouse(exposure, QEvent::MouseButtonRelease, q)}}, deadline) && held_step &&
                    w.settings() == there && h.steps() == 0;
    }
    const bool history_ok = history_bad.empty();

    const bool developing_ok = developing_bad.empty();
    const auto ok = [](bool b) { return b ? "ok" : "WRONG"; };
    char line[1024];
    std::snprintf(line, sizeof line,
                  "selftest-undo: photo=%s steps=%zu%s merged=%s undo=%s redo=%s burst=%s held=%s stale=%s reopen=%s "
                  "carry=%s history=%s developing=%s dev_preview=%s dev_open=%s dev_undo=%s developing_text=\"%s\" "
                  "info_still=%s typed=%s dbl_value=%s held_step=%s dir=%s print_dir=%s release_ms=%.1f ignored=%zu",
                  u8(o.photo.filename()).c_str(), made, steps_ok ? "" : "(WRONG)", ok(merged), ok(undo_ok),
                  ok(redo_ok), ok(burst_ok), ok(held_ok), ok(stale_ok), ok(reopen_ok), ok(carry_ok),
                  history_ok ? "ok" : (history_bad + "(WRONG)").c_str(),
                  developing_ok ? "ok" : (developing_bad + "(WRONG)").c_str(), dev_preview.c_str(), dev_open.c_str(),
                  dev_undo.c_str(),
                  developing_text.c_str(), ok(info_still), typed_ok ? "ok" : (typed_bad + "(WRONG)").c_str(),
                  dbl_ok ? "ok" : (dbl_bad + "(WRONG)").c_str(), ok(held_step),
                  dir_bad.empty() ? "ok" : (dir_bad + "(WRONG)").c_str(),
                  pe_bad.empty() ? "ok" : (pe_bad + "(WRONG)").c_str(), median_of(release_ms), guard.ignored());
    print_line(line, o.report);
    w.close();
    std::error_code ec;
    std::filesystem::remove(other, ec);   // after the close: the loader no longer reads it
    return steps_ok && merged && undo_ok && redo_ok && burst_ok && held_ok && stale_ok && reopen_ok && carry_ok &&
                   history_ok && developing_ok && info_still && typed_ok && dbl_ok && dir_bad.empty() && pe_bad.empty() && held_step
               ? 0
               : 1;
}

}  // namespace otaru::app
