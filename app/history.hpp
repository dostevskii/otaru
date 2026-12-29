#pragma once
// Undo/redo model of one photo (plan 7 task 2, P7-R10). Pure: no Qt, no clock (the caller passes the time).
// Whole-settings snapshots, so an undone setting is bit-identical to what it was.
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

#include "app/photo_meta.hpp"
#include "engine/settings.hpp"

namespace otaru::app {

struct HistoryStep {
    std::string control;        // the control id that changed ("exposure_ev", "film", "wb_preset", ...): M7b makes the
                                // label ("Exposure +0.30") from it and `settings`
    RenderSettings settings;    // the settings after this step
    bool nudge = false;         // a key nudge (merges, see commit)
    std::chrono::steady_clock::time_point at{};   // when it was committed or last merged
    uint64_t lib = 0;           // plan 14 (P14-R4): the library step (a paste to several photos) this step belongs to; 0 = an ordinary step
    PhotoMeta meta{};           // plan 14b (P14b-R9): the photo's info after this step; commit() carries the previous one
};

class History {
public:
    static constexpr size_t kMaxSteps = 1000;
    static constexpr std::chrono::milliseconds kNudgeMerge{500};

    explicit History(const RenderSettings& start = {});
    void reset(const RenderSettings& start, const PhotoMeta& meta = {});   // a photo opened: no steps, current() == start, meta() == meta
    // A saved history comes back (plan 9 P9-R11): start(), the steps, position() and folded() as given. The steps'
    // `at` is not looked at: no commit merges into a restored step. std::invalid_argument when position > steps.size()
    // or steps.size() > kMaxSteps; nothing changes then.
    void restore(const RenderSettings& start, std::deque<HistoryStep> steps, size_t position, bool folded,
                 const PhotoMeta& start_meta = {});

    // false (nothing recorded) when s == current(). Else the redo steps are dropped, then: a nudge merges into the last
    // step when the previous History event was a commit (never right after undo, redo, jump or a merge that cancelled
    // its step), that step is a nudge of the same control and now - its `at` <= kNudgeMerge (the step takes s and
    // now; it is removed when s equals the settings before it); otherwise a new step. Past kMaxSteps the oldest step
    // folds into start(). P14-R4: a step with lib != 0 never merges into the one before it, and a nudge never merges
    // into a step with lib != 0; lib 0 is as before.
    bool commit(const RenderSettings& s, std::string_view control, std::chrono::steady_clock::time_point now,
                bool nudge = false, uint64_t lib = 0);

    // P14b-R9: a step that changes only the photo's info: settings = current() exactly (no auto_exposure or ae_ev stamped),
    // meta = m, nudge = false. false (nothing recorded) when m == meta(). Redo steps dropped, the 1,000 fold as in commit();
    // never merges into the step before, and no nudge merges into it.
    bool commit_meta(const PhotoMeta& m, std::string_view control, std::chrono::steady_clock::time_point now, uint64_t lib = 0);

    std::optional<RenderSettings> undo();   // the settings before the current step; nullopt at position 0
    std::optional<RenderSettings> redo();   // nullopt when nothing is undone
    bool can_undo() const { return pos_ > 0; }
    bool can_redo() const { return pos_ < steps_.size(); }
    const RenderSettings& current() const { return pos_ == 0 ? start_ : steps_[pos_ - 1].settings; }
    const RenderSettings& start() const { return start_; }   // before the oldest step kept
    const PhotoMeta& meta() const { return pos_ == 0 ? start_meta_ : steps_[pos_ - 1].meta; }   // the info at position()
    const PhotoMeta& start_meta() const { return start_meta_; }                                // the info at position 0
    size_t steps() const { return steps_.size(); }           // steps kept, <= kMaxSteps
    size_t position() const { return pos_; }                 // steps applied: 0 = start(), steps() = all
    const HistoryStep& step(size_t i) const { return steps_.at(i); }   // oldest first
    const RenderSettings& jump(size_t position);             // M7b's History panel; std::out_of_range when > steps()
    bool folded() const { return folded_; }   // a step folded into start() since the last reset (past kMaxSteps)
    // P11-R7: f on start() (when from_start) and on every step from index `first` (step(first)) on; position, folded
    // and the steps' count kept; a step left equal to the one before it stays (no step is removed). std::out_of_range
    // when first > steps(); nothing changes then.
    void amend(bool from_start, size_t first, const std::function<void(RenderSettings&)>& f);

private:
    void push(HistoryStep step);   // appends, folds the oldest into start_ and start_meta_ past kMaxSteps

    RenderSettings start_;
    PhotoMeta start_meta_;
    std::deque<HistoryStep> steps_;
    size_t pos_ = 0;
    bool mergeable_ = false;   // the previous event was a commit that left a step: false after undo, redo, jump, reset, or a merge that cancelled its step
    bool folded_ = false;
};

}  // namespace otaru::app
