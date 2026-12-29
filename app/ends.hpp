#pragma once
// P8-R32 (owner check S1): the print's own white and black ends for the clipping triangles (otaru_app_core: it uses
// the engine, no window).
#include <optional>

#include "app/scopes.hpp"
#include "engine/colormath.hpp"
#include "engine/pipeline.hpp"
#include "engine/settings.hpp"

namespace otaru::app {

// 2^34: an ACES value past the film's shoulder — checked in app_ends only (pre-flight 3 F60; 2^34 and 2^38 give the
// same white within 1e-4), not for every film: Portra 400 -> Portra Endura, Vision3 250D -> 2383, Portra 800 -> Ultra
// Endura and Provia 100F scan_film, each at exposure_ev -5, 0, +5 and film_exposure_ev -20, 0, +20. 2^30 fell short
// for Provia 100F at film_exposure_ev -20 (0.00115).
inline constexpr float kEndsBright = 17179869184.0f;
// p configured with s less its spatial effects, grain and marks (spatial_effects = grain_active = false, marks = {}:
// P15-R8, a border would cover the 2x1 picture, the leak and the stamp are not the print's ends) and with its glare
// at its mean (glare_roughness = 0; stochastic_effects as s has it, scan_film has no glare; Task 20 fix round 1: the
// half-bin windows sit on the screen's mean black), its input the 2 x 1 ACES picture {dark, dark, dark}, {bright,
// bright, bright} (as_shot; the scene gain the screen's, s.ae_ev included when s.auto_exposure, P11-R8), rendered and
// read back, each value clamped to 0..1. p is a Pipeline of its own (it
// holds nothing of the screen's). dark: pre-flight 3 F50.
// The highlight boost (boost_ev) survives and takes this picture's maximum as its reference, not the photo's; that
// moves neither end: its curve is y = x up to its onset (the dark input stays) and y >= x above (the bright one stays
// past the shoulder). app_ends (e) measures the same ends with boost_ev 3 for the four pairs, and the app has no boost
// control (Task 20 ruling).
ScopeEnds measure_ends(Pipeline& p, const RenderSettings& s, std::optional<Vec2> as_shot, float bright = kEndsBright,
                       float dark = 0);

}  // namespace otaru::app
