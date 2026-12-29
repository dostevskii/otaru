#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <type_traits>
#include <vector>

namespace otaru {

// engine/code_value.hpp (plan 17c, P17c-R2)
// A RAW's 16-bit output code as its ACES2065-1 float: the expression decode_as_shot used up to plan 17b, bit for bit. Every CPU
// reader of raw::LinearImage::codes and the GPU's table (widen.comp) use it; nothing else divides by 65535.
inline float code_value(uint16_t c) { return float(c) / 65535.0f; }

// One sample as the code readers' templates read it (P17c-R5): a code as code_value, any other sample type as it is. So a
// reader's float instance is the code it had before, and its code instance reads exactly the floats of code_value.
template <class T>
auto sample_value(T v) {
    if constexpr (std::is_same_v<T, uint16_t>) return code_value(v);
    else return v;
}

// engine/code_value.hpp (plan 17d, P17d-R3, R4)
// A picture file's codes to ACES2065-1 (P17-R3; raw::input_transform makes it): a table code -> linear per channel, then a 3x3.
struct PictureTransform {
    std::array<std::vector<float>, 3> lut;   // 2^bits entries each
    std::array<double, 9> to_aces{};         // linear RGB -> ACES2065-1, row-major
};

// Channel c (0..2) of the picture pixel whose three codes start at p: the expression raw::to_aces had up to plan 17c, bit for bit
// (a code above the table's top reads the top entry). Every reader of a picture's codes uses it; nothing else converts them.
template <class T>   // uint8_t or uint16_t
float picture_value(const PictureTransform& t, const T* p, int c) {
    static_assert(std::is_same_v<T, uint8_t> || std::is_same_v<T, uint16_t>, "a picture's codes are uint8_t or uint16_t");
    const std::array<double, 9>& m = t.to_aces;
    const size_t top = t.lut[0].size() - 1, k = size_t(c);
    const double r = t.lut[0][std::min<size_t>(p[0], top)], g = t.lut[1][std::min<size_t>(p[1], top)],
                 b = t.lut[2][std::min<size_t>(p[2], top)];
    return float(m[3 * k] * r + m[3 * k + 1] * g + m[3 * k + 2] * b);
}

// The samples of an image as the readers read them. picture null: float as is, uint16_t code_value (a RAW), uint8_t as is;
// picture set: sample i is picture_value(*picture, px.data() + i - i % 3, i % 3).
template <class T>
struct Samples {
    std::span<const T> px;
    const PictureTransform* picture = nullptr;
    float operator[](size_t i) const {
        if constexpr (!std::is_floating_point_v<T>)
            if (picture) return picture_value(*picture, px.data() + (i - i % 3), int(i % 3));
        return float(sample_value(px[i]));
    }
    size_t size() const { return px.size(); }
};

}  // namespace otaru
