#include "app/relink.hpp"

#include <algorithm>
#include <cwctype>
#include <limits>
#include <stdexcept>
#include <system_error>
#include <unordered_map>

#include <QFile>
#include <QString>

#include <nlohmann/json.hpp>

#include "app/film_key.hpp"
#include "app/import_copy.hpp"   // scan_tree
#include "app/library.hpp"
#include "app/save_file.hpp"
#include "app/strings.hpp"

namespace otaru::app {

namespace fs = std::filesystem;

namespace {

bool starts_with_ci(const std::wstring& s, const std::wstring& prefix) {
    return s.size() >= prefix.size() && std::equal(prefix.begin(), prefix.end(), s.begin(), [](wchar_t a, wchar_t b) { return fold_case(a) == fold_case(b); });
}

// R6/R7 outcome of one found file for one missing photo
void settle(RelinkPlan& plan, const PhotoRef& from, RelinkCandidate c) {
    if (c.file.size == 0 && c.file.mtime_ms == 0) c.file = photo_ref(c.file.path);   // scan_photos lists paths only
    c.file = master_of(c.file);
    if (c.in_catalog && !c.untouched) plan.blocked.push_back(from);
    else plan.found.push_back({from, c.file, c.in_catalog});
}

std::wstring taken_text(const IndexEntry& e) {   // "2026-12-20 14:03:11.382"
    const int ms = int(e.taken_ms() % 1000);
    std::wstring t = widen(e.taken);
    t += L'.';
    t += wchar_t(L'0' + ms / 100);
    t += wchar_t(L'0' + ms / 10 % 10);
    t += wchar_t(L'0' + ms % 10);
    return t;
}

std::wstring camera_line(const IndexEntry& e, bool full) {
    if (full) return widen(e.make + " " + e.model);
    return widen(e.model.empty() ? e.make : e.model);
}

std::wstring size_text(const IndexEntry& e) { return std::to_wstring(e.width) + L"\u00D7" + std::to_wstring(e.height); }

}  // namespace

std::unordered_set<std::wstring> missing_paths(const std::vector<PhotoRef>& photos, const std::atomic<bool>& stop) {
    std::unordered_set<std::wstring> out, asked;
    std::unordered_map<std::wstring, bool> roots;   // the root's text (case folded) -> it is there
    std::wstring last_root;                         // the previous photo's root as written, and whether it is there: no allocation while it repeats
    bool last_there = true;
    for (const PhotoRef& p : photos) {
        if (stop.load()) return out;
        const fs::path& n = p.path;   // as given: the catalog's paths are normal_path already (read and add), and every user of the set looks up that text
        if (!asked.insert(n.native()).second) continue;   // a copy shares its master's path
        const std::wstring& s = n.native();
        if (last_root.empty() || !starts_with_ci(s, last_root)) {
            const fs::path root = n.root_path();
            const auto [it, fresh] = roots.try_emplace(fold_case(root.native()), false);
            std::error_code ec;
            if (fresh) it->second = fs::exists(root, ec);
            last_root = root.native();
            last_there = it->second;
        }
        std::error_code ec;
        if (!last_there || !fs::exists(n, ec)) out.insert(s);
    }
    return out;
}

bool root_present(const fs::path& p) {
    std::error_code ec;
    return fs::exists(normal_path(p).root_path(), ec);
}

std::vector<PhotoRef> scan_photos(const fs::path& root, bool subfolders, const std::atomic<bool>& stop, size_t max_entries, bool* capped,
                                  std::vector<fs::path>* not_entered) {
    return scan_tree(root, subfolders, stop, max_entries, capped, false, not_entered);
}

std::optional<IndexEntry> read_entry(const PhotoRef& file, const HeaderReader& reader) {
    try {
        return index_entry_of(file, reader ? reader(file.path) : raw::read_header(file.path));
    } catch (...) {   // RawError, bad_alloc, a fake's throw: the header cannot be read
        return std::nullopt;
    }
}

// An unknown value never counts as a match (owner rule): every value of the shot must be there, the time to the ms (a subsec).
bool usable(const IndexEntry& e) {
    return e.taken_ms() != -1 && !e.subsec.empty() && !e.make.empty() && !e.model.empty() && e.width > 0 && e.height > 0;
}

bool same_shot(const IndexEntry& missing, const IndexEntry& file) {
    return usable(missing) && usable(file) && missing.taken_ms() == file.taken_ms() && missing.make == file.make && missing.model == file.model &&
           missing.width == file.width && missing.height == file.height;
}

std::vector<std::wstring> shot_differences(const IndexEntry& missing, const std::optional<IndexEntry>& file) {
    std::vector<std::wstring> out;
    const std::wstring unknown(tr(Str::RelinkUnknown));
    const auto line = [&](Str label, const std::wstring& a, const std::wstring& b) {
        out.push_back(std::wstring(tr(label)) + L" " + a + L" / " + b);
    };
    if (missing.taken_ms() != -1 && !(file && file->taken_ms() == missing.taken_ms())) {
        const std::wstring a = taken_text(missing);
        std::wstring b = file && file->taken_ms() != -1 ? taken_text(*file) : unknown;
        if (b != unknown && a.compare(0, 10, b, 0, 10) == 0) b = b.substr(11);   // the same day: the time only
        line(Str::RelinkDiffTaken, a, b);
    }
    if ((!missing.make.empty() || !missing.model.empty()) && !(file && file->make == missing.make && file->model == missing.model)) {
        std::wstring a = camera_line(missing, false);
        std::wstring b = !file || (file->make.empty() && file->model.empty()) ? unknown : camera_line(*file, false);
        if (a == b) {   // only the maker differs
            a = camera_line(missing, true);
            b = camera_line(*file, true);
        }
        line(Str::RelinkDiffCamera, a, b);
    }
    if (missing.width > 0 && missing.height > 0 && !(file && file->width == missing.width && file->height == missing.height))
        line(Str::RelinkDiffSize, size_text(missing), file && file->width > 0 && file->height > 0 ? size_text(*file) : unknown);
    return out;
}

RelinkPlan plan_relink(const std::vector<MissingPhoto>& missing, const std::vector<RelinkCandidate>& candidates, const HeaderReader& reader,
                       const std::atomic<bool>& stop) {
    std::unordered_map<std::wstring, std::vector<size_t>> by_name;   // the file name, case folded -> candidate numbers
    for (size_t i = 0; i < candidates.size(); ++i) by_name[fold_case(candidates[i].file.path.filename().native())].push_back(i);
    std::unordered_map<std::wstring, std::optional<IndexEntry>> headers;   // a candidate's header is read once, by its path

    enum class Kind { Unreached, NeedsLocate, NotFound, Differs, Ambiguous, Pick };
    struct Verdict {
        Kind kind = Kind::Unreached;
        size_t pick = 0;
    };
    std::vector<Verdict> verdict(missing.size());
    std::unordered_map<size_t, int> chosen;   // candidate number -> how many missing photos picked it
    for (size_t m = 0; m < missing.size(); ++m) {
        if (stop.load()) break;
        const MissingPhoto& mp = missing[m];
        Verdict& v = verdict[m];
        if (!mp.entry || !usable(*mp.entry)) {
            v.kind = Kind::NeedsLocate;
            continue;
        }
        const auto named = by_name.find(fold_case(mp.photo.path.filename().native()));
        if (named == by_name.end()) {
            v.kind = Kind::NotFound;
            continue;
        }
        std::vector<size_t> same;
        for (const size_t c : named->second) {
            const auto [it, fresh] = headers.try_emplace(candidates[c].file.path.native());
            if (fresh) it->second = read_entry(candidates[c].file, reader);
            if (it->second && same_shot(*mp.entry, *it->second)) same.push_back(c);
        }
        if (same.empty()) {
            v.kind = Kind::Differs;
        } else if (same.size() > 1) {
            v.kind = Kind::Ambiguous;
        } else {
            v.kind = Kind::Pick;
            v.pick = same[0];
            ++chosen[same[0]];
        }
    }

    RelinkPlan plan;   // catalog order: the missing list's
    for (size_t m = 0; m < missing.size(); ++m) {
        const PhotoRef& from = missing[m].photo;
        switch (verdict[m].kind) {
            case Kind::Unreached: break;
            case Kind::NeedsLocate: plan.needs_locate.push_back(from); break;
            case Kind::NotFound: plan.not_found.push_back(from); break;
            case Kind::Differs: plan.differs.push_back(from); break;
            case Kind::Ambiguous: plan.ambiguous.push_back(from); break;
            case Kind::Pick:   // one to one: a file two missing photos picked is nobody's
                if (chosen[verdict[m].pick] > 1) plan.ambiguous.push_back(from);
                else settle(plan, from, candidates[verdict[m].pick]);
                break;
        }
    }
    return plan;
}

RelinkPlan pair_folder(const fs::path& old_folder, const fs::path& new_folder, const std::vector<MissingPhoto>& missing,
                       const HeaderReader& reader, const std::function<RelinkCandidate(const PhotoRef&)>& mark, const std::function<void()>& tick) {
    std::wstring prefix = normal_path(old_folder).native();   // compared once per photo as text, no allocation
    if (!prefix.empty() && prefix.back() != L'\\') prefix += L'\\';
    const fs::path new_root = normal_path(new_folder);

    RelinkPlan plan;
    for (const MissingPhoto& mp : missing) {
        // R20: only photos under the old folder (itself or a subfolder); the new place is the same relative path
        const std::wstring& old_path = mp.photo.path.native();
        if (old_path.size() <= prefix.size() || !starts_with_ci(old_path, prefix)) continue;
        if (tick) tick();
        const fs::path target = new_root / old_path.substr(prefix.size());

        if (!mp.entry || !usable(*mp.entry)) {
            plan.needs_locate.push_back(mp.photo);
            continue;
        }
        const PhotoRef file = photo_ref(target);   // the one stat: size 0 and time 0 is photo_ref's mark of "not a file"
        if (file.size == 0 && file.mtime_ms == 0) {
            plan.not_found.push_back(mp.photo);
            continue;
        }
        const auto entry = read_entry(file, reader);
        if (!entry || !same_shot(*mp.entry, *entry)) {
            plan.differs.push_back(mp.photo);
            continue;
        }
        RelinkCandidate c = mark(file);
        c.file = file;
        settle(plan, mp.photo, c);
    }
    return plan;
}

std::vector<RelinkPair> with_copy_pairs(const std::vector<RelinkMatch>& matches, const std::vector<PhotoRef>& catalog) {
    std::unordered_map<std::wstring, std::vector<const PhotoRef*>> copies;   // a path -> its copies, in catalog (copy) order
    for (const PhotoRef& p : catalog)
        if (p.copy) copies[p.path.native()].push_back(&p);
    std::vector<RelinkPair> out;
    for (const RelinkMatch& m : matches) {
        out.push_back({m.from, m.to, m.merge});
        if (const auto it = copies.find(m.from.path.native()); it != copies.end())
            for (const PhotoRef* c : it->second) {
                PhotoRef to = m.to;
                to.copy = c->copy;
                out.push_back({*c, to, false});
            }
    }
    return out;
}

RelinkCheck check_relink(const std::vector<RelinkPair>& asked, RelinkStores& s) {
    std::unordered_map<std::wstring, const PhotoRef*> listed;   // member_path -> the entry
    std::unordered_map<std::wstring, size_t> per_path;          // a path -> its entries (master and copies)
    for (const PhotoRef& p : s.catalog.photos()) {
        listed.emplace(member_path(p).native(), &p);
        ++per_path[p.path.native()];
    }
    // final review I2: a copy the list does not hold is never judged here (its master is); the journal's copies of a master that goes are added at the end
    std::vector<RelinkPair> pairs;
    for (const RelinkPair& p : asked)
        if (!p.from.copy || listed.contains(member_path(p.from).native())) pairs.push_back(p);
    std::unordered_set<std::wstring> members;   // every plain collection's members (normal already)
    for (const Collection& c : s.collections.list())
        for (const fs::path& m : c.photos) members.insert(m.native());
    std::unordered_set<std::wstring> merging;   // the `to` paths of merge pairs: their copies' pairs may meet the untouched master entry
    for (const RelinkPair& p : pairs)
        if (p.merge) merging.insert(normal_path(p.to.path).native());

    const auto why_not = [&](const RelinkPair& p) -> std::optional<RelinkSkipWhy> {
        if (const auto f = listed.find(member_path(p.from).native()); f == listed.end() || !(*f->second == p.from)) return RelinkSkipWhy::FromNotListed;
        try {
            s.edits.load(p.from);
        } catch (const std::exception&) {
            return RelinkSkipWhy::FromRecordUnreadable;
        }
        // re-review New 3: a store that cannot be written and holds something of `from` would fail stage 3 on every try (the catalog stuck read only)
        if ((!s.metadata.writable() && !s.metadata.get(p.from.path).empty()) || (!s.collections.writable() && members.contains(member_path(p.from).native())))
            return RelinkSkipWhy::FromStoreReadOnly;
        PhotoRef to = p.to;
        to.path = normal_path(to.path);   // a found file's path may be spelt otherwise; the catalog's are normal
        std::error_code ec;
        if (!fs::is_regular_file(to.path, ec)) return RelinkSkipWhy::ToGone;   // the Task 1 review: checked again right before the change
        const auto n = per_path.find(to.path.native());
        if (n != per_path.end()) {   // a merge may meet exactly the untouched master entry
            if (!merging.contains(to.path.native()) || n->second != 1 || !listed.contains(member_path(master_of(to)).native())) return RelinkSkipWhy::ToListed;
        }
        try {
            if (s.edits.load(to)) return RelinkSkipWhy::ToHasRecord;
        } catch (const std::exception&) {
            return RelinkSkipWhy::ToHasRecord;
        }
        if (!s.metadata.get(to.path).empty()) return RelinkSkipWhy::ToHasMetadata;
        if (members.contains(member_path(to).native())) return RelinkSkipWhy::ToInCollection;
        return std::nullopt;
    };
    const auto normal_to = [](RelinkPair p) {
        p.to.path = normal_path(p.to.path);
        return p;
    };
    // I1: pairs against each other: never two photos onto one key, never a `to` that another pair moves away
    std::unordered_set<std::wstring> froms, tos, seen_from;   // member texts
    for (const RelinkPair& p : pairs) froms.insert(member_path(p.from).native());
    std::unordered_map<std::wstring, std::optional<RelinkSkipWhy>> verdict;   // from's path (a master and its copies) -> the first reason found
    for (const RelinkPair& p : pairs) {
        const std::wstring t = member_path(normal_to(p).to).native();
        const bool to_twice = !tos.insert(t).second;
        const bool from_twice = !seen_from.insert(member_path(p.from).native()).second;
        auto& v = verdict[p.from.path.native()];
        if (!v) v = to_twice || from_twice || froms.contains(t) ? std::optional(RelinkSkipWhy::ToInBatch) : why_not(p);
    }
    RelinkCheck out;
    for (const RelinkPair& p : pairs) {
        if (const auto& v = verdict[p.from.path.native()]) out.skipped.push_back({p.from, *v});
        else out.go.push_back(normal_to(p));   // M1: the spelling the checks saw
    }
    // final review I2: a virtual copy taken out of the list (Remove: its record, journal entries and memberships stay for an undo) follows its master, so the
    // undo brings it back at the new path. Only a copy a virtual_copy group lists (nothing else can bring it back) and only onto a free key: no record,
    // not listed, not a member; a copy whose record cannot be read stays (it would stop the change half way).
    std::unordered_map<std::wstring, std::vector<PhotoRef>> held;   // a master's path -> its unlisted copies in the journal
    for (const PhotoRef& c : s.journal.journal_copies())
        if (!listed.contains(member_path(c).native())) held[c.path.native()].push_back(c);
    if (held.empty()) return out;
    const size_t masters = out.go.size();
    for (size_t i = 0; i < masters; ++i) {
        const RelinkPair p = out.go[i];   // (go grows below)
        const auto it = p.from.copy ? held.end() : held.find(p.from.path.native());
        if (it == held.end()) continue;
        for (const PhotoRef& c : it->second) {
            if (!(master_of(c) == p.from)) continue;   // the copy of another version of the file
            PhotoRef to = p.to;
            to.copy = c.copy;
            const std::wstring t = member_path(to).native();
            if (!s.collections.writable() && members.contains(member_path(c).native())) continue;   // re-review New 3: its membership cannot move
            if (listed.contains(t) || members.contains(t) || !tos.insert(t).second) continue;
            try {
                s.edits.load(c);
                if (s.edits.load(to)) continue;
            } catch (const std::exception&) {
                continue;
            }
            out.go.push_back({c, to, false});
        }
    }
    return out;
}

namespace {

QString qpath(const fs::path& p) { return QString::fromStdWString(p.wstring()); }

nlohmann::json ref_json(const PhotoRef& r) {
    nlohmann::json j{{"p", narrow(r.path.wstring())}, {"s", r.size}, {"m", r.mtime_ms}};
    if (r.copy) j["c"] = r.copy;
    return j;
}

std::optional<PhotoRef> ref_from(const nlohmann::json& j) {
    if (!j.is_object()) return std::nullopt;
    const auto p = j.find("p"), sz = j.find("s"), m = j.find("m"), c = j.find("c");
    if (p == j.end() || !p->is_string() || sz == j.end() || !sz->is_number_unsigned() || m == j.end() || !m->is_number_integer()) return std::nullopt;
    if (m->is_number_unsigned() && m->get<uint64_t>() > uint64_t(std::numeric_limits<int64_t>::max())) return std::nullopt;
    PhotoRef r{fs::path(widen(p->get<std::string>())), sz->get<uint64_t>(), m->get<int64_t>()};
    if (c != j.end()) {
        if (!c->is_number_unsigned() || c->get<uint64_t>() == 0 || c->get<uint64_t>() > std::numeric_limits<uint32_t>::max()) return std::nullopt;
        r.copy = uint32_t(c->get<uint64_t>());
    }
    return r;
}

void stage(const RelinkHooks& h, int k) {
    if (h.after_stage) h.after_stage(k);
}

// R11 steps 2..6: each again-safe, so a crash anywhere is finished by running them all again
void apply(const std::vector<RelinkPair>& pairs, RelinkStores& s, const RelinkHooks& h) {
    for (const RelinkPair& p : pairs) {
        try {
            s.edits.rekey(p.from, p.to);
        } catch (const std::logic_error&) {
            // final review I3: both keys hold a record and they differ (an edit made under the old key after a stage failed, before this fix refused it).
            // Neither is proven a copy of the other, so both files stay: `to`'s (the record the relink moved) is the one the list shows, `from`'s is kept
            // on disk untouched. The rest of the relink goes on, so the intent can always be finished.
        }
    }
    stage(h, 2);
    std::vector<std::pair<PhotoRef, PhotoRef>> refs;
    std::vector<std::pair<fs::path, fs::path>> paths, members;   // the masters' paths (metadata: a copy shares its master's), every member text
    std::vector<CatalogRelink> list;
    for (const RelinkPair& p : pairs) {
        refs.push_back({p.from, p.to});
        if (!p.from.copy) paths.push_back({p.from.path, p.to.path});
        members.push_back({member_path(p.from), member_path(p.to)});
        list.push_back({p.from, p.to, p.merge});
    }
    s.journal.rekey(refs);
    stage(h, 3);
    s.metadata.rekey(paths);
    s.collections.rekey(members);
    rekey_last_import(s.last_import, members);
    stage(h, 4);
    s.catalog.relink(list);   // the commit
    stage(h, 5);
    std::error_code ec;
    // ponytail: tried twice; one that still fails leaves the intent, and the next open runs the again-safe steps once more
    if (!fs::remove(s.intent, ec) && ec) fs::remove(s.intent, ec);
}

}  // namespace

void relink_catalog(const std::vector<RelinkPair>& given, RelinkStores& s, const RelinkHooks& h) {
    if (given.empty()) return;
    std::vector<RelinkPair> go = given;
    if (const auto left = finish_relink(s)) {   // I3: an interrupted relink is finished first, never overwritten; a failed stage throws here
        if (!left->empty()) throw std::runtime_error("an interrupted relink cannot be finished: " + narrow(*left));
        go = check_relink(go, s).go;   // the finished pairs may have taken a `to` or a `from` of these
        if (go.empty()) return;
    }
    nlohmann::json pairs = nlohmann::json::array();
    for (const RelinkPair& p : go) {
        nlohmann::json e{{"from", ref_json(p.from)}, {"to", ref_json(p.to)}};
        if (p.merge) e["merge"] = true;
        pairs.push_back(std::move(e));
    }
    const std::string text = nlohmann::json{{"version", 1}, {"pairs", std::move(pairs)}}.dump() + "\n";
    std::error_code ec;
    fs::create_directories(s.intent.parent_path(), ec);
    if (const Saved w = save_file(s.intent, text); !w.ok()) throw std::runtime_error("cannot write " + narrow(s.intent.wstring()) + ": " + w.why);
    stage(h, 1);
    apply(go, s, h);
}

std::optional<std::wstring> finish_relink(RelinkStores& s, const RelinkHooks& h) {
    QFile in(qpath(s.intent));
    if (!in.exists()) return std::nullopt;
    const std::wstring unreadable = L"relink.json cannot be read";
    if (!in.open(QIODevice::ReadOnly)) return unreadable;
    const QByteArray bytes = in.readAll();
    if (in.error() != QFileDevice::NoError) return unreadable;
    in.close();
    const nlohmann::json j = nlohmann::json::parse(shallow_json({bytes.constData(), size_t(bytes.size())}), nullptr, false);
    if (j.is_discarded() || !j.is_object()) return unreadable;
    const auto version = j.find("version"), list = j.find("pairs");
    if (version == j.end() || !version->is_number_unsigned() || version->get<uint64_t>() == 0) return unreadable;
    if (version->get<uint64_t>() > 1) return L"relink.json is a newer OTARU's";
    if (list == j.end() || !list->is_array()) return unreadable;
    std::vector<RelinkPair> pairs;
    for (const nlohmann::json& e : *list) {   // every pair read before anything changes
        if (!e.is_object()) return unreadable;
        const auto from = e.find("from"), to = e.find("to"), merge = e.find("merge");
        if (from == e.end() || to == e.end() || (merge != e.end() && !merge->is_boolean())) return unreadable;
        const auto f = ref_from(*from), t = ref_from(*to);
        if (!f || !t || f->copy != t->copy) return unreadable;
        pairs.push_back({*f, *t, merge != e.end() && merge->get<bool>()});
    }
    apply(pairs, s, h);
    return std::wstring();
}

size_t rename_caches(const fs::path& previews, const std::vector<std::pair<fs::path, fs::path>>& moves) {
    size_t moved = 0;
    try {
        std::wstring root = normal_path(previews).native();
        if (!root.empty() && root.back() != L'\\') root += L'\\';
        const auto inside = [&](const fs::path& p) {
            const fs::path n = normal_path(p);
            return n.native().size() > root.size() && starts_with_ci(n.native(), root);   // normal_path resolved any ".."
        };
        for (const auto& [from, to] : moves) {
            try {
                if (!inside(from) || !inside(to)) continue;
                std::error_code ec;
                if (!fs::is_regular_file(from, ec)) continue;
                const fs::file_status st = fs::symlink_status(to, ec);
                if (!fs::status_known(st) || fs::exists(st)) continue;   // never over a file (rename would replace it)
                fs::create_directories(to.parent_path(), ec);   // C6: the new key's 2-character folder
                if (ec) continue;
                fs::rename(from, to, ec);
                if (!ec) ++moved;
            } catch (...) {
            }
        }
    } catch (...) {
    }
    return moved;
}

std::vector<std::pair<fs::path, fs::path>> cache_moves(const RelinkPair& pair, const fs::path& previews, const std::optional<PhotoRecord>& record,
                                                        bool auto_exposure, OutputGamut gamut, std::string_view stamp) {
    std::vector<std::pair<fs::path, fs::path>> out;
    if (pair.from.size != pair.to.size || pair.from.mtime_ms != pair.to.mtime_ms) return out;   // N6
    const uint64_t from_id = photo_id(pair.from), to_id = photo_id(pair.to);
    out.emplace_back(previews / (photo_key(pair.from) + ".jpg"), previews / (photo_key(pair.to) + ".jpg"));
    if (!record) return out;   // N4
    RenderSettings s = current_settings(*record);
    {   // the film thumbnail: the key the grid asks with (FilmThumbs), only the photo id differs
        RenderSettings f = s;
        const int ae = thumb_exposure(f, auto_exposure);
        const auto name = [&](uint64_t id) {
            const std::string hex = film_key_hex(film_key(id, f, ae, stamp, gamut));
            return previews / L"film" / hex.substr(0, 2) / (hex + ".jpg");
        };
        out.emplace_back(name(from_id), name(to_id));
    }
    s.auto_exposure = auto_exposure;   // the settings the window shows (MainWindow::live)
    const std::string from_hex = film_key_hex(from_id), to_hex = film_key_hex(to_id);
    const std::string prefix = from_hex + "_" + film_key_hex(standard_tag(from_id, s, gamut, stamp)) + "_";
    const std::string to_prefix = to_hex + "_" + film_key_hex(standard_tag(to_id, s, gamut, stamp)) + "_";   // the tag has the photo id in it
    std::error_code ec;
    for (fs::directory_iterator it(previews / L"standard" / from_hex.substr(0, 2), ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (name.starts_with(prefix) && name.ends_with(".jxl"))
            out.emplace_back(it->path(), previews / L"standard" / to_hex.substr(0, 2) / (to_prefix + name.substr(prefix.size())));
    }
    return out;
}

// Each listed photo whose file has another size or time in `now`: f(the photo as listed, the file as it is now)
template <class F>
static void each_changed(const std::vector<PhotoRef>& now, const std::vector<PhotoRef>& listed, F&& f) {
    std::unordered_map<std::wstring_view, const PhotoRef*> disk;
    disk.reserve(now.size());
    for (const PhotoRef& r : now)
        if (r.copy == 0) disk.emplace(r.path.native(), &r);
    for (const PhotoRef& p : listed)
        if (const auto d = disk.find(p.path.native()); d != disk.end() && (p.size != d->second->size || p.mtime_ms != d->second->mtime_ms)) f(p, *d->second);
}

size_t changed_photos(const std::vector<PhotoRef>& now, const std::vector<PhotoRef>& listed) {
    size_t n = 0;
    each_changed(now, listed, [&](const PhotoRef&, const PhotoRef&) { ++n; });
    return n;
}

FollowResult follow_changed_files(const std::vector<PhotoRef>& now, const std::vector<PhotoRef>& listed, EditStore& edits, LibraryJournal* journal,
                                  const std::function<bool(size_t)>& next) {
    struct File {
        PhotoRef old;   // the master as listed (as on the disk when only a copy has other values)
        std::vector<std::pair<PhotoRef, PhotoRef>> pairs;
    };
    std::vector<File> files;
    std::unordered_map<std::wstring_view, size_t> at;   // path -> index in files
    each_changed(now, listed, [&](const PhotoRef& p, const PhotoRef& disk) {
        const auto [it, fresh] = at.emplace(disk.path.native(), files.size());
        if (fresh) files.push_back({disk, {}});
        File& f = files[it->second];
        if (p.copy == 0) f.old = p;
        PhotoRef to = disk;
        to.copy = p.copy;
        f.pairs.emplace_back(p, std::move(to));
    });
    FollowResult out;
    out.changed = files.size();
    std::vector<std::pair<PhotoRef, PhotoRef>> journal_pairs;
    std::vector<const File*> unmoved;   // no record of theirs moved: they stay with the list when the journal cannot follow
    bool stopped = false;
    bool try_again = true;   // until a second try did not help: a lock is waited for 2 s, so many locked records cost one try each and one more in all
    for (File& f : files) {
        stopped = stopped || (next && !next(f.pairs.size()));
        if (stopped) {   // not reached: they stay with the list, the next open goes on
            out.stays.push_back(f.old);
            continue;
        }
        std::vector<std::pair<PhotoRef, PhotoRef>> moved, bare;   // the records at their new key now; the photos without one
        std::vector<PhotoRef> kept;
        std::string why;
        bool back = false;   // a failure that may pass: nothing of the file is to move
        // re-review New 2: pair by pair, so a copy whose record cannot be read keeps neither its master's nor the other copies' records behind
        for (const auto& [from, to] : f.pairs) {
            try {
                const bool had = edits.load(to).has_value();   // another file version's, or moved before: not a sign of this move
                if (had && edits.load(from)) {
                    kept.push_back(from);
                    continue;
                }
                bool at_new = false;
                for (int tries = 1;; ++tries) {
                    try {
                        at_new = edits.rekey(from, to);
                        break;
                    } catch (const RecordError&) {
                        throw;
                    } catch (const std::exception&) {
                        if (tries == 1 && try_again) continue;
                        try_again = false;
                        moved.emplace_back(from, to);   // `to` may be written already, `from`'s remove failed: taken off again below
                        throw;
                    }
                }
                (at_new && !had ? moved : bare).emplace_back(from, to);
            } catch (const RecordError& e) {   // stays at its old key (also when `to` cannot be read)
                if (why.empty()) why = e.what();
            } catch (const std::exception& e) {
                why = e.what();
                back = true;
                break;
            }
        }
        if (back) {   // final review I2: the file as a whole, or the list would have the new values for a record left at its old key
            for (const auto& [from, to] : moved) {
                try {
                    edits.rekey(to, from);   // never over another record
                } catch (const std::exception& e) {   // stays at its new key: relink.hpp says why the list keeps the old values all the same
                    why += std::string("; ") + e.what();
                }
            }
            moved.clear();
        }
        if (out.failed.empty()) out.failed = why;
        // final review M2: nothing moved: the list keeps the old entry and the next open does it again. A record at its new key (re-review New 2):
        // the list follows it, else its edits would hide behind the old key while a new edit is saved under that one
        if (!why.empty() && moved.empty()) {
            out.stays.push_back(f.old);   // re-review 2 m1: nothing moved, the journal stays with the list
            continue;
        }
        out.kept_old.insert(out.kept_old.end(), kept.begin(), kept.end());
        if (moved.empty() && !bare.empty()) unmoved.push_back(&f);
        journal_pairs.insert(journal_pairs.end(), moved.begin(), moved.end());
        journal_pairs.insert(journal_pairs.end(), bare.begin(), bare.end());
    }
    if (journal && !journal_pairs.empty()) {
        try {
            journal->rekey(journal_pairs);   // once for all files: it reads every group's file
        } catch (const std::exception& e) {
            if (out.failed.empty()) out.failed = e.what();
            for (const File* f : unmoved) out.stays.push_back(f->old);
        }
    }
    return out;
}

fs::path nearest_existing_folder(const fs::path& p) {
    fs::path q = normal_path(p).parent_path();
    while (!q.empty()) {
        std::error_code ec;
        if (fs::is_directory(q, ec)) return q;
        const fs::path up = q.parent_path();
        if (up == q) break;   // the root, and it is not there
        q = up;
    }
    return {};
}

}  // namespace otaru::app
