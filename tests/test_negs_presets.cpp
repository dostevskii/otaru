// negs_presets (plan 15d task 2, P15d-R7, R8, R13; CPU): the grain and DIR coupler rows of the new negs films against
// data/negs/presets/*.toml, the class defaults for a new film without a coupler row (R6), the neutral print filters (spektrafilm's
// file first, negs' file for the pairs it lacks, (0, 50, 50) for the rest), and every new stock through digest and the
// precompute stages (finite tables, no exception).
#include "check.hpp"
#include "engine/baked.hpp"
#include "engine/paths.hpp"
#include "engine/precompute/develop.hpp"
#include "engine/precompute/filming.hpp"
#include "engine/precompute/printing.hpp"
#include "engine/precompute/scanning.hpp"
#include "engine/profile.hpp"
#include "engine/settings.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

using namespace otaru;
namespace fs = std::filesystem;

namespace {

using Sections = std::map<std::string, std::map<std::string, std::vector<double>>>;

// "[name]" (a "# comment" after it is fine) and "key = [n, ...]" lines only; a dotted name ("[defaults.color]") and every other
// line are skipped.
Sections read_toml_sections(const fs::path& path) {
    Sections out;
    std::ifstream in(path);
    CHECK(bool(in));
    std::string line, cur;
    bool skip = true;
    while (std::getline(in, line)) {
        if (!line.empty() && line[0] == '[') {
            const size_t end = line.find(']');
            cur = line.substr(1, end - 1);
            skip = cur.find('.') != std::string::npos;
            if (!skip) out[cur];
            continue;
        }
        const size_t eq = line.find('='), open = line.find('['), close = line.find(']');
        if (skip || eq == std::string::npos || open == std::string::npos || close == std::string::npos || open < eq) continue;
        std::string key = line.substr(0, eq);
        key.erase(std::remove(key.begin(), key.end(), ' '), key.end());
        std::istringstream nums(line.substr(open + 1, close - open - 1));
        std::vector<double> v;
        for (std::string t; std::getline(nums, t, ',');) v.push_back(std::strtod(t.c_str(), nullptr));
        out[cur][key] = v;
    }
    return out;
}

Vec3 lanes(const std::vector<double>& v) {   // one value in the three lanes, or three
    CHECK(v.size() == 1 || v.size() == 3);
    return v.size() == 1 ? Vec3{v[0], v[0], v[0]} : Vec3{v[0], v[1], v[2]};
}

bool same3(const Vec3& a, const Vec3& b, double tol) {
    return std::abs(a[0] - b[0]) <= tol && std::abs(a[1] - b[1]) <= tol && std::abs(a[2] - b[2]) <= tol;
}
bool same2(const Vec2& a, const Vec2& b, double tol) { return std::abs(a[0] - b[0]) <= tol && std::abs(a[1] - b[1]) <= tol; }

bool finite_all(const NdArray& a) {
    return std::all_of(a.data.begin(), a.data.end(), [](double v) { return std::isfinite(v); });
}

struct Stock {
    std::string name;
    Profile profile;
};

RenderSettings pair(const std::string& film, const std::string& print) {
    RenderSettings s;
    s.film = film;
    s.print = print;
    return s;
}

}  // namespace

