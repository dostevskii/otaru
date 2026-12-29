// app_edited_marks: the strip's "edited" badge (plan 14 task 4, P14-R9): is_edited on a record, and EditedMarks' worker
// thread over a real EditStore in a scratch folder under the build tree. No window, no photo files.
#include <QCoreApplication>
#include <QStringList>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "app/controls.hpp"
#include "app/data_guard.hpp"
#include "app/edited_marks.hpp"
#include "app/edits.hpp"
#include "app/library.hpp"
#include "tests/check.hpp"

using namespace otaru;
using namespace otaru::app;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace {

PhotoRef photo(size_t i) {
    return {fs::path(L"C:\\otaru-marks-test") / (L"Photo_" + std::to_wstring(i) + L".ARW"), 24'000'000 + i,
            1'700'000'000'000 + int64_t(i)};
}

RenderSettings fresh(const PhotoRef& p) {
    RenderSettings s = app_default_settings();
    s.grain_seed = grain_seed_of(p);
    return s;
}

PhotoRecord record_of(const PhotoRef& p) {
    PhotoRecord r;
    r.photo = p;
    r.start = fresh(p);
    return r;
}

void add_step(PhotoRecord& r, const RenderSettings& s) {
    HistoryStep st;
    st.control = "x";
    st.settings = s;
    r.steps.push_back(st);
    r.position = r.steps.size();
}

void test_is_edited() {
    const PhotoRef p = photo(1);
    PhotoRecord r = record_of(p);
    CHECK(!is_edited(r));   // a fresh record

    RenderSettings e = fresh(p);
    e.exposure_ev = 0.5;
    add_step(r, e);
    CHECK(is_edited(r));   // one step changing exposure
    r.position = 0;
    CHECK(!is_edited(r));   // undone to the start

    PhotoRecord r2 = record_of(p);   // at a step whose settings equal the defaults again
    add_step(r2, e);
    add_step(r2, fresh(p));
    CHECK(!is_edited(r2));

    // app_default_settings() is already film None (P-N1), so None is not an edit; choosing a film is
    CHECK(app_default_settings().film.empty());
    RenderSettings none = fresh(p);
    none.film = "";
    PhotoRecord r3 = record_of(p);
    add_step(r3, none);
    CHECK(!is_edited(r3));
    RenderSettings portra = fresh(p);
    portra.film = "kodak_portra_400";
    PhotoRecord r3b = record_of(p);
    add_step(r3b, portra);
    CHECK(is_edited(r3b));
    r3b.position = 0;
    CHECK(!is_edited(r3b));

    PhotoRecord r4 = record_of(p);   // a carried start that differs from the default
    r4.start.exposure_ev = -1.0;
    CHECK(is_edited(r4));

    PhotoRecord r5 = record_of(p);   // per-photo values alone do not count
    r5.start.auto_exposure = !r5.start.auto_exposure;
    CHECK(!is_edited(r5));
    r5.start.ae_ev = 1.25;
    CHECK(!is_edited(r5));
    r5.start.grain_seed ^= 0x5A5Au;
    CHECK(!is_edited(r5));
    r5.start.marks.leak.seed = 12345;   // plan 15 (P15-R5): the light leak's seed is the photo's own too
    CHECK(!is_edited(r5));
    PhotoRecord r6 = record_of(p);      // but a mark that is on is an edit
    r6.start.marks.leak.active = true;
    CHECK(is_edited(r6));
}

// P14b-R9: the photo info (rating, flag, color label) is not an edit
void test_edited_ignores_meta() {
    const PhotoRef p = photo(1);
    PhotoRecord r = record_of(p);
    r.start_meta = PhotoMeta{3, Flag::Pick, Label::Red};
    CHECK(!is_edited(r));
    HistoryStep st;
    st.control = "rating";
    st.settings = r.start;
    st.meta = PhotoMeta{5, Flag::Reject, Label::Purple};
    r.steps.push_back(st);
    st.meta = PhotoMeta{};
    r.steps.push_back(st);
    for (size_t pos = 0; pos <= r.steps.size(); ++pos) {
        r.position = pos;
        CHECK(!is_edited(r));
    }
    RenderSettings e = r.start;   // a settings step after the info steps is an edit
    e.exposure_ev = 0.5;
    st.settings = e;
    r.steps.push_back(st);
    r.position = r.steps.size();
    CHECK(is_edited(r));
}

// waits for `done()` up to 5 s
template <class F>
bool wait_for(F done) {
    const auto end = Clock::now() + 5s;
    while (!done() && Clock::now() < end) std::this_thread::sleep_for(2ms);
    return done();
}

void test_worker(const fs::path& dir) {
    const fs::path edits = dir / L"edits";
    std::vector<PhotoRef> refs;
    for (size_t i = 0; i < 40; ++i) refs.push_back(photo(i));
    EditStore store(edits);
    for (size_t i = 0; i < 40; ++i) {   // even: edited, odd: untouched; 38 and 39 have no record
        if (i >= 38) continue;
        PhotoRecord r = record_of(refs[i]);
        if (i % 2 == 0) {
            RenderSettings e = fresh(refs[i]);
            e.exposure_ev = 0.25;
            add_step(r, e);
        }
        store.save(std::move(r));
    }
    store.flush();

    std::mutex mu;
    std::multiset<std::string> ready;
    EditedMarks marks(store, [&](const std::string& key) {
        std::lock_guard lock(mu);
        ready.insert(key);
    });   // after the store it reads
    auto ready_count = [&] {
        std::lock_guard lock(mu);
        return ready.size();
    };

    CHECK(!marks.get(photo_key(refs[0])).has_value());
    marks.want(refs);
    CHECK(wait_for([&] { return ready_count() == 40; }));
    for (size_t i = 0; i < 40; ++i) {
        const auto g = marks.get(photo_key(refs[i]));
        CHECK(g.has_value());
        CHECK(g.value_or(false) == (i < 38 && i % 2 == 0));
    }
    {
        std::lock_guard lock(mu);
        for (const PhotoRef& p : refs) CHECK(ready.count(photo_key(p)) == 1);   // once per key
    }

    marks.want(refs);   // nothing new is read
    std::this_thread::sleep_for(100ms);
    CHECK(ready_count() == 40);

    // set() answers at once and wins over a later read
    const PhotoRef extra = photo(100);
    marks.set(photo_key(extra), true, "");
    CHECK(marks.get(photo_key(extra)) == std::optional<bool>(true));
    marks.want({extra});   // known: not read (no record would have said false)
    std::this_thread::sleep_for(100ms);
    CHECK(marks.get(photo_key(extra)) == std::optional<bool>(true));
    CHECK(ready_count() == 40);
    marks.set(photo_key(refs[1]), true, "");   // changes a known one
    CHECK(marks.get(photo_key(refs[1])) == std::optional<bool>(true));

    marks.clear();
    CHECK(!marks.get(photo_key(refs[0])).has_value());
    marks.want({refs[0]});
    CHECK(wait_for([&] { return ready_count() == 41; }));
    CHECK(marks.get(photo_key(refs[0])) == std::optional<bool>(true));
}

void test_lifetime_and_broken(const fs::path& dir) {
    const fs::path edits = dir / L"edits2";
    EditStore store(edits);
    // a broken record file: no throw, and not remembered as "not edited" (final fix round): asked again later it is read again
    const PhotoRef bad = photo(7);
    fs::create_directories(edits);
    {
        std::ofstream f(edits / (photo_key(bad) + ".json"), std::ios::binary);
        f << "{ this is not json";
    }
    std::atomic<int> got{0};
    {
        EditedMarks marks(store, [&](const std::string&) { ++got; });
        const PhotoRef good = photo(8);   // no record: false; asked after `bad`, so `bad` was read when it is ready
        marks.want({bad, good});
        CHECK(wait_for([&] { return got == 1; }));
        CHECK(!marks.get(photo_key(bad)).has_value());
        CHECK(marks.get(photo_key(good)) == std::optional<bool>(false));
        PhotoRecord fixed = record_of(bad);   // the file is right now (a record written over it)
        RenderSettings e = fresh(bad);
        e.exposure_ev = 0.5;
        add_step(fixed, e);
        fs::remove(edits / (photo_key(bad) + ".json"));
        store.save(std::move(fixed));
        store.flush();
        marks.want({bad});
        CHECK(wait_for([&] { return got == 2; }));
        CHECK(marks.get(photo_key(bad)) == std::optional<bool>(true));
    }

    // 500 pending keys: the destructor joins within 2 s
    std::vector<PhotoRef> many;
    for (size_t i = 0; i < 500; ++i) many.push_back(photo(1000 + i));
    const auto t0 = Clock::now();
    {
        EditedMarks marks(store, [&](const std::string&) { std::this_thread::sleep_for(20ms); });   // 10 s if every key were read
        marks.want(many);
    }
    CHECK(Clock::now() - t0 < 2s);
}

// P14b-R12: one read per key gives the edited mark and the photo info; set_meta wins over a read; want_all reads the whole source in
// the background after the visible cells
void test_meta(const fs::path& dir) {
    const fs::path edits = dir / L"edits";
    EditStore store(edits);
    const PhotoRef a = photo(1), b = photo(2), none = photo(3), bad = photo(4);
    const PhotoMeta start{2, Flag::Pick, Label::Red}, later{5, Flag::Reject, Label::Purple};
    {
        PhotoRecord r = record_of(a);   // at step 1: `later`; start_meta kept
        r.start_meta = start;
        HistoryStep st;
        st.control = "rating";
        st.settings = r.start;
        st.meta = later;
        r.steps.push_back(st);
        r.position = 1;
        store.save(std::move(r));
        PhotoRecord u = record_of(b);   // undone to its start: the start's info
        u.start_meta = start;
        u.steps.push_back(st);
        u.position = 0;
        store.save(std::move(u));
    }
    store.flush();
    fs::create_directories(edits);
    {
        std::ofstream f(edits / (photo_key(bad) + ".json"), std::ios::binary);
        f << "{ this is not json";
    }

    CHECK(current_meta(record_of(none)) == PhotoMeta{});
    {
        PhotoRecord r = record_of(a);
        r.start_meta = start;
        CHECK(current_meta(r) == start);
        HistoryStep st;
        st.meta = later;
        r.steps.push_back(st);
        CHECK(current_meta(r) == start);   // position 0
        r.position = 1;
        CHECK(current_meta(r) == later);
        r.position = 9;                    // out of range: none
        CHECK(current_meta(r) == PhotoMeta{});
    }

    std::mutex mu;
    std::multiset<std::string> ready;
    EditedMarks marks(store, [&](const std::string& key) {
        std::lock_guard lock(mu);
        ready.insert(key);
    });
    auto ready_count = [&] {
        std::lock_guard lock(mu);
        return ready.size();
    };
    CHECK(!marks.meta(photo_key(a)).has_value() && marks.known() == 0);
    marks.want({a, b, none});
    CHECK(wait_for([&] { return ready_count() == 3; }));
    CHECK(marks.meta(photo_key(a)) == std::optional<PhotoMeta>(later) && marks.get(photo_key(a)).has_value());
    CHECK(marks.meta(photo_key(b)) == std::optional<PhotoMeta>(start));
    CHECK(marks.meta(photo_key(none)) == std::optional<PhotoMeta>(PhotoMeta{}) && marks.get(photo_key(none)) == std::optional<bool>(false));
    CHECK(marks.known() == 3);
    {
        std::lock_guard lock(mu);
        for (const PhotoRef& p : {a, b, none}) CHECK(ready.count(photo_key(p)) == 1);   // one read gave both: one answer per key
    }

    // a broken record: not remembered (the next want() reads it again), so no info either
    marks.want({bad});
    std::this_thread::sleep_for(200ms);
    CHECK(!marks.meta(photo_key(bad)).has_value() && !marks.get(photo_key(bad)).has_value() && marks.known() == 3);

    // set_meta is known at once, and wins over a read: the read still gives the edited mark
    const PhotoMeta mine{1, Flag::None, Label::Green};
    const PhotoRef c = photo(5);
    marks.set_meta(photo_key(c), mine);
    CHECK(marks.meta(photo_key(c)) == std::optional<PhotoMeta>(mine) && !marks.get(photo_key(c)).has_value());
    marks.want({c});
    CHECK(wait_for([&] { return ready_count() == 4; }));
    CHECK(marks.meta(photo_key(c)) == std::optional<PhotoMeta>(mine) && marks.get(photo_key(c)) == std::optional<bool>(false));
    marks.set_meta(photo_key(a), mine);   // changes a known one
    CHECK(marks.meta(photo_key(a)) == std::optional<PhotoMeta>(mine));
    marks.set(photo_key(a), true, "");    // set() leaves the info alone
    CHECK(marks.meta(photo_key(a)) == std::optional<PhotoMeta>(mine) && marks.get(photo_key(a)) == std::optional<bool>(true));
}

// plan 26 (P26-R7): the film of a photo's current settings, read with the mark; a photo with no record has the default film; set() wins over a read
void test_film_read(const fs::path& dir) {
    EditStore store(dir / L"edits");
    const PhotoRef gold = photo(1), none = photo(2), undone = photo(3);
    {
        PhotoRecord r = record_of(gold);
        RenderSettings e = fresh(gold);
        e.film = "kodak_gold_200";
        add_step(r, e);
        store.save(std::move(r));
        PhotoRecord u = record_of(undone);   // undone to its start: the start's film (the default)
        add_step(u, e);
        u.position = 0;
        store.save(std::move(u));
    }
    store.flush();
    CHECK(current_film(record_of(none)) == app_default_settings().film);
    {
        PhotoRecord r = record_of(gold);
        RenderSettings e = fresh(gold);
        e.film = "kodak_gold_200";
        add_step(r, e);
        CHECK(current_film(r) == "kodak_gold_200");
        r.position = 0;
        CHECK(current_film(r) == app_default_settings().film);
        r.position = 9;
        CHECK(current_film(r) == app_default_settings().film);
    }
    std::atomic<int> got{0};
    EditedMarks marks(store, [&](const std::string&) { ++got; });
    CHECK(!marks.film(photo_key(gold)).has_value());   // not read yet
    marks.want({gold, none, undone});
    CHECK(wait_for([&] { return got == 3; }));
    CHECK(marks.film(photo_key(gold)) == std::optional<std::string>("kodak_gold_200"));
    CHECK(marks.film(photo_key(none)) == std::optional<std::string>(app_default_settings().film));
    CHECK(marks.film(photo_key(undone)) == std::optional<std::string>(app_default_settings().film));
    marks.set(photo_key(gold), true, "x");   // this app's own save: known at once
    CHECK(marks.film(photo_key(gold)) == std::optional<std::string>("x"));
    const PhotoRef fresh_one = photo(4);     // set() before any read wins over the read that comes after
    marks.set(photo_key(fresh_one), true, "x");
    marks.want({fresh_one});
    std::this_thread::sleep_for(150ms);
    CHECK(marks.film(photo_key(fresh_one)) == std::optional<std::string>("x"));
}

// want_all: 3,708 photos, no records (a read of each is the lookup of a missing file)
void test_want_all(const fs::path& dir) {
    EditStore store(dir / L"edits");
    constexpr size_t kN = 3708;
    std::vector<PhotoRef> refs;
    for (size_t i = 0; i < kN; ++i) refs.push_back(photo(10'000 + i));
    std::mutex mu;
    std::vector<std::string> order;
    {
        EditedMarks marks(store, [&](const std::string& key) {
            std::lock_guard lock(mu);
            order.push_back(key);
        });
        const std::vector<PhotoRef> visible(refs.begin() + 3000, refs.begin() + 3010);
        marks.want(visible);
        marks.want_all(refs);
        marks.want_all(refs);   // twice: never read twice
        CHECK(wait_for([&] {
            std::lock_guard lock(mu);
            return order.size() == kN;
        }));
        std::this_thread::sleep_for(100ms);
        std::lock_guard lock(mu);
        CHECK(order.size() == kN && marks.known() == kN);
        std::vector<std::string> want;   // the visible first, then the rest in the source's order
        for (const PhotoRef& p : visible) want.push_back(photo_key(p));
        for (size_t i = 0; i < kN; ++i)
            if (i < 3000 || i >= 3010) want.push_back(photo_key(refs[i]));
        CHECK(order == want);
        CHECK(std::set<std::string>(order.begin(), order.end()).size() == kN);
        for (const PhotoRef& p : refs) CHECK(marks.meta(photo_key(p)) == std::optional<PhotoMeta>(PhotoMeta{}));
    }

    // clear() stops it and forgets everything
    {
        std::atomic<size_t> got{0};
        EditedMarks marks(store, [&](const std::string&) {
            ++got;
            std::this_thread::sleep_for(2ms);
        });
        marks.want_all(refs);
        CHECK(wait_for([&] { return got >= 3; }));
        marks.clear();
        CHECK(marks.known() == 0 && !marks.meta(photo_key(refs[0])).has_value());
        std::this_thread::sleep_for(100ms);
        const size_t after = got;
        std::this_thread::sleep_for(200ms);
        CHECK(got == after && marks.known() == 0);   // nothing more is read, and nothing of the old source came back
        CHECK(after < 200);
    }

    // a new want_all drops what the old one had not read yet
    {
        std::atomic<size_t> got{0};
        const std::vector<PhotoRef> second(refs.begin() + 2000, refs.begin() + 2010);
        EditedMarks marks(store, [&](const std::string&) {
            ++got;
            std::this_thread::sleep_for(3ms);
        });
        marks.want_all(refs);
        CHECK(wait_for([&] { return got >= 3; }));
        marks.want_all(second);
        CHECK(wait_for([&] { return marks.meta(photo_key(second.back())).has_value(); }));
        std::this_thread::sleep_for(100ms);
        CHECK(got < 100);   // the rest of the 3,708 was dropped
        CHECK(!marks.meta(photo_key(refs[3700])).has_value());
    }

    // 3,708 queued: the destructor returns within 2 s
    const auto t0 = Clock::now();
    {
        EditedMarks marks(store, [&](const std::string&) { std::this_thread::sleep_for(20ms); });   // 74 s if every key were read
        marks.want_all(refs);
    }
    CHECK(Clock::now() - t0 < 2s);
}

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    const QStringList args = QCoreApplication::arguments();
    if (args.size() < 2) {
        std::fprintf(stderr, "usage: test_app_edited_marks <scratch folder under the build tree>\n");
        return 2;
    }
    const fs::path t = normal_path(fs::path(args[1].toStdWString())), root = build_root();
    CHECK(data_dir_refusal(t, root, {}).empty());   // ours to clean
    if (!data_dir_refusal(t, root, {}).empty()) return 1;
    std::error_code ec;
    fs::remove_all(t, ec);
    fs::create_directories(t);

    test_is_edited();
    test_edited_ignores_meta();
    test_worker(t / L"worker");
    test_lifetime_and_broken(t / L"life");
    test_meta(t / L"meta");
    test_film_read(t / L"film");
    test_want_all(t / L"all");

    fs::remove_all(t, ec);
    return check_result();
}
