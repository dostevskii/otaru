#include <QApplication>
#include <QCoreApplication>
#include <QDialog>
#include <QImage>
#include <QMenu>
#include <QMouseEvent>
#include <QWidget>
#include <QProcess>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "app/ai_channel.hpp"
#include "app/app_config.hpp"
#include "app/canvas_widget.hpp"
#include "app/catalog.hpp"
#include "app/controls.hpp"
#include "app/copy_dialog.hpp"
#include "app/edits.hpp"
#include "app/info.hpp"
#include "app/main_window.hpp"
#include "app/navigator.hpp"
#include "app/panel.hpp"
#include "app/presets.hpp"
#include "app/selftest.hpp"
#include "app/selftest_util.hpp"
#include "app/setting_changes.hpp"
#include "app/slider_row.hpp"
#include "app/strings.hpp"
#include "app/thumbs.hpp"
#include "app/widgets.hpp"

namespace otaru::app {

namespace fs = std::filesystem;
using Json = nlohmann::json;

namespace {

constexpr const char* kPhotoA = "Canon_EOS_6D_Mark_II_RAW_32.CR2";
constexpr const char* kPhotoB = "Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF";
constexpr const char* kPhotoC = "Sony_ILCE-7M4_14bit_32.ARW";
constexpr const char* kOff = "OTARU is not running, or Settings > Allow AI Control is off";

struct Why {   // the failed parts of one check, named
    std::string s;
    void operator()(const std::string& part, bool ok) {
        if (!ok) s += (s.empty() ? "" : ",") + part;
    }
};

struct Told {   // a tool's answer
    bool there = false, error = false;
    std::string text;
    Json data = Json::object();
    QByteArray jpeg;
    double ms = 0, gap = 0;   // how long it took, and the longest time this thread was away from its events meanwhile
};

// The real otaru-mcp.exe of this folder, asked over its stdin while this window goes on working
class Mcp {
public:
    Mcp(const fs::path& catalog, const fs::path& config) {
        p_.start(QCoreApplication::applicationDirPath() + QLatin1Char('/') + QString::fromStdWString(kMcpProgram),
                 {QStringLiteral("--catalog"), QString::fromStdWString(catalog.wstring()), QStringLiteral("--config"), QString::fromStdWString(config.wstring())});
    }
    ~Mcp() {
        p_.closeWriteChannel();
        if (!p_.waitForFinished(5000)) p_.kill(), p_.waitForFinished(5000);
    }
    void say(const char* tool, Json arguments) {
        const Json m = {{"jsonrpc", "2.0"}, {"id", ++id_}, {"method", "tools/call"},
                        {"params", {{"name", tool}, {"arguments", std::move(arguments)},
                                    {"_meta", {{"io.modelcontextprotocol/protocolVersion", "2026-07-28"}, {"io.modelcontextprotocol/clientCapabilities", Json::object()}}}}}};
        p_.write((m.dump() + "\n").c_str());
        start_ = Clock::now();
    }
    Told hear() {
        Told t;
        auto last = Clock::now();
        while (!text_.contains('\n') && p_.state() != QProcess::NotRunning && Clock::now() - start_ < std::chrono::seconds(20)) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            text_ += p_.readAllStandardOutput();
            t.gap = std::max(t.gap, ms_of(Clock::now() - last));
            last = Clock::now();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        t.ms = ms_of(Clock::now() - start_);
        const qsizetype end = text_.indexOf('\n');
        if (end < 0) return t;
        const Json m = Json::parse(text_.first(end).toStdString(), nullptr, false);
        text_.remove(0, end + 1);
        if (!m.is_object() || m.value("id", 0) != id_ || !m.contains("result")) return t;
        const Json& r = m["result"];
        t.there = true;
        t.error = r.value("isError", false);
        for (const Json& c : t.error ? r.value("content", Json::array()) : Json::array()) told += " <" + c.value("text", "").substr(0, 300) + ">";
        t.data = r.value("structuredContent", Json::object());
        for (const Json& c : r.value("content", Json::array())) {
            if (c.value("type", "") == "text") t.text += c.value("text", "");
            if (c.value("type", "") == "image" && c.value("mimeType", "") == "image/jpeg") t.jpeg = QByteArray::fromBase64(QByteArray::fromStdString(c.value("data", "")));
        }
        return t;
    }
    Told ask(const char* tool, Json arguments = Json::object()) {
        say(tool, std::move(arguments));
        return hear();
    }

