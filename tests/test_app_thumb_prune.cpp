// app_thumb_prune: the disk caches' prune (plan 14c task 8, P14c-R15): prune_cache's limit and order, the film folder and other files
// left alone, ThumbCache pruning every 200th disk write on a worker and never on a read, a missing folder.
// argv[1]: a scratch folder under the build tree (checked with data_dir_refusal); the test makes and removes everything under it.
#include <QCoreApplication>
#include <QStringList>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#include "app/data_guard.hpp"
#include "app/film_store.hpp"
#include "app/library.hpp"
#include "app/thumbs.hpp"
#include "tests/check.hpp"

using namespace otaru::app;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
using FileTime = fs::file_time_type;

namespace {

void make_file(const fs::path& p, size_t bytes, FileTime used) {
    fs::create_directories(p.parent_path());
    {
        std::ofstream f(p, std::ios::binary);
        f << std::string(bytes, 'x');
    }
    fs::last_write_time(p, used);
}

size_t count_files(const fs::path& dir, const char* ext = ".jpg") {
    size_t n = 0;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(dir, ec))
        if (e.is_regular_file() && e.path().extension() == ext) ++n;
    return n;
}

uint64_t sum_files(const fs::path& dir) {
    uint64_t s = 0;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(dir, ec))
        if (e.is_regular_file()) s += e.file_size();
    return s;
}

