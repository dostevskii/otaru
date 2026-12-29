#pragma once
// engine/lines.hpp (plan 21b, P21b-R3): straight edges of a grey picture, written from the description of von Gioi et al., "LSD: a Line Segment
// Detector", IPOL 2 (2012) 35-55, as recalled, and the steps of the plan's P21b-R3; no code was opened (not the AGPL ashift_lsd.c, OpenCV's lsd.cpp
// or the paper's reference code).
// A sparse region is refined as the paper's "Region refinement" says (a narrower angle tolerance, then a smaller radius; coordinator 2026-12-13).
// ponytail: no 0.8 Gaussian scaling, no NFA; the fit trims stray lines (P21b-R5). Add NFA if false lines move a fit.
#include <span>
#include <vector>

#include "engine/transform.hpp"

namespace otaru {

inline constexpr int kLineLongSide = 1536;   // the picture the app finds lines in (P21b-R4)
inline constexpr double kLineTauDeg = 22.5, kLineQuant = 2.0, kLineDensity = 0.7, kLineMinShare = 0.03;
// grey: 0..255, row-major w x h. Ends as shares of w, h; longest first (ties: the order found). One thread, deterministic.
// std::invalid_argument when w <= 0, h <= 0 or grey.size() != w * h.
std::vector<GuideLine> find_lines(std::span<const float> grey, int w, int h);

}  // namespace otaru
