// convert_bench (plan 32 task 5, R17 K1..K4; ctest label slow): a synthetic Lightroom catalog with its photo files, converted through the window (never
// shown) as a user would. Per N photos: half of them rated, 10 keywords each, N/25 virtual copies, 300 collections with 2N places.
//   test_convert_bench                    N = 50,000 in a temporary folder, one run
//   test_convert_bench --make <dir> <N>   the data only
//   test_convert_bench --run <dir>        one measured run over it (a process of its own, so the peak memory is the conversion's)
// The new catalog is deleted after each run; the data is in a folder of the caller's and is the caller's to delete.
#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#else
#include <sys/resource.h>
#endif

#include <QApplication>
#include <QElapsedTimer>
#include <QStackedWidget>
#include <QTemporaryDir>
#include <QThread>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include "app/catalog.hpp"
#include "app/collections.hpp"
#include "app/style.hpp"
#include "convert/convert_window.hpp"
#include "tests/check.hpp"
#include "tests/convert_fixture.hpp"

using namespace otaru;
using namespace otaru::app;
using namespace otaru::convert;
using convert_test::LrcatBuilder;
using convert_test::make_file;
namespace fs = std::filesystem;

namespace {

constexpr int kCollections = 300, kKeywords = 500, kPerPhoto = 10, kPerFolder = 500;

void make(const fs::path& dir, int n) {
    const fs::path photos = dir / L"photos";
    LrcatBuilder b(dir / L"lr" / L"Catalog.lrcat");
    b.exec("BEGIN");
    const qint64 root = b.root(QString::fromStdWString(photos.generic_wstring()) + "/");
    std::vector<qint64> keywords, images;
    const qint64 top = b.keyword({});
    for (int k = 0; k < kKeywords; ++k) keywords.push_back(b.keyword(QStringLiteral("keyword %1").arg(k), top));
    qint64 folder = 0;
    for (int i = 0; i < n; ++i) {
        const std::wstring sub = L"f" + std::to_wstring(i / kPerFolder);
        if (i % kPerFolder == 0) folder = b.folder(root, QString::fromStdWString(sub) + "/");
        const QString name = QStringLiteral("DSC%1").arg(i, 6, 10, QLatin1Char('0'));
        make_file(photos / sub / (name.toStdWString() + L".ARW"), name.toStdString());
        const qint64 image = b.image(b.file(folder, name, "ARW"), i % 2 ? QVariant(1 + i % 5) : QVariant());
        images.push_back(image);
        for (int k = 0; k < kPerPhoto; ++k) b.tag(image, keywords[size_t((i + k * 47) % kKeywords)]);
    }
    for (int i = 0; i < n / 25; ++i) {
        const qint64 file = b.exec("SELECT rootFile FROM Adobe_images WHERE id_local = ?", {images[size_t(i)]}).toLongLong();
        b.image(file, 3, 0.0, "", images[size_t(i)]);
    }
    for (int c = 0; c < kCollections; ++c) {
        const qint64 id = b.collection(QStringLiteral("Collection %1").arg(c));
        for (int p = 0; p < 2 * n / kCollections; ++p) b.member(id, images[size_t((c * 131 + p) % n)], p);
    }
    b.exec("COMMIT");
}

double mib(size_t bytes) { return double(bytes) / (1024.0 * 1024.0); }

void run(const fs::path& dir) {
    const fs::path documents = dir / L"documents";
    std::error_code ec;
    fs::remove_all(documents, ec);
    ConvertWindow w(documents);
    w.ask_lrcat = [&] { return dir / L"lr" / L"Catalog.lrcat"; };
    QElapsedTimer clock;
    clock.start();
    std::map<Str, qint64> first;   // worker thread; read after the job has ended
    w.on_step = [&](Str stage) { first.try_emplace(stage, clock.elapsed()); };
    qint64 longest = 0;
    Str longest_at = Str::Count;
    const auto drive = [&](const char* what, const auto& begin) {
        qint64 last = clock.nsecsElapsed();
        const auto tick = [&] {
            const qint64 now = clock.nsecsElapsed();
            if (now - last > longest) longest = now - last, longest_at = w.busy() ? Str::ConvertStageFind : Str::Count;
            last = now;
        };
        const qint64 from = clock.elapsed();
        begin();
        tick();
        while (w.busy()) {
            QApplication::processEvents();
            tick();
            QThread::msleep(1);
            last = clock.nsecsElapsed();   // the sleep is not the window's work
        }
        const qint64 took = clock.elapsed() - from;
        std::printf("%-6s %8.1f s\n", what, double(took) / 1000.0);
        return took;
    };
    const qint64 read = drive("read", [&] { w.choose_lrcat(); });
    CHECK_EQ(w.pages()->currentIndex(), 1);
    const qint64 wrote = drive("write", [&] { w.start(); });
    CHECK_EQ(w.pages()->currentIndex(), 3);
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS memory{};
    GetProcessMemoryInfo(GetCurrentProcess(), &memory, sizeof memory);
#else
    rusage used{};
    getrusage(RUSAGE_SELF, &used);
    const struct { size_t PeakWorkingSetSize, PeakPagefileUsage; } memory{size_t(used.ru_maxrss), size_t(used.ru_maxrss)};   // bytes on a Mac
#endif
    for (const auto& [stage, at] : first) std::printf("  stage at %8.1f s  %s\n", double(at) / 1000.0, narrow(tr(stage)).c_str());
    std::printf("K1 total %.1f s (read %.1f, write %.1f)\n", double(read + wrote) / 1000.0, double(read) / 1000.0, double(wrote) / 1000.0);
    std::printf("K2 peak working set %.0f MiB, peak commit %.0f MiB\n", mib(memory.PeakWorkingSetSize), mib(memory.PeakPagefileUsage));
    std::printf("K3 longest window stall %.0f ms\n", double(longest) / 1e6);
    std::printf("K4 collections %.1f s\n", double(first[Str::ConvertStagePhotos] - first[Str::ConvertStageCollections]) / 1000.0);
    {
        const auto cat = Catalog::open(w.target(), false);
        const CollectionStore store(cat->collections_file());
        std::printf("check: %zu photos, %zu collections, report %zu photos + %zu copies\n", cat->photos().size(), store.list().size(), w.report().photos,
                    w.report().copies);
        CHECK_EQ(store.list().size(), size_t(kCollections));
        CHECK_EQ(cat->photos().size(), w.report().photos + w.report().copies);
    }
    fs::remove_all(documents, ec);
}

}  // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    style::apply();
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc == 4 && std::strcmp(argv[1], "--make") == 0) {
        make(fs::path(QString::fromLocal8Bit(argv[2]).toStdWString()), std::atoi(argv[3]));
    } else if (argc == 3 && std::strcmp(argv[1], "--run") == 0) {
        run(fs::path(QString::fromLocal8Bit(argv[2]).toStdWString()));
    } else {
        QTemporaryDir tmp;
        const fs::path dir = fs::path(tmp.path().toStdWString()).make_preferred();
        make(dir, 50000);
        run(dir);
    }
    return check_result();
}
