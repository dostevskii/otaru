#include "engine/film_light.hpp"

#include "engine/white_balance.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <numbers>
#include <stdexcept>

namespace otaru {
namespace {

uint64_t splitmix64(uint64_t& s) {
    uint64_t z = (s += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}
double u01(uint64_t& s) { return double(splitmix64(s) >> 11) * 0x1.0p-53; }

// The four cameras, fitted to 3 to 5 scans each (research: section 4): the shapes are those of the light before the film spreads it.
// grow, blur, glow, reach, ev and xy were fitted to the same scans through this pipeline (Portra 400): the red, green and blue across the
// strokes, bright in the middle and dying out through orange and red, and every digit's pixels.
constexpr StampCamera kCameras[] = {
    {"contax_t2", 0.0306, 0.211, 0.078, 0.650, 0.945, 0.308, 0.422, 0.264, -0.006, 0.018, 0.068, 0.083, 0.003, 1.0, {0.508, 0.445}},
    {"bigmini_f", 0.0282, 0.169, 0.113, 0.641, 0.970, 0.307, 0.441, 0.265, 0.002, 0.013, 0.138, 0.075, 0, -0.2, {0.492, 0.433}},
    {"af600_qd", 0.0363, 0.195, 0.100, 0.582, 0.742, 0.288, 0.381, 0.447, -0.004, 0.015, 0.035, 0.055, 0, -1.0, {0.428, 0.441}},
    {"natura_classica", 0.0226, 0.219, 0.040, 0.881, 1.262, 0.243, 0.713, 0.749, -0.001, 0.032, 0.083, 0.071, 0, -2.1, {0.490, 0.388}},
};
bool dots(const StampCamera& c) { return c.id == "af600_qd" || c.id == "natura_classica"; }

struct Pt { double x, y; };
using Shape = std::vector<Pt>;   // an outline (a point: a disc with its radius)

// The LCD segments a..g, then the ' tail, as outlines: thousandths of the digit height from the cell's top left corner. The ' lies
// before its cell (negative x); its head is a disc.
struct Lcd {
    Shape seg[7], tail;
    Pt head;
    double head_r;
};
const Lcd& lcd_of(const StampCamera& c) {
    static const Lcd t2{{{{170, 41}, {213, 0}, {471, 0}, {506, 41}, {460, 98}, {223, 98}},
                         {{557, 84}, {650, 77}, {636, 312}, {593, 413}, {539, 394}, {535, 229}},
                         {{538, 564}, {609, 557}, {596, 752}, {554, 926}, {487, 926}, {493, 687}},
                         {{90, 986}, {174, 910}, {357, 910}, {434, 950}, {420, 996}, {104, 1000}},
                         {{52, 553}, {116, 561}, {122, 716}, {71, 885}, {0, 904}, {6, 679}},
                         {{83, 111}, {153, 111}, {167, 156}, {160, 285}, {104, 390}, {41, 404}, {48, 243}},
                         {{151, 473}, {195, 431}, {472, 431}, {505, 473}, {465, 523}, {195, 523}}},
                        {{-161, -7}, {-149, 91}, {-185, 183}, {-240, 223}, {-264, 208}, {-222, 140}, {-222, 42}},
                        {-225, 17},
                        74};
    static const Lcd bigmini{{{{167, 10}, {486, 0}, {478, 26}, {419, 90}, {243, 97}},
                              {{595, 89}, {641, 80}, {628, 320}, {591, 412}, {535, 357}, {522, 255}},
                              {{546, 582}, {605, 569}, {579, 855}, {539, 937}, {479, 864}, {499, 691}},
                              {{84, 1000}, {169, 932}, {263, 894}, {353, 917}, {423, 1000}},
                              {{17, 591}, {60, 570}, {127, 700}, {74, 842}, {0, 873}},
                              {{53, 134}, {101, 129}, {168, 254}, {107, 373}, {37, 395}},
                              {{169, 485}, {224, 440}, {418, 440}, {469, 485}, {418, 533}, {224, 533}}},
                             {{-175, -36}, {-170, 48}, {-199, 118}, {-248, 137}, {-265, 118}, {-232, 68}, {-240, 2}},
                             {-240, -9},
                             65};
    return c.id == "contax_t2" ? t2 : bigmini;
}
Pt middle(const Shape& s) {
    double x0 = s[0].x, x1 = x0, y0 = s[0].y, y1 = y0;
    for (const Pt& p : s) x0 = std::min(x0, p.x), x1 = std::max(x1, p.x), y0 = std::min(y0, p.y), y1 = std::max(y1, p.y);
    return {(x0 + x1) / 2, (y0 + y1) / 2};
}

// The dot matrix of the two LED cameras: 5 columns x 7 rows a digit, bit 4 = the left column.
constexpr uint8_t kDots[10][7] = {
    {14, 17, 17, 17, 17, 17, 14}, {4, 4, 4, 4, 4, 4, 4},      {30, 1, 1, 14, 16, 16, 31}, {30, 1, 1, 14, 1, 1, 30},   {18, 18, 18, 31, 2, 2, 2},
    {31, 16, 16, 30, 1, 1, 30},   {14, 16, 16, 30, 17, 17, 14}, {31, 1, 1, 2, 4, 4, 4},     {14, 17, 17, 14, 17, 17, 14}, {14, 17, 17, 15, 1, 1, 14},
};
constexpr uint8_t kNikonOne[7] = {12, 4, 4, 4, 4, 4, 14};

// The signed distance (pixels, negative inside) from p to an outline of at least three points, or to a point.
double distance_to(const Shape& s, Pt p) {
    double d = std::hypot(p.x - s[0].x, p.y - s[0].y);
    if (s.size() < 3) return d;
    bool in = false;
    for (size_t i = 0, j = s.size() - 1; i < s.size(); j = i++) {
        const double ex = s[j].x - s[i].x, ey = s[j].y - s[i].y, wx = p.x - s[i].x, wy = p.y - s[i].y;
        const double t = std::clamp((wx * ex + wy * ey) / (ex * ex + ey * ey), 0.0, 1.0);
        d = std::min(d, std::hypot(wx - ex * t, wy - ey * t));
        if ((s[i].y > p.y) != (s[j].y > p.y) && wx < ex * wy / ey) in = !in;
    }
    return in ? -d : d;
}
// The shape grown by r, its edge one pixel wide, at `light` (0..1) into m; the brightest wins where shapes meet.
void draw(StampMask& m, const Shape& s, double r, double light) {
    double x0 = s[0].x, x1 = x0, y0 = s[0].y, y1 = y0;
    for (const Pt& p : s) x0 = std::min(x0, p.x), x1 = std::max(x1, p.x), y0 = std::min(y0, p.y), y1 = std::max(y1, p.y);
    const double out = r + 1;
    for (int y = std::max(0, int(y0 - out)); y < std::min(m.h, int(y1 + out) + 2); ++y)
        for (int x = std::max(0, int(x0 - out)); x < std::min(m.w, int(x1 + out) + 2); ++x) {
            const double a = std::clamp(0.5 - (distance_to(s, {x + 0.5, y + 0.5}) - r), 0.0, 1.0) * light;
            float& to = m.a[size_t(y) * size_t(m.w) + size_t(x)];
            to = std::max(to, float(a));
        }
}

// A Gaussian of `sigma` pixels, first along the rows, then along the columns; below a third of a pixel nothing.
void blur(StampMask& m, double sigma) {
    if (sigma < 0.33) return;
    const int n = int(std::ceil(3 * sigma));
    std::vector<float> k(size_t(2 * n) + 1), &in = m.a, out(in.size());
    float sum = 0;
    for (int i = -n; i <= n; ++i) sum += k[size_t(i + n)] = float(std::exp(-0.5 * i * i / (sigma * sigma)));
    for (const bool across : {true, false}) {
        for (int y = 0; y < m.h; ++y)
            for (int x = 0; x < m.w; ++x) {
                const int at = across ? x : y, size = across ? m.w : m.h, step = across ? 1 : m.w;
                const float* p = &in[size_t(y) * size_t(m.w) + size_t(x)];
                float v = 0;
                for (int i = std::max(-n, -at); i <= std::min(n, size - 1 - at); ++i) v += k[size_t(i + n)] * p[i * step];
                out[size_t(y) * size_t(m.w) + size_t(x)] = v / sum;
            }
        in.swap(out);
    }
}

}  // namespace

uint8_t stamp_segments(char c) {
    static constexpr uint8_t kDigits[10] = {0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F};
    if (c >= '0' && c <= '9') return kDigits[c - '0'];
    return 0;
}

const StampCamera& stamp_camera(std::string_view id) {
    for (const StampCamera& c : kCameras)
        if (c.id == id) return c;
    throw std::invalid_argument("no date stamp camera " + std::string(id));
}

bool stamp_dot(char c, int column, int row, bool nikon) {
    if (c < '0' || c > '9' || column < 0 || column > 4 || row < 0 || row > 6) return false;
    return (nikon && c == '1' ? kNikonOne : kDots[c - '0'])[row] >> (4 - column) & 1;
}

StampMask stamp_mask(const StampCamera& cam, std::string_view text, int digit_height_px) {
    StampMask m;
    if (text.empty()) return m;
    const double H = std::max(1, digit_height_px), grow = cam.grow * H;
    std::vector<double> at(text.size());   // where a cell begins; for a ' the cell after it
    double x = 0, end = 0;
    int spaces = 0;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\'') x += cam.apostrophe;
        if (text[i] == ' ') x += spaces++ ? cam.gap2 : cam.gap1;
        at[i] = x * H;
        if (text[i] != '\'' && text[i] != ' ') end = x + cam.cell, x += cam.pitch;
    }
    m.pad = int(std::ceil(0.3 * H)) + 1;
    m.h = int(H) + 2 * m.pad;
    m.w = int(std::ceil((end > 0 ? end : x) * H)) + 2 * m.pad;
    m.a.assign(size_t(m.w) * size_t(m.h), 0);
    const double o = m.pad;
    if (dots(cam)) {
        // in rows: Nikon's are upright boxes, its columns not evenly apart; Fujifilm's are ovals that lean down to the right
        const bool nikon = cam.id == "af600_qd";
        static constexpr double kNikonCol[5] = {0, 0.798, 1.643, 2.389, 3.232}, kNaturaCol[5] = {0, 1.236, 2.475, 3.629, 4.852};
        const double* col = nikon ? kNikonCol : kNaturaCol;
        const double hw = nikon ? 0.367 : 0.456, hh = nikon ? 0.407 : 0.272, row = H / (6 + 2 * hh);   // half a dot's box
        const auto dot = [&](double x0, double c, int j) {
            const Pt p{o + x0 + (hw + c + (nikon ? (3 - j) * 0.036 : 0)) * row, o + (hh + j) * row};
            if (nikon) {
                const double r = 0.12 * row, w = hw * row - r, h = hh * row - r;
                draw(m, {{p.x - w, p.y - h}, {p.x + w, p.y - h}, {p.x + w, p.y + h}, {p.x - w, p.y + h}}, r + grow, 1);
                return;
            }
            Shape oval;
            for (int k = 0; k < 16; ++k) {
                const double t = k * std::numbers::pi / 8, u = 0.481 * std::cos(t), v = 0.225 * std::sin(t);
                oval.push_back({p.x + (u * 0.932 - v * 0.362) * row, p.y + (u * 0.362 + v * 0.932) * row});
            }
            draw(m, oval, grow, 1);
        };
        for (size_t i = 0; i < text.size(); ++i) {
            if (text[i] == '\'') {
                const double right = nikon ? -2.007 : -3.707, left = nikon ? -3.043 : -4.900;
                for (int j = 0; j < 3; ++j) dot(at[i], right, j);
                dot(at[i], left, 3);
                if (!nikon) dot(at[i], left, 0);
            }
            for (int j = 0; j < 7; ++j)
                for (int c = 0; c < 5; ++c)
                    if (stamp_dot(text[i], c, j, nikon)) dot(at[i], nikon && text[i] == '1' && c == 1 ? 0.631 : col[c], j);
        }
    } else {
        const Lcd& lcd = lcd_of(cam);
        const double k = H / 1000;
        const auto placed = [&](const Shape& s, double x0) {
            Shape out;
            for (const Pt& p : s) out.push_back({o + x0 + p.x * k, o + p.y * k});
            return out;
        };
        for (size_t i = 0; i < text.size(); ++i) {
            if (text[i] == ' ') continue;
            if (text[i] == '\'') {
                draw(m, placed({lcd.head}, at[i]), lcd.head_r * k + grow, 1);
                draw(m, placed(lcd.tail, at[i]), grow, 1);
                continue;
            }
            const uint8_t on = stamp_segments(text[i]);
            for (int s = 0; s < 7; ++s)
                if (const double light = on >> s & 1 ? 1 : cam.ghost; light > 0) draw(m, placed(lcd.seg[s], at[i]), grow, light);
        }
    }
    StampMask wide = m;   // most of the light stays near the stroke, a little goes far (the lens in front of the LED, the film's base)
    blur(m, cam.blur * H);
    const float glow = float(cam.glow);
    if (glow > 0) {
        blur(wide, cam.reach * H);
        for (size_t i = 0; i < m.a.size(); ++i) m.a[i] += glow * (wide.a[i] - m.a[i]);
    }
    return m;
}

