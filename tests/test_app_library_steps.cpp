// app_library_steps: library steps (plan 14 task 3, P14-R3, P14-R4, P14-R12). A paste to several photos is one tagged step on
// each photo's record plus one journal group; undoing and redoing a group goes through the photos' own histories.
// The strongest case is model_random: a reference model written here with no code shared with library_steps.cpp (per
// photo a list of settings snapshots, a position and a tag per snapshot; the journal as a list of groups and a position)
// runs 2,000 random sequences of 60 operations next to the real code, and after EVERY operation every photo's current
// settings, position, step count and tags and the journal's position equal the model's. No window, no photo files.
// Plan 14b task 5 (P14b-R9, R10): the photo info (rating, flag, color label) is on every step like the settings; model_random_meta runs
// 2,000 sequences of 80 operations that also change it (apply_meta groups, an own info step) against the same reference model, and every
// photo's settings AND info, position, step count and the journal's position equal the model's after every operation (every 10th: the
// record's JSON as well); undo_all_redo_all, skips_meta, same_value, settings_then_meta, fold_cap_meta, paste_keeps_meta, meta_store.
// Plan 14b task 4 (P14b-R8): the journal is version 2 (steps.json small, one file per group, version 1 read as it was):
// v2_layout, v1_journal, v3_newer, group_file_missing, crash_orders_v2, size_3708.
// Plan 14c task 1: the group number is reserved before the op (id_reserved, orphans: leftover group files go at the first write), a group's optional
// "x" and the kinds preset, reset, collection, preset_list, collection_list (x_roundtrip); the random model also draws preset and reset groups.
#include <QCoreApplication>
#include <QString>
#include <QStringList>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "app/catalog.hpp"
#include "app/controls.hpp"
#include "app/copy_settings.hpp"
#include "app/data_guard.hpp"
#include "app/edits.hpp"
#include "app/edits_json.hpp"
#include "app/history.hpp"
#include "app/library.hpp"
#include "app/library_steps.hpp"
#include "engine/settings_json.hpp"
#include "tests/check.hpp"
#include "tests/os.hpp"

