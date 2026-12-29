#include <QMessageBox>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "app/app_config.hpp"
#include "app/catalog.hpp"
#include "app/library.hpp"
#include "app/main_window.hpp"
#include "app/photo_filter.hpp"
#include "app/platform.hpp"
#include "app/selftest.hpp"
#include "app/selftest_util.hpp"

namespace otaru::app {

namespace fs = std::filesystem;

namespace {
constexpr const char* kPhotos[] = {"Canon_EOS_6D_Mark_II_RAW_32.CR2", "Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF",
                                   "Sony_ILCE-7M4_14bit_32.ARW"};

// what one start of the real app's path (open_start_catalog, then start_rendering, as main.cpp does) left on the screen
struct Started {
    bool opened = false;
    fs::path photo;       // the open photo (empty: none)
    size_t listed = 0;    // the source's photos
    bool loaded = false;  // a Load frame of its generation came
    size_t boxes = 0, errors = 0;
    uint32_t copy = 0;    // the open photo's virtual copy number
    bool says = false;    // the info line says the start's photo was unavailable
    double first_ms = 0;  // plan 16b task 6 (--measure): the window made -> the first Load frame of its generation
};
}  // namespace

// --selftest-start <CC0 folder> --data-dir <d> (plan 16b task 4b, P16b-R22): the start path with the catalog's photos in it. Three CC0
// photos (read only) in a test catalog; each start is a new window, open_start_catalog and start_rendering (main.cpp's order: the loader
// does not exist while the catalog opens), the first photo of the list has to be open AND loaded, however often it starts.
// - start_1..start_10: the photo is the catalog's first and its Load frame comes (the loader was made after the photo was chosen);
// - start_filtered: Lock Filter on with a rating filter that hides every photo: the photo to open stays and loads (nothing is known yet);
// - start_empty: an empty catalog: no photo, no box, no error.
// Plan 16b task 4d (P16b-R24), on COPIES of the CC0 photos in the test folder (the missing-file cases rename only a copy):
// - last_copy: a virtual copy shown (the timer wrote app.json 1 s later), closed; the start opens that copy, not the first photo;
// - last_deleted: the last photo is no longer in the catalog: the first photo opens;
// - last_missing: the last photo's file is gone: the next photo opens, the info line says so, no error; the file back: the last photo again;
// - all_missing: every file gone: no photo, the error once, the window up (no loop);
// - two_catalogs: A's last photo and B's last photo, switched in one window, each start opens its own;
// - config_json: last_photos written and read back (a copy number kept), an old app.json without the key, a bad entry left out.
// Exit 0 when every check passes, else 1.
int selftest_start(const Options& o) {
    if (o.data_dir.empty() || o.photo.empty()) {
        print_line("selftest-start: usage error: --selftest-start <CC0 folder> --data-dir <d>", o.report);
        return 1;
    }
    const fs::path a = normal_path(o.data_dir), parent = a.parent_path(), root = build_root(), cc0 = normal_path(o.photo);
    const fs::path app_json = parent / (a.stem().wstring() + L"-app.json");
    std::vector<fs::path> files;
    for (const char* n : kPhotos) files.push_back(cc0 / n);
    for (const fs::path& f : files)
        if (!fs::is_regular_file(f)) {
            print_line("selftest-start: not a CC0 sample: " + u8(f), o.report);
            return 1;
        }
    std::vector<fs::path> args{o.photo};
    if (const fs::path def = default_catalog_path(documents_folder()); !def.empty()) args.push_back(def);
    if (const std::string why = catalog_dir_refusal(a, root, args); !why.empty()) {
        print_line("selftest-start: data-dir refused: " + why, o.report);
        return 1;
    }
    const fs::path b = parent / (a.stem().wstring() + L"-b.otaru"), own = parent / (a.stem().wstring() + L"-photos");
    if (const std::string why = catalog_dir_refusal(b, root, args); !why.empty() || !own.native().starts_with(root.native())) {
        print_line("selftest-start: data-dir refused: " + (why.empty() ? u8(own) + " is not under the build tree" : why), o.report);
        return 1;
    }
    const auto tidy = [&] {
        clean_data_dir(a, root);
        clean_data_dir(b, root);
        std::error_code ec;
        fs::remove(app_json, ec);
        fs::remove_all(own, ec);
    };
    tidy();
    std::vector<fs::path> mine;   // the CC0 photos' copies the 4d cases use
    {
        std::error_code ec;
        fs::create_directories(own, ec);
        for (const fs::path& f : files) {
            mine.push_back(own / f.filename());
            fs::copy_file(f, mine.back(), fs::copy_options::overwrite_existing, ec);
        }
        if (ec) {
            print_line("selftest-start: cannot copy the photos: " + ec.message(), o.report);
            tidy();
            return 1;
        }
    }
    const auto cc0_before = listing(cc0);
    const auto stamp_before = config_stamp();
    std::string line = "selftest-start:";
    bool all = true;
    const auto check = [&](const char* name, bool ok, const std::string& why = {}) {
        line += std::string(" ") + name + (ok ? "=ok" : why.empty() ? "=WRONG" : "=WRONG(" + why + ")");
        all = all && ok;
        print_line(std::string("selftest-start: ") + name + (ok ? " ok" : " WRONG " + why), o.report);
    };
    const auto start = [&](size_t wait_s, const fs::path& cat = fs::path(), const std::function<void(MainWindow&)>& act = {}) {
        Started s;
        std::vector<FrameTimes> seen;
        const auto t_start = Clock::now();
        MainWindow w(/*activate=*/false);
        w.config_path = app_json;
        w.show_box = [&](QMessageBox&) { ++s.boxes; };
        w.on_load_error = [&](const std::wstring&) { ++s.errors; };
        w.set_last_photos(load_app_config(app_json).last_photos);   // main.cpp's order: the saved choices, then the start catalog
        const fs::path& at = cat.empty() ? a : cat;
        s.opened = w.open_start_catalog(at, at, /*first_start=*/false);
        if (!s.opened || !w.start_rendering(o.validate)) {
            w.close();
            return s;
        }
        bool timed = false;
        w.on_frame = [&](const FrameTimes& f) {
            seen.push_back(f);
            if (!timed && f.kind == JobKind::Load && f.generation == w.generation()) timed = true, s.first_ms = ms_of(Clock::now() - t_start);
        };
        w.show();
        cover_work_area(w);
        const auto deadline = Clock::now() + std::chrono::seconds(wait_s);
        pump_until([&] { return w.renderer()->ready(); }, deadline);
        pump_until(
            [&] {
                return s.errors > 0 || std::any_of(seen.begin(), seen.end(), [&](const FrameTimes& f) { return f.generation == w.generation() && f.kind == JobKind::Load; });
            },
            deadline);
        s.loaded = std::any_of(seen.begin(), seen.end(), [&](const FrameTimes& f) { return f.generation == w.generation() && f.kind == JobKind::Load; });
        settle(300);
        if (act) act(w);
        s.photo = w.photo();
        s.copy = w.current() < w.source().photos.size() ? w.source().photos[w.current()].copy : 0;
        s.says = w.status_is(Str::StatusStartPhotoMissing);
        s.listed = w.source().photos.size();
        w.on_frame = {};
        w.close();
        return s;
    };
    const auto catalog_with = [&](const std::vector<fs::path>& list, bool lock_filter, const fs::path& dir = fs::path(), uint32_t copy_of_second = 0) {
        std::unique_ptr<Catalog> c = Catalog::open(dir.empty() ? a : dir, true);
        std::vector<PhotoRef> refs;
        for (const fs::path& f : list) refs.push_back(photo_ref(f));
        if (copy_of_second && refs.size() > 1) {   // a virtual copy of the second photo
            PhotoRef r = refs[1];
            r.copy = copy_of_second;
            refs.push_back(r);
        }
        c->add_photos(refs);
        if (lock_filter) {
            FilterBook book;
            book.lock = true;
            PhotoFilter f;
            f.rating = 5;   // nothing is rated: it hides every photo once the records are read
            book.by_source[std::string(kCatalogSourceKey)] = f;
            c->set_filters(book);
        }
        return c->photos().empty() ? fs::path() : c->photos().front().path;   // the lock is let go with c
    };

    const fs::path first = catalog_with(files, false);
    for (int i = 1; i <= 10; ++i) {
        const Started s = start(i == 1 ? 90 : 40);
        const std::string name = "start_" + std::to_string(i);
        if (o.measure) print_line(std::format("selftest-start: measure {} first_photo_ms={:.1f}", name, s.first_ms), o.report);
        check(name.c_str(), s.opened && s.listed == files.size() && !s.photo.empty() && s.photo == first && s.loaded && s.boxes == 0 && s.errors == 0,
              std::format("opened={},listed={},photo={},loaded={},boxes={},errors={}", s.opened, s.listed, u8(s.photo), s.loaded, s.boxes, s.errors));
    }
    clean_data_dir(a, root);
    catalog_with(files, true);
    {
        const Started s = start(40);
        check("start_filtered", s.opened && !s.photo.empty() && s.loaded && s.errors == 0,
              std::format("opened={},photo={},loaded={},errors={}", s.opened, u8(s.photo), s.loaded, s.errors));
    }
    clean_data_dir(a, root);
    catalog_with({}, false);
    {
        const Started s = start(6);
        check("start_empty", s.opened && s.photo.empty() && s.listed == 0 && s.boxes == 0 && s.errors == 0);
    }

    // ---- plan 16b task 4d: the last viewed photo
    const std::string key_a = last_photo_key(a), key_b = last_photo_key(b);
    const auto saved_for = [&](const std::string& key) {
        const auto m = load_app_config(app_json).last_photos;
        const auto it = m.find(key);
        return it == m.end() ? LastPhoto{} : it->second;
    };
    const auto go_to = [](MainWindow& w, const fs::path& file, uint32_t copy) {
        const auto& v = w.source().photos;
        for (size_t i = 0; i < v.size(); ++i)
            if (v[i].path == file && v[i].copy == copy) w.show_index(i);
    };
    std::error_code ec;
    {   // last_copy
        fs::remove(app_json, ec);
        clean_data_dir(a, root);
        catalog_with(mine, false, fs::path(), 1);
        LastPhoto written;
        fs::path before;
        const Started s1 = start(90, fs::path(), [&](MainWindow& w) {
            before = w.photo();   // nothing was remembered: the first photo
            go_to(w, mine[1], 1);
            settle(1500);   // the timer (1 s) writes app.json, no close yet
            written = saved_for(key_a);
        });
        const Started s2 = start(40);
        check("last_copy", s1.opened && before == mine[0] && s1.photo == mine[1] && s1.copy == 1 && s2.photo == mine[1] && s2.copy == 1 && s2.loaded && s2.errors == 0 && !s2.says &&
                               written.path == mine[1] && written.copy == 1,
              std::format("first={}/{},written={}/{},second={}/{},loaded={}", u8(s1.photo), s1.copy, u8(written.path), written.copy, u8(s2.photo), s2.copy, s2.loaded));
    }
    {   // last_nowrite (final review F5): the same photo shown again changes nothing, so app.json is not rewritten
        fs::file_time_type after{}, old{};
        start(60, fs::path(), [&](MainWindow& w) {
            settle(1500);   // the start's own writes (last_catalog, the first photo) are done
            old = fs::file_time_type::clock::now() - std::chrono::hours(1);
            fs::last_write_time(app_json, old, ec);
            old = fs::last_write_time(app_json, ec);   // as the file system keeps it (its time is coarser)
            w.show_index(w.current(), true);   // the same photo again
            settle(1500);   // longer than the 1 s timer
            after = fs::last_write_time(app_json, ec);
        });
        check("last_nowrite", !ec && after == old, "app.json was rewritten");
    }
    {   // last_deleted: the last photo (the third) is not in the catalog any more
        fs::remove(app_json, ec);
        clean_data_dir(a, root);
        catalog_with(mine, false);
        start(90, fs::path(), [&](MainWindow& w) { go_to(w, mine[2], 0); });
        clean_data_dir(a, root);
        catalog_with({mine[0], mine[1]}, false);
        const Started s = start(40);
        check("last_deleted", s.opened && s.photo == mine[0] && s.loaded && s.errors == 0 && !s.says && saved_for(key_a).path == mine[0],
              std::format("photo={},loaded={},errors={},saved={}", u8(s.photo), s.loaded, s.errors, u8(saved_for(key_a).path)));
    }
    {   // last_missing
        fs::remove(app_json, ec);
        clean_data_dir(a, root);
        catalog_with(mine, false);
        start(90, fs::path(), [&](MainWindow& w) { go_to(w, mine[1], 0); });
        const fs::path gone = fs::path(mine[1]).concat(".gone");
        fs::rename(mine[1], gone, ec);
        const Started s = start(60);
        const fs::path kept = saved_for(key_a).path;   // the photo that would not open stays the last
        fs::rename(gone, mine[1], ec);
        const Started back = start(40);
        check("last_missing", !ec && s.opened && s.photo == mine[2] && s.loaded && s.errors == 0 && s.boxes == 0 && s.says && kept == mine[1] && back.photo == mine[1] &&
                                  back.loaded && !back.says,
              std::format("photo={},loaded={},errors={},boxes={},says={},kept={},back={}", u8(s.photo), s.loaded, s.errors, s.boxes, s.says, u8(kept), u8(back.photo)));
    }
    {   // all_missing
        std::vector<fs::path> gone;
        for (const fs::path& f : mine) {
            gone.push_back(fs::path(f).concat(".gone"));
            fs::rename(f, gone.back(), ec);
        }
        const Started s = start(60);
        for (size_t i = 0; i < mine.size(); ++i) fs::rename(gone[i], mine[i], ec);
        check("all_missing", !ec && s.opened && s.photo.empty() && !s.loaded && s.errors == 1,
              std::format("photo={},loaded={},errors={}", u8(s.photo), s.loaded, s.errors));
    }
    {   // two_catalogs: A's last is the third photo, B's the second; one window switches from A to B
        fs::remove(app_json, ec);
        clean_data_dir(a, root);
        clean_data_dir(b, root);
        catalog_with(mine, false);
        catalog_with(mine, false, b);
        start(90, fs::path(), [&](MainWindow& w) {
            go_to(w, mine[2], 0);
            w.open_catalog(b, false);
            go_to(w, mine[1], 0);
        });
        const Started sa = start(40), sb = start(40, b);
        const Started sa2 = start(40);   // and A again after B
        check("two_catalogs", sa.photo == mine[2] && sb.photo == mine[1] && sa2.photo == mine[2] && sa.loaded && sb.loaded && saved_for(key_a).path == mine[2] &&
                                  saved_for(key_b).path == mine[1],
              std::format("a={},b={},a2={}", u8(sa.photo), u8(sb.photo), u8(sa2.photo)));
    }
    {   // config_json
        const fs::path j = parent / (a.stem().wstring() + L"-last.json");
        AppConfig c;
        c.last_photos[key_a] = {mine[1], 3};
        c.last_photos[key_b] = {fs::path(L"D:\\\uC0AC\uC9C4\\x.ARW"), 0};
        save_app_config(j, c);
        const bool maps = load_app_config(j).last_photos == c.last_photos, round = maps && load_app_config(j) == c;
        {
            std::ofstream out(j, std::ios::binary | std::ios::trunc);
            out << R"({"language":"en"})";
        }
        const bool old_file = load_app_config(j).last_photos.empty();
        {
            std::ofstream out(j, std::ios::binary | std::ios::trunc);
            out << R"({"last_photos":{"ok":{"path":"x.ARW","copy":2},"nocopy":{"path":"y.ARW"},"badcopy":{"path":"z.ARW","copy":-1},"nopath":{"copy":1},"str":"q","empty":{"path":""}}})";
        }
        const auto bad = load_app_config(j).last_photos;
        const bool lenient = bad.size() == 2 && bad.at("ok") == LastPhoto{"x.ARW", 2} && bad.at("nocopy") == LastPhoto{"y.ARW", 0};
        fs::remove(j, ec);
        check("config_json", round && old_file && lenient, std::format("round={},maps={},old={},lenient={}", round, maps, old_file, lenient));
    }
    check("config", config_stamp() == stamp_before && listing(cc0) == cc0_before);
    tidy();
    print_line(line + (all ? " PASS" : " FAIL"), o.report);
    return all ? 0 : 1;
}

}  // namespace otaru::app
