#include "app/selftest_util.hpp"

#include <QAction>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMenu>
#include <QPainter>
#include <QRect>
#include <QScreen>
#include <QTimeZone>
#include <QWidget>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <iterator>
#include <thread>

#include "app/app_config.hpp"
#include "app/canvas_widget.hpp"
#include "app/catalog.hpp"
#include "app/controls.hpp"
#include "app/main_window.hpp"
#include "app/platform.hpp"
#include "app/slider_row.hpp"
#include "app/style.hpp"
#include "app/theme.hpp"
#include "app/thumb_strip.hpp"

namespace otaru::app {

namespace fs = std::filesystem;

void start_on_film(MainWindow& w) {
    w.set_carry_settings(true);   // off at first (owner 2026-11-26, spec 6.70 3): the start below is carried into the open
    w.set_carry_step(false);      // plan 29 task 2: these fixtures carry the film as every photo's start, not as a step (gui_edits and gui_ae's carry_* check the step)
    w.settings_changed(portra_start(app_default_settings()), Change{});
}

double ms_of(Clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); }

ConfigStamp config_stamp() {
    const fs::path app = app_config_path(), dir = app.parent_path(), docs = documents_folder(),
                   def = default_catalog_path(docs);
    const fs::path paths[] = {app, dir / L"edits", dir / L"cache" / L"thumbs",
                              docs.empty() ? fs::path() : docs / L"OTARU",
                              def.empty() ? fs::path() : def / L"catalog.json"};   // empty: not there
    static_assert(std::size(paths) == std::tuple_size_v<ConfigStamp>);
    ConfigStamp s;
    for (size_t i = 0; i < s.size(); ++i) {
        std::error_code ec;
        const bool exists = fs::exists(paths[i], ec);
        s[i] = {exists, exists ? fs::last_write_time(paths[i], ec) : fs::file_time_type{}};
    }
    return s;
}

std::vector<std::tuple<std::wstring, qint64, qint64>> listing(const fs::path& dir) {
    std::vector<std::tuple<std::wstring, qint64, qint64>> v;
    for (const QFileInfo& f : QDir(QString::fromStdWString(dir.wstring()))
                                  .entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden |
                                                     QDir::System,
                                                 QDir::Name))
        v.emplace_back(f.fileName().toStdWString(), f.size(), f.lastModified(QTimeZone::UTC).toMSecsSinceEpoch());
    return v;
}

void settle(int ms) { pump_until([] { return false; }, Clock::now() + std::chrono::milliseconds(ms)); }

void wait_zoom_text_gone(MainWindow& w) {
    pump_until([&] { return w.zoom_text().empty(); }, Clock::now() + std::chrono::seconds(4));
}

InfoOverlay info_overlay_option(const Options& o) {
    return o.info_overlay == "info1" ? InfoOverlay::Info1
           : o.info_overlay == "info2" ? InfoOverlay::Info2
                                       : InfoOverlay::Off;
}

ViewMarks marks_option(const Options& o) {
    static constexpr std::pair<const char*, Guide> kGuides[] = {
        {"thirds", Guide::Thirds},     {"golden_ratio", Guide::GoldenRatio}, {"golden_spiral", Guide::GoldenSpiral},
        {"diagonal", Guide::Diagonal}, {"harmonic", Guide::Harmonic},        {"grid", Guide::Grid},
        {"centre", Guide::Centre}};
    ViewMarks m;
    for (const auto& [name, guide] : kGuides)
        if (o.guide == name) m.guide = guide;
    m.turn = o.guide_turn;
    m.aspect = o.aspect;
    m.clipping = o.clipping;
    m.split = o.split;
    return m;
}

void cover_work_area(MainWindow& w) {
    QCoreApplication::processEvents();
    const QRect work = w.screen()->availableGeometry();
    w.move(work.topLeft());
    w.resize(work.size() - (w.frameGeometry().size() - w.geometry().size()));
}

QImage window_image(MainWindow& w, double dpr, const NavImage* canvas) {
    QImage img(qRound(w.width() * dpr), qRound(w.height() * dpr), QImage::Format_RGB32);
    img.setDevicePixelRatio(dpr);
    img.fill(style::colour(style::ui().background));
    w.render(&img);
    const QWidget* c = w.canvas();
    if (c->isHidden()) return img;   // P9-R15: the grid is drawn there
    QPainter p(&img);
    const QRectF place = style::snapped(p, QRectF(QPointF(c->mapTo(&w, QPoint(0, 0))), QSizeF(c->size())));
    if (canvas && canvas->width > 0 && canvas->height > 0) {
        QImage frame(reinterpret_cast<const uchar*>(canvas->bgra.data()), canvas->width, canvas->height,
                     QImage::Format_RGB32);   // B,G,R,A bytes
        frame.setDevicePixelRatio(dpr);       // one frame pixel on one image pixel
        p.drawImage(place.topLeft(), frame);
    } else {   // as the canvas pass draws its card with no photo: the ground past the top arcs, the edges, panel
        p.fillRect(place, w.canvas_outside());
        p.setClipRect(place);   // the card's bottom edge belongs to the info line
        const QWidget* card = w.middle_card();
        style::paint_card(p, QRectF(QPointF(card->mapTo(&w, QPoint(0, 0))), QSizeF(card->size())));
    }
    return img;
}

