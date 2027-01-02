// app_export_dialog (plan 30 task 4, R3..R9, R12): the new export dialog made and driven, never shown, never a native dialog (the folder window, the preset
// name box and the remove question are hooks). A photo that is only named, a QTemporaryDir for the files and the presets file. `--design <folder>` also writes
// the design pictures (EN and KO, Dark Gray and Light Gray).
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFontDatabase>
#include <QImage>
#include <QLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include <QScreen>
#include <QScrollBar>
#include <QSpinBox>
#include <QWheelEvent>
#include <QStandardItemModel>
#include <QTemporaryDir>
#include <QTimer>
#include <QToolButton>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>

#include "app/export_dialog.hpp"
#include "app/qtr.hpp"
#include "app/strings.hpp"
#include "app/style.hpp"
#include "app/theme.hpp"
#include "engine/paths.hpp"
#include "tests/check.hpp"

using namespace otaru::app;
using otaru::ImageFormat;
using otaru::ExportSpace;
namespace fs = std::filesystem;

namespace {

const NameTokens kTokens{L"a", L"Portra 400", L"Portra Endura", L"2026-01-12"};

template <class T>
T* get(QWidget& d, const char* name) {
    T* w = d.findChild<T*>(QString::fromLatin1(name));
    if (!w) std::fprintf(stderr, "no widget %s\n", name);
    CHECK(w);
    return w;
}

QString qs(std::wstring_view s) { return QString::fromStdWString(std::wstring(s)); }
QString arrow(const QString& s) { return QString(QChar(0x2192)) + QChar(' ') + s; }

struct Setup {
    fs::path photo;
    ExportSettings settings;
    ExportWatermark wm;
    int w = 6000, h = 4000;
    ExportPresetStore* presets = nullptr;
};

std::unique_ptr<ExportDialog> make(const Setup& s) {
    ExportDialogInput in;
    in.photo = s.photo;
    in.tokens = kTokens;
    in.settings = s.settings;
    in.watermark = s.wm;
    in.photo_w = s.w, in.photo_h = s.h;
    in.presets = s.presets;
    return std::make_unique<ExportDialog>(nullptr, std::move(in));
}

void pick(QComboBox* c, int i) {   // as a person's pick: the index, then activated
    c->setCurrentIndex(i);
    emit c->activated(i);
}

QAbstractButton* export_button(ExportDialog& d) {
    QDialogButtonBox* box = d.findChild<QDialogButtonBox*>();
    for (QAbstractButton* b : box->buttons())
        if (box->buttonRole(b) == QDialogButtonBox::AcceptRole) return b;
    return nullptr;
}

fs::path touch(const fs::path& p) {
    fs::create_directories(p.parent_path());
    std::ofstream(p) << "x";
    return p;
}

// ---- sections: the order, the open ones, Metadata and Watermark folded
void test_sections(const fs::path& root) {
    Setup s;
    s.photo = root / L"p1" / L"RAW" / L"a.ARW";
    auto d = make(s);
    QStringList names;
    for (QWidget* w : d->findChildren<QWidget*>(QRegularExpression(QStringLiteral("^sec_"))))
        names << w->objectName();
    CHECK_EQ(names.join(' ').toStdString(), std::string("sec_location sec_naming sec_file sec_sizing sec_metadata sec_watermark"));
    CHECK(get<QLineEdit>(*d, "template")->isVisibleTo(d.get()));            // Naming open
    CHECK(get<QComboBox>(*d, "format")->isVisibleTo(d.get()));              // File Settings open
    CHECK(get<QComboBox>(*d, "resize_mode")->isVisibleTo(d.get()));         // Image Sizing open
    CHECK(get<QLineEdit>(*d, "folder")->isVisibleTo(d.get()));              // Location open
    CHECK(!get<QCheckBox>(*d, "leave_gps")->isVisibleTo(d.get()));          // Metadata folded
    CHECK(!get<QWidget>(*d, "wm_details")->isVisibleTo(d.get()));           // Watermark folded
    d->set_section_open(4, true);
    d->set_section_open(5, true);
    CHECK(get<QCheckBox>(*d, "leave_gps")->isVisibleTo(d.get()));
    CHECK(get<QWidget>(*d, "wm_details")->isVisibleTo(d.get()));
    d->set_section_open(0, false);
    CHECK(!get<QLineEdit>(*d, "folder")->isVisibleTo(d.get()));
    CHECK(!get<QWidget>(*d, "preset_note")->isVisibleTo(d.get()));
    CHECK(!get<QWidget>(*d, "preset")->isVisibleTo(d.get()));   // no presets: the row is off
    CHECK(get<QCheckBox>(*d, "default_path")->toolTip().contains(QStringLiteral("folder above")));   // the Folder row is above the check
}

// ---- the wheel scrolls the column and never changes a row (the Preset box included). A sent event does not travel up the parents (only the mouse's does), so
// "not accepted" is what shows that the row passes it on to the scroll area
void test_wheel(const fs::path& root) {
    ExportPresetStore store(root / L"wheel-presets.json");
    ExportSettings tiff;
    tiff.format = ImageFormat::Tiff;
    store.add(L"Mine", tiff);
    Setup s;
    s.photo = root / L"p11" / L"RAW" / L"a.ARW";
    s.presets = &store;
    auto d = make(s);
    for (int i = 0; i < 6; ++i) d->set_section_open(i, true);
    d->apply_preset("builtin-jpeg-2048");
    const ExportSettings before = d->settings();
    const int preset_before = get<QComboBox>(*d, "preset")->currentIndex();
    QList<QWidget*> rows;
    for (const char* name : {"collision", "meta_include", "preset", "resize_ppi", "quality", "format", "seq_start", "wm_x", "wm_opacity"})
        rows << get<QWidget>(*d, name);
    for (QWidget* w : rows) {
        CHECK(w->focusPolicy() != Qt::WheelFocus);
        for (const int delta : {-120, 120}) {
            QWheelEvent e(QPointF(3, 3), QPointF(3, 3), QPoint(), QPoint(0, delta), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
            QApplication::sendEvent(w, &e);
            CHECK(!e.isAccepted());
            CHECK(d->settings() == before && get<QComboBox>(*d, "preset")->currentIndex() == preset_before);
        }
    }
}

// ---- the smallest size: the Preset row's widgets never overlap, the sections are not cut on the right
void test_smallest(const fs::path& root) {
    ExportPresetStore store(root / L"small-presets.json");
    store.add(L"Mine", ExportSettings{});
    Setup s;
    s.photo = root / L"p12" / L"RAW" / L"a.ARW";
    s.presets = &store;
    for (const Lang lang : {Lang::En, Lang::Ko}) {
        set_language(lang);
        auto d = make(s);
        for (int i = 0; i < 6; ++i) d->set_section_open(i, true);
        d->resize(d->minimumSizeHint());
        d->grab();   // lays everything out
        QList<QRect> row;
        for (const char* name : {"preset", "preset_add", "preset_update", "preset_remove"}) {
            const QWidget* w = get<QWidget>(*d, name);
            row << QRect(w->mapTo(d.get(), QPoint(0, 0)), w->size());
            CHECK(d->rect().contains(row.back()));
        }
        for (int i = 0; i < row.size(); ++i)
            for (int j = i + 1; j < row.size(); ++j) CHECK(!row[i].intersects(row[j]));
        QScrollArea* scroll = d->findChild<QScrollArea*>();
        CHECK(scroll->widget()->minimumSizeHint().width() <= scroll->viewport()->width());
    }
    set_language(Lang::En);
    // laid out but not on the screen: at least 90 % of the work area's height is allowed, and folding keeps the person's size
    auto d = make(s);
    d->setAttribute(Qt::WA_DontShowOnScreen);
    d->show();
    const QSize work = d->screen()->availableGeometry().size();
    CHECK(d->height() >= std::min(d->sizeHint().height(), int(work.height() * 0.9)));
    d->resize(d->width() + 40, d->height() + 20);
    const QSize dragged = d->size();
    d->set_section_open(0, false);
    CHECK(d->size() == dragged);
    d->set_section_open(0, true);
    CHECK(d->size() == dragged);
    d->hide();
    // placed low and to the right, then unfolded: the whole frame stays in the work area (Export / Cancel never behind the taskbar)
    auto low = make(s);
    low->setAttribute(Qt::WA_DontShowOnScreen);
    low->show();
    for (int i = 0; i < 6; ++i) low->set_section_open(i, false);
    low->resize(low->minimumSizeHint());
    const QRect area = low->screen()->availableGeometry();
    low->move(area.right() - 100, area.bottom() - 100);
    for (int i = 0; i < 6; ++i) low->set_section_open(i, true);
    CHECK(area.contains(low->frameGeometry()));
    low->hide();
}

// ---- plan 34: a folded section gives its room back; a side the person dragged is kept
void test_fold_back(const fs::path& root) {
    Setup s;
    s.photo = root / L"p13" / L"RAW" / L"a.ARW";
    const auto shown = [&] {
        auto d = make(s);
        d->setAttribute(Qt::WA_DontShowOnScreen);
        d->show();
        return d;
    };
    {   // unfold, fold, twice: the first size, for the watermark and for Metadata
        auto d = shown();
        const QSize first = d->size();
        for (const int section : {5, 4}) {
            for (int twice = 0; twice < 2; ++twice) {
                d->set_section_open(section, true);
                d->set_section_open(section, false);
                CHECK(d->size() == first);
            }
        }
        d->set_section_open(4, true);   // two sections folded in the other order
        d->set_section_open(5, true);
        const QSize both = d->size();
        CHECK(both.height() >= first.height());
        d->set_section_open(4, false);
        d->set_section_open(5, false);
        CHECK(d->size() == first);
    }
    {   // opened with sections open: folding them shrinks the window
        auto d = shown();
        const int before = d->height();
        for (const int section : {0, 1, 2, 3}) d->set_section_open(section, false);
        CHECK(d->height() < before);
    }
    {   // dragged wider only: the width is kept, the height still follows the sections
        auto d = shown();
        const QSize first = d->size();
        d->set_section_open(5, true);
        d->resize(d->width() + 60, d->height());
        d->set_section_open(5, false);
        CHECK(d->width() == first.width() + 60);
        CHECK(d->height() == first.height());
    }
    {   // made larger before anything: kept through unfold and fold
        auto d = shown();
        d->resize(d->width() + 30, d->height() + 50);
        const QSize dragged = d->size();
        d->set_section_open(5, true);
        d->set_section_open(5, false);
        CHECK(d->size() == dragged);
    }
}

// ---- every setting comes back as it went in
void test_round_trip(const fs::path& root) {
    Setup s;
    s.photo = root / L"p2" / L"RAW" / L"a.ARW";
    s.settings.default_path = false;
    s.settings.folder = root / L"out";
    s.settings.subfolder_on = true;
    s.settings.subfolder = L"Trip";
    s.settings.collision = Collision::Overwrite;
    s.settings.tmpl = L"{date}-{name}";
    s.settings.seq_start = 12, s.settings.seq_digits = 3;
    s.settings.ext_upper = true;
    s.settings.format = ImageFormat::Tiff;
    s.settings.bits = 16;
    s.settings.quality = 90;
    s.settings.space = ExportSpace::AdobeRGB;
    s.settings.resize.mode = ResizeMode::LongEdge;
    s.settings.resize.unit = SizeUnit::Cm;
    s.settings.resize.edge = 12.5;
    s.settings.resize.ppi = 240;
    s.settings.keep_grain = false;
    s.settings.include = MetaInclude::CopyrightOnly;
    s.settings.leave_gps = false, s.settings.leave_serials = false;
    s.settings.open_after = true;
    auto d = make(s);
    const ExportSettings got = d->settings();
    CHECK(got == s.settings);
    Setup m = s;   // the other modes' values too
    m.settings.resize = ExportResize{};
    m.settings.resize.mode = ResizeMode::Megapixels, m.settings.resize.megapixels = 6.5;
    auto dm = make(m);
    CHECK(dm->settings().resize == m.settings.resize);
    m.settings.resize.mode = ResizeMode::Percent, m.settings.resize.percent = 40;
    CHECK(make(m)->settings().resize == m.settings.resize);
    m.settings.resize.mode = ResizeMode::Dimensions, m.settings.resize.width = 3000, m.settings.resize.height = 2000;
    CHECK(make(m)->settings().resize == m.settings.resize);
    ExportWatermark wm;   // the watermark is not in the settings
    wm.on = false;
    Setup w = s;
    w.wm = wm;
    CHECK(make(w)->watermark() == wm);
}

// ---- plan 31 task 7: "Export in background" - off at first, one photo or many; a preset neither stores nor changes it
void test_background_box(const fs::path& root) {
    const fs::path file = root / L"presets-bg" / L"export-presets.json";
    fs::create_directories(file.parent_path());
    ExportPresetStore store(file);
    Setup s;
    s.photo = root / L"p23" / L"RAW" / L"a.ARW";
    s.presets = &store;
    auto d = make(s);
    QCheckBox* box = get<QCheckBox>(*d, "background");
    CHECK(box->text() == QStringLiteral("Export in background") && !box->isChecked() && !d->settings().background);
    box->setChecked(true);
    CHECK(d->settings().background);
    d->apply_preset("builtin-jpeg-2048");
    CHECK(box->isChecked());
    d->ask_preset_name = [] { return std::optional<std::wstring>(L"mine"); };
    get<QPushButton>(*d, "preset_add")->click();
    CHECK(store.list().size() == 1);
    std::ifstream in(file, std::ios::binary);
    const std::string text{std::istreambuf_iterator<char>(in), {}};
    CHECK(text.find("\"open_after\"") != std::string::npos && text.find("background") == std::string::npos);
    box->setChecked(false);
    d->apply_preset(store.list()[0].id);
    CHECK(!box->isChecked());
    s.settings.background = true;
    CHECK(get<QCheckBox>(*make(s), "background")->isChecked());   // the last choice comes back
    set_language(Lang::Ko);
    CHECK(get<QCheckBox>(*make(s), "background")->text() == QStringLiteral("백그라운드로 내보내기"));
    set_language(Lang::En);
}

// ---- the Preset row: apply, add, update, remove; the built-in ones are locked; a file that cannot be read is read only
void test_presets(const fs::path& root) {
    const fs::path file = root / L"presets" / L"export-presets.json";
    fs::create_directories(file.parent_path());
    ExportPresetStore store(file);
    Setup s;
    s.photo = root / L"p3" / L"RAW" / L"a.ARW";
    s.presets = &store;
    auto d = make(s);
    QComboBox* preset = get<QComboBox>(*d, "preset");
    QPushButton *add = get<QPushButton>(*d, "preset_add"), *update = get<QPushButton>(*d, "preset_update"), *remove = get<QPushButton>(*d, "preset_remove");
    CHECK(preset->count() == 4 && preset->currentIndex() == -1);   // the three built-in ones, none chosen
    CHECK(add->isEnabled() && !update->isEnabled() && !remove->isEnabled());
    d->set_section_open(5, true);
    ExportWatermark wm = d->watermark();
    d->apply_preset("builtin-jpeg-2048");
    CHECK(preset->currentData().toString() == QStringLiteral("builtin-jpeg-2048"));
    CHECK(d->settings().resize.mode == ResizeMode::LongEdge && d->settings().resize.edge == 2048 && d->settings().quality == 80);
    CHECK(!update->isEnabled() && !remove->isEnabled());   // a built-in one cannot be changed or removed
    CHECK(d->watermark() == wm);                            // a preset does not carry the watermark
    d->apply_preset("builtin-tiff16-adobe");
    CHECK(d->settings().format == ImageFormat::Tiff && d->settings().bits == 16 && d->settings().space == ExportSpace::AdobeRGB);
    // Add: the name from the hook
    d->ask_preset_name = [] { return std::optional<std::wstring>(L"Mine"); };
    get<QComboBox>(*d, "ext_case");
    pick(get<QComboBox>(*d, "format"), 0);
    add->click();
    CHECK(store.list().size() == 1 && store.list()[0].name == L"Mine" && store.list()[0].settings == d->settings());
    CHECK(preset->count() == 6 && preset->currentText() == QStringLiteral("Mine"));   // 3 + the line + 1
    {
        ExportPresetStore again(file);   // it is in the file, not only in memory
        CHECK(again.list().size() == 1 && again.list()[0].settings == d->settings());
    }
    CHECK(update->isEnabled() && remove->isEnabled());
    // Update: the rows now written over the preset
    pick(get<QComboBox>(*d, "quality"), 4);
    update->click();
    CHECK(store.list()[0].settings.quality == 80 && store.list()[0].settings == d->settings());
    // another name is refused by the store (an empty name): the note says so, nothing added
    d->ask_preset_name = [] { return std::optional<std::wstring>(std::wstring(100, L'x')); };
    add->click();
    CHECK(store.list().size() == 1 && get<QLabel>(*d, "preset_note")->isVisibleTo(d.get()) && !get<QLabel>(*d, "preset_note")->text().isEmpty());
    // Remove: asks first; No leaves it
    int asked = 0;
    d->confirm_remove = [&](const std::wstring& name) {
        ++asked;
        return name == L"Nope";
    };
    remove->click();
    CHECK(asked == 1 && store.list().size() == 1);
    d->confirm_remove = [&](const std::wstring& name) {
        ++asked;
        return name == L"Mine";
    };
    remove->click();
    CHECK(asked == 2 && store.list().empty() && preset->count() == 4 && preset->currentIndex() == -1 && !remove->isEnabled());
    // read only: a file this program cannot read
    const fs::path bad = root / L"presets" / L"bad.json";
    std::ofstream(bad) << "{ not json";
    ExportPresetStore ro(bad);
    Setup r = s;
    r.presets = &ro;
    auto dr = make(r);
    CHECK(!ro.writable() && !get<QPushButton>(*dr, "preset_add")->isEnabled());
    CHECK(get<QLabel>(*dr, "preset_note")->isVisibleTo(dr.get()) && get<QLabel>(*dr, "preset_note")->text() == qs(tr(Str::PresetsUnreadable)));
    // no presets: no row
    Setup n = s;
    n.presets = nullptr;
    {
        auto dn = make(n);
        CHECK(!get<QWidget>(*dn, "preset_add")->isVisibleTo(dn.get()));
    }
    // a newer OTARU's file: read, never written, and the note says why
    const fs::path newer = root / L"presets" / L"newer.json";
    std::ofstream(newer) << "{\"version\":999,\"presets\":[]}";
    ExportPresetStore nw(newer);
    Setup v = s;
    v.presets = &nw;
    auto dv = make(v);
    CHECK(!nw.writable() && !nw.read_error() && !get<QPushButton>(*dv, "preset_add")->isEnabled());
    CHECK(get<QLabel>(*dv, "preset_note")->text() == qs(tr(Str::PresetsNewer)));
}

// ---- Export Location: the default path follows the format, a chosen folder turns it off and stays, the subfolder, the same-name rule
void test_location(const fs::path& root) {
    Setup s;
    s.photo = root / L"p4" / L"RAW" / L"a.ARW";
    auto d = make(s);
    QCheckBox* def = get<QCheckBox>(*d, "default_path");
    QLineEdit* folder = get<QLineEdit>(*d, "folder");
    CHECK(def->isChecked() && !folder->isEnabled());
    CHECK(d->target() == root / L"p4" / L"Export_JPG" / L"a.jpg");
    pick(get<QComboBox>(*d, "format"), 1);
    CHECK(d->target() == root / L"p4" / L"Export_TIFF" / L"a.tif");
    pick(get<QComboBox>(*d, "format"), 2);
    CHECK(d->target() == root / L"p4" / L"Export_PNG" / L"a.png");
    pick(get<QComboBox>(*d, "format"), 0);
    // the folder window
    std::optional<fs::path> start;
    d->ask_folder = [&](const fs::path& p) {
        start = p;
        return std::optional<fs::path>(root / L"chosen");
    };
    get<QPushButton>(*d, "folder_choose")->click();
    CHECK(start && !def->isChecked() && folder->isEnabled() && d->target() == root / L"chosen" / L"a.jpg");
    pick(get<QComboBox>(*d, "format"), 1);
    CHECK(d->target() == root / L"chosen" / L"a.tif");   // the folder stays through a format pick
    d->ask_folder = [](const fs::path&) { return std::nullopt; };   // the window cancelled: nothing changes
    get<QPushButton>(*d, "folder_choose")->click();
    CHECK(d->target() == root / L"chosen" / L"a.tif");
    // app.json keeps the person's word on the check, not the off after Choose... (plan 29 M2)
    CHECK(!d->settings().default_path && d->default_path_kept() == std::optional<bool>(true));
    def->click();
    CHECK(def->isChecked() && d->default_path_kept() == std::optional<bool>(true));
    def->click();
    CHECK(!def->isChecked() && d->default_path_kept() == std::optional<bool>(false));
    // a folder that is not a full path: the example line says why Export is off; a cleared field shows where the file goes
    const auto type = [&](const QString& t) {
        folder->setText(t);
        emit folder->textEdited(t);
    };
    type(QStringLiteral("rel"));
    CHECK(get<QLabel>(*d, "preview")->text() == qs(tr(Str::ErrorExportFolder)) && !export_button(*d)->isEnabled());
    type(QString());
    emit folder->editingFinished();
    CHECK(!folder->text().isEmpty() && export_button(*d)->isEnabled());
    type(QString::fromStdWString((root / L"chosen").wstring()));
    def->setChecked(true);
    CHECK(d->target() == root / L"p4" / L"Export_TIFF" / L"a.tif");
    // the subfolder
    QCheckBox* sub_on = get<QCheckBox>(*d, "subfolder_on");
    QLineEdit* sub = get<QLineEdit>(*d, "subfolder");
    CHECK(!sub->isEnabled());
    sub_on->setChecked(true);
    sub->setText(QStringLiteral("Trip"));
    CHECK(sub->isEnabled() && d->target() == root / L"p4" / L"Export_TIFF" / L"Trip" / L"a.tif");
    CHECK(d->example() == L"\u2192 Trip\\a.tif" || d->example() == L"\u2192 Trip/a.tif");
    sub->setText(QStringLiteral(".."));   // cleans to nothing: no subfolder
    CHECK(d->target() == root / L"p4" / L"Export_TIFF" / L"a.tif");
    // the same-name rule: the order of the box is Collision's, the warning only for Overwrite
    QComboBox* coll = get<QComboBox>(*d, "collision");
    QLabel* note = get<QLabel>(*d, "overwrite_note");
    CHECK(coll->count() == 4 && coll->currentIndex() == int(Collision::NewName) && !note->isVisibleTo(d.get()));
    pick(coll, int(Collision::Overwrite));
    CHECK(note->isVisibleTo(d.get()) && d->settings().collision == Collision::Overwrite && note->text() == qs(tr(Str::OverwriteNote)));
    pick(coll, int(Collision::Skip));
    CHECK(!note->isVisibleTo(d.get()));
    // the dialog makes no folder, whatever is picked or accepted
    pick(get<QComboBox>(*d, "format"), 0);
    d->accept();
    CHECK(d->result() == QDialog::Accepted);
    CHECK(!fs::exists(root / L"p4") && !fs::exists(root / L"chosen"));
}

// ---- File Naming: the rules, the tokens, the numbers, the extension, the example line
void test_naming(const fs::path& root) {
    Setup s;
    s.photo = root / L"p5" / L"RAW" / L"a.ARW";
    auto d = make(s);
    QComboBox* rule = get<QComboBox>(*d, "rule");
    QLineEdit* tmpl = get<QLineEdit>(*d, "template");
    QLabel* preview = get<QLabel>(*d, "preview");
    CHECK(rule->count() == 4 && rule->currentIndex() == 0 && tmpl->text() == QStringLiteral("{name}") && preview->text() == arrow(QStringLiteral("a.jpg")));
    pick(rule, 1);   // Text - Sequence
    CHECK(tmpl->text() == QStringLiteral("Photo-{seq}") && d->target().filename() == L"Photo-1.jpg");
    get<QSpinBox>(*d, "seq_start")->setValue(12);
    get<QSpinBox>(*d, "seq_digits")->setValue(3);
    CHECK(d->target().filename() == L"Photo-012.jpg" && preview->text() == arrow(QStringLiteral("Photo-012.jpg")));
    pick(rule, 2);   // Date - Original name
    CHECK(tmpl->text() == QStringLiteral("{date}-{name}") && d->target().filename() == L"2026-01-12-a.jpg");
    tmpl->setText(QStringLiteral("{name}_{film}"));   // a hand-made template is Custom
    CHECK(rule->currentIndex() == 3 && d->target().filename() == L"a_Portra 400.jpg");
    tmpl->setText(QStringLiteral("{name}"));          // and a starter again names its rule
    CHECK(rule->currentIndex() == 0);
    tmpl->setCursorPosition(int(tmpl->text().size()));
    for (QPushButton* b : d->findChildren<QPushButton*>())
        if (b->objectName() == QStringLiteral("token_seq")) b->click();
    CHECK(tmpl->text() == QStringLiteral("{name}{seq}") && d->target().filename() == L"a012.jpg");
    QComboBox* ext = get<QComboBox>(*d, "ext_case");
    pick(ext, 1);
    CHECK(d->target().filename() == L"a012.JPG" && preview->text() == arrow(QStringLiteral("a012.JPG")));
    // a file there: NewName shows the free name and what is there; Skip and Overwrite show the name itself
    tmpl->setText(QStringLiteral("{name}"));
    pick(ext, 0);
    touch(root / L"p5" / L"Export_JPG" / L"a.jpg");
    pick(get<QComboBox>(*d, "collision"), int(Collision::Skip));   // the line is made again at a change
    pick(get<QComboBox>(*d, "collision"), int(Collision::NewName));
    CHECK(preview->text() == arrow(QString::fromStdWString(L"a-2.jpg ") + qtr(Str::ExampleExists).arg(QStringLiteral("a.jpg"))));
    CHECK(d->example() == preview->text().toStdWString());
    pick(get<QComboBox>(*d, "collision"), int(Collision::Skip));
    CHECK(preview->text() == arrow(QStringLiteral("a.jpg ") + qtr(Str::ExampleExists).arg(QStringLiteral("a.jpg"))));
    pick(get<QComboBox>(*d, "collision"), int(Collision::Ask));
    CHECK(preview->text() == arrow(QStringLiteral("a.jpg ") + qtr(Str::ExampleExists).arg(QStringLiteral("a.jpg"))));
    // {name}-{seq} from 7 with three digits
    tmpl->setText(QStringLiteral("{name}-"));
    tmpl->setCursorPosition(int(tmpl->text().size()));
    d->findChild<QPushButton*>(QStringLiteral("token_seq"))->click();
    get<QSpinBox>(*d, "seq_start")->setValue(7);
    CHECK(tmpl->text() == QStringLiteral("{name}-{seq}") && preview->text() == arrow(QStringLiteral("a-007.jpg")));
}

// ---- File Settings: Format, Bit depth, Color space, Quality
void test_file_settings(const fs::path& root) {
    Setup s;
    s.photo = root / L"p6" / L"RAW" / L"a.ARW";
    s.settings.space = ExportSpace::ProPhotoRGB;
    auto d = make(s);
    QComboBox *format = get<QComboBox>(*d, "format"), *bits = get<QComboBox>(*d, "bits"), *space = get<QComboBox>(*d, "space"), *quality = get<QComboBox>(*d, "quality");
    const auto* items = qobject_cast<QStandardItemModel*>(space->model());
    CHECK(format->count() == 3 && bits->count() == 2 && space->count() == 5 && quality->count() == 5);
    CHECK(!bits->isEnabled() && quality->isEnabled() && bits->currentIndex() == 0);                        // JPEG: 8 bit, a quality
    CHECK(space->currentIndex() == int(ExportSpace::sRGB) && !items->item(3)->isEnabled());              // ProPhoto RGB asked for, sRGB shown
    CHECK(d->settings().space == ExportSpace::ProPhotoRGB);                                                // the request is kept
    pick(format, 1);   // TIFF
    CHECK(bits->isEnabled() && !quality->isEnabled() && bits->currentIndex() == 0 && !items->item(3)->isEnabled());   // 8 bit: no ProPhoto RGB
    pick(bits, 1);
    CHECK(d->settings().bits == 16 && items->item(3)->isEnabled() && space->currentIndex() == int(ExportSpace::ProPhotoRGB));
    pick(format, 2);   // PNG: 16 bit too
    CHECK(bits->isEnabled() && bits->currentIndex() == 1 && items->item(3)->isEnabled());
    CHECK(get<QComboBox>(*d, "ext_case")->itemText(0).contains(QStringLiteral(".png")) && get<QComboBox>(*d, "ext_case")->itemText(1).contains(QStringLiteral(".PNG")));
    pick(format, 0);   // back to JPEG: the pick of the person is kept
    CHECK(bits->currentIndex() == 0 && d->settings().bits == 16 && d->settings().space == ExportSpace::ProPhotoRGB && space->currentIndex() == int(ExportSpace::sRGB));
    pick(space, 1);
    pick(format, 1);
    CHECK(d->settings().space == ExportSpace::DisplayP3);   // only a pick changes the request
    // Tab: Format, Bit depth, Color space, Quality (the rows' order)
    const auto next_tab = [](QWidget* from) {
        for (QWidget* x = from->nextInFocusChain(); x && x != from; x = x->nextInFocusChain())
            if ((x->focusPolicy() & Qt::TabFocus) && x->objectName() != QStringLiteral("qt_scrollarea_viewport")) return x;
        return static_cast<QWidget*>(nullptr);
    };
    pick(format, 0);
    CHECK(next_tab(space) == quality);
    CHECK(next_tab(format) == bits || next_tab(format) == space);   // Bit depth is off for JPEG: no Tab stop (a disabled box takes none)
    pick(format, 1);
    CHECK(next_tab(format) == bits && next_tab(bits) == space);
    // the whole dialog: Preset, Location, Naming, File Settings, Sizing (the rows from the top)
    ExportSettings by_hand = d->settings();
    by_hand.default_path = false, by_hand.subfolder_on = true, by_hand.format = ImageFormat::Tiff;
    by_hand.resize.mode = ResizeMode::LongEdge;
    d->set_settings(by_hand);
    QStringList chain;
    QWidget* first = get<QPushButton>(*d, "preset_add");
    QWidget* x = first;
    do {
        if (x->focusPolicy() & Qt::TabFocus) chain << x->objectName();
        x = x->nextInFocusChain();
    } while (x != first);
    int at = -1;
    for (const char* name : {"preset_add", "folder", "folder_choose", "default_path", "subfolder_on", "subfolder", "collision", "rule", "template",
                             "seq_start", "seq_digits", "ext_case", "format", "bits", "space", "resize_mode", "resize_ppi"}) {
        const int i = int(chain.indexOf(QString::fromLatin1(name)));
        if (i <= at) std::fprintf(stderr, "tab order at %s\n", name);
        CHECK(i > at);
        at = i;
    }
}

// ---- Image Sizing: the new modes, the result line, a size that is too large
void test_sizing(const fs::path& root) {
    Setup s;
    s.photo = root / L"p7" / L"RAW" / L"a.ARW";
    auto d = make(s);
    QComboBox* mode = get<QComboBox>(*d, "resize_mode");
    QLabel* result = get<QLabel>(*d, "resize_result");
    QDoubleSpinBox *mp = get<QDoubleSpinBox>(*d, "resize_mp"), *pct = get<QDoubleSpinBox>(*d, "resize_percent"), *edge = get<QDoubleSpinBox>(*d, "resize_edge");
    QDoubleSpinBox *width = get<QDoubleSpinBox>(*d, "resize_width"), *height = get<QDoubleSpinBox>(*d, "resize_height");
    CHECK(mode->count() == 8);
    const QString same = QStringLiteral(u"6000 × 4000 → ");
    CHECK(result->text() == same + QStringLiteral(u"6000 × 4000 px"));
    pick(mode, int(ResizeMode::Megapixels));   // the box starts at the photo's own 24 MP
    CHECK(mp->isVisibleTo(d.get()) && !edge->isVisibleTo(d.get()) && !pct->isVisibleTo(d.get()) && std::abs(mp->value() - 24.0) < 0.01);
    CHECK(mp->suffix().trimmed() == qs(tr(Str::UnitMp)));
    mp->setValue(6);
    CHECK(result->text() == same + QStringLiteral(u"3000 × 2000 px") && d->settings().resize.megapixels == 6);
    CHECK(!get<QComboBox>(*d, "resize_unit")->isEnabled() && get<QSpinBox>(*d, "resize_ppi")->isEnabled());
    pick(mode, int(ResizeMode::Percent));
    pct->setValue(200);   // larger than the photo
    CHECK(result->text() == same + QStringLiteral(u"12000 × 8000 px") && export_button(*d)->isEnabled());
    pct->setValue(50);
    CHECK(pct->isVisibleTo(d.get()) && !mp->isVisibleTo(d.get()) && result->text() == same + QStringLiteral(u"3000 × 2000 px") && !get<QComboBox>(*d, "resize_unit")->isEnabled());
    pick(mode, int(ResizeMode::Dimensions));
    CHECK(width->isVisibleTo(d.get()) && height->isVisibleTo(d.get()));
    width->setValue(3000);
    height->setValue(2000);
    CHECK(result->text() == same + QStringLiteral(u"3000 × 2000 px"));
    pick(mode, int(ResizeMode::Percent));   // too large: 1000 % of 24 MP is 2.4 billion px
    pct->setValue(1000);
    CHECK(result->text() == qs(tr(Str::ErrorExportTooLarge)) && !export_button(*d)->isEnabled());
    d->accept();
    CHECK(d->result() != QDialog::Accepted);
    pct->setValue(100);
    CHECK(export_button(*d)->isEnabled());
    CHECK(get<QSpinBox>(*d, "resize_ppi")->isEnabled());   // the file's DPI in every mode
}

// ---- For Instagram: the file's exact size, the ground, the margin and the finished picture
void test_canvas(const fs::path& root) {
    ExportDialogInput in;
    in.photo = root / L"p7" / L"RAW" / L"a.ARW";
    in.tokens = kTokens;
    in.photo_w = 6000, in.photo_h = 4000;
    in.picture = QImage(600, 400, QImage::Format_RGB32);
    in.picture.fill(Qt::red);
    ExportDialog d(nullptr, std::move(in));
    QComboBox *mode = get<QComboBox>(d, "resize_mode"), *canvas = get<QComboBox>(d, "canvas"), *ground = get<QComboBox>(d, "canvas_ground");
    QLabel *result = get<QLabel>(d, "resize_result"), *shown = get<QLabel>(d, "canvas_preview");
    QSpinBox *w = get<QSpinBox>(d, "canvas_w"), *h = get<QSpinBox>(d, "canvas_h");
    CHECK(!canvas->isVisibleTo(&d) && !ground->isVisibleTo(&d) && !shown->isVisibleTo(&d));
    pick(mode, int(ResizeMode::Canvas));
    CHECK(canvas->isVisibleTo(&d) && ground->isVisibleTo(&d) && shown->isVisibleTo(&d) && !w->isVisibleTo(&d));
    CHECK(!get<QDoubleSpinBox>(d, "resize_edge")->isVisibleTo(&d));
    CHECK(result->text().endsWith(QStringLiteral(u"1080 × 1440 px")));
    const auto at = [&](double x, double y) {
        const QImage p = shown->pixmap().toImage();
        return p.pixelColor(int(x * (p.width() - 1)), int(y * (p.height() - 1)));
    };
    CHECK(at(0.5, 0.5) == QColor(Qt::red) && at(0, 0) == QColor(Qt::white) && at(0.5, 0.1) == QColor(Qt::white) && at(0.01, 0.5) == QColor(Qt::white));
    pick(ground, 1);
    CHECK(at(0, 0) == QColor(Qt::black) && d.settings().resize.canvas_black);
    get<QDoubleSpinBox>(d, "canvas_margin")->setValue(0);
    CHECK(at(0.01, 0.5) == QColor(Qt::red));
    pick(canvas, 2);
    CHECK(d.settings().resize.canvas_w == 1080 && d.settings().resize.canvas_h == 1920);
    pick(canvas, 3);
    CHECK(w->isVisibleTo(&d) && w->value() == 1080 && h->value() == 1920);
    w->setValue(1350);
    CHECK(result->text().endsWith(QStringLiteral(u"1350 × 1920 px")) && export_button(d)->isEnabled());
    ExportSettings back = d.settings();
    d.set_settings(ExportSettings{});
    CHECK(!canvas->isVisibleTo(&d) && canvas->currentIndex() == 0);
    d.set_settings(back);
    CHECK(canvas->currentIndex() == 3 && w->value() == 1350 && ground->currentIndex() == 1 && d.settings() == back);
}

// ---- Metadata: the two leave-out boxes on at first, off for All-less choices and for PNG
void test_metadata(const fs::path& root) {
    Setup s;
    s.photo = root / L"p8" / L"RAW" / L"a.ARW";
    auto d = make(s);
    d->set_section_open(4, true);
    QComboBox* inc = get<QComboBox>(*d, "meta_include");
    QCheckBox *gps = get<QCheckBox>(*d, "leave_gps"), *ser = get<QCheckBox>(*d, "leave_serials");
    QLabel* note = get<QLabel>(*d, "png_meta_note");
    CHECK(inc->count() == 3 && inc->currentIndex() == 0 && gps->isChecked() && ser->isChecked() && gps->isEnabled() && ser->isEnabled() && !note->isVisibleTo(d.get()));
    pick(inc, int(MetaInclude::None));
    CHECK(!gps->isEnabled() && !ser->isEnabled() && d->settings().include == MetaInclude::None);
    pick(inc, int(MetaInclude::CopyrightOnly));
    CHECK(!gps->isEnabled() && !ser->isEnabled() && d->settings().include == MetaInclude::CopyrightOnly);
    pick(inc, int(MetaInclude::All));
    pick(get<QComboBox>(*d, "format"), 2);   // PNG
    CHECK(!gps->isEnabled() && !ser->isEnabled() && note->isVisibleTo(d.get()) && note->text() == qs(tr(Str::PngMetaNote)));
    pick(get<QComboBox>(*d, "format"), 1);
    CHECK(gps->isEnabled() && ser->isEnabled() && !note->isVisibleTo(d.get()));
    CHECK(d->settings().leave_gps && d->settings().leave_serials);
}

// ---- the same-name box and ask_export
void test_boxes(const fs::path& root) {
    const std::unique_ptr<QMessageBox> box = collision_box(root / L"x" / L"a.jpg", nullptr);
    QAbstractButton *use = nullptr, *replace = nullptr, *skip = nullptr;
    for (QAbstractButton* b : box->buttons()) {
        if (box->buttonRole(b) == QMessageBox::AcceptRole) use = b;
        if (box->buttonRole(b) == QMessageBox::DestructiveRole) replace = b;
        if (box->buttonRole(b) == QMessageBox::RejectRole) skip = b;
    }
    CHECK(use && replace && skip && box->buttons().size() == 3 && box->defaultButton() == skip && box->escapeButton() == skip);
    // a Mac's message boxes have no title
    CHECK((otaru::kMac || box->windowTitle() == qs(tr(Str::CollisionTitle))) && box->text() == qtr(Str::CollisionText).arg(QStringLiteral("a.jpg")));
    CHECK(use->text() == qs(tr(Str::CollisionUseNew)) && replace->text() == qs(tr(Str::ReplaceButton)) && skip->text() == qs(tr(Str::CollSkip)));
    CHECK(!box->isVisible());
    // ask_export: no clash -> as chosen, Ask on a clash asks, Skip comes back as Skip
    Setup s;
    s.photo = root / L"p9" / L"RAW" / L"a.ARW";
    ExportDialogInput in;
    in.photo = s.photo, in.tokens = kTokens, in.photo_w = 6000, in.photo_h = 4000;
    in.settings.collision = Collision::Ask;
    int asked = 0;
    const auto none_owned = [](const fs::path&) { return false; };
    const auto accept = [](ExportDialog& d) { d.accept(); };
    std::optional<ExportChoice> c = ask_export(nullptr, in, none_owned, [&](const fs::path&) { ++asked; return Collision::Overwrite; }, accept);
    CHECK(c && asked == 0 && c->path == root / L"p9" / L"Export_JPG" / L"a.jpg" && c->decided == Collision::NewName);   // nothing there: nothing to ask
    touch(root / L"p9" / L"Export_JPG" / L"a.jpg");
    c = ask_export(nullptr, in, none_owned, [&](const fs::path&) { ++asked; return Collision::Skip; }, accept);
    CHECK(c && asked == 1 && c->decided == Collision::Skip);
    c = ask_export(nullptr, in, none_owned, [&](const fs::path&) { ++asked; return Collision::NewName; }, accept);
    CHECK(c && asked == 2 && c->decided == Collision::NewName && c->path.filename() == L"a.jpg");
    CHECK(!ask_export(nullptr, in, none_owned, {}, [](ExportDialog& d) { d.reject(); }));   // cancelled
    // a photo of the library is never overwritten: the dialog comes again
    in.settings.collision = Collision::Overwrite;
    int runs = 0, told = 0;
    c = ask_export(nullptr, in, [](const fs::path&) { return true; }, {}, [&](ExportDialog& d) {
        d.tell_is_photo = [&] { ++told; };
        ++runs == 1 ? d.accept() : d.reject();
    });
    CHECK(!c && runs == 2 && told == 1);
    CHECK(!fs::exists(root / L"p9" / L"Export_PNG"));   // the dialog made nothing
}

// ---- plan 31 task 4: many photos, the folder chosen at Export, "apply to all"
void test_count_texts(const fs::path& root) {
    Setup s;
    s.photo = root / L"p20" / L"RAW" / L"a.ARW";
    auto one = make(s);
    CHECK(export_button(*one)->text() == qtr(Str::ExportTitle) && qs(one->example()) == arrow(QStringLiteral("a.jpg")));
    ExportDialogInput in;
    in.photo = s.photo, in.tokens = kTokens, in.photo_w = 6000, in.photo_h = 4000, in.count = 12;
    ExportDialog d(nullptr, std::move(in));
    CHECK(export_button(d)->text() == QStringLiteral("Export 12 Photos"));
    CHECK(qs(d.example()) == arrow(QStringLiteral("a.jpg (1 of 12)")));
    set_language(Lang::Ko);
    ExportDialogInput ko;
    ko.photo = s.photo, ko.tokens = kTokens, ko.photo_w = 6000, ko.photo_h = 4000, ko.count = 12;
    ExportDialog k(nullptr, std::move(ko));
    CHECK(export_button(k)->text() == QStringLiteral("사진 12장 내보내기"));
    CHECK(qs(k.example()) == arrow(QStringLiteral("a.jpg (12장 중 첫째)")));
    set_language(Lang::En);
}

void test_count_no_ask_inside(const fs::path& root) {
    ExportDialogInput in;
    in.photo = root / L"p21" / L"RAW" / L"a.ARW", in.tokens = kTokens, in.photo_w = 6000, in.photo_h = 4000, in.count = 2;
    in.settings.collision = Collision::Ask;
    touch(root / L"p21" / L"Export_JPG" / L"a.jpg");
    int asked = 0;
    const std::optional<ExportChoice> c = ask_export(nullptr, in, [](const fs::path&) { return false; },
                                                     [&](const fs::path&) { ++asked; return Collision::Skip; }, [](ExportDialog& d) { d.accept(); });
    CHECK(c && asked == 0 && c->settings.collision == Collision::Ask && c->decided != Collision::Ask);
}

void test_choose_later_rows(const fs::path& root) {
    Setup s;
    s.photo = root / L"p22" / L"RAW" / L"a.ARW";
    auto d = make(s);
    QCheckBox* later = get<QCheckBox>(*d, "choose_later");
    CHECK(!later->isChecked() && !d->settings().choose_later);
    later->setChecked(true);
    CHECK(d->settings().choose_later);
    CHECK(!get<QCheckBox>(*d, "default_path")->isEnabled() && !get<QLineEdit>(*d, "folder")->isEnabled() && !get<QPushButton>(*d, "folder_choose")->isEnabled());
    int asked = 0;
    std::optional<fs::path> answer;
    d->ask_folder = [&](const fs::path&) { ++asked; return answer; };
    d->accept();   // cancelled in the folder window: the dialog stays
    CHECK(asked == 1 && d->result() != QDialog::Accepted);
    answer = root / L"p22-chosen";
    d->accept();
    CHECK(asked == 2 && d->result() == QDialog::Accepted);
    CHECK(d->chosen_folder() == root / L"p22-chosen" && d->settings().folder.empty() && d->settings().default_path);
    CHECK(d->target() == root / L"p22-chosen" / L"a.jpg");
    // ask_export carries it in the choice, beside the rows
    ExportDialogInput in;
    in.photo = s.photo, in.tokens = kTokens, in.photo_w = 6000, in.photo_h = 4000;
    in.settings.choose_later = true;
    const std::optional<ExportChoice> c = ask_export(nullptr, in, [](const fs::path&) { return false; }, {}, [&](ExportDialog& e) {
        e.ask_folder = [&](const fs::path&) { return std::optional<fs::path>(root / L"p22-chosen"); };
        e.accept();
    });
    CHECK(c && c->later_folder == root / L"p22-chosen" && c->settings.folder.empty() && c->path == root / L"p22-chosen" / L"a.jpg");
    CHECK(!fs::exists(root / L"p22-chosen"));   // the dialog makes nothing
}

void test_apply_all_box(const fs::path& root) {
    const std::unique_ptr<QMessageBox> box = collision_box(root / L"a.jpg", nullptr, 5);
    CHECK(box->checkBox() && box->checkBox()->objectName() == QStringLiteral("apply_all") && !box->checkBox()->isChecked());
    CHECK(box->checkBox()->text() == QStringLiteral("Apply to all remaining (5)"));
    const auto stops = [](const QMessageBox& b) {
        return std::ranges::count_if(b.buttons(), [&](QAbstractButton* x) { return b.buttonRole(x) == QMessageBox::ActionRole && x->text() == QStringLiteral("Cancel Export"); });
    };
    const auto one = collision_box(root / L"a.jpg", nullptr), last = collision_box(root / L"a.jpg", nullptr, 0);
    CHECK(!one->checkBox() && !last->checkBox());
    CHECK(stops(*box) == 1 && stops(*last) == 1 && stops(*one) == 0);   // the last clash of a run too; not for a single photo
}

// ---- both languages: every text is the table's, none empty
void test_korean(const fs::path& root) {
    set_language(Lang::Ko);
    Setup s;
    s.photo = root / L"p10" / L"RAW" / L"a.ARW";
    auto d = make(s);
    CHECK(get<QToolButton>(*d, "wm_toggle")->text() == qs(tr(Str::ExportWatermark)));
    CHECK(get<QComboBox>(*d, "rule")->itemText(1) == qs(tr(Str::RuleTextSeq)) && get<QComboBox>(*d, "collision")->itemText(3) == qs(tr(Str::CollSkip)));
    CHECK(get<QComboBox>(*d, "format")->itemText(2) == QStringLiteral("PNG") && d->windowTitle() == qs(tr(Str::ExportTitle)));
    for (const QCheckBox* b : d->findChildren<QCheckBox*>()) CHECK(!b->text().isEmpty());
    CHECK(get<QCheckBox>(*d, "default_path")->toolTip().contains(qs(L"끄면 위 폴더")));
    QStringList heads;
    for (const char* sec : {"sec_location", "sec_naming", "sec_file", "sec_sizing", "sec_metadata"})
        heads << get<QWidget>(*d, sec)->findChild<QToolButton*>()->text();
    CHECK(heads.join('|') == qs(L"내보낼 위치|파일 이름|파일 설정|크기|메타데이터"));
    CHECK(get<QComboBox>(*d, "meta_include")->itemText(1) == qs(L"저작권만") && get<QCheckBox>(*d, "leave_gps")->text() == qs(L"위치(GPS) 빼기"));
    const std::unique_ptr<QMessageBox> box = collision_box(root / L"a.jpg", nullptr);
    CHECK((otaru::kMac || box->windowTitle() == qs(L"파일이 있습니다")) && box->text() == qs(L"a.jpg: 같은 이름의 파일이 이미 있습니다."));
    QStringList said;
    for (const QAbstractButton* b : box->buttons()) said << b->text();
    CHECK(said.contains(qs(L"새 이름 쓰기")) && said.contains(qs(L"덮어쓰기")) && said.contains(qs(L"건너뛰기")));
    set_language(Lang::En);
}

// ---- the design pictures
void design(const QString& folder, const fs::path& root) {
    QDir().mkpath(folder);
    const fs::path photo = L"C:\\Photos\\Kyoto 2026\\RAW\\_DSC3615.ARW";   // only named; the pictures are sent around, so no temporary folder shows
    const fs::path there = root / L"design" / L"RAW" / L"_DSC3615.ARW";       // the one with a file beside it (the same-name picture)
    touch(root / L"design" / L"Export_JPG" / L"_DSC3615.jpg");
    QImage picture(480, 320, QImage::Format_RGB32);
    picture.fill(QColor(110, 118, 126));
    const fs::path file = root / L"design-presets.json";
    ExportPresetStore store(file);
    ExportSettings mine;
    mine.format = ImageFormat::Tiff, mine.bits = 16, mine.space = ExportSpace::AdobeRGB;
    store.add(L"Print TIFF", mine);
    const auto save = [&](QWidget& w, const char* what, Lang lang, otaru::app::theme::ThemeName th) {
        const QString name = QStringLiteral("%1/4_%2_%3_%4.png")
                                 .arg(folder, QString::fromLatin1(what), lang == Lang::En ? QStringLiteral("en") : QStringLiteral("ko"),
                                      th == theme::ThemeName::DarkGray ? QStringLiteral("dark") : QStringLiteral("light"));
        CHECK(w.grab().save(name));
    };
    for (const Lang lang : {Lang::En, Lang::Ko})
        for (const theme::ThemeName th : {theme::ThemeName::DarkGray, theme::ThemeName::LightGray}) {
            set_language(lang);
            style::set_theme(th);
            const auto fresh = [&](ExportSettings es, bool exists = false) {
                ExportDialogInput in;
                in.photo = exists ? there : photo, in.tokens = NameTokens{L"_DSC3615", L"Portra 400", L"Portra Endura", L"2026-01-12"}, in.photo_w = 6000, in.photo_h = 4000, in.picture = picture;
                in.settings = es;
                in.presets = &store;
                auto d = std::make_unique<ExportDialog>(nullptr, std::move(in));
                return d;
            };
            {   // the first open: four sections open, Metadata and Watermark folded
                auto d = fresh({});
                d->apply_preset("builtin-jpeg-2048");
                d->adjustSize();
                save(*d, "open", lang, th);
            }
            {   // all open, the top and the bottom of the scroll
                auto d = fresh({});
                for (int i = 0; i < 6; ++i) d->set_section_open(i, true);
                d->resize(std::max(720, d->minimumSizeHint().width()), 760);
                d->layout()->activate();
                auto* scroll = d->findChild<QScrollArea*>();
                save(*d, "all-top", lang, th);
                scroll->verticalScrollBar()->setValue(scroll->verticalScrollBar()->maximum());
                save(*d, "all-bottom", lang, th);
            }
            {   // Overwrite: the warning
                ExportSettings es;
                es.collision = Collision::Overwrite;
                auto d = fresh(es);
                d->adjustSize();
                save(*d, "overwrite", lang, th);
            }
            {   // PNG: the Metadata line
                ExportSettings es;
                es.format = ImageFormat::Png;
                es.bits = 16;
                auto d = fresh(es);
                for (int i = 0; i < 4; ++i) d->set_section_open(i, false);   // the first four folded: Metadata and its one-liner in the picture
                d->set_section_open(4, true);
                d->adjustSize();
                save(*d, "png-meta", lang, th);
            }
            {   // a size that is too large: the result line and Export off
                ExportSettings es;
                es.resize.mode = ResizeMode::Percent, es.resize.percent = 1000;
                auto d = fresh(es);
                d->adjustSize();
                save(*d, "too-large", lang, th);
            }
            {   // the same-name box, and the dialog with a file there (the example line)
                ExportSettings es;
                es.collision = Collision::NewName;
                auto d = fresh(es, true);
                d->findChild<QLineEdit*>(QStringLiteral("folder"))->setText(QStringLiteral("C:\\Photos\\Kyoto 2026\\Export_JPG"));   // not the temporary folder
                d->adjustSize();
                save(*d, "same-name", lang, th);
                const std::unique_ptr<QMessageBox> box = collision_box(L"C:\\Photos\\Kyoto 2026\\Export_JPG\\_DSC3615.jpg", nullptr);
                box->adjustSize();
                save(*box, "collision-box", lang, th);
                const std::unique_ptr<QMessageBox> long_name = collision_box(
                    L"C:\\Photos\\Kyoto 2026\\Export_JPG\\_DSC3615_KodakPortra400_KodakPortraEndura_2026-01-12_Higashiyama_evening_walk_Copy_1.jpg", nullptr);
                long_name->adjustSize();
                save(*long_name, "collision-long", lang, th);
                const std::unique_ptr<QMessageBox> all = collision_box(L"C:\\Photos\\Kyoto 2026\\Export_JPG\\_DSC3615.jpg", nullptr, 11);
                all->adjustSize();
                save(*all, "collision-all", lang, th);
            }
            {   // plan 31: twelve photos, the folder chosen at Export
                ExportDialogInput in;
                in.photo = photo, in.tokens = NameTokens{L"_DSC3615", L"Portra 400", L"Portra Endura", L"2026-01-12"}, in.photo_w = 6000, in.photo_h = 4000, in.picture = picture;
                in.count = 12;
                in.settings.choose_later = true;
                ExportDialog d(nullptr, std::move(in));
                d.adjustSize();
                save(d, "count-12", lang, th);
                ExportDialogInput wordy;   // a long name: cut in the middle, "(1 of 12)" stays
                wordy.photo = photo, wordy.tokens = NameTokens{L"_DSC3615_KodakPortra400_KodakPortraEndura_2026-01-12_Higashiyama_evening_walk", L"Portra 400", L"Portra Endura", L"2026-01-12"};
                wordy.photo_w = 6000, wordy.photo_h = 4000, wordy.picture = picture, wordy.count = 12;
                ExportDialog e(nullptr, std::move(wordy));
                e.adjustSize();
                save(e, "count-12-long", lang, th);
            }
        }
    set_language(Lang::En);
    style::set_theme(theme::ThemeName::DarkGray);
}

}  // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    style::apply();   // the exe's font resources are not in a test: Pretendard from the source tree
    for (const char* f : {"Regular", "Medium", "SemiBold"}) CHECK(QFontDatabase::addApplicationFont(QStringLiteral(OTARU_FONT_DIR "/Pretendard-%1.ttf").arg(QLatin1String(f))) >= 0);
    QTemporaryDir tmp;
    if (!tmp.isValid()) {
        std::fprintf(stderr, "no temporary folder\n");
        return 2;
    }
    const fs::path root = fs::path(tmp.path().toStdWString()).make_preferred();
    test_sections(root);
    test_wheel(root);
    test_smallest(root);
    test_fold_back(root);
    test_round_trip(root);
    test_presets(root);
    test_location(root);
    test_naming(root);
    test_file_settings(root);
    test_sizing(root);
    test_canvas(root);
    test_metadata(root);
    test_boxes(root);
    test_count_texts(root);
    test_count_no_ask_inside(root);
    test_choose_later_rows(root);
    test_apply_all_box(root);
    test_background_box(root);
    test_korean(root);
    for (int i = 1; i + 1 < argc; ++i)
        if (std::strcmp(argv[i], "--design") == 0) design(QString::fromLocal8Bit(argv[i + 1]), root);
    return check_result();
}
