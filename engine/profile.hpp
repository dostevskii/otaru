#pragma once
#include "engine/ndarray.hpp"
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace otaru {

struct ProfileInfo {
    std::string stock, name;
    std::string type = "negative", support = "film", stage = "filming", use = "still";
    std::string antihalation = "weak", target_print;  // JSON null -> empty string
    std::string channel_model = "color", densitometer = "status_M";
    double log_sensitivity_density_over_min = 0.2;
    std::string reference_illuminant = "D55", viewing_illuminant = "D50";
};

struct DensityCurvesModel {
    std::string model_type = "norm_cdfs";
    NdArray centers, amplitudes, sigmas;
};

struct ProfileData {
    NdArray wavelengths, log_sensitivity,
            hanatos2025_adaptation_window_params, hanatos2025_adaptation_surface_params,
            channel_density, base_density, midscale_neutral_density,
            log_exposure, density_curves, density_curves_layers;
    DensityCurvesModel density_curves_model;
    std::vector<double> development_time;   // BW only: minutes of each density_curves column / model row; empty for colour
    std::optional<double> default_development_time;   // BW only, optional file key data.default_development_time (P13b-R4 3)
};

struct Profile {
    ProfileInfo info;
    ProfileData data;
};

// Sorted file stems of the *.json files in profiles_dir.
std::vector<std::string> list_profiles(const std::filesystem::path& profiles_dir);

// One profile of the search path (P13b-R3): its stock, the profiles folder it is in, and that folder's data folder name
// ("spektrafilm", "fotufilm", "spektralab", "negs" or "otaru": made from data sheets with tools/films).
struct ListedProfile {
    std::string stock;
    std::filesystem::path dir;
    std::string source;
};
// {data_dir/profiles, data_dir/../fotufilm/profiles, data_dir/../spektralab/profiles, data_dir/../negs/profiles,
// data_dir/../otaru/profiles} (data_dir = .../data/spektrafilm), the folders that exist, in this order.
std::vector<std::filesystem::path> profile_dirs(const std::filesystem::path& data_dir);
// Every profile of profile_dirs, sorted by stock. A stock in two folders is std::runtime_error("profile '<stock>' is in both
// <dir1> and <dir2>").
std::vector<ListedProfile> list_all_profiles(const std::filesystem::path& data_dir);

// Loader leniency: unknown `info`/`data` keys are ignored (upstream raises TypeError for unknown
// non-legacy keys); array keys that are missing or JSON null load as shape {0} (ruling R10; Python uses
// (0,3)/(0,3,3) or None), so test emptiness with `size() == 0`, never by indexing `shape[1]`.
// Reads and validates <profiles_dir>/<stock>.json; throws std::runtime_error("Invalid profile '<stock>'").
// A stock that is empty or has a character outside [a-z0-9_] throws std::runtime_error("unknown profile '<stock>'")
// before any file access. The curves are the file's stored arrays; digest() replaces them (refresh_curves_from_model).
Profile load_profile(const std::filesystem::path& profiles_dir, const std::string& stock);

// sum_k A[c][k] * Phi(s * (x - mu[c][k]) / sigma[c][k]), Phi(z) = 0.5 erfc(-z / sqrt 2), s = -1 for a positive profile
// (model/density_curves.py:93-141@28bf883), sigma floored at 0.05 as the default (identity) chemistry morph does
// (utils/morph_curves.py:64, 279-283@28bf883): {n,3}; the layers {n,K,3} [node, k, c]. std::runtime_error unless
// model_type == "norm_cdfs" and centers, amplitudes, sigmas are all {3,K}, K >= 1.
NdArray model_curves(const DensityCurvesModel& m, const NdArray& log_exposure, bool positive);
NdArray model_curves_layers(const DensityCurvesModel& m, const NdArray& log_exposure, bool positive);
// refresh_density_curves_from_model with the identity film chemistry (runtime/pipeline.py:52-75@28bf883): replaces
// data.density_curves and data.density_curves_layers (shape {0} for a one-layer model, as Python's None). Throws as
// model_curves, the message prefixed "profile '<stock>': ", leaving p unchanged.
void refresh_curves_from_model(Profile& p);

bool is_bw(const Profile& p);
// A BW profile ({nwl,1} sensitivity and dye, N development-time columns) folded to one column: the one whose time is nearest
// `minutes` (ties: the earlier), nullopt -> the column nearest data.default_development_time when the file has one, else
// column (N-1)/2. Curves, sub-layers, base density (-> {nwl}), model row and
// development_time all keep that column. A colour profile, or one without development times, comes back unchanged.
Profile select_development_time(const Profile& p, std::optional<double> minutes);
// A folded BW profile in the colour shape: sensitivity and curves as three equal columns, channel_density the file's column / 3 per lane, the
// model {3,K} with three equal rows, so model_curves(_layers) and refresh_curves_from_model take it. channel_model stays "bw".
// A colour profile, or a BW profile that already has its three lanes (SpektraLab's), comes back unchanged. The file's single
// channel_density column is scaled by 1/3 into the lanes.
Profile bw_lanes(const Profile& p);
// layers {L,K,C} -> {L,n,C}: sub-layers 0..n-2 as they are, sub-layer n-1 the sum of the rest (K <= n: unchanged).
NdArray merge_sublayers(const NdArray& layers, size_t n);

}  // namespace otaru
