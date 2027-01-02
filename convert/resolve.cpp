#include "convert/resolve.hpp"

#include <QDir>
#include <QString>

#include <algorithm>
#include <numeric>
#include <unordered_map>
#include <utility>

#include "app/relink.hpp"   // root_present

namespace otaru::convert {

namespace fs = std::filesystem;
using app::fold_case;

namespace {

// The disk as its folder listings say it, each folder listed once (R6). Names are matched with the case folded.
class Disk {
public:
    explicit Disk(const std::atomic<bool>& stop) : stop_(stop) {}
    // p (normal_path's) with every name the disk has spelled as the disk spells it; from the first folder it does not have on, the rest stays as given
    // and nothing is looked for. second: the file is there, and the ref holds its size and time (else 0, 0).
    std::pair<app::PhotoRef, bool> find(const fs::path& p) {
        fs::path dir = p.root_path();
        std::wstring rest;   // the folders from the first missing one on, put on dir at once: one by one each would cost the whole path again
        bool there = true;
        for (const fs::path& part : p.parent_path().relative_path()) {
            if (stop_) throw Cancelled{};
            if (there) {
                const auto [at, fresh] = folders(dir).try_emplace(fold_case(wide(part)));
                std::error_code ec;
                if (fresh && fs::is_directory(dir / part, ec)) at->second = part;   // not in the listing: a short (8.3) name, or dir may not be listed
                there = !at->second.empty();
                if (there) {
                    dir /= at->second;
                    continue;
                }
            }
            rest += wide(part) + kSlash;
        }
        if (!there) return {{dir / (rest + wide(p.filename()))}, false};
        const auto& in = files(dir);
        if (const auto it = in.find(fold_case(wide(p.filename()))); it != in.end()) return {it->second, true};
        return {{dir / p.filename()}, false};
    }

private:
    std::unordered_map<std::wstring, fs::path>& folders(const fs::path& dir) {   // folded name -> name; an empty one: asked for, and not there
        const auto [at, fresh] = folders_.try_emplace(fold_case(wide(dir)));
        if (fresh)
            for (const QString& name : QDir(QString::fromStdWString(dir.wstring())).entryList(QDir::Dirs | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot))
                at->second.emplace(fold_case(name.toStdWString()), name.toStdWString());
        return at->second;
    }
    const std::unordered_map<std::wstring, app::PhotoRef>& files(const fs::path& dir) {
        const auto [at, fresh] = files_.try_emplace(fold_case(wide(dir)));
        if (fresh) {
            try {
                for (app::PhotoRef& r : app::list_folder(dir)) at->second.emplace(fold_case(wide(r.path.filename())), std::move(r));
            } catch (const std::runtime_error&) {   // no such folder, or one that cannot be listed: its photos are missing
            }
        }
        return at->second;
    }
    const std::atomic<bool>& stop_;
    std::unordered_map<std::wstring, std::unordered_map<std::wstring, fs::path>> folders_;
    std::unordered_map<std::wstring, std::unordered_map<std::wstring, app::PhotoRef>> files_;
};

}  // namespace

Resolved resolve(const SourceCatalog& s, const std::atomic<bool>& stop, const Progress& progress) {
    Resolved r;
    const size_t n = s.photos.size();
    r.refs.resize(n);
    r.kept_as.resize(n);
    std::iota(r.kept_as.begin(), r.kept_as.end(), size_t(0));
    r.roots.resize(s.roots.size());
    std::unordered_map<int64_t, size_t> row;   // id -> index
    for (size_t i = 0; i < n; ++i) row.emplace(s.photos[i].id, i);
    Disk disk(stop);
    std::vector<bool> present(s.roots.size());   // a drive that is not there is asked once, not folder by folder
    for (size_t i = 0; i < s.roots.size(); ++i) present[i] = s.roots[i].folder.is_absolute() && app::root_present(s.roots[i].folder);
    std::unordered_map<std::wstring, size_t> seen;   // folded path -> the row taken
    std::vector<size_t> copies;
    for (size_t i = 0; i < n; ++i) {
        step(progress, stop, app::Str::ConvertStageFind, i, n);
        const SourcePhoto& p = s.photos[i];
        if (p.master && row.contains(p.master)) {
            copies.push_back(i);
            continue;
        }
        const SourceRoot& root = s.roots[p.root];
        RootCount& count = r.roots[p.root];
        if (!root.folder.is_absolute()) {   // no Windows path: normal_path would put it on this drive (R6)
            ++count.total;
            ++r.total;
            continue;
        }
        const fs::path full = app::normal_path(root.folder / fs::path(p.relative).relative_path());
        const auto [ref, there] = present[p.root] ? disk.find(full) : std::pair<app::PhotoRef, bool>{{full}, false};
        const auto [at, fresh] = seen.emplace(fold_case(wide(ref.path)), i);
        if (!fresh) {
            r.kept_as[i] = at->second;
            continue;
        }
        r.refs[i] = ref;
        ++count.total;
        ++r.total;
        if (there) {
            ++count.found;
            ++r.found;
        }
    }
    // virtual copies are 1, 2, ... in the order of the source's ids (R8)
    std::ranges::sort(copies, {}, [&](size_t i) { return s.photos[i].id; });
    std::unordered_map<size_t, uint32_t> numbers;   // the file's row -> its last copy number
    for (const size_t i : copies) {
        const size_t file = r.kept_as[row[s.photos[i].master]];
        if (!r.refs[file]) continue;
        r.refs[i] = r.refs[file];
        r.refs[i]->copy = ++numbers[file];
    }
    step(progress, stop, app::Str::ConvertStageFind, n, n);
    return r;
}

}  // namespace otaru::convert