QRect device_box(const QWidget* from, const Box& box, double dpr) {
    const QPoint at = from->mapTo(from->window(), QPoint(box.x, box.y));
    const int l = int(std::lround(at.x() * dpr)), t = int(std::lround(at.y() * dpr));
    return QRect(l, t, int(std::lround((at.x() + box.w) * dpr)) - l, int(std::lround((at.y() + box.h) * dpr)) - t);
}

bool cell_framed(const QImage& img, const ThumbStrip& s, size_t i) {
    const QRect r = device_box(&s, s.cell_rect(i), img.devicePixelRatio());
    const QRgb want = QColor(QRgb(style::ui().selection_frame)).rgb();
    const QPoint mid = r.center();
    const auto inside = [&](QPoint from, QPoint step) { return img.pixel(from) == want || img.pixel(from + step) == want; };
    return inside({r.left(), mid.y()}, {1, 0}) && inside({r.right(), mid.y()}, {-1, 0}) &&
           inside({mid.x(), r.top()}, {0, 1}) && inside({mid.x(), r.bottom()}, {0, -1});
}

Ink ink_of(const QImage& img, const QRect& box, QRgb ground) {
    std::vector<std::pair<int, QRgb>> ink;   // each ink pixel's largest channel difference from the ground, its colour
    int rows = 0, left = box.right() + 1, right = box.left() - 1, peak = 0, row_peaks = 0;
    double amount = 0;
    const QRect r = box & img.rect();
    for (int y = r.top(); y <= r.bottom(); ++y) {
        int row_peak = 0;
        for (int x = r.left(); x <= r.right(); ++x) {
            const QRgb c = img.pixel(x, y);
            const int d = std::max({std::abs(qRed(c) - qRed(ground)), std::abs(qGreen(c) - qGreen(ground)),
                                    std::abs(qBlue(c) - qBlue(ground))});
            if (d <= 12) continue;
            ink.emplace_back(d, c), amount += d, row_peak = std::max(row_peak, d);
            left = std::min(left, x), right = std::max(right, x);
        }
        rows += row_peak > 0, peak = std::max(peak, row_peak), row_peaks += row_peak;
    }
    if (ink.empty()) return {};
    const size_t n = std::max<size_t>(1, ink.size() / 10);
    std::nth_element(ink.begin(), ink.begin() + ptrdiff_t(n) - 1, ink.end(),
                     [](const auto& a, const auto& b) { return a.first > b.first; });
    double sum[3] = {};
    for (size_t i = 0; i < n; ++i) {
        sum[0] += qRed(ink[i].second);
        sum[1] += qGreen(ink[i].second);
        sum[2] += qBlue(ink[i].second);
    }
    const auto mean = [&](int k) { return int(std::lround(sum[k] / double(n))); };
    return {qRgb(mean(0), mean(1), mean(2)), rows, amount, right - left + 1, double(row_peaks) / peak};
}

double median_of(std::vector<double> v) {
    if (v.empty()) return -1;
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];
}

double percentile(std::vector<double> v, double p) {
    if (v.empty()) return -1;
    std::sort(v.begin(), v.end());
    return v[std::min(v.size(), size_t(std::ceil(p * double(v.size())))) - 1];
}

std::string u8(const std::filesystem::path& p) {
    const auto s = p.u8string();
    return {s.begin(), s.end()};
}

QString qs(std::wstring_view s) { return QString::fromWCharArray(s.data(), qsizetype(s.size())); }

QMouseEvent* mouse(QWidget* w, QEvent::Type type, QPointF p) {
    const Qt::MouseButton button = type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton;
    const Qt::MouseButtons held = type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton;
    return new QMouseEvent(type, p, w->mapToGlobal(p), button, held, Qt::NoModifier);
}

