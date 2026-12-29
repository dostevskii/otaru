#include "export/xmp.hpp"

#include "engine/paths.hpp"

#include <windows.h>

#include <charconv>
#include <cmath>

namespace otaru {
namespace {

// UTF-8, XML-escaped, control characters (and the DEL, U+FFFE, U+FFFF: not allowed in XML 1.0) out. "" when nothing is left.
std::string text(const std::wstring& w) {
    std::wstring kept;
    for (wchar_t c : w)
        if (c >= 0x20 && c != 0x7F && c != 0xFFFE && c != 0xFFFF) kept += c;
    std::string out;
    for (char c : utf8_of(kept)) switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        case '\'': out += "&apos;"; break;
        default: out += c;
        }
    return out;
}

void simple(std::string& out, const char* name, const std::wstring& v) {
    const std::string t = text(v);
    if (!t.empty()) out += std::string("<") + name + ">" + t + "</" + name + ">\n";
}
void alt(std::string& out, const char* name, const std::wstring& v) {
    const std::string t = text(v);
    if (!t.empty()) out += std::string("<") + name + "><rdf:Alt><rdf:li xml:lang=\"x-default\">" + t + "</rdf:li></rdf:Alt></" + name + ">\n";
}
void minutes(std::string& out, const char* name, const std::optional<double>& v) {
    if (!v || !std::isfinite(*v)) return;
    char buf[40];
    const auto r = std::to_chars(buf, buf + sizeof buf, *v);   // the shortest text that reads back: 6.5, 4
    out += std::string("<") + name + ">" + std::string(buf, r.ptr) + "</" + name + ">\n";
}

// The properties; "" when there is none.
std::string body(const XmpFields& f) {
    std::string b;
    alt(b, "dc:title", f.title);
    alt(b, "dc:description", f.caption);
    if (const std::string c = text(f.creator); !c.empty()) b += "<dc:creator><rdf:Seq><rdf:li>" + c + "</rdf:li></rdf:Seq></dc:creator>\n";
    alt(b, "dc:rights", f.copyright);
    std::string items;
    for (const std::wstring& s : f.subject)
        if (const std::string t = text(s); !t.empty()) items += "<rdf:li>" + t + "</rdf:li>";
    if (!items.empty()) b += "<dc:subject><rdf:Bag>" + items + "</rdf:Bag></dc:subject>\n";
    simple(b, "Iptc4xmpCore:Location", f.location);
    simple(b, "photoshop:City", f.city);
    simple(b, "photoshop:State", f.state);
    simple(b, "photoshop:Country", f.country);
    simple(b, "photoshop:DateCreated", f.date_created);
    simple(b, "tiff:Make", f.make);
    simple(b, "tiff:Model", f.model);
    simple(b, "otaru:Film", f.film);
    simple(b, "otaru:Print", f.print);
    minutes(b, "otaru:FilmDevelopmentMinutes", f.film_minutes);
    minutes(b, "otaru:PrintDevelopmentMinutes", f.print_minutes);
    return b;
}

}  // namespace

bool XmpFields::empty() const { return body(*this).empty(); }

std::string xmp_packet(const XmpFields& f) {
    const std::string b = body(f);
    if (b.empty()) return {};
    return "<?xpacket begin=\"\xEF\xBB\xBF\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>\n"
           "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\">\n"
           "<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">\n"
           "<rdf:Description rdf:about=\"\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\""
           " xmlns:photoshop=\"http://ns.adobe.com/photoshop/1.0/\""
           " xmlns:Iptc4xmpCore=\"http://iptc.org/std/Iptc4xmpCore/1.0/xmlns/\""
           " xmlns:tiff=\"http://ns.adobe.com/tiff/1.0/\" xmlns:otaru=\"urn:otaru:film:1.0/\">\n" +
           b +
           "</rdf:Description>\n"
           "</rdf:RDF>\n"
           "</x:xmpmeta>\n"
           "<?xpacket end=\"w\"?>";
}

}  // namespace otaru
