#include "check.hpp"
#include "engine/baked.hpp"
#include "engine/npy.hpp"
#include "engine/paths.hpp"
#include "engine/precompute/develop.hpp"
#include "engine/precompute/filming.hpp"
#include "engine/precompute/grain.hpp"
#include "engine/precompute/printing.hpp"
#include "engine/settings.hpp"
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <iterator>
#include <string>

namespace fs = std::filesystem;
using otaru::NdArray;

// max |ours - golden| / max(1, |golden|) (scale = true) or absolute (scale = false) over equal-shaped arrays.
// NaN positions must agree; the result is printed with the worst location. Returns the worst error.
static double compare(const std::string& name, const char* what, const NdArray& ours, const NdArray& gold, bool scale = true) {
    CHECK(ours.shape == gold.shape);
    if (ours.shape != gold.shape) return INFINITY;
    double worst = 0;
    size_t at = 0;
    for (size_t k = 0; k < gold.size(); ++k) {
        const double o = ours.data[k], g = gold.data[k];
        double e;
        if (std::isnan(o) || std::isnan(g)) e = (std::isnan(o) && std::isnan(g)) ? 0.0 : INFINITY;
        else e = std::abs(o - g) / (scale ? std::max(1.0, std::abs(g)) : 1.0);
        if (!(e <= worst)) {
            worst = e;
            at = k;
        }
    }
    std::cout.precision(17);
    std::cout << name << ": " << what << " max err = " << worst << " at flat " << at << " ours " << ours.data[at]
              << " golden " << gold.data[at] << '\n';
    return worst;
}

static NdArray vec(const std::vector<double>& v) {
    return {{v.size()}, v};
}

// One side of the DIR Langmuir (P10-R15): on (the golden is finite) -> ours within 1e-12; off -> the golden is +inf in
// every channel (linear) and `on` is false.
static void langmuir_side(const std::string& name, const char* what, bool on, const otaru::Vec3& ours, const NdArray& gold) {
    const bool gold_on = !std::isinf(gold.data.at(0));
    CHECK_EQ(on, gold_on);
    if (gold_on) {
        CHECK(compare(name, what, vec({ours[0], ours[1], ours[2]}), gold, false) <= 1e-12);
        return;
    }
    std::cout << name << ": " << what << " off (golden +inf)\n";
    for (const double v : gold.data) CHECK(std::isinf(v) && v > 0);
}

