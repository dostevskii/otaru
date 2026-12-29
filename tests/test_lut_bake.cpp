// lut_bake (plan 15 task 2, P15-R2, P15-R3, P15-R12): the CPU side of the .cube LUT - the grid order, the .cube text, the
// neutralisation table, the six spaces' transfer functions and matrices, and the spec checks. No GPU.
#include "check.hpp"
#include "engine/baked.hpp"
#include "engine/lut_bake.hpp"
#include "engine/settings.hpp"

#include <cmath>
#include <cstdio>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace otaru;

// The .cube 1.0 reader of the test: '#' lines skipped, TITLE / DOMAIN_* / LUT_3D_SIZE keywords, then size^3 rows.
Lut read_cube(const std::string& text) {
    Lut l;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream ls(line);
        std::string key;
        ls >> key;
        if (key == "TITLE") {
            const size_t a = line.find('"'), b = line.rfind('"');
            l.title = line.substr(a + 1, b - a - 1);
        } else if (key == "LUT_3D_SIZE") {
            ls >> l.size;
        } else if (key == "DOMAIN_MIN" || key == "DOMAIN_MAX") {
        } else {
            std::istringstream vs(line);
            float r, g, b;
            vs >> r >> g >> b;
            l.rgb.insert(l.rgb.end(), {r, g, b});
        }
    }
    return l;
}

bool throws_naming(auto f, const std::string& field) {
    try {
        f();
    } catch (const std::invalid_argument& e) {
        if (std::string(e.what()).find(field) != std::string::npos) return true;
        std::cerr << "message without '" << field << "': " << e.what() << "\n";
        return false;
    }
    return false;
}

void grid_order(const Baked& baked) {
    // code -> lut_decode -> lut_input_matrix, R fastest
    LutSpec spec;
    spec.size = 3;
    const std::vector<float> g = lut_grid_aces(spec, baked, true);
    CHECK_EQ(g.size(), size_t(27 * 3));
    const Mat3 to_aces = lut_input_matrix(LutSpace::Srgb, baked, true);
    for (int b = 0; b < 3; ++b)
        for (int gg = 0; gg < 3; ++gg)
            for (int r = 0; r < 3; ++r) {
                const size_t i = size_t(r + 3 * gg + 9 * b);   // R fastest
                const Vec3 lin{lut_decode(LutSpace::Srgb, r / 2.0), lut_decode(LutSpace::Srgb, gg / 2.0),
                               lut_decode(LutSpace::Srgb, b / 2.0)};
                const Vec3 want = to_aces * lin;
                for (int c = 0; c < 3; ++c) CHECK_NEAR(double(g[3 * i + size_t(c)]), want[size_t(c)], 1e-7);
            }
    // the cube text lists the entries in the same order
    Lut l{3, "order", {}};
    for (int b = 0; b < 3; ++b)
        for (int gg = 0; gg < 3; ++gg)
            for (int r = 0; r < 3; ++r) l.rgb.insert(l.rgb.end(), {r / 2.0f, gg / 2.0f, b / 2.0f});
    const std::string t = cube_text(l, "");
    CHECK(t.find("LUT_3D_SIZE 3\n0 0 0\n0.5 0 0\n1 0 0\n0 0.5 0\n") != std::string::npos);
    size_t rows = 0;
    std::istringstream in(t);
    for (std::string line; std::getline(in, line);)
        if (!line.empty() && (std::isdigit(static_cast<unsigned char>(line[0])) || line[0] == '-')) ++rows;
    CHECK_EQ(rows, size_t(27));
}

void cube_text_format() {
    Lut l{2, "Portra 400 \"x\"", {}};
    for (int i = 0; i < 8; ++i)
        l.rgb.insert(l.rgb.end(), {0.1f * float(i), 1.0f / 3.0f, -0.0123456789f * float(i)});
    l.rgb[5] = 1.25f;   // outside [0, 1] stays
    const std::string t = cube_text(l, "OTARU test\nsecond line");
    std::cout << t;
    CHECK(t.starts_with("# OTARU test\n# second line\nTITLE \"Portra 400 'x'\"\nDOMAIN_MIN 0 0 0\nDOMAIN_MAX 1 1 1\n"
                        "LUT_3D_SIZE 2\n"));
    CHECK(t.ends_with("\n"));
    CHECK(t.find("0 0.3333333433 -0\n") != std::string::npos || t.find("0 0.3333333433 0\n") != std::string::npos);
    const Lut back = read_cube(t);
    CHECK_EQ(back.size, 2);
    CHECK_EQ(back.title, std::string("Portra 400 'x'"));
    CHECK(back.rgb == l.rgb);   // {:.10g} is exact for float
    CHECK(cube_text(l, "OTARU test\nsecond line") == t);   // no date inside
    CHECK(cube_text(l, "").starts_with("TITLE "));
    Lut bad = l;
    bad.rgb.pop_back();
    CHECK(throws_naming([&] { (void)cube_text(bad, ""); }, "rgb"));
}

