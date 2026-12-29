// From SpektraLab https://github.com/JamesQiu2005/SpektraLab 87de3b6, GPL-3.0-or-later; modified 2026-11-15 (NOTICE).
#include "app/slider_row.hpp"

#include <QFocusEvent>
#include <QFontMetricsF>
#include <QKeyEvent>
#include <QLineEdit>
#include <QLinearGradient>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QTextLayout>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <utility>

#include "app/qtr.hpp"
#include "app/style.hpp"
#include "app/theme.hpp"

namespace otaru::app {

using namespace theme;

namespace {

constexpr double kJump = 8;          // a press farther than this from the thumb's centre moves it there (logical px)
constexpr int kLineEditMargin = 2;   // QLineEdit's own space beside its text (QLineEditPrivate::horizontalMargin)
constexpr double kScrubThreshold = 3;   // plan 22 R96-1: a value box press moved sideways more than this (logical px) scrubs

const uint32_t* band(const Control& c) {   // a white-balance row's colour band, left to right; nullptr: track
    return c.id == "wb_temperature_k" || c.id == "wb_temp_rel" ? kTemperatureBand : c.id == "wb_tint" || c.id == "wb_tint_rel" ? kTintBand : nullptr;
}

// What was typed in the value box as a number: a unit after it allowed, U+2212 as a minus; nullopt when it is none.
std::optional<double> parse(QString t, const QString& unit) {
    t = t.trimmed().replace(QChar(0x2212), QChar(u'-'));
    const QString u = unit.trimmed();
    if (!u.isEmpty() && t.endsWith(u, Qt::CaseInsensitive)) t = t.chopped(u.size()).trimmed();
    bool ok = false;
    const double v = t.toDouble(&ok);   // the C locale: "." is the point
    if (!ok || !std::isfinite(v)) return std::nullopt;
    return v;
}

}  // namespace

SliderRow::SliderRow(const Control& c, QWidget* parent) : QWidget(parent), c_(c), label_(c.label), value_(c.def), rest_(c.def) {
    setFixedHeight(kRowPitch);
    setFocusPolicy(Qt::ClickFocus);   // keys after a click; Tab is the side panels' shortcut (P7-R9)
    setMouseTracking(true);           // plan 22 R96-4: the value box's cursor
}

void SliderRow::set_value(double v) {
    if (v == value_) return;
    value_ = v;
    if (editor_) finish_edit(false, editor_->hasFocus());   // changed from elsewhere: what was typed is dropped
    update();
}

void SliderRow::set_rest(double v) {
    if (v == rest_) return;
    rest_ = v;
    update();
}

void SliderRow::set_sub(const QString& s) {
    if (s == sub_) return;
    sub_ = s;
    update();
}

namespace {
constexpr double kCompactPad = 4;   // P12-R10: a compact row's pad at each end
}

void SliderRow::set_compact(bool compact) {
    if (compact == compact_) return;
    compact_ = compact;
    if (editor_) finish_edit(false, false);
    update();
}

QRectF SliderRow::track_rect() const {
    const double left = compact_ ? kCompactPad : kPanelPad + kNameColumn + kNameGap, right = value_rect().left() - kBoxGap;
    return {left, 0, std::max(0.0, right - left), double(height())};
}

QRectF SliderRow::value_rect() const {
    const double right = width() - (compact_ ? kCompactPad : kBoxRight);
    return {right - kValueWidth, (height() - kValueHeight) / 2, kValueWidth, kValueHeight};
}

double SliderRow::track_t(double value) const { return c_.inverted ? 1 - slider_t(c_, value) : slider_t(c_, value); }

double SliderRow::track_value(double t) const { return slider_value(c_, c_.inverted ? 1 - t : t); }

QPointF SliderRow::point_at(double t) const {
    const QRectF r = track_rect();
    return {r.left() + kDot / 2 + std::clamp(t, 0.0, 1.0) * (r.width() - kDot), r.center().y()};
}

namespace {
// A WB band's colour a fraction f along it: its two ends mixed in sRGB, then style::colour (P9-R28: mixed first,
// converted once).
QColor band_colour(const uint32_t* b, double f) {
    uint32_t mixed = 0;
    for (const int shift : {16, 8, 0}) {
        const double x = (b[0] >> shift) & 255u, y = (b[1] >> shift) & 255u;
        mixed |= uint32_t(std::lround(x + (y - x) * f)) << shift;
    }
    return style::colour(mixed);
}
constexpr int kBandStops = 16;   // P9-R28: the bar drawn as 16 straight pieces (2 stops were 10 levels off, converted)
}  // namespace

// Linear in sRGB from the bar's left end to its right end (SpektraLab Theme.swift:194-201, Color.lerp; P9-R25: the
// Figma's gradient spans the whole bar), here at point_at(t).
QColor SliderRow::band_at(double t) const {
    const uint32_t* b = band(c_);
    if (!b) return style::colour(style::ui().track);
    const QRectF r = track_rect();
    return band_colour(b, r.width() > 0 ? (point_at(t).x() - r.left()) / r.width() : 0);
}

QFont SliderRow::name_font() const { return style::design_font(name().px, QFont::Light); }

// The value box's type (P9-R25): design_font(kPanelFont, Light). English is Martian Mono, one width for every glyph;
// Korean is Pretendard, whose own digits are proportional: its "tnum" feature makes them one width (SpektraLab's
// .monospacedDigit()), so a number does not shift as it changes.
QFont SliderRow::value_font() const {
    QFont f = style::design_font(kPanelFont, QFont::Light);
    if (language() == Lang::Ko) f.setFeature(QFont::Tag("tnum"), 1);
    return f;
}

// SpektraLab shrinks a long name to 0.7 of its size (ValueSlider.swift:67-68); OTARU steps down to the smallest type,
// then takes two lines, and elides only past that (P9-R25: from kPanelFont down to kSmallFont, in kNameColumn). P9-R25:
// a line fits when its ink does (QFontMetricsF::boundingRect): the Figma sized the column to "Print exposure", whose
// advance at kPanelFont tracked kDesignTracking % (76.05) passes the whole-px column (75, of the Figma's 75.33) by its
// side bearings, its ink (74.4) does not; right-aligned, its ink then starts at the column's left edge.
SliderRow::Name SliderRow::name() const {
    const QString text = qtr(label_);
    for (int px = kPanelFont; px >= kSmallFont; --px)
        if (QFontMetricsF(style::design_font(px, QFont::Light)).boundingRect(text).width() <= kNameColumn)
            return {px, {text}, false};
    const QFont f = style::design_font(kSmallFont, QFont::Light);
    QTextLayout layout(text, f);
    QTextOption wrap;
    wrap.setWrapMode(QTextOption::WordWrap);
    layout.setTextOption(wrap);
    QStringList lines;
    bool fits = true;
    layout.beginLayout();
    for (QTextLine l = layout.createLine(); l.isValid(); l = layout.createLine()) {
        l.setLineWidth(kNameColumn);
        fits = fits && l.naturalTextWidth() <= kNameColumn;
        lines << text.mid(l.textStart(), l.textLength()).trimmed();
    }
    layout.endLayout();
    if (fits && lines.size() <= 2) return {kSmallFont, lines, false};
    return {kSmallFont, {QFontMetricsF(f).elidedText(text, Qt::ElideRight, kNameColumn)}, true};
}

SliderRow::NameLayout SliderRow::name_layout() const {
    const Name n = name();
    return {n.px, int(n.lines.size()), n.elided};
}

// P9-R25: box_text's "K", the table's " K" without its space; no other unit is drawn in the box.
QString SliderRow::unit() const { return c_.unit == Str::UnitK ? qtr(Str::UnitK).trimmed() : QString(); }

// The value box less its pads and the unit's advance, widened by QLineEdit's own margins, so the typed number stands
// where the drawn one stood; the box's height, in whole logical px.
QRect SliderRow::editor_rect() const {
    const QRectF box = value_rect();
    const double unit_w = QFontMetricsF(value_font()).horizontalAdvance(unit());
    const int left = int(box.left()) + kBoxTextPad - kLineEditMargin;
    const int right = int(std::lround(box.right() - kBoxTextPad - unit_w)) + kLineEditMargin;
    const int top = int(std::floor(box.top()));
    return {left, top, right - left, int(std::ceil(box.bottom())) - top};
}

void SliderRow::change(double v, bool dragging, bool nudge) {
    set_value(v);
    if (on_value) on_value(v, dragging, nudge);
}

void SliderRow::drag_to(double t) {
    drag_->t = std::clamp(t, 0.0, 1.0);
    const double v = track_value(drag_->t);
    if (v == value_) return;
    drag_->changed = true;
    change(v, true, false);
}

void SliderRow::scrub_to(double x, bool shift) {
    if (shift != scrub_->shift) {   // re-anchor, so switching Shift never jumps
        scrub_->x0 = x;
        scrub_->v0 = value_;
        scrub_->shift = shift;
    }
    const int steps = scrub_steps(x - scrub_->x0, shift);
    const double v = steps ? key_step(c_, scrub_->v0, c_.inverted ? -steps : steps) : scrub_->v0;
    if (v == value_) return;
    scrub_->changed = true;
    change(v, true, false);
}

void SliderRow::update_cursor(const QPointF& pos) {
    if (isEnabled() && value_rect().contains(pos)) setCursor(Qt::SizeHorCursor);
    else unsetCursor();
}

void SliderRow::mousePressEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton) return QWidget::mousePressEvent(e);
    end_drag();   // a let-go never seen: that drag ends first
    const QPointF pos = e->position();
    if (value_rect().contains(pos)) {
        const bool was_open = editor_ != nullptr;
        if (std::exchange(selected_, false)) update();   // R97-1: a value box press is no name click (not left to the focus moving to the editor)
        begin_edit();
        press_opened_ = editor_ != nullptr;   // P8-R21: a double-click's second press closes it uncommitted
        if (!was_open && editor_) scrub_ = Scrub{pos.x(), value_, false, false, false};   // R96-2: this press may become a scrub
        return;
    }
    finish_edit(true, false);   // a press elsewhere on the row takes what was typed, as the focus leaving would
    const QRectF track = track_rect();
    if (!compact_ && pos.x() >= kPanelPad && pos.x() < kPanelPad + kNameColumn) {   // plan 22 R97-1: the name selects the row for + and -
        selected_ = true;
        setFocus(Qt::MouseFocusReason);
        update();
        return;
    }
    if (selected_) {   // the track or the box: this row is no longer the selected name
        selected_ = false;
        update();
    }
    if (pos.x() < track.left() || pos.x() > track.right()) return;   // a gap: nothing
    const double x = pos.x(), t = track_t(value_);
    drag_ = Drag{x, t, t, (e->modifiers() & Qt::ShiftModifier) != 0, false};
    if (std::abs(x - point_at(t).x()) > kJump) {   // off the dot: it jumps here, and this point stays the anchor
        drag_->t0 = std::clamp((x - track.left() - kDot / 2) / std::max(1.0, track.width() - kDot), 0.0, 1.0);
        drag_to(drag_->t0);
    }
    update();   // held: the dot grows
}

