// app_thumbs: the thumbnail cache (plan 9 task 3, P9-R8, pre-flight F10, F24): wish-list order, memory LRU, JPEG disk
// cache, errors, skipping, 4 workers on the CC0 samples at once, teardown. No window.
// argv[1]: a folder under the build tree; the test makes its files there and deletes only those, by exact name.
// argv[2]: the CC0 samples folder (read-only); without its manifest.json only the parallel check is skipped.
#ifdef _WIN32
#include <windows.h>
#else
#include <QThread>
#endif

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <new>
#include <ostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "app/library.hpp"
#include "app/strings.hpp"
#include "app/thumbs.hpp"
#include "export/image_writer.hpp"
#include "raw/raw_decode.hpp"
#include "tests/check.hpp"

using namespace otaru::app;
namespace raw = otaru::raw;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

namespace {

std::ostream& operator<<(std::ostream& o, const std::vector<std::string>& v) {
    for (const auto& s : v) o << '[' << s << ']';
    return o;
}

// What the cache's callbacks saw, in order, from any thread.
struct Log {
    std::mutex mu;
    std::condition_variable cv;
    std::vector<std::string> ready, started;
    int makes = 0;
    bool low_priority = true, sta = true;   // every on_start ran at below-normal priority inside a COM STA

    void push(std::vector<std::string>& v, const std::string& k) {
        {
            std::lock_guard lk(mu);
            v.push_back(k);
        }
        cv.notify_all();
    }
    bool wait_ready(size_t n, std::chrono::milliseconds limit = 20s) {
        std::unique_lock lk(mu);
        return cv.wait_for(lk, limit, [&] { return ready.size() >= n; });
    }
    ThumbCache::KeyFn on_ready() {
        return [this](const std::string& k) { push(ready, k); };
    }
    ThumbCache::KeyFn on_start() {
        return [this](const std::string& k) {
#ifdef _WIN32
            const bool low = GetThreadPriority(GetCurrentThread()) == THREAD_PRIORITY_BELOW_NORMAL;
            const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);   // refused while an STA is held
            if (SUCCEEDED(hr)) CoUninitialize();
            const bool apartment = hr == RPC_E_CHANGED_MODE;
#else
            const bool low = QThread::currentThread()->priority() == QThread::LowPriority;
            const bool apartment = true;   // COM is Windows'
#endif
            {
                std::lock_guard lk(mu);
                low_priority = low_priority && low;
                sta = sta && apartment;
            }
            push(started, k);
        };
    }
};

PhotoRef ref(const fs::path& dir, const char* name) { return PhotoRef{dir / name, 1000, 1700000000000}; }
std::string key(const PhotoRef& p) { return photo_key(p); }

Thumb solid(int w, int h) {   // the fake make's picture: w x h, opaque grey
    Thumb t;
    t.width = w;
    t.height = h;
    t.bgra.assign(size_t(w) * h * 4, 128);
    return t;
}

// A 64x48 gradient, B = 4x, G = 5y, R = 128 (as raw_samples' read_jpeg check).
Thumb gradient64x48() {
    Thumb t = solid(64, 48);
    for (int y = 0; y < 48; ++y)
        for (int x = 0; x < 64; ++x) {
            uint8_t* px = &t.bgra[(size_t(y) * 64 + x) * 4];
            px[0] = uint8_t(4 * x), px[1] = uint8_t(5 * y), px[2] = 128, px[3] = 255;
        }
    return t;
}

double mean_abs_diff(const Thumb& a, const Thumb& b) {   // over B, G, R
    double s = 0;
    for (size_t i = 0, n = size_t(a.width) * a.height; i < n; ++i)
        for (int c = 0; c < 3; ++c) s += std::abs(int(a.bgra[i * 4 + c]) - int(b.bgra[i * 4 + c]));
    return s / (double(a.width) * a.height * 3);
}

