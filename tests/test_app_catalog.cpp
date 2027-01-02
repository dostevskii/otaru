// app_catalog: the catalog folder (plan 9 task 6b, P9-R26): its path rules, making and opening it, the lock (a second
// open, a stale lock left by a process that ended), refusals that change nothing (missing, a missing drive, not a
// catalog, unreadable, newer), the output gamut key (P10-R2) and catalog.json's atomic write. No window.
// argv[1]: a scratch folder under the build tree; the test makes everything there and deletes it by exact name
// (catalogs through clean_data_dir), never recursively. "--leave-lock <dir>": Catalog::open(dir, false), then
// std::_Exit(0) with the lock file left behind, as an OTARU that crashed (the stale check runs this exe so).
#include <QDir>
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QString>
#include <QStringList>

#include <algorithm>
#include <map>
#include <random>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

#include "app/catalog.hpp"
#include "app/film_store.hpp"
#include "app/collections.hpp"
#include "app/data_guard.hpp"
#include "app/library.hpp"
#include "engine/paths.hpp"
#include "tests/check.hpp"
#include "tests/os.hpp"

using namespace otaru::app;
using otaru::OutputGamut;
namespace fs = std::filesystem;

namespace {

QString qpath(const fs::path& p) { return QString::fromStdWString(p.wstring()); }

std::string bytes(const fs::path& f) {
    std::ifstream in(f, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void write(const fs::path& f, const std::string& text) { std::ofstream(f, std::ios::binary) << text; }

QJsonObject json_of(const fs::path& catalog) {
    return QJsonDocument::fromJson(QByteArray::fromStdString(bytes(catalog / L"catalog.json"))).object();
}

std::unique_ptr<Catalog> open_or_null(const fs::path& dir, bool create) {
    try {
        return Catalog::open(dir, create);
    } catch (const CatalogError&) {
        return nullptr;
    }
}

std::optional<CatalogFault> read_only_fault_of(const fs::path& dir) {
    try {
        Catalog::open_read_only(dir);
        return std::nullopt;
    } catch (const CatalogError& e) {
        return e.fault;
    }
}

// The fault Catalog::open throws; nullopt when it opens (let go again at once). Without create, open_read_only answers the same (plan 33 task 1), but
// for a lock held elsewhere.
std::optional<CatalogFault> fault_of(const fs::path& dir, bool create) {
    std::optional<CatalogFault> fault;
    try {
        Catalog::open(dir, create);
    } catch (const CatalogError& e) {
        fault = e.fault;
    }
    if (!create) CHECK(read_only_fault_of(dir) == (fault == CatalogFault::Locked ? std::nullopt : fault));
    return fault;
}

std::vector<std::wstring> names_in(const fs::path& dir) {   // sorted
    std::vector<std::wstring> v;
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
        v.push_back(it->path().filename().wstring());
    std::sort(v.begin(), v.end());
    return v;
}

// A catalog that should have opened: a failed CHECK when it did not; true when it did
#define CHECK_OPENED(c) [&] { CHECK(c != nullptr); return c != nullptr; }()

#ifdef _WIN32
fs::path free_drive() {   // a drive letter with no drive behind it; empty when every one is taken
    for (wchar_t l = L'Z'; l >= L'D'; --l) {
        std::error_code ec;
        const fs::path root = std::wstring{l, L':', L'\\'};
        if (!fs::exists(root, ec)) return root;
    }
    return {};
}
#endif

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    const QStringList args = QCoreApplication::arguments();
    if (args.size() == 3 && args[1] == QStringLiteral("--leave-lock")) {
        const std::unique_ptr<Catalog> c = open_or_null(fs::path(args[2].toStdWString()), false);
        std::fflush(stdout);
        std::_Exit(c ? 0 : 1);   // no destructor: the lock file stays, its process gone
    }
    if (args.size() < 2) {
        std::fprintf(stderr, "usage: test_app_catalog <scratch folder under the build tree>\n");
        return 2;
    }
    const fs::path t = normal_path(fs::path(args[1].toStdWString())), root = build_root();
    CHECK(data_dir_refusal(t, root, {}).empty());   // ours to clean
    const fs::path a = t / L"A.otaru", none = t / L"none.otaru", e = t / L"e.otaru", plain = t / L"plain",
                   y = t / L"y.otaru", n = t / L"N.otaru", n2 = t / L"N2.otaru", file_named = t / L"f.otaru",
                   korean = t / L"여행 사진.otaru", gone = t / L"gone", g_missing = t / L"G1.otaru",
                   g_set = t / L"G2.otaru", g_unknown = t / L"G3.otaru", ae_flag = t / L"AE.otaru",
                   flt = t / L"FLT.otaru", flt_copy = t / L"FLT2.otaru", col = t / L"COL.otaru", col_copy = t / L"COL2.otaru",
                   col_copy2 = t / L"COL3.otaru", vw = t / L"VW.otaru", vw_copy = t / L"VW2.otaru";
    std::vector<fs::path> catalogs = {a, none, e, plain, y, n, n2, korean, g_missing, g_set, g_unknown, ae_flag, flt, flt_copy, col, col_copy, col_copy2, vw, vw_copy};
    for (int i = 1; i <= 9; ++i) catalogs.push_back(t / (L"u" + std::to_wstring(i) + L".otaru"));
    const auto tidy = [&] {
        std::error_code ec;
        fs::remove(y / L"note.txt", ec);
        fs::remove(file_named, ec);
        for (const fs::path& c : catalogs) clean_data_dir(c, root);
        fs::remove(gone, ec);   // never made, unless a break makes it (empty then)
        fs::remove(t, ec);      // only when empty
    };
    tidy();   // a run that stopped half-way
    fs::create_directories(t);

    // Paths
    CHECK(otaru::wide(default_catalog_path(here(L"C:\\Users\\x\\Documents"))) ==
          here(L"C:\\Users\\x\\Documents\\OTARU\\OTARU_Catalog.otaru"));
    CHECK(default_catalog_path({}).empty());
    // The owner's rule (2026-11-19): a catalog name the app picks itself is English only, '_' for spaces
    const std::wstring default_name = default_catalog_path(here(L"C:\\D")).filename().wstring();
    CHECK(!default_name.empty() && std::all_of(default_name.begin(), default_name.end(), [](wchar_t ch) {
        return ch > L' ' && ch < 0x7F;
    }));
    CHECK(otaru::wide(catalog_path_from(here(L"c:/x/Trip"))) == here(L"C:\\x\\Trip.otaru"));
    CHECK(otaru::wide(catalog_path_from(here(L"C:\\x\\a.OTARU"))) == here(L"C:\\x\\a.OTARU"));
    CHECK(otaru::wide(catalog_path_from(here(L"C:\\x\\여행 사진"))) == here(L"C:\\x\\여행 사진.otaru"));   // typed: kept as typed
    CHECK(is_catalog_name(here(L"C:\\x\\a.otaru")) && !is_catalog_name(here(L"C:\\x\\a.otaru.bak")) &&
          !is_catalog_name(here(L"C:\\x\\otaru")));

    // new: made with its catalog.json and its lock; edits\ and previews\ not yet
    const fs::path p = here(L"D:\\사진\\여행 1"), q = here(L"C:\\a & b");
    CHECK(!fs::exists(a));
    if (const std::unique_ptr<Catalog> c = open_or_null(a, true); CHECK_OPENED(c)) {
        CHECK(json_of(a) == QJsonObject({{"version", 2}, {"name", "A"}, {"recent_folders", QJsonArray()}}));
        CHECK(c->name() == L"A" && c->dir() == a && c->recent_folders().empty() &&
              c->output_gamut() == OutputGamut::Oklch);   // no "output_gamut" written (P10-R2)
        CHECK(c->edits_dir() == a / L"edits" && c->previews_dir() == a / L"previews");
        CHECK(!fs::exists(c->edits_dir()) && !fs::exists(c->previews_dir()) && fs::exists(a / L"catalog.lock"));
        CHECK(c->created());
    }
    // reopen: let go, no lock file; the same values; recent folders kept across opens (UTF-8 both ways)
    CHECK(!fs::exists(a / L"catalog.lock"));
    if (const std::unique_ptr<Catalog> c = open_or_null(a, false); CHECK_OPENED(c)) {
        CHECK(c->name() == L"A" && c->recent_folders().empty());
        c->set_recent_folders({p, q});
    }
    if (const std::unique_ptr<Catalog> c = open_or_null(a, true); CHECK_OPENED(c))   // a catalog: create opens it
        CHECK(c->recent_folders() == std::vector<fs::path>({p, q}) && !c->created());
    // A name the user typed, Korean with a space: the folder and catalog.json's name as typed (UTF-8)
    if (const std::unique_ptr<Catalog> c = open_or_null(korean, true); CHECK_OPENED(c))
        CHECK(c->name() == L"여행 사진" && json_of(korean)["name"] == QStringLiteral("여행 사진"));
    // keys: a key this OTARU does not know is written back as it was
    {
        QJsonObject o = json_of(a);
        o["future"] = QJsonObject({{"x", 1}});
        write(a / L"catalog.json", QJsonDocument(o).toJson().toStdString());
        if (const std::unique_ptr<Catalog> c = open_or_null(a, false); c) c->set_recent_folders({p});
        const QJsonObject after = json_of(a);
        CHECK(after["future"] == QJsonObject({{"x", 1}}) && after["recent_folders"] == QJsonArray({qpath(p)}) &&
              after["version"] == 2 && after["name"] == QStringLiteral("A"));
    }
    // locked: a second open while one holds it (another OTARU window) changes nothing; let go, it opens
    {
        const std::unique_ptr<Catalog> held = open_or_null(a, false);
        const std::string before = bytes(a / L"catalog.json");
        CHECK(held && fault_of(a, false) == CatalogFault::Locked && fault_of(a, true) == CatalogFault::Locked);
        CHECK(fs::exists(a / L"catalog.lock") && bytes(a / L"catalog.json") == before);
    }
    CHECK(!fault_of(a, false));
    // stale: the lock of a process that ended (an OTARU that crashed) is taken over
    CHECK(QProcess::execute(QCoreApplication::applicationFilePath(), {QStringLiteral("--leave-lock"), qpath(a)}) == 0);
    CHECK(fs::exists(a / L"catalog.lock"));
    CHECK(!fault_of(a, false));
    CHECK(!fs::exists(a / L"catalog.lock"));

    // missing: nothing made; an empty folder stays as it is
    CHECK(fault_of(none, false) == CatalogFault::Missing && !fs::exists(none));
    // its folder gone too (a catalog's parent deleted): nothing made on the way
    CHECK(fault_of(gone / L"x.otaru", false) == CatalogFault::Missing && !fs::exists(gone));
    fs::create_directories(e);
    CHECK(fault_of(e, false) == CatalogFault::Missing && names_in(e).empty());
    // a catalog on a drive that is not there (an external drive unplugged): missing, made or not
#ifdef _WIN32
    if (const fs::path drive = free_drive(); !drive.empty())
        CHECK(fault_of(drive / L"x.otaru", false) == CatalogFault::Missing &&
              fault_of(drive / L"x.otaru", true) == CatalogFault::Missing);
    else
        std::fprintf(stderr, "app_catalog: every drive letter is taken; the missing drive is not checked\n");
#endif

    // not_cat: a name without .otaru is not made; a folder holding something else is neither written nor emptied
    CHECK(fault_of(plain, true) == CatalogFault::NotCatalog && !fs::exists(plain));
    fs::create_directories(y);
    write(y / L"note.txt", "a note\n");
    CHECK(fault_of(y, true) == CatalogFault::NotCatalog && names_in(y) == std::vector<std::wstring>{L"note.txt"});
    CHECK(fault_of(y, false) == CatalogFault::Missing && names_in(y) == std::vector<std::wstring>{L"note.txt"});
    write(file_named, "not a folder\n");
    CHECK(fault_of(file_named, true) == CatalogFault::NotCatalog && bytes(file_named) == "not a folder\n");

    // unreadable: catalog.json not a JSON object, its version not a whole number >= 1, a key of the wrong type; opened
    // or made, nothing changes and no lock is left
    const char* bad[] = {"this is not json {",
                         "[]",
                         R"({"version":"1"})",
                         R"({"version":0})",
                         R"({"version":1,"recent_folders":[1]})",
                         R"({"version":1.0})",
                         R"({"version":1,"name":5})",
                         R"({"version":1,"recent_folders":"C:\\a"})",
                         R"({"version":1,"output_gamut":5})"};   // gamut_bad (P10-R2): not a string
    for (int i = 0; i < 9; ++i) {
        const fs::path u = t / (L"u" + std::to_wstring(i + 1) + L".otaru");
        fs::create_directories(u);
        write(u / L"catalog.json", bad[i]);
        const bool both =
            fault_of(u, false) == CatalogFault::Unreadable && fault_of(u, true) == CatalogFault::Unreadable;
        const bool kept =
            bytes(u / L"catalog.json") == bad[i] && names_in(u) == std::vector<std::wstring>{L"catalog.json"};
        if (!both || !kept) std::fprintf(stderr, "app_catalog: unreadable case %d: %s\n", i + 1, bad[i]);
        CHECK(both && kept);
    }
    // newer: made by a newer OTARU (its keys may mean other things): nothing changes
    fs::create_directories(n);
    write(n / L"catalog.json", R"({"version":3,"name":"N"})");
    CHECK(fault_of(n, false) == CatalogFault::Newer && fault_of(n, true) == CatalogFault::Newer);
    CHECK(bytes(n / L"catalog.json") == R"({"version":3,"name":"N"})" &&
          names_in(n) == std::vector<std::wstring>{L"catalog.json"});
    fs::create_directories(n2);
    write(n2 / L"catalog.json", R"({"version":3,"name":5})");
    CHECK(fault_of(n2, false) == CatalogFault::Newer);

    // The output gamut (P10-R2, Review Focus 7). gamut_missing: a plan 9 catalog.json (no key) opens as Oklch; opening
    // writes nothing
    const std::string plan9 = R"({"version":1,"name":"G1","recent_folders":["C:\\a"]})";
    fs::create_directories(g_missing);
    write(g_missing / L"catalog.json", plan9);
    if (const std::unique_ptr<Catalog> c = open_or_null(g_missing, false); CHECK_OPENED(c))
        CHECK(c->output_gamut() == OutputGamut::Oklch);
    CHECK(bytes(g_missing / L"catalog.json") == plan9);
    // edited_with_ae (spec 6 item 76): off at first and not written; set_edited_with_ae writes it at once, the other keys
    // as they were; the next open reads it; a key that is not true/false is Unreadable
    fs::create_directories(ae_flag);
    write(ae_flag / L"catalog.json", R"({"version":2,"name":"AE","recent_folders":[],"notes":"keep"})");
    if (const std::unique_ptr<Catalog> c = open_or_null(ae_flag, false); CHECK_OPENED(c)) {
        CHECK(!c->edited_with_ae());
        c->set_edited_with_ae();
        const QJsonObject j = json_of(ae_flag);
        CHECK(c->edited_with_ae() && j["edited_with_ae"] == true && j["notes"] == QStringLiteral("keep") && j.size() == 5);
    }
    if (const std::unique_ptr<Catalog> c = open_or_null(ae_flag, false); CHECK_OPENED(c)) CHECK(c->edited_with_ae());
    write(ae_flag / L"catalog.json", R"({"version":2,"edited_with_ae":"yes"})");
    CHECK(fault_of(ae_flag, false) == CatalogFault::Unreadable);
    // gamut_set: written at once, version 2 (a version 1 file upgrades on a write), the other keys (an unknown one too) as they were; the next open reads it;
    // a later recent-folders write keeps it
    fs::create_directories(g_set);
    write(g_set / L"catalog.json", R"({"version":1,"name":"G2","recent_folders":["C:\\a"],"notes":"keep"})");
    if (const std::unique_ptr<Catalog> c = open_or_null(g_set, false); CHECK_OPENED(c)) {
        c->set_output_gamut(OutputGamut::Cam16Classic);
        const QJsonObject j = json_of(g_set);
        CHECK(c->output_gamut() == OutputGamut::Cam16Classic && j.size() == 5);
        CHECK(j["output_gamut"] == QStringLiteral("cam16_classic") && j["version"] == 2 &&
              j["name"] == QStringLiteral("G2") && j["recent_folders"] == QJsonArray({QStringLiteral("C:\\a")}) &&
              j["notes"] == QStringLiteral("keep"));
        c->set_recent_folders({q});
        CHECK(json_of(g_set)["output_gamut"] == QStringLiteral("cam16_classic"));
    }
    if (const std::unique_ptr<Catalog> c = open_or_null(g_set, false); CHECK_OPENED(c)) {
        CHECK(c->output_gamut() == OutputGamut::Cam16Classic);
        c->set_output_gamut(OutputGamut::Oklch);   // back: the key says oklch (it stays)
        CHECK(c->output_gamut() == OutputGamut::Oklch && json_of(g_set)["output_gamut"] == QStringLiteral("oklch"));
        // A write that cannot replace catalog.json: runtime_error, the memory value changed, the file as it was
        const std::string before = bytes(g_set / L"catalog.json");
        bool threw = false;
        {
            const NoReplace hold(g_set / L"catalog.json");
            try {
                c->set_output_gamut(OutputGamut::Cam16Classic);
            } catch (const std::runtime_error&) {
                threw = true;
            }
        }
        CHECK(threw && c->output_gamut() == OutputGamut::Cam16Classic && bytes(g_set / L"catalog.json") == before);
    }
    // gamut_unknown: a string this OTARU does not know (a newer OTARU's) is Oklch; the file left as read, the string
    // kept by a later write
    const std::string newer_gamut = R"({"version":1,"name":"G3","output_gamut":"jzazbz"})";
    fs::create_directories(g_unknown);
    write(g_unknown / L"catalog.json", newer_gamut);
    if (const std::unique_ptr<Catalog> c = open_or_null(g_unknown, false); CHECK_OPENED(c)) {
        CHECK(c->output_gamut() == OutputGamut::Oklch && bytes(g_unknown / L"catalog.json") == newer_gamut);
        c->set_recent_folders({p});
        CHECK(json_of(g_unknown)["output_gamut"] == QStringLiteral("jzazbz"));
    }

    // Crash safety. A write cut short leaves QSaveFile's temp file beside catalog.json, never a half catalog.json:
    // the catalog opens as it was.
    write(a / L"catalog.json.AbC123", "{\"version\":1,\"na");
    if (const std::unique_ptr<Catalog> c = open_or_null(a, false); CHECK_OPENED(c))
        CHECK(c->recent_folders() == std::vector<fs::path>{p});
    // A write that cannot replace catalog.json (another program holds it open without delete sharing): runtime_error,
    // the memory value changed, the file as it was, no temp file left.
    if (const std::unique_ptr<Catalog> c = open_or_null(a, false); CHECK_OPENED(c)) {
        const std::string before = bytes(a / L"catalog.json");
        bool threw = false;
        {
            const NoReplace hold(a / L"catalog.json");
            try {
                c->set_recent_folders({q});
            } catch (const std::runtime_error&) {
                threw = true;
            }
        }
        CHECK(threw && c->recent_folders() == std::vector<fs::path>{q} && bytes(a / L"catalog.json") == before);
        CHECK(names_in(a) == std::vector<std::wstring>({L"catalog.json", L"catalog.json.AbC123", L"catalog.lock"}));
    }

    // ---- plan 14 task 1: catalog version 2 (P14-R5, P14-R6) ----
    const auto ref = [](const std::wstring& path, uint64_t size, int64_t m) { return PhotoRef{here(path), size, m}; };
    const auto wipe = [&](const fs::path& c) {   // a test folder under the scratch folder: gone, recursively, by name
        std::error_code ec;
        if (!fs::exists(c, ec) || !data_dir_refusal(c, root, {}).empty()) return;
        fs::remove_all(c, ec);
    };
    const auto snapshot = [](const fs::path& dir) {   // every entry below dir: relative path -> bytes
        std::map<std::wstring, std::string> m;
        for (const auto& en : fs::recursive_directory_iterator(dir))
            m[fs::relative(en.path(), dir).wstring()] = en.is_regular_file() ? bytes(en.path()) : std::string("<dir>");
        return m;
    };
    const fs::path v1 = t / L"v1.otaru", v1b = t / L"v1b.otaru", v3 = t / L"v3.otaru", v0 = t / L"v0.otaru",
                   v25 = t / L"v25.otaru", ph = t / L"ph.otaru", pb = t / L"pb.otaru", src = t / L"src.otaru",
                   sa = t / L"sa new.otaru", sa_bad = t / L"sa_bad", sa_file = t / L"sa_file",
                   sa_cl = t / L"sa_cl.otaru", sa_half = t / L"sa_half.otaru", vc = t / L"vc.otaru",
                   ro = t / L"ro.otaru", ro_copy = t / L"ro_copy.otaru";
    const std::vector<fs::path> extras = {v1, v1b, v3, v0, v25, ph, pb, src, sa, sa_bad, sa_file, sa_cl, sa_half, vc, ro, ro_copy};
    // Plan 14c task 3 (P14c-R5): collections.json lives in the catalog folder: an open writes nothing, catalog.json does not name it, Save As copies it
    // (bytes equal) and makes none when there is none.
    {
        std::string cj;
        {
            const std::unique_ptr<Catalog> c = Catalog::open(col, true);
            CHECK(c->collections_file() == col / L"collections.json" && !fs::exists(c->collections_file()));   // opening wrote nothing
            cj = bytes(col / L"catalog.json");
            c->save_as(col_copy);
            CHECK(!fs::exists(col_copy / L"collections.json"));   // none: none made
            CollectionStore store(c->collections_file());
            store.create(L"Tokyo", {fs::path(L"C:\\a\\1.ARW")});
        }
        CHECK(fs::exists(col / L"collections.json") && bytes(col / L"catalog.json") == cj);   // catalog.json is as it was: no reference
        CHECK(cj.find("collections") == std::string::npos);
        const std::string kept = bytes(col / L"collections.json");
        if (const std::unique_ptr<Catalog> c = open_or_null(col, false); CHECK_OPENED(c)) {
            CHECK(bytes(col / L"collections.json") == kept);   // an open writes nothing
            fs::create_directories(c->library_dir());   // plan 25 task 1: metadata.json is in library\, which save_as copies
            write(c->metadata_file(), "{\"version\":1,\"photos\":{\"C:\\\\a\\\\1.ARW\":{\"title\":\"T\"}}}\n");
            c->save_as(col_copy2);
            CHECK(bytes(col_copy2 / L"collections.json") == kept);
            CHECK(c->metadata_file() == col / L"library" / L"metadata.json" && bytes(col_copy2 / L"library" / L"metadata.json") == bytes(c->metadata_file()));
        }
        if (const std::unique_ptr<Catalog> d = open_or_null(col_copy2, false); CHECK_OPENED(d)) {
            const CollectionStore copy(d->collections_file());
            CHECK(copy.list().size() == 1 && copy.list()[0].name == L"Tokyo" && copy.list()[0].photos.size() == 1);
        }
    }
    for (const fs::path& x : extras) wipe(x);

    // v1_opens_unchanged: a hand-made version 1 catalog.json opens, no photos, nothing written
    const std::string v1_text =
        R"({"version":1,"name":"v1","recent_folders":["C:\\a"],"output_gamut":"cam16_classic","future":{"x":1}})";
    fs::create_directories(v1);
    write(v1 / L"catalog.json", v1_text);
    if (const std::unique_ptr<Catalog> c = open_or_null(v1, false); CHECK_OPENED(c)) {
        CHECK(c->photos().empty() && c->library_dir() == v1 / L"library" && kCatalogVersion == 2);
        CHECK(c->output_gamut() == OutputGamut::Cam16Classic && c->recent_folders().size() == 1);
    }
    CHECK(bytes(v1 / L"catalog.json") == v1_text && names_in(v1) == std::vector<std::wstring>{L"catalog.json"});
    // v1_upgrades_on_write: add_photos writes version 2 first, the keys as read, then library\photos.json
    if (const std::unique_ptr<Catalog> c = open_or_null(v1, false); CHECK_OPENED(c)) {
        CHECK(c->add_photos({ref(L"C:\\p\\IMG_1.ARW", 10, 5)}) == 1);
        const QJsonObject j = json_of(v1);
        CHECK(j["version"] == 2 && j["name"] == QStringLiteral("v1") && j["recent_folders"] == QJsonArray({"C:\\a"}) &&
              j["output_gamut"] == QStringLiteral("cam16_classic") && j["future"] == QJsonObject({{"x", 1}}) &&
              j.size() == 5);
        CHECK(fs::exists(v1 / L"library" / L"photos.json"));
    }
    // ... and set_recent_folders alone on another version 1 catalog also writes version 2
    fs::create_directories(v1b);
    write(v1b / L"catalog.json", R"({"version":1,"name":"v1b"})");
    if (const std::unique_ptr<Catalog> c = open_or_null(v1b, false); CHECK_OPENED(c)) c->set_recent_folders({p});
    CHECK(json_of(v1b)["version"] == 2 && !fs::exists(v1b / L"library"));
    // cache_link: a previews folder, or one in it, that is a junction: no disk cache there; the folder behind it is not touched
    if (const std::unique_ptr<Catalog> c = open_or_null(v1b, false); CHECK_OPENED(c)) {
        const fs::path all = c->previews_dir(), other = t / L"other";
        const auto link = [](const fs::path& from, const fs::path& to) {
            const auto native = [](const fs::path& f) { return QDir::toNativeSeparators(QString::fromStdWString(f.wstring())); };
#ifdef _WIN32
            return QProcess::execute(QStringLiteral("cmd.exe"), {QStringLiteral("/c"), QStringLiteral("mklink"), QStringLiteral("/J"), native(from), native(to)}) == 0;
#else
            return QFile::link(native(to), native(from));   // a symbolic link, the Mac's junction
#endif
        };
        fs::create_directories(other / L"film");
        write(other / L"mine.jpg", "x");
        CHECK(c->cache_dir() == all && c->cache_dir(L"film") == all / L"film");
        CHECK(link(all, other));
        CHECK(c->cache_dir().empty() && c->cache_dir(L"film").empty());
        CHECK(prune_cache(all, false, 0, ".jpg") == 0 && fs::exists(other / L"mine.jpg"));
        fs::remove(all);
        fs::create_directories(all);
        CHECK(link(all / L"film", other));
        CHECK(c->cache_dir() == all && c->cache_dir(L"film").empty());
        fs::remove(all / L"film");
        fs::remove(all);
        CHECK(fs::exists(other / L"mine.jpg"));
        fs::remove(other / L"mine.jpg");
        fs::remove(other / L"film");
        fs::remove(other);
    }
    // too_deep: a value nested past any use is Unreadable, not a stack overflow (its copy and its text recurse)
    {
        const fs::path deep = t / L"deep.otaru";
        fs::create_directories(deep);
        write(deep / L"catalog.json", R"({"version":1,"name":"d","x":)" + std::string(300000, '[') + std::string(300000, ']') + "}");
        CHECK(fault_of(deep, false) == CatalogFault::Unreadable && fault_of(deep, true) == CatalogFault::Unreadable);
        fs::remove(deep / L"catalog.json");
        fs::remove(deep);
    }
    // v3_newer: version 3 is not opened and nothing changes; version 0 and 2.5 are Unreadable
    const std::pair<const fs::path*, const char*> vs[] = {{&v3, R"({"version":3,"name":"v3"})"},
                                                         {&v0, R"({"version":0,"name":"v0"})"},
                                                         {&v25, R"({"version":2.5,"name":"v25"})"}};
    for (const auto& [dir, text] : vs) {
        fs::create_directories(*dir);
        write(*dir / L"catalog.json", text);
        const CatalogFault want = dir == &v3 ? CatalogFault::Newer : CatalogFault::Unreadable;
        CHECK(fault_of(*dir, false) == want && fault_of(*dir, true) == want);
        CHECK(bytes(*dir / L"catalog.json") == text && names_in(*dir) == std::vector<std::wstring>{L"catalog.json"});
    }
    // photos_roundtrip: 20,000 refs in 300 folders (Korean, a space) added in shuffled batches -> the P14-R5 order
    // (folder natural, then name natural: folder 2 before folder 10, IMG_2 before IMG_10); reopen -> equal
    {
        std::vector<PhotoRef> want;
        for (int i = 1; i <= 300; ++i)
            for (int k = 1; k <= 66 + (i <= 200 ? 1 : 0); ++k)
                want.push_back(ref(L"D:\\사진\\여행 " + std::to_wstring(i) + L"\\IMG_" + std::to_wstring(k) + L".ARW",
                                   uint64_t(1000 * i + k), int64_t(i) * 100000 + k));
        CHECK(want.size() == 20000);
        std::vector<PhotoRef> shuffled = want;
        std::mt19937 rng(14);
        std::shuffle(shuffled.begin(), shuffled.end(), rng);
        fs::create_directories(ph);
        if (const std::unique_ptr<Catalog> c = Catalog::open(ph, true); CHECK_OPENED(c)) {
            CHECK(c->photos().empty());   // a missing photos.json = empty
            size_t added = 0;
            for (size_t i = 0; i < shuffled.size(); i += 2500)
                added += c->add_photos({shuffled.begin() + i, shuffled.begin() + std::min(i + 2500, shuffled.size())});
            CHECK(added == 20000 && c->photos() == want);
        }
        // network_places: photos, relink.json and steps.json, each place once whatever the case; text that is no path and a broken file add none
        if (const std::unique_ptr<Catalog> c = open_or_null(ph, false); CHECK_OPENED(c)) {
            CHECK(c->network_places().empty());
#ifdef _WIN32   // \\server\share is Windows'
            write(ph / L"library" / L"relink.json", R"({"version":1,"pairs":[{"from":{"p":"D:\\a.jpg"},"to":{"p":"\\\\srv\\one\\a.jpg"}}]})");
            write(ph / L"library" / L"steps.json", R"({"steps":[{"x":[["//SRV/One/b.jpg","C:\\c.jpg"]]},{"\\\\pc\\d\\k.jpg":1}]})");
            CHECK((c->network_places() == std::vector<std::wstring>{L"\\\\srv\\one", L"\\\\pc\\d"}));
            // the journal's group files and any other file of the library folder, the slashes written as escapes too
            fs::create_directories(ph / L"library" / L"steps");
            write(ph / L"library" / L"steps" / L"1.json", R"({"version":1,"id":1,"photos":[{"p":"\u005c\u005cgrp\\s\\a.jpg"},{"p":"D:\\b.jpg"}]})");
            write(ph / L"library" / L"other.json", R"({"at":"\/\/oth\/s\/a.jpg"})");
            CHECK(c->network_places().size() == 4);
            fs::remove(ph / L"library" / L"other.json");
            fs::remove(ph / L"library" / L"steps.json");
            write(ph / L"library" / L"relink.json", "{broken");
            CHECK((c->network_places() == std::vector<std::wstring>{L"\\\\grp\\s"}));
            fs::remove_all(ph / L"library" / L"steps");
            CHECK(c->network_places().empty());
            fs::remove(ph / L"library" / L"relink.json");
#endif
        }
        if (const std::unique_ptr<Catalog> c = open_or_null(ph, false); CHECK_OPENED(c)) {
            CHECK(c->photos() == want);
            // add_twice: the same refs again -> 0 new, nothing written (both files' times and bytes as they were)
            const fs::path pj = ph / L"library" / L"photos.json", cj = ph / L"catalog.json";
            const auto tp = fs::last_write_time(pj), tc = fs::last_write_time(cj);
            const std::string bp = bytes(pj);
            CHECK(c->add_photos({want.begin(), want.begin() + 1000}) == 0 && c->photos() == want);
            CHECK(fs::last_write_time(pj) == tp && fs::last_write_time(cj) == tc && bytes(pj) == bp);
            // list_write_leaves_catalog_json: a list change writes photos.json alone (catalog.json's text is the same)
            fs::last_write_time(cj, tc - std::chrono::hours(1));
            CHECK(c->add_photos({ref(L"D:\\사진\\new.ARW", 1, 1)}) == 1);
            CHECK(fs::last_write_time(cj) == tc - std::chrono::hours(1) && bytes(pj) != bp);
            CHECK(c->remove_listed({ref(L"D:\\사진\\new.ARW", 1, 1)}) == 1 && c->photos() == want);
            CHECK(fs::last_write_time(cj) == tc - std::chrono::hours(1));
            // replace_photo: a path with a new size/time -> only the new value, once; an unknown path -> false
            const PhotoRef old = want[5], now = ref(old.path.wstring(), old.size + 1, old.mtime_ms + 7);
            CHECK(c->replace_photo(old, now));
            CHECK(c->photos().size() == 20000 && c->photos()[5] == now &&
                  std::count_if(c->photos().begin(), c->photos().end(),
                                [&](const PhotoRef& r) { return r.path == old.path; }) == 1);
            CHECK(!c->replace_photo(ref(L"D:\\nowhere\\x.ARW", 1, 1), ref(L"D:\\nowhere\\x.ARW", 2, 2)));
            CHECK(c->photos().size() == 20000);
        }
        if (const std::unique_ptr<Catalog> c = open_or_null(ph, false); CHECK_OPENED(c))
            CHECK(c->photos().size() == 20000 && c->photos()[5].size == want[5].size + 1);   // the replace was written
    }
    // photos_broken: photos.json that is not the shape -> Unreadable, its bytes unchanged, no lock left
    fs::create_directories(pb / L"library");
    write(pb / L"catalog.json", R"({"version":2,"name":"pb"})");
    for (const std::string text : {"[]", "not json {", R"({"version":1,"photos":[{"p":"C:\\a.ARW","m":1}]})",
                                   R"({"version":1,"photos":[{"p":"C:\\a.ARW","s":-1,"m":1}]})", R"({"version":1})"}) {
        write(pb / L"library" / L"photos.json", text);
        CHECK(fault_of(pb, false) == CatalogFault::Unreadable && bytes(pb / L"library" / L"photos.json") == text &&
              !fs::exists(pb / L"catalog.lock"));
    }
    // final fix round: photos.json of a newer version is Newer (not Unreadable), unchanged; a path is read through normal_path,
    // so two spellings of one photo are one entry
    write(pb / L"library" / L"photos.json", R"({"version":3,"photos":[]})");   // plan 16: version 2 is this OTARU's (virtual copies)
    CHECK(fault_of(pb, false) == CatalogFault::Newer && bytes(pb / L"library" / L"photos.json") == R"({"version":3,"photos":[]})" &&
          !fs::exists(pb / L"catalog.lock"));
    write(pb / L"library" / L"photos.json",
          here(R"({"version":1,"photos":[{"p":"c:\\p\\q\\..\\a.ARW","s":5,"m":1},{"p":"C:\\p\\a.ARW","s":5,"m":1},{"p":"C:/p/a.ARW","s":5,"m":1}]})"));
    if (const std::unique_ptr<Catalog> c = open_or_null(pb, false); CHECK_OPENED(c))
        CHECK(c->photos().size() == 1 && c->photos()[0].path == normal_path(here(L"C:\\p\\a.ARW")));
    // ---- plan 16 task 1 (P16-R3): the photo list version 2, virtual copies ----
    {
        const auto copy = [&](const std::wstring& path, uint64_t size, int64_t m, uint32_t n) {
            PhotoRef r{here(path), size, m};
            r.copy = n;
            return r;
        };
        const fs::path pj = vc / L"library" / L"photos.json";
        const std::string v1_text = here(R"({"version":1,"photos":[{"p":"C:\\p\\a.ARW","s":5,"m":6},{"p":"C:\\p\\b.ARW","s":7,"m":8}]})");
        fs::create_directories(vc / L"library");
        write(vc / L"catalog.json", R"({"version":2,"name":"vc"})");
        write(pj, v1_text + "\n");
        // photos_json_versions: a version-1 list opens as it is and is written back as version 1 (bit-identical) while it holds no copy
        if (const std::unique_ptr<Catalog> c = open_or_null(vc, false); CHECK_OPENED(c)) {
            CHECK(c->photos().size() == 2 && c->photos()[0].copy == 0 && c->photos()[1].copy == 0);
            CHECK(bytes(pj) == v1_text + "\n");   // an open writes nothing
            CHECK(c->add_photos({ref(L"C:\\p\\a.ARW", 5, 7)}) == 0);   // a master with new values: written as version 1, no "c"
            CHECK(bytes(pj) == here(R"({"version":1,"photos":[{"p":"C:\\p\\a.ARW","s":5,"m":7},{"p":"C:\\p\\b.ARW","s":7,"m":8}]})" "\n"));
            CHECK(c->add_photos({ref(L"C:\\p\\a.ARW", 5, 6)}) == 0);   // and back
            CHECK(bytes(pj) == v1_text + "\n");
            // a copy makes it version 2 with "c"; the master keeps its entry as it was
            CHECK(c->add_photos({copy(L"C:\\p\\a.ARW", 5, 6, 1), copy(L"C:\\p\\a.ARW", 5, 6, 2)}) == 2);
            CHECK(c->photos().size() == 4 && c->photos()[0].copy == 0 && c->photos()[1].copy == 1 && c->photos()[2].copy == 2 &&
                  c->photos()[3].path == normal_path(here(L"C:\\p\\b.ARW")));
            CHECK(bytes(pj) == here(R"({"version":2,"photos":[{"p":"C:\\p\\a.ARW","s":5,"m":6},{"p":"C:\\p\\a.ARW","s":5,"m":6,"c":1},)"
                                    R"({"p":"C:\\p\\a.ARW","s":5,"m":6,"c":2},{"p":"C:\\p\\b.ARW","s":7,"m":8}]})" "\n"));
            CHECK(c->add_photos({copy(L"C:\\p\\a.ARW", 5, 6, 1)}) == 0);   // the same copy again: nothing new
        }
        if (const std::unique_ptr<Catalog> c = open_or_null(vc, false); CHECK_OPENED(c)) {   // version 2 opens as the same list
            CHECK(c->photos().size() == 4 && c->photos()[1] == copy(normal_path(here(L"C:\\p\\a.ARW")).wstring(), 5, 6, 1) &&
                  c->photos()[2].copy == 2);
            // catalog_remove_copies: the copies go, the master stays; a master among them is refused and nothing changes
            const std::string before = bytes(pj);
            bool bad = false;
            try {
                c->remove_photos({copy(L"C:\\p\\a.ARW", 5, 6, 1), copy(L"C:\\p\\a.ARW", 5, 6, 0)});
            } catch (const std::invalid_argument&) {
                bad = true;
            }
            CHECK(bad && c->photos().size() == 4 && bytes(pj) == before);
            CHECK(c->remove_photos({copy(L"C:\\p\\a.ARW", 5, 6, 3)}) == 0 && bytes(pj) == before);   // not there: nothing found, nothing written
            CHECK(c->remove_photos({copy(L"C:\\p\\a.ARW", 5, 6, 1)}) == 1);
            CHECK(c->photos().size() == 3 && c->photos()[0].copy == 0 && c->photos()[1].copy == 2);
            CHECK(c->remove_photos({copy(L"C:\\p\\a.ARW", 5, 6, 2), copy(L"C:\\p\\a.ARW", 5, 6, 9)}) == 1);
            CHECK(c->photos().size() == 2);
            CHECK(bytes(pj) == v1_text + "\n");   // the last copy gone: version 1 again, the same bytes
        }
        // version 1 holds no "c" (Unreadable); "c" is a whole number >= 1; the file is left as it was
        for (const std::string text : {R"({"version":1,"photos":[{"p":"C:\\a.ARW","s":1,"m":1,"c":1}]})",
                                 R"({"version":1,"photos":[{"p":"C:\\a.ARW","s":1,"m":1,"c":0}]})",
                                 R"({"version":2,"photos":[{"p":"C:\\a.ARW","s":1,"m":1,"c":0}]})",
                                 R"({"version":2,"photos":[{"p":"C:\\a.ARW","s":1,"m":1,"c":-1}]})",
                                 R"({"version":2,"photos":[{"p":"C:\\a.ARW","s":1,"m":1,"c":"1"}]})",
                                 R"({"version":2,"photos":[{"p":"C:\\a.ARW","s":1,"m":1,"c":1.5}]})",
                                 R"({"version":2,"photos":[{"p":"C:\\a.ARW","s":1,"m":1,"c":4294967296}]})"}) {
            write(pj, text);
            CHECK(fault_of(vc, false) == CatalogFault::Unreadable && bytes(pj) == text && !fs::exists(vc / L"catalog.lock"));
        }
        write(pj, here(R"({"version":2,"photos":[{"p":"C:\\a.ARW","s":1,"m":1},{"p":"C:\\a.ARW","s":1,"m":1,"c":1},{"p":"C:\\a.ARW","s":1,"m":1,"c":1}]})"));
        if (const std::unique_ptr<Catalog> c = open_or_null(vc, false); CHECK_OPENED(c))   // a version-2 list without a copy reads; (path, copy) once
            CHECK(c->photos().size() == 2);
        // catalog_master_change_moves_copies (Review 3): the master's new size and time reach every copy of its path, the numbers stay
        for (const bool by_replace : {true, false}) {
            write(pj, here(R"({"version":2,"photos":[{"p":"C:\\a.ARW","s":1,"m":1},{"p":"C:\\a.ARW","s":1,"m":1,"c":1},{"p":"C:\\a.ARW","s":1,"m":1,"c":2},{"p":"C:\\b.ARW","s":9,"m":9,"c":1}]})"));
            if (const std::unique_ptr<Catalog> c = open_or_null(vc, false); CHECK_OPENED(c)) {
                const PhotoRef was = ref(L"C:\\a.ARW", 1, 1), now = ref(L"C:\\a.ARW", 2, 3);
                if (by_replace) CHECK(c->replace_photo(was, now));
                else c->add_photos({now});
                CHECK(c->photos().size() == 4 && c->photos()[0] == now && c->photos()[1] == copy(L"C:\\a.ARW", 2, 3, 1) &&
                      c->photos()[2] == copy(L"C:\\a.ARW", 2, 3, 2) && c->photos()[3] == copy(L"C:\\b.ARW", 9, 9, 1));   // b's copy is another path's
            }
            if (const std::unique_ptr<Catalog> c = open_or_null(vc, false); CHECK_OPENED(c))   // and written
                CHECK(c->photos().size() == 4 && c->photos()[1] == copy(L"C:\\a.ARW", 2, 3, 1) && c->photos()[2] == copy(L"C:\\a.ARW", 2, 3, 2));
        }
    }
    // save_as_copy: 3 edit records, library\, previews\ with a jpg; the copy has the new name, version 2, the other
    // keys, byte-equal edits\ and library\, no previews\, no lock; the source's bytes are as before and it stays open
    fs::create_directories(src / L"edits");
    fs::create_directories(src / L"previews");
    write(src / L"catalog.json", R"({"version":1,"name":"src","recent_folders":["C:\\a"],"future":[1,2]})");
    for (const char* n3 : {"0000000000000001.json", "0000000000000002.json", "0000000000000003.json"})
        write(src / L"edits" / n3, std::string("{\"record\":\"") + n3 + "\"}\n");
    write(src / L"previews" / L"0000000000000001.jpg", "jpg bytes");
    if (const std::unique_ptr<Catalog> c = open_or_null(src, false); CHECK_OPENED(c)) {
        c->add_photos({ref(L"C:\\p\\a.ARW", 1, 2), ref(L"C:\\p\\b.ARW", 3, 4)});   // writes version 2 and the library folder
        fs::create_directories(src / L"library" / L"sub" / L"deeper");   // final fix round: library\ subfolders are copied
        write(src / L"library" / L"sub" / L"deeper" / L"note.txt", "deep note");
        const auto before = snapshot(src);
        c->save_as(sa);
        CHECK(snapshot(src) == before);
        const QJsonObject j = json_of(sa);
        CHECK(j["name"] == QStringLiteral("sa new") && j["version"] == 2 && j["future"] == QJsonArray({1, 2}) &&
              j["recent_folders"] == QJsonArray({"C:\\a"}) && j.size() == 4);
        CHECK(bytes(sa / L"library" / L"photos.json") == bytes(src / L"library" / L"photos.json"));
        CHECK(bytes(sa / L"library" / L"sub" / L"deeper" / L"note.txt") == "deep note");
        for (const char* n3 : {"0000000000000001.json", "0000000000000002.json", "0000000000000003.json"})
            CHECK(bytes(sa / L"edits" / n3) == bytes(src / L"edits" / n3));
        CHECK(names_in(sa) == std::vector<std::wstring>({L"catalog.json", L"edits", L"library"}));
        CHECK(fs::exists(src / L"catalog.lock") && fault_of(src, false) == CatalogFault::Locked);
        // the copy opens as a catalog of its own with the same photos
        if (const std::unique_ptr<Catalog> d = open_or_null(sa, false); CHECK_OPENED(d))
            CHECK(d->name() == L"sa new" && d->photos() == c->photos());
        // save_as_refused: nothing created or changed
        const auto before2 = snapshot(src);
        fs::create_directories(sa_bad);
        write(sa_bad / L"x.txt", "x");
        const auto refused = [&](const fs::path& target) {
            try {
                c->save_as(target);
            } catch (const std::runtime_error&) {
                return true;
            }
            return false;
        };
        CHECK(refused(sa));                          // an existing non-empty catalog folder
        CHECK(refused(sa_bad));                      // not a catalog name (and not empty)
        CHECK(refused(src));                         // the source itself
        CHECK(refused(src / L"inner.otaru"));        // a folder inside the source
        CHECK(refused(t / L"not_a_catalog_name"));   // no ".otaru"
        CHECK(!fs::exists(src / L"inner.otaru") && !fs::exists(t / L"not_a_catalog_name"));
        CHECK(snapshot(src) == before2 && names_in(sa_bad) == std::vector<std::wstring>{L"x.txt"});
        // save_as_cleans: a parent that is a file; a copy that fails half-way (edits\x.json is a folder)
        write(sa_file, "a file");
        CHECK(refused(sa_file / L"deep.otaru") && bytes(sa_file) == "a file");
        fs::create_directories(src / L"edits" / L"x.json");
        CHECK(refused(sa_half) && !fs::exists(sa_half));
        CHECK(refused(t / L"newparent" / L"deep.otaru") && !fs::exists(t / L"newparent"));
        fs::create_directories(sa_cl);   // an existing empty folder: used, then emptied again on a failure
        CHECK(refused(sa_cl) && fs::exists(sa_cl) && names_in(sa_cl).empty());
        // a cleanup that cannot remove something says so in the error (final fix round): a read-only file copied into the new
        // catalog stays when the copy fails later (edits\x.json is still a folder), and the text says so
#ifdef _WIN32   // a read-only file cannot be removed: Windows only
        {
            const fs::path ro = src / L"library" / L"ro.txt";
            write(ro, "read only");
            std::error_code pe;
            fs::permissions(ro, fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write, fs::perm_options::remove, pe);
            std::string what;
            try {
                c->save_as(sa_half);
            } catch (const std::runtime_error& e) {
                what = e.what();
            }
            const bool left = fs::exists(sa_half / L"library" / L"ro.txt", pe);
            CHECK(!what.empty());
            CHECK(left);   // the platform keeps a read-only file, so the next check is about something real
            CHECK(what.find("could not remove") != std::string::npos);
            fs::permissions(sa_half / L"library" / L"ro.txt", fs::perms::owner_write, fs::perm_options::add, pe);
            fs::permissions(ro, fs::perms::owner_write, fs::perm_options::add, pe);
            fs::remove(ro, pe);
            wipe(sa_half);
        }
#endif
        fs::remove(src / L"edits" / L"x.json");
        CHECK(!refused(sa_cl) && fs::exists(sa_cl / L"catalog.json"));   // an empty folder is allowed
        std::error_code ec;
        fs::remove(sa_file, ec);
    }

    // Plan 14b task 7 (P14b-R11): library\filters.json - the filter of each source, kept in the catalog.
    {
        PhotoFilter picked;
        picked.flags = {Flag::Pick};
        picked.rating = 3;
        PhotoFilter edited_off;
        edited_off.enabled = false;
        edited_off.edited = false;
        {   // none at first, nothing written by opening; a set is written at once, as is, catalog.json left alone
            const std::unique_ptr<Catalog> c = Catalog::open(flt, true);
            CHECK(c->filters().by_source.empty() && !c->filters().lock && c->filters_writable());
            CHECK(!fs::exists(flt / L"library" / L"filters.json"));
            const std::string cj = bytes(flt / L"catalog.json");
            FilterBook b;
            b.lock = true;
            b.remember("c:\\photos\\a", picked);
            b.remember(std::string(kCatalogSourceKey), edited_off);
            c->set_filters(b);
            CHECK(bytes(flt / L"library" / L"filters.json") == b.dump() + "\n");
            CHECK(bytes(flt / L"catalog.json") == cj && json_of(flt)["version"] == 2);   // the catalog's version stays 2
        }
        // closed and opened again: the same
        const std::string kept = bytes(flt / L"library" / L"filters.json");
        if (const std::unique_ptr<Catalog> c = open_or_null(flt, false); CHECK_OPENED(c)) {
            CHECK(c->filters().lock && c->filters().by_source.size() == 2 && c->filters().by_source.at("c:\\photos\\a") == picked &&
                  c->filters().by_source.at(std::string(kCatalogSourceKey)) == edited_off);
            CHECK(bytes(flt / L"library" / L"filters.json") == kept);   // opening wrote nothing
            // Save As copies it with its library folder
            c->save_as(flt_copy);
            CHECK(bytes(flt_copy / L"library" / L"filters.json") == kept);
        }
        if (const std::unique_ptr<Catalog> d = open_or_null(flt_copy, false); CHECK_OPENED(d))
            CHECK(d->filters().lock && d->filters().by_source.size() == 2 && d->filters().by_source.at("c:\\photos\\a") == picked);
        // a broken file: no filters, the catalog opens, the next set writes a good file
        write(flt / L"library" / L"filters.json", "{ not json");
        if (const std::unique_ptr<Catalog> c = open_or_null(flt, false); CHECK_OPENED(c)) {
            CHECK(c->filters().by_source.empty() && !c->filters().lock && c->filters_writable());
            FilterBook b;
            b.remember("k", picked);
            c->set_filters(b);
            CHECK(bytes(flt / L"library" / L"filters.json") == b.dump() + "\n");
        }
        // values it does not know are skipped
        write(flt / L"library" / L"filters.json",
              R"({"version":1,"lock":true,"by_source":{"k":{"flags":["pick","sparkle"],"rating":3,"op":"??","future":1},"j":7}})");
        if (const std::unique_ptr<Catalog> c = open_or_null(flt, false); CHECK_OPENED(c)) {
            CHECK(c->filters().lock && c->filters().by_source.size() == 1);
            CHECK(c->filters().by_source.at("k").flags == std::set<Flag>{Flag::Pick} && c->filters().by_source.at("k").rating == 3);
        }
        // a newer version's file: read, never written
        const std::string newer = R"({"version":3,"lock":false,"by_source":{"k":{"rating":4}},"new":true})";
        write(flt / L"library" / L"filters.json", newer);
        if (const std::unique_ptr<Catalog> c = open_or_null(flt, false); CHECK_OPENED(c)) {
            CHECK(!c->filters_writable() && c->filters().by_source.at("k").rating == 4);
            FilterBook b;
            b.lock = true;
            c->set_filters(b);
            CHECK(c->filters().lock && bytes(flt / L"library" / L"filters.json") == newer);   // memory only
        }
        // plan 26 (m4): a version 2 file (text and keywords) opens writable, and a write brings the text and keywords back unchanged
        const std::string v2 = R"({"version":2,"lock":false,"by_source":{"k":{"enabled":true,"op":"ge","rating":3,"flags":[],"labels":[],"text":"kyoto temple","keywords":["Kyoto","Temple"]}}})";
        write(flt / L"library" / L"filters.json", v2);
        if (const std::unique_ptr<Catalog> c = open_or_null(flt, false); CHECK_OPENED(c)) {
            CHECK(c->filters_writable());
            const PhotoFilter& f = c->filters().by_source.at("k");
            CHECK(f.text == L"kyoto temple" && f.keywords == std::vector<std::wstring>({L"Kyoto", L"Temple"}) && f.rating == 3);
            CHECK(bytes(flt / L"library" / L"filters.json") == v2);   // opening wrote nothing
            c->set_filters(c->filters());
            const std::string back = bytes(flt / L"library" / L"filters.json");
            CHECK(back.starts_with("{\"version\":2,") && back.find("\"text\":\"kyoto temple\"") != std::string::npos &&
                  back.find("\"keywords\":[\"Kyoto\",\"Temple\"]") != std::string::npos);
        }
        if (const std::unique_ptr<Catalog> c = open_or_null(flt, false); CHECK_OPENED(c)) {
            const PhotoFilter& f = c->filters().by_source.at("k");
            CHECK(f.text == L"kyoto temple" && f.keywords == std::vector<std::wstring>({L"Kyoto", L"Temple"}));
        }
    }
    // Plan 14c task 5 (P14c-R11): library\view.json - the sort of each source: missing = the defaults, written only by a change, Save As copies it
    // (and library\index with it), an open writes nothing, a broken one is the defaults, a newer one is never written.
    {
        std::string cj;
        {
            const std::unique_ptr<Catalog> c = Catalog::open(vw, true);
            CHECK(c->view().by_source.empty() && !fs::exists(vw / L"library" / L"view.json"));   // the defaults, nothing written
            CHECK(c->index_dir() == vw / L"library" / L"index");
            cj = bytes(vw / L"catalog.json");
            SortBook b;
            b.remember("c:\\photos\\a", {SortKey::Time, true});
            b.remember(std::string(kCatalogSourceKey), {SortKey::Name, true});
            c->set_view(b);
            CHECK(bytes(vw / L"library" / L"view.json") == b.dump() + "\n");
            CHECK(bytes(vw / L"catalog.json") == cj);   // catalog.json is as it was
            fs::create_directories(vw / L"library" / L"index");
            write(vw / L"library" / L"index" / L"00000000000000ff.json", "{}");
        }
        const std::string kept = bytes(vw / L"library" / L"view.json");
        if (const std::unique_ptr<Catalog> c = open_or_null(vw, false); CHECK_OPENED(c)) {
            CHECK(c->view().by_source.size() == 2 && c->view().for_source("c:\\photos\\a") == (SortSpec{SortKey::Time, true}));
            CHECK(bytes(vw / L"library" / L"view.json") == kept);   // an open writes nothing
            c->save_as(vw_copy);
            CHECK(bytes(vw_copy / L"library" / L"view.json") == kept && fs::exists(vw_copy / L"library" / L"index" / L"00000000000000ff.json"));
        }
        if (const std::unique_ptr<Catalog> d = open_or_null(vw_copy, false); CHECK_OPENED(d))
            CHECK(d->view().by_source.size() == 2);
        write(vw / L"library" / L"view.json", "{ not json");   // broken: the defaults, the next set writes a good file
        if (const std::unique_ptr<Catalog> c = open_or_null(vw, false); CHECK_OPENED(c)) {
            CHECK(c->view().by_source.empty());
            SortBook b;
            b.remember("k", {SortKey::Time, false});
            c->set_view(b);
            CHECK(bytes(vw / L"library" / L"view.json") == b.dump() + "\n");
        }
        const std::string newer = R"({"version":2,"by_source":{"k":{"sort":"time","desc":true}},"new":true})";
        write(vw / L"library" / L"view.json", newer);
        if (const std::unique_ptr<Catalog> c = open_or_null(vw, false); CHECK_OPENED(c)) {
            CHECK(c->view().for_source("k") == (SortSpec{SortKey::Time, true}));
            c->set_view(SortBook{});
            CHECK(c->view().by_source.empty() && bytes(vw / L"library" / L"view.json") == newer);   // memory only
        }
    }
    // Plan 33 task 1: open_read_only while a window holds the lock and after it has gone: the same values, not one name, size, time or byte of the
    // folder changed; every function that writes is std::logic_error and changes nothing in the memory either.
    {
        const auto stat_of = [&] {   // every entry: its bytes, size and time
            std::map<std::wstring, std::pair<std::string, fs::file_time_type>> m;
            for (const auto& [name, text] : snapshot(ro))
                if (name != L"catalog.lock") m[name] = {text, fs::last_write_time(ro / name)};   // the lock file is the window's; it cannot be read
            return m;
        };
        const PhotoRef one = ref(L"C:\\p\\1.ARW", 1, 1), two = ref(L"C:\\p\\2.ARW", 2, 2);
        PhotoRef copy = one;
        copy.copy = 1;
        FilterBook filters;
        filters.lock = true;
        SortBook view;
        view.remember("k", {SortKey::Time, true});
        std::unique_ptr<Catalog> window = Catalog::open(ro, true);
        window->add_photos({one, two, copy});
        window->set_recent_folders({L"C:\\p"});
        window->set_output_gamut(OutputGamut::Cam16Classic);
        window->set_filters(filters);
        window->set_view(view);
        fs::create_directories(window->edits_dir());
        write(window->edits_dir() / L"0000000000000001.json", "{}");
        for (const bool held : {true, false}) {
            if (!held) window.reset();
            const auto before = stat_of();
            const auto check_values = [&](const Catalog& c) {
                CHECK(c.dir() == ro && c.name() == L"ro" && !c.created() && c.photos() == std::vector<PhotoRef>({one, copy, two}));
                CHECK(c.recent_folders() == std::vector<fs::path>{L"C:\\p"} && c.output_gamut() == OutputGamut::Cam16Classic && !c.edited_with_ae());
                CHECK(c.filters().lock && c.view().for_source("k") == (SortSpec{SortKey::Time, true}));
            };
            std::unique_ptr<Catalog> c;
            try {
                c = Catalog::open_read_only(ro);
            } catch (const CatalogError& err) {
                std::fprintf(stderr, "open_read_only: %s\n", err.what());
            }
            if (!CHECK_OPENED(c)) continue;
            check_values(*c);
            const auto refused = [&](const char* what, const std::function<void(Catalog&)>& write_with) {
                const std::unique_ptr<Catalog> list = c->list_copy();   // it writes to the same folder
                for (Catalog* x : {c.get(), list.get()}) {
                    bool threw = false;
                    try {
                        write_with(*x);
                    } catch (const std::logic_error&) {
                        threw = true;
                    } catch (const std::exception&) {
                    }
                    if (!threw) std::fprintf(stderr, "read only: %s did not throw logic_error\n", what);
                    CHECK(threw);
                    if (x != c.get()) CHECK(x->photos() == std::vector<PhotoRef>({one, copy, two}));
                }
                check_values(*c);
            };
            const PhotoRef three = ref(L"C:\\p\\3.ARW", 3, 3);
            refused("add_photos", [&](Catalog& x) { x.add_photos({three}); });
            refused("add_photos, nothing new", [&](Catalog& x) { x.add_photos({one}); });
            refused("remove_photos", [&](Catalog& x) { x.remove_photos({copy}); });
            refused("remove_listed", [&](Catalog& x) { x.remove_listed({two}); });
            refused("replace_photo", [&](Catalog& x) { x.replace_photo(two, three); });
            refused("relink", [&](Catalog& x) { x.relink({{two, three}}); });
            refused("adopt_list", [&](Catalog& x) { x.adopt_list(std::move(*x.list_copy())); });
            refused("set_recent_folders", [&](Catalog& x) { x.set_recent_folders({}); });
            refused("set_output_gamut", [&](Catalog& x) { x.set_output_gamut(OutputGamut::Oklch); });
            refused("set_edited_with_ae", [&](Catalog& x) { x.set_edited_with_ae(); });
            refused("set_filters", [&](Catalog& x) { x.set_filters({}); });
            refused("set_view", [&](Catalog& x) { x.set_view({}); });
            refused("save_as", [&](Catalog& x) { x.save_as(ro_copy); });
            c.reset();
            CHECK(stat_of() == before && !fs::exists(ro_copy) && fs::exists(ro / L"catalog.lock") == held);
        }
        CHECK(read_only_fault_of(gone / L"x.otaru") == CatalogFault::Missing && !fs::exists(gone));
    }
    for (const fs::path& x : extras) wipe(x);

    tidy();
    CHECK(!fs::exists(t));
    return check_result();
}
