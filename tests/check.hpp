#pragma once
// Minimal test harness. Failures are counted; check_result() returns the exit code.
#include <cmath>
#include <iostream>

inline int& check_failures() {
    static int n = 0;
    return n;
}

inline int check_result() { return check_failures() == 0 ? 0 : 1; }

// The bits recorded in the tests are those of the owner's Windows PC: its graphics card, its driver, its C library. On another system they are
// printed, not checked; there the comparison with the original (tests against the oracle) says whether the picture is right.
#ifdef _WIN32
inline constexpr bool kRecordedHere = true;
#else
inline constexpr bool kRecordedHere = false;
#endif

// Variadic so expressions with top-level commas (e.g. braced init lists) pass through.
#define CHECK(...)                                                              \
    do {                                                                        \
        if (!(__VA_ARGS__)) {                                                   \
            std::cerr << __FILE__ << ':' << __LINE__                            \
                      << ": CHECK failed: " #__VA_ARGS__ << std::endl;          \
            ++check_failures();                                                 \
        }                                                                       \
    } while (0)

#define CHECK_EQ(a, b)                                                          \
    do {                                                                        \
        const auto& check_a_ = (a);                                             \
        const auto& check_b_ = (b);                                             \
        if (!(check_a_ == check_b_)) {                                          \
            std::cerr << __FILE__ << ':' << __LINE__ << ": CHECK_EQ failed: "   \
                      << #a " == " #b << " (" << check_a_ << " vs " << check_b_ \
                      << ")" << std::endl;                                      \
            ++check_failures();                                                 \
        }                                                                       \
    } while (0)

#define CHECK_NEAR(a, b, tol)                                                   \
    do {                                                                        \
        const auto check_a_ = (a);                                              \
        const auto check_b_ = (b);                                              \
        const auto check_t_ = (tol);                                            \
        if (!(std::abs(check_a_ - check_b_) <= check_t_)) {                     \
            std::cerr << __FILE__ << ':' << __LINE__ << ": CHECK_NEAR failed: " \
                      << #a " ~ " #b << " (" << check_a_ << " vs " << check_b_  \
                      << ", tol " << check_t_ << ")" << std::endl;              \
            ++check_failures();                                                 \
        }                                                                       \
    } while (0)
