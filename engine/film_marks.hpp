#pragma once
// The film's marks (plan 15, P15-R5): a border, a date stamp and a light leak. Settings only (this file and film_marks.cpp are
// CPU, no GPU, no Qt); the passes that draw them come with plan 15 tasks 4 and 5. The JSON is film_marks_json / film_marks_from
// in settings_json.hpp, the "marks" key of the render settings.
#include <cstdint>
#include <string>

namespace otaru {

struct BorderSettings {
    std::string style = "none";   // none | black | white | film35 | film | film120 | slide (app/film_border draws it)
    double width = 0.05;          // 0.01..0.15 of the shorter side
    friend bool operator==(const BorderSettings&, const BorderSettings&) = default;
};

struct StampSettings {
    bool active = false;
    std::string format = "yy_mm_dd";   // yy_mm_dd | dd_mm_yy | yyyy_mm_dd
    std::string camera = "contax_t2";  // contax_t2 | bigmini_f | af600_qd | natura_classica: whose digits, size, margins and light
    std::string corner = "camera";     // camera (where that camera prints it, sideways on a portrait photo) | br | bl | tr | tl (upright)
    double size = 1.0;                 // 0.5..3, times the camera's own digit height
    double ev = 2.5;                   // -2..8, stops above an 18% grey
    friend bool operator==(const StampSettings&, const StampSettings&) = default;
};

struct LeakSettings {
    bool active = false;
    std::string kind = "auto";   // auto (the seed picks) | roll_end | bands | wash | holes | edge | streaks | window | front (film_leak.cpp)
    double amount = 1.0;         // 0..4, times the light
    double size = 1.0;           // 0.3..3, times the widths
    uint32_t seed = 0;           // a photo's own (never copied, like grain_seed)
    friend bool operator==(const LeakSettings&, const LeakSettings&) = default;
};

struct FilmMarks {
    BorderSettings border;
    StampSettings stamp;
    LeakSettings leak;
    bool identity() const { return border.style == "none" && !stamp.active && !leak.active; }   // an off effect's other keys do not matter
    bool light_identity() const { return !stamp.active && !leak.active; }                        // no light pass before the film
    friend bool operator==(const FilmMarks&, const FilmMarks&) = default;
};

struct Rect {
    int x0, y0, x1, y1;   // [x0, x1) x [y0, y1)
    friend bool operator==(const Rect&, const Rect&) = default;
};

// std::invalid_argument("marks.<group>.<key>: ...") for a name that is not one of the lists above or a number outside its
// range (NaN and infinity included). Checked whether or not the effect is on.
void check_film_marks(const FilmMarks& m);

}  // namespace otaru
