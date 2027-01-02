// catalog_read_only (plan 33 task 1): Catalog::open_read_only while another process has the catalog. One that holds it open: read all the same. Read-only
// open: another process opens it for writing all the same. One that saves photos.json (200 photos) and a record 2,000 times while this one reads without
// a pause: not one save fails, every value read is whole and none is older than the one before. In a QTemporaryDir only.
// This exe is the other process too: --hold <catalog> (until its stdin closes), --open <catalog>, --save <catalog>.
#include <QCoreApplication>
#include <QProcess>
#include <QTemporaryDir>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "app/catalog.hpp"
#include "app/edits.hpp"
#include "app/strings.hpp"
#include "tests/check.hpp"
#include "tests/os.hpp"

using namespace otaru;
using namespace otaru::app;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace {

constexpr int kSaves = 2000;
constexpr size_t kPhotos = 200;
const PhotoRef kEdited{here(L"C:\\otaru-read-only-test\\E.ARW"), 5, 7};

double ms_since(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }
QString qpath(const fs::path& p) { return QString::fromStdWString(p.wstring()); }

std::vector<PhotoRef> photos(int n) {   // the n-th save's: n is every photo's size
    std::vector<PhotoRef> v;
    for (size_t i = 0; i < kPhotos; ++i) v.push_back(PhotoRef{here(L"C:\\otaru-read-only-test\\DSC" + std::to_wstring(1000 + i) + L".ARW"), uint64_t(n), 7});
    return v;
}
PhotoRecord record(int n) {   // the n-th save's: n is every step's exposure
    PhotoRecord r;
    r.photo = kEdited;
    r.start.auto_exposure = false;
    RenderSettings s = r.start;
    s.exposure_ev = n / 1000.0;
    for (int i = 0; i < 20; ++i) r.steps.push_back({"exposure_ev", s, false, {}});
    r.position = r.steps.size();
    return r;
}

int hold(const fs::path& dir) {
    const std::unique_ptr<Catalog> c = Catalog::open(dir, false);
    std::cout << "open" << std::endl;
    std::string line;
    std::getline(std::cin, line);   // until the parent closes it
    return 0;
}

int save(const fs::path& dir) {   // prints how many saves failed and how long the longest took
    const std::unique_ptr<Catalog> c = Catalog::open(dir, false);
    EditStore edits(c->edits_dir());
    int failed = 0;
    edits.on_error = [&](const std::wstring& why) {   // on the write thread, before flush() returns
        ++failed;
        std::cerr << narrow(why) << std::endl;
    };
    edits.load(kEdited);   // as the app's open of the photo: the store knows the file it writes over
    double longest = 0;
    for (int n = 1; n <= kSaves; ++n) {
        const Clock::time_point t = Clock::now();
        try {
            c->add_photos(photos(n));
        } catch (const std::exception& e) {
            ++failed;
            std::cerr << e.what() << std::endl;
        }
        edits.save(record(n));
        edits.flush();
        longest = std::max(longest, ms_since(t));
    }
    std::cout << failed << " failed, longest " << longest << " ms" << std::endl;
    return failed == 0 ? 0 : 1;
}

struct Child {
    QProcess p;
    Child(const char* what, const fs::path& dir) {
        p.setProcessChannelMode(QProcess::ForwardedErrorChannel);
        p.start(QCoreApplication::applicationFilePath(), {QString::fromLatin1(what), qpath(dir)});
        CHECK(p.waitForStarted());
    }
    bool ended_well() { return (p.state() == QProcess::NotRunning || p.waitForFinished(120000)) && p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0; }
};

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    const QStringList args = QCoreApplication::arguments();
    if (args.size() == 3) {
        const fs::path dir = args[2].toStdWString();
        try {
            if (args[1] == QStringLiteral("--hold")) return hold(dir);
            if (args[1] == QStringLiteral("--open")) return Catalog::open(dir, false) ? 0 : 1;
            if (args[1] == QStringLiteral("--save")) return save(dir);
        } catch (const std::exception& e) {
            std::cerr << e.what() << std::endl;
        }
        return 1;
    }
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    if (!tmp.isValid()) return check_result();
    const fs::path dir = normal_path(fs::path(tmp.path().toStdWString()) / L"T.otaru");
    {
        const std::unique_ptr<Catalog> c = Catalog::open(dir, true);
        c->add_photos(photos(0));
        EditStore edits(c->edits_dir());
        edits.save(record(0));
        edits.flush();
    }

    // another process holds it: the same photos
    try {
        Child window("--hold", dir);
        CHECK(window.p.waitForReadyRead(30000) && fs::exists(dir / L"catalog.lock"));
        const std::unique_ptr<Catalog> c = Catalog::open_read_only(dir);
        CHECK(c->photos() == photos(0));
        window.p.closeWriteChannel();
        CHECK(window.ended_well());
    } catch (const std::exception& e) {
        std::cerr << "held elsewhere: " << e.what() << std::endl;
        ++check_failures();
    }

    // this one has it read-only: another process opens it
    {
        const std::unique_ptr<Catalog> c = Catalog::open_read_only(dir);
        CHECK(!fs::exists(dir / L"catalog.lock"));
        Child window("--open", dir);
        CHECK(window.ended_well());
    }

    // the saves and the reads at once
    size_t reads = 0, broken = 0;
    int listed = 0, edited = 0;   // the newest save seen
    double longest = 0;
    const Clock::time_point t = Clock::now();
    Child window("--save", dir);
    EditStore edits(dir / L"edits");
    const auto wrong = [&](const std::string& why) {
        if (++broken <= 10) std::cerr << "read " << reads << ": " << why << std::endl;
    };
    while (window.p.state() != QProcess::NotRunning && ms_since(t) < 300000) {
        const Clock::time_point one = Clock::now();
        try {
            const std::vector<PhotoRef> v = Catalog::open_read_only(dir)->photos();
            const int n = v.empty() ? -1 : int(v[0].size);
            if (n < listed || v != photos(n)) wrong("photos.json: " + std::to_string(v.size()) + " photos of save " + std::to_string(n));
            listed = std::max(listed, n);
        } catch (const std::exception& e) {
            wrong(e.what());
        }
        try {
            const std::optional<PhotoRecord> r = edits.load(kEdited);
            if (!r) {
                wrong("no record");
            } else {
                const int n = int(std::lround(r->steps.back().settings.exposure_ev * 1000));
                const bool whole = r->steps.size() == 20 && r->position == 20 && std::ranges::all_of(r->steps, [n](const HistoryStep& s) {
                    return s.settings.exposure_ev == n / 1000.0;
                });
                if (n < edited || !whole) wrong("a record of save " + std::to_string(n));
                edited = std::max(edited, n);
            }
        } catch (const std::exception& e) {
            wrong(e.what());
        }
        longest = std::max(longest, ms_since(one));
        ++reads;
        window.p.waitForFinished(0);   // no event loop here: its state is brought up to date
    }
    CHECK(window.ended_well());   // not one save failed
    std::printf("catalog_read_only: %d saves in %.0f ms: %s; %zu reads (longest %.0f ms), %zu broken\n", kSaves, ms_since(t),
                window.p.readAllStandardOutput().trimmed().constData(), reads, longest, broken);
    CHECK(reads > 100 && broken == 0);
    CHECK(Catalog::open_read_only(dir)->photos() == photos(kSaves));
    return check_result();
}
