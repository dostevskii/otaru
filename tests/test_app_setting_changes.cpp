// app_setting_changes (plan 33 task 2, R8, R9): the settings an AI program may change, by name: the ends of every range, refused changes that change
// nothing, the film, paper and scan picks as the panel's, and the two JSON lists. Pure, no window; reads the profiles beside the exe.
#include <cmath>
#include <limits>
#include <set>
#include <string>
#include <vector>

#include "app/setting_changes.hpp"
#include "engine/paths.hpp"
#include "engine/settings_json.hpp"
#include "tests/check.hpp"

using namespace otaru;
using namespace otaru::app;
using Json = nlohmann::json;

namespace {

const Vec2 kXy = kTungstenXy;   // the as-shot light of the photo

bool same(const RenderSettings& a, const RenderSettings& b) { return render_settings_json(a).dump() == render_settings_json(b).dump(); }

const ProfileChoice& choice(const std::vector<ProfileChoice>& list, const std::string& stock) {
    for (const ProfileChoice& p : list)
        if (p.stock == stock) return p;
    std::cerr << "no profile " << stock << std::endl;
    ++check_failures();
    return list.front();
}

// Every slider, switch and choice of the list: its ends (every value of a choice) are taken and land, what is just outside is refused.
void test_ranges(const ProfileChoices& profiles) {
    const RenderSettings from = app_default_settings();
    const auto refused = [&](const SettingChange& c) {
        const ChangedSettings r = change_settings(from, {c}, kXy, profiles);
        return r.problems.size() == 1 && r.problems[0].starts_with(c.id + ": ") && same(r.settings, from) && !r.exposure;
    };
    size_t seen = 0;
    for (const Json& section : setting_list_json(profiles))
        for (const Json& row : section.at("settings")) {
            ++seen;
            const std::string id = row.at("id");
            const Control* c = find_control(id);
            CHECK(c && may_change(*c));
            const auto taken = [&](const SettingChange& change, const Json& value) {
                const ChangedSettings r = change_settings(from, {change}, kXy, profiles);
                if (!r.problems.empty()) std::cerr << r.problems[0] << std::endl;
                CHECK(r.problems.empty());
                const Json now = settings_json(r.settings, kXy).at(id);
                // a defringe hue end stops short of the other end; the relative rows come back through mired
                const bool lands = now == value || (now.is_number() && std::abs(now.get<double>() - value.get<double>()) < 1e-6) || id.starts_with("defringe_");
                if (!lands) std::cerr << id << ": " << value << " became " << now << std::endl;
                CHECK(lands);
            };
            const std::string type = row.at("type");
            if (type == "number") {
                const double lo = row.at("min"), hi = row.at("max");
                const bool relative = id.ends_with("_rel");   // held to 1667..25000 K as well, so an end need not land
                for (const double end : {lo, hi}) {
                    if (relative) CHECK(change_settings(from, {{id, end}}, kXy, profiles).problems.empty());
                    else taken({id, end}, end);
                }
                CHECK(refused({id, std::nextafter(lo, -1e9)}));
                CHECK(refused({id, std::nextafter(hi, 1e9)}));
                CHECK(refused({id, std::numeric_limits<double>::quiet_NaN()}));
                CHECK(refused({id, std::numeric_limits<double>::infinity()}));
                CHECK(refused({id, true}));
                CHECK(refused({id, std::string("1")}));
            } else if (type == "boolean") {
                taken({id, true}, true);
                taken({id, false}, false);
                CHECK(refused({id, 1.0}));
            } else {
                CHECK(type == "choice" && !row.at("choices").empty());
                for (const Json& v : row.at("choices")) {
                    if (v.is_number()) taken({id, v.get<double>()}, v);
                    else if (v.is_string()) taken({id, v.get<std::string>()}, v);
                    else if (v.at("id") == "none" || v.at("id") == "kodak_portra_400" || v.at("id") == "kodak_2383") taken({id, v.at("id").get<std::string>()}, v.at("id"));
                }
                CHECK(refused({id, 36.0}));
                CHECK(refused({id, std::string("no such name")}));
                CHECK(refused({id, true}));
            }
        }
    CHECK(seen > 100);
}

void test_refused(const ProfileChoices& profiles) {
    const RenderSettings from = app_default_settings();
    for (const char* id : {"crop_angle", "transform_upright", "transform_vertical", "transform_constrain", "tone_curve", "scene_curve", "edit_grade_shadows",
                           "wb_preset", "paper_grade", "film_development_time", "leak_new", "edit_point_hue", "mask_amount", "grain_seed", "", "nope"}) {
        const ChangedSettings r = change_settings(from, {{id, 0.0}}, kXy, profiles);
        CHECK_EQ(r.problems.size(), size_t(1));
        CHECK(same(r.settings, from));
    }
    // all of them told at once, the good ones not made
    const ChangedSettings r = change_settings(from, {{"exposure_ev", 9.0}, {"grain_blur", 1.0}, {"film", std::string("nope")}, {"crop_angle", 1.0}}, kXy, profiles);
    CHECK_EQ(r.problems.size(), size_t(3));
    CHECK_EQ(r.problems[0], std::string("exposure_ev: allowed -5 to 5"));
    CHECK(same(r.settings, from) && !r.exposure);
    CHECK(change_settings(from, std::vector<SettingChange>(64, {"grain_blur", 1.0}), kXy, profiles).problems.empty());
    const ChangedSettings many = change_settings(from, std::vector<SettingChange>(65, {"grain_blur", 1.0}), kXy, profiles);
    CHECK_EQ(many.problems.size(), size_t(1));
    CHECK(same(many.settings, from));
    CHECK(same(change_settings(from, {}, kXy, profiles).settings, from));
}

void test_picks(const ProfileChoices& profiles) {
    RenderSettings from = app_default_settings();
    from.dir_gamma_samelayer_r = 0.7;
    const ProfileChoice portra = choice(profiles.films, "kodak_portra_400");
    const ProfileChoice paper = choice(profiles.prints, "kodak_2383");
    const auto change = [&](const RenderSettings& s, const std::vector<SettingChange>& v) {
        const ChangedSettings r = change_settings(s, v, kXy, profiles);
        CHECK(r.problems.empty());
        return r.settings;
    };
    const RenderSettings film = film_pick(from, portra, profiles);
    CHECK(same(change(from, {{"film", std::string("kodak_portra_400")}}), film));
    CHECK(film.film == "kodak_portra_400" && !film.dir_gamma_samelayer_r);
    CHECK(same(change(film, {{"film", std::string("none")}}), film_pick(film, ProfileChoice{}, profiles)));
    CHECK(same(change(film, {{"scan_film", true}}), scan_pick(film, true, profiles)));
    CHECK(change(film, {{"scan_film", true}}).invert);
    // a paper: what Panel::pick_stock did itself before (a scanned negative prints again, middle time, grade 2, preset gammas)
    RenderSettings scanned = scan_pick(film, true, profiles);
    scanned.print_development_time = 7, scanned.paper_grade = "4", scanned.dir_gamma_samelayer_r = 0.7;
    RenderSettings want = scanned;
    want.scan_film = want.invert = false;
    want.print = "kodak_2383", want.print_development_time = std::nullopt, want.paper_grade = "2", want.dir_gamma_samelayer_r = std::nullopt;
    CHECK(same(change(scanned, {{"print", std::string("kodak_2383")}}), want));
    CHECK(same(paper_pick(scanned, paper, profiles), want));

    // the film first, then the paper, whatever the order given: neither undoes a slider or the other
    const RenderSettings all = change(from, {{"dir_gamma_samelayer_r", 0.25}, {"print", std::string("kodak_2383")}, {"scan_film", true}, {"film", std::string("kodak_portra_400")}});
    CHECK(all.film == "kodak_portra_400" && all.print == "kodak_2383" && all.scan_film && all.invert && all.dir_gamma_samelayer_r == 0.25);
    // both ends of a hue range moved past the old ones, in either order
    for (const bool lo_first : {true, false}) {
        std::vector<SettingChange> v{{"defringe_purple_lo", 80.0}, {"defringe_purple_hi", 95.0}};
        if (!lo_first) std::swap(v[0], v[1]);
        const RenderSettings d = change(from, v);
        CHECK(d.lens.defringe.purple_lo == 80 && d.lens.defringe.purple_hi == 95);
    }
}

void test_exposure_and_wb(const ProfileChoices& profiles) {
    RenderSettings from = app_default_settings();
    from.auto_exposure = true, from.ae_ev = 1.5;
    CHECK(settings_json(from, kXy).at("exposure_ev") == 1.5);   // the exposure the photo shows
    const ChangedSettings e = change_settings(from, {{"exposure_ev", 0.5}}, kXy, profiles);
    CHECK(e.exposure && e.settings.exposure_ev == 0.5 && e.settings.ae_ev == 0);
    CHECK(!change_settings(from, {{"grain_blur", 0.5}}, kXy, profiles).exposure);

    const double tint = get_value(from, "wb_tint", kXy);   // the as-shot light's
    const ChangedSettings k = change_settings(from, {{"wb_temperature_k", 5000.0}}, kXy, profiles);
    CHECK(k.settings.wb_custom && k.settings.wb_temperature_k == 5000);
    CHECK_NEAR(k.settings.wb_tint, tint, 1e-9);

    const Json as_shot = settings_json(from, std::nullopt);
    for (const char* id : {"wb_temperature_k", "wb_tint", "wb_temp_rel", "wb_tint_rel"}) CHECK(as_shot.at(id) == "as shot");
    CHECK_NEAR(settings_json(from, kXy).at("wb_temperature_k").get<double>(), get_value(from, "wb_temperature_k", kXy), 1e-9);
    const Json custom = settings_json(k.settings, std::nullopt);
    CHECK(custom.at("wb_temperature_k") == 5000.0 && !custom.contains("wb_temp_rel"));
    CHECK(settings_json(k.settings, kXy).contains("wb_temp_rel"));
    CHECK(as_shot.at("film") == "none" && as_shot.at("grain_active").is_boolean() && as_shot.at("mist_family").is_string());
    CHECK(!as_shot.contains("crop_angle") && !as_shot.contains("tone_curve") && !as_shot.contains("grain_seed"));
}

void test_list(const ProfileChoices& profiles) {
    const Json list = setting_list_json(profiles);
    set_language(Lang::Ko);
    CHECK(setting_list_json(profiles).dump() == list.dump());   // the names stay English
    set_language(Lang::En);
    std::set<std::string> ids;
    for (const Json& section : list) {
        CHECK(!section.at("section").get<std::string>().empty());
        for (const Json& row : section.at("settings")) {
            CHECK(ids.insert(row.at("id")).second);
            CHECK(!row.at("name").get<std::string>().empty() && row.contains("default"));
        }
    }
    for (const Section& s : panel_sections())
        for (const Control& c : s.controls) CHECK(ids.contains(std::string(c.id)) == may_change(c));
    const Json exposure = list[1].at("settings")[0];
    CHECK_EQ(exposure.dump(), std::string(R"({"default":0.0,"id":"exposure_ev","max":5.0,"min":-5.0,"name":"Exposure","step":0.05,"type":"number","unit":"EV"})"));
}

}  // namespace

int main() {
    const ProfileChoices profiles = read_profile_choices(list_all_profiles(data_dir()), data_dir());
    test_ranges(profiles);
    test_refused(profiles);
    test_picks(profiles);
    test_exposure_and_wb(profiles);
    test_list(profiles);
    return check_result();
}
