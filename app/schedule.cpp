#include "app/schedule.hpp"

#include <algorithm>
#include <cmath>

#include "display/canvas.hpp"
#include "engine/downscale.hpp"

namespace otaru::app {

int preview_long_side(int img_w, int img_h, int canvas_w, int canvas_h, int inset_px) {
    const int full = std::max(img_w, img_h);
    const int fitted = int(std::lround(full / display::fit_view(img_w, img_h, canvas_w, canvas_h, inset_px).scale));
    return std::min(full, std::max(kPreviewMinLongSide, fitted));
}

void Schedule::post(Job job, std::chrono::steady_clock::time_point now) {
    // P14b-R3: has a generation (a Lut and a Batch have none)
    const auto open_photo = [](const Job& j) { return j.kind == JobKind::Lut || j.kind == JobKind::Batch ? false : j.kind != JobKind::Thumb || !j.photo; };
    if (open_photo(job) && job.generation < newest_) return;
    if ((job.kind == JobKind::Preview || job.kind == JobKind::Load) && job.generation > newest_) {
        newest_ = job.generation;
        for (auto* slot : {&load_, &preview_, &drag_, &release_, &view_, &card_, &thumb_, &snap_})
            if (*slot && open_photo(**slot) && (*slot)->generation < newest_) slot->reset();
        std::erase_if(exports_, [&](const Job& j) { return j.generation < newest_; });
    }
    switch (job.kind) {
        case JobKind::Preview: preview_ = std::move(job); break;
        case JobKind::Load: load_ = std::move(job); break;
        case JobKind::Drag:
            release_.reset();
            drag_ = std::move(job);
            break;
        case JobKind::Release:
            release_due_ = now + kReleaseDelay;
            release_ = std::move(job);
            break;
        case JobKind::View: view_ = std::move(job); break;
        case JobKind::Export: exports_.push_back(std::move(job)); break;
        case JobKind::Card: card_ = std::move(job); break;
        case JobKind::Thumb: thumb_ = std::move(job); break;
        case JobKind::Lut: luts_.push_back(std::move(job)); break;
        case JobKind::Snap: snap_ = std::move(job); break;   // plan 22 (R95-2)
        case JobKind::Batch: batches_.push_back(std::move(job)); break;   // plan 31 (R8)
    }
}

std::optional<Job> Schedule::next(std::chrono::steady_clock::time_point now, bool batches) {
    const auto take = [](std::optional<Job>& slot) {
        std::optional<Job> j = std::move(slot);
        slot.reset();
        return j;
    };
    const auto front = [](std::deque<Job>& q) {
        Job j = std::move(q.front());
        q.pop_front();
        return j;
    };
    const bool due = release_ && now >= release_due_;
    if (preview_ || load_ || !exports_.empty() || drag_ || due || view_) {   // the hand's: a run stays away for kBatchQuiet (plan 31 R8)
        quiet_ = now + kBatchQuiet;
        if (preview_) return take(preview_);   // P9-R13: the camera's picture first, then the film render
        if (load_) return take(load_);
        if (!exports_.empty()) return front(exports_);
        if (drag_) return take(drag_);
        if (due) return take(release_);
        return take(view_);
    }
    if (!luts_.empty()) return front(luts_);   // plan 15 task 3: after the drag-time jobs, before the cards
    if (card_) return take(card_);   // P11-R11
    if (thumb_) return take(thumb_);   // P14b-R3
    if (snap_) return take(snap_);     // plan 22 (R95-2)
    if (batches && !batches_.empty() && !release_ && now >= quiet_) return front(batches_);   // plan 31 (R8): last of all
    return std::nullopt;
}

std::optional<std::chrono::steady_clock::time_point> Schedule::wake_time() const {
    if (release_) return release_due_;
    if (!batches_.empty()) return quiet_;
    return std::nullopt;
}

}  // namespace otaru::app
