// app_import_copy (plan 27 task 1, R2, R6, R7, I3; Review Focus 1, 3, 4, 5): crc32c, head_tail_hash, copy_verified and
// removable_drives. Synthetic files in a QTemporaryDir (%TEMP%) only; no real photo folder, no removable drive's contents.
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#include <cerrno>
#endif

#include <QDate>
#include <QDateTime>
#include <QTemporaryDir>

#include "app/catalog.hpp"
#include "app/import_copy.hpp"
#include "app/library.hpp"
#include "app/platform.hpp"
#include "app/strings.hpp"
#include "tests/check.hpp"

using namespace otaru::app;
namespace fs = std::filesystem;

namespace {

#ifndef _WIN32
// The Mac's file flags in Windows' words: read-only is "immutable" (cannot be removed), hidden is hidden
constexpr uint32_t FILE_ATTRIBUTE_READONLY = UF_IMMUTABLE, FILE_ATTRIBUTE_HIDDEN = UF_HIDDEN, FILE_ATTRIBUTE_NORMAL = 0,
                   INVALID_FILE_ATTRIBUTES = ~0u;
constexpr uint32_t ERROR_ALREADY_EXISTS = 10000 + EEXIST, ERROR_FILE_EXISTS = 80;   // platform_mac.mm's codes
using DWORD = uint32_t;
int SetFileAttributesW(const char* file, uint32_t flags) { return chflags(file, flags) == 0; }
DWORD GetFileAttributesW(const char* file) {
    struct stat s;
    return stat(file, &s) == 0 ? s.st_flags : INVALID_FILE_ATTRIBUTES;
}
#endif

constexpr uint64_t kMiB = 1024 * 1024;
const fs::file_time_type kOldTime = fs::file_time_type::clock::now() - std::chrono::hours(24 * 400);   // not "now"

std::string pattern(uint64_t n, uint32_t seed) {   // deterministic, every 8-byte word different
    std::string s(n, '\0');
    uint32_t x = seed * 2654435761u + 1;
    for (auto& c : s) {
        x = x * 1664525u + 1013904223u;
        c = char(x >> 24);
    }
    return s;
}

void write_file(const fs::path& p, const std::string& bytes) {
    std::ofstream o(p, std::ios::binary | std::ios::trunc);
    o.write(bytes.data(), std::streamsize(bytes.size()));
}

std::string read_file(const fs::path& p) {
    std::ifstream i(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(i), std::istreambuf_iterator<char>()};
}

std::span<const std::byte> bytes_of(const std::string& s) { return std::as_bytes(std::span(s.data(), s.size())); }

fs::path part_of(const fs::path& dst) {
    fs::path p = dst;
    return p += L".otaru-part";
}

bool there(const fs::path& p) {
    std::error_code ec;
    return fs::exists(p, ec);
}

const char* name_of(CopyOutcome o) {
    switch (o) {
        case CopyOutcome::Copied: return "Copied";
        case CopyOutcome::Cancelled: return "Cancelled";
        case CopyOutcome::SourceFailed: return "SourceFailed";
        case CopyOutcome::TargetFailed: return "TargetFailed";
        case CopyOutcome::Mismatch: return "Mismatch";
        case CopyOutcome::TargetExists: return "TargetExists";
    }
    return "?";
}

fs::path new_dir(const fs::path& root, const wchar_t* name) {
    const fs::path d = root / name;
    fs::create_directories(d);
    return d;
}

fs::path make_source(const fs::path& dir, const wchar_t* name, uint64_t size, uint32_t seed) {
    const fs::path p = dir / name;
    write_file(p, pattern(size, seed));
    fs::last_write_time(p, kOldTime);
    return p;
}

// The outcome, and neither the target nor its temp left (every outcome but Copied, R7).
void check_nothing_left(const CopyResult& r, CopyOutcome want, const fs::path& dst) {
    if (r.outcome != want) std::fprintf(stderr, "  outcome %s, want %s\n", name_of(r.outcome), name_of(want));
    CHECK(r.outcome == want);
    CHECK(!there(dst));
    CHECK(!there(part_of(dst)));
}

void test_crc32c_kat() {
    CHECK_EQ(crc32c(bytes_of("123456789")), 0xE3069283u);
    CHECK_EQ(crc32c({}), 0u);
    CHECK_EQ(crc32c({}, 0x12345678u), 0x12345678u);
    const std::string s = pattern(1000, 7);
    const uint32_t whole = crc32c(bytes_of(s));
    for (size_t cut : {size_t(0), size_t(1), size_t(7), size_t(8), size_t(9), size_t(500), size_t(999), size_t(1000)}) {
        const auto a = bytes_of(s).first(cut), b = bytes_of(s).subspan(cut);
        CHECK_EQ(crc32c(b, crc32c(a)), whole);
    }
    std::string t = s;
    t[123] ^= 1;
    CHECK(crc32c(bytes_of(t)) != whole);
}

void test_head_tail(const fs::path& root) {
    const fs::path d = new_dir(root, L"head_tail");
    const std::string small = pattern(100 * 1024, 1);
    write_file(d / L"small.bin", small);
    CHECK_EQ(head_tail_hash(d / L"small.bin"), fnv1a64(small));   // under 128 KiB: the whole file once
    const std::string edge = pattern(128 * 1024, 3);   // exactly 128 KiB: head + tail is the whole file once
    write_file(d / L"edge.bin", edge);
    CHECK_EQ(head_tail_hash(d / L"edge.bin"), fnv1a64(edge));

    std::string big = pattern(300 * 1024, 2);
    write_file(d / L"big.bin", big);
    const uint64_t h = head_tail_hash(d / L"big.bin");
    CHECK_EQ(h, fnv1a64(big.substr(0, 64 * 1024) + big.substr(big.size() - 64 * 1024)));
    big[150 * 1024] ^= 0x5a;   // the middle
    write_file(d / L"big.bin", big);
    CHECK_EQ(head_tail_hash(d / L"big.bin"), h);
    big.back() ^= 0x5a;   // the last byte
    write_file(d / L"big.bin", big);
    CHECK(head_tail_hash(d / L"big.bin") != h);
    big[0] ^= 0x5a;   // and the first
    write_file(d / L"big.bin", big);
    CHECK(head_tail_hash(d / L"big.bin") != h);

    bool threw = false;
    try {
        head_tail_hash(d / L"missing.bin");
    } catch (const std::runtime_error&) {
        threw = true;
    }
    CHECK(threw);
}

void test_copy_sizes(const fs::path& root) {
    const fs::path s = new_dir(root, L"sizes_src"), t = new_dir(root, L"sizes_dst");
    uint32_t seed = 10;
    for (uint64_t size : {uint64_t(0), uint64_t(1), 4 * kMiB - 1, 4 * kMiB, 4 * kMiB + 1, 9 * kMiB + 3}) {
        const std::wstring name = L"IMG_" + std::to_wstring(size) + L".ARW";
        const fs::path src = make_source(s, name.c_str(), size, ++seed);
        const fs::path dst = t / name;
        uint64_t chunks = 0, last = 0;
        CopyHooks hooks;
        hooks.on_chunk = [&](uint64_t done) {
            ++chunks;
            last = done;
            return true;
        };
        const CopyResult r = copy_verified(src, dst, hooks);
        if (r.outcome != CopyOutcome::Copied)
            std::fprintf(stderr, "  size %llu: %s error %u\n", (unsigned long long)size, name_of(r.outcome), r.error);
        CHECK(r.outcome == CopyOutcome::Copied);
        CHECK_EQ(r.error, 0u);
        CHECK_EQ(r.bytes, size);
        CHECK(there(dst));
        CHECK(read_file(dst) == read_file(src));
        CHECK(there(dst) && fs::last_write_time(dst) == fs::last_write_time(src));
        CHECK(!there(part_of(dst)));
        CHECK_EQ(chunks, (size + 4 * kMiB - 1) / (4 * kMiB));   // one call per 4 MiB chunk written
        CHECK_EQ(last, size);
    }
    // A camera's "protect" (read-only) is not carried over (R7); the source is still read.
    const fs::path ro = make_source(s, L"PROTECT.JPG", 5000, 99);
    SetFileAttributesW(ro.c_str(), FILE_ATTRIBUTE_READONLY);
    const CopyResult r = copy_verified(ro, t / L"PROTECT.JPG");
    CHECK(r.outcome == CopyOutcome::Copied);
    const DWORD a = GetFileAttributesW((t / L"PROTECT.JPG").c_str());
    CHECK(a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_READONLY));
    CHECK(GetFileAttributesW(ro.c_str()) & FILE_ATTRIBUTE_READONLY);   // the source as it was
    SetFileAttributesW(ro.c_str(), FILE_ATTRIBUTE_NORMAL);
    // A Korean folder and name (사진\테스트.ARW), source and target; head_tail_hash reads both through the wide path.
    const wchar_t* ko_dir = L"\uC0AC\uC9C4";
    const wchar_t* ko_name = L"\uD14C\uC2A4\uD2B8.ARW";
    const fs::path ko_src = make_source(new_dir(s, ko_dir), ko_name, 4 * kMiB + 1, 98);
    const fs::path ko_dst = new_dir(t, ko_dir) / ko_name;
    const CopyResult k = copy_verified(ko_src, ko_dst);
    CHECK(k.outcome == CopyOutcome::Copied);
    CHECK(read_file(ko_dst) == read_file(ko_src));
    CHECK(there(ko_dst) && fs::last_write_time(ko_dst) == fs::last_write_time(ko_src));
    CHECK(!there(part_of(ko_dst)));
    CHECK_EQ(head_tail_hash(ko_dst), head_tail_hash(ko_src));
}

