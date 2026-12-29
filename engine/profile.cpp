#include "engine/profile.hpp"

#include "engine/paths.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <limits>
#include <stdexcept>

namespace otaru {
namespace {

using json = nlohmann::json;

struct InvalidProfile {};  // internal; load_profile turns it into the public error

// Appends the flattened values of `j` to out and records its shape; JSON null -> NaN.
// Ragged nesting is invalid.
void flatten(const json& j, size_t depth, std::vector<size_t>& shape, std::vector<double>& out,
             size_t& leaf_depth) {
    if (j.is_array()) {
        if (depth >= leaf_depth) throw InvalidProfile{};
        if (depth == shape.size()) {
            shape.push_back(j.size());
        } else if (shape[depth] != j.size()) {
            throw InvalidProfile{};
        }
        for (const auto& e : j) flatten(e, depth + 1, shape, out, leaf_depth);
    } else {
        if (leaf_depth == SIZE_MAX) leaf_depth = depth;
        if (depth != leaf_depth || depth != shape.size()) throw InvalidProfile{};
        if (j.is_null()) out.push_back(std::numeric_limits<double>::quiet_NaN());
        else if (j.is_number()) out.push_back(j.get<double>());
        else throw InvalidProfile{};
    }
}

NdArray to_array(const json& obj, const char* key) {
    NdArray a;
    auto it = obj.find(key);
    if (it == obj.end() || it->is_null()) {
        a.shape = {0};
        return a;
    }
    if (it->is_array() && it->empty()) {  // ragged check below cannot see inside []
        a.shape = {0};
        return a;
    }
    size_t leaf_depth = SIZE_MAX;
    flatten(*it, 0, a.shape, a.data, leaf_depth);
    if (a.data.size() != a.size()) throw InvalidProfile{};
    return a;
}

std::string to_string(const json& obj, const char* key, const std::string& def) {
    auto it = obj.find(key);
    if (it == obj.end()) return def;
    if (it->is_null()) return "";
    if (!it->is_string()) throw InvalidProfile{};
    return it->get<std::string>();
}

bool one_of(const std::string& v, std::initializer_list<const char*> set) {
    return std::any_of(set.begin(), set.end(), [&](const char* s) { return v == s; });
}

Profile parse(const json& root) {
    if (!root.is_object()) throw InvalidProfile{};
    static const json empty = json::object();
    auto section = [&](const char* k) -> const json& {
        auto it = root.find(k);
        if (it == root.end()) return empty;
        if (!it->is_object()) throw InvalidProfile{};
        return *it;
    };
    const json& info = section("info");
    const json& data = section("data");

    Profile p;
    ProfileInfo& i = p.info;
    // Unknown info keys (including the legacy fitted_cmy_midscale_neutral_density and
    // log_exposure_midscale_neutral) are ignored.
    i.stock = to_string(info, "stock", i.stock);
    i.name = to_string(info, "name", i.name);
    i.type = to_string(info, "type", i.type);
    i.support = to_string(info, "support", i.support);
    i.stage = to_string(info, "stage", i.stage);
    i.use = to_string(info, "use", i.use);
    i.antihalation = to_string(info, "antihalation", i.antihalation);
    i.target_print = to_string(info, "target_print", i.target_print);
    i.channel_model = to_string(info, "channel_model", i.channel_model);
    i.densitometer = to_string(info, "densitometer", i.densitometer);
    i.reference_illuminant = to_string(info, "reference_illuminant", i.reference_illuminant);
    i.viewing_illuminant = to_string(info, "viewing_illuminant", i.viewing_illuminant);
    if (auto it = info.find("log_sensitivity_density_over_min"); it != info.end()) {
        if (it->is_null()) i.log_sensitivity_density_over_min = std::numeric_limits<double>::quiet_NaN();
        else if (it->is_number()) i.log_sensitivity_density_over_min = it->get<double>();
        else throw InvalidProfile{};
    }

    // _validate_profile_info
    if (!one_of(i.type, {"negative", "positive"}) || !one_of(i.support, {"film", "paper"}) ||
        !one_of(i.stage, {"filming", "printing"}) || !one_of(i.use, {"still", "cine"}) ||
        !one_of(i.antihalation, {"strong", "weak", "no"}) || !one_of(i.channel_model, {"color", "bw"}))
        throw InvalidProfile{};

    ProfileData& d = p.data;
    d.wavelengths = to_array(data, "wavelengths");
    d.log_sensitivity = to_array(data, "log_sensitivity");
    d.hanatos2025_adaptation_window_params = to_array(data, "hanatos2025_adaptation_window_params");
    d.hanatos2025_adaptation_surface_params = to_array(data, "hanatos2025_adaptation_surface_params");
    d.channel_density = to_array(data, "channel_density");
    d.base_density = to_array(data, "base_density");
    d.midscale_neutral_density = to_array(data, "midscale_neutral_density");
    d.log_exposure = to_array(data, "log_exposure");
    d.density_curves = to_array(data, "density_curves");
    d.density_curves_layers = to_array(data, "density_curves_layers");
    d.development_time = to_array(data, "development_time").data;
    if (auto it = data.find("default_development_time"); it != data.end() && !it->is_null()) {
        if (!it->is_number()) throw InvalidProfile{};
        d.default_development_time = it->get<double>();
    }
    if (auto it = data.find("density_curves_model"); it != data.end()) {
        if (!it->is_object()) throw InvalidProfile{};
        DensityCurvesModel& m = d.density_curves_model;
        m.model_type = to_string(*it, "model_type", m.model_type);
        if (m.model_type == "cdfs") m.model_type = "norm_cdfs";   // SpektraLab's name for the same Gaussian CDFs
        m.centers = to_array(*it, "centers");
        m.amplitudes = to_array(*it, "amplitudes");
        m.sigmas = to_array(*it, "sigmas");
    }

    // _validate_profile (shape conditions)
    const size_t nwl = d.wavelengths.shape.empty() ? 0 : d.wavelengths.shape[0];
    auto ndim = [](const NdArray& a) { return a.shape.size(); };
    const bool colour_valid =
        ndim(d.log_exposure) == 1 && ndim(d.density_curves) == 2 && d.density_curves.shape[1] == 3 &&
        d.density_curves.shape[0] == d.log_exposure.shape[0] &&
        ndim(d.log_sensitivity) == 2 && d.log_sensitivity.shape[1] == 3 &&
        ndim(d.wavelengths) == 1 &&
        ndim(d.channel_density) == 2 && d.channel_density.shape[1] == 3 &&
        d.channel_density.shape[0] == nwl &&
        ndim(d.base_density) == 1 && d.base_density.shape[0] == nwl &&
        (d.midscale_neutral_density.size() == 0 || (ndim(d.midscale_neutral_density) == 1 && d.midscale_neutral_density.shape[0] == nwl));   // optional as Python 28bf883 (P15d-R5)
    // BW: one sensitivity and dye column, N development-time columns of curves, base density {nwl,N} or {nwl}, the model {N,K}.
    const size_t n_cols = ndim(d.density_curves) == 2 ? d.density_curves.shape[1] : 0;
    const NdArray& mc = d.density_curves_model.centers;
    const bool bw_valid =
        ndim(d.log_exposure) == 1 && ndim(d.density_curves) == 2 && n_cols >= 1 &&
        d.density_curves.shape[0] == d.log_exposure.shape[0] &&
        ndim(d.log_sensitivity) == 2 && d.log_sensitivity.shape[1] == 1 && d.log_sensitivity.shape[0] == nwl &&
        ndim(d.wavelengths) == 1 &&
        ndim(d.channel_density) == 2 && d.channel_density.shape[1] == 1 && d.channel_density.shape[0] == nwl &&
        ((ndim(d.base_density) == 1 && d.base_density.shape[0] == nwl) ||
         (ndim(d.base_density) == 2 && d.base_density.shape[0] == nwl && d.base_density.shape[1] == n_cols)) &&
        (d.midscale_neutral_density.size() == 0 || (ndim(d.midscale_neutral_density) == 1 && d.midscale_neutral_density.shape[0] == nwl)) &&
        (mc.size() == 0 || (ndim(mc) == 2 && mc.shape[0] == n_cols)) &&
        d.density_curves_model.amplitudes.shape == mc.shape && d.density_curves_model.sigmas.shape == mc.shape &&
        (n_cols == 1 ? d.development_time.size() <= 1 : d.development_time.size() == n_cols);   // N > 1 columns need their times
    // BW with its three lanes already (SpektraLab's: three sensitivity, dye and curve columns) has the colour shape.
    const bool laned_bw = i.channel_model == "bw" && ndim(d.log_sensitivity) == 2 && d.log_sensitivity.shape[1] == 3 &&
                          ndim(d.channel_density) == 2 && d.channel_density.shape[1] == 3 &&
                          ndim(d.density_curves) == 2 && d.density_curves.shape[1] == 3;
    const bool valid = i.channel_model == "bw" ? (laned_bw ? colour_valid : bw_valid) : colour_valid;
    if (!valid) throw InvalidProfile{};
    return p;
}

}  // namespace

std::vector<std::filesystem::path> profile_dirs(const std::filesystem::path& data_dir) {
    std::vector<std::filesystem::path> dirs;
    for (const auto& d : {data_dir / "profiles", data_dir.parent_path() / "fotufilm" / "profiles",
                          data_dir.parent_path() / "spektralab" / "profiles",
                          data_dir.parent_path() / "negs" / "profiles",
                          data_dir.parent_path() / "otaru" / "profiles"})
        if (std::filesystem::is_directory(d)) dirs.push_back(d);
    return dirs;
}

std::vector<ListedProfile> list_all_profiles(const std::filesystem::path& data_dir) {
    std::vector<ListedProfile> all;
    for (const auto& dir : profile_dirs(data_dir)) {
        const std::string source = dir.parent_path().filename().string();
        for (auto& stock : list_profiles(dir)) all.push_back({std::move(stock), dir, source});
    }
    std::stable_sort(all.begin(), all.end(), [](const ListedProfile& a, const ListedProfile& b) { return a.stock < b.stock; });
    auto path_text = [](const std::filesystem::path& p) { return utf8_of(p.generic_wstring()); };
    for (size_t i = 1; i < all.size(); ++i)
        if (all[i].stock == all[i - 1].stock)
            throw std::runtime_error("profile '" + all[i].stock + "' is in both " + path_text(all[i - 1].dir) + " and " +
                                     path_text(all[i].dir));
    return all;
}

std::vector<std::string> list_profiles(const std::filesystem::path& profiles_dir) {
    std::vector<std::string> names;
    for (const auto& e : std::filesystem::directory_iterator(profiles_dir))
        if (e.is_regular_file() && e.path().extension() == ".json")
            names.push_back(e.path().stem().string());
    std::sort(names.begin(), names.end());
    return names;
}

Profile load_profile(const std::filesystem::path& profiles_dir, const std::string& stock) {
    // Only plain names reach the filesystem (P2-R14): no separators, dots or upper case (a case-insensitive file system
    // would accept "Kodak_Portra_400").
    if (stock.empty() || !std::all_of(stock.begin(), stock.end(), [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
        }))
        throw std::runtime_error("unknown profile '" + stock + "'");
    std::ifstream in(profiles_dir / (stock + ".json"));
    if (!in) throw std::runtime_error("Profile '" + stock + "' not found");
    try {
        return parse(json::parse(in));
    } catch (const InvalidProfile&) {
    } catch (const json::exception&) {
    }
    throw std::runtime_error("Invalid profile '" + stock + "'");
}

NdArray model_curves_layers(const DensityCurvesModel& m, const NdArray& log_exposure, bool positive) {
    const auto& shape = m.centers.shape;
    if (m.model_type != "norm_cdfs" || shape.size() != 2 || shape[0] != 3 || shape[1] == 0 ||
        m.amplitudes.shape != shape || m.sigmas.shape != shape)
        throw std::runtime_error("density curves model: need norm_cdfs with {3,K} centers, amplitudes and sigmas");
    const double s = positive ? -1.0 : 1.0;
    const size_t n = log_exposure.size(), nk = shape[1];
    NdArray out{{n, nk, 3}, std::vector<double>(n * nk * 3)};
    for (size_t c = 0; c < 3; ++c)
        for (size_t k = 0; k < nk; ++k)
            for (size_t i = 0; i < n; ++i) {
                // morph_curves.py:64, 279-283@28bf883. The floor also reaches the refreshed print curves, as upstream's
                // develop_print_morph does; its unfloored color_reference reader would differ only for a print sigma
                // below 0.05, and no shipped profile has one.
                const double sigma = std::max(m.sigmas.at(c, k), 0.05);
                const double z = s * (log_exposure.at(i) - m.centers.at(c, k)) / sigma;
                out.data[(i * nk + k) * 3 + c] = m.amplitudes.at(c, k) * (0.5 * std::erfc(-z / std::sqrt(2.0)));
            }
    return out;
}

NdArray model_curves(const DensityCurvesModel& m, const NdArray& log_exposure, bool positive) {
    const NdArray layers = model_curves_layers(m, log_exposure, positive);
    const size_t n = layers.shape[0], nk = layers.shape[1];
    NdArray out{{n, 3}, std::vector<double>(n * 3, 0.0)};
    for (size_t i = 0; i < n; ++i)   // zeros, then += layer k, k in order (density_curves.py:108-113)
        for (size_t k = 0; k < nk; ++k)
            for (size_t c = 0; c < 3; ++c) out.data[i * 3 + c] += layers.data[(i * nk + k) * 3 + c];
    return out;
}

void refresh_curves_from_model(Profile& p) {
    const bool positive = p.info.type == "positive";
    const DensityCurvesModel& m = p.data.density_curves_model;
    NdArray curves, layers;
    try {
        curves = model_curves(m, p.data.log_exposure, positive);
        // A one-layer model has no sub-layers: Python leaves density_curves_layers None (density_curves.py:157-161).
        layers = m.centers.shape[1] > 1 ? model_curves_layers(m, p.data.log_exposure, positive) : NdArray{{0}, {}};
    } catch (const std::runtime_error& e) {
        throw std::runtime_error("profile '" + p.info.stock + "': " + e.what());
    }
    p.data.density_curves = std::move(curves);
    p.data.density_curves_layers = std::move(layers);
}

bool is_bw(const Profile& p) { return p.info.channel_model == "bw"; }

Profile select_development_time(const Profile& p, std::optional<double> minutes) {
    const auto& times = p.data.development_time;
    if (!is_bw(p) || times.empty()) return p;
    size_t col = (times.size() - 1) / 2;
    if (!minutes && p.data.default_development_time) minutes = p.data.default_development_time;
    if (minutes) {
        col = 0;
        for (size_t j = 1; j < times.size(); ++j)
            if (std::abs(times[j] - *minutes) < std::abs(times[col] - *minutes)) col = j;   // strict: a tie keeps the earlier
    }
    Profile q = p;
    ProfileData& d = q.data;
    // Column `col` of an array whose last axis is the time axis, the other axes kept ({..., N} -> {..., 1}); `flat` drops it.
    auto column = [&](const NdArray& a, bool flat) {
        if (a.shape.empty() || a.shape.back() != times.size()) return a;
        const size_t n = times.size(), rows = a.size() / n;
        NdArray out{a.shape, std::vector<double>(rows)};
        out.shape.back() = 1;
        if (flat) out.shape.pop_back();
        for (size_t r = 0; r < rows; ++r) out.data[r] = a.data[r * n + col];
        return out;
    };
    d.density_curves = column(p.data.density_curves, false);
    d.density_curves_layers = column(p.data.density_curves_layers, false);
    if (p.data.base_density.shape.size() == 2) d.base_density = column(p.data.base_density, true);
    // The model rows are the times: {N,K} -> {1,K}.
    for (NdArray* m : {&d.density_curves_model.centers, &d.density_curves_model.amplitudes, &d.density_curves_model.sigmas})
        if (m->shape.size() == 2 && m->shape[0] == times.size()) {
            const size_t k = m->shape[1];
            *m = NdArray{{1, k}, std::vector<double>(m->data.begin() + col * k, m->data.begin() + (col + 1) * k)};
        }
    d.development_time = {times[col]};
    return q;
}

Profile bw_lanes(const Profile& p) {
    if (!is_bw(p) || p.data.log_sensitivity.shape.empty() || p.data.log_sensitivity.shape.back() != 1) return p;   // colour, or lanes already
    Profile q = p;
    ProfileData& d = q.data;
    // {..., 1} -> {..., 3}: the one column three times.
    auto triple = [](const NdArray& a) {
        if (a.shape.empty() || a.shape.back() != 1) return a;
        NdArray out{a.shape, std::vector<double>(a.data.size() * 3)};
        out.shape.back() = 3;
        for (size_t r = 0; r < a.data.size(); ++r)
            for (size_t c = 0; c < 3; ++c) out.data[r * 3 + c] = a.data[r];
        return out;
    };
    d.log_sensitivity = triple(p.data.log_sensitivity);
    d.density_curves = triple(p.data.density_curves);
    d.density_curves_layers = triple(p.data.density_curves_layers);
    d.channel_density = NdArray{{p.data.channel_density.shape[0], 3}, std::vector<double>(p.data.channel_density.shape[0] * 3)};
    for (size_t w = 0; w < p.data.channel_density.shape[0]; ++w)   // the file's silver column, a third into each lane
        for (size_t c = 0; c < 3; ++c) d.channel_density.data[w * 3 + c] = p.data.channel_density.data[w] * (1.0 / 3.0);
    for (NdArray* m : {&d.density_curves_model.centers, &d.density_curves_model.amplitudes, &d.density_curves_model.sigmas})
        if (m->shape.size() == 2 && m->shape[0] == 1) {
            const size_t k = m->shape[1];
            NdArray out{{3, k}, {}};
            for (int c = 0; c < 3; ++c) out.data.insert(out.data.end(), m->data.begin(), m->data.end());
            *m = std::move(out);
        }
    return q;
}

NdArray merge_sublayers(const NdArray& layers, size_t n) {
    if (layers.shape.size() != 3 || n == 0 || layers.shape[1] <= n) return layers;
    const size_t rows = layers.shape[0], k = layers.shape[1], c = layers.shape[2];
    NdArray out{{rows, n, c}, std::vector<double>(rows * n * c, 0.0)};
    for (size_t r = 0; r < rows; ++r)
        for (size_t j = 0; j < k; ++j)
            for (size_t ch = 0; ch < c; ++ch) out.data[(r * n + std::min(j, n - 1)) * c + ch] += layers.data[(r * k + j) * c + ch];
    return out;
}

}  // namespace otaru
