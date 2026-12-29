#pragma once
// The film and paper cards (plan 11 task 7, P11-R11): what a card renders, its key, and the UI's memory cache of card
// pictures. The GPU thread renders a card as a JobKind::Card on its own pipeline (render_thread.hpp). Pure: no window.
#include <QImage>

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "app/controls.hpp"
#include "display/canvas.hpp"
#include "engine/settings.hpp"

namespace otaru::app {

// the card pipeline's input, long side (spec 7 "필름·인화지 고르기")
inline constexpr int kCardLongSide = 800;

// Both: the photo's settings with that stock, the Tone Curve identity (CurveSet{}), no edit layer and no masks (P24-R10); ae_ev is left to the caller
// (meter_ae for the card's film when photo.auto_exposure).
// A film card: film_pick's film, paper and scan_film (the recommended paper, P11-R12).
RenderSettings film_card_settings(const RenderSettings& photo, const ProfileChoice& film, const ProfileChoices& p);
// A paper card: the photo's film on that paper, scan_film off, the DIR gammas unset (a paper chosen, P11-R23).
RenderSettings paper_card_settings(const RenderSettings& photo, const std::string& print);
// The canvas view that fills a cw x ch card with a w x h render: the photo's middle, the longer side cropped (as
// SpektraLab's scaledToFill); the whole render when the aspects agree.
display::CanvasView card_view(int w, int h, int cw, int ch);
// FNV-1a 64 of photo_key's 8 bytes (little-endian) and render_settings_json(card).dump().
uint64_t card_key(uint64_t photo_key, const RenderSettings& card);

// The card pictures by card_key, least recently used dropped beyond n. UI thread.
class CardCache {
public:
    explicit CardCache(size_t n = 256) : n_(n) {}
    const QImage* find(uint64_t key);   // nullptr when not held; valid until the next find or put
    void put(uint64_t key, QImage img);
    size_t size() const { return items_.size(); }
    void clear() { items_.clear(); }

private:
    size_t n_;
    std::vector<std::pair<uint64_t, QImage>> items_;   // oldest use first; ponytail: linear scan, n is 256
};

}  // namespace otaru::app
