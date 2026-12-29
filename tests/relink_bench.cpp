// relink_bench (plan 28 task 2, R18 B3 / I3; slow): a synthetic catalog of 3,708 photos with records (+ 100 virtual copies, a journal of 100 groups and
// 20,000 photo entries, metadata for 3,708 photos, 10 collections) in a QTemporaryDir only. B3 = apply_paste on the 3,708 (each record written once),
// I3 = relink_catalog of the 3,708 (+ copies) after the test moved its own files to another folder of its own. B I, I B, B I; the medians are printed:
// "perf: b3_ms=... i3_ms=... i3_over_b3=...". The gate (I3 <= 1.5 x B3) is measured in release by Task 6; here the numbers are only printed.
#include <QCoreApplication>
#include <QTemporaryDir>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

#include "app/catalog.hpp"
#include "app/collections.hpp"
#include "app/edits.hpp"
#include "app/import_copy.hpp"
#include "app/library_steps.hpp"
#include "app/metadata_store.hpp"
#include "app/relink.hpp"
#include "tests/check.hpp"

using namespace otaru;
using namespace otaru::app;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace {

constexpr size_t kPhotos = 3708, kCopies = 100, kGroups = 100, kPerGroup = 200, kCollections = 10;

double ms_since(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }

PhotoRecord record(const PhotoRef& p) {   // about the size of an edited photo's record: a mask, a few steps
    PhotoRecord r;
    r.photo = p;
    r.start.grain_seed = grain_seed_of(p);
    Mask m;
    m.id = 1;
    MaskPart part;
    part.id = 11;
    part.kind = PartKind::radial;
    m.parts = {part};
    r.start.masks = {m};
    r.start_meta.rating = 3;
    RenderSettings s = r.start;
    s.auto_exposure = false;
    for (int i = 0; i < 6; ++i) {
        s.exposure_ev = 0.1 * (i + 1);
        s.edit.contrast = i;
        r.steps.push_back({"exposure_ev", s, false, {}, 0, r.start_meta});
    }
    r.position = r.steps.size();
    return r;
}

double median(std::vector<double> v) {
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];
}

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QTemporaryDir tmp;
    if (!tmp.isValid()) return 2;
    const fs::path root = normal_path(fs::path(tmp.path().toStdWString()));
    const fs::path x = root / L"photos" / L"X", y = root / L"photos" / L"Y";
    fs::create_directories(x);
    fs::create_directories(y);
    std::vector<PhotoRef> masters;
    for (size_t i = 0; i < kPhotos; ++i) {
        const fs::path f = x / (L"DSC" + std::to_wstring(10000 + i) + L".ARW");
        std::ofstream(f, std::ios::binary) << "synthetic " << i;
        masters.push_back(photo_ref(f));
    }
    auto cat = Catalog::open(root / L"Bench.otaru", true);
    std::vector<PhotoRef> listed = masters;
    for (size_t i = 0; i < kCopies; ++i) listed.push_back(PhotoRef{masters[i].path, masters[i].size, masters[i].mtime_ms, 1});
    cat->add_photos(listed);
    EditStore edits(cat->edits_dir());
    for (const PhotoRef& p : cat->photos()) edits.save(record(p));
    edits.flush();
    uint64_t record_bytes = 0;
    for (const auto& e : fs::directory_iterator(cat->edits_dir())) record_bytes += e.file_size();
    LibraryJournal journal(cat->library_dir() / L"steps.json");
    for (size_t g = 0; g < kGroups; ++g) {
        std::vector<PhotoRef> ps;
        for (size_t k = 0; k < kPerGroup; ++k) ps.push_back(masters[(g * 37 + k * 18) % kPhotos]);
        std::sort(ps.begin(), ps.end(), [](const PhotoRef& a, const PhotoRef& b) { return a.path < b.path; });
        ps.erase(std::unique(ps.begin(), ps.end()), ps.end());
        journal.add(journal.reserve_id(), "meta", ps);
    }
    MetadataStore meta(cat->metadata_file());
    std::vector<std::pair<fs::path, PhotoMetadata>> md;
    for (const PhotoRef& p : masters) {
        PhotoMetadata m;
        m.keywords = {L"Trip", L"Day " + std::to_wstring(p.size % 9)};
        md.push_back({p.path, m});
    }
    meta.set(md);
    CollectionStore colls(cat->collections_file());
    for (size_t c = 0; c < kCollections; ++c) {
        std::vector<fs::path> ps;
        for (size_t i = c; i < kPhotos; i += kCollections) ps.push_back(member_path(masters[i]));
        colls.create(L"Collection " + std::to_wstring(c), ps);
    }
    write_last_import(cat->library_dir() / L"last_import.json", masters);
    RelinkStores stores{*cat, edits, journal, meta, colls, cat->library_dir() / L"relink.json", cat->library_dir() / L"last_import.json"};

    RecordAccess acc = access_of(edits);
    const auto fresh = [](const PhotoRef& p) {
        RenderSettings s;
        s.grain_seed = grain_seed_of(p);
        return s;
    };
    double paste_ev = 0.5;
    const auto b3 = [&] {
        std::vector<PhotoRef> targets;
        for (const PhotoRef& p : cat->photos())
            if (!p.copy) targets.push_back(p);
        RenderSettings source;
        source.auto_exposure = false;
        source.exposure_ev = (paste_ev += 0.25);
        const Clock::time_point t = Clock::now();
        const GroupResult r = apply_paste(acc, targets, source, CopyMask(1), 0, fresh, Clock::now());
        edits.flush();
        const double ms = ms_since(t);
        CHECK(r.changed == kPhotos);
        return ms;
    };
    bool in_x = true;
    const auto i3 = [&] {
        const fs::path to_dir = in_x ? y : x;
        std::vector<RelinkMatch> matches;
        for (const PhotoRef& p : cat->photos())
            if (!p.copy) {
                const fs::path to = to_dir / p.path.filename();
                fs::rename(p.path, to);   // the bench's own file, "moved in Explorer"
                matches.push_back({p, photo_ref(to), false});
            }
        in_x = !in_x;
        const RelinkCheck c = check_relink(with_copy_pairs(matches, cat->photos()), stores);
        CHECK(c.skipped.empty() && c.go.size() == kPhotos + kCopies);
        const Clock::time_point t = Clock::now();
        relink_catalog(c.go, stores);
        const double ms = ms_since(t);
        CHECK(!fs::exists(stores.intent));
        CHECK(cat->photos().front().path.parent_path() == to_dir);
        return ms;
    };
    std::vector<double> b, i;
    b.push_back(b3());
    i.push_back(i3());
    i.push_back(i3());
    b.push_back(b3());
    b.push_back(b3());
    i.push_back(i3());
    std::printf("bench: records=%zu avg_record_bytes=%llu journal_groups=%zu runs b3=[%.1f %.1f %.1f] i3=[%.1f %.1f %.1f]\n", cat->photos().size(),
                (unsigned long long)(record_bytes / cat->photos().size()), journal.size(), b[0], b[1], b[2], i[0], i[1], i[2]);
    const double mb = median(b), mi = median(i);
    std::printf("perf: b3_ms=%.1f i3_ms=%.1f i3_over_b3=%.2f\n", mb, mi, mi / mb);
    return check_result();
}
