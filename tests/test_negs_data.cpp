// negs_data (plan 15d task 1, P15d-R1..R6): data/negs (54 profiles of negs 91bf26d, the neutral-filter DB, the grain and coupler
// TOMLs, licences) and its SOURCE.txt SHA-256s, the fourth profile folder, every profile loads, every illuminant it names is baked,
// and an install without data/negs.
#define _WIN32_WINNT 0x0A00   // BCryptHash (CNG one-shot hash) needs Windows 10 headers
#include "check.hpp"
#include "engine/baked.hpp"
#include "engine/paths.hpp"
#include "engine/profile.hpp"

#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#else
#include <CommonCrypto/CommonDigest.h>
#endif

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <vector>

using namespace otaru;
namespace fs = std::filesystem;

static std::string sha256_hex(const std::vector<uint8_t>& data) {
    uint8_t digest[32] = {};
#ifdef _WIN32
    CHECK(BCRYPT_SUCCESS(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, PUCHAR(data.data()), ULONG(data.size()), digest, 32)));
#else
    CC_SHA256(data.data(), CC_LONG(data.size()), digest);
#endif
    static const char* hex = "0123456789abcdef";
    std::string s;
    for (uint8_t b : digest) s += hex[b >> 4], s += hex[b & 15];
    return s;
}

static std::vector<uint8_t> read_file(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

static std::set<std::string> stems(const fs::path& dir) {
    std::set<std::string> s;
    for (auto& n : list_profiles(dir)) s.insert(n);
    return s;
}

// Every "<64 hex>  <path>" line of SOURCE.txt: the file at <root>/<path> exists and has that SHA-256. Returns path -> sha.
static std::map<std::string, std::string> check_sha_lines(const fs::path& root) {
    std::map<std::string, std::string> paths;
    std::ifstream in(root / "SOURCE.txt");
    CHECK(bool(in));
    std::string line;
    while (std::getline(in, line)) {
        if (line.size() < 67 || line[64] != ' ' || line[65] != ' ') continue;
        const std::string sha = line.substr(0, 64), rel = line.substr(66);
        CHECK(std::all_of(sha.begin(), sha.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }));
        CHECK(fs::exists(root / rel));
        if (fs::exists(root / rel)) CHECK_EQ(sha256_hex(read_file(root / rel)), sha);
        paths[rel] = sha;
    }
    return paths;
}

static void touch(const fs::path& p) {
    fs::create_directories(p.parent_path());
    std::ofstream(p) << "{}";
}

