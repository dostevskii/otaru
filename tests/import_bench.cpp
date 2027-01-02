// import_bench (plan 27 task 5, R16, rule 18): import's copy against CopyFileExW (B0) and CopyFileExW + FlushFileBuffers (B1), 100 photos.
// Writes only under C:\tmp\otaru-import-bench\ and deletes only its own dst*\ folders there. `--src <folder>` reads that folder (read only)
// instead of the made-up 100 photos (the owner's H2; the controller never passes it). Prints "perf: ..." lines; run it in release.
#ifndef _WIN32   // the yardstick is CopyFileExW
#include <cstdio>
int main() {
    std::printf("import_bench: Windows only\n");
    return 0;
}
#else
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "app/import_copy.hpp"
#include "app/library.hpp"

using namespace otaru::app;
namespace fs = std::filesystem;

namespace {

const fs::path kBase = L"C:\\tmp\\otaru-import-bench";
const fs::path kSamples = L"C:\\tmp\\otaru-raw-samples";
constexpr int kPhotos = 100;

double ms_since(std::chrono::steady_clock::time_point t0) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

// The only delete in this file: a folder named dst* directly under kBase.
void wipe(const fs::path& dst) {
    if (dst.parent_path() != kBase || dst.filename().wstring().rfind(L"dst", 0) != 0) {
        std::printf("bench: refuses to delete %ls\n", dst.c_str());
        std::exit(2);
    }
    std::error_code ec;
    fs::remove_all(dst, ec);
}

std::vector<fs::path> make_source(const fs::path& root) {   // 100 files IMG_0001.<ext> from the CC0 samples, once
    std::vector<fs::path> samples;
    for (const auto& e : fs::directory_iterator(kSamples))
        if (e.is_regular_file() && is_photo_file(e.path())) samples.push_back(e.path());
    std::sort(samples.begin(), samples.end());
    if (samples.empty()) { std::printf("bench: no samples in %ls\n", kSamples.c_str()); std::exit(2); }
    fs::create_directories(root);
    std::vector<fs::path> out;
    for (int i = 0; i < kPhotos; ++i) {
        const fs::path& s = samples[size_t(i) % samples.size()];
        wchar_t name[32];
        std::swprintf(name, 32, L"IMG_%04d", i + 1);
        fs::path d = root / (std::wstring(name) + s.extension().wstring());
        if (!fs::exists(d)) fs::copy_file(s, d);
        out.push_back(d);
    }
    return out;
}

double run_b(const std::vector<fs::path>& src, const fs::path& dst, bool flush) {   // B0 (flush false), B1 (true)
    wipe(dst);
    fs::create_directories(dst);
    auto t0 = std::chrono::steady_clock::now();
    for (const auto& s : src) {
        fs::path d = dst / s.filename();
        if (!CopyFileExW(s.c_str(), d.c_str(), nullptr, nullptr, nullptr, COPY_FILE_FAIL_IF_EXISTS)) { std::printf("bench: CopyFileExW failed %lu\n", GetLastError()); std::exit(2); }
        if (flush) {
            HANDLE h = CreateFileW(d.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (h == INVALID_HANDLE_VALUE || !FlushFileBuffers(h)) { std::printf("bench: flush failed %lu\n", GetLastError()); std::exit(2); }
            CloseHandle(h);
        }
    }
    return ms_since(t0);
}

double run_i1(const std::vector<fs::path>& src, const fs::path& dst) {
    wipe(dst);
    fs::create_directories(dst);
    std::vector<PhotoRef> found;
    for (const auto& s : src) found.push_back(photo_ref(s));
    ImportOptions opt;
    opt.mode = ImportMode::Copy;
    opt.source = src.front().parent_path();
    opt.dest = dst;
    opt.organize = Organize::ByDate;
    // A fixed capture time keeps the header reads out of the copy time (I2 measures those).
    auto items = plan_import(found, opt, {}, [](const fs::path&) -> std::optional<int64_t> { return 1700000000000LL; });
    auto t0 = std::chrono::steady_clock::now();
    ImportResult r = run_import(items, opt, [](const ImportProgress&) { return true; });
    double ms = ms_since(t0);
    if (r.stop != ImportStop::Finished || r.copied != src.size() || !r.failed.empty()) { std::printf("bench: run_import did not finish (copied %zu)\n", r.copied); std::exit(2); }
    return ms;
}

double median(std::vector<double> v) { std::sort(v.begin(), v.end()); return v[v.size() / 2]; }

}  // namespace

int main(int argc, char** argv) {
    fs::path src_root = kBase / L"src" / L"DCIM" / L"100TEST";
    bool own_source = true;
    for (int i = 1; i + 1 < argc; ++i)
        if (std::string(argv[i]) == "--src") { src_root = fs::path(argv[i + 1]); own_source = false; }
    std::error_code ec;
    fs::create_directories(kBase, ec);
    if (!fs::equivalent(kBase, fs::path(L"C:\\tmp\\otaru-import-bench"), ec) || ec) { std::printf("bench: wrong folder\n"); return 2; }

    std::vector<fs::path> src;
    if (own_source) src = make_source(src_root);
    else for (const auto& e : fs::directory_iterator(src_root)) if (e.is_regular_file() && is_photo_file(e.path())) src.push_back(e.path());
    std::sort(src.begin(), src.end());
    std::printf("bench: %zu photos from %ls\n", src.size(), src_root.c_str());

    const fs::path d_b0 = kBase / L"dst_b0", d_b1 = kBase / L"dst_b1", d_i1 = kBase / L"dst_i1";
    std::vector<double> b0, b1, i1;
    const char* orders[3] = {"B0 B1 I1", "B1 I1 B0", "I1 B0 B1"};
    for (int lap = 0; lap < 3; ++lap) {
        for (const char* p = orders[lap]; *p; p += 3) {
            if (p[0] == 'B' && p[1] == '0') b0.push_back(run_b(src, d_b0, false));
            else if (p[0] == 'B') b1.push_back(run_b(src, d_b1, true));
            else i1.push_back(run_i1(src, d_i1));
            if (p[2] == '\0') break;
        }
        std::printf("lap %d (%s): b0=%.0f b1=%.0f i1=%.0f ms\n", lap + 1, orders[lap], b0.back(), b1.back(), i1.back());
    }
    wipe(d_b0); wipe(d_b1); wipe(d_i1);

    // I2: scan + plan (real header reads) against a made-up catalog of 1000 photos.
    std::vector<PhotoRef> catalog;
    for (int i = 0; i < 1000; ++i) { PhotoRef p; p.path = fs::path(L"C:\\tmp\\otaru-import-bench\\none") / (L"X" + std::to_wstring(i) + L".arw"); p.size = 1000 + i; p.mtime_ms = i; catalog.push_back(p); }
    ImportOptions opt;
    opt.mode = ImportMode::Copy;
    opt.organize = Organize::ByDate;   // M4: by date reads every header (the default is Into Selected Folder since H3)
    opt.source = src_root;
    opt.dest = kBase / L"dst_plan";
    std::atomic<bool> stop{false};
    auto t0 = std::chrono::steady_clock::now();
    auto found = scan_source(src_root, true, stop);
    auto items = plan_import(found, opt, catalog, [](const fs::path& f) { return capture_ms(f); });
    double plan_ms = ms_since(t0);

    double m0 = median(b0), m1 = median(b1), mi = median(i1);
    std::printf("perf: b0_ms=%.0f b1_ms=%.0f i1_ms=%.0f i1_over_b1=%.3f i1_over_b0=%.3f plan_ms=%.0f (items %zu)\n", m0, m1, mi, mi / m1, mi / m0, plan_ms, items.size());
    std::printf("perf: laps b0_ms=%.0f/%.0f/%.0f b1_ms=%.0f/%.0f/%.0f i1_ms=%.0f/%.0f/%.0f\n", b0[0], b0[1], b0[2], b1[0], b1[1], b1[2], i1[0], i1[1], i1[2]);
    if (mi / m1 > 1.6) { std::printf("bench: GATE FAILED i1_over_b1 > 1.6\n"); return 1; }
    return 0;
}
#endif
