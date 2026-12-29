// app_film_thumbs: the film thumbnails' manager (plan 14b task 2, P14b-R2, R4, R5): edited photos only, disk and memory hits,
// render order, the open photo's route, may_run, changed(), failures, a lost answer (ruling T1-C2), teardown, the ae switch.
// Fake hooks (no GPU, no decode), a real ThumbCache (memory only) and a real FilmStore under the build tree.
// argv[1]: a scratch folder under the build tree; the test makes and removes everything under it.
#include <QCoreApplication>
#include <QObject>
#include <QStringList>
#include <QTimer>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "app/controls.hpp"
#include "app/data_guard.hpp"
#include "app/film_key.hpp"
#include "app/film_store.hpp"
#include "app/film_thumbs.hpp"
#include "app/library.hpp"
#include "tests/check.hpp"

using namespace otaru;
using namespace otaru::app;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace {

PhotoRef photo(size_t i) {
    return {fs::path(L"C:\\otaru-film-test") / (L"Photo_" + std::to_wstring(i) + L".ARW"), 24'000'000 + i,
            1'700'000'000'000 + int64_t(i)};
}
std::string pk(size_t i) { return photo_key(photo(i)); }

bool wait_until(const std::function<bool()>& f, std::chrono::milliseconds limit = 5s) {
    const auto end = Clock::now() + limit;
    while (Clock::now() < end) {
        if (f()) return true;
        std::this_thread::sleep_for(2ms);
    }
    return f();
}

struct Call {
    std::string pkey;
    uint64_t key = 0;
    bool ae = false, open = false;
    bool auto_exposure = false;
    double ae_ev = -1;
};

// Everything the manager touches, faked.
struct Rig {
    fs::path dir;
    std::mutex mu;
    std::map<std::string, std::optional<RenderSettings>> settings;   // by photo key; absent: not edited
    std::atomic<bool> ae{false}, may_run{true}, hold_decode{false};
    std::optional<PhotoRef> open;
    std::set<std::string> decode_null;
    std::atomic<int> decodes{0}, decoding{0}, max_decoding{0}, rendering{0}, max_rendering{0};
    std::atomic<int> settings_calls{0};
    std::atomic<int> open_calls{0}, block_open_call{0};   // the block_open_call-th open_photo() waits for release_open, then says "none"
    std::atomic<bool> release_open{true};
    std::atomic<int> post_nothing{0};   // the next n render hooks post nothing and say so (false)
    std::chrono::milliseconds decode_ms{5};
    std::map<std::string, std::chrono::milliseconds> slow_settings;   // settings_of sleeps this long (outside mu) for that photo: one worker is tied to it
    std::vector<Call> calls;
    std::vector<std::string> decoded, ready_keys;
    std::vector<Geometry> decode_geos;   // the geometry decode_reduced was given, in order (plan 15c task 3 fix round 1)
    std::unique_ptr<ThumbCache> cache;
    std::unique_ptr<FilmStore> store;
    std::unique_ptr<FilmThumbs> ft;

    explicit Rig(const fs::path& d, std::chrono::milliseconds lost_after = 30s, bool embedded = false,
                 uint64_t store_limit = FilmStore::kLimitBytes)
        : dir(d) {
        ThumbCache::Make make;
        if (embedded)
            make = [](const PhotoRef&) {
                Thumb t;
                t.width = t.height = 4;
                t.bgra.assign(4 * 4 * 4, 0xEE);
                return t;
            };
        cache = std::make_unique<ThumbCache>(
            fs::path(), [this](const std::string& k) { std::lock_guard lk(mu); ready_keys.push_back(k); }, make,
            ThumbCache::kMemoryBytes, embedded ? 1 : 0);
        store = std::make_unique<FilmStore>(dir / "film", store_limit);
        make_manager(lost_after);
    }
    void make_manager(std::chrono::milliseconds lost_after) {
        ft.reset();
        FilmThumbs::Hooks h;
        h.settings_of = [this](const PhotoRef& p) {
            ++settings_calls;
            std::chrono::milliseconds slow{0};
            {
                std::lock_guard lk(mu);
                const auto sit = slow_settings.find(photo_key(p));
                if (sit != slow_settings.end()) slow = sit->second;
            }
            if (slow.count() > 0) std::this_thread::sleep_for(slow);
            std::lock_guard lk(mu);
            const auto it = settings.find(photo_key(p));
            return it == settings.end() ? std::optional<RenderSettings>() : it->second;
        };
        h.ae = [this] { return ae.load(); };
        h.may_run = [this] { return may_run.load(); };
        h.open_photo = [this] {
            if (++open_calls == block_open_call) {
                for (int i = 0; i < 2500 && !release_open; ++i) std::this_thread::sleep_for(2ms);
                return std::optional<PhotoRef>();   // by now the photo is no longer the open one
            }
            std::lock_guard lk(mu);
            return open;
        };
        h.decode_reduced = [this](const PhotoRef& p, const Geometry& g, const LensCorrection&, const Transform&) -> std::shared_ptr<const LoadedPhoto> {
            const int n = ++decoding;
            for (int m = max_decoding; n > m && !max_decoding.compare_exchange_weak(m, n);) {
            }
            ++decodes;
            {
                std::lock_guard lk(mu);
                decoded.push_back(photo_key(p));
                decode_geos.push_back(g);
            }
            std::this_thread::sleep_for(decode_ms);
            for (int i = 0; i < 2500 && hold_decode; ++i) std::this_thread::sleep_for(2ms);
            --decoding;
            std::lock_guard lk(mu);
            if (decode_null.contains(photo_key(p))) return nullptr;
            return std::make_shared<const LoadedPhoto>();
        };
        h.render_open = [this](const PhotoRef& p, const RenderSettings& s, bool a, uint64_t k) {
            if (post_nothing > 0) return --post_nothing, false;
            posted(p, s, a, k, true);
            return true;
        };
        h.render_reduced = [this](const PhotoRef& p, const RenderSettings& s, bool a, uint64_t k,
                                  std::shared_ptr<const LoadedPhoto> r) {
            CHECK(r != nullptr);
            if (post_nothing > 0) return --post_nothing, false;
            posted(p, s, a, k, false);
            return true;
        };
        ft = std::make_unique<FilmThumbs>(*cache, *store, h, lost_after);
    }
    void posted(const PhotoRef& p, const RenderSettings& s, bool a, uint64_t k, bool open_route) {
        const int n = ++rendering;
        for (int m = max_rendering; n > m && !max_rendering.compare_exchange_weak(m, n);) {
        }
        std::lock_guard lk(mu);
        calls.push_back({photo_key(p), k, a, open_route, s.auto_exposure, s.ae_ev});
    }
    size_t ncalls() {
        std::lock_guard lk(mu);
        return calls.size();
    }
    Call call(size_t i) {
        std::lock_guard lk(mu);
        return calls.at(i);
    }
    size_t ndecoded() {
        std::lock_guard lk(mu);
        return decoded.size();
    }
    void edit(size_t i, double ev) {
        RenderSettings s = app_default_settings();
        s.grain_seed = grain_seed_of(photo(i));
        s.exposure_ev = ev;
        s.auto_exposure = false;   // a photo's own values; plan 25c: auto_exposure read (set by hand: byte 2), ae_ev never read
        s.ae_ev = 3.0;
        std::lock_guard lk(mu);
        settings[pk(i)] = s;
    }
    void unedit(size_t i) {
        std::lock_guard lk(mu);
        settings[pk(i)] = std::nullopt;
    }
    // The GPU thread's answer to calls[i]: an 8 x 8 picture of the grey v.
    void answer(size_t i, uint8_t v, bool failed = false) {
        const Call c = call(i);
        ThumbImage t;
        t.key = c.key;
        t.width = failed ? 0 : 8;
        t.height = failed ? 0 : 8;
        t.failed = failed;
        if (!failed) t.bgra.assign(8 * 8 * 4, v);
        --rendering;
        ft->on_thumb(t);
    }
    // Answers the next n calls, in the order they come, each with grey v0 + its number.
    bool answer_next(size_t n, uint8_t v0, size_t from = 0) {
        for (size_t i = from; i < from + n; ++i) {
            if (!wait_until([&] { return ncalls() > i; })) return false;
            answer(i, uint8_t(v0 + i - from));
        }
        return true;
    }
    int grey(size_t i) {   // the film layer's picture of photo i: its first byte, -1: none
        const auto t = cache->get(pk(i));
        return t && t->width == 8 ? t->bgra[0] : (t ? -2 : -1);
    }
    bool idle(std::chrono::milliseconds limit = 5s) { return wait_until([&] { return ft->pending() == 0; }, limit); }
};

std::vector<PhotoRef> photos(size_t from, size_t to) {
    std::vector<PhotoRef> v;
    for (size_t i = from; i < to; ++i) v.push_back(photo(i));
    return v;
}

void test_edited_only(const fs::path& d) {
    Rig r(d, 30s, true);
    for (size_t i = 0; i < 4; ++i) r.edit(i, 0.1 * double(i + 1));
    r.cache->want(photos(0, 10));   // the embedded pictures
    CHECK(wait_until([&] {
        for (size_t i = 0; i < 10; ++i)
            if (!r.cache->get(pk(i))) return false;
        return true;
    }));
    r.ft->want(photos(0, 10));
    CHECK(r.answer_next(4, 0x40));
    CHECK(r.idle());
    CHECK_EQ(r.ndecoded(), size_t(4));   // the 6 others never reach decode or render
    CHECK_EQ(r.ncalls(), size_t(4));
    for (size_t i = 0; i < 4; ++i) CHECK(r.grey(i) >= 0x40 && r.grey(i) <= 0x43);
    for (size_t i = 4; i < 10; ++i) {
        CHECK_EQ(r.grey(i), -2);   // still the embedded picture (4 x 4)
        CHECK(!r.cache->has_film(pk(i)));
    }
    CHECK_EQ(r.max_rendering.load(), 1);
    CHECK(r.max_decoding.load() <= 1);
}

// plan 15c task 3 fix round 1 (R10): a cropped photo that is not open is decoded WITH its geometry, so the reduction can give the crop the
// thumbnail's long side
void test_decode_gets_geometry(const fs::path& d) {
    Rig r(d, 30s, true);
    r.edit(0, 0.1);
    r.edit(1, 0.2);
    const Geometry crop{1, false, 3, 0.4, 0.5, 0.3, 0.4};
    {
        std::lock_guard lk(r.mu);
        r.settings[pk(0)]->geometry = crop;
    }
    r.ft->want(photos(0, 2));
    CHECK(r.answer_next(2, 0x40));
    CHECK(r.idle());
    std::lock_guard lk(r.mu);
    CHECK_EQ(r.decode_geos.size(), size_t(2));
    for (size_t i = 0; i < r.decoded.size() && i < r.decode_geos.size(); ++i)
        CHECK(r.decoded[i] == pk(0) ? r.decode_geos[i] == crop : r.decode_geos[i].identity());
}

uint64_t key_for(size_t i, double ev, int ae) {   // plan 25c: ae is thumb_exposure's byte (false 0, true 1)
    RenderSettings s = app_default_settings();
    s.grain_seed = grain_seed_of(photo(i));
    s.exposure_ev = ev;
    return film_key(photo_id(photo(i)), s, ae, engine_stamp());
}

void test_disk_and_memory_hit(const fs::path& d) {
    Rig r(d);
    r.edit(0, 0.5);
    Thumb t;
    t.width = 16;
    t.height = 12;
    t.bgra.assign(16 * 12 * 4, 0x80);
    r.store->write(key_for(0, 0.5, false), t);
    r.ft->want(photos(0, 1));
    CHECK(wait_until([&] { return r.cache->has_film(pk(0)); }));
    CHECK(r.idle());
    CHECK_EQ(r.decodes.load(), 0);
    CHECK_EQ(r.ncalls(), size_t(0));
    {
        std::lock_guard lk(r.mu);
        CHECK(std::find(r.ready_keys.begin(), r.ready_keys.end(), pk(0)) != r.ready_keys.end());
    }
    CHECK_EQ(r.cache->get(pk(0))->width, 16);
    // memory hit: the file gone, the key the same: nothing is read, decoded or rendered
    std::error_code ec;
    fs::remove(r.store->path_of(key_for(0, 0.5, false)), ec);
    r.ft->changed(photos(0, 1));
    r.ft->want(photos(0, 1));
    CHECK(r.idle());
    std::this_thread::sleep_for(100ms);
    CHECK_EQ(r.decodes.load(), 0);
    CHECK_EQ(r.ncalls(), size_t(0));
    CHECK(r.cache->has_film(pk(0)));
}

// plan 19 task 4: the try-lock requeue (P17c-R9) puts a photo back behind the others, so it can be decoded later than a photo behind it in
// want(). What goes out is the best-ranked READY job, not want() order: the tests wait until the photos they compare are all ready.
void test_order_and_drop(const fs::path& d) {
    {
        Rig r(d / "a");
        for (size_t i = 0; i < 4; ++i) r.edit(i, 0.1 * double(i + 1));
        r.ft->want(photos(0, 4));
        CHECK(wait_until([&] { return r.ncalls() >= 1; }));
        CHECK(wait_until([&] { return r.decodes.load() == 4 && r.decoding.load() == 0; }));
        std::this_thread::sleep_for(50ms);   // the other three are ready and wait for the GPU
        CHECK(r.answer_next(4, 0x10));
        CHECK(r.idle());
        // the first went out as soon as it was ready; the three ready ones in want() order
        std::set<std::string> seen;
        for (size_t i = 0; i < 4; ++i) seen.insert(r.call(i).pkey);
        CHECK_EQ(seen.size(), size_t(4));
        size_t last = 0;
        for (size_t i = 1; i < 4; ++i) {
            size_t idx = 99;
            for (size_t j = 0; j < 4; ++j)
                if (r.call(i).pkey == pk(j)) idx = j;
            CHECK(idx > last || i == 1);
            last = idx;
        }
        CHECK_EQ(r.max_rendering.load(), 1);
    }
    // a new want() drops what did not start; the one rendering finishes. With pk(4) tied up in settings_of (slow) or not.
    for (int slow = 0; slow < 2; ++slow) {
        Rig r(d / (slow ? "b_slow" : "b"));
        if (slow) r.slow_settings[pk(4)] = 400ms;
        for (size_t i = 0; i < 6; ++i) r.edit(i, 0.1 * double(i + 1));
        r.ft->want(photos(0, 6));
        CHECK(wait_until([&] { return r.ncalls() >= 1; }));
        std::this_thread::sleep_for(200ms);
        const std::string first = r.call(0).pkey;
        r.ft->want({photo(4), photo(5)});
        r.answer(0, 0x21);   // finishes
        CHECK(wait_until([&] { return r.ncalls() >= 2; }));
        r.answer(1, 0x22);
        CHECK(wait_until([&] { return r.ncalls() >= 3; }));
        r.answer(2, 0x23);
        CHECK(r.idle());
        std::this_thread::sleep_for(100ms);
        CHECK_EQ(r.ncalls(), size_t(3));
        // pk(4) and pk(5) both rendered after the first, in either order (the ready one goes first)
        CHECK((r.call(1).pkey == pk(4) && r.call(2).pkey == pk(5)) || (r.call(1).pkey == pk(5) && r.call(2).pkey == pk(4)));
        CHECK(r.cache->has_film(first));
        CHECK(r.cache->has_film(pk(4)) && r.cache->has_film(pk(5)));
    }
}

void test_open_route(const fs::path& d) {
    Rig r(d);
    r.decode_ms = 30ms;
    for (size_t i = 0; i < 8; ++i) r.edit(i, 0.1 * double(i + 1));
    r.open = photo(1);
    r.ft->want(photos(0, 8));
    CHECK(r.answer_next(8, 0x30));
    CHECK(r.idle());
    CHECK_EQ(r.ndecoded(), size_t(7));   // the open photo is not decoded
    bool open_seen = false;
    for (size_t i = 0; i < 8; ++i) {
        const Call c = r.call(i);
        if (c.pkey == pk(1)) {
            CHECK(c.open);
            open_seen = true;
        } else {
            CHECK(!c.open);
        }
    }
    CHECK(open_seen);
    CHECK_EQ(r.max_rendering.load(), 1);   // one render at once
    CHECK_EQ(r.max_decoding.load(), 1);    // plan 17c (P17c-R9): two workers, one full decode at a time
}

// Plan 17c task 5: a store hit never waits behind a decode.
void test_store_hit_during_decode(const fs::path& d) {
    Rig r(d);
    r.edit(0, 0.1);
    r.edit(1, 0.5);
    Thumb t;
    t.width = 16;
    t.height = 12;
    t.bgra.assign(16 * 12 * 4, 0x80);
    r.store->write(key_for(1, 0.5, false), t);
    r.hold_decode = true;
    r.ft->want(photos(0, 2));
    CHECK(wait_until([&] { return r.cache->has_film(pk(1)); }, 2s));
    CHECK_EQ(r.decodes.load(), 1);
    r.hold_decode = false;
    CHECK(r.answer_next(1, 0x70));
    CHECK(r.idle());
    CHECK(r.cache->has_film(pk(0)));
}

// Plan 17c final review I1: with the queue {decode, decode, hit} the hit does not wait for the first decode (the second worker
// must not sit on the decode lock holding the queue).
void test_hit_behind_two_decodes(const fs::path& d) {
    Rig r(d);
    r.edit(0, 0.1);
    r.edit(1, 0.2);
    r.edit(2, 0.5);
    Thumb t;
    t.width = 16;
    t.height = 12;
    t.bgra.assign(16 * 12 * 4, 0x80);
    r.store->write(key_for(2, 0.5, false), t);
    r.hold_decode = true;
    r.ft->want(photos(0, 3));
    CHECK(wait_until([&] { return r.cache->has_film(pk(2)); }, 2s));   // while the first decode is still held
    CHECK_EQ(r.decodes.load(), 1);
    r.hold_decode = false;
    CHECK(r.answer_next(2, 0x70));
    CHECK(r.idle());
    CHECK_EQ(r.max_decoding.load(), 1);
}

// Plan 17c task 5 (final review I2): the manager is closed while one decode is held and another photo waits: the second does not start.
void test_stop_while_waiting_decode(const fs::path& d) {
    Rig r(d);
    for (size_t i = 0; i < 3; ++i) r.edit(i, 0.1 * double(i + 1));
    r.hold_decode = true;
    r.ft->want(photos(0, 3));
    CHECK(wait_until([&] { return r.decoding.load() == 1; }));
    std::this_thread::sleep_for(150ms);   // the other worker has met the held decode
    const auto t0 = std::chrono::steady_clock::now();
    std::thread closer([&] { r.ft.reset(); });   // stop_ is set while the first decode is still held
    std::this_thread::sleep_for(100ms);
    r.hold_decode = false;
    closer.join();
    CHECK(std::chrono::steady_clock::now() - t0 < 6s);
    CHECK_EQ(r.decodes.load(), 1);
}

// Plan 17c final review M3: a worker that is past the store but whose photo leaves the wish list before the decode starts does
// not decode it, and the photo is not failed (asked again, it is decoded).
void test_decode_skipped_when_unwanted(const fs::path& d) {
    Rig r(d);
    r.edit(0, 0.1);
    r.release_open = false;
    r.block_open_call = 1;   // the first open_photo() (before the decode lock) waits
    r.ft->want(photos(0, 1));
    CHECK(wait_until([&] { return r.open_calls.load() >= 1; }));
    r.ft->want({});   // the photo left the wish list
    r.release_open = true;
    CHECK(r.idle());
    CHECK_EQ(r.decodes.load(), 0);
    r.ft->want(photos(0, 1));   // not failed: it is decoded now
    CHECK(r.answer_next(1, 0x40));
    CHECK_EQ(r.decodes.load(), 1);
    CHECK(r.idle());
}

void test_may_run(const fs::path& d) {
    Rig r(d);
    for (size_t i = 0; i < 3; ++i) r.edit(i, 0.1 * double(i + 1));
    r.may_run = false;
    r.ft->want(photos(0, 3));
    std::this_thread::sleep_for(250ms);
    CHECK_EQ(r.decodes.load(), 0);
    CHECK_EQ(r.ncalls(), size_t(0));
    r.may_run = true;   // it continues
    CHECK(r.answer_next(3, 0x50));
    CHECK(r.idle());
    // a started decode finishes; the render waits for may_run
    r.edit(5, 1.0);
    r.hold_decode = true;
    r.ft->want({photo(5)});
    CHECK(wait_until([&] { return r.decoding.load() == 1; }));
    r.may_run = false;
    r.hold_decode = false;
    std::this_thread::sleep_for(250ms);
    CHECK_EQ(r.decodes.load(), 4);
    CHECK_EQ(r.ncalls(), size_t(3));   // decoded, not posted
    r.may_run = true;
    CHECK(r.answer_next(1, 0x60, 3));
    CHECK(r.idle());
    CHECK(r.cache->has_film(pk(5)));
}

void test_changed_and_same_key(const fs::path& d) {
    Rig r(d);
    r.edit(0, 0.5);
    r.ft->want(photos(0, 1));
    CHECK(r.answer_next(1, 0x11));
    CHECK(wait_until([&] { return r.grey(0) == 0x11; }));
    // settings changed: a new key; the old picture stays until the new one arrives
    r.edit(0, 1.0);
    r.ft->changed(photos(0, 1));
    CHECK(wait_until([&] { return r.ncalls() == 2; }));
    CHECK(r.call(1).key != r.call(0).key);
    CHECK_EQ(r.grey(0), 0x11);
    r.answer(1, 0x22);
    CHECK_EQ(r.grey(0), 0x22);
    // changed again while the render is in flight: its answer is not put (the photo moved on), the new key is rendered
    r.edit(0, 1.5);
    r.ft->changed(photos(0, 1));
    CHECK(wait_until([&] { return r.ncalls() == 3; }));
    r.edit(0, 2.0);
    r.ft->changed(photos(0, 1));
    r.answer(2, 0x33);
    CHECK_EQ(r.grey(0), 0x22);
    CHECK(wait_until([&] { return r.ncalls() == 4; }));
    CHECK_EQ(r.call(3).key, key_for(0, 2.0, false));
    r.answer(3, 0x44);
    CHECK_EQ(r.grey(0), 0x44);
    CHECK(r.idle());
    // the same settings as before again (an undo): its file exists, the picture comes at once, no render
    r.edit(0, 1.0);
    r.ft->changed(photos(0, 1));
    CHECK(wait_until([&] { return std::abs(r.grey(0) - 0x22) <= 4; }));
    std::this_thread::sleep_for(100ms);
    CHECK_EQ(r.ncalls(), size_t(4));
    // not edited any more: the embedded picture again (none here), the files stay
    r.unedit(0);
    r.ft->changed(photos(0, 1));
    CHECK(wait_until([&] { return !r.cache->has_film(pk(0)); }));
    CHECK(r.cache->get(pk(0)) == nullptr);
    CHECK(fs::exists(r.store->path_of(r.call(1).key)));
    CHECK(fs::exists(r.store->path_of(r.call(3).key)));
    CHECK(r.idle());
}

void test_failure(const fs::path& d) {
    Rig r(d);
    for (size_t i = 0; i < 4; ++i) r.edit(i, 0.1 * double(i + 1));
    r.decode_null.insert(pk(1));
    r.ft->want(photos(0, 3));
    CHECK(r.answer_next(2, 0x70));
    CHECK(r.idle());
    CHECK_EQ(r.decodes.load(), 3);
    CHECK(!r.cache->has_film(pk(1)));
    r.ft->want(photos(0, 3));   // not retried
    std::this_thread::sleep_for(150ms);
    CHECK_EQ(r.decodes.load(), 3);
    CHECK_EQ(r.ncalls(), size_t(2));
    // a failed render
    r.ft->want({photo(3)});
    CHECK(wait_until([&] { return r.ncalls() == 3; }));
    r.answer(2, 0, true);
    CHECK(r.idle());
    r.ft->want({photo(3)});
    std::this_thread::sleep_for(150ms);
    CHECK_EQ(r.ncalls(), size_t(3));
    CHECK_EQ(r.decodes.load(), 4);
    // changed() lets it try again
    {
        std::lock_guard lk(r.mu);
        r.decode_null.clear();
    }
    r.ft->changed({photo(1), photo(3)});
    CHECK(r.answer_next(2, 0x80, 3));
    CHECK(r.idle());
    CHECK(r.cache->has_film(pk(1)));
    CHECK(r.cache->has_film(pk(3)));
}

void test_lifetime(const fs::path& d) {
    Rig r(d);
    r.decode_ms = 2ms;
    for (size_t i = 0; i < 500; ++i) r.edit(i, 0.001 * double(i + 1));
    r.ft->want(photos(0, 500));
    CHECK(wait_until([&] { return r.ncalls() >= 1; }));
    const auto t0 = Clock::now();
    r.ft.reset();
    CHECK(Clock::now() - t0 < 2s);
}

void test_ae(const fs::path& d) {
    Rig r(d);
    r.edit(0, 0.5);   // the photo's own auto_exposure false, ae_ev 3: never read
    r.ft->want(photos(0, 1));
    CHECK(wait_until([&] { return r.ncalls() == 1; }));
    const Call c0 = r.call(0);
    CHECK(!c0.ae);
    CHECK(!c0.auto_exposure);
    CHECK_EQ(c0.ae_ev, 0.0);
    CHECK_EQ(c0.key, key_for(0, 0.5, false));
    r.answer(0, 0x91);
    r.ae = true;   // the switch flips and everything is re-keyed
    r.ft->changed(photos(0, 1));
    CHECK(wait_until([&] { return r.ncalls() == 2; }));
    const Call c1 = r.call(1);
    CHECK(!c1.ae);   // plan 25c (P25c-R11): set by hand, not metered
    CHECK(c1.auto_exposure);
    CHECK_EQ(c1.ae_ev, 0.0);
    CHECK(c1.key != c0.key);
    CHECK_EQ(c1.key, key_for(0, 0.5, 2));
    r.answer(1, 0xA2);
    CHECK_EQ(r.grey(0), 0xA2);
    r.ae = false;   // back: that key's file exists
    r.ft->changed(photos(0, 1));
    CHECK(wait_until([&] { return std::abs(r.grey(0) - 0x91) <= 4; }));
    CHECK_EQ(r.ncalls(), size_t(2));
    // plan 25c (P25c-R11): an automatic photo follows the meter under the switch (byte 1); its stored ae_ev is never read
    {
        RenderSettings s = app_default_settings();
        s.grain_seed = grain_seed_of(photo(1));
        s.auto_exposure = true;
        s.ae_ev = 0.7;
        std::lock_guard lk(r.mu);
        r.settings[pk(1)] = s;
    }
    r.ae = true;
    r.ft->want(photos(1, 2));
    CHECK(wait_until([&] { return r.ncalls() >= 3; }));
    const Call c2 = r.call(2);
    CHECK_EQ(c2.pkey, pk(1));
    CHECK(c2.ae && c2.auto_exposure);
    CHECK_EQ(c2.ae_ev, 0.0);
    CHECK_EQ(c2.key, key_for(1, 0, 1));
}

void test_lost_answer(const fs::path& d) {
    {   // the open photo changed: the schedule dropped its Thumb, which never answers; it is made again by the other route
        Rig r(d / "a");
        r.edit(0, 0.5);
        r.edit(1, 0.7);
        r.open = photo(0);
        r.ft->want(photos(0, 2));
        CHECK(wait_until([&] { return r.ncalls() >= 1; }));
        CHECK(r.call(0).open);
        CHECK_EQ(r.call(0).pkey, pk(0));
        {
            std::lock_guard lk(r.mu);
            r.open = photo(1);
        }
        r.ft->open_changed();   // call 0 is never answered
        const auto end = Clock::now() + 5s;
        size_t answered = 1;
        while (Clock::now() < end && r.ft->pending() > 0) {
            if (r.ncalls() > answered) {
                r.answer(answered, uint8_t(0xB0 + answered));
                ++answered;
            }
            std::this_thread::sleep_for(2ms);
        }
        CHECK_EQ(r.ft->pending(), size_t(0));
        CHECK(r.cache->has_film(pk(0)));
        CHECK(r.cache->has_film(pk(1)));
        bool again = false;
        for (size_t i = 1; i < r.ncalls(); ++i)
            if (r.call(i).pkey == pk(0)) {
                again = true;
                CHECK(!r.call(i).open);
            }
        CHECK(again);
    }
    {   // no answer for too long: posted again (the schedule may have replaced it), a late answer of the first is ignored
        Rig r(d / "b", 120ms);
        r.edit(0, 0.5);
        r.edit(1, 0.7);
        r.ft->want(photos(0, 1));
        CHECK(wait_until([&] { return r.ncalls() >= 1; }));
        r.ft->want(photos(0, 2));   // the second waits behind the first
        CHECK(wait_until([&] { return r.ncalls() >= 2; }, 3s));
        CHECK_EQ(r.call(1).key, r.call(0).key);   // the first again
        r.answer(1, 0xC1);
        CHECK_EQ(r.grey(0), 0xC1);
        CHECK(wait_until([&] { return r.ncalls() >= 3; }));
        r.answer(2, 0xC2);
        CHECK(r.idle());
        CHECK_EQ(r.grey(1), 0xC2);
        const int g0 = r.grey(0), g1 = r.grey(1);
        r.answer(0, 0x77);   // a late answer to the first post: nobody waits for it any more
        CHECK_EQ(r.grey(0), g0);
        CHECK_EQ(r.grey(1), g1);
        CHECK(r.idle());
    }
}

// plan 14b task 3 review fix (a): dispatch() puts back or fails only the job it put in flight itself
void test_dispatch_clears_only_its_own(const fs::path& d) {
    Rig r(d);
    r.edit(0, 0.5);
    r.open = photo(0);
    r.block_open_call = 2;   // 1: process() sees the open photo; 2: dispatch() of the same job, held below
    r.release_open = false;
    r.ft->want(photos(0, 1));
    CHECK(wait_until([&] { return r.open_calls.load() >= 2; }));   // worker A: its job is in flight, not posted yet
    r.ft->open_changed();   // the open photo moved: that job is put back in the queue ...
    CHECK(wait_until([&] { return r.ncalls() == 1; }));   // ... and worker B posts it (the open photo is photo 0 again)
    r.release_open = true;   // A now finds "not the open photo": it must not touch B's job
    std::this_thread::sleep_for(300ms);
    CHECK_EQ(r.ncalls(), size_t(1));   // no second post of the same photo
    r.answer(0, 0x5A);
    CHECK(wait_until([&] { return r.grey(0) == 0x5A; }));   // B's job was still waited for
    CHECK(r.idle());
    CHECK_EQ(r.ncalls(), size_t(1));
}

// fix (b): a photo found not edited is not asked again by want() until changed()
void test_unedited_asked_once(const fs::path& d) {
    Rig r(d);
    r.ft->want(photos(0, 3));
    CHECK(r.idle());
    CHECK_EQ(r.settings_calls.load(), 3);
    for (int i = 0; i < 5; ++i) {   // scroll ticks
        r.ft->want(photos(0, 3));
        std::this_thread::sleep_for(20ms);
    }
    CHECK(r.idle());
    CHECK_EQ(r.settings_calls.load(), 3);
    r.edit(1, 0.4);   // edited now: told by changed()
    r.ft->changed({photo(1)});
    r.ft->want(photos(0, 3));
    CHECK(r.answer_next(1, 0x31));
    CHECK(r.idle());
    CHECK_EQ(r.call(0).pkey, pk(1));
    CHECK_EQ(r.settings_calls.load(), 4);   // only photo 1 was asked again
    CHECK_EQ(r.grey(1), 0x31);
}

// changed() of a whole group: the visible ones are rendered first; the others wait until they are wanted, and then get
// their new picture although an old one is shown (their key moved)
void test_batch_after_group(const fs::path& d) {
    Rig r(d);
    for (size_t i = 0; i < 6; ++i) r.edit(i, 0.1 * double(i + 1));
    r.ft->want(photos(0, 6));
    CHECK(r.answer_next(6, 0x10));
    CHECK(r.idle());
    r.may_run = false;
    for (size_t i = 0; i < 6; ++i) r.edit(i, 1.0 + 0.1 * double(i));
    r.ft->changed(photos(0, 6));
    r.ft->want(photos(4, 6));   // the cells in view
    r.may_run = true;
    CHECK(r.answer_next(2, 0x20, 6));   // one render at a time: the second is posted when the first is answered
    CHECK(r.idle());
    std::set<std::string> first{r.call(6).pkey, r.call(7).pkey};
    CHECK(first == std::set<std::string>({pk(4), pk(5)}));
    CHECK_EQ(r.ncalls(), size_t(8));   // nothing for the cells out of view
    r.ft->want(photos(0, 2));          // scrolled back
    CHECK(r.answer_next(2, 0x30, 8));
    CHECK(r.idle());
    CHECK_EQ(r.ncalls(), size_t(10));
    for (size_t i : {size_t(8), size_t(9)}) {
        const Call c = r.call(i);
        const size_t n = c.pkey == pk(0) ? 0 : 1;
        CHECK_EQ(c.key, key_for(n, 1.0 + 0.1 * double(n), false));
    }
}

// the window's settle: edits at 0, 100 and 200 ms restart one 300 ms single shot; one changed() at 500 ms
void test_settle(const fs::path& d) {
    Rig r(d);
    r.edit(0, 0.5);
    r.ft->want(photos(0, 1));
    CHECK(r.answer_next(1, 0x41));
    CHECK(r.idle());
    QTimer settle;
    settle.setSingleShot(true);
    settle.setInterval(300);
    int fired = 0;
    QObject::connect(&settle, &QTimer::timeout, [&] {
        ++fired;
        r.ft->changed({photo(0)});
    });
    const auto spin = [](std::chrono::milliseconds t) {
        const auto end = Clock::now() + t;
        while (Clock::now() < end) {
            QCoreApplication::processEvents();
            std::this_thread::sleep_for(1ms);
        }
    };
    settle.start();   // t = 0
    spin(100ms);
    r.edit(0, 0.6);
    settle.start();   // 100
    spin(100ms);
    r.edit(0, 0.7);
    settle.start();   // 200
    spin(200ms);        // 400: still quiet
    CHECK_EQ(fired, 0);
    CHECK_EQ(r.ncalls(), size_t(1));
    spin(250ms);        // 650: fired once, at about 500
    CHECK_EQ(fired, 1);
    CHECK(r.answer_next(1, 0x42, 1));
    CHECK_EQ(r.call(1).key, key_for(0, 0.7, false));   // the settled value, never the 0.6 between
    CHECK(r.idle());
}

// the catalog's end: FilmThumbs destroyed with a render in flight; the answer arrives later and finds no manager (the window
// checks film_ before on_thumb); a new manager over the same cache starts clean
void test_catalog_switch(const fs::path& d) {
    Rig r(d);
    for (size_t i = 0; i < 5; ++i) r.edit(i, 0.1 * double(i + 1));
    r.ft->want(photos(0, 5));
    CHECK(wait_until([&] { return r.ncalls() >= 1; }));
    const Call c = r.call(0);
    const auto t0 = Clock::now();
    r.ft.reset();
    CHECK(Clock::now() - t0 < 2s);
    ThumbImage late;
    late.key = c.key;
    late.width = late.height = 8;
    late.bgra.assign(8 * 8 * 4, 0x77);
    if (r.ft) r.ft->on_thumb(late);   // as MainWindow's queued call: film_ is null, nothing happens
    CHECK(!r.cache->has_film(c.pkey));
    r.make_manager(30s);
    size_t n = 0;
    while (pk(n) != c.pkey) ++n;
    r.ft->want(photos(n, n + 1));
    CHECK(wait_until([&] { return r.ncalls() >= 2; }));
    CHECK_EQ(r.call(1).pkey, c.pkey);   // the new manager knows nothing of the old one's job
    r.answer(1, 0x66);
    CHECK_EQ(r.grey(n), 0x66);
}

// M2: a render hook that posts nothing (returns false) does not hold the one in-flight slot: the job goes back, no photo fails
void test_post_nothing(const fs::path& d) {
    {   // the reduced route
        Rig r(d / "a", 30s);   // lost_after 30 s: only the hook's answer can free the slot
        r.edit(0, 0.5);
        r.edit(1, 0.7);
        r.post_nothing = 2;
        r.ft->want(photos(0, 2));
        CHECK(r.answer_next(2, 0x51));
        CHECK(r.idle());
        CHECK(r.cache->has_film(pk(0)) && r.cache->has_film(pk(1)));
        CHECK_EQ(r.post_nothing.load(), 0);
    }
    {   // the open route
        Rig r(d / "b", 30s);
        r.edit(0, 0.5);
        r.open = photo(0);
        r.post_nothing = 1;
        r.ft->want(photos(0, 1));
        CHECK(r.answer_next(1, 0x52));
        CHECK(r.idle());
        CHECK(r.cache->has_film(pk(0)));
    }
}

// M1 (fix c): write(.., false) never prunes; FilmThumbs prunes on a worker after kPruneEvery answers
void test_prune_off_the_ui_thread(const fs::path& d) {
    const uint64_t limit = 4096;
    {
        FilmStore st(d / "direct", limit);
        Thumb t;
        t.width = t.height = 8;
        t.bgra.assign(8 * 8 * 4, 0x40);
        for (int i = 0; i < FilmStore::kPruneEvery + 5; ++i) {
            t.bgra[0] = uint8_t(i);
            st.write(uint64_t(i + 1), t, false);
        }
        CHECK(st.bytes() > limit);   // 205 writes, not one prune
    }
    constexpr size_t n = size_t(FilmStore::kPruneEvery);
    Rig r(d / "thumbs", 30s, false, limit);
    for (size_t i = 0; i < n; ++i) r.edit(i, 0.001 * double(i + 1));
    r.ft->want(photos(0, n));
    CHECK(r.answer_next(n - 1, 0x10));   // the last photo is still waiting
    CHECK(r.store->bytes() > limit);   // kPruneEvery - 1 answers: not due yet
    CHECK(r.answer_next(1, 0x20, n - 1));
    CHECK(wait_until([&] { return r.store->bytes() <= limit * 3 / 4; }));   // a worker pruned
    CHECK(r.idle());
}

// Task 8a review I1: a decoded job that want() drops from ready_ (the photo left the wish) must not lose the photo's "changed" mark:
// when the photo comes back it is rendered again with its new key (before: its old picture stayed shown for good)
void test_dropped_ready_job_is_asked_again(const fs::path& d) {
    Rig r(d / "a", 30s);
    r.edit(0, 0.5);   // A
    r.edit(1, 0.7);   // B
    r.ft->want(photos(0, 1));
    CHECK(wait_until([&] { return r.ncalls() >= 1; }));
    const uint64_t old_key = r.call(0).key;
    r.answer(0, 0x30);   // A has its picture, current_ holds the old key
    r.ft->want(photos(1, 2));
    CHECK(wait_until([&] { return r.ncalls() >= 2; }));   // B in flight, not answered: nothing else can be posted
    CHECK_EQ(r.call(1).pkey, pk(1));
    r.edit(0, 0.9);   // A's settings change
    r.ft->changed(photos(0, 1));
    r.ft->want(photos(0, 2));
    CHECK(wait_until([&] { return r.ndecoded() >= 3 && r.ft->pending() == 2; }));   // A decoded and waiting in ready_, B in flight
    std::this_thread::sleep_for(50ms);
    r.ft->want(photos(2, 3));   // A leaves the wish: its decoded job is dropped
    r.answer(1, 0x31);          // B answered
    r.ft->want(photos(0, 1));   // A comes back
    CHECK(wait_until([&] {
        for (size_t i = 2; i < r.ncalls(); ++i)
            if (r.call(i).pkey == pk(0) && r.call(i).key != old_key) return true;
        return false;
    }));
}

// Final review I1: finish() used to erase the dirty mark, so a job requeued afterwards (open_changed, the open route's `!posted`
// or "no longer open") was dropped by the next want() and the photo kept its old picture for good. Now only a landed picture clears it.
void test_requeued_open_job_keeps_dirty(const fs::path& d) {
    Rig r(d, 30s);
    r.edit(0, 0.5);
    r.open = photo(0);
    r.ft->want(photos(0, 1));
    CHECK(wait_until([&] { return r.ncalls() >= 1; }));
    const uint64_t old_key = r.call(0).key;
    r.answer(0, 0x30);   // A has its picture P1 under the old key
    CHECK(r.idle());
    r.edit(0, 0.9);      // edited again
    r.ft->changed(photos(0, 1));
    CHECK(wait_until([&] { return r.ncalls() >= 2; }));   // the open-route job is in flight with the new key
    CHECK(r.call(1).open);
    CHECK(r.call(1).key != old_key);
    r.may_run = false;   // the gate shuts (the next photo is opening)
    {
        std::lock_guard lk(r.mu);
        r.open = photo(1);
    }
    r.ft->open_changed();   // the in-flight Thumb is lost: queued again
    r.ft->want(photos(0, 1));   // before the fix: A is dropped here (shown, current_ set, no dirty mark)
    --r.rendering;               // the lost job never answers
    r.may_run = true;
    CHECK(wait_until([&] { return r.ncalls() >= 3; }));   // asked again, now by the reduced route, with the new key
    CHECK_EQ(r.call(2).pkey, pk(0));
    CHECK_EQ(r.call(2).key, key_for(0, 0.9, false));
    r.answer(2, 0x31);
    CHECK_EQ(r.grey(0), 0x31);
}

// Final review I3: the ae switch (or the gamut) moves every key: all_changed() asks again for every picture held, whatever the
// source and whether it is shown, decoded and waiting, or in flight
void test_all_changed(const fs::path& d) {
    Rig r(d, 30s);
    r.edit(0, 0.5);
    r.edit(1, 0.7);
    r.ft->want(photos(0, 2));
    CHECK(wait_until([&] { return r.ncalls() >= 1; }));
    const size_t first = 0;
    r.answer(first, 0x40);   // one has its picture
    CHECK(wait_until([&] { return r.ncalls() >= 2; }));   // the other is in flight
    r.ft->want({});   // the photos are on no screen now (another source is open)
    r.ae = true;
    r.ft->all_changed();
    r.answer(1, 0x41);   // the old answer of the one in flight is dropped
    r.ft->want(photos(0, 2));   // back to the source
    CHECK(wait_until([&] { return r.ncalls() >= 3; }));   // one render at a time
    r.answer(2, 0x50);
    CHECK(wait_until([&] { return r.ncalls() >= 4; }));
    CHECK(r.call(2).auto_exposure && r.call(3).auto_exposure);   // plan 25c: under the switch; set by hand, so not metered (.ae)
    std::set<std::string> asked{r.call(2).pkey, r.call(3).pkey};
    CHECK(asked.contains(pk(0)) && asked.contains(pk(1)));
    r.answer(3, 0x51);
    CHECK(r.idle());
    CHECK(r.grey(0) >= 0x50 && r.grey(0) <= 0x51);
    CHECK(r.grey(1) >= 0x50 && r.grey(1) <= 0x51);
}

}  // namespace