struct Snapshot {
    std::set<std::wstring> names;
    std::vector<std::string> bytes;
    std::vector<fs::file_time_type> times;
    std::vector<DWORD> attributes;
    bool operator==(const Snapshot&) const = default;
};

Snapshot snapshot(const fs::path& dir) {
    Snapshot s;
    for (const auto& e : fs::directory_iterator(dir)) s.names.insert(e.path().filename().wstring());
    for (const auto& n : s.names) {
        s.bytes.push_back(read_file(dir / n));
        s.times.push_back(fs::last_write_time(dir / n));
        s.attributes.push_back(GetFileAttributesW((dir / n).c_str()));
    }
    return s;
}

void test_source_untouched(const fs::path& root) {
    const fs::path s = new_dir(root, L"untouched_src"), t = new_dir(root, L"untouched_dst");
    make_source(s, L"DSC00001.ARW", 9 * kMiB + 3, 21);
    make_source(s, L"DSC00002.JPG", 300 * 1024, 22);
    make_source(s, L"DSC00003.ARW", 0, 23);
    const Snapshot before = snapshot(s);
    for (const auto& n : before.names) CHECK(copy_verified(s / n, t / n).outcome == CopyOutcome::Copied);
    // and the failing paths too: a cancel, a read fault, a mismatch
    CopyHooks cancel;
    cancel.on_chunk = [](uint64_t) { return false; };
    CHECK(copy_verified(s / L"DSC00001.ARW", t / L"c.ARW", cancel).outcome == CopyOutcome::Cancelled);
    CopyHooks fault;
    fault.fault = [](bool write, uint64_t) { return write ? 0u : 1167u; };
    CHECK(copy_verified(s / L"DSC00001.ARW", t / L"f.ARW", fault).outcome == CopyOutcome::SourceFailed);
    CopyHooks tamper;
    tamper.tamper = [](std::span<std::byte> b, uint64_t) { b[0] ^= std::byte{1}; };
    CHECK(copy_verified(s / L"DSC00002.JPG", t / L"m.JPG", tamper).outcome == CopyOutcome::Mismatch);
    CHECK(snapshot(s) == before);
    CHECK(snapshot(t).names == before.names);   // the three copies, no temp, nothing else
}

void test_never_overwrite(const fs::path& root) {
    const fs::path s = new_dir(root, L"overwrite_src"), t = new_dir(root, L"overwrite_dst");
    const fs::path src = make_source(s, L"DSC00001.ARW", 5 * kMiB, 31);
    const fs::path dst = t / L"DSC00001.ARW";
    write_file(dst, "another camera's photo");
    const fs::file_time_type when = fs::last_write_time(dst);
    bool hooked = false;
    CopyHooks hooks;
    hooks.on_chunk = [&](uint64_t) { return hooked = true; };
    const CopyResult r = copy_verified(src, dst, hooks);
    CHECK(r.outcome == CopyOutcome::TargetExists);
    CHECK(r.error != 0u);
    CHECK(!r.text.empty());
    CHECK(!hooked);   // nothing written
    CHECK_EQ(read_file(dst), std::string("another camera's photo"));
    CHECK(fs::last_write_time(dst) == when);
    CHECK(!there(part_of(dst)));
}

// Review I1: the name appears after the pre-check (another program, the same moment): the final rename must refuse it.
void test_rename_race(const fs::path& root) {
    const fs::path s = new_dir(root, L"race_src"), t = new_dir(root, L"race_dst");
    const fs::path src = make_source(s, L"DSC00001.ARW", 9 * kMiB + 3, 35);
    const fs::path dst = t / L"DSC00001.ARW";
    const std::string theirs = "a photo another program wrote meanwhile";
    int calls = 0;
    CopyHooks hooks;
    hooks.on_chunk = [&](uint64_t) {
        if (++calls == 1) write_file(dst, theirs);
        return true;
    };
    const CopyResult r = copy_verified(src, dst, hooks);
    if (r.outcome != CopyOutcome::TargetExists) std::fprintf(stderr, "  outcome %s, want TargetExists\n", name_of(r.outcome));
    CHECK(r.outcome == CopyOutcome::TargetExists);
    CHECK(r.error == ERROR_ALREADY_EXISTS || r.error == ERROR_FILE_EXISTS);
    CHECK_EQ(read_file(dst), theirs);
    CHECK(!there(part_of(dst)));
    CHECK(!r.temp_left);
}

// Review I2: the temp cannot be deleted (made read-only from the hook; FILE_WRITE_ATTRIBUTES is not blocked by our no-share
// handle): temp_left, a note in text, dst still absent. The test then clears and removes that temp itself.
void test_temp_left(const fs::path& root) {
    const fs::path s = new_dir(root, L"left_src"), t = new_dir(root, L"left_dst");
    const fs::path src = make_source(s, L"DSC00001.ARW", 9 * kMiB, 45);
    const fs::path dst = t / L"DSC00001.ARW";
    bool pinned = false;
    CopyHooks hooks;
    hooks.on_chunk = [&](uint64_t) {
        pinned = SetFileAttributesW(part_of(dst).c_str(), FILE_ATTRIBUTE_READONLY) != 0;
        return false;   // cancel: the temp must now be deleted, and cannot be
    };
    const CopyResult r = copy_verified(src, dst, hooks);
    CHECK(pinned);
    CHECK(r.outcome == CopyOutcome::Cancelled);
    CHECK(r.temp_left);
    CHECK(!r.temp_note.empty());
    CHECK(r.text.empty());   // the note is kept out of the text
    CHECK(there(part_of(dst)));
    CHECK(!there(dst));
    SetFileAttributesW(part_of(dst).c_str(), FILE_ATTRIBUTE_NORMAL);
    std::error_code ec;
    fs::remove(part_of(dst), ec);
    // and an ordinary failure leaves no temp and says so
    CopyHooks cancel;
    cancel.on_chunk = [](uint64_t) { return false; };
    const CopyResult c = copy_verified(src, dst, cancel);
    CHECK(c.outcome == CopyOutcome::Cancelled);
    CHECK(!c.temp_left);
    CHECK(c.text.empty());
}

