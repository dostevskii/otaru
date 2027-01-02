#pragma once
#include <QColor>
#include <QElapsedTimer>
#include <QMainWindow>
#include <QMetaObject>
#include <QTimer>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <tuple>
#include <map>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "app/batch_run.hpp"
#include "app/catalog.hpp"
#include "app/compare_pair.hpp"
#include "app/edits.hpp"
#include "app/export_dialog.hpp"
#include "app/export_presets.hpp"
#include "app/export_ui.hpp"
#include "app/film_store.hpp"
#include "app/film_thumbs.hpp"
#include "app/history.hpp"
#include "app/import_copy.hpp"
#include "app/library.hpp"
#include "app/loader.hpp"
#include "app/panel.hpp"
#include "app/render_thread.hpp"
// plan 14: after render_thread.hpp (windows.h): strings.hpp (copy_settings.hpp) must not come before it, the ReplaceText macro
#include "app/copy_settings.hpp"
#include "app/crop_tool.hpp"
#include "app/guide_tool.hpp"
#include "app/mask_panel.hpp"
#include "app/mask_tool.hpp"
#include "app/edited_marks.hpp"
#include "app/library_steps.hpp"
#include "app/library_worker.hpp"
#include "app/folder_index.hpp"
#include "app/info_panel.hpp"
#include "app/metadata_store.hpp"
#include "app/photo_filter.hpp"
#include "app/photo_sort.hpp"
#include "app/collections.hpp"
#include "app/presets.hpp"
#include "app/relink.hpp"
#include "app/selection.hpp"
#include "app/smart_dialog.hpp"
#include "app/strings.hpp"
#include "app/theme.hpp"
#include "app/thumbs.hpp"

class QAction;
class QHBoxLayout;
class QVBoxLayout;
class QLabel;
class QSlider;
class QMenu;
class QMimeData;
class QMessageBox;
class QScreen;
class QScrollArea;
class QThread;
class QToolButton;

namespace otaru::app {

// plan 15b task 4 (P15b-R3): the grid's drag of photos carries only this type (UTF-8 paths, one per line), no file URL, so no outside program takes it
inline constexpr char kPhotosMime[] = "application/x-otaru-photos";
// The photos a drag from cell `pressed` carries: all the picked ones when that cell is among them, else that cell alone (Lightroom); none for a cell outside `source`
std::vector<std::filesystem::path> drag_paths(size_t pressed, const Selection& picked, const std::vector<PhotoRef>& source);

class Backdrop;
class CardCache;
class MetadataPanel;
class Card;
class CopyDialog;
class ImportDialog;
class ExportDialog;
class ExportProgress;
class RelinkDialog;
class CanvasWidget;
class CompareView;
class EdgeGrip;
class GridHeader;
class ViewIcons;
class WipeIcons;
class HistoryList;
class PresetList;
class PresetScroll;
class SplitGrip;
using CollectionList = PresetList;   // plan 14c task 3: the Collections rows are the Presets rows' widget (widgets.hpp)
class AddButton;
class InfoLine;
class ModeSwitch;
class Navigator;
class ScopeCard;
class SectionHeader;
struct AiAnswer;        // ai_channel.hpp
struct SettingChange;   // setting_changes.hpp
class BusyLine;
class StripCard;
class ThumbStrip;
class TopBar;

// The menu commands (P7-R9), each one QAction holding its keys (P7-R4). Undo and Redo are on while a photo is open and
// there is a step to undo / redo; the others are always on. Settings › Theme's two (P8-R17) before About, the last;
// a new one goes after ThemeLightGray, before About (View › 300%, P8-R28; View › Info Overlay, key I, P8-R29: a
// letter key, so it rests while a value box is typed in, 12.4; Settings › Carry Settings to Next Photo, P8-R35:
// checkable, under Theme, no key). Plan 9 (P9-R22, F7) in its tasks' order after CarrySettings: File › Open Folder…
// (Ctrl+O); Previous / Next Photo (Left / Right, auto-repeating), the window's own actions (no menu; while a value box
// is typed in they are its caret keys, 12.4); View › Filmstrip (F6, checkable) and All Panels (Shift+Tab; P9-R14);
// File › New Catalog… and Open Catalog… (no key; P9-R26); P9-R15: View › Grid (G, checkable, one group with Loupe and
// Develop); Library, the top bar's Library half (no menu, no key; checked in Grid and Loupe); Row Up / Row Down (Up /
// Down, the window's own actions, on only in Grid). Plan 10 (P10-R2): Settings › Output gamut › OKLCh and CAM16
// (classic), checkable, one exclusive group, no key. Plan 11 (P11-R18): Settings › Auto Exposure
// (checkable, under Carry Settings, no key). Task 10 (P11-R18): View › Next Overlay (O), Rotate Overlay (Shift+O), Clipping
// (J, checkable), Before/After Split (Y, checkable), after AutoExposure; plan 14 (P14-R10): Edit › Copy Settings… (Ctrl+C),
// Copy Settings (Ctrl+Shift+C), Paste Settings (Ctrl+V), Paste to Selected (Ctrl+Shift+V; the same as Ctrl+V), Select All
// (Ctrl+A), Select None (Ctrl+D) after BeforeAfter (no auto-repeat; while a text box has the focus, Ctrl+C, V and A are its
// own); plan 14 task 6 (P14-R6, R10): File › Save Catalog (Ctrl+S), Save Catalog As…, Import… (Ctrl+Shift+I), Show Catalog
// Photos after SelectNone (on only with a catalog); the viewer overlays' submenus' entries are not
// here (made from tables, like the recent folders'); plan 14b task 6 (P14b-R10): Photo › Set Rating (0 - 5), Set Flag (P, X, U),
// Set Color Label (6 - 9, Purple and None by menu only) after ShowCatalogPhotos, bare keys, no auto-repeat.
// Letter keys: they rest while a value box is typed in (12.4).
enum class Act { OpenPhoto, Export, Exit, Undo, Redo, Loupe, Develop, Fit, ActualSize, WithoutFilm, LeftPanel,
                 RightPanel, SidePanels, LangEn, LangKo, ThemeDarkGray, ThemeLightGray, Zoom300, InfoOverlay,
                 CarrySettings, OpenFolder, PrevPhoto, NextPhoto, Filmstrip, AllPanels, NewCatalog, OpenCatalog, Grid,
                 Library, RowUp, RowDown, GamutOklch, GamutCam16, AutoExposure, OverlayNext, OverlayTurn, Clipping,
                 BeforeAfter, CopySettingsDialog, CopySettings, PasteSettings, PasteToSelected, SelectAll, SelectNone,
                 SaveCatalog, SaveCatalogAs, Import, ShowCatalogPhotos,
                 Rating0, Rating1, Rating2, Rating3, Rating4, Rating5, FlagPick, FlagReject, FlagNone,
                 LabelRed, LabelYellow, LabelGreen, LabelBlue, LabelPurple, LabelNone, About, ShowInExplorer,
                 ResetSettings,     // plan 14c task 4 (P14c-R8): Photo › Reset Settings after Save as Preset…, also in the top bar's ⋯ menu; no key
                 ExportLut,         // plan 15 task 3: File › Export LUT… under Export…; no key
                 Compare,           // plan 15b task 3: View › Compare (C), one group with Grid, Loupe and Develop
                 // plan 15c task 5 (P15c-R8, R9): Photo › Crop & Rotate (R, checkable: crop mode; also the top bar's Crop button and the section's tool
                 // button), Rotate Left (Ctrl+[), Rotate Right (Ctrl+]), Flip Horizontal, Flip Vertical (no key), Reset Crop (Ctrl+Alt+R)
                 CropTool, RotateLeft, RotateRight, FlipHorizontal, FlipVertical, ResetCrop,
                 // plan 16 task 3 (P16-R6, R7, R12): Photo > Create Virtual Copy (Ctrl+'), Remove Virtual Copy... (no key since 2026-12-14: Delete is Remove from Catalog; on in Library only, when a target is a copy)
                 CreateVirtualCopy, RemoveVirtualCopy,
                 // plan 16 task 6 (P16-R11, R12): Photo > White Balance Selector (W, checkable: the canvas's pick mode for the white balance; also the White
                 // Balance section's eyedropper button)
                 WbSelector,
                 Negative,          // plan 16b task 5 (P16b-R12): View > Show Negative (N, checkable; also the top bar's button): the screen shows the developed film
                 Masking,           // plan 24 task 8 (P24-R11): Photo > Masking (Shift+W, checkable; also the top bar's Masking button): Masking mode
                 RemoveFromCatalog, // owner 2026-12-14: Photo > Remove from Catalog... (Delete in the Library; in Develop the filmstrip's menu only), the cell menus
                 Keywords,          // plan 25 task 4 (P25-R9): Library > Keyword Tags (Ctrl+K): the right card opens and the Keyword Tags box gets the focus; off in Develop
                 Find,              // plan 26 task 4 (P26-R1): Library > Find… (Ctrl+F): Grid, the search box gets the focus
                 RemoveRejected,    // plan 26 task 4 (P26-R12): Library > Remove Rejected Photos from Catalog… (Ctrl+Backspace); off in Develop
                 FindMissing,       // plan 28 task 5 (R9): Library > Find Missing Photos… (no key); on while a catalog has a missing photo
                 AiControl,         // plan 33 task 4 (R14): Settings › Allow AI Control, checkable, off at first
                 AiCatalogs,        // owner 2027-01-01: Settings › Catalogs AI Can See…, its window
                 ImageWipe,         // owner 2027-01-01: View > Image Wipe (Ctrl+W, checkable), on while exactly two photos are selected
                 ConfirmRemove,     // Settings › Ask Before Removing from Catalog, checkable, on at first
                 Count };           // sentinel, always last: actions_ and retranslate's kText are sized by it (a new Act goes before it)
enum class PickFor { PointColor, WhiteBalance };   // plan 16 task 6: the canvas's one pick mode, for whom (the last one asked)
enum class Mode { Grid, Loupe, Develop, Compare };   // P9-R15: Library is Grid or Loupe; plan 15b task 3: or Compare (two photos side by side)

// The main window (P7-R1, P7-R2, P7-R3): menus; under them region cards on a backdrop (P8-R4): the top bar (P8-R5:
// F7, Library | Develop, Undo, Redo, Export, F8) over the left card's Navigator (P7-R14) and History (P8-R7), the
// middle card's canvas (or the grid, P9-R15) over the info line (P8-R8), and the right card's scopes card (P8-R15) over
// its adjustment panel;
// under them the film strip card across the window (P9-R14). The GPU, loader and thumbnail threads reach it only
// through queued calls. UI thread only.
class MainWindow : public QMainWindow {
public:
    // Every widget, not shown; canvas()->native() exists already; Develop, both panels shown. activate = false (the
    // self-tests, P7-R11): shown without activation. Qt reads WA_ShowWithoutActivating only when it creates the native
    // window, which happens here, so it cannot be set afterwards.
    explicit MainWindow(bool activate = true);
    ~MainWindow() override;   // stop_rendering() when it still runs
    // Starts the GPU thread and the loader thread. False, with the error on the info line, when the engine data cannot
    // be read. Closing the window stops both.
    bool start_rendering(bool validate);
    RenderThread* renderer() const { return render_.get(); }
    uint64_t generation() const { return generation_; }   // photos opened so far: the current photo's generation
    // Self-tests, called on the UI thread: every presented frame, a load error of the current photo, every finished
    // export, every NavImage of the current photo once the Navigator has it.
    std::function<void(const FrameTimes&)> on_frame;
    std::function<void(const std::wstring&)> on_load_error;
    std::function<void(const ExportDone&)> on_export;
    std::function<void(const LutDone&)> on_lut;   // every finished Lut job (plan 15 task 3)
    std::function<void(const NavImage&)> on_navigator;
    std::function<void(const ScopeData&)> on_scope;   // each ScopeData of this generation, once the card has it
    // P11-R11: each CardImage of this generation (an older photo's are dropped)
    std::function<void(const CardImage&)> on_card;
    // TEST-ONLY (plan 14b task 8, self-tests): each ThumbImage the GPU thread answers (any Thumb job, the window's own and a test's), on this thread,
    // before FilmThumbs sees it
    std::function<void(const ThumbImage&)> on_thumb;
    // P11-R12, self-tests: each card the window asks the GPU thread for (film or paper, its stock, its settings)
    std::function<void(bool film, const std::string& stock, const RenderSettings&)> on_card_request;
    // P11-R12: the film and paper cards of the panel (adjustments().film_cards() / paper_cards()). The window asks for
    // them one at a time (the next once the last one's picture came), the visible ones first, then the others nearest
    // first; never before this photo's Load frame, never while a slider, a curve or the canvas is held, nor within
    // kReleaseDelay of a settings post or a view post. Each is the photo's settings with that stock (film_card_settings
    // / paper_card_settings); with auto exposure on, a film's own metering (meter_ae on a worker thread, never the UI's).
    // Pictures go through the CardCache (256, by card_key of the photo's identity and the settings) and are dropped
    // when the output gamut, the monitor LUT or the card size changes (a picture in flight across it too); a failed card
    // shows a dim placeholder (never a status line) and is tried once more when everything else is done; a 0x0 reply
    // waits for the next Load frame. false: the window asks for none (the self-test's own Card jobs).
    void set_card_requests(bool on);
    bool cards_complete() const;   // every card has its picture for the photo's settings now (--wait-cards)
    // A card's settings (film or paper, its stock); none: not metered yet. Plan 25c (P25c-R11): a film card meters only while metering() (public for self-tests)
    std::optional<RenderSettings> card_settings(bool film, const std::string& stock) const;
    size_t cards_cached() const;
    // How an error box is shown (P9-R7: a load error of a one-photo source's photo, never while the window closes;
    // final review M3: the close's failed last save, once): exec() in a window made with activate; empty in a self-test
    // window (nothing shown) unless the test sets it.
    std::function<void(QMessageBox&)> show_box;
    CanvasWidget* canvas() const { return canvas_; }
    // P8-R15: the scopes card at the top of the right card. The GPU thread counts the scope it shows while the right
    // card shows and the card is open (send_scope); its counts of the current photo go to the card (older generations
    // are dropped). open_photo clears its counts and camera row, the photo's EXIF fills that row. Its scope, waveform
    // mode and waveform scale (P8-R23) go to app.json at once when chosen (Task 13 fix round 1, as a theme, language or
    // surround) and again at the close; its plot's height (P8-R30, dragged; no undo step) at the close.
    ScopeCard* scope_card() const { return scope_card_; }
    // main: app.json's; self-tests: --scope and --wave-scale; then send_scope()
    void set_scope(ScopeKind k, WaveMode m, WaveScale s = WaveScale::TenBit);
    // P7-R14: shows the current photo's NavImages (older generations are dropped) and the visible rectangle; a press or
    // drag on it is 100 % around that image point (centre_on). The GPU thread fits it into the Navigator's box (at most
    // 256 logical px each way) in device px, sent again on each resize or pixel-ratio change.
    Navigator* navigator() const { return navigator_; }

    // The info line (P8-R8): a message is shown instead of the sentence until the next message (P7-R15).
    // A fixed message by id: kept, so a language change can show it again in the new language (P6-R15).
    void set_status(Str id);
    // Text that embeds data (a path, a time, an error): shown as it is until the next message. set_status(L"") shows
    // the sentence again.
    void set_status(const std::wstring& text);
    const std::wstring& status() const { return status_; }   // the message; empty while the sentence shows
    bool status_is(Str id) const { return status_id_ == id; }   // the info line shows the fixed message `id`
    // Its sentence (P8-R8): open_photo clears the message, the exposure and the state (P8-R27: the sentence has no file
    // name; the title names the file); on_photo sets the exposure; the current photo's frames other than View set the
    // state (Preview and Drag: developing, busy; Load, Release and a shown Export: developed); open_photo and every
    // settings change set the film and paper (short_stock_name, else the profile name; InfoScanned for the paper when
    // scan_film). A language change says it again. Ready, the no-photo line, is drawn dim and centred. P8-R22: at a
    // Drag frame, the change being rendered (developing_) as its History step names it with the frame's settings (never
    // at the camera preview's frame); a language change says it again at the next frame. P8-R31: while a mist type is
    // being made ready (preparing()), every frame's sentence is busy, Developing, and its change InfoPreparingMist ·
    // the type's name.
    InfoLine* info_line() const { return info_; }
    // P8-R31 (owner feedback 13-3, 13-4): the mist type being made ready, empty for none. A settings change whose control
    // is mist_family, or mist_active turned on, with the mist on and a photo open sets it to the mist's type, and the
    // busy cursor (Qt::BusyCursor as the application's override cursor: the app stays usable) shows from then on, a
    // zoom click waiting behind that render included. It ends, the cursor restored, at a Load, Release or shown Export
    // frame of this photo rendered with that type (or such a job that presented nothing, catch_up_state: final fix 2,
    // M1), at any settings change (an undo too) whose mist is off or of
    // another type, at open_photo, at a failed load, at a GPU error on the info line (the render failed) and at the
    // close. Not set by Undo / Redo (pre-flight 3 F58 (ii)).
    const std::string& preparing() const { return preparing_; }

