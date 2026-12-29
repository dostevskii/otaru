#include "app/selection.hpp"

#include <algorithm>

namespace otaru::app {

void Selection::click(size_t i) {
    set_ = {i};
    anchor_ = i;
}

void Selection::toggle(size_t i) {
    if (!set_.erase(i)) set_.insert(i);
    anchor_ = i;
}

void Selection::range_to(size_t i) {
    if (!anchor_) return click(i);
    set_.clear();
    for (size_t k = std::min(*anchor_, i); k <= std::max(*anchor_, i); ++k) set_.insert(k);
}

void Selection::select_all(size_t n) {
    set_.clear();
    for (size_t k = 0; k < n; ++k) set_.insert(set_.end(), k);
}

void Selection::clear() {
    set_.clear();
    anchor_.reset();
}

void Selection::resize(size_t n) {
    set_.erase(set_.lower_bound(n), set_.end());
    if (anchor_ && *anchor_ >= n) anchor_.reset();
}

}  // namespace otaru::app
