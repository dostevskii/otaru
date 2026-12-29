#include "app/panel.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QScrollBar>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <exception>
#include <iterator>

#include "app/card_strip.hpp"
#include "app/color_wheel.hpp"
#include "app/crop_panel.hpp"
#include "app/curve_editor.hpp"
#include "app/grading_panel.hpp"
#include "app/hsl_panel.hpp"
#include "app/mask_panel.hpp"
#include "app/point_color_panel.hpp"
#include "app/qtr.hpp"
#include "app/slider_row.hpp"
#include "app/style.hpp"
#include "app/theme.hpp"
#include "app/widgets.hpp"
#include "engine/camera_filter.hpp"
#include "engine/paths.hpp"
#include "engine/white_balance.hpp"

namespace otaru::app {

using namespace theme;

namespace {

bool is_wb(const Control& c) { return c.id.starts_with("wb_"); }
bool is_wb_rel(const Control& c) { return c.id.ends_with("_rel"); }   // plan 17 (P17-R7): a picture file's two rows

QString button_text(Str id) { return qtr(id).replace(u'&', QStringLiteral("&&")); }   // "&" is not a mnemonic

// "<group id>_reset": the History id of a section's ↺ (a Change views its id, so these live as long as the program)
std::string_view reset_step_id(CopyGroup g) {
    static const std::array<std::string, kCopyGroups> ids = [] {
        std::array<std::string, kCopyGroups> a;
        for (size_t i = 0; i < kCopyGroups; ++i) a[i] = std::string(copy_group_id(CopyGroup(i))) + "_reset";
        return a;
    }();
    return ids[size_t(g)];
}

}  // namespace

template <class F>
void Panel::guarded(F f) {
    try {
        f();
    } catch (const std::exception& e) {
        if (on_error) on_error(widen(e.what()));
    }
}

template <class F>
void Panel::edit(const Control& c, F f, bool reset) {
    guarded([&] {
        const RenderSettings before = s_;
        f();
        show_settings();
        // plan 25c (P25c-R6): the exposure row's reset of a photo set by hand is a change (it makes the photo automatic) even at the value it had
        const bool auto_again = reset && c.id == "exposure_ev" && !photo_auto_;
        if ((s_ != before || auto_again) && on_change) on_change(s_, Change{c.id, false, false, reset});
    });
}

namespace {
// P13b-R13: a chip row of the Film & Paper section that is not the white balance's: the two development-time rows (the profile's times,
// hidden below two) and the paper grade row (the paper's grades, hidden without any). `on`: the chip that is on, `rest`: the default's.
struct ChipRow {
    std::vector<QString> text;
    int on = -1, rest = -1;
    size_t min = 2;   // the row is hidden with fewer chips
};

ChipRow chip_row(const ProfileChoices& p, const RenderSettings& s, std::string_view id) {
    ChipRow r;
    if (id == "paper_grade") {
        const std::vector<std::string>& grades = paper_grade_chips(p, s);
        const auto index = [&](std::string_view g) {
            const auto it = std::find(grades.begin(), grades.end(), g);
            return it == grades.end() ? -1 : int(it - grades.begin());
        };
        for (const std::string& g : grades) r.text.push_back(QString::fromStdString(g));
        r.on = index(s.paper_grade);
        r.rest = index("2");
        r.min = 1;
        return r;
    }
    const bool film = id == "film_development_time";
    const std::vector<double>& times = development_times(p, s, film);
    const std::optional<double> def = default_development_time(p, s, film);
    for (const double t : times) r.text.push_back(QString::fromStdWString(minutes_text(t)));
    r.on = development_index(times, film ? s.film_development_time : s.print_development_time, def);
    r.rest = development_index(times, std::nullopt, def);
    return r;
}
}  // namespace

Panel::Panel(QWidget* parent) : QScrollArea(parent) {
    try {   // a broken profile is left out and named; an unreadable folder leaves both choices empty
        profiles_ = read_profile_choices(list_all_profiles(data_dir()), data_dir());   // the three data folders (P13b-R3)
        for (const std::string& stock : profiles_.failed)
            profile_error_ +=
                (profile_error_.empty() ? std::wstring(app::tr(Str::ErrorProfiles)) : std::wstring(L", ")) +
                widen(stock);
    } catch (const std::exception& e) {
        profile_error_ = std::wstring(app::tr(Str::ErrorProfileList)) + widen(e.what());
    }
    setFrameShape(QFrame::NoFrame);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    overlay_scroll_bar(this);
    setWidgetResizable(true);
    auto* content = new QWidget;
    auto* column = new QVBoxLayout(content);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(0);
    for (const Section& sec : panel_sections()) {
        if (!headers_.empty()) column->addWidget(new Rule(content));
        auto* head = new SectionHeader(sec.title, content, true);
        auto* body = new QWidget(content);
        auto* rows = new QVBoxLayout(body);
        rows->setContentsMargins(0, kBodyTop, 0, kBodyBottom);
        rows->setSpacing(0);
        QWidget* fold_body = nullptr;   // P11-R23: the section's "DIR advanced" fold, made at its first control
        QWidget* nr_body = nullptr;     // plan 18 (P18-R11): Grain's "Noise Reduction" fold
        QWidget* manual_body = nullptr; // plan 20b (P20b-R12): Lens Corrections' "Manual" fold
        for (const Control& c : sec.controls) {
            if (sec.title == Str::SecLens && !lens_note_) {   // plan 20 (P20-R14): the profile's one line above the four rows
                lens_note_ = new QLabel(body);
                lens_note_->setContentsMargins(kPanelPad, 0, kPanelPad, 0);
                rows->addWidget(lens_note_);
            }
            if (sec.title == Str::SecCrop) {   // plan 15c: the Angle slider lives in the Crop & Rotate block (tool, aspect, angle, four buttons)
                if (!crop_) {
                    crop_ = new CropPanel(body);
                    rows->addWidget(crop_);
                }
                crop_->add_angle(make_row(c, crop_));
                continue;
            }
            if (sec.title == Str::SecColorMixer) {   // P12-R9: the 24 sliders live in the HSL block, eight to a tab
                if (!hsl_) {
                    hsl_ = new HslPanel(body);
                    rows->addWidget(hsl_);
                }
                const int i = int(&c - sec.controls.data());
                hsl_->add_row(i / 8, i % 8, static_cast<SliderRow*>(make_row(c, hsl_)));
                continue;
            }
            if (sec.title == Str::SecColorGrading) {   // P12-R10: the wheels and their Luminance rows live in the wheel block
                if (const int w = grade_wheel_index(c.id); w >= 0) {
                    if (!grading_) {
                        grading_ = new GradingPanel(body);
                        rows->addWidget(grading_);
                    }
                    QWidget* row = make_row(c, grading_);
                    if (c.type == ControlType::Wheels) grading_->add_wheel(w, static_cast<ColorWheel*>(row));
                    else grading_->add_luminance(w, static_cast<SliderRow*>(row));
                    continue;
                }
            }
            if (c.label == Str::On) head->set_switch(make_switch(c, false, head));   // P9-R25: in the header, no row
            else if (c.id.starts_with("scene_nr_")) {   // plan 18: a header as the DIR fold's, open at first, the six rows under it
                if (!nr_body) {
                    nr_fold_ = new SectionHeader(Str::NoiseReduction, body, true);
                    nr_body = new QWidget(body);
                    auto* nr_rows = new QVBoxLayout(nr_body);
                    nr_rows->setContentsMargins(0, 0, 0, 0);
                    nr_rows->setSpacing(0);
                    nr_fold_->folds(nr_body);
                    rows->addWidget(nr_fold_);
                    rows->addWidget(nr_body);
                }
                nr_body->layout()->addWidget(make_row(c, nr_body));
            }
            else if (c.id.starts_with("lens_manual_") || c.id.starts_with("defringe_")) {   // plan 20b (P20b-R12): Lens Corrections' Manual fold, folded at first, live without a profile
                if (!manual_body) {
                    manual_fold_ = new SectionHeader(Str::LensManual, body, true);
                    manual_body = new QWidget(body);
                    auto* manual_rows = new QVBoxLayout(manual_body);
                    manual_rows->setContentsMargins(0, 0, 0, 0);
                    manual_rows->setSpacing(0);
                    manual_fold_->folds(manual_body);
                    manual_fold_->set_open(false);
                    manual_body->hide();
                    rows->addWidget(manual_fold_);
                    rows->addWidget(manual_body);
                }
                manual_body->layout()->addWidget(make_row(c, manual_body));
            }
            else if (c.advanced) {
                if (!fold_body) {   // a header as a section's, folded at first, its rows under it
                    dir_fold_ = new SectionHeader(Str::DirAdvanced, body, true);
                    fold_body = new QWidget(body);
                    auto* fold_rows = new QVBoxLayout(fold_body);
                    fold_rows->setContentsMargins(0, 0, 0, 0);
                    fold_rows->setSpacing(0);
                    dir_fold_->folds(fold_body);
                    dir_fold_->set_open(false);
                    fold_body->hide();
                    rows->addWidget(dir_fold_);
                    rows->addWidget(fold_body);
                }
                fold_body->layout()->addWidget(make_row(c, fold_body));
            } else {
                QWidget* row = make_row(c, body);
                rows->addWidget(row);
                if (c.id == "scan_film") make_card_rows(rows, body);   // P11-R12: under the boxes and the switch
                if (c.type == ControlType::Curve)   // P11-R6: the channel's ↺ at the header's right end; the section's goes left of it (set_reset)
                    head->set_switch(static_cast<CurveEditor*>(row)->reset_button());
            }
        }
        if (sec.title == Str::SecColorMixer) {   // P12-R7: the Point Color block under the eight colour rows
            point_ = new PointColorPanel(body);
            rows->addWidget(point_);
            point_->on_change = [this](const RenderSettings& next, const std::string& id, bool dragging, bool nudge) {
                guarded([&] {
                    s_.edit.points = next.edit.points;
                    show_settings();
                    point_id_ = id;
                    if (on_change) on_change(s_, Change{point_id_, dragging, nudge});
                });
            };
            point_->on_pick_mode = [this](bool on) {
                if (on_pick_mode) on_pick_mode(on);
            };
        }
        // P12-R8, plan 14c P14c-R8: the ↺ of every section at the header's right end (left of its On switch, or of a curve section's channel ↺, which is the editor's own)
        for (size_t i = 0; i < kCopyGroups; ++i) {
            if (copy_group_title(CopyGroup(i)) != sec.title) continue;
            const std::string_view id = copy_group_id(CopyGroup(i));
            auto* reset = new ResetButton(head);
            connect(reset, &QToolButton::clicked, this, [this, id] { reset_section(id); });
            head->set_reset(reset);
            resets_[i] = reset;
        }
        head->folds(body);
        if (section_needs_film(sec.title) && sec.title != Str::SecGrain) film_bodies_.push_back(body);   // P-N3: grey with film None; Grain's body holds the live Noise Reduction rows (plan 18): its grain rows are greyed by id
        headers_.push_back(head);
        column->addWidget(head);
        column->addWidget(body);
    }
    column->addStretch(1);
    for (int i = 0; i < column->count(); ++i)
        if (QWidget* w = column->itemAt(i)->widget()) global_.push_back({w, false});
    mask_ = new MaskPanel(content);   // plan 24 task 8: above the sections, shown instead of them in Masking mode
    mask_->hide();
    column->insertWidget(0, mask_);
    mask_->on_change = [this](const RenderSettings& next, const std::string& id, bool dragging, bool nudge) {
        guarded([&] {
            s_.masks = next.masks;
            show_settings();
            mask_->set_settings(s_);
            mask_id_ = id;
            if (on_change) on_change(s_, Change{mask_id_, dragging, nudge});
        });
    };
    setWidget(content);
    retranslate();
    set_photo(std::nullopt);
}

// P11-R12: the film cards and the paper cards, each a CardStrip kStockGap under the row above; a press on a card is the
// box's choice (film_pick for a film, the paper alone for a paper): one step, "Film Gold 200" / "Paper Kodak 2383".
void Panel::make_card_rows(QVBoxLayout* rows, QWidget* parent) {
    const auto strip = [&](bool film) {
        auto* cs = new CardStrip(parent);
        const std::vector<ProfileChoice>& list = film ? profiles_.films : profiles_.prints;
        std::vector<ProfileChoice> sorted = list;
        std::stable_sort(sorted.begin(), sorted.end(), [&](const ProfileChoice& a, const ProfileChoice& b) {
            return film ? film_shelf(a) < film_shelf(b) : paper_shelf(a) < paper_shelf(b);
        });
        std::vector<CardItem> items;
        if (film) items.push_back({std::string(), qtr(Str::FilmNone), Str::FilmNone});   // film None (P-N7): in front, alone
        for (const ProfileChoice& p : sorted)
            items.push_back({p.stock, QString::fromStdWString(stock_name(list, p.stock)),
                             film ? film_shelf(p) : paper_shelf(p), p.source});
        cs->set_items(std::move(items));
        cs->on_view = [this] {
            if (on_cards_view) on_cards_view();
        };
        cs->on_pick = [this, film](const std::string& stock) {
            if (film && stock.empty()) return pick_stock(true, ProfileChoice{});   // film None
            const std::vector<ProfileChoice>& l = film ? profiles_.films : profiles_.prints;
            const auto it = std::find_if(l.begin(), l.end(), [&](const ProfileChoice& p) { return p.stock == stock; });
            if (it != l.end()) pick_stock(film, *it);
        };
        rows->addSpacing(kStockGap);
        rows->addWidget(cs);
        return cs;
    };
    film_cards_ = strip(true);
    paper_cards_ = strip(false);
}

// P11-R12, P11-R23: a film or a paper chosen, from its box or its card, is one change. A film: film_pick (scan_film, the
// recommended paper). Both unset the DIR gammas (the film's preset again; spektrafilm's GUI, controller.py:404-427@28bf883),
// the other DIR values kept.
void Panel::pick_stock(bool film, const ProfileChoice& p) {
    edit(*find_control(film ? "film" : "print"), [&] {
        s_ = film ? film_pick(s_, p, profiles_) : paper_pick(s_, p, profiles_);
    });
}

Switch* Panel::make_switch(const Control& c, bool label, QWidget* parent) {
    auto* sw = new Switch(label, parent);
    connect(sw, &QCheckBox::clicked, this, [this, &c](bool on) {
        edit(c, [&] {
            if (c.id == "scan_film") s_ = scan_pick(s_, on, profiles_);   // plan 29 task 4: the Paper Invert with it, one step
            else set_value(s_, c.id, on, xy());
        });
    });
    rows_.push_back({&c, sw});
    return sw;
}

// One row: the SliderRow itself, or the control in a line as high as a slider row (the chips' kChipRow) from the left
// pad to the inner right end: a choice's name right-aligned in the sliders' name column (as theirs: restyle) and its
// box from where their tracks start; a switch from there too; the chips placed by place_chips.
QWidget* Panel::make_row(const Control& c, QWidget* parent) {
    if (c.type == ControlType::Slider) {
        auto* row = new SliderRow(c, parent);
        row->on_value = [this, &c](double v, bool dragging, bool nudge) {
            guarded([&] {
                set_value(s_, c.id, v, xy());
                show_settings();   // a WB slider also sets the other WB slider and the buttons
                if (on_change) on_change(s_, Change{c.id, dragging, nudge});
            });
        };
        row->on_reset = [this, &c] {   // back to the default; for the white balance "as shot", a DIR gamma unset
            edit(c, [&] {
                if (is_wb(c) && !is_wb_rel(c)) apply_wb_preset(s_, WbPreset::AsShot);
                else reset_value(s_, c.id, xy());
            }, /*reset=*/true);
        };
        rows_.push_back({&c, row});
        return row;
    }
    if (c.type == ControlType::Curve) {   // P11-R6: the whole section body; the set is the section's, a channel's id
        const bool scene = c.id == "scene_curve";
        auto* editor = new CurveEditor(scene, parent);
        editor->on_change = [this, scene](const CurveSet& set, std::string_view id, bool dragging, bool nudge) {
            guarded([&] {
                (scene ? s_.scene_curve : s_.tone_curve) = set;
                update_resets();
                if (on_change) on_change(s_, Change{id, dragging, nudge});
            });
        };
        rows_.push_back({&c, editor});
        return editor;
    }
    if (c.type == ControlType::Wheels) {   // P12-R10: one wheel; hue and saturation move together, one change per gesture
        auto* wheel = new ColorWheel(parent);
        wheel->on_change = [this, &c](const GradeWheel& w, bool dragging, bool merge) {
            guarded([&] {
                set_wheel(s_, c.id, w);
                show_settings();
                if (on_change) on_change(s_, Change{c.id, dragging, merge});   // a click and its double-click reset: one step (nudge merge)
            });
        };
        rows_.push_back({&c, wheel});
        return wheel;
    }
    auto* line = new QWidget(parent);
    line->setFixedHeight(c.id == "transform_upright" ? 2 * kChipRow : c.type == ControlType::Buttons ? kChipRow : kRowPitch);   // plan 21b: Upright's six chips in two lines
    auto* h = new QHBoxLayout(line);
    h->setContentsMargins(kPanelPad, 0, kBoxRight + kBoxTextPad, 0);
    h->setSpacing(kNameGap);
    switch (c.type) {
        case ControlType::Toggle:
            h->addSpacing(kNameColumn + kNameGap);   // where the tracks start (no layout spacing after a spacer)
            h->addWidget(make_switch(c, true, line));
            h->addStretch(1);
            break;
        case ControlType::Choice: {
            auto* label = new QLabel(line);
            label->setFixedWidth(kNameColumn);
            label->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
            auto* box = new ChoiceBox(line);
            box->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);   // a long name never widens
            box->setMinimumContentsLength(8);
            box->installEventFilter(this);
            const bool profiles = c.id == "film" || c.id == "print";
            const std::vector<ProfileChoice>& list = c.id == "film" ? profiles_.films : profiles_.prints;
            const size_t none = c.id == "film" ? 1 : 0;   // film None (P-N7): the film box's item 0, the films after it
            const size_t n = profiles                   ? list.size() + none
                             : c.id == "film_format_mm" ? std::size(kFilmFormats)
                             : c.id == "camera_filter"  ? std::size(kCameraFilters)
                             : c.id == "leak_kind"      ? std::size(kLeakKinds)
                             : c.id == "stamp_format"   ? std::size(kStampFormats)
                             : c.id == "stamp_camera"   ? std::size(kStampCameras)
                             : c.id == "stamp_corner"   ? std::size(kStampCorners)
                             : c.id == "border_style"   ? std::size(kBorderStyles)
                                                        : std::size(kMistFamilies);
            for (size_t i = 0; i < n; ++i)
                box->addItem(profiles && i >= none ? QString::fromUtf8(list[i - none].name) : QString());
            connect(box, &QComboBox::activated, this, [this, &c, &list, none](int i) {
                if (c.id == "film" && i == 0) return pick_stock(true, ProfileChoice{});
                if (c.id == "film" || c.id == "print") return pick_stock(c.id == "film", list[size_t(i) - none]);   // the cards' way (P11-R12)
                edit(c, [&] { set_value(s_, c.id, c.id == "film_format_mm" ? kFilmFormats[i] : double(i), xy()); });
            });
            h->addWidget(label);
            h->addWidget(box, 1);
            rows_.push_back({&c, box, label});
            break;
        }
        case ControlType::Buttons: {
            size_t count = 3;   // the white balance's; a development row has as many as the longest list
            if (c.id == "paper_grade") {
                count = std::size(kPaperGrades);
            } else if (c.id == "leak_new") {
                count = 1;   // plan 15: "New Leak"
            } else if (c.id == "transform_upright") {
                count = 6;   // plan 21b: Off, Auto, Guided / Level, Vertical, Full (int(Upright))
            } else if (c.id != "wb_preset") {
                count = 0;
                for (const ProfileChoice& p : c.id == "film_development_time" ? profiles_.films : profiles_.prints)
                    count = std::max(count, p.development_times.size());
            }
            std::vector<Chip*> chips;
            for (size_t b = 0; b < count; ++b) {
                chips.push_back(new Chip(line));
                connect(chips.back(), &QToolButton::clicked, this, [this, &c, b] { press_chip(c, int(b)); });
            }
            if (c.id == "wb_preset") {   // plan 16 task 6 (P16-R11): the eyedropper in the name column, placed by place_chips
                dropper_ = new DropperButton(line);
                connect(dropper_, &QToolButton::clicked, this, [this] {
                    guarded([&] {
                        if (on_wb_pick_mode) on_wb_pick_mode(!dropper_->on());
                    });
                });
            }
            QLabel* name = nullptr;   // plan 21: Upright's row says its name in the sliders' name column (the other chip rows are named by their section)
            if (c.id == "transform_upright") {
                name = new QLabel(line);
                name->setFixedWidth(kNameColumn);
                name->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
                h->addWidget(name);
                h->addStretch(1);
            }
            line->installEventFilter(this);   // resized: place_chips
            rows_.push_back({&c, line, name, std::move(chips)});
            break;
        }
        case ControlType::Slider:
        case ControlType::Curve:
        case ControlType::Wheels: break;
    }
    return line;
}