    // P9-R6: the photos being browsed, one folder or a set of files, named after the folder (the first photo's for
    // files); current() is the one open. A new source opens its first photo (show_index(0)); the mode stays.
    struct Source {
        std::wstring name;
        std::vector<PhotoRef> photos;
    };
    const Source& source() const { return source_; }
    const std::string& source_key() const { return filter_key_; }   // the shown source's key in filters_ (kCatalogSourceKey, kImportSourceKey, a folder's, "c:<id>")
    size_t current() const { return current_; }
    // Plan 14b task 7 (P14b-R11, R12): filtering. source() is what is shown: the filtered list (the whole source while no filter
    // is active); all_count() is the whole source's size. set_filter: the filter now, remembered for the source in the open
    // catalog at once (library\filters.json; memory only without one) and the list built again, the open photo kept; not an
    // undo step; allowed while the library worker runs (it works on its own list of photos). The index read in the
    // background (EditedMarks) builds it again at most 5 times a second while it comes in.
    const PhotoFilter& filter() const { return filter_; }
    const FilterResult& filter_result() const { return filter_result_; }
    size_t all_count() const { return all_photos_.size(); }
    bool filter_locked() const { return filters_.lock; }
    void set_filter(PhotoFilter f);
    void set_filter_lock(bool on);
    // The photos in normal_path(dir) (list_folder). None: StatusNoPhotos on the info line, the source and the title
    // kept; not listable (missing): ErrorFolder + the path, the same. Opened: the folder goes to the top of
    // recent_folders() (once, whatever its case; kRecentFolders kept), saved at once into the open catalog's
    // catalog.json (P9-R26; memory only without a catalog); a failure (ErrorCatalogSave + why) is told after the open, so
    // it stays on the info line.
    void open_folder(const std::filesystem::path& dir);
    // list_files(files): the existing photos among them; none: StatusNoPhotos, the source and the title kept.
    void open_files(const std::vector<std::filesystem::path>& files);
    // P14-R5: Open Folder, Open Photos and a drop also add their photos to the open catalog's list (add_photos; a
    // write failure: ErrorCatalogSave + why on the info line, after the open's own message). Since plan 27 (R1) File › Import… does
    // not reach these (it is import_dialog, which copies); they stay as a helper the selftests put photos in the catalog with: the
    // same list adding, then the source is the catalog's list (named after the catalog) with the first imported photo open, and
    // the info line says StatusImported (the new photos and the ones already there). No photos: StatusNoPhotos, nothing changes.
    // Without a catalog they are open_folder and open_files.
    void import_folder(const std::filesystem::path& dir);
    void import_files(const std::vector<std::filesystem::path>& files);
    // P14-R5: File › Show Catalog Photos: the catalog's list as the source, the open photo kept when it is in the list,
    // else the first; an empty list (or no catalog) StatusNoPhotos, nothing changes.
    void show_catalog_photos();
    // P14-R6: File › Save Catalog (Ctrl+S): an open value box and a held drag committed, the open photo's record saved
    // (save_record), every record written (EditStore::flush); then the info line says saved_text(now). A write that
    // failed: ErrorEditsSave + why instead. Nothing without a catalog.
    void save_catalog();
    // P14-R6: File › Save Catalog As…: the same save; a failed write shows ErrorEditsSave + why (info line and a box
    // with show_box) and stops, nothing copied. Then Catalog::save_as(catalog_path_from(target)); a refused or failed
    // copy shows ErrorCatalogSaveAs + why (info line and a box) and false, the open catalog, source and photo as they
    // were. Else open_catalog(the copy, false) (the open photo opens again from its records), then StatusSavedAs + the
    // new name; true. Without a catalog: false.
    bool save_catalog_as(const std::filesystem::path& target);
    // The one photo as a source of its own (photo_ref: any extension; the command line, the self-tests).
    void open_photo(const std::filesystem::path& path);
    // Opens the source's photo i (nothing past its end): an open value box and a held slider's drag end first, as the
    // old photo's steps, saved to its record (F3, P9-R23); records its path, sets the title to "OTARU — <file name>"
    // and the info line to its sentence; starts a new generation, and once rendering runs the loader reads the photo,
    // its neighbours i + dir and i - dir (in the source; dir: the last step's sign, +1 at first) read ahead (P9-R12).
    // Its history and settings (P9-R10, P9-R11): its record in the open catalog (EditStore::load: the queue, then the
    // file) restored as it was left; without one (or without a catalog) the history starts again from the settings,
    // which carry over (P7-R10) while carry_settings() (plan 25c P25c-R9: the photo before's History entry, its auto state and ae_ev too, owner 3a),
    // off (P8-R35) app_default_settings() made automatic (ae_ev 0), either with the photo's own grain_seed_of: automatic with no value yet and the
    // switch on, the loader meters the photo for that film before its Load (Loader::open's meter_ae). A record that cannot be read (RecordError, F9) is none, its file is never written this run
    // (F28) and the info line says ErrorEditsRead + why, after the open's own messages, at every open of it this run
    // (its file may read well later: still not written) and at every change not saved (review I1). Nothing is posted
    // for it: its Load carries the settings (F3).
    // When it cannot be loaded there is no photo again: title "OTARU", the canvas shows the background, settings
    // changes render nothing and are not recorded, export, 100 %, Undo and Redo do nothing; the info line says why,
    // and only for a one-photo source a box too (show_box, P9-R7).
    // `force`: also while a library op's done runs (the worker is busy until it returns): plan 16 copies_changed opens a photo from there.
    void show_index(size_t i, bool force = false);
    // P9-R7: show_index(current() + d) within the source; at its ends nothing (no wrap). Left / Right. A slider held
    // then ends as the photo before's step (plan 9 task 8; task 4 fix round 1's stop-gap is gone).
    void step(int d);
    Loader* loader() const { return loader_.get(); }   // self-tests (F16); null before start_rendering
    // P9-R15 (12.1): the grid in the middle card instead of the canvas (Mode::Grid): the strip's widget with the
    // source's cells in rows of kGridCell, kCardClear inside the card's sides and top; set_photos, set_current, its cache,
    // its LUT and its thumbnails as the strip's. A press on a cell is show_index (not for the current one), a double
    // click show_index then Loupe. Its wish goes to the cache before the strip's, while it shows.
    ThumbStrip* grid() const { return grid_; }
    // plan 14c task 6 (P14c-R13): the grid's header card above its cells (shown with the grid): the count and selection, the sort, the filter bar
    // (the same set_filter and set_filter_lock as the Library > Filter menu) and the cell size, theme::kGridCellMin .. kGridCellMax
    // (set_grid_cell: main, from app.json, saves nothing; the slider saves at its let-go, only when the size changed).
    GridHeader* grid_header() const { return grid_head_; }
    InfoPanel* info_panel() const { return info_panel_; }   // plan 14c task 9a (self-tests): Library's right card
    // plan 25 task 4 (P25-R5..R8): Keywords, Keyword List and Metadata under the Info section (self-tests)
    MetadataPanel* metadata_panel() const { return meta_panel_; }
    QWidget* metadata_card() const;
    const MetadataStore& metadata() const { return metadata_; }
    // TEST-ONLY (plan 14c task 9a): the folder index's header reader of the next catalog opened (empty: raw::read_header); a slow or counting one lets a
    // self-test see the busy bar and close the window during a read
    FolderIndex::Reader index_reader;
    int grid_cell() const { return grid_cell_; }
    void set_grid_cell(int px);
    void set_grid_masonry(bool on);   // owner 2026-12-29: the grid's layout; saves nothing (main, from app.json)
    // File › Recent Folders, newest first: the open catalog's (open_catalog; nothing saved), each path normal_path'd
    // with no '\' at the end, a folder once whatever its case, at most kRecentFolders. The menu is made again at every
    // change.
    void set_recent_folders(std::vector<std::filesystem::path> v);
    const std::vector<std::filesystem::path>& recent_folders() const { return recent_; }

