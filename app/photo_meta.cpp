#include "app/photo_meta.hpp"

namespace otaru::app {

bool valid(const PhotoMeta& m) {
    return m.rating >= 0 && m.rating <= 5 && uint8_t(m.flag) <= uint8_t(Flag::Reject) && uint8_t(m.label) <= uint8_t(Label::Purple);
}

PhotoMeta apply(const PhotoMeta& m, const MetaChange& c) {
    PhotoMeta out = m;
    if (c.rating) out.rating = *c.rating;
    if (c.flag) out.flag = *c.flag;
    if (c.label) out.label = (*c.label == m.label) ? Label::None : *c.label;
    return out;
}

std::string_view control_of(const MetaChange& c) {
    if (c.rating) return "rating";
    if (c.flag) return "flag";
    if (c.label) return "label";
    return {};
}

}  // namespace otaru::app
