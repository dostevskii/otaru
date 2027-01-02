#pragma once
// Light before the film (plan 15 task 4, P15-R7): the date stamp (and the light leak of film_leak.hpp) as light added to the
// linear film exposure. CPU pure functions; film_light.comp sums them on the GPU (Pipeline::expose, after the highlight boost).
// The constants are first values (no oracle): the owner tunes them after the first look.
#include "engine/colormath.hpp"
#include "engine/film_marks.hpp"
#include "engine/precompute/filming.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace otaru {

// The date stamp (owner 2026-12-29): the digits, size, margins and light of four real cameras, measured on film scans
// (docs/2026-12-29-date-stamp-research.md). Lengths in digit heights, margins and the height in shares of the shorter side.
struct StampCamera {
    std::string_view id;
    double height;          // of a digit
    double right, bottom;   // from the picture's edges to the text
    double cell, pitch;     // a digit's width, and from one digit to the next
    double gap1, gap2;      // more at the text's first and second space
    double apostrophe;      // the room of the ' before a digit
    double grow;            // every stroke's edge moved out by this (measured through the film: in = below 0)
    double blur;            // the light's spread before the film's own (a Gaussian's sigma)
    double glow, reach;     // the share of the light that spreads far, and that Gaussian's sigma
    double ghost;           // light through a segment that is off
    double ev;              // its light against the T2's at the same Brightness
    std::array<double, 2> xy;   // the light's chromaticity
};
const StampCamera& stamp_camera(std::string_view id);   // std::invalid_argument for a name not in film_marks.hpp's list

// The light (0..1) of `text` in that camera's digits, row-major w x h (h = digit_height_px, at least 1). Draws 0-9 and
// '; _ is an empty cell (the camera leaves a one-digit month's tens dark), a space the gap between the groups; any other
// character is an empty cell. w = h = 0 for an empty text. The blur and the top of the ' lie in `pad` pixels around the digits' box.
struct StampMask {
    int w = 0, h = 0, pad = 0;   // w and h with the pad on both sides
    std::vector<float> a;
};
StampMask stamp_mask(const StampCamera& cam, std::string_view text, int digit_height_px);
// The text turned with the picture: `turn` clockwise quarter turns (1: reads downwards, 3: upwards).
StampMask turned(const StampMask& m, int turn);
// The quarter turns the stamp is drawn with (owner 2027-01-01: a date back prints in one place of the film, so a photo has only two). "camera": a
// landscape photo's date is upright at the lower right (0), a portrait one's reads upwards at the upper right (3). "flip", the camera upside down: upside
// down at the upper left (2), downwards at the lower left (1). Of photo_turn only whether the photo is a portrait one counts, not which way it was turned.
int stamp_turn(const StampSettings& s, int photo_turn);
// The bits of the seven segments a..g (bit 0 = a, the top; then clockwise b, c, d, e, f; bit 6 = g, the middle) of a
// character; 0 for anything that is not 0-9.
uint8_t stamp_segments(char c);
// Whether dot (column 0..4, row 0..6) of a digit is lit; nikon: the AF600's 1 has a foot and a head, the other's is a bar.
bool stamp_dot(char c, int column, int row, bool nikon);
// A pixel (x, y) of stamp_mask(cam, text, digit_height_px) in the middle of segment `seg` (0..6) of the first character's
// cell, an LCD camera's (tests).
std::pair<int, int> stamp_segment_probe(const StampCamera& cam, int digit_height_px, int seg);

// "yy_mm_dd" -> "'26 11 29", "dd_mm_yy" -> "29 11 '26", "yyyy_mm_dd" -> "2026 11 29"; a one-digit month or day has _ before
// it, as the cameras leave that place dark; "" for an invalid date (year 1..9999, month 1..12, day within the month) or an
// unknown format.
std::string stamp_text(std::string_view format, int year, int month, int day);

// A light of chromaticity xy through the film's own sensitivity (f.tc_lut there), normalised so G = 1; a BW film's three lanes are
// equal.
Vec3 film_light_rgb(const FilmingConstants& f, std::array<double, 2> xy);
// G of the film raw of a ProPhoto 18 % grey through f (expose.comp at gain 1): the light's unit, so "stops over an 18 %
// grey" means the same on every film.
double film_grey_raw(const FilmingConstants& f);

// The digit height of the stamp on a w x h picture: max(3, round(cam.height * size * min(w, h))) pixels.
int stamp_digit_height(const StampCamera& cam, int w, int h, double size);
// The top-left corner of the mask m (as drawn, turned by `turn`), its pad included, in `inner`: the camera's margins from the
// edges, on a turned photo from the edges the film's right and bottom became. May be
// negative or past the picture (the pass clips). inner: the whole picture (a border goes around it).
std::pair<int, int> stamp_origin(const Rect& inner, const StampMask& m, const StampCamera& cam, int turn);

}  // namespace otaru
