#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <format>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "app/library.hpp"
#include "app/platform.hpp"
#include "app/selftest.hpp"
#include "app/selftest_util.hpp"
#include "app/thumbs.hpp"
#include "raw/raw_decode.hpp"

namespace otaru::app {

// --selftest-thumbfill <dir> --data-dir <d> (grid thumbnail measurement, owner 2026-12-07; a measurement, not a check). <dir>: DNGs
// without an embedded preview, so every thumbnail is LibRaw's half-size decode. A fresh ThumbCache (4 workers, disk cache under
// <d>\previews) is wished every photo; the gate around the decode is set by the environment variable OTARU_THUMBFILL:
//   4 (no gate: today) | 1 (one half-size decode at a time) | <MiB> (at most that many estimated MiB at once; one always runs)
// The estimate is (width/2) * (height/2) * OTARU_THUMBFILL_BPP (default 104) bytes.
// Prints fill_ms, peak_working_set_mib (and the one before the fill), the first 12 photos' ready times.
int selftest_thumbfill(const Options& o) {
    if (o.data_dir.empty()) {
        print_line("selftest-thumbfill: --data-dir missing", o.report);
        return 1;
    }
    const char* env = std::getenv("OTARU_THUMBFILL");
    const char* bpp_env = std::getenv("OTARU_THUMBFILL_BPP");
    const int mode = env ? std::atoi(env) : 4;
    const double bpp = bpp_env ? std::atof(bpp_env) : 104;
    const size_t budget = mode > 4 ? size_t(mode) << 20 : 0;
    std::vector<PhotoRef> photos = list_folder(normal_path(o.photo));
    if (photos.empty()) {
        print_line("selftest-thumbfill: no photos", o.report);
        return 1;
    }

    // The gate, on the worker threads
    std::mutex gm;
    std::condition_variable gcv;
    size_t used = 0;
    int running = 0;
    uint64_t next_ticket = 0, serving = 0;   // first come, first served: the first photos of the wish list are not overtaken
    const auto acquire = [&](size_t est) {
        std::unique_lock lk(gm);
        const uint64_t mine = next_ticket++;
        gcv.wait(lk, [&] {
            if (mode == 1) return serving == mine && running == 0;
            if (budget) return serving == mine && (running == 0 || used + est <= budget);
            return true;
        });
        ++serving;
        ++running;
        used += est;
        gcv.notify_all();
    };
    const auto release = [&](size_t est) {
        {
            std::lock_guard lk(gm);
            --running;
            used -= est;
        }
        gcv.notify_all();
    };
    std::mutex sm;
    int shape_w = 0, max_running_note = 0;
    const ThumbCache::Make make = [&](const PhotoRef& p) {
        size_t est = 0;
        if (budget) {
            const raw::RawInfo info = raw::read_info(p.path);
            est = size_t(double(info.width / 2) * double(info.height / 2) * bpp);
        }
        acquire(est);
        struct Rel {
            std::function<void()> f;
            ~Rel() { f(); }
        } rel{[&] { release(est); }};
        raw::Preview pv = raw::read_thumbnail(p.path, ThumbCache::kLongSide);
        {
            int now;
            {
                std::lock_guard lg(gm);   // running is gm's
                now = running;
            }
            std::lock_guard lk(sm);
            if (!shape_w) shape_w = pv.jpeg_width;
            max_running_note = std::max(max_running_note, now);
        }
        Thumb t;
        t.width = pv.width;
        t.height = pv.height;
        t.bgra = std::move(pv.bgra);
        return t;
    };

    // Is the first photo really the half-size path? read_preview throws when there is no JPEG at all.
    bool no_jpeg = false;
    try {
        raw::read_preview(photos[0].path);
    } catch (const raw::RawError&) {
        no_jpeg = true;
    }

    std::mutex rm;
    std::vector<std::pair<std::string, double>> ready;   // key, ms since want
    Clock::time_point t0{};
    ThumbCache cache(o.data_dir / L"previews", [&](const std::string& key) {
        std::lock_guard lk(rm);
        ready.emplace_back(key, ms_of(Clock::now() - t0));
    }, make);
    const double ws_before = peak_working_set_mib();
    t0 = Clock::now();
    cache.want(photos);
    const bool ok = pump_until(
        [&] {
            std::lock_guard lk(rm);
            return ready.size() >= photos.size();
        },
        Clock::now() + std::chrono::seconds(420));
    const double fill_ms = ms_of(Clock::now() - t0);
    const double ws = peak_working_set_mib();

    size_t errors = 0;
    std::vector<double> first;
    for (size_t i = 0; i < photos.size(); ++i) {
        const std::string key = photo_key(photos[i]);
        const auto t = cache.get(key);
        if (!t || !t->error.empty()) ++errors;
        if (i < 12)
            for (const auto& [k, ms] : ready)
                if (k == key) first.push_back(ms);
    }
    std::sort(first.begin(), first.end());
    std::string line = std::format(
        "selftest-thumbfill: mode={} photos={} done={} errors={} no_embedded_jpeg={} half_decode_width={} max_concurrent={} fill_ms={:.0f} "
        "peak_working_set_mib={:.1f} peak_before_fill_mib={:.1f} first12_ms=[",
        mode, photos.size(), ready.size(), errors, no_jpeg, shape_w, max_running_note, fill_ms, ws, ws_before);
    for (double ms : first) line += std::format(" {:.0f}", ms);
    line += std::format(" ] first12_median_ms={:.0f} first12_max_ms={:.0f}", first.empty() ? 0 : first[first.size() / 2],
                        first.empty() ? 0 : first.back());
    print_line(line, o.report);
    return ok && errors == 0 && no_jpeg ? 0 : 1;
}

}  // namespace otaru::app
