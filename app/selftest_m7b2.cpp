#include <QCoreApplication>
#include <QDropEvent>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMessageBox>
#include <QMimeData>
#include <QMouseEvent>
#include <QToolButton>
#include <QUrl>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <regex>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include "app/app_config.hpp"
#include "app/canvas_widget.hpp"
#include "app/catalog.hpp"
#include "app/controls.hpp"
#include "app/copy_settings.hpp"
#include "app/edits.hpp"
#include "app/export_ui.hpp"
#include "app/main_window.hpp"
#include "app/panel.hpp"
#include "app/platform.hpp"
#include "app/qtr.hpp"
#include "app/render_thread.hpp"
#include "app/selftest.hpp"
#include "app/selftest_util.hpp"
#include "app/slider_row.hpp"
#include "app/style.hpp"
#include "app/theme.hpp"
#include "app/thumb_layout.hpp"
#include "app/thumb_strip.hpp"
#include "app/thumbs.hpp"
#include "app/view.hpp"
#include "app/widgets.hpp"
#include "engine/geometry.hpp"
#include "app/library.hpp"
#include "app/navigator.hpp"
#include "app/reduce.hpp"
#include "engine/white_balance.hpp"
#include "export/image_writer.hpp"
#include "raw/raw_decode.hpp"

