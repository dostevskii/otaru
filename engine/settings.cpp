#include "engine/settings.hpp"
#include "engine/camera_filter.hpp"
#include "engine/paths.hpp"
#include "engine/settings_json.hpp"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <stdexcept>

namespace otaru {
namespace {

// Parse errors become std::runtime_error("<path>: ...").
nlohmann::json read_json(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in) throw std::runtime_error("cannot open " + utf8_of(p.native()));
    try {
        return nlohmann::json::parse(in);
    } catch (const nlohmann::json::exception& e) {
        throw std::runtime_error(utf8_of(p.native()) + ": " + e.what());
    }
}

// DIR coupler gammas of data/spektrafilm/presets/couplers.toml (P10-R12). Every table there sets all four, so a later
// table replaces the whole set.
using CouplerGammas = DirGammas;
// [defaults.color.positive] = [defaults.bw.positive]
constexpr CouplerGammas kCouplersPositive{{0.2291, 0.1029, 0.2651}, {0.1449, 0.1560}, {0.0496, 0.0874}, {0.0571, 0.2462}};
// [defaults.color.negative] = [defaults.bw.negative]
constexpr CouplerGammas kCouplersNegative{{0.5159, 0.5934, 0.2829}, {0.4032, 0.2488}, {0.2227, 0.4340}, {0.1829, 0.1799}};
// [defaults.color.negative.cine.daylight], [defaults.color.negative.cine.tungsten]
constexpr CouplerGammas kCouplersCineDaylight{{0.5456, 0.5434, 0.3766}, {0.4263, 0.2781}, {0.2051, 0.5015}, {0.2950, 0.2449}};
constexpr CouplerGammas kCouplersCineTungsten{{0.4601, 0.4433, 0.4414}, {0.4313, 0.3157}, {0.3145, 0.3890}, {0.2423, 0.2506}};
// The stock tables.
constexpr std::pair<const char*, CouplerGammas> kCouplersStock[] = {
    {"fujifilm_velvia_100", {{0.2398, 0.0662, 0.1440}, {0.0707, 0.2367}, {0.0119, 0.0380}, {0.0111, 0.1413}}},
    {"kodak_ektachrome_100", {{0.2291, 0.1029, 0.2651}, {0.1449, 0.1560}, {0.0496, 0.0874}, {0.0571, 0.2462}}},
    {"kodak_kodachrome_64", {{0.2942, 0.0841, 0.2492}, {0.1699, 0.2188}, {0.0625, 0.0692}, {0.1153, 0.2359}}},
    {"fujifilm_provia_100f", {{0.2786, 0.1257, 0.3480}, {0.1448, 0.2003}, {0.0516, 0.1250}, {0.0518, 0.3089}}},
    // P15d-R8: negs (https://github.com/noahhaasis/negs, 91bf26d, GPL-3.0-only) data/presets/couplers.toml, the 14 rows of the
    // new films (class default scaled so the DIR pre-correction does not fold on their steep curves).
    {"agfa_agfachrome_50", {{0.2060, 0.0925, 0.2384}, {0.1303, 0.1403}, {0.0446, 0.0786}, {0.0514, 0.2214}}},  // negs 91bf26d data/presets/couplers.toml:89
    {"agfa_agfachrome_100", {{0.2048, 0.0920, 0.2369}, {0.1295, 0.1394}, {0.0443, 0.0781}, {0.0510, 0.2200}}},  // negs 91bf26d data/presets/couplers.toml:95
    {"agfa_agfachrome_200", {{0.2146, 0.0964, 0.2483}, {0.1357, 0.1461}, {0.0465, 0.0819}, {0.0535, 0.2306}}},  // negs 91bf26d data/presets/couplers.toml:101
    {"fotufilm_infrared_color", {{0.1281, 0.0576, 0.1483}, {0.0810, 0.0873}, {0.0277, 0.0489}, {0.0319, 0.1377}}},  // negs 91bf26d data/presets/couplers.toml:107
    {"fujifilm_astia_100f", {{0.1816, 0.0815, 0.2101}, {0.1148, 0.1236}, {0.0393, 0.0693}, {0.0453, 0.1951}}},  // negs 91bf26d data/presets/couplers.toml:113
    {"fujifilm_superia_200", {{0.4632, 0.5328, 0.2540}, {0.3620, 0.2234}, {0.1999, 0.3896}, {0.1642, 0.1615}}},  // negs 91bf26d data/presets/couplers.toml:119
    {"fujifilm_velvia_50", {{0.1596, 0.0717, 0.1846}, {0.1009, 0.1087}, {0.0345, 0.0609}, {0.0398, 0.1715}}},  // negs 91bf26d data/presets/couplers.toml:125
    {"harman_phoenix_200", {{0.2695, 0.3100, 0.1478}, {0.2107, 0.1300}, {0.1163, 0.2267}, {0.0956, 0.0940}}},  // negs 91bf26d data/presets/couplers.toml:131
    {"kodak_kodachrome_25", {{0.1833, 0.0823, 0.2121}, {0.1159, 0.1248}, {0.0397, 0.0699}, {0.0457, 0.1970}}},  // negs 91bf26d data/presets/couplers.toml:137
    {"kodak_kodachrome_200", {{0.1904, 0.0855, 0.2204}, {0.1205, 0.1297}, {0.0412, 0.0727}, {0.0475, 0.2047}}},  // negs 91bf26d data/presets/couplers.toml:143
    {"kodak_aerochrome_1443", {{0.0965, 0.0433, 0.1116}, {0.0610, 0.0657}, {0.0209, 0.0368}, {0.0240, 0.1037}}},  // negs 91bf26d data/presets/couplers.toml:149
    {"fujifilm_velvia_100f", {{0.1547, 0.0695, 0.1790}, {0.0978, 0.1053}, {0.0335, 0.0590}, {0.0385, 0.1662}}},  // negs 91bf26d data/presets/couplers.toml:158
    {"fujifilm_provia_400x", {{0.1903, 0.0855, 0.2202}, {0.1204, 0.1296}, {0.0412, 0.0726}, {0.0474, 0.2045}}},  // negs 91bf26d data/presets/couplers.toml:164
    {"fujifilm_sensia_100", {{0.2004, 0.0900, 0.2319}, {0.1268, 0.1365}, {0.0434, 0.0765}, {0.0500, 0.2154}}},  // negs 91bf26d data/presets/couplers.toml:170
    // the "couplers" of tools/films/input: the class default scaled by the same rule
    {"fujifilm_superia_100", {{0.4837, 0.5563, 0.2652}, {0.3780, 0.2333}, {0.2088, 0.4069}, {0.1715, 0.1687}}},
    // set by eye for its saturation, 1.22 times the class's: all inhibition between the layers (data/otaru/SOURCE.txt)
    {"kodak_ektachrome_e100vs", {{0, 0, 0}, {0.0834, 0.2383}, {0.1311, 0.1950}, {0.2434, 0.3337}}},
};

// Grain presets of data/spektrafilm/presets/grain.toml (P10-R12): rms_granularity, uniformity, density_min,
// particle_scale_sublayers. A stock row sets only the keys it lists.
struct GrainPreset {
    const char* stock;
    std::optional<Vec3> rms{}, uniformity{}, density_min{}, sublayers{};   // unset: the class default
};
// [defaults.color.negative] = [defaults.color.positive].
constexpr GrainPreset kGrainColor{"", Vec3{7.0, 7.0, 12.0}, Vec3{0.97, 0.97, 0.97}, Vec3{0.03, 0.03, 0.03},
                                  Vec3{1.0, 0.4, 0.25}};
// [defaults.bw.negative], [defaults.bw.positive] (one value each in the file; here in the three lanes, P13-R2).
constexpr GrainPreset kGrainBwNegative{"", Vec3{14.0, 14.0, 14.0}, Vec3{0.6, 0.6, 0.6}, Vec3{0.01, 0.01, 0.01},
                                       Vec3{1.0, 0.4, 0.25}};
constexpr GrainPreset kGrainBwPositive{"", Vec3{44.0, 44.0, 44.0}, Vec3{0.6, 0.6, 0.6}, Vec3{0.003, 0.003, 0.003},
                                       Vec3{1.0, 0.4, 0.25}};
constexpr GrainPreset kGrainStock[] = {
    {"kodak_gold_200", Vec3{5.0, 5.0, 5.0}},
    {"kodak_ultramax_400", Vec3{6.0, 6.0, 6.0}},
    {"kodak_ektar_100", Vec3{4.0, 4.0, 4.0}},
    {"kodak_portra_160", Vec3{3.5, 3.5, 3.5}},
    {"kodak_portra_400", Vec3{4.5, 4.5, 4.5}},
    {"kodak_portra_800", Vec3{6.0, 6.0, 6.0}},
    {"kodak_portra_800_push1", Vec3{7.0, 7.0, 7.0}},
    {"kodak_portra_800_push2", Vec3{9.0, 9.0, 9.0}},
    {"fujifilm_c200", Vec3{4.0, 4.0, 4.0}},
    {"fujifilm_xtra_400", Vec3{4.0, 4.0, 4.0}},
    {"fujifilm_pro_400h", Vec3{4.0, 4.0, 4.0}},
    {"kodak_ektachrome_100", Vec3{8.0, 8.0, 8.0}},
    {"kodak_kodachrome_64", Vec3{10.0, 10.0, 10.0}},
    {"fujifilm_velvia_100", Vec3{8.0, 8.0, 8.0}},
    {"fujifilm_provia_100f", Vec3{8.0, 8.0, 8.0}},
    {"kodak_vision3_50d", Vec3{7.0, 7.0, 12.0}, Vec3{0.97, 0.95, 0.97}},
    {"kodak_vision3_250d", Vec3{10.0, 11.0, 18.0}, Vec3{0.97, 0.94, 0.97}, Vec3{0.10, 0.11, 0.12}},
    {"kodak_vision3_200t", Vec3{7.0, 8.0, 17.0}, std::nullopt, Vec3{0.03, 0.03, 0.12}},
    {"kodak_vision3_500t", Vec3{9.0, 13.0, 30.0}, Vec3{0.93, 0.97, 0.99}, Vec3{0.12, 0.10, 0.35}, Vec3{1.0, 0.3, 0.25}},
    {"kodak_doublex", Vec3{14.0, 14.0, 14.0}},
    {"kodak_trix", Vec3{44.0, 44.0, 44.0}, std::nullopt, Vec3{0.003, 0.003, 0.003}},
    // P13b-R6: negs (https://github.com/noahhaasis/negs, 26c903b, GPL-3.0-only) data/presets/grain.toml:113-138, the
    // datasheet diffuse RMS granularity of the Fotufilm films; Tri-X 400 the RMS 17 of Kodak F-4017, the value negs gives
    // its own [kodak_trix400_d76_8min]. The other keys are [defaults.bw.negative].
    {"ilford_delta_3200", Vec3{19.0, 19.0, 19.0}},
    {"ilford_hp5_plus", Vec3{16.0, 16.0, 16.0}},
    {"ilford_fp4_plus", Vec3{10.0, 10.0, 10.0}},
    {"kodak_tmax_100", Vec3{8.0, 8.0, 8.0}},
    {"fujifilm_acros_100_ii", Vec3{7.0, 7.0, 7.0}},
    {"kodak_tri_x_400", Vec3{17.0, 17.0, 17.0}},
    // P15d-R8: negs 91bf26d data/presets/grain.toml:115-317, the 48 new films (a key a row leaves out is the class default).
    {"kodak_trix400_d76_8min", Vec3{17.0, 17.0, 17.0}},  // negs 91bf26d data/presets/grain.toml:125
    {"fujifilm_superia_200", Vec3{4.0, 4.0, 4.0}},  // negs 91bf26d data/presets/grain.toml:152
    {"fujifilm_reala_100", Vec3{4.0, 4.0, 4.0}},  // negs 91bf26d data/presets/grain.toml:155
    {"fujifilm_pro_160ns", Vec3{3.0, 3.0, 3.0}},  // negs 91bf26d data/presets/grain.toml:158
    {"kodak_aerocolor_2460", Vec3{8.5, 8.5, 8.5}},  // negs 91bf26d data/presets/grain.toml:161
    {"kodak_kodacolor_100", Vec3{5.0, 5.0, 5.0}},  // negs 91bf26d data/presets/grain.toml:164
    {"lomography_color_100", Vec3{3.5, 3.5, 3.5}},  // negs 91bf26d data/presets/grain.toml:167
    {"cinestill_400d", Vec3{4.0, 4.0, 4.0}},  // negs 91bf26d data/presets/grain.toml:170
    {"lomography_lomochrome_metropolis", Vec3{6.0, 6.0, 6.0}},  // negs 91bf26d data/presets/grain.toml:173
    {"lomography_lomochrome_turquoise", Vec3{6.5, 6.5, 6.5}},  // negs 91bf26d data/presets/grain.toml:176
    {"harman_phoenix_200", Vec3{9.5, 9.5, 9.5}},  // negs 91bf26d data/presets/grain.toml:179
    {"cinestill_800t", Vec3{9.0, 13.0, 30.0}, Vec3{0.93, 0.97, 0.99}, std::nullopt, Vec3{1.0, 0.3, 0.25}},  // negs 91bf26d data/presets/grain.toml:182
    {"fujifilm_eterna_500", Vec3{3.5, 5.5, 7.0}},  // negs 91bf26d data/presets/grain.toml:187
    {"fujifilm_eterna_vivid_500", Vec3{3.5, 5.5, 7.0}},  // negs 91bf26d data/presets/grain.toml:190
    {"fujifilm_f64d", Vec3{2.5, 4.0, 5.0}},  // negs 91bf26d data/presets/grain.toml:193
    {"fujifilm_reala_500d", Vec3{4.0, 6.0, 8.0}},  // negs 91bf26d data/presets/grain.toml:196
    {"fujifilm_astia_100f", Vec3{7.0, 7.0, 7.0}},  // negs 91bf26d data/presets/grain.toml:199
    {"fujifilm_velvia_50", Vec3{9.0, 9.0, 9.0}},  // negs 91bf26d data/presets/grain.toml:202
    {"agfa_agfachrome_50", Vec3{10.0, 10.0, 10.0}},  // negs 91bf26d data/presets/grain.toml:205
    {"agfa_agfachrome_100", Vec3{10.0, 10.0, 10.0}},  // negs 91bf26d data/presets/grain.toml:208
    {"agfa_agfachrome_200", Vec3{12.0, 12.0, 12.0}},  // negs 91bf26d data/presets/grain.toml:211
    {"kodak_kodachrome_25", Vec3{9.0, 9.0, 9.0}},  // negs 91bf26d data/presets/grain.toml:214
    {"kodak_kodachrome_200", Vec3{16.0, 16.0, 16.0}},  // negs 91bf26d data/presets/grain.toml:217
    {"kodak_aerochrome_1443", Vec3{23.0, 23.0, 23.0}},  // negs 91bf26d data/presets/grain.toml:220
    {"fotufilm_infrared_color", Vec3{8.5, 8.5, 8.5}},  // negs 91bf26d data/presets/grain.toml:223
    {"fujifilm_eterna_250d", Vec3{3.5, 5.5, 7.0}},  // negs 91bf26d data/presets/grain.toml:232
    {"fujifilm_eterna_vivid_250d", Vec3{3.5, 5.5, 7.0}},  // negs 91bf26d data/presets/grain.toml:235
    {"fujifilm_eterna_250", Vec3{3.5, 5.5, 7.0}},  // negs 91bf26d data/presets/grain.toml:238
    {"fujifilm_eterna_400", Vec3{3.7, 5.8, 7.4}},  // negs 91bf26d data/presets/grain.toml:241
    {"fujifilm_eterna_vivid_160", Vec3{3.5, 5.5, 7.0}},  // negs 91bf26d data/presets/grain.toml:244
    {"fujifilm_pro_160s", Vec3{3.0, 3.0, 3.0}},  // negs 91bf26d data/presets/grain.toml:252
    {"fujifilm_pro_160c", Vec3{3.0, 3.0, 3.0}},  // negs 91bf26d data/presets/grain.toml:254
    {"fujifilm_pro_800z", Vec3{5.0, 5.0, 5.0}},  // negs 91bf26d data/presets/grain.toml:256
    {"fujifilm_superia_1600", Vec3{7.0, 7.0, 7.0}},  // negs 91bf26d data/presets/grain.toml:258
    {"fujifilm_true_definition_400", Vec3{5.0, 5.0, 5.0}},  // negs 91bf26d data/presets/grain.toml:260
    {"fujifilm_velvia_100f", Vec3{8.0, 8.0, 8.0}},  // negs 91bf26d data/presets/grain.toml:269
    {"fujifilm_provia_400f", Vec3{13.0, 13.0, 13.0}},  // negs 91bf26d data/presets/grain.toml:271
    {"fujifilm_provia_400x", Vec3{11.0, 11.0, 11.0}},  // negs 91bf26d data/presets/grain.toml:273
    {"fujifilm_64t_type_ii", Vec3{10.0, 10.0, 10.0}},  // negs 91bf26d data/presets/grain.toml:275
    {"fujifilm_sensia_100", Vec3{8.0, 8.0, 8.0}},  // negs 91bf26d data/presets/grain.toml:277
    {"fujifilm_sensia_200", Vec3{13.0, 13.0, 13.0}},  // negs 91bf26d data/presets/grain.toml:279
    {"fujifilm_sensia_400", Vec3{13.0, 13.0, 13.0}},  // negs 91bf26d data/presets/grain.toml:281
    {"fujifilm_reala_ace", Vec3{4.0, 4.0, 4.0}},  // negs 91bf26d data/presets/grain.toml:287
    {"kodak_portra_400nc", Vec3{4.5, 4.5, 4.5}},  // negs 91bf26d data/presets/grain.toml:295
    {"kodak_portra_400vc", Vec3{4.5, 4.5, 4.5}},  // negs 91bf26d data/presets/grain.toml:297
    {"kodak_exr_100t", Vec3{5.0, 7.9, 10.0}},  // negs 91bf26d data/presets/grain.toml:304
    {"agfa_portrait_xps_160", Vec3{3.5, 3.5, 3.5}},  // negs 91bf26d data/presets/grain.toml:314
    {"konica_professional_160", Vec3{4.0, 4.0, 4.0}},  // negs 91bf26d data/presets/grain.toml:316
    // the films of tools/films, from their data sheets (data/otaru/SOURCE.txt)
    {"fujifilm_superia_100", Vec3{4.0, 4.0, 4.0}},
    {"kodak_ektachrome_e100vs", Vec3{11.0, 11.0, 11.0}},
    // the peaks of the sheet's granularity curves; the other keys are Vision3 500T's
    {"kodak_vision2_500t", Vec3{11.0, 15.0, 36.0}, Vec3{0.93, 0.97, 0.99}, Vec3{0.12, 0.10, 0.35}, Vec3{1.0, 0.3, 0.25}},
};

// The first value in the three lanes: a per-channel preset on a BW film (match_channels, model/diffusion.py:61-73@28bf883).
Vec3 first3(Vec3 v) { return {v[0], v[0], v[0]}; }

// A BW profile at its development time in the colour shape (P13-R2, R3): folded, three lanes, curves from the model.
// More than three sub-layers (Fotufilm's four) are merged to three for the grain (P13b-R5); the curve stays the model's.
Profile bw_at(const Profile& p, std::optional<double> minutes) {
    Profile q = bw_lanes(select_development_time(p, minutes));
    refresh_curves_from_model(q);
    q.data.density_curves_layers = merge_sublayers(q.data.density_curves_layers, 3);
    return q;
}

// digest()'s process-wide caches (settings.hpp: the data files do not change while the process runs), keyed by path.
std::mutex cache_mutex;
std::map<std::filesystem::path, std::vector<ListedProfile>> profile_lists;   // data folder -> list_all_profiles
std::map<std::filesystem::path, Profile> profiles;   // profiles folder / stock -> load_profile + refresh_curves_from_model
std::map<std::filesystem::path, nlohmann::json> json_files;                // file -> read_json

// m[key], loaded on first use; the caller holds cache_mutex. A load that throws leaves no entry.
template <class T, class Load>
const T& cached(std::map<std::filesystem::path, T>& m, const std::filesystem::path& key, Load&& load) {
    auto it = m.find(key);
    if (it == m.end()) it = m.emplace(key, load()).first;
    return it->second;
}

// A bundled profile of the three profile folders of data_dir (list_all_profiles, P13b-R3; only a listed name reaches
// the filesystem: no paths, P2-R6), its curves from the model (runtime/pipeline.py:52-75@28bf883, P10-R13);
// std::runtime_error for an unknown one, or for a name in two folders. A BW profile stays as loaded: digest() folds a
// copy to the development time and refreshes that (bw_at). The caller holds cache_mutex.
const Profile& bundled_profile(const std::filesystem::path& data_dir, const std::string& stock) {
    const auto& all = cached(profile_lists, data_dir, [&] { return list_all_profiles(data_dir); });
    const auto it = std::lower_bound(all.begin(), all.end(), stock,
                                     [](const ListedProfile& p, const std::string& s) { return p.stock < s; });
    if (it == all.end() || it->stock != stock) throw std::runtime_error("unknown profile '" + stock + "'");
    return cached(profiles, it->dir / stock, [&] {
        Profile p = load_profile(it->dir, stock);
        if (!is_bw(p)) refresh_curves_from_model(p);
        return p;
    });
}

// paper's "grades" object in data_dir.parent_path()/"spektralab"/"paper_grades.json" (P13b-R7), or nullptr: no table
// for the paper, or no file (an install without data/spektralab reads as an empty table). The caller holds cache_mutex.
const nlohmann::json* grade_table(const std::filesystem::path& data_dir, std::string_view paper) {
    const auto path = data_dir.parent_path() / "spektralab" / "paper_grades.json";
    const auto& j = cached(json_files, path, [&] {
        return std::filesystem::exists(path) ? read_json(path) : nlohmann::json::object();
    });
    const auto p = j.find(std::string(paper));
    return p == j.end() ? nullptr : &p->at("grades");
}

// Sets the MistSettings member named by `suffix` (active, family, strength, spatial_scale, halo_warmth); false if unknown.
bool mist_key(MistSettings& m, const std::string& suffix, const nlohmann::json& v) {
    if (suffix == "active") v.get_to(m.active);
    else if (suffix == "family") v.get_to(m.family);
    else if (suffix == "strength") v.get_to(m.strength);
    else if (suffix == "spatial_scale") v.get_to(m.spatial_scale);
    else if (suffix == "halo_warmth") v.get_to(m.halo_warmth);
    else return false;
    return true;
}

}  // namespace

