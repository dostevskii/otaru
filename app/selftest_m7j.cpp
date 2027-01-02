#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QCoreApplication>
#include <QKeyCombination>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QScrollBar>
#include <QTimer>
#include <QToolButton>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstring>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <system_error>
#include <vector>

#include "app/app_config.hpp"
#include "app/border_screen.hpp"
#include "app/canvas_widget.hpp"
#include "app/catalog.hpp"
#include "app/controls.hpp"
#include "app/copy_dialog.hpp"
#include "app/edits.hpp"
#include "app/edits_json.hpp"
#include "app/film_border.hpp"
#include "app/film_key.hpp"
#include "app/info.hpp"
#include "app/library.hpp"
#include "app/library_steps.hpp"
#include "app/lut_dialog.hpp"
#include "app/main_window.hpp"
#include "app/panel.hpp"
#include "app/platform.hpp"
#include "app/presets.hpp"
#include "app/qtr.hpp"
#include "app/selftest.hpp"
#include "app/selftest_util.hpp"
#include "app/strings.hpp"
#include "app/theme.hpp"
#include "app/view.hpp"
#include "app/widgets.hpp"
#include "display/display_color.hpp"
#include "engine/film_marks.hpp"
#include "engine/settings_json.hpp"
#include "raw/raw_decode.hpp"

