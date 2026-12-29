#pragma once
// Photo info (plan 14b task 5, P14b-R9, R10): the star rating, the flag and the color label of a photo. Kept on every History step
// like the settings (so undo and redo go through the same steps), never part of RenderSettings: a render does not see it, and it
// never carries auto_exposure or ae_ev. Pure, no Qt.
#include <cstdint>
#include <optional>
#include <string_view>

namespace otaru::app {

enum class Flag : uint8_t { None, Pick, Reject };
enum class Label : uint8_t { None, Red, Yellow, Green, Blue, Purple };

struct PhotoMeta {
    int rating = 0;   // 0 (none) to 5
    Flag flag = Flag::None;
    Label label = Label::None;
    friend bool operator==(const PhotoMeta&, const PhotoMeta&) = default;
};

bool valid(const PhotoMeta& m);   // rating 0..5, the enums in range

// What a key or a menu item asks for; the fields it does not mention stay as they are.
struct MetaChange {
    std::optional<int> rating;
    std::optional<Flag> flag;
    std::optional<Label> label;
};

// m with c applied. Nothing is clamped (the UI builds valid changes). A label asked for that m already has clears it; Label::None
// clears it too.
PhotoMeta apply(const PhotoMeta& m, const MetaChange& c);
// The History control id of c: "rating", "flag" or "label" (the first of them c sets); "" when c sets nothing.
std::string_view control_of(const MetaChange& c);

}  // namespace otaru::app
