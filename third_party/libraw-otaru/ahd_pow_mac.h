// macOS only, put before LibRaw's ahd_demosaic.cpp (cmake/LibRaw.cmake): its table of cube roots with the bits of the Windows build.
// The two systems' powf round 447 of the 65,536 entries apart, and a pixel now and then took its other neighbours for it. The double
// pow rounded to float gives all of Windows' entries but one (21289).
#pragma once
#include <cmath>
#include <math.h>
inline float otaru_ahd_pow(float r, float e) { return r == 0x1.4ca54cp-2f ? 0x1.5ff694p-1f : float(::pow(double(r), double(e))); }
#define pow otaru_ahd_pow
