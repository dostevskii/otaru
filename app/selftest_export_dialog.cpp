#include <QMessageBox>
#include <QPushButton>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

#include "app/app_config.hpp"
#include "app/catalog.hpp"
#include "app/data_guard.hpp"
#include "app/export_dialog.hpp"
#include "app/export_ui.hpp"
#include "app/main_window.hpp"
#include "app/metadata_store.hpp"
#include "app/platform.hpp"
#include "app/selftest.hpp"
#include "app/selftest_util.hpp"
#include "engine/paths.hpp"
#include "export/icc.hpp"
#include "export/image_writer.hpp"
#include "raw/raw_decode.hpp"

namespace otaru::app {

namespace fs = std::filesystem;

namespace {
constexpr const char* kPhoto = "Canon_EOS_6D_Mark_II_RAW_32.CR2";   // 6264 x 4180, both serial numbers

uint64_t fnv(const void* p, size_t n, uint64_t h = 1469598103934665603ull) {
    const auto* b = static_cast<const unsigned char*>(p);
    for (size_t i = 0; i < n; ++i) h = (h ^ b[i]) * 1099511628211ull;
    return h;
}
std::string slurp(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}
// every file under d: name and bytes
uint64_t tree_bytes(const fs::path& d) {
    std::vector<fs::path> files;
    std::error_code ec;
    for (const auto& e : fs::recursive_directory_iterator(d, ec))
        if (e.is_regular_file(ec)) files.push_back(e.path());
    std::sort(files.begin(), files.end());
    uint64_t h = 1469598103934665603ull;
    for (const fs::path& f : files) {
        const std::string n = u8(f.lexically_relative(d)), b = slurp(f);
        h = fnv(n.data(), n.size(), h);
        h = fnv(b.data(), b.size(), h);
    }
    return h;
}
// the records and catalog lists (not the thumbnail cache)
uint64_t tree_json(const fs::path& d) {
    std::vector<fs::path> files;
    std::error_code ec;
    for (const auto& e : fs::recursive_directory_iterator(d, ec))
        if (e.is_regular_file(ec) && e.path().extension() == ".json") files.push_back(e.path());
    std::sort(files.begin(), files.end());
    uint64_t h = 1469598103934665603ull;
    for (const fs::path& f : files) {
        const std::string n = u8(f.lexically_relative(d)), b = slurp(f);
        h = fnv(n.data(), n.size(), h);
        h = fnv(b.data(), b.size(), h);
    }
    return h;
}
std::vector<std::wstring> names_in(const fs::path& d) {
    std::vector<std::wstring> r;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(d, ec)) r.push_back(e.path().filename().wstring());
    std::sort(r.begin(), r.end());
    return r;
}

// ---- WIC reads: the codes of a file as it holds them (8 bit: 24bppBGR, 16 bit: 48bppRGB), as R, G, B
struct Pix {
    bool ok = false, wide = false;
    int w = 0, h = 0;
    double dpi = 0;
    std::vector<uint16_t> v;
};
Pix read_pixels(const fs::path& path) {   // platform.hpp's read_export with codes (the Windows API stays in platform_win.cpp)
    Pix r;
    try {
        Exported e = read_export(path, false, true);
        r.w = int(e.w), r.h = int(e.h), r.dpi = e.dpi_x, r.wide = e.wide, r.v = std::move(e.codes);
        r.ok = true;
    } catch (const std::exception&) {
    }
    return r;
}
// 8-bit codes against 16-bit ones: the 16-bit code's value in 8-bit steps is within the rounding step (0.5) of the 8-bit code
bool eight_vs_sixteen(const Pix& a8, const Pix& b16) {
    if (!a8.ok || !b16.ok || a8.wide || !b16.wide || a8.v.size() != b16.v.size()) return false;
    for (size_t i = 0; i < a8.v.size(); ++i)
        if (std::abs(double(a8.v[i]) - double(b16.v[i]) * 255.0 / 65535.0) > 0.5 + 1e-6) return false;
    return true;
}

// ---- the GPS sample's EXIF
void put32(std::vector<uint8_t>& v, uint32_t x) {
    for (int i = 0; i < 4; ++i) v.push_back(uint8_t(x >> (8 * i)));
}
raw::ExifTag ascii_tag(bool ifd0, uint16_t id, const std::string& s) {
    raw::ExifTag t;
    t.ifd0 = ifd0, t.id = id, t.type = 2, t.count = uint32_t(s.size() + 1);
    t.raw.assign(s.begin(), s.end());
    t.raw.push_back(0);
    return t;
}
raw::ExifTag gps_ascii(uint16_t id, const std::string& s) {
    raw::ExifTag t = ascii_tag(false, id, s);
    t.gps = true;
    return t;
}
raw::ExifTag gps_rationals(uint16_t id, std::vector<std::pair<uint32_t, uint32_t>> v) {
    raw::ExifTag t;
    t.ifd0 = false, t.gps = true, t.id = id, t.type = 5, t.count = uint32_t(v.size());
    for (auto [n, d] : v) put32(t.raw, n), put32(t.raw, d);
    return t;
}
raw::ExifTag gps_version() {
    raw::ExifTag t;
    t.ifd0 = false, t.gps = true, t.id = 0, t.type = 1, t.count = 4, t.raw = {2, 3, 0, 0};
    return t;
}

constexpr const wchar_t* kJ = L"/app1/ifd";   // the EXIF root of a JPEG; a TIFF's is /ifd
constexpr const wchar_t* kJx = L"/xmp/";      // a JPEG's and a PNG's XMP; a TIFF's is /ifd/xmp/
constexpr const wchar_t* kTx = L"/ifd/xmp/";
std::wstring q(const std::wstring& root, const wchar_t* tail) { return root + tail; }
}  // namespace

