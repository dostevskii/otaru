// app_lut_dialog: File > Export LUT... (plan 15 task 3, P15-R3, P15-R12). The window is made and driven, never shown; the refusal
// and replace rules go through lut_loop with fake predicates. argv[1]: a scratch folder under the build tree.
#include <QApplication>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFontMetrics>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>

#include <filesystem>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "app/export_ui.hpp"
#include "app/lut_dialog.hpp"
#include "app/strings.hpp"
#include "tests/check.hpp"
#include "tests/os.hpp"

using namespace otaru;
using namespace otaru::app;
namespace fs = std::filesystem;

namespace {

fs::path g_scratch;

QString text_of(Str s, Lang l) { return QString::fromStdWString(std::wstring(tr(s, l))); }

template <class T>
T* child(QDialog& d, const char* name) {
    T* w = d.findChild<T*>(QString::fromLatin1(name));
    CHECK(w != nullptr);
    return w;
}

const fs::path kStart = fs::path(here(L"C:/scratch/Pictures/OTARU/Portra 400_Portra Endura.cube"));

void test_defaults() {
    RenderSettings s;
    s.exposure_ev = 0.7;
    LutDialog d(nullptr, kStart, LutChoice{}, s.exposure_ev);
    const LutChoice c = d.choice();
    CHECK(c.path == kStart);   // .cube kept, the folder is the start's
    CHECK(c.spec.size == 33 && c.spec.input_space == LutSpace::Srgb && c.spec.output_space == LutSpace::Srgb);
    CHECK(c.spec.exposure_ev == 0.7 && !c.replace);
    auto* exposure = child<QDoubleSpinBox>(d, "exposure");
    CHECK(exposure->minimum() == -20.0 && exposure->maximum() == 20.0);
    LutDialog high(nullptr, kStart, LutChoice{}, 25.0);   // the field's range, never out of it
    CHECK(high.choice().spec.exposure_ev == 20.0);
    LutDialog low(nullptr, kStart, LutChoice{}, -25.0);
    CHECK(low.choice().spec.exposure_ev == -20.0);
    // six inputs, five outputs (no DaVinci Wide Gamut as an output, P15-R12), in LutSpace order
    auto* in = child<QComboBox>(d, "input");
    auto* out = child<QComboBox>(d, "output");
    CHECK(in->count() == 6 && out->count() == 5);
    const Str names[] = {Str::SpaceSrgb, Str::SpaceDisplayP3, Str::SpaceAdobeRgb, Str::SpaceProPhoto, Str::SpaceRec709G24, Str::SpaceDwg};
    for (int i = 0; i < 6; ++i) CHECK(in->itemText(i) == text_of(names[i], language()));
    for (int i = 0; i < 5; ++i) CHECK(out->itemText(i) == text_of(names[i], language()));
    auto* size = child<QComboBox>(d, "size");
    CHECK(size->count() == 3 && size->itemText(0) == "17" && size->itemText(1) == "33" && size->itemText(2) == "65");
}

void test_last() {
    LutChoice last;
    last.spec.size = 65;
    last.spec.input_space = LutSpace::DwgIntermediate;
    last.spec.output_space = LutSpace::Rec709G24;
    LutDialog d(nullptr, kStart, last, 0.0);
    const LutChoice c = d.choice();
    CHECK(c.spec.size == 65 && c.spec.input_space == LutSpace::DwgIntermediate && c.spec.output_space == LutSpace::Rec709G24);
    last.spec.size = 40;   // not offered: 33
    last.spec.output_space = LutSpace::DwgIntermediate;   // an input only: sRGB
    LutDialog bad(nullptr, kStart, last, 0.0);
    CHECK(bad.choice().spec.size == 33 && bad.choice().spec.output_space == LutSpace::Srgb);
    CHECK(bad.choice().spec.input_space == LutSpace::DwgIntermediate);
}

void test_path() {
    LutDialog d(nullptr, kStart, LutChoice{}, 0.0);
    auto* file = child<QLineEdit>(d, "file");
    file->setText(QStringLiteral("mine"));   // a bare name: in the start's folder, .cube added
    CHECK(d.choice().path == kStart.parent_path() / "mine.cube");
    file->setText(QStringLiteral("a.CUBE"));
    CHECK(d.choice().path == kStart.parent_path() / "a.CUBE");
    file->setText(QStringLiteral("a.v2"));   // another extension: .cube follows
    CHECK(d.choice().path == kStart.parent_path() / "a.v2.cube");
    file->setText(QString::fromStdString(here("D:/other/x.cube")));
    CHECK(d.choice().path == fs::path(here(L"D:/other/x.cube")));
    auto* export_button = child<QPushButton>(d, "export");
    CHECK(export_button->isEnabled());
#ifdef _WIN32
    for (const char* none : {"", "D:other/", "D:other", "folder/"}) {   // names no file, or stays relative: Export is off
#else
    for (const char* none : {"", "folder/"}) {   // "D:other" is a file's name there
#endif
        file->setText(QString::fromLatin1(none));
        CHECK(d.choice().path.empty() && !export_button->isEnabled());
    }
    file->setText(QString());
    CHECK(d.choice().path.empty() && !export_button->isEnabled());
    file->setText(QStringLiteral("x"));
    CHECK(export_button->isEnabled());
}

void test_default_lut_path() {
    const fs::path pictures = L"C:/scratch/Pictures";
    RenderSettings s;   // Portra 400 -> Portra Endura: the export name tokens' short names
    CHECK(default_lut_path(pictures, s) == pictures / "OTARU" / "Portra 400_Portra Endura.cube");
    s.film = "a:b?";   // an id with no short name is used as it is, illegal characters become '_'
    CHECK(default_lut_path(pictures, s) == pictures / "OTARU" / "a_b__Portra Endura.cube");
    s.film = "";   // film None: no film and no paper in the name
    CHECK(default_lut_path(pictures, s) == pictures / "OTARU" / "LUT.cube");
}

void test_refuse() {
    CHECK(lut_path_refused("x.cube", true, false));
    CHECK(lut_path_refused("x.cube", false, true));
    CHECK(lut_path_refused("x.cube", true, true));
    CHECK(!lut_path_refused("x.cube", false, false));
    {   // a photo folder that is not among the recent ones: folders_of takes every photo's folder, once each
        const fs::path root = g_scratch / "folders";
        fs::create_directories(root / "a");
        fs::create_directories(root / "b");
        fs::create_directories(root / "c");
        const std::vector<fs::path> photos = {root / "a" / "1.arw", root / "a" / "2.arw", root / "b" / "3.arw"};
        const std::vector<fs::path> folders = folders_of(photos);
        CHECK(folders.size() == 2);
        CHECK(in_photo_folder(root / "b" / "x.cube", folders) && in_photo_folder(root / "a" / ".." / "a" / "x.cube", folders));
        CHECK(!in_photo_folder(root / "c" / "x.cube", folders) && !in_photo_folder(root / "x.cube", folders));
        CHECK(!in_photo_folder(root / "b" / "sub" / "x.cube", folders));   // the same folder only
        CHECK(!in_photo_folder(root / "x.cube", {}));
    }
    // lut_loop: a refused path shows the window again (and the person's next choice goes through); an existing one asks
    const auto choice = [](const char* p) {
        LutChoice c;
        c.path = p;
        return c;
    };
    std::vector<LutChoice> answers = {choice("photo.cube"), choice("inphotodir/x.cube"), choice("exists.cube"), choice("exists.cube"),
                                      choice("fine.cube")};
    size_t asked = 0;
    std::vector<fs::path> refused_paths;
    int replace_asked = 0;
    const auto result = lut_loop(
        [&]() -> std::optional<LutChoice> { return answers[asked++]; },
        [](const fs::path& p) { return p == "exists.cube"; },
        [](const fs::path& p) { return p.parent_path() == "inphotodir"; },
        [](const fs::path& p) { return p == "photo.cube"; },
        [&](const fs::path&) { return ++replace_asked == 2; },   // the first question: Cancel, the second: Replace
        [&](const fs::path& p) { refused_paths.push_back(p); });
    CHECK(result && result->path == "exists.cube" && result->replace);
    CHECK(asked == 4 && replace_asked == 2);
    CHECK(refused_paths.size() == 2 && refused_paths[0] == "photo.cube" && refused_paths[1] == "inphotodir/x.cube");
    // a fine new name goes through without a question
    asked = 0;
    answers = {choice("fine.cube")};
    const auto fine = lut_loop([&]() -> std::optional<LutChoice> { return answers[asked++]; },
                               [](const fs::path&) { return false; }, [](const fs::path&) { return false; },
                               [](const fs::path&) { return false; }, [](const fs::path&) { return true; }, [](const fs::path&) {});
    CHECK(fine && fine->path == "fine.cube" && !fine->replace);
    // Cancel: nullopt, no question
    int asked_replace = 0;
    const auto cancelled = lut_loop([]() -> std::optional<LutChoice> { return std::nullopt; }, [](const fs::path&) { return true; },
                                    [](const fs::path&) { return true; }, [](const fs::path&) { return true; },
                                    [&](const fs::path&) { return ++asked_replace > 0; }, [](const fs::path&) {});
    CHECK(!cancelled && asked_replace == 0);
}

void test_roundtrip() {
    const fs::path folder = g_scratch / "made";
    std::error_code ec;
    fs::remove_all(g_scratch, ec);
    fs::create_directories(g_scratch);
    {   // Export: what was set comes back, the folder is made, nothing is written
        LutDialog d(nullptr, folder / "a.cube", LutChoice{}, 0.0);
        child<QComboBox>(d, "size")->setCurrentIndex(2);
        child<QComboBox>(d, "input")->setCurrentIndex(int(LutSpace::DwgIntermediate));
        child<QComboBox>(d, "output")->setCurrentIndex(int(LutSpace::Rec709G24));
        child<QDoubleSpinBox>(d, "exposure")->setValue(-1.5);
        child<QPushButton>(d, "export")->click();
        CHECK(d.result() == int(QDialog::Accepted));
        LutChoice want;
        want.path = folder / "a.cube";
        want.spec.size = 65;
        want.spec.input_space = LutSpace::DwgIntermediate;
        want.spec.output_space = LutSpace::Rec709G24;
        want.spec.exposure_ev = -1.5;
        CHECK(d.choice() == want);
        CHECK(!fs::exists(folder) && !fs::exists(folder / "a.cube"));   // the folder is made by ask_lut after the loop accepts
    }
    const fs::path other = g_scratch / "never";
    {   // Cancel and Esc: nothing, no folder
        LutDialog d(nullptr, other / "b.cube", LutChoice{}, 0.0);
        QPushButton* cancel = nullptr;
        for (QPushButton* b : d.findChildren<QPushButton*>())
            if (b->text() == text_of(Str::Cancel, language())) cancel = b;
        CHECK(cancel != nullptr);
        if (cancel) cancel->click();
        CHECK(d.result() == int(QDialog::Rejected));
        LutDialog e(nullptr, other / "b.cube", LutChoice{}, 0.0);
        QKeyEvent esc(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        QApplication::sendEvent(&e, &esc);
        CHECK(e.result() == int(QDialog::Rejected));
        CHECK(!fs::exists(other));
    }
    {   // Export with no file named does nothing (the window stays)
        LutDialog d(nullptr, other / "b.cube", LutChoice{}, 0.0);
        child<QLineEdit>(d, "file")->setText(QString());
        child<QPushButton>(d, "export")->click();
        CHECK(d.result() != int(QDialog::Accepted) && !fs::exists(other));
    }
}

void test_language(Lang lang) {
    set_language(lang);
    std::set<QString> table;
    for (int i = 0; i < int(Str::Count); ++i) table.insert(QString::fromStdWString(std::wstring(tr(Str(i), lang))));
    LutDialog d(nullptr, kStart, LutChoice{}, 0.0);
    CHECK(d.windowTitle() == text_of(Str::LutTitle, lang));
    std::set<QString> labels;
    for (const QLabel* l : d.findChildren<QLabel*>()) {
        CHECK(l->text().isEmpty() || table.contains(l->text()));
        labels.insert(l->text());
    }
    for (const Str s : {Str::ExportFile, Str::LutSize, Str::LutInput, Str::LutOutput, Str::LutExposure, Str::LutNote})
        CHECK(labels.contains(text_of(s, lang)));
    for (const QPushButton* b : d.findChildren<QPushButton*>()) CHECK(table.contains(b->text()));
    for (const QComboBox* c : d.findChildren<QComboBox*>())
        for (int i = 0; i < c->count(); ++i) CHECK(c->objectName() == "size" || table.contains(c->itemText(i)));
    // the one-line note is whole: the window's minimum width fits it (and the longest label with its field)
    auto* note = child<QLabel>(d, "note");
    CHECK(!note->wordWrap());
    const int note_w = QFontMetrics(note->font()).horizontalAdvance(note->text());
    CHECK(d.minimumSizeHint().width() >= note_w);
    CHECK(note->text() == text_of(Str::LutNote, lang) && !note->text().contains(QChar('\n')));
    // the owner's word is 필터링: no string of the table says 거르기
    for (const QString& t : table) CHECK(!t.contains(QStringLiteral("거르기")));
    set_language(Lang::En);
}

}  // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    g_scratch = argc > 1 ? fs::path(argv[1]) : fs::current_path() / "app_lut_dialog";
    test_defaults();
    test_last();
    test_path();
    test_default_lut_path();
    test_refuse();
    test_roundtrip();
    test_language(Lang::En);
    test_language(Lang::Ko);
    return check_result();
}
