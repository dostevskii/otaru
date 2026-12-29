#include "check.hpp"
#include "engine/baked.hpp"
#include "engine/colormath.hpp"
#include "engine/npy.hpp"

#include <cmath>
#include <string>
#include <tuple>

int main() {
    auto b = otaru::load_baked(otaru::data_root());
    CHECK(b.cmfs.shape == std::vector<size_t>{81, 3});
    CHECK(b.irradiance_xy_tc.shape == std::vector<size_t>{192, 192, 81});
    // Input gamut boundary: inscribed_locus_hull(D65, 5.0), a closed polygon (P10-R14).
    CHECK(b.locus_hull_xy.shape == (std::vector<size_t>{1025, 2}));
    if (b.locus_hull_xy.shape == std::vector<size_t>{1025, 2}) {
        CHECK_EQ(b.locus_hull_xy.at(0, 0), b.locus_hull_xy.at(1024, 0));
        CHECK_EQ(b.locus_hull_xy.at(0, 1), b.locus_hull_xy.at(1024, 1));
    }
    // The four export colour spaces (P10-R23), each with both output gamuts' C_max tables.
    CHECK_EQ(b.outputs.size(), 4u);
    for (const char* n : {"sRGB", "Display P3", "Adobe RGB (1998)", "ProPhoto RGB"}) {
        CHECK(b.outputs.count(n) == 1);
        if (b.outputs.count(n) != 1) continue;
        CHECK(b.outputs.at(n).cmax_oklch.table.shape == (std::vector<size_t>{64, 720}));
        CHECK(b.outputs.at(n).cmax_cam16.table.shape == (std::vector<size_t>{64, 720}));
    }
    // The two output gamuts' C_max tables (P10-R2): each from its own files, the CAM16 one with today's bytes.
    const auto& srgb = b.outputs.at("sRGB");
    const auto dir = otaru::data_root() / "baked";
    for (const auto& [t, kind, l0, l1] : {std::tuple{&srgb.cmax_oklch, "oklch", 0.02, 1.0},     // L grid of OkLab L
                                          std::tuple{&srgb.cmax_cam16, "cam16ucs", 1.0, 110.0}})   // of CAM16-UCS J'
    {
        CHECK(t->table.shape == (std::vector<size_t>{64, 720}));
        CHECK(t->l_grid.shape == std::vector<size_t>{64});
        CHECK(t->h_grid.shape == std::vector<size_t>{720});
        CHECK(t->table.data == otaru::read_npy(dir / (std::string("cmax_") + kind + "_srgb_table.npy")).data);
        if (t->l_grid.size() == 64) {
            CHECK_NEAR(t->l_grid.at(0), l0, 1e-12);
            CHECK_NEAR(t->l_grid.at(63), l1, 1e-12);
        }
    }
    CHECK_NEAR(b.outputs.at("sRGB").space.whitepoint[0], 0.3127, 1e-12);
    if (b.outputs.count("ProPhoto RGB") == 1) {   // the output space reads the same files as the input space
        const auto& pp = b.outputs.at("ProPhoto RGB").space;
        CHECK(pp.whitepoint == b.prophoto.whitepoint && pp.rgb_to_xyz.m == b.prophoto.rgb_to_xyz.m);
    }
    auto d55 = otaru::spd_xy(b.illuminants.at("D55"), b.cmfs);           // research A.3 E5
    CHECK_NEAR(d55[0], 0.332431638921549, 1e-14); CHECK_NEAR(d55[1], 0.347444398930646, 1e-14);
    auto d50 = otaru::spd_xy(b.illuminants.at("D50"), b.cmfs);           // research A.3
    CHECK_NEAR(d50[0], 0.345674591027734, 1e-14); CHECK_NEAR(d50[1], 0.358510388200168, 1e-14);
    auto tk = otaru::spd_xy(b.illuminants.at("TH-KG3"), b.cmfs);         // research F.1 table
    CHECK_NEAR(tk[0], 0.4017433451, 1e-10); CHECK_NEAR(tk[1], 0.3982017988, 1e-10);
    CHECK_NEAR(b.aces_to_prophoto.m[0][0], 1.23938034, 1e-8);            // research C
    CHECK_NEAR(b.aces_to_prophoto.m[1][1], 1.08961365, 1e-8);
    auto I = b.prophoto.rgb_to_xyz * otaru::inverse(b.prophoto.rgb_to_xyz);
    for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) CHECK_NEAR(I.m[i][j], i == j ? 1.0 : 0.0, 1e-14);
    CHECK_NEAR(otaru::reinhard_knee(0.5, 0.0, 1.0, 6.0), 0.5 / std::pow(1 + std::pow(0.5, 6.0), 1 / 6.0), 1e-15);
    CHECK_EQ(otaru::reinhard_knee(-0.2, 0.0, 1.0, 6.0), -0.2);           // d <= t: unchanged
    return check_result();
}
