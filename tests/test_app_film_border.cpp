// app_film_border (plan 35 task 1): the border renderer. CPU only; Qt reads and writes the PNGs, no window.
//
//     test_app_film_border --pictures <out folder>    writes pictures to look at and times a 33 MP draw
//     test_app_film_border --draw <style> <film> <w> <h> <out.png> [photo]    one border, round the middle of a photo
#include <QImage>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "app/border_screen.hpp"
#include "app/film_border.hpp"
#include "engine/baked.hpp"
#include "tests/check.hpp"

using namespace otaru;
using namespace otaru::app;
namespace fs = std::filesystem;

namespace {

const uint8_t* at(const BorderPicture& p, int x, int y) { return &p.rgba[(size_t(y) * size_t(p.w) + size_t(x)) * 4]; }
BorderSettings style(const char* s, double width = 0.05) { return BorderSettings{s, width}; }
bool save(const QImage& img, const fs::path& p) { return img.save(QString::fromStdWString(p.wstring()), "PNG"); }

void test_margins() {
    CHECK((border_margins(3000, 2000, style("black"), "") == BorderMargins{100, 100}));
    CHECK((border_margins(3000, 2000, style("white"), "") == BorderMargins{100, 100}));
    CHECK((border_margins(3000, 2000, style("film"), "") == BorderMargins{106, 106}));
    CHECK((border_margins(3000, 2000, style("none"), "") == BorderMargins{}));
    CHECK((border_margins(3600, 2400, style("film35"), "") == BorderMargins{150, 550}));
    CHECK((border_margins(2400, 3600, style("film35"), "") == BorderMargins{550, 150}));
    for (const char* s : {"none", "black", "white", "film", "film35", "film120", "slide"})
        for (const auto& [w, h] : {std::pair{6000, 4000}, {4000, 6000}, {3000, 1000}, {1000, 1000}})
            for (int out : {200, 1999, 2000, 2048, 2049, 4096}) {
                const auto [pw, ph] = bordered_photo_size(w, h, out, style(s), "");
                const BorderMargins m = border_margins(pw, ph, style(s), "");
                const int total = std::max(pw + 2 * m.x, ph + 2 * m.y);
                const bool film_wide = (std::string(s) == "film35" && std::max(w, h) * 8 < std::min(w, h) * 11) ||
                                       (std::string(s) == "film120" && w == h) || std::string(s) == "slide";   // the header's case
                CHECK(film_wide ? total <= out && total >= out - 2 : total == out);
                CHECK(std::abs(double(pw) * h / w - ph) <= 1.6 || std::abs(double(ph) * w / h - pw) <= 1.6);
            }
}

void test_opening() {
    for (const char* s : {"black", "white", "film", "film35", "film120", "slide"}) {
        const BorderPicture p = draw_border(900, 600, style(s), "kodak_portra_400");
        CHECK(at(p, p.w / 2, p.h / 2)[3] == 0);
        for (int y : {0, p.h - 1})
            for (int x : {0, p.w - 1}) CHECK(at(p, x, y)[3] == 255);
    }
    const BorderPicture p = draw_border(2400, 1600, style("film35"), "");
    const BorderMargins m = border_margins(2400, 1600, style("film35"), "");
    CHECK(at(p, m.x + 1, m.y + 1)[3] > 252);        // the gate's corner is round
    CHECK(at(p, m.x + 100, m.y + 12)[3] == 0);      // its side is uneven, but only by a hair
    CHECK(at(p, m.x - 1, m.y + 800)[3] == 255);     // and nothing is let through outside the photo
    for (const char* film : {"", "fujifilm_provia_100f"})   // the slide mount: its ground is flat at the picture's edge, light or black
        for (const bool black : {false, true}) {
            const BorderPicture q = draw_border(700, 1050, style("slide"), film, 0, black);
            CHECK(q.w == q.h && std::abs(q.w - 1050 * 55 / 34.5) <= 1);
            const std::array<uint8_t, 3> g = black ? std::array<uint8_t, 3>{0, 0, 0} : flat_border_colour(false);
            for (int i = 0; i < q.w; ++i)
                for (const uint8_t* e : {at(q, i, 0), at(q, i, q.h - 1), at(q, 0, i), at(q, q.w - 1, i)}) CHECK(std::equal(g.begin(), g.end(), e) && e[3] == 255);
            CHECK(at(q, q.w / 2, q.h / 2)[3] == 0 && at(q, 200, q.h / 2)[0] > 170);   // the window; white plastic
        }
    const BorderPicture none = draw_border(30, 20, style("none"), "");
    CHECK(none.w == 30 && none.h == 20);
}

// the runs of dark-as-a-hole pixels along one row
std::vector<std::pair<int, int>> runs(const BorderPicture& p, int x0, int y0, int dx, int dy) {
    std::vector<std::pair<int, int>> out;
    int from = -1;
    const int n = dx ? p.w : p.h;
    for (int i = 0; i <= n; ++i) {
        bool hole = false;
        if (i < n) {
            const uint8_t* c = at(p, x0 + i * dx, y0 + i * dy);
            hole = c[0] + c[1] + c[2] < 3;
        }
        if (hole && from < 0) from = i;
        if (!hole && from >= 0) {
            if (i - from > 20) out.push_back({from, i});   // shorter: the base's grain
            from = -1;
        }
    }
    return out;
}

void test_holes() {
    // 100 px/mm: the slide's base (10, 9, 9) and the negative's are lighter than a hole
    for (const char* film : {"kodak_portra_400", "fujifilm_velvia_50", "kodak_vision3_500t"}) {
        const bool cine = std::strstr(film, "vision") != nullptr;
        const BorderPicture p = draw_border(3600, 2400, style("film35"), film);
        for (int y : {341, p.h - 341}) {   // the perforations' middle: 2.01 + 2.794 / 2 mm from the edge
            const auto r = runs(p, 0, y, 1, 0);
            CHECK(r.size() == 8);
            for (size_t i = 0; i < r.size(); ++i) {
                CHECK(std::abs(r[i].second - r[i].first - (cine ? 185.4 : 198.1)) <= 1.5);
                if (i) CHECK(std::abs(r[i].first - r[i - 1].first - 475) <= 1);
            }
            if (r.size() == 8) CHECK(std::abs((r[0].first + r[7].second) / 2.0 - p.w / 2.0) <= 1);
        }
        const auto r = runs(p, 0, 341, 1, 0);
        if (!r.empty()) {
            const auto v = runs(p, (r[0].first + r[0].second) / 2, 0, 0, 1);
            CHECK(!v.empty() && std::abs(v[0].second - v[0].first - 279.4) <= 2);
        }
    }
}

void test_aspects() {
    for (const auto& [w, h] : {std::pair{3000, 1000}, {1000, 1000}, {900, 1600}, {1200, 1500}, {200, 133}, {4, 3}, {1, 1}}) {
        for (const char* s : {"film35", "film", "black"}) {
            const BorderPicture p = draw_border(w, h, style(s), "kodak_portra_400");
            const BorderMargins m = border_margins(w, h, style(s), "kodak_portra_400");
            CHECK(p.w == w + 2 * m.x && p.h == h + 2 * m.y && p.rgba.size() == size_t(p.w) * size_t(p.h) * 4);
        }
        if (std::min(w, h) < 500) continue;
        // whole perforations beside the gate, in both rows
        const BorderPicture p = draw_border(w, h, style("film35"), "kodak_portra_400");
        const bool turned = h > w;
        const double s = std::min(w, h) / 24.0;
        const int across = int(std::lround((2.01 + 1.397) * s));
        const auto r = turned ? runs(p, across, 0, 0, 1) : runs(p, 0, across, 1, 0);
        const double length = std::max(w, h) / s + 3;
        CHECK(int(r.size()) == int((length - 1.981) / 4.75) + 1);
        for (const auto& run : r) CHECK(std::abs(run.second - run.first - 1.981 * s) <= 2);   // the lit edge pixels are not "hole"
    }
}

void test_names() {
    const fs::path data = data_root();
    int films = 0;
    for (const char* folder : {"spektrafilm", "fotufilm", "spektralab", "negs", "otaru"}) {
        const fs::path dir = data / folder / "profiles";
        CHECK(fs::is_directory(dir));
        for (const auto& e : fs::directory_iterator(dir)) {
            if (e.path().extension() != ".json") continue;
            std::ifstream in(e.path());
            if (nlohmann::json::parse(in).at("info").at("support") != "film") continue;
            ++films;
            const std::string id = e.path().stem().string(), name = edge_name(id);
            if (name.empty()) std::printf("no edge print: %s\n", id.c_str());
            CHECK(!name.empty());
            for (char c : name) CHECK((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ' ' || c == '-' || c == '+' || c == '.');
        }
    }
    CHECK(films > 80);
    CHECK(edge_name("kodak_portra_400") == "KODAK PORTRA 400");
    CHECK(edge_name("no_such_film").empty() && edge_name("").empty() && edge_name("kodak_portra_endura").empty());
    // the name is on the strip: the top edge differs from the generic one's
    const BorderPicture named = draw_border(900, 600, style("film35"), "kodak_portra_400");
    const BorderPicture generic = draw_border(900, 600, style("film35"), "");
    int bright = 0, plain = 0;
    for (int y = 0; y < 50; ++y)   // 25 px/mm: the print is in the top 2 mm
        for (int x = 0; x < named.w; ++x) bright += at(named, x, y)[0] > 127, plain += at(generic, x, y)[0] > 127;
    CHECK(bright > plain + 200);
}

void test_threads() {
    for (const char* s : {"black", "white", "film", "film35", "film120", "slide"}) {
        const BorderSettings b = style(s);
        for (const auto& [w, h] : {std::pair{900, 600}, {301, 452}}) {
            const BorderPicture one = draw_border(w, h, b, "kodak_portra_800", 1), many = draw_border(w, h, b, "kodak_portra_800", 24);
            CHECK(one.rgba == many.rgba);
        }
    }
}

// 120 film (task 2b): 61.5 mm wide, the photo's short side 56 of it, 2.4 mm past the photo at each end
void test_120() {
    const BorderSettings b = style("film120");
    CHECK((border_margins(5600, 5600, b, "") == BorderMargins{240, 275}));
    CHECK((border_margins(7000, 5600, b, "") == BorderMargins{240, 275}));
    CHECK((border_margins(4200, 2800, b, "") == BorderMargins{120, 138}));
    CHECK((border_margins(5600, 7000, b, "") == BorderMargins{275, 240}));
    CHECK((border_margins(3150, 5600, b, "") == BorderMargins{155, 135}));

    // how bright each mm along the film is, in the print's band of the upper (or left) and the lower (or right) edge
    const auto print = [](const BorderPicture& p, bool turned, bool low, float px_per_mm) {
        const int n = turned ? p.h : p.w, across = turned ? p.w : p.h;
        std::vector<double> out(size_t(float(n) / px_per_mm) + 1);
        for (int i = 0; i < n; ++i)
            for (int d = 0; d < int(1.9f * px_per_mm); ++d) {
                const int u = turned ? p.h - 1 - i : i, v = low ? across - 1 - d : d;
                out[size_t(float(i) / px_per_mm)] += (turned ? at(p, v, u) : at(p, u, v))[0] / double(px_per_mm * px_per_mm * 1.9f);
            }
        return out;
    };
    const auto sum = [](const std::vector<double>& v) {
        double s = 0;
        for (double x : v) s += x;
        return s;
    };
    for (const auto& [w, h] : {std::pair{1120, 1120}, {1400, 1120}, {1680, 1120}, {1120, 1493}, {630, 1120}})
        for (const char* film : {"kodak_portra_400", "ilford_hp5_plus", "fujifilm_pro_400h", "fujifilm_provia_100f", "kodak_vision3_250d", ""}) {
            const BorderPicture p = draw_border(w, h, b, film);
            const BorderMargins m = border_margins(w, h, b, film);
            CHECK(p.w == w + 2 * m.x && p.h == h + 2 * m.y);
            const float s = std::min(w, h) / 56.f;
            const auto bright = [&](int x, int y) { return at(p, x, y)[0] > 150; };   // print; dust is darker
            bool solid = true, clear = true;
            int prints = 0;
            for (int y = 0; y < p.h; ++y)
                for (int x = 0; x < p.w; ++x) {
                    const int to_photo = std::max({m.x - x, x - (m.x + w - 1), m.y - y, y - (m.y + h - 1)});
                    if (to_photo > 0 && at(p, x, y)[3] != 255) solid = false;
                    if (!bright(x, y)) continue;
                    ++prints;
                    // clear of the photo and of the film's long edges
                    const int edge = h > w ? std::min(x, p.w - 1 - x) : std::min(y, p.h - 1 - y);
                    if (edge < int(0.2f * s) || edge > int(1.9f * s)) clear = false;
                }
            CHECK(solid && clear);
            CHECK((prints > 0) == (*film != 0));
            CHECK(at(p, p.w / 2, p.h / 2)[3] == 0);
            const auto upper = print(p, h > w, false, s), lower = print(p, h > w, true, s);
            const double base = *std::min_element(upper.begin(), upper.end() - 1);   // a mm without print (the last one is not whole)
            if (*film) CHECK(upper != lower && std::max(sum(upper), sum(lower)) > 1.5 * double(upper.size()) * base);
            else CHECK(std::max(sum(upper), sum(lower)) < 8 * double(upper.size()));
            if (std::strstr(film, "pro_400h")) CHECK(sum(upper) > 2 * sum(lower));   // one edge only
        }

    // the same print in the same place at two sizes
    for (const char* film : {"kodak_tri_x_400", "ilford_hp5_plus", "fujifilm_acros_100_ii", "fujifilm_provia_100f"}) {
        const auto big = print(draw_border(3360, 2240, b, film), false, false, 40), small = print(draw_border(1680, 1120, b, film), false, false, 20);
        CHECK(big.size() == small.size());
        double drift = 0, most = 0;   // summed along the film: a letter on the line between two mm does not count
        for (size_t i = 0; i < std::min(big.size(), small.size()); ++i) drift += big[i] - small[i], most = std::max(most, std::abs(drift));
        if (most >= 20) std::printf("%s: %.1f of %.1f\n", film, most, sum(big));
        CHECK(sum(big) > 100 && most < 20);
    }

    // the gate's edges are not ruled, and not each other's copy
    const BorderPicture p = draw_border(5600, 5600, b, "kodak_portra_400");
    std::vector<int> top, bottom;
    for (int x = 240 + 200; x < 240 + 5400; x += 20) {
        int d = 0, e = 0;
        while (d < 100 && at(p, x, 275 + d)[3] > 127) ++d;
        while (e < 100 && at(p, x, 275 + 5599 - e)[3] > 127) ++e;
        top.push_back(d), bottom.push_back(e);
    }
    const auto [least, most] = std::minmax_element(top.begin(), top.end());
    CHECK(*least > 0 && *most - *least >= 3 && *most < 30 && top != bottom);

    CHECK(edge_name("kodak_gold_200", true) == "KODAK GOLD 200" && edge_name("kodak_portra_400", true) == "KODAK PORTRA 400");
    CHECK(edge_name("fujifilm_provia_100f", true) == "RDPIII" && edge_name("kodak_vision3_250d", true) == "KODAK VISION3 250D");
    CHECK(edge_name("", true).empty() && edge_name("no_such_film", true).empty());
    for (const char* tiny : {"kodak_portra_400", "fujifilm_provia_100f"})
        for (const auto& [w, h] : {std::pair{200, 133}, {4, 3}, {1, 1}, {900, 300}}) CHECK(draw_border(w, h, b, tiny).w > w);
}

// The screen's ring: the four pieces are draw_border's picture at the Fit view's photo rectangle, premultiplied, without the
// empty middle (when it has one), inside the canvas
void test_ring() {
    for (const char* s : {"black", "film35", "film", "film120", "slide"}) {
        const BorderKey k{style(s), "kodak_portra_400", 6000, 4000, 1200, 900, 20};
        const BorderRing r = border_ring(k);
        const display::FitInset in = border_inset(20, 6000, 4000, k.border, k.film);
        CHECK(r.key == k && r.mx == in.mx && r.my == in.my && r.mx > 0 && r.my > 0);
        const display::CanvasRect in_it = display::image_rect(display::fit_view(6000, 4000, 1200, 900, in), 6000, 4000, 1200, 900);
        const BorderPicture b = draw_border(in_it.w, in_it.h, k.border, k.film);
        const int x0 = in_it.x - (b.w - in_it.w) / 2, y0 = in_it.y - (b.h - in_it.h) / 2;
        CHECK(x0 >= 0 && y0 >= 0 && x0 + b.w <= 1200 && y0 + b.h <= 900);
        std::vector<uint32_t> got(size_t(b.w) * size_t(b.h), 0);
        size_t held = 0;
        bool once = true;
        for (const BorderRing::Piece& p : r.pieces)
            for (int y = 0; y < p.h; ++y)
                for (int x = 0; x < p.w; ++x, ++held) {
                    const int bx = p.x - x0 + x, by = p.y - y0 + y;
                    if (bx < 0 || by < 0 || bx >= b.w || by >= b.h) { once = false; continue; }
                    got[size_t(by) * size_t(b.w) + size_t(bx)] = p.bgra[size_t(y) * size_t(p.w) + size_t(x)];
                }
        // film.png has dust specks all over its opening: that ring holds nearly the whole picture
        CHECK(once && (std::string(s) == "film" || std::string(s) == "slide" || held < size_t(b.w) * size_t(b.h) / 2));
        bool same = true;
        for (int y = 0; y < b.h; ++y)
            for (int x = 0; x < b.w; ++x) {
                const uint8_t* c = at(b, x, y);
                const auto mul = [a = c[3]](int v) { return uint32_t((v * a + 127) / 255); };
                same = same && got[size_t(y) * size_t(b.w) + size_t(x)] == (uint32_t(c[3]) << 24 | mul(c[0]) << 16 | mul(c[1]) << 8 | mul(c[2]));
            }
        CHECK(same);
    }
    // a square photo's place on the canvas may be a px higher than wide (or a near square one's square): the strip still lies as in the file
    int off = 0;
    for (const auto& [iw, ih] : {std::pair{4000, 4000}, {4000, 4001}, {4001, 4000}})
        for (int cw = 1500; cw < 1502; ++cw)
            for (int ch = 1000; ch < 1030; ++ch) {
                const BorderKey k{style("film120"), "kodak_portra_400", iw, ih, cw, ch, 24};
                const display::CanvasRect in_it = display::image_rect(display::fit_view(iw, ih, cw, ch, border_inset(24, iw, ih, k.border, k.film)), iw, ih, cw, ch);
                off += in_it.w != in_it.h;
                const BorderRing r = border_ring(k);
                const int left = in_it.x - r.pieces[0].x, top = in_it.y - r.pieces[0].y;
                CHECK(ih > iw ? left > top : left < top);
            }
    CHECK(off > 0);
    CHECK(border_inset(20, 6000, 4000, style("none"), "").mx == 0);
    CHECK(border_ring({style("none"), "", 6000, 4000, 1200, 900, 20}).pieces[0].bgra.empty());
    std::promise<BorderKey> drawn;   // the worker draws what was asked for
    BorderWorker worker([&](std::shared_ptr<const BorderRing> r) {
        if (r->key.img_w == 300) drawn.set_value(r->key);
    });
    const BorderKey k{style("white"), "", 300, 200, 400, 300, 10};
    worker.want(k);
    CHECK(drawn.get_future().get() == k);
}

void test_edge() {
    const BorderPicture p = draw_border(1500, 1000, style("film"), "");
    const BorderMargins m = border_margins(1500, 1000, style("film"), "");
    CHECK(at(p, 2, 2)[0] == 240 && at(p, 2, 2)[2] == 235);   // paper (.94, .92)
    CHECK(at(p, p.w / 2, p.h / 2)[3] == 0);
    CHECK(at(p, m.x - 1, p.h / 2)[0] < 51);   // the black line inside the paper
    // the frame's inner edge is rough: how deep it reaches differs along the top
    int least = 1000, most = 0;
    for (int x = m.x + 100; x < m.x + 1400; ++x) {
        int d = 0;
        while (d < 100 && at(p, x, m.y + d)[3] > 127) ++d;
        least = std::min(least, d), most = std::max(most, d);
    }
    CHECK(most > least && most < 100);
}

// ---- pictures to look at ------------------------------------------------------------------------------------------------------

// the border over a made-up photo, on grey where neither covers (nowhere, if the renderer is right)
void picture(const fs::path& file, int w, int h, const BorderSettings& b, const char* film, QImage shot = {}) {
    if (!shot.isNull()) {
        shot = shot.scaled(w, h, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
        shot = shot.copy((shot.width() - w) / 2, (shot.height() - h) / 2, w, h).convertToFormat(QImage::Format_RGB888);
    }
    const BorderPicture p = draw_border(w, h, b, film);
    const int mx = (p.w - w) / 2, my = (p.h - h) / 2;
    QImage img(p.w, p.h, QImage::Format_RGB888);
    for (int y = 0; y < p.h; ++y) {
        uchar* o = img.scanLine(y);
        for (int x = 0; x < p.w; ++x) {
            const uint8_t* c = at(p, x, y);
            const bool in = x >= mx && x < mx + w && y >= my && y < my + h;
            const float u = float(x - mx) / w, v = float(y - my) / h;
            float photo[3] = {in ? 0.25f + 0.5f * u : 0.5f, in ? 0.4f + 0.3f * v : 0.5f, in ? 0.75f - 0.4f * u * v : 0.5f};
            if (in && !shot.isNull())
                for (int i = 0; i < 3; ++i) photo[i] = shot.constScanLine(y - my)[(x - mx) * 3 + i] / 255.f;
            for (int i = 0; i < 3; ++i) *o++ = uchar(std::lround((c[i] * c[3] + 255 * photo[i] * (255 - c[3])) / 255.f));
        }
    }
    CHECK(save(img, file));
}

void pictures(const fs::path& out) {
    fs::create_directories(out);
    picture(out / "negative.png", 3600, 2400, style("film35"), "kodak_portra_400");
    picture(out / "slide.png", 3600, 2400, style("film35"), "fujifilm_velvia_50");
    picture(out / "cine.png", 3600, 2400, style("film35"), "kodak_vision3_500t");
    picture(out / "film.png", 3600, 2400, style("film"), "kodak_portra_400");
    picture(out / "bw_portrait.png", 1600, 2400, style("film35"), "ilford_hp5_plus");
    picture(out / "square.png", 2000, 2000, style("film35"), "kodak_gold_200");
    picture(out / "panorama.png", 3600, 1200, style("film35"), "kodak_ektar_100");
    picture(out / "mount.png", 3600, 2400, style("slide"), "fujifilm_provia_100f");
    picture(out / "tiny.png", 200, 133, style("film35"), "kodak_portra_400");
    const auto time = [](const char* what, const BorderSettings& b) {
        const auto t0 = std::chrono::steady_clock::now();
        const BorderPicture p = draw_border(7008, 4672, b, "kodak_portra_400");
        std::printf("%s 7008x4672 -> %dx%d: %.2f s\n", what, p.w, p.h,
                    std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    };
    time("drawn", style("film35"));
    time("film edge", style("film"));
    time("120 film", style("film120"));
    time("slide mount", style("slide"));
    {
        const BorderPicture p = draw_border(12288, 8192, style("film35"), "kodak_portra_400");   // 100 MP: it fits and ends
        CHECK(p.w > 12288 && p.h > 8192 && at(p, p.w / 2, p.h / 2)[3] == 0);
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 6 && std::string(argv[1]) == "--draw") {
        picture(argv[6], std::stoi(argv[4]), std::stoi(argv[5]), style(argv[2]), argv[3], argc > 7 ? QImage(argv[7]) : QImage());
        return check_result();
    }
    if (argc > 2 && std::string(argv[1]) == "--pictures") {
        pictures(argv[2]);
        return check_result();
    }
    test_margins();
    test_opening();
    test_holes();
    test_aspects();
    test_names();
    test_threads();
    test_edge();
    test_120();
    test_ring();
    return check_result();
}
