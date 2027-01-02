#pragma once
// The saved Standard Previews' own lossless format (plan 37 task 3; JPEG XL before it): 8-bit B,G,R,A with A = 255.
// A file: "OTP1", int32 width, int32 height, uint32 0; for every strip of 64 rows the byte lengths of its three streams (uint32 x 3); the streams.
// The strips do not depend on each other. A strip's streams are G, R - G, B - G; each value is predicted from its left, upper and
// upper left neighbours, and the differences are written as Rice codes, one 3-bit parameter for 16 values.
// Little-endian only. Any thread.
#include <cstdint>
#include <vector>

namespace otaru::app {

// bgra: w x h x 4 bytes, A ignored. Throws std::bad_alloc.
std::vector<uint8_t> encode_preview(const std::vector<uint8_t>& bgra, int w, int h);
// Throws std::runtime_error when the file is not a whole picture of exactly w x h. file is made longer while it is read.
std::vector<uint8_t> decode_preview(std::vector<uint8_t> file, int w, int h);

}  // namespace otaru::app
