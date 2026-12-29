#include "convert/xmp_read.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStringList>
#include <QXmlStreamReader>

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <set>
#include <stdexcept>
#include <unordered_map>

#include "app/library.hpp"

namespace otaru::convert {

namespace fs = std::filesystem;
using app::MetaField;
using app::Str;
using app::fold_case;

namespace {

constexpr QLatin1StringView kRdf("http://www.w3.org/1999/02/22-rdf-syntax-ns#"), kXmp("http://ns.adobe.com/xap/1.0/"),
    kDc("http://purl.org/dc/elements/1.1/"), kLr("http://ns.adobe.com/lightroom/1.0/");
// What a sidecar may also hold of the photo, which this tool does not read (R12): named in the report
struct Unread { QLatin1StringView ns; const char16_t* name; const wchar_t* shown; };
constexpr std::array<Unread, 8> kUnread{{{kDc, u"creator", L"dc:creator"},
                                         {kDc, u"rights", L"dc:rights"},
                                         {QLatin1StringView("http://ns.adobe.com/photoshop/1.0/"), u"City", L"photoshop:City"},
                                         {QLatin1StringView("http://ns.adobe.com/photoshop/1.0/"), u"State", L"photoshop:State"},
                                         {QLatin1StringView("http://ns.adobe.com/photoshop/1.0/"), u"Country", L"photoshop:Country"},
                                         {QLatin1StringView("http://iptc.org/std/Iptc4xmpCore/1.0/xmlns/"), u"Location", L"Iptc4xmpCore:Location"},
                                         {QLatin1StringView("http://ns.adobe.com/xmp/1.0/DynamicMedia/"), u"pick", L"xmpDM:pick"},
                                         {QLatin1StringView("http://ns.adobe.com/xmp/1.0/DynamicMedia/"), u"good", L"xmpDM:good"}}};

// The text of one property: its own (simple), or its rdf:li items (an Alt, a Bag, a Seq)
struct Property {
    QString simple;
    QStringList items, langs;
};

// What the property element the reader is at holds; the reader is left at its end
Property read_property(QXmlStreamReader& x) {
    Property p;
    for (int depth = 1, li = 0; depth && !x.atEnd();) {
        switch (x.readNext()) {
        case QXmlStreamReader::StartElement:
            ++depth;
            if (!li && x.namespaceUri() == kRdf && x.name() == u"li") {
                li = depth;
                p.items << QString();
                p.langs << x.attributes().value(QLatin1StringView("xml:lang")).toString();
            }
            break;
        case QXmlStreamReader::EndElement:
            if (depth == li) li = 0;
            --depth;
            break;
        case QXmlStreamReader::Characters:
            if (li) p.items.back() += x.text();
            else if (depth == 1) p.simple += x.text();
            break;
        default: break;
        }
    }
    return p;
}

struct Lists { QStringList hierarchy, subject; bool has_hierarchy = false, has_subject = false; };

void take_rating(XmpValues& out, const QString& value) {
    const QString s = value.trimmed();
    if (s.isEmpty()) return;
    bool ok = false;
    const double d = s.toDouble(&ok);
    if (ok && d == std::floor(d) && d >= -1 && d <= 5) out.rating = int(d);
    else out.odd_rating = s.left(40).toStdWString();
}

void take(XmpValues& out, Lists& lists, QStringView ns, QStringView name, const Property& p) {
    const auto one = [&] { return p.items.isEmpty() ? p.simple.trimmed() : p.items.front(); };
    const auto text = [&](std::optional<std::wstring>& to, MetaField field) {   // the x-default of an Alt, else its first
        const qsizetype at = std::max<qsizetype>(p.langs.indexOf(QLatin1StringView("x-default")), 0);
        const QString taken = p.items.isEmpty() ? p.simple.trimmed() : p.items[at];
        to = taken.toStdWString();
        if (std::ranges::any_of(p.items, [&](const QString& s) { return s != taken; })) out.more_languages.push_back(field);
    };
    if (ns == kXmp && name == u"Rating") take_rating(out, one());
    else if (ns == kXmp && name == u"Label") out.label = one().toStdWString();
    else if (ns == kDc && name == u"title") text(out.title, MetaField::Title);
    else if (ns == kDc && name == u"description") text(out.caption, MetaField::Caption);
    else if (ns == kDc && name == u"subject") lists.subject += p.items, lists.has_subject = true;
    else if (ns == kLr && name == u"hierarchicalSubject") lists.hierarchy += p.items, lists.has_hierarchy = true;
    else
        for (const Unread& u : kUnread)
            if (ns == u.ns && name == QStringView(u.name) && std::ranges::find(out.others, u.shown) == out.others.end()) out.others.emplace_back(u.shown);
}

// R9, R12: the hierarchy when it has a keyword, else dc:subject; a '>' inside a name would become a level
void keywords_of(XmpValues& out, const Lists& lists) {
    if (!lists.has_hierarchy && !lists.has_subject) return;
    const auto name = [](QString s) { return s.replace(u'>', u' '); };
    std::vector<std::wstring> taken;
    std::set<std::wstring> levels;
    const auto note = [&](const QString& raw, const QString& kept) {
        if (raw != kept) out.changed_keywords.emplace_back(raw.toStdWString(), kept.toStdWString());
    };
    for (const QString& item : lists.hierarchy) {
        QStringList parts = item.split(u'|');
        const QString raw = parts.join(QLatin1StringView(" > "));
        for (QString& part : parts) {
            part = name(part);
            levels.insert(fold_case(part.trimmed().toStdWString()));
        }
        const QString kept = parts.join(QLatin1StringView(" > "));
        note(raw, kept);
        taken.push_back(kept.toStdWString());
    }
    if (lists.hierarchy.isEmpty()) {
        for (const QString& item : lists.subject) {
            note(item, name(item));
            taken.push_back(name(item).toStdWString());
        }
    } else {
        for (const QString& item : lists.subject)
            if (!levels.contains(fold_case(name(item).trimmed().toStdWString()))) out.left_keywords.push_back(item.toStdWString());
    }
    out.keywords = std::move(taken);
}

// R12: <name>.xmp and <name>.<ext>.xmp, from the folders' listings (each listed once). Links are not followed.
class Sidecars {
public:
    // `photo`'s own, else the one by its name alone when that is its (a RAW's before a JPEG's); empty: none
    fs::path of(const fs::path& photo) {
        const Folder& f = folder(photo.parent_path());
        if (const auto at = f.xmp.find(fold_case(photo.filename().native() + L".xmp")); at != f.xmp.end()) return at->second;
        if (!is_raw(photo) && f.raw.contains(fold_case(photo.stem().native()))) return {};
        return shared(photo);
    }
    // <name>.xmp beside `photo`, whoever's it is
    fs::path shared(const fs::path& photo) {
        const Folder& f = folder(photo.parent_path());
        const auto at = f.xmp.find(fold_case(photo.stem().native() + L".xmp"));
        return at == f.xmp.end() ? fs::path() : at->second;
    }
    // every XMP file in dir
    std::set<fs::path> all(const fs::path& dir) {
        std::set<fs::path> files;
        for (const auto& [name, file] : folder(dir).xmp) files.insert(file);
        return files;
    }

private:
    struct Folder {
        std::unordered_map<std::wstring, fs::path> xmp;   // folded file name -> path
        std::set<std::wstring> raw;                       // folded stems of the RAW files
    };
    static bool is_raw(const fs::path& p) {
        if (!app::is_photo_file(p)) return false;
        const std::wstring e = fold_case(p.extension().native());
        return e != L".jpg" && e != L".jpeg" && e != L".tif" && e != L".tiff" && e != L".png" && e != L".heic" && e != L".heif";
    }
    const Folder& folder(const fs::path& dir) {
        const auto [at, fresh] = folders_.try_emplace(dir.native());
        if (fresh)
            for (const QString& name : QDir(QString::fromStdWString(dir.wstring())).entryList(QDir::Files | QDir::Hidden | QDir::NoSymLinks)) {
                const fs::path p = dir / name.toStdWString();
                if (name.endsWith(QLatin1StringView(".xmp"), Qt::CaseInsensitive)) at->second.xmp.emplace(fold_case(name.toStdWString()), p);
                else if (is_raw(p)) at->second.raw.insert(fold_case(p.stem().native()));
            }
        return at->second;
    }
    std::unordered_map<std::wstring, Folder> folders_;
};

std::optional<XmpValues> read_file(const fs::path& p) {
    QFile f(QString::fromStdWString(p.wstring()));
    if (!f.open(QIODevice::ReadOnly) || f.size() > kMaxXmp) return std::nullopt;
    return read_xmp(f.read(kMaxXmp + 1));   // one grown since is over the limit
}

// The values as the stores hold them, for comparing
app::PhotoMetadata as_metadata(const XmpValues& v) {
    app::PhotoMetadata m;
    if (v.keywords) m.keywords = *v.keywords;
    if (v.title) m.fields[size_t(MetaField::Title)] = *v.title;
    if (v.caption) m.fields[size_t(MetaField::Caption)] = *v.caption;
    return app::normalize(std::move(m));
}

std::set<std::wstring> folded_set(const std::vector<std::wstring>& v) {
    std::set<std::wstring> s;
    for (const std::wstring& k : v) s.insert(fold_case(k));
    return s;
}

}  // namespace

std::optional<app::Label> label_of(const QString& text) {
    constexpr std::array kLabels{"Red", "Yellow", "Green", "Blue", "Purple"};   // app::Label's order, after None
    const QString s = text.trimmed();
    if (s.isEmpty()) return app::Label::None;
    for (size_t k = 0; k < kLabels.size(); ++k)
        if (s.compare(QLatin1StringView(kLabels[k]), Qt::CaseInsensitive) == 0) return app::Label(k + 1);
    return std::nullopt;
}

std::optional<XmpValues> read_xmp(const QByteArray& bytes) {
    if (bytes.size() > kMaxXmp) return std::nullopt;
    QXmlStreamReader x(bytes);   // loads nothing from outside: no resolver is set
    XmpValues out;
    Lists lists;
    bool rdf = false;
    while (!x.atEnd()) {
        const auto token = x.readNext();
        if (token == QXmlStreamReader::DTD) return std::nullopt;   // XMP has none, and no DTD means no entity to expand
        if (token != QXmlStreamReader::StartElement || x.namespaceUri() != kRdf || x.name() != u"RDF") continue;
        rdf = true;
        while (x.readNextStartElement()) {
            if (x.namespaceUri() != kRdf || x.name() != u"Description") {
                x.skipCurrentElement();
                continue;
            }
            for (const QXmlStreamAttribute& a : x.attributes()) take(out, lists, a.namespaceUri(), a.name(), {a.value().toString(), {}, {}});
            while (x.readNextStartElement()) {
                const QString ns = x.namespaceUri().toString(), name = x.name().toString();
                take(out, lists, ns, name, read_property(x));
            }
        }
    }
    if (x.hasError() || !rdf) return std::nullopt;
    keywords_of(out, lists);
    return out;
}

void apply_sidecars(SourceCatalog& source, const Resolved& resolved, Report& report, const std::atomic<bool>& stop, const Progress& progress) {
    Sidecars sidecars;
    const size_t n = source.photos.size();
    for (size_t i = 0; i < n; ++i) {
        step(progress, stop, Str::ConvertStageSidecars, i, n);
        const auto& ref = resolved.refs[i];
        if (!ref || ref->copy || (ref->size == 0 && ref->mtime_ms == 0)) continue;
        const fs::path file = sidecars.of(ref->path);
        if (file.empty()) continue;
        const std::optional<XmpValues> v = read_file(file);
        if (!v) {
            report.add(Loss::XmpUnreadable, file.wstring());
            continue;
        }
        // Q6: the catalog is used. A photo counts once as differing, once as having a value in its XMP only.
        const app::PhotoMeta& meta = source.photos[i].meta;
        const app::PhotoMetadata has = app::normalize(source.photos[i].metadata), says = as_metadata(*v);
        bool differs = false, only = false;
        const auto look = [&](bool said, bool same, bool catalog_has) {
            if (said && !same) (catalog_has ? differs : only) = true;
        };
        if (v->rating) {
            if (*v->rating < 0) look(true, meta.flag == app::Flag::Reject, meta.flag != app::Flag::None);
            else look(true, *v->rating == meta.rating, meta.rating != 0);
        }
        if (v->label) {
            const auto label = label_of(QString::fromStdWString(*v->label));
            look(true, label == meta.label, meta.label != app::Label::None);
        }
        for (const MetaField f : {MetaField::Title, MetaField::Caption})
            look(f == MetaField::Title ? v->title.has_value() : v->caption.has_value(), says.fields[size_t(f)] == has.fields[size_t(f)],
                 !has.fields[size_t(f)].empty());
        look(v->keywords.has_value(), folded_set(says.keywords) == folded_set(has.keywords), !has.keywords.empty());
        if (differs) report.add(Loss::XmpDiffers, ref->path.wstring());
        if (only) report.add(Loss::XmpOnly, ref->path.wstring());
    }
    step(progress, stop, Str::ConvertStageSidecars, n, n);
}

SourceCatalog read_xmp_folder(const fs::path& folder, bool subfolders, Report& report, const std::atomic<bool>& stop, const Progress& progress,
                              size_t max_entries) {
    step(progress, stop, Str::ConvertStageFind, 0, 0);
    fs::path root;
    std::vector<app::PhotoRef> found;
    bool capped = false;
    std::vector<fs::path> not_entered;
    try {
        root = app::normal_path(folder);
        if (!root.has_filename() && root.has_relative_path()) root = root.parent_path();   // a separator at the end
        found = app::scan_photos(root, subfolders, stop, max_entries, &capped, &not_entered);
    } catch (const std::runtime_error& e) {
        throw ConvertError(Str::ConvertFolderUnreadable, folder.wstring() + L"\n" + app::widen(e.what()));
    }
    if (capped) throw ConvertError(Str::ConvertTooMany, root.wstring());

    SourceCatalog out;
    out.source_folder = root;
    out.roots.push_back({(root / L"").wstring(), root});
    Report r = report;   // a read that fails or is cancelled adds nothing to the caller's
    for (const fs::path& p : not_entered) r.add(Loss::FolderNotEntered, p.wstring());
    Sidecars sidecars;
    std::set<std::wstring> used;
    std::map<std::wstring, size_t> labels, dropped;
    std::map<std::pair<std::wstring, std::wstring>, size_t> changed;
    size_t inside = 0;
    const size_t n = found.size();
    for (size_t i = 0; i < n; ++i) {
        step(progress, stop, Str::ConvertStageSidecars, i, n);
        const fs::path& path = found[i].path;
        out.photos.push_back({int64_t(i + 1), 0, 0, path.lexically_relative(root).wstring(), {}, {}});
        const fs::path file = sidecars.of(path);
        if (file.empty()) {
            const std::wstring e = fold_case(path.extension().native());
            inside += e == L".jpg" || e == L".jpeg" || e == L".tif" || e == L".tiff" || e == L".dng";
            continue;
        }
        used.insert(file.native());
        const std::optional<XmpValues> v = read_file(file);
        if (!v) {
            r.add(Loss::XmpUnreadable, file.wstring());
            continue;
        }
        SourcePhoto& p = out.photos.back();
        if (v->rating == -1) p.meta.flag = app::Flag::Reject;
        else if (v->rating) p.meta.rating = *v->rating;
        if (!v->odd_rating.empty()) r.add(Loss::OddValue, file.wstring(), L"xmp:Rating " + v->odd_rating);
        if (v->label) {
            if (const auto label = label_of(QString::fromStdWString(*v->label))) p.meta.label = *label;
            else ++labels[*v->label];
        }
        if (v->keywords) p.metadata.keywords = *v->keywords;
        if (v->title) p.metadata.fields[size_t(MetaField::Title)] = *v->title;
        if (v->caption) p.metadata.fields[size_t(MetaField::Caption)] = *v->caption;
        for (const auto& line : v->changed_keywords) ++changed[line];
        for (const std::wstring& k : v->left_keywords) ++dropped[k];
        for (const MetaField f : v->more_languages) r.add(Loss::FieldCut, file.wstring(), std::wstring(app::tr(Str(int(Str::MetaTitle) + int(f)))));
        if (!v->others.empty()) {
            std::wstring names;
            for (const std::wstring& s : v->others) names += (names.empty() ? L"" : L", ") + s;
            r.add(Loss::XmpOther, file.wstring(), names);
        }
    }
    // a <name>.xmp that no photo took, because each has one of its own
    std::set<std::wstring> left;
    for (const app::PhotoRef& ref : found)
        if (const fs::path file = sidecars.shared(ref.path); !file.empty() && !used.contains(file.native()) && left.insert(file.native()).second)
            r.add(Loss::XmpOther, file.wstring(), std::wstring(app::tr(Str::ConvertXmpNotUsed)));
    // and those with no photo at all, in every folder scan_photos went into (its walk again: it gives the photos only)
    std::vector<fs::path> folders{root};
    for (size_t i = 0; i < folders.size(); ++i) {
        if (stop) throw Cancelled{};
        const fs::path dir = folders[i];
        for (const fs::path& file : sidecars.all(dir))
            if (!used.contains(file.native()) && !left.contains(file.native()))
                r.add(Loss::XmpOther, file.wstring(), std::wstring(app::tr(Str::ConvertXmpNoPhoto)));
        if (subfolders)
            for (const QFileInfo& fi : QDir(QString::fromStdWString(dir.wstring())).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks))
                if (!fi.isJunction()) folders.push_back(dir / fi.fileName().toStdWString());
    }
    for (const auto& [name, count] : labels) r.add(Loss::LabelName, name, {}, count);
    for (const auto& [word, count] : dropped) r.add(Loss::XmpOther, word, L"dc:subject", count);
    for (const auto& [line, count] : changed) r.add(Loss::KeywordChanged, line.first, line.second, count);
    if (inside) r.add(Loss::XmpInside, {}, {}, inside);
    step(progress, stop, Str::ConvertStageSidecars, n, n);
    report = std::move(r);
    return out;
}

}  // namespace otaru::convert
