// app_strings / app_config: the UI language table and its saved choice (plan 6 task 12, P6-R15). Pure, no window.
#include <cstdlib>
#include <cwctype>
#ifndef _WIN32
#include <QDir>
#endif

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "app/app_config.hpp"
#include "app/controls.hpp"
#include "app/copy_settings.hpp"
#include "app/strings.hpp"
#include "tests/check.hpp"

#ifdef __APPLE__   // a text with the system's name for something in it, as app/strings.cpp
#define SYS(win, mac) mac
#else
#define SYS(win, mac) win
#endif

using namespace otaru::app;
namespace fs = std::filesystem;

namespace {

bool has_hangul(std::wstring_view s) {
    for (const wchar_t c : s)
        if ((c >= 0x1100 && c <= 0x11FF) || (c >= 0x3130 && c <= 0x318F) || (c >= 0xAC00 && c <= 0xD7A3)) return true;
    return false;
}

void test_strings() {
    CHECK(language() == Lang::En);   // the default, before anything sets it
    CHECK(tr(Str::StatusReady) == tr(Str::StatusReady, Lang::En));
    bool differs = false;
    for (int i = 0; i < int(Str::Count); ++i) {
        const Str id = Str(i);
        const std::wstring_view en = tr(id, Lang::En), ko = tr(id, Lang::Ko);
        CHECK(!en.empty() && !ko.empty());
        CHECK(id == Str::LanguageKorean || !has_hangul(en));   // "한국어" is the same in both
        if (en != ko) differs = true;
        CHECK(en.data()[en.size()] == L'\0' && ko.data()[ko.size()] == L'\0');   // dialogs take .data()
    }
    CHECK(differs);
    CHECK(has_hangul(tr(Str::StatusReady, Lang::Ko)));
    CHECK(has_hangul(tr(Str::Settings, Lang::Ko)) && tr(Str::Settings, Lang::En) == L"Settings");
    CHECK(tr(Str::LanguageEnglish, Lang::En) == tr(Str::LanguageEnglish, Lang::Ko));   // shown the same in both
    CHECK(tr(Str::LanguageKorean, Lang::En) == tr(Str::LanguageKorean, Lang::Ko));
    // P8-R19, Task 11 fix round 1: the canvas background menu's ten texts (M3), its greys in Settings › Theme's own
    // words (K1).
    const struct {
        Str id;
        std::wstring_view en, ko;
    } surrounds[] = {{Str::SurroundBlack, L"Black", L"검정"},
                     {Str::SurroundWhite, L"White", L"흰색"},
                     {Str::SurroundDarkGray, L"Dark Gray", L"다크그레이"},
                     {Str::SurroundMediumGray, L"Medium Gray", L"미디엄그레이"},
                     {Str::SurroundLightGray, L"Light Gray", L"라이트그레이"}};
    for (const auto& s : surrounds) CHECK(tr(s.id, Lang::En) == s.en && tr(s.id, Lang::Ko) == s.ko);
    for (const Lang l : {Lang::En, Lang::Ko}) {
        CHECK(tr(Str::SurroundDarkGray, l) == tr(Str::ThemeDarkGray, l));
        CHECK(tr(Str::SurroundLightGray, l) == tr(Str::ThemeLightGray, l));
    }
    // P8-R35: Settings › Carry Settings to Next Photo; the save error no longer lists what app.json keeps (it grew).
    CHECK(tr(Str::ActCarrySettings, Lang::En) == L"Carry Settings to Next Photo" &&
          tr(Str::ActCarrySettings, Lang::Ko) == L"다음 사진에 설정 이어 쓰기");
    CHECK(tr(Str::ErrorConfigSave, Lang::En) == L"Could not save the app's settings: " &&
          tr(Str::ErrorConfigSave, Lang::Ko) == L"앱 설정을 저장할 수 없습니다: ");
    // P8-R33, P8-R34: the export dialog's Name row and the replace question.
    const struct {
        Str id;
        std::wstring_view en, ko;
    } export_texts[] = {
        {Str::ExportName, L"Name", L"이름"},
        {Str::TokenName, L"File name", L"파일명"},
        {Str::TokenFilm, L"Film", L"필름"},
        {Str::TokenPaper, L"Paper", L"인화지"},
        {Str::TokenDate, L"Date", L"날짜"},
        {Str::ReplaceTitle, L"File exists", L"파일이 이미 있습니다"},
        {Str::ReplaceText, L"“%1” already exists. Replace it?", L"“%1” 파일이 이미 있습니다. 바꿀까요?"},
        {Str::ReplaceButton, L"Replace", L"덮어쓰기"},
        {Str::ErrorExportIsPhoto, L"That file is one of your photos and cannot be replaced; choose another name",
         L"라이브러리의 사진 파일은 바꿀 수 없습니다. 다른 이름을 고르세요"},
    };
    for (const auto& s : export_texts) CHECK(tr(s.id, Lang::En) == s.en && tr(s.id, Lang::Ko) == s.ko);
    // Plan 9 task 4 (P9-R6, P9-R7, P9-R20, P9-R22): sources and browsing.
    const struct {
        Str id;
        std::wstring_view en, ko;
    } source_texts[] = {
        {Str::ActOpenFolder, L"Open Folder…", L"폴더 열기…"},
        {Str::ActOpenPhoto, L"Open Photos…", L"사진 열기…"},
        {Str::ActPrevPhoto, L"Previous Photo", L"이전 사진"},
        {Str::ActNextPhoto, L"Next Photo", L"다음 사진"},
        {Str::MenuRecent, L"Recent Folders", L"최근 폴더"},
        {Str::RecentEmpty, L"No Recent Folders", L"최근 폴더 없음"},
        {Str::OpenFolderTitle, L"Open folder", L"폴더 열기"},
        {Str::FilterPhotos, L"Photos", L"사진"},   // + " (" + photo_patterns() + ")"
        {Str::StatusNoPhotos, L"No photos OTARU can open here", L"OTARU가 열 수 있는 사진이 없습니다"},
        {Str::ErrorFolder, L"Could not open the folder: ", L"폴더를 열 수 없습니다: "},
        {Str::ProjectLabel, L"Project Otaru", L"Project Otaru"},   // P9-R25: the menu bar's app name, both languages
        {Str::StatusReady, SYS(L"Press Ctrl+O to open", L"Press ⌘O to open") L" a folder, or drop photos or a folder here",
         SYS(L"폴더를 열려면 Ctrl+O를", L"폴더를 열려면 ⌘O를") L" 누르거나 사진이나 폴더를 끌어다 놓으세요"},
    };
    for (const auto& s : source_texts) CHECK(tr(s.id, Lang::En) == s.en && tr(s.id, Lang::Ko) == s.ko);
    // Plan 9 task 5 (P9-R14): the film strip.
    const struct {
        Str id;
        std::wstring_view en, ko;
    } strip_texts[] = {
        {Str::ActFilmstrip, L"Filmstrip", L"필름 스트립"},
        {Str::ActAllPanels, L"All Panels", L"모든 패널"},
        {Str::StripPhotos, L"%1 photos", L"사진 %1장"},
        {Str::StripPhoto, L"%1 photo", L"사진 %1장"},
        {Str::ThumbNoPreview, L"No preview", L"미리보기 없음"},
        {Str::ThumbShowInExplorer, SYS(L"Show in Explorer", L"Show in Finder"), SYS(L"탐색기에서 위치 열기", L"Finder에서 보기")},
        {Str::ThumbCopyPath, L"Copy File Path", L"파일 경로 복사"},
    };
    for (const auto& s : strip_texts) CHECK(tr(s.id, Lang::En) == s.en && tr(s.id, Lang::Ko) == s.ko);
    // Plan 11 task 10 (P11-R14, P11-R18): the viewer overlays; the guides and colours each in their enum's order.
    const struct {
        Str id;
        std::wstring_view en, ko;
    } overlay_texts[] = {
        {Str::MenuComposition, L"Composition Overlay", L"구도 오버레이"},
        {Str::MenuAspect, L"Aspect Overlay", L"화면비 오버레이"},
        {Str::MenuOverlayColour, L"Overlay Color", L"오버레이 색"},
        {Str::MenuOverlayOpacity, L"Overlay Opacity", L"오버레이 불투명도"},
        {Str::MenuMaskOpacity, L"Mask Opacity", L"덮개 불투명도"},
        {Str::ActOverlayNext, L"Next Overlay", L"다음 오버레이"},
        {Str::ActOverlayTurn, L"Rotate Overlay", L"오버레이 돌리기"},
        {Str::ActClipping, L"Clipping", L"클리핑"},
        {Str::ActBeforeAfter, L"Before/After Split", L"전후 비교 나누기"},
        {Str::OverlayOff, L"Off", L"끔"},
        {Str::GuideThirds, L"Thirds", L"3분할"},
        {Str::GuideGoldenRatio, L"Golden Ratio", L"황금비"},
        {Str::GuideGoldenSpiral, L"Golden Spiral", L"황금 나선"},
        {Str::GuideDiagonal, L"Diagonal", L"대각선"},
        {Str::GuideHarmonic, L"Harmonic Triangles", L"조화 삼각형"},
        {Str::GuideGrid, L"Grid", L"격자"},
        {Str::GuideCentre, L"Center Cross", L"가운데 십자"},
        {Str::ColourWhite, L"White", L"흰색"},
        {Str::ColourGray, L"Gray", L"회색"},
        {Str::ColourBlack, L"Black", L"검정"},
        {Str::ColourRed, L"Red", L"빨강"},
        {Str::ColourYellow, L"Yellow", L"노랑"},
        {Str::ColourCyan, L"Cyan", L"청록"},
        {Str::ActFit, L"Fit", L"맞춤"},   // the zoom text "Fit 23%" / "맞춤 23%"
        {Str::ActFill, L"Fill", L"채움"},
        {Str::MenuZoom, L"Zoom", L"배율"},
    };
    for (const auto& s : overlay_texts) CHECK(tr(s.id, Lang::En) == s.en && tr(s.id, Lang::Ko) == s.ko);
    CHECK(int(Str::GuideCentre) - int(Str::GuideThirds) == int(otaru::app::Guide::Centre) - int(otaru::app::Guide::Thirds));
    CHECK(int(Str::ColourCyan) - int(Str::ColourWhite) == int(std::size(otaru::app::kGuideColours)) - 1);
    // Plan 14b task 6 (P14b-R10): the Photo menu, the info line's words and the bar's text; the Str order is the star count, the
    // flag keys' order (P, X, U) and the label keys' order (6, 7, 8, 9, then Purple, then none)
    const struct {
        Str id;
        std::wstring_view en, ko;
    } meta_texts[] = {
        {Str::MenuPhoto, L"Photo", L"사진"},
        {Str::MenuSetRating, L"Set Rating", L"별점 주기"},
        {Str::MenuSetFlag, L"Set Flag", L"플래그 지정"},
        {Str::MenuSetLabel, L"Set Color Label", L"색 라벨 지정"},
        {Str::ActRating0, L"No Rating", L"별점 없음"},
        {Str::ActRating1, L"1 Star", L"별 1개"},
        {Str::ActRating5, L"5 Stars", L"별 5개"},
        {Str::ActFlagPick, L"Picked", L"고름"},
        {Str::ActFlagReject, L"Rejected", L"버림"},
        {Str::ActFlagNone, L"Unflagged", L"플래그 없음"},
        {Str::ActLabelRed, L"Red", L"빨강"},
        {Str::ActLabelPurple, L"Purple", L"보라"},
        {Str::ActLabelNone, L"No Label", L"라벨 없음"},
        {Str::WorkRating, L"Rating %1%", L"별점 주는 중 %1%"},
    };
    for (const auto& s : meta_texts) CHECK(tr(s.id, Lang::En) == s.en && tr(s.id, Lang::Ko) == s.ko);
    CHECK(int(Str::ActRating5) - int(Str::ActRating0) == 5 && int(Str::ActLabelPurple) - int(Str::ActLabelRed) == 4 &&
          int(Str::ActLabelNone) - int(Str::ActLabelRed) == 5);
    // Plan 14b task 7 (P14b-R11, R12): filtering (the owner's word: Korean "필터링", English "Filter")
    const struct {
        Str id;
        std::wstring_view en, ko;
    } filter_texts[] = {
        {Str::MenuFilter, L"Filter", L"필터링"},
        {Str::MenuFilterRating, L"Rating", L"별점"},
        {Str::FilterAtLeast, L"At Least (\u2265)", L"이상 (\u2265)"},
        {Str::FilterAtMost, L"At Most (\u2264)", L"이하 (\u2264)"},
        {Str::FilterEqual, L"Exactly (=)", L"같음 (=)"},
        {Str::FilterEdited, L"Edited", L"편집함"},
        {Str::FilterUnedited, L"Unedited", L"편집 안 함"},
        {Str::ActFilterEnable, L"Enable Filters", L"필터링 켜기"},
        {Str::ActFilterLock, L"Lock Filter", L"필터링 잠그기"},
        {Str::ActFilterClear, L"Clear Filter", L"필터링 지우기"},
        {Str::StripHeadFiltered, L"%1 of %2 photos", L"사진 %2장 중 %1장"},
        {Str::StripHeadFilteredOne, L"%1 of %2 photo", L"사진 %2장 중 %1장"},
        {Str::StripFilter, L"Filter: %1", L"필터링: %1"},
        {Str::StripReading, L"Reading %1 / %2", L"읽는 중 %1 / %2"},
        {Str::NoPhotosMatch, L"No photos match the filter", L"필터링에 맞는 사진이 없습니다"},
        {Str::StatusFiltersNewer, L"The filters were saved by a newer OTARU and are only read; changes last until you close this catalog", L"필터링 파일이 더 새로운 OTARU의 것이라 읽기만 합니다. 바꾼 내용은 이 카탈로그를 닫을 때까지만 남습니다"},
    };
    for (const auto& s : filter_texts) CHECK(tr(s.id, Lang::En) == s.en && tr(s.id, Lang::Ko) == s.ko);
    for (int i = 0; i < int(Str::Count); ++i)   // the owner's rule: the word is "필터링", never "거르기"
        CHECK(tr(Str(i), Lang::Ko).find(L"거르") == std::wstring_view::npos);
    // Plan 31 task 4: the export of many photos.
    const struct {
        Str id;
        std::wstring_view en, ko;
    } batch_texts[] = {
        {Str::ExportCountTitle, L"Export %1 Photos", L"사진 %1장 내보내기"},
        {Str::ExportFirstOf, L"(1 of %1)", L"(%1장 중 첫째)"},
        {Str::ExportChooseLater, L"Choose the folder when exporting", L"내보낼 때 폴더 고르기"},
        {Str::CollisionApplyAll, L"Apply to all remaining (%1)", L"남은 %1장에 모두 적용"},
        {Str::ExportRunTitle, L"Exporting Photos", L"사진 내보내는 중"},
        {Str::ExportRunGpuEnded, L"Export stopped: the graphics card stopped answering", L"내보내기가 멈췄습니다: 그래픽 카드가 응답하지 않습니다"},
        {Str::ExportQuitAsk, L"Photos are still being exported.", L"사진을 내보내는 중입니다."},
        {Str::ExportQuitKeep, L"Keep Exporting", L"계속 내보내기"},
        {Str::ExportQuitStop, L"Stop and Quit", L"멈추고 끝내기"},
        {Str::ExportPreparing, L"Preparing… %1 / %2", L"준비 중… %1 / %2"},
        {Str::ExportMinLeft, L"About %1 min left", L"약 %1분 남음"},
        {Str::ExportUnderMinute, L"Less than a minute left", L"1분 안에 끝남"},
        {Str::ExportWaiting, L"Waiting while you edit", L"편집하는 동안 기다림"},
        {Str::ExportStopping, L"Stopping…", L"멈추는 중…"},
        {Str::ExportedCount, L"Exported %1", L"내보냄 %1"},
        {Str::ExportSkippedCount, L"Skipped %1", L"건너뜀 %1"},
        {Str::ExportFailedCount, L"Failed %1", L"실패 %1"},
        {Str::ExportNotDoneCount, L"Not exported %1", L"내보내지 않음 %1"},
        {Str::ExportRunDone, L"Export finished", L"내보내기 끝남"},
        {Str::ExportRunStopped, L"Export stopped", L"내보내기 멈춤"},
        {Str::ExportRunDiskFull, L"Export stopped: the disk is full", L"내보내기가 멈췄습니다: 디스크가 찼습니다"},
        {Str::ExportRunClose, L"Close", L"닫기"},
        {Str::ExportInBackground, L"Export in background", L"백그라운드로 내보내기"},   // plan 31 task 7
        {Str::ExportRunInBackground, L"Run in Background", L"백그라운드로 전환"},
    };
    for (const auto& s : batch_texts) CHECK(tr(s.id, Lang::En) == s.en && tr(s.id, Lang::Ko) == s.ko);
    // Plan 14c task 2 (P14c-R0, R3, R4): presets.
    const struct {
        Str id;
        std::wstring_view en, ko;
    } preset_texts[] = {
        {Str::SecPresets, L"Presets", L"프리셋"},
        {Str::ActSaveAsPreset, L"Save as Preset…", L"프리셋으로 저장…"},
        {Str::MenuApplyPreset, L"Apply Preset", L"프리셋 적용"},
        {Str::PresetsNone, L"No presets", L"프리셋 없음"},
        {Str::PresetUpdate, L"Update with Current Settings", L"현재 설정으로 업데이트"},
        {Str::PresetRename, L"Rename…", L"이름 바꾸기…"},
        {Str::PresetDelete, L"Delete", L"삭제"},
        {Str::PresetDeleteQuestion, L"Delete the preset \"%1\"?", L"프리셋 \"%1\"을(를) 삭제할까요?"},
        {Str::PresetNameHint, L"Name", L"이름"},
        {Str::PresetSaveButton, L"Save", L"저장"},
        {Str::PresetSaveTitle, L"Save as Preset", L"프리셋으로 저장"},
        {Str::StepNewPreset, L"New Preset", L"새 프리셋"},
        {Str::StepRenamePreset, L"Rename Preset", L"프리셋 이름 바꾸기"},
        {Str::StepDeletePreset, L"Delete Preset", L"프리셋 삭제"},
        {Str::StepUpdatePreset, L"Update Preset", L"프리셋 업데이트"},
        {Str::StatusPresetApplied, L"Applied \"%1\" to %2 · %3 unchanged", L"\"%1\"을(를) %2에 적용함 · %3장은 그대로"},
        {Str::StatusNothingToSave, L"Nothing to save", L"저장할 사진이 없습니다"},
        {Str::StatusPresetsNewer, L"The presets file is from a newer OTARU and is only read", L"프리셋 파일이 더 새로운 OTARU의 것이라 읽기만 합니다"},
        {Str::StatusPresetsUnreadable, L"The presets file could not be read, so presets are only read this session", L"프리셋 파일을 읽지 못해 이번에는 프리셋을 읽기만 합니다"},
        {Str::WorkPreset, L"Applying preset %1%", L"프리셋 적용하는 중 %1%"},
        {Str::StatusListStepUndone, L"Undone: %1", L"실행 취소: %1"},
        {Str::StatusListStepRedone, L"Redone: %1", L"다시 실행: %1"},
        {Str::StatusListStepSkipped, L"Skipped: %1 (the preset list has changed)", L"건너뜀: %1 (프리셋 목록이 바뀌었습니다)"},
        {Str::ErrorPresetsWrite, L"The presets file could not be saved: ", L"프리셋 파일을 저장하지 못했습니다: "},
    };
    for (const auto& s : preset_texts) CHECK(tr(s.id, Lang::En) == s.en && tr(s.id, Lang::Ko) == s.ko);
    // Plan 14c task 3 (P14c-R0, R5..R7): collections.
    const struct {
        Str id;
        std::wstring_view en, ko;
    } collection_texts[] = {
        {Str::SecCollections, L"Collections", L"콜렉션"},
        {Str::CollectionAllPhotos, L"All Photos", L"모든 사진"},
        {Str::ActNewCollection, L"New Collection…", L"새 콜렉션…"},
        {Str::CollectionIncludeSelected, L"Include selected photos", L"선택한 사진 포함"},
        {Str::CollectionCreateButton, L"Create", L"만들기"},
        {Str::MenuAddToCollection, L"Add to Collection", L"콜렉션에 추가"},
        {Str::ActRemoveFromCollection, L"Remove from Collection", L"콜렉션에서 제거"},
        {Str::CollectionsNone, L"No collections", L"콜렉션 없음"},
        {Str::CollectionDeleteQuestion, L"Delete the collection \"%1\"? Its photos stay in the catalog.", L"콜렉션 \"%1\"을(를) 삭제할까요? 사진은 카탈로그에 그대로 남습니다."},
        {Str::StepNewCollection, L"New Collection", L"새 콜렉션"},
        {Str::StepRenameCollection, L"Rename Collection", L"콜렉션 이름 바꾸기"},
        {Str::StepDeleteCollection, L"Delete Collection", L"콜렉션 삭제"},
        {Str::StatusCollectionAdded, L"Added to \"%1\" · %2 · %3 already there", L"\"%1\"에 추가함 · %2 · %3장은 이미 있음"},
        {Str::StatusCollectionRemoved, L"Removed from \"%1\" · %2 · %3 not in it", L"\"%1\"에서 제거함 · %2 · %3장은 없었음"},
        {Str::StatusCollectionListSkipped, L"Skipped: %1 (the collection list has changed)", L"건너뜀: %1 (콜렉션 목록이 바뀌었습니다)"},
        {Str::ErrorCollectionsWrite, L"The collections file could not be saved: ", L"콜렉션 파일을 저장하지 못했습니다: "},
        {Str::StatusCollectionsUnreadable, L"Collections file could not be read", L"콜렉션 파일을 읽지 못했습니다"},
        {Str::StatusCollectionsNewer, L"The collections file is from a newer OTARU and is only read", L"콜렉션 파일이 더 새로운 OTARU의 것이라 읽기만 합니다"},
    };
    for (const auto& s : collection_texts) CHECK(tr(s.id, Lang::En) == s.en && tr(s.id, Lang::Ko) == s.ko);
    // Plan 14c task 4 (P14c-R8, R9): Reset Settings and the top bar's more menu; the section ↺'s tool tip is unchanged.
    const struct {
        Str id;
        std::wstring_view en, ko;
    } reset_texts[] = {
        {Str::ActResetSettings, L"Reset Settings", L"설정 초기화"},
        {Str::ActMore, L"More", L"더 보기"},
        {Str::StatusReset, L"Reset to defaults · %1 · %2 unchanged", L"초기값으로 되돌림 · %1 · %2장은 그대로"},
        {Str::WorkReset, L"Resetting %1%", L"초기화하는 중 %1%"},
        {Str::MenuSort, L"Sort", L"정렬"},
        {Str::ActSortName, L"File Name", L"파일 이름"},
        {Str::ActSortTime, L"Capture Time", L"촬영 시각"},
        {Str::ActSortAsc, L"Ascending", L"오름차순"},
        {Str::ActSortDesc, L"Descending", L"내림차순"},
        {Str::WorkReading, L"Reading capture times %1%", L"촬영 시각 읽는 중 %1%"},
        // plan 14c task 6 (P14c-R13): the grid header's cell size slider and the filter bar's tool tips (the Filter menu's words)
        {Str::GridCellSize, L"Cell size", L"칸 크기"},
        {Str::GridSquare, L"Square grid", L"정사각형 그리드"},
        {Str::GridMasonry, L"Masonry grid", L"메이슨리 그리드"},
        // plan 14c task 7 (P14c-R14): the Library right panel's Info section
        {Str::SecInfo, L"Info", L"정보"},
        {Str::InfoFileName, L"File name", L"파일명"},
        {Str::InfoFormat, L"Format", L"형식"},
        {Str::InfoCaptured, L"Captured", L"촬영 시각"},
        {Str::InfoCamera, L"Camera", L"카메라"},
        {Str::InfoLens, L"Lens", L"렌즈"},
        {Str::InfoExposure, L"Exposure", L"노출"},
        {Str::InfoSize, L"Size", L"크기"},
        {Str::InfoSelected, L"%1 photos selected", L"사진 %1장 선택됨"},
        {Str::ActFlagPick, L"Picked", L"고름"},
        {Str::ActFlagNone, L"Unflagged", L"플래그 없음"},
        {Str::ActFlagReject, L"Rejected", L"버림"},
        {Str::FilterAtLeast, L"At Least (≥)", L"이상 (≥)"},
        {Str::FilterAtMost, L"At Most (≤)", L"이하 (≤)"},
        {Str::FilterEqual, L"Exactly (=)", L"같음 (=)"},
        {Str::FilterEdited, L"Edited", L"편집함"},
        {Str::FilterUnedited, L"Unedited", L"편집 안 함"},
        {Str::ActFilterLock, L"Lock Filter", L"필터링 잠그기"},
        {Str::ActFilterClear, L"Clear Filter", L"필터링 지우기"},
        // plan 15 task 1 (P15-R6): the three marks groups' titles (the copy dialog's check boxes, the ↺ and its History row)
        {Str::SecBorder, L"Border", L"테두리"},
        {Str::SecDateStamp, L"Date Stamp", L"날짜 각인"},
        {Str::SecLightLeak, L"Light Leak", L"누광"},
    };
    for (const auto& s : reset_texts) CHECK(tr(s.id, Lang::En) == s.en && tr(s.id, Lang::Ko) == s.ko);
    // Plan 9 task 6b (P9-R26): the catalog.
    const struct {
        Str id;
        std::wstring_view en, ko;
    } catalog_texts[] = {
        {Str::ActNewCatalog, L"New Catalog…", L"새 카탈로그…"},
        {Str::ActOpenCatalog, L"Open Catalog…", L"카탈로그 열기…"},
        {Str::MenuRecentCatalogs, L"Open Recent Catalog", L"최근 카탈로그"},
        {Str::RecentCatalogsEmpty, L"No Recent Catalogs", L"최근 카탈로그 없음"},
        {Str::NewCatalogTitle, L"New catalog", L"새 카탈로그"},
        {Str::OpenCatalogTitle, L"Open catalog", L"카탈로그 열기"},
        {Str::FilterCatalog, L"OTARU catalogs (*.otaru)", L"OTARU 카탈로그 (*.otaru)"},
        {Str::CatalogMissing, L"The catalog was not found: ", L"카탈로그를 찾을 수 없습니다: "},
        {Str::CatalogLocked, L"Another OTARU window has this catalog open: ",
         L"다른 OTARU 창이 이 카탈로그를 열고 있습니다: "},
        {Str::CatalogUnreadable, L"The catalog could not be read. Nothing in it was changed: ",
         L"카탈로그를 읽을 수 없습니다. 안의 파일은 바꾸지 않았습니다: "},
        {Str::CatalogNewer, L"This catalog was made by a newer OTARU. Nothing in it was changed: ",
         L"더 새 OTARU가 만든 카탈로그입니다. 안의 파일은 바꾸지 않았습니다: "},
        {Str::CatalogNotCatalog, L"This folder is neither empty nor an OTARU catalog: ",
         L"비어 있는 폴더도 OTARU 카탈로그도 아닙니다: "},
        {Str::CatalogUseDefault, L"Open Default Catalog", L"기본 카탈로그 열기"},
        {Str::CatalogQuit, L"Quit", L"끝내기"},
        {Str::StatusCatalog, L"Catalog: ", L"카탈로그: "},
        {Str::ErrorCatalogSave, L"Could not save the catalog: ", L"카탈로그를 저장할 수 없습니다: "},
        {Str::CatalogNoDocuments, SYS(L"Windows", L"macOS") L" did not report a Documents folder, so there is no default catalog.",
         SYS(L"Windows가", L"macOS가") L" 문서 폴더를 알려 주지 않아 기본 카탈로그가 없습니다."},   // fix round 1 (M4)
        {Str::CatalogNotNamed, L"This folder is not an OTARU catalog (its name must end in .otaru): ",
         L"OTARU 카탈로그가 아닙니다(폴더 이름이 .otaru로 끝나야 합니다): "},
    };
    for (const auto& s : catalog_texts) CHECK(tr(s.id, Lang::En) == s.en && tr(s.id, Lang::Ko) == s.ko);
    // Plan 9 task 9 (P9-R15, P9-R22): the grid; the top bar's Library half reads ModeLibrary.
    const struct {
        Str id;
        std::wstring_view en, ko;
    } grid_texts[] = {
        {Str::ActGrid, L"Grid", L"그리드"},
        {Str::ActRowUp, L"Row Up", L"위 줄"},
        {Str::ActRowDown, L"Row Down", L"아래 줄"},
        {Str::ModeLibrary, L"Library", L"라이브러리"},
    };
    for (const auto& s : grid_texts) CHECK(tr(s.id, Lang::En) == s.en && tr(s.id, Lang::Ko) == s.ko);
    // Plan 10 task 7c (P10-R23): the export dialog's Color space row; the four names read the same in both languages.
    const struct {
        Str id;
        std::wstring_view en, ko;
    } space_texts[] = {
        {Str::ExportColorSpace, L"Color space", L"색공간"},
        {Str::SpaceSrgb, L"sRGB", L"sRGB"},
        {Str::SpaceDisplayP3, L"Display P3", L"Display P3"},
        {Str::SpaceAdobeRgb, L"Adobe RGB", L"Adobe RGB"},
        {Str::SpaceProPhoto, L"ProPhoto RGB", L"ProPhoto RGB"},
    };
    for (const auto& s : space_texts) CHECK(tr(s.id, Lang::En) == s.en && tr(s.id, Lang::Ko) == s.ko);
    // Plan 14 task 6 (P14-R5, R6, R7, R10): the catalog flow's texts; the first two keep a count's "photo" singular.
    const struct {
        Str id;
        std::wstring_view en, ko;
    } catalog_flow_texts[] = {
        {Str::ActSaveCatalog, L"Save Catalog", L"카탈로그 저장"},
        {Str::ActSaveCatalogAs, L"Save Catalog As…", L"다른 이름으로 카탈로그 저장…"},
        {Str::ActImport, L"Import…", L"가져오기…"},
        {Str::ActShowCatalogPhotos, L"Show Catalog Photos", L"카탈로그 사진 보기"},
        {Str::CatalogLocation, L"Catalog: ", L"카탈로그: "},
        {Str::StatusImported, L"%1 new · %2 already there", L"새 사진 %1장 · 이미 있는 사진 %2장"},
        {Str::StatusCatalogSaved, L"Saved · ", L"저장됨 · "},
    };
    for (const auto& s : catalog_flow_texts) CHECK(tr(s.id, Lang::En) == s.en && tr(s.id, Lang::Ko) == s.ko);
    CHECK(tr(Str::StatusUndone, Lang::En) == L"Undone for %1 · %2 skipped");   // %1 is "1 photo" / "3 photos"
    // plan 27 final review (I1): the Import window's reason line when the destination is on, in, above or on the card of the source
    CHECK(tr(Str::ImportDestOnSource, Lang::En) == L"Choose a destination outside the source");
    CHECK(tr(Str::ImportDestOnSource, Lang::Ko) == L"가져올 곳 밖의 폴더를 고르세요");
    // plan 14b task 4 (P14b-R7, R16): the worker's refusal and the bar's three names; %1 is the percent (the refusal's: photos done, in all)
    const struct {
        Str id;
        std::wstring_view en, ko;
    } worker_texts[] = {
        {Str::StatusBusy, L"Busy: %1 / %2 photos", L"처리 중: %1 / %2장"},
        {Str::WorkPasting, L"Pasting %1%", L"붙여넣는 중 %1%"},
        {Str::WorkUndoing, L"Undoing %1%", L"실행 취소 중 %1%"},
        {Str::WorkRedoing, L"Redoing %1%", L"다시 실행 중 %1%"},
    };
    for (const auto& s : worker_texts) CHECK(tr(s.id, Lang::En) == s.en && tr(s.id, Lang::Ko) == s.ko);
    // plan 15 task 6 (P15-R5, R6): the Light Leak, Date Stamp and Border sections' words in both languages; the choice names run in
    // controls.hpp's order (leak_kind_name ...)
    const struct {
        Str id;
        std::wstring_view en, ko;
    } marks_texts[] = {
        {Str::SecLightLeak, L"Light Leak", L"누광"},
        {Str::SecDateStamp, L"Date Stamp", L"날짜 각인"},
        {Str::SecBorder, L"Border", L"테두리"},
        {Str::LeakKind, L"Kind", L"종류"},
        {Str::LeakAmount, L"Amount", L"양"},
        {Str::LeakSize, L"Size", L"크기"},
        {Str::LeakNew, L"New Leak", L"새 누광"},
        {leak_kind_name(0), L"Random", L"무작위"},
        {leak_kind_name(1), L"Roll End", L"필름 끝"},
        {leak_kind_name(2), L"Bands", L"띠"},
        {leak_kind_name(3), L"Wash", L"넓은 번짐"},
        {leak_kind_name(4), L"Sprocket Holes", L"퍼포레이션"},
        {leak_kind_name(5), L"Film Edge", L"필름 가장자리"},
        {leak_kind_name(6), L"Streaks", L"가는 줄"},
        {leak_kind_name(7), L"Film Window", L"필름 창"},
        {leak_kind_name(8), L"From the Front", L"앞쪽 빛"},
        {Str::StampFormat, L"Format", L"형식"},
        {Str::StampCorner, L"Corner", L"모서리"},
        {Str::StampSize, L"Size", L"크기"},
        {Str::StampBrightness, L"Brightness", L"밝기"},
        {stamp_format_name(0), L"'YY MM DD", L"'YY MM DD"},
        {stamp_format_name(1), L"DD MM 'YY", L"DD MM 'YY"},
        {stamp_format_name(2), L"YYYY MM DD", L"YYYY MM DD"},
        {Str::StampCamera, L"Camera", L"카메라"},
        {stamp_camera_name(0), L"Contax T2", L"Contax T2"},
        {stamp_camera_name(1), L"Konica BiGmini F", L"Konica BiGmini F"},
        {stamp_camera_name(2), L"Nikon AF600 QD", L"Nikon AF600 QD"},
        {stamp_camera_name(3), L"Fujifilm NATURA CLASSICA", L"Fujifilm NATURA CLASSICA"},
        {stamp_corner_name(0), L"On Camera", L"정방향"},
        {stamp_corner_name(1), L"Flip Camera", L"역방향"},
        {Str::BorderStyle, L"Style", L"스타일"},
        {Str::BorderWidth, L"Width", L"두께"},
        {border_style_name(0), L"None", L"없음"},
        {border_style_name(1), L"Black", L"검정"},
        {border_style_name(2), L"White", L"흰색"},
        {border_style_name(3), L"35 mm", L"35 mm"},
        {border_style_name(4), L"Film edge", L"필름 가장자리"},
        {border_style_name(5), L"120 film", L"120 필름(중형)"},
        {Str::UnitPercent, L" %", L" %"},
        {Str::StatusNoCaptureTime, L"No capture time: the date stamp is left out", L"촬영 시각이 없어 날짜 각인을 넣지 않습니다"},
    };
    for (const auto& s : marks_texts) CHECK(tr(s.id, Lang::En) == s.en && tr(s.id, Lang::Ko) == s.ko);
    set_language(Lang::Ko);
    CHECK(language() == Lang::Ko);
    CHECK(tr(Str::StatusReady) == tr(Str::StatusReady, Lang::Ko));
    set_language(Lang::En);
    CHECK(tr(Str::StatusReady) == tr(Str::StatusReady, Lang::En));
    // plan 14c task 1: "No catalog" and the History names of a preset and a reset
    CHECK(tr(Str::InfoNoCatalog, Lang::En) == L"No catalog" && has_hangul(tr(Str::InfoNoCatalog, Lang::Ko)));
    const otaru::RenderSettings plain = app_default_settings();
    const ProfileChoices no_profiles;
    for (const Lang l : {Lang::En, Lang::Ko}) {
        set_language(l);
        CHECK(step_label("apply_preset", plain, otaru::Vec2{}, no_profiles) == tr(Str::StepApplyPreset, l));   // an older record's
        // plan 34: the preset's name as it was, whatever is in it (also the endings and '#' other ids use)
        for (const wchar_t* name : {L"Warm", L"#1 %2 look", L"따뜻한 필름", L"a_reset", L"mask_show#2"})
            CHECK(step_label("apply_preset#" + narrow(name), plain, otaru::Vec2{}, no_profiles) ==
                  std::wstring(tr(Str::StepApplyPreset, l)) + L": " + name);
        CHECK(step_label("reset_settings", plain, otaru::Vec2{}, no_profiles) == tr(Str::StepResetSettings, l));
        CHECK(step_label("ai_change", plain, otaru::Vec2{}, no_profiles) == (l == Lang::En ? L"AI change" : L"AI가 바꿈"));   // plan 33 (R17)
        CHECK(otaru::app::setting_name("exposure_ev") == tr(Str::ExposureEv, l) && otaru::app::setting_name("no such id") == L"no such id");
        CHECK(otaru::app::setting_name("grain_rms_scale").starts_with(tr(Str::SecGrain, l)));
        CHECK(step_label("new_preset", plain, otaru::Vec2{}, no_profiles) == tr(Str::StepNewPreset, l));   // plan 14c task 2: the list steps
        CHECK(step_label("rename_preset", plain, otaru::Vec2{}, no_profiles) == tr(Str::StepRenamePreset, l));
        CHECK(step_label("delete_preset", plain, otaru::Vec2{}, no_profiles) == tr(Str::StepDeletePreset, l));
        // plan 15c task 2 (P15c-R7): the Crop & Rotate steps' names
        for (const auto& [id, str] : {std::pair<const char*, Str>{"crop", Str::StepCrop}, {"crop_angle", Str::StepCropAngle},
                                      {"crop_aspect", Str::StepCropAspect}, {"rotate_left", Str::StepRotateLeft},
                                      {"rotate_right", Str::StepRotateRight}, {"flip_horizontal", Str::StepFlipHorizontal},
                                      {"flip_vertical", Str::StepFlipVertical}, {"crop_cancel", Str::StepCropCancel},
                                      {"guide_add", Str::StepGuideAdd}, {"guide_move", Str::StepGuideMove}, {"guide_remove", Str::StepGuideRemove}})
            CHECK(step_label(id, plain, otaru::Vec2{}, no_profiles) == tr(str, l));
        // plan 14c task 4: every group's ↺ names its step "<group id>_reset": the section's title and the ↺'s words
        for (size_t g = 0; g < kCopyGroups; ++g)
            CHECK(step_label(std::string(copy_group_id(CopyGroup(g))) + "_reset", plain, otaru::Vec2{}, no_profiles) ==
                  std::wstring(tr(copy_group_title(CopyGroup(g)), l)) + L" " + std::wstring(tr(Str::SectionReset, l)));
    }
    set_language(Lang::En);
    CHECK(tr(Str::StepApplyPreset, Lang::En) == L"Apply Preset" && tr(Str::StepResetSettings, Lang::En) == L"Reset Settings");
    CHECK(has_hangul(tr(Str::StepApplyPreset, Lang::Ko)) && has_hangul(tr(Str::StepResetSettings, Lang::Ko)));
}

fs::path scratch() {
    const fs::path d = fs::current_path() / "app_config_test";
    std::error_code ec;
    fs::remove_all(d, ec);
    return d;
}

void write(const fs::path& f, const std::string& text) {
    fs::create_directories(f.parent_path());
    std::ofstream(f, std::ios::binary) << text;
}

void test_config() {
    const fs::path d = scratch(), f = d / "OTARU" / "app.json";
    CHECK(load_app_config(f) == AppConfig{});   // missing
    write(f, R"({"language":"ko","window_geometry":"AdnQywADAAA=","left_panel":false,"right_panel":true})");
    {
        const AppConfig c = load_app_config(f);
        CHECK(c.language == Lang::Ko && c.window_geometry == "AdnQywADAAA=" && !c.left_panel && c.right_panel);
    }
    write(f, R"({"language":"ko","left_panel":"no"})");   // an ill-typed key keeps its default
    {
        const AppConfig c = load_app_config(f);
        CHECK(c.language == Lang::Ko && c.left_panel && c.right_panel && c.window_geometry.empty());
    }
    for (const char* bad : {"{", "", "[1]", R"({"language":"fr"})", R"({"language":3})", R"({})"}) {
        write(f, bad);
        CHECK(load_app_config(f) == AppConfig{});
    }
    write(f, R"({"scope":"waveform","waveform":"parade"})");   // P8-R15: the scopes card's choice
    {
        const AppConfig c = load_app_config(f);
        CHECK(c.scope == ScopeKind::Waveform && c.waveform == WaveMode::Parade && c.language == Lang::En);
    }
    write(f, R"({"scope":"vectorscope"})");   // P15-R9: the third scope, saved and read back
    CHECK(load_app_config(f).scope == ScopeKind::Vector);
    {
        AppConfig v;
        v.scope = ScopeKind::Vector;
        save_app_config(f, v);
        CHECK(load_app_config(f) == v);
    }
    write(f, R"({"scope":"vector","waveform":"cie"})");   // unknown values keep the defaults
    CHECK(load_app_config(f) == AppConfig{});
    CHECK(AppConfig{}.scope == ScopeKind::Histogram && AppConfig{}.waveform == WaveMode::Rgb);
    CHECK(!AppConfig{}.carry_settings);   // owner 2026-11-26, spec 6.70 3: off at first
    // P8-R17: the theme, Dark Gray by default and for a value it does not know.
    write(f, R"({"theme":"light_gray"})");
    CHECK(load_app_config(f).theme == otaru::app::theme::ThemeName::LightGray);
    write(f, R"({"theme":"sepia"})");
    CHECK(load_app_config(f) == AppConfig{});
    CHECK(AppConfig{}.theme == otaru::app::theme::ThemeName::DarkGray);
    // P8-R19: each theme's canvas surround, first that theme's own grey; an unknown value keeps it.
    using otaru::app::theme::Surround;
    CHECK(AppConfig{}.surround_dark_gray == Surround::DarkGray &&
          AppConfig{}.surround_light_gray == Surround::LightGray);
    write(f, R"({"surround_dark_gray":"medium_gray","surround_light_gray":"teal"})");
    {
        const AppConfig c = load_app_config(f);
        CHECK(c.surround_dark_gray == Surround::MediumGray && c.surround_light_gray == Surround::LightGray);
    }
    write(f, R"({"surround_dark_gray":"teal","surround_light_gray":"black"})");
    {
        const AppConfig c = load_app_config(f);
        CHECK(c.surround_dark_gray == Surround::DarkGray && c.surround_light_gray == Surround::Black);
    }
    write(f, R"({"surround_dark_gray":1,"surround_light_gray":"Light_Gray"})");   // ill-typed, not the exact name
    CHECK(load_app_config(f) == AppConfig{});
    // P8-R23: the waveform's scale, 10-bit by default and for a value it does not know.
    CHECK(AppConfig{}.wave_scale == WaveScale::TenBit);
    write(f, R"({"waveform_scale":"percent"})");
    {
        const AppConfig c = load_app_config(f);
        CHECK(c.wave_scale == WaveScale::Percent && c.waveform == WaveMode::Rgb && c.scope == ScopeKind::Histogram);
    }
    write(f, R"({"waveform_scale":"10bit"})");
    CHECK(load_app_config(f) == AppConfig{});
    for (const char* bad :
         {R"({"waveform_scale":"ire"})", R"({"waveform_scale":100})", R"({"waveform_scale":"Percent"})"}) {
        write(f, bad);
        CHECK(load_app_config(f) == AppConfig{});
    }
    // P8-R28: the click zoom, 100 % (1) by default; 300 is read as 3, 6 as 1/16 (spec item 154), a percent no level has keeps 100 %.
    CHECK(AppConfig{}.click_zoom == 1);
    write(f, R"({"click_zoom":300})");
    CHECK(load_app_config(f).click_zoom == 3);
    write(f, R"({"click_zoom":6})");
    CHECK(load_app_config(f).click_zoom == 1.0 / 16);
    {
        AppConfig third;
        third.click_zoom = 1.0 / 3;
        save_app_config(f, third);
        CHECK(load_app_config(f).click_zoom == 1.0 / 3);
    }
    for (const char* other : {R"({"click_zoom":250})", R"({"click_zoom":"300"})", R"({"click_zoom":100})"}) {
        write(f, other);
        CHECK(load_app_config(f) == AppConfig{});
    }

    // P8-R29: the I info overlay, off by default and for a value it does not know.
    CHECK(AppConfig{}.info_overlay == InfoOverlay::Off);
    for (const auto& [text, mode] : {std::pair{"off", InfoOverlay::Off}, std::pair{"info1", InfoOverlay::Info1},
                                     std::pair{"info2", InfoOverlay::Info2}}) {
        write(f, std::string(R"({"info_overlay":")") + text + R"("})");
        const AppConfig c = load_app_config(f);
        CHECK(c.info_overlay == mode && c.click_zoom == 1 && c.theme == otaru::app::theme::ThemeName::DarkGray);
        AppConfig d;
        d.info_overlay = mode;
        save_app_config(f, d);
        CHECK(load_app_config(f) == d);
    }
    for (const char* other : {R"({"info_overlay":"info3"})", R"({"info_overlay":"Info1"})", R"({"info_overlay":1})"}) {
        write(f, other);
        CHECK(load_app_config(f) == AppConfig{});
    }

    // P8-R30: the right card's width (318 .. 720, P9-R25) and the scopes card's plot (81 .. 324), 12.1's 318 and 81 by
    // default; a number outside its range or not whole keeps the default.
    CHECK(AppConfig{}.right_width == 318 && AppConfig{}.scope_plot == 81);
    write(f, R"({"right_width":480,"scope_plot":161})");
    {
        const AppConfig c = load_app_config(f);
        CHECK(c.right_width == 480 && c.scope_plot == 161 && c.click_zoom == 1);
    }
    write(f, R"({"right_width":720,"scope_plot":324})");
    {
        const AppConfig c = load_app_config(f);
        CHECK(c.right_width == 720 && c.scope_plot == 324);
    }
    // P9-R25 (the Figma spec's question 11, controller's ruling): a saved 360, the old default, is read as unset, so
    // the card opens at the new 318; any other width in the range is kept (318 and 361 here).
    for (const int kept : {318, 361}) {
        write(f, R"({"right_width":)" + std::to_string(kept) + "}");
        CHECK_EQ(load_app_config(f).right_width, kept);
    }
    write(f, R"({"right_width":360})");
    CHECK(load_app_config(f) == AppConfig{});
    for (const char* other : {R"({"right_width":317,"scope_plot":80})", R"({"right_width":1000,"scope_plot":325})",
                              R"({"right_width":480.5,"scope_plot":161.5})", R"({"right_width":"480","scope_plot":"161"})",
                              R"({"right_width":-480,"scope_plot":true})"}) {
        write(f, other);
        CHECK(load_app_config(f) == AppConfig{});
    }
    {
        AppConfig d;
        d.right_width = 480;
        d.scope_plot = 161;
        save_app_config(f, d);
        CHECK(load_app_config(f) == d);
        std::ifstream in(f, std::ios::binary);
        const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        CHECK(text.find(R"("right_width":480)") != std::string::npos &&
              text.find(R"("scope_plot":161)") != std::string::npos);
    }

    // P8-R34: the export name template, UTF-8; empty, missing or not a string: {name}. Plan 30 task 1: it lives in app.json's "export" object ("template");
    // the old key "export_template" is still read when there is no "export".
    CHECK(AppConfig{}.export_settings.tmpl == L"{name}");
    write(f, "{\"export_template\":\"\xEC\x97\xAC\xED\x96\x89_{name}_{film}\"}");   // 여행_{name}_{film}
    CHECK(load_app_config(f).export_settings.tmpl == L"여행_{name}_{film}");
    for (const char* other : {R"({"export_template":""})", R"({"export_template":3})", R"({"export_template":null})",
                              R"({"export_template":["{film}"]})"}) {
        write(f, other);
        CHECK(load_app_config(f) == AppConfig{});
    }
    {
        AppConfig d;
        d.export_settings.tmpl = L"{date}-{name} 필름 {film}";
        save_app_config(f, d);
        CHECK(load_app_config(f) == d);
        {
            std::ifstream in(f, std::ios::binary);   // closed before the next save renames over the file
            const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
            CHECK(text.find("\"template\":\"{date}-{name} \xED\x95\x84\xEB\xA6\x84 {film}\"") !=
                  std::string::npos);
        }
        d.export_settings.tmpl.clear();   // saved empty, read back as {name}
        save_app_config(f, d);
        CHECK(load_app_config(f) == AppConfig{});
    }

    // P8-R35: carry the settings to the next photo, off by default (owner 2026-11-26, spec 6.70 3; on before); only a JSON boolean is read.
    CHECK(!AppConfig{}.carry_settings);
    write(f, R"({"carry_settings":true})");
    CHECK(load_app_config(f).carry_settings);
    write(f, R"({"carry_settings":false})");
    CHECK(load_app_config(f) == AppConfig{});
    for (const char* other : {R"({"carry_settings":"yes"})", R"({"carry_settings":0})", R"({"language":"en"})"}) {
        write(f, other);
        CHECK(load_app_config(f) == AppConfig{});
    }
    {
        AppConfig d;
        d.carry_settings = true;
        save_app_config(f, d);
        CHECK(load_app_config(f) == d);
        std::ifstream in(f, std::ios::binary);
        const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        CHECK(text.find(R"("carry_settings":true)") != std::string::npos);
    }

    // P9-R26: the last catalog (a string, else none) and the recent catalogs, newest first, at most 10 read back; UTF-8
    // (Korean paths) both ways; a non-string or empty entry alone is left out; anything but an array keeps none.
    // app.json no longer keeps the recent folders (the open catalog does): an old file's "recent_folders" is neither
    // read nor written back.
    CHECK(AppConfig{}.last_catalog.empty() && AppConfig{}.recent_catalogs.empty());
    {
        AppConfig d;
        d.last_catalog = L"D:\\사진\\여행.otaru";
        for (int i = 0; i < 11; ++i)
            d.recent_catalogs.push_back(fs::path(L"D:\\카탈로그\\여행 " + std::to_wstring(i) + L".otaru"));
        save_app_config(f, d);
        const AppConfig c = load_app_config(f);
        CHECK_EQ(c.recent_catalogs.size(), size_t(10));
        d.recent_catalogs.resize(10);
        CHECK(c == d);
    }
    // D:\사진.otaru in UTF-8
    write(f, "{\"recent_catalogs\":[\"C:\\\\a.otaru\",3,\"D:\\\\\xEC\x82\xAC\xEC\xA7\x84.otaru\",null,\"\"]}");
    CHECK(load_app_config(f).recent_catalogs == std::vector<fs::path>({L"C:\\a.otaru", L"D:\\사진.otaru"}));
    for (const char* other : {R"({"recent_catalogs":"C:\\a.otaru"})", R"({"recent_catalogs":{"a":"C:\\a.otaru"}})",
                              R"({"recent_catalogs":[1,2]})", R"({"last_catalog":5})",
                              R"({"last_catalog":["C:\\a.otaru"]})", R"({"last_catalog":null})"}) {
        write(f, other);
        CHECK(load_app_config(f) == AppConfig{});
    }
    write(f, R"({"language":"ko","recent_folders":["C:\\a"]})");   // a plan 9 task 4-6 file
    {
        const AppConfig c = load_app_config(f);
        CHECK(c.language == Lang::Ko);
        save_app_config(f, c);
        std::ifstream in(f, std::ios::binary);
        const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        CHECK(text.find("recent_folders") == std::string::npos &&
              text.find(R"("recent_catalogs":[])") != std::string::npos);
    }

    // P9-R14: the film strip shown, on by default; only a JSON boolean is read.
    CHECK(AppConfig{}.filmstrip);
    write(f, R"({"filmstrip":false})");
    CHECK(!load_app_config(f).filmstrip);
    write(f, R"({"filmstrip":true})");
    CHECK(load_app_config(f) == AppConfig{});
    for (const char* other : {R"({"filmstrip":"no"})", R"({"filmstrip":0})", R"({"filmstrip":null})"}) {
        write(f, other);
        CHECK(load_app_config(f) == AppConfig{});
    }
    {
        AppConfig d;
        d.filmstrip = false;
        save_app_config(f, d);
        CHECK(load_app_config(f) == d);
        std::ifstream in(f, std::ios::binary);
        const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        CHECK(text.find(R"("filmstrip":false)") != std::string::npos);
    }

    // P10-R23: the export colour space, a colour name; missing, not a string or unknown: sRGB; written back as read. Plan 30 task 1: "color_space" in "export"
    // (the old key "export_color_space" is read when there is no "export").
    CHECK(AppConfig{}.export_settings.space == otaru::ExportSpace::sRGB);
    write(f, R"({"export_color_space":"Display P3"})");
    CHECK(load_app_config(f).export_settings.space == otaru::ExportSpace::DisplayP3);
    for (const char* other : {R"({"export_color_space":"x"})", R"({"export_color_space":5})", R"({})",
                              R"({"export_color_space":"Adobe RGB"})", R"({"export_color_space":null})"}) {
        write(f, other);
        CHECK(load_app_config(f) == AppConfig{});
    }
    for (const char* name : {"sRGB", "Display P3", "Adobe RGB (1998)", "ProPhoto RGB"}) {
        AppConfig d;
        d.export_settings.space = *otaru::export_space_from(name);
        save_app_config(f, d);
        CHECK(load_app_config(f) == d);
        std::ifstream in(f, std::ios::binary);
        const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        CHECK(text.find(std::string(R"("color_space":")") + name + "\"") != std::string::npos);
    }

    // P11-R7: Settings › Auto Exposure, off by default; only a JSON boolean is read.
    CHECK(!AppConfig{}.auto_exposure);
    write(f, R"({"auto_exposure":true})");
    CHECK(load_app_config(f).auto_exposure);
    for (const char* other : {R"({"auto_exposure":"yes"})", R"({"auto_exposure":1})", R"({"auto_exposure":null})",
                              R"({"auto_exposure":false})", R"({})"}) {
        write(f, other);
        CHECK(load_app_config(f) == AppConfig{});
    }
    {
        AppConfig d;
        d.auto_exposure = true;
        save_app_config(f, d);
        CHECK(load_app_config(f) == d);
        std::ifstream in(f, std::ios::binary);
        const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        CHECK(text.find(R"("auto_exposure":true)") != std::string::npos);
    }

    // Plan 33 task 4 (R14): Settings › Allow AI Control, off by default; only the JSON boolean true turns it on.
    CHECK(!AppConfig{}.ai_control);
    write(f, R"({"ai_control":true})");
    CHECK(load_app_config(f).ai_control);
    for (const char* other : {R"({"ai_control":"yes"})", R"({"ai_control":1})", R"({"ai_control":null})", R"({"ai_control":false})", R"({"ai_control":[true]})", R"({})"}) {
        write(f, other);
        CHECK(load_app_config(f) == AppConfig{});
    }
    {
        AppConfig d;
        d.ai_control = true;
        save_app_config(f, d);
        CHECK(load_app_config(f) == d);
    }

    // Settings › Catalogs AI Can See (owner 2027-01-01): nothing at first and for a wrong value; the ticks are kept beside "all"
    {
        namespace fs = std::filesystem;
        using otaru::app::ai_may_see, otaru::app::opened_catalogs;
        const fs::path root = fs::temp_directory_path(), one = root / L"One.otaru", two = root / L"둘.otaru", three = root / L"Three.otaru";
        CHECK(!ai_may_see({}, one));
        for (const char* other : {R"({"ai_all_catalogs":"yes"})", R"({"ai_all_catalogs":1})", R"({"ai_catalogs":true})", R"({"ai_catalogs":[1,"",null]})"}) {
            write(f, other);
            CHECK(load_app_config(f) == AppConfig{});
        }
        AppConfig d;
        d.last_catalog = one;
        d.recent_catalogs = {two, one};
        d.last_photos[otaru::app::last_photo_key(two)] = {root / L"x.jpg", 0};
        d.ai_catalogs = {two, three};
        save_app_config(f, d);
        CHECK(load_app_config(f) == d);
        CHECK(!ai_may_see(d, one) && ai_may_see(d, two) && ai_may_see(d, three));
        CHECK(opened_catalogs(d) == std::vector<fs::path>({otaru::app::normal_path(one), otaru::app::normal_path(two), otaru::app::normal_path(three)}));
        d.ai_all_catalogs = true;
        save_app_config(f, d);
        CHECK(load_app_config(f) == d && ai_may_see(d, one));
#ifdef _WIN32
        d.recent_catalogs = {L"\\\\server\\share\\Net.otaru"};
        CHECK(opened_catalogs(d).size() == 3);
#endif
    }

    // Plan 11 task 10 (P11-R14): the seven overlay keys, each saved as chosen and read back; clipping and the split are not
    // saved. A value the menu does not offer (or of another type) is that key's first value.
    {
        const AppConfig first;
        CHECK(first.guide == otaru::app::Guide::Off && first.guide_turn == 0 && first.grid_cells == 4 &&
              first.aspect == 0 && first.aspect_opacity == 0.75 && first.guide_colour == 0xFFFFFFu &&
              first.guide_opacity == 0.5);
        AppConfig d;
        d.guide = otaru::app::Guide::GoldenSpiral;
        d.guide_turn = 5;
        d.grid_cells = 12;
        d.aspect = 2.39;
        d.aspect_opacity = 0.9;
        d.guide_colour = 0xFFFF00u;
        d.guide_opacity = 0.25;
        save_app_config(f, d);
        CHECK(load_app_config(f) == d);
        {
            std::ifstream in(f, std::ios::binary);   // closed before the next save renames over the file
            const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
            for (const char* piece : {R"("guide":"golden_spiral")", R"("guide_turn":5)", R"("grid_cells":12)",
                                      R"("aspect":2.39)", R"("aspect_opacity":0.9)", R"("guide_colour":"yellow")",
                                      R"("guide_opacity":0.25)"})
                CHECK(text.find(piece) != std::string::npos);
            CHECK(text.find("clipping") == std::string::npos && text.find("split") == std::string::npos);
        }
        for (size_t i = 0; i < std::size(otaru::app::kGuideColours); ++i) {   // every colour, every guide, 4:5 and 3:2
            AppConfig c;
            c.guide_colour = otaru::app::kGuideColours[i];
            c.guide = otaru::app::Guide(1 + i);
            c.aspect = otaru::app::kAspects[5 + i];
            save_app_config(f, c);
            CHECK(load_app_config(f) == c);
        }
        for (const int cells : otaru::app::kGridCells) {   // the cycle's values are the guides' (2..16)
            CHECK(cells >= 2 && cells <= 16);
            AppConfig c;
            c.grid_cells = cells;
            save_app_config(f, c);
            CHECK(load_app_config(f).grid_cells == cells);
        }
        for (const char* other :
             {R"({"guide":"spiral2"})", R"({"guide":3})", R"({"guide":null})", R"({"guide_turn":8})", R"({"guide_turn":-1})",
              R"({"guide_turn":"2"})", R"({"guide_turn":1.5})", R"({"grid_cells":5})", R"({"grid_cells":"4"})",
              R"({"grid_cells":16})", R"({"aspect":2.5})", R"({"aspect":"2.39"})", R"({"aspect":-1})",
              R"({"aspect_opacity":0.6})", R"({"aspect_opacity":"0.9"})", R"({"guide_colour":"purple"})",
              R"({"guide_colour":16777215})", R"({"guide_opacity":0.3})", R"({"guide_opacity":null})"}) {
            write(f, other);
            CHECK(load_app_config(f) == AppConfig{});
        }
        write(f, R"({"guide_turn":7})");   // plan 34: 0..7 read as before, whatever each means now
        CHECK(load_app_config(f).guide_turn == 7);
        write(f, R"({"guide":"off","guide_turn":0,"grid_cells":4,"aspect":0,"aspect_opacity":0.75,"guide_colour":"white",
                     "guide_opacity":0.5})");
        CHECK(load_app_config(f) == AppConfig{});
    }

    AppConfig all{Lang::Ko, "AdnQywADAAA=", false, false, ScopeKind::Waveform, WaveMode::Luma,
                  WaveScale::Percent, otaru::app::theme::ThemeName::LightGray, Surround::White,
                  Surround::MediumGray, 3, InfoOverlay::Info2, 720, 324,
                  false, L"D:\\사진\\여행.otaru", {L"D:\\사진\\여행.otaru", L"C:\\b.otaru"}, false,
                  true, otaru::app::Guide::Harmonic, 1, 6, 1.85, 0.5, 0x00FFFFu, 0.75};
    all.export_settings.tmpl = L"{name}_{film}_{paper}_{date}";   // (these two were positional fields before plan 30 task 1)
    all.export_settings.space = otaru::ExportSpace::Rec709G24;
    const fs::path g = d / "new" / "sub" / "app.json";   // the folder does not exist yet
    save_app_config(g, all);
    CHECK(load_app_config(g) == all);
    {   // the zoom as the percent the user picked
        std::ifstream in(g, std::ios::binary);
        const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        CHECK(text.find(R"("click_zoom":300)") != std::string::npos);
    }
    save_app_config(g, AppConfig{});   // over an existing file
    CHECK(load_app_config(g) == AppConfig{});
    save_app_config(g, all);
    CHECK(load_app_config(g) == all);
    size_t files = 0;
    for (const auto& e : fs::directory_iterator(g.parent_path())) {
        files += e.is_regular_file();
        CHECK(e.path().filename() == L"app.json");   // no temp file left
    }
    CHECK_EQ(files, size_t(1));
    // Every surround name read in each key, and written back the same (the other key holds another value).
    const std::pair<const char*, Surround> names[] = {{"black", Surround::Black},
                                                      {"white", Surround::White},
                                                      {"dark_gray", Surround::DarkGray},
                                                      {"medium_gray", Surround::MediumGray},
                                                      {"light_gray", Surround::LightGray}};
    for (const auto& [name, s] : names) {
        write(f, std::string(R"({"surround_dark_gray":")") + name + R"(","surround_light_gray":")" + name + R"("})");
        const AppConfig read = load_app_config(f);
        CHECK(read.surround_dark_gray == s && read.surround_light_gray == s);
        AppConfig c;
        c.surround_dark_gray = s;
        c.surround_light_gray = s == Surround::Black ? Surround::White : Surround::Black;
        save_app_config(g, c);
        CHECK(load_app_config(g) == c);
        std::swap(c.surround_dark_gray, c.surround_light_gray);
        save_app_config(g, c);
        CHECK(load_app_config(g) == c);
    }

    // P14-R2: the last Copy Settings choice, "copy_sections" (group ids): the look bundle when missing, not an array or
    // holding no known id (an empty array is NOTHING checked, final fix round); the known ids alone when some are unknown; saved and read back the same; no other key moves.
    CHECK(AppConfig{}.copy_mask == look_mask());
    for (const char* other : {R"({"language":"en"})", R"({"copy_sections":"basic"})", R"({"copy_sections":{"a":"basic"}})",
                              R"({"copy_sections":["nope","also_not"]})", R"({"copy_sections":[1,null,true]})",
                              R"({"copy_sections":null})"}) {
        write(f, other);
        CHECK(load_app_config(f) == AppConfig{});
    }
    write(f, R"({"copy_sections":["exposure","nope","film_paper",3,"exposure"],"theme":"light_gray"})");
    {
        const AppConfig c = load_app_config(f);
        CHECK(c.copy_mask == mask_of({"exposure", "film_paper"}));
        CHECK(c.theme == otaru::app::theme::ThemeName::LightGray && c.language == Lang::En);
    }
    write(f, R"({"copy_sections":[]})");   // saved with nothing checked: loaded as nothing, not as the look bundle
    CHECK(load_app_config(f).copy_mask == CopyMask(0));
    for (const CopyMask m : {CopyMask(0), look_mask(), mask_of({"exposure", "white_balance"}), (CopyMask(1) << kCopyGroups) - 1}) {
        AppConfig d;
        d.copy_mask = m;
        d.right_width = 480;
        save_app_config(g, d);
        const AppConfig c = load_app_config(g);
        CHECK(c == d && c.copy_mask == m && c.right_width == 480);
        std::ifstream in(g, std::ios::binary);
        const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        CHECK(text.find(R"("copy_sections":[)") != std::string::npos);
    }

    // plan 14c task 6 (P14c-R13): the grid's cell size, "grid_cell": kGridCell when missing or not a whole number in 64..256; 64 and 256 kept;
    // saved and read back the same; no other key moves.
    CHECK(AppConfig{}.grid_cell == 112 && otaru::app::theme::kGridCell == 112);
    for (const char* other : {R"({})", R"({"grid_cell":63})", R"({"grid_cell":257})", R"({"grid_cell":"x"})", R"({"grid_cell":112.5})",
                              R"({"grid_cell":null})", R"({"grid_cell":true})", R"({"grid_cell":-1})"}) {
        write(f, other);
        CHECK(load_app_config(f) == AppConfig{});
    }
    for (const int cell : {64, 65, 200, 255, 256}) {
        write(f, std::string(R"({"grid_cell":)") + std::to_string(cell) + "}");
        CHECK(load_app_config(f).grid_cell == cell);
        AppConfig d;
        d.grid_cell = cell;
        d.right_width = 480;
        save_app_config(g, d);
        const AppConfig c = load_app_config(g);
        CHECK(c == d && c.grid_cell == cell && c.right_width == 480);
        std::ifstream in(g, std::ios::binary);
        const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        CHECK(text.find(std::string(R"("grid_cell":)") + std::to_string(cell)) != std::string::npos);
    }
    // owner 2026-12-29: the grid's layout, "grid_masonry": false when missing or not a boolean
    CHECK(!AppConfig{}.grid_masonry);
    write(f, R"({"grid_masonry":1})");
    CHECK(load_app_config(f) == AppConfig{});
    {
        AppConfig d;
        d.grid_masonry = true;
        save_app_config(g, d);
        CHECK(load_app_config(g) == d && load_app_config(g).grid_masonry);
    }

    // plan 15 task 3 (P15-R3, P15-R12): "lut_size" 17 | 33 | 65, "lut_input_space" (six names), "lut_output_space" (five: not
    // dwg_intermediate); missing or bad values are the defaults (33, sRGB, sRGB); saved and read back; no other key moves.
    CHECK(AppConfig{}.lut_size == 33 && AppConfig{}.lut_input == otaru::LutSpace::Srgb && AppConfig{}.lut_output == otaru::LutSpace::Srgb);
    for (const char* other : {R"({})", R"({"lut_size":16})", R"({"lut_size":"33"})", R"({"lut_size":33.5})", R"({"lut_size":129})",
                              R"({"lut_size":null})", R"({"lut_input_space":"rec709"})", R"({"lut_input_space":5})",
                              R"({"lut_output_space":"dwg_intermediate"})", R"({"lut_output_space":"nonsense"})",
                              R"({"lut_output_space":true})", R"({"lut_input_space":"SRGB"})"}) {
        write(f, other);
        CHECK(load_app_config(f) == AppConfig{});
    }
    for (const int n : {17, 33, 65}) {
        write(f, std::string(R"({"lut_size":)") + std::to_string(n) + "}");
        CHECK(load_app_config(f).lut_size == n);
    }
    write(f, R"({"lut_input_space":"dwg_intermediate","lut_output_space":"rec709_g24"})");   // DaVinci in, Gamma 2.4 out
    CHECK(load_app_config(f).lut_input == otaru::LutSpace::DwgIntermediate && load_app_config(f).lut_output == otaru::LutSpace::Rec709G24);
    for (int i = 0; i < 6; ++i) {
        for (int o = 0; o < 5; ++o) {
            AppConfig d;
            d.lut_size = i % 2 ? 65 : 17;
            d.lut_input = otaru::LutSpace(i);
            d.lut_output = otaru::LutSpace(o);
            d.right_width = 480;
            save_app_config(g, d);
            const AppConfig c = load_app_config(g);
            CHECK(c == d && c.right_width == 480);
            std::ifstream in(g, std::ios::binary);
            const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
            CHECK(text.find(std::string(R"("lut_input_space":")") + std::string(otaru::lut_space_name(d.lut_input)) + "\"") !=
                  std::string::npos);
            CHECK(text.find(std::string(R"("lut_output_space":")") + std::string(otaru::lut_space_name(d.lut_output)) + "\"") !=
                  std::string::npos);
        }
    }

    // plan 15c task 5 (P15c-R6): "crop_aspect", "crop_lock", "crop_custom"; defaults original, on, 3 : 2; bad values keep them; saved and read back
    {
        CHECK(AppConfig{}.crop_aspect == otaru::app::AspectPreset::Original && AppConfig{}.crop_lock && AppConfig{}.crop_custom_w == 3 &&
              AppConfig{}.crop_custom_h == 2);
        for (const char* bad : {R"({})", R"({"crop_aspect":"7x9","crop_lock":1,"crop_custom":{"w":0,"h":"x"}})", R"({"crop_aspect":3,"crop_custom":5})"})
            CHECK((write(f, bad), load_app_config(f) == AppConfig{}));
        write(f, R"({"crop_aspect":"16x9","crop_lock":false,"crop_custom":{"w":4,"h":101}})");
        const AppConfig c = load_app_config(f);
        CHECK(c.crop_aspect == otaru::app::AspectPreset::R16x9 && !c.crop_lock && c.crop_custom_w == 4 && c.crop_custom_h == 2);
        for (int i = 0; i < 8; ++i) {
            AppConfig d;
            d.crop_aspect = otaru::app::AspectPreset(i);
            d.crop_lock = i % 2;
            d.crop_custom_w = 1.5;
            save_app_config(g, d);
            CHECK(load_app_config(g) == d);
        }
    }

    // plan 15b task 2 (P15b-R1): "export_resize" (plan 30 task 1: "resize" in "export"; the old key is read when there is no "export"), each key on its own;
    // a missing or bad one keeps its default.
    {
        using otaru::app::ExportResize;
        using otaru::app::ResizeMode;
        using otaru::app::SizeUnit;
        CHECK(AppConfig{}.export_settings.resize == ExportResize{});
        for (const char* bad : {R"({})", R"({"export_resize":5})", R"({"export_resize":[]})",
                                R"({"export_resize":{"mode":"fit","unit":"furlong","width":-1,"height":"x","edge":1e9,"ppi":0}})",
                                R"({"export_resize":{"ppi":2401}})", R"({"export_resize":{"ppi":300.5}})",
                                R"({"export_resize":{"edge":500000}})",   // F4: over kSizeMax (the dialog's top), under the old 1e6
                                R"({"export_resize":{"mode":2}})"}) {
            write(f, bad);
            CHECK(load_app_config(f).export_settings.resize == ExportResize{});
        }
        write(f, R"({"export_resize":{"mode":"long_edge","unit":"cm","edge":25.4,"ppi":"x","width":"y"}})");   // good keys kept
        const ExportResize r = load_app_config(f).export_settings.resize;
        CHECK(r.mode == ResizeMode::LongEdge && r.unit == SizeUnit::Cm && r.edge == 25.4 && r.ppi == 300 && r.width == 0);
        for (const ResizeMode m : {ResizeMode::Original, ResizeMode::WidthHeight, ResizeMode::LongEdge, ResizeMode::ShortEdge,
                                   ResizeMode::Dimensions, ResizeMode::Megapixels, ResizeMode::Percent, ResizeMode::Canvas}) {
            for (const SizeUnit u : {SizeUnit::Px, SizeUnit::Inch, SizeUnit::Cm, SizeUnit::Mm}) {
                AppConfig d;
                d.export_settings.resize = {m, u, 1920, 1080.5, 2000, 72, 12.5, 250};
                save_app_config(g, d);
                CHECK(load_app_config(g) == d);
            }
        }
    }

    // plan 16b task 3 (P16b-R14..R18): "export_watermark", each key on its own.
    {
        using otaru::app::ExportWatermark;
        using otaru::app::WmPos;
        CHECK(AppConfig{}.export_watermark == ExportWatermark{});
        CHECK(AppConfig{}.export_settings.keep_grain);   // owner 2026-12-04: on by default; a bad value is the default, a bool is kept (plan 30 task 1: "keep_grain" in "export")
        for (const char* bad : {R"({})", R"({"export_keep_grain_size":1})", R"({"export_keep_grain_size":"false"})", R"({"export_keep_grain_size":null})"}) {
            write(f, bad);
            CHECK(load_app_config(f).export_settings.keep_grain);
        }
        write(f, R"({"export_keep_grain_size":false})");
        CHECK(!load_app_config(f).export_settings.keep_grain);
        {
            AppConfig off;
            off.export_settings.keep_grain = false;
            save_app_config(g, off);
            CHECK(!load_app_config(g).export_settings.keep_grain && load_app_config(g) == off);
        }
        // plan 29 task 3 (decisions 3, 5): the export dialog's two check boxes: "Default path" on at first, "open the folder" off; a non-bool is the default, a bool is kept
        // (plan 30 task 1: "default_path" and "open_after" in "export")
        CHECK(AppConfig{}.export_settings.default_path && !AppConfig{}.export_settings.open_after);
        for (const char* bad : {R"({})", R"({"export_default_path":0})", R"({"export_default_path":"false"})", R"({"export_default_path":null})"}) {
            write(f, bad);
            CHECK(load_app_config(f).export_settings.default_path);
        }
        for (const char* bad : {R"({})", R"({"export_open_folder":1})", R"({"export_open_folder":"true"})", R"({"export_open_folder":null})"}) {
            write(f, bad);
            CHECK(!load_app_config(f).export_settings.open_after);
        }
        {
            AppConfig flipped;
            flipped.export_settings.default_path = false, flipped.export_settings.open_after = true;
            save_app_config(g, flipped);
            CHECK(!load_app_config(g).export_settings.default_path && load_app_config(g).export_settings.open_after && load_app_config(g) == flipped);
        }
        // plan 31 task 7: "Export in background" is remembered in "export"; a file from before, or a non-bool, reads as off
        CHECK(!AppConfig{}.export_settings.background);
        for (const char* bad : {R"({})", R"({"export":{}})", R"({"export":{"background":1}})", R"({"export":{"background":"true"}})"}) {
            write(f, bad);
            CHECK(!load_app_config(f).export_settings.background);
        }
        {
            AppConfig on;
            on.export_settings.background = true;
            save_app_config(g, on);
            CHECK(load_app_config(g).export_settings.background && load_app_config(g) == on);
        }
        CHECK(AppConfig{}.confirm_remove_from_catalog);   // owner 2026-12-14: the Remove from Catalog box is on at first; a non-bool is the default, false is kept
        for (const char* bad : {R"({})", R"({"confirm_remove_from_catalog":0})", R"({"confirm_remove_from_catalog":"false"})", R"({"confirm_remove_from_catalog":null})"}) {
            write(f, bad);
            CHECK(load_app_config(f).confirm_remove_from_catalog);
        }
        {
            AppConfig off;
            off.confirm_remove_from_catalog = false;
            save_app_config(g, off);
            CHECK(!load_app_config(g).confirm_remove_from_catalog && load_app_config(g) == off);
        }
        CHECK(AppConfig{}.presets_height == 0);   // owner 2026-12-14: the Presets rows' height, 0 = automatic; a negative or non-whole value is 0, a whole number >= 1 is kept
        for (const char* bad : {R"({})", R"({"presets_height":-5})", R"({"presets_height":0})", R"({"presets_height":"90"})", R"({"presets_height":96.5})",
                                R"({"presets_height":null})", R"({"presets_height":true})"}) {
            write(f, bad);
            CHECK(load_app_config(f).presets_height == 0);
        }
        write(f, R"({"presets_height":96})");
        CHECK(load_app_config(f).presets_height == 96);
        {
            AppConfig on;
            on.presets_height = 130;
            save_app_config(g, on);
            CHECK(load_app_config(g).presets_height == 130 && load_app_config(g) == on);
        }
        {
            write(f, R"({"network_places":["\\\\nas\\photo",3,"",null]})");
            CHECK(load_app_config(f).network_places == std::vector<std::wstring>{L"\\\\nas\\photo"});
            write(f, R"({"network_places":"x"})");
            CHECK(load_app_config(f).network_places.empty());
            AppConfig on;
            on.network_places = {L"\\\\nas\\photo", L"\\\\pc\\d"};
            save_app_config(g, on);
            CHECK(load_app_config(g) == on);
        }
        CHECK(AppConfig{}.standard_limit_gib == 10);   // plan 22c (R3): the saved previews' limit, GiB; a whole number is held to 1..20, anything else is 10
        for (const char* bad : {R"({})", R"({"standard_limit_gib":"5"})", R"({"standard_limit_gib":7.5})", R"({"standard_limit_gib":null})", R"({"standard_limit_gib":true})"}) {
            write(f, bad);
            CHECK(load_app_config(f).standard_limit_gib == 10);
        }
        for (const auto& [text, want] : {std::pair{R"({"standard_limit_gib":0})", 1}, std::pair{R"({"standard_limit_gib":-4})", 1}, std::pair{R"({"standard_limit_gib":1})", 1},
                                         std::pair{R"({"standard_limit_gib":13})", 13}, std::pair{R"({"standard_limit_gib":20})", 20}, std::pair{R"({"standard_limit_gib":99})", 20},
                                         std::pair{R"({"standard_limit_gib":18446744073709551615})", 20}}) {
            write(f, text);
            CHECK(load_app_config(f).standard_limit_gib == want);
        }
        {
            AppConfig big;
            big.standard_limit_gib = 17;
            save_app_config(g, big);
            CHECK(load_app_config(g).standard_limit_gib == 17 && load_app_config(g) == big);
        }
        {   // import_key (plan 27 task 2, R12): the Import window's last choices; each key on its own, a wrong value is that key's default
            using otaru::app::ImportMode;
            using otaru::app::ImportOptions;
            using otaru::app::Organize;
            CHECK(AppConfig{}.import == ImportOptions{});
            CHECK(AppConfig{}.import.mode == ImportMode::Copy && AppConfig{}.import.source.empty() && AppConfig{}.import.subfolders &&
                  AppConfig{}.import.dest.empty() && AppConfig{}.import.organize == Organize::OneFolder);   // owner H3 2026-12-20: Into Selected Folder
            write(f, R"({})");   // no "import": the defaults
            CHECK(load_app_config(f).import == ImportOptions{});
            write(f, R"({"import":[]})");
            CHECK(load_app_config(f).import == ImportOptions{});
            write(f, R"({"import":{"mode":"add","source":"D:\\card","subfolders":false,"dest":"E:\\Photos","organize":"folder"}})");
            {
                const ImportOptions got = load_app_config(f).import;
                CHECK(got.mode == ImportMode::Add && got.source == fs::path(L"D:\\card") && !got.subfolders && got.dest == fs::path(L"E:\\Photos") &&
                      got.organize == Organize::OneFolder);
            }
            // a saved "date" still wins over the new default
            write(f, R"({"import":{"organize":"date"}})");
            CHECK(load_app_config(f).import.organize == Organize::ByDate);
            // a wrong organize is the default (the selected folder); the other keys stay
            write(f, R"({"import":{"mode":"add","source":"D:\\card","subfolders":false,"dest":"E:\\Photos","organize":"x"}})");
            {
                const ImportOptions got = load_app_config(f).import;
                CHECK(got.organize == Organize::OneFolder && got.mode == ImportMode::Add && got.source == fs::path(L"D:\\card") && !got.subfolders &&
                      got.dest == fs::path(L"E:\\Photos"));
            }
            // each other key on its own
            write(f, R"({"import":{"mode":"move","source":5,"subfolders":"yes","dest":null,"organize":"folder"}})");
            {
                const ImportOptions got = load_app_config(f).import;
                CHECK(got.mode == ImportMode::Copy && got.source.empty() && got.subfolders && got.dest.empty() && got.organize == Organize::OneFolder);
            }
            AppConfig on;
            on.import = {ImportMode::Add, L"D:\\\uC0AC\uC9C4", false, L"E:\\\uC5EC\uD589", Organize::OneFolder};
            save_app_config(g, on);
            CHECK(load_app_config(g).import == on.import && load_app_config(g) == on);
            on.import = {};
            save_app_config(g, on);
            CHECK(load_app_config(g) == on);
        }
        {   // plan 24 task 11 (P24-R12): the brush's A, B and eraser sets and the chip in use; each key on its own, numbers held to their ranges
            CHECK(AppConfig{}.brush_sets == BrushSets{} && AppConfig{}.brush_sets.use == BrushUse::A);
            for (const BrushSet& b : AppConfig{}.brush_sets.sets) CHECK((b == BrushSet{0.05, 50, 100, 100}));
            for (const char* bad : {R"({})", R"({"brush_sets":[]})", R"({"brush_sets":"a"})", R"({"brush_sets":{"a":5,"use":"c"}})",
                                    R"({"brush_sets":{"a":{"size":"big","feather":null},"use":2}})"}) {
                write(f, bad);
                CHECK(load_app_config(f).brush_sets == BrushSets{});
            }
            write(f, R"({"brush_sets":{"a":{"size":9,"feather":-4,"flow":250,"density":-1},"b":{"size":0.0001,"density":55},"erase":{"feather":12.5},"use":"erase"}})");
            const BrushSets got = load_app_config(f).brush_sets;
            CHECK((got.set(BrushUse::A) == BrushSet{kBrushSizeMax, 0, 100, 0}));   // held to 0.002..0.5 and 0..100
            CHECK((got.set(BrushUse::B) == BrushSet{kBrushSizeMin, 50, 100, 55}));
            CHECK((got.set(BrushUse::Erase) == BrushSet{0.05, 12.5, 100, 100}) && got.use == BrushUse::Erase);
            BrushSets mine;
            mine.set(BrushUse::A) = {0.031, 20, 80, 50};
            mine.set(BrushUse::B) = {0.2, 70, 40, 100};
            mine.set(BrushUse::Erase) = {0.01, 0, 100, 30};
            mine.swap_ab();   // `/`: B
            CHECK(mine.use == BrushUse::B);
            AppConfig on;
            on.brush_sets = mine;
            save_app_config(g, on);
            CHECK(load_app_config(g).brush_sets == mine && load_app_config(g) == on);
            mine.swap_ab();   // and back: A, saved as such
            on.brush_sets = mine;
            save_app_config(g, on);
            CHECK(load_app_config(g).brush_sets.use == BrushUse::A && load_app_config(g) == on);
        }
        for (const char* bad : {R"({})", R"({"export_watermark":"x"})", R"({"export_watermark":[]})",
                                R"({"export_watermark":{"pos":"mid","x":-0.1,"y":1.5,"size":11,"opacity":101}})",
                                R"({"export_watermark":{"image":5,"pos":3,"x":"a","y":null,"size":-1,"opacity":50.5}})",
                                R"({"export_watermark":{"opacity":-1}})"}) {
            write(f, bad);
            CHECK(load_app_config(f).export_watermark == ExportWatermark{});
        }
        write(f, R"({"export_watermark":{"pos":"tl","x":0.1,"y":9,"opacity":40,"image":"C:/a/logo.png"}})");   // good keys kept
        const AppConfig k = load_app_config(f);
        CHECK(k.export_watermark.pos == WmPos::TopLeft && k.export_watermark.x == 0.1 && k.export_watermark.y == ExportWatermark{}.y &&
              k.export_watermark.opacity == 40 && k.export_watermark.image == fs::path(L"C:/a/logo.png"));
        AppConfig d;   // the round trip, every place
        for (const WmPos p : {WmPos::TopLeft, WmPos::TopRight, WmPos::BottomLeft, WmPos::BottomRight, WmPos::BottomCentre}) {
            d.export_watermark = {fs::path(L"C:/\uD654\uC120/logo \uBA54.png"), p, 0.031, 0.047, 0.125, 35};
            save_app_config(g, d);
            CHECK(load_app_config(g) == d);
        }
        for (const bool on : {true, false}) {   // plan 16b task 4: the dialog's check, saved and read back
            d.export_watermark.on = on;
            save_app_config(g, d);
            CHECK(load_app_config(g) == d);
        }
        for (const char* bad : {R"({"export_watermark":{"on":1}})", R"({"export_watermark":{"on":"no"}})"}) {
            write(f, bad);
            CHECK(load_app_config(f).export_watermark.on);   // not a bool: on, as it was
        }
        write(f, R"({"export_watermark":{"on":false}})");
        CHECK(!load_app_config(f).export_watermark.on);
        // an old file without the keys reads as the defaults, and the other keys are written back as they were
        write(f, R"({"language":"ko","export_template":"{name}_x","export_resize":{"mode":"long_edge","edge":2000}})");
        const AppConfig old = load_app_config(f);
        CHECK(old.export_watermark == ExportWatermark{});
        save_app_config(g, old);
        const AppConfig back = load_app_config(g);
        CHECK(back == old && back.language == Lang::Ko && back.export_settings.tmpl == L"{name}_x" && back.export_settings.resize.edge == 2000);
    }

    // plan 30 task 1 (R13): "export" is the export dialog's settings as one object.
    {
        using otaru::app::Collision;
        using otaru::app::ExportResize;
        using otaru::app::MetaInclude;
        using otaru::app::ResizeMode;
        const auto text_of = [](const fs::path& p) {
            std::ifstream in(p, std::ios::binary);
            return std::string{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        };
        // export_object_round_trip
        AppConfig d;
        ExportSettings& e = d.export_settings;
        e.default_path = false, e.folder = L"D:\\Out", e.subfolder_on = true, e.subfolder = L"일본", e.collision = Collision::Overwrite;
        e.tmpl = L"Photo-{seq}", e.seq_start = 7, e.seq_digits = 3, e.ext_upper = true, e.format = otaru::ImageFormat::Png, e.bits = 16;
        e.quality = 85, e.space = otaru::ExportSpace::DisplayP3, e.resize.mode = ResizeMode::Megapixels, e.resize.megapixels = 24;
        e.keep_grain = false, e.include = MetaInclude::None, e.leave_gps = false, e.leave_serials = false, e.open_after = true;
        d.export_watermark.image = L"D:\\wm.png";
        d.export_watermark.opacity = 40;
        save_app_config(g, d);
        CHECK(load_app_config(g) == d);
        const std::string text = text_of(g);
        for (const char* gone : {"\"export_template\"", "\"export_color_space\"", "\"export_resize\"", "\"export_keep_grain_size\"", "\"export_default_path\"",
                                 "\"export_open_folder\""})
            CHECK(text.find(gone) == std::string::npos);
        CHECK(text.find("\"export_watermark\"") != std::string::npos && text.find("\"export\":{") != std::string::npos);
        // export_migrates_old_keys: no "export", the six old keys
        write(f, "{\"export_template\":\"\xEC\x97\xAC\xED\x96\x89_{name}_{film}\",\"export_color_space\":\"Adobe RGB (1998)\","
                 "\"export_resize\":{\"mode\":\"short_edge\",\"unit\":\"mm\",\"edge\":50,\"ppi\":150},\"export_keep_grain_size\":false,"
                 "\"export_default_path\":false,\"export_open_folder\":true,\"export_watermark\":{\"pos\":\"tl\",\"opacity\":40}}");
        const AppConfig m = load_app_config(f);
        CHECK(m.export_settings.tmpl == L"여행_{name}_{film}" && m.export_settings.space == otaru::ExportSpace::AdobeRGB &&
              m.export_settings.resize.mode == ResizeMode::ShortEdge && m.export_settings.resize.unit == otaru::app::SizeUnit::Mm &&
              m.export_settings.resize.edge == 50 && m.export_settings.resize.ppi == 150 && !m.export_settings.keep_grain &&
              !m.export_settings.default_path && m.export_settings.open_after);
        CHECK(m.export_settings.format == otaru::ImageFormat::Jpeg && m.export_settings.collision == Collision::NewName);   // the new fields start as they do
        CHECK(m.export_watermark.pos == WmPos::TopLeft && m.export_watermark.opacity == 40);   // fix round 1 (minor 7): the migration leaves the watermark alone
        save_app_config(g, m);   // written back as "export" alone
        CHECK(load_app_config(g) == m && text_of(g).find("\"export_template\"") == std::string::npos);
        // export_object_wins: both
        write(f, R"({"export_template":"old","export_default_path":false,"export":{"template":"new","quality":80}})");
        const AppConfig w = load_app_config(f);
        CHECK(w.export_settings.tmpl == L"new" && w.export_settings.quality == 80 && w.export_settings.default_path);   // the old keys are not looked at
        // a bad "export" value is no object: the old keys are read; keys of the object on their own
        write(f, R"({"export_template":"old","export":5})");
        CHECK(load_app_config(f).export_settings.tmpl == L"old");
        write(f, R"({"export":{"format":"heic","template":"t","bits":12,"collision":"overwrite"}})");
        const AppConfig b = load_app_config(f);
        CHECK(b.export_settings.format == otaru::ImageFormat::Jpeg && b.export_settings.tmpl == L"t" && b.export_settings.bits == 8 &&
              b.export_settings.collision == Collision::Overwrite);
    }

#ifdef _WIN32
    const wchar_t* local = _wgetenv(L"LOCALAPPDATA");   // only looked at, never touched
    CHECK(local != nullptr);
#else
    const std::wstring local = QDir::homePath().toStdWString() + L"/Library/Application Support";
#endif
    auto lower = [](std::wstring s) {
        for (wchar_t& c : s) c = wchar_t(towlower(c));
        return s;
    };
    CHECK(lower(app_config_path().lexically_normal().generic_wstring()) ==
          lower((fs::path(local) / L"OTARU" / L"app.json").lexically_normal().generic_wstring()));
}

void test_widen_narrow() {
    CHECK(widen("\xED\x95\x9C") == std::wstring(1, wchar_t(0xD55C)));
    CHECK(widen("\xFF") == std::wstring(1, wchar_t(0xFFFD)));
    const std::string path = "C:/\xEC\x82\xAC\xEC\xA7\x84/_DSC0001.ARW";
    CHECK(narrow(widen(path)) == path);
}

}  // namespace

int main(int argc, char** argv) {
    const std::string mode = argc > 1 ? argv[1] : "all";
    if (mode == "strings" || mode == "all") {
        test_strings();
        test_widen_narrow();
    }
    if (mode == "config" || mode == "all") test_config();
    return check_result();
}
