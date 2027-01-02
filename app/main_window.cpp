#include "app/ai_catalogs_dialog.hpp"
#include "app/main_window.hpp"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QtGui/private/qguiapplication_p.h>   // release_progress: hideModalWindow (Qt6::GuiPrivate)
#include <QCloseEvent>
#include <QDate>
#include <QDrag>
#include <QDropEvent>
#include <QFileDialog>
#include <QFontMetricsF>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMimeData>
#include <QMessageBox>
#include <QCheckBox>
#include <QClipboard>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QPainter>
#include <QPlainTextEdit>
#include <QProcess>
#include <QProxyStyle>
#include <QPushButton>
#include <QScreen>
#include <QScrollBar>
#include <QScrollArea>
#include <QSlider>
#include <QWidgetAction>
#include <QStandardPaths>
#include <QGuiApplication>
#include <QStyleOptionMenuItem>
#include <QTemporaryDir>
#include <QThread>
#include <QThreadPool>
#include <QTextEdit>
#include <QToolButton>
#include <QTime>
#include <QToolTip>
#include <QVBoxLayout>
#include <QWindow>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <numbers>
#include <cstdint>
#include <exception>
#include <fstream>
#include <future>
#include <iterator>
#include <set>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <thread>
#include <tuple>
#include <utility>

#include "app/ai_channel.hpp"
#include "app/app_config.hpp"
#include "app/auto_exposure.hpp"
#include "app/canvas_widget.hpp"
#include "app/compare_view.hpp"
#include "app/copy_dialog.hpp"
#include "app/crop_panel.hpp"
#include "app/cards.hpp"
#include "app/card_strip.hpp"
#include "app/curve_edit.hpp"
#include "app/curve_editor.hpp"
#include "app/export_dialog.hpp"
#include "app/export_progress.hpp"
#include "app/import_dialog.hpp"
#include "app/lut_dialog.hpp"
#include "app/film_key.hpp"
#include "app/info.hpp"
#include "app/marks.hpp"
#include "app/metadata_panel.hpp"
#include "app/navigator.hpp"
#include "app/photo_filter.hpp"
#include "app/collections.hpp"
#include "app/platform.hpp"
#include "app/presets.hpp"
#include "app/point_color_panel.hpp"
#include "app/qtr.hpp"
#include "app/reduce.hpp"
#include "app/relink_dialog.hpp"
#include "engine/lines.hpp"
#include "app/setting_changes.hpp"
#include "app/slider_row.hpp"
#include "app/theme.hpp"
#include "app/grid_header.hpp"
#include "app/thumb_strip.hpp"
#include "app/view.hpp"
#include "app/widgets.hpp"
#include "engine/paths.hpp"
#include "engine/white_balance.hpp"
#include "raw/raw_decode.hpp"

namespace otaru::app {

using namespace theme;

struct MainWindow::BatchJob {   // plan 31 task 4: what was fixed when Export was pressed, and what runs
    uint64_t serial = 0;
    ExportSettings es;
    ExportWatermark watermark;
    std::shared_ptr<const WatermarkPng> png;
    OutputGamut gamut{};
    std::shared_ptr<OriginalPaths> start = std::make_shared<OriginalPaths>();   // every photo the library has had since then
    std::unordered_set<std::wstring> known;   // the paths already in `start`, as text: `start` itself would ask the disk about each new one
    std::wstring why;                    // the preparing thread's own failure
    size_t total = 0;
    std::vector<BatchPhoto> photos;
    bool meter_shown = false;            // the open photo's ae_ev was not there yet
    std::atomic<bool> stop{false};
    std::atomic<size_t> prepared{0};
    std::vector<BatchItem> items;        // the preparing thread's until it is waited for
    std::unique_ptr<QThread> prep;
    std::unique_ptr<BatchRun> run;
    ~BatchJob() {
        stop = true;
        if (prep) prep->wait();
    }
};

struct MainWindow::AiControl {   // plan 33 task 4: the pipe's questions, and the pictures get_current_photo waits for
    static constexpr int kPictureMs = 3'000;   // then the answer goes without a picture
    static constexpr int kLongSide = 1568;
    struct Wait {
        uint64_t id;
        AiChannel::Reply reply;
    };
    MainWindow& w;
    AiChannel channel;
    std::vector<Wait> waits;
    uint64_t last = 0;
    QThreadPool pool;   // makes the JPEGs; the last member: waited for before the channel goes

    explicit AiControl(MainWindow& window)
        : w(window), channel([this](const nlohmann::json& q, AiChannel::Reply reply) { request(q, std::move(reply)); }, nullptr) {}
    void request(const nlohmann::json& q, AiChannel::Reply reply);
    std::string no_picture() const;   // why the screen has no whole picture of the photo; empty: it has, or will have in a moment
    void snap();                      // asks the GPU thread for what is waited for, once the screen shows the photo's own settled render
    void picture(const SnapImage& s);
    void refuse();                    // another catalog opens, or none: what waits was asked of the one before (R15)
};

namespace {
// plan 26 (P26-R6): today as the smart rules' date rules count it: this PC's local date, in days since 1970-01-01
int32_t today_days() { return int32_t(QDate::currentDate().toJulianDay() - QDate(1970, 1, 1).toJulianDay()); }

// Geometries built by the tool can differ by an ulp from a value they were meant to equal (engine/geometry.hpp): a step is made only for a real change.
bool near_geometry(const Geometry& a, const Geometry& b) {
    constexpr double eps = 1e-9;
    return a.turn == b.turn && a.mirror == b.mirror && std::abs(a.angle - b.angle) < eps && std::abs(a.cx - b.cx) < eps && std::abs(a.cy - b.cy) < eps &&
           std::abs(a.w - b.w) < eps && std::abs(a.h - b.h) < eps;
}

// Qt must never see an exception from our code: it goes to the info line instead.
template <class F>
void guarded(MainWindow& w, const F& f) {
    try {
        f();
    } catch (const std::exception& e) {
        w.set_status(widen(e.what()));
    }
}

std::wstring state_text(bool busy) { return std::wstring(app::tr(busy ? Str::InfoDeveloping : Str::InfoDeveloped)); }

constexpr int kHistoryMin = 120, kPresetRowsShown = 5, kCollectionRowsShown = 6;   // plan 14c: the History keeps this much height; the Presets section grows to this many rows
constexpr int kViewButtonPad = 5;   // beside the text of a Navigator header button: the title and "1600%" have room in both languages
constexpr int kWipeGap = 10;   // between the view icons and Image Wipe's
constexpr int kZoomShown = 1000;   // ms: the zoom text over the canvas (P11-R17)

// A card's column of widgets: side px inside its left and right edges, ends px inside its top and bottom (logical px).
QVBoxLayout* card_column(QWidget* card, int side, int ends) {
    auto* l = new QVBoxLayout(card);
    l->setContentsMargins(side, ends, side, ends);
    l->setSpacing(0);
    return l;
}

// P9-R25 (the owner's Figma, spec 7): the menu bar's metrics, a style of its own as overlay_scroll_bar's (no style
// sheet). No margins; each menu title's box its text plus kMenuItemPad at each side and kMenuBarHeight high, the boxes
// kMenuGap - 2 kMenuItemPad apart, so the texts stand kMenuGap apart (QMenuBar puts that spacing before the first box
// too, right after the corner's app name: its right margin allows for it, make_menus). Fusion draws the rest, but its
// line under the bar (the Figma's bar is flat), and a title's text centred in its rect.adjusted(0, 1, 0, -3)
// (qfusionstyle.cpp:1306): its rect is given 1 higher and 3 lower (the painter is clipped to the box), so the text sits
// in the bar's middle.
class MenuBarStyle : public QProxyStyle {
public:
    MenuBarStyle() : QProxyStyle(QStringLiteral("Fusion")) {}

    int pixelMetric(PixelMetric m, const QStyleOption* o, const QWidget* w) const override {
        if (m == PM_MenuBarHMargin || m == PM_MenuBarVMargin) return 0;
        if (m == PM_MenuBarItemSpacing) return kMenuGap - 2 * kMenuItemPad;
        return QProxyStyle::pixelMetric(m, o, w);
    }
    // A title's box from its text's advance rounded (QMenuBar's QFontMetrics rounds it up), so its text stands
    // within half a px of where the gaps put it.
    QSize sizeFromContents(ContentsType t, const QStyleOption* o, const QSize& s, const QWidget* w) const override {
        if (t != CT_MenuBarItem) return QProxyStyle::sizeFromContents(t, o, s, w);
        const auto* m = qstyleoption_cast<const QStyleOptionMenuItem*>(o);
        const int text =
            m && w ? int(std::lround(QFontMetricsF(w->font()).horizontalAdvance(QString(m->text).remove(u'&'))))
                   : s.width();
        return {text + 2 * kMenuItemPad, kMenuBarHeight};
    }
    void drawControl(ControlElement e, const QStyleOption* o, QPainter* p, const QWidget* w) const override {
        if (e == CE_MenuBarEmptyArea) return p->fillRect(o->rect, o->palette.window());
        if (const auto* m = qstyleoption_cast<const QStyleOptionMenuItem*>(o); m && e == CE_MenuBarItem) {
            QStyleOptionMenuItem item = *m;
            item.rect.adjust(0, -1, 0, 3);
            return QProxyStyle::drawControl(e, &item, p, w);
        }
        QProxyStyle::drawControl(e, o, p, w);
    }
};

// P9-R25 (spec 7): the menu bar's app name, a label as wide as its margins and its text's advance rounded (QLabel
// rounds it up; QMenuBar starts the menus at this size hint), so File's text stands within a px of the Figma's gap.
class AppName : public QLabel {
public:
    using QLabel::QLabel;
    QSize sizeHint() const override {
        const QMargins m = contentsMargins();
        return {m.left() + int(std::lround(QFontMetricsF(font()).horizontalAdvance(text()))) + m.right(),
                kMenuBarHeight};
    }
};

// P9-R25 (spec 4, 7): the menu bar's own colours over the theme's palette, its words in ButtonText (the titles) and
// WindowText (the corner's app name, a child); set again at each theme change (they are explicit).
void colour_menu_bar(QMenuBar* bar) {
    QPalette p = style::palette();
    p.setColor(QPalette::Window, style::colour(style::ui().menu_bar));
    for (const QPalette::ColorRole r : {QPalette::WindowText, QPalette::ButtonText})
        p.setColor(r, style::colour(style::ui().menu_text));
    bar->setPalette(p);
}


// Owner 2026-12-25: the ground of the grid and of Compare, as the canvas's: the surround's colour to the card's edges, its top corners round,
// the wall line round it (style::paint_card's shape; the card's lower corners are the info line's).
class ViewGround : public QWidget {
public:
    ViewGround(QWidget* parent, const MainWindow& w) : QWidget(parent), w_(w) {}

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen);
        const QRectF s = style::snapped(p, QRectF(rect()).adjusted(0, 0, 0, 2 * kCardRadius));   // the round bottom falls outside
        const double px = 1 / p.deviceTransform().m11();
        p.setBrush(style::colour(style::ui().wall));
        p.drawRoundedRect(s, kCardRadius, kCardRadius);
        p.setBrush(style::colour(theme::surround_colour(w_.surround())));
        p.drawRoundedRect(s.adjusted(px, px, -px, -px), kCardRadius - px, kCardRadius - px);
        if (!head_) return;   // the grid's header row keeps the panel's colour: its controls are the theme's
        p.setClipRect(QRectF(0, 0, width(), head_->geometry().bottom() + 1));
        p.setBrush(style::colour(style::ui().panel));
        p.drawRoundedRect(s.adjusted(px, px, -px, -px), kCardRadius - px, kCardRadius - px);
    }

public:
    const QWidget* head_ = nullptr;   // the grid's; Compare has none

private:
    const MainWindow& w_;
};
}  // namespace

MainWindow::MainWindow(bool activate) {
    setAttribute(Qt::WA_ShowWithoutActivating, !activate);   // before canvas_->winId() creates the native windows
    // P8-R4, 12.1: under the menu bar the backdrop holds the top bar's card over left | middle | right cards, kCardGap
    // apart and from the window's edges.
    backdrop_ = new Backdrop(this);
    Backdrop* backdrop = backdrop_;
    auto* column = new QVBoxLayout(backdrop);
    column->setContentsMargins(kCardGap, kCardGap, kCardGap, kCardGap);
    column->setSpacing(kCardGap);
    top_ = new TopBar(backdrop);   // its parts: make_top_bar
    column->addWidget(top_);
    auto* row = new QHBoxLayout;
    row->setSpacing(kCardGap);
    column->addLayout(row, 1);
    // P9-R14: the film strip card under them, across the window: its head line, then its cells kCardClear inside its
    // sides (off the corner arcs, F23) and kCardInset above its bottom. Its thumbnails from memory until a catalog
    // opens (P9-R26).
    strip_card_ = new StripCard(backdrop);
    strip_card_->setFixedHeight(kStripHeight);
    thumbs_ = make_thumbs({});
    index_ = make_index({});   // plan 14c task 5: in memory until a catalog is open
    filmstrip_ = new ThumbStrip(*thumbs_, false, strip_card_);
    auto* strip_column = new QVBoxLayout(strip_card_);
    strip_column->setContentsMargins(kCardClear, kCardInset + kInfoHeight, kCardClear, kCardInset);
    strip_column->addWidget(filmstrip_);
    column->addWidget(strip_card_);
    busy_line_ = new BusyLine(backdrop);   // P14b-R16: shown only while the worker runs and the strip is hidden
    column->addWidget(busy_line_);
    busy_timer_.setInterval(100);          // P14b-R16: the bar reads the worker's progress
    connect(&busy_timer_, &QTimer::timeout, this, [this] { guarded(*this, [this] { show_busy(); }); });
    input_clock_.start();   // plan 28 (R19, C14): the app-wide event filter restarts it at every mouse, key or wheel input
    index_ahead_timer_.setInterval(1000);
    connect(&index_ahead_timer_, &QTimer::timeout, this, [this] { guarded(*this, [this] { index_ahead_tick(); }); });
    if (activate) index_ahead_timer_.start();   // the real app only: selftests call index_ahead_tick themselves (a batch of its own would disturb their counts and gaps)
    index_ahead_watch_.setInterval(100);   // runs only while a batch is in flight: a thing that must come first ends it within 100 ms
    connect(&index_ahead_watch_, &QTimer::timeout, this, [this] { guarded(*this, [this] { index_ahead_tick(); }); });
    left_ = new Card(backdrop);
    left_->setFixedWidth(kLeftPanelWidth);
    // The middle card: the canvas to its edges (the canvas pass draws the card's top corners and edges over it,
    // send_canvas_card), the info line under it with no background of its own.
    middle_ = new Card(backdrop);
    QVBoxLayout* middle = card_column(middle_, 0, 0);
    canvas_ = new CanvasWidget(middle_);
    info_ = new InfoLine(middle_);
    middle_->installEventFilter(this);   // its place: the ground beyond the canvas's top arcs (send_canvas_card)
    // P9-R15: in Grid the canvas hides and the grid shows in its place, its cells kCardClear inside the card's sides
    // and top (off the corner arcs, as the strip's), over the info line
    auto* ground = new ViewGround(middle_, *this);
    grid_box_ = ground;
    grid_ = new ThumbStrip(*thumbs_, true, grid_box_);
    grid_head_ = new GridHeader(grid_box_);   // plan 14c task 6: the card above the cells
    ground->head_ = grid_head_;
    auto* grid_column = new QVBoxLayout(grid_box_);
    grid_column->setContentsMargins(kCardClear, kCardClear, kCardClear, 0);
    grid_column->setSpacing(0);
    grid_column->addWidget(grid_head_);
    grid_column->addWidget(grid_);
    // plan 15b task 3: Compare, the same place and margins as the grid; the three view icons over the info line's left end, under its wall line
    compare_box_ = new ViewGround(middle_, *this);
    compare_ = new CompareView(compare_box_);
    auto* compare_column = new QVBoxLayout(compare_box_);
    compare_column->setContentsMargins(kCardClear, kCardClear, kCardClear, 0);
    compare_column->addWidget(compare_);
    middle->addWidget(canvas_, 1);
    middle->addWidget(grid_box_, 1);
    middle->addWidget(compare_box_, 1);
    middle->addWidget(info_);
    view_icons_ = new ViewIcons(info_);
    view_icons_->move(kInfoPad, 1 + (kInfoHeight - 1 - ViewIcons::kButtonH) / 2);
    view_icons_->on_pick = [this](int k) {
        guarded(*this, [&] { set_mode(k == ViewIcons::Grid ? Mode::Grid : k == ViewIcons::Loupe ? Mode::Loupe : Mode::Compare, develop_); });
    };
    wipe_icons_ = new WipeIcons(info_);
    wipe_icons_->move(view_icons_->geometry().right() + 1 + kWipeGap, view_icons_->y());
    wipe_icons_->hide();
    wipe_icons_->on_pick = [this](int k) {
        guarded(*this, [&] { set_wipe(wipe_ && wipe_->kind == WipeKind(k) ? std::nullopt : std::optional(WipeKind(k))); });   // the lit one: off
    };
    wipe_timer_.setSingleShot(true);
    connect(&wipe_timer_, &QTimer::timeout, this, [this] { guarded(*this, [this] { sync_wipe(); }); });
    compare_timer_.setSingleShot(true);
    connect(&compare_timer_, &QTimer::timeout, this, [this] { guarded(*this, [this] { refresh_compare(); }); });
    compare_->on_resize = [this] { schedule_compare(150); };
    compare_->on_open = [this](int side) {   // the right side's: the current photo in the loupe
        if (side == 1) guarded(*this, [&] { set_mode(Mode::Loupe, develop_); });
    };
    compare_->accepts_drop = [](int side, const QMimeData* m) { return (side == 0 && m->hasFormat(kPhotosMime)) || !dropped_paths(m).empty(); };
    compare_->on_drop = [this](int side, const QMimeData* m) {
        guarded(*this, [&] {
            const std::vector<std::filesystem::path> files = dropped_paths(m);
            if (!files.empty()) return side == 0 ? drop_reference(files) : open_drop(files);   // the right side as the rest of the window
            const QStringList lines = QString::fromUtf8(m->data(kPhotosMime)).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
            if (lines.empty()) return;
            const std::filesystem::path want = (lines.contains(drag_pressed_) ? drag_pressed_ : lines.front()).toStdWString();
            for (const PhotoRef& r : source_.photos)
                if (wide(member_path(r)) == wide(want)) return set_reference(r);
        });
    };
    right_ = new Card(backdrop);
    right_->setFixedWidth(kRightPanelWidth);
    scope_card_ = new ScopeCard(right_);   // P8-R15: fixed at the top, the panel scrolls under it
    panel_ = new Panel(right_);
    panel_->set_settings(settings_);   // pre-flight F30: so does a panel change made before any photo
    // The card paints the panel colour: the scroll area's viewport (Base) and content (Window) fill nothing.
    panel_->viewport()->setAutoFillBackground(false);
    panel_->widget()->setAutoFillBackground(false);
    // The scope card kScopeMarginY under the card's border, as SpektraLab's (Task 8 fix round 1: its own margins keep
    // its fill off the arcs); the scroll bar starts under it, so kCardClear is needed at the bottom only.
    QVBoxLayout* right_column = card_column(right_, kCardInset, kCardClear);
    right_column->setContentsMargins(kCardInset, kCardInset, kCardInset, kCardClear);
    right_column->addWidget(scope_card_);
    right_column->addWidget(panel_, 1);
    right_column->addSpacing(kCardInset);   // Task 4 (P-N9): the Reset under the panel, not scrolled
    reset_action_ = new QAction(this);
    reset_action_->setEnabled(false);
    connect(reset_action_, &QAction::triggered, this, [this] { guarded(*this, [this] { panel_->reset_photo(); }); });
    right_column->addWidget(new WideButton(reset_action_, right_));
    info_panel_ = new InfoPanel(backdrop);   // plan 14c task 7: Library's right card, where right_ is in Develop
    info_panel_->setFixedWidth(kRightPanelWidth);
    info_panel_->setFixedHeight(int(std::ceil(info_panel_->content_height())));
    // plan 25 task 4 (P25-R7): under the Info card the Keywords, Keyword List and Metadata sections in a scroll area, in a card of their own (both cards
    // are the backdrop's children: its shadow follows them)
    meta_card_ = new Card(backdrop);
    meta_card_->setFixedWidth(kRightPanelWidth);
    meta_scroll_ = new QScrollArea(meta_card_);
    meta_scroll_->setFrameShape(QFrame::NoFrame);
    meta_scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    overlay_scroll_bar(meta_scroll_);
    meta_scroll_->setWidgetResizable(true);
    meta_panel_ = new MetadataPanel(meta_scroll_);
    meta_scroll_->setWidget(meta_panel_);
    meta_scroll_->viewport()->setAutoFillBackground(false);   // the card paints the panel colour
    meta_panel_->setAutoFillBackground(false);
    card_column(meta_card_, kCardInset, kCardClear)->addWidget(meta_scroll_);
    library_right_ = new QVBoxLayout;
    library_right_->setContentsMargins(0, 0, 0, 0);
    library_right_->setSpacing(kCardGap);
    library_right_->addWidget(info_panel_);
    library_right_->addWidget(meta_card_, 1);
    row->addWidget(left_);
    row->addWidget(middle_, 1);
    row->addWidget(right_);
    row->addLayout(library_right_);
    // P8-R30: the right card's left edge, dragged from its width at the press, within the window as it is now (F46).
    right_grip_ = new EdgeGrip(Qt::SizeHorCursor, backdrop);
    right_->installEventFilter(this);   // its place and visibility: the grip's
    right_grip_->on_drag = [this](QPointF d) {
        if (!right_from_) right_from_ = right_width();
        set_right_width(right_width_in(*right_from_ - int(std::lround(d.x())), width()));
    };
    right_grip_->on_end = [this] { right_from_.reset(); };
    setCentralWidget(backdrop);
    setMinimumSize(kMinWidth, kMinHeight);
    setAcceptDrops(true);

    canvas_->on_redraw = [this] { guarded(*this, [this] { post_view(); }); };
    canvas_->on_drop = [this](const std::vector<std::filesystem::path>& p) { guarded(*this, [&] { open_drop(p); }); };
    // P8-R9 (Lightroom): fitted, a click on the image is click_zoom() (P8-R28: the last level chosen) with the pressed
    // image point under the mouse (P8-R20), and so in Fill; zoomed, a click is Fit (or Fill) again and a drag pans; a drag on the fitted view
    // does nothing. None of it is an undo step.
    canvas_->on_click = [this](QPointF p) {
        guarded(*this, [&] {
            if (img_w_ <= 0 || shown_ != generation_ || frame_mode()) return;   // not on the old picture with the new size
            if (view_.one_to_one && !view_.fill) return base_fill_ ? fill() : fit();
            const QSize s = canvas_->device_size();
            const auto at = image_at(view_, p.x(), p.y(), sw(), sh(), s.width(), s.height(), fit_inset());
            if (!at) return;   // the letterbox or the inset's band
            base_fill_ = view_.one_to_one;   // Fill: the next click comes back to it
            view_.zoom = click_zoom_, view_.fill = false;
            view_ = anchor_on(view_, at->x, at->y, p.x(), p.y(), sw(), sh(), s.width(), s.height());
            post_view();
        });
    };
    canvas_->on_pan = [this](double dx, double dy) {
        guarded(*this, [&] {
            const QSize s = canvas_->device_size();
            if (wipe_showing() && img_w_ > 0) {
                wipe_->pos = wipe_drag(*wipe_, dx, dy, wipe_area(view_, sw(), sh(), wipe_film_ ? sw() : wipe_picture_->w, wipe_film_ ? sh() : wipe_picture_->h,
                                                                       s.width(), s.height(), fit_inset()));
                return post_view();
            }
            if (!view_.one_to_one || img_w_ <= 0) return;
            view_ = pan_view(view_, dx, dy, sw(), sh(), s.width(), s.height());
            post_view();
        });
    };
    canvas_->on_hover = [this] {
        guarded(*this, [this] {
            refresh_cursor();
            if (mask_on_ && cursor_posted_ != brush_cursor_on()) post_view();   // plan 24 task 11: the brush cursor came or went (the mouse left)
            if (wipe_ && wipe_posted_ != wipe_showing()) post_view();           // an eyedropper came or went: it reads the open photo alone
        });
    };
    // the canvas's frame-mode gestures (plan 15c task 5): crop mode's box, or plan 21 task 5's Guided tool (the two are never on together)
    // plan 24 task 10: so is Masking mode's gradient handles (the three are never on together)
    canvas_->on_crop_down = [this](QPointF p) { guarded(*this, [&] { mask_on_ ? mask_press(p) : guide_on_ ? guide_press(p) : crop_press(p); }); };
    canvas_->on_crop_move = [this](QPointF p) { guarded(*this, [&] { mask_on_ ? mask_move(p) : guide_on_ ? guide_move(p) : crop_move(p); }); };
    canvas_->on_crop_up = [this](QPointF p) { guarded(*this, [&] { mask_on_ ? mask_release(p) : guide_on_ ? guide_release(p) : crop_release(p); }); };
    canvas_->on_crop_lost = [this] {
        guarded(*this, [&] {
            if (mask_drag_ || mask_pan_) mask_release(mask_drag_ ? mask_drag_->last : *mask_pan_);
            if (crop_drag_) crop_release(crop_drag_->last);
            if (guide_drag_) guide_release(guide_drag_->last);
        });
    };
    // P8-R19 (Lightroom): a right click off the photo offers the surround; on it (spec 6.89 3), the open photo's cell menu
    canvas_->on_context = [this](QPointF p, QPoint global) {
        guarded(*this, [&] {
            if (img_w_ > 0 && shown_ != generation_) return;   // not on the old picture with the new size (as a click)
            const QSize s = canvas_->device_size();
            if (image_at(view_, p.x(), p.y(), sw(), sh(), s.width(), s.height(), fit_inset())) {
                if (current_ < source_.photos.size() && popup_menu) popup_menu(*cell_menu(current_, true), global);
                return;
            }
            popup_surround_menu(canvas_, global);
        });
    };
    grid_->on_ground = [this](QPoint global) { guarded(*this, [&] { popup_surround_menu(grid_, global); }); };
    compare_->on_ground = [this](QPoint global) { guarded(*this, [&] { popup_surround_menu(compare_, global); }); };
    // P9-R7: the pressed cell's photo, as step; P14-R8 (Lightroom): Ctrl toggles the cell in the selection, Shift selects from
    // the anchor to it (the open photo stays), a plain press opens it and selects it alone
    filmstrip_->on_activate = [this](size_t i, Qt::KeyboardModifiers m) {
        guarded(*this, [&] {
            if (m & Qt::ControlModifier) return edit_selection([i](Selection& s) { s.toggle(i); });
            if (m & Qt::ShiftModifier) return edit_selection([i](Selection& s) { s.range_to(i); });
            if (i != current_) show_index(i);
            edit_selection([i](Selection& s) { s.click(i); });
        });
    };
    filmstrip_->on_wish = [this] { guarded(*this, [this] { want_thumbs(); }); };
    filmstrip_->on_notice = [this] { guarded(*this, [this] { set_filter(PhotoFilter{}); }); };   // P14b-R11: the Clear button
    grid_->on_notice = filmstrip_->on_notice;
    const auto cell_context = [this](size_t i, QPoint global, bool viewer) {   // spec 6.70 3
        guarded(*this, [&] {
            if (i != current_) show_index(i);
            if (!filmstrip_->selection().contains(i)) edit_selection([i](Selection& s) { s.click(i); });   // the targets are the clicked photo, not another pick (Remove from Catalog)
            if (popup_menu) popup_menu(*cell_menu(i, viewer), global);
        });
    };
    filmstrip_->on_context = [cell_context](size_t i, QPoint global) { cell_context(i, global, false); };
    grid_->on_context = [cell_context](size_t i, QPoint global) { cell_context(i, global, true); };
    grid_->on_activate = filmstrip_->on_activate;   // P9-R15: a press picks the photo, as the strip's
    grid_->on_open = [this](size_t i) {             // a double click shows it in the loupe
        guarded(*this, [&] {
            if (i != current_) show_index(i);
            set_mode(Mode::Loupe, develop_);
        });
    };
    grid_->on_wish = filmstrip_->on_wish;
    // plan 14c task 6 (P14c-R13): the header's clicks take the menus' ways (set_filter, set_filter_lock, set_sort); while an op or the index
    // runs they are refused as the menus' sort is (reject_while_busy), and the card draws what is still true
    // plan 14c task 7: a click on the Info section's stars, flags and labels is the key's own path (targets, apply_meta, one library step;
    // refused while the worker or the index runs, and without a catalog)
    info_panel_->on_meta = [this](MetaChange c) { guarded(*this, [&] { set_meta(c); }); };
    // plan 25 task 4: the Keywords and Metadata panel's edits, each ONE library step (metadata_change); a failed write is on the info line (guarded)
    meta_panel_->on_keywords = [this](KeywordDiff d) {
        guarded(*this, [&] {
            metadata_change(metadata_group_x_keywords(), QString(), [&](PhotoMetadata& m) { m.keywords = add_keywords(remove_keywords(m.keywords, d.remove), d.add); });
        });
    };
    meta_panel_->on_field = [this](MetaField f, std::wstring text) {
        guarded(*this, [&] {
            metadata_change(metadata_group_x(f), qtr(Str(int(Str::MetaTitle) + int(f))), [&](PhotoMetadata& m) { m.fields[size_t(f)] = text; });
        });
    };
    meta_panel_->on_list = [this](std::wstring keyword, bool add) {
        guarded(*this, [&] {
            metadata_change(metadata_group_x_keywords(), QString(), [&](PhotoMetadata& m) {
                m.keywords = add ? add_keywords(m.keywords, {keyword}) : remove_keywords(m.keywords, {keyword});
            });
        });
    };
    meta_panel_->on_leave = [this] {   // Esc in a box: the keys are the window's again
        if (QWidget* f = focusWidget()) f->clearFocus();
    };
    grid_head_->on_filter = [this](PhotoFilter f) {
        guarded(*this, [&] {
            if (reject_while_busy()) return show_grid_header();
            set_filter(std::move(f));
        });
    };
    grid_head_->on_lock = [this](bool on) {
        guarded(*this, [&] {
            if (reject_while_busy()) return show_grid_header();
            set_filter_lock(on);
        });
    };
    // plan 26 task 4 (P26-R1): the search box's committed text is the filter's text (refused while busy as the bar's clicks are); Esc gives the keys back to the window
    grid_head_->on_search = [this](std::wstring text) {
        guarded(*this, [&] {
            if (reject_while_busy()) return show_grid_header();
            PhotoFilter f = filter_;
            f.text = filter_text(text);
            set_filter(std::move(f));
        });
    };
    grid_head_->on_search_leave = [this] {
        if (QWidget* f = focusWidget()) f->clearFocus();
    };
    // plan 26 task 4 (P26-R5): the Keyword List's arrow; a filter is no edit, so it works while the boxes are read only
    meta_panel_->on_filter_keyword = [this](std::wstring keyword, bool ctrl) { guarded(*this, [&] { filter_keyword(keyword, ctrl); }); };
    grid_head_->on_sort = [this](SortSpec s) { guarded(*this, [&] { set_sort(s), show_grid_header(); }); };
    grid_head_->on_cell = [this](int px) {
        guarded(*this, [&] {
            grid_->set_cell(px);
            grid_cell_ = grid_->cell();
        });
    };
    grid_head_->on_masonry = [this](bool on) {
        guarded(*this, [&] {
            set_grid_masonry(on);
            save_config();
        });
    };
    grid_->on_aspect = [this](const PhotoRef& p) {   // the index's entry, when the header has been read (its size is the upright one)
        const std::optional<IndexEntry> e = index_ ? index_->get(p) : std::nullopt;
        if (!e || e->width <= 0 || e->height <= 0) return 0.f;
        return float(e->width) / float(e->height);
    };
    grid_head_->on_cell_done = [this](int px) {
        guarded(*this, [&] {
            grid_->set_cell(px);
            grid_cell_ = grid_->cell();
            want_thumbs();   // the cells in view changed with their size: the wish once, at the last value
            if (grid_cell_ == saved_grid_cell_) return;
            saved_grid_cell_ = grid_cell_;
            save_config();
        });
    };
    if (activate) {   // pre-flight F28: not in self-tests
        popup_menu = [](QMenu& m, QPoint global) { m.popup(global); };
        show_box = [](QMessageBox& b) { b.exec(); };
        show_copy_dialog = [](CopyDialog& d) { return d.exec() == QDialog::Accepted; };
        ask_preset_name = [this](const std::wstring& current) -> std::optional<std::wstring> {
            QInputDialog d(this);
            d.setWindowTitle(qtr(Str::StepRenamePreset));
            d.setLabelText(qtr(Str::PresetNameHint));
            d.setTextValue(QString::fromStdWString(current));
            d.setOkButtonText(qtr(Str::PresetSaveButton));
            d.setCancelButtonText(qtr(Str::Cancel));
            if (auto* field = d.findChild<QLineEdit*>()) field->setMaxLength(int(PresetStore::kMaxName));
            if (d.exec() != QDialog::Accepted) return std::nullopt;
            return d.textValue().trimmed().toStdWString();
        };
        ask_preset_note = [this](const std::wstring& name, const std::wstring& current) -> std::optional<std::wstring> {
            QInputDialog d(this);
            d.setWindowTitle(qtr(Str::StepNotePreset));
            d.setOption(QInputDialog::UsePlainTextEditForTextInput);
            d.setLabelText(QString::fromStdWString(name));
            d.setTextValue(QString::fromStdWString(current));
            d.setOkButtonText(qtr(Str::PresetSaveButton));
            d.setCancelButtonText(qtr(Str::Cancel));
            connect(&d, &QInputDialog::textValueChanged, &d, [&d](const QString& t) {   // cut while it is seen, never silently at Save
                if (t.size() > qsizetype(PresetStore::kMaxNote)) d.setTextValue(t.left(qsizetype(PresetStore::kMaxNote)));
            });
            if (d.exec() != QDialog::Accepted) return std::nullopt;
            return d.textValue().toStdWString();
        };
        confirm_delete_preset = [this](const std::wstring& name) {   // the first button and Esc are Cancel
            QMessageBox box(QMessageBox::Warning, qtr(Str::StepDeletePreset), qtr(Str::PresetDeleteQuestion).arg(QString::fromStdWString(name)),
                            QMessageBox::NoButton, this);
            box.setTextFormat(Qt::PlainText);   // a name is never markup: Qt would load the picture an <img> in it names
            QPushButton* del = box.addButton(qtr(Str::PresetDelete), QMessageBox::DestructiveRole);
            QPushButton* cancel = box.addButton(qtr(Str::Cancel), QMessageBox::RejectRole);
            box.setDefaultButton(cancel);
            box.setEscapeButton(cancel);
            box.exec();
            return box.clickedButton() == del;
        };
        confirm_ai_control = [this] {   // Esc is Cancel
            QMessageBox box(QMessageBox::Warning, qtr(Str::ActAiControl), qtr(Str::AiControlWarning), QMessageBox::NoButton, this);
            QAbstractButton* const yes = box.addButton(qtr(Str::AiControlAllow), QMessageBox::AcceptRole);
            QPushButton* const no = box.addButton(qtr(Str::Cancel), QMessageBox::RejectRole);
            box.setDefaultButton(no);
            box.setEscapeButton(no);
            box.exec();
            return box.clickedButton() == yes;
        };
        ask_new_collection = [this](bool can_include) -> std::optional<NewCollectionAnswer> {
            QDialog d(this);
            d.setWindowTitle(qtr(Str::StepNewCollection));
            auto* box = new QVBoxLayout(&d);
            auto* field = new QLineEdit(&d);
            field->setPlaceholderText(qtr(Str::PresetNameHint));
            field->setMaxLength(int(CollectionStore::kMaxName));
            box->addWidget(field);
            auto* include = new QCheckBox(qtr(Str::CollectionIncludeSelected), &d);
            include->setChecked(can_include);
            include->setEnabled(can_include);
            box->addWidget(include);
            auto* buttons = new QDialogButtonBox(&d);
            buttons->addButton(qtr(Str::CollectionCreateButton), QDialogButtonBox::AcceptRole);
            buttons->addButton(qtr(Str::Cancel), QDialogButtonBox::RejectRole);
            connect(buttons, &QDialogButtonBox::accepted, &d, &QDialog::accept);
            connect(buttons, &QDialogButtonBox::rejected, &d, &QDialog::reject);
            box->addWidget(buttons);
            if (d.exec() != QDialog::Accepted) return std::nullopt;
            return NewCollectionAnswer{field->text().trimmed().toStdWString(), include->isChecked()};
        };
        ask_collection_name = [this](const std::wstring& current) -> std::optional<std::wstring> {
            QInputDialog d(this);
            d.setWindowTitle(qtr(Str::StepRenameCollection));
            d.setLabelText(qtr(Str::PresetNameHint));
            d.setTextValue(QString::fromStdWString(current));
            d.setOkButtonText(qtr(Str::PresetSaveButton));
            d.setCancelButtonText(qtr(Str::Cancel));
            if (auto* field = d.findChild<QLineEdit*>()) field->setMaxLength(int(CollectionStore::kMaxName));
            if (d.exec() != QDialog::Accepted) return std::nullopt;
            return d.textValue().trimmed().toStdWString();
        };
        confirm_delete_collection = [this](const std::wstring& name) {   // the first button and Esc are Cancel
            QMessageBox box(QMessageBox::Warning, qtr(Str::StepDeleteCollection),
                            qtr(Str::CollectionDeleteQuestion).arg(QString::fromStdWString(name)), QMessageBox::NoButton, this);
            box.setTextFormat(Qt::PlainText);
            QPushButton* del = box.addButton(qtr(Str::PresetDelete), QMessageBox::DestructiveRole);
            QPushButton* cancel = box.addButton(qtr(Str::Cancel), QMessageBox::RejectRole);
            box.setDefaultButton(cancel);
            box.setEscapeButton(cancel);
            box.exec();
            return box.clickedButton() == del;
        };
        ask_smart_collection = [this](const std::wstring& title, const std::wstring& name, const SmartRules& rules) -> std::optional<SmartAnswer> {   // plan 26 (P26-R11)
            std::vector<FilmName> films;
            for (const ProfileChoice& f : panel_->profiles().films) films.push_back({f.stock, widen(f.name)});
            SmartCollectionDialog d(this, std::move(films));
            d.set(title, name, rules);
            if (d.exec() != QDialog::Accepted) return std::nullopt;
            return d.answer();
        };
    }
    panel_->on_change = [this](const RenderSettings& s, const Change& c) {
        guarded(*this, [&] { settings_changed(s, c); });
    };
    panel_->on_error = [this](const std::wstring& text) { set_status(text); };
    // P12-R7 (Point Color's eyedropper): the block's chip starts the canvas's pick mode (a photo on screen only), a click on the
    // canvas reads the pixel shown there, Esc or the pick ends the mode and the chip goes off.
    panel_->on_pick_mode = [this](bool on) {
        guarded(*this, [&] {
            if (on) {   // plan 16 task 6 (P16-R11): one pick at a time
                if (mode_ != Mode::Develop) set_mode(Mode::Develop);   // Grid or Compare in Develop: the photo itself is clicked
                set_wb_pick(false);
                if (mask_on_) set_mask_mode(false);   // plan 24
                pick_for_ = PickFor::PointColor;
            }
            const bool ready = img_w_ > 0 && shown_ == generation_;
            canvas_->set_picking(on && ready);
            if (on && !ready) panel_->point_color()->set_picking(false);
            refresh_cursor();
        });
    };
    canvas_->on_pick_end = [this] {
        guarded(*this, [&] {
            if (pick_for_ == PickFor::WhiteBalance) {
                action(Act::WbSelector)->setChecked(false);
                panel_->set_wb_picking(false);
            } else {
                panel_->point_color()->set_picking(false);
            }
            refresh_cursor();
        });
    };
    canvas_->on_pick = [this](int x, int y) {
        guarded(*this, [&] {
            if (pick_for_ == PickFor::WhiteBalance) pick_wb(x, y);
            else pick_color(x, y);
        });
    };
    panel_->on_wb_pick_mode = [this](bool on) { guarded(*this, [&] { set_wb_pick(on); }); };
    card_cache_ = std::make_unique<CardCache>(256);
    card_timer_.setSingleShot(true);   // P11-R12
    connect(&card_timer_, &QTimer::timeout, this, [this] { guarded(*this, [this] { pump_cards(); }); });
    film_settle_.setSingleShot(true);   // plan 14b P14b-R5: the open photo's film thumbnail 300 ms after its last change
    film_settle_.setInterval(300);
    connect(&film_settle_, &QTimer::timeout, this, [this] { guarded(*this, [this] { settle_film(); }); });
    snap_settle_.setSingleShot(true);   // plan 22 (R95-2): the settled Full render saved 600 ms after its frame
    snap_settle_.setInterval(600);
    connect(&snap_settle_, &QTimer::timeout, this, [this] { guarded(*this, [this] { settle_snap(); }); });
    filter_timer_.setSingleShot(true);   // plan 14b task 7 (P14b-R12): the filtered list built again at most 5 times a second
    filter_timer_.setInterval(200);
    connect(&filter_timer_, &QTimer::timeout, this, [this] { guarded(*this, [this] { rebuild_filtered(); }); });
    last_photo_timer_.setSingleShot(true);   // plan 16b task 4d: the last shown photo written 1 s after the last change
    last_photo_timer_.setInterval(1000);
    connect(&last_photo_timer_, &QTimer::timeout, this, [this] { guarded(*this, [this] { save_config(); }); });
    film_gate_timer_.setInterval(100);   // P14b-R5(d): a held slider shuts the gate, its let-go opens it
    connect(&film_gate_timer_, &QTimer::timeout, this, [this] { guarded(*this, [this] { sync_film_gate(); }); });
    panel_->on_cards_view = [this] { guarded(*this, [this] { schedule_cards(); }); };
    if (CurveEditor* scene = panel_->curve_editor("scene_curve")) {   // P11-R6: the distribution behind its plot
        scene->on_bare = [this] { guarded(*this, [this] { update_scene_backdrop(); }); };
    }
    // Fix round 1 (S1, one rule): a scope, waveform mode or scale chosen is saved at once, as a theme, language or
    // surround; a fold press writes the same choices again (the fold itself is not kept).
    scope_card_->on_change = [this] {
        guarded(*this, [this] {
            send_scope();
            save_config();
        });
    };
    // P11-R17: the zoom text is taken off kZoomShown after the last time it was shown
    zoom_timer_ = new QTimer(this);
    zoom_timer_->setSingleShot(true);
    connect(zoom_timer_, &QTimer::timeout, this, [this] {
        guarded(*this, [this] {
            zoom_text_.clear();
            if (!render_) return;
            render_->set_overlay(OverlaySlot::Zoom, {});
            post_view();
        });
    });
    scope_card_->on_clip = [this] {   // P11-R15: a press on a clipping triangle is J
        guarded(*this, [this] { marks_changed([](ViewMarks& m) { m.clipping = !m.clipping; }); });
    };
    canvas_->installEventFilter(this);   // its pixel ratio: the card's corner radius in device px
    canvas_->winId();   // the native canvas, and the top-level window it lives in, exist from here on

    // P7-R3: the LUT follows the monitor under the window; the GPU thread re-reads it and rebuilds only on a change.
    // P8-R30 fix round 1 (M4): so does the right card's width, held to the work area (watch_screen too).
    connect(windowHandle(), &QWindow::screenChanged, this, [this](QScreen* s) {
        watch_screen(s);
        monitor_changed();
        set_right_width(right_width());
    });
    watch_screen(windowHandle()->screen());
    connect(qApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState s) {
        if (s == Qt::ApplicationActive) monitor_changed();   // a profile changed in another app (no WM_SETTINGCHANGE)
        else guarded(*this, [this] {
            if (!film_wipe()) before_film(false);   // P7-R4: the `\` let-go goes to another app
            end_preset_preview();
        });
    });

    make_menus();
    make_top_bar();
    make_left_panel();
    retranslate();
    qApp->installEventFilter(this);   // P7-R4: `\` / ₩ held (eventFilter); Qt removes it when this window goes
    set_mode(Mode::Develop);   // P7-R8; also checks the mode and panel actions
    if (panel_->profile_error().empty()) set_status(Str::StatusReady);
    else set_status(panel_->profile_error());
}

// What deletes the chosen thing. A Mac's keyboard has its delete key where Backspace is, and a small one has no other.
static QList<QKeySequence> delete_keys() {
    QList<QKeySequence> k{QKeySequence(Qt::Key_Delete)};
    if (kMac) k.append(QKeySequence(Qt::Key_Backspace));
    return k;
}

// P7-R9 menus; P7-R4: every key is a shortcut of its action (Qt::WindowShortcut: also while the canvas has the focus).
void MainWindow::make_menus() {
    for (QAction*& a : actions_) {
        a = new QAction(this);
        a->setMenuRole(QAction::NoRole);   // on a Mac Qt would move some to the application's own menu by the look of their English text
    }
    action(Act::Exit)->setMenuRole(QAction::QuitRole);
    action(Act::About)->setMenuRole(QAction::AboutRole);
    const auto keys = [this](Act a, const QList<QKeySequence>& k) { action(a)->setShortcuts(k); };
    keys(Act::OpenPhoto, {QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_O)});
    keys(Act::Export, {QKeySequence(Qt::CTRL | Qt::Key_E)});
    keys(Act::Exit, {kMac ? QKeySequence(Qt::CTRL | Qt::Key_Q) : QKeySequence(Qt::ALT | Qt::Key_F4)});   // Qt::CTRL is Command on a Mac
    keys(Act::Undo, {QKeySequence(Qt::CTRL | Qt::Key_Z)});
    keys(Act::Redo, {QKeySequence(Qt::CTRL | Qt::Key_Y), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Z)});
    keys(Act::Loupe, {QKeySequence(Qt::Key_E)});
    keys(Act::Develop, {QKeySequence(Qt::Key_D)});
    keys(Act::Fit, {QKeySequence(Qt::CTRL | Qt::Key_0)});
    keys(Act::ActualSize, {QKeySequence(Qt::CTRL | Qt::Key_1)});
    keys(Act::LeftPanel, {QKeySequence(Qt::Key_F7)});
    keys(Act::RightPanel, {QKeySequence(Qt::Key_F8)});
    keys(Act::SidePanels, {QKeySequence(Qt::Key_Tab)});
    keys(Act::InfoOverlay, {QKeySequence(Qt::Key_I)});
    keys(Act::OpenFolder, {QKeySequence(Qt::CTRL | Qt::Key_O)});
    keys(Act::PrevPhoto, {QKeySequence(Qt::Key_Left)});
    keys(Act::NextPhoto, {QKeySequence(Qt::Key_Right)});
    keys(Act::Filmstrip, {QKeySequence(Qt::Key_F6)});
    keys(Act::AllPanels, {QKeySequence(Qt::SHIFT | Qt::Key_Tab)});   // Qt matches a Backtab press to it
    keys(Act::Grid, {QKeySequence(Qt::Key_G)});
    keys(Act::Compare, {QKeySequence(Qt::Key_C)});   // plan 15b task 3: bare C (Ctrl+C is Copy Settings...)
    keys(Act::RowUp, {QKeySequence(Qt::Key_Up)});
    keys(Act::RowDown, {QKeySequence(Qt::Key_Down)});
    keys(Act::OverlayNext, {QKeySequence(Qt::Key_O)});   // P11-R18 (Lightroom's O, Shift+O); J, Y: Lightroom's too
    keys(Act::OverlayTurn, {QKeySequence(Qt::SHIFT | Qt::Key_O)});
    keys(Act::Clipping, {QKeySequence(Qt::Key_J)});
    keys(Act::BeforeAfter, {QKeySequence(Qt::Key_Y)});
    keys(Act::ImageWipe, {QKeySequence(Qt::CTRL | Qt::Key_W)});   // DaVinci Resolve's
    keys(Act::CropTool, {QKeySequence(Qt::Key_R)});   // plan 15c (P15c-R8): Lightroom's R, Ctrl+[ and Ctrl+], Ctrl+Alt+R
    keys(Act::RotateLeft, {QKeySequence(Qt::CTRL | Qt::Key_BracketLeft)});
    keys(Act::RotateRight, {QKeySequence(Qt::CTRL | Qt::Key_BracketRight)});
    keys(Act::ResetCrop, {QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_R)});
    keys(Act::CreateVirtualCopy, {QKeySequence(Qt::CTRL | Qt::Key_Apostrophe)});   // plan 16 (P16-R12): Lightroom's Ctrl+'
    keys(Act::Keywords, {QKeySequence(Qt::CTRL | Qt::Key_K)});   // plan 25 (P25-R9); show_copy_actions turns it off in Develop
    keys(Act::Find, {QKeySequence(Qt::CTRL | Qt::Key_F)});   // plan 26 (P26-R1): in every mode (it goes to Grid); Ctrl+Backspace (RemoveRejected) is set by show_copy_actions, in the Library modes only
    // Delete is Remove from Catalog's (owner 2026-12-14); show_copy_actions sets it, in the Library modes only
    keys(Act::Masking, {QKeySequence(Qt::SHIFT | Qt::Key_W)});   // plan 24 (P24-R11): free; W is the white balance selector
    keys(Act::WbSelector, {QKeySequence(Qt::Key_W)});   // plan 16 (P16-R12): Lightroom's W
    keys(Act::Negative, {QKeySequence(Qt::Key_N)});   // plan 16b (P16b-R12): free in 12.4 (Lightroom's N, Survey, is not in OTARU)
    keys(Act::CopySettingsDialog, {QKeySequence(Qt::CTRL | Qt::Key_C)});   // P14-R10
    keys(Act::CopySettings, {QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_C)});
    keys(Act::PasteSettings, {QKeySequence(Qt::CTRL | Qt::Key_V)});
    keys(Act::PasteToSelected, {QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_V)});   // the same as Ctrl+V (12.4)
    keys(Act::SelectAll, {QKeySequence(Qt::CTRL | Qt::Key_A)});
    keys(Act::SelectNone, {QKeySequence(Qt::CTRL | Qt::Key_D)});
    keys(Act::SaveCatalog, {QKeySequence(Qt::CTRL | Qt::Key_S)});   // P14-R6, R10
    keys(Act::Import, {QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_I)});
    // P14b-R10 (Lightroom's): 0 - 5 the stars, P X U the flag, 6 - 9 the color label (Purple and None by menu only); bare keys, so
    // they rest while a text box has the focus (eventFilter) and never overlap Ctrl+0 / Ctrl+1
    for (int k = 0; k <= 5; ++k) keys(Act(int(Act::Rating0) + k), {QKeySequence(Qt::Key(int(Qt::Key_0) + k))});
    keys(Act::FlagPick, {QKeySequence(Qt::Key_P)});
    keys(Act::FlagReject, {QKeySequence(Qt::Key_X)});
    keys(Act::FlagNone, {QKeySequence(Qt::Key_U)});
    for (int k = 0; k < 4; ++k) keys(Act(int(Act::LabelRed) + k), {QKeySequence(Qt::Key(int(Qt::Key_6) + k))});
    // in no menu: their keys work only from here
    addActions({action(Act::PrevPhoto), action(Act::NextPhoto), action(Act::RowUp), action(Act::RowDown)});
    // Held down: one export, one overlay step, one zoom (final fix 2, M2: no cycling, no app.json rewrite per repeat)
    for (Act a : {Act::Export, Act::InfoOverlay, Act::Fit, Act::ActualSize, Act::Zoom300, Act::OverlayNext,
                  Act::OverlayTurn, Act::Clipping, Act::BeforeAfter, Act::ImageWipe, Act::CopySettingsDialog, Act::CopySettings,
                  Act::PasteSettings, Act::PasteToSelected, Act::SelectAll, Act::SelectNone,
                  Act::SaveCatalog, Act::CropTool, Act::RotateLeft, Act::RotateRight, Act::FlipHorizontal, Act::FlipVertical, Act::ResetCrop,
                  Act::CreateVirtualCopy, Act::RemoveVirtualCopy, Act::WbSelector, Act::Negative, Act::Masking, Act::RemoveFromCatalog, Act::Keywords, Act::Find, Act::RemoveRejected})   // P14-R10: a held key pastes once
        action(a)->setAutoRepeat(false);
    for (int a = int(Act::Rating0); a <= int(Act::LabelNone); ++a) action(Act(a))->setAutoRepeat(false);   // P14b-R10: so does a held rating
    for (Act a : {Act::Undo, Act::Redo, Act::WithoutFilm, Act::Negative}) action(a)->setEnabled(false);   // see Act; `\` follows show_stocks (film None: off)
    for (Act a : {Act::Grid, Act::Loupe, Act::Compare, Act::Develop, Act::Library, Act::WithoutFilm, Act::LeftPanel, Act::RightPanel,
                  Act::LangEn, Act::LangKo, Act::ThemeDarkGray, Act::ThemeLightGray, Act::CarrySettings, Act::Filmstrip,
                  Act::GamutOklch, Act::GamutCam16, Act::AutoExposure, Act::Clipping, Act::BeforeAfter, Act::ImageWipe, Act::CropTool, Act::WbSelector, Act::Negative, Act::Masking, Act::AiControl, Act::ConfirmRemove})
        action(a)->setCheckable(true);
    action(Act::ConfirmRemove)->setChecked(confirm_remove_);
    action(Act::Filmstrip)->setChecked(true);
    action(Act::CarrySettings)->setChecked(carry_settings_);
    action(Act::AutoExposure)->setChecked(auto_exposure_);
    action(Act::GamutOklch)->setChecked(true);   // gamut_ until a catalog opens (P10-R2)
    for (const std::vector<Act>& acts : {std::vector{Act::Grid, Act::Loupe, Act::Compare, Act::Develop},
                                         std::vector{Act::LangEn, Act::LangKo},
                                         std::vector{Act::ThemeDarkGray, Act::ThemeLightGray},
                                         std::vector{Act::GamutOklch, Act::GamutCam16}}) {
        auto* group = new QActionGroup(this);   // exclusive
        for (const Act a : acts) group->addAction(action(a));
    }
    // Pre-flight F35: main set the theme before this window.
    action(style::current_theme() == ThemeName::LightGray ? Act::ThemeLightGray : Act::ThemeDarkGray)->setChecked(true);

    QMenuBar* bar = menuBar();
    // P9-R25 (spec 7): Pretendard Light kMenuFont in both languages, the bar's own colours and metrics; at its left the
    // app's name (retranslate), a label, not a menu: kMenuLead before it, kMenuNameGap from its text to File's (less
    // the item spacing and pad QMenuBar puts before File's text), as high as the bar so it is centred down it.
    bar->setFont(style::menu_font());
    colour_menu_bar(bar);
    auto* bar_style = new MenuBarStyle;
    bar_style->setParent(bar);   // QWidget::setStyle does not own it
    bar->setStyle(bar_style);
    auto* name = new AppName(bar);
    name->setContentsMargins(kMenuLead, 0, kMenuNameGap - kMenuGap + kMenuItemPad, 0);
    name->setFixedHeight(kMenuBarHeight);
    bar->setCornerWidget(name, Qt::TopLeftCorner);
    QMenu* file = bar->addMenu(QString());   // P9-R20; P9-R26: the catalog's three on top
    catalog_line_ = file->addAction(QString());   // P14-R7: the open catalog's path (update_title), never pressed
    catalog_line_->setEnabled(false);
    catalog_rule_ = file->addSeparator();
    file->addActions({action(Act::NewCatalog), action(Act::OpenCatalog)});
    recent_catalogs_menu_ = file->addMenu(QString());
    file->addActions({action(Act::SaveCatalog), action(Act::SaveCatalogAs)});   // P14-R6
    file->addSeparator();
    file->addActions({action(Act::OpenFolder), action(Act::OpenPhoto), action(Act::Import)});
    recent_menu_ = file->addMenu(QString());
    file->addAction(action(Act::ShowCatalogPhotos));
    file->addSeparator();
    file->addActions({action(Act::Export), action(Act::ExportLut)});
    file->addSeparator();
    file->addAction(action(Act::Exit));
    QMenu* edit = bar->addMenu(QString());
    edit->addActions({action(Act::Undo), action(Act::Redo)});
    edit->addSeparator();
    edit->addActions({action(Act::CopySettingsDialog), action(Act::CopySettings), action(Act::PasteSettings),
                      action(Act::PasteToSelected)});   // 12.3's order
    edit->addSeparator();
    edit->addActions({action(Act::SelectAll), action(Act::SelectNone)});
    QMenu* library_menu = bar->addMenu(QString());   // 12.3: File, Edit, Library, Photo, ...; for now Filter only
    make_filter_menu(library_menu->addMenu(QString()));
    make_sort_menu(library_menu->addMenu(QString()));   // plan 14c task 5: after Filter
    library_menu->addSeparator();   // plan 14c task 3: the collections' entries
    new_collection_action_ = library_menu->addAction(QString());
    connect(new_collection_action_, &QAction::triggered, this, [this] { guarded(*this, [&] { new_collection(); }); });
    new_smart_action_ = library_menu->addAction(QString());   // plan 26 (P26-R10)
    connect(new_smart_action_, &QAction::triggered, this, [this] { guarded(*this, [&] { new_smart_collection(); }); });
    add_to_collection_menu_ = library_menu->addMenu(QString());
    remove_from_collection_action_ = library_menu->addAction(QString());
    remove_from_collection_action_->setEnabled(false);   // on while the source is a collection (show_collections)
    connect(remove_from_collection_action_, &QAction::triggered, this, [this] { guarded(*this, [&] { remove_from_collection(); }); });
    library_menu->addSeparator();   // plan 25 task 4
    library_menu->addAction(action(Act::Keywords));
    library_menu->addAction(action(Act::Find));   // plan 26
    library_menu->addAction(action(Act::FindMissing));   // plan 28 task 5
    library_menu->addSeparator();
    library_menu->addAction(action(Act::RemoveRejected));
    QMenu* photo = bar->addMenu(QString());   // 12.3: Photo (Library's and the rest of Photo's entries are M7f, M7d)
    QMenu* rating = photo->addMenu(QString());
    for (int a = int(Act::Rating0); a <= int(Act::Rating5); ++a) rating->addAction(action(Act(a)));
    QMenu* flag = photo->addMenu(QString());
    flag->addActions({action(Act::FlagPick), action(Act::FlagReject), action(Act::FlagNone)});
    QMenu* label = photo->addMenu(QString());
    for (int a = int(Act::LabelRed); a <= int(Act::LabelNone); ++a) label->addAction(action(Act(a)));
    apply_preset_menu_ = photo->addMenu(QString());   // plan 14c task 2: after Set Color Label; its entries by show_presets
    save_preset_action_ = photo->addAction(QString());
    connect(save_preset_action_, &QAction::triggered, this, [this] { guarded(*this, [&] { save_as_preset(); }); });
    photo->addAction(action(Act::ResetSettings));   // plan 14c task 4: after Save as Preset…; no key (plan 14c task 4)
    photo->addSeparator();   // plan 16 task 3
    photo->addActions({action(Act::CreateVirtualCopy), action(Act::RemoveVirtualCopy), action(Act::RemoveFromCatalog)});
    photo->addSeparator();   // plan 15c task 5
    photo->addActions({action(Act::CropTool), action(Act::RotateLeft), action(Act::RotateRight), action(Act::FlipHorizontal), action(Act::FlipVertical),
                       action(Act::ResetCrop)});
    photo->addSeparator();   // plan 16 task 6
    photo->addAction(action(Act::WbSelector));
    photo->addAction(action(Act::Masking));   // plan 24 task 8
    QMenu* view = bar->addMenu(QString());
    view->addActions({action(Act::Grid), action(Act::Loupe), action(Act::Compare), action(Act::Develop)});
    view->addSeparator();
    // P11-R18: the viewer overlays. Each submenu: table-made actions, checkable, one exclusive group, the chosen one checked
    // (show_marks_menu); a choice goes through marks_changed (saved in app.json at once, no undo step).
    std::vector<std::pair<QMenu*, Str>> overlay_menus;
    const auto choice_menu = [&](Str title, QAction** acts, size_t n, std::function<void(size_t)> pick) {
        QMenu* menu = view->addMenu(QString());
        overlay_menus.emplace_back(menu, title);
        auto* group = new QActionGroup(this);   // exclusive
        for (size_t i = 0; i < n; ++i) {
            QAction* a = acts[i] = new QAction(this);
            a->setCheckable(true);
            group->addAction(a);
            menu->addAction(a);
            connect(a, &QAction::triggered, this, [this, pick, i] { guarded(*this, [&] { pick(i); }); });
        }
    };
    fill_action_ = new QAction(this);
    connect(fill_action_, &QAction::triggered, this, [this] { guarded(*this, [this] { fill(); }); });
    view->addActions({action(Act::Fit), fill_action_, action(Act::ActualSize)});
    choice_menu(Str::MenuZoom, zoom_actions_.data(), zoom_actions_.size(), [this](size_t i) {   // spec item 154
        if (i == 0) fit();
        else if (i == 1) fill();
        else zoom_to(kZoomLevels[i - 2].zoom);
        show_view_buttons();   // the check where the view is, also when nothing was done (no photo, crop mode)
    });
    static_assert(std::tuple_size_v<decltype(zoom_actions_)> == std::size(kZoomLevels) + 2);
    zoom_menu_ = overlay_menus.back().first;
    zoom_menu_->insertSeparator(zoom_actions_[2]);
    for (size_t i = 0; i < std::size(kZoomLevels); ++i) zoom_actions_[i + 2]->setText(QStringLiteral("%1%").arg(kZoomLevels[i].percent));
    view->addActions({action(Act::WithoutFilm),
                      action(Act::Negative), action(Act::InfoOverlay)});
    view->addSeparator();
    choice_menu(Str::MenuComposition, guide_actions_.data(), guide_actions_.size(),
                [this](size_t i) { marks_changed([i](ViewMarks& m) { m.guide = Guide(i); }); });
    choice_menu(Str::MenuAspect, aspect_actions_.data(), aspect_actions_.size(),
                [this](size_t i) { marks_changed([i](ViewMarks& m) { m.aspect = i ? kAspects[i - 1] : 0; }); });
    choice_menu(Str::MenuOverlayColour, colour_actions_.data(), colour_actions_.size(),
                [this](size_t i) { marks_changed([i](ViewMarks& m) { m.guide_rgb = kGuideColours[i]; }); });
    choice_menu(Str::MenuOverlayOpacity, guide_opacity_actions_.data(), guide_opacity_actions_.size(),
                [this](size_t i) { marks_changed([i](ViewMarks& m) { m.guide_opacity = kGuideOpacities[i]; }); });
    choice_menu(Str::MenuMaskOpacity, mask_opacity_actions_.data(), mask_opacity_actions_.size(),
                [this](size_t i) { marks_changed([i](ViewMarks& m) { m.aspect_opacity = kAspectOpacities[i]; }); });
    // the texts that read the same in both languages (retranslate sets the others)
    const auto percent = [](double v) { return QString::number(int(std::lround(v * 100))) + QStringLiteral("%"); };
    static const char* const kAspectNames[] = {"1.33", "1.66", "1.78", "1.85", "2.00", "2.35",
                                               "2.39", "2.40", "1:1",  "4:5",  "3:2"};
    static_assert(std::size(kAspectNames) == std::size(kAspects));
    for (size_t i = 0; i < std::size(kAspects); ++i) aspect_actions_[i + 1]->setText(QString::fromLatin1(kAspectNames[i]));
    for (size_t i = 0; i < std::size(kGuideOpacities); ++i) guide_opacity_actions_[i]->setText(percent(kGuideOpacities[i]));
    for (size_t i = 0; i < std::size(kAspectOpacities); ++i) mask_opacity_actions_[i]->setText(percent(kAspectOpacities[i]));
    view->addActions({action(Act::OverlayNext), action(Act::OverlayTurn)});
    view->addSeparator();
    view->addActions({action(Act::Clipping), action(Act::BeforeAfter), action(Act::ImageWipe)});
    choice_menu(Str::MenuWipe, wipe_actions_.data(), wipe_actions_.size(), [this](size_t i) { set_wipe(WipeKind(i)); });
    wipe_menu_ = overlay_menus.back().first;
    wipe_actions_[size_t(wipe_kind_)]->setChecked(true);
    view->addSeparator();
    view->addActions({action(Act::LeftPanel), action(Act::RightPanel), action(Act::Filmstrip), action(Act::SidePanels),
                      action(Act::AllPanels)});   // 12.3's order
    QMenu* settings = bar->addMenu(QString());
    QMenu* language = settings->addMenu(QString());
    language->addActions({action(Act::LangEn), action(Act::LangKo)});
    QMenu* themes = settings->addMenu(QString());   // P8-R17, under Language
    themes->addActions({action(Act::ThemeDarkGray), action(Act::ThemeLightGray)});
    settings->addAction(action(Act::CarrySettings));   // P8-R35, under Theme
    settings->addAction(action(Act::AutoExposure));    // P11-R7, under Carry Settings
    settings->addAction(action(Act::AiControl));       // plan 33 task 4, under Auto Exposure
    settings->addAction(action(Act::AiCatalogs));
    settings->addAction(action(Act::ConfirmRemove));
    settings->setToolTipsVisible(true);                // its explanation; the other entries have none
    QMenu* gamut = settings->addMenu(QString());        // P10-R2, under them
    gamut->addActions({action(Act::GamutOklch), action(Act::GamutCam16)});
    gamut->setToolTipsVisible(true);   // plan 29 task 3 (decision 7): the entries' short explanations
    {   // plan 22c task 2 (R4): the saved previews' limit, Settings' last row: its name, a slider 1..20 GiB, "N GiB"
        auto* row = new QWidgetAction(settings);
        auto* box = new QWidget;
        auto* lay = new QHBoxLayout(box);
        lay->setContentsMargins(30, 4, 12, 4);   // the name's text in line with the entries above
        lay->setSpacing(12);
        standard_limit_name_ = new QLabel(box);
        standard_limit_slider_ = new QSlider(Qt::Horizontal, box);
        standard_limit_slider_->setObjectName(QStringLiteral("standard_limit"));
        standard_limit_slider_->setRange(AppConfig::kStandardLimitMinGib, AppConfig::kStandardLimitMaxGib);
        standard_limit_slider_->setPageStep(1);
        standard_limit_slider_->setMinimumWidth(120);
        standard_limit_value_ = new QLabel(box);
        standard_limit_name_->setFont(style::menu_font());
        standard_limit_value_->setFont(style::menu_font());
        standard_limit_value_->setMinimumWidth(QFontMetrics(style::menu_font()).horizontalAdvance(QStringLiteral("20 GiB")));
        standard_limit_value_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        lay->addWidget(standard_limit_name_);
        lay->addWidget(standard_limit_slider_, 1);
        lay->addWidget(standard_limit_value_);
        row->setDefaultWidget(box);
        settings->addSeparator();
        settings->addAction(row);
        standard_limit_value_->setText(QString::number(standard_limit_gib_) + QStringLiteral(" GiB"));
        standard_limit_slider_->setValue(standard_limit_gib_);
        connect(standard_limit_slider_, &QSlider::valueChanged, this, [this](int v) {
            standard_limit_value_->setText(QString::number(v) + QStringLiteral(" GiB"));   // live while dragging
            if (!standard_limit_slider_->isSliderDown()) guarded(*this, [&] { choose_standard_limit(v); });   // a key, the wheel: let go at once
        });
        connect(standard_limit_slider_, &QSlider::sliderReleased, this,
                [this] { guarded(*this, [&] { choose_standard_limit(standard_limit_slider_->value()); }); });
    }
    QMenu* help = bar->addMenu(QString());
    help->addAction(action(Act::About));
    surround_menu_ = new QMenu(this);   // P8-R19: the canvas's, not in the menu bar
    // Fix round 1 (M1): a press on the canvas that closes the menu only closes it. On Windows Qt replays such a press
    // to the widget under it, so on the photo it would zoom. WA_NoMouseReplay set here would not last: QApplication
    // clears it before each mouse event to the menu (qapplication.cpp:2752); the menu sets it itself on a press in the
    // widget named here (qmenu.cpp:2925-2927; public, documented \internal; QPushButton's and QToolButton's menus use
    // it so).
    surround_menu_->setNoReplayFor(canvas_);
    auto* surrounds = new QActionGroup(this);   // exclusive
    for (size_t i = 0; i < surround_actions_.size(); ++i) {
        QAction* a = surround_actions_[i] = surround_menu_->addAction(QString());
        a->setCheckable(true);
        surrounds->addAction(a);
        connect(a, &QAction::triggered, this, [this, i] { guarded(*this, [&] { set_surround(Surround(i)); }); });
    }
    menus_ = {{{file, Str::MenuFile},
               {edit, Str::MenuEdit},
               {library_menu, Str::ModeLibrary},
               {filter_menu_, Str::MenuFilter},
               {filter_rating_menu_, Str::MenuFilterRating},
               {photo, Str::MenuPhoto},
               {rating, Str::MenuSetRating},
               {flag, Str::MenuSetFlag},
               {label, Str::MenuSetLabel},
               {view, Str::MenuView},
               {settings, Str::Settings},
               {language, Str::Language},
               {themes, Str::MenuTheme},
               {help, Str::MenuHelp},
               {recent_menu_, Str::MenuRecent},
               {recent_catalogs_menu_, Str::MenuRecentCatalogs},
               {gamut, Str::MenuOutputGamut}}};
    constexpr size_t kOverlayMenus = 7;   // View's seven submenus (Zoom, Task 10's five, Wipe Style), the last of menus_
    static_assert(std::tuple_size_v<decltype(menus_)> >= kOverlayMenus);
    if (overlay_menus.size() != kOverlayMenus) throw std::logic_error("overlay menus: seven expected");
    std::copy(overlay_menus.begin(), overlay_menus.end(), menus_.end() - kOverlayMenus);

    const auto on = [this](Act a, auto f) {
        connect(action(a), &QAction::triggered, this, [this, f](bool checked) { guarded(*this, [&] { f(checked); }); });
    };
    on(Act::OpenPhoto, [this](bool) { choose_photo(); });
    on(Act::Export, [this](bool) { choose_export(); });
    on(Act::ExportLut, [this](bool) { choose_lut(); });
    on(Act::ShowInExplorer, [this](bool) {   // spec 6.70 3: the cell menu's photo
        if (!cell_menu_path_.empty()) reveal(cell_menu_path_);
    });
    on(Act::Exit, [this](bool) { close(); });
    on(Act::Undo, [this](bool) { undo(); });
    on(Act::Redo, [this](bool) { redo(); });
    on(Act::Loupe, [this](bool) { set_mode(Mode::Loupe, develop_ && mode_ != Mode::Develop); });   // one photo: from Develop's grid its viewer, from its viewer Library's loupe
    on(Act::Develop, [this](bool) { set_mode(Mode::Develop); });
    on(Act::Fit, [this](bool) { fit(); });
    on(Act::ActualSize, [this](bool) { actual_size(); });
    on(Act::Zoom300, [this](bool) { zoom_to(slot_zoom_); });
    on(Act::InfoOverlay, [this](bool) { set_info_overlay(next(info_overlay_)); });
    on(Act::WithoutFilm, [this](bool checked) { before_film(checked); });
    on(Act::Negative, [this](bool checked) { set_negative(checked); });
    on(Act::LeftPanel, [this](bool shown) { set_panels(shown, right_on_); });
    on(Act::RightPanel, [this](bool shown) { set_panels(left_on_, shown); });
    on(Act::SidePanels, [this](bool) {   // P7-R9 (Lightroom): either one shown hides both, else both show
        const bool shown = !left_->isHidden() || !right_->isHidden();
        set_panels(!shown, !shown);
    });
    on(Act::LangEn, [this](bool) { set_ui_language(Lang::En); });
    on(Act::LangKo, [this](bool) { set_ui_language(Lang::Ko); });
    on(Act::ThemeDarkGray, [this](bool) { set_theme(ThemeName::DarkGray); });
    on(Act::ThemeLightGray, [this](bool) { set_theme(ThemeName::LightGray); });
    on(Act::CarrySettings, [this](bool checked) { set_carry_settings(checked); });
    on(Act::AutoExposure, [this](bool checked) { choose_auto_exposure(checked); });
    on(Act::AiControl, [this](bool checked) {
        if (checked && !confirm_ai_control()) return action(Act::AiControl)->setChecked(false);
        set_ai_control(checked);
        tell_ai_unsaved();
    });
    on(Act::AiCatalogs, [this](bool) {
        read_ai_catalogs();
        AppConfig c;   // what opened_catalogs looks at
        c.last_catalog = catalog_ ? catalog_->dir() : std::filesystem::path();
        c.recent_catalogs = recent_catalogs_;
        c.last_photos = last_photos_;
        c.ai_catalogs = ai_catalogs_;
        AiCatalogsDialog d(opened_catalogs(c), ai_all_catalogs_, ai_catalogs_, this);
        if (d.exec() != QDialog::Accepted) return;
        set_ai_catalogs(d.all(), d.ticked());
        tell_ai_unsaved();
    });
    on(Act::ConfirmRemove, [this](bool checked) {
        confirm_remove_ = checked;
        save_config();
    });
    on(Act::OpenFolder, [this](bool) { choose_folder(); });
    on(Act::SaveCatalog, [this](bool) { save_catalog(); });   // P14-R6
    on(Act::SaveCatalogAs, [this](bool) {
        if (const std::filesystem::path p = choose_catalog(true); !p.empty()) save_catalog_as(p);
    });
    on(Act::Import, [this](bool) { import_dialog(); });
    on(Act::ShowCatalogPhotos, [this](bool) { show_catalog_photos(); });
    on(Act::PrevPhoto, [this](bool) { step(-1); });
    on(Act::NextPhoto, [this](bool) { step(1); });
    on(Act::Filmstrip, [this](bool shown) { set_filmstrip(shown); });
    on(Act::AllPanels, [this](bool) {   // P9-R14 (Lightroom): any of the three shown hides all three, else all show
        const bool shown = !left_->isHidden() || !right_->isHidden() || !strip_card_->isHidden();
        set_panels(!shown, !shown);
        set_filmstrip(!shown);
    });
    on(Act::NewCatalog, [this](bool) { open_catalog_from_menu(choose_catalog(true), true); });
    on(Act::OpenCatalog, [this](bool) { open_catalog_from_menu(choose_catalog(false), false); });
    on(Act::Grid, [this](bool) { set_mode(Mode::Grid, develop_); });
    on(Act::Compare, [this](bool) { set_mode(Mode::Compare, develop_); });
    on(Act::Library, [this](bool) { set_mode(library_); });   // a press toggled its check: set_mode checks it again
    const auto row = [this](int dir) {
        if (const auto to = cell_beside(grid_->layout(), current_, dir)) step(int(*to) - int(current_));
    };
    on(Act::RowUp, [row](bool) { row(-1); });   // on only in Grid
    on(Act::RowDown, [row](bool) { row(1); });
    on(Act::GamutOklch, [this](bool) { set_output_gamut(OutputGamut::Oklch); });
    on(Act::GamutCam16, [this](bool) { set_output_gamut(OutputGamut::Cam16Classic); });
    // P11-R14 (O, Shift+O): the next composition guide (Off after the last; the golden spiral three times, next_overlay); Shift+O
    // turns the golden spiral (8 ways), the harmonic triangles (2) or steps the grid's cells; the others have none
    on(Act::OverlayNext, [this](bool) { marks_changed([](ViewMarks& m) { next_overlay(m.guide, m.turn); }); });
    on(Act::OverlayTurn, [this](bool) {
        marks_changed([](ViewMarks& m) {
            if (m.guide == Guide::GoldenSpiral) m.turn = (m.turn + 1) % 8;
            else if (m.guide == Guide::Harmonic) m.turn = (m.turn % 2 + 1) % 2;
            else if (m.guide == Guide::Grid) {
                const int* at = std::find(std::begin(kGridCells), std::end(kGridCells), m.cells);
                m.cells = kGridCells[(size_t(at - std::begin(kGridCells)) + 1) % std::size(kGridCells)];
            }
        });
    });
    on(Act::Clipping, [this](bool checked) { marks_changed([checked](ViewMarks& m) { m.clipping = checked; }); });
    on(Act::ImageWipe, [this](bool checked) { set_wipe(checked ? std::optional(wipe_kind_) : std::nullopt); });
    on(Act::BeforeAfter, [this](bool checked) {
        if (checked) set_wipe(std::nullopt);   // one of the two
        marks_changed([checked](ViewMarks& m) { m.split = checked; });
    });
    on(Act::CopySettingsDialog, [this](bool) { copy_settings(true); });
    on(Act::CopySettings, [this](bool) { copy_settings(false); });
    on(Act::PasteSettings, [this](bool) { paste_settings(); });
    on(Act::PasteToSelected, [this](bool) { paste_settings(); });
    on(Act::ResetSettings, [this](bool) { reset_settings(); });
    on(Act::CreateVirtualCopy, [this](bool) { create_virtual_copies(); });   // plan 16 task 3
    on(Act::RemoveVirtualCopy, [this](bool) { remove_virtual_copies(); });
    on(Act::RemoveFromCatalog, [this](bool) { remove_from_catalog(); });
    on(Act::Keywords, [this](bool) {   // plan 25 task 4 (P25-R9): the right card opens (Library modes) and the Keyword Tags box takes the focus
        if (develop_ || metadata_blocked()) return;
        if (!right_on_) set_panels(left_on_, true);
        meta_panel_->focus_keywords();
        meta_scroll_->ensureWidgetVisible(meta_panel_->keyword_edit());   // final review M7: a card scrolled down shows the box that has the focus
    });
    on(Act::Find, [this](bool) { find(); });   // plan 26 task 4
    on(Act::RemoveRejected, [this](bool) { remove_rejected(); });
    on(Act::FindMissing, [this](bool) { find_missing_photos(); });   // plan 28 task 5
    action(Act::FindMissing)->setEnabled(false);                      // on while the catalog has a missing photo (show_collections)
    on(Act::CropTool, [this](bool checked) { set_crop_mode(checked); });   // plan 15c task 5
    on(Act::WbSelector, [this](bool checked) { set_wb_pick(checked); });   // plan 16 task 6
    on(Act::Masking, [this](bool checked) { set_mask_mode(checked); });   // plan 24 task 8
    // K, M, Shift+M: always on (they turn the mode on); Enter, Esc, Delete, O: on only in the mode. Not in the menus.
    mask_brush_action_ = new QAction(this);
    mask_brush_action_->setShortcut(QKeySequence(Qt::Key_K));
    mask_linear_action_ = new QAction(this);
    mask_linear_action_->setShortcut(QKeySequence(Qt::Key_M));
    mask_radial_action_ = new QAction(this);
    mask_radial_action_->setShortcut(QKeySequence(Qt::SHIFT | Qt::Key_M));
    mask_done_action_ = new QAction(this);
    mask_done_action_->setShortcuts({QKeySequence(Qt::Key_Return), QKeySequence(Qt::Key_Enter)});
    mask_cancel_action_ = new QAction(this);
    mask_cancel_action_->setShortcut(QKeySequence(Qt::Key_Escape));
    mask_delete_action_ = new QAction(this);
    mask_delete_action_->setShortcuts(delete_keys());
    mask_overlay_action_ = new QAction(this);
    mask_overlay_action_->setShortcut(QKeySequence(Qt::Key_O));
    for (QAction* a : {mask_brush_action_, mask_linear_action_, mask_radial_action_, mask_done_action_, mask_cancel_action_, mask_delete_action_, mask_overlay_action_}) {
        a->setEnabled(a == mask_brush_action_ || a == mask_linear_action_ || a == mask_radial_action_);
        a->setAutoRepeat(false);
        a->setShortcutContext(Qt::WindowShortcut);
        addAction(a);
    }
    connect(mask_brush_action_, &QAction::triggered, this, [this] { guarded(*this, [&] { prepare_mask_tool(MaskTool::Brush); }); });
    connect(mask_linear_action_, &QAction::triggered, this, [this] { guarded(*this, [&] { prepare_mask_tool(MaskTool::Linear); }); });
    connect(mask_radial_action_, &QAction::triggered, this, [this] { guarded(*this, [&] { prepare_mask_tool(MaskTool::Radial); }); });
    for (QAction* a : {mask_done_action_, mask_cancel_action_, panel_->masks()->done_action()})
        connect(a, &QAction::triggered, this, [this] { guarded(*this, [&] { set_mask_mode(false); }); });
    connect(mask_delete_action_, &QAction::triggered, this, [this] { guarded(*this, [&] { mask_delete_selected(); }); });
    connect(mask_overlay_action_, &QAction::triggered, this, [this] { guarded(*this, [&] { set_mask_overlay_pref(!mask_overlay_pref_); }); });
    // plan 24 task 11 (P24-R11): [ ] the brush's size, Shift+[ ] its feather (the key with Shift, or the brace the layout makes of it), / A <-> B; on only in the mode
    brush_smaller_action_ = new QAction(this);
    brush_smaller_action_->setShortcut(QKeySequence(Qt::Key_BracketLeft));
    brush_bigger_action_ = new QAction(this);
    brush_bigger_action_->setShortcut(QKeySequence(Qt::Key_BracketRight));
    feather_less_action_ = new QAction(this);
    feather_less_action_->setShortcuts({QKeySequence(Qt::SHIFT | Qt::Key_BracketLeft), QKeySequence(Qt::Key_BraceLeft)});
    feather_more_action_ = new QAction(this);
    feather_more_action_->setShortcuts({QKeySequence(Qt::SHIFT | Qt::Key_BracketRight), QKeySequence(Qt::Key_BraceRight)});
    brush_ab_action_ = new QAction(this);
    brush_ab_action_->setShortcut(QKeySequence(Qt::Key_Slash));
    for (QAction* a : {brush_smaller_action_, brush_bigger_action_, feather_less_action_, feather_more_action_, brush_ab_action_}) {
        a->setEnabled(false);
        a->setAutoRepeat(a != brush_ab_action_);   // a held [ keeps shrinking it
        a->setShortcutContext(Qt::WindowShortcut);
        addAction(a);
    }
    connect(brush_smaller_action_, &QAction::triggered, this, [this] { guarded(*this, [&] { brush_step(-1, 0); }); });
    connect(brush_bigger_action_, &QAction::triggered, this, [this] { guarded(*this, [&] { brush_step(1, 0); }); });
    connect(feather_less_action_, &QAction::triggered, this, [this] { guarded(*this, [&] { brush_step(0, -1); }); });
    connect(feather_more_action_, &QAction::triggered, this, [this] { guarded(*this, [&] { brush_step(0, 1); }); });
    connect(brush_ab_action_, &QAction::triggered, this, [this] {
        guarded(*this, [&] {
            BrushSets b = brush_sets();
            b.swap_ab();
            panel_->masks()->set_brush(b);
            brush_changed(b, false);
        });
    });
    straighten_timer_ = new QTimer(this);   // plan 25a (P25a-R6)
    straighten_timer_->setSingleShot(true);
    connect(straighten_timer_, &QTimer::timeout, this, [this] { guarded(*this, [&] { post_view(); }); });
    mask_timer_ = new QTimer(this);
    mask_timer_->setSingleShot(true);
    connect(mask_timer_, &QTimer::timeout, this, [this] { guarded(*this, [&] { refresh_mask_view(); }); });
    MaskPanel* mp = panel_->masks();
    mp->on_hover = [this](int id) { guarded(*this, [&] { mask_hover_ = id; refresh_mask_view(); }); };
    mp->on_select = [this](int) {
        guarded(*this, [&] {
            if (!mask_drag_) brush_fresh_ = false;   // task 11: a mask or part chosen in the list: the next stroke goes to it (R8)
            refresh_mask_view();
        });
    };
    mp->on_overlay = [this](bool on) { guarded(*this, [&] { set_mask_overlay_pref(on); }); };
    mp->on_brush = [this](const BrushSets& b, bool dragging) { guarded(*this, [&] { brush_changed(b, dragging); }); };
    mp->on_prepare = [this](const MaskPrep& p) {
        guarded(*this, [&] {
            brush_fresh_ = p.tool == MaskTool::Brush;   // the next stroke makes what was asked for (a new mask, or a part of the selected one)
            post_view();   // the cursor follows the tool
        });
    };
    canvas_->on_wheel = [this](int delta) {
        bool taken = false;
        guarded(*this, [&] {
            if (!mask_on_ || panel_->masks()->prep().tool != MaskTool::Brush) return;
            taken = true;
            wheel_rest_ += delta;
            const int notches = wheel_rest_ / 120;
            wheel_rest_ -= notches * 120;
            if (notches) brush_step(notches, 0);
        });
        return taken;
    };
    for (const Act a : {Act::RotateLeft, Act::RotateRight, Act::FlipHorizontal, Act::FlipVertical}) on(a, [this, a](bool) { orient(a); });
    on(Act::ResetCrop, [this](bool) {
        panel_->commit_edit();
        end_lost_press();
        if (panel_->dragging() || reject_while_busy()) return;
        geometry_op(Orient{[](const Geometry&) { return Geometry{}; }, [](const Transform& t) { return t; }}, "crop_reset");   // final review F1: in the Library one library step, as Rotate
    });
    // A (the lock), Enter (done) and Esc (cancel) rest outside crop mode (the actions are off); not in the menus
    crop_lock_action_ = new QAction(this);
    crop_lock_action_->setShortcut(QKeySequence(Qt::Key_A));
    crop_done_action_ = new QAction(this);
    crop_done_action_->setShortcuts({QKeySequence(Qt::Key_Return), QKeySequence(Qt::Key_Enter)});
    crop_cancel_action_ = new QAction(this);
    crop_cancel_action_->setShortcut(QKeySequence(Qt::Key_Escape));
    crop_swap_action_ = new QAction(this);   // X turns the box in crop mode (P15c-R8); there FlagReject gives X up (final review F2), so the menu's Rejected only rejects
    crop_swap_action_->setShortcut(QKeySequence(Qt::Key_X));
    for (QAction* a : {crop_lock_action_, crop_done_action_, crop_cancel_action_, crop_swap_action_}) {
        a->setEnabled(false);
        a->setAutoRepeat(false);
        a->setShortcutContext(Qt::WindowShortcut);
        addAction(a);
    }
    connect(crop_lock_action_, &QAction::triggered, this, [this] { guarded(*this, [&] { set_crop_lock(!crop_lock_); }); });
    connect(crop_done_action_, &QAction::triggered, this, [this] { guarded(*this, [&] { set_crop_mode(false); }); });
    connect(crop_cancel_action_, &QAction::triggered, this, [this] { guarded(*this, [&] { cancel_crop(); }); });
    connect(crop_swap_action_, &QAction::triggered, this, [this] { guarded(*this, [&] { swap_aspect_orientation(); }); });
    // plan 21 task 5 (P21-R8, R15): the Guided tool. Shift+T (Lightroom's) toggles it, always on; Enter and Esc end it, Delete removes the selected guide: on only in the tool
    // (crop mode's Enter and Esc are off then, the two modes never overlap; Delete is also the virtual copy's, which is on in the Library only). Not in the menus.
    guide_tool_action_ = new QAction(this);
    guide_tool_action_->setShortcut(QKeySequence(Qt::SHIFT | Qt::Key_T));
    guide_done_action_ = new QAction(this);
    guide_done_action_->setShortcuts({QKeySequence(Qt::Key_Return), QKeySequence(Qt::Key_Enter)});
    guide_cancel_action_ = new QAction(this);
    guide_cancel_action_->setShortcut(QKeySequence(Qt::Key_Escape));
    guide_delete_action_ = new QAction(this);
    guide_delete_action_->setShortcuts(delete_keys());
    for (QAction* a : {guide_tool_action_, guide_done_action_, guide_cancel_action_, guide_delete_action_}) {
        a->setEnabled(a == guide_tool_action_);
        a->setAutoRepeat(false);
        a->setShortcutContext(Qt::WindowShortcut);
        addAction(a);
    }
    connect(guide_tool_action_, &QAction::triggered, this, [this] { guarded(*this, [&] { set_guide_mode(!guide_on_); }); });
    for (QAction* a : {guide_done_action_, guide_cancel_action_}) connect(a, &QAction::triggered, this, [this] { guarded(*this, [&] { set_guide_mode(false); }); });
    connect(guide_delete_action_, &QAction::triggered, this, [this] { guarded(*this, [&] { guide_delete(); }); });
    panel_->on_guided = [this] { guarded(*this, [&] { set_guide_mode(!guide_on_); }); };   // the Upright row's Guided chip: on; pressed again: off
    if (CropPanel* cp = panel_->crop()) {
        cp->set_actions(action(Act::CropTool), {action(Act::RotateLeft), action(Act::RotateRight), action(Act::FlipHorizontal), action(Act::FlipVertical)});
        cp->on_aspect = [this](int i) { guarded(*this, [&] { choose_aspect(i); }); };
        cp->on_lock = [this](bool on) { guarded(*this, [&] { set_crop_lock(on); }); };
        cp->on_swap = [this] { guarded(*this, [&] { swap_aspect_orientation(); }); };
        cp->on_custom = [this](double w, double h) {
            guarded(*this, [&] {
                if (w == crop_cw_ && h == crop_ch_) return;   // focus left the field unchanged: no step (final review F7)
                crop_cw_ = w, crop_ch_ = h;
                save_config();
                if (crop_aspect_ == AspectPreset::Custom) choose_aspect(int(AspectPreset::Custom));
            });
        };
    }
    show_crop_view();
    for (int k = 0; k <= 5; ++k)
        on(Act(int(Act::Rating0) + k), [this, k](bool) {
            MetaChange c;
            c.rating = k;
            set_meta(c);
        });
    for (const auto& [act, f] : {std::pair{Act::FlagPick, Flag::Pick}, std::pair{Act::FlagReject, Flag::Reject}, std::pair{Act::FlagNone, Flag::None}})
        on(act, [this, f = f](bool) {
            MetaChange c;
            c.flag = f;
            set_meta(c);
        });
    for (int k = 0; k <= 5; ++k)   // Red, Yellow, Green, Blue, Purple, then None: Label's own order is None first
        on(Act(int(Act::LabelRed) + k), [this, k](bool) {
            MetaChange c;
            c.label = k < 5 ? Label(k + 1) : Label::None;
            set_meta(c);
        });
    on(Act::SelectAll, [this](bool) { select_all(); });
    on(Act::SelectNone, [this](bool) { select_none(); });
    on(Act::About, [this](bool) { about(); });
    show_marks_menu();   // the entries as marks_ (nothing on) has them: Off, Off, White, 50 %, 75 %
}

// P8-R5: today's commands only, no stand-ins for later ones (P7-R8). The panel buttons draw their panel's state
// rather than an accent disc; Undo and Redo follow their actions; none of them is an undo step.
void MainWindow::make_top_bar() {
    using style::Glyph;
    modes_ = new ModeSwitch(action(Act::Library), action(Act::Develop), top_);
    readout_ = new RgbReadout(top_);
    // plan 14c task 4 (P14c-R9): the ⋯ right of Redo, a round button as Undo's that pops its menu up on a press; the menu holds the Edit and Photo menus' own
    // QActions (Copy Settings…, Paste Settings, Save as Preset…, Reset Settings), so their texts and enabled states follow. The action's text is its tool tip and name.
    more_action_ = new QAction(this);
    more_menu_ = new QMenu(this);
    more_menu_->addActions({action(Act::CopySettingsDialog), action(Act::PasteSettings)});
    more_menu_->addSeparator();
    more_menu_->addActions({save_preset_action_, action(Act::ResetSettings)});
    auto* more = new RoundButton(more_action_, Glyph::More, Glyph::More, top_);
    more->setMenu(more_menu_);
    more->setPopupMode(QToolButton::InstantPopup);
    top_->set_parts({new RoundButton(action(Act::LeftPanel), Glyph::LeftPanel, Glyph::LeftPanelHidden, top_), modes_}, readout_,
                    {new RoundButton(action(Act::WithoutFilm), Glyph::WithoutFilm, Glyph::WithoutFilm, top_),   // `\` (P-N5)
                     new RoundButton(action(Act::Negative), Glyph::Negative, Glyph::Negative, top_),   // N (plan 16b)
                     new RoundButton(action(Act::CropTool), Glyph::Crop, Glyph::Crop, top_),   // plan 15c task 5: R
                     new RoundButton(action(Act::Masking), Glyph::Mask, Glyph::Mask, top_),   // plan 24 task 8: Shift+W
                     new RoundButton(action(Act::Undo), Glyph::Undo, Glyph::Undo, top_),
                     new RoundButton(action(Act::Redo), Glyph::Redo, Glyph::Redo, top_), more,
                     new PillButton(action(Act::Export), top_),
                     new RoundButton(action(Act::RightPanel), Glyph::RightPanel, Glyph::RightPanelHidden, top_)},
                    {kBarRoundGap, kBarRoundGap, kBarRoundGap, kBarRoundGap, kBarRoundGap, kBarRoundGap, kBarExportGap, kBarToggleGap});
}

// P7-R8, P7-R14, P8-R7: the left panel's two sections under headers that fold them as the right panel's do: the
// Navigator, with Fit, 100%, 300% (P8-R28) and the zoom menu's arrow (spec item 154) at its header's right end, its picture in a
// fixed 3:2 box; a rule; the History, its list scrolled in the height left over.
void MainWindow::make_left_panel() {
    QVBoxLayout* column = card_column(left_, kCardInset, kCardClear);   // the header's buttons clear of the arcs
    auto* head = nav_head_row_ = new QHBoxLayout;   // its right margin: align_view_buttons
    nav_head_ = new SectionHeader(Str::SecNavigator, left_);
    nav_head_->set_trailing(0);   // the view buttons after it carry their own padding (F55)
    head->addWidget(nav_head_);
    const Act views[] = {Act::Fit, Act::ActualSize, Act::Zoom300};
    for (size_t i = 0; i < std::size(views); ++i) {   // at a control name's size; their colours: show_view_buttons
        auto* b = view_buttons_[i] = new QToolButton(left_);
        b->setDefaultAction(action(views[i]));
        b->setAutoRaise(true);
        b->setFont(style::font(kLabelFont));   // a control's name level (P8-R26), Regular (P8-R36)
        head->addWidget(b);
    }
    zoom_arrow_ = new ArrowButton(left_);
    zoom_arrow_->setMenu(zoom_menu_);
    zoom_arrow_->setPopupMode(QToolButton::InstantPopup);
    head->addWidget(zoom_arrow_);
    show_view_buttons();
    navigator_ = new Navigator(left_);
    nav_head_->folds(navigator_);
    column->addLayout(head);
    // The box kHeaderPad inside the card on its left, right and bottom (Task 5 fix round 1, Task 6 fix round 1).
    auto* nav_row = new QHBoxLayout;
    nav_row->setContentsMargins(kHeaderPad, 0, kHeaderPad, kHeaderPad);
    nav_row->addWidget(navigator_);
    column->addLayout(nav_row);
    column->addWidget(new Rule(left_));
    // plan 14c task 2: the Presets section between them: the header with a + at its right end, the rows in a scroll area as tall as its rows up to
    // five (show_presets); a short card shrinks it down to one row, the History keeps 120 px
    presets_head_ = new SectionHeader(Str::SecPresets, left_);
    preset_add_ = new AddButton(left_);
    presets_head_->set_switch(preset_add_);
    column->addWidget(presets_head_);
    presets_scroll_ = new PresetScroll(left_);
    presets_scroll_->setFrameShape(QFrame::NoFrame);
    presets_scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    presets_scroll_->setFocusPolicy(Qt::NoFocus);
    overlay_scroll_bar(presets_scroll_);
    presets_scroll_->setWidgetResizable(true);
    preset_list_ = new PresetList(presets_scroll_);
    presets_scroll_->setWidget(preset_list_);
    presets_scroll_->viewport()->setAutoFillBackground(false);
    preset_list_->setAutoFillBackground(false);
    column->addWidget(presets_scroll_);
    presets_head_->folds(presets_scroll_);
    auto* presets_rule = new Rule(left_);
    column->addWidget(presets_rule);
    // owner 2026-12-14: this one line is a handle: dragging it up or down sets the Presets rows' height (a layout preference, not an undo step)
    presets_grip_ = new SplitGrip(presets_rule);
    presets_grip_->active = [this] { return !presets_scroll_->isHidden(); };   // folded: nothing to drag
    presets_grip_->height_now = [this] { return presets_scroll_->height(); };
    presets_grip_->set_height = [this](int px) { drag_presets_height(px); };
    presets_grip_->on_done = [this] {
        presets_height_ = presets_scroll_->height();
        save_config();
    };
    connect(preset_add_, &QToolButton::clicked, this, [this] { guarded(*this, [&] { save_as_preset(); }); });
    preset_list_->on_apply = [this](const std::string& id) { guarded(*this, [&] { apply_preset(id); }); };
    preset_list_->on_move = [this](const std::string& id, size_t to) { guarded(*this, [&] { move_preset(id, to); }); };
    preset_hover_timer_ = new QTimer(this);   // plan 34 task 2
    preset_hover_timer_->setSingleShot(true);
    connect(preset_hover_timer_, &QTimer::timeout, this, [this] { guarded(*this, [&] { show_preset_preview(); }); });
    preset_list_->on_hover = [this](const std::string& id) { guarded(*this, [&] { preset_hovered(id); }); };
    preset_list_->on_context = [this](const std::string& id, const QPoint& global) {
        guarded(*this, [&] {
            end_preset_preview();
            if (popup_menu) popup_menu(*preset_menu(id), global);
        });
    };
    history_head_ = new SectionHeader(Str::SecHistory, left_);
    column->addWidget(history_head_);
    history_scroll_ = new QScrollArea(left_);
    history_scroll_->setFrameShape(QFrame::NoFrame);
    history_scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    // A click on a row takes no focus (QAbstractScrollArea's StrongFocus would): an open value box keeps it, so jump()
    // commits it first and knows which row was current (fix round 1).
    history_scroll_->setFocusPolicy(Qt::NoFocus);
    history_scroll_->installEventFilter(this);   // shown, unfolded or resized: the current row in view again
    overlay_scroll_bar(history_scroll_);
    history_scroll_->setWidgetResizable(true);   // the list as wide as the card; as tall as its rows (top-aligned)
    history_scroll_->setMinimumHeight(kHistoryMin);   // plan 14c: the Presets section gives way before this
    history_list_ = new HistoryList(history_scroll_);
    history_scroll_->setWidget(history_list_);
    // The card paints the panel colour (F2): the scroll area's viewport (Base) and the list (Window) fill nothing.
    history_scroll_->viewport()->setAutoFillBackground(false);
    history_list_->setAutoFillBackground(false);
    column->addWidget(history_scroll_, 1);
    column->addStretch(0);   // takes the height only while the History is folded
    history_head_->folds(history_scroll_);
    // plan 14c task 3: the Collections section below the History, as the Presets' (a + at the header's right end, rows as tall as they are up to six)
    collections_head_ = new SectionHeader(Str::SecCollections, left_);
    collection_add_ = new AddButton(left_);
    collections_head_->set_switch(collection_add_);
    column->addWidget(collections_head_);
    collections_scroll_ = new PresetScroll(left_);
    collections_scroll_->setFrameShape(QFrame::NoFrame);
    collections_scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    collections_scroll_->setFocusPolicy(Qt::NoFocus);
    overlay_scroll_bar(collections_scroll_);
    collections_scroll_->setWidgetResizable(true);
    collection_list_ = new CollectionList(collections_scroll_);
    collections_scroll_->setWidget(collection_list_);
    collections_scroll_->viewport()->setAutoFillBackground(false);
    collection_list_->setAutoFillBackground(false);
    column->addWidget(collections_scroll_);
    collections_head_->folds(collections_scroll_);
    connect(collection_add_, &QToolButton::clicked, this, [this] {   // plan 26 (P26-R10): a menu: New Collection…, New Smart Collection…
        guarded(*this, [&] {
            if (popup_menu) popup_menu(*collection_add_menu(), collection_add_->mapToGlobal(QPoint(0, collection_add_->height())));
        });
    });
    collection_list_->on_apply = [this](const std::string& id) {
        guarded(*this, [&] {
            if (id == "all") return show_catalog_photos();
            if (id == "folder") return open_folder(folder_dir_);
            if (id == "import") return show_previous_import();
            if (id == "missing") return show_missing_photos();
            if (id.starts_with("c:")) show_collection(std::stoull(id.substr(2)));
        });
    };
    collection_list_->on_context = [this](const std::string& id, const QPoint& global) {
        guarded(*this, [&] {
            if (id.starts_with("c:") && popup_menu) popup_menu(*collection_menu(std::stoull(id.substr(2))), global);
        });
    };
    // plan 15b task 4 (P15b-R3): the grid's photos dropped on a collection row; only this window's own type is wanted
    left_down = [] { return left_button_down(); };
    grid_->on_drag = [this](size_t pressed) { guarded(*this, [&] { start_drag(pressed, grid_); }); };
    // Owner H3: the grid's rectangle; the strip changes no selection, this does (the open photo stays, as with Shift+click)
    grid_->on_band = [this](std::vector<int> cells, Qt::KeyboardModifiers m) {
        guarded(*this, [&] {
            if (cells.empty()) return select_none();
            edit_selection([&](Selection& s) {
                const std::optional<size_t> keep = (m & (Qt::ControlModifier | Qt::ShiftModifier)) ? s.anchor() : std::nullopt;
                std::vector<size_t> at(cells.begin(), cells.end());
                s.restore(at, keep && std::find(at.begin(), at.end(), *keep) != at.end() ? keep : std::optional<size_t>(at.front()));
            });
        });
    };
    collection_list_->accepts_drop = [this](const std::string& id, const QMimeData* m) {   // plan 26 (P26-R10): a smart row takes no photo
        if (!id.starts_with("c:") || !m || !m->hasFormat(kPhotosMime)) return false;
        const Collection* c = collections_.find(std::stoull(id.substr(2)));
        return c && !c->smart;
    };
    collection_list_->on_drop = [this](const std::string& row_id, const QMimeData* m) {
        const std::string id = row_id;   // a copy: the drop may rebuild the rows
        if (!id.starts_with("c:") || !m) return;
        std::vector<std::filesystem::path> paths;
        for (const QString& line : QString::fromUtf8(m->data(kPhotosMime)).split(QLatin1Char('\n'), Qt::SkipEmptyParts)) paths.emplace_back(line.toStdWString());
        guarded(*this, [&] { add_to_collection(std::stoull(id.substr(2)), paths); });
    };
    history_list_->on_jump = [this](size_t position) { guarded(*this, [&] { jump(position); }); };
    navigator_->installEventFilter(this);   // its size and pixel ratio: the box the GPU thread fits its picture into
    navigator_->on_point = [this](double fx, double fy) {   // P8-R28: zoomed, the zoom kept; fitted, click_zoom()
        guarded(*this, [&] {
            if (img_w_ <= 0 || frame_mode()) return;   // the photo's size comes with on_size; crop mode and the Guided tool keep the fitted view (P15c-R5)
            if (!view_.one_to_one) view_.zoom = click_zoom_, view_.fill = base_fill_ = false;
            const QSize s = canvas_->device_size();
            view_ = centre_on(view_, fx * sw(), fy * sh(), sw(), sh(), s.width(), s.height());
            post_view();
        });
    };
}

void MainWindow::popup_surround_menu(QWidget* from, QPoint global) {
    surround_menu_->setNoReplayFor(from);
    surround_action(surround())->setChecked(true);
    if (popup_menu) popup_menu(*surround_menu_, global);
}

QMenu* MainWindow::cell_menu(size_t i, bool viewer) {
    if (cell_menu_) cell_menu_->deleteLater();
    cell_menu_ = new QMenu(this);
    if (i >= source_.photos.size()) return cell_menu_;
    cell_menu_path_ = source_.photos[i].path;
    cell_menu_->addAction(action(Act::Export));
    cell_menu_->addAction(action(Act::ShowInExplorer));
    {   // plan 28 task 5 (R8): on for a missing photo only
        QAction* locate = cell_menu_->addAction(qtr(Str::ActLocate), this, [this, i] { guarded(*this, [&] { locate_photo(i); }); });
        locate->setEnabled(catalog_ && missing_.contains(wide(normal_path(source_.photos[i].path))));
    }
    cell_menu_->addSeparator();
    const QString path = QDir::toNativeSeparators(QString::fromStdWString(cell_menu_path_.wstring()));
    cell_menu_->addAction(qtr(Str::ThumbCopyPath), this, [path] { QGuiApplication::clipboard()->setText(path); });
    cell_menu_->addSeparator();
    fill_add_to_collection_menu(cell_menu_->addMenu(qtr(Str::MenuAddToCollection)));   // plan 14c task 3
    cell_menu_->addSeparator();   // plan 16 task 3
    cell_menu_->addActions({action(Act::CreateVirtualCopy), action(Act::RemoveVirtualCopy), action(Act::RemoveFromCatalog)});
    if (viewer) {
        cell_menu_->addSeparator();
        surround_action(surround())->setChecked(true);
        cell_menu_->addMenu(surround_menu_);
    }
    if (develop_ && catalog_) {   // the Develop mode's way to it; off again after the menu has done its action
        action(Act::RemoveFromCatalog)->setEnabled(true);
        connect(cell_menu_, &QMenu::aboutToHide, this, [this] { show_copy_actions(); }, Qt::QueuedConnection);   // cell_menu_ is new at each call
    }
    return cell_menu_;
}

void MainWindow::retranslate() {
    static constexpr Str kText[] = {Str::ActOpenPhoto,  Str::ActExport,       Str::ActExit,        Str::ActUndo,
                                    Str::ActRedo,       Str::ActLoupe,        Str::ActDevelop,     Str::ActFit,
                                    Str::ActActualSize, Str::ActWithoutFilm,  Str::ActLeftPanel,   Str::ActRightPanel,
                                    Str::ActSidePanels, Str::LanguageEnglish, Str::LanguageKorean, Str::ThemeDarkGray,
                                    Str::ThemeLightGray, Str::ActZoom300,     Str::ActInfoOverlay, Str::ActCarrySettings,
                                    Str::ActOpenFolder, Str::ActPrevPhoto,    Str::ActNextPhoto,   Str::ActFilmstrip,
                                    Str::ActAllPanels,  Str::ActNewCatalog,   Str::ActOpenCatalog, Str::ActGrid,
                                    Str::ModeLibrary,   Str::ActRowUp,        Str::ActRowDown,     Str::GamutOklch,
                                    Str::GamutCam16,    Str::ActAutoExposure, Str::ActOverlayNext,
                                    Str::ActOverlayTurn, Str::ActClipping,    Str::ActBeforeAfter, Str::ActCopyDialog,
                                    Str::CopyTitle,     Str::ActPasteSettings, Str::ActPasteToSelected, Str::ActSelectAll,
                                    Str::ActSelectNone, Str::ActSaveCatalog, Str::ActSaveCatalogAs, Str::ActImport,
                                    Str::ActShowCatalogPhotos,
                                    Str::ActRating0,    Str::ActRating1,      Str::ActRating2,     Str::ActRating3,
                                    Str::ActRating4,    Str::ActRating5,      Str::ActFlagPick,    Str::ActFlagReject,
                                    Str::ActFlagNone,   Str::ActLabelRed,     Str::ActLabelYellow, Str::ActLabelGreen,
                                    Str::ActLabelBlue,  Str::ActLabelPurple,  Str::ActLabelNone,   Str::ActAbout,
                                    Str::ThumbShowInExplorer, Str::ActResetSettings, Str::ActExportLut, Str::ActCompare,
                                    Str::SecCrop, Str::StepRotateLeft, Str::StepRotateRight, Str::StepFlipHorizontal, Str::StepFlipVertical, Str::ActResetCrop,
                                    Str::ActCreateVirtualCopy, Str::ActRemoveVirtualCopy, Str::WbSelector, Str::ActNegative, Str::MaskingAct, Str::ActRemoveFromCatalog, Str::KeywordTags, Str::ActFind, Str::ActRemoveRejected, Str::ActFindMissing, Str::ActAiControl, Str::ActAiCatalogs, Str::ActImageWipe, Str::ActConfirmRemove};
    static_assert(std::size(kText) == size_t(Act::Count), "one text per Act");
    for (size_t i = 0; i < actions_.size(); ++i) actions_[i]->setText(qtr(kText[i]));
    fill_action_->setText(qtr(Str::ActFill));
    zoom_actions_[0]->setText(qtr(Str::ActFit));
    zoom_actions_[1]->setText(qtr(Str::ActFill));
    show_view_buttons();   // the third button's percent
    action(Act::CropTool)->setText(qtr(Str::SecCrop).replace(u'&', QStringLiteral("&&")));   // "&" is not a mnemonic (its tip reads Crop & Rotate)
    // Task 10: the submenus' entries that are words (the ratios and percents read the same in both languages)
    static_assert(int(Str::GuideCentre) - int(Str::GuideThirds) + 2 == int(std::tuple_size_v<decltype(guide_actions_)>), "Off + the guides");
    guide_actions_[0]->setText(qtr(Str::OverlayOff));
    for (size_t i = 1; i < guide_actions_.size(); ++i)
        guide_actions_[i]->setText(qtr(Str(int(Str::GuideThirds) + int(i) - 1)));
    aspect_actions_[0]->setText(qtr(Str::OverlayOff));
    for (size_t i = 0; i < colour_actions_.size(); ++i) colour_actions_[i]->setText(qtr(Str(int(Str::ColourWhite) + int(i))));
    surround_menu_->setTitle(qtr(Str::MenuSurround));
    static_assert(int(Str::SurroundLightGray) - int(Str::SurroundBlack) == int(Surround::LightGray), "Surround order");
    for (size_t i = 0; i < surround_actions_.size(); ++i)
        surround_actions_[i]->setText(qtr(Str(int(Str::SurroundBlack) + int(i))));
    action(Act::GamutOklch)->setToolTip(qtr(Str::GamutOklchTip));   // plan 29 task 3 (decision 7): what each choice does, shown by the menu
    action(Act::GamutCam16)->setToolTip(qtr(Str::GamutCam16Tip));
    action(Act::AiControl)->setToolTip(qtr(Str::AiControlTip));   // plan 33 task 4
    action(Act::WithoutFilm)->setText(qtr(Str::ActWithoutFilm) + QStringLiteral("\t\\"));   // held, not a shortcut
    action(Act::WithoutFilm)->setToolTip(qtr(Str::ActWithoutFilm) + QStringLiteral(" (\\)"));   // the top bar's button
    action(Act::Negative)->setToolTip(qtr(Str::ActNegative) + QStringLiteral(" (N)"));   // the top bar's button
    action(Act::Export)->setIconText(qtr(Str::ExportTitle));   // the Export pill's text
    for (const auto& [kind, act, name] : {std::tuple{ViewIcons::Grid, Act::Grid, Str::ActGrid}, std::tuple{ViewIcons::Loupe, Act::Loupe, Str::ActLoupe},
                                          std::tuple{ViewIcons::Compare, Act::Compare, Str::ActCompare}})   // plan 15b task 3: the icons' tooltips: name and key
        view_icons_->set_tip(kind, qtr(name) + QStringLiteral(" (") + action(act)->shortcut().toString(QKeySequence::NativeText) + QLatin1Char(')'));
    for (size_t i = 0; i < wipe_actions_.size(); ++i) {
        wipe_actions_[i]->setText(qtr(Str(int(Str::WipeHorizontal) + int(i))));
        wipe_icons_->set_tip(int(i), qtr(Str::ActImageWipe) + QStringLiteral(": ") + wipe_actions_[i]->text() + QStringLiteral(" (") +
                                         action(Act::ImageWipe)->shortcut().toString(QKeySequence::NativeText) + QLatin1Char(')'));
    }
    reset_action_->setIconText(qtr(Str::ResetPhoto));   // the Reset button's
    for (const auto& [menu, title] : menus_) menu->setTitle(qtr(title));
    standard_limit_name_->setText(qtr(Str::SettingsStandardLimit));   // plan 22c
    {   // plan 14b task 7: the Filter menu's entries (their words are the Photo menu's, so they read alike)
        const FilterActions& fa = filter_actions_;
        static constexpr Str kFlagText[] = {Str::ActFlagPick, Str::ActFlagNone, Str::ActFlagReject};
        static constexpr Str kOpText[] = {Str::FilterAtLeast, Str::FilterAtMost, Str::FilterEqual};
        for (size_t i = 0; i < 3; ++i) fa.flag[i]->setText(qtr(kFlagText[i]));
        for (size_t i = 0; i < 3; ++i) fa.op[i]->setText(qtr(kOpText[i]));
        for (size_t k = 0; k < 6; ++k) fa.stars[k]->setText(qtr(Str(int(Str::ActRating0) + int(k))));
        for (size_t i = 0; i < 6; ++i) fa.label[i]->setText(qtr(Str(int(Str::ActLabelRed) + int(i))));
        fa.edited[0]->setText(qtr(Str::FilterEdited));
        fa.edited[1]->setText(qtr(Str::FilterUnedited));
        fa.enable->setText(qtr(Str::ActFilterEnable));
        fa.lock->setText(qtr(Str::ActFilterLock));
        fa.clear->setText(qtr(Str::ActFilterClear));
    }
    if (auto* name = qobject_cast<QLabel*>(menuBar()->cornerWidget(Qt::TopLeftCorner)))
        name->setText(qtr(Str::ProjectLabel));   // P9-R25
    show_recent();   // RecentEmpty in the new language
    show_recent_catalogs();
    nav_head_->retranslate();
    presets_head_->retranslate();
    sort_menu_->setTitle(qtr(Str::MenuSort));   // plan 14c task 5
    show_grid_header();   // plan 14c task 6: its count and sort box in the new language
    info_panel_->update();   // plan 14c task 7: its title and labels
    metadata_shown_.reset();   // plan 25 task 4: the boxes' hints and names in the new language (show_info below, through set_panels)
    meta_panel_->retranslate();
    for (size_t i = 0; i < sort_actions_.size(); ++i) sort_actions_[i]->setText(qtr(Str(int(Str::ActSortName) + int(i))));
    apply_preset_menu_->setTitle(qtr(Str::MenuApplyPreset));
    save_preset_action_->setText(qtr(Str::ActSaveAsPreset));
    more_action_->setText(qtr(Str::ActMore));   // the ⋯ button's tool tip and accessible name
    preset_add_->setToolTip(qtr(Str::ActSaveAsPreset));
    show_presets();   // "No presets" and the menu's one line in the new language
    collections_head_->retranslate();   // plan 14c task 3
    new_collection_action_->setText(qtr(Str::ActNewCollection));
    new_smart_action_->setText(qtr(Str::SmartNew));
    add_to_collection_menu_->setTitle(qtr(Str::MenuAddToCollection));
    remove_from_collection_action_->setText(qtr(Str::ActRemoveFromCollection));
    collection_add_->setToolTip(qtr(Str::ActAddCollectionTip));
    show_collections();
    history_head_->retranslate();
    align_view_buttons();
    scope_card_->retranslate();
    panel_->retranslate();
    show_history();   // the step names in the new language
    show_strip_head();
    show_filter_notice();   // plan 14b: its words in the new language
    filmstrip_->update();   // ThumbNoPreview
    grid_->update();
    action(language() == Lang::Ko ? Act::LangKo : Act::LangEn)->setChecked(true);
    if (status_id_) set_status(*status_id_);
    InfoSentence s = info_->sentence();   // the sentence's words in the new language
    if (!s.state.empty()) s.state = state_text(s.busy);
    info_->set_sentence(s);
    show_stocks();
    update_title();
}

// Task 5 re-review: the zoom menu's arrow (spec item 154) ends kHeaderPad inside the column, at the picture's right edge, as the
// chevron starts kHeaderPad in: the room beside the arrow in its button comes off the header's right margin.
void MainWindow::align_view_buttons() {
    const double pad = (zoom_arrow_->sizeHint().width() - ArrowButton::kInk) / 2.0;
    nav_head_row_->setContentsMargins(0, 0, kHeaderPad - int(std::lround(pad)), 0);
}

void MainWindow::set_ui_language(Lang lang) {
    set_language(lang);
    config_language = lang;
    retranslate();
    send_overlay();   // P8-R29 lists a language change (no line of the overlay is translated today)
    save_config();
}

void MainWindow::set_theme(ThemeName t) {
    style::set_theme(t);
    panel_->restyle();   // its names hold a palette of their own (P8-R26)
    colour_menu_bar(menuBar());   // so does the menu bar (P9-R25)
    action(t == ThemeName::LightGray ? Act::ThemeLightGray : Act::ThemeDarkGray)->setChecked(true);
    show_view_buttons();   // pre-flight F34: without the GPU, send_canvas_card returns before post_view
    send_canvas_card();
    save_config();   // fix round 1 (code review C2): at once, as a language change, so a crash cannot lose it
}

void MainWindow::follow_monitor() {
    guarded(*this, [this] {
        UiMonitor k{display::monitor_info(uintptr_t(winId())), {}};
        std::error_code ec;
        if (!k.info.profile.empty()) k.time = std::filesystem::last_write_time(k.info.profile, ec);
        if (ui_monitor_ == k) return;
        ui_monitor_ = k;
        // Fix round 1 (M3): the UI matrix and the LUT fail apart; each failure leaves its own none and the info line says
        // why, the other kept.
        const auto problem = [this](const std::exception& e) {
            set_status(std::wstring(app::tr(Str::ErrorMonitorProfile)) + widen(e.what()));
        };
        std::optional<Mat3> primaries;
        std::shared_ptr<const display::DisplayLut> lut;
        if (k.info.mode == display::ColorMode::Sdr && !k.info.profile.empty()) {
            try {
                std::ifstream in(k.info.profile, std::ios::binary);
                if (!in) throw std::runtime_error("cannot read " + narrow(k.info.profile.filename().wstring()));
                const std::vector<uint8_t> icc((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                primaries = display::icc_primaries(icc);
                if (primaries) display::ui_matrix(*primaries);   // a singular one throws here, not in set_ui_monitor
            } catch (const std::exception& e) {
                primaries.reset();
                problem(e);
            }
            try {
                lut = std::make_shared<const display::DisplayLut>(display::build_display_lut(k.info.profile));
            } catch (const std::exception& e) {   // a profile mscms cannot open
                problem(e);
            }
        }
        style::set_ui_monitor(primaries);   // cannot throw now: the matrix was made above
        if (marks_ != ViewMarks{}) send_marks();   // P11-R13: the marks' colours go through it too
        filmstrip_->set_lut(lut);
        grid_->set_lut(lut);   // P9-R15 (Task 7b review M4)
        compare_->set_lut(lut);   // plan 15b task 3
        compare_slots_ = {};      // F6: the pictures are made again with the new monitor's LUT (the old ones stay until they land)
        schedule_compare();
        panel_->restyle();
        colour_menu_bar(menuBar());
        show_view_buttons();
        send_canvas_card();
        scope_card_->refresh_wave();
        for (QWidget* x : QApplication::allWidgets()) x->update();
    });
}

void MainWindow::set_surround(Surround s) {
    set_surround(style::current_theme(), s);
    save_config();   // fix round 1 (I1): at once, as a theme or language change, so a crash cannot lose it
}

void MainWindow::set_surround(ThemeName t, Surround s) {
    surround_[size_t(t)] = s;
    if (t == style::current_theme()) send_canvas_card();
}

Surround MainWindow::surround() const { return surround(style::current_theme()); }

void MainWindow::save_config() {
    read_ai_catalogs();
    write_config();
}

void MainWindow::write_config() {
    if (config_path.empty()) return;
    saved_grid_cell_ = grid_cell_;   // plan 14c task 6: written below
    keep_network_places();
    try {
        // P9-R26: before the window first shows (the start catalog), the geometry app.json had
        const std::string geometry = isVisible() ? saveGeometry().toBase64().toStdString() : config_geometry;
        save_app_config(config_path,
                        AppConfig{config_language, geometry, left_on_, right_on_, scope_card_->scope(),
                                  scope_card_->wave_mode(), scope_card_->wave_scale(), style::current_theme(),
                                  surround(ThemeName::DarkGray), surround(ThemeName::LightGray), click_zoom_,
                                  info_overlay_, right_width(), scope_card_->plot_height(),
                                  carry_settings_, catalog_ ? catalog_->dir() : std::filesystem::path(),
                                  recent_catalogs_, !strip_card_->isHidden(),
                                  auto_exposure_, marks_.guide, marks_.turn, marks_.cells, marks_.aspect,
                                  marks_.aspect_opacity, marks_.guide_rgb, marks_.guide_opacity, copy_mask_, grid_cell_, grid_->masonry(), lut_last_.spec.size, lut_last_.spec.input_space,
                                  lut_last_.spec.output_space, export_settings_, crop_aspect_, crop_lock_, crop_cw_, crop_ch_,
                                  export_watermark_, last_photos_, confirm_remove_, presets_height_, standard_limit_gib_, mask_overlay_pref_,
                                  brush_sets(), import_, ai_control_saved_, network_places_, ai_all_catalogs_, ai_catalogs_});
        ai_control_unsaved_ = ai_catalogs_unsaved_ = false;
    } catch (const std::exception& e) {
        set_status(std::wstring(app::tr(Str::ErrorConfigSave)) + widen(e.what()));
    }
}

void MainWindow::set_mode(Mode m, bool develop) {
    if (develop && m == Mode::Loupe) m = Mode::Develop;
    develop_ = develop || m == Mode::Develop;
    end_preset_preview();
    if (m != Mode::Develop) end_crop(true);   // plan 15c (P15c-R7): crop mode is Develop's
    if (m != Mode::Develop) end_guide(true);   // plan 21 task 5: so is the Guided tool
    if (m != Mode::Develop) end_mask(true);    // plan 24 task 8: and Masking mode
    if (m != Mode::Develop) set_wb_pick(false);   // plan 16 task 6: so is the white balance eyedropper
    if (m != Mode::Develop && panel_ && panel_->point_color()->picking()) {   // and Point Color's
        panel_->point_color()->set_picking(false);
        canvas_->set_picking(false);
    }
    const Mode before = mode_;
    mode_ = m;
    if (!develop_) library_ = m;
    action(m == Mode::Grid ? Act::Grid : m == Mode::Loupe ? Act::Loupe : m == Mode::Compare ? Act::Compare : Act::Develop)->setChecked(true);
    action(Act::Library)->setChecked(!develop_);
    for (const Act a : {Act::RowUp, Act::RowDown}) action(a)->setEnabled(m == Mode::Grid);
    canvas_->setVisible(m == Mode::Loupe || m == Mode::Develop);
    grid_box_->setVisible(m == Mode::Grid);
    compare_box_->setVisible(m == Mode::Compare);   // plan 15b task 3: a view state, never a History step
    if (m != Mode::Compare) filmstrip_->on_drag = nullptr;
    else filmstrip_->on_drag = [this](size_t pressed) { guarded(*this, [&] { start_drag(pressed, filmstrip_); }); };
    show_wipe();   // and the room a notice leaves for the icons
    view_icons_->set_current(m == Mode::Grid      ? std::optional(ViewIcons::Grid)
                             : m == Mode::Compare ? std::optional(ViewIcons::Compare)
                                                  : std::optional(ViewIcons::Loupe));
    if (m == Mode::Compare && before != Mode::Compare) {
        for (auto& sl : compare_slots_)
            if (sl.state == CompareSlot::State::Failed) sl = {};   // F5: a failed decode is tried again
    }
    schedule_compare();
    set_panels(left_on_, right_on_);
    if (const bool hidden = isMinimized() || m == Mode::Grid || m == Mode::Compare; hidden != view_.minimised) {
        view_.minimised = hidden;   // D7: the GPU thread presents nothing in the grid either
        post_view();                // and draws the canvas again when it shows again
    }
    want_thumbs();
    show_history();   // Grid: Undo / Redo follow the library steps (P14-R4)
}

void MainWindow::set_panels(bool left, bool right) {
    left_on_ = left, right_on_ = right;
    action(Act::LeftPanel)->setChecked(left);
    action(Act::RightPanel)->setChecked(right);
    left_->setVisible(left);
    right_->setVisible(right && develop_);
    info_panel_->setVisible(right && !develop_);
    meta_card_->setVisible(right && !develop_);
    show_info();
    send_scope();   // P8-R15: nothing is counted while the right card is hidden
}

void MainWindow::set_scope(ScopeKind k, WaveMode m, WaveScale s) {
    scope_card_->set_scope(k, m);
    scope_card_->set_wave_scale(s);
    send_scope();
}

// P8-R15. isHidden, not isVisible: before the window is first shown nothing is visible, yet the card will be.
void MainWindow::send_scope() {
    if (!render_) return;
    const display::ScopePass p = !right_->isHidden() && !scope_card_->folded()
                                     ? scope_pass(scope_card_->scope(), scope_card_->wave_mode())
                                     : display::ScopePass::None;
    render_->set_scope(p);
    if (std::exchange(scope_sent_, p) != p) post_view();
}

void MainWindow::choose_folder() {
    const QString dir = QFileDialog::getExistingDirectory(this, qtr(Str::OpenFolderTitle));
    if (!dir.isEmpty()) open_folder(std::filesystem::path(dir.toStdWString()));
}

void MainWindow::choose_photo() {
    const QString filter = qtr(Str::FilterPhotos) + QStringLiteral(" (") + QString::fromStdWString(photo_patterns()) +
                           QStringLiteral(");;") + qtr(Str::FilterAll) + QStringLiteral(" (*)");
    std::vector<std::filesystem::path> files;
    for (const QString& f : QFileDialog::getOpenFileNames(this, qtr(Str::OpenTitle), QString(), filter))
        files.emplace_back(f.toStdWString());
    if (!files.empty()) open_files(files);
}

std::unique_ptr<QMessageBox> MainWindow::about_box() {
    auto box = std::make_unique<QMessageBox>(QMessageBox::NoIcon, qtr(Str::ActAbout), qtr(Str::AboutText),
                                             QMessageBox::NoButton, this);
    box->addButton(qtr(Str::Ok), QMessageBox::AcceptRole);   // not QMessageBox::Ok: Qt's text is English only
    return box;
}

void MainWindow::about() { about_box()->exec(); }

std::unique_ptr<QMessageBox> error_box(const QString& text, QWidget* parent) {
    auto box = std::make_unique<QMessageBox>(QMessageBox::Critical, qtr(Str::AppName), text, QMessageBox::NoButton,
                                             parent);
    box->setTextFormat(Qt::PlainText);
    box->addButton(qtr(Str::Ok), QMessageBox::AcceptRole);
    return box;
}

void MainWindow::dragEnterEvent(QDragEnterEvent* e) {
    if (!dropped_paths(e->mimeData()).empty()) e->acceptProposedAction();
}

void MainWindow::dropEvent(QDropEvent* e) {
    const std::vector<std::filesystem::path> paths = dropped_paths(e->mimeData());
    if (paths.empty()) return;
    e->acceptProposedAction();
    guarded(*this, [&] { open_drop(paths); });
}

void MainWindow::open_drop(const std::vector<std::filesystem::path>& paths) {
    if (reject_while_busy()) return;   // plan 14b: nothing changes while the worker runs
    for (const std::filesystem::path& p : paths)
        if (std::error_code ec; std::filesystem::is_directory(p, ec)) return open_folder(p);
    open_files(paths);
}

namespace {
// A source's name: the folder's own name; a drive's root has none, so its path ("D:\").
std::wstring folder_name(const std::filesystem::path& dir) {
    return dir.has_filename() ? dir.filename().wstring() : dir.wstring();
}

// plan 14b task 7: the key a folder's filter is remembered under: its path lower-cased (Windows' file names), stable across runs
std::string filter_source_key(const std::filesystem::path& dir) {
    return narrow(QString::fromStdWString(dir.wstring()).toLower().toStdWString());
}

// P9-R6: a folder's one shape, normal_path with no '\' at the end ("D:\a\" is "D:\a"); throws as normal_path.
std::filesystem::path folder_path(const std::filesystem::path& dir) {
    std::filesystem::path d = normal_path(dir);
    if (!d.has_filename() && d.has_relative_path()) d = d.parent_path();
    return d;
}

// Two folder_paths name the same folder when they differ only in case (Windows' file names).
bool same_folder(const std::filesystem::path& a, const std::filesystem::path& b) {
    return QString::fromStdWString(a.wstring()).compare(QString::fromStdWString(b.wstring()), Qt::CaseInsensitive) ==
           0;
}

// A recent list (folders, P9-R6; catalogs, P9-R26; both kRecentFolders = kRecentCatalogs long): d on top, once.
void push_recent(std::vector<std::filesystem::path>& list, const std::filesystem::path& d) {
    std::erase_if(list, [&](const std::filesystem::path& p) { return same_folder(p, d); });
    list.insert(list.begin(), d);
    if (list.size() > kRecentFolders) list.resize(kRecentFolders);
}

// A restored recent list in one shape: each folder_path'd, once whatever its case, at most kRecentFolders; an empty
// path or one Windows cannot make absolute left out.
std::vector<std::filesystem::path> recent_list(const std::vector<std::filesystem::path>& v) {
    std::vector<std::filesystem::path> list;
    for (const std::filesystem::path& p : v) {
        if (p.empty() || list.size() == kRecentFolders) continue;
        std::filesystem::path d;
        try {
            d = folder_path(p);
        } catch (const std::exception&) {
            continue;
        }
        if (std::none_of(list.begin(), list.end(), [&](const auto& r) { return same_folder(r, d); }))
            list.push_back(std::move(d));
    }
    return list;
}
static_assert(kRecentFolders == kRecentCatalogs, "one length for both recent lists");

// A recent submenu made again from `list`: `empty`, disabled, for none; else each path ('&' doubled), chosen: open(it).
// The old entries are removed and deleted later: the one being chosen may be the one whose open made the list again.
void fill_recent(QMenu* menu, const std::vector<std::filesystem::path>& list, Str empty,
                 const std::function<void(const std::filesystem::path&)>& open) {
    for (QAction* a : menu->actions()) {
        menu->removeAction(a);
        a->deleteLater();
    }
    if (list.empty()) menu->addAction(qtr(empty))->setEnabled(false);
    for (const std::filesystem::path& p : list) {
        QAction* a = menu->addAction(QString::fromStdWString(p.wstring()).replace(u'&', QStringLiteral("&&")));
        QObject::connect(a, &QAction::triggered, menu, [open, p] { open(p); });
    }
}

// ErrorEditsSave + EditStore::on_error's text, its kEditsOtherWindow end in the language shown (Task 8)
std::wstring edits_error_text(std::wstring why) {
    if (why.ends_with(kEditsOtherWindow))
        why.replace(why.size() - kEditsOtherWindow.size(), kEditsOtherWindow.size(), app::tr(Str::EditsOtherWindow));
    return std::wstring(app::tr(Str::ErrorEditsSave)) + why;
}

// "1 photo", "3 photos" (the strip head's texts: the Korean one needs no plural)
QString photos_text(size_t n) { return QString::fromStdWString(photos_phrase(n)); }

// plan 16: "1 virtual copy", "3 virtual copies"
QString copies_text(size_t n) { return qtr(n == 1 ? Str::VirtualCopy1 : Str::VirtualCopies).arg(QString::number(n)); }

// The photo's identity is its file and its copy number (PhotoRef::operator== also holds the size and time, which a refreshed list may not share)
bool same_photo_id(const PhotoRef& a, const PhotoRef& b) { return a.path == b.path && a.copy == b.copy; }
}  // namespace

void MainWindow::open_folder(const std::filesystem::path& dir) {
    if (reject_while_busy()) return;   // plan 14b: nothing changes while the worker runs
    const std::filesystem::path d = folder_path(dir);
    std::vector<PhotoRef> photos;
    try {
        photos = list_folder(d);
    } catch (const std::exception&) {   // missing or not listable
        return set_status(std::wstring(app::tr(Str::ErrorFolder)) + d.wstring());
    }
    if (photos.empty()) return set_status(Str::StatusNoPhotos);
    push_recent(recent_, d);
    show_recent();
    folder_dir_ = d;   // plan 14c task 3: the Collections section's folder row
    std::wstring recent_problem;
    if (catalog_) {   // P9-R26: into the open catalog at once, before the photos (a window closed while their records follow keeps the folder here)
        try {
            catalog_->set_recent_folders(recent_);
        } catch (const std::exception& e) {
            recent_problem = std::wstring(app::tr(Str::ErrorCatalogSave)) + widen(e.what());
        }
    }
    add_to_catalog_then(photos, [this, d, recent_problem](Added added) {   // P14-R5
        std::vector<PhotoRef> photos = std::move(added.photos);
        if (catalog_) photos = with_copies(std::move(photos), catalog_->photos());   // plan 16 (P16-R3): the catalog's copies of these photos, after their masters
        set_source({folder_name(d), std::move(photos)}, 0, false, filter_source_key(d));
        if (!added.problem.empty()) set_status(added.problem);   // after the open, whose info line would hide it
        if (!recent_problem.empty()) set_status(recent_problem);   // here too (Task 4 fix round 1)
    });
}

void MainWindow::open_files(const std::vector<std::filesystem::path>& files) {
    if (reject_while_busy()) return;   // plan 14b: nothing changes while the worker runs
    std::vector<PhotoRef> photos = list_files(files);
    if (photos.empty()) return set_status(Str::StatusNoPhotos);
    add_to_catalog_then(photos, [this](Added added) {   // P14-R5
        std::vector<PhotoRef> photos = std::move(added.photos);
        if (catalog_) photos = with_copies(std::move(photos), catalog_->photos());   // plan 16 (P16-R3)
        const std::string key = filter_source_key(photos.front().path.parent_path());
        set_source({folder_name(photos.front().path.parent_path()), std::move(photos)}, 0, false, key);
        if (!added.problem.empty()) set_status(added.problem);
    });
}

// The masters that stay with the list (FollowResult::stays) get the list's values back
static void keep_listed(std::vector<PhotoRef>& photos, const std::vector<PhotoRef>& kept) {
    if (kept.empty()) return;
    std::unordered_map<std::wstring, const PhotoRef*> stays;
    for (const PhotoRef& old : kept) stays.emplace(wide(old.path), &old);
    for (PhotoRef& p : photos)
        if (const auto it = stays.find(wide(p.path)); it != stays.end() && p.copy == 0) p = *it->second;
}

void MainWindow::add_to_list(Catalog& list, Added& a, const std::vector<PhotoRef>& stays) {
    std::vector<PhotoRef> go;
    if (!stays.empty()) {   // left out: a master in the list gives its values to its copies (Catalog::add_photos), and a copy that stays has to keep its own
        std::unordered_set<std::wstring> kept;
        for (const PhotoRef& p : stays) kept.insert(wide(p.path));
        std::ranges::copy_if(a.photos, std::back_inserter(go), [&](const PhotoRef& p) { return !kept.contains(wide(p.path)); });
    }
    try {
        a.fresh = list.add_photos(stays.empty() ? a.photos : go);
    } catch (const std::exception& e) {   // the memory list has them all the same
        a.problem = std::wstring(app::tr(Str::ErrorCatalogSave)) + widen(e.what());
    }
}

// Inline whatever the count. The two callers that need the answer at once (New Collection, Add to Collection) give photos of the shown source with the values
// the source has, not the disk's: a file changed since is not seen here. What follows is a photo the list has with other values than the source's master
// (a copy an undo brought back): few.
MainWindow::Added MainWindow::add_to_catalog(const std::vector<PhotoRef>& photos, bool follow) {
    Added a;
    a.photos = photos;
    if (!catalog_ || relink_stuck_) return a;   // stuck: the callers refuse before this; neither a record nor the list moves
    FollowResult f;
    if (edits_ && follow) {
        f = follow_files(photos, a.problem);
        keep_listed(a.photos, f.stays);
        if (f.changed) forget_changed();
    }
    add_to_list(*catalog_, a, f.stays);
    if (f.changed) source_follows(photos, f.stays);
    if (batch_) sync_originals();   // plan 31: a run never writes over a photo that came in while it goes
    return a;
}

// As refresh_listed: the shown source's photos of these files take the files' values, else a copy whose record moved is looked for under its old key and shown
// as not edited. The order stays, so the current photo, the selection and the scroll do too.
void MainWindow::source_follows(const std::vector<PhotoRef>& now, const std::vector<PhotoRef>& stays) {
    std::unordered_map<std::wstring, const PhotoRef*> to;
    for (const PhotoRef& p : now)
        if (p.copy == 0) to.emplace(wide(p.path), &p);
    for (const PhotoRef& p : stays) to.erase(wide(p.path));
    bool any = false;
    for (std::vector<PhotoRef>* list : {&source_.photos, &all_photos_, &source_base_})
        for (PhotoRef& p : *list)
            if (const auto it = to.find(wide(p.path)); it != to.end() && (p.size != it->second->size || p.mtime_ms != it->second->mtime_ms))
                p.size = it->second->size, p.mtime_ms = it->second->mtime_ms, any = true;
    if (!any) return;
    const Selection picked = filmstrip_->selection();
    for (ThumbStrip* strip : {filmstrip_, grid_}) {
        const int scroll = strip->scroll();
        strip->set_photos(source_.photos);
        strip->scroll_bar()->setValue(scroll);
        if (!photo_.empty()) strip->set_current(current_);
        strip->selection() = picked;
        strip->update();
    }
}

void MainWindow::forget_changed() {
    if (edited_marks_) edited_marks_->clear();   // a file that is as it was before has a key read earlier: read again
    index_ahead_empty_ = {};
}

void MainWindow::add_to_catalog_then(const std::vector<PhotoRef>& photos, std::function<void(Added)> then) {
    const size_t changed = catalog_ && edits_ && !relink_stuck_ ? changed_photos(photos, catalog_->photos()) : 0;
    if (changed) {   // plan 31: an export that is running never writes over one of them, from now on: they are in the list only when their records are through
        coming_ = photos;
        sync_originals();
    }
    if (changed <= kFollowInline) {
        Added added = add_to_catalog(photos, changed > 0);
        coming_.clear();
        return then(std::move(added));
    }
    stop_index_ahead();   // R19, as run_relink
    const auto here = [this](const PhotoRef& p) { return p.path == ref_.path; };
    const bool open = !photo_.empty() && std::ranges::any_of(photos, here);
    save_open_for_move(open);   // the worker's first rekey flushes it
    relinking_ = true;
    stop_following_ = false;
    // As run_relink (C1): the worker has copies of the journal and the list, moved back on this thread; the EditStore locks itself
    struct Run {
        Added added;
        FollowResult followed;
        std::unique_ptr<Catalog> list;
        std::unique_ptr<LibraryJournal> journal;
    };
    auto run = std::make_shared<Run>();
    run->added.photos = photos;
    run->list = catalog_->list_copy();
    run->journal = std::make_unique<LibraryJournal>(*journal_);
    const Catalog* const run_catalog = catalog_.get();
    const auto after = [this, photos, run, run_catalog, then = std::move(then)] {
        relinking_ = false;
        coming_.clear();
        if (catalog_.get() != run_catalog) return;   // closed: the disk holds the result
        *journal_ = std::move(*run->journal);
        catalog_->adopt_list(std::move(*run->list));
        files_followed(run->followed, photos, run->added.problem);
        forget_changed();
        if (!photo_.empty()) save_record(false);   // a metering that came meanwhile was not saved (use_ae), whatever photo is open
        if (batch_) sync_originals();
        then(std::move(run->added));
    };
    busy_work_ = Str::WorkChecking;
    worker_->submit(
        [this, photos, run](RecordAccess& acc) {
            run->followed = follow_changed_files(photos, run->list->photos(), *edits_, run->journal.get(), [&](size_t n) {
                if (stop_following_) return false;
                while (n--) acc.load({});   // the progress counts the reads
                return true;
            });
            keep_listed(run->added.photos, run->followed.stays);
            add_to_list(*run->list, run->added, run->followed.stays);
            return GroupResult{};
        },
        RecordAccess{[](const PhotoRef&) { return std::optional<PhotoRecord>{}; }, [](PhotoRecord) {}}, changed, [this, after](GroupResult) { records_moved(after); }, this);
    busy_timer_.start();
    show_busy();
}

void MainWindow::show_listed(const std::filesystem::path& focus, const std::optional<PhotoRef>& open) {
    Source s{catalog_->name(), catalog_->photos()};
    size_t at = 0;
    bool exact = false;
    for (size_t i = 0; i < s.photos.size(); ++i)
        if (open && same_folder(s.photos[i].path, open->path) && s.photos[i].copy == open->copy) {   // the open copy itself
            at = i;
            exact = true;
            break;
        }
    for (size_t i = 0; i < s.photos.size() && !exact; ++i)
        if (!focus.empty() && same_folder(s.photos[i].path, focus)) {   // paths differ only in case on Windows
            at = i;
            break;
        }
    set_source(std::move(s), at, true, std::string(kCatalogSourceKey));
}

void MainWindow::show_catalog_photos() {
    if (!catalog_ || catalog_->photos().empty()) return set_status(Str::StatusNoPhotos);
    show_listed(photo_, photo_.empty() ? std::nullopt : std::optional<PhotoRef>(ref_));
}

// P14-R5: the folder's photos into the list, the list as the source with the first imported photo open
void MainWindow::import_folder(const std::filesystem::path& dir) {
    if (reject_while_busy()) return;   // plan 14b: nothing changes while the worker runs
    if (!catalog_) return open_folder(dir);
    const std::filesystem::path d = folder_path(dir);
    std::vector<PhotoRef> photos;
    try {
        photos = list_folder(d);
    } catch (const std::exception&) {   // missing or not listable
        return set_status(std::wstring(app::tr(Str::ErrorFolder)) + d.wstring());
    }
    import_photos(photos);
}

void MainWindow::import_files(const std::vector<std::filesystem::path>& files) {
    if (reject_while_busy()) return;   // plan 14b: nothing changes while the worker runs
    if (!catalog_) return open_files(files);
    import_photos(list_files(files));
}

void MainWindow::import_photos(const std::vector<PhotoRef>& photos) {
    if (reject_while_busy()) return;   // plan 14b: nothing changes while the worker runs
    if (photos.empty()) return set_status(Str::StatusNoPhotos);
    add_to_catalog_then(photos, [this](Added added) {
        sync_originals();
        show_listed(added.photos.front().path);
        if (!added.problem.empty()) return set_status(added.problem);   // not "0 new": the error only
        set_status(qtr(Str::StatusImported)
                       .arg(qulonglong(added.fresh))
                       .arg(qulonglong(added.photos.size() - std::min(added.fresh, added.photos.size())))
                       .toStdWString());
    });
}

void MainWindow::open_photo(const std::filesystem::path& path) {
    if (reject_while_busy(false)) return;   // plan 14b: nothing changes while the worker runs
    PhotoRef p = photo_ref(path);
    const std::string key = filter_source_key(p.path.parent_path());
    set_source({folder_name(p.path.parent_path()), {std::move(p)}}, 0, false, key);
}

void MainWindow::set_source(Source s, size_t at, bool listed, std::string key, std::optional<SmartRules> base) {
    if (reject_while_busy(false)) return;   // plan 14b
    if (grid_head_) grid_head_->commit_search();   // plan 26 (Review Focus 2): a text typed and not committed yet is the filter of the source it was typed in
    source_ = std::move(s);
    base_ = std::move(base);   // plan 26 (P26-R10): the smart collection's rules, applied before the filter
    collection_id_ = 0;   // plan 14c task 3: show_collection sets it again after this
    sync_originals();   // T6-R1: the export asks the new list
    source_base_ = source_.photos;   // plan 14c task 5: the source's own order; all_photos_ is it sorted
    listed_ = listed;
    current_ = 0;   // final review M1: the old index may be past the new source's end, if show_index throws
    // P14b-R11: this source's remembered filter (the one on now while Lock Filter is on). The photo to open stays in the list
    // although the filter does not show it: the info of a source just opened is not read yet, so nothing matches yet.
    filter_key_ = std::move(key);
    filter_ = filters_.for_source(filter_key_, filter_);
    sort_ = sort_book_.for_source(filter_key_);   // plan 14c task 5: this source's remembered sort
    const bool wait = index_missing();   // a sort by time waits for the index: the source's own order until the readers are through
    // plan 14b task 7: the whole source; source_.photos below is what the filter shows of it
    all_photos_ = wait ? source_base_ : ordered_photos();
    const std::optional<PhotoRef> open_first = at < source_base_.size() ? std::optional<PhotoRef>(source_base_[at]) : std::nullopt;
    filter_timer_.stop();
    filter_result_ = run_filter(open_first);
    source_.photos.clear();
    for (const size_t i : filter_result_.indices) source_.photos.push_back(all_photos_[i]);
    size_t first = 0;   // `at`'s number in the list
    if (open_first)
        for (size_t i = 0; i < source_.photos.size(); ++i)
            if (same_photo_id(source_.photos[i], *open_first)) first = i;
    filmstrip_->set_photos(source_.photos);
    grid_->set_photos(source_.photos);
    show_filter_menu();
    show_filter_notice();
    if (edited_marks_) edited_marks_->want_all(all_photos_);   // P14b-R12: after the cells in view, the whole source's info in the background
    show_index(first < source_.photos.size() ? first : 0);
    show_collections();   // plan 14c task 3: the current row
    show_sort_menu();
    if (wait) start_index();
}

// P14b-R11, R12: filter_indices over the whole source; a photo whose record is not read yet counts as the defaults (known false)
FilterResult MainWindow::run_filter(const std::optional<PhotoRef>& keep) {
    return filter_indices(all_photos_, filter_, [this](const PhotoRef& p) { return photo_state(p, /*with_index=*/false); }, keep, base_ ? &*base_ : nullptr, today_days());
}

// plan 26 (P26-R13): the marks' state as before, with the photo's film (P26-R7); the search facts are made once per file and only while the filter has a text
// or keywords or a smart collection is shown; the folder-index entry when asked for or when the smart rules read it (a date, the camera, the lens)
PhotoState MainWindow::photo_state(const PhotoRef& p, bool with_index) {
    PhotoState s;   // no catalog, no index: nothing to wait for
    s.film = app_default_settings().film;
    if (const EditedMarks* marks = edited_marks_.get()) {
        const std::string key = photo_key(p);
        if (const std::optional<PhotoMeta> m = marks->meta(key)) s = PhotoState{*m, marks->get(key).value_or(false), true};
        else s = PhotoState{PhotoMeta{}, false, false};
        s.film = marks->film(key).value_or(app_default_settings().film);   // not read yet: the default (P14b-R12)
    }
    if ((filter_.active() && (!filter_.text.empty() || !filter_.keywords.empty())) || base_) {
        auto it = search_facts_.find(wide(p.path));
        if (it == search_facts_.end()) it = search_facts_.emplace(wide(p.path), search_facts(p.path, metadata_.get(p.path))).first;
        s.search = &it->second;   // map nodes do not move
    }
    if (with_index || (base_ && base_->needs_index())) s.index = index_->get(p);
    return s;
}

void MainWindow::drop_search_facts(const std::vector<PhotoRef>& files) {
    for (const PhotoRef& p : files) search_facts_.erase(wide(p.path));
    request_rebuild();
}

void MainWindow::find() {
    if (mode_ != Mode::Grid) set_mode(Mode::Grid);
    if (grid_head_) grid_head_->focus_search();
}

void MainWindow::filter_keyword(const std::wstring& kw, bool ctrl) {
    if (!catalog_ || reject_while_busy()) return;
    PhotoFilter f = filter_;
    if (ctrl) {   // the filter on now gains or loses it, the source stays
        const bool has = std::ranges::any_of(f.keywords, [&](const std::wstring& k) { return same_keyword(k, kw); });
        f.keywords = has ? remove_keywords(f.keywords, {kw}) : add_keywords(f.keywords, {kw});
        return set_filter(std::move(f));
    }
    if (filter_key_ != kCatalogSourceKey) {   // Lightroom's: All Photos, this keyword and nothing else
        show_catalog_photos();
        if (filter_key_ != kCatalogSourceKey) return;   // nothing listed, or refused
    }
    f = PhotoFilter{};
    f.keywords = add_keywords({}, {kw});
    set_filter(std::move(f));
}

void MainWindow::request_rebuild() {
    if ((filter_.active() || base_) && !filter_timer_.isActive()) filter_timer_.start();   // plan 26 (P26-R10): a shown smart collection follows the marks and the metadata too
}

void MainWindow::rebuild_filtered() {
    filter_timer_.stop();
    const std::optional<PhotoRef> keep = photo_.empty() ? std::nullopt : std::optional<PhotoRef>(ref_);   // the open photo stays
    filter_result_ = run_filter(keep);
    std::vector<PhotoRef> list;
    list.reserve(filter_result_.indices.size());
    for (const size_t i : filter_result_.indices) list.push_back(all_photos_[i]);
    if (list != source_.photos) {   // the same list: the strips are left as they are
        // the selection and the scroll are carried over (Lightroom keeps both when the result changes)
        const Selection picked = filmstrip_->selection();
        const CarriedSelection carried = carry_selection(source_.photos, list, picked.indices(), picked.anchor());
        const int strip_scroll = filmstrip_->scroll(), grid_scroll = grid_->scroll();
        source_.photos = std::move(list);
        current_ = 0;
        if (keep)
            for (size_t i = 0; i < source_.photos.size(); ++i)
                if (same_photo_id(source_.photos[i], *keep)) current_ = i;
        filmstrip_->set_photos(source_.photos, {}, strip_scroll);   // set_current below moves it only when the open photo is off screen
        grid_->set_photos(source_.photos, filmstrip_->keys(), grid_scroll);
        if (keep && !source_.photos.empty()) {
            filmstrip_->set_current(current_);
            grid_->set_current(current_);
        }
        Selection now;
        now.restore(carried.indices, carried.anchor);
        filmstrip_->selection() = now;
        grid_->selection() = now;
        filmstrip_->update();
        grid_->update();
    }
    show_filter_notice();
    show_strip_head();
}

// ---- plan 14c task 5: the sort and the folder index ----

std::unique_ptr<FolderIndex> MainWindow::make_index(const std::filesystem::path& dir) {
    auto index = std::make_unique<FolderIndex>(dir, index_reader);
    info_asked_.reset();   // the photo asks this index again
    const uint64_t serial = ++index_serial_;
    // on a reader thread: only posted to this window (a done of an index already replaced is dropped)
    index->on_done = [this, serial] {
        QMetaObject::invokeMethod(
            this,
            [this, serial] {
                guarded(*this, [&] {
                    if (serial != index_serial_) return;
                    // the sort's wait ends with its own job's done only: a late done of the one-photo want the Info section made
                    // (posted before the sort's want replaced it) finds the readers busy again, and busy() is false by the time a done is posted
                    if (index_busy_) {
                        if (!index_->busy()) index_done();
                    } else {
                        index_ahead_ended();   // plan 28 (R19): the idle batch, when it was one, ends (its photos are tried)
                        show_info();   // the photo's entry has been read
                    }
                });
            },
            Qt::QueuedConnection);
    };
    return index;
}

std::vector<PhotoRef> MainWindow::ordered_photos() const {
    return sorted_photos(source_base_, sort_, [this](const PhotoRef& p) {
        const std::optional<IndexEntry> e = index_->get(p);
        return e ? e->taken_ms() : int64_t(-1);
    });
}

bool MainWindow::index_missing() const {
    return (sort_.key == SortKey::Time || (base_ && base_->needs_index())) && std::ranges::any_of(source_base_, [this](const PhotoRef& p) { return !index_->get(p); });
}

void MainWindow::start_index() {
    drop_index_ahead();   // I2: this want replaces an idle batch; its watch must not cancel the foreground read
    index_busy_ = true;
    index_->want(source_base_, true);   // foreground: the user waits for it
    busy_timer_.start();
    show_busy();
}

void MainWindow::index_done() {
    index_busy_ = false;
    show_busy();   // the bar goes (a photo that cannot be read has no time and is last: nothing more to wait for)
    apply_sort();
    show_info();
}

void MainWindow::apply_sort() {
    all_photos_ = ordered_photos();
    rebuild_filtered();
}

void MainWindow::set_sort(SortSpec s) {
    if (reject_while_busy() || s == sort_) return show_sort_menu();   // the check of a refused or same choice goes back
    sort_ = s;
    if (!filter_key_.empty()) sort_book_.remember(filter_key_, sort_);
    save_view();
    show_sort_menu();
    if (index_missing()) start_index();
    else apply_sort();
}

void MainWindow::save_view() {
    if (!catalog_) return;
    try {
        catalog_->set_view(sort_book_);
    } catch (const std::exception& e) {   // the memory value has it all the same
        set_status(std::wstring(app::tr(Str::ErrorCatalogSave)) + widen(e.what()));
    }
}

void MainWindow::make_sort_menu(QMenu* parent) {
    sort_menu_ = parent;
    auto* keys = new QActionGroup(this);   // exclusive
    auto* directions = new QActionGroup(this);
    const auto add = [this, parent](size_t i, QActionGroup* group, const std::function<void()>& f) {
        QAction* a = sort_actions_[i] = parent->addAction(QString());
        a->setCheckable(true);
        group->addAction(a);
        connect(a, &QAction::triggered, this, [this, f] { guarded(*this, [&] { f(); }); });
    };
    add(0, keys, [this] { set_sort({SortKey::Name, sort_.desc}); });
    add(1, keys, [this] { set_sort({SortKey::Time, sort_.desc}); });
    parent->addSeparator();
    add(2, directions, [this] { set_sort({sort_.key, false}); });
    add(3, directions, [this] { set_sort({sort_.key, true}); });
}

void MainWindow::show_sort_menu() {
    show_grid_header();   // plan 14c task 6: its sort box
    if (!sort_menu_) return;   // before make_menus
    sort_actions_[0]->setChecked(sort_.key == SortKey::Name);
    sort_actions_[1]->setChecked(sort_.key == SortKey::Time);
    sort_actions_[2]->setChecked(!sort_.desc);
    sort_actions_[3]->setChecked(sort_.desc);
    sort_menu_->setEnabled(!source_base_.empty());   // no source: nothing to sort
}

void MainWindow::set_filter(PhotoFilter f) {
    if (f == filter_) return;
    filter_ = std::move(f);
    if (!filter_key_.empty()) filters_.remember(filter_key_, filter_);
    save_filters();
    show_filter_menu();
    rebuild_filtered();
}

void MainWindow::set_filter_lock(bool on) {
    if (on == filters_.lock) return;
    filters_.set_lock(on, filter_key_, filter_);   // unlocked: this source keeps the filter it shows
    save_filters();
    show_filter_menu();
}

void MainWindow::save_filters() {
    if (!catalog_) return;
    try {
        catalog_->set_filters(filters_);
    } catch (const std::exception& e) {   // the memory value has it all the same
        set_status(std::wstring(app::tr(Str::ErrorCatalogSave)) + widen(e.what()));
    }
}

void MainWindow::show_filter_notice() {
    const bool on = filter_result_.none();
    const QString text = on ? qtr(Str::NoPhotosMatch) : QString(), button = on ? qtr(Str::ActFilterClear) : QString();
    filmstrip_->set_notice(text, button);
    grid_->set_notice(text, button);
}

void MainWindow::make_filter_menu(QMenu* parent) {
    FilterActions& a = filter_actions_;
    const auto add = [this](QMenu* menu, QAction*& slot, const std::function<void(bool)>& f) {
        slot = menu->addAction(QString());
        slot->setCheckable(true);
        connect(slot, &QAction::triggered, this, [this, f](bool checked) { guarded(*this, [&] { f(checked); }); });
    };
    const auto edit = [this](const std::function<void(PhotoFilter&)>& f) {
        PhotoFilter n = filter_;
        f(n);
        set_filter(std::move(n));
    };
    const auto toggle = [](auto& set, auto value, bool on) {
        if (on) set.insert(value);
        else set.erase(value);
    };
    filter_menu_ = parent;
    // Lightroom's order: Flagged, Unflagged, Rejected; each is its own check
    constexpr Flag kFlags[] = {Flag::Pick, Flag::None, Flag::Reject};
    for (size_t i = 0; i < 3; ++i)
        add(parent, a.flag[i], [=](bool on) { edit([&](PhotoFilter& f) { toggle(f.flags, kFlags[i], on); }); });
    parent->addSeparator();
    QMenu* rating = parent->addMenu(QString());
    filter_rating_menu_ = rating;
    constexpr RatingOp kOps[] = {RatingOp::AtLeast, RatingOp::AtMost, RatingOp::Equal};
    auto* ops = new QActionGroup(this);
    for (size_t i = 0; i < 3; ++i) {
        add(rating, a.op[i], [=](bool) { edit([&](PhotoFilter& f) { f.op = kOps[i]; }); });
        ops->addAction(a.op[i]);
    }
    rating->addSeparator();
    auto* stars = new QActionGroup(this);
    for (int k = 0; k <= 5; ++k) {
        add(rating, a.stars[size_t(k)], [=](bool) { edit([&](PhotoFilter& f) { f.rating = k; }); });
        stars->addAction(a.stars[size_t(k)]);
    }
    parent->addSeparator();
    constexpr Label kLabels[] = {Label::Red, Label::Yellow, Label::Green, Label::Blue, Label::Purple, Label::None};
    for (size_t i = 0; i < 6; ++i)
        add(parent, a.label[i], [=](bool on) { edit([&](PhotoFilter& f) { toggle(f.labels, kLabels[i], on); }); });
    parent->addSeparator();
    for (size_t i = 0; i < 2; ++i)   // Edited, Unedited: one of them or none
        add(parent, a.edited[i], [=](bool on) {
            edit([&](PhotoFilter& f) {
                if (on) f.edited = i == 0;
                else f.edited.reset();
            });
        });
    parent->addSeparator();
    add(parent, a.enable, [=](bool on) { edit([&](PhotoFilter& f) { f.enabled = on; }); });
    a.enable->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_L));   // Lightroom's: the filter on and off, its conditions kept
    a.enable->setShortcutContext(Qt::WindowShortcut);
    add(parent, a.lock, [this](bool on) { set_filter_lock(on); });
    add(parent, a.clear, [this](bool) { set_filter(PhotoFilter{}); });
    a.clear->setCheckable(false);
}

void MainWindow::show_filter_menu() {
    show_grid_header();   // plan 14c task 6: its filter bar
    const FilterActions& a = filter_actions_;
    if (!a.enable) return;   // before make_menus
    const auto set = [](QAction* act, bool on) { act->setChecked(on); };
    constexpr Flag kFlags[] = {Flag::Pick, Flag::None, Flag::Reject};
    for (size_t i = 0; i < 3; ++i) set(a.flag[i], filter_.flags.contains(kFlags[i]));
    for (size_t i = 0; i < 3; ++i) set(a.op[i], size_t(filter_.op) == i);
    for (size_t k = 0; k < 6; ++k) set(a.stars[k], size_t(filter_.rating) == k);
    constexpr Label kLabels[] = {Label::Red, Label::Yellow, Label::Green, Label::Blue, Label::Purple, Label::None};
    for (size_t i = 0; i < 6; ++i) set(a.label[i], filter_.labels.contains(kLabels[i]));
    set(a.edited[0], filter_.edited && *filter_.edited);
    set(a.edited[1], filter_.edited && !*filter_.edited);
    set(a.enable, filter_.enabled);
    set(a.lock, filters_.lock);
    a.clear->setEnabled(filter_.any());
    filter_menu_->setEnabled(!all_photos_.empty());   // no source: nothing to filter
}

void MainWindow::set_grid_cell(int px) {
    grid_->set_cell(px);
    grid_cell_ = saved_grid_cell_ = grid_->cell();
    show_grid_header();
}

void MainWindow::set_grid_masonry(bool on) {
    grid_->set_masonry(on);
    show_grid_header();
}

// The grid's header card: its count (the selection, the filter and the index's reading are in it), the filter bar, the sort and the cell size
void MainWindow::show_grid_header() {
    if (!grid_head_) return;
    grid_head_->sync(filter_, filters_, sort_, grid_cell_,
                     grid_count_text(source_.photos.size(), all_photos_.size(), filmstrip_->selection().count(), filter_result_, filter_),
                     grid_->masonry());
    if (meta_panel_) meta_panel_->set_filter_keywords(filter_.keywords);   // plan 26 (P26-R5): the arrows of the keywords in the filter shown
}

void MainWindow::show_strip_head() {
    show_copy_actions();   // plan 16: the picked cells are the targets
    show_grid_header();
    schedule_compare();   // plan 15b: a selection or a source change moves the pair
    show_wipe();
    show_info();   // the picked count and the open photo move with it
    const size_t n = source_.photos.size();
    const QString sep = QStringLiteral(" \u00B7 ");
    // P14b-R11: while filtered the count piece is "12 of 3,708 photos · Filter: ★≥3, Picked" (and "· Reading 1,204 / 3,708")
    const QString of_all = filter_result_.active ? QString::fromStdWString(filtered_count_text(filter_result_, filter_)) : QString();
    if (n == 0 && !of_all.isEmpty() && !all_photos_.empty())   // nothing shown, the filter says so
        return strip_card_->set_head((QString::fromStdWString(source_.name) + sep + of_all).toStdWString());
    if (current_ >= n) return strip_card_->set_head({});   // no photos (or, final review M1, an index past them)
    const QString count = QString::fromStdWString(count_text(n));
    QString head = QString::fromStdWString(source_.name) + sep + (of_all.isEmpty() ? qtr(n == 1 ? Str::StripPhoto : Str::StripPhotos).arg(count) : of_all) +
                   sep + QString::fromStdWString(photo_label(source_.photos[current_])) +
                   QStringLiteral(" (") + QString::fromStdWString(count_text(current_ + 1)) + u'/' + count + u')';
    if (const size_t picked = filmstrip_->selection().count(); picked >= 2)   // P14-R8
        head += u' ' + qtr(Str::StripSelected).arg(QString::fromStdWString(count_text(picked)));
    strip_card_->set_head(head.toStdWString());
}

void MainWindow::show_info() {
    if (!info_panel_ || info_panel_->isHidden()) return;
    if (current_ >= source_.photos.size()) {
        info_panel_->clear();
    } else {
        const PhotoRef& p = source_.photos[current_];
        std::optional<IndexEntry> entry = index_->get(p);
        const bool ask = !entry && !index_busy_ && info_asked_ != p;
        info_panel_->set_photo(p, std::move(entry), history_.meta(), filmstrip_->selection().count());
        if (ask) {
            info_asked_ = p;
            drop_index_ahead();   // I2: this want replaces an idle batch; the batch's state ends without a want({}) that would cancel this read
            index_->want({p}, false);   // never index_busy_: the done only fills the panel again (index_ is read-only to everything else)
        }
    }
    info_panel_->setFixedHeight(int(std::ceil(info_panel_->content_height())));   // plan 25 task 4: the card holds its rows; the metadata card has the rest
    show_metadata();
}

QWidget* MainWindow::metadata_card() const { return meta_card_; }

void MainWindow::reload_metadata() {
    metadata_ = MetadataStore(catalog_ ? catalog_->metadata_file() : std::filesystem::path{});
    search_facts_.clear();   // plan 26 (P26-R13): another catalog, another store
    ++metadata_rev_;
    metadata_shown_.reset();
    show_metadata();
}

bool MainWindow::metadata_blocked() {
    if (reject_while_busy() || reject_without_catalog()) return true;
    if (!metadata_.writable()) {
        set_status(metadata_.read_error() ? Str::StatusMetadataUnreadable : Str::StatusMetadataNewer);
        return true;
    }
    return false;
}

// The panel's view of the targets (the picked photos, else the open one, each file once: a copy shares its master's values), the Keyword List of the
// catalog's files and whether the boxes take input. It is given to the panel only when it changed (the key `metadata_shown_`), because giving it
// commits what is typed: a typed text is committed with the targets it was typed for (set_view, before they change), so metadata_targets_ is
// changed after the call, and a store change that commit made starts the call again.
void MainWindow::show_metadata() {
    if (metadata_showing_ || !meta_card_ || meta_card_->isHidden()) return;
    std::vector<PhotoRef> targets;
    {
        std::set<std::wstring> seen;
        for (const PhotoRef& p : paste_targets())
            if (seen.insert(wide(normal_path(p.path))).second) targets.push_back(p);
    }
    for (int pass = 0; pass < 2; ++pass) {
        MetadataShown now;
        now.targets = targets;
        now.rev = metadata_rev_;
        now.files = catalog_ ? catalog_->photos().size() : 0;
        now.enabled = catalog_ && edits_ && metadata_.writable() && !index_busy_ && !library_busy();
        if (metadata_shown_ && *metadata_shown_ == now) return;
        std::vector<PhotoMetadata> values;
        for (const PhotoRef& p : targets) values.push_back(metadata_.get(p.path));
        const auto tree_key = std::make_tuple(metadata_rev_, static_cast<const void*>(catalog_.get()), now.files);
        if (!keyword_tree_key_ || *keyword_tree_key_ != tree_key) {   // final review M1: the tree and counts only when the store or the files changed
            std::vector<std::filesystem::path> files;
            if (catalog_ && !metadata_.all().empty())   // no values: no keywords to count (and a big catalog's paths are not normalised for nothing)
                for (const PhotoRef& p : catalog_->photos()) files.push_back(p.path);
            keyword_tree_ = keyword_tree(metadata_, files);
            keyword_tree_key_ = tree_key;
        }
        std::vector<KeywordRow> rows = keyword_tree_;
        keyword_checks(rows, values);
        metadata_showing_ = true;
        try {
            meta_panel_->set_view(metadata_view(values), std::move(rows), now.enabled);
        } catch (...) {
            metadata_showing_ = false;
            throw;
        }
        metadata_showing_ = false;
        metadata_targets_ = targets;
        if (now.rev == metadata_rev_) {
            metadata_shown_ = std::move(now);
            return;
        }
    }
    metadata_shown_.reset();   // a commit changed the store twice over: the next show starts afresh
}

void MainWindow::set_filmstrip(bool on) {
    action(Act::Filmstrip)->setChecked(on);
    strip_card_->setVisible(on);
    want_thumbs();   // hidden: nothing
}

void MainWindow::want_thumbs() {   // closing: close_catalog's memory cache makes nothing
    if (switching_) return;
    std::vector<PhotoRef> v;
    if (!closing_ && mode_ == Mode::Grid) v = grid_->wanted();
    if (!closing_ && !strip_card_->isHidden())
        for (PhotoRef& p : filmstrip_->wanted()) v.push_back(std::move(p));
    if (edited_marks_) edited_marks_->want(v);   // P14-R9: the records of the cells in view, read by its worker
    if (film_) film_->want(v);                   // P14b-R2: the edited ones among them get a film picture
    thumbs_->want(std::move(v));
}

// ---- Image Wipe (owner 2027-01-01) ----

std::optional<size_t> MainWindow::wipe_other() const {
    const std::vector<size_t> picked = filmstrip_->selection().indices();
    if (picked.size() != 2 || (picked[0] != current_ && picked[1] != current_)) return std::nullopt;
    const size_t i = picked[picked[0] == current_ ? 1 : 0];
    return i < source_.photos.size() ? std::optional(i) : std::nullopt;
}

bool MainWindow::wipe_ready() const { return filmstrip_->selection().count() == 2 || (view_.bypass && !photo_.empty()); }

bool MainWindow::wipe_showing() const { return wipe_ && (wipe_film_ || wipe_picture_) && !frame_mode() && !canvas_->picking(); }

void MainWindow::show_wipe() {
    if (!wipe_menu_) return;   // before make_menus
    const bool ready = wipe_ready();
    wipe_icons_->setVisible(ready);
    info_->set_left_inset((ready ? wipe_icons_ : static_cast<QWidget*>(view_icons_))->geometry().right() + 1);   // a notice starts right of the icons
    action(Act::ImageWipe)->setEnabled(ready);
    wipe_menu_->setEnabled(ready);
    if (wipe_ && (wipe_film_ ? !view_.bypass || photo_.empty() : filmstrip_->selection().count() != 2)) return set_wipe(std::nullopt);
    action(Act::ImageWipe)->setChecked(wipe_.has_value());
    wipe_icons_->set_current(wipe_ ? std::optional(int(wipe_->kind)) : std::nullopt);
    if (wipe_) wipe_timer_.start(50);
}

void MainWindow::set_wipe(std::optional<WipeKind> k, bool post) {
    const std::vector<size_t> picked = filmstrip_->selection().indices();
    if (k && (!wipe_ready() || !render_)) k.reset();
    const bool was = wipe_.has_value();
    if (k) {
        wipe_kind_ = *k;
        wipe_actions_[size_t(*k)]->setChecked(true);
        wipe_ = Wipe{*k};
        wipe_film_ = wipe_->film = view_.bypass;
        if (wipe_film_) {   // B is the GPU thread's own (RenderThread::film_wipe)
            wipe_sig_.clear();
            wipe_picture_.reset();
            render_->set_wipe_picture(nullptr);
        }
        if (!wipe_film_ && current_ != picked[0] && current_ != picked[1]) show_index(picked[0]);   // the open photo was taken out of the selection
        if (mode_ == Mode::Grid || mode_ == Mode::Compare) set_mode(Mode::Loupe, develop_);
        if (marks_.split) marks_changed([](ViewMarks& m) { m.split = false; });   // one of the two
    } else {
        wipe_.reset();
        wipe_sig_.clear();
        wipe_picture_.reset();
        if (status_id_ == Str::WipePreparing) set_status(L"");
        if (render_) {
            render_->set_wipe_picture(nullptr);
            if (wipe_busy_ && !batch_) render_->drop_batches();   // an export's own jobs are never dropped here
        }
    }
    show_wipe();
    show_film();   // the info line names the film while it wipes over the film-less picture
    if (post && (was || wipe_)) post_view();
}

void MainWindow::sync_wipe() {
    if (!wipe_ || wipe_film_ || closing_ || !render_) return;
    const std::optional<size_t> other = wipe_other();
    if (!other) return;   // the open photo is on its way
    const PhotoRef p = source_.photos[*other];
    RenderSettings s;
    try {
        const std::optional<PhotoRecord> r = edits_ ? edits_->load(p) : std::nullopt;
        s = r ? current_settings(*r) : new_photo_settings(p);
    } catch (const std::exception& e) {
        set_wipe(std::nullopt);
        return set_status(std::wstring(app::tr(Str::WipeFailed)) + widen(e.what()));
    }
    const int ae = thumb_exposure(s, auto_exposure_);
    const OutputGamut gamut = gamut_;
    const std::string sig = photo_key(p) + '|' + film_settings_text(s) + "|ae" + std::to_string(ae) + '|' + std::to_string(int(gamut));
    if (wipe_picture_ && wipe_of_ != photo_key(p)) {   // another photo is B now (Left / Right between the two)
        wipe_picture_.reset();
        render_->set_wipe_picture(nullptr);
        post_view();
    }
    if (sig == wipe_sig_ || wipe_busy_) return;   // its finished() asks again
    wipe_of_ = photo_key(p);
    wipe_sig_ = sig;
    if (!wipe_picture_) set_status(Str::WipePreparing);
    struct Made {
        std::shared_ptr<const WipePicture> picture;
        std::wstring why;
        bool dropped = false;
    };
    const auto made = std::make_shared<Made>();
    if (wipe_worker_) wipe_worker_->wait();   // done already (busy is off)
    wipe_worker_.reset(QThread::create([made, p, s, ae, gamut, render = render_.get()]() mutable {
        const raw::ComApartment com;
        try {
            auto lp = std::make_shared<LoadedPhoto>();
            lp->path = p.path;
            lp->image = raw::decode_as_shot(p.path);
            if (ae == 1)
                s.ae_ev = meter_ae(ae_preview_of(lp->image, render->baked().aces_to_prophoto, s.lens), s.film, s.camera_filter, render->baked(), data_dir());
            struct Answer {
                ExportPixels px;
                std::wstring why;
            };
            auto answer = std::make_shared<std::promise<Answer>>();
            std::future<Answer> got = answer->get_future();
            Job j;   // as an export of it at its own size; the screen's space is sRGB
            j.kind = JobKind::Batch;
            j.stamp_text = app::marks_inputs(exif_summary(lp->image.exif).taken, s).stamp_text;
            j.settings = std::move(s);
            j.gamut = gamut;
            j.photo = std::move(lp);
            j.batch_done = [answer](ExportPixels&& px, const std::wstring& why) { answer->set_value({std::move(px), why}); };
            render->post(std::move(j));
            answer.reset();   // the job's alone: dropped unrun, the wait below ends
            const Answer a = got.get();
            if (!a.why.empty() || !a.px.rgb) {
                made->why = a.why;
                return;
            }
            auto w = std::make_shared<WipePicture>();
            w->w = a.px.w, w->h = a.px.h;
            w->bgra.resize(size_t(a.px.w) * size_t(a.px.h));
            const auto code = [](float v) { return uint32_t(std::lround(std::clamp(v, 0.f, 1.f) * 255.f)); };
            for (size_t i = 0; i < w->bgra.size(); ++i) {
                const float* c = a.px.rgb.get() + 3 * i;
                w->bgra[i] = 0xFF000000u | code(c[0]) << 16 | code(c[1]) << 8 | code(c[2]);
            }
            made->picture = std::move(w);
        } catch (const std::future_error&) {
            made->dropped = true;
        } catch (const std::exception& e) {
            made->why = widen(e.what());
        }
    }));
    wipe_busy_ = true;
    connect(wipe_worker_.get(), &QThread::finished, this, [this, sig, made] {
        guarded(*this, [&] {
            wipe_busy_ = false;
            wipe_made(sig, made->picture, made->why, made->dropped);
        });
    });
    wipe_worker_->start(QThread::LowPriority);
}

void MainWindow::wipe_made(const std::string& sig, std::shared_ptr<const WipePicture> p, const std::wstring& why, bool dropped) {
    if (closing_ || !render_) return;
    if (!batch_) render_->drop_batches();   // the pipeline's memory; a run frees it at its own end
    if (!wipe_ || wipe_film_) return;
    if (sig != wipe_sig_ || dropped) {   // turned off and on again meanwhile, or dropped with a run's jobs
        wipe_sig_.clear();
        return sync_wipe();
    }
    if (!p) {
        set_wipe(std::nullopt);
        return set_status(std::wstring(app::tr(Str::WipeFailed)) + why);
    }
    if (status_id_ == Str::WipePreparing) set_status(L"");
    wipe_picture_ = std::move(p);
    render_->set_wipe_picture(wipe_picture_);
    post_view();
    sync_wipe();   // a change that came while it was made
}

// ---- plan 15b task 3: the Compare view ----

namespace {
constexpr uint64_t kCompareKeyBit = uint64_t(1) << 63;   // a Compare job's thumb_key: never a film thumbnail's (those are hashes the film layer waits for)
constexpr int kCompareRetryMs = 700;                     // the schedule keeps one Thumb: a film thumbnail posted meanwhile replaces ours; ours goes again
constexpr auto kCompareLost = std::chrono::milliseconds(3000);
}  // namespace

void MainWindow::schedule_compare(int ms) {
    if (mode_ != Mode::Compare || closing_) return;
    compare_timer_.start(ms);
}

// P14b-R3's path: the reduced photo's Thumb job. Any thread (the film thumbnails' decode workers call it; so does the Compare view on the UI thread).
bool MainWindow::post_thumb_reduced(const RenderSettings& s, bool ae, uint64_t key, std::shared_ptr<const LoadedPhoto> reduced) {
    RenderSettings t = s;
    if (ae && t.has_film()) {   // P14b-R4: the reduced input's own metering (the preview's, as the cards')
        const raw::LinearImage& img = reduced->image;
        const AePreview pv = ae_preview_of(img, render_->baked().aces_to_prophoto, t.lens);   // plan 20: of the lens-corrected picture
        t.ae_ev = meter_ae(pv, t.film, t.camera_filter, render_->baked(), data_dir());
    }
    Job j;
    j.kind = JobKind::Thumb;
    j.settings = std::move(t);
    j.thumb_key = key;
    j.thumb_source_long_side = reduced->source_long_side;
    j.photo = std::move(reduced);   // no generation: any photo may be loaded
    render_->post(std::move(j));
    return true;
}

void MainWindow::refresh_compare() {
    compare_timer_.stop();
    if (mode_ != Mode::Compare || closing_) return;
    const size_t n = source_.photos.size();
    ComparePair pr;
    pr.second = current_ < n ? current_ : npos;
    if (reference_)
        for (size_t i = 0; i < n && pr.first == npos; ++i)
            if (same_photo_id(source_.photos[i], *reference_)) {
                pr.first = i;
                *reference_ = source_.photos[i];   // a file changed since has another size and time here
            }
    compare_pair_ = pr;
    // a virtual copy that was removed has no file of its own: the side is empty until an undo brings it back
    const bool gone = reference_ && reference_->copy > 0 && pr.first == npos && catalog_ &&
                      std::ranges::none_of(catalog_->photos(), [&](const PhotoRef& p) { return same_photo_id(p, *reference_); });
    const int dpr_side = compare_->wanted_long_side();
    const int long_side = std::min(CompareView::kMaxLongSide, (dpr_side + 255) / 256 * 256);   // 256 steps: a resized window does not ask again at each px
    const bool ae = auto_exposure_;
    bool waiting = false;
    for (int i = 0; i < 2; ++i) {
        const std::optional<PhotoRef> shown = i == 0 ? (gone ? std::nullopt : reference_) : pr.second < n ? std::optional(source_.photos[pr.second]) : std::nullopt;
        CompareSlot& sl = compare_slots_[size_t(i)];
        if (!shown) {   // the empty side: the hint
            sl = CompareSlot{};
            compare_->set_side(i, {});
            continue;
        }
        const PhotoRef& p = *shown;
        const std::string key = photo_key(p);
        std::optional<PhotoMeta> meta;
        if (edited_marks_) {
            meta = edited_marks_->meta(key);
            if (!meta) edited_marks_->want({p});   // read in the background: schedule_compare(200) when it is
        }
        CompareView::Side side;
        side.present = true;
        side.current = i == 1;
        side.key = key;
        side.name = photo_label(p);
        side.meta = meta;
        compare_->set_side(i, std::move(side));
        // what the picture depends on: the photo and its record (edits as saved, the queue first), the switch, the gamut, the size
        RenderSettings s;
        try {
            const std::optional<PhotoRecord> r = edits_ ? edits_->load(p) : std::nullopt;
            if (r) {
                s = current_settings(*r);
            } else {
                s = new_photo_settings(p);
            }
        } catch (const std::exception&) {   // a record that cannot be read: no picture for it (the open of that photo says why)
            sl = CompareSlot{};
            sl.state = CompareSlot::State::Failed;
            continue;
        }
        // the film thumbnails' rule (P14b-R4, P25c-R11): the app's switch; metered from the reduced input only for a photo that follows the meter
        const int b = thumb_exposure(s, ae);
        const std::string sig = key + '|' + film_settings_text(s) + "|ae" + std::to_string(b) + '|' + std::to_string(int(gamut_.load())) + '|' + std::to_string(long_side);
        if (sig != sl.sig) {
            sl = CompareSlot{};
            sl.state = CompareSlot::State::Decode;
            sl.sig = sig;
            sl.photo = p;
            sl.settings = std::move(s);
            sl.ae = b == 1;
            sl.long_side = long_side;
        } else if (sl.state == CompareSlot::State::Render && render_ && std::chrono::steady_clock::now() - sl.since > kCompareLost) {
            // replaced by a film thumbnail's job: posted again with the SAME key, so the first answer to come is taken and a duplicate is dropped
            sl.since = std::chrono::steady_clock::now();
            try {
                post_thumb_reduced(sl.settings, sl.ae, sl.key, sl.reduced);
            } catch (const std::exception&) {
                sl.state = CompareSlot::State::Failed;
            }
        }
        waiting = waiting || sl.state == CompareSlot::State::Decode || sl.state == CompareSlot::State::Decoding || sl.state == CompareSlot::State::Render;
    }
    pump_compare();
    if (waiting) compare_timer_.start(kCompareRetryMs);
}

// One decode at a time (RAW decode is CPU work, never the UI thread); the newest wish is what runs next.
void MainWindow::pump_compare() {
    if (compare_busy_) return;   // its finished() pumps again
    for (int i = 0; i < 2; ++i) {
        CompareSlot& sl = compare_slots_[size_t(i)];
        if (sl.state != CompareSlot::State::Decode || !render_) continue;
        compare_out_ = std::make_shared<std::shared_ptr<const LoadedPhoto>>();
        auto out = compare_out_;
        const std::filesystem::path path = sl.photo.path;
        const int ls = sl.long_side;
        const Geometry geo = sl.settings.geometry;   // plan 15c task 3 fix round 1: the crop, not the whole photo, gets the long side
        const LensCorrection lens = sl.settings.lens;   // plan 20 final suites: a lens photo is warped, then reduced (the sig has the settings' text)
        const Transform tf = sl.settings.transform;     // plan 21: and a transformed one (film_settings_text has it: acts() only)
        sl.state = CompareSlot::State::Decoding;   // the sig stays, so a refresh does not start it again
        sl.since = std::chrono::steady_clock::now();
        if (compare_decoder_) compare_decoder_->wait();   // the last one is done (busy is off); joined before it goes
        compare_busy_ = true;
        compare_decoder_.reset(QThread::create([out, path, ls, geo, lens, tf] {
            try {
                const raw::LinearImage full = raw::decode_as_shot(path);
                auto lp = std::make_shared<LoadedPhoto>();
                lp->path = path;
                lp->source_long_side = std::max(full.width, full.height);
                lp->upright_w = full.width, lp->upright_h = full.height;   // plan 24 (P24-R3): the masks' S
                if (std::optional<WarpedImage> w = reduce_aces_warped(full, ls, geo, lens, tf)) {
                    lp->image = std::move(w->image);
                    lp->warped = w->made;
                } else {
                    lp->image = reduce_aces(full, reduced_long_side(full.width, full.height, geo, ls));
                }
                *out = std::move(lp);
            } catch (...) {   // the side stays without a picture
            }
        }));
        const std::string sig = sl.sig;
        connect(compare_decoder_.get(), &QThread::finished, this, [this, i, sig, out] {
            guarded(*this, [&] {
                compare_busy_ = false;
                compare_decoded(i, sig, *out);
                pump_compare();
            });
        });
        compare_decoder_->start(QThread::LowPriority);
        return;
    }
}

void MainWindow::compare_decoded(int side, const std::string& sig, std::shared_ptr<const LoadedPhoto> lp) {
    CompareSlot& sl = compare_slots_[size_t(side)];
    if (sl.sig != sig) return;   // an older request (the photo, its edits or the size moved on)
    if (mode_ != Mode::Compare || !render_) {   // left Compare meanwhile: forgotten, so the next refresh decodes it again
        sl = CompareSlot{};
        return;
    }
    if (!lp) {
        sl.state = CompareSlot::State::Failed;
        return;
    }
    sl.reduced = std::move(lp);
    sl.state = CompareSlot::State::Render;
    sl.key = kCompareKeyBit | ++compare_seq_;
    sl.since = std::chrono::steady_clock::now();
    try {
        post_thumb_reduced(sl.settings, sl.ae, sl.key, sl.reduced);
    } catch (const std::exception&) {
        sl.state = CompareSlot::State::Failed;
    }
    if (!compare_timer_.isActive()) compare_timer_.start(kCompareRetryMs);
}

bool MainWindow::compare_thumb(const ThumbImage& t) {
    if (!(t.key & kCompareKeyBit)) return false;
    bool matched = false;   // film keys are hashes: half of them have the bit too, and those go on to the film thumbnails
    for (int i = 0; i < 2; ++i) {
        CompareSlot& sl = compare_slots_[size_t(i)];
        if (sl.state != CompareSlot::State::Render || sl.key != t.key) continue;   // an older request's answer: dropped
        sl.reduced.reset();
        sl.key = 0;
        matched = true;
        if (t.failed || t.width <= 0 || t.height <= 0 || t.bgra.size() != size_t(t.width) * size_t(t.height) * 4) {
            sl.state = CompareSlot::State::Failed;
        } else {
            sl.state = CompareSlot::State::Done;
            compare_->set_picture(i, t.bgra.data(), t.width, t.height);
        }
        break;
    }
    return matched;
}

void MainWindow::set_reference(const PhotoRef& p) {
    reference_ = p;
    schedule_compare();
}

void MainWindow::drop_reference(const std::vector<std::filesystem::path>& files) {
    if (reject_while_busy()) return;
    const std::vector<PhotoRef> photos = list_files(files);
    if (photos.empty()) return set_status(Str::StatusNoPhotos);
    if (!catalog_) return set_reference(photos.front());   // nothing to import into
    add_to_catalog_then(photos, [this](Added added) {
        sync_originals();
        set_reference(added.photos.front());
        // the current photo stays; the catalog's list, when it is the one shown, gets the new photos
        if (added.fresh && ((listed_ && collection_id_ == 0) || source_.photos.empty())) show_listed(photo_, photo_.empty() ? std::nullopt : std::optional<PhotoRef>(ref_));
        if (!added.problem.empty()) return set_status(added.problem);
        set_status(qtr(Str::StatusImported)
                       .arg(qulonglong(added.fresh))
                       .arg(qulonglong(added.photos.size() - std::min(added.fresh, added.photos.size())))
                       .toStdWString());
    });
}

// ---- plan 14b task 3: the film thumbnails ----

bool MainWindow::may_film_run() const {
    // library_busy: P14b-R5(d), the gate timer opens it again when the op is over; index_busy: the window waits for the folder index
    // or any reader is running (a one-photo background read of the Info card does not set index_busy_)
    return film_gate_open({.slider_held = panel_->dragging(),
                           .drag_waiting = canvas_->dragging(),
                           .export_waiting = export_ != Export::None,
                           .load_waiting = !photo_.empty() && !cards_ready_,
                           .library_busy = library_busy(),
                           .index_busy = index_busy_ || (index_ && index_->busy() && !index_ahead_),   // plan 28 (C4): the idle batch does not count itself busy
                           .catalog_switching = !render_ || closing_});
}

void MainWindow::sync_film_gate() {
    const bool was = film_gate_.exchange(may_film_run());
    if (!was && film_gate_.load() && film_) want_thumbs();   // a render may start now: the wish is asked again (one screen)
}

// The open photo's change settled, or the photo is left: its film picture is looked up again (the key moved or not).
void MainWindow::settle_film() {
    film_settle_.stop();
    if (film_ && !film_settle_ref_.path.empty()) film_->changed({film_settle_ref_});
}

// The photos a group (paste, Ctrl+Z, Ctrl+Y in Grid) changed through the store, in the order they were saved: one call, so
// the visible ones can be asked first.
void MainWindow::flush_film_changed() {
    if (film_dirty_.empty()) return;
    std::vector<PhotoRef> v;
    v.swap(film_dirty_);
    schedule_compare();   // plan 15b: these photos' records changed
    if (wipe_) wipe_timer_.start(50);
    if (film_) {
        film_->changed(v);
        want_thumbs();
    }
}

// The app's auto exposure switch moved: the key of every photo's picture has another ae byte.
void MainWindow::film_ae_changed() {
    if (!film_) return;
    film_->all_changed();   // every picture it holds, whatever the source (final review I3); the open photo's record was saved above
    want_thumbs();
}

void MainWindow::end_film() {   // ponytail: waits for a RAW decode already in progress (UI stall); hand it to a thread if seen
    film_gate_timer_.stop();
    film_settle_.stop();
    film_dirty_.clear();
    film_.reset();   // its workers (a decode finishes) are joined; an answer of the GPU thread that comes later finds film_ null
    film_store_.reset();
    // plan 22: a Snap reply that comes later is dropped (snap_gen_ 0, no store); a pending write finishes into this catalog here
    snap_settle_.stop();
    full_shown_.reset();
    snap_gen_ = 0;
    standard_store_.reset();
}

StandardWanted MainWindow::standard_wanted() const {
    if (!standard_store_ || !render_) return {};
    const QSize c = canvas_->device_size();
    const uint64_t id = photo_id(ref_);
    return {standard_store_, id, standard_tag(id, settings_, gamut_.load(), engine_stamp()), c.width(), c.height(), canvas_inset()};   // the loader adds the border's margins itself
}

void MainWindow::settle_snap() {
    if (!render_ || !standard_store_ || photo_.empty() || !full_shown_ || *full_shown_ != settings_ || view_.one_to_one || view_.minimised || frame_mode())
        return;
    if (!may_film_run()) return snap_settle_.start();   // a drag, an export or the library is busy: asked again
    // The store holds this picture already (the open showed it, or nothing changed since it was written): no Snap. The name is
    // the store's (standard_store.hpp): <photo>_<tag>_<img w>x<img h>_<fit w>x<fit h>.otp. Its sizes come from the sources the loader's
    // match uses at an open (read_info's size with the geometry, the canvas now, the inset), not the Snap's (the decode, the last shown
    // extent), and every one must be equal: a hit is a file the next open takes; where the two differ it is only a miss (written again).
    const uint64_t id = photo_id(ref_);
    const QSize c = canvas_->device_size();
    const display::CanvasRect r =
        display::image_rect(display::fit_view(sw(), sh(), c.width(), c.height(), fit_inset()), sw(), sh(), c.width(), c.height());
    const std::string name = film_key_hex(id) + "_" + film_key_hex(standard_tag(id, settings_, gamut_.load(), engine_stamp())) + "_" +
                             std::to_string(sw()) + "x" + std::to_string(sh()) + "_" + std::to_string(r.w) + "x" + std::to_string(r.h) + ".otp";
    if (standard_store_->find(id).filename() == name) return;
    // plan 35: not before the border of this Fit view is drawn (its post_view asks again)
    if (settings_.marks.border.style != "none" && (!border_ring_ || border_ring_->key != border_asked_)) return;
    Job j;
    j.kind = JobKind::Snap;
    j.generation = generation_;
    j.settings = *full_shown_;
    render_->post(std::move(j));
    snap_gen_ = generation_;
}

// The film thumbnails over the open catalog (open_catalog, after its swaps). The hooks run on FilmThumbs's two workers
// (never the UI thread; see film_thumbs.hpp); what they read is safe for that: the EditStore (its own lock), the atomics,
// the open photo's identity (open_mu_), the RenderThread's Baked (read-only), and film_ is ended before any of it goes.
void MainWindow::make_film() {
    standard_store_ = std::make_shared<StandardStore>(catalog_->cache_dir(L"standard"), uint64_t(standard_limit_gib_) << 30);   // plan 22 (R95-3); plan 22c (R3)
    film_store_ = std::make_unique<FilmStore>(catalog_->cache_dir(L"film"));
    FilmThumbs::Hooks h;
    h.settings_of = [this](const PhotoRef& p) -> std::optional<RenderSettings> {
        // the record of the photo as saved (the open photo's too: save_record queues it at every change); RecordError: failed
        const std::optional<PhotoRecord> r = edits_->load(p);
        if (!r || !is_edited(*r)) return std::nullopt;
        return current_settings(*r);
    };
    h.ae = [this] { return thumb_ae(); };
    h.gamut = [this] { return gamut_.load(); };
    h.may_run = [this] {
        return film_gate_.load() && std::chrono::steady_clock::now().time_since_epoch().count() >= film_quiet_.load();
    };
    h.open_photo = [this]() -> std::optional<PhotoRef> {
        const std::lock_guard lk(open_mu_);
        return open_ref_;
    };
    h.decode_reduced = [this](const PhotoRef& p, const Geometry& g, const LensCorrection& lens, const Transform& tf) -> std::shared_ptr<const LoadedPhoto> {
        ++film_decodes_;
        const raw::LinearImage full = raw::decode_as_shot(p.path);   // a throw: FilmThumbs marks the photo failed
        auto lp = std::make_shared<LoadedPhoto>();
        lp->path = p.path;
        lp->source_long_side = std::max(full.width, full.height);
        lp->upright_w = full.width, lp->upright_h = full.height;   // plan 24 (P24-R3): the masks' S
        const PxSize crop = geometry_size(full.width, full.height, g);
        const int side = ThumbCache::long_side(crop.w, crop.h);
        if (std::optional<WarpedImage> w = reduce_aces_warped(full, side, g, lens, tf)) {   // plan 20 final suites: route A's order (plan 21: with the transform)
            lp->image = std::move(w->image);
            lp->warped = w->made;
        } else {
            lp->image = reduce_aces(full, reduced_long_side(full.width, full.height, g, side));
        }
        return lp;
    };
    // P14b-R4 (T1-C1): with the switch on the job carries the metered ae_ev; without a value the picture would be cached
    // under the ae key unmetered, so that photo throws (FilmThumbs: failed until its next changed())
    h.render_open = [this](const PhotoRef& p, const RenderSettings& s, bool ae, uint64_t key) {
        RenderSettings t = s;
        if (ae) {   // the open photo's own metering: what its record holds for this film (use_ae amends and saves it)
            const std::optional<PhotoRecord> r = edits_->load(p);
            if (!r) throw std::runtime_error("film thumbnail: no record");
            // the record may have changed since settings_of read it: its ae_ev counts only for the settings of this key
            RenderSettings now = current_settings(*r);
            const double ev = now.ae_ev;
            const int b = thumb_exposure(now, true);   // ae: the switch on and the photo automatic (byte 1, plan 25c)
            if (film_key(photo_id(p), now, b, engine_stamp(), gamut_.load()) != key) return false;   // changed(): looked up again
            t.ae_ev = ev;
            if (t.has_film() && t.ae_ev == 0) throw std::runtime_error("film thumbnail: the open photo is not metered yet");
        }
        Job j;
        j.kind = JobKind::Thumb;
        j.settings = std::move(t);
        j.thumb_key = key;
        const std::lock_guard lk(open_mu_);   // the identity and the generation are read together: the photo is still the open one
        // left meanwhile (or its Load not shown yet): posted nothing, FilmThumbs queues the job again
        if (!render_ || !film_gate_.load() || !open_ref_ || *open_ref_ != p) return false;
        j.generation = open_gen_;                    // a newer Load or Preview drops it (schedule.hpp)
        render_->post(std::move(j));
        return true;
    };
    h.render_reduced = [this](const PhotoRef&, const RenderSettings& s, bool ae, uint64_t key,
                              std::shared_ptr<const LoadedPhoto> reduced) {
        return post_thumb_reduced(s, ae, key, std::move(reduced));
    };
    film_ = std::make_unique<FilmThumbs>(*thumbs_, *film_store_, std::move(h));
    film_gate_timer_.start();   // a slider pressed or let go has no event of its own: the gate looks again every 100 ms
    sync_film_gate();
}

// The old cache's end waits here, on the UI thread, for its running thumbnails: a catalog switch takes as long as the
// slowest thumbnail job in flight, about 45-50 ms on a local SSD (gui_catalog busy, plan 9 task 6b); a slow, network or
// sleeping disk can make it much longer. ponytail: hand the old cache (and the old catalog, so its lock outlives the
// writes) to a background thread if that is ever seen.
void MainWindow::use_thumbs(std::unique_ptr<ThumbCache> t) {
    const std::unique_ptr<ThumbCache> old = std::exchange(thumbs_, std::move(t));
    grid_->set_cache(*thumbs_);   // their wish goes to the new one
    filmstrip_->set_cache(*thumbs_);
}   // the old one ends here, its running thumbnails waited for

void MainWindow::keep_network_places() {
    if (!catalog_) return;
    const auto keep = [&](const std::filesystem::path& p) {
        std::wstring place = network_place(p);
        if (place.empty()) return;
        const std::wstring key = fold_case(place);
        if (std::ranges::none_of(network_places_, [&](const std::wstring& s) { return fold_case(s) == key; })) network_places_.push_back(std::move(place));
    };
    for (const PhotoRef& p : catalog_->photos()) keep(p.path);
    for (const std::filesystem::path& p : catalog_->recent_folders()) keep(p);
}

// A catalog somebody sent may name any server, and the first look at a photo there sends it the Windows sign-in: asked before anything reads its photos.
bool MainWindow::network_places_agreed(const Catalog& c) {
    keep_network_places();
    std::vector<std::wstring> asked = c.network_places();
    std::erase_if(asked, [&](const std::wstring& p) {
        return std::ranges::any_of(network_places_, [&](const std::wstring& s) { return fold_case(s) == fold_case(p); });
    });
    for (size_t from = 0; from < asked.size(); from += 8) {   // eight a box, so that a yes is only for what was shown
        QStringList lines;
        for (size_t i = from; i < asked.size() && i < from + 8; ++i) {
            const QString place = QString::fromStdWString(asked[i]);
            lines << (place.size() > 120 ? place.left(119) + QChar(0x2026) : place);
        }
        QMessageBox box(QMessageBox::Warning, qtr(Str::AppName), qtr(Str::CatalogNetworkAsk).arg(lines.join(QLatin1Char('\n'))), QMessageBox::NoButton,
                        isVisible() ? this : nullptr);
        box.setTextFormat(Qt::PlainText);
        QAbstractButton* const yes = box.addButton(qtr(Str::CatalogNetworkOpen), QMessageBox::AcceptRole);
        QPushButton* const no = box.addButton(qtr(Str::Cancel), QMessageBox::RejectRole);
        box.setDefaultButton(no);
        if (show_box) show_box(box);
        if (box.clickedButton() != yes) return false;
    }
    network_places_.insert(network_places_.end(), asked.begin(), asked.end());
    return true;
}

bool MainWindow::open_catalog(const std::filesystem::path& dir, bool create) {
    catalog_declined_ = false;
    if (reject_while_busy(false)) return false;   // plan 14b; an unfinished relink lets another catalog open (this one finishes when it opens again)
    std::filesystem::path d = dir;
    try {
        d = normal_path(dir);
    } catch (const std::exception&) {   // Catalog::open says why
    }
    if (catalog_ && same_folder(catalog_->dir(), d)) {
        if (!relink_stuck_) return true;
        close_catalog();   // re-review minor: an unfinished relink: closed (its lock let go) and opened again below, so the open tries the finish
    }
    std::unique_ptr<Catalog> c;
    try {
        c = Catalog::open(d, create);
    } catch (const CatalogError& e) {
        static_assert(int(Str::CatalogNotCatalog) - int(Str::CatalogMissing) == int(CatalogFault::NotCatalog),
                      "CatalogFault order");
        // fix round 1 (M4): a folder whose name lacks .otaru says so, not "neither empty nor a catalog"
        const Str text = e.fault == CatalogFault::NotCatalog && !is_catalog_name(d)
                             ? Str::CatalogNotNamed
                             : Str(int(Str::CatalogMissing) + int(e.fault));
        catalog_problem_ = std::wstring(app::tr(text)) + d.wstring();
        catalog_fault_ = e.fault;
        set_status(catalog_problem_);
        return false;
    }
    if (!network_places_agreed(*c)) {
        catalog_declined_ = true;
        catalog_problem_ = std::wstring(app::tr(Str::CatalogNotOpened)) + d.wstring();
        catalog_fault_.reset();
        set_status(catalog_problem_);
        return false;
    }
    // Owner 2026-12-14: an empty catalog shows no photo, so the one open now is the old catalog's last photo (it opens
    // again when the old catalog does), whatever source it was shown from
    if (c->photos().empty() && catalog_ && !photo_.empty()) note_last_photo();
    // Task 6b M1: a value typed in an open box and a held slider's drag are the photo's newest steps, saved into the
    // old catalog; its store is flushed and ends (~EditStore) once the new one is in place, before the old catalog goes
    stop_preparing_batch();   // plan 31: a run not yet started reads the old store; a started one goes on
    panel_->commit_edit();
    panel_->end_drag();
    meta_panel_->commit();   // final review I1: typed metadata is a step of the old catalog (its store, journal and edits are still in place)
    grid_head_->commit_search();   // plan 26: a typed text is the old catalog's filter
    // Final review M2: the new store and cache made first, so a throw leaves the window on the old catalog, store and
    // cache (the new catalog let go with c); the swaps after them do not throw
    auto edits = std::make_unique<EditStore>(c->edits_dir());
    // On the write thread, or in ~EditStore: queued to this window, never a flush there (Task 7); the text kept for
    // close_catalog (final review M3)
    edits->on_error = [this](const std::wstring& text) {
        {
            const std::lock_guard lk(edits_error_mu_);
            edits_error_ = text;
        }
        QMetaObject::invokeMethod(
            this, [this, text] { guarded(*this, [&] { set_status(edits_error_text(text)); }); },
            Qt::QueuedConnection);
    };
    std::unique_ptr<ThumbCache> thumbs = make_thumbs(c->cache_dir());
    // plan 14 task 5 (P14-R4, R9): the library steps' journal, and the edited marks' worker over the new store, made before
    // the swaps too. A journal file that cannot be read is kept as it is and this run's journal is memory only.
    std::unique_ptr<LibraryJournal> journal;
    std::wstring journal_problem;
    try {
        journal = std::make_unique<LibraryJournal>(c->library_dir() / L"steps.json");
    } catch (const std::exception& e) {
        journal = std::make_unique<LibraryJournal>(std::filesystem::path{});
        journal_problem = std::wstring(app::tr(Str::ErrorJournalRead)) + widen(e.what());
    }
    auto marks = std::make_unique<EditedMarks>(*edits, [this](const std::string& key) {
        // on its worker thread: queued to this window, never a widget here
        QMetaObject::invokeMethod(
            this,
            [this, key] {
                guarded(*this, [&] {
                    filmstrip_->mark_ready(key);
                    grid_->mark_ready(key);
                    request_rebuild();   // plan 14b task 7: the filtered list grows as the index is read (200 ms, at most 5 a second)
                    schedule_compare(200);   // plan 15b: the marks of the compared photos
                });
            },
            Qt::QueuedConnection);
    });
    end_film();                       // plan 14b: its workers read the old store and cache; the new ones are made below
    filmstrip_->set_marks(nullptr);   // the old worker's marks end before the old store does
    grid_->set_marks(nullptr);
    edited_marks_.reset();
    edits_ = std::move(edits);       // the old store flushed and ended here, into the old catalog
    edited_marks_ = std::move(marks);
    journal_ = std::move(journal);
    filmstrip_->set_marks(edited_marks_.get());
    grid_->set_marks(edited_marks_.get());
    index_ = make_index(c->index_dir());   // plan 14c task 5: this catalog's folder index; the old one's readers join and flush into the old catalog, still locked (final review M1)
    index_ahead_ = false;                  // plan 28 (R19): the old index's batch went with it; this catalog's run starts with nothing tried
    index_batch_.clear();
    index_tried_.clear();
    index_ahead_empty_ = {};
    index_ahead_watch_.stop();
    end_missing();                         // R2: the old catalog's check ends; its set goes
    missing_.clear();
    missing_done_ = {};
    filmstrip_->set_missing({});
    grid_->set_missing({});
    show_history();   // Grid: Undo / Redo follow this catalog's library steps
    // Until the new list is in the strip and the grid they show the old catalog's photos, whose thumbnails do not belong in this catalog's previews
    const struct Switching {
        bool& on;
        explicit Switching(bool& b) : on(b) { on = true; }
        ~Switching() { on = false; }
    } switching{switching_};
    use_thumbs(std::move(thumbs));   // the old cache's last thumbnails go into the old catalog, still locked
    catalog_ = std::move(c);         // the old catalog let go, its lock with it
    ai_catalog_ = real_folder(catalog_->dir());
    if (ai_) ai_->refuse();
    sync_originals();
    reload_collections();            // plan 14c task 3: this catalog's collections.json
    reload_metadata();               // plan 25 task 4: and its metadata.json
    const std::wstring relink_note = finish_pending_relink();   // plan 28 (C7): an interrupted relink is finished before anything saves
    if (!relink_note.empty()) {   // the stores and the list changed in place: the window's views of them again
        sync_originals();
        reload_collections();
        reload_metadata();
    }
    sort_book_ = catalog_->view();   // and its sorts
    sort_ = sort_book_.for_source(filter_key_);
    filters_ = catalog_->filters();   // plan 14b task 7 (P14b-R11): this catalog's filters; the source open now keeps its own until it is opened again
    filter_ = filters_.for_source(filter_key_, filter_);
    show_filter_menu();
    try {
        make_film();   // plan 14b: the film folder is in this catalog's previews
    } catch (const std::exception&) {   // no film thumbnails this run; the embedded ones stay
        film_.reset();
        film_store_.reset();
    }
    update_title();                  // P14-R7: its name and path
    use_gamut(gamut_option_.value_or(catalog_->output_gamut()));   // P10-R2: before the photo opens again below
    set_recent_folders(catalog_->recent_folders());
    push_recent(recent_catalogs_, catalog_->dir());
    show_recent_catalogs();
    // P14-R5: a catalog with photos is its list; the open photo stays when it is in it. Owner 2026-12-14: an empty
    // catalog (a new one) shows nothing - an empty list and no photo, never the old catalog's photos
    switching_ = false;
    if (!catalog_->photos().empty()) {
        std::optional<PhotoRef> open = photo_.empty() ? std::nullopt : std::optional<PhotoRef>(ref_);
        if (const auto it = last_photos_.find(last_photo_key(catalog_->dir())); it != last_photos_.end())   // P16b-R24: this catalog's own last photo
            for (const PhotoRef& p : catalog_->photos())
                if (same_folder(p.path, it->second.path) && p.copy == it->second.copy) open = p;
        show_listed(photo_, open);
    } else {
        set_source(Source{catalog_->name(), {}}, 0, true, std::string(kCatalogSourceKey));
        if (!photo_.empty()) {
            ++generation_;   // the old photo's frames still in flight are dropped
            show_no_photo();
        }
    }
    set_status(std::wstring(app::tr(Str::StatusCatalog)) + catalog_->name());
    if (const std::wstring* why = blocked(); why && !source_.photos.empty()) set_status(*why);   // review I1
    if (!catalog_->filters_writable()) set_status(Str::StatusFiltersNewer);   // once per open: filters.json is a newer OTARU's, read only
    if (collections_.read_error()) set_status(Str::StatusCollectionsUnreadable);   // plan 14c task 3: once per open
    else if (!collections_.writable()) set_status(Str::StatusCollectionsNewer);
    if (!journal_problem.empty()) set_status(journal_problem);
    if (!relink_note.empty()) set_status(relink_note);
    if (!catalog_->photos().empty()) check_missing(catalog_->photos(), true);   // plan 28 (R2): once, on a thread of its own
    save_config();   // last_catalog, recent_catalogs; after the message, so a failure stays on the info line
    return true;
}

std::wstring MainWindow::close_catalog() {
    finish_worker();   // plan 14b: the worker reads the store, the journal and the marks
    stop_preparing_batch();   // plan 31: it reads the store too
    {   // final review M3: what the saves and the flush below report (a report of an older save racing in is kept too)
        const std::lock_guard lk(edits_error_mu_);
        edits_error_.clear();
    }
    panel_->commit_edit();   // F28 (c): the last typed value and a held drag are steps, saved below
    panel_->end_drag();
    meta_panel_->commit();   // final review I1: typed metadata too, before edits_ and the journal are reset (the title-bar X and Alt+F4 move no focus)
    grid_head_->commit_search();   // plan 26: and a typed search text
    end_film();   // plan 14b: it reads the store, the cache and the catalog's folder: first
    filmstrip_->set_marks(nullptr);   // the edited marks read the store: they end first
    grid_->set_marks(nullptr);
    edited_marks_.reset();
    journal_ = std::make_unique<LibraryJournal>(std::filesystem::path{});   // the catalog's is written already (at each change)
    edits_.reset();   // flushed (~EditStore), its write thread ended
    show_history();   // Grid: Undo / Redo follow the (now empty) journal
    index_busy_ = false;   // plan 14c task 5: the readers stop after their photo and write their shards, into the catalog still locked
    index_ahead_ = false;  // plan 28
    index_batch_.clear();
    index_ahead_watch_.stop();
    end_missing();
    missing_.clear();
    missing_done_ = {};
    filmstrip_->set_missing({});
    grid_->set_missing({});
    index_ = make_index({});
    show_busy();
    use_thumbs(make_thumbs({}));
    catalog_.reset();
    ai_catalog_.clear();
    if (ai_) ai_->refuse();
    relink_stuck_ = false;
    sync_originals();
    reload_collections();   // plan 14c task 3: none without a catalog
    reload_metadata();      // plan 25 task 4
    if (is_collection_source_key(filter_key_)) leave_shown_collection();   // T3-4
    const std::lock_guard lk(edits_error_mu_);
    return std::exchange(edits_error_, {});
}

// P14-R6: the open photo's change committed and saved, then every record written; empty when all is written. A record
// blocked this run (F28: save_record writes nothing) is a failure too, its text returned. EditStore::flush reports a
// failed write through on_error (edits_error_), which runs on the write thread; flush() waits for that thread, so the
// text is there when it returns: cleared before, read after.
std::wstring MainWindow::flush_records() {
    panel_->commit_edit();
    panel_->end_drag();   // the commits above saved the record (settings_changed); an unchanged one is not written again (T7-1)
    if (!edits_) return {};
    const std::wstring* why = blocked();
    const std::wstring blocked_text = why && (history_.steps() > 0 || recorded_) ? *why : std::wstring();
    {
        const std::lock_guard lk(edits_error_mu_);
        edits_error_.clear();
    }
    edits_->flush();   // also with the open record blocked: the other photos' pending writes are waited for
    if (!blocked_text.empty()) return blocked_text;
    const std::lock_guard lk(edits_error_mu_);
    return edits_error_.empty() ? std::wstring() : edits_error_text(edits_error_);
}

void MainWindow::save_catalog() {
    if (!catalog_ || reject_while_busy()) return;
    if (const std::wstring problem = flush_records(); !problem.empty()) return set_status(problem);
    const QTime now = QTime::currentTime();
    set_status(saved_text(now.hour(), now.minute()));
}

bool MainWindow::save_catalog_as(const std::filesystem::path& target) {
    if (!catalog_ || reject_while_busy()) return false;
    const auto fail = [this](const std::wstring& text) {   // the info line and a box; nothing has changed
        set_status(text);
        if (show_box) show_box(*error_box(QString::fromStdWString(text), this));
        return false;
    };
    if (const std::wstring problem = flush_records(); !problem.empty()) return fail(problem);   // no copy
    std::filesystem::path to;
    try {
        to = catalog_path_from(target);
        catalog_->save_as(to);
    } catch (const std::exception& e) {
        return fail(std::wstring(app::tr(Str::ErrorCatalogSaveAs)) + widen(e.what()));
    }
    if (!open_catalog(to, false)) {   // the copy is there but would not open: the window stays on the old catalog
        if (show_box) show_box(*error_box(QString::fromStdWString(catalog_problem_), this));
        return false;
    }
    set_status(std::wstring(app::tr(Str::StatusSavedAs)) + catalog_->name());
    return true;
}

// ---- plan 27 task 4: File > Import… (R1, R3, R9..R12, A1) ----

void MainWindow::import_dialog() {
    if (!catalog_ || reject_while_busy()) return;
    ImportDialog dlg(isVisible() ? this : nullptr, catalog_->dir().parent_path(), import_, catalog_->photos());
    dlg.drives = list_drives;   // I1: the destination may not be on the drive that holds the source
    if (import_pickers) import_pickers(dlg);   // selftests: fakes for the Explorer pickers
    // owner H3 (2026-12-20): the small window opens empty; Windows' own pickers open on Choose Photos… / Choose Folder…
    set_import_running(true);   // plan 28 (R19): the idle index-ahead yields while the window (and its copy) is open
    try {
        if (show_import) show_import(dlg);
        else dlg.exec();
    } catch (...) {
        set_import_running(false);
        throw;
    }
    set_import_running(false);
    if (dlg.result()) finish_import(*dlg.result(), dlg.options());   // Cancel on the confirm page: no result, nothing changes (app.json too)
}

// R9, R10, R11, R12. Nothing here touches the journal: an import is not an undo step.
void MainWindow::finish_import(const ImportResult& r, const ImportOptions& opts) {
    const std::filesystem::path old_source = import_.source;
    import_ = opts;   // R12: Import was pressed
    const auto lower = [](const std::filesystem::path& p) { return std::filesystem::path(QString::fromStdWString(p.wstring()).toLower().toStdWString()); };
    for (const Drive& d : list_drives()) {   // M1 (R12): a source on a removable drive is not remembered (the next USB disk may get the same letter)
        const std::filesystem::path rel = lower(opts.source).lexically_relative(lower(d.root));
        if (!d.root.empty() && !rel.empty() && *rel.begin() != L"..") import_.source = old_source;
    }
    save_config();
    std::wstring problem;
    if (catalog_ && !r.ready.empty()) {
        std::vector<PhotoRef> moved;
        problem = catalog_copies(true, r.ready, moved);
        const std::filesystem::path file = catalog_->library_dir() / L"last_import.json";
        try {
            std::error_code ec;
            std::filesystem::create_directories(file.parent_path(), ec);
            write_last_import(file, r.ready);
        } catch (const std::exception& e) {   // the row is what the file says: it stays as it was
            problem += (problem.empty() ? L"" : L"  ") + std::wstring(app::tr(Str::ErrorCatalogSave)) + widen(e.what());
        }
        last_import_ = read_last_import(file);
        if (!filters_.lock) {   // a new batch is shown whole, not through the filter the last one had (Lock Filter keeps the locked one)
            filters_.remember(std::string(kImportSourceKey), PhotoFilter{});
            save_filters();
        }
        show_previous_import();
    }
    const std::wstring done = qtr(Str::ImportDone)
                                  .arg(photos_text(r.ready.size()), photos_text(r.copied), QString::number(r.reused))
                                  .toStdWString();
    std::wstring text = done;
    if (r.stop == ImportStop::Cancelled) text = std::wstring(app::tr(Str::ImportCancelled)) + (r.ready.empty() ? L"" : L"  " + done);
    else if (r.stop == ImportStop::SourceGone) text = std::wstring(app::tr(Str::ImportStoppedGone)) + L"  " + done;
    else if (r.stop == ImportStop::DiskFull) text = std::wstring(app::tr(Str::ImportStoppedFull)) + L"  " + done;
    if (!problem.empty()) text += L"  " + problem;
    set_status(text);

    // One notice for what the line has no room for: a stop, failures, a temp file left behind, a copy with a new name
    const bool stopped = r.stop == ImportStop::SourceGone || r.stop == ImportStop::DiskFull;
    const bool warn = stopped || !r.failed.empty() || !r.temp_left.empty();
    if (!warn && r.renamed.empty()) return;
    QStringList head, lines;
    if (stopped) head << qtr(r.stop == ImportStop::SourceGone ? Str::ImportStoppedGone : Str::ImportStoppedFull);
    else if (r.stop == ImportStop::Cancelled) head << qtr(Str::ImportCancelled);
    if (r.not_done > 0) head << qtr(Str::ImportNotCopied).arg(qulonglong(r.not_done));
    for (const std::filesystem::path& t : r.temp_left) lines << qtr(Str::ImportTempLeft).arg(QString::fromStdWString(t.wstring()));
    for (const ImportFailure& f : r.failed) lines << QString::fromStdWString(f.file.filename().wstring() + L": " + f.why);
    for (const auto& [from, to] : r.renamed)
        lines << qtr(Str::ImportRenamed).arg(QString::fromStdWString(from.filename().wstring()), QString::fromStdWString(to.filename().wstring()));
    constexpr qsizetype kLinesShown = 10;
    const qsizetype more = lines.size() - kLinesShown;
    if (more > 0) {
        lines = lines.mid(0, kLinesShown);
        lines << qtr(Str::ImportMore).arg(qulonglong(more));
    }
    QString body = head.join(QLatin1Char('\n'));
    if (!lines.isEmpty()) body += (body.isEmpty() ? QString() : QStringLiteral("\n\n")) + lines.join(QLatin1Char('\n'));
    QMessageBox box(warn ? QMessageBox::Warning : QMessageBox::Information, qtr(Str::ImportTitle), body, QMessageBox::NoButton, isVisible() ? this : nullptr);
    box.setTextFormat(Qt::PlainText);
    box.addButton(qtr(Str::Ok), QMessageBox::AcceptRole);
    if (show_box) show_box(box);
}

std::vector<PhotoRef> MainWindow::previous_import_photos() const {
    std::vector<PhotoRef> out;
    if (!catalog_ || last_import_.empty()) return out;
    std::unordered_set<std::wstring> in;
    for (const std::filesystem::path& p : last_import_) in.insert(wide(p));
    for (const PhotoRef& r : catalog_->photos())
        if (in.contains(wide(member_path(r)))) out.push_back(r);
    return out;
}

// R11: the photos of the last import that are in the list now, in the catalog's order; the filter is the source's own (FilterBook)
void MainWindow::show_previous_import() {
    if (!catalog_ || reject_while_busy(false)) return;
    set_source(Source{std::wstring(app::tr(Str::ImportPrevious)), previous_import_photos()}, 0, true, std::string(kImportSourceKey));
    if (source_.photos.empty() && !photo_.empty()) {   // the last import was all taken out of the list: no photo is open
        ++generation_;
        show_no_photo();
    }
}

// plan 28 (R15): the record and the journal's entries follow the file's new size and time before the list does; a `to` that has a record already
// (another file version's edits) moves nothing. Again-safe, so a throw after this leaves the list old and the next open does it again.
FollowResult MainWindow::follow_files(const std::vector<PhotoRef>& now, std::wstring& problem) {
    FollowResult f = follow_changed_files(now, catalog_->photos(), *edits_, journal_.get());
    files_followed(f, now, problem);
    return f;
}

void MainWindow::files_followed(const FollowResult& f, const std::vector<PhotoRef>& now, std::wstring& problem) {
    if (problem.empty() && !f.kept_old.empty()) problem = std::wstring(app::tr(Str::StatusFileChangedKept));
    if (!f.failed.empty()) problem = std::wstring(app::tr(Str::ErrorEditsSave)) + widen(f.failed);
    if (!f.changed || photo_.empty()) return;
    const auto here = [this](const PhotoRef& p) { return p.path == ref_.path; };
    if (std::ranges::any_of(f.kept_old, [this](const PhotoRef& p) { return same_photo_id(p, ref_); }) || std::ranges::any_of(f.stays, here)) return;
    if (const auto it = std::ranges::find_if(now, here); it != now.end()) ref_.size = it->size, ref_.mtime_ms = it->mtime_ms;
}

bool MainWindow::refresh_listed(size_t i, std::wstring& problem) {
    const PhotoRef old = source_.photos[i];
    PhotoRef now = photo_ref(old.path);
    now.copy = old.copy;   // plan 16: a copy has the file's size and time
    if (now == old || (now.size == 0 && now.mtime_ms == 0)) return false;   // same, or unreadable (the load says why)
    if (edits_ && !follow_files({master_of(now)}, problem).stays.empty()) return false;
    try {
        catalog_->replace_photo(master_of(old), master_of(now));   // the file's copies follow its master (P16-R3)
        index_ahead_empty_ = {};   // the photo's size and time are new: its index entry is stale and is read ahead again
    } catch (const std::exception& e) {   // the memory list has it all the same
        problem = std::wstring(app::tr(Str::ErrorCatalogSave)) + widen(e.what());
    }
    for (std::vector<PhotoRef>* list : {&source_.photos, &all_photos_, &source_base_})   // plan 14b, 14c task 5; plan 16: the file's master and every copy
        for (PhotoRef& p : *list)
            if (p.path == old.path) p.size = now.size, p.mtime_ms = now.mtime_ms;
    filmstrip_->set_photos(source_.photos);   // the keys of the strips are made from the values (selection and scroll restart)
    grid_->set_photos(source_.photos);
    return true;
}

// ---- plan 28 task 3: relink (R2, R13, R14, R19) ----

std::wstring relink_skip_text(RelinkSkipWhy why) {
    switch (why) {
        case RelinkSkipWhy::FromNotListed: return std::wstring(app::tr(Str::RelinkSkipNotListed));
        case RelinkSkipWhy::FromRecordUnreadable: return std::wstring(app::tr(Str::RelinkSkipRecordUnreadable));
        case RelinkSkipWhy::FromStoreReadOnly: return std::wstring(app::tr(Str::RelinkSkipStoreReadOnly));
        case RelinkSkipWhy::ToListed: return std::wstring(app::tr(Str::RelinkSkipListed));
        case RelinkSkipWhy::ToHasRecord: return std::wstring(app::tr(Str::RelinkSkipHasEdits));
        case RelinkSkipWhy::ToHasMetadata:
        case RelinkSkipWhy::ToInCollection: return std::wstring(app::tr(Str::RelinkSkipHasKeywords));
        case RelinkSkipWhy::ToGone: return std::wstring(app::tr(Str::RelinkSkipGone));
        case RelinkSkipWhy::ToInBatch: return std::wstring(app::tr(Str::RelinkSkipInBatch));
    }
    return {};
}

HeaderReader MainWindow::relink_reader() const {
    if (index_reader) return index_reader;
    return [](const std::filesystem::path& p) { return raw::read_header(p); };
}

std::vector<std::pair<std::filesystem::path, std::filesystem::path>> MainWindow::relink_cache_moves(const RelinkPair& pair) {
    if (!catalog_ || !edits_) return {};
    std::optional<PhotoRecord> record;
    try {
        record = edits_->load(pair.to);   // the record is under the new key once the engine has run
    } catch (const std::exception&) {   // unreadable: as no record (only the grid thumbnail moves)
    }
    return cache_moves(pair, catalog_->previews_dir(), record, thumb_ae(), gamut_.load(), engine_stamp());
}

void MainWindow::set_import_running(bool on) {
    import_running_ = on;
    if (on) stop_index_ahead();
}

bool MainWindow::heavy_drag() const {
    return drag_for_test || (panel_ && panel_->dragging()) || (canvas_ && canvas_->dragging());
}

int64_t MainWindow::idle_ms() const { return idle_clock ? idle_clock() : input_clock_.elapsed(); }

void MainWindow::drop_index_ahead() {
    index_ahead_ = false;
    index_batch_.clear();
    index_ahead_watch_.stop();
}

void MainWindow::stop_index_ahead() {
    if (!index_ahead_) return;
    drop_index_ahead();
    index_->want({}, false);   // the photo being read is finished, the rest of the batch is asked for again later
}

void MainWindow::index_ahead_ended() {
    if (!index_ahead_ || index_->busy()) return;
    if (index_->progress().second == index_batch_.size())   // the batch's own end: its photos are tried (a replaced batch's are not)
        for (const PhotoRef& p : index_batch_) index_tried_.insert(wide(p.path));
    index_ahead_ = false;
    index_batch_.clear();
    index_ahead_watch_.stop();
}

void MainWindow::index_ahead_tick() {
    if (!catalog_ || !index_) return;
    const bool others = index_busy_ || library_busy() || import_running_ || relinking_ || exporting() || heavy_drag();
    if (index_ahead_) {   // a batch is in flight: a thing that must come first ends it
        if (others) stop_index_ahead();
        return;
    }
    if (others || index_->busy() || idle_ms() < 5000) return;   // the sort's index and the Info card's one-photo read always come first
    if (missing_running_ > 0) return;   // final review M4: the missing set is not known yet (a dead share's photos would hold the one index thread)
    const auto empty_key = std::make_tuple(static_cast<const void*>(catalog_.get()), catalog_->photos().size(), index_tried_.size(), missing_.size());
    if (empty_key == index_ahead_empty_) return;   // the last scan found nothing and nothing changed since
    std::vector<PhotoRef> batch;
    for (const PhotoRef& p : catalog_->photos()) {
        if (p.copy != 0 || index_tried_.contains(wide(p.path)) || missing_.contains(wide(p.path)) ||   /* catalog paths are normal_path already (Catalog::open normalises, catalog.cpp:186; add_photos' callers give normal paths) */ index_->get(p)) continue;
        batch.push_back(p);
        if (batch.size() == 200) break;
    }
    if (batch.empty()) {
        index_ahead_empty_ = empty_key;
        return;
    }
    index_batch_ = batch;
    index_ahead_ = true;
    index_ahead_watch_.start();
    index_->want(batch, false);
}

// Final review M3: one check thread's own state. The window lets go of a check (window = nullptr under mu); from then on the thread never touches it.
struct MainWindow::MissingCheck {
    std::atomic<bool> stop{false};
    std::mutex mu;
    std::condition_variable cv;
    MainWindow* window = nullptr;   // nullptr: let go
    bool done = false;              // missing_paths returned
    bool posted = false;            // its answer is queued to the window (that answer counts missing_running_ down)
};

void MainWindow::end_missing() {
    if (const std::shared_ptr<MissingCheck> check = std::exchange(missing_check_, nullptr)) {
        check->stop = true;
        std::unique_lock lk(check->mu);
        // a check stuck in exists() of a dead network share is let go after a short wait, its answer dropped: the window never waits for Windows' timeout
        check->cv.wait_for(lk, std::chrono::milliseconds(200), [&] { return check->done; });
        check->window = nullptr;
        if (!check->posted) --missing_running_;   // no answer will come
        const bool done = check->done;
        lk.unlock();
        if (done) missing_thread_.join();
        else missing_thread_.detach();   // it holds only its own state (check, the photos) and ends when Windows answers
    }
    ++missing_serial_;   // an answer in flight is dropped
}

void MainWindow::check_missing(std::vector<PhotoRef> photos, bool full) {
    if (!catalog_) return;
    if (missing_running_ > 0 && !full) {   // an older check is not answered yet: one full check of the whole list covers both
        full = true;
        photos = catalog_->photos();
    }
    end_missing();
    const uint64_t serial = missing_serial_;
    auto check = std::make_shared<MissingCheck>();
    check->window = this;
    missing_check_ = check;
    ++missing_running_;
    missing_thread_ = std::thread([this, check, photos = std::move(photos), full, serial] {
        std::unordered_set<std::wstring> found = missing_paths(photos, check->stop);
        std::vector<std::wstring> checked;   // the master paths this check looked at (a partial check changes only these)
        if (!full)
            for (const PhotoRef& p : photos) checked.push_back(wide(p.path));   // the catalog's spelling, as missing_paths keeps it
        const std::lock_guard lk(check->mu);
        check->done = true;
        check->cv.notify_all();
        if (!check->window) return;   // let go: `this` may be gone
        check->posted = true;
        QMetaObject::invokeMethod(
            this,
            [this, serial, full, found = std::move(found), checked = std::move(checked)]() mutable {
                guarded(*this, [&] {
                    --missing_running_;
                    if (serial != missing_serial_) return;
                    if (full) {
                        missing_ = std::move(found);
                    } else {
                        for (const std::wstring& c : checked) missing_.erase(c);
                        missing_.insert(found.begin(), found.end());
                    }
                    missing_changed();
                    if (missing_done_) std::exchange(missing_done_, {})();   // find_missing_photos waited for this answer
                });
            },
            Qt::QueuedConnection);
    });
}

// plan 28 task 5 (R3): what the window shows of the missing set. A shown Missing Photos source follows it; the last photo gone from it, All Photos is shown.
void MainWindow::missing_changed() {
    if (filmstrip_) filmstrip_->set_missing(missing_);
    if (grid_) grid_->set_missing(missing_);
    if (filter_key_ == kMissingSourceKey && catalog_) {
        const std::vector<PhotoRef> now = missing_photos();
        if (now.empty()) {
            show_catalog_photos();   // as leave_collection_source: the row is gone, the photo open stays
            if (filter_key_ == kMissingSourceKey) show_collections();
            return;
        }
        if (now != source_base_) {
            source_base_ = now;
            apply_sort();
        }
    }
    show_collections();
}

std::vector<PhotoRef> MainWindow::missing_photos() const {
    std::vector<PhotoRef> out;
    if (!catalog_ || missing_.empty()) return out;
    for (const PhotoRef& p : catalog_->photos())
        if (missing_.contains(wide(p.path))) out.push_back(p);   // catalog paths are normal_path already (Catalog::open normalises; add_photos' callers give normal paths)
    return out;
}

// plan 28 task 5 (R3): the Collections row's source
void MainWindow::show_missing_photos() {
    if (!catalog_ || reject_while_busy(false)) return;
    set_source(Source{std::wstring(app::tr(Str::MissingPhotos)), missing_photos()}, 0, true, std::string(kMissingSourceKey));
    if (source_.photos.empty() && !photo_.empty()) {   // nothing is missing any more: no photo is open
        ++generation_;
        show_no_photo();
    }
}

// C7: at catalog open, after the stores are read and before anything saves: an interrupted relink (library\relink.json) is finished. Never throws.
std::wstring MainWindow::finish_pending_relink(const RelinkHooks& hooks) {
    relink_stuck_ = false;
    if (!catalog_ || !edits_ || !journal_) return {};
    RelinkStores st{*catalog_, *edits_, *journal_, metadata_, collections_, catalog_->library_dir() / L"relink.json", catalog_->library_dir() / L"last_import.json"};
    try {
        const std::optional<std::wstring> why = finish_relink(st, hooks);
        if (!why) return {};
        return std::wstring(app::tr(why->empty() ? Str::StatusRelinkFinished : Str::StatusRelinkUnreadable));
    } catch (const std::exception&) {   // std::runtime_error, std::logic_error, RecordError: the intent stays and the next open tries again
        relink_stuck_ = true;   // final review I3: until then nothing writes a record, a journal group or a list change (half the photos are moved)
        return std::wstring(app::tr(Str::StatusRelinkNotFinished));
    }
}

void MainWindow::run_relink(std::vector<RelinkPair> pairs, std::function<void(size_t, const std::vector<RelinkSkip>&)> done) {
    if (!done) done = [](size_t, const std::vector<RelinkSkip>&) {};
    if (!catalog_ || !edits_) {
        set_status(Str::InfoNoCatalog);
        return done(0, {});
    }
    if (pairs.empty() || relinking_ || reject_while_busy()) return done(0, {});
    stop_index_ahead();   // R19: the readers of the batch stop after their photo
    // R14: the open photo's History is in its record before the engine moves the record (steps held in memory only, a typed value, a held drag)
    std::optional<PhotoRef> open_from;
    if (!photo_.empty())
        for (const RelinkPair& p : pairs)
            if (p.from == ref_) open_from = p.from;
    save_open_for_move(open_from.has_value());   // before relinking_, which refuses the step of a typed value
    relinking_ = true;
    if (const std::wstring problem = flush_records(); !problem.empty()) {
        relinking_ = false;
        set_status(problem);
        return done(0, {});
    }
    for (const RelinkPair& p : pairs) coming_.push_back(p.to);   // plan 31: a running export never writes over a found file, from now on
    sync_originals();
    // C1: the engine works on COPIES of the four stores that have no lock (the UI keeps reading the originals meanwhile); `after` moves the copies back on the UI thread,
    // on success and on failure alike (a copy holds exactly what was done on disk). The EditStore locks itself and is used as it is.
    struct Run {
        std::vector<RelinkSkip> skipped;
        size_t moved = 0, planned = 0;   // planned: the masters relink_catalog was given
        bool failed = false;
        std::unique_ptr<Catalog> catalog;
        std::unique_ptr<LibraryJournal> journal;
        std::unique_ptr<MetadataStore> metadata;
        std::unique_ptr<CollectionStore> collections;
    };
    auto run = std::make_shared<Run>();
    const Catalog* const run_catalog = catalog_.get();   // N1: `after` may be delivered after the catalog was closed or switched
    run->catalog = catalog_->list_copy();
    run->journal = std::make_unique<LibraryJournal>(*journal_);
    run->metadata = std::make_unique<MetadataStore>(metadata_);
    run->collections = std::make_unique<CollectionStore>(collections_);
    const RelinkHooks hooks{std::exchange(relink_crash, {})};
    const std::filesystem::path library = catalog_->library_dir();
    const auto body = [this, pairs, hooks, run, library](RecordAccess& acc) {   // any thread: only the copies and the EditStore are touched
        RelinkStores st{*run->catalog, *edits_, *run->journal, *run->metadata, *run->collections, library / L"relink.json", library / L"last_import.json"};
        try {
            const std::optional<std::wstring> old = finish_relink(st);   // an interrupted one first, so the skipped list below is complete
            if (old && !old->empty()) throw std::runtime_error("relink.json");
            RelinkCheck c = check_relink(pairs, st);
            run->skipped = c.skipped;
            if (c.go.empty()) return;
            for (const RelinkPair& p : c.go)
                if (p.from.copy == 0) ++run->planned;
            relink_catalog(c.go, st, hooks);
            run->moved = run->planned;
            std::vector<std::pair<std::filesystem::path, std::filesystem::path>> moves;   // R13: after the confirmation, not part of the intent
            for (const RelinkPair& p : c.go) {
                if (acc.load) acc.load(p.from);   // the worker's progress counts one per pair
                for (auto& m : relink_cache_moves(p)) moves.push_back(std::move(m));
            }
            rename_caches(library.parent_path() / L"previews", moves);
        } catch (const std::exception&) {   // std::runtime_error, std::logic_error, RecordError: the intent stays; the next open finishes it
            run->failed = true;
        }
    };
    const auto after = [this, pairs, run, open_from, done, run_catalog, hooks] {
        relinking_ = false;
        coming_.clear();
        if (catalog_.get() != run_catalog) return done(run->moved, run->skipped);   // N1: the catalog is closed or another one; the disk and the intent hold the result
        *journal_ = std::move(*run->journal);   // C1: what the engine did, success or not (the disk and the intent agree with it)
        metadata_ = std::move(*run->metadata);
        collections_ = std::move(*run->collections);
        catalog_->adopt_list(std::move(*run->catalog));
        if (batch_) sync_originals();   // plan 31: the photos under their new paths
        if (run->failed) {   // final review I3: once more at once (a lock or a full disk may have passed); else edits are refused until the catalog opens again
            finish_pending_relink(hooks);
            if (!relink_stuck_ && !std::filesystem::exists(catalog_->library_dir() / L"relink.json")) {
                run->failed = false;
                run->moved = run->planned;
            }
        }
        QElapsedTimer refresh_clock;
        refresh_clock.start();
        relink_refresh(pairs, open_from);
        relink_refresh_ms = refresh_clock.elapsed();
        QString text = run->failed ? qtr(Str::StatusRelinkNotFinished) : qtr(Str::StatusRelinked).arg(photos_text(run->moved));
        const auto masters_skipped = std::count_if(run->skipped.begin(), run->skipped.end(), [](const RelinkSkip& s) { return s.from.copy == 0; });   // the same unit as "Relinked": originals
        if (!run->failed && masters_skipped) text += QStringLiteral(" ") + qtr(Str::StatusRelinkSkipped).arg(qulonglong(masters_skipped));
        set_status(text.toStdWString());
        done(run->moved, run->skipped);
    };
    if (pairs.size() <= LibraryWorker::kInlineMax) {
        RecordAccess acc{[](const PhotoRef&) { return std::optional<PhotoRecord>{}; }, [](PhotoRecord) {}};
        body(acc);
        return after();
    }
    busy_work_ = Str::WorkRelinking;
    worker_->submit(
        [body](RecordAccess& acc) {
            body(acc);
            return GroupResult{};
        },
        RecordAccess{[](const PhotoRef&) { return std::optional<PhotoRecord>{}; }, [](PhotoRecord) {}}, pairs.size(),
        [this, after](GroupResult) { records_moved(after); }, this);
    busy_timer_.start();
    show_busy();
}

void MainWindow::save_open_for_move(bool moves) {
    panel_->commit_edit();
    panel_->end_drag();
    meta_panel_->commit();   // final review I1: refused while the job runs, and then replaced by the stored text
    if (!moves) return;
    if (!photo_.empty() && decoded_ && pending_from_) {
        try {
            use_ae(std::nullopt, /*leaving=*/true);
        } catch (const std::exception&) {   // the record keeps the values it has
        }
    }
    save_record(false);
}

void MainWindow::records_moved(const std::function<void()>& after) {
    guarded(*this, [&] {
        busy_timer_.stop();   // the op is over: the bar goes before the result is told
        strip_card_->set_busy(-1, {});
        busy_line_->set_fraction(-1);
        // the worker's busy flag is cleared when this returns: the window's own changes (a shown collection, show_index) run one turn later, relinking_ still refuses input
        QTimer::singleShot(0, this, [this, after] {
            guarded(*this, [&] {
                after();
                flush_film_changed();
                sync_film_gate();
            });
        });
    });
}

// R14, R13 memory part, R2: what the window holds after the engine. `pairs` are the ones asked for; the ones the catalog's list shows moved
// (`to` listed, `from` not) are the ones that took effect, whatever the run's end (a stage that failed later leaves the list as it is).
void MainWindow::relink_refresh(const std::vector<RelinkPair>& pairs, const std::optional<PhotoRef>& open_from) {
    if (!catalog_) return;
    std::unordered_set<std::string> listed;
    for (const PhotoRef& p : catalog_->photos()) listed.insert(photo_key(p));
    std::unordered_map<std::string, PhotoRef> to_of;   // photo_key(from) -> to
    std::vector<PhotoRef> touched;                     // the new masters (the missing set looks at them again)
    for (const RelinkPair& p : pairs) {
        if (listed.contains(photo_key(p.from)) || !listed.contains(photo_key(p.to))) continue;
        to_of[photo_key(p.from)] = p.to;
        if (p.to.copy == 0) touched.push_back(p.to);
    }
    // the stores the engine changed in place: read again, the shown numbers follow (C7)
    last_import_ = read_last_import(catalog_->library_dir() / L"last_import.json");
    reload_metadata();   // also search_facts_.clear()
    sync_originals();
    if (edited_marks_) edited_marks_->clear();   // keys changed: the visible cells are read again, under the new ones
    for (auto it = last_photos_.begin(); it != last_photos_.end(); ++it) {   // the catalog's last photo follows
        if (it->first != last_photo_key(catalog_->dir())) continue;
        for (const RelinkPair& p : pairs)
            if (to_of.contains(photo_key(p.from)) && it->second.path == p.from.path && it->second.copy == p.from.copy)
                it->second = LastPhoto{p.to.path, p.to.copy};
    }
    std::optional<PhotoRef> open_to;
    if (open_from) {
        if (const auto it = to_of.find(photo_key(*open_from)); it != to_of.end()) open_to = it->second;
    }
    if (open_to) ref_ = *open_to;   // the strips and the filter keep it; the photo is opened again below
    if (!to_of.empty()) {
        std::vector<PhotoRef> picked;   // the selection and its anchor, as photos
        std::optional<PhotoRef> anchor;
        const Selection sel = filmstrip_->selection();
        for (const size_t i : sel.indices())
            if (i < source_.photos.size()) picked.push_back(source_.photos[i]);
        if (sel.anchor() && *sel.anchor() < source_.photos.size()) anchor = source_.photos[*sel.anchor()];
        const auto restore_selection = [&] {   // the same photos stay picked: O(n + k), one pass over the new list
            Selection now;
            std::vector<size_t> indices;
            std::optional<size_t> anchor_at;
            const auto member_of = [&](const PhotoRef& p) {   // the picked photo's (path, copy) after the relink
                const auto it = to_of.find(photo_key(p));
                return wide(member_path(it != to_of.end() ? it->second : p));
            };
            std::unordered_set<std::wstring> picked_members;
            for (const PhotoRef& p : picked) picked_members.insert(member_of(p));
            const std::wstring anchor_member = anchor ? member_of(*anchor) : std::wstring();
            for (size_t i = 0; i < source_.photos.size(); ++i) {
                const std::wstring m = wide(member_path(source_.photos[i]));
                if (picked_members.contains(m)) indices.push_back(i);
                if (anchor && m == anchor_member) anchor_at = i;
            }
            now.restore(indices, anchor_at);
            filmstrip_->selection() = now;
            grid_->selection() = now;
            filmstrip_->update();
            grid_->update();
        };
        if (collection_id_ != 0) {   // a shown collection is read from its (changed) members; set_source opens the open photo again
            show_collections();
            refresh_collection_source();
            restore_selection();
        } else {
            const auto remap = [&](std::vector<PhotoRef> list) {   // an entry whose file moved takes the new values; a merged one is listed once
                std::unordered_set<std::string> seen;
                std::vector<PhotoRef> out;
                for (PhotoRef& p : list) {
                    if (const auto it = to_of.find(photo_key(p)); it != to_of.end()) p = it->second;
                    if (seen.insert(photo_key(p)).second) out.push_back(std::move(p));
                }
                return out;
            };
            source_base_ = filter_key_ == kCatalogSourceKey ? catalog_->photos() : remap(source_base_);
            const bool wait = index_missing();   // a sort by time waits for the index of the new paths
            all_photos_ = wait ? source_base_ : ordered_photos();
            rebuild_filtered();   // the open photo (ref_, already the new one) stays; scroll is carried; the old selection is lost (its photos have new paths)
            restore_selection();
            show_collections();
            if (wait) start_index();
            if (open_to) show_index(current_, true);   // R14: the photo again, from the record under its new key
        }
    } else {
        show_collections();
    }
    if (edited_marks_) edited_marks_->want_all(all_photos_);
    if (film_) want_thumbs();
    if (!touched.empty()) check_missing(touched, false);   // R2: the paths the relink touched
    index_ahead_empty_ = {};
}

// ---- plan 28 task 5: Locate…, Find Missing Photos… (R7, R8, R9, R20) ----

MissingPhoto MainWindow::missing_photo(const PhotoRef& master) const {
    return {master, index_ ? index_->get(master) : std::optional<IndexEntry>{}};
}

// R7. One snapshot of the catalog's list (and of the plain collections' members) per marker: a file is in_catalog when the list has a master of its path, and
// untouched when that master has no record (one that cannot be read counts as one), no keywords or Metadata, no collection, no copy.
std::function<RelinkCandidate(const PhotoRef&)> MainWindow::relink_marker() const {
    struct Snapshot {
        std::unordered_map<std::wstring, PhotoRef> masters;
        std::unordered_set<std::wstring> with_copies, members, with_meta;   // with_meta: keywords or Metadata (the worker must not read the live store)
    };
    auto snap = std::make_shared<Snapshot>();
    if (catalog_)
        for (const PhotoRef& p : catalog_->photos()) {
            if (p.copy == 0) snap->masters.emplace(wide(p.path), p);
            else snap->with_copies.insert(wide(p.path));
        }
    for (const auto& [key, value] : metadata_.all())   // the keys are normal_path's already; one pass over the store, not one lookup per photo
        if (!value.empty()) snap->with_meta.insert(key);
    for (const Collection& c : collections_.list())
        for (const std::filesystem::path& m : c.photos) snap->members.insert(wide(m));
    EditStore* const edits = edits_.get();   // self-locking: the only live store the marker reads (it may run on the worker)
    return [edits, snap](const PhotoRef& file) {
        RelinkCandidate c;
        c.file = file;
        const auto it = snap->masters.find(wide(normal_path(file.path)));
        if (it == snap->masters.end()) return c;
        c.in_catalog = true;
        const PhotoRef& listed = it->second;
        bool touched = snap->with_copies.contains(wide(listed.path)) || snap->members.contains(wide(listed.path));
        if (!touched) {
            try {
                touched = edits && edits->load(listed).has_value();
            } catch (const std::exception&) {
                touched = true;
            }
        }
        if (!touched) touched = snap->with_meta.contains(wide(normal_path(listed.path)));
        c.untouched = !touched;
        return c;
    };
}

std::vector<RelinkCandidate> MainWindow::relink_candidates(const std::vector<PhotoRef>& files) {
    std::vector<RelinkCandidate> out;
    out.reserve(files.size());
    const auto mark = relink_marker();
    for (const PhotoRef& f : files) out.push_back(mark(f));
    return out;
}

// R9: the groups that were not linked, ten names at most each ("and %1 more"), the Locate hint when a photo needs it. Nothing when every group is empty.
void MainWindow::relink_end_box(const RelinkPlan& plan, const std::wstring& title) {
    const std::pair<const std::vector<PhotoRef>&, Str> groups[] = {{plan.ambiguous, Str::RelinkSumAmbiguous},
                                                                   {plan.differs, Str::RelinkSumDiffers},
                                                                   {plan.needs_locate, Str::RelinkSumLocate},
                                                                   {plan.blocked, Str::RelinkSumBlocked},
                                                                   {plan.not_found, Str::RelinkSumNotFound}};
    constexpr size_t kNamesShown = 10;
    QStringList parts;
    for (const auto& [photos, head] : groups) {
        if (photos.empty()) continue;
        QStringList lines{qtr(head).arg(qulonglong(photos.size()))};
        for (size_t i = 0; i < photos.size() && i < kNamesShown; ++i) lines << QString::fromStdWString(photos[i].path.filename().wstring());
        if (photos.size() > kNamesShown) lines << qtr(Str::ImportMore).arg(qulonglong(photos.size() - kNamesShown));
        parts << lines.join(QLatin1Char('\n'));
    }
    if (parts.isEmpty()) return;
    QString body = parts.join(QStringLiteral("\n\n"));
    if (!plan.needs_locate.empty() || !plan.not_found.empty()) body += QStringLiteral("\n\n") + qtr(Str::RelinkLocateHint);
    QMessageBox box(QMessageBox::Information, QString::fromStdWString(title), body, QMessageBox::NoButton, isVisible() ? this : nullptr);
    box.setTextFormat(Qt::PlainText);
    box.addButton(qtr(Str::Ok), QMessageBox::AcceptRole);
    if (show_box) show_box(box);
}

// The same file by its path: normal_path, the case ignored (as OriginalPaths compares).
static bool same_path_ci(const std::filesystem::path& a, const std::filesystem::path& b) {
    return QString::fromStdWString(normal_path(a).wstring()).compare(QString::fromStdWString(normal_path(b).wstring()), Qt::CaseInsensitive) == 0;
}

// R9. The missing set is read again first ("Checking…"); the window opens when the answer is in.
void MainWindow::find_missing_photos() {
    if (!catalog_ || relinking_ || reject_while_busy()) return;
    const std::wstring before = status();   // N1: put back when the window ends without a relink
    set_status(Str::WorkCheckingPlain);   // the info line while the set is read again (one thread, no progress: no "N / M" that would stand still)
    missing_done_ = [this, before] { find_missing_dialog(before); };
    check_missing(catalog_->photos(), true);
}

void MainWindow::find_missing_dialog(const std::wstring& before) {
    if (!catalog_) return;
    if (relinking_) return set_status(before);
    if (reject_while_busy()) return;
    std::vector<MissingPhoto> targets;   // the picked photos that are missing, else every missing photo (originals; R10 brings the copies)
    std::unordered_set<std::wstring> seen;
    const auto add = [&](const PhotoRef& p) {
        const PhotoRef m = master_of(p);
        if (missing_.contains(wide(m.path)) && seen.insert(wide(m.path)).second) targets.push_back(missing_photo(m));
    };
    for (const size_t i : filmstrip_->selection().indices())
        if (i < source_.photos.size()) add(source_.photos[i]);
    if (targets.empty())
        for (const PhotoRef& p : catalog_->photos())
            if (p.copy == 0) add(p);
    if (targets.empty()) {   // the re-check found nothing missing any more
        set_status(Str::FindNoMissing);
        return show_collections();
    }
    RelinkDialog dlg(isVisible() ? this : nullptr, targets, nearest_existing_folder(targets.front().photo.path), relink_reader(),
                     [this](const std::vector<PhotoRef>& files) { return relink_candidates(files); });
    if (relink_pickers) relink_pickers(dlg);   // selftests: the fake folder window
    QTimer::singleShot(0, &dlg, &RelinkDialog::choose_folder);   // Windows' own folder window opens at once (plan 27's way)
    set_import_running(true);   // the idle index-ahead yields while the window scans
    try {
        if (show_relink) show_relink(dlg);
        else dlg.exec();
    } catch (...) {
        set_import_running(false);
        throw;
    }
    set_import_running(false);
    if (dlg.result() != QDialog::Accepted || !dlg.plan()) return set_status(before);
    const RelinkPlan plan = *dlg.plan();
    run_relink(with_copy_pairs(plan.found, catalog_->photos()), [this, plan](size_t, const std::vector<RelinkSkip>&) {
        relink_end_box(plan, std::wstring(app::tr(Str::RelinkTitle)));
    });
}

// R8: the file window, then the checks; the folder pairing and the relink are locate_continue's.
void MainWindow::locate_photo(size_t i) {
    if (!catalog_ || relinking_ || i >= source_.photos.size() || reject_while_busy()) return;
    const PhotoRef master = master_of(source_.photos[i]);
    if (!missing_.contains(wide(master.path))) return;
    const MissingPhoto m = missing_photo(master);
    const std::wstring title = qtr(Str::LocateTitle).arg(QString::fromStdWString(master.path.filename().wstring())).toStdWString();
    QWidget* const parent = isVisible() ? this : nullptr;
    const auto notice = [&](const QString& text) {
        QMessageBox box(QMessageBox::Information, QString::fromStdWString(title), text, QMessageBox::NoButton, parent);
        box.setTextFormat(Qt::PlainText);
        box.addButton(qtr(Str::Ok), QMessageBox::AcceptRole);
        if (show_box) show_box(box);
    };
    const std::filesystem::path start = nearest_existing_folder(master.path);
    std::filesystem::path picked;
    if (ask_locate_file) {
        picked = ask_locate_file(start, title);
    } else {
        const QString filter = qtr(Str::FilterPhotos) + QStringLiteral(" (") + QString::fromStdWString(photo_patterns()) + QStringLiteral(");;") +
                               qtr(Str::FilterAll) + QStringLiteral(" (*)");
        const QString f = QFileDialog::getOpenFileName(parent, QString::fromStdWString(title), QString::fromStdWString(start.wstring()), filter);
        if (!f.isEmpty()) picked = std::filesystem::path(f.toStdWString()).make_preferred();
    }
    if (picked.empty()) return;   // Cancel: nothing changes
    const PhotoRef file = photo_ref(picked);
    if (!is_photo_file(file.path) || (file.size == 0 && file.mtime_ms == 0)) return notice(qtr(Str::NotPhotoFile));
    if (same_path_ci(file.path, master.path)) {   // the photo's own file (any letter case): the set was stale, look at it again (nothing to link)
        check_missing({master}, false);
        return;
    }
    const std::function<RelinkCandidate(const PhotoRef&)> marker = relink_marker();   // one snapshot for the check here and the pairing in locate_continue
    const RelinkCandidate marks = marker(file);   // R7
    if (marks.in_catalog && !marks.untouched) return notice(qtr(Str::RelinkBlocked));
    if (m.entry) {   // the check of the header: a stored value that differs (or a header that cannot be read) asks the person
        const std::vector<std::wstring> diffs = shot_differences(*m.entry, read_entry(file, relink_reader()));
        if (!diffs.empty()) {
            QStringList lines;
            for (const std::wstring& d : diffs) lines << QString::fromStdWString(d);
            // C16: the legend in the head says which value is which ("catalog / picked file")
            QMessageBox box(QMessageBox::Warning, QString::fromStdWString(title), qtr(Str::RelinkDiffers).arg(lines.join(QLatin1Char('\n'))), QMessageBox::NoButton, parent);
            box.setTextFormat(Qt::PlainText);
            QAbstractButton* yes = box.addButton(qtr(Str::RelinkNow), QMessageBox::AcceptRole);
            QAbstractButton* no = box.addButton(qtr(Str::Cancel), QMessageBox::RejectRole);
            box.setDefaultButton(qobject_cast<QPushButton*>(no));
            if (show_box) show_box(box);
            if (box.clickedButton() != yes) return;
        }
    }
    locate_continue(m, file, marks.in_catalog, marker);
}

// R20, R8 4, R8 5: the missing photos of M's old folder are looked for at the same places of the new folder (no listing; a thread past kInlineMax photos),
// the box offers them, one run_relink does M and the ones taken.
void MainWindow::locate_continue(const MissingPhoto& m, const PhotoRef& file, bool merge, const std::function<RelinkCandidate(const PhotoRef&)>& marker) {
    const std::filesystem::path old_folder = m.photo.path.parent_path(), new_folder = file.path.parent_path();
    QString prefix = QString::fromStdWString(normal_path(old_folder).wstring());
    if (!prefix.endsWith(QChar(kSlash))) prefix += QChar(kSlash);
    std::vector<MissingPhoto> others;   // missing masters under the old folder, M itself left out
    for (const PhotoRef& p : catalog_->photos())
        if (p.copy == 0 && p.path != m.photo.path && missing_.contains(wide(p.path)) &&
            QString::fromStdWString(p.path.wstring()).startsWith(prefix, Qt::CaseInsensitive))
            others.push_back(missing_photo(p));
    const RelinkMatch first{m.photo, master_of(file), merge};
    auto plan = std::make_shared<RelinkPlan>();
    const HeaderReader reader = relink_reader();
    const auto body = [old_folder, new_folder, others, reader, marker, plan](RecordAccess& acc) {
        const auto tick = [&acc] {
            if (acc.load) acc.load(PhotoRef{});   // the worker's progress counts one per missing photo looked at ("Checking… N / M")
        };
        try {
            *plan = pair_folder(old_folder, new_folder, others, reader, marker, tick);
        } catch (const std::exception&) {
            *plan = RelinkPlan{};   // nothing could be paired (out of memory): M alone is linked
        }
    };
    const Catalog* const run_catalog = catalog_.get();
    const auto next = [this, first, plan, run_catalog, title = qtr(Str::LocateTitle).arg(QString::fromStdWString(m.photo.path.filename().wstring()))] {
        if (catalog_.get() != run_catalog) return;   // the catalog was closed or switched meanwhile
        std::vector<RelinkMatch> matches{first};
        {   // M1: a photo whose file is the one just picked for M is not offered again (the engine would skip it)
            std::erase_if(plan->found, [&](const RelinkMatch& f) { return same_path_ci(f.to.path, first.to.path); });
        }
        if (!plan->found.empty()) {   // R8 4
            const QString text = plan->found.size() == 1 ? qtr(Str::RelinkPairBoxOne) : qtr(Str::RelinkPairBox).arg(qulonglong(plan->found.size()));
            QMessageBox box(QMessageBox::Question, title, text, QMessageBox::NoButton, isVisible() ? this : nullptr);
            box.setTextFormat(Qt::PlainText);
            QAbstractButton* all = box.addButton(qtr(Str::RelinkButton).arg(photos_text(plan->found.size() + 1)), QMessageBox::AcceptRole);
            box.addButton(qtr(Str::RelinkOnlyThis), QMessageBox::RejectRole);
            box.setDefaultButton(qobject_cast<QPushButton*>(all));
            if (show_box) show_box(box);
            if (box.clickedButton() == all) matches.insert(matches.end(), plan->found.begin(), plan->found.end());
        }
        run_relink(with_copy_pairs(matches, catalog_->photos()), [this, plan, title](size_t, const std::vector<RelinkSkip>&) {
            RelinkPlan rest = *plan;   // what the pairing could not link; "not found" is the other photos that did not move, not news
            rest.found.clear();
            rest.not_found.clear();
            relink_end_box(rest, title.toStdWString());
        });
    };
    if (others.size() <= LibraryWorker::kInlineMax) {
        RecordAccess acc{[](const PhotoRef&) { return std::optional<PhotoRecord>{}; }, [](PhotoRecord) {}};
        body(acc);
        return next();
    }
    busy_work_ = Str::WorkChecking;
    worker_->submit(
        [body](RecordAccess& acc) {
            body(acc);
            return GroupResult{};
        },
        RecordAccess{[](const PhotoRef&) { return std::optional<PhotoRecord>{}; }, [](PhotoRecord) {}}, others.size(),
        [this, next](GroupResult) {
            guarded(*this, [&] {
                busy_timer_.stop();   // the op is over: the bar goes before the result is told
                strip_card_->set_busy(-1, {});
                busy_line_->set_fraction(-1);
                QTimer::singleShot(0, this, [this, next] { guarded(*this, [&] { next(); }); });   // the worker's busy flag is cleared when this returns
            });
        },
        this);
    busy_timer_.start();
    show_busy();
}

bool MainWindow::open_start_catalog(const std::filesystem::path& first, const std::filesystem::path& fallback,
                                    bool first_start) {
    catalog_fault_.reset();
    if (first.empty()) catalog_problem_ = app::tr(Str::CatalogNoDocuments);   // nothing to try
    else if (open_catalog(first, first_start)) return true;   // fix round 1 (I1): made only at the first start
    std::filesystem::path failed = first;   // the catalog the box is about
    for (;;) {
        // fix round 1 (M3): while the window is hidden, a box of its own (a taskbar button, placed by Windows)
        QMessageBox box(QMessageBox::Warning, qtr(Str::AppName), QString::fromStdWString(catalog_problem_),
                        QMessageBox::NoButton, isVisible() ? this : nullptr);
        box.setTextFormat(Qt::PlainText);
        // Another catalog failed, or the default itself is missing: making it again is then the user's choice (I1)
        const bool offer = !fallback.empty() && (failed.empty() || !same_folder(failed, fallback) ||
                                                 catalog_fault_ == CatalogFault::Missing);
        QAbstractButton* use_default =
            offer ? box.addButton(qtr(Str::CatalogUseDefault), QMessageBox::AcceptRole) : nullptr;
        QAbstractButton* make = box.addButton(qtr(Str::ActNewCatalog), QMessageBox::ActionRole);
        QAbstractButton* pick = box.addButton(qtr(Str::ActOpenCatalog), QMessageBox::ActionRole);
        box.addButton(qtr(Str::CatalogQuit), QMessageBox::RejectRole);   // Esc and the close button too
        if (show_box) show_box(box);
        QAbstractButton* const pressed = box.clickedButton();
        if (pressed && pressed == use_default) {
            if (open_catalog(fallback, true)) return true;
            failed = fallback;
        } else if (pressed && (pressed == make || pressed == pick)) {
            const std::filesystem::path p = choose_catalog(pressed == make);
            if (!p.empty() && open_catalog(p, pressed == make)) return true;
            if (!p.empty()) failed = p;
        } else {
            return false;   // Quit, or nothing pressed
        }
    }
}

std::filesystem::path MainWindow::choose_catalog(bool create) {
    QWidget* const parent = isVisible() ? this : nullptr;   // fix round 1 (M3): the start path's window is hidden
    const QString at = catalog_ ? QString::fromStdWString(catalog_->dir().parent_path().wstring()) : QString();
    if (create) {
        const QString f = QFileDialog::getSaveFileName(parent, qtr(Str::NewCatalogTitle), at, qtr(Str::FilterCatalog));
        return f.isEmpty() ? std::filesystem::path() : catalog_path_from(f.toStdWString());
    }
    const QString f = QFileDialog::getExistingDirectory(parent, qtr(Str::OpenCatalogTitle), at);
    return f.isEmpty() ? std::filesystem::path() : std::filesystem::path(f.toStdWString());
}

void MainWindow::open_catalog_from_menu(const std::filesystem::path& dir, bool create) {
    if (!dir.empty() && !open_catalog(dir, create) && !catalog_declined_ && show_box)
        show_box(*error_box(QString::fromStdWString(catalog_problem_), this));
}

void MainWindow::set_recent_catalogs(std::vector<std::filesystem::path> v) {
    recent_catalogs_ = recent_list(v);
    show_recent_catalogs();
}

void MainWindow::show_recent_catalogs() {
    fill_recent(recent_catalogs_menu_, recent_catalogs_, Str::RecentCatalogsEmpty,
                [this](const std::filesystem::path& p) {
                    guarded(*this, [&] {
                        open_catalog_from_menu(p, false);
                        show_recent_catalogs();   // the open one checked again (a press toggles its entry)
                    });
                });
    // The open one alone checkable and checked (fix round 1, L1: the others draw no empty box, as Recent Folders)
    const QList<QAction*> entries = recent_catalogs_menu_->actions();   // one per path, in order (none: the empty one)
    for (size_t i = 0; i < recent_catalogs_.size() && i < size_t(entries.size()); ++i)
        if (catalog_ && same_folder(catalog_->dir(), recent_catalogs_[i])) {
            entries[qsizetype(i)]->setCheckable(true);
            entries[qsizetype(i)]->setChecked(true);
        }
}

std::unique_ptr<ThumbCache> MainWindow::make_thumbs(const std::filesystem::path& dir) {
    if (on_make_thumbs) on_make_thumbs(dir);   // self-tests (final review M2)
    // On a worker thread: queued to this window, where the key goes to the strip of then (F11) and the strip takes the
    // picture from the cache it holds then (Task 3), never this one by capture.
    const auto ready = [this](const std::string& key) {
        QMetaObject::invokeMethod(
            this,
            [this, key] {
                guarded(*this, [&] {
                    if (!filmstrip_->holds(key)) return;   // an older source's: in the cache only
                    filmstrip_->thumb_ready(key);
                    grid_->thumb_ready(key);   // the same photos
                    if (on_thumb_ready) on_thumb_ready(key);
                });
            },
            Qt::QueuedConnection);
    };
    return std::make_unique<ThumbCache>(dir, ready, ThumbCache::Make(), ThumbCache::kMemoryBytes,
                                        ThumbCache::kWorkers, on_thumb_start);
}

void MainWindow::step(int d) {
    if (reject_while_busy()) return;   // plan 14b
    const int64_t i = int64_t(current_) + d;
    if (i < 0 || i >= int64_t(source_.photos.size())) return;   // at the ends nothing (P9-R7)
    dir_ = d < 0 ? -1 : 1;   // P9-R12: the read-ahead's way
    show_index(size_t(i));
    edit_selection([i](Selection& s) { s.click(size_t(i)); });   // final review I1: as a plain click, so Ctrl+V pastes where the user looks
}

void MainWindow::set_recent_folders(std::vector<std::filesystem::path> v) {
    recent_ = recent_list(v);
    show_recent();
}

void MainWindow::show_recent() {
    fill_recent(recent_menu_, recent_, Str::RecentEmpty,
                [this](const std::filesystem::path& d) { guarded(*this, [&] { open_folder(d); }); });
}

MainWindow::~MainWindow() {
    if (compare_decoder_) compare_decoder_->wait();   // plan 15b: a decode in progress ends (its answer is never handled)
    finish_worker();   // plan 14b: an op over many photos is waited for, not cancelled
    end_missing();     // plan 28: the check thread posts to this window
    if (render_ || loader_) stop_rendering();
}

bool MainWindow::start_rendering(bool validate) {
    // P7-R3: the other threads hand over a copy; it runs later on the UI thread. Calls queued to this window arrive in
    // the order they were made (on_photo before the frames of the Load posted after it). Any thread.
    const auto queued = [this](auto f) {
        QMetaObject::invokeMethod(this, [this, f = std::move(f)] { guarded(*this, f); }, Qt::QueuedConnection);
    };
    RenderEvents events;
    events.frame = [this, queued](const FrameTimes& f) {
        queued([this, f] {
            if (f.kind != JobKind::Export) screen_frame_ = std::chrono::steady_clock::now();
            show_state(f);
            if (render_ && card_stamp_ && render_->lut_generation() != card_stamp_->lut)
                schedule_cards();   // P11-R12: the LUT was rebuilt (the GPU thread did it before this frame)
            // Task 7 fix round 1: the photo's own first picture on screen, its preview or its film render (a View of
            // this generation may still draw the photo before it).
            if (f.generation == generation_ && f.width > 0 && (f.kind == JobKind::Preview || f.kind == JobKind::Load))
                photo_shown(f.generation);
            if (on_frame) on_frame(f);
            // P9-R12 (F4): this photo's film render ran, its neighbours may be decoded (after on_frame, which a
            // self-test reads the decode count in)
            if (f.generation == generation_ && f.kind == JobKind::Load && loader_) loader_->shown(f.generation);
            // Review M4: what the Load rendered. When the screen's settings differ with no change posted since the
            // open (the GPU thread's wait for the metering gave up, or the UI settled the values meanwhile), the
            // Release shows the settings the panel shows.
            if (f.generation == generation_ && f.kind == JobKind::Load && f.width > 0 && !photo_.empty()) {
                cards_ready_ = true;   // P11-R12: the cards come after this generation's Load frame
                schedule_cards();
            }
            if (f.generation == generation_ && f.kind == JobKind::Load && !photo_.empty()) {
                load_shown_ = f.settings;
                if (frame_mode()) post_view();   // plan 15c: this Load had the real geometry; crop mode's (and the Guided tool's) screen again (and its marks)
                if (view_.marks.split && !waiting_ae_) post_view();   // P11-R16: "before" now; an AE photo's after its metering (on_ae)
                if (!posted_ && f.width > 0 && f.settings != settings_) post_settings(settings_, false);
            }
            if (f.generation == generation_ && !photo_.empty()) {   // plan 22 (R95-2): the settled Full render is saved 600 ms later
                if (f.kind == JobKind::Drag) {
                    full_shown_.reset();
                    snap_settle_.stop();
                } else if ((f.kind == JobKind::Load || f.kind == JobKind::Release) && f.width > 0) {
                    full_shown_ = f.settings;
                    if (f.settings == settings_ && !view_.one_to_one && !frame_mode()) snap_settle_.start();
                }
            }
            sync_film_gate();   // plan 14b P14b-R5(d): a frame (a drag's, the Load's) moves what may run
            if (ai_) ai_->snap();   // plan 33 task 4: a picture that waits for the settled render
        });
    };
    events.unshown = [this, queued] { queued([this] { catch_up_state(); }); };
    events.status = [this, queued](const std::wstring& text) {
        queued([this, text] {
            // P8-R31 (review M1): a failed render brings no frame of the type being prepared
            if (text.starts_with(app::tr(Str::ErrorGpu)) || text == app::tr(Str::ErrorGpuMemory)) set_preparing({});
            set_status(text);
        });
    };
    events.export_started = [this, queued] {
        queued([this] {
            if (export_ == Export::None) set_status(Str::StatusExporting);   // started before a photo change dropped it
            export_ = Export::Running;
            sync_film_gate();
        });
    };
    events.export_done = [this, queued](const ExportDone& d) { queued([this, d] { export_done(d); }); };
    events.lut_done = [this, queued](const LutDone& d) { queued([this, d] { lut_done(d); }); };
    events.navigator = [this, queued](const NavImage& n) {
        queued([this, n] {
            if (n.generation != generation_) return;   // an older photo
            navigator_->set_image(n);
            if (!preset_preview_ && n.settings == settings_) preset_nav_ = {};   // the photo's own is there again (in Grid too, where no frame is presented)
            if (n.width > 0) photo_shown(n.generation);   // also sent while minimised, when no frame is presented
            if (on_navigator) on_navigator(n);
        });
    };
    events.scope = [this, queued](const ScopeData& d) {   // P8-R15, as the Navigator's picture
        queued([this, d] {
            if (d.generation != generation_) return;   // an older photo
            scope_card_->set_data(d);
            if (d.pass == display::ScopePass::Histogram && d.samples > 0)   // P11-R6: the tone plot's backdrop: Y
                if (CurveEditor* tone = panel_->curve_editor("tone_curve")) {
                    const HistogramShape shape = histogram_shape(d);
                    tone->set_backdrop(std::vector<float>(shape.rows[3].begin(), shape.rows[3].end()));
                }
            if (on_scope) on_scope(d);
        });
    };
    events.probe = [this, queued](const ProbeValue& v) {   // spec item 144
        queued([this, v] {
            if (!probed_ || probed_->first != v.generation) return;   // the mouse has left, or an older photo
            std::optional<std::array<int, 3>> rgb;
            if (v.rgb) {
                rgb.emplace();
                for (size_t c = 0; c < 3; ++c) (*rgb)[c] = int(std::lround(std::clamp((*v.rgb)[c], 0.0, 1.0) * 255));
            }
            readout_->set_value(rgb);
        });
    };
    events.card = [this, queued](const CardImage& c) {   // P11-R11, as the Navigator's picture
        queued([this, c] {
            if (c.generation != generation_) return;   // an older photo
            card_reply(c);
            if (on_card) on_card(c);
        });
    };
    events.thumb = [this, queued](const ThumbImage& t) {   // P14b-R3: the film picture goes to FilmThumbs (store, cache) on the UI thread
        const auto p = std::make_shared<const ThumbImage>(t);   // a 400 KiB picture: copied once, not into every queued call
        queued([this, p] {
            if (on_thumb) on_thumb(*p);
            if (compare_thumb(*p)) return;   // plan 15b: a Compare job's answer, not the film thumbnails'
            if (film_) film_->on_thumb(*p);   // no catalog (or another): the answer is dropped
        });
    };
    events.snap = [this, queued](SnapImage&& s) {   // plan 22 (R95-1): the settled Fit picture into this catalog's store
        const auto p = std::make_shared<SnapImage>(std::move(s));   // the GPU thread's picture itself, no copy
        queued([this, p] {
            if (ai_) ai_->picture(*p);   // plan 33 task 4: there is one Snap at a time, so an AI program's and the store's answer both
            // not taken, another photo, an older Snap, or the catalog let go since it was posted (end_film): dropped
            if (p->width <= 0 || p->generation != generation_ || p->generation != snap_gen_ || !standard_store_ || photo_.empty()) return;
            snap_gen_ = 0;   // written once
            const uint64_t id = photo_id(ref_);
            standard_store_->write_async(id, standard_tag(id, p->settings, p->gamut, engine_stamp()),
                                         StandardPicture{p->width, p->height, p->img_w, p->img_h, std::move(p->bgra)});
        });
    };
    try {
        render_ = std::make_unique<RenderThread>(canvas_->native(), std::move(events), validate);
    } catch (const std::exception& e) {
        set_status(std::wstring(app::tr(Str::ErrorGpu)) + widen(e.what()));
        return false;
    }
    render_->set_output_gamut(gamut_);   // P10-R2: a catalog opened before rendering ran (main's start catalog)
    sync_film_gate();                    // plan 14b: ... whose film thumbnails could not run before this
    send_navigator_box();
    send_canvas_card();
    send_scope();
    loader_ = std::make_unique<Loader>(
        *render_,
        [this, queued](const PhotoSize& p) {   // before its Preview: the size's one writer (P8-R9)
            queued([this, p] {
                if (p.generation != generation_) return;   // an older photo
                img_w_ = p.width, img_h_ = p.height;
                as_shot_aspect_ = p.as_shot_aspect;
                if (crop_on_) sync_crop();
                if (view_.one_to_one) {   // spec item 154: the zoom goes on, at the same place of this photo
                    if (carry_centre_) view_.centre_x = carry_centre_->first * sw(), view_.centre_y = carry_centre_->second * sh();
                    const QSize s = canvas_->device_size();
                    view_ = centre_on(view_, view_.centre_x, view_.centre_y, sw(), sh(), s.width(), s.height());
                    post_view();
                }
                update_navigator();
                refresh_cursor();
                send_overlay();   // P8-R29: Info 1's size
                update_border();   // plan 35: the photo's size is one of the border's
            });
        },
        [this, queued](const PhotoInfo& p) {
            queued([this, p] {
                if (p.generation != generation_) return;   // an older photo
                panel_->set_photo(p.as_shot_xy, raw::is_image_file(photo_));   // plan 17 (P17-R7): a picture file's white balance is relative
                panel_->set_lens_info(p.lens);   // plan 20 (P20-R14): the Lens Corrections section's line and greyed rows
                show_history();   // plan 17 task 5 review (M2): the labels of the relative WB steps read the file's white, which has just arrived
                InfoSentence s = info_->sentence();
                s.exposure = exposure_pieces(p.exif);
                info_->set_sentence(s);
                scope_card_->set_camera(p.exif);
                exif_ = p.exif;   // P8-R29: Info 1's date, Info 2's exposure and focal length
                exif_known_ = true;
                note_capture_time(settings_);
                send_overlay();
                decoded_ = p.photo;   // P11-R8: a preview is made from it only when needed
                if (!waiting_ae_) use_ae(std::nullopt);
                update_scene_backdrop();
            });
        },
        [this, queued](const LoadError& e) { queued([this, e] { load_failed(e); }); },
        [this, queued](const AeInfo& a) {
            queued([this, a] {
                if (a.generation != generation_) return;   // an older photo
                drop_stale_ae();
                if (!ae_preview_ && (!a.preview || !decoded_ || a.preview->lens == ae_lens_key(decoded_->image, settings_.lens))) set_ae_preview(a.preview);
                if (a.preview && !ae_preview_) scene_asked_ = false;   // final review I2: made at other amounts than now: the plot asks again
                if (!a.preview && !ae_preview_ && metering() && !ae_cards_started_) {
                    ae_cards_started_ = true;   // P11-R12: no preview to meter: every film card has the photo's own value
                    for (const ProfileChoice& f : panel_->profiles().films) ae_cards_[{f.stock, settings_.camera_filter}] = settings_.ae_ev;
                }
                schedule_cards();   // P11-R12: the cards' metering needs it
                update_scene_backdrop();   // a preview asked for by the Scene Curve plot arrives here
                if (!a.preview && !ae_preview_) scene_asked_ = false;   // the AE thread failed: the next change or press asks again
                if (!waiting_ae_) return;   // a preview alone (review I1)
                waiting_ae_ = false;        // also when the metering failed (review M4): the Load rendered the start
                if (a.ae_ev) use_ae(a.ae_ev);
                // P11-R16: the Load frame is out already: "before" with the metered start (else the Load frame's post does)
                if (view_.marks.split && load_shown_) post_view();
                update_scene_backdrop();
            });
        });
    // plan 16b task 4b (P16b-R22): main's start catalog opens before this, so its photo was chosen while loader_ did not exist and
    // show_index loaded nothing: the viewer showed only the backdrop. The same photo opens again, now with a loader.
    if (!photo_.empty()) {
        show_index(current_, /*force=*/true);
        start_trying_ = true;   // plan 16b task 4d: its file may be missing: load_failed then tries the next (show_index just ended any try)
        start_skipped_ = 0;
    }
    monitor_changed();
    return true;
}

void MainWindow::set_status(Str id) {
    status_ = app::tr(id);
    status_id_ = id;
    show_status();
}

void MainWindow::set_status(const std::wstring& text) {
    status_ = text;
    status_id_.reset();
    show_status();
}

// Ready is only shown while no photo is open: the no-photo line (P8-R8 fix round 1, MacInfoStrip.swift:119-120).
void MainWindow::show_status() { info_->set_message(status_, status_id_ == Str::StatusReady); }

// P8-R8: the photo's last frame that drew it: a preview or a drag is developing (the accent dot), a full render
// developed. A View draws the same source again. P8-R22: a Drag frame names the change it renders with its own values,
// as its History step says it. Only post_settings posts Drag jobs, and both its callers (settings_changed, show_step)
// set developing_ first (an open posts none, F3). A Preview frame is the camera's embedded picture, never a change (fix
// round 1, I1): a change made while the photo is still being decoded must not name it.
void MainWindow::show_state(const FrameTimes& f) {
    if (f.generation != generation_ || photo_.empty() || f.kind == JobKind::View) return;
    const bool full = f.kind == JobKind::Load || f.kind == JobKind::Release || f.kind == JobKind::Export;
    if (full && f.settings.mist.active && f.settings.mist.family == preparing_) set_preparing({});   // P8-R31
    InfoSentence s = info_->sentence();
    s.busy = f.kind == JobKind::Preview || f.kind == JobKind::Drag || !preparing_.empty();
    s.state = state_text(s.busy);
    const Vec2 xy = panel_->photo().value_or(kDaylightXy);   // as show_history's
    s.change = f.kind == JobKind::Drag && !developing_.empty()
                   ? step_label(developing_, f.settings, xy, panel_->profiles())
                   : L"";
    if (!preparing_.empty()) {   // P8-R31: InfoPreparingMist · the type's name in the panel
        // preparing_ is settings_'s type (post_settings ends it otherwise); get_value's index, 0 for an unknown one
        const int family = int(std::lround(get_value(settings_, "mist_family", xy)));
        s.change = std::wstring(app::tr(Str::InfoPreparingMist)) + L" \u00B7 " +
                   std::wstring(app::tr(mist_family_name(family)));
    }
    info_->set_sentence(s);   // repaints only when it changed: at a drag frame when the change's value moved
}

void MainWindow::catch_up_state() {
    if (!render_) return;
    const std::vector<FrameTimes> log = render_->frames();
    const auto it = std::find_if(log.rbegin(), log.rend(), [this](const FrameTimes& f) {
        return f.generation == generation_ && f.kind != JobKind::View && f.kind != JobKind::Card &&
               f.kind != JobKind::Thumb && f.kind != JobKind::Snap;   // cards, thumbnails and snaps show nothing
    });
    if (it != log.rend()) show_state(*it);
    // Its Load ran before the window showed it (chosen in Grid, then Develop): the View that shows it is no frame of its own, so it is noted here
    if (it != log.rend() && (it->kind == JobKind::Load || it->kind == JobKind::Release) && !photo_.empty()) {
        full_shown_ = it->settings;
        snap_settle_.start();
    }
    // P9-R12 (F4): a Load of this photo that presented nothing (minimised) ran its film render all the same
    if (std::any_of(log.begin(), log.end(), [this](const FrameTimes& f) {
            return f.generation == generation_ && f.kind == JobKind::Load;
        })) {
        if (loader_) loader_->shown(generation_);
        // P11-R12 (Task 8 review I1): a Load that presented nothing (Grid, minimised) loaded the photo all the same;
        // its cards come once a strip is shown (the f.width of a presented frame is not asked: nothing was presented)
        if (!photo_.empty() && !cards_ready_) {
            cards_ready_ = true;
            schedule_cards();
            sync_film_gate();
        }
    }
}

void MainWindow::set_preparing(const std::string& family) {
    if (preparing_.empty() != family.empty()) {
        if (family.empty()) QGuiApplication::restoreOverrideCursor();
        else QGuiApplication::setOverrideCursor(Qt::BusyCursor);
    }
    preparing_ = family;
}

void MainWindow::show_stocks(bool post) {
    action(Act::WithoutFilm)->setEnabled(!photo_.empty() && settings_.has_film());   // P-N5
    action(Act::Negative)->setEnabled(!photo_.empty() && settings_.has_film());   // plan 16b: greyed under film None, like the film switch; view_.negative stays
    reset_action_->setEnabled(!photo_.empty());
    if (!settings_.has_film()) before_film(false, post);
    show_film();
}

void MainWindow::show_film() {
    const ProfileChoices& p = panel_->profiles();
    InfoSentence s = info_->sentence();
    if (!settings_.has_film() || (view_.bypass && !film_wipe())) {   // film None, or `\` showing it: "... · No Film", no paper (P-N1, P-N5)
        s.film = std::wstring(app::tr(Str::InfoNoFilm));
        s.paper.clear();
        info_->set_sentence(s);
        return;
    }
    s.film = stock_name(p.films, settings_.film);
    const bool invert = settings_.scan_film && settings_.invert;   // plan 29 task 4: the Paper Invert (the negative view shows the negative)
    s.paper = settings_.scan_film && !invert ? std::wstring(app::tr(Str::InfoScanned))
              : view_.negative               ? std::wstring(app::tr(Str::InfoNegative))   // plan 16b (P16b-R12)
              : invert                       ? std::wstring(app::tr(Str::PaperInvert))
                                             : stock_name(p.prints, settings_.print);
    info_->set_sentence(s);
}

bool MainWindow::eventFilter(QObject* o, QEvent* e) {
    // plan 31 task 7: one photo exported not in the background has no window to block the app with; its input is swallowed here until the file is
    // written (export_ goes back to None). The close box is not input: it closes as before.
    if (export_blocks_ && export_ != Export::None) {
        const bool here = o->isWidgetType() ? static_cast<const QWidget*>(o)->window() == this : o == windowHandle();
        switch (e->type()) {
            case QEvent::ShortcutOverride:
                if (here) return e->accept(), true;   // the key stays a key: no shortcut fires
                break;
            case QEvent::Shortcut:   // sent to the action, not to a widget
                if (!QApplication::activeModalWidget()) return true;
                break;
            case QEvent::MouseButtonPress:
            case QEvent::MouseButtonRelease:
            case QEvent::MouseButtonDblClick:
            case QEvent::MouseMove:
            case QEvent::Wheel:
            case QEvent::KeyPress:
            case QEvent::KeyRelease:
            case QEvent::ContextMenu:
            case QEvent::DragEnter:
            case QEvent::DragMove:
            case QEvent::Drop:
            case QEvent::TabletPress:
            case QEvent::TabletMove:
            case QEvent::TabletRelease:
            case QEvent::TouchBegin:
                if (here) return true;
                break;
            default:
                break;
        }
    }
    switch (e->type()) {   // plan 28 (R19, C14): the app's last input, for the idle index-ahead
        case QEvent::MouseButtonPress:
        case QEvent::MouseButtonRelease:
        case QEvent::MouseMove:
        case QEvent::KeyPress:
        case QEvent::KeyRelease:
        case QEvent::Wheel:
            input_clock_.restart();
            // plan 31 task 5: the hand is in this window's develop view (a widget's event, or the window's own: a move over a widget without mouse
            // tracking): a run steps back before the slider is grabbed
            if (batch_ && render_ && develop_ && (o->isWidgetType() ? static_cast<const QWidget*>(o)->window() == this : o == windowHandle())) {
                screen_frame_ = std::chrono::steady_clock::now();
                render_->touched();
            }
            break;
        default:
            break;
    }
    if (o == navigator_ && (e->type() == QEvent::Resize || e->type() == QEvent::DevicePixelRatioChange))
        send_navigator_box();
    // Queued: the scroll bar's range follows the new size only after this event.
    if (o == history_scroll_ && (e->type() == QEvent::Show || e->type() == QEvent::Resize))
        QMetaObject::invokeMethod(this, [this] { scroll_to_current(); }, Qt::QueuedConnection);
    if (o == canvas_ && e->type() == QEvent::DevicePixelRatioChange)
        guarded(*this, [this] {
            send_canvas_card();
            send_overlay();
        });
    if (o == middle_ && (e->type() == QEvent::Resize || e->type() == QEvent::Move) && render_ &&
        canvas_outside().rgb() != outside_sent_)   // laid out (or moved) after start_rendering: the real ground
        guarded(*this, [this] { send_canvas_card(); });
    const QEvent::Type type = e->type();
    if (o == right_ && (type == QEvent::Move || type == QEvent::Resize || type == QEvent::ShowToParent ||
                        type == QEvent::HideToParent)) {   // P8-R30: the grip over the gap left of it, shown with it
        right_grip_->setGeometry(right_->x() - kCardGap, right_->y(), kCardGap, right_->height());
        right_grip_->setVisible(!right_->isHidden());
        // P9-R14 (F23): the scopes card's plot is drawn lower when its column would leave the panel under three rows
        if (type == QEvent::Resize) scope_card_->set_room(right_->height() - kCardInset - kCardClear - 3 * kRowPitch - kCardInset - kRoundButton);   // Task 4: the Reset under the panel
    }
    // plan 24 task 11 fix round 1 (review F2): this window let go (another window, Alt+Tab, a modal dialog): Space's let-go may land
    // elsewhere, so it is not held any more (a held pan is ended by the canvas on the same event: on_crop_lost)
    if (o == this && type == QEvent::WindowDeactivate && space_held_)
        guarded(*this, [this] {
            space_held_ = false;
            refresh_cursor();
            post_view();
        });
    if (type != QEvent::KeyPress && type != QEvent::KeyRelease && type != QEvent::ShortcutOverride)
        return QMainWindow::eventFilter(o, e);
    // plan 34: Shift pressed or let go during a crop drag changes its ratio at once, the pointer unmoved (a rotate drag has none)
    if (crop_drag_ && crop_drag_->hit != CropHit::Rotate && type != QEvent::ShortcutOverride &&
        static_cast<const QKeyEvent*>(e)->key() == Qt::Key_Shift)
        guarded(*this, [&] { crop_move(crop_drag_->last, type == QEvent::KeyPress); });   // the event's own: Qt's state is still the one before it
    // plan 24 task 11 (P24-R11): in Masking mode, Space held makes a press on the canvas drag the view (its key events are the mode's, no button
    // clicks with it); Alt is the eraser: the cursor follows it, and while a stroke is held or the brush cursor is on its bare ShortcutOverride is
    // taken here, so the menu bar never arms and its let-go does not open the menus
    if (type == QEvent::KeyRelease && space_held_ && static_cast<const QKeyEvent*>(e)->key() == Qt::Key_Space &&
        !static_cast<const QKeyEvent*>(e)->isAutoRepeat() && !(o->isWidgetType() && static_cast<const QWidget*>(o)->window() == this))
        guarded(*this, [&] {   // fix round 1 (review F2): Space let go in a popup or another of the app's windows
            space_held_ = false;
            refresh_cursor();
            post_view();
        });
    if (mask_on_ && o->isWidgetType() && static_cast<const QWidget*>(o)->window() == this) {
        const auto* k = static_cast<const QKeyEvent*>(e);
        const bool text_box = qobject_cast<QLineEdit*>(o) || qobject_cast<QTextEdit*>(o) || qobject_cast<QPlainTextEdit*>(o);
        if (k->key() == Qt::Key_Space && !text_box && type != QEvent::ShortcutOverride) {
            if (!k->isAutoRepeat() && space_held_ != (type == QEvent::KeyPress))
                guarded(*this, [&] {
                    space_held_ = type == QEvent::KeyPress;
                    refresh_cursor();
                    post_view();   // the cursor: a hand, no circles
                });
            return true;
        }
        if (k->key() == Qt::Key_Alt && !text_box && (mask_drag_ || mask_pan_ || brush_cursor_on())) {
            guarded(*this, [&] { post_view(); });   // the eraser's size
            e->accept();
            return true;   // (its press and let-go too: the menu bar arms on them)
        }
    }
    // P14-R3: while a text box has the focus, Ctrl+C, V and A (also with Shift) are its own, not Copy, Paste, Select All.
    if (type == QEvent::ShortcutOverride) {
        const auto* k = static_cast<const QKeyEvent*>(e);
        const Qt::KeyboardModifiers m = k->modifiers() & ~Qt::KeypadModifier;
        // plan 26 (P26-R12, Review Focus 1): Ctrl+Backspace erases a word in a box, it is not Remove Rejected Photos
        if (((m == Qt::ControlModifier || m == (Qt::ControlModifier | Qt::ShiftModifier)) &&
             (k->key() == Qt::Key_C || k->key() == Qt::Key_V || k->key() == Qt::Key_A || (m == Qt::ControlModifier && k->key() == Qt::Key_Backspace))) &&
            (qobject_cast<QLineEdit*>(o) || qobject_cast<QTextEdit*>(o) || qobject_cast<QPlainTextEdit*>(o))) {
            e->accept();   // no action takes it: it goes on to the box as a key press
            return true;
        }
    }
    // P14b-R10: 0 - 9, P, X and U typed into a text box are its own, not a rating, flag or label
    if (type == QEvent::ShortcutOverride) {
        const auto* k = static_cast<const QKeyEvent*>(e);
        const int key = k->key();
        const bool text_box = qobject_cast<QLineEdit*>(o) || qobject_cast<QTextEdit*>(o) || qobject_cast<QPlainTextEdit*>(o);
        if (text_box && key == Qt::Key_Alt) {   // plan 24 task 10 (task 8 F7): a bare Alt has nothing to type; the box keeps it from the brush's eraser handler (task 11)
            e->accept();
            return true;
        }
        if (!(k->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier)) &&
            ((key >= Qt::Key_0 && key <= Qt::Key_9) || key == Qt::Key_P || key == Qt::Key_X || key == Qt::Key_U || key == Qt::Key_C || key == Qt::Key_R || key == Qt::Key_W || key == Qt::Key_N ||
             key == Qt::Key_K || key == Qt::Key_M || key == Qt::Key_O ||   // plan 24 task 8 (P24-R11): Masking mode's letter keys
             key == Qt::Key_BracketLeft || key == Qt::Key_BracketRight || key == Qt::Key_Slash || key == Qt::Key_BraceLeft || key == Qt::Key_BraceRight ||   // plan 24 task 10 (task 8 F7): the brush's size, feather and A/B keys
             key == Qt::Key_A || key == Qt::Key_Return || key == Qt::Key_Enter || key == Qt::Key_Escape || key == Qt::Key_Delete || key == Qt::Key_Backspace ||
             key == Qt::Key_Up || key == Qt::Key_Down || key == Qt::Key_PageUp || key == Qt::Key_PageDown || key == Qt::Key_Home || key == Qt::Key_End ||   // plan 25 task 4 fix 1: the box's cursor keys, not RowUp/RowDown, Prev/Next
             key == Qt::Key_Tab || key == Qt::Key_Backtab) &&   // final review I2: Tab goes to the next box, it does not hide the side panels
            text_box) {
            e->accept();
            return true;
        }
    }
    // 12.4, P8-R6: the keys of a slider's value box being typed in are the box's.
    const auto* row = o->isWidgetType() ? dynamic_cast<const SliderRow*>(static_cast<QWidget*>(o)->parentWidget())
                                        : nullptr;
    const bool typing = row && static_cast<const QObject*>(row->editor()) == o;
    if (typing && type == QEvent::ShortcutOverride &&
        !(static_cast<const QKeyEvent*>(e)->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier))) {
        e->accept();   // no action takes it: it goes on to the editor as a key press
        return true;
    }
    // A `\` typed into the box is text; its let-go still ends a "without film" held from before the box opened.
    if (!(typing && type == QEvent::KeyPress) && type != QEvent::ShortcutOverride) {
        const auto* k = static_cast<const QKeyEvent*>(e);
        if ((k->key() == Qt::Key_Backslash || k->key() == 0x20A9) && !k->isAutoRepeat() && o->isWidgetType() &&
            static_cast<const QWidget*>(o)->window() == this)
            guarded(*this, [&] { if (!film_wipe()) before_film(e->type() == QEvent::KeyPress); });   // a wipe begun with it held stays
    }
    return QMainWindow::eventFilter(o, e);
}

void MainWindow::update_title() {
    std::wstring title(app::tr(Str::AppName));
    if (catalog_) title = catalog_title(catalog_->name());   // P14-R7: no file name, the I overlay shows it
    else if (!photo_.empty()) title += std::wstring(app::tr(Str::TitleSeparator)) + photo_.filename().wstring();
    setWindowTitle(QString::fromStdWString(title));
    catalog_line_->setVisible(catalog_ != nullptr);
    catalog_rule_->setVisible(catalog_ != nullptr);
    if (catalog_)
        catalog_line_->setText((qtr(Str::CatalogLocation) + QString::fromStdWString(catalog_->dir().wstring()))
                                   .replace(u'&', QStringLiteral("&&")));
    for (const Act a : {Act::SaveCatalog, Act::SaveCatalogAs, Act::Import, Act::ShowCatalogPhotos})
        action(a)->setEnabled(catalog_ != nullptr);
}

void MainWindow::note_last_photo() {
    auto& e = last_photos_[last_photo_key(catalog_->dir())];
    const LastPhoto now{ref_.path, ref_.copy};
    if (e == now) return;   // F5: nothing changed, no write
    e = now;
    if (!config_path.empty()) last_photo_timer_.start();
}

void MainWindow::show_index(size_t i, bool force) {
    if (i >= source_.photos.size() || (!force && reject_while_busy(false))) return;   // plan 14b: no other photo while the worker runs (an unfinished relink: yes)
    const bool fallback = std::exchange(fallback_call_, false);   // plan 16b task 4d: any other open ends the start's try
    if (!fallback) start_trying_ = false;
    end_preset_preview(/*post=*/false);   // plan 34 task 2: never part of the photo left
    // P9-R23 step 1 (F3), before the new generation: a value typed in an open box (final fix wave F2) and a held
    // slider's drag are the old photo's newest steps, posted for it and saved to its record (ref_, not the index i:
    // the source may be new already)
    panel_->commit_edit();
    panel_->end_drag();
    end_crop(/*post=*/false);   // plan 15c (P15c-R7): another photo ends crop mode; a held drag is its let-go, one step on this photo
    end_guide(/*post=*/false);   // plan 21 task 5: and the Guided tool
    end_mask(/*post=*/false);    // plan 24 task 8: and Masking mode
    // P14-R5: a listed photo whose file is no longer what the list says: the list and the source take the new value
    // first, so its record is looked up under the key the file has now (as a folder open does)
    std::wstring list_problem;
    const bool file_changed = listed_ && catalog_ && !relink_stuck_ && refresh_listed(i, list_problem);   // re-review New 1: R15 writes; not while stuck
    // Review M2: steps made before this photo's values were known are metered now from its decode, so its record keeps
    // them (left before its decode: they keep the values they were made with)
    if (!photo_.empty() && decoded_ && pending_from_) {
        try {
            use_ae(std::nullopt, /*leaving=*/true);
        } catch (const std::exception&) {   // the record keeps the values it has
        }
    }
    // Step 2 (P9-R10, P9-R11): the photo's record, the queue first, then its file: its history as it was left. None:
    // the photo unedited, from the photo before's settings (Carry Settings) or the defaults, with its own grain seed.
    // An unreadable one (F9) is none, and that file is never written this run (F28): blocked_ keeps why. ref_ and
    // recorded_ change after history_ (review M1, Task 8 follow-up: a throw up to the restore leaves all four the old
    // photo's: ref_, history_, current_, photo_).
    const PhotoRef& ref = source_.photos[i];
    std::optional<PhotoRecord> record;
    if (edits_) {
        try {
            record = edits_->load(ref);
        } catch (const RecordError& e) {
            blocked_[record_path(ref)] = std::wstring(app::tr(Str::ErrorEditsRead)) + widen(e.what());
        }
    }
    const bool recorded = record.has_value();
    PhotoRef next = ref;   // fix round 1 (M3): copied before the history changes (a bad_alloc leaves both as they were)
    if (record) {
        history_.restore(record->start, std::move(record->steps), record->position, record->folded, record->start_meta);
    } else {
        // P25c-R9: automatic (the loader meters it when the switch is on); Carry: the photo before's History entry. An automatic entry gets ae_ev 0 so
        // this photo is metered anew; a hand-set one carries as it is (owner 2026-12-20). No photo before (the settings of the start, live): set by
        // hand only with an exposure
        // Plan 29 task 2 (owner 2026-12-21): a carry is an automatic paste. The history starts at the photo's defaults (its own seeds, automatic) and
        // the carried settings are ONE step "carry_settings" on top (undoable, saved, the edited mark at once); none when they are the defaults
        RenderSettings start = new_photo_settings(ref);
        // No photo before (the settings of the start, live): the history starts from them as before, no step (nothing was carried from an edit).
        // No catalog: nothing is recorded or marked, so the carry stays the history's start as before (a file opened by itself)
        RenderSettings carried = start;
        if (carry_settings_) {   // read before the reset: history_ is still the photo before's
            carried = photo_.empty() ? settings_ : history_.current();
            if (photo_.empty()) carried.auto_exposure = carried.exposure_ev == 0;
            if (carried.auto_exposure) carried.ae_ev = 0;
            carried.grain_seed = start.grain_seed;
            carried.marks.leak.seed = start.marks.leak.seed;
        }
        if (photo_.empty() || !edits_ || !carry_step_) {
            history_.reset(carried);
        } else {
            history_.reset(start);
            history_.commit(carried, "carry_settings", std::chrono::steady_clock::now());   // false (no step) when it equals the start
        }
    }
    if (film_settle_.isActive()) settle_film();   // plan 14b P14b-R5: the photo is left: its last change is looked up now
    ref_ = std::move(next);
    reset_cards();   // P11-R12: nothing of the last photo's cards is in flight
    recorded_ = recorded;
    if (!recorded && history_.steps() > 0) {   // plan 29 task 2: the carry step is saved at once (the edited mark)
        save_record();
        if (auto_exposure_ && !blocked() && !relink_stuck_) mark_edited_with_ae();   // item 76: a step made while on, as every other step; none for a record that cannot be written
    }
    fresh_ = !recorded || (auto_exposure_ && needs_metering());   // P11-R7, item 76
    set_ae_preview(nullptr);  // made for this photo when needed (P11-R8)
    scene_key_.reset();   // P11-R6: the new photo's backdrops come with its own picture
    scene_asked_ = false;
    scene_for_gen_ = 0;
    for (const char* id : {"scene_curve", "tone_curve"})
        if (CurveEditor* ed = panel_->curve_editor(id)) ed->set_backdrop({});
    decoded_.reset();     // until its PhotoInfo
    upright_lines_.reset();   // plan 21b: its lines are of the old decode
    load_shown_.reset();  // until its Load frame
    full_shown_.reset();  // plan 22: the photo before's Snap is not asked for
    snap_settle_.stop();
    pending_from_.reset();
    posted_ = false;
    if (view_.one_to_one && sw() > 0) carry_centre_ = {view_.centre_x / sw(), view_.centre_y / sh()};   // spec item 154: by the last photo's size, before its settings go
    settings_ = live(history_.current());   // step 3: posted by nothing, the Load carries it (F3); item 76: the switch's auto exposure
    if (border_ring_ && (border_ring_->key.border != settings_.marks.border || border_ring_->key.film != settings_.film)) {
        border_ring_.reset();   // plan 35: the photo before's border is not laid around this one
        border_asked_ = {};     // asked for again when that photo comes back
        if (render_) render_->set_border(nullptr);
    }
    ae_loader_key_ = {settings_.film, settings_.camera_filter};
    current_ = i;
    if (catalog_ && listed_ && !fallback) note_last_photo();   // P16b-R24: not a fallback's: the photo that would not open stays the last
    filmstrip_->set_current(i);   // P9-R14
    grid_->set_current(i);        // P9-R15
    show_strip_head();
    const std::filesystem::path& path = source_.photos[i].path;
    photo_ = path;
    update_title();
    info_->set_sentence({});   // P8-R8: no exposure and no state until this photo brings them; P8-R27: no name
    show_stocks();
    set_status(L"");
    if (file_changed) set_status(Str::StatusFileChanged);
    if (!list_problem.empty()) set_status(list_problem);
    if (export_ == Export::Queued) {   // dropped by the schedule with the old photo; a started one finishes and reports
        export_ = Export::None;
        set_status(Str::StatusExportCancelled);
    }
    // F28 (b): after the open's own messages, so it stays; also when the file reads well now (review I1)
    if (const std::wstring* why = blocked()) set_status(*why);
    set_wb_pick(false);   // plan 16 task 6 (P16-R11): another photo ends the eyedropper
    ++generation_;
    {   // plan 14b: the open photo's identity and generation, together, for the film thumbnails' open route
        const std::lock_guard lk(open_mu_);
        open_ref_ = ref_;
        open_gen_ = generation_;
        film_gate_ = false;   // its Load has not run: no Thumb of the open route until its frame (sync_film_gate)
    }
    if (film_) film_->open_changed();   // a Thumb of the photo before in flight is lost (the schedule drops it): queued again
    scope_card_->set_data({});   // P8-R15: until this photo's counts come
    scope_card_->set_camera({});
    img_w_ = img_h_ = 0;   // until on_size
    exif_ = {};            // until on_photo
    exif_known_ = no_time_said_ = false;
    send_overlay();   // P8-R29: the new name, drawn from this photo's first picture on (final fix 2, M3)
    zoom_timer_->stop();   // P11-R17: the last photo's zoom text goes (its generation's slot is dropped anyway)
    zoom_shown_ = zoom_key();   // a zoom that goes on is not named again
    if (!std::exchange(zoom_text_, {}).empty() && render_) render_->set_overlay(OverlaySlot::Zoom, {});
    refresh_cursor();
    panel_->set_photo(std::nullopt, raw::is_image_file(photo_));   // until on_photo brings this photo's as-shot light (no drag left to end)
    panel_->set_lens_info(std::nullopt);   // nor the profile
    panel_->set_settings(settings_);
    developing_.clear();         // the press ended above named its control; an open is no change
    set_preparing({});           // P8-R31: the photo before's type is no longer awaited
    show_history();
    std::vector<std::filesystem::path> beside;   // P9-R12: the way of the last step first, then the other side
    for (const int64_t j : {int64_t(i) + dir_, int64_t(i) - dir_})
        if (j >= 0 && j < int64_t(source_.photos.size())) beside.push_back(source_.photos[size_t(j)].path);
    // the loader meters it (on_ae); a value carried (Carry, owner 3a) is the photo's: nothing to wait for
    waiting_ae_ = fresh_ && metering() && loader_ && history_.current().ae_ev == 0;
    // P11-R6 (review I1): the Scene Curve plot's preview comes from the loader's AE thread, only while the plot is on the screen
    const CurveEditor* scene_ed = panel_->curve_editor("scene_curve");
    scene_asked_ = scene_ed && scene_ed->on_screen();
    if (loader_)
        loader_->open(path, generation_, settings_, std::move(beside), waiting_ae_, auto_exposure_, scene_asked_, standard_wanted());
    pump_cards();   // P11-R12: this photo's cards already held show at once
    sync_film_gate();   // plan 14b: the new photo's Load is not shown yet
    request_rebuild();   // plan 14b task 7: the photo left may stop being kept by the filter (a later list; none without a filter)
}

// No photo now: the title is the app's name, settings changes post nothing, export has no photo, 100 % does nothing
// (a 100 % view of its preview is fitted again), and the canvas shows the background (a Load without a photo).
void MainWindow::load_failed(const LoadError& e) {
    if (e.generation != generation_) return;   // an older photo
    // plan 16b task 4d (P16b-R24): the start's photo is not there (an offline drive, a deleted file): the next ones in order, once round the list
    if (start_trying_ && ++start_skipped_ < source_.photos.size()) {
        fallback_call_ = true;
        show_index((current_ + 1) % source_.photos.size(), /*force=*/true);
        set_status(Str::StatusStartPhotoMissing);
        return;
    }
    start_trying_ = false;
    const std::filesystem::path failed_file = photo_;   // show_no_photo clears it
    const PhotoRef failed_ref = ref_;
    show_no_photo();
    std::wstring text = std::wstring(app::tr(Str::ErrorLoad)) + e.message;
    if (catalog_ && !failed_file.empty()) {   // plan 28 (R2): the file is gone: say so, and look at it again for the badge
        std::error_code ec;
        if (!std::filesystem::exists(failed_file, ec)) {
            text = !root_present(failed_file)
                       ? qtr(Str::DriveNotConnected).arg(QString::fromStdWString(root_text(failed_file))).toStdWString()
                       : qtr(Str::PhotoNotFound).arg(QString::fromStdWString(failed_file.filename().wstring())).toStdWString();
            check_missing({master_of(failed_ref)}, false);
        }
    }
    set_status(text);
    if (on_load_error) on_load_error(text);
    // P9-R7: browsing several photos, a failed one only says so on the info line; a close never waits for a person
    if (source_.photos.size() <= 1 && !closing_ && show_box) show_box(*error_box(QString::fromStdWString(text), this));
}

void MainWindow::show_no_photo() {
    end_preset_preview(/*post=*/false);
    photo_.clear();
    full_shown_.reset();   // plan 22: nothing to save
    snap_settle_.stop();
    {
        const std::lock_guard lk(open_mu_);   // plan 14b: no open photo: its Thumb takes the reduced route
        open_ref_.reset();
    }
    if (film_) film_->open_changed();
    sync_film_gate();
    action(Act::WithoutFilm)->setEnabled(false);   // P-N5
    action(Act::Negative)->setEnabled(false);
    reset_action_->setEnabled(false);
    reset_cards();
    set_ae_preview(nullptr);
    decoded_.reset();
    upright_lines_.reset();
    waiting_ae_ = false;
    developing_.clear();
    set_preparing({});   // P8-R31
    img_w_ = img_h_ = 0;
    exif_ = {};
    exif_known_ = no_time_said_ = false;
    refresh_cursor();
    panel_->set_photo(std::nullopt);
    panel_->set_lens_info(std::nullopt);
    update_title();
    show_history();
    send_overlay();   // P8-R29: none without a photo (before the Load, so its background frame carries none)
    if (render_) {
        Job j;
        j.kind = JobKind::Load;
        j.generation = generation_;
        render_->post(std::move(j));
    }
    if (view_.one_to_one) fit();   // zoomed on its preview (P8-R9, on_size): no photo to show at 100 %
}

void MainWindow::export_done(const ExportDone& d) {
    export_ = Export::None;
    sync_film_gate();
    set_status(d.error.empty() ? std::wstring(app::tr(Str::StatusSaved)) + d.path.wstring() + L" (" +
                                     std::to_wstring(std::lround(d.total_ms)) + std::wstring(app::tr(Str::UnitMs)) + L")"
                               : d.error);
    const bool open = std::exchange(open_after_export_, false);
    if (open && d.error.empty() && !d.path.empty()) reveal(d.path);
    if (on_export) on_export(d);
}

void MainWindow::lut_done(const LutDone& d) {
    set_status(d.error.empty() ? std::wstring(app::tr(Str::StatusLutWrote)) + d.path.filename().wstring() : d.error);
    if (on_lut) on_lut(d);
}

void MainWindow::settings_changed(const RenderSettings& changed, const Change& c) {
    if (reject_while_busy()) {   // plan 14b: the panel goes back to what the photo has
        panel_->set_settings(settings_);
        return;
    }
    sync_film_gate();   // a drag step shuts the film thumbnails' gate, its let-go (dragging false) opens it
    // final review F3 (option b): a drag of the Angle slider outside crop mode turns the mode on until its let-go, so the drag frames are the mode's cheap Views
    // (the real geometry's full input per frame measured 110 ms at 33 MP); the let-go is one step as in the mode, then the mode goes off (below)
    if (c.control == "crop_angle" && c.dragging && !crop_on_ && mode_ == Mode::Develop && img_w_ > 0 && !photo_.empty()) {
        set_crop_mode(true);
        crop_temp_ = crop_on_;
    }
    RenderSettings s = live(changed);   // (the panel's own, which set_settings below replaces); item 76: the step keeps the switch's value as a fact
    if (c.control == "crop_angle") {   // plan 25a (P25a-R6): the square grid while the angle changes and kStraightenHold after
        angle_held_ = c.dragging;
        straighten_timer_->start(kStraightenHold);
    }
    if (c.control == "crop_angle" && img_w_ > 0) {   // plan 15c (P15c-R6): the slider's angle is with_angle of the series' first box, never a bare angle
        s.geometry = angle_geometry(s.geometry.angle);
        if (!c.dragging && near_geometry(s.geometry, history_.current().geometry)) s.geometry = history_.current().geometry;   // back where it was: no step (fix round 1, I1)
        panel_->set_settings(s);
    }
    // plan 21 (P21-R8): Upright chosen from Off puts the crop (not the turn or the mirror) and the seven sliders back to their defaults, as Lightroom does; Alt keeps them
    // plan 21b (P21b-R7): and so does one mode chosen over another (a chip already on is no press); the found modes find their lines first, and Constrain fits the crop after
    const bool upright_press = c.control == "transform_upright" && s.transform.upright != settings_.transform.upright;
    const auto click_start = std::chrono::steady_clock::now();
    std::optional<Str> upright_notice;   // the info line's words, said when the step is made
    std::optional<UprightFound> upright_found;
    if (upright_press && found_mode(s.transform.upright)) {
        if (!decoded_ || img_w_ <= 0) {   // before the decode: no step, the panel is the photo's again
            panel_->set_settings(settings_);
            set_status(Str::TfUprightWait);
            return;
        }
        upright_found = find_upright(s.transform.upright, s.geometry);   // the turn and mirror only: the same before or after the reset below
        if (!upright_found) upright_notice = Str::TfUprightNone;
    }
    // final review M1: a found mode that finds nothing changes only the mode (solved {} below), the crop and sliders stay
    const bool upright_none = upright_press && found_mode(s.transform.upright) && !upright_found;
    if (upright_press && s.transform.upright != Upright::Off && !alt_held() && !upright_none) {
        const Transform keep = s.transform;
        s.transform = Transform{};
        s.transform.upright = keep.upright;
        s.transform.guides = keep.guides;
        s.transform.constrain = keep.constrain;
        s.geometry = Geometry{s.geometry.turn, s.geometry.mirror};
        panel_->set_settings(s);
    }
    if (upright_press && !found_mode(s.transform.upright) && s.transform.solved != UprightSolve{}) {   // Off, Guided: the solved values of the mode left are of no use
        s.transform.solved = UprightSolve{};
        panel_->set_settings(s);
    }
    if (upright_press && found_mode(s.transform.upright)) {
        s.transform.solved = upright_found ? upright_found->solved : UprightSolve{};   // nothing found: the mode is on, solved {}
        panel_->set_settings(s);
    }
    s.geometry = clamped_geometry(s.geometry);   // plan 15c (T2-M1): never a step past a bound
    // plan 21 (P21-R7): with Constrain Crop on, a transform value that is set (a Drag frame too: the screen shows the crop) fits the crop to the transformed picture in
    // the same step; switching it off leaves the crop as it is. Final review I1: the fit starts from the crop the gesture started with (nothing is committed during a
    // drag, so the History's current step), not from the previous frame's already fitted one: the fit only ever shrinks, so dragging back brings the crop back
    if (s.transform.constrain && img_w_ > 0 && (c.control.starts_with("transform_") || c.control.starts_with("guide_")) && c.control != "transform_reset") {
        const bool upright_reset = upright_press && s.transform.upright != Upright::Off;   // the branch above gave s its own crop (Alt or nothing found: the panel's, as before)
        const Geometry fitted = constrain_crop(upright_reset ? s.geometry : history_.current().geometry, s.transform, img_w_, img_h_);
        if (!near_geometry(fitted, s.geometry)) {
            s.geometry = fitted;
            panel_->set_settings(s);
        }
    }
    // P11-R7, plan 25c (P25c-R4, R6, R7): the photo's own auto state after this change. Set by hand: no metered value. Automatic: a film change meters
    // the new film into this very step (the old film and value come back with its undo), as does a filter change (P13-R4: the metering is through the
    // camera filter), a reset that made it automatic and an entry with no value yet; the preview made now when not kept (P11-R8); before the decode it
    // is pending (use_ae); the switch off or film None (P-N4): 0, nothing metered
    const bool was_auto = history_.current().auto_exposure;
    const bool now_auto = photo_auto_after(c.exposure ? "exposure_ev" : c.control, c.reset, was_auto);   // plan 33 (R17): an AI's exposure is the slider's
    const double ae_before = s.ae_ev;
    if (!now_auto || !s.has_film()) {
        s.ae_ev = 0;
    } else if (!was_auto || s.film != settings_.film || s.camera_filter != settings_.camera_filter || (s.ae_ev == 0 && !c.dragging && !waiting_ae_)) {
        if (!auto_exposure_) {
            s.ae_ev = 0;
        } else if (render_) {
            ensure_ae_preview();
            if (ae_preview_) s.ae_ev = meter_ae(*ae_preview_, s.film, s.camera_filter, render_->baked(), data_dir());
        }
    }
    if (s.ae_ev != ae_before || s.auto_exposure != changed.auto_exposure) panel_->set_settings(s);   // the Exposure ↺'s off state too (live)
    developing_ = c.control;   // P8-R22
    // P8-R31: a type chosen, or the mist turned on, waits for its full render (before post_settings, which ends any
    // other type)
    const bool ai_mist = c.control == "ai_change" && (!settings_.mist.active || s.mist.family != settings_.mist.family);
    if (s.mist.active && (c.control == "mist_family" || c.control == "mist_active" || ai_mist) && !photo_.empty() && render_)
        set_preparing(s.mist.family);
    post_settings(s, c.dragging);
    update_scene_backdrop();
    if (c.dragging || photo_.empty()) return;
    // P7-R10: false when nothing changed
    const size_t at = history_.position();
    // P25c-R2: the step holds the photo's own auto state (s, rendered and shown, the switch's); only a real change of the entry is a step
    RenderSettings step = s;
    step.auto_exposure = now_auto;
    if (!(history_.current() == step) && history_.commit(step, c.control, std::chrono::steady_clock::now(), c.nudge)) {
        if (auto_exposure_) mark_edited_with_ae();
        // P11-R7: made before the preview came: the new step's index (at; at - 1 after a fold), or a merge into a
        // step made since the open (counted already); a merge that removed its step adds none
        if ((!decoded_ || waiting_ae_) && history_.steps() >= at)
            pending_from_ = std::min({pending_from_.value_or(at), at, history_.steps() - 1});
        save_record();
    }
    show_history();
    if (crop_temp_ && !c.dragging) set_crop_mode(false);   // the let-go of the drag that turned the mode on
    if (upright_press && found_mode(s.transform.upright)) {
        upright_times_.click_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - click_start).count();
        if (upright_notice) set_status(*upright_notice);
    }
}

std::optional<UprightFound> MainWindow::find_upright(Upright mode, const Geometry& g) {
    using clock = std::chrono::steady_clock;
    const auto ms = [](clock::time_point a, clock::time_point b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
    if (!decoded_ || img_w_ <= 0 || !found_mode(mode)) return std::nullopt;
    UprightTimes t;
    const LensCorrection lens = settings_.lens.effective();
    if (!upright_lines_ || upright_lines_->generation != generation_ || !(upright_lines_->lens == lens) || upright_lines_->turn != g.turn ||
        upright_lines_->mirror != g.mirror) {
        const auto a = clock::now();
        const GreyImage grey = upright_grey(decoded_->image, g, lens);
        const auto b = clock::now();
        std::vector<GuideLine> lines = find_lines(grey.v, grey.width, grey.height);
        const auto c = clock::now();
        ++upright_line_runs_;
        upright_lines_ = UprightLines{generation_, lens, g.turn, g.mirror, std::move(lines)};
        t.grey_ms = ms(a, b);
        t.lines_ms = ms(b, c);
    }
    const PxSize frame = turned_size(img_w_, img_h_, g);
    const auto a = clock::now();
    std::optional<UprightFound> r = solve_upright(upright_lines_->lines, mode, frame.w, frame.h);
    t.solve_ms = ms(a, clock::now());
    upright_times_ = t;
    return r;
}

void MainWindow::drop_stale_ae() {
    if (ae_preview_ && decoded_ && ae_preview_->lens != ae_lens_key(decoded_->image, settings_.lens)) {
        set_ae_preview(nullptr);
        scene_asked_ = false;   // final review I2: dropped for the lens: the Scene Curve plot asks the loader again
    }
}

void MainWindow::ensure_ae_preview() {
    drop_stale_ae();
    if (ae_preview_ || !decoded_ || !render_) return;
    if (loader_) set_ae_preview(loader_->wait_preview(generation_));   // review M5: the AE thread's, never twice
    drop_stale_ae();
    if (ae_preview_) return;
    const raw::LinearImage& img = decoded_->image;
    set_ae_preview(std::make_shared<const AePreview>(
        ae_preview_of(img, render_->baked().aces_to_prophoto, settings_.lens)));   // plan 20: of the lens-corrected picture
}

void MainWindow::update_scene_backdrop() {
    CurveEditor* ed = panel_->curve_editor("scene_curve");
    if (!ed || !ed->on_screen() || photo_.empty() || !decoded_ || !render_) return;
    const RenderSettings& s = panel_->settings();   // the panel's: a held drag is in it
    drop_stale_ae();
    if (!ae_preview_) {
        if (loader_) {   // the AE thread makes it (once asked); on_ae comes back here
            if (!std::exchange(scene_asked_, true)) loader_->want_preview(generation_, settings_.lens);
            return;
        }
        ensure_ae_preview();   // no loader: the UI thread (it waits for any build in flight)
        if (!ae_preview_) return;
    }
    const double gain = (s.auto_exposure ? s.ae_ev : 0.0) + s.exposure_ev;
    if (scene_for_gen_ == ae_preview_gen_ && scene_key_ && scene_key_->first == s.scene_curve && scene_key_->second == gain)
        return;
    const Mat3& rgb_to_xyz = render_->baked().prophoto.rgb_to_xyz;
    ed->set_backdrop(scene_distribution(*ae_preview_, s.scene_curve, gain,
                                        {rgb_to_xyz.m[1][0], rgb_to_xyz.m[1][1], rgb_to_xyz.m[1][2]}));
    scene_key_ = {s.scene_curve, gain};
    scene_for_gen_ = ae_preview_gen_;
}

void MainWindow::use_ae(const std::optional<double>& loader_ev, bool leaving) {
    if (!render_) return;
    // What the GPU thread shows of this photo: its Load's settings as rendered (load_shown_), before that frame the
    // loader's metering in them, unless a Drag or Release was posted since the open
    RenderSettings shown = settings_;
    if (!posted_ && load_shown_) shown = *load_shown_;
    else if (!posted_ && loader_ev) shown.ae_ev = *loader_ev;
    const std::optional<size_t> first = pending_from_;
    pending_from_.reset();
    if (!fresh_ && !first) return;   // a photo with a record, unchanged during the open: its own values
    // Only auto-exposure settings are metered: none, no preview made
    if (!auto_exposure_) return;   // item 76: the switch off meters nothing (the ae_ev of every entry waits for it)
    ensure_ae_preview();
    if (!ae_preview_) return;
    bool amended = false;
    std::map<std::pair<std::string, std::string>, double> ev;   // per (film, camera filter), metered once here; the start's is the loader's
    if (fresh_ && loader_ev) ev.emplace(ae_loader_key_, *loader_ev);
    const auto meter = [&](RenderSettings& s) {
        const std::pair<std::string, std::string> key{s.film, s.camera_filter};
        auto it = ev.find(key);
        if (it == ev.end()) it = ev.emplace(key, meter_ae(*ae_preview_, s.film, s.camera_filter, render_->baked(), data_dir())).first;
        amended = amended || s.ae_ev != it->second;
        s.ae_ev = it->second;
    };
    // P25c-R8: only automatic entries are metered: of a fresh photo those with no value yet (a carried one is the photo's, owner 3a), and every one
    // from the first step made before the preview came (pending). k: the entry's place in amend's order, 0 the start, n + 1 step n
    // Review M4 (owner 3a): a pending step is metered only when its value is the entry before's, carried forward while the photo had no
    // preview (a film change keeps the value before); a value of its own (a paste) is kept
    const size_t pending = first ? *first + 1 : SIZE_MAX;
    size_t k = fresh_ ? 0 : pending;
    const size_t from = fresh_ ? 0 : first.value_or(history_.steps());
    double before = from == 0 ? history_.start().ae_ev : history_.step(from - 1).settings.ae_ev;   // the entry before's, as it was
    history_.amend(fresh_, from, [&](RenderSettings& s) {
        const double own = s.ae_ev;
        if (s.auto_exposure && (s.ae_ev == 0 || (k >= pending && k > 0 && s.ae_ev == before))) meter(s);
        before = own;
        ++k;
    });
    if (leaving) {   // review M2: the photo is being left; its record only
        if (amended) save_record();
        return;
    }
    RenderSettings now = live(history_.current());
    const bool held = panel_->dragging();
    if (held) {   // a slider held since before: its value kept, metered as its step will be (not the exposure's: the held value is the user's, P25c-R4)
        now = live(panel_->settings());
        if (history_.current().auto_exposure && developing_ != "exposure_ev") meter(now);
    }
    panel_->set_settings(now);
    if (now != shown) post_settings(now, held);
    else settings_ = now;
    if (amended && !relinking_) save_record();   // P9-R11: never made from the start alone; not under the old key while the worker moves the record (the reopened photo meters again)
}

std::filesystem::path MainWindow::record_path(const PhotoRef& p) const {
    return catalog_->edits_dir() / (photo_key(p) + ".json");
}

const std::wstring* MainWindow::blocked() const {
    if (!edits_) return nullptr;
    const auto it = blocked_.find(record_path(ref_));
    return it == blocked_.end() ? nullptr : &it->second;
}

// P9-R10, P9-R11: never made from the start alone (an unedited photo keeps following the photo before), but once the
// photo has a record it follows every change, back to no step (a nudge merged away, or undone and replaced) included.
void MainWindow::save_record(bool film) {
    if (!edits_ || (history_.steps() == 0 && !recorded_)) return;
    if (const std::wstring* why = blocked()) return set_status(*why);   // review I1: never silently (F28)
    if (relink_stuck_) return set_status(Str::StatusRelinkNotFinished);   // final review I3: never under a key a relink is moving (metering, a carry step)
    end_preset_preview();   // plan 34 task 2: an edit that renders nothing (a rating) ends it too
    PhotoRecord r{ref_, history_.start(), {}, history_.position(), history_.folded(), 0, history_.start_meta()};
    for (size_t k = 0; k < history_.steps(); ++k) r.steps.push_back(history_.step(k));   // `at` is not written
    tell_marks(ref_, is_edited(r), current_meta(r), current_film(r));   // P14-R9: told at once
    edits_->save(std::move(r));
    recorded_ = true;
    if (film_ && film) {   // plan 14b P14b-R5: 300 ms after the last change of the open photo its film picture is looked up
        film_settle_ref_ = ref_;
        film_settle_.start();
    }
}

MarksInputs MainWindow::marks_inputs(const RenderSettings& s) {
    note_capture_time(s);
    return app::marks_inputs(exif_.taken, s);
}

void MainWindow::note_capture_time(const RenderSettings& s) {
    if (!s.marks.stamp.active || !exif_known_ || !exif_.taken.empty() || no_time_said_) return;
    no_time_said_ = true;
    set_status(Str::StatusNoCaptureTime);
}

// P6-R5: settings that differ from the current ones are shown at once as a preview (Drag); !dragging (a slider let
// go, a key, a toggle, a choice, a button, a double-click, an undo) then asks for the full render, which the schedule
// starts kReleaseDelay later unless another Drag comes first. Before a photo is opened only the settings are kept.
void MainWindow::post_settings(const RenderSettings& s, bool dragging) {
    snap_settle_.stop();   // plan 22 (R95-2): saved after this change's own Release frame
    preset_hover_timer_->stop();   // plan 34 task 2: a preset's preview ends here; s's Drag goes out when it is not what the preview shows already (an applied preset is)
    const bool redraw = s != on_screen();
    const bool geometry_moved = s.geometry != on_screen().geometry;
    const bool changed = s != settings_;
    // plan 15c (P15c-R5): in crop mode a change of the box or the angle alone is drawn by the canvas (a View); no render is asked for
    const bool view_only = [&] {
        if (!crop_on_ || !changed || view_geometry(s.geometry) != view_geometry(settings_.geometry)) return false;
        RenderSettings a = s, b = settings_;
        a.geometry = b.geometry = Geometry{};
        return a == b;
    }();
    const QSize size_before = shown_size();   // the preview's
    if (std::exchange(preset_preview_, std::nullopt)) card_failed_.clear();   // a card asked for just before another crop took the screen failed: asked for again
    if (guide_on_ && s.transform.upright != Upright::Guided && !guide_drag_) {   // plan 21 task 5: Off (a chip, an undo, a paste): the tool has no guides to draw
        end_guide(false);
        if (shown_size() != size_before) {   // final review M2: the frame turned into the crop, as end_guide(true) tells the Navigator and the overlay
            update_navigator();
            send_overlay();
        }
        reset_cards();   // (the cards failed with the tool on; asked for again below)
    }
    settings_ = s;
    if (geometry_moved) {
        if (crop_on_ && !crop_drag_) sync_crop();
        follow_size(size_before);
        if (!dragging) send_overlay();   // the I overlay's size
    }
    preset_view_.reset();
    if ((guide_on_ || mask_on_) && (changed || redraw)) post_view();   // plan 21 task 5: the guides' marks follow the settings (a drag frame, an undo, a turn); plan 24 task 10: so do the mask handles
    quiet_until_ = std::chrono::steady_clock::now() + kReleaseDelay;   // P11-R12: the cards wait
    film_quiet_ = quiet_until_.time_since_epoch().count();             // plan 14b: so do the film thumbnails
    schedule_cards(int(kReleaseDelay.count()) + 20);
    if (!s.mist.active || s.mist.family != preparing_) set_preparing({});   // P8-R31: that type is no longer asked for
    // Film None turns `\` off; its View goes after this change's jobs, so the GPU thread never renders the old film again
    // for the let-go first (final review M4)
    const bool peek = view_.bypass;
    if (changed) show_stocks(/*post=*/false);
    const bool let_go = peek && !view_.bypass;
    if (!render_ || photo_.empty()) {
        if (let_go) post_view();
        return;
    }
    if (view_only) {
        post_view();   // the marks
        return;
    }
    note_capture_time(s);
    post_screen(s, redraw, !dragging);
    if (let_go) post_view();
}

void MainWindow::post_screen(const RenderSettings& s, bool drag, bool release) {
    update_border();
    Job j;
    j.generation = generation_;
    j.settings = s;
    j.crop_mode = frame_mode();
    const MarksInputs marks = app::marks_inputs(exif_.taken, s);
    j.stamp_text = marks.stamp_text;
    j.event = std::chrono::steady_clock::now();
    j.mask_view = mask_view_posted_ = mask_view_wanted();   // plan 24 (P24-R13): the render keeps that mask's m, or none
    if (mask_view_posted_ >= 0) ++mask_view_jobs_;
    if (view_.marks.split) j.before = live(history_.start());   // P11-R16
    if (drag) {
        j.kind = JobKind::Drag;
        render_->post(j);
        posted_ = true;
    }
    if (release) {
        j.kind = JobKind::Release;
        render_->post(std::move(j));
        posted_ = true;
    }
}

void MainWindow::follow_size(const QSize& before) {
    if (shown_size() == before) return;
    if (preset_view_ && shown_size() == preset_view_->second) {   // plan 34 task 2: the photo's own size again after a preset with another crop
        const ViewState& v = preset_view_->first;
        view_.one_to_one = v.one_to_one, view_.zoom = v.zoom, view_.fill = v.fill, view_.centre_x = v.centre_x, view_.centre_y = v.centre_y;
        preset_view_.reset();
        post_view();
    } else if (view_.one_to_one && view_.fill) {
        post_view();   // the new picture fills it
    } else if (view_.one_to_one) {
        fit();   // the old centre means nothing in the new picture
    }
    update_navigator();
}

// ---- plan 34 task 2: the preset under the mouse shown before it is chosen ---------------------------------------------------------------------------

void MainWindow::preset_hovered(const std::string& id) {
    preset_hover_ = id;
    if (id.empty()) return end_preset_preview();
    preset_hover_timer_->start(kPresetHover);   // the row before's preview stays until then
}

bool MainWindow::preset_preview_allowed() const {
    if (!render_ || closing_ || photo_.empty() || !decoded_ || shown_ != generation_ || waiting_ae_ || !edits_) return false;   // rendered (in Grid too, where load_shown_ stays unset), its values known; a preset needs a catalog
    if (view_.minimised || frame_mode() || view_.bypass) return false;   // minimised is Grid and Compare too; `\` shows the photo's own without its film
    if (panel_->dragging() || canvas_->dragging() || mask_drag_) return false;
    if (library_busy() || index_busy_ || relinking_ || relink_stuck_ || (export_blocks_ && export_ != Export::None)) return false;
    return !QApplication::activeModalWidget() && !QApplication::activePopupWidget();
}

RenderSettings MainWindow::preset_look(const Preset& p) {
    // run_paste_op's functions for the open photo, whose size and as-shot light are known
    RenderSettings s = pasted_look(
        history_.current(), presets_.source_of(p), p.groups, ref_, [this](const PhotoRef&) { return std::optional(PxSize{img_w_, img_h_}); },
        [this](const PhotoRef&) { return panel_->photo(); });
    if (auto_exposure_ && s.auto_exposure && s.has_film() && s.ae_ev == 0) {   // as access_for_open_photo meters it (use_ae), through the preset's lens
        ensure_ae_preview();
        std::shared_ptr<const AePreview> p_ae = ae_preview_;
        if (p_ae && p_ae->lens != ae_lens_key(decoded_->image, s.lens))
            p_ae = std::make_shared<const AePreview>(ae_preview_of(decoded_->image, render_->baked().aces_to_prophoto, s.lens));
        if (p_ae) s.ae_ev = meter_ae(*p_ae, s.film, s.camera_filter, render_->baked(), data_dir());
    }
    return live(s);
}

void MainWindow::show_preset_preview() {
    const Preset* p = presets_.find(preset_hover_);
    if (!p || !preset_preview_allowed()) return end_preset_preview();
    RenderSettings s;
    try {
        s = preset_look(*p);
    } catch (const std::exception&) {   // a press says why
        return end_preset_preview();
    }
    if (s == on_screen()) return;
    if (s == settings_) return end_preset_preview();
    if (preset_nav_.isNull()) preset_nav_ = navigator_->image();
    const QSize before = shown_size();
    const bool geometry_moved = s.geometry != on_screen().geometry;
    if (!preset_view_ || preset_view_->second == before) preset_view_ = {view_, before};
    preset_preview_ = std::move(s);
    developing_.clear();   // no change is being made
    snap_settle_.stop();
    if (geometry_moved) {
        follow_size(before);
        send_overlay();
    }
    if (mask_on_) post_view();   // the handles' marks
    quiet_until_ = std::chrono::steady_clock::now() + kReleaseDelay;   // as post_settings: the cards and the film thumbnails wait
    film_quiet_ = quiet_until_.time_since_epoch().count();
    post_screen(*preset_preview_, true, true);
}

void MainWindow::end_preset_preview(bool post) {
    if (!preset_hover_timer_) return;   // the window is being made
    preset_hover_timer_->stop();
    if (!post) preset_nav_ = {};   // the photo left, also when its preview has ended already
    if (!preset_preview_) return;
    developing_.clear();
    if (post) return post_settings(settings_, false);
    preset_preview_.reset();
    preset_view_.reset();   // another photo opens fitted
}

void MainWindow::undo() {
    if (reject_while_busy()) return;   // plan 14b
    panel_->commit_edit();   // a value typed in an open box is a step before the one undone (the bar takes no focus)
    meta_panel_->commit();   // final review M3: as Develop's box: committed first, so the text is a step and the undo takes it back (not a redo branch lost after)
    end_lost_press();
    if (!develop_ && (mode_ == Mode::Grid || mode_ == Mode::Compare)) return walk_group_in_grid(true);   // plan 15b: Compare is a Library view, as Grid
    if (photo_.empty() || panel_->dragging() || !history_.can_undo()) return;
    developing_ = history_.step(history_.position() - 1).control;   // P8-R22: the step taken back
    const uint64_t lib = history_.step(history_.position() - 1).lib;
    show_step(*history_.undo());
    save_record();   // P9-R11: the position too
    if (lib) walk_group_after_open(lib, true);
}

void MainWindow::redo() {
    if (reject_while_busy()) return;   // plan 14b
    panel_->commit_edit();
    meta_panel_->commit();   // final review M3
    end_lost_press();
    if (!develop_ && (mode_ == Mode::Grid || mode_ == Mode::Compare)) return walk_group_in_grid(false);
    if (photo_.empty() || panel_->dragging() || !history_.can_redo()) return;
    developing_ = history_.step(history_.position()).control;   // P8-R22: the step brought back
    const uint64_t lib = history_.step(history_.position()).lib;
    show_step(*history_.redo());
    save_record();
    if (lib) walk_group_after_open(lib, false);
}

// The photos the worker saved (their record, whether it is edited) are told to the edited marks and the film thumbnails on
// the UI thread, when the op is done (P14b-R7).
struct MainWindow::Saved {
    struct Photo {
        PhotoRef photo;
        bool edited;
        PhotoMeta meta;
        std::string film;   // plan 26 (P26-R7): the stock id of the photo's current settings
    };
    std::mutex mu;
    std::vector<Photo> photos;
    bool film = true;   // false: the op changed the photos' info only, their film thumbnails stay (P14b-R10)
};

// P14-R4 (plan 14 task 5). The open photo's own step was taken back (brought back) already; the group's other photos follow,
// unless the step's lib is no group of this journal's or of this photo (an orphan: its group was dropped, or never held it).
void MainWindow::walk_group_after_open(uint64_t lib, bool undo) {
    const LibraryGroup* g = journal_->find(lib);
    if (!g) return;
    const std::optional<std::vector<PhotoRef>> photos = journal_->photos_of(lib);
    if (photos && std::find(photos->begin(), photos->end(), ref_) == photos->end()) return;   // an ordinary step
    // M4: a redo of a group that is not the journal's next one stays on this photo: the journal would keep it undone,
    // and the next paste would drop it from the journal with its photos' steps applied
    if (!undo && (!journal_->to_redo() || journal_->to_redo()->id != lib)) return;
    LibraryGroup rest = *g;   // photos empty: the group's file is unreadable (plan 14b R8): every other photo counts as skipped
    if (photos) {
        rest.photos = *photos;
        std::erase(rest.photos, ref_);
        rest.count = rest.photos.size();
    } else {
        rest.count = g->count > 0 ? g->count - 1 : 0;
    }
    const LibraryGroup* edge = undo ? journal_->to_undo() : journal_->to_redo();   // T3-2: only the newest applied (next undone) group
    walk_group(std::move(rest), undo, true, edge && edge->id == lib);
}

// Grid: the journal's newest group (Ctrl+Z) or the next one (Ctrl+Y), the open photo through its History.
void MainWindow::walk_group_in_grid(bool undo) {
    const LibraryGroup* g = undo ? journal_->to_undo() : journal_->to_redo();
    if (!g) return;
    LibraryGroup group = *g;
    if (auto photos = journal_->photos_of(group.id)) group.photos = std::move(*photos);
    walk_group(std::move(group), undo, false, true);
}

// `group`'s photos taken back (brought back) one library step: inline up to LibraryWorker::kInlineMax photos, else on the
// worker (the open photo first, here). No photos with a count: the group's file cannot be read, all of them are skipped.
void MainWindow::walk_group(LibraryGroup group, bool undo, bool open_done, bool move_journal) {
    // plan 14c: what these kinds changed is no photo's step (a membership, a list): each is taken back or done again on its store (tasks 2 and 3)
    if (group.kind == "preset_list") return walk_preset_list_step(group, undo, move_journal);   // plan 14c task 2 (P14c-R0)
    if (group.kind == "collection_list") return walk_collection_list_step(group, undo, move_journal);   // plan 14c task 3 (P14c-R0)
    if (group.kind == "smart_list") return walk_smart_list_step(group, undo, move_journal);             // plan 26 task 5 (P26-R9)
    if (group.kind == "collection") return walk_collection_group(group, undo, move_journal);            // plan 14c task 3 (P14c-R6)
    if (group.kind == "metadata") return walk_metadata_group_ui(group, undo, move_journal);             // plan 25 task 4 (P25-R3)
    // plan 16 (P16-R8): a "remove" group moves the list only (and one this OTARU cannot read is skipped); a "create" group goes the records' way below, its list change after
    if (group.kind == "virtual_copy" && copy_group_op(group.extra) != "create") return walk_copy_remove(group, undo, move_journal);
    const bool create_group = group.kind == "virtual_copy";
    const auto finish = [this, undo, open_done, move_journal](size_t changed, size_t skipped, const std::wstring& list_problem) {
        std::wstring problem;
        if (move_journal) problem = journal_write([undo](LibraryJournal& j) { j.moved(undo ? -1 : 1); });
        if (!list_problem.empty()) problem += (problem.empty() ? L"" : L"  ") + list_problem;
        show_group_result(undo, changed + (open_done ? 1 : 0), skipped, problem);
    };
    if (group.photos.empty()) {
        finish(0, group.count, create_group && open_done ? copies_walked(undo, true, {}) : std::wstring());   // the open copy's own step went already
        flush_film_changed();
        return;
    }
    auto saved = std::make_shared<Saved>();
    saved->film = group_changes_look(group.kind);   // 14b final review M3, plan 14c: a meta group changed the photos' info only (paste, preset, reset: the look)
    LibraryRun run;
    run.targets = group.photos;
    if (!open_done && edits_) run.open = ref_;
    run.make = [group, undo](const std::vector<PhotoRef>& targets) {
        LibraryGroup part = group;
        part.photos = targets;
        return LibraryOp([part = std::move(part), undo](RecordAccess& acc) { return undo ? undo_group(acc, part) : redo_group(acc, part); });
    };
    run.ui = open_done ? other_photos_access(saved->film) : access_for_open_photo(saved->film);
    run.other = worker_access(saved);
    run_library(undo ? Str::WorkUndoing : Str::WorkRedoing, std::move(run), saved, [this, finish, create_group, undo, open_done](GroupResult r) {
        finish(r.changed, r.skipped, create_group ? copies_walked(undo, open_done, r) : std::wstring());
    });
}

RecordAccess MainWindow::worker_access(const std::shared_ptr<Saved>& saved) {
    if (!edits_) return {[](const PhotoRef&) { return std::optional<PhotoRecord>{}; }, [](PhotoRecord) {}};
    RecordAccess a = access_of(*edits_);
    return {a.load, [saved, save = a.save](PhotoRecord r) {
                {
                    const std::lock_guard lk(saved->mu);
                    saved->photos.push_back({r.photo, is_edited(r), current_meta(r), current_film(r)});
                }
                save(std::move(r));
            }};
}

void MainWindow::run_library(Str work, LibraryRun run, std::shared_ptr<Saved> saved, std::function<void(GroupResult)> done) {
    if (run.targets.size() > LibraryWorker::kInlineMax) stop_index_ahead();   // plan 28 (R19): a worker op starts: the idle batch yields
    busy_work_ = work;
    run_library_op(
        *worker_, std::move(run),
        [this, saved, done = std::move(done)](GroupResult r) {
            guarded(*this, [&] {
                busy_timer_.stop();   // the op is over: the bar goes before the result is told
                strip_card_->set_busy(-1, {});
                busy_line_->set_fraction(-1);
                {
                    const std::lock_guard lk(saved->mu);
                    for (const Saved::Photo& s : saved->photos) {
                        tell_marks(s.photo, s.edited, s.meta, s.film);         // P14-R9, P14b-R12
                        if (film_ && saved->film) film_dirty_.push_back(s.photo);   // P14b-R4
                    }
                }
                done(std::move(r));
                flush_film_changed();   // once, for every photo the op changed
                sync_film_gate();       // the film gate looks at library_busy (the gate timer is the fallback)
            });
        },
        this);
    if (library_busy()) {   // it went to the worker
        busy_timer_.start();
        show_busy();
    }
}

void MainWindow::tell_marks(const PhotoRef& p, bool edited, const PhotoMeta& meta, const std::string& film) {
    if (!edited_marks_) return;
    const std::string key = photo_key(p);
    edited_marks_->set(key, edited, film);
    edited_marks_->set_meta(key, meta);
    filmstrip_->mark_ready(key);   // its cell's footer and badge
    grid_->mark_ready(key);
    request_rebuild();   // plan 14b task 7: a photo that stops matching (or starts to) leaves (joins) the filtered list
}

bool MainWindow::alt_held() const {
    return alt_for_test_ ? *alt_for_test_ : bool(QGuiApplication::keyboardModifiers() & Qt::AltModifier);
}

bool MainWindow::reject_while_busy(bool writes) {
    if (relink_stuck_ && writes) {   // final review I3: a relink could not be finished; a change now would be made under a key it is moving
        set_status(Str::StatusRelinkNotFinished);
        return true;
    }
    if (index_busy_) {   // plan 14c task 5 (P14c-R12): the folder index is read for a sort by time
        const auto [done, total] = index_->progress();
        set_status(qtr(Str::WorkReading).arg(total ? int(100.0 * double(done) / double(total)) : 0).toStdWString());
        return true;
    }
    if (!relinking_ && (!worker_ || !library_busy_guard(*worker_))) return false;   // plan 28: relinking_ also covers the turn between the worker's end and the window's refresh
    const auto [done, total] = worker_ ? worker_->progress() : std::pair<size_t, size_t>{};
    set_status(qtr(Str::StatusBusy).arg(QString::fromStdWString(count_text(done)), QString::fromStdWString(count_text(total))).toStdWString());
    return true;
}

bool MainWindow::reject_without_catalog() {
    if (edits_) return false;
    set_status(Str::InfoNoCatalog);
    return true;
}

// P14b-R16: the bar (in the film strip's head line, or the window's bottom line when the strip is hidden) and its text.
void MainWindow::show_busy() {
    double fraction = -1;
    QString text;
    if (library_busy()) {
        const auto [done, total] = worker_->progress();
        fraction = total ? std::min(1.0, double(done) / double(total)) : 0.0;
        text = busy_work_ == Str::WorkChecking ? qtr(busy_work_).arg(qulonglong(done)).arg(qulonglong(total))   // plan 28 task 5: "Checking… N / M"
                                               : qtr(busy_work_).arg(int(fraction * 100));
    } else if (index_busy_) {   // plan 14c task 5
        const auto [done, total] = index_->progress();
        fraction = total ? std::min(1.0, double(done) / double(total)) : 0.0;
        text = qtr(Str::WorkReading).arg(int(fraction * 100));
    } else {
        busy_timer_.stop();
    }
    const bool on_strip = !strip_card_->isHidden();
    strip_card_->set_busy(on_strip ? fraction : -1, text.toStdWString());
    busy_line_->set_fraction(on_strip ? -1 : fraction);
}

// Closing: the running op is not cancelled, it is waited for, and its done (the journal, the info line) runs here.
void MainWindow::finish_worker() {
    if (!library_busy()) return;
    stop_following_ = true;   // add_to_catalog_then's job is the one that ends early: what it moved is in the list, the next open does the rest
    std::unique_ptr<LibraryWorker> old = std::move(worker_);
    worker_ = std::make_unique<LibraryWorker>();
    old.reset();   // waits for the op
    QCoreApplication::sendPostedEvents(this, QEvent::MetaCall);
}

std::wstring MainWindow::journal_write(const std::function<void(LibraryJournal&)>& f) {
    if (relinking_) return qtr(Str::WorkRelinking).arg(0).toStdWString();   // C1: the engine works on a copy of the journal; the original is not written meanwhile
    if (relink_stuck_) return std::wstring(app::tr(Str::StatusRelinkNotFinished));   // final review I3
    if (catalog_) {
        std::error_code ec;   // the folder is made with the catalog's first photo; a catalog without one has none yet
        std::filesystem::create_directories(catalog_->library_dir(), ec);
    }
    try {
        f(*journal_);
    } catch (const std::exception& e) {
        return std::wstring(app::tr(Str::ErrorJournalWrite)) + widen(e.what());
    }
    return {};
}

void MainWindow::show_group_result(bool undo, size_t photos, size_t skipped, const std::wstring& problem) {
    std::wstring text = qtr(undo ? Str::StatusUndone : Str::StatusRedone).arg(photos_text(photos)).arg(qulonglong(skipped)).toStdWString();
    if (!problem.empty()) text += L"  " + problem;   // the counts stay: the journal's error is told beside them
    set_status(text);
    show_history();
}

RecordAccess MainWindow::other_photos_access(bool film) {
    if (!edits_) return {[](const PhotoRef&) { return std::optional<PhotoRecord>{}; }, [](PhotoRecord) {}};
    RecordAccess a = access_of(*edits_);
    return {a.load, [this, film, save = a.save](PhotoRecord r) {
                tell_marks(r.photo, is_edited(r), current_meta(r), current_film(r));   // P14-R9: told at once
                if (film_ && film) film_dirty_.push_back(r.photo);   // plan 14b: looked up again by flush_film_changed
                save(std::move(r));
            }};
}

// The open photo is `edits_ && p == ref_`: history_ is ref_'s whether or not its picture decoded (final review M2).
RecordAccess MainWindow::access_for_open_photo(bool film) {
    RecordAccess other = other_photos_access(film);
    return {[this, load = other.load](const PhotoRef& p) -> std::optional<PhotoRecord> {
                if (edits_ && p == ref_) {
                    if (const std::wstring* why = blocked()) throw std::runtime_error(narrow(*why));   // M1: never written (F28), so skipped, not counted
                    return record_of(history_, ref_, 0);
                }
                return load(p);
            },
            [this, film, save = other.save](PhotoRecord r) {
                if (!edits_ || r.photo != ref_) return save(std::move(r));
                developing_.clear();
                const size_t at = history_.steps();
                const RenderSettings before = history_.current();
                history_.restore(r.start, std::move(r.steps), r.position, r.folded, r.start_meta);
                // M3: a step made before the photo's values are known (decoding, or waiting for its metering) is metered
                // from its decode like any other (show_index's pending_from_)
                if ((!decoded_ || waiting_ae_) && history_.steps() > at && !photo_.empty())
                    pending_from_ = std::min(pending_from_.value_or(at), at);
                // P14b-R10: a step of the photo's info only (the settings are the same) shows in the History list and the lines,
                // and renders nothing
                // P25c-R10: a step that left the photo automatic with no value yet (Reset Settings, a paste of an automatic photo not metered) is
                // metered as an open's: now from the decode, else at its PhotoInfo or the loader's metering (fresh_: every such entry)
                const RenderSettings& cur = history_.current();
                const bool unmetered = cur.auto_exposure && cur.has_film() && cur.ae_ev == 0 && !photo_.empty();
                if (unmetered) fresh_ = true;
                if (unmetered && auto_exposure_ && decoded_ && !waiting_ae_) {   // plan 34 task 2: before it is shown: no frame at 0 EV after a preset's preview
                    settings_.lens = cur.lens;   // metered through the step's lens (drop_stale_ae)
                    try {
                        use_ae(std::nullopt);
                    } catch (const std::exception&) {   // no preview: the value waits for the next open
                    }
                }
                if (history_.current() == before) show_history();
                else show_step(history_.current());   // the panel and the screen, the History list
                save_record(film);                    // the record, the edited mark
            }};
}

void MainWindow::copy_settings(bool dialog) {
    panel_->commit_edit();   // a value typed in an open box is the newest step
    end_lost_press();
    if (photo_.empty() || panel_->dragging()) return;
    CopyMask m = copy_mask_;
    if (dialog) {
        if (!show_copy_dialog) return;
        CopyDialog d(copy_mask_, this);
        if (!show_copy_dialog(d)) return;
        m = copy_mask_ = d.mask();
        save_config();   // app.json "copy_sections"; a failure is on the info line
    }
    copied_ = Copied{ref_, history_.current(), m};
}

std::vector<PhotoRef> MainWindow::paste_targets() const {
    std::vector<PhotoRef> v;
    const Selection& picked = filmstrip_->selection();
    if (picked.count() > 0) {
        for (const size_t i : picked.indices())
            if (i < source_.photos.size()) v.push_back(source_.photos[i]);
    } else if (!photo_.empty()) {
        v.push_back(ref_);
    }
    return v;
}

void MainWindow::paste_settings() {
    if (reject_while_busy()) return;   // plan 14b
    panel_->commit_edit();   // as undo(): the open box's value and a held drag are steps before the paste
    end_lost_press();
    if (panel_->dragging() || reject_without_catalog()) return;   // plan 14c: no catalog, no library step
    if (!copied_) return set_status(Str::StatusNothingCopied);
    std::vector<PhotoRef> targets = paste_targets();
    std::erase(targets, copied_->photo);   // the source photo itself is skipped
    run_paste_op(copied_->settings, copied_->mask, std::move(targets), "paste", "paste_settings", Str::WorkPasting, [this](const GroupResult& r) {
        return qtr(Str::StatusPasted).arg(photos_text(r.changed)).arg(qulonglong(r.unchanged)).toStdWString();
    });
}

// The one shape of paste_settings and apply_preset (plan 14c task 2 fix 1): `source`'s groups in `mask` on `targets` as ONE library step through
// apply_paste (History name `control`, journal kind `kind`, the bar's text `work`); also for one photo (F-I2: the Grid's Ctrl+Z undoes it). No targets: the
// line says so with no op. `counts` is the info line's first part from the result; the skipped part and the journal's problem follow it.
void MainWindow::run_paste_op(const RenderSettings& source, CopyMask mask, std::vector<PhotoRef> targets, const char* kind, std::string control, Str work,
                              std::function<std::wstring(const GroupResult&)> counts, const Orient& orient) {
    // what it tells: the journal group (only the photos that got a tagged step; never a group of none), the counts
    const auto finish = [this, kind, counts](uint64_t lib, GroupResult r) {   // lib: the number reserved before the op (0: no op was started)
        std::wstring problem;
        if (r.changed > 0) {
            problem = journal_write([&](LibraryJournal& j) { j.add(lib, kind, r.photos); });
            if (auto_exposure_) mark_edited_with_ae();   // item 76: a step made while on
        }
        std::wstring text = counts(r);
        if (r.skipped) text += qtr(Str::StatusPasteSkipped).arg(qulonglong(r.skipped)).toStdWString();
        if (!problem.empty()) text += L"  " + problem;   // the counts stay: the journal's error is told beside them
        set_status(text);
        show_history();
    };
    if (targets.empty()) {
        finish(0, {});
        return;
    }
    if (targets.size() >= 2) {   // P14-R12: the line says so first
        set_status(Str::StatusPasting);
        info_->repaint();
    }
    // plan 14c (14b final review M1): the group's number is taken and written first, so a crash or a throw in the op never lets it be used twice
    uint64_t lib = 0;
    if (const std::wstring problem = journal_write([&](LibraryJournal& j) { lib = j.reserve_id(); }); !problem.empty()) return set_status(problem);
    auto saved = std::make_shared<Saved>();
    LibraryRun run;
    run.targets = std::move(targets);
    if (edits_) run.open = ref_;
    // a photo with no record starts from the defaults and its own grain seed (P14-R3); the worker reads nothing of the window
    // plan 21 (P21-R7, final review I2): each target's Constrain Crop is fitted by its own upright size: the open photo's is known, any other's is read from the
    // file's headers (raw::read_info, no decode; apply_paste asks only when a Constrain Crop is involved); a file whose headers cannot be read keeps the crop as pasted
    std::function<std::optional<PxSize>(const PhotoRef&)> size_of = [open = ref_, w = img_w_, h = img_h_](const PhotoRef& p) -> std::optional<PxSize> {
        if (w > 0 && p == open) return PxSize{w, h};
        try {
            const raw::RawInfo ri = raw::read_info(p.path);
            if (ri.width > 0 && ri.height > 0) return PxSize{ri.width, ri.height};
        } catch (const std::exception&) {
        }
        return std::nullopt;
    };
    // plan 29 task 1: a paste of one white-balance row reads the target's as-shot light: the open photo's is the panel's (what its rows showed), any other's
    // is read from the file's headers (raw::read_as_shot_xy, no decode); a file whose headers cannot be read keeps its white balance
    std::function<std::optional<Vec2>(const PhotoRef&)> as_shot_of = [open = ref_, xy = panel_->photo()](const PhotoRef& p) -> std::optional<Vec2> {
        if (xy && p == open) return xy;
        try {
            return raw::read_as_shot_xy(p.path);
        } catch (const std::exception&) {
        }
        return std::nullopt;
    };
    run.make = [source, mask, lib, control, orient, size_of, as_shot_of](const std::vector<PhotoRef>& part) {
        return LibraryOp([source, mask, lib, control, orient, size_of, as_shot_of, part](RecordAccess& acc) {
            if (orient.g) return apply_orient(acc, part, orient, lib, new_photo_settings, std::chrono::steady_clock::now(), control);
            return apply_paste(acc, part, source, mask, lib, new_photo_settings, std::chrono::steady_clock::now(), control, size_of, as_shot_of);
        });
    };
    run.ui = access_for_open_photo();
    run.other = worker_access(saved);
    run_library(work, std::move(run), saved, [finish, lib](GroupResult r) { finish(lib, std::move(r)); });
}

// plan 14c task 2 (P14c-R3, R4): Apply Preset is paste_settings with the preset's settings and groups as the source: one library step of kind "preset" (History
// "Apply Preset"), also for one photo; the photo's own grain seed, auto exposure, rating and label are not in any group, so they stay.
void MainWindow::apply_preset(const std::string& id) {
    if (reject_while_busy()) return;
    panel_->commit_edit();   // as paste_settings
    end_lost_press();
    if (panel_->dragging() || reject_without_catalog()) return;
    const Preset* found = presets_.find(id);
    if (!found) return;
    const Preset preset = *found;
    std::vector<PhotoRef> targets = paste_targets();
    if (targets.empty()) return;
    RenderSettings source;
    try {
        source = presets_.source_of(preset);
    } catch (const std::exception& e) {
        return set_status(widen(e.what()));
    }
    // plan 34: the step carries the preset's name as it is now (step_label reads it after the '#'; a later rename or delete leaves it)
    run_paste_op(source, preset.groups, std::move(targets), "preset", "apply_preset#" + narrow(preset.name), Str::WorkPreset, [this, name = preset.name](const GroupResult& r) {
        return qtr(Str::StatusPresetApplied)
            .arg(QString::fromStdWString(name), photos_text(r.changed), QString::number(r.unchanged))   // one arg(): a name with "%2" stays
            .toStdWString();
    });
    end_preset_preview();   // plan 34 task 2: still on when the open photo got no step (its settings already, or not picked)
}

// plan 14c task 4 (P14c-R8): Reset Settings is paste_settings with app_default_settings() as the source and all twelve groups as the mask: one library step of kind
// "reset" (History "Reset Settings"), also for one photo; the grain seed is no group's, so it stays (as do rating, flag and label). Plan 25c (P25c-R6):
// the Exposure group's source is automatic (ae_ev 0): each photo becomes automatic again, metered when it is opened with the switch on.
void MainWindow::reset_settings() {
    if (reject_while_busy()) return;
    panel_->commit_edit();   // as paste_settings
    end_lost_press();
    if (panel_->dragging() || reject_without_catalog()) return;
    std::vector<PhotoRef> targets = paste_targets();
    if (targets.empty()) return;
    RenderSettings source = app_default_settings();
    source.auto_exposure = true;
    run_paste_op(source, (CopyMask(1) << kCopyGroups) - 1, std::move(targets), "reset", "reset_settings", Str::WorkReset, [this](const GroupResult& r) {
        return qtr(Str::StatusReset).arg(photos_text(r.changed)).arg(qulonglong(r.unchanged)).toStdWString();
    });
}

void MainWindow::reload_presets() {
    presets_ = PresetStore(presets_path);
    show_presets();
    if (!presets_.writable()) set_status(presets_.read_error() ? Str::StatusPresetsUnreadable : Str::StatusPresetsNewer);
}

void MainWindow::set_presets_height(int px) {
    presets_height_ = std::max(px, 0);
    show_presets();
}

// The grip's drag (owner 2026-12-14): the wish is the asked height (one row at least); the layout then gives the section what the card has room for
// (the History keeps kHistoryMin), and a wish above that is taken down to it so the next layout does not jump. The stored presets_height_ waits
// for the drag's end (SplitGrip::on_done). Returns the height the section has.
int MainWindow::drag_presets_height(int px) {
    presets_scroll_->set_wish(std::max(px, kRowHeight));
    left_->layout()->activate();
    if (presets_scroll_->height() < presets_scroll_->maximumHeight()) {
        presets_scroll_->set_wish(presets_scroll_->height());
        left_->layout()->activate();
    }
    return presets_scroll_->height();
}

// The section's rows (as tall as they are, five at most, the rest scrolls) and Photo > Apply Preset's entries.
void MainWindow::show_presets() {
    if (!preset_list_ || !apply_preset_menu_) return;
    std::vector<PresetList::Row> rows;
    for (const Preset& p : presets_.list()) rows.push_back({p.id, p.name, false, p.rating, p.note});
    const int shown = int(std::min<size_t>(std::max<size_t>(rows.size(), 1), size_t(kPresetRowsShown)));
    end_preset_preview();   // plan 34 task 2: the previewed one may be gone or another now
    preset_list_->set_rows(std::move(rows));
    presets_scroll_->set_wish(presets_height_ > 0 ? std::max(presets_height_, kRowHeight) : shown * kRowHeight);   // owner 2026-12-14: the dragged height, once set
    apply_preset_menu_->clear();
    if (presets_.list().empty()) {
        apply_preset_menu_->addAction(qtr(Str::PresetsNone))->setEnabled(false);
        return;
    }
    for (const Preset& p : presets_.list()) {
        const std::string id = p.id;
        apply_preset_menu_->addAction(QString::fromStdWString(p.name).replace(u'&', QStringLiteral("&&")), this,
                                      [this, id] { guarded(*this, [&] { apply_preset(id); }); });
    }
}

QMenu* MainWindow::preset_menu(const std::string& id) {
    if (preset_menu_) preset_menu_->deleteLater();
    preset_menu_ = new QMenu(this);
    preset_menu_->addAction(qtr(Str::PresetUpdate), this, [this, id] { guarded(*this, [&] { update_preset(id); }); });
    preset_menu_->addAction(qtr(Str::PresetRename), this, [this, id] { guarded(*this, [&] { rename_preset(id); }); });
    QMenu* stars = preset_menu_->addMenu(qtr(Str::MenuSetRating));   // owner 2026-12-25
    const Preset* preset = presets_.find(id);
    for (int k = 0; k <= 5; ++k) {
        QAction* a = stars->addAction(qtr(Str(int(Str::ActRating0) + k)), this, [this, id, k] { guarded(*this, [&] { rate_preset(id, k); }); });
        a->setCheckable(true);
        a->setChecked(preset && preset->rating == k);
    }
    preset_menu_->addAction(qtr(Str::PresetNote), this, [this, id] { guarded(*this, [&] { note_preset(id); }); });
    preset_menu_->addAction(qtr(Str::PresetDelete), this, [this, id] { guarded(*this, [&] { delete_preset(id); }); });
    return preset_menu_;
}

namespace {
Str list_step_name(std::string_view op) {
    if (op == "new") return Str::StepNewPreset;
    if (op == "rename") return Str::StepRenamePreset;
    if (op == "update") return Str::StepUpdatePreset;
    if (op == "move") return Str::StepMovePreset;
    if (op == "rating") return Str::StepRatePreset;
    if (op == "note") return Str::StepNotePreset;
    return Str::StepDeletePreset;
}
}  // namespace

// The preset list's changes are library steps of their own (P14c-R0): a step of kind "preset_list" with no photos whose "x" says what undo needs.
bool MainWindow::presets_blocked() {
    if (reject_while_busy() || reject_without_catalog()) return true;
    if (!presets_.writable()) {
        set_status(presets_.read_error() ? Str::StatusPresetsUnreadable : Str::StatusPresetsNewer);
        return true;
    }
    return false;
}

// f on the store; the section follows either way. False: it threw (a failed file write rolled the list back, so nothing changed), the info line says why
// and no journal group is made (a change without its step never exists).
bool MainWindow::preset_change(const std::function<void()>& f) {
    try {
        f();
    } catch (const std::exception& e) {
        set_status(std::wstring(app::tr(Str::ErrorPresetsWrite)) + widen(e.what()));
        show_presets();
        return false;
    }
    show_presets();
    return true;
}

// The group's number is taken and written before the store changes (a throw there refuses the change, as membership_change), so a change never lacks its step.
bool MainWindow::reserve_list_id(uint64_t& id) {
    const std::wstring problem = journal_write([&](LibraryJournal& j) { id = j.reserve_id(); });
    if (!problem.empty()) set_status(problem);
    return problem.empty();
}

void MainWindow::preset_list_step(uint64_t id, const char* op, const Preset& p, size_t index, const std::wstring& old_name, const std::string& old_settings_json) {
    add_preset_step(id, p.name, list_step_x(op, p, index, old_name, old_settings_json));
}

void MainWindow::add_preset_step(uint64_t id, const std::wstring& name, const std::string& x) {
    const std::wstring problem = journal_write([&](LibraryJournal& j) { j.add(id, "preset_list", {}, x); });
    std::wstring text = std::wstring(app::tr(list_step_name(list_step_op(x)))) + L": " + name;
    if (!problem.empty()) text += L"  " + problem;
    set_status(text);
    show_history();
}

void MainWindow::save_as_preset() {
    if (reject_while_busy()) return;
    panel_->commit_edit();
    end_lost_press();
    if (panel_->dragging() || reject_without_catalog()) return;
    if (photo_.empty()) return set_status(Str::StatusNothingToSave);
    if (!presets_.writable()) return set_status(presets_.read_error() ? Str::StatusPresetsUnreadable : Str::StatusPresetsNewer);
    if (!show_copy_dialog) return;
    CopyDialog d(look_mask(), this, true);
    if (!show_copy_dialog(d)) return;
    const std::wstring name = d.name();
    const CopyMask mask = d.mask();
    if (name.empty() || mask == 0) return;
    const RenderSettings from = history_.current();
    uint64_t lib = 0;
    if (!reserve_list_id(lib)) return;
    if (!preset_change([&] { presets_.add(name, mask, from); })) return;
    preset_list_step(lib, "new", presets_.list().back(), presets_.list().size() - 1, {});
}

// Update with Current Settings: the preset keeps its id, name, place and groups, only its settings are rewritten from the open photo (what Save as Preset reads),
// restricted to its groups and never the seed or auto exposure (PresetStore::update). No question: it is one step, undone with Ctrl+Z like the others.
void MainWindow::update_preset(const std::string& id) {
    if (presets_blocked()) return;
    panel_->commit_edit();
    end_lost_press();
    if (panel_->dragging()) return;
    if (photo_.empty()) return set_status(Str::StatusNothingToSave);
    const Preset* found = presets_.find(id);
    if (!found) return;
    const std::string old_settings = found->settings_json;
    const RenderSettings from = history_.current();
    uint64_t lib = 0;
    if (!reserve_list_id(lib)) return;
    if (!preset_change([&] { presets_.update(id, from); })) return;
    const Preset now = *presets_.find(id);
    if (now.settings_json == old_settings) return;   // the same values: nothing changed, no step
    const size_t index = size_t(std::ranges::find(presets_.list(), id, &Preset::id) - presets_.list().begin());
    preset_list_step(lib, "update", now, index, {}, old_settings);
}

void MainWindow::rename_preset(const std::string& id) {
    if (presets_blocked()) return;
    const Preset* found = presets_.find(id);
    if (!found || !ask_preset_name) return;
    const std::wstring old_name = found->name;
    std::optional<std::wstring> asked = ask_preset_name(old_name);
    if (!asked) return;
    std::wstring name = *asked;
    if (name.size() > PresetStore::kMaxName) name.resize(PresetStore::kMaxName);
    if (name.empty() || name == old_name) return;
    uint64_t lib = 0;
    if (!reserve_list_id(lib)) return;
    if (!preset_change([&] { presets_.rename(id, name); })) return;
    const Preset now = *presets_.find(id);
    if (now.name == old_name) return;   // the same name after all (spaces): nothing changed, no step
    const size_t index = size_t(std::ranges::find(presets_.list(), id, &Preset::id) - presets_.list().begin());
    preset_list_step(lib, "rename", now, index, old_name);
}

void MainWindow::mark_preset(const std::string& id, const char* op, const std::function<void()>& f) {
    const Preset before = *presets_.find(id);
    const size_t old_index = presets_.index_of(id);
    uint64_t lib = 0;
    if (!reserve_list_id(lib) || !preset_change(f)) return;
    const Preset now = *presets_.find(id);
    const size_t index = presets_.index_of(id);
    if (now == before && index == old_index) return;   // nothing changed, no step
    add_preset_step(lib, now.name, list_step_x(op, now, index, before, old_index));
}

void MainWindow::move_preset(const std::string& id, size_t to) {
    if (presets_blocked() || !presets_.find(id)) return;
    mark_preset(id, "move", [&] { presets_.move(id, to); });
}

void MainWindow::rate_preset(const std::string& id, int rating) {
    if (presets_blocked() || !presets_.find(id)) return;
    mark_preset(id, "rating", [&] { presets_.set_rating(id, rating); });
}

void MainWindow::note_preset(const std::string& id) {
    if (presets_blocked() || !ask_preset_note) return;
    const Preset* found = presets_.find(id);
    if (!found) return;
    const std::optional<std::wstring> asked = ask_preset_note(found->name, found->note);
    if (!asked || presets_blocked() || !presets_.find(id)) return;   // the window was open a while
    mark_preset(id, "note", [&] { presets_.set_note(id, *asked); });
}

void MainWindow::delete_preset(const std::string& id) {
    if (presets_blocked()) return;
    const Preset* found = presets_.find(id);
    if (!found || !confirm_delete_preset) return;
    const Preset gone = *found;
    const size_t index = size_t(std::ranges::find(presets_.list(), id, &Preset::id) - presets_.list().begin());
    if (!confirm_delete_preset(gone.name)) return;
    uint64_t lib = 0;
    if (!reserve_list_id(lib)) return;
    if (!preset_change([&] { presets_.remove(id); })) return;
    preset_list_step(lib, "delete", gone, index, {});
}

// Undo or redo of a list step: the store takes it back or does it again, or skips it when the list is not as the step expects; the journal moves either way.
void MainWindow::walk_preset_list_step(const LibraryGroup& group, bool undo, bool move_journal) {
    std::string write_error;
    const bool done = apply_list_step(presets_, group.extra, undo, &write_error);
    show_presets();
    std::wstring problem;
    if (move_journal) problem = journal_write([undo](LibraryJournal& j) { j.moved(undo ? -1 : 1); });
    const Str what = list_step_name(list_step_op(group.extra));
    std::wstring text = qtr(!done ? Str::StatusListStepSkipped : undo ? Str::StatusListStepUndone : Str::StatusListStepRedone)
                            .arg(QString::fromStdWString(std::wstring(app::tr(what))))
                            .toStdWString();
    if (!write_error.empty()) text += L"  " + std::wstring(app::tr(Str::ErrorPresetsWrite)) + widen(write_error);
    if (!problem.empty()) text += L"  " + problem;
    set_status(text);
    show_history();
}

// ---- plan 14c task 3 (P14c-R0, R5..R7): collections ----

void MainWindow::reload_collections() {
    collections_ = CollectionStore(catalog_ ? catalog_->collections_file() : std::filesystem::path{});
    last_import_ = catalog_ ? read_last_import(catalog_->library_dir() / L"last_import.json") : std::vector<std::filesystem::path>{};   // plan 27 (P27-R11)
    collection_id_ = 0;
    show_collections();
}

// The section's rows (All Photos, the last folder, then each collection with its number of members; as tall as they are, six at most, the rest scrolls),
// the row of the shown source marked, Library > Add to Collection's entries and Remove from Collection's enabling.
void MainWindow::show_collections() {
    if (!collection_list_ || !add_to_collection_menu_) return;
    if (collection_id_ != 0)
        if (const Collection* c = collections_.find(collection_id_); c && c->name != source_.name) {   // a rename of the shown collection
            source_.name = c->name;
            show_strip_head();
        }
    std::vector<PresetList::Row> rows;
    std::wstring all = std::wstring(app::tr(Str::CollectionAllPhotos));
    if (catalog_) all += L" · " + count_text(catalog_->photos().size());
    rows.push_back({"all", std::move(all)});
    if (!folder_dir_.empty()) rows.push_back({"folder", folder_name(folder_dir_)});
    std::unordered_set<std::wstring> listed;   // F1: a member counts when its photo (a copy is its own) is in the catalog's list
    if (catalog_)
        for (const PhotoRef& r : catalog_->photos()) listed.insert(wide(member_path(r)));
    if (!last_import_.empty()) {   // plan 27 (P27-R11): after the folder row; the number is the last import's photos still in the list (0 after Remove from Catalog)
        const size_t n = catalog_ ? size_t(std::ranges::count_if(last_import_, [&](const std::filesystem::path& m) { return listed.contains(wide(m)); })) : 0;
        rows.push_back({std::string("import"), std::wstring(app::tr(Str::ImportPrevious)) + L" · " + count_text(n)});
    }
    const size_t missing_n = missing_.empty() ? 0 : missing_photos().size();   // plan 28 (R3): after Previous Import; only while something is missing
    if (missing_n > 0) rows.push_back({std::string("missing"), std::wstring(app::tr(Str::MissingPhotos)) + L" · " + count_text(missing_n)});
    if (QAction* find_missing = actions_[size_t(Act::FindMissing)]) find_missing->setEnabled(catalog_ && missing_n > 0);   // R1
    for (const Collection& c : collections_.list()) {
        if (c.smart) {   // plan 26 (P26-R10): a funnel, no number (it is known only after the records and the folder index are read); the grid's head says it when shown
            rows.push_back({"c:" + std::to_string(c.id), c.name, true});
            continue;
        }
        const size_t n = catalog_ ? size_t(std::ranges::count_if(c.photos, [&](const std::filesystem::path& m) { return listed.contains(wide(m)); })) : c.photos.size();
        rows.push_back({"c:" + std::to_string(c.id), c.name + L" · " + count_text(n)});
    }
    const int shown = int(std::min<size_t>(rows.size(), size_t(kCollectionRowsShown)));
    collection_list_->set_rows(std::move(rows));
    collection_list_->set_current(collection_id_ != 0 ? "c:" + std::to_string(collection_id_)
                                  : filter_key_ == kCatalogSourceKey ? "all"
                                  : filter_key_ == kImportSourceKey  ? "import"
                                  : filter_key_ == kMissingSourceKey ? "missing"
                                                                     : "folder");
    collections_scroll_->set_wish(shown * kRowHeight);
    fill_add_to_collection_menu(add_to_collection_menu_);
    const Collection* shown_collection = collection_id_ != 0 ? collections_.find(collection_id_) : nullptr;
    remove_from_collection_action_->setEnabled(shown_collection && !shown_collection->smart);   // plan 26: a smart collection's photos are not taken out by hand
}

void MainWindow::fill_add_to_collection_menu(QMenu* menu) {
    menu->clear();
    if (std::ranges::none_of(collections_.list(), [](const Collection& c) { return !c.smart; })) {   // plan 26 (P26-R10): the smart ones are not in this menu
        menu->addAction(qtr(Str::CollectionsNone))->setEnabled(false);
        return;
    }
    for (const Collection& c : collections_.list()) {
        if (c.smart) continue;
        const uint64_t id = c.id;
        menu->addAction(QString::fromStdWString(c.name).replace(u'&', QStringLiteral("&&")), this, [this, id] { guarded(*this, [&] { add_to_collection(id); }); });
    }
}

QMenu* MainWindow::collection_menu(uint64_t id) {
    if (collection_menu_) collection_menu_->deleteLater();
    collection_menu_ = new QMenu(this);
    if (collections_.is_smart(id))   // plan 26 (P26-R10)
        collection_menu_->addAction(qtr(Str::SmartEdit), this, [this, id] { guarded(*this, [&] { edit_smart_collection(id); }); });
    collection_menu_->addAction(qtr(Str::PresetRename), this, [this, id] { guarded(*this, [&] { rename_collection(id); }); });
    collection_menu_->addAction(qtr(Str::PresetDelete), this, [this, id] { guarded(*this, [&] { delete_collection(id); }); });
    return collection_menu_;
}

// plan 26 (P26-R10): the section's [+]
QMenu* MainWindow::collection_add_menu() {
    if (collection_add_menu_) collection_add_menu_->deleteLater();
    collection_add_menu_ = new QMenu(this);
    collection_add_menu_->addAction(qtr(Str::ActNewCollection), this, [this] { guarded(*this, [&] { new_collection(); }); });
    collection_add_menu_->addAction(qtr(Str::SmartNew), this, [this] { guarded(*this, [&] { new_smart_collection(); }); });
    return collection_add_menu_;
}

// The collection list's changes are library steps of their own (P14c-R0): a step of kind "collection_list" with no photos whose "x" says what undo needs.
bool MainWindow::collections_blocked() {
    if (reject_while_busy() || reject_without_catalog()) return true;
    if (!collections_.writable()) {
        set_status(collections_.read_error() ? Str::StatusCollectionsUnreadable : Str::StatusCollectionsNewer);
        return true;
    }
    return false;
}

// f on the store; the section follows either way. False: it threw (a failed file write rolled the store back, so nothing changed), the info line says why
// and no journal group is made (a change without its step never exists).
bool MainWindow::collection_change(const std::function<void()>& f) {
    try {
        f();
    } catch (const std::exception& e) {
        set_status(std::wstring(app::tr(Str::ErrorCollectionsWrite)) + widen(e.what()));
        show_collections();
        return false;
    }
    show_collections();
    return true;
}

void MainWindow::collection_list_step(uint64_t id, const char* op, const Collection& c, size_t index, const std::wstring& old_name) {
    const std::string x = collection_step_x(op, c, index, old_name);
    const std::wstring problem = journal_write([&](LibraryJournal& j) { j.add(id, "collection_list", {}, x); });
    const std::string_view o = op;
    const Str what = o == "new" ? Str::StepNewCollection : o == "rename" ? Str::StepRenameCollection : Str::StepDeleteCollection;
    std::wstring text = std::wstring(app::tr(what)) + L": " + c.name;
    if (!problem.empty()) text += L"  " + problem;
    set_status(text);
    show_history();
}

void MainWindow::new_collection() {
    if (reject_while_busy()) return;
    panel_->commit_edit();
    end_lost_press();
    if (panel_->dragging() || collections_blocked() || !ask_new_collection) return;
    const std::vector<PhotoRef> targets = paste_targets();
    const std::optional<NewCollectionAnswer> asked = ask_new_collection(!targets.empty());
    if (!asked) return;
    std::wstring name = asked->name;
    name = CollectionStore::cut_name(std::move(name));
    if (name.empty()) return;
    std::vector<std::filesystem::path> paths;
    if (asked->include_selected) {
        // a photo not in the catalog's list is imported first (add_photos, as every library op); that import stays when the collection is undone
        if (const Added a = add_to_catalog(targets); !a.problem.empty()) set_status(a.problem);
        for (const PhotoRef& t : targets) paths.push_back(t.path);
    }
    uint64_t lib = 0;
    if (!reserve_list_id(lib)) return;
    uint64_t id = 0;
    if (!collection_change([&] { id = collections_.create(name, paths); })) return;
    collection_list_step(lib, "new", *collections_.find(id), collections_.list().size() - 1, {});
}

void MainWindow::smart_list_step(uint64_t id, const char* op, const Collection& c, size_t index, const Collection* before) {
    const std::string x = smart_step_x(op, c, index, before);
    const std::wstring problem = journal_write([&](LibraryJournal& j) { j.add(id, "smart_list", {}, x); });
    const std::string_view o = op;
    const Str what = o == "new" ? Str::StepNewSmart : o == "edit" ? Str::StepEditSmart : Str::StepDeleteSmart;
    std::wstring text = qtr(what).arg(QString::fromStdWString(c.name)).toStdWString();
    if (!problem.empty()) text += L"  " + problem;
    set_status(text);
    show_history();
}

// the window's title: the menu entry's words without the ellipsis
static QString smart_title(Str s) {
    QString t = qtr(s);
    if (t.endsWith(QChar(0x2026))) t.chop(1);
    return t;
}

void MainWindow::new_smart_collection() {
    if (reject_while_busy()) return;
    panel_->commit_edit();
    end_lost_press();
    if (panel_->dragging() || collections_blocked() || !ask_smart_collection) return;
    const std::optional<SmartAnswer> asked = ask_smart_collection(smart_title(Str::SmartNew).toStdWString(), {}, SmartRules{});
    if (!asked) return;
    std::wstring name = asked->name;
    name = CollectionStore::cut_name(std::move(name));
    if (name.empty()) return;
    uint64_t lib = 0;
    if (!reserve_list_id(lib)) return;
    uint64_t id = 0;
    if (!collection_change([&] { id = collections_.create_smart(name, asked->rules); })) return;
    smart_list_step(lib, "new", *collections_.find(id), collections_.list().size() - 1);
}

void MainWindow::edit_smart_collection(uint64_t id) {
    if (collections_blocked()) return;
    const Collection* found = collections_.find(id);
    if (!found || !found->smart || !ask_smart_collection) return;
    const Collection before = *found;
    const size_t index = size_t(std::ranges::find(collections_.list(), id, &Collection::id) - collections_.list().begin());
    const std::optional<SmartAnswer> asked = ask_smart_collection(smart_title(Str::SmartEdit).toStdWString(), before.name, *before.smart);
    if (!asked) return;
    std::wstring name = asked->name;
    name = CollectionStore::cut_name(std::move(name));
    if (name.empty() || (name == before.name && asked->rules == *before.smart)) return;
    uint64_t lib = 0;
    if (!reserve_list_id(lib)) return;
    if (!collection_change([&] { collections_.set_smart(id, name, asked->rules); })) return;
    const Collection now = *collections_.find(id);
    if (now == before) return;   // the same after naming (spaces): nothing changed, no step
    smart_list_step(lib, "edit", now, index, &before);
    if (collection_id_ == id && now.smart != before.smart) refresh_collection_source();   // the shown list follows the new rules
}

void MainWindow::rename_collection(uint64_t id) {
    if (collections_blocked()) return;
    const Collection* found = collections_.find(id);
    if (!found || !ask_collection_name) return;
    const Collection before = *found;
    const std::wstring old_name = before.name;
    const std::optional<std::wstring> asked = ask_collection_name(old_name);
    if (!asked) return;
    std::wstring name = *asked;
    name = CollectionStore::cut_name(std::move(name));
    if (name.empty() || name == old_name) return;
    uint64_t lib = 0;
    if (!reserve_list_id(lib)) return;
    const size_t index = size_t(std::ranges::find(collections_.list(), id, &Collection::id) - collections_.list().begin());
    if (before.smart) {   // plan 26 (P26-R9): a smart collection's rename is an edit step that changes the name only
        if (!collection_change([&] { collections_.set_smart(id, name, *before.smart); })) return;
        const Collection now = *collections_.find(id);
        if (now.name == old_name) return;
        smart_list_step(lib, "edit", now, index, &before);
        return;
    }
    if (!collection_change([&] { collections_.rename(id, name); })) return;
    const Collection now = *collections_.find(id);
    if (now.name == old_name) return;   // the same name after all (spaces): nothing changed, no step
    collection_list_step(lib, "rename", now, index, old_name);
}

void MainWindow::delete_collection(uint64_t id) {
    if (collections_blocked()) return;
    const Collection* found = collections_.find(id);
    if (!found || !confirm_delete_collection) return;
    const Collection gone = *found;   // its members and their order ride in the step's x
    const size_t index = size_t(std::ranges::find(collections_.list(), id, &Collection::id) - collections_.list().begin());
    if (!confirm_delete_collection(gone.name)) return;
    uint64_t lib = 0;
    if (!reserve_list_id(lib)) return;
    if (!collection_change([&] { collections_.remove(id); })) return;
    const bool was_shown = collection_id_ == id;
    if (gone.smart) smart_list_step(lib, "delete", gone, index);   // plan 26 (P26-R9)
    else collection_list_step(lib, "delete", gone, index, {});   // the step first: a delete is never without it (T3-1)
    if (was_shown) leave_shown_collection();
}

// A collection is a source: the catalog's photos that are its members, in the catalog's order, the open photo kept when it is one of them.
void MainWindow::show_collection(uint64_t id) {
    if (!catalog_ || reject_while_busy(false)) return;
    const Collection* c = collections_.find(id);
    if (!c) return;
    Source s{c->name, collections_.photos_of(id, catalog_->photos())};
    size_t at = 0;
    if (!photo_.empty())
        for (size_t i = 0; i < s.photos.size(); ++i)
            if (!photo_.empty() && same_photo_id(s.photos[i], ref_)) at = i;
    try {
        set_source(std::move(s), at, true, collection_source_key(id), c->smart);   // plan 26 (P26-R10): a smart collection's rules are the base
    } catch (...) {
        if (filter_key_ == collection_source_key(id)) collection_id_ = id;   // the source changed before the throw: the id agrees with it (T3-3)
        throw;
    }
    if (filter_key_ == collection_source_key(id)) collection_id_ = id;   // set_source returns early (busy) without changing the source
    show_collections();
}

void MainWindow::refresh_collection_source() {
    if (collection_id_ != 0) show_collection(collection_id_);
}

// The shown collection is gone (deleted, or the New that made it undone): the folder, else All Photos. Undo or redo bringing it back leaves the source.
void MainWindow::leave_collection_source() {
    const std::string key = filter_key_;   // the shown collection's "c:<id>" (a stale one after a catalog change too)
    collection_id_ = 0;
    if (!folder_dir_.empty()) open_folder(folder_dir_);
    if (filter_key_ == key && !relinking_) show_catalog_photos();   // no folder, or it would not open; relinking_: it opens when the worker is through
    show_collections();
}

// leave_collection_source() where the change is made already (and journaled): a throw while switching the source is told, never lost.
void MainWindow::leave_shown_collection() {
    try {
        leave_collection_source();
    } catch (const std::exception& e) {
        collection_id_ = 0;
        set_status(widen(e.what()));
    }
}

// Add to Collection / Remove from Collection: the picked photos (else the open one) in or out of the collection, ONE library step of kind "collection" with the
// photos that really changed (a photo already in it, or not in it, is no change and is not in the step).
void MainWindow::membership_change(uint64_t id, bool add, const std::vector<PhotoRef>& targets) {
    if (collections_blocked()) return;
    const Collection* found = collections_.find(id);
    if (!found || found->smart) return;   // plan 26 (P26-R10): no photo goes into or out of a smart collection by hand
    const std::wstring name = found->name;
    if (targets.empty()) return;
    // plan 14c (14b final review M1): the group's number is taken and written first, so a crash or a throw never lets it be used twice
    uint64_t lib = 0;
    if (const std::wstring problem = journal_write([&](LibraryJournal& j) { lib = j.reserve_id(); }); !problem.empty()) return set_status(problem);
    std::wstring problem;
    if (add) problem = add_to_catalog(targets).problem;   // a photo not in the catalog's list is imported first; that import stays on undo
    std::vector<std::filesystem::path> paths;
    for (const PhotoRef& t : targets) paths.push_back(member_path(t));   // plan 16: a copy is a member of its own
    std::vector<std::filesystem::path> changed_paths;
    if (!collection_change([&] { changed_paths = add ? collections_.add(id, paths) : collections_.take(id, paths); })) return;   // no step for a failed write
    std::vector<PhotoRef> photos;
    if (!changed_paths.empty()) {
        std::set<std::wstring> moved;
        for (const std::filesystem::path& p : changed_paths) moved.insert(wide(p));
        for (const PhotoRef& t : targets)
            if (moved.contains(wide(normal_path(member_path(t))))) photos.push_back(t);
        const std::wstring why = journal_write([&](LibraryJournal& j) { j.add(lib, "collection", photos, collection_membership_x(id, add ? "add" : "take")); });
        if (!why.empty()) problem += (problem.empty() ? L"" : L"  ") + why;
    }
    std::wstring text = qtr(add ? Str::StatusCollectionAdded : Str::StatusCollectionRemoved)
                            .arg(QString::fromStdWString(name), photos_text(photos.size()), QString::number(targets.size() - photos.size()))
                            .toStdWString();
    if (!problem.empty()) text += L"  " + problem;
    set_status(text);
    show_history();
    if (!add && !photos.empty() && collection_id_ == id) refresh_collection_source();   // the photos that left the shown collection leave the list
}

// plan 25 task 4 (P25-R3..R5): the panel's targets (metadata_targets_: the ones the shown text was for) get a new value, ONE library step of kind "metadata" with the
// photos whose value really changed (the step's data: each photo's value before and after, the store's normalized ones). A store that cannot be written, or a
// write that fails, makes no step (the info line says why); a change that changes nothing makes none and says nothing.
void MainWindow::metadata_change(const std::string& x, const QString& label, const std::function<void(PhotoMetadata&)>& edit) {
    // final review M2: a refused change puts the shown values back (the box would look saved); the info line keeps the reason
    const auto refused = [this] {
        metadata_shown_.reset();
        show_metadata();
    };
    if (metadata_blocked()) return refused();
    const std::vector<PhotoRef> targets = metadata_targets_;
    if (targets.empty()) return refused();
    uint64_t lib = 0;
    if (const std::wstring problem = journal_write([&](LibraryJournal& j) { lib = j.reserve_id(); }); !problem.empty()) {
        set_status(problem);
        return refused();
    }
    std::vector<PhotoMetadata> before;
    std::vector<std::pair<std::filesystem::path, PhotoMetadata>> changes;
    for (const PhotoRef& t : targets) {
        before.push_back(metadata_.get(t.path));
        PhotoMetadata next = before.back();
        edit(next);
        changes.emplace_back(t.path, std::move(next));
    }
    try {
        metadata_.set(changes);
    } catch (const std::exception& e) {
        set_status(widen(e.what()));
        ++metadata_rev_;
        drop_search_facts(targets);   // the store may hold the change in memory all the same
        show_metadata();
        return;
    }
    ++metadata_rev_;
    drop_search_facts(targets);   // plan 26 (P26-R13): the text and keyword filters see the new values within a timer
    std::vector<PhotoRef> photos;
    std::vector<std::string> data;
    for (size_t i = 0; i < targets.size(); ++i) {
        const PhotoMetadata& after = metadata_.get(targets[i].path);   // normalized by the store (P25-R2)
        if (after == before[i]) continue;
        photos.push_back(targets[i]);
        data.push_back(metadata_step_data(before[i], after));
    }
    if (photos.empty()) return show_metadata();
    std::wstring problem = journal_write([&](LibraryJournal& j) { j.add(lib, "metadata", photos, x, data); });
    std::wstring text = (label.isEmpty() ? qtr(Str::StatusKeywordsChanged).arg(photos_text(photos.size())) : qtr(Str::StatusMetadataChanged).arg(label, photos_text(photos.size()))).toStdWString();
    if (!problem.empty()) text += L"  " + problem;
    set_status(text);
    show_history();   // through show_info: the panel shows the new values (Esc puts back the committed text)
}

// Undo or redo of a metadata step: each photo whose value is the step's after (before, redone) takes the other, the rest are skipped; the journal moves either way.
void MainWindow::walk_metadata_group_ui(const LibraryGroup& group, bool undo, bool move_journal) {
    std::string write_error;
    GroupResult r;
    if (const auto data = journal_->data_of(group.id); data && !group.photos.empty()) r = walk_metadata_group(metadata_, group.photos, *data, undo, &write_error);
    else r.skipped = group.count;
    ++metadata_rev_;
    if (group.photos.empty()) search_facts_.clear();   // no photo list: nothing says which facts are stale
    drop_search_facts(group.photos);   // plan 26 (P26-R13)
    std::wstring problem;
    if (move_journal) problem = journal_write([undo](LibraryJournal& j) { j.moved(undo ? -1 : 1); });
    if (!write_error.empty()) problem = widen(write_error) + (problem.empty() ? L"" : L"  " + problem);
    show_metadata();
    show_group_result(undo, r.changed, r.skipped, problem);
}

void MainWindow::add_to_collection(uint64_t id) { membership_change(id, true, paste_targets()); }

// plan 15b task 4: the dropped photos, those of the source by their path; a path that is none of them is not a photo of this window and is left out
void MainWindow::add_to_collection(uint64_t id, const std::vector<std::filesystem::path>& photos) {
    std::set<std::wstring> wanted;
    for (const std::filesystem::path& p : photos) wanted.insert(wide(normal_path(p)));
    std::vector<PhotoRef> targets;
    for (const PhotoRef& r : source_.photos)
        if (wanted.contains(wide(normal_path(member_path(r))))) targets.push_back(r);   // plan 16: a copy is a member of its own
    membership_change(id, true, targets);
}

std::vector<std::filesystem::path> drag_paths(size_t pressed, const Selection& picked, const std::vector<PhotoRef>& source) {
    std::vector<std::filesystem::path> v;
    if (pressed >= source.size()) return v;
    if (!picked.contains(pressed)) return {member_path(source[pressed])};   // plan 16: a copy's member_path (path|n), a master's path
    for (const size_t i : picked.indices())
        if (i < source.size()) v.push_back(member_path(source[i]));
    return v;
}

std::unique_ptr<QMimeData> MainWindow::drag_mime(size_t pressed) const {
    const std::vector<std::filesystem::path> paths = drag_paths(pressed, filmstrip_->selection(), source_.photos);
    if (paths.empty()) return nullptr;
    QStringList lines;
    for (const std::filesystem::path& p : paths) lines << QString::fromStdWString(wide(p));
    auto mime = std::make_unique<QMimeData>();
    mime->setData(kPhotosMime, lines.join(QLatin1Char('\n')).toUtf8());   // no setUrls: nothing outside this window takes it
    return mime;
}

void MainWindow::start_drag(size_t pressed, ThumbStrip* from) {
    if (!left_down()) return;   // case A: let go already (a late queued move); no drag
    std::unique_ptr<QMimeData> mime = drag_mime(pressed);
    if (!mime) return;
    drag_pressed_ = QString::fromStdWString(wide(member_path(source_.photos[pressed])));
    if (drag_seam) {   // self-tests: the drag is reached; no QDrag
        ++drags_started_;
        return drag_seam();
    }
    const size_t count = size_t(mime->data(kPhotosMime).count('\n')) + 1;
    auto* qdrag = new QDrag(from);   // Qt deletes it after exec
    const QPixmap pixmap = from->drag_pixmap(pressed, count);
    qdrag->setMimeData(mime.release());
    qdrag->setPixmap(pixmap);
    qdrag->setHotSpot(QPoint(pixmap.width(), pixmap.height()) / int(2 * pixmap.devicePixelRatio()));
    // Case B: the button came up before Qt's drag loop saw it down; the loop would wait for a click. Two ticks in a row with it up
    // (a real drop ends the loop at once) cancel the drag.
    ++drags_started_;
    int up = 0;
    QTimer watch;
    QObject::connect(&watch, &QTimer::timeout, &watch, [&] {
        up = left_down() ? 0 : up + 1;
        if (up >= 2) QDrag::cancel();
    });
    watch.start(100);
    qdrag->exec(Qt::CopyAction);
}

void MainWindow::remove_from_collection() {
    if (collection_id_ != 0) membership_change(collection_id_, false, paste_targets());   // a smart collection: membership_change refuses
}

// Undo or redo of a membership step: the photos out of / back in the collection; the journal moves either way (a collection gone, a write that failed: skipped).
void MainWindow::walk_collection_group(const LibraryGroup& group, bool undo, bool move_journal) {
    std::vector<std::filesystem::path> shown_before;
    if (collection_id_ != 0)
        if (const Collection* c = collections_.find(collection_id_)) shown_before = c->photos;
    std::string write_error;
    const GroupResult r = undo ? undo_collection_group(collections_, group, group.photos, &write_error)
                               : redo_collection_group(collections_, group, group.photos, &write_error);
    std::wstring problem;
    if (move_journal) problem = journal_write([undo](LibraryJournal& j) { j.moved(undo ? -1 : 1); });
    if (!write_error.empty()) problem = std::wstring(app::tr(Str::ErrorCollectionsWrite)) + widen(write_error) + (problem.empty() ? L"" : L"  " + problem);
    show_collections();
    show_group_result(undo, r.changed, r.skipped, problem);
    if (collection_id_ != 0)
        if (const Collection* c = collections_.find(collection_id_); c && c->photos != shown_before) refresh_collection_source();   // the shown list changed
}

// plan 26 (P26-R9): the smart list's step taken back or done again on the store; the shown smart collection follows (gone: the folder, else All Photos; its rules changed:
// its list is built again); the journal moves either way
void MainWindow::walk_smart_list_step(const LibraryGroup& group, bool undo, bool move_journal) {
    std::optional<SmartRules> shown_before;
    if (collection_id_ != 0)
        if (const Collection* c = collections_.find(collection_id_)) shown_before = c->smart;
    std::string write_error;
    const bool done = apply_smart_list_step(collections_, group.extra, undo, &write_error);
    std::wstring problem;
    if (move_journal) problem = journal_write([undo](LibraryJournal& j) { j.moved(undo ? -1 : 1); });
    std::wstring text = qtr(!done ? Str::StatusCollectionListSkipped : undo ? Str::StatusListStepUndone : Str::StatusListStepRedone)
                            .arg(QString::fromStdWString(std::wstring(app::tr(Str::StepSmartList))))
                            .toStdWString();
    if (!write_error.empty()) text += L"  " + std::wstring(app::tr(Str::ErrorCollectionsWrite)) + widen(write_error);
    if (!problem.empty()) text += L"  " + problem;
    show_collections();
    if (collection_id_ != 0) {
        const Collection* c = collections_.find(collection_id_);
        if (!c) leave_shown_collection();   // an undone New, a redone Delete; the journal moved already
        else if (c->smart != shown_before) refresh_collection_source();
    }
    set_status(text);
    show_history();
}

// Undo or redo of a list step: the store takes it back or does it again, or skips it when the list is not as the step expects; the journal moves either way.
void MainWindow::walk_collection_list_step(const LibraryGroup& group, bool undo, bool move_journal) {
    std::string write_error;
    const bool done = apply_collection_list_step(collections_, group.extra, undo, &write_error);
    std::wstring problem;
    if (move_journal) problem = journal_write([undo](LibraryJournal& j) { j.moved(undo ? -1 : 1); });
    const std::string op = collection_step_op(group.extra);
    const Str what = op == "new" ? Str::StepNewCollection : op == "rename" ? Str::StepRenameCollection : Str::StepDeleteCollection;
    std::wstring text = qtr(!done ? Str::StatusCollectionListSkipped : undo ? Str::StatusListStepUndone : Str::StatusListStepRedone)
                            .arg(QString::fromStdWString(std::wstring(app::tr(what))))
                            .toStdWString();
    if (!write_error.empty()) text += L"  " + std::wstring(app::tr(Str::ErrorCollectionsWrite)) + widen(write_error);
    if (!problem.empty()) text += L"  " + problem;
    show_collections();
    if (collection_id_ != 0 && !collections_.find(collection_id_)) leave_shown_collection();   // the shown collection is gone (an undone New, a redone Delete); the journal moved already
    set_status(text);
    show_history();
}

std::vector<PhotoRef> MainWindow::info_targets() const { return paste_targets(); }

// ---- plan 16 task 3: virtual copies (P16-R6, R7, R8)

// P16-R6: each target gets a new copy of its file (the file's next free number, one a copy of this op took already counts); the new records are made by
// apply_virtual_copy, ONE library step ("virtual_copy", x {"op":"create"}). Develop: the open photo alone, Library: info_targets(). The catalog's list takes the
// copies, a shown collection too (the group's x says which), the source shows them after their file's other photos, and the first copy opens (Grid: the new
// copies are picked, the first is current).
void MainWindow::create_virtual_copies() {
    if (reject_while_busy()) return;
    panel_->commit_edit();   // as set_meta: an open box's value and a held drag are steps before this one
    end_lost_press();
    if (panel_->dragging() || reject_without_catalog()) return;
    std::vector<PhotoRef> targets;
    if (develop_) {
        if (!photo_.empty()) targets.push_back(ref_);
    } else {
        targets = info_targets();
    }
    if (targets.empty()) return;
    uint64_t lib = 0;
    if (const std::wstring problem = journal_write([&](LibraryJournal& j) { lib = j.reserve_id(); }); !problem.empty()) return set_status(problem);
    // the numbers: a file's copies in the list, then the ones this op takes; a number with a record (an undone create, a removed copy) is never used again
    std::map<std::wstring, std::vector<PhotoRef>> taken;
    for (const PhotoRef& r : catalog_->photos())
        if (r.copy != 0) taken[wide(r.path)].push_back(r);
    const auto has_record = [this](const PhotoRef& p) {
        try {
            return edits_->load(p).has_value();
        } catch (const RecordError&) {
            return true;   // an unreadable record is there all the same
        }
    };
    auto sources = std::make_shared<std::map<std::wstring, PhotoRef>>();   // a new copy's member_path -> the photo it is made from
    LibraryRun run;
    for (const PhotoRef& t : targets) {
        PhotoRef copy = master_of(t);
        std::vector<PhotoRef>& mine = taken[wide(copy.path)];
        copy.copy = free_copy_number(copy, mine, has_record);
        mine.push_back(copy);
        run.targets.push_back(copy);
        (*sources)[wide(member_path(copy))] = t;
    }
    auto saved = std::make_shared<Saved>();
    // the list's sort and save happen with the op, on a copy adopted when it ends (as follow and relink do): a list of thousands stays off the UI thread
    const std::shared_ptr<Catalog> list = catalog_->list_copy();
    const auto list_error = std::make_shared<std::string>();
    const Catalog* const run_catalog = catalog_.get();
    // a source with no record starts from the defaults and its own grain seed (as paste); the worker reads nothing of the window
    run.make = [sources, lib, list, list_error](const std::vector<PhotoRef>& part) {
        std::vector<CopyPair> pairs;
        for (const PhotoRef& c : part) pairs.push_back({sources->at(wide(member_path(c))), c});
        return LibraryOp([pairs = std::move(pairs), lib, list, list_error](RecordAccess& acc) {
            GroupResult r = apply_virtual_copy(acc, pairs, lib, new_photo_settings, std::chrono::steady_clock::now());
            if (!r.photos.empty()) {
                try {
                    list->add_photos(r.photos);
                } catch (const std::exception& e) {   // the memory list has them all the same
                    *list_error = e.what();
                }
            }
            return r;
        });
    };
    run.ui = access_for_open_photo();
    run.other = worker_access(saved);
    const uint64_t shown_collection = collection_id_;
    run_library(Str::WorkCopying, std::move(run), saved, [this, lib, shown_collection, list, list_error, run_catalog](GroupResult r) {
        std::wstring problem;
        if (r.changed > 0) {
            if (catalog_.get() == run_catalog) {   // else closed: the disk holds the result
                catalog_->adopt_list(std::move(*list));
                if (batch_) sync_originals();   // plan 31
                if (!list_error->empty()) problem = std::wstring(app::tr(Str::ErrorCatalogSave)) + widen(list_error->c_str());
            }
            const uint64_t collection = collections_.find(shown_collection) ? shown_collection : 0;
            if (collection != 0) {   // Lightroom: a copy made in a collection joins it; not a step of its own (the group's x names it)
                std::vector<std::filesystem::path> paths;
                for (const PhotoRef& c : r.photos) paths.push_back(member_path(c));
                std::wstring why;
                try {
                    collections_.add(collection, paths);
                } catch (const std::exception& e) {
                    why = std::wstring(app::tr(Str::ErrorCollectionsWrite)) + widen(e.what());
                }
                show_collections();
                if (!why.empty()) {   // F2: the copies are in no shown photo then (Develop's Ctrl+Z would reach the master's own step), so the create is taken back: no group
                    std::vector<PhotoRef> undone;
                    if (const std::wstring more = catalog_copies(false, r.photos, undone); !more.empty()) why += L"  " + more;
                    show_collections();
                    set_status(why);   // kept: nothing below sets it
                    show_history();
                    return;
                }
            }
            if (const std::wstring why = journal_write([&](LibraryJournal& j) { j.add(lib, "virtual_copy", r.photos, copy_group_x("create", collection)); }); !why.empty())
                problem += (problem.empty() ? L"" : L"  ") + why;
            if (auto_exposure_) mark_edited_with_ae();   // item 76: a step made while on
            copies_changed(r.photos, {}, r.photos.front());
            if (!develop_ && mode_ == Mode::Grid) {   // the new copies picked, the first current (it is open already)
                std::unordered_set<std::wstring> made;   // F3: one pass with a set, not a scan of the copies for every cell
                for (const PhotoRef& c : r.photos) made.insert(wide(member_path(c)));
                std::vector<size_t> at;
                for (size_t i = 0; i < source_.photos.size(); ++i)
                    if (made.contains(wide(member_path(source_.photos[i])))) at.push_back(i);
                edit_selection([&](Selection& s) { s.restore(at, at.empty() ? std::nullopt : std::optional<size_t>(at.front())); });
            }
        }
        std::wstring text = qtr(Str::StatusCopyCreated).arg(copies_text(r.changed)).toStdWString();
        if (r.skipped) text += qtr(Str::StatusPasteSkipped).arg(qulonglong(r.skipped)).toStdWString();
        if (!problem.empty()) text += L"  " + problem;   // the counts stay: the error is told beside them
        set_status(text);
        show_history();
    });
}

// P16-R7: Library only; every target must be a copy. The box asks (show_box); the copies leave the catalog's list as ONE library step (x {"op":"remove"}); their
// records and collection memberships stay, so an undo brings them back as they were.
void MainWindow::remove_virtual_copies() {
    if (develop_ || (mode_ != Mode::Grid && mode_ != Mode::Compare) || reject_while_busy()) return;   // Develop and Loupe: off (their Ctrl+Z would reach the master's edits)
    panel_->commit_edit();
    end_lost_press();
    if (panel_->dragging() || reject_without_catalog()) return;
    const std::vector<PhotoRef> targets = info_targets();
    if (targets.empty()) return;
    if (std::ranges::any_of(targets, [](const PhotoRef& p) { return p.copy == 0; })) return set_status(Str::StatusCopyOnly);
    QMessageBox box(QMessageBox::Warning, qtr(Str::ActRemoveVirtualCopy), qtr(Str::CopyRemoveQuestion).arg(copies_text(targets.size())), QMessageBox::NoButton,
                    isVisible() ? this : nullptr);
    QAbstractButton* go = box.addButton(qtr(Str::CopyRemoveButton), QMessageBox::DestructiveRole);
    QPushButton* cancel = box.addButton(qtr(Str::Cancel), QMessageBox::RejectRole);
    box.setDefaultButton(cancel);
    box.setEscapeButton(cancel);
    if (show_box) show_box(box);
    if (box.clickedButton() != go) return;   // Cancel, Esc, or no answer
    drop_listed(targets, [](size_t gone) { return qtr(Str::StatusCopyRemoved).arg(copies_text(gone)); });
}

// The shared end of both removals: `v` out of the catalog's list as ONE "remove" group, the source follows, the info line says `text(how many left the list)`
void MainWindow::drop_listed(const std::vector<PhotoRef>& v, const std::function<QString(size_t)>& text) {
    uint64_t lib = 0;
    if (const std::wstring problem = journal_write([&](LibraryJournal& j) { lib = j.reserve_id(); }); !problem.empty()) return set_status(problem);
    std::vector<PhotoRef> gone;   // the ones the list had
    std::wstring problem = catalog_copies(false, v, gone);
    if (!gone.empty()) {
        if (const std::wstring why = journal_write([&](LibraryJournal& j) { j.add(lib, "virtual_copy", gone, copy_group_x("remove")); }); !why.empty())
            problem += (problem.empty() ? L"" : L"  ") + why;
        copies_changed({}, gone);
    }
    std::wstring line = text(gone.size()).toStdWString();
    if (!problem.empty()) line += L"  " + problem;
    set_status(line);
    show_history();
}

// Owner 2026-12-14: the picked photos (masters and copies) leave the catalog's list as ONE library step, the "remove" group of the virtual copies (x {"op":"remove"}),
// which Ctrl+Z / Ctrl+Y in the Library walk. A master takes every copy of its file. Photo files, records, previews and collection memberships are not touched, so
// an undo (or an import) brings a photo back with its edits. The box asks first unless its "Don't show again" was ticked with OK; Cancel, Esc: nothing at all.
// Library: Delete and the menus; Develop: the filmstrip's menu (show_copy_actions).
void MainWindow::remove_from_catalog() {
    if (reject_while_busy()) return;
    panel_->commit_edit();
    end_lost_press();
    if (panel_->dragging() || reject_without_catalog()) return;
    remove_from_catalog(info_targets());
}

void MainWindow::set_confirm_remove(bool on) {
    confirm_remove_ = on;
    action(Act::ConfirmRemove)->setChecked(on);
}

// plan 26 (P26-R12): the shared end, for the picked photos and for Ctrl+Backspace's rejected ones (remove_rejected makes the same checks first)
void MainWindow::remove_from_catalog(std::vector<PhotoRef> targets) {
    if (targets.empty()) return;
    std::unordered_set<std::wstring> files, seen;   // the masters' files; the identities taken
    for (const PhotoRef& t : targets)
        if (t.copy == 0) files.insert(wide(t.path));
    std::vector<PhotoRef> all;   // the targets, then the other copies of a master's file
    for (const PhotoRef& t : targets)
        if (seen.insert(wide(member_path(t))).second) all.push_back(t);
    for (const PhotoRef& r : catalog_->photos())
        if (r.copy != 0 && files.contains(wide(r.path)) && seen.insert(wide(member_path(r))).second) all.push_back(r);
    if (confirm_remove_) {
        QString question = qtr(Str::RemoveCatalogQuestion).arg(photos_text(all.size()));   // every photo that leaves: the masters and their copies
        if (all.size() > targets.size()) question += QLatin1Char(' ') + qtr(Str::RemoveCatalogCopies);
        QMessageBox box(QMessageBox::Warning, qtr(Str::RemoveCatalogTitle), question, QMessageBox::NoButton, isVisible() ? this : nullptr);
        box.setTextFormat(Qt::PlainText);
        QCheckBox* again = new QCheckBox(qtr(Str::RemoveCatalogDontShow));
        box.setCheckBox(again);   // the box owns it
        QPushButton* ok = box.addButton(qtr(Str::Ok), QMessageBox::AcceptRole);
        QPushButton* cancel = box.addButton(qtr(Str::Cancel), QMessageBox::RejectRole);
        box.setDefaultButton(ok);
        box.setEscapeButton(cancel);
        if (show_box) show_box(box);
        if (box.clickedButton() != ok) return;   // Cancel, Esc, or no answer: nothing is saved either
        if (again->isChecked()) {
            set_confirm_remove(false);
            save_config();
        }
    }
    const bool loupe = mode_ == Mode::Loupe;   // there Ctrl+Z is the photo's own: the line says where the undo is
    drop_listed(all, [&](size_t) {
        QString t = qtr(Str::StatusRemovedFromCatalog).arg(photos_text(all.size()));
        if (loupe) t += qtr(Str::StatusUndoInGrid);
        return t;
    });
}

// plan 26 (P26-R12, Review Focus 5): the rejected photos of the whole shown source (the user's filter is not looked at), or nothing when the index is partial
void MainWindow::remove_rejected() {
    if (develop_ || reject_while_busy()) return;
    panel_->commit_edit();
    end_lost_press();
    if (panel_->dragging() || reject_without_catalog()) return;
    PhotoFilter rejected;
    rejected.flags = {Flag::Reject};
    const FilterResult r = filter_indices(all_photos_, rejected, [this](const PhotoRef& p) { return photo_state(p, /*with_index=*/false); }, std::nullopt,
                                          base_ ? &*base_ : nullptr, today_days());   // a smart source's rules are looked at, the user's filter is not
    if (r.reading())   // not all read: a part of them would go
        return set_status(qtr(Str::StatusRemoveRejectedReading).arg(QString::fromStdWString(count_text(r.known)), QString::fromStdWString(count_text(r.total))).toStdWString());
    if (r.indices.empty()) return set_status(Str::StatusNoRejected);
    std::vector<PhotoRef> targets;
    for (const size_t i : r.indices) targets.push_back(all_photos_[i]);
    remove_from_catalog(std::move(targets));
}

// `v` into (add) or out of the catalog's list: only those that are not (are) there; `moved` gets them; the text of a failed list write, else empty
std::wstring MainWindow::catalog_copies(bool add, const std::vector<PhotoRef>& v, std::vector<PhotoRef>& moved) {
    moved.clear();
    if (!catalog_) return {};
    std::unordered_set<std::wstring> listed;
    for (const PhotoRef& r : catalog_->photos()) listed.insert(wide(member_path(r)));
    for (const PhotoRef& p : v)
        if (listed.contains(wide(member_path(p))) != add) moved.push_back(p);
    if (moved.empty()) return {};
    try {
        if (add) catalog_->add_photos(moved);
        else catalog_->remove_listed(moved);   // owner 2026-12-14: a master too (Remove from Catalog)
        if (batch_) sync_originals();   // plan 31
    } catch (const std::exception& e) {   // the memory list has the change all the same
        if (batch_) sync_originals();
        return std::wstring(app::tr(Str::ErrorCatalogSave)) + widen(e.what());
    }
    return {};
}

void MainWindow::copies_changed(const std::vector<PhotoRef>& added, const std::vector<PhotoRef>& removed, std::optional<PhotoRef> open) {
    std::unordered_set<std::wstring> gone;   // F3: identities (path, copy) as member_path's text; sets and a map, not scans, as a source holds thousands
    for (const PhotoRef& r : removed) gone.insert(wide(member_path(r)));
    const auto is_removed = [&](const PhotoRef& p) { return gone.contains(wide(member_path(p))); };
    const bool open_gone = !photo_.empty() && is_removed(ref_);
    const PhotoRef was = ref_;
    const size_t was_at = current_;
    if (collection_id_ != 0 && catalog_) {
        source_base_ = collections_.photos_of(collection_id_, catalog_->photos());   // the members, in the catalog's order
    } else if (catalog_ && filter_key_ == kImportSourceKey) {   // plan 27 (P27-R11): Previous Import is its own list, not the catalog's: an undone Remove of another photo must not join it
        source_base_ = previous_import_photos();
    } else if (catalog_ && filter_key_ == kMissingSourceKey) {   // plan 28 (C8): the missing photos are the catalog's own list's: a removed one leaves, an undone Remove brings it back
        source_base_ = missing_photos();
    } else {
        std::erase_if(source_base_, is_removed);
        // owner 2026-12-14: a master brought back (an undone Remove from Catalog) has no place in the source: it goes where the catalog's order puts it (the
        // catalog's list or a folder of it, not a source of another folder); its copies follow below, by number
        if (catalog_ && std::ranges::any_of(added, [](const PhotoRef& p) { return p.copy == 0; })) {
            std::unordered_set<std::wstring> files;
            for (const PhotoRef& s : source_base_) files.insert(wide(s.path));
            std::unordered_map<std::wstring, size_t> rank;   // identity -> its place in the catalog's list
            for (size_t i = 0; i < catalog_->photos().size(); ++i) rank.emplace(wide(member_path(catalog_->photos()[i])), i);
            for (const PhotoRef& m : added) {
                const auto at = rank.find(wide(member_path(m)));
                if (m.copy != 0 || at == rank.end() || !files.insert(wide(m.path)).second) continue;   // not in the catalog, or the file is there
                if (!listed_ && !source_base_.empty() && !same_folder(m.path.parent_path(), source_base_.front().path.parent_path())) continue;
                size_t place = 0;
                while (place < source_base_.size()) {
                    const auto r = rank.find(wide(member_path(source_base_[place])));
                    if (r != rank.end() && r->second > at->second) break;
                    ++place;
                }
                source_base_.insert(source_base_.begin() + ptrdiff_t(place), m);
            }
        }
        // after the file's other photos, the copies by number; a source without the file's master has none of its copies
        std::unordered_set<std::wstring> have;
        std::unordered_map<std::wstring, size_t> last;   // a file -> its last place in the source
        for (size_t i = 0; i < source_base_.size(); ++i) {
            have.insert(wide(member_path(source_base_[i])));
            last[wide(source_base_[i].path)] = i;
        }
        std::unordered_map<std::wstring, std::vector<PhotoRef>> pending;   // a file -> its new copies, the highest number first
        for (const PhotoRef& c : added)
            if (last.contains(wide(c.path)) && have.insert(wide(member_path(c))).second) pending[wide(c.path)].push_back(c);
        for (auto& [file, v] : pending) std::ranges::sort(v, [](const PhotoRef& a, const PhotoRef& b) { return a.copy > b.copy; });
        if (!pending.empty()) {
            std::vector<PhotoRef> out;
            out.reserve(source_base_.size() + added.size());
            for (size_t i = 0; i < source_base_.size(); ++i) {
                const auto it = pending.find(wide(source_base_[i].path));
                if (it != pending.end())
                    while (!it->second.empty() && it->second.back().copy < source_base_[i].copy) {   // before the file's next higher copy
                        out.push_back(it->second.back());
                        it->second.pop_back();
                    }
                out.push_back(source_base_[i]);
                if (it != pending.end() && last[wide(source_base_[i].path)] == i)   // the file's last: the rest after it
                    while (!it->second.empty()) {
                        out.push_back(it->second.back());
                        it->second.pop_back();
                    }
            }
            source_base_ = std::move(out);
        }
    }
    apply_sort();   // all_photos_, the filtered list; the open photo kept while it is in the source
    if (edited_marks_) edited_marks_->want_all(all_photos_);   // the info of the photos that came back
    const auto index_of = [&](const PhotoRef& p) -> std::optional<size_t> {
        for (size_t i = 0; i < source_.photos.size(); ++i)
            if (same_photo_id(source_.photos[i], p)) return i;
        return std::nullopt;
    };
    std::optional<size_t> go;
    if (open) {
        go = index_of(*open);
    } else if (open_gone) {   // its master, else the photo now at its place
        go = index_of(master_of(was));
        if (!go && !source_.photos.empty()) go = std::min(was_at, source_.photos.size() - 1);
    } else if (photo_.empty() && !added.empty() && !source_.photos.empty()) {   // owner 2026-12-14: photos back into a window that shows none (an undone Remove from Catalog of all of them): the first opens, as a click on it needs
        go = 0;
    }
    if (go) show_index(*go, /*force=*/true);   // from a worker's done too
    else if (open_gone) show_no_photo();       // nothing is left to show: the removed copy is not open any more
    show_collections();                        // F1: "All Photos · N" and the collections' counts follow the list
}

// Remove's enabling: Library only, and a target is a copy (Delete does nothing while it is off)
void MainWindow::show_copy_actions() {
    QAction* remove = actions_[size_t(Act::RemoveVirtualCopy)];
    if (!remove) return;   // before make_menus
    bool copies = false;
    if (catalog_ && !develop_ && (mode_ == Mode::Grid || mode_ == Mode::Compare)) {   // T3-R2: where Ctrl+Z walks the library journal
        const std::vector<PhotoRef> targets = info_targets();
        copies = !targets.empty() && std::ranges::all_of(targets, [](const PhotoRef& t) { return t.copy != 0; });   // P16-R7: every target is a copy
    }
    remove->setEnabled(copies);
    // owner 2026-12-14: Remove from Catalog: Delete in the Library modes only (Develop's Delete is the Guided tool's); in Develop the filmstrip's menu enables it (cell_menu)
    if (QAction* gone = actions_[size_t(Act::RemoveFromCatalog)]) {
        const bool library = !develop_;
        gone->setShortcuts(library ? delete_keys() : QList<QKeySequence>{});
        gone->setEnabled(library && catalog_ && !info_targets().empty());
    }
    if (QAction* keywords = actions_[size_t(Act::Keywords)]) keywords->setEnabled(!develop_);   // plan 25 (P25-R9): the Library modes' key
    if (QAction* rejected = actions_[size_t(Act::RemoveRejected)]) {   // plan 26 (P26-R12): Ctrl+Backspace in the Library modes only; it may find nothing (the info line says so)
        const bool library = !develop_;
        rejected->setShortcuts(library ? QList<QKeySequence>{QKeySequence(Qt::CTRL | Qt::Key_Backspace)} : QList<QKeySequence>{});
        rejected->setEnabled(library && catalog_);
    }
}

// A "remove" group undone (the copies back in the list) or redone (out again): the list only, the records are not touched. Skipped: those already as the step leaves them
void MainWindow::walk_copy_remove(const LibraryGroup& group, bool undo, bool move_journal) {
    std::vector<PhotoRef> moved;
    std::wstring problem;
    if (copy_group_op(group.extra) == "remove" && !group.photos.empty()) {
        problem = catalog_copies(undo, group.photos, moved);
        if (!moved.empty()) {
            if (undo) copies_changed(moved, {});
            else copies_changed({}, moved);
        }
    }
    const size_t skipped = (group.photos.empty() ? group.count : group.photos.size()) - moved.size();
    if (move_journal)
        if (const std::wstring why = journal_write([undo](LibraryJournal& j) { j.moved(undo ? -1 : 1); }); !why.empty()) problem += (problem.empty() ? L"" : L"  ") + why;
    show_group_result(undo, moved.size(), skipped, problem);
}

// A "create" group's records walked (r: the copies whose position moved; open_done: the open copy's own step went already): undone, they leave the list, redone they
// come back. The text of a failed list write, else empty
std::wstring MainWindow::copies_walked(bool undo, bool open_done, const GroupResult& r) {
    std::vector<PhotoRef> moved = r.photos;
    if (open_done) moved.push_back(ref_);
    std::vector<PhotoRef> listed;
    const std::wstring problem = catalog_copies(!undo, moved, listed);
    if (!listed.empty()) {
        if (undo) copies_changed({}, listed);
        else copies_changed(listed, {});
    }
    return problem;
}

// P14b-R10: a rating, flag or label on the picked photos (else the open one) is ONE library step, also for one photo (plan 14 F-I2):
// the Grid's Ctrl+Z takes it back. No film change: the film key does not hold the info.
void MainWindow::set_meta(const MetaChange& change) {
    if (reject_while_busy()) return;
    panel_->commit_edit();   // as paste_settings: an open box's value and a held drag are steps before this one
    end_lost_press();
    if (panel_->dragging() || control_of(change).empty() || reject_without_catalog()) return;   // plan 14c: no catalog, no library step
    std::vector<PhotoRef> targets = info_targets();
    if (targets.empty()) return;
    // plan 14c (14b final review M1): the group's number is taken and written first
    uint64_t lib = 0;
    if (const std::wstring problem = journal_write([&](LibraryJournal& j) { lib = j.reserve_id(); }); !problem.empty()) return set_status(problem);
    const auto finish = [this, change, lib](GroupResult r) {
        // a label pressed that a photo has is taken off by apply(): the line says "Cleared" when what apply() left on every photo
        // it changed is no label (the marks were told of the saved records before this runs)
        const bool cleared = change.label && *change.label != Label::None && edited_marks_ && !r.photos.empty() &&
                             std::ranges::all_of(r.photos, [&](const PhotoRef& p) {
                                 const std::optional<PhotoMeta> m = edited_marks_->meta(photo_key(p));
                                 return m && m->label == Label::None;
                             });
        std::wstring problem;
        if (r.changed > 0) problem = journal_write([&](LibraryJournal& j) { j.add(lib, "meta", r.photos); });
        std::wstring text = meta_status_text(change, cleared, r.changed, r.unchanged, r.skipped);
        if (!problem.empty()) text += L"  " + problem;   // the counts stay: the journal's error is told beside them
        set_status(text);
        show_history();
    };
    auto saved = std::make_shared<Saved>();
    saved->film = false;   // no film change: the film key does not hold the info (P14b-R10)
    LibraryRun run;
    run.targets = std::move(targets);
    if (edits_) run.open = ref_;
    // a photo with no record starts from the defaults and its own grain seed (P14-R3); the worker reads nothing of the window
    run.make = [change, lib](const std::vector<PhotoRef>& part) {
        return LibraryOp([change, lib, part](RecordAccess& acc) {
            return apply_meta(
                acc, part, change, lib,
                new_photo_settings,
                std::chrono::steady_clock::now());
        });
    };
    run.ui = access_for_open_photo(false);
    run.other = worker_access(saved);
    run_library(Str::WorkRating, std::move(run), saved, finish);
}

void MainWindow::edit_selection(const std::function<void(Selection&)>& f) {
    Selection s = filmstrip_->selection();   // the grid's is the same
    f(s);
    filmstrip_->selection() = s;
    grid_->selection() = s;
    filmstrip_->update();
    grid_->update();
    show_strip_head();
}

void MainWindow::select_all() {
    const size_t n = source_.photos.size();
    edit_selection([n](Selection& s) { s.select_all(n); });
}

void MainWindow::select_none() {
    edit_selection([](Selection& s) { s.clear(); });
}

// P8-R7: undo's path. The settings the pressed row stood for are taken first: an open box's value or a lost let-go
// committed below drops the rows after the current one (or folds the oldest into the start), and then the row at that
// position is another one.
void MainWindow::jump(size_t position) {
    if (position > history_.steps() || reject_while_busy()) return;
    const auto at = [this](size_t p) { return p == 0 ? history_.start() : history_.step(p - 1).settings; };
    const bool was_current = position == history_.position();   // a press there only commits (fix round 1)
    const RenderSettings aimed = at(position), start = history_.start();
    panel_->commit_edit();
    // A press reaches the History list only after the slider's implicit grab is gone, so a slider still held here lost
    // its let-go; it ends as that let-go would. Not end_lost_press(): mouseButtons() holds this very press (Qt sets it
    // before it delivers the press), so the left button always reads down here (final fix wave F1).
    if (panel_->dragging()) panel_->end_drag();
    // At 1,000 steps that commit folded the oldest step into the start: every row is one position lower now (fix
    // round 2); the check below still requires the settings the row stood for.
    if (position > 0 && history_.start() != start) --position;
    if (was_current || photo_.empty() || position == history_.position() || position > history_.steps() ||
        at(position) != aimed)
        return;
    developing_ = position > 0 ? history_.step(position - 1).control : std::string();   // P8-R22: the row's step
    show_step(history_.jump(position));
    save_record();
}

// M4: a slider still held although the left button is up (a popup or another window took the let-go) ends as that
// let-go would, so it cannot keep Undo / Redo from working.
void MainWindow::end_lost_press() {
    if (mask_drag_) mask_release(mask_drag_->last);   // plan 24 task 10: a held gradient handle ends as its let-go too
    if (guide_drag_) guide_release(guide_drag_->last);   // plan 21 task 5: a held guide gesture ends as its let-go too
    if (crop_drag_) crop_release(crop_drag_->last);   // plan 15c fix round 1 (I2): a held crop drag ends as its let-go (one step, or none when nothing changed) before Undo, Redo, a turn, Reset ...
    if (panel_->dragging() && !(QGuiApplication::mouseButtons() & Qt::LeftButton)) panel_->end_drag();
}

void MainWindow::show_step(const RenderSettings& entry) {
    const RenderSettings s = live(entry);   // item 76: an undone, redone or restored entry shows the switch's auto exposure
    panel_->set_settings(s);
    post_settings(s, false);
    update_scene_backdrop();
    show_history();
}

// P8-R7: every label is made again at each change. ponytail: O(steps) per change, ~1,001 short strings at most; keep
// the labels with the steps if that ever shows up in a nudge's time.
void MainWindow::show_history() {
    show_copy_actions();   // plan 16: the mode and the open photo
    const bool open = !photo_.empty();
    const bool grid = !develop_ && (mode_ == Mode::Grid || mode_ == Mode::Compare);   // P14-R4: there Ctrl+Z walks the library steps, not the photo's own
    schedule_compare();   // plan 15b: a record, a rating or the open photo changed
    show_wipe();
    info_->set_meta(open ? std::optional<PhotoMeta>(history_.meta()) : std::nullopt);   // P14b-R10: its stars and label
    show_info();   // plan 14c task 7: the same info, in the Library card
    action(Act::Undo)->setEnabled(grid ? journal_->to_undo() != nullptr : open && history_.can_undo());
    action(Act::Redo)->setEnabled(grid ? journal_->to_redo() != nullptr : open && history_.can_redo());
    panel_->set_photo_auto(!open || history_.current().auto_exposure);   // P25c-R6: the Exposure ↺ of a photo set by hand
    if (!open) return history_list_->set_rows({}, 0);
    std::vector<std::wstring> rows{std::wstring(app::tr(history_.folded() ? Str::HistoryEarlier : Str::HistoryStart))};
    const Vec2 xy = panel_->photo().value_or(kDaylightXy);   // as the panel's: the relative WB steps (picture files) read it; on_photo shows the history again when it arrives
    for (size_t i = 0; i < history_.steps(); ++i)
        rows.push_back(step_label(history_.step(i).control, history_.step(i).settings, xy, panel_->profiles()));
    history_list_->set_rows(std::move(rows), history_.position());
    scroll_to_current();
}

void MainWindow::scroll_to_current() {
    if (history_list_->rows() == 0) return;
    const QPointF c = history_list_->row_centre(history_list_->current());
    history_scroll_->ensureVisible(int(c.x()), int(c.y()), 0, kRowHeight);
}

void MainWindow::sync_originals() {
    std::vector<std::filesystem::path> v;
    if (catalog_) {
        v.reserve(catalog_->photos().size() + source_.photos.size() + 1);
        for (const PhotoRef& p : catalog_->photos()) v.push_back(p.path);
    }
    for (const PhotoRef& p : source_.photos) v.push_back(p.path);
    for (const PhotoRef& p : coming_) v.push_back(p.path);
    if (!photo_.empty()) v.push_back(normal_path(photo_));
    originals_->set(v);
    if (batch_)   // plan 31: the run's own list only grows, so a photo stays refused after its catalog is closed
        for (const std::filesystem::path& p : v)
            if (batch_->known.insert(wide(p)).second) batch_->start->add(p);
}

bool MainWindow::is_original(const std::filesystem::path& p) {
    sync_originals();
    return originals_->contains(p);
}

void MainWindow::export_to(const std::filesystem::path& path, bool tiff, int quality, const RenderSettings& s,
                           bool replace, ExportSpace space, const ExportResize& resize, const ExportWatermark& wm) {
    ExportSettings es = export_settings_;   // the metadata options and Keep grain size as they are
    es.format = tiff ? ImageFormat::Tiff : ImageFormat::Jpeg;
    es.bits = tiff ? 16 : 8;
    es.quality = quality;
    es.space = space;
    es.resize = resize;
    export_file(path, es, replace ? Collision::Overwrite : Collision::Skip, s, wm);
}

void MainWindow::export_file(const std::filesystem::path& path, const ExportSettings& es, Collision decided, const RenderSettings& s,
                             const ExportWatermark& wm) {
    if (export_ != Export::None || batch_) return set_status(Str::ErrorExportBusy);
    open_after_export_ = false;   // export_chosen sets it again after a queued one
    export_blocks_ = false;       // and this
    if (photo_.empty() || !render_) return set_status(Str::ErrorExportNoPhoto);
    if (render_->finished()) return set_status(Str::ErrorExportNotLoaded);   // no GPU thread (it had no usable GPU): no export_done would ever come
    if (!full_path(path.parent_path())) return set_status(Str::ErrorExportFolder);   // a relative path would land in the working directory
    const Collision collision = decided == Collision::Ask ? Collision::Skip : decided;   // the window answers Ask before it gets here; Skip writes over nothing
    if (collision == Collision::Overwrite && is_original(path)) return set_status(Str::ErrorExportIsPhoto);   // T6-R1: never over a photo of the library (NewName and Skip cannot); asked again on the writer thread
    const ExportResize& resize = es.resize;
    {   // plan 16b (R20): a Resize to Fit that asks for more than the export makes is refused here, before anything renders
        const PxSize work = geometry_size(img_w_, img_h_, s.geometry);
        if (img_w_ > 0 && !export_size_allowed(work.w, work.h, export_size(work.w, work.h, resize))) return set_status(Str::ErrorExportTooLarge);
    }
    std::shared_ptr<const WatermarkPng> png;
    if (wm.on && !wm.image.empty() && wm.opacity > 0) {   // plan 16b (R19): read here so that an unreadable PNG starts no export; the layer is made in the writer, for the size it really has
        std::optional<WatermarkPng> p = load_watermark_png(wm.image);
        if (!p) return set_status(Str::ErrorWatermarkImage);
        png = std::make_shared<const WatermarkPng>(std::move(*p));
    }
    Job j;
    j.kind = JobKind::Export;
    j.generation = generation_;
    j.settings = s;
    const MarksInputs marks = marks_inputs(s);
    j.stamp_text = marks.stamp_text;
    j.export_path = path;
    j.format = es.format;
    j.bits = file_bits(es);
    j.jpeg_quality = es.quality;
    j.collision = collision;
    j.export_meta = es;
    j.metadata = metadata_.get(photo_);
    j.is_original = [o = originals_](const std::filesystem::path& p) { return o->contains(p); };   // asked again on the writer thread
    j.export_space = file_space(es);
    j.resize = resize;
    j.keep_grain = es.keep_grain;
    j.watermark = wm;
    j.watermark_png = std::move(png);
    j.event = std::chrono::steady_clock::now();
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);   // only a job that is posted makes its folder
    if (ec) return set_status(std::wstring(app::tr(Str::ErrorExport)) + widen(ec.message()));
    export_ = Export::Queued;
    sync_film_gate();
    set_status(Str::StatusExporting);
    render_->post(std::move(j));
}

// plan 34 task 2: the Navigator's picture, never a preset's preview. Plan 35: inside the film border the Fit view has, so that the
// watermark preview lands on the finished picture
QImage MainWindow::export_picture() const {
    const QImage pic = preset_nav_.isNull() ? navigator_->image() : preset_nav_;
    const display::FitInset in = fit_inset();
    if (pic.isNull() || (in.mx == 0 && in.my == 0)) return pic;
    const BorderKey& k = border_ring_->key;   // the shares are its
    const display::CanvasRect photo = display::image_rect(display::fit_view(k.img_w, k.img_h, k.canvas_w, k.canvas_h, in), k.img_w, k.img_h,
                                                          k.canvas_w, k.canvas_h);
    if (photo.w <= 0 || photo.h <= 0) return pic;
    const int mx = int(std::lround(in.mx * pic.width())), my = int(std::lround(in.my * pic.height()));
    QImage out(pic.width() + 2 * mx, pic.height() + 2 * my, QImage::Format_ARGB32_Premultiplied);
    out.fill(Qt::black);
    QPainter p(&out);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    p.drawImage(mx, my, pic);
    const double sx = double(pic.width()) / photo.w, sy = double(pic.height()) / photo.h;
    for (const BorderRing::Piece& r : border_ring_->pieces)
        if (r.w > 0 && r.h > 0)
            p.drawImage(QRectF(mx + (r.x - photo.x) * sx, my + (r.y - photo.y) * sy, r.w * sx, r.h * sy),
                        QImage(reinterpret_cast<const uchar*>(r.bgra.data()), r.w, r.h, r.w * 4, QImage::Format_ARGB32_Premultiplied));
    return out;
}

void MainWindow::choose_export() {
    panel_->commit_edit();   // a value typed in an open box belongs to the settings taken below
    if (export_ != Export::None || batch_) return set_status(Str::ErrorExportBusy);
    // plan 31: the picked photos; one that is the open one (or none picked) takes the single export's way
    const std::vector<PhotoRef> targets = paste_targets();
    const auto is_open = [this](const PhotoRef& p) { return !photo_.empty() && p.path == ref_.path && p.copy == ref_.copy; };
    const bool many = !targets.empty() && !(targets.size() == 1 && is_open(targets[0]));
    if (!render_ || (!many && photo_.empty())) return set_status(Str::ErrorExportNoPhoto);
    RenderSettings s = settings_;   // Ctrl+E's
    ExportDialogInput in;
    in.settings = export_settings_;
    in.watermark = export_watermark_;
    in.presets = &export_presets_;
    if (!many || is_open(targets[0])) {
        in.photo = photo_;
        in.tokens = name_tokens(photo_, s, exif_, ref_.copy);
        if (img_w_ > 0) {   // 0 x 0: not known yet (final review F8)
            const PxSize size = geometry_size(img_w_, img_h_, s.geometry);
            in.photo_w = size.w, in.photo_h = size.h;
        }
        in.picture = export_picture();
        const display::FitInset border = fit_inset();   // plan 35: known once the Fit view has drawn it
        if (s.marks.border.style != "none") in.border_x = border.mx > 0 ? border.mx : -1, in.border_y = border.my > 0 ? border.my : -1;
    } else {   // the first picked one, not open: its record and its header, for the example line; no picture
        const PhotoRef& first = targets[0];
        std::optional<PhotoRecord> record;
        try {
            if (edits_) record = edits_->load(first);
        } catch (const RecordError&) {}   // the run says why, in its summary
        bool meter = false;
        s = batch_settings(record, first, auto_exposure_, meter);
        ExifSummary exif;
        try {
            const raw::RawHeader header = raw::read_header(first.path);
            exif = exif_summary(header.exif);
            const PxSize size = geometry_size(header.info.width, header.info.height, s.geometry);
            in.photo_w = size.w, in.photo_h = size.h;
        } catch (const std::exception&) {}   // 0 x 0: not known
        in.photo = first.path;
        in.tokens = name_tokens(first.path, s, exif, first.copy);
        if (s.marks.border.style != "none") in.border_x = in.border_y = -1;   // plan 35: its margins are not worked out here
    }
    in.border_style = s.marks.border.style;
    if (many) in.count = targets.size();
    const auto owned = [this](const std::filesystem::path& p) { return is_original(p); };
    const auto ask = [this](const std::filesystem::path& p) {
        if (ask_collision) return ask_collision(p);   // self-tests
        const std::unique_ptr<QMessageBox> box = collision_box(p, this);
        box->exec();
        return collision_answer(*box);
    };
    std::optional<ExportChoice> c = ask_export(this, std::move(in), owned, ask, drive_export_dialog);
    if (!c) return;   // cancelled
    if (many) {
        export_photos(targets, *c);
        return keep_export_choice(*c);
    }
    std::error_code ec;
    if (c->decided == Collision::Skip && std::filesystem::exists(c->path, ec)) {   // Skip ends here: no render, no job. Export was pressed, so the rows are kept (R13)
        set_status(Str::ErrorExportExists);
        return keep_export_choice(*c);
    }
    export_chosen(*c, s);
}

void MainWindow::choose_lut() {
    panel_->commit_edit();   // a value typed in an open box belongs to the settings taken below
    if (reject_while_busy()) return;
    if (!render_) return set_status(Str::ErrorExportNoPhoto);
    const RenderSettings s = live(settings_);   // item 76: the switch's auto exposure (the LUT bakes none either way)
    const QString pictures = QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
    std::vector<std::filesystem::path> folders;   // the folders photos are in: the open photo's and the catalog's
    if (!photo_.empty()) folders.push_back(photo_.parent_path());
    if (catalog_) {   // every folder that holds a photo of the catalog (not only its ten recent folders), once each
        std::vector<std::filesystem::path> paths;
        paths.reserve(catalog_->photos().size());
        for (const PhotoRef& r : catalog_->photos()) paths.push_back(r.path);
        const std::vector<std::filesystem::path> held = folders_of(paths);
        folders.insert(folders.end(), held.begin(), held.end());
    }
    const std::optional<LutChoice> c = ask_lut(this, s, default_lut_path(std::filesystem::path(pictures.toStdWString()), s),
                                               lut_last_, photo_, folders);
    if (!c) return;   // cancelled
    lut_to(*c, s);
}

void MainWindow::lut_to(const LutChoice& c, const RenderSettings& s) {
    if (!render_) return set_status(Str::ErrorExportNoPhoto);
    Job j;
    j.kind = JobKind::Lut;
    j.settings = s;
    j.lut = c;
    j.event = std::chrono::steady_clock::now();
    set_status(Str::StatusBakingLut);
    render_->post(std::move(j));
    lut_last_.spec.size = c.spec.size;   // the choice that is kept; the exposure is the photo's each time
    lut_last_.spec.input_space = c.spec.input_space;
    lut_last_.spec.output_space = c.spec.output_space;
    save_config();
}

void MainWindow::export_chosen(const ExportChoice& c, const RenderSettings& s) {
    if (export_ != Export::None || batch_) return set_status(Str::ErrorExportBusy);   // refused: the earlier export's folder request and the saved choices stay
    export_file(c.path, c.settings, c.decided, s, c.watermark);
    open_after_export_ = c.settings.open_after && export_ == Export::Queued;   // only an export that was really queued; export_done shows it
    export_blocks_ = !c.settings.background && export_ == Export::Queued;      // plan 31 task 7: eventFilter, until that file is written
    // P8-R34: saved after export_file's "Exporting...", so a save error shows on the info line until the export's own "Saved" or error replaces it (fix round 1,
    // M4). The requested colour space is in c.settings (never the JPEG's sRGB stand-in); M2: an automatic off after a hand path is not remembered.
    keep_export_choice(c);
}

void MainWindow::keep_export_choice(const ExportChoice& c) {
    export_settings_ = c.settings;
    export_settings_.default_path = c.default_path_kept.value_or(c.settings.default_path);
    export_watermark_ = c.watermark;
    if (c.saved_on) export_watermark_.on = *c.saved_on;
    save_config();
}

// ---- plan 31 task 4: many photos ------------------------------------------------------------------------------------

void MainWindow::export_photos(const std::vector<PhotoRef>& photos, const ExportChoice& c) {
    if (export_ != Export::None || batch_) return set_status(Str::ErrorExportBusy);
    if (photos.empty() || !render_) return set_status(Str::ErrorExportNoPhoto);
    if (reject_while_busy(false)) return;
    panel_->commit_edit();   // typed values and a held drag are steps before the settings are taken
    panel_->end_drag();
    meta_panel_->commit();
    auto job = std::make_unique<BatchJob>();
    job->serial = ++batch_serial_;
    job->es = c.settings;
    if (!c.later_folder.empty()) job->es.default_path = false, job->es.folder = c.later_folder;
    job->watermark = c.watermark;
    if (const ExportWatermark& wm = c.watermark; wm.on && !wm.image.empty() && wm.opacity > 0) {
        std::optional<WatermarkPng> png = load_watermark_png(wm.image);
        if (!png) return set_status(Str::ErrorWatermarkImage);
        job->png = std::make_shared<const WatermarkPng>(std::move(*png));
    }
    job->gamut = gamut_;
    job->total = photos.size();
    for (const PhotoRef& p : photos) {
        BatchPhoto b{p, std::nullopt, metadata_.get(p.path)};
        // the open photo goes as it is on screen; one whose record cannot be read never does (it fails, with the reason)
        if (!photo_.empty() && p.path == ref_.path && p.copy == ref_.copy && !blocked()) {
            b.shown = settings_;
            job->meter_shown = metering() && settings_.has_film() && settings_.ae_ev == 0;
        }
        job->photos.push_back(std::move(b));
    }
    // the window and the thread made first: from batch_ on, a throw would leave a run that never ends
    progress_ = std::make_unique<ExportProgress>(this);
    progress_->on_cancel = [this] { cancel_batch(); };
    if (!c.settings.background) {   // plan 31 task 7: the window blocks the app until the summary; Windows greys its close box, so this one's asks what that asks
        progress_->offer_background();
        progress_->on_background = [this] { release_progress(); };
        progress_->on_close = [this] { QMetaObject::invokeMethod(this, [this] { close(); }, Qt::QueuedConnection); };
    }
    progress_->setWindowModality(Qt::WindowModal);   // nothing is edited under the preparing thread's feet
    progress_->show_preparing(0, job->total);
    BatchJob* j = job.get();
    j->prep.reset(QThread::create([this, j, store = edits_.get(), ae = bool(auto_exposure_)] {
        try {
            const raw::ComApartment com;
            BatchSources sources;
            sources.record = [store](const PhotoRef& p) { return store ? store->load(p) : std::optional<PhotoRecord>(); };
            sources.exif = [](const PhotoRef& p) { return exif_summary(raw::read_header(p.path).exif); };
            sources.auto_exposure = ae;
            j->items = prepare_batch(j->photos, j->es, sources, j->stop, [j](size_t done) { j->prepared = done; });
        } catch (const std::exception& e) { j->why = widen(e.what()); }   // fewer items than photos: batch_prepared ends the run
        QMetaObject::invokeMethod(this, [this, serial = j->serial] {
            guarded(*this, [&] {
                try {
                    batch_prepared(serial);
                } catch (const std::exception&) {   // no box and no run: nothing else would ever end it
                    if (batch_ && batch_->serial == serial && !batch_->run) batch_end_unstarted();
                    throw;
                }
            });
        }, Qt::QueuedConnection);
    }));
    batch_ = std::move(job);
    try {
        sync_originals();   // fills batch_->start too
    } catch (const std::exception&) {
        batch_.reset();
        throw;
    }
    progress_->show();
    j->prep->start();
    batch_timer_.disconnect();
    connect(&batch_timer_, &QTimer::timeout, this, [this] { guarded(*this, [this] { batch_tick(); }); });
    batch_timer_.start(100);
    sync_film_gate();
    set_status(Str::StatusExporting);
}

void MainWindow::batch_prepared(uint64_t serial) {
    const auto gone = [this, serial] { return !batch_ || batch_->serial != serial; };
    if (gone() || !batch_->prep) return;
    batch_->prep->wait();
    batch_->prep.reset();
    if (batch_->stop || batch_->items.size() != batch_->total) {
        const std::wstring why = batch_->why;
        batch_end_unstarted();
        if (!why.empty()) set_status(std::wstring(app::tr(Str::ErrorExport)) + why);
        return;
    }
    std::vector<BatchItem> items = std::move(batch_->items);
    if (batch_->meter_shown)
        for (BatchItem& item : items)
            if (item.photo.path == ref_.path && item.photo.copy == ref_.copy) item.meter = true;
    // a window that goes on blocking stays where it is, unless there are boxes to ask (plan 31 task 7)
    if (batch_->es.background || batch_->es.collision == Collision::Ask) progress_->hide();
    if (batch_->es.background) progress_->setWindowModality(Qt::NonModal);
    if (batch_->es.collision == Collision::Ask) {   // R6: every clash is asked before the run starts
        const auto clash = [](const BatchItem& i) { return i.clash && i.failed.empty(); };
        size_t left = size_t(std::count_if(items.begin(), items.end(), clash));
        std::optional<Collision> all;
        for (BatchItem& item : items) {
            if (!clash(item)) continue;
            --left;
            if (all) {
                item.decided = *all;
                continue;
            }
            CollisionAnswer a;
            if (ask_collision_all) a = ask_collision_all(item.path, left);
            else {
                const std::unique_ptr<QMessageBox> box = collision_box(item.path, this, left);
                box->exec();
                a = {collision_answer(*box), box->checkBox() && box->checkBox()->isChecked(), box->buttonRole(box->clickedButton()) == QMessageBox::ActionRole};
            }
            if (gone()) return;   // the window was closed or the catalog switched under the box
            if (a.stop) return batch_end_unstarted();
            item.decided = a.what;
            if (a.all) all = a.what;
        }
    }
    progress_->show();
    render_->lend_screen(!batch_->es.background);   // until release_progress or the run's drop
    BatchHooks hooks;
    hooks.post = [r = render_.get()](Job&& job) { r->post(std::move(job)); };
    hooks.drop = [r = render_.get()] { r->drop_batches(); };
    hooks.editing = [this] { return heavy_drag() || std::chrono::steady_clock::now() - screen_frame_ < std::chrono::milliseconds(500); };
    batch_->run = std::make_unique<BatchRun>(
        std::move(items), batch_->es, batch_->watermark, batch_->png, batch_->gamut, render_->baked(),
        [start = batch_->start, live = originals_](const std::filesystem::path& p) { return start->contains(p) || live->contains(p); }, std::move(hooks));
}

void MainWindow::batch_tick() {
    if (!batch_) return batch_timer_.stop();
    if (batch_->prep) return progress_->show_preparing(batch_->prepared, batch_->total);
    if (!batch_->run) return;   // a same-name box is up
    if (const std::optional<BatchResult> r = batch_->run->result()) {
        batch_end(*r);
        if (quit_after_batch_) close();
        return;
    }
    progress_->show_progress(batch_->run->progress());
}

void MainWindow::batch_end_unstarted() {
    BatchResult r;
    r.stop = BatchStop::Cancelled;
    r.total = r.not_done = batch_->total;
    batch_end(r);
}

void MainWindow::batch_end(const BatchResult& result) {
    const BatchResult r = result;
    const bool open = batch_->es.open_after;
    const bool stays = export_window_stays(r) || !batch_->why.empty();   // else it closes by itself; the info line has the counts
    batch_timer_.stop();
    batch_.reset();   // joins the run's threads
    sync_film_gate();
    progress_->on_reveal = [this, first = r.first] { reveal(first); };
    release_progress();   // the summary holds nothing up (R15)
    progress_->show_result(r);
    progress_->setVisible(stays);
    set_status(std::wstring(app::tr(export_stop_text(r.stop))) + L" · " + export_counts_text(r).toStdWString());
    if (open && r.stop == BatchStop::Finished && !r.first.empty() && !quit_after_batch_) reveal(r.first);
    if (on_batch) on_batch(r);
}

// The run's window stops blocking where it is (plan 31 task 7). Qt applies a new modality only to a window that is shown anew, which would flash it: it
// is taken out of Qt's modal list by hand instead (Qt private; a shown window left in the list without a modality would assert).
void MainWindow::release_progress() {
    if (progress_->windowModality() == Qt::NonModal) return;
    if (QWindow* h = progress_->windowHandle()) QGuiApplicationPrivate::hideModalWindow(h);
    progress_->setWindowModality(Qt::NonModal);
    if (render_) render_->lend_screen(false);
}

void MainWindow::cancel_batch() {
    if (!batch_) return;
    batch_->stop = true;   // while preparing, batch_prepared ends it
    if (batch_->run) batch_->run->cancel();
    progress_->show_stopping();
}

void MainWindow::stop_preparing_batch() {
    if (!batch_ || batch_->run) return;
    batch_->stop = true;
    if (batch_->prep) batch_->prep->wait();
    batch_end_unstarted();
}

void MainWindow::reveal(const std::filesystem::path& file) {   // plan 29 task 3 (decision 5): the written file selected in its folder
    if (reveal_in_explorer) reveal_in_explorer(file);
    else reveal_file(file);
}

void MainWindow::before_film(bool on, bool post) {
    on = on && !photo_.empty() && settings_.has_film();   // nothing to compare without a photo, and film None is it already (P-N5)
    action(Act::WithoutFilm)->setChecked(on);
    if (view_.bypass == on) return;
    if (on) end_preset_preview();   // plan 34 task 2: "before" is the photo's own
    view_.bypass = on;
    if (!on && film_wipe()) set_wipe(std::nullopt, /*post=*/false);
    show_wipe();   // its icons: film against no film
    show_film();   // the info line keeps its sentence, its film "No Film" while on
    if (post) post_view();
}

void MainWindow::set_negative(bool on, bool post) {
    on = on && !photo_.empty();
    action(Act::Negative)->setChecked(on);
    if (view_.negative == on) return;
    view_.negative = on;
    show_film();
    if (post) post_view();
}

void MainWindow::fit() {
    if (frame_mode()) return;   // crop mode's and the Guided tool's view is always fitted (P15c-R5)
    view_.one_to_one = base_fill_ = false;
    flash_zoom(true);   // P11-R17: named again even when it was fitted already
    post_view();
}

void MainWindow::fill() {
    if (img_w_ <= 0 || frame_mode()) return;
    if (!view_.one_to_one) view_.centre_x = sw() / 2.0, view_.centre_y = sh() / 2.0;
    base_fill_ = true;
    const QSize s = canvas_->device_size();
    view_ = fill_view(view_, sw(), sh(), s.width(), s.height());
    flash_zoom(true);
    post_view();
}

void MainWindow::actual_size() { zoom_to(1); }

void MainWindow::set_click_zoom(double zoom) {
    click_zoom_ = zoom;
    if (zoom != 1) slot_zoom_ = zoom;
    show_view_buttons();
}

// P8-R28: from the fitted view its centre is the image's; zoomed already, the centre stays (clamped at the new zoom).
void MainWindow::zoom_to(double zoom) {
    if (img_w_ <= 0 || frame_mode()) return;
    if (!view_.one_to_one) view_.centre_x = sw() / 2.0, view_.centre_y = sh() / 2.0;
    base_fill_ = view_.one_to_one && base_fill_;   // fitted by the crop tool since
    view_.zoom = zoom, view_.fill = false;
    if (zoom != 1) slot_zoom_ = zoom;
    const QSize s = canvas_->device_size();
    view_ = centre_on(view_, view_.centre_x, view_.centre_y, sw(), sh(), s.width(), s.height());
    const bool changed = std::exchange(click_zoom_, zoom) != zoom;
    flash_zoom(true);
    post_view();
    if (changed) save_config();   // final fix 2 (M2): only a new click zoom is written
}

void MainWindow::capture_canvas(std::function<void(const NavImage&)> done) {
    if (!render_) return;
    render_->capture_view([this, done = std::move(done)](const NavImage& n) {   // on the GPU thread
        QMetaObject::invokeMethod(this, [this, done, n] { guarded(*this, [&] { done(n); }); }, Qt::QueuedConnection);
    });
    post_view();
}

// plan 22c task 2 (R3, R4): the limit, held to 1..20 GiB; a store that is open takes it at once (smaller: its writer thread prunes to 3/4 soon,
// larger: nothing is deleted); the slider shows it without sending a signal.
void MainWindow::set_standard_limit_gib(int gib) {
    standard_limit_gib_ = std::clamp(gib, AppConfig::kStandardLimitMinGib, AppConfig::kStandardLimitMaxGib);
    if (standard_store_) standard_store_->set_limit(uint64_t(standard_limit_gib_) << 30);
    const QSignalBlocker block(standard_limit_slider_);
    standard_limit_slider_->setValue(standard_limit_gib_);
    standard_limit_value_->setText(QString::number(standard_limit_gib_) + QStringLiteral(" GiB"));
}

void MainWindow::choose_standard_limit(int gib) {
    const int before = standard_limit_gib_;
    set_standard_limit_gib(gib);
    if (standard_limit_gib_ != before) save_config();   // at once, as a theme or a click zoom; not an undo step
}

void MainWindow::set_carry_settings(bool on) {
    carry_settings_ = on;
    action(Act::CarrySettings)->setChecked(on);
    save_config();   // at once, as a theme or a click zoom
}

// ---- plan 33 task 4: an AI program sees and changes the open photo (R14..R17) ----

static nlohmann::json said(const AiAnswer& a) { return a.problem.empty() ? nlohmann::json{{"result", a.result}} : nlohmann::json{{"problem", a.problem}}; }

static const AiAnswer kOtherCatalog{"OTARU has another catalog open, or none; ask the user to open the photo's catalog, or the one this server was registered with", {}};

void MainWindow::AiControl::refuse() {
    for (const Wait& x : std::exchange(waits, {})) x.reply(said(kOtherCatalog), {});
}

void MainWindow::AiControl::request(const nlohmann::json& q, AiChannel::Reply reply) {
    w.read_ai_catalogs();
    if (!w.ai_control_) return;   // another OTARU window has turned it off: the connection has ended with it
    if (w.ai_catalog_.empty() || (q.contains("catalog") && q.at("catalog") != narrow(w.ai_catalog_)))   // R15; not given: a server of every catalog asks
        return reply(said(kOtherCatalog), {});
    if (q.at("op") == "change") return reply(said(w.ai_change(q.at("photo_id"), setting_changes(q.at("changes")))), {});
    if (q.at("op") != "current") return reply(said({"this version of OTARU cannot do that", {}}), {});
    AiAnswer a = w.ai_current();
    if (!a.problem.empty() || q.at("picture") != true) return reply(said(a), {});
    if (const std::string why = no_picture(); !why.empty()) {
        a.result["no_picture"] = why;
        return reply(said(a), {});
    }
    waits.push_back({++last, std::move(reply)});
    QTimer::singleShot(kPictureMs, &channel, [this, id = last] {
        const auto it = std::find_if(waits.begin(), waits.end(), [&](const Wait& x) { return x.id == id; });
        if (it == waits.end()) return;
        const AiChannel::Reply late = std::move(it->reply);
        waits.erase(it);
        AiAnswer now = w.ai_current();
        const std::string why = no_picture();
        if (now.problem.empty()) now.result["no_picture"] = why.empty() ? "OTARU did not get to it within 3 seconds; try again" : why;
        late(said(now), {});
    });
    snap();
}

std::string MainWindow::AiControl::no_picture() const {
    if (w.view_.minimised) return "the window does not show the photo now (it is minimised, or shows the Library)";
    if (w.frame_mode()) return "the user is cropping the photo";
    if (w.view_.one_to_one) return "the user looks at a part of the photo, zoomed in";
    if (w.view_.bypass || w.view_.negative) return "the user looks at the photo without its film, or at its negative";
    return {};
}

void MainWindow::AiControl::snap() {
    if (waits.empty() || !w.render_ || w.closing_ || !no_picture().empty()) return;
    w.end_preset_preview();   // the picture is the photo's, not the preset's under the mouse
    if (!w.full_shown_ || *w.full_shown_ != w.settings_) return;   // the next frame asks again
    Job j;
    j.kind = JobKind::Snap;
    j.generation = w.generation_;
    j.settings = w.settings_;
    w.render_->post(std::move(j));
}

static QByteArray jpeg_of(const std::vector<uint8_t>& bgra, int width, int height, int long_side) {   // AiControl's pool
    QImage img(bgra.data(), width, height, qsizetype(width) * 4, QImage::Format_RGB32);
    if (std::max(width, height) > long_side) img = img.scaled(long_side, long_side, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    const QTemporaryDir dir;
    if (!dir.isValid()) return {};
    const QString file = dir.filePath(QStringLiteral("picture.jpg"));
    write_thumb_jpeg(file.toStdWString(), Thumb{img.width(), img.height(), {img.constBits(), img.constBits() + img.sizeInBytes()}, {}});
    QFile f(file);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

// Any Snap's answer, the saved preview's too: the same picture. Not taken, or of settings that have changed since: asked for again
void MainWindow::AiControl::picture(const SnapImage& s) {
    w.read_ai_catalogs();   // turned off since: nothing waits any more
    if (waits.empty()) return;
    AiAnswer a = w.ai_current();   // of the same moment as the picture
    if (s.width <= 0 || s.generation != w.generation_ || s.settings != w.settings_ || w.preset_preview_ || !a.problem.empty())
        return QTimer::singleShot(100, &channel, [this] { snap(); });
    pool.start([this, a = std::move(a), asked = std::exchange(waits, {}), bgra = s.bgra, iw = s.width, ih = s.height]() mutable {
        QByteArray jpeg;
        try {
            jpeg = jpeg_of(bgra, iw, ih, kLongSide);
        } catch (const std::exception&) {   // said below
        }
        if (jpeg.isEmpty()) a.result["no_picture"] = "the picture could not be made";
        QMetaObject::invokeMethod(
            &channel, [a = std::move(a), asked = std::move(asked), jpeg = std::move(jpeg)] { for (const Wait& x : asked) x.reply(said(a), jpeg); }, Qt::QueuedConnection);
    });
}

void MainWindow::set_ai_control(bool on) {
    read_ai_catalogs();   // the catalogs are written with it
    ai_control_ = on;
    action(Act::AiControl)->setChecked(on);
    if (on && !ai_) ai_ = std::make_unique<AiControl>(*this);
    if (ai_) ai_->channel.set_on(on);   // off: every connection ends now
    if (ai_ && !on) ai_->waits.clear();
    ai_control_saved_ = on;
    ai_control_unsaved_ = !config_path.empty();
    write_config();   // at once, as Carry Settings
}

void MainWindow::set_ai_catalogs(bool all, std::vector<std::filesystem::path> ticked) {
    read_ai_catalogs();   // the control is written with them
    ai_all_catalogs_ = all;
    ai_catalogs_ = std::move(ticked);
    ai_catalogs_unsaved_ = !config_path.empty();
    write_config();   // otaru-mcp reads it at its next call
}

// The user must not think that a permission is gone while app.json still has it.
void MainWindow::tell_ai_unsaved() {
    if (ai_control_unsaved_ || ai_catalogs_unsaved_) QMessageBox::warning(this, qtr(Str::AppName), qtr(Str::AiUnsaved));
}

void MainWindow::read_ai_catalogs() {
    if (config_path.empty()) return;
    AppConfig now = load_app_config(config_path);
    if (!ai_catalogs_unsaved_) {
        ai_all_catalogs_ = now.ai_all_catalogs;
        ai_catalogs_ = std::move(now.ai_catalogs);
    }
    if (ai_control_unsaved_) return;
    ai_control_saved_ = now.ai_control;
    if (ai_control_ && !now.ai_control) {   // taken away in the other window: here too
        ai_control_ = false;
        action(Act::AiControl)->setChecked(false);
        if (ai_) ai_->channel.set_on(false), ai_->waits.clear();
    }
}

bool MainWindow::ai_listening() const { return ai_ && ai_->channel.listening(); }

AiAnswer MainWindow::ai_current() {
    if (photo_.empty()) return {"no photo is open in OTARU", {}};
    if (!decoded_ || shown_ != generation_ || waiting_ae_) return {"the photo is still being opened; try again in a moment", {}};
    return {{}, {{"id", photo_key(ref_)}, {"name", narrow(photo_.filename().wstring())}, {"settings", settings_json(settings_, panel_->photo())},
                 {"catalog", narrow(ai_catalog_)}}};   // for otaru-mcp only, which does not send it on
}

std::string MainWindow::ai_refusal() const {
    if (closing_) return "OTARU is closing";
    if (mode_ != Mode::Develop) return "OTARU shows the Library; ask the user to open the photo in Develop";
    if (!render_ || !decoded_ || shown_ != generation_ || waiting_ae_) return "the photo is still being opened; try again in a moment";
    if (export_ != Export::None || batch_) return "OTARU is exporting; try again when it has finished";   // before the dialog: its own window may be one
    if (QApplication::activeModalWidget() || QApplication::activePopupWidget() || !window_enabled(uintptr_t(winId())))   // the last: one of the system's own
        return "a dialog or a menu is open in OTARU; try again when the user has closed it";
    if (panel_->dragging() || canvas_->dragging() || crop_drag_ || guide_drag_ || mask_drag_) return "the user is dragging something in OTARU; try again in a moment";
    const QWidget* const focus = QApplication::focusWidget();
    const QList<QLineEdit*> boxes = findChildren<QLineEdit*>();
    if ((focus && focus->window() == this && (qobject_cast<const QLineEdit*>(focus) || qobject_cast<const QPlainTextEdit*>(focus) || qobject_cast<const QTextEdit*>(focus))) ||
        std::any_of(boxes.begin(), boxes.end(),   // a slider's box takes no focus while another window is in front
                    [](const QLineEdit* e) {
                        const auto* row = dynamic_cast<const SliderRow*>(e->parentWidget());
                        return row && row->editor() == e;
                    }) || (panel_->masks() && panel_->masks()->renaming()))
        return "the user is typing in OTARU; try again in a moment";
    if (library_busy() || index_busy_ || relinking_ || import_running_) return "OTARU is working on the library; try again when it has finished";
    if (!edits_ || blocked() || relink_stuck_) return "OTARU cannot save changes to this photo now, so it does not change it";
    return {};
}

AiAnswer MainWindow::ai_change(const std::string& photo_id, const std::vector<SettingChange>& changes) {
    if (photo_.empty()) return {"no photo is open in OTARU", {}};
    if (photo_id != photo_key(ref_)) return {"another photo is open in OTARU now; call get_current_photo", {}};
    if (std::string why = ai_refusal(); !why.empty()) return {std::move(why), {}};
    const Vec2 xy = panel_->photo().value_or(kDaylightXy);
    const ChangedSettings c = change_settings(settings_, changes, xy, panel_->profiles());
    if (!c.problems.empty()) {
        std::string all;
        for (const std::string& p : c.problems) all += (all.empty() ? "" : "\n") + p;
        return {std::move(all), {}};
    }
    const nlohmann::json before = settings_json(settings_, panel_->photo());
    const RenderSettings was = history_.current();
    // The values the photo shows already, sent back: nothing to do, though a white balance "as shot" would become the same light set by hand. The exposure of an
    // automatic photo is one: set to the value it shows, it is set by hand from now on (R17)
    const bool same = std::all_of(changes.begin(), changes.end(), [&](const SettingChange& x) {
        const auto it = before.find(x.id);
        return it != before.end() && std::visit([&](const auto& v) { return *it == v; }, x.value);
    });
    if (!same || (c.exposure && was.auto_exposure)) {
        panel_->set_settings(c.settings);
        settings_changed(c.settings, {.control = "ai_change", .exposure = c.exposure});
    }
    const bool changed = !(history_.current() == was);
    nlohmann::json after = settings_json(settings_, panel_->photo());
    if (changed) {
        std::vector<std::wstring> names;
        for (const Section& sec : panel_sections())   // in the panel's order
            for (const Control& row : sec.controls)
                if (std::any_of(changes.begin(), changes.end(), [&](const SettingChange& x) { return x.id == row.id; }) &&
                    (after[row.id] != before[row.id] || (row.id == "exposure_ev" && was.auto_exposure)))
                    names.push_back(setting_name(row.id));
        std::wstring text(app::tr(Str::InfoAiChanged));
        for (size_t i = 0; i < std::min<size_t>(names.size(), 4); ++i) text += (i ? L", " : L"") + names[i];
        if (names.size() > 4) text += qtr(Str::InfoAiMore).arg(names.size() - 4).toStdWString();
        set_status(text);
    }
    return {{}, {{"changed", changed}, {"settings", std::move(after)}}};
}

// Item 76: the switch is the app's; the open photo follows at once. The History keeps each entry's own auto_exposure, the photo's own state
// (plan 25c, P25c-R2); what is shown, rendered and exported is live(): the switch's.
void MainWindow::set_auto_exposure(bool on) {
    end_preset_preview();
    auto_exposure_ = on;
    action(Act::AutoExposure)->setChecked(on);
    save_config();   // at once (P11-R7)
    if (photo_.empty()) return film_ae_changed();   // plan 14b P14b-R4: every film picture has another ae byte in its key
    if (on && needs_metering()) {   // an entry made while it was off has no ae_ev: metered now from the decode, or at its PhotoInfo
        fresh_ = true;
        if (decoded_) {
            try {
                use_ae(std::nullopt);
            } catch (const std::exception&) {   // no preview: the stored values show
            }
        }
    }
    // P25c-R8: the History's entry shown under the switch now; nothing is written (the entry is shown, as the drag frame of a held slider is replaced)
    if (live(history_.current()) != settings_) show_step(history_.current());
    film_ae_changed();   // after the metering above saved the records
}

bool MainWindow::needs_metering() const {
    const auto missing = [](const RenderSettings& s) { return s.auto_exposure && s.has_film() && s.ae_ev == 0; };
    if (missing(history_.start())) return true;
    for (size_t i = 0; i < history_.steps(); ++i)
        if (missing(history_.step(i).settings)) return true;
    return false;
}

void MainWindow::mark_edited_with_ae() {
    if (!catalog_ || catalog_->edited_with_ae()) return;
    try {
        catalog_->set_edited_with_ae();
    } catch (const std::exception& e) {
        set_status(std::wstring(app::tr(Str::ErrorCatalogSave)) + widen(e.what()));
    }
}

// The menu entry (item 76): the owner's two warnings. "Editing has started" = a record in the open catalog (one directory
// step, however many photos: reading them all took 3,708 loads); with no catalog, a step of the open photo. "Edited with
// Auto Exposure on" = the catalog's flag. A box that is not answered with its first button is Cancel (Esc too).
void MainWindow::choose_auto_exposure(bool on) {
    if (reject_while_busy()) {   // plan 14b: the switch stays as it was (done() reads it)
        action(Act::AutoExposure)->setChecked(auto_exposure_);
        return;
    }
    if (on != auto_exposure_) {
        const bool ask = on ? (edits_ ? edits_->any_record() : history_.steps() > 0)
                            : (catalog_ ? catalog_->edited_with_ae() : false);
        if (ask) {
            QMessageBox box(QMessageBox::Warning, qtr(Str::ActAutoExposure),
                            qtr(on ? Str::AutoExposureOnQuestion : Str::AutoExposureOffQuestion), QMessageBox::NoButton,
                            isVisible() ? this : nullptr);
            QAbstractButton* go = box.addButton(qtr(on ? Str::TurnOn : Str::TurnOff), QMessageBox::AcceptRole);
            QPushButton* cancel = box.addButton(qtr(Str::Cancel), QMessageBox::RejectRole);
            box.setDefaultButton(cancel);
            box.setEscapeButton(cancel);
            if (show_box) show_box(box);
            if (box.clickedButton() != go) {   // Cancel, Esc, or no answer: the switch stays as it was
                action(Act::AutoExposure)->setChecked(auto_exposure_);
                return;
            }
        }
    }
    set_auto_exposure(on);
}

void MainWindow::use_gamut(OutputGamut g) {
    end_preset_preview();
    gamut_ = g;
    action(g == OutputGamut::Oklch ? Act::GamutOklch : Act::GamutCam16)->setChecked(true);   // the other unchecked
    if (render_) render_->set_output_gamut(g);
    schedule_cards();   // P11-R12: the cards are made in it too
    if (wipe_) wipe_timer_.start(50);
}

void MainWindow::set_output_gamut(OutputGamut g) {
    if (reject_while_busy()) {   // the worker writes catalog.json from its copy: the choice goes back
        action(gamut_ == OutputGamut::Oklch ? Act::GamutOklch : Act::GamutCam16)->setChecked(true);
        return;
    }
    if (g == gamut_) return;   // the entry already checked (an exclusive group keeps it so)
    if (catalog_) {
        try {
            catalog_->set_output_gamut(g);
        } catch (const std::exception& e) {
            set_status(std::wstring(app::tr(Str::ErrorCatalogSave)) + widen(e.what()));
        }
    }
    use_gamut(g);
    if (film_) {   // the film key holds the gamut: every film picture, whatever the source, is looked up again (final review I2, I3)
        film_->all_changed();
        want_thumbs();
    }
    if (!render_ || photo_.empty()) return;
    Job j;   // the photo's full render again in g: not a settings change, so no History step and no record
    j.kind = JobKind::Release;
    j.generation = generation_;
    j.settings = settings_;
    const MarksInputs marks = marks_inputs(settings_);
    j.stamp_text = marks.stamp_text;
    j.event = std::chrono::steady_clock::now();
    j.mask_view = mask_view_posted_ = mask_view_wanted();   // plan 24 (P24-R13)
    if (mask_view_posted_ >= 0) ++mask_view_jobs_;
    if (view_.marks.split) j.before = live(history_.start());   // P11-R16: a Release without it would end the split
    render_->post(std::move(j));
    posted_ = true;
}

void MainWindow::set_gamut_option(OutputGamut g) {
    gamut_option_ = g;
    use_gamut(g);
}

void MainWindow::set_info_overlay(InfoOverlay o) {
    info_overlay_ = o;
    send_overlay();
    save_config();   // at once, as a theme or a click zoom
}

void MainWindow::send_overlay() {
    if (!render_) return;
    const double dpr = canvas_->devicePixelRatioF();
    const QImage img = photo_.empty() ? QImage()
                                      : style::overlay_image(overlay_lines(info_overlay_, photo_label(ref_, true),
                                                                           sw(), sh(), exif_),
                                                             dpr);
    if (img.isNull() && !overlay_sent_) return;   // none on screen and none now: no frame to draw again
    overlay_sent_ = !img.isNull();
    Overlay o;
    if (overlay_sent_) {
        // The text block's top-left in the canvas: kOverlayMargin, a design number (P8-R36: × kTypeScale logical px).
        const int at = int(std::lround(kOverlayMargin * kTypeScale * dpr));
        const auto* px = reinterpret_cast<const uint32_t*>(img.constBits());   // 32 bpp rows: no padding
        o = {at + img.offset().x(), at + img.offset().y(), img.width(), img.height(),
             {px, px + size_t(img.width()) * size_t(img.height())}, generation_};
    }
    render_->set_overlay(OverlaySlot::Info, std::move(o));
    post_view();
}

void MainWindow::set_view_marks(const ViewMarks& m) {
    marks_ = m;
    show_marks_menu();
    send_marks();
}

void MainWindow::marks_changed(const std::function<void(ViewMarks&)>& f) {
    ViewMarks m = marks_;
    f(m);
    if (m == marks_) return;   // nothing changed (Shift+O on a guide without variants): no render, no save
    const bool saved = m.guide != marks_.guide || m.turn != marks_.turn || m.cells != marks_.cells ||
                       m.aspect != marks_.aspect || m.aspect_opacity != marks_.aspect_opacity ||
                       m.guide_opacity != marks_.guide_opacity || m.guide_rgb != marks_.guide_rgb;
    set_view_marks(m);
    if (saved) save_config();   // at once, as a theme or a click zoom
}

// The checks of the View menu's entries (a choice the tables do not hold, from a self-test's option, leaves its group as
// it was) and the scope card's triangles.
void MainWindow::show_marks_menu() {
    const auto check = [](auto& actions, size_t i) {
        if (i < actions.size()) actions[i]->setChecked(true);
    };
    check(guide_actions_, size_t(marks_.guide));
    for (size_t i = 0; i < std::size(kAspects); ++i)
        if (kAspects[i] == marks_.aspect) check(aspect_actions_, i + 1);
    if (marks_.aspect == 0) check(aspect_actions_, 0);
    for (size_t i = 0; i < std::size(kGuideColours); ++i)
        if (kGuideColours[i] == marks_.guide_rgb) check(colour_actions_, i);
    for (size_t i = 0; i < std::size(kGuideOpacities); ++i)
        if (kGuideOpacities[i] == marks_.guide_opacity) check(guide_opacity_actions_, i);
    for (size_t i = 0; i < std::size(kAspectOpacities); ++i)
        if (kAspectOpacities[i] == marks_.aspect_opacity) check(mask_opacity_actions_, i);
    action(Act::Clipping)->setChecked(marks_.clipping);
    action(Act::BeforeAfter)->setChecked(marks_.split);
    scope_card_->set_clipping(marks_.clipping);
}

// P11-R17: the zoom as a number over the canvas's middle for kZoomShown: "Fit 23%" (the fitted view's scale: the share of
// the photo's pixels one device pixel shows), "100%", "300%". The GPU thread draws it as OverlaySlot::Zoom of this photo's
// generation (an overlay of another generation is dropped there), through style::overlay_image as the I overlay is.
void MainWindow::flash_zoom(bool force) {
    if (!render_ || img_w_ <= 0 || photo_.empty()) return;   // the zoom of a photo whose size is not known means nothing
    const double now = zoom_key();
    if (!force && now == zoom_shown_) return;
    zoom_shown_ = now;
    const QSize s = canvas_->device_size();
    if (view_.one_to_one) {
        zoom_text_ = (view_.fill ? std::wstring(app::tr(Str::ActFill)) + L" " : L"") + std::to_wstring(zoom_percent(view_.zoom)) + L"%";
    } else {
        const double scale = display::fit_view(sw(), sh(), s.width(), s.height(), fit_inset()).scale;
        zoom_text_ = std::wstring(app::tr(Str::ActFit)) + L" " + std::to_wstring(scale > 0 ? int(std::lround(100.0 / scale)) : 0) + L"%";
    }
    const QImage img = style::overlay_image({zoom_text_}, canvas_->devicePixelRatioF());
    Overlay o;
    if (!img.isNull()) {
        const auto* px = reinterpret_cast<const uint32_t*>(img.constBits());   // 32 bpp rows: no padding
        o = {(s.width() - img.width()) / 2, (s.height() - img.height()) / 2, img.width(), img.height(),
             {px, px + size_t(img.width()) * size_t(img.height())}, generation_};
    }
    render_->set_overlay(OverlaySlot::Zoom, std::move(o));
    zoom_timer_->start(kZoomShown);
}

void MainWindow::send_marks() {
    const auto device = [](uint32_t rgb) { return uint32_t(style::colour(rgb).rgb()) & 0xFFFFFFu; };
    view_.marks = marks_;
    view_.marks.guide_rgb = device(marks_.guide_rgb);
    view_.marks.clip_high_rgb = device(marks_.clip_high_rgb);
    view_.marks.clip_low_rgb = device(marks_.clip_low_rgb);
    post_view();
}

void MainWindow::post_view() {
    if (view_.one_to_one && view_.fill) {   // spec item 154: another canvas or picture size since
        const QSize s = canvas_->device_size();
        view_ = fill_view(view_, sw(), sh(), s.width(), s.height());
    }
    flash_zoom(false);   // P11-R17: a zoom that changed (a click, the Navigator, a button) names itself
    update_navigator();
    refresh_cursor();
    quiet_until_ = std::chrono::steady_clock::now() + kReleaseDelay;   // P11-R12: no card while the view moves
    film_quiet_ = quiet_until_.time_since_epoch().count();             // plan 14b: nor a film thumbnail
    if (full_shown_) snap_settle_.start();   // plan 22 (R95-2): a view change waits 600 ms again (the timeout looks at Fit itself)
    if (!render_) return;
    update_border();   // before the job that draws
    Job j;
    j.kind = JobKind::View;
    j.generation = generation_;
    j.view = view_;
    j.view.marks.crop = crop_marks();   // plan 15c: crop mode's box (the canvas draws it in frame px)
    j.view.marks.guides = guide_marks_now();   // plan 21 task 5: the Guided tool's lines
    if (mask_on_) {   // plan 24: no guide lines under it (the render thread); the gradient's handles, then task 11's cursor
        std::vector<std::array<float, 4>> segs = mask_handle_segments();
        segs.insert(segs.end(), mask_segments_.begin(), mask_segments_.end());
        const std::vector<std::array<float, 4>> cursor = brush_cursor_segments_now();   // task 11: the brush cursor's two circles
        cursor_posted_ = !cursor.empty();
        segs.insert(segs.end(), cursor.begin(), cursor.end());
        j.view.marks.mask_marks = MaskMarks{mask_overlay_visible(), std::move(segs)};
    } else {
        cursor_posted_ = false;
    }
    mask_marks_posted_ = j.view.marks.mask_marks;
    if ((wipe_posted_ = wipe_showing())) {
        j.view.marks.wipe = wipe_;
        if (wipe_film_) j.view.bypass = false;   // A is the photo with its film
    }
    j.crop_mode = frame_mode();
    if (view_.marks.split) j.before = live(history_.start());   // P11-R16: the split's left side
    j.event = std::chrono::steady_clock::now();
    render_->post(std::move(j));
}

void MainWindow::update_navigator() {
    const QSize s = canvas_->device_size();
    navigator_->set_view(visible_rect(view_, sw(), sh(), s.width(), s.height()), sw(), sh(), view_.one_to_one);
    show_view_buttons();
}

// Task 7 fix round 1 (SpektraLab's Navigator label is the zoom; Lightroom lights the current one): the current view's
// button in text, the others in secondaryText (12.6's unchosen tab). Set only on a change: this runs at every pan move.
void MainWindow::show_view_buttons() {
    const bool base = !view_.one_to_one || view_.fill;
    const size_t current = base ? 0 : view_.zoom == 1 ? 1 : 2;   // Fit or Fill, 100%, the other zoom (P8-R28, spec item 154)
    if (base) zoom_actions_[view_.one_to_one ? 1 : 0]->setChecked(true);
    else
        for (size_t i = 0; i < std::size(kZoomLevels); ++i)
            if (kZoomLevels[i].zoom == view_.zoom) zoom_actions_[i + 2]->setChecked(true);
    QAction* first = view_.one_to_one && (view_.fill || base_fill_) ? fill_action_ : action(Act::Fit);
    if (QAction* old = view_buttons_[0]->defaultAction(); old != first) {
        view_buttons_[0]->removeAction(old);   // a tool button of two actions draws a menu mark
        view_buttons_[0]->setDefaultAction(first);
    }
    if (const QString t = QStringLiteral("%1%").arg(zoom_percent(slot_zoom_)); action(Act::Zoom300)->text() != t) action(Act::Zoom300)->setText(t);
    for (size_t i = 0; i < view_buttons_.size(); ++i) {
        QToolButton* b = view_buttons_[i];
        b->setFixedWidth(QFontMetrics(b->font()).horizontalAdvance(b->text()) + 2 * kViewButtonPad);
        const QColor c = style::colour(i == current ? style::ui().text : style::ui().secondary_text);
        if (b->palette().color(QPalette::ButtonText) == c) continue;
        QPalette p = b->palette();
        p.setColor(QPalette::ButtonText, c);
        b->setPalette(p);
    }
}

void MainWindow::refresh_probe() {
    std::optional<std::pair<uint64_t, PictureArea>> at;
    const QSize s = canvas_->device_size();
    const std::optional<QPointF> m = canvas_->mouse_device();
    if (m && render_ && canvas_->isVisible() && img_w_ > 0 && shown_ == generation_ && !mask_drag_ && !wipe_showing())   // not while a mask is painted: speed first; nor over two photos
        if (const auto area = area_at(view_, m->x(), m->y(), sw(), sh(), s.width(), s.height(), fit_inset())) at.emplace(generation_, *area);
    if (at == probed_) return;
    probed_ = at;
    if (!at) readout_->set_value(std::nullopt);
    if (render_) render_->set_probe(generation_, at ? std::optional(at->second) : std::nullopt);
}

void MainWindow::refresh_cursor() {
    refresh_probe();
    const QSize s = canvas_->device_size();
    const std::optional<QPointF> m = canvas_->mouse_device();
    const bool over =
        m && image_at(view_, m->x(), m->y(), sw(), sh(), s.width(), s.height(), fit_inset()).has_value();
    const bool ready = img_w_ > 0 && shown_ == generation_;   // the arrow until the photo is on screen
    if (crop_on_ && ready) {   // plan 15c (P15c-R5): the handles' cursors; plan 25a (P25a-R7): the curved arrow outside the box
        const CropHit hit = crop_hit_at(m);
        return hit == CropHit::Rotate ? canvas_->show_cursor(CanvasCursor::Rotate) : canvas_->show_shape(crop_cursor(hit, crop_drag_.has_value()));
    }
    if (guide_on_ && ready) return canvas_->show_shape(guide_cursor_at(m));   // plan 21 task 5
    if (mask_on_ && ready) return canvas_->show_shape(mask_cursor_at(m));     // plan 24 task 10
    if (ready && wipe_showing())
        return canvas_->show_shape(wipe_->kind == WipeKind::Vertical ? Qt::SizeVerCursor : wipe_->kind == WipeKind::Diagonal ? Qt::SizeFDiagCursor : Qt::SizeHorCursor);
    canvas_->show_cursor(!ready ? CanvasCursor::Arrow
                         : canvas_->picking() ? CanvasCursor::Cross   // P12-R7: the eyedropper waits for its click
                                              : canvas_cursor(view_.one_to_one, over, canvas_->dragging()));
}

// P12-R7: the pixel the eyedropper's click at canvas device position (x, y) landed on, as the screen shows it, to the Point Color
// block. The render on screen is the last frame's (full or the drag preview: its size is mapped against, and pixel_at refuses a
// render that has changed since); blocks until the GPU thread is idle (up to 5 s), so only a click calls it, never a drag. No
// pick on the bypass picture (film off: the screen is not the render's output) or off the photo.
// A pick that reads nothing (the picture changed under the click, the GPU stayed busy, the click was off the photo) says so in
// the block's note: "Picture changed - click again".
void MainWindow::pick_color(int x, int y) {
    const auto dropped = [this] { panel_->point_color()->show_note(Str::PointDropped); };
    if (!render_ || img_w_ <= 0 || shown_ != generation_ || view_.bypass || (view_.negative && !shows_scan(settings_) && settings_.has_film()) ||
        panel_->dragging())
        return dropped();   // (the negative view too: plan 16b P16b-R12)
    const std::vector<FrameTimes> log = render_->frames();
    const auto it = std::find_if(log.rbegin(), log.rend(), [this](const FrameTimes& f) {
        return f.generation == generation_ && f.kind != JobKind::Card && f.kind != JobKind::Thumb && f.kind != JobKind::Snap && f.width > 0;
    });
    if (it == log.rend()) return dropped();
    const QSize s = canvas_->device_size();
    const std::optional<PickPixel> px =
        pick_pixel(view_, x, y, sw(), sh(), s.width(), s.height(), fit_inset(), it->width, it->height);
    if (!px) return dropped();
    const std::optional<Vec3> rgb = render_->pixel_at(generation_, it->width, it->height, px->x, px->y);
    if (!rgb) return dropped();
    panel_->pick(*rgb);
}

void MainWindow::set_wb_pick(bool on) {
    if (!panel_ || !canvas_) return;   // set_mode can run while the window is built
    if (!on) {
        if (pick_for_ == PickFor::WhiteBalance) canvas_->set_picking(false);   // (Point Color's pick is not ours to end)
        action(Act::WbSelector)->setChecked(false);
        panel_->set_wb_picking(false);
        return refresh_cursor();
    }
    if (frame_mode() || photo_.empty() || !panel_->photo() || panel_->dragging()) return set_wb_pick(false);
    panel_->commit_edit();
    if (mask_on_) set_mask_mode(false);   // plan 24: the eyedropper and Masking mode never together
    if (mode_ != Mode::Develop) set_mode(Mode::Develop);   // Library: W goes to Develop first, as R
    if (img_w_ <= 0 || shown_ != generation_) return set_wb_pick(false);
    panel_->point_color()->set_picking(false);
    pick_for_ = PickFor::WhiteBalance;
    canvas_->set_picking(true);
    action(Act::WbSelector)->setChecked(true);
    panel_->set_wb_picking(true);
    refresh_cursor();
}

// P16-R10: the click's device point -> the pixel of the picture shown (the photo's geometry_size frame: no render is read, so `\` and the split pick the
// same) -> the upright photo's point -> the mean of the patch there in the decode -> the light that makes it grey. A point off the photo, or a patch with
// no light to balance, changes nothing and says so.
void MainWindow::pick_wb(int x, int y) {
    const std::optional<Vec2> as_shot = panel_->photo();
    if (!render_ || !decoded_ || !as_shot || img_w_ <= 0 || shown_ != generation_ || panel_->dragging()) return;
    const QSize s = canvas_->device_size();
    const Geometry& g = settings_.geometry;
    const PxSize frame = geometry_size(img_w_, img_h_, g);
    const std::optional<PickPixel> px = pick_pixel(view_, x, y, sw(), sh(), s.width(), s.height(), fit_inset(), frame.w, frame.h);
    if (!px) return set_status(Str::WbPickOutside);
    const raw::LinearImage& in = decoded_->image;
    const Vec2 up = upright_point(img_w_, img_h_, g, settings_.transform, px->x, px->y);   // plan 21 (P21-R16): through the transform; NaN (an empty area) is caught below
    // final review M6: a point of the empty area (outside the photo after the transform) is outside before the lens map can move it inside
    if (settings_.transform.acts() && !(up[0] >= 0 && up[1] >= 0 && up[0] <= img_w_ && up[1] <= img_h_)) return set_status(Str::WbPickOutside);
    Vec2 p{up[0] * in.width / img_w_, up[1] * in.height / img_h_};
    // plan 20 (P20-R4): the picture shown is the lens-corrected one; the patch is read from the decode where the lens takes that point from
    // (green's source point; the gain is not applied: neutral_target uses the chromaticity only)
    if (std::isfinite(p[0]) && std::isfinite(p[1]))
        if (const std::optional<LensMap> map = lens_map(in.lens, settings_.lens, in.width, in.height)) p = map->at(p).g;
    if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || p[0] < 0 || p[1] < 0 || p[0] >= in.width || p[1] >= in.height) return set_status(Str::WbPickOutside);
    const Vec3 mean = patch_mean_of(in, p, pick_radius(std::max(in.width, in.height)));
    const std::optional<CctDuv> target = neutral_target(render_->baked(), *as_shot, mean);
    if (!target) return set_status(Str::WbPickDark);
    RenderSettings next = settings_;
    const bool clamped = apply_wb_pick(next, *target, panel_->relative() ? as_shot : std::nullopt);   // a picture file: the relative scale (P17-R7)
    panel_->set_settings(next);
    settings_changed(next, Change{"wb_pick", false, false});
    if (clamped) set_status(Str::WbPickClamped);
}

void MainWindow::photo_shown(uint64_t generation) {
    if (shown_ == generation) return;
    shown_ = generation;
    refresh_cursor();
}

int MainWindow::canvas_inset() const { return int(std::lround(kCanvasInset * canvas_->devicePixelRatioF())); }

display::FitInset MainWindow::fit_inset() const {
    display::FitInset in{canvas_inset()};
    const BorderRing* r = border_ring_.get();
    if (r && !frame_mode() && !wipe_showing() && on_screen().marks.border.style != "none" && r->key.img_w == sw() && r->key.img_h == sh()) in.mx = r->mx, in.my = r->my;
    return in;
}

void MainWindow::update_border() {
    if (!render_) return;
    const RenderSettings& s = on_screen();
    const bool shown = sw() > 0 && !frame_mode() && !wipe_showing() && s.marks.border.style != "none";   // a wipe compares the photos alone
    if (shown) {
        const QSize c = canvas_->device_size();
        const BorderKey key{s.marks.border, s.film, sw(), sh(), c.width(), c.height(), canvas_inset()};
        if (key != border_asked_) {
            if (!border_worker_)
                border_worker_ = std::make_unique<BorderWorker>([this](std::shared_ptr<const BorderRing> r) {
                    QMetaObject::invokeMethod(this, [this, r] { border_ring_ = r; post_view(); }, Qt::QueuedConnection);
                });
            border_worker_->want(border_asked_ = key);
        }
    }
    render_->set_border(shown ? border_ring_ : nullptr);
}

void MainWindow::send_navigator_box() {   // P7-R14, Task 6 fix round 1
    const double r = navigator_->devicePixelRatioF();   // floored: the picture never paints past the widget
    if (render_)
        render_->set_navigator_box(int(std::floor(std::min(256, navigator_->width()) * r)),
                                   int(std::floor(std::min(256, navigator_->height()) * r)));
}

void MainWindow::send_canvas_card() {
    const theme::Colours on = theme::ground_colours(surround());   // the grid and Compare stand on the same ground as the canvas
    grid_->set_ground(on);
    compare_->set_ground(on);
    grid_box_->update();
    compare_box_->update();
    if (!render_) return;
    outside_sent_ = canvas_outside().rgb();
    const double dpr = canvas_->devicePixelRatioF();
    // P9-R28: UI colours, through style::colour as every widget's (the canvas pass packs them as they are)
    render_->set_canvas_card({style::colour(surround_colour(surround())).rgb(), outside_sent_,
                              style::colour(style::ui().wall).rgb(), float(kCardRadius * dpr)},
                             canvas_inset());
    post_view();
}

// The mean of the ground the Backdrop paints at the middle card's top-left corner, half a px in, and half a px above
// it. The top bar's shadow has a ring's edge between the two, and in Light Gray a ring is 3.4 levels (1.66 % of the
// background; Dark Gray 0.5): 184 above, 188 at the corner, so a flat fill of either one is 4 off its other neighbour
// (Task 10 ruling (b)). Both top corners have the top bar kCardGap above and their own card's shadow, so it is one
// colour for both, to within a level.
QColor MainWindow::canvas_outside() const {
    const QPointF corner = QPointF(middle_->mapTo(backdrop_, QPoint(0, 0))) + QPointF(0.5, 0.5);
    const QColor in = backdrop_->ground(corner), above = backdrop_->ground(corner - QPointF(0, 1));
    const auto mean = [](int a, int b) { return (a + b + 1) / 2; };   // half up
    return QColor(mean(in.red(), above.red()), mean(in.green(), above.green()), mean(in.blue(), above.blue()));
}

QWidget* MainWindow::left_panel() const { return left_; }
QWidget* MainWindow::right_panel() const { return right_; }
QWidget* MainWindow::middle_card() const { return middle_; }

void MainWindow::set_right_width(int px) {
    const int w = right_width_in(px, screen()->availableGeometry().width());   // the work area (fix round 1, M4)
    right_->setFixedWidth(w);
    info_panel_->setFixedWidth(w);
    meta_card_->setFixedWidth(w);
    setMinimumWidth(kMinWidth + w - kRightPanelWidth);   // Qt widens the window when it is narrower
}

int MainWindow::right_width() const { return right_->minimumWidth(); }   // setFixedWidth's

void MainWindow::watch_screen(QScreen* s) {
    disconnect(screen_dpi_);
    disconnect(screen_geometry_);
    if (!s) return;
    const auto changed = [this] {
        monitor_changed();
        set_right_width(right_width());   // P8-R30 fix round 1 (M4): within the work area as it is now
    };
    screen_dpi_ = connect(s, &QScreen::logicalDotsPerInchChanged, this, changed);
    screen_geometry_ = connect(s, &QScreen::geometryChanged, this, changed);
}

void MainWindow::monitor_changed() {
    if (render_) render_->monitor_changed();
    schedule_cards(500);   // P11-R12: the GPU thread has rebuilt the LUT by then (the cards' stamp follows it)
}

void MainWindow::changeEvent(QEvent* e) {
    QMainWindow::changeEvent(e);
    // Fix round 1 (code review C1): a Windows theme or accent change resets the tooltips' palette to Windows' own
    // (qapplication.cpp:3951-3956) before the windows get this event; the theme's again.
    if (e->type() == QEvent::ThemeChange) QToolTip::setPalette(style::palette());
    if (e->type() == QEvent::ActivationChange && !isActiveWindow())   // M5: the `\` let-go may land in a modal dialog
        guarded(*this, [this] {
            if (!film_wipe()) before_film(false);
            end_preset_preview();   // plan 34 task 2
        });
    if (e->type() != QEvent::WindowStateChange) return;
    guarded(*this, [this] {
        view_.minimised = isMinimized() || mode_ == Mode::Grid || mode_ == Mode::Compare;   // D7: nothing is presented while minimised, nor
                                                                  // in the grid (P9-R15)
        post_view();                       // redraw after a restore
        if (!view_.minimised) catch_up_state();   // final fix 2 (M1): the jobs that ran while minimised
    });
}

void MainWindow::closeEvent(QCloseEvent* e) {
    if (closing_ || (batch_ && quit_after_batch_)) {   // a second close while the first one waits for the threads (or for the run, plan 31)
        e->ignore();
        return;
    }
    if (batch_ && show_box) {   // plan 31 R16
        QMessageBox box(QMessageBox::Warning, qtr(Str::ExportRunTitle), qtr(Str::ExportQuitAsk), QMessageBox::NoButton, this);
        QPushButton* stop = box.addButton(qtr(Str::ExportQuitStop), QMessageBox::DestructiveRole);
        QPushButton* keep = box.addButton(qtr(Str::ExportQuitKeep), QMessageBox::RejectRole);
        box.setDefaultButton(keep);
        box.setEscapeButton(keep);
        show_box(box);
        if (box.clickedButton() != stop) {   // Keep and Esc keep the app open, also when the run ended under the box (R16)
            e->ignore();
            return;
        }
    }
    if (batch_) {
        quit_after_batch_ = true;
        cancel_batch();
        if (batch_->run) {   // a large RAW takes seconds to let go: "Stopping…" with a live window; batch_tick closes it
            progress_->hide();
            progress_->setWindowModality(Qt::ApplicationModal);
            progress_->show();
            e->ignore();
            return;
        }
        stop_preparing_batch();
    }
    if (progress_) progress_->hide();
    end_crop(false);    // plan 15c (P15c-R7): a held crop drag is saved as one step
    end_guide(false);   // plan 21 task 5
    finish_worker();    // plan 14b: a running library op ends first (its done writes the journal)
    save_config();      // P7-R15: the window state as it is now; P9-R26: last_catalog
    stop_rendering();   // before the windows go: the swapchain and surface are destroyed first
    // P9-R26: its lock let go once the thumbnail workers have ended. Final review M3: a failed last save is said in a
    // box (queued to the info line, it would never be seen) before the window goes
    if (const std::wstring failed = close_catalog(); !failed.empty() && show_box)
        show_box(*error_box(QString::fromStdWString(edits_error_text(failed)), this));
    e->accept();
}


// ---- P11-R12: the film and paper cards ------------------------------------------------------------------------------

size_t MainWindow::cards_cached() const { return card_cache_->size(); }

void MainWindow::set_card_requests(bool on) {
    cards_auto_ = on;
    if (on) schedule_cards();
}

MainWindow::CardStamp MainWindow::card_stamp() const {
    CardStamp st;
    st.gamut = gamut_;
    st.lut = render_ ? render_->lut_generation() : 0;
    if (const CardStrip* f = panel_->film_cards()) st.w = f->device_card().width(), st.h = f->device_card().height();
    return st;
}

// The card's settings: the photo's with that stock. A film card of an auto-exposure photo needs that film's metering
// (the worker's); none while it has not come (and a worker that failed leaves the photo's own ae_ev).
std::optional<RenderSettings> MainWindow::card_settings(bool film, const std::string& stock) const {
    const ProfileChoices& p = panel_->profiles();
    if (!film) return settings_.has_film() ? std::optional(paper_card_settings(settings_, stock)) : std::nullopt;   // film None: no paper cards (P-N3)
    if (stock.empty()) {   // the None card (P-N7): the photo's own settings with film None, metered 0 EV (P-N4)
        RenderSettings s = film_card_settings(settings_, ProfileChoice{}, p);
        s.ae_ev = 0;
        return s;
    }
    const auto it = std::find_if(p.films.begin(), p.films.end(), [&](const ProfileChoice& f) { return f.stock == stock; });
    if (it == p.films.end()) return std::nullopt;
    RenderSettings s = film_card_settings(settings_, *it, p);
    if (metering()) {   // P25c-R11: set by hand, a card shows the photo's exposure (ae_ev 0)
        const auto ev = ae_cards_.find({stock, settings_.camera_filter});
        if (ev == ae_cards_.end() && !(ae_cards_started_ && !ae_preview_)) return std::nullopt;   // no preview to meter: the photo's own value
        if (ev != ae_cards_.end()) s.ae_ev = ev->second;
    }
    return s;
}

void MainWindow::card_keys() {
    if (keys_for_ && *keys_for_ == settings_ && keys_ae_ == ae_cards_.size() && !keys_[0].empty()) return;
    keys_for_ = settings_;
    keys_ae_ = ae_cards_.size();
    const std::array<CardStrip*, 2> strips{panel_->film_cards(), panel_->paper_cards()};
    for (size_t k = 0; k < 2; ++k) {
        keys_[k].assign(strips[k]->size(), 0);
        for (size_t i = 0; i < strips[k]->size(); ++i)
            if (const auto s = card_settings(k == 0, strips[k]->item(i).stock)) keys_[k][i] = card_key(photo_id_, *s);
    }
}

void MainWindow::schedule_cards(int ms) {
    if (!cards_auto_ || !render_ || photo_.empty() || closing_) return;
    card_timer_.start(std::max(ms, 0));
}

// An open: the last photo's cards are of no use here. Nothing is in flight (a reply of the old generation never comes
// to card_reply, so waiting for it would never end), the photo's identity is its record's key, auto exposure's
// metering starts again.
void MainWindow::reset_cards() {
    inflight_.reset();
    card_failed_.clear();
    cards_ready_ = false;
    ae_worker_ = std::jthread();
    ae_cards_.clear();
    ae_cards_started_ = false;
    ae_cards_filter_.clear();
    ae_cards_lens_.reset();
    ae_asked_lens_.reset();
    keys_for_.reset();
    keys_[0].clear();
    keys_[1].clear();
    if (!photo_.empty() || !ref_.path.empty()) photo_id_ = photo_id(ref_);
    if (CardStrip* f = panel_->film_cards()) f->clear_pictures();
    if (CardStrip* p = panel_->paper_cards()) p->clear_pictures();
}

void MainWindow::sync_ae_cards(bool want) {
    const LensCorrection key = ae_lens_key(decoded_->image, settings_.lens);
    bool stale = false;   // something of this photo was made at other lens amounts: only then the preview is asked for (a photo that never had one stays so)
    if (ae_cards_lens_ && *ae_cards_lens_ != key) {   // metered at other lens amounts: not what choosing the card gives now
        stale = true;
        ae_worker_ = std::jthread();
        ae_cards_.clear();
        ae_cards_started_ = false;
        ae_cards_filter_.clear();
        ae_cards_lens_.reset();
        keys_for_.reset();
    }
    const bool had = ae_preview_ != nullptr;
    drop_stale_ae();
    stale = stale || (had && !ae_preview_);
    if (stale && want && !ae_preview_ && loader_ && ae_asked_lens_ != key) {   // once per key; on_ae comes back to pump the cards
        ae_asked_lens_ = key;
        loader_->want_preview(generation_, settings_.lens);
    }
}

// Film cards of an auto-exposure photo: each film's metering of the preview on a worker thread (20 x about 3.5 ms is
// too much for this thread), the results queued back one by one, in the order the cards are wanted.
void MainWindow::start_card_ae(const std::vector<std::string>& films, const std::string& camera_filter) {
    ae_cards_started_ = true;
    ae_cards_filter_ = camera_filter;
    ae_cards_lens_ = ae_preview_->lens;   // the key the metering is made at (final review I2)
    const uint64_t generation = generation_;
    ae_worker_ = std::jthread([this, films, camera_filter, generation, preview = ae_preview_](std::stop_token stop) {
        for (const std::string& film : films) {
            if (stop.stop_requested()) return;
            std::optional<double> ev;
            try {
                ev = meter_ae(*preview, film, camera_filter, render_->baked(), data_dir());
            } catch (const std::exception&) {
            }
            QMetaObject::invokeMethod(
                this,
                [this, generation, film, camera_filter, ev] {
                    guarded(*this, [&] {
                        if (generation != generation_) return;
                        ae_cards_[{film, camera_filter}] = ev.value_or(settings_.ae_ev);   // a film that cannot be metered: the photo's own
                        schedule_cards();
                    });
                },
                Qt::QueuedConnection);
        }
    });
}

bool MainWindow::cards_complete() const {
    if (photo_.empty() || !cards_ready_ || inflight_) return false;
    if (!card_stamp_ || !(*card_stamp_ == card_stamp())) return false;   // a change the next pump has not taken yet
    if (!keys_for_ || !(*keys_for_ == settings_) || keys_ae_ != ae_cards_.size()) return false;
    const std::array<CardStrip*, 2> strips{panel_->film_cards(), panel_->paper_cards()};
    for (size_t k = 0; k < 2; ++k) {
        if (strips[k]->size() == 0 || (k == 1 && !settings_.has_film())) continue;   // film None: no paper cards asked for
        if (keys_[k].size() != strips[k]->size()) return false;
        for (size_t i = 0; i < strips[k]->size(); ++i)
            if (keys_[k][i] == 0 || strips[k]->picture_key(i) != keys_[k][i]) return false;
    }
    return true;
}

void MainWindow::pump_cards() {
    CardStrip* const film = panel_->film_cards();
    CardStrip* const paper = panel_->paper_cards();
    if (!cards_auto_ || !render_ || photo_.empty() || !film || !paper) return;
    const std::array<CardStrip*, 2> strips{film, paper};
    // A change of the output gamut, the monitor LUT or the card size: the pictures held were made for another one
    const CardStamp stamp = card_stamp();
    if (!card_stamp_ || !(*card_stamp_ == stamp)) {
        const bool first = !card_stamp_;
        card_stamp_ = stamp;
        if (!first) {
            card_cache_->clear();
            card_failed_.clear();
            for (CardStrip* cs : strips) cs->stale();
        }
    }
    card_keys();
    for (size_t k = 0; k < 2; ++k)   // what the cache holds
        for (size_t i = 0; i < strips[k]->size(); ++i) {
            const uint64_t key = keys_[k][i];
            if (key == 0 || strips[k]->picture_key(i) == key) continue;
            if (const QImage* img = card_cache_->find(key)) strips[k]->set_picture(i, key, *img);
        }
    if (!cards_ready_ || inflight_) return;
    if (metering() && decoded_) sync_ae_cards(film->isVisible());   // P25c-R11: only while the photo follows the meter
    // Auto exposure: the film cards' metering, on its worker (after the preview is here)
    // (the film strip's order is empty while it is hidden, and its showEvent pumps again: Task 8 review I2)
    // (P13-R4: through the photo's camera filter; a changed filter asks again for the films not metered for it yet)
    if (metering() && (!ae_cards_started_ || ae_cards_filter_ != settings_.camera_filter) && ae_preview_ &&
        film->isVisible()) {
        std::vector<std::string> films;
        for (const size_t i : film->order())
            if (!film->item(i).stock.empty() && !ae_cards_.contains({film->item(i).stock, settings_.camera_filter}))   // the None card is 0 EV
                films.push_back(film->item(i).stock);
        start_card_ae(films, settings_.camera_filter);
    }
    const auto now = std::chrono::steady_clock::now();
    if (panel_->dragging() || canvas_->dragging() || preset_preview_ || now < quiet_until_) {   // held, a preset's preview, or just changed: later
        card_timer_.start(int(kReleaseDelay.count()));
        return;
    }
    // The next card: those not failed first (visible ones first), then, once everything else is done, a failed one
    // once more (half a second after its failure)
    std::optional<std::chrono::milliseconds> retry_in;
    for (const bool retry : {false, true})
        for (size_t k = 0; k < 2; ++k)
            for (const size_t i : strips[k]->order()) {
                const uint64_t key = keys_[k][i];
                if (key == 0 || strips[k]->picture_key(i) == key) continue;
                const auto failed = card_failed_.find(key);
                const int n = failed == card_failed_.end() ? 0 : failed->second.n;
                if (retry ? n != 1 : n != 0) continue;
                if (retry) {
                    const auto wait = std::chrono::milliseconds(500) -
                                      std::chrono::duration_cast<std::chrono::milliseconds>(now - failed->second.at);
                    if (wait.count() > 0) {
                        retry_in = retry_in ? std::min(*retry_in, wait) : wait;
                        continue;
                    }
                }
                const auto s = card_settings(k == 0, strips[k]->item(i).stock);
                if (!s) continue;
                Job j;
                j.kind = JobKind::Card;
                j.generation = generation_;
                j.settings = *s;
                j.card_w = stamp.w, j.card_h = stamp.h;
                j.card_key = key;
                j.event = now;
                inflight_ = CardAsk{key, generation_, stamp, k == 0, strips[k]->item(i).stock};
                if (on_card_request) on_card_request(k == 0, strips[k]->item(i).stock, *s);
                render_->post(std::move(j));
                return;
            }
    if (retry_in) card_timer_.start(int(retry_in->count()) + 10);
}

void MainWindow::card_reply(const CardImage& c) {
    if (!inflight_ || inflight_->key != c.key || inflight_->generation != c.generation) return;   // not ours
    const CardAsk ask = *inflight_;
    inflight_.reset();
    if (!cards_auto_ || !(ask.stamp == card_stamp())) return schedule_cards();   // asked across a change: dropped
    CardStrip* const strip = ask.film ? panel_->film_cards() : panel_->paper_cards();
    const std::optional<size_t> at = strip->index_of(ask.stock);
    // A failed card, and a 0x0 one (the GPU thread had not this photo loaded): not cached, the next card goes on, this
    // one once more later. A 0x0 reply is not waited out for another Load frame: that may never come again.
    if (c.failed || c.width <= 0 || c.height <= 0) {
        CardFail& f = card_failed_[c.key];
        ++f.n;
        f.at = std::chrono::steady_clock::now();
        if (at) strip->set_failed(*at, true);
    } else {
        QImage img(reinterpret_cast<const uchar*>(c.bgra.data()), c.width, c.height, c.width * 4, QImage::Format_RGB32);
        img = img.copy();
        img.setDevicePixelRatio(strip->devicePixelRatioF());
        card_cache_->put(c.key, img);
        card_failed_.erase(c.key);
        if (at) strip->set_picture(*at, c.key, img);
    }
    pump_cards();
}

// P7-R3: stops the GPU thread while processing this thread's events: the GPU thread destroys the canvas window's
// swapchain and surface (or is creating a swapchain for a resize), and a driver may send that window messages
// meanwhile, so a plain join here could hang. Then the loader (it never waits for this thread) and both objects. The
// windows still exist, so they outlive the surface.
void MainWindow::stop_rendering() {
    closing_ = true;
    ai_.reset();   // plan 33 task 4: nobody asks a window that closes
    batch_.reset();   // plan 31: a run posts to render_ and reads the Baked: cancelled and joined first
    if (render_) render_->drop_batches();   // Image Wipe: a job still waiting ends its worker's wait
    while (wipe_worker_ && !wipe_worker_->isFinished()) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    wipe_worker_.reset();
    end_film();   // plan 14b: its workers post to render_ and read the Baked; the catalog's files are left as they are
    card_timer_.stop();
    ae_worker_ = std::jthread();   // P11-R12: joined before the GPU thread's Baked goes
    set_preparing({});   // P8-R31: the cursor restored at the close
    if (render_) render_->stop();
    while (render_ && !render_->finished()) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    loader_.reset();   // a running decode finishes and its result is dropped
    render_.reset();   // the GPU thread has ended: the join returns at once
}

// ---- plan 15c task 5: crop mode, the Crop & Rotate section, one History step per geometry change ------------------------------------

QSize MainWindow::shown_size() const {
    if (img_w_ <= 0 || img_h_ <= 0) return {};
    const Geometry& g = on_screen().geometry;
    const PxSize s = frame_mode() ? turned_size(img_w_, img_h_, g) : geometry_size(img_w_, img_h_, g);
    return {s.w, s.h};
}


void MainWindow::sync_crop() {
    if (img_w_ <= 0) return;
    crop_ = release_crop({fit_inside(settings_.geometry, img_w_, img_h_), {}}, img_w_, img_h_);
}

std::optional<CropMarks> MainWindow::crop_marks() const {
    if (!crop_on_ || img_w_ <= 0) return std::nullopt;
    const PxSize t = turned_size(img_w_, img_h_, crop_.g);
    const double a = crop_.g.angle * std::numbers::pi / 180;
    CropMarks m;
    m.box = crop_box(img_w_, img_h_, crop_);
    m.turn = display::CanvasTurn{std::cos(a), std::sin(a), crop_.anchor[0], crop_.anchor[1], crop_.g.cx * t.w, crop_.g.cy * t.h};
    m.dragging = crop_drag_.has_value();
    m.straightening = angle_held_ || straighten_timer_->isActive() || (crop_drag_ && crop_drag_->hit == CropHit::Rotate);
    return m;
}

double MainWindow::crop_ratio() const {
    if (!crop_lock_) return 0;
    const PxSize t = turned_size(img_w_, img_h_, settings_.geometry);
    return preset_ratio(crop_aspect_, t.w, t.h, as_shot_aspect_, crop_cw_, crop_ch_);
}

// The frame point under a device px of the canvas (the fitted picture, unclamped: a handle on the picture's edge is grabbed from just outside it) and the
// frame px one device px covers
bool MainWindow::crop_point(QPointF device, double& x, double& y, double& k) const {
    const QSize s = canvas_->device_size();
    if (sw() <= 0 || std::min(s.width(), s.height()) < display::kCanvasMinSide) return false;
    const display::CanvasView c = display::fit_view(sw(), sh(), s.width(), s.height(), fit_inset());
    x = c.ox + device.x() * c.scale, y = c.oy + device.y() * c.scale, k = c.scale;
    return true;
}

CropHit MainWindow::crop_hit_at(const std::optional<QPointF>& device) const {
    if (crop_drag_) return crop_drag_->hit;
    double x = 0, y = 0, k = 1;
    if (!device || !crop_point(*device, x, y, k)) return CropHit::None;
    return crop_hit(crop_box(img_w_, img_h_, crop_), x, y, 8 * k);   // 8 device px (P15c-R5)
}

void MainWindow::crop_press(QPointF device) {
    if (!crop_on_ || img_w_ <= 0 || shown_ != generation_ || crop_drag_) return;
    double x = 0, y = 0, k = 1;
    if (!crop_point(device, x, y, k)) return;
    const CropHit hit = crop_hit(crop_box(img_w_, img_h_, crop_), x, y, 8 * k);
    if (hit == CropHit::None) return;
    crop_drag_ = CropGesture{hit, crop_, device, device, false};
    post_view();   // the thirds while held, the closed hand
    refresh_cursor();
}

// While held: a View only (the marks), never a render (P15c-R5).
void MainWindow::crop_move(QPointF device, std::optional<bool> shift_key) {
    if (!crop_drag_) return;
    double x = 0, y = 0, k = 1;
    if (!crop_point(device, x, y, k)) return;
    CropGesture& d = *crop_drag_;
    const QPointF prev = d.last;
    d.last = device;
    if (d.hit == CropHit::Rotate) {   // plan 25a (P25a-R7): the Angle slider's path, a drag step per move (cheap Views in crop mode)
        double fx = 0, fy = 0, fk = 1;
        if (!crop_point(prev, fx, fy, fk)) return;
        // the sweep since the last move added to the angle now (final review): circling on past half a turn stays at the bound, never jumps to the other one
        RenderSettings s = settings_;
        s.geometry.angle = rotate_angle(crop_box(img_w_, img_h_, d.start), {fx, fy}, {x, y}, settings_.geometry.angle);
        d.moved = d.moved || device != d.from;
        if (d.moved) settings_changed(s, Change{"crop_angle", true, false});
        sync_crop();   // the box shown and the next gesture's start are the turned one (post_settings skips it while a drag is held)
        post_view();   // final review: the View with this move's box (post_settings' View went out before sync_crop)
        return;
    }
    const QPointF delta = (device - d.from) * k;
    // plan 34: Shift held keeps the photo's own ratio, whatever the lock and the aspect box say (both stay as they are)
    const bool shift = shift_key ? *shift_key : shift_for_test_ ? *shift_for_test_ : QGuiApplication::keyboardModifiers().testFlag(Qt::ShiftModifier);
    const PxSize t = turned_size(img_w_, img_h_, settings_.geometry);
    const double ratio = shift ? preset_ratio(AspectPreset::Original, t.w, t.h, 0, 0, 0) : crop_ratio();
    crop_ = drag_crop(d.start, d.hit, {delta.x(), delta.y()}, img_w_, img_h_, ratio);
    d.moved = d.moved || !delta.isNull() || !near_geometry(crop_.g, d.start.g);   // Shift alone changes the box
    post_view();
}

// The let-go: one step "crop" (P15c-R7); the box and the picture under it move together once (release_crop).
void MainWindow::crop_release(QPointF device) {
    if (!crop_drag_) return;
    if (device != crop_drag_->last) crop_move(device);
    const CropGesture d = *crop_drag_;
    crop_drag_.reset();
    if (d.hit == CropHit::Rotate) {   // P25a-R7: the let-go is the slider's: one step crop_angle (none when nothing changed)
        if (d.moved) settings_changed(settings_, Change{"crop_angle", false, false});
        sync_crop();
        angle_held_ = false;
        post_view();
        return refresh_cursor();
    }
    if (!d.moved) {
        crop_ = d.start;
        post_view();
        return refresh_cursor();
    }
    crop_ = release_crop(crop_, img_w_, img_h_);
    // plan 21 (P21-R7): a box drawn on a transformed picture stays inside it when Constrain Crop is on
    commit_geometry(settings_.transform.constrain ? constrain_crop(crop_.g, settings_.transform, img_w_, img_h_) : crop_.g, "crop");
    sync_crop();
    post_view();
    refresh_cursor();
}

// One geometry change = one History step named `control` (P15c-R7): the panel shows it, the screen renders it, history_.commit makes the step (a nudge merges
// as every control's), the record is saved. Every geometry is clamped first (T2-M1).
void MainWindow::commit_geometry(const Geometry& g, const char* control, bool dragging, bool nudge, const Transform* t) {
    if (photo_.empty()) return;
    const Geometry clamped = clamped_geometry(g);
    if (!dragging && near_geometry(clamped, settings_.geometry) && (!t || *t == settings_.transform)) return;   // no net change (an ulp off is none): no step, the redo tail stays (fix round 1, I1)
    RenderSettings s = settings_;
    s.geometry = clamped;
    if (t) s.transform = *t;
    panel_->set_settings(s);
    settings_changed(s, Change{control, dragging, nudge});
}

// The Angle slider's value as a whole geometry (P15c-R6): the box of the series' first event, turned to `angle` and fitted (with_angle). A series goes on while
// the settings still hold what the last event made; anything else (a drag of the box, an undo, another photo) starts a new one.
Geometry MainWindow::angle_geometry(double angle) {
    if (!angle_known_ || settings_.geometry != angle_result_) angle_base_ = settings_.geometry;
    angle_result_ = with_angle(angle_base_, angle, img_w_, img_h_);
    angle_known_ = true;
    return angle_result_;
}

void MainWindow::set_crop_mode(bool on) {
    if (!on) {
        end_crop(true);
        action(Act::CropTool)->setChecked(false);
        return;
    }
    if (crop_on_) return;
    if (photo_.empty()) return action(Act::CropTool)->setChecked(false);
    if (reject_while_busy()) return action(Act::CropTool)->setChecked(false);
    panel_->commit_edit();
    set_wb_pick(false);   // plan 16 task 6 (P16-R11): the two modes both want the canvas's mouse
    if (mask_on_) set_mask_mode(false);   // plan 24: so does Masking mode
    if (mode_ != Mode::Develop) set_mode(Mode::Develop);   // Library: R goes to Develop first
    end_preset_preview();
    crop_on_ = true;
    action(Act::WbSelector)->setEnabled(false);
    panel_->wb_dropper()->setEnabled(false);   // greyed, as the action is
    crop_entry_ = settings_.geometry;
    crop_entry_pos_ = history_.position();
    angle_known_ = false;
    canvas_->set_crop(true);
    action(Act::CropTool)->setChecked(true);
    action(Act::BeforeAfter)->setEnabled(false);   // no split in crop mode (P15c-R5)
    for (QAction* a : {crop_lock_action_, crop_done_action_, crop_cancel_action_, crop_swap_action_}) a->setEnabled(true);
    action(Act::FlagReject)->setShortcuts({});   // X is the box's turn while the mode is on
    view_.one_to_one = false;   // always fitted
    sync_crop();
    update_navigator();
    send_overlay();
    post_settings(settings_, false);   // the screen's input turned to the frame (a Release with crop_mode)
    post_view();
    refresh_cursor();
}

void MainWindow::end_crop(bool post) {
    if (!crop_on_) return;
    if (crop_drag_) crop_release(crop_drag_->last);   // as its let-go: one step
    crop_on_ = false;
    crop_temp_ = false;
    canvas_->set_crop(false);
    action(Act::CropTool)->setChecked(false);
    action(Act::BeforeAfter)->setEnabled(true);
    action(Act::WbSelector)->setEnabled(true);
    panel_->wb_dropper()->setEnabled(true);
    for (QAction* a : {crop_lock_action_, crop_done_action_, crop_cancel_action_, crop_swap_action_}) a->setEnabled(false);
    action(Act::FlagReject)->setShortcut(QKeySequence(Qt::Key_X));
    if (!post || !render_ || photo_.empty()) return;
    update_navigator();
    send_overlay();
    post_settings(settings_, false);   // the real geometry on the screen again
    post_view();
    reset_cards();   // the cards failed in crop mode (P15c-R5): asked for again with the cropped picture
    schedule_cards();
    refresh_cursor();
}

void MainWindow::cancel_crop() {
    if (!crop_on_) return;
    if (crop_drag_) {   // a held drag is cancelled with the rest: nothing was committed
        const bool turned = crop_drag_->hit == CropHit::Rotate && crop_drag_->moved;
        crop_ = crop_drag_->start;
        crop_drag_.reset();
        angle_held_ = false;
        if (turned) show_step(history_.current());   // final review: a held turn is drag steps only (not in History): the committed angle back on screen
    }
    if (history_.position() >= crop_entry_pos_) commit_geometry(crop_entry_, "crop_cancel");   // none when nothing changed; none after an undo past the entry (final review F5)
    end_crop(true);
}

void MainWindow::orient(Act op) {
    if (reject_while_busy()) return;
    panel_->commit_edit();
    end_lost_press();
    if (panel_->dragging()) return;
    using GeometryStep = Geometry (*)(const Geometry&);   // plan 21: the names are overloaded for Transform too
    using TransformStep = Transform (*)(const Transform&);
    const Orient fn = op == Act::RotateLeft    ? Orient{GeometryStep(rotate_left), TransformStep(rotate_left)}
                      : op == Act::RotateRight ? Orient{GeometryStep(rotate_right), TransformStep(rotate_right)}
                      : op == Act::FlipHorizontal ? Orient{GeometryStep(flip_horizontal), TransformStep(flip_horizontal)}
                                                  : Orient{GeometryStep(flip_vertical), TransformStep(flip_vertical)};
    const char* control = op == Act::RotateLeft ? "rotate_left" : op == Act::RotateRight ? "rotate_right" : op == Act::FlipHorizontal ? "flip_horizontal" : "flip_vertical";
    geometry_op(fn, control);
}

// Develop: the open photo's geometry through fn, one History step. Library (Grid, Loupe, Compare): info_targets() through fn as ONE library step, also for one
// photo, so the Library's Ctrl+Z undoes it (final review F1; as paste and the ratings).
void MainWindow::geometry_op(const Orient& fn, const char* control) {
    const bool library = !develop_;
    if (!library) {
        if (!photo_.empty()) {
            const Transform t = fn.t(settings_.transform);   // the picture follows the turn (P21-R6)
            commit_geometry(fn.g(settings_.geometry), control, false, false, &t);
        }
        return;
    }
    std::vector<PhotoRef> targets = info_targets();
    if (targets.empty()) return;
    if (reject_without_catalog()) return;
    run_paste_op({}, 0, std::move(targets), "orient", control, Str::WorkOrient, [this](const GroupResult& r) {
        return qtr(Str::StatusOriented).arg(photos_text(r.changed)).arg(qulonglong(r.unchanged)).toStdWString();
    }, fn);
}

void MainWindow::show_crop_view() {
    if (CropPanel* cp = panel_->crop()) cp->show_aspect(int(crop_aspect_), crop_lock_, crop_cw_, crop_ch_);
}

void MainWindow::set_crop_view(AspectPreset a, bool lock, double custom_w, double custom_h) {
    crop_aspect_ = a, crop_lock_ = lock, crop_cw_ = custom_w, crop_ch_ = custom_h;
    show_crop_view();
}

void MainWindow::set_crop_lock(bool on) {
    crop_lock_ = on;
    show_crop_view();
    save_config();
}

void MainWindow::choose_aspect(int preset) {
    crop_aspect_ = AspectPreset(std::clamp(preset, 0, 7));
    crop_lock_ = true;   // plan 25a (P25a-R4): picking an aspect locks it (saved below)
    show_crop_view();
    save_config();
    if (photo_.empty() || img_w_ <= 0 || crop_drag_) return;
    panel_->commit_edit();
    const PxSize t = turned_size(img_w_, img_h_, settings_.geometry);
    const Geometry g = with_aspect(settings_.geometry, preset_ratio(crop_aspect_, t.w, t.h, as_shot_aspect_, crop_cw_, crop_ch_), img_w_, img_h_);
    if (!near_geometry(g, settings_.geometry)) commit_geometry(g, "crop_aspect");
}

void MainWindow::swap_aspect_orientation() {
    if (photo_.empty() || img_w_ <= 0 || crop_drag_) return;
    panel_->commit_edit();
    const Geometry g = swap_aspect(settings_.geometry, img_w_, img_h_);
    if (!near_geometry(g, settings_.geometry)) commit_geometry(g, "crop_aspect");
}

// ---- plan 21 task 5: the Guided Upright tool (P21-R8, R15), crop mode's frame with the guides drawn over it --------------------------------------------------------

void MainWindow::set_guide_mode(bool on) {
    if (!on) return end_guide(true);
    if (guide_on_) return;
    if (photo_.empty() || img_w_ <= 0) return;
    if (reject_while_busy()) return;
    panel_->commit_edit();
    set_wb_pick(false);   // the tools both want the canvas's mouse
    if (crop_on_) set_crop_mode(false);
    if (mask_on_) set_mask_mode(false);   // plan 24
    if (mode_ != Mode::Develop) set_mode(Mode::Develop);   // Library: Shift+T goes to Develop first
    end_preset_preview();
    guide_on_ = true;
    guide_sel_ = -1;
    canvas_->set_crop(true);   // the canvas's frame-mode mouse: on_crop_* (a guide gesture while the tool is on)
    action(Act::BeforeAfter)->setEnabled(false);   // no split with the tool (as crop mode)
    action(Act::WbSelector)->setEnabled(false);
    panel_->wb_dropper()->setEnabled(false);
    for (QAction* a : {guide_done_action_, guide_cancel_action_, guide_delete_action_}) a->setEnabled(true);
    view_.one_to_one = false;   // always fitted
    // Upright to Guided: one step when it is not on yet (P21-R8: the crop and the seven sliders back to their defaults, unless Alt); the Upright row's chip made it already
    bool posted = false;
    if (settings_.transform.upright != Upright::Guided) {
        RenderSettings s = settings_;
        s.transform.upright = Upright::Guided;
        panel_->set_settings(s);
        settings_changed(s, Change{"transform_upright", false, false});
        posted = true;
    }
    update_navigator();
    send_overlay();
    if (!posted) post_settings(settings_, false);   // the screen's input turned to the frame (a Release with crop_mode)
    post_view();
    guide_notice();
    refresh_cursor();
}

void MainWindow::end_guide(bool post) {
    if (!guide_on_) return;
    if (guide_drag_) guide_release(guide_drag_->last);   // as its let-go
    guide_on_ = false;
    guide_sel_ = -1;
    guide_drag_.reset();
    set_status(Str::StatusReady);   // the tool's hint goes
    canvas_->set_crop(crop_on_);
    for (QAction* a : {guide_done_action_, guide_cancel_action_, guide_delete_action_}) a->setEnabled(false);
    if (!crop_on_) {
        action(Act::BeforeAfter)->setEnabled(true);
        action(Act::WbSelector)->setEnabled(true);
        panel_->wb_dropper()->setEnabled(true);
    }
    if (!post || !render_ || photo_.empty()) return;
    update_navigator();
    send_overlay();
    post_settings(settings_, false);   // the real geometry on the screen again
    post_view();
    reset_cards();   // the cards failed with the tool on (as crop mode's): asked for again with the cropped picture
    schedule_cards();
    refresh_cursor();
}

std::optional<GuideMarks> MainWindow::guide_marks_now() const {
    if (!guide_on_ || img_w_ <= 0) return std::nullopt;
    const PxSize f = turned_size(img_w_, img_h_, settings_.geometry);
    GuideMarks m;
    m.guides = settings_.transform.guides;
    m.transform = settings_.transform;
    m.tw = f.w, m.th = f.h;
    m.selected = guide_sel_;
    if (guide_drag_ && guide_drag_->kind == GuideGesture::Kind::New && guide_drag_->moved)
        m.drawing = std::array<double, 4>{guide_drag_->from_px[0], guide_drag_->from_px[1], guide_drag_->to_px[0], guide_drag_->to_px[1]};
    return m;
}

Qt::CursorShape MainWindow::guide_cursor_at(const std::optional<QPointF>& device) const {
    if (guide_drag_) return guide_drag_->kind == GuideGesture::Kind::Move ? Qt::SizeAllCursor : Qt::CrossCursor;
    double x = 0, y = 0, k = 1;
    if (!device || !crop_point(*device, x, y, k)) return Qt::ArrowCursor;
    const PxSize f = turned_size(img_w_, img_h_, settings_.geometry);
    const GuideHitAt hit = guide_hit(settings_.transform.guides, settings_.transform, f.w, f.h, {x, y}, 8 * k);
    return hit.hit == GuideHit::End0 || hit.hit == GuideHit::End1 ? Qt::SizeAllCursor : hit.hit == GuideHit::Line ? Qt::PointingHandCursor : Qt::CrossCursor;
}

// the info line while the tool is on: that the guides cannot straighten the photo, else how many to draw
void MainWindow::guide_notice() {
    if (!guide_on_ || img_w_ <= 0) return;
    const PxSize f = turned_size(img_w_, img_h_, settings_.geometry);
    const std::vector<GuideLine>& g = settings_.transform.guides;
    set_status(g.size() >= 2 && !guided_upright(g, f.w, f.h) ? Str::TfGuideInvalid : Str::TfGuideHint);
}

// The settings with these guides: the panel shows them, the screen renders them (a Drag frame while held, the approximation of Task 3, U solved again from the guides), and the
// let-go is one History step named by `control`
void MainWindow::commit_guides(const std::vector<GuideLine>& guides, const char* control, bool dragging) {
    if (photo_.empty()) return;
    RenderSettings s = settings_;
    s.transform.guides = guides;
    panel_->set_settings(s);
    settings_changed(s, Change{control, dragging, false});
}

void MainWindow::guide_press(QPointF device) {
    if (!guide_on_ || img_w_ <= 0 || shown_ != generation_ || guide_drag_) return;
    double x = 0, y = 0, k = 1;
    if (!crop_point(device, x, y, k)) return;
    const PxSize f = turned_size(img_w_, img_h_, settings_.geometry);
    const Transform& t = settings_.transform;
    const GuideHitAt hit = guide_hit(t.guides, t, f.w, f.h, {x, y}, 8 * k);   // 8 device px, as the crop box's handles
    GuideGesture g;
    g.start = t.guides;
    g.t = t;
    g.from_px = g.to_px = {x, y};
    g.from = g.last = device;
    if (hit.hit == GuideHit::End0 || hit.hit == GuideHit::End1) {
        g.kind = GuideGesture::Kind::Move, g.index = hit.index, g.end = hit.hit;
    } else if (hit.hit == GuideHit::Line) {
        g.kind = GuideGesture::Kind::Select, g.index = hit.index;
    } else {
        if (t.guides.size() >= size_t(kMaxGuides)) return set_status(Str::TfGuideHint);   // a fifth: nothing happens, the hint says it again
        g.kind = GuideGesture::Kind::New;
    }
    if (g.index >= 0) guide_sel_ = g.index;
    guide_drag_ = g;
    post_view();
    refresh_cursor();
}

// While held: a New guide is a mark only (no render); an end moved is a Drag frame of the guides it makes
void MainWindow::guide_move(QPointF device) {
    if (!guide_drag_) return;
    double x = 0, y = 0, k = 1;
    if (!crop_point(device, x, y, k)) return;
    GuideGesture& d = *guide_drag_;
    d.last = device;
    d.to_px = {x, y};
    d.moved = d.moved || device != d.from;
    if (d.kind == GuideGesture::Kind::Move && d.moved) {
        const PxSize f = turned_size(img_w_, img_h_, settings_.geometry);
        commit_guides(move_guide_end(d.start, d.index, d.end, d.to_px, d.t, f.w, f.h), "guide_move", true);   // post_settings posts the marks too
    } else {
        post_view();   // the guide being drawn
    }
}

// The let-go: one step, "guide_add" (a drawn guide; none when it is under 2 % of the long side), "guide_move" (an end moved), or none (a line selected)
void MainWindow::guide_release(QPointF device) {
    if (!guide_drag_) return;
    if (device != guide_drag_->last) guide_move(device);
    const GuideGesture d = *guide_drag_;
    guide_drag_.reset();
    const PxSize f = turned_size(img_w_, img_h_, settings_.geometry);
    if (d.kind == GuideGesture::Kind::New && d.moved) {
        if (const std::optional<GuideLine> g = guide_from_drag(d.from_px, d.to_px, d.t, f.w, f.h)) {
            std::vector<GuideLine> guides = d.start;
            guides.push_back(*g);
            guide_sel_ = int(guides.size()) - 1;
            commit_guides(guides, "guide_add", false);
        }
    } else if (d.kind == GuideGesture::Kind::Move) {
        commit_guides(d.moved ? move_guide_end(d.start, d.index, d.end, d.to_px, d.t, f.w, f.h) : d.start, "guide_move", false);   // the let-go is the Release (no step when nothing moved)
    }
    guide_notice();
    post_view();
    refresh_cursor();
}

void MainWindow::guide_delete() {
    if (!guide_on_ || guide_drag_ || photo_.empty()) return;
    std::vector<GuideLine> guides = settings_.transform.guides;
    if (guide_sel_ < 0 || size_t(guide_sel_) >= guides.size()) return;
    guides.erase(guides.begin() + guide_sel_);
    guide_sel_ = -1;
    commit_guides(guides, "guide_remove", false);
    guide_notice();
    post_view();
}

// ---- plan 24 task 8: Masking mode (P24-R11, R13) -------------------------------------------------------------------------------------------------------------

void MainWindow::set_mask_mode(bool on) {
    if (!on) {
        end_mask(true);
        action(Act::Masking)->setChecked(false);
        return;
    }
    if (mask_on_) return;
    if (photo_.empty() || img_w_ <= 0 || reject_while_busy()) return action(Act::Masking)->setChecked(false);
    panel_->commit_edit();
    set_wb_pick(false);   // the modes all want the canvas's mouse
    if (panel_->point_color()->picking()) {
        panel_->point_color()->set_picking(false);
        canvas_->set_picking(false);
    }
    if (crop_on_) set_crop_mode(false);
    if (guide_on_) set_guide_mode(false);
    if (mode_ != Mode::Develop) set_mode(Mode::Develop);   // Library: Shift+W goes to Develop first
    mask_on_ = true;
    mask_hover_ = -1;
    canvas_->set_crop(true);   // plan 24 task 10: the canvas's frame-mode mouse (on_crop_*): a gradient handle's press, move and let-go
    action(Act::Masking)->setChecked(true);
    if (marks_.split) marks_changed([](ViewMarks& m) { m.split = false; });   // Y is off
    action(Act::BeforeAfter)->setEnabled(false);
    action(Act::WbSelector)->setEnabled(false);
    panel_->wb_dropper()->setEnabled(false);
    action(Act::OverlayNext)->setShortcuts({});   // O is the mask overlay's while the mode lasts (the guide's gives way, as the box's X)
    for (QAction* a : {mask_done_action_, mask_cancel_action_, mask_delete_action_, mask_overlay_action_, brush_smaller_action_, brush_bigger_action_, feather_less_action_,
                       feather_more_action_, brush_ab_action_})
        a->setEnabled(true);
    panel_->set_masking(true);
    panel_->masks()->set_overlay(mask_overlay_pref_);
    post_view();
    refresh_mask_view();
}

void MainWindow::end_mask(bool post) {
    if (!mask_on_) return;
    panel_->masks()->commit_edit();   // a name being typed is a step first
    if (mask_drag_) mask_release(mask_drag_->last);   // a held handle ends as its let-go
    mask_pan_.reset();
    space_held_ = false;
    brush_fresh_ = false;
    mask_on_ = false;
    canvas_->set_crop(crop_on_ || guide_on_);
    mask_hover_ = -1;
    mask_timer_->stop();
    mask_segments_.clear();
    panel_->set_masking(false);
    action(Act::Masking)->setChecked(false);
    if (!crop_on_ && !guide_on_) {
        action(Act::BeforeAfter)->setEnabled(true);
        action(Act::WbSelector)->setEnabled(true);
        panel_->wb_dropper()->setEnabled(true);
    }
    action(Act::OverlayNext)->setShortcuts({QKeySequence(Qt::Key_O)});
    for (QAction* a : {mask_done_action_, mask_cancel_action_, mask_delete_action_, mask_overlay_action_, brush_smaller_action_, brush_bigger_action_, feather_less_action_,
                       feather_more_action_, brush_ab_action_})
        a->setEnabled(false);
    if (!post || !render_ || photo_.empty()) return;
    post_view();
    if (mask_view_posted_ >= 0) post_settings(settings_, false);   // the render drops the mask's m
    refresh_cursor();
}

void MainWindow::prepare_mask_tool(MaskTool tool) {
    if (!mask_on_) set_mask_mode(true);
    if (!mask_on_) return;
    panel_->masks()->prepare({tool, true, Join::add});
}

bool MainWindow::mask_overlay_visible() const {
    return mask_on_ && !photo_.empty() && !panel_->dragging(true) && (mask_overlay_pref_ || mask_hover_ >= 0 || mask_timer_->isActive() || mask_drag_ ||
                                                                           panel_->masks()->dragging());   // dragging(true) was false: only Feather is held, its soft edge shows (task 10 F3)
}

bool MainWindow::mask_overlay_held() const { return mask_timer_ && mask_timer_->isActive(); }

void MainWindow::mask_overlay_hold() {
    if (!mask_on_) return;
    mask_timer_->start(kMaskOverlayHold);
    refresh_mask_view();
}

void MainWindow::set_mask_overlay_pref(bool on) {
    if (on == mask_overlay_pref_) return;
    mask_overlay_pref_ = on;
    save_config();
    if (!mask_on_) return;
    panel_->masks()->set_overlay(on);
    refresh_mask_view();
}

int MainWindow::mask_view_wanted() const {
    if (!mask_on_ || !mask_overlay_visible()) return -1;
    const int id = mask_hover_ >= 0 ? mask_hover_ : panel_->masks()->selected_mask();
    const std::vector<Mask>& masks = on_screen().masks;
    return std::any_of(masks.begin(), masks.end(), [id](const Mask& m) { return m.id == id; }) ? id : -1;
}

void MainWindow::refresh_mask_view() {
    if (!mask_on_ || photo_.empty() || !render_) return;
    post_view();   // the marks' overlay flag
    if (mask_view_wanted() == mask_view_posted_) return;
    if (preset_preview_) return post_screen(*preset_preview_, false, true);
    post_settings(settings_, false);   // a Release: the render keeps that mask's m (or none)
}

void MainWindow::set_mask_segments(std::vector<std::array<float, 4>> segments) {
    mask_segments_ = std::move(segments);
    if (mask_on_) post_view();
}

void MainWindow::mask_delete_selected() {
    if (!mask_on_) return;
    MaskPanel* m = panel_->masks();
    if (m->selected_part() >= 0) m->delete_part(m->selected_mask(), m->selected_part());
    else if (m->selected_mask() >= 0) m->delete_mask(m->selected_mask());
}

// ---- plan 24 task 10: the gradient handles (P24-R11, R13) ---------------------------------------------------------------------------------------------------

bool MainWindow::mask_point(QPointF device, Vec2& px, double& unit) const {
    const QSize s = canvas_->device_size();
    if (sw() <= 0 || std::min(s.width(), s.height()) < display::kCanvasMinSide) return false;
    const display::CanvasView c = view_.one_to_one ? display::one_to_one_view(sw(), sh(), s.width(), s.height(), view_.centre_x, view_.centre_y, view_.zoom)
                                                   : display::fit_view(sw(), sh(), s.width(), s.height(), fit_inset());
    px = {c.ox + device.x() * c.scale, c.oy + device.y() * c.scale};
    unit = c.scale;
    return true;
}

MaskMap MainWindow::mask_map_now() const { return mask_map(on_screen(), img_w_, img_h_, sw(), sh()); }

const MaskPart* MainWindow::mask_selected_part() const {
    const int mask = panel_->masks()->selected_mask(), part = panel_->masks()->selected_part();
    for (const Mask& m : settings_.masks)
        if (m.id == mask)
            for (const MaskPart& p : m.parts)
                if (p.id == part) return &p;
    return nullptr;
}

// The selected gradient's handles in the picture's px (the brush has none: task 11's cursor). Not while the picture on screen is not the photo's.
std::vector<std::array<float, 4>> MainWindow::mask_handle_segments() const {
    std::vector<std::array<float, 4>> out;
    const MaskPart* p = mask_selected_part();
    Vec2 px{};
    double unit = 1;
    if (!mask_on_ || !p || img_w_ <= 0 || shown_ != generation_ || !mask_point({0, 0}, px, unit)) return out;
    for (const Segment& s : mask_part_segments(*p, mask_map_now(), unit)) out.push_back({float(s.x0), float(s.y0), float(s.x1), float(s.y1)});
    return out;
}

Qt::CursorShape MainWindow::mask_cursor_at(const std::optional<QPointF>& device) const {
    if (mask_pan_) return Qt::ClosedHandCursor;   // task 11: Space held, a drag pans
    if (space_held_) return Qt::OpenHandCursor;
    if (mask_drag_ && mask_drag_->brush) return Qt::BlankCursor;   // the brush's circles are the cursor
    if (mask_drag_) return mask_drag_->edit ? (mask_drag_->hit == MaskHit::Pin ? Qt::SizeAllCursor : Qt::PointingHandCursor) : Qt::CrossCursor;
    if (brush_cursor_on()) return Qt::BlankCursor;
    const MaskTool tool = panel_->masks()->prep().tool;
    Vec2 px{};
    double k = 1;
    if (device && mask_point(*device, px, k))
        if (const MaskPart* p = mask_selected_part()) {
            const MaskHit hit = mask_hit(*p, mask_map_now(), px, kMaskReach * k);
            if (hit == MaskHit::Pin) return Qt::SizeAllCursor;
            if (hit == MaskHit::Rotate) return Qt::OpenHandCursor;
            if (hit != MaskHit::None) return Qt::PointingHandCursor;
        }
    return tool == MaskTool::Brush ? Qt::ArrowCursor : Qt::CrossCursor;
}

RenderSettings MainWindow::mask_gesture_settings(const MaskGesture& g) const {
    RenderSettings s = g.base;
    if (g.brush) {   // task 11: the stroke so far into its part, or a new brush part (of a new mask)
        if (g.into) {
            for (Mask& m : s.masks)
                if (m.id == g.mask)
                    for (MaskPart& p : m.parts)
                        if (p.id == g.part) p.strokes.push_back(*g.stroke);
            return s;
        }
        MaskPart made;
        made.id = next_part_id(s.masks);
        made.kind = PartKind::brush;
        made.join = g.join;
        made.strokes = {*g.stroke};
        if (g.create) {
            Mask m;
            m.id = next_mask_id(s.masks);
            m.parts.push_back(std::move(made));
            s.masks.push_back(std::move(m));
        } else {
            for (Mask& m : s.masks)
                if (m.id == g.mask) m.parts.push_back(made);
        }
        return s;
    }
    if (g.edit) {
        for (Mask& m : s.masks)
            if (m.id == g.mask)
                for (MaskPart& p : m.parts)
                    if (p.id == g.part) p = drag_part(g.start, g.hit, g.map, g.from_px, g.to_px, g.shift);
        return s;
    }
    std::optional<MaskPart> made = g.tool == MaskTool::Linear ? new_linear(g.map, g.from_px, g.to_px, g.shift) : new_radial(g.map, g.from_px, g.to_px, g.shift);
    if (!made) return s;   // too short: no gradient
    made->id = next_part_id(s.masks);
    made->join = g.join;
    if (g.create) {
        Mask m;
        m.id = next_mask_id(s.masks);
        m.parts.push_back(*made);
        s.masks.push_back(std::move(m));
    } else {
        for (Mask& m : s.masks)
            if (m.id == g.mask) m.parts.push_back(*made);
    }
    return s;
}

// The settings with these masks: the panel shows them, the screen renders them (a Drag frame while held); the let-go is one History step named by `control`
// A new gradient is selected before the settings are posted, so the Drag job already carries its mask id (no Release render mid-drag, task 10 F2)
void MainWindow::commit_masks(const MaskGesture& g, bool dragging) {
    if (photo_.empty()) return;
    const RenderSettings s = mask_gesture_settings(g);
    panel_->set_settings(s);
    if (!g.edit && !g.into && s.masks != g.base.masks) {   // a new gradient or brush part (task 11: a stroke into a part leaves the selection)
        const Mask& m = g.create ? s.masks.back() : *std::find_if(s.masks.begin(), s.masks.end(), [&](const Mask& q) { return q.id == g.mask; });
        panel_->masks()->select_part(m.id, m.parts.back().id);
    }
    settings_changed(s, Change{mask_step_id(g), dragging, false});
}

void MainWindow::mask_press(QPointF device) {
    if (!mask_on_ || img_w_ <= 0 || shown_ != generation_ || mask_drag_ || mask_pan_) return;
    if (space_held_) {   // task 11 (R11): Space held, the drag pans (click-zoom rests in the mode: a click paints)
        mask_pan_ = device;
        refresh_cursor();
        return;
    }
    Vec2 px{};
    double k = 1;
    if (!mask_point(device, px, k)) return;
    MaskPanel* mp = panel_->masks();
    MaskGesture g;
    g.base = settings_;
    g.map = mask_map_now();
    g.from_px = g.to_px = px;
    g.from = g.last = device;
    g.mask = mp->selected_mask(), g.part = mp->selected_part();
    if (const MaskPart* p = mask_selected_part()) {
        const MaskHit hit = mask_hit(*p, g.map, px, kMaskReach * k);   // 8 device px, as the crop box's and the guides' handles
        if (hit != MaskHit::None) g.edit = true, g.hit = hit, g.start = *p;
    }
    if (!g.edit) {
        const MaskPrep& prep = mp->prep();
        if (px[0] < 0 || px[1] < 0 || px[0] > sw() || px[1] > sh()) return;   // a new gradient or stroke starts on the picture (a handle's reach may leave it, F4)
        if (prep.tool == MaskTool::Brush) {
            if (!brush_press(g, px)) return;
        } else {
            if (prep.create ? !mp->can_new() : !mp->can_add()) return;
            g.tool = prep.tool, g.create = prep.create, g.join = prep.create ? Join::add : prep.join;
        }
    }
    mask_drag_ = g;
    set_mask_overlay_pref(true);   // plan 25a (P25a-R1): every mask gesture on the picture turns Show Overlay on (O-off holds until the next)
    if (g.brush) commit_masks(g, true);   // task 11: the first dab shows at once (a Drag frame; a new mask or part is selected first)
    post_view();   // the cursor and the handles' marks
}

// task 11 (P24-R8): the stroke goes into the selected brush part; a fresh preparation (K, a button's menu) or a selected part of another kind makes
// a new brush part (add, or the menu's join) of the selected mask; no mask selected (or New ▾ Brush): a new mask. Its brush is the chip's set, or
// the eraser's while Alt is held; its first point is the press.
bool MainWindow::brush_press(MaskGesture& g, Vec2 px) {
    MaskPanel* mp = panel_->masks();
    const MaskPrep& prep = mp->prep();
    const Vec2 s = screen_to_s(g.map, px);
    if (!std::isfinite(s[0]) || !std::isfinite(s[1])) return false;   // behind the Transform
    const MaskPart* p = mask_selected_part();
    const bool have_mask = std::any_of(settings_.masks.begin(), settings_.masks.end(), [&](const Mask& m) { return m.id == g.mask; });
    if (!have_mask || (brush_fresh_ && prep.create)) {
        if (!mp->can_new()) return false;
        g.create = true, g.join = Join::add;
    } else if (!brush_fresh_ && p && p->kind == PartKind::brush) {
        g.into = true;
    } else {
        if (!mp->can_add()) return false;
        g.join = brush_fresh_ ? prep.join : Join::add;
    }
    const BrushSets& b = mp->brush();
    const bool erase = alt_held() || b.use == BrushUse::Erase;
    const BrushSet& set = b.set(alt_held() ? BrushUse::Erase : b.use);
    Stroke st;
    st.r = set.size, st.feather = set.feather, st.flow = set.flow, st.density = set.density, st.erase = erase;
    st.pts = {pack_point(s)};
    g.brush = true;
    g.moved = true;   // a click paints a dab: a step
    g.stroke = StrokeRef(std::move(st));
    return true;
}

const char* MainWindow::mask_step_id(const MaskGesture& g) {
    if (g.brush) return (*g.stroke)->erase ? "mask_erase" : "mask_brush";
    return g.edit ? "mask_move" : g.tool == MaskTool::Linear ? "mask_linear" : "mask_radial";
}

// While held: each move is a Drag frame of the settings the gesture makes so far (a new gradient shows itself and is selected)
void MainWindow::mask_move(QPointF device) {
    if (mask_pan_) {   // task 11: Space held, the view follows (as the canvas's own pan)
        const QPointF d = device - *mask_pan_;
        mask_pan_ = device;
        if (canvas_->on_pan) canvas_->on_pan(d.x(), d.y());
        return;
    }
    if (!mask_drag_) {   // the mouse alone: the brush cursor follows it (a View frame, no render)
        if (brush_cursor_on() || cursor_posted_) post_view();
        return;
    }
    Vec2 px{};
    double k = 1;
    if (!mask_point(device, px, k)) return;
    MaskGesture& g = *mask_drag_;
    g.last = device;
    g.to_px = px;
    if (g.brush) {   // task 11: a point 0.1 r from the last is a new stroke object (the points before shared in value, the planes stamp only the new dabs)
        if (std::optional<Stroke> grown = stroke_grown(**g.stroke, screen_to_s(g.map, px), g.map.aspect)) {
            g.stroke = StrokeRef(std::move(*grown));
            commit_masks(g, true);
        }
        post_view();   // the cursor follows
        return;
    }
    g.shift = shift_for_test_ ? *shift_for_test_ : QGuiApplication::keyboardModifiers().testFlag(Qt::ShiftModifier);
    if (device == g.from) return;
    g.moved = true;
    commit_masks(g, true);   // a new gradient is the selected part: its handles are on screen
    post_view();
}

// The let-go: one step, "mask_linear" / "mask_radial" (a new gradient; none when too short) or "mask_move" (a handle); none when nothing moved
void MainWindow::mask_release(QPointF device) {
    if (mask_pan_ && !mask_drag_) {   // task 11: a Space drag let go
        mask_pan_.reset();
        refresh_cursor();
        return;
    }
    if (!mask_drag_) return;
    if (device != mask_drag_->last) mask_move(device);
    const MaskGesture g = *mask_drag_;   // the gesture still counts as held (the overlay shows) until the Release is posted
    if (g.moved) commit_masks(g, false);   // (a stroke always: one step "mask_brush" / "mask_erase")
    if (g.brush) brush_fresh_ = false;     // the new mask or part is made: the next strokes go into it
    mask_drag_.reset();
    mask_overlay_hold();   // the overlay stays kMaskOverlayHold longer (R13)
    post_view();
}

// ---- plan 24 task 11: the brush's cursor and settings (P24-R11, R12) ------------------------------------------------------------------------------------------

const BrushSets& MainWindow::brush_sets() const { return panel_->masks()->brush(); }

void MainWindow::set_brush_sets_loaded(const BrushSets& b) { panel_->masks()->set_brush(b); }

bool MainWindow::brush_cursor_on() const {
    if (!mask_on_ || space_held_ || mask_pan_ || img_w_ <= 0 || shown_ != generation_) return false;
    if (mask_drag_) return mask_drag_->brush;
    if (panel_->masks()->prep().tool != MaskTool::Brush) return false;
    const std::optional<QPointF> m = canvas_->mouse_device();
    Vec2 px{};
    double k = 1;
    if (!m || !mask_point(*m, px, k)) return false;
    // fix round 1 (review F1): only over the picture (the marks cover the photo, not the surround, so no rings could show there): the arrow elsewhere
    if (px[0] < 0 || px[1] < 0 || px[0] > sw() || px[1] > sh()) return false;
    const MaskPart* p = mask_selected_part();   // a gradient's handle under the mouse: the press takes it, so the hand shows instead
    return !p || mask_hit(*p, mask_map_now(), px, kMaskReach * k) == MaskHit::None;
}

// The brush the next stroke takes (or the held stroke's own) as two circles about the mouse, in the picture's px
std::vector<std::array<float, 4>> MainWindow::brush_cursor_segments_now() const {
    std::vector<std::array<float, 4>> out;
    const std::optional<QPointF> m = canvas_->mouse_device();
    Vec2 px{};
    double k = 1;
    if (!brush_cursor_on() || !m || !mask_point(*m, px, k)) return out;
    double r = 0, feather = 0;
    if (mask_drag_) {
        r = (*mask_drag_->stroke)->r, feather = (*mask_drag_->stroke)->feather;
    } else {
        const BrushSets& b = brush_sets();
        const BrushSet& set = b.set(alt_held() ? BrushUse::Erase : b.use);
        r = set.size, feather = set.feather;
    }
    for (const Segment& s : brush_cursor_segments(mask_map_now(), px, r, feather, k)) out.push_back({float(s.x0), float(s.y0), float(s.x1), float(s.y1)});
    return out;
}

void MainWindow::brush_step(int size_steps, int feather_steps) {
    if (!mask_on_) return;
    BrushSets b = brush_sets();
    const BrushUse u = alt_held() ? BrushUse::Erase : b.use;
    b.set(u) = b.set(u).stepped(size_steps, feather_steps);
    panel_->masks()->set_brush(b);
    post_view();
    last_photo_timer_.start();   // fix round 1 (review F8): a held [ or a run of wheel notches writes app.json once, 1 s after the last
}

// No step and no render: the next stroke takes them (the cursor shows the size at once); app.json when not held
void MainWindow::brush_changed(const BrushSets&, bool dragging) {
    post_view();
    if (!dragging) save_config();
}


}  // namespace otaru::app
