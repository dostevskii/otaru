#pragma once
// Plan 30 task 3 (R9, R10): the metadata an export writes. export_metadata is the ONLY guard for Artist, Copyright, the serial numbers and GPS:
// the writer (export/image_writer.cpp) writes what it is given (it still blocks MakerNote, owner name, image unique id and the GPS pointer).
// Pure; Qt Core only through strings.hpp.
#include <optional>
#include <string>
#include <string_view>

#include "app/export_ui.hpp"
#include "app/info.hpp"
#include "app/metadata_store.hpp"
#include "engine/settings.hpp"
#include "raw/raw_decode.hpp"

namespace otaru::app {

// A text that may go in an EXIF ASCII field: not empty, every character 0x20..0x7E. Anything else (Korean, accents, control characters, DEL) goes to
// the XMP only (EXIF ASCII shows as garbage in other programs).
bool exif_ascii(std::wstring_view);

struct ExportMetaOut {
    std::optional<raw::ExifTags> exif;   // nullopt: no EXIF block (None); Png: always nullopt
    std::string xmp;                     // "": none; at most kXmpMax bytes
};
// R9. allowed / held: the photo's LinearImage exif and held; meta: MetadataStore::get(photo); s: the photo's settings (film and print info); e: the
// exif_summary of `allowed` (capture time). Make and Model for the XMP are read from `allowed`.
//   None: no EXIF, no XMP.
//   CopyrightOnly: EXIF holds the copyright when it is ASCII (else an empty list: OTARU's own four are the writer's), XMP holds dc:rights only; an empty copyright is
//     an empty EXIF list and no XMP. (Png: no EXIF.)
//   All: EXIF = `allowed` (only the allow-list's ids pass), the GPS entries of `held` when es.leave_gps is off, its serial numbers when es.leave_serials is off,
//     then Artist (creator), Copyright and ImageDescription (caption) when ASCII; XMP = the table of R9 (title, caption, creator, copyright, keywords flattened
//     "a > b" -> a, b with a repeat dropped by case, place, capture time, make, model, film and print info in English). A packet over kXmpMax loses
//     keywords from the end until it fits. Png: GPS and serial numbers are never written (no EXIF), and the XMP has none.
// A tag outside the lists above (MakerNote, owner name, image unique id, a copy of the file's own Artist or Copyright) is never passed on.
ExportMetaOut export_metadata(const ExportSettings& es, const raw::ExifTags& allowed, const raw::ExifTags& held, const PhotoMetadata& meta,
                              const RenderSettings& s, const ExifSummary& e);

}  // namespace otaru::app
