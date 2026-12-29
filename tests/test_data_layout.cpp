#include "check.hpp"
#include "engine/paths.hpp"
#include <filesystem>

int main() {
    auto d = otaru::data_dir();
    size_t n = 0;
    for (auto& e : std::filesystem::directory_iterator(d / "profiles"))
        if (e.path().extension() == ".json") ++n;
    CHECK_EQ(n, 31u);
    CHECK(std::filesystem::exists(d / "license" / "SPEKTRAFILM_LICENSE.txt"));
    CHECK_EQ(std::filesystem::file_size(d / "luts" / "spectral_upsampling" / "hanatos2025_irradiance_xy_tc.npy"), 5972096u);
    CHECK(std::filesystem::exists(d / "profiles" / "kodak_trix.json"));   // the BW profiles are in (M7d1)
    CHECK(std::filesystem::exists(d / "presets" / "grain.toml") && std::filesystem::exists(d / "presets" / "couplers.toml"));
    CHECK(std::filesystem::exists(d / "SOURCE.txt"));
    return check_result();
}
