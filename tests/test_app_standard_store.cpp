// app_standard_store: the saved Standard Preview's disk folder and tag (plan 22 task 3, R95-3/R95-4): the roundtrip, what the tag
// depends on, the size gate, one file per photo, broken files, an empty store, the 3/4 prune, the one writer thread. Synthetic
// pictures, no window, no GPU, no photo files.
// argv[1]: a scratch folder under the build tree; the test makes and removes everything under it.
#include <QCoreApplication>
#include <QDir>
#include <QProcess>
#include <QStringList>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include "app/controls.hpp"
#include "app/data_guard.hpp"
#include "app/edits.hpp"
#include "app/film_key.hpp"
#include "app/film_store.hpp"
#include "app/library.hpp"
#include "app/preview_codec.hpp"
#include "app/standard_store.hpp"
#include "tests/check.hpp"

using namespace otaru;
using namespace otaru::app;
namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace {

StandardPicture picture(int w, int h, int seed) {   // a gradient with a little noise
    StandardPicture p;
    p.width = w;
    p.height = h;
    p.img_w = w + 40;
    p.img_h = h + 30;
    p.bgra.resize(size_t(w) * h * 4);
    uint32_t r = 12345u + uint32_t(seed);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            uint8_t* q = &p.bgra[(size_t(y) * w + x) * 4];
            r = r * 1664525u + 1013904223u;
            const int noise = int((r >> 24) % 7) - 3;
            q[0] = uint8_t(std::clamp(x * 255 / w + noise + seed, 0, 255));
            q[1] = uint8_t(std::clamp(y * 255 / h + noise, 0, 255));
            q[2] = uint8_t(std::clamp((x + y) * 255 / (w + h) + noise, 0, 255));
            q[3] = 255;
        }
    return p;
}

std::vector<fs::path> all_files(const fs::path& dir) {
    std::vector<fs::path> v;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
        if (it->is_regular_file()) v.push_back(it->path());
    return v;
}

// write_async returns at once: wait (up to 10 s) for the file of this tag to be there
bool wait_written(const StandardStore& st, uint64_t id, uint64_t tag) {
    const std::string want = "_" + film_key_hex(tag) + "_";
    for (int i = 0; i < 1000; ++i) {
        const fs::path f = st.find(id);
        if (!f.empty() && f.filename().string().find(want) != std::string::npos) return true;
        std::this_thread::sleep_for(10ms);
    }
    return false;
}

void test_roundtrip(const fs::path& dir) {
    const uint64_t id = 0xAB12CD34EF567890ull, tag = 0x1122334455667788ull;
    const StandardPicture in = picture(1000, 700, 1);
    {
        StandardStore st(dir);
        CHECK(!st.read(id, tag, 1000, 700));   // the folder is not there yet
        CHECK_EQ(st.bytes(), uint64_t(0));
        CHECK(st.find(id).empty());
        st.write_async(id, tag, in);
        CHECK(wait_written(st, id, tag));
        const fs::path f = st.find(id);
        CHECK_EQ(f.parent_path().filename().string(), std::string("ab"));
        CHECK_EQ(f.filename().string(), std::string("ab12cd34ef567890_1122334455667788_1040x730_1000x700.otp"));
        CHECK(st.bytes() > 0);
        const auto out = st.read(id, tag, 1000, 700);
        CHECK(out.has_value());
        if (out) {
            CHECK_EQ(out->width, 1000);
            CHECK_EQ(out->height, 700);
            CHECK_EQ(out->img_w, 1040);
            CHECK_EQ(out->img_h, 730);
            CHECK_EQ(out->bgra.size(), in.bgra.size());
            if (out->bgra.size() == in.bgra.size()) {
                int worst = 0;
                double sum = 0;
                size_t n = 0;
                for (size_t i = 0; i < in.bgra.size(); ++i) {
                    if (i % 4 == 3) continue;   // alpha
                    const int d = std::abs(int(out->bgra[i]) - int(in.bgra[i]));
                    worst = std::max(worst, d);
                    sum += d;
                    ++n;
                }
                std::fprintf(stderr, "roundtrip: max error %d, mean %.3f, file %llu bytes\n", worst, sum / double(n),
                             static_cast<unsigned long long>(fs::file_size(f)));
                CHECK_EQ(worst, 0);   // plan 22c (R1): lossless
            }
        }
    }
    for (const auto& f : all_files(dir)) CHECK_EQ(f.extension().string(), std::string(".otp"));   // no temp left
}

