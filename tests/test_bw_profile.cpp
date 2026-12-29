#include "check.hpp"
#include "engine/paths.hpp"
#include "engine/profile.hpp"
#include <nlohmann/json.hpp>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <stdexcept>
#include <optional>
#include <string>

using namespace otaru;

// FNV-1a over every array of a profile (shape, then the bytes of the values, NaN included).
static uint64_t fingerprint(const Profile& p) {
    uint64_t h = 1469598103934665603ull;
    auto byte = [&](unsigned char b) { h = (h ^ b) * 1099511628211ull; };
    auto arr = [&](const NdArray& a) {
        for (size_t s : a.shape) for (int i = 0; i < 8; ++i) byte((s >> (8 * i)) & 0xff);
        for (double v : a.data) { unsigned char b[8]; std::memcpy(b, &v, 8); for (auto c : b) byte(c); }
    };
    const ProfileData& d = p.data;
    for (const NdArray* a : {&d.wavelengths, &d.log_sensitivity, &d.hanatos2025_adaptation_window_params,
                             &d.hanatos2025_adaptation_surface_params, &d.channel_density, &d.base_density,
                             &d.midscale_neutral_density, &d.log_exposure, &d.density_curves, &d.density_curves_layers,
                             &d.density_curves_model.centers, &d.density_curves_model.amplitudes,
                             &d.density_curves_model.sigmas})
        arr(*a);
    return h;
}

// Recorded with the loader of 7559684, before the BW shape was accepted (plan 13 task 1).
static const std::map<std::string, uint64_t> colour_fingerprints = {
    {"fujifilm_c200", 0xa650138a835e5463ull},
    {"fujifilm_crystal_archive_typeii", 0x16c4569cc9f03a94ull},
    {"fujifilm_pro_400h", 0x923b23846962396eull},
    {"fujifilm_provia_100f", 0x93230fcbaa5fc366ull},
    {"fujifilm_velvia_100", 0x4627098acf593f7full},
    {"fujifilm_xtra_400", 0x5e845bd3b27c714eull},
    {"kodak_2383", 0x9cbf7e3328b98a28ull},
    {"kodak_2393", 0xe666ecd1b85de64eull},
    {"kodak_ektachrome_100", 0x59690d66110ae475ull},
    {"kodak_ektacolor_edge", 0x832f0c57e77d883cull},
    {"kodak_ektar_100", 0x5dd03e057dfef2c5ull},
    {"kodak_endura_premier", 0x00dcbcb90f382777ull},
    {"kodak_gold_200", 0xe5fe3aff6047ab4dull},
    {"kodak_kodachrome_64", 0x44a066677735fa8cull},
    {"kodak_portra_160", 0x686a0b66a85b9811ull},
    {"kodak_portra_400", 0x53e18a9c90825451ull},
    {"kodak_portra_800", 0x89396913da535337ull},
    {"kodak_portra_800_push1", 0x22f308e18af3fdc5ull},
    {"kodak_portra_800_push2", 0x8f5dd57bce72157cull},
    {"kodak_portra_endura", 0xc1ab373fdbb82d2cull},
    {"kodak_supra_endura", 0x7d52b9b01f95ec3full},
    {"kodak_ultra_endura", 0xc31a561bcaff0120ull},
    {"kodak_ultramax_400", 0x4a03689460db9d4aull},
    {"kodak_verita_200d", 0x52fab647c45a0365ull},
    {"kodak_vision3_200t", 0xcfb35fe189af1284ull},
    {"kodak_vision3_250d", 0xa7636f6498171176ull},
    {"kodak_vision3_500t", 0x6a3716317579cdebull},
    {"kodak_vision3_50d", 0xe6c6b4d5842836b2ull},
};

static bool same(double a, double b) { return a == b || (std::isnan(a) && std::isnan(b)); }   // log_sensitivity may hold NaN

