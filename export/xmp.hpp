#pragma once
#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace otaru {

struct XmpFields {   // P30-R9's table; an empty text / list / nullopt is left out
    std::wstring title, caption, creator, copyright;
    std::vector<std::wstring> subject;   // dc:subject as given (the app flattens)
    std::wstring location, city, state, country;
    std::wstring date_created;           // "YYYY-MM-DDTHH:MM:SS[.fff]"
    std::wstring make, model;
    std::wstring film, print;
    std::optional<double> film_minutes, print_minutes;
    bool empty() const;   // true when xmp_packet(*this) is ""
};
// P30-R9: an XMP packet, UTF-8: <?xpacket begin="\xEF\xBB\xBF" id="W5M0MpCehiHzreSzNTczkc9d"?>, x:xmpmeta, one rdf:Description with the five
// namespaces (dc, photoshop, Iptc4xmpCore, tiff, otaru), <?xpacket end="w"?>; text XML-escaped (& < > " '), control characters out.
// "" when f.empty().
std::string xmp_packet(const XmpFields& f);
inline constexpr size_t kXmpMax = 65'000;   // P30-R9: the app trims to this

}  // namespace otaru