// A CurveSet as P11-R5's JSON: {"rgb": C, "luma": C, "red": C, "green": C, "blue": C}, C = {"points": [[x, y], ...],
// "highlights", "lights", "darks", "shadows", "splits": [s1, s2, s3]}.
nlohmann::json curve_set_json(const CurveSet& s) {
    nlohmann::json j = nlohmann::json::object();
    for (const CurveChannel ch : kCurveChannels) {
        const ChannelCurve& c = s[ch];
        const ParametricCurve& p = c.parametric;
        nlohmann::json points = nlohmann::json::array();
        for (const auto& [x, y] : c.points) points.push_back({x, y});
        j[std::string(curve_channel_name(ch))] = {
            {"points", std::move(points)}, {"highlights", p.highlights}, {"lights", p.lights}, {"darks", p.darks},
            {"shadows", p.shadows}, {"splits", {p.shadow_split, p.midtone_split, p.highlight_split}}};
    }
    return j;
}

void exact_keys(const nlohmann::json& o, const std::vector<std::string_view>& keys, const std::string& at) {
    if (!o.is_object()) throw std::runtime_error(at + ": not an object");
    for (const auto k : keys)
        if (!o.contains(std::string(k))) throw std::runtime_error(at + ": no \"" + std::string(k) + "\"");
    for (const auto& [k, v] : o.items())
        if (std::find(keys.begin(), keys.end(), k) == keys.end()) throw std::runtime_error(at + ": unknown key \"" + k + "\"");
}

