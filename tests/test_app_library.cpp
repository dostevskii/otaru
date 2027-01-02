// app_library: the photo list and photo identity (plan 9 task 1, P9-R4, P9-R5, pre-flight F5). Pure, no window.
// argv[1]: a folder under the build tree; the test makes its files there and deletes only those, by exact name.
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <ostream>
#include <stdexcept>
#include <string>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#include <QString>
#include <QStringEncoder>

#include "app/controls.hpp"
#include "app/library.hpp"
#include "app/library_steps.hpp"
#include "engine/paths.hpp"
#include "app/strings.hpp"
#include "tests/check.hpp"
#include "tests/os.hpp"

using namespace otaru::app;
namespace fs = std::filesystem;

namespace {

std::ostream& operator<<(std::ostream& o, const std::vector<std::wstring>& v) {
    for (const auto& s : v) o << '[' << narrow(s) << ']';
    return o;
}
std::ostream& operator<<(std::ostream& o, const std::vector<std::string>& v) {
    for (const auto& s : v) o << '[' << s << ']';
    return o;
}

std::string hex16(uint64_t h) {   // lower case, 16 digits
    char b[17];
    std::snprintf(b, sizeof b, "%016llx", static_cast<unsigned long long>(h));
    return b;
}

std::vector<std::wstring> names(const std::vector<PhotoRef>& v) {
    std::vector<std::wstring> out;
    for (const auto& p : v) out.push_back(p.path.filename().wstring());
    return out;
}

std::vector<std::string> keys(const std::vector<PhotoRef>& v) {
    std::vector<std::string> out;
    for (const auto& p : v) out.push_back(photo_key(p));
    return out;
}

template <class F>
bool throws_runtime_error(F f) {
    try {
        f();
    } catch (const std::runtime_error&) {
        return true;
    }
    return false;
}

std::string key_or_error(const PhotoRef& p) {   // a throw becomes a failed check, not a crash
    try {
        return photo_key(p);
    } catch (const std::exception& e) {
        return std::string("threw: ") + e.what();
    }
}

const wchar_t* const kFiles[] = {L"b10.ARW", L"b2.arw", L"A1.NEF", L"notes.txt", L"x.jpg", L"사진.CR3", L"._A1.NEF"};
const wchar_t* const kSubFiles[] = {L"c.ARW", L"a1.nef", L"b2.arw"};   // in the sub-folder sub.ARW
const wchar_t* const kLoneSurrogate = L"a\xD800.ARW";                  // in the sub-folder odd (NTFS allows it)

void clean(const fs::path& dir) {   // only what this test makes, by exact name
    std::error_code ec;
    for (const wchar_t* f : kFiles) fs::remove(dir / f, ec);
    for (const wchar_t* f : kSubFiles) fs::remove(dir / L"sub.ARW" / f, ec);
#ifdef _WIN32
    fs::remove(dir / L"odd" / kLoneSurrogate, ec);
#endif
    fs::remove(dir / L"sub.ARW", ec);   // only when empty
    fs::remove(dir / L"odd", ec);
    fs::remove(dir, ec);
}

void make(const fs::path& dir) {
    fs::create_directories(dir / L"sub.ARW");
    fs::create_directories(dir / L"odd");
    for (const wchar_t* f : kFiles) std::ofstream(dir / f, std::ios::binary) << (fs::path(f) == L"b2.arw" ? "abc" : "x");
    for (const wchar_t* f : kSubFiles) std::ofstream(dir / L"sub.ARW" / f, std::ios::binary) << "x";
#ifdef _WIN32   // a Mac's disk takes no name that is not UTF-8
    std::ofstream(dir / L"odd" / kLoneSurrogate, std::ios::binary) << "x";
#endif
    using namespace std::chrono;
    fs::last_write_time(dir / L"b2.arw", file_clock::from_sys(sys_days{year{2026} / 1 / 12}));
}

void test_identity() {
    CHECK_EQ(fnv1a64(""), 0xcbf29ce484222325ull);
    CHECK_EQ(fnv1a64("a"), 0xaf63dc4c8601ec8cull);
    CHECK_EQ(fnv1a64("foobar"), 0x85944171f73967e8ull);
    // plan 27 (R7): CRC-32C, the RFC 3720 B.4 vectors (32 zeros, 32 x 0xFF, 0..31)
    std::vector<std::byte> b(32, std::byte{0});
    CHECK_EQ(crc32c(b), 0x8A9136AAu);
    std::fill(b.begin(), b.end(), std::byte{0xFF});
    CHECK_EQ(crc32c(b), 0x62A8AB43u);
    for (size_t i = 0; i < b.size(); ++i) b[i] = std::byte(i);
    CHECK_EQ(crc32c(b), 0x46DD794Eu);
    const PhotoRef r{L"D:\\x\\a.ARW", 25, 1700000000000};
    CHECK_EQ(photo_key(r), hex16(fnv1a64("D:\\x\\a.ARW\n25\n1700000000000")));
    CHECK_EQ(grain_seed_of(r), uint32_t(fnv1a64("D:\\x\\a.ARW\n25\n1700000000000")));
    CHECK_EQ(leak_seed_of(r), uint32_t(fnv1a64("D:\\x\\a.ARW\n25\n1700000000000leak")));   // plan 15 (P15-R6): the same text and "leak"
    CHECK(leak_seed_of(r) != grain_seed_of(r));
    CHECK(photo_key(PhotoRef{L"D:\\x\\IMG_1.ARW", 25, 1700000000000}) != photo_key(PhotoRef{L"D:\\x\\IMG_1.JPG", 25, 1700000000000}));   // RAW+JPEG pair: two identities (T6 review M4)
    {   // T6-R1: OriginalPaths: path compared with the case folded and . / .. resolved
        OriginalPaths o;
        o.set({here(L"D:\\x\\IMG_1.JPG")});
        CHECK(o.contains(here(L"d:/x/img_1.jpg")) && o.contains(here(L"D:\\x\\y\\..\\IMG_1.jpg")) && !o.contains(here(L"D:\\x\\IMG_1.ARW")));
        o.add(here(L"D:\\x\\IMG_1.ARW"));
        CHECK(o.contains(here(L"d:\\X\\img_1.arw")));
        o.add(here(L"D:\\x\\CAFÉ.JPG"));   // the case of a letter outside ASCII is folded too; its accent is not
        CHECK(o.contains(here(L"D:\\x\\café.jpg")) && !o.contains(here(L"D:\\x\\cafe.jpg")));
        o.set({});
        CHECK(!o.contains(here(L"D:\\x\\IMG_1.JPG")));
    }
    CHECK(leak_seed_of(PhotoRef{L"D:\\x\\b.ARW", 25, 1700000000000}) != leak_seed_of(r));
    const PhotoRef k{L"D:\\사진\\a.ARW", 25, 1700000000000};   // the path's UTF-8 bytes
    CHECK_EQ(photo_key(k), hex16(fnv1a64("D:\\\xEC\x82\xAC\xEC\xA7\x84\\a.ARW\n25\n1700000000000")));
#ifdef _WIN32   // a path of UTF-16 units; the Mac's paths are UTF-8 and take no surrogate
    // Fix round 1 (Minor 1): an unpaired UTF-16 surrogate never throws and becomes U+FFFD (EF BF BD), neither
    // dropped (which would be the text of a real "a.ARW") nor anything else.
    const PhotoRef s{L"D:\\x\\a\xD800.ARW", 25, 1700000000000};
    CHECK_EQ(key_or_error(s), hex16(fnv1a64("D:\\x\\a\xEF\xBF\xBD.ARW\n25\n1700000000000")));
    CHECK(key_or_error(s) != photo_key(r));
    CHECK_EQ(key_or_error(PhotoRef{L"D:\\x\\a\xD800", 25, 1700000000000}),   // also last in the text
             hex16(fnv1a64("D:\\x\\a\xEF\xBF\xBD\n25\n1700000000000")));
#endif
    CHECK(normal_path(L"rel.ARW").is_absolute());
#ifdef _WIN32
    CHECK(normal_path(L"c:/x/../y/a.ARW").native() == L"C:\\y\\a.ARW");
    // a share path keeps its server and share (libstdc++ would make C:\srv\... of it); ".." stops at the share; path text only, no network access
    CHECK(normal_path(L"\\\\srv\\share\\P\\.\\x\\..\\a.ARW").native() == L"\\\\srv\\share\\P\\a.ARW");
    CHECK(normal_path(L"//srv/Share/P/a.ARW").native() == L"\\\\srv\\Share\\P\\a.ARW");
    CHECK(normal_path(L"\\\\srv\\share\\..\\..\\a.ARW").native() == L"\\\\srv\\share\\a.ARW");
    for (const wchar_t* p : {L"\\\\srv\\share", L"\\\\srv\\share\\", L"\\\\srv\\share\\P\\.."}) CHECK(normal_path(p).native() == L"\\\\srv\\share");
    CHECK(network_place(L"C:\\P\\a.ARW").empty() && network_place(L"//srv/Share/P/a.ARW") == L"\\\\srv\\Share");
    CHECK(network_place(L"\\\\?\\UNC\\srv\\s\\a.ARW") == L"\\\\?\\UNC\\srv\\s");
    CHECK(normal_path(normal_path(L"//srv/share/P//b.ARW")) == normal_path(L"\\\\srv\\share\\P\\b.ARW"));
    CHECK(disk_root(L"\\\\srv\\share\\P\\a.ARW").native() == L"\\\\srv\\share\\" && disk_root(L"\\\\srv\\share").native() == L"\\\\srv\\share\\");
    CHECK(disk_root(L"D:\\P\\a.ARW").native() == L"D:\\" && root_text(L"D:\\P\\a.ARW") == L"D:" && root_text(L"\\\\srv\\share\\P\\a.ARW") == L"\\\\srv\\share");
#else
    CHECK(normal_path("/x/../y/a.ARW") == fs::path("/y/a.ARW"));
#endif
    for (auto e : {L"a.ARW", L"a.arw", L"a.Cr3", L"a.dng", L"a.3fr", L"a.NEF", L"_DSC0001.ARW", L"D:\\._x\\a.ARW",
                    L"a.jpg", L"B.JPEG", L"c.Tif", L"d.TIFF", L"e.png", L"f.HEIC", L"g.heif"})   // plan 17 task 6 (P17-R2): the picture files too
        CHECK(is_photo_file(here(std::wstring(e))));
    for (auto e : {L"a.txt", L"a.gif", L"a.webp", L"a.jxl", L"ARW", L"a", L"a.jpg.txt", L"a.jpgx"}) CHECK(!is_photo_file(e));
    // Fix round 1 (Minor 3): a Mac AppleDouble side file (._<name>) is never a photo.
    for (auto e : {L"._a.ARW", L"._DSC0001.arw", L"D:\\x\\._DSC0001.ARW", L"._a.jpg", L"._a.HEIC"}) CHECK(!is_photo_file(here(std::wstring(e))));
    CHECK(photo_patterns().find(L"*.jpg") != std::wstring::npos && photo_patterns().find(L"*.heif") != std::wstring::npos &&
          photo_patterns().find(L"*.arw") != std::wstring::npos && photo_patterns().find(L"*.tiff") != std::wstring::npos);
    CHECK(count_text(0) == L"0" && count_text(999) == L"999" && count_text(1000) == L"1,000" &&
          count_text(3708) == L"3,708" && count_text(1234567) == L"1,234,567");
}

void test_list(const fs::path& dir) {
    // Folder: b10.ARW, b2.arw ("abc"), A1.NEF, notes.txt, x.jpg, 사진.CR3, ._A1.NEF, sub-folder sub.ARW\c.ARW (and
    // a1.nef, b2.arw), sub-folder odd; b2.arw modified 2026-01-12 00:00:00 UTC.
    const auto v = list_folder(dir);
    CHECK_EQ(names(v), (std::vector<std::wstring>{L"A1.NEF", L"b2.arw", L"b10.ARW", L"x.jpg", L"사진.CR3"}));   // plan 17 task 6: x.jpg is a photo now
    if (v.size() != 5) return;
    CHECK_EQ(v[1].size, 3u);
    CHECK_EQ(v[1].mtime_ms, 1768176000000ll);
    CHECK(photo_ref(dir / L"b2.arw") == v[1]);   // the list and one opened photo: the same identity
    const fs::path slash(dir.generic_wstring());   // the same folder spelled with "/" (F5)
    CHECK_EQ(photo_key(photo_ref(slash / L"b2.arw")), photo_key(v[1]));
    CHECK(photo_ref(slash / L"b2.arw").path.native() == v[1].path.native());
    CHECK_EQ(keys(list_folder(slash)), keys(v));
    std::wstring lower = dir.wstring();   // drive letter in lower case (F5)
    if (lower.size() > 1 && lower[1] == L':') lower[0] = wchar_t(towlower(lower[0]));
    CHECK_EQ(photo_key(photo_ref(fs::path(lower) / L"b2.arw")), photo_key(v[1]));
    CHECK_EQ(keys(list_folder(lower)), keys(v));
    {   // relative and with ".." (F5)
        const fs::path was = fs::current_path();
        fs::current_path(dir);
        CHECK_EQ(photo_key(photo_ref(L"b2.arw")), photo_key(v[1]));
        CHECK_EQ(photo_key(photo_ref(fs::path(L"sub.ARW") / L".." / L"b2.arw")), photo_key(v[1]));
        CHECK_EQ(keys(list_folder(L".")), keys(v));
        fs::current_path(was);
    }
    CHECK(throws_runtime_error([&] { list_folder(dir / L"missing"); }));
    CHECK(throws_runtime_error([&] { list_folder(dir / L"b2.arw"); }));   // a file, not a folder
    CHECK_EQ(names(list_files({dir / L"b10.ARW", dir / L"b2.arw", dir / L"notes.txt", slash / L"b2.arw",
                               dir / L"missing.ARW", dir / L"sub.ARW"})),
             (std::vector<std::wstring>{L"b2.arw", L"b10.ARW"}));
    CHECK(list_files({dir / L"b2.arw"}).at(0) == v[1]);
    {   // P9-R5: case ignored (equal keys keep the plain character order, "A" < "a"); the same name: by folder
        const fs::path sub = dir / L"sub.ARW";
        const auto f = list_files({sub / L"b2.arw", sub / L"a1.nef", dir / L"b2.arw", dir / L"A1.NEF"});
        CHECK(f.size() == 4 && f[0].path == dir / L"A1.NEF" && f[1].path == sub / L"a1.nef" &&
              f[2].path == dir / L"b2.arw" && f[3].path == sub / L"b2.arw");
    }
    CHECK(photo_ref(dir / L"missing.ARW").size == 0 && photo_ref(dir / L"missing.ARW").mtime_ms == 0);
}

// Plan 16 task 1 (P16-R2, P16-R3): the virtual copy's identity. An original's key and seeds are what they were; a copy's key differs by its
// number, its seeds are the original's; copies sort after their original; with_copies puts the catalog's copies after their listed masters.
void test_copies() {
    const PhotoRef m{L"C:\\p\\a.ARW", 123, 456};   // master_key_unchanged: the text and so the key and the seeds are today's
    const std::string text = "C:\\p\\a.ARW\n123\n456";
    CHECK_EQ(photo_key(m), hex16(fnv1a64(text)));
    CHECK_EQ(photo_id(m), fnv1a64(text));
    CHECK_EQ(grain_seed_of(m), uint32_t(fnv1a64(text)));
    CHECK_EQ(leak_seed_of(m), uint32_t(fnv1a64(text + "leak")));
    CHECK(m.copy == 0);

    PhotoRef c1 = m, c2 = m;   // photo_key_copy
    c1.copy = 1;
    c2.copy = 2;
    CHECK_EQ(photo_key(c1), hex16(fnv1a64(text + "\ncopy 1")));
    CHECK(photo_key(c1) != photo_key(m) && photo_key(c2) != photo_key(m) && photo_key(c1) != photo_key(c2));
    CHECK_EQ(photo_id(c2), fnv1a64(text + "\ncopy 2"));
    CHECK_EQ(grain_seed_of(c2), grain_seed_of(m));
    CHECK_EQ(leak_seed_of(c2), leak_seed_of(m));
    CHECK(master_of(c2) == m && master_of(m) == m);
    CHECK(!(c1 == m) && c1 == c1);

    const auto at = [](const wchar_t* name, uint32_t copy) { PhotoRef p{std::wstring(L"C:\\p\\") + name, 5, 6}; p.copy = copy; return p; };
    std::vector<PhotoRef> v = {at(L"b.ARW", 0), at(L"a.ARW", 2), at(L"a.ARW", 0), at(L"a.ARW", 1)};   // sort_copies_after_master
    sort_by_folder_then_name(v);
    CHECK(v.size() == 4 && v[0] == at(L"a.ARW", 0) && v[1] == at(L"a.ARW", 1) && v[2] == at(L"a.ARW", 2) && v[3] == at(L"b.ARW", 0));

    CHECK(member_path(m) == fs::path(L"C:\\p\\a.ARW"));   // member_path_text
    CHECK(member_path(at(L"a.ARW", 3)).wstring() == L"C:\\p\\a.ARW|3");

    {   // with_copies_merge
        const std::vector<PhotoRef> cat = {at(L"a.ARW", 0), at(L"a.ARW", 1), at(L"b.ARW", 0), at(L"c.ARW", 1)};
        const std::vector<PhotoRef> folder = {at(L"a.ARW", 0), at(L"b.ARW", 0)};
        const auto got = with_copies(folder, cat);
        CHECK(got.size() == 3 && got[0] == at(L"a.ARW", 0) && got[1] == at(L"a.ARW", 1) && got[2] == at(L"b.ARW", 0));
        PhotoRef old_copy = at(L"a.ARW", 1);
        old_copy.size = 99;   // a copy of an older file value is not put in
        CHECK(with_copies(folder, {at(L"a.ARW", 0), old_copy}) == folder);
        CHECK(with_copies(folder, {at(L"a.ARW", 0), at(L"b.ARW", 0)}) == folder);   // no copies: as listed
        CHECK(with_copies(folder, {}) == folder);
        const std::vector<PhotoRef> out_of_order = {at(L"b.ARW", 0), at(L"a.ARW", 0)};   // the rest of the list as it was
        const auto kept = with_copies(out_of_order, {at(L"a.ARW", 1), at(L"a.ARW", 2)});
        CHECK(kept.size() == 4 && kept[0] == at(L"b.ARW", 0) && kept[1] == at(L"a.ARW", 0) && kept[2] == at(L"a.ARW", 1) && kept[3] == at(L"a.ARW", 2));
        // 100,000 photos, 1,000 of them with two copies: the time is printed (the plan's Task 7 table)
        std::vector<PhotoRef> big, bigcat;
        for (uint32_t i = 0; i < 100000; ++i) {
            PhotoRef p{L"C:\\big\\IMG_" + std::to_wstring(i) + L".ARW", 10 + i, 20 + i};
            big.push_back(p);
            bigcat.push_back(p);
            if (i % 100 == 0) {
                PhotoRef a = p, b = p;
                a.copy = 1;
                b.copy = 2;
                bigcat.push_back(a);
                bigcat.push_back(b);
            }
        }
        const auto t0 = std::chrono::steady_clock::now();
        const auto merged = with_copies(big, bigcat);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        std::printf("with_copies 100000 photos, 2000 copies: %.1f ms\n", ms);
        CHECK(merged.size() == 102000 && merged[0] == big[0] && merged[1].copy == 1 && merged[2].copy == 2 && merged[3] == big[1]);
    }
}

// Fix round 1: a Mac side file is never listed (list_folder's names above leave out ._A1.NEF too); a lone surrogate
// in a real file name is listed, sorted and keyed without a throw, and the path keeps the disk's name.
void test_odd_names(const fs::path& dir) {
    CHECK(list_files({dir / L"._A1.NEF"}).empty());
#ifdef _WIN32
    const fs::path odd = dir / L"odd" / kLoneSurrogate;
    if (!fs::exists(odd)) {
        std::cerr << "note: the file system refused a lone-surrogate name; only the pure key check ran\n";
        return;
    }
    const auto o = list_folder(dir / L"odd");
    CHECK(o.size() == 1);
    if (o.size() != 1) return;
    CHECK(o[0].path.filename().native() == kLoneSurrogate);
    CHECK(o[0] == photo_ref(odd));
    CHECK_EQ(key_or_error(o[0]).size(), size_t(16));
    CHECK_EQ(key_or_error(photo_ref(odd)), key_or_error(o[0]));
#endif
}

// Plan 17 task 6: a folder of mixed formats lists RAW and picture files together in the one natural order (case ignored; the collator puts "_" first, as it always did for _DSC names).
void test_mixed(const fs::path& dir) {
    const fs::path mix = dir / L"mix";
    const wchar_t* const names_in[] = {L"_DSC1.ARW", L"IMG_10.HEIC", L"IMG_2.jpg", L"a.gif", L"a.webp", L"a.jxl", L"._a.jpg"};
    fs::create_directories(mix);
    for (const wchar_t* f : names_in) std::ofstream(mix / f, std::ios::binary) << "x";
    CHECK_EQ(names(list_folder(mix)), (std::vector<std::wstring>{L"_DSC1.ARW", L"IMG_2.jpg", L"IMG_10.HEIC"}));
    CHECK_EQ(names(list_files({mix / L"_DSC1.ARW", mix / L"a.gif", mix / L"IMG_10.HEIC", mix / L"IMG_2.jpg"})),
             (std::vector<std::wstring>{L"_DSC1.ARW", L"IMG_2.jpg", L"IMG_10.HEIC"}));
    std::error_code ec;
    for (const wchar_t* f : names_in) fs::remove(mix / f, ec);
    fs::remove(mix, ec);
}

}  // namespace

