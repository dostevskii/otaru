// The 35 mm strip and the film frame are ported from negs (spektrafilm-io film35.rs and border.rs, GPL-3.0-only), changed for
// any aspect, glyph outlines instead of a font file, and the look of real strips: sizes, places and colours measured on scans of film, drawn here.
#include "app/film_border.hpp"

#include <QImage>
#include <QImageReader>
#include <QTransform>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <span>

#include "engine/baked.hpp"
#include "engine/parallel.hpp"

namespace otaru::app {
namespace {

#include "app/edge_font.inc"
#include "app/edge_font_120.inc"
#include "app/edge_font_35.inc"

namespace fs = std::filesystem;
using Colour = std::array<float, 3>;

// ---- the look (mm are film millimetres, colours 8-bit sRGB) -------------------------------------------------------------------

constexpr float kFilmWidth = 35, kGateHeight = 24, kPitch = 4.75f, kFrame = 8 * kPitch;
constexpr float kEnd = 1.5f;   // film past the gate at each end of the drawn strip
struct Perf { float w, h, r; };   // along and across the film, corner radius
constexpr Perf kKS{1.981f, 2.794f, 0.51f}, kBH{1.854f, 2.794f, 2.083f};
constexpr float kPerfEdge = 2.01f;   // film edge to the outside of the perforations
constexpr float kGateRadius = 0.35f, kGateSoft = 0.03f;

constexpr float kTextCap = 1.05f, kSmallCap = 0.62f;   // capital heights
constexpr float kTextWide = 1.3f, kTracking = 0.07f;   // the scans' print is wider than a condensed face; tracking per cap height
constexpr float kTopBaseline = 1.6f, kBottomBaseline = kFilmWidth - 0.45f;
constexpr int kFrameNumber = 12;
constexpr float kInkBlur = 0.012f, kInkGlow = 0.07f, kInkGlowStrength = 0.12f;
constexpr float kGrain = 0.02f;   // clump size

constexpr float kBlack = 0.03f;
constexpr Colour kWhite{0.94f, 0.94f, 0.92f};

enum class Kind { Negative, Slide, Bw };
// 8-bit sRGB. warm: what the print drifts to at the film's edge; fringe: round the print; rim: the light in a perforation's edge,
// the line on it and the glow beside it
struct Look { int base[3], ink[3], warm[3], fringe[3], rim[3], glow[3], dust[3]; };
constexpr Look kNegative{{4, 11, 21}, {190, 187, 134}, {184, 172, 118}, {60, 36, 20}, {122, 104, 52}, {28, 62, 44}, {52, 140, 150}};
constexpr Look kNegative160{{12, 17, 22}, {164, 166, 130}, {160, 154, 118}, {48, 36, 24}, {78, 64, 38}, {34, 42, 40}, {60, 110, 150}};
constexpr Look kNegative800{{16, 14, 24}, {254, 216, 178}, {250, 208, 166}, {86, 34, 28}, {134, 116, 50}, {34, 78, 50}, {90, 170, 190}};
constexpr Look kFuji{{3, 14, 21}, {200, 179, 91}, {198, 174, 88}, {78, 16, 44}, {86, 34, 28}, {14, 22, 26}, {44, 176, 124}};
constexpr Look kCineStill{{8, 15, 16}, {230, 219, 140}, {226, 210, 130}, {120, 14, 10}, {112, 56, 26}, {30, 52, 30}, {44, 190, 180}};
constexpr Look kSlide{{9, 8, 9}, {240, 206, 122}, {238, 188, 100}, {70, 34, 12}, {96, 76, 44}, {30, 30, 30}, {70, 70, 74}};
constexpr Look kBwNegative{{21, 21, 20}, {214, 214, 209}, {208, 208, 203}, {70, 70, 68}, {112, 112, 108}, {52, 52, 50}, {150, 150, 146}};

// ---- the stocks ---------------------------------------------------------------------------------------------------------------

enum class Type { Still, Cine, Print };   // still film; cine camera negative (Bell & Howell perforations); print film
struct Stock {
    const char* id;
    Kind kind;
    Type type;
    std::array<const char*, 3> words;   // still: along the top; cine and print: the first
    const char* product = nullptr;      // cine: the manufacturing line's code
    const char* keykode = nullptr;
};
using enum Kind;
using enum Type;
// Sources: negs docs/35mm-scan-sources.md. A film without one carries its maker and name. No paper is here (the generic strip).
constexpr Stock kStocks[] = {
    {"agfa_agfachrome_100", Slide, Still, {"AGFACHROME 100"}},
    {"agfa_agfachrome_200", Slide, Still, {"AGFACHROME 200"}},
    {"agfa_agfachrome_50", Slide, Still, {"AGFACHROME 50"}},
    {"agfa_portrait_xps_160", Negative, Still, {"AGFA PORTRAIT XPS 160"}},
    {"agfa_print_cp30", Negative, Print, {"AGFA PRINT CP30"}},
    {"cinestill_400d", Negative, Still, {"CINESTILL 400D"}},
    {"cinestill_800t", Negative, Still, {"CINESTILL 800T"}},
    {"fotufilm_infrared_color", Slide, Still, {"INFRARED COLOR"}},
    {"fujifilm_64t_type_ii", Slide, Still, {"FUJIFILM 64T TYPE II"}},
    {"fujifilm_acros_100_ii", Bw, Still, {"FUJIFILM NEOPAN 100 ACROS II"}},
    {"fujifilm_astia_100f", Slide, Still, {"FUJI RAP100F"}},
    {"fujifilm_c200", Negative, Still, {"FUJI", "200", "CA24"}},
    {"fujifilm_eterna_250", Negative, Cine, {"FUJIFILM ETERNA 250"}},
    {"fujifilm_eterna_250d", Negative, Cine, {"FUJIFILM ETERNA 250D"}},
    {"fujifilm_eterna_400", Negative, Cine, {"FUJIFILM ETERNA 400"}},
    {"fujifilm_eterna_500", Negative, Cine, {"FUJIFILM ETERNA 500"}, "8573"},
    {"fujifilm_eterna_cp_3513di", Negative, Print, {"FUJIFILM ETERNA-CP 3513DI"}},
    {"fujifilm_eterna_cp_3514di", Negative, Print, {"FUJIFILM ETERNA-CP 3514DI"}},
    {"fujifilm_eterna_cp_3521xd", Negative, Print, {"FUJIFILM ETERNA-CP 3521XD"}},
    {"fujifilm_eterna_cp_3523xd", Negative, Print, {"FUJIFILM ETERNA-CP 3523XD"}},
    {"fujifilm_eterna_vivid_160", Negative, Cine, {"FUJIFILM ETERNA VIVID 160"}},
    {"fujifilm_eterna_vivid_250d", Negative, Cine, {"FUJIFILM ETERNA VIVID 250D"}},
    {"fujifilm_eterna_vivid_500", Negative, Cine, {"FUJIFILM ETERNA VIVID 500"}, "8547"},
    {"fujifilm_f64d", Negative, Cine, {"FUJIFILM F-64D"}, "8522"},
    {"fujifilm_pro_160c", Negative, Still, {"FUJIFILM PRO 160C"}},
    {"fujifilm_pro_160ns", Negative, Still, {"PRO160NS", "FUJI"}},
    {"fujifilm_pro_160s", Negative, Still, {"FUJIFILM PRO 160S"}},
    {"fujifilm_pro_400h", Negative, Still, {"PRO400H", "FUJI"}},
    {"fujifilm_pro_800z", Negative, Still, {"FUJIFILM PRO 800Z"}},
    {"fujifilm_provia_100f", Slide, Still, {"FUJI RDPIII"}},
    {"fujifilm_provia_400f", Slide, Still, {"FUJIFILM PROVIA 400F"}},
    {"fujifilm_provia_400x", Slide, Still, {"FUJIFILM PROVIA 400X"}},
    {"fujifilm_reala_100", Negative, Still, {"FUJI", "REALA", "CS"}},
    {"fujifilm_reala_500d", Negative, Cine, {"FUJIFILM REALA 500D"}, "8592"},
    {"fujifilm_reala_ace", Negative, Still, {"FUJIFILM REALA ACE"}},
    {"fujifilm_sensia_100", Slide, Still, {"FUJIFILM SENSIA 100"}},
    {"fujifilm_sensia_200", Slide, Still, {"FUJIFILM SENSIA 200"}},
    {"fujifilm_sensia_400", Slide, Still, {"FUJIFILM SENSIA 400"}},
    {"fujifilm_superia_100", Negative, Still, {"FUJIFILM SUPERIA 100"}},
    {"fujifilm_superia_1600", Negative, Still, {"FUJIFILM SUPERIA 1600"}},
    {"fujifilm_superia_200", Negative, Still, {"FUJI", "S-200"}},
    {"fujifilm_true_definition_400", Negative, Still, {"FUJIFILM TRUE DEFINITION 400"}},
    {"fujifilm_velvia_100", Slide, Still, {"FUJI RVP100"}},
    {"fujifilm_velvia_100f", Slide, Still, {"FUJIFILM VELVIA 100F"}},
    {"fujifilm_velvia_50", Slide, Still, {"FUJI RVP"}},
    {"fujifilm_xtra_400", Negative, Still, {"FUJI", "S-400", "CH23"}},
    {"harman_phoenix_200", Negative, Still, {"HARMAN PHOENIX 200"}},
    {"ilford_delta_3200", Bw, Still, {"ILFORD", "DELTA 3200 PROFESSIONAL"}},
    {"ilford_fp4_plus", Bw, Still, {"ILFORD FP4 PLUS"}},
    {"ilford_hp5_plus", Bw, Still, {"ILFORD HP5 PLUS"}},
    {"kodak_2302", Bw, Print, {"2302 KODAK"}},
    {"kodak_2383", Negative, Print, {"2383 KODAK"}},
    {"kodak_2393", Negative, Print, {"2393 KODAK"}},
    {"kodak_aerochrome_1443", Slide, Still, {"KODAK 1443"}},
    {"kodak_aerocolor_2460", Negative, Still, {"KODAK 2460"}},
    {"kodak_doublex", Bw, Cine, {"EASTMAN DOUBLE-X"}, "5222", "KE"},
    {"kodak_ektachrome_100", Slide, Still, {"KODAK E100"}},
    {"kodak_ektachrome_e100vs", Slide, Still, {"KODAK E100VS"}},   // the film code of data sheet E-163
    {"kodak_ektar_100", Negative, Still, {"KODAK EKTAR 100"}},
    {"kodak_exr_100t", Negative, Cine, {"KODAK EXR 100T"}},
    {"kodak_gold_200", Negative, Still, {"KODAK GB 200"}},
    {"kodak_kodachrome_200", Slide, Still, {"KODAK KL"}},
    {"kodak_kodachrome_25", Slide, Still, {"KODAK KM"}},
    {"kodak_kodachrome_64", Slide, Still, {"KODAK KR"}},
    {"kodak_kodacolor_100", Negative, Still, {"KODAK KODACOLOR 100"}},
    {"kodak_portra_160", Negative, Still, {"KODAK PORTRA 160"}},
    {"kodak_portra_400", Negative, Still, {"KODAK PORTRA 400"}},
    {"kodak_portra_400nc", Negative, Still, {"KODAK PORTRA 400NC"}},
    {"kodak_portra_400vc", Negative, Still, {"KODAK PORTRA 400VC"}},
    {"kodak_portra_800", Negative, Still, {"KODAK PORTRA 800"}},
    {"kodak_portra_800_push1", Negative, Still, {"KODAK PORTRA 800"}},
    {"kodak_portra_800_push2", Negative, Still, {"KODAK PORTRA 800"}},
    {"kodak_tmax_100", Bw, Still, {"KODAK 100TMX"}},
    {"kodak_tri_x_400", Bw, Still, {"KODAK 400TX"}},
    {"kodak_trix", Slide, Cine, {"KODAK TRI-X 7266"}},
    {"kodak_trix400_d76_8min", Bw, Still, {"KODAK 400TX"}},
    {"kodak_ultramax_400", Negative, Still, {"KODAK GC 400-9"}},
    {"kodak_verita_200d", Negative, Cine, {"KODAK VERITA 200D"}, "5206"},
    {"kodak_vision2_500t", Negative, Cine, {"KODAK VISION2 500T"}, "5218", "EH"},   // data sheet H-1-5218t
    {"kodak_vision3_200t", Negative, Cine, {"KODAK VISION3 200T"}, "5213", "EO"},
    {"kodak_vision3_250d", Negative, Cine, {"KODAK VISION3 250D"}, "5207", "EN"},
    {"kodak_vision3_500t", Negative, Cine, {"KODAK VISION3 500T"}, "5219", "EJ"},
    {"kodak_vision3_50d", Negative, Cine, {"KODAK VISION3 50D"}, "5203", "ER"},
    {"konica_professional_160", Negative, Still, {"KONICA MINOLTA PROFESSIONAL 160"}},
    {"lomography_color_100", Negative, Still, {"LOMOGRAPHY 100"}},
    {"lomography_lomochrome_metropolis", Negative, Still, {"LOMOGRAPHY", "LOMOCHROME METROPOLIS"}},
    {"lomography_lomochrome_turquoise", Negative, Still, {"LOMOGRAPHY", "LOMOCHROME TURQUOISE"}},
};
constexpr Stock kGeneric{"", Negative, Still, {}};

const Stock& stock_of(std::string_view id) {
    for (const Stock& s : kStocks)
        if (id == s.id) return s;
    return kGeneric;
}

// 120 film: who printed the edge, and what is printed there. Sources: docs/2026-12-28-film-120-edge-research.md; "guess" marks a
// print no picture of was found. A film without a row was not made in 120, or by another maker: its 35 mm name, laid out as
// Kodak's without the counter.
enum class Layout { Plain, Kodak, Ilford, Fuji, FujiSlide };
struct Stock120 {
    const char* id;
    Layout layout;
    const char* name;
};
constexpr Stock120 kStocks120[] = {
    {"fujifilm_64t_type_ii", Layout::FujiSlide, "RTPII"},      // guess, from Fujifilm's code
    {"fujifilm_acros_100_ii", Layout::Fuji, "100 ACROS"},      // as on the first Acros
    {"fujifilm_astia_100f", Layout::FujiSlide, "RAP100F"},
    {"fujifilm_c200", Layout::Plain, "FUJIFILM C200"},
    {"fujifilm_pro_160c", Layout::Fuji, "PRO160C"},            // guess
    {"fujifilm_pro_160ns", Layout::Fuji, "PRO160NS"},          // guess
    {"fujifilm_pro_160s", Layout::Fuji, "PRO160S"},            // guess
    {"fujifilm_pro_400h", Layout::Fuji, "PRO400H"},
    {"fujifilm_pro_800z", Layout::Fuji, "PRO800Z"},            // guess
    {"fujifilm_provia_100f", Layout::FujiSlide, "RDPIII"},
    {"fujifilm_provia_400f", Layout::FujiSlide, "RHPIII"},     // guess, from Fujifilm's code
    {"fujifilm_provia_400x", Layout::FujiSlide, "RXP"},        // guess, from Fujifilm's code
    {"fujifilm_reala_100", Layout::Fuji, "REALA"},             // guess
    {"fujifilm_superia_100", Layout::Plain, "FUJIFILM SUPERIA 100"},   // guess: made in 120 (data sheet AF3-007E)
    {"fujifilm_superia_200", Layout::Plain, "FUJIFILM SUPERIA 200"},
    {"fujifilm_velvia_100", Layout::FujiSlide, "RVP100"},
    {"fujifilm_velvia_100f", Layout::FujiSlide, "RVP100F"},    // guess, from Fujifilm's code
    {"fujifilm_velvia_50", Layout::FujiSlide, "RVP50"},
    {"fujifilm_xtra_400", Layout::Plain, "FUJIFILM X-TRA 400"},
    {"ilford_delta_3200", Layout::Ilford, "ILFORD DELTA 3200"},   // guess
    {"ilford_fp4_plus", Layout::Ilford, "ILFORD FP4 PLUS"},
    {"ilford_hp5_plus", Layout::Ilford, "ILFORD HP5 PLUS"},
    {"kodak_2302", Layout::Plain, "KODAK 2302"},
    {"kodak_2383", Layout::Plain, "KODAK 2383"},
    {"kodak_2393", Layout::Plain, "KODAK 2393"},
    {"kodak_doublex", Layout::Plain, "KODAK DOUBLE-X"},
    {"kodak_ektachrome_100", Layout::Kodak, "KODAK E100"},     // guess, as are Ektar, Gold, 160 and T-Max 100
    {"kodak_ektachrome_e100vs", Layout::Kodak, "KODAK E100VS"},   // guess, from Kodak's code
    {"kodak_ektar_100", Layout::Kodak, "KODAK EKTAR 100"},
    {"kodak_gold_200", Layout::Kodak, "KODAK GOLD 200"},
    {"kodak_kodachrome_200", Layout::Plain, "KODAK KODACHROME 200"},
    {"kodak_kodachrome_25", Layout::Plain, "KODAK KODACHROME 25"},
    {"kodak_kodachrome_64", Layout::Plain, "KODAK KODACHROME 64"},
    {"kodak_portra_160", Layout::Kodak, "KODAK PORTRA 160"},
    {"kodak_portra_400", Layout::Kodak, "KODAK PORTRA 400"},
    {"kodak_portra_400nc", Layout::Kodak, "KODAK 400NC-3"},
    {"kodak_portra_400vc", Layout::Kodak, "KODAK 400VC-3"},    // guess
    {"kodak_portra_800", Layout::Kodak, "KODAK PORTRA 800"},
    {"kodak_portra_800_push1", Layout::Kodak, "KODAK PORTRA 800"},
    {"kodak_portra_800_push2", Layout::Kodak, "KODAK PORTRA 800"},
    {"kodak_tmax_100", Layout::Kodak, "KODAK 100TMX"},
    {"kodak_tri_x_400", Layout::Kodak, "KODAK 400TX"},
    {"kodak_trix", Layout::Plain, "KODAK TRI-X"},
    {"kodak_trix400_d76_8min", Layout::Kodak, "KODAK 400TX"},
    {"kodak_ultramax_400", Layout::Plain, "KODAK ULTRAMAX 400"},
};

// ---- small maths --------------------------------------------------------------------------------------------------------------

uint32_t hash(uint32_t a, uint32_t b, uint32_t c) {
    uint32_t h = a * 0x9E3779B1u ^ b * 0x85EBCA77u ^ c * 0xC2B2AE3Du;
    h ^= h >> 16;
    h *= 0x7FEB352Du;
    h ^= h >> 15;
    h *= 0x846CA68Bu;
    return h ^ (h >> 16);
}
float unit(uint32_t h) { return float(h & 0xFFFF) / 65535.f; }
// roughly unit-variance noise from a hash
float noise(uint32_t a, uint32_t b, uint32_t c) {
    const uint32_t h = hash(a, b, c);
    return (unit(h) + unit(h >> 16) - 1) * 2.45f;
}
// smooth noise on a unit lattice, roughly unit variance
float value_noise(float x, float y, uint32_t channel) {
    const float x0 = std::floor(x), y0 = std::floor(y), fx = x - x0, fy = y - y0;
    const uint32_t ix = uint32_t(int(x0)), iy = uint32_t(int(y0));
    const auto n = [&](uint32_t dx, uint32_t dy) { return noise(ix + dx, iy + dy, channel + 100); };
    const float sx = fx * fx * (3 - 2 * fx), sy = fy * fy * (3 - 2 * fy);
    const float top = n(0, 0) * (1 - sx) + n(1, 0) * sx, bottom = n(0, 1) * (1 - sx) + n(1, 1) * sx;
    return (top * (1 - sy) + bottom * sy) * 1.5f;
}
// signed distance to a rounded rectangle at the origin with half sides hx, hy: negative inside
float rounded_rect(float x, float y, float hx, float hy, float r) {
    const float qx = std::abs(x) - (hx - r), qy = std::abs(y) - (hy - r);
    return std::hypot(std::max(qx, 0.f), std::max(qy, 0.f)) + std::min(std::max(qx, qy), 0.f) - r;
}
// a Bell & Howell perforation: straight ends along the film, arcs across
float bell_howell(float x, float y, float hx, float hy, float r) {
    return std::max(std::abs(x) - hx, std::hypot(x, std::abs(y) - (hy - r)) - r);
}

// ---- the edge print -----------------------------------------------------------------------------------------------------------

// approximately Gaussian, sigma in pixels: three box passes each way. exact: the box's end samples count in part, so that a small
// picture is no softer than a large one; without it the box is whole pixels, at least 3.
void blur(std::vector<float>& v, int w, int h, float sigma, bool exact) {
    if (sigma < 0.4f && !exact) return;
    const float half = std::sqrt(0.25f + sigma * sigma) - 0.5f;
    const int r = exact ? int(half) : std::max(1, int(std::lround(half)));
    const float part = exact ? half - float(r) : 0;
    std::vector<float> line, column(static_cast<size_t>(h));
    const auto box = [&](float* out, int n) {
        line.assign(out, out + n);
        const auto at = [&](int i) { return i >= 0 && i < n ? line[size_t(i)] : 0.f; };
        float sum = 0;
        for (int i = -r; i <= r; ++i) sum += at(i);
        for (int i = 0; i < n; ++i) {
            out[i] = exact ? (sum + part * (at(i - r - 1) + at(i + r + 1))) / (float(2 * r + 1) + 2 * part) : sum / float(2 * r + 1);
            sum += at(i + r + 1) - at(i - r);
        }
    };
    for (int pass = 0; pass < 3; ++pass) {
        for (int y = 0; y < h; ++y) box(&v[size_t(y) * size_t(w)], w);
        for (int x = 0; x < w; ++x) {
            for (int y = 0; y < h; ++y) column[size_t(y)] = v[size_t(y) * size_t(w) + size_t(x)];
            box(column.data(), h);
            for (int y = 0; y < h; ++y) v[size_t(y) * size_t(w) + size_t(x)] = column[size_t(y)];
        }
    }
}

struct Face {
    std::span<const EdgeGlyph> glyphs;
    const short* points;
    float cap;               // font units
    float wide, tracking;    // stretch along the film; tracking per cap height
};
constexpr Face kBarlow{kEdgeGlyphs, kEdgePoints, kEdgeCap, kTextWide, kTracking};
const EdgeGlyph* glyph(char c, const Face& f) {
    for (const EdgeGlyph& g : f.glyphs)
        if (g.c == c) return &g;
    return nullptr;
}
// the advance of `text` with capitals `cap` mm high, mm
float measure(std::string_view text, float cap, const Face& f = kBarlow) {
    float w = 0;
    for (char c : text)
        if (const EdgeGlyph* g = glyph(c, f)) w += float(g->advance) * cap / f.cap * f.wide + cap * f.tracking;
    return w;
}

// the edge print along one edge of the strip, from `top` mm across the film
struct Band {
    float top = 0, scale = 1;   // scale: px per mm
    int w = 0, h = 0;
    std::vector<float> ink, glow;

