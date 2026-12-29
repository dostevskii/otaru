// test_np_interp (plan 11 task 6b, P11-R23): otaru::np_interp against the oracle's numpy np.interp, bit for bit, on
// axes that do not increase (tools/oracle/dump_interp.py: the DIR inversion axes of six films at amounts 1..3 and
// seeded random axes). A NaN must be a NaN; every other result the same bits, the sign of zero included.
#include "check.hpp"
#include "engine/precompute/develop.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

std::vector<double> numbers(const nlohmann::json& hexes) {   // float.hex strings, "nan" and "inf" included
    std::vector<double> v;
    for (const auto& h : hexes) v.push_back(std::strtod(h.get<std::string>().c_str(), nullptr));
    return v;
}

bool same_bits(double a, double b) {
    if (std::isnan(a) || std::isnan(b)) return std::isnan(a) && std::isnan(b);
    uint64_t x, y;
    std::memcpy(&x, &a, 8);
    std::memcpy(&y, &b, 8);
    return x == y;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: test_np_interp <dir with np_interp.json>\n";
        return 2;
    }
    std::ifstream in(std::filesystem::path(argv[1]) / "np_interp.json");
    CHECK(in.good());
    if (!in.good()) return check_result();
    const nlohmann::json samples = nlohmann::json::parse(in);
    size_t values = 0, folded = 0, bad_samples = 0, negated = 0;
    std::vector<double> before;   // the previous sample's numpy result
    for (const auto& s : samples) {
        const std::vector<double> x = numbers(s.at("x")), xp = numbers(s.at("xp")), fp = numbers(s.at("fp")),
                                  want = numbers(s.at("y"));
        const std::vector<double> got = otaru::np_interp(x, xp, fp);
        CHECK_EQ(got.size(), want.size());
        size_t bad = 0;
        for (size_t i = 0; i < want.size() && i < got.size(); ++i)
            if (!same_bits(got[i], want[i])) {
                if (++bad <= 3)
                    std::cout << s.at("name").get<std::string>() << ": x[" << i << "] " << s.at("x")[i]
                              << " ours " << got[i] << " numpy " << want[i] << '\n';
            }
        for (size_t i = 1; i < xp.size(); ++i)
            if (xp[i] < xp[i - 1]) {
                ++folded;
                break;
            }
        values += want.size();
        if (bad) ++bad_samples;
        CHECK_EQ(bad, size_t{0});
        // Task 6b review (minor 6): a "-dcn" sample follows its dcn sample (same x and xp): y(dcn) == -y(-dcn), the
        // sign of zero aside (OTARU's one path for couplers.py:137's positive film)
        if (s.at("name").get<std::string>().ends_with(" -dcn")) {
            ++negated;
            CHECK_EQ(before.size(), want.size());
            for (size_t i = 0; i < want.size() && i < before.size(); ++i)
                CHECK(before[i] == -want[i] || (std::isnan(before[i]) && std::isnan(want[i])));
        }
        before = want;
    }
    std::cout << negated << " positive-film samples: y(dcn) == -y(-dcn)\n";
    CHECK(negated > 0);
    std::cout << samples.size() << " samples, " << values << " values, " << folded << " axes not increasing, "
              << bad_samples << " samples differ\n";
    CHECK(samples.size() > 100 && folded > 50);
    return check_result();
}