void test_cancel(const fs::path& root) {
    const fs::path s = new_dir(root, L"cancel_src"), t = new_dir(root, L"cancel_dst");
    const fs::path src = make_source(s, L"DSC00001.ARW", 9 * kMiB, 41);
    const fs::path dst = t / L"DSC00001.ARW";
    int calls = 0;
    uint64_t at = 0;
    CopyHooks hooks;
    hooks.on_chunk = [&](uint64_t done) {
        ++calls;
        at = done;
        return false;
    };
    const CopyResult r = copy_verified(src, dst, hooks);
    check_nothing_left(r, CopyOutcome::Cancelled, dst);
    CHECK_EQ(calls, 1);
    CHECK_EQ(at, 4 * kMiB);
    CHECK(fs::is_empty(t));
}

void test_fault_read(const fs::path& root) {
    const fs::path s = new_dir(root, L"fault_read_src"), t = new_dir(root, L"fault_read_dst");
    const fs::path src = make_source(s, L"DSC00001.ARW", 9 * kMiB + 3, 51);
    const fs::path dst = t / L"DSC00001.ARW";
    std::vector<std::pair<bool, uint64_t>> asked;
    CopyHooks hooks;
    hooks.fault = [&](bool write, uint64_t at) {
        asked.emplace_back(write, at);
        return !write && at == 4 * kMiB ? 1167u : 0u;   // ERROR_DEVICE_NOT_CONNECTED: the card pulled out
    };
    const CopyResult r = copy_verified(src, dst, hooks);
    check_nothing_left(r, CopyOutcome::SourceFailed, dst);
    CHECK_EQ(r.error, 1167u);
    CHECK(!r.text.empty());
    CHECK((asked == std::vector<std::pair<bool, uint64_t>>{{false, 0}, {true, 0}, {false, 4 * kMiB}}));
    CHECK(fs::is_empty(t));
}

void test_fault_disk_full(const fs::path& root) {
    const fs::path s = new_dir(root, L"disk_full_src"), t = new_dir(root, L"disk_full_dst");
    const fs::path src = make_source(s, L"DSC00001.ARW", 9 * kMiB + 3, 61);
    const fs::path dst = t / L"DSC00001.ARW";
    CopyHooks hooks;
    hooks.fault = [](bool write, uint64_t at) { return write && at == 0 ? 112u : 0u; };   // ERROR_DISK_FULL
    const CopyResult r = copy_verified(src, dst, hooks);
    check_nothing_left(r, CopyOutcome::TargetFailed, dst);
    CHECK_EQ(r.error, 112u);
    CHECK(!r.text.empty());
    CHECK(fs::is_empty(t));
}

void test_mismatch(const fs::path& root) {
    const fs::path s = new_dir(root, L"mismatch_src"), t = new_dir(root, L"mismatch_dst");
    const fs::path src = make_source(s, L"DSC00001.ARW", 9 * kMiB + 3, 71);
    const fs::path dst = t / L"DSC00001.ARW";
    CopyHooks hooks;
    hooks.tamper = [](std::span<std::byte> b, uint64_t at) {
        if (at == 0) b[12345] ^= std::byte{0x10};
    };
    const CopyResult r = copy_verified(src, dst, hooks);
    check_nothing_left(r, CopyOutcome::Mismatch, dst);
    CHECK(r.text == L"size/CRC mismatch");
    CHECK(fs::is_empty(t));
}

void test_stale_part(const fs::path& root) {
    const fs::path s = new_dir(root, L"stale_src"), t = new_dir(root, L"stale_dst");
    const fs::path src = make_source(s, L"DSC00001.ARW", 4 * kMiB + 1, 81);
    const fs::path dst = t / L"DSC00001.ARW";
    write_file(part_of(dst), pattern(6 * kMiB, 82));   // a crashed import's leftover, longer than the photo
    const CopyResult r = copy_verified(src, dst);
    CHECK(r.outcome == CopyOutcome::Copied);
    CHECK(read_file(dst) == read_file(src));
    CHECK(!there(part_of(dst)));
}

void test_drives() {
    std::vector<Drive> v;
    bool threw = false;
    try {
        v = removable_drives();
    } catch (...) {
        threw = true;
    }
    CHECK(!threw);
    std::wstring last;
    for (const Drive& d : v) {
        const std::wstring r = d.root.wstring();
#ifdef _WIN32
        CHECK(r.size() == 3 && r[0] >= L'A' && r[0] <= L'Z' && r[1] == L':' && r[2] == L'\\');
        CHECK(r > last);   // drive letter order
        std::printf("removable drive: %c:\\\n", char(r.empty() ? '?' : r[0]));
#else
        CHECK(d.root.is_absolute());
#endif
        last = r;
    }
    std::printf("removable drives: %zu\n", v.size());
}

void test_perf() {
    const std::string buf = pattern(256 * kMiB, 91);
    std::vector<double> gbps;
    uint32_t sink = 0;
    for (int i = 0; i < 3; ++i) {
        const auto t0 = std::chrono::steady_clock::now();
        sink ^= crc32c(bytes_of(buf));
        const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        gbps.push_back(double(buf.size()) / 1e9 / s);
    }
    std::sort(gbps.begin(), gbps.end());
    std::printf("perf: crc32c_gbps=%.2f (crc %08x)\n", gbps[1], unsigned(sink));
}

// ---- plan 27 task 2: the import model (synthetic cards in the QTemporaryDir only) ----

using Taken = std::function<std::optional<int64_t>(const fs::path&)>;

int64_t ms_at(int y, int mo, int d, int hour = 12) {
    return int64_t(QDate(1970, 1, 1).daysTo(QDate(y, mo, d))) * 86'400'000 + int64_t(hour) * 3'600'000;
}

void set_mtime_ms(const fs::path& p, int64_t ms) {
    fs::last_write_time(p, fs::file_time_type::clock::from_sys(std::chrono::sys_time<std::chrono::milliseconds>(std::chrono::milliseconds(ms))));
}

// A photo on the "card": synthetic bytes, an old fixed time (unless mtime_ms is given).
PhotoRef put(const fs::path& dir, const wchar_t* name, uint64_t size, uint32_t seed, int64_t mtime_ms = -1) {
    fs::create_directories(dir);
    const fs::path p = dir / name;
    write_file(p, pattern(size, seed));
    if (mtime_ms >= 0) set_mtime_ms(p, mtime_ms);
    else fs::last_write_time(p, kOldTime);
    return photo_ref(p);
}

// The taken times the test says, by file name; counts the questions.
struct FakeTaken {
    std::map<std::wstring, int64_t> by_name;
    mutable std::map<std::wstring, int> asked;
    Taken fn() const {
        return [this](const fs::path& p) -> std::optional<int64_t> {
            ++asked[p.filename().wstring()];
            const auto it = by_name.find(p.filename().wstring());
            if (it == by_name.end()) return std::nullopt;
            return it->second;
        };
    }
    int total() const {
        int n = 0;
        for (const auto& [k, v] : asked) n += v;
        return n;
    }
};

const ImportItem* item_of(const std::vector<ImportItem>& v, const fs::path& src) {
    for (const ImportItem& i : v)
        if (i.src.path == src) return &i;
    return nullptr;
}

std::set<std::wstring> names_of(const std::vector<PhotoRef>& v) {
    std::set<std::wstring> s;
    for (const PhotoRef& p : v) s.insert(p.path.filename().wstring());
    return s;
}

// Every file and folder under dir (relative path -> bytes, mtime) for the "nothing changed" checks.
struct Tree {
    std::map<std::wstring, std::pair<std::string, fs::file_time_type>> files;
    std::set<std::wstring> folders;
    bool operator==(const Tree&) const = default;
};
Tree tree_of(const fs::path& dir) {
    Tree t;
    for (const auto& e : fs::recursive_directory_iterator(dir)) {
        const std::wstring rel = e.path().lexically_relative(dir).wstring();
        if (e.is_directory()) t.folders.insert(rel);
        else t.files[rel] = {read_file(e.path()), fs::last_write_time(e.path())};
    }
    return t;
}
bool any_part_file(const fs::path& dir) {
    for (const auto& e : fs::recursive_directory_iterator(dir))
        if (e.path().extension() == L".otaru-part") return true;
    return false;
}