// P14b-R5(d) + plan 14c: the gate is open only when none of the seven reasons holds
void test_film_gate() {
    CHECK(film_gate_open({}));
    using F = bool FilmGate::*;
    const F fields[] = {&FilmGate::slider_held,  &FilmGate::drag_waiting,  &FilmGate::export_waiting,    &FilmGate::load_waiting,
                        &FilmGate::library_busy, &FilmGate::index_busy,    &FilmGate::catalog_switching};
    for (const F f : fields) {
        FilmGate g{};
        g.*f = true;
        CHECK(!film_gate_open(g));
    }
    FilmGate all{true, true, true, true, true, true, true};
    CHECK(!film_gate_open(all));
}

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    const QStringList args = QCoreApplication::arguments();
    if (args.size() < 2) {
        std::fprintf(stderr, "usage: test_app_film_thumbs <scratch folder under the build tree>\n");
        return 2;
    }
    const fs::path t = normal_path(fs::path(args[1].toStdWString())), root = build_root();
    CHECK(data_dir_refusal(t, root, {}).empty());
    if (!data_dir_refusal(t, root, {}).empty()) return 1;
    std::error_code ec;
    fs::remove_all(t, ec);
    fs::create_directories(t);

    test_edited_only(t / "edited_only");
    test_decode_gets_geometry(t / "decode_geometry");
    test_disk_and_memory_hit(t / "hits");
    test_order_and_drop(t / "order");
    test_open_route(t / "open");
    test_store_hit_during_decode(t / "store_hit");
    test_hit_behind_two_decodes(t / "hit_two");
    test_stop_while_waiting_decode(t / "stop_wait");
    test_decode_skipped_when_unwanted(t / "unwanted");
    test_may_run(t / "may_run");
    test_changed_and_same_key(t / "changed");
    test_failure(t / "failure");
    test_lifetime(t / "life");
    test_ae(t / "ae");
    test_lost_answer(t / "lost");
    test_dispatch_clears_only_its_own(t / "own");
    test_unedited_asked_once(t / "unedited");
    test_batch_after_group(t / "batch");
    test_settle(t / "settle");
    test_catalog_switch(t / "switch");
    test_post_nothing(t / "nothing");
    test_prune_off_the_ui_thread(t / "prune");
    test_film_gate();
    test_dropped_ready_job_is_asked_again(t / "dropped");
    test_requeued_open_job_keeps_dirty(t / "requeued");
    test_all_changed(t / "all_changed");

    fs::remove_all(t, ec);
    return check_result();
}
