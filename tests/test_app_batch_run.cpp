// app_batch_run (plan 31 task 3, R10, R11, R13, R14): an export of many photos while it runs - every photo in one count, the memory limit, the
// names asked again before the write, cancel at every stage, a full disk, a GPU that never answers, threads that always end.
// The decode and the GPU are fakes with gates, so each moment is chosen, never slept for; the files are real ones in a QTemporaryDir. No window, no GPU.
// Argument: the CC0 RAW folder (decode_same_any_threads; without it that part says so).
#include <omp.h>

#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include <tlhelp32.h>
#else
#include <mach/mach.h>
#include <pthread/qos.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iostream>
#include <iterator>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

#include <QTemporaryDir>

#include "app/auto_exposure.hpp"
#include "app/batch_run.hpp"
#include "app/controls.hpp"
#include "app/export_write.hpp"
#include "app/import_copy.hpp"
#include "app/platform.hpp"
#include "app/reduce.hpp"
#include "app/strings.hpp"
#include "engine/paths.hpp"
#include "export/image_writer.hpp"
#include "tests/check.hpp"

using namespace otaru;
using namespace otaru::app;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

namespace {

fs::path g_dir;
std::unique_ptr<const Baked> g_baked;
constexpr auto kLong = 60s;   // no proof hangs on it: a wait that takes this long is a hang

fs::path fresh(const std::string& name) {
    static int n = 0;
    const fs::path d = g_dir / (name + std::to_string(n++));
    fs::create_directories(d);
    return d;
}
void put(const fs::path& p, const std::string& text) { std::ofstream(p, std::ios::binary) << text; }
std::string bytes(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
}
size_t files_in(const fs::path& d) { return size_t(std::distance(fs::directory_iterator(d), {})); }
bool leftovers(const fs::path& d) {
    return std::any_of(fs::directory_iterator(d), {}, [](const auto& e) { return e.path().filename().wstring().find(L".otaru-") != std::wstring::npos; });
}

// Closed: who passes waits, and is counted.
class Gate {
public:
    void close() { set(true); }
    void open() { set(false); }
    void pass() {
        std::unique_lock lk(mu_);
        ++arrived_;
        cv_.notify_all();
        cv_.wait(lk, [&] { return !closed_; });
    }
    bool wait_arrived(int n) {
        std::unique_lock lk(mu_);
        return cv_.wait_for(lk, kLong, [&] { return arrived_ >= n; });
    }

private:
    void set(bool closed) {
        const std::lock_guard lk(mu_);
        closed_ = closed;
        cv_.notify_all();
    }
    std::mutex mu_;
    std::condition_variable cv_;
    bool closed_ = false;
    int arrived_ = 0;
};

// The render thread's side: a queue, one thread, answers in the order posted. A photo's picture is one value: its number / 100.
class FakeGpu {
public:
    FakeGpu() : thread_([this] { loop(); }) {}
    ~FakeGpu() {
        {
            const std::lock_guard lk(mu_);
            end_ = true;
        }
        cv_.notify_all();
        thread_.join();
    }
    void post(Job&& j) {
        {
            const std::lock_guard lk(mu_);
            seen.push_back({j.settings, j.gamut, j.export_space, j.keep_grain, j.photo->image.width});
            ++posted_;
            if (!dead) jobs_.push_back(std::move(j));
            most_waiting = std::max(most_waiting, jobs_.size());
        }
        cv_.notify_all();
        // dead: the job goes with this call, as RenderThread::post after stop()
    }
    void drop() {
        std::deque<Job> gone;
        {
            const std::lock_guard lk(mu_);
            gone.swap(jobs_);
            ++drops_;
        }
        cv_.notify_all();
    }
    void answer_until(int n) {   // the n first jobs only
        {
            const std::lock_guard lk(mu_);
            until_ = n;
        }
        cv_.notify_all();
    }
    bool wait_posted(int n) { return wait([&] { return posted_ >= n; }); }
    bool wait_answered(int n) { return wait([&] { return answered_ >= n; }); }
    bool wait_dropped() { return wait([&] { return drops_ > 0; }); }
    int drops() {
        const std::lock_guard lk(mu_);
        return drops_;
    }