std::string file_bytes(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

// Deletes <dir>\<key>.jpg and its WIC temp for each key, then dir itself only if empty: nothing else.
void clean(const fs::path& dir, const std::vector<std::string>& keys) {
    std::error_code ec;
    for (const auto& k : keys) {
        fs::remove(dir / (k + ".jpg"), ec);
        fs::remove(dir / (k + ".jpg.otaru-tmp"), ec);
    }
    fs::remove(dir, ec);
}

// order (F10): one worker; the first make waits on a latch. want([a,b,c]); want([c,a]); latch released.
void check_order(const fs::path& root) {
    const PhotoRef a = ref(root, "a.ARW"), b = ref(root, "b.ARW"), c = ref(root, "c.ARW");
    Log log;
    std::mutex m;
    std::condition_variable cv;
    bool entered = false, open = false;
    {
        ThumbCache cache({}, log.on_ready(), [&](const PhotoRef&) {
            std::unique_lock lk(m);
            if (++log.makes == 1) {
                entered = true;
                cv.notify_all();
                cv.wait_for(lk, 10s, [&] { return open; });
            }
            return solid(40, 30);
        }, ThumbCache::kMemoryBytes, 1, log.on_start());
        cache.want({a, b, c});
        {
            std::unique_lock lk(m);
            CHECK(cv.wait_for(lk, 10s, [&] { return entered; }));
        }
        cache.want({c, a});   // a is running: skipped; b was not started: dropped
        {
            std::lock_guard lk(m);
            open = true;
        }
        cv.notify_all();
        CHECK(log.wait_ready(2));
    }   // joined: nothing more can start
    CHECK_EQ(log.ready, (std::vector<std::string>{key(a), key(c)}));
    CHECK_EQ(log.started, (std::vector<std::string>{key(a), key(c)}));
    CHECK_EQ(log.makes, 2);
    CHECK(log.low_priority);
    CHECK(log.sta);
}

// running: two workers; a's make waits on a latch while want([a, b]) comes: the free worker makes b, not a again.
void check_running(const fs::path& root) {
    const PhotoRef a = ref(root, "a.ARW"), b = ref(root, "b.ARW");
    Log log;
    std::mutex m;
    std::condition_variable cv;
    bool entered = false, open = false;
    {
        ThumbCache cache({}, log.on_ready(), [&](const PhotoRef& p) {
            std::unique_lock lk(m);
            ++log.makes;
            if (p == a && !entered) {
                entered = true;
                cv.notify_all();
                cv.wait_for(lk, 10s, [&] { return open; });
            }
            return solid(40, 30);
        }, ThumbCache::kMemoryBytes, 2, log.on_start());
        cache.want({a});
        {
            std::unique_lock lk(m);
            CHECK(cv.wait_for(lk, 10s, [&] { return entered; }));
        }
        cache.want({a, b});
        CHECK(log.wait_ready(1));
        {
            std::lock_guard lk(m);
            open = true;
        }
        cv.notify_all();
        CHECK(log.wait_ready(2));
    }
    CHECK_EQ(log.started, (std::vector<std::string>{key(a), key(b)}));
    CHECK_EQ(log.ready, (std::vector<std::string>{key(b), key(a)}));
    CHECK_EQ(log.makes, 2);
}

// throwing callback: one worker; on_start throws for x once. x is dropped, the worker makes y, and x wanted again is
// made (it is not left as running).
void check_throwing_callback(const fs::path& root) {
    const PhotoRef x = ref(root, "x.ARW"), y = ref(root, "y.ARW");
    Log log;
    bool thrown = false;   // the one worker's only
    {
        ThumbCache cache({}, log.on_ready(), [&](const PhotoRef&) {
            std::lock_guard lk(log.mu);
            ++log.makes;
            return solid(40, 30);
        }, ThumbCache::kMemoryBytes, 1, [&](const std::string&) {
            if (!thrown) {
                thrown = true;
                throw std::runtime_error("on_start");
            }
        });
        cache.want({x, y});
        CHECK(log.wait_ready(1));
        CHECK(cache.get(key(x)) == nullptr);
        cache.want({x});
        CHECK(log.wait_ready(2));
        CHECK(cache.get(key(x)) != nullptr);
    }
    CHECK(thrown);
    CHECK_EQ(log.ready, (std::vector<std::string>{key(y), key(x)}));
    CHECK_EQ(log.makes, 2);
}

// memory: room for three 40x30 pictures (3 x 4,800 B); five made in turn, the first one used after each.
void check_memory(const fs::path& root) {
    std::vector<PhotoRef> p;
    for (const char* n : {"m0.ARW", "m1.ARW", "m2.ARW", "m3.ARW", "m4.ARW"}) p.push_back(ref(root, n));
    Log log;
    std::shared_ptr<const Thumb> keep;
    {
        ThumbCache cache({}, log.on_ready(), [&](const PhotoRef&) { return solid(40, 30); }, 3 * 4800, 1);
        for (size_t i = 0; i < p.size(); ++i) {
            cache.want({p[i]});
            CHECK(log.wait_ready(i + 1));
            keep = cache.get(key(p[0]));
        }
        CHECK(cache.get(key(p[0])) != nullptr && cache.get(key(p[1])) == nullptr && cache.get(key(p[2])) == nullptr);
        CHECK(cache.get(key(p[3])) != nullptr && cache.get(key(p[4])) != nullptr);
        CHECK(cache.memory_bytes() <= 3 * 4800);
        CHECK_EQ(cache.memory_bytes(), size_t(3 * 4800));
        cache.want({p[1]});   // evicted earlier: made again
        CHECK(log.wait_ready(p.size() + 1));
        CHECK(cache.get(key(p[1])) != nullptr);
        CHECK(cache.memory_bytes() <= 3 * 4800);
    }
    CHECK(keep && keep->width == 40 && keep->height == 30 && keep->bgra.size() == 4800);   // outlives the cache (F6)
}

// disk, bad_disk (F24), error, skip: one cache folder under the build tree.
void check_disk(const fs::path& root) {
    const fs::path dir = root / "thumbs";
    const PhotoRef a = ref(root, "a.ARW"), d = ref(root, "d.ARW"), e = ref(root, "e.ARW"), f = ref(root, "f.ARW"),
                   g = ref(root, "g.ARW"), h = ref(root, "no_such_photo.ARW"), s = ref(root, "s.ARW");
    const std::vector<std::string> keys{key(a), key(d), key(e), key(f), key(g), key(h), key(s)};
    clean(dir, keys);
    CHECK(!fs::exists(dir));   // made by the first write

    // disk: the first cache makes a and writes <dir>\<key(a)>.jpg; a new cache reads it back without making.
    {
        Log log;
        ThumbCache cache(dir, log.on_ready(), [&](const PhotoRef&) { return gradient64x48(); });
        cache.want({a});
        CHECK(log.wait_ready(1));
    }
    CHECK(fs::exists(dir / (key(a) + ".jpg")));
    {   // a portrait thumbnail from before they were 404 px wide is made again and its file replaced; one of today's is read
        const PhotoRef old = ref(root, "old_portrait.ARW");
        const fs::path file = dir / (key(old) + ".jpg");
        std::error_code ec;
        fs::remove(file, ec);
        write_thumb_jpeg(file, solid(270, 404));
        for (int round = 0; round < 2; ++round) {
            Log log;
            ThumbCache cache(dir, log.on_ready(), [&](const PhotoRef&) {
                std::lock_guard lk(log.mu);
                ++log.makes;
                return solid(404, 606);
            });
            cache.want({old});
            CHECK(log.wait_ready(1));
            const auto t = cache.get(key(old));
            CHECK(t && t->width == 404 && t->height == 606);
            CHECK_EQ(log.makes, round == 0 ? 1 : 0);
        }
        CHECK_EQ(read_thumb_jpeg(file).width, 404);
        fs::remove(file, ec);
    }
    {   // the file is the picture as WIC writes it at quality 85 (BGR, no EXIF, no profile), byte for byte
        const fs::path q85 = root / "q85.jpg";
        std::error_code ec;
        fs::remove(q85, ec);
        const Thumb g = gradient64x48();
        std::vector<uint8_t> bgr;
        for (size_t i = 0; i < g.bgra.size(); i += 4) bgr.insert(bgr.end(), {g.bgra[i], g.bgra[i + 1], g.bgra[i + 2]});
        otaru::wic::Options o;
        o.container = otaru::wic::Container::Jpeg;
        o.quality = 85;
        otaru::wic::write_file(q85, bgr.data(), bgr.size(), 64, 48, o);
        CHECK(file_bytes(q85) == file_bytes(dir / (key(a) + ".jpg")));
        fs::remove(q85, ec);
    }
    {
        Log log;
        ThumbCache cache(dir, log.on_ready(), [&](const PhotoRef&) {
            std::lock_guard lk(log.mu);
            ++log.makes;
            Thumb t;
            t.error = L"must not be made";
            return t;
        });
        cache.want({a});
        CHECK(log.wait_ready(1));
        const auto t2 = cache.get(key(a));
        const double mad = t2 && t2->width == 64 && t2->height == 48 ? mean_abs_diff(*t2, gradient64x48()) : 1e9;
        std::printf("disk: %dx%d mean_abs_diff=%.3f (q85)\n", t2 ? t2->width : 0, t2 ? t2->height : 0, mad);
        CHECK(t2 && t2->width == 64 && t2->height == 48 && mad <= 3.0);   // quality 85; 3.0 is an estimate (F29)
        CHECK(t2 && t2->error.empty());
        CHECK_EQ(log.makes, 0);
    }

    // bad_disk: a <key(d)>.jpg that is not a JPEG -> made once, kept in memory; the file is left as it was.
    const std::string junk = "not a jpeg";
    std::ofstream(dir / (key(d) + ".jpg"), std::ios::binary) << junk;
    {
        Log log;
        ThumbCache cache(dir, log.on_ready(), [&](const PhotoRef&) {
            std::lock_guard lk(log.mu);
            ++log.makes;
            return solid(40, 30);
        });
        cache.want({d});
        CHECK(log.wait_ready(1));
        const auto t = cache.get(key(d));
        CHECK(t && t->width == 40 && t->height == 30 && t->error.empty());
        CHECK_EQ(log.makes, 1);
    }
    CHECK_EQ(file_bytes(dir / (key(d) + ".jpg")), junk);

    // error: e's make gives only a reason, f's make throws bad_alloc (not a RawError), h has the default make on a
    // missing file; each becomes an error in memory and no file; g after them is made as usual (the worker lives on).
    {
        Log log;
        ThumbCache cache(dir, log.on_ready(), [&](const PhotoRef& p) -> Thumb {
            if (p == f) throw std::bad_alloc();
            if (p == g) return solid(40, 30);
            Thumb t;
            t.error = L"no preview";
            return t;
        }, ThumbCache::kMemoryBytes, 1);
        cache.want({e, f, g});
        CHECK(log.wait_ready(3));
        const auto te = cache.get(key(e)), tf = cache.get(key(f)), tg = cache.get(key(g));
        CHECK(te && te->error == L"no preview" && te->bgra.empty());
        CHECK(tf && !tf->error.empty() && tf->bgra.empty());
        CHECK(tg && tg->width == 40 && tg->error.empty());
    }
    {
        Log log;
        ThumbCache cache(dir, log.on_ready());   // the default make: raw::read_thumbnail
        cache.want({h});
        CHECK(log.wait_ready(1));
        const auto th = cache.get(key(h));
        CHECK(th && !th->error.empty() && th->bgra.empty());
        if (th) std::printf("default make, missing file: %s\n", narrow(th->error).c_str());
    }
    CHECK(!fs::exists(dir / (key(e) + ".jpg")) && !fs::exists(dir / (key(f) + ".jpg")));
    CHECK(!fs::exists(dir / (key(h) + ".jpg")));
    CHECK(fs::exists(dir / (key(g) + ".jpg")));

    // skip: s in memory is wanted again before t, and t twice before u: neither make nor on_ready for s, t once (one
    // worker takes the list in order, so a second s or t would come before u).
    {
        Log log;
        const PhotoRef t = ref(root, "t.ARW"), u = ref(root, "u.ARW");
        {
            ThumbCache cache({}, log.on_ready(), [&](const PhotoRef&) {
                std::lock_guard lk(log.mu);
                ++log.makes;
                return solid(40, 30);
            }, ThumbCache::kMemoryBytes, 1);
            cache.want({s});
            CHECK(log.wait_ready(1));
            cache.want({s, t, t, u});
            CHECK(log.wait_ready(3));
        }
        CHECK_EQ(log.ready, (std::vector<std::string>{key(s), key(t), key(u)}));
        CHECK_EQ(log.makes, 3);
    }
    clean(dir, keys);
    CHECK(!fs::exists(dir));
}

// parallel: 4 workers make the 12 CC0 thumbnails at once with raw::read_thumbnail (the default make) and write the disk
// cache; each equals the one made alone on this thread, byte for byte (LibRaw and WIC on several threads, Task 2 review).
void check_parallel(const fs::path& root, const fs::path& samples) {
    if (samples.empty() || !fs::exists(samples / "manifest.json")) {
        std::printf("parallel: CC0 samples not found in %s: this check is skipped\n",
                    reinterpret_cast<const char*>(samples.u8string().c_str()));
        return;
    }
    std::vector<PhotoRef> photos;
    for (const auto& e : fs::directory_iterator(samples))
        if (e.is_regular_file() && e.path().filename() != "manifest.json") photos.push_back(photo_ref(e.path()));
    CHECK_EQ(photos.size(), size_t(12));
    std::vector<raw::Preview> alone(photos.size());
    std::vector<bool> failed(photos.size());
    for (size_t i = 0; i < photos.size(); ++i) {
        try {
            alone[i] = raw::read_thumbnail(photos[i].path, ThumbCache::kLongSide, true);
        } catch (const raw::RawError&) {
            failed[i] = true;
        }
    }

    const fs::path dir = root / "parallel";
    std::vector<std::string> keys;
    for (const auto& p : photos) keys.push_back(key(p));
    clean(dir, keys);
    Log log;
    std::mutex m;
    std::condition_variable cv;
    int arrived = 0;
    bool together = true;   // the first four starts met: four workers inside at once
    const auto start = log.on_start();
    {
        ThumbCache cache(dir, log.on_ready(), {}, ThumbCache::kMemoryBytes, 4, [&](const std::string& k) {
            {
                std::unique_lock lk(m);
                const int n = ++arrived;
                if (n < 4) together = cv.wait_for(lk, 5s, [&] { return arrived >= 4; }) && together;
                if (n == 4) cv.notify_all();
            }
            start(k);
        });
        const auto t0 = std::chrono::steady_clock::now();
        cache.want(photos);
        CHECK(log.wait_ready(photos.size(), 120s));
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        std::printf("parallel: %zu thumbnails, 4 workers, %.0f ms (debug or release as built)\n", photos.size(), ms);
        for (size_t i = 0; i < photos.size(); ++i) {
            const auto t = cache.get(keys[i]);
            const bool same = t && (failed[i] ? !t->error.empty()
                                              : t->width == alone[i].width && t->height == alone[i].height &&
                                                    t->bgra == alone[i].bgra && t->error.empty());
            if (!same)
                std::printf("parallel: %s differs\n",
                            reinterpret_cast<const char*>(photos[i].path.filename().u8string().c_str()));
            CHECK(same);
            if (!failed[i]) CHECK(fs::exists(dir / (keys[i] + ".jpg")));
        }
    }
    CHECK(together);
    CHECK(log.low_priority && log.sta);
    clean(dir, keys);
    CHECK(!fs::exists(dir));
}

// teardown: one worker whose make sleeps 200 ms, ten wanted, the cache destroyed 50 ms later: done within 1 s.
void check_teardown(const fs::path& root) {
    std::vector<PhotoRef> p;
    for (int i = 0; i < 10; ++i) p.push_back(ref(root, ("w" + std::to_string(i) + ".ARW").c_str()));
    Log log;
    std::chrono::steady_clock::duration took{};
    {
        auto cache = std::make_unique<ThumbCache>(fs::path(), log.on_ready(), [&](const PhotoRef&) {
            {
                std::lock_guard lk(log.mu);
                ++log.makes;
            }
            std::this_thread::sleep_for(200ms);
            return solid(40, 30);
        }, ThumbCache::kMemoryBytes, 1);
        cache->want(p);
        std::this_thread::sleep_for(50ms);
        const auto t0 = std::chrono::steady_clock::now();
        cache.reset();
        took = std::chrono::steady_clock::now() - t0;
    }
    const double ms = std::chrono::duration<double, std::milli>(took).count();
    std::printf("teardown: %.0f ms, makes=%d\n", ms, log.makes);
    CHECK(ms < 1000.0);
    CHECK(log.makes <= 2);
    CHECK(log.ready.empty());   // the photo running at the destruction finished without on_ready
}

}  // namespace

