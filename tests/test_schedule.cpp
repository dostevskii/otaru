// app_schedule / app_preview_size: the GPU thread's job list (P6-R5, research D5.1) on a fake clock, and the
// drag-time preview size (P6-R4). Pure: no window, no GPU.
#include <chrono>
#include <memory>
#include <optional>
#include <string>

#include "app/schedule.hpp"
#include "tests/check.hpp"

using namespace otaru::app;
using namespace std::chrono_literals;

namespace {

const std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::time_point{} + 1000s;

Job job(JobKind kind, uint64_t generation, double ev = 0) {
    Job j;
    j.kind = kind;
    j.generation = generation;
    j.settings.exposure_ev = ev;
    return j;
}

bool is(const std::optional<Job>& j, JobKind kind, uint64_t generation, double ev = 0) {
    return j && j->kind == kind && j->generation == generation && j->settings.exposure_ev == ev;
}

void test_schedule() {
    {   // three drags in a row: only the last comes out
        Schedule s;
        s.post(job(JobKind::Drag, 1, 1), t0);
        s.post(job(JobKind::Drag, 1, 2), t0 + 1ms);
        s.post(job(JobKind::Drag, 1, 3), t0 + 2ms);
        CHECK(is(s.next(t0 + 3ms), JobKind::Drag, 1, 3));
        CHECK(!s.next(t0 + 1s));
    }
    {   // a drag 100 ms after a release: the release never comes out
        Schedule s;
        s.post(job(JobKind::Release, 1, 1), t0);
        s.post(job(JobKind::Drag, 1, 2), t0 + 100ms);
        CHECK(is(s.next(t0 + 100ms), JobKind::Drag, 1, 2));
        CHECK(!s.wake_time());
        CHECK(!s.next(t0 + 1s));
    }
    {   // a release alone waits 150 ms; wake_time() says when
        Schedule s;
        s.post(job(JobKind::Release, 1, 1), t0);
        CHECK(!s.next(t0));
        CHECK(!s.next(t0 + 149ms));
        CHECK(s.wake_time() == std::optional(t0 + 150ms));
        CHECK(is(s.next(t0 + 150ms), JobKind::Release, 1, 1));
        CHECK(!s.wake_time());
        CHECK(!s.next(t0 + 1s));
    }
    {   // Preview (generation 2) clears generation 1; older jobs posted later are dropped; P9-R13: a Preview and the
        // Load of its generation both come out, the Preview first; a newer generation clears the older one
        Schedule s;
        s.post(job(JobKind::Load, 1), t0);
        s.post(job(JobKind::Drag, 1), t0);
        s.post(job(JobKind::Release, 1), t0);
        s.post(job(JobKind::Export, 1), t0);
        s.post(job(JobKind::Preview, 2), t0);
        CHECK(is(s.next(t0 + 1s), JobKind::Preview, 2));
        CHECK(!s.next(t0 + 1s));
        s.post(job(JobKind::Drag, 1), t0 + 1s);
        s.post(job(JobKind::Load, 1), t0 + 1s);
        CHECK(!s.next(t0 + 2s));
        s.post(job(JobKind::Preview, 2), t0 + 2s);
        s.post(job(JobKind::Load, 2), t0 + 2s);
        CHECK(is(s.next(t0 + 2s), JobKind::Preview, 2));
        CHECK(is(s.next(t0 + 2s), JobKind::Load, 2));
        CHECK(!s.next(t0 + 2s));
        s.post(job(JobKind::Preview, 3), t0 + 3s);
        s.post(job(JobKind::Load, 4), t0 + 3s);
        CHECK(is(s.next(t0 + 3s), JobKind::Load, 4));
        CHECK(!s.next(t0 + 3s));
    }
    {   // Export: not replaced by a later Drag or Export, keeps the settings it was posted with
        Schedule s;
        s.post(job(JobKind::Export, 1, 1), t0);
        s.post(job(JobKind::Drag, 1, 2), t0);
        s.post(job(JobKind::Export, 1, 3), t0);
        CHECK(is(s.next(t0), JobKind::Export, 1, 1));
        CHECK(is(s.next(t0), JobKind::Export, 1, 3));
        CHECK(is(s.next(t0), JobKind::Drag, 1, 2));
        CHECK(!s.next(t0 + 1s));
    }
    {   // all ready at once: Preview, Load, Export, Drag, Release, View (P9-R13, F15), Card (P11-R11)
        Schedule s;
        s.post(job(JobKind::Card, 1), t0);
        s.post(job(JobKind::View, 1), t0);
        s.post(job(JobKind::Drag, 1), t0);
        s.post(job(JobKind::Release, 1), t0);
        s.post(job(JobKind::Export, 1), t0);
        s.post(job(JobKind::Load, 1), t0);
        s.post(job(JobKind::Preview, 1), t0);
        const auto t = t0 + 150ms;
        CHECK(is(s.next(t), JobKind::Preview, 1));
        CHECK(is(s.next(t), JobKind::Load, 1));
        CHECK(is(s.next(t), JobKind::Export, 1));
        CHECK(is(s.next(t), JobKind::Drag, 1));
        CHECK(is(s.next(t), JobKind::Release, 1));
        CHECK(is(s.next(t), JobKind::View, 1));
        CHECK(is(s.next(t), JobKind::Card, 1));
        CHECK(!s.next(t));
    }
    {   // P11-R11: Card after every other ready job, one slot (a second Card replaces the first)
        Schedule s;
        s.post(job(JobKind::Card, 1, 1), t0);
        s.post(job(JobKind::View, 1), t0);
        s.post(job(JobKind::Drag, 1, 2), t0);
        s.post(job(JobKind::Card, 1, 3), t0);
        CHECK(is(s.next(t0), JobKind::Drag, 1, 2));
        CHECK(is(s.next(t0), JobKind::View, 1));
        CHECK(is(s.next(t0), JobKind::Card, 1, 3));
        CHECK(!s.next(t0 + 1s));
        // a waiting Release is not ready: the Card runs, the Release when due
        s.post(job(JobKind::Release, 1, 4), t0 + 1s);
        s.post(job(JobKind::Card, 1, 5), t0 + 1s);
        CHECK(is(s.next(t0 + 1s), JobKind::Card, 1, 5));
        CHECK(is(s.next(t0 + 2s), JobKind::Release, 1, 4));
        // a Load of a newer generation drops the Card; a Card of the older one posted later is dropped too
        s.post(job(JobKind::Card, 1, 6), t0 + 2s);
        s.post(job(JobKind::Load, 2), t0 + 2s);
        CHECK(is(s.next(t0 + 2s), JobKind::Load, 2));
        CHECK(!s.next(t0 + 2s));
        s.post(job(JobKind::Card, 1, 7), t0 + 2s);
        CHECK(!s.next(t0 + 3s));
        // a Preview of a newer generation drops it as well
        s.post(job(JobKind::Card, 2, 8), t0 + 3s);
        s.post(job(JobKind::Preview, 3), t0 + 3s);
        CHECK(is(s.next(t0 + 3s), JobKind::Preview, 3));
        CHECK(!s.next(t0 + 3s));
    }
    {   // P14b-R3: Thumb after every other ready job, Card included; one slot (a new Thumb replaces the old)
        Schedule s;
        s.post(job(JobKind::Thumb, 1, 1), t0);
        s.post(job(JobKind::Card, 1), t0);
        s.post(job(JobKind::View, 1), t0);
        s.post(job(JobKind::Drag, 1, 2), t0);
        s.post(job(JobKind::Thumb, 1, 3), t0);
        CHECK(is(s.next(t0), JobKind::Drag, 1, 2));
        CHECK(is(s.next(t0), JobKind::View, 1));
        CHECK(is(s.next(t0), JobKind::Card, 1));
        CHECK(is(s.next(t0), JobKind::Thumb, 1, 3));
        CHECK(!s.next(t0 + 1s));
        // a waiting Release is not ready (as for Card): the Thumb runs, the Release when due
        s.post(job(JobKind::Release, 1, 4), t0 + 1s);
        s.post(job(JobKind::Thumb, 1, 5), t0 + 1s);
        CHECK(is(s.next(t0 + 1s), JobKind::Thumb, 1, 5));
        CHECK(is(s.next(t0 + 2s), JobKind::Release, 1, 4));
        // a Load of a newer generation drops a Thumb of the open photo's old generation; one posted later is dropped too
        s.post(job(JobKind::Thumb, 1, 6), t0 + 2s);
        s.post(job(JobKind::Load, 2), t0 + 2s);
        CHECK(is(s.next(t0 + 2s), JobKind::Load, 2));
        CHECK(!s.next(t0 + 2s));
        s.post(job(JobKind::Thumb, 1, 7), t0 + 2s);
        CHECK(!s.next(t0 + 3s));
        // a Thumb with photo set has no generation: kept across a Load, and accepted after it
        Job other = job(JobKind::Thumb, 0, 8);
        other.photo = std::make_shared<const LoadedPhoto>();
        s.post(other, t0 + 3s);
        s.post(job(JobKind::Load, 3), t0 + 3s);
        CHECK(is(s.next(t0 + 3s), JobKind::Load, 3));
        CHECK(is(s.next(t0 + 3s), JobKind::Thumb, 0, 8));
        s.post(other, t0 + 4s);
        CHECK(is(s.next(t0 + 4s), JobKind::Thumb, 0, 8));
        CHECK(!s.next(t0 + 4s));
        // a Preview of a newer generation drops the open photo's Thumb as well
        s.post(job(JobKind::Thumb, 3, 9), t0 + 4s);
        s.post(job(JobKind::Preview, 4), t0 + 4s);
        CHECK(is(s.next(t0 + 4s), JobKind::Preview, 4));
        CHECK(!s.next(t0 + 4s));
    }
    {   // plan 15 task 3: Lut after View, before Card and Thumb; never replaced (a second queues); no generation
        Schedule s;
        s.post(job(JobKind::Thumb, 1, 1), t0);
        s.post(job(JobKind::Card, 1), t0);
        s.post(job(JobKind::Lut, 0, 2), t0);
        s.post(job(JobKind::Lut, 0, 3), t0);
        s.post(job(JobKind::View, 1), t0);
        s.post(job(JobKind::Drag, 1, 4), t0);
        CHECK(is(s.next(t0), JobKind::Drag, 1, 4));
        CHECK(is(s.next(t0), JobKind::View, 1));
        CHECK(is(s.next(t0), JobKind::Lut, 0, 2));   // the first posted first
        CHECK(is(s.next(t0), JobKind::Lut, 0, 3));   // the second was not replaced by it
        CHECK(is(s.next(t0), JobKind::Card, 1));
        CHECK(is(s.next(t0), JobKind::Thumb, 1, 1));
        CHECK(!s.next(t0 + 1s));
        // with only a Lut, next() returns it
        s.post(job(JobKind::Lut, 0, 5), t0 + 1s);
        CHECK(is(s.next(t0 + 1s), JobKind::Lut, 0, 5));
        CHECK(!s.next(t0 + 1s));
        // a waiting Release is not ready: the Lut runs first, the Release when due
        s.post(job(JobKind::Release, 1, 6), t0 + 1s);
        s.post(job(JobKind::Lut, 0, 7), t0 + 1s);
        CHECK(is(s.next(t0 + 1s), JobKind::Lut, 0, 7));
        CHECK(is(s.next(t0 + 2s), JobKind::Release, 1, 6));
        // a newer photo neither drops a pending Lut nor refuses one posted after it (generation 0 < newest)
        s.post(job(JobKind::Lut, 0, 8), t0 + 2s);
        s.post(job(JobKind::Load, 5), t0 + 2s);
        s.post(job(JobKind::Lut, 0, 9), t0 + 2s);
        CHECK(is(s.next(t0 + 2s), JobKind::Load, 5));
        CHECK(is(s.next(t0 + 2s), JobKind::Lut, 0, 8));
        CHECK(is(s.next(t0 + 2s), JobKind::Lut, 0, 9));
        CHECK(!s.next(t0 + 2s));
    }
    {   // plan 22 (R95-2): Snap only when nothing else is ready, Thumb included; one slot; dropped for a newer photo as a Drag is
        Schedule s;
        s.post(job(JobKind::Snap, 1, 1), t0);
        s.post(job(JobKind::Thumb, 1), t0);
        s.post(job(JobKind::Card, 1), t0);
        s.post(job(JobKind::Lut, 0), t0);
        s.post(job(JobKind::View, 1), t0);
        s.post(job(JobKind::Release, 1), t0);
        s.post(job(JobKind::Export, 1), t0);
        s.post(job(JobKind::Snap, 1, 2), t0);   // replaces the first
        const auto t = t0 + 150ms;
        CHECK(is(s.next(t), JobKind::Export, 1));
        CHECK(is(s.next(t), JobKind::Release, 1));
        CHECK(is(s.next(t), JobKind::View, 1));
        CHECK(is(s.next(t), JobKind::Lut, 0));
        CHECK(is(s.next(t), JobKind::Card, 1));
        CHECK(is(s.next(t), JobKind::Thumb, 1));
        CHECK(is(s.next(t), JobKind::Snap, 1, 2));
        CHECK(!s.next(t + 1s));
        // a Drag, a Preview or a Load ready goes first
        for (const JobKind k : {JobKind::Drag, JobKind::Load, JobKind::Preview}) {
            s.post(job(JobKind::Snap, 1, 3), t + 1s);
            s.post(job(k, 1), t + 1s);
            CHECK(is(s.next(t + 1s), k, 1));
            CHECK(is(s.next(t + 1s), JobKind::Snap, 1, 3));
            CHECK(!s.next(t + 1s));
        }
        // a waiting Release is not ready: the Snap runs, the Release when due
        s.post(job(JobKind::Release, 1, 4), t + 2s);
        s.post(job(JobKind::Snap, 1, 5), t + 2s);
        CHECK(is(s.next(t + 2s), JobKind::Snap, 1, 5));
        CHECK(is(s.next(t + 3s), JobKind::Release, 1, 4));
        // a Load of a newer generation drops the Snap of the older one; one of the older posted later is dropped too
        s.post(job(JobKind::Snap, 1, 6), t + 3s);
        s.post(job(JobKind::Load, 2), t + 3s);
        CHECK(is(s.next(t + 3s), JobKind::Load, 2));
        CHECK(!s.next(t + 3s));
        s.post(job(JobKind::Snap, 1, 7), t + 3s);
        CHECK(!s.next(t + 4s));
        // a Preview of a newer generation drops it as well
        s.post(job(JobKind::Snap, 2, 8), t + 4s);
        s.post(job(JobKind::Preview, 3), t + 4s);
        CHECK(is(s.next(t + 4s), JobKind::Preview, 3));
        CHECK(!s.next(t + 4s));
    }
    {   // View replaces View
        Schedule s;
        Job a = job(JobKind::View, 1), b = job(JobKind::View, 1);
        b.view.minimised = true;
        s.post(a, t0);
        s.post(b, t0);
        const auto j = s.next(t0);
        CHECK(is(j, JobKind::View, 1) && j->view.minimised);
        CHECK(!s.next(t0));
    }
}

// Plan 31 task 2 (R8): a run's photos are last in line and wait until the hand has been still for kBatchQuiet
void test_batch() {
    const auto is_batch = [](const std::optional<Job>& j, double ev) { return is(j, JobKind::Batch, 0, ev); };
    {   // batch_last: after every other kind, in the order they were posted
        Schedule s;
        s.post(job(JobKind::Batch, 0, 1), t0);
        s.post(job(JobKind::Batch, 0, 2), t0);
        for (const JobKind k : {JobKind::Snap, JobKind::Thumb, JobKind::Card, JobKind::Lut, JobKind::View, JobKind::Export, JobKind::Load, JobKind::Preview, JobKind::Drag})
            s.post(job(k, 1), t0);
        for (const JobKind k : {JobKind::Preview, JobKind::Load, JobKind::Export, JobKind::Drag, JobKind::View, JobKind::Lut, JobKind::Card, JobKind::Thumb, JobKind::Snap})
            CHECK(is(s.next(t0), k, 1));
        CHECK(!s.next(t0));
        CHECK(is_batch(s.next(t0 + 500ms), 1));
        CHECK(is_batch(s.next(t0 + 500ms), 2));   // one after another, no wait between them
        CHECK(!s.next(t0 + 10s) && !s.wake_time());
    }
    // batch_waits_for_quiet: 500 ms after each kind that is the hand's; wake_time() says when, so the thread sleeps until then
    for (const JobKind k : {JobKind::Preview, JobKind::Load, JobKind::Drag, JobKind::View, JobKind::Export}) {
        Schedule s;
        s.post(job(JobKind::Batch, 0, 1), t0);
        s.post(job(k, 1), t0);
        CHECK(is(s.next(t0), k, 1));
        CHECK(!s.next(t0) && !s.next(t0 + 499ms));
        CHECK(s.wake_time() == std::optional(t0 + kBatchQuiet));
        CHECK(is_batch(s.next(t0 + 500ms), 1));
        CHECK(!s.wake_time());
    }
    {   // a waiting Release holds it, however long it is due; the quiet time starts again when the Release is taken
        Schedule s;
        s.post(job(JobKind::Batch, 0, 1), t0);
        s.post(job(JobKind::Release, 1), t0);
        CHECK(!s.next(t0 + 100ms));
        CHECK(s.wake_time() == std::optional(t0 + kReleaseDelay) && s.release_waiting());
        CHECK(is(s.next(t0 + 2s), JobKind::Release, 1));
        CHECK(!s.release_waiting());
        CHECK(!s.next(t0 + 2s + 499ms));
        CHECK(s.wake_time() == std::optional(t0 + 2s + kBatchQuiet));
        CHECK(is_batch(s.next(t0 + 2s + 500ms), 1));
    }
    {   // nothing before it: at once; held back by the caller (a pixel request, the warm-up): not taken, still there
        Schedule s;
        s.post(job(JobKind::Batch, 0, 1), t0);
        CHECK(!s.next(t0, false));
        CHECK(is_batch(s.next(t0), 1));
    }
    {   // batch_survives_open: a new photo drops the Export of the old one, not the run's photos; one posted later (no generation) stays too
        Schedule s;
        s.post(job(JobKind::Load, 1), t0);
        CHECK(is(s.next(t0), JobKind::Load, 1));
        s.post(job(JobKind::Batch, 0, 1), t0);
        s.post(job(JobKind::Export, 1), t0);
        s.post(job(JobKind::Load, 2), t0);
        s.post(job(JobKind::Batch, 0, 2), t0);
        CHECK(is(s.next(t0), JobKind::Load, 2));
        CHECK(!s.next(t0));
        CHECK(is_batch(s.next(t0 + 1s), 1));
        CHECK(is_batch(s.next(t0 + 1s), 2));
    }
    {   // batch_dropped: taken out unrun, the other jobs stay
        Schedule s;
        s.post(job(JobKind::Batch, 0, 1), t0);
        s.post(job(JobKind::Batch, 0, 2), t0);
        s.post(job(JobKind::Card, 1), t0);
        CHECK_EQ(int(s.take_batches().size()), 2);
        CHECK(is(s.next(t0), JobKind::Card, 1));
        CHECK(!s.next(t0 + 10s) && !s.wake_time());
        s.post(job(JobKind::Batch, 0, 3), t0);   // a new run
        CHECK(is_batch(s.next(t0), 3));
    }
    {   // touch_holds_batch_alone: the hand's move starts the quiet time again, an older one changes nothing; no other job waits for it
        Schedule s;
        s.touched(t0);
        CHECK(!s.wake_time());
        s.post(job(JobKind::Batch, 0, 1), t0);
        CHECK(!s.next(t0 + 499ms) && s.wake_time() == std::optional(t0 + kBatchQuiet));
        s.touched(t0 + 400ms);
        s.touched(t0 + 100ms);
        CHECK(!s.next(t0 + 899ms) && s.wake_time() == std::optional(t0 + 400ms + kBatchQuiet));
        for (const JobKind k : {JobKind::Snap, JobKind::Thumb, JobKind::Card, JobKind::Lut}) {
            s.post(job(k, 1), t0 + 450ms);
            CHECK(is(s.next(t0 + 450ms), k, 1));
        }
        s.post(job(JobKind::Release, 1), t0 + 400ms);
        CHECK(s.wake_time() == std::optional(t0 + 400ms + kReleaseDelay));
        CHECK(is(s.next(t0 + 400ms + kReleaseDelay), JobKind::Release, 1));
        for (const JobKind k : {JobKind::Preview, JobKind::Load, JobKind::Export, JobKind::Drag, JobKind::View}) {
            s.touched(t0 + 2s);
            s.post(job(k, 1), t0 + 2s);
            CHECK(is(s.next(t0 + 2s), k, 1));
        }
        CHECK(!s.next(t0 + 2s + 499ms) && is_batch(s.next(t0 + 2s + 500ms), 1));
    }
    {   // thumb_does_not_hold: what runs on its own while nothing is touched does not start the quiet time again
        Schedule s;
        s.post(job(JobKind::Drag, 1), t0);
        CHECK(is(s.next(t0), JobKind::Drag, 1));
        s.post(job(JobKind::Batch, 0, 1), t0);
        for (const JobKind k : {JobKind::Card, JobKind::Thumb, JobKind::Snap, JobKind::Lut}) {
            s.post(job(k, 1), t0 + 400ms);
            CHECK(is(s.next(t0 + 400ms), k, 1));
        }
        CHECK(!s.next(t0 + 499ms));
        CHECK(is_batch(s.next(t0 + 500ms), 1));
    }
}

void test_preview_size() {
    CHECK_EQ(preview_long_side(4256, 2848, 3300, 2054), 3069);   // landscape: the fitted long side
    CHECK_EQ(preview_long_side(2848, 4256, 3300, 2054), 3000);   // portrait: fitted 2054 < 3000
    CHECK_EQ(preview_long_side(4256, 2848, 800, 600), 3000);     // small canvas
    CHECK_EQ(preview_long_side(2000, 1500, 3300, 2054), 2000);   // small photo: its own size
    CHECK_EQ(preview_long_side(4256, 2848, 0, 0), 3000);         // minimised canvas
    // P8-R4: the fit inset on every side. 3300 x 2054 less 2 x 20 is 3260 x 2014: the height decides, 3009.7 long.
    CHECK_EQ(preview_long_side(4256, 2848, 3300, 2054, 20), 3010);
    CHECK_EQ(preview_long_side(4256, 2848, 3300, 2054, 0), 3069);
    CHECK_EQ(preview_long_side(4256, 2848, 0, 0, 20), 3000);     // minimised: the inset gives way
}

}  // namespace

int main(int argc, char** argv) {
    const std::string mode = argc > 1 ? argv[1] : "all";
    if (mode == "schedule" || mode == "all") test_schedule(), test_batch();
    if (mode == "preview_size" || mode == "all") test_preview_size();
    return check_result();
}
