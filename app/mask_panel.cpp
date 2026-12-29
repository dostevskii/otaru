#include "app/mask_panel.hpp"

#include <QAction>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

#include "app/color_wheel.hpp"
#include "app/curve_editor.hpp"
#include "app/grading_panel.hpp"
#include "app/hsl_panel.hpp"
#include "app/qtr.hpp"
#include "app/slider_row.hpp"
#include "app/style.hpp"
#include "app/theme.hpp"
#include "app/widgets.hpp"

namespace otaru::app {

using namespace theme;

namespace {

constexpr int kSide = kRowPillInset + 9;   // a row's content from the left (the pill's inset and the text's 9 inside it)
constexpr int kIcon = 18;                  // an icon's press box
constexpr int kPartIndent = 14;            // a part row's extra indent
constexpr double kBox = 12;                // the Invert box

Str kind_str(PartKind k) { return k == PartKind::brush ? Str::MaskBrush : k == PartKind::linear ? Str::MaskLinear : Str::MaskRadial; }

// The History key of a control of the block: "contrast" for "edit_contrast", "amount" for "mask_amount", "moire" for "mask_moire", "exposure"
// for "mask_exposure"
std::string key_of(std::string_view id) {
    if (id == "mask_exposure") return "exposure";
    return id == "mask_amount" ? std::string("amount") : id == "mask_moire" ? std::string("moire") : std::string(id.substr(id.starts_with("edit_") ? 5 : 0));
}

// A mask's values in the places the global controls read them (get_value, set_value, get_wheel and set_wheel take a RenderSettings)
RenderSettings own_of(const Mask& m) {
    RenderSettings t;
    t.edit = m.edit;
    t.tone_curve = m.tone_curve;
    return t;
}

}  // namespace

int next_mask_id(const std::vector<Mask>& masks) {
    int id = 0;
    for (const Mask& m : masks) id = std::max(id, m.id);
    return id + 1;
}

int next_part_id(const std::vector<Mask>& masks) {
    int id = 0;
    for (const Mask& m : masks)
        for (const MaskPart& p : m.parts) id = std::max(id, p.id);
    return id + 1;
}

// ---- the list ----------------------------------------------------------------------------------------------------------

MaskList::MaskList(QWidget* parent) : QWidget(parent) {
    setMouseTracking(true);
    setFixedHeight(kRowHeight);
}

void MaskList::set_rows(const std::vector<Mask>& masks, int selected_mask, int selected_part) {
    masks_ = masks;
    selected_mask_ = selected_mask;
    selected_part_ = selected_part;
    rows_.clear();
    for (const Mask& m : masks) {
        rows_.push_back({false, m.id, 0});
        if (m.id != selected_mask) continue;
        for (const MaskPart& p : m.parts) rows_.push_back({true, m.id, p.id});
    }
    setFixedHeight(int(std::max<size_t>(rows_.size(), 1)) * kRowHeight);   // an empty list is one row: "No masks"
    if (hover_ >= 0 && std::none_of(masks.begin(), masks.end(), [&](const Mask& m) { return m.id == hover_; })) set_hover(-1);
    update();
}

QRectF MaskList::row_rect(size_t i) const { return {0, double(i) * kRowHeight, double(width()), double(kRowHeight)}; }

QRectF MaskList::eye_rect(size_t i) const {
    const QRectF r = row_rect(i);
    return {double(kSide), r.center().y() - kIcon / 2.0, double(kIcon), double(kIcon)};
}

QRectF MaskList::more_rect(size_t i) const {
    const QRectF r = row_rect(i);
    return {width() - double(kSide) - kIcon, r.center().y() - kIcon / 2.0, double(kIcon), double(kIcon)};
}

QRectF MaskList::invert_rect(size_t i) const {
    const QRectF r = row_rect(i);
    const QFontMetricsF m(style::font(kRowFont));
    const double w = kBox + 6 + m.horizontalAdvance(qtr(Str::MaskInvert));
    return {more_rect(i).left() - 8 - w, r.center().y() - kIcon / 2.0, w, double(kIcon)};
}

int MaskList::row_at_y(double y) const {
    const double k = std::floor(y / kRowHeight);
    return k < 0 || k >= double(rows_.size()) ? -1 : int(k);
}

void MaskList::paintEvent(QPaintEvent* e) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const theme::Colours& u = style::ui();
    const QFont f = style::font(kRowFont);
    const QFontMetricsF fm(f);
    p.setFont(f);
    if (rows_.empty()) {
        p.setPen(style::colour(u.dim));
        p.drawText(QPointF(kRowIndent, kRowHeight / 2.0 + fm.capHeight() / 2), qtr(Str::MaskNone));
        return;
    }
    for (size_t k = 0; k < rows_.size(); ++k) {
        const QRectF r = row_rect(k);
        if (!r.intersects(e->rect())) continue;
        const Row& row = rows_[k];
        const auto mask_it = std::find_if(masks_.begin(), masks_.end(), [&](const Mask& m) { return m.id == row.mask; });
        if (mask_it == masks_.end()) continue;
        const size_t position = size_t(mask_it - masks_.begin());
        const double base = r.center().y() + fm.capHeight() / 2;
        if (!row.part) {
            const bool sel = row.mask == selected_mask_;
            uint32_t ink = sel ? u.on_selection : row.mask == hover_ ? u.text : u.secondary_text;
            if (sel) {
                p.setPen(Qt::NoPen);
                p.setBrush(style::colour(u.selection));
                p.drawRoundedRect(style::snapped(p, r.adjusted(kRowPillInset, 0, -kRowPillInset, 0)), kRowPillRadius, kRowPillRadius);
            }
            const QColor c = style::colour(ink);
            // the eye: an almond and its pupil; hidden: dim, struck through
            const QRectF eye = eye_rect(k);
            const QColor ec = mask_it->show ? c : style::colour(sel ? u.on_selection : u.dim, sel ? 0.5 : 1.0);
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(ec, 1.2));
            const QPointF mid = eye.center();
            QPainterPath almond(QPointF(mid.x() - 7, mid.y()));
            almond.quadTo(mid.x(), mid.y() - 9, mid.x() + 7, mid.y());
            almond.quadTo(mid.x(), mid.y() + 9, mid.x() - 7, mid.y());
            p.drawPath(almond);
            p.setBrush(ec);
            p.drawEllipse(mid, 2.1, 2.1);
            if (!mask_it->show) {
                p.setPen(QPen(ec, 1.3, Qt::SolidLine, Qt::RoundCap));
                p.drawLine(QPointF(mid.x() - 6, mid.y() + 6), QPointF(mid.x() + 6, mid.y() - 6));
            }
            p.setPen(c);
            const double nx = eye.right() + 8;
            p.drawText(QPointF(nx, base), fm.elidedText(QString::fromStdWString(mask_display_name(*mask_it, position)), Qt::ElideRight,
                                                        more_rect(k).left() - nx - 4));
            p.setPen(Qt::NoPen);
            p.setBrush(c);
            const QPointF mc = more_rect(k).center();
            for (const double dx : {-5.0, 0.0, 5.0}) p.drawEllipse(QPointF(mc.x() + dx, mc.y()), 1.4, 1.4);
            continue;
        }
        const MaskPart* part = nullptr;
        for (const MaskPart& q : mask_it->parts)
            if (q.id == row.id) part = &q;
        if (!part) continue;
        if (part->id == selected_part_) {
            p.setPen(Qt::NoPen);
            p.setBrush(style::colour(u.control));
            p.drawRoundedRect(style::snapped(p, r.adjusted(kRowPillInset, 1, -kRowPillInset, -1)), kRowPillRadius, kRowPillRadius);
        }
        const QColor c = style::colour(u.secondary_text), dim = style::colour(u.dim);
        // the join sign: + - or the intersection arch
        const double sx = kSide + kPartIndent + 5, sy = r.center().y();
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(c, 1.3, Qt::SolidLine, Qt::RoundCap));
        if (part->join == Join::add) {
            p.drawLine(QPointF(sx - 4, sy), QPointF(sx + 4, sy));
            p.drawLine(QPointF(sx, sy - 4), QPointF(sx, sy + 4));
        } else if (part->join == Join::subtract) {
            p.drawLine(QPointF(sx - 4, sy), QPointF(sx + 4, sy));
        } else {
            QPainterPath arch(QPointF(sx - 4, sy + 4));
            arch.lineTo(sx - 4, sy - 1);
            arch.arcTo(QRectF(sx - 4, sy - 5, 8, 8), 180, -180);
            arch.lineTo(sx + 4, sy + 4);
            p.drawPath(arch);
        }
        p.setPen(c);
        p.drawText(QPointF(sx + 14, base), QString(qtr(kind_str(part->kind))));
        // Invert: a box, ticked when on
        const QRectF inv = invert_rect(k);
        const QRectF box(inv.left(), r.center().y() - kBox / 2, kBox, kBox);
        p.setPen(QPen(part->invert ? c : dim, 1.2));
        p.setBrush(part->invert ? c : Qt::NoBrush);
        p.drawRoundedRect(box, 3, 3);
        if (part->invert) {
            p.setPen(QPen(style::colour(u.panel), 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawPolyline(QPolygonF({QPointF(box.left() + 2.8, box.center().y()), QPointF(box.left() + 5.2, box.bottom() - 3), QPointF(box.right() - 2.6, box.top() + 3)}));
        }
        p.setPen(part->invert ? c : dim);
        p.drawText(QPointF(box.right() + 6, base), qtr(Str::MaskInvert));
        // the x
        const QPointF xc = more_rect(k).center();
        p.setPen(QPen(dim, 1.3, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(QPointF(xc.x() - 4, xc.y() - 4), QPointF(xc.x() + 4, xc.y() + 4));
        p.drawLine(QPointF(xc.x() - 4, xc.y() + 4), QPointF(xc.x() + 4, xc.y() - 4));
    }
}

void MaskList::mousePressEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton) return;
    const int k = row_at_y(e->position().y());
    if (k < 0) return;
    const Row& row = rows_[size_t(k)];
    const QPointF at = e->position();
    if (!row.part) {
        if (eye_rect(size_t(k)).contains(at)) { if (on_eye) on_eye(row.mask); }
        else if (more_rect(size_t(k)).contains(at)) { if (on_more) on_more(row.mask, e->globalPosition().toPoint()); }
        else if (on_select) on_select(row.mask);
        return;
    }
    if (more_rect(size_t(k)).contains(at)) { if (on_remove) on_remove(row.mask, row.id); }
    else if (invert_rect(size_t(k)).adjusted(-3, 0, 3, 0).contains(at)) { if (on_invert) on_invert(row.mask, row.id); }
    else if (on_select_part) on_select_part(row.mask, row.id);
}