int main() {
    const fs::path sf = data_dir(), negs = sf.parent_path() / "negs";
    const Sections grain = read_toml_sections(negs / "presets" / "grain.toml");
    const Sections coup = read_toml_sections(negs / "presets" / "couplers.toml");

    std::vector<Stock> films, papers;   // the 54 negs profiles by stage
    for (const auto& name : list_profiles(negs / "profiles")) {
        Stock s{name, load_profile(negs / "profiles", name)};
        (s.profile.info.stage == "filming" ? films : papers).push_back(std::move(s));
    }
    CHECK_EQ(films.size(), size_t(48));
    CHECK_EQ(papers.size(), size_t(6));

    // negs_presets (Review 2): grain rows. The class defaults of data/spektrafilm/presets/grain.toml fill the keys a row leaves out.
    {
        struct Cls { Vec3 rms, uni, dmin, sub; };
        const Cls colour{{7, 7, 12}, {0.97, 0.97, 0.97}, {0.03, 0.03, 0.03}, {1.0, 0.4, 0.25}};
        const Cls bw_neg{{14, 14, 14}, {0.6, 0.6, 0.6}, {0.01, 0.01, 0.01}, {1.0, 0.4, 0.25}};
        int rows = 0;
        for (const Stock& f : films) {
            const auto it = grain.find(f.name);
            CHECK(it != grain.end());
            if (it == grain.end()) continue;
            ++rows;
            const auto& k = it->second;
            const bool bw = f.profile.info.channel_model == "bw";
            const Cls& c = bw ? bw_neg : colour;
            const Vec3 rms = k.count("rms_granularity") ? lanes(k.at("rms_granularity")) : c.rms;
            const Vec3 uni = k.count("uniformity") ? lanes(k.at("uniformity")) : c.uni;
            const Vec3 dmin = k.count("density_min") ? lanes(k.at("density_min")) : c.dmin;
            const Vec3 sub = k.count("particle_scale_sublayers") ? lanes(k.at("particle_scale_sublayers")) : c.sub;
            const std::string print = bw ? "kodak_2302" : "kodak_portra_endura";   // digest reads the film's grain only
            const Digested d = digest(pair(f.name, print), sf);
            const StochasticDigest& g = d.stochastic;
            const auto first = [&](Vec3 v) { return bw ? Vec3{v[0], v[0], v[0]} : v; };   // a BW film: the first value in each lane
            const bool ok = same3(g.rms_granularity, first(rms), 1e-12) && same3(g.uniformity, first(uni), 1e-12) &&
                            same3(g.density_min, first(dmin), 1e-12) && same3(g.particle_scale_sublayers, sub, 1e-12);
            if (!ok) std::fprintf(stderr, "grain row differs from grain.toml: %s\n", f.name.c_str());
            CHECK(ok);
        }
        CHECK_EQ(rows, 48);
    }

    // negs_presets: coupler rows. The 14 negs stocks of couplers.toml are the row's four sets.
    {
        int rows = 0;
        std::set<std::string> negs_names;
        for (const auto& f : films) negs_names.insert(f.name);
        for (const auto& [name, k] : coup) {
            if (!negs_names.count(name)) continue;
            ++rows;
            const Profile p = load_profile(negs / "profiles", name);
            const DirGammas g = dir_gamma_preset(p.info);
            const auto v2 = [&](const char* key) { return Vec2{k.at(key)[0], k.at(key)[1]}; };
            const bool ok = same3(g.samelayer, lanes(k.at("gamma_samelayer_rgb")), 1e-12) &&
                            same2(g.r_to_gb, v2("gamma_interlayer_r_to_gb"), 1e-12) &&
                            same2(g.g_to_rb, v2("gamma_interlayer_g_to_rb"), 1e-12) &&
                            same2(g.b_to_rg, v2("gamma_interlayer_b_to_rg"), 1e-12);
            if (!ok) std::fprintf(stderr, "coupler row differs from couplers.toml: %s\n", name.c_str());
            CHECK(ok);
        }
        CHECK_EQ(rows, 14);
    }

    // negs_presets (Review 2, R6): a new film without a row takes its class default. BB3200 reads as daylight cine (the
    // illuminant starts with 'B'), a T one as tungsten; a still negative is the negative default.
    {
        const auto same = [&](const char* a, const char* b) {
            const DirGammas x = dir_gamma_preset(a, sf), y = dir_gamma_preset(b, sf);
            return same3(x.samelayer, y.samelayer, 1e-12) && same2(x.r_to_gb, y.r_to_gb, 1e-12) &&
                   same2(x.g_to_rb, y.g_to_rb, 1e-12) && same2(x.b_to_rg, y.b_to_rg, 1e-12);
        };
        CHECK(same("fujifilm_eterna_500", "kodak_vision3_250d"));
        CHECK(same("fujifilm_eterna_250", "kodak_vision3_500t"));
        CHECK(same("cinestill_800t", "kodak_portra_400"));
    }

    // negs_filters (Review 3, R7)
    {
        const auto filt = [&](const char* film, const char* print) {
            const Digested d = digest(pair(film, print), sf);
            return Vec3{d.c_filter_neutral, d.m_filter_neutral, d.y_filter_neutral};
        };
        const auto read = [](const fs::path& p) {
            std::ifstream in(p, std::ios::binary);
            return nlohmann::json::parse(in);
        };
        const nlohmann::json up = read(sf / "filters" / "neutral_print_filters.json");
        const nlohmann::json ng = read(negs / "filters" / "neutral_print_filters.json");
        // the pairs of spektrafilm's file keep their values (198 of them)
        int pairs = 0;
        for (const auto& [print, ills] : up.items())
            for (const auto& [ill, filmsj] : ills.items()) {
                if (ill != "TH-KG3") continue;
                for (const auto& [film, v] : filmsj.items()) {
                    ++pairs;
                    const Vec3 got = filt(film.c_str(), print.c_str());
                    const bool ok = got[0] == v.at(0).get<double>() && got[1] == v.at(1).get<double>() && got[2] == v.at(2).get<double>();
                    if (!ok) std::fprintf(stderr, "neutral filter changed: %s on %s\n", film.c_str(), print.c_str());
                    CHECK(ok);
                }
            }
        CHECK_EQ(pairs, 198);
        // a pair only negs has: the negs value
        for (const auto& [film, print] : {std::pair<const char*, const char*>{"cinestill_800t", "kodak_portra_endura"},
                                          {"kodak_vision3_250d", "fujifilm_eterna_cp_3513di"}}) {
            CHECK(up.value(print, nlohmann::json::object()).value("TH-KG3", nlohmann::json::object()).count(film) == 0);
            const auto& v = ng.at(print).at("TH-KG3").at(film);
            const Vec3 got = filt(film, print);
            CHECK(got[0] == v.at(0).get<double>() && got[1] == v.at(1).get<double>() && got[2] == v.at(2).get<double>());
        }
        // a pair in neither file
        const Vec3 none = filt("ilford_hp5_plus", "ilford_mgrc_deluxe_grade2");
        CHECK(none[0] == 0 && none[1] == 50 && none[2] == 50);

        // a data tree with spektrafilm's folder and one negs profile but no negs filters folder: digest does not throw
        const fs::path tmp = fs::temp_directory_path() / "otaru_negs_presets_tree";
        fs::remove_all(tmp);
        fs::create_directories(tmp);
        fs::copy(sf, tmp / "spektrafilm", fs::copy_options::recursive);
        fs::create_directories(tmp / "negs" / "profiles");
        fs::copy_file(negs / "profiles" / "cinestill_800t.json", tmp / "negs" / "profiles" / "cinestill_800t.json");
        try {
            const Digested d = digest(pair("cinestill_800t", "kodak_portra_endura"), tmp / "spektrafilm");
            CHECK(d.c_filter_neutral == 0 && d.m_filter_neutral == 50 && d.y_filter_neutral == 50);
        } catch (const std::exception& e) {
            std::fprintf(stderr, "digest without negs/filters threw: %s\n", e.what());
            CHECK(!"digest without negs/filters does not throw");
        }
        std::error_code ec;
        fs::remove_all(tmp, ec);
    }

    // negs_develop: every new film on its recommended print (target_print when it is a listed print, a B&W film on Multigrade IV
    // RC, a slide scanned directly), every new paper under Portra 400: digest and the four precompute stages give finite tables.
    {
        const Baked b = load_baked(data_root());
        std::set<std::string> prints;
        for (const auto& l : list_all_profiles(sf))
            if (load_profile(l.dir, l.stock).info.stage == "printing") prints.insert(l.stock);
        const auto run = [&](const std::string& film, const std::string& print, bool scan) {
            try {
                RenderSettings s = pair(film, print);
                s.scan_film = scan;
                const Digested d = digest(s, sf);
                const DevelopConstants dv = precompute_develop(d);
                const FilmingConstants f = precompute_filming(d, b);
                std::string bad;
                const auto need = [&](bool ok, const char* what) { if (!ok) bad += std::string(" ") + what; };
                need(finite_all(dv.dcn), "dcn");
                need(finite_all(dv.dc0), "dc0");
                need(finite_all(f.tc_lut), "tc_lut");
                need(std::isfinite(dv.dmax[0]) && std::isfinite(dv.dmax[1]) && std::isfinite(dv.dmax[2]), "dmax");
                if (!scan) {
                    const PrintConstants pc = precompute_printing(d, b, f);
                    need(finite_all(pc.i_print), "i_print");
                    need(finite_all(pc.print_weights), "print_weights");
                    need(finite_all(pc.print_curves), "print_curves");
                }
                const ScanConstants sc = precompute_scanning(d, b);
                need(finite_all(sc.weights), "scan weights");
                const bool ok = bad.empty();
                if (!ok) std::fprintf(stderr, "non-finite table: %s on %s\n", film.c_str(), print.c_str());
                CHECK(ok);
            } catch (const std::exception& e) {
                std::fprintf(stderr, "%s on %s threw: %s\n", film.c_str(), print.c_str(), e.what());
                CHECK(!"digest and precompute do not throw");
            }
        };
        for (const Stock& f : films) {
            const ProfileInfo& i = f.profile.info;
            const std::string print = i.channel_model == "bw" ? "ilford_multigrade_iv_rc"
                                      : prints.count(i.target_print) ? i.target_print
                                                                     : "kodak_portra_endura";
            run(f.name, print, i.type == "positive");
        }
        for (const Stock& p : papers) run("kodak_portra_400", p.name, false);
    }
    return check_result();
}