    Band(float from, float to, float length, float px_per_mm)
        : top(from), scale(px_per_mm), w(int(std::ceil(length * px_per_mm)) + 1), h(int(std::ceil((to - from) * px_per_mm)) + 1),
          ink(size_t(w) * size_t(h)) {}

    void add(int x, int y, float k) {
        if (x < 0 || y < 0 || x >= w || y >= h) return;
        float& v = ink[size_t(y) * size_t(w) + size_t(x)];
        v = std::min(v + k, 1.f);
    }
    void rect(float u, float v, float rw, float rh, float level = 1) {
        const float x0 = u * scale, x1 = (u + rw) * scale, y0 = (v - top) * scale, y1 = (v + rh - top) * scale;
        for (int y = int(std::floor(y0)); y < int(std::ceil(y1)); ++y)
            for (int x = std::max(0, int(std::floor(x0))); x < std::min(w, int(std::ceil(x1))); ++x)
                add(x, y, std::max(0.f, std::min(x + 1.f, x1) - std::max(float(x), x0)) *
                              std::max(0.f, std::min(y + 1.f, y1) - std::max(float(y), y0)) * level);
    }
    // a point of light: over a point already there it adds nothing
    void lit(float u, float v, float rw, float rh) {
        const float x0 = u * scale, x1 = (u + rw) * scale, y0 = (v - top) * scale, y1 = (v + rh - top) * scale;
        for (int y = std::max(0, int(std::floor(y0))); y < std::min(h, int(std::ceil(y1))); ++y)
            for (int x = std::max(0, int(std::floor(x0))); x < std::min(w, int(std::ceil(x1))); ++x) {
                float& p = ink[size_t(y) * size_t(w) + size_t(x)];
                p = std::max(p, (std::min(x + 1.f, x1) - std::max(float(x), x0)) * (std::min(y + 1.f, y1) - std::max(float(y), y0)));
            }
    }
    // fills closed contours (band pixels), non-zero winding, 4 x 4 samples a pixel
    void fill(const std::vector<std::vector<std::array<float, 2>>>& contours, float density = 1) {
        float x0 = 1e30f, x1 = -1e30f, y0 = 1e30f, y1 = -1e30f;
        for (const auto& c : contours)
            for (const auto& p : c)
                x0 = std::min(x0, p[0]), x1 = std::max(x1, p[0]), y0 = std::min(y0, p[1]), y1 = std::max(y1, p[1]);
        if (x1 < 0 || x0 > float(w) || x0 > x1) return;
        std::vector<std::pair<float, int>> cross;
        for (int sy = std::max(0, int(std::floor(y0 * 4))); sy <= std::min(h * 4 - 1, int(y1 * 4)); ++sy) {
            const float y = (float(sy) + 0.5f) / 4;
            cross.clear();
            for (const auto& c : contours)
                for (size_t i = 0; i < c.size(); ++i) {
                    const auto &a = c[i], &b = c[(i + 1) % c.size()];
                    if ((a[1] <= y) != (b[1] <= y))
                        cross.push_back({a[0] + (y - a[1]) / (b[1] - a[1]) * (b[0] - a[0]), a[1] < b[1] ? 1 : -1});
                }
            std::sort(cross.begin(), cross.end());
            int winding = 0;
            for (size_t i = 0; i + 1 < cross.size(); ++i) {
                winding += cross[i].second;
                if (!winding) continue;
                const int from = std::max(0, int(std::ceil(cross[i].first * 4 - 0.5f)));
                const int to = std::min(w * 4, int(std::ceil(cross[i + 1].first * 4 - 0.5f)));
                for (int sx = from; sx < to; ++sx) add(sx / 4, sy / 4, density / 16);
            }
        }
    }
    // density: called once for each letter
    template <class Density>
    float text(std::string_view s, float u, float baseline, float cap, const Face& f, const Density& density) {
        std::vector<std::vector<std::array<float, 2>>> contours;
        for (char c : s) {
            const EdgeGlyph* g = glyph(c, f);
            if (!g) continue;
            const float k = cap / f.cap * scale;
            const short* p = f.points + g->first;
            contours.clear();
            for (int i = 0; i < g->contours; ++i) {
                auto& out = contours.emplace_back(size_t(*p++));
                for (auto& q : out) {
                    q = {u * scale + float(p[0]) * k * f.wide, (baseline - top) * scale - float(p[1]) * k};
                    p += 2;
                }
            }
            fill(contours, density());
            u += float(g->advance) * cap / f.cap * f.wide + cap * f.tracking;
        }
        return u;
    }
    float text(std::string_view s, float u, float baseline, float cap) {
        return text(s, u, baseline, cap, kBarlow, [] { return 1.f; });
    }
    void barcode(float u, float width, uint32_t seed) {
        constexpr float module = 0.075f;
        float pen = u;
        for (uint32_t i = 0; pen < u + width; ++i) {
            const float bar = float(1 + hash(seed, i, 1) % 3) * module, space = float(1 + hash(seed, i, 2) % 3) * module;
            rect(pen, kFilmWidth - 1.45f, std::min(bar, u + width - pen), 0.8f);
            pen += bar + space;
        }
    }
    void develop(float ink_blur = kInkBlur, float glow_blur = kInkGlow, bool exact = false) {
        blur(ink, w, h, ink_blur * scale, exact);
        glow = ink;
        blur(glow, w, h, glow_blur * scale, exact);
    }
    // ink and glow at strip coordinates, mm
    std::array<float, 2> sample(float u, float v) const {
        const float x = u * scale - 0.5f, y = (v - top) * scale - 0.5f;
        if (x < -1 || y < -1 || x > float(w) || y > float(h)) return {0, 0};
        const int x0 = int(std::floor(x)), y0 = int(std::floor(y));
        const float fx = x - float(x0), fy = y - float(y0);
        const auto at = [&](const std::vector<float>& d, int i, int j) {
            return i < 0 || j < 0 || i >= w || j >= h ? 0.f : d[size_t(j) * size_t(w) + size_t(i)];
        };
        const auto mix = [&](const std::vector<float>& d) {
            return (at(d, x0, y0) * (1 - fx) + at(d, x0 + 1, y0) * fx) * (1 - fy) +
                   (at(d, x0, y0 + 1) * (1 - fx) + at(d, x0 + 1, y0 + 1) * fx) * fy;
        };
        return {mix(ink), mix(glow)};
    }
};

// one 38 mm frame's print on cine and print film, its left end at u = o, frame number n
void edge_print(const Stock& s, Band& top, Band& bottom, float o, int n, uint32_t seed) {
    if (s.type == Print) {
        top.text(s.words[0], o + 2, kTopBaseline, kTextCap);
        top.text(s.words[0], o + 2 + kFrame / 2, kTopBaseline, kSmallCap);
        return;
    }
    top.text(s.words[0], o + 8, kTopBaseline, kTextCap);
    float pen = o + 1.2f;
    if (s.keykode) {
        const std::string code = std::string(s.keykode) + " 41 2875 4391+08";
        pen = bottom.text(code, pen, kBottomBaseline, kSmallCap) + 0.8f;
        bottom.barcode(pen, 9, seed);
        pen += 10.2f;
    }
    if (s.product) bottom.text(std::string(s.product) + " 104 2309 11 174 2025", pen, kBottomBaseline, kSmallCap);
    else bottom.text(std::to_string(n), o + 2.4f, kBottomBaseline, kTextCap);
}

// ---- the edge print on 120 film -----------------------------------------------------------------------------------------------

constexpr float kFilm120 = 61.5f, kGate120 = 56, kEnd120 = 2.4f;   // width, the photo's short side, film past the gate at each end
constexpr float kBand120 = 2.2f;                                    // the print's band, from the film's edge
constexpr Face kBold{kEdgeSemiBoldGlyphs, kEdgeSemiBoldPoints, kEdgeSemiBoldCap, 1.13f, 0.15f};    // the maker, black-and-white film
constexpr Face kWide{kEdgeMediumGlyphs, kEdgeMediumPoints, kEdgeMediumCap, 1.03f, 0.13f};          // the words, colour film
constexpr Face kWideDigits{kEdgeSemiBoldGlyphs, kEdgeSemiBoldPoints, kEdgeSemiBoldCap, 1.26f, 0.01f};
constexpr Face kNarrow{kEdgeMediumGlyphs, kEdgeMediumPoints, kEdgeMediumCap, 0.97f, 0.01f};        // "400", "400TX"
constexpr Face kThin{kEdgeRegularGlyphs, kEdgeRegularPoints, kEdgeRegularCap, 1, 0.01f};           // Ilford
constexpr Face kThinWide{kEdgeRegularGlyphs, kEdgeRegularPoints, kEdgeRegularCap, 1.05f, 0.01f};

// Fujifilm's 5 x 7 letters, drawn from pictures of the film: a row is 5 bits. 'o' is a 0 with a slash, 'e' a round 3, '|' a bar.
struct Dots {
    char c;
    uint8_t rows[7];
};
constexpr Dots kDots[] = {
    {'A', {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}}, {'B', {0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E}},
    {'C', {0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E}}, {'D', {0x1C, 0x12, 0x11, 0x11, 0x11, 0x12, 0x1C}},
    {'E', {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F}}, {'F', {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10}},
    {'H', {0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}}, {'I', {0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E}},
    {'J', {0x07, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0C}}, {'L', {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F}},
    {'N', {0x11, 0x11, 0x19, 0x15, 0x13, 0x11, 0x11}}, {'O', {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}},
    {'P', {0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10}}, {'R', {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11}},
    {'S', {0x0E, 0x11, 0x10, 0x0E, 0x01, 0x11, 0x0E}}, {'T', {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04}},
    {'U', {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}}, {'V', {0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04}},
    {'X', {0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11}}, {'Z', {0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F}},
    {'0', {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}}, {'o', {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E}},
    {'1', {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E}}, {'2', {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F}},
    {'3', {0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E}}, {'e', {0x0E, 0x11, 0x01, 0x06, 0x01, 0x11, 0x0E}},
    {'4', {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02}}, {'5', {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E}},
    {'6', {0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E}}, {'7', {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08}},
    {'8', {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E}}, {'9', {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C}},
    {'G', {0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F}}, {'K', {0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11}},
    {'M', {0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11}}, {'Q', {0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D}},
    {'W', {0x11, 0x11, 0x11, 0x15, 0x15, 0x1B, 0x11}}, {'Y', {0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04}},
    {'-', {0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00}}, {'|', {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10}},
};
struct Pen { float cap, cell, width, advance; };   // mm: the letters' height, the dots' step along the film, the line, letter to letter
constexpr Pen kDotPen{1.2f, 0.155f, 0.14f, 0.99f}, kTinyPen{0.8f, 0.12f, 0.11f, 0.68f}, kSlidePen{1.2f, 0.19f, 0.22f, 1.04f};

// One edge's print: every letter has its own density, as a row of lamps makes it.
struct Printer {
    Band& band;
    uint32_t seed, n = 0;