// plan 17 final review M1: the export guard knows a library photo by an alias of its path (a junction, an 8.3 name), not only by its text.
// Both aliases are made inside `dir` (a junction needs no admin right); one that cannot be made on this PC is said, not hidden.
void test_original_aliases(const fs::path& dir) {
    const fs::path root = dir / L"alias_guard", real = root / L"Photos_Long_Folder_Name", junction = root / L"J";
    std::error_code ec;
#ifdef _WIN32
    std::system(("\"rmdir \"" + narrow(junction.wstring()) + "\" >nul 2>nul\"").c_str());   // a link left by a crashed run: the link only
#endif
    fs::remove_all(root, ec);   // (a Mac's link is removed itself, never its target)
    fs::create_directories(real);
    const fs::path photo = real / L"IMG_Long_Photo_Name_0001.JPG";
    std::ofstream(photo, std::ios::binary) << "x";
    OriginalPaths o;
    o.set({normal_path(photo)});
#ifdef _WIN32
    const std::string mk = "mklink /J \"" + narrow(junction.wstring()) + "\" \"" + narrow(real.wstring()) + "\" >nul 2>nul";
    const bool made = std::system(("\"" + mk + "\"").c_str()) == 0 && fs::exists(junction / L"IMG_Long_Photo_Name_0001.JPG");
#else
    fs::create_directory_symlink(real, junction, ec);
    const bool made = fs::exists(junction / L"IMG_Long_Photo_Name_0001.JPG");
    CHECK(made);
#endif
    if (made) {
        CHECK(o.contains(junction / L"IMG_Long_Photo_Name_0001.JPG"));
        CHECK(o.contains(junction / L"img_long_photo_name_0001.jpg"));
        CHECK(!o.contains(junction / L"IMG_Other_0002.JPG"));   // not there: not an original
        std::ofstream(real / L"IMG_Other_0002.JPG", std::ios::binary) << "y";
        CHECK(!o.contains(junction / L"IMG_Other_0002.JPG"));   // there, but another file
    } else {
        std::printf("junction: could not be made on this PC (mklink /J failed); not tested\n");
    }
#ifdef _WIN32
    wchar_t sh[MAX_PATH] = {};
    const DWORD n = GetShortPathNameW(photo.c_str(), sh, MAX_PATH);
    if (n > 0 && n < MAX_PATH && fs::path(sh).filename() != photo.filename()) {
        CHECK(o.contains(fs::path(sh)));
        std::printf("8.3 name: %s\n", narrow(sh).c_str());
    } else {
        std::printf("8.3 name: this volume makes none; not tested\n");
    }
    CHECK(made || n > 0);
    if (made) std::system(("\"rmdir \"" + narrow(junction.wstring()) + "\"\"").c_str());   // the link only, never its target
#else
    fs::remove(junction, ec);
#endif
    fs::remove(real / L"IMG_Long_Photo_Name_0001.JPG", ec);
    fs::remove(real / L"IMG_Other_0002.JPG", ec);
    fs::remove(real, ec);
    fs::remove(root, ec);
}