void Panel::retranslate() {
    for (SectionHeader* head : headers_) head->retranslate();
    if (mask_) mask_->retranslate();
    update_lens();
    if (dir_fold_) dir_fold_->retranslate();
    if (nr_fold_) nr_fold_->retranslate();
    if (manual_fold_) manual_fold_->retranslate();
    for (QWidget* reset : resets_)
        if (reset) reset->setToolTip(qtr(Str::SectionReset));
    if (dropper_) dropper_->setToolTip(qtr(Str::WbSelectorTip));
    if (grading_) grading_->retranslate();
    if (hsl_) hsl_->retranslate();
    if (crop_) crop_->retranslate();
    if (point_) point_->retranslate();
    if (film_cards_) film_cards_->retranslate();
    if (paper_cards_) paper_cards_->retranslate();
    for (const Row& r : rows_) {
        const Control& c = *r.control;
        switch (c.type) {
            case ControlType::Slider:   // it draws its name; "advanced" under Film exposure (SpektraLab's `sub`)
                if (c.id == "film_exposure_ev") static_cast<SliderRow*>(r.widget)->set_sub(qtr(Str::Advanced));
                r.widget->update();
                break;
            case ControlType::Toggle: static_cast<QCheckBox*>(r.widget)->setText(button_text(c.label)); break;
            case ControlType::Choice: {
                r.label->setText(qtr(c.label));
                auto* box = static_cast<QComboBox*>(r.widget);
                if (c.id == "film") box->setItemText(0, qtr(Str::FilmNone));
                if (c.id == "film_format_mm")
                    for (int i = 0; i < box->count(); ++i)
                        box->setItemText(i, QString::fromStdWString(mm_text(kFilmFormats[i])));
                if (c.id == "mist_family")
                    for (int i = 0; i < box->count(); ++i) box->setItemText(i, qtr(mist_family_name(i)));
                if (c.id == "camera_filter")
                    for (int i = 0; i < box->count(); ++i) box->setItemText(i, qtr(camera_filter_name(i)));
                if (c.id == "leak_kind")
                    for (int i = 0; i < box->count(); ++i) box->setItemText(i, qtr(leak_kind_name(i)));
                if (c.id == "stamp_format")
                    for (int i = 0; i < box->count(); ++i) box->setItemText(i, qtr(stamp_format_name(i)));
                if (c.id == "stamp_camera")
                    for (int i = 0; i < box->count(); ++i) box->setItemText(i, qtr(stamp_camera_name(i)));
                if (c.id == "stamp_corner")
                    for (int i = 0; i < box->count(); ++i) box->setItemText(i, qtr(stamp_corner_name(i)));
                if (c.id == "border_style")
                    for (int i = 0; i < box->count(); ++i) box->setItemText(i, qtr(border_style_name(i)));
                break;
            }
            case ControlType::Buttons:   // the development times are numbers: show_settings writes them
                if (c.id == "wb_preset")
                    for (int b = 0; b < 3; ++b) r.chips[size_t(b)]->setText(button_text(wb_preset_name(b)));
                if (c.id == "leak_new") r.chips[0]->setText(button_text(c.label));
                if (c.id == "transform_upright") {   // plan 21: the name and the chips' words (21b: six)
                    r.label->setText(qtr(c.label));
                    for (int b = 0; b < 6; ++b) r.chips[size_t(b)]->setText(button_text(upright_str(Upright(b))));
                }
                break;
            case ControlType::Curve: static_cast<CurveEditor*>(r.widget)->retranslate(); break;
            case ControlType::Wheels: break;   // no words; the caption is the wheel block's
        }
    }
    restyle();       // P9-R25: the fonts are the language's
    place_chips();   // their widths are the words'
    show_settings();   // "As shot" under Temperature
}

