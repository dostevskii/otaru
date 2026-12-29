#include "app/folder_index.hpp"

#include <QThread>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cwctype>
#include <string_view>
#include <type_traits>

#include <nlohmann/json.hpp>

#include "app/info.hpp"
#include "app/library.hpp"
#include "app/save_file.hpp"
#include "app/strings.hpp"   // narrow, widen

namespace otaru::app {

namespace fs = std::filesystem;

namespace {

using Json = nlohmann::ordered_json;

constexpr int kShardVersion = 1;
constexpr size_t kWriteEvery = 500;   // P14c-R10: a shard is written after this many new entries (a quarter of a big one) and at the end

std::string hex16(uint64_t v) {
    char buf[17];
    std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(v));
    return buf;
}

int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

Json entry_json(const IndexEntry& e) {
    Json j = {{"s", e.photo.size}, {"m", e.photo.mtime_ms}};
    const auto put = [&j](const char* key, const std::string& v) { if (!v.empty()) j[key] = v; };
    const auto num = [&j](const char* key, double v) { if (v != 0) j[key] = v; };
    put("t", e.taken);
    put("ss", e.subsec);
    if (e.flip) j["f"] = e.flip;
    if (e.width) j["w"] = e.width;
    if (e.height) j["h"] = e.height;
    put("mk", e.make);
    put("md", e.model);
    put("ln", e.lens);
    num("e", e.exposure_s);
    num("fn", e.f_number);
    num("fl", e.focal_mm);
    if (e.iso) j["iso"] = e.iso;
    return j;
}

// The entry j holds; nullopt when a value has the wrong type (the entry is skipped, the others are kept)
std::optional<IndexEntry> entry_from(const fs::path& file, const Json& j) {
    if (!j.is_object()) return std::nullopt;
    IndexEntry e;
    e.photo.path = file;
    bool ok = true;
    const auto find = [&](const char* key) -> const Json* {
        const auto it = j.find(key);
        return it == j.end() ? nullptr : &*it;
    };
    const auto text = [&](const char* key, std::string& out) {
        if (const Json* v = find(key)) { if (v->is_string()) out = v->get<std::string>(); else ok = false; }
    };
    const auto number = [&](const char* key, auto& out) {
        if (const Json* v = find(key)) { if (v->is_number()) out = v->get<std::remove_reference_t<decltype(out)>>(); else ok = false; }
    };
    const Json* s = find("s");
    const Json* m = find("m");
    if (!s || !m || !s->is_number_integer() || !m->is_number_integer() || *s < 0) return std::nullopt;
    e.photo.size = s->get<uint64_t>();
    e.photo.mtime_ms = m->get<int64_t>();
    text("t", e.taken);
    text("ss", e.subsec);
    text("mk", e.make);
    text("md", e.model);
    text("ln", e.lens);
    number("f", e.flip);
    number("w", e.width);
    number("h", e.height);
    number("e", e.exposure_s);
    number("fn", e.f_number);
    number("fl", e.focal_mm);
    number("iso", e.iso);
    return ok ? std::optional<IndexEntry>(std::move(e)) : std::nullopt;
}

}  // namespace

int64_t IndexEntry::taken_ms() const {
    constexpr std::string_view kShape = "dddd-dd-dd dd:dd:dd";   // d: a digit
    if (taken.size() != kShape.size()) return -1;
    for (size_t i = 0; i < taken.size(); ++i)
        if (kShape[i] == 'd' ? taken[i] < '0' || taken[i] > '9' : taken[i] != kShape[i]) return -1;
    const auto num = [&](size_t at, size_t n) { return std::stoi(taken.substr(at, n)); };
    const int year = num(0, 4), month = num(5, 2), day = num(8, 2), hour = num(11, 2), minute = num(14, 2), second = num(17, 2);
    using namespace std::chrono;
    const year_month_day ymd{std::chrono::year(year), std::chrono::month(unsigned(month)), std::chrono::day(unsigned(day))};
    if (!ymd.ok() || hour > 23 || minute > 59 || second > 60) return -1;   // "0000-00-00 00:00:00": a clock never set
    const int64_t days = sys_days(ymd).time_since_epoch().count();
    int64_t ms = 0;
    for (size_t i = 0; i < 3; ++i) ms = ms * 10 + (i < subsec.size() && subsec[i] >= '0' && subsec[i] <= '9' ? subsec[i] - '0' : 0);
    const int64_t t = days * 86'400'000 + ((int64_t(hour) * 60 + minute) * 60 + second) * 1000 + ms;
    return t < 0 ? -1 : t;   // before 1970: no photo of ours
}

