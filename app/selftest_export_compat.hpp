#pragma once
// Self-tests only (plan 30 task 4): the old export dialog's constructor and "choice" over the new dialog, so the checks written for the old one (plan 15b to
// plan 29) still ask what they asked: the first format is JPEG, set_tiff(true) is TIFF 16-bit, choice() is the file the dialog would write and the values it
// would carry. The new dialog's own rows are in tests/test_app_export_dialog.cpp and selftest_export_dialog.cpp.
#include <QComboBox>
#include <QImage>

#include <filesystem>

#include "app/export_dialog.hpp"

namespace otaru::app {

struct OldChoice {
    std::filesystem::path path;
    bool tiff = false;
    int quality = 95;
    ExportSpace space = ExportSpace::sRGB;       // the colour space of the file (JPEG: sRGB for ProPhoto RGB)
    ExportSpace requested = ExportSpace::sRGB;   // the person's
    std::wstring tmpl;
    ExportResize resize;
    ExportWatermark watermark;
    bool keep_grain = true, default_path = true, open_after = false;
    std::optional<bool> saved_on, default_path_kept;
};

class OldDialog : public ExportDialog {
public:
    // `folder` is not used: the folder is the photo's Export_JPG / Export_TIFF (default_path) as before
    OldDialog(QWidget* parent, const std::filesystem::path& photo, const std::filesystem::path& folder, const NameTokens& tokens, const wchar_t* tmpl,
              ExportSpace space = ExportSpace::sRGB, const ExportResize& resize = {}, int w = 0, int h = 0, const ExportWatermark& wm = {},
              bool keep_grain = true, const QImage& picture = {}, bool default_path = true, bool open_after = false)
        : ExportDialog(parent, input(photo, folder, tokens, tmpl, space, resize, w, h, wm, keep_grain, picture, default_path, open_after)) {}

    void set_tiff(bool on) {
        QComboBox* format = findChild<QComboBox*>(QStringLiteral("format"));
        QComboBox* bits = findChild<QComboBox*>(QStringLiteral("bits"));
        format->setCurrentIndex(on ? int(ImageFormat::Tiff) : int(ImageFormat::Jpeg));
        if (on) {
            bits->setCurrentIndex(1);
            emit bits->activated(1);
        }
    }

    OldChoice choice() const {
        const ExportSettings s = settings();
        OldChoice c;
        c.path = target();
        c.tiff = s.format == ImageFormat::Tiff;
        c.quality = s.quality;
        c.space = file_space(s);
        c.requested = s.space;
        c.tmpl = s.tmpl;
        c.resize = s.resize;
        c.watermark = watermark();
        c.keep_grain = s.keep_grain;
        c.default_path = s.default_path;
        c.open_after = s.open_after;
        c.saved_on = saved_on();
        c.default_path_kept = default_path_kept();
        return c;
    }

private:
    static ExportDialogInput input(const std::filesystem::path& photo, const std::filesystem::path&, const NameTokens& tokens, const wchar_t* tmpl,
                                   ExportSpace space, const ExportResize& resize, int w, int h, const ExportWatermark& wm, bool keep_grain,
                                   const QImage& picture, bool default_path, bool open_after) {
        ExportDialogInput in;
        in.photo = photo;
        in.tokens = tokens;
        in.settings.tmpl = tmpl;
        in.settings.space = space;
        in.settings.resize = resize;
        in.settings.keep_grain = keep_grain;
        in.settings.default_path = default_path;
        in.settings.open_after = open_after;
        in.watermark = wm;
        in.photo_w = w, in.photo_h = h;
        in.picture = picture;
        return in;
    }
};

}  // namespace otaru::app
