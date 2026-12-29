// From SpektraLab https://github.com/JamesQiu2005/SpektraLab 87de3b6, GPL-3.0-or-later; modified 2026-11-16 (NOTICE).
#pragma once
// The scopes card's numbers (P8-R15), pure (otaru_app_core): which GPU pass a scope needs, SpektraLab's histogram as it
// is drawn (HistogramPlot.swift:140-195), the clipping triangles and the waveform's picture. The widget (ScopeCard)
// draws them.
#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "display/scopes.hpp"

namespace otaru::app {

enum class ScopeKind { Histogram, Waveform, Vector };
enum class WaveMode { Luma, Rgb, Parade };
display::ScopePass scope_pass(ScopeKind k, WaveMode m);   // Histogram; Luma: WaveLuma; Rgb and Parade: WaveRgb; Vector: Vector

// P8-R32 (owner check S1): the print's (scan_film: the film's) own ends under some settings, as encoded output 0..1 per
// channel R, G, B: what a black input and a very bright one come out as.
struct ScopeEnds {
    std::array<float, 3> black{0, 0, 0}, white{1, 1, 1};
    friend bool operator==(const ScopeEnds&, const ScopeEnds&) = default;
};

struct ScopeData {
    uint64_t generation = 0;
    display::ScopePass pass = display::ScopePass::None;
    uint32_t samples = 0;           // per channel / plane: sw * sh; 0: nothing to show (no photo, embedded preview)
    uint32_t sw = 0, sh = 0;        // the samples across and down (display/scopes.hpp); a waveform column's own count
    std::vector<uint32_t> counts;   // scope_size(pass) values in display/scopes.hpp's layout
    ScopeEnds ends;                 // the ends last measured (a Drag: the last Release's) (P8-R32)
};

// SpektraLab's HistogramDisplay (HistogramPlot.swift:140-195)
std::vector<float> gaussian(std::span<const float> row, double sigma);   // radius int(3*sigma)+1, ends held, / weights
struct HistogramShape {   // heights 0..1; R G B Y
    std::array<std::array<float, display::kHistBins>, 4> rows{};
    float top = 1;
};
// P8-R15: the clipped ends left out, sigma 1.2, top, min(1, sqrt). Owner 2026-11-21: top is the tallest drawn (sigma
// 1.2) line x 1.05, not SpektraLab's wide-smoothed max x 1.1, so no row reaches 1 and none flattens at the ceiling. The ends (Task 20 fix round 1): the bins at and
// beyond the print's ends (clip_counts' bins; Y: the luma of the ends), or bins 0, 1, 254, 255 while no ends are known
// (ScopeEnds{}), so a spike at the print's white does not set the scale.
HistogramShape histogram_shape(const ScopeData& h);
inline constexpr double kClipShare = 1e-4;
struct Clipping {   // bits: 1 R, 2 G, 4 B
    unsigned shadows = 0, highlights = 0;
    friend bool operator==(const Clipping&, const Clipping&) = default;
};
// Task 20 ruling: "clipped" is indistinguishable from the end. Bin b holds the values (b +- 0.5) / 255 (scopes.comp);
// it is at an end when its centre lies within kClipNear bins of it on its inner side, or past it: b <=
// 255 * ends.black[c] + kClipNear (shadows), b >= 255 * ends.white[c] - kClipNear (highlights), in float. With the
// default ends (0, 1) that is bin 0 and bin 255.
inline constexpr float kClipNear = 0.5f;   // bins
struct ClipCounts {   // R, G, B: the samples in the bins at each end
    std::array<uint64_t, 3> shadows{}, highlights{};
};
ClipCounts clip_counts(const ScopeData& h);   // all 0 unless histogram data
// R, G, B whose end bins (clip_counts) hold >= kClipShare of the samples. Y never.
Clipping clipping(const ScopeData& h);
// A cell holding kWaveFull of its column's samples is full brightness; below it a power curve (Task 8 fix round 1,
// design review must-fix 5: one sample still shows, about 0.07, and the dense bands stand out about 3x from the haze).
inline constexpr double kWaveFull = 1.0 / 16, kWaveGamma = 0.6;
double wave_intensity(uint32_t n, double per_column);   // min(1, (n / (kWaveFull*per_column))^kWaveGamma); n = 0: 0
// The samples waveform column `column` holds (Task 8 fix round 2): sh times the sample columns i < sw that scopes.comp
// sends there (i*256/sw == column), sh * (ceil((column+1)*sw/256) - ceil(column*sw/256)). With sw = 640 the columns
// hold 3, 2, 3, 2, ... sample columns; with sw < 256 some hold none.
uint32_t wave_column_samples(uint32_t sw, uint32_t sh, int column);
// Opaque 0xFFRRGGBB, row 0 = level 127; Luma and Rgb 256 x 128, Parade 768 x 128 (R | G | B). Each component:
// min(255, kWaveGround's + sum over the planes of colour * wave_intensity(n, wave_column_samples(sw, sh, column))):
// each column by its own samples, so a sample column more or less shows no comb; one without samples stays
// kWaveGround. Luma's colour kWaveLuma. Both are the same in every theme (P8-R17). Data that is not the mode's pass
// (scope_pass(Waveform, m)), holds no samples or whose sw * sh is not its samples gives kWaveGround alone.
std::vector<uint32_t> waveform_pixels(const ScopeData& w, WaveMode m);

// P8-R23 (owner feedback 8, as DaVinci Resolve offers): the waveform's scale, 10-bit or percent.
enum class WaveScale { TenBit, Percent };
struct ScaleMark {
    double level = 0;   // the encoded value 0..1 the line stands at (the plot's bottom = 0, top = 1)
    int label = 0;
    friend bool operator==(const ScaleMark&, const ScaleMark&) = default;
};
// Bottom to top: TenBit {0, 0}, {256 / 1023.0, 256}, {512 / 1023.0, 512}, {768 / 1023.0, 768}, {1, 1023}; Percent
// {0, 0}, {0.25, 25}, {0.5, 50}, {0.75, 75}, {1, 100}. Five lines: about 18 px apart in the 71 px plot, so 11 px words
// read (Resolve's finer steps would overlap there).
std::vector<ScaleMark> wave_scale_marks(WaveScale s);

// P15-R9: the vectorscope. vector_bin is scopes.comp's Vector bin on the CPU (the reference the GPU test compares with):
// c = clamp(rgb, 0, 1), y = Rec.709 luma, cb = (c.b - y) / 1.8556, cr = (c.r - y) / 1.5748, each bin
// min(uint((v + 0.5) * 128), 127); {cb_bin, cr_bin}, cr_bin 127 the most red. A NaN counts as 0.
std::array<int, 2> vector_bin(std::array<float, 3> rgb);
// The graticule in the plot's units, the plot being -0.5..0.5 each way, + Cb right, + Cr up: the 75 % colour bars R, Mg,
// B, Cy, G, Yl (0.75 of each primary through the BT.709 matrix: {cb, cr}), the skin-tone line (Resolve's I-line, 123
// degrees from + Cb toward + Cr) from the centre to skin_end on the 100 % circle, the 75 % and 100 % chroma circles
// (0.75 and 1.0 of the plot's half side).
struct VectorGraticule {
    std::array<std::array<float, 2>, 6> targets;
    std::array<float, 2> skin_end;
    float r75, r100;
};
VectorGraticule vector_graticule();
// The trace: opaque 0xFFRRGGBB, side x side, row 0 the top (+ Cr), column 0 the left (- Cb). Each pixel shows the busiest
// bin under it: kWaveGround + (kWaveLuma - kWaveGround) * wave_intensity(n, samples / 512) (the waveform's haze-to-bright,
// one bin's reference share being 1/512 of the samples). Data that is not the Vector pass, holds no samples or whose
// sw * sh is not its samples gives kWaveGround alone.
std::vector<uint32_t> vector_image(const ScopeData& d, int side);

}  // namespace otaru::app