StampMask turned(const StampMask& m, int turn) {
    if (turn % 4 == 0) return m;
    StampMask r;
    r.w = turn % 2 ? m.h : m.w, r.h = turn % 2 ? m.w : m.h, r.pad = m.pad;
    r.a.resize(m.a.size());
    for (int y = 0; y < m.h; ++y)
        for (int x = 0; x < m.w; ++x) {
            const int tx = turn == 1 ? m.h - 1 - y : turn == 3 ? y : m.w - 1 - x, ty = turn == 1 ? x : turn == 3 ? m.w - 1 - x : m.h - 1 - y;
            r.a[size_t(ty) * size_t(r.w) + size_t(tx)] = m.a[size_t(y) * size_t(m.w) + size_t(x)];
        }
    return r;
}

int stamp_turn(const StampSettings& s, int photo_turn) { return s.corner == "camera" && photo_turn % 2 ? photo_turn % 4 : 0; }

std::pair<int, int> stamp_segment_probe(const StampCamera& cam, int digit_height_px, int seg) {
    const Lcd& lcd = lcd_of(cam);
    const Pt c = middle(lcd.seg[seg]);
    const double k = std::max(1, digit_height_px) / 1000.0;
    const int pad = stamp_mask(cam, "8", digit_height_px).pad;
    return {pad + int(std::floor(c.x * k)), pad + int(std::floor(c.y * k))};
}