void Panel::restyle() {
    if (point_) point_->restyle();
    if (mask_) mask_->restyle();
    if (lens_note_) {   // as the Point Color block's note
        lens_note_->setFont(style::design_font(kSmallFont, QFont::Light));
        QPalette p = lens_note_->palette();
        for (const QPalette::ColorGroup g : {QPalette::Active, QPalette::Inactive})
            p.setColor(g, QPalette::WindowText, style::colour(style::ui().secondary_text));
        lens_note_->setPalette(p);
    }
    for (const Row& r : rows_) {
        QWidget* name = r.control->type == ControlType::Toggle ? r.widget : r.label;   // nullptr: a slider, the chips
        if (!name) continue;
        // a choice's name; a switch's words
        name->setFont(style::design_font(r.label ? kPanelFont : kSmallFont, QFont::Light));
        QPalette p = name->palette();
        for (const QPalette::ColorGroup g : {QPalette::Active, QPalette::Inactive})   // Disabled: the theme's
            p.setColor(g, QPalette::WindowText, style::colour(style::ui().name));
        name->setPalette(p);
    }
}

// P9-R25 (spec 13): a chip row's shown chips' middle on the tracks' middle (wb_tint's, a row as wide), each at its size hint,
// kChipGap apart, centred down their row. P13-R10: the white balance's row and the two development-time rows alike.
void Panel::place_chips() {
    const SliderRow* tint = slider(relative_ ? "wb_tint_rel" : "wb_tint");
    if (!tint) return;
    for (const Row& r : rows_) {
        if (r.control->type != ControlType::Buttons) continue;
        // plan 21b: Upright's six chips are two lines of three (each line as high as a chip row), the others one line
        const size_t per_line = r.control->id == "transform_upright" ? 3 : r.chips.size();
        for (size_t first = 0; first < r.chips.size(); first += std::max<size_t>(per_line, 1)) {
            const size_t end = std::min(first + per_line, r.chips.size());
            int total = -kChipGap;
            for (size_t i = first; i < end; ++i) {
                Chip* chip = r.chips[i];
                if (chip->isHidden()) continue;
                chip->resize(chip->sizeHint());
                total += kChipGap + chip->width();
            }
            int x = int(std::lround(tint->track_rect().center().x() - total / 2.0));
            if (dropper_ && r.control->id == "wb_preset")   // plan 16 task 6: left of the chips, a chip gap away
                dropper_->move(x - kChipGap - dropper_->width(), (r.widget->height() - dropper_->height()) / 2);
            const int line_h = r.control->id == "transform_upright" ? kChipRow : r.chips.front()->parentWidget()->height();
            const int top = int(first / std::max<size_t>(per_line, 1)) * line_h;
            for (size_t i = first; i < end; ++i) {
                Chip* chip = r.chips[i];
                if (chip->isHidden()) continue;
                chip->move(x, top + (line_h - chip->height()) / 2);
                x += chip->width() + kChipGap;
            }
        }
    }
}

