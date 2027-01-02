// film_marks (plan 15 task 1, P15-R5): the marks' model (border, date stamp, light leak), identity, the name and
// range checks, and their JSON. CPU only. Task 4 (P15-R7): stamp_text, stamp_mask, leak_blobs, film_light_rgb (CPU pure).
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <functional>
#include <limits>
#include <stdexcept>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "check.hpp"
#include "engine/baked.hpp"
#include "engine/film_leak.hpp"
#include "engine/film_light.hpp"
#include "engine/film_marks.hpp"
#include "engine/paths.hpp"
#include "engine/precompute/filming.hpp"
#include "engine/settings.hpp"
#include "engine/white_balance.hpp"
#include "engine/settings_json.hpp"

using namespace otaru;
using Json = nlohmann::json;

namespace {

template <class E>
std::string thrown(const std::function<void()>& fn) {
    try {
        fn();
    } catch (const E& e) {
        return e.what();
    } catch (...) {
        return "<other exception>";
    }
    return "<no exception>";
}

bool starts(const std::string& s, const std::string& p) { return s.rfind(p, 0) == 0; }

void test_defaults() {
    const FilmMarks m;
    CHECK(m.identity() && m.light_identity());
    CHECK_EQ(m.border.style, std::string("none"));
    CHECK_EQ(m.border.width, 0.05);
    CHECK(!m.stamp.active && m.stamp.format == "yy_mm_dd" && m.stamp.camera == "contax_t2" && m.stamp.corner == "camera" && m.stamp.size == 1.0 && m.stamp.ev == 2.5);
    CHECK(!m.leak.active && m.leak.kind == "auto" && m.leak.amount == 1.0 && m.leak.size == 1.0 && m.leak.seed == 0);
    CHECK(m == FilmMarks{});
    CHECK(RenderSettings{}.marks == FilmMarks{});
    check_film_marks(m);
}

void test_identity_parts() {
    FilmMarks m;
    m.border.style = "black";
    CHECK(!m.identity() && m.light_identity());
    m = {};
    m.stamp.active = true;
    CHECK(!m.identity() && !m.light_identity());
    m = {};
    m.leak.active = true;
    CHECK(!m.identity() && !m.light_identity());
    // an off effect's other keys do not matter
    m = {};
    m.stamp.format = "yyyy_mm_dd";
    m.stamp.corner = "flip";
    m.stamp.size = 2;
    m.stamp.ev = 6;
    m.leak.amount = 3;
    m.leak.kind = "wash";
    m.leak.size = 2;
    m.leak.seed = 9;
    m.border.width = 0.1;   // border "none": the width is ignored too
    CHECK(m.identity() && m.light_identity());
    CHECK(!(m == FilmMarks{}));
}

void test_check() {
    const auto what = [](auto edit) {
        FilmMarks m;
        edit(m);
        return thrown<std::invalid_argument>([&] { check_film_marks(m); });
    };
    CHECK(starts(what([](FilmMarks& m) { m.border.style = "x"; }), "marks.border.style: "));
    CHECK(starts(what([](FilmMarks& m) { m.stamp.format = "x"; }), "marks.stamp.format: "));
    CHECK(starts(what([](FilmMarks& m) { m.stamp.camera = "x"; }), "marks.stamp.camera: "));
    CHECK(starts(what([](FilmMarks& m) { m.stamp.corner = "x"; }), "marks.stamp.corner: "));
    CHECK(starts(what([](FilmMarks& m) { m.leak.kind = "x"; }), "marks.leak.kind: "));
    CHECK(starts(what([](FilmMarks& m) { m.border.width = 0.0; }), "marks.border.width: "));
    CHECK(starts(what([](FilmMarks& m) { m.border.width = 0.2; }), "marks.border.width: "));
    CHECK(starts(what([](FilmMarks& m) { m.stamp.size = 0.4; }), "marks.stamp.size: "));
    CHECK(starts(what([](FilmMarks& m) { m.stamp.size = 3.1; }), "marks.stamp.size: "));
    CHECK(starts(what([](FilmMarks& m) { m.leak.size = 0.2; }), "marks.leak.size: "));
    CHECK(starts(what([](FilmMarks& m) { m.leak.size = 3.1; }), "marks.leak.size: "));
    CHECK(starts(what([](FilmMarks& m) { m.stamp.ev = -2.1; }), "marks.stamp.ev: "));
    CHECK(starts(what([](FilmMarks& m) { m.stamp.ev = 8.1; }), "marks.stamp.ev: "));
    CHECK(starts(what([](FilmMarks& m) { m.leak.amount = -0.1; }), "marks.leak.amount: "));
    CHECK(starts(what([](FilmMarks& m) { m.leak.amount = 4.1; }), "marks.leak.amount: "));
    const double nan = std::numeric_limits<double>::quiet_NaN(), inf = std::numeric_limits<double>::infinity();
    CHECK(starts(what([&](FilmMarks& m) { m.border.width = nan; }), "marks.border.width: "));
    CHECK(starts(what([&](FilmMarks& m) { m.stamp.ev = nan; }), "marks.stamp.ev: "));
    CHECK(starts(what([&](FilmMarks& m) { m.leak.amount = inf; }), "marks.leak.amount: "));
    // every boundary and every name is accepted, on or off
    for (const char* s : {"none", "black", "white", "film35", "film", "film120", "slide"})
        for (const char* f : {"yy_mm_dd", "dd_mm_yy", "yyyy_mm_dd"})
            for (const char* c : {"camera", "flip"})
                for (const char* e : {"auto", "roll_end", "bands", "wash", "holes", "edge", "streaks", "window", "front"}) {
                    FilmMarks m;
                    m.border.style = s;
                    m.stamp.format = f;
                    m.stamp.corner = c;
                    m.leak.kind = e;
                    check_film_marks(m);
                }
    for (const double lo : {0.0, 1.0}) {   // the two ends of each range
        FilmMarks m;
        m.border.width = lo ? 0.15 : 0.01;
        m.stamp.size = lo ? 3 : 0.5;
        m.stamp.ev = lo ? 8 : -2;
        m.leak.amount = lo ? 4 : 0;
        m.leak.size = lo ? 3 : 0.3;
        check_film_marks(m);
    }
}

void test_json() {
    FilmMarks m;
    m.border = {"film35", 0.12};
    m.stamp = {true, "dd_mm_yy", "natura_classica", "flip", 2.5, -1.5};
    m.leak = {true, "edge", 3.25, 0.75, 4294967295u};
    const Json j = film_marks_json(m);
    CHECK_EQ(j.at("border").size(), size_t(2));
    CHECK_EQ(j.at("stamp").size(), size_t(6));
    CHECK_EQ(j.at("leak").size(), size_t(5));
    CHECK(film_marks_from(Json::parse(j.dump()), "t") == m);
    CHECK(film_marks_from(film_marks_json(FilmMarks{}), "t") == FilmMarks{});
    m.border.style = "slide";   // the last style
    CHECK(film_marks_from(Json::parse(film_marks_json(m).dump()), "t") == m);

    const auto err = [&](auto edit) {
        Json b = j;
        edit(b);
        return thrown<std::runtime_error>([&] { film_marks_from(b, "where"); });
    };
    CHECK(starts(err([](Json& b) { b.erase("stamp"); }), "where: marks: no \"stamp\""));
    CHECK(starts(err([](Json& b) { b["extra"] = 1; }), "where: marks: unknown key \"extra\""));
    CHECK(starts(err([](Json& b) { b["border"].erase("width"); }), "where: marks.border: no \"width\""));
    CHECK(starts(err([](Json& b) { b["leak"]["more"] = 1; }), "where: marks.leak: unknown key \"more\""));
    CHECK(starts(err([](Json& b) { b["stamp"]["active"] = 1; }), "where: marks.stamp.active: "));
    CHECK(starts(err([](Json& b) { b["stamp"]["size"] = "big"; }), "where: marks.stamp.size: "));
    CHECK(starts(err([](Json& b) { b["border"]["style"] = 3; }), "where: marks.border.style: "));
    CHECK(starts(err([](Json& b) { b["border"] = 3; }), "where: marks.border: "));
    CHECK(starts(err([](Json& b) { b["border"]["width"] = 0.5; }), "where: marks.border.width: "));
    CHECK(starts(err([](Json& b) { b["leak"]["kind"] = "up"; }), "where: marks.leak.kind: "));
    for (const Json& bad : {Json(-1), Json(4294967296.0), Json(1.5), Json("3"), Json(nullptr)})
        CHECK(starts(err([&](Json& b) { b["leak"]["seed"] = bad; }), "where: marks.leak.seed: "));
    CHECK_EQ(film_marks_from(film_marks_json(FilmMarks{}), "t").leak.seed, 0u);
    // written before the cameras: the default camera; the four corners of before become the two places
    for (const auto& [was, now] : {std::pair{"br", "camera"}, {"bl", "camera"}, {"tr", "camera"}, {"tl", "flip"}}) {
        Json old = film_marks_json(FilmMarks{});
        old["stamp"].erase("camera");
        old["stamp"]["corner"] = was;
        old["stamp"]["ev"] = 3.5;
        const FilmMarks r = film_marks_from(old, "t");
        CHECK(r.stamp.camera == "contax_t2" && r.stamp.corner == now && r.stamp.ev == 2.5);
        old["stamp"]["camera"] = "af600_qd";   // written with the cameras, before 0.4.0
        CHECK(film_marks_from(old, "t").stamp.corner == now);
    }
}

void test_stamp_text() {
    CHECK_EQ(stamp_text("yy_mm_dd", 2026, 11, 29), std::string("'26 11 29"));
    CHECK_EQ(stamp_text("dd_mm_yy", 2026, 11, 29), std::string("29 11 '26"));
    CHECK_EQ(stamp_text("yyyy_mm_dd", 2026, 11, 29), std::string("2026 11 29"));
    CHECK_EQ(stamp_text("yy_mm_dd", 2009, 1, 5), std::string("'09 _1 _5"));
    CHECK_EQ(stamp_text("dd_mm_yy", 2009, 1, 5), std::string("_5 _1 '09"));
    CHECK_EQ(stamp_text("yyyy_mm_dd", 2009, 1, 5), std::string("2009 _1 _5"));
    CHECK_EQ(stamp_text("yy_mm_dd", 2024, 2, 29), std::string("'24 _2 29"));   // a leap day
    for (const auto& [y, m, d] : {std::tuple{2026, 2, 29}, {1900, 2, 29}, {2026, 13, 1}, {2026, 0, 1}, {2026, 4, 31},
                                  {2026, 1, 0}, {0, 1, 1}, {10000, 1, 1}})
        CHECK_EQ(stamp_text("yy_mm_dd", y, m, d), std::string(""));
    CHECK_EQ(stamp_text("mm_dd_yy", 2026, 11, 29), std::string(""));
}

int lit_count(const StampMask& m) { return int(std::count_if(m.a.begin(), m.a.end(), [](float a) { return a > 0.002f; })); }

void test_stamp_mask() {
    const StampCamera &t2 = stamp_camera("contax_t2"), &mini = stamp_camera("bigmini_f"), &nikon = stamp_camera("af600_qd"),
                      &natura = stamp_camera("natura_classica");
    CHECK(starts(thrown<std::invalid_argument>([] { stamp_camera("x"); }), "no date stamp camera"));
    std::set<std::vector<float>> looks;
    for (const StampCamera* cam : {&t2, &mini, &nikon, &natura}) {
        const StampMask m = stamp_mask(*cam, "26", 40);
        CHECK(m.w > 0 && m.h == 40 + 2 * m.pad && m.a.size() == size_t(m.w) * size_t(m.h));
        CHECK(stamp_mask(*cam, "26", 40).a == m.a);   // deterministic
        CHECK(stamp_mask(*cam, "", 40).w == 0 && stamp_mask(*cam, "", 40).a.empty());
        std::set<std::vector<float>> digits;
        for (char c = '0'; c <= '9'; ++c) {
            const StampMask d = stamp_mask(*cam, std::string(1, c), 40);
            CHECK(digits.insert(d.a).second);   // ten different digits, in cells of one width
            CHECK(d.w == stamp_mask(*cam, "8", 40).w);
            if (cam == &nikon || cam == &natura) continue;
            for (int seg = 0; seg < 7; ++seg) {   // the seven segments lit exactly as the table says
                const auto [x, y] = stamp_segment_probe(*cam, 40, seg);
                const float a = d.a[size_t(y) * size_t(d.w) + size_t(x)];
                const bool want = stamp_segments(c) >> seg & 1;
                if (want != (a > 0.47f)) std::printf("stamp_mask %s '%c' segment %d: light %.3f\n", std::string(cam->id).c_str(), c, seg, a);
                CHECK(want ? a > 0.47f : a < 0.08f);   // the T2's dark segments shine faintly
            }
        }
        // a text's width does not depend on its digits, so the date keeps its place; a one-digit month leaves its cell empty
        CHECK(stamp_mask(*cam, "'26 _1 _1", 40).w == stamp_mask(*cam, "'26 12 28", 40).w);
        // tiny: a 3 px digit still lights a pixel; height below 1 is 1
        CHECK(lit_count(stamp_mask(*cam, "8", 3)) >= 1 && stamp_mask(*cam, "8", 3).h == 3 + 2 * stamp_mask(*cam, "8", 3).pad);
        CHECK(stamp_mask(*cam, "8", 0).pad > 0 && lit_count(stamp_mask(*cam, "8", 0)) >= 1);
        // turned: the same light, a quarter turn and back
        const StampMask t = stamp_mask(*cam, "'26 11 29", 12);
        CHECK(looks.insert(t.a).second);
        CHECK(turned(t, 3).w == t.h && turned(t, 3).h == t.w && turned(turned(t, 3), 1).a == t.a && turned(turned(t, 2), 2).a == t.a);
        const size_t x = size_t(std::max_element(t.a.begin(), t.a.end()) - t.a.begin()) % size_t(t.w), y = size_t(std::max_element(t.a.begin(), t.a.end()) - t.a.begin()) / size_t(t.w);
        CHECK(turned(t, 1).a[x * size_t(t.h) + size_t(t.h) - 1 - y] == t.a[y * size_t(t.w) + x]);   // reads downwards: the top goes to the right
        CHECK(turned(t, 3).a[(size_t(t.w) - 1 - x) * size_t(t.h) + y] == t.a[y * size_t(t.w) + x]);   // upwards: to the left
    }
    CHECK_EQ(int(stamp_segments('8')), 0x7F);
    CHECK_EQ(std::popcount(unsigned(stamp_segments('1'))), 2);
    CHECK_EQ(lit_count(stamp_mask(mini, "x_?", 20)), 0);   // unknown characters are empty cells
    // the AF600's 1 stands on a foot, the NATURA's is a bar
    CHECK(stamp_dot('1', 1, 6, true) && stamp_dot('1', 3, 6, true) && !stamp_dot('1', 1, 6, false) && stamp_dot('1', 2, 6, false));
    // placement on 6000 x 4000 and the same photo upright: the margins measured on the scans
    const Rect land{0, 0, 6000, 4000}, port{0, 0, 4000, 6000};
    const StampMask lying{814, 144, 7, {}}, up{144, 814, 7, {}};   // an 800 x 130 date with its pad of 7
    CHECK(stamp_origin(land, lying, t2, 0) == std::pair{6000 - 844 - 800 - 7, 4000 - 312 - 130 - 7});
    CHECK(stamp_origin(land, lying, t2, 2) == std::pair{844 - 7, 312 - 7});
    CHECK(stamp_origin(port, up, t2, 3) == std::pair{4000 - 312 - 130 - 7, 844 - 7});   // upper right
    CHECK(stamp_origin(port, up, t2, 1) == std::pair{312 - 7, 6000 - 844 - 800 - 7});   // lower left
    StampSettings s;
    CHECK(stamp_turn(s, 0) == 0 && stamp_turn(s, 1) == 3 && stamp_turn(s, 2) == 0 && stamp_turn(s, 3) == 3);
    s.corner = "flip";
    CHECK(stamp_turn(s, 0) == 2 && stamp_turn(s, 1) == 1 && stamp_turn(s, 2) == 2 && stamp_turn(s, 3) == 1);
    CHECK_EQ(stamp_digit_height(t2, 6000, 4000, 1.0), 122);
    CHECK_EQ(stamp_digit_height(natura, 6000, 4000, 1.0), 90);
    CHECK_EQ(stamp_digit_height(t2, 64, 48, 0.5), 3);
}

void test_leak_field() {
    LeakSettings on;
    on.active = true;
    on.seed = 3;
    const LeakField a = leak_field(on, 1.5, 35, 0);
    CHECK(a.w == 600 && a.h == 400 && a.ev.size() == size_t(600) * 400 * 2);
    CHECK(a.ev == leak_field(on, 1.5, 35, 0).ev);
    LeakSettings other = on;
    other.seed = 4;
    CHECK(a.ev != leak_field(other, 1.5, 35, 0).ev);
    // every kind, for many seeds: light within the range, some of it, and not everywhere the same; turned with the picture
    const char* kinds[] = {"roll_end", "bands", "wash", "holes", "edge", "streaks", "window", "front"};
    for (const char* kind : kinds)
        for (uint32_t seed = 0; seed < 12; ++seed) {
            LeakSettings l = on;
            l.kind = kind;
            l.seed = seed * 7919;
            const LeakField f = leak_field(l, 1.5, seed % 2 ? 60 : 35, 0), up = leak_field(l, 1 / 1.5, seed % 2 ? 60 : 35, 3);
            const auto [lo, hi] = std::minmax_element(f.ev.begin(), f.ev.end());
            if (!(*lo >= kLeakDark && *hi <= 14 && *hi > -6 && *hi - *lo > 1)) std::cerr << kind << " seed " << l.seed << ": " << *lo << " .. " << *hi << "\n";
            CHECK(*lo >= kLeakDark && *hi <= 14 && *hi > -6 && *hi - *lo > 1);
            CHECK(up.w == 400 && up.h == 600);
            double worst = 0;   // the picture turned three quarters clockwise: (x, y) of the film lies at (y, w - 1 - x)
            for (int y = 0; y < f.h; y += 7)
                for (int x = 0; x < f.w; x += 7)
                    worst = std::max(worst, std::abs(double(f.ev[(size_t(y) * f.w + x) * 2 + 1]) - up.ev[(size_t(f.w - 1 - x) * up.w + y) * 2 + 1]));
            CHECK(worst < 1e-3);
        }
    // "auto" is the kind its seed picks; every kind comes up on 35 mm film, no holes on roll film
    std::set<std::string> small, large;
    for (uint32_t seed = 0; seed < 300; ++seed) {
        LeakSettings l = on;
        l.seed = seed;
        small.insert(leak_kind_of(l, 35)), large.insert(leak_kind_of(l, 60));
        if (seed < 6) {
            LeakSettings hand = l;
            hand.kind = leak_kind_of(l, 35);
            CHECK(leak_field(l, 1.5, 35, 0).ev == leak_field(hand, 1.5, 35, 0).ev);
        }
    }
    CHECK(small.size() == 8 && large.size() == 7 && !large.contains("holes"));
}

void test_film_light_rgb() {
    const Baked baked = load_baked(data_root());
    RenderSettings s;
    const FilmingConstants f = precompute_filming(digest(s, data_dir()), baked);
    const Vec3 c = film_light_rgb(f, cct_duv_to_xy(2800, 0));
    std::printf("film_light_rgb %s: %.4f %.4f %.4f, grey raw %.4f\n", s.film.c_str(), c[0], c[1], c[2], film_grey_raw(f));
    CHECK(c[1] == 1.0);
    CHECK(c[0] > c[1] && c[1] > c[2] && c[2] > 0);   // warm
    CHECK(film_grey_raw(f) > 0);
    for (const char* id : {"contax_t2", "bigmini_f", "af600_qd", "natura_classica"}) {   // red first, blue last, as the scans' digits
        const Vec3 v = film_light_rgb(f, stamp_camera(id).xy);
        std::printf("  %s: %.4f %.4f %.4f\n", id, v[0], v[1], v[2]);
        CHECK(v[1] == 1.0 && v[0] > 1 && v[2] < 1 && v[2] >= 0);
    }
    s.film = "kodak_doublex";
    s.print = "kodak_2302";
    const FilmingConstants bw = precompute_filming(digest(s, data_dir()), baked);
    const Vec3 g = film_light_rgb(bw, cct_duv_to_xy(2800, 0));
    std::printf("film_light_rgb %s: %.4f %.4f %.4f, grey raw %.4f\n", s.film.c_str(), g[0], g[1], g[2], film_grey_raw(bw));
    CHECK(g[0] == g[1] && g[1] == g[2]);
    // light from the back: red before green before blue; the same in a BW film's three lanes; more without an antihalation layer
    const Vec3 back = leak_back_rgb(digest(s, data_dir()).film, s.marks.leak);
    CHECK(back[0] == back[1] && back[1] == back[2] && back[0] > 0);
    s = {};
    const Vec3 colour = leak_back_rgb(digest(s, data_dir()).film, s.marks.leak);
    CHECK(colour[0] > 2 * colour[1] && colour[1] > 2 * colour[2] && colour[2] > 0);
}

}  // namespace

int main() {
    test_defaults();
    test_identity_parts();
    test_check();
    test_json();
    test_stamp_text();
    test_stamp_mask();
    test_leak_field();
    test_film_light_rgb();
    return check_result();
}
