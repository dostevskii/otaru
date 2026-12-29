#include "app/library.hpp"

#include "engine/paths.hpp"

#include <algorithm>
#include <cstring>
#include <cwctype>
#include <format>
#include <fstream>
#include <optional>
#include <set>
#include <stdexcept>
#include <system_error>
#include <tuple>
#include <unordered_map>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <nmmintrin.h>   // _mm_crc32_u64 (SSE4.2)

#include <QCollator>
#include <QDir>
#include <QFileInfo>
#include <QLocale>
#include <QString>
#include <QTimeZone>

namespace otaru::app {

namespace fs = std::filesystem;

namespace {

// Spec 7 "input formats", lower case: the RAW ones, then the picture files raw::is_image_file takes (plan 17 P17-R2).
constexpr std::wstring_view kPhotoExtensions[] = {L".arw", L".srf", L".sr2", L".nef", L".nrw", L".cr2", L".cr3", L".crw",
                                                L".rw2", L".raw", L".dng", L".rwl", L".3fr", L".fff", L".raf", L".orf",
                                                L".pef", L".srw", L".mos", L".iiq", L".erf", L".kdc", L".dcr", L".mrw",
                                                L".jpg", L".jpeg", L".tif", L".tiff", L".png", L".heic", L".heif"};

QString qpath(const fs::path& p) { return QString::fromStdWString(p.wstring()); }

int64_t mtime_ms(const QFileInfo& fi) { return fi.lastModified(QTimeZone::UTC).toMSecsSinceEpoch(); }

// p (already normal) with the disk's size and time; nullopt when it is not an existing file.
std::optional<PhotoRef> file_ref(const fs::path& p) {
    const QFileInfo fi(qpath(p));
    if (!fi.isFile()) return std::nullopt;
    return PhotoRef{p, uint64_t(fi.size()), mtime_ms(fi)};
}

std::string identity_text(const PhotoRef& p) {
    return utf8_of(p.path.native()) + '\n' + std::to_string(p.size) + '\n' + std::to_string(p.mtime_ms);
}

// What photo_key hashes: the identity text, and for a virtual copy its number (plan 16, P16-R2).
std::string key_text(const PhotoRef& p) { return p.copy ? identity_text(p) + "\ncopy " + std::to_string(p.copy) : identity_text(p); }

// P9-R5: an English collator in numeric mode, case ignored (list_folder's and the catalog's order).
QCollator natural_collator() {
    QCollator c{QLocale(QLocale::English)};
    c.setNumericMode(true);
    c.setCaseSensitivity(Qt::CaseInsensitive);
    return c;
}

// P9-R5: one sort key per photo; equal keys keep the plain character order of the name, then the folder's.
void sort_by_name(std::vector<PhotoRef>& v) {
    const QCollator c = natural_collator();
    struct Item {
        QCollatorSortKey key;
        std::wstring name, folder;
        PhotoRef ref;
    };
    std::vector<Item> items;
    items.reserve(v.size());
    for (PhotoRef& r : v) {
        std::wstring name = r.path.filename().wstring();
        items.push_back({c.sortKey(QString::fromStdWString(name)), std::move(name), r.path.parent_path().wstring(),
                         std::move(r)});
    }
    std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) {
        if (const int k = a.key.compare(b.key)) return k < 0;
        return std::tie(a.name, a.folder) < std::tie(b.name, b.folder);
    });
    for (size_t i = 0; i < v.size(); ++i) v[i] = std::move(items[i].ref);
}

}  // namespace

void sort_by_folder_then_name(std::vector<PhotoRef>& v) {
    const QCollator c = natural_collator();
    struct Item {
        QCollatorSortKey folder_key, name_key;
        std::wstring folder, name;
        PhotoRef ref;
    };
    std::vector<Item> items;
    items.reserve(v.size());
    for (PhotoRef& r : v) {
        std::wstring folder = r.path.parent_path().wstring(), name = r.path.filename().wstring();
        // one folder key per run of equal folders (a list arrives mostly grouped by folder)
        QCollatorSortKey folder_key = !items.empty() && items.back().folder == folder ? items.back().folder_key
                                                                                      : c.sortKey(QString::fromStdWString(folder));
        items.push_back({std::move(folder_key), c.sortKey(QString::fromStdWString(name)), std::move(folder), std::move(name), std::move(r)});
    }
    std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) {
        if (const int k = a.folder_key.compare(b.folder_key)) return k < 0;
        if (const int k = a.name_key.compare(b.name_key)) return k < 0;
        return std::tie(a.folder, a.name, a.ref.copy) < std::tie(b.folder, b.name, b.ref.copy);
    });
    for (size_t i = 0; i < v.size(); ++i) v[i] = std::move(items[i].ref);
}