double number_at(const nlohmann::json& o, std::string_view key, const std::string& at) {
    const nlohmann::json& v = o.at(std::string(key));
    if (!v.is_number()) throw std::runtime_error(at + "." + std::string(key) + ": not a number");
    return v.get<double>();
}

// curve_set_json's shape, every key required (P11-R5), then check_curves; errors name "<where>: <key>.<channel>".
// A value of the wrong type throws nlohmann's type_error (render_settings_from names the key).
CurveSet curve_set_from(const nlohmann::json& j, const std::string& where, const std::string& key) {
    CurveSet s;
    const std::string at = where + ": " + key;
    exact_keys(j, {"rgb", "luma", "red", "green", "blue"}, at);
    for (const CurveChannel ch : kCurveChannels) {
        const std::string cat = at + "." + std::string(curve_channel_name(ch));
        const nlohmann::json& o = j.at(std::string(curve_channel_name(ch)));
        exact_keys(o, {"points", "highlights", "lights", "darks", "shadows", "splits"}, cat);
        ChannelCurve& c = s[ch];
        const nlohmann::json& points = o.at("points");
        if (!points.is_array()) throw std::runtime_error(cat + ": \"points\" is not a list");
        c.points.clear();
        for (const auto& pt : points) {
            if (!pt.is_array() || pt.size() != 2) throw std::runtime_error(cat + ": a point is not [x, y]");
            c.points.push_back({pt[0].get<double>(), pt[1].get<double>()});
        }
        const nlohmann::json& splits = o.at("splits");
        if (!splits.is_array() || splits.size() != 3) throw std::runtime_error(cat + ": \"splits\" is not three numbers");
        c.parametric = {o.at("highlights").get<double>(), o.at("lights").get<double>(), o.at("darks").get<double>(),
                        o.at("shadows").get<double>(),    splits[0].get<double>(),      splits[1].get<double>(),
                        splits[2].get<double>()};
    }
    try {
        check_curves(s, key);
    } catch (const std::invalid_argument& e) {
        throw std::runtime_error(where + ": " + e.what());
    }
    return s;
}