void neutralized() {
    RenderSettings s;
    s.film = "kodak_vision3_250d";
    s.print = "kodak_2383";
    s.scan_film = false;
    s.paper_grade = "3";
    s.film_development_time = 7.0;
    s.print_development_time = 2.5;
    s.camera_filter = "none";
    s.dir_couplers_amount = 1.3;
    s.dir_gamma_r_to_g = 0.4;
    s.auto_exposure = true;
    s.ae_ev = 3;
    s.film_exposure_ev = 1;
    s.print_exposure = 2;
    s.y_filter_shift = 5;
    s.m_filter_shift = -4;
    s.boost_ev = 1.5;
    s.wb_custom = true;
    s.wb_temperature_k = 4000;
    s.scene_curve.rgb.points = {{0, 0}, {0.5, 0.6}, {1, 1}};
    s.tone_curve.luma.points = {{0, 0.1}, {1, 1}};
    s.edit.contrast = 20;
    s.edit.saturation = -30;
    s.marks.border.style = "black";
    s.marks.stamp.active = true;
    s.marks.leak.active = true;
    s.marks.leak.seed = 77;
    s.geometry = {1, true, 7.5, 0.4, 0.6, 0.5, 0.5};   // plan 15c task 2: a .cube LUT ignores the crop and rotation
    s.scene.red_hue = 30;   // plan 18 (P18-R3): and the scene adjustments (a LUT holds the film's shape only)
    s.scene.dehaze = -20;
    s.scene.nr_luminance = 40;
    s.sharpen = {60, 2, 50, 30};   // plan 19 (P19-R2): nor the sharpening
    s.lens = {true, false, 60, 40};   // plan 20 (P20-R2): nor the lens correction
    s.transform.vertical = -20;   // plan 21 (P21-R2): nor the transform
    s.transform.rotate = 2;
    {   // plan 24 (P24-R10): nor the masks
        Mask m;
        m.id = 1;
        m.edit.contrast = 40;
        MaskPart p;
        p.id = 2, p.kind = PartKind::radial;
        m.parts = {p};
        s.masks = {m};
    }
    s.spatial_effects = true;
    s.stochastic_effects = true;
    s.exposure_ev = 0.7;
    s.grain_seed = 9;
    LutSpec spec;
    spec.exposure_ev = -1.25;
    const RenderSettings got = lut_settings(s, spec);
    RenderSettings want = s;   // the P15-R2 table, nothing else
    want.spatial_effects = false;
    want.stochastic_effects = false;
    want.auto_exposure = false;
    want.ae_ev = 0;
    want.exposure_ev = -1.25;
    want.film_exposure_ev = 0;
    want.print_exposure = 1;
    want.y_filter_shift = want.m_filter_shift = 0;
    want.boost_ev = 0;
    want.wb_custom = false;
    want.scene_curve = {};
    want.tone_curve = {};
    want.edit = {};
    want.marks = {};
    want.geometry = {};
    want.scene = {};
    want.sharpen = {};
    want.lens = {};
    want.transform = {};
    want.masks = {};
    want.output_space = "sRGB";
    CHECK(got == want);
    std::printf("lut_no_masks: masks in %zu, in the LUT settings %zu\n", s.masks.size(), got.masks.size());
    CHECK(got.masks.empty());   // lut_no_masks
    RenderSettings other_geometry = s;   // lut_ignores_geometry: two settings that differ only in the geometry bake the same LUT
    other_geometry.geometry = {};
    CHECK(lut_settings(other_geometry, spec) == got);
    CHECK(got.scene == SceneAdjust{});   // lut_ignores_scene: any scene bakes the same LUT as none
    RenderSettings other_scene = s;
    other_scene.scene = {};
    CHECK(lut_settings(other_scene, spec) == got);
    CHECK(got.sharpen == Sharpen{});   // lut_ignores_sharpen: any sharpening bakes the same LUT as none
    RenderSettings other_sharpen = s;
    other_sharpen.sharpen = {};
    CHECK(lut_settings(other_sharpen, spec) == got);
    CHECK(got.lens == LensCorrection{});   // lut_ignores_lens: any lens setting bakes the same LUT as none (lut_settings has lens == LensCorrection{})
    RenderSettings other_lens = s;
    other_lens.lens = {};
    CHECK(lut_settings(other_lens, spec) == got);
    CHECK(got.transform == Transform{});   // lut_ignores_transform: any transform bakes the same LUT as none
    RenderSettings other_transform = s;
    other_transform.transform = {};
    CHECK(lut_settings(other_transform, spec) == got);
    CHECK(got.film == s.film && got.print == s.print && got.paper_grade == "3" && got.film_development_time == 7.0);
    CHECK(got.dir_gamma_r_to_g == 0.4 && got.dir_couplers_amount == 1.3 && got.output_space == s.output_space);
    CHECK(lut_settings(got, spec) == got);   // idempotent
    LutSpec p3 = spec;
    p3.output_space = LutSpace::DisplayP3;
    CHECK_EQ(lut_settings(s, p3).output_space, std::string("Display P3"));
    p3.output_space = LutSpace::Rec709G24;
    CHECK_EQ(lut_settings(s, p3).output_space, std::string("sRGB"));   // re-encoded on the CPU
    p3.output_space = LutSpace::ProPhoto;
    CHECK_EQ(lut_settings(s, p3).output_space, std::string("ProPhoto RGB"));
    p3.output_space = LutSpace::AdobeRgb;
    CHECK_EQ(lut_settings(s, p3).output_space, std::string("Adobe RGB (1998)"));

    Digested d;
    d.print_exposure_compensation = true;
    d.preflash_exposure = 0.3;
    d.normalize_print_exposure = true;
    lut_digest(d);
    CHECK(!d.print_exposure_compensation);
    CHECK_EQ(d.preflash_exposure, 0.0);
    CHECK(d.normalize_print_exposure);   // not in the table
}

