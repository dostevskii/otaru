// app_scopes (P8-R15): the scopes card's numbers, pure: which GPU pass a scope needs, SpektraLab's histogram as it is
// drawn, the clipping triangles, the waveform's brightness and picture. Counts made by hand; no window, no GPU.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstdint>
#include <utility>
#include <vector>

#include "app/scopes.hpp"
#include "app/theme.hpp"
#include "tests/check.hpp"

using namespace otaru;
using namespace otaru::app;
using display::ScopePass;

namespace {

void test_scope_pass() {
    for (const WaveMode m : {WaveMode::Luma, WaveMode::Rgb, WaveMode::Parade})
        CHECK(scope_pass(ScopeKind::Histogram, m) == ScopePass::Histogram);
    CHECK(scope_pass(ScopeKind::Waveform, WaveMode::Luma) == ScopePass::WaveLuma);
    CHECK(scope_pass(ScopeKind::Waveform, WaveMode::Rgb) == ScopePass::WaveRgb);
    CHECK(scope_pass(ScopeKind::Waveform, WaveMode::Parade) == ScopePass::WaveRgb);
    for (const WaveMode m : {WaveMode::Luma, WaveMode::Rgb, WaveMode::Parade})   // P15-R9
        CHECK(scope_pass(ScopeKind::Vector, m) == ScopePass::Vector);
}

void test_gaussian() {
    std::vector<float> spike(256, 0.f);
    spike[128] = 1;
    const auto span_of = [](const std::vector<float>& g) {   // first and last non-zero bin
        int first = -1, last = -1;
        for (int i = 0; i < int(g.size()); ++i)
            if (g[size_t(i)] != 0) {
                if (first < 0) first = i;
                last = i;
            }
        return std::pair{first, last};
    };
    const std::vector<float> fine = gaussian(spike, 1.2);
    CHECK_EQ(fine.size(), size_t(256));
    CHECK(span_of(fine) == std::pair(124, 132));
    double total = 0;
    for (const float v : fine) total += v;
    CHECK_NEAR(total, 1.0, 1e-6);
    CHECK(fine[127] == fine[129]);
    CHECK(span_of(gaussian(spike, 6)) == std::pair(109, 147));
    const std::vector<float> flat(256, 5.f);
    size_t off = 0;
    for (const float v : gaussian(flat, 1.2)) off += std::abs(v - 5.f) > 1e-6f;   // the ends held: no fall-off
    CHECK_EQ(off, size_t(0));
}

ScopeData histogram(uint32_t each, uint32_t samples) {
    ScopeData d;
    d.pass = ScopePass::Histogram;
    d.samples = samples;
    d.counts.assign(1024, each);
    return d;
}

void test_histogram_shape() {
    const ScopeData d = histogram(1000, 256000);
    const HistogramShape a = histogram_shape(d);
    CHECK_NEAR(a.top, 1050.f, 1e-3f);
    size_t off = 0;
    for (int c = 0; c < 4; ++c)
        for (int i = 6; i <= 249; ++i) off += std::abs(a.rows[size_t(c)][size_t(i)] - std::sqrt(1000.f / 1050.f)) > 1e-5f;
    CHECK_EQ(off, size_t(0));
    // The two bins at each end are left out before anything else.
    ScopeData ends = d;
    for (int c = 0; c < 4; ++c)
        for (const int i : {0, 1, 254, 255}) ends.counts[size_t(c * 256 + i)] = 1000000;
    const HistogramShape b = histogram_shape(ends);
    CHECK(b.rows == a.rows);
    CHECK(b.top == a.top);
    // Owner 2026-11-21: a narrow spike no longer flattens at the ceiling: the scale is the drawn lines' own peak x 1.05.
    ScopeData spike = histogram(100, 102400);
    spike.counts[100] = 1000000;
    const HistogramShape c = histogram_shape(spike);
    const float below_one = 1.f / std::sqrt(1.05f) + 1e-6f;
    for (int r = 0; r < 4; ++r) {
        const auto& row = c.rows[size_t(r)];
        CHECK(*std::max_element(row.begin(), row.end()) <= below_one);
    }
    const auto& peak = c.rows[0];
    const float peak_max = *std::max_element(peak.begin(), peak.end());
    CHECK_EQ(std::count(peak.begin(), peak.end(), peak_max), std::ptrdiff_t(1));
    CHECK_EQ(std::max_element(peak.begin(), peak.end()) - peak.begin(), std::ptrdiff_t(100));
    // Task 20 fix round 1: with the print's ends known, the bins at and beyond them (clip_counts' bins; Y: the ends'
    // luma) are left out instead, so a spike at the print's white (bin 230 of 255 x 0.90 = 229.5) or black does not set
    // the scale; without the ends (ScopeEnds{}) the same spike does.
    ScopeData flat = histogram(1000, 256000);
    flat.ends = {{0.06f, 0.06f, 0.06f}, {0.90f, 0.90f, 0.90f}};
    ScopeData at_ends = flat;
    for (int r = 0; r < 4; ++r) at_ends.counts[size_t(r * 256 + 230)] = at_ends.counts[size_t(r * 256 + 5)] = 1000000;
    const HistogramShape f = histogram_shape(flat), e = histogram_shape(at_ends);
    CHECK_NEAR(f.top, 1050.f, 1e-3f);
    CHECK(e.top == f.top);
    CHECK(e.rows == f.rows);
    ScopeData unknown = at_ends;
    unknown.ends = ScopeEnds{};
    CHECK(histogram_shape(unknown).top > 2000.f);
}

void test_clipping() {
    ScopeData d = histogram(0, 1000000);
    d.counts[255] = 100;   // R's top bin: 0.01 % of the samples
    CHECK(clipping(d) == (Clipping{0, 1}));
    d.counts[255] = 99;
    CHECK(clipping(d) == Clipping{});
    d.counts[256] = 200;   // G and B at the bottom bin
    d.counts[512] = 200;
    CHECK(clipping(d) == (Clipping{6, 0}));
    ScopeData y = histogram(0, 1000000);
    y.counts[768] = y.counts[1023] = 1000000;   // the luma never lights a triangle
    CHECK(clipping(y) == Clipping{});
    d.samples = 0;
    CHECK(clipping(d) == Clipping{});
    d.samples = 1000000;
    d.pass = ScopePass::WaveLuma;   // not the histogram's pass
    CHECK(clipping(d) == Clipping{});
}

// P8-R32 (owner check S1): the triangles count from the print's own ends, per channel; Task 20 ruling: a bin is at an
// end when its centre lies within half a bin of it (inner side) or past it.
void test_clipping_ends() {
    CHECK_EQ(kClipNear, 0.5f);
    const auto one = [](int bin, ScopeEnds e) {   // 0.01 % of the samples in one bin
        ScopeData d = histogram(0, 1000000);
        d.ends = e;
        d.counts[size_t(bin)] = 100;
        return clipping(d);
    };
    // 255 x 0.06f = 15.3: bins 0..15; 255 x 0.90f = 229.5 (float): bins 229..255
    const ScopeEnds print{{0.06f, 0.06f, 0.06f}, {0.90f, 0.90f, 0.90f}};
    CHECK(one(229, print) == (Clipping{0, 1}));
    CHECK(one(228, print) == Clipping{});
    CHECK(one(255, print) == (Clipping{0, 1}));
    CHECK(one(256 + 15, print) == (Clipping{2, 0}));
    CHECK(one(256 + 16, print) == Clipping{});
    CHECK(one(256 + 0, print) == (Clipping{2, 0}));
    // The default ends 0 and 1: bin 0 and bin 255 only (the rule before P8-R32)
    CHECK(one(512 + 0, ScopeEnds{}) == (Clipping{4, 0}));
    CHECK(one(512 + 255, ScopeEnds{}) == (Clipping{0, 4}));
    CHECK(one(512 + 1, ScopeEnds{}) == Clipping{});
    CHECK(one(512 + 254, ScopeEnds{}) == Clipping{});
    // The bins together: 50 + 50 across the end's bins are 0.01 %.
    ScopeData two = histogram(0, 1000000);
    two.ends = print;
    two.counts[229] = two.counts[254] = 50;
    CHECK(clipping(two) == (Clipping{0, 1}));
    // Each channel its own ends: white 229.5, 204.0, 255 (bins from 229, 204, 255); black 15.3, 0, 51.0 (bins up to 15,
    // 0, 51). In: R 229 and 15, G 204, B 51; out: G 1, B 254.
    ScopeData each = histogram(0, 1000000);
    each.ends.white = {0.90f, 0.80f, 1.0f};
    each.ends.black = {0.06f, 0.0f, 0.2f};
    each.counts[229] = each.counts[256 + 204] = each.counts[512 + 254] = 100;
    each.counts[15] = each.counts[256 + 1] = each.counts[512 + 51] = 100;
    CHECK(clipping(each) == (Clipping{5, 3}));
    const ClipCounts n = clip_counts(each);   // what the triangles count, per channel
    CHECK(n.shadows == (std::array<uint64_t, 3>{100, 0, 100}));
    CHECK(n.highlights == (std::array<uint64_t, 3>{100, 100, 0}));
    // Y never, whatever the ends
    ScopeData y = histogram(0, 1000000);
    y.ends = print;
    for (int b = 0; b < 256; ++b) y.counts[size_t(768 + b)] = 1000000;
    CHECK(clipping(y) == Clipping{});
}

// Task 8 fix round 1 (design review must-fix 5): a power curve, full at a sixteenth of the column's samples.
void test_wave_intensity() {
    CHECK_EQ(kWaveFull, 1.0 / 16);
    CHECK_EQ(kWaveGamma, 0.6);
    CHECK_EQ(wave_intensity(0, 967), 0.0);
    CHECK_NEAR(wave_intensity(1, 967), std::pow(16 / 967.0, 0.6), 1e-9);   // one sample: about 0.086
    CHECK(wave_intensity(60, 967) < 1.0);   // 60 < 967 / 16
    CHECK_EQ(wave_intensity(61, 967), 1.0);
    bool rising = true;
    for (uint32_t n = 1; n <= 100; ++n) rising = rising && wave_intensity(n, 967) >= wave_intensity(n - 1, 967);
    CHECK(rising);
}

uint32_t add(uint32_t a, uint32_t b) {   // per component, clipped at 255; opaque
    uint32_t out = 0xFF000000u;
    for (const int shift : {0, 8, 16}) out |= std::min(255u, ((a >> shift) & 255u) + ((b >> shift) & 255u)) << shift;
    return out;
}

void test_waveform_pixels() {
    using namespace theme;
    const uint32_t plot = 0xFF000000u | kWaveGround;
    ScopeData d;
    d.pass = ScopePass::WaveRgb;
    d.sw = 256, d.sh = 10, d.samples = 2560;   // 10 a column: each count below is the whole column (full brightness)
    d.counts.assign(3 * 128 * 256, 0);
    const int levels[] = {25, 76, 102};
    const uint32_t colours[] = {kScopeRed, kScopeGreen, kScopeBlue};
    for (int plane = 0; plane < 3; ++plane)
        for (int col = 0; col < 256; ++col) d.counts[size_t((plane * 128 + levels[plane]) * 256 + col)] = 10;
    const auto row_colour = [&](int row) {   // RGB overlay: the plane whose level is on this row
        for (int plane = 0; plane < 3; ++plane)
            if (row == 127 - levels[plane]) return add(plot, colours[plane]);
        return plot;
    };
    const std::vector<uint32_t> rgb = waveform_pixels(d, WaveMode::Rgb);
    CHECK_EQ(rgb.size(), size_t(256 * 128));
    size_t off = 0;
    for (int row = 0; row < 128; ++row)
        for (int col = 0; col < 256; ++col) off += rgb[size_t(row * 256 + col)] != row_colour(row);
    CHECK_EQ(off, size_t(0));
    const std::vector<uint32_t> parade = waveform_pixels(d, WaveMode::Parade);
    CHECK_EQ(parade.size(), size_t(768 * 128));
    off = 0;
    for (int row = 0; row < 128; ++row)
        for (int col = 0; col < 768; ++col) {
            const int plane = col / 256;
            const uint32_t want = row == 127 - levels[plane] ? add(plot, colours[plane]) : plot;
            off += parade[size_t(row * 768 + col)] != want;
        }
    CHECK_EQ(off, size_t(0));

    ScopeData l;
    l.pass = ScopePass::WaveLuma;
    l.sw = 256, l.sh = 10, l.samples = 2560;
    l.counts.assign(128 * 256, 0);
    for (int col = 0; col < 256; ++col) l.counts[size_t(64 * 256 + col)] = 10;
    const std::vector<uint32_t> luma = waveform_pixels(l, WaveMode::Luma);
    CHECK_EQ(luma.size(), size_t(256 * 128));
    off = 0;
    for (int row = 0; row < 128; ++row)
        for (int col = 0; col < 256; ++col)
            off += luma[size_t(row * 256 + col)] != (row == 63 ? add(plot, kWaveLuma) : plot);
    CHECK_EQ(off, size_t(0));
}

// Task 8 fix round 2 (no comb): scopes.comp sends sample column i to column i*256/sw, so with sw = 640 the columns
// hold 3, 2, 3, 2, 3, ... sample columns. Each column is weighed by its own samples: the same share of every column
// at one level is the same brightness everywhere. With sw < 256 some columns hold none and stay plot.
void test_wave_columns() {
    for (const uint32_t sw : {1u, 7u, 100u, 255u, 256u, 257u, 300u, 427u, 512u, 640u})
        for (int c = 0; c < 256; ++c) {
            uint32_t n = 0;   // the shader's own mapping, counted
            for (uint32_t i = 0; i < sw; ++i) n += i * 256 / sw == uint32_t(c);
            CHECK_EQ(wave_column_samples(sw, 3, c), 3 * n);
        }
    CHECK_EQ(wave_column_samples(640, 64, 0), 192u);
    CHECK_EQ(wave_column_samples(640, 64, 1), 128u);

    using namespace theme;
    const uint32_t plot = 0xFF000000u | kWaveGround;
    for (const uint32_t sw : {640u, 100u}) {
        ScopeData d;
        d.pass = ScopePass::WaveLuma;
        d.sw = sw, d.sh = 64, d.samples = sw * 64;
        d.counts.assign(128 * 256, 0);
        for (int c = 0; c < 256; ++c) d.counts[size_t(64 * 256 + c)] = wave_column_samples(sw, 64, c) / 32;   // 1/32
        const std::vector<uint32_t> px = waveform_pixels(d, WaveMode::Luma);
        uint32_t lit = 0;   // the level's colour in the columns that hold samples
        size_t unequal = 0, empty_lit = 0;
        for (int c = 0; c < 256; ++c) {
            const uint32_t v = px[size_t(63 * 256 + c)];
            if (wave_column_samples(sw, 64, c) == 0) {
                empty_lit += v != plot;
                continue;
            }
            if (!lit) lit = v;
            unequal += v != lit;
        }
        CHECK(lit != plot && lit != 0);
        CHECK_EQ(unequal, size_t(0));
        CHECK_EQ(empty_lit, size_t(0));
    }
}

// P8-R23 (Task 13): the waveform's scale lines and words, bottom to top, in each scale: Resolve's 10-bit and percent
// read at five lines (71 px of plot: about 18 px between them).
void test_wave_scale_marks() {
    const std::pair<WaveScale, std::vector<ScaleMark>> want[] = {
        {WaveScale::TenBit, {{0, 0}, {256 / 1023.0, 256}, {512 / 1023.0, 512}, {768 / 1023.0, 768}, {1, 1023}}},
        {WaveScale::Percent, {{0, 0}, {0.25, 25}, {0.5, 50}, {0.75, 75}, {1, 100}}}};
    for (const auto& [scale, marks] : want) {
        const std::vector<ScaleMark> got = wave_scale_marks(scale);
        bool same = got.size() == 5 && marks.size() == 5;
        for (size_t i = 0; same && i < got.size(); ++i)
            same = std::abs(got[i].level - marks[i].level) <= 1e-12 && got[i].label == marks[i].label;
        CHECK(same);
        CHECK(!got.empty() && got.front().level == 0 && got.back().level == 1);
        CHECK(std::adjacent_find(got.begin(), got.end(), [](const ScaleMark& a, const ScaleMark& b) {
                  return a.level >= b.level;
              }) == got.end());   // ascending
    }
}

// P15-R9: the vectorscope's graticule, trace and bins.
void test_vector_graticule() {
    const VectorGraticule g = vector_graticule();
    // the six 75 % bars R, Mg, B, Cy, G, Yl through the BT.709 matrix, written out here: cb = (b - y) / 1.8556,
    // cr = (r - y) / 1.5748, y = .2126 r + .7152 g + .0722 b
    const double rgb[6][3] = {{.75, 0, 0}, {.75, 0, .75}, {0, 0, .75}, {0, .75, .75}, {0, .75, 0}, {.75, .75, 0}};
    for (int i = 0; i < 6; ++i) {
        const double y = .2126 * rgb[i][0] + .7152 * rgb[i][1] + .0722 * rgb[i][2];
        CHECK_NEAR(g.targets[size_t(i)][0], (rgb[i][2] - y) / 1.8556, 1e-6);
        CHECK_NEAR(g.targets[size_t(i)][1], (rgb[i][0] - y) / 1.5748, 1e-6);
    }
    CHECK_NEAR(g.targets[0][1], 0.375, 1e-6);   // red's cr: .75 * (1 - .2126) / 1.5748
    CHECK_NEAR(g.targets[2][0], 0.375, 1e-6);   // blue's cb: .75 * (1 - .0722) / 1.8556
    // Resolve's I-line (skin tone): 123 degrees from + Cb toward + Cr, to the 100 % circle
    CHECK_NEAR(std::atan2(g.skin_end[1], g.skin_end[0]) * 180 / 3.14159265358979323846, 123.0, 1e-4);
    CHECK_NEAR(std::hypot(g.skin_end[0], g.skin_end[1]), g.r100, 1e-6);
    CHECK(g.r100 > g.r75 && g.r75 > 0);
    CHECK_NEAR(g.r100, 0.5, 1e-9);
}

ScopeData vector_data(uint32_t samples) {
    ScopeData d;
    d.pass = ScopePass::Vector;
    d.samples = samples, d.sw = samples, d.sh = 1;
    d.counts.assign(128 * 128, 0);
    return d;
}

void test_vector_image() {
    using theme::kWaveGround, theme::kWaveLuma;
    const uint32_t ground = 0xFF000000u | kWaveGround;
    const auto lit_at = [&](const std::vector<uint32_t>& px, int side, int x, int y) { return px[size_t(y * side + x)] != ground; };
    for (const int side : {64, 128, 200, 324}) {
        // gray: all samples in (64, 64): only the pixels over the centre bin are lit
        ScopeData d = vector_data(1000);
        d.counts[size_t(64 * 128 + 64)] = 1000;
        const std::vector<uint32_t> px = vector_image(d, side);
        CHECK_EQ(px.size(), size_t(side) * side);
        size_t lit = 0, outside = 0;
        for (int y = 0; y < side; ++y)
            for (int x = 0; x < side; ++x) {
                if (!lit_at(px, side, x, y)) continue;
                ++lit;
                outside += std::abs(x - side / 2) > side / 64 + 1 || std::abs(y - side / 2) > side / 64 + 1;
            }
        CHECK(lit > 0);
        CHECK_EQ(outside, size_t(0));
        CHECK(lit_at(px, side, side / 2, side / 2 - 1) || lit_at(px, side, side / 2, side / 2));
        // red: cr bin 127, cb bin 49: the top row, left of centre (+ Cr up, + Cb right)
        ScopeData r = vector_data(1);
        r.counts[size_t(127 * 128 + 49)] = 1;
        const std::vector<uint32_t> rp = vector_image(r, side);
        bool top_left = false, elsewhere = false;
        for (int y = 0; y < side; ++y)
            for (int x = 0; x < side; ++x)
                if (lit_at(rp, side, x, y)) (y <= side / 128 && x < side / 2 ? top_left : elsewhere) = true;
        CHECK(top_left && !elsewhere);
        // one sample of a 1-sample picture shows, and so does one of a big picture (>= .07 of the way to bright)
        const auto level = [&](const ScopeData& e) {
            uint32_t best = 0;
            for (const uint32_t v : vector_image(e, side)) best = std::max(best, v & 255u);
            return (double(best) - (kWaveGround & 255u)) / (double(kWaveLuma & 255u) - (kWaveGround & 255u));
        };
        CHECK(level(r) >= 0.07);
        ScopeData big = vector_data(409600);
        big.counts[size_t(100 * 128 + 30)] = 1;
        CHECK(level(big) >= 0.07 && level(big) < 1);
    }
    // not the Vector pass, no samples or sw * sh off: the ground alone
    ScopeData bad = vector_data(10);
    bad.counts[1000] = 10;
    for (const int mode : {0, 1, 2}) {
        ScopeData e = bad;
        if (mode == 0) e.pass = ScopePass::Histogram;
        if (mode == 1) e.samples = 0;
        if (mode == 2) e.sh = 2;
        const std::vector<uint32_t> px = vector_image(e, 100);
        CHECK(std::all_of(px.begin(), px.end(), [&](uint32_t v) { return v == ground; }));
    }
}

void test_vector_bin() {
    CHECK((vector_bin({0, 0, 0}) == std::array<int, 2>{64, 64}));
    CHECK((vector_bin({1, 1, 1}) == std::array<int, 2>{64, 64}));
    CHECK((vector_bin({-0.5f, 1.7f, -0.5f}) == vector_bin({0, 1, 0})));
    CHECK((vector_bin({1.7f, -0.5f, 1.7f}) == vector_bin({1, 0, 1})));
    for (const float v : {-1e30f, 1e30f, std::nanf("")}) {
        const auto b = vector_bin({v, v, v});
        CHECK(b[0] >= 0 && b[0] < 128 && b[1] >= 0 && b[1] < 128);
    }
}

}  // namespace

int main() {
    test_scope_pass();
    test_gaussian();
    test_histogram_shape();
    test_clipping();
    test_clipping_ends();
    test_wave_intensity();
    test_waveform_pixels();
    test_wave_columns();
    test_wave_scale_marks();
    test_vector_graticule();
    test_vector_image();
    test_vector_bin();
    return check_result();
}
