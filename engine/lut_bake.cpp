#include "engine/lut_bake.hpp"

#include "engine/paths.hpp"

#include <cmath>
#include <format>
#include <stdexcept>
#include <utility>

namespace otaru {

namespace {

constexpr LutSpace kSpaces[] = {LutSpace::Srgb,     LutSpace::DisplayP3, LutSpace::AdobeRgb,
                                LutSpace::ProPhoto, LutSpace::Rec709G24, LutSpace::DwgIntermediate};

bool known(LutSpace s) { return int(s) >= 0 && int(s) < int(std::size(kSpaces)); }

void require_known(LutSpace s, const char* field) {
    if (!known(s)) throw std::invalid_argument(std::format("LUT {}: not a LUT space ({})", field, int(s)));
}

double spow(double x, double p) { return x < 0 ? -std::pow(-x, p) : std::pow(x, p); }

// DaVinci Intermediate (colour 0.4.7 CONSTANTS_DAVINCI_INTERMEDIATE, P15-R12)
constexpr double kDiA = 0.0075, kDiB = 7.0, kDiC = 0.07329248, kDiM = 10.44426855, kDiLinCut = 0.00262409,
                 kDiLogCut = 0.02740668;

// colour's normalised_primary_matrix: the columns are the primaries' XYZ scaled so that RGB (1, 1, 1) is the white.
Mat3 primaries_matrix(Vec2 r, Vec2 g, Vec2 b, Vec2 w) {
    Mat3 p;
    const Vec2 xy[3] = {r, g, b};
    for (size_t j = 0; j < 3; ++j) {
        const Vec3 c = xy_to_XYZ(xy[j]);
        for (size_t i = 0; i < 3; ++i) p.m[i][j] = c[i];
    }
    const Vec3 s = inverse(p) * xy_to_XYZ(w);
    for (size_t i = 0; i < 3; ++i)
        for (size_t j = 0; j < 3; ++j) p.m[i][j] *= s[j];
    return p;
}

ColourSpace from_primaries(Vec2 r, Vec2 g, Vec2 b, Vec2 w) {
    const Mat3 m = primaries_matrix(r, g, b, w);
    return {w, m, inverse(m)};
}

std::string_view label(LutSpace s) {
    switch (s) {
        case LutSpace::Srgb: return "sRGB";
        case LutSpace::DisplayP3: return "Display P3";
        case LutSpace::AdobeRgb: return "Adobe RGB (1998)";
        case LutSpace::ProPhoto: return "ProPhoto RGB";
        case LutSpace::Rec709G24: return "Rec.709 Gamma 2.4";
        case LutSpace::DwgIntermediate: return "DaVinci Wide Gamut / DaVinci Intermediate";
    }
    return "?";
}

}  // namespace

std::string_view lut_space_name(LutSpace s) {
    switch (s) {
        case LutSpace::Srgb: return "srgb";
        case LutSpace::DisplayP3: return "display_p3";
        case LutSpace::AdobeRgb: return "adobe_rgb";
        case LutSpace::ProPhoto: return "prophoto";
        case LutSpace::Rec709G24: return "rec709_g24";
        case LutSpace::DwgIntermediate: return "dwg_intermediate";
    }
    throw std::invalid_argument(std::format("not a LUT space ({})", int(s)));
}

LutSpace lut_space_from(std::string_view name) {
    for (LutSpace s : kSpaces)
        if (lut_space_name(s) == name) return s;
    throw std::invalid_argument(std::format("not a LUT space: '{}'", name));
}

ColourSpace lut_colour_space(LutSpace s, const Baked& baked) {
    switch (s) {
        case LutSpace::Srgb: return baked.outputs.at("sRGB").space;
        case LutSpace::DisplayP3: return baked.outputs.at("Display P3").space;
        case LutSpace::AdobeRgb: return baked.outputs.at("Adobe RGB (1998)").space;
        case LutSpace::ProPhoto: return baked.outputs.at("ProPhoto RGB").space;
        case LutSpace::Rec709G24: return from_primaries({0.64, 0.33}, {0.30, 0.60}, {0.15, 0.06}, {0.3127, 0.3290});
        case LutSpace::DwgIntermediate:
            return from_primaries({0.8000, 0.3130}, {0.1682, 0.9877}, {0.0790, -0.1155}, {0.3127, 0.3290});
    }
    throw std::invalid_argument(std::format("not a LUT space ({})", int(s)));
}

double lut_decode(LutSpace s, double v) {
    switch (s) {
        case LutSpace::Srgb:
        case LutSpace::DisplayP3: return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
        case LutSpace::AdobeRgb: return spow(v, 563.0 / 256.0);
        case LutSpace::ProPhoto: return v < 16.0 / 512.0 ? v / 16.0 : std::pow(v, 1.8);   // ROMM, E_t = 1/512
        case LutSpace::Rec709G24: return spow(v, 2.4);
        case LutSpace::DwgIntermediate: return v <= kDiLogCut ? v / kDiM : std::exp2(v / kDiC - kDiB) - kDiA;
    }
    throw std::invalid_argument(std::format("not a LUT space ({})", int(s)));
}

double lut_encode(LutSpace s, double l) {
    switch (s) {
        case LutSpace::Srgb:
        case LutSpace::DisplayP3: return l <= 0.0031308 ? 12.92 * l : 1.055 * std::pow(l, 1 / 2.4) - 0.055;
        case LutSpace::AdobeRgb: return spow(l, 256.0 / 563.0);
        case LutSpace::ProPhoto: return l < 1.0 / 512.0 ? 16.0 * l : std::pow(l, 1 / 1.8);
        case LutSpace::Rec709G24: return spow(l, 1 / 2.4);
        case LutSpace::DwgIntermediate: return l <= kDiLinCut ? l * kDiM : kDiC * (std::log2(l + kDiA) + kDiB);
    }
    throw std::invalid_argument(std::format("not a LUT space ({})", int(s)));
}

std::string lut_render_space(LutSpace output) {
    switch (output) {
        case LutSpace::Srgb:
        case LutSpace::Rec709G24: return "sRGB";   // BT.709 primaries and D65: re-encoded on the CPU (P15-R12)
        case LutSpace::DisplayP3: return "Display P3";
        case LutSpace::AdobeRgb: return "Adobe RGB (1998)";
        case LutSpace::ProPhoto: return "ProPhoto RGB";
        case LutSpace::DwgIntermediate: break;
    }
    throw std::invalid_argument(std::format("LUT output_space: {} is not an output space", int(output)));
}

void check_lut_spec(const LutSpec& spec) {
    if (spec.size < 2 || spec.size > 129)
        throw std::invalid_argument(std::format("LUT size: {} is outside [2, 129]", spec.size));
    require_known(spec.input_space, "input_space");
    require_known(spec.output_space, "output_space");
    (void)lut_render_space(spec.output_space);
    if (!(std::abs(spec.exposure_ev) <= 20))   // NaN fails too
        throw std::invalid_argument(std::format("LUT exposure_ev: {} is outside [-20, 20]", spec.exposure_ev));
}

RenderSettings lut_settings(const RenderSettings& s, const LutSpec& spec) {
    check_lut_spec(spec);
    RenderSettings r = s;
    r.spatial_effects = false;
    r.stochastic_effects = false;
    r.auto_exposure = false;
    r.ae_ev = 0;
    r.exposure_ev = spec.exposure_ev;
    r.film_exposure_ev = 0;
    r.print_exposure = 1;
    r.y_filter_shift = r.m_filter_shift = 0;
    r.boost_ev = 0;
    r.wb_custom = false;
    r.scene_curve = {};
    r.tone_curve = {};
    r.edit = {};
    r.marks = {};
    r.scene = {};      // P18-R3: a .cube LUT holds the film's shape only
    r.sharpen = {};    // P19-R2: nor the sharpening
    r.lens = {};       // P20-R2: nor the lens correction
    r.transform = {};  // P21-R2: nor the transform
    r.geometry = {};   // P15c-R10: a .cube LUT ignores the crop and rotation
    r.masks = {};      // P24-R10: nor the masks
    r.output_space = lut_render_space(spec.output_space);
    return r;
}

void lut_digest(Digested& d) {
    d.print_exposure_compensation = false;
    d.preflash_exposure = 0;
}

Mat3 lut_input_matrix(LutSpace input, const Baked& baked, bool film) {
    const ColourSpace in = lut_colour_space(input, baked);
    if (!film)   // the inverse of neutral.comp's ACES -> output chain (CAT02 white adaptation)
        return baked.aces.xyz_to_rgb *
               von_kries(baked.cat02, xy_to_XYZ(in.whitepoint), xy_to_XYZ(baked.aces.whitepoint)) * in.rgb_to_xyz;
    // expose's first matrix is m_first . aces_to_prophoto, m_first = CAT16(ProPhoto white -> film reference light) .
    // ProPhoto RGB -> XYZ; with this matrix in front the chain is CAT16(input white -> reference light) . input RGB -> XYZ,
    // spektrafilm's own input conversion (_rgb_to_tc_b, utils/spectral_upsampling.py:139@28bf883): von Kries in one cone
    // space composes exactly.
    return inverse(baked.aces_to_prophoto) * inverse(baked.prophoto.rgb_to_xyz) *
           von_kries(baked.cat16, xy_to_XYZ(in.whitepoint), xy_to_XYZ(baked.prophoto.whitepoint)) * in.rgb_to_xyz;
}

std::vector<float> lut_grid_aces(const LutSpec& spec, const Baked& baked, bool film) {
    check_lut_spec(spec);
    const Mat3 m = lut_input_matrix(spec.input_space, baked, film);
    const int n = spec.size;
    std::vector<double> axis(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) axis[size_t(i)] = lut_decode(spec.input_space, double(i) / (n - 1));
    std::vector<float> out;
    out.reserve(size_t(n) * n * n * 3);
    for (int b = 0; b < n; ++b)
        for (int g = 0; g < n; ++g)
            for (int r = 0; r < n; ++r) {   // R fastest
                const Vec3 a = m * Vec3{axis[size_t(r)], axis[size_t(g)], axis[size_t(b)]};
                out.insert(out.end(), {float(a[0]), float(a[1]), float(a[2])});
            }
    return out;
}

Lut bake_lut(Pipeline& pipe, const RenderSettings& s, const LutSpec& spec, const Baked& baked, OutputGamut gamut,
             std::string_view title) {
    Digested d = digest(lut_settings(s, spec), data_dir());
    const bool film = d.s.has_film();
    lut_digest(d);
    pipe.configure(std::move(d));
    pipe.set_output_gamut(gamut);
    const int n = spec.size;
    Lut l{n, std::string(title), pipe.render(lut_grid_aces(spec, baked, film), n * n, n).rgb_out};
    lut_finish(l.rgb, spec.output_space);
    return l;
}

void lut_finish(std::vector<float>& rgb, LutSpace output) {
    const bool g24 = output == LutSpace::Rec709G24;
    for (float& v : rgb) {
        if (g24 && std::isfinite(v)) v = float(lut_encode(LutSpace::Rec709G24, lut_decode(LutSpace::Srgb, v)));
        if (!std::isfinite(v)) v = 0;
    }
}

std::string lut_comment(const RenderSettings& s, const LutSpec& spec, OutputGamut gamut, std::string_view app_version) {
    std::string print = !s.has_film()             ? "none"
                        : s.scan_film && s.invert ? "Invert (the negative scanned and inverted, no print)"   // plan 29 task 4
                        : s.scan_film             ? "scanned directly (no print)"
                                                  : s.print;
    if (s.has_film() && !s.scan_film && !paper_grades(data_dir(), s.print).empty()) print += ", grade " + s.paper_grade;
    return std::format("OTARU {} film look LUT (spektrafilm)\n"
                       "film: {}  print: {}\n"
                       "input: {}  output: {}\n"
                       "exposure: {:+.2f} EV\n"
                       "output gamut: {}\n"
                       "not baked: auto exposure, film exposure, print exposure, Y/M filter shifts, highlight boost, "
                       "grain, glare, halation, mist, blurs, unsharp mask, white balance, scene curve, tone curve, "
                       "edit layer, border, date stamp, light leak",
                       app_version, s.has_film() ? s.film : "none", print, label(spec.input_space),
                       label(spec.output_space), spec.exposure_ev, output_gamut_name(gamut));
}

std::string cube_text(const Lut& lut, std::string_view comment_lines) {
    const size_t n = size_t(lut.size);
    if (lut.size < 2 || lut.rgb.size() != n * n * n * 3)
        throw std::invalid_argument(std::format("cube_text: rgb holds {} values, not 3 x {}^3", lut.rgb.size(), lut.size));
    std::string t;
    while (!comment_lines.empty()) {
        const size_t e = comment_lines.find('\n');
        t += std::format("# {}\n", comment_lines.substr(0, e));
        comment_lines = e == std::string_view::npos ? std::string_view{} : comment_lines.substr(e + 1);
    }
    std::string title = lut.title;
    for (char& c : title)
        if (c == '"' || c == '\n' || c == '\r') c = '\'';
    t += std::format("TITLE \"{}\"\nDOMAIN_MIN 0 0 0\nDOMAIN_MAX 1 1 1\nLUT_3D_SIZE {}\n", title, lut.size);
    for (size_t i = 0; i < lut.rgb.size(); i += 3)
        t += std::format("{:.10g} {:.10g} {:.10g}\n", lut.rgb[i], lut.rgb[i + 1], lut.rgb[i + 2]);
    return t;
}

}  // namespace otaru