PhotoRef master_of(PhotoRef p) {
    p.copy = 0;
    return p;
}

fs::path member_path(const PhotoRef& p) {
    return p.copy ? fs::path(p.path.native() + L"|" + std::to_wstring(p.copy)) : p.path;
}

std::vector<PhotoRef> with_copies(std::vector<PhotoRef> listed, const std::vector<PhotoRef>& catalog) {
    std::unordered_map<std::wstring, std::vector<const PhotoRef*>> copies;   // path -> the catalog's copies of it
    for (const PhotoRef& c : catalog)
        if (c.copy != 0) copies[c.path.native()].push_back(&c);
    if (copies.empty()) return listed;
    std::vector<PhotoRef> out;
    out.reserve(listed.size() + copies.size());
    for (PhotoRef& p : listed) {
        const auto it = copies.find(p.path.native());
        std::vector<const PhotoRef*> mine;
        if (it != copies.end())
            for (const PhotoRef* c : it->second)
                if (c->size == p.size && c->mtime_ms == p.mtime_ms) mine.push_back(c);
        std::ranges::sort(mine, {}, &PhotoRef::copy);
        out.push_back(std::move(p));
        for (const PhotoRef* c : mine) out.push_back(*c);
    }
    return out;
}

fs::path normal_path(const fs::path& p) {
    std::wstring s = fs::absolute(p).lexically_normal().make_preferred().native();
    if (s.size() > 1 && s[1] == L':') s[0] = wchar_t(std::towupper(s[0]));
    return s;
}

bool is_photo_file(const fs::path& p) {
    if (p.filename().native().starts_with(L"._")) return false;   // a Mac AppleDouble side file, never a photo
    std::wstring e = p.extension().wstring();
    for (wchar_t& ch : e) ch = wchar_t(std::towlower(ch));
    return std::ranges::find(kPhotoExtensions, e) != std::end(kPhotoExtensions);
}

std::wstring photo_patterns() {
    std::wstring s;
    for (const std::wstring_view e : kPhotoExtensions) s += (s.empty() ? L"*" : L" *") + std::wstring(e);
    return s;
}

wchar_t fold_case(wchar_t c) { return wchar_t(QChar(c).toCaseFolded().unicode()); }   // not towlower: in the C locale it knows ASCII only

std::wstring fold_case(std::wstring s) {
    for (wchar_t& ch : s) ch = fold_case(ch);
    return s;
}