    struct Seen {
        RenderSettings settings;
        OutputGamut gamut;
        ExportSpace space;
        bool keep_grain;
        int width;
    };
    std::vector<Seen> seen;      // read after the run
    size_t most_waiting = 0;
    bool dead = false;           // set before the run
    int fails = -1;              // this photo's number: an error for an answer
    int w = 0, h = 0;            // the size of every answer; 0: the decode's
    Gate running;                // passed with the job taken

private:
    template <class P>
    bool wait(P p) {
        std::unique_lock lk(mu_);
        return cv_.wait_for(lk, kLong, p);
    }
    void loop() {
        std::unique_lock lk(mu_);
        for (;;) {
            cv_.wait(lk, [&] { return end_ || (!jobs_.empty() && answered_ < until_); });
            if (end_) return;
            {
                Job j = std::move(jobs_.front());
                jobs_.pop_front();
                lk.unlock();
                running.pass();
                const int number = int(j.settings.film_exposure_ev);
                ExportPixels px;
                if (number != fails) {
                    px.w = w ? w : j.photo->image.width, px.h = h ? h : j.photo->image.height;
                    const size_t n = size_t(px.w) * size_t(px.h) * 3;
                    px.rgb = std::make_unique<float[]>(n);
                    std::fill_n(px.rgb.get(), n, float(number) / 100);
                }
                j.photo.reset();
                j.batch_done(std::move(px), number == fails ? L"no GPU memory" : L"");
            }
            lk.lock();
            ++answered_;
            cv_.notify_all();
        }
    }
    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<Job> jobs_;
    int posted_ = 0, answered_ = 0, until_ = 1 << 30, drops_ = 0;
    bool end_ = false;
    std::thread thread_;
};

raw::LinearImage picture(int w = 12, int h = 8) {
    raw::LinearImage img;
    img.width = w, img.height = h;
    img.rgb.resize(size_t(w) * size_t(h) * 3);
    for (size_t i = 0; i < img.rgb.size(); ++i) img.rgb[i] = 0.01f + 0.3f * float(i) / float(img.rgb.size());
    return img;
}
raw::RawInfo size_of(int w, int h) {
    raw::RawInfo i;
    i.width = w, i.height = h;
    return i;
}

// Photo number i of a run (PhotoRef::size says it), to `path`
BatchItem item(int i, const fs::path& path, Collision decided = Collision::NewName) {
    BatchItem b;
    b.photo.path = L"C:\\photos\\p" + std::to_wstring(i) + L".arw";
    b.photo.size = uint64_t(i);
    b.settings = app_default_settings();
    b.settings.film_exposure_ev = i;
    b.path = path;
    b.decided = decided;
    return b;
}
std::vector<BatchItem> items_in(const fs::path& d, int n, Collision decided = Collision::NewName, const std::wstring& ext = L".tif") {
    std::vector<BatchItem> v;
    for (int i = 0; i < n; ++i) v.push_back(item(i, d / (L"p" + std::to_wstring(i) + ext), decided));
    return v;
}
ExportSettings tiff16() {
    ExportSettings es;
    es.format = ImageFormat::Tiff, es.bits = 16;
    return es;
}
bool holds(const fs::path& file, int number) {   // the file is photo `number`'s picture
    unsigned w = 0, h = 0;
    const std::vector<uint16_t> px = read_tiff16(file, w, h);
    return w == 12 && h == 8 && std::abs(int(px[0]) - int(std::lround(number / 100.0 * 65535))) <= 1;
}
bool adds_up(const BatchResult& r) { return r.written + r.skipped + r.failed.size() + r.not_done == r.total; }

// The runs here are on a made-up PC of 4 cores and memory enough, whatever the real one has
constexpr unsigned kCores = 4;
const int kDecoders = batch_decoders(kCores), kPhotos = kDecoders + 1 + batch_writers(ImageFormat::Tiff, kDecoders);
PcMemory with_room(uint64_t room) { return {uint64_t(16) << 30, room + (uint64_t(2) << 30), uint64_t(1) << 40}; }   // batch_memory_room gives `room`

struct Rig {
    FakeGpu gpu;   // outlives the run, as the render thread does
    Gate decoding;
    ExportSettings es = tiff16();
    ExportWatermark watermark;
    std::function<bool(const fs::path&)> is_original;
    BatchHooks hooks;
    std::atomic<int> decodes{0};
    std::atomic<uint64_t> free{uint64_t(1) << 40};
    std::atomic<uint64_t> room{uint64_t(1) << 40};   // of memory, for the run
    std::shared_ptr<int> alive = std::make_shared<int>(0);   // the hooks hold it: only `this` does once the run, its threads and its jobs are gone
    std::promise<void> ended;
    std::future<void> end = ended.get_future();
    std::unique_ptr<BatchRun> run;

