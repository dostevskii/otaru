#include "app/export_presets.hpp"

#include <algorithm>
#include <cwctype>
#include <iterator>
#include <stdexcept>

#include <QByteArray>
#include <QFile>
#include <QRandomGenerator>
#include <QString>

#include <nlohmann/json.hpp>

#include "app/save_file.hpp"
#include "app/strings.hpp"

namespace otaru::app {

namespace fs = std::filesystem;
using Json = nlohmann::json;

namespace {

constexpr int kVersion = 1;
constexpr const char* kCollisions[] = {"ask", "new_name", "overwrite", "skip"};   // in Collision order
constexpr const char* kFormats[] = {"jpeg", "tiff", "png"};                       // in ImageFormat order
constexpr const char* kIncludes[] = {"all", "copyright", "none"};                 // in MetaInclude order
constexpr const char* kResizeModes[] = {"original", "width_height", "long_edge", "short_edge", "dimensions", "megapixels", "percent", "canvas"};   // in ResizeMode order
constexpr const char* kSizeUnits[] = {"px", "in", "cm", "mm"};                    // in SizeUnit order
constexpr double kMegapixelsMin = 0.01, kMegapixelsMax = 250, kPercentMin = 1, kPercentMax = 1000;

// The index of the string value of j's `key` in names; -1 when missing, not a string or unknown.
template <size_t N>
int choice(const Json& j, const char* key, const char* const (&names)[N]) {
    const auto it = j.find(key);
    if (it == j.end() || !it->is_string()) return -1;
    for (size_t i = 0; i < N; ++i)
        if (*it == names[i]) return int(i);
    return -1;
}
// j[key] as a boolean into `into`; anything else leaves it.
void flag(const Json& j, const char* key, bool& into) {
    if (const auto it = j.find(key); it != j.end() && it->is_boolean()) into = it->get<bool>();
}
// j[key] as a number lo..hi (a whole number when `whole`) into `into`; anything else leaves it.
template <class T>
void ranged(const Json& j, const char* key, double lo, double hi, bool whole, T& into) {
    const auto it = j.find(key);
    if (it == j.end() || !(whole ? it->is_number_integer() : it->is_number())) return;
    const double v = it->get<double>();
    if (v >= lo && v <= hi) into = T(v);
}

QString qpath(const fs::path& p) { return QString::fromStdWString(p.wstring()); }
std::wstring trimmed(const std::wstring& s) {
    size_t a = 0, b = s.size();
    while (a < b && std::iswspace(wint_t(s[a]))) ++a;
    while (b > a && std::iswspace(wint_t(s[b - 1]))) --b;
    return s.substr(a, b - a);
}
QString folded(const std::wstring& s) { return QString::fromStdWString(s).toCaseFolded(); }
bool name_ok(const std::wstring& n) { return !n.empty() && n.size() <= ExportPresetStore::kMaxName; }

bool builtin_id(const std::string& id) { return id.starts_with("builtin-"); }

// One entry of the file; false when it is unusable (the others are still read).
bool entry_from(const Json& e, ExportPreset& out) {
    if (!e.is_object()) return false;
    const auto id = e.find("id"), name = e.find("name"), settings = e.find("settings");
    if (id == e.end() || !id->is_string() || id->get<std::string>().empty() || builtin_id(id->get<std::string>())) return false;
    if (name == e.end() || !name->is_string() || settings == e.end() || !settings->is_object()) return false;
    ExportPreset p;
    p.id = id->get<std::string>();
    p.name = trimmed(widen(name->get<std::string>()));
    if (!name_ok(p.name)) return false;
    p.settings = export_settings_from_json(settings->dump());
    out = std::move(p);
    return true;
}

}  // namespace

std::string export_settings_json(const ExportSettings& s) {
    const ExportResize& r = s.resize;
    const Json j = {{"default_path", s.default_path},
                    {"folder", narrow(s.folder.wstring())},
                    {"subfolder_on", s.subfolder_on},
                    {"subfolder", narrow(s.subfolder)},
                    {"collision", kCollisions[size_t(s.collision)]},
                    {"template", narrow(s.tmpl)},
                    {"seq_start", s.seq_start},
                    {"seq_digits", s.seq_digits},
                    {"ext_upper", s.ext_upper},
                    {"format", kFormats[size_t(s.format)]},
                    {"bits", s.bits},
                    {"quality", s.quality},
                    {"color_space", std::string(colour_name(s.space))},
                    {"resize", {{"mode", kResizeModes[size_t(r.mode)]},
                                {"unit", kSizeUnits[size_t(r.unit)]},
                                {"width", r.width},
                                {"height", r.height},
                                {"edge", r.edge},
                                {"ppi", r.ppi},
                                {"megapixels", r.megapixels},
                                {"percent", r.percent},
                                {"canvas_w", r.canvas_w},
                                {"canvas_h", r.canvas_h},
                                {"canvas_margin", r.canvas_margin},
                                {"canvas_black", r.canvas_black}}},
                    {"keep_grain", s.keep_grain},
                    {"metadata", kIncludes[size_t(s.include)]},
                    {"leave_gps", s.leave_gps},
                    {"leave_serials", s.leave_serials},
                    {"open_after", s.open_after},
                    {"choose_later", s.choose_later}};
    return j.dump();
}

ExportSettings export_settings_from_json(std::string_view object) {
    ExportSettings s;
    const Json j = Json::parse(object.begin(), object.end(), nullptr, false);   // no exception: invalid -> discarded
    if (!j.is_object()) return s;
    flag(j, "default_path", s.default_path);
    if (const auto it = j.find("folder"); it != j.end() && it->is_string()) s.folder = widen(it->get<std::string>());
    flag(j, "subfolder_on", s.subfolder_on);
    if (const auto it = j.find("subfolder"); it != j.end() && it->is_string()) s.subfolder = widen(it->get<std::string>());
    if (const int i = choice(j, "collision", kCollisions); i >= 0) s.collision = Collision(i);
    if (const auto it = j.find("template"); it != j.end() && it->is_string() && *it != "") s.tmpl = widen(it->get<std::string>());
    ranged(j, "seq_start", 0, kSeqStartMax, true, s.seq_start);
    ranged(j, "seq_digits", 1, kSeqDigitsMax, true, s.seq_digits);
    flag(j, "ext_upper", s.ext_upper);
    if (const int i = choice(j, "format", kFormats); i >= 0) s.format = ImageFormat(i);
    if (const auto it = j.find("bits"); it != j.end() && it->is_number_integer() && (*it == 8 || *it == 16)) s.bits = it->get<int>();
    if (const auto it = j.find("quality"); it != j.end() && it->is_number_integer())
        for (const int q : kJpegQualities)
            if (*it == q) s.quality = q;
    if (const auto it = j.find("color_space"); it != j.end() && it->is_string())
        if (const auto sp = export_space_from(it->get<std::string>())) s.space = *sp;
    if (const auto it = j.find("resize"); it != j.end() && it->is_object()) {   // each key on its own
        ExportResize& r = s.resize;
        if (const int i = choice(*it, "mode", kResizeModes); i >= 0) r.mode = ResizeMode(i);
        if (const int i = choice(*it, "unit", kSizeUnits); i >= 0) r.unit = SizeUnit(i);
        ranged(*it, "width", 0, kSizeMax, false, r.width);
        ranged(*it, "height", 0, kSizeMax, false, r.height);
        ranged(*it, "edge", 0, kSizeMax, false, r.edge);
        ranged(*it, "ppi", kPpiMin, kPpiMax, true, r.ppi);
        ranged(*it, "megapixels", kMegapixelsMin, kMegapixelsMax, false, r.megapixels);
        ranged(*it, "percent", kPercentMin, kPercentMax, false, r.percent);
        ranged(*it, "canvas_w", kCanvasMin, kCanvasMax, true, r.canvas_w);
        ranged(*it, "canvas_h", kCanvasMin, kCanvasMax, true, r.canvas_h);
        ranged(*it, "canvas_margin", 0, kCanvasMarginMax, false, r.canvas_margin);
        flag(*it, "canvas_black", r.canvas_black);
    }
    flag(j, "keep_grain", s.keep_grain);
    if (const int i = choice(j, "metadata", kIncludes); i >= 0) s.include = MetaInclude(i);
    flag(j, "leave_gps", s.leave_gps);
    flag(j, "leave_serials", s.leave_serials);
    flag(j, "open_after", s.open_after);
    flag(j, "choose_later", s.choose_later);
    return s;
}

std::vector<ExportPreset> builtin_export_presets() {
    ExportSettings jpeg_2048;
    jpeg_2048.quality = 80;
    jpeg_2048.resize.mode = ResizeMode::LongEdge;
    jpeg_2048.resize.edge = 2048;
    ExportSettings instagram;
    instagram.resize.mode = ResizeMode::Canvas;
    ExportSettings tiff_adobe;
    tiff_adobe.format = ImageFormat::Tiff;
    tiff_adobe.bits = 16;
    tiff_adobe.space = ExportSpace::AdobeRGB;
    tiff_adobe.resize.ppi = 300;
    return {{"builtin-jpeg-original", std::wstring(tr(Str::ExportPresetJpegOriginal)), ExportSettings{}, true},
            {"builtin-jpeg-2048", std::wstring(tr(Str::ExportPresetJpeg2048)), jpeg_2048, true},
            {"builtin-instagram-3x4", std::wstring(tr(Str::ExportPresetInstagram)), instagram, true},
            {"builtin-tiff16-adobe", std::wstring(tr(Str::ExportPresetTiffAdobe)), tiff_adobe, true}};
}

ExportPresetStore::ExportPresetStore(fs::path file) : file_(std::move(file)) {
    if (file_.empty()) return;
    QFile in(qpath(file_));
    if (!in.exists()) return;   // missing: none; a write would make it
    const auto unreadable = [&] { read_error_ = true, writable_ = false; };   // there but not a presets file we can read: never overwritten
    if (!in.open(QIODevice::ReadOnly)) {
        unreadable();
        return;
    }
    QByteArray bytes = in.readAll();
    if (in.error() != QFileDevice::NoError) {
        unreadable();
        return;
    }
    if (bytes.startsWith("\xEF\xBB\xBF")) bytes.remove(0, 3);   // Notepad's UTF-8 BOM; the next write is without it
    const Json j = Json::parse(shallow_json({bytes.constData(), size_t(bytes.size())}), nullptr, false);
    const auto presets = j.is_object() ? j.find("presets") : j.end();
    if (!j.is_object() || presets == j.end() || !presets->is_array()) {
        unreadable();
        return;
    }
    if (const auto version = j.find("version"); version != j.end() && version->is_number_integer() && version->get<long long>() > kVersion)
        writable_ = false;   // a newer OTARU's: read, never written
    for (const Json& e : *presets) {
        ExportPreset p;
        if (entry_from(e, p) && std::ranges::none_of(list_, [&](const ExportPreset& q) { return q.id == p.id; }))
            list_.push_back(std::move(p));
        else
            unreadable();   // the usable ones are listed, but the file is not written over the entry that was left out
    }
}

std::optional<ExportPreset> ExportPresetStore::find(const std::string& id) const {
    if (builtin_id(id)) {
        const std::vector<ExportPreset> builtins = builtin_export_presets();   // the names in the language of this moment
        const auto it = std::ranges::find(builtins, id, &ExportPreset::id);
        return it == builtins.end() ? std::nullopt : std::optional<ExportPreset>(*it);
    }
    const auto it = std::ranges::find(list_, id, &ExportPreset::id);
    return it == list_.end() ? std::nullopt : std::optional<ExportPreset>(*it);
}

void ExportPresetStore::commit(const std::vector<ExportPreset>& before) {
    try {
        if (!file_.empty()) {
            Json arr = Json::array();
            for (const ExportPreset& p : list_)
                arr.push_back(Json{{"id", p.id}, {"name", narrow(p.name)}, {"settings", Json::parse(export_settings_json(p.settings))}});
            const std::string text = Json{{"version", kVersion}, {"presets", arr}}.dump() + "\n";
            std::error_code ec;
            fs::create_directories(file_.parent_path(), ec);
            if (const Saved s = save_file(file_, text); !s.ok()) throw std::runtime_error("cannot write the export presets file: " + s.why);
        }
    } catch (...) {
        list_ = before;
        throw;
    }
}

const ExportPreset& ExportPresetStore::add(std::wstring name, const ExportSettings& s) {
    if (!writable_) throw std::runtime_error("the export presets file is not writable");
    name = trimmed(name);
    if (!name_ok(name)) throw std::invalid_argument("a preset's name is 1 to 64 characters");
    const auto taken = [&](const std::wstring& n) {
        return std::ranges::any_of(list_, [&](const ExportPreset& p) { return folded(p.name) == folded(n); });
    };
    if (taken(name)) {
        const std::wstring base = name;
        for (int n = 2;; ++n) {
            name = base + L" (" + std::to_wstring(n) + L")";
            if (!taken(name)) break;
        }
    }
    ExportPreset p;
    do {
        p.id = QString::number(QRandomGenerator::global()->generate64(), 16).rightJustified(16, QLatin1Char('0')).toStdString();
    } while (find(p.id));
    p.name = std::move(name);
    p.settings = s;
    const std::vector<ExportPreset> before = list_;
    list_.push_back(std::move(p));
    commit(before);
    return list_.back();
}

void ExportPresetStore::update(const std::string& id, const ExportSettings& s) {
    const auto it = std::ranges::find(list_, id, &ExportPreset::id);
    if (it == list_.end()) throw std::out_of_range("no such export preset");
    if (!writable_) throw std::runtime_error("the export presets file is not writable");
    const std::vector<ExportPreset> before = list_;
    it->settings = s;
    commit(before);
}

void ExportPresetStore::remove(const std::string& id) {
    const auto it = std::ranges::find(list_, id, &ExportPreset::id);
    if (it == list_.end()) throw std::out_of_range("no such export preset");
    if (!writable_) throw std::runtime_error("the export presets file is not writable");
    const std::vector<ExportPreset> before = list_;
    list_.erase(it);
    commit(before);
}

}  // namespace otaru::app
