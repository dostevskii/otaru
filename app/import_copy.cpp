#include "app/import_copy.hpp"

#include <algorithm>
#include <chrono>
#include <set>
#include <stdexcept>
#include <tuple>
#include <unordered_map>

#include <QDate>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>

#include <nlohmann/json.hpp>

#include "app/folder_index.hpp"   // IndexEntry::taken_ms
#include "app/info.hpp"           // exif_summary
#include "app/library.hpp"
#include "app/photo_filter.hpp"   // day_of, day_text
#include "app/save_file.hpp"
#include "app/strings.hpp"
#include "raw/raw_decode.hpp"

namespace otaru::app {

namespace fs = std::filesystem;

namespace {

// The photo's local calendar day (days since 1970-01-01), for a file with no capture time.
int32_t local_day(int64_t mtime_ms) {
    return int32_t(QDate(1970, 1, 1).daysTo(QDateTime::fromMSecsSinceEpoch(mtime_ms).date()));
}

// R6 without the name: the same size, and the same modification time or the same head + tail hash (unreadable: not the same).
bool same_content(const PhotoRef& a, const PhotoRef& b) {
    if (a.size != b.size) return false;
    if (a.mtime_ms == b.mtime_ms) return true;
    try {
        return head_tail_hash(a.path) == head_tail_hash(b.path);
    } catch (const std::exception&) {
        return false;
    }
}

std::wstring name_size_key(const PhotoRef& p) { return fold_case(p.path.filename().native()) + L"|" + std::to_wstring(p.size); }

struct ScanState {
    const std::atomic<bool>& stop;
    size_t max_entries;
    bool with_stat;
    std::vector<fs::path>* not_entered;
    size_t seen = 0;
    bool capped = false;
};

void scan_folder(const fs::path& dir, bool subfolders, ScanState& st, std::vector<PhotoRef>& out) {
    // QDir leaves hidden and system files and folders out unless asked (as list_folder does); links are not followed (no loops)
    const QDir here(QString::fromStdWString(dir.wstring()));
    const QFileInfoList infos = here.entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);
    std::vector<fs::path> subs;
    if (st.not_entered && subfolders) {   // folder links are not in the list above; QDir gives an empty list for a folder it may not list
        for (const QFileInfo& fi : here.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot))
            if (fi.isSymLink() && !fi.isJunction()) st.not_entered->push_back(dir / fi.fileName().toStdWString());
        std::error_code ec;
        if (infos.isEmpty() && (fs::directory_iterator(dir, ec), ec)) st.not_entered->push_back(dir);
    }
    for (const QFileInfo& fi : infos) {
        if (st.stop.load()) return;
        if (st.seen >= st.max_entries) {   // plan 28 R4: the one more entry the limit does not allow
            st.capped = true;
            return;
        }
        ++st.seen;
        const fs::path child = dir / fi.fileName().toStdWString();
        if (fi.isDir()) {
            if (!subfolders) continue;
            if (!fi.isJunction()) subs.push_back(child);   // a junction is a link too (plan 28 R4)
            else if (st.not_entered) st.not_entered->push_back(child);
        } else if (is_photo_file(child)) {
            out.push_back(st.with_stat ? photo_ref(child) : PhotoRef{child, 0, 0, 0});
        }
    }
    for (const fs::path& s : subs) {
        if (st.stop.load() || st.capped) return;
        scan_folder(s, subfolders, st, out);
    }
}

std::wstring with_arg(Str id, std::wstring_view arg) {
    std::wstring s(tr(id));
    if (const size_t at = s.find(L"%1"); at != std::wstring::npos) s.replace(at, 2, arg);
    return s;
}

bool is_copy_new(const ImportItem& i, const ImportOptions& o) { return i.state == ItemState::New && o.mode == ImportMode::Copy; }

}  // namespace

std::vector<PhotoRef> scan_tree(const fs::path& root, bool subfolders, const std::atomic<bool>& stop, size_t max_entries, bool* capped,
                                bool with_stat, std::vector<fs::path>* not_entered) {
    const fs::path r = normal_path(root);
    std::error_code ec;
    const fs::directory_iterator probe(r, ec);
    if (ec) throw std::runtime_error("cannot list the folder " + narrow(r.wstring()) + ": " + ec.message());
    ScanState st{stop, max_entries, with_stat, not_entered};
    std::vector<PhotoRef> v;
    scan_folder(r, subfolders, st, v);
    sort_by_folder_then_name(v);
    if (capped) *capped = st.capped;
    return v;
}

std::vector<PhotoRef> scan_source(const fs::path& root, bool subfolders, const std::atomic<bool>& stop) {
    return scan_tree(root, subfolders, stop, SIZE_MAX, nullptr, true);
}

