// From SpektraLab https://github.com/JamesQiu2005/SpektraLab 87de3b6, GPL-3.0-or-later; modified 2026-11-20 (NOTICE).
#include "app/curve_editor.hpp"

#include <QEvent>
#include <QFontMetricsF>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPolygonF>
#include <QToolButton>

#include <algorithm>
#include <cmath>

#include "app/qtr.hpp"
#include "app/slider_row.hpp"
#include "app/style.hpp"
#include "app/theme.hpp"

namespace otaru::app {

using namespace theme;

namespace {

// The editor's own measures (logical px), as the sliders' rows around it are laid out: tabs as high as a section header's
// rows plus air, the plot's gaps, the readout's line.
constexpr int kTabHeight = 26, kModeGap = 4, kPlotGap = 10, kReadoutGap = 8, kReadoutHeight = 16, kRegionsGap = 6;
constexpr int kHandle = 8;                  // a point's square
constexpr int kSplitHit = 9, kSplitDepth = 18;   // a split handle's grab: half width, height above the plot's bottom edge
constexpr double kHandleRadius = 22;        // press radius (SpektraLab's fingertip), logical px
constexpr int kCurveSamples = 160;
constexpr double kBackdropAlpha = 0.16, kGridAlpha = 0.26, kDiagonalAlpha = 0.5, kSplitAlpha = 0.55;

const Control kRegions[4] = {
    {"curve_highlights", Str::CurveHighlights, ControlType::Slider, -100, 100, 1, 0},
    {"curve_lights", Str::CurveLights, ControlType::Slider, -100, 100, 1, 0},
    {"curve_darks", Str::CurveDarks, ControlType::Slider, -100, 100, 1, 0},
    {"curve_shadows", Str::CurveShadows, ControlType::Slider, -100, 100, 1, 0},
};

double& region_of(ParametricCurve& p, int i) {
    return i == 0 ? p.highlights : i == 1 ? p.lights : i == 2 ? p.darks : p.shadows;
}

}  // namespace

CurveEditor::CurveEditor(bool scene, QWidget* parent) : QWidget(parent), scene_(scene) {
    setMouseTracking(true);
    setFocusPolicy(Qt::NoFocus);
    QSizePolicy sp(QSizePolicy::Expanding, QSizePolicy::Fixed);
    sp.setHeightForWidth(true);
    setSizePolicy(sp);
    mode_ = new Segmented({Str::CurvePoint, Str::CurveParametric}, true, this);
    mode_->setFixedHeight(kSegSmallHeight);
    mode_->on_select = [this](int i) { set_parametric(i == 1); };
    for (int i = 0; i < 4; ++i) {
        regions_[size_t(i)] = new SliderRow(kRegions[i], this);
        SliderRow* row = regions_[size_t(i)];
        row->hide();
        row->on_value = [this, i](double v, bool dragging, bool nudge) {
            region_of(cur().parametric, i) = v;
            report(dragging, nudge);
        };
        row->on_reset = [this, i] {
            double& a = region_of(cur().parametric, i);
            if (a == 0) return;
            a = 0;
            show_regions();
            report(false);
        };
    }
    reset_ = new ResetButton(this);
    reset_->setToolTip(qtr(Str::CurveResetChannel));
    QObject::connect(reset_, &QToolButton::clicked, this, [this] { reset_channel(); });
    reset_->setEnabled(false);
    retranslate();
}

QWidget* CurveEditor::reset_button() const { return reset_; }

int CurveEditor::inner_left() const { return kPanelPad; }

double CurveEditor::side() const { return std::max(0, width() - kBoxRight - kBoxTextPad - kPanelPad); }

int CurveEditor::heightForWidth(int w) const {
    const int side = std::max(0, w - kBoxRight - kBoxTextPad - kPanelPad);
    const int readout = kTabHeight + kModeGap + kSegSmallHeight + kPlotGap + side + kReadoutGap;
    return readout + kReadoutHeight + (parametric_ ? kRegionsGap + 4 * kRowPitch : 0);
}

QSize CurveEditor::sizeHint() const { return {kRightPanelWidth, heightForWidth(kRightPanelWidth)}; }

QSize CurveEditor::minimumSizeHint() const { return {0, heightForWidth(kRightPanelWidth)}; }

QRectF CurveEditor::plot_rect() const {
    const double s = side();
    return {double(inner_left()), double(kTabHeight + kModeGap + kSegSmallHeight + kPlotGap), s, s};
}

QRectF CurveEditor::tab_rect(int i) const {
    const double w = side() / 5;
    return {inner_left() + i * w, 0, w, double(kTabHeight)};
}

QPointF CurveEditor::to_widget(Vec2 u) const {
    const QRectF r = plot_rect();
    return {r.left() + u[0] * r.width(), r.bottom() - u[1] * r.height()};
}

Vec2 CurveEditor::to_unit(QPointF p) const {
    const QRectF r = plot_rect();
    return {r.width() > 0 ? (p.x() - r.left()) / r.width() : 0, r.height() > 0 ? (r.bottom() - p.y()) / r.height() : 0};
}

QPointF CurveEditor::split_handle(int k) const {
    const ParametricCurve& p = cur().parametric;
    return to_widget({k == 0 ? p.shadow_split : k == 1 ? p.midtone_split : p.highlight_split, 0});
}

void CurveEditor::resizeEvent(QResizeEvent*) { layout_children(); }

void CurveEditor::layout_children() {
    mode_->move(int(std::lround(plot_rect().center().x() - mode_->width() / 2.0)), kTabHeight + kModeGap);   // over the plot's middle
    const int top = int(plot_rect().bottom()) + kReadoutGap + kReadoutHeight + kRegionsGap;
    for (int i = 0; i < 4; ++i) regions_[size_t(i)]->setGeometry(0, top + i * kRowPitch, width(), kRowPitch);
    reset_->resize(reset_->sizeHint());
    // The panel's scroll area gives its column the height of the hints, not heightForWidth: the hint is for the default
    // width, so a wider card cut the plot (plan 15b task 1). The height the editor needs at its width is its minimum.
    if (const int need = heightForWidth(width()); minimumHeight() != need) {
        setMinimumHeight(need);
        updateGeometry();
    }
}

void CurveEditor::retranslate() {
    mode_->retranslate();
    layout_children();
    reset_->setToolTip(qtr(Str::CurveResetChannel));
    for (SliderRow* r : regions_) r->update();
    updateGeometry();
    update();
}

void CurveEditor::set_curves(const CurveSet& c) {
    curves_ = c;
    hold_.reset();
    show_regions();
    reset_->setEnabled(!cur().identity());
    update();
}

void CurveEditor::set_backdrop(std::vector<float> heights) {
    if (heights == backdrop_) return;
    backdrop_ = std::move(heights);
    update();
}

void CurveEditor::set_channel(CurveChannel c) {
    if (c == channel_) return;
    finish();
    channel_ = c;
    hover_.reset();
    show_regions();
    reset_->setEnabled(!cur().identity());
    update();
}

void CurveEditor::set_parametric(bool p) {
    finish();
    parametric_ = p;
    mode_->set_current(p ? 1 : 0);
    hover_.reset();
    for (SliderRow* r : regions_) r->setVisible(p);
    layout_children();
    updateGeometry();
    update();
}

void CurveEditor::show_regions() {
    ParametricCurve& p = cur().parametric;
    for (int i = 0; i < 4; ++i) regions_[size_t(i)]->set_value(region_of(p, i));
}

bool CurveEditor::dragging() const {
    return hold_.has_value() ||
           std::any_of(regions_.begin(), regions_.end(), [](const SliderRow* r) { return r->held(); });
}

void CurveEditor::end_drag() {
    finish();
    for (SliderRow* r : regions_) r->end_drag();
}

void CurveEditor::commit_edit() {
    for (SliderRow* r : regions_) r->commit_edit();
}

void CurveEditor::report(bool dragging, bool nudge) {
    reset_->setEnabled(!cur().identity());
    update();
    if (on_change) on_change(curves_, curve_control_id(scene_, channel_), dragging, nudge);
}

void CurveEditor::finish() {
    if (!hold_) return;
    const bool changed = curves_ != hold_->before;
    just_added_ = hold_->added && changed ? hold_->point : std::nullopt;
    hold_.reset();
    if (changed) report(false);
    update();
}

void CurveEditor::reset_channel() {
    finish();
    if (cur().identity()) return;
    cur() = ChannelCurve{};
    show_regions();
    report(false);
}

QColor CurveEditor::line_colour() const {
    switch (channel_) {
        case CurveChannel::Red: return style::colour(kScopeRed);
        case CurveChannel::Green: return style::colour(kScopeGreen);
        case CurveChannel::Blue: return style::colour(kScopeBlue);
        default: return style::colour(style::current_theme() == ThemeName::DarkGray ? kWaveLuma : style::ui().text);
    }
}

std::optional<size_t> CurveEditor::point_near(QPointF at) const {
    std::optional<size_t> best;
    double best_d = kHandleRadius;
    const std::vector<Vec2>& pts = cur().points;
    for (size_t i = 0; i < pts.size(); ++i) {
        const QPointF q = to_widget(pts[i]);
        const double d = std::hypot(q.x() - at.x(), q.y() - at.y());
        if (d <= best_d) best = i, best_d = d;
    }
    return best;
}

void CurveEditor::mousePressEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton) return e->ignore();
    const QPointF pos = e->position();
    for (int i = 0; i < 5; ++i)   // a tab click alone does not engage the scene plot's backdrop
        if (tab_rect(i).contains(pos)) return set_channel(kCurveChannels[i]);
    if (on_engage) on_engage();
    finish();   // a lost let-go
    just_added_.reset();   // (finish() set it for a press that was never let go)
    const CurveSet before = curves_;
    if (parametric_) {
        const QRectF plot = plot_rect();
        double best = kSplitHit + 1;   // the nearest handle in x, not the last that matches
        for (int k = 0; k < 3; ++k) {
            const double dx = std::abs(pos.x() - split_handle(k).x());
            if (dx <= kSplitHit && dx < best && pos.y() >= plot.bottom() - kSplitDepth && pos.y() <= plot.bottom() + kSplitHit) {
                best = dx;
                hold_ = Hold{std::nullopt, {0, 0}, k, before};
            }
        }
        update();
        return;
    }
    const double s = side();
    if (const std::optional<Press> p = press(cur(), to_unit(pos), {s, s}, kHandleRadius)) {
        hold_ = Hold{p->index, p->offset, -1, before, p->added};
        update();
    }
}