namespace otaru::app {

namespace fs = std::filesystem;

namespace {

using Bytes = std::vector<uint8_t>;

Bytes slurp(const fs::path& f) {
    std::ifstream in(f, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// The JPEG with its EXIF Orientation SHORT set to v (the same bit stream otherwise); empty when it has none (tests/test_image_decode.cpp's).
Bytes with_orientation(Bytes b, int v) {
    for (size_t i = 2; i + 10 < b.size();) {
        const size_t len = size_t(b[i + 2]) << 8 | b[i + 3];
        if (b[i + 1] == 0xE1 && std::memcmp(&b[i + 4], "Exif\0\0", 6) == 0) {
            const size_t t = i + 10;
            const bool le = b[t] == 'I';
            auto u16 = [&](size_t o) { return le ? b[t + o] | b[t + o + 1] << 8 : b[t + o] << 8 | b[t + o + 1]; };
            const size_t ifd = size_t(le ? b[t + 4] | b[t + 5] << 8 : b[t + 6] << 8 | b[t + 7]);
            const size_t n = size_t(u16(ifd));
            for (size_t k = 0; k < n; ++k) {
                const size_t e = ifd + 2 + 12 * k;
                if (u16(e) != 0x0112) continue;
                b[t + e + 8] = uint8_t(le ? v : 0), b[t + e + 9] = uint8_t(le ? 0 : v);
                return b;
            }
        }
        i += 2 + len;
    }
    return {};
}

constexpr int kStoredW = 256, kStoredH = 192;   // wbpick_o6.jpg as stored; Orientation 6 stands it up as 192 wide, 256 high

// The picture of the pick test: stored 256 x 192, Orientation 6. Upright, its top left quarter (x < 96, y < 128) is a warm grey (sRGB codes 0.5, 0.45, 0.4),
// the rest a blue grey. Orientation 6 turns the stored picture 90 degrees clockwise: upright (x, y) = stored (y, kStoredH - 1 - x) read the other way round.
fs::path write_pick_jpeg(const fs::path& dir) {
    const fs::path p = dir / L"wbpick_o6.jpg";
    std::vector<float> rgb(size_t(kStoredW) * kStoredH * 3);
    for (int y = 0; y < kStoredH; ++y)
        for (int x = 0; x < kStoredW; ++x) {
            const int ux = kStoredH - 1 - y, uy = x;   // the upright pixel this stored pixel becomes
            const bool warm = ux < 96 && uy < 128;
            const float c[3] = {warm ? 0.5f : 0.4f, warm ? 0.45f : 0.42f, warm ? 0.4f : 0.5f};
            std::memcpy(&rgb[(size_t(y) * kStoredW + x) * 3], c, sizeof c);
        }
    const fs::path plain = dir / L"wbpick_o1.jpg";
    std::error_code ec;
    fs::remove(plain, ec);
    fs::remove(p, ec);
    write_jpeg8(plain, rgb, kStoredW, kStoredH, 100, {});
    const Bytes turned = with_orientation(slurp(plain), 6);
    fs::remove(plain, ec);
    if (turned.empty()) return {};
    std::ofstream out(p, std::ios::binary);
    out.write(reinterpret_cast<const char*>(turned.data()), std::streamsize(turned.size()));
    return out.good() ? p : fs::path();
}

}  // namespace

// plan 17 task 5 (P17-R7, P17-R13, Review Focus 3): the relative white balance of a picture file on the real window with Qt events, in a catalog of the
// synthetic JPEG o6_8.jpg (build/.../image_decode, read only), the self-written wbpick_o6.jpg (in its own folder next to the data dir) and the CC0 Sony ARW (read only):
//  m7b2_wb_rel (the two relative rows shown, K / tint and the Daylight and Tungsten chips hidden; the drag one step "Temperature", the tint box one step; Ctrl+Z
//   twice is the open settings and the open frame; Ctrl+Y; a RAW and back keeps the steps; 150 typed is 100; the record file as expected; the catalog reopened),
//  m7b2_wb_paste (Tungsten from the RAW pasted: one step, the box -197 or -196, the slider at its end, one Ctrl+Z),
//  m7b2_wb_pick_rotated (the eyedropper on the turned JPEG: the warm quarter is the patch, one step "White Balance Selector", the patch grey, another place another result).
// Exit 0 when every check passes, else 1.
int selftest_m7b2(const Options& o) {
    if (o.data_dir.empty() || o.photos.size() < 2) {
        print_line("selftest-m7b2: usage error: --selftest-m7b2 <image_decode folder> <CC0 folder> [<image samples>] --data-dir <d>", o.report);
        return 1;
    }
    const fs::path a = normal_path(o.data_dir), parent = a.parent_path(), root = build_root();
    const fs::path synth = normal_path(o.photos[0]), cc0 = normal_path(o.photos[1]);
    const std::wstring stem = a.stem().wstring();
    const fs::path app_json = parent / (stem + L"-app.json");
    const fs::path o6 = synth / L"o6_8.jpg", sony = cc0 / L"Sony_ILCE-7M4_14bit_32.ARW";
    for (const fs::path& f : {o6, sony})
        if (!fs::is_regular_file(f)) {
            print_line("selftest-m7b2: not a sample: " + u8(f), o.report);
            return 1;
        }
    {
        std::vector<fs::path> args = o.photos;
        if (const fs::path def = default_catalog_path(documents_folder()); !def.empty()) args.push_back(def);
        if (const std::string why = catalog_dir_refusal(a, root, args); !why.empty()) {
            print_line("selftest-m7b2: data-dir refused: " + why, o.report);
            return 1;
        }
    }
    const fs::path pick_dir = parent / (stem + L"-pick");   // task 5 review M4: the self-written picture lives in this test's own folder, never in the shared image_decode fixture
    std::error_code pick_ec;
    fs::create_directories(pick_dir, pick_ec);
    const fs::path pick = write_pick_jpeg(pick_dir);
    if (pick.empty()) {
        print_line("selftest-m7b2: the pick picture could not be written", o.report);
        return 1;
    }
    const fs::path expected_dir = parent / (stem + L"-expected");
    const auto tidy = [&] {
        clean_data_dir(a, root);
        std::error_code ec;
        fs::remove(app_json, ec);
        if (!root.empty() && normal_path(expected_dir).wstring().starts_with(normal_path(root).wstring())) fs::remove_all(expected_dir, ec);
    };
    tidy();
    const auto cc0_before = listing(cc0), synth_o6 = listing(synth);
    const auto stamp_before = config_stamp();
    const auto deadline = Clock::now() + std::chrono::seconds(600);
    std::string line = "selftest-m7b2:";
    bool all = true;
    const auto check = [&](const char* name, bool ok, const std::string& why = {}) {
        line += std::string(" ") + name + (ok ? "=ok" : why.empty() ? "=WRONG" : "=WRONG(" + why + ")");
        all = all && ok;
    };
    struct Why {
        std::string s;
        void operator()(const char* part, bool ok) {
            if (!ok) s += std::string(s.empty() ? "" : ",") + part;
        }
    };

    std::vector<FrameTimes> seen;
    size_t errors = 0;
    std::unique_ptr<MainWindow> w;
    std::unique_ptr<RealMouseGuard> guard;
    const auto start = [&](bool create) -> std::string {
        auto n = std::make_unique<MainWindow>(/*activate=*/false);
        n->config_path = app_json;
        n->set_copy_mask(load_app_config(app_json).copy_mask);
        n->show_box = [](QMessageBox&) {};
        n->on_load_error = [&](const std::wstring&) { ++errors; };
        if (!n->open_catalog(a, create)) return "catalog: " + narrow(n->catalog_problem());
        if (!n->start_rendering(o.validate)) return narrow(n->status());
        seen.clear();
        n->on_frame = [&seen](const FrameTimes& f) { seen.push_back(f); };
        guard = std::make_unique<RealMouseGuard>(n.get());
        n->show();
        cover_work_area(*n);
        const bool ready = pump_until([&] { return n->renderer()->ready(); }, deadline);
        w = std::move(n);
        return ready ? std::string() : std::string("not ready");
    };
    const auto close = [&] {
        if (EditStore* e = w->edits()) e->flush();
        w->on_frame = {};
        w->close();
        const bool ok = w->closed() && !w->catalog();
        guard.reset();
        w.reset();
        return ok;
    };
    const auto first_frame = [&](uint64_t g, JobKind k) {
        return std::any_of(seen.begin(), seen.end(), [&](const FrameTimes& f) { return f.generation == g && f.kind == k; });
    };
    const auto loaded = [&] {
        const uint64_t g = w->generation();
        return pump_until([&] { return first_frame(g, JobKind::Load) && w->adjustments().photo().has_value(); }, Clock::now() + std::chrono::seconds(60));
    };
    const auto key = [&](QKeyCombination k) {
        send_key(*w, k);
        settle(60);
    };
    const auto open_file = [&](const fs::path& f) {   // the library's way (Ctrl+Shift+O's and a drop's: open_files), since plan 17 task 6 lists picture files
        w->open_files({f});
        return loaded();
    };
    const auto wait_idle = [&] {   // the render of what was asked for is on screen
        const auto stop = Clock::now() + std::chrono::seconds(60);
        for (;;) {   // no new frame for 700 ms
            const size_t n = seen.size();
            settle(700);
            if (seen.size() == n) return true;
            if (Clock::now() > stop) return false;
        }
    };
    const auto steps = [&] { return w->history().position(); };   // the steps done (an undone one is in the redo tail)
    const auto control = [&](size_t i) { return std::string(w->history().step(i).control); };
    const auto canvas_dpr = [&] { return w->canvas()->devicePixelRatioF(); };
    const auto inset = [&] { return int(std::lround(theme::kCanvasInset * canvas_dpr())); };
    const auto at = [&](double fx, double fy) {   // frame px (the picture on screen, shown_size) -> the canvas's logical px
        const QSize s = w->canvas()->device_size();
        const QSize f = w->shown_size();
        const double dpr = canvas_dpr();
        const display::CanvasView c = display::fit_view(f.width(), f.height(), s.width(), s.height(), inset());
        return QPointF((fx - c.ox) / c.scale / dpr, (fy - c.oy) / c.scale / dpr);
    };
    const auto click = [&](QPointF p) {
        for (const QEvent::Type t : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
            QMouseEvent* e = mouse(w->canvas(), t, p);
            QCoreApplication::sendEvent(w->canvas(), e);
            delete e;
        }
        settle(150);
    };
    const auto canvas_hash = [&]() -> uint64_t {   // the canvas as it is drawn now; 0 at the deadline
        std::optional<uint64_t> hash;
        w->capture_canvas([&](const NavImage& n) { hash = fnv1a64({reinterpret_cast<const char*>(n.bgra.data()), n.bgra.size() * 4}); });
        return pump_until([&] { return hash.has_value(); }, Clock::now() + std::chrono::seconds(10)) ? *hash : 0;
    };
    const auto type_value = [&](SliderRow* r, const QString& text) {   // a value typed into a slider's box, then Enter
        const QPointF p = r->value_rect().center();
        QMouseEvent* down = mouse(r, QEvent::MouseButtonPress, p);
        QCoreApplication::sendEvent(r, down);
        delete down;
        QMouseEvent* up = mouse(r, QEvent::MouseButtonRelease, p);
        QCoreApplication::sendEvent(r, up);
        delete up;
        QLineEdit* ed = r->editor();
        if (!ed) return false;
        ed->insert(text);
        QKeyEvent kd(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier), ku(QEvent::KeyRelease, Qt::Key_Return, Qt::NoModifier);
        QCoreApplication::sendEvent(ed, &kd);
        QCoreApplication::sendEvent(ed, &ku);
        settle(100);
        return true;
    };

    if (const std::string up = start(/*create=*/true); !up.empty()) {
        print_line("selftest-m7b2: " + up, o.report);
        w.reset();
        tidy();
        return 1;
    }
    const auto P = [&]() -> Panel& { return w->adjustments(); };   // the window is made again by the reopen: never a reference kept
    const Control& temp_c = *find_control("wb_temp_rel");
    const auto chips = [&] {   // the white balance row's chips, in WbPreset order (Chip has no Q_OBJECT: through its QToolButton base)
        std::vector<Chip*> v;
        for (QToolButton* b : P().control_widget("wb_preset")->findChildren<QToolButton*>())
            if (Chip* c = dynamic_cast<Chip*>(b)) v.push_back(c);
        return v;
    };
    const auto shown_chips = [&] {
        size_t n = 0;
        for (Chip* c : chips()) n += c->isHidden() ? 0 : 1;
        return n;
    };
    const auto rel_rows_shown = [&] {
        return !P().slider("wb_temp_rel")->isHidden() && !P().slider("wb_tint_rel")->isHidden() && P().slider("wb_temperature_k")->isHidden() &&
               P().slider("wb_tint")->isHidden();
    };
    const auto k_rows_shown = [&] {
        return P().slider("wb_temp_rel")->isHidden() && P().slider("wb_tint_rel")->isHidden() && !P().slider("wb_temperature_k")->isHidden() &&
               !P().slider("wb_tint")->isHidden();
    };
    const auto rel = [&](const RenderSettings& s) { return relative_wb(s, P().photo().value_or(kDaylightXy)); };   // the open picture's white (D65 for these JPEGs)

    // plan 17 task 6: a folder of every kind of input in this test's own place (the CC0 ARW, the synthetic JPEG, TIFF and PNG, the HEIC sample when there is one),
    // with the four files that cannot be opened when `broken`: a truncated JPEG, a CMYK JPEG, an empty .heic and a RAW's bytes under a .jpg name
    const fs::path samples = o.photos.size() > 2 ? normal_path(o.photos[2]) : fs::path();
    const fs::path lib_dir = parent / (stem + L"-lib"), out_dir = parent / (stem + L"-out");
    const bool have_heic = fs::is_regular_file(samples / L"libheif_example.heic");
    const auto owned = [&](const fs::path& p) { return !root.empty() && normal_path(p).wstring().starts_with(normal_path(root).wstring()); };
    const auto make_lib = [&](bool broken) {
        std::error_code ec;
        if (owned(lib_dir)) fs::remove_all(lib_dir, ec);
        fs::create_directories(lib_dir, ec);
        fs::copy_file(sony, lib_dir / L"sony.ARW", ec);
        for (const wchar_t* n : {L"o6_8.jpg", L"p3_16.tif", L"png16_p3.png"}) fs::copy_file(synth / n, lib_dir / n, ec);
        if (have_heic) fs::copy_file(samples / L"libheif_example.heic", lib_dir / L"s3.heic", ec);
        if (!broken) return;
        fs::copy_file(synth / L"half.jpg", lib_dir / L"half.jpg", ec);
        fs::copy_file(synth / L"cmyk.jpg", lib_dir / L"cmyk.jpg", ec);
        std::ofstream(lib_dir / L"x.heic", std::ios::binary);
        const Bytes arw = slurp(sony);
        std::ofstream(lib_dir / L"arw_as.jpg", std::ios::binary).write(reinterpret_cast<const char*>(arw.data()), std::streamsize(std::min<size_t>(arw.size(), size_t(1) << 20)));
    };
    const auto names_of = [&] {
        std::vector<std::wstring> v;
        for (const PhotoRef& p : w->source().photos) v.push_back(p.path.filename().wstring());
        return v;
    };
    const auto grid_filled = [&] {
        for (size_t i = 0; i < w->source().photos.size(); ++i)
            if (w->grid()->cell(i) == ThumbStrip::Cell::Waiting) return false;
        return true;
    };

    // --pictures <dir> --current grid: the window picture of plan 17 task 6, no checks: the library grid of the CC0 ARW, the synthetic files and the public samples
    // (S1 an Orientation 6 JPEG, S2 a 16 bit TIFF, S3 a HEIC, S4 an Orientation 8 JPEG), nothing broken
    if (!o.pictures.empty() && o.current == L"grid") {
        make_lib(false);
        std::error_code cec;
        for (const wchar_t* n : {L"Samsung_GalaxyS9_orient6_CC0.jpg", L"Nikon_D90_16bit_CC-BY-3.0.tif", L"Samsung_S21Ultra_orient8_CC-BY-SA-4.0.jpg"})
            fs::copy_file(samples / n, lib_dir / n, cec);
        fs::create_directories(o.pictures, cec);
        const std::string tag = std::string(language() == Lang::Ko ? "ko" : "en") + "-" + o.theme;
        const fs::path out = o.pictures / (L"2026-12-06_window_m7b2-grid-" + widen(tag) + L"_plan17-task6.png");
        w->open_folder(lib_dir);
        w->set_mode(Mode::Grid);
        bool ok = pump_until(grid_filled, Clock::now() + std::chrono::seconds(60));
        settle(500);
        wait_zoom_text_gone(*w);
        ok = ok && window_image(*w, w->devicePixelRatioF()).save(QString::fromStdWString(out.wstring()));
        print_line(std::string("selftest-m7b2: pictures ") + (ok ? "ok" : "FAILED") + " cells=" + std::to_string(w->source().photos.size()), o.report);
        close();
        tidy();
        if (owned(lib_dir)) fs::remove_all(lib_dir, cec);
        return ok ? 0 : 1;
    }

    // --pictures <dir>: the window picture (plan 17 task 5, step 4), no checks: the public sample S1 (CC0, an Orientation 6 JPEG) with the relative rows moved,
    // the White Balance section scrolled into view
    if (!o.pictures.empty()) {
        const fs::path s1 = (o.photos.size() > 2 ? normal_path(o.photos[2]) : fs::path()) / L"Samsung_GalaxyS9_orient6_CC0.jpg";
        if (!fs::is_regular_file(s1)) {
            print_line("selftest-m7b2: not the image sample: " + u8(s1), o.report);
            close();
            tidy();
            return 1;
        }
        std::error_code pec;
        fs::create_directories(o.pictures, pec);
        const std::string tag = std::string(language() == Lang::Ko ? "ko" : "en") + "-" + o.theme;
        const fs::path out = o.pictures / (L"2026-12-05_window_wbrel-" + widen(tag) + L"_plan17-task5.png");
        bool ok = open_file(s1);
        wait_idle();
        P().slider("wb_temp_rel")->on_value(20, false, false);
        settle(100);
        P().slider("wb_tint_rel")->on_value(-10, false, false);
        settle(100);
        P().ensureWidgetVisible(P().slider("wb_temp_rel"), 0, 150);
        wait_idle();
        wait_zoom_text_gone(*w);
        std::optional<NavImage> frame;
        w->capture_canvas([&frame](const NavImage& nav) { frame = nav; });
        ok = pump_until([&] { return frame.has_value(); }, Clock::now() + std::chrono::seconds(10)) && ok;
        ok = ok && window_image(*w, w->devicePixelRatioF(), &*frame).save(QString::fromStdWString(out.wstring()));
        print_line(std::string("selftest-m7b2: pictures ") + (ok ? "ok" : "FAILED"), o.report);
        close();
        tidy();
        return ok ? 0 : 1;
    }

    // --measure (plan 17 task 7): the public sample S1 opened five times (the small o6_8.jpg between each, so a reopen is a real open): the window's
    // open_files -> the first Load frame, one line each; no checks. The time of "a picture file opened -> the first film frame" (a RAW's target is 300 ms)
    if (o.measure) {
        const fs::path s1 = (o.photos.size() > 2 ? normal_path(o.photos[2]) : fs::path()) / L"Samsung_GalaxyS9_orient6_CC0.jpg";
        if (!fs::is_regular_file(s1)) {
            print_line("selftest-m7b2: not the image sample: " + u8(s1), o.report);
            close();
            tidy();
            return 1;
        }
        bool ok = true;
        for (int i = 1; i <= 5; ++i) {
            ok = open_file(o6) && ok;
            wait_idle();
            const auto t0 = Clock::now();
            const bool opened = open_file(s1);
            const double ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
            ok = opened && ok;
            print_line(std::format("selftest-m7b2: measure s1_open_{} first_frame_ms={:.1f}", i, ms), o.report);
            wait_idle();
        }
        close();
        if (!root.empty() && normal_path(pick_dir).wstring().starts_with(normal_path(root).wstring())) fs::remove_all(pick_dir, pick_ec);
        tidy();
        return ok ? 0 : 1;
    }

    // ---- m7b2_wb_rel
    PhotoRef o6_ref;
    std::vector<RenderSettings> settings_after;   // the three steps' settings, computed here
    size_t rel_steps = 0, rel_position = 0;
    {
        Why why;
        why("open", open_file(o6));
        wait_idle();
        o6_ref = w->source().photos[w->current()];
        const RenderSettings opened = w->settings();
        const uint64_t h0 = canvas_hash();
        print_line(std::format("selftest-m7b2: o6_hash=0x{:016X}", h0), o.report);
        why("hash0", h0 != 0);
        why("relative", P().relative() && rel_rows_shown());
        why("chips", shown_chips() == 1 && !chips().empty() && !chips()[0]->isHidden() && chips()[0]->text() == qtr(wb_preset_name(0)));
        why("no_error", errors == 0 && steps() == 0 && w->history().steps() == 0);
        SliderRow* t = P().slider("wb_temp_rel");
        SliderRow* n = P().slider("wb_tint_rel");
        why("rest", t->value() == 0 && n->value() == 0);
        // the drag: a preview while held, one step at the let-go
        t->on_value(20, true, false);
        settle(80);
        why("held_no_step", steps() == 0);
        t->on_value(20, false, false);
        settle(100);
        why("drag_one_step", steps() == 1 && w->history().steps() == 1 && control(0) == "wb_temp_rel");
        const std::wstring label = step_label("wb_temp_rel", w->settings(), kDaylightXy, P().profiles());
        why("label", label.find(L"Temperature") != std::wstring::npos && label.find(L"20") != std::wstring::npos);
        why("temp20", w->settings().wb_custom && std::abs(rel(w->settings()).temp - 20) < 1e-9 && std::abs(rel(w->settings()).tint) < 1e-9);
        settings_after.push_back(w->settings());
        why("type", type_value(n, QStringLiteral("-10")));
        why("tint_one_step", steps() == 2 && w->history().steps() == 2 && control(1) == "wb_tint_rel");
        why("tint-10", std::abs(rel(w->settings()).tint + 10) < 1e-9 && std::abs(rel(w->settings()).temp - 20) < 1e-9);
        settings_after.push_back(w->settings());
        key(Qt::CTRL | Qt::Key_Z);
        key(Qt::CTRL | Qt::Key_Z);
        wait_idle();
        why("undo_settings", w->settings() == opened && !w->settings().wb_custom && steps() == 0 && w->history().steps() == 2);
        why("undo_panel", P().shows(opened) && t->value() == 0 && n->value() == 0);
        why("undo_frame", canvas_hash() == h0);
        key(Qt::CTRL | Qt::Key_Y);
        key(Qt::CTRL | Qt::Key_Y);
        why("redo", w->settings() == settings_after[1] && steps() == 2 && P().shows(w->settings()));
        // a RAW: the K rows and three chips; back: the relative values and the History as they were
        why("raw_open", open_file(sony));
        wait_idle();
        why("raw_rows", !P().relative() && k_rows_shown() && shown_chips() == 3 && chips().size() == 3);
        why("raw_no_steps", steps() == 0);
        why("back_open", open_file(o6));
        wait_idle();
        why("back_rows", P().relative() && rel_rows_shown() && shown_chips() == 1);
        why("back_values", w->settings() == settings_after[1] && w->history().steps() == 2 && steps() == 2 && std::abs(t->value() - 20) < 1e-9 &&
                               std::abs(n->value() + 10) < 1e-9);
        // 150 typed into the box is 100
        why("type150", type_value(t, QStringLiteral("150")));
        why("clamp100", std::abs(rel(w->settings()).temp - 100) < 1e-9 && steps() == 3 && control(2) == "wb_temp_rel" && t->value() == 100);
        settings_after.push_back(w->settings());
        RenderSettings clamp_to = settings_after[1];
        set_value(clamp_to, "wb_temp_rel", typed_value(temp_c, 150), *P().photo());
        why("clamp_settings", clamp_to == settings_after[2]);
        key(Qt::CTRL | Qt::Key_Z);
        why("undo_clamp", w->settings() == settings_after[1] && steps() == 2 && w->history().steps() == 3);
        rel_steps = w->history().steps(), rel_position = steps();
        check("m7b2_wb_rel", why.s.empty(), why.s);
    }

    // ---- the record file as expected, and the catalog reopened
    {
        Why why;
        EditStore* store = w->edits();
        why("store", store != nullptr);
        if (store) {
            store->flush();
            const fs::path file = store->dir() / (photo_key(o6_ref) + ".json");
            std::optional<PhotoRecord> rec = store->load(o6_ref);
            why("record", rec.has_value() && rec->steps.size() == 3 && rec->position == 2);
            if (rec && rec->steps.size() == 3) {
                for (size_t i = 0; i < 3; ++i) {
                    const bool own_auto = rec->steps[i].settings.auto_exposure;   // plan 25c: the record keeps the photo's own auto flag, the screen shows the entry under the switch
                    rec->steps[i].settings = settings_after[i];
                    rec->steps[i].settings.auto_exposure = own_auto;
                }
                rec->start = w->history().start();
                EditStore expected(expected_dir);
                expected.save(*rec);
                expected.flush();
                const std::regex rev(R"("rev":\d+)");
                const auto text = [&](const fs::path& f) {
                    const Bytes b = slurp(f);
                    return std::regex_replace(std::string(b.begin(), b.end()), rev, "\"rev\":0");
                };
                const std::string real = text(file), want = text(expected_dir / file.filename());
                why("bytes", !real.empty() && real == want);
                why("version", real.find(std::format("\"version\":{}", kRecordVersion)) != std::string::npos);
                // the fields only: no relative key in any settings (a step's control id names the row, as ever)
                why("fields", real.find("\"wb_temp_rel\":") == std::string::npos && real.find("\"wb_tint_rel\":") == std::string::npos &&
                                  real.find("\"wb_custom\":") != std::string::npos);
            }
        }
        const Bytes before = store ? slurp(store->dir() / (photo_key(o6_ref) + ".json")) : Bytes();
        close();
        const std::string up = start(/*create=*/false);
        why("reopen", up.empty());
        if (up.empty()) {
            why("open_again", open_file(o6));
            wait_idle();
            why("history_same", w->history().steps() == rel_steps && steps() == rel_position && w->settings() == settings_after[1]);
            why("rows_again", w->adjustments().relative() && rel_rows_shown());
            if (EditStore* s2 = w->edits()) {
                s2->flush();
                why("file_same", slurp(s2->dir() / (photo_key(o6_ref) + ".json")) == before);
            }
        }
        check("m7b2_wb_record", why.s.empty(), why.s);
    }

    // ---- m7b2_wb_paste
    {
        Why why;
        why("raw_open", open_file(sony));
        wait_idle();
        const size_t raw_steps = steps();
        chips()[2]->click();   // Tungsten
        settle(100);
        why("tungsten_step", steps() == raw_steps + 1 && control(raw_steps) == "wb_preset");
        w->set_copy_mask(mask_of({std::string(copy_group_id(CopyGroup::WhiteBalance))}));
        w->copy_settings(false);
        why("copied", w->copied().has_value() && w->copied()->settings.wb_custom);
        why("jpeg_open", open_file(pick));
        wait_idle();
        const RenderSettings before = w->settings();
        const size_t s0 = steps();
        w->paste_settings();
        settle(300);
        why("paste_one_step", steps() == s0 + 1 && w->history().steps() == s0 + 1 && control(s0) == "paste_settings");
        SliderRow* t = P().slider("wb_temp_rel");
        const std::wstring box = value_text(temp_c, t->value());
        why("box", box == L"-197" || box == L"-196");
        why("end", t->track_t(t->value()) == 0.0);
        why("pasted_absolute", w->settings().wb_custom && w->settings().wb_temperature_k == w->copied()->settings.wb_temperature_k);
        key(Qt::CTRL | Qt::Key_Z);
        why("undo", w->settings() == before && steps() == s0);
        check("m7b2_wb_paste", why.s.empty(), why.s);
    }

    // ---- m7b2_wb_pick_rotated
    {
        Why why;
        why("open", open_file(pick));
        wait_idle();
        const raw::LinearImage& in = w->decode()->image;
        why("upright", in.width == kStoredH && in.height == kStoredW);
        const int r = pick_radius(std::max(in.width, in.height));
        const Vec2 warm_at{48.5, 64.5}, cool_at{144.5, 192.5};   // upright pixels: the middle of the warm quarter, a place of the rest
        const Vec3 warm = patch_mean_of(in, warm_at, r), cool = patch_mean_of(in, cool_at, r);
        why("decode_warm", warm[0] > warm[2] * 1.2 && cool[2] > cool[0] * 1.1);   // the decode is upright with the warm quarter at its top left
        const QSize shown = w->shown_size();
        const auto lp = [&](Vec2 p) { return at(p[0] * shown.width() / in.width, p[1] * shown.height() / in.height); };
        const size_t s0 = steps();
        const RenderSettings before = w->settings();
        why("relative", P().relative());
        key(Qt::Key_W);
        click(lp(warm_at));
        why("one_step", steps() == s0 + 1 && control(s0) == "wb_pick");
        why("label", step_label("wb_pick", w->settings(), *P().photo(), P().profiles()) == std::wstring(tr(Str::WbSelector)));
        why("not_clamped", w->status() != std::wstring(tr(Str::WbPickClamped)));
        const RenderSettings warm_result = w->settings();
        const Vec2 xy = *P().photo();
        const auto residual = [&](const RenderSettings& s, Vec3 mean) {   // max(|log R/G|, |log B/G|) of the patch after the settings' matrix
            const Vec3 c = wb_matrix(w->renderer()->baked(), xy, cct_duv_to_xy(s.wb_temperature_k, s.wb_tint / kTintScale)) * mean;
            return std::max(std::abs(std::log(c[0] / c[1])), std::abs(std::log(c[2] / c[1])));
        };
        why("grey", warm_result.wb_custom && residual(warm_result, warm) < 0.02);
        why("rel_range", std::abs(rel(warm_result).temp) <= 100 + 1e-9 && std::abs(rel(warm_result).tint) <= 100 + 1e-9);
        key(Qt::CTRL | Qt::Key_Z);
        why("undo", w->settings() == before && steps() == s0);
        key(Qt::Key_W);
        click(lp(cool_at));
        why("other_step", steps() == s0 + 1 && control(s0) == "wb_pick");
        why("other_differs", w->settings() != warm_result);
        key(Qt::CTRL | Qt::Key_Z);
        why("undo_other", w->settings() == before && steps() == s0);
        check("m7b2_wb_pick_rotated", why.s.empty(), why.s);
    }

    // ---- m7b2_wb_history_labels (task 5 review M2): a ProPhoto TIFF (a D50 white, not D65) with a relative step; open another file and come back:
    // the History row must read the file's own white as soon as the file is open (on_photo), not the D65 fallback of show_index
    {
        Why why;
        const fs::path pro = synth / L"prophoto_16.tif";
        why("pro_open", open_file(pro));
        wait_idle();
        const std::optional<Vec2> white = P().photo();
        why("pro_white", white.has_value() && std::abs((*white)[0] - kDaylightXy[0]) + std::abs((*white)[1] - kDaylightXy[1]) > 1e-3);
        const size_t s0 = steps();
        P().slider("wb_temp_rel")->on_value(20, false, false);
        settle(100);
        why("pro_step", steps() == s0 + 1 && control(s0) == "wb_temp_rel");
        const RenderSettings made = w->settings();
        const std::wstring real = step_label("wb_temp_rel", made, white.value_or(kDaylightXy), P().profiles());
        why("labels_differ", real != step_label("wb_temp_rel", made, kDaylightXy, P().profiles()));   // else the check below proves nothing
        why("other_open", open_file(o6));
        wait_idle();
        why("pro_again", open_file(pro));
        wait_idle();
        HistoryList* list = w->history_list();
        why("label_text", list->rows() == w->history().steps() + 1 && list->text(w->history().steps()) == real);
        check("m7b2_wb_history_labels", why.s.empty(), why.s);
    }

    // ---- m7b2_folder (Review 4): a folder of every input format and four that cannot be opened, through the folder list, the walk with the arrow key, Ctrl+Shift+O's
    // open_files, a drop and Import
    size_t expected_errors = 0;   // the load errors this test makes on purpose (the broken files at the first place of a list)
    {
        Why why;
        make_lib(true);
        const auto before = listing(lib_dir);
        const std::set<std::wstring> broken = {L"half.jpg", L"cmyk.jpg", L"x.heic", L"arw_as.jpg"};
        const size_t errors0 = errors;
        const Clock::time_point t0 = Clock::now();
        w->open_folder(lib_dir);
        const std::vector<std::wstring> listed = names_of();
        why("count", listed.size() == (have_heic ? 9u : 8u) && before.size() == listed.size());
        w->set_mode(Mode::Grid);
        ThumbStrip* grid = w->grid();
        why("drawn", pump_until(grid_filled, t0 + std::chrono::seconds(10)));
        std::string cells;
        for (size_t i = 0; i < listed.size(); ++i) {
            const PhotoRef& p = w->source().photos[i];
            const std::shared_ptr<const Thumb> t = grid->cache().get(photo_key(p));
            const bool bad = broken.contains(listed[i]), pic = grid->cell(i) == ThumbStrip::Cell::Picture;
            const bool good = bad ? grid->cell(i) == ThumbStrip::Cell::NoPreview && t && !t->error.empty() : pic && t && t->error.empty();
            if (!good) cells += " " + narrow(listed[i]) + (t && !t->error.empty() ? ":" + narrow(t->error) : "");
            if (listed[i] == L"o6_8.jpg") why("thumb_portrait", t && t->width == 48 && t->height == 64);
        }
        why(("cells" + cells).c_str(), cells.empty());
        {   // the broken cells draw the same ink as a failed RAW did (No preview text on the plot colour)
            const QImage img = window_image(*w, w->devicePixelRatioF());
            size_t inked = 0, bad_cells = 0;
            for (size_t i = 0; i < listed.size(); ++i) {
                if (!broken.contains(listed[i])) continue;
                ++bad_cells;
                const Box c = grid->cell_rect(i);
                const QRect plot = device_box(grid, fit_in({c.x, c.y, c.w, c.w}, theme::kCellPad, 3, 2), img.devicePixelRatio());
                inked += ink_of(img, plot.adjusted(1, 1, -1, -1), QColor(QRgb(style::ui().plot)).rgb()).rows > 0;
            }
            why("ink", bad_cells == 4 && inked == bad_cells);
        }
        // the arrow key to the end: every photo arrives or says why, nothing hangs
        w->set_mode(Mode::Loupe);
        std::string walk;
        size_t bad_seen = 0;
        for (size_t i = 0; i < listed.size(); ++i) {
            const size_t before_errors = i == 0 ? errors0 : errors;
            if (i > 0) w->action(Act::NextPhoto)->trigger();
            const uint64_t g = w->generation();
            const bool arrived = pump_until([&] { return first_frame(g, JobKind::Load) || errors > before_errors; }, Clock::now() + std::chrono::seconds(60));
            const bool bad = broken.contains(listed[i]);
            const std::wstring status = w->status();
            const bool said = errors == before_errors + 1 && status.starts_with(tr(Str::ErrorLoad)) && status.find(listed[i]) != std::wstring::npos;
            bad_seen += bad && said;
            if ((!arrived || w->current() != i || bad) ? (!said || !bad || w->current() != i) : errors != before_errors) walk += " " + narrow(listed[i]) + (arrived ? "" : ":hang");
        }
        why(("walk" + walk).c_str(), walk.empty() && bad_seen == 4);
        // the list from Ctrl+Shift+O (open_files), from a drop, and from Import: the same photos in the folder list's order
        std::vector<fs::path> files;
        for (auto it = listed.rbegin(); it != listed.rend(); ++it) files.push_back(lib_dir / *it);   // handed in the reverse order
        w->open_files(files);
        why("open_files_order", names_of() == listed);
        settle(300);
        {
            QMimeData mime;
            QList<QUrl> urls;
            for (const fs::path& f : files) urls << QUrl::fromLocalFile(QString::fromStdWString(f.wstring()));
            mime.setUrls(urls);
            QDragEnterEvent enter(QPoint(10, 10), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
            QCoreApplication::sendEvent(w->canvas(), &enter);
            QDropEvent dropped(QPointF(10, 10), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
            QCoreApplication::sendEvent(w->canvas(), &dropped);
            why("drop_order", enter.isAccepted() && dropped.isAccepted() && names_of() == listed);
        }
        settle(300);
        const size_t catalog_before = w->catalog() ? w->catalog()->photos().size() : 0;
        w->import_files(files);
        settle(300);
        size_t in_catalog = 0;
        if (w->catalog())
            for (const PhotoRef& c : w->catalog()->photos())
                for (const std::wstring& n : listed) in_catalog += c.path.filename().wstring() == n && c.path.parent_path() == normal_path(lib_dir);
        why("import", w->catalog() && in_catalog == listed.size() && w->catalog()->photos().size() >= catalog_before);
        why("folder_same", listing(lib_dir) == before);
        expected_errors = errors;
        why("errors_only_broken", errors - errors0 >= 4);
        check("m7b2_folder", why.s.empty(), why.s);
        line += have_heic ? " heic=in" : " heic=absent";
    }

    // ---- m7b2_open_records (P17-R13): each format opened through the library: no History step, no record before an edit; one exposure change is one step and a record,
    // Ctrl+Z undoes it; the same as the CC0 ARW does
    {
        Why why;
        std::string arw_rule;
        std::vector<std::wstring> kinds = {L"sony.ARW", L"o6_8.jpg", L"p3_16.tif", L"png16_p3.png"};
        if (have_heic) kinds.push_back(L"s3.heic");
        for (const std::wstring& name : kinds) {
            const bool opened = open_file(lib_dir / name);
            wait_idle();
            const PhotoRef ref = opened ? w->source().photos[w->current()] : PhotoRef{};
            EditStore* store = w->edits();
            std::string rule;
            if (opened && store) {
                const fs::path file = store->dir() / (photo_key(ref) + ".json");
                store->flush();
                rule += std::format("open:steps={}/{},record={};", steps(), w->history().steps(), fs::exists(file));
                const RenderSettings start_settings = w->settings();
                P().slider("exposure_ev")->on_value(0.5, false, false);
                settle(100);
                store->flush();
                rule += std::format("edit:steps={}/{},changed={},record={};", steps(), w->history().steps(), w->settings() != start_settings, fs::exists(file));
                key(Qt::CTRL | Qt::Key_Z);
                store->flush();
                rule += std::format("undo:steps={}/{},same={},record={};", steps(), w->history().steps(), w->settings() == start_settings, fs::exists(file));
                key(Qt::CTRL | Qt::Key_Y);
                rule += std::format("redo:steps={}/{},changed={}", steps(), w->history().steps(), w->settings() != start_settings);
            }
            if (name == L"sony.ARW") arw_rule = rule;
            why(("rule_" + narrow(name) + "_" + rule).c_str(), !rule.empty() && rule == arw_rule && rule.find("open:steps=0/0,record=false;edit:steps=1/1,changed=true,record=true;") == 0);
        }
        check("m7b2_open_records", why.s.empty(), why.s);
    }

    // ---- m7b2_rotated (Review 1): the Orientation 6 JPEG (stored 64 x 48, upright 48 x 64) is upright on the canvas, in the Navigator and in its grid cell; exported with a quarter
    // turn from the crop mode it is 64 x 48, without it 48 x 64 with Orientation 1
    {
        Why why;
        std::error_code ec;
        fs::create_directories(out_dir, ec);
        why("open", open_file(lib_dir / L"o6_8.jpg"));
        wait_idle();
        const raw::LinearImage& in = w->decode()->image;
        why("upright", in.width == 48 && in.height == 64);
        why("shown", w->shown_size().height() > w->shown_size().width());
        std::optional<NavImage> frame;
        w->capture_canvas([&frame](const NavImage& n) { frame = n; });
        bool canvas_upright = false;   // the canvas is wider than the picture: the picture is the box of the pixels unlike the corner's
        if (pump_until([&] { return frame.has_value(); }, Clock::now() + std::chrono::seconds(10)) && !frame->bgra.empty()) {
            const auto differs = [](uint32_t a, uint32_t b) {
                for (const int sh : {0, 8, 16})
                    if (std::abs(int((a >> sh) & 255u) - int((b >> sh) & 255u)) > 12) return true;
                return false;
            };
            int x0 = frame->width, x1 = -1, y0 = frame->height, y1 = -1;
            for (int y = 0; y < frame->height; ++y)
                for (int x = 0; x < frame->width; ++x)
                    if (differs(frame->bgra[size_t(y) * size_t(frame->width) + size_t(x)], frame->bgra[0])) x0 = std::min(x0, x), x1 = std::max(x1, x), y0 = std::min(y0, y), y1 = std::max(y1, y);
            canvas_upright = x1 > x0 && y1 > y0 && (y1 - y0) > (x1 - x0);
        }
        why("canvas", canvas_upright);
        why("navigator", !w->navigator()->image().isNull() && w->navigator()->image().height() > w->navigator()->image().width());
        w->set_mode(Mode::Grid);
        why("cell", pump_until([&] { return w->grid()->cell(0) == ThumbStrip::Cell::Picture; }, Clock::now() + std::chrono::seconds(10)) &&
                        w->grid()->picture_box(0).h > w->grid()->picture_box(0).w);
        w->set_mode(Mode::Develop);
        wait_idle();
        std::optional<ExportDone> done;
        w->on_export = [&](const ExportDone& d) { done = d; };
        const auto export_now = [&](const fs::path& f) -> std::string {   // the export of the window's settings to f; "" when written
            done.reset();
            fs::remove(f, ec);
            w->export_to(f, /*tiff=*/false, 95, w->settings(), false, ExportSpace::sRGB, ExportResize{}, {});
            if (!pump_until([&] { return done.has_value(); }, deadline)) return "hang";
            wait_idle();
            return narrow(done->error);
        };
        const auto upright_ok = [&](const fs::path& f) {   // WIC reads the file back with its own Orientation applied
            const raw::RawInfo r = raw::read_info(f);
            const Bytes b = slurp(f);
            const Bytes one = with_orientation(b, 1);
            return std::make_tuple(r.width, r.height, one.empty() || one == b);   // no Orientation tag, or 1
        };
        why("export_plain", export_now(out_dir / L"o6_plain.jpg").empty() && upright_ok(out_dir / L"o6_plain.jpg") == std::make_tuple(48, 64, true));
        const size_t s0 = steps();
        key(Qt::Key_R);
        why("crop_mode", w->crop_mode());
        key(QKeyCombination(Qt::ControlModifier, Qt::Key_BracketRight));
        key(Qt::Key_Return);
        why("turned", !w->crop_mode() && w->settings().geometry.turn == 1 && steps() == s0 + 1);
        why("export_turned", export_now(out_dir / L"o6_turned.jpg").empty() && upright_ok(out_dir / L"o6_turned.jpg") == std::make_tuple(64, 48, true));
        key(Qt::CTRL | Qt::Key_Z);
        why("undo_turn", w->settings().geometry.turn == 0 && steps() == s0);
        w->on_export = {};
        check("m7b2_rotated", why.s.empty(), why.s);
    }

    // ---- m7b2_export: a JPEG with the camera's EXIF (the allow-listed tags of the CC0 ARW, written by the app's own writer) opened and exported: the file's allow-listed
    // tags are the source's (read back through WIC); exporting onto the JPEG itself is refused and its bytes stay
    {
        Why why;
        std::error_code ec;
        fs::create_directories(out_dir, ec);
        const raw::ExifTags camera = raw::read_header(sony).exif;
        why("camera_exif", camera.size() >= 5);
        const fs::path lock_dir = parent / (stem + L"-lock");   // the folder source: camera.jpg (open), other.jpg (listed), p.tif (the catalog's copy lives in lib_dir)
        if (owned(lock_dir)) fs::remove_all(lock_dir, ec);
        fs::create_directories(lock_dir, ec);
        const fs::path src = lock_dir / L"camera.jpg", other = lock_dir / L"other.jpg";
        {
            std::vector<float> rgb(size_t(64) * 48 * 3);
            for (size_t i = 0; i < rgb.size(); ++i) rgb[i] = 0.2f + 0.6f * float(i % 191) / 191.0f;
            write_jpeg8(src, rgb, 64, 48, 100, camera);
            fs::copy_file(src, other, ec);
        }
        const raw::ExifTags source_tags = raw::read_header(src).exif;
        why("source_tags", source_tags.size() == camera.size());
        w->open_folder(lock_dir);   // the folder source: both JPEGs are listed, camera.jpg is open
        why("open", loaded() && names_of() == std::vector<std::wstring>{L"camera.jpg", L"other.jpg"} && w->photo() == src);
        wait_idle();
        std::optional<ExportDone> done;
        w->on_export = [&](const ExportDone& d) { done = d; };
        const auto export_now = [&](const fs::path& f, bool replace, bool tiff = false) -> std::string {   // "refused" when export_to posted nothing
            done.reset();
            w->export_to(f, tiff, 95, w->settings(), replace, ExportSpace::sRGB, ExportResize{}, {});
            if (w->status_is(Str::ErrorExportIsPhoto)) return "refused";
            if (!pump_until([&] { return done.has_value(); }, deadline)) return "hang";
            wait_idle();
            return narrow(done->error);
        };
        const fs::path out = out_dir / L"camera_out.jpg";
        fs::remove(out, ec);
        why("exported", export_now(out, false).empty() && fs::is_regular_file(out));
        const raw::ExifTags out_tags = fs::is_regular_file(out) ? raw::read_header(out).exif : raw::ExifTags{};
        bool same = out_tags.size() == source_tags.size();
        for (size_t i = 0; same && i < out_tags.size(); ++i)
            same = out_tags[i].ifd0 == source_tags[i].ifd0 && out_tags[i].id == source_tags[i].id && out_tags[i].type == source_tags[i].type &&
                   out_tags[i].count == source_tags[i].count && out_tags[i].raw == source_tags[i].raw;
        why("exif_same", same);
        // T6-R1: an export never writes over a photo of the library, Replace or not. The dialog's own predicate (export_refused with the window's is_original) and
        // export_to; every refusal leaves the bytes as they were.
        const auto dialog_refuses = [&](const fs::path& p) { return export_refused(p, w->photo(), [&](const fs::path& q) { return w->is_original(q); }); };
        const auto refused_case = [&](const char* name, const fs::path& target, bool tiff) {
            const Bytes before = slurp(target);
            const bool dialog = dialog_refuses(target);
            // ask_export's refusal loop (plan 30 task 4) is tested in tests/test_app_export_dialog.cpp; here the predicate and the writer's answer
            const std::string r = export_now(target, /*replace=*/true, tiff);
            why((std::string("refused_") + name).c_str(), dialog && r == "refused" && !slurp(target).empty() && slurp(target) == before);
        };
        refused_case("open_jpg", src, false);                              // (a) the open JPEG
        refused_case("listed_jpg", other, false);                          // (b) another listed JPEG of the folder, replace=true
        fs::path upper = lock_dir / L"CAMERA.JPG";                         // the same file spelled in upper case
        why("upper_case", dialog_refuses(upper));
        refused_case("catalog_tif", lib_dir / L"p3_16.tif", true);        // (c) a photo of the catalog in another folder (imported by m7b2_folder)
        // (d) an earlier export that is not in the library is replaceable
        const Bytes first = slurp(out);
        why("replace_earlier", !dialog_refuses(out) && export_now(out, true).empty() && !slurp(out).empty());
        // (e) the writer thread asks again: the target becomes a listed photo after the post
        const fs::path late = out_dir / L"late.jpg";
        fs::copy_file(out, late, fs::copy_options::overwrite_existing, ec);
        const Bytes late_bytes = slurp(late);
        w->renderer()->export_write_hook_for_test = [&] { w->originals()->add(late); };
        const std::string late_result = export_now(late, true);
        w->renderer()->export_write_hook_for_test = {};
        why("refused_late", late_result == narrow(std::wstring(tr(Str::ErrorExportIsPhoto))) && slurp(late) == late_bytes);
        // the writer never replaces an existing file without the flag either
        const Bytes bytes = slurp(out);
        why("writer_refuses", !export_now(out, false).empty() && slurp(out) == bytes);
        w->on_export = {};
        if (owned(lock_dir)) fs::remove_all(lock_dir, ec);
        check("m7b2_export", why.s.empty(), why.s);
    }

    check("config", config_stamp() == stamp_before && listing(cc0) == cc0_before && errors == expected_errors);
    {
        check("synth_untouched", listing(synth) == synth_o6);   // nothing new in the image_decode folder either
    }
    close();
    tidy();
    for (const fs::path* d : {&lib_dir, &out_dir})
        if (owned(*d)) fs::remove_all(*d, pick_ec);
    if (!root.empty() && normal_path(pick_dir).wstring().starts_with(normal_path(root).wstring())) fs::remove_all(pick_dir, pick_ec);
    print_line(line + (all ? " PASS" : " FAIL"), o.report);
    return all ? 0 : 1;
}

}  // namespace otaru::app
