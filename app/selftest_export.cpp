#include <QAction>
#include <QKeyEvent>
#include <QLineEdit>
#include <QToolButton>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "app/app_config.hpp"
#include "app/canvas_widget.hpp"
#include "app/controls.hpp"
#include "app/export_dialog.hpp"
#include "app/selftest_export_compat.hpp"
#include "app/export_ui.hpp"
#include "app/main_window.hpp"
#include "app/platform.hpp"
#include "app/selftest.hpp"
#include "app/selftest_util.hpp"
#include "app/widgets.hpp"
#include "app/slider_row.hpp"
#include "app/strings.hpp"
#include "engine/paths.hpp"
#include "export/icc.hpp"
#include "raw/raw_decode.hpp"

namespace otaru::app {

namespace {

double clipped_mean(std::span<const float> px) {   // as the writers see it: clipped to 0..1, NaN -> 0
    double s = 0;
    for (float v : px) s += v > 0 ? std::min(v, 1.0f) : 0.0f;
    return s / double(px.size());
}

std::vector<char> head_of(const std::filesystem::path& p) {   // the first 64 KB
    std::ifstream f(p, std::ios::binary);
    std::vector<char> b(65536);
    f.read(b.data(), std::streamsize(b.size()));
    b.resize(size_t(f.gcount()));
    return b;
}

}  // namespace

// --selftest-export <photo> --out <file> [--tiff] (P6-R9, P7-R4, P7-R13, Review Focus 3 and 4): the app as in normal
// use, shown without activation. Every export below is JPEG 95, or TIFF 16 with --tiff (read back as 48bpp RGB; the
// same checks), made with the I overlay's Info 2 on the canvas (P8-R29: never in the file). A hook reads back every
// full render put on screen (Load, Release, a rendered Export) and keeps its mean (clipped as the writers clip). Means
// are compared within 8-bit rounding (0.5 code); +1 EV moves them by tens.
// 1. After the first film render (settings `before`) it posts an Export of `before` to --out (JPEG 95, as Ctrl+E after
//    the dialog) and at once exposure +1 (`plus`: a drag step, then the let-go). The file: the photo's oriented size,
//    the generated sRGB profile, EXIF Make SONY, Orientation 1, no BodySerialNumber, the `before` mean.
// 2. Once `plus` is on screen (its Release presented): an export to the same path is refused and leaves the file as it
//    was (size, first 64 KB, write time).
// 3. Then an Export of `before` to "<stem>_before<ext>" next to --out, the settings left at `plus`: it must render (not
//    reuse the full output), its file must have the `before` mean, and the full render it shows afterwards must be
//    `plus` again (the Release's mean).
//    replace (P8-R33): 2. is its refusal (the write time kept too); then `plus` to --out with replace: written over (a
//    new write time, the Release's mean, no *.otaru-replace or *.otaru-tmp beside it); then again with --out held open
//    (fix round 1): an error, --out as it was, nothing beside it; then with a "<out>.otaru-replace" made beforehand: an
//    error, --out and that file as they were.
// 4. deactivate (the Task 6 ruling): exposure_ev pressed, its let-go never delivered, a WindowDeactivate sent to the
//    window: the press has ended and Undo works (one step back; Redo restores it).
// 5. views (Review Focus 3): a KeyPress of `\` sent to the canvas, then the 100% action: a View frame, the info line's
//    sentence kept with "No Film" as its film (the status untouched, no notice over it) and Without Film checked; its
//    KeyRelease, then Fit: a View frame, the info line as before (the film's name), unchecked.
//    A `\` sent to the export dialog's File field types there and leaves the view as it is; the View menu's Without
//    Film turns it on and off. won: the same held key with ₩ (0x20A9). modal (M5): `\` pressed, its let-go never
//    delivered (a modal dialog takes it), then the window deactivated as QApplication does it (WindowDeactivate, then
//    ActivationChange): a View frame, the info line as before, Without Film unchecked.
//    space (P10-R23): the screen's settings exported as a ProPhoto RGB TIFF 16-bit to "<stem>_prophoto.tif": rendered,
//    saucecontrol's ProPhoto-v2-micro.icc embedded (export_icc), its mean more than 5 codes from the sRGB render's,
//    the full render shown after it the sRGB `plus` again (0.5 code) and the photo's settings still "sRGB".
//    remember (Task 7c fix round 1): with a scratch "<stem>-app.json" beside --out as config_path and ProPhoto RGB
//    remembered, the export dialog shows sRGB for JPEG, ProPhoto RGB for TIFF; a JPEG export of its choice to
//    "<stem>_remember.jpg" has the sRGB profile and the scratch app.json still says "ProPhoto RGB".
// 6. close_export (Review Focus 4): an Export to "<stem>_closing<ext>" posted and the window closed at once: closed()
//    within 5 s; that file is then absent or reads back at the photo's size, and the folder holds no *.otaru-tmp.
// The five output files, the scratch app.json and the "<out>.otaru-replace" made by `replace` are deleted before
// returning, pass or fail.
// Exit 0 when every check passes, 2 when the photo cannot be loaded, else 1.
int selftest_export(const Options& o) {
    namespace fs = std::filesystem;
    if (o.out.empty()) {
        print_line("selftest-export: usage error: --out missing", o.report);
        return 1;
    }
    const auto beside = [&](const wchar_t* tag) {
        return o.out.parent_path() / (o.out.stem().wstring() + tag + o.out.extension().wstring());
    };
    const fs::path out2 = beside(L"_before"), out3 = beside(L"_closing"), sibling = fs::path(o.out) += ".otaru-replace",
                   out4 = o.out.parent_path() / (o.out.stem().wstring() + L"_prophoto.tif"),
                   out5 = fs::absolute(o.out.parent_path() / (o.out.stem().wstring() + L"_remember.jpg")),
                   out6 = beside(L"_resized"),
                   app_json = o.out.parent_path() / (o.out.stem().wstring() + L"-app.json");   // scratch, never the user's
    for (const fs::path& p : {o.out, out2, out3, sibling, out4, out5, out6, app_json})
        if (fs::exists(p)) {   // never delete a file this run did not write
            print_line("selftest-export: output exists already: " + u8(p), o.report);
            return 1;
        }
    struct Cleanup {   // declared before the window: runs after it is gone and the writer thread has been joined
        std::vector<fs::path> paths;
        ~Cleanup() {
            std::error_code ec;
            for (const fs::path& p : paths) {
                fs::remove(p, ec);
                fs::remove(fs::path(p) += ".otaru-tmp", ec);
            }
        }
    } cleanup{{o.out, out2, out3, sibling, out4, out5, out6, app_json}};
    const auto deadline = Clock::now() + std::chrono::seconds(60);
    std::atomic<double> ref{-1}, ref_plus{-1}, screen{-1};   // means of the Load, Release and Export full renders
    bool film = false;
    int releases = 0, export_frames = 0;
    Clock::time_point last_view{};
    std::wstring error;
    std::optional<ExportDone> done;
    MainWindow w(/*activate=*/false);
    start_on_film(w);   // `\` shows the film off (film None opens the app now: it is disabled then)
    if (!w.start_rendering(o.validate)) {
        print_line("selftest-export: " + narrow(w.status()), o.report);
        w.close();
        return 1;
    }
    w.show();
    w.renderer()->on_full_pixels = [&](JobKind k, std::span<const float> px) {
        (k == JobKind::Load ? ref : k == JobKind::Release ? ref_plus : screen) = clipped_mean(px);
    };
    w.on_frame = [&](const FrameTimes& f) {
        if (f.generation != w.generation()) return;
        if (f.kind == JobKind::Load) film = true;
        if (f.kind == JobKind::Release) ++releases;
        if (f.kind == JobKind::Export) ++export_frames;
        if (f.kind == JobKind::View) last_view = std::max(last_view, f.event);
    };
    w.on_load_error = [&](const std::wstring& text) { error = text; };
    w.on_export = [&](const ExportDone& d) { done = d; };

    const bool ready = pump_until([&] { return w.renderer()->ready(); }, deadline);
    w.open_photo(o.photo);
    if (!ready || !pump_until([&] { return film || !error.empty(); }, deadline)) {
        print_line(!error.empty() ? "selftest-export: load error: " + narrow(error)
                                  : "selftest-export: timeout before the film render: " + narrow(w.status()),
                   o.report);
        w.close();
        return error.empty() ? 1 : 2;
    }

    // P8-R29: every export below runs with Info 2 on the canvas. A guard: the export reads the full output, never the
    // canvas, so it cannot fail today; it catches an export that would one day read the canvas (pre-flight 3 F51).
    w.set_info_overlay(InfoOverlay::Info2);
    // 1. The settings at the post, while a change follows at once.
    const RenderSettings before = w.settings();
    RenderSettings plus = before;
    plus.exposure_ev += 1;
    w.export_to(o.out, o.tiff, 95, before);
    w.settings_changed(plus, Change{"exposure_ev", true});
    w.settings_changed(plus, Change{"exposure_ev"});
    std::string fail;
    if (!pump_until([&] { return done.has_value(); }, deadline)) fail = " timeout (first export)";
    const ExportDone first = done.value_or(ExportDone{});
    if (fail.empty() && !first.error.empty()) fail = " first export failed: " + narrow(first.error);
    Exported e, e2;
    uintmax_t size0 = 0;
    std::vector<char> head0;
    fs::file_time_type time0{};
    if (fail.empty()) {
        try {
            e = read_export(o.out, o.tiff);
            size0 = fs::file_size(o.out);
            head0 = head_of(o.out);
            time0 = fs::last_write_time(o.out);
        } catch (const std::exception& ex) {
            fail = std::string(" read-back failed: ") + ex.what();
        }
    }
    // From here on `plus` is on screen and in the full output: no job is left that renders.
    if (fail.empty() && !pump_until([&] { return releases >= 1; }, deadline)) fail = " timeout (+1 release)";

    // 2. The same path again: refused, the file unchanged.
    std::optional<ExportDone> second, third;
    if (fail.empty()) {
        done.reset();
        w.export_to(o.out, o.tiff, 95, w.settings());
        if (pump_until([&] { return done.has_value(); }, deadline)) second = done;
    }
    std::error_code ec;
    const auto as_first = [&] {   // --out as the first export wrote it: size, first 64 KB, write time
        std::error_code e1, e2;
        return fs::file_size(o.out, e1) == size0 && fs::last_write_time(o.out, e2) == time0 && !e1 && !e2 &&
               head_of(o.out) == head0;
    };
    const bool unchanged = fail.empty() && as_first();
    const bool refused = second && second->error == tr(Str::ErrorExportExists);

    // 3. `before` while `plus` is on screen: rendered, its own pixels, the screen back on `plus` (the Export frame).
    if (fail.empty() && second) {
        done.reset();
        const int frames0 = export_frames;
        w.export_to(out2, o.tiff, 95, before);
        if (pump_until([&] { return done.has_value(); }, deadline)) third = done;
        pump_until([&] { return export_frames > frames0; }, Clock::now() + std::chrono::seconds(5));   // none: reused
        if (third && third->error.empty()) {
            try {
                e2 = read_export(out2, o.tiff);
            } catch (const std::exception& ex) {
                fail = std::string(" read-back failed (third): ") + ex.what();
            }
        }
    }
    const double diff3 = std::abs(e2.mean - ref) * 255, diff_screen = std::abs(screen - ref_plus) * 255;
    const bool third_ok = third && third->error.empty() && third->rendered && diff3 <= 0.5;
    const bool screen_ok = screen >= 0 && ref_plus >= 0 && diff_screen <= 0.5;

    // replace (P8-R33). (a) is 2. above. (b) `plus` (on screen again) to --out with replace: written over, a new write
    // time, the read-back mean `plus`'s (the Release's), nothing left beside it. (d) The same while --out is held open:
    // an error, --out as it was, nothing left beside it. (c) A "<out>.otaru-replace" made beforehand (this run's: the
    // Cleanup removes it): the same export fails, --out and that file as they were.
    std::string replace = "ok";
    double diff4 = -1;
    if (fail.empty()) {
        const auto export_plus = [&] {
            done.reset();
            w.export_to(o.out, o.tiff, 95, w.settings(), /*replace=*/true);
            return pump_until([&] { return done.has_value(); }, deadline) ? done : std::nullopt;
        };
        const auto beside_left = [&] {
            return fs::exists(sibling, ec) || fs::exists(fs::path(sibling) += ".otaru-tmp", ec) ||
                   fs::exists(fs::path(o.out) += ".otaru-tmp", ec);
        };
        // std::filesystem's write times have whole seconds here (MinGW's _wstat64; two runs read the replaced file's
        // time as time0): (b) starts once time0's second has passed.
        pump_until([&] { return fs::file_time_type::clock::now() >= time0 + std::chrono::milliseconds(1100); },
                   deadline);
        const std::optional<ExportDone> b = export_plus();
        try {
            if (b && b->error.empty()) diff4 = std::abs(read_export(o.out, o.tiff).mean - ref_plus) * 255;
        } catch (const std::exception&) {
        }
        if (!b || !b->error.empty()) replace = "WRONG(b: " + (b ? narrow(b->error) : std::string("timeout")) + ")";
        else if (fs::last_write_time(o.out, ec) == time0) replace = "WRONG(b: same write time)";
        else if (diff4 < 0 || diff4 > 0.5) replace = "WRONG(b: mean)";
        else if (beside_left()) replace = "WRONG(b: *.otaru-replace or *.otaru-tmp left)";
        else {
            size0 = fs::file_size(o.out);   // the replaced file is the one (d) and (c) must leave alone
            head0 = head_of(o.out);
            time0 = fs::last_write_time(o.out);
            // (d) (fix round 1, M1) --out held open (std::ifstream: no FILE_SHARE_DELETE, so MoveFileExW fails with
            // error 5, checked by a probe on this PC): replace_file fails, the error is reported, --out is as it was
            // and the writer's own .otaru-replace is gone.
            std::optional<ExportDone> d;
            {
                std::ifstream hold(o.out, std::ios::binary);
                const NoReplace held(o.out.parent_path());
                d = export_plus();
            }
            if (!d) replace = "WRONG(d: timeout)";
            else if (d->error.empty()) replace = "WRONG(d: no error)";
            else if (!as_first() || beside_left()) replace = "WRONG(d: " + narrow(d->error) + ")";
            const std::string made = "not OTARU's";
            std::ofstream(sibling, std::ios::binary) << made;
            const std::optional<ExportDone> c = export_plus();
            std::ifstream in(sibling, std::ios::binary);
            const std::string kept{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
            if (!c || c->error.empty() || kept != made || !as_first())
                replace = replace == "ok" ? "WRONG(c)" : replace + ",WRONG(c)";
        }
    }

    // 4. A press whose let-go is lost to a deactivation (Alt+Tab, a modal dialog over the window) ends there.
    Panel& panel = w.adjustments();
    SliderRow* exposure = panel.slider("exposure_ev");
    const QPointF thumb = exposure->point_at(slider_t(exposure->control(), exposure->value()));
    const size_t position = w.history().position();
    bool deactivate = drive({{exposure, mouse(exposure, QEvent::MouseButtonPress, thumb)}}, deadline) &&
                      panel.dragging() && position > 0;
    QEvent deactivation(QEvent::WindowDeactivate);
    QCoreApplication::sendEvent(&w, &deactivation);
    deactivate = deactivate && !panel.dragging() && w.action(Act::Undo)->isEnabled();
    w.action(Act::Undo)->trigger();
    deactivate = deactivate && w.history().position() + 1 == position;
    w.action(Act::Redo)->trigger();
    deactivate = deactivate && w.history().position() == position;

    // 5. Held `\` (or ₩) at 100 %, then let go and fitted: each draws a View frame within 5 s.
    const auto film_word = [&] { return w.info_line()->sentence().film; };
    // `\` on: the info line keeps its sentence (no notice over it), its film "No Film"
    const auto no_film_line = [&](const std::wstring& status_before) {
        return film_word() == tr(Str::InfoNoFilm) && w.status() == status_before && w.info_line()->shown() != tr(Str::InfoNoFilm);
    };
    const auto view_after = [&](Clock::time_point t) {
        return pump_until([&] { return last_view >= t; }, Clock::now() + std::chrono::seconds(5));
    };
    const auto held = [&](int key) {
        QKeyEvent press(QEvent::KeyPress, key, Qt::NoModifier), release(QEvent::KeyRelease, key, Qt::NoModifier);
        const std::wstring status_before = w.status(), film_before = film_word();
        QImage off_button;
        for (QToolButton* c : w.top_bar()->findChildren<QToolButton*>(Qt::FindDirectChildrenOnly))
            if (c->defaultAction() == w.action(Act::WithoutFilm)) off_button = c->grab().toImage();
        auto t = Clock::now();
        QCoreApplication::sendEvent(w.canvas(), &press);
        w.action(Act::ActualSize)->trigger();
        QToolButton* wf = nullptr;
        for (QToolButton* c : w.top_bar()->findChildren<QToolButton*>(Qt::FindDirectChildrenOnly))
            if (c->defaultAction() == w.action(Act::WithoutFilm)) wf = c;
        const bool on = view_after(t) && no_film_line(status_before) && w.action(Act::WithoutFilm)->isChecked() &&
                        wf && wf->grab().toImage() != off_button;   // `\` held: the button shows the on look too
        t = Clock::now();
        QCoreApplication::sendEvent(w.canvas(), &release);
        w.action(Act::Fit)->trigger();
        return view_after(t) && on && w.status() == status_before && film_word() == film_before &&
               film_before != tr(Str::InfoNoFilm) && !w.action(Act::WithoutFilm)->isChecked();
    };
    const auto typed = [&] {   // P7-R4: the filter acts on this window's widgets only and never takes the key
        OldDialog d(&w, o.photo, fs::absolute(o.out).parent_path() / L"selftest-export-pictures",
                       name_tokens(o.photo, w.settings(), w.exif()), kDefaultTemplate);
        QLineEdit* field = d.findChild<QLineEdit*>(QStringLiteral("template"));
        const QString text = field->text();
        QKeyEvent press(QEvent::KeyPress, Qt::Key_Backslash, Qt::NoModifier, QStringLiteral("\\"));
        QCoreApplication::sendEvent(field, &press);
        return field->text() == text + QStringLiteral("\\") && !w.action(Act::WithoutFilm)->isChecked() &&
               film_word() != tr(Str::InfoNoFilm);
    };
    const auto toggled = [&] {   // the View menu's Without Film: on, then off
        const std::wstring status_before = w.status(), film_before = film_word();
        w.action(Act::WithoutFilm)->trigger();
        const bool on = w.action(Act::WithoutFilm)->isChecked() && no_film_line(status_before);
        w.action(Act::WithoutFilm)->trigger();
        return on && !w.action(Act::WithoutFilm)->isChecked() && w.status() == status_before && film_word() == film_before;
    };
    const auto button = [&] {   // the top bar's `\` button (left of Undo): on a film photo enabled; a click is the action; the canvas shows the film-less render
        QToolButton* b = nullptr;
        for (QToolButton* c : w.top_bar()->findChildren<QToolButton*>(Qt::FindDirectChildrenOnly))
            if (c->defaultAction() == w.action(Act::WithoutFilm)) b = c;
        if (!b || !b->isEnabled()) return false;
        QToolButton* undo = nullptr;
        for (QToolButton* c : w.top_bar()->findChildren<QToolButton*>(Qt::FindDirectChildrenOnly))
            if (c->defaultAction() == w.action(Act::Undo)) undo = c;
        const QImage off_look = b->grab().toImage();
        auto t = Clock::now();
        b->click();
        const bool looks = b->grab().toImage() != off_look;   // on: filled with the accent, the glyph in the contrasting colour
        const bool on = looks && view_after(t) && b->isChecked() && w.action(Act::WithoutFilm)->isChecked() && no_film_line(w.status());
        t = Clock::now();
        b->click();
        return undo && b->x() < undo->x() && on && view_after(t) && !b->isChecked() && !w.action(Act::WithoutFilm)->isChecked();
    };
    const bool views = fail.empty() && held(Qt::Key_Backslash) && typed() && toggled() && button();
    const bool won = fail.empty() && held(0x20A9);
    const auto modal = [&] {   // M5: the `\` let-go lost to a modal dialog; the window's deactivation ends the view
        QKeyEvent press(QEvent::KeyPress, Qt::Key_Backslash, Qt::NoModifier);
        const std::wstring status_before = w.status(), film_before = film_word();
        QCoreApplication::sendEvent(w.canvas(), &press);
        const bool on = w.action(Act::WithoutFilm)->isChecked() && no_film_line(status_before);
        const auto t = Clock::now();
        QEvent deactivate(QEvent::WindowDeactivate), change(QEvent::ActivationChange);
        QCoreApplication::sendEvent(&w, &deactivate);
        QCoreApplication::sendEvent(&w, &change);
        return on && view_after(t) && !w.action(Act::WithoutFilm)->isChecked() && w.status() == status_before &&
               film_word() == film_before;
    };
    const bool modal_ok = fail.empty() && modal();

    // space (P10-R23): the screen's settings (`plus`) exported as a ProPhoto RGB TIFF 16-bit: rendered (the sRGB full
    // output is not reused), saucecontrol's ProPhoto profile in the file, its mean away from the sRGB render's (the
    // encoding followed the space), and the full render shown afterwards `plus` in sRGB again, the photo's settings sRGB.
    std::string space = "WRONG(not run)";
    if (fail.empty()) {
        done.reset();
        screen = -1;
        w.export_to(out4, /*tiff=*/true, 95, w.settings(), false, ExportSpace::ProPhotoRGB);
        pump_until([&] { return done.has_value(); }, Clock::now() + std::chrono::seconds(30));
        pump_until([&] { return screen >= 0; }, Clock::now() + std::chrono::seconds(5));
        try {
            const Exported e4 = done && done->error.empty() ? read_export(out4, true) : Exported{};
            const bool profile = e4.icc == export_icc(ExportSpace::ProPhotoRGB, data_dir() / "icc");
            const double away = std::abs(e4.mean - ref_plus) * 255, back = std::abs(screen - ref_plus) * 255;
            const bool ok4 = done && done->error.empty() && done->rendered && profile && away > 5 && back <= 0.5 &&
                             w.settings().output_space == "sRGB";
            char s[160];
            std::snprintf(s, sizeof s, "%s(profile=%d,away=%.1f codes,screen=%.3f codes)", ok4 ? "ok" : "WRONG",
                          int(profile), away, back);
            space = s;
        } catch (const std::exception& ex) {
            space = std::string("WRONG(") + ex.what() + ")";
        }
    }

    // remember (Task 7c fix round 1): app.json's ProPhoto RGB survives a JPEG export. With a scratch app.json beside
    // --out as config_path and ProPhoto RGB as the remembered space, the dialog made from it shows sRGB for JPEG (the
    // request kept), ProPhoto RGB once TIFF is chosen, sRGB again for JPEG; its choice exported as a JPEG
    // ("<stem>_remember.jpg", export_chosen as after Ctrl+E's dialog): the file has the sRGB profile, the scratch app.json
    // still says "ProPhoto RGB" and so does the window. config_path is emptied again afterwards.
    std::string remember = "WRONG(not run)";
    if (fail.empty()) {
        w.config_path = app_json;
        {
            ExportSettings es = w.export_settings();
            es.space = ExportSpace::ProPhotoRGB;
            w.set_export_settings(es);
        }
        OldDialog d(&w, o.photo, fs::absolute(o.out).parent_path() / L"selftest-export-pictures",
                       name_tokens(o.photo, w.settings(), w.exif()), kDefaultTemplate, w.export_settings().space);
        const bool jpeg_shows_srgb =
            d.choice().space == ExportSpace::sRGB && d.choice().requested == ExportSpace::ProPhotoRGB;
        d.set_tiff(true);
        const bool tiff_shows_prophoto = d.choice().space == ExportSpace::ProPhotoRGB;
        d.set_tiff(false);
        ExportSettings es5 = d.settings();   // the file out5 as folder and name (plan 30 task 4: no File field any more)
        es5.default_path = false, es5.folder = out5.parent_path(), es5.tmpl = out5.stem().wstring();
        d.set_settings(es5);
        ExportChoice c;
        c.settings = d.settings();
        c.watermark = d.watermark();
        c.path = d.target();
        done.reset();
        w.export_chosen(c, w.settings());
        pump_until([&] { return done.has_value(); }, Clock::now() + std::chrono::seconds(30));
        try {
            const bool written = done && done->error.empty() && read_export(out5, false).icc_ok;   // the sRGB profile
            const std::string saved = std::string(colour_name(load_app_config(app_json).export_settings.space));
            const bool ok5 = jpeg_shows_srgb && tiff_shows_prophoto && c.path == out5 && c.settings.format == ImageFormat::Jpeg && written &&
                             saved == "ProPhoto RGB" && w.export_settings().space == ExportSpace::ProPhotoRGB;
            remember = std::string(ok5 ? "ok" : "WRONG") + "(jpeg_srgb=" + (jpeg_shows_srgb ? "1" : "0") +
                       ",tiff_prophoto=" + (tiff_shows_prophoto ? "1" : "0") + ",written=" + (written ? "1" : "0") +
                       ",app.json=" + saved + ")";
        } catch (const std::exception& ex) {
            remember = std::string("WRONG(") + ex.what() + ")";
        }
        w.config_path.clear();
    }

    // 5b. export_resized (plan 15b task 2, P15b-R1): Long Edge 1000 px at 300 ppi in the run's format: the file's long
    // side 1000 and the photo's aspect (the short side as export_size rounds it), 300 DPI read back; the Original
    // export above reads back 300 DPI too (the ppi is the file's DPI in every mode), reported as orig_dpi.
    std::string resized = "WRONG(not run)";
    if (fail.empty()) {
        try {
            const raw::RawInfo ri = raw::read_info(o.photo);
            ExportResize r;
            r.mode = ResizeMode::LongEdge, r.edge = 1000;
            const auto [want_w, want_h] = export_size(ri.width, ri.height, r);
            done.reset();
            w.export_to(out6, o.tiff, 95, w.settings(), false, ExportSpace::sRGB, r);
            pump_until([&] { return done.has_value(); }, Clock::now() + std::chrono::seconds(60));
            const Exported x = read_export(out6, o.tiff);
            // F2: the Original export above carries the ppi (300, the default) as its DPI too
            const bool ok6 = done && done->error.empty() && int(x.w) == want_w && int(x.h) == want_h &&
                             std::max(x.w, x.h) == 1000 && std::abs(x.dpi_x - 300) < 0.5 && std::abs(x.dpi_y - 300) < 0.5 &&
                             std::abs(e.dpi_x - 300) < 0.5 && std::abs(e.dpi_y - 300) < 0.5;
            char buf[160];
            std::snprintf(buf, sizeof buf, "%s(%ux%u dpi=%.1fx%.1f orig_dpi=%.1fx%.1f)", ok6 ? "ok" : "WRONG", x.w, x.h,
                          x.dpi_x, x.dpi_y, e.dpi_x, e.dpi_y);
            resized = buf;
        } catch (const std::exception& ex) {
            resized = std::string("WRONG(") + ex.what() + ")";
        }
    }

    // 6. Close at once after posting an export: done within 5 s, the file whole or absent, no temporary file left.
    constexpr double kCloseLimit = 5000;
    w.export_to(out3, o.tiff, 95, w.settings());
    const auto t_close = Clock::now();
    w.close();
    const double close_ms = ms_of(Clock::now() - t_close);
    const bool closed = w.closed() && close_ms <= kCloseLimit;
    const raw::RawInfo info = raw::read_info(o.photo);
    std::string close_export = "absent";
    if (fs::exists(out3, ec)) {
        try {
            const Exported e3 = read_export(out3, o.tiff);
            close_export = int(e3.w) == info.width && int(e3.h) == info.height ? "written" : "WRONG(size)";
        } catch (const std::exception& ex) {
            close_export = std::string("WRONG(") + ex.what() + ")";
        }
    }
    bool no_tmp = true;
    for (const fs::directory_entry& f : fs::directory_iterator(fs::absolute(o.out).parent_path(), ec))
        if (f.path().extension() == ".otaru-tmp") no_tmp = false;
    if (!no_tmp) close_export += "(WRONG: *.otaru-tmp left)";
    const bool close_ok = closed && no_tmp && close_export.find("WRONG") == std::string::npos;
    if (!closed) fail += " close took " + std::to_string(std::lround(close_ms)) + " ms (limit 5000) or did not finish";

    const double diff_codes = std::abs(e.mean - ref) * 255;
    const bool ok = fail.empty() && int(e.w) == info.width && int(e.h) == info.height && e.icc_ok && e.make == "SONY" &&
                    e.orientation == 1 && !e.serial && diff_codes <= 0.5 && refused && unchanged && third_ok &&
                    screen_ok && replace == "ok" && views && won && modal_ok && deactivate && space.starts_with("ok") &&
                    remember.starts_with("ok") && resized.starts_with("ok") && close_ok;
    const auto okw = [](bool b) { return b ? "ok" : "WRONG"; };
    char line[1536];
    std::snprintf(line, sizeof line,
                  "selftest-export: photo=%s format=%s size=%ux%u (raw %dx%d) icc=%s make=%s orientation=%ld serial=%s "
                  "mean=%.5f ref=%.5f diff=%.3f codes first=%s gpu_ms=%.1f write_ms=%.1f total_ms=%.1f "
                  "second: refused=%s unchanged=%s third: %s mean=%.5f diff=%.3f codes total_ms=%.1f "
                  "screen_after=%.5f plus=%.5f diff=%.3f codes replace=%s diff=%.3f codes views=%s won=%s modal=%s "
                  "deactivate=%s space=%s remember=%s resized=%s close_export=%s%s%s",
                  u8(o.photo.filename()).c_str(), o.tiff ? "tiff16" : "jpeg95", e.w, e.h, info.width, info.height,
                  e.icc_ok ? "ok" : "WRONG", e.make.c_str(), e.orientation, e.serial ? "PRESENT" : "none", e.mean,
                  ref.load(), diff_codes, first.rendered ? "render" : "reuse", first.gpu_ms, first.write_ms,
                  first.total_ms, refused ? "yes" : "NO", unchanged ? "yes" : "NO",
                  third ? (third->rendered ? "render" : "REUSE") : "NONE", e2.mean, diff3,
                  third ? third->total_ms : 0.0, screen.load(), ref_plus.load(), diff_screen, replace.c_str(), diff4,
                  okw(views), okw(won),
                  okw(modal_ok), okw(deactivate), space.c_str(), remember.c_str(), resized.c_str(), close_export.c_str(), fail.c_str(),
                  ok ? "" : " WRONG");
    print_line(line, o.report);
    return ok ? 0 : 1;
}

}  // namespace otaru::app
