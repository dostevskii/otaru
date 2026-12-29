// test_bw_checks (plan 13b task 3, P13b-R9; GPU): SpektraLab's bw_checks.py 1-4 (87de3b6) on OTARU's engine, the scene of
// tests/bw_scene.hpp (grain / glare / halation / DIR / auto exposure off). For the six plan-13b films and Double-X on
// Multigrade IV RC through paper_grade:
//   neutral_chart  - grade 2 prints the chart (grey, red, green, sky, blue) with every channel within 2e-3 of green;
//   grade2_midgrey - grade 2 prints 18 % grey at a displayed density 0.55 < D < 0.95;
//   grade_ladder   - the seven-stop ramp's density span grows strictly from grade 00 to 5, S5 > 1.3 S00;
//   lens_filter    - hoya_r1 keeps grey within 0.01, lightens red by more than 0.05, darkens sky and blue by more than
//                    0.05; hoya_ya3 darkens the sky by more than 0 and less than hoya_r1.
// SpektraLab's blue-filter rows are left out (OTARU has no blue filter); an unknown filter's refusal is settings' test.
#include "bw_scene.hpp"
#include "check.hpp"
#include "engine/baked.hpp"
#include "engine/gpu/vk.hpp"
#include "engine/pipeline.hpp"
#include "engine/settings.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <exception>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

using namespace otaru;
using namespace bw_scene;

int main() {
    try {
        gpu::Context ctx(true);
        {
            const Baked baked = load_baked(data_root());
            Pipeline p(ctx, baked);
            const auto chart = [&](const std::string& film, const char* grade, const char* filter) {
                RenderSettings s = quiet(film);
                s.paper_grade = grade;
                s.camera_filter = filter;
                p.configure(s);
                return render_cells(p, baked, kChart);
            };
            for (const char* film : {"ilford_hp5_plus", "ilford_fp4_plus", "ilford_delta_3200", "kodak_tmax_100",
                                     "fujifilm_acros_100_ii", "kodak_tri_x_400", "kodak_doublex"}) {
                const auto base = chart(film, "2", "none");

                // neutral_chart
                double spread = 0;
                for (const Vec3& c : base) spread = std::max({spread, std::abs(c[0] - c[1]), std::abs(c[2] - c[1])});
                std::printf("neutral_chart %s: largest channel spread %.6f\n", film, spread);
                CHECK(spread < 2e-3);

                // grade2_midgrey
                const double d_mid = density(base[Grey][1]);
                std::printf("grade2_midgrey %s: displayed density %.4f\n", film, d_mid);
                CHECK(d_mid > 0.55 && d_mid < 0.95);

                // grade_ladder
                std::vector<double> spans;
                for (const std::string_view g : kPaperGrades) {
                    RenderSettings s = quiet(film);
                    s.paper_grade = std::string(g);
                    p.configure(s);
                    spans.push_back(ramp_density(p, baked).span);
                }
                bool ordered = true;
                for (size_t i = 1; i < spans.size(); ++i) ordered = ordered && spans[i - 1] < spans[i];
                std::printf("grade_ladder %s: S 00..5 %.4f %.4f %.4f %.4f %.4f %.4f %.4f, S5/S00 %.3f\n", film, spans[0],
                            spans[1], spans[2], spans[3], spans[4], spans[5], spans[6], spans[6] / spans[0]);
                CHECK(ordered);
                CHECK(spans[6] > 1.3 * spans[0]);

                // lens_filter
                const auto r1 = chart(film, "2", "hoya_r1");
                const auto ya3 = chart(film, "2", "hoya_ya3");
                const auto g = [&](const std::vector<Vec3>& c, Patch i) { return c[i][1]; };
                std::printf("lens_filter %s: grey %.4f -> r1 %.4f; red %.4f -> %.4f; sky %.4f -> r1 %.4f, ya3 %.4f; blue %.4f -> %.4f\n",
                            film, g(base, Grey), g(r1, Grey), g(base, Red), g(r1, Red), g(base, Sky), g(r1, Sky), g(ya3, Sky),
                            g(base, Blue), g(r1, Blue));
                CHECK(std::abs(g(r1, Grey) - g(base, Grey)) < 0.01);
                CHECK(g(r1, Red) > g(base, Red) + 0.05);
                CHECK(g(r1, Sky) < g(base, Sky) - 0.05);
                CHECK(g(r1, Blue) < g(base, Blue) - 0.05);
                CHECK(g(base, Sky) - g(ya3, Sky) > 0);
                CHECK(g(base, Sky) - g(ya3, Sky) < g(base, Sky) - g(r1, Sky));
            }
        }
        CHECK_EQ(ctx.validation_errors(), 0u);
    } catch (const std::exception& e) {
        std::cerr << "exception: " << e.what() << "\n";
        return 1;
    }
    return check_result();
}
