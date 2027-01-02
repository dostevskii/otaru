#include "engine/baked.hpp"

#include "engine/npy.hpp"
#include "engine/paths.hpp"

#include <nlohmann/json.hpp>

#include <cctype>
#include <fstream>
#include <stdexcept>

namespace otaru {

namespace {

// colour name -> file slug: lower case, every non-alphanumeric character becomes '_'.
std::string slug(const std::string& name) {
    std::string s;
    for (unsigned char c : name) s += std::isalnum(c) ? static_cast<char>(std::tolower(c)) : '_';
    return s;
}

ColourSpace load_space(const std::filesystem::path& dir, const std::string& name) {
    auto f = [&](const char* part) { return read_npy(dir / ("cs_" + slug(name) + "_" + part + ".npy")); };
    NdArray wp = f("whitepoint");
    if (wp.size() != 2) throw std::runtime_error("whitepoint of " + name + " must have 2 values");
    return {{wp.data[0], wp.data[1]}, mat3_from(f("rgb_to_xyz")), mat3_from(f("xyz_to_rgb"))};
}

}  // namespace

std::filesystem::path data_root() { return resource_dir() / "data"; }

Baked load_baked(const std::filesystem::path& root) {
    const auto dir = root / "baked";
    Baked b;
    b.wavelengths = read_npy(dir / "wavelengths.npy");
    b.cmfs = read_npy(dir / "cmfs_cie1931_2deg.npy");
    for (const char* label : {"D50", "D55", "D65", "T", "K75P", "TH-KG3", "BB3100", "BB3200"})
        b.illuminants[label] = read_npy(dir / (std::string("illuminant_") + label + ".npy"));
    b.dichroic = read_npy(dir / "dichroic_custom.npy");
    b.locus_hull_xy = read_npy(dir / "locus_hull_xy.npy");
    b.irradiance_xy_tc =
        read_npy(root / "spektrafilm" / "luts" / "spectral_upsampling" / "hanatos2025_irradiance_xy_tc.npy");
    b.prophoto = load_space(dir, "ProPhoto RGB");
    b.aces = load_space(dir, "ACES2065-1");
    b.cat02 = mat3_from(read_npy(dir / "cat02.npy"));
    b.cat16 = mat3_from(read_npy(dir / "cat16.npy"));
    b.aces_to_prophoto = mat3_from(read_npy(dir / "m_aces2065_1_to_prophoto_rgb.npy"));

    std::ifstream in(dir / "outputs.json", std::ios::binary);
    if (!in) {
        throw std::runtime_error("cannot open outputs.json in " + utf8_of(dir.native()));
    }
    for (const auto& name : nlohmann::json::parse(in).get<std::vector<std::string>>()) {
        const std::string s = slug(name);
        OutputSpaceTables t;
        t.space = load_space(dir, name);
        t.out_to_out = mat3_from(read_npy(dir / ("m_" + s + "_to_" + s + ".npy")));
        const auto cmax = [&](const std::string& kind) {
            const std::string p = "cmax_" + kind + "_" + s + "_";
            return CmaxTable{read_npy(dir / (p + "l.npy")), read_npy(dir / (p + "h.npy")), read_npy(dir / (p + "table.npy"))};
        };
        t.cmax_oklch = cmax("oklch");
        t.cmax_cam16 = cmax("cam16ucs");
        b.outputs.emplace(name, std::move(t));
    }
    return b;
}

}  // namespace otaru
