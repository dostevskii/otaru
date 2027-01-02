// P6-R6: monitor ICC lookup, colour mode and the 65^3 sRGB-to-monitor LUT. P9-R28: the UI's primaries matrix.
#ifdef _WIN32   // the profile lookup and the LUT through mscms are Windows'; a Mac matches the colours itself
#include <windows.h>
#include <icm.h>
#endif

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "check.hpp"
#ifdef _WIN32
#include "display/display_color_win.hpp"
#else
#include "display/display_color.hpp"
#endif
#include "display_metrics.hpp"
#include "export/icc.hpp"

using namespace otaru::display;

namespace {

#ifdef _WIN32
std::filesystem::path srgb_profile() {
    wchar_t buf[MAX_PATH];
    DWORD n = sizeof buf;
    if (!GetStandardColorSpaceProfileW(nullptr, 0x73524742 /* LCS_sRGB */, buf, &n)) return {};
    std::filesystem::path p = buf;
    if (p.is_relative()) {
        wchar_t dir[MAX_PATH];
        DWORD sz = sizeof dir;
        GetColorDirectoryW(nullptr, dir, &sz);
        p = std::filesystem::path(dir) / p;
    }
    return p;
}

// Per-colour mscms transform sRGB -> monitor (the reference the LUT is measured against), 16 bits in and out.
std::vector<float> exact_transform(const std::filesystem::path& monitor, const std::vector<float>& in) {
    auto open = [](const std::filesystem::path& p) {
        std::wstring w = p.wstring();
        PROFILE pr{PROFILE_FILENAME, PVOID(w.c_str()), DWORD((w.size() + 1) * sizeof(wchar_t))};
        return OpenColorProfileW(&pr, PROFILE_READ, FILE_SHARE_READ, OPEN_EXISTING);
    };
    HPROFILE hp[2] = {open(srgb_profile()), open(monitor)};
    DWORD intents[2] = {INTENT_RELATIVE_COLORIMETRIC, INTENT_RELATIVE_COLORIMETRIC};
    HTRANSFORM t = CreateMultiProfileTransform(hp, 2, intents, 2, BEST_MODE, INDEX_DONT_CARE);
    CHECK(t != nullptr);
    size_t n = in.size() / 3;
    std::vector<COLOR> a(n), b(n);
    for (size_t i = 0; i < n; ++i)
        a[i].rgb = {WORD(in[3 * i] * 65535.f), WORD(in[3 * i + 1] * 65535.f), WORD(in[3 * i + 2] * 65535.f)};
    CHECK(TranslateColors(t, a.data(), DWORD(n), COLOR_RGB, b.data(), COLOR_RGB));
    std::vector<float> out(in.size());
    for (size_t i = 0; i < n; ++i) {
        out[3 * i] = b[i].rgb.red / 65535.f;
        out[3 * i + 1] = b[i].rgb.green / 65535.f;
        out[3 * i + 2] = b[i].rgb.blue / 65535.f;
    }
    DeleteColorTransform(t);
    CloseColorProfile(hp[0]);
    CloseColorProfile(hp[1]);
    return out;
}
#endif

void test_identity_lut() {
    DisplayLut lut = identity_lut(65);
    CHECK_EQ(lut.n, 65);
    CHECK_EQ(lut.rgba.size(), size_t(65) * 65 * 65 * 4);
    std::mt19937 rng(1);
    std::uniform_real_distribution<float> U(0.f, 1.f);
    float worst = 0;
    for (int i = 0; i < 2000; ++i) {
        std::array<float, 3> c{U(rng), U(rng), U(rng)}, o = lut_lookup(lut, c);
        for (int k = 0; k < 3; ++k) worst = std::max(worst, std::fabs(o[k] - c[k]));
    }
    std::array<float, 3> hi = lut_lookup(lut, {2.f, -1.f, 1.f});   // inputs are clamped
    CHECK(worst <= 1e-6f);
    CHECK_NEAR(hi[0], 1.f, 1e-6f);
    CHECK_NEAR(hi[1], 0.f, 1e-6f);
    CHECK_NEAR(hi[2], 1.f, 1e-6f);
    // red fastest: node (1,0,0) holds red 1/64; (0,1,0) holds green 1/64; (0,0,1) holds blue 1/64
    CHECK_NEAR(lut.rgba[4 * 1 + 0], 1.f / 64.f, 1e-7f);
    CHECK_NEAR(lut.rgba[4 * 65 + 1], 1.f / 64.f, 1e-7f);
    CHECK_NEAR(lut.rgba[4 * 65 * 65 + 2], 1.f / 64.f, 1e-7f);
}

#ifdef _WIN32
void test_srgb_destination_is_identity() {
    DisplayLut lut = build_display_lut(srgb_profile());
    CHECK_EQ(lut.n, 65);
    DisplayLut id = identity_lut(65);
    // mscms' own sRGB->sRGB round trip is off by up to ~276/65535 at every intent; the check catches wiring mistakes
    // (axis order, layout, wrong profile or intent), which are tens of code values, and the swapchain is 8-bit.
    float worst = 0;
    double sum = 0;
    size_t cnt = 0;
    for (size_t i = 0; i < id.rgba.size(); ++i)
        if (i % 4 != 3) {
            float d = std::fabs(lut.rgba[i] - id.rgba[i]);
            worst = std::max(worst, d);
            sum += d;
            ++cnt;
        }
    std::printf("sRGB->sRGB LUT |node - identity|: max %.1f mean %.1f (x 1/65535)\n", worst * 65535.0, sum / double(cnt) * 65535.0);
    CHECK(worst <= 1.5f / 255.f);
}

void test_monitor_accuracy() {
    HMONITOR mon = MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
    std::filesystem::path profile = monitor_profile(mon);
    ColorMode mode = monitor_color_mode(mon);
    std::printf("primary monitor profile: %s\ncolour mode: %s\n", profile.empty() ? "(none)" : profile.filename().string().c_str(),
                mode == ColorMode::Hdr ? "Hdr" : mode == ColorMode::AutoColor ? "AutoColor" : "Sdr");
    if (profile.empty()) {
        std::printf("no monitor profile: accuracy part skipped\n");
        return;
    }
    dm::MtxModel model(profile);
    if (!model.ok) {
        std::printf("monitor profile has no matrix/TRC curv tags: accuracy part skipped\n");
        return;
    }
    // P9-R28: what the UI thread pays to build the thumbnails' LUT (the canvas's, 65^3) for this monitor.
    const auto t0 = std::chrono::steady_clock::now();
    DisplayLut lut = build_display_lut(profile);
    std::printf("build_display_lut(monitor profile, 65): %.1f ms\n",
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());

    std::mt19937 rng(12345);
    std::uniform_real_distribution<float> U(0.f, 1.f);
    const size_t nr = 20000, ng = 1024, ns = nr + ng;
    std::vector<float> in(ns * 3);
    for (size_t i = 0; i < nr * 3; ++i) in[i] = U(rng);
    for (size_t i = 0; i < ng; ++i) in[3 * (nr + i)] = in[3 * (nr + i) + 1] = in[3 * (nr + i) + 2] = float(i) / float(ng - 1);
    for (auto& v : in) v = std::floor(v * 65535.f + 0.5f) / 65535.f;   // exactly 16-bit
    std::vector<float> exact = exact_transform(profile, in);

    std::vector<double> d(ns), dgrey;
    for (size_t i = 0; i < ns; ++i) {
        std::array<float, 3> o = lut_lookup(lut, {in[3 * i], in[3 * i + 1], in[3 * i + 2]});
        double a[3], b[3];
        model.to_lab(exact.data() + 3 * i, a);
        model.to_lab(o.data(), b);
        d[i] = dm::de2000(a, b);
        if (i >= nr) dgrey.push_back(d[i]);
    }
    dm::Stats s = dm::stats(d), g = dm::stats(dgrey);
    std::printf("LUT vs mscms per colour, dE2000: all mean %.4f p99 %.4f max %.4f; greys mean %.4f p99 %.4f max %.4f\n", s.mean, s.p99,
                s.max, g.mean, g.p99, g.max);
    CHECK(s.mean <= 0.03);
    CHECK(s.p99 <= 0.2);
}
#endif

// P9-R28 (research 2026-11-19): the LG Ultra HD's primaries (rXYZ, gXYZ, bXYZ as columns, PCS D50), by number, and
// what Figma's desktop app drew (#0AC074 -> #5CBD78, measured) and the same transform computed for the other colours.
const otaru::Mat3 kLg{{{{0.5353, 0.2851, 0.1439}, {0.2447, 0.6924, 0.0629}, {0.0041, 0.0666, 0.7543}}}};
constexpr std::pair<uint32_t, uint32_t> kLgColours[] = {
    {0x0AC074, 0x5CBD78}, {0x282828, 0x282828}, {0xE1A95F, 0xD6AC66}, {0x989898, 0x989898},
    {0xD9584B, 0xC7624F}, {0x4A73D8, 0x5871D4}, {0xFFFFFF, 0xFFFFFF}, {0x000000, 0x000000}};

void test_ui_matrix_lg() {
    const otaru::Mat3 m = ui_matrix(kLg);
    for (const auto& [in, want] : kLgColours) {
        const uint32_t got = to_monitor(in, m);
        if (got != want) std::printf("to_monitor(LG) %06X -> %06X, want %06X\n", in, got, want);
        CHECK_EQ(got, want);
    }
}

uint32_t be32(const std::vector<uint8_t>& b, size_t at) {
    return uint32_t(b[at]) << 24 | uint32_t(b[at + 1]) << 16 | uint32_t(b[at + 2]) << 8 | b[at + 3];
}

// The tag table entry (its byte offset) of signature sig in an ICC profile's bytes.
size_t tag_entry(const std::vector<uint8_t>& icc, uint32_t sig) {
    for (uint32_t i = 0, n = be32(icc, 128); i < n; ++i)
        if (be32(icc, 132 + 12 * size_t(i)) == sig) return 132 + 12 * size_t(i);
    return 0;
}

void put32(std::vector<uint8_t>& b, size_t at, uint32_t v) {
    for (int k = 0; k < 4; ++k) b[at + size_t(k)] = uint8_t(v >> (24 - 8 * k));
}

void test_icc_primaries() {
    constexpr uint32_t kR = 0x7258595A, kG = 0x6758595A, kB = 0x6258595A;   // 'rXYZ', 'gXYZ', 'bXYZ'
    const std::vector<uint8_t> icc = otaru::icc_srgb_v2();
    // OTARU's own sRGB profile: identity within 5e-4 (coordinator ruling 2026-11-19: its rows sum to the PCS D50
    // 0.9642, 1, 0.8249, the ICC sRGB matrix's to 0.96422, 1, 0.82521; measured 3.45e-4 at [2][2]); the eight the same.
    const std::optional<otaru::Mat3> p = icc_primaries(icc);
    CHECK(p.has_value());
    if (p) {
        const otaru::Mat3 m = ui_matrix(*p);
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j) CHECK_NEAR(m.m[i][j], i == j ? 1.0 : 0.0, 5e-4);
        for (const auto& [in, want] : kLgColours) CHECK_EQ(to_monitor(in, m), in);
    }
    // Cut short: in the header, in the tag table, one byte before the furthest XYZ tag's 20 bytes end; that end is
    // enough.
    const size_t r = tag_entry(icc, kR), g = tag_entry(icc, kG), b = tag_entry(icc, kB);
    CHECK(r && g && b);
    if (!(r && g && b)) return;
    const size_t need = std::max({be32(icc, r + 4), be32(icc, g + 4), be32(icc, b + 4)}) + size_t(20);
    CHECK(need <= icc.size());
    for (const size_t len : {size_t(0), size_t(127), size_t(131), size_t(132 + 12), need - 1})
        CHECK(!icc_primaries(std::span<const uint8_t>(icc.data(), len)));
    CHECK(icc_primaries(std::span<const uint8_t>(icc.data(), need)).has_value());
    // No rXYZ tag (its signature renamed 'xXYZ').
    std::vector<uint8_t> x = icc;
    put32(x, r, 0x7858595A);
    CHECK(!icc_primaries(x));
    // gXYZ's data not of type 'XYZ ' ('curv').
    x = icc;
    put32(x, be32(icc, g + 4), 0x63757276);
    CHECK(!icc_primaries(x));
    // bXYZ's recorded size under 20 bytes.
    x = icc;
    put32(x, b + 8, 19);
    CHECK(!icc_primaries(x));
}

}  // namespace

int main() {
    try {
        test_identity_lut();
#ifdef _WIN32
        test_srgb_destination_is_identity();
        test_monitor_accuracy();
#endif
        test_ui_matrix_lg();
        test_icc_primaries();
    } catch (const std::exception& e) {
        std::cerr << "exception: " << e.what() << std::endl;
        return 1;
    }
    return check_result();
}
