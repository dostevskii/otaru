// app_film_store: the film thumbnails' folder (plan 14b task 2, P14b-R6): write / read, broken files, atomic writes, the
// 3/4 prune oldest-used first, the once-a-day touch, a Unicode folder, two stores on one folder. No window, no GPU.
// argv[1]: a scratch folder under the build tree; the test makes and removes everything under it.
#include <QCoreApplication>
#include <QStringList>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include "app/data_guard.hpp"
#include "app/film_key.hpp"
#include "app/film_store.hpp"
#include "app/library.hpp"
#include "tests/check.hpp"

using namespace otaru::app;
namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace {

Thumb picture(int w, int h, int seed) {
    Thumb t;
    t.width = w;
    t.height = h;
    t.bgra.resize(size_t(w) * h * 4);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            uint8_t* p = &t.bgra[(size_t(y) * w + x) * 4];
            p[0] = uint8_t(x * 3 + seed);
            p[1] = uint8_t(y * 5 + seed * 7);
            p[2] = uint8_t((x ^ y) * 4 + seed * 13);
            p[3] = 255;
        }
    return t;
}

std::vector<fs::path> all_files(const fs::path& dir) {
    std::vector<fs::path> v;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
        if (it->is_regular_file()) v.push_back(it->path());
    return v;
}

void put_bytes(const fs::path& p, size_t n) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << std::string(n, 'x');
}

void test_roundtrip_and_broken(const fs::path& dir) {
    FilmStore st(dir);
    const uint64_t key = 0xAB12CD34EF567890ull;
    CHECK(!st.read(key));   // the folder is not there yet
    CHECK_EQ(st.prune(), uint64_t(0));
    CHECK_EQ(st.bytes(), uint64_t(0));
    const Thumb in = picture(80, 60, 1);
    st.write(key, in);
    const fs::path file = st.path_of(key);
    CHECK(fs::is_regular_file(file));
    CHECK_EQ(file.parent_path().filename().string(), std::string("ab"));   // the first two hex chars
    CHECK_EQ(file.filename().string(), std::string("ab12cd34ef567890.jpg"));
    const auto out = st.read(key);
    CHECK(out.has_value());
    st.write(key + 1, picture(270, 404, 1));   // a portrait from before they were 404 px wide: not there, and write replaces it
    CHECK(!st.read(key + 1));
    st.write(key + 1, picture(404, 606, 1));
    CHECK(st.read(key + 1).has_value());
    fs::remove(st.path_of(key + 1));
    if (out) {
        const Thumb on_disk = read_thumb_jpeg(file);   // JPEG 85: compare to the decoded file, not the input
        CHECK_EQ(out->width, 80);
        CHECK_EQ(out->height, 60);
        CHECK(out->bgra == on_disk.bgra);
        CHECK(out->error.empty());
    }
    // overwrite with another picture of the same key: replaced, readable
    st.write(key, picture(40, 30, 9));
    const auto again = st.read(key);
    CHECK(again && again->width == 40);
    // no temp left
    for (const auto& f : all_files(dir)) CHECK_EQ(f.extension().string(), std::string(".jpg"));
    CHECK(st.bytes() > 0);

    // empty and garbage files: nullopt and deleted
    const uint64_t k2 = 0x1111111111111111ull, k3 = 0x2222222222222222ull;
    put_bytes(st.path_of(k2), 0);
    put_bytes(st.path_of(k3), 500);
    CHECK(!st.read(k2));
    CHECK(!st.read(k3));
    CHECK(!fs::exists(st.path_of(k2)));
    CHECK(!fs::exists(st.path_of(k3)));
}

void test_write_failure(const fs::path& dir) {
    FilmStore st(dir);
    const uint64_t key = 0xCD00000000000001ull;
    fs::create_directories(dir);
    put_bytes(dir / "cd", 5);   // a file where the "cd" folder should be
    bool threw = false;
    try {
        st.write(key, picture(16, 16, 2));
    } catch (const std::runtime_error&) {
        threw = true;
    }
    CHECK(threw);
    CHECK(!fs::exists(st.path_of(key)));
    CHECK_EQ(all_files(dir).size(), size_t(1));   // only the blocker
    CHECK(!FilmStore(fs::path()).read(key));
    threw = false;
    try {
        FilmStore(fs::path()).write(key, picture(8, 8, 1));
    } catch (const std::runtime_error&) {
        threw = true;
    }
    CHECK(threw);
}

