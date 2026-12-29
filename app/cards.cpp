#include "app/cards.hpp"

#include <algorithm>

#include "app/library.hpp"
#include "engine/settings_json.hpp"

namespace otaru::app {

RenderSettings film_card_settings(const RenderSettings& photo, const ProfileChoice& film, const ProfileChoices& p) {
    RenderSettings s = film_pick(photo, film, p);
    s.tone_curve = CurveSet{};
    s.edit = {};
    s.masks = {};   // P24-R10: as the edit layer
    return s;
}

RenderSettings paper_card_settings(const RenderSettings& photo, const std::string& print) {
    RenderSettings s = photo;
    s.print = print;
    s.print_development_time = std::nullopt;   // the paper's own middle time, as the press would set it (P13-R10)
    s.paper_grade = "2";                       // a new paper starts at grade 2 (P13b-R7)
    s.scan_film = false;
    s.invert = false;   // plan 29 task 4: the paper prints
    reset_dir_gammas(s);
    s.tone_curve = CurveSet{};
    s.edit = {};
    s.masks = {};   // P24-R10: as the edit layer
    return s;
}

display::CanvasView card_view(int w, int h, int cw, int ch) {
    const double scale = std::min(double(w) / cw, double(h) / ch);
    return {scale, (w - cw * scale) / 2, (h - ch * scale) / 2};
}

uint64_t card_key(uint64_t photo_key, const RenderSettings& card) {
    std::string bytes(8, '\0');
    for (int i = 0; i < 8; ++i) bytes[size_t(i)] = char(photo_key >> (8 * i));
    nlohmann::json j = render_settings_json(card);
    if (card.geometry.identity()) j.erase("geometry");   // plan 15c task 3: left out, so a key made before the crop stays valid
    return fnv1a64(bytes + j.dump());
}

const QImage* CardCache::find(uint64_t key) {
    const auto it = std::find_if(items_.begin(), items_.end(), [&](const auto& i) { return i.first == key; });
    if (it == items_.end()) return nullptr;
    std::rotate(it, it + 1, items_.end());   // now the most recent
    return &items_.back().second;
}

void CardCache::put(uint64_t key, QImage img) {
    std::erase_if(items_, [&](const auto& i) { return i.first == key; });
    if (items_.size() >= n_ && !items_.empty()) items_.erase(items_.begin());
    items_.emplace_back(key, std::move(img));
}

}  // namespace otaru::app
