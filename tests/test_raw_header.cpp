// raw_header (plan 14c task 5, P14c-R10): raw::read_header on the CC0 RAWs (read-only) is read_info plus the EXIF that
// decode_as_shot captures, without unpack; a file that is no RAW is a RawError.
// argv: <samples dir with manifest.json> <scratch dir under the build tree>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>

#include "check.hpp"
#include "raw/raw_decode.hpp"

namespace fs = std::filesystem;
using namespace otaru::raw;

static bool same_tags(const ExifTags& a, const ExifTags& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (a[i].ifd0 != b[i].ifd0 || a[i].id != b[i].id || a[i].type != b[i].type || a[i].count != b[i].count ||
            a[i].little_endian != b[i].little_endian || a[i].raw != b[i].raw)
            return false;
    return true;
}

int main(int argc, char** argv) {
    if (argc < 3) return 2;
    const fs::path samples = argv[1], scratch = argv[2];
    std::vector<fs::path> files;
    for (const auto& e : fs::directory_iterator(samples))
        if (e.is_regular_file() && e.path().extension() != L".json") files.push_back(e.path());
    std::sort(files.begin(), files.end());
    CHECK(files.size() >= 3);

    using clock = std::chrono::steady_clock;
    double header_ms = 0;
    size_t with_date = 0;
    for (const fs::path& f : files) {
        const auto t0 = clock::now();
        const RawHeader h = read_header(f);
        header_ms += std::chrono::duration<double, std::milli>(clock::now() - t0).count();
        const RawInfo i = read_info(f);
        CHECK(h.info.make == i.make && h.info.model == i.model && h.info.width == i.width && h.info.height == i.height &&
              h.info.flip == i.flip);
        const LinearImage img = decode_as_shot(f);
        CHECK(same_tags(h.exif, img.exif));
        bool date = false;
        for (const ExifTag& t : h.exif) date = date || (!t.ifd0 && t.id == 0x9003);
        with_date += date;
        if (!same_tags(h.exif, img.exif)) std::fprintf(stderr, "exif differs: %s\n", f.string().c_str());
        // plan 29 task 1: the as-shot light from the headers alone is the decode's (a paste of one white-balance row on a photo not open)
        const std::array<double, 2> xy = read_as_shot_xy(f);
        CHECK(xy == img.as_shot_xy);
        if (xy != img.as_shot_xy)
            std::fprintf(stderr, "as_shot_xy differs: %s header %.9f %.9f decode %.9f %.9f\n", f.string().c_str(), xy[0], xy[1], img.as_shot_xy[0],
                         img.as_shot_xy[1]);
    }
    std::printf("read_header: %zu files in %.1f ms (%.1f ms each), %zu with DateTimeOriginal\n", files.size(), header_ms,
                header_ms / double(files.size()), with_date);
    CHECK(with_date >= 1);

    // plan 30 task 3 (P30-R10): exif_cb's branches on one entry each, the tag as LibRaw gives it (GPS: tag | 0x50000, IFD0: (1 << 20) | tag)
    {
        const std::vector<uint8_t> rat3(24, 7), text{'S', 'N', '1', 0}, one{1, 0, 0, 0};
        auto kind = [&](int tag, int type, int count, const std::vector<uint8_t>& v, bool le = true) {
            return exif_entry_for_test(tag, type, count, v, le);
        };
        {   // a GPS entry: held, with gps true, never in exif
            const CapturedEntry c = kind(0x50002, 5, 3, rat3);
            CHECK(c.exif.empty());
            CHECK_EQ(c.held.size(), size_t(1));
            if (c.held.size() == 1) {
                const ExifTag& t = c.held[0];
                CHECK(t.gps && !t.ifd0 && t.id == 2 && t.type == 5 && t.count == 3 && t.raw == rat3 && t.little_endian);
            }
            CHECK(kind(0x50002, 5, 3, rat3, false).held.at(0).little_endian == false);
        }
        {   // the two serial numbers of the EXIF IFD: held; not when they sit in IFD0 or another IFD
            for (int id : {0xA431, 0xA435}) {
                const CapturedEntry c = kind(id, 2, 4, text);
                CHECK(c.exif.empty() && c.held.size() == 1);
                if (c.held.size() == 1) CHECK(!c.held[0].gps && !c.held[0].ifd0 && c.held[0].id == id && c.held[0].raw == text);
                CHECK(kind((1 << 20) | id, 2, 4, text).held.empty() && kind((1 << 20) | id, 2, 4, text).exif.empty());
                CHECK(kind((2 << 20) | id, 2, 4, text).held.empty());
            }
        }
        {   // an allow-listed tag still goes to exif only
            const CapturedEntry c = kind(0x9003, 2, 4, text);
            CHECK(c.exif.size() == 1 && c.held.empty());
            const CapturedEntry m = kind((1 << 20) | 0x010F, 2, 4, text);
            CHECK(m.exif.size() == 1 && m.exif[0].ifd0 && m.held.empty());
            CHECK(kind(0x50002, 5, 3, rat3).exif.empty());
        }
        {   // Artist, Copyright, owner name, MakerNote, unique id: neither list, in any IFD number
            for (int tag : {(1 << 20) | 0x013B, (1 << 20) | 0x8298, 0x013B, 0x8298, 0xA430, 0x927C, 0xA420, (1 << 20) | 0xA430, (1 << 20) | 0x927C,
                            (1 << 20) | 0x8825, 0x8825, (3 << 20) | 0x8298, (1 << 20) | 0xA420}) {
                const CapturedEntry c = kind(tag, 2, 4, text);
                CHECK(c.exif.empty() && c.held.empty());
            }
        }
        {   // too long (> 4096 bytes) and truncated values are not kept
            CHECK(kind(0x50002, 1, 5000, std::vector<uint8_t>(5000, 1)).held.empty());
            CHECK(kind(0x50002, 5, 3, std::vector<uint8_t>(8, 1)).held.empty());   // the stream ends before the 24 bytes
        }
    }

    // not a RAW: an empty file, a text file, a missing file
    fs::create_directories(scratch);
    const fs::path empty = scratch / L"empty.arw", text = scratch / L"text.arw";
    { std::ofstream(empty).flush(); }
    { std::ofstream(text) << "this is not a raw file\n"; }
    for (const fs::path& bad : {empty, text, scratch / L"missing.arw"}) {
        bool threw = false;
        try { read_header(bad); } catch (const RawError&) { threw = true; }
        CHECK(threw);
    }
    std::error_code ec;
    fs::remove(empty, ec);
    fs::remove(text, ec);
    return check_result();
}
