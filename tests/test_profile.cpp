#include "check.hpp"
#include "engine/paths.hpp"
#include "engine/profile.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <stdexcept>
#include <string>

using namespace otaru;
namespace fs = std::filesystem;

// True when fn throws std::runtime_error whose what() equals `msg`.
static bool throws_with(const std::function<void()>& fn, const std::string& msg) {
    try {
        fn();
    } catch (const std::runtime_error& e) {
        return msg == e.what();
    }
    return false;
}

int main() {
    auto dir = data_dir() / "profiles";
    auto names = list_profiles(dir);
    CHECK_EQ(names.size(), 31u);   // the three BW profiles of 28bf883 included (M7d1)
    CHECK(std::is_sorted(names.begin(), names.end()));
    for (auto& n : names) load_profile(dir, n);  // all 31 load without throwing
    // P2-R14: only [a-z0-9_]+ names reach the filesystem.
    for (const std::string bad : {"..\\x", "a/b", "Kodak", ""})
        CHECK(throws_with([&] { load_profile(dir, bad); }, "unknown profile '" + bad + "'"));

    auto p = load_profile(dir, "kodak_portra_400");
    CHECK_EQ(p.info.type, "negative");
    CHECK_EQ(p.info.antihalation, "strong");
    CHECK_EQ(p.info.target_print, "kodak_portra_endura");
    CHECK_EQ(p.info.reference_illuminant, "D55");
    CHECK_EQ(p.info.viewing_illuminant, "D50");
    CHECK(p.data.wavelengths.shape == std::vector<size_t>{81});
    CHECK_EQ(p.data.wavelengths.at(0), 380.0);
    CHECK(p.data.log_sensitivity.shape == std::vector<size_t>{81, 3});
    CHECK_EQ(p.data.log_sensitivity.at(0, 0), -3.663122);   // profile data 0.3.4 (28bf883): 6 decimals
    CHECK_EQ(p.data.log_sensitivity.at(0, 2), -1.055441);
    CHECK(std::isnan(p.data.channel_density.at(0, 0)));  // profile_nan
    CHECK(p.data.log_exposure.shape == std::vector<size_t>{256});
    CHECK_EQ(p.data.log_exposure.at(0), -3.0);
    CHECK_EQ(p.data.density_curves.at(0, 0), -0.000731);
    CHECK(p.data.density_curves_layers.shape == std::vector<size_t>{256, 3, 3});
    CHECK_EQ(p.data.density_curves_layers.at(0, 0, 2), 1e-06);
    CHECK_EQ(p.data.hanatos2025_adaptation_window_params.at(0), 433.492349);
    CHECK(p.data.hanatos2025_adaptation_surface_params.shape == std::vector<size_t>{3, 15});
    CHECK_EQ(p.data.density_curves_model.model_type, "norm_cdfs");
    CHECK_EQ(p.data.density_curves_model.centers.at(0, 0), -0.712156);

    // A print's JSON null window params load as {0} (P10-R13; was a 0-d NaN).
    auto pe = load_profile(dir, "kodak_portra_endura");
    CHECK_EQ(pe.data.hanatos2025_adaptation_window_params.size(), 0u);
    // Curves from the norm_cdfs model (P10-R13): the stored arrays differ from the model (research 1.3: 4.2e-3 D).
    auto p4 = load_profile(dir, "kodak_portra_400");
    CHECK_EQ(p4.data.density_curves_model.model_type, "norm_cdfs");
    Profile r = p4;
    refresh_curves_from_model(r);
    CHECK(r.data.density_curves.shape == (std::vector<size_t>{256, 3}));
    CHECK(r.data.density_curves_layers.shape == (std::vector<size_t>{256, 3, 3}));
    double worst = 0;
    for (size_t i = 0; i < r.data.density_curves.size(); ++i)
        worst = std::max(worst, std::abs(r.data.density_curves.data[i] - p4.data.density_curves.data[i]));
    std::printf("portra_400 model vs stored curves: max |d| %.3e\n", worst);
    CHECK(worst > 1e-4 && worst < 1e-2);
    Profile one = p4;   // a one-layer model: the total is that layer, no sub-layer table (Python: None)
    for (NdArray* a : {&one.data.density_curves_model.centers, &one.data.density_curves_model.amplitudes,
                       &one.data.density_curves_model.sigmas})
        *a = NdArray{{3, 1}, {a->at(0, 0), a->at(1, 0), a->at(2, 0)}};
    refresh_curves_from_model(one);
    CHECK_EQ(one.data.density_curves_layers.size(), 0u);
    CHECK_EQ(one.data.density_curves.at(100, 1), r.data.density_curves_layers.at(100, 0, 1));
    // A sigma under the default-chemistry floor 0.05 is evaluated at 0.05 (utils/morph_curves.py:64, 279-283@28bf883).
    Profile thin = p4, floored = p4;
    thin.data.density_curves_model.sigmas.data[0] = 0.01;   // (c 0, k 0); every stored sigma is >= 0.05
    floored.data.density_curves_model.sigmas.data[0] = 0.05;
    refresh_curves_from_model(thin);
    refresh_curves_from_model(floored);
    CHECK(thin.data.density_curves_layers.data == floored.data.density_curves_layers.data);
    CHECK(thin.data.density_curves.data == floored.data.density_curves.data);
    CHECK(thin.data.density_curves.data != r.data.density_curves.data);   // the change reached the curves
    CHECK_EQ(DensityCurvesModel{}.model_type, "norm_cdfs");
    Profile bad = p4;
    bad.data.density_curves_model.model_type = "cdfs";
    CHECK(throws_with([&] { refresh_curves_from_model(bad); },
                      "profile 'kodak_portra_400': density curves model: need norm_cdfs with {3,K} centers, "
                      "amplitudes and sigmas"));
    bool threw = false;
    Profile two = p4;   // a model that is not {3,K}
    two.data.density_curves_model.centers.shape = {2, 4};
    threw = false;
    try { refresh_curves_from_model(two); } catch (const std::runtime_error&) { threw = true; }
    CHECK(threw);

    // Synthetic profiles: kodak_portra_400 with exactly one change, written as <stock>.json.
    auto tmp = fs::temp_directory_path() / "otaru_test_profile";
    fs::create_directories(tmp);
    nlohmann::json base;
    {
        std::ifstream in(dir / "kodak_portra_400.json");
        in >> base;
    }
    auto write = [&](const std::string& stock, const std::function<void(nlohmann::json&)>& change) {
        nlohmann::json j = base;
        change(j);
        std::ofstream out(tmp / (stock + ".json"));
        out << j.dump();
    };
    auto rejects = [&](const std::string& stock, const std::function<void(nlohmann::json&)>& change) {
        write(stock, change);
        return throws_with([&] { load_profile(tmp, stock); }, "Invalid profile '" + stock + "'");
    };

    // density_curves has 255 rows vs 256 log_exposure entries.
    CHECK(rejects("broken", [](auto& j) { j["data"]["density_curves"].erase(255); }));
    // Ragged: one row of length 2.
    CHECK(rejects("ragged", [](auto& j) { j["data"]["density_curves"][5] = {1.0, 2.0}; }));
    // Mixed depth: scalar next to an array.
    CHECK(rejects("mixed", [](auto& j) { j["data"]["density_curves"] = nlohmann::json::parse("[1,[2]]"); }));
    // Enum validation (rule shared by all info enums).
    CHECK(rejects("sideways", [](auto& j) { j["info"]["type"] = "sideways"; }));

    // target_print null -> empty string.
    write("noprint", [](auto& j) { j["info"]["target_print"] = nullptr; });
    CHECK_EQ(load_profile(tmp, "noprint").info.target_print, "");

    // Unknown and legacy info keys are ignored.
    write("extra", [](auto& j) {
        j["info"]["log_exposure_midscale_neutral"] = 1;
        j["info"]["some_new_key"] = "x";
    });
    CHECK_EQ(load_profile(tmp, "extra").info.type, "negative");

    // Missing optional array key -> shape {0}.
    write("nowindow", [](auto& j) { j["data"].erase("hanatos2025_adaptation_window_params"); });
    CHECK(load_profile(tmp, "nowindow").data.hanatos2025_adaptation_window_params.shape ==
          std::vector<size_t>{0});

    // profile_midscale_optional (P15d-R5, as Python 28bf883): a colour profile without midscale_neutral_density (key missing or
    // null) loads; one that has it with a wrong length is still rejected.
    write("nomidscale", [](auto& j) { j["data"].erase("midscale_neutral_density"); });
    CHECK_EQ(load_profile(tmp, "nomidscale").data.midscale_neutral_density.size(), 0u);
    write("nullmidscale", [](auto& j) { j["data"]["midscale_neutral_density"] = nullptr; });
    CHECK_EQ(load_profile(tmp, "nullmidscale").data.midscale_neutral_density.size(), 0u);
    CHECK(rejects("shortmidscale", [](auto& j) {
        j["data"]["midscale_neutral_density"] = nlohmann::json::array();
        for (int i = 0; i < 80; ++i) j["data"]["midscale_neutral_density"].push_back(0.1);
    }));

    fs::remove_all(tmp);
    return check_result();
}
