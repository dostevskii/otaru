// app_selection: the film strip's selection rules (plan 14 task 4, P14-R8). Pure.
#include <cstddef>
#include <vector>

#include "app/selection.hpp"
#include "tests/check.hpp"

using namespace otaru::app;
using V = std::vector<size_t>;

int main() {
    Selection s;
    CHECK(s.count() == 0 && s.indices().empty() && !s.contains(0));

    s.click(4);   // plain: {i}, anchor i
    CHECK(s.indices() == V{4} && s.contains(4) && !s.contains(3));
    s.click(7);
    CHECK(s.indices() == V{7});

    s.toggle(2);   // adds, anchor moves
    CHECK(s.indices() == V({2, 7}) && s.count() == 2);
    s.toggle(7);   // removes, anchor 7
    CHECK(s.indices() == V{2});
    s.toggle(7);
    CHECK(s.indices() == V({2, 7}));

    s.click(5);   // anchor 5
    s.range_to(2);   // either direction, inclusive, replaces
    CHECK(s.indices() == V({2, 3, 4, 5}));
    s.range_to(9);   // anchor stays 5
    CHECK(s.indices() == V({5, 6, 7, 8, 9}));
    s.range_to(5);
    CHECK(s.indices() == V{5});

    Selection n;   // no anchor
    n.range_to(3);
    CHECK(n.indices() == V{3});
    n.range_to(1);   // that range_to made 3 the anchor
    CHECK(n.indices() == V({1, 2, 3}));

    Selection a;
    a.select_all(0);
    CHECK(a.count() == 0);
    a.select_all(5);
    CHECK(a.indices() == V({0, 1, 2, 3, 4}));
    a.resize(3);   // indices >= n drop
    CHECK(a.indices() == V({0, 1, 2}) && !a.contains(3));
    a.click(2);
    a.resize(2);   // the anchor dropped with it
    CHECK(a.count() == 0);
    a.range_to(1);
    CHECK(a.indices() == V{1});
    a.clear();
    CHECK(a.count() == 0 && a.indices().empty());

    Selection t;   // ascending whatever the order of adding
    for (size_t i : {9, 1, 5, 3}) t.toggle(i);
    CHECK(t.indices() == V({1, 3, 5, 9}));
    return check_result();
}