void SliderRow::mouseMoveEvent(QMouseEvent* e) {
    if (scrub_ && !scrub_->active && !editor_) scrub_.reset();   // the editor was closed from elsewhere: v0 is stale
    if (scrub_) {
        const double x = e->position().x();
        if (!scrub_->active) {
            if (std::abs(x - scrub_->x0) <= kScrubThreshold) return;
            finish_edit(false, false);   // R96-2: no commit
            scrub_->active = true;
            setFocus(Qt::MouseFocusReason);   // R96-5: the focus stays on this row
            update();                          // held: the dot grows
        }
        scrub_to(x, (e->modifiers() & Qt::ShiftModifier) != 0);
        return;
    }
    if (!drag_) {
        update_cursor(e->position());
        return QWidget::mouseMoveEvent(e);
    }
    const double x = e->position().x();
    const bool fine = (e->modifiers() & Qt::ShiftModifier) != 0;
    if (fine != drag_->fine) {   // re-anchor, so switching Shift never jumps
        drag_->x0 = x;
        drag_->t0 = drag_->t;
        drag_->fine = fine;
    }
    drag_to(drag_->t0 + (fine ? 0.1 : 1.0) * (x - drag_->x0) / std::max(1.0, track_rect().width() - kDot));
}

void SliderRow::mouseReleaseEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton || !(drag_ || scrub_)) return QWidget::mouseReleaseEvent(e);
    end_drag();
    update_cursor(e->position());
}

