// negs_ramp (plan 15d task 2, P15d-R13; LABELS slow, GPU): a 1 x 64 ACES grey ramp, 0.18 * 2^(-6 ... +6) evenly spaced, through every
// new negs stock (48 films on their recommended print, the slides scanned directly; 6 papers under Portra 400 and Vision3 250D, the
// B&W paper under HP5 and Tri-X 400 D-76). The output is finite and inside [0, 1], and its luma (Rec.709 weights) does not fall
// from one step to the next by more than 1e-4 (a fold: the DIR pre-correction or a steep curve). The B&W paper on a B&W film is neutral
// (|R - G|, |G - B| <= 2e-3); on a colour film (an unsupported pair) it only has to be finite. A failing stock is named with its
// worst step; the threshold is not loosened to pass it (R13). Prints a min-step table of every stock.
#include "check.hpp"
#include "engine/baked.hpp"
#include "engine/gpu/vk.hpp"
#include "engine/paths.hpp"
#include "engine/pipeline.hpp"
#include "engine/profile.hpp"
#include "engine/settings.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <iostream>
#include <set>
#include <string>
#include <vector>

using namespace otaru;
namespace fs = std::filesystem;

namespace {

constexpr int kN = 64;
constexpr double kPx = 8.223684210526315;
constexpr double kFoldTol = 1e-4;
constexpr double kMinSpan = 0.3;   // the ramp must rise: half the smallest measured span (0.624, LomoChrome Metropolis), so black, white or saturated output fails
constexpr const char* kMgrc = "ilford_mgrc_deluxe_grade2";

struct Ramp {
    bool finite = true, in_range = true;
    double min_step = 1e9, max_chroma = 0;   // the smallest Y[i] - Y[i-1], and the largest |R - G|, |G - B|
    double span = 0;                         // Y of the last step minus Y of the first (a flat or dead ramp has none)
    int min_at = 0;
};

Ramp run(gpu::Context& ctx, const Baked& baked, const std::vector<float>& aces, const std::string& film, const std::string& print,
         bool scan) {
    RenderSettings s;
    s.film = film;
    s.print = print;
    s.scan_film = scan;
    s.auto_exposure = false;
    s.spatial_effects = s.stochastic_effects = false;
    Pipeline p(ctx, baked);
    p.configure(s);
    const std::vector<float> out = p.render(aces, kN, 1, false, kPx).rgb_out;
    Ramp r;
    double prev = 0, first = 0;
    for (int i = 0; i < kN; ++i) {
        const float* q = &out[size_t(i) * 3];
        for (int c = 0; c < 3; ++c) {
            r.finite = r.finite && std::isfinite(q[c]);
            r.in_range = r.in_range && q[c] >= 0 && q[c] <= 1;
        }
        const double y = 0.2126 * q[0] + 0.7152 * q[1] + 0.0722 * q[2];
        if (i > 0 && y - prev < r.min_step) r.min_step = y - prev, r.min_at = i;
        if (i == 0) first = y;
        prev = y;
        r.max_chroma = std::max({r.max_chroma, double(std::abs(q[0] - q[1])), double(std::abs(q[1] - q[2]))});
    }
    r.span = prev - first;
    return r;
}

// One table row, and the checks of it. The name and the step are printed for a failure.
void report(const char* kind, const std::string& what, const Ramp& r) {
    const bool ok = r.finite && r.in_range && r.min_step >= -kFoldTol && r.span >= kMinSpan;
    std::printf("%-6s %-58s min step %+.5f at %2d  span %.3f  %s\n", kind, what.c_str(), r.min_step, r.min_at, r.span,
                !r.finite ? "NOT FINITE" : !r.in_range ? "OUT OF [0,1]" : r.span < kMinSpan ? "FLAT" : ok ? "ok" : "FOLDS");
    if (!ok) std::fprintf(stderr, "negs_ramp: %s %s: finite %d, in [0,1] %d, min step %+.6f at step %d, span %.4f\n", kind, what.c_str(),
                          int(r.finite), int(r.in_range), r.min_step, r.min_at, r.span);
    CHECK(ok);
}

}  // namespace

int main() {
    try {
        gpu::Context ctx(true);
        {
            const Baked baked = load_baked(data_root());
            const fs::path sf = data_dir(), negs = sf.parent_path() / "negs";
            std::vector<float> aces(size_t(kN) * 3);
            for (int i = 0; i < kN; ++i)
                for (int c = 0; c < 3; ++c) aces[size_t(i) * 3 + c] = float(0.18 * std::exp2(-6.0 + 12.0 * i / (kN - 1)));

            std::set<std::string> prints;   // every printing profile of the four folders
            for (const auto& l : list_all_profiles(sf))
                if (load_profile(l.dir, l.stock).info.stage == "printing") prints.insert(l.stock);

            int films = 0, papers = 0;
            for (const auto& name : list_profiles(negs / "profiles")) {
                const ProfileInfo info = load_profile(negs / "profiles", name).info;
                if (info.stage == "filming") {
                    ++films;
                    const std::string print = info.channel_model == "bw" ? "ilford_multigrade_iv_rc"
                                              : prints.count(info.target_print) ? info.target_print
                                                                                : "kodak_portra_endura";
                    report("film", name + " > " + print, run(ctx, baked, aces, name, print, info.type == "positive"));
                } else if (name == kMgrc) {
                    ++papers;
                    for (const char* film : {"ilford_hp5_plus", "kodak_trix400_d76_8min"}) {
                        const Ramp r = run(ctx, baked, aces, film, name, false);
                        report("paper", std::string(film) + " > " + name, r);
                        if (std::string(film) == "ilford_hp5_plus") {   // mgrc_neutral (Review 1)
                            std::printf("       mgrc_neutral: largest |R - G|, |G - B| %.3g\n", r.max_chroma);
                            CHECK(r.max_chroma <= 2e-3);
                        }
                    }
                    // mgrc_colour (Review 1): a colour film on the B&W paper is not a supported pair; only finite
                    const Ramp c = run(ctx, baked, aces, "kodak_portra_400", name, false);
                    std::printf("       mgrc_colour: Portra 400 > %s finite %d\n", name.c_str(), int(c.finite));
                    CHECK(c.finite);
                } else {
                    ++papers;
                    for (const char* film : {"kodak_portra_400", "kodak_vision3_250d"})
                        report("paper", std::string(film) + " > " + name, run(ctx, baked, aces, film, name, false));
                }
            }
            CHECK_EQ(films, 48);
            CHECK_EQ(papers, 6);
        }
        CHECK_EQ(ctx.validation_errors(), 0u);
    } catch (const std::exception& e) {
        std::cerr << "exception: " << e.what() << "\n";
        return 1;
    }
    return check_result();
}
