// convert_window (plan 32 task 5): the converter's window, made and driven, never shown, the pickers faked (never a native dialog). The catalogs are made
// here with Qt SQL; everything, the temp folder and the "Documents" folder too, is inside a QTemporaryDir. `--design <folder>` writes the design pictures.
#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFontDatabase>
#include <QLabel>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QStackedWidget>
#include <QTemporaryDir>
#include <QTextDocument>
#include <QThread>

#include <atomic>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "app/catalog.hpp"
#include "app/collections.hpp"
#include "app/edits.hpp"
#include "app/metadata_store.hpp"
#include "app/style.hpp"
#include "app/theme.hpp"
#include "convert/convert_window.hpp"
#include "engine/paths.hpp"
#include "tests/check.hpp"
#include "tests/convert_fixture.hpp"

using namespace otaru;
using namespace otaru::app;
using namespace otaru::convert;
using convert_test::FolderStamp;
using convert_test::LrcatBuilder;
using convert_test::make_file;
namespace fs = std::filesystem;

namespace {

QString q(const fs::path& p) { return QString::fromStdWString(p.generic_wstring()); }
std::string bytes_of(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}
std::wstring text(Str id) { return std::wstring(tr(id)); }

// <tmp>\lr (the catalog), <tmp>\here (three of its five photos), <tmp>\moved (all five), <tmp>\documents, <tmp>\temp (the process's temp folder)
struct Rig {
    QTemporaryDir tmp;
    fs::path base = fs::path(tmp.path().toStdWString()).make_preferred(), lr = base / L"lr", here = base / L"here", moved = base / L"moved",
             documents = base / L"documents", temp = base / L"temp", lrcat = lr / L"Catalog.lrcat", target = documents / L"OTARU" / L"Lightroom_Catalog.otaru";
    QByteArray was = qgetenv("TMP");
    Rig() {
        for (const fs::path& p : {lr, here, moved, documents, temp}) fs::create_directories(p);
        qputenv("TMP", QString::fromStdWString(temp.wstring()).toUtf8());
    }
    ~Rig() { qputenv("TMP", was); }
    // five photos, rated 1..5, with a keyword and a collection; the root is `root`
    void catalog(const QString& root) {
        for (int i = 0; i < 5; ++i) {
            const std::wstring name = L"p" + std::to_wstring(i) + L".ARW";
            make_file(moved / name, "photo " + std::to_string(i));
            if (i < 3) make_file(here / name, "photo " + std::to_string(i));
        }
        LrcatBuilder b(lrcat);
        const qint64 top = b.folder(b.root(root), "");
        const qint64 sea = b.keyword("sea", b.keyword({})), trip = b.collection("Trip");
        for (int i = 0; i < 5; ++i) {
            const qint64 image = b.image(b.file(top, "p" + QString::number(i), "ARW"), i + 1);
            b.tag(image, sea);
            b.member(trip, image);
        }
    }
    void catalog() { catalog(q(here) + "/"); }
    std::unique_ptr<ConvertWindow> window() {
        auto w = std::make_unique<ConvertWindow>(documents);
        w->ask_lrcat = [this] { return lrcat; };
        w->ask_xmp_folder = [this] { return moved; };
        w->ask_root = [this](const fs::path&) { return moved; };
        w->ask_target = [](const fs::path&) { return fs::path(); };
        return w;
    }
    // nothing of a conversion that did not happen is left
    void nothing_left(const convert_test::Stamp& before) {
        CHECK(!fs::exists(documents / L"OTARU"));
        CHECK(fs::is_empty(temp));
        CHECK(FolderStamp(lr) == before);
    }
};

bool settle(ConvertWindow& w, int ms = 20000) {
    QElapsedTimer t;
    t.start();
    while (w.busy() && t.elapsed() < ms) {
        QApplication::processEvents();
        QThread::msleep(2);
    }
    QApplication::processEvents();
    return !w.busy();
}

QLabel* label(ConvertWindow& w, const char* name) { return w.findChild<QLabel*>(QString::fromLatin1(name)); }
QPushButton* button(ConvertWindow& w, const QString& name) { return w.findChild<QPushButton*>(name); }
std::wstring shown(ConvertWindow& w, const char* name) {
    QLabel* l = label(w, name);
    return l && !l->isHidden() ? l->text().toStdWString() : std::wstring();
}
bool enabled(ConvertWindow& w, const char* name) { return button(w, QString::fromLatin1(name))->isEnabled(); }
std::wstring found_text(int found, int total) {
    return QString::fromStdWString(text(Str::ConvertFoundPhotos)).arg(found).arg(total).toStdWString();
}
size_t count_of(const QString& s, const QString& part) { return size_t(s.count(part)); }

void whole_way() {
    Rig rig;
    rig.catalog();
    const convert_test::Stamp before = FolderStamp(rig.lr);
    auto w = rig.window();
    button(*w, "convert_choose_lrcat")->click();
    CHECK(settle(*w));
    CHECK_EQ(w->pages()->currentIndex(), 1);
    CHECK(shown(*w, "convert_found") == found_text(3, 5));
    CHECK(!shown(*w, "convert_missing_added").empty());
    CHECK(shown(*w, "convert_none_found").empty());
    CHECK(w->target() == rig.target);
    CHECK(w->problem().empty() && enabled(*w, "convert_start"));
    CHECK(!fs::exists(rig.documents / L"OTARU"));   // looking makes nothing
    button(*w, "convert_choose_root_0")->click();
    CHECK(settle(*w));
    CHECK(shown(*w, "convert_found") == found_text(5, 5));
    CHECK(shown(*w, "convert_missing_added").empty());
    button(*w, "convert_start")->click();
    CHECK(settle(*w));
    CHECK_EQ(w->pages()->currentIndex(), 3);
    CHECK_EQ(w->report().photos, size_t(5));
    CHECK_EQ(w->report().found, size_t(5));
    CHECK(label(*w, "convert_open_path")->text().toStdWString() == rig.target.wstring());
    CHECK(shown(*w, "convert_open_it") == text(Str::ConvertOpenIt));
    CHECK(w->findChild<QPlainTextEdit*>()->toPlainText().startsWith(QString::fromStdWString(text(Str::ConvertNoDevelop))));
    CHECK(fs::is_empty(rig.temp));
    CHECK(FolderStamp(rig.lr) == before);
    // the new catalog, opened as the app opens it
    const auto cat = Catalog::open(rig.target, false);
    EditStore edits(cat->edits_dir());
    const MetadataStore metadata(cat->metadata_file());
    const CollectionStore store(cat->collections_file());
    CHECK_EQ(cat->photos().size(), size_t(5));
    int stars = 0;
    for (const PhotoRef& p : cat->photos()) {
        const auto r = edits.load(p);
        CHECK(r.has_value());
        if (r) stars += r->start_meta.rating;
        CHECK(p.path.parent_path() == rig.moved);
        CHECK(metadata.get(p.path).keywords == std::vector<std::wstring>{L"sea"});
    }
    CHECK_EQ(stars, 15);
    CHECK_EQ(store.list().size(), size_t(1));
    w->start();   // nothing to convert twice
    CHECK(!w->busy());
}

void count_before_convert() {
    Rig rig;
    rig.catalog();
    auto w = rig.window();
    CHECK(!w->problem().empty());
    w->start();
    CHECK(!w->busy());
    CHECK_EQ(w->pages()->currentIndex(), 0);
    w->choose_lrcat();
    w->start();   // while it reads: nothing
    CHECK(settle(*w));
    CHECK_EQ(w->pages()->currentIndex(), 1);
    CHECK(!fs::exists(rig.documents / L"OTARU"));
    w->cancel();   // Back
    CHECK_EQ(w->pages()->currentIndex(), 0);
    w->start();
    CHECK(!w->busy());
    CHECK(!fs::exists(rig.documents / L"OTARU"));
}

void zero_found_warns() {
    Rig rig;
    rig.catalog(q(rig.base / L"gone") + "/");
    auto w = rig.window();
    w->choose_lrcat();
    CHECK(settle(*w));
    CHECK(shown(*w, "convert_found") == found_text(0, 5));
    CHECK(shown(*w, "convert_none_found") == text(Str::ConvertNoneFound));
    CHECK(label(*w, "convert_none_found")->palette().color(QPalette::WindowText) == style::colour(theme::danger_text(false)));
    CHECK(enabled(*w, "convert_start"));
    w->start();
    CHECK(settle(*w));
    CHECK_EQ(w->pages()->currentIndex(), 3);
    CHECK_EQ(Catalog::open(rig.target, false)->photos().size(), size_t(5));
}

void refusals_shown() {
    Rig rig;
    rig.catalog();
    auto w = rig.window();
    const auto refused_at_0 = [&](Str why) {
        w->choose_lrcat();
        CHECK(settle(*w));
        CHECK_EQ(w->pages()->currentIndex(), 0);
        CHECK(shown(*w, "convert_failed").find(text(why)) != std::wstring::npos);
        CHECK(!w->problem().empty());
    };
    make_file(rig.lr / L"Catalog.lrcat.lock", "");
    refused_at_0(Str::ConvertInUse);
    fs::remove(rig.lr / L"Catalog.lrcat.lock");
    fs::remove(rig.lrcat);
    { LrcatBuilder other(rig.lrcat); other.exec("DROP TABLE Adobe_images"); }
    refused_at_0(Str::ConvertNotLightroom);
    fs::remove(rig.lrcat);
    rig.catalog();
    w->choose_lrcat();
    CHECK(settle(*w));
    CHECK_EQ(w->pages()->currentIndex(), 1);
    CHECK(shown(*w, "convert_failed").empty());
    make_file(rig.base / L"full.otaru" / L"mine.txt", "mine");
    for (const auto& [target, why] : std::vector<std::pair<fs::path, Str>>{{rig.base / L"full.otaru", Str::ConvertTargetNotEmpty},
                                                                          {rig.base / L"new", Str::ConvertNotOtaruName},
                                                                          {rig.lr / L"in.otaru", Str::ConvertTargetInSource},
                                                                          {rig.here / L"in.otaru", Str::ConvertTargetInPhotos}}) {
        w->set_target(target);
        CHECK(settle(*w));
        CHECK(w->problem() == text(why));
        CHECK(shown(*w, "convert_problem") == text(why));
        CHECK(!enabled(*w, "convert_start"));
        w->start();
        CHECK(!w->busy());
        CHECK_EQ(w->pages()->currentIndex(), 1);
    }
    CHECK(!fs::exists(rig.base / L"new") && !fs::exists(rig.lr / L"in.otaru") && !fs::exists(rig.here / L"in.otaru"));
    w->set_target(rig.base / L"ok.otaru");
    CHECK(settle(*w));
    CHECK(w->problem().empty() && shown(*w, "convert_problem").empty() && enabled(*w, "convert_start"));
    make_file(rig.base / L"ok.otaru" / L"late.txt", "appeared after the check");   // the writer looks again
    w->start();
    CHECK(settle(*w));
    CHECK_EQ(w->pages()->currentIndex(), 1);
    CHECK(shown(*w, "convert_problem").find(text(Str::ConvertTargetNotEmpty)) != std::wstring::npos);
    CHECK(fs::exists(rig.base / L"ok.otaru" / L"late.txt"));
}

void cancel_each_stage() {
    for (const Str stage : {Str::ConvertStageCopy, Str::ConvertStageRead, Str::ConvertStageFind, Str::ConvertStageSidecars, Str::ConvertStageRecords,
                            Str::ConvertStageMetadata, Str::ConvertStageCollections, Str::ConvertStagePhotos}) {
        Rig rig;
        rig.catalog();
        const convert_test::Stamp before = FolderStamp(rig.lr);
        auto w = rig.window();
        const bool writing = stage == Str::ConvertStageRecords || stage == Str::ConvertStageMetadata || stage == Str::ConvertStageCollections ||
                             stage == Str::ConvertStagePhotos;
        bool reached = false;
        w->on_step = [&](Str at) {
            if (at == stage) reached = true, w->cancel();
        };
        w->choose_lrcat();
        CHECK(settle(*w));
        if (writing) {
            w->start();
            CHECK_EQ(w->pages()->currentIndex(), 2);
            CHECK(settle(*w));
        }
        CHECK(reached);
        CHECK_EQ(w->pages()->currentIndex(), writing ? 1 : 0);
        CHECK(shown(*w, writing ? "convert_problem" : "convert_failed").empty());
        rig.nothing_left(before);
        if (writing) {   // and it can be started again
            w->on_step = {};
            w->start();
            CHECK(settle(*w));
            CHECK_EQ(w->pages()->currentIndex(), 3);
        }
    }
}

void close_while_running() {
    for (const Str stage : {Str::ConvertStageRead, Str::ConvertStageRecords, Str::ConvertStagePhotos}) {
        const bool writing = stage != Str::ConvertStageRead;
        for (const bool destroy : {false, true}) {   // the close box; the window destroyed
            Rig rig;
            rig.catalog();
            const convert_test::Stamp before = FolderStamp(rig.lr);
            auto w = rig.window();
            std::atomic<bool> reached{false};
            w->on_step = [&](Str at) {
                if (at == stage && !reached.exchange(true)) QThread::msleep(100);
            };
            int closed = 0;
            QObject::connect(w.get(), &QDialog::finished, [&] { ++closed; });
            w->choose_lrcat();
            if (writing) {
                CHECK(settle(*w));
                w->start();
            }
            for (int i = 0; i < 2000 && !reached; ++i) QThread::msleep(2);
            CHECK(reached);
            if (destroy) {
                w.reset();
            } else {
                w->reject();
                CHECK_EQ(closed, 0);   // not before the job has ended
                CHECK(settle(*w));
                CHECK_EQ(closed, 1);
            }
            rig.nothing_left(before);
        }
    }
}

// Every button does its own work: Cancel, Back, the target's Choose, and Close on the first and on the last page.
void buttons_pressed() {
    Rig rig;
    rig.catalog();
    const convert_test::Stamp before = FolderStamp(rig.lr);
    auto w = rig.window();
    std::atomic<bool> go{false};
    w->on_step = [&](Str) {
        while (!go) QThread::msleep(2);
    };
    w->choose_lrcat();
    CHECK_EQ(w->pages()->currentIndex(), 2);
    button(*w, "convert_cancel")->click();
    go = true;
    CHECK(settle(*w));
    CHECK_EQ(w->pages()->currentIndex(), 0);
    rig.nothing_left(before);
    w->on_step = {};
    w->choose_lrcat();
    CHECK(settle(*w));
    CHECK_EQ(w->pages()->currentIndex(), 1);
    button(*w, "convert_back")->click();
    CHECK_EQ(w->pages()->currentIndex(), 0);
    CHECK(!w->problem().empty());
    w->choose_lrcat();
    CHECK(settle(*w));
    fs::path asked_at;
    w->ask_target = [&](const fs::path& at) {
        asked_at = at;
        return rig.base / L"mine";   // a name without .otaru: it gets it, as in the app
    };
    button(*w, "convert_choose_target")->click();
    CHECK(settle(*w));
    CHECK(asked_at == rig.target);
    CHECK(w->target() == rig.base / L"mine.otaru");
    CHECK(shown(*w, "convert_target") == (rig.base / L"mine.otaru").wstring());
    w->start();
    CHECK(settle(*w));
    CHECK_EQ(w->pages()->currentIndex(), 3);
    int closed = 0;
    QObject::connect(w.get(), &QDialog::finished, [&] { ++closed; });
    button(*w, "convert_done_close")->click();
    CHECK_EQ(closed, 1);
    auto first = rig.window();
    QObject::connect(first.get(), &QDialog::finished, [&] { ++closed; });
    button(*first, "convert_close")->click();
    CHECK_EQ(closed, 2);
}

// The progress page while a job stands still at its fifth record, and the numbers on the last page.
void progress_and_summary() {
    Rig rig;
    rig.catalog();
    auto w = rig.window();
    w->choose_lrcat();
    CHECK(settle(*w));
    std::atomic<int> records{0};
    std::atomic<bool> go{false};
    w->on_step = [&](Str at) {
        if (at == Str::ConvertStageRecords && ++records == 5)
            while (!go) QThread::msleep(2);
    };
    w->start();
    for (int i = 0; i < 2000 && records < 5; ++i) QThread::msleep(2);
    QApplication::processEvents();
    auto* bar = w->findChild<QProgressBar*>();
    CHECK(shown(*w, "convert_stage") == text(Str::ConvertStageRecords));
    CHECK(shown(*w, "convert_count") == L"3 / 5");
    CHECK_EQ(bar->maximum(), 1000);
    CHECK_EQ(bar->value(), 600);
    go = true;
    CHECK(settle(*w));
    CHECK_EQ(w->pages()->currentIndex(), 3);
    const QStringList numbers = QString::fromStdWString(shown(*w, "convert_summary")).split(u'\n');
    CHECK_EQ(numbers.size(), qsizetype(5));
    CHECK(numbers.contains(QString::fromStdWString(text(Str::ConvertPhotos)).arg(5)));
    CHECK(numbers.contains(QString::fromStdWString(text(Str::ConvertFound)).arg(3).arg(5)));
    CHECK(numbers.contains(QString::fromStdWString(text(Str::ConvertCollections)).arg(1)));
    w->show_progress(Str::ConvertStageCopy, 1, 4);   // bytes: a percentage
    CHECK(label(*w, "convert_count")->text() == QStringLiteral("25 %"));
    w->show_progress(Str::ConvertStageFind, 0, 0);   // no number yet
    CHECK(label(*w, "convert_count")->text().isEmpty() && bar->maximum() == 0);
}

// Closed while it writes, and something in the new folder cannot be taken back: the window stays and names it.
void close_over_failed_cleanup() {
    Rig rig;
    rig.catalog();
    auto w = rig.window();
    w->choose_lrcat();
    CHECK(settle(*w));
    std::atomic<bool> reached{false}, go{false};
    w->on_step = [&](Str at) {
        if (at != Str::ConvertStageRecords || reached) return;
        make_file(rig.target / L"theirs.txt", "not the converter's");
        reached = true;
        while (!go) QThread::msleep(2);
    };
    int closed = 0;
    QObject::connect(w.get(), &QDialog::finished, [&] { ++closed; });
    w->start();
    for (int i = 0; i < 2000 && !reached; ++i) QThread::msleep(2);
    w->reject();
    go = true;
    CHECK(settle(*w));
    CHECK_EQ(closed, 0);
    CHECK_EQ(w->pages()->currentIndex(), 1);
    CHECK(shown(*w, "convert_problem").find(text(Str::ConvertNotRemoved)) != std::wstring::npos);
    CHECK(shown(*w, "convert_problem").find(L"theirs.txt") != std::wstring::npos);
    w->reject();
    CHECK_EQ(closed, 1);
}

// Closed when the catalog is written already: it is there, so the window says so instead of going away.
void close_after_the_last_step() {
    Rig rig;
    rig.catalog();
    auto w = rig.window();
    w->choose_lrcat();
    CHECK(settle(*w));
    int closed = 0;
    QObject::connect(w.get(), &QDialog::finished, [&] { ++closed; });
    w->start();
    for (int i = 0; i < 2000 && !fs::exists(rig.target / L"conversion-report.txt"); ++i) QThread::msleep(5);   // no event is handled here
    QThread::msleep(300);
    w->reject();
    CHECK(settle(*w));
    CHECK_EQ(closed, 0);
    CHECK_EQ(w->pages()->currentIndex(), 3);
    CHECK(Catalog::open(rig.target, false)->photos().size() == 5);
    w->reject();
    CHECK_EQ(closed, 1);
}

// Something that is no std::exception is a failure like any other, not the end of the program.
void anything_thrown() {
    Rig rig;
    rig.catalog();
    auto w = rig.window();
    w->on_step = [](Str) { throw 1; };
    w->choose_lrcat();
    CHECK(settle(*w));
    CHECK_EQ(w->pages()->currentIndex(), 0);
    CHECK(shown(*w, "convert_failed").find(text(Str::ConvertUnreadable)) != std::wstring::npos);
}

// A picked network path is refused before any job, on the page it was picked on, and what was read stays. The paths are device forms of folders that are
// there, on this disk: they are refused by the same rule, and a mistake here asks no server.
void network_picks_refused() {
    Rig rig;
    rig.catalog();
    const auto device = [](const fs::path& p) { return fs::path(L"\\\\?\\" + p.wstring()); };
    auto w = rig.window();
    const auto refused = [&](int page, const char* where) {
        CHECK(!w->busy());
        CHECK(settle(*w));
        CHECK_EQ(w->pages()->currentIndex(), page);
        CHECK(shown(*w, where) == text(Str::ConvertNetwork));
    };
    w->ask_lrcat = [&] { return device(rig.lrcat); };
    button(*w, "convert_choose_lrcat")->click();
    refused(0, "convert_failed");
    w->ask_xmp_folder = [&] { return device(rig.moved); };
    button(*w, "convert_choose_xmp")->click();
    refused(0, "convert_failed");
    w->ask_lrcat = [&] { return rig.lrcat; };
    w->choose_lrcat();
    CHECK(settle(*w));
    CHECK_EQ(w->pages()->currentIndex(), 1);
    w->ask_root = [&](const fs::path&) { return device(rig.moved); };
    button(*w, "convert_choose_root_0")->click();
    refused(1, "convert_problem");
    CHECK(shown(*w, "convert_found") == found_text(3, 5));
    w->ask_target = [&](const fs::path&) { return device(rig.base / L"net"); };
    button(*w, "convert_choose_target")->click();
    refused(1, "convert_problem");
    CHECK(w->target() == rig.target);
    CHECK(!fs::exists(rig.base / L"net.otaru"));
    w->start();   // with what was there before
    CHECK(settle(*w));
    CHECK_EQ(w->pages()->currentIndex(), 3);
    ConvertWindow redirected(device(rig.documents));   // a Documents folder on a server: the place must be chosen
    redirected.ask_lrcat = [&] { return rig.lrcat; };
    redirected.choose_lrcat();
    CHECK(settle(redirected));
    CHECK(redirected.target().empty());
    CHECK(redirected.problem() == text(Str::ConvertNeedTarget));
}

// Page 1 says before converting which photos are left out, and why; only a folder that was looked in can have missing ones.
void left_out_said() {
    const auto left = [](int n) { return QString::fromStdWString(text(Str::ConvertLeftOut)).arg(n).toStdWString(); };
    Rig rig;
    {
        LrcatBuilder b(rig.lrcat);
        make_file(rig.here / L"a.ARW", "a");
        b.image(b.file(b.folder(b.root(q(rig.here) + "/"), ""), "a", "ARW"));
        const qint64 mac = b.folder(b.root(otaru::kMac ? "Q:/P/" : "/Volumes/P/"), "");   // the other system's
        for (int i = 0; i < 3; ++i) b.image(b.file(mac, "m" + QString::number(i), "ARW"));
    }
    auto w = rig.window();
    w->choose_lrcat();
    CHECK(settle(*w));
    CHECK(shown(*w, "convert_left_out") == left(3));
    CHECK(shown(*w, "convert_missing_added").empty());
    CHECK(shown(*w, "convert_network").empty());
    w->set_root(1, rig.moved);   // none of them is there
    CHECK(settle(*w));
    CHECK(shown(*w, "convert_left_out").empty());
    CHECK(!shown(*w, "convert_missing_added").empty());

    Rig net;
    net.catalog("//?/" + q(net.here) + "/");
    w = net.window();
    fs::path asked_at = L"unset";
    w->ask_root = [&](const fs::path& at) {
        asked_at = at;
        return net.moved;
    };
    w->choose_lrcat();
    CHECK(settle(*w));
    CHECK(shown(*w, "convert_found") == found_text(0, 5));
    CHECK(shown(*w, "convert_left_out") == left(5));
    CHECK(shown(*w, "convert_network") == text(Str::ConvertNetwork));
    CHECK(shown(*w, "convert_root") == L"//?/" + q(net.here).toStdWString() + L"/");
    button(*w, "convert_choose_root_0")->click();
    CHECK(settle(*w));
    CHECK(asked_at.empty());
    CHECK(shown(*w, "convert_found") == found_text(5, 5));
    CHECK(shown(*w, "convert_left_out").empty() && shown(*w, "convert_network").empty());
}

// A path in a tooltip is text, whatever is in it: Qt would load the picture a tag names.
void tooltips_are_text() {
    Rig rig;
    const QString root = "/Volumes/<img src=\"C:/x.png\"> <b>a &amp;  b</b>/";
    rig.catalog(root);
    auto w = rig.window();
    w->choose_lrcat();
    CHECK(settle(*w));
    CHECK(label(*w, "convert_root")->text() == root);
    for (const char* name : {"convert_root", "convert_from", "convert_target"}) {
        const QString tip = label(*w, name)->toolTip();
        QTextDocument shown_as;
        Qt::mightBeRichText(tip) ? shown_as.setHtml(tip) : shown_as.setPlainText(tip);   // as QToolTip decides
        CHECK(!tip.contains(QStringLiteral("<img")));
        CHECK(shown_as.toPlainText() == label(*w, name)->text());
    }
}

void config_not_written() {
    Rig rig;
    const fs::path config = rig.base / L"config", app_json = config / L"app.json";
    fs::create_directories(config);
    apply_app_settings(app_json);
    CHECK(!fs::exists(app_json));
    CHECK(language() == Lang::En);
    make_file(app_json, R"({"language":"ko","theme":"light_gray","unknown":1})");
    const std::string was = bytes_of(app_json);
    apply_app_settings(app_json);
    CHECK(language() == Lang::Ko);
    CHECK(style::current_theme() == theme::ThemeName::LightGray);
    CHECK(bytes_of(app_json) == was);
    CHECK_EQ(std::distance(fs::directory_iterator(config), fs::directory_iterator()), ptrdiff_t(1));
    set_language(Lang::En);
    style::set_theme(theme::ThemeName::DarkGray);
}

void korean() {
    set_language(Lang::Ko);
    Rig rig;
    rig.catalog();
    auto w = rig.window();
    CHECK(w->windowTitle() == QString::fromStdWString(L"OTARU 카탈로그로 변환"));
    CHECK(button(*w, "convert_choose_xmp")->text() == QString::fromStdWString(L"XMP가 있는 폴더…"));
    w->choose_lrcat();
    CHECK(settle(*w));
    CHECK(shown(*w, "convert_found") == L"사진 5장 중 3장을 찾음");
    w->start();
    CHECK(settle(*w));
    CHECK(shown(*w, "convert_open_it") == L"OTARU의 파일 › 카탈로그 열기…로 여세요.");
    CHECK(bytes_of(rig.target / L"conversion-report.txt").find(narrow(L"현상 설정, 스냅샷, 얼굴은 옮기지 않습니다.")) != std::string::npos);
    set_language(Lang::En);
}

// A folder of XMP files: every photo below it, one root that cannot be chosen again.
void xmp_folder() {
    Rig rig;
    rig.catalog();
    const convert_test::Stamp before = FolderStamp(rig.moved);
    auto w = rig.window();
    button(*w, "convert_choose_xmp")->click();
    CHECK(settle(*w));
    CHECK(shown(*w, "convert_found") == found_text(5, 5));
    CHECK(!button(*w, "convert_choose_root_0"));
    w->start();
    CHECK(settle(*w));
    CHECK_EQ(w->report().photos, size_t(5));
    CHECK(FolderStamp(rig.moved) == before);
}

void long_report() {
    Rig rig;
    {
        LrcatBuilder b(rig.lrcat);
        b.exec("BEGIN");
        const qint64 top = b.folder(b.root(q(rig.here) + "/"), "");
        for (int i = 0; i < 5000; ++i) b.image(b.file(top, "GONE" + QString::number(10000 + i), "ARW"));
        b.exec("COMMIT");
    }
    auto w = rig.window();
    w->choose_lrcat();
    CHECK(settle(*w));
    CHECK(w->height() <= 720);
    w->start();
    CHECK(settle(*w, 120000));
    CHECK_EQ(w->pages()->currentIndex(), 3);
    const QString box = w->findChild<QPlainTextEdit*>()->toPlainText();
    CHECK_EQ(count_of(box, "GONE"), size_t(200));
    CHECK(box.contains(QStringLiteral("4,800")));
    CHECK_EQ(count_of(QString::fromStdString(bytes_of(rig.target / L"conversion-report.txt")), "GONE"), size_t(5000));
    CHECK(w->height() <= 720);
}

// ---- the design pictures (made-up names: nothing of the temporary folder shows) ----

void design(const QString& folder) {
    QDir().mkpath(folder);
    for (const Lang lang : {Lang::En, Lang::Ko})
        for (const theme::ThemeName th : {theme::ThemeName::DarkGray, theme::ThemeName::LightGray}) {
            set_language(lang);
            style::set_theme(th);
            Rig rig;
            {
                LrcatBuilder b(rig.lrcat);
                const qint64 kyoto = b.folder(b.root(q(rig.here) + "/"), ""), trip = b.folder(b.root(q(rig.base / L"Trips") + "/"), "");
                const qint64 mac = b.folder(b.root("/Volumes/Photos/Otaru/"), ""), nas = b.folder(b.root("//NAS/Photos/2025/"), "");
                const qint64 set = b.collection("Japan", {}, "group"), pick = b.collection("Kyoto picks", set);
                for (int i = 0; i < 24; ++i) {
                    const QString name = QStringLiteral("DSC0%1").arg(1200 + i);
                    if (i < 14) make_file(rig.here / (name.toStdWString() + L".ARW"), "p");
                    const qint64 image = b.image(b.file(i < 16 ? kyoto : i < 20 ? trip : i < 22 ? mac : nas, name, "ARW"), i % 6, 0.0, i % 7 == 3 ? "To Print" : "");
                    if (i % 4 == 0) b.member(pick, image);
                }
                b.keyword("unused", b.keyword({}));
            }
            const auto save = [&](ConvertWindow& w, const char* what) {
                const auto set_text = [&](const char* name, const QString& t) {
                    if (QLabel* l = label(w, name)) l->setText(t);
                };
                set_text("convert_from", QStringLiteral("D:\\Lightroom\\Travel\\Travel.lrcat"));
                set_text("convert_target", QStringLiteral("C:\\Users\\Hana\\Documents\\OTARU\\Lightroom_Catalog.otaru"));
                set_text("convert_open_path", QStringLiteral("C:\\Users\\Hana\\Documents\\OTARU\\Lightroom_Catalog.otaru"));
                const QList<QLabel*> roots = w.findChildren<QLabel*>(QStringLiteral("convert_root"));
                const QStringList names{"D:\\Photos\\Kyoto 2026", "E:\\Archive\\Trips", "/Volumes/Photos/Otaru/", "//NAS/Photos/2025/"};
                for (qsizetype i = 0; i < roots.size() && i < names.size(); ++i) roots[i]->setText(names[i]);
                if (auto* box = w.findChild<QPlainTextEdit*>()) {
                    QString t = box->toPlainText();
                    for (const QString& from : {q(rig.here), QDir::toNativeSeparators(q(rig.here))}) t.replace(from, QStringLiteral("D:\\Photos\\Kyoto 2026"));
                    for (const QString& from : {q(rig.base), QDir::toNativeSeparators(q(rig.base))}) t.replace(from, QStringLiteral("E:\\Archive"));
                    box->setPlainText(t);
                }
                const QString name = QStringLiteral("%1/%2_%3_%4.png")
                                         .arg(folder, QString::fromLatin1(what), lang == Lang::En ? "en" : "ko",
                                              th == theme::ThemeName::DarkGray ? "dark" : "light");
                CHECK(w.grab().save(name));
            };
            {
                auto w = rig.window();
                save(*w, "0_choose");
                make_file(rig.lr / L"Catalog.lrcat.lock", "");
                w->choose_lrcat();
                CHECK(settle(*w));
                for (QLabel* l : {label(*w, "convert_failed")}) {
                    const QString t = l->text();
                    l->setText(t.left(t.lastIndexOf(QLatin1Char('\n')) + 1) + QStringLiteral("D:\\Lightroom\\Travel\\Travel.lrcat.lock"));
                }
                save(*w, "0_in_use");
                fs::remove(rig.lr / L"Catalog.lrcat.lock");
                w->choose_lrcat();
                CHECK(settle(*w));
                save(*w, "1_found");
                w->set_target(rig.lr / L"in.otaru");
                CHECK(settle(*w));
                save(*w, "1_problem");
                w->set_target(rig.target);
                CHECK(settle(*w));
                w->pages()->setCurrentIndex(2);
                w->show_progress(Str::ConvertStageRecords, 12400, 50000);
                save(*w, "2_progress");
                w->pages()->setCurrentIndex(1);
                w->start();
                CHECK(settle(*w));
                save(*w, "3_report");
            }
        }
    set_language(Lang::En);
    style::set_theme(theme::ThemeName::DarkGray);
}

}  // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    style::apply();   // the exe's font resources are not in a test: Pretendard from the source tree
    for (const char* f : {"Regular", "Medium", "SemiBold"})
        CHECK(QFontDatabase::addApplicationFont(QStringLiteral(OTARU_FONT_DIR "/Pretendard-%1.ttf").arg(QLatin1String(f))) >= 0);
    for (auto* test : {whole_way, count_before_convert, zero_found_warns, refusals_shown, cancel_each_stage, close_while_running, config_not_written, korean,
                       xmp_folder, long_report, buttons_pressed, progress_and_summary, close_over_failed_cleanup, close_after_the_last_step,
                       network_picks_refused, left_out_said, tooltips_are_text, anything_thrown}) {
        try {
            test();
        } catch (const std::exception& e) {
            std::cerr << "exception: " << e.what() << std::endl;
            ++check_failures();
        }
    }
    for (int i = 1; i + 1 < argc; ++i)
        if (std::strcmp(argv[i], "--design") == 0) design(QString::fromLocal8Bit(argv[i + 1]));
    return check_result();
}