// A chip pressed. The white balance: the preset. A development row: that column's time; the chip already on changes
// nothing, so reports nothing (P13-R10: one change per press).
void Panel::press_chip(const Control& c, int chip) {
    if (c.id == "wb_preset") return edit(c, [&] { apply_wb_preset(s_, WbPreset(chip)); });
    if (c.id == "leak_new") return edit(c, [&] { new_leak(s_); });   // plan 15: another seed, one step
    if (c.id == "transform_upright") {   // plan 21 (P21-R8, R15), 21b: the chip's index is int(Upright), one step; the chip already on changes nothing, but Guided asks the tool (task 5) either way
        edit(c, [&] { set_value(s_, c.id, chip, xy()); });
        if (chip == int(Upright::Guided) && on_guided) on_guided();
        return;
    }
    if (c.id == "paper_grade") {   // P13b-R13: the chip's grade; the one already on changes nothing
        const std::vector<std::string>& grades = paper_grade_chips(profiles_, s_);
        if (size_t(chip) >= grades.size() || grades[size_t(chip)] == s_.paper_grade) return;
        const std::string grade = grades[size_t(chip)];   // a copy: grades lives in profiles_, but edit() may run anything
        return edit(c, [&] { s_.paper_grade = grade; });
    }
    const bool film = c.id == "film_development_time";
    const std::vector<double>& times = development_times(profiles_, s_, film);
    std::optional<double>& t = film ? s_.film_development_time : s_.print_development_time;
    if (size_t(chip) >= times.size() || chip == development_index(times, t, default_development_time(profiles_, s_, film))) return;
    const double minutes = times[size_t(chip)];   // times lives in profiles_: it stays through edit()
    edit(c, [&] { t = minutes; });
}