using namespace otaru;
using namespace otaru::app;
using namespace std::chrono_literals;
using Json = nlohmann::json;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace {

constexpr CopyMask kAll = (CopyMask(1) << kCopyGroups) - 1;

PhotoRef photo(size_t i, bool korean = false) {
    const std::wstring name = (korean ? L"사진_" : L"Photo_") + std::to_wstring(i) + L".ARW";
    return {fs::path(here(L"C:\\otaru-lib-test")) / (korean ? L"한글 폴더" : L"folder") / name, 24'000'000 + i, 1'700'000'000'000 + int64_t(i)};
}
std::vector<PhotoRef> photos(size_t n, bool korean = false) {
    std::vector<PhotoRef> v;
    for (size_t i = 0; i < n; ++i) v.push_back(photo(i, korean));
    return v;
}

// plan 14c task 1: the number is reserved first, then the group is added (what MainWindow does around its op)
uint64_t add_new(LibraryJournal& j, std::string kind, std::vector<PhotoRef> photos, std::string extra = {}, std::vector<std::string> data = {}) {
    const uint64_t id = j.reserve_id();
    return j.add(id, std::move(kind), std::move(photos), std::move(extra), std::move(data));
}

// the start of a photo without a record (what MainWindow's `fresh` gives): the defaults and the photo's own grain seed
RenderSettings fresh(const PhotoRef& p) {
    RenderSettings s = app_default_settings();
    s.grain_seed = grain_seed_of(p);
    return s;
}

// one ordinary edit of one field: 7 fields in 4 copy groups; value 2 of 0..4 is (nearly always) the default
RenderSettings edited(RenderSettings s, int field, int v) {
    switch (field) {
        case 0: s.exposure_ev = (v - 2) * 0.25; break;           // Exposure
        case 1: s.film_exposure_ev = (v - 2) * 0.5; break;       // Exposure
        case 2: s.print_exposure = 0.8 + 0.1 * v; break;         // Print
        case 3: s.y_filter_shift = v - 2; break;                 // Print
        case 4: s.grain_rms_scale = 0.5 + 0.25 * v; break;       // Grain
        case 5: s.halation_amount = 0.5 + 0.25 * v; break;       // Halation
        default: s.boost_ev = 0.25 * v; break;                   // Halation
    }
    return s;
}

std::string dump(const RenderSettings& s) { return render_settings_json(s).dump(); }

bool same_record(const PhotoRecord& a, const PhotoRecord& b) {   // all but rev
    if (!(a.photo == b.photo && a.start == b.start && a.steps.size() == b.steps.size() && a.position == b.position &&
          a.folded == b.folded && a.start_meta == b.start_meta))
        return false;
    for (size_t i = 0; i < a.steps.size(); ++i)
        if (a.steps[i].control != b.steps[i].control || !(a.steps[i].settings == b.steps[i].settings) ||
            a.steps[i].nudge != b.steps[i].nudge || a.steps[i].at != b.steps[i].at || a.steps[i].lib != b.steps[i].lib || !(a.steps[i].meta == b.steps[i].meta))
            return false;
    return true;
}

// plan 14b: the journal's groups come without their photos (photos_of reads them); what undo_group takes is the group with them
LibraryGroup with_photos(const LibraryJournal& j, const LibraryGroup* g) {
    LibraryGroup out = *g;
    if (auto p = j.photos_of(g->id)) out.photos = std::move(*p);
    return out;
}

const RenderSettings& current_of(const PhotoRecord& r) { return r.position == 0 ? r.start : r.steps[r.position - 1].settings; }
const PhotoMeta& meta_of(const PhotoRecord& r) { return r.position == 0 ? r.start_meta : r.steps[r.position - 1].meta; }

// ---------------------------------------------------------------------------------------------------------------------
// the real side: records in memory (a map by photo_key; a RecordAccess like MainWindow's), a memory-only journal, and what
// Develop's Ctrl+Z / Ctrl+Y and the grid's do with them (the MainWindow wiring of Task 5, written here once)

struct Mem {
    std::map<std::string, PhotoRecord> m;
    RecordAccess access() {
        return {[this](const PhotoRef& p) -> std::optional<PhotoRecord> {
                    const auto it = m.find(photo_key(p));
                    if (it == m.end()) return std::nullopt;
                    return it->second;
                },
                [this](PhotoRecord r) { m[photo_key(r.photo)] = std::move(r); }};
    }
};

struct Real {
    std::vector<PhotoRef> refs;
    std::vector<std::string> keys;
    Mem mem;
    RecordAccess acc = mem.access();
    LibraryJournal journal{fs::path{}};
    long long ms = 0;

    explicit Real(size_t n, size_t with_record = 0) : refs(photos(n)) {
        for (const PhotoRef& r : refs) keys.push_back(photo_key(r));
        for (size_t i = 0; i < with_record; ++i) acc.save(record_of(History(fresh(refs[i])), refs[i], 0));
    }
    Clock::time_point now() { return Clock::time_point{} + 1000s + std::chrono::seconds(++ms); }
    History hist(size_t i) {
        History h(fresh(refs[i]));
        if (auto r = acc.load(refs[i])) h.restore(r->start, std::move(r->steps), r->position, r->folded, r->start_meta);
        return h;
    }
    void store(size_t i, const History& h) { acc.save(record_of(h, refs[i], 0)); }

    void own(size_t i, int field, int v) {
        History h = hist(i);
        if (h.commit(edited(h.current(), field, v), "own", now())) store(i, h);
    }
    void own_meta(size_t i, const MetaChange& c) {   // the key on the open photo: one info step of its own
        History h = hist(i);
        if (h.commit_meta(apply(h.meta(), c), control_of(c), now())) store(i, h);
    }
    // the targets get `c` as one library step; the group goes to the journal when something changed
    GroupResult meta_group(const std::vector<size_t>& subset, const MetaChange& c) {
        std::vector<PhotoRef> targets;
        for (size_t i : subset) targets.push_back(refs[i]);
        const uint64_t id = journal.reserve_id();
        GroupResult r = apply_meta(acc, targets, c, id, fresh, now());
        if (r.changed > 0) {
            const uint64_t got = journal.add(id, "meta", r.photos);
            CHECK(got == id);
        }
        return r;
    }
    // the targets (not `skip`) get `source` through `mask` as one step `control`; the group of `kind` goes to the journal when something changed
    GroupResult library_group(const char* kind, const char* control, const std::vector<size_t>& subset, size_t skip,
                              const RenderSettings& source, CopyMask mask) {
        std::vector<PhotoRef> targets;
        for (size_t i : subset)
            if (i != skip) targets.push_back(refs[i]);
        const uint64_t id = journal.reserve_id();
        GroupResult r = apply_paste(acc, targets, source, mask, id, fresh, now(), control);
        if (r.changed > 0) {
            const uint64_t got = journal.add(id, kind, r.photos);
            CHECK(got == id);
        }
        return r;
    }
    // the targets (not the source) get the source's current settings
    GroupResult paste(const std::vector<size_t>& subset, size_t src, CopyMask mask) {
        return library_group("paste", "paste_settings", subset, src, hist(src).current(), mask);
    }
    void undo1(size_t i) {   // Develop's Ctrl+Z on photo i
        const auto rec = acc.load(refs[i]);
        if (!rec || rec->position == 0) return;
        const uint64_t lib = rec->steps[rec->position - 1].lib;
        const LibraryGroup* g = lib ? journal.find(lib) : nullptr;
        if (!g) {
            History h = hist(i);
            h.undo();
            store(i, h);
            return;
        }
        const LibraryGroup group = with_photos(journal, g);
        const bool top = journal.to_undo() && journal.to_undo()->id == lib;
        undo_group(acc, group);
        if (top) journal.moved(-1);
    }
    void redo1(size_t i) {   // Develop's Ctrl+Y on photo i
        const auto rec = acc.load(refs[i]);
        if (!rec || rec->position == rec->steps.size()) return;
        const uint64_t lib = rec->steps[rec->position].lib;
        const LibraryGroup* g = lib ? journal.find(lib) : nullptr;
        if (!g) {
            History h = hist(i);
            h.redo();
            store(i, h);
            return;
        }
        const LibraryGroup group = with_photos(journal, g);
        const bool next = journal.to_redo() && journal.to_redo()->id == lib;
        redo_group(acc, group);
        if (next) journal.moved(+1);
    }
    GroupResult grid_undo() {   // the grid's Ctrl+Z: the newest applied group
        GroupResult r;
        if (const LibraryGroup* g = journal.to_undo()) {
            const LibraryGroup group = with_photos(journal, g);
            r = undo_group(acc, group);
            journal.moved(-1);
        }
        return r;
    }
    GroupResult grid_redo() {
        GroupResult r;
        if (const LibraryGroup* g = journal.to_redo()) {
            const LibraryGroup group = with_photos(journal, g);
            r = redo_group(acc, group);
            journal.moved(+1);
        }
        return r;
    }
    void jump(size_t i, size_t p) {
        History h = hist(i);
        h.jump(p);
        store(i, h);
    }
    const PhotoRecord* rec_ptr(size_t i) const {   // no copy: the checks look at every photo after every operation
        const auto it = mem.m.find(keys[i]);
        return it == mem.m.end() ? nullptr : &it->second;
    }
    size_t index_of(const PhotoRef& p) const {
        return size_t(std::find(refs.begin(), refs.end(), p) - refs.begin());
    }
};

// ---------------------------------------------------------------------------------------------------------------------
// the reference model (shares no code with library_steps.cpp or History): per photo snapshots snap[0] = start, snap[k] = after
// step k, a tag per snapshot (tag[0] = 0), a position; the journal = groups (oldest first) and a position

// what a paste of the 7 fields `edited` moves, said here once more: each field goes with its copy group
// (Exposure: exposure_ev, film_exposure_ev; Print: print_exposure, y_filter_shift; Grain: grain_rms_scale; Halation:
// halation_amount, boost_ev); nothing else differs between two photos of this test but grain_seed, which never moves
RenderSettings pasted(RenderSettings t, const RenderSettings& s, CopyMask m) {
    const auto on = [&](CopyGroup g) { return (m >> unsigned(g)) & 1u; };
    if (on(CopyGroup::Exposure)) t.exposure_ev = s.exposure_ev, t.film_exposure_ev = s.film_exposure_ev;
    if (on(CopyGroup::Print)) t.print_exposure = s.print_exposure, t.y_filter_shift = s.y_filter_shift;
    if (on(CopyGroup::Grain)) t.grain_rms_scale = s.grain_rms_scale;
    if (on(CopyGroup::Halation)) t.halation_amount = s.halation_amount, t.boost_ev = s.boost_ev;
    return t;
}

struct ModelGroup {
    int serial = 0;
    std::vector<size_t> photos;
};

struct Model {
    struct P {
        std::vector<RenderSettings> snap;
        std::vector<int> tag;
        size_t pos = 0;
        std::vector<PhotoMeta> meta{PhotoMeta{}};   // meta[k] with snap[k]
        size_t count() const { return snap.size() - 1; }
    };
    std::vector<P> p;
    std::vector<ModelGroup> groups;
    size_t jpos = 0;
    int serial = 0;

    explicit Model(const std::vector<PhotoRef>& refs) {
        for (const PhotoRef& r : refs) p.push_back(P{{fresh(r)}, {0}, 0});
    }
    const RenderSettings& cur(size_t i) const { return p[i].snap[p[i].pos]; }
    const PhotoMeta& cur_meta(size_t i) const { return p[i].meta[p[i].pos]; }
    // what a key asks for, said here once more (the rule of photo_meta.cpp): fields it names are set, a label it already has clears
    static PhotoMeta applied(PhotoMeta m, const MetaChange& c) {
        const Label had = m.label;
        if (c.rating.has_value()) m.rating = c.rating.value();
        if (c.flag.has_value()) m.flag = c.flag.value();
        if (c.label.has_value()) m.label = c.label.value() == had ? Label::None : c.label.value();
        return m;
    }
    void push(size_t i, const RenderSettings& s, const PhotoMeta& m, int tag) {   // the redo steps go, one step is added
        P& x = p[i];
        x.snap.resize(x.pos + 1);
        x.tag.resize(x.pos + 1);
        x.meta.resize(x.pos + 1);
        x.snap.push_back(s);
        x.tag.push_back(tag);
        x.meta.push_back(m);
        ++x.pos;
    }
    bool own_meta(size_t i, const MetaChange& c) {
        const PhotoMeta next = applied(cur_meta(i), c);
        if (next == cur_meta(i)) return false;
        push(i, cur(i), next, 0);
        return true;
    }
    // the serial of the new group, 0 when nothing changed
    int meta_group(const std::vector<size_t>& subset, const MetaChange& c) {
        std::vector<size_t> hit;
        const int next_serial = serial + 1;
        for (size_t i : subset) {
            const PhotoMeta next = applied(cur_meta(i), c);
            if (next == cur_meta(i)) continue;
            push(i, cur(i), next, next_serial);
            hit.push_back(i);
        }
        if (hit.empty()) return 0;
        serial = next_serial;
        groups.resize(jpos);
        groups.push_back({serial, hit});
        jpos = groups.size();
        return serial;
    }

    bool own(size_t i, const RenderSettings& next) {
        if (next == cur(i)) return false;
        push(i, next, cur_meta(i), 0);
        return true;
    }
    // the serial of the new group, 0 when nothing changed
    int paste(const std::vector<size_t>& subset, size_t src, CopyMask mask) { return paste_from(subset, src, cur(src), mask); }
    // the same for a source that is no photo's (a preset, the defaults of a reset); `skip` is no target
    int paste_from(const std::vector<size_t>& subset, size_t skip, const RenderSettings& source, CopyMask mask) {
        std::vector<size_t> hit;
        const int next_serial = serial + 1;
        for (size_t i : subset) {
            if (i == skip) continue;
            const RenderSettings next = pasted(cur(i), source, mask);
            if (next == cur(i)) continue;
            push(i, next, cur_meta(i), next_serial);
            hit.push_back(i);
        }
        if (hit.empty()) return 0;
        serial = next_serial;
        groups.resize(jpos);
        groups.push_back({serial, hit});
        jpos = groups.size();
        return serial;
    }
    int group_at(int s) const {   // index in groups, -1 when not there
        for (size_t g = 0; g < groups.size(); ++g)
            if (groups[g].serial == s) return int(g);
        return -1;
    }
    void undo_members(const ModelGroup& g) {
        for (size_t m : g.photos)
            if (p[m].pos > 0 && p[m].tag[p[m].pos] == g.serial) --p[m].pos;
    }
    void redo_members(const ModelGroup& g) {
        for (size_t m : g.photos)
            if (p[m].pos < p[m].count() && p[m].tag[p[m].pos + 1] == g.serial) ++p[m].pos;
    }
    void undo1(size_t i) {
        P& x = p[i];
        if (x.pos == 0) return;
        const int t = x.tag[x.pos];
        const int gi = t ? group_at(t) : -1;
        if (gi < 0) {
            --x.pos;
            return;
        }
        const ModelGroup g = groups[size_t(gi)];
        undo_members(g);
        if (jpos > 0 && size_t(gi) == jpos - 1) --jpos;
    }
    void redo1(size_t i) {
        P& x = p[i];
        if (x.pos == x.count()) return;
        const int t = x.tag[x.pos + 1];
        const int gi = t ? group_at(t) : -1;
        if (gi < 0) {
            ++x.pos;
            return;
        }
        const ModelGroup g = groups[size_t(gi)];
        redo_members(g);
        if (size_t(gi) == jpos) ++jpos;
    }
    void grid_undo() {
        if (jpos == 0) return;
        undo_members(groups[jpos - 1]);
        --jpos;
    }
    void grid_redo() {
        if (jpos == groups.size()) return;
        redo_members(groups[jpos]);
        ++jpos;
    }
    void jump(size_t i, size_t to) { p[i].pos = to; }
};

// both sides, an operation at a time, compared after each
struct Sim {
    Real real;
    Model model;
    std::map<uint64_t, int> serial_of;   // the journal's group id -> the model's serial
    std::vector<std::string> log;
    std::string failure;
    size_t deep_checks = 0;
    bool json_check = false;   // model_random_meta: the record JSON against the model on the deep checks

    Sim(size_t n, size_t with_record) : real(n, with_record), model(real.refs) {}
    size_t n() const { return real.refs.size(); }

    void note(const std::string& s) { log.push_back(s); }
    bool fail(const std::string& why) {
        if (failure.empty()) failure = why;
        return false;
    }

    void own(size_t i, int field, int v) {
        note("own " + std::to_string(i) + " f" + std::to_string(field) + " v" + std::to_string(v));
        real.own(i, field, v);
        model.own(i, edited(model.cur(i), field, v));
    }
    void own_meta(size_t i, const MetaChange& c) {
        note("own_meta " + std::to_string(i) + " " + std::string(control_of(c)) + " " + describe(c));
        real.own_meta(i, c);
        model.own_meta(i, c);
    }
    static std::string describe(const MetaChange& c) {
        return "r" + (c.rating ? std::to_string(*c.rating) : std::string("-")) + " f" + (c.flag ? std::to_string(int(*c.flag)) : std::string("-")) +
               " l" + (c.label ? std::to_string(int(*c.label)) : std::string("-"));
    }
    GroupResult meta_group(const std::vector<size_t>& subset, const MetaChange& c) {
        std::string s = "meta_group " + describe(c) + " to";
        for (size_t i : subset) s += " " + std::to_string(i);
        note(s);
        const size_t before = real.journal.size();
        const GroupResult r = real.meta_group(subset, c);
        const int serial = model.meta_group(subset, c);
        if (serial) {
            const LibraryGroup* g = real.journal.to_undo();
            if (!g) return r;
            serial_of[g->id] = serial;
            std::vector<size_t> members;
            for (const PhotoRef& p : real.journal.photos_of(g->id).value_or(std::vector<PhotoRef>{})) members.push_back(real.index_of(p));
            if (members != model.groups.back().photos) fail("the info group's photos differ from the model's");
            if (r.changed != members.size() || g->kind != "meta") fail("the info group's count or kind is wrong");
        } else if (real.journal.size() != before) {
            fail("an info change that changed nothing added a journal group");
        }
        return r;
    }
    GroupResult paste(const std::vector<size_t>& subset, size_t src, CopyMask mask) {
        std::string s = "paste src " + std::to_string(src) + " mask " + std::to_string(mask) + " to";
        for (size_t i : subset) s += " " + std::to_string(i);
        note(s);
        return group_op("paste", "paste_settings", subset, src, real.hist(src).current(), mask);
    }
    // plan 14c task 1: a preset (some edits of the defaults through a mask) and a reset (the defaults through all twelve groups) to the photos;
    // each is one library step on every photo it changed, with its own control id and journal kind, undone and redone like a paste
    GroupResult preset(const std::vector<size_t>& subset, int f1, int v1, int f2, int v2, CopyMask mask) {
        std::string s = "preset f" + std::to_string(f1) + " v" + std::to_string(v1) + " f" + std::to_string(f2) + " v" + std::to_string(v2) + " mask " +
                        std::to_string(mask) + " to";
        for (size_t i : subset) s += " " + std::to_string(i);
        note(s);
        const RenderSettings source = edited(edited(app_default_settings(), f1, v1), f2, v2);
        return group_op("preset", "apply_preset", subset, SIZE_MAX, source, mask);
    }
    GroupResult reset(const std::vector<size_t>& subset) {
        std::string s = "reset to";
        for (size_t i : subset) s += " " + std::to_string(i);
        note(s);
        return group_op("reset", "reset_settings", subset, SIZE_MAX, app_default_settings(), kAll);
    }
    GroupResult group_op(const char* kind, const char* control, const std::vector<size_t>& subset, size_t skip, const RenderSettings& source, CopyMask mask) {
        const size_t before = real.journal.size();
        const GroupResult r = real.library_group(kind, control, subset, skip, source, mask);
        const int serial = model.paste_from(subset, skip, source, mask);
        if (serial) {
            const LibraryGroup* g = real.journal.to_undo();   // add() leaves the new group at the top
            if (!g) return r;
            serial_of[g->id] = serial;
            std::vector<size_t> members;
            const std::vector<PhotoRef> held = real.journal.photos_of(g->id).value_or(std::vector<PhotoRef>{});
            for (const PhotoRef& p : held) members.push_back(real.index_of(p));
            if (members != model.groups.back().photos) fail("the group's photos differ from the model's");
            if (r.changed != members.size()) fail("GroupResult::changed differs from the group's photos");
            if (g->kind != kind) fail(std::string("the group's kind is not ") + kind);
            for (const size_t m : members) {   // the new step carries the kind's control id
                const PhotoRecord* rec = real.rec_ptr(m);
                if (!rec || rec->position == 0 || rec->steps[rec->position - 1].control != control) fail(std::string("a member's top step is not ") + control);
            }
        } else if (real.journal.size() != before) {
            fail(std::string("a ") + kind + " that changed nothing added a journal group");
        }
        return r;
    }
    void undo1(size_t i) {
        note("undo1 " + std::to_string(i));
        real.undo1(i);
        model.undo1(i);
    }
    void redo1(size_t i) {
        note("redo1 " + std::to_string(i));
        real.redo1(i);
        model.redo1(i);
    }
    GroupResult grid_undo() {
        note("grid_undo");
        const GroupResult r = real.grid_undo();
        model.grid_undo();
        return r;
    }
    GroupResult grid_redo() {
        note("grid_redo");
        const GroupResult r = real.grid_redo();
        model.grid_redo();
        return r;
    }
    void jump(size_t i, size_t to) {
        note("jump " + std::to_string(i) + " to " + std::to_string(to));
        if (!real.rec_ptr(i)) return;   // no record: no steps to jump over
        real.jump(i, to);
        model.jump(i, to);
    }

    // the record's JSON against the model: where the info keys must be and must not be (each "m" only on a step whose info differs from the
    // step before's and then holding the model's, "meta" only when the start's is not the default, "d" empty exactly when the settings did not
    // change, "position"); and one photo each time (the next one on the next deep check) survives record_json -> record_from unchanged
    bool check_json(size_t i, const PhotoRecord& rec) {
        const Model::P& m = model.p[i];
        const Json j = record_json(rec);
        const std::string who = "photo " + std::to_string(i) + ": ";
        const auto triple = [](const PhotoMeta& x) { return Json::array({x.rating, int(x.flag), int(x.label)}); };
        if (j.at("version") != kRecordVersion || j.at("position") != m.pos) return fail(who + "version or position wrong");
        if (j.contains("meta") != !(m.meta[0] == PhotoMeta{}) || (j.contains("meta") && j.at("meta") != triple(m.meta[0]))) return fail(who + "\"meta\" wrong");
        for (size_t k = 0; k < m.count(); ++k) {
            const Json& st = j.at("steps").at(k);
            if (st.contains("m") != !(m.meta[k + 1] == m.meta[k]) || (st.contains("m") && st.at("m") != triple(m.meta[k + 1])))
                return fail(who + "step " + std::to_string(k + 1) + ": \"m\" wrong");
            if (st.at("d").empty() != (m.snap[k + 1] == m.snap[k])) return fail(who + "step " + std::to_string(k + 1) + ": \"d\" wrongly empty or not");
        }
        if ((i + deep_checks) % n() != 0) return true;
        try {
            if (!same_record(rec, record_from(Json::parse(j.dump())))) return fail(who + "the record changed through its JSON");
        } catch (const std::exception& e) {
            return fail(who + "the record does not survive its JSON: " + e.what());
        }
        return true;
    }
    // every photo equals the model; false (and `failure` set) at the first difference
    // `steps`: also every step's settings and tag (every 10th operation and at the end; the cheap part runs after each)
    bool check(bool steps = true) {
        if (!failure.empty()) return false;
        if (steps) ++deep_checks;
        for (size_t i = 0; i < n(); ++i) {
            const Model::P& m = model.p[i];
            const PhotoRecord* rec = real.rec_ptr(i);
            const RenderSettings& cur = rec ? current_of(*rec) : m.snap[0];
            const size_t pos = rec ? rec->position : 0, count = rec ? rec->steps.size() : 0;
            const PhotoMeta& cur_meta = rec ? meta_of(*rec) : m.meta[0];
            if (!(cur_meta == m.meta[m.pos])) return fail("photo " + std::to_string(i) + ": the current info differs");
            if (!(cur == m.snap[m.pos]) || (steps && dump(cur) != dump(m.snap[m.pos])))   // the JSON text too on the `steps` operations
                return fail("photo " + std::to_string(i) + ": the current settings differ");
            if (pos != m.pos) return fail("photo " + std::to_string(i) + ": position " + std::to_string(pos) + " vs " + std::to_string(m.pos));
            if (count != m.count()) return fail("photo " + std::to_string(i) + ": step count " + std::to_string(count) + " vs " + std::to_string(m.count()));
            if (rec && steps) {
                if (dump(rec->start) != dump(m.snap[0])) return fail("photo " + std::to_string(i) + ": the start differs");
                if (!(rec->start_meta == m.meta[0])) return fail("photo " + std::to_string(i) + ": the start's info differs");
                if (json_check && !check_json(i, *rec)) return false;
                for (size_t k = 0; k < count; ++k) {
                    if (!(rec->steps[k].meta == m.meta[k + 1])) return fail("photo " + std::to_string(i) + ": step " + std::to_string(k + 1) + "'s info differs");
                    if (dump(rec->steps[k].settings) != dump(m.snap[k + 1])) return fail("photo " + std::to_string(i) + ": step " + std::to_string(k + 1) + " differs");
                    const uint64_t lib = rec->steps[k].lib;
                    const int want = m.tag[k + 1];
                    const bool ok = want == 0 ? lib == 0 : (lib != 0 && serial_of.count(lib) && serial_of.at(lib) == want);
                    if (!ok) return fail("photo " + std::to_string(i) + ": step " + std::to_string(k + 1) + " has the wrong tag");
                }
            }
        }
        if (real.journal.position() != model.jpos) return fail("journal position " + std::to_string(real.journal.position()) + " vs " + std::to_string(model.jpos));
        if (real.journal.size() != model.groups.size()) return fail("journal size differs");
        return true;
    }
    // at the end of a run: bit for bit (the JSON text) and through record_json -> record_from
    bool check_deep(bool roundtrip = false) {
        if (!check()) return false;
        for (size_t i = 0; i < n(); ++i) {
            const PhotoRecord* rec = real.rec_ptr(i);
            const RenderSettings& cur = rec ? current_of(*rec) : model.p[i].snap[0];
            if (dump(cur) != dump(model.cur(i))) return fail("photo " + std::to_string(i) + ": the current settings' text differs");
            if (!rec || !roundtrip) continue;
            PhotoRecord back;
            try {
                back = record_from(Json::parse(record_json(*rec).dump()));
            } catch (const std::exception& e) {
                return fail("photo " + std::to_string(i) + ": the record does not survive its JSON: " + e.what());
            }
            if (!same_record(*rec, back)) return fail("photo " + std::to_string(i) + ": the record changed through its JSON");
        }
        return true;
    }
    // report once and give false
    bool report(uint64_t seed, bool meta = false) {
        if (failure.empty()) return true;
        std::ostringstream o;
        o << (meta ? "model_random_meta seed " : "model_random seed ") << seed << ": " << failure << "\n  ops:";
        for (const std::string& s : log) o << "\n    " << s;
        std::cerr << o.str() << std::endl;
        ++check_failures();
        return false;
    }

    // everything redone: the grid's redo, then every photo's, until nothing moves
    void settle_up() {
        int guard = 0;
        for (bool moved = true; moved && failure.empty();) {
            moved = false;
            while (real.journal.to_redo() && ++guard < 100000) {
                grid_redo();
                moved = true;
            }
            for (size_t i = 0; i < n(); ++i)
                for (;;) {
                    const PhotoRecord* r = real.rec_ptr(i);
                    if (!r || r->position >= r->steps.size()) break;
                    if (++guard > 100000) {
                        fail("settle_up does not end");
                        return;
                    }
                    redo1(i);
                    moved = true;
                    if (!check(false)) return;
                }
        }
    }
    // everything undone: the grid's undo, then each photo's own steps
    void settle_down() {
        int guard = 0;
        while (real.journal.to_undo() && ++guard < 100000) {
            grid_undo();
            if (!check(false)) return;
        }
        for (size_t i = 0; i < n(); ++i)
            for (;;) {
                const PhotoRecord* r = real.rec_ptr(i);
                if (!r || r->position == 0) break;
                if (++guard > 100000) {
                    fail("settle_down does not end");
                    return;
                }
                undo1(i);
                if (!check(false)) return;
            }
    }
};

// ---------------------------------------------------------------------------------------------------------------------

std::vector<size_t> pick_subset(std::mt19937_64& rng, size_t n) {
    std::vector<size_t> v;
    for (size_t i = 0; i < n; ++i)
        if (rng() % 2) v.push_back(i);
    return v;
}

MetaChange random_change(std::mt19937_64& rng) {
    switch (rng() % 3) {
        case 0: return MetaChange{int(rng() % 6), {}, {}};
        case 1: return MetaChange{{}, Flag(rng() % 3), {}};
        default: return MetaChange{{}, {}, Label(rng() % 6)};
    }
}

void run_random(uint64_t seed, int ops, bool undo_all, bool meta = false) {
    std::mt19937_64 rng(seed * 7919 + 17);
    const auto below = [&](uint64_t k) { return size_t(rng() % k); };
    constexpr size_t kPhotos = 12;
    Sim s(kPhotos, kPhotos / 2);
    s.json_check = meta;
    for (int op = 0; op < ops && s.check(op % 10 == 9); ++op) {
        const size_t r = below(100), i = below(kPhotos);
        if (meta) {   // model_random_meta: info steps too
            if (r < 12) s.own(i, int(below(7)), int(below(5)));
            else if (r < 24) s.paste(pick_subset(rng, kPhotos), i, CopyMask(1 + below(kAll)));
            else if (r < 34) s.meta_group(pick_subset(rng, kPhotos), random_change(rng));
            else if (r < 44) s.preset(pick_subset(rng, kPhotos), int(below(7)), int(below(5)), int(below(7)), int(below(5)), CopyMask(1 + below(kAll)));
            else if (r < 50) s.reset(pick_subset(rng, kPhotos));   // plan 14c: kinds_in_model
            else if (r < 60) s.own_meta(i, random_change(rng));
            else if (r < 67) s.undo1(i);
            else if (r < 73) s.redo1(i);
            else if (r < 79) s.grid_undo();
            else if (r < 84) s.grid_redo();
            else s.jump(i, below(s.model.p[i].count() + 1));
            continue;
        }
        if (r < 30) {
            s.own(i, int(below(7)), int(below(5)));
        } else if (r < 50) {
            s.paste(pick_subset(rng, kPhotos), i, CopyMask(1 + below(kAll)));
        } else if (r < 65) {
            s.undo1(i);
        } else if (r < 75) {
            s.redo1(i);
        } else if (r < 83) {
            s.grid_undo();
        } else if (r < 90) {
            s.grid_redo();
        } else {
            s.jump(i, below(s.model.p[i].count() + 1));
        }
    }
    if (s.check_deep(true) && undo_all) {
        // undo_all_redo_all: everything redone and noted, then everything undone (the grid's, then each photo's own steps) ->
        // every photo is at its start bit for bit, then everything redone -> the records as they were
        s.settle_up();
        if (s.check_deep()) {
            std::vector<std::optional<PhotoRecord>> before;
            for (size_t i = 0; i < kPhotos; ++i) {
                const PhotoRecord* rec = s.real.rec_ptr(i);
                before.push_back(rec ? std::optional<PhotoRecord>(*rec) : std::nullopt);
            }
            const size_t jpos = s.real.journal.position();
            s.settle_down();
            for (size_t i = 0; i < kPhotos && s.failure.empty(); ++i) {
                const PhotoRecord* rec = s.real.rec_ptr(i);
                const RenderSettings now = rec ? current_of(*rec) : fresh(s.real.refs[i]);
                if (rec && rec->position != 0) s.fail("undo all: photo " + std::to_string(i) + " is not at position 0");
                if (dump(now) != dump(fresh(s.real.refs[i]))) s.fail("undo all: photo " + std::to_string(i) + " is not its start, bit for bit");
                if (rec && !(meta_of(*rec) == PhotoMeta{})) s.fail("undo all: photo " + std::to_string(i) + "'s info is not its start's");
            }
            if (s.failure.empty() && s.real.journal.position() != 0) s.fail("undo all: the journal is not at 0");
            if (s.check_deep()) {
                s.settle_up();
                for (size_t i = 0; i < kPhotos && s.failure.empty(); ++i) {
                    const PhotoRecord* rec = s.real.rec_ptr(i);
                    if (bool(rec) != before[i].has_value() || (rec && !same_record(*rec, *before[i])))
                        s.fail("redo all: photo " + std::to_string(i) + "'s record is not what it was");
                }
                if (s.failure.empty() && s.real.journal.position() != jpos) s.fail("redo all: the journal position is not what it was");
                s.check_deep();
            }
        }
    }
    s.report(seed, meta);
}

void test_model_random_meta(uint64_t seeds) {
    const auto t0 = Clock::now();
    const int before = check_failures();
    for (uint64_t seed = 0; seed < seeds; ++seed) {
        run_random(seed, 80, true, true);   // undo_all_redo_all inside: everything undone is every photo's start, settings and info
        if (check_failures() - before >= 3) {
            std::cerr << "model_random_meta: stopped after " << seed + 1 << " seeds" << std::endl;
            break;
        }
    }
    std::printf("model_random_meta: %llu seeds x 80 ops, %.1f s\n", (unsigned long long)seeds, std::chrono::duration<double>(Clock::now() - t0).count());
}

void test_model_random(uint64_t seeds) {
    const auto t0 = Clock::now();
    const int before = check_failures();
    for (uint64_t seed = 0; seed < seeds; ++seed) {
        run_random(seed, 60, true);
        if (check_failures() - before >= 3) {
            std::cerr << "model_random: stopped after " << seed + 1 << " seeds" << std::endl;
            break;
        }
    }
    std::printf("model_random: %llu seeds x 60 ops, %.1f s\n", (unsigned long long)seeds, std::chrono::duration<double>(Clock::now() - t0).count());
}

// ---------------------------------------------------------------------------------------------------------------------

void test_skips() {
    // paste to 5, then an own step on photo 3: undo_group -> changed 4, skipped 1
    Sim s(6, 0);
    s.own(0, 0, 4);   // photo 0: exposure +0.5, the source
    const std::vector<size_t> all{0, 1, 2, 3, 4, 5};
    const GroupResult pasted = s.paste(all, 0, CopyMask(1));
    CHECK(pasted.changed == 5 && pasted.skipped == 0 && pasted.unchanged == 0 && s.real.journal.size() == 1);
    s.own(3, 2, 4);   // photo 3 on its own: print exposure
    const RenderSettings p3 = s.model.cur(3);
    const GroupResult undone = s.grid_undo();
    CHECK(undone.changed == 4 && undone.skipped == 1);
    CHECK(s.check_deep());
    const auto r3 = s.real.acc.load(s.real.refs[3]);
    CHECK(r3 && r3->position == 2 && current_of(*r3) == p3 && dump(current_of(*r3)) == dump(p3) && p3.exposure_ev == 0.5);
    for (size_t i : {1, 2, 4, 5}) {
        const auto r = s.real.acc.load(s.real.refs[i]);
        CHECK(r && r->position == 0 && dump(current_of(*r)) == dump(fresh(s.real.refs[i])));
    }
    CHECK(s.real.journal.position() == 0);
    const GroupResult redone = s.grid_redo();
    CHECK(redone.changed == 4 && redone.skipped == 1 && s.check_deep());   // photo 3's step 1 is not the next one: position 2 = its count

    // Develop-style: the first Ctrl+Z on photo 3 takes its own step, the second the whole group (3 included now)
    Sim d(6, 0);
    d.own(0, 0, 4);
    d.paste(all, 0, CopyMask(1));
    d.own(3, 2, 4);
    d.undo1(3);
    CHECK(d.check());
    const auto a = d.real.acc.load(d.real.refs[3]);
    CHECK(a && a->position == 1 && a->steps[0].lib != 0 && a->steps.size() == 2);
    for (size_t i : {1, 2, 4, 5}) CHECK(d.real.acc.load(d.real.refs[i])->position == 1);   // the others untouched
    d.undo1(3);
    CHECK(d.check_deep());
    for (size_t i : {1, 2, 3, 4, 5}) CHECK(d.real.acc.load(d.real.refs[i])->position == 0);
    CHECK(d.real.journal.position() == 0);
    d.redo1(3);   // a redo of the group from photo 3: every photo's step 1, then photo 3's own step stays undone-redoable
    CHECK(d.check_deep() && d.real.journal.position() == 1);
    for (size_t i : {1, 2, 3, 4, 5}) CHECK(d.real.acc.load(d.real.refs[i])->position == 1);
    d.redo1(3);   // photo 3's own step
    CHECK(d.check_deep() && d.real.acc.load(d.real.refs[3])->position == 2);
}

void test_redo_dropped() {
    Sim s(6, 0);
    s.own(0, 0, 4);
    const std::vector<size_t> all{0, 1, 2, 3, 4, 5};
    s.paste(all, 0, CopyMask(1));
    s.grid_undo();
    s.own(2, 2, 4);   // drops photo 2's redo step
    CHECK(s.check_deep());
    const GroupResult r = s.grid_redo();
    CHECK(r.changed == 4 && r.skipped == 1 && s.check_deep());
    const auto r2 = s.real.acc.load(s.real.refs[2]);
    CHECK(r2 && r2->position == 1 && r2->steps.size() == 1 && r2->steps[0].lib == 0);
    CHECK(s.real.journal.position() == 1);
}

void test_unchanged() {
    Sim s(4, 2);
    s.own(0, 0, 4);   // source: exposure +0.5
    s.own(1, 0, 4);   // photo 1 already has it
    const GroupResult r = s.paste({0, 1, 2, 3}, 0, CopyMask(1));
    CHECK(r.changed == 2 && r.unchanged == 1 && r.skipped == 0);   // 2 and 3 change, photo 1 is the same
    CHECK(s.real.journal.size() == 1 && s.real.journal.to_undo()->count == 2);
    CHECK(s.real.acc.load(s.real.refs[1])->steps.size() == 1);   // its own step only: no paste step
    const GroupResult again = s.paste({0, 1, 2, 3}, 0, CopyMask(1));
    CHECK(again.changed == 0 && again.unchanged == 3 && s.real.journal.size() == 1 && s.check_deep());

    // source_self: apply_paste on the source itself is unchanged anyway
    RecordAccess acc = s.real.acc;
    const RenderSettings src = s.model.cur(0);
    const GroupResult self = apply_paste(acc, {s.real.refs[0]}, src, CopyMask(1), 9, fresh, Clock::now());
    CHECK(self.changed == 0 && self.unchanged == 1);
    CHECK(s.real.acc.load(s.real.refs[0])->steps.size() == 1);
}

// plan 14c task 4 (P14c-R8): a reset over photos at the defaults is `unchanged` on every one and adds no step, no journal group; over edited ones it is one group
// of kind "reset" (the control "reset_settings"), and a second reset after it changes nothing again.
void test_reset_unchanged() {
    Sim s(4, 2);
    const GroupResult none = s.reset({0, 1, 2, 3});
    CHECK(none.changed == 0 && none.unchanged == 4 && s.real.journal.size() == 0 && s.check_deep());
    s.own(0, 0, 4);
    s.own(2, 1, 3);
    const GroupResult r = s.reset({0, 1, 2, 3});
    CHECK(r.changed == 2 && r.unchanged == 2 && s.real.journal.size() == 1 && s.real.journal.to_undo()->kind == "reset" && s.check_deep());
    const GroupResult again = s.reset({0, 1, 2, 3});
    CHECK(again.changed == 0 && again.unchanged == 4 && s.real.journal.size() == 1 && s.check_deep());
}

void test_fold_cap() {
    Mem mem;
    RecordAccess acc = mem.access();
    const PhotoRef a = photo(0), b = photo(1), c = photo(2);
    long long ms = 0;
    const auto now = [&] { return Clock::time_point{} + 1000s + std::chrono::seconds(++ms); };
    const auto save = [&](const PhotoRef& p, const History& h) { acc.save(record_of(h, p, 0)); };

    // photo a: 1,000 own steps; a paste folds the oldest into the start; undo_group restores the pre-paste settings
    History ha(fresh(a));
    for (int k = 1; k <= int(History::kMaxSteps); ++k) {
        RenderSettings s = ha.current();
        s.print_exposure = 0.5 + 0.001 * k;
        ha.commit(s, "print_exposure", now());
    }
    CHECK(ha.steps() == History::kMaxSteps && !ha.folded());
    save(a, ha);
    const RenderSettings a_before = ha.current();
    RenderSettings source = fresh(b);
    source.exposure_ev = 1;
    const GroupResult pasted = apply_paste(acc, {a}, source, CopyMask(1), 1, fresh, now());
    CHECK(pasted.changed == 1);
    auto ra = acc.load(a);
    CHECK(ra && ra->folded && ra->steps.size() == History::kMaxSteps && ra->position == History::kMaxSteps && ra->steps.back().lib == 1);
    const GroupResult u = undo_group(acc, {1, "paste", {a}});
    CHECK(u.changed == 1 && u.skipped == 0);
    ra = acc.load(a);
    CHECK(ra && ra->position == History::kMaxSteps - 1 && dump(current_of(*ra)) == dump(a_before));
    const GroupResult rd = redo_group(acc, {1, "paste", {a}});
    CHECK(rd.changed == 1 && acc.load(a)->position == History::kMaxSteps && acc.load(a)->steps.back().lib == 1);

    // photo c: the paste, then 1,000 own steps push the tagged step into the start: skipped, no throw, nothing touched
    const GroupResult pc = apply_paste(acc, {c}, source, CopyMask(1), 2, fresh, now());
    CHECK(pc.changed == 1);
    History hc(fresh(c));
    {
        const auto rc = acc.load(c);
        hc.restore(rc->start, rc->steps, rc->position, rc->folded);
    }
    for (int k = 1; k <= int(History::kMaxSteps); ++k) {
        RenderSettings s = hc.current();
        s.print_exposure = 0.5 + 0.001 * k;
        hc.commit(s, "print_exposure", now());
    }
    CHECK(hc.folded());
    bool any_tag = false;
    for (size_t i = 0; i < hc.steps(); ++i) any_tag = any_tag || hc.step(i).lib == 2;
    CHECK(!any_tag);   // the tagged step is in start() now
    save(c, hc);
    const RenderSettings c_now = hc.current();
    GroupResult uc;
    try {
        uc = undo_group(acc, {2, "paste", {c}});
    } catch (...) {
        CHECK(false);
    }
    CHECK(uc.changed == 0 && uc.skipped == 1);
    const auto rc = acc.load(c);
    CHECK(rc && rc->position == History::kMaxSteps && dump(current_of(*rc)) == dump(c_now));
}

// ---------------------------------------------------------------------------------------------------------------------
// plan 14b task 5: the photo info as library steps

PhotoMeta pm(int rating, Flag f = Flag::None, Label l = Label::None) { return PhotoMeta{rating, f, l}; }

// paste_constrain_sizes (plan 21 final review I2): every target's Constrain Crop is fitted by its own size; the size is asked only when it can matter
void test_paste_constrain_sizes() {
    Mem mem;
    RecordAccess acc = mem.access();
    const PhotoRef a = photo(0), b = photo(1), c = photo(2);
    RenderSettings source = fresh(a);
    source.transform.vertical = -40;
    source.transform.constrain = true;
    const PxSize sa{600, 400}, sb{300, 500};
    int asked = 0;
    const auto size_of = [&](const PhotoRef& p) -> std::optional<PxSize> {
        ++asked;
        if (p == a) return sa;
        if (p == b) return sb;
        return std::nullopt;   // c: a size that cannot be had
    };
    const CopyMask tf = CopyMask(1) << unsigned(CopyGroup::Transform);
    const GroupResult r = apply_paste(acc, {a, b, c}, source, tf, 1, fresh, Clock::now(), "paste_settings", size_of);
    CHECK(r.changed == 3 && asked == 3);
    const auto crop_of = [&](const PhotoRef& p) { return current_of(*acc.load(p)).geometry; };
    const Geometry start = fresh(a).geometry;
    CHECK(crop_of(a) == constrain_crop(start, source.transform, sa.w, sa.h));
    CHECK(crop_of(b) == constrain_crop(start, source.transform, sb.w, sb.h));
    CHECK(!(crop_of(a) == crop_of(b)));   // two sizes, two fits
    CHECK(crop_of(c) == start);           // no size: as pasted
    asked = 0;
    RenderSettings plain = source;
    plain.transform.constrain = false;
    apply_paste(acc, {photo(3)}, plain, tf, 2, fresh, Clock::now(), "paste_settings", size_of);
    apply_paste(acc, {photo(4)}, source, CopyMask(1), 3, fresh, Clock::now(), "paste_settings", size_of);
    CHECK(asked == 0);   // Constrain off, and no Transform group: the size is never asked
}

// paste_as_shot (plan 29 task 1 fix round 1): as_shot_of is asked only when paste_needs_as_shot (one white-balance row, As Shot on one side);
// a known light keeps the other row the photo showed, an unknown one (nullopt) leaves that photo's white balance as it was
void test_paste_as_shot() {
    std::cout << "paste_as_shot\n";
    Mem mem;
    RecordAccess acc = mem.access();
    const PhotoRef a = photo(0), b = photo(1);
    const Vec2 xy{0.3457, 0.3585};
    int asked = 0;
    const auto as_shot_of = [&](const PhotoRef& p) -> std::optional<Vec2> {
        ++asked;
        return p == a ? std::optional<Vec2>(xy) : std::nullopt;
    };
    RenderSettings source = fresh(a);   // custom 4000 K: the targets are As Shot (the default), so the light is needed
    source.wb_custom = true, source.wb_temperature_k = 4000, source.wb_tint = 25;
    CHECK(!fresh(a).wb_custom);
    const CopyMask temp = part_bit(CopyPart::WbTemperature);
    const GroupResult r = apply_paste(acc, {a, b}, source, temp, 1, fresh, Clock::now(), "paste_settings", {}, as_shot_of);
    CHECK(asked == 2 && r.changed == 1 && r.unchanged == 1);
    const RenderSettings got = current_of(*acc.load(a));
    CHECK(got.wb_custom && got.wb_temperature_k == 4000 && get_value(got, "wb_tint", xy) == get_value(fresh(a), "wb_tint", xy));
    CHECK(!acc.load(b) || current_of(*acc.load(b)) == fresh(b));   // b: light unknown, white balance as it was
    asked = 0;   // not needed: both rows, the group, or As Shot on both sides
    apply_paste(acc, {photo(2)}, source, temp | part_bit(CopyPart::WbTint), 2, fresh, Clock::now(), "paste_settings", {}, as_shot_of);
    apply_paste(acc, {photo(3)}, source, CopyMask(1) << unsigned(CopyGroup::WhiteBalance), 3, fresh, Clock::now(), "paste_settings", {}, as_shot_of);
    apply_paste(acc, {photo(4)}, fresh(a), temp, 4, fresh, Clock::now(), "paste_settings", {}, as_shot_of);
    CHECK(asked == 0);
}

void test_skips_meta() {
    // rate 5 photos, then change photo 3's flag on its own: undo_group -> changed 4, skipped 1; photo 3 keeps its flag and its rating
    Sim s(6, 0);
    const GroupResult rated = s.meta_group({1, 2, 3, 4, 5}, MetaChange{5, {}, {}});
    CHECK(rated.changed == 5 && rated.skipped == 0 && rated.unchanged == 0 && rated.photos.size() == 5);
    CHECK(s.real.journal.size() == 1 && s.real.journal.to_undo()->kind == "meta" && s.real.journal.to_undo()->count == 5);
    s.own_meta(3, MetaChange{{}, Flag::Pick, {}});
    const GroupResult undone = s.grid_undo();
    CHECK(undone.changed == 4 && undone.skipped == 1 && s.check_deep());
    const auto r3 = s.real.acc.load(s.real.refs[3]);
    CHECK(r3 && r3->position == 2 && meta_of(*r3) == pm(5, Flag::Pick) && dump(current_of(*r3)) == dump(fresh(s.real.refs[3])));
    for (size_t i : {1, 2, 4, 5}) {
        const auto r = s.real.acc.load(s.real.refs[i]);
        CHECK(r && r->position == 0 && meta_of(*r) == PhotoMeta{} && r->start_meta == PhotoMeta{} && r->steps.size() == 1);
    }
    CHECK(!s.real.acc.load(s.real.refs[0]) && s.real.journal.position() == 0);
    const GroupResult redone = s.grid_redo();
    CHECK(redone.changed == 4 && redone.skipped == 1 && s.check_deep());
    for (size_t i : {1, 2, 4, 5}) CHECK(meta_of(*s.real.acc.load(s.real.refs[i])) == pm(5));
    CHECK(meta_of(*s.real.acc.load(s.real.refs[3])) == pm(5, Flag::Pick) && s.real.journal.position() == 1);
}

void test_same_value() {
    // every target already has the value: unchanged = N, no step, no group
    Sim s(4, 2);
    const GroupResult first = s.meta_group({0, 1, 2, 3}, MetaChange{3, {}, {}});
    CHECK(first.changed == 4 && s.real.journal.size() == 1);
    const GroupResult again = s.meta_group({0, 1, 2, 3}, MetaChange{3, {}, {}});
    CHECK(again.changed == 0 && again.unchanged == 4 && again.skipped == 0 && again.photos.empty());
    CHECK(s.real.journal.size() == 1 && s.real.journal.position() == 1 && s.check_deep());
    for (size_t i = 0; i < 4; ++i) CHECK(s.real.acc.load(s.real.refs[i])->steps.size() == 1);
    // the same colour again clears (apply's rule), per photo: two with it, one without
    Sim c(3, 0);
    c.own_meta(0, MetaChange{{}, {}, Label::Red});
    c.own_meta(1, MetaChange{{}, {}, Label::Red});
    const GroupResult r = c.meta_group({0, 1, 2}, MetaChange{{}, {}, Label::Red});
    CHECK(r.changed == 3 && c.check_deep());
    CHECK(meta_of(*c.real.acc.load(c.real.refs[0])).label == Label::None && meta_of(*c.real.acc.load(c.real.refs[2])).label == Label::Red);
}

void test_settings_then_meta() {
    Sim d(3, 0);
    d.own(0, 0, 4);   // exposure +0.5
    d.meta_group({0, 1}, MetaChange{3, {}, {}});
    CHECK(d.check_deep() && d.real.journal.position() == 1);
    d.undo1(0);   // Develop's Ctrl+Z on photo 0: the info step, the group (photo 1 too)
    CHECK(d.check_deep());
    const auto a = d.real.acc.load(d.real.refs[0]);
    CHECK(a && a->position == 1 && meta_of(*a) == PhotoMeta{} && current_of(*a).exposure_ev == 0.5 && a->steps.size() == 2);
    CHECK(d.real.acc.load(d.real.refs[1])->position == 0 && d.real.journal.position() == 0);
    d.undo1(0);   // the second one: the settings step
    CHECK(d.check_deep() && d.real.acc.load(d.real.refs[0])->position == 0 && dump(current_of(*d.real.acc.load(d.real.refs[0]))) == dump(fresh(d.real.refs[0])));
    d.redo1(0);   // the settings step first
    CHECK(d.check_deep() && d.real.acc.load(d.real.refs[0])->position == 1 && d.real.journal.position() == 0);
    d.redo1(0);   // then the group
    CHECK(d.check_deep() && d.real.journal.position() == 1);
    CHECK(meta_of(*d.real.acc.load(d.real.refs[0])) == pm(3) && meta_of(*d.real.acc.load(d.real.refs[1])) == pm(3));
    // an info step's settings are exactly the step before's
    const auto r0 = d.real.acc.load(d.real.refs[0]);
    CHECK(r0 && dump(r0->steps[1].settings) == dump(r0->steps[0].settings) && r0->steps[1].control == "rating");
}

void test_fold_cap_meta() {
    Mem mem;
    RecordAccess acc = mem.access();
    const PhotoRef a = photo(0), c = photo(2);
    long long ms = 0;
    const auto now = [&] { return Clock::time_point{} + 1000s + std::chrono::seconds(++ms); };
    const auto save = [&](const PhotoRef& p, const History& h) { acc.save(record_of(h, p, 0)); };

    // photo a: 1,000 own steps, then an info group folds the oldest step into the start; undo_group restores, redo_group puts it back
    History ha(fresh(a));
    for (int k = 1; k <= int(History::kMaxSteps); ++k) {
        RenderSettings s = ha.current();
        s.print_exposure = 0.5 + 0.001 * k;
        ha.commit(s, "print_exposure", now());
    }
    save(a, ha);
    const RenderSettings a_before = ha.current();
    const GroupResult g = apply_meta(acc, {a}, MetaChange{4, {}, {}}, 1, fresh, now());
    CHECK(g.changed == 1);
    auto ra = acc.load(a);
    CHECK(ra && ra->folded && ra->steps.size() == History::kMaxSteps && ra->position == History::kMaxSteps && ra->steps.back().lib == 1);
    CHECK(ra && ra->steps.back().meta == pm(4) && dump(ra->steps.back().settings) == dump(a_before) && ra->start_meta == PhotoMeta{});
    const GroupResult u = undo_group(acc, {1, "meta", {a}});
    CHECK(u.changed == 1 && u.skipped == 0);
    ra = acc.load(a);
    CHECK(ra && ra->position == History::kMaxSteps - 1 && meta_of(*ra) == PhotoMeta{} && dump(current_of(*ra)) == dump(a_before));
    const GroupResult rd = redo_group(acc, {1, "meta", {a}});
    CHECK(rd.changed == 1 && meta_of(*acc.load(a)) == pm(4));

    // photo c: an info step, then 1,000 own steps push it into start(): the group is skipped, nothing throws, nothing is touched
    CHECK(apply_meta(acc, {c}, MetaChange{2, {}, {}}, 2, fresh, now()).changed == 1);
    History hc(fresh(c));
    {
        const auto rc = acc.load(c);
        hc.restore(rc->start, rc->steps, rc->position, rc->folded, rc->start_meta);
    }
    for (int k = 1; k <= int(History::kMaxSteps); ++k) {
        RenderSettings s = hc.current();
        s.print_exposure = 0.5 + 0.001 * k;
        hc.commit(s, "print_exposure", now());
    }
    CHECK(hc.folded() && hc.start_meta() == pm(2));   // the info step went into the start, its info with it
    for (size_t i = 0; i < hc.steps(); ++i) CHECK(hc.step(i).lib != 2 && hc.step(i).meta == pm(2));
    save(c, hc);
    GroupResult uc;
    try {
        uc = undo_group(acc, {2, "meta", {c}});
    } catch (...) {
        CHECK(false);
    }
    CHECK(uc.changed == 0 && uc.skipped == 1);
    const auto rc = acc.load(c);
    CHECK(rc && rc->position == History::kMaxSteps && meta_of(*rc) == pm(2) && rc->start_meta == pm(2) && dump(current_of(*rc)) == dump(hc.current()));
}

void test_paste_keeps_meta() {
    Mem mem;
    RecordAccess acc = mem.access();
    const PhotoRef a = photo(0), b = photo(1);
    long long ms = 0;
    const auto now = [&] { return Clock::time_point{} + 1000s + std::chrono::seconds(++ms); };
    History h(fresh(a));
    h.commit_meta(pm(3, Flag::Pick, Label::Blue), "label", now());
    acc.save(record_of(h, a, 0));
    RenderSettings source = fresh(b);
    source.exposure_ev = 1;
    const GroupResult p = apply_paste(acc, {a, b}, source, CopyMask(1), 1, fresh, now());
    CHECK(p.changed == 2);
    const auto ra = acc.load(a), rb = acc.load(b);
    CHECK(ra && ra->steps.size() == 2 && ra->steps[1].lib == 1 && ra->steps[1].meta == pm(3, Flag::Pick, Label::Blue) && ra->start_meta == PhotoMeta{});
    CHECK(ra && meta_of(*ra) == pm(3, Flag::Pick, Label::Blue) && current_of(*ra).exposure_ev == 1);
    CHECK(rb && rb->steps.size() == 1 && meta_of(*rb) == PhotoMeta{});   // no info: none made up
    const GroupResult u = undo_group(acc, {1, "paste", {a, b}});
    CHECK(u.changed == 2);
    const auto ua = acc.load(a);
    CHECK(ua && ua->position == 1 && meta_of(*ua) == pm(3, Flag::Pick, Label::Blue) && current_of(*ua).exposure_ev == 0);
}

// Records through a real EditStore and the journal as a file: an info group survives a close and an open, and is undone from what was read
void test_meta_store(const fs::path& dir) {
    fs::create_directories(dir / L"library");
    const fs::path jf = dir / L"library" / L"steps.json";
    const std::vector<PhotoRef> refs = photos(3);
    long long ms = 0;
    const auto now = [&] { return Clock::time_point{} + 1000s + std::chrono::seconds(++ms); };
    {
        EditStore store(dir / L"edits");
        RecordAccess acc = access_of(store);
        LibraryJournal j(jf);
        History h(fresh(refs[1]));   // photo 1 has a settings step already
        RenderSettings s = h.current();
        s.exposure_ev = 0.5;
        h.commit(s, "exposure_ev", now());
        acc.save(record_of(h, refs[1], 0));
        const uint64_t id = j.reserve_id();
        const GroupResult r = apply_meta(acc, refs, MetaChange{{}, Flag::Pick, {}}, id, fresh, now());
        CHECK(r.changed == 3 && r.photos == refs);
        CHECK(j.add(id, "meta", r.photos) == id);
        store.flush();
    }
    {
        EditStore store(dir / L"edits");
        RecordAccess acc = access_of(store);
        LibraryJournal j(jf);
        CHECK(j.size() == 1 && j.position() == 1 && j.find(1) && j.find(1)->kind == "meta" && j.photos_of(1) == refs);
        const auto r0 = acc.load(refs[0]), r1 = acc.load(refs[1]);
        CHECK(r0 && r0->steps.size() == 1 && r0->steps[0].lib == 1 && r0->steps[0].control == "flag" && meta_of(*r0) == pm(0, Flag::Pick));
        CHECK(r1 && r1->steps.size() == 2 && dump(r1->steps[1].settings) == dump(r1->steps[0].settings) && meta_of(*r1) == pm(0, Flag::Pick));
        CHECK(r1 && r1->steps[0].meta == PhotoMeta{});
        const LibraryGroup g = with_photos(j, j.to_undo());
        const GroupResult u = undo_group(acc, g);
        CHECK(u.changed == 3 && u.skipped == 0);
        j.moved(-1);
        store.flush();
    }
    {
        EditStore store(dir / L"edits");
        RecordAccess acc = access_of(store);
        LibraryJournal j(jf);
        CHECK(j.position() == 0 && j.to_redo() && j.to_redo()->kind == "meta");
        for (const PhotoRef& p : refs) CHECK(meta_of(*acc.load(p)) == PhotoMeta{});
        CHECK(acc.load(refs[1])->position == 1 && acc.load(refs[1])->steps.size() == 2);
        std::ifstream in(store.dir() / (photo_key(refs[0]) + ".json"), std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        CHECK(text.find("\"m\":[0,1,0]") != std::string::npos && text.find("\"version\":" + std::to_string(kRecordVersion)) != std::string::npos);
    }
}

void test_crash_orders() {
    // records saved but no journal entry: Develop's Ctrl+Z on a member undoes that photo only
    Real r(4, 0);
    RenderSettings source = fresh(r.refs[0]);
    source.exposure_ev = 1;
    const GroupResult res = apply_paste(r.acc, {r.refs[1], r.refs[2], r.refs[3]}, source, CopyMask(1), r.journal.reserve_id(), fresh, r.now());
    CHECK(res.changed == 3 && r.journal.size() == 0);   // the journal write never happened
    r.undo1(2);
    CHECK(r.acc.load(r.refs[2])->position == 0 && r.acc.load(r.refs[1])->position == 1 && r.acc.load(r.refs[3])->position == 1);
    r.redo1(2);
    CHECK(r.acc.load(r.refs[2])->position == 1);

    // a journal entry whose records were never written: skipped = size, nothing thrown
    Real q(4, 1);
    add_new(q.journal, "paste", {q.refs[0], q.refs[1], q.refs[2], q.refs[3]});
    const GroupResult u = q.grid_undo();
    CHECK(u.changed == 0 && u.skipped == 4 && q.journal.position() == 0);
    const GroupResult rd = q.grid_redo();
    CHECK(rd.changed == 0 && rd.skipped == 4 && q.journal.position() == 1);
    CHECK(!q.acc.load(q.refs[3]));   // nothing was made up
}

void test_unreadable() {
    // a record that cannot be read is left alone: apply_paste and undo_group count it skipped
    int calls = 0;
    RecordAccess acc{[&](const PhotoRef&) -> std::optional<PhotoRecord> { throw RecordError("broken"); },
                     [&](PhotoRecord) { ++calls; }};
    RenderSettings src = fresh(photo(0));
    src.exposure_ev = 1;
    const GroupResult p = apply_paste(acc, {photo(1), photo(2)}, src, CopyMask(1), 1, fresh, Clock::now());
    CHECK(p.skipped == 2 && p.changed == 0 && calls == 0);
    const GroupResult u = undo_group(acc, {1, "paste", {photo(1)}});
    const GroupResult rd = redo_group(acc, {1, "paste", {photo(1)}});
    CHECK(u.skipped == 1 && rd.skipped == 1 && calls == 0);
}

std::string bytes_of(const fs::path& f) {
    std::ifstream in(f, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}
void put(const fs::path& f, const std::string& text) { std::ofstream(f, std::ios::binary) << text; }

template <class F>
bool throws_runtime(F&& f) {
    try {
        f();
    } catch (const std::runtime_error&) {
        return true;
    } catch (...) {
    }
    return false;
}

template <class F>
bool throws_invalid(F&& f) {
    try {
        f();
    } catch (const std::invalid_argument&) {
        return true;
    } catch (...) {
    }
    return false;
}

void test_journal(const fs::path& dir) {
    fs::create_directories(dir);
    const fs::path file = dir / L"steps.json";
    {
        LibraryJournal j(file);
        CHECK(j.size() == 0 && j.position() == 0 && !j.to_undo() && !j.to_redo() && j.next_id() == 1);
        CHECK(!fs::exists(file));   // reading writes nothing
        const uint64_t a = add_new(j, "paste", photos(3, true));   // Korean path
        const uint64_t b = add_new(j, "paste", photos(2));
        const uint64_t c = add_new(j, "paste", photos(1));
        CHECK(a == 1 && b == 2 && c == 3 && j.position() == 3 && j.size() == 3 && j.to_undo()->id == 3 && !j.to_redo());
        j.moved(-1);
        CHECK(j.position() == 2 && j.to_undo()->id == 2 && j.to_redo()->id == 3 && j.find(3) && !j.find(9));
        bool oor = false;
        try {
            j.moved(+2);
        } catch (const std::out_of_range&) {
            oor = true;
        }
        CHECK(oor && j.position() == 2);
    }
    {
        LibraryJournal j(file);   // a reload: the same
        CHECK(j.size() == 3 && j.position() == 2 && j.to_undo()->id == 2 && j.to_redo()->id == 3 && j.next_id() == 4);
        CHECK(j.photos_of(1) == photos(3, true) && j.find(1)->kind == "paste" && j.find(1)->count == 3 && j.photos_of(2) == photos(2));
        // add after an undo drops the undone groups; the new id is above every id held
        const uint64_t d = add_new(j, "paste", photos(4));
        CHECK(d == 4 && j.size() == 3 && j.position() == 3 && !j.find(3) && j.find(4) && j.to_undo()->id == 4);
        j.moved(-1);
        j.moved(-1);
        j.moved(-1);
        CHECK(j.position() == 0 && !j.to_undo() && j.to_redo()->id == 1);
    }
    {
        LibraryJournal j(file);
        CHECK(j.position() == 0 && j.size() == 3 && j.photos_of(4) == photos(4));
        CHECK(add_new(j, "paste", photos(1)) == 5 && j.size() == 1 && j.position() == 1 && j.next_id() == 6);   // all undone groups dropped
    }

    // the 101st group drops the oldest; the ids increase
    {
        fs::create_directories(dir / L"cap");   // its own folder: a journal looks at every group file in its steps folder (plan 14c)
        const fs::path cap = dir / L"cap" / L"steps.json";
        LibraryJournal j(cap);
        for (int k = 1; k <= 101; ++k) CHECK(add_new(j, "paste", photos(1)) == uint64_t(k));
        CHECK(j.size() == 100 && j.position() == 100 && !j.find(1) && j.find(2) && j.find(101));
        j.moved(-3);
        LibraryJournal again(cap);
        CHECK(again.size() == 100 && again.position() == 97 && again.to_undo()->id == 98 && again.next_id() == 102);
        CHECK(add_new(again, "paste", photos(1)) == 102 && again.size() == 98 && again.find(98) && !again.find(99) && again.find(102));
    }

    // a broken steps.json throws and is not overwritten; so does a wrong shape
    const auto broken = [&](const std::string& text) {
        const fs::path f = dir / L"broken.json";
        put(f, text);
        const bool threw = throws_runtime([&] { LibraryJournal j(f); });
        return threw && bytes_of(f) == text;
    };
    CHECK(broken("{not json"));
    CHECK(broken(""));
    CHECK(broken("[]"));
    CHECK(broken(R"({"version":2,"position":0,"groups":[]})"));
    CHECK(broken(R"({"version":1,"position":1,"groups":[]})"));
    CHECK(broken(R"({"version":1,"position":0,"groups":[{"id":0,"kind":"paste","photos":[]}]})"));
    CHECK(broken(R"({"version":1,"position":0,"groups":[{"id":2,"kind":"paste","photos":[]},{"id":2,"kind":"paste","photos":[]}]})"));
    CHECK(broken(R"({"version":1,"position":0,"groups":[{"id":2,"kind":"paste","photos":[]},{"id":1,"kind":"paste","photos":[]}]})"));
    CHECK(broken(R"({"version":1,"position":0,"groups":[{"id":1,"kind":"paste","photos":[{"p":"x","s":-1,"m":0}]}]})"));
    CHECK(broken(R"({"version":1,"position":0,"groups":[{"id":1,"kind":"paste","photos":[{"p":"x","s":1}]}]})"));
    CHECK(broken(R"({"version":1,"position":0,"groups":[],"extra":1})"));
    // final fix round: a kind this OTARU does not know, and a photo twice in one group (the same photo in two groups reads)
    CHECK(broken(R"({"version":1,"position":0,"groups":[{"id":1,"kind":"","photos":[]}]})"));
    CHECK(broken(R"({"version":1,"position":0,"groups":[{"id":1,"kind":"nope","photos":[]}]})"));
    CHECK(broken(R"({"version":1,"position":0,"groups":[{"id":1,"kind":"paste","photos":[{"p":"C:\\a.ARW","s":5,"m":1},{"p":"C:\\a.ARW","s":5,"m":1}]}]})"));
    {
        const fs::path f = dir / L"twice.json";
        put(f, R"({"version":1,"position":0,"groups":[{"id":1,"kind":"paste","photos":[{"p":"C:\\a.ARW","s":5,"m":1}]},{"id":2,"kind":"paste","photos":[{"p":"C:\\a.ARW","s":5,"m":1}]}]})");
        LibraryJournal j(f);
        CHECK(j.size() == 2);
    }
    {   // and one that is right reads
        const fs::path f = dir / L"good.json";
        put(f, R"({"version":1,"position":1,"groups":[{"id":7,"kind":"paste","photos":[{"p":"C:\\a.ARW","s":5,"m":-3}]}]})");
        LibraryJournal j(f);
        CHECK(j.size() == 1 && j.position() == 1 && j.photos_of(7) && j.photos_of(7)->size() == 1 && (*j.photos_of(7))[0].mtime_ms == -3 && j.next_id() == 8);
    }

    // a write that fails (the folder is not there): runtime_error; reserve_id writes steps.json at once, so it throws first and no group is made;
    // the number is taken in memory all the same (plan 14c: it is never used twice)
    {
        LibraryJournal j(dir / L"no_such_folder" / L"steps.json");
        CHECK(throws_runtime([&] { j.reserve_id(); }));
        CHECK(j.size() == 0 && j.next_id() == 2);
        CHECK(!fs::exists(dir / L"no_such_folder"));
    }
    // reserve_id written, then the folder goes: add throws, the memory holds the change
    {
        fs::create_directories(dir / L"vanishing");
        LibraryJournal j(dir / L"vanishing" / L"steps.json");
        const uint64_t id = j.reserve_id();
        fs::remove_all(dir / L"vanishing");
        CHECK(throws_runtime([&] { j.add(id, "paste", photos(2)); }));
        CHECK(j.size() == 1 && j.position() == 1 && j.to_undo()->id == 1);
    }
    // memory only
    {
        LibraryJournal j{fs::path{}};
        CHECK(add_new(j, "paste", photos(1)) == 1 && j.size() == 1);
        j.moved(-1);
        CHECK(j.position() == 0);
    }
}

void test_reopen(const fs::path& dir) {
    // the restart case: records through a real EditStore (the write thread), then a second store and journal on the same files
    fs::create_directories(dir / L"library");
    const fs::path edits = dir / L"edits", file = dir / L"library" / L"steps.json";
    const std::vector<PhotoRef> refs = photos(6);
    const RenderSettings source = [&] {
        RenderSettings s = fresh(refs[0]);
        s.exposure_ev = 0.5;
        return s;
    }();
    size_t errors = 0;
    RenderSettings p3;
    {
        EditStore store(edits);
        store.on_error = [&](const std::wstring&) { ++errors; };
        LibraryJournal journal(file);
        RecordAccess acc = access_of(store);
        const uint64_t id = journal.reserve_id();
        const GroupResult r = apply_paste(acc, {refs[1], refs[2], refs[3], refs[4], refs[5]}, source, CopyMask(1), id, fresh, Clock::now());
        CHECK(r.changed == 5);
        journal.add(id, "paste", r.photos);
        History h(fresh(refs[3]));   // photo 3 on its own after the paste
        const auto rec = store.load(refs[3]);
        CHECK(rec.has_value());
        if (rec) {
            h.restore(rec->start, rec->steps, rec->position, rec->folded);
            RenderSettings s = h.current();
            s.print_exposure = 1.3;
            CHECK(h.commit(s, "print_exposure", Clock::now()));
            store.save(record_of(h, refs[3], rec->rev));
            p3 = h.current();
        }
        store.flush();
    }
    {
        EditStore store(edits);   // a new run
        store.on_error = [&](const std::wstring&) { ++errors; };
        LibraryJournal journal(file);
        RecordAccess acc = access_of(store);
        CHECK(journal.size() == 1 && journal.position() == 1 && journal.to_undo());
        const LibraryGroup g = with_photos(journal, journal.to_undo());
        CHECK(g.photos.size() == 5);
        const GroupResult u = undo_group(acc, g);
        CHECK(u.changed == 4 && u.skipped == 1);
        for (size_t i : {1, 2, 4, 5}) {
            const auto r = store.load(refs[i]);
            CHECK(r && r->position == 0 && dump(current_of(*r)) == dump(fresh(refs[i])));
        }
        const auto r3 = store.load(refs[3]);
        CHECK(r3 && r3->position == 2 && dump(current_of(*r3)) == dump(p3));
        journal.moved(-1);
        const GroupResult rd = redo_group(acc, g);
        CHECK(rd.changed == 4 && rd.skipped == 1);
        for (size_t i : {1, 2, 4, 5}) {
            const auto r = store.load(refs[i]);
            CHECK(r && r->position == 1 && current_of(*r).exposure_ev == 0.5);
        }
        store.flush();
    }
    CHECK(errors == 0);
}

// ---------------------------------------------------------------------------------------------------------------------
// plan 14b task 4 (P14b-R8): the journal's version 2 (steps.json small, a file per group, version 1 read as it was)

fs::path steps_file(const fs::path& dir) { return dir / L"steps.json"; }
fs::path group_path(const fs::path& dir, uint64_t id) { return dir / L"steps" / (std::to_wstring(id) + L".json"); }
size_t files_in(const fs::path& d) {
    size_t n = 0;
    std::error_code ec;
    for (fs::directory_iterator it(d, ec), end; !ec && it != end; it.increment(ec)) ++n;
    return n;
}
Json read_json(const fs::path& f) { return Json::parse(bytes_of(f)); }

void test_v2_layout(const fs::path& dir) {
    fs::create_directories(dir);
    const fs::path file = steps_file(dir);
    {
        LibraryJournal j(file);
        CHECK(add_new(j, "paste", photos(3708)) == 1);
        CHECK(fs::exists(group_path(dir, 1)) && fs::exists(file));   // the group's file, then steps.json
        const Json top = read_json(file), group = read_json(group_path(dir, 1));
        CHECK(top["version"] == 2 && top["position"] == 1 && top["next_id"] == 2 && top["groups"].size() == 1);
        CHECK(top["groups"][0]["id"] == 1 && top["groups"][0]["kind"] == "paste" && top["groups"][0]["count"] == 3708);
        CHECK(!top["groups"][0].contains("photos"));   // the photos are not in steps.json
        CHECK(group["version"] == 1 && group["id"] == 1 && group["photos"].size() == 3708);
        CHECK(j.photos_of(1) == photos(3708) && j.find(1)->count == 3708 && j.find(1)->photos.empty());   // read from its file
        // moved() rewrites steps.json only: the group file's bytes and time stay
        const std::string group_bytes = bytes_of(group_path(dir, 1)), top_bytes = bytes_of(file);
        const auto group_time = fs::last_write_time(group_path(dir, 1));
        j.moved(-1);
        CHECK(bytes_of(group_path(dir, 1)) == group_bytes && fs::last_write_time(group_path(dir, 1)) == group_time);
        CHECK(bytes_of(file) != top_bytes && read_json(file)["position"] == 0);
        j.moved(+1);
    }
    {   // an undone group's file goes with the group, when the next add drops it
        LibraryJournal j(file);
        j.moved(-1);
        CHECK(add_new(j, "paste", photos(2)) == 2);
        CHECK(!fs::exists(group_path(dir, 1)) && fs::exists(group_path(dir, 2)) && files_in(dir / L"steps") == 1);
    }
    // the 101st group drops the oldest and deletes its file; the ids go on
    const fs::path hundred = dir / L"hundred";
    fs::create_directories(hundred);
    {
        LibraryJournal j(steps_file(hundred));
        for (int k = 1; k <= 101; ++k) CHECK(add_new(j, "paste", photos(3)) == uint64_t(k));
        CHECK(j.size() == 100 && !j.find(1) && j.find(2) && !fs::exists(group_path(hundred, 1)) && fs::exists(group_path(hundred, 2)));
        CHECK(files_in(hundred / L"steps") == 100);
        const std::string top = bytes_of(steps_file(hundred));
        std::printf("v2_layout: steps.json of 100 groups %zu bytes\n", top.size());
        CHECK(top.size() < 4096);   // the plan's "< 2 KB" cannot be: 100 x {"count","id","kind"} is 3.5 KB
        CHECK(read_json(steps_file(hundred))["next_id"] == 102);
    }
    // more than 100,000 photos in all: the oldest groups go (their files too); the newest stays however large
    const fs::path many = dir / L"many";
    fs::create_directories(many);
    {
        LibraryJournal j(steps_file(many));
        for (int k = 1; k <= 4; ++k) add_new(j, "paste", photos(30'000));
        CHECK(j.size() == 3 && !j.find(1) && j.find(2) && !fs::exists(group_path(many, 1)) && fs::exists(group_path(many, 2)));
        add_new(j, "paste", photos(150'000));   // over the cap by itself: the others go, it stays
        CHECK(j.size() == 1 && j.find(5) && j.photos_of(5) && j.photos_of(5)->size() == 150'000 && files_in(many / L"steps") == 1);
        LibraryJournal again(steps_file(many));
        CHECK(again.size() == 1 && again.to_undo()->id == 5 && again.next_id() == 6);
    }
    // a steps folder that cannot be made: add throws, the memory holds the group, photos_of reads it from memory
    {
        fs::create_directories(dir / L"vanishing2");
        LibraryJournal j(dir / L"vanishing2" / L"steps.json");
        const uint64_t id = j.reserve_id();
        fs::remove_all(dir / L"vanishing2");
        CHECK(throws_runtime([&] { j.add(id, "paste", photos(2)); }));
        CHECK(j.size() == 1 && j.photos_of(1) == photos(2));
    }
}

// a version 1 steps.json as plan 14 wrote it
std::string v1_text(size_t position, const std::vector<std::pair<uint64_t, std::vector<PhotoRef>>>& groups) {
    Json gs = Json::array();
    for (const auto& [id, ps] : groups) {
        Json photos_j = Json::array();
        for (const PhotoRef& p : ps) photos_j.push_back(Json{{"p", narrow(p.path.wstring())}, {"s", p.size}, {"m", p.mtime_ms}});
        gs.push_back(Json{{"id", id}, {"kind", "paste"}, {"photos", photos_j}});
    }
    return Json{{"version", 1}, {"position", position}, {"groups", gs}}.dump();
}

void test_v1_journal(const fs::path& dir) {
    fs::create_directories(dir);
    const fs::path file = steps_file(dir);
    // records for photos 0..3 as a plan 14 paste of group 1 (photos 1..3) and group 2 (photos 2..3) left them
    Mem mem;
    RecordAccess acc = mem.access();
    const std::vector<PhotoRef> refs = photos(4, true);
    RenderSettings source = fresh(refs[0]);
    source.exposure_ev = 1;
    const GroupResult g1 = apply_paste(acc, {refs[1], refs[2], refs[3]}, source, CopyMask(1), 1, fresh, Clock::now());
    source.print_exposure = 1.3;
    const GroupResult g2 = apply_paste(acc, {refs[2], refs[3]}, source, CopyMask(1) << unsigned(CopyGroup::Print), 2, fresh, Clock::now());
    CHECK(g1.changed == 3 && g2.changed == 2);
    const std::string text = v1_text(2, {{1, g1.photos}, {2, g2.photos}});
    put(file, text);
    {
        LibraryJournal j(file);
        CHECK(j.size() == 2 && j.position() == 2 && j.next_id() == 3 && j.find(1)->count == 3);
        CHECK(j.photos_of(1) == g1.photos && j.photos_of(2) == g2.photos && !j.photos_of(9));
        CHECK(bytes_of(file) == text && !fs::exists(dir / L"steps"));   // opening, reading photos: nothing written
    }
    CHECK(bytes_of(file) == text && !fs::exists(dir / L"steps"));   // and closing
    {
        LibraryJournal j(file);
        // the first write: moved(). The group files of the old groups are made, steps.json is version 2 and last
        const LibraryGroup top = with_photos(j, j.to_undo());
        const GroupResult u = undo_group(acc, top);   // the old group still undoes
        CHECK(u.changed == 2 && u.skipped == 0);
        j.moved(-1);
        CHECK(read_json(file)["version"] == 2 && read_json(file)["position"] == 1);
        CHECK(fs::exists(group_path(dir, 1)) && fs::exists(group_path(dir, 2)));
        CHECK(j.photos_of(1) == g1.photos && j.photos_of(2) == g2.photos);
        const GroupResult u1 = undo_group(acc, with_photos(j, j.to_undo()));
        CHECK(u1.changed == 3);
        j.moved(-1);
    }
    {
        LibraryJournal j(file);   // version 2 now
        CHECK(j.size() == 2 && j.position() == 0 && j.next_id() == 3 && j.photos_of(2) == g2.photos);
    }
    // the first write may be an add: the old groups' files and the new group's, and a version 1 file whose groups are all undone
    put(file, v1_text(1, {{4, g1.photos}, {5, g2.photos}}));
    fs::remove_all(dir / L"steps");
    {
        LibraryJournal j(file);
        CHECK(j.size() == 2 && j.position() == 1 && j.next_id() == 6);
        CHECK(add_new(j, "paste", photos(2)) == 6);   // drops group 5 (undone), adds 6
        CHECK(j.size() == 2 && fs::exists(group_path(dir, 4)) && !fs::exists(group_path(dir, 5)) && fs::exists(group_path(dir, 6)));
        CHECK(read_json(file)["version"] == 2 && j.photos_of(4) == g1.photos);
    }
    // a version 1 file that cannot be understood is not touched (as plan 14)
    put(file, R"({"version":1,"position":0,"groups":[{"id":1,"kind":"paste","photos":[{"p":"x","s":-1,"m":0}]}]})");
    const std::string before = bytes_of(file);
    CHECK(throws_runtime([&] { LibraryJournal j(file); }) && bytes_of(file) == before);
}

void test_v3_newer(const fs::path& dir) {
    fs::create_directories(dir);
    const fs::path file = steps_file(dir);
    const auto broken = [&](const std::string& text) {
        put(file, text);
        return throws_runtime([&] { LibraryJournal j(file); }) && bytes_of(file) == text;
    };
    CHECK(broken(R"({"version":3,"position":0,"next_id":1,"groups":[]})"));
    CHECK(broken(R"({"version":2,"position":0,"next_id":2,"groups":[{"id":1,"kind":"nope","count":1}]})"));      // an unknown kind
    CHECK(broken(R"({"version":2,"position":0,"next_id":3,"groups":[{"id":1,"kind":"paste","count":1},{"id":1,"kind":"paste","count":1}]})"));   // a duplicate id
    CHECK(broken(R"({"version":2,"position":0,"next_id":3,"groups":[{"id":2,"kind":"paste","count":1},{"id":1,"kind":"paste","count":1}]})"));   // ids that do not increase
    CHECK(broken(R"({"version":2,"position":0,"next_id":1,"groups":[{"id":1,"kind":"paste","count":1}]})"));      // next_id not above the ids
    CHECK(broken(R"({"version":2,"position":2,"next_id":2,"groups":[{"id":1,"kind":"paste","count":1}]})"));      // position past the end
    CHECK(broken(R"({"version":2,"position":0,"next_id":2,"groups":[{"id":1,"kind":"paste","count":-1}]})"));
    CHECK(broken(R"({"version":2,"position":0,"next_id":2,"groups":[{"id":1,"kind":"paste","count":1,"photos":[]}]})"));   // photos belong in the group's file
    put(file, R"({"version":2,"position":1,"next_id":9,"groups":[{"id":4,"kind":"paste","count":2}]})");
    LibraryJournal j(file);
    CHECK(j.size() == 1 && j.position() == 1 && j.next_id() == 9 && j.find(4)->count == 2 && !j.photos_of(4));   // no file: unreadable
}

void test_group_file_missing(const fs::path& dir) {
    fs::create_directories(dir);
    const fs::path file = steps_file(dir);
    LibraryJournal j(file);
    add_new(j, "paste", photos(5));
    add_new(j, "paste", photos(6));
    add_new(j, "paste", photos(7));
    CHECK(j.photos_of(1) && j.photos_of(2) && j.photos_of(3));
    // a group file that is gone: nullopt, the group still counts its photos (count), the other groups work
    fs::remove(group_path(dir, 2));
    CHECK(!j.photos_of(2) && j.find(2)->count == 6 && j.photos_of(1) == photos(5) && j.photos_of(3) == photos(7));
    // broken JSON, a wrong shape, another id inside, another number of photos than count
    put(group_path(dir, 2), "{not json");
    CHECK(!j.photos_of(2));
    put(group_path(dir, 2), R"({"version":1,"id":2,"photos":[{"p":"x"}]})");
    CHECK(!j.photos_of(2));
    Json other{{"version", 1}, {"id", 3}, {"photos", Json::array()}};
    for (const PhotoRef& p : photos(6)) other["photos"].push_back(Json{{"p", narrow(p.path.wstring())}, {"s", p.size}, {"m", p.mtime_ms}});
    put(group_path(dir, 2), other.dump());   // the file of group 2 says it is group 3's
    CHECK(!j.photos_of(2));
    other["id"] = 2;
    put(group_path(dir, 2), other.dump());
    CHECK(j.photos_of(2) == photos(6));   // and a right one reads
    other["photos"].erase(0);
    put(group_path(dir, 2), other.dump());
    CHECK(!j.photos_of(2));               // 5 photos in a group of 6
    // the journal itself goes on: moved, add, a new open
    fs::remove(group_path(dir, 2));
    j.moved(-1);
    j.moved(-1);
    LibraryJournal again(file);
    CHECK(again.size() == 3 && again.position() == 1 && !again.photos_of(2) && again.photos_of(3) == photos(7));
    CHECK(add_new(again, "paste", photos(1)) == 4 && again.size() == 2 && !again.find(2));   // the undone groups 2 and 3 go: a missing file is no error
}

void test_crash_orders_v2(const fs::path& dir) {
    fs::create_directories(dir);
    const fs::path file = steps_file(dir);
    std::string before;
    {
        LibraryJournal j(file);
        add_new(j, "paste", photos(2));
        before = bytes_of(file);
        add_new(j, "paste", photos(3));   // group 2's file, then steps.json
    }
    // crash between the two writes: group 2's file is there, steps.json is the old one
    put(file, before);
    {
        LibraryJournal j(file);
        CHECK(j.size() == 1 && j.next_id() == 2 && !j.find(2) && !j.photos_of(2));   // the stray file is ignored
        CHECK(fs::exists(group_path(dir, 2)));   // and an open deletes nothing
        CHECK(add_new(j, "paste", photos(4)) == 3);   // plan 14c (14b T4 M1): the stray file's number is not used again, its file goes at this write
        CHECK(!fs::exists(group_path(dir, 2)));
        CHECK(j.photos_of(3) == photos(4) && j.find(3)->count == 4);
        LibraryJournal again(file);
        CHECK(again.photos_of(3) == photos(4));
    }
    // the other order: steps.json lists a group whose file was never written (or lost)
    fs::remove(group_path(dir, 3));
    {
        LibraryJournal j(file);
        CHECK(j.size() == 2 && !j.photos_of(3) && j.photos_of(1) == photos(2) && j.find(3)->count == 4);
    }
}

// plan 14c task 1 (14b final review M1): the group number is reserved before the op and written at once
void test_id_reserved(const fs::path& dir) {
    fs::create_directories(dir);
    const fs::path file = steps_file(dir);
    {
        LibraryJournal j(file);
        const uint64_t a = j.reserve_id(), b = j.reserve_id();
        CHECK(a == 1 && b == 2 && j.next_id() == 3 && j.size() == 0);
        CHECK(read_json(file)["version"] == 2 && read_json(file)["next_id"] == 3 && read_json(file)["groups"].empty());   // written at once
    }
    {
        LibraryJournal j(file);   // reopened after reserve_id() without add(): the number is never used again
        CHECK(j.next_id() == 3 && j.size() == 0);
        const uint64_t id = j.reserve_id();
        CHECK(id == 3);
        // the op after reserve_id() threw: no add; the next number is above it, no group is made
        CHECK(j.size() == 0 && j.reserve_id() == 4 && j.size() == 0);
        CHECK(j.add(4, "paste", photos(2)) == 4 && j.next_id() == 5 && j.size() == 1);   // an id from reserve_id() is what add() takes
    }
    {
        LibraryJournal j(file);
        CHECK(j.size() == 1 && j.find(4) && j.next_id() == 5 && j.reserve_id() == 5);
        const LibraryGroup* top = j.to_undo();
        CHECK(top && top->id == 4);
    }
}

// plan 14c task 1 (14b T4 M1): group files no group lists are left by a crash or a dropped group; the first write after an open removes them
void test_orphans(const fs::path& dir) {
    fs::create_directories(dir);
    const fs::path file = steps_file(dir);
    {
        LibraryJournal j(file);
        for (int k = 0; k < 3; ++k) add_new(j, "paste", photos(2));
    }
    const std::string one = bytes_of(group_path(dir, 1));
    const auto plant = [&] {
        put(group_path(dir, 7), one);
        put(group_path(dir, 9), one);
        put(dir / L"steps" / L"notes.txt", "keep");
        put(dir / L"steps" / L"abc.json", "keep");
        put(dir / L"steps" / L"7.json.bak", "keep");
    };
    plant();
    const std::string top = bytes_of(file);
    {
        LibraryJournal j(file);
        CHECK(j.size() == 3 && j.next_id() == 4);
        CHECK(j.photos_of(1) == photos(2) && j.photos_of(3) == photos(2));   // reading is no write
        CHECK(bytes_of(file) == top && fs::exists(group_path(dir, 7)) && fs::exists(group_path(dir, 9)));   // a mere open writes nothing, deletes nothing
        j.add(4, "paste", photos(1));   // the first write: the files nothing lists go, the number goes above them
        CHECK(!fs::exists(group_path(dir, 7)) && !fs::exists(group_path(dir, 9)) && j.next_id() == 10);
        CHECK(fs::exists(group_path(dir, 1)) && fs::exists(group_path(dir, 3)) && fs::exists(group_path(dir, 4)));
        CHECK(bytes_of(dir / L"steps" / L"notes.txt") == "keep" && fs::exists(dir / L"steps" / L"abc.json") && fs::exists(dir / L"steps" / L"7.json.bak"));
        CHECK(read_json(file)["next_id"] == 10);
    }
    // the same through reserve_id(): it is the first write, so the number it gives is above the files
    fs::remove(dir / L"steps" / L"4.json");
    {
        LibraryJournal j(file);   // steps.json lists group 4 whose file is gone: fine; next_id 10
        plant();
        CHECK(j.next_id() == 10);
        const uint64_t id = j.reserve_id();
        CHECK(id == 10 && !fs::exists(group_path(dir, 7)) && !fs::exists(group_path(dir, 9)));
    }
    // a second write deletes nothing more than orphans: the groups' files stay
    {
        LibraryJournal j(file);
        put(group_path(dir, 20), one);
        j.moved(-1);   // not the first write of this journal object? it is: the open was just made
        CHECK(!fs::exists(group_path(dir, 20)) && fs::exists(group_path(dir, 1)) && fs::exists(group_path(dir, 2)) && fs::exists(group_path(dir, 3)));
        CHECK(j.next_id() == 21);
        put(group_path(dir, 30), one);   // after the first write of this object: left for the next open's first write
        j.moved(1);
        CHECK(fs::exists(group_path(dir, 30)));
    }
    // a memory-only journal never looks at a disk
    {
        LibraryJournal j{fs::path{}};
        CHECK(j.reserve_id() == 1 && j.reserve_id() == 2 && j.next_id() == 3);
    }
}

// plan 14c task 1 (P14c-R6): a group entry's optional "x", and the new kinds
void test_x_roundtrip(const fs::path& dir) {
    fs::create_directories(dir);
    const fs::path file = steps_file(dir);
    const std::string x = R"({"c":3,"op":"add"})";
    uint64_t a = 0, b = 0, c = 0;
    {
        LibraryJournal j(file);
        a = add_new(j, "collection", photos(2), x);
        b = add_new(j, "paste", photos(1));
        c = add_new(j, "preset_list", {}, R"({"id":"p1","op":"delete","n":"Warm","s":{"exposure_ev":0.5}})");
        CHECK(throws_invalid([&] { add_new(j, "collection", photos(1), "[1]"); }));   // not an object
        CHECK(throws_invalid([&] { add_new(j, "collection", photos(1), "{oops"); }));   // not JSON
        CHECK(j.size() == 3 && j.find(a)->extra == x && j.find(b)->extra.empty());
    }
    CHECK(read_json(file)["version"] == 2 && read_json(file)["groups"][0]["x"] == Json::parse(x) && !read_json(file)["groups"][1].contains("x"));
    {
        LibraryJournal j(file);
        CHECK(j.size() == 3 && j.find(a)->extra == x && j.find(a)->kind == "collection" && j.photos_of(a) == photos(2));
        CHECK(j.find(b)->extra.empty() && j.find(b)->kind == "paste");
        CHECK(j.find(c)->kind == "preset_list" && j.find(c)->count == 0 && Json::parse(j.find(c)->extra)["n"] == "Warm" && j.photos_of(c) == std::vector<PhotoRef>{});
        for (const char* kind : {"preset", "reset", "collection_list", "orient", "smart_list"}) {   // plan 15c: "orient"; plan 26: "smart_list"
            const uint64_t id = add_new(j, kind, photos(1));
            CHECK(j.find(id) && j.find(id)->kind == kind);
        }
        LibraryJournal again(file);
        CHECK(again.size() == 8 && again.find(a)->extra == x && again.to_undo()->kind == "smart_list");
    }
    // a group whose "x" is not an object: that group is unreadable (photos_of nothing: skipped when walked), the journal lives
    {
        Json top = read_json(file);
        top["groups"][1]["x"] = 5;
        put(file, top.dump());
        LibraryJournal j(file);
        CHECK(j.size() == 8 && j.find(b) && j.find(b)->extra.empty() && !j.photos_of(b));
        CHECK(j.photos_of(a) == photos(2) && j.find(a)->extra == x);
        CHECK(add_new(j, "paste", photos(1)) > c && j.size() == 9);
    }
    // an "x" in a version 1 file is a key that does not belong
    put(file, R"({"version":1,"position":0,"groups":[{"id":1,"kind":"paste","x":{"a":1},"photos":[]}]})");
    CHECK(throws_runtime([&] { LibraryJournal j(file); }));
}

// plan 16 task 2 (P16-R4, R6, R8): virtual copies. A copy is one new record with one "virtual_copy" step; the number is never reused; the group
// kind "virtual_copy" holds the copies ("c" in the group file); a collection group walks the member of the copy, not of the file.
PhotoRef copy_of(PhotoRef p, uint32_t n) {
    p.copy = n;
    return p;
}

// ---------------------------------------------------------------------------------------------------------------------
// plan 25 task 2: per-photo "data" in the journal, and the "metadata" group's undo and redo

PhotoMetadata md(std::wstring title, std::vector<std::wstring> kw = {}) {
    PhotoMetadata m;
    m.keywords = std::move(kw);
    m.fields[size_t(MetaField::Title)] = std::move(title);
    return m;
}

void test_journal_data(const fs::path& dir) {
    fs::create_directories(dir);
    const fs::path file = dir / L"steps.json";
    const std::vector<std::string> data = {metadata_step_data(md(L""), md(L"A", {L"k"})), metadata_step_data(md(L"x"), md(L"y"))};
    {
        LibraryJournal j(file);
        add_new(j, "paste", photos(2));   // a group without data
        add_new(j, "metadata", photos(2), metadata_group_x_keywords(), data);
        CHECK(j.data_of(1) && j.data_of(1)->empty());
        CHECK(j.data_of(2) && *j.data_of(2) == data);   // the first one is not on disk as "data"
        CHECK(!j.data_of(99));
    }
    {
        LibraryJournal j(file);   // a new journal reads the group file
        CHECK(j.size() == 2 && j.find(2)->kind == "metadata" && j.find(2)->extra == metadata_group_x_keywords());
        CHECK(j.data_of(1) && j.data_of(1)->empty());
        CHECK(j.data_of(2) && *j.data_of(2) == data);
        CHECK(j.photos_of(2) && j.photos_of(2)->size() == 2);
        const Json g = Json::parse(bytes_of(dir / L"steps" / L"2.json"));
        CHECK(g.at("data").size() == 2 && g.at("data")[0].at("a").at("title") == "A" && !Json::parse(bytes_of(dir / L"steps" / L"1.json")).contains("data"));
    }
    {
        LibraryJournal j(file);   // a wrong size, or something that is no object: nothing changes
        const size_t size = j.size();
        const uint64_t id = j.reserve_id();
        CHECK(throws_invalid([&] { j.add(id, "metadata", photos(2), {}, {data[0]}); }));
        CHECK(throws_invalid([&] { j.add(id, "metadata", photos(2), {}, {data[0], "[1]"}); }));
        CHECK(throws_invalid([&] { j.add(id, "metadata", photos(2), {}, {data[0], "not json"}); }));
        CHECK(throws_invalid([&] { j.add(id, "metadata", photos(1), {}, {"{}", "{}"}); }));
        CHECK(j.size() == size && j.position() == size && !j.find(id) && j.data_of(2) && *j.data_of(2) == data);
        j.add(id, "metadata", photos(2), {}, {"{}", "{}"});   // the same id still works
        CHECK(j.size() == size + 1);
    }
    {
        LibraryJournal j{fs::path()};   // memory only: the same
        add_new(j, "metadata", photos(2), {}, data);
        add_new(j, "paste", photos(1));
        CHECK(j.data_of(1) && *j.data_of(1) == data && j.data_of(2) && j.data_of(2)->empty() && !j.data_of(3));
        CHECK(throws_invalid([&] { j.add(j.reserve_id(), "metadata", photos(2), {}, {"{}"}); }) && j.size() == 2);
    }
    CHECK(group_changes_look("metadata") == false && group_changes_look("paste") && group_changes_look("") && group_changes_look("future"));
    CHECK(group_changes_look("smart_list") == false);   // plan 26 (R9)
}

void test_walk_metadata() {
    MetadataStore st{fs::path()};
    const auto ph = photos(3);
    const std::vector<PhotoMetadata> before = {md(L"b0", {L"x"}), md(L""), md(L"b2", {L"x", L"y"})}, after = {md(L"a0"), md(L"a1", {L"z"}), md(L"")};
    std::vector<std::string> data;
    std::vector<std::pair<fs::path, PhotoMetadata>> set_after;
    for (size_t i = 0; i < 3; ++i) {
        data.push_back(metadata_step_data(before[i], after[i]));
        set_after.push_back({ph[i].path, after[i]});
    }
    st.set(set_after);
    std::string why;
    const GroupResult u = walk_metadata_group(st, ph, data, true, &why);
    CHECK(u.changed == 3 && u.skipped == 0 && u.unchanged == 0 && u.photos == ph && why.empty());
    for (size_t i = 0; i < 3; ++i) CHECK(st.get(ph[i].path) == before[i]);
    const GroupResult r = walk_metadata_group(st, ph, data, false);
    CHECK(r.changed == 3 && r.skipped == 0);
    for (size_t i = 0; i < 3; ++i) CHECK(st.get(ph[i].path) == after[i]);
    const GroupResult again = walk_metadata_group(st, ph, data, false);   // already after: nothing to do
    CHECK(again.changed == 0 && again.unchanged == 3 && again.skipped == 0 && again.photos.empty());
}

void test_walk_skips_changed() {
    MetadataStore st{fs::path()};
    const auto ph = photos(3);
    std::vector<std::string> data;
    for (size_t i = 0; i < 3; ++i) {
        data.push_back(metadata_step_data(md(L"b"), md(L"a")));
        st.set({{ph[i].path, md(L"a")}});
    }
    st.set({{ph[1].path, md(L"edited since")}, {ph[2].path, md(L"b")}});   // photo 1 was edited after the step; photo 2 is back at before
    const GroupResult u = walk_metadata_group(st, ph, data, true);
    CHECK(u.changed == 1 && u.skipped == 1 && u.unchanged == 1 && u.photos == std::vector<PhotoRef>{ph[0]});
    CHECK(st.get(ph[0].path) == md(L"b") && st.get(ph[1].path) == md(L"edited since") && st.get(ph[2].path) == md(L"b"));
    const GroupResult r = walk_metadata_group(st, ph, data, false);   // redo: photo 0 and 2 go to a; photo 1 is not b
    CHECK(r.changed == 2 && r.skipped == 1 && st.get(ph[1].path) == md(L"edited since") && st.get(ph[0].path) == md(L"a") && st.get(ph[2].path) == md(L"a"));
}

void test_walk_noop_entry() {   // an entry whose before equals its after is unchanged, in either direction, and is no change in the store
    MetadataStore st{fs::path()};
    const auto ph = photos(2);
    st.set({{ph[0].path, md(L"same")}, {ph[1].path, md(L"a")}});
    const std::vector<std::string> data = {metadata_step_data(md(L"same"), md(L"same")), metadata_step_data(md(L"b"), md(L"a"))};
    for (bool undo : {true, false}) {
        const GroupResult r = walk_metadata_group(st, ph, data, undo);
        CHECK(r.unchanged == 1 && r.changed == 1 && r.skipped == 0 && r.photos == std::vector<PhotoRef>{ph[1]});
        CHECK(st.get(ph[0].path) == md(L"same"));
    }
}

void test_walk_bad_data() {
    MetadataStore st{fs::path()};
    const auto ph = photos(2);
    st.set({{ph[0].path, md(L"a")}, {ph[1].path, md(L"a")}});
    const std::string good = metadata_step_data(md(L"b"), md(L"a"));
    for (bool undo : {true, false}) {
        CHECK(walk_metadata_group(st, ph, {}, undo).skipped == 2);                         // no data
        const GroupResult sz = walk_metadata_group(st, ph, {good}, undo);                  // one too few
        CHECK(sz.skipped == 2 && sz.changed == 0 && sz.unchanged == 0);
        CHECK(walk_metadata_group(st, ph, {good, good, good}, undo).skipped == 2);          // one too many
        CHECK(walk_metadata_group(st, {}, {}, undo).skipped == 0);                          // no photos: nothing at all
    }
    CHECK(st.get(ph[0].path) == md(L"a") && st.get(ph[1].path) == md(L"a"));
    const GroupResult one = walk_metadata_group(st, ph, {good, "{\"b\":3}"}, true);   // one element is wrong: that photo only
    CHECK(one.changed == 1 && one.skipped == 1 && st.get(ph[0].path) == md(L"b") && st.get(ph[1].path) == md(L"a"));
}

void test_walk_read_only(const fs::path& dir) {
    fs::create_directories(dir);
    const fs::path newer = dir / L"newer.json", broken = dir / L"broken.json";
    put(newer, "{\"version\":2,\"photos\":{}}");
    put(broken, "not json");
    const auto ph = photos(2);
    const std::vector<std::string> data = {metadata_step_data(md(L"b"), md(L"a")), metadata_step_data(md(L"b"), md(L"a"))};
    for (const fs::path& f : {newer, broken}) {
        const std::string text = bytes_of(f);
        MetadataStore st(f);
        CHECK(!st.writable());
        for (bool undo : {true, false}) {
            const GroupResult r = walk_metadata_group(st, ph, data, undo);
            CHECK(r.skipped == 2 && r.changed == 0 && r.unchanged == 0);
        }
        CHECK(bytes_of(f) == text && st.all().empty());
    }
    // a write that fails: the store rolled back, everything skipped, the text given
    const fs::path f = dir / L"fail.json";
    MetadataStore st(f);
    st.set({{ph[0].path, md(L"a")}, {ph[1].path, md(L"a")}});
    fs::remove(f);
    fs::create_directory(f);   // a folder takes the file's place
    std::string why;
    const GroupResult r = walk_metadata_group(st, ph, data, true, &why);
    CHECK(r.skipped == 2 && r.changed == 0 && !why.empty() && st.get(ph[0].path) == md(L"a") && st.get(ph[1].path) == md(L"a"));
}

void test_metadata_x() {
    CHECK(metadata_group_x_keywords() == "{\"what\":\"keywords\"}" && metadata_group_x(MetaField::Title) == "{\"what\":\"title\"}");
    CHECK(metadata_group_what(metadata_group_x_keywords()) == "keywords" && metadata_group_what(metadata_group_x(MetaField::Country)) == "country");
    for (size_t i = 0; i < kMetaFieldCount; ++i) CHECK(metadata_group_what(metadata_group_x(MetaField(i))) == meta_field_key(MetaField(i)));
    CHECK(metadata_group_what("{\"what\":\"nope\"}").empty() && metadata_group_what("[1]").empty() && metadata_group_what("").empty() &&
          metadata_group_what("{\"what\":3}").empty() && metadata_group_what("not json").empty());
}

void test_vcopy_apply() {
    Real r(2);
    r.own(0, 0, 3);
    r.own(0, 2, 1);
    r.own_meta(0, MetaChange{4, std::nullopt, std::nullopt});
    const PhotoRecord before = *r.acc.load(r.refs[0]);
    CHECK(before.steps.size() == 3 && before.position == 3);
    const PhotoRef c1 = copy_of(r.refs[0], 1), c2 = copy_of(r.refs[0], 2);
    const GroupResult g = apply_virtual_copy(r.acc, {{r.refs[0], c1}}, 7, fresh, r.now());
    CHECK(g.changed == 1 && g.skipped == 0 && g.unchanged == 0 && g.photos == std::vector<PhotoRef>{c1});
    const auto rec = r.acc.load(c1);
    CHECK(rec.has_value());
    if (rec) {
        CHECK(rec->photo == c1 && rec->start == current_of(before) && rec->start_meta.rating == 4 && rec->start_meta == meta_of(before));
        CHECK(rec->steps.size() == 1 && rec->steps[0].control == "virtual_copy" && rec->steps[0].lib == 7 && rec->steps[0].settings == rec->start &&
              rec->steps[0].meta == rec->start_meta && !rec->steps[0].nudge);
        CHECK(rec->position == 1 && !rec->folded);
    }
    const auto after = r.acc.load(r.refs[0]);
    CHECK(after && same_record(*after, before) && after->rev == before.rev);   // the original's record is as it was
    // a copy of the copy: the copy's current settings
    CHECK(apply_virtual_copy(r.acc, {{c1, c2}}, 8, fresh, r.now()).changed == 1);
    const auto rec2 = r.acc.load(c2);
    CHECK(rec2 && rec2->photo == c2 && rec2->start == current_of(before) && rec2->start_meta.rating == 4 && rec2->steps.size() == 1);
    // an original without a record: fresh(source); the copy's grain seed is the original's
    const PhotoRef n1 = copy_of(r.refs[1], 1);
    CHECK(!r.acc.load(r.refs[1]));
    CHECK(apply_virtual_copy(r.acc, {{r.refs[1], n1}}, 9, fresh, r.now()).changed == 1);
    const auto rec3 = r.acc.load(n1);
    CHECK(rec3 && rec3->start == fresh(r.refs[1]) && rec3->start.grain_seed == grain_seed_of(r.refs[1]) && rec3->start_meta == PhotoMeta{} &&
          rec3->steps.size() == 1 && rec3->position == 1);
    CHECK(!r.acc.load(r.refs[1]));   // and the original still has none
    // a copy that has a record is skipped and left alone; so is one whose record cannot be read
    const PhotoRecord c1_rec = *r.acc.load(c1);
    const GroupResult again = apply_virtual_copy(r.acc, {{r.refs[1], c1}}, 10, fresh, r.now());
    CHECK(again.changed == 0 && again.skipped == 1 && again.photos.empty());
    CHECK(same_record(*r.acc.load(c1), c1_rec));
    RecordAccess broken = r.acc;
    broken.load = [&](const PhotoRef& p) -> std::optional<PhotoRecord> {
        if (p.copy == 3) throw RecordError("broken");
        return r.acc.load(p);
    };
    const GroupResult skip2 = apply_virtual_copy(broken, {{r.refs[0], copy_of(r.refs[0], 3)}}, 11, fresh, r.now());
    CHECK(skip2.changed == 0 && skip2.skipped == 1 && !r.acc.load(copy_of(r.refs[0], 3)));
}

void test_vcopy_number_never_reused() {
    const PhotoRef a = photo(0);
    const auto none = [](const PhotoRef&) { return false; };
    CHECK(free_copy_number(a, {a}, none) == 1);
    CHECK(free_copy_number(a, {a, copy_of(a, 1)}, none) == 2);
    // a copy taken out of the list whose record is still there: its number is not used again
    CHECK(free_copy_number(a, {a}, [](const PhotoRef& p) { return p.copy == 1; }) == 2);
    // an unreadable record counts as there (the caller says so): skipped too
    CHECK(free_copy_number(a, {a, copy_of(a, 2)}, [](const PhotoRef& p) { return p.copy == 1 || p.copy == 3; }) == 4);
    CHECK(free_copy_number(copy_of(a, 2), {a, copy_of(a, 2)}, none) == 1);   // a copy as the master: the file's copies
    CHECK(free_copy_number(photo(1), {a, copy_of(a, 1)}, none) == 1);        // another file's own numbers
    // one operation, the original and its copy picked: two different numbers
    std::vector<PhotoRef> taken = {a, copy_of(a, 1)};
    const uint32_t n1 = free_copy_number(a, taken, none);
    taken.push_back(copy_of(a, n1));
    const uint32_t n2 = free_copy_number(copy_of(a, 1), taken, none);
    CHECK(n1 == 2 && n2 == 3);
    // copy identity is (path, copy): a taken copy whose size or time differs from the master's is still taken
    PhotoRef stale = copy_of(a, 1);
    stale.size += 5;
    stale.mtime_ms += 9;
    CHECK(free_copy_number(a, {a, stale}, none) == 2);
    CHECK(free_copy_number(stale, {a, copy_of(a, 1), copy_of(a, 2)}, none) == 3);
}

void test_vcopy_group_undo_redo() {
    Real r(3, 3);
    std::vector<CopyPair> pairs;
    std::vector<PhotoRef> c;
    for (size_t i = 0; i < 3; ++i) {
        c.push_back(copy_of(r.refs[i], 1));
        pairs.push_back({r.refs[i], c.back()});
    }
    const uint64_t id = r.journal.reserve_id();
    const GroupResult made = apply_virtual_copy(r.acc, pairs, id, fresh, r.now());
    CHECK(made.changed == 3 && made.photos == c);
    r.journal.add(id, "virtual_copy", made.photos, copy_group_x("create"));
    const PhotoRecord just_made0 = *r.acc.load(c[0]), just_made2 = *r.acc.load(c[2]);
    {   // copy 1 of photo 1 is edited afterwards
        History h(fresh(r.refs[1]));
        auto rec = *r.acc.load(c[1]);
        h.restore(rec.start, std::move(rec.steps), rec.position, rec.folded, rec.start_meta);
        CHECK(h.commit(edited(h.current(), 0, 4), "own", r.now()));
        r.acc.save(record_of(h, c[1], 0));
    }
    const LibraryGroup group = with_photos(r.journal, r.journal.to_undo());
    CHECK(group.kind == "virtual_copy" && group.photos == c);
    const GroupResult undone = undo_group(r.acc, group);
    CHECK(undone.changed == 2 && undone.skipped == 1 && undone.photos == (std::vector<PhotoRef>{c[0], c[2]}));
    CHECK(r.acc.load(c[0])->position == 0 && r.acc.load(c[2])->position == 0 && r.acc.load(c[1])->position == 2);
    const GroupResult redone = redo_group(r.acc, group);
    CHECK(redone.changed == 2 && redone.skipped == 1 && redone.photos == (std::vector<PhotoRef>{c[0], c[2]}));
    CHECK(same_record(*r.acc.load(c[0]), just_made0) && same_record(*r.acc.load(c[2]), just_made2));   // as right after the making
    CHECK(r.acc.load(c[1])->position == 2);
    // the paste groups report their photos the same way
    Real q(2, 2);
    q.own(0, 0, 3);
    const GroupResult p = q.paste({0, 1}, 0, kAll);
    CHECK(p.changed == 1);
    CHECK(q.grid_undo().photos == std::vector<PhotoRef>{q.refs[1]} && q.grid_redo().photos == std::vector<PhotoRef>{q.refs[1]});
}

void test_journal_copy_photos(const fs::path& dir) {
    fs::create_directories(dir);
    const fs::path file = steps_file(dir);
    const PhotoRef a = photo(0);
    const std::vector<PhotoRef> three = {a, copy_of(a, 1), copy_of(a, 2)};   // the file and two copies: not "a photo twice"
    uint64_t id = 0;
    {
        LibraryJournal j(file);
        id = add_new(j, "virtual_copy", three, copy_group_x("create", 5));
    }
    const Json g = read_json(group_path(dir, id));
    CHECK(g["photos"].size() == 3 && !g["photos"][0].contains("c") && g["photos"][1]["c"] == 1 && g["photos"][2]["c"] == 2);
    {
        LibraryJournal j(file);
        CHECK(j.find(id) && j.find(id)->kind == "virtual_copy" && j.find(id)->count == 3 && j.photos_of(id) == three);
        CHECK(copy_group_op(j.find(id)->extra) == "create" && Json::parse(j.find(id)->extra)["c"] == 5);
        // the very same file and number twice is refused as before
        const uint64_t twice = add_new(j, "virtual_copy", {copy_of(a, 1), copy_of(a, 1)}, copy_group_x("remove"));
        CHECK(!LibraryJournal(file).photos_of(twice));
        // a "c" that is not a whole number >= 1
        for (const char* bad_c : {"0", "-1", "\"1\"", "1.5"}) {
            Json top = read_json(group_path(dir, id));
            top["photos"][1]["c"] = Json::parse(bad_c);
            put(group_path(dir, id), top.dump());
            CHECK(!LibraryJournal(file).photos_of(id));
        }
    }
}

void test_kind_virtual_copy(const fs::path& dir) {
    fs::create_directories(dir);
    const fs::path file = steps_file(dir);
    uint64_t id = 0;
    {
        LibraryJournal j(file);
        id = add_new(j, "virtual_copy", {copy_of(photo(0), 1)}, copy_group_x("create"));
        add_new(j, "virtual_copy", {copy_of(photo(0), 1)}, copy_group_x("remove", 7));
    }
    LibraryJournal j(file);
    CHECK(j.size() == 2 && j.find(id)->kind == "virtual_copy" && j.to_undo()->kind == "virtual_copy");
    CHECK(copy_group_op(copy_group_x("remove", 7)) == "remove" && Json::parse(copy_group_x("remove", 7))["c"] == 7);
    CHECK(copy_group_op(copy_group_x("create")) == "create" && !Json::parse(copy_group_x("create")).contains("c"));
    CHECK(copy_group_op(j.to_undo()->extra) == "remove" && copy_group_op("{}") == "" && copy_group_op("nonsense") == "" &&
          copy_group_op(R"({"op":"add"})") == "");
    CHECK(group_changes_look("virtual_copy"));
}

// carried ruling T1-R1: a collection group walks the member of the copy (member_path), not the file's
void test_collection_group_copy() {
    CollectionStore st{fs::path{}};
    const PhotoRef a = photo(0), c2 = copy_of(a, 2);
    const uint64_t col = st.create(L"C");
    st.add(col, {member_path(c2)});   // only copy 2 is in it
    LibraryGroup g;
    g.id = 1;
    g.kind = "collection";
    g.photos = {c2};
    g.count = 1;
    g.extra = collection_membership_x(col, "add");
    GroupResult u = undo_collection_group(st, g, g.photos);
    CHECK(u.changed == 1 && u.skipped == 0 && u.unchanged == 0 && st.find(col)->photos.empty());
    GroupResult re = redo_collection_group(st, g, g.photos);
    CHECK(re.changed == 1 && st.find(col)->photos == std::vector<fs::path>{member_path(c2)});   // copy 2 is back, the original is not in
    // the original and the copy both members: undoing the copy's group leaves the original
    st.add(col, {a.path});
    u = undo_collection_group(st, g, g.photos);
    CHECK(u.changed == 1 && st.find(col)->photos == std::vector<fs::path>{a.path});
    // copy 0 as before: the path
    LibraryGroup m = g;
    m.photos = {a};
    u = undo_collection_group(st, m, m.photos);
    CHECK(u.changed == 1 && st.find(col)->photos.empty());
    m.extra = collection_membership_x(col, "take");
    u = undo_collection_group(st, m, m.photos);   // a take undone puts the original back
    CHECK(u.changed == 1 && st.find(col)->photos == std::vector<fs::path>{a.path});
}

void test_size_3708(const fs::path& dir) {
    fs::create_directories(dir);
    const fs::path file = steps_file(dir);
    const auto t0 = Clock::now();
    {
        LibraryJournal j(file);
        for (int k = 0; k < 100; ++k) add_new(j, "paste", photos(3708));
        std::printf("size_3708: after 100 adds %zu groups kept (cap %zu photos)\n", j.size(), LibraryJournal::kMaxPhotos);
        CHECK(j.size() == LibraryJournal::kMaxPhotos / 3708);
    }
    size_t bytes = 0;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
        if (it->is_regular_file(ec)) bytes += size_t(it->file_size(ec));
    const size_t top = bytes_of(file).size();
    std::printf("size_3708: 100 x 3,708 photos: %zu bytes on disk, steps.json %zu bytes, %.1f s\n", bytes, top,
                std::chrono::duration<double>(Clock::now() - t0).count());
    CHECK(bytes < 12u * 1024 * 1024 && top < 20u * 1024);
}

void test_speed(const fs::path& dir) {
    // P14-R12: 3,708 photos pasted through a real EditStore, then flushed, within 15 s in debug
    fs::create_directories(dir);
    const size_t n = 3708;
    std::vector<PhotoRef> refs = photos(n);
    RenderSettings source = fresh(refs[0]);
    source.exposure_ev = 0.5;
    const auto t0 = Clock::now();
    double paste_s = 0;
    size_t changed = 0;
    {
        EditStore store(dir / L"speed_edits");
        RecordAccess acc = access_of(store);
        const GroupResult r = apply_paste(acc, refs, source, CopyMask(1), 1, fresh, Clock::now());
        changed = r.changed;
        paste_s = std::chrono::duration<double>(Clock::now() - t0).count();
        store.flush();
    }
    const double total = std::chrono::duration<double>(Clock::now() - t0).count();
    std::printf("speed: apply_paste on %zu photos %.2f s, with flush %.2f s\n", n, paste_s, total);
    // the UI thread's part (apply_paste: a record read, a step and a queued save per photo) must be quick; the write thread's
    // flush is disk and virus-scanner time (16 s, 26 s and 28 s in three runs of the same build): printed, only loosely held
    CHECK(changed == n && paste_s < 15.0 && total < 90.0);
}

// Plan 14 task 7b: the release measurements of P14-R12 and the T3 spec numbers on a 3,708-photo catalog under the build tree
// (run with the third argument "measure"; nothing is checked but that every step worked): paste (UI thread, then flush),
// grid undo and redo of the group (UI thread, then flush), Ctrl+S with an empty write queue and with 100 records queued,
// Save As (time, files, bytes), and the sizes of catalog.json, photos.json and steps.json.
void test_measure(const fs::path& dir) {
    using Ms = std::chrono::duration<double, std::milli>;
    const auto since = [](Clock::time_point t) { return Ms(Clock::now() - t).count(); };
    const auto tree = [](const fs::path& d) {
        size_t files = 0, bytes = 0;
        std::error_code ec;
        for (fs::recursive_directory_iterator it(d, ec), end; !ec && it != end; it.increment(ec))
            if (it->is_regular_file(ec)) ++files, bytes += size_t(it->file_size(ec));
        return std::pair{files, bytes};
    };
    fs::create_directories(dir);
    const size_t n = 3708;
    std::vector<PhotoRef> refs = photos(n);
    const fs::path cat_dir = dir / L"synth.otaru", copy_dir = dir / L"synth-copy.otaru";
    auto cat = Catalog::open(cat_dir, true);
    auto t = Clock::now();
    cat->add_photos(refs);
    std::printf("measure: add_photos %zu %.1f ms\n", n, since(t));
    LibraryJournal journal(cat->library_dir() / L"steps.json");
    EditStore store(cat->edits_dir());
    RecordAccess acc = access_of(store);
    RenderSettings source = fresh(refs[0]);
    source.exposure_ev = 0.5;
    const uint64_t id = journal.reserve_id();
    t = Clock::now();
    const GroupResult r = apply_paste(acc, refs, source, CopyMask(1), id, fresh, Clock::now());
    const double paste_ui = since(t);
    journal.add(id, "paste", r.photos);
    const double paste_journal = since(t) - paste_ui;
    t = Clock::now();
    store.flush();
    std::printf("measure: paste %zu changed %zu ui_ms %.1f journal_write_ms %.1f flush_ms %.1f\n", n, r.changed, paste_ui,
                paste_journal, since(t));
    // spec 6 item 76: the Auto Exposure warning's test on the UI thread, over the 3,708 record files: "any record" stops at
    // the first file; reading every record (what a scan for a step made with AE on would do) is printed beside it
    t = Clock::now();
    const bool any_record = store.any_record();
    const double any_ms = since(t);
    t = Clock::now();
    size_t read_back = 0;
    for (const PhotoRef& p : refs)
        if (acc.load(p)) ++read_back;
    std::printf("measure: any_record %d ms %.3f; load_all_records %zu ms %.1f\n", int(any_record), any_ms, read_back, since(t));
    CHECK(any_record && read_back == n);
    const LibraryGroup group = with_photos(journal, journal.to_undo());
    t = Clock::now();
    const GroupResult u = undo_group(acc, group);
    journal.moved(-1);
    const double undo_ui = since(t);
    t = Clock::now();
    store.flush();
    std::printf("measure: group_undo %zu changed %zu ui_ms %.1f flush_ms %.1f\n", n, u.changed, undo_ui, since(t));
    t = Clock::now();
    const GroupResult d = redo_group(acc, with_photos(journal, journal.to_redo()));
    journal.moved(+1);
    const double redo_ui = since(t);
    t = Clock::now();
    store.flush();
    std::printf("measure: group_redo %zu changed %zu ui_ms %.1f flush_ms %.1f\n", n, d.changed, redo_ui, since(t));
    // Ctrl+S: MainWindow::save_catalog is flush_records = (the open record) + EditStore::flush
    t = Clock::now();
    store.flush();
    std::printf("measure: ctrl_s_empty_queue_ms %.2f\n", since(t));
    for (size_t i = 0; i < 100; ++i) {
        std::optional<PhotoRecord> rec = acc.load(refs[i]);
        if (!rec) continue;
        acc.save(std::move(*rec));
    }
    t = Clock::now();
    store.flush();
    std::printf("measure: ctrl_s_100_queued_ms %.1f\n", since(t));
    std::error_code ec;
    const auto size_of = [&](const fs::path& f) { return size_t(fs::file_size(f, ec)); };
    std::printf("measure: bytes catalog.json %zu photos.json %zu steps.json %zu\n", size_of(cat_dir / L"catalog.json"),
                size_of(cat_dir / L"library" / L"photos.json"), size_of(cat_dir / L"library" / L"steps.json"));
    t = Clock::now();
    cat->save_as(copy_dir);
    const double save_as_ms = since(t);
    const auto [files, bytes] = tree(copy_dir);
    const auto [sfiles, sbytes] = tree(cat_dir);
    std::printf("measure: save_as_ms %.1f copied files %zu bytes %zu (source files %zu bytes %zu)\n", save_as_ms, files, bytes,
                sfiles, sbytes);
    CHECK(r.changed == n && u.changed == n && d.changed == n);
    store.flush();
}

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    const QStringList args = QCoreApplication::arguments();
    if (args.size() < 2) {
        std::fprintf(stderr, "usage: test_app_library_steps <scratch folder under the build tree>\n");
        return 2;
    }
    const fs::path t = normal_path(fs::path(args[1].toStdWString())), root = build_root();
    CHECK(data_dir_refusal(t, root, {}).empty());   // ours to clean
    if (!data_dir_refusal(t, root, {}).empty()) return 1;
    std::error_code ec;
    fs::remove_all(t, ec);   // a run that stopped half-way; t is a folder of this test under the build tree
    fs::create_directories(t);

    if (args.size() > 3 && args[3] == "measure") {
        test_measure(t / L"measure");
        fs::remove_all(t, ec);
        return check_result();
    }
    test_skips();
    test_redo_dropped();
    test_unchanged();
    test_reset_unchanged();
    test_fold_cap();
    test_paste_constrain_sizes();
    test_paste_as_shot();
    test_skips_meta();
    test_same_value();
    test_settings_then_meta();
    test_fold_cap_meta();
    test_paste_keeps_meta();
    test_crash_orders();
    test_unreadable();
    test_journal(t / L"journal");
    test_reopen(t / L"reopen");
    test_v2_layout(t / L"v2_layout");
    test_v1_journal(t / L"v1_journal");
    test_v3_newer(t / L"v3_newer");
    test_group_file_missing(t / L"group_file_missing");
    test_crash_orders_v2(t / L"crash_orders_v2");
    test_size_3708(t / L"size_3708");
    test_id_reserved(t / L"id_reserved");
    test_orphans(t / L"orphans");
    test_x_roundtrip(t / L"x_roundtrip");
    test_journal_data(t / L"journal_data");
    test_walk_metadata();
    test_walk_skips_changed();
    test_walk_noop_entry();
    test_walk_bad_data();
    test_walk_read_only(t / L"walk_read_only");
    test_metadata_x();
    test_vcopy_apply();
    test_vcopy_number_never_reused();
    test_vcopy_group_undo_redo();
    test_journal_copy_photos(t / L"journal_copy_photos");
    test_kind_virtual_copy(t / L"kind_virtual_copy");
    test_collection_group_copy();
    test_speed(t / L"speed");
    test_meta_store(t / L"meta_store");
    // 400 meta seeds in the default tier (about 5 min debug); app_library_steps_full (LABELS slow) runs 2,000 (controller ruling T5-R1)
    test_model_random_meta(args.size() > 3 ? args[3].toULongLong() : args.size() > 2 ? args[2].toULongLong() : 400);
    test_model_random(args.size() > 2 ? args[2].toULongLong() : 2000);   // the second argument only for timing runs

    fs::remove_all(t, ec);
    return check_result();
}