void SliderRow::end_drag() {
    if (scrub_) {   // plan 22 R96: a value box press, past the threshold or not
        const bool changed = scrub_->changed;
        scrub_.reset();
        update();
        if (changed) change(value_, false, false);
    }
    if (!drag_) return;
    const bool changed = drag_->changed;
    drag_.reset();
    update();
    if (changed) change(value_, false, false);
}

bool SliderRow::event(QEvent* e) {
    if (e->type() == QEvent::WindowDeactivate) end_drag();   // QWidget::event hands it down from the window
    if (e->type() == QEvent::Leave && !scrub_) unsetCursor();   // R96-4
    return QWidget::event(e);
}

void SliderRow::changeEvent(QEvent* e) {
    QWidget::changeEvent(e);
    if (e->type() == QEvent::EnabledChange && !isEnabled()) {
        selected_ = false;
        unsetCursor();
        end_drag();
        finish_edit(false, false);
    }
}

void SliderRow::hideEvent(QHideEvent* e) {
    QWidget::hideEvent(e);
    selected_ = false;
    end_drag();
    finish_edit(true, false);
}

void SliderRow::mouseDoubleClickEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton) return QWidget::mouseDoubleClickEvent(e);
    if (value_rect().contains(e->position())) finish_edit(false, true);   // P8-R21: its first press's editor
    if (on_reset) on_reset();
}