void MaskList::mouseDoubleClickEvent(QMouseEvent* e) {
    const int k = row_at_y(e->position().y());
    if (e->button() != Qt::LeftButton || k < 0 || rows_[size_t(k)].part) return QWidget::mouseDoubleClickEvent(e);
    const QPointF at = e->position();
    if (!eye_rect(size_t(k)).contains(at) && !more_rect(size_t(k)).contains(at) && on_rename) on_rename(rows_[size_t(k)].mask);
}

void MaskList::set_hover(int mask) {
    if (mask == hover_) return;
    hover_ = mask;
    update();
    if (on_hover) on_hover(mask);
}

void MaskList::mouseMoveEvent(QMouseEvent* e) {
    const int k = row_at_y(e->position().y());
    set_hover(k < 0 ? -1 : rows_[size_t(k)].mask);
}

void MaskList::leaveEvent(QEvent*) { set_hover(-1); }

// ---- the panel ---------------------------------------------------------------------------------------------------------

MaskPanel::MaskPanel(QWidget* parent) : QWidget(parent) {
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);
    head_ = new SectionHeader(Str::MasksHead, this, true);
    outer->addWidget(head_);
    auto* body = new QWidget(this);
    head_->folds(body);
    outer->addWidget(body);
    auto* col = new QVBoxLayout(body);
    col->setContentsMargins(0, kBodyTop, 0, kBodyBottom / 2);
    col->setSpacing(kBodyTop);
    list_ = new MaskList(body);
    col->addWidget(list_);
    auto* line = new QWidget(body);
    line->setFixedHeight(kChipRow);
    auto* chips = new QHBoxLayout(line);
    chips->setContentsMargins(kPanelPad, 0, kPanelPad, 0);
    chips->setSpacing(kChipGap / 2);
    for (size_t i = 0; i < buttons_.size(); ++i) {
        buttons_[i] = new Chip(line);
        chips->addWidget(buttons_[i], 0, Qt::AlignLeft | Qt::AlignVCenter);
        connect(buttons_[i], &QToolButton::clicked, this, [this, i] { popup(int(i)); });
    }
    chips->addStretch(1);
    col->addWidget(line);
    // plan 24 task 11: the brush block (A | B | Erase, then the chosen set's four rows); changes go to on_brush only
    brush_host_ = new QWidget(body);
    auto* brush_box = new QVBoxLayout(brush_host_);
    brush_box->setContentsMargins(0, 0, 0, 0);
    brush_box->setSpacing(0);
    auto* brush_line = new QWidget(brush_host_);
    brush_line->setFixedHeight(kChipRow);
    auto* brush_chips = new QHBoxLayout(brush_line);
    brush_chips->setContentsMargins(kPanelPad, 0, kPanelPad, 0);
    brush_chips->setSpacing(kChipGap / 2);
    for (size_t i = 0; i < brush_chips_.size(); ++i) {
        brush_chips_[i] = new Chip(brush_line);
        brush_chips->addWidget(brush_chips_[i], 0, Qt::AlignLeft | Qt::AlignVCenter);
        connect(brush_chips_[i], &QToolButton::clicked, this, [this, i] {
            brush_.use = BrushUse(i);
            show_brush();
            if (on_brush) on_brush(brush_, false);
        });
    }
    brush_chips->addStretch(1);
    brush_box->addWidget(brush_line);
    for (size_t i = 0; i < brush_rows_.size(); ++i) {
        const Control& c = brush_controls()[i];
        auto* row = new SliderRow(c, brush_host_);
        const auto set = [this, i](double v, bool dragging) {
            BrushSet& b = brush_.set(brush_.use);
            double* const field[4] = {&b.size, &b.feather, &b.flow, &b.density};
            *field[i] = v;
            b = b.clamped();
            if (on_brush) on_brush(brush_, dragging);
        };
        row->on_value = [set](double v, bool dragging, bool) { set(v, dragging); };
        row->on_reset = [this, set, &c] {
            set(c.def, false);
            show_brush();
        };
        brush_rows_[i] = row;
        brush_box->addWidget(row);
    }
    col->addWidget(brush_host_);
    feather_host_ = new QWidget(body);
    auto* feather_box = new QVBoxLayout(feather_host_);
    feather_box->setContentsMargins(0, 0, 0, 0);
    feather_box->addWidget(make_feather(feather_host_));
    col->addWidget(feather_host_);
    auto* sw_line = new QWidget(body);
    sw_line->setFixedHeight(kChipRow);
    auto* sw_box = new QHBoxLayout(sw_line);
    sw_box->setContentsMargins(kPanelPad, 0, kPanelPad, 0);
    overlay_switch_ = new Switch(true, sw_line);
    sw_box->addWidget(overlay_switch_, 0, Qt::AlignLeft | Qt::AlignVCenter);
    sw_box->addStretch(1);
    col->addWidget(sw_line);
    connect(overlay_switch_, &QCheckBox::clicked, this, [this](bool on) {
        overlay_on_ = on;
        if (on_overlay) on_overlay(on);
    });
    adjust_host_ = new QWidget(body);
    adjust_ = new QVBoxLayout(adjust_host_);
    adjust_->setContentsMargins(0, 0, 0, 0);
    adjust_->setSpacing(0);
    col->addWidget(adjust_host_);
    build_adjust();
    done_ = new QAction(this);
    done_button_ = new WideButton(done_, body);
    auto* done_line = new QWidget(body);
    auto* done_box = new QHBoxLayout(done_line);
    done_box->setContentsMargins(kPanelPad, 0, kPanelPad, 0);
    done_box->addWidget(done_button_);
    col->addWidget(done_line);

    list_->on_select = [this](int m) { select_mask(m); };
    list_->on_select_part = [this](int m, int p) { select_part(m, p); };
    list_->on_eye = [this](int m) { toggle_show(m); };
    list_->on_more = [this](int m, const QPoint& at) {
        select_mask(m);
        QMenu menu(this);
        QAction* rename = menu.addAction(qtr(Str::MaskRename));
        QAction* dup = menu.addAction(qtr(Str::MaskDuplicate));
        QAction* del = menu.addAction(qtr(Str::MaskDelete));
        dup->setEnabled(can_new());
        QAction* got = menu.exec(at);
        if (got == rename) begin_rename(m);
        else if (got == dup) duplicate_mask(m);
        else if (got == del) delete_mask(m);
    };
    list_->on_rename = [this](int m) { begin_rename(m); };
    list_->on_invert = [this](int m, int p) { invert_part(m, p); };
    list_->on_remove = [this](int m, int p) { delete_part(m, p); };
    list_->on_hover = [this](int m) {
        if (on_hover) on_hover(m);
    };
    retranslate();
    refresh();
    show_brush();
}

