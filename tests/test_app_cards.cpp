// app_cards (plan 11 task 7, P11-R11): the film and paper cards' settings, their key and the UI's LRU of card
// pictures. Pure: no window, no GPU; the profiles need the data.
#include <QImage>

#include <cmath>
#include <cstdio>
#include <string_view>

#include "app/cards.hpp"
#include "app/controls.hpp"
#include "app/library.hpp"
#include "engine/settings_json.hpp"
#include "engine/paths.hpp"
#include "tests/check.hpp"

using namespace otaru;
using namespace otaru::app;

namespace {

ProfileChoice film_of(const ProfileChoices& p, std::string_view stock) {
    for (const ProfileChoice& f : p.films)
        if (f.stock == stock) return f;
    return {};
}

// A photo's settings with a Tone Curve, grain on, +0.3 EV and a DIR gamma set.
RenderSettings photo() {
    RenderSettings s = app_default_settings();
    s.tone_curve.rgb.points = {{0, 0}, {0.5, 0.6}, {1, 1}};
    s.scene_curve.red.points = {{0, 0}, {0.5, 0.4}, {1, 1}};
    s.grain_active = true;
    s.grain_rms_scale = 2.0;
    s.exposure_ev = 0.3;
    s.dir_gamma_r_to_g = 0.5;
    s.edit.contrast = 20;   // the edit layer is the photo's own look too (plan 12 task 2)
    s.edit.vibrance = -30;
    return s;
}

void test_film_card(const ProfileChoices& p) {
    const RenderSettings s = photo();
    const RenderSettings c = film_card_settings(s, film_of(p, "kodak_gold_200"), p);
    CHECK(c.film == "kodak_gold_200");
    CHECK(c.print == "kodak_portra_endura");   // Gold 200's target_print (film_pick)
    CHECK(!c.scan_film);
    CHECK(c.tone_curve.identity());
    CHECK(c.edit == EditLayer{});
    CHECK(c.scene_curve == s.scene_curve);   // the photo's, only the Tone Curve is left out
    CHECK_EQ(c.exposure_ev, 0.3);
    CHECK(c.grain_active && c.grain_rms_scale == 2.0);
    CHECK(!c.dir_gamma_r_to_g);   // a film chosen: the film's DIR preset
    const RenderSettings slide = film_card_settings(s, film_of(p, "fujifilm_velvia_100"), p);
    CHECK(slide.scan_film && slide.print == s.print && slide.tone_curve.identity() && slide.edit == EditLayer{});
}

// P-N7: the None card is the photo with film None (film_card_settings of ProfileChoice{}), the Tone Curve and edit layer left out
// like every film card; it differs from the film cards' keys.
void test_none_card(const ProfileChoices& p) {
    RenderSettings s = photo();
    s = film_card_settings(s, film_of(p, "fujifilm_velvia_100"), p);
    s.tone_curve.rgb.points = {{0, 0}, {0.5, 0.6}, {1, 1}};
    s.edit.contrast = 20;
    s.exposure_ev = 0.3;
    CHECK(s.has_film() && s.scan_film);
    const RenderSettings c = film_card_settings(s, ProfileChoice{}, p);
    CHECK(!c.has_film() && !c.scan_film && c.tone_curve.identity() && c.edit == EditLayer{} && c.exposure_ev == 0.3);
    CHECK(card_key(7, c) != card_key(7, film_card_settings(s, film_of(p, "kodak_gold_200"), p)));
}

void test_paper_card() {
    RenderSettings s = photo();
    s.film = "fujifilm_provia_100f";
    s.scan_film = true;   // the photo scans its slide; the paper card prints it all the same
    const RenderSettings c = paper_card_settings(s, "kodak_2383");
    CHECK(c.print == "kodak_2383" && c.film == "fujifilm_provia_100f" && !c.scan_film);
    CHECK(c.tone_curve.identity() && c.edit == EditLayer{} && c.exposure_ev == 0.3 && !c.dir_gamma_r_to_g);
}

// cards_no_masks (plan 24, P24-R10): the film, None and paper cards leave the photo's masks out, as its edit layer; a card's key is
// then the key of the same photo without masks
void test_cards_no_masks(const ProfileChoices& p) {
    RenderSettings s = photo();
    Mask m;
    m.id = 1;
    m.edit.contrast = 30;
    MaskPart part;
    part.id = 2, part.kind = PartKind::radial;
    m.parts = {part};
    s.masks = {m};
    RenderSettings bare = s;
    bare.masks.clear();
    const RenderSettings film = film_card_settings(s, film_of(p, "kodak_gold_200"), p), none = film_card_settings(s, ProfileChoice{}, p),
                         paper = paper_card_settings(s, "kodak_2383");
    std::printf("cards_no_masks: masks %zu -> film %zu, None %zu, paper %zu\n", s.masks.size(), film.masks.size(), none.masks.size(),
                paper.masks.size());
    CHECK(film.masks.empty() && none.masks.empty() && paper.masks.empty());
    CHECK(film == film_card_settings(bare, film_of(p, "kodak_gold_200"), p) && paper == paper_card_settings(bare, "kodak_2383"));
    CHECK_EQ(card_key(7, film), card_key(7, film_card_settings(bare, film_of(p, "kodak_gold_200"), p)));
}

// Plan 13 (P13-R10 3): a card draws its stock at the default development time and the photo's camera filter.
void test_bw_cards(const ProfileChoices& p) {
    RenderSettings s = photo();
    s.camera_filter = "hoya_r1";
    s.film_development_time = 12;
    s.print_development_time = 9;
    const RenderSettings f = film_card_settings(s, film_of(p, "kodak_doublex"), p);
    CHECK(f.film == "kodak_doublex" && f.print == "kodak_2302" && !f.film_development_time && !f.print_development_time);
    CHECK(f.camera_filter == "hoya_r1");
    const RenderSettings c = paper_card_settings(s, "kodak_2302");
    CHECK(c.print == "kodak_2302" && !c.print_development_time && c.film_development_time == 12.0 && c.camera_filter == "hoya_r1");
}

// Plan 13b (P13b-R11, R12): the cards of the three data folders. source_items: the sources the panel gives CardItem::source (the strip
// itself needs a window: gui_bw_more); an upstream card has the default source, so it wears no tag. A Fotufilm film's card is the film
// on Multigrade at grade 2, even when the photo is on another grade.
void test_three_folder_cards() {
    const ProfileChoices a = read_profile_choices(list_all_profiles(data_dir()), data_dir());
    CHECK(a.failed.empty() && !a.films.empty() && !a.prints.empty());
    size_t upstream = 0, fotufilm = 0, spektralab = 0;
    for (const auto* list : {&a.films, &a.prints})
        for (const ProfileChoice& c : *list) {
            upstream += c.source == "spektrafilm";
            fotufilm += c.source == "fotufilm";
            spektralab += c.source == "spektralab";
        }
    CHECK(upstream == 31 && fotufilm == 5 && spektralab == 2 && ProfileChoice{}.source == "spektrafilm");
    RenderSettings s = photo();
    s.print = "ilford_multigrade_iv_rc";
    s.paper_grade = "5";
    const RenderSettings f = film_card_settings(s, film_of(a, "ilford_hp5_plus"), a);
    CHECK(f.film == "ilford_hp5_plus" && f.print == "ilford_multigrade_iv_rc" && f.paper_grade == "5");   // the same paper keeps the grade
    CHECK(film_card_settings(s, film_of(a, "kodak_portra_400"), a).paper_grade == "2");
    CHECK(paper_card_settings(s, "ilford_multigrade_iv_rc").paper_grade == "2");
}

// card_view (Task 7 review M6): fills the card, the longer side cropped evenly, inside the render.
void test_view() {
    const auto check = [](int w, int h, int cw, int ch) {
        const display::CanvasView v = card_view(w, h, cw, ch);
        const double vw = cw * v.scale, vh = ch * v.scale;   // the render's part the card shows
        CHECK(v.ox >= -1e-9 && v.oy >= -1e-9 && v.ox + vw <= w + 1e-9 && v.oy + vh <= h + 1e-9);
        CHECK(std::abs(vw - w) < 1e-9 || std::abs(vh - h) < 1e-9);   // one side whole
        CHECK_NEAR(v.ox, (w - vw) / 2, 1e-9);
        CHECK_NEAR(v.oy, (h - vh) / 2, 1e-9);
    };
    check(800, 533, 144, 122);   // landscape: the sides cropped
    check(533, 800, 144, 122);   // portrait: top and bottom cropped
    check(800, 800, 144, 122);   // square into a wider card
    const display::CanvasView l = card_view(800, 533, 144, 122);
    CHECK_NEAR(l.scale, 533.0 / 122, 1e-12);
    CHECK_NEAR(l.oy, 0.0, 1e-12);
    CHECK(l.ox > 0);
    const display::CanvasView p = card_view(533, 800, 144, 122);
    CHECK_NEAR(p.scale, 533.0 / 144, 1e-12);
    CHECK_NEAR(p.ox, 0.0, 1e-12);
    CHECK(p.oy > 0);
    const display::CanvasView s = card_view(100, 100, 50, 50);
    CHECK(s.scale == 2 && s.ox == 0 && s.oy == 0);
}

void test_key() {
    const RenderSettings s = photo();
    CHECK_EQ(card_key(7, s), card_key(7, s));
    CHECK(card_key(7, s) != card_key(8, s));
    RenderSettings t = s;
    t.grain_seed += 1;
    CHECK(card_key(7, s) != card_key(7, t));
    t = s;
    t.print = "kodak_2383";
    CHECK(card_key(7, s) != card_key(7, t));
    // plan 15c task 3 (T2-M2, T2-M3): the identity geometry is not in the key text (the pre-15c key), another one changes it
    nlohmann::json pre = render_settings_json(s);
    pre.erase("geometry");
    std::string bytes(8, '\0');
    bytes[0] = 7;
    CHECK_EQ(card_key(7, s), fnv1a64(bytes + pre.dump()));
    t = s;
    t.geometry.turn = 2;
    CHECK(card_key(7, s) != card_key(7, t));
    t = s;
    t.geometry.angle = 0.5;
    CHECK(card_key(7, s) != card_key(7, t));
}

void test_lru() {
    const auto img = [](int w) { return QImage(w, 1, QImage::Format_RGB32); };
    CardCache c(2);
    CHECK(!c.find(1));
    c.put(1, img(1));
    c.put(2, img(2));
    CHECK(c.find(1) && c.find(1)->width() == 1);   // 1 used last: 2 is the oldest
    c.put(3, img(3));
    CHECK(!c.find(2));
    CHECK(c.find(1) && c.find(3) && c.find(3)->width() == 3);
    c.put(1, img(4));   // a key put again: replaced, not doubled
    CHECK(c.find(1) && c.find(1)->width() == 4 && c.find(3));
}

}  // namespace

int main() {
    const ProfileChoices p = read_profile_choices(data_dir() / "profiles");
    test_film_card(p);
    test_none_card(p);
    test_paper_card();
    test_cards_no_masks(p);
    test_bw_cards(p);
    test_three_folder_cards();
    test_key();
    test_view();
    test_lru();
    return check_result();
}