void CurveEditor::mouseMoveEvent(QMouseEvent* e) {
    const QPointF pos = e->position();
    const Vec2 u = to_unit(pos);
    const QRectF plot = plot_rect();
    pointer_ = plot.adjusted(-kHandle, -kHandle, kHandle, kHandle).contains(pos) ? std::optional<Vec2>(u) : std::nullopt;
    hover_ = parametric_ || hold_ ? std::nullopt : point_near(pos);
    if (hold_ && (e->buttons() & Qt::LeftButton)) {
        const CurveSet before = curves_;
        if (hold_->split >= 0) {
            set_split(cur().parametric, hold_->split, u[0]);
        } else if (hold_->point) {
            hold_->point = drag(cur(), *hold_->point, {u[0] + hold_->offset[0], u[1] + hold_->offset[1]});
        }
        if (curves_ != before) report(true);
    }
    update();
}

void CurveEditor::mouseReleaseEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton) return e->ignore();
    finish();
}

// A double-click on a point removes it (Lightroom); anywhere else Qt's second press is a press as any other.
void CurveEditor::mouseDoubleClickEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton) return e->ignore();
    if (!parametric_) {
        if (const std::optional<size_t> i = point_near(e->position())) {
            finish();
            if (i == just_added_) {   // the first press of this double-click made the point: it stays, one step in all
                just_added_.reset();
                return;
            }
            if (remove_point(cur(), *i)) {
                hover_.reset();
                report(false);
            }
            return;
        }
    }
    mousePressEvent(e);
}