nlohmann::json render_settings_json(const RenderSettings& s) {
    nlohmann::json j = {
        {"film", s.film},
        {"print", s.print},
        {"scan_film", s.scan_film},
        {"invert", s.invert},
        {"auto_exposure", s.auto_exposure},
        {"ae_ev", s.ae_ev},
        {"exposure_ev", s.exposure_ev},
        {"film_exposure_ev", s.film_exposure_ev},
        {"camera_filter", s.camera_filter},
        {"paper_grade", s.paper_grade},
        {"dir_couplers_active", s.dir_couplers_active},
        {"dir_couplers_amount", s.dir_couplers_amount},
        {"dir_inhibition_samelayer", s.dir_inhibition_samelayer},
        {"dir_inhibition_interlayer", s.dir_inhibition_interlayer},
        {"dir_langmuir_donor_k_r", s.dir_langmuir_donor_k_r},
        {"dir_langmuir_donor_k_g", s.dir_langmuir_donor_k_g},
        {"dir_langmuir_donor_k_b", s.dir_langmuir_donor_k_b},
        {"dir_langmuir_receiver_k_r", s.dir_langmuir_receiver_k_r},
        {"dir_langmuir_receiver_k_g", s.dir_langmuir_receiver_k_g},
        {"dir_langmuir_receiver_k_b", s.dir_langmuir_receiver_k_b},
        {"dir_diffusion_size_um", s.dir_diffusion_size_um},
        {"dir_diffusion_tail_um", s.dir_diffusion_tail_um},
        {"dir_diffusion_tail_weight", s.dir_diffusion_tail_weight},
        {"print_exposure", s.print_exposure},
        {"y_filter_shift", s.y_filter_shift},
        {"m_filter_shift", s.m_filter_shift},
        {"output_space", s.output_space},
        {"spatial_effects", s.spatial_effects},
        {"film_format_mm", s.film_format_mm},
        {"halation_active", s.halation_active},
        {"halation_amount", s.halation_amount},
        {"halation_spatial_scale", s.halation_spatial_scale},
        {"boost_ev", s.boost_ev},
        {"boost_range", s.boost_range},
        {"protect_ev", s.protect_ev},
        {"lens_blur_um", s.lens_blur_um},
        {"scanner_lens_blur", s.scanner_lens_blur},
        {"unsharp_sigma", s.unsharp_sigma},
        {"unsharp_amount", s.unsharp_amount},
        {"stochastic_effects", s.stochastic_effects},
        {"grain_seed", s.grain_seed},
        {"grain_active", s.grain_active},
        {"grain_rms_scale", s.grain_rms_scale},
        {"grain_uniformity_offset", s.grain_uniformity_offset},
        {"grain_blur", s.grain_blur},
        {"grain_blur_dye_clouds_um", s.grain_blur_dye_clouds_um},
        {"glare_active", s.glare_active},
        {"glare_percent", s.glare_percent},
        {"glare_roughness", s.glare_roughness},
        {"glare_blur", s.glare_blur},
        {"wb_custom", s.wb_custom},
        {"wb_temperature_k", s.wb_temperature_k},
        {"wb_tint", s.wb_tint},
        {"scene_curve", curve_set_json(s.scene_curve)},
        {"tone_curve", curve_set_json(s.tone_curve)},
        {"edit", edit_layer_json(s.edit)},
        {"marks", film_marks_json(s.marks)},
        {"geometry", geometry_json(s.geometry)},
        {"scene", scene_adjust_json(s.scene)},
        {"sharpen", sharpen_json(s.sharpen)},
        {"lens", lens_json(s.lens)},
        {"transform", transform_json(s.transform)},
    };
    for (const auto& [key, field] : kDirGammaSettings)   // unset: null (the film's preset)
        j[key] = s.*field ? nlohmann::json(*(s.*field)) : nlohmann::json(nullptr);
    for (const auto& [key, t] : {std::pair{"film_development_time", s.film_development_time},
                                 std::pair{"print_development_time", s.print_development_time}})   // unset: null
        j[key] = t ? nlohmann::json(*t) : nlohmann::json(nullptr);
    for (const auto& [prefix, m] : {std::pair<std::string, const MistSettings&>{"mist_", s.mist},
                                    std::pair<std::string, const MistSettings&>{"enlarger_mist_", s.enlarger_mist}}) {
        j[prefix + "active"] = m.active;
        j[prefix + "family"] = m.family;
        j[prefix + "strength"] = m.strength;
        j[prefix + "spatial_scale"] = m.spatial_scale;
        j[prefix + "halo_warmth"] = m.halo_warmth;
    }
    if (!s.masks.empty()) j["masks"] = masks_json(s.masks);   // P24-R7: no key for none, so the text is that of before plan 24
    return j;
}