Vec2 Panel::xy() const { return as_shot_.value_or(kDaylightXy); }   // the fallback is never shown: WB rows are off

void Panel::set_wb_picking(bool on) {
    if (dropper_) dropper_->set_on(on);
}

void Panel::set_photo(std::optional<Vec2> as_shot_xy, bool relative) {
    as_shot_ = as_shot_xy;
    relative_ = relative;
    for (const Row& r : rows_) {
        const Control& c = *r.control;
        if (!is_wb(c)) continue;
        if (c.type == ControlType::Slider) r.widget->setHidden(is_wb_rel(c) != relative_);   // the file's rows or the K and tint
        if (c.id == "wb_preset")   // As Shot stays; Daylight and Tungsten are absolute lights a relative scale would be thrown off by
            for (size_t b = 1; b < r.chips.size(); ++b) r.chips[b]->setHidden(relative_);
        r.widget->setEnabled(as_shot_.has_value());
        if (c.type == ControlType::Slider)   // the rest mark: the camera's own light (RenderSettings{}: as shot)
            static_cast<SliderRow*>(r.widget)->set_rest(as_shot_ ? get_value(RenderSettings{}, c.id, *as_shot_)
                                                                 : c.def);
    }
    place_chips();
    show_settings();
}

void Panel::set_lens_info(std::optional<LensInfo> info) {
    lens_info_ = info;
    update_lens();
}