int MaskPanel::index_of(int mask) const {
    for (size_t i = 0; i < s_.masks.size(); ++i)
        if (s_.masks[i].id == mask) return int(i);
    return -1;
}

// ---- the selected mask's adjustments (task 9) -------------------------------------------------------------------------------

QVBoxLayout* MaskPanel::add_section(Str title, SectionHeader*& head) {
    adjust_->addWidget(new Rule(adjust_host_));
    head = new SectionHeader(title, adjust_host_, true);
    auto* section = new QWidget(adjust_host_);
    auto* rows = new QVBoxLayout(section);
    rows->setContentsMargins(0, kBodyTop, 0, kBodyBottom);
    rows->setSpacing(0);
    head->folds(section);
    folds_.push_back(head);
    adjust_->addWidget(head);
    adjust_->addWidget(section);
    return rows;
}

SliderRow* MaskPanel::make_slider(const Control& c, QWidget* parent) {
    auto* row = new SliderRow(c, parent);
    const auto set = [this, &c](double v, bool dragging, bool nudge, bool always) {
        edit_mask(key_of(c.id), dragging, nudge, always, [&](Mask& m) {
            if (c.id == "mask_amount") {
                m.amount = std::clamp(v, c.min, c.max);
                return;
            }
            if (c.id == "mask_moire") {
                m.moire = int(std::lround(std::clamp(v, c.min, c.max)));
                return;
            }
            if (c.id == "mask_exposure") {
                m.exposure_ev = std::clamp(v, c.min, c.max);
                return;
            }
            RenderSettings t = own_of(m);
            set_value(t, c.id, v, kDaylightXy);
            m.edit = t.edit;
        });
    };
    row->on_value = [set](double v, bool dragging, bool nudge) { set(v, dragging, nudge, true); };
    row->on_reset = [set, &c] { set(c.def, false, false, false); };   // a double-click on the value box: back to the default
    sliders_.push_back(row);
    return row;
}

