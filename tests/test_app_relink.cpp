// app_relink (plan 28 task 1; R2, R4..R7, R20; Review Focus 1, 2, 5): missing photos, the capped folder scan, the same-photo comparison, the
// pairing and the folder pairing. Synthetic files in a QTemporaryDir only (a test's own files are the only ones it creates, reads or renames);
// the header reader is a stand-in that reads the first line of the file ("<time>|<make>|<model>|<w>|<h>") and counts the paths it is asked.
// `test_app_relink --pair-perf` runs only the slow B4 / I6 measurement (ctest app_relink_pair_perf).
#include <QCoreApplication>
#include <QTemporaryDir>
#include <QThread>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "app/folder_index.hpp"
#include "app/import_copy.hpp"
#include "app/photo_filter.hpp"
#include "app/relink.hpp"
#include "app/strings.hpp"
#include "tests/check.hpp"

using namespace otaru::app;
namespace fs = std::filesystem;
namespace raw = otaru::raw;
using Clock = std::chrono::steady_clock;

namespace {

double ms_since(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }

// What a stand-in header says about a photo
struct Shot {
    std::string time = "2025:03:02 10:00:00";   // EXIF form; "" = none
    std::string subsec = "123";                 // EXIF SubSecTimeOriginal; "" = none
    std::string make = "Sony", model = "ILCE-7M4";
    int w = 7008, h = 4672;
    std::string line() const {
        return time + "|" + subsec + "|" + make + "|" + model + "|" + std::to_string(w) + "|" + std::to_string(h) + "\n";
    }
};

raw::RawHeader header_of(const Shot& s) {
    raw::RawHeader h;
    h.info.make = s.make;
    h.info.model = s.model;
    h.info.width = s.w;
    h.info.height = s.h;
    if (!s.time.empty()) {
        raw::ExifTag t;
        t.ifd0 = false;
        t.id = 0x9003;
        t.type = 2;
        t.count = 20;
        t.raw.assign(s.time.begin(), s.time.end());
        t.raw.push_back(0);
        h.exif.push_back(std::move(t));
    }
    if (!s.subsec.empty()) {
        raw::ExifTag t;
        t.ifd0 = false;
        t.id = 0x9291;
        t.type = 2;
        t.count = uint32_t(s.subsec.size() + 1);
        t.raw.assign(s.subsec.begin(), s.subsec.end());
        t.raw.push_back(0);
        h.exif.push_back(std::move(t));
    }
    return h;
}

Shot parse_line(const std::string& text) {
    std::vector<std::string> f;
    std::istringstream in(text.substr(0, text.find('\n')));
    for (std::string part; std::getline(in, part, '|');) f.push_back(part);
    if (f.size() != 6) throw std::runtime_error("not a stand-in photo");
    Shot s;
    s.time = f[0];
    s.subsec = f[1];
    s.make = f[2];
    s.model = f[3];
    s.w = std::stoi(f[4]);
    s.h = std::stoi(f[5]);
    return s;
}

// The stand-in reader: opens the file, reads the front (up to 64 KiB), parses the first line. Counts every path it is asked.
struct Reads {
    std::vector<fs::path> paths;
    size_t count() const { return paths.size(); }
    std::set<fs::path> distinct() const { return {paths.begin(), paths.end()}; }
};
HeaderReader reader_of(Reads& r) {
    return [&r](const fs::path& f) {
        r.paths.push_back(f);
        std::ifstream in(f, std::ios::binary);
        if (!in) throw std::runtime_error("cannot open");
        std::string front(65536, '\0');
        in.read(front.data(), std::streamsize(front.size()));
        front.resize(size_t(in.gcount()));
        return header_of(parse_line(front));
    };
}

fs::path make_photo(const fs::path& p, const Shot& s, size_t pad = 0) {
    fs::create_directories(p.parent_path());
    std::ofstream o(p, std::ios::binary | std::ios::trunc);
    o << s.line() << std::string(pad, 'x');
    return p;
}

// A photo the catalog lists with the old size and time (no file needed: it is missing); the entry as the index would hold it
MissingPhoto missing_at(const fs::path& p, const Shot& s, uint64_t size = 111, int64_t mtime = 222) {
    MissingPhoto m;
    m.photo = PhotoRef{p, size, mtime, 0};
    m.entry = index_entry_of(m.photo, header_of(s));
    return m;
}

RelinkCandidate cand_at(const fs::path& p, const Shot& s, bool in_catalog = false, bool untouched = false) {
    make_photo(p, s);
    return RelinkCandidate{photo_ref(p), in_catalog, untouched};
}

const std::atomic<bool> kGo{false}, kHalt{true};

std::set<std::wstring> names_of(const std::vector<PhotoRef>& v) {
    std::set<std::wstring> s;
    for (const PhotoRef& p : v) s.insert(p.path.filename().wstring());
    return s;
}

bool there(const fs::path& p) {
    std::error_code ec;
    return fs::exists(p, ec);
}

// An unplugged drive's letter: only asked about, never used
std::wstring free_letter() {   // the root of one
#ifdef _WIN32
    for (wchar_t c = L'Z'; c >= L'A'; --c)
        if (!there(fs::path(std::wstring(1, c) + L":\\"))) return std::wstring(1, c) + L":\\";
    return L"";
#else
    return L"/Volumes/otaru-test-no-drive/";
#endif
}

fs::path root_of(const QTemporaryDir& tmp) { return normal_path(fs::path(tmp.path().toStdWString())); }

fs::path dir(const fs::path& root, const wchar_t* name) {
    const fs::path d = root / name;
    fs::create_directories(d);
    return d;
}

void test_missing_basic(const fs::path& root) {
    const fs::path d = dir(root, L"missing_basic");
    std::vector<PhotoRef> photos;
    for (const wchar_t* n : {L"a.ARW", L"b.ARW", L"c.JPG"}) photos.push_back(photo_ref(make_photo(d / n, Shot{})));
    const PhotoRef gone1{d / L"gone.ARW", 1, 2, 0}, gone2{d / L"nodir" / L"deep" / L"x.ARW", 1, 2, 0};
    photos.push_back(gone1);
    photos.push_back(gone2);
    PhotoRef copy1 = gone1, copy2 = gone1;
    copy1.copy = 1;
    copy2.copy = 2;
    photos.push_back(copy1);
    photos.push_back(copy2);
    const auto got = missing_paths(photos, kGo);
    CHECK_EQ(got.size(), size_t(2));
    CHECK(got.count(normal_path(gone1.path).wstring()) == 1);
    CHECK(got.count(normal_path(gone2.path).wstring()) == 1);
}

void test_missing_root(const fs::path&) {
    const std::wstring letter = free_letter();
    if (letter.empty()) {
        std::printf("no free drive letter: missing_root skipped\n");
        return;
    }
    std::vector<PhotoRef> photos;
    for (int i = 0; i < 10000; ++i) photos.push_back(PhotoRef{fs::path(letter) / L"Photos" / L"trip" / (L"p" + std::to_wstring(i) + L".ARW"), 1, 2, 0});
    CHECK(!root_present(photos[0].path));
    const auto t = Clock::now();
    const auto got = missing_paths(photos, kGo);
    const double ms = ms_since(t);
    CHECK_EQ(got.size(), size_t(10000));
    std::printf("perf: missing_offline_ms=%.2f\n", ms);
    CHECK(ms <= 20);   // I1b (debug)
}

void test_missing_stop(const fs::path& root) {
    const fs::path d = dir(root, L"missing_stop");
    const std::vector<PhotoRef> photos{PhotoRef{d / L"gone.ARW", 1, 2, 0}};
    CHECK(missing_paths(photos, kHalt).empty());
    CHECK_EQ(missing_paths(photos, kGo).size(), size_t(1));
}

void test_scan_cap(const fs::path& root) {
    const fs::path d = dir(root, L"scan_cap");
    for (const wchar_t* sub : {L"f1", L"f2", L"f3"})
        for (int i = 0; i < 10; ++i) make_photo(d / sub / (L"p" + std::to_wstring(i) + L".ARW"), Shot{});
    bool capped = false;
    const auto few = scan_photos(d, true, kGo, 10, &capped);
    CHECK(capped);
    CHECK(few.size() <= 10);
    capped = true;
    const auto all = scan_photos(d, true, kGo, kRelinkScanMax, &capped);
    CHECK(!capped);
    CHECK_EQ(all.size(), size_t(30));
    const auto dflt = scan_photos(d, true, kGo);   // the default limit, no capped pointer
    CHECK_EQ(dflt.size(), size_t(30));
    for (const PhotoRef& p : all) CHECK(p.size == 0 && p.mtime_ms == 0);   // paths only: no stat per file
    // exactly as many entries as the limit is not capped (3 folders + 30 files = 33)
    capped = true;
    scan_photos(d, true, kGo, 33, &capped);
    CHECK(!capped);
    scan_photos(d, true, kGo, 32, &capped);
    CHECK(capped);
}

void test_scan_stop(const fs::path& root) {
    const fs::path d = dir(root, L"scan_stop");
    make_photo(d / L"a.ARW", Shot{});
    bool threw = false;
    std::vector<PhotoRef> v{PhotoRef{}};
    try {
        v = scan_photos(d, true, kHalt);
    } catch (...) {
        threw = true;
    }
    CHECK(!threw);
    CHECK(v.empty());
    threw = false;
    try {
        scan_photos(d / L"nope", true, kGo);
    } catch (const std::runtime_error&) {
        threw = true;
    }
    CHECK(threw);
}

void test_scan_hidden(const fs::path& root) {
    const fs::path d = dir(root, L"scan_hidden");
    make_photo(d / L"top.ARW", Shot{});
    make_photo(d / L"sub" / L"in.ARW", Shot{});
    make_photo(d / L"._x.ARW", Shot{});
    const fs::path hidden_file = make_photo(d / L"HIDDEN.ARW", Shot{});
    make_photo(d / L"HIDDENDIR" / L"IN.ARW", Shot{});
#ifdef _WIN32
    SetFileAttributesW(hidden_file.c_str(), FILE_ATTRIBUTE_HIDDEN);
    SetFileAttributesW((d / L"HIDDENDIR").c_str(), FILE_ATTRIBUTE_HIDDEN);
#else
    chflags(hidden_file.c_str(), UF_HIDDEN);
    chflags((d / L"HIDDENDIR").c_str(), UF_HIDDEN);
#endif
    CHECK((names_of(scan_photos(d, true, kGo)) == std::set<std::wstring>{L"top.ARW", L"in.ARW"}));
    CHECK((names_of(scan_photos(d, false, kGo)) == std::set<std::wstring>{L"top.ARW"}));
#ifdef _WIN32
    SetFileAttributesW(hidden_file.c_str(), FILE_ATTRIBUTE_NORMAL);
    SetFileAttributesW((d / L"HIDDENDIR").c_str(), FILE_ATTRIBUTE_NORMAL);
#endif
}

void test_scan_source_same(const fs::path& root) {
    const fs::path d = dir(root, L"scan_source_same");
    std::vector<PhotoRef> want;
    for (const wchar_t* n : {L"b.ARW", L"a.JPG", L"sub/c.ARW", L"sub/deep/d.ARW", L"z.ARW"}) want.push_back(photo_ref(make_photo(d / n, Shot{}, 7)));
    make_photo(d / L"notes.txt", Shot{});
    sort_by_folder_then_name(want);
    const auto got = scan_source(d, true, kGo);
    CHECK(got == want);   // size and time as photo_ref gives them
    CHECK(scan_photos(d, true, kGo).size() == want.size());
}

void test_not_photo(const fs::path& root) {
    const fs::path d = dir(root, L"not_photo");
    make_photo(d / L"a.ARW", Shot{});
    make_photo(d / L"notes.txt", Shot{});
    make_photo(d / L"clip.MP4", Shot{});
    CHECK((names_of(scan_photos(d, true, kGo)) == std::set<std::wstring>{L"a.ARW"}));
}

bool same_entry(const IndexEntry& a, const IndexEntry& b) {
    return a.photo == b.photo && a.taken == b.taken && a.subsec == b.subsec && a.flip == b.flip && a.width == b.width && a.height == b.height &&
           a.make == b.make && a.model == b.model && a.lens == b.lens && a.exposure_s == b.exposure_s && a.f_number == b.f_number &&
           a.focal_mm == b.focal_mm && a.iso == b.iso;
}

bool wait_idle(const FolderIndex& idx) {
    const auto end = Clock::now() + std::chrono::seconds(60);
    while (idx.busy()) {
        if (Clock::now() > end) return false;
        QThread::msleep(2);
    }
    return true;
}

void test_entry_of_same(const fs::path& root) {
    const fs::path d = dir(root, L"entry_of_same");
    const PhotoRef ref = photo_ref(make_photo(d / L"a.ARW", Shot{}));
    FolderIndex idx(fs::path{}, [](const fs::path&) { return header_of(Shot{}); });   // memory only
    idx.want({ref}, true);
    CHECK(wait_idle(idx));
    const auto got = idx.get(ref);
    CHECK(got.has_value());
    if (got) CHECK(same_entry(*got, index_entry_of(ref, header_of(Shot{}))));
    CHECK(index_entry_of(ref, header_of(Shot{})).taken_ms() != -1);
}

void test_index_keeps_missing(const fs::path& root) {
    const fs::path d = dir(root, L"index_keeps_missing");
    const fs::path old_dir = dir(d, L"old"), new_dir = dir(d, L"new"), index = d / L"index";
    const PhotoRef ref = photo_ref(make_photo(old_dir / L"a.ARW", Shot{}));
    {
        FolderIndex idx(index, [](const fs::path&) { return header_of(Shot{}); });
        idx.want({ref}, true);
        CHECK(wait_idle(idx));
        CHECK(idx.get(ref).has_value());
    }   // ~FolderIndex writes the shard
    fs::rename(old_dir / L"a.ARW", new_dir / L"a.ARW");   // the test's own file, as if moved in Explorer
    CHECK(!there(ref.path));
    FolderIndex again(index, [](const fs::path&) -> raw::RawHeader { throw std::runtime_error("must not read"); });
    const auto got = again.get(ref);   // the old PhotoRef: the old folder's shard
    CHECK(got.has_value());
    if (got) CHECK(same_entry(*got, index_entry_of(ref, header_of(Shot{}))));
}

void test_moved_same_shot(const fs::path& root) {
    const fs::path d = dir(root, L"moved_same_shot");
    Reads r;
    const auto m = missing_at(d / L"old" / L"DSC01234.ARW", Shot{});
    const auto c = cand_at(d / L"new" / L"DSC01234.ARW", Shot{});
    const auto plan = plan_relink({m}, {c}, reader_of(r), kGo);
    CHECK_EQ(plan.found.size(), size_t(1));
    if (plan.found.size() == 1) {
        CHECK(plan.found[0].from == m.photo);
        CHECK(plan.found[0].to == photo_ref(c.file.path));
        CHECK(!plan.found[0].merge);
    }
    CHECK(plan.ambiguous.empty() && plan.differs.empty() && plan.needs_locate.empty() && plan.blocked.empty() && plan.not_found.empty());
    CHECK_EQ(r.count(), size_t(1));
}

void test_name_case(const fs::path& root) {
    const fs::path d = dir(root, L"name_case");
    Reads r;
    const auto plan = plan_relink({missing_at(d / L"old" / L"dsc01234.arw", Shot{})}, {cand_at(d / L"new" / L"DSC01234.ARW", Shot{})}, reader_of(r), kGo);
    CHECK_EQ(plan.found.size(), size_t(1));
}

void test_ext_differs(const fs::path& root) {
    const fs::path d = dir(root, L"ext_differs");
    Reads r;
    const auto plan = plan_relink({missing_at(d / L"old" / L"DSC01234.ARW", Shot{})}, {cand_at(d / L"new" / L"DSC01234.JPG", Shot{})}, reader_of(r), kGo);
    CHECK_EQ(plan.not_found.size(), size_t(1));
    CHECK(plan.found.empty());
    CHECK_EQ(r.count(), size_t(0));
}

void test_size_time_differ_ok(const fs::path& root) {
    const fs::path d = dir(root, L"size_time_differ_ok");
    Reads r;
    const auto m = missing_at(d / L"old" / L"DSC01234.ARW", Shot{}, 5, 6);   // the catalog's old size and time
    make_photo(d / L"new" / L"DSC01234.ARW", Shot{}, 5000);                  // another size, another time
    const RelinkCandidate c{photo_ref(d / L"new" / L"DSC01234.ARW"), false, false};
    CHECK(c.file.size != 5 && c.file.mtime_ms != 6);
    CHECK_EQ(plan_relink({m}, {c}, reader_of(r), kGo).found.size(), size_t(1));
}

void test_renamed_not_found(const fs::path& root) {
    const fs::path d = dir(root, L"renamed_not_found");
    Reads r;
    const auto plan = plan_relink({missing_at(d / L"old" / L"DSC01234.ARW", Shot{})}, {cand_at(d / L"new" / L"DSC09999.ARW", Shot{})}, reader_of(r), kGo);
    CHECK_EQ(plan.not_found.size(), size_t(1));
    CHECK_EQ(r.count(), size_t(0));
}

void test_same_name_other_shot(const fs::path& root) {
    const fs::path d = dir(root, L"same_name_other_shot");
    Shot later;
    later.time = "2025:03:02 10:00:01";
    Shot other_model;
    other_model.model = "ILCE-1";
    Shot other_size;
    other_size.w = 6000;
    other_size.h = 4000;
    Shot other_make;
    other_make.make = "Fuji";
    int n = 0;
    for (const Shot& s : {later, other_model, other_size, other_make}) {
        Reads r;
        const fs::path sub = d / (L"case" + std::to_wstring(++n));
        const auto plan = plan_relink({missing_at(sub / L"old" / L"DSC01234.ARW", Shot{})}, {cand_at(sub / L"new" / L"DSC01234.ARW", s)}, reader_of(r), kGo);
        CHECK_EQ(plan.differs.size(), size_t(1));
        CHECK(plan.found.empty());
    }
}

void test_two_full_matches(const fs::path& root) {
    const fs::path d = dir(root, L"two_full_matches");
    Reads r;
    const auto plan = plan_relink({missing_at(d / L"A" / L"DSC01234.ARW", Shot{})},
                                  {cand_at(d / L"B" / L"photos" / L"DSC01234.ARW", Shot{}), cand_at(d / L"B" / L"backup" / L"DSC01234.ARW", Shot{})},
                                  reader_of(r), kGo);
    CHECK_EQ(plan.ambiguous.size(), size_t(1));
    CHECK(plan.found.empty());
}

void test_name_twins_one_shot(const fs::path& root) {
    const fs::path d = dir(root, L"name_twins_one_shot");
    Reads r;
    Shot other;
    other.model = "ILCE-1";
    const auto mine = cand_at(d / L"cam1" / L"DSC01234.ARW", Shot{});
    const auto theirs = cand_at(d / L"cam2" / L"DSC01234.ARW", other);
    const auto plan = plan_relink({missing_at(d / L"old" / L"DSC01234.ARW", Shot{})}, {theirs, mine}, reader_of(r), kGo);
    CHECK_EQ(plan.found.size(), size_t(1));
    if (plan.found.size() == 1) CHECK(plan.found[0].to.path == mine.file.path);
    CHECK_EQ(r.count(), size_t(2));
}

void test_one_to_one(const fs::path& root) {
    const fs::path d = dir(root, L"one_to_one");
    Reads r;
    const auto m1 = missing_at(d / L"old1" / L"DSC01234.ARW", Shot{});
    const auto m2 = missing_at(d / L"old2" / L"DSC01234.ARW", Shot{});
    const auto plan = plan_relink({m1, m2}, {cand_at(d / L"new" / L"DSC01234.ARW", Shot{})}, reader_of(r), kGo);
    CHECK_EQ(plan.ambiguous.size(), size_t(2));
    CHECK(plan.found.empty());
    CHECK_EQ(r.count(), size_t(1));   // read once for both
    if (plan.ambiguous.size() == 2) CHECK(plan.ambiguous[0] == m1.photo && plan.ambiguous[1] == m2.photo);
}

void test_no_entry_needs_locate(const fs::path& root) {
    const fs::path d = dir(root, L"no_entry");
    Reads r;
    MissingPhoto m = missing_at(d / L"old" / L"DSC01234.ARW", Shot{});
    m.entry.reset();
    const auto plan = plan_relink({m}, {cand_at(d / L"new" / L"DSC01234.ARW", Shot{})}, reader_of(r), kGo);
    CHECK_EQ(plan.needs_locate.size(), size_t(1));
    CHECK(plan.found.empty());
    CHECK_EQ(r.count(), size_t(0));
}

// The old folder is found in any case, not for ASCII letters only.
void test_pair_folder_case(const fs::path& root) {
    const fs::path d = dir(root, L"pair_case");
    Reads r;
    MissingPhoto m = missing_at(d / L"\u00C9t\u00E9" / L"DSC01234.ARW", Shot{});
    m.entry.reset();
    const auto pair = pair_folder(d / L"\u00E9T\u00C9", d / L"new", {m}, reader_of(r), [](const PhotoRef& p) { return RelinkCandidate{p, false, false}; });
    CHECK_EQ(pair.needs_locate.size(), size_t(1));   // 0: the photo was not seen as one of the folder's
}

void test_no_time_needs_locate(const fs::path& root) {
    const fs::path d = dir(root, L"no_time");
    Reads r;
    Shot none;
    none.time = "";
    const MissingPhoto m = missing_at(d / L"old" / L"DSC01234.ARW", none);
    CHECK(m.entry && m.entry->taken_ms() == -1 && !usable(*m.entry));
    const auto plan = plan_relink({m}, {cand_at(d / L"new" / L"DSC01234.ARW", none)}, reader_of(r), kGo);
    CHECK_EQ(plan.needs_locate.size(), size_t(1));
    CHECK(plan.found.empty());
    CHECK_EQ(r.count(), size_t(0));
}

void test_unreadable_candidate(const fs::path& root) {
    const fs::path d = dir(root, L"unreadable");
    Reads r;
    const RelinkCandidate c{PhotoRef{d / L"new" / L"DSC01234.ARW", 9, 9, 0}, false, false};   // no such file: the stand-in throws
    const auto plan = plan_relink({missing_at(d / L"old" / L"DSC01234.ARW", Shot{})}, {c}, reader_of(r), kGo);
    CHECK_EQ(plan.differs.size(), size_t(1));
    CHECK(!read_entry(c.file, reader_of(r)).has_value());
}

void test_reads_only_names(const fs::path& root) {
    const fs::path d = dir(root, L"reads_only_names");
    Reads r;
    std::vector<MissingPhoto> missing;
    std::vector<RelinkCandidate> cands;
    std::set<fs::path> want;
    for (int i = 0; i < 3; ++i) {
        const std::wstring name = L"WANT" + std::to_wstring(i) + L".ARW";
        Shot s;
        s.time = "2025:03:02 10:00:0" + std::to_string(i);
        missing.push_back(missing_at(d / L"old" / name, s));
        cands.push_back(cand_at(d / L"new" / name, s));
        want.insert(cands.back().file.path);
    }
    for (int i = 0; i < 997; ++i) cands.push_back(RelinkCandidate{PhotoRef{d / L"other" / (L"n" + std::to_wstring(i) + L".ARW"), 0, 0, 0}, false, false});
    const auto plan = plan_relink(missing, cands, reader_of(r), kGo);
    CHECK_EQ(plan.found.size(), size_t(3));
    CHECK_EQ(r.count(), size_t(3));
    CHECK(r.distinct() == want);
}

void test_merge_flags(const fs::path& root) {
    const fs::path d = dir(root, L"merge_flags");
    const auto m = missing_at(d / L"old" / L"DSC01234.ARW", Shot{});
    Reads r;
    const auto untouched = plan_relink({m}, {cand_at(d / L"n1" / L"DSC01234.ARW", Shot{}, true, true)}, reader_of(r), kGo);
    CHECK_EQ(untouched.found.size(), size_t(1));
    if (untouched.found.size() == 1) CHECK(untouched.found[0].merge);
    const auto touched = plan_relink({m}, {cand_at(d / L"n2" / L"DSC01234.ARW", Shot{}, true, false)}, reader_of(r), kGo);
    CHECK_EQ(touched.blocked.size(), size_t(1));
    CHECK(touched.found.empty());
    const auto fresh = plan_relink({m}, {cand_at(d / L"n3" / L"DSC01234.ARW", Shot{}, false, false)}, reader_of(r), kGo);
    CHECK_EQ(fresh.found.size(), size_t(1));
    if (fresh.found.size() == 1) CHECK(!fresh.found[0].merge);
}

// An unknown value never counts as a match: a missing photo with one is needs_locate (no header read), a file with one is not the same shot.
void test_unknown_values(const fs::path& root) {
    Shot no_make, no_model, no_size, no_subsec;
    no_make.make = "";
    no_model.model = "";
    no_size.w = 0;
    no_size.h = 0;
    no_subsec.subsec = "";
    CHECK(!usable(index_entry_of(PhotoRef{}, header_of(no_make))) && !usable(index_entry_of(PhotoRef{}, header_of(no_model))) &&
          !usable(index_entry_of(PhotoRef{}, header_of(no_size))) && !usable(index_entry_of(PhotoRef{}, header_of(no_subsec))) &&
          usable(index_entry_of(PhotoRef{}, header_of(Shot{}))));
    const std::pair<const char*, Shot> cases[] = {{"make", no_make}, {"model", no_model}, {"size", no_size}, {"subsec", no_subsec}};
    for (const auto& [what, bad] : cases) {
        const fs::path d = dir(root, L"unknown_values") / fs::path(what);
        // unknown on the missing side (and the file shows the same unknown, or is complete): needs_locate, nothing read
        for (const Shot& file : {bad, Shot{}}) {
            Reads r;
            const fs::path sub = d / (file.line() == bad.line() ? L"both" : L"missing_only");
            const auto plan = plan_relink({missing_at(sub / L"old" / L"DSC01234.ARW", bad)}, {cand_at(sub / L"new" / L"DSC01234.ARW", file)}, reader_of(r), kGo);
            CHECK_EQ(plan.needs_locate.size(), size_t(1));
            CHECK(plan.found.empty() && plan.differs.empty());
            CHECK_EQ(r.count(), size_t(0));
            // the same through pair_folder
            Reads rp;
            const auto pair = pair_folder(sub / L"old", sub / L"new", {missing_at(sub / L"old" / L"DSC01234.ARW", bad)}, reader_of(rp),
                                          [](const PhotoRef& p) { return RelinkCandidate{p, false, false}; });
            CHECK_EQ(pair.needs_locate.size(), size_t(1));
            CHECK(pair.found.empty());
            CHECK_EQ(rp.count(), size_t(0));
        }
        // unknown only on the file's side: the file is read and is not the same shot
        {
            Reads r;
            const fs::path sub = d / L"file_only";
            const auto plan = plan_relink({missing_at(sub / L"old" / L"DSC01234.ARW", Shot{})}, {cand_at(sub / L"new" / L"DSC01234.ARW", bad)}, reader_of(r), kGo);
            CHECK_EQ(plan.differs.size(), size_t(1));
            CHECK(plan.found.empty());
            CHECK_EQ(r.count(), size_t(1));
            Reads rp;
            const auto pair = pair_folder(sub / L"old", sub / L"new", {missing_at(sub / L"old" / L"DSC01234.ARW", Shot{})}, reader_of(rp),
                                          [](const PhotoRef& p) { return RelinkCandidate{p, false, false}; });
            CHECK_EQ(pair.differs.size(), size_t(1));
            CHECK(pair.found.empty());
        }
    }
    // control: all known on both sides links, through both
    const fs::path sub = dir(root, L"unknown_values") / L"control";
    Reads r;
    CHECK_EQ(plan_relink({missing_at(sub / L"old" / L"DSC01234.ARW", Shot{})}, {cand_at(sub / L"new" / L"DSC01234.ARW", Shot{})}, reader_of(r), kGo).found.size(), size_t(1));
    CHECK_EQ(pair_folder(sub / L"old", sub / L"new", {missing_at(sub / L"old" / L"DSC01234.ARW", Shot{})}, reader_of(r),
                         [](const PhotoRef& p) { return RelinkCandidate{p, false, false}; }).found.size(), size_t(1));
    // two shots of the same whole second differ in the ms
    IndexEntry a = index_entry_of(PhotoRef{}, header_of(Shot{})), b = a;
    b.subsec = "124";
    CHECK(same_shot(a, a) && !same_shot(a, b));
}

void test_differences() {
    IndexEntry m = index_entry_of(PhotoRef{L"C:\\a.ARW", 1, 2, 0}, header_of(Shot{}));
    m.subsec = "382";
    CHECK(shot_differences(m, m).empty());
    CHECK(shot_differences(m, std::optional<IndexEntry>(m)).empty());
    IndexEntry f = m;
    f.taken = "2025-03-02 10:05:02";
    f.subsec = "100";
    f.model = "ILCE-1";
    f.width = 6000;
    f.height = 4000;
    const auto all = shot_differences(m, f);
    CHECK_EQ(all.size(), size_t(3));
    if (all.size() == 3) {
        CHECK(all[0] == L"taken 2025-03-02 10:00:00.382 / 10:05:02.100");
        CHECK(all[1] == L"camera ILCE-7M4 / ILCE-1");
        CHECK(all[2] == L"size 7008\u00D74672 / 6000\u00D74000");
    }
    IndexEntry only_size = m;
    only_size.width = 6000;
    const auto one = shot_differences(m, only_size);
    CHECK_EQ(one.size(), size_t(1));
    if (one.size() == 1) CHECK(one[0].rfind(L"size ", 0) == 0);
    IndexEntry other_day = m;
    other_day.taken = "2025-03-03 10:00:00";
    const auto day = shot_differences(m, other_day);
    CHECK_EQ(day.size(), size_t(1));
    if (day.size() == 1) CHECK(day[0] == L"taken 2025-03-02 10:00:00.382 / 2025-03-03 10:00:00.382");
    const auto unknown = shot_differences(m, std::nullopt);
    CHECK_EQ(unknown.size(), size_t(3));
    for (const std::wstring& line : unknown) CHECK(line.size() > 7 && line.substr(line.size() - 7) == L"unknown");
    IndexEntry bare;   // nothing stored: nothing to differ
    CHECK(shot_differences(bare, std::nullopt).empty());
    CHECK(same_shot(m, m) && !same_shot(m, f) && !same_shot(bare, bare));
}

// Files made at <base>\<rel> for a missing photo at <old>\<rel>
void test_pair_basic(const fs::path& root) {
    const fs::path d = dir(root, L"pair_basic");
    const fs::path F = d / L"F", G = d / L"G";
    std::vector<MissingPhoto> missing;
    std::vector<fs::path> targets;
    int n = 0;
    for (const fs::path& rel : {fs::path(L"a.ARW"), fs::path(L"b.ARW"), fs::path(L"sub") / L"c.ARW"}) {
        Shot s;
        s.time = "2025:03:02 10:00:0" + std::to_string(++n);
        missing.push_back(missing_at(F / rel, s));
        targets.push_back(make_photo(G / rel, s));
    }
    make_photo(G / L"other.ARW", Shot{});   // never read: G is not listed
    Reads r;
    std::set<fs::path> marked;
    const auto plan = pair_folder(F, G, missing, reader_of(r), [&](const PhotoRef& p) {
        marked.insert(p.path);
        return RelinkCandidate{p, false, false};
    });
    CHECK_EQ(plan.found.size(), size_t(3));
    CHECK_EQ(r.count(), size_t(3));
    CHECK((r.distinct() == std::set<fs::path>(targets.begin(), targets.end())));
    CHECK((marked == std::set<fs::path>(targets.begin(), targets.end())));
    for (size_t i = 0; i < plan.found.size() && i < 3; ++i) {
        CHECK(plan.found[i].from == missing[i].photo);
        CHECK(plan.found[i].to.path == targets[i]);
    }
}

void test_pair_checks_each(const fs::path& root) {
    const fs::path d = dir(root, L"pair_checks_each");
    const fs::path F = d / L"F" / L"trip", G = d / L"G";
    Shot sa, sb, sc, sd;
    sa.time = "2025:03:02 10:00:01";
    sb.time = "2025:03:02 10:00:02";
    sc.time = "2025:03:02 10:00:03";
    sd.time = "2025:03:02 10:00:04";
    Shot sb_other = sb;
    sb_other.model = "ILCE-1";
    make_photo(G / L"a.ARW", sa);
    make_photo(G / L"b.ARW", sb_other);   // another photo at the same place
    // G\sub\c.ARW is not there
    make_photo(G / L"d.ARW", sd);
    make_photo(G / L"up.ARW", sa);        // the missing one above F has a file at G too
    MissingPhoto md = missing_at(F / L"d.ARW", sd);
    md.entry.reset();                      // no index entry
    const MissingPhoto above = missing_at(d / L"F" / L"up.ARW", sa);   // above F: not a target
    Reads r;
    const auto plan = pair_folder(F, G, {missing_at(F / L"a.ARW", sa), missing_at(F / L"b.ARW", sb), missing_at(F / L"sub" / L"c.ARW", sc), md, above}, reader_of(r),
                                  [](const PhotoRef& p) { return RelinkCandidate{p, false, false}; });
    CHECK_EQ(plan.found.size(), size_t(1));
    CHECK_EQ(plan.differs.size(), size_t(1));
    CHECK_EQ(plan.not_found.size(), size_t(1));
    CHECK_EQ(plan.needs_locate.size(), size_t(1));
    CHECK(plan.ambiguous.empty() && plan.blocked.empty());
    CHECK_EQ(r.count(), size_t(2));   // a and b only: c is not there, d has no entry, up is above F
    // a catalog photo with its own work blocks, an untouched one merges
    const auto blocked = pair_folder(F, G, {missing_at(F / L"a.ARW", sa)}, reader_of(r), [](const PhotoRef& p) { return RelinkCandidate{p, true, false}; });
    CHECK_EQ(blocked.blocked.size(), size_t(1));
    const auto merged = pair_folder(F, G, {missing_at(F / L"a.ARW", sa)}, reader_of(r), [](const PhotoRef& p) { return RelinkCandidate{p, true, true}; });
    CHECK(merged.found.size() == 1 && merged.found[0].merge);
}

void test_nearest_folder(const fs::path& root) {
    const fs::path d = dir(root, L"nearest");
    fs::create_directories(d / L"a");
    CHECK(nearest_existing_folder(d / L"a" / L"b" / L"c" / L"x.ARW") == d / L"a");
    CHECK(nearest_existing_folder(d / L"a" / L"x.ARW") == d / L"a");
    const std::wstring letter = free_letter();
    if (!letter.empty()) {
#ifdef _WIN32   // on a Mac the folder above an unplugged disk, /Volumes, is still there
        CHECK(nearest_existing_folder(fs::path(letter) / L"Photos" / L"trip" / L"x.ARW").empty());
#endif
        CHECK(!root_present(fs::path(letter) / L"Photos" / L"x.ARW"));
    }
    CHECK(root_present(d / L"a" / L"x.ARW"));
}

double median3(double a, double b, double c) {
    std::array<double, 3> v{a, b, c};
    std::sort(v.begin(), v.end());
    return v[1];
}

void test_perf(const fs::path& root) {
    const fs::path d = dir(root, L"perf");
    // B2's tree: 200 folders, 20,000 photo-named files of 1..4096 bytes
    std::vector<fs::path> files;
    files.reserve(20000);
    for (int k = 0; k < 200; ++k)
        for (int j = 0; j < 100; ++j) {
            const fs::path p = d / (L"d" + std::to_wstring(k)) / (L"p" + std::to_wstring(k) + L"_" + std::to_wstring(j) + L".ARW");
            if (j == 0) fs::create_directories(p.parent_path());
            files.push_back(p);
        }
    // 50 files whose names the missing photos share; they hold a header, the others one byte of filler
    std::vector<MissingPhoto> missing;
    for (size_t i = 0; i < files.size(); ++i) {
        std::ofstream o(files[i], std::ios::binary);
        if (i % 400 == 0 && missing.size() < 50) {
            Shot s;
            s.time = "2025:03:02 10:00:00";
            s.model = "M" + std::to_string(i);
            o << s.line();
            missing.push_back(missing_at(d / L"old" / files[i].filename(), s));
        } else {
            o << std::string(1 + (i * 37) % 4096, 'x');
        }
    }
    for (int i = 0; missing.size() < 2000; ++i) missing.push_back(missing_at(d / L"old" / (L"gone" + std::to_wstring(i) + L".ARW"), Shot{}));
    CHECK_EQ(missing.size(), size_t(2000));

    // B1 / I1: 10,000 paths, half there, half not
    std::vector<PhotoRef> probe;
    for (size_t i = 0; i < 5000; ++i) probe.push_back(PhotoRef{files[i * 4], 1, 2, 0});
    for (size_t i = 0; i < 5000; ++i) probe.push_back(PhotoRef{files[i * 4].parent_path() / (L"no_" + std::to_wstring(i) + L".ARW"), 1, 2, 0});
    const auto b1 = [&] {
        const auto t = Clock::now();
        size_t n = 0;
        for (const PhotoRef& p : probe) {
            std::error_code ec;
            n += fs::exists(p.path, ec) ? 1 : 0;
        }
        CHECK_EQ(n, size_t(5000));
        return ms_since(t);
    };
    const auto i1 = [&] {
        const auto t = Clock::now();
        const auto got = missing_paths(probe, kGo);
        CHECK_EQ(got.size(), size_t(5000));
        return ms_since(t);
    };
    const auto b2 = [&] {
        const auto t = Clock::now();
        size_t n = 0;
        for (const auto& e : fs::recursive_directory_iterator(d)) n += e.path().filename().native().size() > 0 ? 1 : 0;
        CHECK(n >= 20000);
        return ms_since(t);
    };
    double plan_ms = 0;
    size_t reads = 0;
    const auto i2 = [&] {
        Reads r;
        const auto t = Clock::now();
        std::vector<RelinkCandidate> cands;
        // only the new tree: old\ has no files, but scan it all the same (the tree is what B2 walks)
        for (const PhotoRef& p : scan_photos(d, true, kGo)) cands.push_back(RelinkCandidate{p, false, false});
        const auto tp = Clock::now();
        const auto plan = plan_relink(missing, cands, reader_of(r), kGo);
        plan_ms = ms_since(tp);
        reads = r.count();
        CHECK_EQ(plan.found.size() + plan.differs.size() + plan.ambiguous.size(), size_t(50));
        return ms_since(t);
    };
    double vb1[3], vi1[3], vb2[3], vi2[3];
    vb1[0] = b1(); vi1[0] = i1();   // B I
    vi1[1] = i1(); vb1[1] = b1();   // I B
    vb1[2] = b1(); vi1[2] = i1();   // B I
    vb2[0] = b2(); vi2[0] = i2();
    vi2[1] = i2(); vb2[1] = b2();
    vb2[2] = b2(); vi2[2] = i2();
    const double b1m = median3(vb1[0], vb1[1], vb1[2]), i1m = median3(vi1[0], vi1[1], vi1[2]);
    const double b2m = median3(vb2[0], vb2[1], vb2[2]), i2m = median3(vi2[0], vi2[1], vi2[2]);
    std::printf("perf: b1_ms=%.1f i1_ms=%.1f i1_over_b1=%.2f b2_ms=%.1f i2_ms=%.1f i2_over_b2=%.2f plan_ms=%.1f reads=%zu\n", b1m, i1m, i1m / b1m, b2m, i2m,
                i2m / b2m, plan_ms, reads);
    CHECK_EQ(reads, size_t(50));
    CHECK(plan_ms <= 100);   // debug gate; the multiples are Task 6's, in release
}

void test_perf_pair(const fs::path& root) {
    const fs::path d = dir(root, L"perf_pair");
    const fs::path F = d / L"F", G = d / L"G";
    constexpr int kN = 3708;
    std::vector<MissingPhoto> missing;
    std::vector<fs::path> targets;
    fs::create_directories(G);
    for (int i = 0; i < kN; ++i) {
        char t[32];
        std::snprintf(t, sizeof t, "2025:03:02 %02d:%02d:%02d", (i / 3600) % 24, (i / 60) % 60, i % 60);
        Shot s;
        s.time = t;
        const std::wstring name = L"p" + std::to_wstring(i) + L".ARW";
        missing.push_back(missing_at(F / name, s));
        targets.push_back(make_photo(G / name, s, 4096));
    }
    double vb[3], vi[3];
    size_t found = 0;
    const auto b4 = [&] {
        Reads r;
        const auto rd = reader_of(r);
        const auto t = Clock::now();
        for (const fs::path& p : targets) (void)read_entry(PhotoRef{p, 0, 0, 0}, rd);
        return ms_since(t);
    };
    const auto i6 = [&] {
        Reads r;
        const auto t = Clock::now();
        found = pair_folder(F, G, missing, reader_of(r), [](const PhotoRef& p) { return RelinkCandidate{p, false, false}; }).found.size();
        return ms_since(t);
    };
    vb[0] = b4(); vi[0] = i6();
    vi[1] = i6(); vb[1] = b4();
    vb[2] = b4(); vi[2] = i6();
    const double b = median3(vb[0], vb[1], vb[2]), i = median3(vi[0], vi[1], vi[2]);
    std::printf("perf: b4_ms=%.1f i6_ms=%.1f i6_over_b4=%.2f\n", b, i, i / b);
    CHECK_EQ(found, size_t(kN));
}

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QTemporaryDir tmp;
    if (!tmp.isValid()) return 2;
    const fs::path root = root_of(tmp);
    if (argc > 1 && std::strcmp(argv[1], "--pair-perf") == 0) {
        test_perf_pair(root);
        return check_result();
    }
    test_missing_basic(root);
    test_missing_root(root);
    test_missing_stop(root);
    test_scan_cap(root);
    test_scan_stop(root);
    test_scan_hidden(root);
    test_scan_source_same(root);
    test_not_photo(root);
    test_entry_of_same(root);
    test_index_keeps_missing(root);
    test_moved_same_shot(root);
    test_name_case(root);
    test_ext_differs(root);
    test_size_time_differ_ok(root);
    test_renamed_not_found(root);
    test_same_name_other_shot(root);
    test_two_full_matches(root);
    test_name_twins_one_shot(root);
    test_one_to_one(root);
    test_no_entry_needs_locate(root);
    test_pair_folder_case(root);
    test_no_time_needs_locate(root);
    test_unreadable_candidate(root);
    test_reads_only_names(root);
    test_merge_flags(root);
    test_unknown_values(root);
    test_differences();
    test_pair_basic(root);
    test_pair_checks_each(root);
    test_nearest_folder(root);
    test_perf(root);
    return check_result();
}