void test_scan(const fs::path& root) {
    const fs::path card = new_dir(root, L"scan_card");
    put(card, L"TOP.ARW", 100, 1);
    put(card / L"DCIM", L"MID.ARW", 100, 2);
    put(card / L"DCIM" / L"100TEST", L"A.ARW", 100, 3);
    put(card / L"DCIM" / L"100TEST", L"B.JPG", 100, 4);
    put(card / L"DCIM" / L"100TEST", L"._x.ARW", 100, 5);   // an AppleDouble side file
    put(card / L"DCIM" / L"100TEST", L"CLIP.MP4", 100, 6);
    put(card / L"DCIM" / L"100TEST", L"NOTES.TXT", 100, 7);
    const PhotoRef hidden_file = put(card / L"DCIM", L"HIDDEN.ARW", 100, 8);
    SetFileAttributesW(hidden_file.path.c_str(), FILE_ATTRIBUTE_HIDDEN);
    put(card / L"HIDDENDIR", L"IN.ARW", 100, 9);
    SetFileAttributesW((card / L"HIDDENDIR").c_str(), FILE_ATTRIBUTE_HIDDEN);
    const std::atomic<bool> go{false}, halt{true};
    const auto all = scan_source(card, true, go);
    CHECK((names_of(all) == std::set<std::wstring>{L"TOP.ARW", L"MID.ARW", L"A.ARW", L"B.JPG"}));
    CHECK_EQ(all.size(), size_t(4));
    for (const PhotoRef& p : all) CHECK(p == photo_ref(p.path));
    CHECK((names_of(scan_source(card, false, go)) == std::set<std::wstring>{L"TOP.ARW"}));
    CHECK(scan_source(card, true, halt).empty());
    bool threw = false;
    try {
        scan_source(card / L"nope", true, go);
    } catch (const std::runtime_error&) {
        threw = true;
    }
    CHECK(threw);
    SetFileAttributesW(hidden_file.path.c_str(), FILE_ATTRIBUTE_NORMAL);
    SetFileAttributesW((card / L"HIDDENDIR").c_str(), FILE_ATTRIBUTE_NORMAL);
}

void test_picked(const fs::path& root) {
    const fs::path d = new_dir(root, L"picked");
    const PhotoRef b = put(d, L"B.JPG", 50, 1), a = put(d, L"A.ARW", 60, 2);
    write_file(d / L"notes.txt", "x");
    size_t skipped = 99;
    const auto got = picked_photos({a.path, d / L"notes.txt", b.path, d / L"C.ARW"}, &skipped);
    CHECK_EQ(got.size(), size_t(2));
    CHECK(got.size() == 2 && got[0] == a && got[1] == b);   // in the given order
    CHECK_EQ(skipped, size_t(2));
    CHECK(picked_photos({}, &skipped).empty() && skipped == 0);
}

void test_free_name(const fs::path& root) {
    const fs::path d = new_dir(root, L"free_name");
    const auto none = [](const fs::path&) { return false; };
    CHECK(free_name(d / L"A.ARW", none) == d / L"A.ARW");
    write_file(d / L"A.ARW", "x");
    CHECK(free_name(d / L"A.ARW", none) == d / L"A-2.ARW");
    write_file(d / L"A-2.ARW", "x");
    CHECK(free_name(d / L"A.ARW", none) == d / L"A-3.ARW");
    const auto three = [&](const fs::path& p) { return p == d / L"A-3.ARW"; };
    CHECK(free_name(d / L"A.ARW", three) == d / L"A-4.ARW");
    CHECK(free_name(d / L"B.JPG", [&](const fs::path& p) { return p == d / L"B.JPG"; }) == d / L"B-2.JPG");
    CHECK(free_name(d / L"noext", [&](const fs::path& p) { return p == d / L"noext"; }) == d / L"noext-2");
    CHECK(date_folder(int32_t(ms_at(2026, 12, 20) / 86'400'000)) == fs::path(L"2026") / L"2026-12-20");
    CHECK(date_folder(int32_t(ms_at(2026, 1, 5) / 86'400'000)) == fs::path(L"2026") / L"2026-01-05");
}

void test_same_photo(const fs::path& root) {
    const fs::path d = new_dir(root, L"same");
    const PhotoRef a = put(d / L"x", L"A.ARW", 3000, 1, ms_at(2026, 1, 1));
    PhotoRef b = put(d / L"y", L"a.arw", 3000, 1, ms_at(2026, 1, 1));   // same bytes, name case differs, same time
    CHECK(same_photo(a, b));
    PhotoRef c = put(d / L"z", L"A.ARW", 3000, 1, ms_at(2026, 1, 1, 21));   // same bytes, 9 h later (a FAT card in another time zone)
    CHECK(same_photo(a, c));
    PhotoRef e = put(d / L"w", L"A.ARW", 3000, 2, ms_at(2026, 1, 1, 21));   // other bytes
    CHECK(!same_photo(a, e));
    CHECK(!same_photo(a, put(d / L"v", L"B.ARW", 3000, 1, ms_at(2026, 1, 1))));   // other name
    CHECK(!same_photo(a, put(d / L"u", L"A.ARW", 3001, 1, ms_at(2026, 1, 1))));   // other size
    PhotoRef gone = c;
    gone.path = d / L"nope" / L"A.ARW";   // unreadable: the hash cannot be read, the times differ
    CHECK(!same_photo(a, gone));
}

void test_targets_by_date(const fs::path& root) {
    const fs::path card = root / L"targets_card", dest = new_dir(root, L"targets_dest");
    const PhotoRef a = put(card, L"A.ARW", 100, 1), b = put(card, L"B.ARW", 100, 2);
    const PhotoRef c = put(card, L"C.JPG", 100, 3, QDate(2025, 3, 5).startOfDay().addSecs(12 * 3600).toMSecsSinceEpoch());
    FakeTaken t;
    t.by_name = {{L"A.ARW", ms_at(2026, 12, 20, 9)}, {L"B.ARW", ms_at(2026, 12, 21, 1)}};
    ImportOptions o;
    o.dest = dest;
    o.organize = Organize::ByDate;   // the default is OneFolder since the owner's H3
    const auto items = plan_import({b, a, c}, o, {}, t.fn());
    CHECK_EQ(items.size(), size_t(3));
    CHECK(item_of(items, a.path) && item_of(items, a.path)->target == dest / L"2026" / L"2026-12-20" / L"A.ARW");
    CHECK(item_of(items, b.path) && item_of(items, b.path)->target == dest / L"2026" / L"2026-12-21" / L"B.ARW");
    CHECK(item_of(items, c.path) && item_of(items, c.path)->target == dest / L"2025" / L"2025-03-05" / L"C.JPG");   // no time: the mtime's local date
    CHECK(item_of(items, a.path) && item_of(items, a.path)->taken_ms == ms_at(2026, 12, 20, 9));
    CHECK(item_of(items, c.path) && item_of(items, c.path)->taken_ms == -1);
    // the order: (day, taken_ms, name): the 2025 photo, then 12-20, then 12-21
    CHECK(items.size() == 3 && items[0].src.path == c.path && items[1].src.path == a.path && items[2].src.path == b.path);
    CHECK(bytes_to_copy(items) == 300);
    o.organize = Organize::OneFolder;
    const auto one = plan_import({a, b, c}, o, {}, t.fn());
    CHECK(item_of(one, a.path) && item_of(one, a.path)->target == dest / L"A.ARW");
    CHECK(item_of(one, c.path) && item_of(one, c.path)->target == dest / L"C.JPG");
}

void test_taken_only_by_date(const fs::path& root) {
    const fs::path card = root / L"asked_card", dest = new_dir(root, L"asked_dest");
    const std::vector<PhotoRef> found = {put(card, L"A.ARW", 100, 1), put(card, L"B.ARW", 100, 2), put(card, L"C.ARW", 100, 3)};
    FakeTaken t;
    ImportOptions o;
    o.dest = dest;
    o.organize = Organize::OneFolder;
    plan_import(found, o, {}, t.fn());
    CHECK_EQ(t.total(), 0);
    o.mode = ImportMode::Add;
    o.organize = Organize::ByDate;
    plan_import(found, o, {}, t.fn());
    CHECK_EQ(t.total(), 0);
    o.mode = ImportMode::Copy;
    plan_import(found, o, {}, t.fn());
    CHECK_EQ(t.total(), 3);
    for (const auto& [name, n] : t.asked) CHECK_EQ(n, 1);
}

