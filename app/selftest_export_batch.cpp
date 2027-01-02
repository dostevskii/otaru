#include <QtGui/private/qhighdpiscaling_p.h>   // window-system input: its positions are native pixels (Qt6::GuiPrivate)
#include <qpa/qwindowsysteminterface.h>
#include <QAbstractButton>
#include <QApplication>
#include <QLineEdit>
#include <QLockFile>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QScrollArea>

#include <omp.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cwctype>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "app/canvas_widget.hpp"
#include "app/catalog.hpp"
#include "app/controls.hpp"
#include "app/copy_settings.hpp"
#include "app/data_guard.hpp"
#include "app/slider_row.hpp"
#include "app/thumb_strip.hpp"
#include "app/export_dialog.hpp"
#include "app/export_progress.hpp"
#include "app/film_key.hpp"
#include "app/main_window.hpp"
#include "app/platform.hpp"
#include "app/qtr.hpp"
#include "app/selftest.hpp"
#include "app/selftest_util.hpp"
#include "engine/mask.hpp"
#include "raw/raw_decode.hpp"

namespace otaru::app {

namespace fs = std::filesystem;

namespace {
constexpr const char* kSamples[] = {"Canon_EOS_6D_Mark_II_RAW_32.CR2", "Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF", "Sony_ILCE-7M4_14bit_32.ARW",
                                    "Olympus_E-M1MarkIII_16bit_43.ORF",  "Canon_EOS_R5_32.CR3",                              "Panasonic_DC-S5_32.RW2"};

std::string slurp(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}
std::vector<fs::path> files_in(const fs::path& d) {
    std::vector<fs::path> r;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(d, ec))
        if (e.is_regular_file(ec)) r.push_back(e.path());
    std::sort(r.begin(), r.end());
    return r;
}
std::vector<uint16_t> codes(const fs::path& p) {   // empty: not readable
    try {
        return read_export(p, false, true).codes;
    } catch (const std::exception&) {
        return {};
    }
}
bool same_pixels(const fs::path& a, const fs::path& b) {
    const std::vector<uint16_t> x = codes(a);
    return !x.empty() && x == codes(b);
}
// Input as the platform plugin hands it to Qt (plan 31 task 7): inside the process, no OS input, and past Qt's own modal and shortcut checks, which
// QCoreApplication::sendEvent goes around.
void ws_mouse(QWidget* at, QPointF p, QEvent::Type type) {
    QWindow* window = at->window()->windowHandle();
    const QPointF global = at->mapToGlobal(p);
    const bool release = type == QEvent::MouseButtonRelease;
    QWindowSystemInterface::handleMouseEvent<QWindowSystemInterface::SynchronousDelivery>(
        window, QHighDpi::toNativeLocalPosition(at->window()->mapFromGlobal(global), window), QHighDpi::toNativeGlobalPosition(global, window),
        release ? Qt::NoButton : Qt::LeftButton, type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton, type);
}
void ws_click(QWidget* at, QPointF p) {
    ws_mouse(at, p, QEvent::MouseButtonPress);
    ws_mouse(at, p, QEvent::MouseButtonRelease);
}
void ws_key(QWidget* to, Qt::Key key, Qt::KeyboardModifiers m = Qt::NoModifier) {
    if (kMac && QWindowSystemInterface::handleShortcutEvent(to->windowHandle(), 0, key, m, 0, 0, 0)) return;   // there the platform asks for shortcuts first, not Qt
    for (const QEvent::Type type : {QEvent::KeyPress, QEvent::KeyRelease})
        QWindowSystemInterface::handleKeyEvent<QWindowSystemInterface::SynchronousDelivery>(to->windowHandle(), type, key, m);
}
struct HideCount : QObject {
    int hides = 0;
    bool eventFilter(QObject*, QEvent* e) override {
        hides += e->type() == QEvent::Hide;
        return false;
    }
};
bool all_whole(const fs::path& d) {   // every file readable, no temporary one
    for (const fs::path& f : files_in(d))
        if (f.wstring().find(L".otaru-") != std::wstring::npos || codes(f).empty()) return false;
    return true;
}

// ---- plan 31 task 6: --perf <FX3 folder> [--count <n>]. Numbers, not behaviour. The FX3 photos are the owner's private copies: counts, times and
// memory are printed, never a name of theirs. Without --count: I1 and I2 (144 entries: 36 FX3 files, four times), I5 (slider drags during a run)
// and I6 (the CC0 photos twice). With it: one run of n entries of the FX3 files (I7). "All effects": Portra 400 on Endura, the defaults' grain,
// halation and glare, one mist, the lens profile, auto exposure.
// The bytes in use of the whole card, all programs, twice a second (MiB)
struct CardUse {
    QProcess smi;
    CardUse() { smi.start(QStringLiteral("nvidia-smi"), {QStringLiteral("--query-gpu=memory.used"), QStringLiteral("--format=csv,noheader,nounits"), QStringLiteral("-lms"), QStringLiteral("500")}); }
    ~CardUse() {
        smi.kill();
        smi.waitForFinished(5000);
    }
    double take() {   // the largest since the last take; -1: none
        smi.waitForReadyRead(700);
        double most = -1;
        for (const QByteArray& line : smi.readAllStandardOutput().split('\n')) {
            bool ok = false;
            const double v = line.trimmed().toDouble(&ok);
            if (ok) most = std::max(most, v);
        }
        return most;
    }
};
struct PerfSample {
    size_t done = 0;                                   // files written so far
    double ws = 0, peak_ws = 0, peak_commit = 0, device = 0;   // MiB
};
struct PerfRun {
    BatchResult r;
    double wall_s = 0, card_peak = -1;
    std::vector<PerfSample> samples;   // one each half second
};

int export_batch_perf(const Options& o) {
    const bool long_run = o.count > 0 && o.row.empty();
    const size_t row_entries = o.count > 0 ? size_t(o.count) : o.row == "beside-33mp" ? 144 : o.row == "mixed" ? 24 : 16;
    const fs::path a = normal_path(o.data_dir), parent = a.parent_path(), root = build_root();
    const std::wstring stem = a.stem().wstring();
    const fs::path app_json = parent / (stem + L"-app.json"), outdir = parent / (stem + L"-out");
    const auto say = [&](const std::string& line) { print_line("selftest-export-batch: perf: " + line, o.report); };
    const auto raws_in = [](const fs::path& d) {
        std::vector<fs::path> r;
        for (const fs::path& f : files_in(d)) {
            std::wstring e = f.extension().wstring();
            std::transform(e.begin(), e.end(), e.begin(), ::towlower);
            if (e != L".json" && e != L".txt" && e != L".md") r.push_back(f);
        }
        return r;
    };
    std::vector<fs::path> fx3, cc0;
    for (const wchar_t* sub : {L"kyoto", L"japan", L"hk"})
        for (const fs::path& f : raws_in(o.perf / sub)) fx3.push_back(normal_path(f));
    if (!long_run)
        for (const fs::path& f : raws_in(o.photo)) cc0.push_back(normal_path(f));
    if (fx3.size() != 36 || (!long_run && cc0.size() != 12)) {
        say(std::format("expected 36 FX3 and 12 CC0 photos, found {} and {}", fx3.size(), cc0.size()));
        return 1;
    }
    {
        std::vector<fs::path> args{o.photo, o.perf};
        if (const fs::path def = default_catalog_path(documents_folder()); !def.empty()) args.push_back(def);
        if (const std::string why = catalog_dir_refusal(a, root, args); !why.empty()) return say("data-dir refused: " + why), 1;
        if (!wide(outdir).starts_with(wide(root))) return say("the work folder is not under the build tree"), 1;
    }
    const auto tidy = [&] {
        clean_data_dir(a, root);
        std::error_code ec;
        fs::remove(app_json, ec);
        fs::remove_all(outdir, ec);
    };
    tidy();
    fs::create_directories(outdir);
    CardUse card;
    // The 50 MP photo with two mists takes about 7,000 MiB with the spectra in system memory (plan 31 task 8; 8,618 and more before); this PC nearly
    // froze at about 10,600. Without that much room the row does not start: the photo cannot be rendered in less
    if (o.row == "50mp-mists")
        if (const double others_mib = card.take(); others_mib <= 0 || others_mib + 7000 > 10000)
            return say(std::format("50mp-mists NOT RUN: it needs 7000 MiB below 10000, and other programs hold {:.0f} MiB (0: no nvidia-smi)", others_mib)), tidy(), 77;   // ctest: skipped
    const auto deadline = Clock::now() + std::chrono::seconds(long_run ? 4100 : 1750);
    bool all = true;
    const auto gate = [&](const char* name, bool ok) {
        all = all && ok;
        say(std::string("gate ") + name + (ok ? " ok" : " FAILED"));
    };

    std::unique_ptr<MainWindow> w = std::make_unique<MainWindow>(/*activate=*/false);
    std::vector<BatchResult> results;
    std::optional<ExportDone> single;
    std::vector<FrameTimes> frames;
    w->config_path = app_json;
    w->show_box = [](QMessageBox&) {};
    w->reveal_in_explorer = [](const fs::path&) {};
    w->on_batch = [&](const BatchResult& r) { results.push_back(r); };
    w->on_export = [&](const ExportDone& d) { single = d; };
    w->on_frame = [&](const FrameTimes& f) { frames.push_back(f); };
    const auto fail_out = [&](const std::string& why) {
        say(why);
        w->close();
        pump_until([&] { return w->closed(); }, Clock::now() + std::chrono::seconds(60));
        w.reset();
        tidy();
        return 1;
    };
    if (!w->open_catalog(a, true) || !w->start_rendering(o.validate)) return fail_out("no catalog or renderer");
    w->show();
    cover_work_area(*w);
    std::optional<RealMouseGuard> guard(std::in_place, w.get());
    if (!pump_until([&] { return w->renderer()->ready(); }, deadline)) return fail_out("not ready");
    std::vector<fs::path> files = fx3;
    files.insert(files.end(), cc0.begin(), cc0.end());
    w->import_files(files);
    w->show_catalog_photos();
    w->set_auto_exposure(true);
    w->set_mode(Mode::Grid);
    settle(3000);
    if (w->source().photos.size() != files.size()) return fail_out("the photos were not imported");

    const auto ref_of = [&](const fs::path& f) {
        for (const PhotoRef& r : w->catalog()->photos())
            if (r.path == f && r.copy == 0) return r;
        return PhotoRef{};
    };
    const auto index_of = [&](const PhotoRef& p) {
        const auto& s = w->source().photos;
        return size_t(std::find(s.begin(), s.end(), p) - s.begin());
    };
    const auto pick = [&](const std::vector<PhotoRef>& refs) {
        ThumbStrip* strip = w->mode() == Mode::Grid ? w->grid() : w->filmstrip();
        for (size_t i = 0; i < refs.size(); ++i) click_cell_of(strip, index_of(refs[i]), i ? Qt::ControlModifier : Qt::NoModifier);
        settle(400);
    };
    const auto open_photo = [&](const PhotoRef& p) {
        w->set_mode(Mode::Develop);
        const uint64_t g = w->generation();
        const size_t i = index_of(p);
        if (i >= w->source().photos.size()) return false;
        w->show_index(i);
        const bool ok = w->generation() == g || pump_until([&] { return w->adjustments().photo().has_value(); }, Clock::now() + std::chrono::seconds(90));
        settle(2500);
        return ok;
    };

    // ---- every photo's settings: set on the first, pasted on the rest (what a person would do)
    std::vector<PhotoRef> mine, others;
    for (const fs::path& f : fx3) mine.push_back(ref_of(f));
    for (const fs::path& f : cc0) others.push_back(ref_of(f));
    if (!open_photo(mine[0])) return fail_out("the first photo did not open");
    RenderSettings s = w->settings();
    s.film = "kodak_portra_400", s.print = "kodak_portra_endura";
    s.mist.active = o.row != "beside-33mp";   // that row's photos are plain, so that the run has a pipeline of its own beside the screen's (with a mist they borrow)
    s.auto_exposure = true;
    w->adjustments().set_settings(s);
    w->settings_changed(s, Change{"exposure"});
    settle(3000);
    w->set_copy_mask(non_default_groups(w->settings(), app_default_settings()));
    w->copy_settings(false);
    w->set_mode(Mode::Grid);
    settle(800);
    {
        std::vector<PhotoRef> targets = mine;
        targets.insert(targets.end(), others.begin(), others.end());
        pick(targets);
        w->paste_settings();
        const auto has = [&](const PhotoRef& p) {
            const std::optional<PhotoRecord> record = w->edits()->load(p);
            if (!record) return false;
            const RenderSettings c = current_settings(*record);
            return c.film == s.film && c.print == s.print && c.mist.active == s.mist.active && c.auto_exposure && c.lens.profile;
        };
        if (!pump_until([&] { return std::all_of(targets.begin() + 1, targets.end(), has); }, deadline)) return fail_out("the settings were not pasted");
        settle(2000);
    }

    // `set` grown to `want` entries by virtual copies of its own first ones (Ctrl+')
    const auto grow = [&](std::vector<PhotoRef>& set, size_t want) {
        w->set_mode(Mode::Grid);
        settle(800);
        while (set.size() < want) {
            const size_t k = std::min(set.size(), want - set.size()), was = w->catalog()->photos().size();
            const std::vector<PhotoRef> before = w->catalog()->photos();
            pick(std::vector<PhotoRef>(set.begin(), set.begin() + k));
            if (w->grid()->selection().count() != k) return say(std::format("picked {} of {}", w->grid()->selection().count(), k)), false;
            send_key(*w, Qt::CTRL | Qt::Key_Apostrophe);
            if (!pump_until([&] { return w->catalog()->photos().size() == was + k && w->source().photos.size() == was + k; }, deadline))
                return say(std::format("virtual copies: {} of {} more", w->catalog()->photos().size() - was, k)), false;
            settle(1500);
            for (const PhotoRef& r : w->catalog()->photos())
                if (std::find(before.begin(), before.end(), r) == before.end()) set.push_back(r);
            say(std::format("entries {}", set.size()));
        }
        return true;
    };
    const auto in_order = [&](std::vector<PhotoRef> refs) {
        std::sort(refs.begin(), refs.end(), [&](const PhotoRef& x, const PhotoRef& y) { return index_of(x) < index_of(y); });
        return refs;
    };
    const auto export_settings = [&](const wchar_t* sub) {
        ExportSettings es;
        es.default_path = false;
        es.folder = outdir / sub;
        es.tmpl = L"{seq}_{name}_{copy}";
        es.seq_digits = 4;
        es.open_after = false;
        return es;
    };
    const auto written_in = [](const fs::path& d) {
        size_t n = 0;
        std::error_code ec;
        for (const auto& e : fs::directory_iterator(d, ec)) n += e.path().extension() == L".jpg";
        return n;
    };
    const auto run = [&](const std::vector<PhotoRef>& refs, const ExportSettings& es) {
        PerfRun p;
        const size_t n = results.size();
        ExportChoice c;
        c.settings = es;
        card.take();
        const auto start = Clock::now();
        auto next = start;
        w->export_photos(refs, c);
        const bool ok = pump_until(
            [&] {
                if (Clock::now() >= next) {
                    next = Clock::now() + std::chrono::milliseconds(500);
                    p.samples.push_back({written_in(es.folder), working_set_mib(), peak_working_set_mib(), peak_commit_mib(),
                                         w->renderer()->gpu_stats().device_now_mib});
                }
                return results.size() > n && !w->exporting();
            },
            deadline);
        p.wall_s = std::chrono::duration<double>(Clock::now() - start).count();
        p.card_peak = card.take();
        if (ok) p.r = results.back();
        return p;
    };
    const auto report = [&](const char* name, const PerfRun& p) {
        const RenderThread::GpuStats g = w->renderer()->gpu_stats();
        // card_peak and budget_usage / device_peak: the whole card (all programs, nvidia-smi) during this run; our own buffers and the driver's
        // usage of this process, the largest since the process started
        say(std::format("{} total={} written={} failed={} skipped={} wall_s={:.1f} run_s={:.1f} photos_per_s={:.2f} peak_working_set_mib={:.0f} "
                        "peak_commit_mib={:.0f} card_peak_mib={:.0f} gpu_budget_usage_mib={:.0f} device_peak_mib={:.0f} borrowed_so_far={} batch_job_max_ms={:.0f}",
                        name, p.r.total, p.r.written, p.r.failed.size(), p.r.skipped, p.wall_s, p.r.ms / 1000, p.r.written / p.wall_s,
                        peak_working_set_mib(), peak_commit_mib(), p.card_peak, g.budget_usage_mib, g.device_peak_mib, g.batch_borrowed, g.batch_job_max_ms));
        for (const BatchFailure& f : p.r.failed) say("  failed: " + narrow(wide(f.photo.path.filename())) + ": " + narrow(f.why));
    };
    const auto erase = [](const fs::path& d) {   // this test's own output
        std::error_code ec;
        fs::remove_all(d, ec);
    };
    // Six drags of the open photo's exposure (or, `while_running`, one after another for as long as the run goes), rest_ms apart
    const auto drags = [&](const std::string& name, bool move_first, int rest_ms = 1500, bool while_running = false) {
        SliderRow* row = w->adjustments().slider("exposure_ev");
        for (QWidget* up = row->parentWidget(); up; up = up->parentWidget())
            if (auto* area = qobject_cast<QScrollArea*>(up)) area->ensureWidgetVisible(row);
        std::vector<double> first, event, job;
        for (int k = 0; while_running ? w->exporting() && Clock::now() < deadline : k < 6; ++k) {
            settle(rest_ms);
            const double t = row->track_t(row->value()), to = t < 0.5 ? t + 0.2 : t - 0.2;
            if (move_first) {
                const QPointF at = row->point_at(t);
                QMouseEvent move(QEvent::MouseMove, at, row->mapToGlobal(at), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                QCoreApplication::sendEvent(row, &move);
                settle(300);
            }
            frames.clear();
            std::vector<Post> script{{row, mouse(row, QEvent::MouseButtonPress, row->point_at(t)), 0}};
            for (int i = 1; i <= 60; ++i) script.push_back({row, mouse(row, QEvent::MouseMove, row->point_at(t + (to - t) * i / 60.0)), 8});
            script.push_back({row, mouse(row, QEvent::MouseButtonRelease, row->point_at(to)), 8});
            std::vector<Clock::time_point> stamps;
            if (!drive(script, deadline, &stamps)) return;
            settle(800);
            bool seen = false;
            for (const FrameTimes& f : frames) {
                if (f.kind != JobKind::Drag || f.presented == Clock::time_point{} || f.event < stamps.front()) continue;
                const double from_event = std::chrono::duration<double, std::milli>(f.presented - f.event).count();
                if (!seen) first.push_back(from_event), seen = true;
                else {
                    event.push_back(from_event);
                    job.push_back(std::chrono::duration<double, std::milli>(f.presented - f.start).count());
                }
            }
        }
        say(std::format("{} drags={} first_frame_ms median={:.0f} max={:.0f} | drag frames={} event_to_present_ms median={:.1f} p95={:.1f} "
                        "job_ms median={:.1f} still_running={} status={}",
                        name, first.size(), median_of(first), first.empty() ? -1.0 : *std::max_element(first.begin(), first.end()), event.size(),
                        median_of(event), percentile(event, 0.95), median_of(job), w->exporting(), narrow(w->status())));
    };

    // I6: the CC0 photos, 12 to 51 MP, while the 33 MP one (one mist, as they) is the photo open
    const auto mixed_run = [&](const std::vector<PhotoRef>& refs) {
        if (!open_photo(ref_of(*std::find_if(cc0.begin(), cc0.end(), [](const fs::path& f) { return f.extension() == L".ARW"; })))) return false;
        w->set_mode(Mode::Grid);
        settle(1500);
        const PerfRun p = run(in_order(refs), export_settings(L"i6"));
        report("I6", p);
        gate("I6_no_failure", p.r.written == refs.size() && p.r.failed.empty());
        gate("I6_card_under_10000", p.card_peak > 0 && p.card_peak < 10000);
        erase(outdir / L"i6");
        return true;
    };

    if (long_run) {
        std::vector<PhotoRef> entries = mine;
        if (!grow(entries, size_t(o.count))) return fail_out("no entries");
        entries = in_order(entries);
        settle(5000);
        say(std::format("before the run: working_set_mib={:.0f}", working_set_mib()));
        const ExportSettings es = export_settings(L"long");
        const PerfRun p = run(entries, es);
        report("I7", p);
        gate("written", p.r.written == entries.size() && p.r.failed.empty() && p.r.total == entries.size());
        // the first and the last 500 written files' samples
        const auto window = [&](size_t from, size_t to, const char* name) {
            double sum = 0, lo = 0, hi = 0, dev = 0, peak = 0, commit = 0;
            size_t n = 0;
            for (const PerfSample& x : p.samples)
                if (x.done > from && x.done <= to) {
                    sum += x.ws, lo = n ? std::min(lo, x.ws) : x.ws, hi = std::max(hi, x.ws), dev = std::max(dev, x.device);
                    peak = x.peak_ws, commit = x.peak_commit, ++n;
                }
            say(std::format("memory {}: samples={} working_set_mib mean={:.0f} min={:.0f} max={:.0f} device_max_mib={:.0f} peak_working_set_at_end={:.0f} "
                            "peak_commit_at_end={:.0f}", name, n, n ? sum / double(n) : -1, lo, hi, dev, peak, commit));
            return n ? sum / double(n) : -1.0;
        };
        const size_t edge = std::min<size_t>(500, entries.size() / 2);
        const double first = window(0, edge, "first"), last = window(entries.size() - edge, entries.size(), "last");
        if (entries.size() >= 1000) gate("memory_growth_le_100", first > 0 && last > 0 && last - first <= 100);
        const std::vector<fs::path> out = files_in(es.folder);
        uint64_t bytes = 0;
        size_t unreadable = 0;
        for (const fs::path& f : out) {
            std::error_code ec;
            bytes += fs::file_size(f, ec);
            unreadable += f.wstring().find(L".otaru-") != std::wstring::npos || codes(f).empty();
        }
        say(std::format("output files={} bytes={} mean_mb={:.2f} unreadable_or_temporary={}", out.size(), bytes,
                        out.empty() ? 0.0 : double(bytes) / double(out.size()) / 1e6, unreadable));
        gate("files_whole", out.size() == entries.size() && unreadable == 0);
    } else if (o.row == "beside-33mp") {
        // 12 MP photos in the background while a 33 MP photo (the CC0 Sony) with two mists is on screen and its slider is let go every few seconds
        std::vector<PhotoRef> entries = mine;
        if (!grow(entries, row_entries)) return fail_out("no entries");
        entries.resize(row_entries);
        entries = in_order(entries);
        if (!open_photo(ref_of(*std::find_if(cc0.begin(), cc0.end(), [](const fs::path& f) { return f.extension() == L".ARW"; }))))
            return fail_out("the screen photo did not open");
        RenderSettings two = w->settings();
        two.mist.active = two.enlarger_mist.active = true;
        w->adjustments().set_settings(two);
        w->settings_changed(two, Change{"exposure"});
        settle(5000);
        ExportSettings es = export_settings(L"row");
        es.background = true;
        const size_t n = results.size();
        ExportChoice c;
        c.settings = es;
        card.take();
        const auto start = Clock::now();
        w->export_photos(entries, c);
        if (!pump_until([&] { return written_in(es.folder) >= 2; }, deadline)) return fail_out("the background run did not write");
        drags("beside-33mp", false, 3000, true);
        if (!pump_until([&] { return results.size() > n && !w->exporting(); }, deadline)) return fail_out("the run did not end");
        PerfRun p;
        p.r = results.back();
        p.wall_s = std::chrono::duration<double>(Clock::now() - start).count();
        p.card_peak = card.take();
        report("beside-33mp", p);
        gate("no_failure", p.r.written == row_entries && p.r.failed.empty());
        gate("card_under_10000", p.card_peak > 0 && p.card_peak < 10000);
        erase(es.folder);
    } else if (o.row == "mixed") {
        std::vector<PhotoRef> mixed = others;
        if (!grow(mixed, row_entries)) return fail_out("no mixed entries");
        mixed.resize(row_entries);
        if (!mixed_run(mixed)) return fail_out("the mixed run did not run");
    } else if (o.row == "50mp-mists") {
        // a run that blocks the app, of 50 MP photos (the CC0 Hasselblad) with two mists
        const PhotoRef big = ref_of(*std::find_if(cc0.begin(), cc0.end(), [](const fs::path& f) { return f.extension() == L".3FR"; }));
        if (!open_photo(big)) return fail_out("the 50 MP photo did not open");
        RenderSettings two = w->settings();
        two.enlarger_mist.active = true;
        w->adjustments().set_settings(two);
        w->settings_changed(two, Change{"exposure"});
        settle(5000);
        std::vector<PhotoRef> entries{big};
        if (!grow(entries, row_entries)) return fail_out("no entries");
        settle(5000);
        const PerfRun p = run(in_order(entries), export_settings(L"row"));
        report("50mp-mists", p);
        gate("no_failure", p.r.written == row_entries && p.r.failed.empty());
        gate("card_under_10000", p.card_peak > 0 && p.card_peak < 10000);
        erase(outdir / L"row");
    } else {
        std::vector<PhotoRef> entries = mine;
        if (!grow(entries, 144)) return fail_out("no entries");
        entries = in_order(entries);
        std::vector<PhotoRef> mixed = others;
        if (!grow(mixed, 24)) return fail_out("no mixed entries");
        const PhotoRef xtrans = ref_of(*std::find_if(cc0.begin(), cc0.end(), [](const fs::path& f) { return f.extension() == L".RAF"; }));
        const PhotoRef screen = ref_of(*std::find_if(cc0.begin(), cc0.end(), [](const fs::path& f) { return f.extension() == L".ARW"; }));
        std::vector<PhotoRef> xrefs{xtrans};
        if (!grow(xrefs, 32)) return fail_out("no X-Trans entries");
        settle(5000);
        say(std::format("before the runs: working_set_mib={:.0f}", working_set_mib()));

        // I1, the extra row: the 144 as the growing above left the screen, with a large photo with a mist on it (no speed gate: the row is recorded)
        {
            const PerfRun p = run(entries, export_settings(L"i1-large"));
            report("I1-large-mist-open", p);
            gate("I1_large_no_failure", p.r.written == 144 && p.r.failed.empty());
            gate("I1_large_card_under_10000", p.card_peak > 0 && p.card_peak < 10000);
            erase(outdir / L"i1-large");
        }
        // I1, the gate: a 12 MP photo open (an FX3 one, as a person exporting their folder has)
        if (!open_photo(mine[0])) return fail_out("the 12 MP photo did not open");
        w->set_mode(Mode::Grid);
        settle(1500);
        {
            const PerfRun p = run(entries, export_settings(L"i1"));
            report("I1", p);
            gate("I1_ge_2_per_s", p.r.written == 144 && p.r.failed.empty() && p.r.written / p.wall_s >= 2.0);
            gate("I1_card_under_10000", p.card_peak > 0 && p.card_peak < 10000);
            erase(outdir / L"i1");
        }
        {
            ExportSettings es = export_settings(L"i2");
            es.resize.mode = ResizeMode::LongEdge;
            es.resize.edge = 2048;
            const PerfRun p = run(entries, es);
            report("I2", p);
            gate("I2_no_failure", p.r.written == 144 && p.r.failed.empty());
            erase(outdir / L"i2");
        }

        // I5: the CC0 Sony on screen, its exposure dragged: with no run, then during a run in the background, without and with a pointer move 300 ms before
        if (!open_photo(screen)) return fail_out("the screen photo did not open");
        drags("no-run", false);
        for (const auto& [name, refs] : {std::pair<const char*, const std::vector<PhotoRef>*>{"12MP", &entries}, {"X-Trans", &xrefs}})
            for (const bool move_first : {false, true}) {
                ExportSettings es = export_settings(L"i5");
                es.background = true;
                const size_t n = results.size();
                ExportChoice c;
                c.settings = es;
                w->export_photos(*refs, c);
                if (!pump_until([&] { return written_in(es.folder) >= 2; }, deadline)) return fail_out("the background run did not write");
                drags(std::string(name) + (move_first ? " pointer-before" : " no-pointer"), move_first);
                if (w->exporting())
                    if (auto* cancel = w->export_window()->findChild<QPushButton*>(QStringLiteral("run_cancel"))) cancel->click();
                if (!pump_until([&] { return results.size() > n && !w->exporting(); }, deadline)) return fail_out("the run did not end");
                erase(es.folder);
            }

        if (!mixed_run(mixed)) return fail_out("I6 did not run");

        // The stages alone, for where a run waits: the decode on one thread (as a run's decoder does it, X-Trans apart), a single export's GPU and write
        {
            std::vector<double> decode, gpu, write, total;
            std::thread([&] {
                omp_set_num_threads(1);
                for (const fs::path& f : fx3) {
                    const auto t = Clock::now();
                    { const auto image = raw::decode_as_shot(f); }
                    decode.push_back(std::chrono::duration<double, std::milli>(Clock::now() - t).count());
                }
                if (!kMac) omp_pause_resource_all(omp_pause_hard);
            }).join();
            for (size_t i = 0; i < fx3.size(); i += 6) {
                if (!open_photo(ref_of(fx3[i]))) break;
                single.reset();
                w->export_file(outdir / L"single.jpg", export_settings(L"x"), Collision::Overwrite, w->settings());
                if (!pump_until([&] { return single.has_value(); }, deadline) || !single->error.empty()) break;
                gpu.push_back(single->gpu_ms), write.push_back(single->write_ms), total.push_back(single->total_ms);
            }
            say(std::format("stages: decode_one_thread_ms median={:.0f} | single export of {} photos: gpu_ms median={:.0f} write_ms median={:.0f} total_ms median={:.0f}",
                            median_of(decode), gpu.size(), median_of(gpu), median_of(write), median_of(total)));
        }
    }

    w->close();
    pump_until([&] { return w->closed(); }, Clock::now() + std::chrono::seconds(120));
    w.reset();
    tidy();
    say(all ? "PASS" : "FAIL");
    return all ? 0 : 1;
}
}  // namespace

// --selftest-export-batch <CC0 folder> --data-dir <d> (plan 31 task 4): the export of many photos on the real window. Copies of six CC0 photos in
// <stem>-photos\, a second catalog <stem>-b.otaru, every file written under <stem>-out. The dialog is driven (drive_export_dialog), no box is exec'd
// (ask_collision_all, show_box), Explorer is a fake. Rows: selection_exports, unopened_same_as_single, never_opened_metered,
// one_open_photo_old_path, ask_apply_all, single_blocks_input, single_in_background, blocked_run, blocked_close_asks, switched_in_the_middle,
// pointer_holds_the_run, edit_while_running,
// single_refused_while_running, cancel_mid_run, no_leftovers, missing_and_broken,
// overwrite_keeps_added_folder, overwrite_keeps_coming_photo, catalog_switch_keeps_originals, reveal_once, records_untouched, close_while_running, no_gpu_thread. Exit 0 when all pass.
int selftest_export_batch(const Options& o) {
    if (o.data_dir.empty() || o.photo.empty()) {
        print_line("selftest-export-batch: usage error: --selftest-export-batch <CC0 folder> --data-dir <d>", o.report);
        return 1;
    }
    if (!o.perf.empty()) return export_batch_perf(o);
    const fs::path a = normal_path(o.data_dir), parent = a.parent_path(), root = build_root(), cc0 = normal_path(o.photo);
    const std::wstring stem = a.stem().wstring();
    const fs::path b = parent / (stem + L"-b.otaru"), app_json = parent / (stem + L"-app.json"), outdir = parent / (stem + L"-out"),
                   photos = parent / (stem + L"-photos");
    for (const char* name : kSamples)
        if (!fs::is_regular_file(cc0 / name)) {
            print_line(std::string("selftest-export-batch: not a CC0 sample: ") + name, o.report);
            return 1;
        }
    {
        std::vector<fs::path> args{o.photo};
        if (const fs::path def = default_catalog_path(documents_folder()); !def.empty()) args.push_back(def);
        for (const fs::path& d : {a, b})
            if (const std::string why = catalog_dir_refusal(d, root, args); !why.empty()) {
                print_line("selftest-export-batch: data-dir refused: " + why, o.report);
                return 1;
            }
        for (const fs::path& d : {outdir, photos})
            if (!wide(d).starts_with(wide(root))) {
                print_line("selftest-export-batch: a work folder is not under the build tree: " + u8(d), o.report);
                return 1;
            }
    }
    const auto tidy = [&] {
        clean_data_dir(a, root);
        clean_data_dir(b, root);
        std::error_code ec;
        fs::remove(app_json, ec);
        fs::remove_all(outdir, ec);
        fs::remove_all(photos, ec);
    };
    tidy();
    fs::create_directories(outdir);
    fs::create_directories(photos);
    std::vector<fs::path> files;
    for (const char* name : kSamples) {
        files.push_back(photos / name);
        fs::copy_file(cc0 / name, files.back());
        // a whole second: this library sets a file time to the second only, and missing_and_broken puts one back
        fs::last_write_time(files.back(), std::chrono::floor<std::chrono::seconds>(fs::last_write_time(files.back())));
    }
    const auto stamp_before = config_stamp();
    const auto deadline = Clock::now() + std::chrono::seconds(850);
    bool all = true;
    const auto check = [&](const char* name, bool ok) {
        all = all && ok;
        print_line(std::string("selftest-export-batch: ") + name + (ok ? " ok" : " WRONG"), o.report);
    };

    std::unique_ptr<MainWindow> w = std::make_unique<MainWindow>(/*activate=*/false);
    std::vector<BatchResult> results;
    std::vector<fs::path> revealed;
    std::vector<std::pair<size_t, fs::path>> asked;   // remaining, the clashing path
    std::function<CollisionAnswer(size_t)> answer = [](size_t) { return CollisionAnswer{}; };
    std::optional<ExportDone> single;
    bool press_stop = false, press_keep = false, end_under_box = false;
    int boxes = 0, dialogs = 0;
    w->config_path = app_json;
    w->show_box = [&](QMessageBox& m) {
        ++boxes;
        if (end_under_box) pump_until([&] { return !w->exporting(); }, deadline);   // the run ends while the box is up
        for (QAbstractButton* button : m.buttons())
            if ((press_stop && button->text() == qtr(Str::ExportQuitStop)) || (press_keep && button->text() == qtr(Str::ExportQuitKeep))) return button->click();
    };
    w->ask_new_collection = [](bool) { return std::optional(MainWindow::NewCollectionAnswer{L"Kyoto", false}); };
    w->reveal_in_explorer = [&](const fs::path& p) { revealed.push_back(p); };   // never the real Explorer
    w->on_batch = [&](const BatchResult& r) { results.push_back(r); };
    w->on_export = [&](const ExportDone& d) { single = d; };
    w->ask_collision_all = [&](const fs::path& p, size_t remaining) {
        asked.emplace_back(remaining, p);
        return answer(remaining);
    };
    start_on_film(*w);
    const auto fail_out = [&](const char* why) {
        print_line(std::string("selftest-export-batch: ") + why, o.report);
        w->close();
        pump_until([&] { return w->closed(); }, Clock::now() + std::chrono::seconds(60));
        w.reset();
        tidy();
        return 1;
    };
    if (!w->open_catalog(b, true) || !w->open_catalog(a, true) || !w->start_rendering(o.validate)) return fail_out("no catalog or renderer");
    w->show();
    cover_work_area(*w);
    std::optional<RealMouseGuard> guard(std::in_place, w.get());
    if (!pump_until([&] { return w->renderer()->ready(); }, deadline)) return fail_out("not ready");
    w->import_files(files);
    if (w->source().photos.size() != files.size()) return fail_out("the photos were not imported");
    w->set_auto_exposure(true);
    w->set_mode(Mode::Grid);
    settle(1500);

    const auto ref_of = [&](size_t file, uint32_t copy = 0) {
        for (const PhotoRef& r : w->catalog()->photos())
            if (r.path == normal_path(files[file]) && r.copy == copy) return r;
        return PhotoRef{};
    };
    const auto index_of = [&](const PhotoRef& p) {
        const auto& s = w->source().photos;
        return size_t(std::find(s.begin(), s.end(), p) - s.begin());
    };
    const auto pick = [&](const std::vector<PhotoRef>& refs) {
        ThumbStrip* strip = w->mode() == Mode::Grid ? w->grid() : w->filmstrip();
        for (size_t i = 0; i < refs.size(); ++i) click_cell_of(strip, index_of(refs[i]), i ? Qt::ControlModifier : Qt::NoModifier);
        settle(400);
    };
    const auto open_photo = [&](const PhotoRef& p) {
        w->set_mode(Mode::Develop);
        const uint64_t g = w->generation();
        const size_t i = index_of(p);
        if (i >= w->source().photos.size()) return false;
        w->show_index(i);
        const bool ok = w->generation() == g || pump_until([&] { return w->adjustments().photo().has_value(); }, Clock::now() + std::chrono::seconds(90));
        settle(2500);   // the Load's render and its metering
        return ok;
    };
    const auto base = [&](const fs::path& folder, const wchar_t* tmpl, ImageFormat format = ImageFormat::Jpeg) {
        ExportSettings es;
        es.default_path = false;
        es.folder = folder;
        es.tmpl = tmpl;
        es.format = format;
        es.bits = format == ImageFormat::Tiff ? 16 : 8;
        es.open_after = false;
        return es;
    };
    const auto choice = [](const ExportSettings& es) {
        ExportChoice c;
        c.settings = es;
        return c;
    };
    const auto finished = [&](size_t runs) { return pump_until([&] { return results.size() >= runs && !w->exporting(); }, deadline); };
    // a run of `refs`, waited for; the result (a default one with total 0: it never ended)
    const auto run = [&](const std::vector<PhotoRef>& refs, const ExportSettings& es) {
        const size_t n = results.size();
        w->export_photos(refs, choice(es));
        return finished(n + 1) ? results.back() : BatchResult{};
    };
    const auto single_export = [&](const fs::path& p, const ExportSettings& es) {
        single.reset();
        w->export_file(p, es, Collision::Overwrite, w->settings());
        return pump_until([&] { return single.has_value(); }, deadline) && single->error.empty();
    };
    const auto preparing_over = [&] {   // the run itself goes (or has ended): in the background no longer modal, else [Run in Background] is on
        return pump_until([&] {
            if (!w->exporting()) return true;
            const ExportProgress* p = w->export_window();
            const auto* button = p->findChild<QPushButton*>(QStringLiteral("run_background"));
            return p->isVisible() && (p->windowModality() == Qt::NonModal || button->isEnabled());
        }, deadline);
    };
    const auto in_background = [](ExportSettings es) {   // "Export in background" on: the app stays usable
        es.background = true;
        return es;
    };

    // ---- never_opened_metered: given a film in the grid, exported by a run before anything opened them, then opened and exported one by one
    {
        // A photo with no record has film None (nothing to meter), so the two get their film the way an unopened photo can: Paste Settings in
        // the grid. Their records: automatic, not metered yet.
        const std::vector<PhotoRef> never{ref_of(4), ref_of(5)};
        const fs::path d = outdir / L"never";
        bool ok = open_photo(ref_of(3));
        w->copy_settings(false);
        w->set_mode(Mode::Grid);
        settle(800);
        pick({ref_of(3), never[0], never[1]});   // the source first, so it stays the open one (it is skipped): neither of the two is opened
        w->paste_settings();
        const auto unmetered = [&](const PhotoRef& p) {
            const std::optional<PhotoRecord> record = w->edits()->load(p);
            return record && !current_settings(*record).film.empty() && current_settings(*record).ae_ev == 0;
        };
        ok = ok && pump_until([&] { return unmetered(never[0]) && unmetered(never[1]); }, deadline);
        settle(1000);
        const BatchResult r = run(never, base(d, L"{name}_run", ImageFormat::Tiff));
        ok = ok && r.written == 2;
        for (const PhotoRef& p : never) {
            ok = ok && open_photo(p) && w->settings().ae_ev != 0;
            ok = ok && single_export(d / (p.path.stem().wstring() + L"_one.tif"), base(d, L"{name}", ImageFormat::Tiff));
            ok = ok && same_pixels(d / (p.path.stem().wstring() + L"_run.tif"), d / (p.path.stem().wstring() + L"_one.tif"));
        }
        check("never_opened_metered", ok);
    }

    // ---- one_open_photo_old_path: nothing but the open photo: the single export, no run
    {
        const fs::path d = outdir / L"old";
        open_photo(ref_of(0));
        pick({ref_of(0)});
        single.reset();
        const size_t n = results.size();
        w->drive_export_dialog = [&](ExportDialog& dlg) {
            dlg.set_settings(base(d, L"{name}"));
            dlg.accept();
        };
        w->choose_export();
        const bool ok = !w->exporting() && pump_until([&] { return single.has_value(); }, deadline) && results.size() == n && files_in(d).size() == 1;
        check("one_open_photo_old_path", ok);
    }

    // ---- selection_exports: four in the grid, two of a collection, two in the film strip (with two virtual copies in the list)
    {
        w->set_mode(Mode::Grid);
        for (const size_t f : {size_t(0), size_t(1)}) {
            pick({ref_of(f)});
            send_key(*w, Qt::CTRL | Qt::Key_Apostrophe);
            settle(500);
        }
        const auto through_dialog = [&](const fs::path& d, std::vector<PhotoRef> refs) {
            pick(refs);
            std::sort(refs.begin(), refs.end(), [&](const PhotoRef& x, const PhotoRef& y) { return index_of(x) < index_of(y); });
            const size_t n = results.size();
            w->drive_export_dialog = [&](ExportDialog& dlg) {
                dlg.set_settings(base(d, L"{seq}_{name}_{copy}"));
                dlg.accept();
            };
            w->choose_export();
            if (!finished(n + 1) || results.back().written != refs.size()) return false;
            const std::vector<fs::path> out = files_in(d);   // sorted by name: by {seq}
            if (out.size() != refs.size()) return false;
            for (size_t i = 0; i < refs.size(); ++i)
                if (out[i].filename().wstring().find(refs[i].path.stem().wstring()) == std::wstring::npos) return false;
            return true;
        };
        bool ok = through_dialog(outdir / L"sel-grid", {ref_of(2), ref_of(0, 1), ref_of(0), ref_of(1, 1)});
        pick({ref_of(2)});
        w->new_collection();
        uint64_t id = 0;
        for (const Collection& c : w->collections().list()) id = c.id;
        w->add_to_collection(id, {files[2], files[3], files[4]});
        w->show_collection(id);
        settle(800);
        ok = ok && through_dialog(outdir / L"sel-collection", {ref_of(2), ref_of(4)});
        w->show_catalog_photos();
        settle(800);
        open_photo(ref_of(2));
        ok = ok && through_dialog(outdir / L"sel-strip", {ref_of(2), ref_of(3)});
        check("selection_exports", ok);
    }

    // ---- unopened_same_as_single: crop, a mask, auto exposure; then from their records alone
    {
        const std::vector<PhotoRef> edited{ref_of(0), ref_of(1), ref_of(2)};
        const fs::path d = outdir / L"same";
        const ExportSettings es = base(d, L"{name}_run", ImageFormat::Tiff);
        bool ok = true;
        for (size_t i = 0; i < edited.size(); ++i) {
            ok = ok && open_photo(edited[i]);
            RenderSettings s = w->settings();
            if (i == 0) s.geometry.w = s.geometry.h = 0.7;
            if (i == 1) {
                MaskPart part;
                part.id = 1, part.kind = PartKind::linear, part.a = {0.5, 0.2}, part.b = {0.5, 0.8};
                Mask m;
                m.id = 1, m.exposure_ev = 1.5, m.parts = {part};
                s.masks = {m};
            }
            if (i == 2) s.edit.texture = 40;
            w->adjustments().set_settings(s);
            w->settings_changed(s, Change{"exposure"});
            settle(2500);
            ok = ok && single_export(d / (edited[i].path.stem().wstring() + L"_one.tif"), es);
        }
        open_photo(ref_of(3));
        w->edits()->flush();
        ok = ok && run(edited, es).written == 3;
        for (const PhotoRef& p : edited) ok = ok && same_pixels(d / (p.path.stem().wstring() + L"_run.tif"), d / (p.path.stem().wstring() + L"_one.tif"));
        check("unopened_same_as_single", ok);
    }

    const std::vector<PhotoRef> six{ref_of(0), ref_of(1), ref_of(2), ref_of(3), ref_of(4), ref_of(5)};

    // ---- ask_apply_all
    {
        const fs::path d = outdir / L"ask";
        const std::vector<PhotoRef> four(six.begin(), six.begin() + 4);
        ExportSettings es = base(d, L"{name}");
        bool ok = run(four, es).written == 4;
        es.collision = Collision::Ask;
        es.quality = 60;
        const auto bytes = [&] {
            std::vector<std::string> v;
            for (const fs::path& f : files_in(d)) v.push_back(slurp(f));
            return v;
        };
        const auto before = bytes();
        asked.clear();
        answer = [](size_t) { return CollisionAnswer{Collision::Overwrite, true}; };
        ok = ok && run(four, es).written == 4 && asked.size() == 1 && asked[0].first == 3 && files_in(d).size() == 4 && bytes() != before;
        asked.clear();
        answer = [](size_t) { return CollisionAnswer{Collision::Skip, false}; };
        const auto kept = bytes();
        ok = ok && run(four, es).skipped == 4 && asked.size() == 4 && asked[0].first == 3 && asked[3].first == 0 && bytes() == kept;
        asked.clear();
        answer = [](size_t remaining) {
            return CollisionAnswer{remaining == 2 ? Collision::NewName : remaining == 1 ? Collision::Overwrite : Collision::Skip, false};
        };
        // a different answer per box: each one lands on the photo its box named
        std::vector<fs::path> named;
        for (const PhotoRef& p : four) named.push_back(d / (p.path.stem().wstring() + L".jpg"));
        std::vector<std::string> was;
        for (const fs::path& f : named) was.push_back(slurp(f));
        es.quality = 40;   // an overwrite shows in the bytes
        const BatchResult r = run(four, es);
        ok = ok && r.skipped == 2 && r.written == 2 && files_in(d).size() == 5 && asked.size() == 4;
        for (size_t i = 0; ok && i < 4; ++i) ok = asked[i].second == named[i] && (slurp(named[i]) != was[i]) == (i == 2);
        ok = ok && fs::is_regular_file(d / (four[1].path.stem().wstring() + L"-2.jpg"));
        // [Cancel Export] at the second box: nothing is written, the app goes on
        asked.clear();
        const auto as_was = bytes();
        answer = [](size_t remaining) { return CollisionAnswer{Collision::Overwrite, false, remaining == 2}; };
        const BatchResult stopped = run(four, es);
        ok = ok && stopped.stop == BatchStop::Cancelled && stopped.not_done == 4 && stopped.written == 0 && asked.size() == 2 && bytes() == as_was;
        answer = [](size_t) { return CollisionAnswer{}; };
        check("ask_apply_all", ok);
    }

    // ---- plan 31 task 7: what a hand can do during an export - the slider dragged, a rating key, Ctrl+E, another photo clicked - and what of it arrived
    struct Arrived {
        bool slider, rating, ctrl_e, photo;
        bool none() const { return !slider && !rating && !ctrl_e && !photo; }
        bool all() const { return slider && rating && ctrl_e && photo; }
    };
    w->drive_export_dialog = [&](ExportDialog& dlg) {
        ++dialogs;
        dlg.reject();
    };
    const auto rating_of = [&](const PhotoRef& p) {
        w->edits()->flush();
        const std::optional<PhotoRecord> record = w->edits()->load(p);
        return record ? current_meta(*record).rating : 0;
    };
    // other_photo off: a queued single export is dropped with its photo (plan 6), so the one in the background keeps its photo
    const auto throw_input = [&](Qt::Key rating_key, bool other_photo = true) {   // the open photo is ref_of(3); nothing here runs the event loop
        SliderRow* row = w->adjustments().slider("exposure_ev");
        for (QWidget* up = row->parentWidget(); up; up = up->parentWidget())   // input by position: the row must be in view
            if (auto* area = qobject_cast<QScrollArea*>(up)) area->ensureWidgetVisible(row);
        QWindowSystemInterface::handleFocusWindowChanged<QWindowSystemInterface::SynchronousDelivery>(w->windowHandle());   // inside Qt only
        const double value = row->value();   // the row's own: the panel may hand a drag on only in the next turn of the loop
        const int rating = rating_of(ref_of(3)), was_dialogs = dialogs;
        const uint64_t generation = w->generation();
        const double t = row->track_t(row->value()), to = t < 0.5 ? t + 0.2 : t - 0.2;
        guard.reset();   // it drops spontaneous mouse events, which these are; no real one is delivered meanwhile (no event loop runs)
        ws_mouse(row, row->point_at(t), QEvent::MouseButtonPress);
        ws_mouse(row, row->point_at(to), QEvent::MouseMove);
        ws_mouse(row, row->point_at(to), QEvent::MouseButtonRelease);
        Arrived a{};
        a.slider = row->value() != value;
        ws_key(w.get(), rating_key);
        a.rating = rating_of(ref_of(3)) != rating;
        ws_key(w.get(), Qt::Key_E, Qt::ControlModifier);
        a.ctrl_e = dialogs != was_dialogs || w->status_is(Str::ErrorExportBusy);
        if (other_photo) {
            ThumbStrip* strip = w->filmstrip();
            const Box cell = strip->cell_rect(index_of(ref_of(1)));
            ws_click(strip, QPointF(cell.x + cell.w / 2.0, cell.y + cell.h / 2.0));
            a.photo = w->generation() != generation;
        }
        guard.emplace(w.get());
        return a;
    };

    // ---- single_blocks_input, single_in_background: one photo, no progress window; the box means the same
    {
        const fs::path d = outdir / L"one";
        const auto one = [&](const ExportSettings& es, Qt::Key key) {
            bool ok = open_photo(ref_of(3));
            pick({ref_of(3)});
            single.reset();
            w->drive_export_dialog = [&](ExportDialog& dlg) {
                dlg.set_settings(es);
                dlg.accept();
            };
            w->choose_export();
            w->drive_export_dialog = [&](ExportDialog& dlg) {
                ++dialogs;
                dlg.reject();
            };
            const Arrived a = throw_input(key, !es.background);
            ok = ok && pump_until([&] { return single.has_value(); }, deadline) && single->error.empty();
            settle(600);
            return std::pair{ok, a};
        };
        const auto off = one(base(d, L"{name}_off", ImageFormat::Tiff), Qt::Key_1);
        check("single_blocks_input", off.first && off.second.none());
        const auto on = one(in_background(base(d, L"{name}_on", ImageFormat::Tiff)), Qt::Key_2);
        check("single_in_background", on.first && on.second.slider && on.second.rating && on.second.ctrl_e);   // the same input, and it arrives
    }

    // ---- blocked_run, blocked_close_asks, switched_in_the_middle: the box off (the default)
    {
        const fs::path d = outdir / L"blocked", s = outdir / L"switched";
        bool ok = open_photo(ref_of(3));
        size_t n = results.size();
        w->export_photos(six, choice(base(d, L"{name}", ImageFormat::Tiff)));
        ok = ok && preparing_over() && w->exporting();
        ok = ok && w->export_window()->windowModality() == Qt::WindowModal && QApplication::activeModalWidget() == w->export_window();
        ok = ok && throw_input(Qt::Key_3).none() && w->exporting();
        w->canvas()->update();   // the window asks for its picture in the middle
        press_keep = true;
        const int was_boxes = boxes;
        QWindowSystemInterface::handleCloseEvent<QWindowSystemInterface::SynchronousDelivery>(w->export_window()->windowHandle());   // its X, Alt+F4
        const bool asked_first = pump_until([&] { return boxes == was_boxes + 1; }, deadline);
        press_keep = false;
        check("blocked_close_asks", asked_first && w->exporting() && !w->closed());
        const bool blocked_done = finished(n + 1);   // waited for whatever failed: the next run must find no export going
        ok = ok && blocked_done && results.back().written == 6 && results.back().stop == BatchStop::Finished;
        check("blocked_run", ok && QApplication::activeModalWidget() == nullptr && !w->export_window()->isVisible());   // closed by itself

        ok = open_photo(ref_of(3));
        n = results.size();
        w->export_photos(six, choice(base(s, L"{name}", ImageFormat::Tiff)));
        ok = ok && preparing_over() && w->exporting();
        ExportProgress* progress = w->export_window();
        auto* button = progress->findChild<QPushButton*>(QStringLiteral("run_background"));
        const QRect geometry = progress->geometry();
        HideCount seen;
        progress->installEventFilter(&seen);
        ws_click(button, QPointF(button->width() / 2.0, button->height() / 2.0));
        ok = ok && !button->isVisible() && progress->windowModality() == Qt::NonModal && QApplication::activeModalWidget() == nullptr;
        ok = ok && progress->isVisible() && progress->geometry() == geometry && seen.hides == 0;
        progress->removeEventFilter(&seen);
        ok = ok && throw_input(Qt::Key_3).all() && w->exporting();
        const bool switched_done = finished(n + 1);
        ok = ok && switched_done && results.back().written == 6;
        for (const fs::path& f : files) ok = ok && same_pixels(s / (f.stem().wstring() + L".tif"), d / (f.stem().wstring() + L".tif"));
        check("switched_in_the_middle", ok);    }

    // ---- edit_while_running, single_refused_while_running ("Export in background" on)
    {
        const fs::path d = outdir / L"edit", ref_dir = outdir / L"edit-ref";
        bool ok = open_photo(ref_of(3)) && single_export(ref_dir / L"at-press.tif", base(ref_dir, L"x", ImageFormat::Tiff));
        pick({ref_of(3)});   // the rating key goes to the selected photo
        const size_t n = results.size();
        w->export_photos(six, choice(in_background(base(d, L"{name}", ImageFormat::Tiff))));
        ok = ok && w->exporting() && preparing_over();
        const size_t steps = w->history().steps();
        SliderRow* row = w->adjustments().slider("exposure_ev");   // the open photo is one of the run's: its slider dragged, then rated
        // the pointer moves over the panel, no button down: the run stands still but for the photo it was at (without that, about six in this time)
        for (int i = 0; ok && row && i < 30; ++i) {
            const QPointF at(1 + i % 5, 2);
            QMouseEvent move(QEvent::MouseMove, at, row->mapToGlobal(at), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
            QCoreApplication::sendEvent(row, &move);
            settle(100);
        }
        check("pointer_holds_the_run", ok && w->exporting() && files_in(d).size() <= 1);
        std::vector<QEvent::Type> types;
        ok = ok && row && row->isVisible() && drive(slider_script(row, *find_control("exposure_ev"), types), deadline);
        send_key(*w, Qt::Key_4);
        settle(600);
        ok = ok && w->history().steps() > steps;
        w->edits()->flush();
        const std::optional<PhotoRecord> rated = w->edits()->load(ref_of(3));
        ok = ok && rated && current_meta(*rated).rating == 4;
        const bool running = w->exporting();
        w->export_file(outdir / L"refused.jpg", base(outdir, L"x"), Collision::Overwrite, w->settings());
        check("single_refused_while_running", running && w->status_is(Str::ErrorExportBusy) && !fs::exists(outdir / L"refused.jpg"));
        ok = ok && open_photo(ref_of(1));
        const bool edit_done = finished(n + 1);   // waited for whatever failed: the next row must find no run
        ok = ok && edit_done && results.back().written == 6 && same_pixels(d / (files[3].stem().wstring() + L".tif"), ref_dir / L"at-press.tif");
        check("edit_while_running", ok);
    }

    // ---- cancel_mid_run, no_leftovers
    {
        const fs::path d = outdir / L"cancel";
        const size_t n = results.size();
        w->export_photos(six, choice(base(d, L"{name}", ImageFormat::Tiff)));
        bool ok = pump_until([&] { return !files_in(d).empty(); }, deadline) && w->exporting() && w->export_window()->windowModality() == Qt::WindowModal;
        auto* cancel = w->export_window()->findChild<QPushButton*>(QStringLiteral("run_cancel"));
        ws_click(cancel, QPointF(cancel->width() / 2.0, cancel->height() / 2.0));   // the blocking window hears its Cancel
        ok = ok && finished(n + 1);
        const BatchResult r = ok ? results.back() : BatchResult{};
        check("cancel_mid_run", ok && r.stop == BatchStop::Cancelled && r.total == 6 && r.written + r.skipped + r.failed.size() + r.not_done == 6 && r.not_done > 0);
        check("no_leftovers", all_whole(d));
    }

    // ---- records_untouched: an AE run over opened and unopened photos writes nothing into the catalog
    {
        settle(2000);
        w->edits()->flush();
        const auto state = [&] {
            const fs::path lib = w->catalog()->library_dir();
            return std::tuple{file_hashes(w->catalog()->edits_dir()), slurp(lib / L"steps.json"), slurp(lib / L"metadata.json"), file_hashes(photos)};
        };
        const auto before = state();
        const bool ran = run(six, base(outdir / L"records", L"{name}")).written == 6;
        settle(2000);
        w->edits()->flush();
        check("records_untouched", ran && state() == before && config_stamp() == stamp_before);
    }

    // ---- reveal_once
    {
        revealed.clear();
        const fs::path d = outdir / L"reveal";
        ExportSettings es = base(d, L"{name}");
        es.open_after = true;
        const BatchResult r = run({ref_of(0), ref_of(1)}, es);
        check("reveal_once", r.written == 2 && revealed.size() == 1 && revealed[0] == r.first && r.first.parent_path() == d);
    }

    // ---- overwrite_keeps_added_folder, catalog_switch_keeps_originals: files that become library photos during an Overwrite run are not replaced
    const auto make_targets = [&](const fs::path& d, std::vector<PhotoRef> refs) {   // small JPEGs under the run's own names
        std::vector<fs::path> targets;
        fs::create_directories(d);
        for (const PhotoRef& p : refs) {
            targets.push_back(d / (p.path.stem().wstring() + L".jpg"));
            fs::copy_file(outdir / L"reveal" / (files[0].stem().wstring() + L".jpg"), targets.back(), fs::copy_options::overwrite_existing);
        }
        return targets;
    };
    const auto untouched = [](const std::vector<fs::path>& targets, const std::string& was) {
        return std::all_of(targets.begin(), targets.end(), [&](const fs::path& f) { return slurp(f) == was; });
    };
    const auto refused = [](const BatchResult& r, size_t n) {   // n photos, each because its target is a library photo
        return r.failed.size() == n && std::all_of(r.failed.begin(), r.failed.end(), [](const BatchFailure& f) { return f.why == tr(Str::ErrorExportIsPhoto); });
    };
    {   // the last photo's target is on the disk; it comes into the library after the first file is written: refused by the writer
        const fs::path d = outdir / L"added";
        const std::vector<fs::path> targets = make_targets(d, {six.back()});
        const std::string was = slurp(targets[0]);
        ExportSettings es = in_background(base(d, L"{name}"));
        es.collision = Collision::Overwrite;
        const size_t n = results.size();
        w->export_photos(six, choice(es));
        bool ok = pump_until([&] { return files_in(d).size() >= 2; }, deadline) && w->exporting();
        w->import_files(targets);
        ok = ok && finished(n + 1) && results.back().written == 5 && refused(results.back(), 1) && untouched(targets, was) && files_in(d).size() == 6;
        check("overwrite_keeps_added_folder", ok);
    }
    {   // the same while the library worker still moves the records of ten changed files that come with it (held: every record is locked): the run ends first
        const fs::path d = outdir / L"coming", rest = outdir / L"coming-rest";
        const std::vector<fs::path> targets = make_targets(d, {six.back()});
        const std::string was = slurp(targets[0]);
        std::vector<fs::path> coming;
        fs::create_directories(rest);
        for (int i = 0; i < 10; ++i) {
            coming.push_back(rest / std::format(L"c{}.jpg", i));
            fs::copy_file(targets[0], coming.back());
        }
        w->import_files(coming);
        settle(500);
        std::vector<std::unique_ptr<QLockFile>> locks;
        bool ok = true;
        for (const fs::path& f : coming) {
            PhotoRecord r;
            r.photo = photo_ref(f);
            r.start_meta.rating = 3;
            locks.push_back(std::make_unique<QLockFile>(QString::fromStdWString((w->catalog()->edits_dir() / (photo_key(r.photo) + ".json.lock")).wstring())));
            w->edits()->save(std::move(r));
            std::error_code ec;
            ok = ok && pump_until([&] { fs::last_write_time(f, fs::last_write_time(f) + std::chrono::hours(2), ec); return !ec; }, deadline);
        }
        w->show_catalog_photos();
        settle(800);
        w->edits()->flush();
        for (auto& lock : locks) ok = lock->tryLock(0) && ok;
        ExportSettings es = in_background(base(d, L"{name}"));
        es.collision = Collision::Overwrite;
        const size_t n = results.size();
        w->export_photos(six, choice(es));
        ok = ok && pump_until([&] { return files_in(d).size() >= 2; }, deadline) && w->exporting();
        coming.push_back(targets[0]);
        w->import_files(coming);
        ok = ok && finished(n + 1);
        const bool held = w->library_busy();   // else this row is the one above
        locks.clear();
        ok = pump_until([&] { return !w->library_busy() && !w->reject_while_busy(false); }, deadline) && ok;
        print_line(std::format("selftest-export-batch:   coming: held {}, written {}, failed {}, untouched {}", held, results.back().written, results.back().failed.size(), untouched(targets, was)), o.report);
        check("overwrite_keeps_coming_photo", ok && held && results.back().written == 5 && refused(results.back(), 1) && untouched(targets, was));
        w->show_catalog_photos();
        settle(800);
    }
    {
        w->show_catalog_photos();
        settle(800);
        const fs::path d = outdir / L"switch";
        const std::vector<fs::path> targets = make_targets(d, {six[4], six[5]});
        const std::string was = slurp(targets[0]);
        w->import_files(targets);   // the old catalog's photos
        w->show_catalog_photos();
        settle(800);
        ExportSettings es = in_background(base(d, L"{name}"));
        es.collision = Collision::Overwrite;
        size_t n = results.size();
        w->export_photos(six, choice(es));
        bool ok = preparing_over() && w->exporting() && w->open_catalog(b, false) && w->exporting();
        ok = ok && finished(n + 1) && results.back().written == 4 && refused(results.back(), 2) && untouched(targets, was) && files_in(d).size() == 6;
        const std::vector<PhotoRef> three{six[0], six[1], six[2]};
        ok = ok && w->open_catalog(a, false);
        settle(800);
        n = results.size();
        w->export_photos(three, choice(in_background(base(outdir / L"switch-prep", L"{name}"))));
        ok = ok && w->open_catalog(b, false) && !w->exporting() && results.size() == n + 1 && results.back().stop == BatchStop::Cancelled && results.back().not_done == 3;
        ok = ok && w->open_catalog(a, false);
        settle(800);
        check("catalog_switch_keeps_originals", ok);
    }

    // ---- missing_and_broken: a record that cannot be read (the open photo's), a file gone, a file changed, a file that does not decode
    {
        w->show_catalog_photos();
        settle(800);
        const fs::path d = outdir / L"broken";
        const std::vector<PhotoRef> five{ref_of(0), ref_of(3), ref_of(4), ref_of(5), ref_of(1)};
        w->edits()->flush();
        open_photo(ref_of(2));
        const fs::path record = w->catalog()->edits_dir() / (photo_key(five[0]) + ".json");
        std::ofstream(record, std::ios::binary) << "{";
        bool ok = open_photo(five[0]);   // its record cannot be read: the window keeps that
        fs::remove(files[3]);
        std::ofstream(files[4], std::ios::binary) << "not a photo";
        {   // the same size and time, so only the decode can tell
            const auto size = fs::file_size(files[5]);
            const auto time = fs::last_write_time(files[5]);
            {
                std::ofstream f(files[5], std::ios::binary | std::ios::trunc);
                f << std::string(size_t(size), '\0');
                ok = ok && f.good();
            }
            fs::last_write_time(files[5], time);
            ok = ok && photo_ref(files[5]).mtime_ms == five[3].mtime_ms && photo_ref(files[5]).size == five[3].size;
        }
        const BatchResult r = run(five, base(d, L"{name}"));
        ok = ok && r.written == 1 && r.failed.size() == 4 && r.total == 5 && files_in(d).size() == 1 && slurp(record) == "{";
        ok = ok && w->export_window()->isVisible();   // failures: the window stays with the list
        ok = ok && r.failed[0].why.starts_with(tr(Str::ExportRecordUnreadable)) && r.failed[1].why == tr(Str::ExportFileNotFound) &&
             r.failed[2].why == tr(Str::ExportFileChanged) && !r.failed[3].why.empty() && r.failed[3].why != tr(Str::ExportFileChanged) &&
             r.failed[3].why != tr(Str::ExportFileNotFound);
        for (const BatchFailure& f : r.failed) print_line("selftest-export-batch:   failed " + u8(f.photo.path.filename()) + ": " + narrow(f.why), o.report);
        check("missing_and_broken", ok);
    }

    // ---- close_while_running (last: the window goes)
    {
        const fs::path d = outdir / L"close";
        const std::vector<PhotoRef> three{ref_of(1), ref_of(2), ref_of(1, 1)};
        // the run ends under the quit box, then Keep Exporting: the app stays, the run's window has closed by itself
        w->export_photos({ref_of(1)}, choice(base(outdir / L"under-box", L"{name}")));
        bool ok = preparing_over() && w->exporting();
        press_keep = end_under_box = true;
        w->close();
        end_under_box = false;
        ok = ok && !w->closed() && !w->exporting() && w->isVisible() && !w->export_window()->isVisible();
        check("keep_after_run_ended", ok);
        w->export_photos(three, choice(base(d, L"{name}", ImageFormat::Tiff)));
        ok = preparing_over() && w->exporting();
        w->close();
        ok = ok && !w->closed() && w->exporting() && w->isVisible();
        press_keep = false, press_stop = true;
        w->close();
        ok = ok && pump_until([&] { return w->closed(); }, Clock::now() + std::chrono::seconds(120)) && !w->exporting();
        check("close_while_running", ok && all_whole(d));
    }

    // ---- no_gpu_thread (final review I3; a window of its own): the GPU thread has ended, as after a start without a usable GPU: one photo exported is
    // refused at once, and the app does not wait for a file that never comes
    {
        fs::copy_file(cc0 / kSamples[3], files[3]);   // missing_and_broken deleted it: as it was
        fs::last_write_time(files[3], std::chrono::floor<std::chrono::seconds>(fs::last_write_time(files[3])));
        guard.reset();
        w.reset();
        w = std::make_unique<MainWindow>(/*activate=*/false);
        w->config_path = app_json;
        w->show_box = [](QMessageBox&) {};
        start_on_film(*w);
        bool ok = w->start_rendering(o.validate);
        w->show();
        cover_work_area(*w);
        guard.emplace(w.get());
        ok = ok && pump_until([&] { return w->renderer()->ready(); }, deadline);
        ok = ok && w->open_catalog(a, false);
        w->show_catalog_photos();
        ok = ok && open_photo(ref_of(3));
        pick({ref_of(3)});
        w->renderer()->stop();
        ok = ok && pump_until([&] { return w->renderer()->finished(); }, deadline);
        w->drive_export_dialog = [&](ExportDialog& dlg) {
            dlg.set_settings(base(outdir / L"no-gpu", L"{name}"));
            dlg.accept();
        };
        w->choose_export();
        const bool refused = w->status_is(Str::ErrorExportNotLoaded);
        w->drive_export_dialog = [&](ExportDialog& dlg) {
            ++dialogs;
            dlg.reject();
        };
        const Arrived arrived = throw_input(Qt::Key_5, false);
        print_line(std::format("selftest-export-batch:   opened and ended {}, refused {}, slider {} rating {} ctrl_e {}", ok, refused, arrived.slider, arrived.rating, arrived.ctrl_e), o.report);
        check("no_gpu_thread", ok && refused && arrived.slider && arrived.rating && arrived.ctrl_e && files_in(outdir / L"no-gpu").empty());
        w->close();
        pump_until([&] { return w->closed(); }, Clock::now() + std::chrono::seconds(60));
    }

    w.reset();
    tidy();
    print_line(std::string("selftest-export-batch: ") + (all ? "PASS" : "FAIL"), o.report);
    return all ? 0 : 1;
}

}  // namespace otaru::app
