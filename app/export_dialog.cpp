#include "app/export_dialog.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QSlider>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <functional>
#include <system_error>
#include <utility>

#include "app/lut_dialog.hpp"
#include "app/qtr.hpp"
#include "app/style.hpp"
#include "app/theme.hpp"
#include "app/watermark.hpp"
#include "app/widgets.hpp"

namespace otaru::app {

namespace {

QString shown(const std::filesystem::path& p) { return QDir::toNativeSeparators(QString::fromStdWString(p.wstring())); }

constexpr double kBoxMax = kSizeMax;   // the value boxes' top
constexpr int kLabelW = 150;           // every section's name column (the rows line up from one section to the next)
constexpr int kComboW = 260;           // a combo is as wide as its longest text needs, not the dialog
constexpr int kColumnGap = 10;         // between a row's name and its field

// R5: the Rule box's starting templates, in its order; anything else is Custom
constexpr const wchar_t* kStarters[] = {L"{name}", L"Photo-{seq}", L"{date}-{name}"};
int rule_of(const std::wstring& tmpl) {
    for (int i = 0; i < int(std::size(kStarters)); ++i)
        if (tmpl == kStarters[i]) return i;
    return int(std::size(kStarters));
}

// px per one of u at ppi
double px_per(SizeUnit u, int ppi) {
    return u == SizeUnit::Px ? 1.0 : u == SizeUnit::Inch ? ppi : u == SizeUnit::Cm ? ppi / 2.54 : ppi / 25.4;
}

constexpr int kPreviewW = 300, kPreviewH = 200;   // the preview's box (logical px); the photo's shape fits inside
constexpr double kHandle = 5;                      // the corner handle's reach (preview px)

bool light() { return style::current_theme() == theme::ThemeName::LightGray; }

// main_window.cpp's error_box, made here too so that this file stands alone (the unit test links it without the window)
std::unique_ptr<QMessageBox> refusal_box(const QString& text, QWidget* parent) {
    auto box = std::make_unique<QMessageBox>(QMessageBox::Critical, qtr(Str::AppName), text, QMessageBox::NoButton, parent);
    box->setTextFormat(Qt::PlainText);
    box->addButton(qtr(Str::Ok), QMessageBox::AcceptRole);
    return box;
}

QLabel* name_label(const QString& text, QWidget* parent) {   // a row's name, the same width in every section
    auto* l = new QLabel(text, parent);
    l->setFixedWidth(kLabelW);
    return l;
}

QComboBox* make_combo(QWidget* parent, const char* name, std::initializer_list<Str> items) {
    auto* c = new QComboBox(parent);
    c->setObjectName(QString::fromLatin1(name));
    for (const Str s : items) c->addItem(qtr(s));
    c->setMaximumWidth(kComboW);
    return c;
}

// The thin line between two sections: one device pixel (a 1 px high fill comes out as one or two of them at 150 %, by where it lands)
class RuleLine : public QWidget {
public:
    explicit RuleLine(QWidget* parent) : QWidget(parent) { setFixedHeight(2); }   // room for the pixel row wherever it lands

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setPen(QPen(style::colour(style::ui().rule), 0));   // cosmetic: one device pixel
        p.drawLine(0, 1, width(), 1);
    }
};

// The sections' scroll area: as high as its content, at most what leaves room on the screen for the rows around it; never narrower than its content
class ScrollColumn : public QScrollArea {
public:
    using QScrollArea::QScrollArea;
    QSize minimumSizeHint() const override {   // there is no horizontal scroll bar: nothing may be cut on the right
        const QSize base = QScrollArea::minimumSizeHint();
        if (!widget()) return base;
        return {widget()->minimumSizeHint().width() + style()->pixelMetric(QStyle::PM_ScrollBarExtent) + 2, base.height()};
    }
    QSize sizeHint() const override {
        if (!widget()) return QScrollArea::sizeHint();
        const QScreen* s = screen() ? screen() : QGuiApplication::primaryScreen();
        const int avail = s ? s->availableGeometry().height() : 900;
        const int cap = std::max(200, int(avail * 0.9) - 190);   // the preset row, the foot and the frame's own
        const QSize c = widget()->sizeHint();
        return {c.width() + style()->pixelMetric(QStyle::PM_ScrollBarExtent) + 2, std::min(c.height(), cap) + 2};
    }
};

}  // namespace

// Plan 16b task 4 (R15, R17): the export's picture (null: a grey field) with the PNG over it, laid where watermark_rect puts it. A drag on the
// PNG moves it (the guide at the picture's middle while dragging, centre_snap, dropped_at on release); a drag on its corner handle (the
// corner opposite the anchored one) sizes it, the aspect kept, kWatermarkMinPx at least, inside the picture. It edits the dialog's `wm`
// and says `changed` on release; it never touches the photo's settings. Property "guide": true while a move is dragged.
class WmPreview : public QWidget {
public:
    WmPreview(ExportWatermark& wm, std::function<void()> changed, QWidget* parent)
        : QWidget(parent), wm_(wm), changed_(std::move(changed)) {
        setMouseTracking(true);
        setProperty("guide", false);
    }
    void set_picture(const QImage& p) { picture_ = p, update(); }
    void set_frame(PxSize f) { frame_ = f, update(); }
    void set_mark(const WatermarkPng* png) {
        mark_ = png ? QImage(png->rgba.data(), png->w, png->h, png->w * 4, QImage::Format_RGBA8888).copy() : QImage();
        update();
    }
    void fit(double aspect) {   // the biggest box of this shape inside kPreviewW x kPreviewH
        const bool wide = aspect >= double(kPreviewW) / kPreviewH;
        setFixedSize(wide ? kPreviewW : std::max(1, int(std::lround(kPreviewH * aspect))),
                     wide ? std::max(1, int(std::lround(kPreviewW / aspect))) : kPreviewH);
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::SmoothPixmapTransform);
        p.fillRect(rect(), style::colour(style::ui().plot));
        if (!picture_.isNull()) {   // fix round 1 (M1): the picture's own shape, letterboxed in the box (the placement below is the box's, the export's shape)
            const QSize s = picture_.size().scaled(size(), Qt::KeepAspectRatio);
            p.drawImage(QRect(QPoint((width() - s.width()) / 2, (height() - s.height()) / 2), s), picture_);
        }
        if (!mark_.isNull() && frame_.w > 0) {
            const QRectF r = widget_rect(rect_now());
            p.setOpacity(wm_.opacity / 100.0);
            p.drawImage(r, mark_);
            p.setOpacity(1);
            p.setPen(style::colour(theme::kAccent, 0.9));
            p.setBrush(Qt::NoBrush);
            p.drawRect(r);
            const QPointF h = widget_point(handle_of(rect_now()));
            p.setBrush(style::colour(0xFFFFFF));
            p.setPen(style::colour(0x000000, 0.8));
            p.drawRect(QRectF(h.x() - 3, h.y() - 3, 6, 6));
        }
        if (moving_) {   // the picture's middle: where the mark snaps
            p.setPen(QPen(style::colour(theme::kAccent), 1, Qt::DashLine));
            p.drawLine(QPointF(width() / 2.0, 0), QPointF(width() / 2.0, height()));
        }
        p.setPen(style::colour(style::ui().rule));
        p.setBrush(Qt::NoBrush);
        p.drawRect(rect().adjusted(0, 0, -1, -1));
    }
    void mousePressEvent(QMouseEvent* e) override {
        if (e->button() != Qt::LeftButton || mark_.isNull() || frame_.w <= 0) return;
        const QPointF m = frame_point(e->position());
        const PxRect r = rect_now();
        const QPointF h = handle_of(r);
        const double reach = kHandle * scale();
        if (std::abs(m.x() - h.x()) <= reach && std::abs(m.y() - h.y()) <= reach) {
            sizing_ = true, start_ = r;
        } else if (m.x() >= r.x && m.x() < r.x + r.w && m.y() >= r.y && m.y() < r.y + r.h) {
            moving_ = true, dragged_ = false, press_ = e->position(), start_ = r, grab_ = {m.x() - r.x, m.y() - r.y}, drag_ = r;
            setProperty("guide", true);
        }
        update();
    }
    void mouseMoveEvent(QMouseEvent* e) override {
        if (frame_.w <= 0 || mark_.isNull()) return;
        const QPointF m = frame_point(e->position());
        if (moving_) {
            if (!dragged_ && (e->position() - press_).manhattanLength() < QApplication::startDragDistance()) return;   // a click is not a drag
            dragged_ = true;
            PxRect r = start_;
            r.x = std::clamp(int(std::lround(m.x() - grab_.x())), 0, std::max(0, frame_.w - r.w));
            r.y = std::clamp(int(std::lround(m.y() - grab_.y())), 0, std::max(0, frame_.h - r.h));
            if (const std::optional<int> x = centre_snap(r, frame_, watermark_snap_px(frame_))) r.x = *x;
            drag_ = r;
            update();
        } else if (sizing_) {
            wm_.size = watermark_size_ratio(int(std::lround(width_for(m))), frame_);
            update();
        } else {
            const PxRect r = rect_now();
            const QPointF h = handle_of(r);
            const double reach = kHandle * scale();
            const bool on_handle = std::abs(m.x() - h.x()) <= reach && std::abs(m.y() - h.y()) <= reach;
            const bool on_mark = m.x() >= r.x && m.x() < r.x + r.w && m.y() >= r.y && m.y() < r.y + r.h;
            setCursor(on_handle ? Qt::SizeFDiagCursor : on_mark ? Qt::SizeAllCursor : Qt::ArrowCursor);
        }
    }
    void mouseReleaseEvent(QMouseEvent* e) override {
        if (e->button() != Qt::LeftButton) return;
        if (moving_ && dragged_) wm_ = dropped_at(wm_, drag_, frame_);
        const bool was = moving_ || sizing_;
        moving_ = sizing_ = false;
        setProperty("guide", false);
        update();
        if (was) changed_();
    }