RenderSettings render_settings_from(const nlohmann::json& j, const std::string& where) {
    if (!j.is_object()) throw std::runtime_error(where + ": render settings must be a JSON object");
    RenderSettings s;
    for (const auto& [k, v] : j.items()) {
        try {
            if (k == "film") v.get_to(s.film);
            else if (k == "print") v.get_to(s.print);
            else if (k == "scan_film") v.get_to(s.scan_film);
            else if (k == "invert") v.get_to(s.invert);
            else if (k == "auto_exposure") v.get_to(s.auto_exposure);
            else if (k == "ae_ev") v.get_to(s.ae_ev);
            else if (k == "exposure_ev") v.get_to(s.exposure_ev);
            else if (k == "film_exposure_ev") v.get_to(s.film_exposure_ev);
            else if (k == "camera_filter") v.get_to(s.camera_filter);
            else if (k == "paper_grade") v.get_to(s.paper_grade);
            else if (k == "film_development_time")   // null: unset, the profile's default time, else its middle one (P13-R3)
                s.film_development_time = v.is_null() ? std::nullopt : std::optional<double>(v.get<double>());
            else if (k == "print_development_time")
                s.print_development_time = v.is_null() ? std::nullopt : std::optional<double>(v.get<double>());
            else if (k == "dir_couplers_active") v.get_to(s.dir_couplers_active);
            else if (k == "dir_couplers_amount") v.get_to(s.dir_couplers_amount);
            else if (k == "dir_inhibition_samelayer") v.get_to(s.dir_inhibition_samelayer);
            else if (k == "dir_inhibition_interlayer") v.get_to(s.dir_inhibition_interlayer);
            else if (k == "dir_langmuir_donor_k_r") v.get_to(s.dir_langmuir_donor_k_r);
            else if (k == "dir_langmuir_donor_k_g") v.get_to(s.dir_langmuir_donor_k_g);
            else if (k == "dir_langmuir_donor_k_b") v.get_to(s.dir_langmuir_donor_k_b);
            else if (k == "dir_langmuir_receiver_k_r") v.get_to(s.dir_langmuir_receiver_k_r);
            else if (k == "dir_langmuir_receiver_k_g") v.get_to(s.dir_langmuir_receiver_k_g);
            else if (k == "dir_langmuir_receiver_k_b") v.get_to(s.dir_langmuir_receiver_k_b);
            else if (k == "dir_diffusion_size_um") v.get_to(s.dir_diffusion_size_um);
            else if (k == "dir_diffusion_tail_um") v.get_to(s.dir_diffusion_tail_um);
            else if (k == "dir_diffusion_tail_weight") v.get_to(s.dir_diffusion_tail_weight);
            else if (const auto g = std::find_if(std::begin(kDirGammaSettings), std::end(kDirGammaSettings),
                                                 [&](const auto& e) { return k == e.first; });
                     g != std::end(kDirGammaSettings))   // null: unset, the film's preset
                s.*(g->second) = v.is_null() ? std::nullopt : std::optional<double>(v.get<double>());
            else if (k == "print_exposure") v.get_to(s.print_exposure);
            else if (k == "y_filter_shift") v.get_to(s.y_filter_shift);
            else if (k == "m_filter_shift") v.get_to(s.m_filter_shift);
            else if (k == "output_space") v.get_to(s.output_space);
            else if (k == "spatial_effects") v.get_to(s.spatial_effects);
            else if (k == "film_format_mm") v.get_to(s.film_format_mm);
            else if (k == "halation_active") v.get_to(s.halation_active);
            else if (k == "halation_amount") v.get_to(s.halation_amount);
            else if (k == "halation_spatial_scale") v.get_to(s.halation_spatial_scale);
            else if (k == "boost_ev") v.get_to(s.boost_ev);
            else if (k == "boost_range") v.get_to(s.boost_range);
            else if (k == "protect_ev") v.get_to(s.protect_ev);
            else if (k == "lens_blur_um") v.get_to(s.lens_blur_um);
            else if (k == "scanner_lens_blur") v.get_to(s.scanner_lens_blur);
            else if (k == "unsharp_sigma") v.get_to(s.unsharp_sigma);
            else if (k == "unsharp_amount") v.get_to(s.unsharp_amount);
            else if (k == "stochastic_effects") v.get_to(s.stochastic_effects);
            else if (k == "grain_seed") {
                if (!v.is_number_integer() || v.get<double>() < 0 || v.get<double>() > 4294967295.0)
                    throw std::runtime_error(where + ": render setting 'grain_seed': must be an integer 0..4294967295");
                s.grain_seed = v.get<uint32_t>();
            }
            else if (k == "grain_active") v.get_to(s.grain_active);
            else if (k == "grain_rms_scale") v.get_to(s.grain_rms_scale);
            else if (k == "grain_uniformity_offset") v.get_to(s.grain_uniformity_offset);
            else if (k == "grain_blur") v.get_to(s.grain_blur);
            else if (k == "grain_blur_dye_clouds_um") v.get_to(s.grain_blur_dye_clouds_um);
            else if (k == "glare_active") v.get_to(s.glare_active);
            else if (k == "glare_percent") v.get_to(s.glare_percent);
            else if (k == "glare_roughness") v.get_to(s.glare_roughness);
            else if (k == "glare_blur") v.get_to(s.glare_blur);
            else if (k == "wb_custom") v.get_to(s.wb_custom);
            else if (k == "wb_temperature_k") v.get_to(s.wb_temperature_k);
            else if (k == "wb_tint") v.get_to(s.wb_tint);
            else if (k == "scene_curve") s.scene_curve = curve_set_from(v, where, k);
            else if (k == "tone_curve") s.tone_curve = curve_set_from(v, where, k);
            else if (k == "edit") s.edit = edit_layer_from(v, where);
            else if (k == "marks") s.marks = film_marks_from(v, where);
            else if (k == "geometry") s.geometry = geometry_from(v, where);
            else if (k == "scene") s.scene = scene_adjust_from(v, where);
            else if (k == "sharpen") s.sharpen = sharpen_from(v, where);
            else if (k == "lens") s.lens = lens_from(v, where);
            else if (k == "transform") s.transform = transform_from(v, where);
            else if (k == "masks") {
                try {
                    s.masks = masks_from_json(v);
                } catch (const std::runtime_error& e) {
                    throw std::runtime_error(where + ": " + e.what());
                }
            }
            else if (k.starts_with("mist_") && mist_key(s.mist, k.substr(5), v)) {}
            else if (k.starts_with("enlarger_mist_") && mist_key(s.enlarger_mist, k.substr(14), v)) {}
            else throw std::runtime_error(where + ": unknown render setting '" + k + "'");
        } catch (const nlohmann::json::exception& e) {
            throw std::runtime_error(where + ": render setting '" + k + "': " + e.what());
        }
    }
    return s;
}

