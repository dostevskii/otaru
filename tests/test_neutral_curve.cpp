// neutral_curve (film None tone curve, plan film-none task 1, P-N6): the ends, monotone, the fitted mid grey.
#include <cmath>
#include <cstdio>

#include "check.hpp"
#include "engine/neutral_curve.hpp"

using namespace otaru::neutral;

static double srgb(double l) { return l <= 0.0031308 ? 12.92 * l : 1.055 * std::pow(l, 1 / 2.4) - 0.055; }

int main() {
    CHECK(tone(0) == 0);
    CHECK(tone(-1) == 0);
    CHECK(tone(w) == 1);
    CHECK(tone(100) == 1);
    bool mono = true;
    for (int i = 1; i <= 1024; ++i)
        if (tone(w * i / 1024) < tone(w * (i - 1) / 1024)) mono = false;
    CHECK(mono);
    // The fit's numbers (tools/fit_neutral_curve.cpp, 2026-11-26): 0.18 -> sRGB 0.65857 (the plan's 0.42-0.52 is not met,
    // see the research doc), +2 stops 0.91048, +4 stops 0.98191.
    const double mid = srgb(tone(0.18));
    std::printf("tone(0.18) -> sRGB %.5f, +2 stops %.5f, +4 stops %.5f\n", mid, srgb(tone(0.72)), srgb(tone(2.88)));
    CHECK(std::abs(mid - 0.65857) < 1e-4);
    CHECK(std::abs(srgb(tone(0.72)) - 0.91048) < 1e-4);
    CHECK(std::abs(srgb(tone(2.88)) - 0.98191) < 1e-4);
    // a picture file's light: tone_of_light undoes light exactly, light stays below a RAW's top, monotone, mid grey about a stop down
    CHECK(light(0) == 0 && light(-1) == 0 && tone_of_light(-1) == 0 && tone_of_light(1) == 1 && tone_of_light(9) == 1);
    double worst = 0;
    mono = true;
    for (int i = 0; i <= 65535; ++i) {
        const double y = i / 65535.0;
        worst = std::max(worst, std::abs(tone_of_light(light(y)) - y));
        if (i && !(light(y) > light((i - 1) / 65535.0))) mono = false;
    }
    std::printf("light: round trip %.2e, light(0.18) %.5f, light(1) %.5f\n", worst, light(0.18), light(1));
    CHECK(mono && worst < 1e-9 && light(1) < 1 && light(1) > 0.99);
    CHECK(light(0.18) > 0.08 && light(0.18) < 0.095);
    return check_result();
}