void test_key_changes() {
    const RenderSettings base = app_default_settings();
    const uint64_t k0 = standard_tag(7, base, OutputGamut::Oklch, "v-1");
    CHECK_EQ(standard_tag(7, base, OutputGamut::Oklch, "v-1"), k0);
    RenderSettings s = base;
    s.exposure_ev += 0.5;
    CHECK(standard_tag(7, s, OutputGamut::Oklch, "v-1") != k0);
    s = base;
    s.ae_ev = 2.5;   // unlike film_key, ae_ev is in
    CHECK(standard_tag(7, s, OutputGamut::Oklch, "v-1") != k0);
    s = base;
    s.output_space = "Display P3";
    CHECK(standard_tag(7, s, OutputGamut::Oklch, "v-1") != k0);
    s = base;
    s.auto_exposure = !s.auto_exposure;
    CHECK(standard_tag(7, s, OutputGamut::Oklch, "v-1") != k0);
    CHECK(standard_tag(7, base, OutputGamut::Cam16Classic, "v-1") != k0);
    CHECK(standard_tag(7, base, OutputGamut::Oklch, "v-2") != k0);
    CHECK(standard_tag(8, base, OutputGamut::Oklch, "v-1") != k0);
}

void test_size_gate(const fs::path& dir) {
    const uint64_t id = 0x1000000000000001ull, tag = 5;
    StandardStore st(dir);
    st.write_async(id, tag, picture(200, 120, 2));
    CHECK(wait_written(st, id, tag));
    CHECK(st.read(id, tag, 200, 120));
    CHECK(st.read(id, tag, 202, 118));
    CHECK(st.read(id, tag, 198, 122));
    CHECK(!st.read(id, tag, 203, 120));
    CHECK(!st.read(id, tag, 200, 117));
    CHECK(!st.read(id, tag + 1, 200, 120));   // another tag
    CHECK(!st.read(id + 1, tag, 200, 120));   // another photo
    CHECK(st.find(id).filename().string().size() > 0);
}

void test_one_file_per_id(const fs::path& dir) {
    const uint64_t id = 0x2000000000000001ull;
    StandardStore st(dir);
    st.write_async(id, 1, picture(64, 48, 1));
    CHECK(wait_written(st, id, 1));
    st.write_async(id, 2, picture(64, 48, 2));
    CHECK(wait_written(st, id, 2));
    for (int i = 0; i < 200 && all_files(dir).size() != 1; ++i) std::this_thread::sleep_for(10ms);   // the old one goes right after the rename
    CHECK_EQ(all_files(dir).size(), size_t(1));
    CHECK(!st.read(id, 1, 64, 48));
    CHECK(st.read(id, 2, 64, 48));
    // two copies of a photo have two ids: two files
    const uint64_t copy = 0x2000000000000002ull;
    st.write_async(copy, 2, picture(64, 48, 3));
    CHECK(wait_written(st, copy, 2));
    CHECK_EQ(all_files(dir).size(), size_t(2));
    CHECK(st.read(id, 2, 64, 48));
    // the same name twice: the rename goes over the file made before
    const uint64_t same = 0x2000000000000003ull;
    st.write_async(same, 4, picture(64, 48, 5));
    CHECK(wait_written(st, same, 4));
    const fs::path first = st.find(same);
    fs::last_write_time(first, fs::file_time_type::clock::now() - 100h);
    const auto before = fs::last_write_time(first);
    st.write_async(same, 4, picture(64, 48, 6));
    for (int i = 0; i < 1000 && fs::last_write_time(first) == before; ++i) std::this_thread::sleep_for(10ms);
    CHECK(fs::last_write_time(first) != before);   // the second write landed
    CHECK_EQ(st.find(same), first);
    CHECK(st.read(same, 4, 64, 48));
    CHECK_EQ(all_files(dir).size(), size_t(3));
}