void decode() {
    struct Case {
        LutSpace s;
        double half, one;
    };
    // colour 0.4.7 (the oracle venv): cctf_decoding sRGB / ProPhoto RGB, eotf_BT1886, oetf_inverse_DaVinciIntermediate
    const Case cases[] = {
        {LutSpace::Srgb, 0.21404114048223255, 1.0},
        {LutSpace::DisplayP3, 0.21404114048223255, 1.0},
        {LutSpace::AdobeRgb, std::pow(0.5, 563.0 / 256.0), 1.0},
        {LutSpace::ProPhoto, 0.2871745887492587, 1.0},
        {LutSpace::Rec709G24, 0.18946457081379978, 1.0},
        {LutSpace::DwgIntermediate, 0.8764166757579556, 100.00001227942333},
    };
    for (const Case& c : cases) {
        CHECK_NEAR(lut_decode(c.s, 0.0), 0.0, 1e-15);
        CHECK_NEAR(lut_decode(c.s, 0.5), c.half, 1e-12);
        CHECK_NEAR(lut_decode(c.s, 1.0), c.one, 1e-9 * c.one);
        for (int i = 0; i <= 200; ++i) {
            const double x = i / 200.0;
            CHECK_NEAR(lut_encode(c.s, lut_decode(c.s, x)), x, 1e-6);
        }
    }
    // the linear segments
    CHECK_NEAR(lut_decode(LutSpace::Srgb, 0.02), 0.02 / 12.92, 1e-15);
    CHECK_NEAR(lut_decode(LutSpace::ProPhoto, 0.02), 0.02 / 16, 1e-15);
    CHECK_NEAR(lut_decode(LutSpace::DwgIntermediate, 0.02), 0.02 / 10.44426855, 1e-15);
    CHECK_NEAR(lut_encode(LutSpace::Rec709G24, 0.18), std::pow(0.18, 1 / 2.4), 1e-15);
}

