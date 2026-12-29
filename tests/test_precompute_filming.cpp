#include "check.hpp"
#include "engine/baked.hpp"
#include "engine/npy.hpp"
#include "engine/paths.hpp"
#include "engine/precompute/filming.hpp"
#include "engine/settings.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <string>

namespace fs = std::filesystem;

// FilmingConstants vs the goldens of tools/oracle/dump_precompute.py in one case folder.
static void check_case(const fs::path& g, const otaru::Baked& baked) {
    const auto u8 = g.filename().u8string();
    const std::string name(u8.begin(), u8.end());
    auto d = otaru::digest(otaru::load_render_settings(g / "settings.json"), otaru::data_dir());
    const auto t0 = std::chrono::steady_clock::now();
    auto f = otaru::precompute_filming(d, baked);
    std::printf("%s: precompute_filming %.1f ms\n", name.c_str(),
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    std::fflush(stdout);

    auto xy = otaru::read_npy(g / "xy_ref.npy");
    CHECK_NEAR(f.xy_ref[0], xy.at(0), 1e-14);
    CHECK_NEAR(f.xy_ref[1], xy.at(1), 1e-14);
    auto m = otaru::read_npy(g / "m_first.npy");
    for (size_t i = 0; i < 3; ++i)
        for (size_t j = 0; j < 3; ++j) CHECK_NEAR(f.m_first.m[i][j], m.at(i, j), 1e-14);

    // tc_lut: |d| <= 1e-12 * max(1, |golden|) everywhere; print the worst cell.
    auto lut = otaru::read_npy(g / "tc_lut.npy");
    CHECK(f.tc_lut.shape == lut.shape);
    if (f.tc_lut.shape == lut.shape) {
        double worst = -1, worst_rel = 0;
        size_t at = 0;
        for (size_t k = 0; k < lut.size(); ++k) {
            const double diff = std::abs(f.tc_lut.data[k] - lut.data[k]);
            const double e = diff / std::max(1.0, std::abs(lut.data[k]));
            if (!(e <= worst)) {   // NaN counts as the worst
                worst = e;
                at = k;
            }
            worst_rel = std::max(worst_rel, diff / std::abs(lut.data[k]));
        }
        const size_t c = at % 3, j = at / 3 % lut.shape[1], i = at / 3 / lut.shape[1];
        std::cout.precision(17);
        std::cout << name << ": tc_lut max |d|/max(1,|g|) = " << worst << " at (" << i << ", " << j << ", " << c
                  << ") ours " << f.tc_lut.data[at] << " golden " << lut.data[at] << "; max |d|/|g| = " << worst_rel
                  << '\n';
        CHECK(worst <= 1e-12);
    }

    CHECK_EQ(f.film_gain, otaru::read_npy(g / "film_gain.npy").at(0));
    if (name == "portra400_endura_ctrl") CHECK_EQ(f.film_gain, 2.0);   // film_exposure_ev 1.0
}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: test_precompute_filming <precompute golden folder>\n";
        return 1;
    }
    const auto baked = otaru::load_baked(otaru::data_root());
    int cases = 0;
    for (const auto& e : fs::directory_iterator(argv[1])) {
        if (!e.is_directory()) continue;
        check_case(e.path(), baked);
        ++cases;
    }
    CHECK(cases >= 5);   // one golden folder per case of cases.json (plan-2 cases first, spatial cases added since)
#ifdef NDEBUG
    // filming_time (P11-R8 (4), release only, printed, not a gate): a film after the first, the input-gamut remap
    // coordinates already made once in this process.
    otaru::RenderSettings second;
    second.film = "kodak_gold_200";
    const auto d2 = otaru::digest(second, otaru::data_dir());
    const auto t0 = std::chrono::steady_clock::now();
    otaru::precompute_filming(d2, baked);
    std::printf("filming_time: precompute_filming of a second film %.1f ms\n",
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
#endif
    return check_result();
}
