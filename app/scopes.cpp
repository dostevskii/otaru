// From SpektraLab https://github.com/JamesQiu2005/SpektraLab 87de3b6, GPL-3.0-or-later; modified 2026-11-16 (NOTICE).
#include "app/scopes.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

#include "app/theme.hpp"

namespace otaru::app {

using display::ScopePass;

namespace {

bool histogram_of(const ScopeData& h) {
    return h.pass == ScopePass::Histogram && h.counts.size() == display::scope_size(ScopePass::Histogram);
}

// P8-R32: bin b of row r (R, G, B, Y) at the black / white end: its centre within kClipNear bins of the end or past it.
// Y's ends are the luma of the channels' (scopes.comp's coefficients).
float end_of(const std::array<float, 3>& e, size_t r) {
    return r < 3 ? e[r] : std::clamp(0.2126f * e[0] + 0.7152f * e[1] + 0.0722f * e[2], 0.f, 1.f);
}
bool at_black(const ScopeEnds& e, size_t r, unsigned b) { return float(b) <= 255.f * end_of(e.black, r) + kClipNear; }
bool at_white(const ScopeEnds& e, size_t r, unsigned b) { return float(b) >= 255.f * end_of(e.white, r) - kClipNear; }

}  // namespace

ScopePass scope_pass(ScopeKind k, WaveMode m) {
    if (k == ScopeKind::Histogram) return ScopePass::Histogram;
    if (k == ScopeKind::Vector) return ScopePass::Vector;
    return m == WaveMode::Luma ? ScopePass::WaveLuma : ScopePass::WaveRgb;
}

// HistogramDisplay.smoothed (HistogramPlot.swift:178-187): the row held at its ends r bins either side, correlated with
// the kernel and divided by its weights.
std::vector<float> gaussian(std::span<const float> row, double sigma) {
    const int r = int(3 * sigma) + 1, n = int(row.size());
    std::vector<double> k(size_t(2 * r + 1));
    double weights = 0;
    for (int j = -r; j <= r; ++j) weights += k[size_t(j + r)] = std::exp(-0.5 * (j / sigma) * (j / sigma));
    std::vector<float> out(row.size());
    for (int i = 0; i < n; ++i) {
        double v = 0;
        for (int j = -r; j <= r; ++j) v += k[size_t(j + r)] * row[size_t(std::clamp(i + j, 0, n - 1))];
        out[size_t(i)] = float(v / weights);
    }
    return out;
}

// HistogramDisplay.init (HistogramPlot.swift:150-166): the clipped ends left out, the lines smoothed a little, the heights
// square roots. Owner 2026-11-21: the scale is the tallest of the DRAWN (narrow-smoothed) lines with 5 % headroom, not
// SpektraLab's wide-smoothed max x 1.1: narrow peaks passed the wide max and flattened into a line at the ceiling.
HistogramShape histogram_shape(const ScopeData& h) {
    constexpr size_t bins = display::kHistBins;
    HistogramShape s;
    if (!histogram_of(h)) return s;
    std::array<std::vector<float>, 4> lines;
    float top = 0;
    for (size_t c = 0; c < 4; ++c) {
        const auto from = h.counts.begin() + std::ptrdiff_t(c * bins);
        std::vector<float> row(from, from + std::ptrdiff_t(bins));
        if (h.ends == ScopeEnds{}) {
            row[0] = row[1] = row[bins - 2] = row[bins - 1] = 0;   // the clipped black and white (no ends known)
        } else {
            for (unsigned b = 0; b < bins; ++b)   // P8-R32: at and beyond the print's ends (clip_counts' bins)
                if (at_black(h.ends, c, b) || at_white(h.ends, c, b)) row[b] = 0;
        }
        lines[c] = gaussian(row, 1.2);
        for (const float v : lines[c]) top = std::max(top, v);
    }
    s.top = std::max(1.f, top) * 1.05f;
    for (size_t c = 0; c < 4; ++c)
        for (size_t i = 0; i < bins; ++i) s.rows[c][i] = std::min(1.f, std::sqrt(lines[c][i] / s.top));
    return s;
}

ClipCounts clip_counts(const ScopeData& h) {
    constexpr unsigned bins = display::kHistBins;
    ClipCounts n;
    if (!histogram_of(h)) return n;
    for (unsigned ch = 0; ch < 3; ++ch)
        for (unsigned b = 0; b < bins; ++b) {
            const uint32_t k = h.counts[ch * bins + b];
            if (at_black(h.ends, ch, b)) n.shadows[ch] += k;
            if (at_white(h.ends, ch, b)) n.highlights[ch] += k;
        }
    return n;
}

Clipping clipping(const ScopeData& h) {
    Clipping c;
    if (!histogram_of(h) || h.samples == 0) return c;
    const double need = kClipShare * h.samples;
    const ClipCounts n = clip_counts(h);
    for (unsigned ch = 0; ch < 3; ++ch) {
        if (double(n.shadows[ch]) >= need) c.shadows |= 1u << ch;
        if (double(n.highlights[ch]) >= need) c.highlights |= 1u << ch;
    }
    return c;
}

double wave_intensity(uint32_t n, double per_column) {
    if (n == 0) return 0;
    return std::min(1.0, std::pow(n / (kWaveFull * per_column), kWaveGamma));
}

uint32_t wave_column_samples(uint32_t sw, uint32_t sh, int column) {
    const auto first = [sw](uint64_t c) { return (c * sw + display::kWaveColumns - 1) / display::kWaveColumns; };
    return uint32_t(sh * (first(uint64_t(column) + 1) - first(uint64_t(column))));   // ceil((c+1)sw/256) - ceil(c sw/256)
}

// One pow per cell and plane (about 0.1 M a picture), made once per count or mode change: ScopeCard keeps the picture.
std::vector<uint32_t> waveform_pixels(const ScopeData& w, WaveMode m) {
    using namespace theme;
    constexpr int columns = display::kWaveColumns, levels = display::kWaveLevels;
    const bool parade = m == WaveMode::Parade;
    const int width = parade ? 3 * columns : columns;
    std::vector<uint32_t> px(size_t(width) * levels, 0xFF000000u | kWaveGround);
    const bool shown = w.pass == scope_pass(ScopeKind::Waveform, m) && w.samples > 0 &&
                       uint64_t(w.sw) * w.sh == w.samples && w.counts.size() == display::scope_size(w.pass);
    if (!shown) return px;
    const bool luma = m == WaveMode::Luma;
    const int planes = luma ? 1 : 3;
    const uint32_t colours[] = {luma ? kWaveLuma : kScopeRed, kScopeGreen, kScopeBlue};
    std::vector<double> per_column(columns);   // each column's own samples (no comb)
    for (int col = 0; col < columns; ++col) per_column[size_t(col)] = wave_column_samples(w.sw, w.sh, col);
    const auto component = [](uint32_t c, int shift) { return double((c >> shift) & 255u); };
    for (int row = 0; row < levels; ++row)
        for (int col = 0; col < columns; ++col) {
            double sum[3][3] = {};   // [the pixel's part (Parade: the plane)][component R, G, B]
            for (int plane = 0; plane < planes; ++plane) {
                // row 0 is the top level
                const size_t cell = size_t((plane * levels + levels - 1 - row) * columns + col);
                const double a = wave_intensity(w.counts[cell], per_column[size_t(col)]);
                for (int k = 0; k < 3; ++k) sum[parade ? plane : 0][k] += component(colours[plane], 16 - 8 * k) * a;
            }
            for (int part = 0; part < (parade ? 3 : 1); ++part) {
                uint32_t out = 0xFF000000u;
                for (int k = 0; k < 3; ++k)
                    out |= uint32_t(std::min(255.0, std::round(component(kWaveGround, 16 - 8 * k) + sum[part][k])))
                           << (16 - 8 * k);
                px[size_t(row * width + part * columns + col)] = out;
            }
        }
    return px;
}

std::vector<ScaleMark> wave_scale_marks(WaveScale s) {
    if (s == WaveScale::Percent) return {{0, 0}, {0.25, 25}, {0.5, 50}, {0.75, 75}, {1, 100}};
    return {{0, 0}, {256 / 1023.0, 256}, {512 / 1023.0, 512}, {768 / 1023.0, 768}, {1, 1023}};
}

namespace {

constexpr float kCbScale = 1.8556f, kCrScale = 1.5748f;   // BT.709: 2 (1 - 0.0722), 2 (1 - 0.2126)

int vec_bin(float v) {   // v in -0.5..0.5 (a hair outside by rounding)
    const float x = (v + 0.5f) * float(display::kVecSide);
    return x > 0 ? std::min(int(x), display::kVecSide - 1) : 0;   // NaN: 0
}

// {cb, cr} of an R, G, B in 0..1. y - g = 0.2126 (r - g) + 0.0722 (b - g) (the coefficients sum to 1), so cb and cr are
// taken from the differences to g, as scopes.comp does: a gray (r = g = b) is exactly 0, 0, whatever the float rounding.
std::array<float, 2> chroma(float r, float g, float b) {
    const float dr = r - g, db = b - g, yd = 0.2126f * dr + 0.0722f * db;
    return {(db - yd) / kCbScale, (dr - yd) / kCrScale};
}

}  // namespace

std::array<int, 2> vector_bin(std::array<float, 3> rgb) {
    for (float& v : rgb) v = v > 0 ? std::min(v, 1.f) : 0.f;   // clamp; NaN: 0
    const std::array<float, 2> c = chroma(rgb[0], rgb[1], rgb[2]);
    return {vec_bin(c[0]), vec_bin(c[1])};
}

VectorGraticule vector_graticule() {
    VectorGraticule g;
    const float k = 0.75f;
    g.targets = {chroma(k, 0, 0), chroma(k, 0, k), chroma(0, 0, k), chroma(0, k, k), chroma(0, k, 0), chroma(k, k, 0)};
    const double a = 123.0 * std::numbers::pi / 180;
    g.skin_end = {float(0.5 * std::cos(a)), float(0.5 * std::sin(a))};
    g.r75 = 0.375f, g.r100 = 0.5f;
    return g;
}

std::vector<uint32_t> vector_image(const ScopeData& d, int side) {
    using namespace theme;
    const int n = display::kVecSide;
    std::vector<uint32_t> px(size_t(side) * size_t(side), 0xFF000000u | kWaveGround);
    const bool shown = d.pass == ScopePass::Vector && d.samples > 0 && uint64_t(d.sw) * d.sh == d.samples &&
                       d.counts.size() == display::scope_size(ScopePass::Vector);
    if (!shown || side <= 0) return px;
    std::vector<double> a(d.counts.size());
    for (size_t i = 0; i < a.size(); ++i) a[i] = wave_intensity(d.counts[i], d.samples / 512.0);
    const auto from = [&](int v) { return v * n / side; };               // the first bin under pixel v
    const auto to = [&](int v) { return ((v + 1) * n + side - 1) / side; };   // one past the last
    for (int y = 0; y < side; ++y)
        for (int x = 0; x < side; ++x) {
            double best = 0;
            for (int cr = n - to(y); cr <= n - 1 - from(y); ++cr)   // row 0 is the most red
                for (int cb = from(x); cb < to(x); ++cb) best = std::max(best, a[size_t(cr * n + cb)]);
            uint32_t out = 0xFF000000u;
            for (int k = 0; k < 3; ++k) {
                const double g = double((kWaveGround >> (16 - 8 * k)) & 255u), l = double((kWaveLuma >> (16 - 8 * k)) & 255u);
                out |= uint32_t(std::round(g + (l - g) * best)) << (16 - 8 * k);
            }
            px[size_t(y) * size_t(side) + size_t(x)] = out;
        }
    return px;
}

}  // namespace otaru::app

