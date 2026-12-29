#include "check.hpp"
#include "engine/baked.hpp"
#include "engine/npy.hpp"
#include "engine/paths.hpp"
#include "engine/precompute/scanning.hpp"
#include "engine/settings.hpp"
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>

namespace fs = std::filesystem;
using otaru::NdArray;

static double rel(double o, double g) { return std::abs(o - g) / std::max(1.0, std::abs(g)); }

static double compare(const std::string& name, const char* what, const NdArray& ours, const NdArray& gold) {
    CHECK(ours.shape == gold.shape);
    if (ours.shape != gold.shape) return INFINITY;
    double worst = 0;
    size_t at = 0;
    for (size_t k = 0; k < gold.size(); ++k) {
        const double e = rel(ours.data[k], gold.data[k]);
        if (!(e <= worst)) { worst = e; at = k; }
    }
    std::cout.precision(17);
    std::cout << name << ": " << what << " max err = " << worst << " at flat " << at << " ours " << ours.data[at]
              << " golden " << gold.data[at] << '\n';
    return worst;
}

static NdArray flat(const otaru::Mat3& m) {
    NdArray a{{3, 3}, {}};
    for (auto& row : m.m) a.data.insert(a.data.end(), row.begin(), row.end());
    return a;
}

static void check_case(const fs::path& g, const otaru::Baked& baked) {
    const auto u8 = g.filename().u8string();
    const std::string name(u8.begin(), u8.end());
    auto d = otaru::digest(otaru::load_render_settings(g / "settings.json"), otaru::data_dir());
    const auto s = otaru::precompute_scanning(d, baked);

    // The case's output space (P10-R23: the three export spaces' cases besides sRGB) and its curve by name.
    CHECK_EQ(s.output_space, d.s.output_space);
    const std::string& space = s.output_space;
    using otaru::TransferFunction;
    CHECK(s.oetf == (space == "Adobe RGB (1998)" ? TransferFunction::AdobeRGB
                     : space == "ProPhoto RGB"   ? TransferFunction::ProPhotoRGB
                                                 : TransferFunction::sRGB));
    CHECK(space == "sRGB" || space == "Display P3" || space == "Adobe RGB (1998)" || space == "ProPhoto RGB");
    CHECK(compare(name, "weights", s.weights, otaru::read_npy(g / "scan_weights.npy")) <= 1e-12);
    CHECK(compare(name, "m_scan", flat(s.m_scan), otaru::read_npy(g / "m_scan.npy")) <= 1e-12);
    CHECK(compare(name, "m_out_to_out", flat(s.m_out_to_out), otaru::read_npy(g / "m_out_to_out.npy")) <= 1e-12);
    const auto xy = otaru::read_npy(g / "scan_illuminant_xy.npy");
    CHECK(compare(name, "illuminant_xy", NdArray{{2}, {s.illuminant_xy[0], s.illuminant_xy[1]}}, xy) <= 1e-12);
    const auto valid = otaru::read_npy(g / "scan_valid.npy");
    CHECK_EQ(s.lo, int(valid.at(0)));
    CHECK_EQ(s.hi, int(valid.at(1)));

    // scanned medium and viewing illuminant
    const otaru::Profile& medium = d.s.scan_film ? d.film : d.print;
    CHECK(s.channel_density.data.size() == 243);
    for (size_t k = 0; k < 243; ++k) {
        const double a = s.channel_density.data[k], b = medium.data.channel_density.data[k];
        CHECK(a == b || (std::isnan(a) && std::isnan(b)));
    }
    if (name == "velvia100_scan") {
        CHECK(d.s.scan_film);
        CHECK_EQ(d.film.info.viewing_illuminant, std::string("D50"));
    }
    if (name == "vision3_500t_2383") CHECK_EQ(d.print.info.viewing_illuminant, std::string("K75P"));

    // CAM16 of cam16_classic: research A.5 (E5b) values. The golden cam16.json is gone (P10-R22 3: S/compress_cam16
    // and stage_compress_classic_* cover the CAM16 stage).
    const auto& c = s.cam16;
    CHECK(std::abs(c.D - 0.9122363399) <= 1e-9);
    CHECK(std::abs(c.F_L - 0.6839903846) <= 1e-9);
    CHECK(std::abs(c.n - 0.2) <= 1e-9);
    CHECK(std::abs(c.z - 1.9272135955) <= 1e-9);
    if (space != "ProPhoto RGB") CHECK(std::abs(c.A_w - 37.1690753022) <= 1e-9);   // a D65 white (ProPhoto: D50)
    CHECK(std::abs(c.Jp_w - 100.0) <= 1e-9);

    // baked tables passed through
    const auto& o = baked.outputs.at(space);
    CHECK(s.cmax_oklch.table.data == o.cmax_oklch.table.data);
    CHECK(s.cmax_oklch.l_grid.data == o.cmax_oklch.l_grid.data && s.cmax_oklch.h_grid.data == o.cmax_oklch.h_grid.data);
    CHECK(s.cmax_cam16.table.data == o.cmax_cam16.table.data);
    CHECK(s.cmax_cam16.l_grid.data == o.cmax_cam16.l_grid.data && s.cmax_cam16.h_grid.data == o.cmax_cam16.h_grid.data);
    CHECK(s.m_out_to_out.m == o.out_to_out.m);

    // m_rgb_to_xyz_w / m_xyz_w_to_rgb: colour.RGB_to_XYZ / XYZ_to_RGB of the unit vectors with illuminant = sRGB white.
    // Printed with: spektrafilm-oracle python -I -c "import colour,numpy as np; cs=colour.RGB_COLOURSPACES['sRGB'];
    //   w=cs.whitepoint; print(np.array([colour.RGB_to_XYZ(e,cs,illuminant=w) for e in np.eye(3)]).T.tolist()); (XYZ_to_RGB likewise)"
    const double to_xyz[3][3] = {{0.41239999999999993, 0.3575999999999998, 0.18049999999999997},
                                 {0.2126, 0.7152, 0.0722},
                                 {0.0193, 0.1192, 0.9505}};
    const double to_rgb[3][3] = {{3.2405999999999997, -1.5372000000000003, -0.4986},
                                 {-0.9688999999999999, 1.8758000000000001, 0.041499999999999995},
                                 {0.05569999999999999, -0.204, 1.057}};
    // The other spaces (P10-R23): colour's own matrices of the space, the baked ones (the CAT from w to w is I).
    otaru::Mat3 a = o.space.rgb_to_xyz, b = o.space.xyz_to_rgb;
    if (space == "sRGB")
        for (int i = 0; i < 3; ++i)
            for (int k = 0; k < 3; ++k) {
                a.m[i][k] = to_xyz[i][k];
                b.m[i][k] = to_rgb[i][k];
            }
    // B.A is I only to colour's rounding of the space's matrices: sRGB 4.03e-5 (research A.3 E5), ProPhoto RGB (ROMM's
    // published 4-decimal matrices) 9.1e-5 on the diagonal (its m_out_to_out reads 1.0000914), measured 2026-11-20.
    // Exactly (1e-12) it is colour.matrix_RGB_to_RGB(space, space), the baked out_to_out, for every space.
    const bool rounded_romm = space == "ProPhoto RGB";
    const auto id = s.m_xyz_w_to_rgb * s.m_rgb_to_xyz_w;
    for (int i = 0; i < 3; ++i)
        for (int k = 0; k < 3; ++k) {
            CHECK(std::abs(s.m_rgb_to_xyz_w.m[i][k] - a.m[i][k]) <= 1e-12);
            CHECK(std::abs(s.m_xyz_w_to_rgb.m[i][k] - b.m[i][k]) <= 1e-12);
            CHECK(std::abs(id.m[i][k] - o.out_to_out.m[i][k]) <= 1e-12);
            if (!rounded_romm) CHECK(std::abs(id.m[i][k] - (i == k ? 1.0 : 0.0)) <= 5e-5);   // not 1e-12, above
        }

    // OkLab LMS of the oklch output gamut (compress_rgb_oklch_chroma, utils/gamut_compression.py:887@28bf883):
    // RGB -> LMS = M1 . RGB_to_XYZ, LMS -> RGB = XYZ_to_RGB . inv(M1), M1 = colour MATRIX_1_XYZ_TO_LMS (models/oklab.py).
    const otaru::Mat3 m1{{{{0.8189330101, 0.3618667424, -0.1288597137},
                           {0.0329845436, 0.9293118715, 0.0361456387},
                           {0.0482003018, 0.2643662691, 0.6338517070}}}};
    const otaru::Mat3 fwd = m1 * a, inv = b * otaru::inverse(m1), lms_id = s.m_rgb_to_lms * s.m_lms_to_rgb,
                      lms_ab = m1 * (a * b) * otaru::inverse(m1);
    double worst_fwd = 0, worst_inv = 0, worst_id = 0, worst_ab = 0;
    for (int i = 0; i < 3; ++i)
        for (int k = 0; k < 3; ++k) {
            worst_fwd = std::max(worst_fwd, std::abs(s.m_rgb_to_lms.m[i][k] - fwd.m[i][k]));
            worst_inv = std::max(worst_inv, std::abs(s.m_lms_to_rgb.m[i][k] - inv.m[i][k]));
            worst_id = std::max(worst_id, std::abs(lms_id.m[i][k] - (i == k ? 1.0 : 0.0)));
            worst_ab = std::max(worst_ab, std::abs(lms_id.m[i][k] - lms_ab.m[i][k]));
        }
    std::cout << name << ": m_rgb_to_lms max err " << worst_fwd << ", m_lms_to_rgb max err " << worst_inv
              << ", |m_rgb_to_lms . m_lms_to_rgb - I| " << worst_id << ", - M1 (A.B) inv(M1) " << worst_ab << '\n';
    CHECK(worst_fwd <= 1e-12);
    CHECK(worst_inv <= 1e-12);
    CHECK(worst_ab <= 1e-12);
    // Not 1e-12: the chain keeps colour's two rounded sRGB matrices (above), so M1 (A.B) inv(M1) is I to 3.19e-5
    // (ProPhoto RGB's rounded ROMM matrices: 1.05e-4, measured 2026-11-20, checked exactly above instead).
    if (!rounded_romm) CHECK(worst_id <= 5e-5);
}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: test_precompute_scan <precompute golden folder>\n";
        return 1;
    }
    const auto baked = otaru::load_baked(otaru::data_root());
    int cases = 0;
    fs::path first;
    for (const auto& e : fs::directory_iterator(argv[1])) {
        if (!e.is_directory()) continue;
        check_case(e.path(), baked);
        if (first.empty()) first = e.path();
        ++cases;
    }
    CHECK(cases >= 5);   // one golden folder per case of cases.json (plan-2 cases first, spatial cases added since)

    // An output space that is not baked is rejected by name (the four of P10-R23 are).
    auto rs = otaru::load_render_settings(first / "settings.json");
    rs.output_space = "ITU-R BT.2020";
    auto d = otaru::digest(rs, otaru::data_dir());
    bool threw = false;
    try {
        otaru::precompute_scanning(d, baked);
    } catch (const std::invalid_argument& e) {
        threw = std::string(e.what()) == "output space not supported yet: ITU-R BT.2020";
    }
    CHECK(threw);
    return check_result();
}