    // P9-R26, the catalog. Nothing when the same folder (normal_path, any case) is open: true. Else in this order
    // (P10-R2: step 5 also takes its output gamut, set_gamut_option's over it, checked and to the GPU thread, so step 6
    // renders in it):
    //  1. Catalog::open(dir, create). A failure: catalog_problem() = the fault's text (CatalogMissing …) + the path,
    //     the info line that too, the catalog and the source as they were, false.
    //  2. The photo's change committed (an open value box, a held drag: Task 6b M1), saved to the old catalog; then a
    //     new EditStore in the new edits_dir() and a new thumbnail cache in its previews_dir() made (final review M2:
    //     a throw here goes to the caller with the old catalog, store and cache as they were, the new catalog let go).
    //     From here nothing throws: the new store in place, the old one flushed and ended after it (its write thread
    //     gone).
    //  3. The new cache for the strip, its wish asked of it again (a finished key is looked up in the window's cache of
    //     then, Task 3); the old cache ends here (its running thumbnails finish into the old catalog, still locked).
    //  4. The new catalog in place: the old one is let go here (its lock with it).
    //  5. Recent Folders = its recent_folders(), the menu again; it on top of the recent catalogs (once,
    //     kRecentCatalogs kept), the menu again.
    //  6. With photos in the source, show_index(current()): the source kept, its photo opened again from this catalog.
    //  7. The info line StatusCatalog + name(), then the photo's blocked reason when its record is not saved this run
    //     (review I1); then app.json at once when config_path is set (last_catalog, recent_catalogs; after the
    //     message, so a save error stays on the info line).
    bool open_catalog(const std::filesystem::path& dir, bool create);
    // An open value box committed and a held drag ended (F28 (c): saved), the records flushed and their store ended;
    // then a memory-only thumbnail cache for the strip; then the catalog let go (its lock with it). The end of
    // closeEvent (after app.json) calls it. Returns the last EditStore::on_error text reported from its start on
    // (empty: none), so a close whose flush failed is not silent (final review M3): closeEvent shows it in one
    // error_box (ErrorEditsSave + the text) with show_box, then the window closes.
    std::wstring close_catalog();
    // At the start (normal runs): open_catalog(first, create = first_start). Only the first start (app.json has no
    // last_catalog) makes a catalog by itself (fix round 1, spec 6.61): later, a missing catalog, the default too,
    // asks. When first is empty (no Documents folder: CatalogNoDocuments) or the open fails, a box (title OTARU, text
    // catalog_problem(); its parent the window once shown, else none, as the dialogs it opens) shown with show_box,
    // its clickedButton() read: CatalogUseDefault (only when fallback is set and is not first, or is first and
    // missing: open_catalog(fallback, true), the user's choice), ActNewCatalog (the new catalog dialog), ActOpenCatalog
    // (the open catalog dialog), CatalogQuit. Again until one opens (a dialog cancelled or a failed open: the box
    // again); false for Quit (or no button pressed).
    bool open_start_catalog(const std::filesystem::path& first, const std::filesystem::path& fallback,
                            bool first_start);
    const Catalog* catalog() const { return catalog_.get(); }   // nullptr: none (a self-test without --data-dir)
    EditStore* edits() const { return edits_.get(); }   // the open catalog's records (self-tests); nullptr without one
    // plan 22 (self-tests): the open catalog's saved Standard Previews (previews\standard); nullptr without a catalog
    StandardStore* standard_store() const { return standard_store_.get(); }
    // plan 22c task 2 (R3, R4): the saved previews' limit in GiB (1..20, app.json "standard_limit_gib"). set_standard_limit_gib: main's restore and the
    // slider's let-go: held to the range, given to the open catalog's store (a smaller limit makes it prune soon), the slider moved; saves nothing
    // (the slider's let-go saves, choose_standard_limit). The slider is Settings' last row (not an undo step).
    int standard_limit_gib() const { return standard_limit_gib_; }
    void set_standard_limit_gib(int gib);
    QSlider* standard_limit_slider() const { return standard_limit_slider_; }
    const std::wstring& catalog_problem() const { return catalog_problem_; }   // the last failed open_catalog's text
    // File › Open Recent Catalog, newest first, made one shape as set_recent_folders: main's restore (nothing saved).
    // The menu checks the open one; one chosen is open_catalog(it, false); a failure shows error_box(catalog_problem())
    // with show_box and keeps the list.
    void set_recent_catalogs(std::vector<std::filesystem::path> v);
    const std::vector<std::filesystem::path>& recent_catalogs() const { return recent_catalogs_; }
    // plan 16b task 4d (P16b-R24): each catalog's last viewed photo (app.json "last_photos"), main's restore (saves nothing). open_catalog opens that
    // catalog's list at its photo when it is still in the list; every shown photo of the catalog's list is noted and written 1 s after the last
    // change (a timer) and at the close. A start whose photo's file cannot be loaded tries the next photos in order (load_failed).
    void set_last_photos(std::map<std::string, LastPhoto> v) { last_photos_ = std::move(v); }
    const std::map<std::string, LastPhoto>& last_photos() const { return last_photos_; }
    // P9-R14: the film strip card under the cards, across the window (kStripHeight): its head line "<source> · <N>
    // photos · <file name> (<i>/<N>)" and filmstrip(), the source's cells (set_photos at a new source, set_current at
    // show_index); a cell pressed is show_index (not for the current one; a held slider ends there, as step). Its
    // thumbnails come from the window's ThumbCache: its wish (none while the card is hidden; after the grid's in Grid,
    // P9-R15) is the cache's want; a
    // finished key goes to the strip only while it is the current source's (F11), on the UI thread, where the strip
    // looks it up in the window's cache of then.
    ThumbStrip* filmstrip() const { return filmstrip_; }
    StripCard* strip_card() const { return strip_card_; }
    // F6 (View › Filmstrip): the card shown or hidden; app.json "filmstrip" at the close (save_config); no undo step
    void set_filmstrip(bool on);
    // Self-tests (F10): each thumbnail's start, on a worker thread; read when a cache is made (open_catalog,
    // close_catalog)
    std::function<void(const std::string&)> on_thumb_start;
    std::function<void(const std::string&)> on_thumb_ready;   // self-tests: a finished key handed to the strip (F11)
    // Self-tests (final review M2): called first whenever a thumbnail cache is made, with its folder; a throw is the
    // making's
    std::function<void(const std::filesystem::path&)> on_make_thumbs;
    // P8-R35 (owner feedback 13-1): Settings › Carry Settings to Next Photo, off at first (owner 2026-11-26, spec 6.70 3). Its check; app.json at once
    // when config_path is set (main restores it before setting config_path); no undo step.
    void set_carry_settings(bool on);
    bool carry_settings() const { return carry_settings_; }
    // Plan 33 task 4 (R14..R17): Settings › Allow AI Control, off at first; its check; app.json at once when config_path is set. While it is on,
    // otaru-mcp.exe may ask the two questions below over a pipe of this Windows user (ai_channel.hpp). `problem` (one English line, never a path) is why
    // nothing was done: the photo, its History and its record are then as they were.
    void set_ai_control(bool on);
    void set_network_places(std::vector<std::wstring> v) { network_places_ = std::move(v); }   // app.json's, before the start catalog (saves nothing)
    bool ai_control() const { return ai_control_; }
    void set_ai_catalogs(bool all, std::vector<std::filesystem::path> ticked);   // AppConfig's two; app.json at once when config_path is set
    void read_ai_catalogs();   // from app.json: before every other save, so that none brings back what a second OTARU window took away; the AI control too, which then goes off here
    bool ai_listening() const;
    AiAnswer ai_current();   // the open photo's id, file name and settings: its own, never a preset's under the mouse. The picture comes later (ai_request)
    // The changes, all or none, as ONE History step "ai_change" made by settings_changed; none when the photo has these values already ("changed": false)
    AiAnswer ai_change(const std::string& photo_id, const std::vector<SettingChange>& changes);
    // Plan 29 task 2 (owner 2026-12-21): a carry onto a photo with a record-less open is ONE History step "carry_settings" on the photo's defaults (an automatic
    // paste: undoable, saved, the edited mark at once). Selftests whose fixtures carry a film into every photo (start_on_film) switch it off: the carried
    // settings are then the history's start, as before. On at first.
    void set_carry_step(bool on) { carry_step_ = on; }
    // Spec 6 item 76 (owner 2026-11-28; P11-R7 before): Settings › Auto Exposure, off at first: ONE switch for every photo.
    // On: the gain is ae_ev + exposure_ev, off: exposure_ev alone, for every render, export, metering and card. Plan 25c (P25c-R2, R4..R8): a History
    // entry's auto_exposure is the photo's own state (automatic: metered, its exposure in ae_ev; set by hand: exposure_ev, ae_ev 0); a change of the
    // exposure slider sets it by hand, a reset makes it automatic, undo brings either back. The switch never rewrites an entry.
    // set_auto_exposure: the check, app.json at once when config_path is set (main restores it before setting
    // config_path), and the open photo follows at once (an automatic entry with no ae_ev yet metered); no undo step, no question.
    // The menu entry asks first (choose_auto_exposure): turning on when editing has started (any record in the catalog),
    // turning off when a step was made in it while on (Catalog::edited_with_ae); Cancel leaves the switch as it was.
    void set_auto_exposure(bool on);
    void choose_auto_exposure(bool on);
    bool auto_exposure() const { return auto_exposure_; }
    // P11-R8: the open photo's ae_preview, null until made (and without a photo). Made only when needed (the default,
    // auto exposure off, makes none): the loader's on_ae for a new photo it metered (loader_ev), else
    // ensure_ae_preview() from this generation's decode (PhotoInfo::photo; nothing before it): at a film change of an
    // auto-exposure photo (settings_changed) or for the pending steps. use_ae: History::amend gives the start (a new
    // photo) and the steps made before the photo's values were known (pending) the metering of each one's film, where
    // auto_exposure is on; the record saved again when that changed, and a Release when the screen's settings differ.
    const std::shared_ptr<const AePreview>& ae_preview() const { return ae_preview_; }
    // self-tests (final review I2): the lens key the film cards' metering was made at; none: not metered (or dropped for a lens change)
    const std::optional<LensCorrection>& ae_cards_lens() const { return ae_cards_lens_; }
    // The open photo's preview now: the loader's (waiting for its AE thread's job of this open, review M5), else made
    // from the decode here (~35 ms for 33 MP); nothing before the decode. The Scene Curve's histogram (Task 5) too.
    void ensure_ae_preview();
    // plan 20 task 4 review: ae_preview_ was made with other lens amounts than the settings now have: dropped (it is made again when asked for)
    void drop_stale_ae();
    // P11-R6: the Scene Curve plot's faint distribution (scene_distribution of the preview, the settings now). It costs
    // nothing until wanted: the section visible and the scene curve not the identity, or the owner has pressed in the
    // section (then every photo, once its decode is here). Cached by (curve, gain, preview).
    void update_scene_backdrop();
    const LoadedPhoto* decode() const { return decoded_.get(); }   // self-tests: this generation's decode, or null
    // P10-R2 (owner 2026-11-19), Settings › Output gamut: the gamut every render uses (the canvas, the Navigator, the
    // scopes, the clipping ends, the export): the open catalog's (Oklch without one) unless set_gamut_option set one.
    // open_catalog checks its entry and hands it to the GPU thread before the photo opens again; start_rendering hands
    // it over too.
    OutputGamut output_gamut() const { return gamut_; }
    // An entry chosen: nothing when it is the current gamut. Else catalog_->set_output_gamut(g) (a failure: the info
    // line ErrorCatalogSave + why, this run's gamut changed all the same; memory only without a catalog), then the GPU
    // thread's, then one Release of the open photo with its settings now: no History step, no record saved.
    void set_output_gamut(OutputGamut g);
    // Self-tests (--output-gamut, P10-R18): this run's gamut, over the catalog's (open_catalog keeps it), never saved
    void set_gamut_option(OutputGamut g);
    const std::filesystem::path& photo() const { return photo_; }
    // Posts an Export of the open photo rendered with s, the screen keeping its own. One at a time: while one is
    // queued or running the info line says so and nothing is posted. "exporting", then "saved: <path> (n ms)" or the
    // error, and on_export. Opening another photo while the export is still queued cancels it with a message; a
    // started one finishes and reports. An existing path is refused, unless replace (P8-R33: written over once the new
    // file is whole). space (P10-R23): the file's colour space, s rendered with its colour name as output_space. resize (plan 15b
    // task 2): Original writes the render as it is; else it is reduced to export_size and the ppi written as the DPI.
    // plan 16b task 3: wm (P16b-R14..R19) is the PNG laid over the finished picture at the
    // file's size (made here, once, from the PNG and the final size: a PNG that cannot be read starts no export and the info line says so).
    // plan 17 task 6 fix (T6-R1): an export target that is a photo the library knows (the catalog's, the source list's, the open one; case ignored) is refused
    // with ErrorExportIsPhoto: at the post only for Overwrite (Skip on an existing photo ends as ErrorExportExists after the render, New name goes to a name
    // that is free on the disk and in the library), and again on the writer thread right before the file is written and before the swap of an Overwrite.
    // Earlier exports stay replaceable.
    bool is_original(const std::filesystem::path& p);   // sync_originals, then the set's answer (the dialog's predicate)
    const std::shared_ptr<OriginalPaths>& originals() const { return originals_; }   // self-tests
    void export_to(const std::filesystem::path& path, bool tiff, int quality, const RenderSettings& s,
                   bool replace = false, ExportSpace space = ExportSpace::sRGB, const ExportResize& resize = {},
                   const ExportWatermark& wm = {});
    // Plan 30 task 3 (R1, R6, R9, R11): the open photo to `path` (export_path's, before the same-name rule) with es (format, bits, quality, file_space, resize,
    // keep_grain, the metadata options) and `decided` (the answer to a same name: NewName, Overwrite or Skip; Ask is read as Skip), the Metadata section's values
    // of the photo (metadata_.get(photo_); empty without a catalog) and wm as export_to's. export_to is this with es = export_settings_ given format Tiff / 16 or
    // Jpeg / 8, that quality, space and resize, and replace ? Overwrite : Skip. Refused on the info line, nothing posted, no folder made: busy, no photo, a path that
    // is not a full path, Overwrite of a photo of the library (the writer thread asks again on the final path), a size too large, an unreadable watermark PNG.
    // Only a job that is posted makes path's folder (create_directories).
    void export_file(const std::filesystem::path& path, const ExportSettings& es, Collision decided, const RenderSettings& s, const ExportWatermark& wm = {});
    // Ctrl+E (P7-R13, M6): an open value box commits first (P8-R6); busy or no photo is refused on the info line; else the export dialog (plan 30 task 4: ask_export
    // with the photo, name_tokens, export_settings_, export_watermark_, the render's size, the navigator's picture and export_presets_; a same name asks by
    // collision_box when the setting is Ask), then export_chosen.
    void choose_export();
    QImage export_picture() const;   // the export dialog's, of the open photo
    // The dialog's choice c: export_file(c.path, c.settings, c.decided, s, c.watermark), then export_settings_ = c.settings (default_path as
    // c.default_path_kept says), the watermark and open_after_export_, app.json at once when config_path is set. Self-tests call it.
    void export_chosen(const ExportChoice& c, const RenderSettings& s);
    void keep_export_choice(const ExportChoice& c);   // the rows and the watermark kept for the next export, app.json saved
    // Self-tests (plan 30 task 4): called on the export dialog instead of exec() (it ends it accepted or rejected); and the answer of the same-name box instead of
    // collision_box. Empty in the app.
    std::function<void(ExportDialog&)> drive_export_dialog;
    std::function<Collision(const std::filesystem::path&)> ask_collision;
    // Plan 31 task 4: Ctrl+E with more photos picked than the open one. photos in run order, c the dialog's choice. The settings (the open photo's as on
    // screen, the others' from their records), the output gamut and the auto exposure switch are those of this moment. A window shows the preparing,
    // then the same-name boxes (Ask), then the run and its summary; the person goes on editing. Refused on the info line: a run or an export goes.
    void export_photos(const std::vector<PhotoRef>& photos, const ExportChoice& c);
    bool exporting() const { return batch_ != nullptr; }     // from Export to the summary
    ExportProgress* export_window() const { return progress_.get(); }   // the last run's; null before one (self-tests)
    // Self-tests: the answer of a run's same-name box instead of collision_box; told each run's result
    std::function<CollisionAnswer(const std::filesystem::path&, size_t remaining)> ask_collision_all;
    std::function<void(const BatchResult&)> on_batch;
    // File > Export LUT... (plan 15 task 3, P15-R3): an open value box commits first; no render thread is refused on the info line;
    // else the LUT window (ask_lut: the open photo's settings, default_lut_path in Pictures\OTARU, the last choice; an existing
    // name asks Replace / Cancel; the open photo's own file and photo folders are refused), then lut_to. Works without a photo
    // (the settings then are the defaults). The chosen size and spaces become lut_last_, in app.json at once.
    void choose_lut();
    // Posts a Lut job: s the settings the bake starts from, c the choice; "Baking LUT..." on the info line, then
    // "Wrote <name>.cube" or the error (lut_done), and on_lut. Several queue (a Lut is never replaced).
    void lut_to(const LutChoice& c, const RenderSettings& s);
    void set_lut_last(int size, LutSpace input, LutSpace output) {   // main(): app.json's
        lut_last_.spec.size = size, lut_last_.spec.input_space = input, lut_last_.spec.output_space = output;
    }
    const LutChoice& lut_last() const { return lut_last_; }
    // plan 30 task 1 (R2): the export dialog's settings as the last export left them (app.json "export"; before: six members). main() sets them; the colour space
    // is the requested one, the dialog's start; keep_grain goes in Job::keep_grain (plan 16b task 3b).
    void set_export_settings(const ExportSettings& s) { export_settings_ = s; }
    const ExportSettings& export_settings() const { return export_settings_; }
    void set_export_watermark(const ExportWatermark& w) { export_watermark_ = w; }
    const ExportWatermark& export_watermark() const { return export_watermark_; }
    // plan 30 task 1 (R3): the person's export presets, export-presets.json beside app.json (main sets export_presets_path, then reload_export_presets(); a
    // self-test sets a path under its build folder; empty: in memory only). Never read at construction.
    std::filesystem::path export_presets_path;
    void reload_export_presets() { export_presets_ = ExportPresetStore(export_presets_path); }
    const ExportPresetStore& export_presets() const { return export_presets_; }
    // Plan 29 task 3: what an export with "open the folder" does when it has been written: the default selects the file in Explorer
    // (explorer.exe /select,); self-tests put their own here, so that no test opens a window.
    std::function<void(const std::filesystem::path&)> reveal_in_explorer;
    void set_confirm_remove(bool on);   // main(): app.json's; Act::ConfirmRemove's check follows
    // owner 2026-12-14: the Presets rows' height (logical px) set by dragging the line under them, app.json "presets_height"; 0: automatic (the rows, five
    // at most). main(): app.json's (set_presets_height shows the rows again at once); presets_grip() is the line's grab zone.
    void set_presets_height(int px);
    int presets_height() const { return presets_height_; }
    SplitGrip* presets_grip() const { return presets_grip_; }
    bool confirm_remove() const { return confirm_remove_; }
    // P6-R12, P-N5: on, the canvas shows the photo without film (a View; post false: none, the caller posts it after its
    // jobs) and the info line keeps its sentence with "No Film" as its film; off, the photo and its film's name again.
    // Nothing to compare without a photo or with film None (stays off). Act::WithoutFilm's check follows. `\` or ₩ held in
    // the main window (the app's key filter), the action, and the app or this window losing activation (off; a modal
    // dialog over it takes the let-go, M5) call it.
    void before_film(bool on, bool post = true);
    // P16b-R12: the negative view (like `\`: a view state, no History step, not saved). A photo must be open; it stays on across photos.
    void set_negative(bool on, bool post = true);
    // P8-R9 (Lightroom): the canvas's magnifier over the fitted image; a click there is 100 % with the pressed image
    // point under the mouse (anchor_on, P8-R20), once the photo's size is known (on_size) and its first picture is on
    // screen (its preview or film render; before that the arrow, and a click does nothing). At 100 % an open hand: a
    // click is fit, a drag past Windows' drag threshold pans (closed hand). A drag on the fitted view does nothing;
    // none of it is an undo step. The Navigator header's Fit / 100% / 300% show which one is current. P8-R28 (owner
    // feedback 13-9): a click on the fitted photo, and a press on the Navigator while fitted, go to click_zoom();
    // zoomed, the Navigator keeps the zoom.
    void fit();
    void actual_size();   // zoom_to(1): Ctrl+1, View › 100%, the Navigator header's 100%
    // Spec item 154: the picture covers the canvas (nothing without the photo's size); the zoom follows the canvas's size. A click there is click_zoom()
    // and a click at that zoom comes back here.
    void fill();
    // One of kZoomLevels: that zoom around the current centre (fitted: the image's centre), clamped; click_zoom() = zoom, app.json
    // at once when config_path is set and the click zoom changed (final fix 2, M2); no undo step. Nothing without the
    // photo's size (on_size).
    void zoom_to(double zoom);
    double click_zoom() const { return click_zoom_; }   // the zoom a click on the fitted photo goes to: the last chosen
    void set_click_zoom(double zoom);   // main's restore from app.json (nothing saved)
    const std::array<QAction*, 14>& zoom_actions() const { return zoom_actions_; }   // Fit, Fill, then kZoomLevels
    const ViewState& view() const { return view_; }
    QSize photo_size() const { return {img_w_, img_h_}; }   // on_size's; 0x0 before it and without a photo (the RAW's oriented size)
    // plan 15c task 5 (P15c-R5, R7, R9, R10): crop mode, one History step per geometry change. The size of the picture the canvas shows: the turned frame in
    // crop mode, else geometry_size of the photo's size with the settings' geometry; 0x0 as photo_size(). Zoom, the Navigator, the cursor and the
    // I overlay use it.
    QSize shown_size() const;
    bool crop_mode() const { return crop_on_; }
    // on: Develop first (Library goes there), the view fitted, the canvas draws the box; off: a held drag ends as its let-go (one step). Needs a photo.
    void set_crop_mode(bool on);
    void cancel_crop();   // Esc (P15c-R7): the geometry back to the mode's start as one step ("crop_cancel"), none when nothing changed; then off
    // Develop: the open photo's geometry turned by op (RotateLeft ... FlipVertical), one step; Library: info_targets() (the open photo alone: one
    // step), else one "orient" library step (a catalog is needed)
    void orient(Act op);
    void geometry_op(const Orient& op, const char* control);   // orient's and Reset Crop's one shape (final review F1); plan 21: the geometry and the transform together (P21-R6)
    // plan 21 (P21-R8): Alt held while Upright is chosen keeps the crop and the sliders; self-tests set it (nullopt: the keyboard's)
    void set_alt_for_test(std::optional<bool> alt) { alt_for_test_ = alt; }
    // plan 24 task 13 (P24-R11): Shift of a mask gesture (the 15 degree axis, the circle) and, plan 34, of a crop drag (the photo's
    // ratio); self-tests set it (nullopt: the keyboard's)
    void set_shift_for_test(std::optional<bool> shift) { shift_for_test_ = shift; }
    // plan 21b task 4 (P21b-R7): the solved values of a found Upright mode (Auto, Level, Vertical, Full) for this photo and geometry (its turn and mirror): the lines
    // of this decode are found once (upright_grey, find_lines) and kept, keyed by (generation, the lens amounts, turn, mirror); a mode pressed later is solved from them.
    // UI thread; nullopt: the photo is not decoded yet, or solve_upright found nothing. A chip press calls it; so may a self-test.
    std::optional<UprightFound> find_upright(Upright mode, const Geometry& g);
    // self-tests: find_lines calls on this window (a cached press adds none)
    int upright_line_runs() const { return upright_line_runs_; }
    struct UprightTimes {
        double grey_ms = 0, lines_ms = 0, solve_ms = 0, click_ms = 0;   // grey and lines 0 when the lines were cached
    };
    UprightTimes last_upright_times() const { return upright_times_; }   // of the last found-mode press (find_upright's own pieces, settings_changed's click)
    // the aspect box, the lock and the custom W : H (app.json "crop_aspect", "crop_lock", "crop_custom"): main's restore (nothing saved)
    void set_crop_view(AspectPreset a, bool lock, double custom_w, double custom_h);
    AspectPreset crop_aspect() const { return crop_aspect_; }
    bool crop_lock() const { return crop_lock_; }
    const CropState& crop_state() const { return crop_; }   // the box on screen (the live one while dragging)
    bool crop_dragging() const { return crop_drag_.has_value(); }
    bool crop_straightening() const { const auto m = crop_marks(); return m && m->straightening; }   // plan 25a: the straighten grid is drawn
    // The canvas's crop gestures at a device px position (CanvasWidget calls them; self-tests too): press on a handle or inside the box, moves, let-go
    void crop_press(QPointF device);
    void crop_move(QPointF device, std::optional<bool> shift_key = {});   // shift_key: Shift's own key event's (plan 34); else the keyboard's state
    void crop_release(QPointF device);
    void choose_aspect(int preset);   // the box's choice: the largest box of that ratio about the centre, one step "crop_aspect"
    void swap_aspect_orientation();   // X, the section's swap button: one step "crop_aspect"
    void set_crop_lock(bool on);      // A, the section's lock: a view setting, no step
    // plan 21 task 5 (P21-R8): the Guided Upright tool, crop mode's frame (the transformed picture, uncropped, fitted) with guide marks instead of the box. The modes are
    // never on together. on: Develop first, Upright made Guided in one step when it is not (P21-R8's reset), the screen's input turned to the frame; off: a held gesture
    // ends as its let-go (never a step of its own). Esc, Enter, the Guided chip pressed again and Shift+T end it; Delete removes the selected guide ("guide_remove").
    bool guide_mode() const { return guide_on_; }
    void set_guide_mode(bool on);
    bool guide_dragging() const { return guide_drag_.has_value(); }
    int guide_selected() const { return guide_sel_; }
    // the canvas's gestures at a device px position: a press on an end handle takes it ("guide_move", one step at the let-go), on a line selects it, elsewhere starts
    // a new guide ("guide_add", one step at the let-go; none under 2 % of the long side; a fifth is refused with the hint)
    void guide_press(QPointF device);
    void guide_move(QPointF device);
    void guide_release(QPointF device);
    void guide_delete();
    // plan 24 task 8 (P24-R11, R13): Masking mode. The modes (crop, Guided, both eyedroppers) are never on together; on: Develop first, the split off,
    // the global sections hidden and the masks panel shown, O is the overlay (the guide's O rests); off (Enter, Esc, Done, Shift+W, another photo, the
    // Library): the sections are back. K, M and Shift+M turn it on and prepare a new mask's tool (no step). Refused without a photo.
    bool mask_mode() const { return mask_on_; }
    void set_mask_mode(bool on);
    void prepare_mask_tool(MaskTool tool);   // K / M / Shift+M
    const MaskPrep& mask_prep() const { return panel_->masks()->prep(); }
    int mask_selected() const { return panel_->masks()->selected_mask(); }
    // The one rule of the red overlay (R13): on while the mode is on and a mask can be shown and (O / Show Overlay is on, or the mouse is over a mask's
    // row, or the 0.6 s after a drag are running) and no slider is held. Every change of it posts the View (the marks) and, when the mask whose m the
    // render keeps changed, a render job with Job::mask_view (-1 while it is hidden).
    bool mask_overlay_visible() const;
    void mask_overlay_hold();   // tasks 10 and 11 call it when a stroke or a handle drag is let go: the overlay shows for kMaskOverlayHold more
    bool mask_overlay_held() const;
    void set_mask_overlay_pref(bool on);   // O, Show Overlay: kept in app.json
    bool mask_overlay_pref() const { return mask_overlay_pref_; }
    void set_mask_overlay_pref_loaded(bool on) { mask_overlay_pref_ = on; }   // main: app.json's, saves nothing
    int mask_view_wanted() const;           // the id the next Load / Drag / Release carries (-1: none)
    int mask_view_posted() const { return mask_view_posted_; }   // TEST-ONLY: the Job::mask_view of the last Drag or Release this window posted
    int mask_view_jobs() const { return mask_view_jobs_; }       // TEST-ONLY: how many of those carried a mask (>= 0)
    const std::optional<MaskMarks>& mask_marks_posted() const { return mask_marks_posted_; }   // TEST-ONLY: the mask_marks of the last View this window posted
    // tasks 10 and 11: the handles and the cursor as segments in the picture's px; posted with the marks while the mode is on
    void set_mask_segments(std::vector<std::array<float, 4>> segments);
    static constexpr int kMaskOverlayHold = 600;   // ms
    // plan 24 task 11 (P24-R12): the brush's A, B and eraser sets (app.json "brush_sets"), the panel's
    const BrushSets& brush_sets() const;
    void set_brush_sets_loaded(const BrushSets& b);   // main: app.json's, saves nothing
    bool space_held() const { return space_held_; }   // TEST-ONLY
    // Self-tests (window pictures, P8-R11): RenderThread::capture_view, its NavImage queued to this thread to `done`,
    // then a View. Nothing while rendering does not run.
    void capture_canvas(std::function<void(const NavImage&)> done);
    // P8-R29 (owner feedback 13-7, Lightroom's I): the info overlay at the canvas's top-left, drawn at once
    // (send_overlay); app.json at once when config_path is set; no undo step. View › Info Overlay (I) sets
    // next(info_overlay()).
    void set_info_overlay(InfoOverlay o);
    InfoOverlay info_overlay() const { return info_overlay_; }
    // P11-R13..R16 (plan 11 task 9): what is drawn over the photo: composition guide, aspect frame, clipping cover, the
    // before / after split ("before" = the photo's first state, History::start()). Colours are as chosen (0xRRGGBB) and drawn
    // through the UI colour path (style::colour; again when the monitor changes). A view state: no undo step, no record, not
    // exported; the Navigator draws none. Posts a View and checks the View menu's entries (and the scope card's triangles) to
    // match; saves nothing (main's restore, the self-tests' options). Task 10: the View menu, O, Shift+O, J, Y and the scope
    // card's triangles choose through marks_changed.
    void set_view_marks(const ViewMarks& m);
    const ViewMarks& view_marks() const { return marks_; }
    // P11-R17: the zoom text over the canvas's middle for 1.0 s ("Fit 23%", "100%", "300%"), drawn by the GPU thread as
    // OverlaySlot::Zoom of the shown photo's generation; empty while none is shown. Shown at each fit() / zoom_to() and
    // whenever the view's zoom changes (a click, the Navigator).
    const std::wstring& zoom_text() const { return zoom_text_; }
    // The View menu's entries (self-tests): Off + 7 guides, Off + 11 ratios, 6 colours, 4 line and 4 mask opacities.
    QAction* guide_action(size_t i) const { return guide_actions_[i]; }
    QAction* aspect_action(size_t i) const { return aspect_actions_[i]; }
    QAction* colour_action(size_t i) const { return colour_actions_[i]; }
    QAction* guide_opacity_action(size_t i) const { return guide_opacity_actions_[i]; }
    QAction* mask_opacity_action(size_t i) const { return mask_opacity_actions_[i]; }
    const ExifSummary& exif() const { return exif_; }   // the current photo's (on_photo); empty before it and without
    const RenderSettings& settings() const { return settings_; }
    // A settings change (P6-R5), the M6 posting: a Drag when they differ, then (!c.dragging) a Release; with a photo
    // open, !c.dragging also records it in the history (P7-R10) and a recorded step is saved (save_record, P9-R11).
    // P11-R7, plan 25c (P25c-R4, R6, R7): first the photo's auto state after the change (photo_auto_after); an automatic step with a film meters
    // (switch on, ae_preview()) when the film or filter changed, it just became automatic or it has no value yet (the panel shows it), so the step
    // carries it; without the preview yet the step is pending until on_photo; the switch off or film None: ae_ev 0. Set by hand: ae_ev 0.
    void settings_changed(const RenderSettings& s, const Change& c);
    // P7-R10: an open value box commits first (P8-R6: its value is the newest step); then the settings before (after)
    // the current step: the panel shows them at once, a Drag + Release renders them, nothing is recorded (the record
    // saved with the new position, P9-R11). Nothing without a photo, while a slider is held, or with nothing to undo
    // (redo). A slider held while the left button is up (its let-go was lost) first ends as that let-go would (M4).
    //
    // P14-R4 (library steps, plan 14 task 5): an undone (redone) step with `lib` != 0 whose group the journal still holds and
    // whose photos include the open one is taken back (brought back) on the group's other photos too (undo_group / redo_group:
    // a photo changed since is skipped), the journal's position moving only when that group is its newest applied (next
    // undone) one; else it is an ordinary single-photo undo. In Grid, Ctrl+Z and Ctrl+Y act on the journal's newest group
    // (the open photo through access_for_open_photo), nothing when there is none: a photo's own steps are not undone there.
    // The info line says "Undone for N photos · M skipped".
    void undo();
    void redo();
    // P14-R3 (plan 14 task 5): Ctrl+C. The open photo's current settings (a value box open or a held drag committed first)
    // and the groups to copy, kept (copied()); dialog: the window first (copy_dialog_ hook; its choice saved in app.json
    // "copy_sections"), else the last choice. Nothing without a photo.
    void copy_settings(bool dialog);
    struct Copied {
        PhotoRef photo;            // the photo the settings are from (skipped when pasting)
        RenderSettings settings;
        CopyMask mask = 0;
    };
    const std::optional<Copied>& copied() const { return copied_; }
    CopyMask copy_mask() const { return copy_mask_; }
    void set_copy_mask(CopyMask m) { copy_mask_ = m; }   // main: app.json's, saves nothing
    // The dialog Ctrl+C opens is shown by this hook (returns whether Copy was pressed): the window sets exec() on
    // activation, a self-test sets its own, none: no dialog (nothing copied).
    std::function<bool(CopyDialog&)> show_copy_dialog;
    // plan 27 task 4 (R1, R3, R9..R12, A1): File > Import… (Ctrl+Shift+I, only with a catalog). The small Import window opens (parent: this) and at once asks Windows'
    // own photo picker (a 0 ms timer: choose_photos); when it ends with a result (the copy ran, cancelled or stopped too) finish_import puts it in the catalog.
    // Import is NOT an undo step: nothing is written to the journal (steps.json), so Grid's Ctrl+Z walks the steps from before it. Cancel on the confirm page
    // changes nothing, app.json too.
    void import_dialog();
    // R9: `r.ready` into the catalog's list (those already there are skipped), library\last_import.json = r.ready, the Previous Import source shown (its filter
    // emptied unless Lock Filter is on), the info line, and one notice box when something failed, stopped, was renamed or left a temp file. `opts` is app.json's
    // "import" from now on (saved here: R12).
    void finish_import(const ImportResult& r, const ImportOptions& opts);
    // R11: the Collections section's "Previous Import · N" row: the photos of library\last_import.json that are in the catalog's list now, in its order, as the
    // source with key kImportSourceKey (the filter is remembered per source as any).
    void show_previous_import();
    // Selftests: show_import runs instead of exec() (it must end the window accepted or rejected); list_drives gives the cards (the app: removable_drives);
    // import_pickers is called with the window before it opens, to set its ask_photos / ask_folder / ask_dest fakes (the app leaves the real ones).
    std::function<void(ImportDialog&)> show_import;
    std::function<std::vector<Drive>()> list_drives = removable_drives;
    std::function<void(ImportDialog&)> import_pickers;
    void set_import_options(const ImportOptions& o) { import_ = o; }   // main(): app.json's
    const ImportOptions& import_options() const { return import_; }
    // plan 28 task 3 (R14): the one way a relink runs: the open photo saved and flushed, finish_relink then check_relink, the engine on the worker past
    // LibraryWorker::kInlineMax pairs, then the list, the strips, the caches (R13), the missing set (R2), the rows, the open photo again; done gets the
    // photos moved (masters) and the ones skipped (the status line says both). Nothing is a journal step (R12). Never touches a photo file.
    void run_relink(std::vector<RelinkPair> pairs, std::function<void(size_t moved, const std::vector<RelinkSkip>&)> done = {});
    // R13: the cache files of a pair, old -> new names (cache_moves with this catalog's record, switch, gamut and engine stamp). Empty when the pair's
    // size or mtime differ (N6); the film thumbnail and the saved Standard Preview only when the photo has a record (N4).
    std::vector<std::pair<std::filesystem::path, std::filesystem::path>> relink_cache_moves(const RelinkPair&);
    HeaderReader relink_reader() const;   // R5: index_reader when set, else raw::read_header
    // R19: one check of the conditions (input idle 5 s, no sort index, no library worker / import / relink / heavy drag); starts a batch of up to 200
    // catalog photos without an index entry when they all hold. The 1 s timer calls it.
    void index_ahead_tick();
    bool index_ahead_running() const { return index_ahead_; }   // a batch of ours is being read
    std::function<void(int stage)> relink_crash;   // selftests: RelinkHooks::after_stage of the next run_relink
    std::function<int64_t()> idle_clock;           // selftests: the "ms since the last input" the tick sees (the app: the real one)
    void set_import_running(bool on);              // the import's copy runs (import_dialog sets it around the window; selftests too)
    int64_t relink_refresh_ms = 0;                 // TEST-ONLY: the UI thread's time of the last relink's refresh
    bool drag_for_test = false;                  // TEST-ONLY: counts as a heavy drag for the index-ahead batch
    FolderIndex& folder_index() const { return *index_; }   // TEST-ONLY
    int film_decode_count() const { return film_decodes_.load(); }   // TEST-ONLY: the full decodes the film thumbnails made since this window began
    // R2 (C3): the master paths (normal_path(...).native()) of the catalog's photos whose file is not there; read on a thread of its own when a catalog
    // opens and, for the touched paths, after a relink. missing_checking(): a check is running (its answer is not in missing() yet).
    const std::unordered_set<std::wstring>& missing() const { return missing_; }
    bool missing_checking() const { return missing_running_ > 0; }
    // plan 28 task 5 (R3, R8, R9, R20). The Collections row "Missing Photos · N" (the catalog's photos, copies too, whose master is in missing()): the source
    // with key kMissingSourceKey (the filter is remembered per source as any).
    void show_missing_photos();
    // R9: Library > Find Missing Photos…: the missing set is read again, then the window (the picked missing photos, else all of them) asks for a folder;
    // Relink runs one run_relink (with each photo's copies) and the end box tells what was not linked. NOT a journal step.
    void find_missing_photos();
    // R8, R20: the cell menu's Locate… on the missing photo at source_.photos[i]: the file window, the checks and boxes (not a photo file; already in the
    // catalog with edits; the file differs), the folder pairing offer for the photo's old folder, then one run_relink.
    void locate_photo(size_t source_index);
    // R7: each file marked in_catalog / untouched (untouched: no record, no keywords or Metadata, no collection, no copy; an unreadable record counts as touched)
    std::vector<RelinkCandidate> relink_candidates(const std::vector<PhotoRef>& files);
    // R5: the master with its folder-index entry (the old PhotoRef's values)
    MissingPhoto missing_photo(const PhotoRef& master) const;
    // Selftests (the app leaves the real windows): ask_locate_file gives the file the file window would ("" = cancelled); relink_pickers is called with the
    // Find Missing Photos window before it opens, to set its ask_folder; show_relink runs instead of exec() (it must end the window accepted or rejected).
    std::function<std::filesystem::path(const std::filesystem::path& start, const std::wstring& title)> ask_locate_file;
    std::function<void(RelinkDialog&)> relink_pickers;
    std::function<void(RelinkDialog&)> show_relink;
    void relink_end_box(const RelinkPlan& plan, const std::wstring& title);   // R9: the notice of the groups that were not linked (nothing when there are none); public for the design pictures
    // The photos Ctrl+V pastes to: the strip's selection (source order), else the open photo; the source photo itself is
    // taken out by paste_settings.
    std::vector<PhotoRef> paste_targets() const;
    // P14b-R10: the photos a rating, flag or color label goes to: the picked cells, else the open photo (the same rule as paste)
    std::vector<PhotoRef> info_targets() const;
    // `change` on info_targets() as ONE library step (apply_meta; also for one photo), through run_library_op: up to 64 photos at
    // once, more on the worker with the bar "Rating N%". Refused while the worker runs. The info line says what was done.
    void set_meta(const MetaChange& change);
    // plan 16 task 3 (P16-R6): Photo > Create Virtual Copy (Ctrl+'). Library: info_targets(); Develop: the open photo. Each gets a new copy of its file (free_copy_number),
    // its record made by apply_virtual_copy, all as ONE library step (kind "virtual_copy", x {"op":"create"}); the catalog's list takes them (+ the shown
    // collection), the source too (copies_changed). Develop, Loupe, Compare: the first copy opens; Grid: the new copies are picked and the first is current.
    void create_virtual_copies();
    // P16-R7: Delete / Photo > Remove Virtual Copy... Grid and Compare only (T3-R2: where Ctrl+Z walks the library journal; not Loupe, not Develop). Every target must be a copy (else the info line says so and nothing changes); a box asks first
    // (show_box); the copies leave the catalog's list as ONE library step (x {"op":"remove"}); their records and memberships stay.
    void remove_virtual_copies();
    // The catalog's list changed by copies: source_base_ takes `added` (after their file's other entries; a shown collection is read again) and loses `removed`;
    // apply_sort(); the open photo kept, or, when it was removed, its master (in the source) or the photo now at its old place; `open` (when given) opened.
    void copies_changed(const std::vector<PhotoRef>& added, const std::vector<PhotoRef>& removed, std::optional<PhotoRef> open = std::nullopt);
    void show_copy_actions();   // Create / Remove's enabling from the mode, the catalog and the targets; also Remove from Catalog's (enabling and Delete)
    // Owner 2026-12-14: Photo > Remove from Catalog... (Delete in the Library, the cell menus). The picked photos (a master's copies with it) leave the catalog's list as
    // ONE library step (the "remove" group of the virtual copies); a box asks (show_box) unless "Don't show again" was ticked with OK. Files, records and memberships stay.
    void remove_from_catalog();
    // plan 26 task 4 (P26-R12): the same removal for `targets` (the checks, the box, the one step). Not the picked photos: remove_rejected's.
    void remove_from_catalog(std::vector<PhotoRef> targets);
    // Ctrl+Backspace: every photo of the shown source (smart rules aside, not the user's filter) that is rejected, through remove_from_catalog(targets). Refused with the
    // info line while the index is partial (Reading n / N) and when there is none. Library modes only.
    void remove_rejected();
    // Ctrl+F (P26-R1): Grid, and the header's search box gets the focus with its text selected
    void find();
    // The Keyword List's arrow (P26-R5): ctrl false: All Photos with this keyword as the whole filter; ctrl true: the keyword in or out of the filter on now, same source
    void filter_keyword(const std::wstring& kw, bool ctrl);
    // What the filter is asked about a photo: its marks' state, its search facts when the filter holds a text or keywords, its folder-index entry when with_index
    PhotoState photo_state(const PhotoRef& p, bool with_index);
    void drop_listed(const std::vector<PhotoRef>& v, const std::function<QString(size_t)>& text);   // both removals' end: one "remove" group, the source, the line
    // walk_group's two virtual copy parts: a "remove" group (the list only), and a "create" group's list change after its records walked (r: their result; open_done:
    // the open photo's own step went already, it is a copy of the group); the text of a failed list write, else empty
    void walk_copy_remove(const LibraryGroup& group, bool undo, bool move_journal);
    std::wstring copies_walked(bool undo, bool open_done, const GroupResult& r);
    // `v` into (add) or out of the catalog's list, only the ones that are not (are) there; what moved goes to `moved`; the text of a failed write, else empty
    std::wstring catalog_copies(bool add, const std::vector<PhotoRef>& v, std::vector<PhotoRef>& moved);
    // P14-R3, R4, R10: nothing copied: the info line says so. A target equal after pasting is "unchanged"; one open photo or
    // one target: an ordinary step "paste_settings" (undo, redo as any); two or more: one library step (journal group). The
    // open photo's record is its History; the others' go through the EditStore. "Pasting…" is drawn first for two or more.
    void paste_settings();
    // plan 14c task 2 (P14c-R3, R4, R0): presets. presets_path: presets.json (main sets it beside app.json, then reload_presets(); a self-test sets
    // a path under its build folder; empty: the list lives in memory only). Never read at construction.
    std::filesystem::path presets_path;
    void reload_presets();   // the store read again from presets_path; the section and the menu follow
    const PresetStore& presets() const { return presets_; }
    // Apply Preset: the preset's groups on the picked photos (else the open one) as ONE library step (kind "preset", History "Apply Preset"),
    // like paste_settings; never auto exposure, grain seed, rating or label. Needs a catalog ("No catalog" otherwise).
    void apply_preset(const std::string& id);
    // Save as Preset…: the Copy Settings window in preset mode (show_copy_dialog) for the open photo's settings, then one library step of kind
    // "preset_list" (P14c-R0, no photos; undo takes the preset out again). Rename and Delete the same way. A refused or cancelled window, no catalog,
    // a presets.json that cannot be written: no step (the info line says why).
    void save_as_preset();
    // Reset Settings (plan 14c task 4, P14c-R8): all twelve groups of the picked photos (else the open one) back to app_default_settings() as ONE library
    // step (kind "reset", History "Reset Settings"), like paste_settings; never the grain seed or auto exposure, rating, flag or label. Needs a catalog.
    void reset_settings();
    // The Presets row's "Update with Current Settings" (owner 2026-12-14): the open photo's settings (history_.current(), as Save as Preset reads them) written
    // over the preset's, restricted to its groups; one library step ("preset_list", op "update"). Same settings as the preset holds: nothing, no step.
    void update_preset(const std::string& id);
    void rename_preset(const std::string& id);
    void delete_preset(const std::string& id);
    // Owner 2026-12-25: a row dragged to place `to`, its stars, its memo (ask_preset_note); each one library step ("preset_list"), nothing when it is so already.
    void move_preset(const std::string& id, size_t to);
    void rate_preset(const std::string& id, int rating);
    void note_preset(const std::string& id);
    std::function<std::optional<std::wstring>(const std::wstring& name, const std::wstring& current)> ask_preset_note;   // nullopt: cancelled
    // The Rename window's answer (the current name given) and the delete confirmation's (the name given); nullopt / false: cancelled. A window's own
    // hooks by default, a self-test sets its own.
    std::function<std::optional<std::wstring>(const std::wstring& current)> ask_preset_name;
    std::function<bool(const std::wstring& name)> confirm_delete_preset;
    std::function<bool()> confirm_ai_control;   // owner 2026-12-31: before the switch goes on: what goes to the AI program's maker
    PresetList* preset_list() const { return preset_list_; }
    // plan 34 task 2: the settings of the preset previewed on the viewer and the Navigator while the mouse rests on its row; null: none, the photo's own
    const RenderSettings* preset_preview() const { return preset_preview_ ? &*preset_preview_ : nullptr; }
    QMenu* preset_menu(const std::string& id);   // a row's menu: Update with Current Settings, Rename…, Set Rating, Note…, Delete (handed to popup_menu by the list's right press)
    QMenu* apply_preset_menu() const { return apply_preset_menu_; }
    QMenu* more_menu() const { return more_menu_; }   // the top bar's ⋯ menu (plan 14c task 4)
    // plan 14c task 3 (P14c-R0, R5..R7): collections. The store is collections.json of the open catalog (open_catalog reads it; without a catalog it is
    // empty and every collection op says "No catalog"). New Collection…: a name and "Include selected photos" (the picked photos, else the open one) as
    // ONE library step of kind "collection_list" (no photos; its x holds the collection with its first members). Rename and Delete the same way. Add to /
    // Remove from Collection: the picked photos (else the open one) as one library step of kind "collection" (the photos that really changed, x = {"c","op"}).
    // A collection is a source (show_collection): its photos are the catalog's list in the catalog's order. Deleting (or undoing the New of) the shown
    // collection shows the folder, else All Photos; undo or redo bringing it back does not switch back.
    const CollectionStore& collections() const { return collections_; }
    uint64_t source_collection() const { return collection_id_; }   // 0: the source is no collection
    void new_collection();
    // plan 26 task 5 (P26-R8..R11): smart collections: the rule window (ask_smart_collection) and ONE library step of kind "smart_list" (no photos) each: New, Edit
    // (rules and name) and the smart branches of rename_collection / delete_collection. A smart row is a source (show_collection hands set_source its rules as the
    // base); no photo is added to or taken from it by hand.
    void new_smart_collection();
    void edit_smart_collection(uint64_t id);
    void rename_collection(uint64_t id);
    void delete_collection(uint64_t id);
    void add_to_collection(uint64_t id);
    // plan 15b task 4: these photos (those of the source) as ONE library step; none when nothing is new
    void add_to_collection(uint64_t id, const std::vector<std::filesystem::path>& photos);
    std::unique_ptr<QMimeData> drag_mime(size_t pressed) const;   // kPhotosMime with drag_paths; null: nothing to carry
    // The grid's drag: the pixmap, QDrag::exec. Owner H3: none when the button is already up (the drag would follow the pointer until
    // the next click, and that click would drop it), and a running one is cancelled when it finds the button up on two ticks in a row.
    void start_drag(size_t pressed, ThumbStrip* from);   // from: the grid, in Compare also the filmstrip
    std::function<bool()> left_down;   // the primary button is down (platform's left_button_down); self-tests: report it up
    std::function<void()> drag_seam;   // self-tests: called in place of the QDrag once start_drag has its photos
    size_t drags_started() const { return drags_started_; }   // self-tests: QDrag::exec calls so far
    void remove_from_collection();   // the shown collection
    void show_collection(uint64_t id);
    struct NewCollectionAnswer {
        std::wstring name;
        bool include_selected = false;
    };
    // The New Collection window's answer (can_include: photos are picked or open); the Rename window's (the current name given); the delete confirmation's
    // (the name given). nullopt / false: cancelled. A window's own hooks by default, a self-test sets its own.
    std::function<std::optional<NewCollectionAnswer>(bool can_include)> ask_new_collection;
    std::function<std::optional<std::wstring>(const std::wstring& current)> ask_collection_name;
    std::function<bool(const std::wstring& name)> confirm_delete_collection;
    // plan 26 (P26-R11): the rule window (title, the name and the rules it starts with); nullopt: cancelled. The window's own by default, a self-test sets its own.
    std::function<std::optional<SmartAnswer>(const std::wstring& title, const std::wstring& name, const SmartRules& rules)> ask_smart_collection;
    CollectionList* collection_list() const { return collection_list_; }
    AddButton* collection_add_button() const { return collection_add_; }   // the section's [+]: its press hands collection_add_menu() to popup_menu
    QMenu* collection_menu(uint64_t id);   // a row's menu: Rename…, Delete; a smart row's: Edit Smart Collection…, Rename…, Delete
    QMenu* collection_add_menu();          // the [+]'s menu: New Collection…, New Smart Collection…
    QMenu* add_to_collection_menu() const { return add_to_collection_menu_; }
    void select_all();   // P14-R8: Ctrl+A, the whole source; select_none: Ctrl+D
    void select_none();
    // The open photo's record is its History (load: record_of; save: History::restore, the panel and the screen, save_record),
    // any other photo's the EditStore's; every save also tells the edited marks. For library_steps.hpp's functions.
    RecordAccess access_for_open_photo(bool film = true);   // film as other_photos_access
    LibraryJournal* journal() const { return journal_.get(); }   // never null (memory only without a catalog)
    // plan 14b task 4 (P14b-R7, R16): a library op over more than LibraryWorker::kInlineMax photos runs on the worker thread.
    // While it does, every input that changes a record (a settings edit, paste, undo, redo, a History row, another photo or
    // source, a catalog opened, closed or saved) is refused: the info line says "Busy: N / M photos" and true is returned
    // (the caller returns). Looking (scroll, zoom, mode) goes on. The strip's head line (the window's bottom line with the
    // strip hidden) shows a bar and "Pasting 37%", read from the worker every 100 ms.
    // Final review I3: an unfinished relink (relink_stuck_) refuses too, unless `writes` is false (a photo, source or catalog opened: no record is written).
    bool reject_while_busy(bool writes = true);
    // plan 14c (P14c-R2, 14b M4): without a catalog (no record store) a library op (paste, info change, preset, reset, collection membership)
    // does nothing: the info line says "No catalog" and true is returned (the caller returns).
    bool reject_without_catalog();
    bool library_busy() const { return worker_ && library_busy_guard(*worker_); }
    EditedMarks* edited_marks() const { return edited_marks_.get(); }   // null without a catalog
    // plan 14b task 3: the film thumbnails' manager; null without a catalog (no edit records, so no edited photo)
    FilmThumbs* film_thumbs() const { return film_.get(); }
    // P14b-R4: the one place the film thumbnails read the auto exposure switch (the app's, spec 6 item 76; plan 25c: thumb_exposure joins it
    // with the photo's own auto state into the key's byte). Any thread.
    bool thumb_ae() const { return auto_exposure_; }
    // P14b-R5(d): nothing new starts for the film thumbnails while a slider is held, the canvas is dragged, a change was
    // just posted, an Export is queued or running, or the open photo's Load has not been shown. UI thread.
    bool may_film_run() const;
    // P8-R7, a History row pressed: undo's path (an open value box commits, a lost let-go ends), then the settings at
    // that position on the panel and the screen, nothing recorded (the record saved, P9-R11). Nothing more without a
    // photo, while a slider is held, for the row that was current (fix round 1: a typed value is kept, as Lightroom
    // does nothing there), or when that commit or let-go made a step that changed the settings at that position (the
    // row pressed is gone).
    // When that step folded the oldest one into the start (1,000 steps), the row pressed is one position lower.
    void jump(size_t position);
    const History& history() const { return history_; }
    // P8-R7: the left card's History under the Navigator: the open photo's positions (none without a photo),
    // HistoryStart at 0 (HistoryEarlier once the oldest steps folded into it) and step_label of each step above it,
    // the current one scrolled into view, again when the list is shown, unfolded or resized; set again at every
    // history change and language change.
    HistoryList* history_list() const { return history_list_; }
    bool closed() const { return closing_ && !render_ && !loader_; }   // a close finished: both threads are gone
    // The user's app.json; empty in self-tests. When set, a language change and an accepted close save the whole
    // AppConfig: config_language, saveGeometry(), the panels (P7-R15); so do a theme, a surround and a scopes-card
    // choice (P8-R17, P8-R19, Task 13 fix round 1) and an opened catalog (P9-R26: last_catalog, the open one's folder).
    std::filesystem::path config_path;
    // M2: the language app.json keeps: main sets it to app.json's, set_ui_language to the one chosen. A --lang start
    // shows another language without saving it.
    Lang config_language = Lang::En;
    // P9-R26: the window state app.json keeps while the window has never been shown (main: app.json's): the start
    // catalog saves app.json before the window shows, and the unshown window's geometry is not the user's.
    std::string config_geometry;

