// app_relink_dialog (plan 28 task 4, R3, R9; C15): the "!" badge on the grid's cells of missing photos and the Find Missing Photos window, made and driven, never
// shown, the folder window faked (never a native dialog), the header reader a stand-in. Synthetic files in a QTemporaryDir only; no photo file is written
// except the tiny stand-ins the test makes itself. `--design <folder>` also writes the design pictures (EN and KO, Dark Gray and Light Gray).
#include <QApplication>
#include <QCheckBox>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFontDatabase>
#include <QImage>
#include <QLabel>
#include <QPushButton>
#include <QTemporaryDir>
#include <QThread>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "app/edited_marks.hpp"
#include "app/edits.hpp"
#include "app/folder_index.hpp"
#include "app/info.hpp"
#include "app/qtr.hpp"
#include "app/relink_dialog.hpp"
#include "app/strings.hpp"
#include "app/style.hpp"
#include "app/theme.hpp"
#include "app/thumb_strip.hpp"
#include "app/thumbs.hpp"
#include "engine/paths.hpp"
#include "tests/check.hpp"
#include "tests/os.hpp"

using namespace otaru::app;
namespace fs = std::filesystem;
namespace raw = otaru::raw;

namespace {

bool wait_for(const std::function<bool()>& done, int ms = 10000) {
    QElapsedTimer t;
    t.start();
    while (!done()) {
        if (t.elapsed() > ms) return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(1);
    }
    return true;
}

bool settle(const RelinkDialog& d) { return wait_for([&] { return !d.busy(); }); }

// What a stand-in header says about a photo: the capture second (the minute 0..59 differs per shot) and the camera
struct Shot {
    int sec = 0;
    std::string model = "ILCE-7M4";
    raw::RawHeader header() const {
        raw::RawHeader h;
        h.info.make = "Sony";
        h.info.model = model;
        h.info.width = 7008;
        h.info.height = 4672;
        const std::string time = "2025:03:02 10:00:" + std::string(sec < 10 ? "0" : "") + std::to_string(sec);
        raw::ExifTag t;
        t.ifd0 = false;
        t.id = 0x9003;
        t.type = 2;
        t.count = 20;
        t.raw.assign(time.begin(), time.end());
        t.raw.push_back(0);
        h.exif.push_back(std::move(t));
        raw::ExifTag sub;   // R5: a missing photo with no sub-second text cannot link by itself, so the stand-in has one
        sub.ifd0 = false;
        sub.id = 0x9291;
        sub.type = 2;
        sub.count = 4;
        sub.raw = {'1', '2', '3', 0};
        h.exif.push_back(std::move(sub));
        return h;
    }
};

fs::path touch(const fs::path& p) {
    fs::create_directories(p.parent_path());
    std::ofstream o(p, std::ios::binary | std::ios::trunc);
    o << "x";
    return p;
}

// A missing photo as the window lists it: the old path (no file), the entry as the index would hold it
MissingPhoto missing(const fs::path& old_path, const Shot& s, bool indexed = true) {
    MissingPhoto m;
    m.photo = PhotoRef{old_path, 111, 222, 0};
    if (indexed) m.entry = index_entry_of(m.photo, s.header());
    return m;
}

// The stand-in header reader: by file name; counts its questions; delay_ms makes a slow card; hold: blocks until the test lets it go
struct Reader {
    std::map<std::wstring, Shot> by_name;
    std::atomic<int> reads{0};
    int delay_ms = 0;
    std::atomic<bool> hold{false};
    HeaderReader fn() {
        return [this](const fs::path& p) {
            ++reads;
            for (int waited = 0; hold && waited < 20000; ++waited) QThread::msleep(1);
            if (delay_ms > 0) QThread::msleep(unsigned(delay_ms));
            const auto it = by_name.find(p.filename().wstring());
            if (it == by_name.end()) throw std::runtime_error("no such stand-in");
            return it->second.header();
        };
    }
};

// The window marks R7: names in `catalog` are catalog photos; those also in `untouched` have nothing of their own
std::function<std::vector<RelinkCandidate>(const std::vector<PhotoRef>&)> marks_of(std::set<std::wstring> catalog = {}, std::set<std::wstring> untouched = {}) {
    return [catalog, untouched](const std::vector<PhotoRef>& files) {
        std::vector<RelinkCandidate> out;
        for (const PhotoRef& f : files) out.push_back({f, catalog.contains(f.path.filename().wstring()), untouched.contains(f.path.filename().wstring())});
        return out;
    };
}

std::unique_ptr<RelinkDialog> make(std::vector<MissingPhoto> targets, Reader& reader, std::optional<fs::path>& answer,
                                   std::function<std::vector<RelinkCandidate>(const std::vector<PhotoRef>&)> marks = marks_of()) {
    auto d = std::make_unique<RelinkDialog>(nullptr, std::move(targets), fs::path(), reader.fn(), std::move(marks));
    d->ask_folder = [&answer](const fs::path&) { return answer; };
    return d;
}

QLabel* label(const RelinkDialog& d, const char* name) { return d.findChild<QLabel*>(QString::fromLatin1(name)); }
QPushButton* button(const RelinkDialog& d, const char* name) { return d.findChild<QPushButton*>(QString::fromLatin1(name)); }
QString text_of(const QLabel* l) { return l->text(); }
QString text(Str s) { return qtr(s); }

const fs::path kOld = here(L"Z:\\gone\\trip");
std::wstring text_of_path(const wchar_t* p) { return std::wstring(otaru::wide(fs::path(here(p)))); }   // as ThumbStrip::set_missing takes it

// ---- the badge ----

struct StripFixture {
    QTemporaryDir cache_dir;
    ThumbCache cache;
    ThumbStrip strip;
    StripFixture() : cache(fs::path(cache_dir.path().toStdWString()), [](const std::string&) {}), strip(cache, true, nullptr) {
        strip.resize(560, 300);
    }
};

PhotoRef ref(const wchar_t* path, uint32_t copy = 0) { return PhotoRef{fs::path(here(path)), 1000, 2000, copy}; }

QColor pixel_at(const QImage& img, double x, double y) {
    const double r = img.devicePixelRatio();
    return img.pixelColor(int(x * r), int(y * r));
}

// kDanger inside the badge's disc, left of the "!" (the disc is kBadge across; the glyph is in its middle)
bool has_danger(const QImage& img, const Box& b) {
    const QColor c = pixel_at(img, b.x + 2.5, b.y + b.h / 2.0);
    const QColor want = style::colour(theme::kDanger);
    return std::abs(c.red() - want.red()) <= 6 && std::abs(c.green() - want.green()) <= 6 && std::abs(c.blue() - want.blue()) <= 6;
}

bool has_white_glyph(const QImage& img, const Box& b) {
    int white = 0;
    const double r = img.devicePixelRatio();
    for (int y = int(b.y * r); y < int((b.y + b.h) * r); ++y)
        for (int x = int(b.x * r); x < int((b.x + b.w) * r); ++x) {
            const QColor c = img.pixelColor(x, y);
            if (c.red() > 235 && c.green() > 235 && c.blue() > 235) ++white;
        }
    return white > 0;
}

void test_badge_drawn() {
    StripFixture f;
    f.strip.set_photos({ref(L"C:\\t\\a.ARW"), ref(L"C:\\t\\b.ARW"), ref(L"C:\\t\\c.ARW")});
    f.strip.set_missing({text_of_path(L"C:\\t\\b.ARW")});
    const QImage img = f.strip.grab().toImage();
    const Box bb = missing_badge_box(f.strip.cell_rect(1));
    CHECK(has_danger(img, bb));
    CHECK(has_white_glyph(img, bb));   // the "!"
    CHECK(!has_danger(img, missing_badge_box(f.strip.cell_rect(0))));
    CHECK(!has_danger(img, missing_badge_box(f.strip.cell_rect(2))));
    // top right of the cell, the same size as the edited badge, which is at the bottom right of the picture square: they never touch
    const Box cell = f.strip.cell_rect(1), edited = badge_box(cell);
    CHECK(bb.x + bb.w <= cell.x + cell.w && bb.y >= cell.y && bb.w == theme::kBadge && bb.h == theme::kBadge);
    CHECK(bb.y + bb.h <= edited.y);
    // set_missing again: repainted, the old mark gone
    f.strip.set_missing({text_of_path(L"C:\\t\\c.ARW")});
    const QImage img2 = f.strip.grab().toImage();
    CHECK(!has_danger(img2, missing_badge_box(f.strip.cell_rect(1))));
    CHECK(has_danger(img2, missing_badge_box(f.strip.cell_rect(2))));
    f.strip.set_missing({});
    CHECK(!has_danger(f.strip.grab().toImage(), missing_badge_box(f.strip.cell_rect(2))));
}

// A path in the set is looked up as normal_path writes it: a path spelled with a lower case drive letter or forward slashes is the same photo
void test_badge_normal_path() {
    StripFixture f;
    f.strip.set_photos({ref(L"c:/t/a.ARW")});
    f.strip.set_missing({text_of_path(L"C:\\t\\a.ARW")});
    CHECK(has_danger(f.strip.grab().toImage(), missing_badge_box(f.strip.cell_rect(0))));
}

void test_badge_copy() {
    StripFixture f;
    f.strip.set_photos({ref(L"C:\\t\\a.ARW"), ref(L"C:\\t\\a.ARW", 1), ref(L"C:\\t\\b.ARW")});
    f.strip.set_missing({text_of_path(L"C:\\t\\a.ARW")});
    const QImage img = f.strip.grab().toImage();
    CHECK(has_danger(img, missing_badge_box(f.strip.cell_rect(0))));
    CHECK(has_danger(img, missing_badge_box(f.strip.cell_rect(1))));   // the copy of a missing master
    CHECK(!has_danger(img, missing_badge_box(f.strip.cell_rect(2))));
}

void test_badge_with_edited() {
    QTemporaryDir edits;
    EditStore store(fs::path(edits.path().toStdWString()) / L"edits");
    EditedMarks marks(store, [](const std::string&) {});
    StripFixture f;
    const std::vector<PhotoRef> photos = {ref(L"C:\\t\\a.ARW")};
    marks.set(photo_key(photos[0]), true, "");
    f.strip.set_marks(&marks);
    f.strip.set_photos(photos);
    f.strip.set_missing({text_of_path(L"C:\\t\\a.ARW")});
    const QImage img = f.strip.grab().toImage();
    const Box cell = f.strip.cell_rect(0), top = missing_badge_box(cell), bottom = badge_box(cell);
    CHECK(has_danger(img, top));
    const QColor accent = pixel_at(img, bottom.x + 2.5, bottom.y + bottom.h / 2.0);   // the edited badge still there, under the lines' gaps
    const QColor want = style::colour(theme::kAccent);
    CHECK(std::abs(accent.red() - want.red()) <= 8 && std::abs(accent.green() - want.green()) <= 8 && std::abs(accent.blue() - want.blue()) <= 8);
}

// ---- the window ----

void test_pick_and_plan(const fs::path& base) {
    set_language(Lang::En);
    const fs::path root = base / L"pick";
    Reader r;
    std::vector<MissingPhoto> targets;
    for (int i = 1; i <= 4; ++i) {
        const std::wstring name = L"P" + std::to_wstring(i) + L".ARW";
        const Shot s{i};
        targets.push_back(missing(kOld / name, s));
        r.by_name[name] = s;
        if (i <= 3) touch(root / (i == 2 ? fs::path(L"sub") / name : fs::path(name)));
    }
    std::optional<fs::path> answer;
    auto d = make(targets, r, answer);
    CHECK(d->problem() == std::wstring(tr(Str::RelinkNeedFolder)));   // nothing chosen yet
    CHECK(!button(*d, "relink_start")->isEnabled());
    CHECK(!d->plan());
    d->choose_folder();   // Explorer cancelled: nothing changes
    CHECK(!d->busy() && !d->plan());
    answer = root;
    d->choose_folder();
    CHECK(d->busy());
    CHECK(d->problem() == std::wstring(tr(Str::RelinkSearching)));
    CHECK(settle(*d));
    CHECK(d->plan().has_value());
    CHECK_EQ(d->plan()->found.size(), size_t(3));
    CHECK_EQ(d->plan()->not_found.size(), size_t(1));
    CHECK(d->summary() == L"Found 3 of 4 missing photos \u00b7 1 not found");
    CHECK(text_of(label(*d, "relink_summary")) == QString::fromStdWString(d->summary()));
    CHECK(text_of(label(*d, "relink_help")) == text(Str::RelinkHelp));
    CHECK(!label(*d, "relink_help")->isHidden());
    CHECK(d->problem().empty());
    CHECK(text_of(label(*d, "relink_problem")).isEmpty() && label(*d, "relink_problem")->isHidden());   // no blank slot
    CHECK(button(*d, "relink_start")->isEnabled());
    CHECK(button(*d, "relink_start")->text() == QStringLiteral("Relink 3 photos"));
    CHECK(!d->capped());
    CHECK(text_of(label(*d, "relink_folder")) == QString::fromStdWString(root.wstring()));
    // Relink accepts the window with its plan kept
    button(*d, "relink_start")->click();
    CHECK(d->result() == QDialog::Accepted);
    CHECK_EQ(d->plan()->found.size(), size_t(3));
}

void test_summary_all(const fs::path& base) {
    set_language(Lang::En);
    const fs::path root = base / L"all";
    Reader r;
    std::vector<MissingPhoto> targets;
    const auto add = [&](const wchar_t* name, int sec, bool indexed = true) { targets.push_back(missing(kOld / name, Shot{sec}, indexed)); };
    add(L"OK.ARW", 1);
    r.by_name[L"OK.ARW"] = Shot{1};
    touch(root / L"a" / L"OK.ARW");
    add(L"AMB.ARW", 2);   // two files of that name, both the same shot
    r.by_name[L"AMB.ARW"] = Shot{2};
    touch(root / L"a" / L"AMB.ARW");
    touch(root / L"b" / L"AMB.ARW");
    add(L"DIF.ARW", 3);   // the name, another shot
    r.by_name[L"DIF.ARW"] = Shot{33};
    touch(root / L"a" / L"DIF.ARW");
    add(L"LOC.ARW", 4, false);   // no index entry
    add(L"BLK.ARW", 5);   // the file is a catalog photo with edits of its own
    r.by_name[L"BLK.ARW"] = Shot{5};
    touch(root / L"a" / L"BLK.ARW");
    add(L"NF.ARW", 6);
    std::optional<fs::path> answer = root;
    auto d = make(targets, r, answer, marks_of({L"BLK.ARW"}, {}));
    d->choose_folder();
    CHECK(settle(*d));
    CHECK_EQ(d->plan()->found.size(), size_t(1));
    CHECK_EQ(d->plan()->ambiguous.size(), size_t(1));
    CHECK_EQ(d->plan()->differs.size(), size_t(1));
    CHECK_EQ(d->plan()->needs_locate.size(), size_t(1));
    CHECK_EQ(d->plan()->blocked.size(), size_t(1));
    CHECK_EQ(d->plan()->not_found.size(), size_t(1));
    CHECK(d->summary() ==
          L"Found 1 of 6 missing photos \u00b7 1 match more than one file \u00b7 1 same name but a different photo \u00b7 1 need Locate \u00b7 "
          L"1 already in the catalog with edits \u00b7 1 not found");
    CHECK(button(*d, "relink_start")->isEnabled());
}

void test_subfolders(const fs::path& base) {
    const fs::path root = base / L"subs";
    Reader r;
    std::vector<MissingPhoto> targets;
    touch(root / L"S1.ARW");
    touch(root / L"deeper" / L"S2.ARW");
    for (const auto& [name, sec] : {std::pair<const wchar_t*, int>{L"S1.ARW", 1}, {L"S2.ARW", 2}}) {
        targets.push_back(missing(kOld / name, Shot{sec}));
        r.by_name[name] = Shot{sec};
    }
    std::optional<fs::path> answer = root;
    auto d = make(targets, r, answer);
    d->choose_folder();
    CHECK(settle(*d));
    CHECK_EQ(d->plan()->found.size(), size_t(2));
    CHECK(d->summary() == L"Found 2 of 2 missing photos");
    d->set_subfolders(false);   // scans again
    CHECK(d->busy());
    CHECK(settle(*d));
    CHECK_EQ(d->plan()->found.size(), size_t(1));
    CHECK(d->summary() == L"Found 1 of 2 missing photos \u00b7 1 not found");
    CHECK(!d->findChild<QCheckBox*>(QStringLiteral("relink_subfolders"))->isChecked());
    d->set_subfolders(true);
    CHECK(settle(*d));
    CHECK_EQ(d->plan()->found.size(), size_t(2));
}

void test_cancel_scan(const fs::path& base) {
    const fs::path root = base / L"cancel";
    Reader r;
    r.delay_ms = 300;   // every header read takes a while: the pairing is still going when Cancel comes
    touch(root / L"C1.ARW");
    touch(root / L"C2.ARW");
    std::vector<MissingPhoto> targets;
    for (const auto& [name, sec] : {std::pair<const wchar_t*, int>{L"C1.ARW", 1}, {L"C2.ARW", 2}}) {
        targets.push_back(missing(kOld / name, Shot{sec}));
        r.by_name[name] = Shot{sec};
    }
    std::optional<fs::path> answer = root;
    auto d = make(targets, r, answer);
    bool rejected = false;
    QObject::connect(d.get(), &QDialog::rejected, [&] { rejected = true; });
    d->choose_folder();
    CHECK(d->busy());
    d->cancel();
    CHECK(!d->busy());   // the window stays
    CHECK(!rejected);
    CHECK(!d->plan());
    CHECK(d->problem() == std::wstring(tr(Str::RelinkStopped)));
    CHECK(!button(*d, "relink_start")->isEnabled());
    CHECK(text_of(label(*d, "relink_problem")) == text(Str::RelinkStopped));
    // the stopped run's answer never arrives
    wait_for([] { return false; }, 900);
    CHECK(!d->plan() && !d->busy());
    d->cancel();   // no run: closes
    CHECK(rejected);
    // a new pick after a Cancel works
    auto d2 = make(targets, r, answer);
    r.delay_ms = 0;
    d2->choose_folder();
    d2->cancel();
    d2->choose_folder();
    CHECK(settle(*d2));
    CHECK_EQ(d2->plan()->found.size(), size_t(2));
}

void test_cap_note(const fs::path& base) {
    set_language(Lang::En);
    const fs::path root = base / L"cap";
    Reader r;
    std::vector<MissingPhoto> targets;
    for (int i = 1; i <= 8; ++i) {
        const std::wstring name = L"K" + std::to_wstring(i) + L".ARW";
        touch(root / name);
        r.by_name[name] = Shot{i};
        if (i <= 2) targets.push_back(missing(kOld / name, Shot{i}));
    }
    std::optional<fs::path> answer = root;
    auto d = make(targets, r, answer);
    d->max_entries = 5;
    d->choose_folder();
    CHECK(settle(*d));
    CHECK(d->capped());
    CHECK(!label(*d, "relink_cap")->isHidden());
    CHECK(text_of(label(*d, "relink_cap")) == QStringLiteral("Stopped after 5 items. Choose a smaller folder to search the rest."));
    CHECK_EQ(d->plan()->found.size(), size_t(2));   // the files it looked at are matched
    CHECK(d->problem().empty());                    // the note does not stop Relink
    CHECK(button(*d, "relink_start")->isEnabled());
    // without the cap: no note
    d->max_entries = 100;
    d->set_folder(root);
    CHECK(settle(*d));
    CHECK(!d->capped());
    CHECK(label(*d, "relink_cap")->isHidden());
}

void test_problems(const fs::path& base) {
    set_language(Lang::En);
    const fs::path root = base / L"problems";
    Reader r;
    fs::create_directories(root / L"empty");
    touch(root / L"other" / L"Z9.ARW");   // a photo that is not missing
    r.by_name[L"Z9.ARW"] = Shot{9};
    r.by_name[L"Q1.ARW"] = Shot{1};
    std::optional<fs::path> answer;
    auto d = make({missing(kOld / L"Q1.ARW", Shot{1})}, r, answer);
    CHECK(text_of(label(*d, "relink_problem")) == QStringLiteral("Choose a folder to search"));
    CHECK(text_of(label(*d, "relink_folder")) == QString::fromStdWString(L"\u2014"));
    d->set_folder(root / L"empty");
    CHECK(settle(*d));
    CHECK(d->problem() == L"No missing photos were found here");
    CHECK(text_of(label(*d, "relink_problem")) == QStringLiteral("No missing photos were found here"));
    CHECK(!button(*d, "relink_start")->isEnabled());
    CHECK(button(*d, "relink_start")->text() == QStringLiteral("Relink"));
    CHECK(d->summary() == L"Found 0 of 1 missing photo \u00b7 1 not found");
    d->set_folder(root / L"other");   // photos, none of them the missing one
    CHECK(settle(*d));
    CHECK(d->problem() == L"No missing photos were found here");
    d->set_folder(root / L"nope");   // a folder that is not there
    CHECK(settle(*d));
    CHECK(d->problem() == L"No missing photos were found here");
    // Relink on a window that may not start does nothing
    button(*d, "relink_start")->click();
    CHECK(d->result() != QDialog::Accepted);
}

void test_korean(const fs::path& base) {
    set_language(Lang::Ko);
    const fs::path root = base / L"ko";
    Reader r;
    std::vector<MissingPhoto> targets;
    for (int i = 1; i <= 4; ++i) {
        const std::wstring name = L"G" + std::to_wstring(i) + L".ARW";
        targets.push_back(missing(kOld / name, Shot{i}));
        r.by_name[name] = Shot{i};
        if (i <= 3) touch(root / name);
    }
    std::optional<fs::path> answer = root;
    auto d = make(targets, r, answer);
    CHECK(d->windowTitle() == QString::fromStdWString(L"사라진 사진 찾기"));
    CHECK(text_of(label(*d, "relink_problem")) == QString::fromStdWString(L"찾을 폴더를 고르세요"));
    d->choose_folder();
    CHECK(settle(*d));
    CHECK(d->summary() == L"사라진 사진 4장 중 3장 찾음 \u00b7 못 찾음 1장");
    CHECK(text_of(label(*d, "relink_help")) == QString::fromStdWString(L"사진은 이름, 촬영 시각, 카메라, 크기로 찾습니다. 이름을 바꾼 사진은 오른쪽 클릭 \u203a 파일 위치 찾기\u2026"));
    CHECK(button(*d, "relink_start")->text() == QString::fromStdWString(L"사진 3장 다시 연결"));
    CHECK(d->findChild<QCheckBox*>(QStringLiteral("relink_subfolders"))->text() == QString::fromStdWString(L"하위 폴더 포함"));
    CHECK(button(*d, "relink_choose_folder")->text() == QString::fromStdWString(L"폴더 고르기\u2026"));
    set_language(Lang::En);
}

// The window closed while the run is still going: no crash, no late call
void test_destroy_mid_run(const fs::path& base) {
    const fs::path root = base / L"destroy";
    Reader r;
    r.hold = true;   // the first header read blocks until the test lets go
    touch(root / L"D1.ARW");
    r.by_name[L"D1.ARW"] = Shot{1};
    std::optional<fs::path> answer = root;
    {
        auto d = make({missing(kOld / L"D1.ARW", Shot{1})}, r, answer);
        d->choose_folder();
        wait_for([&] { return r.reads.load() > 0; });
        r.hold = false;
    }   // ~RelinkDialog joins the threads
    QCoreApplication::processEvents();
    CHECK(r.reads.load() >= 1);
}

// ---- the design pictures ----

void design(const QString& folder, const fs::path& base) {
    QDir().mkpath(folder);
    const fs::path root = base / L"design";
    Reader r;
    std::vector<MissingPhoto> six;
    const auto add = [&](const wchar_t* name, int sec, int file_sec, int copies, bool indexed = true) {
        six.push_back(missing(kOld / name, Shot{sec}, indexed));
        r.by_name[name] = Shot{file_sec};
        for (int c = 0; c < copies; ++c) touch(root / (c == 0 ? L"a" : L"b") / name);
    };
    add(L"DSC01001.ARW", 1, 1, 1);   // found
    add(L"DSC01002.ARW", 2, 2, 2);   // two files, the same shot
    add(L"DSC01003.ARW", 3, 33, 1);  // the name, another shot
    add(L"DSC01004.ARW", 4, 4, 0, false);
    add(L"DSC01005.ARW", 5, 5, 1);   // the file is a catalog photo with edits
    add(L"DSC01006.ARW", 6, 6, 0);   // not found
    for (int i = 7; i <= 30; ++i) {
        const std::wstring name = L"DSC0" + std::to_wstring(1000 + i) + L".ARW";
        six.push_back(missing(kOld / name, Shot{i}));
        r.by_name[name] = Shot{i};
        touch(root / L"a" / name);
    }
    const auto save = [&](QWidget& w, const char* what, Lang lang, theme::ThemeName th) {
        const QString name = QStringLiteral("%1/4_%2_%3_%4.png")
                                 .arg(folder, QString::fromLatin1(what), lang == Lang::En ? QStringLiteral("en") : QStringLiteral("ko"),
                                      th == theme::ThemeName::DarkGray ? QStringLiteral("dark") : QStringLiteral("light"));
        CHECK(w.grab().save(name));
    };
    for (const Lang lang : {Lang::En, Lang::Ko})
        for (const theme::ThemeName th : {theme::ThemeName::DarkGray, theme::ThemeName::LightGray}) {
            set_language(lang);
            style::set_theme(th);
            std::optional<fs::path> answer = root;
            auto shown = [&](RelinkDialog& d) {   // the card's name, not the temporary folder's (the pictures are sent around)
                label(d, "relink_folder")->setText(QStringLiteral("E:\\Photos\\Kyoto 2026"));
            };
            {   // before the pick
                auto d = make(six, r, answer, marks_of({L"DSC01005.ARW"}, {}));
                save(*d, "window_empty", lang, th);
            }
            {   // searching: the header reads are held
                r.hold = true;
                r.reads = 0;
                auto d = make(six, r, answer, marks_of({L"DSC01005.ARW"}, {}));
                d->choose_folder();
                CHECK(wait_for([&] { return r.reads.load() > 0; }));
                shown(*d);
                save(*d, "window_searching", lang, th);
                r.hold = false;
            }
            {   // the result: six pieces, two lines
                r.hold = false;
                auto d = make(six, r, answer, marks_of({L"DSC01005.ARW"}, {}));
                d->choose_folder();
                CHECK(settle(*d));
                shown(*d);
                save(*d, "window_result", lang, th);
            }
            {   // the result with the cap note
                auto d = make(six, r, answer, marks_of({L"DSC01005.ARW"}, {}));
                d->max_entries = 12;
                d->choose_folder();
                CHECK(settle(*d));
                shown(*d);
                save(*d, "window_capped", lang, th);
            }
            {   // the grid's four cells: plain, edited, missing, edited and missing
                QTemporaryDir cache_dir, edits_dir;
                ThumbCache cache(fs::path(cache_dir.path().toStdWString()), [](const std::string&) {});
                EditStore store(fs::path(edits_dir.path().toStdWString()) / L"edits");
                EditedMarks marks(store, [](const std::string&) {});
                ThumbStrip strip(cache, true, nullptr);
                const std::vector<PhotoRef> photos = {ref(L"C:\\Trip\\DSC01001.ARW"), ref(L"C:\\Trip\\DSC01002.ARW"), ref(L"C:\\Trip\\DSC01003.ARW"),
                                                      ref(L"C:\\Trip\\DSC01004.ARW")};
                marks.set(photo_key(photos[1]), true, "");
                marks.set(photo_key(photos[3]), true, "");
                strip.set_marks(&marks);
                strip.resize(4 * (strip.cell() + 12) + 16, strip.cell() + theme::kCellFooter + 24);
                strip.set_photos(photos);
                strip.set_current(0);
                strip.set_missing({text_of_path(L"C:\\Trip\\DSC01003.ARW"), text_of_path(L"C:\\Trip\\DSC01004.ARW")});
                save(strip, "grid_cells", lang, th);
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
    const fs::path base = fs::path(tmp.path().toStdWString()).make_preferred();
    test_badge_drawn();
    test_badge_normal_path();
    test_badge_copy();
    test_badge_with_edited();
    test_pick_and_plan(base);
    test_summary_all(base);
    test_subfolders(base);
    test_cancel_scan(base);
    test_cap_note(base);
    test_problems(base);
    test_korean(base);
    test_destroy_mid_run(base);
    for (int i = 1; i + 1 < argc; ++i)
        if (std::strcmp(argv[i], "--design") == 0) design(QString::fromLocal8Bit(argv[i + 1]), base);
    return check_result();
}