void SliderRow::focusOutEvent(QFocusEvent* e) {
    QWidget::focusOutEvent(e);
    if (selected_ && e->reason() != Qt::PopupFocusReason) {   // plan 22 R97-5
        selected_ = false;
        update();
    }
}

void SliderRow::keyPressEvent(QKeyEvent* e) {
    if (selected_ && e->key() == Qt::Key_Escape) {   // R97-5: Esc lets go of the name (only reaches the row outside crop mode and Guided tool)
        selected_ = false;
        update();
        e->accept();
        return;
    }
    int steps = 0;
    // R97-3: + and - move the selected row; with Ctrl, Alt or Meta they are left to shortcuts (a Ctrl+= zoom, say)
    if (selected_ && !drag_ && !scrub_ && !editor_ && !(e->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier)))
        steps = nudge_steps(e->key(), (e->modifiers() & Qt::KeypadModifier) != 0, (e->modifiers() & Qt::ShiftModifier) != 0);
    if (steps) {
        const double v = key_step(c_, value_, c_.inverted ? -steps : steps);
        if (v != value_) change(v, false, true);   // R97-4: the same line as Up and Down
        return;
    }
    switch (e->key()) {
        case Qt::Key_Up: steps = 1; break;
        case Qt::Key_Down: steps = -1; break;
        case Qt::Key_PageUp: steps = 10; break;
        case Qt::Key_PageDown: steps = -10; break;
        default: return QWidget::keyPressEvent(e);
    }
    if (held()) return;   // M1: while pressed the mouse decides; no step in the middle of a drag (P7-R10)
    const double v = key_step(c_, value_, c_.inverted ? -steps : steps);   // P16b-R23: Up is to the right
    if (v != value_) change(v, false, true);
}