// layers (plan 14b task 2, P14b-R2, R6): put_film replaces what get() gives, drop_film brings the embedded picture back, the film
// layer is an LRU of its own (the embedded layer is never touched by it, the newest film picture always stays), on_ready for each.
void check_layers() {
    const fs::path dir = L"C:\\layers";
    const PhotoRef a = ref(dir, "a.ARW"), b = ref(dir, "b.ARW"), c = ref(dir, "c.ARW");
    Log log;
    // the film layer holds two 10 x 10 pictures (400 bytes each)
    ThumbCache cache({}, log.on_ready(), [](const PhotoRef&) { return solid(40, 30); }, ThumbCache::kMemoryBytes, 1,
                     {}, 2 * 400 + 100);
    cache.want({a, b, c});
    CHECK(log.wait_ready(3));
    const size_t embedded_bytes = cache.memory_bytes();
    CHECK_EQ(cache.get(key(a))->width, 40);
    CHECK(!cache.has_film(key(a)));
    CHECK_EQ(cache.film_bytes(), size_t(0));

    size_t n = log.ready.size();
    cache.put_film(key(a), std::make_shared<const Thumb>(solid(10, 10)));
    CHECK(cache.has_film(key(a)));
    CHECK_EQ(cache.get(key(a))->width, 10);   // the film picture replaces the embedded one
    CHECK_EQ(cache.get(key(b))->width, 40);   // the others stay as they were
    CHECK_EQ(log.ready.size(), n + 1);
    CHECK_EQ(log.ready.back(), key(a));
    CHECK_EQ(cache.memory_bytes(), embedded_bytes);   // the embedded layer did not change
    CHECK_EQ(cache.film_bytes(), size_t(400));

    cache.put_film(key(a), std::make_shared<const Thumb>(solid(10, 10)));   // replaced, not added
    CHECK_EQ(cache.film_bytes(), size_t(400));

    cache.drop_film(key(a));
    CHECK(!cache.has_film(key(a)));
    CHECK_EQ(cache.get(key(a))->width, 40);   // the embedded picture again
    CHECK_EQ(cache.film_bytes(), size_t(0));
    n = log.ready.size();
    cache.drop_film(key(a));   // nothing to drop: nothing changed, no on_ready
    CHECK_EQ(log.ready.size(), n);

    // LRU: a, b fit; get(a) makes a the newest; c pushes b out (b is the oldest film picture)
    cache.put_film(key(a), std::make_shared<const Thumb>(solid(10, 10)));
    cache.put_film(key(b), std::make_shared<const Thumb>(solid(10, 10)));
    CHECK_EQ(cache.get(key(a))->width, 10);
    n = log.ready.size();
    cache.put_film(key(c), std::make_shared<const Thumb>(solid(10, 10)));
    CHECK(cache.has_film(key(a)));
    CHECK(!cache.has_film(key(b)));
    CHECK(cache.has_film(key(c)));
    CHECK_EQ(cache.get(key(b))->width, 40);   // never the embedded one that is evicted
    CHECK_EQ(cache.memory_bytes(), embedded_bytes);
    CHECK_EQ(log.ready.size(), n + 2);        // c's, and b's: its picture changed back
    // one picture over the capacity alone stays (the newest always)
    cache.put_film(key(a), std::make_shared<const Thumb>(solid(30, 30)));
    CHECK(cache.has_film(key(a)));
    CHECK_EQ(cache.get(key(a))->width, 30);
    CHECK_EQ(ThumbCache::kFilmMemoryBytes, size_t(128) << 20);
}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: test_app_thumbs <folder under the build tree> [CC0 samples folder]\n");
        return 2;
    }
    const fs::path root = argv[1];
    fs::create_directories(root);
    check_order(root);
    check_running(root);
    check_throwing_callback(root);
    check_memory(root);
    check_disk(root);
    check_parallel(root, argc > 2 ? fs::path(argv[2]) : fs::path());
    check_teardown(root);
    check_layers();
    std::error_code ec;
    fs::remove(root, ec);   // only when empty
    return check_result();
}
