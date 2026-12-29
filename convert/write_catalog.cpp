#include "convert/write_catalog.hpp"

#include <QFileInfo>
#include <QSaveFile>
#include <QString>

#include <algorithm>
#include <map>
#include <mutex>
#include <system_error>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

#include "app/catalog.hpp"
#include "app/collections.hpp"
#include "app/edits.hpp"
#include "app/export_batch.hpp"   // batch_settings

namespace otaru::convert {

namespace fs = std::filesystem;
using app::Str;

namespace {

QString qpath(const fs::path& p) { return QString::fromStdWString(p.wstring()); }

// normal_path without a trailing separator
fs::path clean(const fs::path& p) {
    fs::path n = app::normal_path(p);
    return n.has_filename() || !n.has_relative_path() ? n : n.parent_path();
}

// p is one of `folders` or below one, however either is spelled: by text with the case folded, else (the folder is there) as the same folder to
// Windows (8.3 name, junction, mapped drive).
// ponytail: every ancestor is compared with every folder that is there; keep the folders' file ids if thousands of photo folders make the pick slow
bool same_or_inside(const fs::path& p, const std::vector<fs::path>& folders) {
    std::unordered_set<std::wstring> text;
    std::vector<fs::path> there;
    std::error_code ec;
    for (const fs::path& f : folders) {
        const fs::path c = clean(f);
        if (text.insert(app::fold_case(c.native())).second && fs::is_directory(c, ec)) there.push_back(c);
    }
    for (fs::path a = p;; a = a.parent_path()) {
        if (text.contains(app::fold_case(a.native()))) return true;
        if (fs::exists(a, ec))
            for (const fs::path& f : there)
                if (fs::equivalent(a, f, ec)) return true;
        if (a == a.parent_path()) return false;
    }
}

bool is_link(const fs::path& p) {
    const QFileInfo fi(qpath(p));
    return fi.isSymLink() || fi.isJunction();
}

// Takes back what write_catalog made, each file by its name, never through a junction or a link. `made`: the folders it created, the deepest
// first. ours: the files it wrote in d and in d\library; none: the catalog was not made here, and nothing in d is ours to delete. Returns what is still
// there, one path per line.
std::wstring take_back(const fs::path& d, const std::vector<fs::path>& made, const std::vector<std::string>& keys, const std::vector<fs::path>& ours) {
    std::error_code ec;
    if (!ours.empty()) {
        const fs::path edits = d / L"edits", library = d / L"library";
        if (!is_link(edits)) {
            for (const std::string& k : keys) fs::remove(edits / (k + ".json"), ec);
            fs::remove(edits, ec);   // only when empty
        }
        const bool linked = is_link(library);
        for (const fs::path& f : ours)
            if (!linked || f.parent_path() != library) fs::remove(f, ec);
        if (!linked) fs::remove(library, ec);
    }
    for (const fs::path& m : made) fs::remove(m, ec);
    std::wstring left;   // nothing ours too: the folder was new or empty, so what is in it now came from here or meanwhile
    for (fs::directory_iterator it(d, ec), end; !ec && it != end; it.increment(ec)) left += (left.empty() ? L"" : L"\n") + it->path().wstring();
    if (left.empty() && !made.empty() && fs::exists(d, ec)) left = d.wstring();
    return left;
}

std::wstring joined(const std::vector<std::wstring>& sets, size_t from, const std::wstring& name) {
    std::wstring s;
    for (size_t i = from; i < sets.size(); ++i) s += sets[i] + L" > ";
    return s + name;
}

// What MetadataStore's rules change of one file's values, each difference once (R9). Keyword lines are counted over the photos.
using Lines = std::map<std::tuple<Loss, std::wstring, std::wstring>, size_t>;
void compare(const app::PhotoMetadata& raw, const app::PhotoMetadata& kept, const std::wstring& photo, Lines& keywords, Report& report) {
    if (raw.keywords != kept.keywords)
        for (const std::wstring& k : raw.keywords) {
            const std::wstring n = app::normalize_keyword(k);
            const auto at = std::ranges::find_if(kept.keywords, [&](const std::wstring& x) { return app::same_keyword(x, n); });
            if (n.empty() || at == kept.keywords.end()) ++keywords[{Loss::KeywordDropped, k, {}}];
            else if (*at != k) ++keywords[{Loss::KeywordChanged, k, *at}];
        }
    for (size_t i = 0; i < app::kMetaFieldCount; ++i)
        if (raw.fields[i] != kept.fields[i]) report.add(Loss::FieldCut, photo, std::wstring(app::tr(Str(int(Str::MetaTitle) + int(i)))));
}

}  // namespace

std::wstring collection_name(const std::vector<std::wstring>& sets, const std::wstring& name) {
    constexpr size_t kMax = app::CollectionStore::kMaxName;
    std::wstring out = joined(sets, 0, name);
    for (size_t i = 1; out.size() > kMax && i <= sets.size(); ++i) out = L"\u2026 > " + joined(sets, i, name);   // the front sets go first
    if (out.size() > kMax) out = app::CollectionStore::cut_name(name);
    out = QString::fromStdWString(out).trimmed().toStdWString();
    return out.empty() ? L"\u2026" : out;
}

fs::path suggested_catalog(const fs::path& documents) {
    const fs::path folder = documents / L"OTARU";
    fs::path p = folder / L"Lightroom_Catalog.otaru";
    std::error_code ec;
    for (int n = 2; fs::exists(p, ec); ++n) p = folder / (L"Lightroom_Catalog_" + std::to_wstring(n) + L".otaru");
    return p;
}

std::optional<Str> target_refusal(const fs::path& dir, const SourceCatalog& source, const Resolved& resolved) {
    fs::path d;
    try {
        d = clean(dir);
    } catch (const std::exception&) {
        return Str::ConvertTargetNotFolder;
    }
    if (!app::is_catalog_name(d)) return Str::ConvertNotOtaruName;
    std::error_code ec;
    const fs::file_status st = fs::status(d, ec);
    if (!fs::status_known(st)) return Str::ConvertTargetNotFolder;
    if (fs::exists(st)) {
        if (!fs::is_directory(st)) return Str::ConvertTargetNotFolder;
        if (fs::exists(d / L"catalog.json", ec)) return Str::ConvertTargetExists;
        const bool empty = fs::is_empty(d, ec);
        if (ec) return Str::ConvertTargetNotFolder;
        if (!empty) return Str::ConvertTargetNotEmpty;
    }
    if (!source.source_folder.empty() && same_or_inside(d, {source.source_folder})) return Str::ConvertTargetInSource;
    std::vector<fs::path> photos;
    for (const auto& ref : resolved.refs)
        if (ref && ref->copy == 0) photos.push_back(ref->path.parent_path());
    if (same_or_inside(d, photos)) return Str::ConvertTargetInPhotos;
    return std::nullopt;
}

void write_catalog(const SourceCatalog& source, const Resolved& resolved, const fs::path& dir, Report& report, const std::atomic<bool>& stop,
                   const Progress& progress) {
    if (const auto why = target_refusal(dir, source, resolved)) throw ConvertError(*why, dir.wstring());
    step(progress, stop, Str::ConvertStageFind, 0, 0);
    const fs::path d = clean(dir);
    std::vector<fs::path> made;   // the folders that are not there yet, the deepest first
    std::error_code ec;
    for (fs::path a = d; !fs::exists(a, ec) && a != a.parent_path(); a = a.parent_path()) made.push_back(a);
    std::vector<std::string> keys;   // the records' file names
    std::vector<fs::path> ours;      // the files with a fixed name that this call wrote, catalog.json first
    const auto own = [&](const fs::path& file) {   // before it is written: one that is there is somebody else's
        std::error_code e;
        if (fs::symlink_status(file, e).type() != fs::file_type::not_found) throw std::runtime_error(app::narrow(file.wstring()) + " is there already");
        ours.push_back(file);
    };
    std::mutex mu;                   // EditStore's write thread reports into write_error
    std::wstring write_error;
    try {
        fs::create_directories(d);
        // Everything that holds the folder lives in this block: it is closed before anything is taken back.
        const auto cat = app::Catalog::open(d, true);
        if (!cat->created()) throw std::runtime_error("another program made this catalog");
        ours.push_back(d / L"catalog.json");
        const size_t n = source.photos.size();
        std::vector<app::PhotoRef> all;
        std::unordered_map<int64_t, size_t> row;   // id -> index
        for (size_t i = 0; i < n; ++i) row.emplace(source.photos[i].id, i);

        {   // the records: rating, flag and label (R8); a photo with none of them has no record
            step(progress, stop, Str::ConvertStageRecords, 0, n);
            app::EditStore store(cat->edits_dir());
            store.on_error = [&](const std::wstring& text) {
                const std::lock_guard lk(mu);
                if (write_error.empty()) write_error = text;
            };
            const auto written = [&] {
                store.flush();   // every 1,000 too: the queue holds whole settings
                const std::lock_guard lk(mu);
                if (!write_error.empty()) throw std::runtime_error(app::narrow(write_error));
            };
            for (size_t i = 0; i < n; ++i) {
                const auto& ref = resolved.refs[i];
                if (ref && source.photos[i].meta != app::PhotoMeta{}) {
                    app::PhotoRecord record;
                    record.photo = *ref;
                    bool meter = false;
                    record.start = app::batch_settings(std::nullopt, *ref, true, meter);   // as the open of a photo with no record
                    record.start_meta = source.photos[i].meta;
                    keys.push_back(app::photo_key(*ref));
                    store.save(std::move(record));
                    if (keys.size() % 1000 == 0) written();
                }
                step(progress, stop, Str::ConvertStageRecords, i + 1, n);
            }
            written();
        }

        {   // keywords and text: one value per file (R8), one write
            step(progress, stop, Str::ConvertStageMetadata, 0, n);
            std::vector<std::pair<fs::path, app::PhotoMetadata>> changes;
            Lines keywords;
            for (size_t i = 0; i < n; ++i) {
                const auto& ref = resolved.refs[i];
                if (!ref) continue;
                const app::PhotoMetadata& raw = source.photos[i].metadata;
                if (ref->copy == 0) {
                    app::PhotoMetadata kept = app::normalize(raw);
                    compare(raw, kept, ref->path.wstring(), keywords, report);
                    if (!kept.empty()) changes.emplace_back(ref->path, std::move(kept));
                } else if (app::normalize(raw) != app::normalize(source.photos[resolved.kept_as[row[source.photos[i].master]]].metadata)) {
                    report.add(Loss::CopyMetadata, ref->path.wstring() + L" (" + std::to_wstring(ref->copy) + L")");
                }
            }
            for (const auto& [line, count] : keywords) report.add(std::get<0>(line), std::get<1>(line), std::get<2>(line), count);
            own(cat->metadata_file());
            app::MetadataStore(cat->metadata_file()).set(changes);
            step(progress, stop, Str::ConvertStageMetadata, n, n);
        }

        {   // collections (R7)
            const size_t total = source.collections.size();
            step(progress, stop, Str::ConvertStageCollections, 0, total);
            own(cat->collections_file());
            app::CollectionStore store(cat->collections_file());
            for (size_t k = 0; k < total; ++k) {
                const SourceCollection& c = source.collections[k];
                const std::wstring full = joined(c.sets, 0, c.name), name = collection_name(c.sets, c.name);
                uint64_t id = 0;
                if (c.smart) {
                    if (c.smart->rules.empty() || c.smart->rules.size() > app::kMaxRules || !std::ranges::all_of(c.smart->rules, app::rule_valid)) {
                        report.add(Loss::SmartSkipped, full);
                    } else {
                        id = store.create_smart(name, *c.smart);
                        ++report.smart;
                    }
                } else {
                    std::vector<fs::path> members;
                    for (const int64_t photo : c.photos)
                        if (const auto at = row.find(photo); at != row.end())
                            if (const auto& ref = resolved.refs[resolved.kept_as[at->second]]) members.push_back(app::member_path(*ref));
                    id = store.create(name, members);
                    ++report.collections;
                }
                if (const app::Collection* stored = store.find(id); stored && stored->name != full)
                    report.add(Loss::CollectionName, full, stored->name);
                step(progress, stop, Str::ConvertStageCollections, k + 1, total);
            }
        }

        // what was not taken, and what was taken without its file
        std::vector<size_t> unchosen(source.roots.size());
        for (size_t i = 0; i < n; ++i) {
            const auto& ref = resolved.refs[i];
            if (ref) {
                all.push_back(*ref);
                ref->copy ? ++report.copies : ++report.photos;
                if (ref->copy == 0 && ref->size == 0 && ref->mtime_ms == 0) report.add(Loss::MissingFile, ref->path.wstring());
            } else if (resolved.kept_as[i] != i) {
                report.add(Loss::SameFileTwice, resolved.refs[resolved.kept_as[i]]->path.wstring());
            } else {
                ++unchosen[source.photos[i].root];
            }
        }
        for (size_t i = 0; i < unchosen.size(); ++i)
            if (unchosen[i]) report.add(Loss::RootNotChosen, source.roots[i].original, {}, unchosen[i]);
        report.found = resolved.found;

        // the photo list last: a catalog cut off before this is empty, never half a one (R13)
        step(progress, stop, Str::ConvertStagePhotos, 0, all.size());
        own(cat->library_dir() / L"photos.json");
        cat->add_photos(all);
        step(progress, stop, Str::ConvertStagePhotos, all.size(), all.size());

        own(d / L"conversion-report.txt");
        QSaveFile out(qpath(d / L"conversion-report.txt"));
        const QByteArray text = QString::fromStdWString(report_text(report, app::language())).toUtf8();
        if (!out.open(QIODevice::WriteOnly | QIODevice::Text) || out.write(text) != text.size() || !out.commit())
            throw std::runtime_error("conversion-report.txt: " + out.errorString().toStdString());
    } catch (const Cancelled&) {
        if (const std::wstring left = take_back(d, made, keys, ours); !left.empty()) throw ConvertError(Str::ConvertNotRemoved, left);
        throw;
    } catch (const std::exception& e) {
        if (ours.empty() && fs::exists(d / L"catalog.json", ec)) throw ConvertError(Str::ConvertTargetExists, dir.wstring());   // made since the check
        std::wstring why = app::widen(e.what());
        if (const std::wstring left = take_back(d, made, keys, ours); !left.empty())
            why += L"\n" + std::wstring(app::tr(Str::ConvertNotRemoved)) + L":\n" + left;
        throw ConvertError(Str::ConvertWriteFailed, why);
    }
}

}  // namespace otaru::convert