std::vector<PhotoRef> picked_photos(const std::vector<fs::path>& picked, size_t* skipped) {
    std::vector<PhotoRef> v;
    std::set<std::wstring> seen;
    size_t skip = 0;
    for (const fs::path& f : picked) {
        std::error_code ec;
        if (!is_photo_file(f) || !fs::is_regular_file(f, ec)) {
            ++skip;
            continue;
        }
        const PhotoRef r = photo_ref(f);
        if (r.size == 0 && r.mtime_ms == 0) {   // photo_ref's mark of a file it cannot read
            ++skip;
            continue;
        }
        if (seen.insert(fold_case(r.path.native())).second) v.push_back(r);
    }
    if (skipped) *skipped = skip;
    return v;
}

std::optional<int64_t> capture_ms(const fs::path& file) {
    try {
        const raw::RawHeader h = raw::read_header(file);
        const ExifSummary x = exif_summary(h.exif);
        IndexEntry e;
        e.taken = narrow(x.taken);
        e.subsec = narrow(x.subsec);
        const int64_t t = e.taken_ms();
        if (t < 0) return std::nullopt;
        return t;
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

bool same_photo(const PhotoRef& a, const PhotoRef& b) {
    return fold_case(a.path.filename().native()) == fold_case(b.path.filename().native()) && same_content(a, b);
}

fs::path date_folder(int32_t day) {
    const std::wstring t = widen(day_text(day));   // "YYYY-MM-DD"
    return fs::path(t.substr(0, 4)) / t;
}

std::vector<ImportItem> plan_import(const std::vector<PhotoRef>& found, const ImportOptions& o, const std::vector<PhotoRef>& catalog,
                                    const std::function<std::optional<int64_t>(const fs::path&)>& taken) {
    std::unordered_multimap<std::wstring, const PhotoRef*> in_catalog;   // the originals only: a virtual copy is not a file
    for (const PhotoRef& c : catalog)
        if (c.copy == 0) in_catalog.emplace(name_size_key(c), &c);
    std::unordered_multimap<std::wstring, size_t> earlier;   // this batch's photos so far, by name and size

    const bool by_date = o.mode == ImportMode::Copy && o.organize == Organize::ByDate;
    std::vector<ImportItem> items;
    items.reserve(found.size());
    std::vector<fs::path> wanted;   // per item, R5's name before numbering
    for (const PhotoRef& p : found) {
        ImportItem it;
        it.src = p;
        bool have_time = false;
        if (by_date) {
            if (const auto t = taken(p.path); t && *t >= 0) {
                it.taken_ms = *t;
                it.day = day_of(*t);
                have_time = true;
            }
        }
        if (!have_time) it.day = local_day(p.mtime_ms);
        const std::wstring key = name_size_key(p);
        const auto same_in = [&](auto range, auto&& ref_of) {
            for (auto i = range.first; i != range.second; ++i)
                if (same_content(p, ref_of(i->second))) return true;
            return false;
        };
        if (same_in(earlier.equal_range(key), [&](size_t i) -> const PhotoRef& { return items[i].src; })) it.state = ItemState::Duplicate;
        else if (same_in(in_catalog.equal_range(key), [](const PhotoRef* c) -> const PhotoRef& { return *c; })) it.state = ItemState::InCatalog;
        earlier.emplace(key, items.size());
        fs::path want;
        if (o.mode == ImportMode::Add) {
            it.target = p.path;
        } else {
            want = (by_date ? o.dest / date_folder(it.day) : o.dest) / p.path.filename();
            it.target = want;
            if (it.state == ItemState::New) {   // R6: the same photo already at the target, or at the numbered name an earlier import gave it
                for (int n = 1;; ++n) {
                    const fs::path c = n == 1 ? want : want.parent_path() / (want.stem().wstring() + L"-" + std::to_wstring(n) + want.extension().wstring());
                    std::error_code ec;
                    if (!fs::is_regular_file(c, ec)) break;
                    if (same_content(p, photo_ref(c))) {
                        it.state = ItemState::InDestination;
                        it.target = c;
                        break;
                    }
                }
            }
        }
        items.push_back(std::move(it));
        wanted.push_back(std::move(want));
    }

    std::vector<size_t> order(items.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::vector<std::wstring> names;
    names.reserve(items.size());
    for (const ImportItem& i : items) names.push_back(fold_case(i.src.path.filename().native()));
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        return std::tie(items[a].day, items[a].taken_ms, names[a]) < std::tie(items[b].day, items[b].taken_ms, names[b]);
    });
    std::vector<ImportItem> out;
    out.reserve(items.size());
    std::set<std::wstring> claimed;   // the names this batch took, case folded
    for (const size_t i : order) {
        ImportItem& it = items[i];
        if (it.state == ItemState::InDestination) claimed.insert(fold_case(it.target.native()));
        if (it.state == ItemState::New && o.mode == ImportMode::Copy) {
            it.target = free_name(wanted[i], [&](const fs::path& p) { return claimed.count(fold_case(p.native())) != 0; });
            claimed.insert(fold_case(it.target.native()));
        }
        out.push_back(std::move(it));
    }
    return out;
}

uint64_t bytes_to_copy(const std::vector<ImportItem>& items) {
    uint64_t n = 0;
    for (const ImportItem& i : items)
        if (i.state == ItemState::New && i.target != i.src.path) n += i.src.size;   // Add's New has its own path as target
    return n;
}

ImportResult run_import(const std::vector<ImportItem>& items, const ImportOptions& o, const std::function<bool(const ImportProgress&)>& progress,
                        const CopyHooks& hooks) {
    const auto t0 = std::chrono::steady_clock::now();
    ImportResult r;
    ImportProgress pr;
    pr.bytes_total = bytes_to_copy(items);
    for (const ImportItem& i : items)
        if (i.state == ItemState::New || i.state == ItemState::InDestination) ++pr.total;
    const auto rest_from = [&](size_t from) {   // the New photos (to copy) from item `from` on
        size_t n = 0;
        for (size_t k = from; k < items.size(); ++k) n += is_copy_new(items[k], o);
        return n;
    };
    const auto fail = [&](const ImportItem& it, std::wstring why) { r.failed.push_back({it.src.path, std::move(why)}); };

    size_t stopped_at = items.size();   // the item a stop or cancel happened at; items.size() (nothing to catch up) when there was none
    for (size_t k = 0; k < items.size() && r.stop == ImportStop::Finished; ++k) {
        const ImportItem& it = items[k];
        if (it.state == ItemState::InCatalog || it.state == ItemState::Duplicate) continue;
        pr.file = it.src.path;
        uint64_t item_bytes = 0;
        try {
            if (it.state == ItemState::InDestination) {
                r.ready.push_back(photo_ref(it.target));
                ++r.reused;
            } else if (o.mode == ImportMode::Add) {
                r.ready.push_back(it.src);
            } else {
                item_bytes = it.src.size;
                std::error_code ec;
                const fs::path folder = it.target.parent_path();
                // a folder whose existence cannot be told counts as existing: it is never taken away
                const auto existed = [](const fs::path& p) {
                    std::error_code e;
                    const bool x = fs::exists(p, e);
                    return x || bool(e);
                };
                fs::path first_new = folder;   // the topmost folder this photo makes (R4): taken away again, when empty, if the copy fails
                while (!first_new.empty() && first_new.has_parent_path() && first_new.parent_path() != first_new && !existed(first_new.parent_path()))
                    first_new = first_new.parent_path();
                const bool makes_folder = !existed(folder);
                fs::create_directories(folder, ec);   // R4: just before the copy
                if (ec) {
                    fail(it, with_arg(Str::ImportWriteFailed, widen(ec.message())));
                } else {
                    CopyHooks h = hooks;
                    const uint64_t base = pr.bytes_done;
                    h.on_chunk = [&](uint64_t b) {
                        if (hooks.on_chunk && !hooks.on_chunk(b)) return false;
                        ImportProgress p = pr;
                        p.bytes_done = base + b;
                        return progress(p);
                    };
                    CopyResult c = copy_verified(it.src.path, it.target, h);
                    if (c.temp_left) r.temp_left.push_back(fs::path(it.target.native() + L".otaru-part"));   // the end notice lists it in the app's language (ImportTempLeft); c.temp_note stays out of the text
                    switch (c.outcome) {
                        case CopyOutcome::Copied:
                            r.ready.push_back(photo_ref(it.target));
                            ++r.copied;
                            r.bytes += c.bytes;
                            if (fold_case(it.target.filename().native()) != fold_case(it.src.path.filename().native())) r.renamed.emplace_back(it.src.path, it.target);
                            break;
                        case CopyOutcome::Cancelled: r.stop = ImportStop::Cancelled; break;
                        case CopyOutcome::SourceFailed:   // the card is gone: ERROR_DEV_NOT_EXIST, NOT_READY, NO_MEDIA_IN_DRIVE, DEVICE_NOT_CONNECTED
                            if (c.error == 55 || c.error == 21 || c.error == 1112 || c.error == 1167) r.stop = ImportStop::SourceGone;
                            else if (const fs::path root = it.src.path.root_path(); !root.empty() && !fs::exists(root, ec)) r.stop = ImportStop::SourceGone;   // M3: the whole reader is gone (its letter too): one stop, not a failure per photo
                            else fail(it, with_arg(Str::ImportReadFailed, c.text));
                            break;
                        case CopyOutcome::TargetFailed:   // ERROR_DISK_FULL, ERROR_HANDLE_DISK_FULL
                            if (c.error == 112 || c.error == 39) r.stop = ImportStop::DiskFull;
                            else fail(it, with_arg(Str::ImportWriteFailed, c.text));
                            break;
                        case CopyOutcome::Mismatch: fail(it, std::wstring(tr(Str::ImportMismatch))); break;
                        case CopyOutcome::TargetExists: fail(it, std::wstring(tr(Str::ImportNameTaken))); break;
                    }
                    if (c.outcome != CopyOutcome::Copied && makes_folder)   // no empty folder left: only an empty one goes (remove, not remove_all)
                        for (fs::path d = folder;; d = d.parent_path()) {
                            fs::remove(d, ec);
                            if (d == first_new || d.parent_path() == d) break;
                        }
                }
            }
        } catch (const std::exception& e) {   // memory ran out, the file went away the moment after: this photo failed, the rest go on
            fail(it, widen(e.what()));
        }
        if (r.stop != ImportStop::Finished) {   // this photo and the New ones after it were not copied
            r.not_done = 1 + rest_from(k + 1);
            stopped_at = k;
            break;
        }
        ++pr.done;
        pr.bytes_done += item_bytes;
        if (!progress(pr)) {
            r.stop = ImportStop::Cancelled;
            r.not_done = rest_from(k + 1);
            stopped_at = k;
        }
    }
    // after a stop the InDestination photos still to come are on disk already: they are ready for the catalog all the same
    for (size_t k = stopped_at + 1; k < items.size(); ++k)
        if (items[k].state == ItemState::InDestination) {
            r.ready.push_back(photo_ref(items[k].target));
            ++r.reused;
        }
    r.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return r;
}

std::vector<fs::path> read_last_import(const fs::path& file) {
    std::vector<fs::path> v;
    try {
        QFile in(QString::fromStdWString(file.wstring()));
        if (!in.open(QIODevice::ReadOnly)) return {};
        const QByteArray bytes = in.readAll();
        const nlohmann::json j = nlohmann::json::parse(shallow_json({bytes.constData(), size_t(bytes.size())}));
        if (!j.is_object()) return {};
        const auto ver = j.find("version");
        const auto ph = j.find("photos");
        if (ver == j.end() || !ver->is_number_integer() || *ver != 1 || ph == j.end() || !ph->is_array()) return {};
        for (const nlohmann::json& e : *ph)
            if (e.is_string()) v.push_back(widen(e.get<std::string>()));
    } catch (const std::exception&) {
        return {};
    }
    return v;
}

void write_last_import(const fs::path& file, const std::vector<PhotoRef>& photos) {
    {   // M2 (R11): a file a newer OTARU wrote ("version" above ours) is left as it is
        QFile old(QString::fromStdWString(file.wstring()));
        if (old.open(QIODevice::ReadOnly)) {
            const QByteArray bytes = old.readAll();
            const nlohmann::json j = nlohmann::json::parse(shallow_json({bytes.constData(), size_t(bytes.size())}), nullptr, false);
            if (j.is_object() && j.contains("version") && j["version"].is_number_integer() && j["version"].get<int64_t>() > 1) return;
        }
    }
    nlohmann::json j = {{"version", 1}, {"photos", nlohmann::json::array()}};
    for (const PhotoRef& p : photos) j["photos"].push_back(narrow(member_path(p).wstring()));
    const std::string text = j.dump() + "\n";
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    if (const Saved s = save_file(file, text); !s.ok())
        throw std::runtime_error((s.failed == Saved::Failed::Commit ? "cannot commit " : "cannot write ") + narrow(file.wstring()));
}

void rekey_last_import(const fs::path& file, const std::vector<std::pair<fs::path, fs::path>>& members) {
    std::vector<fs::path> list = read_last_import(file);   // empty: missing, unreadable or newer (left alone)
    std::unordered_map<std::wstring, fs::path> to;
    for (const auto& [a, b] : members) to.emplace(normal_path(a).native(), normal_path(b));
    bool changed = false;
    std::vector<PhotoRef> out;   // path-only refs: member_path(r) is the text itself
    for (fs::path& p : list) {
        if (const auto it = to.find(normal_path(p).native()); it != to.end() && it->second.native() != p.native()) {
            p = it->second;
            changed = true;
        }
        out.push_back(PhotoRef{p});
    }
    if (changed) write_last_import(file, out);
}

}  // namespace otaru::app
