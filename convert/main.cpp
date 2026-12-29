// otaru-convert.exe (plan 32): a Lightroom Classic catalog, or a folder of XMP files, into a new OTARU catalog. Manifest and icon from convert.rc.
// It reads app.json for the language and the theme and writes nothing of the app's. --selftest-start: the window made and the SQLite plugin loaded,
// then 0 (or 1); nothing shown, nothing of the user's read.
#include <QApplication>
#include <QSqlDatabase>

#include <cstring>
#include <exception>

#include "app/app_config.hpp"
#include "app/platform.hpp"   // documents_folder
#include "app/style.hpp"
#include "convert/convert_window.hpp"

using namespace otaru;

int main(int argc, char** argv) {
    // P8-R16: the app's font engine; a variable already set wins.
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) qputenv("QT_QPA_PLATFORM", app::style::kPlatformOption);
    QApplication application(argc, argv);
    QApplication::setWindowIcon(app::style::app_window_icon());
    app::style::apply();   // before any window

    if (argc == 2 && std::strcmp(argv[1], "--selftest-start") == 0) {
        const convert::ConvertWindow window({});
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"));
        db.setDatabaseName(QStringLiteral(":memory:"));
        return db.open() ? 0 : 1;
    }

    try {
        convert::apply_app_settings(app::app_config_path());
    } catch (const std::exception&) {   // no LocalAppData folder: English, Dark Gray
    }
    convert::ConvertWindow window(app::documents_folder());
    QObject::connect(&window, &QDialog::finished, &application, &QApplication::quit);
    window.show();
    return QApplication::exec();
}