// The one UTF-8 conversion: the photo keys on disk were made with Qt's stateless encoder, so the two must agree on every text, valid or not.
void test_shared_text() {
    uint32_t x = 1;
    const auto next = [&] { return x = x * 1664525u + 1013904223u, x >> 8; };
    size_t differ = 0;
    for (int i = 0; i < 20000; ++i) {
        std::wstring w;
        for (uint32_t n = next() % 12; n > 0; --n) {
            const uint32_t k = next() % 4;
            // a Mac's wchar_t holds a whole code point: no lone surrogates there, whole characters past the BMP instead
            w += wchar_t(k == 0 ? 0x20 + next() % 0x5F : k == 1 ? (otaru::kMac ? 0x1F300 : 0xD800) + next() % 0x800 : k == 2 ? 0xAC00 + next() % 0x2BA4
                                                                                                     : 1 + next() % (otaru::kMac ? 0xD7FF : 0xFFFF));
        }
        QStringEncoder qt(QStringEncoder::Utf8, QStringConverter::Flag::Stateless);
        const QByteArray b = qt(QString::fromStdWString(w));
        const std::string want(b.constData(), size_t(b.size()));
        differ += otaru::utf8_of(w) != want || narrow(w) != want;
    }
    CHECK_EQ(differ, size_t(0));
    CHECK_EQ(narrow(L"a\xD800.ARW"), std::string("a\xEF\xBF\xBD.ARW"));   // was dropped: the text of a real "a.ARW"
    CHECK(fold_case(std::wstring(L"D:\\\u00C9T\u00C9\\\u0416")) == L"d:\\\u00E9t\u00E9\\\u0436");
    CHECK(fold_case(L'\u00C9') == L'\u00E9' && fold_case(L'\uC0AC') == L'\uC0AC');
}

void test_new_photo() {
    const PhotoRef p{L"D:\\x\\a.ARW", 25, 1700000000000};
    const otaru::RenderSettings s = new_photo_settings(p);
    CHECK(s.auto_exposure);
    CHECK_EQ(s.grain_seed, grain_seed_of(p));
    CHECK_EQ(s.marks.leak.seed, leak_seed_of(p));
    otaru::RenderSettings d = app_default_settings();   // nothing else differs from the app's defaults
    d.auto_exposure = true;
    d.grain_seed = s.grain_seed;
    d.marks.leak.seed = s.marks.leak.seed;
    CHECK(d == s);
}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: test_app_library <scratch folder under the build tree>\n");
        return 2;
    }
    const fs::path dir = fs::path(argv[1]).make_preferred();
    test_identity();
    test_original_aliases(dir);
    test_copies();
    clean(dir);
    make(dir);
    test_list(dir);
    test_odd_names(dir);
    test_mixed(dir);
    clean(dir);
    test_shared_text();
    test_new_photo();
    return check_result();
}