MaskPart* MaskPanel::selected_part_of(RenderSettings& s) const {
    for (Mask& m : s.masks)
        if (m.id == mask_)
            for (MaskPart& p : m.parts)
                if (p.id == part_) return &p;
    return nullptr;
}

// The radial Feather row: the selected part's feather, the step "mask_move". A let-go reports the drag's last frame as it is (settings equal to the
// panel's: the owner makes the step), so a value change always reports; a double-click reset reports only a change.
SliderRow* MaskPanel::make_feather(QWidget* parent) {
    const Control& c = mask_feather_control();
    auto* row = new SliderRow(c, parent);
    const auto set = [this](double v, bool dragging, bool nudge, bool always) {
        RenderSettings next = s_;
        MaskPart* p = selected_part_of(next);
        if (!p || p->kind != PartKind::radial) return;
        const double f = std::clamp(v, 0.0, 100.0) / 100;
        if (!always && p->feather == f) return;
        p->feather = f;
        if (on_change) on_change(next, "mask_move", dragging, nudge);
    };
    row->on_value = [set](double v, bool dragging, bool nudge) { set(v, dragging, nudge, true); };
    row->on_reset = [set, &c] { set(c.def, false, false, false); };
    sliders_.push_back(row);
    feather_ = row;
    return row;
}