// plan 20 (P20-R14): the line says what the file holds; no profile: all four rows grey; the profile off: the three under it grey; a
// component the profile lacks (Sony's unverified chromatic aberration among them): its row grey. Values are kept.
void Panel::update_lens() {
    if (!lens_note_) return;
    Str note = Str::LensInfoNone;   // plan 20b: one line per source
    if (lens_info_)
        switch (lens_info_->source) {
            case LensSource::SonyEmbedded: note = Str::LensInfoSony; break;
            case LensSource::DngOpcodes: note = Str::LensInfoDng; break;
            case LensSource::Olympus: note = Str::LensInfoOlympus; break;
            case LensSource::Panasonic: note = Str::LensInfoPanasonic; break;
            case LensSource::Fujifilm: note = Str::LensInfoFujifilm; break;
        }
    lens_note_->setText(qtr(note));
    const bool has = lens_info_.has_value(), on = has && s_.lens.profile;
    for (const Row& r : rows_) {
        const std::string_view id = r.control->id;
        if (!id.starts_with("lens_") || id.starts_with("lens_manual_")) continue;   // plan 20b: the Manual rows are always live
        r.widget->setEnabled(id == "lens_profile"      ? has
                             : id == "lens_ca"         ? on && lens_info_->ca
                             : id == "lens_distortion" ? on && lens_info_->distortion
                                                       : on && lens_info_->vignetting);
    }
}

void Panel::reset_section(std::string_view section) {
    guarded([&] {
        const RenderSettings before = s_;
        otaru::app::reset_section(s_, section);   // throws for an id that is no group
        show_settings();
        const CopyGroup g = *copy_group_from_id(section);
        // plan 25c (P25c-R6): the Exposure ↺ of a photo set by hand is a change (it makes the photo automatic) even at 0 EV
        if ((s_ != before || (g == CopyGroup::Exposure && !photo_auto_)) && on_change) on_change(s_, Change{reset_step_id(g)});
    });
}

QWidget* Panel::reset_widget(std::string_view group_id) const {
    const std::optional<CopyGroup> g = copy_group_from_id(group_id);
    return g ? resets_[size_t(*g)] : nullptr;
}

void Panel::reset_photo() {
    guarded([&] {
        const RenderSettings before = s_;
        s_ = app_default_settings();
        s_.grain_seed = before.grain_seed;
        s_.marks.leak.seed = before.marks.leak.seed;   // plan 15: the light leak's seed is the photo's own too
        s_.auto_exposure = before.auto_exposure;   // the switch's (s_ is live); its ae_ev stays 0: the result is film None (P-N4); the window makes the photo automatic (P25c-R6)
        show_settings();
        if ((s_ != before || !photo_auto_) && on_change) on_change(s_, Change{"reset"});
    });
}

void Panel::set_photo_auto(bool on) {
    photo_auto_ = on;
    update_resets();
}

PointPick Panel::pick(Vec3 rgb) {
    PointPick result = PointPick::Full;
    guarded([&] {
        result = add_point(s_, rgb);
        if (result == PointPick::NotColored) {
            point_->show_note(Str::PointNotColored);
            return;
        }
        if (result != PointPick::Added) return;
        show_settings();
        point_->select(int(s_.edit.points.size()) - 1);
        if (on_change) on_change(s_, Change{"edit_point_add"});
    });
    return result;
}

void Panel::set_settings(const RenderSettings& s) {
    s_ = s;
    show_settings();
    if (masking_) mask_->set_settings(s_);
}

void Panel::set_masking(bool on) {
    if (on == masking_) return;
    masking_ = on;
    if (on) {
        for (auto& [w, hidden] : global_) {
            hidden = w->isHidden();
            w->hide();
        }
        mask_->set_settings(s_);
        mask_->show();
        mask_scroll_ = verticalScrollBar()->value();
        verticalScrollBar()->setValue(0);
    } else {
        mask_->hide();
        for (const auto& [w, hidden] : global_) w->setVisible(!hidden);
        verticalScrollBar()->setValue(mask_scroll_);
    }
}

int Panel::choice_index(const Control& c, const RenderSettings& s) const {
    if (c.id == "film" || c.id == "print") {
        const std::vector<ProfileChoice>& list = c.id == "film" ? profiles_.films : profiles_.prints;
        const std::string& stock = c.id == "film" ? s.film : s.print;
        if (c.id == "film" && stock.empty()) return 0;   // film None
        if (c.id == "print" && s.scan_film && s.invert) return -1;   // plan 29 task 4: the placeholder "Invert" shows
        const auto it =
            std::find_if(list.begin(), list.end(), [&](const ProfileChoice& p) { return p.stock == stock; });
        return it == list.end() ? -1 : int(it - list.begin()) + (c.id == "film" ? 1 : 0);
    }
    if (c.id == "film_format_mm") {
        const auto it = std::find(std::begin(kFilmFormats), std::end(kFilmFormats), s.film_format_mm);
        return it == std::end(kFilmFormats) ? -1 : int(it - std::begin(kFilmFormats));
    }
    return int(std::lround(get_value(s, c.id, xy())));   // mist_family
}