// --selftest-export-dialog <CC0 folder> --data-dir <d> (plan 30 task 3, P30-R6, R9, R10, R11): the export of a photo as the export dialog's file
// settings ask for it, through MainWindow::export_file, on the real window. One CC0 photo (Canon EOS 6D Mark II, 6264 x 4180, both serial numbers) copied
// into <stem>-photos\trip\ with a Metadata section value, one virtual copy of it, a synthetic JPEG with GPS and a body serial number in <stem>-photos\gps\;
// every file written under <stem>-out. The files are read back through WIC.
// - formats_agree: JPEG, TIFF 8 / 16, PNG 8 / 16 of Original have one size; the PNG 16 and TIFF 16 codes are equal, so are the 8-bit ones; 8 against 16 bit
//   within the rounding step; ICC = export_icc(file_space), dpi = the ppi;
// - default_leaves_out: with the default settings the file of the CR2 holds no GPS and no serial number, its Artist and Copyright are the Metadata
//   section's only; with Leave out serial numbers off they are there;
// - metadata_read_back: title, caption, creator (Korean), copyright, keywords, city and the film info from the JPEG, the TIFF 16 and the PNG 8; the EXIF
//   Copyright is the text, the Korean Artist is not in the EXIF;
// - copy_shares_metadata: the virtual copy's file has the title and ends _Copy_1;
// - gps_sample_leave_out: GPS and the serial number of the JPEG sample are left out by default and are in the file with both boxes off;
// - copyright_only_none: Copyright only gives the XMP rights and no title; None gives no EXIF Make, no XMP and the ICC;
// - writer_rechecks: a file made at the target name right before the writer looks: a new name is used and the made file stays, Skip writes nothing and sets
//   `skipped`;
// - overwrite_replaces_whole: Overwrite replaces the file whole and leaves no .otaru- file; overwrite_refuses_photo: a library photo is never the target
//   (the post, and the writer thread when the photo is added after the post);
// - subfolder_made_on_export: the subfolder is made by the export that is posted and not by one that is refused; a folder that is not a full path is refused;
// - no_photo_folder_write, no_undo_step, user_data_untouched, perf (meta All against None, JPEG Original, three runs each).
// Exit 0 when every check passes, else 1.
int selftest_export_dialog(const Options& o) {
    if (o.data_dir.empty() || o.photo.empty()) {
        print_line("selftest-export-dialog: usage error: --selftest-export-dialog <CC0 folder> --data-dir <d>", o.report);
        return 1;
    }
    const fs::path a = normal_path(o.data_dir), parent = a.parent_path(), root = build_root(), cc0 = normal_path(o.photo);
    const std::wstring stem = a.stem().wstring();
    const fs::path app_json = parent / (stem + L"-app.json"), outdir = parent / (stem + L"-out"), photos = parent / (stem + L"-photos");
    const fs::path source = cc0 / fs::path(kPhoto), cr2 = photos / L"trip" / fs::path(kPhoto), gps_jpg = photos / L"gps" / L"gps.jpg";
    if (!fs::is_regular_file(source)) {
        print_line("selftest-export-dialog: not a CC0 sample: " + u8(source), o.report);
        return 1;
    }
    {
        std::vector<fs::path> args{o.photo};
        if (const fs::path def = default_catalog_path(documents_folder()); !def.empty()) args.push_back(def);
        if (const std::string why = catalog_dir_refusal(a, root, args); !why.empty()) {
            print_line("selftest-export-dialog: data-dir refused: " + why, o.report);
            return 1;
        }
        for (const fs::path& d : {outdir, photos})
            if (!d.native().starts_with(root.native())) {
                print_line("selftest-export-dialog: a work folder is not under the build tree: " + u8(d), o.report);
                return 1;
            }
    }
    const auto tidy = [&] {
        clean_data_dir(a, root);
        std::error_code ec;
        fs::remove(app_json, ec);
        fs::remove_all(outdir, ec);
        fs::remove_all(photos, ec);
    };
    tidy();
    fs::create_directories(outdir);
    fs::create_directories(photos / L"trip");
    fs::create_directories(photos / L"gps");
    std::error_code cec;
    fs::copy_file(source, cr2, fs::copy_options::overwrite_existing, cec);
    if (cec) {
        print_line("selftest-export-dialog: the photo was not copied: " + cec.message(), o.report);
        tidy();
        return 1;
    }
    {   // the GPS sample: a gradient with the camera's Make, Model and time, five GPS entries and a body serial number
        std::vector<float> rgb(size_t(64) * 48 * 3);
        for (int y = 0; y < 48; ++y)
            for (int x = 0; x < 64; ++x) {
                float* p = &rgb[(size_t(y) * 64 + x) * 3];
                p[0] = float(x) / 63, p[1] = float(y) / 47, p[2] = 0.4f;
            }
        const raw::ExifTags exif = {ascii_tag(true, 0x010F, "TESTMAKE"),
                                    ascii_tag(true, 0x0110, "TESTMODEL"),
                                    ascii_tag(false, 0x9003, "2026:11:14 10:20:30"),
                                    ascii_tag(false, 0xA431, "1234567"),
                                    gps_version(),
                                    gps_ascii(1, "N"),
                                    gps_rationals(2, {{35, 1}, {0, 1}, {1234, 100}}),
                                    gps_ascii(3, "E"),
                                    gps_rationals(4, {{139, 1}, {45, 1}, {5000, 100}})};
        WriteSpec s;
        s.icc_dir = data_dir() / "icc";
        s.exif = &exif;
        write_image(gps_jpg, rgb, 64, 48, s);
    }
    const auto cc0_before = listing(cc0);
    const auto stamp_before = config_stamp();
    const auto deadline = Clock::now() + std::chrono::seconds(850);
    std::string line = "selftest-export-dialog:";
    bool all = true;
    uint64_t photos0 = 0;   // the photo folders' bytes after the setup
    const auto check = [&](const char* name, bool ok, const std::string& why = {}) {
        const bool same = photos0 == 0 || tree_bytes(photos) == photos0;   // no_photo_folder_write, after every row
        ok = ok && same;
        const std::string w2 = why + (same ? "" : (why.empty() ? "" : ",") + std::string("photo_folder_changed"));
        line += std::string(" ") + name + (ok ? "=ok" : w2.empty() ? "=WRONG" : "=WRONG(" + w2 + ")");
        all = all && ok;
        print_line(std::string("selftest-export-dialog: ") + name + (ok ? " ok" : " WRONG " + w2), o.report);
    };
    struct Why {
        std::string s;
        void operator()(const char* part, bool ok) {
            if (!ok) s += std::string(s.empty() ? "" : ",") + part;
        }
    };

    std::vector<FrameTimes> seen;
    size_t errors = 0;
    std::optional<ExportDone> done;
    MainWindow w(/*activate=*/false);
    w.config_path = app_json;
    w.show_box = [](QMessageBox&) {};
    w.on_load_error = [&](const std::wstring&) { ++errors; };
    bool opened_reveal = false;
    w.reveal_in_explorer = [&](const fs::path&) { opened_reveal = true; };   // never the real Explorer
    start_on_film(w);
    if (!w.open_catalog(a, true) || !w.start_rendering(o.validate)) {
        print_line("selftest-export-dialog: " + (w.catalog() ? narrow(w.status()) : "catalog: " + narrow(w.catalog_problem())), o.report);
        w.close();
        tidy();
        return 1;
    }
    w.on_frame = [&seen](const FrameTimes& f) { seen.push_back(f); };
    w.on_export = [&](const ExportDone& d) { done = d; };
    w.show();
    cover_work_area(w);
    const auto fail_out = [&](const char* why) {
        print_line(std::string("selftest-export-dialog: ") + why, o.report);
        w.close();
        tidy();
        return 1;
    };
    if (!pump_until([&] { return w.renderer()->ready(); }, deadline)) return fail_out("not ready");
    w.import_files({cr2, gps_jpg});
    if (w.source().photos.size() != 2) return fail_out("the photos were not imported");
    const auto idle = [&] {   // no new frame for 700 ms
        const auto stop = Clock::now() + std::chrono::seconds(90);
        for (;;) {
            const size_t n = seen.size();
            settle(700);
            if (seen.size() == n) return true;
            if (Clock::now() > stop) return false;
        }
    };
    const auto loaded = [&] {
        const uint64_t g = w.generation();
        return pump_until([&] { return std::any_of(seen.begin(), seen.end(), [&](const FrameTimes& f) { return f.generation == g && f.kind == JobKind::Load; }) && w.adjustments().photo().has_value(); },
                          Clock::now() + std::chrono::seconds(90)) && idle();
    };
    const auto open_photo = [&](const fs::path& file, uint32_t copy) {   // the photo of the catalog's list with this file and copy number
        const auto& ps = w.source().photos;
        for (size_t i = 0; i < ps.size(); ++i)
            if (ps[i].copy == copy && ps[i].path.filename() == file.filename()) {
                w.show_index(i);
                return loaded();
            }
        return false;
    };
    w.set_mode(Mode::Develop);
    if (!open_photo(cr2, 0)) return fail_out("the photo did not load");

    // the Metadata section's value of the CR2 (what a person types in the right card), written to the catalog's metadata.json
    {
        PhotoMetadata m;
        m.keywords = {L"Japan > Kyoto", L"Night"};
        m.fields[size_t(MetaField::Title)] = L"Gion";
        m.fields[size_t(MetaField::Caption)] = L"Evening";
        m.fields[size_t(MetaField::Creator)] = L"홍길동";
        m.fields[size_t(MetaField::Copyright)] = L"(c) 2026 HB";
        m.fields[size_t(MetaField::City)] = L"Kyoto";
        try {
            const_cast<MetadataStore&>(w.metadata()).set({{w.photo(), m}});   // the window's own store: the export reads it
        } catch (const std::exception& e) {
            return fail_out((std::string("metadata: ") + e.what()).c_str());
        }
    }
    {   // one virtual copy of the CR2 (Ctrl+'), the master opened again
        send_key(w, Qt::CTRL | Qt::Key_Apostrophe);
        loaded();
        if (!open_photo(cr2, 1) || !open_photo(cr2, 0)) return fail_out("no virtual copy");
    }
    w.renderer()->export_write_hook_for_test = {};
    settle(600);
    const size_t steps0 = w.history().steps(), group0 = w.journal()->size();
    const uint64_t files0 = tree_json(a);
    photos0 = tree_bytes(photos);

    // ---- helpers of the rows
    const auto base = [&] {
        ExportSettings es;
        es.default_path = false;
        es.folder = outdir;
        return es;
    };
    // the export posted and waited for; nullopt: refused on the info line (nothing posted) or timed out
    bool timed_out = false;
    const auto run = [&](const fs::path& p, const ExportSettings& es, Collision c) -> std::optional<ExportDone> {
        done.reset();
        w.export_file(p, es, c, w.settings());
        if (!w.status_is(Str::StatusExporting)) return std::nullopt;
        if (!pump_until([&] { return done.has_value(); }, deadline)) {
            timed_out = true;
            return std::nullopt;
        }
        idle();
        return done;
    };
    const auto ok_done = [](const std::optional<ExportDone>& d) { return d && d->error.empty() && !d->skipped && fs::is_regular_file(d->path); };
    const auto text = [](const fs::path& f, const std::wstring& query) { return wic::read_text(f, query); };
    const auto is = [](const std::optional<std::wstring>& v, const wchar_t* want) { return v && *v == want; };
    const fs::path icc_dir = data_dir() / "icc";

    // ---- formats_agree: one picture in five formats (default settings: Metadata All)
    ExportSettings fmt_es = base();
    fmt_es.resize.ppi = 240;
    struct Out {
        const char* ext;
        ImageFormat f;
        int bits;
        fs::path file;
        Pix px;
    };
    std::vector<Out> outs = {{"jpg", ImageFormat::Jpeg, 8, {}, {}}, {"t8.tif", ImageFormat::Tiff, 8, {}, {}}, {"t16.tif", ImageFormat::Tiff, 16, {}, {}},
                             {"p8.png", ImageFormat::Png, 8, {}, {}}, {"p16.png", ImageFormat::Png, 16, {}, {}}};
    {
        Why why;
        for (Out& x : outs) {
            ExportSettings es = fmt_es;
            es.format = x.f, es.bits = x.bits;
            x.file = outdir / (std::wstring(L"fmt.") + widen(x.ext));
            const auto d = run(x.file, es, Collision::NewName);
            why((std::string("wrote_") + x.ext).c_str(), ok_done(d) && d->path == x.file);
            if (ok_done(d)) {
                x.px = read_pixels(x.file);
                why((std::string("read_") + x.ext).c_str(), x.px.ok);
                why((std::string("icc_") + x.ext).c_str(), wic::read_icc(x.file) == export_icc(file_space(es), icc_dir));
                why((std::string("dpi_") + x.ext).c_str(), std::abs(x.px.dpi - es.resize.ppi) < (x.f == ImageFormat::Png ? 0.1 : 0.01));   // PNG keeps whole pixels per metre (239.98 at 240)
            }
        }
        if (outs[0].px.ok && outs[2].px.ok && outs[4].px.ok && outs[1].px.ok && outs[3].px.ok) {
            const Out &j = outs[0], &t8 = outs[1], &t16 = outs[2], &p8 = outs[3], &p16 = outs[4];
            why("size", j.px.w == t8.px.w && j.px.w == t16.px.w && j.px.w == p8.px.w && j.px.w == p16.px.w && j.px.h == t8.px.h && j.px.h == t16.px.h &&
                            j.px.h == p8.px.h && j.px.h == p16.px.h && j.px.w == 6264 && j.px.h == 4180);
            why("p16_t16_equal", p16.px.wide && t16.px.wide && p16.px.v == t16.px.v);
            why("p8_t8_equal", !p8.px.wide && !t8.px.wide && p8.px.v == t8.px.v);
            why("8_vs_16", eight_vs_sixteen(t8.px, t16.px) && eight_vs_sixteen(p8.px, p16.px));
        } else {
            why("pixels", false);
        }
        check("formats_agree", why.s.empty() && !timed_out, why.s);
    }

    // ---- default_leaves_out: the CR2 has serial numbers; the default export has none of them, no GPS, and the Metadata section's Artist and Copyright only
    {
        Why why;
        const fs::path j = outdir / L"fmt.jpg";
        why("body_serial_absent", !text(j, q(kJ, L"/exif/{ushort=42033}")));
        why("lens_serial_absent", !text(j, q(kJ, L"/exif/{ushort=42037}")));
        why("gps_absent", !text(j, q(kJ, L"/gps/{ushort=0}")) && !text(j, q(kJ, L"/gps/{ushort=2}")) && !text(j, q(kJ, L"/{ushort=34853}")));
        why("artist_not_the_raw", !text(j, q(kJ, L"/{ushort=315}")));   // the creator is Korean: XMP only
        why("copyright_is_section", is(text(j, q(kJ, L"/{ushort=33432}")), L"(c) 2026 HB"));
        for (const fs::path& f : {outdir / L"fmt.t16.tif"}) {
            why("tif_serial_absent", !text(f, L"/ifd/exif/{ushort=42033}") && !text(f, L"/ifd/exif/{ushort=42037}"));
            why("tif_gps_absent", !text(f, L"/ifd/gps/{ushort=0}"));
        }
        ExportSettings es = base();
        es.leave_serials = false;   // GPS stays out; the serial numbers go in
        const fs::path f = outdir / L"serials.jpg";
        const auto d = run(f, es, Collision::NewName);
        why("serials_run", ok_done(d));
        if (ok_done(d)) {
            const auto s1 = text(f, q(kJ, L"/exif/{ushort=42033}")), s2 = text(f, q(kJ, L"/exif/{ushort=42037}"));
            why("serials_in", s1 && !s1->empty() && s2 && !s2->empty());
            why("gps_still_absent", !text(f, q(kJ, L"/gps/{ushort=0}")));
        }
        check("default_leaves_out", why.s.empty(), why.s);
    }

    // ---- metadata_read_back
    {
        Why why;
        struct Where {
            const char* name;
            const wchar_t* xmp;
            fs::path file;
        };
        for (const Where& x : {Where{"jpg", kJx, outdir / L"fmt.jpg"}, Where{"tif16", kTx, outdir / L"fmt.t16.tif"}, Where{"png8", kJx, outdir / L"fmt.p8.png"}}) {
            const std::wstring r = x.xmp;
            const auto film = text(x.file, r + L"{wstr=urn:otaru:film:1.0/}:Film");
            const auto subject = wic::read_list(x.file, r + L"dc:subject");
            const bool ok = is(text(x.file, r + L"dc:title"), L"Gion") && is(text(x.file, r + L"dc:description"), L"Evening") &&
                            is(text(x.file, r + L"dc:creator"), L"홍길동") && is(text(x.file, r + L"dc:rights"), L"(c) 2026 HB") &&
                            is(text(x.file, r + L"photoshop:City"), L"Kyoto") && film && !film->empty() &&
                            subject == (std::vector<std::wstring>{L"Japan", L"Kyoto", L"Night"});
            why(x.name, ok);
        }
        why("jpg_exif", is(text(outdir / L"fmt.jpg", L"/app1/ifd/{ushort=33432}"), L"(c) 2026 HB") && !text(outdir / L"fmt.jpg", L"/app1/ifd/{ushort=315}"));
        why("tif_exif", is(text(outdir / L"fmt.t16.tif", L"/ifd/{ushort=33432}"), L"(c) 2026 HB") && !text(outdir / L"fmt.t16.tif", L"/ifd/{ushort=315}"));
        check("metadata_read_back", why.s.empty(), why.s);
    }

    // ---- copy_shares_metadata: the virtual copy's file
    {
        Why why;
        if (open_photo(cr2, 1)) {
            ExportSettings es = base();
            es.tmpl = L"{name}_{copy}";
            const fs::path f = export_path(es, w.photo(), name_tokens(w.photo(), w.settings(), w.exif(), 1));
            const auto d = run(f, es, Collision::NewName);
            why("run", ok_done(d));
            why("name", f.stem().wstring().ends_with(L"_Copy_1"));
            if (ok_done(d)) why("title", is(text(d->path, std::wstring(kJx) + L"dc:title"), L"Gion"));
        } else {
            why("open_copy", false);
        }
        open_photo(cr2, 0);
        check("copy_shares_metadata", why.s.empty(), why.s);
    }

    // ---- gps_sample_leave_out
    {
        Why why;
        if (open_photo(gps_jpg, 0)) {
            const auto read = [&](const fs::path& f, bool want) {
                const auto serial = text(f, q(kJ, L"/exif/{ushort=42033}")), lat = text(f, q(kJ, L"/gps/{ushort=2}")), lon = text(f, q(kJ, L"/gps/{ushort=4}")),
                           ref = text(f, q(kJ, L"/gps/{ushort=1}"));
                if (!want) return !serial && !lat && !lon && !ref && !text(f, q(kJ, L"/gps/{ushort=0}"));
                return is(serial, L"1234567") && is(lat, L"35/1,0/1,1234/100") && is(lon, L"139/1,45/1,5000/100") && is(ref, L"N");
            };
            ExportSettings es = base();
            const fs::path f1 = outdir / L"gps_default.jpg", f2 = outdir / L"gps_on.jpg";
            const auto d1 = run(f1, es, Collision::NewName);
            es.leave_gps = false, es.leave_serials = false;
            const auto d2 = run(f2, es, Collision::NewName);
            why("run", ok_done(d1) && ok_done(d2));
            if (ok_done(d1) && ok_done(d2)) {
                why("default_out", read(f1, false));
                why("boxes_off_in", read(f2, true));
                why("camera_kept", is(text(f1, q(kJ, L"/{ushort=271}")), L"TESTMAKE"));
            }
        } else {
            why("open_gps", false);
        }
        open_photo(cr2, 0);
        check("gps_sample_leave_out", why.s.empty(), why.s);
    }

    // ---- copyright_only_none
    {
        Why why;
        ExportSettings es = base();
        es.include = MetaInclude::CopyrightOnly;
        const fs::path f1 = outdir / L"c_only.jpg";
        const auto d1 = run(f1, es, Collision::NewName);
        why("c_run", ok_done(d1));
        if (ok_done(d1)) {
            why("rights", is(text(f1, std::wstring(kJx) + L"dc:rights"), L"(c) 2026 HB"));
            why("no_title", !text(f1, std::wstring(kJx) + L"dc:title"));
            why("no_make", !text(f1, q(kJ, L"/{ushort=271}")));
        }
        es.include = MetaInclude::None;
        const fs::path f2 = outdir / L"none.jpg";
        const auto d2 = run(f2, es, Collision::NewName);
        why("n_run", ok_done(d2));
        if (ok_done(d2)) {
            why("no_make_none", !text(f2, q(kJ, L"/{ushort=271}")));
            why("no_xmp", !text(f2, std::wstring(kJx) + L"dc:title") && !text(f2, std::wstring(kJx) + L"dc:rights") && slurp(f2).find("ns.adobe.com/xap") == std::string::npos);
            why("icc_there", wic::read_icc(f2) == export_icc(ExportSpace::sRGB, icc_dir));
        }
        check("copyright_only_none", why.s.empty(), why.s);
    }

    // ---- writer_rechecks: a file made at the target name right before the writer looks
    {
        Why why;
        const ExportSettings es = base();
        const fs::path a1 = outdir / L"a.jpg", b1 = outdir / L"b.jpg";
        w.renderer()->export_write_hook_for_test = [&] { std::ofstream(a1, std::ios::binary) << "HOOK"; };
        const auto d1 = run(a1, es, Collision::NewName);
        w.renderer()->export_write_hook_for_test = {};
        why("new_name", ok_done(d1) && d1->path == outdir / L"a-2.jpg" && fs::is_regular_file(outdir / L"a-2.jpg"));
        why("made_file_kept", slurp(a1) == "HOOK");
        const auto before = names_in(outdir);
        w.renderer()->export_write_hook_for_test = [&] { std::ofstream(b1, std::ios::binary) << "HOOK"; };
        const auto d2 = run(b1, es, Collision::Skip);
        w.renderer()->export_write_hook_for_test = {};
        why("skipped", d2 && d2->skipped && d2->error == tr(Str::ErrorExportExists) && d2->path == b1);
        why("skip_wrote_nothing", slurp(b1) == "HOOK" && names_in(outdir).size() == before.size() + 1 && !fs::exists(outdir / L"b-2.jpg"));
        why("skip_no_explorer", !opened_reveal);
        check("writer_rechecks", why.s.empty(), why.s);
    }

    // ---- new_name_skips_missing_photo (task 3 review minor 3): a library photo whose file is gone from the disk still owns its name
    {
        Why why;
        const fs::path lib = outdir / L"Gone.jpg";
        w.originals()->add(normal_path(lib));
        why("not_on_disk", !fs::exists(lib));
        const auto d = run(lib, base(), Collision::NewName);
        why("second_name", ok_done(d) && d->path == outdir / L"Gone-2.jpg" && fs::is_regular_file(outdir / L"Gone-2.jpg") && !fs::exists(lib));
        check("new_name_skips_missing_photo", why.s.empty(), why.s);
    }

    // ---- overwrite_replaces_whole
    {
        Why why;
        ExportSettings es = base();
        const fs::path c = outdir / L"c.jpg";
        const auto d1 = run(c, es, Collision::NewName);
        const std::string bytes1 = slurp(c);
        es.quality = 50;
        const auto d2 = run(c, es, Collision::Overwrite);
        why("runs", ok_done(d1) && ok_done(d2) && d2->path == c);
        why("replaced", slurp(c) != bytes1 && slurp(c).size() < bytes1.size() && read_pixels(c).ok);
        bool leftover = false;
        for (const std::wstring& n : names_in(outdir))
            if (n.find(L".otaru-") != std::wstring::npos) leftover = true;
        why("no_leftover", !leftover);
        check("overwrite_replaces_whole", why.s.empty(), why.s);
    }

    // ---- overwrite_refuses_photo
    {
        Why why;
        const ExportSettings es = base();
        const std::string bytes = slurp(cr2);
        const auto d = run(cr2, es, Collision::Overwrite);
        why("refused", !d && w.status_is(Str::ErrorExportIsPhoto) && slurp(cr2) == bytes);
        const fs::path late = outdir / L"late.jpg";
        fs::copy_file(outdir / L"c.jpg", late, fs::copy_options::overwrite_existing);
        const std::string late_bytes = slurp(late);
        w.renderer()->export_write_hook_for_test = [&] { w.originals()->add(late); };   // the file becomes a photo of the library after the post
        const auto d2 = run(late, es, Collision::Overwrite);
        w.renderer()->export_write_hook_for_test = {};
        why("refused_late", d2 && d2->error == tr(Str::ErrorExportIsPhoto) && slurp(late) == late_bytes);
        // the file becomes a photo while the new one is being written: the check right before the swap
        const fs::path swap = outdir / L"swap.jpg";
        fs::copy_file(outdir / L"c.jpg", swap, fs::copy_options::overwrite_existing);
        const std::string swap_bytes = slurp(swap);
        const auto count = names_in(outdir).size();
        w.renderer()->export_swap_hook_for_test = [&] { w.originals()->add(swap); };
        const auto d3 = run(swap, es, Collision::Overwrite);
        w.renderer()->export_swap_hook_for_test = {};
        why("refused_swap", d3 && d3->error == tr(Str::ErrorExportIsPhoto) && slurp(swap) == swap_bytes && names_in(outdir).size() == count);
        check("overwrite_refuses_photo", why.s.empty(), why.s);
    }

    // ---- subfolder_made_on_export
    {
        Why why;
        ExportSettings es = base();
        es.subfolder_on = true, es.subfolder = L"Kyoto";
        const fs::path want = export_path(es, w.photo(), name_tokens(w.photo(), w.settings(), w.exif()));
        why("not_yet", !fs::exists(outdir / L"Kyoto") && want.parent_path() == outdir / L"Kyoto");
        ExportSettings big = es;
        big.subfolder = L"Refused";
        big.resize.mode = ResizeMode::LongEdge, big.resize.edge = 100000;
        const auto r = run(export_path(big, w.photo(), name_tokens(w.photo(), w.settings(), w.exif())), big, Collision::NewName);
        why("refused_no_folder", !r && w.status_is(Str::ErrorExportTooLarge) && !fs::exists(outdir / L"Refused"));
        ExportSettings rel = base();
        rel.folder = L"export_dialog_relative_folder";
        const auto r2 = run(export_path(rel, w.photo(), name_tokens(w.photo(), w.settings(), w.exif())), rel, Collision::NewName);
        why("relative_refused", !r2 && w.status_is(Str::ErrorExportFolder) && !fs::exists(fs::current_path() / rel.folder));
        const auto d = run(want, es, Collision::NewName);
        why("made", ok_done(d) && fs::is_directory(outdir / L"Kyoto") && d->path == want);
        check("subfolder_made_on_export", why.s.empty() && !timed_out, why.s);
    }

    // ---- plan 30 task 4: the dialog on the real window (Ctrl+E's choose_export; the dialog driven through drive_export_dialog, never exec'd, the same-name box through
    // ask_collision, the Explorer through the hook, the presets in a file of the build tree)
    {
        Why why;
        const ExportSettings was = w.export_settings();
        const fs::path presets_file = parent / (stem + L"-export-presets.json");
        w.export_presets_path = presets_file;
        w.reload_export_presets();
        // dialog_opens_with_last: the dialog opens with what the last export left in export_settings_; a cancel changes nothing, not even app.json
        ExportSettings last = base();
        last.tmpl = L"{name}_x", last.format = ImageFormat::Png, last.bits = 16, last.subfolder_on = true, last.subfolder = L"Kyoto";
        last.quality = 90, last.leave_gps = false, last.collision = Collision::Skip;
        w.set_export_settings(last);
        ExportSettings seen;
        bool opened = false;
        w.drive_export_dialog = [&](ExportDialog& d) {
            seen = d.settings();
            opened = true;
            d.reject();
        };
        const std::string json_before = slurp(app_json);
        w.choose_export();
        why("opens_with_last", opened && seen == last && !w.status_is(Str::StatusExporting));
        why("cancel_keeps_app_json", slurp(app_json) == json_before && w.export_settings() == last);
        // ask_box_answers: Ask on a name that is there asks; Skip keeps the file, New name writes -2 and reveals the real path once
        std::vector<fs::path> revealed;
        w.reveal_in_explorer = [&](const fs::path& p) { revealed.push_back(p); };
        const auto chosen = [&](ExportSettings es, Collision answer, int* asked, const wchar_t* name = L"box") -> std::optional<ExportDone> {
            es.default_path = false, es.folder = outdir, es.format = ImageFormat::Jpeg, es.bits = 8, es.open_after = true, es.tmpl = name;
            done.reset();
            w.set_export_settings(es);
            w.drive_export_dialog = [&](ExportDialog& d) { d.accept(); };
            w.ask_collision = [&](const fs::path&) {
                if (asked) ++*asked;
                return answer;
            };
            w.choose_export();
            w.drive_export_dialog = {};
            w.ask_collision = {};
            if (!w.status_is(Str::StatusExporting)) return std::nullopt;
            if (!pump_until([&] { return done.has_value(); }, deadline)) {
                timed_out = true;
                return std::nullopt;
            }
            idle();
            return done;
        };
        ExportSettings ask = base();
        ask.collision = Collision::Ask;
        int asked = 0;
        const auto first = chosen(ask, Collision::Skip, &asked);   // nothing there yet: no question, the file is written
        why("ask_no_clash", ok_done(first) && asked == 0 && first->path == outdir / L"box.jpg" && revealed.size() == 1 && revealed[0] == first->path);
        const std::string box_bytes = slurp(outdir / L"box.jpg");
        const auto skipped = chosen(ask, Collision::Skip, &asked);
        // Skip ends in choose_export: no job (never "Exporting...", nothing comes back), only the line
        why("ask_skip_line", w.status() == tr(Str::ErrorExportExists));
        idle();
        why("ask_skip", !skipped && !done && asked == 1 && revealed.size() == 1 && slurp(outdir / L"box.jpg") == box_bytes);
        const auto renamed = chosen(ask, Collision::NewName, &asked);
        why("ask_new_name", ok_done(renamed) && asked == 2 && renamed->path == outdir / L"box-2.jpg" && revealed.size() == 2 && revealed[1] == renamed->path);
        std::ofstream(outdir / L"box.jpg", std::ios::binary | std::ios::trunc) << "HOOK";
        const auto replaced = chosen(ask, Collision::Overwrite, &asked);
        why("ask_replace", ok_done(replaced) && asked == 3 && replaced->path == outdir / L"box.jpg" && slurp(outdir / L"box.jpg") != "HOOK" && revealed.size() == 3);
        ExportSettings skip_set = base();
        skip_set.collision = Collision::Skip;
        const auto skip_setting = chosen(skip_set, Collision::NewName, &asked);   // the setting says Skip: the box is not asked
        why("setting_skip", !skip_setting && !done && w.status() == tr(Str::ErrorExportExists) && asked == 3 && revealed.size() == 3);
        const auto fresh = chosen(skip_set, Collision::NewName, &asked, L"fresh");   // Skip as the setting, no file there: exported
        why("setting_skip_no_file", ok_done(fresh) && fresh->path == outdir / L"fresh.jpg" && asked == 3 && revealed.size() == 4);
        {   // Overwrite over a photo of the library (the imported JPEG): told, the dialog again, no job
            const std::string lib_bytes = slurp(gps_jpg);
            ExportSettings over = base();
            over.default_path = false, over.folder = gps_jpg.parent_path(), over.format = ImageFormat::Jpeg, over.bits = 8;
            over.tmpl = gps_jpg.stem().wstring(), over.collision = Collision::Overwrite, over.subfolder_on = false;
            done.reset();
            w.set_export_settings(over);
            int runs = 0, told = 0;
            w.drive_export_dialog = [&](ExportDialog& d) {
                d.tell_is_photo = [&] { ++told; };
                ++runs == 1 ? d.accept() : d.reject();
            };
            w.choose_export();
            w.drive_export_dialog = {};
            idle();
            why("overwrite_photo_from_dialog", runs == 2 && told == 1 && !done && !w.status_is(Str::StatusExporting) && slurp(gps_jpg) == lib_bytes);
        }
        w.reveal_in_explorer = [&](const fs::path&) { opened_reveal = true; };
        // open_after_hook through export_chosen over an existing file (no dialog)
        {
            std::vector<fs::path> hooked;
            w.reveal_in_explorer = [&](const fs::path& p) { hooked.push_back(p); };
            ExportChoice c;
            c.settings = base();
            c.settings.open_after = true;
            c.path = outdir / L"box.jpg";
            c.decided = Collision::Skip;
            done.reset();
            w.export_chosen(c, w.settings());
            pump_until([&] { return done.has_value(); }, deadline);
            idle();
            why("hook_skip_never", done && done->skipped && hooked.empty());
            c.decided = Collision::NewName;
            done.reset();
            w.export_chosen(c, w.settings());
            pump_until([&] { return done.has_value(); }, deadline);
            idle();
            why("hook_new_name_once", ok_done(done) && hooked.size() == 1 && hooked[0] == outdir / L"box-3.jpg" && done->path == hooked[0]);
            w.reveal_in_explorer = [&](const fs::path&) { opened_reveal = true; };
        }
        // app_json_export_object: "export" is one object, the six old keys are not written
        {
            const std::string text = slurp(app_json);
            why("app_json_export_object", text.find("\"export\"") != std::string::npos && text.find("export_template") == std::string::npos &&
                                              text.find("export_color_space") == std::string::npos && text.find("export_resize") == std::string::npos &&
                                              text.find("export_keep_grain_size") == std::string::npos && text.find("export_default_path") == std::string::npos &&
                                              text.find("export_open_folder") == std::string::npos);
            const AppConfig back = load_app_config(app_json);
            why("app_json_reads_back", back.export_settings == w.export_settings());
        }
        // preset_survives_restart: a preset added in the dialog is in the file and in a store opened again
        w.set_export_settings(base());
        ExportSettings printed;
        w.drive_export_dialog = [&](ExportDialog& d) {
            d.ask_preset_name = [] { return std::optional<std::wstring>(L"Print"); };
            ExportSettings s = d.settings();
            s.format = ImageFormat::Tiff, s.bits = 16, s.space = ExportSpace::AdobeRGB;
            d.set_settings(s);
            printed = d.settings();
            if (QPushButton* add = d.findChild<QPushButton*>(QStringLiteral("preset_add"))) add->click();
            d.reject();
        };
        w.choose_export();
        w.drive_export_dialog = {};
        w.reload_export_presets();   // as after a restart
        why("preset_survives_restart", w.export_presets().list().size() == 1 && w.export_presets().list()[0].name == L"Print" &&
                                           w.export_presets().list()[0].settings == printed && fs::is_regular_file(presets_file));
        // Export does not accept a folder that is not a full path (export_file's own refusal and its no-folder are refused_no_folder above)
        {
            ExportSettings rel = base();
            rel.default_path = false, rel.folder = L"export_dialog_relative_folder_t4";
            w.set_export_settings(rel);
            bool refused = false;
            w.drive_export_dialog = [&](ExportDialog& d) {
                d.accept();
                refused = d.result() != QDialog::Accepted;
            };
            w.choose_export();
            w.drive_export_dialog = {};
            why("relative_not_accepted", refused && !fs::exists(fs::current_path() / rel.folder));
        }
        std::error_code pec;
        fs::remove(presets_file, pec);
        w.export_presets_path.clear();
        w.reload_export_presets();
        w.set_export_settings(was);
        check("dialog_on_window", why.s.empty() && !timed_out, why.s);
    }

    // ---- no_undo_step, user_data_untouched
    {
        Why why;
        why("history", w.history().steps() == steps0);
        why("journal", w.journal()->size() == group0);
        why("records", tree_json(a) == files0);
        check("no_undo_step", why.s.empty(), why.s);
        check("user_data_untouched", config_stamp() == stamp_before && listing(cc0) == cc0_before && !opened_reveal);
    }

    // ---- perf: Metadata All against None, JPEG Original
    {
        PhotoMetadata full;   // R18 I4's load: all eight texts and five keywords (the rows above are done with the smaller one)
        full.keywords = {L"Japan > Kyoto", L"Night", L"Street", L"Film", L"Gion > Hanamikoji"};
        const wchar_t* texts[kMetaFieldCount] = {L"Gion", L"Evening on the street", L"홍길동", L"(c) 2026 HB", L"Hanamikoji", L"Kyoto", L"Kyoto Prefecture", L"Japan"};
        for (size_t i = 0; i < kMetaFieldCount; ++i) full.fields[i] = texts[i];
        try {
            const_cast<MetadataStore&>(w.metadata()).set({{w.photo(), full}});
        } catch (const std::exception& e) {
            return fail_out((std::string("metadata: ") + e.what()).c_str());
        }
        const auto median = [](std::vector<double> v) {
            std::sort(v.begin(), v.end());
            return v[v.size() / 2];
        };
        std::vector<double> all_ms, none_ms;
        for (int i = 0; i < 3; ++i)
            for (MetaInclude inc : {MetaInclude::All, MetaInclude::None}) {
                ExportSettings es = base();
                es.include = inc;
                const fs::path f = outdir / (std::wstring(L"perf_") + (inc == MetaInclude::All ? L"all" : L"none") + std::to_wstring(i) + L".jpg");
                const auto d = run(f, es, Collision::NewName);
                (inc == MetaInclude::All ? all_ms : none_ms).push_back(ok_done(d) ? d->total_ms : 1e9);
            }
        const double a_ms = median(all_ms), n_ms = median(none_ms);
        print_line(std::format("selftest-export-dialog: perf: meta_all_ms={:.1f} meta_none_ms={:.1f} all_over_none={:.3f}", a_ms, n_ms, a_ms / n_ms), o.report);
        check("perf_ran", a_ms < 1e8 && n_ms < 1e8 && errors == 0);
    }

    print_line(line, o.report);
    w.on_export = {};
    w.close();
    tidy();
    return all ? 0 : 1;
}

}  // namespace otaru::app