int main() {
    const fs::path sf = data_dir(), data = sf.parent_path(), negs = data / "negs";

    // layout (P15d-R4, R9 table)
    const std::set<std::string> want = {
        "agfa_portrait_xps_160", "cinestill_400d", "cinestill_800t", "fujifilm_pro_160c", "fujifilm_pro_160ns", "fujifilm_pro_160s",
        "fujifilm_pro_800z", "fujifilm_reala_100", "fujifilm_reala_ace", "fujifilm_superia_1600", "fujifilm_superia_200",
        "fujifilm_true_definition_400", "harman_phoenix_200", "kodak_aerocolor_2460", "kodak_kodacolor_100", "kodak_portra_400nc",
        "kodak_portra_400vc", "konica_professional_160", "lomography_color_100", "lomography_lomochrome_metropolis",
        "lomography_lomochrome_turquoise",
        "fujifilm_eterna_250", "fujifilm_eterna_250d", "fujifilm_eterna_400", "fujifilm_eterna_500", "fujifilm_eterna_vivid_160",
        "fujifilm_eterna_vivid_250d", "fujifilm_eterna_vivid_500", "fujifilm_f64d", "fujifilm_reala_500d", "kodak_exr_100t",
        "agfa_agfachrome_50", "agfa_agfachrome_100", "agfa_agfachrome_200", "fotufilm_infrared_color", "fujifilm_64t_type_ii",
        "fujifilm_astia_100f", "fujifilm_provia_400f", "fujifilm_provia_400x", "fujifilm_sensia_100", "fujifilm_sensia_200",
        "fujifilm_sensia_400", "fujifilm_velvia_100f", "fujifilm_velvia_50", "kodak_aerochrome_1443", "kodak_kodachrome_200",
        "kodak_kodachrome_25",
        "kodak_trix400_d76_8min",
        "agfa_print_cp30", "fujifilm_eterna_cp_3513di", "fujifilm_eterna_cp_3514di", "fujifilm_eterna_cp_3521xd",
        "fujifilm_eterna_cp_3523xd",
        "ilford_mgrc_deluxe_grade2"};
    const auto got = stems(negs / "profiles");
    CHECK_EQ(want.size(), 54u);
    CHECK(got == want);
    for (const fs::path& other : {sf / "profiles", data / "fotufilm" / "profiles", data / "spektralab" / "profiles"})
        for (const auto& s : stems(other)) CHECK(got.count(s) == 0);
    const auto shas = check_sha_lines(negs);
    CHECK_EQ(shas.size(), 60u);   // 54 profiles, the filter DB, two TOMLs, three licence / changelog files
    for (const auto& s : want) CHECK(shas.count("profiles/" + s + ".json") == 1);
    for (const char* rel : {"filters/neutral_print_filters.json", "presets/grain.toml", "presets/couplers.toml",
                            "license/FOTUFILM_LICENSE.txt", "license/SPEKTRAFILM_LICENSE.txt", "license/CHANGELOG.txt"})
        CHECK(shas.count(rel) == 1);
    const std::map<std::string, std::string> known = {
        {"filters/neutral_print_filters.json", "d681f7e78926cd1c5dc4a0cbb15826e623eaceac2fd31045d20882bc314c3dcc"},
        {"presets/grain.toml", "ee367af012408b648128b9c34ee661d9da2e84d5061f7eeb73fe25fdf7c5c136"},
        {"presets/couplers.toml", "43c6b9ca12e7cbd9f49bb33ecbaf0ed6c4ebf80327387c2deaebb1d25d40cc54"},
        {"license/CHANGELOG.txt", "757da726969c57860c07d5b681ac6baeb52a90b5e92295072ad4c26ab027903a"},
        {"license/FOTUFILM_LICENSE.txt", "cd6ebe8e48447315f672be4f49ab5e67430c26550816dbaba77a68388acc8b0e"}};
    for (const auto& [rel, sha] : known) CHECK(shas.count(rel) == 1 && shas.at(rel) == sha);

    // data/otaru (tools/films): three profiles and their filters
    CHECK_EQ(check_sha_lines(data / "otaru").size(), 4u);

    // all_load (P15d-R5): 95 profiles in five folders, every one loads
    const auto all = list_all_profiles(sf);
    CHECK_EQ(all.size(), 95u);
    CHECK_EQ(profile_dirs(sf).size(), 5u);
    std::map<std::string, int> by_source, negs_stage;
    std::set<std::string> ref_ill, view_ill;
    for (const auto& l : all) {
        ++by_source[l.source];
        try {
            const Profile p = load_profile(l.dir, l.stock);
            ref_ill.insert(p.info.reference_illuminant);
            view_ill.insert(p.info.viewing_illuminant);
            if (l.source == "negs") ++negs_stage[p.info.stage];
        } catch (const std::exception& e) {
            CHECK(!"every listed profile loads");
            std::fprintf(stderr, "  %s: %s\n", l.stock.c_str(), e.what());
        }
    }
    CHECK_EQ(by_source["spektrafilm"], 31);
    CHECK_EQ(by_source["fotufilm"], 5);
    CHECK_EQ(by_source["spektralab"], 2);
    CHECK_EQ(by_source["negs"], 54);
    CHECK_EQ(by_source["otaru"], 3);
    CHECK_EQ(by_source.size(), 5u);
    CHECK_EQ(negs_stage["filming"], 48);
    CHECK_EQ(negs_stage["printing"], 6);

    // illuminants_baked (P15d-R6): every illuminant a profile names, and the enlarger default
    const Baked b = load_baked(data);
    ref_ill.insert("TH-KG3");
    for (const auto& s : ref_ill) CHECK(b.illuminants.count(s) == 1);
    for (const auto& s : view_ill) CHECK(b.illuminants.count(s) == 1);
    CHECK(b.illuminants.count("BB3100") == 1 && b.illuminants.count("BB3200") == 1);

    // missing_negs (Review 3): an install without data/negs has three folders
    const fs::path tmp = fs::temp_directory_path() / "otaru_test_negs_data";
    fs::remove_all(tmp);
    touch(tmp / "data" / "spektrafilm" / "profiles" / "a.json");
    touch(tmp / "data" / "fotufilm" / "profiles" / "b.json");
    touch(tmp / "data" / "spektralab" / "profiles" / "c.json");
    CHECK_EQ(profile_dirs(tmp / "data" / "spektrafilm").size(), 3u);
    const auto three = list_all_profiles(tmp / "data" / "spektrafilm");
    CHECK_EQ(three.size(), 3u);
    for (const auto& l : three) CHECK(l.source != "negs");
    fs::remove_all(tmp);
    return check_result();
}
