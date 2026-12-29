#include "app/photo_sort.hpp"
#include "app/save_file.hpp"

#include <algorithm>

#include <nlohmann/json.hpp>

namespace otaru::app {

namespace {
using Json = nlohmann::ordered_json;   // the keys in the order written: version first
}

std::vector<PhotoRef> sorted_photos(const std::vector<PhotoRef>& base, SortSpec spec,
                                    const std::function<int64_t(const PhotoRef&)>& taken_ms_of) {
    std::vector<PhotoRef> out = base;
    if (spec.key == SortKey::Name) {
        if (spec.desc) std::ranges::reverse(out);
        return out;
    }
    std::vector<std::pair<int64_t, size_t>> order;   // (time, number in base) of the photos with a time
    std::vector<size_t> missing;
    order.reserve(base.size());
    for (size_t i = 0; i < base.size(); ++i) {
        const int64_t t = taken_ms_of(base[i]);
        if (t < 0) missing.push_back(i);
        else order.emplace_back(t, i);
    }
    // the number breaks a tie: base order in both directions
    std::ranges::sort(order, [desc = spec.desc](const auto& a, const auto& b) {
        return a.first != b.first ? (desc ? a.first > b.first : a.first < b.first) : a.second < b.second;
    });
    out.clear();
    for (const auto& [t, i] : order) out.push_back(base[i]);
    for (const size_t i : missing) out.push_back(base[i]);
    return out;
}

SortSpec SortBook::for_source(const std::string& key) const {
    const auto it = by_source.find(key);
    return it == by_source.end() ? SortSpec{} : it->second;
}

void SortBook::remember(const std::string& key, SortSpec s) {
    if (s == SortSpec{}) by_source.erase(key);
    else by_source[key] = s;
}

SortBook::Read SortBook::parse(std::string_view text, SortBook& out) {
    out = {};
    const Json j = Json::parse(shallow_json(text), nullptr, false);   // invalid: discarded, not an object
    const auto version = j.is_object() ? j.find("version") : j.end();
    if (!j.is_object() || version == j.end() || !version->is_number_integer() || *version < 1) return Read::Broken;
    if (const auto it = j.find("by_source"); it != j.end() && it->is_object())
        for (const auto& [key, value] : it->items()) {
            if (!value.is_object()) continue;
            const auto word = value.find("sort");
            if (word == value.end() || !word->is_string()) continue;
            SortSpec s;
            if (word->get_ref<const std::string&>() == "time") s.key = SortKey::Time;
            else if (word->get_ref<const std::string&>() != "name") continue;   // a sort word this OTARU does not know
            if (const auto d = value.find("desc"); d != value.end() && d->is_boolean()) s.desc = d->get<bool>();
            if (s != SortSpec{}) out.by_source[key] = s;
        }
    return *version > kViewVersion ? Read::Newer : Read::Ok;
}

std::string SortBook::dump() const {
    Json sources = Json::object();
    for (const auto& [key, s] : by_source)
        sources[key] = Json{{"sort", s.key == SortKey::Time ? "time" : "name"}, {"desc", s.desc}};
    return Json{{"version", kViewVersion}, {"by_source", std::move(sources)}}.dump();
}

}  // namespace otaru::app
