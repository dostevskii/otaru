#pragma once
// The saved Standard Previews folder (plan 22 task 3, R95-3/R95-4): <catalog>/previews/standard/<2 hex>/
// <photo_key>_<tag>_<imgw>x<imgh>_<pw>x<ph>.jxl (lossless JPEG XL, libjxl; plan 22c R1), one file per photo, a limit (10 GiB unless set,
// plan 22c R3), pruned to 3/4 oldest-used first.
// Threads: every function may be called from any thread; writes run on the store's own one thread.
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

namespace otaru::app {

struct StandardPicture {   // a saved picture: upright 8-bit BGRA, sRGB-encoded (the canvas pass's bytes without the monitor LUT)
    int width = 0, height = 0;            // the file's: the Fit rectangle's size in device px
    int img_w = 0, img_h = 0;             // the Full output's size it was drawn for (the Preview job's rectangle)
    std::vector<uint8_t> bgra;
};

class StandardStore {   // <dir>\<2hex>\<photo_key>_<tag>_<imgw>x<imgh>_<pw>x<ph>.jxl; dir empty: a store that never has anything
public:
    static constexpr uint64_t kDefaultLimitBytes = 10ull << 30;   // plan 22c R3 (app.json standard_limit_gib, 1..20, default 10)
    static constexpr int kPruneEvery = 50;
    explicit StandardStore(std::filesystem::path dir, uint64_t limit = kDefaultLimitBytes);
    ~StandardStore();   // the pending write is finished, the thread joined
    StandardStore(const StandardStore&) = delete;
    StandardStore& operator=(const StandardStore&) = delete;
    // Any thread. nullopt: none, another tag, a size more than 2 px from (fit_w, fit_h), or unreadable or not the size in its name (such a
    // file is deleted).
    // A hit older than a day (last-write time = "last used") is touched.
    std::optional<StandardPicture> read(uint64_t photo_id, uint64_t tag, int fit_w, int fit_h);
    // Any thread, returns at once: the newest pending write replaces an older one not yet started (one writer thread). Writes the
    // file through a temp name + rename, then deletes the photo's other files; prune every kPruneEvery writes. A failure leaves nothing.
    void write_async(uint64_t photo_id, uint64_t tag, StandardPicture p);
    // Any thread, returns at once (R3): a smaller limit makes the writer thread cut the folder to 3/4 of it soon; a larger one deletes nothing.
    void set_limit(uint64_t bytes);
    uint64_t limit() const { return limit_.load(); }   // the limit now (tests)
    uint64_t bytes() const;                       // walks the folder
    std::filesystem::path find(uint64_t photo_id) const;   // tests: the photo's file or empty

private:
    struct Job {
        uint64_t photo_id, tag;
        StandardPicture pic;
    };
    void run();
    void write_now(Job& j);

    const std::filesystem::path dir_;
    std::atomic<uint64_t> limit_;
    std::mutex mu_;   // guards pending_, prune_ and stop_
    std::condition_variable cv_;
    std::optional<Job> pending_;
    bool prune_ = false;   // set_limit made the limit smaller: the writer prunes
    bool stop_ = false;
    int writes_ = 0;   // the writer thread's only
    std::thread thread_;   // last: started once everything above exists (empty dir: none)
};

}  // namespace otaru::app
