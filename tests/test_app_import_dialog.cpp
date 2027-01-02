// app_import_dialog (plan 27 task 3, R3, R13; Review Focus 2, 5): the small Import window made and driven, never shown, never a native dialog: the
// two Explorer pickers are replaced by fakes (ask_photos, ask_folder), the header reader (taken) too. Synthetic cards in a QTemporaryDir only.
// `--design <folder>` also writes the design pictures (EN and KO, Dark Gray and Light Gray, the confirm page and the progress page).
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDate>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QFontDatabase>
#include <QImage>
#include <QKeyEvent>
#include <QLabel>
#include <QPushButton>
#include <QRadioButton>
#include <QStackedWidget>
#include <QTemporaryDir>
#include <QThread>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "app/import_dialog.hpp"
#include "app/info.hpp"
#include "app/qtr.hpp"
#include "app/strings.hpp"
#include "app/style.hpp"
#include "app/theme.hpp"
#include "tests/check.hpp"

using namespace otaru::app;
namespace fs = std::filesystem;

namespace {

constexpr uint64_t kMiB = 1024 * 1024;
const fs::file_time_type kOldTime = fs::file_time_type::clock::now() - std::chrono::hours(24 * 400);

int64_t ms_at(int y, int mo, int d, int hour = 12) {
    return int64_t(QDate(1970, 1, 1).daysTo(QDate(y, mo, d))) * 86'400'000 + int64_t(hour) * 3'600'000;
}

std::wstring text_of(Str s) { return std::wstring(tr(s)); }

// A photo on the "card": `size` bytes of a seed-dependent pattern (the first 64 KiB differ per seed; the rest is a hole, quick to make).
fs::path put(const fs::path& dir, const wchar_t* name, uint64_t size, uint32_t seed) {
    fs::create_directories(dir);
    const fs::path p = dir / name;
    {
        std::ofstream o(p, std::ios::binary | std::ios::trunc);
        std::string head(size_t(std::min<uint64_t>(size, 4096)), char(seed));
        o.write(head.data(), std::streamsize(head.size()));
    }
    if (size > 4096) fs::resize_file(p, size);
    fs::last_write_time(p, kOldTime);
    return p;
}

// The taken times the test says, by file name; counts the questions.
struct FakeTaken {
    std::map<std::wstring, int64_t> by_name;
    std::atomic<int> total{0};
    int delay_ms = 0;   // a slow card: each header read takes this long
    std::function<std::optional<int64_t>(const fs::path&)> fn() {
        return [this](const fs::path& p) -> std::optional<int64_t> {
            ++total;
            if (delay_ms > 0) QThread::msleep(unsigned(delay_ms));
            const auto it = by_name.find(p.filename().wstring());
            if (it == by_name.end()) return ms_at(2026, 12, 20, 9);
            return it->second;
        };
    }
};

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

bool settle(const ImportDialog& d) { return wait_for([&] { return !d.busy_reading(); }); }

// A dialog the test drives: the Explorer fakes in place at once (the real ones are never called), the header reader fake.
std::unique_ptr<ImportDialog> make(const fs::path& start, ImportOptions last, std::vector<PhotoRef> catalog, FakeTaken& taken) {
    auto d = std::make_unique<ImportDialog>(nullptr, start, std::move(last), std::move(catalog));
    d->ask_photos = [](const fs::path&) { return std::vector<fs::path>{}; };
    d->ask_folder = [](const fs::path&) { return std::optional<fs::path>{}; };
    d->ask_dest = [](const fs::path&) { return std::optional<fs::path>{}; };
    d->taken = taken.fn();
    d->drives = [] { return std::vector<Drive>{}; };   // never the machine's real drives
    return d;
}

QLabel* label(const ImportDialog& d, const char* name) { return d.findChild<QLabel*>(QString::fromLatin1(name)); }

void test_pick_files(const fs::path& root) {
    const fs::path dir = root / L"pf_card" / L"DCIM" / L"100TEST", start = root / L"pf_start";
    const fs::path a = put(dir, L"A1.ARW", kMiB, 1), b = put(dir, L"A2.ARW", kMiB, 2), c = put(dir, L"A3.JPG", kMiB, 3), n = put(dir, L"notes.txt", 10, 4);
    FakeTaken t;
    auto d = make(start, {}, {}, t);
    fs::path got_start = L"unset";
    d->ask_photos = [&](const fs::path& s) {
        got_start = s;
        return std::vector<fs::path>{a, n, b, c};
    };
    d->choose_photos();
    CHECK(settle(*d));
    CHECK_EQ(d->items().size(), size_t(3));
    CHECK_EQ(d->skipped_files(), size_t(1));
    CHECK(got_start == start);
}

void test_pick_folder(const fs::path& root) {
    const fs::path card = root / L"pd_card";
    put(card, L"TOP.ARW", kMiB, 1);
    put(card / L"DCIM" / L"100TEST", L"A1.ARW", kMiB, 2);
    put(card / L"DCIM" / L"100TEST", L"A2.ARW", kMiB, 3);
    put(card / L"DCIM" / L"101TEST", L"B1.ARW", kMiB, 4);
    put(card / L"DCIM" / L"101TEST", L"B2.JPG", kMiB, 5);
    put(card / L"DCIM" / L"101TEST", L"B3.JPG", kMiB, 6);
    FakeTaken t;
    ImportOptions last;
    last.subfolders = true;
    auto d = make({}, last, {}, t);
    d->ask_folder = [&](const fs::path&) { return std::optional<fs::path>(card); };
    d->choose_folder();
    CHECK(settle(*d));
    CHECK_EQ(d->items().size(), size_t(6));
    d->set_subfolders(false);
    CHECK(d->busy_reading());
    CHECK(settle(*d));
    CHECK_EQ(d->items().size(), size_t(1));
    CHECK(d->options().source == card && !d->options().subfolders);
    d->set_subfolders(true);
    CHECK(settle(*d));
    CHECK_EQ(d->items().size(), size_t(6));
}

void test_replace_and_cancel(const fs::path& root) {
    const fs::path dir = root / L"rc_card", other = root / L"rc_other";
    const fs::path a = put(dir, L"A1.ARW", kMiB, 1), b = put(dir, L"A2.ARW", kMiB, 2), c = put(dir, L"A3.ARW", kMiB, 3);
    const fs::path x = put(other, L"X1.ARW", kMiB, 4), y = put(other, L"X2.ARW", kMiB, 5);
    put(root / L"rc_folder", L"F1.ARW", kMiB, 6);
    FakeTaken t;
    auto d = make({}, {}, {}, t);
    std::vector<fs::path> next = {a, b, c};
    d->ask_photos = [&](const fs::path&) { return next; };
    d->choose_photos();
    CHECK(settle(*d));
    CHECK_EQ(d->items().size(), size_t(3));
    next = {x, y};
    d->choose_photos();
    CHECK(settle(*d));
    CHECK_EQ(d->items().size(), size_t(2));   // replaced, not added
    next = {};
    d->choose_photos();   // Explorer cancelled: the pick stays
    CHECK(settle(*d));
    CHECK_EQ(d->items().size(), size_t(2));
    d->ask_folder = [&](const fs::path&) { return std::optional<fs::path>(root / L"rc_folder"); };
    d->choose_folder();
    CHECK(settle(*d));
    CHECK(d->items().size() == 1 && d->items()[0].src.path.filename() == L"F1.ARW");
    d->ask_folder = [](const fs::path&) { return std::optional<fs::path>(); };
    d->choose_folder();   // cancelled again
    CHECK(settle(*d));
    CHECK_EQ(d->items().size(), size_t(1));
}

void test_problems(const fs::path& root) {
    const fs::path dir = root / L"pr_card", dest = root / L"pr_dest";
    fs::create_directories(dest);
    std::vector<fs::path> files;
    std::vector<PhotoRef> all;
    for (int i = 0; i < 3; ++i) {
        const std::wstring name = L"P" + std::to_wstring(i) + L".ARW";
        files.push_back(put(dir, name.c_str(), kMiB, uint32_t(i + 1)));
        all.push_back(photo_ref(files.back()));
    }
    FakeTaken t;
    {
        auto d = make({}, {}, {}, t);
        CHECK(d->problem() == text_of(Str::ImportNeedPick));
        CHECK(!d->findChild<QPushButton*>(QStringLiteral("import_start"))->isEnabled());
        d->ask_photos = [&](const fs::path&) { return files; };
        d->choose_photos();
        CHECK(d->busy_reading());
        CHECK(d->problem() == text_of(Str::ImportReading));
        CHECK(settle(*d));
        CHECK(d->problem() == text_of(Str::ImportNeedDest));   // Copy, no destination
        d->set_destination(dest);
        CHECK(settle(*d));
        CHECK(d->problem().empty());
        CHECK(d->findChild<QPushButton*>(QStringLiteral("import_start"))->isEnabled());
    }
    {   // everything is in the catalog already
        auto d = make({}, {}, all, t);
        d->ask_photos = [&](const fs::path&) { return files; };
        d->set_destination(dest);
        d->choose_photos();
        CHECK(settle(*d));
        CHECK(d->problem() == text_of(Str::ImportNothing));
        d->set_mode(ImportMode::Add);   // Add: no destination needed, but still nothing new
        CHECK(settle(*d));
        CHECK(d->problem() == text_of(Str::ImportNothing));
    }
    {   // Add mode with new photos and no destination
        ImportOptions last;
        last.mode = ImportMode::Add;
        auto d = make({}, last, {}, t);
        d->ask_photos = [&](const fs::path&) { return files; };
        d->choose_photos();
        CHECK(settle(*d));
        CHECK(d->problem().empty());
    }
    constexpr uint64_t kGB = 1024 * kMiB;
    CHECK(!space_problem(5 * kGB, 4 * kGB).empty());
    CHECK(space_problem(1 * kGB, 4 * kGB).empty());
    CHECK(!space_problem(4 * kGB - 32 * kMiB, 4 * kGB).empty());   // 64 MiB of room is kept
    CHECK(space_problem(4 * kGB - 64 * kMiB, 4 * kGB).empty());
    CHECK(space_problem(5 * kGB, 4 * kGB).find(L"5.0 GB") != std::wstring::npos);
    {   // the dialog uses it: a disk that is too small
        auto d = make({}, {}, {}, t);
        d->free_space = [](const fs::path&) { return std::optional<uint64_t>(2 * kMiB); };
        d->ask_photos = [&](const fs::path&) { return files; };
        d->set_destination(dest);
        d->choose_photos();
        CHECK(settle(*d));
        CHECK(d->problem() == space_problem(3 * kMiB, 2 * kMiB));
        CHECK(!d->problem().empty());
    }
}

// I1 (plan 27 final review): nothing is ever written on, in, above or beside-on-the-same-card the source
void test_dest_outside_source(const fs::path& root) {
    const fs::path base = root / L"dos";
    const fs::path card = base / L"Card", dcim = card / L"DCIM" / L"100TEST";
    std::vector<fs::path> files;
    for (int i = 0; i < 2; ++i) {
        const std::wstring name = L"S" + std::to_wstring(i) + L".ARW";
        files.push_back(put(dcim, name.c_str(), kMiB, uint32_t(i + 1)));
    }
    const fs::path other = put(base / L"Elsewhere", L"E0.ARW", kMiB, 9);
    fs::create_directories(base / L"Sibling");
    fs::create_directories(base / L"Card2");   // "D:\Card" is not a prefix of "D:\Card2"
    const std::wstring refused = text_of(Str::ImportDestOnSource);
    FakeTaken t;
    const auto folder_pick = [&](const fs::path& dest, bool removable = false, const fs::path& source = {}) {
        auto d = make({}, {}, {}, t);
        d->drives = [&] { return removable ? std::vector<Drive>{Drive{card}} : std::vector<Drive>{}; };
        d->set_destination(dest);
        d->set_folder(source.empty() ? dcim : source);
        CHECK(settle(*d));
        return d->problem();
    };
    CHECK(folder_pick(dcim) == refused);                                  // the source itself
    CHECK(folder_pick(dcim / L"New") == refused);                         // inside it, not made yet
    CHECK(folder_pick(card / L"DCIM") == refused);                        // above it
    CHECK(folder_pick(base) == refused);                                  // further above
    CHECK(folder_pick(fs::path(dcim.wstring() + wchar_t(fs::path::preferred_separator))) == refused);      // a trailing separator
    {   // upper and lower case, and a "." in the path, are the same folder
        std::wstring up = dcim.wstring();
        for (wchar_t& c : up) c = wchar_t(std::towupper(c));
        CHECK(folder_pick(up) == refused);
        CHECK(folder_pick(card / L"DCIM" / L"." / L"100TEST") == refused);
    }
    CHECK(folder_pick(base / L"Sibling").empty());                        // a sibling folder is allowed
    CHECK(folder_pick(base / L"Card2").empty());                          // the name only starts the same
    {   // removable: the drive that holds the source (the fake drive's root is Card), anywhere on it
        CHECK(folder_pick(base / L"Sibling", true).empty());              // not on the card
        CHECK(folder_pick(card / L"Other", true) == refused);             // on the card, beside DCIM
        CHECK(folder_pick(card / L"Other", false).empty());               // the same folder, when the card is not a removable drive
    }
    {   // picked files: every distinct parent is a source folder
        auto d = make({}, {}, {}, t);
        d->ask_photos = [&](const fs::path&) { return std::vector<fs::path>{files[0], other}; };
        d->choose_photos();
        d->set_destination(base / L"Elsewhere");
        CHECK(settle(*d));
        CHECK(d->problem() == refused);                                   // E0's folder
        d->set_destination(dcim);
        CHECK(settle(*d));
        CHECK(d->problem() == refused);                                   // S0's folder
        d->set_destination(base / L"Sibling");
        CHECK(settle(*d));
        CHECK(d->problem().empty());
        d->set_destination(dcim);
        d->set_mode(ImportMode::Add);                                     // Add copies nothing: no destination to refuse
        CHECK(settle(*d));
        CHECK(d->problem().empty());
    }
    {   // the picker starts at the saved destination, else at Pictures, never at the source
        auto d = make(dcim, {}, {}, t);
        d->pictures = base / L"Pictures";
        std::vector<fs::path> asked;
        d->ask_dest = [&](const fs::path& at) {
            asked.push_back(at);
            return std::optional<fs::path>{};
        };
        d->choose_destination();
        CHECK(asked.size() == 1 && asked[0] == base / L"Pictures");
        d->set_destination(base / L"Sibling");
        d->choose_destination();
        CHECK(asked.size() == 2 && asked[1] == base / L"Sibling");
        d->set_destination(base / L"Gone");   // saved, but the folder is not there any more
        d->choose_destination();
        CHECK(asked.size() == 3 && asked[2] == base / L"Pictures");
    }
    {   // the text is in both languages
        set_language(Lang::Ko);
        CHECK(text_of(Str::ImportDestOnSource) == L"가져올 곳 밖의 폴더를 고르세요");
        set_language(Lang::En);
        CHECK(text_of(Str::ImportDestOnSource) == L"Choose a destination outside the source");
    }
}

void test_summary_text(const fs::path& root) {
    const fs::path dir = root / L"sm_card", dest = root / L"sm_dest";
    fs::create_directories(dest);
    std::vector<fs::path> files;
    std::vector<PhotoRef> catalog;
    for (int i = 0; i < 5; ++i) {
        const std::wstring name = L"S" + std::to_wstring(i) + L".ARW";
        files.push_back(put(dir, name.c_str(), kMiB, uint32_t(i + 1)));
        if (i < 2) catalog.push_back(photo_ref(files.back()));
    }
    files.push_back(put(dir, L"notes.txt", 10, 9));
    FakeTaken t;
    ImportOptions last;
    last.dest = dest;
    auto d = make({}, last, catalog, t);
    d->ask_photos = [&](const fs::path&) { return files; };
    d->choose_photos();
    CHECK(settle(*d));
    CHECK(d->summary() == L"3 to import (3.0 MB) \u00b7 2 already in the catalog \u00b7 skipped: 1");
    CHECK(label(*d, "import_summary") && label(*d, "import_summary")->text().toStdWString() == d->summary());
    // a plain pick: the pieces that are 0 are not there
    auto e = make({}, last, {}, t);
    e->ask_photos = [&](const fs::path&) { return std::vector<fs::path>{files[2], files[3]}; };
    e->choose_photos();
    CHECK(settle(*e));
    CHECK(e->summary() == L"2 to import (2.0 MB)");
}

void test_from_text(const fs::path& root) {
    const fs::path one = root / L"ft_one", two = root / L"ft_two";
    const fs::path a = put(one, L"A.ARW", kMiB, 1), b = put(one, L"B.ARW", kMiB, 2), c = put(one, L"C.ARW", kMiB, 3), e = put(two, L"E.ARW", kMiB, 4);
    FakeTaken t;
    auto d = make({}, {}, {}, t);
    QLabel* from = label(*d, "import_from");
    CHECK(from != nullptr);
    if (!from) return;
    CHECK(from->text().toStdWString() == L"\u2014");   // nothing picked
    d->ask_photos = [&](const fs::path&) { return std::vector<fs::path>{a, b, c}; };
    d->choose_photos();
    CHECK(settle(*d));
    CHECK(from->text().toStdWString() == L"3 photos from " + d->items()[0].src.path.parent_path().wstring());
    d->ask_photos = [&](const fs::path&) { return std::vector<fs::path>{a, b, c, e}; };
    d->choose_photos();
    CHECK(settle(*d));
    CHECK(from->text().toStdWString() == L"4 photos from 2 folders");
}

void test_organize_replans(const fs::path& root) {
    const fs::path dir = root / L"og_card", dest = root / L"og_dest";
    fs::create_directories(dest);
    const fs::path a = put(dir, L"A.ARW", kMiB, 1), b = put(dir, L"B.ARW", kMiB, 2), c = put(dir, L"C.ARW", kMiB, 3);
    FakeTaken t;
    t.by_name = {{L"A.ARW", ms_at(2026, 12, 20)}, {L"B.ARW", ms_at(2026, 12, 21)}, {L"C.ARW", ms_at(2026, 12, 22)}};
    {   // owner H3 (2026-12-20): a fresh window and the plain options start "Into Selected Folder"
        CHECK(ImportOptions{}.organize == Organize::OneFolder);
        auto fresh = make({}, {}, {}, t);
        CHECK(fresh->options().organize == Organize::OneFolder);
        CHECK_EQ(fresh->findChild<QComboBox*>(QStringLiteral("import_organize"))->currentIndex(), 1);
        CHECK(fresh->findChild<QComboBox*>(QStringLiteral("import_organize"))->currentText() == QStringLiteral("Into Selected Folder") && qtr(Str::ImportOneFolder) == QStringLiteral("Into Selected Folder"));
    }
    ImportOptions last;
    last.dest = dest;
    last.organize = Organize::ByDate;
    auto d = make({}, last, {}, t);
    d->ask_photos = [&](const fs::path&) { return std::vector<fs::path>{a, b, c}; };
    d->choose_photos();
    CHECK(settle(*d));
    CHECK_EQ(d->items().size(), size_t(3));
    CHECK(d->items()[0].target == dest / L"2026" / L"2026-12-20" / L"A.ARW");
    CHECK_EQ(t.total.load(), 3);
    d->set_organize(Organize::OneFolder);
    CHECK(settle(*d));
    for (const ImportItem& i : d->items()) CHECK(i.target == dest / i.src.path.filename());
    CHECK_EQ(t.total.load(), 3);   // no new header read, no new scan
    d->set_organize(Organize::ByDate);
    CHECK(settle(*d));
    CHECK(d->items()[0].target == dest / L"2026" / L"2026-12-20" / L"A.ARW");
    CHECK_EQ(t.total.load(), 3);   // the dates are remembered per path
}

void test_run_done(const fs::path& root) {
    const fs::path dir = root / L"rd_card", dest = root / L"rd_dest";
    fs::create_directories(dest);
    std::vector<fs::path> files;
    for (int i = 0; i < 3; ++i) {
        const std::wstring name = L"R" + std::to_wstring(i) + L".ARW";
        files.push_back(put(dir, name.c_str(), 2 * kMiB, uint32_t(i + 1)));
    }
    FakeTaken t;
    ImportOptions last;
    last.dest = dest;
    auto d = make({}, last, {}, t);
    d->ask_photos = [&](const fs::path&) { return files; };
    d->choose_photos();
    CHECK(settle(*d));
    CHECK(d->problem().empty());
    CHECK_EQ(d->pages()->currentIndex(), 0);
    d->start();
    CHECK(d->running());
    CHECK_EQ(d->pages()->currentIndex(), 1);
    CHECK(wait_for([&] { return d->result().has_value(); }));
    if (!d->result()) return;
    CHECK_EQ(d->result()->copied, size_t(3));
    CHECK_EQ(d->result()->ready.size(), size_t(3));
    CHECK_EQ(d->result()->not_done, size_t(0));
    CHECK(d->result()->stop == ImportStop::Finished);
    CHECK(!d->running());
    CHECK_EQ(static_cast<QDialog&>(*d).result(), int(QDialog::Accepted));
    size_t n = 0;
    for (const auto& e : fs::recursive_directory_iterator(dest))
        if (e.is_regular_file()) ++n;
    CHECK_EQ(n, size_t(3));
}

void test_run_and_cancel(const fs::path& root) {
    const fs::path dir = root / L"cn_card", dest = root / L"cn_dest";
    fs::create_directories(dest);
    std::vector<fs::path> files;
    for (int i = 0; i < 3; ++i) {
        const std::wstring name = L"C" + std::to_wstring(i) + L".ARW";
        files.push_back(put(dir, name.c_str(), 9 * kMiB, uint32_t(i + 1)));
    }
    FakeTaken t;
    ImportOptions last;
    last.dest = dest;
    auto d = make({}, last, {}, t);
    d->ask_photos = [&](const fs::path&) { return files; };
    d->choose_photos();
    CHECK(settle(*d));
    std::atomic<bool> seen{false}, go{false};
    d->test_hooks.on_chunk = [&](uint64_t) {   // the first chunk is written: hold the copy until the test has pressed Cancel
        seen = true;
        QElapsedTimer w;
        w.start();
        while (!go && w.elapsed() < 5000) QThread::msleep(1);
        return true;
    };
    d->start();
    CHECK(wait_for([&] { return seen.load(); }));
    d->cancel();
    go = true;
    CHECK(wait_for([&] { return d->result().has_value(); }));
    if (!d->result()) return;
    CHECK(d->result()->stop == ImportStop::Cancelled);
    CHECK_EQ(d->result()->not_done, size_t(3));   // cancelled inside the first photo: nothing was finished
    CHECK(d->result()->ready.empty());
    CHECK_EQ(static_cast<QDialog&>(*d).result(), int(QDialog::Accepted));
    for (const auto& e : fs::recursive_directory_iterator(dest)) CHECK(e.path().extension() != L".otaru-part");
}

bool has_part_file(const fs::path& dir) {
    for (const auto& e : fs::recursive_directory_iterator(dir))
        if (e.path().extension() == L".otaru-part") return true;
    return false;
}

// A run held inside its second photo (1 MiB, 9 MiB, 9 MiB: the first one is a single chunk): `press` is what the user does; the answer comes back.
std::optional<ImportResult> held_run(const fs::path& root, const wchar_t* tag, const std::function<void(ImportDialog&)>& press, int* accepted = nullptr) {
    const fs::path dir = root / (std::wstring(tag) + L"_card"), dest = root / (std::wstring(tag) + L"_dest");
    fs::create_directories(dest);
    const std::vector<fs::path> files = {put(dir, L"H0.ARW", kMiB, 1), put(dir, L"H1.ARW", 9 * kMiB, 2), put(dir, L"H2.ARW", 9 * kMiB, 3)};
    FakeTaken t;
    ImportOptions last;
    last.dest = dest;
    auto d = make({}, last, {}, t);
    d->ask_photos = [&](const fs::path&) { return files; };
    d->choose_photos();
    CHECK(settle(*d));
    std::atomic<bool> seen{false}, go{false};
    d->test_hooks.on_chunk = [&](uint64_t done) {
        if (done < 4 * kMiB) return true;   // the 1 MiB photo
        seen = true;
        QElapsedTimer w;
        w.start();
        while (!go && w.elapsed() < 5000) QThread::msleep(1);
        return true;
    };
    d->start();
    CHECK(wait_for([&] { return seen.load(); }));
    press(*d);
    go = true;
    CHECK(wait_for([&] { return d->result().has_value(); }));
    if (accepted) *accepted = static_cast<QDialog&>(*d).result();
    CHECK(!has_part_file(dest));
    return d->result();
}

// R13: Cancel, reject() and Esc all stop the copy at the next chunk; the finished photo is kept (R9)
void test_cancel_ways(const fs::path& root) {
    const auto escape = [](ImportDialog& d) {
        QKeyEvent press(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        QApplication::sendEvent(&d, &press);
    };
    const std::function<void(ImportDialog&)> ways[3] = {[](ImportDialog& d) { d.cancel(); }, [](ImportDialog& d) { d.reject(); }, escape};
    const wchar_t* tags[3] = {L"cw_cancel", L"cw_reject", L"cw_esc"};
    for (int i = 0; i < 3; ++i) {
        int accepted = -1;
        const std::optional<ImportResult> r = held_run(root, tags[i], ways[i], &accepted);
        CHECK(r.has_value());
        if (!r) continue;
        CHECK(r->stop == ImportStop::Cancelled);
        CHECK_EQ(r->copied, size_t(1));
        CHECK_EQ(r->ready.size(), size_t(1));   // the finished photo stays for the catalog
        CHECK_EQ(r->not_done, size_t(2));
        CHECK_EQ(accepted, int(QDialog::Accepted));
    }
    // on the confirm page reject() just closes
    FakeTaken t;
    auto d = make({}, {}, {}, t);
    d->reject();
    CHECK_EQ(static_cast<QDialog&>(*d).result(), int(QDialog::Rejected));
    CHECK(!d->result().has_value());
}

// The window goes away while the copy is in the middle of a photo: no crash, no temp file left
void test_destroy_mid_copy(const fs::path& root) {
    const fs::path dir = root / L"dm_card", dest = root / L"dm_dest";
    fs::create_directories(dest);
    std::vector<fs::path> files;
    for (int i = 0; i < 3; ++i) {
        const std::wstring name = L"M" + std::to_wstring(i) + L".ARW";
        files.push_back(put(dir, name.c_str(), 9 * kMiB, uint32_t(i + 1)));
    }
    FakeTaken t;
    ImportOptions last;
    last.dest = dest;
    auto d = make({}, last, {}, t);
    d->ask_photos = [&](const fs::path&) { return files; };
    d->choose_photos();
    CHECK(settle(*d));
    std::atomic<bool> seen{false}, go{false};
    d->test_hooks.on_chunk = [&](uint64_t) {
        seen = true;
        QElapsedTimer w;
        w.start();
        while (!go && w.elapsed() < 5000) QThread::msleep(1);
        return true;
    };
    d->start();
    CHECK(wait_for([&] { return seen.load(); }));
    std::thread release([&] {
        QThread::msleep(100);
        go = true;
    });
    d.reset();   // joins the copy: it is cancelled at its next chunk
    release.join();
    CHECK(!has_part_file(dest));
}

// R3 fix round 1 (I1): a mode, destination or Organize change while the first scan runs must not lose the pick
void test_change_while_reading(const fs::path& root) {
    const fs::path dir = root / L"cr_card", dest = root / L"cr_dest";
    fs::create_directories(dest);
    std::vector<fs::path> files;
    for (int i = 0; i < 3; ++i) {
        const std::wstring name = L"W" + std::to_wstring(i) + L".ARW";
        files.push_back(put(dir, name.c_str(), kMiB, uint32_t(i + 1)));
    }
    FakeTaken t;
    ImportOptions last;
    last.dest = dest;
    auto d = make({}, last, {}, t);
    d->ask_photos = [&](const fs::path&) { return files; };
    d->choose_photos();
    CHECK(d->busy_reading());
    CHECK(d->problem() == text_of(Str::ImportReading));
    d->set_organize(Organize::OneFolder);   // while "Reading…" is shown
    d->set_mode(ImportMode::Add);
    d->set_mode(ImportMode::Copy);
    d->set_destination(dest);
    CHECK(settle(*d));
    CHECK_EQ(d->items().size(), size_t(3));
    CHECK(d->summary() == L"3 to import (3.0 MB)");
    CHECK(d->problem().empty());
    for (const ImportItem& i : d->items()) CHECK(i.target == dest / i.src.path.filename());   // the Organize change is the one planned
    CHECK(label(*d, "import_from")->text().startsWith(QStringLiteral("3 photos from ")));
    // the same for a folder pick
    auto e = make({}, last, {}, t);
    e->ask_folder = [&](const fs::path&) { return std::optional<fs::path>(dir); };
    e->choose_folder();
    e->set_organize(Organize::OneFolder);
    CHECK(settle(*e));
    CHECK_EQ(e->items().size(), size_t(3));
}

// I2: closing the window while a slow card's headers are read does not wait for all of them
void test_close_while_reading(const fs::path& root) {
    const fs::path dir = root / L"cl_card", dest = root / L"cl_dest";
    fs::create_directories(dest);
    std::vector<fs::path> files;
    for (int i = 0; i < 40; ++i) {
        const std::wstring name = L"L" + std::to_wstring(100 + i) + L".ARW";
        files.push_back(put(dir, name.c_str(), 4096, uint32_t(i + 1)));
    }
    FakeTaken t;
    t.delay_ms = 80;   // 40 reads would take 3.2 s
    ImportOptions last;
    last.dest = dest;
    last.organize = Organize::ByDate;   // the headers are read only for By Date
    for (const bool folder : {false, true}) {
        t.total = 0;
        auto d = make({}, last, {}, t);
        d->ask_photos = [&](const fs::path&) { return files; };
        d->ask_folder = [&](const fs::path&) { return std::optional<fs::path>(dir); };
        if (folder) d->choose_folder();
        else d->choose_photos();
        CHECK(wait_for([&] { return t.total.load() > 0; }));
        QElapsedTimer w;
        w.start();
        d.reset();
        CHECK(w.elapsed() < 1000);
        CHECK(t.total.load() < 40);
    }
}

void test_fix_round(const fs::path& root) {
    const fs::path dir = root / L"fr_card", dir2 = root / L"fr_card2", dest = root / L"fr_dest";
    fs::create_directories(dest);
    const fs::path a = put(dir, L"D.ARW", kMiB, 1), b = put(dir2, L"D.ARW", kMiB, 1), c = put(dir, L"E.ARW", kMiB, 2);   // a and b: the same photo
    FakeTaken t;
    ImportOptions last;
    last.dest = dest;
    {   // Minor 2: one duplicate, EN and KO
        auto d = make({}, last, {}, t);
        d->ask_photos = [&](const fs::path&) { return std::vector<fs::path>{a, b, c}; };
        d->choose_photos();
        CHECK(settle(*d));
        CHECK(d->summary() == L"2 to import (2.0 MB) \u00b7 duplicates: 1");
        set_language(Lang::Ko);
        d->choose_photos();
        CHECK(settle(*d));
        CHECK(d->summary() == L"가져올 사진 2장(2.0 MB) \u00b7 중복 1장");
        set_language(Lang::En);
    }
    {   // Minor 3: Add mode has no size; Minor 7: Photos mode shows Include Subfolders unchecked and off
        ImportOptions add;
        add.mode = ImportMode::Add;
        auto d = make({}, add, {}, t);
        d->ask_photos = [&](const fs::path&) { return std::vector<fs::path>{a, c}; };
        d->choose_photos();
        CHECK(settle(*d));
        CHECK(d->summary() == L"2 to add");
        auto* sub = d->findChild<QCheckBox*>(QStringLiteral("import_subfolders"));
        CHECK(!sub->isEnabled() && !sub->isChecked());
        CHECK(d->options().subfolders);   // the stored choice is kept
        // Minor 11: the whole path is in the tooltip
        CHECK(label(*d, "import_from")->toolTip() == label(*d, "import_from")->text());
        d->set_destination(dest);
        CHECK(label(*d, "import_dest")->toolTip() == QString::fromStdWString(dest.wstring()));
    }
    {   // Minor 5: a drive that cannot be read
        auto d = make({}, last, {}, t);
        d->free_space = [](const fs::path&) { return std::optional<uint64_t>(); };
        d->ask_photos = [&](const fs::path&) { return std::vector<fs::path>{a, c}; };
        d->choose_photos();
        CHECK(settle(*d));
        CHECK(d->problem() == text_of(Str::ImportNoDrive));
        CHECK(!d->findChild<QPushButton*>(QStringLiteral("import_start"))->isEnabled());
        d->set_mode(ImportMode::Add);   // Add needs no destination
        CHECK(settle(*d));
        CHECK(d->problem().empty());
    }
    {   // the window is as short as the progress page while it runs
        auto d = make({}, last, {}, t);
        d->ask_photos = [&](const fs::path&) { return std::vector<fs::path>{a, c}; };
        d->choose_photos();
        CHECK(settle(*d));
        const int confirm_h = d->height();
        d->start();
        CHECK(d->height() < confirm_h);
        CHECK(d->height() < 230);
        CHECK_EQ(d->width(), 520);
        CHECK(wait_for([&] { return d->result().has_value(); }));
    }
}

void test_options_round(const fs::path& root) {
    const fs::path dest = root / L"or_dest", dir = root / L"or_card";
    ImportOptions last;
    last.mode = ImportMode::Add;
    last.source = dir;
    last.subfolders = false;
    last.dest = dest;
    last.organize = Organize::OneFolder;
    FakeTaken t;
    auto d = make({}, last, {}, t);
    CHECK(d->options() == last);
    CHECK(d->findChild<QRadioButton*>(QStringLiteral("import_mode_add"))->isChecked());
    CHECK(!d->findChild<QRadioButton*>(QStringLiteral("import_mode_copy"))->isChecked());
    CHECK(!d->findChild<QCheckBox*>(QStringLiteral("import_subfolders"))->isChecked());
    CHECK_EQ(d->findChild<QComboBox*>(QStringLiteral("import_organize"))->currentIndex(), 1);
    CHECK(label(*d, "import_dest")->text().toStdWString() == dest.wstring());
    // the pick decides the source: a folder, or the first picked file's folder
    const fs::path a = put(dir, L"A.ARW", kMiB, 1), b = put(dir / L"sub", L"B.ARW", kMiB, 2);
    d->ask_photos = [&](const fs::path&) { return std::vector<fs::path>{b, a}; };
    d->choose_photos();
    CHECK(settle(*d));
    CHECK(d->options().source == b.parent_path());
    d->ask_folder = [&](const fs::path&) { return std::optional<fs::path>(dir); };
    d->choose_folder();
    CHECK(settle(*d));
    CHECK(d->options().source == dir);
    CHECK(d->options().mode == ImportMode::Add && !d->options().subfolders && d->options().dest == dest && d->options().organize == Organize::OneFolder);
    d->set_mode(ImportMode::Copy);
    d->set_organize(Organize::ByDate);
    d->set_subfolders(true);
    CHECK(settle(*d));
    CHECK(d->options().mode == ImportMode::Copy && d->options().subfolders && d->options().organize == Organize::ByDate);
}

// ---- the design pictures ----

void design(const QString& folder, const fs::path& root) {
    QDir().mkpath(folder);
    const fs::path card = root / L"ds_card" / L"DCIM" / L"100MSDCF", dest = L"C:\\Photos\\Kyoto 2026";
    std::vector<fs::path> files;
    std::vector<PhotoRef> catalog;
    for (int i = 0; i < 98; ++i) {
        const std::wstring name = L"DSC0" + std::to_wstring(1000 + i) + (i % 3 == 0 ? L".JPG" : L".ARW");
        files.push_back(put(card, name.c_str(), uint64_t(i % 3 == 0 ? 9 : 52) * kMiB, uint32_t(i + 1)));
        if (i % 9 == 0) catalog.push_back(photo_ref(files.back()));
    }
    const auto save = [&](QWidget& w, const char* what, Lang lang, theme::ThemeName th) {
        const QString name = QStringLiteral("%1/3_%2_%3_%4.png")
                                 .arg(folder, QString::fromLatin1(what), lang == Lang::En ? QStringLiteral("en") : QStringLiteral("ko"),
                                      th == theme::ThemeName::DarkGray ? QStringLiteral("dark") : QStringLiteral("light"));
        if (auto* dlg = dynamic_cast<ImportDialog*>(&w))   // the card's name, not the temporary folder's (the pictures are sent around)
            if (QLabel* from = label(*dlg, "import_from"); from && from->text() != QString::fromStdWString(L"\u2014"))
                from->setText(qtr(Str::ImportPhotosFrom).arg(QString::fromStdWString(photos_phrase(98)), QStringLiteral("E:\\DCIM\\100MSDCF")));
        CHECK(w.grab().save(name));
    };
    FakeTaken t;
    for (const Lang lang : {Lang::En, Lang::Ko})
        for (const theme::ThemeName th : {theme::ThemeName::DarkGray, theme::ThemeName::LightGray}) {
            set_language(lang);
            style::set_theme(th);
            const auto fresh = [&](ImportOptions last, bool pick) {
                auto d = make(root, last, catalog, t);
                d->free_space = [](const fs::path&) { return std::optional<uint64_t>(212ull * 1024 * kMiB); };
                d->ask_photos = [&](const fs::path&) { return files; };
                if (pick) {
                    d->choose_photos();
                    settle(*d);
                }
                d->adjustSize();
                return d;
            };
            ImportOptions copy;
            copy.dest = dest;
            {
                auto d = fresh(copy, true);
                save(*d, "copy", lang, th);
            }
            {
                auto d = fresh({}, false);   // Explorer cancelled: nothing picked, no destination
                save(*d, "empty", lang, th);
            }
            {
                ImportOptions add;
                add.mode = ImportMode::Add;
                auto d = fresh(add, true);
                save(*d, "add", lang, th);
            }
            {
                auto d = fresh(copy, true);
                d->free_space = [](const fs::path&) { return std::optional<uint64_t>(3ull * 1024 * kMiB); };
                d->set_destination(dest);   // plans again: the space is read again
                settle(*d);
                d->adjustSize();
                save(*d, "problem", lang, th);
            }
            {
                auto d = fresh(copy, true);
                ImportProgress p;
                p.done = 36, p.total = 98;
                p.bytes_total = 3'900ull * kMiB;
                p.bytes_done = 1'412ull * kMiB;
                p.file = card / L"DSC01036.ARW";
                d->pages()->setCurrentIndex(1);
                d->show_progress(p, 118.0 * double(kMiB));
                d->adjustSize();
                save(*d, "progress", lang, th);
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
    test_pick_files(root);
    test_pick_folder(root);
    test_replace_and_cancel(root);
    test_problems(root);
    test_dest_outside_source(root);
    test_summary_text(root);
    test_from_text(root);
    test_organize_replans(root);
    test_run_done(root);
    test_run_and_cancel(root);
    test_options_round(root);
    test_cancel_ways(root);
    test_destroy_mid_copy(root);
    test_change_while_reading(root);
    test_close_while_reading(root);
    test_fix_round(root);
    for (int i = 1; i + 1 < argc; ++i)
        if (std::strcmp(argv[i], "--design") == 0) design(QString::fromLocal8Bit(argv[i + 1]), root);
    return check_result();
}
