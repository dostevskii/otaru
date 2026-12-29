#include "check.hpp"
#include "cli/cli.hpp"
#include "engine/geometry.hpp"
#include "engine/npy.hpp"
#include "engine/settings_json.hpp"
#include "export/image_writer.hpp"
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

namespace fs = std::filesystem;
using otaru::cli::run;

static std::string u8(const fs::path& p) {
    const auto s = p.u8string();
    return std::string(s.begin(), s.end());
}

int main(int argc, char** argv) {
    if (argc < 3) {
        std::cerr << "usage: test_cli <raw dir> <scratch folder under the build tree>\n";
        return 2;
    }
    const fs::path dir = argv[1], scratch = argv[2];
    const std::string arw = u8(dir / "_DSC3615.ARW");
    const fs::path tmp = fs::temp_directory_path() / u8"otaru cli 한글";
    fs::remove_all(tmp);
    fs::create_directories(tmp);

    std::ostringstream o, e;
    CHECK_EQ(run({}, o, e), 2);
    CHECK_EQ(run({"bogus"}, o, e), 2);
    CHECK_EQ(run({"raw-info"}, o, e), 2);
    CHECK_EQ(run({"raw-info", arw, "extra"}, o, e), 2);

    {
        std::ostringstream io, ie;
        CHECK_EQ(run({"info"}, io, ie), 0);
        std::cout << io.str();
        CHECK(io.str().find("GPU: ") != std::string::npos);
        CHECK(io.str().find("LibRaw: 0.23.0-Snapshot202611") != std::string::npos);
        CHECK(io.str().find("(95 profiles)") != std::string::npos);   // 31 + Fotufilm 5 + SpektraLab 2 + negs 54 (P15d-R4) + OTARU's own 3
    }

    {
        std::ostringstream ro, re;
        CHECK_EQ(run({"raw-info", arw}, ro, re), 0);
        std::cout << ro.str();
        CHECK(ro.str().find("ILME-FX3") != std::string::npos);
    }
    {
        std::ostringstream ro, re;
        CHECK_EQ(run({"raw-info", u8(tmp / u8"없음.ARW")}, ro, re), 1);
        CHECK(!re.str().empty());
    }

    // cli_refuses_raw_folder: the input is deliberately a non-existent file in the RAW folder, so a
    // broken guard fails in decode (exit 1) before anything is written to the originals folder.
    const fs::path bad = dir / "otaru_should_not_exist.npy";
    CHECK_EQ(run({"decode", u8(dir / "otaru_no_such_input.ARW"), u8(bad)}, o, e), 2);
    CHECK(e.str().find("refusing to write into the RAW folder") != std::string::npos);
    CHECK(!fs::exists(bad));

    // R6: same folder through a different case and a "." component (temp folders only).
    fs::create_directories(tmp / "raw");
    std::ostringstream ao, ae;
    CHECK_EQ(run({"decode", u8(tmp / "raw" / "none.ARW"), u8(tmp / "RAW" / "." / "x.npy")}, ao, ae), 2);
    CHECK(!fs::exists(tmp / "raw" / "x.npy"));

    // decode into temp
    const fs::path out = tmp / u8"d 한글.npy";
    std::ostringstream dout, derr;
    CHECK_EQ(run({"decode", arw, u8(out)}, dout, derr), 0);
    std::cout << dout.str();
    CHECK(dout.str().find("decoded ") != std::string::npos);
    const auto a = otaru::read_npy(out);
    CHECK_EQ(a.shape.size(), 3u);
    CHECK_EQ(a.shape[2], size_t(3));
    CHECK(a.shape[1] > a.shape[0]);

    // cli_refuses_overwrite
    std::ostringstream oo, oe;
    CHECK_EQ(run({"decode", arw, u8(out)}, oo, oe), 2);
    CHECK(oe.str().find("refusing to overwrite") != std::string::npos);

    // cli_decode_codes (plan 17 task 3, P17-R12): an image file's own codes (uint16, upright) beside the linear decode; a RAW has none
    {
        const int gw = 16, gh = 12;
        std::vector<float> g(size_t(gw) * gh * 3);
        for (int y = 0; y < gh; ++y)
            for (int x = 0; x < gw; ++x) {
                const size_t i = (size_t(y) * gw + x) * 3;
                g[i] = 128 / 255.0f, g[i + 1] = 5 * y / 255.0f, g[i + 2] = 4 * x / 255.0f;
            }
        // The JPEG in its own folder: otaru-cli refuses to write into the input's folder (check_output).
        const fs::path jpg = tmp / "img" / "g.jpg", lin = tmp / u8"g 선형.npy", cod = tmp / u8"g 코드.npy";
        fs::create_directories(jpg.parent_path());
        otaru::write_jpeg8(jpg, g, gw, gh, 100, {});
        std::ostringstream co, ce;
        CHECK_EQ(run({"decode", u8(jpg), u8(lin), "--codes", u8(cod)}, co, ce), 0);
        CHECK(co.str().find("decoded 16x12 ") != std::string::npos);
        const auto a = otaru::read_npy(lin), c = otaru::read_npy(cod);
        CHECK(a.shape == std::vector<size_t>({12, 16, 3}) && c.shape == std::vector<size_t>({12, 16, 3}));
        double dev = 0;
        for (int y = 0; y < gh; ++y)
            for (int x = 0; x < gw; ++x)
                dev = std::max({dev, std::abs(c.at(size_t(y), size_t(x), 0) - 128), std::abs(c.at(size_t(y), size_t(x), 1) - 5 * y), std::abs(c.at(size_t(y), size_t(x), 2) - 4 * x)});
        CHECK(dev <= 6);   // a quality-100 JPEG of the gradient, in whole codes
        std::ostringstream ro, re;
        CHECK_EQ(run({"decode", u8(jpg), u8(lin), "--codes", u8(cod)}, ro, re), 2);   // both outputs exist: refused
        CHECK(re.str().find("refusing to overwrite") != std::string::npos);
        const fs::path never = tmp / "never.npy", never_codes = tmp / "never_codes.npy";
        std::ostringstream uo, ue;
        CHECK_EQ(run({"decode", arw, u8(never), "--codes", u8(never_codes)}, uo, ue), 2);   // a RAW has no codes: usage
        CHECK(ue.str().find("usage:") != std::string::npos && !fs::exists(never) && !fs::exists(never_codes));
    }
    // render: refusal in the RAW folder (non-existent input), before anything is decoded or written
    const fs::path bad_png = dir / "otaru_should_not_exist.png";
    {
        std::ostringstream ro, re;
        CHECK_EQ(run({"render", u8(dir / "otaru_no_such_input.ARW"), u8(bad_png)}, ro, re), 2);
        CHECK(re.str().find("refusing to write into the RAW folder") != std::string::npos);
        CHECK(!fs::exists(bad_png));
    }
    // render: strict options / output type (checked on a non-existent input: must be usage, exit 2)
    for (const std::vector<std::string>& a : std::vector<std::vector<std::string>>{
             {"render", u8(tmp / "none.ARW"), u8(tmp / "o.png"), "--bogus"},
             {"render", u8(tmp / "none.ARW"), u8(tmp / "o.png"), "--ev"},
             {"render", u8(tmp / "none.ARW"), u8(tmp / "o.png"), "--ev", "1x"},
             {"render", u8(tmp / "none.ARW"), u8(tmp / "o.jpg")},
             {"render", u8(tmp / "none.ARW")}}) {
        std::ostringstream ro, re;
        CHECK_EQ(run(a, ro, re), 2);
        CHECK(re.str().find("usage:") != std::string::npos);
        CHECK(!fs::exists(tmp / "o.png") && !fs::exists(tmp / "o.jpg"));
    }
    // --settings (non-existent input): a missing or invalid file fails before any decode; a missing value is usage.
    {
        const auto write = [&](const char* name, const char* text) {
            const fs::path f = tmp / name;
            std::ofstream(f) << text;
            return u8(f);
        };
        const std::string none = u8(tmp / "none.ARW"), o = u8(tmp / "o.png");
        std::ostringstream ro, re;
        CHECK_EQ(run({"render", none, o, "--settings", u8(tmp / "missing.json")}, ro, re), 1);
        CHECK(!re.str().empty());
        std::ostringstream ro2, re2;
        CHECK_EQ(run({"render", none, o, "--settings", write("bad.json", R"({"mist_bogus": 1})")}, ro2, re2), 1);
        CHECK(re2.str().find("mist_bogus") != std::string::npos);
        std::ostringstream ro3, re3;
        CHECK_EQ(run({"render", none, o, "--settings"}, ro3, re3), 2);
        CHECK(re3.str().find("usage:") != std::string::npos);
        CHECK(!fs::exists(tmp / "o.png"));

        // parse_render_options: the file first, then the flags on top of it wherever they stand.
        const std::string f = write("opts.json", R"({"exposure_ev": 1, "mist_active": true, "film": "kodak_ektar_100"})");
        const auto r = otaru::cli::parse_render_options({"--ev", "2", "--settings", f, "--no-auto-exposure"});
        CHECK(r.has_value());
        CHECK_EQ(r->settings.exposure_ev, 2.0);
        CHECK(r->settings.mist.active);
        CHECK_EQ(r->settings.film, "kodak_ektar_100");
        CHECK(!r->settings.auto_exposure);
        const auto r2 = otaru::cli::parse_render_options({"--settings", f, "--film", "kodak_portra_400", "--dump-taps", "d", "--timings"});
        CHECK(r2.has_value());
        CHECK_EQ(r2->settings.film, "kodak_portra_400");
        CHECK_EQ(r2->settings.exposure_ev, 1.0);
        CHECK(r2->dump_taps && r2->timings);
        CHECK_EQ(r2->dump_dir, "d");
        CHECK(!otaru::cli::parse_render_options({"--settings"}).has_value());
        CHECK(!otaru::cli::parse_render_options({"--ev", "x"}).has_value());

        // --output-gamut (P10-R2): oklch by default, cam16_classic on request; another name is a usage error.
        CHECK(r2->output_gamut == otaru::OutputGamut::Oklch);
        const auto g = otaru::cli::parse_render_options({"--output-gamut", "cam16_classic"});
        CHECK(g.has_value() && g->output_gamut == otaru::OutputGamut::Cam16Classic);
        const auto g2 = otaru::cli::parse_render_options({"--output-gamut", "cam16_classic", "--output-gamut", "oklch"});
        CHECK(g2.has_value() && g2->output_gamut == otaru::OutputGamut::Oklch);
        CHECK(!otaru::cli::parse_render_options({"--output-gamut", "jzazbz"}).has_value());
        CHECK(!otaru::cli::parse_render_options({"--output-gamut"}).has_value());
        for (const char* n : {"oklch", "cam16_classic"}) CHECK(otaru::output_gamut_name(otaru::output_gamut_from(n)) == n);
        std::ostringstream go, ge;
        CHECK_EQ(run({"render", none, o, "--output-gamut", "jzazbz"}, go, ge), 2);
        CHECK(ge.str().find("usage:") != std::string::npos && ge.str().find("--output-gamut") != std::string::npos);
        CHECK(!fs::exists(tmp / "o.png"));
    }
    // R11 refusals: non-existent input in a fresh in_dir; outputs in a different temp folder unless the case says otherwise.
    {
        const fs::path in_dir = tmp / "rin", out_dir = tmp / "rout";
        fs::create_directories(in_dir);
        fs::create_directories(out_dir);
        const std::string in_s = u8(in_dir / "none.ARW");
        auto refuse = [&](const std::vector<std::string>& a, const char* msg) {
            std::ostringstream ro, re;
            CHECK_EQ(run(a, ro, re), 2);
            CHECK(re.str().find(msg) != std::string::npos);
        };
        const std::string sep(1, static_cast<char>(fs::path::preferred_separator));
        // a. --dump-taps DIR that already exists
        refuse({"render", in_s, u8(out_dir / "o.png"), "--dump-taps", u8(out_dir)}, "refusing to overwrite");
        // b. trailing separator, folder not created
        refuse({"render", in_s, u8(out_dir / "o.png"), "--dump-taps", u8(in_dir / "newdir") + sep}, "RAW folder");
        CHECK(!fs::exists(in_dir / "newdir"));
        // c. nested, parent missing, then parent existing
        refuse({"render", in_s, u8(out_dir / "o.png"), "--dump-taps", u8(in_dir / "a" / "b")}, "RAW folder");
        CHECK(!fs::exists(in_dir / "a"));
        fs::create_directories(in_dir / "a");
        refuse({"render", in_s, u8(out_dir / "o.png"), "--dump-taps", u8(in_dir / "a" / "b")}, "RAW folder");
        CHECK(!fs::exists(in_dir / "a" / "b"));
        // g. ".." collapsing back onto the input folder itself
        for (const char* tail : {"/newdir/..", "/newdir/../"}) {
            std::ostringstream ro, re;
            CHECK_EQ(run({"render", in_s, u8(out_dir / "o.png"), "--dump-taps", u8(in_dir) + tail}, ro, re), 2);
            CHECK(re.str().find("refusing") != std::string::npos);
            std::cout << "dotdot refusal: " << re.str();
            CHECK(!fs::exists(in_dir / "newdir"));
            size_t n = 0;
            for (const auto& de : fs::directory_iterator(in_dir)) n += de.path().filename() == "a" ? 0 : 1;
            CHECK_EQ(n, size_t(0));   // only "a" (made above) is in rin
        }
        // d, e. output file under an existing subfolder
        fs::create_directories(in_dir / "sub");
        refuse({"render", in_s, u8(in_dir / "sub" / "x.png")}, "RAW folder");
        refuse({"decode", in_s, u8(in_dir / "sub" / "x.npy")}, "RAW folder");
        CHECK(!fs::exists(in_dir / "sub" / "x.png") && !fs::exists(in_dir / "sub" / "x.npy"));
        // f. relative paths from in_dir's parent
        const fs::path saved = fs::current_path();
        fs::current_path(tmp);
        refuse({"render", "rin/none.ARW", "rout/o.png", "--dump-taps", "rin/newdir/"}, "RAW folder");
        refuse({"decode", "rin/none.ARW", "rin/sub/x.npy"}, "RAW folder");
        fs::current_path(saved);
        CHECK(!fs::exists(in_dir / "newdir"));
    }
    // P2-R14: --film reaches load_profile before digest(); a path-like name fails there (non-existent input, temp folders).
    {
        const fs::path in_dir = tmp / "pin", out_dir = tmp / "pout";
        fs::create_directories(in_dir);
        fs::create_directories(out_dir);
        std::ostringstream ro, re;
        CHECK_EQ(run({"render", u8(in_dir / "none.ARW"), u8(out_dir / "o.png"), "--film", "..\\x"}, ro, re), 1);
        CHECK(re.str().find("unknown profile") != std::string::npos);
        CHECK(fs::is_empty(in_dir) && fs::is_empty(out_dir));
    }

    // render a real photo; --timings adds the phase breakdown and a full-precision ae= line on stderr only
    const fs::path png = tmp / u8"r 한글.png";
    {
        std::ostringstream ro, re;
        CHECK_EQ(run({"render", arw, u8(png), "--timings"}, ro, re), 0);
        std::cout << ro.str() << re.str();
        CHECK(ro.str().find("rendered 4256x2848 film=kodak_portra_400 print=kodak_portra_endura ae=") != std::string::npos);
        CHECK(ro.str().find("timings") == std::string::npos);
        // Each phase is a whole line name: "\n" + indent + name + the padding space (cli.cpp: top-level phases indent 2
        // and pad to 16, the render's own phases indent 4 and pad to 14), so "print_expose" cannot stand in for "expose".
        std::vector<std::string> phases{"timings (ms):\n", "\nae="};
        for (const char* p : {"profile_load", "decode", "gpu_init", "baked_load", "kernels", "configure", "render",
                              "write_png", "total"})
            phases.push_back(std::string("\n  ") + p + " ");
        for (const char* p : {"ae", "upload", "expose", "develop", "print_expose", "print_develop", "scan", "compress",
                              "encode", "readback"})
            phases.push_back(std::string("\n    ") + p + " ");
        for (const auto& phase : phases) {
            const bool found = re.str().find(phase) != std::string::npos;
            if (!found) std::cerr << "missing in --timings output: " << phase << "\n";
            CHECK(found);
        }
        CHECK(fs::exists(png) && fs::file_size(png) > 100000);
    }
    {
        std::ostringstream ro, re;
        CHECK_EQ(run({"render", arw, u8(png)}, ro, re), 2);
        CHECK(re.str().find("refusing to overwrite") != std::string::npos);
    }
    // --output-gamut reaches the render (P10-R2, Task 7 review): cam16_classic makes another file than the default
    // render above; written into the build-tree scratch folder, both removed by exact name
    {
        const fs::path classic = scratch / "classic.png";
        std::error_code ec;
        fs::remove(classic, ec);   // a run that stopped half-way
        fs::create_directories(scratch);
        std::ostringstream ro, re;
        CHECK_EQ(run({"render", arw, u8(classic), "--output-gamut", "cam16_classic"}, ro, re), 0);
        const auto read = [](const fs::path& f) {
            std::ifstream in(f, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        };
        const std::string oklch = read(png), cam16 = read(classic);
        CHECK(oklch.size() > 100000 && cam16.size() > 100000 && oklch != cam16);
        fs::remove(classic, ec);
        fs::remove(scratch, ec);   // only when empty
    }
    // cli_render_geometry (plan 15c task 3, P15c-R2): --settings' geometry is applied to the host input before the film. An identity geometry
    // is the render above to the byte; a crop (turn 1, 0.6 x 0.5) writes geometry_size; its ae= is the whole picture's (the same text as
    // the uncropped run); --dump-taps with a geometry is a usage error, before anything is read
    {
        const auto write_settings = [&](const char* name, const otaru::Geometry& g) {
            otaru::RenderSettings s;
            s.geometry = g;
            const fs::path f = tmp / name;
            std::ofstream(f) << otaru::render_settings_json(s).dump();
            return u8(f);
        };
        const auto read = [](const fs::path& f) {
            std::ifstream in(f, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        };
        const auto ae_of = [](const std::string& text) {
            const size_t i = text.find(" ae=");
            return i == std::string::npos ? std::string() : text.substr(i, text.find(' ', i + 4) - i);
        };
        const std::string identity_settings = write_settings("geo_identity.json", otaru::Geometry{});
        const otaru::Geometry crop{1, false, 0, 0.5, 0.5, 0.6, 0.5};
        const std::string crop_settings = write_settings("geo_crop.json", crop);
        const fs::path id_png = tmp / "geo_identity.png", crop_npy = tmp / "geo_crop.npy";
        std::ostringstream io, ie, co, ce;
        CHECK_EQ(run({"render", arw, u8(id_png), "--settings", identity_settings}, io, ie), 0);
        CHECK(read(id_png) == read(png));
        CHECK_EQ(run({"render", arw, u8(crop_npy), "--settings", crop_settings}, co, ce), 0);
        const otaru::PxSize want = otaru::geometry_size(4256, 2848, crop);
        const auto a = otaru::read_npy(crop_npy);
        CHECK(a.shape.size() == 3 && a.shape[0] == size_t(want.h) && a.shape[1] == size_t(want.w) && a.shape[2] == 3);
        CHECK(co.str().find("rendered " + std::to_string(want.w) + "x" + std::to_string(want.h) + " ") != std::string::npos);
        CHECK(!ae_of(io.str()).empty() && ae_of(co.str()) == ae_of(io.str()));
        std::ostringstream to, te;
        CHECK_EQ(run({"render", arw, u8(tmp / "geo_taps.npy"), "--settings", crop_settings, "--dump-taps", u8(tmp / "geo_taps")}, to, te), 2);
        CHECK(te.str().find("usage:") != std::string::npos && !fs::exists(tmp / "geo_taps.npy") && !fs::exists(tmp / "geo_taps"));
    }

    // bench: reads the input, prints key-value lines, writes nothing; a missing file exits 1 like render, bad usage 2.
    {
        const fs::path in_dir = tmp / "bench";
        fs::create_directories(in_dir);
        std::vector<float> px(64 * 48 * 3);
        for (size_t i = 0; i < px.size(); ++i) px[i] = 0.05f + 0.5f * float(i % 97) / 97.0f;
        const fs::path npy = in_dir / "scene.npy";
        otaru::write_npy(npy, {48, 64, 3}, px);
        // Task 4 review M6: a near-black frame meters past +20 EV; bench holds the stored AE to the settings' range
        // (configure would refuse ae_ev > 20)
        const fs::path black = in_dir / "black.npy";
        otaru::write_npy(black, {48, 64, 3}, std::vector<float>(64 * 48 * 3, 1e-9f));
        std::ostringstream ko, ke;
        CHECK_EQ(run({"bench", u8(black), "--runs", "1"}, ko, ke), 0);
        fs::remove(black);   // bench writes nothing: the folder holds scene.npy alone below
        std::ostringstream bo, be;
        CHECK_EQ(run({"bench", u8(npy), "--runs", "2"}, bo, be), 0);
        std::cout << bo.str() << be.str();
        const std::string text = "\n" + bo.str();
        for (const char* key : {"\nsize 64x48", "\nprofiles_ms=", "\nphase expose ", "\nwall_ms ", "\ngpu_busy_ms ", "\nscope expose/halation ",
                                "\nsubmits ", "\ndispatches ", "\ncopies ", "\ndevice_peak_mib ", "\nbudget_usage_mib ",
                                "\npeak_working_set_mib "})
            CHECK(text.find(key) != std::string::npos);
        const size_t set_line = text.find("\nphase set_input ");   // one set_input before each timed render_gpu
        CHECK(set_line != std::string::npos && text.find(" / ", set_line) < text.find('\n', set_line + 1));
        // --output-gamut reaches bench's pipeline (P10-R2, Task 7 review): the compress dispatch's profile label names
        // its shader
        CHECK(text.find("\nscope compress/compress_oklch ") != std::string::npos &&
              text.find("compress_cam16") == std::string::npos);
        std::ostringstream cbo, cbe;
        CHECK_EQ(run({"bench", u8(npy), "--runs", "1", "--output-gamut", "cam16_classic"}, cbo, cbe), 0);
        CHECK(cbo.str().find("\nscope compress/compress_cam16 ") != std::string::npos &&
              cbo.str().find("compress_oklch") == std::string::npos);
        size_t files = 0;
        for (const auto& de : fs::directory_iterator(in_dir)) files += de.is_regular_file() ? 1 : 0;
        CHECK_EQ(files, size_t(1));   // nothing written next to the input
        std::ostringstream mo, me;
        CHECK_EQ(run({"bench", u8(in_dir / "none.npy")}, mo, me), 1);
        CHECK(!me.str().empty());
        std::ostringstream ao2, ae2;
        CHECK_EQ(run({"bench"}, ao2, ae2), 2);
        CHECK_EQ(run({"bench", u8(npy), "--runs", "0"}, ao2, ae2), 2);
        CHECK_EQ(run({"bench", u8(npy), "--bogus", "1"}, ao2, ae2), 2);
        std::ostringstream dro, dre;   // bench --drag: the slider lines
        CHECK_EQ(run({"bench", u8(npy), "--drag", "print_exposure", "--steps", "3"}, dro, dre), 0);
        std::cout << dro.str() << dre.str();
        CHECK(dro.str().find("\ndrag print_exposure ") != std::string::npos);
        CHECK(dro.str().find("\ndrag_configure_ms ") != std::string::npos);
        CHECK_EQ(run({"bench", u8(npy), "--drag", "film"}, ao2, ae2), 2);
        CHECK_EQ(run({"bench", u8(npy), "--output-gamut", "jzazbz"}, ao2, ae2), 2);
        std::ostringstream cgo, cge;   // bench --output-gamut cam16_classic: the classic stage runs (P10-R2)
        CHECK_EQ(run({"bench", u8(npy), "--output-gamut", "cam16_classic", "--drag", "print_exposure", "--steps", "3"}, cgo, cge), 0);
        CHECK(cgo.str().find("\ndrag print_exposure ") != std::string::npos);
        std::ostringstream so, se;   // bench --size: the preview pipeline is measured
        CHECK_EQ(run({"bench", u8(npy), "--runs", "1", "--size", "32"}, so, se), 0);
        std::cout << so.str() << se.str();
        CHECK(so.str().starts_with("size 32x24\n"));
        for (const char* key : {"\nphase downscale ", "\nphase render ", "\nscope downscale/", "\ndevice_peak_mib ",
                                "\nscope compress/compress_oklch "})
            CHECK(so.str().find(key) != std::string::npos);
        std::ostringstream cso, cse;   // the preview pipeline too
        CHECK_EQ(run({"bench", u8(npy), "--runs", "1", "--size", "32", "--output-gamut", "cam16_classic"}, cso, cse),
                 0);
        CHECK(cso.str().find("\nscope compress/compress_cam16 ") != std::string::npos &&
              cso.str().find("compress_oklch") == std::string::npos);
        std::ostringstream sdo, sde;
        CHECK_EQ(run({"bench", u8(npy), "--size", "32", "--drag", "print_exposure", "--steps", "3"}, sdo, sde), 0);
        CHECK(sdo.str().starts_with("size 32x24\n"));
        CHECK_EQ(run({"bench", u8(npy), "--size", "0"}, ao2, ae2), 2);
    }

    {   // lut (plan 15 task 2): writes the .cube (33 by default, the settings' exposure), usage errors exit 2
        const fs::path sj = tmp / "s.json";
        std::ofstream(sj) << "{\"film\": \"kodak_portra_400\", \"exposure_ev\": 0.5}\n";
        const fs::path cube = tmp / u8"lut 한글.cube";
        const auto slurp = [](const fs::path& p) {
            std::ifstream f(p, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(f), {});
        };
        const auto rows = [](const std::string& t) {
            size_t n = 0;
            std::istringstream in(t);
            for (std::string l; std::getline(in, l);) n += !l.empty() && ((l[0] >= '0' && l[0] <= '9') || l[0] == '-');
            return n;
        };
        std::ostringstream lo, le;
        CHECK_EQ(run({"lut", u8(cube), "--settings", u8(sj)}, lo, le), 0);
        std::cout << lo.str() << le.str();
        const std::string text = slurp(cube);
        CHECK(text.find("\nLUT_3D_SIZE 33\n") != std::string::npos);
        CHECK(text.find("+0.50 EV") != std::string::npos);
        CHECK_EQ(rows(text), size_t(33 * 33 * 33));
        std::ostringstream xo, xe;
        CHECK_EQ(run({"lut", u8(cube), "--settings", u8(sj)}, xo, xe), 2);   // never overwrites
        CHECK(xe.str().find("refusing to overwrite") != std::string::npos);
        CHECK(slurp(cube) == text);
        const fs::path small = tmp / "small.cube";
        std::ostringstream so, se;
        CHECK_EQ(run({"lut", u8(small), "--settings", u8(sj), "--size", "5", "--input", "dwg_intermediate", "--output",
                      "rec709_g24", "--ev", "-1", "--output-gamut", "cam16_classic"}, so, se), 0);
        const std::string st = slurp(small);
        CHECK(st.find("\nLUT_3D_SIZE 5\n") != std::string::npos);
        CHECK(st.find("-1.00 EV") != std::string::npos && st.find("cam16_classic") != std::string::npos);
        CHECK_EQ(rows(st), size_t(125));
        const fs::path never = tmp / "never.cube";
        for (const std::vector<std::string>& bad : std::vector<std::vector<std::string>>{
                 {"lut", u8(never), "--settings", u8(sj), "--size", "7x"},
                 {"lut", u8(never), "--settings", u8(sj), "--size", "1"},
                 {"lut", u8(never), "--settings", u8(sj), "--input", "rec709"},
                 {"lut", u8(never), "--settings", u8(sj), "--output", "dwg_intermediate"},
                 {"lut", u8(never), "--settings", u8(sj), "--ev", "x"},
                 {"lut", u8(never), "--settings", u8(sj), "--output-gamut", "jzazbz"},
                 {"lut", u8(never), "--settings", u8(sj), "--bogus", "1"},
                 {"lut", u8(never)},
                 {"lut", u8(tmp / "never.txt"), "--settings", u8(sj)},
                 {"lut"}}) {
            std::ostringstream bo, be;
            CHECK_EQ(run(bad, bo, be), 2);
            CHECK(be.str().find("usage:") != std::string::npos);
        }
        CHECK(!fs::exists(never));
    }

    fs::remove_all(tmp);
    return check_result();
}
