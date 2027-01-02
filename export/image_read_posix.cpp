// wic::read_text, read_list, read_icc for the tests: the written file taken apart here, with none of the writer's code
#include "engine/paths.hpp"
#include "export/image_writer.hpp"

#include <zlib.h>

#include <fstream>
#include <iterator>
#include <stdexcept>

namespace fs = std::filesystem;

namespace otaru::wic {
namespace {

std::string bytes_of(const fs::path& file) {
    std::ifstream f(file, std::ios::binary);
    if (!f) throw std::runtime_error("cannot open " + file.string());
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}
uint32_t le(const std::string& s, size_t at, int n) {
    uint32_t v = 0;
    for (int i = 0; i < n; ++i) v |= uint32_t(uint8_t(s.at(at + size_t(i)))) << (8 * i);
    return v;
}

// What follows `name` in the JPEG's first segment `marker` that begins with it; "" when there is none
std::string segment(const std::string& s, char marker, const std::string& name) {
    if (s.compare(0, 2, "\xFF\xD8") != 0) return {};
    for (size_t at = 2; at + 4 <= s.size() && s[at] == '\xFF' && s[at + 1] != '\xDA';) {
        const size_t n = size_t(uint8_t(s[at + 2])) << 8 | uint8_t(s[at + 3]);
        if (s[at + 1] == marker && s.compare(at + 4, name.size(), name) == 0) return s.substr(at + 4 + name.size(), n - 2 - name.size());
        at += 2 + n;
    }
    return {};
}
bool is_tiff(const std::string& s) { return s.compare(0, 4, std::string("II*\0", 4)) == 0; }

struct Value {
    int type = 0;
    uint32_t count = 0;
    size_t at = 0;
};
int unit(int type) { return type == 3 ? 2 : type == 4 ? 4 : type == 5 || type == 10 ? 8 : 1; }
std::optional<Value> entry(const std::string& t, size_t ifd, uint32_t id) {
    for (uint32_t i = 0, n = le(t, ifd, 2); i < n; ++i) {
        const size_t e = ifd + 2 + 12 * size_t(i);
        if (le(t, e, 2) != id) continue;
        Value v{int(le(t, e + 2, 2)), le(t, e + 4, 4), e + 8};
        if (size_t(v.count) * size_t(unit(v.type)) > 4) v.at = le(t, v.at, 4);
        return v;
    }
    return {};
}
std::string bytes_at(const std::string& t, uint32_t id) {   // a tag of IFD0
    const auto v = is_tiff(t) ? entry(t, le(t, 4, 4), id) : std::nullopt;
    return v ? t.substr(v->at, v->count) : "";
}
std::string text_of(const std::string& t, const Value& v) {
    if (v.type == 2) return t.substr(v.at, v.count).c_str();
    std::string s;
    for (uint32_t i = 0; i < v.count; ++i) {
        const size_t at = v.at + size_t(i) * size_t(unit(v.type));
        if (i) s += ',';
        if (v.type == 10) s += std::to_string(int32_t(le(t, at, 4))) + "/" + std::to_string(int32_t(le(t, at + 4, 4)));
        else if (v.type == 5) s += std::to_string(le(t, at, 4)) + "/" + std::to_string(le(t, at + 4, 4));
        else s += std::to_string(le(t, at, unit(v.type)));
    }
    return s;
}

// The text between `a` and `b`, from *from on, which moves to its end
std::string between(const std::string& s, const std::string& a, const std::string& b, size_t* from = nullptr) {
    size_t at = s.find(a, from ? *from : 0);
    const size_t end = at == s.npos ? at : s.find(b, at += a.size());
    if (from) *from = end;
    return end == s.npos ? "" : s.substr(at, end - at);
}
std::wstring wide_text(std::string s) {
    for (const auto& [name, c] : {std::pair{"&lt;", "<"}, {"&gt;", ">"}, {"&quot;", "\""}, {"&apos;", "'"}, {"&amp;", "&"}})
        for (size_t at = 0; (at = s.find(name, at)) != s.npos; ++at) s.replace(at, std::string(name).size(), c);
    return fs::path(s).wstring();   // from UTF-8
}

// The texts at `query`: one for a tag or a plain XMP property, the items of an rdf:Alt, Bag or Seq
std::vector<std::wstring> texts(const fs::path& file, std::wstring_view query) {
    std::string q = utf8_of(query), all = bytes_of(file);
    if (const size_t x = q.find("xmp/"); x != q.npos) {
        if (q.starts_with("/ifd")) all = bytes_at(all, 700);
        q = q.substr(x + 4);
        const std::string own = "{wstr=urn:otaru:film:1.0/}";
        if (q.starts_with(own)) q = "otaru" + q.substr(own.size());
        const std::string value = between(between(all, "<x:xmpmeta", "</x:xmpmeta>"), "<" + q + ">", "</" + q + ">");
        if (value.empty()) return {};
        if (value.find("<rdf:li") == value.npos) return {wide_text(value)};
        std::vector<std::wstring> items;
        for (size_t at = 0; (at = value.find("<rdf:li", at)) != value.npos;) items.push_back(wide_text(between(value, ">", "</rdf:li>", &at)));
        return items;
    }
    const std::string tiff = q.starts_with("/app1/") ? segment(all, '\xE1', std::string("Exif\0", 6)) : all;
    if (!is_tiff(tiff)) return {};
    size_t ifd = le(tiff, 4, 4);
    for (const auto& [name, id] : {std::pair{"/exif/", 0x8769u}, {"/gps/", 0x8825u}})
        if (q.find(name) != q.npos) {
            const auto v = entry(tiff, ifd, id);
            if (!v) return {};
            ifd = le(tiff, v->at, 4);
        }
    const auto v = entry(tiff, ifd, uint32_t(std::stoul(q.substr(q.find("{ushort=") + 8))));
    return v ? std::vector{fs::path(text_of(tiff, *v)).wstring()} : std::vector<std::wstring>{};
}

}  // namespace

std::optional<std::wstring> read_text(const fs::path& file, std::wstring_view query) {
    const auto t = texts(file, query);
    return t.empty() ? std::nullopt : std::optional(t[0]);
}
std::vector<std::wstring> read_list(const fs::path& file, std::wstring_view query) { return texts(file, query); }

std::vector<uint8_t> read_icc(const fs::path& file) {
    const std::string all = bytes_of(file);
    std::string icc = bytes_at(all, 34675);
    if (icc.empty()) icc = segment(all, '\xE2', std::string("ICC_PROFILE\0\1\1", 14));   // ours fit one segment
    if (const size_t at = all.find("iCCP"); icc.empty() && all.starts_with("\x89PNG") && at < 100000) {
        uint32_t n = 0;
        for (size_t i = at - 4; i < at; ++i) n = n << 8 | uint8_t(all[i]);
        const size_t z = all.find('\0', at + 4) + 2;   // after the name and the method
        uLongf size = 1 << 20;
        icc.resize(size);
        if (uncompress(reinterpret_cast<Bytef*>(icc.data()), &size, reinterpret_cast<const Bytef*>(&all[z]), uLong(at + 4 + n - z)) != Z_OK) return {};
        icc.resize(size);
    }
    return {icc.begin(), icc.end()};
}

}  // namespace otaru::wic
