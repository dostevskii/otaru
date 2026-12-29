#include "check.hpp"
#include <span>
#include <array>
int main() {
    CHECK(__cplusplus >= 202002L);
    CHECK_EQ(sizeof(void*), 8u);
    std::array<int, 3> a{1, 2, 3};
    std::span<const int> s(a);
    CHECK_EQ(s.size(), 3u);
    return check_result();
}
