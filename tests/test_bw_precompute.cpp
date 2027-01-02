// test_bw_precompute [--print] (plan 13 task 2, P13-R2, R3): the BW 3-lane path on the CPU, no GPU. digest folds the
// development time and makes the lanes with the bw grain, coupler and halation tables (28bf883 grain.toml,
// couplers.toml, params_builder.py:182-300, model/diffusion.py:61-73 match_channels: the first value); the BW tc_lut has
// no window and no white normalisation (utils/spectral_upsampling.py:397-415); colour digests and tc_luts are unchanged.
// --print: the colour tc_lut hashes (recorded at 810b9d2, before this task's engine change) and the digest fingerprints of
// every data/spektrafilm profile (recorded at 2681793, before plan 13b task 2's engine change).
// Plan 13b task 2 (P13b-R3, R5, R6, R14): the Fotufilm and SpektraLab films through digest (three profile folders, the four
// Fotufilm sub-layers merged to three for the grain only, the grain rows), the mid-grey raw of each new film.
#include "check.hpp"
#include "engine/baked.hpp"
#include "engine/paths.hpp"
#include "engine/precompute/filming.hpp"
#include "engine/precompute/printing.hpp"
#include "engine/settings.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using namespace otaru;

namespace {

uint64_t fnv(const std::vector<double>& v, uint64_t h = 1469598103934665603ull) {
    for (double x : v) {
        unsigned char b[8];
        std::memcpy(b, &x, 8);
        for (unsigned char c : b) h = (h ^ c) * 1099511628211ull;
    }
    return h;
}

// Every array of a profile, shapes included.
uint64_t fingerprint(const Profile& p) {
    uint64_t h = 1469598103934665603ull;
    const ProfileData& d = p.data;
    for (const NdArray* a : {&d.wavelengths, &d.log_sensitivity, &d.hanatos2025_adaptation_window_params,
                             &d.hanatos2025_adaptation_surface_params, &d.channel_density, &d.base_density,
                             &d.midscale_neutral_density, &d.log_exposure, &d.density_curves, &d.density_curves_layers,
                             &d.density_curves_model.centers, &d.density_curves_model.amplitudes,
                             &d.density_curves_model.sigmas}) {
        h = fnv(std::vector<double>(a->shape.begin(), a->shape.end()), h);
        h = fnv(a->data, h);
    }
    return fnv(d.development_time, h);
}

RenderSettings pair(const char* film, const char* print) {
    RenderSettings s;
    s.film = film;
    s.print = print;
    return s;
}

Digested dg(const RenderSettings& s) { return digest(s, data_dir()); }

bool equal_lanes(const NdArray& a) {   // {..., 3}: the three lanes bit for bit
    if (a.shape.empty() || a.shape.back() != 3) return false;
    for (size_t i = 0; i < a.data.size(); i += 3)
        if (std::memcmp(&a.data[i], &a.data[i + 1], 8) != 0 || std::memcmp(&a.data[i], &a.data[i + 2], 8) != 0) return false;
    return true;
}

// A digest's film and print arrays (fingerprint) and its neutral filters, grain, DIR and spatial numbers.
uint64_t digest_fingerprint(const Digested& d) {
    std::vector<double> v{d.c_filter_neutral, d.m_filter_neutral, d.y_filter_neutral};
    const StochasticDigest& g = d.stochastic;
    const SpatialDigest& sp = d.spatial;
    for (const Vec3& x : {g.rms_granularity, g.uniformity, g.density_min, g.particle_scale_sublayers, d.gamma_samelayer,
                          d.langmuir_donor_k, d.langmuir_receiver_k, sp.halation_strength, sp.halation_first_sigma_um,
                          sp.scatter_core_um, sp.scatter_tail_um, sp.scatter_tail_weight})
        v.insert(v.end(), x.begin(), x.end());
    for (const Vec2& x : {d.gamma_r_to_gb, d.gamma_g_to_rb, d.gamma_b_to_rg}) v.insert(v.end(), x.begin(), x.end());
    return fnv(v, fingerprint(d.film) ^ (fingerprint(d.print) << 1));
}

double max_abs_diff(const NdArray& a, const NdArray& b) {
    if (a.shape != b.shape) return std::numeric_limits<double>::infinity();
    double m = 0;
    for (size_t i = 0; i < a.data.size(); ++i) m = std::max(m, std::abs(a.data[i] - b.data[i]));
    return m;
}

constexpr const char* kMgrc = "ilford_multigrade_iv_rc";

// The digest fingerprints of every data/spektrafilm profile (a film on kodak_portra_endura, a print under
// kodak_portra_400), recorded with --print at 2681793, before plan 13b task 2's engine change.
constexpr std::pair<const char*, uint64_t> kUpstreamDigests[] = {
    {"fujifilm_c200", 0xccc74ee7ac1c4401ull},
    {"fujifilm_crystal_archive_typeii", 0xef611add9981b941ull},
    {"fujifilm_pro_400h", 0x2457d264c7535526ull},
    {"fujifilm_provia_100f", 0x094e05cf684fa876ull},
    {"fujifilm_velvia_100", 0x0ef78844151720b2ull},
    {"fujifilm_xtra_400", 0xed2709b8b04a8f14ull},
    {"kodak_2302", 0xfe01690ad50e2292ull},
    {"kodak_2383", 0x754267d2727a0ecfull},
    {"kodak_2393", 0x91dcde0b213eebbbull},
    {"kodak_doublex", 0x225efce1d4bec88dull},
    {"kodak_ektachrome_100", 0x75b5a99ea8d706f5ull},
    {"kodak_ektacolor_edge", 0xd8f61d94b4cf6c92ull},
    {"kodak_ektar_100", 0x78a7bd429e92be5aull},
    {"kodak_endura_premier", 0xbd460ed8e15797c4ull},
    {"kodak_gold_200", 0x910a9ce74f297f45ull},
    {"kodak_kodachrome_64", 0xbc4719ce2e7fb86full},
    {"kodak_portra_160", 0x137dc4b68d00d094ull},
    {"kodak_portra_400", 0x3ff3849ef0eadd27ull},
    {"kodak_portra_800", 0x3b1261e57f0d5b00ull},
    {"kodak_portra_800_push1", 0xde0842146ca18216ull},
    {"kodak_portra_800_push2", 0xa6359ee75ee2ece6ull},
    {"kodak_portra_endura", 0x3ff3849ef0eadd27ull},
    {"kodak_supra_endura", 0x4bc1ccbd840cd340ull},
    {"kodak_trix", 0x23ffe8ecc26baa90ull},
    {"kodak_ultra_endura", 0x0ebf6e59e34cf1e2ull},
    {"kodak_ultramax_400", 0xcef1d1a99f00431dull},
    {"kodak_verita_200d", 0xc7f6cfbbc71b17e2ull},
    {"kodak_vision3_200t", 0xdf7089b2337cf557ull},
    {"kodak_vision3_250d", 0xda563a9f3e7cb5a3ull},
    {"kodak_vision3_500t", 0xcedd4d7368cfea09ull},
    {"kodak_vision3_50d", 0xe26f36c2967bb40bull},
};

double max_of(const NdArray& a) { return *std::max_element(a.data.begin(), a.data.end()); }

std::string invalid_argument_of(const RenderSettings& s) {
    try {
        dg(s);
    } catch (const std::invalid_argument& e) {
        return e.what();
    } catch (...) {
        return "<other exception>";
    }
    return "<no exception>";
}

}  // namespace