std::string stamp_text(std::string_view format, int year, int month, int day) {
    static constexpr int kDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (year < 1 || year > 9999 || month < 1 || month > 12 || day < 1) return "";
    const bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    if (day > kDays[month - 1] + (month == 2 && leap)) return "";
    const auto two = [](int v) { return (v < 10 ? "_" : "") + std::to_string(v); };
    char yy[8], yyyy[8];
    std::snprintf(yy, sizeof yy, "'%02d", year % 100);
    std::snprintf(yyyy, sizeof yyyy, "%04d", year);
    if (format == "yy_mm_dd") return yy + (' ' + two(month)) + ' ' + two(day);
    if (format == "dd_mm_yy") return two(day) + ' ' + two(month) + ' ' + yy;
    if (format == "yyyy_mm_dd") return yyyy + (' ' + two(month)) + ' ' + two(day);
    return "";
}

Vec3 film_light_rgb(const FilmingConstants& f, std::array<double, 2> xy) {
    const Vec3 v = lookup_tc_lut(f.tc_lut, tri2quad(xy));
    return {v[0] / v[1], 1.0, v[2] / v[1]};
}

double film_grey_raw(const FilmingConstants& f) {
    const Vec3 xyz = f.m_first * Vec3{0.18, 0.18, 0.18};
    const double b = xyz[0] + xyz[1] + xyz[2];
    return lookup_tc_lut(f.tc_lut, tri2quad({xyz[0] / b, xyz[1] / b}))[1] * b;
}

int stamp_digit_height(const StampCamera& cam, int w, int h, double size) {
    return std::max(3, int(std::lround(cam.height * size * std::min(w, h))));
}

std::pair<int, int> stamp_origin(const Rect& inner, const StampMask& m, const StampCamera& cam, std::string_view corner, int turn) {
    const int side = std::min(inner.x1 - inner.x0, inner.y1 - inner.y0);
    const int along = int(std::lround(cam.right * side)) - m.pad, across = int(std::lround(cam.bottom * side)) - m.pad;
    if (turn == 3) return {inner.x1 - across - m.w, inner.y0 + along};   // the film's right edge is the picture's top, its bottom the right
    if (turn == 1) return {inner.x0 + across, inner.y1 - along - m.h};
    const bool right = corner == "camera" || corner == "br" || corner == "tr", bottom = corner == "camera" || corner == "br" || corner == "bl";
    return {right ? inner.x1 - along - m.w : inner.x0 + along, bottom ? inner.y1 - across - m.h : inner.y0 + across};
}

}  // namespace otaru
