#include <QComboBox>
#include <QCoreApplication>
#include <QHelpEvent>
#include <QKeyCombination>
#include <QKeyEvent>
#include <QKeySequence>
#include <QToolButton>
#include <QToolTip>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cwctype>
#include <deque>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "app/canvas_widget.hpp"
#include "app/card_strip.hpp"
#include "app/catalog.hpp"
#include "app/controls.hpp"
#include "app/curve_editor.hpp"
#include "app/edits.hpp"
#include "app/edits_json.hpp"
#include "app/history.hpp"
#include "app/library.hpp"
#include "app/main_window.hpp"
#include "app/panel.hpp"
#include "app/platform.hpp"
#include "app/selftest.hpp"
#include "app/selftest_util.hpp"
#include "app/strings.hpp"
#include "app/theme.hpp"
#include "app/widgets.hpp"
#include "engine/paths.hpp"
#include "engine/settings_json.hpp"

namespace otaru::app {

namespace fs = std::filesystem;

namespace {

// One full render the GPU thread read back: what the checks need of it, not the 400 MB.
struct Full {
    JobKind kind = JobKind::Load;
    uint64_t hash = 0;       // FNV-1a over the floats' bytes
    double neutral = 0;      // the largest |R-G| or |G-B| of the sampled pixels
    double spread = 0;       // p95 - p5 of the sampled pixels' R (the picture's luminance spread; R = G = B)
    size_t pixels = 0;
};

Full summarise(JobKind kind, std::span<const float> px) {
    Full f;
    f.kind = kind;
    f.pixels = px.size() / 3;
    uint64_t h = 1469598103934665603ull;
    for (const float v : px) {
        uint32_t bits;
        std::memcpy(&bits, &v, 4);
        for (int k = 0; k < 4; ++k) h = (h ^ ((bits >> (8 * k)) & 0xff)) * 1099511628211ull;
    }
    f.hash = h;
    std::vector<float> r;
    for (size_t i = 0; i + 2 < px.size(); i += 3 * 64) {
        r.push_back(px[i]);
        f.neutral = std::max({f.neutral, std::abs(double(px[i]) - double(px[i + 1])), std::abs(double(px[i + 1]) - double(px[i + 2]))});
    }
    if (!r.empty()) {
        std::sort(r.begin(), r.end());
        f.spread = double(r[size_t(double(r.size() - 1) * 0.95)]) - double(r[size_t(double(r.size() - 1) * 0.05)]);
    }
    return f;
}

// The version 6 record a plan 13 app wrote: Portra 400 and one exposure step (the paper_grade key of version 7 is not in it)
std::string v6_text(const PhotoRef& p) {
    RenderSettings portra;
    portra.film = "kodak_portra_400";
    nlohmann::json start = render_settings_json(portra);
    start.erase("paper_grade");
    start.erase("marks");   // plan 15: a key of format 10
    start.erase("geometry");   // plan 15c: a key of format 11
    start.erase("scene");      // plan 18: a key of format 13
    start.erase("sharpen");   // plan 19: a key of format 14, refused in 1..13
    start.erase("lens");   // plan 20: a key of format 15, refused in 1..14
    start.erase("transform");   // plan 21: a key of format 16, refused in 1..15
    start.erase("invert");      // plan 29: a key of format 22, refused in 1..21
    nlohmann::json j = record_json(PhotoRecord{p, portra, {}, 0, false, 6});
    j["version"] = 6;
    j["start"] = std::move(start);
    j["steps"] = nlohmann::json::array({nlohmann::json{{"c", "exposure_ev"}, {"n", false}, {"d", {{"exposure_ev", 0.3}}}}});
    j["position"] = 1u;
    return j.dump();
}

std::string file_bytes(const fs::path& f) {
    std::ifstream in(f, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

}  // namespace

// --selftest-bw-more <photo> [<photo2>] [--data-dir <d>] (plan 13b task 5: P13b-R7, R11, R12, R13, Review Focus 1, 3, 4; the owner's "undo
// is the most important feature"): the six new B&W films, Multigrade IV RC and its grade chips with Qt events on the real widgets. One
// thing at a time; S[k] is the window's settings after step k, S[0] the open's (Portra 400), and every gesture checks the History
// (count, control id) and the panel:
// - pick_hp5: the HP5 Plus card: one step "film" (film and Multigrade IV RC together, grade "2", no times set), the canvas R = G = B
//   within 1e-3; the film chips read 6.5 9.5 14 with 6.5 on and marked, the grade chips 00 0 1 2 3 4 5 with 2 on and marked; Ctrl+Z gives
//   film and print back bit for bit (settings and the render's bytes), Ctrl+Y the pick's;
// - grade: the chip 5: one step "Paper Grade 5", the picture's luminance spread (p95 - p5) wider than at grade 2; the chip 00: one step,
//   narrower than at grade 2; a colour paper (Portra Endura): one step, the grade row hidden, paper_grade "2"; Ctrl+Z: Multigrade at 00
//   with the bytes of that step, Ctrl+Y: the colour paper again;
// - sources: the HP5 card wears "Fotufilm", Tri-X 400 and the Multigrade card "SpektraLab", Portra 400 none, and the cards' tooltips are
//   the strings table's in both languages (none on Portra);
// - rec_dot: HP5 chosen: the paper strip's dot is on Multigrade; Double-X: on 2302;
// - mixed_undo: HP5, time 14, grade 4, Hoya R1, a Tone Curve point, Tri-X 400, Double-X, HP5 again, grade 4: Ctrl+Z to the start (each
//   position's settings, the panel and the Release frame equal S[k], bit for bit) and Ctrl+Y to the end the same, the History rows the
//   steps' names;
// - cards: the six new film cards and the Multigrade card render grey (the channels within 2 levels); a colour card's tag rectangle
//   equals the same card drawn with source "spektrafilm", byte for byte, and a Fotufilm card's does not;
// - restart (with --data-dir): the window closed, a new one on the same catalog: the same steps, position, settings and canvas bytes
//   (HP5 on Multigrade, grade 4), and Ctrl+Z once more still works;
// - old_record (with --data-dir and a second photo): a hand-made version 6 record (Portra 400, one exposure step) written before it is
//   opened: it opens with that step, paper_grade "2", and the file's bytes are the same after opening and after the window closed;
// - config: the user's app.json, edits\, thumbs, catalogs and the photos' folder untouched.
// Exit 0 when every check passes, else 1. The line names a failed part.
int selftest_bw_more(const Options& o) {
    if (o.photos.empty()) {
        print_line("selftest-bw-more: usage error: --selftest-bw-more <photo> [<photo2>] [--data-dir <d>]", o.report);
        return 1;
    }
    const fs::path d = o.data_dir.empty() ? fs::path() : normal_path(o.data_dir);
    std::vector<fs::path> photos = o.photos;
    if (photos.size() == 1) {   // a second photo from the same folder, for old_record
        static const std::vector<std::wstring> kRaw = {L".arw", L".nef", L".cr2", L".cr3", L".raf",
                                                       L".dng", L".orf", L".rw2", L".pef", L".3fr"};
        std::vector<fs::path> others;
        std::error_code ec;
        for (const fs::directory_entry& e : fs::directory_iterator(normal_path(photos[0]).parent_path(), ec)) {
            std::wstring ext = e.path().extension().wstring();
            for (wchar_t& c : ext) c = wchar_t(std::towlower(c));
            if (e.path().filename() != photos[0].filename() && std::find(kRaw.begin(), kRaw.end(), ext) != kRaw.end())
                others.push_back(e.path());
        }
        std::sort(others.begin(), others.end());
        if (!others.empty()) photos.push_back(others.front());
    }
    const fs::path photo_dir = normal_path(photos[0]).parent_path();
    const auto listed_before = listing(photo_dir);
    const auto stamp_before = config_stamp();
    const auto deadline = Clock::now() + std::chrono::seconds(560);
    std::string line = "selftest-bw-more:";
    bool all = true;
    const auto check = [&](const std::string& name, bool ok, const std::string& why = {}) {
        line += " " + name + (ok ? "=ok" : why.empty() ? "=WRONG" : "=WRONG(" + why + ")");
        all = all && ok;
        if (!o.report.empty()) std::ofstream(o.report, std::ios::binary) << line << " [progress]\n";   // a crash leaves the last part done
    };

    std::mutex mu;                     // guards fulls (the GPU thread writes it)
    std::deque<Full> fulls;            // every full render read back, in order
    std::vector<FrameTimes> seen;      // declared before the windows: their hooks write it
    std::unique_ptr<MainWindow> w;
    std::unique_ptr<RealMouseGuard> guard;
    const auto start = [&](bool first) -> std::string {   // empty: up; else why not
        auto n = std::make_unique<MainWindow>(/*activate=*/false);
        start_on_film(*n);   // this test relies on carrying; its colour start is a film (film None opens the app now)
        if (!d.empty() && !n->open_catalog(d, first)) return "catalog: " + narrow(n->catalog_problem());
        if (!n->start_rendering(o.validate)) return narrow(n->status());
        if (w) w->on_frame = {};
        seen.clear();
        n->on_frame = [&seen](const FrameTimes& f) { seen.push_back(f); };
        n->renderer()->on_full_pixels = [&](JobKind k, std::span<const float> px) {
            Full f = summarise(k, px);
            std::lock_guard lk(mu);
            fulls.push_back(std::move(f));
        };
        guard = std::make_unique<RealMouseGuard>(n.get());
        n->show();
        cover_work_area(*n);
        const bool ready = pump_until([&] { return n->renderer()->ready(); }, deadline);
        w = std::move(n);
        return ready ? std::string() : std::string("not ready");
    };
    const auto nfull = [&] {
        std::lock_guard lk(mu);
        return fulls.size();
    };
    const auto full_at = [&](size_t i) {
        std::lock_guard lk(mu);
        return fulls.at(i);
    };
    // The first full render of kind k at index >= from, waited for
    const auto next_full = [&](size_t from, JobKind k) -> std::optional<Full> {
        const auto find = [&]() -> std::optional<size_t> {
            std::lock_guard lk(mu);
            for (size_t i = from; i < fulls.size(); ++i)
                if (fulls[i].kind == k) return i;
            return std::nullopt;
        };
        pump_until([&] { return find().has_value(); }, Clock::now() + std::chrono::seconds(20));
        const std::optional<size_t> i = find();
        return i ? std::optional<Full>(full_at(*i)) : std::nullopt;
    };
    const auto first_frame = [&](uint64_t g, JobKind k) -> std::optional<FrameTimes> {
        for (const FrameTimes& f : seen)
            if (f.generation == g && f.kind == k) return f;
        return std::nullopt;
    };
    const auto loaded = [&] {
        const uint64_t g = w->generation();
        return pump_until([&] { return first_frame(g, JobKind::Load).has_value() && w->adjustments().photo().has_value(); },
                          Clock::now() + std::chrono::seconds(30));
    };
    // The newest Release frame of this photo whose job was posted at or after t, waited for
    const auto release_after = [&](Clock::time_point t) -> std::optional<FrameTimes> {
        const uint64_t g = w->generation();
        const auto find = [&]() -> std::optional<FrameTimes> {
            std::optional<FrameTimes> last;
            for (const FrameTimes& f : seen)
                if (f.generation == g && f.kind == JobKind::Release && f.event >= t) last = f;
            return last;
        };
        pump_until([&] { return find().has_value(); }, Clock::now() + std::chrono::seconds(10));
        settle(120);   // a later Release of the same change (none expected) would show here
        return find();
    };
    const auto press = [&](int k, Qt::KeyboardModifiers m = Qt::NoModifier) {
        QWidget* f = w->focusWidget();
        QWidget* to = f && f->isVisible() ? f : static_cast<QWidget*>(w.get());
        QKeyEvent over(QEvent::ShortcutOverride, k, m);
        over.ignore();
        QCoreApplication::sendEvent(to, &over);
        if (over.isAccepted()) {
            QKeyEvent down(QEvent::KeyPress, k, m), up(QEvent::KeyRelease, k, m);
            QCoreApplication::sendEvent(to, &down);
            QCoreApplication::sendEvent(to, &up);
            return;
        }
        const QKeySequence seq(QKeyCombination(m, Qt::Key(k)));
        for (QAction* a : w->findChildren<QAction*>())
            if (a->isEnabled() && a->shortcuts().contains(seq)) return a->trigger();
    };
    const auto send = [](QWidget* to, QEvent* e) {
        const std::unique_ptr<QEvent> owned(e);
        QCoreApplication::sendEvent(to, owned.get());
    };
    const auto at = [&](size_t i) { return w->current() == i && w->photo() == w->source().photos[i].path; };

    const std::string up = start(/*first=*/true);
    if (!up.empty()) {
        print_line("selftest-bw-more: " + up, o.report);
        w.reset();
        return 1;
    }
    const bool two = photos.size() >= 2;
    w->open_files(photos);
    if (w->source().photos.empty() || !loaded()) {
        print_line("selftest-bw-more: the photo did not open", o.report);
        w->close();
        return 2;
    }
    // old_record's file, before the second photo is ever opened in this catalog
    fs::path b_file;
    std::string b_text;
    if (!d.empty() && two && w->source().photos.size() >= 2 && w->edits()) {
        const PhotoRef B = w->source().photos[1];
        std::error_code ec;
        fs::create_directories(w->edits()->dir(), ec);
        b_file = w->edits()->dir() / (photo_key(B) + ".json");
        b_text = v6_text(B);
        std::ofstream(b_file, std::ios::binary) << b_text;
    }
    const std::optional<Full> load0 = next_full(0, JobKind::Load);
    settle(300);

    const auto P = [&]() -> Panel& { return w->adjustments(); };   // the window's panel now: a restart makes a new window
    const History& hist = w->history();
    std::vector<RenderSettings> S{w->settings()};   // S[k]: the window's settings after step k
    std::vector<std::string> ids;                   // the step's control id
    std::string why;
    const auto note = [&](const char* part, bool ok) {
        if (!ok) why += std::string(why.empty() ? "" : ",") + part;
        return ok;
    };
    const auto panel_shows = [&](const RenderSettings& s) { return w->adjustments().shows(s); };
    // After a gesture: the history grew by one step (id; empty: any), S and ids follow, the window's settings are the newest S, and the
    // panel shows them
    const auto stepped = [&](const char* part, const std::string& id) {
        const History& h = w->history();
        bool ok = h.steps() == S.size() && h.position() == h.steps() && w->settings() != S.back() && !h.step(S.size() - 1).control.empty() &&
                  (id.empty() || h.step(S.size() - 1).control == id);
        if (h.steps() >= S.size()) {
            RenderSettings e = h.step(S.size() - 1).settings;
            e.auto_exposure = w->auto_exposure();   // plan 25c: the screen shows the entry under the switch (its own auto state stays in the History)
            S.push_back(e);
            ids.push_back(h.step(S.size() - 2).control);
        }
        const bool same = w->settings() == S.back(), shown = panel_shows(S.back());
        ok = ok && same && shown;
        if (!ok)
            why += std::format("[{} steps={} pos={} S={} same={} shown={} id={}]", part, h.steps(), h.position(), S.size(), same, shown,
                               h.steps() ? h.step(h.steps() - 1).control : "-");
        return note(part, ok);
    };
    // A gesture, then the full render it made (the Release), waited for
    const auto gesture = [&](const auto& fn) -> std::optional<Full> {
        const size_t f0 = nfull();
        const auto t = Clock::now();
        fn();
        release_after(t);
        return next_full(f0, JobKind::Release);
    };
    const auto click_at = [&](QWidget* to, QPointF p) {
        send(to, mouse(to, QEvent::MouseButtonPress, p));
        send(to, mouse(to, QEvent::MouseButtonRelease, p));
    };
    const auto click_widget = [&](QWidget* to) { click_at(to, QPointF(to->width() / 2.0, to->height() / 2.0)); };
    // The card of `stock` pressed (scrolled to first, as a person would), one change
    const auto click_card = [&](CardStrip* row, const std::string& stock) {
        const std::optional<size_t> i = row->index_of(stock);
        if (!i) return false;
        row->set_scroll(std::max(0, int(row->card_rect(*i).left() + row->scroll() - theme::kPanelPad)));
        click_at(row, row->card_rect(*i).center());
        return true;
    };
    // The shown chips of a chip row
    const auto row_chips = [&](const char* id) {
        std::vector<Chip*> shown;
        if (QWidget* r = P().control_widget(id); r && !r->isHidden())
            for (QToolButton* b : r->findChildren<QToolButton*>(Qt::FindDirectChildrenOnly))
                if (auto* c = dynamic_cast<Chip*>(b); c && !c->isHidden()) shown.push_back(c);
        return shown;
    };
    const auto texts_of = [](const std::vector<Chip*>& chips) {
        std::string t;
        for (const Chip* c : chips) t += (t.empty() ? "" : " ") + c->text().toStdString();
        return t;
    };
    const auto unfocus = [&] {
        if (QWidget* f = w->focusWidget()) f->clearFocus();
    };
    std::string pos_why;
    const auto at_position = [&](size_t k, const std::optional<FrameTimes>& f) {
        const bool pos = w->history().position() == k, win = k < S.size() && w->settings() == S[k],
                   pan = k < S.size() && P().settings() == S[k], shown = k < S.size() && panel_shows(S[k]),
                   frame = f && k < S.size() && f->settings == S[k];
        const bool ok = pos && win && pan && shown && frame;
        if (!ok) pos_why = std::format("at{}:pos={}/{} win={} panel={} shown={} frame={}", k, w->history().position(), pos, win, pan, shown, frame);
        return ok;
    };
    // Ctrl+Z / Ctrl+Y to position `to`; the Release render's bytes in `bytes` when given
    const auto undo = [&](size_t to, std::optional<Full>* bytes = nullptr) {
        unfocus();
        const size_t f0 = nfull();
        const auto t = Clock::now();
        press(Qt::Key_Z, Qt::ControlModifier);
        const bool ok = at_position(to, release_after(t));
        if (bytes) *bytes = next_full(f0, JobKind::Release);
        return ok;
    };
    const auto redo = [&](size_t to, std::optional<Full>* bytes = nullptr) {
        unfocus();
        const size_t f0 = nfull();
        const auto t = Clock::now();
        press(Qt::Key_Y, Qt::ControlModifier);
        const bool ok = at_position(to, release_after(t));
        if (bytes) *bytes = next_full(f0, JobKind::Release);
        return ok;
    };
    const Vec2 xy = Vec2{};
    const auto label_is = [&](size_t step, const std::wstring& want) {
        return step_label(ids[step - 1], S[step], xy, P().profiles()) == want && w->history_list()->text(step) == want;
    };
    const auto is_bw = [&](const std::string& stock) {
        for (const ProfileChoice& f : P().profiles().films)
            if (f.stock == stock) return f.channel_model == "bw";
        return false;
    };

    CardStrip* const film_row = P().film_cards();
    CardStrip* const paper_row = P().paper_cards();
    if (!film_row || !paper_row || !P().control_widget("paper_grade") || !P().control_widget("film_development_time") ||
        !P().control_widget("camera_filter") || !P().curve_editor("tone_curve")) {
        print_line("selftest-bw-more: the B&W controls are not on the panel", o.report);
        w->close();
        return 1;
    }
    P().ensureWidgetVisible(film_row);
    settle(100);
    check("start", !is_bw(S[0].film) && S[0].paper_grade == "2" && S[0].print == "kodak_portra_endura", S[0].film);

    // ---- pick_hp5 (step 1)
    why.clear();
    std::optional<Full> hp5_bytes;
    {
        hp5_bytes = gesture([&] { note("card", click_card(film_row, "ilford_hp5_plus")); });
        stepped("pick", "film");
        const RenderSettings& s = w->settings();
        note("hp5", s.film == "ilford_hp5_plus" && s.print == "ilford_multigrade_iv_rc" && s.paper_grade == "2" && !s.scan_film &&
                        !s.film_development_time && !s.print_development_time && s.camera_filter == "none");
        note("neutral", hp5_bytes && hp5_bytes->neutral <= 1e-3);
        line += std::format(" hp5_neutral={:.2e}", hp5_bytes ? hp5_bytes->neutral : -1.0);
        note("pick_name", w->history_list()->rows() == 2 && w->history_list()->text(1) == step_label("film", s, xy, P().profiles()));
        const std::vector<Chip*> film = row_chips("film_development_time"), grade = row_chips("paper_grade");
        note("film_chips", texts_of(film) == "6.5 9.5 14" && film.size() == 3 && film[0]->on() && film[0]->rest() && !film[1]->on() &&
                               !film[2]->on());
        note("grade_chips", texts_of(grade) == "00 0 1 2 3 4 5" && grade.size() == 7 && grade[3]->on() && grade[3]->rest() && !grade[6]->on());
        note("print_time_hidden", row_chips("print_development_time").empty());
        std::optional<Full> back;
        note("pick_undo", undo(0) && w->settings() == S[0] && w->settings().print == "kodak_portra_endura" && w->settings().paper_grade == "2");
        {   // the Release of the undo: Portra's bytes again
            std::lock_guard lk(mu);
            for (size_t i = fulls.size(); i-- > 0;)
                if (fulls[i].kind == JobKind::Release) {
                    back = fulls[i];
                    break;
                }
        }
        note("pick_undo_bytes", back && load0 && back->hash == load0->hash);
        note("pick_redo_bytes", [&] {
            std::optional<Full> again;
            return redo(1, &again) && again && again->hash == hp5_bytes->hash && w->settings() == S[1];
        }());
        check("pick_hp5", why.empty(), why);
    }

    // ---- grade (steps 2-4)
    why.clear();
    std::optional<Full> g5, g00, g00_bytes;
    {
        std::vector<Chip*> grade = row_chips("paper_grade");
        if (grade.size() == 7) {
            g5 = gesture([&] { click_widget(grade[6]); });
            stepped("grade5", "paper_grade");
            note("g5_set", w->settings().paper_grade == "5" && w->settings().print == "ilford_multigrade_iv_rc");
            note("g5_name", label_is(2, L"Paper Grade 5"));
            note("g5_neutral", g5 && g5->neutral <= 1e-3);
            note("g5_wider", g5 && hp5_bytes && g5->spread > hp5_bytes->spread);
            grade = row_chips("paper_grade");
            note("g5_on", grade.size() == 7 && grade[6]->on() && !grade[3]->on() && grade[3]->rest());
            click_widget(grade[6]);   // already on: nothing
            settle(150);
            note("g5_repeat", w->history().steps() == 2 && w->history().position() == 2);
            g00 = gesture([&] { click_widget(grade[0]); });
            stepped("grade00", "paper_grade");
            note("g00_set", w->settings().paper_grade == "00");
            note("g00_name", label_is(3, L"Paper Grade 00"));
            note("g00_neutral", g00 && g00->neutral <= 1e-3);
            note("g00_narrower", g00 && hp5_bytes && g00->spread < hp5_bytes->spread);
            line += std::format(" spread_g00={:.4f} spread_g2={:.4f} spread_g5={:.4f}", g00 ? g00->spread : -1.0, hp5_bytes->spread,
                                g5 ? g5->spread : -1.0);
            {
                std::lock_guard lk(mu);
                for (size_t i = fulls.size(); i-- > 0;)
                    if (fulls[i].kind == JobKind::Release) {
                        g00_bytes = fulls[i];
                        break;
                    }
            }
        } else {
            note("grade_chips", false);
        }
        // a colour paper: the grade row hides, the grade goes back to 2, one step
        gesture([&] { note("card_endura", click_card(paper_row, "kodak_portra_endura")); });
        stepped("endura", "print");
        note("endura_set", w->settings().print == "kodak_portra_endura" && w->settings().paper_grade == "2" && row_chips("paper_grade").empty());
        std::optional<Full> back;
        note("endura_undo", undo(3, &back) && w->settings().print == "ilford_multigrade_iv_rc" && w->settings().paper_grade == "00" &&
                                row_chips("paper_grade").size() == 7);
        note("endura_undo_bytes", back && g00_bytes && back->hash == g00_bytes->hash);
        note("endura_redo", redo(4) && w->settings().print == "kodak_portra_endura" && w->settings().paper_grade == "2");
        check("grade", why.empty(), why);
    }

    // ---- sources, rec_dot, more steps (5-13)
    why.clear();
    {
        gesture([&] { note("card_multigrade", click_card(paper_row, "ilford_multigrade_iv_rc")); });   // step 5
        stepped("multigrade", "print");
        note("multigrade_set", w->settings().print == "ilford_multigrade_iv_rc" && w->settings().paper_grade == "2" && row_chips("paper_grade").size() == 7);
        std::vector<Chip*> film = row_chips("film_development_time");
        if (film.size() == 3) {   // step 6: time 14
            const std::optional<Full> r = gesture([&] { click_widget(film[2]); });
            stepped("time14", "film_development_time");
            note("time14_set", w->settings().film_development_time == 14.0);
            note("time14_neutral", r && r->neutral <= 1e-3);
        } else {
            note("film_chips", false);
        }
        std::vector<Chip*> grade = row_chips("paper_grade");
        if (grade.size() == 7) {   // step 7: grade 3
            const std::optional<Full> r = gesture([&] { click_widget(grade[4]); });
            stepped("grade3", "paper_grade");
            note("grade3_set", w->settings().paper_grade == "3" && w->settings().film_development_time == 14.0);
            note("grade3_neutral", r && r->neutral <= 1e-3);
        }
        {   // step 8: Hoya R1 (a box: the filter's index in its list, as gui_bw)
            QComboBox* box = qobject_cast<QComboBox*>(P().control_widget("camera_filter"));
            if (!box) {
                note("filter_box", false);
            } else {
                const std::optional<Full> r = gesture([&] {
                    box->setCurrentIndex(5);
                    emit box->activated(5);
                });
                stepped("hoya_r1", "camera_filter");
                note("r1_set", w->settings().camera_filter == "hoya_r1");
                note("r1_neutral", r && r->neutral <= 1e-3);
            }
        }
        {   // step 9: a Tone Curve point
            CurveEditor* tone = P().curve_editor("tone_curve");
            const std::optional<Full> r = gesture([&] { click_at(tone, tone->to_widget({0.5, 0.5})); });
            stepped("curve", std::string(curve_control_id(false, CurveChannel::Rgb)));
            note("curve_neutral", r && r->neutral <= 1e-3);
        }
        {   // step 10: Tri-X 400 (SpektraLab's, its own paper pairing)
            const std::optional<Full> r = gesture([&] { note("card_trix400", click_card(film_row, "kodak_tri_x_400")); });
            stepped("trix400", "film");
            note("trix400_set", w->settings().film == "kodak_tri_x_400" && w->settings().print == "ilford_multigrade_iv_rc" && !w->settings().scan_film &&
                                    !w->settings().film_development_time);
            note("trix400_neutral", r && r->neutral <= 1e-3);
        }
        check("build", why.empty(), why);
        why.clear();
        // sources: the tags' data and the tooltips in both languages
        {
            const auto src = [&](CardStrip* row, const std::string& stock) {
                const std::optional<size_t> i = row->index_of(stock);
                return i ? row->item(*i).source : std::string("missing");
            };
            note("src_hp5", src(film_row, "ilford_hp5_plus") == "fotufilm");
            note("src_trix400", src(film_row, "kodak_tri_x_400") == "spektralab");
            note("src_multigrade", src(paper_row, "ilford_multigrade_iv_rc") == "spektralab");
            note("src_portra", src(film_row, "kodak_portra_400") == "spektrafilm");
            note("src_negs", src(film_row, "cinestill_800t") == "negs");   // P15d-R12
            std::string tip_seen;
            const auto tip_of = [&](CardStrip* row, const std::string& stock) {
                const std::optional<size_t> i = row->index_of(stock);
                if (!i) return QString("missing");
                row->set_scroll(std::max(0, int(row->card_rect(*i).left() + row->scroll() - theme::kPanelPad)));
                const QPoint p = row->card_rect(*i).center().toPoint();
                QToolTip::showText(row->mapToGlobal(p), "<no tip>", row);   // a card without one must leave this (or nothing) behind
                QHelpEvent ev(QEvent::ToolTip, p, row->mapToGlobal(p));
                QCoreApplication::sendEvent(row, &ev);
                const QString t = QToolTip::text();   // not isVisible(): the tip window is not shown without activation, its text is set
                tip_seen += std::format(" [{} '{}']", stock, t.toStdString());
                QToolTip::hideText();
                return t;
            };
            const Lang before_lang = language();
            for (const Lang lang : {Lang::En, Lang::Ko}) {
                set_language(lang);
                const auto q = [&](Str id) { return QString::fromStdWString(std::wstring(tr(id, lang))); };
                const bool ok = tip_of(film_row, "ilford_hp5_plus") == q(Str::SourceFotufilmTip) &&
                                tip_of(film_row, "kodak_tri_x_400") == q(Str::SourceSpektraLabTip) &&
                                tip_of(paper_row, "ilford_multigrade_iv_rc") == q(Str::SourceSpektraLabTip) &&
                                tip_of(film_row, "cinestill_800t") == q(Str::SourceNegsTip) &&   // P15d-R12
                                (tip_of(film_row, "kodak_portra_400") == "<no tip>" || tip_of(film_row, "kodak_portra_400").isEmpty());
                note(lang == Lang::En ? "tips_en" : "tips_ko", ok);
                if (!ok) why += tip_seen;
                tip_seen.clear();
            }
            set_language(before_lang);
        }
        check("sources", why.empty(), why);
        why.clear();
        // rec_dot: Double-X (step 11): its recommended paper is 2302, the B&W paper in place stays (P13-R5); HP5 (step 12): Multigrade
        {
            const std::optional<Full> r = gesture([&] { note("card_doublex", click_card(film_row, "kodak_doublex")); });
            stepped("doublex", "film");
            note("doublex_set", w->settings().film == "kodak_doublex" && w->settings().print == "ilford_multigrade_iv_rc" &&
                                    w->settings().paper_grade == "3" && row_chips("paper_grade").size() == 7);
            note("doublex_dot", paper_row->recommended() == "kodak_2302");
            note("doublex_neutral", r && r->neutral <= 1e-3);
        }
        {
            const std::optional<Full> r = gesture([&] { note("card_hp5", click_card(film_row, "ilford_hp5_plus")); });
            stepped("hp5_again", "film");
            note("hp5_again_set", w->settings().film == "ilford_hp5_plus" && w->settings().print == "ilford_multigrade_iv_rc" &&
                                      w->settings().paper_grade == "3");
            note("hp5_dot", paper_row->recommended() == "ilford_multigrade_iv_rc");
            note("hp5_neutral", r && r->neutral <= 1e-3);
        }
        std::vector<Chip*> grade2 = row_chips("paper_grade");
        if (grade2.size() == 7) {   // step 13: grade 4 (the restart's)
            gesture([&] { click_widget(grade2[5]); });
            stepped("grade4_again", "paper_grade");
            note("grade4_again_set", w->settings().paper_grade == "4");
        }
        check("rec_dot", why.empty(), why);
    }

    // ---- Ctrl+Z to the start, Ctrl+Y to the end
    const size_t n = S.size() - 1;
    why.clear();
    note("steps", n >= 12 && hist.position() == n && hist.steps() == n);
    for (size_t k = n; k-- > 0;) {
        note("undo", undo(k));
        if (!why.empty()) break;
    }
    check("undo_all", why.empty(), why + (pos_why.empty() ? "" : " " + pos_why));
    why.clear();
    std::optional<Full> end_bytes;
    for (size_t k = 1; k <= n; ++k) {
        note("redo", redo(k, k == n ? &end_bytes : nullptr));
        if (!why.empty()) break;
    }
    check("redo_all", why.empty(), why + (pos_why.empty() ? "" : " " + pos_why));
    why.clear();
    {
        const HistoryList* rows = w->history_list();
        bool same = rows->rows() == n + 1 && rows->current() == n;
        for (size_t k = 0; same && k < n; ++k) same = rows->text(k + 1) == step_label(ids[k], S[k + 1], xy, P().profiles());
        note("rows", same);
        check("mixed_undo", why.empty(), why);
    }
    const RenderSettings final_settings = w->settings();
    const size_t final_pos = hist.position();
    std::vector<RenderSettings> final_steps;
    std::vector<std::string> final_controls;
    for (size_t k = 0; k < hist.steps(); ++k) {
        final_steps.push_back(hist.step(k).settings);
        final_controls.push_back(hist.step(k).control);
    }

    // ---- cards: the new B&W films and Multigrade are grey; a colour card carries no tag pixels
    why.clear();
    {
        w->set_card_requests(true);
        P().ensureWidgetVisible(film_row);
        const bool done = pump_until([&] { return w->cards_complete(); }, std::min(deadline, Clock::now() + std::chrono::seconds(150)));
        note("cards_complete", done);
        const auto spread = [](const QImage& img) {   // the largest difference between two channels of any pixel, in levels
            int m = 0;
            for (int y = 0; y < img.height(); ++y)
                for (int x = 0; x < img.width(); ++x) {
                    const QRgb p = img.pixel(x, y);
                    m = std::max({m, std::abs(qRed(p) - qGreen(p)), std::abs(qGreen(p) - qBlue(p))});
                }
            return m;
        };
        int grey_cards = 0, worst = 0;
        for (const char* stock : {"ilford_hp5_plus", "ilford_fp4_plus", "ilford_delta_3200", "kodak_tmax_100", "fujifilm_acros_100_ii", "kodak_tri_x_400"})
            if (const std::optional<size_t> i = film_row->index_of(stock); i && film_row->has_picture(*i)) {
                ++grey_cards;
                worst = std::max(worst, spread(film_row->picture(*i)));
            }
        int paper_worst = -1;
        if (const std::optional<size_t> p = paper_row->index_of("ilford_multigrade_iv_rc"); p && paper_row->has_picture(*p))
            paper_worst = spread(paper_row->picture(*p));
        note("new_cards_grey", grey_cards == 6 && worst <= 2 && paper_worst >= 0 && paper_worst <= 2);
        line += std::format(" cards_new={}/worst{}/multigrade{}", grey_cards, worst, paper_worst);

        // the tag rectangle of a card, as the strip draws it, against the same card drawn by a strip whose item has source "spektrafilm"
        const auto tag_crop = [&](CardStrip& strip, size_t i) {
            const QRectF r = strip.card_rect(i);
            const QRect box(int(r.left()) + theme::kSourceTagInset, int(r.top()) + theme::kSourceTagInset, 90, 22);
            return strip.grab(box).toImage();
        };
        const auto reference = [&](CardStrip* row, size_t i) -> std::optional<QImage> {   // one card, the picture of the real one
            if (!row->has_picture(i)) return std::nullopt;
            CardStrip ref(nullptr);
            CardItem item = row->item(i);
            item.source = "spektrafilm";
            ref.resize(int(row->card_rect(i).width()) + 2 * int(theme::kPanelPad), row->height());
            ref.set_items({item});
            ref.set_picture(0, row->picture_key(i), row->picture(i));
            return tag_crop(ref, 0);
        };
        const auto real_crop = [&](CardStrip* row, const std::string& stock) -> std::optional<QImage> {
            const std::optional<size_t> i = row->index_of(stock);
            if (!i || !row->has_picture(*i)) return std::nullopt;
            row->set_scroll(std::max(0, int(row->card_rect(*i).left() + row->scroll() - theme::kPanelPad)));
            settle(50);
            return tag_crop(*row, *i);
        };
        const auto same_crop = [&](const std::string& stock) -> std::optional<bool> {
            const std::optional<size_t> i = film_row->index_of(stock);
            if (!i) return std::nullopt;
            const std::optional<QImage> a = real_crop(film_row, stock), b = reference(film_row, *i);
            if (!a || !b) return std::nullopt;
            int diff = 0;   // pixel by pixel, the formats of the two grabs aside
            for (int y = 0; y < std::min(a->height(), b->height()); ++y)
                for (int x = 0; x < std::min(a->width(), b->width()); ++x) diff += a->pixel(x, y) != b->pixel(x, y);
            line += std::format(" crop_{}_diff={}", stock, diff);
            return a->size() == b->size() && diff == 0;
        };
        const std::optional<bool> portra = same_crop("kodak_portra_400"), hp5 = same_crop("ilford_hp5_plus"),
                                  trix = same_crop("kodak_tri_x_400");
        note("colour_no_tag", portra.value_or(false));
        note("fotufilm_tag", hp5.has_value() && !*hp5);
        note("spektralab_tag", trix.has_value() && !*trix);
        check("cards", why.empty(), why);
        w->set_card_requests(false);
    }

    // ---- restart, old_record
    why.clear();
    if (!d.empty()) {
        w->on_frame = {};
        w->close();
        note("closed", w->closed() && !w->catalog());
        const size_t fulls_at_close = nfull();
        const std::string again = start(/*first=*/false);
        note("start", again.empty());
        if (again.empty()) {
            w->open_files(photos);
            note("opened", at(0) && loaded());
            const std::optional<Full> after_open = next_full(fulls_at_close, JobKind::Load);
            const History& h2 = w->history();
            bool same = h2.steps() == final_steps.size() && h2.position() == final_pos;
            for (size_t k = 0; same && k < final_steps.size(); ++k)
                same = h2.step(k).settings == final_steps[k] && h2.step(k).control == final_controls[k];
            note("history", same);
            note("settings", w->settings() == final_settings && w->adjustments().shows(final_settings));
            note("hp5_grade4", w->settings().film == "ilford_hp5_plus" && w->settings().print == "ilford_multigrade_iv_rc" &&
                                   w->settings().paper_grade == "4");
            note("canvas", end_bytes && after_open && end_bytes->hash == after_open->hash && after_open->pixels == end_bytes->pixels);
            line += std::format(" canvas_hash={:016x}", after_open ? after_open->hash : 0);
            settle(300);
            const auto t = Clock::now();
            press(Qt::Key_Z, Qt::ControlModifier);
            const std::optional<FrameTimes> f = release_after(t);
            RenderSettings back = final_steps[final_pos - 2];
            back.auto_exposure = w->auto_exposure();   // plan 25c: as the screen shows the entry
            note("undo_after", w->history().position() == final_pos - 1 && f && f->settings == w->settings() && w->settings() == back);
        }
        check("restart", why.empty(), why);
    } else {
        line += " restart=skipped(no --data-dir)";
    }

    why.clear();
    if (!d.empty() && !b_file.empty() && w) {
        // the same catalog's second photo: a record of version 6
        press(Qt::Key_Right);
        note("b_opened", at(1) && loaded());
        settle(300);
        const History& hb = w->history();
        const RenderSettings& s = w->settings();
        note("b_steps", hb.steps() == 1 && hb.position() == 1 && hb.step(0).control == "exposure_ev" && s.exposure_ev == 0.3);
        note("b_portra", s.film == "kodak_portra_400" && s.paper_grade == "2" && s.camera_filter == "none" && !s.film_development_time);
        note("b_shown", w->adjustments().shows(s) && row_chips("paper_grade").empty());
        w->edits()->flush();
        settle(300);
        note("b_unchanged_open", file_bytes(b_file) == b_text);
        w->on_frame = {};
        w->close();
        note("b_closed", w->closed());
        note("b_unchanged_close", file_bytes(b_file) == b_text);
        check("old_record", why.empty(), why);
    } else if (!d.empty()) {
        check("old_record", false, "no second photo or no edits folder");
    } else {
        line += " old_record=skipped(no --data-dir)";
    }
    if (d.empty() && w) {
        w->on_frame = {};
        w->close();
    }

    why.clear();
    check("config", config_stamp() == stamp_before && listing(photo_dir) == listed_before, "app.json, edits, thumbs, catalogs or the photos' folder changed");
    print_line(line, o.report);
    return all ? 0 : 1;
}

}  // namespace otaru::app
