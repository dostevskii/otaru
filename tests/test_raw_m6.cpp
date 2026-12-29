#include "check.hpp"
#include "raw/raw_decode.hpp"
#include <array>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <string>

namespace fs = std::filesystem;
using namespace otaru::raw;

static const ExifTag* find(const ExifTags& t, bool ifd0, uint16_t id) {
    for (const auto& e : t)
        if (e.ifd0 == ifd0 && e.id == id) return &e;
    return nullptr;
}
static std::string ascii(const ExifTag* t) {
    if (!t || t->type != 2) return "<missing>";
    std::string s(t->raw.begin(), t->raw.end());
    return s.substr(0, s.find('\0'));
}
static uint32_t u32(const ExifTag& t, size_t off) {
    uint32_t v = 0;
    for (size_t i = 0; i < 4; ++i) v |= uint32_t(t.raw[off + i]) << (8 * (t.little_endian ? i : 3 - i));
    return v;
}
static bool rational(const ExifTag* t, uint32_t num, uint32_t den) {
    return t && t->type == 5 && t->count == 1 && t->raw.size() == 8 && u32(*t, 0) == num && u32(*t, 4) == den;
}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: test_raw_m6 <raw dir>\n";
        return 2;
    }
    const fs::path dir = argv[1];

    struct Case { const char* stem; int flip; double x, y; };
    const Case cases[] = {{"_DSC3615", 0, 0.34157, 0.35906}, {"_DSC5615", 5, 0.33954, 0.35736},
                          {"_DSC3772", 5, 0.40204, 0.39518}, {"_DSC7166", 0, 0.42288, 0.40699}};
    for (const auto& c : cases) {
        const fs::path f = dir / (std::string(c.stem) + ".ARW");
        const Preview p = read_preview(f);
        CHECK_EQ(p.width, 4240);
        CHECK_EQ(p.height, 2832);
        CHECK_EQ(p.flip, c.flip);
        CHECK_EQ(p.bgra.size(), size_t(4240) * 2832 * 4);
        bool alpha = true;
        for (size_t i = 3; i < p.bgra.size(); i += 4)
            if (p.bgra[i] != 255) { alpha = false; break; }
        CHECK(alpha);

        const LinearImage img = decode_as_shot(f);
        CHECK_NEAR(img.as_shot_xy[0], c.x, 6e-6);
        CHECK_NEAR(img.as_shot_xy[1], c.y, 6e-6);
        std::cout << c.stem << " as_shot_xy " << img.as_shot_xy[0] << " " << img.as_shot_xy[1] << " exif tags " << img.exif.size() << "\n";

        if (std::string(c.stem) == "_DSC3615") {
            const ExifTags& e = img.exif;
            CHECK_EQ(ascii(find(e, true, 0x010F)), std::string("SONY"));
            CHECK_EQ(ascii(find(e, true, 0x0110)), std::string("ILME-FX3"));
            CHECK_EQ(ascii(find(e, false, 0x9003)), std::string("2026:01:11 16:30:29"));
            CHECK_EQ(ascii(find(e, false, 0x9011)), std::string("+09:00"));
            CHECK_EQ(ascii(find(e, false, 0x9291)), std::string("607"));
            CHECK(rational(find(e, false, 0x829A), 1, 60));
            CHECK(rational(find(e, false, 0x829D), 28, 10));
            CHECK_EQ(ascii(find(e, false, 0xA434)), std::string("FE 24-70mm F2.8 GM II"));
            for (uint16_t id : {0xA431, 0xA435, 0xA420, 0xA430, 0x927C})
                CHECK(!find(e, false, id));
            for (uint16_t id : {0x013B, 0x8298, 0x8825})
                CHECK(!find(e, true, id));
            for (size_t i = 0; i < e.size(); ++i)
                for (size_t j = i + 1; j < e.size(); ++j)
                    CHECK(!(e[i].ifd0 == e[j].ifd0 && e[i].id == e[j].id));
        }
    }

    bool threw = false;
    try {
        read_preview(dir / "no_such_file.ARW");
    } catch (const RawError&) {
        threw = true;
    }
    CHECK(threw);
    return check_result();
}