// 60 files of 40,000..40,590 bytes over a 1 MiB limit: down to 3/4, the oldest gone, the newest kept
void test_limit(const fs::path& d) {
    const FileTime base = FileTime::clock::now() - 24h * 10;
    uint64_t total = 0;
    for (int i = 0; i < 60; ++i) {
        const size_t sz = 40'000 + size_t(i) * 10;
        make_file(d / ("f" + std::to_string(i) + ".jpg"), sz, base + std::chrono::minutes(i));   // i: older first
        total += sz;
    }
    const uint64_t limit = 1u << 20;
    CHECK(total > limit);
    CHECK_EQ(prune_cache(d, false, total, ".jpg"), total);   // at or under the limit: nothing
    CHECK_EQ(count_files(d), size_t(60));
    const uint64_t after = prune_cache(d, false, limit, ".jpg");
    CHECK(after <= limit / 4 * 3);
    CHECK_EQ(after, sum_files(d));
    CHECK(after > limit / 4 * 3 - 41'000);   // only as many as needed
    CHECK(!fs::exists(d / "f0.jpg") && !fs::exists(d / "f1.jpg"));
    CHECK(fs::exists(d / "f59.jpg") && fs::exists(d / "f58.jpg"));
    size_t first_kept = 0;   // what is kept is exactly the newest run
    while (!fs::exists(d / ("f" + std::to_string(first_kept) + ".jpg"))) ++first_kept;
    for (size_t i = first_kept; i < 60; ++i) CHECK(fs::exists(d / ("f" + std::to_string(i) + ".jpg")));
    std::printf("limit: kept f%zu..f59, %llu bytes\n", first_kept, (unsigned long long)after);
}

// previews\*.jpg beside previews\film\xx\*.jpg: the flat prune leaves the film tree, the recursive prune takes the film tree only when asked
void test_film_untouched(const fs::path& d) {
    const FileTime base = FileTime::clock::now() - 24h * 10;
    for (int i = 0; i < 20; ++i) make_file(d / ("p" + std::to_string(i) + ".jpg"), 10'000, base + std::chrono::minutes(100 + i));
    for (int i = 0; i < 20; ++i)
        make_file(d / "film" / (i % 2 ? "ab" : "cd") / ("k" + std::to_string(i) + ".jpg"), 10'000, base + std::chrono::minutes(i));
    const auto film_files = [&] {
        size_t n = 0;
        for (const auto& e : fs::recursive_directory_iterator(d / "film")) n += e.is_regular_file();
        return n;
    };
    CHECK_EQ(film_files(), size_t(20));
    CHECK(prune_cache(d, false, 60'000, ".jpg") <= 45'000);   // the flat previews: 200,000 bytes over 60,000
    CHECK_EQ(film_files(), size_t(20));                       // every film file stays (they are the older ones)
    CHECK_EQ(count_files(d), size_t(4));                      // 4 x 10,000 <= 45,000
    CHECK(fs::exists(d / "p19.jpg") && !fs::exists(d / "p0.jpg"));
    // the film prune walks its own folder: previews\*.jpg stay
    const size_t flat = count_files(d);
    CHECK(prune_cache(d / "film", true, 100'000, ".jpg") <= 75'000);
    CHECK_EQ(count_files(d), flat);
    CHECK(film_files() < 20 && film_files() >= 1);
    CHECK(fs::exists(d / "film" / "ab" / "k19.jpg") && !fs::exists(d / "film" / "cd" / "k0.jpg"));
}

// a .tmp file, a catalog file, a folder: never deleted by the flat prune; only the extension asked for
void test_other_files(const fs::path& d) {
    const FileTime old = FileTime::clock::now() - 24h * 400;
    make_file(d / "a.jpg", 5000, old + 1h);
    make_file(d / "b.jpg", 5000, old + 2h);
    make_file(d / "x.tmp", 50'000, old);
    make_file(d / "catalog.otaru", 50'000, old);
    make_file(d / "A.JPG.bak", 50'000, old);
    make_file(d / "sub" / "deep.jpg", 50'000, old);
    CHECK_EQ(prune_cache(d, false, 4000, ".jpg"), uint64_t(0));   // both jpg: 10,000 > 4,000, down to <= 3,000
    CHECK(!fs::exists(d / "a.jpg") && !fs::exists(d / "b.jpg"));
    CHECK(fs::exists(d / "x.tmp") && fs::exists(d / "catalog.otaru") && fs::exists(d / "A.JPG.bak"));
    CHECK(fs::is_directory(d / "sub") && fs::exists(d / "sub" / "deep.jpg"));
    CHECK_EQ(prune_cache(d, false, 1, ".tmp"), uint64_t(0));   // only the extension asked for
    CHECK(!fs::exists(d / "x.tmp") && fs::exists(d / "catalog.otaru"));
}

// 450 pictures written through ThumbCache (one worker, so in order) with a 4 KB limit: pruned at the 200th and the 400th write only;
// then reads (250 files over the limit, nothing written) never prune
void test_every_200(const fs::path& d) {
    const fs::path dir = d / "previews";
    std::vector<PhotoRef> photos;
    for (int i = 0; i < 450; ++i) photos.push_back(PhotoRef{d / ("photo_" + std::to_string(i) + ".ARW"), 1000 + uint64_t(i), 1700000000000});
    constexpr uint64_t limit = 4000;
    std::mutex mu;
    std::condition_variable cv;
    std::vector<size_t> files_at;   // the jpg count seen in on_ready of each photo, in order
    std::vector<std::chrono::steady_clock::time_point> started, ready;
    {
        auto make = [](const PhotoRef& p) {
            Thumb t;
            t.width = t.height = 16;
            t.bgra.assign(16 * 16 * 4, uint8_t(p.size % 251));
            for (size_t i = 0; i < t.bgra.size(); i += 4) t.bgra[i + 1] = uint8_t(i * 7 + p.size);   // not a flat colour: a JPEG of some size
            return t;
        };
        ThumbCache cache(
            dir,
            [&](const std::string&) {
                const size_t n = count_files(dir);
                std::lock_guard lk(mu);
                files_at.push_back(n);
                ready.push_back(std::chrono::steady_clock::now());
                cv.notify_all();
            },
            make, size_t(64) << 20, 1,
            [&](const std::string&) {
                std::lock_guard lk(mu);
                started.push_back(std::chrono::steady_clock::now());
            },
            ThumbCache::kFilmMemoryBytes, limit);
        cache.want(photos);
        std::unique_lock lk(mu);
        CHECK(cv.wait_for(lk, 120s, [&] { return files_at.size() >= 450; }));
    }
    CHECK_EQ(files_at.size(), size_t(450));
    if (files_at.size() != 450) return;
    const uint64_t one = sum_files(dir) / std::max<size_t>(1, count_files(dir));
    std::printf("every_200: one picture is about %llu bytes\n", (unsigned long long)one);
    CHECK(one > 0 && one < limit / 4);   // the test's pictures are small enough for the 3/4 goal to keep some
    CHECK_EQ(files_at[198], size_t(199));   // the 199th write: no prune yet
    CHECK(files_at[199] < 199 && files_at[199] >= 1);   // the 200th write pruned (down to <= 3/4 of 4,000 bytes)
    CHECK(files_at[398] == files_at[199] + 199);        // nothing between
    CHECK(files_at[399] < files_at[398]);               // the 400th pruned again
    CHECK_EQ(files_at[449], files_at[399] + 50);        // and not after
    CHECK(sum_files(dir) > limit / 4 * 3 || count_files(dir) > 0);
    // the time of the writes that prune (the 200th and 400th photo): on_start to on_ready; printed, not a check (a loaded machine)
    for (const size_t i : {size_t(0), size_t(150), size_t(199), size_t(399)}) {
        const auto ms = std::chrono::duration<double, std::milli>(ready[i] - started[i]).count();
        std::printf("every_200: photo %zu made and written in %.1f ms\n", i + 1, ms);
    }

    // reads never prune: the folder holds the kept files plus 250 new ones, far over the 4 KB limit, and every one is read
    for (int i = 450; i < 700; ++i) {
        PhotoRef p{d / ("photo_" + std::to_string(i) + ".ARW"), 1000 + uint64_t(i), 1700000000000};
        Thumb t;
        t.width = t.height = 16;
        t.bgra.assign(16 * 16 * 4, 40);
        write_thumb_jpeg(dir / (photo_key(p) + ".jpg"), t);
        photos.push_back(p);
    }
    const size_t before = count_files(dir);
    CHECK(before >= 250);
    std::vector<std::string> read_back;
    {
        ThumbCache cache(
            dir,
            [&](const std::string& k) {
                std::lock_guard lk(mu);
                read_back.push_back(k);
                cv.notify_all();
            },
            [](const PhotoRef&) -> Thumb { throw std::runtime_error("a read must not make"); }, size_t(64) << 20, 1, {}, ThumbCache::kFilmMemoryBytes,
            limit);
        cache.want(std::vector<PhotoRef>(photos.begin() + 450, photos.end()));
        std::unique_lock lk(mu);
        CHECK(cv.wait_for(lk, 60s, [&] { return read_back.size() >= 250; }));
    }
    CHECK_EQ(count_files(dir), before);
}

// a folder that is not there: 0, no throw; a read marks a file older than a day as used
void test_missing_and_touch(const fs::path& d) {
    CHECK_EQ(prune_cache(d / "nothing_here", false, 10, ".jpg"), uint64_t(0));
    CHECK_EQ(prune_cache(d / "nothing_here", true, 10, ".jpg"), uint64_t(0));
    CHECK_EQ(prune_cache({}, false, 10, ".jpg"), uint64_t(0));

    const fs::path dir = d / "touch";
    const PhotoRef p{d / "t.ARW", 1234, 1700000000000};
    Thumb t;
    t.width = t.height = 16;
    t.bgra.assign(16 * 16 * 4, 90);
    fs::create_directories(dir);
    const fs::path file = dir / (photo_key(p) + ".jpg");
    write_thumb_jpeg(file, t);
    const FileTime old = FileTime::clock::now() - 24h * 3;
    fs::last_write_time(file, old);
    std::mutex mu;
    std::condition_variable cv;
    bool done = false;
    {
        ThumbCache cache(dir, [&](const std::string&) {
            std::lock_guard lk(mu);
            done = true;
            cv.notify_all();
        });
        cache.want({p});
        std::unique_lock lk(mu);
        CHECK(cv.wait_for(lk, 30s, [&] { return done; }));
    }
    CHECK(fs::last_write_time(file) > FileTime::clock::now() - 1h);   // used now
    // a file used within the day keeps its time
    const FileTime recent = FileTime::clock::now() - 2h;
    fs::last_write_time(file, recent);
    done = false;
    {
        ThumbCache cache(dir, [&](const std::string&) {
            std::lock_guard lk(mu);
            done = true;
            cv.notify_all();
        });
        cache.want({p});
        std::unique_lock lk(mu);
        CHECK(cv.wait_for(lk, 30s, [&] { return done; }));
    }
    CHECK(std::chrono::abs(fs::last_write_time(file) - recent) < 1s);   // not touched (the file system rounds the time)
}

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    const QStringList args = QCoreApplication::arguments();
    if (args.size() < 2) {
        std::fprintf(stderr, "usage: test_app_thumb_prune <scratch folder under the build tree>\n");
        return 2;
    }
    const fs::path t = normal_path(fs::path(args[1].toStdWString())), root = build_root();
    CHECK(data_dir_refusal(t, root, {}).empty());
    if (!data_dir_refusal(t, root, {}).empty()) return 1;   // never a folder outside the build tree
    std::error_code ec;
    fs::remove_all(t, ec);
    fs::create_directories(t);

    test_limit(t / "limit");
    test_film_untouched(t / "film_untouched");
    test_other_files(t / "other_files");
    test_every_200(t / "every_200");
    test_missing_and_touch(t / "missing");

    fs::remove_all(t, ec);
    return check_result();
}