IndexEntry index_entry_of(const PhotoRef& ref, const raw::RawHeader& h) {
    const ExifSummary x = exif_summary(h.exif);
    IndexEntry e;
    e.photo = ref;
    e.taken = narrow(x.taken);
    e.subsec = narrow(x.subsec);
    e.flip = h.info.flip;
    e.width = h.info.width;
    e.height = h.info.height;
    e.make = narrow(widen(h.info.make));   // the file's bytes, not always UTF-8: Json::dump throws on those
    e.model = narrow(widen(h.info.model));
    e.lens = narrow(x.lens);
    e.exposure_s = x.exposure_s;
    e.f_number = x.f_number;
    e.focal_mm = x.focal_mm;
    e.iso = x.iso;
    return e;
}

struct FolderIndex::Shard {
    fs::path folder, file;
    std::map<std::wstring, IndexEntry> by_name;   // the file name as the photo's path gives it
    bool dirty = false;
    bool newer = false;   // a newer OTARU's shard: read, never written
};

FolderIndex::FolderIndex(fs::path dir, Reader reader) : dir_(std::move(dir)), reader_(std::move(reader)) {
    if (!reader_) reader_ = [](const fs::path& f) { return raw::read_header(f); };
}

FolderIndex::~FolderIndex() {
    {
        const std::lock_guard lock(m_);
        stopping_ = true;
    }
    for (const auto& t : threads_) t->wait();   // each stops after its current photo
    flush_all();
}

FolderIndex::Shard& FolderIndex::shard_of(const fs::path& folder) const {
    auto& slot = shards_[folder.native()];
    if (slot) return *slot;
    slot = std::make_unique<Shard>();
    Shard& s = *slot;
    s.folder = folder;
    if (dir_.empty()) return s;   // no catalog: the index lives in memory only
    s.file = dir_ / (widen(hex16(fnv1a64(narrow(fold_case(folder.wstring()))))) + L".json");
    std::string why;
    const std::optional<std::string> bytes = read_file(s.file, why);
    if (!bytes) return s;
    const Json j = Json::parse(shallow_json(*bytes), nullptr, false);   // invalid: discarded, not an object
    const auto version = j.is_object() ? j.find("version") : j.end();
    if (!j.is_object() || version == j.end() || !version->is_number_integer() || *version < 1) return s;   // broken: empty, the file stays
    s.newer = *version > kShardVersion;
    if (const auto it = j.find("entries"); it != j.end() && it->is_object())
        for (const auto& [name, value] : it->items())
            if (auto e = entry_from(folder / widen(name), value)) s.by_name[widen(name)] = std::move(*e);
    return s;
}

std::optional<IndexEntry> FolderIndex::get(const PhotoRef& photo) const {
    const std::lock_guard lock(m_);
    const Shard& s = shard_of(photo.path.parent_path());
    const auto it = s.by_name.find(photo.path.filename().native());
    if (it == s.by_name.end() || it->second.photo.size != photo.size || it->second.photo.mtime_ms != photo.mtime_ms) return std::nullopt;
    return it->second;
}