bool Panel::wb_active(const RenderSettings& s, int preset) const {
    return as_shot_ && wb_preset_at(s) == WbPreset(preset);
}

// plan 14c: a ↺ is on while its group's keys differ from the defaults; also called by a curve edit, which must not run show_settings (it would drop a held drag)
void Panel::update_resets() {
    if (std::all_of(resets_.begin(), resets_.end(), [](const QWidget* r) { return !r; })) return;
    // plan 25c (P25c-R6): the photo's own auto state against an automatic default: set by hand lights the Exposure ↺, also at 0 EV
    RenderSettings s = s_, d = app_default_settings();
    s.auto_exposure = photo_auto_;
    d.auto_exposure = true;
    const CopyMask off = non_default_groups(s, d);
    for (size_t i = 0; i < kCopyGroups; ++i)
        if (resets_[i]) resets_[i]->setEnabled(off & (CopyMask(1) << i));
}

void Panel::show_settings() {
    if (point_) point_->set_settings(s_);
    update_resets();
    update_lens();
    if (film_cards_) {   // P11-R12: the chosen cards and the recommended paper (the film's target_print, when listed)
        film_cards_->set_current(s_.film);
        paper_cards_->set_current(s_.scan_film && s_.invert ? std::string() : s_.print);   // plan 29 task 4: Invert is no card
        const auto film = std::find_if(profiles_.films.begin(), profiles_.films.end(),
                                       [&](const ProfileChoice& p) { return p.stock == s_.film; });
        // the film's target when listed, for a B&W film its B&W paper (P13b-R11)
        paper_cards_->set_recommended(film != profiles_.films.end() ? bw_paper_for(*film, profiles_) : std::string(),
                                      film_swatch(s_.film));
    }
    for (const Row& r : rows_) {
        const Control& c = *r.control;
        switch (c.type) {
            case ControlType::Slider: {
                auto* row = static_cast<SliderRow*>(r.widget);
                row->set_value(get_value(s_, c.id, xy()));
                if (!is_wb(c)) row->set_rest(rest_value(s_, c));   // a DIR gamma's: its film's preset (P11-R23)
                if (c.id == "wb_temperature_k" || c.id == "wb_temp_rel") row->set_sub(s_.wb_custom ? QString() : qtr(Str::WbAsShot));
                if (c.id == "exposure_ev")   // P25c-R3: "Auto" while the shown exposure is a metered value (the slider shows the number)
                    row->set_sub(s_.auto_exposure && s_.ae_ev != 0 ? qtr(Str::ExposureAuto) : QString());
                break;
            }
            case ControlType::Toggle:
                static_cast<QCheckBox*>(r.widget)->setChecked(get_value(s_, c.id, xy()) >= 0.5);
                break;
            case ControlType::Choice: {
                auto* box = static_cast<QComboBox*>(r.widget);
                box->setCurrentIndex(choice_index(c, s_));
                if (c.id == "print" && s_.scan_film && s_.invert)   // plan 29 task 4: the Paper Invert in the paper's place
                    box->setPlaceholderText(qtr(Str::PaperInvert));
                else if (c.id == "film" || c.id == "print")   // a stock missing from the list shows its id (M6)
                    box->setPlaceholderText(QString::fromStdString(c.id == "film" ? s_.film : s_.print));
                break;
            }
            case ControlType::Buttons:
                if (c.id == "wb_preset") {
                    for (int b = 0; b < 3; ++b) r.chips[size_t(b)]->set_on(wb_active(s_, b));
                } else if (c.id == "leak_new") {   // plan 15: a plain button, never on
                } else if (c.id == "transform_upright") {   // plan 21
                    for (int b = 0; b < 6; ++b) r.chips[size_t(b)]->set_on(int(get_value(s_, c.id, xy())) == b);
                } else {   // P13-R10: the stock's times (P13b-R13: the paper's grades); the row is hidden with too few
                    const ChipRow row = chip_row(profiles_, s_, c.id);
                    const bool shown = row.text.size() >= row.min;
                    bool relayout = r.widget->isHidden() == shown;
                    r.widget->setHidden(!shown);
                    for (size_t i = 0; i < r.chips.size(); ++i) {
                        Chip* chip = r.chips[i];
                        const bool used = i < row.text.size() && shown;
                        relayout |= chip->isHidden() == used;
                        chip->setHidden(!used);
                        if (!used) continue;
                        relayout |= chip->text() != row.text[i];
                        chip->setText(row.text[i]);
                        chip->set_on(int(i) == row.on);
                        chip->set_rest(int(i) == row.rest);
                    }
                    if (relayout) place_chips();
                }
                break;
            case ControlType::Curve:
                static_cast<CurveEditor*>(r.widget)->set_curves(c.id == "scene_curve" ? s_.scene_curve : s_.tone_curve);
                break;
            case ControlType::Wheels: static_cast<ColorWheel*>(r.widget)->set_wheel(get_wheel(s_, c.id)); break;
        }
    }
    // P-N3: film None leaves only the picture's own controls live; the film-only rows, sections (header switches too)
    // and the paper cards are grey (hidden for the cards), their values untouched
    const bool film = s_.has_film();
    for (QWidget* body : film_bodies_) body->setEnabled(film);
    if (dir_fold_) dir_fold_->setEnabled(film);   // the DIR fold's header with its rows
    for (const Row& r : rows_) {
        const std::string_view id = r.control->id;
        if (id == "film_exposure_ev" || id == "camera_filter" || id == "film_development_time" || id == "print" ||
            id == "print_development_time" || id == "paper_grade" || id == "scan_film" || id.starts_with("dir_") || id == "grain_active" ||
            id == "grain_rms_scale" || id == "grain_uniformity_offset" || id == "grain_blur" || id == "mist_active" || id == "halation_active" || id == "leak_active" || id == "stamp_active") {
            r.widget->setEnabled(film);
            if (r.label) r.label->setEnabled(film);
        }
    }
    for (const Row& r : rows_)   // plan 35: 35 mm film, 120 film and the slide mount have their own widths; the film edge's width is its paper's
        if (r.control->id == "border_width") {
            const std::string& style = s_.marks.border.style;
            r.widget->setEnabled(style != "film35" && style != "film120" && style != "slide");
            static_cast<SliderRow*>(r.widget)->set_label(s_.marks.border.style == "film" ? Str::PaperWidth : r.control->label);
        }
    if (paper_cards_ && paper_shown_ != film) paper_cards_->setVisible(paper_shown_ = film);   // only on a change: a hide made by others stays
}