void SliderRow::begin_edit() {
    if (!isEnabled()) return;
    if (!editor_) {
        editor_ = new QLineEdit(this);
        editor_->setFrame(false);
        editor_->setContextMenuPolicy(Qt::NoContextMenu);   // a popup would take the focus from it
        editor_->setFont(value_font());
        // P9-R25: no fill of its own (the box shows through it), its number in the box's value colour
        QPalette pal = editor_->palette();
        pal.setColor(QPalette::Base, Qt::transparent);
        pal.setColor(QPalette::Text, style::colour(style::ui().value));
        editor_->setPalette(pal);
        editor_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        editor_->setText(QString::fromStdWString(box_text(c_, value_)).chopped(unit().size()));   // the number
        editor_->setGeometry(editor_rect());
        editor_->installEventFilter(this);
        editor_->show();
        update();   // the box now draws the unit alone
    }
    editor_->setFocus(Qt::MouseFocusReason);
    if (editor_) editor_->selectAll();   // another row's box, committing on that focus change, may have closed this one
}

void SliderRow::commit_edit() {
    if (editor_) finish_edit(true, editor_->hasFocus());
}

void SliderRow::resizeEvent(QResizeEvent*) {
    if (editor_) editor_->setGeometry(editor_rect());
}

bool SliderRow::eventFilter(QObject* o, QEvent* e) {
    if (o == editor_ && (e->type() == QEvent::MouseButtonPress || e->type() == QEvent::KeyPress))
        press_opened_ = false;   // P8-R21: from here a double-click in it is the line edit's own
    if (o == editor_ && e->type() == QEvent::MouseButtonDblClick && press_opened_ &&
        static_cast<QMouseEvent*>(e)->button() == Qt::LeftButton) {   // P8-R21: over the number
        finish_edit(false, true);
        if (on_reset) on_reset();
        return true;
    }
    if (o == editor_ && e->type() == QEvent::KeyPress) {
        auto* k = static_cast<QKeyEvent*>(e);
        switch (k->key()) {
            case Qt::Key_Return:
            case Qt::Key_Enter:
            case Qt::Key_Escape:
                finish_edit(k->key() != Qt::Key_Escape, true);
                return true;
            case Qt::Key_Up:
            case Qt::Key_Down:
            case Qt::Key_PageUp:
            case Qt::Key_PageDown:   // what was typed first, then the key steps from it as on the row
                finish_edit(true, true);
                keyPressEvent(k);
                return true;
            default: break;
        }
    }
    if (o == editor_ && e->type() == QEvent::FocusOut &&
        static_cast<QFocusEvent*>(e)->reason() != Qt::PopupFocusReason)
        finish_edit(true, false);
    return QWidget::eventFilter(o, e);
}

void SliderRow::finish_edit(bool commit, bool keep_focus) {
    QLineEdit* ed = std::exchange(editor_, nullptr);
    press_opened_ = false;
    if (!ed) return;
    const QString typed = ed->text();
    const bool edited = ed->isModified();   // the number shown is the value rounded to the step: untouched, no commit
    ed->removeEventFilter(this);
    if (keep_focus) setFocus(Qt::OtherFocusReason);   // before it goes: the keys stay with this row
    ed->hide();
    ed->deleteLater();   // it may be in the middle of its own event
    update();
    if (!commit || !edited || !isEnabled()) return;   // disabled: the WB rows while another photo opens
    const std::optional<double> x = parse(typed, c_.unit ? qtr(*c_.unit) : QString());
    if (!x) return;   // no number: the value shows again
    const double v = typed_value(c_, *x / c_.shown);   // the number typed is shown times the value (the border's %); clamped, on the step grid; K for a mired control; past the track (P11-R23)
    if (v != value_) change(v, false, false);
}