void test_collision_suffix(const fs::path& root) {
    const fs::path card1 = root / L"coll_card1", card2 = root / L"coll_card2", dest = new_dir(root, L"coll_dest");
    FakeTaken t;
    t.by_name = {{L"A.ARW", ms_at(2026, 12, 20, 9)}, {L"a.arw", ms_at(2026, 12, 20, 10)}};
    ImportOptions o;
    o.dest = dest;
    o.organize = Organize::ByDate;
    {   // the destination already has another photo of that name
        const PhotoRef src = put(card1, L"A.ARW", 2000, 1, ms_at(2026, 12, 20, 9));
        const fs::path day = dest / L"2026" / L"2026-12-20";
        put(day, L"A.ARW", 2000, 2, ms_at(2024, 5, 5));   // same size, other bytes and time
        const auto items = plan_import({src}, o, {}, t.fn());
        CHECK(items.size() == 1 && items[0].state == ItemState::New && items[0].target == day / L"A-2.ARW");
    }
    // two sources of one day with the same name and other bytes: the first keeps the name, the second gets -2 (case ignored)
    fs::remove_all(dest);
    fs::create_directories(dest);
    const PhotoRef one = put(card1, L"A.ARW", 2000, 11, ms_at(2026, 12, 20, 9));
    const PhotoRef two = put(card2, L"a.arw", 2000, 12, ms_at(2026, 12, 20, 10));
    auto items = plan_import({two, one}, o, {}, t.fn());
    const fs::path day = dest / L"2026" / L"2026-12-20";
    CHECK(items.size() == 2 && items[0].src.path == one.path && items[0].target == day / L"A.ARW");
    CHECK(items.size() == 2 && items[1].src.path == two.path && items[1].target == day / L"a-2.arw");
    // a copy run: both files exist, one pair in renamed
    const ImportResult r = run_import(items, o, [](const ImportProgress&) { return true; });
    CHECK_EQ(r.copied, size_t(2));
    CHECK(r.renamed.size() == 1 && r.renamed[0].first == two.path && r.renamed[0].second == day / L"a-2.arw");
    CHECK(read_file(day / L"A.ARW") == pattern(2000, 11) && read_file(day / L"a-2.arw") == pattern(2000, 12));
    // the same two sources again: both are in the destination already (the numbered one too), nothing is copied or numbered again
    items = plan_import({one, two}, o, {}, t.fn());
    CHECK(items.size() == 2 && items[0].state == ItemState::InDestination && items[1].state == ItemState::InDestination);
    CHECK(items.size() == 2 && items[0].target == day / L"A.ARW" && items[1].target == day / L"a-2.arw");
}

void test_states(const fs::path& root) {
    const fs::path card = root / L"states_card", dest = new_dir(root, L"states_dest"), cat = new_dir(root, L"states_cat");
    const PhotoRef in_dest = put(card, L"D1.ARW", 1500, 1, ms_at(2026, 12, 20, 8));
    const PhotoRef in_cat = put(card, L"C1.ARW", 1500, 2, ms_at(2026, 12, 20, 8));
    const PhotoRef only_copy = put(card, L"V1.ARW", 1500, 3, ms_at(2026, 12, 20, 8));
    const PhotoRef fresh = put(card, L"N1.ARW", 1500, 4, ms_at(2026, 12, 20, 8));
    const PhotoRef dup1 = put(card / L"a", L"P1.ARW", 1500, 5, ms_at(2026, 12, 20, 8));
    const PhotoRef dup2 = put(card / L"b", L"P1.ARW", 1500, 5, ms_at(2026, 12, 20, 8));   // the same photo twice (the card's two folders)
    FakeTaken t;
    t.by_name = {{L"D1.ARW", ms_at(2026, 12, 20, 8)}, {L"C1.ARW", ms_at(2026, 12, 20, 8)}, {L"V1.ARW", ms_at(2026, 12, 20, 8)},
                 {L"N1.ARW", ms_at(2026, 12, 20, 8)}, {L"P1.ARW", ms_at(2026, 12, 20, 8)}};
    ImportOptions o;
    o.dest = dest;
    o.organize = Organize::ByDate;
    const fs::path day = dest / L"2026" / L"2026-12-20";
    const PhotoRef there_already = put(day, L"D1.ARW", 1500, 1, ms_at(2026, 12, 20, 8));   // what Explorer copied
    PhotoRef master = in_cat;
    master.path = cat / L"C1.ARW";   // the catalog's own file: same name, size, time
    master.mtime_ms = in_cat.mtime_ms;
    PhotoRef vcopy = only_copy;
    vcopy.copy = 1;   // only a virtual copy of V1 is in the catalog
    const auto items = plan_import({in_dest, in_cat, only_copy, fresh, dup1, dup2}, o, {master, vcopy}, t.fn());
    CHECK_EQ(items.size(), size_t(6));
    const auto state = [&](const PhotoRef& p) { return item_of(items, p.path) ? item_of(items, p.path)->state : ItemState(99); };
    CHECK(state(in_dest) == ItemState::InDestination);
    CHECK(item_of(items, in_dest.path) && item_of(items, in_dest.path)->target == there_already.path);
    CHECK(state(in_cat) == ItemState::InCatalog);
    CHECK(state(only_copy) == ItemState::New);   // a virtual copy does not count
    CHECK(state(fresh) == ItemState::New);
    CHECK(state(dup1) == ItemState::New);
    CHECK(state(dup2) == ItemState::Duplicate);   // the second of two
    CHECK_EQ(bytes_to_copy(items), uint64_t(3 * 1500));   // V1, N1, P1
    // run: InCatalog and Duplicate are not copied, InDestination is reused
    const ImportResult r = run_import(items, o, [](const ImportProgress&) { return true; });
    CHECK_EQ(r.copied, size_t(3));
    CHECK_EQ(r.reused, size_t(1));
    CHECK_EQ(r.ready.size(), size_t(4));
    CHECK(!there(day / L"C1.ARW"));
    CHECK(!there(day / L"P1-2.ARW"));
    CHECK(r.failed.empty() && r.stop == ImportStop::Finished);
}

void test_tz_shift(const fs::path& root) {
    const fs::path card = root / L"tz_card", dest = new_dir(root, L"tz_dest"), cat = root / L"tz_cat";
    const PhotoRef src = put(card, L"A.ARW", 400 * 1024, 7, ms_at(2026, 12, 20, 12));
    const PhotoRef same_bytes = put(cat, L"A.ARW", 400 * 1024, 7, ms_at(2026, 12, 20, 21));   // 9 h later
    const PhotoRef other = put(card, L"B.ARW", 400 * 1024, 8, ms_at(2026, 12, 20, 12));
    PhotoRef changed = put(cat, L"B.ARW", 400 * 1024, 8, ms_at(2026, 12, 20, 21));
    std::string bytes = read_file(changed.path);
    bytes[10] ^= 0x33;   // the first 64 KiB differ
    write_file(changed.path, bytes);
    set_mtime_ms(changed.path, ms_at(2026, 12, 20, 21));
    changed = photo_ref(changed.path);
    FakeTaken t;
    ImportOptions o;
    o.dest = dest;
    const auto items = plan_import({src, other}, o, {same_bytes, changed}, t.fn());
    CHECK(item_of(items, src.path) && item_of(items, src.path)->state == ItemState::InCatalog);
    CHECK(item_of(items, other.path) && item_of(items, other.path)->state == ItemState::New);
}

