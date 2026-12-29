#include "app/loader.hpp"

#include <algorithm>
#include <cmath>
#include <exception>
#include <utility>

#include "app/auto_exposure.hpp"
#include "app/border_screen.hpp"
#include "app/reduce.hpp"
#include "app/strings.hpp"
#include "display/canvas.hpp"
#include "engine/geometry.hpp"
#include "engine/paths.hpp"
#include "raw/lens_read.hpp"
#include "raw/raw_decode.hpp"

namespace otaru::app {

namespace fs = std::filesystem;

Loader::Loader(RenderThread& rt, std::function<void(const PhotoSize&)> on_size,
               std::function<void(const PhotoInfo&)> on_photo, std::function<void(const LoadError&)> on_error,
               std::function<void(const AeInfo&)> on_ae)
    : rt_(rt), on_size_(std::move(on_size)), on_photo_(std::move(on_photo)), on_error_(std::move(on_error)),
      on_ae_(std::move(on_ae)), previews_([this] { read_previews(); }), decoder_([this] { decode(); }),
      meter_([this] { meter(); }) {}

Loader::~Loader() {
    {
        std::lock_guard lk(mu_);
        stop_ = true;
    }
    cv_.notify_all();
    previews_.join();
    decoder_.join();
    meter_.join();
}

void Loader::open(const fs::path& path, uint64_t generation, const RenderSettings& settings,
                  std::vector<fs::path> neighbours, bool meter_ae, bool ae_ahead, bool with_preview, StandardWanted standard) {
    {
        std::lock_guard lk(mu_);
        neighbours.insert(neighbours.begin(), path);
        std::vector<Entry> hold;   // a photo held already moves over; one that failed is read again
        for (fs::path& p : neighbours) {
            if (std::any_of(hold.begin(), hold.end(), [&](const Entry& e) { return e.path == p; })) continue;
            if (Entry* e = find(p); e && e->error.empty()) {
                hold.push_back(std::move(*e));
                hold.back().over = false;   // it may fit beside the new photo
            } else {
                hold.emplace_back().path = std::move(p);
            }
        }
        hold_ = std::move(hold);
        req_ = Request{generation, settings, meter_ae};
        req_.with_preview = with_preview;
        req_.standard_tried = standard.store.expired();   // plan 22: an older open's saved picture went with its request
        req_.standard = std::move(standard);
        ae_ahead_ = ae_ahead;
        ae_job_.reset();   // an older open's: its Load gets a broken promise (it is dropped anyway)
    }
    cv_.notify_all();
}

void Loader::shown(uint64_t generation) {
    {
        std::lock_guard lk(mu_);
        if (generation != req_.generation) return;   // an older photo's
        req_.shown = true;
    }
    cv_.notify_all();
}

std::vector<fs::path> Loader::held() const {
    std::lock_guard lk(mu_);
    std::vector<fs::path> v;
    for (const Entry& e : hold_)
        if (e.photo) v.push_back(e.path);   // plan 17d: with or without an embedded preview (a TIFF, PNG or HEIC has none)
    return v;
}

size_t Loader::held_bytes() const {
    std::lock_guard lk(mu_);
    return bytes();
}

Loader::Entry* Loader::find(const fs::path& p) {
    const auto it = std::find_if(hold_.begin(), hold_.end(), [&](const Entry& e) { return e.path == p; });
    return it == hold_.end() ? nullptr : &*it;
}

size_t Loader::bytes() const {
    size_t sum = 0;
    for (const Entry& e : hold_)
        if (e.photo) sum += e.photo->image.pixel_bytes();
    return sum;
}

Loader::Entry* Loader::next_decode() {
    if (hold_.empty()) return nullptr;
    Entry& open = hold_[0];
    if (!open.photo && open.error.empty()) return open.read ? &open : nullptr;   // after its preview, as plan 8
    if (!req_.shown) return nullptr;   // F4: the neighbours wait for the opened photo's film render
    for (size_t i = 1; i < hold_.size(); ++i) {
        Entry& n = hold_[i];
        // P17c-R8, P17d-R7: the held size before the decode, from the file's own bits: 3 samples a pixel of sample_bytes each (a RAW and
        // a 16-bit picture 6 bytes a pixel, an 8-bit picture 3)
        if (n.read && n.error.empty() && !n.photo && !n.over &&
            bytes() + size_t(n.info.width) * size_t(n.info.height) * 3 * size_t(n.info.sample_bytes) <= kHoldBytes)
            return &n;
    }
    return nullptr;
}

void Loader::send(std::unique_lock<std::mutex>& lk) {
    if (hold_.empty() || req_.done || req_.warping) return;   // warping: that thread's send() goes on after it
    const Entry& e = hold_[0];
    // plan 22: the Preview waits for the store's read, and for the embedded JPEG of a photo read without it that has no match now
    const bool picture_known = req_.standard_tried && (req_.saved || !e.embedded_skipped);
    const bool embedded = e.read && picture_known && !req_.size_sent && !req_.saved && e.preview && !e.photo;
    if (embedded && e.jpeg_lens && !req_.warped) {
        // plan 22d (F2): the camera did not correct its JPEG: through the open's lens amounts (its JPEG keeps its own shading), geometry
        // and transform, outside mu_ (an open() from the UI thread meanwhile does not wait for it)
        req_.warping = true;
        const uint64_t generation = req_.generation;
        const std::shared_ptr<const raw::Preview> jpeg = e.preview;
        const std::shared_ptr<const LensProfile> profile = e.jpeg_lens;
        const RenderSettings s = req_.settings;
        // plan 22d fix: warped at the canvas's Fit size (the crop's long side there; 2560 when the canvas is not known), not the JPEG's
        // 12 / 33 MP: reduced and turned upright in one pass
        int fit_long = 2560;
        if (const StandardWanted& c = req_.standard; c.canvas_w > 0 && c.canvas_h > 0) {
            const PxSize o = geometry_size(e.info.width, e.info.height, s.geometry);
            const display::CanvasRect r =
                display::image_rect(display::fit_view(o.w, o.h, c.canvas_w, c.canvas_h, c.inset), o.w, o.h, c.canvas_w, c.canvas_h);
            fit_long = std::max(r.w, r.h);
        }
        const int raw_long = std::max(e.info.width, e.info.height);
        const int jpeg_long = std::max(jpeg->width, jpeg->height);
        const int long_side = raw_long > 0 ? int(std::lround(double(reduced_long_side(e.info.width, e.info.height, s.geometry, fit_long)) *
                                                             jpeg_long / raw_long))
                                           : 0;
        lk.unlock();
        std::shared_ptr<const raw::Preview> warp;
        try {
            LensCorrection l = s.lens;
            l.vignetting = l.manual_vignetting = 0;
            const raw::Preview u = reduce_preview(*jpeg, long_side);   // upright already
            if (const std::optional<LensMap> map = lens_map(profile, l, u.width, u.height))
                warp = std::make_shared<const raw::Preview>(lens_preview(u, *map, s.geometry, s.transform));
        } catch (const std::exception&) {   // the JPEG as before
        }
        lk.lock();
        if (stop_) return;   // ~Loader: nothing more goes to the render thread
        if (req_.generation == generation) {
            req_.warping = false;
            req_.warped = true;
            req_.warp = std::move(warp);
        }
        // final review fix: also for a newer open, whose notify found no waiter while this thread warped (read_previews may sleep
        // on cv_ with no store work), so its photo goes out here; what came meanwhile (its decode: no Preview, F3) is looked at again
        return send(lk);
    }
    if (e.read && picture_known && !req_.size_sent) {
        on_size_(PhotoSize{req_.generation, e.info.width, e.info.height, e.info.as_shot_aspect});   // P8-R9: zoom from here on
        if (req_.saved) {   // plan 22 (R95-7): the saved Fit picture of the Full render, upright and cropped already
            Job j;
            j.kind = JobKind::Preview;
            j.generation = req_.generation;
            j.settings = req_.settings;
            j.img_w = req_.saved_w;
            j.img_h = req_.saved_h;
            j.preview = std::move(req_.saved);   // the job holds it from here (not kept by the loader)
            rt_.post(std::move(j));
        } else if (e.preview && !e.photo) {   // P6-R11: the embedded JPEG first, stretched onto the RAW's oriented size; plan 22d (F3): not
                                              // for a photo held decoded (its Load below is its first picture)
            Job j;
            j.kind = JobKind::Preview;
            j.generation = req_.generation;
            j.settings = req_.settings;
            j.img_w = e.info.width;
            j.img_h = e.info.height;
            j.preview = e.preview;
            const Geometry& g = req_.settings.geometry;
            if (req_.warp) {   // plan 22d (F2): upright, warped and cropped already
                j.preview = std::move(req_.warp);
                const PxSize size = geometry_size(e.info.width, e.info.height, g);
                j.img_w = size.w, j.img_h = size.h;
            } else if (!g.identity()) {   // plan 15c task 3 (P15c-R10): the JPEG turned upright, then cropped
                raw::Preview p = raw::upright(*e.preview);
                const PxSize o = geometry_size(p.width, p.height, g);
                p.bgra = apply_geometry<uint8_t>(p.bgra, p.width, p.height, 4, g);
                p.width = o.w, p.height = o.h;
                j.preview = std::make_shared<const raw::Preview>(std::move(p));
                const PxSize size = geometry_size(e.info.width, e.info.height, g);
                j.img_w = size.w, j.img_h = size.h;
            }
            rt_.post(std::move(j));
        }
        req_.size_sent = true;
    }
    if (!e.error.empty()) {
        on_error_(LoadError{req_.generation, e.error});
        req_.done = true;
        return;
    }
    if (!req_.size_sent || !e.photo) return;
    const ExifSummary exif = exif_summary(e.photo->image.exif);
    on_photo_(PhotoInfo{req_.generation, e.photo->image.as_shot_xy, exif, e.photo, lens_info(e.photo->image.lens.get())});
    Job j;
    j.kind = JobKind::Load;
    j.generation = req_.generation;
    j.settings = req_.settings;
    const MarksInputs marks = marks_inputs(exif.taken, req_.settings);   // plan 15 task 6: the photo's texts
    j.stamp_text = marks.stamp_text;
    const auto to_ae_thread = [&](bool meter) {
        AeJob a{req_.generation, e.photo, req_.settings.film, req_.settings.camera_filter, req_.settings.lens, meter, {}};
        if (meter) j.ae_ev = a.ev.get_future().share();
        ae_job_ = std::move(a);
        cv_.notify_all();
    };
    bool metered = false;
    const bool ae_fresh = e.ae && e.ae->lens == ae_lens_key(e.photo->image, req_.settings.lens);   // plan 20: made at these lens amounts
    if (req_.meter_ae && ae_fresh) {   // read ahead with its preview: metered here
        // ponytail: under mu_ (a cached film ~3.5 ms; a film's first use adds its precompute) — an open() from the UI
        // thread meanwhile waits; meter outside the lock if that wait shows (P11-R9 G1)
        try {
            j.settings.ae_ev = meter_ae(*e.ae, req_.settings.film, req_.settings.camera_filter, rt_.baked(), data_dir());
            metered = true;
        } catch (const std::exception&) {   // review M3: the AE thread tries (Job::ae_ev), the load goes on
        }
        if (metered) on_ae_(AeInfo{req_.generation, e.ae, j.settings.ae_ev});
    }
    if (req_.meter_ae && !metered) to_ae_thread(true);   // made and metered while the input uploads
    j.photo = e.photo;
    rt_.post(std::move(j));
    req_.done = true;
    // review I1: an open with auto exposure that is not metered (its record's) gets its preview after its Load, so a
    // film change meters at once
    if (!req_.meter_ae && (req_.settings.auto_exposure || req_.with_preview)) {
        if (ae_fresh) on_ae_(AeInfo{req_.generation, e.ae, std::nullopt});
        else to_ae_thread(false);
    }
}

void Loader::want_preview(uint64_t generation, const LensCorrection& lens) {
    std::lock_guard lk(mu_);
    if (stop_ || generation != req_.generation || hold_.empty()) return;
    req_.with_preview = true;   // not yet loaded: send() makes it after the Load
    if (!req_.done) return;
    Entry& e = hold_[0];
    if (!e.photo) return;
    if (e.ae && e.ae->lens == ae_lens_key(e.photo->image, lens)) return on_ae_(AeInfo{generation, e.ae, std::nullopt});
    if (ae_job_ || ae_busy_ == generation) return;   // in flight: its on_ae comes
    ae_job_ = AeJob{generation, e.photo, req_.settings.film, req_.settings.camera_filter, lens, false, {}};
    cv_.notify_all();
}

std::shared_ptr<const AePreview> Loader::wait_preview(uint64_t generation) {
    std::unique_lock lk(mu_);
    const auto current = [&] { return !stop_ && req_.generation == generation && !hold_.empty(); };
    cv_.wait(lk, [&] {
        return !current() || hold_[0].ae ||
               !((ae_job_ && ae_job_->generation == generation) || ae_busy_ == generation);
    });
    return current() ? hold_[0].ae : nullptr;
}

void Loader::fail(std::unique_lock<std::mutex>& lk, const std::exception& e) noexcept {
    if (!lk.owns_lock()) lk.lock();
    if (req_.done) return;
    req_.done = true;   // first: a throwing report is not tried again
    try {
        on_error_(LoadError{req_.generation, widen(e.what())});
    } catch (const std::exception&) {   // the report failed too: the photo stays unloaded
    }
}

void Loader::read_previews() {
    std::unique_lock lk(mu_);
    for (;;) {
        try {
            if (stop_) return;
            send(lk);   // an opened photo held whole goes out here at once
            // plan 22: the opened photo first, also when read already: its saved picture once per open, the embedded JPEG
            // skipped before when that has no match now
            Entry* it = nullptr;
            if (!hold_.empty()) {
                Entry& o = hold_[0];
                // fix 1: the embedded JPEG only while this open's Preview is still to go out without a saved picture (send() moves
                // req_.saved into the job, so after that !saved says nothing)
                const bool embedded_wanted = o.embedded_skipped && req_.standard_tried && !req_.saved && !req_.size_sent;
                if (o.error.empty() && (!o.read || !req_.standard_tried || embedded_wanted)) it = &o;
            }
            if (!it) {
                const auto n =
                    std::find_if(hold_.begin(), hold_.end(), [](const Entry& e) { return !e.read && e.error.empty(); });
                if (n != hold_.end()) it = &*n;
            }
            if (!it) {
                cv_.wait(lk);
                continue;
            }
            const fs::path path = it->path;
            const bool need_info = !it->read, need_embedded = !it->read || it->embedded_skipped;
            raw::RawInfo info = it->info;
            const bool opened = it == &hold_[0];
            const bool asked = opened && !req_.standard_tried;
            const StandardWanted want = asked ? req_.standard : StandardWanted{};
            std::shared_ptr<StandardStore> store = want.store.lock();   // held for the read only: a catalog switch lets it go
            const uint64_t generation = req_.generation;
            const Geometry geometry = req_.settings.geometry;
            const BorderSettings border = req_.settings.marks.border;   // plan 35: the Fit rectangle leaves the film border its room
            const std::string film = req_.settings.film;
            lk.unlock();
            std::shared_ptr<const raw::Preview> preview, saved;
            std::shared_ptr<const LensProfile> jpeg_lens;   // plan 22d (F2)
            int saved_w = 0, saved_h = 0;
            std::wstring error;
            try {
                if (need_info) info = raw::read_info(path);
                if (store) {
                    try {   // R95-3: the Fit rectangle the canvas gives the Full output of the open's geometry now
                        const PxSize o = geometry_size(info.width, info.height, geometry);
                        const display::CanvasRect r = display::image_rect(
                            display::fit_view(o.w, o.h, want.canvas_w, want.canvas_h, border_inset(want.inset, o.w, o.h, border, film)), o.w, o.h,
                            want.canvas_w, want.canvas_h);
                        if (std::optional<StandardPicture> p = store->read(want.photo_id, want.tag, r.w, r.h)) {
                            saved_w = p->img_w, saved_h = p->img_h;
                            saved = std::make_shared<const raw::Preview>(
                                raw::Preview{p->width, p->height, 0, std::move(p->bgra), p->width, p->height});
                            ++saved_reads_;
                        }
                    } catch (const std::exception&) {   // a saved picture is a speed-up only: the embedded JPEG
                    }
                }
                if (!saved && need_embedded) {
                    try {
                        raw::LensFileInfo lens;   // plan 22d: F1 placed, F2 the lens of a JPEG the camera did not correct
                        preview = std::make_shared<const raw::Preview>(raw::read_preview_placed(path, lens));
                        if (raw::jpeg_uncorrected(lens)) jpeg_lens = lens.profile;
                    } catch (const std::exception&) {   // no embedded JPEG: no Preview
                    }
                }
            } catch (const std::exception& e) {   // not a RAW (the decode would fail the same way)
                error = widen(e.what());
            }
            store.reset();   // never the last reference under the lock (~StandardStore finishes a write)
            lk.lock();
            if (stop_) return;
            // else dropped from the hold meanwhile (read again when it comes back), or a step that failed before
            if (Entry* e = find(path); e && e->error.empty() && e->read != need_info) {
                e->read = error.empty();
                e->info = info;
                e->error = std::move(error);
                if (need_embedded && e->error.empty()) {
                    e->preview = std::move(preview);
                    e->jpeg_lens = std::move(jpeg_lens);
                    e->embedded_skipped = saved != nullptr;
                }
            }
            if (asked && req_.generation == generation && !req_.standard_tried) {   // an older open's read is dropped
                req_.standard_tried = true;
                req_.saved = std::move(saved);
                req_.saved_w = saved_w, req_.saved_h = saved_h;
            }
            cv_.notify_all();   // the decode thread may take it now
        } catch (const std::exception& e) {
            fail(lk, e);
        }
    }
}

void Loader::decode() {
    std::unique_lock lk(mu_);
    for (;;) {
        try {
            if (stop_) return;
            const Entry* next = next_decode();
            if (!next) {
                cv_.wait(lk);
                continue;
            }
            const fs::path path = next->path;
            const bool ahead = ae_ahead_ && next != &hold_[0];   // P11-R8: a neighbour read ahead with the switch on
            // plan 20: a neighbour's preview is of the corrected picture at the default amounts (its own saved ones are not known here); the
            // open of it makes the preview again when its amounts differ (ae_lens_key)
            const LensCorrection lens;
            lk.unlock();
            ++decodes_;
            std::shared_ptr<LoadedPhoto> photo;
            std::shared_ptr<const AePreview> preview;
            std::wstring error;
            try {
                decode_hook_for_test();
                photo = std::make_shared<LoadedPhoto>();
                photo->path = path;
                photo->image = raw::decode_as_shot(path);
                if (ahead) {
                    ++ae_previews_;
                    preview = std::make_shared<const AePreview>(ae_preview_of(photo->image, rt_.baked().aces_to_prophoto, lens));
                }
            } catch (const std::exception& e) {
                error = widen(e.what());
            }
            lk.lock();
            if (stop_) return;
            Entry* e = find(path);
            if (e && !e->photo && e->error.empty()) {   // else dropped from the hold meanwhile
                if (!error.empty()) e->error = std::move(error);
                else if (e == &hold_[0] || bytes() + photo->image.pixel_bytes() <= kHoldBytes) {
                    e->photo = std::move(photo);
                    e->ae = std::move(preview);
                } else {
                    e->over = true;   // a neighbour that no longer fits (the hold grew, or read_info's size was low)
                }
                // The opened photo always: the neighbours go, the far side first, until the hold fits again
                for (size_t i = hold_.size(); i-- > 1 && bytes() > kHoldBytes;) {
                    hold_[i].photo.reset();
                    hold_[i].ae.reset();
                    hold_[i].over = true;
                }
                send(lk);
            }
            cv_.notify_all();
        } catch (const std::exception& e) {
            fail(lk, e);
        }
    }
}

// P11-R8, R9: the opened photo's preview made and metered while the GPU thread uploads its input (the Load waits for
// the promise before configure); kept with the decode; on_ae while that open is current. A dropped job breaks its
// promise (the Load renders its settings' ae_ev).
void Loader::meter() {
    std::unique_lock lk(mu_);
    for (;;) {
        cv_.wait(lk, [&] { return stop_ || ae_job_.has_value(); });
        if (stop_) return;
        AeJob a = std::move(*ae_job_);
        ae_job_.reset();
        ae_busy_ = a.generation;
        lk.unlock();
        std::shared_ptr<const AePreview> p;
        std::optional<double> ev;
        try {
            ++ae_previews_;
            const raw::LinearImage& img = a.photo->image;
            // a preview alone (the Scene Curve plot's, nobody waits) takes two threads, so the open's own work keeps its cores
            p = std::make_shared<const AePreview>(ae_preview_of(img, rt_.baked().aces_to_prophoto, a.lens, a.meter ? 0 : 2));
            if (a.meter) ev = meter_ae(*p, a.film, a.camera_filter, rt_.baked(), data_dir());
        } catch (const std::exception&) {   // failed: none (review M3, M4)
        }
        lk.lock();
        if (p)
            for (Entry& e : hold_)
                if (e.photo == a.photo) e.ae = p;
        if (req_.generation == a.generation) {
            try {
                on_ae_(AeInfo{a.generation, p, ev, a.meter && !ev});
            } catch (const std::exception&) {
            }
        }
        ae_busy_ = 0;
        cv_.notify_all();   // wait_preview
        lk.unlock();
        if (ev) a.ev.set_value(*ev);   // after on_ae: the UI has it before the Load's frame; else the promise breaks
        lk.lock();
    }
}

}  // namespace otaru::app