void test_prune(const fs::path& dir) {
    constexpr uint64_t kLimit = 1 << 20;
    FilmStore st(dir, kLimit);
    const auto base = FilmStore::Clock::now();
    // 60 files of 30,000 bytes (1.8 MB), the i-th used i minutes after the first
    for (int i = 0; i < 60; ++i) {
        const uint64_t key = 0x3000000000000000ull + uint64_t(i);
        put_bytes(st.path_of(key), 30'000);
        fs::last_write_time(st.path_of(key), base + std::chrono::minutes(i) - std::chrono::hours(10));
    }
    CHECK_EQ(st.bytes(), uint64_t(60 * 30'000));
    const uint64_t after = st.prune();
    CHECK(after <= kLimit / 4 * 3);
    CHECK(after + 30'000 > kLimit / 4 * 3);   // not more than needed
    CHECK_EQ(after, st.bytes());
    int gone = 0;
    for (int i = 0; i < 60; ++i) {
        const bool there = fs::exists(st.path_of(0x3000000000000000ull + uint64_t(i)));
        if (!there) {
            ++gone;
            CHECK(i < gone);   // the oldest-used first: 0, 1, 2 ...
        }
    }
    CHECK(gone > 0 && gone < 60);
    CHECK(fs::exists(st.path_of(0x3000000000000000ull + 59)));   // the newest kept
    CHECK_EQ(st.prune(), after);                                  // under the limit: nothing more

    // reading marks a file used: the oldest, once read, outlives the others
    const auto t0 = FilmStore::Clock::now();
    FilmStore st3(dir / "used", 100'000, [&] { return t0; });
    for (int i = 0; i < 5; ++i) {
        st3.write(0x4000000000000000ull + uint64_t(i), picture(32, 32, i));
        fs::last_write_time(st3.path_of(0x4000000000000000ull + uint64_t(i)), t0 - std::chrono::hours(100 - i));
    }
    const uint64_t one = fs::file_size(st3.path_of(0x4000000000000000ull));
    CHECK(st3.read(0x4000000000000000ull).has_value());   // the oldest, read
    CHECK(fs::last_write_time(st3.path_of(0x4000000000000000ull)) >= t0 - 1s);   // touched
    const auto m1 = fs::last_write_time(st3.path_of(0x4000000000000001ull));
    CHECK(st3.read(0x4000000000000001ull).has_value());   // read too, it was 99 h old
    CHECK(fs::last_write_time(st3.path_of(0x4000000000000001ull)) != m1);
    // a read of a file used 1 h ago leaves it alone
    fs::last_write_time(st3.path_of(0x4000000000000002ull), t0 - 1h);
    const auto m2 = fs::last_write_time(st3.path_of(0x4000000000000002ull));
    CHECK(st3.read(0x4000000000000002ull).has_value());
    CHECK(fs::last_write_time(st3.path_of(0x4000000000000002ull)) == m2);
    FilmStore st4(dir / "used", 3 * one + one / 2, [&] { return t0; });   // room for 3
    st4.prune();
    CHECK(fs::exists(st4.path_of(0x4000000000000000ull)));    // read: young
    CHECK(fs::exists(st4.path_of(0x4000000000000001ull)));
    CHECK(!fs::exists(st4.path_of(0x4000000000000003ull)));   // the unread old ones went
    CHECK(!fs::exists(st4.path_of(0x4000000000000004ull)));
}

void test_prune_every_200(const fs::path& dir) {
    FilmStore st(dir, 40'000);
    const Thumb t = picture(24, 24, 3);
    for (int i = 0; i < 199; ++i) st.write(0x5000000000000000ull + uint64_t(i), t);
    const uint64_t before = st.bytes();
    CHECK(before > 40'000);   // not pruned yet
    st.write(0x5000000000000000ull + 199, t);   // the 200th
    CHECK(st.bytes() <= 30'000);
}

void test_unicode_and_two_stores(const fs::path& dir) {
    const fs::path d = dir / L"필름 썸네일 テスト";
    FilmStore a(d), b(d);
    const Thumb t = picture(48, 32, 4);
    a.write(0x6000000000000001ull, t);
    CHECK(b.read(0x6000000000000001ull).has_value());
    std::atomic<int> bad{0};
    auto work = [&](FilmStore& s, int id) {
        for (int i = 0; i < 30; ++i) {
            try {
                s.write(0x6100000000000000ull + uint64_t(i % 5), picture(48, 32, id + i));
                const auto r = s.read(0x6100000000000000ull + uint64_t(i % 5));
                if (r && (r->width != 48 || r->height != 32)) ++bad;
            } catch (const std::exception& e) {
                std::fprintf(stderr, "two stores: %s\n", e.what());
                ++bad;
            }
        }
    };
    std::thread t1(work, std::ref(a), 1), t2(work, std::ref(b), 100);
    t1.join();
    t2.join();
    CHECK_EQ(bad.load(), 0);
    for (int i = 0; i < 5; ++i) {
        const auto r = a.read(0x6100000000000000ull + uint64_t(i));
        CHECK(r && r->width == 48);
    }
    for (const auto& f : all_files(d)) CHECK_EQ(f.extension().string(), std::string(".jpg"));
    CHECK_EQ(all_files(d).size(), size_t(6));
}

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    const QStringList args = QCoreApplication::arguments();
    if (args.size() < 2) {
        std::fprintf(stderr, "usage: test_app_film_store <scratch folder under the build tree>\n");
        return 2;
    }
    const fs::path t = normal_path(fs::path(args[1].toStdWString())), root = build_root();
    CHECK(data_dir_refusal(t, root, {}).empty());
    if (!data_dir_refusal(t, root, {}).empty()) return 1;
    std::error_code ec;
    fs::remove_all(t, ec);
    fs::create_directories(t);

    test_roundtrip_and_broken(t / "rt");
    test_write_failure(t / "fail");
    test_prune(t / "prune");
    test_prune_every_200(t / "every");
    test_unicode_and_two_stores(t / "uni");

    fs::remove_all(t, ec);
    return check_result();
}