    using Shape = std::vector<std::array<float, 2>>;
    float density(float level) { return level * (1 - 0.16f * unit(hash(seed, n++, 21))); }
    float wander() { return 0.05f * (unit(hash(seed, n++, 22)) - 0.5f); }   // across the film, print to print
    float text(std::string_view s, float u, float baseline, float cap, const Face& f, float level) {
        return band.text(s, u, baseline, cap, f, [&] { return density(level); });
    }
    void shape(std::vector<Shape> mm, float level) {
        for (Shape& c : mm)
            for (auto& p : c) p = {p[0] * band.scale, (p[1] - band.top) * band.scale};
        band.fill(mm, density(level));
    }
    // 5 x 7 letters: neighbouring dots run together in lines, as on the film
    float dots(std::string_view s, float u, float baseline, const Pen& pen, float level) {
        const float r = pen.width / 2, row = (pen.cap - pen.width) / 6;
        for (char c : s) {
            const auto* d = std::find_if(std::begin(kDots), std::end(kDots), [&](const Dots& g) { return g.c == c; });
            if (d == std::end(kDots)) {
                u += pen.advance;
                continue;
            }
            const auto on = [&](int y, int x) { return y >= 0 && y < 7 && x >= 0 && x < 5 && (d->rows[y] >> (4 - x) & 1); };
            std::vector<Shape> lines;
            const auto line = [&](int y0, int x0, int y1, int x1) {
                const float ax = u + r + float(x0) * pen.cell, ay = baseline - pen.cap + r + float(y0) * row;
                const float bx = u + r + float(x1) * pen.cell, by = baseline - pen.cap + r + float(y1) * row;
                const float l = std::hypot(bx - ax, by - ay), dx = (bx - ax) / l * r, dy = (by - ay) / l * r;
                lines.push_back({{ax + dy, ay - dx}, {bx + dy, by - dx}, {bx + dx + 0.4f * dy, by + dy - 0.4f * dx}, {bx + dx - 0.4f * dy, by + dy + 0.4f * dx},
                                 {bx - dy, by + dx}, {ax - dy, ay + dx}, {ax - dx - 0.4f * dy, ay - dy + 0.4f * dx}, {ax - dx + 0.4f * dy, ay - dy - 0.4f * dx}});
            };
            for (int y = 0; y < 7; ++y)
                for (int x = 0; x < 5; ++x) {
                    if (!on(y, x)) continue;
                    if (on(y, x + 1)) line(y, x, y, x + 1);
                    if (on(y + 1, x)) line(y, x, y + 1, x);
                    if (on(y + 1, x + 1) && !on(y, x + 1) && !on(y + 1, x)) line(y, x, y + 1, x + 1);
                    if (on(y + 1, x - 1) && !on(y, x - 1) && !on(y + 1, x)) line(y, x, y + 1, x - 1);
                }
            if (pen.width < 0.2f) {   // a thin pen: the single dots still show
                for (int y = 0; y < 7; ++y)
                    for (int x = 0; x < 5; ++x)
                        if (on(y, x)) {
                            const float cx = u + r + float(x) * pen.cell, cy = baseline - pen.cap + r + float(y) * row;
                            shape({{{cx - r, cy}, {cx, cy - r}, {cx + r, cy}, {cx, cy + r}}}, level * 0.55f * (0.5f + unit(hash(seed, n++, 27))));
                        }
            }
            shape(std::move(lines), pen.width < 0.2f ? level * 0.75f : level);
            u +=c == '|' ? 0.36f : pen.advance;
        }
        return u;
    }
};

// ---- the edge print on 35 mm still film ---------------------------------------------------------------------------------------

// Letters an exposing head sets on a grid of lit points; a point is wider than the grid's step, so that a slanted stroke is a
// stair. Per letter its strokes, each a run of points "xy" (hexadecimal, y down), read off scans of Fujifilm's and CineStill's
// film; the letters not on them are set in the same way.
struct Lit { char c; const char* strokes; };
constexpr Lit kLit7x9[] = {
    {'A', "08 03 30 63 68,06 66"}, {'B', "08 00 50 61 63 54 04,54 65 67 58 08"}, {'C', "61 50 10 01 07 18 58 67"}, {'D', "00 40 62 66 48 08 00"},
    {'E', "60 00 08 68,04 44"}, {'F', "60 00 08,04 44"}, {'G', "61 50 10 01 07 18 58 67 64 34"}, {'H', "00 08,60 68,04 64"}, {'I', "10 50,30 38,18 58"},
    {'J', "60 67 58 18 07 06"}, {'K', "00 08,60 24 68,04 24"}, {'L', "00 08 68"}, {'M', "08 00 33 60 68"}, {'N', "08 00,01 67,60 68"},
    {'O', "10 50 61 67 58 18 07 01 10"}, {'P', "08 00 50 61 63 54 04"}, {'Q', "10 50 61 67 58 18 07 01 10,35 68"}, {'R', "08 00 50 61 63 54 04,35 68"},
    {'S', "61 50 10 01 03 14 54 65 67 58 18 07"}, {'T', "00 60,30 38"}, {'U', "00 07 18 58 67 60"}, {'V', "00 05 38 65 60"}, {'W', "00 08 35 68 60"},
    {'X', "00 01 67 68,60 61 07 08"}, {'Y', "00 01 34 61 60,34 38"}, {'Z', "00 60 61 07 08 68"}, {'0', "10 50 61 67 58 18 07 01 10"}, {'1', "12 30 38,18 58"},
    {'2', "01 10 50 61 63 18,08 68"}, {'3', "01 10 50 61 63 54 24,54 65 67 58 18 07"}, {'4', "40 04 05 65,40 48"}, {'5', "60 00 04 54 65 67 58 18 07"},
    {'6', "61 50 10 01 07 18 58 67 65 54 04"}, {'7', "00 60 61 34 38"}, {'8', "10 50 61 63 54 14 03 01 10,14 05 07 18 58 67 65 54"},
    {'9', "64 14 03 01 10 50 61 67 58 18 07"}, {'-', "14 54"}, {'.', "38"}, {'+', "14 54,32 36"},
};
constexpr Lit kLit7x11[] = {
    {'A', "0a 03 30 63 6a,06 66"}, {'0', "20 40 62 68 4a 2a 08 02 20"}, {'1', "12 30 3a,1a 5a"}, {'2', "02 20 40 62 63 09 0a 6a"},
    {'3', "02 20 40 62 63 45 25,45 67 68 4a 2a 08"}, {'4', "50 05 09 69,50 5a"}, {'5', "60 00 04 44 66 68 4a 2a 08"}, {'6', "62 40 20 02 08 2a 4a 68 66 44 24 06"},
    {'7', "00 60 62 35 3a"}, {'8', "20 40 62 63 45 25 03 02 20,25 07 08 2a 4a 68 67 45"}, {'9', "08 2a 4a 68 62 40 20 02 04 26 46 64"},
};
constexpr Lit kLit9x13[] = {   // the letters of CineStill's names
    {'C', "83 82 60 20 02 0a 2c 6c 8a 89"}, {'D', "00 50 83 89 5c 0c 00"}, {'E', "80 00 0c 8c,06 66"}, {'I', "00 80,40 4c,0c 8c"}, {'L', "00 0c 8c"},
    {'N', "0c 00,02 8a,80 8c"}, {'S', "82 60 20 02 04 26 66 88 8a 6c 2c 0a"}, {'T', "00 80,40 4c"}, {'0', "20 60 82 8a 6c 2c 0a 02 20"},
    {'4', "60 06 09 89,60 6c"}, {'8', "20 60 82 84 66 26 04 02 20,26 08 0a 2c 6c 8a 88 66"},
};
constexpr Lit kLit11x14[] = {
    {'0', "20 80 a2 ab 8d 2d 0b 02 20"}, {'1', "23 50 5d,2d 8d"}, {'2', "02 20 80 a2 a4 1d,0d ad"}, {'3', "02 20 80 a2 a4 86 46,86 a8 ab 8d 2d 0b"},
    {'4', "80 08 0a aa,80 8d"}, {'5', "a0 00 06 86 a8 ab 8d 2d 0b"}, {'6', "a2 80 20 02 0b 2d 8d ab a8 86 06"}, {'7', "00 a0 a2 57 5d"},
    {'8', "20 80 a2 a4 86 26 04 02 20,26 08 0b 2d 8d ab a8 86"}, {'9', "a7 27 05 02 20 80 a2 ab 8d 2d 0b"},
};
struct Grid {
    std::span<const Lit> letters;
    int across, down;       // points
    float cap, wide;        // the letter's height and width, mm
    float advance;
    float lit_w, lit_h;     // a point's size
};
float lit(Band& band, std::string_view s, float u, float baseline, const Grid& g) {
    const float dx = (g.wide - g.lit_w) / float(g.across - 1), dy = (g.cap - g.lit_h) / float(g.down - 1);
    for (char c : s) {
        const auto l = std::find_if(g.letters.begin(), g.letters.end(), [&](const Lit& k) { return k.c == c; });
        if (l != g.letters.end()) {
            const auto digit = [](char d) { return d <= '9' ? d - '0' : d - 'a' + 10; };
            int px = -1, py = 0;
            for (const char* at = l->strokes;; at += 3) {   // "xy" and a space or a comma
                const int x = digit(at[0]), y = digit(at[1]);
                const int n = px < 0 ? 0 : std::max(std::abs(x - px), std::abs(y - py));
                for (int i = n ? 1 : 0; i <= n; ++i) {
                    const float gx = n ? float(px) + std::round(float((x - px) * i) / float(n)) : float(x), gy = n ? float(py) + std::round(float((y - py) * i) / float(n)) : float(y);
                    band.lit(u + gx * dx, baseline - g.cap + gy * dy, g.lit_w, g.lit_h);
                }
                px = at[2] == ',' ? -1 : x, py = y;
                if (!at[2]) break;
            }
        }
        u += g.advance;
    }
    return u;
}

// The DX edge code of a half frame: the clock row over the data row, 31 modules. The layout is the real one (start 10101, 7 + 4
// bits for the film, 6 for the frame, the half frame's bit, parity, stop 101); the film's bits are made up.
void dx_code(Band& band, float u, float top, float split, float module, uint32_t film, int frame, bool half) {
    std::array<bool, 31> data{}, clock{};
    for (int i = 0; i < 5; ++i) clock[size_t(i)] = true, data[size_t(i)] = i % 2 == 0;
    for (int i = 28; i < 31; ++i) clock[size_t(i)] = true, data[size_t(i)] = i % 2 == 0;
    for (int i = 6; i < 28; i += 2) clock[size_t(i)] = true;
    for (int i = 0; i < 7; ++i) data[size_t(6 + i)] = film >> (6 - i) & 1;
    for (int i = 0; i < 4; ++i) data[size_t(14 + i)] = film >> (10 - i) & 1;
    for (int i = 0; i < 6; ++i) data[size_t(18 + i)] = frame >> (5 - i) & 1;
    data[24] = half;
    bool odd = false;
    for (int i = 6; i < 25; ++i) odd ^= data[size_t(i)];
    data[26] = odd;
    for (int i = 0; i < 31; ++i) {
        if (clock[size_t(i)]) band.rect(u + float(i) * module, top, module, split - top);
        if (data[size_t(i)]) band.rect(u + float(i) * module, split, module, kFilmWidth - split);
    }
}

// traced from scans of Kodak's film, in thousandths of a mm: their own size is the print's
constexpr Face kMaker35{kEdgeMakerGlyphs, kEdgeMakerPoints, 1130, 1, 0}, kWord35{kEdgeWordGlyphs, kEdgeWordPoints, 1090, 1, 0};
constexpr Face kNumber35{kEdgeNumberGlyphs, kEdgeNumberPoints, 1060, 1, 0};

bool is_cinestill(const Stock& s) { return std::string_view(s.id).starts_with("cinestill"); }
bool is_fuji(const Stock& s) { return std::string_view(s.id).starts_with("fujifilm"); }

// The print of the whole strip. The film's name stands whole beside a 3:2 photo, off its middle by a chance the film alone sets.
void still_print(const Stock& s, Band& top, Band& bottom, float length, uint32_t seed) {
    const std::string name = edge_name(s.id);
    const auto each = [&](float first, float step, const auto& print) {   // step: a frame's or half a frame's length
        const int from = int(std::floor(-(first + 20) / step)), to = int(std::ceil((length + 20 - first) / step));
        for (int k = from; k <= to; ++k) print(first + float(k) * step, k);
    };
    const auto number = [&](int k) { return 1 + ((kFrameNumber - 1 + int(hash(seed, 1, 51) % 20) + k) % 36 + 36) % 36; };
    const auto start = [&](float width) {   // where the name begins
        const float room = std::max(0.f, 34 - width);
        return length / 2 - width / 2 + (unit(hash(seed, 2, 51)) - 0.5f) * std::min(room, 12.f);
    };
    if (is_cinestill(s)) {
        constexpr Grid big{kLit9x13, 9, 13, 1.44f, 1.1f, 1.363f, 0.245f, 0.23f}, middle{kLit7x9, 7, 9, 1.04f, 0.89f, 1.047f, 0.24f, 0.23f};
        constexpr Grid part_grid{kLit7x9, 7, 9, 0.74f, 0.56f, 0.64f, 0.14f, 0.13f}, full{kLit11x14, 11, 14, 1.64f, 1.44f, 1.62f, 0.37f, 0.33f};
        const float width = float(name.size()) * big.advance, first = std::min(start(width) + 5, length - 1.2f - width);
        const std::string code = std::to_string(8000 + hash(seed, 3, 51) % 90), part = "-" + std::to_string(10 + hash(seed, 4, 51) % 80);
        each(first, kFrame, [&](float u, int k) {
            lit(top, name, u, 1.8f, big);
            lit(top, part, lit(top, code, u - 14.1f, 1.62f, middle), 1.62f, part_grid);
            const float half = u - 12.8f, y = kFilmWidth - 1.06f;
            for (int i = 0; i < 5; ++i) bottom.rect(half + 0.32f * float(i), y - 0.465f + 0.1f * float(i), i ? 0.32f : 0.37f, 0.93f - 0.2f * float(i));
            lit(bottom, std::to_string(number(k)) + "A", half + 1.78f, kFilmWidth - 0.53f, middle);
            lit(bottom, std::to_string(number(k + 1)), u + 7.3f, kFilmWidth - 0.1f, full);
        });
        return;
    }
    if (is_fuji(s)) {
        constexpr Grid full{kLit11x14, 11, 14, 1.62f, 1.39f, 1.56f, 0.39f, 0.34f}, half{kLit7x11, 7, 11, 1.22f, 0.95f, 1.005f, 0.265f, 0.24f};
        Grid word{kLit7x9, 7, 9, 0.92f, 0.82f, 1.003f, 0.16f, 0.155f};
        const float squeeze = std::min(1.f, 24 / (float(name.size()) * word.advance));
        word.wide *= squeeze, word.advance *= squeeze;
        const float width = float(name.size()) * word.advance, first = start(width);
        const float gap = std::max(12.3f, width + 1.6f);   // the name's start to the half frame's number
        const bool halves = gap + 21 < kFrame;
        each(first, kFrame, [&](float u, int k) {
            lit(top, name, u, 1.8f, word);
            if (halves) lit(top, std::to_string(number(k)) + "A", u + gap, 1.75f, half);
            lit(top, std::to_string(number(k + 1)), halves ? u + gap + kFrame / 2 : u + (width + kFrame) / 2 - 0.7f, 1.78f, full);
        });
        constexpr float module = 0.457f;
        each(first + gap + 3, kFrame / 2, [&](float u, int j) {
            const int k = j >= 0 ? j / 2 : (j - 1) / 2;
            const bool a = j % 2 == 0;
            dx_code(bottom, u, kFilmWidth - 2.45f, kFilmWidth - 1.17f, module, hash(seed, 5, 51), number(a ? k : k + 1), a);
            const std::string n = std::to_string(number(a ? k : k + 1)) + (a ? "A" : "");
            const Grid& pen = a ? half : full;
            const float left = u - 0.9f - float(n.size()) * pen.advance;
            lit(bottom, n, left, kFilmWidth - 0.3f, pen);
            if (a && n.size() < 3) {
                const float y = kFilmWidth - 0.92f;
                bottom.rect(left - 1.45f, y - 0.16f, 0.8f, 0.32f, 1);
                for (int i = 0; i < 6; ++i) bottom.rect(left - 0.68f + 0.09f * float(i), y - 0.54f + 0.09f * float(i), 0.1f, 1.08f - 0.18f * float(i), 1);
            }
        });
        return;
    }
    // Kodak's, and every other maker's
    const auto one = [] { return 1.f; };
    std::vector<std::string_view> words;
    for (size_t at = 0; at < name.size();) {
        const size_t end = std::min(name.find(' ', at), name.size());
        words.push_back(std::string_view(name).substr(at, end - at));
        at = end + 1;
    }
    const auto set = [&](float u, float squeeze, bool draw) {   // the real letters' width; only a name too long for the frame is narrowed
        for (std::string_view word : words) {
            const bool maker = word == "KODAK";   // its own letters: heavier, and a point between the O and the D
            Face f = maker ? kMaker35 : kWord35;
            const float cap = maker ? 1.13f : 1.09f, from = u;
            f.wide *= squeeze;
            u = draw ? top.text(word, u, 1.67f, cap, f, one) : u + measure(word, cap, f);
            if (draw && maker) top.lit(from + measure("KO", cap, f) - 0.06f * squeeze, 1.58f, 0.09f * squeeze, 0.09f);
            u += 0.51f * squeeze;
        }
        return u;
    };
    const float whole = set(0, 1, false), squeeze = std::min(1.f, 25 / std::max(whole, 1.f)), width = whole * squeeze;
    const float first = start(width) + (width < 22 ? 3.f : 0.f);
    each(first, kFrame, [&](float u, int k) {
        set(u, squeeze, true);
        const std::string n = std::to_string(number(k));
        const float centre = u - (kFrame - width) / 2 + std::max(0.f, (kFrame - width) / 2 - 7.4f);   // before the name
        top.text(n, centre - measure(n, 1.06f, kNumber35) / 2, 1.67f, 1.06f, kNumber35, one);
        for (const bool a : {false, true}) {
            const std::string t = n + (a ? "A" : "");
            const float dx = centre + 0.95f + (a ? kFrame / 2 : 0.f), cap = a ? 0.84f : 1.28f;
            bottom.text(t, dx - 0.5f - measure(t, cap, kNumber35), a ? kFilmWidth - 0.95f : kFilmWidth - 0.39f, cap, kNumber35, one);
            if (a) {
                const float y = kFilmWidth - 0.36f, tip = dx - 0.62f;
                bottom.rect(tip - 3.67f, y - 0.075f, 2.4f, 0.15f);
                bottom.fill({{{(tip - 1.33f) * bottom.scale, (y - 0.24f - bottom.top) * bottom.scale}, {tip * bottom.scale, (y - bottom.top) * bottom.scale},
                              {(tip - 1.33f) * bottom.scale, (y + 0.24f - bottom.top) * bottom.scale}}});
            }
            dx_code(bottom, dx, kFilmWidth - 2.28f, kFilmWidth - 1.02f, 0.407f, hash(seed, 5, 51), number(k), a);
        }
    });
}

// Everything repeats by its own step from a place given by the film alone, measured from the photo's middle: nothing is centred on
// the photo, and the print is the same at every size. The numbers count on along the film.
void edge_print_120(const Stock120& s, Kind kind, Band& top_band, Band& bottom_band, float mid, uint32_t seed) {
    Printer top{top_band, hash(seed, 1, 23)}, bottom{bottom_band, hash(seed, 2, 23)};
    const auto pick = [&](uint32_t salt, int n) { return int(hash(seed, salt, 24) % uint32_t(n)); };
    const auto turn = [](int k, int n) { return (k % n + n) % n; };
    const auto every = [&](float step, uint32_t salt, const auto& print) {
        const int n = int(mid / step) + 2;
        for (int k = -n; k <= n; ++k) print(mid + (float(k) + unit(hash(seed, salt, 25))) * step, k);
    };
    const std::string_view name = s.name;
    switch (s.layout) {
    case Layout::Plain:
    case Layout::Kodak: {
        const size_t space = std::min(name.find(' '), name.size());
        const std::string_view maker = name.substr(0, space), rest = name.substr(std::min(space + 1, name.size()));
        const int counter = pick(1, 17), frame = pick(2, 12);
        every(50.9f, 3, [&](float u, int k) {
            const float base = 1.55f + top.wander();
            float pen = top.text(maker, u, base, 1.15f, kind == Bw ? kBold : kWide, 1);
            if (kind == Bw) top.text(maker, u + 0.07f, base, 1.15f, kBold, 0.8f);   // heavier there
            if (maker == "KODAK") top.shape({{{u + 1.33f, 0.32f}, {u + 1.41f, 0.32f}, {u + 1.41f, 0.46f}, {u + 1.33f, 0.46f}}}, 0.7f);   // a tick after the K
            pen += kind == Bw ? 1.3f : 1.1f;
            for (size_t at = 0; at < rest.size();) {
                const size_t end = std::min(rest.find(' ', at), rest.size());
                const std::string_view word = rest.substr(at, end - at);
                const bool digits = word[0] >= '0' && word[0] <= '9';
                pen = top.text(word, pen, base, 1.15f, digits ? kNarrow : kWide, 1) + 0.45f;
                at = end + 1;
            }
            if (s.layout == Layout::Kodak)
                top.text(std::to_string(40 + turn(counter + k, 17)), u + 39.3f, 1.55f + top.wander(), 1.15f, kWideDigits, 1);
        });
        every(31, 4, [&](float u, int k) {
            const float c = kFilm120 - 0.98f + bottom.wander();
            bottom.shape({{{u, c - 0.525f}, {u + 1.95f, c}, {u, c + 0.525f}}}, 1);
            if (k % 2 == 0) bottom.text(std::to_string(1 + turn(frame + k / 2, 12)), u + 2.6f, c + 0.5f, 1.02f, kWideDigits, 1);
        });
        break;
    }
    case Layout::Ilford: {   // the name is on the lower edge, the numbers on the upper
        const std::string code = name.find("HP5") != name.npos ? "4703" : name.find("FP4") != name.npos ? "4726" : std::to_string(4200 + pick(1, 600));
        const int frame = pick(2, 19);
        every(34, 3, [&](float u, int k) {
            const float base = kFilm120 - 0.55f + bottom.wander();
            if (k % 2) {
                bottom.text(code, u + 4.9f, base, 1.05f, kThinWide, 0.95f);
                return;
            }
            float pen = u;
            for (size_t at = 0; at < name.size();) {
                const size_t end = std::min(name.find(' ', at), name.size());
                pen = bottom.text(name.substr(at, end - at), pen, base, 1.05f, kThin, 0.64f) + 0.85f;
                at = end + 1;
            }
        });
        every(41.4f, 4, [&](float u, int k) {
            const float c = 0.95f + top.wander();
            const std::string number = std::to_string(1 + turn(frame + k, 19));
            top.shape({{{u, c}, {u + 2.9f, c - 0.55f}, {u + 2.9f, c + 0.55f}}}, 1);
            float pen = u - 0.15f - 0.8f * float(number.size());
            for (char d : number) {   // typewriter spacing, the 1 with a foot
                const float x = pen + 0.4f - measure({&d, 1}, 0.78f, kThin) / 2;
                top.text({&d, 1}, x, c + 0.39f, 0.78f, kThin, 0.52f);
                if (d == '1') top.shape({{{pen + 0.14f, c + 0.3f}, {pen + 0.66f, c + 0.3f}, {pen + 0.66f, c + 0.39f}, {pen + 0.14f, c + 0.39f}}}, 0.52f);
                pen += 0.8f;
            }
        });
        break;
    }
    case Layout::Fuji: {   // one edge only
        const auto dotted = [](std::string t) {
            for (char& c : t) c = c == '0' ? 'o' : c == '3' ? 'e' : c;
            return t;
        };
        const std::string batch = dotted(std::to_string(100 + pick(1, 100))), stock = dotted(std::string(name));
        std::string code;
        for (uint32_t i = 0; i < 6; ++i) code += "AACCEBF"[hash(seed, i, 26) % 7];
        const int frame = pick(2, 20);
        every(40.5f, 3, [&](float u, int k) {   // u: the triangle's point
            const float base = 1.62f + top.wander();
            const std::string word = k % 2 ? "FUJI" : batch, number = dotted(std::to_string(1 + turn(frame + k, 20)));
            top.dots(word, u - 6.4f - float(word.size()) * kDotPen.advance, base, kDotPen, 0.75f);
            const float pen = u - 1.2f - float(number.size()) * kDotPen.advance;
            top.dots(number, pen, base, kDotPen, 0.6f);   // struck twice
            top.dots(number, pen + 0.13f, base, kDotPen, 0.6f);
            const float c = base - 0.6f;
            top.shape({{{u, c - 0.06f}, {u + 0.42f, c - 0.06f}, {u + 0.42f, c - 0.24f}, {u + 0.97f, c - 0.24f}, {u + 0.97f, c - 0.42f}, {u + 1.5f, c - 0.42f},
                        {u + 1.5f, c - 0.6f}, {u + 2.05f, c - 0.6f}, {u + 2.05f, c + 0.6f}, {u + 1.5f, c + 0.6f}, {u + 1.5f, c + 0.42f}, {u + 0.97f, c + 0.42f},
                        {u + 0.97f, c + 0.24f}, {u + 0.42f, c + 0.24f}, {u + 0.42f, c + 0.06f}, {u, c + 0.06f}}},
                      0.85f);
            top.dots(stock, u + 4.5f, base, kDotPen, 0.75f);
            top.dots(code, u + 17.7f, base, kTinyPen, 0.75f);
        });
        break;
    }
    case Layout::FujiSlide: {
        const auto barred = [](std::string t) {
            for (char& c : t) c = c == 'I' ? '|' : c;
            return t;
        };
        const std::string stock = barred(std::string(name)), batch = "0" + std::to_string(10 + pick(1, 90));
        const int frame = pick(2, 20);
        const auto digits = [](Printer& p, const std::string& t, float u, float base) {   // the 1 is a bar here
            for (char d : t) u = d == '1' ? p.dots("|", u, base, kSlidePen, 1) + 0.33f : p.dots({&d, 1}, u, base, kSlidePen, 1);
        };
        every(41.6f, 3, [&](float u, int k) {
            const float base = kFilm120 - 0.42f + bottom.wander();
            const float a = bottom.dots(stock, u, base, kSlidePen, 1) + 1;
            const float c = base - 0.6f;
            bottom.shape({{{a, c - 0.6f}, {a + 1.8f, c - 0.6f}, {a + 2.35f, c}, {a + 1.8f, c + 0.6f}, {a, c + 0.6f}},
                          {{a + 0.38f, c + 0.2f}, {a + 1.65f, c + 0.2f}, {a + 1.82f, c}, {a + 1.65f, c - 0.2f}, {a + 0.38f, c - 0.2f}}},   // the hollow, the other way round
                         1);
            digits(bottom, std::to_string(1 + turn(frame + k, 20)), a + 3.5f, base);
        });
        every(41.6f, 4, [&](float u, int) {
            const float base = 1.6f + top.wander();
            digits(top, batch, top.dots(stock, u, base, kSlidePen, 1) + 1, base);
        });
        break;
    }
    }
}

// ---- resampling ---------------------------------------------------------------------------------------------------------------

// For each destination pixel along one axis: n source pixels and their weights. edge(d), d = 0..dest, is the source coordinate
// of the boundary before destination pixel d: area average where that shrinks, Catmull-Rom where it grows.
struct Taps {
    std::vector<int> first, at;
    std::vector<float> weight;
};
template <class Edge>
Taps taps(int dest, int src, const Edge& edge) {
    Taps t;
    t.first.push_back(0);
    const auto put = [&](int i, float w) {
        t.at.push_back(std::clamp(i, 0, src - 1));
        t.weight.push_back(w);
    };
    for (int d = 0; d < dest; ++d) {
        const double a = edge(d), b = edge(d + 1);
        if (b - a > 1) {
            for (int i = int(std::floor(a)); i < b; ++i) put(i, float((std::min(b, i + 1.0) - std::max(a, double(i))) / (b - a)));
        } else {
            const double c = (a + b) / 2 - 0.5;
            const int i = int(std::floor(c));
            const float x = float(c - i), x2 = x * x, x3 = x2 * x;
            put(i - 1, (-x3 + 2 * x2 - x) / 2);
            put(i, (3 * x3 - 5 * x2 + 2) / 2);
            put(i + 1, (-3 * x3 + 4 * x2 + x) / 2);
            put(i + 2, (x3 - x2) / 2);
        }
        t.first.push_back(int(t.at.size()));
    }
    return t;
}

// img (RGBA8888, straight alpha) through xs and ys, premultiplied while it is resampled; put(x, y, straight rgba)
template <class Put>
void resample(const QImage& img, const Taps& xs, const Taps& ys, int threads, const Put& put) {   // not "emit": Qt's macro
    const int w = int(xs.first.size()) - 1, h = int(ys.first.size()) - 1;
    parallel_chunks(h, threads, [&](int from, int to) {
        std::vector<float> row(size_t(img.width()) * 4);
        for (int y = from; y < to; ++y) {
            std::fill(row.begin(), row.end(), 0.f);
            for (int t = ys.first[size_t(y)]; t < ys.first[size_t(y) + 1]; ++t) {
                const uchar* p = img.constScanLine(ys.at[size_t(t)]);
                const float k = ys.weight[size_t(t)] / 255;
                for (int x = 0; x < img.width(); ++x, p += 4) {
                    const float a = k * p[3], c = a / 255;
                    float* o = &row[size_t(x) * 4];
                    o[0] += c * p[0], o[1] += c * p[1], o[2] += c * p[2], o[3] += a;
                }
            }
            for (int x = 0; x < w; ++x) {
                float s[4] = {};
                for (int t = xs.first[size_t(x)]; t < xs.first[size_t(x) + 1]; ++t) {
                    const float *p = &row[size_t(xs.at[size_t(t)]) * 4], k = xs.weight[size_t(t)];
                    for (int c = 0; c < 4; ++c) s[c] += k * p[c];
                }
                const float a = std::clamp(s[3], 0.f, 1.f);
                for (int c = 0; c < 3; ++c) s[c] = s[3] > 1e-4f ? std::clamp(s[c] / s[3], 0.f, 1.f) : 0.f;
                s[3] = a;
                put(x, y, s);
            }
        }
    });
}

QImage load_rgba(const fs::path& file) {
    QImageReader r(QString::fromStdWString(file.wstring()), "png");
    QImage img = r.read();
    if (!img.isNull()) img.convertTo(QImage::Format_RGBA8888);
    return img;
}

// ---- the slide mount ----------------------------------------------------------------------------------------------------------

// mm: the mount is square, the window's longer side; the picture with the ground the mount lies on
constexpr float kMount = 50, kMountWindow = 34.5f, kMountCorner = 2, kMountGround = 55;
static_assert(kMount / kMountGround == kMountShare && kMountCorner / kMountGround == kMountCornerShare);

// ---- the layout ---------------------------------------------------------------------------------------------------------------

int rounded(double v) { return std::max(1, int(std::lround(v))); }

BorderMargins margins_of(int w, int h, const BorderSettings& b) {
    if (b.style == "none") return {};
    const int short_side = std::min(w, h);
    if (b.style == "film35") {
        const double s = short_side / double(kGateHeight);   // along and across the film
        const BorderMargins m{rounded(kEnd * s), rounded((kFilmWidth - kGateHeight) / 2 * s)};
        return h > w ? BorderMargins{m.y, m.x} : m;
    }
    if (b.style == "film120") {
        const double s = short_side / double(kGate120);
        const int along = rounded(kEnd120 * s), across = rounded((kFilm120 - kGate120) / 2 * s);
        return h > w ? BorderMargins{across, along} : BorderMargins{along, across};
    }
    if (b.style == "slide") {
        const double side = kMountGround * std::max(w, h) / double(kMountWindow);
        return {rounded((side - w) / 2), rounded((side - h) / 2)};
    }
    int t = rounded(b.width * short_side);
    if (b.style == "film") t += rounded(short_side * 0.003);
    return {t, t};
}

// ---- the styles ---------------------------------------------------------------------------------------------------------------

uint8_t byte(float v) { return uint8_t(std::clamp(v, 0.f, 1.f) * 255 + 0.5f); }

struct Canvas {
    BorderPicture& out;
    int mx, my, pw, ph;
    uint8_t* at(int x, int y) { return &out.rgba[(size_t(y) * size_t(out.w) + size_t(x)) * 4]; }
    void put(int x, int y, const float (&rgb)[3], float a) {
        uint8_t* p = at(x, y);
        for (int i = 0; i < 3; ++i) p[i] = byte(rgb[i]);
        p[3] = byte(a);
    }
    bool in_photo(int x, int y) const { return x >= mx && x < mx + pw && y >= my && y < my + ph; }
};

// black frame, film.png as a nine-patch over it, a white paper mat outside
void draw_film_edge(Canvas c, int threads) {
    const int short_side = std::min(c.pw, c.ph);
    const int inset = rounded(short_side * 0.003), pad = std::max(2, int(std::lround(short_side * 0.025)));
    const int dw = c.pw + 2 * inset, dh = c.ph + 2 * inset, ox = c.mx - inset, oy = c.my - inset;
    parallel_chunks(c.out.h, threads, [&](int from, int to) {
        for (int y = from; y < to; ++y)
            for (int x = 0; x < c.out.w; ++x) {
                const bool frame = x >= ox && x < ox + dw && y >= oy && y < oy + dh;
                if (!frame) c.put(x, y, {kWhite[0], kWhite[1], kWhite[2]}, 1);
                else if (!c.in_photo(x, y)) c.at(x, y)[3] = 255;   // black
            }
    });
    QImage img = load_rgba(data_root() / "borders" / "film.png");
    if (img.isNull()) return;   // the plain black line
    if (c.ph > c.pw) img = img.transformed(QTransform().rotate(270));
    const double scale = double(std::min(dw, dh)) / std::min(img.width(), img.height());
    const auto axis = [&](int dest, int tex) {
        return taps(dest, tex, [=](int d) {
            const double t = pad / scale;
            if (d <= pad) return d / scale;
            if (d >= dest - pad) return tex - (dest - d) / scale;
            return t + (d - pad) * (tex - 2 * t) / std::max(dest - 2 * pad, 1);
        });
    };
    resample(img, axis(dw, img.width()), axis(dh, img.height()), threads, [&](int x, int y, const float (&s)[4]) {
        const uint8_t* p = c.at(ox + x, oy + y);
        const float a = s[3], under = p[3] / 255.f * (1 - a), out = a + under;
        float mixed[3];
        for (int i = 0; i < 3; ++i) mixed[i] = out > 0 ? (s[i] * a + p[i] / 255.f * under) / out : 0.f;
        c.put(ox + x, oy + y, mixed, out);
    });
}

struct Speck { float u, v, r, long_side, angle, shade; };
// how much of the pixel at (u, v) the speck covers
float speck_cover(const Speck& d, float u, float v, float pixel, uint32_t seed) {
    const float du = u - d.u, dv = v - d.v, reach = d.r * d.long_side;
    if (std::abs(du) > reach * 1.5f + pixel || std::abs(dv) > reach * 1.5f + pixel) return 0;
    const float a = std::cos(d.angle), b = std::sin(d.angle);
    const float ragged = 1 + 0.18f * value_noise(du / d.r * 1.5f, dv / d.r * 1.5f, seed + 1);
    const float far = std::hypot((a * du + b * dv) / d.long_side, b * du - a * dv) * ragged;
    return std::clamp((d.r - far) / std::max(pixel, 0.02f) + 0.5f, 0.f, 1.f) * std::min(2 * d.r / pixel, 1.f) * d.shade;
}

void draw_strip(Canvas c, std::string_view film_id, int threads) {
    const Stock& stock = stock_of(film_id);
    const bool turned = c.ph > c.pw, cinestill = is_cinestill(stock), fuji = stock.type == Still && is_fuji(stock);
    const float s = float(std::min(c.pw, c.ph)) / kGateHeight;   // px per mm
    const float gate = float(std::max(c.pw, c.ph)) / s, length = gate + 2 * kEnd;
    const float pixel = 1 / s;
    const Perf perf = stock.type == Cine ? kBH : kKS;
    uint32_t seed = 17;
    for (char ch : std::string_view(stock.id)) seed = hash(seed, uint8_t(ch), 3);
    const std::string_view id = stock.id;
    const Look& look = stock.kind == Bw ? kBwNegative : stock.kind == Slide ? kSlide : cinestill ? kCineStill : fuji ? kFuji
                       : id.starts_with("kodak_portra_800") ? kNegative800 : id == "kodak_portra_160" ? kNegative160 : kNegative;

    // whole perforations only, the row centred on the gate
    const int perfs = std::max(1, int((length - perf.w) / kPitch) + 1);
    const float first = length / 2 - float(perfs - 1) * kPitch / 2;

    constexpr float band = 2.6f;   // the DX code reaches between the perforations
    Band top(0, band, length, s), bottom(kFilmWidth - band, kFilmWidth, length, s);
    if (stock.type == Still) {
        if (!id.empty()) still_print(stock, top, bottom, length, seed);
    } else {
        const int repeats = int(length / kFrame / 2) + 1;
        for (int k = -repeats; k <= repeats; ++k)
            edge_print(stock, top, bottom, (length - kFrame) / 2 + float(k) * kFrame, std::max(1, kFrameNumber + k), seed);
    }
    const float halo = cinestill ? 0.075f : 0.06f;
    top.develop(0.022f, halo, true);
    bottom.develop(0.022f, halo, true);

    std::vector<Speck> specks;
    for (uint32_t i = 0; i < 5 + hash(seed, 1, 61) % 9; ++i) {   // in the rebate, never over the photo
        const auto r = [&](uint32_t k) { return unit(hash(seed, i, 62 + k)); };
        const float across = r(1) * 5.2f;
        specks.push_back({r(0) * length, r(2) < 0.5f ? across : kFilmWidth - across, 0.012f + 0.035f * r(3) * r(3), 1 + 1.5f * r(4) * r(4), r(5) * 3.14f, 0.25f + 0.45f * r(6)});
    }
    for (int i = 0; i < perfs; ++i)   // the camera's sprocket teeth press the film beside a perforation
        for (uint32_t side = 0; side < 2; ++side) {
            const auto r = [&](uint32_t k) { return unit(hash(seed, uint32_t(i) * 2 + side, 71 + k)); };
            if (stock.type != Still || stock.kind != Negative || r(0) > 0.4f) continue;
            const float out = perf.w / 2 + 0.09f + 0.2f * r(1);
            specks.push_back({first + float(i) * kPitch + (side ? out : -out), kPerfEdge + 1.95f + 0.05f * r(2), 0.018f + 0.02f * r(3), 1 + 1.3f * r(4) * r(4), 0.15f * r(5), 0.2f + 0.7f * r(6) * r(6)});
        }
    std::vector<std::array<float, 2>> hair;   // a fibre in the rebate: one film in two
    if (hash(seed, 1, 81) % 2 == 0) {
        float u = unit(hash(seed, 2, 81)) * length, v = 2.2f + 2.6f * unit(hash(seed, 3, 81)), way = 6.28f * unit(hash(seed, 4, 81));
        if (hash(seed, 5, 81) % 2) v = kFilmWidth - v;
        const float bend = 0.25f + 0.25f * unit(hash(seed, 6, 81));
        for (uint32_t i = 0; i < 14; ++i) {
            hair.push_back({u, v});
            u += 0.07f * std::cos(way), v += 0.07f * std::sin(way);
            way += bend * (i < 8 ? 1.f : -0.7f) * (0.6f + 0.8f * unit(hash(seed, i, 82)));
        }
    }
    // Fujifilm's red bars begin just past a perforation and end past the second one after it; the next begins half a frame on
    const float bar = first + perf.w / 2 + 0.12f + kPitch * float(hash(seed, 7, 61) % 4);

    // all in 8-bit sRGB, as the 120 strip
    const auto shade = [&](float u, float v, int x, int y, float* out) {
        const bool low = v > kFilmWidth / 2;
        const float edge = low ? kFilmWidth - v : v;   // mm from the film's edge
        float colour[3];
        const float lift = 1 + 0.12f * value_noise(u / 2.5f, v / 2.5f, seed) + 0.1f * std::clamp((edge - 1) / 2, -0.5f, 1.f) * (edge < 4 ? 1.f : std::max(0.f, 5.5f - edge) / 1.5f);
        for (int i = 0; i < 3; ++i) colour[i] = float(look.base[i]) * lift;

        if (fuji && stock.kind == Negative && std::abs(edge - 3.45f) < 0.7f) {
            const float from = u - bar - (low ? 0.06f : 0.f), t = from - std::floor(from / (kFrame / 2)) * (kFrame / 2);
            const float ragged = 0.05f * value_noise(edge / 0.16f, low ? 5.f : 9.f, seed + 5);   // the ends smear along the film
            const float across = std::clamp((0.555f - std::abs(edge - 3.45f)) / std::max(0.04f, pixel) + 0.5f, 0.f, 1.f);
            const float along = std::clamp((t + ragged) / 0.28f, 0.f, 1.f) * std::clamp((9.8f + ragged - t) / 0.28f, 0.f, 1.f);
            const float stripe = 0.93f + 0.07f * std::clamp(value_noise(edge / 0.16f, low ? 21.f : 25.f, seed + 6), -1.f, 1.f) + (edge < 3.25f ? -0.06f : 0.02f);
            constexpr float red[3] = {207, 24, 62};
            for (int i = 0; i < 3; ++i) colour[i] += (red[i] * stripe - colour[i]) * across * along;
        }

        auto [k, wide] = (low ? bottom : top).sample(u, v);
        if (wide > 0) {
            const float flecks = value_noise(u / 0.045f, v / 0.045f, seed + 3);
            k *= 1 - 0.04f * std::clamp(0.4f + 0.4f * flecks, 0.f, 1.f);
            const float light = 1 + 0.06f * std::clamp(value_noise(u / 11, low ? 7.f : 3.f, seed), -1.f, 1.f);   // the lamp drifts along the film
            const float warm = low ? std::clamp(1 - edge / 2.3f, 0.f, 1.f) : 0.3f;
            for (int i = 0; i < 3; ++i) {
                colour[i] += std::max(0.f, float(look.fringe[i]) - colour[i]) * std::min(1.f, wide * (cinestill ? 1.5f : 1.1f));
                colour[i] += ((float(look.ink[i]) + float(look.warm[i] - look.ink[i]) * warm) * light - colour[i]) * k;
            }
        }
        for (const Speck& d : specks) {
            const float cover = speck_cover(d, u, v, pixel, seed);
            for (int i = 0; i < 3; ++i) colour[i] += (float(look.dust[i]) - colour[i]) * cover;
        }
        for (size_t i = 0; i + 1 < hair.size(); ++i) {
            const float ax = hair[i + 1][0] - hair[i][0], ay = hair[i + 1][1] - hair[i][1], px = u - hair[i][0], py = v - hair[i][1];
            if (std::abs(px) > 0.2f || std::abs(py) > 0.2f) continue;
            const float t = std::clamp((px * ax + py * ay) / (ax * ax + ay * ay), 0.f, 1.f), far = std::hypot(px - t * ax, py - t * ay);
            const float cover = 0.3f * std::clamp((0.009f - far) / pixel + 0.5f, 0.f, 1.f) * std::min(1.f, 0.018f / pixel);
            for (int j = 0; j < 3; ++j) colour[j] += (120 - colour[j]) * cover;
        }

        const auto grain = [&](uint32_t channel) {
            return pixel >= kGrain ? noise(uint32_t(x), uint32_t(y), channel) : value_noise(u / kGrain, v / kGrain, channel);
        };
        const float strength = (3.4f + 2.f * k) * std::min(1.5f * kGrain / pixel, 1.f), shared = grain(11);
        for (uint32_t i = 0; i < 3; ++i) colour[i] += strength * (stock.kind == Bw ? shared : 0.6f * shared + 0.6f * grain(i));

        // the perforation, and the light its cut edge carries: a thin uneven line, a glow beside it, less along the film, none at the corners
        const float slot = std::clamp(std::round((u - first) / kPitch), 0.f, float(perfs - 1));
        const float du = u - first - slot * kPitch, dv = v - (low ? kFilmWidth - kPerfEdge - perf.h / 2 : kPerfEdge + perf.h / 2);
        const float d = stock.type == Cine ? bell_howell(du, dv, perf.w / 2, perf.h / 2, perf.r) : rounded_rect(du, dv, perf.w / 2, perf.h / 2, perf.r);
        if (d < 0.4f) {
            const bool side = std::abs(du) - perf.w / 2 > std::abs(dv) - perf.h / 2;
            const uint32_t which = uint32_t(slot) * 8 + (low ? 4 : 0) + (side ? 2 : 0) + ((side ? du : dv) > 0 ? 1 : 0);
            const float across = side ? std::abs(dv) / (perf.h / 2) : std::abs(du) / (perf.w / 2);
            const float corner = 1 - std::clamp((across - 0.55f) / 0.4f, 0.f, 1.f);
            const float uneven = std::clamp(0.85f + 0.13f * value_noise((side ? v : u) / 0.3f, float(which) * 3, seed + 4), 0.2f, 1.3f);
            const float light = (side ? 1.f : 0.5f) * (0.25f + 0.75f * corner) * uneven * (0.65f + 0.5f * unit(hash(seed, which, 91)));
            const float at = std::max(d, 0.f), line = std::exp(-std::pow((at - 0.012f) / 0.026f, 2.f)) * std::min(1.f, 0.05f / pixel), glow = std::exp(-std::pow(at / 0.085f, 2.f));
            const bool flare = cinestill && side && hash(seed, which, 92) % 5 == 0;   // light under the film
            const float under = 1 - k;   // over the print it is lost
            for (int i = 0; i < 3; ++i) {
                colour[i] += std::max(0.f, float(look.glow[i]) - colour[i]) * std::min(1.f, glow * light) * under;
                colour[i] += std::max(0.f, float(look.rim[i]) - colour[i]) * std::min(1.f, line * light) * under;
                if (flare) colour[i] += std::max(0.f, float(look.ink[i]) + 14 - colour[i]) * std::min(1.f, std::exp(-std::pow(at / 0.045f, 2.f)) * light) * corner;
                colour[i] += (float(look.warm[i]) * (i == 0 ? 0.95f : i == 1 ? 0.7f : 0.45f) - colour[i]) * 0.6f * std::exp(-at / 0.04f) * k;   // the print burns warm at the cut
                colour[i] *= 1 - std::clamp(0.5f - d / pixel, 0.f, 1.f);
            }
        }
        for (int i = 0; i < 3; ++i) out[i] = colour[i] / 255;
    };

    // the gate's edges are not ruled; all of it, and its softness, is inside the photo
    const auto uneven = [&](float t, uint32_t side) {
        return std::max(0.f, 0.03f + 0.0015f * value_noise(t / 1.5f, float(side) * 9, seed + 2) + 0.014f * value_noise(t / 7, float(side) * 9 + 4, seed + 2));
    };
    const float soft = std::max(0.05f, pixel);
    const float cx = c.mx + float(c.pw) / 2, cy = c.my + float(c.ph) / 2;
    parallel_chunks(c.out.h, threads, [&](int from, int to) {
        for (int y = from; y < to; ++y)
            for (int x = 0; x < c.out.w; ++x) {
                const float a = (float(x) + 0.5f - cx) / s, b = (float(y) + 0.5f - cy) / s;   // mm from the photo's centre
                const float along = turned ? -b : a, across = turned ? a : b;
                float alpha = 1;
                if (c.in_photo(x, y)) {
                    if (std::min(gate / 2 - std::abs(along), kGateHeight / 2 - std::abs(across)) > 0.6f + soft) continue;   // past the deepest corner
                    const float qu = std::abs(along) + uneven(across, along < 0 ? 0 : 1), qv = std::abs(across) + uneven(along, across < 0 ? 2 : 3);
                    alpha = std::clamp(rounded_rect(qu, qv, gate / 2, kGateHeight / 2, kGateRadius) / soft + 1, 0.f, 1.f);
                }
                if (alpha <= 0) continue;
                float rgb[3];
                shade(along + length / 2, across + kFilmWidth / 2, x, y, rgb);
                c.put(x, y, rgb, alpha);
            }
    });
}

// ---- 120 film: medium format -------------------------------------------------------------------------------------------------

struct Colours120 { int base[3], ink[3], fringe[3], old[3], dust[3]; };   // fringe: round the print; old: what the print drifts towards
constexpr Colours120 kNegative120{{6, 3, 2}, {250, 200, 100}, {215, 110, 45}, {175, 75, 45}, {120, 110, 100}};
constexpr Colours120 kFujiNegative120{{6, 3, 2}, {235, 172, 28}, {170, 85, 5}, {205, 130, 15}, {120, 110, 100}};
constexpr Colours120 kBw120{{3, 3, 3}, {170, 170, 170}, {}, {140, 140, 140}, {120, 120, 120}};
constexpr Colours120 kSlide120{{4, 3, 3}, {245, 180, 85}, {}, {210, 120, 60}, {0, 0, 0}};
constexpr Colours120 kFujiSlide120{{4, 3, 3}, {255, 225, 60}, {}, {250, 212, 48}, {0, 0, 0}};

const Stock120 stock120_of(const Stock& s) {
    for (const Stock120& m : kStocks120)
        if (s.id == std::string_view(m.id)) return m;
    return {s.id, Layout::Plain, nullptr};
}

void draw_film120(Canvas c, std::string_view film_id, int threads) {
    const Stock& stock = stock_of(film_id);
    Stock120 film = stock120_of(stock);
    const std::string name = edge_name(film_id, true);
    film.name = name.c_str();
    const bool turned = c.ph > c.pw;
    const float s = float(std::min(c.pw, c.ph)) / kGate120, pixel = 1 / s;   // px per mm
    const float gate = float(std::max(c.pw, c.ph)) / s, length = gate + 2 * kEnd120;
    uint32_t seed = 120;
    for (char ch : std::string_view(stock.id)) seed = hash(seed, uint8_t(ch), 3);

    Band top(0, kBand120, length, s), bottom(kFilm120 - kBand120, kFilm120, length, s);
    if (!name.empty()) edge_print_120(film, stock.kind, top, bottom, length / 2, seed);
    top.develop(0.045f, 0.085f, true);
    bottom.develop(0.045f, 0.085f, true);

    const Colours120& look = stock.kind == Bw ? kBw120
                             : stock.kind == Slide ? (film.layout == Layout::FujiSlide ? kFujiSlide120 : kSlide120)
                                                   : (film.layout == Layout::Fuji ? kFujiNegative120 : kNegative120);

    std::vector<Speck> specks;
    for (uint32_t i = 0; i < hash(seed, 1, 31) % 7; ++i) {   // in the rebate, never over the photo
        const auto r = [&](uint32_t k) { return unit(hash(seed, i, 32 + k)); };
        const float across = r(1) * 2.4f;
        specks.push_back({r(0) * length, r(2) < 0.5f ? across : kFilm120 - across, 0.015f + 0.075f * r(3) * r(3), 1 + r(4), r(5) * 3.14f, 0.2f + 0.4f * r(6)});
    }

    const float mottle = film.layout == Layout::Ilford ? 0.3f : 0.1f;   // the print's own unevenness
    // all in 8-bit sRGB: the measured edges of the print are as soft towards the light as towards the dark there
    const auto shade = [&](float u, float v, int x, int y, float* out) {
        const bool low = v > kFilm120 / 2;
        const float along = u - length / 2;
        auto [k, wide] = (low ? bottom : top).sample(u, v);
        float colour[3];
        for (int i = 0; i < 3; ++i) colour[i] = float(look.base[i]);
        if (wide > 0) {
            k *= 1 - mottle * std::clamp(0.5f + 0.2f * value_noise(u / 0.3f, v / 0.3f, seed + 3), 0.f, 1.f);
            // the lamps and the development drift along the film
            const float light = 1 + 0.15f * std::clamp(value_noise(along / 45, low ? 7.f : 3.f, seed), -1.f, 1.f);
            const float hue = std::clamp(0.08f + 0.2f * value_noise(along / 45, low ? 17.f : 13.f, seed), 0.f, 0.3f);
            for (int i = 0; i < 3; ++i) {
                if (look.fringe[0]) colour[i] += (float(look.fringe[i]) * light - colour[i]) * wide;
                colour[i] += ((float(look.ink[i]) + float(look.old[i] - look.ink[i]) * hue) * light - colour[i]) * k;
            }
        }
        for (const Speck& d : specks) {
            const float cover = speck_cover(d, u, v, pixel, seed);
            for (int i = 0; i < 3; ++i) colour[i] += (float(look.dust[i]) - colour[i]) * cover;
        }
        const auto grain = [&](uint32_t channel) {
            return pixel >= kGrain ? noise(uint32_t(x), uint32_t(y), channel) : value_noise(u / kGrain, v / kGrain, channel);
        };
        const float strength = (1.2f + 6 * k) * std::min(1.5f * kGrain / pixel, 1.f), shared = grain(11);
        for (uint32_t i = 0; i < 3; ++i) out[i] = (colour[i] + strength * (stock.kind == Bw ? shared : 0.7f * shared + 0.6f * grain(i))) / 255;
    };

    // Each edge of the gate has its own small unevenness; all of it, and its softness, is inside the photo.
    const auto uneven = [&](float t, uint32_t side) {
        return std::max(0.f, 0.05f + 0.005f * value_noise(t / 0.8f, float(side) * 9, seed + 2) + 0.016f * value_noise(t / 6, float(side) * 9 + 4, seed + 2));
    };
    const float soft = std::max(0.13f, pixel);
    const float cx = c.mx + float(c.pw) / 2, cy = c.my + float(c.ph) / 2;
    parallel_chunks(c.out.h, threads, [&](int from, int to) {
        for (int y = from; y < to; ++y)
            for (int x = 0; x < c.out.w; ++x) {
                const float a = (float(x) + 0.5f - cx) / s, b = (float(y) + 0.5f - cy) / s;   // mm from the photo's centre
                const float along = turned ? -b : a, across = turned ? a : b;
                float alpha = 1;
                if (c.in_photo(x, y)) {
                    const float du = gate / 2 - std::abs(along), dv = kGate120 / 2 - std::abs(across);
                    if (std::min(du, dv) > 0.6f + soft) continue;   // past the deepest corner
                    const float qu = std::abs(along) + uneven(across, along < 0 ? 0 : 1), qv = std::abs(across) + uneven(along, across < 0 ? 2 : 3);
                    const float t = std::clamp(rounded_rect(qu, qv, gate / 2, kGate120 / 2, 0.3f) / soft + 1, 0.f, 1.f);
                    alpha = t * t * (3 - 2 * t);
                }
                if (alpha <= 0) continue;
                float rgb[3];
                shade(along + length / 2, across + kFilm120 / 2, x, y, rgb);
                c.put(x, y, rgb, alpha);
            }
    });
}

// A white plastic slide mount, aged and used, on a light ground with the light from the top left. The mount is a height field:
// what is drawn is its slope towards the light. Sizes from photographs of mounts; the wear is made up.
void draw_slide(Canvas c, std::string_view film_id, int threads, bool black_ground) {
    const bool turned = c.ph > c.pw;
    const float s = float(std::max(c.pw, c.ph)) / kMountWindow, pixel = 1 / s;   // px per mm
    const float wx = float(c.pw) / s / 2, wy = float(c.ph) / s / 2;
    const bool roomy = std::min(wx, wy) < 13;   // for the moulded frame round the window and the thumb's hollow
    uint32_t seed = 50;
    for (char ch : film_id) seed = hash(seed, uint8_t(ch), 3);
    const auto smooth = [](float t) {
        t = std::clamp(t, 0.f, 1.f);
        return t * t * (3 - 2 * t);
    };
    const auto bell = [](float x) { return std::exp(-x * x); };

    // the stamp: the film's name between the two pins, each letter inked as it came
    constexpr float kRow = 5.4f, kPin = 1.45f, kCap = 1.75f;   // the middle of the row from the mount's edge; the pin's radius
    Band stamp(kRow - 2, kRow + 2, kMount, s);
    if (const std::string name = edge_name(film_id); !name.empty()) {
        Face face = kWord35;
        face.wide = 0.92f, face.tracking = 0.12f;
        const float whole = measure(name, kCap, face);
        const float squeeze = std::min(1.f, 28 / whole);
        face.wide *= squeeze, face.tracking *= squeeze;
        uint32_t letter = 0;
        stamp.text(name, (kMount - whole * squeeze) / 2, kRow + kCap / 2, kCap, face, [&] { return 0.72f + 0.28f * unit(hash(seed, letter++, 71)); });
    }
    stamp.develop(0.03f, 0.1f);

    struct Scratch { float x, y, dx, dy, length, width, shade; };
    std::vector<Scratch> scratches;
    for (uint32_t i = 0; i < 40; ++i) {
        const auto r = [&](uint32_t k) { return unit(hash(seed, i, 100 + k)); };
        const float turn = r(2) * 6.283f;
        scratches.push_back({r(0) * kMount - 25, r(1) * kMount - 25, std::cos(turn), std::sin(turn), 1 + 13 * r(3) * r(3), 0.012f + 0.03f * r(4) * r(4), (r(5) < 0.55f ? -1 : 0.6f) * (0.05f + 0.13f * r(6))});
    }
    std::vector<Speck> specks;
    for (uint32_t i = 0; i < 46; ++i) {
        const auto r = [&](uint32_t k) { return unit(hash(seed, i, 200 + k)); };
        specks.push_back({r(0) * kMount - 25, r(1) * kMount - 25, 0.02f + 0.1f * r(2) * r(2) * r(2), 1 + 1.6f * r(3), r(4) * 3.14f, 0.15f + 0.5f * r(5)});
    }

    // a point (a, b) from the middle, as seen -> the mount's own row and column (it is turned with an upright photo)
    const auto own = [&](float a, float b) { return turned ? std::array{-b, a} : std::array{a, b}; };
    const auto pin = [&](float u, float v) { return std::hypot(std::abs(u) - (25 - kRow), v + 25 - kRow); };
    const auto thumb = [&](float u, float v) { return std::hypot(u, v - 19.6f); };
    const auto height = [&](float a, float b) {
        const auto [u, v] = own(a, b);
        const float in = -rounded_rect(a, b, 25, 25, kMountCorner), rim = 1 - std::clamp(in / 0.55f, 0.f, 1.f);
        float h = -0.3f * rim * rim - 0.02f * (1 - smooth((in - 1.1f) / 0.3f));
        if (roomy) {
            h -= 0.05f * (1 - smooth(rounded_rect(a, b, wx + 2.6f, wy + 2.6f, 0.7f) / 0.32f + 0.5f));
            h -= 0.12f * (1 - smooth((thumb(u, v) - 3.3f) / 0.5f));
        }
        const float p = pin(u, v);
        h -= 0.13f * (1 - smooth((p - kPin) / 0.16f + 0.5f)) - 0.05f * bell((p - kPin - 0.16f) / 0.12f);
        const float lip = 1 - std::clamp(rounded_rect(a, b, wx, wy, 0.35f) / 0.32f, 0.f, 1.f);
        h -= 0.12f * lip * lip;
        const float fine = std::min(1.f, 0.08f / pixel);   // the moulded grain, gone when a pixel holds it whole
        return h + fine * (0.0021f * value_noise(u / 0.24f, v / 0.24f, seed + 1) + 0.0011f * value_noise(u / 0.1f, v / 0.1f, seed + 2)) + 0.007f * value_noise(u / 3, v / 3, seed + 3);
    };

    const Colour ground = black_ground ? Colour{} : kWhite;
    const float cx = c.mx + float(c.pw) / 2, cy = c.my + float(c.ph) / 2, step = std::max(pixel, 0.03f);
    parallel_chunks(c.out.h, threads, [&](int from, int to) {
        for (int y = from; y < to; ++y)
            for (int x = 0; x < c.out.w; ++x) {
                const float a = (float(x) + 0.5f - cx) / s, b = (float(y) + 0.5f - cy) / s;
                float rgb[3];
                const float window = rounded_rect(a, b, wx, wy, 0.35f);
                constexpr float kWall = 0.26f;   // of the window's thickness that is seen
                if (c.in_photo(x, y) && window < -kWall - 1.2f) continue;
                const float out = rounded_rect(a, b, 25, 25, kMountCorner);

                // the ground, darker under the mount and past it on the side away from the light
                const float low = 0.27f * bell(std::max(0.f, rounded_rect(a - 0.35f, b - 0.5f, 25, 25, kMountCorner)) / 1.05f) + 0.3f * std::exp(-std::max(0.f, rounded_rect(a - 0.06f, b - 0.09f, 25, 25, kMountCorner)) / 0.16f);
                const float under = 1 - low * std::clamp((kMountGround / 2 - std::max(std::abs(a), std::abs(b))) / 1.2f, 0.f, 1.f);
                for (int i = 0; i < 3; ++i) rgb[i] = ground[size_t(i)] * under;

                const float cover = std::clamp(0.5f - out / pixel, 0.f, 1.f);
                float alpha = 1;
                if (cover > 0) {
                    const auto [u, v] = own(a, b);
                    const float here = height(a, b), slope = (height(a + step, b) + height(a, b + step) - 2 * here) / step;
                    float light = std::clamp(1 + 0.55f * slope, 0.56f, 1.045f) * (1.01f - 0.045f * (a + b) / 50);
                    // age: yellow in clouds and from the edges in; the dirt of fingers at the edges, in the grain and the hollows
                    const float in = std::max(0.f, -out), cloud = value_noise(u / 13, v / 13, seed + 4), patch = value_noise(u / 4.5f, v / 4.5f, seed + 5);
                    const float age = std::clamp(0.2f + 0.1f * cloud + 0.04f * patch + 0.22f * std::exp(-in / 2.4f), 0.f, 1.f);
                    const float smear = std::clamp(0.5f + 0.35f * value_noise(u / 1.7f, v / 1.7f, seed + 6) + 0.25f * value_noise(u / 0.5f, v / 0.5f, seed + 7), 0.f, 1.4f);
                    const float p = pin(u, v), hollow = 0.3f * bell((p - kPin) / 0.13f) + (roomy ? 0.16f * bell((thumb(u, v) - 3.45f) / 0.2f) + 0.1f * bell(rounded_rect(a, b, wx + 2.6f, wy + 2.6f, 0.7f) / 0.16f) : 0.f);
                    const float pits = std::clamp(-value_noise(u / 0.24f, v / 0.24f, seed + 1) - 0.4f, 0.f, 1.5f) * 0.03f * std::min(1.f, 0.08f / pixel);
                    const float dirt = std::clamp((0.2f * std::exp(-in / 0.45f) + 0.035f * std::exp(-in / 3) + 0.03f * std::clamp(patch - 0.5f, 0.f, 1.f) + 0.1f * std::exp(-std::max(0.f, window) / 0.35f)) * smear + hollow * (0.5f + 0.5f * smear) + pits, 0.f, 0.7f);
                    float face[3];
                    constexpr float fresh[3] = {238, 236, 229}, old[3] = {218, 205, 175}, grime[3] = {104, 90, 72}, ink[3] = {52, 48, 66};
                    for (int i = 0; i < 3; ++i) face[i] = fresh[i] + (old[i] - fresh[i]) * age, face[i] += (grime[i] - face[i]) * dirt;

                    if (auto [k, wide] = stamp.sample(u + 25, v + 25); wide > 0) {   // the ink misses the pits and thins in patches
                        const float grip = std::clamp(0.86f + 0.2f * value_noise(u / 0.24f, v / 0.24f, seed + 1) + 0.16f * value_noise(u / 1.3f, v / 1.3f, seed + 8), 0.12f, 1.f);
                        for (int i = 0; i < 3; ++i) face[i] += (ink[i] - face[i]) * std::min(1.f, 0.86f * k * grip + 0.05f * wide);
                    }
                    for (const Scratch& q : scratches) {
                        const float along = (a - q.x) * q.dx + (b - q.y) * q.dy, away = std::abs((b - q.y) * q.dx - (a - q.x) * q.dy + 0.004f * along * along);
                        if (along < 0 || along > q.length || away > q.width + pixel) continue;
                        const float ends = std::min(1.f, 4 * std::min(along, q.length - along) / q.length);
                        light *= 1 + q.shade * ends * std::clamp((q.width - away) / pixel + 0.5f, 0.f, 1.f) * std::min(1.f, 2 * q.width / pixel);
                    }
                    for (const Speck& d : specks) {
                        const float k = speck_cover(d, a, b, pixel, seed);
                        for (int i = 0; i < 3; ++i) face[i] += (grime[i] * 0.6f - face[i]) * k;
                    }
                    const float grain = 1.3f * noise(uint32_t(x), uint32_t(y), seed + 9);
                    for (int i = 0; i < 3; ++i) rgb[i] += ((face[i] * light + grain) / 255 - rgb[i]) * cover;

                    if (window < pixel) {   // the window: its wall, in shade where it turns from the light, and the mount's shadow on the film
                        const float ex = wx - std::abs(a), ey = wy - std::abs(b), across = std::clamp((ey - ex) / 0.05f + 0.5f, 0.f, 1.f);
                        const float lit = (a > 0 ? 1.f : 0.f) * across + (b > 0 ? 1.f : 0.f) * (1 - across);
                        const float deep = std::clamp(-window / kWall, 0.f, 1.f), wall = std::clamp(0.5f - window / pixel, 0.f, 1.f), film = std::clamp((-window - kWall) / std::max(pixel, 0.03f) + 0.5f, 0.f, 1.f);
                        constexpr float dark[3] = {126, 104, 80}, bright[3] = {250, 246, 236};
                        for (int i = 0; i < 3; ++i) {
                            const float w = (dark[i] * (1 - 0.35f * deep) * (1 - lit) + bright[i] * (1 - 0.16f * deep) * lit) / 255;
                            rgb[i] += (w - rgb[i]) * wall;
                        }
                        const float left = a + wx - kWall, above = b + wy - kWall, right = wx - kWall - a, below = wy - kWall - b;
                        const float shadow = std::max(0.62f * (1 - smooth(std::min(left, above * 0.92f) / 0.75f)), 0.45f * bell(std::max(0.f, std::min(right, below)) / 0.09f));
                        // over the film only a shadow, which is black
                        alpha = 1 - film + film * shadow;
                        if (alpha <= 0) continue;
                        for (float& k : rgb) k *= (1 - film) / alpha;
                    }
                }
                c.put(x, y, rgb, alpha);
            }
    });
}

}  // namespace

std::array<uint8_t, 3> flat_border_colour(bool black) {
    return black ? std::array{byte(kBlack), byte(kBlack), byte(kBlack)} : std::array{byte(kWhite[0]), byte(kWhite[1]), byte(kWhite[2])};
}

std::string edge_name(std::string_view film_id, bool film120) {
    if (film120)
        if (const Stock120 m = stock120_of(stock_of(film_id)); m.name) return m.name;
    std::string out;
    for (const char* w : stock_of(film_id).words)
        if (w) out += out.empty() ? std::string(w) : " " + std::string(w);
    return out;
}

BorderMargins border_margins(int w, int h, const BorderSettings& b, std::string_view film_id) {
    (void)film_id;
    return margins_of(w, h, b);
}

std::pair<int, int> bordered_photo_size(int w, int h, int out_long, const BorderSettings& b, std::string_view film_id) {
    const bool wide = w >= h;
    const double aspect = double(std::min(w, h)) / std::max(1, std::max(w, h));
    std::pair<int, int> best{1, 1};
    int best_long = 0;
    for (int l = out_long; l >= 1; --l) {
        const int near = std::max(1, int(std::lround(l * aspect)));
        for (int s : {near, near - 1, near + 1}) {
            if (s < 1 || s > l) continue;
            const int pw = wide ? l : s, ph = wide ? s : l;
            const BorderMargins m = border_margins(pw, ph, b, film_id);
            const int total = std::max(pw + 2 * m.x, ph + 2 * m.y);
            if (total == out_long) return {pw, ph};
            if (total < out_long && total > best_long) best = {pw, ph}, best_long = total;
        }
        if (best_long && l + 8 < std::max(best.first, best.second)) break;   // no exact size: the nearest below
    }
    return best;
}

BorderPicture draw_border(int photo_w, int photo_h, const BorderSettings& b, std::string_view film_id, int threads, bool black_ground) {
    const BorderMargins m = margins_of(photo_w, photo_h, b);
    BorderPicture out{photo_w + 2 * m.x, photo_h + 2 * m.y, {}};
    out.rgba.assign(size_t(out.w) * size_t(out.h) * 4, 0);
    if (b.style == "none") return out;
    const Canvas c{out, m.x, m.y, photo_w, photo_h};
    if (b.style == "film35") draw_strip(c, film_id, threads);
    else if (b.style == "film120") draw_film120(c, film_id, threads);
    else if (b.style == "slide") draw_slide(c, film_id, threads, black_ground);
    else if (b.style == "film") draw_film_edge(c, threads);
    else {
        const Colour flat = b.style == "white" ? kWhite : Colour{kBlack, kBlack, kBlack};
        parallel_chunks(out.h, threads, [&](int from, int end) {
            Canvas to = c;
            for (int y = from; y < end; ++y)
                for (int x = 0; x < out.w; ++x)
                    if (!to.in_photo(x, y)) to.put(x, y, {flat[0], flat[1], flat[2]}, 1);
        });
    }
    return out;
}

}  // namespace otaru::app