void test_broken_deleted(const fs::path& dir) {
    const uint64_t id = 0x3000000000000001ull, tag = 9;
    StandardStore st(dir);
    st.write_async(id, tag, picture(300, 200, 4));
    CHECK(wait_written(st, id, tag));
    const fs::path f = st.find(id);
    const uint64_t size = fs::file_size(f);
    fs::resize_file(f, size / 3);   // cut
    CHECK(!st.read(id, tag, 300, 200));
    CHECK(!fs::exists(f));
    CHECK(st.find(id).empty());
    // final review fix: a file larger than w x h x 4 + 64 KiB under a valid name is broken (refused before it is read), and deleted
    st.write_async(id, tag, picture(300, 200, 4));
    CHECK(wait_written(st, id, tag));
    const fs::path g = st.find(id);
    fs::resize_file(g, 300u * 200u * 4u + (64u << 10) + 1);
    CHECK(!st.read(id, tag, 300, 200));
    CHECK(!fs::exists(g));
}

void test_empty_dir() {
    StandardStore st{fs::path()};
    bool threw = false;
    try {
        st.write_async(1, 2, picture(32, 32, 1));
        CHECK(!st.read(1, 2, 32, 32));
        CHECK(st.find(1).empty());
        CHECK_EQ(st.bytes(), uint64_t(0));
    } catch (...) {
        threw = true;
    }
    CHECK(!threw);
}

void test_prune(const fs::path& dir) {
    constexpr uint64_t kLimit = 150'000;
    const auto base = fs::file_time_type::clock::now();
    uint64_t one = 0;
    {
        StandardStore st(dir, kLimit);
        for (int i = 0; i < StandardStore::kPruneEvery; ++i) {
            const uint64_t id = 0x4000000000000000ull + uint64_t(i);
            st.write_async(id, 3, picture(200, 150, i));
            CHECK(wait_written(st, id, 3));
            if (i == 0) one = fs::file_size(st.find(id));
            if (i + 1 < StandardStore::kPruneEvery)   // used i minutes after the first, all in the past; the last stays "now"
                fs::last_write_time(st.find(id), base + std::chrono::minutes(i) - std::chrono::hours(10));
        }
    }   // the destructor lets the 50th write and its prune finish
    CHECK(one * StandardStore::kPruneEvery > kLimit);   // the picture is big enough for the test to mean something
    StandardStore st(dir, kLimit);
    CHECK(st.bytes() <= kLimit / 4 * 3);
    CHECK(st.bytes() > 0);
    CHECK(st.find(0x4000000000000000ull).empty());   // the oldest went first
    CHECK(!st.find(0x4000000000000000ull + 49).empty());       // the newest stays
    int gone = 0;
    for (int i = 0; i < StandardStore::kPruneEvery; ++i)
        if (st.find(0x4000000000000000ull + uint64_t(i)).empty()) {
            ++gone;
            CHECK(i < gone);   // 0, 1, 2 ...
        }
    CHECK(gone > 0 && gone < StandardStore::kPruneEvery);
}

void test_prune_on_start(const fs::path& dir) {   // plan 22 final review: a store opened on a folder over its limit cuts it without any write
    constexpr uint64_t kLimit = 150'000;
    const auto base = fs::file_time_type::clock::now();
    {
        StandardStore st(dir, uint64_t(1) << 30);   // a large limit: no prune in this session
        for (int i = 0; i < 30; ++i) {
            const uint64_t id = 0x6000000000000000ull + uint64_t(i);
            st.write_async(id, 3, picture(200, 150, i));
            CHECK(wait_written(st, id, 3));
            fs::last_write_time(st.find(id), base + std::chrono::minutes(i) - std::chrono::hours(10));
        }
    }
    std::ofstream(dir / "60" / "60000000000000aa.9.tmp") << "stale";
    StandardStore st(dir, kLimit);   // no write_async from here
    for (int i = 0; i < 1000 && st.bytes() > kLimit / 4 * 3; ++i) std::this_thread::sleep_for(10ms);
    CHECK(st.bytes() <= kLimit / 4 * 3);
    CHECK(st.bytes() > 0);
    CHECK(st.find(0x6000000000000000ull).empty());               // the oldest went
    CHECK(!st.find(0x6000000000000000ull + 29).empty());         // the newest stays
    bool tmp_left = true;
    for (int i = 0; i < 1000 && tmp_left; ++i) {
        tmp_left = false;
        for (const auto& f : all_files(dir)) tmp_left = tmp_left || f.extension() == ".tmp";
        if (tmp_left) std::this_thread::sleep_for(10ms);
    }
    CHECK(!tmp_left);
}