void test_add_mode(const fs::path& root) {
    const fs::path card = root / L"add_card";
    const PhotoRef a = put(card, L"A.ARW", 300, 1), b = put(card, L"B.ARW", 300, 2);
    ImportOptions o;
    o.mode = ImportMode::Add;
    o.dest = root / L"add_dest_that_is_not_there";
    FakeTaken t;
    auto items = plan_import({a, b}, o, {a}, t.fn());
    CHECK_EQ(items.size(), size_t(2));
    CHECK(item_of(items, a.path) && item_of(items, a.path)->state == ItemState::InCatalog);
    CHECK(item_of(items, b.path) && item_of(items, b.path)->state == ItemState::New && item_of(items, b.path)->target == b.path);
    for (const ImportItem& i : items) CHECK(i.state != ItemState::InDestination);
    CHECK_EQ(bytes_to_copy(items), uint64_t(0));
    const ImportResult r = run_import(items, o, [](const ImportProgress&) { return true; });
    CHECK(r.ready.size() == 1 && r.ready[0] == b && r.copied == 0 && r.stop == ImportStop::Finished);
    CHECK(!there(o.dest));
}

// Four photos of one day (so the plan order is by time), sources small: one chunk each.
struct Card {
    fs::path card, dest;
    std::vector<PhotoRef> found;
    FakeTaken taken;
    ImportOptions opts;
    std::vector<ImportItem> items;
};
Card make_card(const fs::path& root, const wchar_t* name, int n, bool two_days = false) {
    Card c;
    c.card = root / (std::wstring(name) + L"_card");
    c.dest = new_dir(root, (std::wstring(name) + L"_dest").c_str());
    for (int i = 0; i < n; ++i) {
        const std::wstring f = L"IMG_" + std::to_wstring(1000 + i) + L".ARW";
        c.found.push_back(put(c.card / L"DCIM" / L"100TEST", f.c_str(), 2000 + 100 * uint64_t(i), 40 + uint32_t(i), ms_at(2026, 12, 20, 8 + i)));
        c.taken.by_name[f] = two_days && i == n - 1 ? ms_at(2026, 12, 21, 9) : ms_at(2026, 12, 20, 8 + i);
    }
    c.opts.dest = c.dest;
    c.opts.organize = Organize::ByDate;
    c.items = plan_import(c.found, c.opts, {}, c.taken.fn());
    return c;
}
auto always() { return [](const ImportProgress&) { return true; }; }

void test_run_copy(const fs::path& root) {
    Card c = make_card(root, L"run", 4);
    // IMG_1002 is in the destination already (Explorer copied it)
    const fs::path day = c.dest / L"2026" / L"2026-12-20";
    put(day, L"IMG_1002.ARW", 2200, 42, ms_at(2026, 12, 20, 10));
    c.items = plan_import(c.found, c.opts, {}, c.taken.fn());
    const Tree before = tree_of(c.card);
    std::vector<ImportProgress> seen;
    const ImportResult r = run_import(c.items, c.opts, [&](const ImportProgress& p) { return seen.push_back(p), true; });
    CHECK(r.stop == ImportStop::Finished);
    CHECK_EQ(r.copied, size_t(3));
    CHECK_EQ(r.reused, size_t(1));
    CHECK_EQ(r.not_done, size_t(0));
    CHECK(r.failed.empty() && r.renamed.empty() && r.temp_left.empty());
    CHECK_EQ(r.ready.size(), size_t(4));
    for (size_t i = 0; i < r.ready.size() && i < c.items.size(); ++i) {
        CHECK(r.ready[i] == photo_ref(c.items[i].target));
        CHECK(r.ready[i].mtime_ms == c.items[i].src.mtime_ms);   // the copy has the original's time
        CHECK(read_file(c.items[i].target) == read_file(c.items[i].src.path));
    }
    CHECK(fs::is_directory(day));
    CHECK_EQ(r.bytes, uint64_t(2000 + 2100 + 2300));
    CHECK(!seen.empty());
    if (!seen.empty()) {
        CHECK_EQ(seen.back().bytes_done, seen.back().bytes_total);
        CHECK_EQ(seen.back().bytes_total, bytes_to_copy(c.items));
        CHECK(seen.back().done == seen.back().total);
    }
    CHECK(r.ms >= 0);
    // source_untouched (Review Focus 4): bytes, times and the folder listing of the card are as they were
    CHECK(tree_of(c.card) == before);
}

void test_item_throws(const fs::path& root) {   // memory runs out in one photo: that photo failed, the others are copied, the program goes on
    Card c = make_card(root, L"throws", 3);
    int reads = 0;
    CopyHooks h;
    h.fault = [&](bool write, uint64_t at) -> uint32_t {
        if (!write && at == 0 && ++reads == 2) throw std::bad_alloc();
        return 0;
    };
    const ImportResult r = run_import(c.items, c.opts, always(), h);
    CHECK(r.stop == ImportStop::Finished);
    CHECK_EQ(r.copied, size_t(2));
    CHECK(r.failed.size() == 1 && r.failed[0].file == c.items[1].src.path && !r.failed[0].why.empty());
    CHECK(!there(c.items[1].target) && there(c.items[2].target));
}

void test_stop_source_gone(const fs::path& root) {
    Card c = make_card(root, L"gone", 4);
    int reads = 0;
    CopyHooks h;
    h.fault = [&](bool write, uint64_t at) { return !write && at == 0 && ++reads == 2 ? 1167u : 0u; };
    const Tree before = tree_of(c.card);
    const ImportResult r = run_import(c.items, c.opts, always(), h);
    CHECK(r.stop == ImportStop::SourceGone);
    CHECK_EQ(r.copied, size_t(1));
    CHECK_EQ(r.not_done, size_t(3));   // the second, and the two after it
    CHECK(r.failed.empty());           // the reason for the stop, not a failure of that photo
    CHECK_EQ(r.ready.size(), size_t(1));
    CHECK(!any_part_file(c.dest));
    CHECK(!there(c.items[1].target));
    CHECK(tree_of(c.card) == before);
}

// M3: the reader is unplugged and its letter is gone: the open fails with PATH_NOT_FOUND, not one of R8's codes; the root is gone, so it is one stop
void test_stop_root_gone(const fs::path& root) {
    Card c = make_card(root, L"rootgone", 3);
#ifdef _WIN32
    wchar_t letter = 0;
    for (wchar_t l = L'Z'; l >= L'D' && !letter; --l)
        if (!there(fs::path(std::wstring(1, l) + L":\\"))) letter = l;
    if (!letter) return;   // every letter is in use: nothing to test with
    for (ImportItem& i : c.items) i.src.path = fs::path(std::wstring(1, letter) + L":\\DCIM\\100TEST\\" + i.src.path.filename().wstring());
#else
    for (ImportItem& i : c.items) i.src.path = fs::path("/Volumes/otaru-test-no-such-card/DCIM/100TEST") / i.src.path.filename();
#endif
    const ImportResult r = run_import(c.items, c.opts, always());
    CHECK(r.stop == ImportStop::SourceGone);
    CHECK_EQ(r.copied, size_t(0));
    CHECK_EQ(r.not_done, size_t(3));
    CHECK(r.failed.empty());
    CHECK(!any_part_file(c.dest));
}

void test_stop_disk_full(const fs::path& root) {
    Card c = make_card(root, L"full", 4);
    int writes = 0;
    CopyHooks h;
    h.fault = [&](bool write, uint64_t at) { return write && at == 0 && ++writes == 2 ? 112u : 0u; };
    const ImportResult r = run_import(c.items, c.opts, always(), h);
    CHECK(r.stop == ImportStop::DiskFull);
    CHECK_EQ(r.copied, size_t(1));
    CHECK_EQ(r.not_done, size_t(3));
    CHECK(r.failed.empty());
    CHECK_EQ(r.ready.size(), size_t(1));
    CHECK(!any_part_file(c.dest));
    CHECK(!there(c.items[1].target));
    // ERROR_HANDLE_DISK_FULL (39) too
    Card d = make_card(root, L"full39", 3);
    int w2 = 0;
    CopyHooks h2;
    h2.fault = [&](bool write, uint64_t at) { return write && at == 0 && ++w2 == 1 ? 39u : 0u; };
    const ImportResult r2 = run_import(d.items, d.opts, always(), h2);
    CHECK(r2.stop == ImportStop::DiskFull && r2.copied == 0 && r2.not_done == 3 && r2.ready.empty());
}

