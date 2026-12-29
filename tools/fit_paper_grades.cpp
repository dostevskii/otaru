// One-off refit of Multigrade IV RC's grade table on OTARU's engine (plan 13b, P13b-R8); built, never installed, GPU.
// usage: fit_paper_grades <data dir> > paper_grades.json   (<data dir> = .../data/spektrafilm, as digest takes it)
// Scene (tests/bw_scene.hpp, the scene of bw_checks): kodak_tri_x_400 at its default time on ilford_multigrade_iv_rc,
// grain / glare / halation / DIR / auto exposure off, sRGB out, the seven-stop ramp 0.184 * 2^k, k = -3..3.
// 1. The pack (m, y) starts at SpektraLab's. 2. d* = grade 2's 18 % density at print exposure 1, 0.75 when outside
// (0.60, 0.90). 3. Each grade's print exposure by log bisection on 0.1..10 until |d_mid - d*| < 0.002 D. 4. Pass:
// S00 < S0 < ... < S5 and S5 > 1.3 S00; else every filter value times a common k (bisection on 1..3, the smallest k with
// S5 > 1.43 S00) and 3 again. The table on stdout; per grade S, d_mid and the bisection steps on stderr.
#include "engine/baked.hpp"
#include "engine/gpu/vk.hpp"
#include "engine/pipeline.hpp"
#include "engine/settings.hpp"
#include "tests/bw_scene.hpp"

#include <nlohmann/json.hpp>

#include <cmath>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <initializer_list>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace otaru;

namespace {

struct Grade {
    const char* name;
    double m, y;   // SpektraLab 87de3b6 engine/resources_product/paper_grades.json
};
constexpr Grade kSpektraLab[] = {{"00", 0.0, 199.0}, {"0", 0.0, 137.9}, {"1", 0.0, 99.8}, {"2", 0.0, 68.0},
                                 {"3", 0.0, 34.1},   {"4", 39.1, 0.0},  {"5", 151.7, 0.0}};

// v to `decimals` places (dividing by the power of ten gives the double nearest the decimal)
double round_to(double v, int decimals) {
    const double scale = std::pow(10.0, decimals);
    return std::round(v * scale) / scale;
}

struct Fitter {
    Pipeline& p;
    const Baked& b;
    Digested base;   // digest of the scene's settings