// A junction in a cache folder (a catalog somebody sent): the start's cleaning, the prune and bytes() stay out of it
void test_junction_not_entered(const fs::path& dir) {
    const fs::path cache = dir / "cache", other = dir / "other", link = cache / "60";
    fs::create_directories(cache / "61");
    fs::create_directories(other);
    for (const char* n : {"mine.png", "mine.tmp", "mine.jxl", "mine.otp"}) std::ofstream(other / n) << std::string(5000, 'x');
    std::ofstream(cache / "61" / "old.png") << "x";
#ifdef _WIN32
    const auto native = [](const fs::path& p) { return QDir::toNativeSeparators(QString::fromStdWString(p.wstring())); };
    CHECK(QProcess::execute(QStringLiteral("cmd.exe"), {QStringLiteral("/c"), QStringLiteral("mklink"), QStringLiteral("/J"), native(link), native(other)}) == 0);
#else
    fs::create_directory_symlink(other, link);
#endif
    CHECK(is_link(link) && !is_link(cache / "61"));
    {
        StandardStore st(cache, 1000);   // the folder behind the link alone is over this limit
        CHECK(st.bytes() == 0);
        for (int i = 0; i < 1000 && fs::exists(cache / "61" / "old.png"); ++i) std::this_thread::sleep_for(10ms);
    }
    CHECK(!fs::exists(cache / "61" / "old.png"));
    for (const char* n : {"mine.png", "mine.tmp", "mine.jxl", "mine.otp"}) CHECK(fs::exists(other / n));
    std::error_code ec;
    fs::remove(link, ec);   // the junction itself
    CHECK(!fs::exists(link) && fs::exists(other));
}

void test_async_latest(const fs::path& dir) {
    const uint64_t id = 0x5000000000000001ull;
    {
        StandardStore st(dir);
        for (uint64_t tag = 1; tag <= 20; ++tag) st.write_async(id, tag, picture(400, 300, int(tag)));
    }   // the destructor finishes what is pending and joins
    StandardStore st(dir);
    CHECK(st.read(id, 20, 400, 300));   // the last one is the one that stays
    for (uint64_t tag = 1; tag < 20; ++tag) CHECK(!st.read(id, tag, 400, 300));
    CHECK_EQ(all_files(dir).size(), size_t(1));
}