    Rig() {
        hooks.decode = [this](const PhotoRef&) {
            ++decodes;
            decoding.pass();
            auto p = std::make_shared<LoadedPhoto>();
            p->image = picture();
            return p;
        };
        hooks.info = [](const PhotoRef&) { return size_of(12, 8); };
        hooks.post = [this](Job&& j) { gpu.post(std::move(j)); };
        hooks.drop = [this] { gpu.drop(); };
        hooks.free_space = [this](const fs::path&) { return free.load(); };
        hooks.cores = kCores;
        hooks.memory = [this] { return with_room(room); };
        hooks.on_done = [this, held = alive] { ended.set_value(); };
    }
    void start(std::vector<BatchItem> v) {
        run = std::make_unique<BatchRun>(std::move(v), es, watermark, nullptr, OutputGamut::Oklch, *g_baked, is_original, hooks);
        hooks = {};
    }
    // The result, and that the run leaves no thread and no job behind
    BatchResult finish(std::chrono::milliseconds limit = kLong) {
        CHECK(end.wait_for(limit) == std::future_status::ready);
        end.wait_for(kLong);
        const std::optional<BatchResult> r = run->result();
        CHECK(r && adds_up(*r));
        CHECK(gpu.drops() == 1);   // at every end, once: the run's pipeline goes
        gone();
        return r.value_or(BatchResult{});
    }
    void gone() {
        run.reset();
        CHECK(alive.use_count() == 1);
    }
};

void all_written() {
    const fs::path d = fresh("all");
    Rig r;
    r.es.space = ExportSpace::AdobeRGB;
    const int before = omp_get_max_threads();
    std::atomic<int> most_omp{0};
    r.hooks.decode = [&, decode = r.hooks.decode](const PhotoRef& p) {   // one_thread_decode
        int now = most_omp;
        while (now < omp_get_max_threads() && !most_omp.compare_exchange_weak(now, omp_get_max_threads())) {}
        return decode(p);
    };
    r.start(items_in(d, 20));
    const BatchResult got = r.finish();
    CHECK(got.stop == BatchStop::Finished && got.total == 20 && got.written == 20 && got.first == d / L"p0.tif" && got.ms > 0);
    CHECK(files_in(d) == 20 && !leftovers(d));
    for (int i = 0; i < 20; ++i) CHECK(holds(d / (L"p" + std::to_wstring(i) + L".tif"), i));
    CHECK(most_omp == 1 && omp_get_max_threads() == before);
    CHECK(r.gpu.seen.size() == 20);
    for (const auto& s : r.gpu.seen) CHECK(s.gamut == OutputGamut::Oklch && s.space == ExportSpace::AdobeRGB && s.keep_grain == r.es.keep_grain);
    Rig none;   // nothing to do is an end too
    none.start({});
    CHECK(none.finish().total == 0);
}

void workers_by_cores() {   // task 5: that many decode and write at one time, and the photos in flight are no more than they need
    for (const auto& [cores, format, decoders, writers] : {std::tuple{4u, ImageFormat::Png, 2, 2}, std::tuple{24u, ImageFormat::Tiff, 8, 2},
                                                          std::tuple{24u, ImageFormat::Png, 8, 8}}) {
        const fs::path d = fresh("cores");
        Rig r;
        r.es.format = format;
        r.hooks.cores = cores;
        Gate writing;
        std::mutex mu;
        int in = 0, most = 0;
        const auto count = [&](int by) {
            const std::lock_guard lk(mu);
            in += by;
            return most = std::max(most, in);
        };
        r.hooks.on_written = [&](const fs::path&) {
            count(1);
            writing.pass();
            count(-1);
        };
        writing.close();
        r.decoding.close();
        r.gpu.answer_until(0);
        r.start(items_in(d, 60));
        CHECK(r.decoding.wait_arrived(decoders) && r.decodes == decoders);
        r.decoding.open();
        const int photos = decoders + 1 + writers;
        CHECK(r.gpu.wait_posted(photos) && r.decodes == photos);
        r.gpu.answer_until(1 << 30);
        CHECK(writing.wait_arrived(writers) && count(0) == writers);
        writing.open();
        const BatchResult got = r.finish();
        CHECK(got.written == 60 && files_in(d) == 60 && most <= writers);
        CHECK(!leftovers(d));
    }
}

#ifdef _WIN32
bool lowest_priority() { return GetThreadPriority(GetCurrentThread()) == THREAD_PRIORITY_LOWEST; }
int threads_now() {   // of this process
    const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 e{};
    e.dwSize = sizeof e;
    int n = 0;
    for (BOOL ok = Thread32First(snap, &e); ok; ok = Thread32Next(snap, &e)) n += e.th32OwnerProcessID == GetCurrentProcessId();
    CloseHandle(snap);
    return n;
}
#else
bool lowest_priority() {   // what lowest_thread_priority sets; a QThread started low takes no QoS class and is below the default (31) instead
    int policy = 0;
    sched_param p{};
    pthread_getschedparam(pthread_self(), &policy, &p);
    return qos_class_self() == QOS_CLASS_UTILITY || p.sched_priority < 31;
}
int threads_now() {   // of this process
    thread_act_array_t list;
    mach_msg_type_number_t n = 0;
    if (task_threads(mach_task_self(), &list, &n) != KERN_SUCCESS) return 0;
    for (mach_msg_type_number_t i = 0; i < n; ++i) mach_port_deallocate(mach_task_self(), list[i]);
    vm_deallocate(mach_task_self(), reinterpret_cast<vm_address_t>(list), n * sizeof *list);
    return int(n);
}
#endif
void xtrans_threads() {   // I1: more threads for an X-Trans decode alone, all of the lowest priority, no one else's setting changed, none left behind
    CHECK(batch_decode_threads(false, 24) == 1 && batch_decode_threads(true, 24) == 6 && batch_decode_threads(true, 64) == 8);
    CHECK(batch_decode_threads(true, 2) == 1 && batch_decode_threads(true, 0) == 1);
    const int before = omp_get_max_threads(), want = batch_decode_threads(true, std::thread::hardware_concurrency());
    int base = 0;
    for (int run = 0; run < 20; ++run) {
        Rig r;
        r.hooks.cores = 0;
        r.hooks.info = [](const PhotoRef& p) {
            raw::RawInfo i = size_of(12, 8);
            i.xtrans = p.size % 3 != 0;
            return i;
        };
        std::atomic<int> wrong{0};
        r.hooks.decode = [&, decode = r.hooks.decode](const PhotoRef& p) {
            const int n = p.size % 3 ? want : 1;
            std::atomic<int> low{0};
            for (int region = 0; region < 3; ++region)   // LibRaw has several in a decode
#pragma omp parallel
                low += lowest_priority();
            wrong += low != 3 * n || omp_get_max_threads() != n;
            return decode(p);
        };
        r.start(items_in(fresh("xtrans"), 9));
        CHECK(r.finish().written == 9 && wrong == 0);
        if (!run) base = threads_now();
    }
    CHECK(omp_get_max_threads() == before);
    int other = 0;
    std::thread([&] { other = omp_get_max_threads(); }).join();
    CHECK(other == before);
    const auto end = std::chrono::steady_clock::now() + kLong;   // the workers go after their decoder; Windows' own pool may add a few
    while (threads_now() > base + 4 && std::chrono::steady_clock::now() < end) std::this_thread::yield();
    CHECK(threads_now() <= base + 4);
}

void failed_go_on() {   // and skip_costs_nothing, counts_add_up
    const fs::path d = fresh("failed");
    put(d / L"file", "in the way");
    put(d / L"p8.tif", "old");
    Rig r;
    r.hooks.decode = [&, decode = r.hooks.decode](const PhotoRef& p) {
        if (p.size == 1) throw std::runtime_error("bad file");
        return decode(p);
    };
    r.hooks.info = [](const PhotoRef& p) {
        if (p.size == 2) throw raw::RawError("no header");
        return size_of(12, 8);
    };
    r.gpu.fails = 4;
    std::vector<BatchItem> v = items_in(d, 12);
    v[5].path = d / L"file" / L"p5.tif";   // its folder cannot be made
    v[7].failed = L"prepared";
    v[8].decided = Collision::Skip;
    r.start(std::move(v));
    const BatchResult got = r.finish();
    CHECK(got.stop == BatchStop::Finished && got.written == 6 && got.skipped == 1 && got.not_done == 0 && got.failed.size() == 5);
    const std::vector<uint64_t> order{1, 2, 4, 5, 7};
    for (size_t i = 0; i < std::min(order.size(), got.failed.size()); ++i) CHECK(got.failed[i].photo.size == order[i] && !got.failed[i].why.empty());
    CHECK(got.failed[0].why.find(L"bad file") != std::wstring::npos && got.failed[2].why == L"no GPU memory" && got.failed[4].why == L"prepared");
    CHECK(bytes(d / L"p8.tif") == "old" && files_in(d) == 8 && !leftovers(d));
    CHECK(r.decodes == 7);   // not 1 (threw before the count), 2, 5, 7, 8
    // too large a file: before the decode, that photo alone
    Rig big;
    big.es.resize.mode = ResizeMode::Percent;
    big.es.resize.percent = 1000;
    big.hooks.info = [](const PhotoRef& p) { return p.size == 0 ? size_of(8000, 6000) : size_of(12, 8); };
    const fs::path d2 = fresh("large");
    big.start(items_in(d2, 2));
    const BatchResult two = big.finish();
    CHECK(two.written == 1 && two.failed.size() == 1 && two.failed[0].why == tr(Str::ErrorExportTooLarge) && big.decodes == 1);
}

void budget_kept() {
    const auto charge = [](int w, int h) { return batch_charge(w, h, {w, h}, {w, h}); };
    constexpr uint64_t kRoom = uint64_t(3) << 29;   // 1.5 GiB
    const std::vector<std::pair<int, int>> sizes{{4240, 2832}, {7008, 4672}, {8256, 6192}};   // 12, 33, 51 MP
    {
        Rig r;
        r.hooks.info = [&](const PhotoRef& p) { return size_of(sizes[p.size % 3].first, sizes[p.size % 3].second); };
        r.room = kRoom;
        r.start(items_in(fresh("budget"), 40));
        CHECK(r.end.wait_for(kLong) == std::future_status::ready);
        CHECK(r.run->peak_charge() <= kRoom && r.run->peak_charge() >= charge(8256, 6192));
        CHECK(r.finish().written == 40 && r.gpu.most_waiting <= size_t(kPhotos));
    }
    // the GPU held up: the run fills up to its limit and no further
    const std::pair<size_t, int> cases[] = {{0, kPhotos}, {1, 2}, {2, 1}};
    for (const auto& [size, photos] : cases) {
        Rig r;
        r.room = kRoom;
        const auto [w, h] = sizes[size];
        r.hooks.info = [w, h](const PhotoRef&) { return size_of(w, h); };
        r.gpu.answer_until(0);
        r.start(items_in(fresh("full"), 10));
        CHECK(r.gpu.wait_posted(photos));
        CHECK(r.run->peak_charge() == uint64_t(photos) * charge(w, h));
        r.gpu.answer_until(1 << 30);
        CHECK(r.end.wait_for(kLong) == std::future_status::ready);
        CHECK(r.run->peak_charge() == uint64_t(photos) * charge(w, h) && r.gpu.most_waiting == size_t(photos));
        CHECK(r.finish().written == 10);
    }
    {   // giant_alone: over the limit by itself, and nothing beside it
        Rig r;
        r.hooks.info = [](const PhotoRef& p) { return p.size == 3 ? size_of(20000, 12500) : size_of(4240, 2832); };
        r.room = kRoom;
        r.start(items_in(fresh("giant"), 8));
        CHECK(r.end.wait_for(kLong) == std::future_status::ready);
        CHECK(charge(20000, 12500) > kRoom && r.run->peak_charge() == charge(20000, 12500));
        CHECK(r.finish().written == 8);
    }
    {   // memory_goes_away: the PC runs out while the run goes on (another program took it): no new photo beside those in flight, then one at a
        // time; it comes back, and so do the others
        Rig r;
        std::atomic<int> written{0}, most{0};
        r.hooks.on_written = [&](const fs::path&) { ++written; };
        r.hooks.decode = [&, decode = r.hooks.decode](const PhotoRef& p) {
            if (r.room == 0) most = std::max(most.load(), r.decodes + 1 - written);   // in flight, this one included: one decoder at a time gets here
            return decode(p);
        };
        r.gpu.answer_until(0);
        r.start(items_in(fresh("away"), 30));
        CHECK(r.gpu.wait_posted(kPhotos));
        r.room = 0;
        r.gpu.answer_until(kPhotos - 1);
        CHECK(r.gpu.wait_answered(kPhotos - 1));
        CHECK(r.decodes == kPhotos);
        r.gpu.answer_until(15);
        CHECK(r.gpu.wait_answered(15) && r.gpu.wait_posted(16));
        CHECK(most == 1 && r.decodes == 16);
        r.room = kRoom;
        r.gpu.answer_until(16);   // the next release asks again
        CHECK(r.gpu.wait_posted(16 + kPhotos));
        r.gpu.answer_until(1 << 30);
        CHECK(r.finish().written == 30);
    }
    {   // pipeline_to_come: the commit limit has room for three photos and the run's pipeline; more of them only once that has been made
        Rig r;
        r.hooks.info = [](const PhotoRef&) { return size_of(4240, 2832); };
        const uint64_t one = charge(4240, 2832), gpu = batch_gpu_bytes(4240 * 2832, app_default_settings());
        r.hooks.memory = [=] { return PcMemory{uint64_t(16) << 30, uint64_t(1) << 40, (uint64_t(2) << 30) + gpu + 3 * one}; };
        r.gpu.answer_until(0);
        r.start(items_in(fresh("pipeline"), 20));
        CHECK(r.gpu.wait_posted(3));
        CHECK(r.run->peak_charge() == 3 * one);
        r.gpu.answer_until(1);
        CHECK(r.gpu.wait_posted(1 + kPhotos));
        CHECK(r.run->peak_charge() == uint64_t(kPhotos) * one);
        r.gpu.answer_until(1 << 30);
        CHECK(r.finish().written == 20);
    }
    {   // the decode is larger than its header said: the charge follows it
        Rig r;
        r.hooks.info = [](const PhotoRef&) { return size_of(6, 4); };
        r.start(items_in(fresh("raised"), 1));
        CHECK(r.end.wait_for(kLong) == std::future_status::ready);
        CHECK(r.run->peak_charge() == charge(12, 8));
        CHECK(r.finish().written == 1);
    }
}

void metered_not_saved() {
    Rig r;
    r.hooks.decode = [](const PhotoRef&) {
        auto p = std::make_shared<LoadedPhoto>();
        p->image = picture(96, 64);
        return p;
    };
    std::vector<BatchItem> v = items_in(fresh("meter"), 2);
    for (BatchItem& b : v) b.settings.film = "kodak_portra_400", b.settings.auto_exposure = true;
    v[0].meter = true;
    const double want = meter_ae(ae_preview_of(picture(96, 64), g_baked->aces_to_prophoto, v[0].settings.lens), "kodak_portra_400",
                                 v[0].settings.camera_filter, *g_baked, data_dir());
    r.start(std::move(v));
    CHECK(r.finish().written == 2);
    CHECK(want != 0 && r.gpu.seen.size() == 2);
    for (const auto& s : r.gpu.seen) CHECK(s.settings.ae_ev == (s.settings.film_exposure_ev == 0 ? want : 0.0));
}

void writer_rechecks_run() {
#ifdef _WIN32
    CHECK(plain_folder(L"\\\\server\\share\\a\\.\\b\\..\\c") == fs::path(L"\\\\server\\share\\a\\c"));   // the text alone: nothing asks the network
    CHECK(plain_folder(L"//server/share/a/.").native() == L"\\\\server\\share\\a\\");
    CHECK(plain_folder(L"C:\\a\\.\\b\\..\\c") == fs::path(L"C:\\a\\c"));
#else
    CHECK(plain_folder("/a/./b/../c") == fs::path("/a/c"));
#endif
    {   // a file made after the names were decided, and the next name is the run's own
        const fs::path d = fresh("recheck");
        Rig r;
        r.gpu.answer_until(0);
        r.start({item(1, d / L"a.tif"), item(2, d / L"a.tif")});
        CHECK(r.gpu.wait_posted(2));
        put(d / L"a.tif", "someone's");
        r.gpu.answer_until(2);
        const BatchResult got = r.finish();
        CHECK(got.written == 2 && got.first == d / L"a-3.tif");
        CHECK(bytes(d / L"a.tif") == "someone's" && holds(d / L"a-2.tif", 2) && holds(d / L"a-3.tif", 1) && files_in(d) == 3);
    }
    // one folder spelled two ways, made by the run: both photos are there. Many times: both decoders make it at one moment (create_directories)
    for (int k = 0; k < 100; ++k) {
        const Collision rule = k % 2 ? Collision::Overwrite : Collision::Skip;
        const fs::path d = fresh("twice"), out = d / L"out";
        Rig r;
        r.start({item(1, out / L"a.tif", rule), item(2, out / L"." / L"a.tif", rule)});
        CHECK(r.finish().written == 2 && files_in(out) == 2);
        int one = 0, two = 0;
        for (const auto& e : fs::directory_iterator(out)) one += holds(e.path(), 1), two += holds(e.path(), 2);
        CHECK(one == 1 && two == 1);
    }
    {   // the old file came into the library after the names were decided: refused, and a nearly full disk has nothing to do with it
        const fs::path d = fresh("library");
        put(d / L"p0.tif", "a photo");
        Rig r;
        OriginalPaths live;
        const OriginalPaths copy;   // of the start: does not know it
        r.is_original = [&](const fs::path& p) { return copy.contains(p) || live.contains(p); };
        r.free = 0;
        r.gpu.answer_until(0);
        r.start(items_in(d, 2, Collision::Overwrite));
        CHECK(r.gpu.wait_posted(2));
        live.add(d / L"p0.tif");
        r.gpu.answer_until(2);
        const BatchResult got = r.finish();
        CHECK(got.stop == BatchStop::Finished && got.written == 1 && got.failed.size() == 1 && got.failed[0].why == tr(Str::ErrorExportIsPhoto));
        CHECK(bytes(d / L"p0.tif") == "a photo" && files_in(d) == 2);
    }
    {   // final review M3: an import still going on puts a photo where an Overwrite wanted to write, a name free when the names were claimed. The
        // library does not know it before the import ends: it is not replaced, the export gets a new name
        const fs::path card = fresh("card"), d = fresh("import");
        std::vector<ImportItem> photos(2);
        for (int i = 0; i < 2; ++i) {
            const std::wstring name = i ? L"later.arw" : L"p0.tif";
            put(card / name, "imported");
            photos[i].src = photo_ref(card / name);
            photos[i].target = d / name;
        }
        put(d / L"p1.tif", "old");   // there from the start: this one is replaced
        ImportOptions o;
        o.source = card, o.dest = d;
        Rig r;
        r.gpu.answer_until(0);
        r.start(items_in(d, 2, Collision::Overwrite));
        CHECK(r.gpu.wait_posted(2));
        Gate importing;
        importing.close();
        std::thread import([&] {
            run_import(photos, o, [&](const ImportProgress& p) {
                if (p.done == 1) importing.pass();
                return true;
            });
        });
        CHECK(importing.wait_arrived(1));
        CHECK(bytes(d / L"p0.tif") == "imported" && !fs::exists(d / L"later.arw"));
        r.gpu.answer_until(2);
        const BatchResult got = r.finish();
        importing.open();
        import.join();
        CHECK(got.written == 2 && bytes(d / L"p0.tif") == "imported" && bytes(d / L"later.arw") == "imported");
        CHECK(holds(d / L"p0-2.tif", 0) && holds(d / L"p1.tif", 1) && files_in(d) == 4);
    }
}

void cancelled(Rig& r, const fs::path& d, size_t old_files = 0) {
    const BatchResult got = r.finish(2s);
    CHECK(got.stop == BatchStop::Cancelled && got.not_done > 0 && got.failed.empty() && got.skipped == 0);
    size_t old = 0;
    for (const auto& e : fs::directory_iterator(d)) old += bytes(e.path()) == "old";
    CHECK(files_in(d) - old == got.written && (!old_files || old + got.written == old_files) && !leftovers(d));
}
void cancel_everywhere() {
    {   // decoding
        const fs::path d = fresh("c_decode");
        Rig r;
        r.decoding.close();
        r.start(items_in(d, 20));
        CHECK(r.decoding.wait_arrived(kDecoders));
        r.run->cancel();
        r.run->cancel();
        r.decoding.open();
        cancelled(r, d);
        CHECK(r.decodes == kDecoders);
    }
    {   // waiting for the GPU, some written already; the decoders wait for memory
        const fs::path d = fresh("c_wait");
        Rig r;
        r.gpu.answer_until(3);
        r.start(items_in(d, 20));
        CHECK(r.gpu.wait_posted(3 + kPhotos));   // so the first three have given their charge back: written
        r.run->cancel();
        cancelled(r, d);
        CHECK(files_in(d) == 3);
    }
    {   // the PC out of memory: photos in flight, none admitted
        const fs::path d = fresh("c_memory");
        Rig r;
        r.gpu.answer_until(0);
        r.start(items_in(d, 20));
        CHECK(r.gpu.wait_posted(kPhotos));
        r.room = 0;
        r.gpu.answer_until(1);
        CHECK(r.gpu.wait_answered(1));
        r.run->cancel();
        cancelled(r, d);
        CHECK(r.decodes == kPhotos);
    }
    {   // on the GPU
        const fs::path d = fresh("c_gpu");
        Rig r;
        r.gpu.running.close();
        r.start(items_in(d, 20));
        CHECK(r.gpu.running.wait_arrived(1));
        r.run->cancel();
        CHECK(r.gpu.wait_dropped());
        CHECK(!r.run->result());   // the job that runs is waited for
        r.gpu.running.open();
        cancelled(r, d);
        CHECK(files_in(d) == 0);
    }
    for (const bool over : {false, true}) {   // in the writer, right before the write: the file is made and taken back
        const fs::path d = fresh("c_write");
        if (over)
            for (int i = 0; i < 20; ++i) put(d / (L"p" + std::to_wstring(i) + L".tif"), "old");
        Rig r;
        Gate asked;
        std::atomic<bool> armed{false};
        r.is_original = [&](const fs::path&) {
            if (armed) asked.pass();
            return false;
        };
        r.gpu.answer_until(0);
        r.start(items_in(d, 20, Collision::Overwrite));
        CHECK(r.gpu.wait_posted(kPhotos));   // every name is decided
        asked.close();
        armed = true;
        r.gpu.answer_until(1);
        CHECK(asked.wait_arrived(1));
        r.run->cancel();
        asked.open();
        cancelled(r, d, over ? 20 : 0);
        CHECK(files_in(d) == (over ? 20u : 0u));
    }
    {   // after the end: nothing changes
        Rig r;
        r.start(items_in(fresh("c_late"), 2));
        CHECK(r.end.wait_for(kLong) == std::future_status::ready);
        r.run->cancel();
        CHECK(r.finish().stop == BatchStop::Finished);
    }
}

void dropped_job_releases() {   // the GPU thread has ended: every posted job is destroyed unanswered
    Rig r;
    r.gpu.dead = true;
    const fs::path d = fresh("dead");
    r.start(items_in(d, 40));
    const BatchResult got = r.finish();
    CHECK(got.stop == BatchStop::GpuEnded && got.not_done == 40 && files_in(d) == 0);
    CHECK(r.decodes <= kDecoders);   // no later photo is decoded for nobody
    // the waiting jobs dropped from outside, the run still going (RenderThread::stop)
    Rig s;
    s.gpu.answer_until(2);
    s.start(items_in(fresh("dead"), 40));
    CHECK(s.gpu.wait_posted(2 + kPhotos));
    s.gpu.dead = true;   // the decoders wait for memory: nobody posts now
    s.gpu.drop();
    CHECK(s.end.wait_for(kLong) == std::future_status::ready);
    const BatchResult two = s.run->result().value_or(BatchResult{});
    CHECK(adds_up(two) && two.stop == BatchStop::GpuEnded && two.written == 2 && two.not_done == 38);
    s.gone();
}

void drop_throws() {   // M1: a writer that throws still counts itself out: the result comes, the counts add up
    for (const bool cancel : {false, true}) {
        Rig r;
        r.hooks.drop = [&r] {
            r.gpu.drop();
            throw std::runtime_error("drop");
        };
        if (cancel) r.gpu.answer_until(2);
        r.start(items_in(fresh("throws"), 12));
        if (cancel) {
            CHECK(r.gpu.wait_posted(2 + kPhotos));
            r.run->cancel();
        }
        const BatchResult got = r.finish();
        CHECK(got.stop == (cancel ? BatchStop::Cancelled : BatchStop::Finished) && got.written == (cancel ? 2u : 12u));
    }
}

void stop_joins() {
    for (int i = 0; i < 100; ++i) {
        const fs::path d = fresh("stop");
        Rig r;
        r.gpu.answer_until(i % 7);
        if (i % 2) r.hooks.cores = 24;
        r.start(items_in(d, 12));
        if (i % 3) CHECK(r.gpu.wait_answered(i % 7));
        r.gone();
        CHECK(!leftovers(d));
        for (const auto& e : fs::directory_iterator(d)) CHECK(holds(e.path(), std::stoi(e.path().stem().wstring().substr(1))));   // whole files
        fs::remove_all(d);
    }
}

void disk_full_stops() {
    ExportSettings jpeg;   // with a title: the XMP is spliced in, and that write can be made to fail half way
    for (const bool full : {true, false}) {
        const fs::path d = fresh("disk");
        Rig r;
        r.es = jpeg;
        r.free = full ? uint64_t(10) << 20 : uint64_t(10) << 30;
        std::vector<BatchItem> v = items_in(d, 20, Collision::NewName, L".jpg");
        for (BatchItem& b : v) b.metadata.fields[size_t(MetaField::Title)] = L"title";
        if (full) r.gpu.answer_until(1);
        wic::splice_fail_for_test();
        r.start(std::move(v));
        const BatchResult got = r.finish();
        CHECK(got.failed.size() == 1 && !leftovers(d) && files_in(d) == got.written);
        if (full) CHECK(got.stop == BatchStop::DiskFull && got.written == 0 && got.not_done == 19);
        else CHECK(got.stop == BatchStop::Finished && got.written == 19 && got.not_done == 0);
    }
    // I2: more than 64 MiB free, but less than the file that failed takes
    ExportSettings png = tiff16();
    png.format = ImageFormat::Png;
    CHECK(disk_full_bytes(jpeg, 7008, 4672) == kDiskFullBytes && disk_full_bytes(png, 100, 100) == kDiskFullBytes);
    CHECK(disk_full_bytes(tiff16(), 7008, 4672) == uint64_t(7008) * 4672 * 6 && disk_full_bytes(png, 7008, 4672) == uint64_t(7008) * 4672 * 6);
    png.bits = 8;
    CHECK(disk_full_bytes(png, 7008, 4672) == uint64_t(7008) * 4672 * 3);
    png.bits = 16;
    const fs::path d = fresh("disk");
    Rig r;
    r.es = png;
    r.gpu.w = 4200, r.gpu.h = 2700;
    r.free = uint64_t(4200) * 2700 * 6 - 1;
    CHECK(r.free > kDiskFullBytes);
    std::vector<BatchItem> v = items_in(d, 3, Collision::NewName, L".png");
    for (BatchItem& b : v) b.metadata.fields[size_t(MetaField::Title)] = L"title";
    r.gpu.answer_until(1);
    wic::splice_fail_for_test();
    r.start(std::move(v));
    const BatchResult got = r.finish();
    CHECK(got.stop == BatchStop::DiskFull && got.failed.size() == 1 && got.not_done == 2 && files_in(d) == 0);
}

void progress_told() {   // left_excludes_waiting's flag (its clock: app_export_batch)
    const fs::path d = fresh("progress");
    Rig r;
    std::atomic<bool> editing{true};
    r.hooks.editing = [&] { return editing.load(); };
    put(d / L"p0.tif", "old");
    std::vector<BatchItem> v = items_in(d, 12);
    v[0].decided = Collision::Skip;
    r.gpu.answer_until(6);
    r.start(std::move(v));
    CHECK(r.gpu.wait_posted(6 + kPhotos));   // six written
    BatchProgress p = r.run->progress();
    CHECK(p.waiting && p.done == 7 && p.total == 12 && p.seconds_left && !p.file.empty());
    editing = false;
    CHECK(!r.run->progress().waiting);
    editing = true;
    r.gpu.answer_until(1 << 30);
    CHECK(r.end.wait_for(kLong) == std::future_status::ready);
    p = r.run->progress();
    CHECK(!p.waiting && p.done == 12);
    CHECK(r.finish().written == 11);
}

void metadata_per_photo() {
    for (const bool serials : {false, true}) {
        const fs::path d = fresh("meta");
        Rig r;
        r.es = ExportSettings{};
        r.es.leave_serials = !serials;   // true is the first value
        r.hooks.decode = [](const PhotoRef&) {
            auto p = std::make_shared<LoadedPhoto>();
            p->image = picture();
            raw::ExifTag gps, serial;
            gps.gps = true, gps.id = 2, gps.type = 5, gps.count = 3, gps.raw.assign(24, 1);
            serial.id = 0xA431, serial.type = 2, serial.count = 4, serial.raw = {'S', 'N', '1', 0};
            p->image.held = {gps, serial};
            return p;
        };
        std::vector<BatchItem> v = items_in(d, 6, Collision::NewName, L".jpg");
        for (size_t i = 0; i < v.size(); ++i) {
            v[i].metadata.fields[size_t(MetaField::Title)] = L"title " + std::to_wstring(i);
            v[i].metadata.fields[size_t(MetaField::Copyright)] = L"owner " + std::to_wstring(i);
        }
        r.start(std::move(v));
        CHECK(r.finish().written == 6);
        for (int i = 0; i < 6; ++i) {
            const fs::path f = d / (L"p" + std::to_wstring(i) + L".jpg");
            CHECK(wic::read_text(f, L"/xmp/dc:title") == std::optional<std::wstring>(L"title " + std::to_wstring(i)));
            CHECK(wic::read_text(f, L"/app1/ifd/{ushort=33432}") == std::optional<std::wstring>(L"owner " + std::to_wstring(i)));
            CHECK(!wic::read_text(f, L"/app1/ifd/gps/{ushort=2}"));
            CHECK(wic::read_text(f, L"/app1/ifd/exif/{ushort=42033}").has_value() == serials);
        }
    }
}

void decode_same_any_threads(const fs::path& samples) {
    for (const char* name : {"Sony_ILCE-7M4_14bit_32.ARW", "Fujifilm_X-T5_14bit_14bit_compressed_32.RAF"}) {
        const fs::path file = samples / name;
        if (!fs::exists(file)) {
            std::cout << "decode_same_any_threads: " << name << " not found, left out" << std::endl;
            continue;
        }
        const raw::LinearImage many = raw::decode_as_shot(file);
        raw::LinearImage one;
        std::thread([&] {
            omp_set_num_threads(1);
            one = raw::decode_as_shot(file);
        }).join();
        CHECK(!many.codes.empty() && one.codes == many.codes && one.width == many.width && one.height == many.height && one.as_shot_xy == many.as_shot_xy);
        const raw::RawInfo info = raw::read_info(file);
        CHECK(info.width == many.width && info.height == many.height);   // what the charge is made from
        // the run's own decode, on the threads it chooses by the header
        Rig r;
        r.hooks.decode = {}, r.hooks.info = {}, r.hooks.memory = {}, r.hooks.cores = 0;   // this PC's
        const bool fuji = name[0] == 'F';
        std::atomic<bool> same{false};
        r.hooks.post = [&](Job&& j) {   // on the decoder
            same = j.photo->image.codes == one.codes && omp_get_max_threads() == batch_decode_threads(fuji, std::thread::hardware_concurrency());
            j.photo.reset();
            j.batch_done({}, L"seen");   // no render, no file
        };
        BatchItem item0 = item(0, fresh("real") / L"a.tif");
        item0.photo.path = file;
        r.start({item0});
        const BatchResult got = r.finish();
        CHECK(same && got.failed.size() == 1 && got.failed[0].why == L"seen" && info.xtrans == fuji);
        std::cout << name << ": a run's decode " << std::lround(got.ms) << " ms" << std::endl;
    }
}

}  // namespace

int main(int argc, char** argv) {
    const QTemporaryDir tmp;
    if (!tmp.isValid()) return 2;
    g_dir = normal_path(fs::path(tmp.path().toStdWString()));
    g_baked = std::make_unique<const Baked>(load_baked(data_root()));
    const raw::ComApartment com;
    all_written();
    workers_by_cores();
    xtrans_threads();
    failed_go_on();
    budget_kept();
    metered_not_saved();
    writer_rechecks_run();
    cancel_everywhere();
    dropped_job_releases();
    drop_throws();
    stop_joins();
    disk_full_stops();
    progress_told();
    metadata_per_photo();
    if (argc > 1) decode_same_any_threads(fs::path(argv[1]));
    else std::cout << "decode_same_any_threads: no RAW folder given, left out" << std::endl;
    return check_result();
}
