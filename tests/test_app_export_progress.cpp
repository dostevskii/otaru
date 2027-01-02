// app_export_progress (plan 31 task 4, R13, R15): the export's progress window, never shown. `--design <folder>` also writes its design pictures (EN and KO,
// Dark Gray and Light Gray; names only, no photo).
#include <QApplication>
#include <QDir>
#include <QFontDatabase>
#include <QKeyEvent>
#include <QLabel>
#include <QListWidget>
#include <QProgressBar>
#include <QPushButton>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>

#include "app/export_progress.hpp"
#include "app/qtr.hpp"
#include "app/strings.hpp"
#include "app/style.hpp"
#include "app/theme.hpp"
#include "tests/check.hpp"
#include "tests/os.hpp"

using namespace otaru::app;
namespace fs = std::filesystem;

namespace {

template <class T>
T* get(QWidget& d, const char* name) {
    T* w = d.findChild<T*>(QString::fromLatin1(name));
    if (!w) std::fprintf(stderr, "no widget %s\n", name);
    CHECK(w);
    return w;
}
QString qs(std::wstring_view s) { return QString::fromStdWString(std::wstring(s)); }
bool shown_in(QWidget& d, const char* name) { return get<QWidget>(d, name)->isVisibleTo(&d); }
QString text_of(QWidget& d, const char* name) { return get<QLabel>(d, name)->text(); }

BatchProgress at(size_t done, size_t total, std::optional<double> left, bool waiting = false) {
    BatchProgress p;
    p.done = done, p.total = total, p.seconds_left = left, p.waiting = waiting;
    p.file = here(L"C:\\Photos\\Kyoto 2026\\RAW\\_DSC3615.ARW");
    return p;
}

BatchResult result(BatchStop stop, size_t written, size_t skipped, size_t failed, size_t not_done, const wchar_t* name = L"_DSC36") {
    BatchResult r;
    r.stop = stop;
    r.written = written, r.skipped = skipped, r.not_done = not_done;
    for (size_t i = 0; i < failed; ++i) {
        BatchFailure f;
        f.photo.path = fs::path(L"C:\\Photos") / (name + std::to_wstring(i) + L".ARW");
        f.why = tr(Str::ExportFileNotFound);
        r.failed.push_back(std::move(f));
    }
    r.total = written + skipped + failed + not_done;
    if (written) r.first = L"C:\\Photos\\Export_JPG\\_DSC3600.jpg";
    return r;
}

void test_preparing_running_result() {
    ExportProgress d(nullptr);
    CHECK(d.windowTitle() == qtr(Str::ExportRunTitle) && !d.isModal());
    d.show_preparing(3, 12);
    CHECK(text_of(d, "run_title") == QStringLiteral("Preparing… 3 / 12"));
    CHECK_EQ(get<QProgressBar>(d, "run_bar")->value(), 250);
    CHECK(shown_in(d, "run_cancel") && get<QPushButton>(d, "run_cancel")->isEnabled() && !shown_in(d, "run_close") && !shown_in(d, "run_reveal") && !shown_in(d, "run_failures"));
    d.show_progress(at(6, 12, std::nullopt));
    CHECK(text_of(d, "run_title") == QStringLiteral("6 / 12") && text_of(d, "run_status").isEmpty());
    CHECK_EQ(get<QProgressBar>(d, "run_bar")->value(), 500);
    CHECK(text_of(d, "run_file") == QStringLiteral("_DSC3615.ARW"));
    d.show_progress(at(7, 12, 90.0));
    CHECK(text_of(d, "run_status") == QStringLiteral("About 2 min left"));
    d.show_progress(at(8, 12, 90.0, true));
    CHECK(text_of(d, "run_status") == qtr(Str::ExportWaiting));
    d.show_result(result(BatchStop::Finished, 9, 2, 1, 0));
    CHECK(text_of(d, "run_title") == qtr(Str::ExportRunDone));
    CHECK(text_of(d, "run_counts") == QStringLiteral("Exported 9 · Skipped 2 · Failed 1"));
    CHECK(!shown_in(d, "run_bar") && !shown_in(d, "run_cancel") && shown_in(d, "run_close") && shown_in(d, "run_reveal") && shown_in(d, "run_failures"));
    int revealed = 0;
    d.on_reveal = [&] { ++revealed; };
    get<QPushButton>(d, "run_reveal")->click();
    CHECK_EQ(revealed, 1);
    for (const auto& [stop, title] : {std::pair{BatchStop::Cancelled, Str::ExportRunStopped}, std::pair{BatchStop::DiskFull, Str::ExportRunDiskFull},
                                      std::pair{BatchStop::GpuEnded, Str::ExportRunGpuEnded}}) {
        d.show_result(result(stop, 0, 0, 0, 4));
        CHECK(text_of(d, "run_title") == qtr(title) && text_of(d, "run_counts") == QStringLiteral("Exported 0 · Not exported 4"));
        CHECK(!shown_in(d, "run_reveal") && !shown_in(d, "run_failures"));   // nothing written, nothing failed
    }
    CHECK(export_time_text(std::nullopt).isEmpty());
    CHECK(export_time_text(40.0) == qtr(Str::ExportUnderMinute));
    CHECK(export_time_text(90.0) == QStringLiteral("About 2 min left"));
    CHECK(export_time_text(31 * 60.0) == QStringLiteral("About 31 min left"));
}

// owner 2026-12-25: the window closes by itself, but never over something to read
void test_window_stays() {
    CHECK(!export_window_stays(result(BatchStop::Finished, 9, 2, 0, 0)));
    CHECK(!export_window_stays(result(BatchStop::Cancelled, 2, 0, 0, 2)));
    CHECK(export_window_stays(result(BatchStop::Finished, 9, 0, 1, 0)));
    CHECK(export_window_stays(result(BatchStop::DiskFull, 2, 0, 0, 2)));
    CHECK(export_window_stays(result(BatchStop::GpuEnded, 2, 0, 0, 2)));
    CHECK(export_counts_text(result(BatchStop::Finished, 9, 2, 1, 0)) == QStringLiteral("Exported 9 · Skipped 2 · Failed 1"));
}

void test_cancel_once() {
    for (int how = 0; how < 3; ++how) {
        ExportProgress d(nullptr);
        int cancels = 0;
        d.on_cancel = [&] { ++cancels; };
        d.show_progress(at(1, 4, std::nullopt));
        const auto press = [&] {
            if (how == 0) get<QPushButton>(d, "run_cancel")->click();
            else if (how == 1) {   // Esc
                QKeyEvent esc(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
                QApplication::sendEvent(&d, &esc);
            } else {
                CHECK(!d.close());   // the close box: refused while the run goes
            }
        };
        press();
        press();
        CHECK_EQ(cancels, 1);
        CHECK(text_of(d, "run_status") == qtr(Str::ExportStopping) && !get<QPushButton>(d, "run_cancel")->isEnabled());
        d.show_progress(at(2, 4, 30.0));   // the run's last photos: still "Stopping…"
        CHECK(text_of(d, "run_status") == qtr(Str::ExportStopping));
        d.show_result(result(BatchStop::Cancelled, 2, 0, 0, 2));
        CHECK(d.close());
        CHECK_EQ(cancels, 1);
    }
}

// plan 31 task 7: [Run in Background] only on a window that blocks, on only while photos are being made
void test_background_button() {
    ExportProgress plain(nullptr);
    plain.show_progress(at(1, 4, std::nullopt));
    CHECK(!shown_in(plain, "run_background"));
    ExportProgress d(nullptr);
    int switched = 0, cancels = 0;
    d.on_background = [&] { ++switched; };
    d.on_cancel = [&] { ++cancels; };
    d.offer_background();
    QPushButton* b = get<QPushButton>(d, "run_background");
    d.show_preparing(0, 4);
    CHECK(shown_in(d, "run_background") && !b->isEnabled() && b->text() == QStringLiteral("Run in Background"));
    d.show_progress(at(1, 4, std::nullopt));
    CHECK(b->isEnabled());
    b->click();
    CHECK(switched == 1 && cancels == 0 && !shown_in(d, "run_background") && shown_in(d, "run_cancel"));
    d.show_progress(at(2, 4, std::nullopt));
    CHECK(!shown_in(d, "run_background"));   // no way back
    ExportProgress s(nullptr);
    s.offer_background();
    s.show_progress(at(1, 4, std::nullopt));
    s.show_stopping();
    CHECK(shown_in(s, "run_background") && get<QPushButton>(s, "run_background")->isEnabled());   // the app is free again although the stop takes long
    s.show_progress(at(2, 4, std::nullopt));
    CHECK(get<QPushButton>(s, "run_background")->isEnabled());
    s.show_result(result(BatchStop::Cancelled, 2, 0, 0, 2));
    CHECK(!shown_in(s, "run_background"));
}

void test_failures_listed() {
    ExportProgress d(nullptr);
    const std::wstring name(150, L'w');
    d.show_result(result(BatchStop::Finished, 1, 0, 200, 0, name.c_str()));
    QListWidget* list = get<QListWidget>(d, "run_failures");
    CHECK_EQ(list->count(), 200);
    d.adjustSize();
    CHECK(d.sizeHint().height() <= 600 && d.height() <= 600 && d.width() <= 640);
    CHECK(list->item(0)->text().contains(QChar(0x2026)) && !list->item(0)->text().contains(qs(name)));   // a long name is cut in the middle
    CHECK(list->item(0)->text().endsWith(qtr(Str::ExportFileNotFound)) && list->item(0)->toolTip().contains(qs(name)));
    ExportProgress none(nullptr);
    none.show_result(result(BatchStop::Finished, 3, 0, 0, 0));
    CHECK(!shown_in(none, "run_failures"));
}

void test_korean() {
    set_language(Lang::Ko);
    ExportProgress d(nullptr);
    d.show_preparing(1, 2);
    CHECK(d.windowTitle() == QStringLiteral("사진 내보내는 중") && text_of(d, "run_title") == QStringLiteral("준비 중… 1 / 2"));
    CHECK(get<QPushButton>(d, "run_cancel")->text() == qtr(Str::Cancel));
    d.show_progress(at(1, 2, 90.0));
    CHECK(text_of(d, "run_status") == QStringLiteral("약 2분 남음"));
    d.show_result(result(BatchStop::Finished, 1, 1, 0, 0));
    CHECK(text_of(d, "run_counts") == QStringLiteral("내보냄 1 · 건너뜀 1"));
    CHECK(get<QPushButton>(d, "run_close")->text() == QStringLiteral("닫기") && get<QPushButton>(d, "run_reveal")->text() == qtr(Str::ThumbShowInExplorer));
    set_language(Lang::En);
}

void design(const QString& folder) {
    QDir().mkpath(folder);
    for (const Lang lang : {Lang::En, Lang::Ko})
        for (const theme::ThemeName th : {theme::ThemeName::DarkGray, theme::ThemeName::LightGray}) {
            set_language(lang);
            style::set_theme(th);
            const auto save = [&](ExportProgress& d, const char* what) {
                d.adjustSize();
                const QString name = QStringLiteral("%1/4_%2_%3_%4.png")
                                         .arg(folder, QString::fromLatin1(what), lang == Lang::En ? QStringLiteral("en") : QStringLiteral("ko"),
                                              th == theme::ThemeName::DarkGray ? QStringLiteral("dark") : QStringLiteral("light"));
                CHECK(d.grab().save(name));
            };
            const auto state = [&](const char* what, const std::function<void(ExportProgress&)>& f) {
                ExportProgress d(nullptr);
                f(d);
                save(d, what);
            };
            state("preparing", [](ExportProgress& d) { d.show_preparing(128, 340); });
            state("running", [](ExportProgress& d) { d.show_progress(at(12, 340, 31 * 60.0)); });
            state("blocked-preparing", [](ExportProgress& d) {   // plan 31 task 7: the window that blocks the app
                d.offer_background();
                d.show_preparing(128, 340);
            });
            state("blocked-running", [](ExportProgress& d) {
                d.offer_background();
                d.show_progress(at(12, 340, 31 * 60.0));
            });
            state("waiting", [](ExportProgress& d) { d.show_progress(at(12, 340, 31 * 60.0, true)); });
            state("stopping", [](ExportProgress& d) {
                d.show_progress(at(12, 340, 60.0));
                d.show_stopping();
            });
            state("done", [](ExportProgress& d) { d.show_result(result(BatchStop::Finished, 340, 0, 0, 0)); });
            state("failed", [](ExportProgress& d) { d.show_result(result(BatchStop::Finished, 335, 3, 5, 0)); });
            state("failed-long", [](ExportProgress& d) {
                d.show_result(result(BatchStop::Finished, 3, 0, 40, 0, L"_DSC3615_KodakPortra400_KodakPortraEndura_2026-01-12_Higashiyama_walk_"));
            });
            state("disk-full", [](ExportProgress& d) { d.show_result(result(BatchStop::DiskFull, 120, 0, 1, 219)); });
        }
    set_language(Lang::En);
    style::set_theme(theme::ThemeName::DarkGray);
}

}  // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    style::apply();   // the exe's font resources are not in a test: Pretendard from the source tree
    for (const char* f : {"Regular", "Medium", "SemiBold"}) CHECK(QFontDatabase::addApplicationFont(QStringLiteral(OTARU_FONT_DIR "/Pretendard-%1.ttf").arg(QLatin1String(f))) >= 0);
    test_preparing_running_result();
    test_window_stays();
    test_cancel_once();
    test_background_button();
    test_failures_listed();
    test_korean();
    for (int i = 1; i + 1 < argc; ++i)
        if (std::strcmp(argv[i], "--design") == 0) design(QString::fromLocal8Bit(argv[i + 1]));
    return check_result();
}