std::wstring real_folder(const fs::path& p) {
    const HANDLE h = CreateFileW(p.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return {};
    std::wstring s(32768, L'\0');
    s.resize(std::min<size_t>(GetFinalPathNameByHandleW(h, s.data(), DWORD(s.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_NT), s.size()));
    CloseHandle(h);
    while (s.ends_with(L'\\')) s.pop_back();
    return fold_case(std::move(s));
}

void OriginalPaths::set(const std::vector<fs::path>& paths) {
    std::unordered_multimap<std::wstring, fs::path> m;
    m.reserve(paths.size());
    for (const fs::path& p : paths) m.emplace(fold_case(p.filename().native()), p);
    const std::lock_guard lk(mu_);
    by_name_ = std::move(m);
}

void OriginalPaths::add(const fs::path& p) {
    const fs::path n = normal_path(p);
    const std::lock_guard lk(mu_);
    by_name_.emplace(fold_case(n.filename().native()), n);
}

bool OriginalPaths::contains(const fs::path& p) const {
    fs::path n;
    try {
        n = normal_path(p);
    } catch (const std::exception&) {
        n = p;
    }
    const std::wstring k = fold_case(n.native());
    std::vector<fs::path> same_name;
    auto collect = [&](const fs::path& file) {   // the originals with this file name; true: one is p itself, as text
        const std::lock_guard lk(mu_);
        const auto [b, e] = by_name_.equal_range(fold_case(file.filename().native()));
        for (auto it = b; it != e; ++it) {
            if (fold_case(it->second.native()) == k) return true;
            same_name.push_back(it->second);
        }
        return false;
    };
    if (collect(n)) return true;
    std::error_code ec;
    if (!fs::exists(n, ec)) return false;
    std::wstring long_name(32768, L'\0');   // an 8.3 name is another file name: its long form is looked up too
    const DWORD got = GetLongPathNameW(n.c_str(), long_name.data(), DWORD(long_name.size()));
    if (got > 0 && got < long_name.size() && collect(fs::path(long_name.substr(0, got)))) return true;
    for (const fs::path& o : same_name) {
        ec.clear();
        if (fs::equivalent(n, o, ec) && !ec) return true;
    }
    return false;
}

std::vector<PhotoRef> list_folder(const fs::path& dir) {
    const fs::path d = normal_path(dir);
    // The listing's own sizes and times (FindNextFile's): no second read per file.
    const QFileInfoList infos = QDir(qpath(d)).entryInfoList(QDir::Files);
    if (infos.isEmpty()) {   // an empty listing is an error only when the folder itself cannot be opened
        std::error_code ec;
        const fs::directory_iterator probe(d, ec);
        if (ec) throw std::runtime_error("cannot list the folder " + utf8_of(d.native()) + ": " + ec.message());
    }
    std::vector<PhotoRef> v;
    for (const QFileInfo& fi : infos) {
        const fs::path name = fi.fileName().toStdWString();
        if (is_photo_file(name)) v.push_back({d / name, uint64_t(fi.size()), mtime_ms(fi)});
    }
    sort_by_name(v);
    return v;
}

std::vector<PhotoRef> list_files(const std::vector<fs::path>& files) {
    std::vector<PhotoRef> v;
    std::set<std::wstring> seen;
    for (const fs::path& f : files) {
        if (!is_photo_file(f)) continue;
        const fs::path p = normal_path(f);
        if (!seen.insert(p.native()).second) continue;
        if (auto r = file_ref(p)) v.push_back(std::move(*r));
    }
    sort_by_name(v);
    return v;
}

PhotoRef photo_ref(const fs::path& file) {
    const fs::path p = normal_path(file);
    return file_ref(p).value_or(PhotoRef{p});
}

uint64_t fnv1a64(std::string_view bytes) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (const unsigned char c : bytes) h = (h ^ c) * 0x100000001b3ull;
    return h;
}

uint64_t photo_id(const PhotoRef& p) { return fnv1a64(key_text(p)); }

std::string photo_key(const PhotoRef& p) { return std::format("{:016x}", photo_id(p)); }

uint32_t grain_seed_of(const PhotoRef& p) { return uint32_t(fnv1a64(identity_text(p))); }

uint32_t leak_seed_of(const PhotoRef& p) { return uint32_t(fnv1a64(identity_text(p) + "leak")); }

std::wstring count_text(size_t n) { return QLocale(QLocale::English).toString(qulonglong(n)).toStdWString(); }

// SSE4.2's CRC32 instruction is CRC-32C; Windows 11 24H2 needs SSE4.2, so there is no other path.
__attribute__((target("sse4.2"))) uint32_t crc32c(std::span<const std::byte> bytes, uint32_t crc) {
    const std::byte* p = bytes.data();
    size_t n = bytes.size();
    uint64_t c = uint32_t(~crc);
    for (; n >= 8; p += 8, n -= 8) {
        uint64_t v;
        std::memcpy(&v, p, 8);
        c = _mm_crc32_u64(c, v);
    }
    auto c32 = uint32_t(c);
    for (; n > 0; ++p, --n) c32 = _mm_crc32_u8(c32, uint8_t(*p));
    return ~c32;
}

uint64_t head_tail_hash(const fs::path& file) {
    constexpr uint64_t kPart = 64 * 1024;
    const auto unreadable = [&] {
        return std::runtime_error("head_tail_hash: cannot read " + QString::fromStdWString(file.wstring()).toStdString());
    };
    std::error_code ec;
    const uint64_t size = fs::file_size(file, ec);
    std::ifstream in(file, std::ios::binary);
    if (ec || !in) throw unreadable();
    std::string bytes(std::min(size, 2 * kPart), '\0');
    if (size <= 2 * kPart) {   // the whole file once
        in.read(bytes.data(), std::streamsize(size));
    } else {
        in.read(bytes.data(), std::streamsize(kPart));
        in.seekg(std::streamoff(size - kPart));
        in.read(bytes.data() + kPart, std::streamsize(kPart));
    }
    if (!in) throw unreadable();
    return fnv1a64(bytes);
}

}  // namespace otaru::app
