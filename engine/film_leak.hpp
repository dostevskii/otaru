#pragma once
// Light leaks (spec item 133, owner 2026-12-29: random leaks made from how real ones come about). A leak is light that reached the film past
// the lens: through a worn seal, the cassette's slit, an opened back, the holes of the film wound over it. What it does follows from
// where it fell and from which side: from the front it meets the blue layer first and prints near white, from the back it comes
// through the base, the antihalation layer and the red layer first and prints red, then orange, yellow and white as it gets stronger.
// CPU only: a field in stops, which film_light.comp adds to the film's exposure. Measured on real scans: docs/2026-12-29-light-leak-research.md.
#include "engine/colormath.hpp"
#include "engine/film_marks.hpp"
#include "engine/profile.hpp"

#include <vector>

namespace otaru {

constexpr float kLeakDark = -14;   // film_light.comp's: at or below it there is no light

// The leak's light over the picture, w x h points row by row, two floats each: from the front and from the back, in stops over an
// 18 % grey (the back's as it reaches the red layer).
struct LeakField {
    int w = 0, h = 0;
    std::vector<float> ev;
};
// Deterministic from leak.kind, leak.size and leak.seed ("auto": the seed picks the kind); leak.amount is not in it. aspect: the picture's
// width / height; film_mm: the frame's long side, 36 mm film below 50, roll film (no holes) above; turn: the clockwise quarter turns from
// the film's frame to the picture. Lengths are millimetres of film.
LeakField leak_field(const LeakSettings& leak, double aspect, double film_mm, int turn);
// The kind "auto" picks (tests).
std::string leak_kind_of(const LeakSettings& leak, double film_mm);

// What is left in each layer of light from the back, red = 1 on a film with an antihalation layer; one value for the three lanes of a BW film.
Vec3 leak_back_rgb(const Profile& film, const LeakSettings& leak);

}  // namespace otaru
