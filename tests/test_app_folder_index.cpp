// app_folder_index: the folder index (plan 14c task 5, P14c-R10): headers read once, kept per folder in library\index, stale
// entries read again, a file that cannot be read, the write schedule, a stop after the current photo, the reader threads, a broken
// shard, the capture time's text. The real raw::read_header on copies of the CC0 RAWs (read-only originals; the copies and
// every file here are under the scratch folder, removed first and last); a fake reader for the thread and write tests.
// argv: <scratch folder under the build tree> <CC0 samples dir>
#include <QCoreApplication>
#include <QThread>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>

#include "app/folder_index.hpp"
#include "tests/check.hpp"

using namespace otaru::app;
namespace fs = std::filesystem;
namespace raw = otaru::raw;
using Clock = std::chrono::steady_clock;

namespace {

template <class P>
bool wait_for(P pred, double seconds = 120) {
    const auto end = Clock::now() + std::chrono::duration<double>(seconds);
    while (!pred()) {
        if (Clock::now() > end) return false;
        QThread::msleep(2);
    }
    return true;
}

std::string slurp(const fs::path& f) {
    std::ifstream in(f, std::ios::binary);
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

void spit(const fs::path& f, const std::string& text) { std::ofstream(f, std::ios::binary) << text; }

// The one shard file of an index folder (the tests use one photo folder per index folder)
fs::path only_shard(const fs::path& dir) {
    std::vector<fs::path> v;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(dir, ec))
        if (e.path().extension() == L".json") v.push_back(e.path());
    return v.size() == 1 ? v[0] : fs::path();
}

size_t count_of(const std::string& text, const std::string& needle) {
    size_t n = 0;
    for (size_t at = text.find(needle); at != std::string::npos; at = text.find(needle, at + 1)) ++n;
    return n;
}

// A header with a capture time derived from the photo's number, no file needed
raw::RawHeader fake_header(const fs::path& file) {
    raw::RawHeader h;
    h.info.make = "Fake";
    h.info.model = "F1";
    h.info.width = 6000;
    h.info.height = 4000;
    const int n = std::stoi(file.stem().string().substr(1));
    char text[32];
    std::snprintf(text, sizeof text, "2025:03:02 %02d:%02d:%02d", (n / 3600) % 24, (n / 60) % 60, n % 60);
    raw::ExifTag t;
    t.ifd0 = false;
    t.id = 0x9003;
    t.type = 2;
    t.count = 20;
    t.raw.assign(text, text + 20);   // with the NUL
    h.exif.push_back(std::move(t));
    return h;
}

std::vector<PhotoRef> fake_photos(const fs::path& folder, int from, int to) {
    std::vector<PhotoRef> v;
    for (int i = from; i < to; ++i) v.push_back(PhotoRef{folder / (L"p" + std::to_wstring(i) + L".arw"), 1000u + unsigned(i), 5000 + i});
    return v;
}

void test_time_text() {
    IndexEntry e;
    e.taken = "2025-03-02 14:31:07";
    e.subsec = "382";
    const int64_t base = e.taken_ms();
    CHECK(base == int64_t(20149) * 86'400'000 + (14 * 3600 + 31 * 60 + 7) * 1000 + 382);   // 2025-03-02 is day 20149
    e.subsec = "3";
    CHECK(e.taken_ms() == base - 82);   // "3" is .300
    e.subsec = "38299";
    CHECK(e.taken_ms() == base);   // the first three digits
    e.subsec = "";
    CHECK(e.taken_ms() == base - 382);
    for (const char* bad : {"", "0000-00-00 00:00:00", "2025-13-02 14:31:07", "2025-03-02 25:31:07", "2025-03-02T14:31:07", "2025-03-02 14:31", "20x5-03-02 14:31:07"}) {
        e.taken = bad;
        CHECK(e.taken_ms() == -1);
    }
}

std::vector<fs::path> copy_samples(const fs::path& from, const fs::path& to) {
    fs::create_directories(to);
    std::vector<fs::path> out;
    for (const auto& e : fs::directory_iterator(from))
        if (e.is_regular_file() && e.path().extension() != L".json") {
            fs::copy_file(e.path(), to / e.path().filename());
            out.push_back(to / e.path().filename());
        }
    std::sort(out.begin(), out.end());
    return out;
}

std::vector<PhotoRef> refs_of(const std::vector<fs::path>& files) {
    std::vector<PhotoRef> v;
    for (const fs::path& f : files) v.push_back(photo_ref(f));
    return v;
}

void test_read_write_stale_unreadable(const fs::path& scratch, const fs::path& samples) {
    const fs::path photos = scratch / L"cc0";
    const auto files = copy_samples(samples, photos);
    CHECK(files.size() >= 3);
    const auto refs = refs_of(files);
    const fs::path idx_dir = scratch / L"idx_cc0";
    {
        FolderIndex idx(idx_dir);
        std::atomic<int> done{0}, progress{0};
        idx.on_done = [&] { ++done; };
        idx.on_progress = [&] { ++progress; };
        for (const PhotoRef& r : refs) CHECK(!idx.get(r));
        idx.want(refs, true);
        CHECK(wait_for([&] { return done.load() >= 1; }));
        CHECK(wait_for([&] { return !idx.busy(); }));
        CHECK(done == 1);
        CHECK(idx.progress() == std::make_pair(refs.size(), refs.size()));
        size_t exposure = 0;
        for (const PhotoRef& r : refs) {
            const auto e = idx.get(r);
            CHECK(e.has_value());
            if (!e) continue;
            CHECK(e->taken_ms() > 0 && !e->taken.empty() && e->width > 0 && e->height > 0 && !e->make.empty() && !e->model.empty());
            CHECK(e->photo == r);
            exposure += e->exposure_s > 0 && e->f_number > 0 && e->iso > 0;
        }
        std::printf("read_write: %zu photos, %zu with exposure data, %d progress calls\n", refs.size(), exposure, progress.load());
        CHECK(exposure >= 1);
    }
    CHECK(!only_shard(idx_dir).empty());
    {   // a second index on it: every answer from the shard, no read
        std::atomic<int> reads{0}, done{0};
        FolderIndex idx(idx_dir, [&](const fs::path& f) { ++reads; return raw::read_header(f); });
        idx.on_done = [&] { ++done; };
        for (const PhotoRef& r : refs) CHECK(idx.get(r).has_value());
        idx.want(refs, true);
        CHECK(wait_for([&] { return done.load() >= 1; }));
        CHECK(reads == 0 && done == 1 && !idx.busy());
    }
    {   // stale: the file's mtime changes
        const fs::path f = files[1];
        fs::last_write_time(f, fs::last_write_time(f) + std::chrono::hours(5));
        const PhotoRef now = photo_ref(f);
        CHECK(now.mtime_ms != refs[1].mtime_ms);
        std::atomic<int> reads{0}, done{0};
        FolderIndex idx(idx_dir, [&](const fs::path& p) { ++reads; return raw::read_header(p); });
        idx.on_done = [&] { ++done; };
        CHECK(!idx.get(now));
        CHECK(idx.get(refs[0]).has_value());
        auto changed = refs;
        changed[1] = now;
        idx.want(changed, true);
        CHECK(wait_for([&] { return done.load() >= 1; }));
        CHECK(reads == 1);
        const auto e = idx.get(now);
        CHECK(e.has_value() && e->photo.mtime_ms == now.mtime_ms);
        CHECK(!idx.get(refs[1]));
    }
    {   // unreadable: a garbage .arw among two good ones
        const fs::path dir2 = scratch / L"mixed";
        fs::create_directories(dir2);
        fs::copy_file(files[0], dir2 / files[0].filename());
        fs::copy_file(files[2], dir2 / files[2].filename());
        spit(dir2 / L"garbage.arw", "this is not a RAW file at all");
        auto list = refs_of({dir2 / files[0].filename(), dir2 / L"garbage.arw", dir2 / files[2].filename()});
        const fs::path idx2 = scratch / L"idx_mixed";
        {
            FolderIndex idx(idx2);
            std::atomic<int> done{0};
            idx.on_done = [&] { ++done; };
            idx.want(list, true);
            CHECK(wait_for([&] { return done.load() >= 1; }));
            CHECK(idx.progress() == std::make_pair(size_t(3), size_t(3)));
            CHECK(idx.get(list[0]) && !idx.get(list[1]) && idx.get(list[2]));
        }
        const std::string text = slurp(only_shard(idx2));
        CHECK(text.find("garbage") == std::string::npos && count_of(text, "\"s\":") == 2);
    }
}

void test_partial_write(const fs::path& scratch) {
    const fs::path idx_dir = scratch / L"idx_partial", folder = scratch / L"fake_partial";
    std::atomic<int> calls{0}, stop_at{0}, stopped{0};
    std::atomic<bool> release{false};
    const auto photos = fake_photos(folder, 0, 1200);
    FolderIndex idx(idx_dir, [&](const fs::path& f) {
        const int n = ++calls;
        if (n == 600 || n == 1100) {   // wait here until the test has looked at the file
            stopped = n;
            while (!release) QThread::msleep(1);
            release = false;
        }
        return fake_header(f);
    });
    std::atomic<int> done{0};
    idx.on_done = [&] { ++done; };
    idx.want(photos, false);   // background: one reader, so "after the n-th entry" is exact
    CHECK(wait_for([&] { return stopped == 600; }));
    CHECK(count_of(slurp(only_shard(idx_dir)), "\"s\":") == 500);   // written at 500, 99 more read since
    release = true;
    CHECK(wait_for([&] { return stopped == 1100; }));
    CHECK(count_of(slurp(only_shard(idx_dir)), "\"s\":") == 1000);   // "killed" here the file holds 1,000
    release = true;
    CHECK(wait_for([&] { return done.load() >= 1; }));
    CHECK(count_of(slurp(only_shard(idx_dir)), "\"s\":") == 1200);   // and at the end
    CHECK(done == 1);
}

// The camera's name comes from the file as it is: one that is not UTF-8 (Latin-1, CP949, damaged) ended the program in the shard's writer
void test_name_not_utf8(const fs::path& scratch) {
    const fs::path idx_dir = scratch / L"idx_utf8";
    const auto photos = fake_photos(scratch / L"fake_utf8", 0, 2);
    const auto reader = [](const fs::path& f) {
        raw::RawHeader h = fake_header(f);
        h.info.make = "Caf\xE9";
        h.info.model = "\xBB\xEF\xC0\xFC";
        return h;
    };
    {
        FolderIndex idx(idx_dir, reader);
        std::atomic<int> done{0};
        idx.on_done = [&] { ++done; };
        idx.want(photos, true);
        CHECK(wait_for([&] { return done.load() >= 1; }));
    }
    FolderIndex again(idx_dir, reader);
    const auto e = again.get(photos[0]);
    CHECK(e.has_value() && e->make == "Caf\xEF\xBF\xBD");   // U+FFFD for what is not text
}

void test_close_waits(const fs::path& scratch) {
    const fs::path idx_dir = scratch / L"idx_close", folder = scratch / L"fake_close";
    std::atomic<int> calls{0}, finished{0};
    const auto photos = fake_photos(folder, 0, 300);
    const auto slow = [&](const fs::path& f) {
        ++calls;
        QThread::msleep(20);
        ++finished;
        return fake_header(f);
    };
    int at_close = 0;
    {
        FolderIndex idx(idx_dir, slow);
        idx.want(photos, true);
        CHECK(wait_for([&] { return calls >= 6; }));
        // leaves scope here: ~FolderIndex stops after the current photos
    }
    at_close = calls;
    QThread::msleep(150);
    CHECK(calls == at_close && calls < 300 && finished == calls);   // no thread left reading
    FolderIndex again(idx_dir, slow);
    size_t kept = 0;
    for (const PhotoRef& p : photos) kept += again.get(p).has_value();
    CHECK(kept == size_t(finished.load()));   // the shard holds what was read
    std::printf("close_waits: stopped after %d of 300 photos, %zu in the shard\n", at_close, kept);
}

void test_threads_and_replace(const fs::path& scratch) {
    const fs::path folder = scratch / L"fake_threads";
    std::mutex m;
    const auto run = [&](const char* name, bool fg, std::set<std::thread::id>& ids) {
        FolderIndex idx(scratch / (std::wstring(L"idx_t_") + (fg ? L"fg" : L"bg")), [&](const fs::path& f) {
            { const std::lock_guard lock(m); ids.insert(std::this_thread::get_id()); }
            QThread::msleep(5);
            return fake_header(f);
        });
        std::atomic<int> done{0};
        idx.on_done = [&] { ++done; };
        idx.want(fake_photos(folder / name, 0, 60), fg);
        CHECK(wait_for([&] { return done.load() >= 1; }));
    };
    std::set<std::thread::id> fg_ids, bg_ids;
    run("fg", true, fg_ids);
    run("bg", false, bg_ids);
    CHECK(fg_ids.size() == 2);
    CHECK(bg_ids.size() == 1);

    // a background want while busy replaces the queue
    std::atomic<int> calls{0};
    std::atomic<int> done{0};
    FolderIndex idx(scratch / L"idx_replace", [&](const fs::path& f) {
        ++calls;
        QThread::msleep(10);
        return fake_header(f);
    });
    idx.on_done = [&] { ++done; };
    idx.want(fake_photos(folder / L"first", 0, 200), false);
    CHECK(wait_for([&] { return calls >= 3; }));
    const auto second = fake_photos(folder / L"second", 0, 20);
    idx.want(second, false);
    CHECK(idx.progress().second == 20);
    CHECK(wait_for([&] { return done.load() >= 1; }));
    CHECK(wait_for([&] { return !idx.busy(); }));
    CHECK(done == 1);   // the replaced want's on_done did not run
    for (const PhotoRef& p : second) CHECK(idx.get(p).has_value());
    CHECK(calls < 60);   // the first list was dropped: far from 200 + 20 reads
    CHECK(idx.get(fake_photos(folder / L"first", 199, 200)[0]) == std::nullopt);
}

// plan 14c task 7: the Info panel asks for one photo in the background. What the window relies on: the done of a one-photo want
// comes once with the entry already readable and busy() already false (a foreground wait is ended by a done only while busy() is
// false: a late done of an earlier job cannot end it), a want of a photo already indexed is done at once from the caller, and a
// want that replaces a running one keeps busy() true until the new job is done.
void test_one_photo_background(const fs::path& scratch) {
    const fs::path folder = scratch / L"fake_one";
    std::atomic<int> reads{0};
    FolderIndex idx(scratch / L"idx_one", [&](const fs::path& f) {
        ++reads;
        QThread::msleep(20);
        return fake_header(f);
    });
    const std::vector<PhotoRef> one = fake_photos(folder, 7, 8);
    std::atomic<int> done{0};
    std::atomic<bool> busy_in_done{true}, entry_in_done{false};
    idx.on_done = [&] {
        busy_in_done = idx.busy();
        entry_in_done = idx.get(one[0]).has_value();
        ++done;
    };
    CHECK(!idx.get(one[0]));
    idx.want(one, false);
    CHECK(wait_for([&] { return done.load() >= 1; }));
    CHECK(done == 1 && !busy_in_done && entry_in_done && reads == 1);
    CHECK(wait_for([&] { return !idx.busy(); }));
    idx.want(one, false);   // already indexed: done at once, on this thread, no read
    CHECK(done == 2 && reads == 1 && !idx.busy());
    // a replacing want: busy() stays true from the first want to the second's done, which is the only done
    std::atomic<int> second_done{0};
    std::atomic<bool> busy_at_second{true};
    const std::vector<PhotoRef> many = fake_photos(folder, 100, 160), other = fake_photos(folder, 8, 9);
    idx.on_done = [&] {
        busy_at_second = idx.busy();
        ++second_done;
    };
    idx.want(many, true);
    CHECK(wait_for([&] { return reads >= 3; }));
    idx.want(other, false);
    CHECK(idx.busy());
    CHECK(wait_for([&] { return second_done.load() >= 1; }));
    CHECK(wait_for([&] { return !idx.busy(); }));
    QThread::msleep(100);
    CHECK(second_done == 1 && !busy_at_second && idx.get(other[0]).has_value());
}

void test_broken_shard(const fs::path& scratch) {
    const fs::path idx_dir = scratch / L"idx_broken", folder = scratch / L"fake_broken";
    const auto photos = fake_photos(folder, 0, 3);
    std::atomic<int> reads{0};
    const auto reader = [&](const fs::path& f) { ++reads; return fake_header(f); };
    const auto build = [&] {   // a fresh good shard of the three photos
        std::error_code ec;
        fs::remove_all(idx_dir, ec);
        FolderIndex idx(idx_dir, reader);
        std::atomic<int> done{0};
        idx.on_done = [&] { ++done; };
        idx.want(photos, true);
        wait_for([&] { return done.load() >= 1; });
    };
    const auto extra = fake_photos(folder, 3, 4);
    const auto read_extra = [&](FolderIndex& idx) {
        std::atomic<int> done{0};
        idx.on_done = [&] { ++done; };
        idx.want(extra, true);
        CHECK(wait_for([&] { return done.load() >= 1; }));
    };

    build();   // not JSON: nothing kept, the file untouched until a write
    fs::path file = only_shard(idx_dir);
    CHECK(!file.empty());
    spit(file, "this is {not json");
    {
        FolderIndex idx(idx_dir, reader);
        for (const PhotoRef& p : photos) CHECK(!idx.get(p));
        CHECK(slurp(file) == "this is {not json");
        read_extra(idx);
        CHECK(idx.get(extra[0]).has_value());
    }
    CHECK(slurp(file).find("\"version\":1") != std::string::npos);   // the next write made it a shard again

    build();   // version 2: read, never written
    file = only_shard(idx_dir);
    std::string text = slurp(file);
    const size_t at = text.find("\"version\":1");
    CHECK(at != std::string::npos);
    text.replace(at, 11, "\"version\":2");
    spit(file, text);
    {
        FolderIndex idx(idx_dir, reader);
        for (const PhotoRef& p : photos) CHECK(idx.get(p).has_value());
        read_extra(idx);
        CHECK(idx.get(extra[0]).has_value());   // read into memory all the same
    }
    CHECK(slurp(file) == text);

    build();   // one entry of the wrong type: the others are kept
    file = only_shard(idx_dir);
    text = slurp(file);
    const size_t w = text.find("\"w\":6000");
    CHECK(w != std::string::npos);
    text.replace(w, 8, "\"w\":\"wide\"");
    spit(file, text);
    {
        FolderIndex idx(idx_dir, reader);
        CHECK(!idx.get(photos[0]) && idx.get(photos[1]) && idx.get(photos[2]));
        CHECK(slurp(file) == text);
    }
}

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    if (argc < 3) return 2;
    const fs::path scratch = fs::absolute(argv[1]);
    const fs::path samples = argv[2];
    if (scratch.filename() != L"app_folder_index") return 2;   // only ever removes its own folder
    std::error_code ec;
    fs::remove_all(scratch, ec);
    fs::create_directories(scratch);

    test_time_text();
    test_partial_write(scratch);
    test_name_not_utf8(scratch);
    test_close_waits(scratch);
    test_threads_and_replace(scratch);
    test_one_photo_background(scratch);
    test_broken_shard(scratch);
    if (fs::exists(samples / L"manifest.json")) test_read_write_stale_unreadable(scratch, samples);
    else std::printf("CC0 samples not found: the real-reader checks are skipped\n");

    fs::remove_all(scratch, ec);
    return check_result();
}