private:
    double scale() const { return width() > 0 ? double(frame_.w) / width() : 1; }   // frame px per preview px
    QPointF frame_point(QPointF p) const { return {p.x() * scale(), p.y() * scale()}; }
    QPointF widget_point(QPointF f) const { return {f.x() / scale(), f.y() / scale()}; }
    QRectF widget_rect(const PxRect& r) const {
        const double k = scale();
        return {r.x / k, r.y / k, r.w / k, r.h / k};
    }
    PxSize mark_px() const { return watermark_px(wm_.size, {mark_.width(), mark_.height()}, frame_); }
    PxRect rect_now() const {   // while a move is dragged: where the mark is held
        return moving_ ? drag_ : watermark_rect(wm_, mark_px(), frame_);
    }
    // the corner opposite the anchored one: the handle (the bottom centre's: the top right)
    QPointF handle_of(const PxRect& r) const {
        switch (wm_.pos) {
            case WmPos::TopLeft: return {double(r.x + r.w), double(r.y + r.h)};
            case WmPos::TopRight: return {double(r.x), double(r.y + r.h)};
            case WmPos::BottomLeft: return {double(r.x + r.w), double(r.y)};
            case WmPos::BottomRight: return {double(r.x), double(r.y)};
            case WmPos::BottomCentre: break;
        }
        return {double(r.x + r.w), double(r.y)};
    }
    // The width the handle at `m` asks for: the distances from the fixed point (the anchored corner, the bottom centre's middle) along both
    // axes, the larger one (the aspect is kept), at least kWatermarkMinPx and no more than keeps the mark inside the picture.
    double width_for(QPointF m) const {
        const double a = double(mark_.width()) / std::max(1, mark_.height());
        const PxRect r = start_;
        const double fw = frame_.w, fh = frame_.h;
        double dx, dy, room_x, room_y;   // the distance asked, and the room to the picture's edge
        switch (wm_.pos) {
            case WmPos::TopLeft: dx = m.x() - r.x, dy = m.y() - r.y, room_x = fw - r.x, room_y = fh - r.y; break;
            case WmPos::TopRight: dx = r.x + r.w - m.x(), dy = m.y() - r.y, room_x = r.x + r.w, room_y = fh - r.y; break;
            case WmPos::BottomLeft: dx = m.x() - r.x, dy = r.y + r.h - m.y(), room_x = fw - r.x, room_y = r.y + r.h; break;
            case WmPos::BottomRight: dx = r.x + r.w - m.x(), dy = r.y + r.h - m.y(), room_x = r.x + r.w, room_y = r.y + r.h; break;
            default: {   // BottomCentre: grows both ways from the middle, upwards
                const double cx = r.x + r.w / 2.0;
                dx = 2 * (m.x() - cx), dy = r.y + r.h - m.y(), room_x = 2 * std::min(cx, fw - cx), room_y = r.y + r.h;
            }
        }
        const double room = std::min(room_x, room_y * a);
        return std::min(std::max(std::max(dx, dy * a), double(kWatermarkMinPx)), std::max(room, double(kWatermarkMinPx)));
    }

    ExportWatermark& wm_;
    std::function<void()> changed_;
    QImage picture_, mark_;
    PxSize frame_;
    bool moving_ = false, sizing_ = false, dragged_ = false;   // dragged_: the press moved past the drag threshold
    QPointF press_;
    PxRect start_, drag_;
    QPointF grab_;
};

// ResizeMode::Canvas: the sizes offered, in the "canvas" box's order; and the finished picture's height in the dialog
constexpr PxSize kCanvases[] = {{1080, 1440}, {1080, 1350}, {1080, 1920}};
constexpr int kCanvasShown = 200;

// One section: its header (the object name sec_*), the toggle in it and the body that folds
struct ExportDialog::Section {
    QWidget* head = nullptr;
    QToolButton* toggle = nullptr;
    QWidget* body = nullptr;
};

ExportDialog::~ExportDialog() = default;

ExportDialog::ExportDialog(QWidget* parent, ExportDialogInput in)
    : QDialog(parent), photo_(in.photo), tokens_(in.tokens), photo_w_(in.photo_w), photo_h_(in.photo_h), picture_(in.picture), border_style_(in.border_style),
      border_x_(in.border_x), border_y_(in.border_y), presets_(in.presets), count_(in.count), wm_(in.watermark) {
    ask_folder = [this](const std::filesystem::path& start) -> std::optional<std::filesystem::path> {
        const QString dir = QFileDialog::getExistingDirectory(this, qtr(Str::ExportFolder), shown(start));
        if (dir.isEmpty()) return std::nullopt;
        return std::filesystem::path(QDir::toNativeSeparators(dir).toStdWString());
    };
    ask_preset_name = [this]() -> std::optional<std::wstring> {
        QInputDialog box(this);
        box.setWindowTitle(qtr(Str::PresetNewTitle));
        box.setLabelText(qtr(Str::ExportName));
        box.setOkButtonText(qtr(Str::Ok));
        box.setCancelButtonText(qtr(Str::Cancel));
        box.setTextValue(QString());   // makes the line edit
        if (QLineEdit* line = box.findChild<QLineEdit*>()) line->setMaxLength(int(ExportPresetStore::kMaxName));   // the store's limit
        const bool ok = box.exec() == QDialog::Accepted;
        const QString name = box.textValue();
        if (!ok || name.trimmed().isEmpty()) return std::nullopt;
        return name.toStdWString();
    };
    confirm_remove = [this](const std::wstring& name) {   // a question box, the answer No by default (Esc too)
        QMessageBox box(QMessageBox::Question, qtr(Str::PresetRemove), qtr(Str::PresetRemoveAsk).arg(QString::fromStdWString(name)), QMessageBox::NoButton, this);
        box.setTextFormat(Qt::PlainText);
        QPushButton* yes = box.addButton(qtr(Str::PresetRemove), QMessageBox::AcceptRole);
        QPushButton* no = box.addButton(qtr(Str::Cancel), QMessageBox::RejectRole);
        box.setDefaultButton(no);
        box.setEscapeButton(no);
        box.exec();
        return box.clickedButton() == yes;
    };
    tell_is_photo = [this] { refusal_box(qtr(Str::ErrorExportIsPhoto), this)->exec(); };
    example_timer_ = new QTimer(this);
    example_timer_->setSingleShot(true);
    example_timer_->setInterval(300);
    connect(example_timer_, &QTimer::timeout, this, &ExportDialog::show_example);
    build(in);
    // every value row, the Preset box included: the wheel goes on to the scroll area, and does not take the focus
    for (QWidget* w : findChildren<QWidget*>()) {
        if (!qobject_cast<QComboBox*>(w) && !qobject_cast<QAbstractSpinBox*>(w) && !qobject_cast<QSlider*>(w)) continue;
        w->installEventFilter(this);
        if (w->focusPolicy() == Qt::WheelFocus) w->setFocusPolicy(Qt::StrongFocus);
    }
}

bool ExportDialog::eventFilter(QObject* o, QEvent* e) {
    if (e->type() != QEvent::Wheel) return QDialog::eventFilter(o, e);
    e->ignore();   // filtered and not accepted: Qt offers it to the parent
    return true;
}

void ExportDialog::showEvent(QShowEvent* e) {
    note_size();    // shown again: a drag since
    fit_height();   // before QDialog centres it (Qt's own first size stops at 2/3 of the screen)
    QDialog::showEvent(e);
}

// Read before the content changes (the layout then resizes the window itself). Not resizeEvent: it cannot tell a drag from the layout.
void ExportDialog::note_size() {
    if (!fitted_.isValid()) return;
    if (width() != fitted_.width()) person_.setWidth(width());
    if (height() != fitted_.height()) person_.setHeight(height());
}

void ExportDialog::fit_height() {
    const QScreen* s = screen() ? screen() : QGuiApplication::primaryScreen();
    if (!s) return;
    const QSize work = s->availableGeometry().size();
    const QSize want = sizeHint().boundedTo(QSize(work.width(), int(work.height() * 0.9)));
    resize(person_.expandedTo(want));   // a folded section gives its room back; a size the person dragged stays
    fitted_ = size();
}

