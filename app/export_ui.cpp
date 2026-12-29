#include "app/export_ui.hpp"

#include <algorithm>
#include <cmath>
#include <cwctype>
#include <iterator>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "app/import_copy.hpp"   // free_name
#include "app/strings.hpp"

namespace otaru::app {

std::filesystem::path default_export_path(const std::filesystem::path& folder, const std::filesystem::path& photo) {
    std::filesystem::path name = photo.stem();
    name += ".jpg";
    return folder / name;
}

std::wstring_view format_folder(ImageFormat f) {
    return f == ImageFormat::Tiff ? L"Export_TIFF" : f == ImageFormat::Png ? L"Export_PNG" : L"Export_JPG";
}

std::filesystem::path default_export_dir(const std::filesystem::path& photo, ImageFormat f, bool use_default) {
    const std::filesystem::path folder = photo.parent_path();
    if (folder.empty()) return {};
    // a drive's root and a share root (\\server\share) have no parent
    // (\\server\share: libstdc++ reads it as a root directory plus "server", "share"; others as root name \\server plus "share": count the names)
    const std::wstring g = folder.wstring();   // as written: generic_wstring() folds the leading two separators
    const auto sep = [](wchar_t c) { return c == L'\\' || c == L'/'; };
    size_t names = 0;
    if (g.size() > 2 && sep(g[0]) && sep(g[1]) && g[2] != L'?')
        for (size_t i = 2; i < g.size(); ++i) names += !sep(g[i]) && (sep(g[i - 1]) || i == 2);
    const bool share_root = names >= 1 && names <= 2;
    const std::filesystem::path up = folder.has_relative_path() && !share_root ? folder.parent_path() : folder;
    return use_default ? up / format_folder(f) : up;
}

bool full_path(const std::filesystem::path& folder) {
    const std::wstring g = folder.wstring();
    const auto sep = [](wchar_t c) { return c == L'\\' || c == L'/'; };
    if (g.size() < 2 || !sep(g[0]) || !sep(g[1]) || (g.size() > 2 && (g[2] == L'?' || g[2] == L'.'))) return folder.is_absolute();
    const size_t end = g.find_first_of(L"\\/", 2);   // the server's name ends here; the share's name follows
    return end != std::wstring::npos && end > 2 && end + 1 < g.size() && !sep(g[end + 1]);
}

std::wstring seq_text(int start, size_t index, int digits) {
    std::wstring s = std::to_wstring(static_cast<unsigned long long>(std::max(start, 0)) + index);
    if (digits > 0 && s.size() < size_t(digits)) s.insert(0, size_t(digits) - s.size(), L'0');
    return s;
}

Mat3 bypass_matrix(const Baked& baked, double gain, const Mat3& wb) {
    const ColourSpace& srgb = baked.outputs.at("sRGB").space;
    Mat3 m = srgb.xyz_to_rgb * von_kries(baked.cat02, xy_to_XYZ(baked.aces.whitepoint), xy_to_XYZ(srgb.whitepoint)) *
             baked.aces.rgb_to_xyz * wb;
    for (auto& row : m.m)
        for (double& v : row) v *= gain;
    return m;
}

PxSize watermark_px(double size, PxSize png, PxSize frame) {
    if (png.w < 1 || png.h < 1 || frame.w < 1 || frame.h < 1) return {};
    const double aspect = double(png.h) / png.w;
    // the widest mark inside the frame: width <= frame.w and lround(width * aspect) <= frame.h
    int hi = std::min(frame.w, int(std::floor((double(frame.h) + 0.5) / aspect)));
    hi = std::max(hi, 1);
    const int lo = std::min(kWatermarkMinPx, hi);
    const int want = size > 0 ? int(std::lround(size * std::min(frame.w, frame.h))) : png.w;
    const int w = std::clamp(want, lo, hi);
    return {w, std::max(1, int(std::lround(w * aspect)))};
}

double watermark_size_ratio(int mark_w, PxSize frame) {
    const int s = std::min(frame.w, frame.h);
    return s > 0 ? double(mark_w) / s : 0;
}

int ratio_to_px(double ratio, int extent) { return int(std::lround(ratio * extent)); }
double px_to_ratio(int px, int extent) { return extent > 0 ? double(px) / extent : 0; }

PxRect watermark_rect(const ExportWatermark& wm, PxSize mark, PxSize frame) {
    const int dx = ratio_to_px(wm.x, frame.w), dy = ratio_to_px(wm.y, frame.h);
    PxRect r{0, 0, mark.w, mark.h};
    const bool bottom = wm.pos == WmPos::BottomLeft || wm.pos == WmPos::BottomRight || wm.pos == WmPos::BottomCentre;
    r.y = bottom ? frame.h - mark.h - dy : dy;
    switch (wm.pos) {
        case WmPos::TopLeft:
        case WmPos::BottomLeft: r.x = dx; break;
        case WmPos::TopRight:
        case WmPos::BottomRight: r.x = frame.w - mark.w - dx; break;
        case WmPos::BottomCentre: r.x = (frame.w - mark.w) / 2; break;
    }
    return r;
}

WmPos nearest_position(const PxRect& d, PxSize frame) {
    const double cx = d.x + d.w / 2.0, cy = d.y + d.h / 2.0;
    const bool low = cy >= frame.h / 2.0, left = cx < frame.w / 2.0;
    if (low && std::abs(cx - frame.w / 2.0) <= 0.05 * frame.w) return WmPos::BottomCentre;
    if (low) return left ? WmPos::BottomLeft : WmPos::BottomRight;
    return left ? WmPos::TopLeft : WmPos::TopRight;
}

std::optional<int> centre_snap(const PxRect& d, PxSize frame, int snap_px) {
    if (frame.w < 1 || d.w < 1) return std::nullopt;
    const int snapped = (frame.w - d.w) / 2;
    if (std::abs(2 * d.x + d.w - frame.w) > 2 * snap_px) return std::nullopt;   // |centre - middle| in half pixels
    return snapped;
}

ExportWatermark dropped_at(ExportWatermark wm, const PxRect& d, PxSize frame) {
    wm.pos = nearest_position(d, frame);
    const auto unit = [](double v) { return std::clamp(v, 0.0, 1.0); };
    const bool left = wm.pos == WmPos::TopLeft || wm.pos == WmPos::BottomLeft;
    const bool bottom = wm.pos == WmPos::BottomLeft || wm.pos == WmPos::BottomRight || wm.pos == WmPos::BottomCentre;
    if (wm.pos != WmPos::BottomCentre) wm.x = unit(px_to_ratio(left ? d.x : frame.w - (d.x + d.w), frame.w));
    wm.y = unit(px_to_ratio(bottom ? frame.h - (d.y + d.h) : d.y, frame.h));
    return wm;
}

bool export_size_allowed(int w, int h, std::pair<int, int> s) {
    if (s.first <= w && s.second <= h) return s.first >= 1 && s.second >= 1;   // not an enlargement: no cap
    return s.first >= 1 && s.second >= 1 && s.first <= kExportMaxSide && s.second <= kExportMaxSide &&
           1LL * s.first * s.second <= kExportMaxPixels;
}

std::pair<int, int> export_size(int w, int h, const ExportResize& r) {
    if (r.mode == ResizeMode::Original || w <= 0 || h <= 0) return {w, h};
    if (r.mode == ResizeMode::Canvas) return {r.canvas_w, r.canvas_h};
    if (r.no_enlarge) {
        ExportResize free = r;
        free.no_enlarge = false;
        const std::pair<int, int> out = export_size(w, h, free);
        return out.first > w || out.second > h ? std::pair{w, h} : out;
    }
    if (r.mode == ResizeMode::Megapixels || r.mode == ResizeMode::Percent) {   // plan 30 R8: one scale for both sides
        const double s = r.mode == ResizeMode::Percent ? r.percent / 100 : std::sqrt(r.megapixels * 1e6 / (double(w) * h));
        if (!(s > 0) || !std::isfinite(s)) return {w, h};
        const auto side = [&](int v) { return int(std::clamp(std::llround(std::min(double(v) * s, 2e9)), 1LL, 2'000'000'000LL)); };   // long is 32 bit here
        return {side(w), side(h)};
    }
    const double ppi = std::clamp(r.ppi, kPpiMin, kPpiMax);
    const auto px = [&](double v) {   // 0: no limit
        if (!(v > 0)) return 0.0;
        const double p = r.unit == SizeUnit::Px     ? v
                         : r.unit == SizeUnit::Inch ? v * ppi
                         : r.unit == SizeUnit::Cm   ? v * ppi / 2.54
                                                    : v * ppi / 25.4;
        return double(std::max(1L, std::lround(p)));
    };
    double lw = 0, lh = 0;   // the limit on the width and on the height
    if (r.mode == ResizeMode::WidthHeight) lw = px(r.width), lh = px(r.height);
    else if (r.mode == ResizeMode::Dimensions) (w >= h) ? (lw = px(r.width), lh = px(r.height)) : (lw = px(r.height), lh = px(r.width));   // width: the long side's limit
    else (r.mode == ResizeMode::LongEdge) == (w >= h) ? lw = px(r.edge) : lh = px(r.edge);
    // the side with the smaller scale limits (it may be above 1: the picture is enlarged); no limit at all is the original size
    const double sw = lw > 0 ? lw / w : HUGE_VAL, sh = lh > 0 ? lh / h : HUGE_VAL;
    if (sw == HUGE_VAL && sh == HUGE_VAL) return {w, h};
    if (sw <= sh) return {int(lw), int(std::max(1L, std::lround(double(h) * lw / w)))};
    return {int(std::max(1L, std::lround(double(w) * lh / h))), int(lh)};
}

std::pair<int, int> bordered_size(int w, int h, const BorderSettings& b, std::string_view film) {
    const BorderMargins m = border_margins(w, h, b, film);
    return {w + 2 * m.x, h + 2 * m.y};
}

int canvas_margin_px(const ExportResize& r) { return int(std::lround(std::min(r.canvas_w, r.canvas_h) * r.canvas_margin / 100)); }

std::array<uint8_t, 3> canvas_ground(const ExportResize& r, const BorderSettings& b) {
    if (b.style == (r.canvas_black ? "black" : "white") || (b.style == "slide" && !r.canvas_black)) return flat_border_colour(r.canvas_black);
    const uint8_t v = r.canvas_black ? 0 : 255;
    return {v, v, v};
}

std::pair<int, int> finished_size(int w, int h, const ExportResize& r, const BorderSettings& b, std::string_view film) {
    return r.mode == ResizeMode::Canvas ? std::pair{r.canvas_w, r.canvas_h} : bordered_size(w, h, b, film);
}

FramedSize framed_export_size(int w, int h, const ExportResize& r, const BorderSettings& b, std::string_view film) {
    if (r.mode == ResizeMode::Canvas && w > 0 && h > 0) {
        const int m = canvas_margin_px(r), room_w = std::max(1, r.canvas_w - 2 * m), room_h = std::max(1, r.canvas_h - 2 * m);
        const std::pair<int, int> total = bordered_size(w, h, b, film);
        const int side = std::max(total.first, total.second);
        const auto at = [&](int longest) {
            if (b.style != "none") return bordered_photo_size(w, h, longest, b, film);
            return std::pair{std::max(1, int(std::lround(double(w) * longest / side))), std::max(1, int(std::lround(double(h) * longest / side)))};
        };
        // one px more than the scale gives, then down until the border's own rounding fits
        for (int longest = int(std::min(double(room_w) / total.first, double(room_h) / total.second) * side) + 1;; --longest) {
            const std::pair<int, int> photo = at(std::max(1, longest)), all = bordered_size(photo.first, photo.second, b, film);
            if ((all.first <= room_w && all.second <= room_h) || longest <= 1) return {{r.canvas_w, r.canvas_h}, photo};
        }
    }
    if (b.style == "none") {
        const std::pair<int, int> out = export_size(w, h, r);
        return {out, out};
    }
    const auto framed = [&](std::pair<int, int> photo) { return bordered_size(photo.first, photo.second, b, film); };
    const std::pair<int, int> total = framed({w, h}), out = export_size(total.first, total.second, r);
    if (out == total) return {total, {w, h}};
    const int longest = std::max(out.first, out.second), shortest = std::min(out.first, out.second);
    std::pair<int, int> photo = bordered_photo_size(w, h, longest, b, film), file = framed(photo);
    if (r.mode == ResizeMode::ShortEdge)
        for (int d : {1, -1, 2, -2}) {
            if (std::min(file.first, file.second) == shortest) break;
            const std::pair<int, int> p = bordered_photo_size(w, h, longest + d, b, film), f = framed(p);
            if (std::min(f.first, f.second) == shortest) photo = p, file = f;
        }
    return {file, photo};
}

bool space_allowed(ExportSpace s, ImageFormat f, int bits) { return s != ExportSpace::ProPhotoRGB || (f != ImageFormat::Jpeg && bits == 16); }

int file_bits(const ExportSettings& es) { return es.format != ImageFormat::Jpeg && es.bits == 16 ? 16 : 8; }

ExportSpace file_space(const ExportSettings& es) {
    return space_allowed(es.space, es.format, file_bits(es)) ? es.space : ExportSpace::sRGB;
}

std::filesystem::path with_format(const std::filesystem::path& p, ImageFormat f, bool upper) {
    std::wstring ext = p.extension().wstring();
    for (wchar_t& c : ext) c = wchar_t(std::towlower(c));
    std::filesystem::path out = p;
    if (ext == L".jpg" || ext == L".jpeg" || ext == L".tif" || ext == L".tiff" || ext == L".png") out.replace_extension();
    const wchar_t* lower = f == ImageFormat::Tiff ? L".tif" : f == ImageFormat::Png ? L".png" : L".jpg";
    const wchar_t* capital = f == ImageFormat::Tiff ? L".TIF" : f == ImageFormat::Png ? L".PNG" : L".JPG";
    return out += upper ? capital : lower;
}

std::filesystem::path export_folder(const ExportSettings& es, const std::filesystem::path& photo) {
    std::filesystem::path dir = es.default_path ? default_export_dir(photo, es.format, true)
                                : es.folder.empty() ? default_export_dir(photo, es.format, false)
                                                    : es.folder;
    if (es.subfolder_on) {
        const std::wstring sub = export_name(es.subfolder, NameTokens{});   // cleaned like a file name; ".." and the like clean to nothing
        if (!sub.empty()) dir /= sub;
    }
    return dir;
}

std::filesystem::path export_path(const ExportSettings& es, const std::filesystem::path& photo, const NameTokens& t) {
    return export_folder(es, photo) / with_format(export_name(es.tmpl, t), es.format, es.ext_upper);
}

CollisionTarget collision_target(const std::filesystem::path& wanted, Collision decided,
                                 const std::function<bool(const std::filesystem::path&)>& taken) {
    if (decided == Collision::Ask) throw std::invalid_argument("the window answers Ask before the name is chosen");
    const auto claimed = [&](const std::filesystem::path& p) { return taken && taken(p); };
    std::error_code ec;
    if (!std::filesystem::exists(wanted, ec) && !claimed(wanted)) return {wanted, false, false};
    switch (decided) {
        case Collision::Overwrite: return {wanted, true, false};
        case Collision::Skip: return {wanted, false, true};
        default: return {free_name(wanted, claimed), false, false};   // the importer's rule (app/free_name.cpp); throws std::runtime_error past -9999
    }
}

std::wstring export_name(std::wstring_view tmpl, const NameTokens& t) {
    const std::pair<std::wstring_view, const std::wstring*> tokens[] = {
        {L"{name}", &t.name}, {L"{film}", &t.film}, {L"{paper}", &t.paper}, {L"{date}", &t.date},
        {L"{copy}", &t.copy}, {L"{seq}", &t.seq}};
    const auto clean = [](wchar_t c) {
        return c < 0x20 || std::wstring_view(L"\\/:*?\"<>|").find(c) != std::wstring_view::npos ? L'_' : c;
    };
    const bool tail = !t.copy.empty() && tmpl.find(L"{copy}") == tmpl.npos;   // plan 16: the copy still shows in the name
    constexpr wchar_t kGap = 1;   // an empty token's place (cleaned text never holds a control character)
    std::wstring out;
    std::vector<bool> typed;   // per character of out: typed (a separator there may be tidied), not a token's text
    const auto add = [&](wchar_t c, bool by_hand) {
        out += c;
        typed.push_back(by_hand);
    };
    while (!tmpl.empty()) {
        const auto* token = std::find_if(std::begin(tokens), std::end(tokens),
                                         [&](const auto& k) { return tmpl.starts_with(k.first); });
        if (token == std::end(tokens)) {
            add(clean(tmpl.front()), true);
            tmpl.remove_prefix(1);
            continue;
        }
        if (token->second->empty()) add(kGap, true);
        for (const wchar_t c : *token->second) add(clean(c), false);
        tmpl.remove_prefix(token->first.size());
    }
    // Fix round 1 (T5): a run of typed separators (_ - space) touching an empty token is left out at the name's start
    // or end; elsewhere it keeps the separators typed before its first empty token, else those after its last one.
    const auto separator = [&](size_t i) {
        return typed[i] && (out[i] == kGap || out[i] == L'_' || out[i] == L'-' || out[i] == L' ');
    };
    std::wstring name;
    for (size_t i = 0; i < out.size();) {
        if (!separator(i)) {
            name += out[i++];
            continue;
        }
        size_t end = i;
        while (end < out.size() && separator(end)) ++end;
        const std::wstring_view run = std::wstring_view(out).substr(i, end - i);
        if (run.find(kGap) == run.npos) name += run;
        else if (!name.empty() && end < out.size())
            name += run.front() != kGap ? run.substr(0, run.find(kGap)) : run.substr(run.rfind(kGap) + 1);
        i = end;
    }
    if (tail) name = (name.empty() ? t.name : name) + L"_" + t.copy;
    while (!name.empty() && (name.back() == L'.' || name.back() == L' ')) name.pop_back();
    if (name.empty()) name = t.name;
    // Fix round 1 (M5): a device name Windows reserves (before the first dot, any case, spaces after it) gets "_".
    std::wstring head = name.substr(0, name.find(L'.'));
    while (!head.empty() && head.back() == L' ') head.pop_back();
    for (wchar_t& c : head) c = wchar_t(std::towupper(c));
    const bool numbered = head.size() == 4 && (head.starts_with(L"COM") || head.starts_with(L"LPT")) &&
                          head[3] >= L'1' && head[3] <= L'9';
    if (numbered || head == L"CON" || head == L"PRN" || head == L"AUX" || head == L"NUL") name.insert(0, 1, L'_');
    return name;
}

NameTokens name_tokens(const std::filesystem::path& photo, const RenderSettings& s, const ExifSummary& e, uint32_t copy) {
    const auto stock = [](const std::string& id) {
        const std::wstring_view n = short_stock_name(id);
        return n.empty() ? widen(id) : std::wstring(n);
    };
    // Fix round 1 (M3): the date only when the info line shows one (date_line's rule: a real day and time, so not a
    // clock never set, "0000-00-00").
    // film None (P-N1): {film} and {paper} are empty tokens (the tidying above leaves their separators out)
    return {photo.stem().wstring(), stock(s.film),
            !s.has_film() ? std::wstring() : s.scan_film ? std::wstring(tr(s.invert ? Str::PaperInvert : Str::InfoScanned)) : stock(s.print),
            date_line(e).empty() ? std::wstring() : e.taken.substr(0, 10), copy ? L"Copy_" + std::to_wstring(copy) : std::wstring()};
}

bool export_refused(const std::filesystem::path& p, const std::filesystem::path& photo,
                    const std::function<bool(const std::filesystem::path&)>& is_original) {
    std::error_code ec;
    return std::filesystem::equivalent(p, photo, ec) || (is_original && is_original(p));
}

std::filesystem::path default_lut_path(const std::filesystem::path& pictures, const RenderSettings& s) {
    std::filesystem::path name = export_name(L"{film}_{paper}", name_tokens(L"LUT", s, ExifSummary{}));
    name += ".cube";
    return pictures / "OTARU" / name;
}

std::string lut_file_text(const Lut& lut, const RenderSettings& s, const LutSpec& spec, OutputGamut gamut) {
    return cube_text(lut, lut_comment(s, spec, gamut, OTARU_VERSION));
}

}  // namespace otaru::app