    QAction* action(Act a) const { return actions_[size_t(a)]; }
    // Grid and Loupe hide the right panel, Develop shows it when it is on. P9-R15: Grid hides the canvas (never made
    // again, P7-R2) and shows the grid, Up / Down on; the GPU thread presents nothing there (view().minimised, as while
    // the window is minimised: a View when that changes); Act::Library checked in Grid and Loupe, which it goes back to
    // (the last one, Grid at first).
    // Owner 2026-12-25: Grid and Compare stand in Develop's middle card too (develop: true): the right panel stays and every command keeps
    // Develop's rules (Ctrl+Z is the open photo's own). Develop has no loupe of its own: Loupe with develop is Develop. G, C and the view
    // icons keep the side the user is on; the Library | Develop switch and D leave it.
    void set_mode(Mode m, bool develop = false);
    Mode mode() const { return mode_; }
    bool in_develop() const { return develop_; }
    // plan 15b task 3 (P15b-R2): the three view icons (left end of the info line) and the Compare view in the middle card
    // (instead of the canvas and the grid; the GPU presents nothing there, as in the grid). Left: the reference, a photo
    // dropped there, which stays (owner 2027-01-01); right: the current photo. compare_shown(): their source indices.
    ViewIcons* view_icons() const { return view_icons_; }
    // Image Wipe (owner 2027-01-01, as DaVinci Resolve's): two photos selected, the open one is A (the first chosen), the other B. A drag on the
    // viewer moves the line (wipe_drag). B is rendered whole, as an export of it, and drawn as A is, so both can be zoomed. nullopt: off. A view
    // state, never a History step; it ends when the selection is no longer two photos.
    // While "Without Film" is on (owner 2027-01-01) it is the open photo alone instead: A with its film, B without; it ends when that is turned off (the
    // button, film None), not by the let-go of `\` or another window. post false: the caller posts the View.
    void set_wipe(std::optional<WipeKind> k, bool post = true);
    const std::optional<Wipe>& wipe() const { return wipe_; }
    bool wipe_showing() const;   // on, B is there, and no tool has the canvas
    bool view_marks_shown_wipe() const { return wipe_posted_; }   // a self-test's: the canvas was asked to draw it
    WipeIcons* wipe_icons() const { return wipe_icons_; }
    CompareView* compare_view() const { return compare_; }
    ComparePair compare_shown() const { return compare_pair_; }
    void set_reference(const PhotoRef& p);   // Compare's left side, until another one (not saved: a new start has none)
    void drop_reference(const std::vector<std::filesystem::path>& files);   // files from outside: into the catalog, the first one the reference
    bool compare_thumb_for_test(const ThumbImage& t) { return compare_thumb(t); }   // self-tests: false = the answer goes on to the film thumbnails
    void set_panels(bool left, bool right);   // F7 / F8 / Tab; the right panel shows only in Develop
    QWidget* left_panel() const;    // the left Card (kLeftPanelWidth)
    QWidget* right_panel() const;   // the right Card (right_width()); adjustments() is the Panel in it
    QWidget* middle_card() const;   // the canvas over the info line
    // P8-R30 (pre-flight 3 F46): the right card's width, clamped to [kRightPanelWidth, kRightPanelMax] and (fix round
    // 1, M4) to the screen's work area, right_width_in(px, its width); the window's minimum width = kMinWidth + width -
    // kRightPanelWidth, which keeps the canvas at 12.1's minimum (the window grows when it must, never past the work
    // area). So main may call it with the other restores, before the window has its size, and the saved width stays
    // when it fits. The window's screen changing, or its work area or DPI, applies it again. Only the grip's drag
    // clamps further, to right_width_in(px, width()) of the window now. Its
    // grip: an EdgeGrip (SizeHorCursor) over the gap left of the right card, a child of the Backdrop placed when the right
    // card moves, resizes, shows or hides. No undo step; app.json at the close (and with any save_config).
    void set_right_width(int px);
    int right_width() const;
    EdgeGrip* right_grip() const { return right_grip_; }   // self-tests
    // P8-R4: what the canvas pass paints beyond its card's top arcs: the Backdrop's ground there (its shadow included),
    // so the corners show no lighter notch; the mean of the ground at the card's top-left pixel and the one above it.
    QColor canvas_outside() const;
    TopBar* top_bar() const { return top_; }
    RgbReadout* rgb_readout() const { return readout_; }   // in top_bar()
    ModeSwitch* mode_switch() const { return modes_; }   // in top_bar()
    Panel& adjustments() const { return *panel_; }
    // As M6 (P6-R15): every text in the new language, then app.json when config_path is set.
    void set_ui_language(Lang lang);
    // P8-R17, Settings › Theme: style::set_theme(t) (every widget repaints in t's colours), the panel's names in t's
    // colours (Panel::restyle, P8-R26), t's entry ticked, the Navigator header's view buttons in t's colours (they and
    // the names hold a palette of their own), then send_canvas_card (the
    // canvas's surround, t's own (P8-R19), edge and the ground beyond its arcs measured again), then app.json at once
    // when config_path is set (and again at the close). No undo step. The window starts with style::current_theme()'s
    // entry ticked (main sets it before the window). A Windows theme change (changeEvent) sets the tooltips' palette
    // back.
    void set_theme(theme::ThemeName t);
    // P9-R28 (owner 2026-11-19): the UI's colours follow the monitor this window is on, as Figma's desktop app does.
    // The real app only: main calls it at the start, at a screen change and when the app turns active; self-tests do
    // not (ui_follow alone). display::monitor_info of this window and its profile's file time; when either changed: in
    // Windows' plain mode (ColorMode::Sdr, the canvas's rule) with a profile, its primaries (display::icc_primaries;
    // none without rXYZ, gXYZ, bXYZ) to style::set_ui_monitor and the canvas's LUT (display::build_display_lut,
    // 16-17 ms on the UI thread, measured 2026-11-19) to the film strip and the grid (P9-R15); otherwise none for both.
    // Then the colours kept
    // apart from style::colour made again (the panel's names, the menu bar, the view buttons, the canvas card, the
    // waveform) and every widget repainted. Fix round 1 (M3): the primaries (a profile that cannot be read, a singular
    // matrix) and the LUT (mscms) fail apart: the one that failed is none and the info line says why
    // (ErrorMonitorProfile), the other is kept.
    void follow_monitor();
    // P8-R19 (owner feedback 6, Lightroom): a context menu event on the canvas where image_at (with fit_inset) finds no
    // photo — the fit inset's band, the letterbox, all of it without a photo — ticks the current surround's entry and
    // hands surround_menu() to popup_menu at the event's global point. On the photo (fitted or 100 %) it hands the open
    // photo's cell_menu (spec 6.89 3: Show in Explorer there too); while a new photo's size is known but its first
    // picture is not on screen (as a click), nothing. A press on the canvas that
    // closes the menu only closes it (fix round 1: no click zoom).
    QMenu* surround_menu() const { return surround_menu_; }   // the five presets, checkable, in one QActionGroup
    QAction* surround_action(theme::Surround s) const { return surround_actions_[size_t(s)]; }
    // Default: QMenu::popup at the point. Empty in a self-test window (activate = false; pre-flight F28): a real right
    // click there shows nothing unless the test installs its own (a recorder).
    std::function<void(QMenu& menu, QPoint global)> popup_menu;
    // Owner 2026-11-26, spec 6.70 3: a right press on a film strip or grid cell makes that photo the current one (as a
    // left press) and hands cell_menu(i) to popup_menu at the cursor; empty space, nothing. The menu: Export… (the
    // Export action itself), Show in Explorer (the photo's file selected), a rule, Copy File Path. It is built here
    // fresh, owned by the window (the previous one let go), and Show in Explorer acts on this photo.
    // viewer: the canvas's and the grid's, with the background colour submenu (surround_menu) at its end.
    QMenu* cell_menu(size_t i, bool viewer = false);
    // Owner 2026-12-25: the background colour menu at a right click on the viewer's empty ground (canvas, grid) or on Compare; `from`: the widget
    // that a press closing the menu must not reach
    void popup_surround_menu(QWidget* from, QPoint global);
    // The canvas pass's surround (CanvasCard::background), one per theme, first its own name's grey
    // (theme::default_surround); not an undo step. Setting the current theme's sends it (send_canvas_card); another
    // theme's shows when that theme is chosen. app.json keeps both (save_config, the close too).
    // The current theme's, as an entry of the menu picks it: then app.json at once when config_path is set (fix round
    // 1, as set_theme and set_ui_language).
    void set_surround(theme::Surround s);
    // Either theme's, nothing saved: main restores both from app.json with it before the window shows (pre-flight F27).
    void set_surround(theme::ThemeName t, theme::Surround s);
    theme::Surround surround() const;   // the current theme's
    theme::Surround surround(theme::ThemeName t) const { return surround_[size_t(t)]; }
    void choose_folder();   // Ctrl+O: the Windows folder dialog; open_folder
    void choose_photo();    // Ctrl+Shift+O (P9-R20): the Windows file dialog, several photos; open_files
    void about();          // about_box(), shown modal
    // Licences and credits under "About OTARU", one OK button; every text from the string table. Not shown.
    std::unique_ptr<QMessageBox> about_box();

protected:
    void closeEvent(QCloseEvent* e) override;
    void changeEvent(QEvent* e) override;
    // The Navigator's resize or pixel-ratio change: its side to the GPU thread. The canvas's pixel-ratio change: its
    // card to the GPU thread.
    // On qApp (P7-R4): a KeyPress / KeyRelease of `\` or ₩ (0x20A9) that is no auto-repeat, to a widget of this window,
    // is before_film(pressed); never taken (a `\` typed in a dialog's field still types). A slider's value box being
    // typed in (12.4, P8-R6) is left alone: a `\` press is text there (its let-go still ends "without film"), and a
    // ShortcutOverride without Ctrl, Alt or Meta is taken there, so E, D, Tab, F7 … type (or move the focus) instead
    // of running their actions.
    bool eventFilter(QObject* o, QEvent* e) override;
    void dragEnterEvent(QDragEnterEvent* e) override;   // local files or folders: open_drop on the drop
    void dropEvent(QDropEvent* e) override;

private:
    void make_menus();
    void make_top_bar();      // after make_menus: its buttons show those actions
    void make_left_panel();   // after make_menus: the header's Fit / 100% / 300% buttons show those actions
    void align_view_buttons();   // the last (300%) button's text ends where the Navigator's picture does
    void retranslate();    // menus, actions, the top bar's texts, info line and title in the current language
    void save_config();    // when config_path is set; a failure goes to the info line
    void tell_ai_unsaved();
    void write_config();   // save_config without the look at read_ai_catalogs
    // P9-R6: the first folder among the dropped paths opens (open_folder); with none, open_files(all of them)
    void open_drop(const std::vector<std::filesystem::path>& paths);
    // P9-R6: the strip's photos (P9-R14), current() 0 (final review M1: a throw in show_index leaves no index past the
    // new source's end), then show_index(0)
    // `at`: the photo to open (past the end: the first); listed: the source is the catalog's list (P14-R5)
    // `key`: the source's key for the filter it remembers (filter_source_key: a folder's lower-cased path, kCatalogSourceKey for
    // the catalog's list; open_files and open_photo: their first photo's folder)
    // plan 26 (P26-R10): `base` = a smart collection's rules (base_): kept for the source, applied before the user's filter (run_filter)
    void set_source(Source s, size_t at = 0, bool listed = false, std::string key = {}, std::optional<SmartRules> base = std::nullopt);
    // plan 14b task 7: source_.photos from all_photos_ and filter_, the open photo (ref_) kept. The strips and the head are built
    // again only when the list changed; the open photo is not opened again (current_ is its new number).
    void rebuild_filtered();
    void request_rebuild();   // filter_timer_: rebuild_filtered, once, 200 ms from the first request (a filter on, or a smart base: P26-R10)
    void show_filter_menu();     // the Filter menu's checks and enabling from filter_ and filters_
    void show_filter_notice();   // "No photos match the filter" with Clear in both strips, or none
    void make_filter_menu(QMenu* parent);
    void save_filters();         // the catalog's library\filters.json from filters_; a failure on the info line
    // plan 14c task 5 (P14c-R10..R12): the sort. source_base_ is the source's own order, all_photos_ it sorted by sort_.
    // A sort by time needs every photo's capture time from index_: while the readers work (index_busy_) the bar shows
    // "Reading capture times 37%" and every input that changes the source is refused; the list changes once, when they are through.
    void set_sort(SortSpec s);   // Library > Sort: remembered at once in library\view.json (not an undo step)
    void apply_sort();           // all_photos_ from source_base_, sort_ and index_; then rebuild_filtered (open photo, selection, scroll kept)
    std::vector<PhotoRef> ordered_photos() const;
    bool index_missing() const;  // sort_ is by time, or base_ has a date, camera or lens rule, and a photo of source_base_ has no entry in index_
    void start_index();          // index_busy_ and the bar; index_done runs (posted to this window) when the readers are through
    void index_done();
    void save_view();            // the catalog's library\view.json from sort_book_; a failure on the info line
    void make_sort_menu(QMenu* parent);
    void show_sort_menu();       // the checks from sort_
    std::unique_ptr<FolderIndex> make_index(const std::filesystem::path& dir);   // its on_done posted to this window
    FilterResult run_filter(const std::optional<PhotoRef>& keep);   // filter_indices over all_photos_ with the marks' state
    void show_grid_header();     // plan 14c task 6: the header card's count, sort, filter bar and cell size from the state now
    void show_strip_head();      // P9-R14: the strip card's head from the source and the current photo (none past it)
    // plan 14c task 7 (P14c-R14): the Library right card's Info from the current photo, its entry in index_ (none yet: "..." rows), its
    // History's info and the picked count; nothing while the card is hidden. The photo's headers are asked for once (a one-photo
    // background want: no bar, no refusal of input) unless the folder index is being read for a sort, whose done brings them.
    void show_info();
    // The wish to the cache: the grid's in Grid (P9-R15), then the strip's while its card shows; none at the close
    void want_thumbs();
    // plan 15b task 3 (P15b-R2): the Compare view. schedule_compare: refresh_compare after ms (mode Compare only), also the retry tick. refresh_compare:
    // the reference and the current photo, the sides' names and marks, and for each side whose photo, edits, size or switch changed a
    // request: decode (one worker, reduce_aces at the cell's device px, at most 2048) then the Thumb job (post_thumb_reduced, the film thumbnails' path)
    // with a thumb_key of its own (high bit); a reply for an older request is dropped, a job the schedule replaced is posted again after kCompareRetry.
    void schedule_compare(int ms = 0);
    // Image Wipe: show_wipe: the icons, the menu and the key follow the selection. sync_wipe (50 ms after a change): B's render asked for again when
    // its photo, record, the exposure switch or the gamut changed, on wipe_worker_: the decode, a Batch job, its pixels in 8 bits
    void show_wipe();
    void sync_wipe();
    bool wipe_ready() const;   // two photos are selected, or the open one is shown without its film
    bool film_wipe() const { return wipe_ && wipe_film_; }
    void wipe_made(const std::string& sig, std::shared_ptr<const WipePicture> p, const std::wstring& why, bool dropped);
    std::optional<size_t> wipe_other() const;   // B's index while two photos are selected and the open one is among them
    void refresh_compare();
    void pump_compare();                             // starts the decode of the first side that needs one, when none runs
    void compare_decoded(int side, const std::string& sig, std::shared_ptr<const LoadedPhoto> lp);
    bool compare_thumb(const ThumbImage& t);         // the GPU thread's answer; true: a Compare slot was waiting for it (else it goes on to the film thumbnails)
    bool post_thumb_reduced(const RenderSettings& s, bool ae, uint64_t key, std::shared_ptr<const LoadedPhoto> reduced);   // any thread
    std::unique_ptr<ThumbCache> make_thumbs(const std::filesystem::path& dir);   // its on_ready queued to this window
    // The new cache t (make_thumbs) in place, the strip pointed at it (its wish asked of it), then the old one ended
    // (its running thumbnails finish unreported, on this thread: the switch waits for them)
    void use_thumbs(std::unique_ptr<ThumbCache> t);
    // plan 14b task 3 (P14b-R2, R5): the film thumbnails of the open catalog. make_film: film_store_ and film_ over thumbs_,
    // catalog_ and edits_ (after open_catalog's swaps); end_film: film_ then film_store_ ended (its workers joined) before
    // the cache, the store or the catalog they read goes. Hooks: see make_film.
    void make_film();
    void end_film();
    // plan 22: what the photo opening now may show first (R95-7): empty without a store or a renderer
    StandardWanted standard_wanted() const;
    void settle_snap();   // snap_settle_'s timeout: a Snap of the settled Full render, unless the store holds that picture already
    void sync_film_gate();   // film_gate_ from may_film_run(); when it turned true the wish is asked again (want_thumbs)
    void settle_film();      // the open photo's change has settled (300 ms), or the photo is left: film_->changed
    void flush_film_changed();   // film_dirty_ (the photos another photo's save changed) -> film_->changed, once
    void film_ae_changed();      // the switch: every photo's key moved
    void show_recent();   // File › Recent Folders from recent_ (RecentEmpty, disabled, for none)
    void show_recent_catalogs();   // File › Open Recent Catalog from recent_catalogs_, the open one checked
    // The save dialog (create) or the folder dialog, at the open catalog's parent folder: the catalog's path
    // (catalog_path_from for a new one), empty when cancelled
    std::filesystem::path choose_catalog(bool create);
    // A catalog chosen in the File menu: open_catalog; a failure shows error_box(catalog_problem()) with show_box
    void open_catalog_from_menu(const std::filesystem::path& dir, bool create);
    void use_gamut(OutputGamut g);   // P10-R2: gamut_, its entry checked, the GPU thread's while rendering runs
    void show_status();   // status_ as the info line's message
    void show_state(const FrameTimes& f);   // the sentence's state from a frame of the current photo
    // Final fix 2 (M1): show_state with the newest job but a View of the current photo in the frame log (which holds
    // the jobs that presented nothing too), at RenderEvents::unshown and at a restore: a job done while minimised, or
    // whose presents both failed, sends no frame, and its busy state would stay until the next change.
    void catch_up_state();
    // `\` enabled with a film (else turned off: before_film(false, post)), Reset with a photo, then show_film()
    void show_stocks(bool post = true);
    void show_film();   // the sentence's film and paper from settings_; "No Film" and none with film None or `\` on
    void set_preparing(const std::string& family);   // P8-R31: preparing_ and the override cursor (set / restored once)
    // The title (P14-R7: a catalog window "Otaru - <catalog name>", without one "OTARU — <file name>" as before), the
    // first File menu line (CatalogLocation + the catalog's path; hidden without a catalog) and the catalog actions
    // enabled (Save Catalog, Save Catalog As…, Import…, Show Catalog Photos: only with a catalog).
    void update_title();
    // The photos into the open catalog's list; the new ones' count, and the text to show after the open's own message
    // when the list could not be written (empty: fine). Nothing without a catalog.
    // plan 32 task 2: the records of files another program changed follow first (follow_files). `photos`: the given ones as the list has them now
    // (a file whose record could not follow keeps the list's old values, so its edits stay in view and the next open tries again).
    struct Added {
        size_t fresh = 0;
        std::wstring problem;
        std::vector<PhotoRef> photos;
    };
    Added add_to_catalog(const std::vector<PhotoRef>& photos, bool follow = true);   // follow false: the caller knows that no file changed
    // The opens' and imports' one: `then` runs now, or, with more than kFollowInline photos of changed files (about 13 ms each), when the library worker
    // has moved their records, the journal's entries and the list (the bar "Checking… n / total", input refused; relinking_). Not run when the catalog was
    // closed meanwhile: the worker stops after its photo, what moved is in the list, and the next open does the rest.
    void add_to_catalog_then(const std::vector<PhotoRef>& photos, std::function<void(Added)> then);
    static constexpr size_t kFollowInline = 8;
    static void add_to_list(Catalog& list, Added& a, const std::vector<PhotoRef>& stays);   // a.photos into the list (memory, then the disk), but not a file in `stays`: a.fresh, a.problem
    void source_follows(const std::vector<PhotoRef>& now, const std::vector<PhotoRef>& stays);   // the shown source after an inline follow
    std::vector<PhotoRef> coming_;   // add_to_catalog_then's photos, run_relink's found files, until the list has them: originals already (sync_originals)
    void forget_changed();   // files changed: the edited marks and the read-ahead's "nothing to do" are of the old values
    void records_moved(const std::function<void()>& after);   // the worker job's done: the bar goes, then `after` one turn later (the worker is free then)
    void save_open_for_move(bool moves);   // before records move off this thread: the open box, a held drag and a typed metadata text are steps; moves: the open photo is one of them, its record is saved
    // plan 28 (R15): follow_changed_files over the catalog's list, before the list takes `now` (files as the disk has them); the open photo's key follows
    // too, so a step it still gets is saved under the new one. The text to show in `problem` (kept as it is when all went well).
    FollowResult follow_files(const std::vector<PhotoRef>& now, std::wstring& problem);
    void files_followed(const FollowResult& f, const std::vector<PhotoRef>& now, std::wstring& problem);   // follow_files' window part
    void import_photos(const std::vector<PhotoRef>& photos);   // import_folder / import_files after listing
    // The catalog's list as the source, `focus` (a path, any case) the open photo when it is in the list, else the first
    // plan 16: `open` (the open photo, when there is one) is kept when it is in the list, a copy as itself; else `focus`'s first photo
    void show_listed(const std::filesystem::path& focus, const std::optional<PhotoRef>& open = std::nullopt);
    // Save's first half: a value box and a drag committed, save_record, EditStore::flush; empty when all written, else
    // ErrorEditsSave + why
    std::wstring flush_records();
    // P14-R5: the listed photo i (the source is the catalog's list) whose file now has another size or time: the list and
    // the source take the new value, both strips too. True when it changed; the text of a failed list write in `problem`
    bool refresh_listed(size_t i, std::wstring& problem);
    // view_ to the Navigator's rectangle, the canvas cursor and, while rendering, to the GPU thread
    void post_view();
    void update_navigator();   // the Navigator's rectangle from view_, the photo's size and the canvas's
    void show_view_buttons();   // Fit / 100% / 300% in the Navigator header: the current one in text, the rest dimmer
    // P8-R9: canvas_cursor(100 %, the last mouse position on the image (image_at with fit_inset), dragging) to the
    // canvas; the arrow until the photo's size is known and its first picture shown (photo_shown). On every canvas
    // hover, post_view, on_size, photo_shown, open_photo and load_failed.
    void refresh_cursor();
    void refresh_probe();   // the RGB readout's place (spec item 144): the canvas pixel under the mouse, to the GPU thread when it moved
    void pick_color(int x, int y);   // P12-R7: the eyedropper's click, device px
    // plan 16 task 6 (P16-R10, R11): the white balance eyedropper. on: Develop first (Library goes there), Point Color's pick off; refused (all off) without a
    // photo with an as-shot light, in crop mode and while a slider is held. pick_wb: the click at device px (x, y): the patch on the photo that point shows
    // (pick_pixel, upright_point, patch_mean), neutral_target, apply_wb_pick: one History step "wb_pick" (none when the settings are the same);
    // off the photo, a patch too dark and a clamp say so on the info line.
    void set_wb_pick(bool on);
    void pick_wb(int x, int y);
    // Task 7 fix round 1: a Preview or Load frame of the current photo was presented, or its Navigator picture came
    // (also sent while minimised): from here a click zooms and the cursor follows the view.
    void photo_shown(uint64_t generation);
    int canvas_inset() const;   // kCanvasInset in the canvas's device px, as sent to the GPU (DevelopCanvas.swift:549-558)
    // What the Fit view keeps free: canvas_inset() and, plan 35, the film border's margins of the ring on screen (none in crop mode
    // or the Guided tool, nor before one is drawn for this photo's size)
    display::FitInset fit_inset() const;
    // Plan 35: the border the Fit view wants now goes to the worker (on a change) and the last ring to the GPU thread; the old one
    // stays until the next is drawn, so a drag of the width slider does not flicker.
    void update_border();
    void send_navigator_box();
    // P8-R15: the scope to count (None while the right card is hidden or the scopes card folded) to the GPU thread, and
    // a View when it changed (the shown picture is counted at once; no frame may come otherwise).
    void send_scope();
    // P8-R4: the middle card's top corners (canvas_outside() beyond them) and edges, the current theme's surround
    // around the photo (P8-R19) and the photo's fit inset (kCanvasInset), at the canvas's pixel ratio, then a View.
    // Also when the middle card is resized or moved and the ground there is not what was sent.
    void send_canvas_card();
    // P8-R29: overlay_image(overlay_lines(the mode, photo_'s file name, img_w_ x img_h_, exif_), the canvas's dpr), its
    // text block's top-left at (round(kOverlayMargin x dpr), round(kOverlayMargin x dpr)) in the canvas (Lightroom's
    // place, owner 2026-11-17: across the fit band and the photo alike) to the GPU thread as generation_'s (drawn only
    // over this photo's own pictures, so an open never names the new photo over the old one: final fix 2, M3), then
    // post_view; none without a photo. At a mode change, open_photo, on_photo (EXIF), on_size, the canvas's pixel-ratio
    // change, a language change and load_failed. Nothing at all when none was on screen and none is now (Off: no extra
    // View frame).
    void send_overlay();
    void send_marks();   // marks_ through the UI colour path into view_.marks, then post_view
    // Task 10: the user chose a viewer overlay: f changes a copy of marks_, set_view_marks takes it, and app.json is written
    // at once when one of its seven keys changed (clipping and the split are not saved).
    void marks_changed(const std::function<void(ViewMarks&)>& f);
    void show_marks_menu();   // the View menu's checks and the scope card's triangles follow marks_
    void flash_zoom(bool force);   // P11-R17: the zoom text when the view's zoom changed (or force), for kZoomShown
    void post_settings(const RenderSettings& s, bool dragging);   // settings_ = s and the M6 posting; ends a preset preview
    void post_screen(const RenderSettings& s, bool drag, bool release);   // the jobs that show s: a Drag, then a Release
    // plan 34 task 2: the preset under the mouse, shown after kPresetHover on the viewer and the Navigator. preset_preview_ goes to the render thread only:
    // settings_, the History, the panel and every file stay the photo's own, so whatever reads those (a save, an export, a copy) never sees it.
    static constexpr std::chrono::milliseconds kPresetHover{150};
    void preset_hovered(const std::string& id);   // "": the mouse left the rows
    void show_preset_preview();                   // the hovered preset's, when it may be shown now; else the photo's own again
    bool preset_preview_allowed() const;
    RenderSettings preset_look(const Preset& p);  // the open photo's settings as Apply Preset would make them, metered as it would be
    void end_preset_preview(bool post = true);    // the photo's own on the screen again; post false: another photo takes the screen
    const RenderSettings& on_screen() const { return preset_preview_ ? *preset_preview_ : settings_; }
    void follow_size(const QSize& before);        // the screen's picture has another size than `before`: the kept view when that is its size again, else fitted
    // Plan 15 task 6 (P15-R5, R7): the date stamp's digits and the 35 mm border's film name of the open photo for s, the one function
    // every job of the photo takes them from (Drag, Release, the gamut's Release, Export; the Load's come from the Loader, the same
    // app::marks_inputs). note_capture_time: the info line says once per photo that the stamp is left out when it is on and the file
    // has no capture time (not per frame).
    MarksInputs marks_inputs(const RenderSettings& s);
    void note_capture_time(const RenderSettings& s);
    void show_step(const RenderSettings& s);   // an undone / redone step on the panel and the screen
    void show_history();   // Undo / Redo on only with a photo and a step to undo / redo (Grid: a library step); the History list
    // plan 14 task 5: the library steps' side of undo and redo (see undo()); lib = the step's, the open photo's step just undone or redone:
    // the group's other photos follow
    void walk_group_after_open(uint64_t lib, bool undo);
    void walk_group_in_grid(bool undo);
    // f on the journal, its folder made first; a failed write (the memory holds the change) is the text to show on the info
    // line after the result's, else empty
    std::wstring journal_write(const std::function<void(LibraryJournal&)>& f);
    void show_group_result(bool undo, size_t photos, size_t skipped, const std::wstring& problem);
    // plan 14b task 4: the one shape of the library ops (paste, the group walks): `run` says where each photo goes (inline or
    // worker, run_library_op); `done` runs on this thread once with the photos' answer, after what the worker saved was told to
    // the edited marks and the film thumbnails. `work`: the bar's text (Str::Work*).
    struct Saved;
    void run_library(Str work, LibraryRun run, std::shared_ptr<Saved> saved, std::function<void(GroupResult)> done);
    RecordAccess worker_access(const std::shared_ptr<Saved>& saved);   // the EditStore's, safe off this thread; remembers what it saved
    // `group` (photos not yet read) walked back or forward through run_library; open_done: the open photo's own step went already; move_journal: the journal's position moves with it
    void walk_group(LibraryGroup group, bool undo, bool open_done, bool move_journal);
    // plan 14c task 2: a preset list step ("preset_list", no photos) taken back or done again on the store (apply_list_step); skipped when the list is not
    // as the step expects (the journal moves all the same); the journal's position moves with it when move_journal
    // plan 14c task 2 fix 1: the body paste_settings and apply_preset share (see main_window.cpp)
    // plan 15c task 5: orient != nullptr: each target's geometry turned by it (apply_orient; source and mask unused) as the same kind of one library step
    void run_paste_op(const RenderSettings& source, CopyMask mask, std::vector<PhotoRef> targets, const char* kind, std::string control, Str work,
                      std::function<std::wstring(const GroupResult&)> counts, const Orient& orient = {});
    void walk_preset_list_step(const LibraryGroup& group, bool undo, bool move_journal);
    // plan 14c task 3: a collection step ("collection": membership, "collection_list": new, rename, delete) taken back or done again on the store; skipped
    // when the store is not as the step expects; the journal's position moves either way when move_journal
    void walk_collection_group(const LibraryGroup& group, bool undo, bool move_journal);
    void walk_collection_list_step(const LibraryGroup& group, bool undo, bool move_journal);
    void walk_smart_list_step(const LibraryGroup& group, bool undo, bool move_journal);   // plan 26 (P26-R9): "smart_list"
    // plan 26: ONE journal group of kind "smart_list" for a change that worked (op "new" | "edit" | "delete"); the info line says what it was
    void smart_list_step(uint64_t id, const char* op, const Collection& c, size_t index, const Collection* before = nullptr);
    void reload_collections();   // the store read again from the open catalog (none without one); the section and the menus follow
    void show_collections();     // the section's rows and current row, its height, the Add to Collection submenu; the source's name
    bool reserve_list_id(uint64_t& id);   // false: the journal could not take the number; the status says why
    void collection_list_step(uint64_t id, const char* op, const Collection& c, size_t index, const std::wstring& old_name);
    bool collection_change(const std::function<void()>& f);   // f on the store; false (the info line says why) when it threw
    bool collections_blocked();   // busy, no catalog, a newer file: the info line says so
    // plan 25 task 4 (P25-R3..R8): keywords and the eight text fields of the targets in the catalog's metadata store, one library step of kind "metadata" each
    void reload_metadata();   // the store read again from the open catalog (none without one)
    void show_metadata();     // the panel from the targets, the store and the catalog's files; nothing while it shows the same
    bool metadata_blocked();  // busy, no catalog, a store that cannot be written: the info line says so
    // x: the step's "x"; label: the changed thing's name for the info line (empty: keywords); edit: the targets' new value from the old one. The targets are the ones the panel shows
    void metadata_change(const std::string& x, const QString& label, const std::function<void(PhotoMetadata&)>& edit);
    void walk_metadata_group_ui(const LibraryGroup& group, bool undo, bool move_journal);
    void membership_change(uint64_t id, bool add, const std::vector<PhotoRef>& targets);
    size_t drags_started_ = 0;
    QString drag_pressed_;   // the cell under that drag, as its line in kPhotosMime: the reference when several photos are dragged
    void refresh_collection_source();   // the shown collection's photos again (its members changed), the open photo kept
    void leave_shown_collection();      // leave_collection_source() inside a try: a throw goes to the info line
    void leave_collection_source();     // the shown collection is gone: the folder, else All Photos
    void fill_add_to_collection_menu(QMenu* menu);
    int drag_presets_height(int px);   // the grip's drag: the section that tall if the card gives it room, else as tall as it can be
    void show_presets();   // the section's rows, its height, the submenu
    void preset_list_step(uint64_t id, const char* op, const Preset& p, size_t index, const std::wstring& old_name, const std::string& old_settings_json = {});   // the journal group of a list change that worked
    void add_preset_step(uint64_t id, const std::wstring& name, const std::string& x);   // the same with the step's "x" made
    void mark_preset(const std::string& id, const char* op, const std::function<void()>& f);   // f changes the preset's place, stars or memo: the store, then its step
    bool preset_change(const std::function<void()>& f);   // f on the store; false (the info line says why) when it threw
    bool presets_blocked();   // busy, no catalog, a newer file: the info line says so
    // P14b-R12: what the edited marks and both strips know of `p` after its record was saved (its edited mark, its info); repainted
    void tell_marks(const PhotoRef& p, bool edited, const PhotoMeta& meta, const std::string& film);
    void show_busy();       // the bar and its text from worker_->progress(); both away when idle
    void finish_worker();   // waits for a running op and runs its done (closing)
    // the EditStore's with the edited marks told; no store: nothing found, nothing saved. film: the photos saved are looked up again
    // for their film thumbnail (false for the photo info: the film key does not hold it, P14b-R10)
    RecordAccess other_photos_access(bool film = true);
    void edit_selection(const std::function<void(Selection&)>& f);   // both strips' selection the same, repainted, the head
    void scroll_to_current();   // the History's current row and half a row around it in view
    void end_lost_press();                     // M4, before Undo / Redo
    // P9-R10, P9-R11: the open photo's history into its record (EditStore::save, queued): with a catalog, when it has
    // a step or a record already (never made from the start alone). A blocked file is not saved and the info line says
    // why again (review I1). After a recorded commit, undo, redo and jump.
    void save_record(bool film = true);   // film: the 300 ms film lookup of the open photo follows (not after a change of its info only)
    std::filesystem::path record_path(const PhotoRef& p) const;   // p's record file (with a catalog)
    // Why the open photo's record file is not written this run (blocked_, F28), or null (none, or no catalog)
    const std::wstring* blocked() const;
    void load_failed(const LoadError& e);
    void show_no_photo();   // load_failed's state: no photo open (also plan 16: the open copy went and nothing is left to show)
    // P11-R7, R8: see ae_preview(); at on_photo (unless waiting_ae_) and at on_ae (loader_ev: the loader's metering);
    // leaving (review M2, show_index): the amended steps saved to the record only, nothing shown or posted
    void use_ae(const std::optional<double>& loader_ev, bool leaving = false);
    void export_done(const ExportDone& d);
    void lut_done(const LutDone& d);
    void watch_screen(QScreen* s);
    void monitor_changed();
    void stop_rendering();
    // P11-R12 (see set_card_requests)
    struct CardStamp {
        OutputGamut gamut = OutputGamut::Oklch;
        uint64_t lut = 0;
        int w = 0, h = 0;
        friend bool operator==(const CardStamp&, const CardStamp&) = default;
    };
    struct CardAsk {
        uint64_t key = 0, generation = 0;
        CardStamp stamp;
        bool film = false;
        std::string stock;
    };
    struct CardFail {
        int n = 0;
        std::chrono::steady_clock::time_point at;
    };
    CardStamp card_stamp() const;
    void card_keys();                     // keys_ of the photo's settings now (memoised)
    void pump_cards();                    // pictures from the cache, then at most one request
    void schedule_cards(int ms = 0);      // pump_cards after ms (and the quiet time since the last post)
    void card_reply(const CardImage& c);
    void start_card_ae(const std::vector<std::string>& films, const std::string& camera_filter);
    void reset_cards();                   // an open: nothing in flight, nothing known of the last photo's cards