void MaskPanel::build_adjust() {
    adjust_->addWidget(new Rule(adjust_host_));
    adjust_head_ = new SectionHeader(Str::MaskNumbered, adjust_host_, true);
    reset_ = new ResetButton(adjust_head_);
    adjust_head_->set_reset(reset_);
    connect(reset_, &QToolButton::clicked, this, [this] { reset_adjust(); });
    adjust_->addWidget(adjust_head_);
    auto* amount = new QWidget(adjust_host_);
    auto* amount_rows = new QVBoxLayout(amount);
    amount_rows->setContentsMargins(0, kBodyTop, 0, kBodyTop);
    amount_rows->setSpacing(0);
    amount_rows->addWidget(make_slider(mask_amount_control(), amount));
    amount_rows->addWidget(make_slider(mask_exposure_control(), amount));   // plan 29 task 5b: first after Amount, Lightroom's mask Exposure place
    adjust_->addWidget(amount);
    for (const Section& sec : panel_sections()) {
        if (sec.title != Str::SecBasic && sec.title != Str::SecToneCurve && sec.title != Str::SecColorMixer && sec.title != Str::SecColorGrading) continue;
        SectionHeader* head = nullptr;
        QVBoxLayout* rows = add_section(sec.title, head);
        QWidget* body = rows->parentWidget();
        for (const Control& c : sec.controls) {
            if (sec.title == Str::SecBasic) {
                if (c.id != "scene_dehaze") rows->addWidget(make_slider(c, body));   // Dehaze is before the film: no mask has it
            } else if (sec.title == Str::SecToneCurve) {
                curve_ = new CurveEditor(false, body);
                rows->addWidget(curve_);
                head->set_switch(curve_->reset_button());
                curve_->on_change = [this](const CurveSet& set, std::string_view id, bool dragging, bool nudge) {
                    edit_mask(std::string(id), dragging, nudge, true, [&](Mask& m) { m.tone_curve = set; });
                };
            } else if (sec.title == Str::SecColorMixer) {   // the 24 rows, eight to a tab; no Point Color block
                if (!hsl_) {
                    hsl_ = new HslPanel(body);
                    rows->addWidget(hsl_);
                }
                const int i = int(&c - sec.controls.data());
                hsl_->add_row(i / 8, i % 8, make_slider(c, hsl_));
            } else if (const int w = grade_wheel_index(c.id); w >= 0) {
                if (!grading_) {
                    grading_ = new GradingPanel(body);
                    rows->addWidget(grading_);
                }
                if (c.type == ControlType::Wheels) {
                    auto* wheel = new ColorWheel(grading_);
                    wheel->on_change = [this, &c](const GradeWheel& g, bool dragging, bool merge) {
                        edit_mask(key_of(c.id), dragging, merge, true, [&](Mask& m) {
                            RenderSettings t = own_of(m);
                            set_wheel(t, c.id, g);
                            m.edit = t.edit;
                        });
                    };
                    grading_->add_wheel(w, wheel);
                    wheels_.push_back({&c, wheel});
                } else {
                    grading_->add_luminance(w, make_slider(c, grading_));
                }
            } else {
                rows->addWidget(make_slider(c, body));   // Blending, Balance
            }
        }
    }
    SectionHeader* detail = nullptr;   // plan 25b task 4 (P25b-R12): Detail, after Color Grading, holds the one row Moire
    QVBoxLayout* detail_rows = add_section(Str::SecDetail, detail);
    detail_rows->addWidget(make_slider(mask_moire_control(), detail_rows->parentWidget()));
}

