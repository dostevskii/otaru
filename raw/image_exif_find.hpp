#pragma once
// Plan 17 task 3 fix round 1 (P17-R8): the finders of the EXIF block inside a JPEG, PNG or HEIC. Declared here only so a test can feed them
// bad bytes; image_decode.cpp is the one user. They read through a ByteSource with positioned, bounded reads (no memory map: a pulled card
// or a shrinking file must be an error, not a page fault). A finder never asks for bytes outside [0, size()), never throws for malformed
// bytes (it returns an empty block) and its cost is bounded by the bytes it is given; ByteSource::read throws RawError when the file
// cannot be read.
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace otaru::raw::detail {

struct ByteSource {
    virtual ~ByteSource() = default;
    virtual uint64_t size() const = 0;
    virtual void read(uint64_t offset, size_t length, uint8_t* out) const = 0;   // 0 <= offset, offset + length <= size()
};
using ByteVec = std::vector<uint8_t>;

ByteVec jpeg_exif_block(const ByteSource& s);   // the first APP1 "Exif\0\0": the TIFF block after it
ByteVec png_exif_block(const ByteSource& s);    // the eXIf chunk
ByteVec heic_exif_block(const ByteSource& s);   // meta/iinf: the Exif item; meta/iloc: its extent; the TIFF block after its 4-byte lead

// Bytes the files read through image_decode.cpp's FileSource since the program began (a test reads it before and after a call).
inline std::atomic<uint64_t> g_file_bytes_read{0};

}  // namespace otaru::raw::detail
