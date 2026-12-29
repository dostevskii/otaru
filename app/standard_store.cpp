#include "app/standard_store.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <exception>
#include <new>
#include <stdexcept>
#include <fstream>
#include <string>
#include <system_error>
#include <utility>

#include <jxl/decode_cxx.h>
#include <jxl/encode_cxx.h>
#include <jxl/thread_parallel_runner_cxx.h>

#include "app/film_key.hpp"
#include "app/film_store.hpp"

namespace otaru::app {
namespace fs = std::filesystem;

namespace {

// plan 22c (R1): lossless, four threads for a write and a read (a write during a drag must not take every core). Effort 1 (controller
// ruling 2026-12-15, G3): effort 2 to 6 hold about +126..131 MiB while encoding a Fit-size picture (+55 MiB at best with 128 px groups),
// over the 45 MiB gate; effort 1 (libjxl's fast lossless path) holds about +17 MiB, writes in about 9 ms, at about 86 % of the PNG's size
// (effort 5: 76 %). Measurements: build\t22c\exp\.
constexpr int kJxlEffort = 1;
constexpr size_t kJxlThreads = 4;

struct Parsed {
    uint64_t tag = 0;
    int img_w = 0, img_h = 0, w = 0, h = 0;
};

// <photo_hex>_<tag hex>_<iw>x<ih>_<pw>x<ph>.jxl (plan 22 task 6: lossless; JPEG 95 and 100 missed G1 on film grain; plan 22c: JPEG XL)
bool parse(const std::string& name, const std::string& photo_hex, Parsed& out) {
    if (name.size() < 34 || name.compare(0, 17, photo_hex + "_") != 0) return false;
    const std::string tag = name.substr(17, 16);
    if (name[33] != '_' || tag.find_first_not_of("0123456789abcdef") != std::string::npos) return false;
    int n = 0;
    if (std::sscanf(name.c_str() + 34, "%dx%d_%dx%d.jxl%n", &out.img_w, &out.img_h, &out.w, &out.h, &n) != 4 || n == 0) return false;
    out.tag = std::strtoull(tag.c_str(), nullptr, 16);
    return true;
}

// The file as B,G,R,A with A = 255; throws when it is not a whole JPEG XL of exactly w x h (the size in its name, R1).
std::vector<uint8_t> read_jxl(const fs::path& file, int w, int h) {
    std::ifstream f(file, std::ios::binary | std::ios::ate);
    if (!f) throw std::runtime_error("open");
    const std::streamoff size = f.tellg();
    if (size <= 0) throw std::runtime_error("empty");
    // final review fix: a lossless picture is never larger than its raw pixels plus headers; a bigger file under a valid name is broken
    // (read whole otherwise)
    if (w <= 0 || h <= 0 || uint64_t(size) > uint64_t(w) * uint64_t(h) * 4 + (64u << 10)) throw std::runtime_error("jxl too large");
    std::vector<uint8_t> data(static_cast<size_t>(size));
    if (!f.seekg(0) || !f.read(reinterpret_cast<char*>(data.data()), size)) throw std::runtime_error("read");
    const auto runner = JxlThreadParallelRunnerMake(nullptr, kJxlThreads);
    const auto dec = JxlDecoderMake(nullptr);
    if (!runner || !dec) throw std::bad_alloc();
    if (JxlDecoderSubscribeEvents(dec.get(), JXL_DEC_BASIC_INFO | JXL_DEC_FULL_IMAGE) != JXL_DEC_SUCCESS ||
        JxlDecoderSetKeepOrientation(dec.get(), JXL_TRUE) != JXL_DEC_SUCCESS ||   // the pixels as stored: the size check is on them
        JxlDecoderSetParallelRunner(dec.get(), JxlThreadParallelRunner, runner.get()) != JXL_DEC_SUCCESS ||
        JxlDecoderSetInput(dec.get(), data.data(), data.size()) != JXL_DEC_SUCCESS)
        throw std::runtime_error("jxl decoder");
    JxlDecoderCloseInput(dec.get());
    const JxlPixelFormat format{4, JXL_TYPE_UINT8, JXL_NATIVE_ENDIAN, 0};   // no alpha in the file: A comes out 255
    std::vector<uint8_t> px;
    bool done = false;
    for (;;) {
        switch (JxlDecoderProcessInput(dec.get())) {
        case JXL_DEC_BASIC_INFO: {
            JxlBasicInfo info;
            if (JxlDecoderGetBasicInfo(dec.get(), &info) != JXL_DEC_SUCCESS || info.xsize != uint32_t(w) || info.ysize != uint32_t(h))
                throw std::runtime_error("jxl size");
            break;
        }
        case JXL_DEC_NEED_IMAGE_OUT_BUFFER: {
            px.assign(size_t(w) * size_t(h) * 4, 0);
            size_t need = 0;
            if (JxlDecoderImageOutBufferSize(dec.get(), &format, &need) != JXL_DEC_SUCCESS || need != px.size() ||
                JxlDecoderSetImageOutBuffer(dec.get(), &format, px.data(), px.size()) != JXL_DEC_SUCCESS)
                throw std::runtime_error("jxl buffer");
            break;
        }
        case JXL_DEC_FULL_IMAGE:
            done = true;
            break;
        case JXL_DEC_SUCCESS:
            if (!done) throw std::runtime_error("jxl no image");
            for (size_t i = 0; i < px.size(); i += 4) std::swap(px[i], px[i + 2]);   // R,G,B,A to B,G,R,A
            return px;
        default:   // JXL_DEC_ERROR, or JXL_DEC_NEED_MORE_INPUT: the file is cut short
            throw std::runtime_error("jxl decode");
        }
    }
}

// B,G,R,A (A ignored) w x h to a lossless 8-bit RGB JPEG XL with the sRGB encoding (R1); px is turned into packed R,G,B in place
// (no second copy of the picture). Throws on a failure.
std::vector<uint8_t> encode_jxl(std::vector<uint8_t>& px, int w, int h) {
    const size_t n = size_t(w) * size_t(h);
    for (size_t i = 0; i < n; ++i) {   // pixel i's three bytes land at or before the four read for it, never on a later pixel's
        const uint8_t b = px[i * 4], g = px[i * 4 + 1], r = px[i * 4 + 2];
        px[i * 3] = r;
        px[i * 3 + 1] = g;
        px[i * 3 + 2] = b;
    }
    px.resize(n * 3);
    const auto runner = JxlThreadParallelRunnerMake(nullptr, kJxlThreads);
    const auto enc = JxlEncoderMake(nullptr);
    if (!runner || !enc) throw std::bad_alloc();
    JxlBasicInfo info;
    JxlEncoderInitBasicInfo(&info);
    info.xsize = uint32_t(w);
    info.ysize = uint32_t(h);
    info.bits_per_sample = 8;
    info.num_color_channels = 3;
    info.uses_original_profile = JXL_TRUE;   // lossless needs it
    JxlColorEncoding color;
    JxlColorEncodingSetToSRGB(&color, JXL_FALSE);
    const JxlPixelFormat format{3, JXL_TYPE_UINT8, JXL_NATIVE_ENDIAN, 0};
    if (JxlEncoderSetParallelRunner(enc.get(), JxlThreadParallelRunner, runner.get()) != JXL_ENC_SUCCESS ||
        JxlEncoderSetBasicInfo(enc.get(), &info) != JXL_ENC_SUCCESS || JxlEncoderSetColorEncoding(enc.get(), &color) != JXL_ENC_SUCCESS)
        throw std::runtime_error("jxl encoder");
    JxlEncoderFrameSettings* frame = JxlEncoderFrameSettingsCreate(enc.get(), nullptr);
    if (!frame || JxlEncoderSetFrameLossless(frame, JXL_TRUE) != JXL_ENC_SUCCESS || JxlEncoderSetFrameDistance(frame, 0.f) != JXL_ENC_SUCCESS ||
        JxlEncoderFrameSettingsSetOption(frame, JXL_ENC_FRAME_SETTING_EFFORT, kJxlEffort) != JXL_ENC_SUCCESS ||
        JxlEncoderAddImageFrame(frame, &format, px.data(), px.size()) != JXL_ENC_SUCCESS)
        throw std::runtime_error("jxl frame");
    JxlEncoderCloseInput(enc.get());
    std::vector<uint8_t> out(size_t(1) << 20);
    uint8_t* next = out.data();
    size_t avail = out.size();
    for (;;) {
        const JxlEncoderStatus s = JxlEncoderProcessOutput(enc.get(), &next, &avail);
        if (s == JXL_ENC_SUCCESS) break;
        if (s != JXL_ENC_NEED_MORE_OUTPUT) throw std::runtime_error("jxl encode");
        const size_t used = size_t(next - out.data());
        out.resize(out.size() * 2);
        next = out.data() + used;
        avail = out.size() - used;
    }
    out.resize(size_t(next - out.data()));
    return out;
}

fs::path folder_of(const fs::path& dir, const std::string& photo_hex) { return dir / photo_hex.substr(0, 2); }

// The photo's files: (path, parsed name). A temp file (.tmp) never matches.
std::vector<std::pair<fs::path, Parsed>> files_of(const fs::path& dir, uint64_t photo_id) {
    std::vector<std::pair<fs::path, Parsed>> v;
    const std::string hex = film_key_hex(photo_id);
    std::error_code ec;
    for (fs::directory_iterator it(folder_of(dir, hex), ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        Parsed p;
        if (parse(name, hex, p)) v.emplace_back(it->path(), p);
    }
    return v;
}

}  // namespace

StandardStore::StandardStore(fs::path dir, uint64_t limit) : dir_(std::move(dir)), limit_(limit) {
    if (!dir_.empty()) thread_ = std::thread([this] { run(); });
}

StandardStore::~StandardStore() {
    {
        std::lock_guard lk(mu_);
        stop_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

std::optional<StandardPicture> StandardStore::read(uint64_t photo_id, uint64_t tag, int fit_w, int fit_h) {
    if (dir_.empty()) return std::nullopt;
    for (const auto& [file, p] : files_of(dir_, photo_id)) {
        if (p.tag != tag || std::abs(p.w - fit_w) > 2 || std::abs(p.h - fit_h) > 2) continue;
        for (int attempt = 0;; ++attempt) {
            try {
                std::vector<uint8_t> px = read_jxl(file, p.w, p.h);
                std::error_code ec;
                const auto now = fs::file_time_type::clock::now();
                const auto used = fs::last_write_time(file, ec);
                if (!ec && now - used > std::chrono::hours(24)) fs::last_write_time(file, now, ec);
                StandardPicture out;
                out.width = p.w;
                out.height = p.h;
                out.img_w = p.img_w;
                out.img_h = p.img_h;
                out.bgra = std::move(px);
                return out;
            } catch (const std::bad_alloc&) {
                return std::nullopt;   // out of memory says nothing about the file
            } catch (const std::exception&) {
                if (attempt == 0) {   // the writer may be replacing it this moment: look once more before calling it broken
                    std::this_thread::sleep_for(std::chrono::milliseconds(20));
                    continue;
                }
                std::error_code ec;
                fs::remove(file, ec);   // a broken file: gone, made again
                return std::nullopt;
            }
        }
    }
    return std::nullopt;
}

void StandardStore::write_async(uint64_t photo_id, uint64_t tag, StandardPicture p) {
    if (dir_.empty()) return;
    {
        std::lock_guard lk(mu_);
        pending_ = Job{photo_id, tag, std::move(p)};   // an older one not yet started is dropped
    }
    cv_.notify_one();
}

void StandardStore::set_limit(uint64_t bytes) {
    const uint64_t old = limit_.exchange(bytes);
    if (dir_.empty() || bytes >= old) return;
    {
        std::lock_guard lk(mu_);
        prune_ = true;
    }
    cv_.notify_one();
}

void StandardStore::run() {
    // The store's start: stale temp files from a crash and plan 22's PNG files (R2) go, and a folder over its limit is cut to 3/4
    // (here, so the UI never waits)
    try {
        std::error_code ec, rm;
        if (!is_link(dir_))
            for (fs::recursive_directory_iterator it(dir_, ec), end; !ec && it != end; it.increment(ec)) {
                if (is_link(it->path())) it.disable_recursion_pending();
                else if (it->path().extension() == ".tmp" || it->path().extension() == ".png") fs::remove(it->path(), rm);
            }
        prune_cache(dir_, true, limit_.load(), ".jxl");
    } catch (...) {
    }
    for (;;) {
        std::optional<Job> j;
        bool prune = false;
        {
            std::unique_lock lk(mu_);
            cv_.wait(lk, [&] { return stop_ || pending_ || prune_; });
            if (!pending_ && !prune_) return;   // stop_ and nothing left
            j = std::move(pending_);
            pending_.reset();
            prune = std::exchange(prune_, false);
        }
        try {
            if (prune) prune_cache(dir_, true, limit_.load(), ".jxl");   // set_limit made it smaller (R3)
            if (j) write_now(*j);
        } catch (...) {   // a saved picture is only a speed-up: nothing is said, nothing is left
        }
    }
}

void StandardStore::write_now(Job& j) {
    static std::atomic<uint64_t> counter{0};
    if (j.pic.width <= 0 || j.pic.height <= 0 || j.pic.bgra.size() != size_t(j.pic.width) * size_t(j.pic.height) * 4) return;
    const std::string hex = film_key_hex(j.photo_id);
    const fs::path folder = folder_of(dir_, hex);
    std::error_code ec;
    fs::create_directories(folder, ec);
    if (ec) return;
    const fs::path file =
        folder / (hex + "_" + film_key_hex(j.tag) + "_" + std::to_string(j.pic.img_w) + "x" + std::to_string(j.pic.img_h) + "_" +
                  std::to_string(j.pic.width) + "x" + std::to_string(j.pic.height) + ".jxl");
    const fs::path tmp = folder / (hex + "." + std::to_string(counter.fetch_add(1)) + ".tmp");
    fs::remove(tmp, ec);   // a stale one from a crash must not fail this write
    try {
        std::vector<uint8_t> bytes;
        {
            std::vector<uint8_t> px = std::move(j.pic.bgra);   // the writer holds one copy, gone before the file is written
            bytes = encode_jxl(px, j.pic.width, j.pic.height);
        }
        {
            std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
            if (!f.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size())) || !f.flush()) throw std::runtime_error("write");
        }
        fs::rename(tmp, file, ec);   // replaces the same name made before
        if (ec) {
            fs::remove(tmp, ec);
            return;
        }
    } catch (const std::exception&) {
        fs::remove(tmp, ec);
        return;
    }
    for (const auto& [other, p] : files_of(dir_, j.photo_id))   // one file per photo
        if (other != file) fs::remove(other, ec);
    if (++writes_ % kPruneEvery == 0) prune_cache(dir_, true, limit_.load(), ".jxl");
}

uint64_t StandardStore::bytes() const {
    uint64_t sum = 0;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(dir_, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code e1, e2;
        if (is_link(it->path())) it.disable_recursion_pending();
        if (it->is_regular_file(e1) && it->path().extension() == ".jxl") {
            const auto size = it->file_size(e2);
            if (!e1 && !e2) sum += uint64_t(size);
        }
    }
    return sum;
}

fs::path StandardStore::find(uint64_t photo_id) const {
    if (dir_.empty()) return {};
    const auto v = files_of(dir_, photo_id);
    return v.empty() ? fs::path() : v.front().first;
}

}  // namespace otaru::app