void ExportDialog::build(const ExportDialogInput& in) {
    loading_ = true;
    setObjectName(QStringLiteral("export_dialog"));
    setWindowTitle(qtr(Str::ExportTitle));
    auto* top = new QVBoxLayout(this);
    top->setSpacing(8);

    preset_row_ = new QWidget(this);
    build_preset_row(preset_row_);
    top->addWidget(preset_row_);
    preset_note_ = new QLabel(this);
    preset_note_->setObjectName(QStringLiteral("preset_note"));
    preset_note_->setTextFormat(Qt::PlainText);
    preset_note_->setWordWrap(true);
    top->addWidget(preset_note_);
    preset_row_->setVisible(presets_ != nullptr);

    auto* scroll = new ScrollColumn(this);
    scroll_ = scroll;
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setMinimumHeight(160);
    column_ = new QWidget;
    column_->setObjectName(QStringLiteral("export_sections"));
    scroll->setWidget(column_);
    auto* col = new QVBoxLayout(column_);
    col->setContentsMargins(0, 0, 8, 0);
    col->setSpacing(8);
    const auto add_section = [&](Str title, const char* name, bool open) -> QWidget* {
        if (!sections_.empty()) col->addWidget(new RuleLine(column_));
        auto sec = std::make_unique<Section>();
        sec->head = new QWidget(column_);
        sec->head->setObjectName(QString::fromLatin1(name));
        sec->toggle = new QToolButton(sec->head);
        sec->toggle->setText(qtr(title));
        sec->toggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        sec->toggle->setArrowType(open ? Qt::DownArrow : Qt::RightArrow);
        sec->toggle->setAutoRaise(true);
        sec->toggle->setFont(style::font(theme::kAppFont, QFont::DemiBold));
        auto* h = new QHBoxLayout(sec->head);
        h->setContentsMargins(0, 0, 0, 0);
        h->addWidget(sec->toggle);
        h->addStretch(1);
        col->addWidget(sec->head);
        sec->body = new QWidget(column_);
        sec->body->setVisible(open);
        col->addWidget(sec->body);
        const int index = int(sections_.size());
        connect(sec->toggle, &QToolButton::clicked, this, [this, index] { set_section_open(index, !sections_[size_t(index)]->body->isVisibleTo(this)); });
        QWidget* body = sec->body;
        sections_.push_back(std::move(sec));
        return body;
    };
    build_location(add_section(Str::SecLocation, "sec_location", true));
    build_naming(add_section(Str::SecNaming, "sec_naming", true));
    build_file(add_section(Str::SecFile, "sec_file", true));
    build_sizing(add_section(Str::SecSizing, "sec_sizing", true));
    build_metadata(add_section(Str::SecExportMetadata, "sec_metadata", false));
    col->addWidget(new RuleLine(column_));
    build_watermark(column_);
    col->addWidget(sections_.back()->head);
    col->addWidget(sections_.back()->body);
    col->addStretch(1);
    top->addWidget(scroll, 1);
    wm_preview_->set_picture(in.picture);

    background_ = new QCheckBox(qtr(Str::ExportInBackground), this);   // plan 31 task 7
    background_->setObjectName(QStringLiteral("background"));
    top->addWidget(background_);
    open_after_ = new QCheckBox(qtr(Str::ExportOpenFolder), this);   // plan 29 task 3 (decision 5): the dialog's foot
    open_after_->setObjectName(QStringLiteral("open_after"));
    top->addWidget(open_after_);
    auto* buttons = new QDialogButtonBox(this);
    export_button_ = buttons->addButton(count_ > 1 ? qtr(Str::ExportCountTitle).arg(qulonglong(count_)) : qtr(Str::ExportTitle), QDialogButtonBox::AcceptRole);
    buttons->addButton(qtr(Str::Cancel), QDialogButtonBox::RejectRole);   // Esc rejects too (QDialog)
    top->addSpacing(4);
    top->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, this, &ExportDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    load_settings(in.settings);   // loading_ is still true: the rows are set, nothing acts yet
    refresh_presets(std::string());
    // every row acts from here on
    const auto act = [this] { refresh(); };
    for (QCheckBox* b : {default_path_, choose_later_, subfolder_on_, leave_gps_, leave_serials_, open_after_}) connect(b, &QCheckBox::toggled, this, act);
    connect(keep_grain_, &QCheckBox::toggled, this, act);
    connect(subfolder_, &QLineEdit::textChanged, this, act);
    connect(folder_edit_, &QLineEdit::textEdited, this, [this](const QString& t) {
        folder_ = std::filesystem::path(t.toStdWString());
        refresh();
    });
    connect(folder_edit_, &QLineEdit::editingFinished, this, [this] {   // left empty: show the folder the export goes to
        if (folder_.empty() && !default_path_->isChecked()) folder_edit_->setText(shown(default_export_dir(photo_, format(), false)));
        refresh();
    });
    connect(default_path_, &QCheckBox::clicked, this, [this](bool on) { default_path_kept_ = on; });   // the person's own click
    connect(template_, &QLineEdit::textChanged, this, [this] {
        if (loading_) return;
        const QSignalBlocker blocked(rule_);
        rule_->setCurrentIndex(rule_of(template_->text().toStdWString()));
        refresh();
    });
    for (QSpinBox* s : {seq_start_, seq_digits_}) connect(s, &QSpinBox::valueChanged, this, act);
    for (QComboBox* c : {collision_, ext_case_, format_, meta_include_}) connect(c, &QComboBox::currentIndexChanged, this, act);
    connect(rule_, &QComboBox::activated, this, [this](int i) { pick_rule(i); });
    connect(bits_box_, &QComboBox::activated, this, [this](int i) {
        bits_ = i == 1 ? 16 : 8;
        refresh();
    });
    connect(space_, &QComboBox::activated, this, [this](int i) {   // only a pick in the box changes the requested space (setCurrentIndex sends no activated)
        requested_ = ExportSpace(i);
        refresh();
    });
    connect(folder_choose_, &QPushButton::clicked, this, [this] {
        const std::filesystem::path start = folder_.empty() ? default_export_dir(photo_, format(), false) : folder_;
        const std::optional<std::filesystem::path> dir = ask_folder ? ask_folder(start) : std::nullopt;
        if (!dir || dir->empty()) return;
        folder_ = *dir;
        loading_ = true;   // one refresh for the folder and the check
        default_path_->setChecked(false);
        loading_ = false;
        refresh();
    });
    connect(resize_mode_, &QComboBox::activated, this, [this](int) {
        // a box still at 0 starts at the photo's own size in the unit shown, so the pick shows its effect at once
        if (photo_w_ > 0 && photo_h_ > 0) {
            const double per = px_per(unit_shown_, ppi_->value());
            const auto fill = [&](QDoubleSpinBox* b, int px) {
                if (b->value() == 0) b->setValue(unit_shown_ == SizeUnit::Px ? px : std::round(px / per * 100) / 100);
            };
            const ResizeMode m = ResizeMode(resize_mode_->currentIndex());
            fill(width_, m == ResizeMode::Dimensions ? std::max(photo_w_, photo_h_) : photo_w_);
            fill(height_, m == ResizeMode::Dimensions ? std::min(photo_w_, photo_h_) : photo_h_);
            fill(edge_, m == ResizeMode::ShortEdge ? std::min(photo_w_, photo_h_) : std::max(photo_w_, photo_h_));
            if (mp_->value() == 0) mp_->setValue(std::round(double(photo_w_) * photo_h_ / 1e4) / 100);   // the photo's own, two decimals
        }
        refresh();
    });
    connect(resize_mode_, &QComboBox::currentIndexChanged, this, act);
    connect(resize_unit_, &QComboBox::activated, this, [this](int i) { set_unit(SizeUnit(i)); });
    for (QDoubleSpinBox* b : {width_, height_, edge_, mp_, percent_}) connect(b, &QDoubleSpinBox::valueChanged, this, act);
    connect(ppi_, &QSpinBox::valueChanged, this, act);
    connect(canvas_, &QComboBox::activated, this, [this](int i) {
        if (i < int(std::size(kCanvases))) {
            const QSignalBlocker w(canvas_w_), h(canvas_h_);
            canvas_w_->setValue(kCanvases[i].w), canvas_h_->setValue(kCanvases[i].h);
        }
        refresh();
    });
    connect(ground_, &QComboBox::activated, this, act);
    for (QSpinBox* b : {canvas_w_, canvas_h_}) connect(b, &QSpinBox::valueChanged, this, act);
    connect(margin_, &QDoubleSpinBox::valueChanged, this, act);
    connect(preset_, &QComboBox::activated, this, [this](int i) {
        const std::string id = preset_->itemData(i).toString().toStdString();
        if (!id.empty()) apply_preset(id);
    });
    connect(preset_add_, &QPushButton::clicked, this, [this] {
        if (!presets_) return;
        const std::optional<std::wstring> name = ask_preset_name ? ask_preset_name() : std::nullopt;
        if (!name) return;
        try {
            const std::string id = presets_->add(*name, settings()).id;
            preset_error_.clear();
            refresh_presets(id);
        } catch (const std::exception& e) {
            preset_error_ = qtr(Str::PresetsNotSaved) + QString::fromUtf8(e.what());
        }
        refresh();
    });
    connect(preset_update_, &QPushButton::clicked, this, [this] {
        if (!presets_ || preset_->currentIndex() < 0) return;
        const std::string id = preset_->currentData().toString().toStdString();
        try {
            presets_->update(id, settings());
            preset_error_.clear();
        } catch (const std::exception& e) {
            preset_error_ = qtr(Str::PresetsNotSaved) + QString::fromUtf8(e.what());
        }
        refresh();
    });
    connect(preset_remove_, &QPushButton::clicked, this, [this] {
        if (!presets_ || preset_->currentIndex() < 0) return;
        const std::string id = preset_->currentData().toString().toStdString();
        const std::optional<ExportPreset> p = presets_->find(id);
        if (!p || !(confirm_remove && confirm_remove(p->name))) return;
        try {
            presets_->remove(id);
            preset_error_.clear();
            refresh_presets(std::string());
        } catch (const std::exception& e) {
            preset_error_ = qtr(Str::PresetsNotSaved) + QString::fromUtf8(e.what());
        }
        refresh();
    });
    loading_ = false;
    refresh();
}

void ExportDialog::build_preset_row(QWidget* into) {
    auto* h = new QHBoxLayout(into);
    h->setContentsMargins(0, 0, 0, 0);
    h->setSpacing(8);
    h->addWidget(name_label(qtr(Str::ExportPreset), into));
    h->addSpacing(kColumnGap - h->spacing());   // the box starts on the sections' field column
    preset_ = new QComboBox(into);
    preset_->setObjectName(QStringLiteral("preset"));
    preset_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    preset_->setMinimumWidth(300);   // the longest built-in name, whole
    h->addWidget(preset_, 1);
    preset_add_ = new QPushButton(qtr(Str::PresetAdd), into);
    preset_add_->setObjectName(QStringLiteral("preset_add"));
    preset_update_ = new QPushButton(qtr(Str::ExportPresetUpdate), into);
    preset_update_->setObjectName(QStringLiteral("preset_update"));
    preset_remove_ = new QPushButton(qtr(Str::PresetRemove), into);
    preset_remove_->setObjectName(QStringLiteral("preset_remove"));
    for (QPushButton* b : {preset_add_, preset_update_, preset_remove_}) h->addWidget(b);
}