void MaskPanel::edit_mask(const std::string& key, bool dragging, bool nudge, bool always, const std::function<void(Mask&)>& f) {
    const int i = index_of(mask_);
    if (i < 0) return;
    RenderSettings next = s_;
    f(next.masks[size_t(i)]);
    if (!always && next.masks[size_t(i)] == s_.masks[size_t(i)]) return;
    if (on_change) on_change(next, "mask_edit_" + key + "#" + std::to_string(mask_), dragging, nudge);
}

void MaskPanel::reset_adjust() {
    const int i = index_of(mask_);
    if (i < 0) return;
    RenderSettings next = s_;
    next.masks[size_t(i)].edit = EditLayer{};
    next.masks[size_t(i)].tone_curve = CurveSet{};
    next.masks[size_t(i)].amount = 100;
    next.masks[size_t(i)].moire = 0;
    next.masks[size_t(i)].exposure_ev = 0;
    change(next, "mask_reset#" + std::to_string(mask_));
}

void MaskPanel::show_adjust() {
    const int i = index_of(mask_);
    adjust_host_->setHidden(i < 0);
    if (i < 0) return;
    const Mask& m = s_.masks[size_t(i)];
    const RenderSettings own = own_of(m);
    adjust_head_->set_title_text(adjust_title());
    reset_->setEnabled(!(m.edit == EditLayer{}) || !(m.tone_curve == CurveSet{}) || m.amount != 100 || m.moire != 0 || m.exposure_ev != 0);
    for (SliderRow* r : sliders_)
        if (r != feather_) {
            const std::string_view id = r->control().id;
            r->set_value(id == "mask_amount" ? m.amount : id == "mask_moire" ? m.moire : id == "mask_exposure" ? m.exposure_ev : get_value(own, id, kDaylightXy));
        }
    for (const auto& [c, wheel] : wheels_) wheel->set_wheel(get_wheel(own, c->id));
    if (curve_->curves() != m.tone_curve) curve_->set_curves(m.tone_curve);   // a held point keeps its press
}

SliderRow* MaskPanel::slider(std::string_view control_id) const {
    for (SliderRow* r : sliders_)
        if (r->control().id == control_id) return r;
    return nullptr;
}

ColorWheel* MaskPanel::wheel(std::string_view control_id) const {
    for (const auto& [c, w] : wheels_)
        if (c->id == control_id) return w;
    return nullptr;
}

QString MaskPanel::adjust_title() const {
    const int i = index_of(mask_);
    return i < 0 ? QString() : QString::fromStdWString(mask_display_name(s_.masks[size_t(i)], size_t(i)));
}

bool MaskPanel::dragging(bool for_overlay) const {   // for_overlay: Feather's soft edge is what the user judges, so the overlay stays (task 10 F3)
    return std::any_of(sliders_.begin(), sliders_.end(), [&](const SliderRow* r) { return r->held() && !(for_overlay && r == feather_); }) || curve_->dragging() ||
           std::any_of(wheels_.begin(), wheels_.end(), [](const auto& w) { return w.second->dragging(); });
}

void MaskPanel::end_drag() {
    for (SliderRow* r : sliders_) r->end_drag();
    for (SliderRow* r : brush_rows_) r->end_drag();
    curve_->end_drag();
    for (const auto& w : wheels_) w.second->end_drag();
}

bool MaskPanel::can_new() const { return int(s_.masks.size()) < kMaxMasks; }

bool MaskPanel::can_add() const {
    const int i = index_of(mask_);
    return i >= 0 && int(s_.masks[size_t(i)].parts.size()) < kMaxParts;
}

void MaskPanel::set_settings(const RenderSettings& s) {
    s_ = s;
    refresh();
}

void MaskPanel::refresh() {
    if (index_of(mask_) < 0) mask_ = s_.masks.empty() ? -1 : s_.masks.front().id;
    const int i = index_of(mask_);
    if (i < 0 || std::none_of(s_.masks[size_t(i)].parts.begin(), s_.masks[size_t(i)].parts.end(), [&](const MaskPart& p) { return p.id == part_; })) part_ = -1;
    list_->set_rows(s_.masks, mask_, part_);
    const MaskPart* p = nullptr;   // the selected part
    if (i >= 0)
        for (const MaskPart& q : s_.masks[size_t(i)].parts)
            if (q.id == part_) p = &q;
    feather_host_->setHidden(!p || p->kind != PartKind::radial);
    if (p && p->kind == PartKind::radial) feather_->set_value(p->feather * 100);
    show_adjust();
    buttons_[0]->setEnabled(can_new());
    for (size_t k = 1; k < buttons_.size(); ++k) buttons_[k]->setEnabled(can_add());
    overlay_switch_->setChecked(overlay_on_);
    if (editing_ >= 0 && index_of(editing_) < 0) {   // its mask went (an undo): no box
        name_edit_->deleteLater();
        name_edit_ = nullptr;
        editing_ = -1;
    }
}

