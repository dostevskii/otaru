#pragma once
// Presets (plan 14c task 2, P14c-R3, R4, P14c-R0): %LOCALAPPDATA%\OTARU\presets.json = {"version":1,"presets":[{"id":"<16 lower hex>",
// "name":"<UTF-8>","groups":["<copy group id>",...],"settings":{...},"rating":1..5,"note":"<UTF-8>"}]} (the last two only when set). "settings" is render_settings_json restricted to the keys of the
// preset's copy groups ("edit.<key>" is a member of its "edit" object, "marks.<group>.<key>" of its "marks" groups); never grain_seed
// or marks.leak.seed (a photo's own). Plan 25c (P25c-R10): the Exposure group holds auto_exposure and ae_ev; a preset without them reads them
// as app_default_settings()' (off, 0: set by hand). App-wide, not per catalog. A missing file = no presets; a broken one (not JSON, not an object, no "presets"
// array) = none, the file untouched until the first write; a newer "version" is read only (writable() false). Opening never writes.
// Qt Core only (QSaveFile); no window, no nlohmann in this header.
#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

#include "app/copy_settings.hpp"
#include "engine/settings.hpp"

namespace otaru::app {

struct Preset {
    std::string id;                // 16 lower-case hex digits
    std::wstring name;             // trimmed, 1..64 characters
    CopyMask groups = 0;           // the groups it carries (ids as in app.json "copy_sections")
    std::string settings_json;     // compact JSON object text: render_settings_json restricted to the groups' keys
    int rating = 0;                // 0 (none) to 5 stars (owner 2026-12-25)
    std::wstring note;             // the user's own memo, trimmed, at most kMaxNote characters; "" none
    friend bool operator==(const Preset&, const Preset&) = default;
};

class PresetStore {
public:
    static constexpr size_t kMaxName = 64, kMaxNote = 2000;
    // An empty path keeps the list in memory only.
    explicit PresetStore(std::filesystem::path file);
    const std::vector<Preset>& list() const { return list_; }
    const Preset* find(const std::string& id) const;   // nullptr: unknown
    bool writable() const { return writable_; }        // false: a newer file, or one that is there but could not be read: read only
    bool read_error() const { return read_error_; }    // the file is there but could not be opened or read (a write would overwrite it)
    // name trimmed, 1..64 characters (std::invalid_argument otherwise); a name that is taken (case ignored) gets " (2)", " (3)", ...;
    // settings = render_settings_json(from) restricted to the keys of `groups` (std::invalid_argument for none). std::runtime_error when not
    // writable or when the file cannot be written; either way the list is as it was (strong guarantee: a change without a journal step must never persist).
    const Preset& add(std::wstring name, CopyMask groups, const RenderSettings& from);
    // The same naming rules (the preset itself does not count as taking its name); std::out_of_range for an unknown id.
    void rename(const std::string& id, std::wstring name);
    void remove(const std::string& id);   // std::out_of_range for an unknown id
    // "Update with Current Settings": the preset keeps its id, name, place and groups; only its settings are rewritten, = render_settings_json(from)
    // restricted to its groups (as add; never a seed). std::out_of_range for an unknown id; std::runtime_error as the others (list as it was).
    void update(const std::string& id, const RenderSettings& from);
    // The same with the settings text itself (an undo or redo of an update puts the exact text back); `settings_json` is a JSON object, std::invalid_argument otherwise.
    void set_settings(const std::string& id, const std::string& settings_json);
    // Owner 2026-12-25: the preset's place in the list (the end when past it), its stars (std::invalid_argument outside 0..5) and its memo (trimmed, cut at
    // kMaxNote). std::out_of_range for an unknown id; std::runtime_error as the others (list as it was).
    void move(const std::string& id, size_t to);
    void set_rating(const std::string& id, int rating);
    void set_note(const std::string& id, std::wstring note);
    size_t index_of(const std::string& id) const;   // list().size() for an unknown id
    // P14c-R0 (undo of a delete, redo of a new): puts `p` back as it was, at `index` (the end when past the list). std::invalid_argument when its
    // id is in the list. Names are not made unique: the preset comes back exactly.
    void restore(const Preset& p, size_t index);   // add, rename, remove and restore all roll the list back when the file cannot be written
    // app_default_settings() with the preset's keys read onto it; the caller pastes it with preset.groups (paste_settings keeps the seeds).
    RenderSettings source_of(const Preset&) const;

private:
    void write();   // std::runtime_error
    Preset& changing(const std::string& id);        // the entry to change; std::out_of_range, or std::runtime_error when not writable
    void commit(const std::vector<Preset>& before);   // write(), the list back to `before` when it throws
    std::wstring unique_name(std::wstring name, const std::string& except_id) const;

    std::filesystem::path file_;
    std::vector<Preset> list_;
    bool writable_ = true;
    bool read_error_ = false;
};

// P14c-R0: the lists' own steps (kind "preset_list") are library steps with no photos; the group's "x" says what undo and redo need:
//   {"op":"new"|"rename"|"delete"|"update"|"move"|"rating"|"note","index":n,"old_name":"<UTF-8>","old_settings":{...},"preset":{"id","name","groups":[ids],"settings":{...}}}
// "move", "rating" and "note" (owner 2026-12-25) carry "old_index", "old_rating" or "old_note" instead of the old_ ones above.
// "preset" is the entry as it stands after the step for all but "delete" (its name is the new one, its settings the new ones), as it was
// before for "delete"; "index" its place in the list; "old_name" only for "rename"; "old_settings" (the settings object before) only for "update".
std::string list_step_x(const char* op, const Preset& p, size_t index, const std::wstring& old_name = {}, const std::string& old_settings_json = {});
// The step of a "move", a "rating" or a "note": `before` the preset and `old_index` its place before the change.
std::string list_step_x(const char* op, const Preset& p, size_t index, const Preset& before, size_t old_index);
// "new", "rename", "delete", "update", "move", "rating" or "note": the op of a list step's "x" ("" when it is none of ours); the History names it.
std::string list_step_op(const std::string& x);
// The step taken back (undo) or done again (redo) on the store. false = skipped, nothing changed: the preset is not in the state the step
// expects (already gone, its id already there, renamed since, the new name taken, its settings changed since), the store is not writable, or `x` is not a step of ours.
// A write error of the file (the store rolled the list back) makes it a skipped step, and its text is in *write_error when it is given.
bool apply_list_step(PresetStore&, const std::string& x, bool undo, std::string* write_error = nullptr);

}  // namespace otaru::app
