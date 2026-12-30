#include "check.hpp"
#include "engine/geometry.hpp"
#include "preview_check.hpp"
#include "raw/raw_decode.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <vector>

namespace fs = std::filesystem;
using namespace otaru::raw;

static void write_file(const fs::path& p, const char* data, size_t n) {
    std::ofstream f(p, std::ios::binary);
    f.write(data, static_cast<std::streamsize>(n));
}

template <class F>
static bool throws_raw_error(const fs::path& p, F fn) {
    try {
        fn(p);
    } catch (const RawError& e) {
        std::cout << "  RawError: " << e.what() << "\n";
        return true;
    } catch (...) {
    }
    return false;
}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: test_raw <raw dir>\n";
        return 2;
    }
    const fs::path dir = argv[1];
    const fs::path land = dir / "_DSC3615.ARW", port = dir / "_DSC5615.ARW";

    CHECK(libraw_version().starts_with("0.23.0-Snapshot202611"));
    std::cout << "libraw " << libraw_version() << "\n";

    const auto il = read_info(land), ip = read_info(port);
    std::cout << "land: " << il.make << " / " << il.model << " " << il.width << "x" << il.height
              << " flip=" << il.flip << "\n";
    std::cout << "port: " << ip.make << " / " << ip.model << " " << ip.width << "x" << ip.height
              << " flip=" << ip.flip << "\n";
    CHECK_EQ(il.make, std::string("Sony"));
    CHECK_EQ(il.model, std::string("ILME-FX3"));
    CHECK_EQ(il.flip, 0);
    CHECK(il.width > il.height);
    CHECK_EQ(ip.flip, 5);
    CHECK(ip.height > ip.width);

    // Thumbnails: the FX3's 1616x1080 JPEG (of its 1616x1080, 160x120 and 4240x2832, the smallest that covers 404 with
    // the RAW's shape) reduced by exactly 1/4 and turned upright. Timed as a thumbnail worker runs (COM held).
    {
        const ComApartment com;
        Preview tl, tp;
        double ms[2][3];
        for (int i = 0; i < 3; ++i) {
            const auto t0 = std::chrono::steady_clock::now();
            tl = read_thumbnail(land, 404);
            const auto t1 = std::chrono::steady_clock::now();
            tp = read_thumbnail(port, 404);
            const auto t2 = std::chrono::steady_clock::now();
            ms[0][i] = std::chrono::duration<double, std::milli>(t1 - t0).count();
            ms[1][i] = std::chrono::duration<double, std::milli>(t2 - t1).count();
        }
        CHECK(tl.width == 404 && tl.height == 270 && tl.flip == 0);
        CHECK(tp.width == 270 && tp.height == 404 && tp.flip == 0);
        {   // the grids' thumbnails: a portrait is 404 px wide, a landscape as before
            const Preview lw = read_thumbnail(land, 404, true), pw = read_thumbnail(port, 404, true);
            CHECK(lw.width == 404 && lw.height == 270 && lw.bgra == tl.bgra);
            CHECK(std::abs(pw.width - 404) <= 1 && std::abs(pw.height - 606) <= 2 && pw.flip == 0);
            CHECK_EQ(portrait_long_side(3000, 2000, 404), 404);
            CHECK_EQ(portrait_long_side(2000, 2000, 404), 404);
            CHECK_EQ(portrait_long_side(2000, 3000, 404), 606);
            CHECK_EQ(portrait_long_side(100, 9000, 404), 1010);   // 2.5 x at most
        }
        CHECK(tl.jpeg_width == 1616 && tl.jpeg_height == 1080 && tp.jpeg_width == 1616 && tp.jpeg_height == 1080);
        // Reference: the same JPEG decoded whole (long side 1616: nothing to reduce), 4x4 box average. B, G, R mean |diff|
        // <= 3.0 codes (an estimate: the DCT 1/4 reduction is not a box filter, F29; above it, stop and report).
        const Preview fl = read_thumbnail(land, 1616), fp = read_thumbnail(port, 1616);
        CHECK(fl.width == 1616 && fl.height == 1080 && fp.width == 1080 && fp.height == 1616);
        const double dl = box_diff(tl, fl), dp = box_diff(tp, fp);
        // The turn, checked apart from the library: read_preview (the 4240x2832 JPEG, not turned) turned here, box-averaged.
        const double ol = box_diff(tl, turn_by_hand(read_preview(land)));
        const double op = box_diff(tp, turn_by_hand(read_preview(port)));
        std::cout << "thumb land " << tl.width << "x" << tl.height << " ms " << ms[0][0] << " / " << ms[0][1] << " / " << ms[0][2]
                  << " diff " << dl << " vs-preview " << ol << "; port " << tp.width << "x" << tp.height << " ms " << ms[1][0]
                  << " / " << ms[1][1] << " / " << ms[1][2] << " diff " << dp << " vs-preview " << op << "\n";
        CHECK(dl <= 3.0);
        CHECK(dp <= 3.0);
        CHECK(ol <= 3.0);
        CHECK(op <= 3.0);
    }

    // raw_upright_public (plan 15c task 3): upright() is public; for flip 3, 5 and 6 it gives what the hand-written turn gives
    for (const int flip : {3, 5, 6}) {
        Preview s;
        s.width = 3, s.height = 2, s.flip = flip;
        for (int i = 0; i < 6; ++i) s.bgra.insert(s.bgra.end(), {uint8_t(i * 10), uint8_t(i * 10 + 1), uint8_t(i * 10 + 2), 255});
        const Preview u = upright(s), h = turn_by_hand(s);
        CHECK(u.flip == 0 && u.width == h.width && u.height == h.height);
        CHECK(u.bgra == h.bgra);
    }
    {   // the FX3 portrait (flip 5), as read_thumbnail turns it
        const Preview u = upright(read_preview(port)), h = turn_by_hand(read_preview(port));
        CHECK(u.width == h.width && u.height == h.height && u.bgra == h.bgra);
    }
    // as_shot_aspect: long : short, orientation-free (the same camera, a portrait and a landscape); 0 or at least 1
    std::cout << "as_shot_aspect land " << il.as_shot_aspect << " port " << ip.as_shot_aspect << "\n";
    CHECK(il.as_shot_aspect == 0 || il.as_shot_aspect >= 1);
    CHECK(il.as_shot_aspect == ip.as_shot_aspect);

    // preview_geometry_flip (plan 15c task 3, Review 2): a flip-6 preview turned upright and cropped as 8-bit lies on the same side, in the same
    // box, as the same picture turned by hand and cropped as float (codes within 1), for a plain crop and a straightened one
    {
        Preview s;
        s.width = 12, s.height = 8, s.flip = 6;
        for (int y = 0; y < s.height; ++y)
            for (int x = 0; x < s.width; ++x)
                s.bgra.insert(s.bgra.end(), {uint8_t(x * 20), uint8_t(y * 30), uint8_t(x * 10 + y * 10), 255});
        const Preview hand = turn_by_hand(s);   // 8 x 12, upright
        std::vector<float> f;
        for (size_t i = 0; i < hand.bgra.size(); ++i)
            if (i % 4 != 3) f.push_back(hand.bgra[i] / 255.0f);
        for (const otaru::Geometry& g : {otaru::Geometry{0, false, 0, 0.7, 0.3, 0.5, 0.4}, otaru::Geometry{1, true, 7, 0.5, 0.5, 0.5, 0.4}}) {
            const Preview u = upright(s);
            const std::vector<uint8_t> p8 = otaru::apply_geometry<uint8_t>(u.bgra, u.width, u.height, 4, g);
            const std::vector<float> pf = otaru::apply_geometry<float>(f, hand.width, hand.height, 3, g);
            const otaru::PxSize o = otaru::geometry_size(hand.width, hand.height, g);
            CHECK(p8.size() == size_t(o.w) * o.h * 4 && pf.size() == size_t(o.w) * o.h * 3);
            int worst = 0;
            for (size_t i = 0; i < size_t(o.w) * o.h; ++i)
                for (size_t c = 0; c < 3; ++c) worst = std::max(worst, std::abs(int(p8[i * 4 + c]) - int(std::lround(pf[i * 3 + c] * 255.0f))));
            CHECK(worst <= 1);
            CHECK(p8[3] == 255);
        }
    }

    const auto img = decode_as_shot(land);
    std::cout << "decoded land: " << img.width << "x" << img.height << "\n";
    CHECK_EQ(img.width, il.width);
    CHECK_EQ(img.height, il.height);
    const std::vector<float> imgf = aces_floats(img);
    CHECK_EQ(imgf.size(), size_t(img.width) * img.height * 3);
    double sum = 0;
    bool in_range = true;
    for (float v : imgf) {
        in_range = in_range && v >= 0.0f && v <= 1.0f;
        sum += v;
    }
    const double mean = imgf.empty() ? 0.0 : sum / double(imgf.size());
    std::cout << "mean = " << mean << "\n";
    CHECK(in_range);
    CHECK(mean > 0.001 && mean < 0.9);

    const auto pimg = decode_as_shot(port);
    std::cout << "decoded port: " << pimg.width << "x" << pimg.height << "\n";
    CHECK(pimg.height > pimg.width);
    CHECK_EQ(pimg.width, ip.width);
    CHECK_EQ(pimg.height, ip.height);

    // raw_unicode_path
    const fs::path tmp = fs::temp_directory_path() / u8"otaru 한글 경로";
    fs::remove_all(tmp);
    fs::create_directories(tmp);
    fs::copy_file(land, tmp / u8"사진.ARW", fs::copy_options::overwrite_existing);
    const auto iu = read_info(tmp / u8"사진.ARW");
    CHECK_EQ(iu.model, std::string("ILME-FX3"));

    // raw_rejects_bad_files
    {
        std::ifstream f(land, std::ios::binary);
        std::vector<char> head(4096);
        f.read(head.data(), 4096);
        write_file(tmp / "truncated.ARW", head.data(), 4096);
        const char txt[] = "not a raw";
        write_file(tmp / "text.ARW", txt, sizeof txt - 1);
        CHECK(throws_raw_error(tmp / "truncated.ARW", decode_as_shot));
        CHECK(throws_raw_error(tmp / "text.ARW", decode_as_shot));
        CHECK(throws_raw_error(tmp / "missing.ARW", decode_as_shot));
        // Names outside the ANSI code page (CP949): error text must still be a RawError.
        const fs::path odd_missing = tmp / u8"없음_📷_ệ.ARW";
        CHECK(throws_raw_error(odd_missing, decode_as_shot));
        CHECK(throws_raw_error(odd_missing, read_info));
        auto thumb = [](const fs::path& p) { return read_thumbnail(p, 404); };
        CHECK(throws_raw_error(tmp / "truncated.ARW", thumb));
        CHECK(throws_raw_error(tmp / "text.ARW", thumb));
        CHECK(throws_raw_error(tmp / "missing.ARW", thumb));
        CHECK(throws_raw_error(odd_missing, thumb));
    }

    // Reading a file whose name is outside the ANSI code page: info, the decode and the embedded JPEG (each opens the
    // file through LibRaw's wchar_t path) give what the same file gives under its ASCII name.
    {
        const fs::path odd = tmp / u8"사진_📷.ARW";
        fs::copy_file(land, odd, fs::copy_options::overwrite_existing);
        CHECK_EQ(read_info(odd).model, std::string("ILME-FX3"));
        const auto oimg = decode_as_shot(odd);
        CHECK_EQ(oimg.width, img.width);
        CHECK_EQ(oimg.height, img.height);
        CHECK(aces_floats(oimg) == imgf);
        const Preview op = read_preview(odd), lp = read_preview(land);
        std::cout << "non-ASCII path: decoded " << oimg.width << "x" << oimg.height << ", preview " << op.width << "x"
                  << op.height << "\n";
        CHECK(op.width > 0 && op.height > 0);
        CHECK_EQ(op.width, lp.width);
        CHECK_EQ(op.height, lp.height);
        CHECK(op.bgra == lp.bgra);
        CHECK(read_thumbnail(odd, 404).bgra == read_thumbnail(land, 404).bgra);
    }

    fs::remove_all(tmp);
    return check_result();
}