void test_one_fails(const fs::path& root) {
    Card c = make_card(root, L"fails", 4);
    int reads = 0;
    CopyHooks h;
    h.fault = [&](bool write, uint64_t at) { return !write && at == 0 && ++reads == 2 ? 23u : 0u; };   // ERROR_CRC
    const ImportResult r = run_import(c.items, c.opts, always(), h);
    CHECK(r.stop == ImportStop::Finished);
    CHECK_EQ(r.copied, size_t(3));
    CHECK_EQ(r.not_done, size_t(0));
    CHECK_EQ(r.failed.size(), size_t(1));
    if (r.failed.size() == 1) {
        CHECK(r.failed[0].file == c.items[1].src.path);
        CHECK(r.failed[0].why.find(L"Could not read the photo") == 0);
        CHECK(r.failed[0].why.size() > 26);   // the system's text follows
    }
    CHECK(!there(c.items[1].target));
    CHECK(there(c.items[2].target) && there(c.items[3].target) && there(c.items[0].target));
    CHECK_EQ(r.ready.size(), size_t(3));
    CHECK(!any_part_file(c.dest));
}

void test_mismatch_continues(const fs::path& root) {
    Card c = make_card(root, L"mism", 4);
    int chunks = 0;
    CopyHooks h;
    h.tamper = [&](std::span<std::byte> b, uint64_t at) {
        if (at == 0 && ++chunks == 2) b[0] ^= std::byte{1};
    };
    const ImportResult r = run_import(c.items, c.opts, always(), h);
    CHECK(r.stop == ImportStop::Finished);
    CHECK_EQ(r.copied, size_t(3));
    CHECK(r.failed.size() == 1 && r.failed[0].file == c.items[1].src.path && r.failed[0].why == std::wstring(tr(Str::ImportMismatch, Lang::En)));
    CHECK(!there(c.items[1].target));
    CHECK(there(c.items[2].target) && there(c.items[3].target));
    CHECK(!any_part_file(c.dest));
}

void test_cancel_mid_file(const fs::path& root) {
    Card c = make_card(root, L"cancel", 3);
    const uint64_t first = c.items[0].src.size;
    const fs::path second = c.items[1].src.path;
    const ImportResult r = run_import(c.items, c.opts, [&](const ImportProgress& p) { return !(p.file == second && p.bytes_done > first); });
    CHECK(r.stop == ImportStop::Cancelled);
    CHECK_EQ(r.copied, size_t(1));
    CHECK_EQ(r.not_done, size_t(2));
    CHECK(r.ready.size() == 1 && r.ready[0] == photo_ref(c.items[0].target));
    CHECK(there(c.items[0].target));
    CHECK(!there(c.items[1].target) && !there(c.items[2].target));
    CHECK(!any_part_file(c.dest));
    // a cancel between two photos (after an item's progress) stops there too
    Card d = make_card(root, L"cancel2", 3);
    const ImportResult r2 = run_import(d.items, d.opts, [&](const ImportProgress& p) { return p.done < 1; });
    CHECK(r2.stop == ImportStop::Cancelled && r2.copied == 1 && r2.not_done == 2 && r2.ready.size() == 1);
}

void test_run_temp_left(const fs::path& root) {
    Card c = make_card(root, L"templeft", 2);
    // the second photo's temp cannot be deleted (read-only, as in Task 1's temp_left): the run says which file is left behind
    const fs::path part = part_of(c.items[1].target);
    int chunks = 0;
    bool pinned = false;
    CopyHooks h;
    h.on_chunk = [&](uint64_t) {
        if (++chunks != 2) return true;
        pinned = SetFileAttributesW(part.c_str(), FILE_ATTRIBUTE_READONLY) != 0;
        return false;   // cancel: the temp must be deleted, and cannot be
    };
    const ImportResult r = run_import(c.items, c.opts, always(), h);
    CHECK(pinned);
    CHECK(r.stop == ImportStop::Cancelled && r.copied == 1 && r.not_done == 1);
    CHECK_EQ(r.temp_left.size(), size_t(1));
    CHECK(r.temp_left.size() == 1 && r.temp_left[0] == part);
    CHECK(there(part));
    CHECK(!there(c.items[1].target));
    SetFileAttributesW(part.c_str(), FILE_ATTRIBUTE_NORMAL);
    fs::remove(part);
}

// Review round 1 (task 4 fix round 1): a read failure whose temp cannot be deleted: temp_left lists the file, the failure text has no temp note
void test_run_temp_left_failure_text(const fs::path& root) {
    Card c = make_card(root, L"templeft_fail", 2);
    const fs::path part = part_of(c.items[1].target);
    int starts = 0;
    bool pinned = false;
    CopyHooks h;
    h.fault = [&](bool write, uint64_t at) -> uint32_t {
        if (write) return 0;
        if (at == 0) ++starts;
        if (starts != 2 || at == 0) return 0;
        pinned = SetFileAttributesW(part.c_str(), FILE_ATTRIBUTE_READONLY) != 0;   // the second photo's second read: the card fails, the temp cannot go
        return 23;
    };
    const ImportResult r = run_import(c.items, c.opts, always(), h);
    CHECK(pinned);
    CHECK_EQ(r.failed.size(), size_t(1));
    CHECK(r.temp_left.size() == 1 && r.temp_left[0] == part);
    CHECK(r.failed.size() == 1 && r.failed[0].why.find(L"temporary file") == std::wstring::npos);
    CHECK(r.failed.size() == 1 && r.failed[0].why.find(L".otaru-part") == std::wstring::npos);
    SetFileAttributesW(part.c_str(), FILE_ATTRIBUTE_NORMAL);
    fs::remove(part);
}

void test_no_empty_folders(const fs::path& root) {
    Card c = make_card(root, L"nofold", 3, true);   // the third photo is of 12-21
    CHECK(c.items.size() == 3 && c.items[2].target.parent_path().filename() == L"2026-12-21");
    int reads = 0;
    CopyHooks h;
    h.fault = [&](bool write, uint64_t at) { return !write && at == 0 && ++reads == 3 ? 23u : 0u; };
    const ImportResult r = run_import(c.items, c.opts, always(), h);
    CHECK(r.copied == 2 && r.failed.size() == 1);
    CHECK(there(c.dest / L"2026" / L"2026-12-20"));
    CHECK(!there(c.dest / L"2026" / L"2026-12-21"));
}

// Review round 1 (minor 2): the clean-up of a failed copy takes away only what that photo made, and only when empty.
void test_folder_cleanup(const fs::path& root) {
    {   // an existing, empty date folder survives a failed copy into it
        Card c = make_card(root, L"cleanup_keep", 1);
        const fs::path day = c.dest / L"2026" / L"2026-12-20";
        fs::create_directories(day);
        CopyHooks h;
        h.fault = [](bool write, uint64_t at) { return !write && at == 0 ? 23u : 0u; };
        const ImportResult r = run_import(c.items, c.opts, always(), h);
        CHECK(r.failed.size() == 1 && r.copied == 0);
        CHECK(fs::is_directory(day));
    }
    {   // the first photo (a year of its own) fails: the year and day folders it made go; the second photo's fresh folders stay
        Card c = make_card(root, L"cleanup_both", 2);
        c.taken.by_name[L"IMG_1000.ARW"] = ms_at(2025, 6, 1);
        c.items = plan_import(c.found, c.opts, {}, c.taken.fn());
        CHECK(c.items.size() == 2 && c.items[0].target.parent_path().filename() == L"2025-06-01");
        int reads = 0;
        CopyHooks h;
        h.fault = [&](bool write, uint64_t at) { return !write && at == 0 && ++reads == 1 ? 23u : 0u; };
        const ImportResult r = run_import(c.items, c.opts, always(), h);
        CHECK(r.failed.size() == 1 && r.copied == 1);
        CHECK(!there(c.dest / L"2025"));
        CHECK(there(c.items[1].target) && fs::is_directory(c.items[1].target.parent_path()));
    }
}