void SliderRow::paintEvent(QPaintEvent*) {
    QPainter p(this);
    const theme::Colours& u = style::ui();
    const bool on = isEnabled();
    if (!on) p.setOpacity(kDisabledOpacity);   // the whole row
    const double px = 1 / p.deviceTransform().m11();   // one device px

    // The name and its small line, right-aligned in their column, centred together (P9-R25: the name in name, the
    // small line in dim, design_font Light).
    const Name n = compact_ ? Name{kPanelFont, {}, false} : name();   // a compact row has no name
    const QFont name_font = style::design_font(n.px, QFont::Light),
                sub_font = style::design_font(kSmallFont, QFont::Light);
    const QFontMetricsF nm(name_font), sm(sub_font);
    double y = (height() - n.lines.size() * nm.height() - (sub_.isEmpty() ? 0 : sm.height())) / 2;
    p.setFont(name_font);
    p.setPen(style::colour(selected_ && on ? u.text : u.name));   // plan 22 R97-2; u.text: in Dark Gray name and value are the same grey (task 6 design check)
    for (const QString& line : n.lines) {
        p.drawText(QRectF(kPanelPad, y, kNameColumn, nm.height()), Qt::AlignRight | Qt::AlignVCenter, line);
        y += nm.height();
    }
    if (!sub_.isEmpty() && !compact_) {
        p.setFont(sub_font);
        p.setPen(style::colour(u.dim));
        p.drawText(QRectF(kPanelPad, y, kNameColumn, sm.height()), Qt::AlignRight | Qt::AlignVCenter,
                   sm.elidedText(sub_, Qt::ElideRight, kNameColumn));
    }

    // The track: the bar, the rest mark under the dot, the dot.
    const QRectF track = track_rect();
    const double cy = track.center().y();
    const QRectF bar = style::snapped(p, QRectF(track.left(), cy - kTrackBar / 2, track.width(), kTrackBar));
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    if (const uint32_t* b = band(c_)) {   // from the bar's left end to its right end (P9-R25)
        QLinearGradient g(bar.left(), 0, bar.right(), 0);
        for (int i = 0; i <= kBandStops; ++i) {
            const double f = double(i) / kBandStops;
            g.setColorAt(f, band_colour(b, f));
        }
        p.setBrush(g);
    } else {
        p.setBrush(style::colour(u.track));
    }
    p.drawRoundedRect(bar, kTrackRadius, kTrackRadius);
    const double s = held() ? kThumbHeld : 1;
    const QPointF c = point_at(track_t(value_));
    const QRectF dot(c.x() - kDot * s / 2, cy - kDot * s / 2, kDot * s, kDot * s);
    p.save();
    if (on) {   // the dot covers the mark, its hole too (the white thumb did before P9-R25): the bar shows there
        QPainterPath outside;
        outside.addRect(rect());
        outside.addEllipse(dot);
        p.setClipPath(outside);
    }
    const double rest_x = point_at(track_t(rest_)).x();
    p.fillRect(style::snapped(p, QRectF(rest_x - px / 2, cy - kDot / 2, px, kDot)),
               style::colour(mark_grey(style::current_theme()), kRestAlpha));   // not text (P8-R36 fix round 1)
    p.restore();
    if (on) {
        QPainterPath ring;   // odd-even: the hole is empty
        ring.addEllipse(dot);
        ring.addEllipse(c, kDotHole * s / 2, kDotHole * s / 2);
        p.fillPath(ring, style::colour(u.dot));
    }

    // The value box: value_box inside an edge of one device px, value_edge, or selectionFrame while the keys come here.
    const QRectF box = style::snapped(p, value_rect());
    p.setBrush(style::colour(on && (hasFocus() || editor_) ? u.selection_frame : u.value_edge));
    p.drawRoundedRect(box, kValueRadius, kValueRadius);
    p.setBrush(style::colour(u.value_box));
    p.drawRoundedRect(box.adjusted(px, px, -px, -px), kValueRadius - px, kValueRadius - px);
    p.setFont(value_font());
    p.setPen(style::colour(u.value));
    const QString text = !on ? qtr(Str::NoValue) : editor_ ? unit() : QString::fromStdWString(box_text(c_, value_));
    p.drawText(value_rect().adjusted(kBoxTextPad, 0, -kBoxTextPad, 0), Qt::AlignRight | Qt::AlignVCenter, text);
}

}  // namespace otaru::app