void reset_dir_gammas(RenderSettings& s) {
    for (const auto& [key, field] : kDirGammaSettings) s.*field = std::nullopt;
}

DirGammas dir_gamma_preset(const ProfileInfo& fi) {
    const bool positive = fi.type == "positive";   // load_profile only accepts "negative" and "positive"
    CouplerGammas g = positive ? kCouplersPositive : kCouplersNegative;
    if (fi.channel_model == "color" && !positive && fi.use == "cine") {
        const char c0 = fi.reference_illuminant.empty() ? '\0' : fi.reference_illuminant[0];
        g = c0 == 'T' || c0 == 't' ? kCouplersCineTungsten : kCouplersCineDaylight;
    }
    for (const auto& [stock, row] : kCouplersStock)
        if (fi.stock == stock) g = row;
    return g;
}

DirGammas dir_gamma_preset(const std::string& film, const std::filesystem::path& data_dir) {
    const std::lock_guard lock(cache_mutex);
    return dir_gamma_preset(bundled_profile(data_dir, film).info);
}

std::vector<std::string> paper_grades(const std::filesystem::path& data_dir, std::string_view paper) {
    const std::lock_guard lock(cache_mutex);
    std::vector<std::string> out;
    if (const nlohmann::json* grades = grade_table(data_dir, paper))
        for (const std::string_view g : kPaperGrades)
            if (grades->contains(std::string(g))) out.emplace_back(g);
    return out;
}

RenderSettings load_render_settings(const std::filesystem::path& json) {
    const auto j = read_json(json);   // items() keeps a reference: the json must outlive the loop
    return render_settings_from(j, utf8_of(json.native()));
}

OutputGamut output_gamut_from(std::string_view name) {
    if (name == "oklch") return OutputGamut::Oklch;
    if (name == "cam16_classic") return OutputGamut::Cam16Classic;
    throw std::invalid_argument("unknown output gamut: " + std::string(name));
}

std::string_view output_gamut_name(OutputGamut g) { return g == OutputGamut::Cam16Classic ? "cam16_classic" : "oklch"; }

