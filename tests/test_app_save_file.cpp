// app_save_file (plan 33 task 0): every file the app saves, saved while another program reads it. A reader that lets go after 100 ms costs a short
// wait and no failure; one that never does gives the error it always gave, the old file whole and no temp file, within the time limit; a read-only
// file, a folder without rights and a missing folder fail at once. Everything is in a QTemporaryDir. --perf prints a flush of 2,000 records.
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#endif

#include <QCoreApplication>
#include <QProcess>
#include <QTemporaryDir>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "app/app_config.hpp"
#include "app/catalog.hpp"
#include "app/collections.hpp"
#include "app/edits.hpp"
#include "app/export_presets.hpp"
#include "app/folder_index.hpp"
#include "app/import_copy.hpp"
#include "app/library_steps.hpp"
#include "app/metadata_store.hpp"
#include "app/presets.hpp"
#include "app/relink.hpp"
#include "app/save_file.hpp"
#include "app/strings.hpp"
#include "tests/check.hpp"
#ifndef _WIN32
#include "tests/held.hpp"
#endif

using namespace otaru;
using namespace otaru::app;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace {

double ms_since(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }

std::string bytes(const fs::path& f) {
    std::ifstream in(f, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}
void spit(const fs::path& f, const std::string& text) { std::ofstream(f, std::ios::binary) << text; }
bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

#ifdef _WIN32   // a reader that keeps a save from replacing its file is Windows' own; a Mac's rename goes past it
constexpr DWORD kQtShare = FILE_SHARE_READ | FILE_SHARE_WRITE, kKindShare = kQtShare | FILE_SHARE_DELETE;   // QFile's sharing; a careful reader's

HANDLE open_reader(const fs::path& f, DWORD share) {
    return CreateFileW(f.c_str(), GENERIC_READ, share, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
}
#endif

size_t temps_beside(const fs::path& file) {   // QSaveFile's "<name>.XXXXXX"
    size_t n = 0;
    const std::wstring front = file.filename().wstring() + L".";
    for (const auto& e : fs::directory_iterator(file.parent_path())) {
        const std::wstring name = e.path().filename().wstring();
        n += name.starts_with(front) && !name.ends_with(L".lock");
    }
    return n;
}

// One kind of file: save(n) writes its n-th content (throws as the app's own call does), right(n) looks at the file.
struct Kind {
    const char* name;
    fs::path file;
    std::string error;   // what a refused save says before the system's own words; empty: it says nothing (the folder index)
    std::function<void(int)> save;
    std::function<bool(int)> right;
    std::function<void()> before = {};   // makes the file a save meets, when the save before took it away (relink.json)
};

// The error of save(n), empty when it threw nothing; ms: how long it took.
std::string try_save(const Kind& k, int n, double& ms) {
    const Clock::time_point t = Clock::now();
    std::string why;
    try {
        k.save(n);
    } catch (const std::exception& e) {
        why = *e.what() ? e.what() : "?";
    }
    ms = ms_since(t);
    return why;
}

PhotoRecord record(const PhotoRef& p, int n) {
    PhotoRecord r;
    r.photo = p;
    r.start.auto_exposure = false;
    RenderSettings s = r.start;
    s.exposure_ev = n / 100.0;
    r.steps.push_back({"exposure_ev", s, false, {}});
    r.position = 1;
    return r;
}

void check_kind(const Kind& k) {
    const auto row = [&](bool ok, const char* what, const std::string& why, double ms) {
        if (!ok) {
            std::cerr << k.name << ": " << what << ": \"" << why << "\", " << ms << " ms" << std::endl;
            ++check_failures();
        }
    };
    const auto before = [&] { if (k.before) k.before(); };
    double ms = 0;
    std::string why = try_save(k, 1, ms);
    row(why.empty() && k.right(1), "the first save", why, ms);
#ifndef _WIN32
    before();
    why = try_save(k, 2, ms);
    row(why.empty() && k.right(2), "the second save, over the first", why, ms);
    row(temps_beside(k.file) == 0, "no temp file", {}, 0);
#else

    int n = 2;
    for (const DWORD share : {kQtShare, kKindShare}) {   // let go after 100 ms
        before();
        const HANDLE h = open_reader(k.file, share);
        row(h != INVALID_HANDLE_VALUE, "the reader opens it", {}, 0);
        std::thread reader([h] {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            CloseHandle(h);
        });
        why = try_save(k, n, ms);
        row(why.empty() && k.right(n), "a reader for 100 ms", why, ms);
        std::printf("%s: reader for 100 ms: saved in %.0f ms\n", k.name, ms);
        reader.join();
        row(temps_beside(k.file) == 0, "no temp file after a reader for 100 ms", {}, 0);
        ++n;
    }

    before();
    const std::string old = bytes(k.file);   // held for good
    const HANDLE h = open_reader(k.file, kQtShare);
    why = try_save(k, n, ms);
    row(k.error.empty() ? why.empty() : why.starts_with(k.error), "held for good: the error of before", why, ms);
    row(ms < 1500, "held for good: the time limit", why, ms);
    std::printf("%s: held for good: %.0f ms, \"%s\"\n", k.name, ms, why.c_str());
    row(bytes(k.file) == old && temps_beside(k.file) == 0, "held for good: the old file, no temp file", why, ms);
    CloseHandle(h);
    why = try_save(k, ++n, ms);
    row(why.empty() && k.right(n), "saved once it is free", why, ms);

    before();
    const std::string kept = bytes(k.file);   // read-only: no wait
    SetFileAttributesW(k.file.c_str(), FILE_ATTRIBUTE_READONLY);
    why = try_save(k, ++n, ms);
    SetFileAttributesW(k.file.c_str(), FILE_ATTRIBUTE_NORMAL);
    if (!k.before) {   // relink.json: the intent is removed before a new one is written, read-only or not
        row(k.error.empty() || !why.empty(), "read-only: refused", why, ms);
        row(bytes(k.file) == kept && temps_beside(k.file) == 0, "read-only: the old file, no temp file", why, ms);
    }
    row(ms < 250, "read-only: at once", why, ms);
    why = try_save(k, ++n, ms);
    row(why.empty() && k.right(n), "saved once it is writable", why, ms);
#endif
}

void test_kinds(const fs::path& root) {
#ifdef _WIN32
    const std::string denied = qt_error_string(ERROR_ACCESS_DENIED).toStdString();
#else
    const std::string denied;   // no save is refused here: the errors are not looked at
#endif
    const fs::path app = root / L"app", photos = root / L"photos";
    fs::create_directories(app);
    fs::create_directories(photos);
    const auto cat = Catalog::open(root / L"Save.otaru", true);
    const fs::path lib = cat->library_dir();
    fs::create_directories(lib);
    const auto at = [](const fs::path& f) { return narrow(f.wstring()); };
    const auto num = [](int n) { return std::to_wstring(n); };
    const auto holds = [](const fs::path& f, std::string part) { return has(bytes(f), part); };

    const fs::path config = app / L"app.json";
    check_kind({"app.json", config, "cannot commit " + at(config),
                [&](int n) {
                    AppConfig c;
                    c.presets_height = 100 + n;
                    save_app_config(config, c);
                },
                [&](int n) { return load_app_config(config).presets_height == 100 + n; }});

    const fs::path catalog_json = cat->dir() / L"catalog.json", photos_json = lib / L"photos.json";
    check_kind({"catalog.json", catalog_json, "cannot write " + at(catalog_json) + ": " + denied,
                [&](int n) { cat->set_recent_folders({L"C:\\otaru-save-test\\F" + num(n) + L"_"}); },
                [&](int n) { return holds(catalog_json, "F" + std::to_string(n) + "_"); }});
    check_kind({"photos.json", photos_json, "cannot write " + at(photos_json) + ": " + denied,
                [&](int n) { cat->add_photos({PhotoRef{L"C:\\otaru-save-test\\P" + num(n) + L".ARW", 1, 1}}); },
                [&](int n) { return holds(photos_json, "P" + std::to_string(n) + ".ARW"); }});
    FilterBook filters;
    check_kind({"filters.json", lib / L"filters.json", "cannot write " + at(lib / L"filters.json") + ": " + denied,
                [&](int n) {
                    filters.lock = n % 2;
                    cat->set_filters(filters);
                },
                [&](int) { return bytes(lib / L"filters.json") == filters.dump() + "\n"; }});
    SortBook view;
    check_kind({"view.json", lib / L"view.json", "cannot write " + at(lib / L"view.json") + ": " + denied,
                [&](int n) {
                    view.remember("source" + std::to_string(n), {SortKey::Time, true});
                    cat->set_view(view);
                },
                [&](int) { return bytes(lib / L"view.json") == view.dump() + "\n"; }});

    // the stores that go back to what they were when the write fails
    CollectionStore collections(cat->collections_file());
    const auto rolled_back = [](const char* name, size_t was, size_t now, bool threw) {
        if (now != was + !threw) std::cerr << name << ": " << was << " -> " << now << (threw ? " after a throw" : "") << std::endl, ++check_failures();
    };
    const auto counted = [&](const char* name, auto&& size, auto&& save) {
        const size_t was = size();
        try {
            save();
        } catch (...) {
            rolled_back(name, was, size(), true);
            throw;
        }
        rolled_back(name, was, size(), false);
    };
    check_kind({"collections.json", cat->collections_file(), "cannot write the collections file: " + denied,
                [&](int n) { counted("collections", [&] { return collections.list().size(); }, [&] { collections.create(L"Col" + num(n) + L"_"); }); },
                [&](int n) { return holds(cat->collections_file(), "Col" + std::to_string(n) + "_"); }});
    PresetStore presets(app / L"presets.json");
    check_kind({"presets.json", app / L"presets.json", "cannot write the presets file: " + denied,
                [&](int n) { counted("presets", [&] { return presets.list().size(); }, [&] { presets.add(L"Pre" + num(n) + L"_", look_mask(), RenderSettings{}); }); },
                [&](int n) { return holds(app / L"presets.json", "Pre" + std::to_string(n) + "_"); }});
    ExportPresetStore exports(app / L"export-presets.json");
    check_kind({"export-presets.json", app / L"export-presets.json", "cannot write the export presets file: " + denied,
                [&](int n) { counted("export presets", [&] { return exports.list().size(); }, [&] { exports.add(L"Exp" + num(n) + L"_", ExportSettings{}); }); },
                [&](int n) { return holds(app / L"export-presets.json", "Exp" + std::to_string(n) + "_"); }});
    MetadataStore metadata(cat->metadata_file());
    check_kind({"metadata.json", cat->metadata_file(), "cannot write the metadata file: " + denied,
                [&](int n) {
                    const fs::path p = L"C:\\otaru-save-test\\M" + num(n) + L".ARW";
                    PhotoMetadata m;
                    m.keywords = {L"Kyoto"};
                    try {
                        metadata.set({{p, m}});
                    } catch (...) {
                        CHECK(metadata.get(p).empty());   // back to what it was
                        throw;
                    }
                },
                [&](int n) { return holds(cat->metadata_file(), "M" + std::to_string(n) + ".ARW") || holds(cat->metadata_file(), "m" + std::to_string(n) + ".arw"); }});

    LibraryJournal journal(lib / L"steps.json");
    check_kind({"steps.json", lib / L"steps.json", at(lib / L"steps.json") + ": " + denied, [&](int) { journal.reserve_id(); },
                [&](int) { return holds(lib / L"steps.json", "\"next_id\":" + std::to_string(journal.next_id())); }});
    const auto grouped = [&](int n) { return PhotoRef{L"C:\\otaru-save-test\\G" + num(n) + L".ARW", 1, 1}; };
    const uint64_t group = journal.add(journal.reserve_id(), "meta", {grouped(0)});
    const fs::path group_json = lib / L"steps" / (std::to_wstring(group) + L".json");
    check_kind({"steps\\<id>.json", group_json, at(group_json) + ": " + denied, [&](int n) { journal.rekey({{grouped(n - 1), grouped(n)}}); },
                [&](int n) { return holds(group_json, "G" + std::to_string(n) + ".ARW"); }});

    const fs::path last_import = lib / L"last_import.json";
    check_kind({"last_import.json", last_import, "cannot commit " + at(last_import),
                [&](int n) { write_last_import(last_import, {PhotoRef{L"C:\\otaru-save-test\\I" + num(n) + L".ARW", 1, 1}}); },
                [&](int n) { return holds(last_import, "I" + std::to_string(n) + ".ARW"); }});

    raw::RawHeader header;
    const PhotoRef shot{L"C:\\otaru-save-test\\shard\\S.ARW", 0, 1};
    std::mutex m;
    std::condition_variable cv;
    bool done = false;
    {
        FolderIndex index(lib / L"index", [&](const fs::path&) { return header; });
        index.on_done = [&] {
            const std::lock_guard lk(m);
            done = true;
            cv.notify_all();
        };
        const auto indexed = [&](int n) {
            PhotoRef p = shot;
            p.size = uint64_t(1000 + n);   // another size: read again
            std::unique_lock lk(m);
            done = false;
            lk.unlock();
            index.want({p}, true);
            lk.lock();
            CHECK(cv.wait_for(lk, std::chrono::seconds(60), [&] { return done; }));
        };
        indexed(0);
        fs::path shard;
        for (const auto& e : fs::directory_iterator(lib / L"index")) shard = e.path();
        CHECK(!shard.empty());
        check_kind({"index\\<folder>.json", shard, "", indexed, [&, shard](int n) { return holds(shard, "\"s\":" + std::to_string(1000 + n)); }});
    }

    const PhotoRef edited{L"C:\\otaru-save-test\\E.ARW", 5, 7};
    EditStore edits(cat->edits_dir());
    std::string said;   // on the write thread, read after flush()
    edits.on_error = [&](const std::wstring& why) { said = narrow(why); };
    const fs::path record_json = cat->edits_dir() / (photo_key(edited) + ".json");
    check_kind({"edits\\<key>.json", record_json, "E.ARW: " + at(record_json) + ": " + denied,
                [&](int n) {
                    said.clear();
                    edits.save(record(edited, n));
                    edits.flush();
                    if (!said.empty()) throw std::runtime_error(said);
                },
                [&](int n) {
                    EditStore other(cat->edits_dir());
                    const auto r = other.load(edited);
                    return r && r->steps.size() == 1 && r->steps[0].settings.exposure_ev == n / 100.0;
                }});

    // relink.json: an intent left behind (here an empty one) is finished first; a reader keeps it from being removed, and the new one is written over it
    const auto moved = [&](int n) {
        const fs::path f = photos / (L"R" + num(n) + L".ARW");
        if (!fs::exists(f)) spit(f, "synthetic");
        return photo_ref(f);
    };
    PhotoRef now = moved(0);
    cat->add_photos({now});
    RelinkStores stores{*cat, edits, journal, metadata, collections, lib / L"relink.json", last_import};
    check_kind({"relink.json", stores.intent, "cannot write " + at(stores.intent) + ": " + denied,
                [&](int n) {
                    const PhotoRef to = moved(n);
                    relink_catalog({{now, to}}, stores);
                    now = to;
                },
                [&](int n) { return holds(photos_json, "R" + std::to_string(n) + ".ARW"); },
                [&] { spit(stores.intent, "{\"version\":1,\"pairs\":[]}\n"); }});
}

#ifdef _WIN32
void icacls(const fs::path& p, const QStringList& args) {
    CHECK(QProcess::execute(QStringLiteral("icacls"), QStringList{QString::fromStdWString(p.wstring())} + args + QStringList{QStringLiteral("/q")}) == 0);
}
#endif

// Failures no reader makes: no wait.
void test_at_once(const fs::path& root) {
    const auto row = [](const char* name, const fs::path& file, const std::string& error) {
        double ms = 0;
        const std::string why = try_save({name, file, error, [&](int) { save_app_config(file, AppConfig{}); }, {}}, 0, ms);
        std::printf("%s: %.0f ms, \"%s\"\n", name, ms, why.c_str());
        if (!why.starts_with(error) || ms >= 250) std::cerr << name << ": \"" << why << "\", " << ms << " ms" << std::endl, ++check_failures();
    };
    const fs::path d = root / L"rights", f = d / L"app.json";
    fs::create_directories(d);
    save_app_config(f, AppConfig{});
    const std::string old = bytes(f);

#ifndef _WIN32
    fs::permissions(d, fs::perms::owner_write, fs::perm_options::remove);   // no new file in the folder
    row("a folder without rights", f, "cannot write ");
    fs::permissions(d, fs::perms::owner_write, fs::perm_options::add);
#else
    icacls(d, {QStringLiteral("/deny"), QStringLiteral("*S-1-1-0:(WD)")});   // no new file in the folder
    row("a folder without rights", f, "cannot write ");
    icacls(d, {QStringLiteral("/remove:d"), QStringLiteral("*S-1-1-0")});
    icacls(f, {QStringLiteral("/deny"), QStringLiteral("*S-1-1-0:(D)")});    // a new file, but not over this one
    icacls(d, {QStringLiteral("/deny"), QStringLiteral("*S-1-1-0:(DC)")});
    row("a file without rights", f, "cannot commit ");
    icacls(d, {QStringLiteral("/remove:d"), QStringLiteral("*S-1-1-0")});
    icacls(f, {QStringLiteral("/remove:d"), QStringLiteral("*S-1-1-0")});
#endif
    CHECK(bytes(f) == old);
    CHECK(temps_beside(f) == 0);

    spit(root / L"a-file", "x");   // the folder cannot be made
    row("no folder", root / L"a-file" / L"app.json", "cannot ");
}

// Saved 2,000 times while a thread opens, reads and closes it all the time: never half a file, and no failure before the save's patience is over. The
// file is hardly ever free here, so on a busy PC a save may, rarely, wait in vain (seen: 1 of 16,000).
void test_shallow_json() {
    const auto nested = [](size_t n) { return std::string(n, '[') + std::string(n, ']'); };
    CHECK(shallow_json(nested(64)) == nested(64));
    CHECK(shallow_json(nested(65)).empty());
    std::string wide = "[";
    for (int i = 0; i < 200; ++i) wide += "{},[],";
    wide += "0]";
    CHECK(shallow_json(wide) == wide);   // many, but not deep
    const std::string quoted = R"({"a":")" + std::string(100, '[') + R"(\"[[","b\\":1})";
    CHECK(shallow_json(quoted) == quoted);   // brackets in a name are text
}

#ifdef _WIN32
void test_stress(const fs::path& root) {
    const fs::path f = root / L"stress.json";
    const auto photos = [](int n) {
        std::vector<PhotoRef> v;
        for (int i = 0; i < 100; ++i) v.push_back(PhotoRef{L"C:\\otaru-save-test\\N" + std::to_wstring(n) + L"_" + std::to_wstring(i) + L".ARW", 1, 1});
        return v;
    };
    write_last_import(f, photos(0));
    std::atomic<bool> stop{false};
    std::atomic<size_t> reads{0}, half{0}, refused{0};
    std::thread reader([&] {
        for (size_t i = 0; !stop; ++i) {
            const HANDLE h = open_reader(f, i % 2 ? kQtShare : kKindShare);
            if (h == INVALID_HANDLE_VALUE) {
                ++refused;
                continue;
            }
            std::string text(1 << 16, '\0');
            DWORD got = 0;
            const bool ok = ReadFile(h, text.data(), DWORD(text.size()), &got, nullptr);
            CloseHandle(h);
            text.resize(got);
            // whole: from the first byte to the last, every name of the same save
            const size_t a = text.find("N"), b = text.find("_", a);
            size_t same = 0;
            if (a != std::string::npos && b != std::string::npos) {
                const std::string mark = "\\" + text.substr(a, b - a + 1);
                for (size_t p = text.find(mark); p != std::string::npos; p = text.find(mark, p + 1)) ++same;
            }
            half += !ok || !text.starts_with("{") || !text.ends_with("}\n") || same != 100;
            ++reads;
        }
    });
    size_t failed = 0, early = 0;
    double longest = 0;
    const Clock::time_point t = Clock::now();
    for (int n = 1; n <= 2000; ++n) {
        const Clock::time_point one = Clock::now();
        try {
            write_last_import(f, photos(n));
        } catch (const std::exception&) {
            ++failed;
            early += ms_since(one) < double(kSavePatience.count()) - 16;   // its last wait is not begun when it would end too late
        }
        longest = std::max(longest, ms_since(one));
    }
    const double ms = ms_since(t);
    stop = true;
    reader.join();
    std::printf("stress: 2000 saves in %.0f ms (longest %.0f ms), %zu failed, %zu of them early; %zu reads, %zu half, %zu refused\n", ms, longest, failed, early, reads.load(),
                half.load(), refused.load());
    CHECK(early == 0);
    CHECK(failed <= 2);
    CHECK(half == 0);
    CHECK(reads > 100);
    CHECK(temps_beside(f) == 0);
}
#endif

// read_file while a save renames over the file: it is not there for some ms, with the save's temp file beside it. Waited for; never taken for "no such file".
void test_read(const fs::path& root) {
    const fs::path f = root / L"read.json", temp = root / L"read.json.AbCdEf";
    const std::string text(200'000, 'x');
    std::string why;
#ifndef _WIN32   // a Mac's rename leaves no moment without the file
    spit(f, text);
    {
        const Held alone(f);
        CHECK(!read_file(f, why, {}) && has(why, "cannot be opened: "));
    }
#else
    spit(temp, text);
    std::thread save([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        fs::rename(temp, f);
    });
    CHECK(read_file(f, why) == text && why.empty());
    save.join();
    const HANDLE alone = open_reader(f, 0);
    CHECK(!read_file(f, why, {}) && has(why, "cannot be opened: "));
    CloseHandle(alone);
#endif
    CHECK(read_file(f, why, {}) == text && why.empty());

    const Clock::time_point t = Clock::now();   // no file and no save: said at once
    CHECK(!read_file(root / L"none.json", why) && why.empty());
    CHECK(!read_file(root / L"none" / L"none.json", why) && why.empty());
    CHECK(ms_since(t) < 200);
    spit(temp, "left by a crash");   // waited for as long as the patience, no longer
    fs::remove(f);
    CHECK(!read_file(f, why, std::chrono::milliseconds(50)) && why.empty());
    fs::remove(temp);
}

std::vector<PhotoRef> many(size_t n) {
    std::vector<PhotoRef> v;
    for (size_t i = 0; i < n; ++i) v.push_back(PhotoRef{L"C:\\otaru-save-test\\many\\DSC" + std::to_wstring(i) + L".ARW", 10 + i, 7});
    return v;
}

#ifdef _WIN32
// 500 records, every one held for good: the waits of one flush are bounded together, and the ones after it do not start anew.
void test_flush_bound(const fs::path& root) {
    constexpr size_t kHeld = 500;
    const std::vector<PhotoRef> photos = many(kHeld);
    EditStore edits(root / L"held");
    for (const PhotoRef& p : photos) edits.save(record(p, 1));
    edits.flush();
    std::vector<HANDLE> held;
    for (const PhotoRef& p : photos) held.push_back(open_reader(root / L"held" / (photo_key(p) + ".json"), kQtShare));
    CHECK(std::ranges::count(held, INVALID_HANDLE_VALUE) == 0);
    std::atomic<size_t> failed{0};
    edits.on_error = [&](const std::wstring&) { ++failed; };
    Clock::time_point t = Clock::now();
    for (const PhotoRef& p : photos) edits.save(record(p, 2));
    edits.flush();   // the few that failed before this call are tried twice
    const double first = ms_since(t);
    const size_t tries = failed;
    t = Clock::now();
    edits.flush();   // all of them again, no waits left: what one plain try each costs
    const double second = ms_since(t);
    std::printf("flush, %zu records held for good: %.0f ms (%zu tries), again %.0f ms\n", kHeld, first, tries, second);
    CHECK(tries >= kHeld);
    CHECK(failed == tries + kHeld);
    CHECK(first < 2 * second + 4000);   // 2 s of waits; waiting for each would be 250 s
    for (const HANDLE h : held) CloseHandle(h);
    edits.flush();   // nothing was lost
    CHECK(failed == tries + kHeld);
    EditStore other(root / L"held");
    size_t right = 0;
    for (const PhotoRef& p : photos) {
        const auto r = other.load(p);
        right += r && r->steps.size() == 1 && r->steps[0].settings.exposure_ev == 0.02;
    }
    CHECK(right == kHeld);
}

// The other two that write many files in one go: eight group files, eight index shards, every one held for good: one wait, not eight.
void test_many_files_bound(const fs::path& root) {
    const fs::path lib = root / L"held-library";
    fs::create_directories(lib);
    const std::vector<PhotoRef> photos = many(16);
    const auto hold_all = [](const fs::path& dir) {
        std::vector<HANDLE> v;
        for (const auto& e : fs::directory_iterator(dir)) v.push_back(open_reader(e.path(), kQtShare));
        CHECK(v.size() == 8);
        return v;
    };
    LibraryJournal journal(lib / L"steps.json");
    for (int i = 0; i < 8; ++i) journal.add(journal.reserve_id(), "meta", {photos[0]});
    std::vector<HANDLE> held = hold_all(lib / L"steps");
    double ms = 0;
    const std::string why = try_save({"journal", {}, {}, [&](int) { journal.rekey({{photos[0], photos[1]}}); }, {}}, 0, ms);
    std::printf("journal, 8 group files held for good: %.0f ms\n", ms);
    CHECK(!why.empty());
    CHECK(ms < 1500);
    for (const HANDLE h : held) CloseHandle(h);
    CHECK(try_save({"journal", {}, {}, [&](int) { journal.rekey({{photos[0], photos[1]}}); }, {}}, 0, ms).empty());   // what the memory held is written

    const auto in_folders = [&](uint64_t size) {
        std::vector<PhotoRef> v;
        for (int i = 0; i < 8; ++i) v.push_back(PhotoRef{L"C:\\otaru-save-test\\shard" + std::to_wstring(i) + L"\\S.ARW", size, 1});
        return v;
    };
    const auto reader = [](const fs::path&) { return raw::RawHeader{}; };
    {
        FolderIndex index(lib / L"index", reader);
        index.want(in_folders(1), true);
        while (index.busy()) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    held = hold_all(lib / L"index");
    const Clock::time_point t = Clock::now();
    {
        FolderIndex index(lib / L"index", reader);
        index.want(in_folders(2), true);
        while (index.busy()) std::this_thread::sleep_for(std::chrono::milliseconds(2));   // every shard is dirty
    }   // the close: the reader threads' flush, then its own
    ms = ms_since(t);
    std::printf("index, 8 shards held for good: closed in %.0f ms\n", ms);
    CHECK(ms > 400 && ms < 2500);   // two flushes; a wait for each shard would be 8 s
    for (const HANDLE h : held) CloseHandle(h);
}
#endif

void perf(const fs::path& root) {
    const std::vector<PhotoRef> photos = many(2000);
    EditStore edits(root / L"perf");
    std::vector<double> ms;
    for (int n = 1; n <= 9; ++n) {
        const Clock::time_point t = Clock::now();
        for (const PhotoRef& p : photos) edits.save(record(p, n));
        edits.flush();
        ms.push_back(ms_since(t));
        std::printf("perf: flush %d of 2000 records: %.0f ms\n", n, ms.back());
    }
    std::sort(ms.begin(), ms.end());
    std::printf("perf: flush_2000_ms median=%.0f min=%.0f max=%.0f\n", ms[4], ms.front(), ms.back());
}

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    if (!tmp.isValid()) return check_result();
    const fs::path root = normal_path(fs::path(tmp.path().toStdWString()));
    if (argc > 1 && std::string(argv[1]) == "--perf") {
        perf(root);
        return check_result();
    }
    test_kinds(root);
    test_at_once(root);
    test_read(root);
    test_shallow_json();
#ifdef _WIN32
    test_stress(root);
    test_flush_bound(root);
    test_many_files_bound(root);
#endif
    return check_result();
}