void CurveEditor::leaveEvent(QEvent*) {
    pointer_.reset();
    hover_.reset();
    update();
}

bool CurveEditor::event(QEvent* e) {
    if (e->type() == QEvent::WindowDeactivate) end_drag();
    return QWidget::event(e);
}

void CurveEditor::changeEvent(QEvent* e) {
    QWidget::changeEvent(e);
    if (e->type() == QEvent::EnabledChange && !isEnabled()) end_drag();
}

void CurveEditor::hideEvent(QHideEvent* e) {
    end_drag();
    if (on_hide) on_hide();
    QWidget::hideEvent(e);
}

void CurveEditor::showEvent(QShowEvent* e) {
    QWidget::showEvent(e);
    if (on_visible) on_visible();
}

QString CurveEditor::readout() const {
    const std::vector<Vec2> pts = parametric_ ? parametric_points(cur().parametric) : cur().points;
    std::optional<Vec2> at;   // input and output in the unit square
    if (hold_ && hold_->point && *hold_->point < cur().points.size()) at = cur().points[*hold_->point];
    else if (!hold_ && hover_ && *hover_ < cur().points.size()) at = cur().points[*hover_];
    else if (pointer_) {
        const double x = std::clamp((*pointer_)[0], 0.0, 1.0);
        at = Vec2{x, evaluate_points(pts, x)};
    }
    if (!at) return qtr(Str::CurveIn) + QStringLiteral(" — · ") + qtr(Str::CurveOut) + QStringLiteral(" —");
    return QString::fromStdWString(
        curve_readout(scene_, curve_readout_value(scene_, (*at)[0]), curve_readout_value(scene_, (*at)[1])));
}