void MaskPanel::select_mask(int id) {
    if (index_of(id) < 0) return;
    const bool changed = id != mask_;
    mask_ = id;
    if (changed) part_ = -1;
    refresh();
    if (changed && on_select) on_select(id);
}

void MaskPanel::select_part(int mask, int part) {
    const bool changed = mask != mask_ || part != part_;   // (a part of the same mask: the handles on the canvas follow, task 10)
    if (index_of(mask) < 0) return;
    mask_ = mask;
    part_ = part;
    refresh();
    if (changed && on_select) on_select(mask);
}

void MaskPanel::prepare(const MaskPrep& p) {
    prep_ = p;
    show_brush();
    if (on_prepare) on_prepare(p);
}

void MaskPanel::set_brush(const BrushSets& b) {
    brush_ = b;
    show_brush();
}

void MaskPanel::show_brush() {
    brush_host_->setHidden(prep_.tool != MaskTool::Brush);
    for (size_t i = 0; i < brush_chips_.size(); ++i) brush_chips_[i]->set_on(brush_.use == BrushUse(i));
    const BrushSet& b = brush_.set(brush_.use);
    const double v[4] = {b.size, b.feather, b.flow, b.density};
    for (size_t i = 0; i < brush_rows_.size(); ++i) brush_rows_[i]->set_value(v[i]);
}

void MaskPanel::popup(int button) {
    QMenu menu(this);
    const std::array<std::pair<Str, MaskTool>, 3> tools{{{Str::MaskBrush, MaskTool::Brush}, {Str::MaskLinear, MaskTool::Linear}, {Str::MaskRadial, MaskTool::Radial}}};
    for (const auto& [name, tool] : tools) menu.addAction(qtr(name))->setData(int(tool));
    Chip* b = buttons_[size_t(button)];
    const QAction* got = menu.exec(b->mapToGlobal(QPoint(0, b->height())));
    if (!got) return;
    const Join joins[4] = {Join::add, Join::add, Join::subtract, Join::intersect};
    prepare({MaskTool(got->data().toInt()), button == 0, joins[button]});
}

void MaskPanel::change(const RenderSettings& next, const std::string& id, bool dragging, bool nudge) {
    if (next == s_) return;
    if (on_change) on_change(next, id, dragging, nudge);
}

void MaskPanel::toggle_show(int mask) {
    const int i = index_of(mask);
    if (i < 0) return;
    RenderSettings next = s_;
    next.masks[size_t(i)].show = !next.masks[size_t(i)].show;
    change(next, "mask_show#" + std::to_string(mask));
}

void MaskPanel::rename_mask(int mask, const std::wstring& name) {
    const int i = index_of(mask);
    if (i < 0) return;
    const std::string text = narrow(name);
    // the displayed "Mask N" typed back is no name
    const std::string shown = narrow(mask_display_name(s_.masks[size_t(i)], size_t(i)));
    if (s_.masks[size_t(i)].name.empty() && text == shown) return;
    RenderSettings next = s_;
    next.masks[size_t(i)].name = text;
    change(next, "mask_rename");
}

void MaskPanel::duplicate_mask(int mask) {
    const int i = index_of(mask);
    if (i < 0 || !can_new()) return;
    RenderSettings next = s_;
    Mask copy = next.masks[size_t(i)];
    copy.id = next_mask_id(next.masks);
    int part_id = next_part_id(next.masks);
    for (MaskPart& p : copy.parts) p.id = part_id++;   // the strokes are shared (R2, R9)
    mask_ = copy.id;
    part_ = -1;
    next.masks.insert(next.masks.begin() + i + 1, std::move(copy));
    change(next, "mask_duplicate");
}

void MaskPanel::delete_mask(int mask) {
    const int i = index_of(mask);
    if (i < 0) return;
    RenderSettings next = s_;
    next.masks.erase(next.masks.begin() + i);
    if (mask == mask_) mask_ = next.masks.empty() ? -1 : next.masks[size_t(std::min<int>(i, int(next.masks.size()) - 1))].id;
    change(next, "mask_delete");
}

void MaskPanel::delete_part(int mask, int part) {
    const int i = index_of(mask);
    if (i < 0) return;
    RenderSettings next = s_;
    std::vector<MaskPart>& parts = next.masks[size_t(i)].parts;
    const auto it = std::find_if(parts.begin(), parts.end(), [&](const MaskPart& p) { return p.id == part; });
    if (it == parts.end()) return;
    parts.erase(it);
    if (part == part_) part_ = -1;
    change(next, "mask_part_delete");
}