void ExportDialog::build_location(QWidget* body) {
    auto* f = new QFormLayout(body);
    f->setContentsMargins(0, 0, 0, 4);
    f->setHorizontalSpacing(10);
    f->setVerticalSpacing(8);
    folder_edit_ = new QLineEdit(body);   // made in the rows' order: the Tab order
    folder_edit_->setObjectName(QStringLiteral("folder"));
    folder_choose_ = new QPushButton(qtr(Str::ExportChoose), body);
    folder_choose_->setObjectName(QStringLiteral("folder_choose"));
    default_path_ = new QCheckBox(qtr(Str::ExportDefaultPath), body);   // plan 29 task 3 (decision 3)
    default_path_->setObjectName(QStringLiteral("default_path"));
    default_path_->setToolTip(qtr(Str::ExportDefaultPathTip));
    choose_later_ = new QCheckBox(qtr(Str::ExportChooseLater), body);   // plan 31 R3
    choose_later_->setObjectName(QStringLiteral("choose_later"));
    auto* folder_row = new QHBoxLayout;
    folder_row->setSpacing(8);
    folder_row->addWidget(folder_edit_, 1);
    folder_row->addWidget(folder_choose_);
    subfolder_on_ = new QCheckBox(qtr(Str::ExportSubfolder), body);
    subfolder_on_->setObjectName(QStringLiteral("subfolder_on"));
    subfolder_ = new QLineEdit(body);
    subfolder_->setObjectName(QStringLiteral("subfolder"));
    auto* sub_row = new QHBoxLayout;
    sub_row->setSpacing(8);
    sub_row->addWidget(subfolder_on_);
    sub_row->addWidget(subfolder_, 1);
    collision_ = make_combo(body, "collision", {Str::CollAsk, Str::CollNewName, Str::CollOverwrite, Str::CollSkip});   // Collision order
    overwrite_note_ = new QLabel(qtr(Str::OverwriteNote), body);
    overwrite_note_->setObjectName(QStringLiteral("overwrite_note"));
    overwrite_note_->setWordWrap(true);
    f->addRow(name_label(qtr(Str::ExportFolder), body), folder_row);
    f->addRow(name_label(QString(), body), default_path_);
    f->addRow(name_label(QString(), body), choose_later_);
    f->addRow(name_label(QString(), body), sub_row);
    auto* collision_col = new QVBoxLayout;   // the warning under the box: no gap while it is hidden
    collision_col->setSpacing(6);
    collision_col->addWidget(collision_);
    collision_col->addWidget(overwrite_note_);
    f->addRow(name_label(qtr(Str::ExportIfExists), body), collision_col);
}

void ExportDialog::build_naming(QWidget* body) {
    auto* f = new QFormLayout(body);
    f->setContentsMargins(0, 0, 0, 4);
    f->setHorizontalSpacing(10);
    f->setVerticalSpacing(8);
    rule_ = make_combo(body, "rule", {Str::RuleOriginal, Str::RuleTextSeq, Str::RuleDateOriginal, Str::RuleCustom});
    template_ = new QLineEdit(body);
    template_->setObjectName(QStringLiteral("template"));
    auto* tokens_row = new QHBoxLayout;
    tokens_row->setSpacing(6);
    const std::pair<Str, const char*> tokens_shown[] = {{Str::TokenName, "{name}"}, {Str::TokenFilm, "{film}"}, {Str::TokenPaper, "{paper}"},
                                                        {Str::TokenDate, "{date}"}, {Str::TokenCopy, "{copy}"}, {Str::TokenSeq, "{seq}"}};
    for (const auto& [text, token] : tokens_shown) {
        auto* b = new QPushButton(qtr(text), body);
        if (std::string(token) == "{seq}") b->setObjectName(QStringLiteral("token_seq"));
        tokens_row->addWidget(b);
        connect(b, &QPushButton::clicked, this, [this, token] {
            template_->insert(QString::fromLatin1(token));   // at the cursor, over a selection
            template_->setFocus();
        });
    }
    tokens_row->addStretch(1);
    seq_start_ = new QSpinBox(body);
    seq_start_->setObjectName(QStringLiteral("seq_start"));
    seq_start_->setRange(0, kSeqStartMax);
    seq_start_->setMinimumWidth(96);
    seq_digits_ = new QSpinBox(body);
    seq_digits_->setObjectName(QStringLiteral("seq_digits"));
    seq_digits_->setRange(1, kSeqDigitsMax);
    auto* seq_row = new QHBoxLayout;
    seq_row->setSpacing(8);
    seq_row->addWidget(seq_start_);
    seq_row->addSpacing(12);
    seq_row->addWidget(new QLabel(qtr(Str::ExportSeqDigits), body));
    seq_row->addWidget(seq_digits_);
    seq_row->addStretch(1);
    ext_case_ = make_combo(body, "ext_case", {Str::ExtLower, Str::ExtUpper});
    preview_ = new ElideLabel(body, false);   // a long line is cut in the middle, so the "(1 of N)" at its end stays
    preview_->setTextFormat(Qt::PlainText);
    preview_->setObjectName(QStringLiteral("preview"));
    set_ink(preview_, style::ui().secondary_text);
    f->addRow(name_label(qtr(Str::ExportRule), body), rule_);
    f->addRow(name_label(qtr(Str::ExportName), body), template_);
    f->addRow(name_label(QString(), body), tokens_row);
    f->addRow(name_label(qtr(Str::ExportSeqStart), body), seq_row);
    f->addRow(name_label(qtr(Str::ExportExtension), body), ext_case_);
    f->addRow(name_label(QString(), body), preview_);
}

void ExportDialog::build_file(QWidget* body) {
    auto* f = new QFormLayout(body);
    f->setContentsMargins(0, 0, 0, 4);
    f->setHorizontalSpacing(10);
    f->setVerticalSpacing(8);
    format_ = make_combo(body, "format", {Str::ExportJpeg, Str::ExportTiff, Str::ExportPng});   // ImageFormat order
    bits_box_ = make_combo(body, "bits", {Str::Bits8, Str::Bits16});
    space_ = make_combo(body, "space", {Str::SpaceSrgb, Str::SpaceDisplayP3, Str::SpaceAdobeRgb, Str::SpaceProPhoto, Str::SpaceRec709G24});   // ExportSpace order
    quality_ = new QComboBox(body);
    quality_->setObjectName(QStringLiteral("quality"));
    quality_->setMaximumWidth(kComboW);
    for (int q : kJpegQualities) quality_->addItem(QString::number(q));
    f->addRow(name_label(qtr(Str::ExportFormat), body), format_);
    f->addRow(name_label(qtr(Str::ExportBitDepth), body), bits_box_);
    f->addRow(name_label(qtr(Str::ExportColorSpace), body), space_);
    f->addRow(name_label(qtr(Str::JpegQuality), body), quality_);
}

void ExportDialog::build_sizing(QWidget* body) {
    auto* f = new QFormLayout(body);
    f->setContentsMargins(0, 0, 0, 4);
    f->setHorizontalSpacing(10);
    f->setVerticalSpacing(8);
    resize_mode_ = make_combo(body, "resize_mode", {Str::ResizeOriginal, Str::ResizeWidthHeight, Str::ResizeLongEdge, Str::ResizeShortEdge,
                                                    Str::ResizeDimensions, Str::ResizeMegapixels, Str::ResizePercent, Str::ResizeCanvas});   // ResizeMode order
    const auto box = [&](const char* name) {
        auto* b = new QDoubleSpinBox(body);
        b->setObjectName(QString::fromLatin1(name));
        b->setRange(0, kBoxMax);
        b->setMinimumWidth(96);
        return b;
    };
    width_ = box("resize_width");
    height_ = box("resize_height");
    edge_ = box("resize_edge");
    mp_ = box("resize_mp");
    mp_->setRange(0, 250);
    mp_->setDecimals(2);
    mp_->setSuffix(QStringLiteral(" ") + qtr(Str::UnitMp));
    percent_ = box("resize_percent");
    percent_->setRange(1, 1000);
    percent_->setDecimals(1);
    percent_->setSuffix(QStringLiteral(" ") + qtr(Str::UnitPercentSuffix));
    times_ = new QLabel(QStringLiteral(u"×"), body);
    resize_unit_ = make_combo(body, "resize_unit", {Str::SizeUnitPx, Str::SizeUnitIn, Str::SizeUnitCm, Str::SizeUnitMm});
    resize_unit_->setMaximumWidth(80);
    ppi_ = new QSpinBox(body);
    ppi_->setObjectName(QStringLiteral("resize_ppi"));
    ppi_->setRange(kPpiMin, kPpiMax);
    ppi_->setMinimumWidth(96);
    result_ = new QLabel(body);
    result_->setObjectName(QStringLiteral("resize_result"));
    result_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    set_ink(result_, style::ui().secondary_text);
    keep_grain_ = new QCheckBox(qtr(Str::ExportKeepGrain), body);   // R21: on at first; it matters only when the export is smaller
    keep_grain_->setObjectName(QStringLiteral("keep_grain"));
    keep_grain_->setToolTip(qtr(Str::ExportKeepGrainTip));
    auto* size_row = new QHBoxLayout;
    size_row->setSpacing(8);
    for (QWidget* w : {static_cast<QWidget*>(edge_), static_cast<QWidget*>(width_), static_cast<QWidget*>(times_), static_cast<QWidget*>(height_),
                       static_cast<QWidget*>(mp_), static_cast<QWidget*>(percent_), static_cast<QWidget*>(resize_unit_)})
        size_row->addWidget(w);
    size_row->addStretch(1);
    auto* ppi_row = new QHBoxLayout;
    ppi_row->setSpacing(8);
    ppi_row->addWidget(ppi_);
    ppi_row->addWidget(new QLabel(qtr(Str::SizeUnitPpi), body));
    ppi_row->addStretch(1);
    sizing_ = f;
    canvas_ = make_combo(body, "canvas", {Str::CanvasPost34, Str::CanvasPost45, Str::CanvasStory, Str::CanvasCustom});   // kCanvases, then Custom
    const auto side = [&](const char* name) {
        auto* b = new QSpinBox(body);
        b->setObjectName(QString::fromLatin1(name));
        b->setRange(kCanvasMin, kCanvasMax);
        b->setMinimumWidth(80);
        return b;
    };
    canvas_w_ = side("canvas_w"), canvas_h_ = side("canvas_h");
    canvas_times_ = new QLabel(QStringLiteral(u"×"), body);
    ground_ = make_combo(body, "canvas_ground", {Str::BorderWhite, Str::BorderBlack});
    ground_->setMaximumWidth(120);
    margin_ = new QDoubleSpinBox(body);
    margin_->setObjectName(QStringLiteral("canvas_margin"));
    margin_->setRange(0, kCanvasMarginMax);
    margin_->setDecimals(1);
    margin_->setSuffix(QStringLiteral(" ") + qtr(Str::UnitPercentSuffix));
    margin_->setMaximumWidth(96);
    canvas_preview_ = new QLabel(body);
    canvas_preview_->setObjectName(QStringLiteral("canvas_preview"));
    auto* canvas_row = new QHBoxLayout;
    canvas_row->setSpacing(8);
    for (QWidget* w : {static_cast<QWidget*>(canvas_), static_cast<QWidget*>(canvas_w_), static_cast<QWidget*>(canvas_times_), static_cast<QWidget*>(canvas_h_)})
        canvas_row->addWidget(w);
    canvas_row->addStretch(1);
    f->addRow(name_label(qtr(Str::ResizeToFit), body), resize_mode_);
    f->addRow(name_label(QString(), body), size_row);
    f->addRow(name_label(QString(), body), canvas_row);
    f->addRow(name_label(qtr(Str::CanvasGround), body), ground_);
    f->addRow(name_label(qtr(Str::CanvasMargin), body), margin_);
    f->addRow(name_label(QString(), body), canvas_preview_);
    f->addRow(name_label(QString(), body), result_);
    f->addRow(name_label(qtr(Str::ExportResolution), body), ppi_row);
    f->addRow(name_label(QString(), body), keep_grain_);
}

