// app_ai_catalogs_dialog (owner 2027-01-01): Settings › Catalogs AI Can See…, made and driven, never shown. `--picture <folder>` writes its pictures.
#include <QApplication>
#include <QDir>
#include <QFontDatabase>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QRadioButton>

#include <cstring>
#include <filesystem>
#include <vector>

#include "app/ai_catalogs_dialog.hpp"
#include "app/library.hpp"
#include "app/strings.hpp"
#include "app/style.hpp"
#include "app/theme.hpp"
#include "tests/check.hpp"

using namespace otaru::app;
using Paths = std::vector<std::filesystem::path>;

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    const std::filesystem::path root = normal_path(QDir::rootPath().toStdWString()) / L"Photos";
    const Paths three{root / L"Weddings.otaru", root / L"가족.otaru", root / L"<b>Travel</b>.otaru"};
    for (const Lang lang : {Lang::En, Lang::Ko}) {
        set_language(lang);
        AiCatalogsDialog d(three, false, {}, nullptr);   // the first time: nothing is allowed
        auto* const all = d.findChild<QRadioButton*>(QStringLiteral("ai_all"));
        auto* const each = d.findChild<QRadioButton*>(QStringLiteral("ai_each"));
        auto* const list = d.findChild<QListWidget*>(QStringLiteral("ai_list"));
        auto* const warning = d.findChild<QLabel*>(QStringLiteral("ai_warning"));
        CHECK(all && each && list && warning && d.findChild<QPushButton*>(QStringLiteral("ai_save")));
        CHECK(warning->text().contains(QStringLiteral("Anthropic")) && !warning->isHidden());
        CHECK(!d.all() && each->isChecked() && d.ticked().empty() && list->count() == 3 && list->isEnabled());
        list->item(1)->setCheckState(Qt::Checked);
        CHECK(d.ticked() == Paths{three[1]});
        all->setChecked(true);   // the tick is kept
        CHECK(d.all() && !list->isEnabled() && d.ticked() == Paths{three[1]} && !warning->isHidden());
        each->setChecked(true);
        CHECK(!d.all() && list->isEnabled());
    }
    CHECK(AiCatalogsDialog(three, true, {three[2]}, nullptr).all() && AiCatalogsDialog(three, true, {three[2]}, nullptr).ticked() == Paths{three[2]});
    CHECK(AiCatalogsDialog({}, false, {}, nullptr).ticked().empty());   // no catalog yet
    if (argc == 3 && std::strcmp(argv[1], "--picture") == 0) {
        style::apply();   // the exe's font resources are not in a test: Pretendard from the source tree
        for (const char* f : {"Regular", "Medium", "SemiBold"}) CHECK(QFontDatabase::addApplicationFont(QStringLiteral(OTARU_FONT_DIR "/Pretendard-%1.ttf").arg(QLatin1String(f))) >= 0);
        for (const Lang lang : {Lang::En, Lang::Ko})
            for (const theme::ThemeName t : {theme::ThemeName::DarkGray, theme::ThemeName::LightGray}) {
                set_language(lang);
                style::set_theme(t);
                const Paths shown{root / L"Weddings.otaru", root / L"가족.otaru", root / L"Travel.otaru"};
                AiCatalogsDialog d(shown, false, {shown[2]}, nullptr);
                d.resize(620, 420);
                CHECK(d.grab().save(QStringLiteral("%1/ai_catalogs_%2_%3.png").arg(QString::fromLocal8Bit(argv[2]), lang == Lang::En ? QStringLiteral("en") : QStringLiteral("ko"),
                                                                                  t == theme::ThemeName::DarkGray ? QStringLiteral("dark") : QStringLiteral("light"))));
            }
    }
    return check_result();
}