QMouseEvent* hover(QWidget* w, QPointF p) {
    return new QMouseEvent(QEvent::MouseMove, p, w->mapToGlobal(p), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
}

QKeyEvent* key(int k) { return new QKeyEvent(QEvent::KeyPress, k, Qt::NoModifier); }

RealMouseGuard::RealMouseGuard(QWidget* window) {
    drop_.window = window;
    QCoreApplication::instance()->installEventFilter(&drop_);
}

RealMouseGuard::~RealMouseGuard() { QCoreApplication::instance()->removeEventFilter(&drop_); }

size_t RealMouseGuard::ignored() const { return drop_.ignored; }

bool RealMouseGuard::Drop::eventFilter(QObject* o, QEvent* e) {
    switch (e->type()) {
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonRelease:
    case QEvent::MouseButtonDblClick:
    case QEvent::MouseMove:
    case QEvent::Wheel:
    case QEvent::ContextMenu:
        break;
    default:
        return false;
    }
    if (!e->spontaneous() || !o->isWidgetType() || static_cast<QWidget*>(o)->window() != window) return false;
    ++ignored;
    return true;
}

bool drive(const std::vector<Post>& script, Clock::time_point deadline, std::vector<Clock::time_point>* stamps) {
    if (stamps) stamps->resize(script.size());
    std::atomic<bool> posted{false};
    std::jthread poster([&] {
        auto due = Clock::now();
        for (size_t i = 0; i < script.size(); ++i) {
            due += std::chrono::milliseconds(script[i].after_ms);
            while (Clock::now() < due) std::this_thread::yield();
            if (stamps) (*stamps)[i] = Clock::now();   // just before the post (steady_clock, the frame log's clock)
            QCoreApplication::postEvent(script[i].to, script[i].event);
        }
        posted = true;
    });
    const bool ok = pump_until([&] { return posted.load(); }, deadline);
    poster.join();
    QCoreApplication::sendPostedEvents();   // those posted after the last wake
    return ok;
}

void send_key(MainWindow& w, QKeyCombination k) {
    QWidget* to = w.focusWidget() && w.focusWidget()->isVisible() ? w.focusWidget() : static_cast<QWidget*>(&w);
    QKeyEvent over(QEvent::ShortcutOverride, k.key(), k.keyboardModifiers());
    over.ignore();
    QCoreApplication::sendEvent(to, &over);
    if (over.isAccepted()) {
        QKeyEvent down(QEvent::KeyPress, k.key(), k.keyboardModifiers()), up(QEvent::KeyRelease, k.key(), k.keyboardModifiers());
        QCoreApplication::sendEvent(to, &down);
        QCoreApplication::sendEvent(to, &up);
        return;
    }
    bool fired = false;
    for (size_t a = 0; a < size_t(Act::Count); ++a)
        if (w.action(Act(a))->isEnabled() && w.action(Act(a))->shortcuts().contains(QKeySequence(k))) {
            w.action(Act(a))->trigger();
            fired = true;
        }
    if (fired) return;
    for (QAction* a : w.findChildren<QAction*>())
        if (a->isEnabled() && a->shortcuts().contains(QKeySequence(k))) a->trigger();
}

void click_cell_of(ThumbStrip* s, size_t i, Qt::KeyboardModifiers m) {
    const Box c = s->cell_rect(i);
    const QPointF p(c.x + c.w / 2.0, c.y + c.h / 2.0);
    for (const QEvent::Type t : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
        QMouseEvent e(t, p, s->mapToGlobal(p), Qt::LeftButton, t == QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton, m);
        QCoreApplication::sendEvent(s, &e);
    }
}

QMenu* menu_titled(QWidget& root, const QString& title) {
    for (QMenu* m : root.findChildren<QMenu*>())
        if (m->title() == title) return m;
    return nullptr;
}

QAction* action_texted(QMenu* menu, const QString& text) {
    if (!menu) return nullptr;
    for (QAction* a : menu->actions()) {
        if (a->text() == text) return a;
        if (QAction* in = action_texted(a->menu(), text)) return in;
    }
    return nullptr;
}

std::map<std::wstring, QByteArray> file_hashes(const fs::path& dir) {
    std::map<std::wstring, QByteArray> m;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        QFile f(QString::fromStdWString(it->path().wstring()));
        if (!f.open(QIODevice::ReadOnly)) continue;
        m[fs::relative(it->path(), dir, ec).wstring()] = QCryptographicHash::hash(f.readAll(), QCryptographicHash::Sha256);
    }
    return m;
}

std::vector<Post> slider_script(SliderRow* row, const Control& c, std::vector<QEvent::Type>& types) {
    std::vector<Post> script;
    const double t0 = row->track_t(row->value());   // P16b-R23: where the dot is on screen
    const double step = t0 <= 0.5 ? 0.016 : -0.016;   // the triangle stays within t0 .. t0 +- 0.4
    double t = t0;
    const auto add = [&](QEvent::Type type, int wait_ms) {
        script.push_back({row, mouse(row, type, row->point_at(t)), wait_ms});
        types.push_back(type);
    };
    constexpr int kMoves[] = {125, 38, 38, 38}, kGapMs[] = {0, 5, 20, 40};
    for (int k = 0, moved = 0; k < 4; ++k) {
        add(QEvent::MouseButtonPress, kGapMs[k]);
        for (int i = 0; i < kMoves[k]; ++i, ++moved) {
            t += (moved / 25) % 2 ? -step : step;
            add(QEvent::MouseMove, 8);
        }
        add(QEvent::MouseButtonRelease, 8);
    }
    return script;
}

}  // namespace otaru::app