void ExportDialog::build_metadata(QWidget* body) {
    auto* f = new QFormLayout(body);
    f->setContentsMargins(0, 0, 0, 4);
    f->setHorizontalSpacing(10);
    f->setVerticalSpacing(8);
    meta_include_ = make_combo(body, "meta_include", {Str::MetaAll, Str::MetaCopyrightOnly, Str::MetaNone});   // MetaInclude order
    leave_gps_ = new QCheckBox(qtr(Str::MetaLeaveGps), body);
    leave_gps_->setObjectName(QStringLiteral("leave_gps"));
    leave_serials_ = new QCheckBox(qtr(Str::MetaLeaveSerials), body);
    leave_serials_->setObjectName(QStringLiteral("leave_serials"));
    png_meta_note_ = new QLabel(qtr(Str::PngMetaNote), body);
    png_meta_note_->setObjectName(QStringLiteral("png_meta_note"));
    png_meta_note_->setWordWrap(true);
    set_ink(png_meta_note_, style::ui().secondary_text);
    f->addRow(name_label(qtr(Str::MetaInclude), body), meta_include_);
    auto* checks = new QVBoxLayout;   // the PNG note under the boxes: no gap while it is hidden
    checks->setSpacing(8);
    checks->addWidget(leave_gps_);
    checks->addWidget(leave_serials_);
    checks->addWidget(png_meta_note_);
    f->addRow(name_label(QString(), body), checks);
}

void ExportDialog::build_watermark(QWidget* into) {
    // plan 29 task 3 (decision 4): the block opens collapsed. Its header is the toggle (a click opens and closes the details), the file's name or
    // error and the "On" check, so that a watermark that is on can be seen on the closed header. Plan 30 task 4: it is the sixth section (sec_watermark).
    auto sec = std::make_unique<Section>();
    sec->head = new QWidget(into);
    sec->head->setObjectName(QStringLiteral("sec_watermark"));
    wm_toggle_ = new QToolButton(sec->head);
    wm_toggle_->setObjectName(QStringLiteral("wm_toggle"));
    wm_toggle_->setText(qtr(Str::ExportWatermark));
    wm_toggle_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    wm_toggle_->setArrowType(Qt::RightArrow);
    wm_toggle_->setAutoRaise(true);
    wm_toggle_->setFont(style::font(theme::kAppFont, QFont::DemiBold));
    wm_on_ = new QCheckBox(qtr(Str::WmOn), sec->head);
    wm_on_->setObjectName(QStringLiteral("wm_on"));
    wm_details_ = new QWidget(into);
    wm_details_->setObjectName(QStringLiteral("wm_details"));
    wm_details_->setVisible(false);
    auto* choose = new QPushButton(qtr(Str::WmChoose), wm_details_);
    choose->setObjectName(QStringLiteral("wm_choose"));
    wm_file_ = new QLabel(sec->head);
    wm_file_->setObjectName(QStringLiteral("wm_file"));
    wm_file_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);   // a long name is cut at the dialog's edge
    wm_body_ = new QWidget(wm_details_);
    wm_pos_ = new QComboBox(wm_body_);
    wm_pos_->setObjectName(QStringLiteral("wm_pos"));
    for (const Str s : {Str::WmTopLeft, Str::WmTopRight, Str::WmBottomLeft, Str::WmBottomRight, Str::WmBottomCentre}) wm_pos_->addItem(qtr(s));
    wm_x_ = new QSpinBox(wm_body_);
    wm_x_->setObjectName(QStringLiteral("wm_x"));
    wm_y_ = new QSpinBox(wm_body_);
    wm_y_->setObjectName(QStringLiteral("wm_y"));
    wm_opacity_ = new QSlider(Qt::Horizontal, wm_body_);
    wm_opacity_->setObjectName(QStringLiteral("wm_opacity"));
    wm_opacity_->setRange(0, 100);
    wm_opacity_value_ = new QSpinBox(wm_body_);
    wm_opacity_value_->setObjectName(QStringLiteral("wm_opacity_value"));
    wm_opacity_value_->setRange(0, 100);
    wm_opacity_value_->setSuffix(QStringLiteral(" %"));
    wm_preview_ = new WmPreview(wm_, [this] { follow_watermark(); }, wm_body_);
    wm_preview_->setObjectName(QStringLiteral("wm_preview"));
    wm_preview_->fit(photo_w_ > 0 && photo_h_ > 0 ? double(framed().first) / framed().second : 1.5);
    wm_y_label_ = name_label(QString(), wm_body_);
    {   // Fusion fills a slider's groove with Highlight, which stays white when the block is off: dimmed here like the other rows
        QPalette p = wm_opacity_->palette();
        p.setColor(QPalette::Disabled, QPalette::Highlight, style::colour(style::ui().rule));
        wm_opacity_->setPalette(p);
    }
    auto* opacity_row = new QHBoxLayout;
    opacity_row->addWidget(wm_opacity_, 1);
    opacity_row->addWidget(wm_opacity_value_);
    auto* fields = new QFormLayout;
    fields->setHorizontalSpacing(kColumnGap);
    fields->setVerticalSpacing(8);
    fields->addRow(name_label(qtr(Str::WmPosition), wm_body_), wm_pos_);
    fields->addRow(name_label(qtr(Str::WmFromSide), wm_body_), wm_x_);
    fields->addRow(wm_y_label_, wm_y_);
    fields->addRow(name_label(qtr(Str::WmOpacity), wm_body_), opacity_row);
    auto* body = new QHBoxLayout(wm_body_);
    body->setContentsMargins(0, 0, 0, 0);
    body->addLayout(fields, 1);
    body->addWidget(wm_preview_, 0, Qt::AlignTop);
    auto* head = new QHBoxLayout(sec->head);
    head->setContentsMargins(0, 0, 0, 0);
    head->addWidget(wm_toggle_);
    head->addWidget(wm_file_, 1);
    head->addWidget(wm_on_);
    auto* details = new QVBoxLayout(wm_details_);
    details->setContentsMargins(0, 0, 0, 4);
    auto* choose_row = new QHBoxLayout;   // on the field column; outside wm_body_, which is off until a PNG is chosen
    choose_row->setSpacing(0);
    choose_row->addSpacing(kLabelW + kColumnGap);
    choose_row->addWidget(choose);
    choose_row->addStretch(1);
    details->addLayout(choose_row);
    details->addWidget(wm_body_);
    wm_fields_ = fields;
    sec->toggle = wm_toggle_;
    sec->body = wm_details_;
    sections_.push_back(std::move(sec));
    connect(wm_toggle_, &QToolButton::clicked, this, [this] { set_section_open(5, !wm_details_->isVisibleTo(this)); });   // the header's click: open / close the details

    if (!wm_.image.empty()) {   // the saved PNG, read again: a missing or damaged one shows the error and the watermark off
        std::optional<WatermarkPng> p = load_watermark_png(wm_.image);
        if (p) png_ = std::make_unique<WatermarkPng>(std::move(*p));   // an unreadable one keeps the remembered `on` (fix round 1, M2)
    } else wm_.on = false;
    wm_on_->setChecked(wm_.on && png_);
    wm_on_->setEnabled(wm_.image.empty() || png_);   // not while the PNG cannot be read
    wm_opacity_->setValue(wm_.opacity);
    wm_opacity_value_->setValue(wm_.opacity);
    wm_preview_->set_mark(png_.get());
    connect(choose, &QPushButton::clicked, this, [this] {
        const QString start = wm_.image.empty() ? QString() : QString::fromStdWString(wm_.image.parent_path().wstring());
        const QString file = QFileDialog::getOpenFileName(this, qtr(Str::ExportWatermark), start, qtr(Str::WmPngFilter));
        if (!file.isEmpty()) set_watermark_image(std::filesystem::path(file.toStdWString()));
    });
    connect(wm_on_, &QCheckBox::toggled, this, [this](bool on) { wm_.on = on, follow_watermark(); });
    connect(wm_pos_, &QComboBox::currentIndexChanged, this, [this](int i) { wm_.pos = WmPos(i), follow_watermark(); });
    connect(wm_x_, &QSpinBox::valueChanged, this, [this](int v) { wm_.x = px_to_ratio(v, frame_.w), wm_preview_->update(); });
    connect(wm_y_, &QSpinBox::valueChanged, this, [this](int v) { wm_.y = px_to_ratio(v, frame_.h), wm_preview_->update(); });
    connect(wm_opacity_, &QSlider::valueChanged, this, [this](int v) {
        wm_.opacity = v;
        const QSignalBlocker b(wm_opacity_value_);
        wm_opacity_value_->setValue(v);
        wm_preview_->update();
    });
    connect(wm_opacity_value_, &QSpinBox::valueChanged, this, [this](int v) { wm_opacity_->setValue(v); });
}

