#include <QComboBox>
#include <QCoreApplication>
#include <QKeyEvent>
#include <QScrollBar>

#include <algorithm>
#include <cstdio>
#include <memory>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "app/auto_exposure.hpp"
#include "app/canvas_widget.hpp"
#include "app/card_strip.hpp"
#include "app/cards.hpp"
#include "app/controls.hpp"
#include "app/library.hpp"
#include "app/main_window.hpp"
#include "app/panel.hpp"
#include "app/platform.hpp"
#include "app/selftest.hpp"
#include "app/selftest_util.hpp"
#include "app/slider_row.hpp"
#include "engine/paths.hpp"

namespace otaru::app {

// --selftest-cards <photo> (plan 11 task 7, P11-R11; the GPU side only, Task 8 adds the card rows): the app as in normal
// use, shown without activation over the screen's work area, a RealMouseGuard on it, starting from
// app_default_settings() (auto exposure off). Once the photo's film render (Load) is on screen and its as-shot light has
// reached the panel, Card jobs are posted to the GPU thread one at a time (the next once the last CardImage arrived
// through MainWindow::on_card), each kCardW x kCardH device px (96 x 81 logical px at 150 %):
// - cards: the 20 film cards (film_card_settings) and the 8 paper cards (paper_card_settings) of the panel's settings:
//   all arrive, each of the size asked, its key and bgra size right; at least 10 different pictures (distinct). From the
//   frame log's Card frames: card_ms (start -> picture on the host; median, p90, max; film and paper medians apart: a
//   film's first card pays its film constants) and render_ms (start -> render_gpu done, median), none presented; the
//   panel's settings unchanged.
// - failed (Task 7 review I1): a Card whose settings digest refuses (exposure_ev 50) gets exactly one CardImage, 0x0
//   and failed; the next card still arrives with its picture.
// - burst (review M3): one Card posted (the GPU thread busy with it), then 20 more back to back: at most 2 Card jobs
//   of the burst run (one slot), and the last one's picture arrives.
// - screen (review M4): a View captured before the cards and one after the burst: the same canvas pixels, and the
//   later View frame's settings are the panel's (cards never touch the screen's render).
// - drag_quiet: P7-R11's exposure drag (slider_script) with one more Card posted 6 ms into it, so that it runs when the
//   first move arrives (8 ms); no card asked after it.
//   No Card job starts between the drag's first Drag frame and its last Drag/Release frame (WRONG otherwise). Recorded:
//   that card's card_ms, the first move -> its end (overlap_ms; > 0: the first Drag frame waited for it), the first
//   Drag frame's event -> present (first_drag_ms) and start -> present (first_frame_ms), the Drag frames' median
//   start -> present (drag_frame_ms).
// - switch: with the GPU thread idle, a Card posted and 2 ms later (it runs) two more (one slot: the last replaces the
//   second), then the same photo opened again (a new generation) and one more Card of the old generation posted: none
//   of the old generation's CardImages reaches on_card after the open, and at least one old Card job ran and sent its
//   picture (old_ran >= 1, else the step tested nothing); once the new Load is on screen a Card of the new generation
//   arrives with its size. An old Card counts in old_ran when its picture was on the host after the open (review M2).
// - gamut (review M5): a Velvia film card in Oklch and again in CAM16 (MainWindow::set_gamut_option): the two pictures
//   differ (the card pipeline takes the output gamut too).
// - budget_usage_mib (the highest after any job, `two`'s watch line), device_peak_mib, validation_errors (with
//   --validate: 0), the user's app.json and catalogs unchanged (config_stamp, F22).
// Exit 0 when every check passes, 2 when the photo cannot be loaded, else 1.
int selftest_cards(const Options& o) {
    constexpr int kCardW = 144, kCardH = 122;
    const ConfigStamp stamp = config_stamp();
    const auto deadline = Clock::now() + std::chrono::seconds(150);
    bool film = false;
    std::optional<Clock::time_point> last_release;
    std::optional<RenderSettings> view_settings;   // the last View frame's of this photo
    std::wstring error;
    std::vector<CardImage> got;
    MainWindow w(/*activate=*/false);
    if (!w.start_rendering(o.validate)) {
        print_line("selftest-cards: " + narrow(w.status()), o.report);
        w.close();
        return 1;
    }
    w.set_card_requests(false);   // the first phases post their own Card jobs; the rows' phases turn the window's on
    start_on_film(w);   // film None opens the app now; these cards are of a film photo (Portra 400, carried into every open)
    w.show();
    cover_work_area(w);
    RealMouseGuard guard(&w);
    w.on_frame = [&](const FrameTimes& f) {
        if (f.generation != w.generation()) return;
        if (f.kind == JobKind::Load) film = true;
        if (f.kind == JobKind::Release) last_release = f.event;
        if (f.kind == JobKind::View) view_settings = f.settings;
    };
    w.on_load_error = [&](const std::wstring& text) { error = text; };
    w.on_card = [&](const CardImage& c) { got.push_back(c); };
    Panel& panel = w.adjustments();
    const bool ready = pump_until([&] { return w.renderer()->ready(); }, deadline);
    w.open_photo(o.photo);
    const bool shown = ready && pump_until([&] { return (film && panel.photo()) || !error.empty(); }, deadline);
    if (!error.empty() || !shown) {
        print_line(!error.empty() ? "selftest-cards: load error: " + narrow(error)
                                  : "selftest-cards: timeout before the film render: " + narrow(w.status()),
                   o.report);
        w.close();
        return error.empty() ? 1 : 2;
    }

    const uint64_t photo_key = fnv1a64(u8(o.photo));   // a stand-in: the cards of one photo
    const auto post = [&](const RenderSettings& s, Clock::time_point event = Clock::now()) {
        Job j;
        j.kind = JobKind::Card;
        j.generation = w.generation();
        j.settings = s;
        j.card_w = kCardW, j.card_h = kCardH;
        j.card_key = card_key(photo_key, s);
        j.event = event;
        w.renderer()->post(std::move(j));
        return card_key(photo_key, s);
    };
    // One card, posted and waited for (at most `wait`, and not past the deadline): its CardImage, or nullopt.
    const auto request = [&](const RenderSettings& s,
                             std::chrono::seconds wait = std::chrono::seconds(30)) -> std::optional<CardImage> {
        const size_t before = got.size();
        post(s);
        const auto until = std::min(deadline, Clock::now() + wait);
        if (!pump_until([&] { return got.size() > before; }, until)) return std::nullopt;
        return got.back();
    };

    // The canvas as a View draws it now (capture_canvas posts the View): its pixels' FNV-1a, 0 at the deadline.
    const auto screen = [&]() -> uint64_t {
        std::optional<uint64_t> hash;
        view_settings.reset();
        w.capture_canvas([&](const NavImage& n) {
            hash = fnv1a64({reinterpret_cast<const char*>(n.bgra.data()), n.bgra.size() * 4});
        });
        return pump_until([&] { return hash && view_settings; }, deadline) ? *hash : 0;
    };
    const uint64_t screen_before = screen();

    // cards
    const RenderSettings photo = panel.settings();
    const ProfileChoices& p = panel.profiles();
    const auto cards_from = Clock::now();
    std::vector<RenderSettings> asked;
    for (const ProfileChoice& f : p.films) asked.push_back(film_card_settings(photo, f, p));
    const size_t films = asked.size();
    for (const ProfileChoice& c : p.prints) asked.push_back(paper_card_settings(photo, c.stock));
    size_t arrived = 0, sized = 0;
    std::set<uint64_t> pictures;
    for (const RenderSettings& s : asked) {
        const std::optional<CardImage> c = request(s);
        if (!c) break;
        ++arrived;
        if (c->width == kCardW && c->height == kCardH && c->bgra.size() == size_t(kCardW) * kCardH &&
            c->key == card_key(photo_key, s) && c->generation == w.generation())
            ++sized;
        pictures.insert(fnv1a64({reinterpret_cast<const char*>(c->bgra.data()), c->bgra.size() * 4}));
    }
    std::vector<double> card_ms, film_ms, paper_ms, render_ms;
    size_t presented = 0;
    {
        size_t i = 0;
        for (const FrameTimes& f : w.renderer()->frames()) {
            if (f.kind != JobKind::Card || f.start < cards_from) continue;
            if (f.presented != Clock::time_point{}) ++presented;
            card_ms.push_back(ms_of(f.canvas - f.start));
            render_ms.push_back(ms_of(f.rendered - f.start));
            (i++ < films ? film_ms : paper_ms).push_back(card_ms.back());
        }
    }
    const bool cards_ok = arrived == asked.size() && sized == asked.size() && pictures.size() >= 10 && presented == 0 &&
                          card_ms.size() == asked.size() && panel.settings() == photo;

    // failed
    RenderSettings bad = photo;
    bad.exposure_ev = 50;   // digest: |exposure_ev| <= 20
    const uint64_t bad_key = card_key(photo_key, bad);
    const std::optional<CardImage> refused = request(bad, std::chrono::seconds(10));   // no reply: WRONG, not a hang
    const std::optional<CardImage> after_bad = request(asked.back());
    const size_t bad_replies = size_t(std::count_if(got.begin(), got.end(), [&](const CardImage& c) {
        return c.key == bad_key;
    }));
    const bool failed_quiet = !w.status().starts_with(app::tr(Str::ErrorGpu));   // Task 8: no GPU error on the status line
    const bool failed_ok = failed_quiet && refused && refused->key == bad_key && refused->failed && refused->width == 0 &&
                           bad_replies == 1 && after_bad && !after_bad->failed && after_bad->width == kCardW &&
                           after_bad->key == card_key(photo_key, asked.back()) && panel.settings() == photo;

    // burst
    post(asked.front());   // the GPU thread busy with it
    const auto burst_from = Clock::now();
    uint64_t burst_last = 0;
    for (int i = 0; i < 20; ++i) {
        RenderSettings s = photo;
        s.exposure_ev = 0.01 * (i + 1);
        burst_last = post(s, Clock::now());
    }
    const bool burst_arrived = pump_until(
        [&] { return std::any_of(got.begin(), got.end(), [&](const CardImage& c) { return c.key == burst_last; }); },
        deadline);
    size_t burst_frames = 0;
    for (const FrameTimes& f : w.renderer()->frames())
        if (f.kind == JobKind::Card && f.event >= burst_from) ++burst_frames;
    const bool burst_ok = burst_arrived && burst_frames >= 1 && burst_frames <= 2;

    // screen
    const uint64_t screen_after = screen();
    const bool screen_ok = screen_before != 0 && screen_after == screen_before && view_settings &&
                           *view_settings == panel.settings() && panel.settings() == photo;

    // drag_quiet
    const Control* exposure = find_control("exposure_ev");
    SliderRow* row = panel.slider("exposure_ev");
    panel.ensureWidgetVisible(row);
    settle(100);
    std::vector<QEvent::Type> types;
    const std::vector<Post> script = slider_script(row, *exposure, types);
    std::vector<Clock::time_point> stamps;
    Clock::time_point quiet_card_event{};   // posted 6 ms into the script: running when the first move (8 ms) arrives
    QTimer::singleShot(6, Qt::PreciseTimer, [&] {
        quiet_card_event = Clock::now();
        post(film_card_settings(photo, p.films.front(), p), quiet_card_event);
    });
    const bool driven = drive(script, deadline, &stamps);
    const bool settled = driven && pump_until([&] { return last_release && *last_release >= stamps.back(); },
                                              std::min(deadline, Clock::now() + std::chrono::seconds(5)));
    Clock::time_point first_move{};
    for (size_t i = 0; i < types.size() && i < stamps.size(); ++i)
        if (types[i] == QEvent::MouseMove) {
            first_move = stamps[i];
            break;
        }
    const FrameTimes* quiet_card = nullptr;
    const FrameTimes* first_drag = nullptr;
    const FrameTimes* last_drawn = nullptr;
    std::vector<double> drag_frame_ms;
    const std::vector<FrameTimes> log = w.renderer()->frames();
    for (const FrameTimes& f : log) {
        if (f.kind == JobKind::Card && f.event == quiet_card_event) quiet_card = &f;
        if (f.generation != w.generation() || stamps.empty() || f.start < stamps.front()) continue;
        if (f.kind == JobKind::Drag && f.presented != Clock::time_point{}) {
            if (!first_drag) first_drag = &f;
            drag_frame_ms.push_back(ms_of(f.presented - f.start));
        }
        if (f.kind == JobKind::Drag || f.kind == JobKind::Release) last_drawn = &f;
    }
    size_t cards_between = 0;
    if (first_drag && last_drawn)
        for (const FrameTimes& f : log)
            if (f.kind == JobKind::Card && f.start > first_drag->start && f.start < last_drawn->start) ++cards_between;
    const bool quiet_ok = settled && quiet_card && first_drag && last_drawn && cards_between == 0 &&
                          quiet_card->start < first_drag->start;
    const double quiet_card_ms = quiet_card ? ms_of(quiet_card->canvas - quiet_card->start) : -1;
    const double overlap_ms =
        quiet_card && first_move != Clock::time_point{} ? ms_of(quiet_card->canvas - first_move) : -1;
    const double first_drag_ms = first_drag ? ms_of(first_drag->presented - first_drag->event) : -1;
    const double first_frame_ms = first_drag ? ms_of(first_drag->presented - first_drag->start) : -1;

    // switch
    const uint64_t old_gen = w.generation();
    const RenderSettings now = panel.settings();
    settle(300);   // the GPU thread idle: the first card below runs at once
    for (int i = 0; i < 3; ++i) {
        post(paper_card_settings(now, p.prints[size_t(i)].stock));
        if (i == 0) settle(2);   // it is running when the photo is opened again
    }
    film = false;
    const auto open_at = Clock::now();
    w.open_photo(o.photo);
    const uint64_t new_gen = w.generation();
    {
        Job j;   // an old generation's card posted after the open
        j.kind = JobKind::Card;
        j.generation = old_gen;
        j.settings = now;
        j.card_w = kCardW, j.card_h = kCardH;
        w.renderer()->post(std::move(j));
    }
    const size_t before_switch = got.size();
    const bool reloaded = pump_until([&] { return film || !error.empty(); }, deadline) && error.empty();
    settle(300);
    const bool no_old = std::none_of(std::next(got.begin(), long(before_switch)), got.end(),
                                     [&](const CardImage& c) { return c.generation == old_gen; });
    size_t old_ran = 0;
    for (const FrameTimes& f : w.renderer()->frames())
        if (f.kind == JobKind::Card && f.generation == old_gen && f.canvas > open_at) ++old_ran;
    const std::optional<CardImage> fresh = reloaded ? request(paper_card_settings(panel.settings(), "kodak_2383"))
                                                    : std::nullopt;
    // old_ran >= 1: an old card was sent after the open (MainWindow dropped it), else the step tested nothing
    const bool switch_ok = reloaded && no_old && old_ran >= 1 && fresh && fresh->generation == new_gen &&
                           fresh->width == kCardW && fresh->height == kCardH;

    // gamut
    RenderSettings slide = panel.settings();
    for (const ProfileChoice& f : p.films)
        if (f.stock == "fujifilm_velvia_100") slide = film_card_settings(panel.settings(), f, p);
    const std::optional<CardImage> oklch = request(slide);
    w.set_gamut_option(OutputGamut::Cam16Classic);
    const std::optional<CardImage> cam16 = request(slide);
    const bool gamut_ok = oklch && cam16 && oklch->width == kCardW && cam16->width == kCardW &&
                          oklch->bgra != cam16->bgra;

    // ---- Task 8 (P11-R12): the card rows under the Film & Paper boxes; the window asks for the cards itself ----------
    CardStrip* const film_row = panel.film_cards();
    CardStrip* const paper_row = panel.paper_cards();
    struct Ask {
        bool film;
        std::string stock;
        RenderSettings s;
        Clock::time_point at;
    };
    std::vector<Ask> asks;
    w.on_card_request = [&](bool f, const std::string& st, const RenderSettings& s) {
        asks.push_back({f, st, s, Clock::now()});
    };
    const auto complete = [&](int seconds = 60) {
        return pump_until([&] { return w.cards_complete(); },
                          std::min(deadline, Clock::now() + std::chrono::seconds(seconds)));
    };
    const History& hist = w.history();
    const size_t total_cards = film_row->size() + paper_row->size();
    const auto click_card = [&](CardStrip* row, const std::string& stock) {
        const size_t i = *row->index_of(stock);
        row->set_scroll(std::max(0, int(row->card_rect(i).left() + row->scroll() - theme::kPanelPad)));
        const QPointF c = row->card_rect(i).center();
        return drive({{row, mouse(row, QEvent::MouseButtonPress, c)}, {row, mouse(row, QEvent::MouseButtonRelease, c), 8}},
                     deadline);
    };
    const Vec2 as_shot = panel.photo().value_or(Vec2{});

    // rows + visible_first: the film row scrolled to its far end, so that the cards asked for first are not the row's
    // first; with auto exposure off nothing is metered
    panel.ensureWidgetVisible(film_row);
    film_row->set_scroll(film_row->scroll_bar()->maximum());
    settle(50);
    const uint64_t meters_before = meter_calls();
    std::set<std::string> visible_stocks;
    for (const size_t i : film_row->visible()) visible_stocks.insert(film_row->item(i).stock);
    w.set_card_requests(true);
    const bool rows_done = complete();
    bool first_visible = !visible_stocks.empty() && asks.size() >= visible_stocks.size();
    for (size_t j = 0; first_visible && j < visible_stocks.size(); ++j)
        first_visible = asks[j].film && visible_stocks.contains(asks[j].stock);
    const bool scrolled_away = !visible_stocks.contains(film_row->item(0).stock);
    size_t pictured = 0;
    for (CardStrip* row : {film_row, paper_row})
        for (size_t i = 0; i < row->size(); ++i)
            if (row->has_picture(i) && row->picture(i).size() == row->device_card() && row->picture_key(i) != 0) ++pictured;
    const bool rows_ok = rows_done && pictured == total_cards && asks.size() <= total_cards && asks.size() + 2 >= total_cards &&
                         meter_calls() == meters_before && film_row->size() == panel.profiles().films.size() + 1 &&   // + the None card (P-N7)
                         paper_row->size() == panel.profiles().prints.size();
    const bool visible_first_ok = first_visible && scrolled_away;

    // dot: only the recommended paper (the film's target_print) has the film maker's dot, drawn on the card
    const auto dot_pixel = [&](size_t i) {
        const QImage img = paper_row->grab().toImage();
        const double r = img.width() / double(paper_row->width());
        const QRectF c = paper_row->card_rect(i);
        return img.pixelColor(int((c.left() + theme::kStockNamePad + theme::kStockDot / 2.0) * r),
                              int((c.bottom() - theme::kStockNamePad - theme::kStockDot / 2.0) * r));
    };
    // the dot leads the name in the caption, in the film's SpektraLab swatch colour (Portra 400's #d8a27a)
    const QColor swatch = film_swatch("kodak_portra_400");
    const auto yellow = [&](const QColor& c) {
        return std::abs(c.red() - swatch.red()) < 8 && std::abs(c.green() - swatch.green()) < 8 &&
               std::abs(c.blue() - swatch.blue()) < 8;
    };
    bool dot_ok = paper_row->recommended() == "kodak_portra_endura" && !panel.profiles().films.empty() &&
                  swatch == QColor::fromRgb(0xd8a27a);
    {
        const size_t rec = *paper_row->index_of("kodak_portra_endura");
        paper_row->set_scroll(std::max(0, int(paper_row->card_rect(rec).left() + paper_row->scroll() - theme::kPanelPad)));
        settle(20);
        size_t other = rec == 0 ? 1 : 0;
        for (const size_t i : paper_row->visible())
            if (i != rec) other = i;
        dot_ok = dot_ok && yellow(dot_pixel(rec)) && !yellow(dot_pixel(other));
    }

    // pick_paper: a paper card is one step, "Paper Kodak 2383", the film and the switch as they were
    RenderSettings with_gamma = panel.settings();   // a DIR gamma set: a pick unsets it, its undo brings it back
    with_gamma.dir_gamma_r_to_g = 0.5;
    panel.set_settings(with_gamma);
    w.settings_changed(with_gamma, Change{"dir_gamma_r_to_g"});
    const RenderSettings before_paper = panel.settings();
    const size_t hp = hist.position();
    const bool clicked_paper = click_card(paper_row, "kodak_2383");
    const std::wstring paper_label =
        hist.steps() > hp ? step_label(hist.step(hp).control, hist.step(hp).settings, as_shot, panel.profiles()) : L"-";
    const size_t paper_at = hist.position(), paper_steps = hist.steps();
    bool pick_paper_ok =
        before_paper.dir_gamma_r_to_g == 0.5 && !panel.settings().dir_gamma_r_to_g &&
        clicked_paper && hist.position() == hp + 1 && hist.steps() == hp + 1 && panel.settings().print == "kodak_2383" &&
        panel.settings().film == before_paper.film && panel.settings().scan_film == before_paper.scan_film &&
        paper_row->current() == "kodak_2383" && panel.shows(panel.settings()) && w.settings() == panel.settings() &&
        step_label(hist.step(hp).control, hist.step(hp).settings, as_shot, panel.profiles()) == L"Paper Vision 2383";

    const RenderSettings after_paper = panel.settings();
    w.action(Act::Undo)->trigger();
    pick_paper_ok = pick_paper_ok && hist.position() == hp && panel.settings() == before_paper &&
                    panel.settings().dir_gamma_r_to_g == 0.5 && panel.shows(before_paper) &&
                    paper_row->current() == before_paper.print;
    w.action(Act::Redo)->trigger();
    pick_paper_ok = pick_paper_ok && hist.position() == hp + 1 && panel.settings() == after_paper &&
                    panel.shows(after_paper) && paper_row->current() == "kodak_2383";

    // pick_film: Gold 200 is one step, "Film Gold 200", with its recommended paper (Portra Endura, back from 2383), the
    // film box showing it too; one undo takes back both
    const RenderSettings before_film = panel.settings();
    const size_t hf = hist.position();
    const bool clicked_film = click_card(film_row, "kodak_gold_200");
    const auto* film_box = qobject_cast<const QComboBox*>(panel.control_widget("film"));
    const auto* print_box = qobject_cast<const QComboBox*>(panel.control_widget("print"));
    const auto index_of = [&](const std::vector<ProfileChoice>& list, std::string_view stock) {
        return int(std::find_if(list.begin(), list.end(), [&](const ProfileChoice& c) { return c.stock == stock; }) -
                   list.begin());
    };
    bool pick_film_ok =
        clicked_film && hist.position() == hf + 1 && hist.steps() == hf + 1 && panel.settings().film == "kodak_gold_200" &&
        panel.settings().print == "kodak_portra_endura" && !panel.settings().scan_film && film_box && print_box &&
        film_box->currentIndex() == index_of(panel.profiles().films, "kodak_gold_200") + 1 &&   // None is item 0
        print_box->currentIndex() == index_of(panel.profiles().prints, "kodak_portra_endura") &&
        film_row->current() == "kodak_gold_200" && paper_row->current() == "kodak_portra_endura" &&
        paper_row->recommended() == "kodak_portra_endura" && w.settings() == panel.settings() &&
        step_label(hist.step(hf).control, hist.step(hf).settings, as_shot, panel.profiles()) == L"Film Gold 200";
    const RenderSettings after_film = panel.settings();
    w.action(Act::Undo)->trigger();
    pick_film_ok = pick_film_ok && hist.position() == hf && panel.settings() == before_film && panel.shows(before_film) &&
                   film_row->current() == before_film.film && paper_row->current() == "kodak_2383";
    w.action(Act::Redo)->trigger();   // and back again: both the film and its recommended paper
    pick_film_ok = pick_film_ok && hist.position() == hf + 1 && panel.settings() == after_film && panel.shows(after_film);
    w.action(Act::Undo)->trigger();
    pick_film_ok = pick_film_ok && hist.position() == hf && panel.settings() == before_film;

    // pick_slide: a slide turns scan_film on and leaves the paper as it is; no paper is recommended for it
    const RenderSettings before_slide = panel.settings();
    const size_t hs = hist.position();
    const bool clicked_slide = click_card(film_row, "fujifilm_provia_100f");
    bool pick_slide_ok = clicked_slide && hist.position() == hs + 1 && panel.settings().film == "fujifilm_provia_100f" &&
                         panel.settings().scan_film && panel.settings().print == before_slide.print &&
                         paper_row->recommended().empty() && panel.shows(panel.settings());
    w.action(Act::Undo)->trigger();
    pick_slide_ok = pick_slide_ok && hist.position() == hs && panel.settings() == before_slide;

    // keys: the rows take no focus; ←/→ over a card row stay the window's (the photo browse), no key is theirs
    const bool keys_ok = [&] {
        for (const int k : {Qt::Key_Left, Qt::Key_Right}) {
            QKeyEvent over(QEvent::ShortcutOverride, k, Qt::NoModifier, QString());
            over.ignore();
            QCoreApplication::sendEvent(film_row, &over);
            if (over.isAccepted()) return false;
        }
        return film_row->focusPolicy() == Qt::NoFocus && paper_row->focusPolicy() == Qt::NoFocus &&
               w.focusWidget() != film_row && w.focusWidget() != paper_row &&
               w.action(Act::PrevPhoto)->shortcuts().contains(QKeySequence(Qt::Key_Left)) &&
               w.action(Act::NextPhoto)->shortcuts().contains(QKeySequence(Qt::Key_Right));
    }();

    // drag_cards: no card is asked for while a slider is held; they come after the let-go, for the new settings
    settle(300);
    SliderRow* drag_row = panel.slider("exposure_ev");
    panel.ensureWidgetVisible(drag_row);
    settle(100);
    std::vector<QEvent::Type> drag_types;
    const std::vector<Post> drag_script = slider_script(drag_row, *exposure, drag_types);
    std::vector<Clock::time_point> drag_stamps;
    asks.clear();
    const bool drag_driven = drive(drag_script, deadline, &drag_stamps);
    size_t asked_while_held = 0;
    for (const Ask& a : asks)
        if (a.at >= drag_stamps.front() && a.at <= drag_stamps.back()) ++asked_while_held;
    const size_t asked_before_release = asks.size();
    const bool drag_refreshed = complete();
    const bool drag_cards_ok = drag_driven && asked_while_held == 0 && drag_refreshed && asks.size() > asked_before_release + 10 &&
                               panel.settings().exposure_ev != before_slide.exposure_ev;

    // held_still (review I3a): a slider pressed, moved once and then held still for 400 ms (past the quiet time): no card
    SliderRow* const held_row = drag_row;
    const double ht0 = slider_t(*exposure, held_row->value());
    const double ht1 = ht0 + (ht0 <= 0.5 ? 0.05 : -0.05);
    asks.clear();
    std::vector<Clock::time_point> held_stamps;
    const bool held_driven =
        drive({{held_row, mouse(held_row, QEvent::MouseButtonPress, held_row->point_at(ht0))},
               {held_row, mouse(held_row, QEvent::MouseMove, held_row->point_at(ht1)), 8},
               {held_row, mouse(held_row, QEvent::MouseButtonRelease, held_row->point_at(ht1)), 400}},
              deadline, &held_stamps);
    size_t asked_held_still = 0;
    for (const Ask& a : asks)
        if (a.at >= held_stamps.front() && a.at <= held_stamps.back()) ++asked_held_still;
    const bool held_still_ok = held_driven && asked_held_still == 0 && complete() && !asks.empty();

    // canvas_hold (review I3b): the canvas pressed and moved past the drag threshold, held 400 ms while the settings
    // change (cards are wanted): no card until the let-go
    CanvasWidget* const cv = w.canvas();
    const auto send = [](QWidget* to, QEvent* e) {
        const std::unique_ptr<QEvent> owned(e);
        QCoreApplication::sendEvent(to, e);
    };
    send(cv, mouse(cv, QEvent::MouseButtonPress, QPointF(60, 60)));
    send(cv, mouse(cv, QEvent::MouseMove, QPointF(90, 60)));
    const bool canvas_held = cv->dragging();
    RenderSettings moved = w.settings();
    moved.exposure_ev += 0.1;
    panel.set_settings(moved);
    w.settings_changed(moved, Change{"exposure_ev"});
    asks.clear();
    settle(400);
    const size_t asked_canvas_hold = asks.size();
    send(cv, mouse(cv, QEvent::MouseButtonRelease, QPointF(90, 60)));
    const bool canvas_hold_ok = canvas_held && asked_canvas_hold == 0 && complete() && !asks.empty();

    // retry: settings the GPU thread refuses (exposure_ev 50) fail every card; each is asked for twice (once more, later)
    // and then not again; the row shows the quiet placeholder; the cards come back with good settings
    const RenderSettings good = w.settings();
    RenderSettings refused_settings = good;
    refused_settings.exposure_ev = 50;
    asks.clear();
    w.settings_changed(refused_settings, Change{});
    std::map<uint64_t, size_t> per_settings;
    const auto count_asks = [&] {
        per_settings.clear();
        for (const Ask& a : asks) ++per_settings[card_key(1, a.s)];
    };
    pump_until([&] { count_asks(); return per_settings.size() >= total_cards - 2 &&
                                         std::all_of(per_settings.begin(), per_settings.end(), [](const auto& e) { return e.second >= 2; }); },
               std::min(deadline, Clock::now() + std::chrono::seconds(30)));
    settle(1300);   // a third try would show now
    count_asks();
    size_t failed_cells = 0;
    for (CardStrip* row : {film_row, paper_row})
        for (size_t i = 0; i < row->size(); ++i) failed_cells += row->failed(i) && !row->has_picture(i) ? 1 : 0;
    bool retry_ok = per_settings.size() >= total_cards - 2 &&
                    std::all_of(per_settings.begin(), per_settings.end(), [](const auto& e) { return e.second == 2; }) &&
                    failed_cells >= total_cards - 2 && !w.cards_complete();
    asks.clear();
    w.settings_changed(good, Change{});
    retry_ok = complete() && retry_ok;

    // epoch: a change of the output gamut drops every picture made in the other (and one in flight across it); the
    // row's Velvia card is then the picture a direct render in the new gamut makes
    size_t epoch_diff = 0;
    std::string epoch_direct = "not run";
    // the card of `stock` as shown, against a direct Card job of its settings at the row's own card size (96 x 81 at ratio
    // 1; the phases above ask for 144 x 122); the window's own requests off meanwhile
    const auto shows_direct = [&](CardStrip* row, const std::string& stock, const RenderSettings& settings) {
        epoch_diff = 0;
        w.set_card_requests(false);
        const size_t before_direct = got.size();
        Job j;
        j.kind = JobKind::Card;
        j.generation = w.generation();
        j.settings = settings;
        j.card_w = row->device_card().width(), j.card_h = row->device_card().height();
        j.card_key = card_key(photo_key, j.settings);
        j.event = Clock::now();
        w.renderer()->post(std::move(j));
        std::optional<CardImage> direct;
        if (pump_until([&] { return got.size() > before_direct; }, std::min(deadline, Clock::now() + std::chrono::seconds(30))))
            direct = got.back();
        w.set_card_requests(true);
        const QImage& shown = row->picture(*row->index_of(stock));
        epoch_direct = direct ? std::to_string(direct->width) + "x" + std::to_string(direct->height) +
                                    (direct->failed ? "f" : "") + " vs " + std::to_string(shown.width()) + "x" +
                                    std::to_string(shown.height())
                              : "none";
        if (!direct || direct->width != shown.width() || direct->height != shown.height()) return false;
        for (size_t i = 0; i < direct->bgra.size(); ++i)
            if (direct->bgra[i] != reinterpret_cast<const uint32_t*>(shown.constBits())[i]) ++epoch_diff;
        return epoch_diff == 0;
    };
    asks.clear();
    w.set_gamut_option(OutputGamut::Oklch);   // the gamut phase left Cam16
    const bool epoch_done = complete();
    std::optional<RenderSettings> velvia_settings;
    for (const Ask& a : asks)
        if (a.film && a.stock == "fujifilm_velvia_100") velvia_settings = a.s;
    bool epoch_ok = epoch_done && velvia_settings && asks.size() + 2 >= total_cards && w.cards_cached() >= 20;
    if (epoch_ok) epoch_ok = shows_direct(film_row, "fujifilm_velvia_100", *velvia_settings);

    // epoch_flight (review I3c): a card in flight when the gamut changes again (its reply may be a picture of the gamut
    // just left): that card is asked again, and its final picture is the direct render in the gamut now
    asks.clear();
    w.set_gamut_option(OutputGamut::Cam16Classic);
    const bool flight_started =
        pump_until([&] { return !asks.empty(); }, std::min(deadline, Clock::now() + std::chrono::seconds(10)));
    const bool flight_film = flight_started && asks.front().film;
    const std::string flight_stock = flight_started ? asks.front().stock : std::string();
    w.set_gamut_option(OutputGamut::Oklch);
    const bool flight_done = flight_started && complete();
    size_t flight_asks = 0;
    std::optional<RenderSettings> flight_settings;
    for (const Ask& a : asks)
        if (a.film == flight_film && a.stock == flight_stock) ++flight_asks, flight_settings = a.s;
    bool epoch_flight_ok = flight_done && flight_asks >= 2 && flight_settings;
    if (epoch_flight_ok)
        epoch_flight_ok = shows_direct(flight_film ? film_row : paper_row, flight_stock, *flight_settings);
    epoch_ok = epoch_ok && epoch_flight_ok;
    const size_t epoch_flight_diff = epoch_diff;

    // reset: the photo opened again while a card is in flight; its cards still all come (no wait for a reply that never
    // arrives)
    asks.clear();
    w.set_gamut_option(OutputGamut::Cam16Classic);
    const bool in_flight = pump_until([&] { return !asks.empty(); }, std::min(deadline, Clock::now() + std::chrono::seconds(10)));
    const uint64_t gen_before_reset = w.generation();
    film = false;
    w.open_photo(o.photo);
    const bool reset_ok = in_flight && w.generation() == gen_before_reset + 1 &&
                          pump_until([&] { return film || !error.empty(); }, deadline) && error.empty() && complete();

    // unpresented_load (review I1): the photo opened in Grid (its Load is not presented), then Develop: its cards come
    w.set_mode(Mode::Grid);
    const uint64_t grid_gen = w.generation() + 1;
    w.open_photo(o.photo);
    const bool grid_loaded = pump_until(
        [&] {
            for (const FrameTimes& f : w.renderer()->frames())
                if (f.generation == grid_gen && f.kind == JobKind::Load) return true;
            return !error.empty();
        },
        deadline);
    settle(300);
    w.action(Act::Develop)->trigger();
    const bool unpresented_ok = grid_loaded && error.empty() && complete(20);

    // none (film None, P-N3, P-N5, Review Focus 2): the None card chosen is one step; with it no paper card is asked for and the
    // `\` action is off; Portra and None again, then Ctrl+Z three times and Ctrl+Y three times: each step's settings are the
    // panel's and the Release frame's (and the `\` action follows the film); back on the film at the end
    std::string none_why;
    {
        const auto fail_if = [&](bool bad, const char* part) {
            if (bad) none_why += std::string(none_why.empty() ? "" : ",") + part;
        };
        const auto release_settings = [&](Clock::time_point t) -> std::optional<RenderSettings> {
            std::optional<RenderSettings> got;
            pump_until(
                [&] {
                    for (const FrameTimes& f : w.renderer()->frames())
                        if (f.generation == w.generation() && f.kind == JobKind::Release && f.event >= t) {
                            got = f.settings;
                            return true;
                        }
                    return false;
                },
                std::min(deadline, Clock::now() + std::chrono::seconds(10)));
            return got;
        };
        std::vector<RenderSettings> chain{panel.settings()};   // S[0]: the photo's film
        fail_if(!chain[0].has_film() || !w.action(Act::WithoutFilm)->isEnabled(), "film_start");
        const size_t h0 = hist.position();
        asks.clear();
        fail_if(!click_card(film_row, ""), "click_none");
        chain.push_back(panel.settings());
        fail_if(hist.position() != h0 + 1 || chain[1].has_film() || film_row->current() == "kodak_portra_400", "none_step");
        fail_if(!complete(30), "none_complete");
        fail_if(std::any_of(asks.begin(), asks.end(), [](const Ask& a) { return !a.film; }), "paper_asked");
        fail_if(w.action(Act::WithoutFilm)->isEnabled(), "bypass_enabled_on_none");
        fail_if(!click_card(film_row, "kodak_portra_400"), "click_portra");
        chain.push_back(panel.settings());
        fail_if(!chain[2].has_film() || !w.action(Act::WithoutFilm)->isEnabled(), "bypass_off_on_film");
        fail_if(!click_card(film_row, ""), "click_none2");
        chain.push_back(panel.settings());
        fail_if(hist.position() != h0 + 3 || chain[3].has_film(), "three_steps");
        for (size_t k = 3; k-- > 0;) {   // Ctrl+Z: back to the settings of chain[k]
            const auto t = Clock::now();
            w.action(Act::Undo)->trigger();
            const auto rel = release_settings(t);
            fail_if(panel.settings() != chain[k] || w.settings() != chain[k] || !rel || *rel != chain[k], "undo");
            fail_if(w.action(Act::WithoutFilm)->isEnabled() != chain[k].has_film(), "undo_bypass");
        }
        for (size_t k = 1; k <= 3; ++k) {   // Ctrl+Y
            const auto t = Clock::now();
            w.action(Act::Redo)->trigger();
            const auto rel = release_settings(t);
            fail_if(panel.settings() != chain[k] || w.settings() != chain[k] || !rel || *rel != chain[k], "redo");
        }
        for (int k = 0; k < 3; ++k) w.action(Act::Undo)->trigger();   // back on the film for what follows
        fail_if(!complete(30) || panel.settings() != chain[0], "restore");
    }

    // ae_card: a photo with auto exposure on: each film card is that film's own metering (meter_ae of the photo's
    // preview), the paper cards the photo's own value; the metering is off the UI thread (cards_complete came
    // without the UI waiting on it: the cards of the first open of the film were asked for one at a time)
    // The strips are hidden (a folded section) while the photo opens and its preview comes: no metering and no card;
    // shown, the cards come (review I2)
    // plan 25c: the canvas_hold part above set the exposure by hand (P25c-R4) and Carry brings that to the reopened photo; the exposure's ↺ makes it automatic
    // again (P25c-R6), so the switch metered it as this part means ("a photo with auto exposure on")
    RenderSettings automatic_again = w.settings();
    automatic_again.exposure_ev = 0;
    panel.set_settings(automatic_again);
    w.settings_changed(automatic_again, Change{"exposure_ev", false, false, true});
    w.set_auto_exposure(true);
    film_row->hide();
    paper_row->hide();
    asks.clear();
    film = false;
    w.open_photo(o.photo);
    const bool ae_loaded = pump_until([&] { return film || !error.empty(); }, deadline) && error.empty();
    settle(700);
    const size_t asked_hidden = asks.size();
    film_row->show();
    paper_row->show();
    const bool ae_done = ae_loaded && complete(20);
    bool ae_card_ok = ae_done && asked_hidden == 0 && w.settings().auto_exposure && w.ae_preview() &&
                      asks.size() + 2 >= total_cards;
    std::set<double> ae_values;
    size_t ae_films = 0;
    if (ae_card_ok)
        for (const Ask& a : asks) {
            if (!a.s.auto_exposure) ae_card_ok = false;
            if (a.film) {
                ++ae_films;
                const double want = meter_ae(*w.ae_preview(), a.stock, w.settings().camera_filter, w.renderer()->baked(), data_dir());
                ae_values.insert(want);
                if (a.s.ae_ev != want) ae_card_ok = false;
            } else if (a.s.ae_ev != w.settings().ae_ev) {
                ae_card_ok = false;
            }
        }
    ae_card_ok = ae_card_ok && ae_films >= film_row->size() - 1 && ae_values.size() >= 2;
    w.set_auto_exposure(false);

    const RenderThread::GpuStats stats = w.renderer()->gpu_stats();
    const bool clean = !o.validate || stats.validation_errors == 0;
    w.close();
    settle(50);
    const bool untouched = config_stamp() == stamp;
    std::string fail;
    if (!cards_ok)
        fail += " WRONG (cards: " + std::to_string(arrived) + " arrived, " + std::to_string(sized) + " right, " +
                std::to_string(pictures.size()) + " distinct, " + std::to_string(presented) + " presented)";
    if (!failed_ok) fail += " WRONG (failed: " + std::to_string(bad_replies) + " replies)";
    if (!burst_ok) fail += " WRONG (burst: " + std::to_string(burst_frames) + " frames)";
    if (!screen_ok) fail += " WRONG (screen changed)";
    if (!gamut_ok) fail += " WRONG (gamut: the Oklch and CAM16 cards are the same)";
    if (!quiet_ok) fail += " WRONG (drag_quiet)";
    if (!switch_ok) fail += " WRONG (switch)";
    if (!rows_ok) fail += " WRONG (rows: " + std::to_string(pictured) + "/" + std::to_string(total_cards) + " pictured, " +
                          std::to_string(asks.size()) + " asks)";
    if (!visible_first_ok) fail += " WRONG (visible_first)";
    if (!dot_ok) fail += " WRONG (dot)";
    if (!pick_paper_ok)
        fail += " WRONG (pick_paper: clicked=" + std::to_string(clicked_paper) + " steps=" + std::to_string(paper_steps) +
                " at=" + std::to_string(paper_at) + " from=" + std::to_string(hp) + " label=" + narrow(paper_label) + ")";
    if (!pick_film_ok) fail += " WRONG (pick_film)";
    if (!pick_slide_ok) fail += " WRONG (pick_slide)";
    if (!keys_ok) fail += " WRONG (keys)";
    if (!drag_cards_ok) fail += " WRONG (drag_cards: " + std::to_string(asked_while_held) + " asked while held)";
    if (!retry_ok)
        fail += " WRONG (retry: " + std::to_string(per_settings.size()) + " settings asked, " + std::to_string(failed_cells) +
                " failed cells, complete=" + std::to_string(w.cards_complete()) + ")";
    if (!epoch_ok) fail += " WRONG (epoch: done=" + std::to_string(epoch_done) + " asks=" + std::to_string(asks.size()) + " cached=" + std::to_string(w.cards_cached()) + " diff=" + std::to_string(epoch_diff) + " direct=" + epoch_direct + ")";
    if (!reset_ok) fail += " WRONG (reset)";
    if (!held_still_ok) fail += " WRONG (held_still: " + std::to_string(asked_held_still) + " asked)";
    if (!canvas_hold_ok)
        fail += " WRONG (canvas_hold: dragging=" + std::to_string(canvas_held) + ", " + std::to_string(asked_canvas_hold) + " asked)";
    if (!epoch_flight_ok)
        fail += " WRONG (epoch_flight: started=" + std::to_string(flight_started) + " asked " + std::to_string(flight_asks) +
                "x diff=" + std::to_string(epoch_flight_diff) + " " + epoch_direct + ")";
    if (!unpresented_ok) fail += " WRONG (unpresented_load)";
    if (!ae_card_ok)
        fail += " WRONG (ae_card: loaded=" + std::to_string(ae_loaded) + " done=" + std::to_string(ae_done) + " hidden=" + std::to_string(asked_hidden) +
                " asks=" + std::to_string(asks.size()) + "/" + std::to_string(total_cards) + " ae=" + std::to_string(w.settings().auto_exposure) + ")";
    if (!none_why.empty()) fail += " WRONG (none: " + none_why + ")";
    if (!clean) fail += " WRONG (validation errors)";
    if (!untouched) fail += " WRONG (the user's app.json or catalog changed)";
    char line[2200];
    std::snprintf(line, sizeof line,
                  "selftest-cards: photo=%s cards=%zu/%zu size=%dx%d distinct=%zu card_ms=%.2f (p90 %.2f, max %.2f; film "
                  "%.2f, paper %.2f) render_ms=%.2f drag_quiet=%s cards_between=%zu quiet_card_ms=%.2f overlap_ms=%.2f "
                  "first_drag_ms=%.2f first_frame_ms=%.2f drag_frame_ms=%.2f (%zu frames) switch=%s old_ran=%zu "
                  "failed=%s burst=%s (%zu frames) screen=%s gamut=%s "
                  "rows=%s visible_first=%s dot=%s pick_paper=%s pick_film=%s pick_slide=%s keys=%s drag_cards=%s retry=%s epoch=%s "
                  "reset=%s held_still=%s canvas_hold=%s epoch_flight=%s unpresented_load=%s ae_card=%s (%zu films, %zu values) "
                  "budget_usage_mib=%.1f device_peak_mib=%.1f validation_errors=%u%s",
                  u8(o.photo.filename()).c_str(), arrived, asked.size(), kCardW, kCardH, pictures.size(),
                  median_of(card_ms), percentile(card_ms, 0.9), percentile(card_ms, 1.0), median_of(film_ms),
                  median_of(paper_ms), median_of(render_ms), quiet_ok ? "ok" : "WRONG", cards_between, quiet_card_ms,
                  overlap_ms, first_drag_ms, first_frame_ms, median_of(drag_frame_ms), drag_frame_ms.size(),
                  switch_ok ? "ok" : "WRONG", old_ran, failed_ok ? "ok" : "WRONG", burst_ok ? "ok" : "WRONG",
                  burst_frames, screen_ok ? "ok" : "WRONG", gamut_ok ? "ok" : "WRONG", rows_ok ? "ok" : "WRONG",
                  visible_first_ok ? "ok" : "WRONG", dot_ok ? "ok" : "WRONG", pick_paper_ok ? "ok" : "WRONG",
                  pick_film_ok ? "ok" : "WRONG", pick_slide_ok ? "ok" : "WRONG", keys_ok ? "ok" : "WRONG",
                  drag_cards_ok ? "ok" : "WRONG", retry_ok ? "ok" : "WRONG", epoch_ok ? "ok" : "WRONG",
                  reset_ok ? "ok" : "WRONG", held_still_ok ? "ok" : "WRONG", canvas_hold_ok ? "ok" : "WRONG",
                  epoch_flight_ok ? "ok" : "WRONG", unpresented_ok ? "ok" : "WRONG", ae_card_ok ? "ok" : "WRONG", ae_films, ae_values.size(), stats.budget_usage_mib,
                  stats.device_peak_mib,
                  stats.validation_errors, fail.c_str());
    print_line(line, o.report);
    return cards_ok && failed_ok && burst_ok && screen_ok && gamut_ok && quiet_ok && switch_ok && rows_ok &&
                   visible_first_ok && dot_ok && pick_paper_ok && pick_film_ok && pick_slide_ok && keys_ok && drag_cards_ok &&
                   retry_ok && epoch_ok && reset_ok && held_still_ok && canvas_hold_ok && unpresented_ok && ae_card_ok && none_why.empty() && clean && untouched
               ? 0
               : 1;
}

}  // namespace otaru::app
