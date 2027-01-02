// bw_data (plan 13b task 1, P13b-R1..R3): the two new data folders, their SOURCE.txt SHA-256s, the three-folder profile
// search and its refusal of a name in two folders, and an install without the new folders.
#define _WIN32_WINNT 0x0A00   // BCryptHash (CNG one-shot hash) needs Windows 10 headers
#include "check.hpp"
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
#include <stdexcept>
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

// Every "<64 hex>  <path>" line of a SOURCE.txt: the file at <root>/<path> exists and has that SHA-256. Returns the paths.
static std::set<std::string> check_sha_lines(const fs::path& root) {
    std::set<std::string> paths;
    std::ifstream in(root / "SOURCE.txt");
    CHECK(bool(in));
    std::string line;
    while (std::getline(in, line)) {
        if (line.size() < 67 || line[64] != ' ' || line[65] != ' ') continue;
        const std::string sha = line.substr(0, 64), rel = line.substr(66);
        CHECK(std::all_of(sha.begin(), sha.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }));
        CHECK(fs::exists(root / rel));
        if (fs::exists(root / rel)) CHECK_EQ(sha256_hex(read_file(root / rel)), sha);
        paths.insert(rel);
    }
    return paths;
}

static void touch(const fs::path& p) {
    fs::create_directories(p.parent_path());
    std::ofstream(p) << "{}";
}

int main() {
    const fs::path sf = data_dir(), data = sf.parent_path();

    // layout
    CHECK((stems(data / "fotufilm" / "profiles") == std::set<std::string>{"fujifilm_acros_100_ii", "ilford_delta_3200",
                                                                          "ilford_fp4_plus", "ilford_hp5_plus", "kodak_tmax_100"}));
    CHECK((stems(data / "spektralab" / "profiles") == std::set<std::string>{"ilford_multigrade_iv_rc", "kodak_tri_x_400"}));
    CHECK(fs::exists(data / "fotufilm" / "license" / "FOTUFILM_LICENSE.txt"));
    CHECK(fs::exists(data / "spektralab" / "NOTICE.md"));
    CHECK(fs::exists(data / "fotufilm" / "SOURCE.txt") && fs::exists(data / "spektralab" / "SOURCE.txt"));
    const auto fotu = check_sha_lines(data / "fotufilm");
    CHECK_EQ(fotu.size(), 6u);   // five profiles and the licence
    CHECK(fotu.count("license/FOTUFILM_LICENSE.txt") == 1);
    // Task 3 relists paper_grades.json as modified, without a SHA-256 (an unchanged one still has its line and must match).
    check_sha_lines(data / "spektralab");
    CHECK(fs::exists(data / "spektralab" / "paper_grades.json"));

    // listed
    const auto all = list_all_profiles(sf);
    CHECK_EQ(all.size(), 95u);
    std::map<std::string, int> by_source;
    std::set<std::string> seen;
    for (size_t i = 0; i < all.size(); ++i) {
        CHECK(seen.insert(all[i].stock).second);
        if (i) CHECK(all[i - 1].stock < all[i].stock);
        ++by_source[all[i].source];
        try {
            load_profile(all[i].dir, all[i].stock);
        } catch (const std::exception& e) {
            CHECK(!"every listed profile loads");
            std::fprintf(stderr, "  %s: %s\n", all[i].stock.c_str(), e.what());
        }
    }
    CHECK_EQ(by_source["spektrafilm"], 31);
    CHECK_EQ(by_source["fotufilm"], 5);
    CHECK_EQ(by_source["spektralab"], 2);
    CHECK_EQ(by_source["negs"], 54);   // plan 15d
    CHECK_EQ(by_source["otaru"], 3);   // tools/films
    CHECK_EQ(by_source.size(), 5u);
    CHECK_EQ(profile_dirs(sf).size(), 5u);

    // duplicate
    const fs::path tmp = fs::temp_directory_path() / "otaru_test_bw_data";
    fs::remove_all(tmp);
    touch(tmp / "data" / "spektrafilm" / "profiles" / "x.json");
    touch(tmp / "data" / "fotufilm" / "profiles" / "x.json");
    {
        bool threw = false;
        try {
            list_all_profiles(tmp / "data" / "spektrafilm");
        } catch (const std::runtime_error& e) {
            const std::string m = e.what();
            threw = m.find("'x'") != std::string::npos && m.find("spektrafilm/profiles") != std::string::npos &&
                    m.find("fotufilm/profiles") != std::string::npos;
        }
        CHECK(threw);
    }

    // missing_dirs
    fs::remove_all(tmp);
    touch(tmp / "data" / "spektrafilm" / "profiles" / "a.json");
    CHECK_EQ(profile_dirs(tmp / "data" / "spektrafilm").size(), 1u);
    const auto one = list_all_profiles(tmp / "data" / "spektrafilm");
    CHECK(one.size() == 1 && one[0].stock == "a" && one[0].source == "spektrafilm");
    fs::remove_all(tmp);
    return check_result();
}
