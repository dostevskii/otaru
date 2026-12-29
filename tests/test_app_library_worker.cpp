// app_library_worker: the library worker thread (plan 14b task 4, P14b-R7). A real EditStore and LibraryJournal under the build
// tree, PhotoRef only (no photo files, no window). inline_vs_worker: the same random operations, once inline and once through
// LibraryWorker, give the same records after every operation; threshold, busy, done_on_ctx, close_waits, open_photo_first,
// crash_stop and speed are the others.
#include <QCoreApplication>
#include <QEventLoop>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QThread>
#include <QTimer>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "app/copy_settings.hpp"
#include "app/data_guard.hpp"
#include "app/edits.hpp"
#include "app/history.hpp"
#include "app/library.hpp"
#include "app/library_steps.hpp"
#include "app/library_worker.hpp"
#include "tests/check.hpp"

using namespace otaru;
using namespace otaru::app;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace {

PhotoRef photo(size_t i) {
    return {fs::path(L"C:\\otaru-worker-test\\folder") / (L"Photo_" + std::to_wstring(i) + L".ARW"), 24'000'000 + i,
            1'700'000'000'000 + int64_t(i)};
}
std::vector<PhotoRef> photos(size_t n) {
    std::vector<PhotoRef> v;
    for (size_t i = 0; i < n; ++i) v.push_back(photo(i));
    return v;
}

RenderSettings fresh(const PhotoRef& p) {
    RenderSettings s;
    s.grain_seed = grain_seed_of(p);
    return s;
}

RenderSettings edited(RenderSettings s, int field, int v) {   // one ordinary edit of one field (plan 14's test)
    switch (field) {
        case 0: s.exposure_ev = (v - 2) * 0.25, s.auto_exposure = false, s.ae_ev = 0; break;   // plan 25c (P25c-R4): the slider sets it by hand
        case 1: s.film_exposure_ev = (v - 2) * 0.5; break;
        case 2: s.print_exposure = 0.8 + 0.1 * v; break;
        case 3: s.y_filter_shift = v - 2; break;
        case 4: s.grain_rms_scale = 0.5 + 0.25 * v; break;
        case 5: s.halation_amount = 0.5 + 0.25 * v; break;
        default: s.boost_ev = 0.25 * v; break;
    }
    return s;
}

constexpr CopyMask kAll = (CopyMask(1) << kCopyGroups) - 1;

bool same_record(const PhotoRecord& a, const PhotoRecord& b) {   // all but rev
    if (!(a.photo == b.photo && a.start == b.start && a.steps.size() == b.steps.size() && a.position == b.position &&
          a.folded == b.folded))
        return false;
    for (size_t i = 0; i < a.steps.size(); ++i)
        if (a.steps[i].control != b.steps[i].control || !(a.steps[i].settings == b.steps[i].settings) ||
            a.steps[i].nudge != b.steps[i].nudge || a.steps[i].at != b.steps[i].at || a.steps[i].lib != b.steps[i].lib)
            return false;
    return true;
}

LibraryGroup with_photos(const LibraryJournal& j, const LibraryGroup* g) {
    LibraryGroup out = *g;
    if (auto p = j.photos_of(g->id)) out.photos = std::move(*p);
    return out;
}

// Runs the event loop until `flag` is set (or 60 s)
bool spin(const std::atomic<bool>& flag) {
    const auto end = Clock::now() + 60s;
    while (!flag && Clock::now() < end) QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    return flag;
}

// ---------------------------------------------------------------------------------------------------------------------
// inline_vs_worker: one side = a store, a journal and how a group op is run (inline: now; worker: submitted, waited for)

struct Side {
    EditStore store;
    LibraryJournal journal{fs::path{}};
    RecordAccess acc = access_of(store);
    LibraryWorker* worker;   // null: inline
    long long ms = 0;
    QObject ctx;

    Side(const fs::path& dir, LibraryWorker* w) : store(dir), worker(w) {}
    Clock::time_point now() { return Clock::time_point{} + 1000s + std::chrono::seconds(++ms); }

    GroupResult run(LibraryOp op, size_t total) {
        if (!worker) return op(acc);
        std::atomic<bool> got{false};
        GroupResult out;
        worker->submit(std::move(op), acc, total, [&](GroupResult r) { out = std::move(r); got = true; }, &ctx);
        CHECK(spin(got));
        CHECK(!worker->busy());
        return out;
    }
    void own(const PhotoRef& p, int field, int v) {
        History h(fresh(p));
        uint64_t rev = 0;
        if (auto r = acc.load(p)) {
            rev = r->rev;
            h.restore(r->start, std::move(r->steps), r->position, r->folded);
        }
        if (h.commit(edited(h.current(), field, v), "own", now())) acc.save(record_of(h, p, rev));
    }
    void paste(const std::vector<PhotoRef>& refs, const std::vector<size_t>& subset, size_t src, CopyMask mask) {
        RenderSettings source = fresh(refs[src]);
        if (auto r = acc.load(refs[src])) {
            History h(fresh(refs[src]));
            h.restore(r->start, std::move(r->steps), r->position, r->folded);
            source = h.current();
        }
        std::vector<PhotoRef> targets;
        for (size_t i : subset)
            if (i != src) targets.push_back(refs[i]);
        const uint64_t id = journal.reserve_id();
        const Clock::time_point t = now();
        const GroupResult r = run([=](RecordAccess& a) { return apply_paste(a, targets, source, mask, id, fresh, t); }, targets.size());
        if (r.changed > 0) CHECK(journal.add(id, "paste", r.photos) == id);
    }
    void grid(bool undo) {
        const LibraryGroup* g = undo ? journal.to_undo() : journal.to_redo();
        if (!g) return;
        const LibraryGroup group = with_photos(journal, g);
        run([=](RecordAccess& a) { return undo ? undo_group(a, group) : redo_group(a, group); }, group.photos.size());
        journal.moved(undo ? -1 : 1);
    }
};

bool sides_equal(Side& a, Side& b, const std::vector<PhotoRef>& refs, std::string& why) {
    for (size_t i = 0; i < refs.size(); ++i) {
        const auto x = a.store.load(refs[i]), y = b.store.load(refs[i]);
        if (bool(x) != bool(y) || (x && !same_record(*x, *y))) {
            why = "photo " + std::to_string(i) + ": the records differ";
            return false;
        }
    }
    if (a.journal.size() != b.journal.size() || a.journal.position() != b.journal.position()) {
        why = "the journals differ";
        return false;
    }
    return true;
}

void test_inline_vs_worker(const fs::path& dir) {
    constexpr size_t kPhotos = 12;
    constexpr int kRuns = 40, kOps = 50;   // 2,000 operations
    const std::vector<PhotoRef> refs = photos(kPhotos);
    LibraryWorker worker;
    size_t pastes = 0, walks = 0;
    for (int seed = 0; seed < kRuns; ++seed) {
        Side inl(dir / (L"inline_" + std::to_wstring(seed)), nullptr), wrk(dir / (L"worker_" + std::to_wstring(seed)), &worker);
        std::mt19937_64 rng(uint64_t(seed) * 7919 + 17);
        const auto below = [&](uint64_t k) { return size_t(rng() % k); };
        for (int op = 0; op < kOps; ++op) {
            const size_t r = below(100), i = below(kPhotos);
            const int field = int(below(7)), v = int(below(5));
            std::vector<size_t> subset;
            for (size_t k = 0; k < kPhotos; ++k)
                if (rng() % 2) subset.push_back(k);
            const CopyMask mask = CopyMask(1 + below(kAll));
            for (Side* s : {&inl, &wrk}) {
                if (r < 35) s->own(refs[i], field, v);
                else if (r < 70) s->paste(refs, subset, i, mask);
                else if (r < 85) s->grid(true);
                else s->grid(false);
            }
            pastes += r >= 35 && r < 70;
            walks += r >= 70;
            std::string why;
            if (!sides_equal(inl, wrk, refs, why)) {
                std::fprintf(stderr, "inline_vs_worker: seed %d op %d: %s\n", seed, op, why.c_str());
                ++check_failures();
                return;
            }
        }
        inl.store.flush();
        wrk.store.flush();
    }
    std::printf("inline_vs_worker: %d runs x %d ops (%zu pastes, %zu group walks): inline and worker equal after every op\n", kRuns, kOps,
                pastes, walks);
}

// ---------------------------------------------------------------------------------------------------------------------

LibraryRun paste_run(const std::vector<PhotoRef>& targets, uint64_t id, std::function<void(const PhotoRef&)> on_run = {}) {
    LibraryRun run;
    run.targets = targets;
    RenderSettings source = fresh(photo(1'000'000));
    source.exposure_ev = 1;   // automatic with an exposure (P25c-R2 broken) on purpose: paste_settings writes it set by hand at 1, so every record reads back (close_waits)
    run.make = [=](const std::vector<PhotoRef>& part) {
        return LibraryOp([=](RecordAccess& a) {
            for (const PhotoRef& p : part)
                if (on_run) on_run(p);
            return apply_paste(a, part, source, CopyMask(1), id, fresh, Clock::now());
        });
    };
    return run;
}

RecordAccess memory_access() {
    auto records = std::make_shared<std::map<std::string, PhotoRecord>>();
    auto mu = std::make_shared<std::mutex>();
    return {[=](const PhotoRef& p) -> std::optional<PhotoRecord> {
                const std::lock_guard lk(*mu);
                const auto it = records->find(photo_key(p));
                if (it == records->end()) return std::nullopt;
                return it->second;
            },
            [=](PhotoRecord r) {
                const std::lock_guard lk(*mu);
                (*records)[photo_key(r.photo)] = std::move(r);
            }};
}

// paste_r2 (P25c-R2): a paste source breaking the invariant (a hand-edited preset, the old meaning) never gives a step breaking it, which version 21
// could not read back
void test_paste_r2() {
    std::printf("paste_r2\n");
    RecordAccess acc = memory_access();
    const PhotoRef p = photo(7);
    RenderSettings src = fresh(p);   // automatic with an exposure: set by hand at what it showed
    src.exposure_ev = 0.5, src.ae_ev = 0.3;
    apply_paste(acc, {p}, src, CopyMask(1), 1, fresh, Clock::now());
    std::optional<PhotoRecord> r = acc.load(p);
    CHECK(r && !r->steps.back().settings.auto_exposure && r->steps.back().settings.exposure_ev == 0.5 + 0.3 && r->steps.back().settings.ae_ev == 0);
    src.auto_exposure = false, src.exposure_ev = 0.7, src.ae_ev = 0.4;   // set by hand with a metered value: the value alone
    apply_paste(acc, {p}, src, CopyMask(1), 2, fresh, Clock::now());
    r = acc.load(p);
    CHECK(r && !r->steps.back().settings.auto_exposure && r->steps.back().settings.exposure_ev == 0.7 && r->steps.back().settings.ae_ev == 0);
    if (r) std::printf("  steps %zu: set by hand %.2f and %.2f, ae 0\n", r->steps.size(), r->steps[0].settings.exposure_ev, r->steps.back().settings.exposure_ev);
}

void test_threshold() {
    QObject ctx;   // before the worker: the worker ends first, its answers posted to ctx are still addressed to something
    LibraryWorker worker;
    CHECK(LibraryWorker::kInlineMax == 64);
    const std::thread::id ui = std::this_thread::get_id();
    for (const size_t n : {size_t(1), size_t(64), size_t(65), size_t(66)}) {
        std::atomic<int> ran_inline{0}, ran_other{0};
        LibraryRun run = paste_run(photos(n), 1, [&](const PhotoRef&) { (std::this_thread::get_id() == ui ? ran_inline : ran_other)++; });
        run.ui = run.other = memory_access();
        std::atomic<bool> done{false};
        GroupResult got;
        run_library_op(worker, std::move(run), [&](GroupResult r) { got = std::move(r), done = true; }, &ctx);
        if (n <= 64) {
            CHECK(done && !worker.busy());   // inline: done has been called, no event-loop turn
            CHECK(ran_inline == int(n) && ran_other == 0);
        } else {
            CHECK(worker.busy());   // its done has not run: it is posted to this thread's event loop
            CHECK(!done);
            CHECK(spin(done) && !worker.busy());
            CHECK(ran_other == int(n) && ran_inline == 0);
        }
        CHECK(got.changed == n);
    }
}

void test_busy() {
    QObject ctx;
    LibraryWorker worker;
    CHECK(!worker.busy() && !library_busy_guard(worker));
    std::promise<void> gate;
    std::shared_future<void> open = gate.get_future().share();
    std::atomic<size_t> reached{0};
    const std::vector<PhotoRef> refs = photos(100);
    const LibraryOp op = [&, open](RecordAccess& a) {
        GroupResult r;
        for (size_t i = 0; i < refs.size(); ++i) {
            a.load(refs[i]);   // the worker counts a photo when its record is read
            reached = i + 1;
            if (i == 49) open.wait();   // held half-way
            ++r.unchanged;
        }
        return r;
    };
    std::atomic<bool> done{false};
    size_t unchanged = 0;
    worker.submit(op, memory_access(), refs.size(), [&](GroupResult r) { unchanged = r.unchanged, done = true; }, &ctx);
    CHECK(worker.busy() && library_busy_guard(worker));
    const auto until = Clock::now() + 30s;
    while (reached < 50 && Clock::now() < until) std::this_thread::sleep_for(1ms);
    CHECK(reached == 50 && worker.busy());
    auto p = worker.progress();
    CHECK(p.second == 100 && p.first == 50);   // the progress moved to where the op is
    bool refused = false;   // a second op while busy is refused
    try {
        worker.submit(op, memory_access(), 1, [](GroupResult) {}, &ctx);
    } catch (const std::logic_error&) {
        refused = true;
    }
    CHECK(refused);
    gate.set_value();
    CHECK(spin(done));
    CHECK(unchanged == 100 && !worker.busy());
    p = worker.progress();
    CHECK(p.first == 100 && p.second == 100);
    // an op that throws is skipped as a whole, done still runs once; the worker is usable after
    std::atomic<bool> threw_done{false};
    size_t skipped = 0;
    worker.submit([](RecordAccess&) -> GroupResult { throw std::runtime_error("x"); }, memory_access(), 7,
                  [&](GroupResult r) { skipped = r.skipped, threw_done = true; }, &ctx);
    CHECK(spin(threw_done) && skipped == 7 && !worker.busy());
}

void test_done_on_ctx() {
    LibraryWorker worker;   // (each ctx below is waited for before it goes)
    // ctx on this thread
    {
        QObject ctx;
        std::atomic<int> calls{0};
        std::thread::id seen;
        std::atomic<bool> done{false};
        worker.submit([](RecordAccess&) { return GroupResult{}; }, memory_access(), 1,
                      [&](GroupResult) { seen = std::this_thread::get_id(), ++calls, done = true; }, &ctx);
        CHECK(spin(done));
        for (int k = 0; k < 10; ++k) QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        CHECK(calls == 1 && seen == std::this_thread::get_id());
    }
    // ctx on another thread with its own event loop: done runs there, not here and not on the worker
    {
        QThread other;
        other.start();
        QObject ctx;
        ctx.moveToThread(&other);
        std::atomic<int> calls{0};
        std::thread::id seen, worker_thread;
        std::atomic<bool> done{false};
        worker.submit([&](RecordAccess&) { worker_thread = std::this_thread::get_id(); return GroupResult{}; }, memory_access(), 1,
                      [&](GroupResult) { seen = std::this_thread::get_id(), ++calls, done = true; }, &ctx);
        const auto until = Clock::now() + 30s;
        while (!done && Clock::now() < until) std::this_thread::sleep_for(1ms);
        CHECK(done && calls == 1);
        std::thread::id other_id;
        QMetaObject::invokeMethod(&ctx, [&] { other_id = std::this_thread::get_id(); }, Qt::BlockingQueuedConnection);
        CHECK(seen == other_id && seen != std::this_thread::get_id() && seen != worker_thread);
        while (worker.busy() && Clock::now() < until) std::this_thread::sleep_for(1ms);
        other.quit();
        other.wait();
    }
}

void test_close_waits(const fs::path& dir) {
    const size_t n = 3708;
    const std::vector<PhotoRef> refs = photos(n);
    EditStore store(dir / L"close_waits");
    {
        QObject ctx;
        LibraryWorker worker;
        const uint64_t id = 1;
        LibraryRun run = paste_run(refs, id);
        run.ui = run.other = access_of(store);
        run_library_op(worker, std::move(run), [](GroupResult) {}, &ctx);
        CHECK(worker.busy());
    }   // ~LibraryWorker: waits for the op, no cancel
    store.flush();
    size_t with_step = 0;
    for (const PhotoRef& p : refs) {
        const auto r = store.load(p);
        if (r && r->position == 1 && r->steps.size() == 1 && r->steps[0].lib == 1 && !r->steps[0].settings.auto_exposure &&
            r->steps[0].settings.exposure_ev == 1)
            ++with_step;
    }
    CHECK(with_step == n);
}

void test_open_photo_first() {
    QObject ctx;
    LibraryWorker worker;
    const std::thread::id ui = std::this_thread::get_id();
    const std::vector<PhotoRef> refs = photos(100);
    std::atomic<int> ui_calls{0}, worker_calls{0}, wrong_thread{0};
    std::vector<PhotoRef> ui_saw;
    RecordAccess mem = memory_access();
    RecordAccess ui_access{[&](const PhotoRef& p) {
                               if (std::this_thread::get_id() != ui) ++wrong_thread;   // the open photo's access never leaves the UI thread
                               ++ui_calls;
                               ui_saw.push_back(p);
                               return mem.load(p);
                           },
                           [&](PhotoRecord r) {
                               if (std::this_thread::get_id() != ui) ++wrong_thread;
                               mem.save(std::move(r));
                           }};
    RecordAccess other_access{[&](const PhotoRef& p) {
                                  if (std::this_thread::get_id() == ui) ++wrong_thread;   // and the others' never runs on it
                                  ++worker_calls;
                                  return mem.load(p);
                              },
                              [&](PhotoRecord r) {
                                  if (std::this_thread::get_id() == ui) ++wrong_thread;
                                  mem.save(std::move(r));
                              }};
    LibraryRun run = paste_run(refs, 1);
    run.open = refs[37];
    run.ui = ui_access;
    run.other = other_access;
    std::atomic<bool> done{false};
    GroupResult got;
    run_library_op(worker, std::move(run), [&](GroupResult r) { got = std::move(r), done = true; }, &ctx);
    CHECK(ui_calls == 1 && ui_saw.size() == 1 && ui_saw[0] == refs[37]);   // the open photo went first, here, before run_library_op returned
    CHECK(spin(done));
    CHECK(wrong_thread == 0 && ui_calls == 1 && worker_calls == 99);
    CHECK(got.changed == 100 && got.photos.size() == 100 && got.photos[0] == refs[37]);   // the open photo first in the group
    // an open photo that is not a target: everything on the worker
    ui_calls = worker_calls = 0;
    mem = memory_access();   // no record yet: the second paste changes all 70
    LibraryRun other_run = paste_run(photos(70), 2);
    other_run.open = photo(500);
    other_run.ui = ui_access;
    other_run.other = other_access;
    done = false;
    run_library_op(worker, std::move(other_run), [&](GroupResult r) { got = std::move(r), done = true; }, &ctx);
    CHECK(spin(done));
    CHECK(ui_calls == 0 && worker_calls == 70 && wrong_thread == 0 && got.changed == 70);
}

void test_crash_stop(const fs::path& dir) {
    // an op that stops after 1,000 of 3,708 photos (the process killed): the 1,000 have the tagged step, no journal group
    const size_t n = 3708;
    const std::vector<PhotoRef> refs = photos(n);
    EditStore store(dir / L"crash_stop");
    LibraryJournal journal{fs::path{}};
    {
        QObject ctx;
        LibraryWorker worker;
        LibraryRun run = paste_run(std::vector<PhotoRef>(refs.begin(), refs.begin() + 1000), journal.reserve_id());
        run.ui = run.other = access_of(store);
        // 1,000 > 64: on the worker; its done (the journal write) never runs: the window is gone
        run_library_op(worker, std::move(run), [](GroupResult) {}, &ctx);
    }
    store.flush();
    size_t tagged = 0;
    for (size_t i = 0; i < n; ++i) {
        const auto r = store.load(refs[i]);
        if (i < 1000) {
            if (r && r->position == 1 && r->steps[0].lib == 1) ++tagged;
        } else {
            CHECK(!r);
        }
    }
    CHECK(tagged == 1000 && journal.size() == 0);
    // Develop-style undo on one of them: no journal group holds the step, so it is an ordinary single-photo undo
    auto r5 = store.load(refs[5]);
    CHECK(r5 && !journal.find(r5->steps[0].lib));
    History h(fresh(refs[5]));
    h.restore(r5->start, std::move(r5->steps), r5->position, r5->folded);
    h.undo();
    store.save(record_of(h, refs[5], r5->rev));
    store.flush();
    const auto after5 = store.load(refs[5]), after6 = store.load(refs[6]);
    CHECK(after5 && after5->position == 0 && after6 && after6->position == 1);
}

void test_speed(const fs::path& dir) {
    const size_t n = 3708;
    const std::vector<PhotoRef> refs = photos(n);
    EditStore store(dir / L"speed");
    QObject ctx;
    LibraryWorker worker;
    // a 1 ms ticking timer on this thread: the longest gap between its ticks while the worker runs is the longest block
    QTimer tick;
    tick.setInterval(1);
    tick.setTimerType(Qt::PreciseTimer);
    auto last = Clock::now();
    double max_gap = 0;
    bool running = false;
    QObject::connect(&tick, &QTimer::timeout, &tick, [&] {
        const auto now = Clock::now();
        if (running) max_gap = std::max(max_gap, std::chrono::duration<double, std::milli>(now - last).count());
        last = now;
    });
    tick.start();
    for (int k = 0; k < 20; ++k) QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    LibraryRun run = paste_run(refs, 1);
    run.ui = run.other = access_of(store);
    std::atomic<bool> done{false};
    GroupResult got;
    const auto t0 = Clock::now();
    last = t0;
    running = true;
    run_library_op(worker, std::move(run), [&](GroupResult r) { got = std::move(r), done = true; }, &ctx);
    CHECK(spin(done));
    running = false;
    const double wall = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
    tick.stop();
    std::printf("speed: %zu photos through the worker %.0f ms, the UI thread's longest block %.1f ms\n", n, wall, max_gap);
    CHECK(got.changed == n && max_gap <= 100.0);
    store.flush();
}

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    const QStringList args = QCoreApplication::arguments();
    if (args.size() < 2) {
        std::fprintf(stderr, "usage: test_app_library_worker <scratch folder under the build tree>\n");
        return 2;
    }
    const fs::path t = normal_path(fs::path(args[1].toStdWString())), root = build_root();
    CHECK(data_dir_refusal(t, root, {}).empty());   // ours to clean
    if (!data_dir_refusal(t, root, {}).empty()) return 1;
    std::error_code ec;
    fs::remove_all(t, ec);
    fs::create_directories(t);

    test_paste_r2();
    test_threshold();
    test_busy();
    test_done_on_ctx();
    test_open_photo_first();
    test_close_waits(t);
    test_crash_stop(t);
    test_speed(t);
    test_inline_vs_worker(t / L"inline_vs_worker");

    fs::remove_all(t, ec);
    return check_result();
}