void FolderIndex::want(const std::vector<PhotoRef>& photos, bool foreground) {
    bool immediate = false;
    {
        const std::lock_guard lock(m_);
        if (stopping_) return;
        std::vector<PhotoRef> todo;
        for (const PhotoRef& p : photos) {
            const Shard& s = shard_of(p.path.parent_path());
            const auto it = s.by_name.find(p.path.filename().native());
            if (it == s.by_name.end() || it->second.photo.size != p.size || it->second.photo.mtime_ms != p.mtime_ms) todo.push_back(p);
        }
        job_ = Job{job_.gen + 1, std::move(todo), 0, 0, false};
        std::erase_if(threads_, [](const auto& t) { return t->isFinished(); });
        const int target = job_.todo.empty() ? 0 : foreground ? 2 : 1;
        if (foreground)
            for (const auto& t : threads_)
                if (t->isRunning()) t->setPriority(QThread::NormalPriority);   // a running background reader is raised
        while (active_ < target) {
            ++active_;
            threads_.push_back(std::unique_ptr<QThread>(QThread::create([this] { work(); })));
            threads_.back()->start(foreground ? QThread::NormalPriority : QThread::LowestPriority);
        }
        if (active_ == 0) job_.finished = immediate = true;   // nothing to read, nobody to finish a job
    }
    if (immediate && on_done) on_done();
}

std::pair<size_t, size_t> FolderIndex::progress() const {
    const std::lock_guard lock(m_);
    return {job_.done, job_.todo.size()};
}

bool FolderIndex::busy() const {
    const std::lock_guard lock(m_);
    return active_ > 0;
}

void FolderIndex::work() {
    bool finish = false;
    for (;;) {
        PhotoRef ref;
        uint64_t gen = 0;
        {
            const std::lock_guard lock(m_);
            if (stopping_ || job_.next >= job_.todo.size()) {
                finish = --active_ == 0 && !stopping_ && !job_.finished;   // the last reader out ends the job
                if (finish) job_.finished = true;
                break;
            }
            ref = job_.todo[job_.next++];
            gen = job_.gen;
        }
        std::optional<IndexEntry> entry;
        try {
            entry = index_entry_of(ref, reader_(ref.path));
        } catch (...) {   // a file that cannot be read: no entry (RawError, bad_alloc)
        }
        bool flush = false, progress = false;
        {
            const std::lock_guard lock(m_);
            if (entry) {
                Shard& s = shard_of(ref.path.parent_path());
                s.by_name[ref.path.filename().native()] = std::move(*entry);
                s.dirty = true;
                flush = ++since_write_ >= std::max(kWriteEvery, s.by_name.size() / 4);   // the whole shard is written: a big folder's less often
            }
            if (gen == job_.gen) ++job_.done;   // a replaced job's reader counts for the new one only through its entry
            if (const int64_t t = now_ms(); t - last_progress_ms_ >= 100) {
                last_progress_ms_ = t;
                progress = true;
            }
        }
        if (flush) flush_all();
        if (progress && on_progress) on_progress();
    }
    if (!finish) return;
    flush_all();
    if (on_done) on_done();
}

void FolderIndex::flush_all() {
    const std::lock_guard write(write_m_);
    std::vector<std::pair<Shard*, std::string>> out;
    {
        const std::lock_guard lock(m_);
        since_write_ = 0;
        for (const auto& [key, s] : shards_)
            if (s->dirty && !s->newer && !dir_.empty()) {
                Json entries = Json::object();
                for (const auto& [name, e] : s->by_name) entries[narrow(name)] = entry_json(e);
                out.emplace_back(s.get(), Json{{"version", kShardVersion}, {"folder", narrow(s->folder.wstring())}, {"entries", std::move(entries)}}.dump(-1, ' ', false, Json::error_handler_t::replace) + "\n");
                s->dirty = false;
            }
    }
    if (out.empty()) return;
    std::error_code ec;
    fs::create_directories(dir_, ec);
    auto patience = kSavePatience;   // one shard's waits that did not help are enough for this flush (the close waits for it)
    for (const auto& [s, text] : out)
        if (!save_file(s->file, text, patience).ok()) {   // a failed write: the shard stays dirty, the next flush tries again
            patience = {};
            const std::lock_guard lock(m_);
            s->dirty = true;
        }
}

}  // namespace otaru::app