// plan 22c (R1, Review Focus 1): every pixel comes back as it went: random noise over the whole byte range at a Fit size, a smooth gradient,
// 1 x 1 and an odd width
void test_roundtrip_exact(const fs::path& dir) {
    const auto make = [](int w, int h, bool noise) {
        StandardPicture p;
        p.width = w;
        p.height = h;
        p.img_w = w * 2;
        p.img_h = h * 2;
        p.bgra.resize(size_t(w) * h * 4);
        uint32_t r = 987654321u;
        for (size_t i = 0; i < p.bgra.size(); ++i) {
            const size_t px = i / 4;
            const int x = int(px % size_t(w)), y = int(px / size_t(w));
            r = r * 1664525u + 1013904223u;
            p.bgra[i] = i % 4 == 3 ? 255 : noise ? uint8_t(r >> 24) : uint8_t((x * 7 + y * 3 + int(i % 4) * 50) & 255);
        }
        return p;
    };
    struct Case {
        int w, h;
        bool noise;
    };
    StandardStore st(dir);
    uint64_t id = 0x7000000000000001ull;
    for (const Case c : {Case{2300, 1532, true}, Case{2300, 1532, false}, Case{1, 1, true}, Case{1, 1, false}, Case{333, 201, true}, Case{777, 3, false}}) {
        const StandardPicture in = make(c.w, c.h, c.noise);
        const auto t0 = std::chrono::steady_clock::now();
        st.write_async(id, 1, in);
        CHECK(wait_written(st, id, 1));
        const double write_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        const auto t1 = std::chrono::steady_clock::now();
        const auto out = st.read(id, 1, c.w, c.h);
        const double read_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t1).count();
        CHECK(out.has_value());
        if (out) {
            CHECK_EQ(out->width, c.w);
            CHECK_EQ(out->height, c.h);
            CHECK_EQ(out->img_w, c.w * 2);
            CHECK_EQ(out->img_h, c.h * 2);
            CHECK(out->bgra == in.bgra);   // alpha too: 255 in, 255 out
        }
        std::fprintf(stderr, "roundtrip_exact: %dx%d %s file %llu bytes, write %.0f ms (with the wait), read %.0f ms\n", c.w, c.h, c.noise ? "noise" : "gradient",
                     static_cast<unsigned long long>(st.find(id).empty() ? 0 : fs::file_size(st.find(id))), write_ms, read_ms);
        ++id;
    }
}

// R1: a file cut by a few bytes or to a third is refused and deleted
void test_truncated_dropped(const fs::path& dir) {
    StandardStore st(dir);
    for (const int cut : {8, 3}) {   // 8: the last 8 bytes off; 3: a third left
        const uint64_t id = 0x7100000000000000ull + uint64_t(cut), tag = 9;
        st.write_async(id, tag, picture(300, 200, cut));
        CHECK(wait_written(st, id, tag));
        const fs::path f = st.find(id);
        const uint64_t size = fs::file_size(f);
        fs::resize_file(f, cut == 8 ? size - 8 : size / 3);
        CHECK(!st.read(id, tag, 300, 200));
        CHECK(!fs::exists(f));
        CHECK(st.find(id).empty());
    }
}

// plan 37: a file with changed bytes is refused or gives some picture of the right size; it never reads or writes outside
void test_changed_bytes() {
    const StandardPicture in = picture(301, 130, 3);
    const std::vector<uint8_t> good = encode_preview(in.bgra, 301, 130);
    CHECK(decode_preview(good, 301, 130) == in.bgra);
    uint32_t r = 24680u;
    const auto next = [&] { return (r = r * 1664525u + 1013904223u) >> 8; };
    int refused = 0;
    for (int i = 0; i < 3000; ++i) {
        std::vector<uint8_t> bad = good;
        const size_t range = i % 3 == 0 ? 60 : bad.size();   // the header and the lengths, or anywhere
        if (i % 7 == 0) std::fill(bad.begin() + std::ptrdiff_t(next() % bad.size()), bad.end(), uint8_t(i % 2 ? 0 : 255));   // endless zeros or ones
        else for (int n = 1 + i % 4; n > 0; --n) bad[next() % range] ^= uint8_t(1 + next() % 255);
        if (i % 11 == 0) bad.resize(next() % bad.size());
        try {
            CHECK_EQ(decode_preview(std::move(bad), 301, 130).size(), in.bgra.size());
        } catch (const std::runtime_error&) {
            ++refused;
        }
    }
    std::fprintf(stderr, "changed_bytes: %d of 3000 refused\n", refused);
    CHECK(refused > 1000);
}

// R1: the decoded size must be the size in the file's name; a file whose name says another size is refused and deleted
void test_size_mismatch_dropped(const fs::path& dir) {
    const uint64_t id = 0x7200000000000001ull, tag = 4;
    StandardStore st(dir);
    st.write_async(id, tag, picture(300, 200, 1));
    CHECK(wait_written(st, id, tag));
    const fs::path f = st.find(id);
    const std::string name = f.filename().string();
    const fs::path lying = f.parent_path() / (name.substr(0, name.size() - std::string("300x200.otp").size()) + "301x200.otp");
    fs::rename(f, lying);
    CHECK(!st.read(id, tag, 301, 200));
    CHECK(!fs::exists(lying));
    CHECK(st.find(id).empty());
}

