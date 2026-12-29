// otaru_films (GPU, LABELS slow): the films made from data sheets with tools/films (data/otaru). Each is listed with that source, has
// finite, monotone curves and a print filter for every colour print; a grey ramp through it and its usual paper (a slide scanned)
// is finite, in [0, 1], does not fall, and is neutral: at 0 EV within 0.01 (2.5 of 255 steps, for the filters rounded to four
// digits, the grey of 0.18 against the 0.184 they are solved at, and the float shaders), and from -2 to +3 EV no more
// coloured than the worst of the other folders' films of its type and use with the same paper - no film is neutral over
// the whole ramp.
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
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace otaru;

namespace {

constexpr int kStep = 4, kFrom = -6, kTo = 6, kN = (kTo - kFrom) * kStep + 1;   // a quarter stop a pixel

constexpr const char* kFilms[] = {"kodak_vision2_500t", "fujifilm_superia_100", "kodak_ektachrome_e100vs"};

struct Ramp { double at_grey = 0, worst = 0, min_step = 1; bool good = true; };

Ramp ramp(gpu::Context& ctx, const Baked& baked, const ProfileInfo& film) {
    std::vector<float> aces(size_t(kN) * 3);
    for (int i = 0; i < kN; ++i)
        for (int c = 0; c < 3; ++c) aces[size_t(i) * 3 + c] = float(0.18 * std::exp2(kFrom + double(i) / kStep));
    RenderSettings s;
    s.film = film.stock;
    s.scan_film = film.type == "positive";
    if (!s.scan_film) s.print = film.target_print;
    s.auto_exposure = s.spatial_effects = s.stochastic_effects = false;
    Pipeline p(ctx, baked);
    p.configure(s);
    const std::vector<float> out = p.render(aces, kN, 1, false, 8.0).rgb_out;
    Ramp r;
    for (int i = 0; i < kN; ++i) {
        const float* q = &out[size_t(i) * 3];
        for (int c = 0; c < 3; ++c) r.good = r.good && std::isfinite(q[c]) && q[c] >= 0 && q[c] <= 1;
        if (i) r.min_step = std::min(r.min_step, double(q[1]) - q[-2]);
        const double ev = kFrom + double(i) / kStep, colour = std::max(std::abs(q[0] - q[1]), std::abs(q[2] - q[1]));
        if (ev == 0) r.at_grey = colour;
        if (ev >= -2 && ev <= 3) r.worst = std::max(r.worst, colour);
    }
    std::printf("%-26s colour at 0 EV %.4f, largest -2..+3 EV %.4f, min step %+.5f\n", film.stock.c_str(), r.at_grey, r.worst, r.min_step);
    return r;
}

// How far apart the channels of six coloured patches come out, on average.
double colourfulness(gpu::Context& ctx, const Baked& baked, const char* slide) {
    const std::vector<float> aces = {.22f, .17f, .16f, .17f, .20f, .16f, .16f, .17f, .22f, .21f, .20f, .15f, .21f, .17f, .20f, .16f, .20f, .21f};   // mild: no channel near its limit
    RenderSettings s;
    s.film = slide;
    s.scan_film = true;
    s.auto_exposure = s.spatial_effects = s.stochastic_effects = false;
    Pipeline p(ctx, baked);
    p.configure(s);
    const std::vector<float> out = p.render(aces, 6, 1, false, 8.0).rgb_out;
    double sum = 0;
    for (size_t i = 0; i < 18; i += 3) sum += std::max({out[i], out[i + 1], out[i + 2]}) - std::min({out[i], out[i + 1], out[i + 2]});
    return sum / 6;
}

}  // namespace

int main() {
    try {
        gpu::Context ctx(true);
        {
            const Baked baked = load_baked(data_root());
            const std::vector<ListedProfile> all = list_all_profiles(data_dir());
            for (const char* stock : kFilms) {
                const auto at = std::find_if(all.begin(), all.end(), [&](const ListedProfile& l) { return l.stock == stock; });
                if (at == all.end()) throw std::runtime_error(std::string("no film ") + stock);
                CHECK_EQ(at->source, std::string("otaru"));
                const Profile p = load_profile(at->dir, stock);
                const ProfileInfo& info = p.info;
                const double way = info.type == "positive" ? -1 : 1;
                const std::vector<double>& dc = p.data.density_curves.data;   // (256, 3)
                CHECK_EQ(dc.size(), size_t(256 * 3));
                for (double v : dc) CHECK(std::isfinite(v));
                for (size_t i = 3; i < dc.size(); ++i) CHECK((dc[i] - dc[i - 3]) * way >= 0);

                if (info.type == "negative")
                    for (const auto& l : all) {
                        const ProfileInfo print = load_profile(l.dir, l.stock).info;
                        if (print.stage != "printing" || print.channel_model == "bw") continue;
                        RenderSettings s;
                        s.film = stock;
                        s.print = l.stock;
                        const Digested d = digest(s, data_dir());
                        CHECK(d.m_filter_neutral != 50 && d.y_filter_neutral != 50);   // (0, 50, 50): the database lacks the pair
                    }

                const Ramp r = ramp(ctx, baked, info);
                double neighbours = 0;
                for (const auto& l : all) {
                    const ProfileInfo n = load_profile(l.dir, l.stock).info;
                    if (l.source != "otaru" && n.stage == "filming" && n.channel_model == info.channel_model && n.type == info.type &&
                        n.use == info.use && n.target_print == info.target_print)
                        neighbours = std::max(neighbours, ramp(ctx, baked, n).worst);
                }
                CHECK(r.good && r.min_step >= -1e-4);
                CHECK(r.at_grey <= 0.01);
                CHECK(r.worst <= neighbours);
            }
            // E100VS is the saturated Ektachrome (owner 2026-12-29: 1.22 times)
            const double vs = colourfulness(ctx, baked, "kodak_ektachrome_e100vs"), e100 = colourfulness(ctx, baked, "kodak_ektachrome_100");
            std::printf("colourfulness: E100VS %.4f, Ektachrome 100 %.4f, ratio %.3f\n", vs, e100, vs / e100);
            CHECK(vs > 1.1 * e100);
        }
        CHECK_EQ(ctx.validation_errors(), 0u);
    } catch (const std::exception& e) {
        std::cerr << "exception: " << e.what() << "\n";
        return 1;
    }
    return check_result();
}
