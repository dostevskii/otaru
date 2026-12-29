#include "app/export_batch.hpp"

#include <algorithm>
#include <exception>
#include <utility>

#include <QString>

#include "app/controls.hpp"
#include "app/film_key.hpp"
#include "app/library_steps.hpp"
#include "app/strings.hpp"
#include "engine/mist.hpp"   // kGpuHeadroom

namespace otaru::app {

namespace fs = std::filesystem;

RenderSettings batch_settings(const std::optional<PhotoRecord>& r, const PhotoRef& ref, bool auto_exposure, bool& meter) {
    RenderSettings s;
    if (r) {
        s = current_settings(*r);
    } else {   // as the open of a photo with no record (P25c-R9): automatic, its own seeds
        s = new_photo_settings(ref);
    }
    meter = auto_exposure && s.auto_exposure && s.has_film() && s.ae_ev == 0;
    s.auto_exposure = auto_exposure;   // as shown and exported: the app's switch
    return s;
}

RunNames::RunNames(std::function<bool(const fs::path&)> is_original) : is_original_(std::move(is_original)) {}

bool RunNames::is_original(const fs::path& p) const { return is_original_ && is_original_(p); }

CollisionTarget RunNames::claim(const fs::path& wanted, Collision decided) {
    const std::lock_guard lk(mu_);
    return take(wanted, decided, {});
}

CollisionTarget RunNames::reclaim(const fs::path& mine, Collision decided) {
    const std::lock_guard lk(mu_);
    return take(mine, decided, fold_case(mine.native()));
}

CollisionTarget RunNames::take(const fs::path& wanted, Collision decided, const std::wstring& own) {
    const auto of_run = [&](const fs::path& p) {
        const std::wstring key = fold_case(p.native());
        if (key != own && names_.contains(key)) return true;
        const auto [from, to] = files_.equal_range(fold_case(p.filename().native()));
        return std::any_of(from, to, [&](const auto& f) {
            std::error_code ec;
            return fold_case(f.second.native()) != key && fs::equivalent(f.second.parent_path(), p.parent_path(), ec);
        });
    };
    if (decided != Collision::Ask && of_run(wanted)) decided = Collision::NewName;   // R6: a run never writes over, nor skips for, its own
    const CollisionTarget t = collision_target(wanted, decided, [&](const fs::path& p) { return of_run(p) || is_original(p); });
    if (names_.insert(fold_case(t.path.native())).second) files_.emplace(fold_case(t.path.filename().native()), t.path);
    return t;
}

std::vector<BatchItem> prepare_batch(const std::vector<BatchPhoto>& photos, const ExportSettings& es, const BatchSources& sources,
                                     const std::atomic<bool>& stop, const std::function<void(size_t)>& progress) {
    const bool dated = es.tmpl.find(L"{date}") != std::wstring::npos;
    std::unordered_set<std::wstring> wanted;   // folded: who wants a name first is the one that can meet a file there
    std::vector<BatchItem> items;
    items.reserve(photos.size());
    for (size_t i = 0; i < photos.size() && !stop; ++i) {
        const PhotoRef& ref = photos[i].photo;
        BatchItem item;
        item.photo = ref;
        item.metadata = photos[i].metadata;
        item.decided = es.collision == Collision::Ask ? Collision::NewName : es.collision;
        try {
            std::error_code ec;
            const bool there = fs::exists(ref.path, ec);
            const PhotoRef now = there ? photo_ref(ref.path) : PhotoRef{};
            if (!there) {
                // the root is asked here, not by relink.hpp's root_present: relink.o would bring the importer and the platform library with it
                item.failed = fs::exists(ref.path.root_path(), ec) ?std::wstring(tr(Str::ExportFileNotFound))
                                                     : QString::fromStdWString(std::wstring(tr(Str::DriveNotConnected)))
                                                           .arg(QString::fromStdWString(ref.path.root_name().wstring()))
                                                           .toStdWString();
            } else if (now.size != ref.size || now.mtime_ms != ref.mtime_ms) {
                item.failed = tr(Str::ExportFileChanged);
            } else {
                if (photos[i].shown)
                    item.settings = *photos[i].shown;
                else
                    item.settings = batch_settings(sources.record(ref), ref, sources.auto_exposure, item.meter);
                NameTokens t = name_tokens(ref.path, item.settings, dated ? sources.exif(ref) : ExifSummary{}, ref.copy);
                t.seq = seq_text(es.seq_start, i, es.seq_digits);
                item.path = export_path(es, ref.path, t);
                if (!full_path(item.path.parent_path()))
                    item.failed = tr(Str::ErrorExportFolder);
                else
                    item.clash = wanted.insert(fold_case(item.path.native())).second && fs::exists(item.path, ec);
                if (!item.clash && item.decided == Collision::Overwrite) item.decided = Collision::NewName;   // nothing there to write over: see decide_name
            }
        } catch (const RecordError& e) {   // never exported with the defaults instead
            item.failed = std::wstring(tr(Str::ExportRecordUnreadable)) + L": " + widen(e.what());
        } catch (const std::exception& e) {
            item.failed = std::wstring(tr(Str::ErrorExport)) + widen(e.what());
        }
        items.push_back(std::move(item));
        if (progress) progress(i + 1);
    }
    return items;
}

std::vector<bool> decide_names(std::vector<BatchItem>& items, RunNames& names) {
    std::vector<bool> skipped(items.size(), false);
    for (size_t i = 0; i < items.size(); ++i) skipped[i] = decide_name(items[i], names);
    return skipped;
}

bool decide_name(BatchItem& item, RunNames& names) {
    if (!item.failed.empty()) return false;
    try {
        const CollisionTarget t = names.claim(item.path, item.decided);
        // the writer must not overwrite or skip at a new name; nor overwrite a file that comes only now (an import's, which the library does not know
        // before the import ends): Overwrite is for the one that was there
        if (t.path != item.path || (item.decided == Collision::Overwrite && !t.replace)) item.decided = Collision::NewName;
        item.path = t.path;
        if (t.skip) return true;
        if (names.is_original(t.path)) item.failed = tr(Str::ErrorExportIsPhoto);
    } catch (const std::exception& e) {   // no free name
        item.failed = std::wstring(tr(Str::ErrorExport)) + widen(e.what());
    }
    return false;
}

uint64_t batch_charge(int w, int h, PxSize render, std::pair<int, int> out) {
    const uint64_t in = uint64_t(w) * uint64_t(h), r = uint64_t(render.w) * uint64_t(render.h), o = uint64_t(out.first) * uint64_t(out.second);
    const bool resized = out != std::pair{render.w, render.h};
    return std::max(18 * in, 12 * r + (resized ? 18 : 6) * o);   // codes 6 + floats read back 12; then those floats, the resized ones and the file's codes
}

int batch_decoders(unsigned threads) { return std::clamp(int(std::min(threads, 64u)) - 2, 2, 8); }

int batch_writers(ImageFormat format, int decoders) { return format == ImageFormat::Png ? decoders : 2; }

uint64_t batch_memory_room(const PcMemory& now, uint64_t gpu_to_come) {
    constexpr uint64_t least = uint64_t(2) << 30;
    const uint64_t ram = std::max(least, now.ram / 8), commit = least + gpu_to_come;
    return std::min(now.ram_free - std::min(now.ram_free, ram), now.commit_free - std::min(now.commit_free, commit));
}

bool batch_admits(uint64_t held_bytes, int held_photos, uint64_t charge, int most, uint64_t room) {
    return held_photos == 0 || (held_photos < most && held_bytes + charge <= room);
}

uint64_t batch_gpu_limit(uint64_t budget, uint64_t card, std::optional<uint64_t> others) {
    const auto less = [](uint64_t bytes, uint64_t part) { return bytes - std::min(bytes, std::max(kGpuHeadroom, bytes / part)); };
    const uint64_t limit = less(budget, 4);
    return others ? std::min(limit, less(card - std::min(card, *others), 6)) : limit;
}

uint64_t batch_gpu_bytes(uint64_t pixels, const RenderSettings& s) {
    const bool mist = s.mist.active || s.enlarger_mist.active;
    const bool plain = s.masks.empty() && s.scene == SceneAdjust{} && s.sharpen == Sharpen{} && s.edit == EditLayer{};
    return pixels * (mist ? 233 : plain ? 132 : 153) + (uint64_t(256) << 20);
}

std::optional<double> batch_seconds_left(size_t done, size_t total, double busy_seconds) {
    if (done < 5 || total < done) return std::nullopt;
    return busy_seconds / double(done) * double(total - done);
}

}  // namespace otaru::app