// Review round 1 (minor 5): after a stop or a cancel the InDestination photos still to come are on disk, so they are ready all the same.
void test_stop_keeps_reused(const fs::path& root) {
    for (const bool cancel : {false, true}) {
        Card c = make_card(root, cancel ? L"reuse_cancel" : L"reuse_gone", 4);
        put(c.dest / L"2026" / L"2026-12-20", L"IMG_1003.ARW", 2300, 43, ms_at(2026, 12, 20, 11));   // the last photo, already there
        c.items = plan_import(c.found, c.opts, {}, c.taken.fn());
        CHECK(c.items.size() == 4 && c.items[3].state == ItemState::InDestination);
        int reads = 0;
        CopyHooks h;
        h.fault = [&](bool write, uint64_t at) { return !cancel && !write && at == 0 && ++reads == 2 ? 1167u : 0u; };
        const ImportResult r = run_import(c.items, c.opts, [&](const ImportProgress& p) { return !cancel || p.done < 1; }, h);
        CHECK(r.stop == (cancel ? ImportStop::Cancelled : ImportStop::SourceGone));
        CHECK_EQ(r.copied, size_t(1));
        CHECK_EQ(r.reused, size_t(1));
        CHECK_EQ(r.not_done, size_t(2));   // the two New photos in the middle
        CHECK(r.ready.size() == 2 && r.ready[0] == photo_ref(c.items[0].target) && r.ready[1] == photo_ref(c.items[3].target));
    }
}

void test_reimport_after_remove(const fs::path& root) {
    Card c = make_card(root, L"reimp", 4);
    const ImportResult r = run_import(c.items, c.opts, always());
    CHECK_EQ(r.copied, size_t(4));
    const auto again = plan_import(c.found, c.opts, {}, c.taken.fn());   // the catalog is empty: Remove from Catalog was done
    CHECK_EQ(again.size(), size_t(4));
    for (const ImportItem& i : again) {
        CHECK(i.state == ItemState::InDestination);
        CHECK(i.target.filename() == i.src.path.filename());   // no -2
    }
    const ImportResult r2 = run_import(again, c.opts, always());
    CHECK(r2.copied == 0 && r2.reused == 4 && r2.ready.size() == 4);
}

void test_last_import(const fs::path& root) {
    const fs::path d = new_dir(root, L"last");
    const fs::path f = d / L"library" / L"last_import.json";
    CHECK(read_last_import(f).empty());   // missing
    const std::vector<PhotoRef> photos = {{d / L"A.ARW", 10, 1, 0}, {d / L"B.ARW", 20, 2, 0}, {d / L"c\uC0AC\uC9C4.JPG", 30, 3, 0}};
    write_last_import(f, photos);
    const auto got = read_last_import(f);
    CHECK_EQ(got.size(), size_t(3));
    for (size_t i = 0; i < got.size() && i < photos.size(); ++i) CHECK(got[i] == member_path(photos[i]));
    write_file(f, R"({"version":2,"photos":["C:\\x.ARW"]})");
    CHECK(read_last_import(f).empty());   // a newer version
    write_last_import(f, photos);         // M2: and it is not overwritten
    CHECK(read_file(f) == R"({"version":2,"photos":["C:\\x.ARW"]})");
    write_file(f, "not json");
    CHECK(read_last_import(f).empty());
    write_file(f, R"({"version":1,"photos":"x"})");
    CHECK(read_last_import(f).empty());
    write_last_import(f, {});   // the last one only: written anew
    CHECK(read_last_import(f).empty());
    for (const auto& e : fs::directory_iterator(f.parent_path())) CHECK(e.path().filename() == L"last_import.json");   // no temp left
}

void test_finish_perf(const fs::path& root) {
    const fs::path cat_dir = root / L"finish_cat.otaru";
    auto cat = Catalog::open(cat_dir, true);
    CHECK(cat != nullptr);
    if (!cat) return;
    std::vector<PhotoRef> v;
    for (int i = 0; i < 1000; ++i)
        v.push_back({root / L"finish_photos" / (L"IMG_" + std::to_wstring(10000 + i) + L".ARW"), uint64_t(1000 + i), int64_t(1'700'000'000'000) + i, 0});
    const auto t0 = std::chrono::steady_clock::now();
    cat->add_photos(v);
    write_last_import(cat->library_dir() / L"last_import.json", v);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::printf("perf: finish_ms=%.1f\n", ms);
    CHECK(ms <= 200);   // I4, debug
    CHECK(!there(cat->library_dir() / L"steps.json"));   // R10: no journal
    CHECK_EQ(read_last_import(cat->library_dir() / L"last_import.json").size(), size_t(1000));
}

template <class F>
void run(const char* name, int& passed, int& failed, F f) {
    const int before = check_failures();
    try {
        f();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s: exception %s\n", name, e.what());
        ++check_failures();
    }
    const bool ok = check_failures() == before;
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", name);
    ++(ok ? passed : failed);
}

}  // namespace

int main() {
    QTemporaryDir tmp;
    if (!tmp.isValid()) {
        std::fprintf(stderr, "no temporary folder\n");
        return 2;
    }
    const fs::path root = fs::path(tmp.path().toStdWString()).make_preferred();
    int passed = 0, failed = 0;
    run("crc32c_kat", passed, failed, test_crc32c_kat);
    run("head_tail", passed, failed, [&] { test_head_tail(root); });
    run("copy_sizes", passed, failed, [&] { test_copy_sizes(root); });
    run("source_untouched", passed, failed, [&] { test_source_untouched(root); });
    run("never_overwrite", passed, failed, [&] { test_never_overwrite(root); });
    run("rename_race", passed, failed, [&] { test_rename_race(root); });
    run("temp_left", passed, failed, [&] { test_temp_left(root); });
    run("cancel", passed, failed, [&] { test_cancel(root); });
    run("fault_read", passed, failed, [&] { test_fault_read(root); });
    run("fault_disk_full", passed, failed, [&] { test_fault_disk_full(root); });
    run("mismatch", passed, failed, [&] { test_mismatch(root); });
    run("stale_part", passed, failed, [&] { test_stale_part(root); });
    run("drives", passed, failed, test_drives);
    run("perf", passed, failed, test_perf);
    run("scan", passed, failed, [&] { test_scan(root); });
    run("picked", passed, failed, [&] { test_picked(root); });
    run("free_name", passed, failed, [&] { test_free_name(root); });
    run("same_photo", passed, failed, [&] { test_same_photo(root); });
    run("targets_by_date", passed, failed, [&] { test_targets_by_date(root); });
    run("taken_only_by_date", passed, failed, [&] { test_taken_only_by_date(root); });
    run("collision_suffix", passed, failed, [&] { test_collision_suffix(root); });
    run("states", passed, failed, [&] { test_states(root); });
    run("tz_shift", passed, failed, [&] { test_tz_shift(root); });
    run("add_mode", passed, failed, [&] { test_add_mode(root); });
    run("run_copy", passed, failed, [&] { test_run_copy(root); });
    run("item_throws", passed, failed, [&] { test_item_throws(root); });
    run("stop_source_gone", passed, failed, [&] { test_stop_source_gone(root); });
    run("stop_root_gone", passed, failed, [&] { test_stop_root_gone(root); });
    run("stop_disk_full", passed, failed, [&] { test_stop_disk_full(root); });
    run("one_fails", passed, failed, [&] { test_one_fails(root); });
    run("mismatch_continues", passed, failed, [&] { test_mismatch_continues(root); });
    run("cancel_mid_file", passed, failed, [&] { test_cancel_mid_file(root); });
    run("run_temp_left", passed, failed, [&] { test_run_temp_left(root); });
    run("run_temp_left_failure_text", passed, failed, [&] { test_run_temp_left_failure_text(root); });
    run("no_empty_folders", passed, failed, [&] { test_no_empty_folders(root); });
    run("folder_cleanup", passed, failed, [&] { test_folder_cleanup(root); });
    run("stop_keeps_reused", passed, failed, [&] { test_stop_keeps_reused(root); });
    run("reimport_after_remove", passed, failed, [&] { test_reimport_after_remove(root); });
    run("last_import", passed, failed, [&] { test_last_import(root); });
    run("finish_perf", passed, failed, [&] { test_finish_perf(root); });
    std::printf("app_import_copy: %d passed, %d failed\n", passed, failed);
    return check_result();
}
