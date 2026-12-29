#include "app/ends.hpp"

#include <algorithm>

namespace otaru::app {

ScopeEnds measure_ends(Pipeline& p, const RenderSettings& s, std::optional<Vec2> as_shot, float bright, float dark) {
    RenderSettings e = s;
    e.spatial_effects = false;
    e.grain_active = false;
    e.glare_roughness = 0;   // the glare field is its mean (rng.glsl lognormal, sigma < 1e-6): the screen's mean flare
    e.marks = {};            // P15-R8: no border over the 2x1 picture, no light before the film
    const float aces[6] = {dark, dark, dark, bright, bright, bright};
    p.set_input(aces, 2, 1, as_shot);
    p.configure(e);
    p.render_gpu();
    float out[6];
    p.read_output(out);
    ScopeEnds r;
    for (size_t c = 0; c < 3; ++c) {
        r.black[c] = std::clamp(out[c], 0.f, 1.f);
        r.white[c] = std::clamp(out[3 + c], 0.f, 1.f);
    }
    return r;
}

}  // namespace otaru::app