static void check_case(const fs::path& g, const otaru::Baked& baked) {
    const auto u8 = g.filename().u8string();
    const std::string name(u8.begin(), u8.end());
    auto d = otaru::digest(otaru::load_render_settings(g / "settings.json"), otaru::data_dir());
    auto dev = otaru::precompute_develop(d);

    CHECK_EQ(dev.positive, d.film.info.type == "positive");
    CHECK(compare(name, "log_exposure", dev.log_exposure, otaru::read_npy(g / "log_exposure.npy")) == 0.0);
    CHECK(compare(name, "dcn", dev.dcn, otaru::read_npy(g / "dcn.npy"), false) <= 1e-12);
    CHECK(compare(name, "dc0", dev.dc0, otaru::read_npy(g / "dc0.npy"), false) <= 1e-12);
    const auto m = otaru::read_npy(g / "m_dir.npy");
    NdArray mine{{3, 3}, {}};
    for (auto& row : dev.m_dir.m) mine.data.insert(mine.data.end(), row.begin(), row.end());
    CHECK(compare(name, "m_dir", mine, m, false) <= 1e-14);
    CHECK(compare(name, "dmax", vec({dev.dmax[0], dev.dmax[1], dev.dmax[2]}), otaru::read_npy(g / "dmax.npy"), false) <=
          1e-14);
    // DIR Langmuir: donor on a negative, receiver on a positive; D_ref and c_ref for every film.
    langmuir_side(name, "donor_k", dev.donor_langmuir, dev.donor_k, otaru::read_npy(g / "langmuir_k.npy"));
    langmuir_side(name, "receiver_kr", dev.receiver_langmuir, dev.receiver_kr, otaru::read_npy(g / "receiver_kr.npy"));
    CHECK(compare(name, "donor_d_ref", vec({dev.donor_d_ref[0], dev.donor_d_ref[1], dev.donor_d_ref[2]}),
                  otaru::read_npy(g / "langmuir_d_ref.npy"), false) <= 1e-12);
    CHECK(compare(name, "receiver_c_ref", vec({dev.receiver_c_ref[0], dev.receiver_c_ref[1], dev.receiver_c_ref[2]}),
                  otaru::read_npy(g / "receiver_c_ref.npy"), false) <= 1e-12);
    // c_ref and K_r come from M_unit, the matrix before dir_amount (P10-R15); m_dir scales with it.
    auto dh_in = d; dh_in.dir_amount = 0.5 * d.dir_amount;   // half the case's amount (dir_half: 0.5, P11-R10)
    const auto dh = otaru::precompute_develop(dh_in);
    CHECK(dh.receiver_c_ref == dev.receiver_c_ref && dh.receiver_kr == dev.receiver_kr);
    CHECK(dh.m_dir.m[0][1] == 0.5 * dev.m_dir.m[0][1]);

    // Grain sizes (plan 10 task 5, model/grain.py:171-247@28bf883): the coarsest sub-layer's area from the curves, then
    // at a 10 um pixel the grains per pixel, the grain density and the dye-cloud sigma [sub-layer, channel]; 1e-12 relative.
    const auto gl = otaru::grain_layers(d.stochastic, d.film.data.density_curves_layers);
    const auto gp = otaru::grain_particles(d.stochastic, gl, 10.0);
    const auto rel_check = [&](const char* what, const NdArray& ours, const NdArray& gold) {
        CHECK(ours.shape == gold.shape);
        double worst = 0;
        for (size_t k = 0; k < gold.size() && ours.shape == gold.shape; ++k) {
            const double gv = gold.data[k], e = std::abs(ours.data[k] - gv) / (gv != 0 ? std::abs(gv) : 1.0);
            if (!(e <= worst)) worst = e;
        }
        std::cout << name << ": " << what << " max rel err = " << worst << '\n';
        CHECK(worst <= 1e-12);
    };
    const auto layers = [](const double (&a)[3][3]) {
        NdArray r{{3, 3}, {}};
        for (const auto& row : a) r.data.insert(r.data.end(), std::begin(row), std::end(row));
        return r;
    };
    rel_check("grain_a_coarsest", vec({gl.a_coarsest[0], gl.a_coarsest[1], gl.a_coarsest[2]}),
        otaru::read_npy(g / "grain_a_coarsest.npy"));
    rel_check("grain_n_px10", layers(gp.n), otaru::read_npy(g / "grain_n_px10.npy"));
    rel_check("grain_od_px10", layers(gp.od), otaru::read_npy(g / "grain_od_px10.npy"));
    rel_check("grain_sigma_dye_px10", layers(gp.sigma_dye), otaru::read_npy(g / "grain_sigma_dye_px10.npy"));

    // The velvia scan case does not use the print constants: they are still computed, but not compared.
    auto f = otaru::precompute_filming(d, baked);
    auto p = otaru::precompute_printing(d, baked, f);
    if (d.s.scan_film) return;
    CHECK(compare(name, "i_print", p.i_print, otaru::read_npy(g / "i_print.npy")) <= 1e-12);
    CHECK(compare(name, "d_mid", p.d_mid, otaru::read_npy(g / "d_mid.npy")) <= 1e-12);
    // The case's settings with auto_exposure on (P10-R17): the mid-grey raw scaled by its own metered EV
    // (_midgray_autoexposure_scale, runtime/stages/filming.py:143-170@28bf883).
    auto d_ae = d;
    d_ae.s.auto_exposure = true;
    const auto p_ae = otaru::precompute_printing(d_ae, baked, f);
    CHECK(compare(name, "d_mid_ae", p_ae.d_mid, otaru::read_npy(g / "d_mid_ae.npy")) <= 1e-12);
    CHECK(compare(name, "print_curves", p.print_curves, otaru::read_npy(g / "print_curves.npy")) <= 1e-12);
    CHECK(compare(name, "print_log_exposure", p.print_log_exposure, d.print.data.log_exposure) == 0.0);

    const double gf = otaru::read_npy(g / "f_mid.npy").at(0);
    const double rel = std::abs(p.f_mid - gf) / std::abs(gf);
    std::cout << name << ": f_mid rel err = " << rel << " ours " << p.f_mid << " golden " << gf << '\n';
    CHECK(rel <= 1e-12);
    if (name == "portra400_endura") {
        const double ref = 0.83908647029334982;   // 28bf883 golden (plan 10 task 3); 3bb2c2d: 0.83574992440209239 (research A.3 E14)
        CHECK(std::abs(p.f_mid - ref) / ref <= 1e-12);
    }

    const auto valid = otaru::read_npy(g / "film_valid.npy");
    CHECK_EQ(p.film_lo, int(valid.at(0)));
    CHECK_EQ(p.film_hi, int(valid.at(1)));

    // print_weights = i_print * nan_to_num(10^log_sensitivity); preflash is 0 by default
    CHECK(p.print_weights.shape == (std::vector<size_t>{81, 3}));
    for (size_t l = 0; l < 81; ++l)
        for (size_t c = 0; c < 3; ++c) {
            double s = std::pow(10.0, d.print.data.log_sensitivity.at(l, c));
            if (std::isnan(s)) s = 0;
            CHECK_EQ(p.print_weights.at(l, c), p.i_print.at(l) * s);
        }
    for (double v : p.preflash) CHECK_EQ(v, 0.0);
}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: test_precompute_print <precompute golden folder>\n";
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
    return check_result();
}
