// test_camera_filter (plan 13 task 4, P13-R4), CPU only: the Akima interpolation against scipy 1.18's
// Akima1DInterpolator (values recorded with the oracle venv), the Hoya transmittance curves, "none" leaves the film's
// tc_lut bit for bit, a filter changes the tc_lut and the print balance's mid-grey density.
#include "check.hpp"
#include "engine/baked.hpp"
#include "engine/camera_filter.hpp"
#include "engine/paths.hpp"
#include "engine/precompute/filming.hpp"
#include "engine/precompute/printing.hpp"
#include "engine/settings.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using namespace otaru;

namespace {

uint64_t fnv(const std::vector<double>& v) {
    uint64_t h = 1469598103934665603ull;
    for (double x : v) {
        unsigned char b[8];
        std::memcpy(b, &x, 8);
        for (unsigned char c : b) h = (h ^ c) * 1099511628211ull;
    }
    return h;
}

RenderSettings pair(const char* film, const char* print, const std::string& filter = "none") {
    RenderSettings s;
    s.film = film;
    s.print = print;
    s.camera_filter = filter;
    return s;
}

Digested dg(const RenderSettings& s) { return digest(s, data_dir()); }

}  // namespace

int main() {
    // akima: scipy's reference points, 24 query points (scipy 1.18.1, recorded with tools/oracle's venv), 1e-12
    {
        const std::vector<double> x = {0, 1, 2, 3, 4, 5, 6}, y = {0, 1, 0, 2, 1, 3, 2};
        const std::vector<double> xq = {0.0, 0.2608695652173913, 0.5217391304347826, 0.7826086956521738, 1.0434782608695652,
                                        1.3043478260869565, 1.5652173913043477, 1.826086956521739, 2.0869565217391304,
                                        2.3478260869565215, 2.608695652173913, 2.869565217391304, 3.1304347826086953,
                                        3.391304347826087, 3.652173913043478, 3.9130434782608696, 4.173913043478261,
                                        4.434782608695652, 4.695652173913043, 4.956521739130435, 5.217391304347826,
                                        5.478260869565217, 5.739130434782608, 6.0};
        const std::vector<double> want = {0.0, 0.44362620202186237, 0.7452288978384153, 0.9261116133804552,
                                          1.0020876140379715, 0.7950686282567601, 0.39631790909838105, 0.061477767732390554,
                                          0.053784827812936586, 0.5477110216158456, 1.2670995315196845, 1.8604421796663102,
                                          1.9953151968439222, 1.6863647571299418, 1.244267280348484, 0.988575655461494,
                                          1.207281992274184, 1.8214843428947156, 2.5155749157557317, 2.9700008218952907,
                                          3.0378071833648392, 2.8960302457466924, 2.5500945179584127, 2.0};
        const std::vector<double> got = akima_interp(x, y, xq);
        double worst = 0;
        CHECK_EQ(got.size(), want.size());
        for (size_t i = 0; i < got.size(); ++i) worst = std::max(worst, std::abs(got[i] - want[i]));
        std::printf("akima: max |d| vs scipy %.3g over %zu points\n", worst, got.size());
        CHECK(worst <= 1e-12);
        // linear data is reproduced; outside the data is NaN (scipy's extrapolate=None is False)
        const std::vector<double> lx = {0, 1, 2.5, 3, 7}, ly = {1, 3, 6, 7, 15}, lq = {0.0, 0.3, 2.5, 4.4, 7.0};
        const std::vector<double> lg = akima_interp(lx, ly, lq);
        for (size_t i = 0; i < lq.size(); ++i) CHECK_NEAR(lg[i], 2 * lq[i] + 1, 1e-13);
        CHECK(std::isnan(akima_interp(x, y, std::vector<double>{-0.1})[0]));
        CHECK(std::isnan(akima_interp(x, y, std::vector<double>{6.1})[0]));
        // two points: the line
        CHECK_NEAR(akima_interp(std::vector<double>{0, 2}, std::vector<double>{1, 5}, std::vector<double>{0.5})[0], 2.0, 1e-14);
        bool threw = false;
        try {
            akima_interp(std::vector<double>{0, 0, 1}, std::vector<double>{1, 2, 3}, std::vector<double>{0.5});
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        CHECK(threw);
    }

    const Baked b = load_baked(data_root());
    const std::filesystem::path filters = data_dir() / "filters";

    // transmittance
    {
        const NdArray none = camera_filter_transmittance(filters, "none", b.wavelengths);
        CHECK(none.shape == std::vector<size_t>{b.wavelengths.size()});
        CHECK(std::all_of(none.data.begin(), none.data.end(), [](double v) { return v == 1.0; }));
        // scipy values (color_filter_transmittance at the grid points 380, 480, 580, 680, 780 nm), 1e-12
        const struct {
            const char* name;
            double want[5];
        } rows[] = {
            {"hoya_x0", {0.00852029131798604, 0.4766240486475145, 0.7804703722654881, 0.6232895203536543, 0.8403916295943817}},
            {"hoya_x1", {0.0034611459989236457, 0.23338575840442902, 0.36465286596550683, 0.06586367119926355, 0.08359352693448767}},
            {"hoya_y2", {0.004961125040249703, 0.13317973608460512, 0.988503759491527, 0.9805268275499506, 0.9514299396044119}},
            {"hoya_ya3", {0.004961125040249703, 0.004961125040249703, 0.9321798771761541, 0.9800569994159877, 0.9501682801618601}},
            {"hoya_r1", {0.0016968703553690663, 0.003336382606972943, 0.01212919286466422, 0.9588176874735438, 0.9570971951846612}}};
        for (const auto& r : rows) {
            const NdArray t = camera_filter_transmittance(filters, r.name, b.wavelengths);
            CHECK_EQ(t.size(), b.wavelengths.size());
            double worst = 0;
            for (int k = 0; k < 5; ++k) worst = std::max(worst, std::abs(t.data[size_t(k) * 20] - r.want[k]));
            std::printf("transmittance %-9s max |d| vs scipy at 5 wavelengths %.3g\n", r.name, worst);
            CHECK(worst <= 1e-12);
            CHECK(std::all_of(t.data.begin(), t.data.end(), [](double v) { return std::isfinite(v) && v >= 0 && v <= 1; }));
        }
        // hoya_r1: about 0 below 500 nm, about 1 above 640 nm (r1.csv)
        const NdArray r1 = camera_filter_transmittance(filters, "hoya_r1", b.wavelengths);
        for (size_t l = 0; l < r1.size(); ++l) {
            const double wl = b.wavelengths.data[l];
            if (wl < 500) CHECK(r1.data[l] < 0.01);
            if (wl > 640) CHECK(r1.data[l] > 0.9);
        }
        bool threw = false;
        try {
            camera_filter_transmittance(filters, "hoya_x2", b.wavelengths);
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        CHECK(threw);
        for (const std::string_view f : kCameraFilters)   // every library name loads
            CHECK_EQ(camera_filter_transmittance(filters, f, b.wavelengths).size(), b.wavelengths.size());
    }

    // filming_filter_none_identity: "none" is the tc_lut of before this task (the hashes bw_precompute keeps); every
    // filter changes it, a BW film's too; hoya_ya3 lowers blue against red at the film's neutral
    {
        const FilmingConstants portra = precompute_filming(dg(pair("kodak_portra_400", "kodak_portra_endura")), b);
        CHECK(!kRecordedHere || fnv(portra.tc_lut.data) == 0xdd24659b48d5aff0ull);
        CHECK(!kRecordedHere || fnv(precompute_filming(dg(pair("kodak_vision3_500t", "kodak_2383")), b).tc_lut.data) == 0x1402731bb18e6d7full);
        const uint64_t none_bw = fnv(precompute_filming(dg(pair("kodak_doublex", "kodak_2302")), b).tc_lut.data);
        for (const std::string_view f : kCameraFilters) {
            if (f == "none") continue;
            CHECK(fnv(precompute_filming(dg(pair("kodak_portra_400", "kodak_portra_endura", std::string(f))), b).tc_lut.data) !=
                  0xdd24659b48d5aff0ull);
            CHECK(fnv(precompute_filming(dg(pair("kodak_doublex", "kodak_2302", std::string(f))), b).tc_lut.data) != none_bw);
        }
        const FilmingConstants ya3 = precompute_filming(dg(pair("kodak_portra_400", "kodak_portra_endura", "hoya_ya3")), b);
        const Vec3 n0 = lookup_tc_lut(portra.tc_lut, tri2quad(portra.xy_ref));
        const Vec3 n1 = lookup_tc_lut(ya3.tc_lut, tri2quad(ya3.xy_ref));
        std::printf("neutral raw: none %.4f %.4f %.4f, hoya_ya3 %.4f %.4f %.4f\n", n0[0], n0[1], n0[2], n1[0], n1[1], n1[2]);
        CHECK(n1[0] / n1[2] > 1.5 * (n0[0] / n0[2]));   // red relative to blue goes up
        // shared_filming: a key per (film, filter); the same pair gives the same object
        const Digested da = dg(pair("kodak_portra_400", "kodak_portra_endura"));
        const Digested dy = dg(pair("kodak_portra_400", "kodak_portra_endura", "hoya_ya3"));
        CHECK(&shared_filming(da, b) != &shared_filming(dy, b));
        CHECK(&shared_filming(dy, b) == &shared_filming(dy, b));
        CHECK(fnv(shared_filming(dy, b).tc_lut.data) == fnv(ya3.tc_lut.data));
        CHECK(fnv(shared_filming(da, b).tc_lut.data) == fnv(portra.tc_lut.data));
    }

    // midgrey_follows: the print balance's mid-grey density goes through the filtered film (auto exposure off: the
    // attenuation stays; on: upstream's _midgray_autoexposure_scale puts the mid-grey back at raw 1, the cast stays)
    for (const bool ae : {false, true}) {
        RenderSettings sn = pair("kodak_portra_400", "kodak_portra_endura");
        RenderSettings sr = pair("kodak_portra_400", "kodak_portra_endura", "hoya_r1");
        sn.auto_exposure = sr.auto_exposure = ae;
        const Digested dn = dg(sn), dr = dg(sr);
        const PrintConstants pn = precompute_printing(dn, b, precompute_filming(dn, b));
        const PrintConstants pr = precompute_printing(dr, b, precompute_filming(dr, b));
        double worst = 0;
        for (size_t l = 0; l < pn.d_mid.size(); ++l)
            if (std::isfinite(pn.d_mid.data[l]) && std::isfinite(pr.d_mid.data[l]))
                worst = std::max(worst, std::abs(pn.d_mid.data[l] - pr.d_mid.data[l]));
        std::printf("midgrey_follows (auto_exposure %d): max |d_mid none - hoya_r1| %.4f\n", int(ae), worst);
        CHECK(worst > 0.01);
    }

    // a1_midgrey (plan 25c A1, P25c-R8): the print mid-grey scale the switch turns on, -log2(mean(midgrey_raw(0.184)))
    // in EV per film; recorded only (a photo whose Exposure was set by hand changes by this much when the switch flips)
    for (const auto& [film, print] : {std::pair{"kodak_portra_400", "kodak_portra_endura"},
                                      std::pair{"kodak_gold_200", "kodak_portra_endura"},
                                      std::pair{"ilford_hp5_plus", "ilford_multigrade_iv_rc"},
                                      std::pair{"fujifilm_provia_100f", "kodak_portra_endura"}}) {
        const Digested d = dg(pair(film, print));
        const Vec3 m = midgrey_raw(b, precompute_filming(d, b), 0.184);
        const double ev = -std::log2((m[0] + m[1] + m[2]) / 3);
        std::printf("a1_midgrey %s: %.4f EV\n", film, ev);
        CHECK(std::isfinite(ev));
    }
    return check_result();
}
