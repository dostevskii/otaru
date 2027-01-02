#pragma once
// The two photos Compare shows. Pure, no Qt.
#include <cstddef>

namespace otaru::app {

inline constexpr size_t npos = size_t(-1);   // "no photo": an index that is none
inline constexpr size_t kNoPhoto = npos;

// Indices into the source. first: the reference on the left (npos: none, or one the source does not show); second: the current photo on the right.
struct ComparePair {
    size_t first = npos, second = npos;
};

}  // namespace otaru::app
