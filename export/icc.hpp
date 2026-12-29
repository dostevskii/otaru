#pragma once
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string_view>
#include <vector>

namespace otaru {

// ICC v2.1 matrix/TRC display profile "sRGB IEC61966-2.1" (primaries Bradford-adapted to the PCS D50, 1024-entry curv),
// 2,524 bytes. Generated in code; the bytes are identical on every run (fixed date).
std::vector<uint8_t> icc_srgb_v2();

// The export colour spaces (P10-R23). ProPhotoRGB is 16-bit only (the writers refuse it for JPEG).
// Rec709G24: BT.709 primaries, D65, a pure 2.4 power.
enum class ExportSpace { sRGB, DisplayP3, AdobeRGB, ProPhotoRGB, Rec709G24 };
// "sRGB" | "Display P3" | "Adobe RGB (1998)" | "ProPhoto RGB" = RenderSettings::output_space = spektrafilm
// io.output_color_space (colour's names); "Rec.709 Gamma 2.4" is OTARU's own
std::string_view colour_name(ExportSpace s);
std::optional<ExportSpace> export_space_from(std::string_view colour_name);   // exactly one of these names, else none
// The space the photo is rendered in for a file in s: s itself, sRGB for Rec709G24 (the same primaries: the finished picture is
// re-encoded when it is written, so that it is the picture on the screen).
constexpr ExportSpace render_space(ExportSpace s) { return s == ExportSpace::Rec709G24 ? ExportSpace::sRGB : s; }
// The profile embedded for s (P10-R24): sRGB -> icc_srgb_v2() (as before); Rec709G24 -> made in the same way with its curve; the others -> the bytes of icc_dir /
// "saucecontrol/DisplayP3-v2-micro.icc" | "ellelstone/ClayRGB-elle-V2-g22.icc" (spektrafilm utils/io.py:131-148@28bf883)
// | "saucecontrol/ProPhoto-v2-micro.icc" (controller ruling 2026-11-20: not upstream's LargeRGB-elle-V2-g18, a pure gamma
// 1.8 that mis-decodes ROMM's linear toe below 1/512; saucecontrol's 62-entry curve follows ROMM to 6.9e-5).
// icc_dir = data_dir() / "icc". std::runtime_error when the file cannot be read (or is empty).
std::vector<uint8_t> export_icc(ExportSpace s, const std::filesystem::path& icc_dir);

}  // namespace otaru
