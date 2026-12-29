#pragma once
#include "engine/ndarray.hpp"
#include "engine/settings.hpp"

#include <vector>

namespace otaru {

// Constants of apply_grain (_layer_grain_params, model/grain.py:202-247@28bf883), CPU double in spektrafilm's order,
// indexed [sub-layer l][channel c]. density_curves_layers is the film's {256,3,3} [node, l, c] table.
// Throws std::runtime_error for another shape.
struct GrainLayers {   // independent of the pixel size
    double frac[3][3], dmin[3][3], dmax[3][3];
    double a_coarsest[3];   // um2, the coarsest sub-layer's grain area: _coarsest_area_from_curves (grain.py:171-199)
};
GrainLayers grain_layers(const StochasticDigest& g, const NdArray& density_curves_layers);
struct GrainParticles {   // for one pixel size (um)
    double n[3][3];          // particles per pixel: area[l][c] = a_coarsest[c] * particle_scale_sublayers[l]
    double od[3][3];         // density per particle
    double sigma_dye[3][3];  // dye-cloud blur, px
};
GrainParticles grain_particles(const StochasticDigest& g, const GrainLayers& layers, double pixel_size_um);

// float32 table of engine/shaders/layer_interp.glsl (research B.2, P4-R9) for the normalised density curves dcn {256,3}
// and the sub-layer curves {256,3,3}: [0] = sign (-1 for positive film: axis and x negated), then per channel c
// 1536 values: axis_hi {256} = sign * dcn rounded up to float32, axis_lo {256} = float32(sign * dcn - axis_hi),
// inv_dx {256} = float32(1 / (axis[i+1] - axis[i])) in double (0 for a zero step; [255] unused), layers {256,3} [node, l].
// Throws std::runtime_error for other shapes.
std::vector<float> layer_interp_table(const NdArray& dcn, const NdArray& density_curves_layers, bool positive);

}  // namespace otaru
