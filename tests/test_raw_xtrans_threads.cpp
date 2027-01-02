// raw_xtrans_threads (plan 17 task 4c, owner 2026-12-05): LibRaw's X-Trans demosaic gives the same bits with every thread count.
// decode_as_shot of the Fujifilm X-T5 (CC0 samples) and the six X-Trans RAFs of the Fujifilm samples (the GFX 50S is Bayer), hashed
// with FNV-1a 64 as raw_decode_hashes does: once on one thread, then three times on the default thread count. Every hash equals the
// row recorded on one thread with the unpatched LibRaw (its sequential tile order, which rawpy follows too).
// Plan 37 task 4: the same rows from the graphics card (engine/xtrans.cpp), four photos at once too.
// argv: <CC0 samples dir> <Fujifilm samples dir> [--record]   (--record: one thread, prints the rows, compares nothing)
#include "check.hpp"
#include "engine/xtrans.hpp"
#include "raw/raw_decode.hpp"

#include <omp.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using namespace otaru::raw;

namespace {
struct Row { int dir; const char* name; uint64_t rgb; };
// dir 0: CC0 samples, 1: Fujifilm samples. Recorded with --record (one thread) on the unpatched LibRaw (feb8414).
const Row kTable[] = {
    {0, "Fujifilm_X-T5_14bit_14bit_compressed_32.RAF", 0x0FE814B3CFE8A301ull},
    {1, "Fujifilm_X-T1_14bit_uncompressed_32.RAF", 0xC29DEC446DE8FA7Cull},
    {1, "Fujifilm_X-T2_14bit_compressed_32.RAF", 0xD45F2F39DDC0AFEEull},
    {1, "Fujifilm_X-T4_14bit_lossless_compressed_32.RAF", 0xEB09C02C502113F6ull},
    {1, "Fujifilm_X-T4_14bit_compressed_32.RAF", 0x6F6ABC19D97F8640ull},
    {1, "Fujifilm_X-H2S_14bit_compressed_32.RAF", 0xF0852ADEA2908330ull},
    {1, "Fujifilm_X-H2_14bit_compressed_32.RAF", 0xE4F276A6CD02E7C7ull},
};

std::atomic<int> on_card{0};
bool counted(const otaru::XtransJob& job) noexcept {
    const bool done = otaru::xtrans_on_card(job);
    on_card += done;
    return done;
}

uint64_t decode_hash(const fs::path& path, int threads) {
    omp_set_num_threads(threads);
    const auto t0 = std::chrono::steady_clock::now();
    const LinearImage img = decode_as_shot(path);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    uint64_t h = 1469598103934665603ull;
    auto bytes = [&h](const void* p, size_t n) {
        const auto* b = static_cast<const uint8_t*>(p);
        for (size_t i = 0; i < n; ++i) h = (h ^ b[i]) * 1099511628211ull;
    };
    bytes(&img.width, sizeof img.width);
    bytes(&img.height, sizeof img.height);
    const std::vector<float> floats = aces_floats(img);
    bytes(floats.data(), floats.size() * sizeof(float));
    std::printf("  %2d thread(s) %8.0f ms  0x%016llX\n", threads, ms, static_cast<unsigned long long>(h));
    std::fflush(stdout);
    return h;
}
}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: test_raw_xtrans_threads <CC0 samples dir> <Fujifilm samples dir> [--record]\n");
        return 2;
    }
    otaru::xtrans_card = nullptr;   // the CPU first
    const bool record = argc > 3 && std::strcmp(argv[3], "--record") == 0;
    const int many = omp_get_max_threads();
    std::printf("default thread count %d\n", many);
    if (!record) CHECK(many > 1);   // OMP_NUM_THREADS=1 would test nothing
    for (const Row& r : kTable) {
        const fs::path path = fs::path(argv[1 + r.dir]) / r.name;
        std::printf("%s\n", r.name);
        const uint64_t one = decode_hash(path, 1);
        if (record) {
            std::printf("ROW {%d, \"%s\", 0x%016llXull},\n", r.dir, r.name, static_cast<unsigned long long>(one));
            continue;
        }
        CHECK(one == r.rgb);
        for (int i = 0; i < 3; ++i) CHECK(decode_hash(path, many) == r.rgb);
    }
    omp_set_num_threads(many);
    if (record) return check_result();
    std::printf("on the graphics card\n");
    otaru::xtrans_card = counted;
    int photos = 0;
    for (const Row& r : kTable) {
        for (int i = 0; i < 2; ++i, ++photos) CHECK(decode_hash(fs::path(argv[1 + r.dir]) / r.name, many) == r.rgb);
    }
    {   // as a batch export does
        std::vector<std::jthread> four;
        for (int t = 0; t < 4; ++t, ++photos) four.emplace_back([&, t] { CHECK(decode_hash(fs::path(argv[1 + kTable[t].dir]) / kTable[t].name, 2) == kTable[t].rgb); });
    }
    std::printf("%d of %d photos on the card\n", on_card.load(), photos);
    CHECK_EQ(on_card.load(), photos);
    return check_result();
}