void dwg(const Baked& baked) {
    CHECK_NEAR(lut_decode(LutSpace::DwgIntermediate, 0.336043), 0.18, 1e-5);   // mid grey
    // colour.RGB_COLOURSPACES['DaVinci Wide Gamut'].matrix_RGB_to_XYZ (colour 0.4.7)
    const double want[3][3] = {{0.7006223920936715, 0.1487748151231968, 0.10105871983480325},
                               {0.27411851090664896, 0.8736318959404368, -0.14775040684708576},
                               {-0.09896291288323114, -0.1378953250755433, 1.3259159887186527}};
    const ColourSpace d = lut_colour_space(LutSpace::DwgIntermediate, baked);
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) CHECK_NEAR(d.rgb_to_xyz.m[size_t(i)][size_t(j)], want[i][j], 1e-6);
    CHECK_NEAR(d.whitepoint[0], 0.3127, 1e-12);
    CHECK_NEAR(d.whitepoint[1], 0.3290, 1e-12);
    // colour.RGB_COLOURSPACES['ITU-R BT.709'].matrix_RGB_to_XYZ
    const double bt709[3][3] = {{0.41239079926595934, 0.35758433938387796, 0.1804807884018343},
                                {0.2126390058715103, 0.7151686787677559, 0.07219231536073371},
                                {0.01933081871559182, 0.11919477979462595, 0.9505321522496606}};
    const ColourSpace r = lut_colour_space(LutSpace::Rec709G24, baked);
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) CHECK_NEAR(r.rgb_to_xyz.m[size_t(i)][size_t(j)], bt709[i][j], 1e-12);
    LutSpec spec;
    spec.output_space = LutSpace::DwgIntermediate;
    CHECK(throws_naming([&] { check_lut_spec(spec); }, "output_space"));
    CHECK(throws_naming([&] { (void)lut_render_space(LutSpace::DwgIntermediate); }, "output_space"));
    spec.output_space = LutSpace::Rec709G24;
    spec.input_space = LutSpace::DwgIntermediate;
    check_lut_spec(spec);   // an input
}

void spaces_matrix(const Baked& baked) {
    LutSpec spec;
    spec.size = 3;   // code 0.5 is entry (1, 1, 1) = 13
    const ColourSpace srgb = baked.outputs.at("sRGB").space;
    const Vec3 ws = xy_to_XYZ(srgb.whitepoint), wa = xy_to_XYZ(baked.aces.whitepoint),
               wp = xy_to_XYZ(baked.prophoto.whitepoint);
    const auto near = [](const Mat3& a, const Mat3& b, double tol) {
        bool ok = true;
        for (size_t i = 0; i < 3; ++i)
            for (size_t j = 0; j < 3; ++j) ok = ok && std::abs(a.m[i][j] - b.m[i][j]) <= tol;
        return ok;
    };
    // film: the chain up to expose's first matrix is spektrafilm's CAT16 adaptation of the input white
    const Mat3 film = lut_input_matrix(LutSpace::Srgb, baked, true);
    CHECK(near(baked.prophoto.rgb_to_xyz * baked.aces_to_prophoto * film,
               von_kries(baked.cat16, ws, wp) * srgb.rgb_to_xyz, 1e-12));
    const Vec3 d55 = xy_to_XYZ({0.33242, 0.34743});   // any reference light: von Kries in one cone space composes
    CHECK(near(von_kries(baked.cat16, wp, d55) * baked.prophoto.rgb_to_xyz * baked.aces_to_prophoto * film,
               von_kries(baked.cat16, ws, d55) * srgb.rgb_to_xyz, 1e-12));
    // Film None: the inverse of neutral.comp's CAT02 chain (identity up to colour's 4-digit sRGB pair)
    const Mat3 none = lut_input_matrix(LutSpace::Srgb, baked, false);
    CHECK(near(none, baked.aces.xyz_to_rgb * von_kries(baked.cat02, ws, wa) * srgb.rgb_to_xyz, 1e-15));
    Mat3 id;
    id.m[0][0] = id.m[1][1] = id.m[2][2] = 1;
    CHECK(near(srgb.xyz_to_rgb * von_kries(baked.cat02, wa, ws) * baked.aces.rgb_to_xyz * none, id, 2e-4));
    CHECK(!near(film, none, 1e-3));
    const double l = 0.2140411404822325;   // sRGB 0.5
    for (bool f : {true, false}) {
        const std::vector<float> g = lut_grid_aces(spec, baked, f);
        const Vec3 want = (f ? film : none) * Vec3{l, l, l};
        for (int c = 0; c < 3; ++c) CHECK_NEAR(double(g[13 * 3 + size_t(c)]), want[size_t(c)], 1e-7);
        // Display P3: the same decode and white, another primaries matrix: M_p3 = M_srgb . inverse(srgb) . p3
        LutSpec p3 = spec;
        p3.input_space = LutSpace::DisplayP3;
        const std::vector<float> gp = lut_grid_aces(p3, baked, f);
        const Mat3 between = (f ? film : none) * inverse(srgb.rgb_to_xyz) * baked.outputs.at("Display P3").space.rgb_to_xyz;
        for (size_t i = 0; i < 27; ++i) {
            const int r = int(i % 3), gg = int(i / 3 % 3), b = int(i / 9);
            const Vec3 lin{lut_decode(LutSpace::DisplayP3, r / 2.0), lut_decode(LutSpace::DisplayP3, gg / 2.0),
                           lut_decode(LutSpace::DisplayP3, b / 2.0)};
            const Vec3 w = between * lin;
            for (int c = 0; c < 3; ++c) CHECK_NEAR(double(gp[3 * i + size_t(c)]), w[size_t(c)], 1e-6);
        }
        CHECK(gp != g);
    }
}