    Backdrop* backdrop_ = nullptr;
    PickFor pick_for_ = PickFor::PointColor;   // plan 16 task 6: stays after the mode ends, for the click that ended it (on_pick follows on_pick_end)
    CanvasWidget* canvas_ = nullptr;
    InfoLine* info_ = nullptr;
    TopBar* top_ = nullptr;
    ModeSwitch* modes_ = nullptr;
    RgbReadout* readout_ = nullptr;   // in the top bar's middle
    std::optional<std::pair<uint64_t, PictureArea>> probed_;   // refresh_probe's last place
    Card* left_ = nullptr;
    Card* middle_ = nullptr;
    Card* right_ = nullptr;
    InfoPanel* info_panel_ = nullptr;         // plan 14c task 7: Library's right card (right_ is Develop's), the same width
    // plan 25 task 4 (P25-R7): Library's right column: info_panel_ over meta_card_ (the metadata panel in a scroll area), two cards of the backdrop
    QVBoxLayout* library_right_ = nullptr;
    Card* meta_card_ = nullptr;
    QScrollArea* meta_scroll_ = nullptr;
    MetadataPanel* meta_panel_ = nullptr;
    StripCard* strip_card_ = nullptr;         // P9-R14, under them
    std::shared_ptr<OriginalPaths> originals_ = std::make_shared<OriginalPaths>();   // T6-R1: the photos the library knows; the Export job asks it on the writer thread
    void sync_originals();   // from the catalog, the source list and the open photo
    ThumbStrip* filmstrip_ = nullptr;         // in strip_card_
    QWidget* grid_box_ = nullptr;             // P9-R15: in middle_, shown in Grid; the grid in it
    ThumbStrip* grid_ = nullptr;
    GridHeader* grid_head_ = nullptr;         // plan 14c task 6: above grid_ in grid_box_
    QWidget* compare_box_ = nullptr;          // plan 15b task 3: in middle_, shown in Compare; compare_ in it
    CompareView* compare_ = nullptr;
    ViewIcons* view_icons_ = nullptr;         // over the info line's left end
    WipeIcons* wipe_icons_ = nullptr;         // right of them while two photos are selected
    std::array<QAction*, 4> wipe_actions_{};  // View > Wipe Style
    QMenu* wipe_menu_ = nullptr;
    std::optional<Wipe> wipe_;
    bool wipe_film_ = false;                  // B is the open photo without its film (set with wipe_)
    bool wipe_posted_ = false;                // the last View job had it
    WipeKind wipe_kind_ = WipeKind::Horizontal;   // the last one chosen: Ctrl+W's
    std::string wipe_sig_;                    // what B's picture is, or will be, of; empty: nothing asked
    std::string wipe_of_;                     // its photo's key
    std::shared_ptr<const WipePicture> wipe_picture_;
    std::unique_ptr<QThread> wipe_worker_;
    bool wipe_busy_ = false;                  // it runs, its finished() not handled yet
    QTimer wipe_timer_;                       // single shot: sync_wipe
    struct CompareSlot {                      // one cell's request: what it shows (sig) and where the request is
        enum class State { Idle, Decode, Decoding, Render, Done, Failed } state = State::Idle;
        std::string sig;                      // photo key, settings, ae, gamut, long side: the same sig is the same picture
        PhotoRef photo;
        RenderSettings settings;
        bool ae = false;
        int long_side = 0;
        uint64_t key = 0;                     // the Thumb job in flight (0: none)
        std::chrono::steady_clock::time_point since;
        std::shared_ptr<const LoadedPhoto> reduced;   // kept while the job may be lost (posted again without a new decode)
    };
    std::array<CompareSlot, 2> compare_slots_;
    ComparePair compare_pair_;                // the source indices shown now
    std::optional<PhotoRef> reference_;       // the left side's photo; the source need not show it
    QTimer compare_timer_;                    // single shot: refresh_compare
    std::unique_ptr<QThread> compare_decoder_;   // one decode at a time
    bool compare_busy_ = false;                  // it runs, its finished() not handled yet
    std::shared_ptr<std::shared_ptr<const LoadedPhoto>> compare_out_;   // what the decoder thread made
    uint64_t compare_seq_ = 0;
    int grid_cell_ = theme::kGridCell;        // the grid's cell now (the slider's)
    int saved_grid_cell_ = theme::kGridCell;  // the one app.json has
    EdgeGrip* right_grip_ = nullptr;          // P8-R30, over the gap left of right_
    std::optional<int> right_from_;           // right_width() at a drag's press
    SectionHeader* nav_head_ = nullptr;   // the Navigator section's header
    QHBoxLayout* nav_head_row_ = nullptr;   // it and the view buttons
    std::array<QToolButton*, 3> view_buttons_{};   // Fit or Fill, 100%, the other zoom: show_view_buttons
    QToolButton* zoom_arrow_ = nullptr;            // the zoom menu beside them: align_view_buttons
    Navigator* navigator_ = nullptr;
    SectionHeader* history_head_ = nullptr;
    QScrollArea* history_scroll_ = nullptr;
    SectionHeader* presets_head_ = nullptr;   // plan 14c task 2: between the Navigator and the History
    AddButton* preset_add_ = nullptr;
    PresetScroll* presets_scroll_ = nullptr;
    SplitGrip* presets_grip_ = nullptr;   // over the Rule between the Presets and the History
    int presets_height_ = 0;              // owner 2026-12-14; app.json "presets_height": 0 automatic
    PresetList* preset_list_ = nullptr;   // in presets_scroll_
    QMenu* apply_preset_menu_ = nullptr;  // Photo > Apply Preset
    QMenu* preset_menu_ = nullptr;        // the row's, made at each right press
    QAction* save_preset_action_ = nullptr;
    QAction* more_action_ = nullptr;   // plan 14c task 4: the top bar's ⋯ (its text is the tool tip and the accessible name); a press pops up more_menu_
    QMenu* more_menu_ = nullptr;       // the same QActions as the Edit and Photo menus: Copy Settings…, Paste Settings, Save as Preset…, Reset Settings
    PresetStore presets_{std::filesystem::path{}};
    // plan 34 task 2: the preset preview
    QTimer* preset_hover_timer_ = nullptr;
    std::string preset_hover_;                       // the row under the mouse
    std::optional<RenderSettings> preset_preview_;   // on the screen now; none: the photo's own
    std::optional<std::pair<ViewState, QSize>> preset_view_;   // the view, and the picture size it is of, before a preset with another crop took the screen
    QImage preset_nav_;   // the Navigator's picture from before the preview until the photo's own is there again (the export dialog's picture)
    SectionHeader* collections_head_ = nullptr;   // plan 14c task 3: below the History
    AddButton* collection_add_ = nullptr;
    PresetScroll* collections_scroll_ = nullptr;
    CollectionList* collection_list_ = nullptr;   // in collections_scroll_
    QMenu* add_to_collection_menu_ = nullptr;     // Library > Add to Collection
    QMenu* collection_menu_ = nullptr;            // the row's, made at each right press
    QAction* new_collection_action_ = nullptr;
    QAction* remove_from_collection_action_ = nullptr;
    CollectionStore collections_{std::filesystem::path{}};
    MetadataStore metadata_{std::filesystem::path{}};   // plan 25: <catalog>\library\metadata.json
    struct MetadataShown {   // what the panel was last given: the same again is not given (a box being typed in keeps its text)
        std::vector<PhotoRef> targets;   // a copy and its master are two (the step keeps the PhotoRef that was picked)
        uint64_t rev = 0;
        size_t files = 0;
        bool enabled = false;
        friend bool operator==(const MetadataShown&, const MetadataShown&) = default;
    };
    std::optional<MetadataShown> metadata_shown_;
    // final review M1: the Keyword List's tree and counts, kept while the store (metadata_rev_), the catalog and its photo count stay; a selection change
    // recomputes only the checks
    std::vector<KeywordRow> keyword_tree_;
    std::optional<std::tuple<uint64_t, const void*, size_t>> keyword_tree_key_;
    uint64_t metadata_rev_ = 0;           // counts the store's changes (this window's, an undo's, a new catalog)
    bool metadata_showing_ = false;       // show_metadata is giving the panel a view: a commit it makes does not start another
    std::vector<PhotoRef> metadata_targets_;   // the targets of the view the panel shows (one photo per file)
    uint64_t collection_id_ = 0;                  // the shown source's collection, 0: none (set_source clears it, show_collection sets it)
    ImportOptions import_;                        // plan 27 (R12): app.json "import", the Import window's last choices
    std::vector<std::filesystem::path> last_import_;   // plan 27 (R11): library\last_import.json's members, read when a catalog opens and after each import
    std::vector<PhotoRef> previous_import_photos() const;   // the members that are in the catalog's list now, in its order
    std::optional<SmartRules> base_;              // plan 26 (P26-R10): the shown smart collection's rules (set_source sets it), else none
    QAction* new_smart_action_ = nullptr;         // Library > New Smart Collection…
    QMenu* collection_add_menu_ = nullptr;        // the [+]'s, made at each press
    std::filesystem::path folder_dir_;            // the last folder opened: the section's folder row
    HistoryList* history_list_ = nullptr;   // in history_scroll_
    Panel* panel_ = nullptr;   // in right_
    ScopeCard* scope_card_ = nullptr;   // in right_, over panel_
    QAction* reset_action_ = nullptr;   // Task 4: the Reset button's, enabled with a photo; its icon text is Str::ResetPhoto
    display::ScopePass scope_sent_ = display::ScopePass::None;   // send_scope's last request
    std::array<QAction*, size_t(Act::Count)> actions_{};   // sized by the sentinel: it twice ended before the last Act (ShowInExplorer, ResetSettings, ExportLut) and action() read and wrote past it
    // File, Edit, View, Settings, Language, Theme, Help, File › Recent Folders, File › Open Recent Catalog, Settings ›
    // Output gamut, titled
    std::array<std::pair<QMenu*, Str>, 24> menus_{};   // plus View's Zoom and Task 10's five submenus (Library, Filter, Filter > Rating: plan 14b)
    // View › Composition Overlay (Off + the 7 guides, Guide order), Aspect Overlay (Off + kAspects), Overlay Color
    // (kGuideColours), Overlay Opacity (kGuideOpacities), Mask Opacity (kAspectOpacities): exclusive groups of table-made actions
    std::array<QAction*, 8> guide_actions_{};
    std::array<QAction*, 12> aspect_actions_{};
    std::array<QAction*, std::size(kGuideColours)> colour_actions_{};
    std::array<QAction*, std::size(kGuideOpacities)> guide_opacity_actions_{};
    std::array<QAction*, std::size(kAspectOpacities)> mask_opacity_actions_{};
    QMenu* recent_menu_ = nullptr;                    // File › Recent Folders (show_recent)
    std::vector<std::filesystem::path> recent_;       // P9-R6, newest first; the catalog's "recent_folders"
    QMenu* recent_catalogs_menu_ = nullptr;           // File › Open Recent Catalog (show_recent_catalogs)
    std::vector<std::filesystem::path> recent_catalogs_;   // P9-R26, newest first; app.json "recent_catalogs"
    std::wstring catalog_problem_;                    // the last failed open_catalog's text
    std::optional<CatalogFault> catalog_fault_;       // and its fault (none before a failure or without a path)
    Source source_;                                    // P9-R6
    // plan 14b task 7: all_photos_ is the whole source (set_source only), source_.photos the filtered list of it (rebuild_filtered
    // only); the rest of the window reads source_.photos
    std::vector<PhotoRef> all_photos_;
    std::vector<PhotoRef> source_base_;   // plan 14c task 5: the source's own order (all_photos_ before the sort)
    SortBook sort_book_;            // what the catalog remembers (library\view.json)
    SortSpec sort_;                 // the sort on now
    bool index_busy_ = false;       // the folder index is read for a sort by time: input is refused, the bar shows it
    uint64_t index_serial_ = 0;     // which FolderIndex a posted on_done came from
    // plan 28 task 3 (R19): the idle index-ahead batch; the 100 ms watch runs only while a batch is in flight (it yields at once when a condition fails)
    bool index_ahead_ = false;                  // a batch of ours was asked of index_ and has not ended
    std::vector<PhotoRef> index_batch_;         // that batch
    std::unordered_set<std::wstring> index_tried_;   // master paths attempted in this catalog's run (a file that cannot be read is tried once)
    std::tuple<const void*, size_t, size_t, size_t> index_ahead_empty_{};   // (catalog, photos, tried, missing) of the last scan that found nothing
    QTimer index_ahead_timer_;                  // 1 s: index_ahead_tick
    QTimer index_ahead_watch_;                  // 100 ms, only while index_ahead_
    QElapsedTimer input_clock_;                 // the last mouse / key / wheel input (the app-wide event filter restarts it)
    bool import_running_ = false;
    bool relinking_ = false;                    // run_relink (or add_to_catalog_then's worker job) is between its start and its end
    std::atomic<bool> stop_following_{false};   // closing: add_to_catalog_then's worker job stops after its photo
    bool heavy_drag() const;                    // a slider, the canvas or a mask drag is held (or the selftest says so)
    int64_t idle_ms() const;
    void drop_index_ahead();                    // the batch's state ends, nothing asked of index_ (another want replaced it)
    void stop_index_ahead();                   // index_->want({}, false) when a batch is in flight (the photo being read is finished)
    void index_ahead_ended();                   // on_done of index_ with no sort wait: the batch ended (done or replaced)
    // plan 28 task 3 (R2): the missing set and its check thread (one at a time; an older one is stopped and joined first)
    std::atomic<int> film_decodes_{0};
    std::unordered_set<std::wstring> missing_;
    std::thread missing_thread_;
    struct MissingCheck;
    std::shared_ptr<MissingCheck> missing_check_;                  // the running check's own state (its stop flag); shared with its thread
    uint64_t missing_serial_ = 0;
    int missing_running_ = 0;
    void check_missing(std::vector<PhotoRef> photos, bool full);   // photos: the ones to look at; full: the set is replaced, else only these paths change
    void end_missing();   // stop the check thread: joined when it ends within 200 ms, else let go (a dead share; its answer dropped, never waited for)
    // plan 28 task 5: the answer of a check is in missing_: the badges, the row, a shown Missing Photos source, Find Missing Photos…'s enabling
    void missing_changed();
    std::vector<PhotoRef> missing_photos() const;                  // the catalog's photos (copies too) whose master is missing, in the catalog's order
    std::function<void()> missing_done_;                           // run once when the next check has answered (find_missing_photos)
    std::function<RelinkCandidate(const PhotoRef&)> relink_marker() const;   // relink_candidates for one file, over a snapshot of the catalog's list
    void find_missing_dialog(const std::wstring& before);          // find_missing_photos after the check: the window; before = the info line to put back when no relink runs
    void locate_continue(const MissingPhoto& m, const PhotoRef& file, bool merge,
                         const std::function<RelinkCandidate(const PhotoRef&)>& marker);   // locate_photo after the boxes: the folder pairing, its box, run_relink
    // plan 28 task 3 (R14): after the engine: the lists, the strips, the memory caches, the open photo, the rows
    void relink_refresh(const std::vector<RelinkPair>& go, const std::optional<PhotoRef>& open_from);
    // At catalog open (C7), and once more after a run whose stage failed: finish_relink; the text for the info line ("" nothing to say). Sets relink_stuck_.
    std::wstring finish_pending_relink(const RelinkHooks& hooks = {});
    bool relink_stuck_ = false;   // final review I3: relink.json is there and could not be finished: reject_while_busy, journal_write and save_record refuse
    std::optional<PhotoRef> info_asked_;   // the photo show_info asked index_ for (once per photo and index)
    QMenu* sort_menu_ = nullptr;
    std::array<QAction*, 4> sort_actions_{};   // File Name, Capture Time, Ascending, Descending
    PhotoFilter filter_;            // the filter on now
    FilterBook filters_;            // what the catalog remembers (and the Lock switch)
    std::unordered_map<std::wstring, SearchFacts> search_facts_;   // P26-R13: per photo file (PhotoRef::path.native()), built when a filter asks; dropped for the files a metadata change touched, all at a catalog change
    void drop_search_facts(const std::vector<PhotoRef>& files);    // the files' facts out, and a list rebuild when the filter is on
    std::string filter_key_;        // the source's key in filters_
    FilterResult filter_result_;    // the last build's: the head's count, the notice
    QTimer filter_timer_;           // 200 ms single shot: rebuild_filtered (at most 5 a second while the index comes in)
    std::map<std::string, LastPhoto> last_photos_;   // plan 16b task 4d: app.json "last_photos", by last_photo_key(catalog)
    QTimer last_photo_timer_;       // 1 s single shot: save_config after the last shown photo (a held arrow key writes once); also the brush's [ ] and wheel (plan 24 task 11)
    bool start_trying_ = false;     // the photo shown by start_rendering (or a fallback of it) has not loaded yet: a failure tries the next
    bool fallback_call_ = false;    // show_index is called by that fallback: it keeps start_trying_ and notes no last photo
    size_t start_skipped_ = 0;      // the photos that failed to load in this try
    void note_last_photo();         // ref_ is the catalog's last photo: kept, written by last_photo_timer_
    QMenu* filter_menu_ = nullptr;
    QMenu* filter_rating_menu_ = nullptr;
    struct FilterActions {
        std::array<QAction*, 3> flag{};     // Picked, Unflagged, Rejected
        std::array<QAction*, 3> op{};       // >=, <=, =
        std::array<QAction*, 6> stars{};    // 0 - 5
        std::array<QAction*, 6> label{};    // Red, Yellow, Green, Blue, Purple, No Label
        std::array<QAction*, 2> edited{};   // Edited, Unedited
        QAction* enable = nullptr;
        QAction* lock = nullptr;
        QAction* clear = nullptr;
    } filter_actions_;
    size_t current_ = 0;                               // the source's photo open (or that failed to load)
    QMenu* surround_menu_ = nullptr;                    // P8-R19, the canvas's
    QMenu* cell_menu_ = nullptr;                        // cell_menu's last
    std::filesystem::path cell_menu_path_;              // its photo's file
    std::array<QAction*, 5> surround_actions_{};        // in theme::Surround order
    std::array<theme::Surround, 2> surround_ = {theme::default_surround(theme::ThemeName::DarkGray),
                                                theme::default_surround(theme::ThemeName::LightGray)};   // per theme
    Mode mode_ = Mode::Develop;   // P7-R8: starts in Develop
    bool develop_ = true;         // the side the user is on: Develop (its viewer, or Grid / Compare in it), else Library
    Mode library_ = Mode::Grid;   // P9-R15: the last Library view, Act::Library's
    bool left_on_ = true, right_on_ = true;   // the panels as switched; the right one shows only in Develop
    std::wstring status_;
    std::optional<Str> status_id_;   // set while status_ is the fixed message of that id
    std::filesystem::path photo_;
    bool listed_ = false;   // source_ is the catalog's list: a photo's first open checks its file's size and time (P14-R5)
    QAction* catalog_line_ = nullptr;   // File's first line (update_title), with the rule under it
    QAction* catalog_rule_ = nullptr;
    PhotoRef ref_;   // the photo history_ belongs to (show_index), whose record save_record writes
    bool recorded_ = false;   // ref_ has a record: read at its open, or saved since
    // F28: the record files that could not be read, never written this run (the catalog's path: per catalog)
    std::map<std::filesystem::path, std::wstring> blocked_;   // and why: ErrorEditsRead + the read's error
    uint64_t generation_ = 0;
    int dir_ = 1;   // P9-R12: the last step's sign, the way the loader reads ahead first
    // P8-R22: the control of the change rendered now, empty for none: a settings change's, the step Undo takes back,
    // the step Redo brings back, the History row pressed (none for Opened); an open or a failed load clears it.
    std::string developing_;
    std::string preparing_;   // P8-R31: preparing()
    // P8-R24, P8-R35: app_default_settings() at start; the open photo's (P9-R10: its record's, else carried over while
    // carry_settings_, with its own grain seed)
    RenderSettings settings_ = app_default_settings();
    History history_{settings_};   // the open photo's steps (P7-R10)
    bool carry_settings_ = false;   // P8-R35; app.json "carry_settings"; off at first (owner 2026-11-26, spec 6.70 3)
    bool carry_step_ = true;        // plan 29 task 2: set_carry_step()
    std::atomic<bool> auto_exposure_{false};   // spec 6 item 76 (P11-R7); app.json "auto_exposure"; atomic: the film thumbnails' workers read it (thumb_ae)
    // The settings the screen shows for one that came out of the History or a record: its auto_exposure is the switch's
    RenderSettings live(RenderSettings s) const { s.auto_exposure = auto_exposure_; return s; }
    // P25c-R11: the open photo's Exposure follows the meter now: the switch on and the History's current entry automatic
    bool metering() const { return auto_exposure_ && history_.current().auto_exposure; }
    // An automatic history entry with a film and no ae_ev yet (0): the switch turned on needs the photo metered (P25c-R8)
    bool needs_metering() const;
    void mark_edited_with_ae();   // a step was made while on: the catalog says so (set_edited_with_ae)
    // The film the loader metered at this open (the settings' film and camera filter then): its on_ae value is for it
    std::pair<std::string, std::string> ae_loader_key_;
    std::shared_ptr<const AePreview> ae_preview_;   // ae_preview()
    bool scene_asked_ = false;     // this photo's preview was asked of the loader for the scene plot
    std::optional<std::pair<CurveSet, double>> scene_key_;   // what the scene backdrop shows, for the preview below
    uint64_t scene_for_gen_ = 0;   // ae_preview_gen_ of the preview the backdrop shows (final review M8: a counter, not a pointer: a new preview can reuse a freed address)
    uint64_t ae_preview_gen_ = 0;  // counts every change of ae_preview_ (set_ae_preview)
    void set_ae_preview(std::shared_ptr<const AePreview> p) { ae_preview_ = std::move(p); ++ae_preview_gen_; }
    // Final review I2: the film cards' metering belongs to the lens key it was made at; when that changes it is dropped and the preview
    // asked again once per key (`want`: the film strip is shown)
    void sync_ae_cards(bool want);
    std::optional<LensCorrection> ae_cards_lens_, ae_asked_lens_;
    std::shared_ptr<const LoadedPhoto> decoded_;   // this generation's decode (PhotoInfo::photo), null before it
    bool waiting_ae_ = false;   // the loader meters this new photo: its on_ae settles the start and the pending steps
    std::optional<RenderSettings> load_shown_;   // what this generation's Load frame rendered (review M4)
    bool fresh_ = false;   // the open photo's automatic entries with no ae_ev are to be metered (no record at its open, or the switch on and such an entry): on_photo / on_ae meter them
    // The lowest step index committed while the photo had no preview yet (on_photo meters from there); none: no step.
    // ponytail: a fold past kMaxSteps meanwhile shifts the steps under it by one (a second pending step then missed);
    // count folds if 1,000-step photos are edited while they decode.
    std::optional<size_t> pending_from_;
    bool posted_ = false;   // a Drag or Release of this generation was posted since the open (its Load's settings gone)
    std::atomic<OutputGamut> gamut_{OutputGamut::Oklch};   // P10-R2: output_gamut(); atomic: the film thumbnails' workers read it
    std::optional<OutputGamut> gamut_option_;     // set_gamut_option's (self-tests)
    ViewState view_;
    ViewMarks marks_;   // set_view_marks'; view_.marks is it with the UI colour path's colours
    // P11-R17: the zoom text on screen (empty: none), the zoom it names (zoom_key) and the timer that
    // takes it off
    std::wstring zoom_text_;
    double zoom_shown_ = 0;
    double zoom_key() const { return !view_.one_to_one ? 0 : view_.fill ? -1 : view_.zoom; }   // 0 fitted, -1 filled
    QTimer* zoom_timer_ = nullptr;
    double click_zoom_ = 1;   // P8-R28: zoom_to's last; app.json "click_zoom"
    // spec item 154: the Navigator header's third button is the last zoom chosen beside 100 %; the first Fit or Fill, whichever was last
    double slot_zoom_ = 3;
    bool base_fill_ = false;
    std::array<QAction*, 14> zoom_actions_{};   // View › Zoom ▸ and the header's arrow: Fit, Fill, then kZoomLevels
    QAction* fill_action_ = nullptr;            // View › Fill
    QMenu* zoom_menu_ = nullptr;
    std::optional<std::pair<double, double>> carry_centre_;   // the centre as shares of the last photo, for the next one's size (on_size)
    InfoOverlay info_overlay_ = InfoOverlay::Off;   // P8-R29; app.json "info_overlay"
    ExportSettings export_settings_;                    // plan 30 task 1; app.json "export" (the template, colour space, resize, keep grain, default path, open folder and the rest)
    ExportWatermark export_watermark_;                  // plan 16b task 3; app.json "export_watermark"
    ExportPresetStore export_presets_{std::filesystem::path{}};   // plan 30 task 1; export_presets_path
    bool open_after_export_ = false;                    // the export queued by export_chosen is to be shown in Explorer when written
    bool export_blocks_ = false;                        // plan 31 task 7: that export is not in the background: the app takes no input until it is written
    bool confirm_remove_ = true;                        // owner 2026-12-14; app.json "confirm_remove_from_catalog": Remove from Catalog asks first
    // plan 15c task 5: crop mode. crop_: the box and its anchor on screen (a drag's live state, else settings_.geometry); crop_entry_: the geometry at entry
    // (Esc); crop_drag_: the held press (the handle, the box at the press, the pressed point in device px, whether it moved); the angle slider's base
    // (the geometry the series of angle changes started from) and its last result; the aspect, lock and custom W : H (app.json)
    struct CropGesture {
        CropHit hit;
        CropState start;
        QPointF from;
        QPointF last;
        bool moved = false;
    };
    bool crop_on_ = false;
    bool crop_temp_ = false;   // crop mode was turned on by a drag of the Angle slider outside it (final review F3): it ends at that drag's let-go
    CropState crop_;
    Geometry crop_entry_;
    size_t crop_entry_pos_ = 0;   // history_.position() at entry: Esc after an undo past it makes no step (final review F5)
    std::optional<CropGesture> crop_drag_;
    Geometry angle_base_, angle_result_;
    bool angle_known_ = false;
    bool angle_held_ = false;   // plan 25a (P25a-R6): the last crop_angle change was a drag (the slider or the rotate gesture held)
    QTimer* straighten_timer_ = nullptr;   // P25a-R6: the grid stays kStraightenHold after the angle's last change
    static constexpr int kStraightenHold = 500;   // ms
    AspectPreset crop_aspect_ = AspectPreset::Original;
    bool crop_lock_ = true;
    double crop_cw_ = 3, crop_ch_ = 2, as_shot_aspect_ = 0;   // as_shot_aspect_: raw::read_info's, the open photo's (0: none)
    QAction *crop_lock_action_ = nullptr, *crop_done_action_ = nullptr, *crop_cancel_action_ = nullptr, *crop_swap_action_ = nullptr;   // A, Enter, Esc, X: on only in crop mode
    int sw() const { return shown_size().width(); }
    int sh() const { return shown_size().height(); }
    void end_crop(bool post);   // crop mode off (a held drag ends as its let-go first); post: the screen's Release and cards again
    void sync_crop();           // crop_ from settings_.geometry
    std::optional<CropMarks> crop_marks() const;
    double crop_ratio() const;   // the lock's ratio for the drags (0: free)
    // plan 21 task 5: the Guided tool. guide_drag_: the held press (New: a guide being drawn; Move: an end taken; Select: a line pressed), the guides and the transform at
    // the press (T^-1 of every move is through this one), the pressed frame px, the device px of the press and of the last move.
    struct GuideGesture {
        enum class Kind { New, Move, Select } kind = Kind::New;
        int index = -1;
        GuideHit end = GuideHit::None;
        std::vector<GuideLine> start;
        Transform t;
        Vec2 from_px{}, to_px{};
        QPointF from, last;
        bool moved = false;
    };
    bool guide_on_ = false;
    int guide_sel_ = -1;
    std::optional<GuideGesture> guide_drag_;
    bool frame_mode() const { return crop_on_ || guide_on_; }   // the screen shows the turned frame (view_geometry): crop mode or the Guided tool
    void end_guide(bool post);   // the Guided tool off (a held gesture ends as its let-go); post: the screen's Release and cards again
    std::optional<GuideMarks> guide_marks_now() const;
    Qt::CursorShape guide_cursor_at(const std::optional<QPointF>& device) const;
    void commit_guides(const std::vector<GuideLine>& guides, const char* control, bool dragging);   // the guides as the settings' (the panel, the screen, a step at the let-go)
    void guide_notice();   // the info line: the hint, or that the guides cannot straighten the photo
    QAction *guide_tool_action_ = nullptr, *guide_done_action_ = nullptr, *guide_cancel_action_ = nullptr, *guide_delete_action_ = nullptr;   // Shift+T; Enter, Esc, Delete: on only in the tool
    // plan 24 task 8: Masking mode. K, M, Shift+M are always on; Enter, Esc, Delete and O on only in the mode (O takes the guide's key while it lasts)
    bool mask_on_ = false;
    bool mask_overlay_pref_ = false;
    int mask_hover_ = -1;           // the mask whose panel row the mouse is over
    int mask_view_posted_ = -1, mask_view_jobs_ = 0;
    std::optional<MaskMarks> mask_marks_posted_;
    std::vector<std::array<float, 4>> mask_segments_;
    QTimer* mask_timer_ = nullptr;
    QAction *mask_brush_action_ = nullptr, *mask_linear_action_ = nullptr, *mask_radial_action_ = nullptr;
    QAction *mask_done_action_ = nullptr, *mask_cancel_action_ = nullptr, *mask_delete_action_ = nullptr, *mask_overlay_action_ = nullptr;
    void end_mask(bool post);       // the mode off (post: the screen's Release and the View again)
    void refresh_mask_view();       // the overlay rule changed: the View, and a render job when the mask to keep changed
    void mask_delete_selected();    // Delete: the selected part, else the selected mask
    // plan 24 task 10 (P24-R11, R13): the linear and radial gradients' handles. The canvas's frame-mode mouse (set_crop) is on while the mode lasts.
    // A press takes a handle of the selected gradient part (the pin, an end, a radius, the rotate ring), else a drag makes a new gradient (the
    // panel's prepared tool, a new mask or a part joined to the selected one). Every move is a Drag frame of the settings it makes; the let-go is
    // one step: "mask_linear" / "mask_radial" (a new gradient) or "mask_move" (a handle), none when nothing changed.
    struct MaskGesture {
        bool create = false;       // New: a new mask (else a part of `mask`); Edit: unused
        bool edit = false;         // a handle of part `part` of mask `mask`; else a new gradient of `tool`
        MaskTool tool = MaskTool::Linear;
        MaskHit hit = MaskHit::None;
        Join join = Join::add;
        int mask = -1, part = -1;
        MaskPart start;            // Edit: the part at the press
        RenderSettings base;       // the settings at the press
        MaskMap map;
        Vec2 from_px{}, to_px{};   // the picture's px
        QPointF from, last;        // device px
        bool shift = false, moved = false;
        // plan 24 task 11 (P24-R6, R8): a brush stroke. It goes into part `part` (into), else into a new brush part joined by `join` (a new mask when
        // create). The stroke is immutable: each point added is a new StrokeRef, the points before kept (the planes stamp only the new dabs).
        bool brush = false, into = false;
        std::optional<StrokeRef> stroke;
    };
    std::optional<MaskGesture> mask_drag_;
    // plan 24 task 11: the brush (P24-R11, R12). brush_fresh_: the brush was prepared (K, a button's menu), so the next stroke makes the new mask or
    // part the preparation asked for, then strokes go into it; otherwise a stroke goes into the selected brush part, else a new add brush part of
    // the selected mask, else a new mask (R8). Space held: a press drags the view (mask_pan_: the last device px). The cursor is two circles.
    bool brush_fresh_ = false;
    bool space_held_ = false;
    std::optional<QPointF> mask_pan_;
    int wheel_rest_ = 0;             // the wheel's angle delta not yet a whole notch
    bool cursor_posted_ = false;     // the last View carried the brush cursor
    QAction *brush_smaller_action_ = nullptr, *brush_bigger_action_ = nullptr, *feather_less_action_ = nullptr, *feather_more_action_ = nullptr,
            *brush_ab_action_ = nullptr;   // [ ] Shift+[ Shift+] /: on only in the mode
    bool brush_cursor_on() const;   // the brush cursor is drawn: the mode, the brush prepared, the mouse over the canvas, no Space, no handle under it
    std::vector<std::array<float, 4>> brush_cursor_segments_now() const;
    void brush_step(int size_steps, int feather_steps);   // [ ] the wheel, Shift+[ ]: the set the next stroke uses (the eraser's while Alt is held)
    void brush_changed(const BrushSets& b, bool dragging);   // the panel's or a key's change: kept, the cursor redrawn, saved (not while a row is held)
    bool brush_press(MaskGesture& g, Vec2 px);   // a press of the brush: where the stroke goes and its first point; false: none
    void mask_press(QPointF device);
    void mask_move(QPointF device);
    void mask_release(QPointF device);
    bool mask_point(QPointF device, Vec2& px, double& unit) const;   // the picture's px under a device px (not clamped) and the picture px one device px covers
    MaskMap mask_map_now() const;
    const MaskPart* mask_selected_part() const;   // the selected part of the selected mask in the settings; nullptr when none
    std::vector<std::array<float, 4>> mask_handle_segments() const;
    Qt::CursorShape mask_cursor_at(const std::optional<QPointF>& device) const;
    RenderSettings mask_gesture_settings(const MaskGesture& g) const;   // g.base with the gesture applied
    void commit_masks(const MaskGesture& g, bool dragging);   // g applied: shown, posted, one History step at the let-go
    static const char* mask_step_id(const MaskGesture& g);   // the History id the gesture's let-go makes
    // plan 21 (P21-R6): t != nullptr: the transform moves in the same step (rotate and flip carry it)
    void commit_geometry(const Geometry& g, const char* control, bool dragging = false, bool nudge = false, const Transform* t = nullptr);
    std::optional<bool> alt_for_test_;
    std::optional<bool> shift_for_test_;
    // plan 21b (P21b-R7): the lines of the open photo's decode, the key of what they were found in
    struct UprightLines {
        uint64_t generation = 0;
        LensCorrection lens;   // effective()
        int turn = 0;
        bool mirror = false;
        std::vector<GuideLine> lines;
    };
    std::optional<UprightLines> upright_lines_;
    int upright_line_runs_ = 0;
    UprightTimes upright_times_;
    bool alt_held() const;
    Geometry angle_geometry(double angle);
    void show_crop_view();
    bool crop_point(QPointF device, double& x, double& y, double& k) const;
    CropHit crop_hit_at(const std::optional<QPointF>& device) const;   // the held gesture's, else the one under the pointer (None: off the canvas)
    LutChoice lut_last_;   // plan 15 task 3: the LUT window's last size and spaces (app.json "lut_size", "lut_input_space", "lut_output_space")
    ExifSummary exif_;   // the current photo's PhotoInfo::exif (on_photo; cleared by open_photo and load_failed)
    bool exif_known_ = false;      // on_photo came for the open photo: an empty exif_.taken is then the file's
    bool no_time_said_ = false;    // the info line said "No capture time" for the open photo
    bool overlay_sent_ = false;   // send_overlay's last picture had pixels (else none is on screen)
    int img_w_ = 0, img_h_ = 0;   // the current photo's oriented size (on_size, its one writer); 0 before
    uint64_t shown_ = 0;          // the newest generation whose photo has been on screen (photo_shown)
    QRgb outside_sent_ = 0;       // canvas_outside() as last sent to the GPU thread
    struct UiMonitor {   // what follow_monitor followed last
        display::MonitorInfo info;
        std::filesystem::file_time_type time{};   // the profile's
        friend bool operator==(const UiMonitor&, const UiMonitor&) = default;
    };
    std::optional<UiMonitor> ui_monitor_;
    enum class Export { None, Queued, Running } export_ = Export::None;
    // plan 31 task 4: the run of export_photos
    struct BatchJob;                              // main_window.cpp
    std::unique_ptr<ExportProgress> progress_;    // the last run's window
    QTimer batch_timer_;                          // 100 ms while batch_ is there
    std::chrono::steady_clock::time_point screen_frame_{};   // the last frame for the screen, or input in Develop during a run: the run waits its turn
    uint64_t batch_serial_ = 0;
    bool quit_after_batch_ = false;               // "Stop and Quit": close() when the run has ended
    void batch_prepared(uint64_t serial);         // the same-name boxes, then the run
    void batch_tick();
    void batch_end(const BatchResult& r);         // the run is over (batch_ goes): the summary
    void batch_end_unstarted();                   // a run stopped before its BatchRun: nothing written
    void release_progress();                      // plan 31 task 7: progress_ stops blocking the app, where it is
    void stop_preparing_batch();                  // the catalog's records go: a run not yet started ends
    void cancel_batch();
    void reveal(const std::filesystem::path& file);
    QMetaObject::Connection screen_dpi_, screen_geometry_;   // the current screen's signals
    bool closing_ = false;                   // stop_rendering() has begun: a second close is ignored
    bool switching_ = false;                 // open_catalog: the new catalog's thumbnail cache is in, its photos not yet: no thumbnails are asked for
    std::shared_ptr<const BorderRing> border_ring_;   // plan 35: the film border drawn last, and what was asked for last
    BorderKey border_asked_;
    std::unique_ptr<BorderWorker> border_worker_;     // its answers are queued to this window
    std::unique_ptr<RenderThread> render_;   // declared before loader_, so it is destroyed after it
    std::unique_ptr<Loader> loader_;
    std::unique_ptr<BatchJob> batch_;   // after render_, whose jobs it posts
    struct AiControl;                 // plan 33 task 4, main_window.cpp: the pipe's questions and the pictures they wait for
    std::unique_ptr<AiControl> ai_;   // made when the switch is first on
    bool ai_control_ = false;
    bool ai_control_saved_ = false;   // app.json's: another OTARU window may have it on
    bool ai_control_unsaved_ = false, ai_catalogs_unsaved_ = false;   // the choice is not in app.json yet (the write failed): the next save writes it instead of reading the old one
    bool ai_all_catalogs_ = false;   // these two: as app.json has them now, also after another OTARU window changed it (read_ai_catalogs)
    std::vector<std::filesystem::path> ai_catalogs_;
    std::vector<std::wstring> network_places_;   // app.json "network_places"
    bool catalog_declined_ = false;              // the last open_catalog ended at the user's no to a network location
    void keep_network_places();                  // the open catalog's are this PC's own: the user said yes, or put the photos there
    bool network_places_agreed(const Catalog& c);
    std::wstring ai_catalog_;         // R15: what real_folder says of the open catalog, read when it opened
    std::string ai_refusal() const;   // R16: why a change cannot be made now; empty: it can
    // P11-R12: the cards. Declared after render_, so the AE worker is joined before it goes (stop_rendering too).
    std::unique_ptr<CardCache> card_cache_;
    bool cards_auto_ = true;     // set_card_requests
    bool cards_ready_ = false;   // this generation's Load frame came
    uint64_t photo_id_ = 0;      // photo_key(ref_) as a number (card_key's photo)
    std::optional<CardAsk> inflight_;
    std::map<uint64_t, CardFail> card_failed_;   // by card_key
    std::optional<CardStamp> card_stamp_;        // what the held pictures were made for
    // (film, camera filter) -> its metering, this photo (auto exposure on; the metering is through the filter, P13-R4)
    std::map<std::pair<std::string, std::string>, double> ae_cards_;
    bool ae_cards_started_ = false;
    std::string ae_cards_filter_;   // the camera filter the films were last asked to be metered for
    std::optional<RenderSettings> keys_for_;
    size_t keys_ae_ = 0;
    std::array<std::vector<uint64_t>, 2> keys_;  // [film, paper] by strip index; 0: not known yet (not metered)
    std::chrono::steady_clock::time_point quiet_until_{};
    QTimer card_timer_;
    std::jthread ae_worker_;
    // Final review M3: the last EditStore::on_error text (the write thread sets it, close_catalog reads it); before
    // edits_, so it outlives the store's last report
    std::mutex edits_error_mu_;
    std::wstring edits_error_;
    // P9-R26: the open catalog; before thumbs_ (and Task 8's records), so it goes after them: its lock is let go only
    // once the thumbnail workers (and the writing thread) have ended
    std::unique_ptr<Catalog> catalog_;
    std::unique_ptr<EditStore> edits_;   // P9-R11: the open catalog's edits_dir(); after catalog_, so it ends first
    // plan 14 task 5: after edits_ so it ends first (its worker reads the store); null without a catalog. Not marks_: that is
    // the viewer overlays.
    std::unique_ptr<EditedMarks> edited_marks_;
    std::unique_ptr<LibraryJournal> journal_ = std::make_unique<LibraryJournal>(std::filesystem::path{});   // open_catalog: the catalog's
    // plan 14b task 4: after edits_ and edited_marks_, so it ends first (its op reads the store)
    std::unique_ptr<LibraryWorker> worker_ = std::make_unique<LibraryWorker>();
    QTimer busy_timer_;                 // 100 ms while an op runs: show_busy
    Str busy_work_ = Str::WorkPasting;  // the running op's name
    BusyLine* busy_line_ = nullptr;     // the thin line at the window's bottom, for the film strip hidden
    std::optional<Copied> copied_;
    CopyMask copy_mask_ = look_mask();   // the last Copy Settings window's choice (app.json copy_sections)
    // P9-R8: last, so it goes first: its workers' callbacks may run until its destructor returns (Task 3)
    std::unique_ptr<ThumbCache> thumbs_;
    // plan 14c task 5: after thumbs_, so it ends first (its reader threads post to this window; ~FolderIndex joins them)
    std::unique_ptr<FolderIndex> index_;
    // plan 14b task 3: what the film thumbnails' hooks read from their workers (before film_, so it outlives them)
    std::atomic<bool> film_gate_{false};        // may_film_run() as of the last sync_film_gate()
    std::atomic<int64_t> film_quiet_{0};        // quiet_until_ (steady_clock ticks): nothing starts before it
    std::mutex open_mu_;                        // guards open_ref_, open_gen_: the open photo's identity, set with generation_
    std::optional<PhotoRef> open_ref_;          // ref_ while a photo is open (not failed), else none
    uint64_t open_gen_ = 0;                     // its generation_: the Thumb job of the open route carries it
    QTimer film_gate_timer_;                    // 100 ms: sync_film_gate (slider presses and let-gos have no event)
    QTimer film_settle_;                        // 300 ms single shot, restarted by each save of the open photo's record
    PhotoRef film_settle_ref_;                  // the photo that save was of
    std::vector<PhotoRef> film_dirty_;          // photos another photo's save changed since the last flush_film_changed
    // after thumbs_, edits_ and catalog_ in destruction order: film_ ends first (its workers read them), the store after it
    std::unique_ptr<FilmStore> film_store_;
    std::unique_ptr<FilmThumbs> film_;
    // plan 22 (R95-1..R95-3): the saved Standard Previews of the open catalog, made in make_film and let go in end_film (~ finishes
    // a pending write; the loader holds it only during a read). The Snap: 600 ms after a settled Load or Release frame of the open
    // photo (its settings the screen's, Fit, not crop mode or the Guided tool), restarted by a view change, stopped by a Drag frame, a
    // settings change and another photo; posted when may_film_run(), its reply written with standard_tag.
    std::shared_ptr<StandardStore> standard_store_;
    int standard_limit_gib_ = 10;                 // plan 22c: the limit the store is made with and the slider shows
    QSlider* standard_limit_slider_ = nullptr;    // Settings' row (a QWidgetAction); QLabel: its name and its value
    QLabel* standard_limit_name_ = nullptr;
    QLabel* standard_limit_value_ = nullptr;
    void choose_standard_limit(int gib);          // the slider's let-go: set_standard_limit_gib + app.json
    QTimer snap_settle_;
    std::optional<RenderSettings> full_shown_;   // the newest Load / Release frame's settings of this photo; none after a Drag frame
    uint64_t snap_gen_ = 0;                      // the generation the last Snap was posted for; 0 after end_film (its reply dropped)
};

// A critical box titled "OTARU" with `text` and one OK button, every text from the string table (no Qt standard button:
// no Qt translations are loaded, so its text would read English in Korean). Not shown. A load error, the usage error.
std::unique_ptr<QMessageBox> error_box(const QString& text, QWidget* parent);

// plan 28 task 3 (C13): why a relink pair was skipped, as the person reads it (the string table; every RelinkSkipWhy has one)
std::wstring relink_skip_text(RelinkSkipWhy why);

}  // namespace otaru::app
