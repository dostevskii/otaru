#pragma once
// The strip's selection (plan 14 task 4, P14-R8, Lightroom's rules). No Qt, UI thread only.
#include <cstddef>
#include <optional>
#include <set>
#include <vector>

namespace otaru::app {

class Selection {
public:
    void click(size_t i);     // plain: {i}, anchor i
    void toggle(size_t i);    // Ctrl: i in or out, anchor i
    void range_to(size_t i);  // Shift: anchor..i (inclusive, either direction) replaces the selection, the anchor kept; no anchor: as click
    void select_all(size_t n);
    void clear();
    std::optional<size_t> anchor() const { return anchor_; }
    void restore(const std::vector<size_t>& indices, std::optional<size_t> anchor) {   // as it was carried over a changed list
        set_ = {indices.begin(), indices.end()};
        anchor_ = anchor;
    }
    void resize(size_t n);    // n photos: indices >= n drop, and the anchor with them
    bool contains(size_t i) const { return set_.contains(i); }
    size_t count() const { return set_.size(); }
    std::vector<size_t> indices() const { return {set_.begin(), set_.end()}; }   // ascending

private:
    std::set<size_t> set_;
    std::optional<size_t> anchor_;
};

}  // namespace otaru::app
