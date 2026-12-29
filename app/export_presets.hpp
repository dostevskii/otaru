#pragma once
// Plan 30 task 1 (R2, R3, R13): ExportSettings as JSON (app.json's "export" and a preset's "settings"), the three built-in export presets and
// the person's own in export-presets.json beside app.json:
//   {"version":1,"presets":[{"id":"<16 lower hex>","name":"<UTF-8>","settings":{...}}]}
// The rules are PresetStore's (app/presets.hpp): a missing file is no presets (a write makes it), a file that cannot be read or is not a presets file
// is no presets and read only (the file stays as it is), a newer version is read and read only, opening writes nothing, a name is trimmed to 1..64
// characters and made unique with " (2)", " (3)" (case ignored), and a write that fails leaves the list as it was. The watermark is not in a
// preset (owner question Q2, default). Qt Core only; nlohmann is in the .cpp.
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "app/export_ui.hpp"

namespace otaru::app {

// R13's object, compact: {"default_path","folder","subfolder_on","subfolder","collision","template","seq_start","seq_digits","ext_upper","format",
// "bits","quality","color_space","resize":{"mode","unit","width","height","edge","ppi","megapixels","percent","canvas_w","canvas_h","canvas_margin","canvas_black"},"keep_grain","metadata","leave_gps",
// "leave_serials","open_after"}.
std::string export_settings_json(const ExportSettings&);
// Each key on its own: a missing key, one of another type or one out of range (an unknown name, a bits other than 8 | 16, a quality that is not in
// kJpegQualities, a seq_start outside 0..kSeqStartMax, a seq_digits outside 1..kSeqDigitsMax, an empty template, a size above kSizeMax, a ppi
// outside kPpiMin..kPpiMax, megapixels outside 0.01..250, a percent outside 1..1000) is that key's first value (ExportSettings{}). Anything that is
// not an object is all first values. Unknown keys are left out.
ExportSettings export_settings_from_json(std::string_view object);

struct ExportPreset {
    std::string id;         // 16 lower hex; the built-in ones: "builtin-jpeg-original", "builtin-jpeg-2048", "builtin-tiff16-adobe"
    std::wstring name;      // the built-in ones: the string table's, in the UI language of the moment
    ExportSettings settings;
    bool builtin = false;
    friend bool operator==(const ExportPreset&, const ExportPreset&) = default;
};
// R3: "JPEG sRGB, original size", "JPEG sRGB, 2048 px long edge, quality 80", "TIFF 16-bit Adobe RGB, 300 ppi", in that order (they are not in the file and
// cannot be changed or removed).
std::vector<ExportPreset> builtin_export_presets();

class ExportPresetStore {
public:
    static constexpr size_t kMaxName = 64;
    explicit ExportPresetStore(std::filesystem::path file);   // empty: in memory only; never writes on open
    const std::vector<ExportPreset>& list() const { return list_; }   // the person's, file order
    std::optional<ExportPreset> find(const std::string& id) const;    // a copy; a built-in id too (its name in the UI language of this call)
    bool writable() const { return writable_; }
    bool read_error() const { return read_error_; }   // the file is not a presets file we can read, or an entry in it was left out: read-only, never written over
    // std::runtime_error: not writable, or the write failed (the list is as it was); std::invalid_argument: an empty or too long name; std::out_of_range:
    // an id that is unknown or built-in (update, remove).
    const ExportPreset& add(std::wstring name, const ExportSettings&);
    void update(const std::string& id, const ExportSettings&);
    void remove(const std::string& id);

private:
    void commit(const std::vector<ExportPreset>& before);   // writes; on failure the list goes back to `before` and the error goes on
    std::filesystem::path file_;
    std::vector<ExportPreset> list_;
    bool writable_ = true, read_error_ = false;
};

}  // namespace otaru::app