Digested digest(const RenderSettings& s, const std::filesystem::path& data_dir) {
    // Non-finite or out-of-range values (P2-R15, bounds inclusive): NaN fails every comparison, +-inf every bound.
    const auto require = [](bool ok, const char* field, double v) {
        if (!ok) throw std::invalid_argument("render setting '" + std::string(field) + "' out of range: " + std::to_string(v));
    };
    require(std::abs(s.exposure_ev) <= 20, "exposure_ev", s.exposure_ev);
    require(std::abs(s.ae_ev) <= 20, "ae_ev", s.ae_ev);   // P11-R7
    require(std::abs(s.film_exposure_ev) <= 20, "film_exposure_ev", s.film_exposure_ev);
    require(s.print_exposure > 0 && s.print_exposure <= 100, "print_exposure", s.print_exposure);
    require(std::abs(s.y_filter_shift) <= 200, "y_filter_shift", s.y_filter_shift);
    require(std::abs(s.m_filter_shift) <= 200, "m_filter_shift", s.m_filter_shift);
    if (std::find(std::begin(kCameraFilters), std::end(kCameraFilters), s.camera_filter) == std::end(kCameraFilters))
        throw std::invalid_argument("render setting 'camera_filter' is not a camera filter: " + s.camera_filter);
    if (std::find(std::begin(kPaperGrades), std::end(kPaperGrades), s.paper_grade) == std::end(kPaperGrades))   // P13b-R7
        throw std::invalid_argument("render setting 'paper_grade' is not a paper grade: '" + s.paper_grade + "'");
    if (s.film_development_time)   // P13-R3, minutes
        require(*s.film_development_time > 0 && *s.film_development_time <= 120, "film_development_time", *s.film_development_time);
    if (s.print_development_time)
        require(*s.print_development_time > 0 && *s.print_development_time <= 120, "print_development_time", *s.print_development_time);
    // P3-R6, bounds inclusive.
    const auto in_range = [&](double v, double lo, double hi, const char* field) { require(v >= lo && v <= hi, field, v); };
    in_range(s.film_format_mm, 8, 120, "film_format_mm");
    in_range(s.halation_amount, 0, 10, "halation_amount");
    in_range(s.halation_spatial_scale, 0, 10, "halation_spatial_scale");
    in_range(s.boost_ev, 0, 10, "boost_ev");
    in_range(s.boost_range, 0, 1, "boost_range");
    in_range(s.protect_ev, 0, 20, "protect_ev");
    in_range(s.lens_blur_um, 0, 1000, "lens_blur_um");
    in_range(s.scanner_lens_blur, 0, 50, "scanner_lens_blur");
    in_range(s.unsharp_sigma, 0, 50, "unsharp_sigma");
    in_range(s.unsharp_amount, 0, 10, "unsharp_amount");
    // P11-R23: upstream's lower bounds (params_manifest.py:146-230@28bf883), and the GUI spin boxes' top 1,000,000
    // (widget_editors.py:170@28bf883; Task 6b review: float32 stays finite); tail weight 0..1
    const auto at_least = [&](double v, double lo, const char* field) { require(v >= lo && v <= 1e6, field, v); };
    at_least(s.dir_couplers_amount, 0, "dir_couplers_amount");
    at_least(s.dir_inhibition_samelayer, 0, "dir_inhibition_samelayer");
    at_least(s.dir_inhibition_interlayer, 0, "dir_inhibition_interlayer");
    for (const auto& [key, field] : kDirGammaSettings)
        if (s.*field) at_least(*(s.*field), 0, key);
    at_least(s.dir_langmuir_donor_k_r, 0.1, "dir_langmuir_donor_k_r");
    at_least(s.dir_langmuir_donor_k_g, 0.1, "dir_langmuir_donor_k_g");
    at_least(s.dir_langmuir_donor_k_b, 0.1, "dir_langmuir_donor_k_b");
    at_least(s.dir_langmuir_receiver_k_r, 0.1, "dir_langmuir_receiver_k_r");
    at_least(s.dir_langmuir_receiver_k_g, 0.1, "dir_langmuir_receiver_k_g");
    at_least(s.dir_langmuir_receiver_k_b, 0.1, "dir_langmuir_receiver_k_b");
    at_least(s.dir_diffusion_size_um, 0, "dir_diffusion_size_um");
    at_least(s.dir_diffusion_tail_um, 0, "dir_diffusion_tail_um");
    in_range(s.dir_diffusion_tail_weight, 0, 1, "dir_diffusion_tail_weight");
    // P4 and P10-R3 stochastic ranges, bounds inclusive; the RMS scale is open at 0.
    require(s.grain_rms_scale > 0 && s.grain_rms_scale <= 10, "grain_rms_scale", s.grain_rms_scale);
    in_range(s.grain_uniformity_offset, -1, 1, "grain_uniformity_offset");
    in_range(s.grain_blur, 0, 10, "grain_blur");
    in_range(s.grain_blur_dye_clouds_um, 0, 50, "grain_blur_dye_clouds_um");
    in_range(s.glare_percent, 0, 1, "glare_percent");
    in_range(s.glare_roughness, 0, 1, "glare_roughness");
    in_range(s.glare_blur, 0, 10, "glare_blur");
    in_range(s.wb_temperature_k, 1667, 25000, "wb_temperature_k");   // P6-R8
    in_range(s.wb_tint, -150, 150, "wb_tint");
    check_curves(s.scene_curve, "scene_curve");   // P11-R2
    check_curves(s.tone_curve, "tone_curve");
    check_edit_layer(s.edit, "edit");   // P12-R2
    check_film_marks(s.marks);          // P15-R5
    check_geometry(s.geometry);         // P15c-R3
    check_scene_adjust(s.scene);        // P18-R2
    check_sharpen(s.sharpen);           // P19-R2
    check_lens(s.lens);                 // P20-R2
    check_transform(s.transform);       // P21-R2
    check_masks(s.masks);               // P24-R2
    const auto check_mist = [&](const MistSettings& m, const std::string& prefix) {
        in_range(m.strength, 0, 2, (prefix + "strength").c_str());
        in_range(m.spatial_scale, 0, 10, (prefix + "spatial_scale").c_str());
        in_range(m.halo_warmth, -1.5, 1.5, (prefix + "halo_warmth").c_str());
        // Checked even when the mist is off.
        static const char* const families[] = {"black_pro_mist", "pro_mist", "glimmerglass", "cinebloom"};
        if (std::find(std::begin(families), std::end(families), m.family) == std::end(families))
            throw std::runtime_error("unknown mist family '" + m.family + "'");
    };
    check_mist(s.mist, "mist_");
    check_mist(s.enlarger_mist, "enlarger_mist_");

    Digested d;
    d.s = s;
    d.filters_dir = data_dir / "filters";
    if (!s.has_film()) return d;   // film None (P-N1): every check above ran; no profile, nothing film-dependent
    {
        const std::lock_guard lock(cache_mutex);
        // Only bundled profile names reach the filesystem (no paths, P2-R6).
        d.film = bundled_profile(data_dir, s.film);
        d.print = bundled_profile(data_dir, s.print);

        // apply_database_neutral_print_filters (runtime/params_builder.py:39, 50-74@28bf883): a pair missing from the
        // database prints with (c 0, m 50, y 50); c_filter_neutral starts at 0.
        d.m_filter_neutral = 50;
        d.y_filter_neutral = 50;
        // P15d-R7: spektrafilm's database first; only a pair it lacks is looked up in data/negs/filters (no file: skipped).
        const auto db_path = data_dir / "filters" / "neutral_print_filters.json";
        const auto& db = cached(json_files, db_path, [&] { return read_json(db_path); });
        // Then data/otaru/filters, for the films made with tools/films.
        const auto optional_db = [&](const char* folder) -> const nlohmann::json& {
            const auto path = data_dir.parent_path() / folder / "filters" / "neutral_print_filters.json";
            return cached(json_files, path, [&] {
                return std::filesystem::exists(path) ? read_json(path) : nlohmann::json::object();
            });
        };
        // db[print][illuminant][film] = [c, m, y]; find() on a missing key (or a non-object) gives end().
        for (const nlohmann::json* source : {&db, &optional_db("negs"), &optional_db("otaru")})
            if (const auto p = source->find(d.print.info.stock); p != source->end())
                if (const auto i = p->find(d.enlarger_illuminant); i != p->end())
                    if (const auto f = i->find(d.film.info.stock); f != i->end()) {
                        d.c_filter_neutral = f->at(0).get<double>();
                        d.m_filter_neutral = f->at(1).get<double>();
                        d.y_filter_neutral = f->at(2).get<double>();
                        break;
                    }
        // P13b-R7: a paper with a grade table prints with the grade's pack and print exposure (the user's value times it)
        if (const nlohmann::json* grades = grade_table(data_dir, d.print.info.stock)) {
            const nlohmann::json& g = grades->at(s.paper_grade);
            d.c_filter_neutral = 0;
            d.m_filter_neutral = g.at("m_filter_neutral").get<double>();
            d.y_filter_neutral = g.at("y_filter_neutral").get<double>();
            d.s.print_exposure = s.print_exposure * g.at("print_exposure").get<double>();
        }
    }
    // P13-R2, R3: a BW film or print at its development time, three lanes; colour is not folded (no times, no lanes).
    if (is_bw(d.film)) d.film = bw_at(d.film, s.film_development_time);
    if (is_bw(d.print)) d.print = bw_at(d.print, s.print_development_time);
    const bool bw = is_bw(d.film);

    // film_render.dir_couplers (P11-R23): the gammas are the film's preset (_apply_couplers_preset), each set gamma
    // over it; the preset leaves the other values, which are the settings.
    {
        DirGammas g = dir_gamma_preset(d.film.info);
        for (size_t i = 0; i < std::size(kDirGammaSettings); ++i)
            if (const auto& v = s.*(kDirGammaSettings[i].second)) dir_gamma(g, i) = *v;
        if (bw) g = {first3(g.samelayer), {}, {}, {}};   // one layer: self-inhibition only (couplers.py:163-170@28bf883)
        d.gamma_samelayer = g.samelayer;
        d.gamma_r_to_gb = g.r_to_gb;
        d.gamma_g_to_rb = g.g_to_rb;
        d.gamma_b_to_rg = g.b_to_rg;
    }
    d.dir_active = s.dir_couplers_active;
    d.dir_amount = s.dir_couplers_amount;
    d.inhibition_samelayer = s.dir_inhibition_samelayer;
    d.inhibition_interlayer = s.dir_inhibition_interlayer;
    d.langmuir_donor_k = {s.dir_langmuir_donor_k_r, s.dir_langmuir_donor_k_g, s.dir_langmuir_donor_k_b};
    d.langmuir_receiver_k = {s.dir_langmuir_receiver_k_r, s.dir_langmuir_receiver_k_g, s.dir_langmuir_receiver_k_b};
    if (bw) {   // langmuir_*_k_rgb[:n_ch] (couplers.py:29, 79@28bf883)
        d.langmuir_donor_k = first3(d.langmuir_donor_k);
        d.langmuir_receiver_k = first3(d.langmuir_receiver_k);
    }

    // Spatial parameters (research A.1). Halation preset: _apply_halation_preset, params_builder.py:233-252.
    // The (use, antihalation) PAIR is looked up in the six-entry table; a pair outside it, or a non-film support,
    // leaves both sigma and strength at the HalationParams defaults.
    auto& sp = d.spatial;
    sp.film_format_mm = s.film_format_mm;
    sp.scatter_core_um = {2.2, 2.0, 1.6};
    sp.scatter_tail_um = {9.3, 9.7, 9.1};
    sp.scatter_tail_weight = {0.78, 0.65, 0.67};
    sp.halation_strength = {0.05, 0.015, 0.0};
    sp.halation_first_sigma_um = {65.0, 65.0, 65.0};
    if (d.film.info.support == "film") {
        const auto& info = d.film.info;
        const bool use_ok = info.use == "still" || info.use == "cine";
        if (use_ok && (info.antihalation == "strong" || info.antihalation == "weak" || info.antihalation == "no")) {
            const double sigma = info.use == "cine" ? 50.0 : 65.0;
            if (info.antihalation == "strong") sp.halation_strength = {0.015, 0.005, 0.0};
            else if (info.antihalation == "weak") sp.halation_strength = {0.08, 0.02, 0.0};
            else sp.halation_strength = {0.30, 0.10, 0.015};
            sp.halation_first_sigma_um = {sigma, sigma, sigma};
        }
    }
    if (bw)
        for (Vec3* v : {&sp.scatter_core_um, &sp.scatter_tail_um, &sp.scatter_tail_weight, &sp.halation_strength,
                        &sp.halation_first_sigma_um})
            *v = first3(*v);
    sp.halation_amount = s.halation_amount;
    sp.halation_spatial_scale = s.halation_spatial_scale;
    sp.boost_ev = s.boost_ev;          // the boost survives deactivate_spatial_effects
    sp.boost_range = s.boost_range;
    sp.protect_ev = s.protect_ev;
    sp.mist = s.mist;
    sp.enlarger_mist = s.enlarger_mist;
    sp.dir_diffusion_tail_um = s.dir_diffusion_tail_um;
    sp.dir_diffusion_tail_weight = s.dir_diffusion_tail_weight;
    if (s.spatial_effects) {
        sp.halation_active = s.halation_active;
        sp.lens_blur_um = s.lens_blur_um;
        sp.dir_diffusion_size_um = s.dir_diffusion_size_um;   // deactivate_spatial_effects zeroes it
        sp.scanner_lens_blur = s.scanner_lens_blur;
        sp.unsharp_sigma = s.unsharp_sigma;
        sp.unsharp_amount = s.unsharp_amount;
    } else {
        sp.scatter_core_um = sp.scatter_tail_um = sp.halation_first_sigma_um = {0, 0, 0};
        sp.mist.active = sp.enlarger_mist.active = false;
    }

    // Stochastic parameters (research A.1): deactivate_spatial_effects zeroes the blurs and the multiplicative unsharp
    // mask (params_builder.py:150-152@28bf883), deactivate_stochastic_effects switches grain and glare off.
    auto& st = d.stochastic;
    st.seed = s.grain_seed;
    // Grain preset: _apply_grain_preset (runtime/params_builder.py:237-257@28bf883). A stock missing from grain.toml
    // (Verita 200D) keeps the GrainParams defaults, the class default included (:238-239); a listed stock takes the
    // class default, then the keys of its row. A BW film's class default is the bw table of its polarity; its
    // statistics take the first value in each lane (grain.py:225-227@28bf883).
    const GrainPreset& cls = !bw ? kGrainColor : d.film.info.type == "positive" ? kGrainBwPositive : kGrainBwNegative;
    for (const auto& row : kGrainStock)
        if (d.film.info.stock == row.stock) {
            st.rms_granularity = row.rms.value_or(*cls.rms);
            st.uniformity = row.uniformity.value_or(*cls.uniformity);
            st.density_min = row.density_min.value_or(*cls.density_min);
            st.particle_scale_sublayers = row.sublayers.value_or(*cls.sublayers);
        }
    if (bw)
        for (Vec3* v : {&st.rms_granularity, &st.uniformity, &st.density_min}) *v = first3(*v);
    // The user's grain on the preset, after it (P10-R3, P10-R8): the RMS times the scale, the uniformity plus the
    // offset, each channel clipped to 0..1.
    for (double& v : st.rms_granularity) v *= s.grain_rms_scale;
    for (double& u : st.uniformity) u = std::clamp(u + s.grain_uniformity_offset, 0.0, 1.0);
    st.glare_percent = s.glare_percent;
    st.glare_roughness = s.glare_roughness;
    st.grain_active = s.stochastic_effects && s.grain_active;
    st.glare_active = s.stochastic_effects && s.glare_active;
    if (s.spatial_effects) {
        st.blur = s.grain_blur;
        st.blur_dye_clouds_um = s.grain_blur_dye_clouds_um;
        st.mult_usm_amount = 1.5;   // GrainParams.mult_usm_amount, params_schema.py:101@28bf883; no setting (P10-R3)
        st.glare_blur = s.glare_blur;
    }
    return d;
}

}  // namespace otaru