    bw_scene::RampDensity measure(double m, double y, double pe) {
        Digested d = base;
        d.c_filter_neutral = 0;
        d.m_filter_neutral = m;
        d.y_filter_neutral = y;
        d.s.print_exposure = pe;
        p.configure(std::move(d));
        return bw_scene::ramp_density(p, b);
    }
    // The print exposure that puts the ramp's mid-grey at d_star (log bisection on 0.1..10, 0.002 D).
    double fit_exposure(double m, double y, double d_star, int& steps) {
        double lo = std::log(0.1), hi = std::log(10.0);
        for (steps = 1; steps <= 60; ++steps) {
            const double mid = (lo + hi) / 2;
            const double d = measure(m, y, std::exp(mid)).d_mid;
            if (std::abs(d - d_star) < 0.002) return std::exp(mid);
            (d < d_star ? lo : hi) = mid;
        }
        throw std::runtime_error("print exposure bisection did not reach d* within 0.1..10");
    }
};

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: fit_paper_grades <data dir (.../data/spektrafilm)> > paper_grades.json\n";
        return 2;
    }
    try {
        const std::filesystem::path data_dir = argv[1];
        gpu::Context ctx(false);
        const Baked baked = load_baked(data_dir.parent_path());
        Pipeline p(ctx, baked);
        Fitter fit{p, baked, digest(bw_scene::quiet("kodak_tri_x_400"), data_dir)};

        const double d2 = fit.measure(0.0, 68.0, 1.0).d_mid;
        const double d_star = d2 > 0.60 && d2 < 0.90 ? d2 : 0.75;
        std::fprintf(stderr, "grade 2 at print exposure 1: d_mid %.4f -> d* %.4f\n", d2, d_star);

        // The table at a common factor k: each grade's (m, y) = k * SpektraLab's (rounded to 0.01) and its fitted
        // print exposure (rounded to 1e-4), measured again with those rounded values.
        struct Row {
            double m, y, pe, d_mid, span;
            int steps;
        };
        const auto table = [&](double k, std::initializer_list<int> which) {
            std::vector<Row> rows(std::size(kSpektraLab));
            for (int i : which) {
                Row& r = rows[size_t(i)];
                r.m = round_to(k * kSpektraLab[i].m, 2);
                r.y = round_to(k * kSpektraLab[i].y, 2);
                r.pe = round_to(fit.fit_exposure(r.m, r.y, d_star, r.steps), 4);
                const auto rd = fit.measure(r.m, r.y, r.pe);
                r.d_mid = rd.d_mid;
                r.span = rd.span;
            }
            return rows;
        };
        const std::initializer_list<int> all = {0, 1, 2, 3, 4, 5, 6};
        const auto passes = [](const std::vector<Row>& r, double ratio) {
            for (size_t i = 1; i < r.size(); ++i)
                if (!(r[i - 1].span < r[i].span)) return false;
            return r[6].span > ratio * r[0].span;
        };

        double k = 1.0;
        std::vector<Row> rows = table(k, all);
        if (!passes(rows, 1.3)) {
            std::fprintf(stderr, "k = 1 fails (S00 %.4f, S5 %.4f); bisection on k\n", rows[0].span, rows[6].span);
            const auto ends_ok = [&](double kk) {
                const auto r = table(kk, {0, 6});
                std::fprintf(stderr, "  k %.4f: S00 %.4f S5 %.4f\n", kk, r[0].span, r[6].span);
                return r[6].span > 1.43 * r[0].span;
            };
            if (!ends_ok(3.0)) throw std::runtime_error("no k in 1..3 gives S5 > 1.43 S00");
            double lo = 1.0, hi = 3.0;
            while (hi - lo > 0.005) {
                const double mid = (lo + hi) / 2;
                (ends_ok(mid) ? hi : lo) = mid;
            }
            k = round_to(hi, 3);
            if (k < hi) k += 0.001;   // stay on the passing side
            rows = table(k, all);
            if (!passes(rows, 1.3)) throw std::runtime_error("the table at k = " + std::to_string(k) + " still fails");
        }

        for (size_t i = 0; i < rows.size(); ++i)
            std::fprintf(stderr, "grade %-2s m %7.2f y %7.2f print_exposure %.4f  S %.4f  d_mid %.4f  steps %d\n",
                         kSpektraLab[i].name, rows[i].m, rows[i].y, rows[i].pe, rows[i].span, rows[i].d_mid, rows[i].steps);
        std::fprintf(stderr, "k %.3f, d* %.4f\n", k, d_star);

        nlohmann::ordered_json grades = nlohmann::ordered_json::object();
        for (size_t i = 0; i < rows.size(); ++i)
            grades[kSpektraLab[i].name] = {
                {"m_filter_neutral", rows[i].m}, {"y_filter_neutral", rows[i].y}, {"print_exposure", rows[i].pe}};
        nlohmann::ordered_json paper = {
            {"enlarger_illuminant", "TH-KG3"},
            {"film", "kodak_tri_x_400"},
            {"fitted_on", "OTARU 28bf883 engine, tools/fit_paper_grades.cpp"},
            {"fitted", "2026-11-27"},
            {"d_mid", round_to(d_star, 4)},
            {"k", k},
            {"modified_from", "SpektraLab 87de3b6 engine/resources_product/paper_grades.json"},
            {"grades", grades},
        };
        nlohmann::ordered_json out = {{"ilford_multigrade_iv_rc", paper}};
        std::cout << out.dump(1) << "\n";
    } catch (const std::exception& e) {
        std::cerr << "fit_paper_grades: " << e.what() << "\n";
        return 1;
    }
    return 0;
}
