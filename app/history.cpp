#include "app/history.hpp"

#include <stdexcept>
#include <utility>

namespace otaru::app {

History::History(const RenderSettings& start) : start_(start) {}

void History::reset(const RenderSettings& start, const PhotoMeta& meta) {
    start_ = start;
    start_meta_ = meta;
    steps_.clear();
    pos_ = 0;
    mergeable_ = false;
    folded_ = false;
}

void History::restore(const RenderSettings& start, std::deque<HistoryStep> steps, size_t position, bool folded,
                      const PhotoMeta& start_meta) {
    if (steps.size() > kMaxSteps) throw std::invalid_argument("History::restore: more than kMaxSteps steps");
    if (position > steps.size()) throw std::invalid_argument("History::restore: position past the last step");
    start_ = start;
    start_meta_ = start_meta;
    steps_ = std::move(steps);
    pos_ = position;
    mergeable_ = false;   // never a merge into a restored step
    folded_ = folded;
}

bool History::commit(const RenderSettings& s, std::string_view control, std::chrono::steady_clock::time_point now,
                     bool nudge, uint64_t lib) {
    if (s == current()) return false;
    steps_.resize(pos_);   // drop the redo steps (HistoryStep is default-constructible)

    if (nudge && lib == 0 && mergeable_ && pos_ > 0) {
        HistoryStep& last = steps_[pos_ - 1];
        if (last.lib == 0 && last.nudge && last.control == control && now - last.at <= kNudgeMerge) {
            const RenderSettings& before = pos_ > 1 ? steps_[pos_ - 2].settings : start_;
            if (s == before) {
                steps_.pop_back();
                --pos_;
                mergeable_ = false;
            } else {
                last.settings = s;
                last.at = now;
            }
            return true;
        }
    }

    const PhotoMeta m = meta();
    push({std::string(control), s, nudge, now, lib, m});
    mergeable_ = true;
    return true;
}

bool History::commit_meta(const PhotoMeta& m, std::string_view control, std::chrono::steady_clock::time_point now,
                          uint64_t lib) {
    if (m == meta()) return false;
    steps_.resize(pos_);
    const RenderSettings same = current();
    push({std::string(control), same, false, now, lib, m});
    mergeable_ = false;
    return true;
}

void History::push(HistoryStep step) {
    steps_.push_back(std::move(step));
    ++pos_;
    if (steps_.size() > kMaxSteps) {
        start_ = std::move(steps_.front().settings);
        start_meta_ = steps_.front().meta;
        steps_.pop_front();
        --pos_;
        folded_ = true;
    }
}

std::optional<RenderSettings> History::undo() {
    if (pos_ == 0) return std::nullopt;
    --pos_;
    mergeable_ = false;
    return current();
}

std::optional<RenderSettings> History::redo() {
    if (pos_ == steps_.size()) return std::nullopt;
    ++pos_;
    mergeable_ = false;
    return current();
}

const RenderSettings& History::jump(size_t position) {
    if (position > steps_.size()) throw std::out_of_range("History::jump");
    pos_ = position;
    mergeable_ = false;
    return current();
}

void History::amend(bool from_start, size_t first, const std::function<void(RenderSettings&)>& f) {
    if (first > steps_.size()) throw std::out_of_range("History::amend");
    if (from_start) f(start_);
    for (size_t i = first; i < steps_.size(); ++i) f(steps_[i].settings);
}

}  // namespace otaru::app