void ExportDialog::set_section_open(int section, bool open) {
    if (section < 0 || size_t(section) >= sections_.size()) return;
    Section& s = *sections_[size_t(section)];
    if (isVisible()) note_size();
    s.toggle->setArrowType(open ? Qt::DownArrow : Qt::RightArrow);
    s.body->setVisible(open);
    if (!isVisible()) return;
    column_->layout()->activate();
    scroll_->updateGeometry();   // the column's new size reaches the dialog's layout
    layout()->activate();
    fit_height();
    if (!open) return;
    // resize() keeps the top-left corner, so a grown window can end behind the taskbar: moved up (and left) until its frame is in the work area.
    // Not in showEvent: a move() there would stop QDialog from centring it
    const QScreen* on = screen() ? screen() : QGuiApplication::primaryScreen();
    if (!on) return;
    const QRect area = on->availableGeometry(), frame = frameGeometry();
    move(std::max(area.left(), std::min(frame.left(), area.right() + 1 - frame.width())),
         std::max(area.top(), std::min(frame.top(), area.bottom() + 1 - frame.height())));
}

bool ExportDialog::set_watermark_image(const std::filesystem::path& file) {
    std::optional<WatermarkPng> p = load_watermark_png(file);
    wm_.image = file;   // what was chosen; an unreadable one shows its error until another is picked
    if (p) png_ = std::make_unique<WatermarkPng>(std::move(*p));
    else png_.reset();
    if (p) wm_.on = true;   // an unreadable pick leaves the remembered `on` alone
    wm_preview_->set_mark(png_.get());
    {
        const QSignalBlocker b(wm_on_);
        wm_on_->setChecked(wm_.on && png_);
    }
    wm_on_->setEnabled(bool(p));
    follow_watermark();
    return bool(p);
}

// The enabled states, the file's name or its error, the px boxes of this export's size and the preview, all from wm_ and frame_.
void ExportDialog::follow_watermark() {
    const bool have = bool(png_);
    wm_body_->setEnabled(wm_.on && have && frame_.w > 0 && frame_.h > 0);
    const bool broken = !wm_.image.empty() && !have;
    set_ink(wm_file_, broken ? theme::danger_text(light()) : style::ui().secondary_text);
    wm_file_->setText(broken ? qtr(Str::ErrorWatermarkImage)
                             : have ? QString::fromStdWString(wm_.image.filename().wstring()) : qtr(Str::WmNoFile));
    const bool top = wm_.pos == WmPos::TopLeft || wm_.pos == WmPos::TopRight;
    wm_y_label_->setText(qtr(top ? Str::WmFromTop : Str::WmFromBottom));
    wm_fields_->setRowVisible(wm_x_, wm_.pos != WmPos::BottomCentre);
    const auto show = [&](QSpinBox* b, double ratio, int extent) {   // the stored ratio in px of this export's size (R16)
        const QSignalBlocker blocked(b);
        b->setRange(0, std::max(0, extent));
        b->setValue(ratio_to_px(ratio, extent));
    };
    show(wm_x_, wm_.x, frame_.w), show(wm_y_, wm_.y, frame_.h);
    {
        const QSignalBlocker blocked(wm_pos_);
        wm_pos_->setCurrentIndex(int(wm_.pos));
    }
    wm_preview_->set_frame(frame_);
    wm_preview_->update();
}

ImageFormat ExportDialog::format() const { return ImageFormat(std::clamp(format_->currentIndex(), 0, 2)); }

int ExportDialog::bits() const { return format() == ImageFormat::Jpeg ? 8 : bits_; }

ExportResize ExportDialog::resize_now() const {
    ExportResize r;
    r.mode = ResizeMode(resize_mode_->currentIndex());
    r.unit = unit_shown_;
    r.width = width_->value(), r.height = height_->value(), r.edge = edge_->value();
    r.ppi = ppi_->value();
    r.megapixels = mp_->value();
    r.percent = percent_->value();
    r.canvas_w = canvas_w_->value(), r.canvas_h = canvas_h_->value();
    r.canvas_margin = margin_->value();
    r.canvas_black = ground_->currentIndex() == 1;
    return r;
}

ExportSettings ExportDialog::settings() const {
    ExportSettings s;
    s.default_path = default_path_->isChecked();
    s.folder = folder_;
    s.choose_later = choose_later_->isChecked();
    s.subfolder_on = subfolder_on_->isChecked();
    s.subfolder = subfolder_->text().toStdWString();
    s.collision = Collision(collision_->currentIndex());
    s.tmpl = template_->text().toStdWString();
    s.seq_start = seq_start_->value();
    s.seq_digits = seq_digits_->value();
    s.ext_upper = ext_case_->currentIndex() == 1;
    s.format = format();
    s.bits = bits_;
    s.quality = kJpegQualities[std::clamp(quality_->currentIndex(), 0, int(std::size(kJpegQualities)) - 1)];
    s.space = requested_;
    s.resize = resize_now();
    s.keep_grain = keep_grain_->isChecked();
    s.include = MetaInclude(meta_include_->currentIndex());
    s.leave_gps = leave_gps_->isChecked();
    s.leave_serials = leave_serials_->isChecked();
    s.open_after = open_after_->isChecked();
    s.background = background_->isChecked();
    return s;
}

ExportWatermark ExportDialog::watermark() const {
    ExportWatermark c = wm_;
    if (!wm_.image.empty() && !png_) c.on = false;   // this export lays nothing; the remembered `on` is kept (saved_on, M2)
    return c;
}

std::optional<bool> ExportDialog::saved_on() const {
    if (!wm_.image.empty() && !png_) return wm_.on;
    return std::nullopt;
}

std::optional<bool> ExportDialog::default_path_kept() const { return default_path_kept_; }

std::filesystem::path ExportDialog::target() const {
    NameTokens t = tokens_;
    ExportSettings s = settings();
    if (s.choose_later) {   // the folder is asked at Export; until then the one it starts in stands for it
        s.default_path = false;
        s.folder = later_folder_.empty() ? default_export_dir(photo_, format(), false) : later_folder_;
    }
    t.seq = seq_text(s.seq_start, 0, s.seq_digits);
    const std::filesystem::path p = export_path(s, photo_, t);
    // a typed folder is asked too: with a subfolder, \\server\Trip would pass as a share
    if (!s.default_path && !s.folder.empty() && !full_path(s.folder)) return {};
    return full_path(p.parent_path()) ? p : std::filesystem::path();
}

std::wstring ExportDialog::example() const {
    const std::filesystem::path p = target();
    if (p.empty()) return {};
    const ExportSettings s = settings();
    std::error_code ec;
    const bool there = !(s.choose_later && later_folder_.empty()) && std::filesystem::exists(p, ec);   // no folder yet: no disk to ask
    std::filesystem::path name = p.filename();
    if (there && s.collision == Collision::NewName) {
        try {
            name = collision_target(p, Collision::NewName).path.filename();
        } catch (const std::exception&) {
        }
    }
    std::wstring line = L"\u2192 ";
    if (s.subfolder_on && !export_name(s.subfolder, NameTokens{}).empty()) line += (p.parent_path().filename() / name).wstring();
    else line += name.wstring();
    if (there) line += L" " + qtr(Str::ExampleExists).arg(QString::fromStdWString(p.filename().wstring())).toStdWString();
    if (count_ > 1) line += L" " + qtr(Str::ExportFirstOf).arg(qulonglong(count_)).toStdWString();
    return line;
}

void ExportDialog::accept() {
    later_folder_.clear();
    if (target().empty() || !size_ok_) return;   // Export is off then
    if (choose_later_->isChecked()) {   // R3: cancelled (or no full path): the dialog stays
        const std::filesystem::path start = folder_.empty() ? default_export_dir(photo_, format(), false) : folder_;
        const std::optional<std::filesystem::path> dir = ask_folder ? ask_folder(start) : std::nullopt;
        if (!dir || !full_path(*dir)) return;
        later_folder_ = *dir;
    }
    QDialog::accept();
}