// R2: the writer's start takes away the older versions' PNG and JPEG XL files and stale temp files; the .otp files stay
void test_png_swept_at_start(const fs::path& dir) {
    const uint64_t id = 0x7300000000000001ull;
    {
        StandardStore st(dir);
        st.write_async(id, 2, picture(64, 48, 1));
        CHECK(wait_written(st, id, 2));
    }
    const fs::path png = dir / "73" / "7300000000000002_0000000000000002_104x78_64x48.png";
    std::ofstream(png, std::ios::binary) << "not really a png";
    std::ofstream(dir / "73" / "7300000000000004_0000000000000002_104x78_64x48.jxl", std::ios::binary) << "an older version's";
    std::ofstream(dir / "73" / "7300000000000003.4.tmp") << "stale";
    CHECK(fs::exists(png));
    StandardStore st(dir);
    bool left = true;
    for (int i = 0; i < 1000 && left; ++i) {
        left = false;
        for (const auto& f : all_files(dir)) left = left || f.extension() != ".otp";
        if (left) std::this_thread::sleep_for(10ms);
    }
    CHECK(!left);
    CHECK(!fs::exists(png));
    CHECK(st.read(id, 2, 64, 48));   // the .otp stays
    CHECK(st.find(0x7300000000000002ull).empty());
}

// R3: a smaller limit cuts the folder to 3/4 of it soon, without a write; a larger one deletes nothing
void test_set_limit_prunes(const fs::path& dir) {
    const auto base = fs::file_time_type::clock::now();
    StandardStore st(dir, uint64_t(10) << 30);
    for (int i = 0; i < 20; ++i) {
        const uint64_t id = 0x7400000000000000ull + uint64_t(i);
        st.write_async(id, 3, picture(200, 150, i));
        CHECK(wait_written(st, id, 3));
        fs::last_write_time(st.find(id), base + std::chrono::minutes(i) - std::chrono::hours(10));
    }
    const uint64_t all = st.bytes();
    st.set_limit(all * 10);   // larger: nothing goes
    std::this_thread::sleep_for(200ms);
    CHECK_EQ(st.bytes(), all);
    const uint64_t limit = all / 2;
    st.set_limit(limit);
    for (int i = 0; i < 1000 && st.bytes() > limit / 4 * 3; ++i) std::this_thread::sleep_for(10ms);
    CHECK(st.bytes() <= limit / 4 * 3);
    CHECK(st.bytes() > 0);
    CHECK(st.find(0x7400000000000000ull).empty());         // the oldest went
    CHECK(!st.find(0x7400000000000000ull + 19).empty());   // the newest stays
    const uint64_t after = st.bytes();
    st.set_limit(uint64_t(20) << 30);   // larger again: nothing more goes
    std::this_thread::sleep_for(200ms);
    CHECK_EQ(st.bytes(), after);
}

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    const QStringList args = QCoreApplication::arguments();
    if (args.size() < 2) {
        std::fprintf(stderr, "usage: test_app_standard_store <scratch folder under the build tree>\n");
        return 2;
    }
    const fs::path t = normal_path(fs::path(args[1].toStdWString())), root = build_root();
    CHECK(data_dir_refusal(t, root, {}).empty());
    if (!data_dir_refusal(t, root, {}).empty()) return 1;
    std::error_code ec;
    fs::remove_all(t, ec);
    fs::create_directories(t);

    test_roundtrip(t / "rt");
    test_key_changes();
    test_size_gate(t / "gate");
    test_one_file_per_id(t / "one");
    test_broken_deleted(t / "broken");
    test_empty_dir();
    test_prune(t / "prune");
    test_prune_on_start(t / "start");
    test_junction_not_entered(t / "junction");
    test_async_latest(t / "latest");
    test_roundtrip_exact(t / "exact");
    test_truncated_dropped(t / "truncated");
    test_changed_bytes();
    test_size_mismatch_dropped(t / "mismatch");
    test_png_swept_at_start(t / "pngsweep");
    test_set_limit_prunes(t / "setlimit");

    fs::remove_all(t, ec);
    return check_result();
}