void bad_spec() {
    for (int n : {1, 130, 0, -3}) {
        LutSpec s;
        s.size = n;
        CHECK(throws_naming([&] { check_lut_spec(s); }, "size"));
    }
    for (int n : {2, 9, 129}) {
        LutSpec s;
        s.size = n;
        check_lut_spec(s);
    }
    LutSpec s;
    s.exposure_ev = std::numeric_limits<double>::quiet_NaN();
    CHECK(throws_naming([&] { check_lut_spec(s); }, "exposure_ev"));
    CHECK(throws_naming([&] { (void)lut_settings(RenderSettings{}, s); }, "exposure_ev"));
    s.exposure_ev = 21;
    CHECK(throws_naming([&] { check_lut_spec(s); }, "exposure_ev"));
    s.exposure_ev = 0;
    s.input_space = LutSpace(99);
    CHECK(throws_naming([&] { check_lut_spec(s); }, "input_space"));
    CHECK(throws_naming([&] { (void)lut_space_from("rec709"); }, "rec709"));
    for (LutSpace v : {LutSpace::Srgb, LutSpace::DisplayP3, LutSpace::AdobeRgb, LutSpace::ProPhoto, LutSpace::Rec709G24,
                       LutSpace::DwgIntermediate})
        CHECK(lut_space_from(lut_space_name(v)) == v);
    CHECK_EQ(lut_space_name(LutSpace::Rec709G24), std::string_view("rec709_g24"));
    CHECK_EQ(lut_space_name(LutSpace::DwgIntermediate), std::string_view("dwg_intermediate"));
}

void comment() {
    RenderSettings s;
    s.exposure_ev = 0.5;
    LutSpec spec;
    spec.exposure_ev = 0.5;
    spec.input_space = LutSpace::DwgIntermediate;
    spec.output_space = LutSpace::Rec709G24;
    const std::string c = lut_comment(s, spec, OutputGamut::Oklch, "0.1.0");
    std::cout << c << "\n";
    for (const char* part : {"OTARU 0.1.0", "kodak_portra_400", "kodak_portra_endura", "DaVinci Intermediate",
                             "Rec.709 Gamma 2.4", "+0.50 EV", "oklch", "not baked"})
        CHECK(c.find(part) != std::string::npos);
    CHECK(c == lut_comment(s, spec, OutputGamut::Oklch, "0.1.0"));
}

}  // namespace

void finish() {
    const float inf = std::numeric_limits<float>::infinity(), nan = std::numeric_limits<float>::quiet_NaN();
    std::vector<float> v = {0.5f, nan, inf, -inf, -0.25f, 1.25f};
    lut_finish(v, LutSpace::Srgb);
    CHECK_EQ(v[0], 0.5f);
    CHECK_EQ(v[1], 0.0f);
    CHECK_EQ(v[2], 0.0f);
    CHECK_EQ(v[3], 0.0f);
    CHECK_EQ(v[4], -0.25f);   // finite values outside [0, 1] stay
    CHECK_EQ(v[5], 1.25f);
    v = {0.5f, nan, inf, -inf};
    lut_finish(v, LutSpace::Rec709G24);
    CHECK_NEAR(double(v[0]), lut_encode(LutSpace::Rec709G24, lut_decode(LutSpace::Srgb, 0.5)), 1e-7);
    CHECK_EQ(v[1], 0.0f);
    CHECK_EQ(v[2], 0.0f);
    CHECK_EQ(v[3], 0.0f);
}

int main() {
    try {
        const Baked baked = load_baked(data_root());
        grid_order(baked);
        cube_text_format();
        neutralized();
        decode();
        dwg(baked);
        spaces_matrix(baked);
        bad_spec();
        comment();
        finish();
    } catch (const std::exception& e) {
        std::cerr << "exception: " << e.what() << "\n";
        return 1;
    }
    return check_result();
}