bool Panel::shows(const RenderSettings& s) const {
    if (point_ && point_->settings().edit.points != s.edit.points) return false;
    for (const Row& r : rows_) {
        const Control& c = *r.control;
        switch (c.type) {
            case ControlType::Slider:
                if (static_cast<const SliderRow*>(r.widget)->value() != get_value(s, c.id, xy())) return false;
                break;
            case ControlType::Toggle:
                if (static_cast<const QCheckBox*>(r.widget)->isChecked() != (get_value(s, c.id, xy()) >= 0.5))
                    return false;
                break;
            case ControlType::Choice:
                if (static_cast<const QComboBox*>(r.widget)->currentIndex() != choice_index(c, s)) return false;
                break;
            case ControlType::Buttons:
                if (c.id == "wb_preset") {
                    for (int b = 0; b < 3; ++b)
                        if (r.chips[size_t(b)]->on() != wb_active(s, b)) return false;
                } else if (c.id == "leak_new") {
                } else if (c.id == "transform_upright") {
                    for (int b = 0; b < 6; ++b)
                        if (r.chips[size_t(b)]->on() != (int(get_value(s, c.id, xy())) == b)) return false;
                } else {
                    const ChipRow row = chip_row(profiles_, s, c.id);
                    const bool shown = row.text.size() >= row.min;
                    if (r.widget->isHidden() == shown) return false;
                    for (size_t i = 0; i < row.text.size() && i < r.chips.size() && shown; ++i)
                        if (r.chips[i]->on() != (int(i) == row.on)) return false;
                }
                break;
            case ControlType::Curve:
                if (static_cast<const CurveEditor*>(r.widget)->curves() !=
                    (c.id == "scene_curve" ? s.scene_curve : s.tone_curve))
                    return false;
                break;
            case ControlType::Wheels:
                if (static_cast<const ColorWheel*>(r.widget)->wheel() != get_wheel(s, c.id)) return false;
                break;
        }
    }
    return true;
}

bool Panel::dragging(bool for_overlay) const {
    if (point_ && point_->dragging()) return true;
    if (mask_ && mask_->dragging(for_overlay)) return true;   // plan 24 task 9: a mask's slider held (R13: the overlay is hidden meanwhile)
    return std::any_of(rows_.begin(), rows_.end(), [](const Row& r) {
        if (r.control->type == ControlType::Curve) return static_cast<const CurveEditor*>(r.widget)->dragging();
        if (r.control->type == ControlType::Wheels) return static_cast<const ColorWheel*>(r.widget)->dragging();
        return r.control->type == ControlType::Slider && static_cast<const SliderRow*>(r.widget)->held();
    });
}

void Panel::commit_edit() {
    if (point_) point_->commit_edit();
    if (mask_ && masking_) mask_->commit_edit();   // a name typed in the rename box is a step first
    for (const Row& r : rows_) {
        if (r.control->type == ControlType::Slider) static_cast<SliderRow*>(r.widget)->commit_edit();
        if (r.control->type == ControlType::Curve) static_cast<CurveEditor*>(r.widget)->commit_edit();
    }
}

void Panel::end_drag() {
    if (point_) point_->end_drag();
    if (mask_) mask_->end_drag();
    for (const Row& r : rows_) {
        if (r.control->type == ControlType::Slider) static_cast<SliderRow*>(r.widget)->end_drag();
        if (r.control->type == ControlType::Curve) static_cast<CurveEditor*>(r.widget)->end_drag();
        if (r.control->type == ControlType::Wheels) static_cast<ColorWheel*>(r.widget)->end_drag();
    }
}

CurveEditor* Panel::curve_editor(std::string_view id) const {
    for (const Row& r : rows_)
        if (r.control->id == id && r.control->type == ControlType::Curve) return static_cast<CurveEditor*>(r.widget);
    return nullptr;
}

ColorWheel* Panel::color_wheel(std::string_view id) const {
    for (const Row& r : rows_)
        if (r.control->id == id && r.control->type == ControlType::Wheels) return static_cast<ColorWheel*>(r.widget);
    return nullptr;
}

SliderRow* Panel::slider(std::string_view id) const {
    for (const Row& r : rows_)
        if (r.control->id == id && r.control->type == ControlType::Slider) return static_cast<SliderRow*>(r.widget);
    return point_ ? point_->slider(id) : nullptr;   // P12-R7: a Point Color slider
}

QWidget* Panel::control_widget(std::string_view id) const {
    for (const Row& r : rows_)
        if (r.control->id == id) return r.widget;
    return point_ ? point_->slider(id) : nullptr;
}

bool Panel::eventFilter(QObject* o, QEvent* e) {
    if (e->type() == QEvent::Wheel && qobject_cast<QComboBox*>(o)) {   // the panel scrolls; the choice stays
        wheelEvent(static_cast<QWheelEvent*>(e));
        return true;
    }
    if (e->type() == QEvent::Resize &&
        std::any_of(rows_.begin(), rows_.end(), [&](const Row& r) { return r.widget == o && !r.chips.empty(); }))
        place_chips();
    return QScrollArea::eventFilter(o, e);
}

}  // namespace otaru::app
