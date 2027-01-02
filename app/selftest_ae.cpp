#include <QAction>
#include <QComboBox>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstring>
#include <thread>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

#include "app/curve_editor.hpp"
#include "app/auto_exposure.hpp"
#include "app/catalog.hpp"
#include "app/controls.hpp"
#include "app/copy_settings.hpp"
#include "app/edits.hpp"
#include "app/edits_json.hpp"
#include "app/film_key.hpp"
#include "app/history.hpp"
#include "app/library.hpp"
#include "app/main_window.hpp"
#include "app/panel.hpp"
#include "app/photo_meta.hpp"
#include "app/selftest.hpp"
#include "app/selftest_util.hpp"
#include "app/slider_row.hpp"
#include "app/strings.hpp"
#include "app/style.hpp"
#include "app/theme.hpp"
#include "app/thumb_strip.hpp"
#include "app/widgets.hpp"
#include "engine/paths.hpp"
#include "engine/precompute/filming.hpp"
#include "raw/raw_decode.hpp"

namespace otaru::app {

namespace fs = std::filesystem;

namespace {

bool same_bits(double a, double b) { return std::bit_cast<uint64_t>(a) == std::bit_cast<uint64_t>(b); }

bool same_preview(const AePreview& a, const AePreview& b) {
    return a.width == b.width && a.height == b.height && a.prophoto.size() == b.prophoto.size() &&
           std::memcmp(a.prophoto.data(), b.prophoto.data(), a.prophoto.size() * sizeof(double)) == 0;
}

std::optional<PhotoRecord> on_disk(const fs::path& edits, const PhotoRef& p) {
    try {
        return EditStore(edits).load(p);
    } catch (const RecordError&) {
        return std::nullopt;
    }
}

std::string bytes_of(const fs::path& f) {
    std::ifstream in(f, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// --pictures <dir> (plan 25c task 3, rule 17): the exposure row, automatic and set by hand, EN and KO, Dark and Light Gray, as
// 3_exposure_<auto|hand>_<en|ko>_<dark|light>.png, and the WB Temperature row ("As Shot") beside it as 3_wb_<en|ko>_<dark|light>.png.
// A never-shown Panel, drawn by grab(); no window, no photo.
bool design_pictures(const fs::path& dir) {
    std::error_code ec;
    fs::create_directories(dir, ec);
    const Lang was_lang = language();
    bool ok = true;
    for (const Lang lang : {Lang::En, Lang::Ko})
        for (const theme::ThemeName th : {theme::ThemeName::DarkGray, theme::ThemeName::LightGray}) {
            set_language(lang);
            style::set_theme(th);
            const QString tag = QStringLiteral("%1_%2")
                                    .arg(lang == Lang::En ? QStringLiteral("en") : QStringLiteral("ko"),
                                         th == theme::ThemeName::DarkGray ? QStringLiteral("dark") : QStringLiteral("light"));
            Panel panel(nullptr);
            panel.resize(theme::kRightPanelWidth, 1000);
            panel.retranslate();
            const auto picture = [&](const RenderSettings& s, const char* id, const QString& name) {
                panel.set_settings(s);
                QWidget* row = panel.control_widget(id);
                if (!row) return false;
                panel.grab();   // lays the never-shown panel out
                panel.ensureWidgetVisible(row);
                panel.grab();
                const QPoint at = row->mapTo(&panel, QPoint(0, 0));
                const QRect r = QRect(0, std::max(0, at.y() - 8), panel.width(), row->height() + 16);
                const QString file = QString::fromStdWString((dir / name.toStdWString()).wstring());
                return panel.grab(r).save(file);
            };
            RenderSettings automatic;
            automatic.film = "kodak_portra_400";
            automatic.auto_exposure = true;
            automatic.ae_ev = 1.04;
            RenderSettings hand = automatic;
            hand.ae_ev = 0;
            hand.exposure_ev = 0.5;
            ok = picture(automatic, "exposure_ev", QStringLiteral("3_exposure_auto_%1.png").arg(tag)) && ok;
            ok = picture(hand, "exposure_ev", QStringLiteral("3_exposure_hand_%1.png").arg(tag)) && ok;
            ok = picture(hand, "wb_temperature_k", QStringLiteral("3_wb_%1.png").arg(tag)) && ok;
        }
    set_language(was_lang);
    style::set_theme(theme::ThemeName::DarkGray);
    return ok;
}

}  // namespace

// --selftest-ae <a> <b> <c> --data-dir <d> (plan 11 task 4; plan 25c task 2: P25c-R2..R12), a, b, c the CC0 Canon CR2, Nikon NEF and Sony ARW
// (read-only), <d> a test catalog (run_selftest cleans it, start and end). The window: MainWindow(false) over the work area, Settings › Auto
// Exposure from --auto-exposure (off without it), Carry Settings on (a photo with no record starts from the photo before's History entry, its
// auto state too; a carried automatic entry has ae_ev 0 and is metered anew: owner 2026-12-20). "Metered" m(film) below is meter_ae(the open photo's ae_preview(), film, the GPU thread's Baked,
// data_dir()); "the slider" is the exposure row's value (exposure_ev + ae_ev while the switch is on and the photo automatic). Plan 25c: a History
// entry's auto_exposure is the photo's own state; the switch is live() over it. Checks, in order:
// - off_default: A opens (switch off): its History start automatic, ae_ev 0, exposure_ev 0; the slider 0; its Load frame auto_exposure false;
//   the action unchecked; no ae_preview made (the window's none, the loader's count 0: A opened, B read ahead);
// - fresh_on: Right to B and at once Right to C (both carry A's entry: automatic, no value), the switch turned on (no record: no question), Left to
//   B: its Load frame's ae_ev == metered == auto_exposure_ev(B's full ACES decoded here, Portra 400) (bits); its start ae_ev that value; no step;
//   no record file; the slider that value; the exposure row's small line "Auto " + value_text(ae_ev);
// - empty_toggle (item 76: no record, so no question): off: the slider 0, the History's ae_ev kept, the Release frame's gain 0; on: the slider
//   that value again (bits), meter_ae not called;
// - film_step (B automatic, untouched): Gold 200 chosen: one step "Film Gold 200", its ae_ev == m(Gold 200), the slider that value, the catalog
//   marked edited with AE; Ctrl+Z: Portra 400 and its value (the panel and the Release frame); Ctrl+Y: Gold 200 and its value (bits);
// - none_zero: film None: the slider 0, ae_ev 0, the entry still automatic; Gold 200 again: ae_ev == m(Gold 200) (bits);
// - carry_auto (owner 2026-12-20, each photo metered anew): Right to C (no record): its start carries B's entry: automatic, B's Gold 200, but C's
//   own m(Gold 200) (bits, not B's value; the global meter_calls is not checked here, the film cards of an automatic photo meter on their worker);
// - takeover (Review Focus 1): on C an Up key on the exposure row: one step; the entry set by hand, ae_ev 0, exposure_ev == key_step(c, m, 1)
//   (bits); the Release frame after it this; the record: the start automatic with m, the step by hand with ae_ev 0;
// - undo_auto (Review Focus 3): Ctrl+Z: live(start) (automatic, m), the slider m; Ctrl+Y: takeover's again;
// - film_keeps_user (Review Focus 2): Portra 400 chosen: one step "Film Portra 400"; exposure_ev as it was, ae_ev 0, meter_ae not called;
// - reset_auto (R6): the exposure row's reset: one step "Exposure Auto": automatic, ae_ev == m(Portra 400) of C, the slider that value; "0" typed
//   in its value box: one step, set by hand at 0; the Exposure section's ↺ on (set by hand at 0 EV); pressed: one step, automatic with that
//   value, the ↺ off; three undos: by hand at V again, the ↺ on;
// - off_warning / on_warning: the two boxes (texts, buttons, default and Esc = Cancel; Cancel leaves the switch and its check, Turn Off / On
//   changes it); switch_off_on (Review Focus 4): off: C (by hand V) the slider V; Left to B (automatic): the slider 0, its Load frame's gain 0;
//   on: B's slider its value (bits), meter_ae not called; Right to C: V; both record files byte for byte as before;
// - stale_film (R7): off, B's film to Portra 400: that entry's ae_ev 0; on: ae_ev == m(Portra 400) (== B's start, bits);
// - carry: Right to C (by hand V), then A (no record): A's start set by hand at V (carried as it is), ae_ev 0, nothing metered; Right to B,
//   Left to A: A's start automatic with A's own m(B's film) (bits, not B's value); Gold 200 on A: A's own m(Gold 200);
// - cards_user: on A (automatic) the Gold 200 card, waited for until metered, has ae_ev == A's own m(Gold 200); on C (by hand V) the Gold 200 card has
//   ae_ev 0 and exposure_ev V;
// - paste_auto: Exposure alone copied from C (by hand V) and pasted on A: A by hand at V; copied from B (automatic) and pasted on C: C automatic
//   with B's value (bits; each paste after Ctrl+D, so its target is the open photo, not the strip's selection); paste_then_film (owner 3a):
//   Gold 200 on C: C's own m(Gold 200);
// - unmetered_paste (review M1): C under film None (automatic, ae_ev 0) copied, Exposure alone, and pasted on A (by hand V, Gold 200,
//   decoded): A automatic and metered at once, A's own m(Gold 200);
// - pending: Left to B and at once, before its PhotoInfo (ae_preview() and decode() null), Gold 200: the step first keeps the value before;
//   once the photo came, m(Gold 200), the panel and the Release frame after it the step's; after a flush the record has it;
// - pending_paste (review M4, owner 3a): B's Exposure pasted on C before C's PhotoInfo: once C came, the step keeps B's value;
// - undo_all: on B and then on C, every step back to the start and forward again: the settings and the panel equal live(that entry), the last
//   Release frame the final one;
// - v20_opens (Review Focus 5): A's record written by hand as version 20 (start: exposure 0, automatic fact, ae_ev 1.25; one step made under the
//   switch on: exposure 0.5): opened with the switch on: the slider 1.75 (by hand), back to the start 1.25 (automatic), nothing metered; after
//   that undo's save the file is version 21, its step exposure_ev 1.75 and ae_ev 0;
// - timing, meter_none, reopened (on B, automatic): see below; stale_ae (review M6): Left to A and, 150 ms later before A's reports reach this
//   thread, Right to B: B's preview is B's own, the screen live(B's entry), its start's value as it was;
// - meta_start (review I1, P25c-R9): C's record file removed, a rating from the strip on C: its new record starts automatic; C opened with
//   the switch on is automatic; Gold 200 chosen: C's own m(Gold 200);
// - carry_auto_metered (plan 29 task 2; start_on_film turns the carry step off, so the checks above see the carried settings as the history's start):
//   with the step on, A (record taken away) opens from C: one step "carry_settings", Gold 200, automatic, ae_ev A's own m(Gold 200) (bits), the start
//   (film None) automatic with ae_ev 0; the record after a flush holds the metered step;
// - config: the user's app.json, edits\, cache\thumbs\, Documents\OTARU and default catalog untouched; repairs: no record item was ever repaired
//   (auto_invariant_repairs: the window never writes an entry that breaks P25c-R2); written: the photos' folder listed the same before and after (F22).
// Last on the line (P11-R9 G2, G3): ae-timing: meter_ms = the median of 7 meter_ae calls on B (cached film);
// film_change_first_ms = film_step's choice (Gold 200's first use in the process: its film constants made then);
// film_change_cached_ms = the median of 6 choices between Portra 400 and Gold 200 on B; film_change_reopened_ms = B
// opened again and at once after its Load frame one choice of a cached film (its preview the loader's, ready or
// waited for: reopened_preview); timing fails without a preview (review M1); each a choice in the film box
// on the UI thread (QElapsedTimer around the box's activated: the panel and settings_changed, the metering in it).
// Exit 0 when every check passes, else 1.
int selftest_ae(const Options& o) {
    if (o.data_dir.empty() || o.photos.size() != 3) {
        print_line("selftest-ae: usage error: --selftest-ae <a> <b> <c> --data-dir <d>", o.report);
        return 1;
    }
    if (!o.pictures.empty()) {   // the design pictures instead of the checks
        const bool ok = design_pictures(o.pictures);
        print_line(std::string("selftest-ae: pictures ") + (ok ? "ok" : "FAILED"), o.report);
        return ok ? 0 : 1;
    }
    const fs::path photo_dir = normal_path(o.photos[0]).parent_path();
    const auto listed_before = listing(photo_dir);
    const auto stamp_before = config_stamp();
    const uint64_t repairs_before = auto_invariant_repairs();
    const auto deadline = Clock::now() + std::chrono::seconds(170);
    std::string line = "selftest-ae:", records;
    bool all = true;
    const auto check = [&](const char* name, bool ok, const std::string& why = {}) {
        line += std::string(" ") + name + (ok ? "=ok" : why.empty() ? "=WRONG" : "=WRONG(" + why + ")");
        all = all && ok;
    };

    std::vector<FrameTimes> seen;   // declared before the window: its hook writes it
    MainWindow w(/*activate=*/false);
    start_on_film(w);   // carry is tested; film None opens the app now, AE meters a film
    w.set_auto_exposure(o.auto_exposure);   // no config_path: nothing saved
    if (!w.open_catalog(o.data_dir, true)) {
        print_line("selftest-ae: catalog: " + narrow(w.catalog_problem()), o.report);
        return 1;
    }
    if (!w.start_rendering(o.validate)) {
        print_line("selftest-ae: " + narrow(w.status()), o.report);
        w.close();
        return 1;
    }
    RealMouseGuard guard(&w);
    w.on_frame = [&seen](const FrameTimes& f) { seen.push_back(f); };
    w.show();
    cover_work_area(w);
    if (!pump_until([&] { return w.renderer()->ready(); }, deadline)) {
        print_line("selftest-ae: not ready", o.report);
        w.close();
        return 1;
    }
    w.open_files(o.photos);
    if (w.source().photos.size() != 3) {
        print_line("selftest-ae: the three photos did not open", o.report);
        w.close();
        return 1;
    }
    const PhotoRef A = w.source().photos[0], B = w.source().photos[1], C = w.source().photos[2];
    const fs::path edits = o.data_dir / L"edits";
    const auto file_of = [&](const PhotoRef& p) { return edits / (photo_key(p) + ".json"); };
    const Baked& baked = w.renderer()->baked();
    const auto metered = [&](const std::string& film) {   // the open photo's
        return w.ae_preview() ? meter_ae(*w.ae_preview(), film, w.settings().camera_filter, baked, data_dir()) : -999.0;
    };
    const auto meters_quiet = [&] {   // review M6: the film cards' worker done (meter_calls still for 300 ms), before a count is compared
        const Clock::time_point end = Clock::now() + std::chrono::seconds(10);
        for (uint64_t c = meter_calls(); Clock::now() < end;) {
            settle(300);
            const uint64_t n = meter_calls();
            if (n == c) return true;
            c = n;
        }
        return false;
    };
    const auto first = [&](uint64_t g, JobKind k) -> std::optional<FrameTimes> {
        for (const FrameTimes& f : seen)
            if (f.generation == g && f.kind == k) return f;
        return std::nullopt;
    };
    // The current photo's Load frame came and its PhotoInfo was taken (the as-shot light on the panel)
    const auto loaded = [&]() -> std::optional<FrameTimes> {
        const uint64_t g = w.generation();
        pump_until([&] { return first(g, JobKind::Load).has_value() && w.adjustments().photo().has_value(); },
                   Clock::now() + std::chrono::seconds(30));
        return w.adjustments().photo() ? first(g, JobKind::Load) : std::nullopt;
    };
    const auto release_after = [&](Clock::time_point t) -> std::optional<FrameTimes> {
        const uint64_t g = w.generation();
        const auto find = [&]() -> std::optional<FrameTimes> {
            std::optional<FrameTimes> last;
            for (const FrameTimes& f : seen)
                if (f.generation == g && f.kind == JobKind::Release && f.event >= t) last = f;
            return last;
        };
        pump_until([&] { return find().has_value(); }, Clock::now() + std::chrono::seconds(10));
        settle(250);   // a later Release of the same change (none expected) would show here
        return find();
    };
    const auto press = [&](int k, Qt::KeyboardModifiers m = Qt::NoModifier) {   // as Qt's shortcut path (selftest_edits)
        QWidget* f = w.focusWidget();
        QWidget* to = f && f->isVisible() ? f : static_cast<QWidget*>(&w);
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
        for (QAction* a : w.findChildren<QAction*>())
            if (a->isEnabled() && a->shortcuts().contains(seq)) return a->trigger();
    };
    const auto at = [&](size_t i) { return w.current() == i && w.photo() == w.source().photos[i].path; };
    const auto open_at = [&](size_t i) {   // another photo opened (its Load frame and PhotoInfo here)
        w.show_index(i);
        return at(i) && loaded().has_value();
    };
    // The window's preview is made from the open photo's own decode (that photo's path), bit for bit (review M6)
    const auto own_preview = [&](const PhotoRef& p) {
        pump_until([&] { return w.ae_preview() != nullptr; }, Clock::now() + std::chrono::seconds(10));
        const LoadedPhoto* d = w.decode();
        if (!w.ae_preview() || !d || d->path != p.path) return false;
        return same_preview(*w.ae_preview(),
                           ae_preview(raw::aces_floats(d->image), d->image.width, d->image.height, baked.aces_to_prophoto));
    };
    const auto live = [&](RenderSettings s) {   // the window's live(): the switch over the entry's own auto state
        s.auto_exposure = w.auto_exposure();
        return s;
    };
    const auto cur = [&]() -> const RenderSettings& { return w.history().current(); };
    const auto flush = [&] {
        if (EditStore* e = w.edits()) e->flush();
    };
    SliderRow* exposure = w.adjustments().slider("exposure_ev");
    const auto slider = [&] { return exposure->value(); };
    const auto sub_of = [&](const RenderSettings& s) {   // the exposure row's small line for s (P25c-R3): "Auto", no number
        return s.auto_exposure && s.ae_ev != 0 ? qs(tr(Str::ExposureAuto)) : QString();
    };
    const auto shows = [&](const RenderSettings& s) {   // the window, its panel and the exposure row's line
        return w.settings() == s && w.adjustments().settings() == s && exposure->sub() == sub_of(s);
    };
    auto* film_box = dynamic_cast<QComboBox*>(w.adjustments().control_widget("film"));
    const auto film_index = [&](const std::string& stock) {
        if (stock.empty()) return 0;   // the box: film None is item 0
        const std::vector<ProfileChoice>& films = w.adjustments().profiles().films;
        for (size_t i = 0; i < films.size(); ++i)
            if (films[i].stock == stock) return int(i) + 1;
        return -1;
    };
    const auto choose_film = [&](const std::string& stock) {   // as a choice in the box; its UI-thread time, ms
        const int i = film_index(stock);
        if (!film_box || i < 0) return -1.0;
        film_box->setCurrentIndex(i);
        QElapsedTimer t;
        t.start();
        film_box->activated(i);
        return double(t.nsecsElapsed()) / 1e6;
    };
    const auto let_go_focus = [&] {   // the arrow keys go to the window's actions, not a row the test typed in
        if (QWidget* f = w.focusWidget()) f->clearFocus();
    };
    const std::string portra = "kodak_portra_400", gold = "kodak_gold_200";

    // Owner 2026-11-28 (spec 6 item 76): the warning boxes of the switch, answered here without OS input
    struct Box {
        QString title, text, default_button, escape_button;
        QStringList buttons;
    };
    std::vector<Box> boxes;
    QString answer;   // the button the next box is answered with ("" = none pressed: the box is left as cancelled)
    w.show_box = [&](QMessageBox& m) {
        Box b;
        b.title = m.windowTitle();
        b.text = m.text();
        for (QAbstractButton* button : m.buttons()) b.buttons << button->text();
        if (m.defaultButton()) b.default_button = m.defaultButton()->text();
        if (m.escapeButton()) b.escape_button = m.escapeButton()->text();
        boxes.push_back(b);
        for (QAbstractButton* button : m.buttons())
            if (!answer.isEmpty() && button->text() == answer) button->click();
    };
    const auto flip = [&](const char* with) {   // the menu entry clicked; its boxes since, answered with `with`
        answer = QString::fromUtf8(with);
        const size_t before = boxes.size();
        w.action(Act::AutoExposure)->trigger();
        answer.clear();
        return boxes.size() - before;
    };
    const QString on_text =
        QStringLiteral("You have already edited photos in this catalog. Turning Auto Exposure on sets the Exposure of "
                       "every photo whose Exposure you have not set yourself to its metered value, so those photos "
                       "will look different. Photos whose Exposure you set keep their value. Turning it off again "
                       "puts them back to 0 EV.");
    const QString off_text =
        QStringLiteral("You have edited photos while Auto Exposure was on. Turning it off puts the Exposure of every "
                       "photo whose Exposure you have not set yourself back to 0 EV, so those photos will look "
                       "different. Photos whose Exposure you set keep their value. Turning it on again meters them "
                       "again.");
    const auto is_on_box = [&](const Box& b) {
        return (kMac || b.title == QStringLiteral("Auto Exposure")) && b.text == on_text &&
               b.buttons == QStringList{QStringLiteral("Turn On"), QStringLiteral("Cancel")} &&
               b.default_button == QStringLiteral("Cancel") && b.escape_button == QStringLiteral("Cancel");
    };
    const auto is_off_box = [&](const Box& b) {
        return (kMac || b.title == QStringLiteral("Auto Exposure")) && b.text == off_text &&
               b.buttons == QStringList{QStringLiteral("Turn Off"), QStringLiteral("Cancel")} &&
               b.default_button == QStringLiteral("Cancel") && b.escape_button == QStringLiteral("Cancel");
    };

    // off_default
    {
        const std::optional<FrameTimes> load = loaded();
        const bool plot = w.adjustments().curve_editor("scene_curve")->on_screen();   // it wants A's preview (owner 2027-01-01)
        const bool none = pump_until([&] { return w.loader()->held().size() >= 2; }, Clock::now() + std::chrono::seconds(20)) &&
                          w.loader()->ae_previews() <= (plot ? 1 : 0);   // A and its neighbour B decoded, no preview for the metering
        const RenderSettings& st = w.history().start();
        const bool start = st.auto_exposure && st.ae_ev == 0 && st.exposure_ev == 0 && slider() == 0;
        check("off_default", at(0) && load && !load->settings.auto_exposure && load->settings.ae_ev == 0 && start &&
                                 !w.auto_exposure() && !w.action(Act::AutoExposure)->isChecked() && shows(w.settings()) && none,
              std::format("none={},previews={},start={}", none, w.loader()->ae_previews(), start));
    }

    // fresh_on
    double b_ev = 0;   // B's own Portra 400 value
    {
        press(Qt::Key_Right);   // B, and at once C (neither decoded here): each carries the entry before, automatic with no value
        const bool via = at(1);
        press(Qt::Key_Right);
        const size_t on_boxes = flip("Turn On");   // no record anywhere: no question
        press(Qt::Key_Left);    // B: the loader meters it
        const std::optional<FrameTimes> load = loaded();
        pump_until([&] { return w.history().start().ae_ev != 0; }, Clock::now() + std::chrono::seconds(10));   // its on_ae
        const double m = metered(w.settings().film);
        b_ev = w.history().start().ae_ev;
        // B's full ACES, decoded here, metered as Pipeline::render() meters it (P11-R8: the same EV bit for bit)
        double full = -1000;
        try {
            const raw::LinearImage img = raw::decode_as_shot(B.path);
            RenderSettings fset;
            fset.film = w.settings().film;
            full = std::clamp(auto_exposure_ev(raw::aces_floats(img), img.width, img.height, baked.aces_to_prophoto,
                                               shared_filming(digest(fset, data_dir()), baked)),
                              -20.0, 20.0);
        } catch (const std::exception&) {
        }
        const bool value = load && load->settings.auto_exposure && same_bits(load->settings.ae_ev, m) && same_bits(m, full) &&
                           m != 0 && same_bits(b_ev, m) && w.history().start().auto_exposure && same_bits(slider(), m);
        const bool none = w.history().steps() == 0 && !fs::exists(file_of(B));
        const bool sub = load && shows(load->settings) && exposure->sub() == QStringLiteral("Auto");
        check("fresh_on", via && at(1) && on_boxes == 0 && w.auto_exposure() && value && none && sub,
              std::format("on_boxes={},value={},none={},sub={},ev={},meter={},full={},slider={}", on_boxes, value, none, sub, b_ev, m,
                          full, slider()));
        records += std::format(" b_ae_ev={:.4f}", b_ev);
    }

    // empty_toggle: no record: off and on ask nothing; off: the gain ignores the kept value; on: it is shown again, not metered again
    {
        meters_quiet();   // review M6: B's cards metered before the count below
        Clock::time_point t = Clock::now();
        const size_t off_boxes = flip("Turn Off");
        const std::optional<FrameTimes> rel = release_after(t);
        const bool off_now = !w.auto_exposure() && slider() == 0 && same_bits(cur().ae_ev, b_ev) && cur().auto_exposure && rel &&
                             !rel->settings.auto_exposure && rel->settings.exposure_ev == 0 && shows(w.settings());
        meters_quiet();
        const uint64_t calls = meter_calls();
        const size_t on_boxes = flip("Turn On");
        const bool on_now = w.auto_exposure() && same_bits(slider(), b_ev) && meter_calls() == calls && shows(w.settings());
        check("empty_toggle", off_boxes == 0 && on_boxes == 0 && off_now && on_now,
              std::format("off_boxes={},on_boxes={},off_now={},on_now={}", off_boxes, on_boxes, off_now, on_now));
    }

    // film_step (G2: Gold 200's first use in the process)
    double first_ms = -1, g_ev = 0;
    {
        const RenderSettings before = w.settings();
        first_ms = choose_film(gold);   // the preview is here (fresh_on): Gold 200's first use alone
        const History& h = w.history();
        const bool step = h.steps() == 1 && h.position() == 1 && h.step(0).control == "film" && w.history_list()->rows() == 2 &&
                          w.history_list()->text(1) == L"Film Gold 200";
        g_ev = metered(gold);
        const bool value = w.settings().film == gold && same_bits(w.settings().ae_ev, g_ev) && cur().auto_exposure &&
                           live(h.step(0).settings) == w.settings() && shows(w.settings()) && g_ev != b_ev && same_bits(slider(), g_ev);
        const bool marked = w.catalog() && w.catalog()->edited_with_ae();
        const RenderSettings after = w.settings();
        Clock::time_point t = Clock::now();
        press(Qt::Key_Z, Qt::ControlModifier);
        const std::optional<FrameTimes> undone = release_after(t);
        const bool back = w.settings() == before && w.settings().film == portra && same_bits(w.settings().ae_ev, b_ev) &&
                          same_bits(slider(), b_ev) && shows(before) && undone && undone->settings == before;
        t = Clock::now();
        press(Qt::Key_Y, Qt::ControlModifier);
        const std::optional<FrameTimes> redone = release_after(t);
        const bool forth = w.settings() == after && same_bits(slider(), g_ev) && shows(after) && redone && redone->settings == after;
        check("film_step", step && value && marked && back && forth,
              std::format("step={},value={},marked={},back={},forth={},gold={}", step, value, marked, back, forth, g_ev));
    }

    // none_zero: film None meters nothing (P-N4), the entry stays automatic; the film again: its value again
    {
        choose_film("");
        const bool none = w.settings().film.empty() && slider() == 0 && cur().ae_ev == 0 && cur().auto_exposure && w.history().steps() == 2;
        choose_film(gold);
        const bool again = w.history().steps() == 3 && cur().auto_exposure && same_bits(cur().ae_ev, g_ev) && same_bits(slider(), g_ev);
        check("none_zero", none && again, std::format("none={},again={}", none, again));
    }

    // carry_auto (owner 2026-12-20, 사진마다 다시 측광): C (no record) carries B's automatic entry and its film, but not B's value: C is metered
    // anew, C's own m(Gold 200) (bits), which is not B's
    double c_ev = 0;
    {
        press(Qt::Key_Right);
        const bool came = at(2) && loaded().has_value();
        settle(200);
        c_ev = metered(gold);
        const RenderSettings& st = w.history().start();
        const bool carried = st.auto_exposure && st.film == gold && st.grain_seed == grain_seed_of(C) && w.history().steps() == 0 &&
                             same_bits(st.ae_ev, c_ev) && !same_bits(c_ev, g_ev) && c_ev != 0 && same_bits(slider(), c_ev) &&
                             same_bits(cur().ae_ev, c_ev);
        check("carry_auto", came && carried, std::format("carried={},c_ev={},b_ev={}", carried, c_ev, g_ev));
    }

    // takeover: one key on the exposure row sets C by hand at the value it showed plus one step
    double V = 0;
    {
        const double m = slider();
        const double want = key_step(exposure->control(), m, 1);
        QKeyEvent up(QEvent::KeyPress, Qt::Key_Up, Qt::NoModifier);
        const Clock::time_point t = Clock::now();
        QCoreApplication::sendEvent(exposure, &up);
        const std::optional<FrameTimes> rel = release_after(t);
        const RenderSettings& e = cur();
        V = e.exposure_ev;
        const bool step = w.history().steps() == 1 && w.history().step(0).control == "exposure_ev" && !e.auto_exposure &&
                          e.ae_ev == 0 && same_bits(e.exposure_ev, want) && same_bits(slider(), want) && rel &&
                          rel->settings == live(e) && w.settings() == live(e) && shows(live(e));
        flush();
        const std::optional<PhotoRecord> r = on_disk(edits, C);
        const bool record = r && r->start.auto_exposure && same_bits(r->start.ae_ev, m) && r->steps.size() == 1 &&
                            !r->steps[0].settings.auto_exposure && r->steps[0].settings.ae_ev == 0 &&
                            same_bits(r->steps[0].settings.exposure_ev, want);
        check("takeover", step && record && m != 0, std::format("step={},record={},m={},want={},V={}", step, record, m, want, V));
    }

    // undo_auto: the start comes back automatic with its value; redo: by hand again
    {
        Clock::time_point t = Clock::now();
        press(Qt::Key_Z, Qt::ControlModifier);
        const std::optional<FrameTimes> undone = release_after(t);
        const RenderSettings start = w.history().start();
        const bool back = w.history().position() == 0 && cur().auto_exposure && w.settings() == live(start) &&
                          same_bits(slider(), c_ev) && undone && undone->settings == live(start) && shows(live(start));
        t = Clock::now();
        press(Qt::Key_Y, Qt::ControlModifier);
        const std::optional<FrameTimes> redone = release_after(t);
        const bool forth = w.history().position() == 1 && !cur().auto_exposure && same_bits(slider(), V) && redone &&
                           redone->settings == live(cur());
        check("undo_auto", back && forth, std::format("back={},forth={}", back, forth));
    }

    // film_keeps_user: a film change of a photo set by hand keeps its exposure and meters nothing
    {
        const uint64_t calls = meter_calls();
        choose_film(portra);
        const bool keeps = w.history().steps() == 2 && w.history_list()->text(2) == L"Film Portra 400" && cur().film == portra &&
                           !cur().auto_exposure && same_bits(cur().exposure_ev, V) && cur().ae_ev == 0 && same_bits(slider(), V) &&
                           shows(live(cur()));
        check("film_keeps_user", keeps && meter_calls() == calls, std::format("keeps={},calls={}->{}", keeps, calls, meter_calls()));
    }

    // reset_auto (R6): the row's reset, then "0" typed, then the section's ↺, then back to V by three undos
    {
        exposure->on_reset();
        const double mp = metered(portra);   // C's own
        const bool reset = w.history().steps() == 3 && w.history_list()->text(3) == L"Exposure Auto" && cur().auto_exposure &&
                           cur().exposure_ev == 0 && same_bits(cur().ae_ev, mp) && same_bits(slider(), mp) && mp != 0 && mp > -999;
        exposure->begin_edit();
        bool typed = false;
        if (QLineEdit* ed = exposure->editor()) {
            ed->setText(QStringLiteral("0"));
            ed->setModified(true);
            exposure->commit_edit();
            typed = w.history().steps() == 4 && !cur().auto_exposure && cur().exposure_ev == 0 && cur().ae_ev == 0 && slider() == 0;
        }
        let_go_focus();
        QWidget* section = w.adjustments().reset_widget("exposure");
        const bool lit = section && section->isEnabled();
        w.adjustments().reset_section("exposure");
        const bool auto_again = w.history().steps() == 5 && w.history().step(4).control == "exposure_reset" && cur().auto_exposure &&
                                cur().exposure_ev == 0 && same_bits(cur().ae_ev, mp) && same_bits(slider(), mp) && section &&
                                !section->isEnabled();
        for (int k = 0; k < 3; ++k) press(Qt::Key_Z, Qt::ControlModifier);
        const bool hand = w.history().position() == 2 && !cur().auto_exposure && same_bits(cur().exposure_ev, V) && same_bits(slider(), V) &&
                          section && section->isEnabled() && shows(live(cur()));
        check("reset_auto", reset && typed && lit && auto_again && hand,
              std::format("reset={},typed={},lit={},auto_again={},hand={},mp={}", reset, typed, lit, auto_again, hand, mp));
    }

    // off_warning, on_warning, switch_off_on: the switch rewrites nothing
    {
        flush();
        const std::string b_bytes = bytes_of(file_of(B)), c_bytes = bytes_of(file_of(C));
        const size_t cancel_off = flip("Cancel");
        const bool cancelled = cancel_off == 1 && is_off_box(boxes.back()) && w.auto_exposure() && w.action(Act::AutoExposure)->isChecked();
        const size_t off_boxes = flip("Turn Off");
        const bool off = off_boxes == 1 && is_off_box(boxes.back()) && !w.auto_exposure() && !w.action(Act::AutoExposure)->isChecked();
        check("off_warning", cancelled && off, std::format("cancelled={},off={}", cancelled, off));
        const bool c_off = same_bits(slider(), V) && shows(live(cur()));
        press(Qt::Key_Left);
        const std::optional<FrameTimes> load_b = loaded();
        const bool b_off = at(1) && slider() == 0 && load_b && !load_b->settings.auto_exposure && load_b->settings.exposure_ev == 0 &&
                           cur().auto_exposure && same_bits(cur().ae_ev, g_ev);
        meters_quiet();   // review M6
        const uint64_t calls = meter_calls();
        const size_t cancel_on = flip("Cancel");
        const bool still_off = cancel_on == 1 && is_on_box(boxes.back()) && !w.auto_exposure() && !w.action(Act::AutoExposure)->isChecked();
        const size_t on_boxes = flip("Turn On");
        const bool on = on_boxes == 1 && is_on_box(boxes.back()) && w.auto_exposure() && w.action(Act::AutoExposure)->isChecked();
        check("on_warning", still_off && on, std::format("still_off={},on={}", still_off, on));
        const bool b_on = same_bits(slider(), g_ev) && shows(live(cur()));
        press(Qt::Key_Right);
        const bool c_on = at(2) && loaded().has_value() && same_bits(slider(), V);
        flush();
        const bool files = bytes_of(file_of(B)) == b_bytes && bytes_of(file_of(C)) == c_bytes && !b_bytes.empty() && !c_bytes.empty();
        check("switch_off_on", c_off && b_off && b_on && c_on && files && meter_calls() == calls,
              std::format("c_off={},b_off={},b_on={},c_on={},files={},calls={}->{}", c_off, b_off, b_on, c_on, files, calls, meter_calls()));
    }

    // stale_film (R7): an automatic photo's film changed under the switch off has no value; on meters it
    {
        press(Qt::Key_Left);
        const bool came = at(1) && loaded().has_value();
        flip("Turn Off");
        choose_film(portra);
        const bool zero = !w.auto_exposure() && cur().film == portra && cur().auto_exposure && cur().ae_ev == 0 && slider() == 0;
        flip("Turn On");
        const double mp = metered(portra);
        const bool metered_now = w.auto_exposure() && cur().auto_exposure && same_bits(cur().ae_ev, mp) && same_bits(mp, b_ev) &&
                                 same_bits(slider(), mp) && shows(live(cur()));
        check("stale_film", came && zero && metered_now, std::format("zero={},metered={},mp={}", zero, metered_now, mp));
    }

    // carry: from C (by hand V) to A (no record): by hand, V as it is; from B (automatic) to A: metered anew for A; then A's own film metering
    double a_gold = 0;
    {
        press(Qt::Key_Right);
        const bool c_ok = at(2) && loaded().has_value();
        uint64_t calls = meter_calls();
        const bool a_ok = open_at(0);
        settle(200);
        const RenderSettings hand_start = w.history().start();
        const bool hand = a_ok && !hand_start.auto_exposure && same_bits(hand_start.exposure_ev, V) && hand_start.ae_ev == 0 &&
                          w.history().steps() == 0 && same_bits(slider(), V) && meter_calls() == calls;
        press(Qt::Key_Right);
        const bool b_ok = at(1) && loaded().has_value();
        const RenderSettings b_now = cur();
        press(Qt::Key_Left);
        const bool a_again = at(0) && loaded().has_value();
        settle(200);
        const double a_own = metered(b_now.film);   // owner 2026-12-20: A is metered anew for B's film, not B's value
        const RenderSettings auto_start = w.history().start();
        const bool automatic = a_again && auto_start.auto_exposure && same_bits(auto_start.ae_ev, a_own) && auto_start.film == b_now.film &&
                               auto_start.exposure_ev == 0 && same_bits(slider(), a_own) && same_bits(cur().ae_ev, a_own) &&
                               b_now.ae_ev != 0 && !same_bits(a_own, b_now.ae_ev) && a_own != 0;
        choose_film(gold);
        a_gold = metered(gold);
        const bool own = w.history().steps() == 1 && cur().auto_exposure && same_bits(cur().ae_ev, a_gold) && same_bits(slider(), a_gold);
        check("carry", c_ok && b_ok && hand && automatic && own, std::format("hand={},automatic={},own={}", hand, automatic, own));
    }

    // cards_user (R11): a photo set by hand: its cards show its exposure, nothing metered
    {
        // review M5: A (automatic, Gold 200) waited for until its Gold 200 card is metered: that card's value is A's own m(Gold 200)
        pump_until([&] {
            const std::optional<RenderSettings> c = w.card_settings(true, gold);
            return c && c->ae_ev != 0;
        }, Clock::now() + std::chrono::seconds(10));
        const std::optional<RenderSettings> a_card = w.card_settings(true, gold);
        const bool a_ok = at(0) && cur().auto_exposure && a_card && a_card->ae_ev != 0 && same_bits(a_card->ae_ev, metered(gold)) &&
                          same_bits(a_card->ae_ev, a_gold);
        const bool c_open = open_at(2);
        const std::optional<RenderSettings> c_card = w.card_settings(true, gold);
        const bool c_ok = c_open && c_card && c_card->film == gold && c_card->ae_ev == 0 && same_bits(c_card->exposure_ev, V);
        check("cards_user", a_ok && c_ok, std::format("a={},c={}", a_ok, c_ok));
    }

    // paste_auto (R10, owner 3a): the Exposure group alone moves the auto state and its value; paste_then_film: the target's own metering after
    {
        w.set_copy_mask(CopyMask(1) << unsigned(CopyGroup::Exposure));
        w.copy_settings(false);   // C, by hand V
        const bool copied_hand = w.copied() && !w.copied()->settings.auto_exposure && same_bits(w.copied()->settings.exposure_ev, V);
        const bool a_open = open_at(0);
        press(Qt::Key_D, Qt::ControlModifier);   // no selection: the paste's target is the open photo
        const size_t a_at = w.history().position();
        w.paste_settings();
        pump_until([&] { return w.history().position() > a_at; }, Clock::now() + std::chrono::seconds(10));
        const bool a_hand = a_open && w.history().position() == a_at + 1 && !cur().auto_exposure && same_bits(cur().exposure_ev, V) &&
                            cur().ae_ev == 0 && same_bits(slider(), V);
        const bool b_open = open_at(1);
        w.copy_settings(false);   // B, automatic
        const double from_b = cur().ae_ev;
        const bool c_open = open_at(2);
        press(Qt::Key_D, Qt::ControlModifier);
        const size_t c_at = w.history().position();   // C's three undone steps are dropped by the paste
        w.paste_settings();
        pump_until([&] { return w.history().position() > c_at; }, Clock::now() + std::chrono::seconds(10));
        settle(200);
        const bool c_auto = c_open && w.history().position() == c_at + 1 && cur().auto_exposure && cur().exposure_ev == 0 &&
                            same_bits(cur().ae_ev, from_b) && from_b != 0 && same_bits(slider(), from_b);   // B's bits: not metered again
        check("paste_auto", copied_hand && a_hand && b_open && c_auto,
              std::format("copied={},a={},c={},c_at={},pos={}", copied_hand, a_hand, c_auto, c_at, w.history().position()));
        choose_film(gold);
        const double c_gold = metered(gold);
        const bool own = cur().film == gold && cur().auto_exposure && same_bits(cur().ae_ev, c_gold) && same_bits(slider(), c_gold) &&
                         !same_bits(c_gold, from_b);
        check("paste_then_film", own, std::format("ev={},c_gold={}", cur().ae_ev, c_gold));
    }

    // unmetered_paste (review M1, P25c-R10): an automatic entry with no value (C under film None) pasted, Exposure alone, on A (by hand V,
    // Gold 200, decoded): A automatic, metered at once from its decode (access_for_open_photo's unmetered path): A's own m(Gold 200)
    {
        choose_film("");   // C: automatic, film None, ae_ev 0
        w.copy_settings(false);
        const bool copied = w.copied() && w.copied()->settings.auto_exposure && w.copied()->settings.ae_ev == 0;
        choose_film(gold);   // C back on Gold 200 (its own value again)
        const bool a_open = open_at(0) && pump_until([&] { return w.decode() != nullptr; }, Clock::now() + std::chrono::seconds(10));
        const bool a_hand = !cur().auto_exposure && same_bits(cur().exposure_ev, V) && cur().film == gold;
        press(Qt::Key_D, Qt::ControlModifier);
        const size_t a_at = w.history().position();
        w.paste_settings();
        pump_until([&] { return w.history().position() > a_at && cur().ae_ev != 0; }, Clock::now() + std::chrono::seconds(10));
        const double ag = metered(gold);
        const bool metered_now = w.history().position() == a_at + 1 && cur().auto_exposure && cur().exposure_ev == 0 &&
                                 same_bits(cur().ae_ev, ag) && same_bits(ag, a_gold) && same_bits(slider(), ag) && shows(live(cur()));
        check("unmetered_paste", copied && a_open && a_hand && metered_now,
              std::format("copied={},a_open={},a_hand={},metered={},ev={},want={}", copied, a_open, a_hand, metered_now, cur().ae_ev, ag));
        open_at(2);   // back on C for the rows below
    }

    // pending: B, and at once a film change before its PhotoInfo: the step is metered from its decode
    {
        press(Qt::Key_Left);
        // at once: B's PhotoInfo (even when B is held whole) is still queued to this thread
        const bool early = at(1) && !w.ae_preview() && !w.decode() && cur().auto_exposure && cur().film == portra;
        const RenderSettings before = cur();
        const size_t n = w.history().steps();
        RenderSettings s = w.settings();
        s.film = gold;
        const Clock::time_point t = Clock::now();
        w.settings_changed(s, Change{"film"});
        const bool posted = w.history().steps() == n + 1 && same_bits(cur().ae_ev, before.ae_ev);   // pending: the value before
        const bool came = loaded().has_value() && w.ae_preview() != nullptr;
        const std::optional<FrameTimes> rel = release_after(t);
        const double bg = metered(gold);
        const RenderSettings& st = cur();
        const bool amended = w.history().steps() == n + 1 && st.film == gold && st.auto_exposure && same_bits(st.ae_ev, bg) &&
                             shows(live(st)) && rel && rel->settings == live(st) && !same_bits(bg, before.ae_ev);
        flush();
        const std::optional<PhotoRecord> r = on_disk(edits, B);
        const bool record = r && r->steps.size() == n + 1 && r->steps.back().settings == st && r->position == w.history().position();
        check("pending", early && posted && came && amended && record,
              std::format("early={},posted={},came={},amended={},record={}", early, posted, came, amended, record));
    }

    // pending_paste (review M4, owner 3a): B's Exposure copied (automatic, B's Gold 200 value), Right to C and at once, before C's PhotoInfo,
    // pasted: once C came, the step keeps B's value (a pasted value is not metered again); then Left to B for undo_all
    {
        w.copy_settings(false);   // B
        const double from_b = cur().ae_ev;
        press(Qt::Key_Right);
        const bool early = at(2) && !w.decode() && !w.ae_preview();
        press(Qt::Key_D, Qt::ControlModifier);
        const size_t c_at = w.history().position();
        w.paste_settings();
        const bool posted = w.history().position() == c_at + 1 && cur().auto_exposure && same_bits(cur().ae_ev, from_b);
        const bool came = loaded().has_value() &&
                          pump_until([&] { return w.ae_preview() != nullptr; }, Clock::now() + std::chrono::seconds(10));
        settle(300);   // its on_ae and use_ae
        const double own = metered(cur().film);
        const bool kept = w.history().position() == c_at + 1 && cur().auto_exposure && same_bits(cur().ae_ev, from_b) &&
                          same_bits(slider(), from_b) && !same_bits(own, from_b) && shows(live(cur()));
        check("pending_paste", early && posted && came && kept,
              std::format("early={},posted={},came={},kept={},ev={},from_b={},own={}", early, posted, came, kept, cur().ae_ev, from_b, own));
        press(Qt::Key_Left);
        loaded();
    }

    // undo_all: B, then C
    {
        std::string why;
        const auto walk = [&](const char* name) {
            const History& h = w.history();
            const size_t n = h.steps();
            const auto at_pos = [&](size_t p) { return p == 0 ? h.start() : h.step(p - 1).settings; };
            bool ok = h.position() == n;
            for (size_t p = n; ok && p > 0; --p) {
                press(Qt::Key_Z, Qt::ControlModifier);
                ok = h.position() == p - 1 && shows(live(at_pos(p - 1)));
            }
            for (size_t p = 1; ok && p <= n; ++p) {
                const Clock::time_point t = Clock::now();
                press(Qt::Key_Y, Qt::ControlModifier);
                ok = h.position() == p && shows(live(at_pos(p)));
                if (ok && p == n) {
                    const std::optional<FrameTimes> rel = release_after(t);
                    ok = rel && rel->settings == live(at_pos(n));
                }
            }
            if (!ok) why += std::string(why.empty() ? "" : ",") + name;
            return ok;
        };
        const bool b_ok = at(1) && walk("B");
        press(Qt::Key_Right);
        const bool c_ok = at(2) && loaded().has_value() && w.history().steps() >= 4 && walk("C");
        check("undo_all", b_ok && c_ok, why);
    }

    // v20_opens (R12): a version-20 record of A, written here: start automatic fact with 1.25 and exposure 0, one step made under the switch on
    // with exposure 0.5: the step reads by hand at 1.75, the start automatic at 1.25, nothing metered; saved again as version 21
    {
        flush();
        std::optional<PhotoRecord> r = on_disk(edits, A);
        bool written = false;
        if (r) {
            PhotoRecord v = *r;
            v.start = current_settings(*r);
            v.start.exposure_ev = 0;
            v.start.auto_exposure = true;
            v.start.ae_ev = 1.25;
            HistoryStep st;
            st.control = "exposure_ev";
            st.settings = v.start;
            st.settings.exposure_ev = 0.5;
            st.meta = v.start_meta;
            v.steps = {st};
            v.position = 1;
            v.folded = false;
            nlohmann::json j = record_json(v);
            j["version"] = 20;
            j["rev"] = r->rev + 1;
            std::ofstream(file_of(A), std::ios::binary | std::ios::trunc) << j.dump();
            written = bytes_of(file_of(A)) == j.dump();
        }
        const uint64_t calls = meter_calls();
        const bool opened = written && open_at(0);
        const bool hand = opened && w.history().position() == 1 && !cur().auto_exposure && same_bits(cur().exposure_ev, 1.75) &&
                          cur().ae_ev == 0 && same_bits(slider(), 1.75);
        press(Qt::Key_Z, Qt::ControlModifier);
        const bool automatic = w.history().position() == 0 && cur().auto_exposure && same_bits(cur().ae_ev, 1.25) && cur().exposure_ev == 0 &&
                               same_bits(slider(), 1.25);
        flush();
        bool v21 = false;
        try {
            v21 = nlohmann::json::parse(bytes_of(file_of(A))).at("version") == 24;   // plan 29: records were version 22
        } catch (const std::exception&) {
        }
        const std::optional<PhotoRecord> after = on_disk(edits, A);
        const bool saved = v21 && after && after->steps.size() == 1 && same_bits(after->steps[0].settings.exposure_ev, 1.75) &&
                           after->steps[0].settings.ae_ev == 0 && !after->steps[0].settings.auto_exposure && after->position == 0;
        check("v20_opens", hand && automatic && saved && meter_calls() == calls,
              std::format("written={},hand={},automatic={},saved={},calls={}->{}", written, hand, automatic, saved, calls, meter_calls()));
    }

    // ae-timing (on B, automatic, its film constants cached)
    {
        press(Qt::Key_Right);
        const bool b_back = at(1) && loaded().has_value() && cur().auto_exposure;
        check("b_after", b_back);
        std::vector<double> meter_ms, cached_ms;
        // review M1: B was opened again; its preview comes from the loader (I1) or the timing fails
        const bool have = pump_until([&] { return w.ae_preview() != nullptr; }, Clock::now() + std::chrono::seconds(10));
        check("timing", have);
        meters_quiet();
        const uint64_t calls_before_none = meter_calls();   // film None meters 0 EV, and is no metering (P-N4)
        check("meter_none", have && metered("") == 0 && meter_calls() == calls_before_none);
        for (int k = 0; k < 7; ++k) {
            QElapsedTimer t;
            t.start();
            (void)metered(gold);
            meter_ms.push_back(double(t.nsecsElapsed()) / 1e6);
        }
        for (int k = 0; k < 6; ++k) {
            cached_ms.push_back(choose_film(k % 2 == 0 ? portra : gold));
            settle(200);   // its Drag and Release rendered
        }
        // reopened: B again, at once after its Load frame one change to a cached film (its preview from the loader's
        // AE thread, or waited for: review I1, M5)
        press(Qt::Key_Left);
        const bool a_ok = at(0) && loaded().has_value();
        press(Qt::Key_Right);
        const bool b_ok = at(1) && loaded().has_value();
        const bool ready = w.ae_preview() != nullptr;
        const std::string to = w.settings().film == portra ? gold : portra;
        const double reopened_ms = choose_film(to);
        const double want = metered(to);
        const bool reopened = a_ok && b_ok && w.settings().film == to && same_bits(w.settings().ae_ev, want) &&
                              (to != portra || same_bits(want, b_ev)) && own_preview(B);
        check("reopened", reopened, std::format("ev={},want={}", w.settings().ae_ev, want));
        records += std::format(" ae-timing: meter_ms={:.2f} film_change_first_ms={:.2f} film_change_cached_ms={:.2f}"
                               " film_change_reopened_ms={:.2f} reopened_preview={}",
                               median_of(meter_ms), first_ms, median_of(cached_ms), reopened_ms,
                               ready ? "ready" : "waited");
    }

    // stale_ae (review M6): Left to A and, before its PhotoInfo and on_ae reach this thread, Right to B: A's late reports are dropped;
    // B's preview is B's own
    {
        const double b_start = w.history().start().ae_ev;
        press(Qt::Key_Left);
        std::this_thread::sleep_for(std::chrono::milliseconds(150));   // A's reports queued, not yet taken
        press(Qt::Key_Right);
        const bool b_ok = at(1) && loaded().has_value();
        settle(300);
        check("stale_ae", b_ok && own_preview(B) && w.settings() == live(cur()) && same_bits(w.history().start().ae_ev, b_start));
    }

    // meta_start (review I1, P25c-R9): a rating from the strip on a photo with no record (C's record file taken away here, under the test's
    // catalog) makes a record that starts automatic; C opened with the switch on: automatic; Gold 200 chosen: C's own m(Gold 200)
    {
        flush();
        std::error_code ec;
        fs::remove(file_of(C), ec);
        const bool gone = !fs::exists(file_of(C));
        w.filmstrip()->selection().click(2);
        MetaChange m;
        m.rating = 3;
        w.set_meta(m);
        w.filmstrip()->selection().clear();
        flush();
        const std::optional<PhotoRecord> r = on_disk(edits, C);
        const bool rated = r && r->start.auto_exposure && r->start.exposure_ev == 0 && r->start.ae_ev == 0 && r->steps.size() == 1;
        const bool opened = open_at(2) && w.auto_exposure();
        const bool automatic = opened && cur().auto_exposure && w.history().steps() == 1;
        choose_film(gold);
        const double cg = metered(gold);
        const bool own = cur().auto_exposure && cur().film == gold && cg != 0 && cg > -999 && same_bits(cur().ae_ev, cg) && same_bits(slider(), cg);
        check("meta_start", gone && rated && automatic && own,
              std::format("gone={},rated={},automatic={},own={},ev={},want={}", gone, rated, automatic, own, cur().ae_ev, cg));
    }

    // sub_rows (P25c-R3): the small line is "Auto" (no number) only while the shown exposure is a metered value; C is open, automatic, Gold 200
    {
        const bool auto_on = w.auto_exposure() && cur().auto_exposure && cur().ae_ev != 0 && exposure->sub() == QStringLiteral("Auto") &&
                             shows(live(cur()));
        flip("Turn Off");
        const bool off = !w.auto_exposure() && exposure->sub().isEmpty() && shows(live(cur()));
        flip("Turn On");
        choose_film("");
        const bool none = cur().film.empty() && cur().ae_ev == 0 && exposure->sub().isEmpty() && shows(live(cur()));
        choose_film(gold);
        const bool again = cur().auto_exposure && cur().ae_ev != 0 && exposure->sub() == QStringLiteral("Auto");
        QKeyEvent up(QEvent::KeyPress, Qt::Key_Up, Qt::NoModifier);
        QCoreApplication::sendEvent(exposure, &up);
        const bool hand = !cur().auto_exposure && cur().ae_ev == 0 && exposure->sub().isEmpty() && shows(live(cur()));
        check("sub_rows", auto_on && off && none && again && hand,
              std::format("auto_on={},off={},none={},again={},hand={}", auto_on, off, none, again, hand));
    }

    // lang_boxes: the Korean small line and the Korean text of both warning boxes (the English ones are on_text and off_text above)
    {
        const Lang was = language();
        w.adjustments().reset_section("exposure");   // back to automatic: the small line is on again
        set_language(Lang::Ko);
        w.adjustments().retranslate();
        const bool sub = w.auto_exposure() && cur().auto_exposure && exposure->sub() == QString::fromUtf8("자동");
        const size_t off_boxes = flip("끄기");
        const QString off_ko = boxes.empty() ? QString() : boxes.back().text;
        const size_t on_boxes = flip("켜기");
        const QString on_ko = boxes.empty() ? QString() : boxes.back().text;
        const bool ko = off_boxes == 1 && on_boxes == 1 && w.auto_exposure() &&
                        off_ko == QString::fromUtf8("자동 노출이 켜진 상태에서 보정한 사진이 있습니다. 자동 노출을 끄면 노출을 직접 맞추지 않은 사진의 "
                                                    "노출이 0 EV로 돌아가, 그 사진이 달라 보입니다. 노출을 직접 맞춘 사진은 그 값을 지킵니다. 다시 켜면 "
                                                    "다시 잽니다.") &&
                        on_ko == QString::fromUtf8("이 카탈로그에서 이미 보정한 사진이 있습니다. 자동 노출을 켜면 노출을 직접 맞추지 않은 사진마다 잰 값이 "
                                                   "노출 값이 되어, 그 사진이 달라 보입니다. 노출을 직접 맞춘 사진은 그 값을 지킵니다. 다시 끄면 0 EV로 "
                                                   "돌아갑니다.");
        set_language(was);
        w.adjustments().retranslate();
        check("lang_boxes", sub && ko,
              std::format("sub={},off_boxes={},on_boxes={},ko={},off=[{}],on=[{}]", sub, off_boxes, on_boxes, ko,
                          off_ko.toStdString(), on_ko.toStdString()));
    }

    // carry_auto_metered (plan 29 task 2): a carry onto a photo with no record is one step "carry_settings" and is metered as a first open is: A (its record
    // taken away) opens from C (automatic, Gold 200, metered): the step is automatic, Gold 200, ae_ev A's own m(Gold 200) (bits, not C's), the start (film
    // None) automatic with ae_ev 0, the slider A's value; after a flush A's record holds the metered step
    {
        const double c_value = cur().ae_ev;
        flush();
        std::error_code ec;
        fs::remove(file_of(A), ec);
        w.set_carry_step(true);
        const bool opened = open_at(0);
        pump_until([&] { return w.history().steps() == 1 && w.history().step(0).settings.ae_ev != 0; }, Clock::now() + std::chrono::seconds(10));
        settle(200);
        const double a_own = metered(gold);
        const History& h = w.history();
        const bool step = opened && h.steps() == 1 && h.step(0).control == "carry_settings" && h.step(0).settings.film == gold &&
                          h.step(0).settings.auto_exposure && same_bits(h.step(0).settings.ae_ev, a_own) && a_own != 0 && a_own > -999 &&
                          !same_bits(a_own, c_value) && h.start().auto_exposure && h.start().film.empty() && h.start().ae_ev == 0 &&
                          same_bits(slider(), a_own);
        flush();
        const std::optional<PhotoRecord> r = on_disk(edits, A);
        const bool saved = r && r->steps.size() == 1 && r->steps[0].control == "carry_settings" && same_bits(r->steps[0].settings.ae_ev, a_own);
        check("carry_auto_metered", step && saved, std::format("step={},saved={},a_own={},c={}", step, saved, a_own, c_value));
    }

    w.close();
    check("config", config_stamp() == stamp_before);
    check("repairs", auto_invariant_repairs() == repairs_before, std::format("{}->{}", repairs_before, auto_invariant_repairs()));
    const bool written = listing(photo_dir) != listed_before;
    line += written ? " written=WRONG" : " written=0";
    all = all && !written;
    print_line(line + records, o.report);
    return all ? 0 : 1;
}

}  // namespace otaru::app