void CurveEditor::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setOpacity(isEnabled() ? 1 : kDisabledOpacity);   // film None: the whole editor dims as a slider row does
    const theme::Colours& u = style::ui();

    // The tabs
    const QString names[5] = {QStringLiteral("RGB"), qtr(Str::CurveLuma), QStringLiteral("R"), QStringLiteral("G"),
                              QStringLiteral("B")};
    const QFont tab_font = style::design_font(kPanelFont, QFont::Light);
    const QFontMetricsF tm(tab_font);
    p.setFont(tab_font);
    for (int i = 0; i < 5; ++i) {
        const QRectF r = tab_rect(i);
        const bool on = kCurveChannels[i] == channel_;
        p.setPen(style::colour(on ? u.text : u.name));
        const double w = tm.horizontalAdvance(names[i]);
        p.drawText(QPointF(r.center().x() - w / 2, r.center().y() - 1 + tm.capHeight() / 2), names[i]);
        if (on) {
            const QRectF line = style::snapped(p, QRectF(r.center().x() - w / 2 - 4, r.bottom() - 2, w + 8, 2));
            p.fillRect(line, style::colour(kAccent));
        }
    }

    // The plot
    const QRectF plot = style::snapped(p, plot_rect());
    p.fillRect(plot, style::colour(u.plot));
    p.save();
    p.setClipRect(plot);
    if (backdrop_.size() >= 2) {   // the faint picture: a filled polygon over the plot's bottom
        QPolygonF poly;
        poly << QPointF(plot.left(), plot.bottom());
        for (size_t i = 0; i < backdrop_.size(); ++i)
            poly << QPointF(plot.left() + plot.width() * double(i) / double(backdrop_.size() - 1),
                            plot.bottom() - plot.height() * 0.92 * std::clamp<double>(backdrop_[i], 0, 1));
        poly << QPointF(plot.right(), plot.bottom());
        p.setPen(Qt::NoPen);
        p.setBrush(style::colour(u.text, kBackdropAlpha));
        p.drawPolygon(poly);
    }
    p.setBrush(Qt::NoBrush);
    const double px = 1.0 / p.deviceTransform().m11();   // one device px
    p.setPen(QPen(style::colour(u.secondary_text, kGridAlpha), px));
    for (int i = 1; i < 4; ++i) {
        const double x = std::round((plot.left() + plot.width() * i / 4) / px) * px;
        const double y = std::round((plot.top() + plot.height() * i / 4) / px) * px;
        p.drawLine(QPointF(x, plot.top()), QPointF(x, plot.bottom()));
        p.drawLine(QPointF(plot.left(), y), QPointF(plot.right(), y));
    }
    p.setPen(QPen(style::colour(u.faint, kDiagonalAlpha), px, Qt::DashLine));
    p.drawLine(plot.bottomLeft(), plot.topRight());
    p.restore();

    // The curve
    const std::vector<Vec2> shape = parametric_ ? parametric_points(cur().parametric) : cur().points;
    QPainterPath path;
    for (int i = 0; i <= kCurveSamples; ++i) {
        const double x = double(i) / kCurveSamples;
        const QPointF q = to_widget({x, evaluate_points(shape, x)});
        if (i == 0) path.moveTo(q);
        else path.lineTo(q);
    }
    p.save();
    p.setClipRect(plot.adjusted(-1, -1, 1, 1));
    p.setPen(QPen(line_colour(), 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.setBrush(Qt::NoBrush);
    p.drawPath(path);
    p.restore();

    if (parametric_) {   // a faint line up from each split and its handle, a triangle on the bottom edge
        for (int k = 0; k < 3; ++k) {
            const QPointF h = split_handle(k);
            const bool held = hold_ && hold_->split == k;
            p.setPen(QPen(style::colour(u.faint, kSplitAlpha), px, Qt::DashLine));
            p.drawLine(QPointF(h.x(), plot.top()), QPointF(h.x(), plot.bottom()));
            QPolygonF tri;
            tri << QPointF(h.x() - 5, plot.bottom()) << QPointF(h.x() + 5, plot.bottom()) << QPointF(h.x(), plot.bottom() - 9);
            p.setPen(Qt::NoPen);
            p.setBrush(style::colour(held ? kAccent : u.name));
            p.drawPolygon(tri);
        }
    } else {   // the points: squares, filled while held or under the pointer
        const std::vector<Vec2>& pts = cur().points;
        for (size_t i = 0; i < pts.size(); ++i) {
            const QPointF c = to_widget(pts[i]);
            const bool lit = (hold_ && hold_->point == i) || (!hold_ && hover_ == i);
            const QRectF sq = style::snapped(p, QRectF(c.x() - kHandle / 2.0, c.y() - kHandle / 2.0, kHandle, kHandle));
            p.setPen(QPen(line_colour(), 1.3));
            p.setBrush(lit ? line_colour() : style::colour(u.plot));
            p.drawRect(sq);
        }
    }

    // The readout
    const QFont small = style::design_font(kPanelFont, QFont::Light);   // the slider names' font and colour
    const QFontMetricsF sm(small);
    const QRectF line(inner_left(), plot_rect().bottom() + kReadoutGap, side(), kReadoutHeight);
    p.setFont(small);
    p.setPen(style::colour(u.name));
    p.drawText(QPointF(line.left(), line.center().y() + sm.capHeight() / 2),
               sm.elidedText(readout(), Qt::ElideRight, line.width()));
}

}  // namespace otaru::app