int main(int argc, char**) {
    auto dir = data_dir() / "profiles";
    if (argc > 1) {   // print mode: regenerate the table
        for (auto& n : list_profiles(dir)) {
            Profile p = load_profile(dir, n);
            if (p.info.channel_model == "color")
                std::printf("    {\"%s\", 0x%016llxull},\n", n.c_str(), (unsigned long long)fingerprint(p));
            else
                std::printf("BW    {\"%s\", 0x%016llxull},\n", n.c_str(), (unsigned long long)fingerprint(bw_lanes(select_development_time(p, std::nullopt))));
        }
        return 0;
    }
    for (auto& n : list_profiles(dir)) {
        Profile p = load_profile(dir, n);
        if (p.info.channel_model != "color") continue;
        auto it = colour_fingerprints.find(n);
        CHECK(it != colour_fingerprints.end() && it->second == fingerprint(p));   // colour_unchanged
        CHECK(p.data.development_time.empty());
    }
    CHECK_EQ(colour_fingerprints.size(), 28u);

    // loads_three
    Profile trix = load_profile(dir, "kodak_trix"), dx = load_profile(dir, "kodak_doublex"), p2302 = load_profile(dir, "kodak_2302");
    CHECK(trix.data.development_time == std::vector<double>{1});
    CHECK((dx.data.development_time == std::vector<double>{4, 5, 6.5, 9, 12}));
    CHECK((p2302.data.development_time == std::vector<double>{2, 3.5, 5, 7, 9}));
    for (const Profile* p : {&trix, &dx, &p2302}) CHECK_EQ(p->info.channel_model, "bw");
    CHECK_EQ(trix.info.type, "positive");
    CHECK_EQ(p2302.info.stage, "printing");
    CHECK(is_bw(dx) && !is_bw(load_profile(dir, "kodak_portra_400")));

    // fold_nearest
    auto picked = [&](double t) { return select_development_time(dx, t).data.development_time; };
    CHECK(picked(6.0) == std::vector<double>{6.5});
    CHECK(picked(7.75) == std::vector<double>{6.5});   // tie between 6.5 and 9: the earlier column
    CHECK(picked(100) == std::vector<double>{12});
    CHECK(picked(-3) == std::vector<double>{4});

    // fold_default
    CHECK(select_development_time(dx, std::nullopt).data.development_time == std::vector<double>{6.5});
    CHECK(select_development_time(p2302, std::nullopt).data.development_time == std::vector<double>{5});
    CHECK(select_development_time(trix, std::nullopt).data.development_time == std::vector<double>{1});

    // fold_curves: one column, and the 4 min and 12 min columns differ (max over nodes 1.20 vs 2.56)
    auto maxc = [](const Profile& p) { double m = -1e9; for (double v : p.data.density_curves.data) m = std::max(m, v); return m; };
    Profile f4 = select_development_time(dx, 4.0), f12 = select_development_time(dx, 12.0);
    CHECK(f4.data.density_curves.shape == std::vector<size_t>{256, 1});
    CHECK(f4.data.density_curves_layers.shape == (std::vector<size_t>{256, 3, 1}));
    CHECK(f4.data.base_density.shape == std::vector<size_t>{81});
    CHECK(f4.data.density_curves_model.centers.shape == (std::vector<size_t>{1, 3}));
    CHECK_NEAR(maxc(f4), 1.20, 0.01);
    CHECK_NEAR(maxc(f12), 2.56, 0.01);
    CHECK(dx.data.density_curves.shape == (std::vector<size_t>{256, 5}));   // input unchanged
    // the folded column is the file's column
    for (size_t i = 0; i < 256; ++i) CHECK_EQ(f12.data.density_curves.at(i, 0), dx.data.density_curves.at(i, 4));
    CHECK_EQ(f12.data.density_curves_model.centers.at(0, 1), dx.data.density_curves_model.centers.at(4, 1));

    // lanes
    Profile L = bw_lanes(select_development_time(dx, std::nullopt));
    CHECK(L.data.log_sensitivity.shape == (std::vector<size_t>{81, 3}));
    CHECK(L.data.channel_density.shape == (std::vector<size_t>{81, 3}));
    for (size_t w = 0; w < 81; ++w) {
        for (size_t c = 1; c < 3; ++c) CHECK(same(L.data.log_sensitivity.at(w, c), L.data.log_sensitivity.at(w, 0)));
        for (size_t c = 0; c < 3; ++c) CHECK_NEAR(L.data.channel_density.at(w, c), 1.0 / 3.0, 1e-15);
    }
    CHECK(L.data.density_curves.shape == (std::vector<size_t>{256, 3}));
    CHECK(L.data.density_curves_model.centers.shape == (std::vector<size_t>{3, 3}));
    CHECK_EQ(L.info.channel_model, "bw");
    NdArray mc = model_curves(L.data.density_curves_model, L.data.log_exposure, false);
    CHECK(mc.shape == (std::vector<size_t>{256, 3}));
    for (size_t i = 0; i < 256; ++i) CHECK(same(mc.at(i, 0), mc.at(i, 1)) && same(mc.at(i, 1), mc.at(i, 2)));
    // the lane shapes digest consumes (plan 13 task 2): sub-layers {256,3,3} with three equal lanes, base density {81}
    CHECK(L.data.density_curves_layers.shape == (std::vector<size_t>{256, 3, 3}));
    for (size_t i = 0; i < 256; ++i)
        for (size_t k = 0; k < 3; ++k)
            for (size_t c = 1; c < 3; ++c)
                CHECK(same(L.data.density_curves_layers.at(i, k, c), L.data.density_curves_layers.at(i, k, 0)));
    CHECK(L.data.base_density.shape == std::vector<size_t>{81});
    for (size_t w = 0; w < 81; ++w) CHECK_EQ(L.data.base_density.at(w), dx.data.base_density.at(w, 2));   // 6.5 min column

    // bw_valid: several curve columns without their development times are refused (task 1 review, minor 3)
    {
        std::ifstream in(dir / "kodak_doublex.json", std::ios::binary);
        std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        const std::string key = "\"development_time\"";
        const size_t at = text.find(key);
        CHECK(at != std::string::npos);
        text.replace(at, key.size(), "\"development_time_gone\"");   // an unknown key: ignored, so the times are missing
        const auto tmp = std::filesystem::temp_directory_path() / "otaru_test_bw_profile";
        std::filesystem::create_directories(tmp);
        std::ofstream(tmp / "kodak_doublex.json", std::ios::binary) << text;
        bool refused = false;
        try {
            load_profile(tmp, "kodak_doublex");
        } catch (const std::runtime_error& e) {
            refused = std::string(e.what()).find("Invalid profile") != std::string::npos;
        }
        CHECK(refused);
        std::filesystem::remove_all(tmp);
    }

    // colour_fold_is_identity
    Profile pt = load_profile(dir, "kodak_portra_400");
    CHECK(fingerprint(select_development_time(pt, 9.0)) == fingerprint(pt));
    CHECK(fingerprint(bw_lanes(pt)) == fingerprint(pt));

    // ---- plan 13b task 1 (P13b-R4)
    const auto sl = data_dir().parent_path() / "spektralab" / "profiles", fotu = data_dir().parent_path() / "fotufilm" / "profiles";
    auto same_bytes = [](const NdArray& a, const NdArray& b) {
        return a.shape == b.shape && a.data.size() == b.data.size() &&
               (a.data.empty() || std::memcmp(a.data.data(), b.data.data(), a.data.size() * 8) == 0);
    };

    // cdfs_alias: SpektraLab's "cdfs" is norm_cdfs; its lanes are already there, bw_lanes leaves it alone
    Profile tx = load_profile(sl, "kodak_tri_x_400");
    CHECK_EQ(tx.data.density_curves_model.model_type, "norm_cdfs");
    CHECK_EQ(tx.info.channel_model, "bw");
    CHECK(tx.data.log_sensitivity.shape == (std::vector<size_t>{81, 3}));
    {
        Profile b = bw_lanes(tx);
        CHECK(fingerprint(b) == fingerprint(tx));
        CHECK(same_bytes(b.data.channel_density, tx.data.channel_density) && same_bytes(b.data.log_sensitivity, tx.data.log_sensitivity));
        CHECK(fingerprint(select_development_time(tx, std::nullopt)) == fingerprint(tx));
    }

    // multigrade
    Profile mg = load_profile(sl, "ilford_multigrade_iv_rc");
    CHECK_EQ(mg.info.stage, "printing");
    CHECK_EQ(mg.info.support, "paper");
    {
        Profile b = bw_lanes(mg);
        CHECK(fingerprint(b) == fingerprint(mg));
        for (size_t w = 0; w < b.data.channel_density.shape[0]; ++w)
            for (size_t c = 0; c < 3; ++c) CHECK_EQ(b.data.channel_density.at(w, c), 1.0);
        bool differ01 = false, differ12 = false;
        for (size_t i = 0; i < b.data.density_curves.shape[0]; ++i) {
            differ01 |= b.data.density_curves.at(i, 0) != b.data.density_curves.at(i, 1);
            differ12 |= b.data.density_curves.at(i, 1) != b.data.density_curves.at(i, 2);
        }
        CHECK(differ01 && differ12);
    }

    // default_time
    Profile hp5 = load_profile(fotu, "ilford_hp5_plus");
    CHECK(hp5.data.default_development_time && *hp5.data.default_development_time == 6.5);
    CHECK((hp5.data.development_time == std::vector<double>{6.5, 9.5, 14}));
    CHECK(select_development_time(hp5, std::nullopt).data.development_time == std::vector<double>{6.5});
    CHECK(select_development_time(hp5, 9.5).data.development_time == std::vector<double>{9.5});
    const std::map<std::string, double> default_times = {{"ilford_fp4_plus", 8}, {"ilford_delta_3200", 9}, {"kodak_tmax_100", 6},
                                                         {"fujifilm_acros_100_ii", 7}};
    for (const auto& [n, t] : default_times)
        CHECK(select_development_time(load_profile(fotu, n), std::nullopt).data.development_time == std::vector<double>{t});
    CHECK(!dx.data.default_development_time);
    CHECK(select_development_time(dx, std::nullopt).data.development_time == std::vector<double>{6.5});   // no key: the middle

    // lanes_scale_file: the file's silver column, a third into each lane
    {
        Profile one = select_development_time(dx, std::nullopt);
        for (double& v : one.data.channel_density.data) v = 0.9;
        Profile b = bw_lanes(one);
        for (double v : b.data.channel_density.data) CHECK_NEAR(v, 0.3, 1e-15);
    }
    // the upstream BW profiles' lanes as before this task (recorded with the loader of 239b010)
    const std::map<std::string, uint64_t> bw_fingerprints = {
        {"kodak_2302", 0xb3528471acd81059ull},
        {"kodak_doublex", 0x077e03f9b2072e39ull},
        {"kodak_trix", 0x942a6e918a2b0200ull},
    };
    for (const auto& [n, h] : bw_fingerprints)
        CHECK(fingerprint(bw_lanes(select_development_time(load_profile(dir, n), std::nullopt))) == h);

    // model_shapes: amplitudes {N,K+1} against centers {N,K}
    {
        std::ifstream in(dir / "kodak_doublex.json", std::ios::binary);
        nlohmann::json j = nlohmann::json::parse(in);
        for (auto& row : j["data"]["density_curves_model"]["amplitudes"]) row.push_back(0.5);
        const auto tmp = std::filesystem::temp_directory_path() / "otaru_test_bw_profile_shapes";
        std::filesystem::create_directories(tmp);
        std::ofstream(tmp / "kodak_doublex.json", std::ios::binary) << j.dump();
        bool refused = false;
        try {
            load_profile(tmp, "kodak_doublex");
        } catch (const std::runtime_error& e) {
            refused = std::string(e.what()).find("Invalid profile") != std::string::npos;
        }
        CHECK(refused);
        std::filesystem::remove_all(tmp);
    }

    // merge
    {
        NdArray in{{256, 4, 3}, {}};
        for (size_t i = 0; i < 256 * 4 * 3; ++i) in.data.push_back(0.001 * double((i * 7919) % 1000) + 1e-3 * double(i % 5));
        NdArray m = merge_sublayers(in, 3);
        CHECK(m.shape == (std::vector<size_t>{256, 3, 3}));
        for (size_t i = 0; i < 256; ++i)
            for (size_t c = 0; c < 3; ++c) {
                CHECK_EQ(m.at(i, 0, c), in.at(i, 0, c));
                CHECK_EQ(m.at(i, 1, c), in.at(i, 1, c));
                CHECK_NEAR(m.at(i, 2, c), in.at(i, 2, c) + in.at(i, 3, c), 1e-15);
                double sa = 0, sb = 0;
                for (size_t k = 0; k < 4; ++k) sa += in.at(i, k, c);
                for (size_t k = 0; k < 3; ++k) sb += m.at(i, k, c);
                CHECK_NEAR(sa, sb, 1e-12);
            }
        NdArray three = merge_sublayers(m, 3);
        CHECK(same_bytes(three, m));
    }
    return check_result();
}
