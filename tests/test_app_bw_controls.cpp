// app_bw_controls (plan 13 task 5, P13-R5, R6, R10; plan 13b task 4, P13b-R7, R11, R12, R13): the B&W shelf, the pairing a B&W film makes, the development-time chips'
// table and the History names of the camera filter and the two development times. Pure: no window; the profiles need the data.
#include <chrono>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

#include "app/cards.hpp"
#include "app/controls.hpp"
#include "app/history.hpp"
#include "engine/camera_filter.hpp"
#include "engine/paths.hpp"
#include "tests/check.hpp"

using namespace otaru;
using namespace otaru::app;

namespace {

const Vec2 kAsShot{0.3127, 0.3290};

const ProfileChoice& stock_in(const std::vector<ProfileChoice>& list, std::string_view stock) {
    for (const ProfileChoice& c : list)
        if (c.stock == stock) return c;
    std::cerr << "no profile " << stock << '\n';
    ++check_failures();
    static const ProfileChoice none;
    return none;
}

void test_choices(const ProfileChoices& p) {
    CHECK(p.failed.empty());
    CHECK(p.films.size() + p.prints.size() == 31);
    const ProfileChoice& dx = stock_in(p.films, "kodak_doublex");
    const ProfileChoice& tx = stock_in(p.films, "kodak_trix");
    CHECK(dx.channel_model == "bw" && tx.channel_model == "bw");
    CHECK((dx.development_times == std::vector<double>{4, 5, 6.5, 9, 12}));
    CHECK(stock_in(p.prints, "kodak_2302").channel_model == "bw" && stock_in(p.prints, "kodak_2302").development_times.size() > 1);
    CHECK(stock_in(p.films, "kodak_portra_400").channel_model == "color" && stock_in(p.films, "kodak_portra_400").development_times.empty());
    size_t bw = 0;
    for (const auto* list : {&p.films, &p.prints})
        for (const ProfileChoice& c : *list) bw += c.channel_model == "bw";
    CHECK(bw == 3);
}

void test_shelves(const ProfileChoices& p) {
    CHECK(film_shelf(stock_in(p.films, "kodak_trix")) == Str::ShelfBw);   // a positive, and still not the Slide shelf
    CHECK(film_shelf(stock_in(p.films, "kodak_doublex")) == Str::ShelfBw);
    CHECK(paper_shelf(stock_in(p.prints, "kodak_2302")) == Str::ShelfBw);   // a film support, and still not the Print Film shelf
    CHECK(film_shelf(stock_in(p.films, "kodak_vision3_250d")) == Str::ShelfCine);
    CHECK(film_shelf(stock_in(p.films, "fujifilm_provia_100f")) == Str::ShelfSlide);
    CHECK(film_shelf(stock_in(p.films, "kodak_portra_400")) == Str::ShelfNegative);
    CHECK(paper_shelf(stock_in(p.prints, "kodak_2383")) == Str::ShelfPrintFilm);
    CHECK(paper_shelf(stock_in(p.prints, "kodak_portra_endura")) == Str::ShelfPaper);
    // the shelves run Negative, Slide, Cine, B&W and Paper, Print Film, B&W
    CHECK(Str::ShelfCine < Str::ShelfBw && Str::ShelfPrintFilm < Str::ShelfBw);
    CHECK(tr(Str::ShelfBw, Lang::En) == L"B&W" && tr(Str::ShelfBw, Lang::Ko) == L"흑백");
}

void test_pairing(const ProfileChoices& p) {
    RenderSettings s = app_default_settings();
    s.film = "kodak_portra_400";   // film None opens the app now; the colour start of these pairings is a film
    s.print = "kodak_portra_endura";
    const ProfileChoice& dx = stock_in(p.films, "kodak_doublex");
    const RenderSettings bw = film_pick(s, dx, p);   // pairing_colour_paper
    CHECK(bw.film == "kodak_doublex" && bw.print == "kodak_2302" && !bw.scan_film);
    CHECK(film_pick(bw, dx, p).print == "kodak_2302");   // already the B&W paper: unchanged
    RenderSettings on_2302 = s;
    on_2302.print = "kodak_2302";
    CHECK(film_pick(on_2302, dx, p) == bw);
    const RenderSettings tx = film_pick(s, stock_in(p.films, "kodak_trix"), p);   // a positive: scanned like a slide
    CHECK(tx.film == "kodak_trix" && tx.scan_film && tx.print == "kodak_2302");
    RenderSettings on_print_film = s;   // a colour print film is a colour paper as well
    on_print_film.print = "kodak_2383";
    CHECK(film_pick(on_print_film, dx, p).print == "kodak_2302");
    // pairing_back: a colour film brings its own recommended paper back, the times unset
    const RenderSettings back = film_pick(bw, stock_in(p.films, "kodak_portra_400"), p);
    CHECK(back.film == "kodak_portra_400" && back.print == "kodak_portra_endura" && !back.scan_film);
    CHECK(!back.film_development_time && !back.print_development_time);
    CHECK(back == s);   // the default film and its paper: back where it started
    ProfileChoices no_bw_paper = p;   // without the B&W paper in the list the paper stays
    std::erase_if(no_bw_paper.prints, [](const ProfileChoice& c) { return c.stock == "kodak_2302"; });
    CHECK(film_pick(s, dx, no_bw_paper).print == "kodak_portra_endura");
}

void test_pick_resets_times(const ProfileChoices& p) {
    RenderSettings s = app_default_settings();
    s.film = "kodak_doublex";
    s.print = "kodak_2302";
    s.film_development_time = 9;
    s.print_development_time = 7;
    const RenderSettings picked = film_pick(s, stock_in(p.films, "kodak_doublex"), p);
    CHECK(!picked.film_development_time && !picked.print_development_time);
    s.camera_filter = "hoya_r1";   // the filter is the photographer's, a stock pick leaves it
    CHECK(film_pick(s, stock_in(p.films, "kodak_trix"), p).camera_filter == "hoya_r1");
}

void test_chip_table(const ProfileChoices& p) {
    RenderSettings s = app_default_settings();
    s.film = "kodak_doublex";
    s.print = "kodak_2302";
    CHECK((development_times(p, s, true) == std::vector<double>{4, 5, 6.5, 9, 12}));
    CHECK(development_times(p, s, false).size() > 1);
    const std::vector<double>& t = development_times(p, s, true);
    CHECK(development_index(t, std::nullopt) == 2);   // the middle one, (N-1)//2
    CHECK(development_index(t, 9) == 3 && development_index(t, 4) == 0 && development_index(t, 12) == 4);
    CHECK(development_index(t, 8) == 3 && development_index(t, 5.75) == 1);   // the nearest; a tie keeps the earlier
    CHECK(development_index(t, 7.75) == 2 && development_index(std::vector<double>{}, 5) == -1);
    // chips_hidden: a colour film and Tri-X (one time or none) have fewer than two chips, so their rows are hidden
    s.film = "kodak_portra_400";
    s.print = "kodak_portra_endura";
    CHECK(development_times(p, s, true).size() < 2 && development_times(p, s, false).size() < 2);
    s.film = "kodak_trix";
    CHECK(development_times(p, s, true).size() < 2);
    s.film = "not_a_stock";
    CHECK(development_times(p, s, true).empty());
}

void test_labels(const ProfileChoices& p) {
    RenderSettings s = app_default_settings();
    s.film = "kodak_doublex";
    s.print = "kodak_2302";
    CHECK(find_control("camera_filter") && find_control("camera_filter")->type == ControlType::Choice);
    CHECK(find_control("film_development_time")->type == ControlType::Buttons);
    CHECK(find_control("print_development_time")->type == ControlType::Buttons);
    for (size_t i = 0; i < std::size(kCameraFilters); ++i) {   // the choice's index is kCameraFilters'
        RenderSettings f = s;
        set_value(f, "camera_filter", double(i), kAsShot);
        CHECK(f.camera_filter == kCameraFilters[i] && get_value(f, "camera_filter", kAsShot) == double(i));
    }
    for (const char* id : {"film_development_time", "print_development_time"}) {   // a chip row has no number
        bool threw = false;
        try {
            set_value(s, id, 1, kAsShot);
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        CHECK(threw);
    }
    RenderSettings r1 = s;
    r1.camera_filter = "hoya_r1";
    RenderSettings d9 = s;
    d9.film_development_time = 9;
    RenderSettings p7 = s;
    p7.print_development_time = 7;
    set_language(Lang::En);
    CHECK(step_label("camera_filter", r1, kAsShot, p) == L"Camera Filter Hoya R1");
    CHECK(step_label("camera_filter", s, kAsShot, p) == L"Camera Filter None");
    CHECK(step_label("film_development_time", d9, kAsShot, p) == L"Film Development 9 min");
    CHECK(step_label("film_development_time", s, kAsShot, p) == L"Film Development 6.5 min");   // unset: the middle chip
    CHECK(step_label("print_development_time", p7, kAsShot, p) == L"Print Development 7 min");
    set_language(Lang::Ko);
    CHECK(step_label("camera_filter", r1, kAsShot, p) == L"카메라 필터 Hoya R1");
    CHECK(step_label("camera_filter", s, kAsShot, p) == L"카메라 필터 없음");
    CHECK(step_label("film_development_time", d9, kAsShot, p) == L"필름 현상 9 분");
    CHECK(step_label("print_development_time", p7, kAsShot, p) == L"인화 현상 7 분");
    set_language(Lang::En);
    // no English string holds Hangul
    for (const Str id : {Str::ShelfBw, Str::CameraFilter, Str::CameraFilterNone, Str::CameraFilterR1, Str::FilmDevelopment,
                         Str::PrintDevelopment, Str::UnitMin})
        for (const wchar_t c : tr(id, Lang::En)) CHECK(c < 0x1100 || c > 0xD7FF);
    // a colour film has no chips: the label alone
    RenderSettings colour = app_default_settings();
    CHECK(step_label("film_development_time", colour, kAsShot, p) == L"Film Development");
}

// One step per new control, each undone bit for bit: a film pick that also switches the paper is one step.
void test_history(const ProfileChoices& p) {
    using namespace std::chrono_literals;
    const auto t0 = std::chrono::steady_clock::time_point{} + 1000s;
    RenderSettings start = app_default_settings();
    start.print = "kodak_portra_endura";
    History h(start);
    RenderSettings s = film_pick(start, stock_in(p.films, "kodak_doublex"), p);
    CHECK(h.commit(s, "film", t0));
    s.film_development_time = 9;
    CHECK(h.commit(s, "film_development_time", t0));
    s.print_development_time = 7;
    CHECK(h.commit(s, "print_development_time", t0));
    s.camera_filter = "hoya_r1";
    CHECK(h.commit(s, "camera_filter", t0));
    CHECK(h.steps() == 4 && h.step(0).settings.print == "kodak_2302" && h.step(1).settings.print == "kodak_2302");
    CHECK(h.undo()->camera_filter == "none" && h.undo()->print_development_time == std::nullopt);
    CHECK(h.undo()->film_development_time == std::nullopt);
    const RenderSettings back = *h.undo();   // the film pick: the paper comes back with it, in one step
    CHECK(back == start);
}

// P13b-R3, R11: the three data folders' list, with the Fotufilm and SpektraLab films and Multigrade.
void test_three_folders(const std::vector<ListedProfile>& listed, const ProfileChoices& a) {
    CHECK(a.failed.empty());
    CHECK(a.films.size() + a.prints.size() == listed.size());
    CHECK(a.films.size() == 79 && a.prints.size() == 16);   // 22 + 6 + 48 + 3 films, 9 + 1 + 6 papers (P13b-R1, P15d-R9)
    CHECK(stock_in(a.films, "ilford_hp5_plus").source == "fotufilm" && stock_in(a.films, "kodak_tri_x_400").source == "spektralab");
    CHECK(stock_in(a.films, "kodak_portra_400").source == "spektrafilm" && stock_in(a.prints, "kodak_2302").source == "spektrafilm");
    CHECK(stock_in(a.prints, "ilford_multigrade_iv_rc").source == "spektralab");
    CHECK((stock_in(a.prints, "ilford_multigrade_iv_rc").grades == std::vector<std::string>{"00", "0", "1", "2", "3", "4", "5"}));
    CHECK(stock_in(a.prints, "kodak_2302").grades.empty() && stock_in(a.prints, "kodak_portra_endura").grades.empty());
    CHECK(stock_in(a.films, "ilford_hp5_plus").default_development_time == 6.5);
    CHECK(!stock_in(a.films, "kodak_doublex").default_development_time && !stock_in(a.films, "kodak_portra_400").default_development_time);
    // the new films are on the B&W shelf with the other B&W films, Multigrade with the B&W papers
    for (const char* f : {"ilford_hp5_plus", "ilford_fp4_plus", "ilford_delta_3200", "kodak_tmax_100", "fujifilm_acros_100_ii", "kodak_tri_x_400"})
        CHECK(film_shelf(stock_in(a.films, f)) == Str::ShelfBw);   // shelves_new
    CHECK(paper_shelf(stock_in(a.prints, "ilford_multigrade_iv_rc")) == Str::ShelfBw);
    size_t bw_films = 0, bw_prints = 0;
    for (const ProfileChoice& c : a.films) bw_films += c.channel_model == "bw";
    for (const ProfileChoice& c : a.prints) bw_prints += c.channel_model == "bw";
    CHECK(bw_films == 9 && bw_prints == 3);   // + Tri-X 400 D-76 and MG RC Deluxe 2 (P15d-R9)
    // P15d-R9: the shelf counts, films Negative 32, Cine 15, Slide 20, B&W 9; papers Paper 6, Print Film 7, B&W 3
    size_t fs[4] = {}, ps[3] = {};
    for (const ProfileChoice& c : a.films) {
        const Str sh = film_shelf(c);
        ++fs[sh == Str::ShelfNegative ? 0 : sh == Str::ShelfCine ? 1 : sh == Str::ShelfSlide ? 2 : 3];
        CHECK(sh == Str::ShelfNegative || sh == Str::ShelfCine || sh == Str::ShelfSlide || sh == Str::ShelfBw);
    }
    for (const ProfileChoice& c : a.prints) {
        const Str sh = paper_shelf(c);
        ++ps[sh == Str::ShelfPaper ? 0 : sh == Str::ShelfPrintFilm ? 1 : 2];
        CHECK(sh == Str::ShelfPaper || sh == Str::ShelfPrintFilm || sh == Str::ShelfBw);
    }
    CHECK(fs[0] == 33 && fs[1] == 16 && fs[2] == 21 && fs[3] == 9);
    CHECK(ps[0] == 6 && ps[1] == 7 && ps[2] == 3);
    CHECK(stock_in(a.films, "cinestill_800t").source == "negs" && stock_in(a.prints, "agfa_print_cp30").source == "negs");
    CHECK(stock_in(a.films, "kodak_vision2_500t").source == "otaru");
    // negs_paper_rows: the experimental paper has no grade table and sits on the B&W shelf; CP30 is a print film
    CHECK(stock_in(a.prints, "ilford_mgrc_deluxe_grade2").grades.empty() &&
          paper_shelf(stock_in(a.prints, "ilford_mgrc_deluxe_grade2")) == Str::ShelfBw);
    CHECK(paper_shelf(stock_in(a.prints, "agfa_print_cp30")) == Str::ShelfPrintFilm);
}

void test_bw_paper_for(const ProfileChoices& a) {
    CHECK(bw_paper_for(stock_in(a.films, "ilford_hp5_plus"), a) == "ilford_multigrade_iv_rc");   // its target is not listed: still
    CHECK(bw_paper_for(stock_in(a.films, "kodak_tri_x_400"), a) == "ilford_multigrade_iv_rc");   // its listed target
    CHECK(bw_paper_for(stock_in(a.films, "kodak_doublex"), a) == "kodak_2302");                   // cine
    CHECK(bw_paper_for(stock_in(a.films, "kodak_portra_400"), a) == stock_in(a.films, "kodak_portra_400").target_print);
    CHECK(bw_paper_for(ProfileChoice{}, a).empty());   // film None
    // P15d-R10: the experimental MG RC Deluxe 2 is the target of the B&W negs films but is never recommended
    CHECK(stock_in(a.films, "kodak_trix400_d76_8min").target_print == kBwExperimentalPaper);
    CHECK(bw_paper_for(stock_in(a.films, "kodak_trix400_d76_8min"), a) == "ilford_multigrade_iv_rc");
    CHECK(bw_paper_for(stock_in(a.films, "fujifilm_eterna_500"), a) == "kodak_2383");
    CHECK(bw_paper_for(stock_in(a.films, "fujifilm_superia_200"), a) == "fujifilm_crystal_archive_typeii");
    ProfileChoices no_mg = a;
    std::erase_if(no_mg.prints, [](const ProfileChoice& c) { return c.stock == "ilford_multigrade_iv_rc"; });
    CHECK(bw_paper_for(stock_in(a.films, "ilford_hp5_plus"), no_mg).empty());   // only when listed
}

void test_three_pairing(const ProfileChoices& a) {
    RenderSettings s = app_default_settings();
    s.film = "kodak_portra_400";
    s.print = "kodak_portra_endura";
    const ProfileChoice& hp5 = stock_in(a.films, "ilford_hp5_plus");
    const RenderSettings h = film_pick(s, hp5, a);
    CHECK(h.film == "ilford_hp5_plus" && h.print == "ilford_multigrade_iv_rc" && h.paper_grade == "2" && !h.scan_film);
    RenderSettings on_2302 = s;
    on_2302.print = "kodak_2302";
    CHECK(film_pick(on_2302, hp5, a).print == "kodak_2302");   // already B&W: stays
    CHECK(film_pick(on_2302, stock_in(a.films, "kodak_tri_x_400"), a).print == "ilford_multigrade_iv_rc");   // a listed target: always
    RenderSettings g5 = h;   // the same paper again keeps the grade; another paper starts at 2
    g5.paper_grade = "5";
    CHECK(film_pick(g5, hp5, a).paper_grade == "5");
    CHECK(film_pick(g5, stock_in(a.films, "kodak_portra_400"), a).print == "kodak_portra_endura" &&
          film_pick(g5, stock_in(a.films, "kodak_portra_400"), a).paper_grade == "2");
    // P15d-R10: Portra 400 / Portra Endura -> HP5 gets Multigrade IV RC at grade 2, not the experimental paper
    CHECK(h.print != kBwExperimentalPaper);
    // plan 13's doublex pairing
    CHECK(film_pick(s, stock_in(a.films, "kodak_doublex"), a).print == "kodak_2302");
}

// grade_reset: the paper's change takes the grade back to 2 in the same step, so one undo brings paper and grade back.
void test_grade_reset(const ProfileChoices& a) {
    using namespace std::chrono_literals;
    const auto t0 = std::chrono::steady_clock::time_point{} + 1000s;
    RenderSettings s = app_default_settings();
    s.film = "ilford_hp5_plus";
    s.print = "ilford_multigrade_iv_rc";
    s.paper_grade = "5";
    History h(s);
    RenderSettings next = s;
    next.print = "kodak_2302";   // the panel's paper pick
    next.print_development_time = std::nullopt;
    next.paper_grade = "2";
    CHECK(h.commit(next, "print", t0));
    const RenderSettings back = *h.undo();
    CHECK(back.print == "ilford_multigrade_iv_rc" && back.paper_grade == "5" && back == s);
    CHECK(paper_card_settings(s, "kodak_2302").paper_grade == "2");   // a paper card
    CHECK(film_card_settings(s, stock_in(a.films, "kodak_portra_400"), a).paper_grade == "2");
    // the row: only a paper with a grade table has chips (grade_row_hidden)
    RenderSettings col = app_default_settings();
    col.film = "kodak_portra_400";
    col.print = "kodak_portra_endura";
    CHECK(paper_grade_chips(a, col).empty());
    col.print = "kodak_2302";
    CHECK(paper_grade_chips(a, col).empty());
    CHECK(paper_grade_chips(a, s).size() == 7);
}

void test_default_chip(const ProfileChoices& a) {
    const std::vector<double> t{6.5, 9.5, 14};
    CHECK(development_index(t, std::nullopt, 6.5) == 0 && development_index(t, std::nullopt) == 1);
    CHECK(development_index(t, 9.5, 6.5) == 1);   // a chosen time wins over the default
    const std::vector<double> dx{4, 5, 6.5, 9, 12};
    CHECK(development_index(dx, std::nullopt) == 2 && development_index(dx, std::nullopt, std::nullopt) == 2);
    RenderSettings s = app_default_settings();
    s.film = "ilford_hp5_plus";
    s.print = "ilford_multigrade_iv_rc";
    CHECK(development_times(a, s, true) == t && default_development_time(a, s, true) == 6.5);
    CHECK(development_index(development_times(a, s, true), s.film_development_time, default_development_time(a, s, true)) == 0);
    CHECK(step_label("film_development_time", s, kAsShot, a) == L"Film Development 6.5 min");
    s.film_development_time = 9.5;
    CHECK(step_label("film_development_time", s, kAsShot, a) == L"Film Development 9.5 min");
}

void test_grade_labels(const ProfileChoices& a) {
    RenderSettings s = app_default_settings();
    s.paper_grade = "3";
    const Lang was = language();
    set_language(Lang::En);
    CHECK(step_label("paper_grade", s, kAsShot, a) == L"Paper Grade 3");
    s.paper_grade = "00";
    CHECK(step_label("paper_grade", s, kAsShot, a) == L"Paper Grade 00");
    set_language(Lang::Ko);
    s.paper_grade = "3";
    CHECK(step_label("paper_grade", s, kAsShot, a) == L"인화지 등급 3");
    set_language(was);
    const Control* c = find_control("paper_grade");
    CHECK(c && c->type == ControlType::Buttons && get_value(app_default_settings(), "paper_grade", kAsShot) == 3);
    RenderSettings t = app_default_settings();
    set_value(t, "paper_grade", 6, kAsShot);
    CHECK(t.paper_grade == "5" && get_value(t, "paper_grade", kAsShot) == 6);
    reset_value(t, "paper_grade", kAsShot);
    CHECK(t.paper_grade == "2");
    CHECK(tr(Str::SourceFotufilm, Lang::En) == L"Fotufilm" && tr(Str::SourceSpektraLab, Lang::Ko) == L"SpektraLab");
    CHECK(tr(Str::SourceFotufilmTip, Lang::En) == L"Fotufilm (MUAStudio Inc.), CC BY-SA 4.0, converted by negs");
    CHECK(tr(Str::SourceNegs, Lang::En) == L"negs" && tr(Str::SourceNegs, Lang::Ko) == L"negs");   // P15d-R12
    CHECK(tr(Str::SourceNegsTip, Lang::En) == L"negs (Noah Haasis): Fotufilm ports (MUAStudio Inc.), datasheet profiles, B&W expansion "
                                              L"(spektrafilm-rs contributors). CC BY-SA 4.0");
    CHECK(tr(Str::SourceNegsTip, Lang::Ko) == L"negs(Noah Haasis): Fotufilm 변환(MUAStudio Inc.), 데이터시트 프로필, 흑백 확장"
                                              L"(spektrafilm-rs 기여자). CC BY-SA 4.0");
}

}  // namespace

int main() {
    const std::vector<ListedProfile> listed = list_all_profiles(data_dir());
    const ProfileChoices all = read_profile_choices(listed, data_dir());
    test_three_folders(listed, all);
    test_bw_paper_for(all);
    test_three_pairing(all);
    test_grade_reset(all);
    test_default_chip(all);
    test_grade_labels(all);
    const ProfileChoices p = read_profile_choices(data_dir() / "profiles");
    test_choices(p);
    test_shelves(p);
    test_pairing(p);
    test_pick_resets_times(p);
    test_chip_table(p);
    test_labels(p);
    test_history(p);
    return check_result();
}
