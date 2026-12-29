#pragma once
// Which two photos Compare shows (plan 15b task 3, P15b-R2). Pure, no Qt.
#include <cstddef>
#include <vector>

namespace otaru::app {

inline constexpr size_t npos = size_t(-1);   // "no photo": an index that is none
inline constexpr size_t kNoPhoto = npos;

// Indices into the source. picked: the picked indices in source order; current: the current index (or npos). second == npos: none.
//   two or more picked: first = the current when it is picked, else the first picked; second = the next picked, else the picked one before;
//   fewer: first = the current (a current outside the source: photo 0), second = the next of the source, else the one before.
//   one photo in the source: second is npos; none: both.
struct ComparePair {
    size_t first = npos, second = npos;
};
ComparePair compare_pair(size_t source_size, const std::vector<size_t>& picked, size_t current);

}  // namespace otaru::app
