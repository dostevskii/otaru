#include "app/compare_pair.hpp"

#include <algorithm>

namespace otaru::app {

ComparePair compare_pair(size_t n, const std::vector<size_t>& picked_in, size_t current) {
    if (n == 0) return {};
    std::vector<size_t> picked;
    for (const size_t i : picked_in)
        if (i < n) picked.push_back(i);
    if (picked.size() >= 2) {
        const auto at = std::find(picked.begin(), picked.end(), current);
        const size_t k = at == picked.end() ? 0 : size_t(at - picked.begin());
        return {picked[k], k + 1 < picked.size() ? picked[k + 1] : picked[k - 1]};
    }
    const size_t first = current < n ? current : 0;
    if (n == 1) return {first, npos};
    return {first, first + 1 < n ? first + 1 : first - 1};
}

}  // namespace otaru::app
