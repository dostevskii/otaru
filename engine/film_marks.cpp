#include "engine/film_marks.hpp"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <stdexcept>
#include <string_view>

#include "engine/settings_json.hpp"

namespace otaru {
namespace {

using Json = nlohmann::json;

[[noreturn]] void bad(std::string_view group, std::string_view key, const char* why) {
    throw std::invalid_argument("marks." + std::string(group) + "." + std::string(key) + ": " + why);
}
void check_in(double v, double lo, double hi, std::string_view group, std::string_view key) {
    if (!std::isfinite(v)) bad(group, key, "not a finite number");
    if (v < lo || v > hi) bad(group, key, "out of range");
}
void check_name(const std::string& v, std::initializer_list<const char*> names, std::string_view group, std::string_view key) {
    if (std::none_of(names.begin(), names.end(), [&](const char* n) { return v == n; })) bad(group, key, "not one of the names");
}

// o has exactly `keys`; else std::runtime_error("<at>: no \"k\"" or "<at>: unknown key \"k\"").
void exact_keys(const Json& o, std::initializer_list<const char*> keys, const std::string& at) {
    if (!o.is_object()) throw std::runtime_error(at + ": not an object");
    for (const char* k : keys)
        if (!o.contains(k)) throw std::runtime_error(at + ": no \"" + k + "\"");
    for (const auto& [k, v] : o.items())
        if (std::none_of(keys.begin(), keys.end(), [&](const char* x) { return k == x; }))
            throw std::runtime_error(at + ": unknown key \"" + k + "\"");
}

double number_at(const Json& o, const char* key, const std::string& at) {
    const Json& v = o.at(key);
    if (!v.is_number()) throw std::runtime_error(at + "." + key + ": not a number");
    return v.get<double>();
}
std::string text_at(const Json& o, const char* key, const std::string& at) {
    const Json& v = o.at(key);
    if (!v.is_string()) throw std::runtime_error(at + "." + key + ": not text");
    return v.get<std::string>();
}
bool flag_at(const Json& o, const char* key, const std::string& at) {
    const Json& v = o.at(key);
    if (!v.is_boolean()) throw std::runtime_error(at + "." + key + ": not true or false");
    return v.get<bool>();
}

}  // namespace

void check_film_marks(const FilmMarks& m) {
    check_name(m.border.style, {"none", "black", "white", "film35", "film", "film120", "slide"}, "border", "style");
    check_in(m.border.width, 0.01, 0.15, "border", "width");
    check_name(m.stamp.format, {"yy_mm_dd", "dd_mm_yy", "yyyy_mm_dd"}, "stamp", "format");
    check_name(m.stamp.camera, {"contax_t2", "bigmini_f", "af600_qd", "natura_classica"}, "stamp", "camera");
    check_name(m.stamp.corner, {"camera", "br", "bl", "tr", "tl"}, "stamp", "corner");
    check_in(m.stamp.size, 0.5, 3, "stamp", "size");
    check_in(m.stamp.ev, -2, 8, "stamp", "ev");
    check_name(m.leak.kind, {"auto", "roll_end", "bands", "wash", "holes", "edge", "streaks", "window", "front"}, "leak", "kind");
    check_in(m.leak.amount, 0, 4, "leak", "amount");
    check_in(m.leak.size, 0.3, 3, "leak", "size");
}

Json film_marks_json(const FilmMarks& m) {
    return {{"border", {{"style", m.border.style}, {"width", m.border.width}}},
            {"stamp",
             {{"active", m.stamp.active}, {"format", m.stamp.format}, {"camera", m.stamp.camera}, {"corner", m.stamp.corner},
              {"size", m.stamp.size}, {"ev", m.stamp.ev}}},
            {"leak",
             {{"active", m.leak.active}, {"kind", m.leak.kind}, {"amount", m.leak.amount}, {"size", m.leak.size},
              {"seed", m.leak.seed}}}};
}

FilmMarks film_marks_from(const Json& j, const std::string& where) {
    const std::string at = where + ": marks";
    exact_keys(j, {"border", "stamp", "leak"}, at);
    FilmMarks m;
    {
        const Json& o = j.at("border");
        const std::string a = at + ".border";
        exact_keys(o, {"style", "width"}, a);
        m.border.style = text_at(o, "style", a);
        m.border.width = number_at(o, "width", a);
    }
    {
        Json o = j.at("stamp");
        const std::string a = at + ".stamp";
        if (o.is_object() && !o.contains("camera")) {   // written before the cameras: the default one, with its place and brightness for the old defaults
            o["camera"] = m.stamp.camera;
            if (o.contains("corner") && o["corner"] == "br") o["corner"] = m.stamp.corner;
            if (o.contains("ev") && o["ev"] == 3.5) o["ev"] = m.stamp.ev;   // the old default brightness
        }
        exact_keys(o, {"active", "format", "camera", "corner", "size", "ev"}, a);
        m.stamp.active = flag_at(o, "active", a);
        m.stamp.format = text_at(o, "format", a);
        m.stamp.camera = text_at(o, "camera", a);
        m.stamp.corner = text_at(o, "corner", a);
        m.stamp.size = number_at(o, "size", a);
        m.stamp.ev = number_at(o, "ev", a);
    }
    {
        Json o = j.at("leak");
        const std::string a = at + ".leak";
        if (o.is_object() && !o.contains("kind") && o.erase("edge")) o["kind"] = m.leak.kind;   // written before the leaks of spec item 133
        exact_keys(o, {"active", "kind", "amount", "size", "seed"}, a);
        m.leak.active = flag_at(o, "active", a);
        m.leak.kind = text_at(o, "kind", a);
        m.leak.amount = number_at(o, "amount", a);
        m.leak.size = number_at(o, "size", a);
        const Json seed = o.at("seed");   // an integer 0..2^32-1 only, as grain_seed
        if (!seed.is_number_integer() || seed.get<double>() < 0 || seed.get<double>() > 4294967295.0)
            throw std::runtime_error(a + ".seed: must be an integer 0..4294967295");
        m.leak.seed = seed.get<uint32_t>();
    }
    try {
        check_film_marks(m);
    } catch (const std::invalid_argument& ex) {
        throw std::runtime_error(where + ": " + ex.what());
    }
    return m;
}

}  // namespace otaru