void ExportDialog::load_settings(const ExportSettings& s) {
    const bool was = loading_;
    loading_ = true;
    default_path_->setChecked(s.default_path);
    default_path_kept_ = s.default_path;
    choose_later_->setChecked(s.choose_later);
    folder_ = s.folder;
    subfolder_on_->setChecked(s.subfolder_on);
    subfolder_->setText(QString::fromStdWString(s.subfolder));
    collision_->setCurrentIndex(int(s.collision));
    template_->setText(QString::fromStdWString(s.tmpl));
    rule_->setCurrentIndex(rule_of(s.tmpl));
    seq_start_->setValue(s.seq_start);
    seq_digits_->setValue(s.seq_digits);
    ext_case_->setCurrentIndex(s.ext_upper ? 1 : 0);
    format_->setCurrentIndex(int(s.format));
    bits_ = s.bits == 16 ? 16 : 8;
    requested_ = s.space;
    quality_->setCurrentIndex(1);   // 95
    for (size_t i = 0; i < std::size(kJpegQualities); ++i)
        if (kJpegQualities[i] == s.quality) quality_->setCurrentIndex(int(i));
    unit_shown_ = s.resize.unit;
    resize_mode_->setCurrentIndex(int(s.resize.mode));
    resize_unit_->setCurrentIndex(int(s.resize.unit));
    for (QDoubleSpinBox* b : {width_, height_, edge_}) b->setDecimals(s.resize.unit == SizeUnit::Px ? 0 : 2);
    width_->setValue(s.resize.width), height_->setValue(s.resize.height), edge_->setValue(s.resize.edge);
    mp_->setValue(s.resize.megapixels);
    percent_->setValue(s.resize.percent);
    canvas_w_->setValue(s.resize.canvas_w), canvas_h_->setValue(s.resize.canvas_h);
    canvas_->setCurrentIndex(int(std::find_if(std::begin(kCanvases), std::end(kCanvases), [&](PxSize c) {
        return c.w == canvas_w_->value() && c.h == canvas_h_->value();
    }) - std::begin(kCanvases)));
    margin_->setValue(s.resize.canvas_margin);
    ground_->setCurrentIndex(s.resize.canvas_black ? 1 : 0);
    ppi_->setValue(std::clamp(s.resize.ppi, kPpiMin, kPpiMax));
    keep_grain_->setChecked(s.keep_grain);
    meta_include_->setCurrentIndex(int(s.include));
    leave_gps_->setChecked(s.leave_gps);
    leave_serials_->setChecked(s.leave_serials);
    open_after_->setChecked(s.open_after);
    background_->setChecked(s.background);
    loading_ = was;
    refresh();
}

void ExportDialog::pick_rule(int rule) {
    if (rule >= 0 && rule < int(std::size(kStarters))) template_->setText(QString::fromStdWString(kStarters[rule]));
}

void ExportDialog::apply_preset(const std::string& id) {
    if (!presets_) return;
    const std::optional<ExportPreset> p = presets_->find(id);
    if (!p) return;
    ExportSettings s = p->settings;
    s.background = background_->isChecked();   // plan 31 task 7: how to export, not what: a preset leaves it
    load_settings(s);   // the watermark is not in a preset
    refresh_presets(id);
    refresh();
}

// The Preset box: the built-in presets, a line, the person's; `select` (an id) shown, else nothing shown
void ExportDialog::refresh_presets(const std::string& select) {
    if (!presets_) return;
    const QSignalBlocker blocked(preset_);
    preset_->clear();
    for (const ExportPreset& p : builtin_export_presets()) preset_->addItem(QString::fromStdWString(p.name), QString::fromStdString(p.id));
    if (!presets_->list().empty()) preset_->insertSeparator(preset_->count());
    for (const ExportPreset& p : presets_->list()) preset_->addItem(QString::fromStdWString(p.name), QString::fromStdString(p.id));
    preset_->setCurrentIndex(-1);
    for (int i = 0; i < preset_->count(); ++i)
        if (!select.empty() && preset_->itemData(i).toString().toStdString() == select) preset_->setCurrentIndex(i);
}

void ExportDialog::set_unit(SizeUnit u) {   // the same size, in u: v px_per(old) / px_per(new)
    const double k = px_per(unit_shown_, ppi_->value()) / px_per(u, ppi_->value());
    unit_shown_ = u;
    loading_ = true;
    for (QDoubleSpinBox* b : {width_, height_, edge_}) {
        const double v = b->value() * k;
        b->setDecimals(u == SizeUnit::Px ? 0 : 2);
        b->setValue(u == SizeUnit::Px ? std::round(v) : v);
    }
    loading_ = false;
    refresh();
}

QImage ExportDialog::on_canvas() const {
    const ExportResize r = resize_now();
    const double k = double(kCanvasShown * 3) / r.canvas_h;   // sharp up to 300 %
    QImage out(std::max(1, int(std::lround(r.canvas_w * k))), kCanvasShown * 3, QImage::Format_RGB32);
    BorderSettings b;
    b.style = border_style_;
    const std::array<uint8_t, 3> g = canvas_ground(r, b);
    out.fill(qRgb(g[0], g[1], g[2]));
    // the photo's shape with its border: the picture's own (it has the border), else the render's
    const QSizeF shape = !picture_.isNull() ? QSizeF(picture_.size()) : photo_w_ > 0 && photo_h_ > 0 ? QSizeF(framed().first, framed().second) : QSizeF(3, 2);
    const double m = canvas_margin_px(r) * k;
    const QSizeF at = shape.scaled(out.width() - 2 * m, out.height() - 2 * m, Qt::KeepAspectRatio);
    const QRectF to(QPointF((out.width() - at.width()) / 2, (out.height() - at.height()) / 2), at);
    QPainter p(&out);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    if (picture_.isNull()) p.fillRect(to, style::colour(0x808080));
    else {
        if (border_style_ == "slide" && r.canvas_black) {   // the picture's light ground stays out: the mount lies on black
            const double side = to.width() * kMountShare, round = to.width() * kMountCornerShare;
            QPainterPath mount;
            mount.addRoundedRect(QRectF(to.center() - QPointF(side, side) / 2, QSizeF(side, side)), round, round);
            p.setRenderHint(QPainter::Antialiasing);
            p.setClipPath(mount);
        }
        p.drawImage(to, picture_);
    }
    return out;
}

// The sizing rows: the boxes enabled for the mode, the result line, Export off for a size that is refused, Keep grain size only for a smaller one
void ExportDialog::follow_resize() {
    const ExportResize r = resize_now();
    const bool canvas = r.mode == ResizeMode::Canvas, on = r.mode != ResizeMode::Original && !canvas;
    const bool box = r.mode == ResizeMode::WidthHeight || r.mode == ResizeMode::Dimensions;
    const bool mp = r.mode == ResizeMode::Megapixels, pct = r.mode == ResizeMode::Percent;
    sizing_->setRowVisible(1, !canvas);   // the other modes' boxes; first: a row shown shows every box in it
    sizing_->setRowVisible(2, canvas);
    resize_unit_->setEnabled(on && !mp && !pct);
    ppi_->setEnabled(true);   // F2: the file's DPI in every mode
    for (QWidget* w : {static_cast<QWidget*>(width_), static_cast<QWidget*>(height_), static_cast<QWidget*>(times_)}) {
        w->setVisible(box);
        w->setEnabled(on);
    }
    edge_->setVisible(!box && !mp && !pct && !canvas);
    for (QWidget* w : {static_cast<QWidget*>(ground_), static_cast<QWidget*>(margin_), static_cast<QWidget*>(canvas_preview_)}) sizing_->setRowVisible(w, canvas);
    for (QWidget* w : {static_cast<QWidget*>(canvas_w_), static_cast<QWidget*>(canvas_h_), static_cast<QWidget*>(canvas_times_)})
        w->setVisible(canvas && canvas_->currentIndex() == int(std::size(kCanvases)));
    edge_->setEnabled(on);
    mp_->setVisible(mp);
    percent_->setVisible(pct);
    const bool known = photo_w_ > 0 && photo_h_ > 0;
    const auto [bw, bh] = framed();   // plan 35: the asked sizes are the finished file's, its film border included
    const auto [w, h] = known ? export_size(bw, bh, r) : canvas ? std::pair{r.canvas_w, r.canvas_h} : std::pair{0, 0};
    size_ok_ = !known || export_size_allowed(photo_w_, photo_h_, {w, h});   // R20: an enlarge over the limit is refused here
    keep_grain_->setEnabled(known && (w < bw || h < bh));                  // R21: it matters when the export is smaller
    frame_ = {w, h};
    set_ink(result_, size_ok_ ? style::ui().secondary_text : theme::danger_text(light()));
    if (canvas) {
        const QImage p = on_canvas();
        QPixmap shown = QPixmap::fromImage(p);
        shown.setDevicePixelRatio(double(p.height()) / kCanvasShown);
        canvas_preview_->setPixmap(shown);
        wm_preview_->set_picture(p);
    } else {
        wm_preview_->set_picture(picture_);
    }
    wm_preview_->fit(canvas ? double(w) / h : known ? double(bw) / bh : 1.5);
    if (!known) result_->setText(canvas ? QStringLiteral(u"%1 × %2 px").arg(w).arg(h) : QString());
    else if (!size_ok_) result_->setText(qtr(Str::ErrorExportTooLarge));
    else if (border_x_ < 0 && !canvas) result_->setText(QStringLiteral(u"%1 × %2 px").arg(photo_w_).arg(photo_h_));   // the file's size is not known here
    else result_->setText(QStringLiteral(u"%1 × %2 → %3 × %4 px").arg(photo_w_).arg(photo_h_).arg(w).arg(h));
    follow_watermark();
}

