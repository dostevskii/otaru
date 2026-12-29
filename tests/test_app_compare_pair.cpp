// app_compare_pair: which two photos Compare shows (plan 15b task 3, P15b-R2). Pure.
#include <cstddef>
#include <vector>

#include "app/compare_pair.hpp"
#include "tests/check.hpp"

using namespace otaru::app;
using V = std::vector<size_t>;

int main() {
    const auto is = [](ComparePair p, size_t a, size_t b) { return p.first == a && p.second == b; };
    CHECK(is(compare_pair(10, V{2, 5, 7}, 5), 5, 7));        // two or more picked: the current, the next picked
    CHECK(is(compare_pair(10, V{2, 5}, 5), 5, 2));           // no next picked: the one before
    CHECK(is(compare_pair(10, V{2, 5, 7}, 9), 2, 5));        // the current is not picked: the first picked
    CHECK(is(compare_pair(10, V{}, 3), 3, 4));               // none picked: the current, the next of the source
    CHECK(is(compare_pair(10, V{4}, 3), 3, 4));              // one picked counts as none picked
    CHECK(is(compare_pair(10, V{}, 9), 9, 8));               // the last: the one before
    CHECK(is(compare_pair(1, V{}, 0), 0, kNoPhoto));         // one photo: one side
    CHECK(is(compare_pair(0, V{}, kNoPhoto), kNoPhoto, kNoPhoto));
    CHECK(is(compare_pair(5, V{}, 99), 0, 1));               // a current outside the source: the first
    return 0;
}