    std::string told;   // every refusal it gave, for the log of a failed run

private:
    QProcess p_;
    QByteArray text_;
    int id_ = 0;
    Clock::time_point start_;
};

// The mean difference (0..255) between a sent picture and a Navigator picture, both at 64 x 48; -1: no picture
constexpr double kSameScene = 16;   // the Navigator's pixels are through the monitor's LUT, the sent ones sRGB: 11 on the owner's monitor
double far_from(const QByteArray& jpeg, const QImage& nav, const fs::path& scratch, QSize* size = nullptr) {
    if (jpeg.isEmpty() || nav.isNull()) return -1;
    std::ofstream(scratch, std::ios::binary) << jpeg.toStdString();
    const Thumb t = read_thumb_jpeg(scratch);
    std::error_code ec;
    fs::remove(scratch, ec);
    if (t.width <= 0) return -1;
    if (size) *size = {t.width, t.height};
    const auto small = [](const QImage& i) { return i.convertToFormat(QImage::Format_RGB32).scaled(64, 48, Qt::IgnoreAspectRatio, Qt::SmoothTransformation); };
    const QImage a = small(QImage(t.bgra.data(), t.width, t.height, qsizetype(t.width) * 4, QImage::Format_RGB32)), b = small(nav);
    double sum = 0;
    for (int y = 0; y < 48; ++y)
        for (int x = 0; x < 64; ++x) {
            const QRgb p = a.pixel(x, y), q = b.pixel(x, y);
            sum += std::abs(qRed(p) - qRed(q)) + std::abs(qGreen(p) - qGreen(q)) + std::abs(qBlue(p) - qBlue(q));
        }
    return sum / (64 * 48 * 3);
}

}  // namespace

// --selftest-ai <CC0 folder> --data-dir <d> [--lang ko] [--pictures <dir>] (plan 33 task 4): the real otaru-mcp.exe of this folder asks and changes the open
// photo of this real window over the pipe. <CC0 folder> is read only; the test catalog <d> and <stem>-*.json beside it are under the build tree, the server's
// --config too. Checks, in order (each named in the result line):
// - off: a new window does not listen and the server says so; the Settings entry turns it on, saved at once;
// - current: the id, the name, every setting and the picture (a JPEG of at most 1568 px that shows what the Navigator shows); no folder, GPS or serial;
// - one_step: film, exposure and contrast at once: ONE History step with its name, the panel and the info line; undo() exact, redo() back;
// - as_by_hand: the exposure on an automatic photo: the very step the slider makes; undo makes it automatic again;
// - same: the values it has: no step, "changed" false; the exposure of an automatic photo set to its own value is a step;
// - many: more than four names; mist: the preparing sign;
// - preview: a preset under the mouse: the photo's own settings and picture are sent; a change ends the preview and starts from the photo's own;
// - refused: each case of R16, by its sentence, with the History, the settings and every record file as they were;
// - no_picture: Grid, 100 %, the crop tool, and a graphics card that is busy for longer than 3 s: an answer without a picture, the window never waiting;
// - other_catalog: a server registered with another catalog sees and changes nothing, nor does one whose catalog is changed while it waits; off_again: the switch ends what is waiting;
// - restart: the steps, their name and the switch after a new start;
// - config: the user's app.json, edits, thumbs, catalogs and the photos' folder untouched.
// --pictures <dir>: the window with the info line and the Settings menu, saved on the way. Exit 0 when every check passes, else 1.
int selftest_ai(const Options& o) {
    if (o.data_dir.empty() || o.photo.empty()) {
        print_line("selftest-ai: usage error: --selftest-ai <CC0 folder> --data-dir <d> [--lang ko] [--pictures <dir>]", o.report);
        return 1;
    }
    const fs::path a = normal_path(o.data_dir), parent = a.parent_path(), root = build_root(), cc0 = normal_path(o.photo);
    const std::wstring stem = a.stem().wstring();
    const fs::path app_json = parent / (stem + L"-app.json"), presets_file = parent / (stem + L"-presets.json"), scratch = parent / (stem + L"-picture.jpg"),
                   other = parent / (stem + L"_other.otaru"), outdir = parent / (stem + L"-out");
    const std::vector<fs::path> files{cc0 / kPhotoA, cc0 / kPhotoB, cc0 / kPhotoC};
    for (const fs::path& f : files)
        if (!fs::is_regular_file(f)) {
            print_line("selftest-ai: not a CC0 sample: " + u8(f), o.report);
            return 1;
        }
    const auto tidy = [&] {
        clean_data_dir(a, root);
        clean_data_dir(other, root);
        std::error_code ec;
        for (const fs::path& f : {app_json, presets_file, scratch}) fs::remove(f, ec);
        if (wide(outdir).starts_with(wide(root))) fs::remove_all(outdir, ec);
    };
    tidy();
    const auto cc0_before = listing(cc0);
    const auto stamp_before = config_stamp();
    const auto deadline = Clock::now() + std::chrono::seconds(560);
    const std::string lang = language() == Lang::Ko ? "ko" : "en";
    std::string line = "selftest-ai:", records;
    bool all = true;
    const auto check = [&](const std::string& name, const std::string& why) {
        line += " " + name + (why.empty() ? "=ok" : "=WRONG(" + why + ")");
        all = all && why.empty();
        if (!o.report.empty()) std::ofstream(o.report, std::ios::binary) << line << records << " [progress]\n";
    };
    std::string plain;   // a preset's id
    {
        PresetStore store(presets_file);
        RenderSettings s = portra_start(app_default_settings());
        s.edit.contrast = 40;
        s.edit.saturation = -80;
        plain = store.add(L"Plain", CopyMask(1) << unsigned(CopyGroup::Basic), s).id;
    }

    std::atomic<int> stall{0};   // ms the graphics card's thread stops after its next full render
    std::vector<FrameTimes> seen;
    int asked = 0;       // the warning before the switch goes on, and its answer
    bool allow = false;
    std::unique_ptr<MainWindow> w;
    std::unique_ptr<RealMouseGuard> guard;
    const auto start = [&](bool create) -> std::string {   // empty: up; else why not
        auto n = std::make_unique<MainWindow>(/*activate=*/false);
        n->set_auto_exposure(true);
        n->set_ai_control(load_app_config(app_json).ai_control);   // as main.cpp: before config_path; no file at first
        const AppConfig saved = load_app_config(app_json);
        n->set_ai_catalogs(saved.ai_all_catalogs, saved.ai_catalogs);
        n->config_path = app_json;
        n->presets_path = presets_file;
        n->reload_presets();
        n->confirm_ai_control = [&asked, &allow] { return ++asked, allow; };
        if (create) {
            std::vector<PhotoRef> refs;
            for (const fs::path& f : files) refs.push_back(photo_ref(f));
            Catalog::open(a, true)->add_photos(refs);
            Catalog::open(other, true)->add_photos(refs);
        }
        if (!n->open_catalog(a, false)) return "catalog: " + narrow(n->catalog_problem());
        if (!n->start_rendering(o.validate)) return narrow(n->status());
        seen.clear();
        n->on_frame = [&seen](const FrameTimes& f) { seen.push_back(f); };
        n->renderer()->on_full_pixels = [&stall](JobKind, std::span<const float>) {
            if (const int ms = stall.exchange(0)) std::this_thread::sleep_for(std::chrono::milliseconds(ms));
        };
        if (!n->source().photos.empty()) n->show_index(n->current());   // the catalog opened before rendering: its open photo again, now it can load
        guard = std::make_unique<RealMouseGuard>(n.get());
        n->show();
        cover_work_area(*n);
        const bool ready = pump_until([&] { return n->renderer()->ready(); }, deadline);
        w = std::move(n);
        return ready ? std::string() : std::string("not ready");
    };
    const auto close = [&] {
        w->on_frame = {};
        w->close();
        const bool ok = w->closed();
        guard.reset();
        w.reset();
        return ok;
    };
    const auto shown = [&](const RenderSettings& s) {   // the full render of s on the screen and nothing more coming
        const bool ok = pump_until(
            [&] {
                const auto last = std::find_if(seen.rbegin(), seen.rend(), [](const FrameTimes& f) { return f.kind != JobKind::View; });
                return last != seen.rend() && last->generation == w->generation() && last->settings == s && (last->kind == JobKind::Release || last->kind == JobKind::Load);
            },
            Clock::now() + std::chrono::seconds(40));
        settle(300);
        return ok;
    };
    const auto open = [&](size_t i) {
        w->show_index(i);
        const uint64_t g = w->generation();
        const bool ok = pump_until(
            [&] {
                return w->adjustments().photo().has_value() &&
                       std::any_of(seen.begin(), seen.end(), [&](const FrameTimes& f) { return f.generation == g && f.kind == JobKind::Load; });
            },
            Clock::now() + std::chrono::seconds(40));
        settle(400);
        return ok;
    };
    const auto edit = [&](const char* control, const std::function<void(RenderSettings&)>& f) {   // as the panel's rows do
        RenderSettings s = w->settings();
        f(s);
        w->adjustments().set_settings(s);
        w->settings_changed(s, Change{control});
    };
    const auto edits_files = [&] {
        w->edits()->flush();
        return file_hashes(w->catalog()->edits_dir());
    };
    const auto id_now = [&] { return photo_key(w->source().photos[w->current()]); };
    const auto newest = [&] {   // the newest step's name, in the screen's language
        const History& h = w->history();
        return h.position() ? step_label(h.step(h.position() - 1).control, h.current(), w->adjustments().photo().value_or(kDaylightXy), w->adjustments().profiles()) : std::wstring();
    };
    const auto picture = [&](const char* what) {
        if (o.pictures.empty()) return true;
        wait_zoom_text_gone(*w);
        std::optional<NavImage> canvas;
        w->capture_canvas([&canvas](const NavImage& i) { canvas = i; });
        return pump_until([&] { return canvas.has_value(); }, Clock::now() + std::chrono::seconds(10)) &&
               window_image(*w, w->devicePixelRatioF(), &*canvas).save(QString::fromStdWString((o.pictures / ("2026-12-24_ai-" + std::string(what) + "_" + lang + ".png")).wstring()));
    };
    const auto finish = [&] {
        if (w) close();
        tidy();
        print_line(line + records, o.report);
        return all ? 0 : 1;
    };

    if (!o.pictures.empty()) fs::create_directories(o.pictures);
    if (const std::string up = start(true); !up.empty()) {
        check("start", up);
        return finish();
    }
    if (!open(0)) {
        check("start", "photo");
        return finish();
    }
    edit("film", [](RenderSettings& s) { s.film = "kodak_portra_400"; });
    shown(w->settings());
    auto server = std::make_unique<Mcp>(a, app_json);

    {   // off
        Why why;
        why("listens", !w->ai_control() && !w->ai_listening() && !w->action(Act::AiControl)->isChecked());
        const Told no = server->ask("get_current_photo");   // Settings › Catalogs AI Can See: none at first
        why("not seen", no.there && no.error && no.text.find("Catalogs AI Can See") != std::string::npos);
        w->set_ai_catalogs(false, {a, other});
        {   // another OTARU window takes it away: no other save of this one brings it back
            AppConfig other_window = load_app_config(app_json);
            other_window.ai_catalogs.clear();
            save_app_config(app_json, other_window);
            w->set_ai_control(true);
            w->set_ai_control(false);
            w->set_carry_settings(!w->carry_settings());
            w->set_carry_settings(!w->carry_settings());
            why("stays away", load_app_config(app_json).ai_catalogs.empty());
            w->set_ai_catalogs(false, {a, other});
            w->set_ai_control(true);   // the same of the control
            other_window = load_app_config(app_json);
            why("control saved", other_window.ai_control);
            other_window.ai_control = false;
            save_app_config(app_json, other_window);
            const Told off = server->ask("get_current_photo");   // no save in between: the question itself finds it off
            why("control stays off", off.error && !load_app_config(app_json).ai_control && !w->ai_control() && !w->ai_listening() && !w->action(Act::AiControl)->isChecked());
            w->config_path = app_json / L"x.json";   // cannot be written: below a file
            w->set_ai_catalogs(false, {});
            w->config_path = app_json;
            w->set_carry_settings(!w->carry_settings());
            w->set_carry_settings(!w->carry_settings());
            w->set_ai_control(true);
            w->set_ai_control(false);
            why("a failed save comes later", load_app_config(app_json).ai_catalogs.empty());
            w->set_ai_catalogs(false, {a, other});
        }
        why("saved seen", load_app_config(app_json).ai_catalogs.size() == 2 && !load_app_config(app_json).ai_all_catalogs);
        const Told t = server->ask("get_current_photo");   // the same server: at once
        why("says", t.there && t.error && t.text == kOff);
        w->action(Act::AiControl)->trigger();
        why("not allowed", asked == 1 && !w->ai_control() && !w->ai_listening() && !w->action(Act::AiControl)->isChecked() && !load_app_config(app_json).ai_control);
        allow = true;
        w->action(Act::AiControl)->trigger();
        why("on", asked == 2 && w->ai_control() && w->ai_listening() && w->action(Act::AiControl)->isChecked());
        why("saved", load_app_config(app_json).ai_control);
        why("tip", w->action(Act::AiControl)->toolTip() == qs(tr(Str::AiControlTip)));
        if (!o.pictures.empty())
            for (QAction* act : w->findChildren<QAction*>())
                if (act->menu() && act->menu()->actions().contains(w->action(Act::AiControl))) {
                    act->menu()->ensurePolished();
                    act->menu()->adjustSize();
                    why("picture", act->menu()->grab().save(QString::fromStdWString((o.pictures / ("2026-12-24_ai-settings-menu_" + lang + ".png")).wstring())));
                }
        check("off", why.s);
    }
    {   // current
        Why why;
        const Told t = server->ask("get_current_photo");
        why("answer " + t.text.substr(0, t.error ? 300 : 0), t.there && !t.error);
        why("id", t.data.value("id", "") == id_now() && t.data.value("name", "") == kPhotoA);
        why("settings", t.data.value("settings", Json()) == settings_json(w->settings(), w->adjustments().photo()));
        QSize size;
        const double off = far_from(t.jpeg, w->navigator()->image(), scratch, &size);
        why("picture", off >= 0 && off < kSameScene && !t.data.contains("no_picture"));
        if (!o.pictures.empty()) std::ofstream(o.pictures / ("2026-12-24_ai-sent_" + lang + ".jpg"), std::ios::binary).write(t.jpeg.constData(), t.jpeg.size());
        why("size", std::max(size.width(), size.height()) <= 1568 && std::max(size.width(), size.height()) >= 400 && t.jpeg.size() < 4'000'000);
        const std::string whole = t.text + t.data.dump();
        for (const std::string& never : {u8(cc0), u8(a), std::string(":\\"), std::string(":/"), std::string("gps"), std::string("serial")}) why("never " + never, whole.find(never) == std::string::npos);
        const Told bare = server->ask("get_current_photo", {{"picture", false}});
        why("without", bare.there && !bare.error && bare.jpeg.isEmpty() && !bare.data.contains("no_picture") && bare.data.value("settings", Json()) == t.data.value("settings", Json()));
        check("current", why.s);
        records += std::format(" current_ms={:.0f} current_gap_ms={:.1f} jpeg_kb={} jpeg={}x{} far={:.2f} bare_ms={:.0f}", t.ms, t.gap, t.jpeg.size() / 1024, size.width(), size.height(), off, bare.ms);
    }
    {   // one_step
        Why why;
        const RenderSettings before = w->settings(), entry = w->history().current();
        const size_t steps = w->history().steps(), position = w->history().position();
        why("auto", entry.auto_exposure && entry.ae_ev != 0);
        const Told t = server->ask("change_settings", {{"photo_id", id_now()}, {"changes", {{"film", "kodak_gold_200"}, {"exposure_ev", 0.5}, {"edit_contrast", 25}}}});
        why("answer", t.there && !t.error && t.data.value("changed", false));
        why("one", w->history().steps() == steps + 1 && w->history().position() == position + 1);
        const RenderSettings after = w->settings(), step = w->history().current();
        why("values", after.film == "kodak_gold_200" && after.exposure_ev == 0.5 && after.edit.contrast == 25 && after.ae_ev == 0 && !step.auto_exposure);
        why("told", t.data.value("settings", Json()) == settings_json(after, w->adjustments().photo()));
        why("panel", w->adjustments().settings() == after);
        why("name", newest() == (lang == "ko" ? L"AI가 바꿈" : L"AI change"));
        const std::wstring said = w->status();
        why("info", lang == "ko" ? said.starts_with(L"AI가 바꿈: ") && said.find(L"필름") != std::wstring::npos && said.find(L"노출") != std::wstring::npos
                                 : said.starts_with(L"AI changed: ") && said.find(L"Film") != std::wstring::npos && said.find(L"Exposure") != std::wstring::npos && said.find(L"Contrast") != std::wstring::npos);
        records += " info='" + narrow(said) + "'";
        why("screen", shown(after));
        why("picture", picture("info-line"));
        w->undo();
        why("undone", w->settings() == before && w->history().current() == entry && w->history().position() == position && w->adjustments().settings() == before);
        w->redo();
        why("redone", w->settings() == after && w->history().current() == step && w->history().position() == position + 1);
        w->undo();
        why("own", shown(before));
        check("one_step", why.s);
        records += std::format(" change_ms={:.0f} change_gap_ms={:.1f}", t.ms, t.gap);
    }
    {   // as_by_hand
        Why why;
        const RenderSettings entry = w->history().current();
        const double value = std::round((entry.exposure_ev + 0.7) * 20) / 20;
        edit("exposure_ev", [&](RenderSettings& s) { s.exposure_ev = value; });
        const RenderSettings hand = w->history().current(), hand_shown = w->settings();
        why("hand", !hand.auto_exposure && hand.ae_ev == 0);
        w->undo();
        const Told t = server->ask("change_settings", {{"photo_id", id_now()}, {"changes", {{"exposure_ev", value}}}});
        why("answer", t.there && !t.error);
        why("the_same", w->history().current() == hand && w->settings() == hand_shown);
        w->undo();
        why("auto_again", w->history().current() == entry && entry.auto_exposure && entry.ae_ev != 0);
        // a film alone keeps the photo automatic, metered through the new film, as the panel's film does
        edit("film", [](RenderSettings& s) { s.film = "kodak_gold_200"; });
        const RenderSettings film = w->history().current();
        w->undo();
        server->ask("change_settings", {{"photo_id", id_now()}, {"changes", {{"film", "kodak_gold_200"}}}});
        why("film", film.auto_exposure && film.ae_ev != 0 && w->history().current() == film);
        w->undo();
        why("own", shown(w->settings()) && w->history().current() == entry);
        check("as_by_hand", why.s);
    }
    {   // same
        Why why;
        const auto was = edits_files();
        const size_t steps = w->history().steps(), position = w->history().position();
        const RenderSettings before = w->settings(), entry = w->history().current();
        Json now = settings_json(before, w->adjustments().photo());
        const Told t = server->ask("change_settings", {{"photo_id", id_now()}, {"changes", {{"film", now["film"]}, {"edit_contrast", now["edit_contrast"]}, {"wb_temperature_k", now["wb_temperature_k"]}, {"wb_tint", now["wb_tint"]}}}});
        why("answer", t.there && !t.error && t.data.contains("changed") && t.data["changed"] == false);
        why("no_step", w->history().steps() == steps && w->history().position() == position && w->settings() == before);
        why("record", edits_files() == was);
        server->ask("change_settings", {{"photo_id", id_now()}, {"changes", {{"exposure_ev", now["exposure_ev"]}}}});
        why("by_hand_now", w->history().position() == position + 1 && !w->history().current().auto_exposure && w->settings().ae_ev == 0);
        w->undo();
        why("auto_again", w->history().current() == entry);
        check("same", why.s);
    }
    {   // many, mist
        Why why;
        const size_t position = w->history().position();
        const Told t = server->ask("change_settings", {{"photo_id", id_now()}, {"changes", {{"edit_contrast", 10}, {"edit_saturation", 10}, {"edit_highlights", -20}, {"edit_shadows", 20}, {"grain_rms_scale", 1.5}, {"halation_amount", 1.5}}}});
        why("answer", t.there && !t.error && w->history().position() == position + 1);
        why("rest", w->status().ends_with(lang == "ko" ? L" 외 2개" : L" and 2 more"));
        records += " info_many='" + narrow(w->status()) + "'";
        why("screen", shown(w->settings()));
        why("picture", picture("info-line-many"));
        w->undo();
        why("preparing_no", w->preparing().empty());
        const AiAnswer m = w->ai_change(id_now(), {{"mist_active", true}});
        why("mist", m.problem.empty() && w->settings().mist.active && !w->preparing().empty());
        why("mist_shown", shown(w->settings()) && w->preparing().empty());
        w->undo();
        shown(w->settings());
        check("many", why.s);
    }
    {   // preview
        Why why;
        PresetList* list = w->preset_list();
        const RenderSettings own = w->settings();
        const QImage own_nav = w->navigator()->image();
        const QByteArray own_jpeg = server->ask("get_current_photo").jpeg;
        const auto rest = [&] {
            QEvent leave(QEvent::Leave);
            QCoreApplication::sendEvent(list, &leave);
            for (size_t i = 0; i < list->rows(); ++i)
                if (list->row_at(i).id == plain) {
                    std::unique_ptr<QMouseEvent> e(hover(list, list->row(i).center()));
                    QCoreApplication::sendEvent(list, e.get());
                }
            return pump_until([&] { return w->preset_preview() != nullptr; }, Clock::now() + std::chrono::milliseconds(900)) && shown(*w->preset_preview());
        };
        why("on", rest());
        const QImage preset_nav = w->navigator()->image();
        const Told bare = server->ask("get_current_photo", {{"picture", false}});
        why("own_settings", bare.data.value("settings", Json()) == settings_json(own, w->adjustments().photo()));
        why("stays", w->preset_preview() != nullptr);   // no picture was asked for: the user goes on looking
        const Told t = server->ask("get_current_photo");
        why("own_settings_too", t.data.value("settings", Json()) == settings_json(own, w->adjustments().photo()));
        const double mine = far_from(t.jpeg, own_nav, scratch), preset = far_from(t.jpeg, preset_nav, scratch);
        why("own_picture", mine >= 0 && preset > mine + 3 && t.jpeg == own_jpeg);   // the very bytes as without a preview
        shown(own);
        const size_t position = w->history().position();
        why("again", rest());
        const Told c = server->ask("change_settings", {{"photo_id", id_now()}, {"changes", {{"edit_shadows", 30}}}});
        RenderSettings want = own;
        want.edit.shadows = 30;
        why("change", !c.error && !w->preset_preview() && w->settings() == want && w->history().position() == position + 1 && shown(want));
        QEvent leave(QEvent::Leave);
        QCoreApplication::sendEvent(list, &leave);
        w->undo();
        why("own", w->settings() == own && shown(own));
        check("preview", why.s);
        records += std::format(" preview_far={:.2f}/{:.2f}", mine, preset);
    }

    // One refusal: its sentence, and the History, the settings and every record file as they were
    const std::vector<SettingChange> three{{"film", std::string("kodak_gold_200")}, {"exposure_ev", 1.0}, {"edit_contrast", 33.0}};
    const auto refused = [&](const char* says, const std::string& id, const std::vector<SettingChange>& changes) {
        const auto was = edits_files();
        const RenderSettings s = w->settings(), entry = w->history().current();
        const size_t steps = w->history().steps(), position = w->history().position();
        const AiAnswer t = w->ai_change(id, changes);
        const bool right = t.problem.find(says) != std::string::npos && t.problem.find('\\') == std::string::npos;
        if (!right) records += std::string(" [") + says + "] got '" + t.problem + "'";
        return right && w->settings() == s && w->adjustments().settings() == s && w->history().current() == entry && w->history().steps() == steps &&
               w->history().position() == position && edits_files() == was;
    };
    {   // refused
        Why why;
        const std::string id_a = id_now();
        const auto wire = server->ask("change_settings", {{"photo_id", id_a}, {"changes", {{"edit_contrast", 10}, {"exposure_ev", 99}, {"crop_angle", 3}}}});
        why("values_wire", wire.there && wire.error && wire.text.find("exposure_ev") != std::string::npos && wire.text.find("crop_angle") != std::string::npos);
        why("values", refused("exposure_ev", id_a, {{"edit_contrast", 10.0}, {"exposure_ev", 99.0}}));
        why("none", refused("", id_a, {}));

        SliderRow* row = w->adjustments().slider("exposure_ev");
        const double t0 = row->track_t(row->value());
        const auto drag = [&](QEvent::Type type, double t) {
            std::unique_ptr<QMouseEvent> e(mouse(row, type, row->point_at(t)));
            QCoreApplication::sendEvent(row, e.get());
        };
        drag(QEvent::MouseButtonPress, t0);
        drag(QEvent::MouseMove, t0 + 0.1);
        why("slider", w->adjustments().dragging() && refused("dragging", id_a, three));
        drag(QEvent::MouseButtonRelease, t0 + 0.1);
        w->undo();

        w->set_crop_mode(true);
        settle(300);
        const QPointF mid(w->canvas()->width() / 2.0, w->canvas()->height() / 2.0);
        const auto on_canvas = [&](QEvent::Type type, QPointF p) {
            std::unique_ptr<QMouseEvent> e(mouse(w->canvas(), type, p));
            QCoreApplication::sendEvent(w->canvas(), e.get());
        };
        on_canvas(QEvent::MouseButtonPress, mid);
        on_canvas(QEvent::MouseMove, mid + QPointF(40, 30));
        why("crop", refused("dragging", id_a, three));
        on_canvas(QEvent::MouseMove, mid);
        on_canvas(QEvent::MouseButtonRelease, mid);
        w->set_crop_mode(false);

        row->begin_edit();
        why("box", row->editor() && refused("typing", id_a, three));
        w->adjustments().commit_edit();
        why("box_closed", !row->editor());

        {
            QDialog d(w.get());
            d.setAttribute(Qt::WA_DontShowOnScreen);
            d.setModal(true);
            d.show();
            why("dialog", QApplication::activeModalWidget() && refused("dialog or a menu", id_a, three));
        }
        {
            QWidget m(w.get(), Qt::Popup);   // as a menu's window, one pixel of it: Qt knows a popup only once it is shown
            m.setGeometry(QRect(w->mapToGlobal(QPoint(2, 2)), QSize(1, 1)));
            m.show();
            why("menu", QApplication::activePopupWidget() && refused("dialog or a menu", id_a, three));
        }
        w->set_mode(Mode::Grid);
        why("grid", refused("shows the Library", id_a, three));
        w->set_mode(Mode::Loupe);
        why("loupe", refused("shows the Library", id_a, three));
        w->set_mode(Mode::Develop);
        why("back", shown(w->settings()));

        {   // an export runs
            size_t done = 0;
            w->on_batch = [&](const BatchResult&) { ++done; };
            ExportChoice c;
            c.settings.default_path = false;
            c.settings.folder = outdir;
            c.settings.tmpl = L"{name}";
            c.settings.open_after = false;
            c.settings.background = true;
            fs::create_directories(outdir);
            w->export_photos({w->source().photos[1], w->source().photos[2]}, c);
            why("export", w->exporting() && refused("exporting", id_a, three));
            why("export_ended", pump_until([&] { return done > 0 && !w->exporting(); }, deadline));
            w->on_batch = {};
            settle(300);
        }
        {   // the library works: the photos' times are read for the first time
            const auto sort = [&](Str by) { action_texted(menu_titled(*w, qs(tr(Str::MenuSort))), qs(tr(by)))->trigger(); };
            sort(Str::ActSortTime);
            why("library", w->reject_while_busy(false) && refused("working on the library", id_a, three));
            why("library_ended", pump_until([&] { return !w->reject_while_busy(false); }, deadline));
            sort(Str::ActSortName);
            settle(300);
            why("still_a", id_now() == id_a);
        }

        const std::string id_b = photo_key(w->source().photos[1]), id_c = photo_key(w->source().photos[2]);
        const Told before = server->ask("get_current_photo", {{"picture", false}});
        why("a_is_open", before.data.value("id", "") == id_a);
        why("b_opens", open(1));
        const auto was = edits_files();
        const size_t steps = w->history().steps();
        const Told old = server->ask("change_settings", {{"photo_id", id_a}, {"changes", {{"edit_contrast", 44}}}});   // Review Focus 4
        why("old_id", old.there && old.error && old.text.find("another photo is open") != std::string::npos && w->history().steps() == steps && edits_files() == was);
        why("old_id_here", refused("another photo is open", id_a, three));
        const std::vector<SettingChange> contrast{{"edit_contrast", 12.0}};
        why("b_id", w->ai_change(id_b, contrast).problem.empty() && w->history().steps() == steps + 1);
        w->undo();

        w->show_index(2);
        why("loading", refused("still being opened", id_c, three));
        why("loading_current", server->ask("get_current_photo", {{"picture", false}}).there);
        why("c_opens", open(2));
        w->edits()->flush();
        w->show_index(1);
        open(1);
        {   // a record that cannot be read is never written over: the photo cannot be recorded
            const fs::path rec = w->catalog()->edits_dir() / (id_c + ".json");
            why("c_has_a_record_place", wide(rec).starts_with(wide(root)));
            std::ofstream(rec, std::ios::binary | std::ios::trunc) << "{ this is no record";
            why("reopened", w->open_catalog(other, false) && w->open_catalog(a, false) && open(2));
            why("unrecordable", refused("cannot save", id_c, three));
            std::error_code ec;
            why("record_kept", fs::file_size(rec, ec) == 19);
            fs::remove(rec, ec);
        }
        check("refused", why.s);
    }
    {   // no_picture
        Why why;
        why("a", w->open_catalog(other, false) && w->open_catalog(a, false) && open(0) && shown(w->settings()));
        const auto none = [&](const char* name, const char* says) {
            const Told t = server->ask("get_current_photo");
            why(name, t.there && !t.error && t.jpeg.isEmpty() && t.data.value("id", "") == id_now() && t.data.value("no_picture", "").find(says) != std::string::npos && t.ms < 1500);
        };
        w->set_mode(Mode::Grid);
        none("grid", "Library");
        w->set_mode(Mode::Develop);
        why("develop", shown(w->settings()));
        w->zoom_to(1);
        none("zoomed", "zoomed in");
        w->fit();
        w->set_crop_mode(true);
        none("crop", "cropping");
        w->set_crop_mode(false);
        w->before_film(true);
        none("before", "without its film");
        w->before_film(false);
        settle(500);
        stall = 4500;
        edit("edit_contrast", [](RenderSettings& s) { s.edit.contrast = 5; });
        pump_until([&] { return stall == 0; }, Clock::now() + std::chrono::seconds(10));   // the card's thread sleeps now
        const Told t = server->ask("get_current_photo");
        why("three_seconds", t.there && !t.error && t.jpeg.isEmpty() && t.data.value("no_picture", "").find("3 seconds") != std::string::npos && t.ms > 2900 && t.ms < 3800);
        why("no_wait", t.gap < 100);
        why("picture_after", shown(w->settings()) && !server->ask("get_current_photo").jpeg.isEmpty());
        // asked while the change is still being rendered: the picture of the new settings, never the old
        const QImage nav = w->navigator()->image();
        w->ai_change(id_now(), {{"edit_saturation", -100.0}});
        const Told late = server->ask("get_current_photo");
        shown(w->settings());
        const double now = far_from(late.jpeg, w->navigator()->image(), scratch), then = far_from(late.jpeg, nav, scratch);
        why("newest", now >= 0 && now < kSameScene && then > now + 2);
        w->undo();
        w->undo();
        shown(w->settings());
        check("no_picture", why.s);
        records += std::format(" stalled_ms={:.0f} stalled_gap_ms={:.1f} late_ms={:.0f} late_far={:.2f}/{:.2f}", t.ms, t.gap, late.ms, now, then);
    }
    {   // other_catalog
        Why why;
        Mcp stranger(other, app_json);
        const size_t steps = w->history().steps();
        const Told t = stranger.ask("get_current_photo", {{"picture", false}});
        why("current", t.there && t.error && t.text.find("another catalog") != std::string::npos && t.text.find('\\') == std::string::npos);
        const Told c = stranger.ask("change_settings", {{"photo_id", id_now()}, {"changes", {{"edit_contrast", 44}}}});
        why("change", c.there && c.error && c.text.find("another catalog") != std::string::npos && w->history().steps() == steps);
        stall = 2500;
        edit("edit_contrast", [](RenderSettings& s) { s.edit.contrast = 7; });
        pump_until([&] { return stall == 0; }, Clock::now() + std::chrono::seconds(10));
        server->say("get_current_photo", Json::object());   // waits for its picture
        settle(400);
        const size_t edited = w->history().steps();   // the steps undone above are gone with this edit
        const RenderSettings then = w->settings();
        why("switched", w->open_catalog(other, false) && open(1));
        const Told late = server->hear();
        why("waiting", late.there && late.error && late.jpeg.isEmpty() && late.text.find("another catalog") != std::string::npos);
        why("back", w->open_catalog(a, false) && open(0) && w->history().steps() == edited && w->settings() == then);
        w->undo();
        shown(w->settings());
        check("other_catalog", why.s);
    }
    size_t steps = 0;
    const RenderSettings before = w->settings();
    RenderSettings kept, kept_entry;
    {   // off_again: what waits is told, the window is gone for the server at once
        Why why;
        stall = 2500;
        edit("edit_contrast", [](RenderSettings& s) { s.edit.contrast = 8; });
        pump_until([&] { return stall == 0; }, Clock::now() + std::chrono::seconds(10));
        server->say("get_current_photo", Json::object());
        settle(400);
        w->action(Act::AiControl)->trigger();
        const Told t = server->hear();
        why("told", t.there && t.error && t.ms < 1500);
        why("off", !w->ai_control() && !w->ai_listening() && !load_app_config(app_json).ai_control);
        const Told u = server->ask("get_current_photo");
        why("says", u.there && u.error && u.text == kOff);
        w->action(Act::AiControl)->trigger();
        why("on", w->ai_listening());
        shown(w->settings());
        w->undo();
        why("own", w->settings() == before);
        const Told c = server->ask("change_settings", {{"photo_id", id_now()}, {"changes", {{"film", "kodak_gold_200"}, {"exposure_ev", 0.5}, {"edit_contrast", 25}}}});
        why("change", c.there && !c.error);
        steps = w->history().steps();
        kept = w->settings();
        kept_entry = w->history().current();
        check("off_again", why.s);
    }
    {   // restart
        Why why;
        why("closed", close());
        const Told gone = server->ask("get_current_photo");
        why("gone", gone.there && gone.error && gone.text == kOff);
        const std::string up = start(false);
        why("up", up.empty());
        why("listens", w->ai_control() && w->ai_listening());
        why("seen", load_app_config(app_json).ai_catalogs.size() == 2);
        why("photo", open(0) && w->settings() == kept && w->history().current() == kept_entry && w->history().steps() == steps);
        why("name", newest() == tr(Str::StepAiChange) && w->history().step(w->history().position() - 1).control == "ai_change");
        w->undo();
        why("undone", w->settings() == before);
        w->redo();
        why("redone", w->settings() == kept);
        why("same_server", !server->ask("get_current_photo", {{"picture", false}}).error);
        check("restart", why.s);
    }
    if (!all) records += " refusals:" + server->told;
    server.reset();
    if (w) close();
    check("config", config_stamp() == stamp_before && listing(cc0) == cc0_before ? "" : "changed");
    return finish();
}

}  // namespace otaru::app