int main(int argc, char** argv) {
    const bool print = argc > 1 && std::strcmp(argv[1], "--print") == 0;
    const Baked b = load_baked(data_root());
    const uint64_t portra = fnv(precompute_filming(dg(pair("kodak_portra_400", "kodak_portra_endura")), b).tc_lut.data);
    const uint64_t v500t = fnv(precompute_filming(dg(pair("kodak_vision3_500t", "kodak_2383")), b).tc_lut.data);
    std::vector<std::pair<std::string, uint64_t>> upstream;   // colour_and_upstream_unchanged
    for (const auto& name : list_profiles(data_dir() / "profiles")) {
        const bool film = load_profile(data_dir() / "profiles", name).info.stage == "filming";
        upstream.push_back({name, digest_fingerprint(dg(film ? pair(name.c_str(), "kodak_portra_endura")
                                                                : pair("kodak_portra_400", name.c_str())))});
    }
    if (print) {
        std::printf("portra_400 0x%016llx\nvision3_500t 0x%016llx\n", (unsigned long long)portra, (unsigned long long)v500t);
        for (const auto& [name, h] : upstream) std::printf("    {\"%s\", 0x%016llxull},\n", name.c_str(), (unsigned long long)h);
        return 0;
    }

    // digest_lanes
    const Digested dx = dg(pair("kodak_doublex", "kodak_2302"));
    CHECK(dx.film.data.density_curves.shape == (std::vector<size_t>{256, 3}));
    CHECK(equal_lanes(dx.film.data.density_curves));
    CHECK(dx.film.data.density_curves_layers.shape == (std::vector<size_t>{256, 3, 3}));
    CHECK(equal_lanes(dx.film.data.density_curves_layers));
    CHECK(dx.film.data.log_sensitivity.shape == (std::vector<size_t>{81, 3}));
    CHECK(dx.print.data.density_curves.shape == (std::vector<size_t>{256, 3}));   // the BW print's curves: the same lanes
    CHECK(equal_lanes(dx.print.data.density_curves));
    CHECK(dx.print.data.log_sensitivity.shape == (std::vector<size_t>{81, 3}));
    CHECK(dx.film.data.development_time == std::vector<double>{6.5});
    CHECK(dx.print.data.development_time == std::vector<double>{5});
    // grain: [defaults.bw.negative] then [kodak_doublex] (rms 14), the first value in each lane
    const StochasticDigest& g = dx.stochastic;
    CHECK(g.rms_granularity == (Vec3{14, 14, 14}));
    CHECK(g.density_min == (Vec3{0.01, 0.01, 0.01}));
    CHECK(g.uniformity == (Vec3{0.6, 0.6, 0.6}));
    CHECK(g.particle_scale_sublayers == (Vec3{1.0, 0.4, 0.25}));
    // [defaults.bw.positive] then [kodak_trix] (rms 44, density_min 0.003)
    const Digested tx = dg(pair("kodak_trix", "kodak_portra_endura"));
    CHECK(tx.stochastic.rms_granularity == (Vec3{44, 44, 44}));
    CHECK(tx.stochastic.density_min == (Vec3{0.003, 0.003, 0.003}));
    CHECK(tx.stochastic.uniformity == (Vec3{0.6, 0.6, 0.6}));
    CHECK(equal_lanes(tx.film.data.density_curves));
    {   // the user's grain goes on after the preset (P10-R3)
        RenderSettings s = pair("kodak_doublex", "kodak_2302");
        s.grain_rms_scale = 2;
        s.grain_uniformity_offset = 0.1;
        const Digested d = dg(s);
        CHECK(d.stochastic.rms_granularity == (Vec3{28, 28, 28}));
        CHECK_NEAR(d.stochastic.uniformity[0], 0.7, 1e-15);
        CHECK(d.stochastic.uniformity[0] == d.stochastic.uniformity[1] && d.stochastic.uniformity[1] == d.stochastic.uniformity[2]);
    }

    // digest_dir: [defaults.bw.negative]'s first same-layer gamma in each lane, no interlayer term, Langmuir k first value
    CHECK(dx.gamma_samelayer == (Vec3{0.5159, 0.5159, 0.5159}));
    CHECK(dx.gamma_r_to_gb == (Vec2{0, 0}) && dx.gamma_g_to_rb == (Vec2{0, 0}) && dx.gamma_b_to_rg == (Vec2{0, 0}));
    CHECK(tx.gamma_samelayer == (Vec3{0.2291, 0.2291, 0.2291}));
    {
        RenderSettings s = pair("kodak_doublex", "kodak_2302");
        s.dir_gamma_samelayer_r = 0.3;
        s.dir_gamma_samelayer_g = 0.9;   // not read for BW (gamma_samelayer_rgb[:1])
        s.dir_gamma_r_to_g = 0.4;        // no interlayer term for BW
        s.dir_langmuir_donor_k_r = 0.5;
        s.dir_langmuir_donor_k_b = 3;
        s.dir_langmuir_receiver_k_r = 2;
        s.dir_langmuir_receiver_k_g = 0.2;
        const Digested d = dg(s);
        CHECK(d.gamma_samelayer == (Vec3{0.3, 0.3, 0.3}));
        CHECK(d.gamma_r_to_gb == (Vec2{0, 0}));
        CHECK(d.langmuir_donor_k == (Vec3{0.5, 0.5, 0.5}));
        CHECK(d.langmuir_receiver_k == (Vec3{2, 2, 2}));
    }
    const Digested pt = dg(pair("kodak_portra_400", "kodak_portra_endura"));
    CHECK(pt.gamma_samelayer == (Vec3{0.5159, 0.5934, 0.2829}));   // a colour film's gammas unchanged
    CHECK(pt.gamma_r_to_gb == (Vec2{0.4032, 0.2488}));

    // digest_spatial: (cine, strong) -> the colour table's R value 0.015, sigma 50; scatter the first value
    CHECK(dx.spatial.halation_strength == (Vec3{0.015, 0.015, 0.015}));
    CHECK(dx.spatial.halation_first_sigma_um == (Vec3{50, 50, 50}));
    CHECK(dx.spatial.scatter_core_um == (Vec3{2.2, 2.2, 2.2}));
    CHECK(dx.spatial.scatter_tail_um == (Vec3{9.3, 9.3, 9.3}));
    CHECK(dx.spatial.scatter_tail_weight == (Vec3{0.78, 0.78, 0.78}));
    CHECK(pt.spatial.halation_strength == (Vec3{0.015, 0.005, 0.0}));   // colour (still, strong): the three values
    CHECK(pt.spatial.scatter_core_um == (Vec3{2.2, 2.0, 1.6}));

    // time_changes_curves
    {
        RenderSettings s = pair("kodak_doublex", "kodak_2302");
        s.film_development_time = 4;
        const Digested d4 = dg(s);
        s.film_development_time = 12;
        const Digested d12 = dg(s);
        s.film_development_time = 6.5;
        const Digested d65 = dg(s);
        std::printf("Double-X max density: 4 min %.4f, 12 min %.4f\n", max_of(d4.film.data.density_curves),
                    max_of(d12.film.data.density_curves));
        CHECK_NEAR(max_of(d4.film.data.density_curves), 1.20, 0.01);
        CHECK_NEAR(max_of(d12.film.data.density_curves), 2.56, 0.01);
        CHECK(fingerprint(d65.film) == fingerprint(dx.film));   // nullopt = the middle column, 6.5 min
        CHECK(fingerprint(d4.print) == fingerprint(dx.print));  // the film's time leaves the print alone
        s.print_development_time = 2;
        const Digested p2 = dg(s);
        s.print_development_time = 9;
        const Digested p9 = dg(s);
        CHECK(p2.print.data.development_time == std::vector<double>{2});
        CHECK(max_of(p9.print.data.density_curves) > max_of(p2.print.data.density_curves) + 0.5);
        CHECK(equal_lanes(p9.print.data.density_curves));
    }

    // time_checked: 0 < t <= 120, NaN refused; checked whatever the film
    for (const char* key : {"film_development_time", "print_development_time"})
        for (double t : {0.0, -1.0, 121.0, std::numeric_limits<double>::quiet_NaN()}) {
            RenderSettings s;
            (key[0] == 'f' ? s.film_development_time : s.print_development_time) = t;
            const std::string what = invalid_argument_of(s);
            if (what.find(key) == std::string::npos) std::fprintf(stderr, "%s = %g: %s\n", key, t, what.c_str());
            CHECK(what.find(std::string("render setting '") + key + "' out of range") != std::string::npos);
        }
    {
        RenderSettings s = pair("kodak_doublex", "kodak_2302");
        s.film_development_time = 120;
        s.print_development_time = 0.001;
        CHECK_EQ(invalid_argument_of(s), "<no exception>");
    }

    // filming_bw: no window, no white normalisation: three equal lanes, finite
    for (const char* film : {"kodak_doublex", "kodak_trix"}) {
        const FilmingConstants f = precompute_filming(dg(pair(film, "kodak_2302")), b);
        CHECK(f.tc_lut.shape == (std::vector<size_t>{192, 192, 3}));
        CHECK(equal_lanes(f.tc_lut));
        CHECK(std::all_of(f.tc_lut.data.begin(), f.tc_lut.data.end(), [](double v) { return std::isfinite(v); }));
    }
    CHECK(!kRecordedHere || portra == 0xdd24659b48d5aff0ull);   // colour: the bytes before this task (810b9d2)
    CHECK(!kRecordedHere || v500t == 0x1402731bb18e6d7full);

    // colour_digest_unchanged: a colour film or print with development times set digests as with them unset
    int colour = 0;
    for (const auto& name : list_profiles(data_dir() / "profiles")) {
        const Profile p = load_profile(data_dir() / "profiles", name);
        if (p.info.channel_model != "color") continue;
        const bool film = p.info.stage == "filming";
        RenderSettings s = film ? pair(name.c_str(), "kodak_portra_endura") : pair("kodak_portra_400", name.c_str());
        const Digested d0 = dg(s);
        s.film_development_time = 9;
        s.print_development_time = 7;
        const Digested d1 = dg(s);
        const bool same = fingerprint(d1.film) == fingerprint(d0.film) && fingerprint(d1.print) == fingerprint(d0.print) &&
                          d1.stochastic == d0.stochastic && d1.spatial == d0.spatial &&
                          d1.gamma_samelayer == d0.gamma_samelayer && d1.gamma_r_to_gb == d0.gamma_r_to_gb &&
                          d1.gamma_g_to_rb == d0.gamma_g_to_rb && d1.gamma_b_to_rg == d0.gamma_b_to_rg &&
                          d1.langmuir_donor_k == d0.langmuir_donor_k && d1.langmuir_receiver_k == d0.langmuir_receiver_k;
        if (!same) std::fprintf(stderr, "colour digest changed by the development times: %s\n", name.c_str());
        CHECK(same);
        CHECK(d1.film.data.development_time.empty() && d1.print.data.development_time.empty());
        ++colour;
    }
    CHECK_EQ(colour, 28);

    // colour_and_upstream_unchanged: every data/spektrafilm profile digests as before plan 13b task 2
    CHECK_EQ(upstream.size(), std::size(kUpstreamDigests));
    for (size_t i = 0; i < upstream.size() && i < std::size(kUpstreamDigests); ++i) {
        CHECK_EQ(upstream[i].first, std::string(kUpstreamDigests[i].first));
        if (upstream[i].second != kUpstreamDigests[i].second)
            std::fprintf(stderr, "digest changed: %s\n", upstream[i].first.c_str());
        CHECK(!kRecordedHere || upstream[i].second == kUpstreamDigests[i].second);
    }

    // digest_fotufilm: HP5 from data/fotufilm; the four sub-layers merged to three for the grain, the curve the model's
    {
        const Digested hp = dg(pair("ilford_hp5_plus", kMgrc));
        const ProfileData& f = hp.film.data;
        CHECK(f.density_curves_layers.shape == (std::vector<size_t>{256, 3, 3}));
        CHECK(f.density_curves_model.centers.shape == (std::vector<size_t>{3, 4}));
        CHECK(max_abs_diff(f.density_curves, model_curves(f.density_curves_model, f.log_exposure, false)) < 1e-12);
        if (f.density_curves_layers.shape == (std::vector<size_t>{256, 3, 3})) {
            const NdArray four = model_curves_layers(f.density_curves_model, f.log_exposure, false);   // {256,4,3}
            const auto at = [](const NdArray& a, size_t i, size_t k, size_t c) { return a.data[(i * a.shape[1] + k) * 3 + c]; };
            double merged = 0, summed = 0;
            for (size_t i = 0; i < 256; ++i)
                for (size_t c = 0; c < 3; ++c) {
                    for (size_t k = 0; k < 2; ++k)
                        merged = std::max(merged, std::abs(at(f.density_curves_layers, i, k, c) - at(four, i, k, c)));
                    merged = std::max(merged, std::abs(at(f.density_curves_layers, i, 2, c) - (at(four, i, 2, c) + at(four, i, 3, c))));
                    const double sum = at(f.density_curves_layers, i, 0, c) + at(f.density_curves_layers, i, 1, c) +
                                       at(f.density_curves_layers, i, 2, c);
                    summed = std::max(summed, std::abs(sum - f.density_curves.at(i, c)));
                }
            std::printf("digest_fotufilm: merged layers vs model %.3g, layer sum vs curve %.3g\n", merged, summed);
            CHECK(merged < 1e-12);
            CHECK(summed < 1e-12);
        }
        CHECK(hp.stochastic.rms_granularity == (Vec3{16, 16, 16}));
        CHECK(hp.stochastic.uniformity == (Vec3{0.6, 0.6, 0.6}));
        CHECK(hp.stochastic.density_min == (Vec3{0.01, 0.01, 0.01}));
        CHECK(hp.stochastic.particle_scale_sublayers == (Vec3{1.0, 0.4, 0.25}));
    }

    // grain_rows: negs grain.toml (P13b-R6), three lanes; every new film's layers {256,3,3}
    const std::pair<const char*, double> new_films[] = {{"ilford_hp5_plus", 16}, {"ilford_fp4_plus", 10},
                                                        {"ilford_delta_3200", 19}, {"kodak_tmax_100", 8},
                                                        {"fujifilm_acros_100_ii", 7}, {"kodak_tri_x_400", 17}};
    for (const auto& [film, rms] : new_films) {
        const Digested d = dg(pair(film, kMgrc));
        if (d.stochastic.rms_granularity != (Vec3{rms, rms, rms})) std::fprintf(stderr, "grain row: %s\n", film);
        CHECK(d.stochastic.rms_granularity == (Vec3{rms, rms, rms}));
        CHECK(d.film.data.density_curves_layers.shape == (std::vector<size_t>{256, 3, 3}));
    }

    // default_time_render: HP5 unset develops 6.5 min (data.default_development_time), not the middle 9.5
    {
        RenderSettings s = pair("ilford_hp5_plus", kMgrc);
        const Digested d0 = dg(s);
        s.film_development_time = 6.5;
        const Digested d65 = dg(s);
        CHECK(d0.film.data.development_time == std::vector<double>{6.5});
        CHECK(d0.film.data.density_curves.data == d65.film.data.density_curves.data);
    }

    // spektralab_film: Tri-X 400 from data/spektralab; its tc_lut three equal lanes
    {
        const FilmingConstants f = precompute_filming(dg(pair("kodak_tri_x_400", kMgrc)), b);
        CHECK(equal_lanes(f.tc_lut));
    }

    // midgrey_raw (P13b-R14): the 18% grey's film raw of each new film, within a stop of 1, one value in the three lanes
    for (const auto& [film, rms] : new_films) {
        const Vec3 raw = midgrey_raw(b, precompute_filming(dg(pair(film, kMgrc)), b), 0.184);
        std::printf("midgrey_raw %s: %.6f %.6f %.6f (log2 %.4f)\n", film, raw[0], raw[1], raw[2], std::log2(raw[0]));
        CHECK(std::isfinite(raw[0]) && std::abs(std::log2(raw[0])) < 1);
        CHECK(raw[0] == raw[1] && raw[1] == raw[2]);
    }
    return check_result();
}