// Every enabled state, text and line from the rows (the rows are the truth; nothing here changes one but the shown bit depth and colour space)
void ExportDialog::refresh() {
    if (loading_) return;
    const ImageFormat f = format();
    const bool jpeg = f == ImageFormat::Jpeg, png = f == ImageFormat::Png;
    {   // File Settings
        const QSignalBlocker b(bits_box_);
        bits_box_->setCurrentIndex(bits() == 16 ? 1 : 0);
    }
    bits_box_->setEnabled(!jpeg);
    quality_->setEnabled(jpeg);
    auto* items = static_cast<QStandardItemModel*>(space_->model());   // QComboBox's own model
    for (int i = 0; i < space_->count(); ++i) items->item(i)->setEnabled(space_allowed(ExportSpace(i), f, bits()));
    {   // the requested space whenever the format allows it (TIFF 16 brings a requested ProPhoto RGB back), else sRGB
        const QSignalBlocker b(space_);
        space_->setCurrentIndex(int(space_allowed(requested_, f, bits()) ? requested_ : ExportSpace::sRGB));
    }
    // Export Location
    const bool def = default_path_->isChecked(), later = choose_later_->isChecked();
    default_path_->setEnabled(!later);
    folder_choose_->setEnabled(!later);
    folder_edit_->setEnabled(!def && !later);

    if (!folder_edit_->hasFocus()) {
        const std::filesystem::path shown_dir = def ? default_export_dir(photo_, f, true)
                                                    : folder_.empty() ? default_export_dir(photo_, f, false) : folder_;
        const QString text = shown(shown_dir);
        if (folder_edit_->text() != text) {
            const QSignalBlocker b(folder_edit_);
            folder_edit_->setText(text);
        }
    }
    subfolder_->setEnabled(subfolder_on_->isChecked());
    overwrite_note_->setVisible(collision_->currentIndex() == int(Collision::Overwrite));
    set_ink(overwrite_note_, theme::danger_text(light()));
    // File Naming: the Extension box names the format's own extension (the table's texts say .jpg)
    const QString ext = QString::fromStdWString(std::wstring(with_format(L"x", f, false).extension().wstring().substr(1)));
    ext_case_->setItemText(0, qtr(Str::ExtLower).replace(QStringLiteral(".jpg"), QStringLiteral(".") + ext));
    ext_case_->setItemText(1, qtr(Str::ExtUpper).replace(QStringLiteral(".JPG"), QStringLiteral(".") + ext.toUpper()));
    // the line reads the disk (a \\server folder can take seconds): not at every typed character
    if (folder_edit_->hasFocus() || subfolder_->hasFocus() || template_->hasFocus()) example_timer_->start();
    else show_example();
    // Metadata
    const bool all = meta_include_->currentIndex() == int(MetaInclude::All);
    leave_gps_->setEnabled(all && !png);
    leave_serials_->setEnabled(all && !png);
    png_meta_note_->setVisible(png);
    // the Preset row
    if (presets_) {
        const bool writable = presets_->writable();
        const std::string id = preset_->currentIndex() >= 0 ? preset_->currentData().toString().toStdString() : std::string();
        const bool mine = !id.empty() && id.rfind("builtin-", 0) != 0;
        preset_add_->setEnabled(writable);
        preset_update_->setEnabled(writable && mine);
        preset_remove_->setEnabled(writable && mine);
        QString note = preset_error_;
        if (note.isEmpty() && !writable) note = qtr(presets_->read_error() ? Str::PresetsUnreadable : Str::PresetsNewer);
        preset_note_->setText(note);
        preset_note_->setVisible(!note.isEmpty());
        set_ink(preset_note_, preset_error_.isEmpty() ? style::ui().secondary_text : theme::danger_text(light()));
    } else {
        preset_note_->setVisible(false);
    }
    follow_resize();
    export_button_->setEnabled(!target().empty() && size_ok_);
}

void ExportDialog::show_example() {
    example_timer_->stop();
    const bool no_folder = target().empty();   // why Export is off
    set_ink(preview_, no_folder ? theme::danger_text(light()) : style::ui().secondary_text);
    preview_->setText(no_folder ? qtr(Str::ErrorExportFolder) : QString::fromStdWString(example()));
}

std::unique_ptr<QMessageBox> replace_box(const std::filesystem::path& p, QWidget* parent) {
    auto box = std::make_unique<QMessageBox>(QMessageBox::Warning, qtr(Str::ReplaceTitle),
                                             qtr(Str::ReplaceText).arg(QString::fromStdWString(p.filename().wstring())),
                                             QMessageBox::NoButton, parent);
    box->setTextFormat(Qt::PlainText);
    box->addButton(qtr(Str::ReplaceButton), QMessageBox::AcceptRole);
    QPushButton* cancel = box->addButton(qtr(Str::Cancel), QMessageBox::RejectRole);
    box->setDefaultButton(cancel);
    box->setEscapeButton(cancel);
    return box;
}

std::unique_ptr<QMessageBox> collision_box(const std::filesystem::path& p, QWidget* parent, std::optional<size_t> remaining) {
    // a long name has no space to break at: cut in the middle, so the box never clips it
    const QString name = QFontMetrics(QApplication::font("QMessageBox")).elidedText(QString::fromStdWString(p.filename().wstring()), Qt::ElideMiddle, 360);
    auto box = std::make_unique<QMessageBox>(QMessageBox::Warning, qtr(Str::CollisionTitle), qtr(Str::CollisionText).arg(name), QMessageBox::NoButton, parent);
    box->setTextFormat(Qt::PlainText);
    box->addButton(qtr(Str::CollisionUseNew), QMessageBox::AcceptRole);
    box->addButton(qtr(Str::ReplaceButton), QMessageBox::DestructiveRole);
    QPushButton* skip = box->addButton(qtr(Str::CollSkip), QMessageBox::RejectRole);
    box->setDefaultButton(skip);
    box->setEscapeButton(skip);
    if (remaining) box->addButton(qtr(Str::CollisionStop), QMessageBox::ActionRole);
    if (remaining.value_or(0) > 0) {   // the box owns it
        auto* all = new QCheckBox(qtr(Str::CollisionApplyAll).arg(qulonglong(*remaining)));
        all->setObjectName(QStringLiteral("apply_all"));
        box->setCheckBox(all);
    }
    return box;
}

Collision collision_answer(const QMessageBox& box) {
    const QMessageBox::ButtonRole role = box.buttonRole(box.clickedButton());
    return role == QMessageBox::AcceptRole ? Collision::NewName : role == QMessageBox::DestructiveRole ? Collision::Overwrite : Collision::Skip;
}

std::optional<ExportChoice> ask_export(QWidget* parent, ExportDialogInput in,
                                       const std::function<bool(const std::filesystem::path&)>& is_original,
                                       const std::function<Collision(const std::filesystem::path&)>& ask,
                                       const std::function<void(ExportDialog&)>& drive) {
    const std::filesystem::path photo = in.photo;
    const bool many = in.count > 1;
    ExportDialog d(parent, std::move(in));
    for (;;) {
        if (drive) drive(d);
        else d.exec();
        if (d.result() != QDialog::Accepted) return std::nullopt;
        ExportChoice c;
        c.settings = d.settings();
        c.watermark = d.watermark();
        c.saved_on = d.saved_on();
        c.default_path_kept = d.default_path_kept();
        c.later_folder = d.chosen_folder();
        c.path = d.target();
        c.decided = c.settings.collision;
        std::error_code ec;
        const bool there = std::filesystem::exists(c.path, ec);
        if (c.decided == Collision::Ask)   // no clash: nothing to ask; a run asks for each of its clashes itself
            c.decided = many || !there ? Collision::NewName : ask ? ask(c.path) : Collision::Skip;
        if (c.decided == Collision::Overwrite && export_refused(c.path, photo, is_original)) {   // never over a photo (T6-R1); the dialog again
            if (d.tell_is_photo) d.tell_is_photo();
            continue;
        }
        return c;
    }
}

// Defined here beside ask_export, with replace_box and error_box (lut_dialog.cpp stays free of the main window).
std::optional<LutChoice> ask_lut(QWidget* parent, const RenderSettings& s, const std::filesystem::path& start,
                                 const LutChoice& last, const std::filesystem::path& photo,
                                 const std::vector<std::filesystem::path>& photo_folders) {
    LutDialog d(parent, start, last, s.exposure_ev);
    if (QLabel* note = d.findChild<QLabel*>(QStringLiteral("note"))) {   // a read-out: one step back in the grey hierarchy
        QPalette grey = note->palette();
        for (const QPalette::ColorGroup g : {QPalette::Active, QPalette::Inactive})
            grey.setColor(g, QPalette::WindowText, style::colour(style::ui().secondary_text));
        note->setPalette(grey);
    }
    const auto is_open_photo = [&](const std::filesystem::path& p) {
        std::error_code ec;
        return !photo.empty() && std::filesystem::equivalent(p, photo, ec);
    };
    std::optional<LutChoice> chosen = lut_loop(
        [&]() -> std::optional<LutChoice> {
            if (d.exec() != QDialog::Accepted) return std::nullopt;
            return d.choice();
        },
        [](const std::filesystem::path& p) {
            std::error_code ec;
            return std::filesystem::exists(p, ec);
        },
        [&](const std::filesystem::path& p) { return in_photo_folder(p, photo_folders); },
        is_open_photo,
        [&](const std::filesystem::path& p) {
            const std::unique_ptr<QMessageBox> box = replace_box(p, parent);
            box->exec();
            return box->buttonRole(box->clickedButton()) == QMessageBox::AcceptRole;
        },
        [&](const std::filesystem::path& p) {
            refusal_box(qtr(is_open_photo(p) ? Str::ErrorExportIsPhoto : Str::ErrorLutPhotoFolder), parent)->exec();
        });
    if (chosen) {   // the folder only now: a refusal or a cancel leaves none behind
        std::error_code ec;   // on failure the write itself reports the error
        std::filesystem::create_directories(chosen->path.parent_path(), ec);
    }
    return chosen;
}

}  // namespace otaru::app
