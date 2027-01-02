#include "mcp/tools.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <format>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <new>
#include <optional>
#include <string_view>
#include <system_error>
#include <utility>

#include <QDir>
#include <QTemporaryDir>

#include "app/app_config.hpp"     // app_config_path
#include "app/catalog.hpp"
#include "app/controls.hpp"
#include "app/edited_marks.hpp"   // is_edited, current_meta, current_film
#include "app/export_batch.hpp"
#include "app/film_key.hpp"       // current_settings
#include "app/info.hpp"           // camera_text
#include "app/save_file.hpp"      // read_file
#include "app/setting_changes.hpp"
#include "app/strings.hpp"
#include "engine/geometry.hpp"
#include "engine/paths.hpp"
#include "mcp/app_client.hpp"
#include "mcp/library_view.hpp"
#include "mcp/render.hpp"
#include "raw/raw_decode.hpp"

namespace otaru::mcp {

namespace fs = std::filesystem;
using Json = nlohmann::json;
using namespace app;

namespace {

constexpr const char* kFlagNames[] = {"none", "pick", "reject"};                               // Flag's order
constexpr const char* kLabelNames[] = {"none", "red", "yellow", "green", "blue", "purple"};   // Label's order

// ---- the sentences for what goes wrong (R6)

std::string catalog_sentence(CatalogFault f) {
    switch (f) {
        case CatalogFault::Missing: return "the catalog was not found; its drive may be disconnected, or it was moved";
        case CatalogFault::NotCatalog: return "the folder is not an OTARU catalog (<name>.otaru)";
        case CatalogFault::Newer: return "the catalog was made by a newer version of OTARU";
        case CatalogFault::Locked:   // never for a read-only open
        case CatalogFault::Unreadable: break;
    }
    return "the catalog could not be read; try again";
}

// ---- input checks

std::string wrong_value(const Json& v, const Json& schema) {   // empty: it fits
    const std::string type = schema.at("type");
    if (type == "string") {
        if (!v.is_string()) return "must be a text";
        if (const auto e = schema.find("enum"); e != schema.end() && std::ranges::find(*e, v) == e->end()) {
            std::string names;
            for (const Json& name : *e) names += (names.empty() ? "" : ", ") + name.get<std::string>();
            return "allowed " + names;
        }
        if (const auto max = schema.find("maxLength"); max != schema.end() && widen(v.get<std::string>()).size() > max->get<size_t>())
            return std::format("at most {} characters", max->get<size_t>());
    } else if (type == "integer") {   // each has both ends; 3.0 is 3 (JSON Schema)
        const double lo = schema.at("minimum"), hi = schema.at("maximum");
        if (!v.is_number() || v.get<double>() != std::floor(v.get<double>())) return "must be a whole number";
        if (!(v.get<double>() >= lo && v.get<double>() <= hi)) return std::format("allowed {:.0f} to {:.0f}", lo, hi);
        if (const auto e = schema.find("enum"); e != schema.end() && std::ranges::find(*e, v) == e->end()) {
            std::string numbers;
            for (const Json& n : *e) numbers += (numbers.empty() ? "" : ", ") + n.dump();
            return "allowed " + numbers;
        }
    } else if (type == "object") {
        if (!v.is_object()) return "must be an object";
    } else if (type == "boolean") {
        if (!v.is_boolean()) return "must be true or false";
    } else if (type == "array") {
        if (!v.is_array()) return "must be a list";
        if (v.size() < schema.value("minItems", size_t(0))) return "must not be empty";
        if (v.size() > schema.at("maxItems").get<size_t>()) return std::format("at most {} at a time", schema.at("maxItems").get<size_t>());
        for (const Json& item : v)
            if (const std::string why = wrong_value(item, schema.at("items")); !why.empty()) return why;
    }
    return {};
}

// ---- the tools

constexpr const char* kNoSuchPhoto = "no such photo; call find_photos again";

struct Known {        // a catalog the tools may read
    std::string id;   // of its path; empty: the one of --catalog, and photo ids stand alone
    fs::path dir;
    bool current = false;   // open in OTARU now, or when it was closed
};

AppConfig config_of(const Options& o) { return load_app_config(o.config.empty() ? app_config_path() : o.config); }

// Read again at every call: a change in Settings applies at once. Of --catalog's one, or of all opened on this PC, those the user lets AI programs see
// (Settings › Catalogs AI Can See, owner 2027-01-01).
std::vector<Known> known_catalogs(const Options& o) {
    const AppConfig c = config_of(o);
    const auto id = [](const fs::path& dir) { return photo_key({fold_case(normal_path(dir).wstring())}); };
    const std::string last = c.last_catalog.empty() || network_path(c.last_catalog) ? std::string() : id(c.last_catalog);
    std::vector<Known> out;
    if (!o.catalog.empty()) {
        if (ai_may_see(c, o.catalog)) out.push_back({{}, o.catalog, true});
        return out;
    }
    for (const fs::path& dir : opened_catalogs(c))
        if (ai_may_see(c, dir)) out.push_back({id(dir), dir, id(dir) == last});
    return out;
}

constexpr const char* kNotAllowed =
    "the user has let AI programs see no catalog here; ask the user to choose in OTARU: Settings > Catalogs AI Can See. The photos then go to the servers of the "
    "company that makes this AI program";

const char* why_none(const Options& o) {   // known_catalogs is empty
    return o.catalog.empty() && opened_catalogs(config_of(o)).empty() ? "OTARU has opened no catalog on this PC yet; ask the user to open one in OTARU" : kNotAllowed;
}

Json catalog_json(const Known& k) { return {{"id", k.id}, {"name", narrow(k.dir.stem().wstring())}}; }

struct PhotoId {
    std::string catalog, photo;   // catalog: Known::id
};

struct Library {   // what the tools share; made by the first call that needs it
    explicit Library(Options o) : options(std::move(o)) {}
    bool all() const { return options.catalog.empty(); }
    // Without an id: the one of --catalog, or the current one. `view` and `opened` are it from here on.
    LibraryView& open(const std::string& id = {}) {
        if (!options.problem.empty()) throw Refusal(options.problem);
        const std::vector<Known> known = known_catalogs(options);
        const auto k = std::ranges::find_if(known, [&](const Known& x) { return id.empty() ? x.current : x.id == id; });
        if (known.empty()) throw Refusal(why_none(options));
        if (k == known.end())
            throw Refusal(id.empty() ? "the current catalog is not one the user lets AI programs see; name one from list_catalogs" : "no such catalog; call list_catalogs");
        std::unique_ptr<LibraryView>& v = views[k->id];
        if (!v) v = std::make_unique<LibraryView>(k->dir);
        v->refresh();
        opened = *k;
        view = v.get();
        return *view;
    }
    // With every catalog open to the tools a photo's id is "<catalog>/<photo_key>": the same photo has other edits in another catalog.
    std::optional<PhotoId> split(const std::string& id) const {
        if (!all()) return PhotoId{{}, id};
        const size_t slash = id.find('/');
        if (slash == 0 || slash == id.npos) return std::nullopt;
        return PhotoId{id.substr(0, slash), id.substr(slash + 1)};
    }
    std::string id_of(const PhotoRef& p) const { return opened.id.empty() ? photo_key(p) : opened.id + "/" + photo_key(p); }
    const PhotoRef& photo(const std::string& id) {   // opens its catalog
        const std::optional<PhotoId> i = split(id);
        if (!i && options.problem.empty()) throw Refusal(kNoSuchPhoto);
        const PhotoRef* const p = open(i ? i->catalog : std::string()).find(i ? i->photo : id);
        if (!p) throw Refusal(kNoSuchPhoto);
        return *p;
    }
    const ProfileChoices& films_and_papers() {
        if (!profiles) profiles = read_profile_choices(list_all_profiles(data_dir()), data_dir());
        return *profiles;
    }
    const Options options;
    std::map<std::string, std::unique_ptr<LibraryView>> views;   // by Known::id
    LibraryView* view = nullptr;
    Known opened;
    std::optional<ProfileChoices> profiles;
    Renderer renderer;
    std::atomic<bool> told{false};   // the notice went out
};

template <class E, size_t N>
E named(const Json& name, const char* const (&names)[N]) {   // the schema's enum was checked
    return E(std::ranges::find_if(names, [&](const char* n) { return name == n; }) - names);
}

std::string film_name(const std::string& stock) { return stock.empty() ? "none" : stock; }

Json photo_json(std::string id, const PhotoRef& p, const PhotoState& s) {
    return {{"id", std::move(id)},
            {"name", narrow(p.path.filename().wstring())},
            {"copy", p.copy},
            {"taken", s.index && s.index->taken_ms() >= 0 ? Json(s.index->taken) : Json()},
            {"rating", s.meta.rating},
            {"flag", kFlagNames[size_t(s.meta.flag)]},
            {"label", kLabelNames[size_t(s.meta.label)]},
            {"edited", s.edited},
            {"film", film_name(s.film)}};
}

ToolResult list_catalogs(Library& library) {
    if (!library.options.problem.empty()) throw Refusal(library.options.problem);
    Json list = Json::array();
    for (const Known& k : known_catalogs(library.options)) {
        std::error_code ec;
        Json j = catalog_json(k);
        j["current"] = k.current;
        j["available"] = fs::is_regular_file(k.dir / L"catalog.json", ec);
        list.push_back(std::move(j));
    }
    return {{{"catalogs", std::move(list)}}, {}, false, {}};
}

ToolResult find_photos(Library& library, const Json& a, ToolContext& context) {
    PhotoFilter filter;
    filter.rating = a.value("rating_at_least", 0);
    if (a.contains("text")) filter.text = filter_text(widen(a["text"].get<std::string>()));
    for (const Json& k : a.value("keywords", Json::array())) {
        const std::wstring keyword = normalize_keyword(widen(k.get<std::string>()));
        if (keyword.empty()) throw Refusal("keywords: one of them is not a keyword OTARU can hold");
        filter.keywords = add_keywords(filter.keywords, {keyword});
    }
    for (const Json& f : a.value("flags", Json::array())) filter.flags.insert(named<Flag>(f, kFlagNames));
    for (const Json& l : a.value("labels", Json::array())) filter.labels.insert(named<Label>(l, kLabelNames));
    if (a.contains("edited")) filter.edited = a["edited"].get<bool>();

    SmartRules rules;
    if (a.contains("film")) {
        const std::string film = a["film"];
        rules.rules.push_back({RuleField::Film, RuleOp::Is, film == "none" ? L"" : widen(film)});
    }
    if (a.contains("camera")) rules.rules.push_back({RuleField::Camera, RuleOp::Contains, widen(a["camera"].get<std::string>())});
    if (a.contains("from") || a.contains("to")) {
        const std::optional<int32_t> from = parse_day(a.value("from", "0001-01-01")), to = parse_day(a.value("to", "9999-12-31"));
        if (!from) throw Refusal("from: a date is YYYY-MM-DD");
        if (!to) throw Refusal("to: a date is YYYY-MM-DD");
        if (*from > *to) throw Refusal("from: must not be after to");
        rules.rules.push_back({RuleField::CaptureDate, RuleOp::Between, {}, 0, *from, *to});
    }
    if (!std::ranges::all_of(rules.rules, rule_valid)) throw Refusal("camera: must not be empty");   // the only one that can be wrong here

    LibraryView& view = library.open(a.value("catalog", ""));
    // Only what the conditions ask about is read: a search by name alone reads no record.
    const bool records = !filter.flags.empty() || filter.rating_set() || !filter.labels.empty() || filter.edited || a.contains("film");
    const bool texts = !filter.text.empty() || !filter.keywords.empty();
    size_t read = 0, done = 0;
    if (records) read = view.read_records(context.cancelled, [&](size_t n, size_t todo) { context.progress(double(n), double(todo + view.photos().size())); });
    const FilterResult found = filter_indices(
        view.photos(), filter,
        [&](const PhotoRef& p) {
            if (context.cancelled) throw Refusal("cancelled");
            context.progress(double(read + ++done), double(read + view.photos().size()));
            return view.state(p, records, texts, rules.needs_index());
        },
        std::nullopt, rules.rules.empty() ? nullptr : &rules);

    Json photos = Json::array();
    const size_t offset = a.value("offset", size_t(0)), limit = a.value("limit", size_t(50));
    for (size_t i = offset; i < found.indices.size() && i - offset < limit; ++i) {
        const PhotoRef& p = view.photos()[found.indices[i]];
        photos.push_back(photo_json(library.id_of(p), p, view.state(p, true, false, true)));
    }
    Json out = {{"total", found.indices.size()}, {"photos", std::move(photos)}};
    if (library.all()) out["catalog"] = catalog_json(library.opened);
    return {std::move(out), {}, false, {}};
}

ToolResult get_photo(Library& library, const Json& a) {
    const PhotoRef* const p = &library.photo(a["id"]);
    LibraryView& view = *library.view;

    std::error_code ec;
    const bool available = !network_path(p->path) && fs::is_regular_file(p->path, ec);
    PhotoState s = view.state(*p, false, false, true);
    if (!s.index && available) {   // OTARU has not read this photo yet: read now, kept nowhere
        try {
            s.index = index_entry_of(*p, raw::read_header(p->path));
        } catch (const raw::RawError& e) {
            std::cerr << "otaru-mcp: " << e.what() << std::endl;
        }
    }
    std::optional<PhotoRecord> record;
    bool readable = true;
    try {
        record = view.record(*p);
    } catch (const RecordError& e) {
        std::cerr << "otaru-mcp: " << e.what() << std::endl;
        readable = false;
    }
    RenderSettings settings = app_default_settings();
    if (record) {
        s.meta = current_meta(*record);
        s.edited = is_edited(*record);
        s.film = current_film(*record);
        if (record->position <= record->steps.size()) settings = record->position == 0 ? record->start : record->steps[record->position - 1].settings;
    }

    Json j = photo_json(a["id"], *p, s);
    const IndexEntry e = s.index.value_or(IndexEntry{});
    const auto known = [](const auto& v) { return v == std::decay_t<decltype(v)>{} ? Json() : Json(v); };   // null: not in the file, or not read
    j["available"] = available;
    j["width"] = known(e.width);
    j["height"] = known(e.height);
    j["exposure_s"] = known(e.exposure_s);
    j["aperture"] = known(e.f_number);
    j["iso"] = known(e.iso);
    j["focal_length_mm"] = known(e.focal_mm);
    j["camera"] = known(narrow(camera_text(e)));
    j["lens"] = known(e.lens);
    const PhotoMetadata m = view.metadata(*p);   // R7: the title, the caption and the keywords only
    j["title"] = narrow(m.fields[size_t(MetaField::Title)]);
    j["caption"] = narrow(m.fields[size_t(MetaField::Caption)]);
    j["keywords"] = Json::array();
    for (const std::wstring& k : m.keywords) j["keywords"].push_back(narrow(k));
    j["settings"] = readable ? settings_json(settings, std::nullopt) : Json();
    j["rev"] = record ? record->rev : 0;
    if (!readable) j["problem"] = "this photo's edits could not be read; the rating, flag, label and settings are not known";
    return {std::move(j), {}, false, {}};
}

ToolResult list_settings(Library& library, const Json& a) {
    Json sections = setting_list_json(library.films_and_papers());
    if (a.contains("section")) {
        Json one = Json::array();
        for (Json& s : sections)
            if (s["section"] == a["section"]) one.push_back(std::move(s));
        sections = std::move(one);
    }
    return {{{"sections", std::move(sections)}}, {}, false, {}};
}

// ---- render_photo and export_photos

constexpr const char* kNoFile = "file not found; its drive may be disconnected";

// The app's Settings > Auto Exposure (app.json's "auto_exposure"; not there: off, as in the app). Nothing else of that file is used.
bool auto_exposure_on(const fs::path& config) {
    std::string why;
    const std::optional<std::string> text = read_file(config.empty() ? app_config_path() : config, why);
    if (!text && !why.empty()) {   // it is there: a guess would give another picture than the app's
        std::cerr << "otaru-mcp: app.json: " << why << std::endl;
        throw Refusal("OTARU's settings file could not be read; try again");
    }
    const Json j = Json::parse(text.value_or(""), nullptr, false);
    return j.is_object() && j.contains("auto_exposure") && j["auto_exposure"] == true;
}

// Why a photo of a run failed, for the answer (R6); the run's own text, which may hold a path, goes to stderr.
std::string failure_sentence(const PhotoRef& p, const std::wstring& why) {
    std::cerr << "otaru-mcp: " + narrow(p.path.filename().wstring()) + ": " + narrow(why) + "\n" << std::flush;
    std::error_code ec;
    if (!fs::exists(p.path, ec)) return kNoFile;   // looked at now: a drive may go in the middle of a run
    if (why == tr(Str::ExportFileChanged)) return "the photo file was changed since OTARU last saw it; open its folder in OTARU first";
    if (why.starts_with(tr(Str::ExportRecordUnreadable))) return "this photo's edits could not be read; try again";
    if (why == tr(Str::ErrorExportTooLarge)) return "the picture would be too large";
    if (why == tr(Str::ErrorGpuMemory)) return "not enough graphics memory; close other programs that use the graphics card and try again";
    return "OTARU could not do this";
}

// A name is free only when a killed server's half file does not block it: the writer never writes over one, so that name would fail for ever.
std::function<bool(const fs::path&)> never_write_at(std::shared_ptr<const OriginalPaths> originals) {
    return [originals = std::move(originals)](const fs::path& p) {
        std::error_code ec;
        return originals->contains(p) || fs::exists(fs::path(p) += ".otaru-tmp", ec) || fs::exists(fs::path(p) += ".otaru-tmp2", ec);
    };
}

ToolResult render_photo(Library& library, const Json& a, ToolContext& context) {
    const PhotoRef photo = library.photo(a["id"]);
    const LibraryView& view = *library.view;
    if (network_path(photo.path)) throw Refusal(kNoFile);
    const QTemporaryDir folder(QDir::tempPath() + QStringLiteral("/otaru-mcp-XXXXXX"));   // goes with this call, whatever happens
    if (!folder.isValid()) throw std::runtime_error("no temporary folder: " + folder.errorString().toStdString());
    ExportSettings es;
    es.default_path = false;
    es.folder = normal_path(folder.path().toStdWString());
    es.tmpl = L"render";
    es.include = MetaInclude::None;
    es.resize.mode = ResizeMode::LongEdge, es.resize.edge = a.value("long_edge", 1024), es.resize.no_enlarge = true;

    bool own_auto = true;   // the photo's own auto exposure: batch_settings puts the app's switch in its place
    BatchSources sources;
    sources.auto_exposure = auto_exposure_on(library.options.config);
    sources.record = [&](const PhotoRef& p) {
        const std::optional<PhotoRecord> r = library.view->record(p);
        if (r) own_auto = current_settings(*r).auto_exposure;
        return r;
    };
    std::vector<BatchItem> items = prepare_batch({{photo, std::nullopt, {}}}, es, sources, context.cancelled, {});
    if (items.empty()) throw Refusal("cancelled");
    BatchItem& item = items[0];
    if (!item.failed.empty()) throw Refusal(failure_sentence(photo, item.failed));

    const std::vector<SettingChange> changes = setting_changes(a.value("settings", Json::object()));
    const auto changed = [&](Vec2 as_shot) {
        ChangedSettings c = change_settings(item.settings, changes, as_shot, library.films_and_papers());
        if (c.problems.empty()) return c;
        std::string all;
        for (const std::string& p : c.problems) all += (all.empty() ? "" : "\n") + p;
        throw Refusal(all);
    };
    changed({0.3457, 0.3585});   // before any waiting or decoding: which changes are refused does not depend on the light, D50 here

    const Turn turn(context.cancelled);
    const raw::ComApartment com;
    auto loaded = std::make_shared<LoadedPhoto>();
    loaded->path = photo.path;
    try {
        loaded->image = raw::decode_as_shot(photo.path);
    } catch (const raw::RawError& e) {
        throw Refusal(failure_sentence(photo, widen(e.what())));
    }
    if (context.cancelled) throw Refusal("cancelled");
    const raw::LinearImage& img = loaded->image;
    if (!changes.empty()) {   // else exactly what an export gives
        const ChangedSettings c = changed(img.as_shot_xy);
        const RenderSettings before = std::exchange(item.settings, c.settings);
        RenderSettings& s = item.settings;
        if (c.exposure) own_auto = false;   // s.auto_exposure stays the app's switch, as in the window and in an export: the paper's mid-grey follows it
        // as the panel after a change (MainWindow): set by hand or no film: no metered value; another film or camera filter: metered through it again
        if (!own_auto || !s.has_film()) s.ae_ev = 0, item.meter = false;
        else if (s.film != before.film || s.camera_filter != before.camera_filter) s.ae_ev = 0, item.meter = sources.auto_exposure;
    }
    const PxSize full = geometry_size(img.width, img.height, item.settings.geometry);
    const auto [w, h] = framed_export_size(full.w, full.h, es.resize, item.settings.marks.border, item.settings.film).file;
    raw::RawInfo info;
    info.width = img.width, info.height = img.height;
    BatchHooks hooks;
    hooks.decode = [photo = std::shared_ptr<const LoadedPhoto>(loaded)](const PhotoRef&) { return photo; };
    hooks.info = [info](const PhotoRef&) { return info; };
    RenderSettings rendered;   // with the metered exposure
    const Vec2 as_shot = img.as_shot_xy;
    loaded.reset();
    const BatchResult r = library.renderer.run(std::move(items), es, view.catalog().output_gamut(), {}, std::move(hooks),
                                               [&rendered](const Job& j) { rendered = j.settings; }, context);
    if (!r.failed.empty()) throw Refusal(failure_sentence(photo, r.failed[0].why));
    if (r.files.empty() || r.files[0].empty()) throw std::runtime_error("the render stopped without a picture");
    std::ifstream in(r.files[0], std::ios::binary);
    ToolResult out;
    out.jpeg.assign(std::istreambuf_iterator<char>(in), {});
    if (out.jpeg.empty()) throw std::runtime_error("the rendered file could not be read");
    out.structured = {{"id", a["id"]}, {"width", w}, {"height", h}, {"settings", settings_json(rendered, as_shot)}};
    return out;
}

constexpr const char* kFormatNames[] = {"jpeg", "tiff", "png"};                 // ImageFormat's order
constexpr const char* kSpaceNames[] = {"srgb", "display_p3", "adobe_rgb"};     // ExportSpace's order

ToolResult export_photos(Library& library, const Json& a, ToolContext& context) {
    const fs::path& dir = library.options.export_dir;
    if (!library.options.problem.empty()) throw Refusal(library.options.problem);
    if (dir.empty()) throw Refusal("export is off; register otaru-mcp with --export-dir");
    ExportSettings es;   // the names are new ones, GPS and serial numbers stay out: its first values
    es.format = named<ImageFormat>(a.value("format", "jpeg"), kFormatNames);
    es.quality = int(a.value("quality", 95.0));
    es.bits = int(a.value("bits", 8.0));
    es.space = named<ExportSpace>(a.value("color_space", "srgb"), kSpaceNames);
    if (es.format == ImageFormat::Jpeg && es.bits == 16) throw Refusal("bits: a JPEG has 8; choose tiff or png for 16");
    if (a.contains("long_edge")) es.resize.mode = ResizeMode::LongEdge, es.resize.edge = a["long_edge"], es.resize.no_enlarge = true;
    es.default_path = false;
    es.folder = normal_path(dir);
    es.tmpl = L"{name}";

    const Turn turn(context.cancelled);
    std::string of;   // the catalog of the first id that names one
    for (const Json& j : a["ids"])
        if (const auto i = library.split(j); i && of.empty()) of = i->catalog;
    if (library.all() && of.empty()) throw Refusal(kNoSuchPhoto);
    for (const fs::path& other : opened_catalogs(config_of(library.options))) {   // no other catalog's originals either, also of those an AI program may not see
        try {
            if (const auto why = export_dir_problem(dir, *Catalog::open_read_only(other))) throw Refusal(*why);
        } catch (const CatalogError& e) {   // not there now, or not readable: the photos' own one is refused below
            std::cerr << std::string("otaru-mcp: ") + e.what() + "\n" << std::flush;
        }
    }
    const LibraryView& view = library.open(of);   // after the wait: the catalog as it is now
    if (const auto why = export_dir_problem(dir, view.catalog())) throw Refusal(*why);

    struct Asked {
        std::string id, name, why;   // why: failed before the run
        size_t item = 0;
    };
    std::vector<Asked> asked;
    std::vector<BatchPhoto> photos;
    for (const Json& j : a["ids"]) {
        Asked one{j, {}, {}, photos.size()};
        if (std::ranges::find(asked, one.id, &Asked::id) != asked.end()) continue;   // twice in the list: one file
        const std::optional<PhotoId> i = library.split(one.id);
        const bool other = i && i->catalog != of;
        const PhotoRef* const p = i && !other ? view.find(i->photo) : nullptr;
        if (p) one.name = narrow(p->path.filename().wstring());
        if (other) one.why = "a photo of another catalog; export it in a call of its own";
        else if (!p) one.why = kNoSuchPhoto;
        else if (network_path(p->path)) one.why = kNoFile;
        else photos.push_back({*p, std::nullopt, view.file_metadata(*p)});
        asked.push_back(std::move(one));
    }
    BatchSources sources;
    sources.auto_exposure = auto_exposure_on(library.options.config);
    sources.record = [&](const PhotoRef& p) { return library.view->record(p); };
    std::vector<BatchItem> items = prepare_batch(photos, es, sources, context.cancelled, {});
    if (context.cancelled) throw Refusal("cancelled");

    BatchResult r;
    std::vector<std::wstring> whys;   // by item
    for (const BatchItem& i : items) whys.push_back(i.failed);
    if (std::ranges::any_of(whys, &std::wstring::empty)) {
        auto originals = std::make_shared<OriginalPaths>();
        std::vector<fs::path> paths;
        for (const PhotoRef& p : view.photos()) paths.push_back(p.path);
        originals->set(paths);
        r = library.renderer.run(std::move(items), es, view.catalog().output_gamut(), never_write_at(std::move(originals)), {}, {}, context);
        for (const BatchFailure& f : r.failed)
            for (size_t i = 0; i < photos.size(); ++i)
                if (photos[i].photo.path == f.photo.path && photos[i].photo.copy == f.photo.copy) whys[i] = f.why;
    }
    Json written = Json::array(), failed = Json::array();
    for (const Asked& one : asked) {
        if (!one.why.empty()) {
            failed.push_back({{"id", one.id}, {"name", one.name.empty() ? Json() : Json(one.name)}, {"why", one.why}});
        } else if (one.item < r.files.size() && !r.files[one.item].empty()) {
            written.push_back({{"id", one.id}, {"name", narrow(r.files[one.item].filename().wstring())}});
        } else if (!whys[one.item].empty()) {
            failed.push_back({{"id", one.id}, {"name", one.name}, {"why", failure_sentence(photos[one.item].photo, whys[one.item])}});
        }
    }
    Json out = {{"where", "in the registered export folder"}, {"written", std::move(written)}, {"failed", std::move(failed)}};
    if (r.not_done)
        out["stopped"] = std::format("{}; {} of the photos were not exported", r.stop == BatchStop::DiskFull ? "the export folder's drive is full" : "the graphics card stopped working",
                                     r.not_done);
    return {std::move(out), {}, false, {}};
}

// ---- the open photo of the running OTARU (R14..R17): OTARU itself checks and does everything

ToolResult ask_current(Library& library, Json request, ToolContext& context) {
    if (!library.options.problem.empty()) throw Refusal(library.options.problem);
    const std::vector<Known> known = known_catalogs(library.options);
    if (known.empty()) throw Refusal(why_none(library.options));
    const Known* of = library.all() ? nullptr : &known[0];
    if (library.all() && request.contains("photo_id")) {
        const std::optional<PhotoId> i = library.split(request["photo_id"]);
        const auto k = std::ranges::find(known, i ? i->catalog : std::string(), &Known::id);
        if (k == known.end()) throw Refusal("photo_id: not an id from get_current_photo");
        request["photo_id"] = i->photo;
        of = &*k;
    }
    if (of) {
        const std::wstring catalog = real_folder(of->dir);
        if (catalog.empty()) throw CatalogError(CatalogFault::Missing, "the catalog's folder cannot be opened");
        request["catalog"] = narrow(catalog);   // R15: only between two programs of this PC
    }
    AppAnswer a = ask_app(request, context.cancelled);
    const std::string open = a.result.value("catalog", "");   // a path of this PC: never sent on
    a.result.erase("catalog");
    if (!of) {
        const auto k = std::ranges::find_if(known, [&](const Known& x) { return !open.empty() && narrow(real_folder(x.dir)) == open; });
        if (k == known.end()) throw Refusal("the catalog open in OTARU is not one the user lets AI programs see (Settings > Catalogs AI Can See)");
        a.result["id"] = k->id + "/" + a.result.at("id").get<std::string>();
        a.result["catalog"] = catalog_json(*k);
    }
    return {std::move(a.result), std::vector<uint8_t>(a.picture.begin(), a.picture.end()), false, {}};
}

// Owner 2026-12-31: using this is the user's choice, and the user is to know what the choice means.
constexpr const char* kNotice =
    "Tell the user once, in the user's language: what OTARU gives here (small pictures, file names, titles, captions, keywords, ratings, capture data and "
    "edit settings) is sent to the servers of the company that makes this AI program; for Claude that is Anthropic. ";
constexpr const char* kNoticeAll = "It can be asked of the catalogs the user allowed in OTARU: Settings > Catalogs AI Can See.";
constexpr const char* kNoticeOne = "It can be asked of the one catalog this server was registered with.";

Json text_schema(const char* what, size_t max = 256) { return {{"type", "string"}, {"maxLength", max}, {"description", what}}; }
template <size_t N>
Json names_schema(const char* const (&names)[N], const char* what) {
    Json list = Json::array();
    for (const char* n : names) list.push_back(n);
    return {{"type", "array"}, {"maxItems", N}, {"items", {{"type", "string"}, {"enum", std::move(list)}}}, {"description", what}};
}
Json whole_schema(int lo, int hi, const char* what) { return {{"type", "integer"}, {"minimum", lo}, {"maximum", hi}, {"description", what}}; }
Json input(Json properties, Json required = Json::array()) {
    return {{"type", "object"}, {"properties", std::move(properties)}, {"required", std::move(required)}, {"additionalProperties", false}};
}
Json hints(const char* title, bool reads, bool again_is_the_same) {   // nothing here deletes or overwrites, or leaves this PC
    return {{"title", title}, {"readOnlyHint", reads}, {"destructiveHint", false}, {"idempotentHint", again_is_the_same}, {"openWorldHint", false}};
}

}  // namespace

std::vector<std::string> argument_problems(const Json& args, const Json& schema) {
    std::vector<std::string> out;
    const Json properties = schema.value("properties", Json::object());
    for (const auto& [name, value] : args.items()) {
        const auto p = properties.find(name);
        if (p == properties.end()) {
            if (!schema.value("additionalProperties", true)) out.push_back(name.substr(0, 60) + ": no such argument");
        } else if (const std::string why = wrong_value(value, *p); !why.empty()) {
            out.push_back(name + ": " + why);
        }
    }
    for (const Json& name : schema.value("required", Json::array()))
        if (!args.contains(name.get<std::string>())) out.push_back(name.get<std::string>() + ": is needed");
    return out;
}

Options read_options(const std::vector<std::wstring>& args) {
    Options o;
    for (size_t i = 0; i < args.size(); i += 2) {
        fs::path* const path = args[i] == L"--catalog" ? &o.catalog : args[i] == L"--export-dir" ? &o.export_dir : args[i] == L"--config" ? &o.config : nullptr;
        if (!path || i + 1 == args.size() || args[i + 1].empty()) {
            o.problem = "otaru-mcp was started with wrong arguments; use [--catalog <folder.otaru>] [--export-dir <folder>] [--config <app.json>]";
            return o;
        }
        *path = args[i + 1];
        if (network_path(*path)) {   // before any look at it
            o.problem = narrow(args[i]) + " names a network folder, which OTARU cannot use; give a folder on this PC";
            return o;
        }
        if (!path->has_filename()) *path = path->parent_path();   // "X.otaru\"
    }
    return o;
}

void check_export_dir(const Options& options) {
    if (!options.problem.empty() || options.export_dir.empty()) return;
    for (const fs::path& dir : options.catalog.empty() ? opened_catalogs(config_of(options)) : std::vector<fs::path>{options.catalog}) {
        try {
            if (const auto why = export_dir_problem(options.export_dir, *Catalog::open_read_only(dir))) {
                std::cerr << "otaru-mcp: --export-dir: " + *why + "; export_photos will refuse\n" << std::flush;
                return;
            }
        } catch (const std::exception& e) {
            std::cerr << std::string("otaru-mcp: ") + e.what() + "\n" << std::flush;
        }
    }
}

std::vector<Tool> make_tools(const Options& options) {
    const auto library = std::make_shared<Library>(options);
    Json sections = Json::array();
    for (const Section& s : panel_sections())
        if (std::ranges::any_of(s.controls, may_change)) sections.push_back(narrow(tr(s.title, Lang::En)));

    std::vector<Tool> tools;
    if (library->all())
        tools.push_back({"list_catalogs",
                         "The OTARU catalogs of this PC that find_photos can search: id, name, whether it is the current one (open in OTARU, or the last that was), "
                         "and whether it can be reached now. Only those the user lets AI programs see (Settings > Catalogs AI Can See).",
                         input(Json::object()),
                         hints("List catalogs", true, true),
                         [library](const Json&, ToolContext&) { return list_catalogs(*library); }});
    tools.push_back({"find_photos",
                     "Searches the photos of one OTARU catalog of the user. All conditions must hold; inside a list one match is enough. Without conditions it "
                     "lists every photo. Returns the total and one page of photos with their ids. The date and the camera are known only for photos whose "
                     "folder was opened in OTARU: the others are never found by from, to or camera, and their taken is null.",
                     input({{"text", text_schema("Words that must all be in the file name, title, caption or keywords")},
                            {"keywords", {{"type", "array"}, {"maxItems", 50}, {"items", {{"type", "string"}, {"maxLength", 100}}}, {"description", "Whole keywords; one of them is enough"}}},
                            {"rating_at_least", whole_schema(0, 5, "Stars")},
                            {"flags", names_schema(kFlagNames, "The photo's flag")},
                            {"labels", names_schema(kLabelNames, "The photo's color label")},
                            {"edited", {{"type", "boolean"}, {"description", "true: only edited photos; false: only unedited ones"}}},
                            {"film", text_schema("A film id from list_settings, or none", 100)},
                            {"from", text_schema("First day taken, YYYY-MM-DD", 10)},
                            {"to", text_schema("Last day taken, YYYY-MM-DD", 10)},
                            {"camera", text_schema("A part of the camera's name")},
                            {"limit", whole_schema(1, 200, "Photos in one answer; 50 if not given")},
                            {"offset", whole_schema(0, 100'000'000, "How many matching photos to leave out first")}}),
                     hints("Find photos", true, true),
                     [library](const Json& a, ToolContext& c) { return find_photos(*library, a, c); }});
    tools.push_back({"get_photo",
                     "Everything OTARU can tell about one photo: size, exposure, camera, title, caption, keywords, rating, and its edit settings by the ids "
                     "of list_settings. available is false while the photo file cannot be reached; the rest is answered all the same.",
                     input({{"id", text_schema("A photo id from find_photos", 40)}}, {"id"}),
                     hints("Get a photo", true, true),
                     [library](const Json& a, ToolContext&) { return get_photo(*library, a); }});
    tools.push_back({"list_settings",
                     "The edit settings that exist, by section: id, name, type, range or choices, and default. The list of films and papers is long: name a "
                     "section when only one is needed.",
                     input({{"section", {{"type", "string"}, {"enum", std::move(sections)}, {"description", "Only this section"}}}}),
                     hints("List settings", true, true),
                     [library](const Json& a, ToolContext&) { return list_settings(*library, a); }});
    tools.push_back({"render_photo",
                     "Renders a photo as OTARU does and returns it as a small JPEG, with the settings it was made with. settings are changes on top of the "
                     "photo's own edits, by the ids of list_settings; they are tried here only, nothing is saved. Setting the exposure turns the photo's "
                     "auto exposure off for this picture. Takes a few seconds; one picture is made at a time.",
                     input({{"id", text_schema("A photo id from find_photos", 40)},
                            {"settings", {{"type", "object"}, {"description", "Changes, such as {\"film\": \"kodak_portra_400\", \"exposure_ev\": 0.5}; at most 64"}}},
                            {"long_edge", whole_schema(256, 1568, "The picture's long side in pixels, never more than the photo has; 1024 if not given")}},
                           {"id"}),
                     hints("Render a photo", true, true),
                     [library](const Json& a, ToolContext& c) { return render_photo(*library, a, c); }});
    const auto one_of = [](const auto& names, const char* what) {
        Json list = Json::array();
        for (const auto& n : names) list.push_back(n);
        return Json{{"type", "string"}, {"enum", std::move(list)}, {"description", what}};
    };
    const auto number_of = [](const auto& numbers, const char* what) {
        Json s = whole_schema(*std::ranges::min_element(numbers), *std::ranges::max_element(numbers), what);
        for (const int n : numbers) s["enum"].push_back(n);
        return s;
    };
    tools.push_back({"export_photos",
                     "Exports photos with their saved edits as new files in the one folder the user registered for it. A name that is taken gets -2, -3: no file is "
                     "ever overwritten. GPS positions and serial numbers are left out of the files. One photo's failure does not stop the others. Takes a few "
                     "seconds for each photo. Off unless the user registered otaru-mcp with --export-dir.",
                     input({{"ids", {{"type", "array"}, {"minItems", 1}, {"maxItems", 200}, {"items", text_schema("A photo id from find_photos", 40)}, {"description", "The photos"}}},
                            {"format", one_of(kFormatNames, "jpeg if not given")},
                            {"quality", number_of(kJpegQualities, "For jpeg; 95 if not given")},
                            {"bits", number_of(std::initializer_list<int>{8, 16}, "For each channel; 16 only for tiff and png; 8 if not given")},
                            {"color_space", one_of(kSpaceNames, "srgb if not given")},
                            {"long_edge", whole_schema(64, kExportMaxSide, "The long side in pixels, never more than the photo has; the full size if not given")}},
                           {"ids"}),
                     hints("Export photos", false, false),
                     [library](const Json& a, ToolContext& c) { return export_photos(*library, a, c); }});
    tools.push_back({"get_current_photo",
                     "The photo open in the running OTARU window: its id, file name and settings as they are now, by the ids of list_settings, and the picture the "
                     "user sees (a JPEG, long side at most 1568). When there is no picture, no_picture says why; the rest is answered all the same. Works only "
                     "while OTARU runs with a catalog this server may read and Settings > Allow AI Control is on.",
                     input({{"picture", {{"type", "boolean"}, {"description", "false: without the picture; true if not given"}}}}),
                     hints("Get the open photo", true, true),
                     [library](const Json& a, ToolContext& c) { return ask_current(*library, {{"op", "current"}, {"picture", a.value("picture", true)}}, c); }});
    tools.push_back({"change_settings",
                     "Changes edit settings of the photo open in the running OTARU window, all of them or none, as one step that the user sees and can undo. "
                     "Returns the settings after it; changed is false when the photo already had these values. Setting the exposure turns the photo's auto "
                     "exposure off. Refused, with the reason, while the user is in the middle of something. Works only while OTARU runs with the photo's catalog and "
                     "Settings > Allow AI Control is on.",
                     input({{"photo_id", text_schema("The open photo's id from get_current_photo; refused when another photo is open by now", 40)},
                            {"changes", {{"type", "object"}, {"description", "Such as {\"film\": \"kodak_portra_400\", \"exposure_ev\": 0.5}, by the ids of list_settings; at most 64"}}}},
                           {"photo_id", "changes"}),
                     hints("Change settings", false, true),
                     [library](const Json& a, ToolContext& c) {
                         return ask_current(*library, {{"op", "change"}, {"photo_id", a["photo_id"]}, {"changes", a["changes"]}}, c);
                     }});
    if (library->all())
        std::ranges::find(tools, "find_photos", &Tool::name)->input_schema["properties"]["catalog"] =
            text_schema("A catalog id from list_catalogs; the current catalog if not given", 40);
    for (Tool& t : tools)
        if (t.name != "list_settings")   // it tells nothing of the user's
            t.run = [library, run = std::move(t.run)](const Json& a, ToolContext& c) {
                ToolResult r = run(a, c);
                if (!r.error && !library->told.exchange(true)) r.structured["notice"] = std::string(kNotice) + (library->all() ? kNoticeAll : kNoticeOne);
                return r;
            };
    return tools;
}

ToolResult call(const Tool& tool, const Json& args, ToolContext& context) {
    const auto failed = [](std::string why) { return ToolResult{nullptr, {}, true, std::move(why)}; };
    try {
        if (const std::vector<std::string> problems = argument_problems(args, tool.input_schema); !problems.empty()) {
            std::string all;
            for (const std::string& p : problems) {
                if (all.size() > 4000) break;   // a call may name thousands of arguments
                all += (all.empty() ? "" : "\n") + p;
            }
            return failed(std::move(all));
        }
        return tool.run(args, context);
    } catch (const Refusal& e) {
        return failed(e.what());
    } catch (const CatalogError& e) {
        std::cerr << "otaru-mcp: " << tool.name << ": " << e.what() << std::endl;
        return failed(catalog_sentence(e.fault));
    } catch (const std::exception& e) {
        std::cerr << "otaru-mcp: " << tool.name << ": " << e.what() << std::endl;
    } catch (...) {
        std::cerr << "otaru-mcp: " << tool.name << ": an unknown exception" << std::endl;
    }
    return failed("OTARU could not do this");
}

}  // namespace otaru::mcp