void MaskPanel::invert_part(int mask, int part) {
    const int i = index_of(mask);
    if (i < 0) return;
    RenderSettings next = s_;
    for (MaskPart& p : next.masks[size_t(i)].parts)
        if (p.id == part) p.invert = !p.invert;
    change(next, "mask_invert");
}

void MaskPanel::begin_rename(int mask) {
    const int i = index_of(mask);
    if (i < 0) return;
    commit_edit();
    size_t row = 0;
    for (size_t k = 0; k < list_->rows(); ++k)
        if (!list_->row_at(k).part && list_->row_at(k).mask == mask) row = k;
    delete name_edit_;
    name_edit_ = new QLineEdit(list_);
    editing_ = mask;
    const QRectF r = list_->row_rect(row), eye = list_->eye_rect(row), more = list_->more_rect(row);
    name_edit_->setGeometry(QRect(int(eye.right() + 4), int(r.top() + 2), int(more.left() - eye.right() - 8), int(r.height() - 4)));
    name_edit_->setFont(style::font(kRowFont));
    name_edit_->setText(QString::fromStdWString(mask_display_name(s_.masks[size_t(i)], size_t(i))));
    name_edit_->installEventFilter(this);
    connect(name_edit_, &QLineEdit::editingFinished, this, [this] { commit_edit(); });
    name_edit_->show();
    name_edit_->setFocus();
    name_edit_->selectAll();
}

bool MaskPanel::eventFilter(QObject* o, QEvent* e) {
    if (o == name_edit_ && e->type() == QEvent::ShortcutOverride) {   // Esc, Enter belong to the name box, not to the mode's keys
        const int k = static_cast<QKeyEvent*>(e)->key();
        if (k == Qt::Key_Escape || k == Qt::Key_Return || k == Qt::Key_Enter) {
            e->accept();
            return true;
        }
    }
    if (o == name_edit_ && e->type() == QEvent::KeyPress && static_cast<QKeyEvent*>(e)->key() == Qt::Key_Escape) {
        QLineEdit* box = name_edit_;
        name_edit_ = nullptr;
        editing_ = -1;
        box->hide();
        box->deleteLater();
        return true;
    }
    return QWidget::eventFilter(o, e);
}

bool MaskPanel::renaming() const { return name_edit_ != nullptr; }

void MaskPanel::commit_edit() {
    if (name_edit_ && !in_commit_) {
        in_commit_ = true;
        QLineEdit* box = name_edit_;
        const int mask = editing_;
        const QString text = box->text();
        name_edit_ = nullptr;
        editing_ = -1;
        box->hide();
        box->deleteLater();
        rename_mask(mask, text.toStdWString());
        in_commit_ = false;
    }
    for (SliderRow* r : sliders_) r->commit_edit();   // a value typed in a row's box is a step
    for (SliderRow* r : brush_rows_) r->commit_edit();   // (the brush's: a setting, no step)
    curve_->commit_edit();
}

void MaskPanel::set_overlay(bool on) {
    overlay_on_ = on;
    overlay_switch_->setChecked(on);
}

void MaskPanel::retranslate() {
    head_->retranslate();
    for (SectionHeader* f : folds_) f->retranslate();
    hsl_->retranslate();
    grading_->retranslate();
    curve_->retranslate();
    reset_->setToolTip(qtr(Str::SectionReset));
    slider("mask_exposure")->setToolTip(qtr(Str::MaskExposureTip));   // plan 29 task 5b
    show_adjust();   // the header's "Mask N" in the language
    const Str names[4] = {Str::MaskNew, Str::MaskAddJoin, Str::MaskSubtractJoin, Str::MaskIntersectJoin};
    for (size_t i = 0; i < buttons_.size(); ++i) {
        buttons_[i]->setText(qtr(names[i]) + QStringLiteral(" ▾"));
        buttons_[i]->setFixedSize(buttons_[i]->sizeHint());
    }
    const Str brush_names[3] = {Str::BrushA, Str::BrushB, Str::BrushErase};
    for (size_t i = 0; i < brush_chips_.size(); ++i) {
        brush_chips_[i]->setText(qtr(brush_names[i]));
        brush_chips_[i]->setFixedSize(brush_chips_[i]->sizeHint());
    }
    overlay_switch_->setText(qtr(Str::MaskShowOverlay).replace(u'&', QStringLiteral("&&")));
    done_->setIconText(qtr(Str::MaskDone));
    restyle();
    list_->update();
}

void MaskPanel::restyle() {
    overlay_switch_->setFont(style::design_font(kSmallFont, QFont::Light));
    QPalette p = overlay_switch_->palette();
    for (const QPalette::ColorGroup g : {QPalette::Active, QPalette::Inactive}) p.setColor(g, QPalette::WindowText, style::colour(style::ui().name));
    overlay_switch_->setPalette(p);
    overlay_switch_->updateGeometry();
}

}  // namespace otaru::app
