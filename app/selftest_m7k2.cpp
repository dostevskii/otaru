#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QFont>
#include <QImage>
#include <QKeyEvent>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QScrollArea>
#include <QSlider>
#include <QSpinBox>
#include <QToolButton>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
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
#include "app/point_color_panel.hpp"
#include "app/qtr.hpp"
#include "app/selftest.hpp"
#include "app/selftest_util.hpp"
#include "app/slider_row.hpp"
#include "app/watermark.hpp"

namespace otaru::app {

namespace fs = std::filesystem;

namespace {
constexpr const char* kPhoto = "Canon_EOS_6D_Mark_II_RAW_32.CR2";   // 6264 x 4180

void set_keep_grain(MainWindow& w, bool on) {   // plan 30 task 1: Keep grain size is a field of the window's export settings
    ExportSettings es = w.export_settings();
    es.keep_grain = on;
    w.set_export_settings(es);
}

uint64_t fnv(const void* p, size_t n, uint64_t h = 1469598103934665603ull) {
    const auto* b = static_cast<const unsigned char*>(p);
    for (size_t i = 0; i < n; ++i) h = (h ^ b[i]) * 1099511628211ull;
    return h;
}
std::vector<char> bytes_of(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}
// every file under d, name and content: the record bytes (not the write times, a Ctrl+Z / Ctrl+Y of the test saves the same bytes again)
std::string tree_names(const fs::path& d) {   // each file: name, size, content hash (to see which one changed)
    std::string r;
    std::error_code ec;
    for (const auto& e : fs::recursive_directory_iterator(d, ec))
        if (e.is_regular_file(ec)) {
            const std::vector<char> b = bytes_of(e.path());
            r += " " + e.path().filename().string() + ":" + std::to_string(b.size()) + ":" + std::to_string(fnv(b.data(), b.size()) % 100000);
        }
    return r;
}
// plan 16b task 4: a white "OTARU" mark with a rule under it on transparent (made here; no file of the owner's), 720 x 220, saved to `file`
fs::path make_mark_png(const fs::path& file) {
    QImage img(720, 220, QImage::Format_RGBA8888);
    img.fill(Qt::transparent);
    QPainter p(&img);
    p.setRenderHint(QPainter::Antialiasing);
    QFont f;
    f.setPixelSize(150), f.setBold(true), f.setLetterSpacing(QFont::AbsoluteSpacing, 14);
    p.setFont(f);
    p.setPen(Qt::white);
    p.drawText(QRect(0, 0, 720, 180), Qt::AlignCenter, QStringLiteral("OTARU"));
    p.fillRect(QRect(40, 190, 640, 8), Qt::white);
    p.end();
    img.save(QString::fromStdWString(file.wstring()));
    return file;
}
void mouse_event(QWidget* wd, QEvent::Type t, QPointF p) {   // an in-process Qt event, no OS input
    QMouseEvent e(t, p, wd->mapToGlobal(p), t == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
                  t == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(wd, &e);
}
uint64_t tree_hash(const fs::path& d) {
    std::vector<fs::path> files;
    std::error_code ec;
    for (const auto& e : fs::recursive_directory_iterator(d, ec))
        if (e.is_regular_file(ec) && e.path().extension() == ".json") files.push_back(e.path());   // the records and the catalog lists (not the thumbnail cache)
    std::sort(files.begin(), files.end());
    uint64_t h = 1469598103934665603ull;
    for (const fs::path& f : files) {
        const std::string n = u8(f.lexically_relative(d));
        h = fnv(n.data(), n.size(), h);
        const std::vector<char> b = bytes_of(f);
        h = fnv(b.data(), b.size(), h);
    }
    return h;
}
}  // namespace

// --selftest-m7k2 <CC0 folder> --data-dir <d> (plan 16b task 3, P16b-R19, R20; Review Focus 1, 2, 4): the export path on the real
// window. One photo (Canon EOS 6D Mark II, 6264 x 4180), a test catalog, every export a TIFF 16-bit under the build tree (read back and
// deleted as it goes). A hook hashes every full render shown, the Navigator and the scope counts.
// - m7k2_identity: Original with no watermark is the reference; a watermark set with opacity 0 writes the same samples;
// - m7k2_enlarge (R20): Resize to Fit Long Edge 7500 enlarges the finished picture: 7500 x 5004 px, the ICC, EXIF Make, Orientation and DPI of the
//   reference, every sample inside the reference's own range (clamped), the info line "Saved"; the watermark on top of it is at the final size;
// - m7k2_restore: Ctrl+Z, Ctrl+Y (a Release of the same settings) after the exports: the same frame hash, Navigator hash, scope counts and
//   device_now_mib (+-1 %); the History steps and position and the catalog's files are as before every export;
// - m7k2_enlarge_crop: 0.6 x 0.5 crop + 5 degrees + 35 mm border + date stamp enlarged 2x: the expected size, and the same samples with crop mode on;
// - m7k2_wm_crop: a watermark on a 0.6 x 0.5 crop + 5 degrees + 35 mm border + stamp export, laid at the size the file really has;
// - m7k2_too_large: Long Edge 100000: refused on the info line (ErrorExportTooLarge), no job, no file;
// - m7k2_fail: the hook throws in the writer: the error on the info line, no file, the screen as before, the next Original export the reference;
// - m7k2_watermark (R19): a PNG made here (400 x 100, its left 50 columns transparent) at 1:1 in the bottom right: inside the box white where
//   opaque and the reference where transparent, outside it the reference sample for sample (no film colour, grain or halation); the same with
//   exposure +1 behind it: the opaque pixels are identical (no exposure reaches it); a missing PNG: no file, "Cannot read the watermark image".
// - m7k2_keep_grain (plan 16b task 3b): Long Edge half the photo's with "Keep grain size" off (the plain reduce) and on (another picture, the
//   same picture); grain off with it on: the plain reduce's samples; the screen, device memory, History and records as before; the Original /
//   off / enlarged samples' FNV equal to cca852d's.
// - m7k2_dialog (plan 16b task 4): the export dialog over the window with the Navigator's picture: the PNG dragged to the bottom middle (the guide shows),
//   its handle dragged, opacity and Keep grain size changed; the History, records and the window's remembered watermark as before.
//   --pictures <dir>: the dialog's window pictures (the watermark laid on the photo, the guide showing) instead of the checks.
// - config: the user's app.json, edits\, cache\thumbs\, Documents\OTARU and the CC0 folder untouched.
// Exit 0 when every check passes, else 1.
int selftest_m7k2(const Options& o) {
    if (o.data_dir.empty() || o.photo.empty()) {
        print_line("selftest-m7k2: usage error: --selftest-m7k2 <CC0 folder> --data-dir <d>", o.report);
        return 1;
    }
    const fs::path a = normal_path(o.data_dir), parent = a.parent_path(), root = build_root(), cc0 = normal_path(o.photo);
    const std::wstring stem = a.stem().wstring();
    const fs::path app_json = parent / (stem + L"-app.json"), outdir = parent / (stem + L"-out"), photo = cc0 / (o.measure && !o.current.empty() ? o.current : fs::path(kPhoto));
    if (!fs::is_regular_file(photo)) {
        print_line("selftest-m7k2: not a CC0 sample: " + u8(photo), o.report);
        return 1;
    }
    {
        std::vector<fs::path> args{o.photo};
        if (const fs::path def = default_catalog_path(documents_folder()); !def.empty()) args.push_back(def);
        if (const std::string why = catalog_dir_refusal(a, root, args); !why.empty()) {
            print_line("selftest-m7k2: data-dir refused: " + why, o.report);
            return 1;
        }
        if (!wide(outdir).starts_with(wide(root))) {
            print_line("selftest-m7k2: the output folder is not under the build tree", o.report);
            return 1;
        }
    }
    const auto tidy = [&] {
        clean_data_dir(a, root);
        std::error_code ec;
        fs::remove(app_json, ec);
        fs::remove_all(outdir, ec);
    };
    tidy();
    fs::create_directories(outdir);
    const auto cc0_before = listing(cc0);
    const auto stamp_before = config_stamp();
    const auto deadline = Clock::now() + std::chrono::seconds(850);
    std::string line = "selftest-m7k2:";
    bool all = true;
    const auto check = [&](const char* name, bool ok, const std::string& why = {}) {
        line += std::string(" ") + name + (ok ? "=ok" : why.empty() ? "=WRONG" : "=WRONG(" + why + ")");
        all = all && ok;
        print_line(std::string("selftest-m7k2: ") + name + (ok ? " ok" : " WRONG " + why), o.report);
    };
    struct Why {
        std::string s;
        void operator()(const char* part, bool ok) {
            if (!ok) s += std::string(s.empty() ? "" : ",") + part;
        }
    };

    std::vector<FrameTimes> seen;
    size_t errors = 0;
    uint64_t frame_hash = 0, nav_hash = 0, scope_hash = 0;   // the last full render shown, Navigator, scope counts
    std::optional<ExportDone> done;
    MainWindow w(/*activate=*/false);
    w.config_path = app_json;
    w.show_box = [](QMessageBox&) {};
    w.on_load_error = [&](const std::wstring&) { ++errors; };
    start_on_film(w);
    if (!w.open_catalog(a, true) || !w.start_rendering(o.validate)) {
        print_line("selftest-m7k2: " + (w.catalog() ? narrow(w.status()) : "catalog: " + narrow(w.catalog_problem())), o.report);
        w.close();
        tidy();
        return 1;
    }
    w.on_frame = [&seen](const FrameTimes& f) { seen.push_back(f); };
    NavImage last_nav;   // the Navigator's picture: the export dialog's preview shows it
    w.on_navigator = [&](const NavImage& n) { nav_hash = fnv(n.bgra.data(), n.bgra.size() * 4), last_nav = n; };
    w.on_scope = [&](const ScopeData& s) { scope_hash = fnv(s.counts.data(), s.counts.size() * 4); };
    w.on_export = [&](const ExportDone& d) { done = d; };
    w.show();
    cover_work_area(w);
    w.renderer()->on_full_pixels = [&](JobKind k, std::span<const float> px) {
        if (k == JobKind::Load || k == JobKind::Release || k == JobKind::Export) frame_hash = fnv(px.data(), px.size_bytes());
    };
    if (!pump_until([&] { return w.renderer()->ready(); }, deadline)) {
        print_line("selftest-m7k2: not ready", o.report);
        w.close();
        tidy();
        return 1;
    }
    w.import_files({photo});
    const auto idle = [&] {   // no new frame for 700 ms
        const auto stop = Clock::now() + std::chrono::seconds(90);
        for (;;) {
            const size_t n = seen.size();
            settle(700);
            if (seen.size() == n) return true;
            if (Clock::now() > stop) return false;
        }
    };
    const auto first_load = [&] {
        const uint64_t g = w.generation();
        return pump_until([&] { return std::any_of(seen.begin(), seen.end(), [&](const FrameTimes& f) { return f.generation == g && f.kind == JobKind::Load; }) && w.adjustments().photo().has_value(); },
                          Clock::now() + std::chrono::seconds(90));
    };
    if (w.source().photos.size() != 1) {
        print_line("selftest-m7k2: the photo was not imported", o.report);
        w.close();
        tidy();
        return 1;
    }
    w.show_index(0);
    if (!first_load() || !idle()) {
        print_line("selftest-m7k2: the photo did not load", o.report);
        w.close();
        tidy();
        return 1;
    }

    const QImage nav = last_nav.width > 0 ? QImage(reinterpret_cast<const uchar*>(last_nav.bgra.data()), last_nav.width, last_nav.height, QImage::Format_RGB32).copy() : QImage();

    // --pictures <dir>: the export dialog's pictures (plan 16b task 4), no checks: the watermark laid on the photo's Navigator picture, then
    // the PNG held in a drag with the centre guide showing. The dialog's size in device px is printed (it has to fit a 1080 px high screen at 150 %).
    if (!o.pictures.empty()) {
        std::error_code pec;
        fs::create_directories(o.pictures, pec);
        const std::string tag = std::string(language() == Lang::Ko ? "ko" : "en") + "-" + o.theme;
        const auto name = [&](const char* what) {
            return QString::fromStdWString((o.pictures / (L"2026-12-04_window_export-dialog-" + widen(std::string(what) + "-" + tag) + L"_plan16b-task4.png")).wstring());
        };
        ExportWatermark wm;
        wm.image = make_mark_png(outdir / "mark_pic.png"), wm.pos = WmPos::BottomRight, wm.x = 0.03, wm.y = 0.05, wm.size = 0.3, wm.opacity = 85;
        ExportResize rz;
        rz.mode = ResizeMode::LongEdge, rz.edge = 2400;   // a reduce: Keep grain size is on and enabled
        OldDialog d(&w, photo, outdir / "pictures", name_tokens(photo, w.settings(), w.exif()), kDefaultTemplate, ExportSpace::sRGB, rz,
                       w.photo_size().width(), w.photo_size().height(), wm, true, nav);
        if (auto* toggle = d.findChild<QAbstractButton*>(QStringLiteral("wm_toggle"))) toggle->click();   // plan 29 task 3: the Watermark block opens closed; the pictures show it open
        d.show();
        settle(400);
        QWidget* pv = d.findChild<QWidget*>(QStringLiteral("wm_preview"));
        bool ok = pv && d.grab().save(name("watermark"));
        if (pv) {
            const ExportWatermark c = d.choice().watermark;
            const auto sz = export_size(w.photo_size().width(), w.photo_size().height(), rz);
            const PxSize frame{sz.first, sz.second};
            const PxSize mk = watermark_px(c.size, PxSize{720, 220}, frame);
            const PxRect r = watermark_rect(c, mk, frame);
            const double kf = double(frame.w) / pv->width();
            const QPointF centre((r.x + r.w / 2.0) / kf, (r.y + r.h / 2.0) / kf);
            mouse_event(pv, QEvent::MouseButtonPress, centre);
            mouse_event(pv, QEvent::MouseMove, QPointF(pv->width() / 2.0 + 1, pv->height() * 0.45));
            settle(100);
            ok = d.grab().save(name("guide")) && ok;
            mouse_event(pv, QEvent::MouseButtonRelease, QPointF(pv->width() / 2.0 + 1, pv->height() * 0.45));
        }
        // plan 16b task 4c (P16b-R23): the Print section with print_exposure dragged to the right (brighter), its dot right of the middle
        if (SliderRow* pe = w.adjustments().slider("print_exposure")) {
            for (QWidget* a = pe->parentWidget(); a; a = a->parentWidget())
                if (auto* sa = qobject_cast<QScrollArea*>(a)) sa->ensureWidgetVisible(pe, 0, 120);
            settle(200);
            const double t0 = pe->track_t(pe->value());
            mouse_event(pe, QEvent::MouseButtonPress, pe->point_at(t0));
            for (int i = 1; i <= 10; ++i) mouse_event(pe, QEvent::MouseMove, pe->point_at(t0 + 0.28 * i / 10));
            mouse_event(pe, QEvent::MouseButtonRelease, pe->point_at(t0 + 0.28));
            idle();
            const QRect rows(pe->mapTo(w.right_panel(), QPoint(0, -70)), QSize(pe->width(), 70 + 3 * pe->height() + 12));
            ok = w.right_panel()->grab(rows).save(QString::fromStdWString((o.pictures / (L"2026-12-05_window_print-exposure-" + widen(tag) + L"_plan16b-task4c.png")).wstring())) && ok;
        }
        print_line(std::format("selftest-m7k2: pictures {}; the dialog is {} x {} logical px, {:.0f} x {:.0f} at dpr {:.2f}", ok ? "ok" : "FAILED", d.width(), d.height(),
                               d.width() * d.devicePixelRatioF(), d.height() * d.devicePixelRatioF(), d.devicePixelRatioF()), o.report);
        d.close();
        w.close();
        tidy();
        return ok ? 0 : 1;
    }

    // one Release of the same settings (the exposure step undone and done again) and what the screen then holds
    uint64_t files0 = 0;   // the records' and lists' bytes: what an export must leave as they are
    struct Screen {
        uint64_t frame = 0, nav = 0, scope = 0;
        double device_mib = 0;
    };
    const auto key = [&](QKeyCombination k) {
        send_key(w, k);
        settle(60);
    };
    const auto release_now = [&]() -> Screen {
        key(Qt::CTRL | Qt::Key_Z);
        idle();
        key(Qt::CTRL | Qt::Key_Y);
        idle();
        settle(600);
        files0 = tree_hash(a);   // Ctrl+Z / Ctrl+Y save the record again (the test's own edit, not an export): the base for what follows
        return {frame_hash, nav_hash, scope_hash, w.renderer()->gpu_stats().device_now_mib};
    };
    RenderSettings s1 = w.settings();   // one exposure step, so Ctrl+Z / Ctrl+Y is a Release of s1
    s1.exposure_ev = 0.3;
    w.settings_changed(s1, Change{"exposure_ev", true});
    w.settings_changed(s1, Change{"exposure_ev"});
    idle();
    const Screen base_screen = {frame_hash, nav_hash, scope_hash, w.renderer()->gpu_stats().device_now_mib};
    const size_t steps0 = w.history().steps(), pos0 = w.history().position();
    settle(600);   // the record is saved
    files0 = tree_hash(a);
    const std::string names0 = tree_names(a);
    const auto steps_ok = [&] {
        const bool ok = w.history().steps() == steps0 && w.history().position() == pos0 && tree_hash(a) == files0;
        if (!ok) print_line(std::format("selftest-m7k2: history differs: steps {} vs {}, position {} vs {}, files {}", w.history().steps(), steps0,
                                        w.history().position(), pos0, tree_hash(a) == files0 ? "same" : "changed"), o.report), print_line("  before:" + names0 + " | now:" + tree_names(a), o.report);
        return ok;
    };

    // an export to outdir/<name>.tif; the TIFF's samples (deleted) or empty; ExportDone in `got`
    ExportDone got;
    const auto do_export = [&](const char* name, const RenderSettings& s, const ExportResize& r, const ExportWatermark& wm,
                               std::vector<uint16_t>* samples, unsigned* pw, unsigned* ph, Exported* info = nullptr) {
        const fs::path f = outdir / (std::string(name) + ".tif");
        done.reset();
        w.export_to(f, /*tiff=*/true, 95, s, false, ExportSpace::sRGB, r, wm);
        const bool finished = pump_until([&] { return done.has_value(); }, deadline);
        got = done.value_or(ExportDone{});
        idle();
        std::vector<uint16_t> v;
        if (finished && got.error.empty() && fs::exists(f)) {
            unsigned ww = 0, hh = 0;
            if (info) *info = read_export(f, true);
            v = read_tiff16(f, ww, hh);
            if (pw) *pw = ww;
            if (ph) *ph = hh;
            if (samples) *samples = std::move(v);
            std::error_code ec;
            fs::remove(f, ec);
        }
        return finished && got.error.empty();
    };
    const RenderSettings s = w.settings();
    const QSize ps = w.photo_size();
    const ExportResize original;
    if (o.measure) {   // plan 16b task 6: export times, JPEG (no 16-bit TIFF of 100 MP); --current <file name> picks the photo. No checks.
        const int longside = std::max(ps.width(), ps.height());
        const auto timed = [&](const char* name, const ExportResize& r, bool keep) {
            const auto sz = export_size(ps.width(), ps.height(), r);
            if (!export_size_allowed(ps.width(), ps.height(), sz)) {
                print_line(std::format("selftest-m7k2: measure {} size={}x{} refused", name, sz.first, sz.second), o.report);
                return;
            }
            set_keep_grain(w, keep);
            done.reset();
            const fs::path f = outdir / (std::string(name) + ".jpg");
            const auto t0 = Clock::now();
            w.export_to(f, /*tiff=*/false, 95, s, false, ExportSpace::sRGB, r, {});
            const bool fin = pump_until([&] { return done.has_value(); }, deadline);
            const ExportDone d = done.value_or(ExportDone{});
            print_line(std::format("selftest-m7k2: measure {} size={}x{} keep={} finished={} error={} rendered={} gpu_ms={:.1f} write_ms={:.1f} total_ms={:.1f} wall_ms={:.1f} peak_working_set_mib={:.1f} peak_commit_mib={:.1f}",
                                   name, sz.first, sz.second, keep, fin, d.error.empty() ? "none" : "yes", d.rendered, d.gpu_ms, d.write_ms, d.total_ms, ms_of(Clock::now() - t0), peak_working_set_mib(), peak_commit_mib()), o.report);
            idle();
            std::error_code rec;
            fs::remove(f, rec);
        };
        print_line(std::format("selftest-m7k2: measure photo={} {}x{} peak_working_set_mib={:.1f} peak_commit_mib={:.1f}", u8(photo.filename()), ps.width(), ps.height(), peak_working_set_mib(), peak_commit_mib()), o.report);
        ExportResize r;
        r.mode = ResizeMode::LongEdge;
        r.edge = longside;
        timed("original_warm", r, true);
        timed("original", r, true);
        r.edge = 2 * longside;   // 2x; when the 250 MP limit refuses it, the largest the limit allows
        while (!export_size_allowed(ps.width(), ps.height(), export_size(ps.width(), ps.height(), r))) r.edge -= 50;
        timed("enlarge", r, true);
        r.edge = longside / 2;
        timed("keep_off", r, false);
        timed("keep_on", r, true);
        w.close();
        tidy();
        return 0;
    }
    std::vector<uint16_t> ref;
    unsigned rw = 0, rh = 0;
    Exported ref_info;
    const bool ref_ok = do_export("ref", s, original, {}, &ref, &rw, &rh, &ref_info);
    check("reference", ref_ok && rw == unsigned(ps.width()) && rh == unsigned(ps.height()) && steps_ok(), ref_ok ? "" : narrow(got.error));
    if (!ref_ok) {
        print_line(line + " FAIL", o.report);
        w.close();
        tidy();
        return 1;
    }

    // ---- m7k2_identity
    {
        Why why;
        std::vector<uint16_t> v;
        unsigned x = 0, y = 0;
        ExportWatermark off;
        off.image = outdir / "unused.png";   // set but at 0 %: nothing is read, nothing drawn
        off.opacity = 0;
        const bool ok = do_export("wm_opacity0", s, original, off, &v, &x, &y);
        why("wm_opacity0", ok && x == rw && y == rh && v == ref);
        why("history", steps_ok());
        check("m7k2_identity", why.s.empty(), why.s);
    }

    // ---- m7k2_enlarge (R20) and the watermark on its final size (R19)
    Screen after;
    uint64_t enlarge_hash = 0;   // task 3b: printed with m7k2_keep_grain's hashes
    {
        Why why;
        std::vector<uint16_t> v;
        unsigned x = 0, y = 0;
        Exported info;
        ExportResize lr;
        lr.mode = ResizeMode::LongEdge, lr.edge = 7500;
        const auto want = export_size(ps.width(), ps.height(), lr);
        const bool ok = do_export("enlarge", s, lr, {}, &v, &x, &y, &info);
        enlarge_hash = fnv(v.data(), v.size() * sizeof(uint16_t));
        why("done", ok);
        why("size", x == unsigned(want.first) && y == unsigned(want.second) && want.first == 7500);
        why("meta", info.icc_ok == ref_info.icc_ok && info.make == ref_info.make && info.orientation == ref_info.orientation &&
                        info.dpi_x == ref_info.dpi_x && info.dpi_y == ref_info.dpi_y);
        why("saved", w.status().starts_with(tr(Str::StatusSaved)));
        const auto [lo, hi] = std::minmax_element(ref.begin(), ref.end());
        bool clamped = ok;
        for (const uint16_t q : v) clamped = clamped && q >= *lo && q <= *hi;   // the filter does not ring past the picture's own range
        why("clamped", clamped);
        {   // content (not only size and range): at a few thousand points the enlarged picture is the 1x picture seen at the right place. The
            // reference here is a plain bilinear read of the 1x export at source coordinate (o + 0.5) n / m - 0.5; the shifted one is the same read half
            // a pixel off. Lanczos is not bilinear, so the right phase has to be clearly nearer, not equal; a wrong kernel, a shift or garbage is not.
            const auto at16 = [&](const std::vector<uint16_t>& img, unsigned w, double fx, double fy, int c) {
                const int x0 = int(std::floor(fx)), y0 = int(std::floor(fy));
                const double ax = fx - x0, ay = fy - y0;
                const auto s = [&](int xx, int yy) { return double(img[(size_t(std::clamp(yy, 0, int(rh) - 1)) * w + size_t(std::clamp(xx, 0, int(w) - 1))) * 3 + size_t(c)]); };
                return (1 - ay) * ((1 - ax) * s(x0, y0) + ax * s(x0 + 1, y0)) + ay * ((1 - ax) * s(x0, y0 + 1) + ax * s(x0 + 1, y0 + 1));
            };
            double d0 = 0, d_shift = 0;
            int n = 0;
            for (unsigned vy = 40; vy + 40 < y; vy += 53)
                for (unsigned ux = 40; ux + 40 < x; ux += 61) {
                    const double fx = (ux + 0.5) * double(rw) / x - 0.5, fy = (vy + 0.5) * double(rh) / y - 0.5;
                    for (int c = 0; c < 3; ++c) {
                        const double got_v = v[(size_t(vy) * x + ux) * 3 + size_t(c)];
                        d0 += std::abs(got_v - at16(ref, rw, fx, fy, c));
                        d_shift += std::abs(got_v - at16(ref, rw, fx + 0.5, fy + 0.5, c));
                        ++n;
                    }
                }
            d0 /= n * 65535.0, d_shift /= n * 65535.0;
            why("content", n > 1000 && d0 < 0.02 && d0 < 0.8 * d_shift);
            if (!(n > 1000 && d0 < 0.02 && d0 < 0.8 * d_shift)) print_line(std::format("selftest-m7k2: content: mean |diff| right phase {:.5f}, half a pixel off {:.5f}, n {}", d0, d_shift, n), o.report);
        }
        ExportWatermark wm;
        wm.image = outdir / "mark.png";
        QImage png(400, 100, QImage::Format_ARGB32);
        png.fill(qRgba(255, 255, 255, 255));
        for (int yy = 0; yy < 100; ++yy)
            for (int xx = 0; xx < 50; ++xx) png.setPixel(xx, yy, qRgba(0, 0, 0, 0));
        png.save(QString::fromStdWString(wm.image.wstring()), "PNG");
        wm.size = 400.0 / 4180;
        const bool ok2 = do_export("enlarge_wm", s, lr, wm, &v, &x, &y);
        const PxSize fin{int(x), int(y)};
        why("wm_size", ok2 && x == unsigned(want.first));
        const PxSize mark = watermark_px(wm.size, {400, 100}, fin);
        const PxRect box = watermark_rect(wm, mark, fin);
        const size_t px = (size_t(box.y + box.h / 2) * x + size_t(box.x + box.w * 3 / 4)) * 3;
        why("wm_on_final", ok2 && px + 2 < v.size() && v[px] == 65535 && v[px + 1] == 65535 && v[px + 2] == 65535);
        why("history", steps_ok());
        check("m7k2_enlarge", why.s.empty(), why.s);
        after = release_now();
    }
    // ---- m7k2_restore
    {
        Why why;
        why("frame", after.frame == base_screen.frame);
        why("navigator", after.nav == base_screen.nav);
        why("scope", after.scope == base_screen.scope);
        why("device", base_screen.device_mib > 0 && std::abs(after.device_mib - base_screen.device_mib) <= 0.01 * base_screen.device_mib);
        why("history", steps_ok());
        check("m7k2_restore", why.s.empty(), why.s + (why.s.empty() ? "" : std::format(" mib {:.1f} vs {:.1f}", after.device_mib, base_screen.device_mib)));
    }
    // ---- m7k2_enlarge_crop
    {
        Why why;
        RenderSettings c = s;
        c.geometry.w = 0.6, c.geometry.h = 0.5, c.geometry.angle = 5;
        c.marks.border.style = "film35";
        c.marks.stamp.active = true;
        const PxSize crop = geometry_size(ps.width(), ps.height(), c.geometry);
        ExportResize z;
        z.mode = ResizeMode::LongEdge, z.edge = 2.0 * std::max(crop.w, crop.h);   // of the whole file, the strip around the photo included
        const auto work = framed_export_size(crop.w, crop.h, z, c.marks.border, c.film).file;
        std::vector<uint16_t> v1, v2;
        unsigned x = 0, y = 0, x2 = 0, y2 = 0;
        why("first", do_export("crop1", c, z, {}, &v1, &x, &y) && x == unsigned(work.first) && y == unsigned(work.second) &&
                         std::abs(std::max(work.first, work.second) - 2 * std::max(crop.w, crop.h)) <= 3);   // framed_export_size: a strip grows 1 or 3 px at a time
        w.set_crop_mode(true);
        idle();
        why("crop_mode", do_export("crop2", c, z, {}, &v2, &x2, &y2) && x2 == x && y2 == y && v1 == v2);
        w.set_crop_mode(false);
        idle();
        why("history", steps_ok());
        check("m7k2_enlarge_crop", why.s.empty(), why.s);
    }
    // ---- m7k2_wm_crop (fix round 1, I4): a watermark on a cropped, straightened, bordered, stamped export: the layer is made for the size the file really has
    {
        Why why;
        RenderSettings c = s;
        c.geometry.w = 0.6, c.geometry.h = 0.5, c.geometry.angle = 5;
        c.marks.border.style = "film35";
        c.marks.stamp.active = true;
        ExportWatermark wm;
        wm.image = outdir / "mark.png";   // 400 x 100, the left 50 columns transparent
        wm.pos = WmPos::BottomRight;
        wm.x = 0.03, wm.y = 0.04;
        wm.size = 0.2;
        std::vector<uint16_t> v;
        unsigned x = 0, y = 0;
        const bool ok = do_export("wm_crop", c, original, wm, &v, &x, &y);
        why("done", ok && x > 0 && y > 0);
        const PxSize crop = geometry_size(ps.width(), ps.height(), c.geometry);
        const auto [fw, fh] = bordered_size(crop.w, crop.h, c.marks.border, c.film);
        why("size", x == unsigned(fw) && y == unsigned(fh) && fw > crop.w && fh > crop.h);
        const PxSize fin{int(x), int(y)};
        const PxRect box = watermark_rect(wm, watermark_px(wm.size, {400, 100}, fin), fin);
        const size_t px = (size_t(box.y + box.h / 2) * x + size_t(box.x + box.w * 3 / 4)) * 3;
        why("mark_on_file", ok && box.x >= 0 && box.y >= 0 && px + 2 < v.size() && v[px] == 65535 && v[px + 1] == 65535 && v[px + 2] == 65535);
        why("history", steps_ok());
        check("m7k2_wm_crop", why.s.empty(), why.s);
    }
    // ---- m7k2_too_large
    {
        Why why;
        ExportResize z;
        z.mode = ResizeMode::LongEdge, z.edge = 100000;
        done.reset();
        w.export_to(outdir / "big.tif", true, 95, s, false, ExportSpace::sRGB, z, {});
        why("status", w.status() == tr(Str::ErrorExportTooLarge));
        settle(300);
        why("no_job", !done.has_value() && !fs::exists(outdir / "big.tif"));
        check("m7k2_too_large", why.s.empty(), why.s);
    }
    // ---- m7k2_fail
    {
        Why why;
        w.renderer()->fail_next_export_for_test();
        const bool ok = do_export("fail", s, original, {}, nullptr, nullptr, nullptr);
        why("error", !ok && !got.error.empty() && w.status().find(got.error) != std::wstring::npos);
        why("no_file", !fs::exists(outdir / "fail.tif") && !fs::exists(outdir / "fail.tif.otaru-tmp"));
        const Screen again = release_now();
        why("screen", again.frame == base_screen.frame && again.nav == base_screen.nav && again.scope == base_screen.scope);
        std::vector<uint16_t> v;
        unsigned x = 0, y = 0;
        why("next_export", do_export("after_fail", s, original, {}, &v, &x, &y) && x == rw && y == rh && v == ref);
        why("history", steps_ok());
        check("m7k2_fail", why.s.empty(), why.s);
    }
    // ---- m7k2_watermark (R19)
    {
        Why why;
        ExportWatermark wm;
        wm.image = outdir / "mark.png";   // written above: 400 x 100, the left 50 columns transparent
        wm.pos = WmPos::BottomRight;
        wm.x = 0.02, wm.y = 0.02;
        wm.size = 400.0 / 4180;   // 1:1 at this photo's short side
        const PxSize fin{ps.width(), ps.height()};
        const PxRect box = watermark_rect(wm, watermark_px(wm.size, {400, 100}, fin), fin);
        why("box", box.w == 400 && box.h == 100);
        std::vector<uint16_t> v, e;
        unsigned x = 0, y = 0;
        const bool ok = do_export("wm", s, original, wm, &v, &x, &y);
        why("done", ok && x == rw && y == rh);
        bool inside = true, outside = true;
        if (ok) {
            for (unsigned yy = 0; yy < y && (inside || outside); ++yy)
                for (unsigned xx = 0; xx < x; ++xx) {
                    const size_t i = (size_t(yy) * x + xx) * 3;
                    const bool in = int(xx) >= box.x && int(xx) < box.x + box.w && int(yy) >= box.y && int(yy) < box.y + box.h;
                    const bool opaque = in && int(xx) >= box.x + 50;
                    const bool same = v[i] == ref[i] && v[i + 1] == ref[i + 1] && v[i + 2] == ref[i + 2];
                    if (opaque) inside = inside && v[i] == 65535 && v[i + 1] == 65535 && v[i + 2] == 65535;
                    else outside = outside && same;   // the transparent columns and everything else: the reference, bit for bit
                }
        }
        why("opaque_white", inside);
        why("rest_is_reference", outside);   // no film colour, grain, halation or blur reaches the rest or the mark
        RenderSettings bright = s;
        bright.exposure_ev += 1;
        bright.film_exposure_ev += 1;   // film exposure too
        const bool ok2 = do_export("wm_bright", bright, original, wm, &e, &x, &y);
        bool same_a1 = ok2 && e.size() == v.size();
        for (int yy = box.y; same_a1 && yy < box.y + box.h; ++yy)
            for (int xx = box.x + 50; xx < box.x + box.w; ++xx) {
                const size_t i = (size_t(yy) * x + size_t(xx)) * 3;
                same_a1 = same_a1 && e[i] == v[i] && e[i + 1] == v[i + 1] && e[i + 2] == v[i + 2];
            }
        why("exposure_blind", same_a1);
        ExportWatermark missing = wm;
        missing.image = outdir / "no_such.png";
        done.reset();
        w.export_to(outdir / "missing.tif", true, 95, s, false, ExportSpace::sRGB, original, missing);
        why("missing_png", w.status() == tr(Str::ErrorWatermarkImage) && !done.has_value() && !fs::exists(outdir / "missing.tif"));
        std::ofstream(outdir / "text.png") << "not a png";
        missing.image = outdir / "text.png";
        w.export_to(outdir / "missing.tif", true, 95, s, false, ExportSpace::sRGB, original, missing);
        why("not_png", w.status() == tr(Str::ErrorWatermarkImage) && !fs::exists(outdir / "missing.tif"));
        // an export tool: no setting, no record, no canvas change
        why("history", steps_ok());
        const Screen shown = release_now();
        why("canvas", shown.frame == base_screen.frame && shown.nav == base_screen.nav);
        check("m7k2_watermark", why.s.empty(), why.s);
    }
    // ---- m7k2_keep_grain (plan 16b task 3b, P16b-R21): Long Edge half the photo's. Keep grain size off: the plain reduce of the render; on: the
    // same size, other samples, the same picture: mean |on - off| below 3 x mean |off - off with another grain seed| (two grains alone; the kept grain
    // is not averaged, so it is larger than the plain reduce's: sqrt(1 + 1.7^2) / sqrt(2) ~ 1.4 x, and the grain blur softens). The grain's own size is test_keep_grain's;
    // here the fine-scale energy is only printed: the grain stage's blur (0.89 px) works on the whole picture at the export's px, as at 1:1 on the
    // original, so it is not a grain measure. Every export above already ran with the switch on (its default): Original and enlarging keep their
    // samples. The screen, Navigator, scopes, device memory, History and records as before. The FNV of the Original, off and enlarged samples
    // equal cca852d's. With the grain off the switch on gives the plain reduce's samples (ruling T3b-R1).
    {
        Why why;
        ExportResize half;
        half.mode = ResizeMode::LongEdge, half.edge = std::max(ps.width(), ps.height()) / 2;
        const auto want = export_size(ps.width(), ps.height(), half);
        std::vector<uint16_t> off, on;
        unsigned x = 0, y = 0, x2 = 0, y2 = 0;
        set_keep_grain(w, false);
        why("off", do_export("keep_off", s, half, {}, &off, &x, &y) && x == unsigned(want.first) && y == unsigned(want.second));
        set_keep_grain(w, true);
        why("on", do_export("keep_on", s, half, {}, &on, &x2, &y2) && x2 == x && y2 == y);
        why("differs", !on.empty() && on != off);
        const auto fine = [&](const std::vector<uint16_t>& v) {   // mean |horizontal neighbour difference| in the middle half, / 65535
            double sum = 0;
            size_t k = 0;
            for (unsigned yy = y / 4; v.size() == size_t(x) * y * 3 && yy < 3 * y / 4; ++yy)
                for (unsigned xx = x / 4; xx < 3 * x / 4; ++xx, ++k)
                    for (int c = 0; c < 3; ++c) sum += std::abs(int(v[(size_t(yy) * x + xx + 1) * 3 + size_t(c)]) - int(v[(size_t(yy) * x + xx) * 3 + size_t(c)]));
            return k ? sum / (3.0 * double(k) * 65535) : 0.0;
        };
        const double f_off = fine(off), f_on = fine(on);
        const auto mean_diff = [](const std::vector<uint16_t>& a, const std::vector<uint16_t>& b) {   // / 65535; 1 when they cannot be compared
            if (a.empty() || a.size() != b.size()) return 1.0;
            double sum = 0;
            for (size_t i = 0; i < a.size(); ++i) sum += std::abs(int(a[i]) - int(b[i]));
            return sum / (double(a.size()) * 65535);
        };
        std::vector<uint16_t> off2;   // the plain reduce with another grain seed: how far two grains alone are apart
        RenderSettings s2 = s;
        s2.grain_seed = s.grain_seed + 1;
        set_keep_grain(w, false);
        why("off_seed", do_export("keep_off_seed", s2, half, {}, &off2, nullptr, nullptr));
        set_keep_grain(w, true);
        const double d_on = mean_diff(on, off), d_seed = mean_diff(off2, off);
        why("same_picture", d_seed > 0 && d_on < 3 * d_seed);
        {   // fix round 1 (ruling T3b-R1): the grain off with the switch on takes the plain reduce, the same samples as with it off
            RenderSettings ng = s;
            ng.grain_active = false;
            std::vector<uint16_t> ng_on, ng_off;
            why("grain_off_on", do_export("keep_ng_on", ng, half, {}, &ng_on, nullptr, nullptr));
            set_keep_grain(w, false);
            why("grain_off_off", do_export("keep_ng_off", ng, half, {}, &ng_off, nullptr, nullptr));
            set_keep_grain(w, true);
            why("grain_off_plain", !ng_on.empty() && ng_on == ng_off && ng_on != off);
        }
        // fix round 1 (M4): the samples' FNV as cca852d wrote them (base build, task 3b report; this GPU and driver only, as bitexact): the
        // switch changes nothing for Original, enlarging and the switch off
        const uint64_t h_ref = fnv(ref.data(), ref.size() * 2), h_off = fnv(off.data(), off.size() * 2);
        // 2026-12-31: the three made again with expose.comp `precise` (spec item 149); before: e74cad8c9e9275e7, dd8c726e157e7d58, 67fa4d23eb75a162
        why("hash_ref", kMac || h_ref == 0xe7105a26977e9d59ull);
        why("hash_off", kMac || h_off == 0x935c7beac1c3c6e1ull);
        why("hash_enlarge", kMac || enlarge_hash == 0x72a9f216ceda7752ull);
        const Screen shown = release_now();
        why("screen", shown.frame == base_screen.frame && shown.nav == base_screen.nav && shown.scope == base_screen.scope);
        why("device", std::abs(shown.device_mib - base_screen.device_mib) <= 0.01 * base_screen.device_mib);
        why("history", steps_ok());
        print_line(std::format("selftest-m7k2: keep_grain {}x{}: mean |on - off| {:.5f}, |off - off with another seed| {:.5f}, fine-scale off {:.6f} on {:.6f}; "
                               "hashes ref {:016x} off {:016x} on {:016x} enlarge {:016x}", x, y, d_on, d_seed, f_off, f_on, h_ref, h_off, fnv(on.data(), on.size() * 2), enlarge_hash),
                   o.report);
        check("m7k2_keep_grain", why.s.empty(), why.s);
    }
    // ---- m7k2_wm_off (task 4 fix round 1, I1 and M2): the dialog's check off writes the file a no-watermark export writes, though the PNG is set and readable;
    // an unreadable remembered PNG (dialog choice: watermark.on false, saved_on true) exports without a mark and app.json keeps `on` true.
    {
        Why why;
        std::vector<uint16_t> v;
        unsigned x = 0, y = 0;
        ExportWatermark off;
        off.image = make_mark_png(outdir / "off.png"), off.on = false, off.size = 0.3;
        why("off_same", do_export("wm_off", s, original, off, &v, &x, &y) && x == rw && y == rh && v == ref);
        ExportChoice c;
        c.path = outdir / "wm_missing.tif";
        c.settings.format = ImageFormat::Tiff, c.settings.bits = 16;
        c.watermark.image = outdir / "nonexistent.png", c.watermark.on = false, c.saved_on = true;
        done.reset();
        w.export_chosen(c, s);
        pump_until([&] { return done.has_value(); }, Clock::now() + std::chrono::seconds(40));
        idle();
        unsigned ww = 0, hh = 0;
        const std::vector<uint16_t> got_v = done && done->error.empty() && fs::exists(c.path) ? read_tiff16(c.path, ww, hh) : std::vector<uint16_t>{};
        why("missing_exports", ww == rw && hh == rh && got_v == ref);
        const AppConfig saved = load_app_config(app_json);
        why("missing_on_kept", saved.export_watermark.on && saved.export_watermark.image == c.watermark.image);
        std::error_code ec;
        fs::remove(c.path, ec);
        why("history", steps_ok());
        check("m7k2_wm_off", why.s.empty(), why.s);
    }
    // ---- m7k2_dialog (plan 16b task 4): the export dialog on the real window with the Navigator's picture. The PNG dragged to the bottom middle (the
    // guide while dragging, dropped as the bottom centre), its handle dragged bigger, the opacity and Keep grain size changed: the choice holds them, and
    // the window's History, records and remembered watermark are as before (an export tool, never a photo setting).
    {
        Why why;
        const ExportWatermark remembered = w.export_watermark();
        ExportWatermark wm;
        wm.image = make_mark_png(outdir / "dlg.png"), wm.size = 0.2;
        OldDialog d(&w, photo, outdir / "dlgpics", name_tokens(photo, s, w.exif()), kDefaultTemplate, ExportSpace::sRGB, ExportResize{},
                       ps.width(), ps.height(), wm, true, nav);
        QWidget* pv = d.findChild<QWidget*>(QStringLiteral("wm_preview"));
        auto* opacity = d.findChild<QSlider*>(QStringLiteral("wm_opacity"));
        auto* keep = d.findChild<QCheckBox*>(QStringLiteral("keep_grain"));
        why("widgets", pv && opacity && keep && !nav.isNull() && !keep->isEnabled());   // Original: Keep grain size is grey
        if (pv && opacity && keep) {
            const PxSize frame{ps.width(), ps.height()};
            const double k = double(frame.w) / pv->width();
            const auto rect = [&] {
                const ExportWatermark c = d.choice().watermark;
                return watermark_rect(c, watermark_px(c.size, PxSize{720, 220}, frame), frame);
            };
            PxRect r = rect();
            mouse_event(pv, QEvent::MouseButtonPress, QPointF((r.x + r.w / 2.0) / k, (r.y + r.h / 2.0) / k));
            mouse_event(pv, QEvent::MouseMove, QPointF(pv->width() / 2.0 + 0.5, pv->height() - 8.0));
            why("guide", pv->property("guide").toBool());
            mouse_event(pv, QEvent::MouseButtonRelease, QPointF(pv->width() / 2.0 + 0.5, pv->height() - 8.0));
            r = rect();
            why("centre", d.choice().watermark.pos == WmPos::BottomCentre && r.x + r.w / 2 == frame.w / 2 && !pv->property("guide").toBool());
            mouse_event(pv, QEvent::MouseButtonPress, QPointF((r.x + r.w) / k - 1, r.y / k + 1));   // BottomCentre's handle: the top right corner
            mouse_event(pv, QEvent::MouseMove, QPointF((r.x + r.w) / k + 25, r.y / k - 12));
            mouse_event(pv, QEvent::MouseButtonRelease, QPointF((r.x + r.w) / k + 25, r.y / k - 12));
            why("handle", d.choice().watermark.size > wm.size && d.choice().watermark.pos == WmPos::BottomCentre);
            opacity->setValue(40);
            keep->setChecked(false);
            const OldChoice c = d.choice();
            why("choice", c.watermark.opacity == 40 && !c.keep_grain && c.watermark.on && c.watermark.image == wm.image);
        }
        {   // final review F8: a plain click on the mark neither moves it nor re-anchors it (its centre is near the middle: a drop would snap it)
            ExportWatermark near_mid = wm;
            near_mid.pos = WmPos::BottomLeft, near_mid.x = 0.4, near_mid.y = 0.02;
            OldDialog d2(&w, photo, outdir / "dlgpics", name_tokens(photo, s, w.exif()), kDefaultTemplate, ExportSpace::sRGB, ExportResize{},
                            ps.width(), ps.height(), near_mid, true, nav);
            QWidget* pv2 = d2.findChild<QWidget*>(QStringLiteral("wm_preview"));
            if (pv2) {
                const PxSize frame{ps.width(), ps.height()};
                const double k = double(frame.w) / pv2->width();
                const ExportWatermark c0 = d2.choice().watermark;
                const PxRect r = watermark_rect(c0, watermark_px(c0.size, PxSize{720, 220}, frame), frame);
                const QPointF at((r.x + r.w / 2.0) / k, (r.y + r.h / 2.0) / k);
                mouse_event(pv2, QEvent::MouseButtonPress, at);
                mouse_event(pv2, QEvent::MouseButtonRelease, at);
                why("click_keeps", d2.choice().watermark == c0 && c0.pos == WmPos::BottomLeft);
            } else {
                why("click_keeps", false);
            }
        }
        why("window", w.export_watermark() == remembered && w.export_settings().keep_grain);
        why("history", steps_ok());
        check("m7k2_dialog", why.s.empty(), why.s);
    }
    // ---- remembered values reach app.json through export_chosen (no dialog)
    {
        ExportChoice c;
        c.path = outdir / "remember.tif";
        c.settings.format = ImageFormat::Tiff, c.settings.bits = 16;
        c.watermark.image = outdir / "mark.png";
        c.watermark.pos = WmPos::TopLeft;
        c.watermark.opacity = 60;
        c.settings.keep_grain = false;
        done.reset();
        w.export_chosen(c, s);
        pump_until([&] { return done.has_value(); }, deadline);
        idle();
        const AppConfig saved = load_app_config(app_json);
        check("remember", saved.export_watermark == c.watermark && !saved.export_settings.keep_grain && !w.export_settings().keep_grain && done && done->error.empty(),
              done ? narrow(done->error) : "no done");
        std::error_code ec;
        fs::remove(c.path, ec);
    }
    {   // open_after_hook (plan 29 task 3, decision 5): the written file is shown in Explorer only when the choice asks, through the hook (never a real window); both check boxes reach app.json
        std::vector<fs::path> revealed;
        w.reveal_in_explorer = [&](const fs::path& p) { revealed.push_back(p); };
        ExportChoice c;
        c.path = outdir / "open_after.tif";
        c.settings.format = ImageFormat::Tiff, c.settings.bits = 16;
        c.settings.open_after = true;
        c.settings.default_path = false;
        done.reset();
        w.export_chosen(c, s);
        pump_until([&] { return done.has_value(); }, deadline);
        idle();
        const bool first = done && done->error.empty() && revealed.size() == 1 && revealed[0] == c.path;
        const AppConfig saved = load_app_config(app_json);
        const bool kept = saved.export_settings.open_after && !saved.export_settings.default_path && w.export_settings().open_after && !w.export_settings().default_path;
        std::error_code ec;
        fs::remove(c.path, ec);
        c.path = outdir / "open_after_no.tif";
        c.settings.open_after = false;
        c.settings.default_path = true;
        done.reset();
        w.export_chosen(c, s);
        pump_until([&] { return done.has_value(); }, deadline);
        idle();
        const AppConfig saved_off = load_app_config(app_json);
        const bool second = done && done->error.empty() && revealed.size() == 1 && !saved_off.export_settings.open_after && saved_off.export_settings.default_path;
        fs::remove(c.path, ec);
        // M4 (task 3 review): a failed export (the file exists, replace not asked) never opens Explorer, though the choice asks for it
        c.path = outdir / "open_after_fail.tif";
        std::ofstream(c.path) << "taken";
        c.settings.open_after = true;
        c.decided = Collision::Skip;   // the file is there and nobody said Overwrite
        done.reset();
        w.export_chosen(c, s);
        pump_until([&] { return done.has_value(); }, deadline);
        idle();
        const bool failed = done && !done->error.empty() && revealed.size() == 1;
        fs::remove(c.path, ec);
        // M2 (task 3 review): what app.json keeps is default_path_kept (a click), not the automatic off after a hand path
        c.path = outdir / "open_after_kept.tif";
        c.settings.open_after = false;
        c.settings.default_path = false;   // the check as the dialog left it after a hand path ...
        c.default_path_kept = true;   // ... which the person never clicked
        done.reset();
        w.export_chosen(c, s);
        pump_until([&] { return done.has_value(); }, deadline);
        idle();
        const bool auto_off_not_kept = done && done->error.empty() && load_app_config(app_json).export_settings.default_path && w.export_settings().default_path;
        fs::remove(c.path, ec);
        w.reveal_in_explorer = {};
        check("open_after_hook", first && kept && second && failed && auto_off_not_kept,
              first && kept && second && failed && auto_off_not_kept ? "ok" : !first ? "first" : !kept ? "kept" : !second ? "second" : !failed ? "failed" : "auto_off_not_kept");
    }
    check("history_end", steps_ok());

    // ---- m7k2_negative_* (plan 16b task 5, P16b-R12, Review Focus 5): the negative view. The canvas's own picture (capture_canvas) is the
    // judge: the screen shows the developed film (scan_film on) while the scopes, the Navigator, the thumbnail source (the full render at
    // its Release) and every export stay the print; no History step. Last in the run: it leaves a redo entry behind (the scan_film step).
    {
        const auto canvas = [&] {
            std::optional<NavImage> pic;
            w.capture_canvas([&](const NavImage& n) { pic = n; });
            pump_until([&] { return pic.has_value(); }, Clock::now() + std::chrono::seconds(10));
            return pic ? *pic : NavImage{};
        };
        const auto chash = [&] {
            const NavImage n = canvas();
            return fnv(n.bgra.data(), n.bgra.size() * 4);
        };
        const auto cmean = [&] {
            const NavImage n = canvas();
            double sum = 0;
            for (const uint32_t p : n.bgra) sum += double((p & 255) + ((p >> 8) & 255) + ((p >> 16) & 255));
            return n.bgra.empty() ? 0.0 : sum / (3.0 * double(n.bgra.size()));
        };
        const auto tool_button = [&](Act a) -> QToolButton* {
            for (QToolButton* c : w.top_bar()->findChildren<QToolButton*>(Qt::FindDirectChildrenOnly))
                if (c->defaultAction() == w.action(a)) return c;
            return nullptr;
        };
        const auto paper = [&] { return w.info_line()->sentence().paper; };
        const auto film_word = [&] { return w.info_line()->sentence().film; };
        const auto held_backslash = [&](bool down) {
            QKeyEvent e(down ? QEvent::KeyPress : QEvent::KeyRelease, Qt::Key_Backslash, Qt::NoModifier);
            QCoreApplication::sendEvent(w.canvas(), &e);
            idle();
        };
        const auto steps_now = [&] { return w.history().steps(); };
        const auto neg_on = [&](bool on) {
            if (w.action(Act::Negative)->isChecked() != on) key(Qt::Key_N);
            idle();
        };

        // m7k2_negative_mode: N, the top bar's button and the View menu's action are one switch; the info line says Negative; the next photo keeps it
        {
            Why why;
            const std::wstring paper_off = paper();
            const uint64_t h_off = chash();
            QToolButton* btn = tool_button(Act::Negative);
            why("button", btn != nullptr && w.action(Act::Negative)->isEnabled() && !w.view().negative);
            key(Qt::Key_N);
            idle();
            why("key_on", w.view().negative && w.action(Act::Negative)->isChecked() && paper() == tr(Str::InfoNegative) && paper_off != tr(Str::InfoNegative));
            const uint64_t h_on = chash();
            why("canvas_differs", h_on != h_off);
            if (btn) btn->click();
            idle();
            why("button_off", !w.view().negative && !w.action(Act::Negative)->isChecked() && paper() == paper_off && chash() == h_off);
            w.action(Act::Negative)->trigger();   // the View menu's entry
            idle();
            why("menu_on", w.view().negative && w.action(Act::Negative)->isChecked() && chash() == h_on);
            QMenu* view_menu = nullptr;
            for (QAction* m : w.menuBar()->actions())
                if (m->menu() && m->menu()->actions().contains(w.action(Act::Negative))) view_menu = m->menu();
            why("in_view_menu", view_menu != nullptr && view_menu->actions().indexOf(w.action(Act::Negative)) == view_menu->actions().indexOf(w.action(Act::WithoutFilm)) + 1);
            neg_on(false);
            check("m7k2_negative_mode", why.s.empty(), why.s);
        }

        // neg_off_bitexact / the print stays the print: the Release frame (the thumbnail's source), the scopes, the Navigator and an export with
        // the negative on are the print's; off again, the Release frame is the first one's
        {
            Why why;
            const Screen first = release_now();
            neg_on(true);
            const Screen on = release_now();   // Ctrl+Z, Ctrl+Y with the negative on: the same Release of the same settings
            why("frame_on", on.frame == first.frame);
            why("nav_on", on.nav == first.nav);
            why("scope_on", on.scope == first.scope);
            why("mib_on", std::abs(on.device_mib - first.device_mib) <= 0.01 * std::max(1.0, first.device_mib) + 1.0);
            why("still_negative", w.view().negative && w.action(Act::Negative)->isChecked());
            std::vector<uint16_t> neg_samples;
            unsigned nw = 0, nh = 0;
            const bool exported = do_export("neg", s, original, {}, &neg_samples, &nw, &nh);
            why("export_print", exported && nw == rw && nh == rh && neg_samples == ref);
            why("after_export_still", w.view().negative && steps_ok());
            neg_on(false);
            const Screen off = release_now();
            why("off_bitexact", off.frame == first.frame && off.nav == first.nav && off.scope == first.scope);
            check("neg_off_bitexact", why.s.empty(), why.s);
        }

        // m7k2_negative_overlap: `\` over it, Y and J, the eyedroppers, crop mode, the scopes
        {
            Why why;
            const uint64_t h_off = chash();
            held_backslash(true);
            const uint64_t h_nofilm = chash();
            held_backslash(false);
            neg_on(true);
            const uint64_t h_neg = chash();
            why("distinct", h_nofilm != h_off && h_neg != h_off && h_neg != h_nofilm);
            const uint64_t scope_before = scope_hash, nav_before = nav_hash;
            held_backslash(true);
            why("backslash_wins", chash() == h_nofilm && w.view().bypass && w.view().negative);
            held_backslash(false);
            why("backslash_back", chash() == h_neg && !w.view().bypass);
            // Y (the before / after split) and J (the clipping cover): not drawn over the negative; drawn over the print
            neg_on(false);
            w.action(Act::BeforeAfter)->trigger();
            w.action(Act::Clipping)->trigger();
            idle();
            const uint64_t h_marks = chash();
            neg_on(true);
            why("marks_hidden", chash() == h_neg);
            neg_on(false);
            why("marks_back", chash() == h_marks);
            w.action(Act::BeforeAfter)->trigger();
            w.action(Act::Clipping)->trigger();
            idle();
            why("marks_off", !w.view().marks.split && !w.view().marks.clipping && chash() == h_off);
            // the eyedroppers: Point Color's chip is refused (a note, no step); the white balance click is one step with the values it has with the negative off
            neg_on(true);
            const QSize cs = w.canvas()->device_size();
            const int px = cs.width() / 2, py = cs.height() / 2;
            const size_t st0 = steps_now();
            if (PointColorPanel* pc = w.adjustments().point_color()) {
                pc->add_button()->click();
                settle(50);
                if (w.canvas()->on_pick) w.canvas()->on_pick(px, py);
                settle(150);
                why("point_refused", steps_now() == st0 && pc->note_shown() && pc->note() == Str::PointDropped);
                pc->set_picking(false);
                w.canvas()->set_picking(false);
            } else {
                why("point_block", false);
            }
            const RenderSettings before_wb = w.settings();
            w.action(Act::WbSelector)->trigger();
            settle(50);
            w.canvas()->on_pick(px, py);
            idle();
            const RenderSettings wb_neg = w.settings();
            why("wb_one_step", steps_now() == st0 + 1 && w.view().negative && (wb_neg.wb_temperature_k != before_wb.wb_temperature_k || wb_neg.wb_tint != before_wb.wb_tint));
            key(Qt::CTRL | Qt::Key_Z);
            idle();
            neg_on(false);
            w.action(Act::WbSelector)->trigger();
            settle(50);
            w.canvas()->on_pick(px, py);
            idle();
            why("wb_same_values", w.settings().wb_temperature_k == wb_neg.wb_temperature_k && w.settings().wb_tint == wb_neg.wb_tint && steps_now() == st0 + 1);
            key(Qt::CTRL | Qt::Key_Z);
            idle();
            // crop mode: the negative still shows
            neg_on(true);
            const uint64_t h_neg2 = chash();
            w.action(Act::CropTool)->trigger();
            idle();
            const uint64_t crop_on_neg = chash();
            neg_on(false);
            const uint64_t crop_off = chash();
            why("crop_negative", w.crop_mode() && crop_on_neg != crop_off);
            neg_on(true);
            w.action(Act::CropTool)->trigger();
            idle();
            why("crop_left", !w.crop_mode() && w.view().negative && chash() == h_neg2);
            why("scopes_print", scope_hash == scope_before && nav_hash == nav_before);
            neg_on(false);
            check("m7k2_negative_overlap", why.s.empty(), why.s);
        }

        // m7k2_rgb_follow (spec item 144): the mouse at rest left of the photo's middle: the top bar's RGB values follow what is shown there
        {
            Why why;
            CanvasWidget* c = w.canvas();
            const QPointF p(c->width() / 2.0 - 60, c->height() / 2.0 + 20);
            const std::unique_ptr<QMouseEvent> move(mouse(c, QEvent::MouseMove, p));
            QCoreApplication::sendEvent(c, move.get());
            const auto shown = [&] {
                idle();
                settle(100);
                return w.rgb_readout()->value();
            };
            const auto film = shown();
            why("film", film.has_value());
            held_backslash(true);
            const auto none = shown();
            why("backslash", none && none != film);
            held_backslash(false);
            why("backslash_back", shown() == film);
            neg_on(true);
            const auto negative = shown();
            why("negative", negative && negative != film && negative != none);
            neg_on(false);
            why("negative_back", shown() == film);
            w.action(Act::BeforeAfter)->trigger();
            const auto before = shown();
            why("split_left", before && before != film);
            w.action(Act::BeforeAfter)->trigger();
            why("split_back", shown() == film);
            QEvent leave(QEvent::Leave);
            QCoreApplication::sendEvent(c, &leave);
            why("leave", !w.rgb_readout()->value());
            check("m7k2_rgb_follow", why.s.empty(), why.s);
        }

        // m7k2_negative_same: the picture equals the photo's own scan_film switched on by the control (then Ctrl+Z); no History step is the negative's
        {
            Why why;
            const uint64_t h_off = chash();
            const size_t st0 = steps_now(), p0 = w.history().position();
            RenderSettings sc = w.settings();
            sc.scan_film = true;
            w.settings_changed(sc, Change{"scan_film"});
            idle();
            const uint64_t h_scan = chash();
            why("scan_step", w.history().position() == p0 + 1 && w.settings().scan_film && h_scan != h_off);
            key(Qt::CTRL | Qt::Key_Z);
            idle();
            why("undone", !w.settings().scan_film && chash() == h_off);
            const size_t st1 = steps_now(), p1 = w.history().position();
            neg_on(true);
            why("same_picture", chash() == h_scan);
            why("no_step", steps_now() == st1 && w.history().position() == p1 && p1 == p0);
            neg_on(false);
            check("m7k2_negative_same", why.s.empty(), why.s);
        }

        // m7k2_negative_edges: Film None, a drag, Ctrl+Z / Ctrl+Y over it, a slide
        {
            Why why;
            const RenderSettings print_s = w.settings();
            // a drag with the negative on: the drag frame is the negative (its mean is not the print's drag frame's)
            RenderSettings ex = print_s;
            ex.exposure_ev = print_s.exposure_ev + 0.8;
            w.settings_changed(ex, Change{"exposure_ev", true});
            idle();
            const double drag_off = cmean();
            w.settings_changed(print_s, Change{"exposure_ev", true});
            idle();
            neg_on(true);
            w.settings_changed(ex, Change{"exposure_ev", true});
            idle();
            const double drag_on = cmean();
            why("drag_negative", std::abs(drag_on - drag_off) > 0.5);
            const size_t p0 = w.history().position();
            w.settings_changed(ex, Change{"exposure_ev"});   // the let-go: one step
            idle();
            const uint64_t h_step = chash();
            why("release_one_step", w.history().position() == p0 + 1 && w.view().negative);
            key(Qt::CTRL | Qt::Key_Z);
            idle();
            why("undo_one", w.history().position() == p0 && w.settings() == print_s && w.view().negative && chash() != h_step);
            key(Qt::CTRL | Qt::Key_Y);
            idle();
            why("redo_one", w.history().position() == p0 + 1 && w.settings().exposure_ev == ex.exposure_ev && w.view().negative && chash() == h_step);
            key(Qt::CTRL | Qt::Key_Z);
            idle();
            neg_on(false);
            // Film None: the picture is the print's as it is (nothing to show as a negative), the info line No Film; the switch stays on
            const ProfileChoices& pcs = w.adjustments().profiles();
            RenderSettings none = film_pick(w.settings(), ProfileChoice{}, pcs);
            w.settings_changed(none, Change{"film"});
            idle();
            const uint64_t none_off = chash();
            why("none_greyed", !w.action(Act::Negative)->isEnabled());   // final review F3: N is grey under Film None, like the film switch
            neg_on(true);   // N does nothing there
            why("none_same", chash() == none_off && film_word() == tr(Str::InfoNoFilm) && !w.view().negative);
            key(Qt::CTRL | Qt::Key_Z);
            idle();
            why("film_back", w.action(Act::Negative)->isEnabled());
            // a slide (scan_film already on): the picture is the same, the info line says Scanned
            const auto slide = std::find_if(pcs.films.begin(), pcs.films.end(), [](const ProfileChoice& f) { return f.positive; });
            if (slide != pcs.films.end()) {
                w.settings_changed(film_pick(w.settings(), *slide, pcs), Change{"film"});
                idle();
                const uint64_t slide_off = chash();
                neg_on(true);
                why("slide_same", w.settings().scan_film && chash() == slide_off && paper() == tr(Str::InfoScanned));
                neg_on(false);
                key(Qt::CTRL | Qt::Key_Z);   // the next photo takes these settings along (Carry Settings)
                idle();
            } else {
                why("slide_stock", false);
            }
            check("m7k2_negative_edges", why.s.empty(), why.s);
        }

        // m7k2_negative_next: a second photo (made last: another photo's History replaces this one's): the negative stays on across the switch
        {
            Why why;
            neg_on(true);
            // a second photo: the negative stays on across the switch
            w.import_files({cc0 / "Sony_ILCE-7M4_14bit_32.ARW"});
            pump_until([&] { return w.source().photos.size() == 2; }, Clock::now() + std::chrono::seconds(30));
            const size_t first = w.current();
            const auto shown = [&] {   // the photo's Load frame is presented
                const uint64_t g = w.generation();
                pump_until([&] { return std::any_of(seen.begin(), seen.end(), [&](const FrameTimes& f) { return f.generation == g && f.kind == JobKind::Load; }); },
                           Clock::now() + std::chrono::seconds(90));
                idle();
            };
            w.show_index(first == 0 ? 1 : 0);
            shown();
            why("next_photo", w.source().photos.size() == 2 && w.view().negative && w.action(Act::Negative)->isChecked() && paper() == tr(Str::InfoNegative));
            w.show_index(first);
            shown();
            why("back", w.view().negative && w.current() == first);
            neg_on(false);
            check("m7k2_negative_next", why.s.empty(), why.s);
        }
    }
    check("config", config_stamp() == stamp_before && listing(cc0) == cc0_before && errors == 0 && w.renderer()->gpu_stats().validation_errors == 0);
    w.on_frame = {};
    w.close();
    tidy();
    print_line(line + (all ? " PASS" : " FAIL"), o.report);
    return all ? 0 : 1;
}

}  // namespace otaru::app