namespace otaru::app {

namespace fs = std::filesystem;

namespace {

using Json = nlohmann::json;

constexpr const char* kPhotoA = "Canon_EOS_6D_Mark_II_RAW_32.CR2";
constexpr const char* kPhotoB = "Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF";
constexpr const char* kPhotoC = "Sony_ILCE-7M4_14bit_32.ARW";

// FNV-1a 64 of the Load frame's full output (the float bits) of the Canon CR2 above with the app's Portra 400 start (portra_start) and no
// mark, as the last build before plan 15 (main d970108, the same selftest probe) made it: marks off must stay bit-identical to it.
constexpr uint64_t kMarksOffHash = 0xf05d4feeedd7122aull;   // 2026-12-31: made again with expose.comp `precise` (spec item 149), as test_bitexact's film rows; before: 0x5762de4fd96cb5b6

std::string bytes_of(const fs::path& f) {
    std::ifstream in(f, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// The failed parts of one check, named
struct Why {
    std::string s;
    void operator()(const char* part, bool ok) {
        if (!ok) s += std::string(s.empty() ? "" : ",") + part;
    }
};

// The GPU thread's read-back of every full render put on screen (RenderThread::on_full_pixels): its hash, and one copy when asked for
struct Grab {
    std::atomic<uint64_t> hash{0}, count{0};
    std::atomic<bool> want{false};
    std::atomic<bool> enabled{true};   // off while the UI thread's gaps are measured: the hook hashes 300 MB on the GPU thread
    std::vector<float> px;   // read only while count has passed the want
};

// A copy of `from` with the Exif capture time (0x9003) renamed to a tag nobody reads: the same photo without a capture time. False when
// `from` is not TIFF-shaped or has no such tag.
bool make_without_capture_time(const fs::path& from, const fs::path& to) {
    std::error_code ec;
    fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec);
    if (ec) return false;
    std::fstream f(to, std::ios::in | std::ios::out | std::ios::binary);
    unsigned char h[8];
    f.read(reinterpret_cast<char*>(h), 8);
    if (!f || !((h[0] == 'I' && h[1] == 'I') || (h[0] == 'M' && h[1] == 'M'))) return false;
    const bool le = h[0] == 'I';
    const auto u16 = [&](const unsigned char* p) { return le ? uint32_t(p[0] | p[1] << 8) : uint32_t(p[1] | p[0] << 8); };
    const auto u32 = [&](const unsigned char* p) {
        return le ? uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24
                  : uint32_t(p[3]) | uint32_t(p[2]) << 8 | uint32_t(p[1]) << 16 | uint32_t(p[0]) << 24;
    };
    // the entries of the IFD at `off`: (position of the entry, tag, value field)
    const auto entries = [&](uint32_t off) {
        std::vector<std::tuple<std::streamoff, uint32_t, uint32_t>> v;
        f.clear();
        f.seekg(off);
        unsigned char n2[2];
        f.read(reinterpret_cast<char*>(n2), 2);
        if (!f) return v;
        const uint32_t n = u16(n2);
        for (uint32_t i = 0; i < n; ++i) {
            const std::streamoff at = std::streamoff(off) + 2 + 12 * std::streamoff(i);
            unsigned char e[12];
            f.seekg(at);
            f.read(reinterpret_cast<char*>(e), 12);
            if (!f) break;
            v.emplace_back(at, u16(e), u32(e + 8));
        }
        return v;
    };
    for (const auto& [at0, tag0, val0] : entries(u32(h + 4)))
        if (tag0 == 0x8769)
            for (const auto& [at, tag, val] : entries(val0))
                if (tag == 0x9003) {
                    const unsigned char other[2] = {le ? (unsigned char)0xFE : (unsigned char)0xA9, le ? (unsigned char)0xA9 : (unsigned char)0xFE};
                    f.clear();
                    f.seekp(at);
                    f.write(reinterpret_cast<const char*>(other), 2);
                    f.flush();
                    return bool(f);
                }
    return false;
}

double luma8(uint32_t v) { return 0.2126 * ((v >> 16) & 255) + 0.7152 * ((v >> 8) & 255) + 0.0722 * (v & 255); }

}  // namespace

int m7j_measure(const Options& o);   // below

// --selftest-m7j <CC0 folder> --data-dir <d> [--folder <dir> --measure] (plan 15 task 8, P15-R1..R12, M7j): the film border, date stamp, light
// leak, the .cube LUT window and the vectorscope end to end on the real window with Qt events. <CC0 folder> is read only. Test catalogs under
// the build tree: A = <d> (the three CC0 photos and a copy of the first without a capture time), B = <stem>-2.otaru (a version 9 record),
// <stem>-app.json the window's scratch app.json, <stem>-presets.json its presets, <stem>-out the exports, the .cube files and the copy.
// Checks, in order (each named in the result line):
// - marks_off_hash: the first photo's Load frame (Portra, no mark) hashes as the build before plan 15 made it (kMarksOffHash);
// - leak: the burnt start of the roll on the left: the picture differs near it and not at the opposite one; the Amount drag is ONE History step and the info line
//   names it; two undos return the canvas to leak off; New Leak changes the picture and its undo restores it; two photos have different seeds
//   and a paste of every group keeps each its own;
// - stamp: on for a photo with a capture time: a lit area in the corner; the corner and the format change the picture; exposure +1 EV
//   leaves it as it is; with the 35 mm border round it, it stays in the photo's corner; a photo without a capture time shows nothing and the
//   info line says so once;
// - border (plan 35): Black, White, Film35 and Film leave the full render, the histogram and the Navigator bit for bit; the Fit view shows
//   the exported file's border (each margin's mean colour within 2/255 through the monitor LUT); the 100 % view shows none;
// - canvas_equals_export: for the leak, the stamp, the border and all three: a 16-bit sRGB TIFF at the photo's size against the full render
//   the screen showed, mean |file - screen| <= 0.5 code;
// - copy: Copy Settings with only Border and Paste to two photos (the border, not the leak; one library step; undo bit for bit); Save as
//   Preset "Frame" and Apply (one step; undo);
// - reset: Reset Settings on two photos with all three on clears them, the seeds stay; one library step; undo restores;
// - record: the catalog closed and opened again keeps the three sections; a version 9 record opens unchanged and is written as version 10
//   by the first edit;
// - lut_dialog: File > Export LUT... cancelled writes nothing; accepted with 17 writes a .cube of 4,913 entries into the test folder and
//   leaves the history and the record as they were; a path in a photo folder is refused;
// - lut_busy: while a 65 point LUT bakes a key is handled, the UI thread's gap stays <= 100 ms and an Export queued behind completes,
//   the gap <= 100 ms while it runs too; lut_queue: eight 65 point bakes and an Export queued, the gap <= 100 ms until all are done
//   (task 8a fix: the LUT writer thread's exit had frozen the process for ~1.5 s);
// - vectorscope: chosen in the scope card the counts arrive (pass Vector) and the card draws a trace (>= kTraceMin pixels in the 100 %
//   circle, task 8c), a B&W picture's chroma is at the centre, the choice is in the
//   scratch app.json and comes back after a restart; a folded card and Library mode count nothing;
// - layout_min: 1,100 x 718, English and Korean: the new sections scroll in the panel, the copy dialog fits, the scope head fits;
// - no_film: film None greys Light Leak and Date Stamp and keeps Border working;
// - config: the user's app.json, edits\, cache\thumbs\, Documents\OTARU and the CC0 folder untouched.
// --pictures <dir>: the window pictures of this --lang and --theme (lut, marks, border, stamp, leak, vector; en dark_gray also border_black and
// border_white) of the third CC0 photo, instead of testing (plan 15 task 8b); FAIL when the vector picture shows no trace (task 8c).
// --folder <dir> --measure: the photos of that folder (read only: the owner's 3,708) stepped through with all three marks on (record only
// but the UI thread's gap <= 100 ms). Exit 0 when every check passes, else 1.
int selftest_m7j(const Options& o) {
    if (o.measure) return m7j_measure(o);
    if (o.data_dir.empty() || o.photo.empty()) {
        print_line("selftest-m7j: usage error: --selftest-m7j <CC0 folder> --data-dir <d>", o.report);
        return 1;
    }
    const fs::path a = normal_path(o.data_dir), parent = a.parent_path(), root = build_root(), cc0 = normal_path(o.photo);
    const std::wstring stem = a.stem().wstring();
    const fs::path b = parent / (stem + L"-2.otaru"), app_json = parent / (stem + L"-app.json"),
                   presets_file = parent / (stem + L"-presets.json"), out = parent / (stem + L"-out");
    const fs::path pa = cc0 / kPhotoA, pb = cc0 / kPhotoB, pc = cc0 / kPhotoC, ps = out / L"photos" / L"No_Capture_Time.CR2";
    for (const fs::path& f : {pa, pb, pc})
        if (!fs::is_regular_file(f)) {
            print_line("selftest-m7j: not a CC0 sample: " + u8(f), o.report);
            return 1;
        }
    {
        std::vector<fs::path> args{o.photo};
        if (const fs::path def = default_catalog_path(documents_folder()); !def.empty()) args.push_back(def);
        for (const fs::path& dir : {b})
            if (const std::string why = catalog_dir_refusal(dir, root, args); !why.empty()) {
                print_line("selftest-m7j: data-dir refused: " + why, o.report);
                return 1;
            }
        if (const std::string why = data_dir_refusal(out, root, args); !why.empty()) {
            print_line("selftest-m7j: data-dir refused: " + why, o.report);
            return 1;
        }
    }
    const auto tidy = [&] {
        clean_data_dir(b, root);
        std::error_code ec;
        fs::remove(app_json, ec);
        fs::remove(presets_file, ec);
        fs::remove_all(out, ec);   // a folder this test made, under the build tree (data_dir_refusal took it)
    };
    tidy();
    std::error_code ec;
    fs::create_directories(out / L"photos", ec);   // the photo without a capture time is in a folder of its own: the LUT files go beside it, never in a photo folder
    const auto cc0_before = listing(cc0);
    const auto stamp_before = config_stamp();
    const auto deadline = Clock::now() + std::chrono::seconds(1500);
    std::string line = "selftest-m7j:", records;
    bool all = true;
    const auto check = [&](const char* name, bool ok, const std::string& why = {}) {
        line += std::string(" ") + name + (ok ? "=ok" : why.empty() ? "=WRONG" : "=WRONG(" + why + ")");
        all = all && ok;
    };
    const auto rec = [&](const std::string& s) { records += " " + s; };
    const auto finish = [&](bool pass) {
        tidy();
        const bool untouched = config_stamp() == stamp_before && listing(cc0) == cc0_before;
        line += std::string(" config=") + (untouched ? "ok" : "WRONG");
        pass = pass && untouched;
        print_line(line + records, o.report);
        return pass ? 0 : 1;
    };
    if (!make_without_capture_time(pa, ps)) {
        print_line("selftest-m7j: could not make the photo without a capture time", o.report);
        tidy();
        return 1;
    }

    std::vector<FrameTimes> seen;
    Grab grab;
    std::vector<ScopeData> scopes;
    std::optional<NavImage> nav;
    std::optional<ExportDone> exported;
    std::vector<LutDone> luts;
    std::vector<Clock::time_point> lut_at;   // when each LutDone reached the UI thread
    std::unique_ptr<MainWindow> w;
    std::unique_ptr<RealMouseGuard> guard;
    std::wstring preset_name = L"Frame";
    bool preset_border_only = false;
    bool first_window = true;
    const auto start = [&](const fs::path& catalog, bool create) -> std::string {   // empty: up; else why not
        auto n = std::make_unique<MainWindow>(/*activate=*/false);
        n->config_path = app_json;
        const AppConfig cfg = load_app_config(app_json);   // what main() restores
        n->set_copy_mask(cfg.copy_mask);
        n->set_scope(cfg.scope, cfg.waveform, cfg.wave_scale);
        n->set_lut_last(cfg.lut_size, cfg.lut_input, cfg.lut_output);
        n->presets_path = presets_file;
        n->reload_presets();
        n->show_box = [](QMessageBox&) {};
        n->show_copy_dialog = [&](CopyDialog& dlg) {
            if (QLineEdit* e = dlg.findChild<QLineEdit*>()) e->setText(QString::fromStdWString(preset_name));
            if (preset_border_only)   // Save as Preset starts with the look bundle: only Border stays checked
                for (QCheckBox* box : dlg.findChildren<QCheckBox*>()) box->setChecked(box->text() == qtr(copy_group_title(CopyGroup::Border)));
            return true;
        };
        if (first_window) start_on_film(*n);   // Portra 400 for the first photo; carry is turned off once it is open
        first_window = false;
        if (!n->open_catalog(catalog, create)) return "catalog: " + narrow(n->catalog_problem());
        if (!n->start_rendering(o.validate)) return narrow(n->status());
        seen.clear();
        scopes.clear();
        nav.reset();
        exported.reset();
        n->renderer()->on_full_pixels = [&grab](JobKind, std::span<const float> px) {
            if (!grab.enabled) return;
            grab.hash = fnv1a64({reinterpret_cast<const char*>(px.data()), px.size() * sizeof(float)});
            if (grab.want.exchange(false)) grab.px.assign(px.begin(), px.end());
            ++grab.count;
        };
        n->on_frame = [&seen](const FrameTimes& f) { seen.push_back(f); };
        n->on_scope = [&scopes](const ScopeData& s) { scopes.push_back(s); };
        n->on_navigator = [&nav](const NavImage& v) { nav = v; };
        n->on_export = [&exported](const ExportDone& d) { exported = d; };
        n->on_lut = [&luts, &lut_at](const LutDone& d) {
            luts.push_back(d);
            lut_at.push_back(Clock::now());
        };
        guard = std::make_unique<RealMouseGuard>(n.get());
        n->show();
        cover_work_area(*n);
        const bool ready = pump_until([&] { return n->renderer()->ready(); }, deadline);
        w = std::move(n);
        return ready ? std::string() : std::string("not ready");
    };
    const auto close = [&] {
        w->on_frame = {};
        w->on_scope = {};
        w->on_navigator = {};
        w->on_export = {};
        w->on_lut = {};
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
        const bool ok = pump_until([&] { return first_frame(g, JobKind::Load) && w->adjustments().photo().has_value(); },
                                   Clock::now() + std::chrono::seconds(60));
        settle(150);
        return ok;
    };
    const auto press = [&](QKeyCombination k) {
        send_key(*w, k);
        settle(40);
    };
    const auto index_of = [&](const fs::path& p) -> size_t {
        const std::vector<PhotoRef>& v = w->source().photos;
        for (size_t i = 0; i < v.size(); ++i)
            if (v[i].path == normal_path(p)) return i;
        return size_t(-1);
    };
    const auto open_at = [&](size_t i) {
        click_cell_of(w->mode() == Mode::Grid ? w->grid() : w->filmstrip(), i);
        return loaded();
    };
    const auto record = [&](const PhotoRef& p) { return w->edits()->load(p); };
    const auto settings_of = [&](const PhotoRef& p) {
        const std::optional<PhotoRecord> r = record(p);
        return r ? current_settings(*r) : [&] {
            RenderSettings s = app_default_settings();
            s.auto_exposure = true;  // a record the library starts is automatic (P25c-R9), as the window's fresh start
            s.grain_seed = grain_seed_of(p);
            s.marks.leak.seed = leak_seed_of(p);
            return s;
        }();
    };
    const auto dump = [](const RenderSettings& s) { return render_settings_json(s).dump(); };
    const auto edit = [&](const char* control, const std::function<void(RenderSettings&)>& f) {
        RenderSettings s = w->settings();
        f(s);
        w->adjustments().set_settings(s);
        w->settings_changed(s, Change{control});
    };
    // a Release of the current photo presented after n0 frames were seen, then a short rest
    const auto rendered = [&](size_t n0) {
        const uint64_t g = w->generation();
        const bool ok = pump_until(
            [&] {
                for (size_t i = n0; i < seen.size(); ++i)
                    if (seen[i].generation == g && seen[i].kind == JobKind::Release) return true;
                return false;
            },
            Clock::now() + std::chrono::seconds(40));
        settle(200);
        return ok;
    };
    const auto edit_wait = [&](const char* control, const std::function<void(RenderSettings&)>& f) {
        const size_t n0 = seen.size();
        edit(control, f);
        return rendered(n0);
    };
    const auto undo_wait = [&] {
        const size_t n0 = seen.size();
        press(Qt::CTRL | Qt::Key_Z);
        return rendered(n0);
    };
    const auto redo_wait = [&] {
        const size_t n0 = seen.size();
        press(Qt::CTRL | Qt::Key_Y);
        return rendered(n0);
    };
    // the canvas as a View draws it now
    const auto pic = [&]() -> std::optional<NavImage> {
        wait_zoom_text_gone(*w);
        std::optional<NavImage> r;
        w->capture_canvas([&](const NavImage& v) { r = v; });
        pump_until([&] { return r.has_value(); }, Clock::now() + std::chrono::seconds(15));
        return r;
    };
    // the full render of the open photo for the settings now: one copy and its hash (a Release is about to come: call before the edit)
    const auto want_full = [&] { grab.want = true; };
    const auto full_hash = [&] { return grab.hash.load(); };
    // the photo's rectangle in a canvas picture (fitted view), image_at's own test
    const auto image_rect = [&](const NavImage& n) -> QRect {
        const QSize ph = w->photo_size();
        const display::FitInset inset = border_inset(int(std::lround(theme::kCanvasInset * w->canvas()->devicePixelRatioF())), ph.width(), ph.height(),
                                                     w->settings().marks.border, w->settings().film);   // plan 35: the border moves the photo in
        int x0 = -1, x1 = -1, y0 = -1, y1 = -1;
        for (int x = 0; x < n.width; ++x)
            if (image_at(w->view(), x + 0.5, n.height / 2.0, ph.width(), ph.height(), n.width, n.height, inset)) {
                if (x0 < 0) x0 = x;
                x1 = x;
            }
        for (int y = 0; y < n.height; ++y)
            if (image_at(w->view(), n.width / 2.0, y + 0.5, ph.width(), ph.height(), n.width, n.height, inset)) {
                if (y0 < 0) y0 = y;
                y1 = y;
            }
        return x0 < 0 || y0 < 0 ? QRect() : QRect(QPoint(x0, y0), QPoint(x1, y1));
    };
    // mean |luma difference| (codes) of two canvas pictures over `r`
    const auto region_diff = [&](const NavImage& p, const NavImage& q, const QRect& r) {
        if (p.width != q.width || p.height != q.height || r.isEmpty()) return -1.0;
        double sum = 0;
        for (int y = r.top(); y <= r.bottom(); ++y)
            for (int x = r.left(); x <= r.right(); ++x)
                sum += std::abs(luma8(p.bgra[size_t(y) * size_t(p.width) + size_t(x)]) - luma8(q.bgra[size_t(y) * size_t(p.width) + size_t(x)]));
        return sum / double(r.width() * r.height());
    };
    // the number of pixels of `r` whose luma differs by more than `by` codes
    const auto lit_pixels = [&](const NavImage& p, const NavImage& q, const QRect& r, double by) {
        size_t n = 0;
        if (p.width != q.width || p.height != q.height) return n;
        for (int y = r.top(); y <= r.bottom(); ++y)
            for (int x = r.left(); x <= r.right(); ++x)
                n += std::abs(luma8(p.bgra[size_t(y) * size_t(p.width) + size_t(x)]) - luma8(q.bgra[size_t(y) * size_t(p.width) + size_t(x)])) > by;
        return n;
    };
    const auto fixed = [](double v) { return std::format("{:.2f}", v); };
    const auto marks_off = [&](RenderSettings& s) {
        const uint32_t seed = s.marks.leak.seed;
        s.marks = FilmMarks{};
        s.marks.leak.seed = seed;
    };
    // the vectorscope's trace as drawn (task 8c): the pixels in the 100 % circle (less 2 px) where the scope card now
    // differs from the card with a Vector count of no samples (the ground and the graticule alone) by more than 6 codes
    const auto trace_px = [&] {
        ScopeCard* card = w->scope_card();
        const ScopeData kept = card->data();
        const QImage with = card->grab().toImage();
        ScopeData none;
        none.generation = kept.generation;
        none.pass = display::ScopePass::Vector;
        card->set_data(none);
        const QImage without = card->grab().toImage();
        card->set_data(kept);
        const double dpr = with.devicePixelRatio();
        const QRectF plot = card->plot_rect();
        const double side = std::min(plot.width(), plot.height());
        const QPointF c(plot.center().x() * dpr, (plot.top() + side / 2) * dpr);
        const double r = (vector_graticule().r100 * side - 2) * dpr;
        size_t n = 0;
        for (int y = 0; y < with.height() && with.size() == without.size(); ++y)
            for (int x = 0; x < with.width(); ++x) {
                if (std::hypot(x + 0.5 - c.x(), y + 0.5 - c.y()) > r) continue;
                const QRgb a = with.pixel(x, y), b = without.pixel(x, y);
                n += std::abs(qRed(a) - qRed(b)) > 6 || std::abs(qGreen(a) - qGreen(b)) > 6 || std::abs(qBlue(a) - qBlue(b)) > 6;
            }
        return n;
    };
    constexpr size_t kTraceMin = 400;   // gui_m7j's colour photo at the card's first size: 1674 (task 8c); Vector chosen on the card alone: 0

    // ---- start: the catalog with the three photos and the one without a capture time; the first one opens with the Portra start
    {
        std::unique_ptr<Catalog> c = Catalog::open(a, true);
        c->add_photos({photo_ref(pa), photo_ref(pb), photo_ref(pc), photo_ref(ps)});
    }
    if (const std::string up = start(a, false); !up.empty()) {
        print_line("selftest-m7j: " + up, o.report);
        w.reset();
        tidy();
        return 1;
    }
    w->set_filmstrip(true);
    w->show_catalog_photos();
    if (!loaded()) {
        print_line("selftest-m7j: the first photo did not load", o.report);
        close();
        tidy();
        return 1;
    }
    const PhotoRef PA = w->source().photos[index_of(pa)], PB = w->source().photos[index_of(pb)], PC = w->source().photos[index_of(pc)],
                   PS = w->source().photos[index_of(ps)];
    // ---- --pictures: the window pictures, no checks (plan 15 task 8b)
    if (!o.pictures.empty()) {
        std::error_code pec;
        fs::create_directories(o.pictures, pec);
        const std::string tag = std::string(language() == Lang::Ko ? "ko" : "en") + "-" + o.theme;
        const double dpr = w->devicePixelRatioF();
        bool ok = open_at(index_of(pc));   // carry is still on: the Portra start comes with it
        const auto path = [&](const std::string& what) {
            return QString::fromStdWString(
                (o.pictures / (L"2026-11-29_window_m7j-" + widen(what + "-" + tag) + L"_plan15-task8.png")).wstring());
        };
        const auto base = [&] {   // the window with the canvas as drawn now
            settle(300);
            const std::optional<NavImage> c = pic();
            return c ? window_image(*w, dpr, &*c) : QImage();
        };
        const auto save = [&](const QImage& img, const std::string& what) {
            const bool saved = !img.isNull() && img.save(path(what));
            if (!saved) print_line("selftest-m7j: picture " + what + " not saved", o.report);
            ok = ok && saved;
        };
        const auto marks_on = [](RenderSettings& s) {
            s.marks.leak.active = true;
            s.marks.leak.kind = "roll_end";
            s.marks.leak.amount = 2.0;
            s.marks.stamp.active = true;
            s.marks.border.style = "film35";
        };
        // leak, stamp, border: the canvas
        edit_wait("leak_active", [](RenderSettings& s) { s.marks.leak.active = true; s.marks.leak.kind = "roll_end"; s.marks.leak.amount = 2.0; });
        save(base(), "leak");
        edit_wait("leak_active", [&](RenderSettings& s) { marks_off(s); s.marks.stamp.active = true; });
        save(base(), "stamp");
        edit_wait("border_style", [&](RenderSettings& s) { marks_off(s); s.marks.border.style = "film35"; });
        save(base(), "border");
        if (o.theme == "dark_gray" && language() == Lang::En) {
            for (const char* style : {"black", "white"}) {
                edit_wait("border_style", [&](RenderSettings& s) { s.marks.border.style = style; });
                save(base(), std::string("border_") + style);
            }
            // plan 35: the Fit view with each border, landscape and portrait (the same photo turned), and the files of the same
            const struct { const char *name, *style, *film; } looks[] = {{"film35-portra400", "film35", "kodak_portra_400"},
                                                                         {"film35-drawn", "film35", "kodak_gold_200"},
                                                                         {"film-edge", "film", "kodak_portra_400"},
                                                                         {"black", "black", "kodak_portra_400"},
                                                                         {"film120-portra400", "film120", "kodak_portra_400"},
                                                                         {"film120-provia100f", "film120", "fujifilm_provia_100f"},
                                                                         {"slide-provia100f", "slide", "fujifilm_provia_100f"}};
            const RenderSettings kept = w->settings();
            for (const auto& look : looks)
                for (const int turn : {0, 1}) {
                    edit_wait("border_style", [&](RenderSettings& s) {
                        marks_off(s);
                        s.marks.border.style = look.style;
                        s.film = look.film;
                        s.geometry.turn = turn;
                    });
                    settle(1500);
                    const std::string what = std::string(look.name) + (turn ? "-portrait" : "-landscape");
                    const std::optional<NavImage> c = pic();
                    const QImage img = c ? window_image(*w, dpr, &*c) : QImage();
                    ok = !img.isNull() && img.save(QString::fromStdWString((o.pictures / (L"window-" + widen(what) + L".png")).wstring())) && ok;
                    exported.reset();
                    w->export_to(o.pictures / (L"export-" + widen(what) + L".jpg"), false, 92, w->settings(), false, ExportSpace::sRGB);
                    ok = pump_until([&] { return exported.has_value(); }, Clock::now() + std::chrono::seconds(120)) && exported->error.empty() && ok;
                }
            // 0.1.0: the date stamp and random leaks in a 1080 x 1440 file for Instagram, landscape and portrait
            const struct { const char *name, *style, *film, *camera; int seed; } posts[] = {{"date-t2-slide", "slide", "kodak_ektachrome_100", "contax_t2", -1},
                                                                                            {"date-natura-leak", "film35", "kodak_portra_400", "natura_classica", 7},
                                                                                            {"leak-120", "film120", "kodak_portra_400", "", 12}};
            ExportResize post;
            post.mode = ResizeMode::Canvas;
            for (const auto& look : posts)
                for (const int turn : {0, 1}) {
                    edit_wait("border_style", [&](RenderSettings& s) {
                        s = kept;
                        marks_off(s);
                        s.marks.border.style = look.style;
                        s.film = look.film;
                        s.scan_film = std::string_view(look.style) == "slide";   // as the panel does for a slide film
                        s.geometry.turn = turn;
                        s.marks.stamp.active = *look.camera != 0;
                        if (*look.camera) s.marks.stamp.camera = look.camera;
                        s.marks.leak.active = look.seed >= 0;
                        s.marks.leak.kind = "auto";
                        s.marks.leak.amount = 1;
                        s.marks.leak.seed = uint32_t(std::max(look.seed, 0));
                    });
                    const std::string what = std::string("instagram-") + look.name + (turn ? "-portrait" : "-landscape");
                    exported.reset();
                    w->export_to(o.pictures / (widen(what) + L".jpg"), false, 92, w->settings(), false, ExportSpace::sRGB, post);
                    ok = pump_until([&] { return exported.has_value(); }, Clock::now() + std::chrono::seconds(120)) && exported->error.empty() && ok;
                }
            edit_wait("border_style", [&](RenderSettings& s) { s = kept; });
        }
        // marks: the three sections open and the others folded, all three on
        edit_wait("border_style", [&](RenderSettings& s) { marks_off(s); marks_on(s); });
        {
            const QList<QString> keep = {qtr(Str::SecLightLeak), qtr(Str::SecDateStamp), qtr(Str::SecBorder)};
            for (QToolButton* b : w->adjustments().findChildren<QToolButton*>())
                if (auto* h = dynamic_cast<SectionHeader*>(b); h && h->open() && !keep.contains(qtr(h->title()))) h->click();
            w->adjustments().verticalScrollBar()->setValue(0);
            save(base(), "marks");
        }
        for (QToolButton* b : w->adjustments().findChildren<QToolButton*>())
            if (auto* h = dynamic_cast<SectionHeader*>(b); h && !h->open()) h->click();
        // vector: the scope card's third scope, chosen through the window so the render thread counts it (task 8c: the
        // card's own set_scope tells no one, the card kept getting histogram counts and drew no trace), saved once a
        // Vector count of this photo has come and its trace shows
        w->set_scope(ScopeKind::Vector, WaveMode::Rgb);
        const size_t nv = scopes.size();
        edit_wait("exposure_ev", [](RenderSettings& s) { s.exposure_ev += 0.25; });
        pump_until(
            [&] {
                for (size_t i = nv; i < scopes.size(); ++i)
                    if (scopes[i].generation == w->generation() && scopes[i].pass == display::ScopePass::Vector && scopes[i].samples > 0) return true;
                return false;
            },
            Clock::now() + std::chrono::seconds(20));
        const QImage vec = base();
        if (const size_t trace = trace_px(); trace < kTraceMin) {
            print_line(std::format("selftest-m7j: picture vector has no trace ({} px)", trace), o.report);
            ok = false;
        }
        save(vec, "vector");
        w->set_scope(ScopeKind::Histogram, WaveMode::Rgb);
        // lut: the File menu over the window and the LUT window in front
        {
            QImage img = base();
            if (QMenu* m = menu_titled(*w, qtr(Str::MenuFile))) {
                m->ensurePolished();
                m->resize(m->sizeHint());
                m->render(&img, QPoint(int(24 * dpr), int(44 * dpr)));
            } else {
                ok = false;
            }
            QImage dlg;
            QTimer modal;
            modal.setInterval(15);
            QObject::connect(&modal, &QTimer::timeout, [&] {
                if (QWidget* m = QApplication::activeModalWidget(); m && dynamic_cast<LutDialog*>(m)) {
                    settle(150);
                    dlg = m->grab().toImage();
                    static_cast<QDialog*>(m)->reject();
                }
            });
            modal.start();
            w->choose_lut();
            modal.stop();
            if (dlg.isNull()) {
                ok = false;
            } else {
                QPainter p(&img);
                p.drawImage(QPointF((w->width() - dlg.width() / dlg.devicePixelRatio()) / 2, (w->height() - dlg.height() / dlg.devicePixelRatio()) / 2), dlg);
            }
            save(img, "lut");
        }
        close();
        tidy();
        print_line(std::string("selftest-m7j: pictures ") + (ok ? "PASS" : "FAIL"), o.report);
        return ok ? 0 : 1;
    }
    {
        Why why;
        why("a_open", normal_path(w->photo()) == normal_path(pa));
        why("settings_start", w->settings().film == "kodak_portra_400" && w->settings().marks.identity());
        const uint64_t h = full_hash();
        why("hash", kMac || (kMarksOffHash != 0 && h == kMarksOffHash));   // recorded on the owner's PC
        rec(std::format("marks_off_hash=0x{:016x}", h));
        check("marks_off_hash", why.s.empty(), why.s);
    }
    w->set_carry_settings(false);   // from here on a photo opens as the app does: film None, no mark

    // ---- leak
    {
        Why why;
        const NavImage off = *pic();
        const uint64_t off_hash = full_hash();
        const QRect img = image_rect(off);
        why("image_rect", !img.isEmpty());
        const int slab = std::max(4, img.width() / 10);
        const QRect left(img.left(), img.top(), slab, img.height()), right(img.right() - slab + 1, img.top(), slab, img.height());
        const size_t steps0 = w->history().position();
        edit_wait("leak_kind", [](RenderSettings& s) { s.marks.leak.kind = "roll_end", s.marks.leak.seed = 3; });
        why("edge_alone_nothing", region_diff(off, *pic(), img) == 0.0);   // the choice of an effect that is off draws nothing
        edit_wait("leak_active", [](RenderSettings& s) { s.marks.leak.active = true; });
        const NavImage on = *pic();
        const double d_left = region_diff(off, on, left), d_right = region_diff(off, on, right);
        rec(std::format("leak_left_diff={} leak_right_diff={}", fixed(d_left), fixed(d_right)));
        why("left_differs", d_left >= 2.0);
        why("right_not", d_right <= d_left / 10 && d_right <= 1.0);
        // the Amount drag: three frames and one let-go are ONE History step; the info line names the change while it is dragged
        const size_t steps1 = w->history().steps();
        bool named = true;
        for (const double amount : {1.5, 2.0, 2.5}) {
            RenderSettings s = w->settings();
            s.marks.leak.amount = amount;
            w->adjustments().set_settings(s);
            const size_t n0 = seen.size();
            w->settings_changed(s, Change{"leak_amount", true});
            const uint64_t g = w->generation();
            pump_until(
                [&] {
                    for (size_t i = n0; i < seen.size(); ++i)
                        if (seen[i].generation == g && seen[i].kind == JobKind::Drag) return true;
                    return false;
                },
                Clock::now() + std::chrono::seconds(20));
            settle(60);
            named = named && w->info_line()->shown().find(L"Light Leak Amount") != std::wstring::npos;
        }
        why("drag_named", named);
        why("drag_no_step", w->history().steps() == steps1);
        {
            RenderSettings s = w->settings();
            const size_t n0 = seen.size();
            w->settings_changed(s, Change{"leak_amount"});
            rendered(n0);
        }
        why("one_step", w->history().steps() == steps1 + 1 && w->history().step(w->history().steps() - 1).control == "leak_amount" &&
                            w->history().step(w->history().steps() - 1).settings.marks.leak.amount == 2.5);
        const NavImage amount_pic = *pic();
        const uint64_t amount_hash = full_hash();
        const double d_amount = region_diff(on, amount_pic, img);   // the burnt part is white at both: its rim moves
        rec(std::format("leak_amount_diff={}", fixed(d_amount)));
        why("amount_changes", d_amount > 0.02);
        undo_wait();
        undo_wait();
        why("undo_to_off", w->settings().marks.leak.active == false && region_diff(off, *pic(), img) == 0.0 && full_hash() == off_hash);
        redo_wait();
        redo_wait();
        why("redo_same", full_hash() == amount_hash);
        // New Leak: another picture, one step, and its undo restores the picture bit for bit
        const uint32_t seed0 = w->settings().marks.leak.seed;
        edit_wait("leak_new", [](RenderSettings& s) { new_leak(s); });
        why("new_seed", w->settings().marks.leak.seed != seed0 && w->history().step(w->history().steps() - 1).control == "leak_new");
        why("new_changes", region_diff(amount_pic, *pic(), img) > 0.5);
        undo_wait();
        why("new_undo", full_hash() == amount_hash && w->settings().marks.leak.seed == seed0);
        // two photos have their own seeds, and no paste of any group makes them equal
        why("seeds_differ", leak_seed_of(PA) != leak_seed_of(PB) && leak_seed_of(PA) != leak_seed_of(PC));
        {
            const RenderSettings pasted = paste_settings(settings_of(PB), w->settings(), (1u << kCopyGroups) - 1);
            why("paste_keeps_seed", pasted.marks.leak.seed == leak_seed_of(PB) && pasted.marks.leak.active && pasted.marks.leak.amount == 2.5);
        }
        // back to the start of the case
        while (w->history().position() > steps0) undo_wait();
        why("case_end_off", full_hash() == off_hash);
        check("leak", why.s.empty(), why.s);
    }

    // ---- stamp
    {
        Why why;
        const NavImage off = *pic();
        const QRect img = image_rect(off);
        const int sw = img.width() * 2 / 5, sh = std::max(6, img.height() / 6);   // the camera's margins and its date
        const QRect br(img.right() - sw + 1, img.bottom() - sh + 1, sw, sh), tl(img.left(), img.top(), sw, sh);
        const size_t steps0 = w->history().position();
        why("capture_time", !w->exif().taken.empty());
        edit_wait("stamp_active", [](RenderSettings& s) { s.marks.stamp.active = true; });
        const NavImage on_br = *pic();
        const size_t lit_br = lit_pixels(off, on_br, br, 30), lit_tl = lit_pixels(off, on_br, tl, 30);
        rec(std::format("stamp_lit_br={} stamp_lit_tl={}", lit_br, lit_tl));
        why("lit_br", lit_br >= 40 && lit_tl == 0);
        {   // with the 35 mm border round it the stamp stays in the photo's corner
            edit_wait("border_style", [](RenderSettings& s) { s.marks.border.style = "film35"; });
            settle(1500);
            const NavImage on_film = *pic();
            edit_wait("stamp_active", [](RenderSettings& s) { s.marks.stamp.active = false; });
            const NavImage film_only = *pic();
            const QRect in = image_rect(film_only);
            const size_t lit_film = lit_pixels(film_only, on_film, QRect(in.right() - sw + 1, in.bottom() - sh + 1, sw, sh).adjusted(0, 0, -4, -4), 30);
            rec(std::format("stamp_lit_br_film35={}", lit_film));
            why("film35_lit_br", lit_film >= 40);
            undo_wait();
            undo_wait();
        }
        edit_wait("stamp_corner", [](RenderSettings& s) { s.marks.stamp.corner = "flip"; });
        const NavImage on_tl = *pic();
        why("corner_moves", lit_pixels(off, on_tl, tl, 30) >= 40 && lit_pixels(off, on_tl, br, 30) == 0 && on_tl.bgra != on_br.bgra);
        edit_wait("stamp_format", [](RenderSettings& s) { s.marks.stamp.format = "yyyy_mm_dd"; });
        const NavImage on_fmt = *pic();
        why("format_changes", on_fmt.bgra != on_tl.bgra && lit_pixels(off, on_fmt, tl, 30) >= 40);
        edit_wait("stamp_format", [](RenderSettings& s) { s.marks.stamp.format = "yy_mm_dd"; s.marks.stamp.corner = "camera"; s.marks.stamp.ev = 0.5; });
        const NavImage p0 = *pic();
        // exposure +1 EV: the stamp is the camera's own lamp and stays (the dark photo under it adds a little)
        edit_wait("exposure_ev", [](RenderSettings& s) { s.exposure_ev += 1; });
        const NavImage p1 = *pic();
        double m0 = 0, m1 = 0;
        size_t n = 0;
        for (int y = br.top(); y <= br.bottom(); ++y)
            for (int x = br.left(); x <= br.right(); ++x) {
                const size_t i = size_t(y) * size_t(off.width) + size_t(x);
                if (std::abs(luma8(p0.bgra[i]) - luma8(off.bgra[i])) > 8) {
                    m0 += luma8(p0.bgra[i]);
                    m1 += luma8(p1.bgra[i]);
                    ++n;
                }
            }
        if (n) m0 /= double(n), m1 /= double(n);
        rec(std::format("stamp_pixels={} stamp_luma_ev0={} stamp_luma_ev1={}", n, fixed(m0), fixed(m1)));
        why("ev_keeps", n >= 20 && m1 >= m0 - 1);
        while (w->history().position() > steps0) undo_wait();
        // a photo without a capture time: nothing, and the info line says so once
        why("photo_s", open_at(index_of(ps)) && w->exif().taken.empty());
        edit_wait("film", [](RenderSettings& s) { s.film = "kodak_portra_400"; });
        const NavImage off_s = *pic();
        edit_wait("stamp_active", [](RenderSettings& s) { s.marks.stamp.active = true; });
        const NavImage on_s = *pic();
        why("s_nothing", region_diff(off_s, on_s, image_rect(off_s)) == 0.0);
        why("s_said", w->status_is(Str::StatusNoCaptureTime));
        w->set_status(L"seen");
        edit_wait("stamp_active", [](RenderSettings& s) { s.marks.stamp.active = false; });
        edit_wait("stamp_active", [](RenderSettings& s) { s.marks.stamp.active = true; });
        why("s_once", w->status() == L"seen");
        why("back_to_a", open_at(index_of(pa)));
        check("stamp", why.s.empty(), why.s);
    }

    // ---- border
    {
        Why why;
        const QSize ph = w->photo_size();
        const int W = ph.width(), H = ph.height();
        const auto last_scope = [&]() -> std::optional<ScopeData> {
            for (size_t i = scopes.size(); i-- > 0;)
                if (scopes[i].generation == w->generation() && scopes[i].pass == display::ScopePass::Histogram && scopes[i].samples > 0) return scopes[i];
            return std::nullopt;
        };
        const size_t steps0 = w->history().position();
        // plan 35: the border goes round the render. The engine's output, the histogram and the Navigator are the photo's alone; the
        // Fit view shows what the file holds (the margins' mean colour through the monitor's LUT, within 2/255); the 100 % view none
        edit_wait("border_style", [](RenderSettings& s) { s.marks.border.style = "black"; });
        want_full();
        undo_wait();
        settle(1000);
        const std::vector<float> px_off = grab.px;
        const std::optional<ScopeData> sc_off = last_scope();
        const std::optional<NavImage> nav_off = nav;
        const QRect img_off = image_rect(*pic());
        why("full_size", px_off.size() == size_t(W) * size_t(H) * 3);
        const display::MonitorInfo mon = display::monitor_info(uintptr_t(w->winId()));
        const display::DisplayLut lut = mon.mode == display::ColorMode::Sdr && !mon.profile.empty() ? display::build_display_lut(mon.profile)
                                                                                                   : display::identity_lut(2);
        for (const std::string style : {"black", "white", "film35", "film", "film120", "slide"}) {
            const auto failed = [&](const char* what, bool ok) { why((style + "_" + what).c_str(), ok); };
            want_full();
            edit_wait("border_style", [&](RenderSettings& s) { s.marks.border.style = style; });
            settle(1500);   // the border is drawn on its own thread; a film's scan is decoded first
            failed("engine_bits", grab.px == px_off);
            const std::optional<ScopeData> sc = last_scope();
            failed("histogram", sc && sc_off && sc->samples == sc_off->samples && sc->counts == sc_off->counts);
            failed("navigator", nav && nav_off && nav->bgra == nav_off->bgra);
            const std::optional<NavImage> c = pic();
            const QRect r = c ? image_rect(*c) : QRect();
            failed("inside", !r.isEmpty() && img_off.contains(r) && r != img_off);
            exported.reset();
            const fs::path file = out / (widen(style) + L"-border.tif");
            w->export_to(file, true, 100, w->settings(), false, ExportSpace::sRGB);
            if (!pump_until([&] { return exported.has_value(); }, Clock::now() + std::chrono::seconds(120)) || !exported->error.empty() ||
                r.isEmpty()) {
                failed("export", false);
                continue;
            }
            try {
                unsigned fw = 0, fh = 0;
                const std::vector<uint16_t> px = read_tiff16(file, fw, fh);
                const BorderMargins m = border_margins(W, H, w->settings().marks.border, w->settings().film);
                if (int(fw) != W + 2 * m.x || int(fh) != H + 2 * m.y) {
                    failed("size", false);
                    continue;
                }
                const double k = double(W) / r.width();   // file px per canvas px
                const int mx = int(m.x / k), my = int(m.y / k);
                // clear of the photo's edge by 6 px: the "film" style's thin black line there must stay out after the scaling back
                const QRect strips[] = {{r.left() - mx + 2, r.top() + r.height() / 4, mx - 8, r.height() / 2},
                                        {r.right() + 7, r.top() + r.height() / 4, mx - 8, r.height() / 2},
                                        {r.left() + r.width() / 4, r.top() - my + 2, r.width() / 2, my - 8},
                                        {r.left() + r.width() / 4, r.bottom() + 7, r.width() / 2, my - 8}};
                double worst = 0;
                int measured = 0;
                for (const QRect& s : strips) {
                    if (s.width() < 3 || s.height() < 3) continue;
                    double on_screen[3] = {}, in_file[3] = {};
                    for (int y = s.top(); y <= s.bottom(); ++y)
                        for (int x = s.left(); x <= s.right(); ++x) {
                            const uint32_t v = c->bgra[size_t(y) * size_t(c->width) + size_t(x)];
                            for (int i = 0; i < 3; ++i) on_screen[i] += double((v >> (16 - 8 * i)) & 255);
                        }
                    const int x0 = std::max(0, int(std::lround((s.left() - r.left()) * k)) + m.x), y0 = std::max(0, int(std::lround((s.top() - r.top()) * k)) + m.y);
                    const int x1 = std::min(int(fw), x0 + int(std::lround(s.width() * k))), y1 = std::min(int(fh), y0 + int(std::lround(s.height() * k)));
                    for (int y = y0; y < y1; ++y)
                        for (int x = x0; x < x1; ++x) {
                            const uint16_t* p = &px[(size_t(y) * fw + size_t(x)) * 3];
                            const std::array<float, 3> v = display::lut_lookup(lut, {p[0] / 65535.f, p[1] / 65535.f, p[2] / 65535.f});
                            for (int i = 0; i < 3; ++i) in_file[i] += v[size_t(i)] * 255.0;
                        }
                    ++measured;
                    for (int i = 0; i < 3; ++i)
                        worst = std::max(worst, std::abs(on_screen[i] / (double(s.width()) * s.height()) - in_file[i] / (double(x1 - x0) * (y1 - y0))));
                }
                rec(std::format("{}_margins={},{} strips={} worst={}", style, m.x, m.y, measured, fixed(worst)));
                failed("canvas_is_file", measured >= 2 && worst <= 2.0);
            } catch (const std::exception& e) {
                failed("read", false);
                rec(style + "_error=" + e.what());
            }
        }
        // the 100 % view at the picture's bottom right: no border, White on is the same canvas as off
        edit_wait("border_style", [](RenderSettings& s) { s.marks.border.style = "white"; });
        {
            w->actual_size();
            settle(400);
            CanvasWidget* c = w->canvas();
            const QPointF P(c->width() / 2.0, c->height() / 2.0), dest = P - QPointF(c->width() * 3.0, c->height() * 3.0);
            const auto send = [](QWidget* to, QEvent* e) {
                const std::unique_ptr<QEvent> owned(e);
                QCoreApplication::sendEvent(to, e);
            };
            send(c, mouse(c, QEvent::MouseButtonPress, P));
            send(c, mouse(c, QEvent::MouseMove, dest));
            send(c, mouse(c, QEvent::MouseButtonRelease, dest));
            c->clearFocus();   // the next key goes through the window's shortcuts, not to the canvas
            settle(500);
            const std::optional<NavImage> on = pic();
            undo_wait();
            const std::optional<NavImage> off = pic();
            why("zoom_100_no_border", on && off && on->bgra == off->bgra && w->view().one_to_one);
            w->fit();
            settle(400);
        }
        // to a photo without a border and back: that one has none, this one has its own again
        {
            const auto beside = [&] {   // the canvas 5 px left of the photo with its white border, at half its height
                const std::optional<NavImage> c = pic();
                const QRect r = c ? image_rect(*c) : QRect();
                return r.left() < 5 ? 0u : c->bgra[size_t(r.center().y()) * size_t(c->width) + size_t(r.left() - 5)] & 0xffffffu;
            };
            edit_wait("border_style", [](RenderSettings& s) { s.marks.border.style = "white"; });
            settle(500);
            const uint32_t there = beside();
            const size_t at = w->current(), other = at ? at - 1 : 1;
            const bool away = open_at(other) && w->settings().marks.border.style == "none";
            const bool back = open_at(at) && w->settings().marks.border.style == "white";
            settle(1500);
            const uint32_t again = beside();
            why("border_back", away && back && (there & 0xff) > 200 && again == there);
            rec(std::format("border_back={:06x},{:06x}", there, again));
        }
        while (w->history().position() > steps0) undo_wait();
        why("case_end_off", w->settings().marks.identity());
        check("border", why.s.empty(), why.s);
    }

    // ---- canvas_equals_export: each variant's file against the full render the screen showed (the screen then differs, so the export renders)
    {
        Why why;
        const size_t steps0 = w->history().position();
        struct Variant {
            const char* name;
            std::function<void(FilmMarks&)> set;
        };
        const std::vector<Variant> variants = {
            {"leak", [](FilmMarks& m) { m.leak.active = true; m.leak.kind = "roll_end"; m.leak.amount = 2.0; }},
            {"stamp", [](FilmMarks& m) { m.stamp.active = true; }},
            {"border", [](FilmMarks& m) { m.border.style = "film35"; }},
            {"all", [](FilmMarks& m) { m.leak.active = true; m.leak.kind = "bands"; m.stamp.active = true; m.stamp.corner = "flip"; m.border.style = "white"; }}};
        for (const Variant& v : variants) {
            want_full();
            edit_wait("export_marks", [&](RenderSettings& s) {
                marks_off(s);
                v.set(s.marks);
            });
            const std::vector<float> ref = grab.px;
            const RenderSettings before = w->settings();
            edit_wait("exposure_ev", [](RenderSettings& s) { s.exposure_ev += 0.5; });   // the screen now shows another render than `before`
            exported.reset();
            const fs::path file = out / (widen(std::string(v.name)) + L".tif");
            w->export_to(file, true, 100, before, false, ExportSpace::sRGB);
            const bool done = pump_until([&] { return exported.has_value(); }, Clock::now() + std::chrono::seconds(120));
            const std::string tag = std::string("export_") + v.name;
            if (!done || !exported->error.empty() || !exported->rendered) {
                why(tag.c_str(), false);
                continue;
            }
            try {
                unsigned fw = 0, fh = 0;
                const std::vector<uint16_t> px = read_tiff16(file, fw, fh);
                const QSize ph = w->photo_size();
                // plan 35: the render is inside the file's border; a film's rough edge or round corner reaches a little into it
                const BorderMargins m = border_margins(ph.width(), ph.height(), before.marks.border, before.film);
                if (ref.size() != size_t(ph.width()) * size_t(ph.height()) * 3 || int(fw) != ph.width() + 2 * m.x || int(fh) != ph.height() + 2 * m.y) {
                    why((tag + "_size").c_str(), false);
                } else {
                    const int in = before.marks.border.style == "none" ? 0 : std::min(ph.width(), ph.height()) / 16;
                    double sum = 0, worst = 0;
                    for (int y = in; y < ph.height() - in; ++y)
                        for (int x = in * 3; x < (ph.width() - in) * 3; ++x) {
                            const float v = ref[size_t(y) * size_t(ph.width()) * 3 + size_t(x)];
                            const double r = std::isfinite(v) ? std::clamp(double(v), 0.0, 1.0) : 0.0;
                            const double d = std::abs(double(px[(size_t(y + m.y) * fw + size_t(m.x)) * 3 + size_t(x)]) / 65535.0 - r) * 255.0;
                            sum += d;
                            worst = std::max(worst, d);
                        }
                    const double mean = sum / (double(ph.width() - 2 * in) * (ph.height() - 2 * in) * 3);
                    rec(std::format("{}_mean_abs={:.4f} {}_max_abs={:.2f}", tag, mean, tag, worst));
                    why(tag.c_str(), mean <= 0.5);
                }
            } catch (const std::exception& e) {
                why((tag + "_read").c_str(), false);
                rec(std::string(tag) + "_error=" + e.what());
            }
            std::error_code rm;
            fs::remove(file, rm);
            undo_wait();
            undo_wait();
        }
        while (w->history().position() > steps0) undo_wait();
        check("canvas_equals_export", why.s.empty(), why.s);
    }

    // ---- copy: Border only to two photos; Save as Preset "Frame" and Apply; one library step each; undo bit for bit
    {
        Why why;
        const size_t ia = index_of(pa), ib = index_of(pb), ic = index_of(pc);
        edit_wait("leak_active", [](RenderSettings& s) { s.marks.leak.active = true; s.marks.leak.kind = "roll_end"; });
        edit_wait("border_style", [](RenderSettings& s) { s.marks.border.style = "black"; });
        w->set_copy_mask(CopyMask(1) << unsigned(CopyGroup::Border));
        w->copy_settings(true);
        why("copied_border_only", w->copied() && w->copied()->mask == (CopyMask(1) << unsigned(CopyGroup::Border)));
        preset_name = L"Frame";
        preset_border_only = true;
        w->save_as_preset();
        preset_border_only = false;
        const bool preset = w->presets().list().size() == 1 && w->presets().list()[0].name == L"Frame" &&
                            w->presets().list()[0].groups == (CopyMask(1) << unsigned(CopyGroup::Border));
        why("preset_saved", preset);
        const std::string preset_id = preset ? w->presets().list()[0].id : std::string();
        // B and C picked
        why("pick_b", open_at(ib));
        click_cell_of(w->filmstrip(), ic, Qt::ControlModifier);
        settle(100);
        why("picked_two", w->paste_targets().size() == 2);
        const std::string b0 = dump(settings_of(PB)), c0 = dump(settings_of(PC));
        const size_t journal0 = w->journal()->size();
        w->paste_settings();
        settle(300);
        w->edits()->flush();
        {
            const RenderSettings sb = settings_of(PB), sc = settings_of(PC);
            const LibraryGroup* g = w->journal()->to_undo();
            why("paste_border", sb.marks.border.style == "black" && sc.marks.border.style == "black" && sb.marks.border.width == 0.05 &&
                                    !sb.marks.leak.active && !sc.marks.leak.active && !sb.marks.stamp.active && !sc.marks.stamp.active);
            why("paste_one_step", g && g->kind == "paste" && g->count == 2 && w->journal()->size() == journal0 + 1);
        }
        press(Qt::CTRL | Qt::Key_Z);
        w->edits()->flush();
        settle(300);
        why("paste_undo_bits", dump(settings_of(PB)) == b0 && dump(settings_of(PC)) == c0);
        // Apply "Frame" to the same two
        if (preset) {
            const size_t journal1 = w->journal()->size();
            w->apply_preset(preset_id);
            settle(300);
            w->edits()->flush();
            const LibraryGroup* g = w->journal()->to_undo();
            why("preset_applied", settings_of(PB).marks.border.style == "black" && settings_of(PC).marks.border.style == "black" &&
                                      !settings_of(PB).marks.leak.active);
            why("preset_one_step", g && g->kind == "preset" && g->count == 2 && w->journal()->size() <= journal1 + 1);
            press(Qt::CTRL | Qt::Key_Z);
            w->edits()->flush();
            settle(300);
            why("preset_undo_bits", dump(settings_of(PB)) == b0 && dump(settings_of(PC)) == c0);
        }
        (void)ia;
        check("copy", why.s.empty(), why.s);
    }

    // ---- reset: all three on two photos, Reset Settings clears them, the seeds stay, one library step, undo restores
    {
        Why why;
        const size_t ia = index_of(pa), ib = index_of(pb), ic = index_of(pc);
        why("a_open", open_at(ia));
        edit_wait("stamp_active", [](RenderSettings& s) { s.marks.stamp.active = true; });   // A now has the leak, the border and the stamp
        w->set_copy_mask((CopyMask(1) << kCopyGroups) - 1);
        w->copy_settings(true);
        why("pick_b", open_at(ib));
        click_cell_of(w->filmstrip(), ic, Qt::ControlModifier);
        settle(100);
        w->paste_settings();
        settle(300);
        w->edits()->flush();
        const RenderSettings sb = settings_of(PB), sc = settings_of(PC);
        why("all_three_on", !sb.marks.identity() && sb.marks.leak.active && sb.marks.stamp.active && sb.marks.border.style == "black" &&
                                sc.marks.leak.active && sc.marks.stamp.active && sc.marks.border.style == "black");
        why("seeds_own", sb.marks.leak.seed == leak_seed_of(PB) && sc.marks.leak.seed == leak_seed_of(PC) && sb.grain_seed == grain_seed_of(PB));
        const std::string b0 = dump(sb), c0 = dump(sc);
        const size_t journal0 = w->journal()->size();
        w->action(Act::ResetSettings)->trigger();
        settle(300);
        w->edits()->flush();
        const auto cleared = [&](const PhotoRef& p) {
            const RenderSettings s = settings_of(p);
            return s.marks.identity() && s.marks.leak.seed == leak_seed_of(p) && s.grain_seed == grain_seed_of(p);
        };
        const LibraryGroup* g = w->journal()->to_undo();
        why("cleared", cleared(PB) && cleared(PC));
        why("reset_one_step", g && g->kind == "reset" && g->count == 2 && w->journal()->size() == journal0 + 1);
        press(Qt::CTRL | Qt::Key_Z);
        w->edits()->flush();
        settle(300);
        why("reset_undo_bits", dump(settings_of(PB)) == b0 && dump(settings_of(PC)) == c0);
        why("a_again", open_at(ia));
        check("reset", why.s.empty(), why.s);
    }

    // ---- vectorscope: chosen in the card, counts arrive, the centre holds a B&W picture, the choice is in app.json and comes back
    {
        Why why;
        ScopeCard* card = w->scope_card();
        const auto press_cell = [&](QWidget* wd, const QRectF& cell) {
            const QPointF p = cell.center();
            QMouseEvent dn(QEvent::MouseButtonPress, p, wd->mapToGlobal(p), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QCoreApplication::sendEvent(wd, &dn);
            QMouseEvent up(QEvent::MouseButtonRelease, p, wd->mapToGlobal(p), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QCoreApplication::sendEvent(wd, &up);
            settle(100);
        };
        const auto last_vector = [&](size_t from) -> std::optional<ScopeData> {
            for (size_t i = scopes.size(); i-- > from;)
                if (scopes[i].generation == w->generation() && scopes[i].pass == display::ScopePass::Vector && scopes[i].samples > 0) return scopes[i];
            return std::nullopt;
        };
        const auto centre_share = [](const ScopeData& s) {
            uint64_t total = 0, near_c = 0;
            for (size_t i = 0; i < s.counts.size(); ++i) {
                total += s.counts[i];
                const int cr = int(i / 128), cb = int(i % 128);
                if (std::abs(cr - 64) <= 1 && std::abs(cb - 64) <= 1) near_c += s.counts[i];
            }
            return total ? double(near_c) / double(total) : -1.0;
        };
        why("card_start", card->scope() == ScopeKind::Histogram && card->scope_switch()->cell(2).width() > 0);
        size_t n0 = scopes.size();
        press_cell(card->scope_switch(), card->scope_switch()->cell(2));
        why("chosen", card->scope() == ScopeKind::Vector);
        // the card asks for a count of the photo now: nudge the picture so one comes (a scope choice itself posts a View)
        edit_wait("exposure_ev", [](RenderSettings& s) { s.exposure_ev += 0.25; });
        pump_until([&] { return last_vector(n0).has_value(); }, Clock::now() + std::chrono::seconds(20));
        const std::optional<ScopeData> colour = last_vector(n0);
        why("counts_arrive", colour.has_value());
        if (colour) {
            uint64_t total = 0;
            for (const uint32_t c : colour->counts) total += c;
            why("total_is_samples", total == uint64_t(colour->sw) * colour->sh);
            rec(std::format("vector_colour_centre_share={:.4f}", centre_share(*colour)));
            // the UI thread's cost of one count: the picture (vector_image at the card's 324 px) alone, and the card taking the data (set_data, the picture made and drawn from it)
            std::vector<double> pic_ms, set_ms;
            for (int k = 0; k < 30; ++k) {
                const Clock::time_point t0 = Clock::now();
                const std::vector<uint32_t> img = vector_image(*colour, 324);
                pic_ms.push_back(ms_of(Clock::now() - t0));
                const Clock::time_point t1 = Clock::now();
                card->set_data(*colour);
                set_ms.push_back(ms_of(Clock::now() - t1));
                if (img.empty()) why("vector_image_empty", false);
            }
            rec(std::format("vector_image_324_ms_median={:.3f} max={:.3f} set_data_ms_median={:.3f} max={:.3f}", median_of(pic_ms),
                            *std::max_element(pic_ms.begin(), pic_ms.end()), median_of(set_ms), *std::max_element(set_ms.begin(), set_ms.end())));
            const size_t trace = trace_px();
            rec(std::format("vector_trace_px={}", trace));
            why("trace_visible", trace >= kTraceMin);
        }
        // a B&W picture's chroma is at the centre
        n0 = scopes.size();
        edit_wait("film", [](RenderSettings& s) { s.film = "kodak_doublex"; s.print = "kodak_2302"; s.scan_film = false; });
        pump_until([&] { return last_vector(n0).has_value(); }, Clock::now() + std::chrono::seconds(20));
        const std::optional<ScopeData> grey = last_vector(n0);
        why("grey_arrives", grey.has_value());
        if (grey) {
            const double share = centre_share(*grey);
            rec(std::format("vector_bw_centre_share={:.4f}", share));
            why("grey_centre", share >= 0.9);
        }
        undo_wait();
        // the choice is in the scratch app.json, and comes back after a restart
        why("saved", load_app_config(app_json).scope == ScopeKind::Vector);
        w->edits()->flush();
        why("closed", close());
        if (const std::string up = start(a, false); !up.empty()) {
            check("vectorscope", false, up);
            print_line(line + records, o.report);
            w.reset();
            tidy();
            return 1;
        }
        w->set_filmstrip(true);
        w->show_catalog_photos();
        loaded();
        why("restart_vector", w->scope_card()->scope() == ScopeKind::Vector);
        if (index_of(pa) != size_t(-1) && normal_path(w->photo()) != normal_path(pa)) open_at(index_of(pa));
        card = w->scope_card();
        // a folded card and Library mode do not count
        card->set_folded(true);
        if (card->on_change) card->on_change();   // what a press on the card's head does after the fold
        settle(100);
        const auto counted = [&](size_t from) {   // counts of a photo (samples) that came after `from`
            size_t k = 0;
            for (size_t i = from; i < scopes.size(); ++i) k += scopes[i].samples > 0;
            return k;
        };
        size_t n1 = scopes.size();
        edit_wait("exposure_ev", [](RenderSettings& s) { s.exposure_ev += 0.25; });
        settle(500);
        rec(std::format("folded_scope_messages={} counted={}", scopes.size() - n1, counted(n1)));
        why("folded_no_count", counted(n1) == 0);
        card->set_folded(false);
        if (card->on_change) card->on_change();
        settle(100);
        w->set_mode(Mode::Grid);
        settle(300);
        n1 = scopes.size();
        edit("exposure_ev", [](RenderSettings& s) { s.exposure_ev += 0.25; });
        settle(800);
        rec(std::format("grid_scope_messages={} counted={}", scopes.size() - n1, counted(n1)));
        why("grid_no_count", counted(n1) == 0);
        w->set_mode(Mode::Develop);
        settle(300);
        // the "no data" state of an embedded preview draws without trouble
        {
            ScopeData none;
            none.generation = w->generation();
            none.pass = display::ScopePass::Vector;
            card->set_data(none);
            QImage img(card->size(), QImage::Format_ARGB32);
            img.fill(Qt::transparent);
            card->render(&img);
            why("no_data_renders", !img.isNull());
        }
        size_t empty_vector = 0;
        for (const ScopeData& s : scopes) empty_vector += s.pass == display::ScopePass::Vector && s.samples == 0;
        rec(std::format("vector_empty_counts={}", empty_vector));
        press_cell(card->scope_switch(), card->scope_switch()->cell(0));
        why("histogram_again", card->scope() == ScopeKind::Histogram && load_app_config(app_json).scope == ScopeKind::Histogram);
        check("vectorscope", why.s.empty(), why.s);
    }

    // ---- layout_min: 1,100 x 718, English and Korean
    {
        Why why;
        const Lang before = language();
        Panel& panel = w->adjustments();
        for (const Lang lang : {Lang::En, Lang::Ko}) {
            const std::string tag = lang == Lang::En ? "en" : "ko";
            w->set_ui_language(lang);
            w->resize(theme::kMinWidth, theme::kMinHeight);
            settle(500);
            why(("scrolls_" + tag).c_str(), panel.verticalScrollBar()->maximum() > 0);
            for (const char* id : {"leak_active", "leak_amount", "leak_size", "leak_kind", "leak_new", "stamp_active", "stamp_camera", "stamp_format", "stamp_corner",
                                   "stamp_size", "stamp_ev", "border_style", "border_width"}) {
                QWidget* wd = panel.control_widget(id);
                if (!wd) {
                    why((std::string("widget_") + id).c_str(), false);
                    continue;
                }
                panel.ensureWidgetVisible(wd, 0, 4);
                settle(30);
                const QRect r(wd->mapTo(panel.viewport(), QPoint(0, 0)), wd->size());
                why((std::string(id) + "_in_" + tag).c_str(), wd->isVisible() && panel.viewport()->rect().contains(r));
            }
            for (const CopyGroup g : {CopyGroup::Border, CopyGroup::DateStamp, CopyGroup::LightLeak})
                why(("reset_" + tag).c_str(), panel.reset_widget(copy_group_id(g)) != nullptr);
            CopyDialog dlg((CopyMask(1) << kCopyGroups) - 1, w.get());
            dlg.ensurePolished();
            const QSize hint = dlg.sizeHint();
            rec(std::format("copy_dialog_{}={}x{}", tag, hint.width(), hint.height()));
            why(("copy_dialog_" + tag).c_str(), hint.height() <= theme::kMinHeight && hint.width() <= theme::kMinWidth);
            ScopeCard* card = w->scope_card();
            for (const ScopeKind k : {ScopeKind::Histogram, ScopeKind::Waveform, ScopeKind::Vector}) {
                card->set_scope(k, WaveMode::Rgb);
                settle(100);
                const QRect sw = card->scope_switch()->geometry();
                bool fits = card->rect().contains(sw) && sw.width() > 0;
                if (k == ScopeKind::Waveform && card->scale_switch()->isVisible()) fits = fits && sw.right() < card->scale_switch()->geometry().left();
                why((std::string("scope_head_") + std::to_string(int(k)) + "_" + tag).c_str(), fits);
            }
            card->set_scope(ScopeKind::Histogram, WaveMode::Rgb);
        }
        w->set_ui_language(before);
        cover_work_area(*w);
        settle(300);
        check("layout_min", why.s.empty(), why.s);
    }

    // ---- no_film: Light Leak and Date Stamp grey, Border works; a section's ↺ is one step and keeps the seed
    {
        Why why;
        Panel& panel = w->adjustments();
        const size_t steps0 = w->history().position();
        const auto grey = [&](const char* id) {
            QWidget* wd = panel.control_widget(id);
            return wd && !wd->isEnabled();
        };
        const auto live = [&](const char* id) {
            QWidget* wd = panel.control_widget(id);
            return wd && wd->isEnabled();
        };
        why("film_on_live", live("leak_amount") && live("stamp_ev") && live("border_width"));
        // ↺ of Light Leak (on since the copy case): one step, the seed stays
        edit_wait("leak_active", [](RenderSettings& s) { s.marks.leak.active = true; s.marks.leak.amount = 3.0; });
        const uint32_t seed = w->settings().marks.leak.seed;
        QWidget* btn = panel.reset_widget(copy_group_id(CopyGroup::LightLeak));
        why("reset_button_on", btn && btn->isEnabled());
        if (btn) {
            const size_t steps = w->history().steps();
            const QPointF p(btn->width() / 2.0, btn->height() / 2.0);
            QMouseEvent dn(QEvent::MouseButtonPress, p, btn->mapToGlobal(p), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QCoreApplication::sendEvent(btn, &dn);
            QMouseEvent up(QEvent::MouseButtonRelease, p, btn->mapToGlobal(p), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QCoreApplication::sendEvent(btn, &up);
            settle(400);
            why("reset_one_step", w->history().steps() == steps + 1 &&
                                      w->history().step(w->history().steps() - 1).control == std::string(copy_group_id(CopyGroup::LightLeak)) + "_reset");
            why("reset_clears_keeps_seed", !w->settings().marks.leak.active && w->settings().marks.leak.amount == 1.0 && w->settings().marks.leak.seed == seed);
            why("reset_button_off", !btn->isEnabled());
        }
        const size_t n0 = seen.size();
        edit("film", [](RenderSettings& s) { s.film = ""; });
        rendered(n0);
        why("film_none", !w->settings().has_film());
        why("leak_grey", grey("leak_amount") && grey("leak_active") && grey("leak_new"));
        why("stamp_grey", grey("stamp_ev") && grey("stamp_active") && grey("stamp_format"));
        why("border_live", live("border_style") && live("border_width"));
        edit_wait("border_style", [](RenderSettings& s) { s.marks.border.style = "black"; });
        settle(1500);
        const std::optional<NavImage> c = pic();
        const QRect r = c ? image_rect(*c) : QRect();
        const int beside = r.left() > 6 ? luma8(c->bgra[size_t(r.center().y()) * size_t(c->width) + size_t(r.left() - 3)]) : -1;
        // black through the monitor's LUT is not 0; the ground beside the border is another grey
        const int ground = c ? luma8(c->bgra[size_t(r.center().y()) * size_t(c->width) + 4]) : -1;
        rec(std::format("no_film_border_x={} luma={} ground={}", r.left(), beside, ground));
        why("border_works", beside >= 0 && beside <= 20 && std::abs(ground - beside) >= 4);
        while (w->history().position() > steps0) undo_wait();
        check("no_film", why.s.empty(), why.s);
    }

    // ---- lut_dialog: File > Export LUT... end to end with its window driven by Qt (a timer answers each modal window in turn)
    {
        Why why;
        std::vector<std::function<void(QWidget*)>> script;
        int boxes = 0;
        QWidget* last_modal = nullptr;
        std::string lut_note;   // what the window offered, for the result line
        const auto click_export = [&](QWidget* m) {
            QPushButton* ok = m->findChild<QPushButton*>(QStringLiteral("export"));
            lut_note += std::format(" export_button={}/{}", ok != nullptr, ok && ok->isEnabled());
            if (ok && ok->isEnabled()) ok->click();
            else static_cast<QDialog*>(m)->reject();
        };
        const auto fill = [](QWidget* m, const fs::path& file, const char* size) {
            if (QLineEdit* e = m->findChild<QLineEdit*>(QStringLiteral("file"))) e->setText(QString::fromStdWString(file.wstring()));
            if (QComboBox* c = m->findChild<QComboBox*>(QStringLiteral("size"))) {
                for (int i = 0; i < c->count(); ++i)
                    if (c->itemText(i).contains(QString::fromLatin1(size))) c->setCurrentIndex(i);
            }
        };
        QTimer modal;
        modal.setInterval(15);
        QObject::connect(&modal, &QTimer::timeout, [&] {
            QWidget* m = QApplication::activeModalWidget();
            if (!m) {
                last_modal = nullptr;
                return;
            }
            if (m == last_modal) return;
            if (auto* box = qobject_cast<QMessageBox*>(m)) {
                ++boxes;
                box->done(QMessageBox::Ok);
                last_modal = nullptr;
                return;
            }
            last_modal = m;
            lut_note += std::format(" modal={}{}", dynamic_cast<LutDialog*>(m) != nullptr, script.size());
            if (dynamic_cast<LutDialog*>(m) && !script.empty()) {
                const auto step = script.front();
                script.erase(script.begin());
                step(m);
            } else {
                static_cast<QDialog*>(m)->reject();
            }
        });
        modal.start();
        const fs::path cube = out / L"m7j17.cube", inside = cc0 / L"M7j_Inside.cube";
        const size_t steps0 = w->history().position();
        w->edits()->flush();
        const std::string record_before = bytes_of(w->edits()->dir() / [&] {
            for (const auto& e : fs::directory_iterator(w->edits()->dir(), ec))
                if (e.is_regular_file(ec) && e.path().extension() == L".json") return e.path().filename();
            return fs::path();
        }());
        const LutChoice last0 = w->lut_last();
        const size_t luts0 = luts.size();
        // 1. Cancel: nothing written
        script.push_back([&](QWidget* m) { static_cast<QDialog*>(m)->reject(); });
        w->choose_lut();
        settle(200);
        why("cancel_nothing", luts.size() == luts0 && !fs::exists(cube, ec) && w->lut_last() == last0);
        // 2. accepted with 17
        script.push_back([&](QWidget* m) {
            fill(m, cube, "17");
            click_export(m);
        });
        w->choose_lut();
        pump_until([&] { return luts.size() > luts0; }, Clock::now() + std::chrono::seconds(60));
        why("lut_done", luts.size() == luts0 + 1 && luts.back().error.empty() && fs::exists(cube, ec));
        if (fs::exists(cube, ec)) {
            const std::string text = bytes_of(cube);
            size_t values = 0, pos = 0;
            while (pos < text.size()) {
                const size_t eol = text.find('\n', pos);
                const std::string row = text.substr(pos, eol == std::string::npos ? std::string::npos : eol - pos);
                pos = eol == std::string::npos ? text.size() : eol + 1;
                if (!row.empty() && (std::isdigit(static_cast<unsigned char>(row[0])) || row[0] == '-' || row[0] == '.')) ++values;
            }
            rec(std::format("cube_bytes={} cube_values={}", text.size(), values));
            why("cube_first_line", text.starts_with("# OTARU"));
            why("cube_size_line", text.find("LUT_3D_SIZE 17\n") != std::string::npos);
            why("cube_values", values == 17 * 17 * 17);
        }
        why("last_saved", w->lut_last().spec.size == 17 && load_app_config(app_json).lut_size == 17);
        w->edits()->flush();
        why("history_same", w->history().position() == steps0);
        const std::string record_after = bytes_of(w->edits()->dir() / [&] {
            for (const auto& e : fs::directory_iterator(w->edits()->dir(), ec))
                if (e.is_regular_file(ec) && e.path().extension() == L".json") return e.path().filename();
            return fs::path();
        }());
        why("record_same", record_before == record_after);
        // 3. a path in the photo's folder: an error box, then the window again (cancelled): nothing written
        const size_t boxes0 = size_t(boxes);
        script.push_back([&](QWidget* m) {
            fill(m, inside, "33");
            click_export(m);
        });
        script.push_back([&](QWidget* m) { static_cast<QDialog*>(m)->reject(); });
        w->choose_lut();
        settle(200);
        why("refused", size_t(boxes) == boxes0 + 1 && !fs::exists(inside, ec) && luts.size() == luts0 + 1);
        // 4. (final-review M7) a folder and a file named in Hangul, under this test's own folder: written and read back
        {
            const fs::path hangul = out / L"사진 LUT";
            fs::create_directories(hangul, ec);
            LutChoice c;
            c.path = hangul / L"한글.cube";
            c.spec.size = 17;
            const size_t n0 = luts.size();
            w->lut_to(c, w->settings());
            pump_until([&] { return luts.size() > n0; }, Clock::now() + std::chrono::seconds(60));
            why("lut_hangul_path", luts.size() == n0 + 1 && luts.back().error.empty() && fs::exists(c.path, ec) &&
                                       bytes_of(c.path).starts_with("# OTARU"));
        }
        modal.stop();
        rec("lut_dialog_trace=[" + lut_note + " ] lut_done_count=" + std::to_string(luts.size() - luts0) + (luts.empty() ? std::string() : " lut_error=" + narrow(luts.back().error)));
        check("lut_dialog", why.s.empty(), why.s);
    }

    // ---- lut_busy: during a 65 point bake the window takes a key, the UI thread's gap stays small and an Export queued behind it completes.
    // lut_queue: eight bakes queued, the jobs' arrival and the UI thread's gaps <= 100 ms (task 8a fix: before it one job every ~1.6 s, a gap of ~1.5 s each)
    for (const bool queue : {false, true}) {
        Why why;
        grab.enabled = false;   // the read-back hook is a test's own cost on the GPU thread: not while the gaps are measured
        double gap = 0;
        Clock::time_point last = Clock::now();
        QTimer tick;
        tick.setTimerType(Qt::PreciseTimer);
        std::string big;
        const Clock::time_point t_start = Clock::now();
        QObject::connect(&tick, &QTimer::timeout, [&] {
            const Clock::time_point now = Clock::now();
            const double g = ms_of(now - last);
            if (g > 50) big += std::format(" @{:.0f}ms:{:.0f}ms(lut={},export={})", ms_of(now - t_start), g, luts.size(), exported.has_value());
            gap = std::max(gap, g);
            last = now;
        });
        tick.start(10);
        const size_t bakes = queue ? 8 : 1;
        const size_t luts0 = luts.size();
        exported.reset();
        gap = 0;
        last = Clock::now();
        const Clock::time_point t0 = Clock::now();
        for (size_t k = 0; k < bakes; ++k) {
            LutChoice c;
            c.path = out / std::format(L"m7j65_{}_{}.cube", queue ? 1 : 0, k);
            c.spec.size = 65;
            w->lut_to(c, w->settings());
        }
        const fs::path jpg = out / (queue ? L"after_queue.jpg" : L"after_lut.jpg");
        w->export_to(jpg, false, 90, w->settings());
        const double post_ms = ms_of(Clock::now() - t0);   // the posts, on the UI thread
        settle(100);
        const double gap_before_key = gap;
        const bool one_before = w->view().one_to_one;
        const Clock::time_point k0 = Clock::now();
        press(Qt::CTRL | Qt::Key_1);   // View > 100 %: a key handled while the bake runs (its own first-use cost is recorded apart)
        const double key_ms = ms_of(Clock::now() - k0);
        gap = 0;
        last = Clock::now();
        why("key_handled", w->view().one_to_one != one_before);
        const bool lut_ok = pump_until([&] { return luts.size() >= luts0 + bakes; }, Clock::now() + std::chrono::seconds(120));
        const double lut_ms = ms_of(Clock::now() - t0);
        const double lut_gap = std::max(gap_before_key, gap);   // the UI thread's gap from the posts to the last bake handled, the key's own call left out
        gap = 0;
        last = Clock::now();
        const bool export_ok = pump_until([&] { return exported.has_value(); }, Clock::now() + std::chrono::seconds(120));
        settle(100);
        const double export_gap = gap;   // the queued Export's own (recorded)
        tick.stop();
        press(Qt::CTRL | Qt::Key_0);
        why("fit_again", !w->view().one_to_one);
        bool all_ok = lut_ok;
        for (size_t k = 0; k < bakes && lut_ok; ++k)
            all_ok = all_ok && luts[luts0 + k].error.empty() && fs::exists(out / std::format(L"m7j65_{}_{}.cube", queue ? 1 : 0, k), ec);
        why("lut_done", all_ok);
        why("export_done", export_ok && exported->error.empty() && fs::exists(jpg, ec));
        why("ui_gap", lut_gap <= 100.0);
        why("export_gap", export_gap <= 100.0);   // the queued Export's own, behind the LUT(s)
        const char* tag = queue ? "lut_queue" : "lut_busy";
        rec(std::format("{}_gap_ms={:.1f} {}_key_call_ms={:.1f} {}_posts_ms={:.1f} {}_export_after_gap_ms={:.1f} {}_all_ms={:.0f}", tag, lut_gap, tag, key_ms, tag,
                        post_ms, tag, export_gap, tag, lut_ms));
        rec(std::string(tag) + "_big_gaps=[" + big + " ]");
        {
            std::string jobs;
            for (size_t k = 0; k < bakes && luts0 + k < luts.size(); ++k)
                jobs += std::format(" @{:.0f}ms={:.1f}/{:.1f}", ms_of(lut_at[luts0 + k] - t0), luts[luts0 + k].bake_ms, luts[luts0 + k].write_ms);
            rec(std::string(tag) + "_jobs(arrival=bake/write)=[" + jobs + " ]");
        }
        grab.enabled = true;
        check(tag, why.s.empty(), why.s);
    }

    // ---- lut_times: the bake of each size three times (the first LUT of the process was lut_dialog's 17: the cold one), as the render thread reports it
    {
        Why why;
        grab.enabled = false;
        std::string times;
        for (const int size : {17, 33, 65})
            for (int k = 1; k <= 3; ++k) {
                const size_t luts0 = luts.size();
                LutChoice c;
                c.path = out / std::format(L"time{}_{}.cube", size, k);
                c.spec.size = size;
                w->lut_to(c, w->settings());
                const bool ok = pump_until([&] { return luts.size() > luts0; }, Clock::now() + std::chrono::seconds(120));
                why(std::format("lut{}_{}", size, k).c_str(), ok && luts.back().error.empty());
                if (ok) times += std::format(" {}_{}={:.1f}/{:.1f}", size, k, luts.back().bake_ms, luts.back().write_ms);
                settle(200);
            }
        grab.enabled = true;
        rec("lut_bake_write_ms=[" + times + " ] lut_first_bake_ms=" + (luts.empty() ? std::string("-") : std::format("{:.1f}", luts.front().bake_ms)));
        check("lut_times", why.s.empty(), why.s);
    }

    // ---- record: closed and opened again the sections keep their values; a version 9 record opens unchanged and is written as version 10
    {
        Why why;
        why("a_open", open_at(index_of(pa)));
        const RenderSettings sa = w->settings();
        const size_t steps = w->history().steps();
        why("a_has_marks", !sa.marks.identity());
        w->edits()->flush();
        why("closed", close());
        if (const std::string up = start(a, false); !up.empty()) {
            check("record", false, up);
            print_line(line + records, o.report);
            w.reset();
            tidy();
            return 1;
        }
        w->set_filmstrip(true);
        w->show_catalog_photos();
        loaded();
        if (normal_path(w->photo()) != normal_path(pa)) open_at(index_of(pa));
        why("same_marks", w->settings().marks == sa.marks && w->history().steps() == steps && w->settings() == sa);
        w->edits()->flush();
        why("closed2", close());
        // the version 9 record: written by the test from a record of this OTARU (version 10), the marks taken out
        {
            std::unique_ptr<Catalog> cb = Catalog::open(b, true);
            cb->add_photos({PC});
        }
        PhotoRecord r;
        r.photo = PC;
        r.start = app_default_settings();
        r.start.grain_seed = grain_seed_of(PC);
        r.start.marks.leak.seed = leak_seed_of(PC);
        HistoryStep st;
        st.control = "exposure_ev";
        st.settings = r.start;
        st.settings.exposure_ev = 0.5;
        r.steps.push_back(st);
        r.position = 1;
        fs::path file;
        {
            EditStore store(b / L"edits");
            store.save(r);
            store.flush();
        }
        for (const auto& e : fs::directory_iterator(b / L"edits", ec))
            if (e.is_regular_file(ec) && e.path().extension() == L".json") file = e.path();
        why("v9_written", !file.empty());
        std::string v9_bytes;
        if (!file.empty()) {
            Json j = Json::parse(bytes_of(file));
            j["version"] = 9;
            j["start"].erase("marks");
            j["start"].erase("geometry");
            j["start"].erase("scene");   // plan 18: a key of format 13, refused in 1..12
            j["start"].erase("sharpen");   // plan 19: a key of format 14, refused in 1..13
            j["start"].erase("lens");   // plan 20: a key of format 15, refused in 1..14
            j["start"].erase("transform");   // plan 21: a key of format 16, refused in 1..15
            v9_bytes = j.dump();
            std::ofstream(file, std::ios::binary) << v9_bytes;
        }
        if (const std::string up = start(b, false); !up.empty()) {
            check("record", false, up);
            print_line(line + records, o.report);
            w.reset();
            tidy();
            return 1;
        }
        w->set_filmstrip(true);
        w->show_catalog_photos();
        loaded();
        why("v9_shown", w->settings().exposure_ev == 0.5 && w->history().steps() == 1 && w->settings().marks.identity());
        w->edits()->flush();
        why("v9_unchanged", !file.empty() && bytes_of(file) == v9_bytes);
        edit_wait("exposure_ev", [](RenderSettings& s) { s.exposure_ev = 0.7; });
        w->edits()->flush();
        if (!file.empty()) {
            const Json j = Json::parse(bytes_of(file));
            why("v10_written", j.value("version", 0) == kRecordVersion && j.at("start").contains("marks"));
            rec(std::format("v9_after_edit_version={}", j.value("version", 0)));
        }
        why("closed3", close());
        check("record", why.s.empty(), why.s);
    }
    return finish(all);
}

int m7j_measure(const Options& o) {
    if (o.data_dir.empty() || o.photo.empty() || o.folder.empty()) {
        print_line("selftest-m7j: usage error: --selftest-m7j <CC0 folder> --folder <dir> --measure --data-dir <d>", o.report);
        return 1;
    }
    const fs::path a = normal_path(o.data_dir), parent = a.parent_path(), folder = normal_path(o.folder);
    const std::wstring stem = a.stem().wstring();
    const fs::path app_json = parent / (stem + L"-app.json"), presets_file = parent / (stem + L"-presets.json");
    const auto tidy = [&] {
        std::error_code ec;
        fs::remove(app_json, ec);
        fs::remove(presets_file, ec);
    };
    tidy();
    std::error_code ec;
    if (!fs::is_directory(folder, ec)) {
        print_line("selftest-m7j: not a folder: " + u8(folder), o.report);
        return 1;
    }
    const auto folder_before = listing(folder);
    const auto stamp_before = config_stamp();
    const auto deadline = Clock::now() + std::chrono::seconds(1700);
    std::string line = "selftest-m7j: measure", records;
    bool all = true;
    const auto check = [&](const char* name, bool ok, const std::string& why = {}) {
        line += std::string(" ") + name + (ok ? "=ok" : why.empty() ? "=WRONG" : "=WRONG(" + why + ")");
        all = all && ok;
    };
    const auto rec = [&](const std::string& s) { records += " " + s; };
    std::vector<FrameTimes> seen;
    auto w = std::make_unique<MainWindow>(/*activate=*/false);
    w->config_path = app_json;
    w->presets_path = presets_file;
    w->show_box = [](QMessageBox&) {};
    start_on_film(*w);   // Portra 400 and carry on: the marks set on the first photo ride along
    if (!w->open_catalog(a, true) || !w->start_rendering(o.validate)) {
        print_line("selftest-m7j: measure " + narrow(w->catalog_problem().empty() ? w->status() : w->catalog_problem()), o.report);
        w.reset();
        tidy();
        return 1;
    }
    w->on_frame = [&seen](const FrameTimes& f) { seen.push_back(f); };
    auto guard = std::make_unique<RealMouseGuard>(w.get());
    w->show();
    cover_work_area(*w);
    pump_until([&] { return w->renderer()->ready(); }, deadline);
    const auto first_frame = [&](uint64_t g, JobKind k) {
        return std::any_of(seen.begin(), seen.end(), [&](const FrameTimes& f) { return f.generation == g && f.kind == k; });
    };
    const auto loaded = [&] {
        const uint64_t g = w->generation();
        return pump_until([&] { return first_frame(g, JobKind::Load) && w->adjustments().photo().has_value(); }, Clock::now() + std::chrono::seconds(60));
    };
    const auto edit = [&](const char* control, const std::function<void(RenderSettings&)>& f) {
        RenderSettings s = w->settings();
        f(s);
        w->adjustments().set_settings(s);
        w->settings_changed(s, Change{control});
    };
    double gap = 0;
    Clock::time_point last = Clock::now();
    QTimer tick;
    tick.setTimerType(Qt::PreciseTimer);
    QObject::connect(&tick, &QTimer::timeout, [&] {
        const Clock::time_point now = Clock::now();
        gap = std::max(gap, ms_of(now - last));
        last = now;
    });
    tick.start(10);

    w->set_filmstrip(true);
    w->import_folder(folder);
    const size_t n = w->source().photos.size();
    check("listed", n >= 100, std::to_string(n));
    if (n < 100 || !loaded()) {
        tick.stop();
        w->close();
        guard.reset();
        w.reset();
        print_line(line, o.report);
        tidy();
        return 1;
    }
    settle(500);
    // all three on, on the first photo; the next photos carry them
    edit("leak_kind", [](RenderSettings& s) { s.marks.leak.kind = "roll_end"; });
    edit("leak_active", [](RenderSettings& s) { s.marks.leak.active = true; });
    edit("stamp_active", [](RenderSettings& s) { s.marks.stamp.active = true; });
    edit("border_style", [](RenderSettings& s) { s.marks.border.style = "black"; });
    settle(1500);
    rec(std::format("photos={}", n));
    std::vector<double> gaps, loads;
    size_t carried = 0;
    constexpr int kSteps = 40;
    for (int k = 0; k < kSteps; ++k) {
        settle(300);
        const uint64_t g0 = w->generation();
        gap = 0;
        last = Clock::now();
        const Clock::time_point t0 = Clock::now();
        send_key(*w, Qt::Key_Right);
        const bool ok = pump_until([&] { return w->generation() != g0 && first_frame(w->generation(), JobKind::Load); }, Clock::now() + std::chrono::seconds(60));
        const double load_ms = ms_of(Clock::now() - t0);
        settle(100);
        if (!ok) {
            check("step", false, std::to_string(k));
            break;
        }
        gaps.push_back(gap);
        loads.push_back(load_ms);
        const FilmMarks& m = w->settings().marks;
        carried += m.leak.active && m.stamp.active && m.border.style == "black";
    }
    check("carried", carried == gaps.size() && !gaps.empty(), std::to_string(carried));
    const double gap_max = gaps.empty() ? -1 : *std::max_element(gaps.begin(), gaps.end());
    check("ui_gap", !gaps.empty() && gap_max <= 100.0, std::format("{:.1f}", gap_max));
    rec(std::format("steps={} ui_gap_max_ms={:.1f} ui_gap_median_ms={:.1f} load_median_ms={:.0f} load_max_ms={:.0f} peak_ws_mib={:.0f}", gaps.size(), gap_max,
                    median_of(gaps), median_of(loads), loads.empty() ? -1.0 : *std::max_element(loads.begin(), loads.end()), peak_working_set_mib()));
    tick.stop();
    w->on_frame = {};
    w->close();
    const bool closed = w->closed() && !w->catalog();
    guard.reset();
    w.reset();
    check("closed", closed);
    const bool untouched = config_stamp() == stamp_before && listing(folder) == folder_before;
    check("config", untouched);
    tidy();
    print_line(line + records, o.report);
    return all ? 0 : 1;
}

}  // namespace otaru::app
