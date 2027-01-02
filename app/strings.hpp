#pragma once
// Every user-visible string of the app, in English and Korean (design 7: screen language; P6-R15). One table in
// strings.cpp, one id per string. English is the default; the language is switched live from Settings.
#include <string>
#include <string_view>

namespace otaru::app {

enum class Lang { En, Ko };

enum class Str : int {
    AppName,
    TitleSeparator,   // "OTARU — <file name>"
    StatusReady,
    OpenTitle,
    FilterPhotos,   // + " (" + photo_patterns() + ")": the photos OTARU lists (library.hpp)
    FilterAll,
    ErrorUsage,
    ErrorLoad,             // + the decoder's message
    ErrorGpu,              // + the error text
    ErrorMonitorProfile,   // + the error
    StatusLutOff,          // P6-R6: Windows' automatic colour management or HDR is on, so OTARU's monitor LUT is off
    StatusDeviceLost,
    ErrorGpuMemory,   // P23b-R10: gpu::GpuMemoryShort (a mist over the GPU memory budget)

    // Export (P6-R9).
    ExportTitle,
    JpegQuality,
    StatusExporting,
    StatusSaved,   // + path + " (" + n + UnitMs + ")"
    UnitMs,
    ErrorExportExists,
    ErrorExportBusy,
    ErrorExportNoPhoto,
    ErrorExportNotLoaded,
    StatusExportCancelled,
    ErrorExport,   // + the error text
    ExportFormat,   // the export dialog (P7-R13)
    ExportFile,
    ExportBrowse,
    ExportJpeg,
    ExportTiff,
    ExportName,   // P8-R34: the Name row, its four token buttons
    TokenName,
    TokenFilm,
    TokenPaper,
    TokenDate,
    TokenCopy,     // plan 16 task 4: the {copy} button
    ReplaceTitle,   // P8-R33: the question when the name exists; ReplaceText's %1 is the file name
    ReplaceText,
    ReplaceButton,
    ErrorExportIsPhoto,

    // Adjustment panel (P6-R13): section titles in spec 12.2 order, then the rows of each section.
    SecExposure,
    SecWhiteBalance,
    SecFilmPrint,
    SecPrint,
    SecGrain,
    SecMist,
    SecHalation,
    ExposureEv,
    FilmExposureEv,
    Advanced,   // the small line under Film exposure (P8-R6 fix round 1)
    WbTemperature,
    WbTint,
    WbPresets,
    WbAsShot,   // the three white-balance buttons, in WbPreset order: use wb_preset_name()
    WbDaylight,
    WbTungsten,
    Film,
    Print,
    ScanFilm,
    PrintExposure,
    YFilter,
    MFilter,
    FilmFormat,
    On,
    Off,   // a toggle's state in a History step name (P8-R7)
    GrainAmount,   // P10-R3: a multiple of the film's RMS granularity
    GrainUniformity,
    GrainBlur,
    MistFamily,
    MistBlackProMist,   // the four mist families, in kMistFamilies order: use mist_family_name()
    MistProMist,
    MistGlimmerglass,
    MistCineBloom,
    MistStrength,
    MistSize,
    MistWarmth,
    HalationAmount,
    HalationSize,
    ErrorProfiles,      // + stock ids, ", "
    ErrorProfileList,   // + the error text
    UnitMm,             // after a film format: "35 mm"
    UnitEv,             // the slider units, after the number in the value box (P8-R6): "+0.30 EV"
    UnitK,
    UnitPx,
    NoValue,            // a white-balance readout before a photo is loaded

    // Settings (P6-R15).
    Settings,
    Language,
    LanguageEnglish,   // the two language names read the same in both languages
    LanguageKorean,
    MenuTheme,        // P8-R17: Settings › Theme and its two themes (in Korean the owner's own words)
    ThemeDarkGray,
    ThemeLightGray,
    MenuSurround,    // owner 2026-12-25: the same five as a submenu of a photo's menu in the viewer
    SurroundBlack,   // P8-R19: the canvas's right-click menu, in theme::Surround order
    SurroundWhite,
    SurroundDarkGray,
    SurroundMediumGray,
    SurroundLightGray,
    ErrorConfigSave,   // app.json (P7-R15) could not be saved + the error; P8-R35: no longer lists what it keeps

    // Menus and the mode switch (P7-R8, P7-R9).
    MenuFile,
    MenuEdit,
    MenuView,
    MenuHelp,
    ActOpenPhoto,
    ActExport,
    ActExit,
    ActUndo,
    ActRedo,
    ModeLibrary,   // Act::Library's text: the top bar's Library half (P9-R15; the Loupe action's icon text before)
    ActLoupe,
    ActDevelop,
    ActFit,
    ActActualSize,
    ActZoom300,   // P8-R28: the Navigator header's third button, until another zoom is chosen (spec item 154)
    ActFill,      // spec item 154: View › Fill
    MenuZoom,     // View › Zoom ▸, the menu beside the third button
    ActInfoOverlay,   // P8-R29: View › Info Overlay (I)
    ActCarrySettings,   // P8-R35: Settings › Carry Settings to Next Photo
    ActWithoutFilm,
    ActLeftPanel,
    ActRightPanel,
    ActSidePanels,
    ActAbout,
    AboutText,   // licences and credits; the version is CMake's PROJECT_VERSION
    Ok,          // dialog buttons: no Qt translations are loaded, so Qt's standard buttons would read English
    Cancel,

    // Left panel (P7-R8, P7-R14).
    SecNavigator,
    SecHistory,     // P8-R7
    HistoryStart,   // its bottom row, position 0
    HistoryEarlier,   // that row once the oldest steps folded into it (History::folded)

    // The info line's sentence (P8-R8).
    InfoDeveloped,
    InfoDeveloping,
    InfoScanned,   // in the paper's place when the film is scanned (scan_film)
    InfoPreparingMist,   // P8-R31: the change piece while a mist type is made ready, + " · " + its name

    // The scopes card (P8-R15): its three scopes, then the waveform's three modes.
    ScopeHistogram,
    ScopeWaveform,
    ScopeVector,   // P15-R9: the third scope
    WaveLuma,
    WaveRgb,
    WaveParade,
    // The waveform's scale (P8-R23), in WaveScale order.
    ScaleTenBit,
    ScalePercent,

    // Sources and browsing (plan 9 task 4: P9-R6, P9-R7, P9-R20, P9-R22).
    ActOpenFolder,     // File › Open Folder… (Ctrl+O)
    MenuRecent,        // File › Recent Folders ▸
    RecentEmpty,       // its one disabled entry while it lists none
    OpenFolderTitle,   // the folder dialog's title
    ActPrevPhoto,      // Left, Right: the window's own actions (no menu)
    ActNextPhoto,
    StatusNoPhotos,    // a folder, a drop or a choice with no photo in it: the source and the title stay
    ErrorFolder,       // + the folder's path

    ProjectLabel,   // P9-R25: the menu bar's app name at its left (the owner's Figma), not a menu

    // The film strip (plan 9 task 5, P9-R14).
    ActFilmstrip,     // View › Filmstrip (F6)
    ActAllPanels,     // View › All Panels (Shift+Tab): the side panels and the film strip together
    StripPhotos,      // the strip's head: "%1" the source's photo count (count_text)
    StripPhoto,       // the same for a one-photo source (Task 6: "1 photo")
    StripSelected,    // the strip's head when two or more are selected (P14-R8): "%1" their count
    ThumbNoPreview,   // a cell whose photo has no thumbnail
    ThumbShowInExplorer,   // the strip's and grid's cell menu (owner 2026-11-26, spec 6.70 3): its second entry
    ThumbCopyPath,         // and its last

    // The catalog (plan 9 task 6b, P9-R26).
    ActNewCatalog,         // File › New Catalog…; also a start box button
    ActOpenCatalog,        // File › Open Catalog…; also a start box button
    MenuRecentCatalogs,    // File › Open Recent Catalog ▸
    RecentCatalogsEmpty,   // its one disabled entry while it lists none
    NewCatalogTitle,       // the save dialog's title
    OpenCatalogTitle,      // the folder dialog's title
    FilterCatalog,         // the save dialog's filter
    CatalogMissing,        // + the catalog's path; the five in CatalogFault order (open_catalog picks one by fault)
    CatalogLocked,
    CatalogUnreadable,
    CatalogNewer,
    CatalogNotCatalog,
    CatalogUseDefault,   // the start box's buttons, with ActNewCatalog and ActOpenCatalog
    CatalogQuit,
    CatalogNetworkAsk,    // %1: the network locations a catalog names that this PC has not used, one a line
    CatalogNetworkOpen,
    CatalogNotOpened,     // + the catalog's path
    StatusCatalog,      // + the catalog's name, on the info line once it is open
    ErrorCatalogSave,   // catalog.json could not be written + the error
    CatalogNoDocuments,   // fix round 1 (M4): the start box when Windows gives no Documents folder (no path follows)
    CatalogNotNamed,      // fix round 1 (M4): NotCatalog for a folder whose name lacks .otaru, + the path
    // The per-photo records (plan 9 task 8, P9-R11, F28).
    ErrorEditsRead,     // + RecordError's text: the photo's record cannot be read; it is not saved this run
    ErrorEditsSave,     // + EditStore::on_error's text (its kEditsOtherWindow end as EditsOtherWindow)
    EditsOtherWindow,   // kEditsOtherWindow in the language shown
    // The grid (plan 9 task 9, P9-R15, P9-R22).
    ActGrid,      // View › Grid (G)
    ActRowUp,     // Up, Down in the grid: the window's own actions (no menu)
    ActRowDown,
    // The output gamut (plan 10 task 7b, P10-R2): Settings › Output gamut ▸ and its two entries
    MenuOutputGamut,
    GamutOklch,   // plan 29 task 3 (decision 7): "Smooth (recommended)"
    GamutCam16,   // "Classic"
    GamutOklchTip,   // the entries' tooltips: what the choice does to colours outside the colour space
    GamutCam16Tip,
    // The export colour space (plan 10 task 7c, P10-R23): the export dialog's row and its four entries in ExportSpace
    // order (the names read the same in both languages)
    ExportColorSpace,
    SpaceSrgb,
    SpaceDisplayP3,
    SpaceAdobeRgb,
    SpaceProPhoto,
    // Auto exposure (plan 11 task 4, P11-R7): Settings › Auto Exposure (one switch for every photo, spec 6 item 76); the exposure row's small line
    // "Auto" (plan 25c P25c-R3: no number, the slider shows it) while the shown exposure is a metered value
    ActAutoExposure,
    ExposureAuto,
    // The curve editor (plan 11 task 5, P11-R6): the two sections, the channel tabs' words (RGB, R, G, B are the same in
    // both languages and drawn as they are), the mode switch, the four regions, the readout's words and the reset
    SecSceneCurve,
    SecToneCurve,
    CurveLuma,
    CurveRed,
    CurveGreen,
    CurveBlue,
    CurvePoint,
    CurveParametric,
    CurveHighlights,
    CurveLights,
    CurveDarks,
    CurveShadows,
    CurveIn,
    CurveOut,
    CurveResetChannel,
    DirCouplers,   // plan 11 task 6 (P11-R10): the Film & paper slider
    // plan 11 task 6b (P11-R23): the DIR switch, the "DIR advanced" fold and its 20 rows' names, the micrometre unit
    DirActive,
    DirAdvanced,
    DirSameLayer,
    DirInterlayer,
    DirGammaR,
    DirGammaG,
    DirGammaB,
    DirGammaRG,
    DirGammaRB,
    DirGammaGR,
    DirGammaGB,
    DirGammaBR,
    DirGammaBG,
    DirDonorR,
    DirDonorG,
    DirDonorB,
    DirReceiverR,
    DirReceiverG,
    DirReceiverB,
    DirDiffusion,
    DirTail,
    DirTailWeight,
    UnitUm,
    // plan 11 task 8 (P11-R12): the card shelves
    ShelfNegative,
    ShelfSlide,
    ShelfCine,
    ShelfPaper,
    ShelfPrintFilm,
    // The viewer overlays (plan 11 task 10, P11-R14, P11-R18): View's five submenus and four commands; the guides' names
    // (Off first, then guide_segments' seven in Guide order); the colours (kGuideColours' order)
    MenuComposition,
    MenuAspect,
    MenuOverlayColour,
    MenuOverlayOpacity,
    MenuMaskOpacity,
    ActOverlayNext,
    ActOverlayTurn,
    ActClipping,
    ActBeforeAfter,
    ActImageWipe,       // View > Image Wipe (Ctrl+W), owner 2027-01-01
    MenuWipe,           // View > Wipe Style, its four in WipeKind's order
    WipeHorizontal,
    WipeVertical,
    WipeDiagonal,
    WipeMix,
    WipePreparing,      // B is being developed
    WipeFailed,         // a prefix, as ErrorExport
    OverlayOff,
    GuideThirds,
    GuideGoldenRatio,
    GuideGoldenSpiral,
    GuideDiagonal,
    GuideHarmonic,
    GuideGrid,
    GuideCentre,
    ColourWhite,
    ColourGray,
    ColourBlack,
    ColourRed,
    ColourYellow,
    ColourCyan,
    // plan 12 task 6 (P12-R8): the Basic section, its ten sliders (in the panel's order) and the section's reset (the
    // button's tip and the History name's last word)
    SecBasic,
    EditBrightness,
    EditContrast,
    EditHighlights,
    EditShadows,
    EditWhites,
    EditBlacks,
    EditTexture,
    EditClarity,
    EditVibrance,
    EditSaturation,
    SectionReset,
    // plan 12 task 7 (P12-R8, R9): the Color Mixer section: its title, "HSL" (the History names' first word), the three tabs
    // and the eight colours (kHslNames order)
    SecColorMixer,
    Hsl,
    HslHue,
    HslSaturation,
    HslLuminance,
    HslRed,
    HslOrange,
    HslYellow,
    HslGreen,
    HslAqua,
    HslBlue,
    HslPurple,
    HslMagenta,
    // plan 12 task 8 (P12-R10): the Color Grading section: its title, the five view buttons' words (3-Way, then a wheel
    // each in the wheel order shadows, midtones, highlights, global), Blending and Balance. The wheels' Luminance rows are
    // labelled HslLuminance.
    SecColorGrading,
    GradeThreeWay,
    GradeShadows,
    GradeMidtones,
    GradeHighlights,
    GradeGlobal,
    GradeBlending,
    GradeBalance,
    GradeLowsShort,   // the view row's short words (five equal cells must fit the card, measured): Lows, Mids, Highs, All
    GradeMidsShort,
    GradeHighsShort,
    GradeAllShort,
    // plan 12 task 9 (P12-R7, R8): the Color Mixer's Point Color block: its title (and the History names' first words), the
    // eyedropper button, the History names' "Add" and "Remove", the fold of the three ranges and their names, the note
    // for a grey pick, and the line while the eyedropper waits for a click
    SecPointColor,
    PointAddButton,
    PointAdd,
    PointRemove,
    PointRange,
    PointHueRange,
    PointSatRange,
    PointLumRange,
    PointNotColored,
    PointPicking,
    PointDropped,   // a pick that read nothing (the picture changed, the GPU was busy): the note asking for another click
    // plan 13 task 5 (P13-R6, R10): the B&W shelf (after Print Film, so the shelves run Negative, Slide, Cine, B&W and Paper,
    // Print Film, B&W), the camera filter (its label and the six names in kCameraFilters order: use camera_filter_name()), the
    // two development-time rows and their unit
    ShelfBw,
    CameraFilter,
    CameraFilterNone,
    CameraFilterX0,
    CameraFilterX1,
    CameraFilterY2,
    CameraFilterYa3,
    CameraFilterR1,
    FilmDevelopment,
    PrintDevelopment,
    UnitMin,
    // film None (P-N7): the film box's first item and the card in front of the film cards; the info line's words (P-N1)
    FilmNone,
    InfoNoFilm,
    // Task 4 (P-N8): the right panel's Reset button and the History step it makes ("reset")
    ResetPhoto,
    // plan 13b (P13b-R12, R13): the paper grade row, the card source tags (Fotufilm, SpektraLab: proper names, the same in both
    // languages) and their tooltips
    PaperGrade,
    SourceFotufilm,
    SourceSpektraLab,
    SourceFotufilmTip,
    SourceSpektraLabTip,
    SourceNegs,       // plan 15d (P15d-R12): the negs folder's tag and its tooltip
    SourceNegsTip,
    SourceOtaru,      // the films made with tools/films (data/otaru)
    SourceOtaruTip,

    // plan 14 task 5 (P14-R3, R4, R10): copy and paste, library steps
    CopyTitle,             // the Copy Settings window's title; Edit > Copy Settings (Ctrl+Shift+C)
    CopyBundleBefore,      // the window's three headings
    CopyBundleFilm,
    CopyBundleAfter,
    CopyPartAuto,          // plan 29 task 1: the Exposure parts' boxes (Film exposure, Temperature and Tint are the panel's row names)
    CopyPartExposure,
    CheckAll,
    CheckNone,
    CopyButton,
    ActCopyDialog,         // Edit > Copy Settings… (Ctrl+C)
    ActPasteSettings,      // Edit > Paste Settings (Ctrl+V); also the History step "paste_settings" (StepPaste says the same)
    ActPasteToSelected,    // Edit > Paste to Selected (Ctrl+Shift+V)
    ActSelectAll,          // Edit > Select All (Ctrl+A)
    ActSelectNone,         // Edit > Select None (Ctrl+D)
    StatusNothingCopied,
    StatusPasting,
    StatusPasted,          // "%1" photos changed, "%2" unchanged
    StatusPasteSkipped,    // appended to it: "%1" photos whose record could not be read
    StatusUndone,          // "%1" photos taken back, "%2" skipped (changed since)
    StatusRedone,
    ErrorJournalWrite,     // + the error: the library steps' file could not be saved
    ErrorJournalRead,      // + the error: the library steps' file cannot be read; undo of pasted groups lasts this run only
    StepPaste,

    // plan 14 task 6 (P14-R5, R6, R7, R10): the catalog flow
    ActSaveCatalog,        // File > Save Catalog (Ctrl+S)
    ActSaveCatalogAs,      // File > Save Catalog As…
    ActImport,             // File > Import… (Ctrl+Shift+I)
    ActShowCatalogPhotos,  // File > Show Catalog Photos
    CatalogLocation,       // + the catalog's full path: File's first line (disabled)
    StatusImported,        // "%1" new, "%2" already there
    StatusCatalogSaved,    // + "14:32" (saved_text): the info line after Save Catalog
    StatusSavedAs,         // + the new catalog's name, after Save Catalog As…
    ErrorCatalogSaveAs,    // + why: the copy failed; nothing changed
    StatusFileChanged,     // a listed photo's file changed since it was added: the list has its new size and time
    StatusStartPhotoMissing,   // plan 16b task 4d: the start's photo could not be loaded; the next one that can is shown
    // Spec 6 item 76: the Auto Exposure switch's questions (title: ActAutoExposure) and their buttons
    AutoExposureOnQuestion,
    AutoExposureOffQuestion,
    TurnOn,
    TurnOff,

    // plan 14b task 4 (P14b-R7, R16): a library op on the worker thread
    StatusBusy,            // "%1" photos done, "%2" in all: the info line when an input is refused
    WorkPasting,           // the bar's text; "%1" is the percent
    WorkUndoing,
    WorkRedoing,

    // plan 14b task 5 (P14b-R9): the History rows of a photo info change
    StepRating,
    StepFlag,
    StepLabel,

    // plan 14b task 6 (P14b-R10): rating, flag and color label - the Photo menu, the info line's words, the bar's text
    MenuPhoto,             // the Photo menu
    MenuSetRating,         // Photo > Set Rating ▸
    MenuSetFlag,           // Photo > Set Flag ▸
    MenuSetLabel,          // Photo > Set Color Label ▸
    ActRating0,            // 0 (no stars) to 5, in this order
    ActRating1,
    ActRating2,
    ActRating3,
    ActRating4,
    ActRating5,
    ActFlagPick,           // P
    ActFlagReject,         // X
    ActFlagNone,           // U
    ActLabelRed,           // 6 - 9, then Purple (menu only), then none: also the names the info line says
    ActLabelYellow,
    ActLabelGreen,
    ActLabelBlue,
    ActLabelPurple,
    ActLabelNone,
    StatusRated,           // "%1" the stars, "%2" the photos ("3 photos")
    StatusRatingCleared,   // "%1" the photos
    StatusFlagged,         // "%1" Picked / Rejected, "%2" the photos
    StatusFlagCleared,
    StatusLabelled,        // "%1" the label, "%2" the photos
    StatusLabelCleared,
    StatusMetaUnchanged,   // "%1" the photos that already had it
    WorkRating,            // the bar's text; "%1" is the percent

    // plan 14b task 7 (P14b-R11, R12): filtering (the owner's word; Library > Filter)
    MenuFilter,            // Library > Filter ▸
    MenuFilterRating,      // Filter > Rating ▸
    FilterAtLeast,         // its operators: >=, <=, =
    FilterAtMost,
    FilterEqual,
    FilterEdited,          // the edited-state conditions
    FilterUnedited,
    ActFilterEnable,       // Enable Filters (Ctrl+L)
    ActFilterLock,         // Lock Filter
    ActFilterClear,        // Clear Filter; also the button where the photos would be
    StripHeadFiltered,     // the strip's head while filtered: "%1" the photos that match, "%2" all
    StripHeadFilteredOne,  // the same for a source of one photo
    StripFilter,           // "%1" the conditions (PhotoFilter::describe)
    StripReading,          // "%1" the photos whose info is read, "%2" all
    NoPhotosMatch,         // where the cells would be
    StatusFiltersNewer,    // library\filters.json is a newer OTARU's: read only, changes kept for this session

    // plan 14c task 1 (P14c-R2): a library op without a catalog does nothing and says so; the History names of Apply Preset and Reset Settings
    InfoNoCatalog,         // the info line: paste, info change, preset, reset, collection membership need a catalog
    StepApplyPreset,       // the History step "apply_preset"
    StepResetSettings,     // the History step "reset_settings"
    StepCarry,             // plan 29 task 2: the History step "carry_settings" (Carry Settings to Next Photo, an automatic paste)

    // plan 14c task 2 (P14c-R0, R3, R4): presets
    SecPresets,            // the left panel's Presets section
    ActSaveAsPreset,       // Photo > Save as Preset…; the section's + tooltip
    MenuApplyPreset,       // Photo > Apply Preset ▸
    PresetsNone,           // the submenu's one line that is not pressable
    PresetUpdate,          // the row's menu, its first entry: Update with Current Settings (the open photo's settings written over the preset)
    PresetRename,          // the row's menu: Rename…
    PresetNote,            // the row's menu: Note… (owner 2026-12-25)
    PresetDelete,          // the row's menu: Delete; the confirmation's button
    PresetDeleteQuestion,  // the confirmation: "%1" the preset's name
    PresetNameHint,        // the name field's placeholder (Save as Preset window)
    PresetSaveButton,      // the Save as Preset window's button (Copy in the Copy Settings window); the rename window's
    PresetSaveTitle,       // the Copy Settings window in preset mode
    StepNewPreset,         // the History names of the preset list's three steps (library steps without photos, "preset_list")
    StepRenamePreset,      // also the rename window's title
    StepDeletePreset,
    StepUpdatePreset,      // the History name of an Update with Current Settings
    StepMovePreset,        // owner 2026-12-25: a row dragged to another place
    StepRatePreset,        // its stars set in the row's menu
    StepNotePreset,        // its memo; also the memo window's title
    StatusPresetApplied,   // "%1" the preset's name, "%2" the photos changed, "%3" the number unchanged
    StatusNothingToSave,   // Save as Preset with no photo open
    StatusPresetsNewer,    // presets.json is a newer OTARU's: read only
    StatusPresetsUnreadable,   // presets.json exists but could not be read: read only this session
    WorkPreset,            // the bar's text; "%1" is the percent
    StatusListStepUndone,  // a preset list step taken back; "%1" its name (StepNewPreset ...)
    StatusListStepRedone,
    StatusListStepSkipped, // the list is not as the step expects: nothing changed; "%1" its name
    ErrorPresetsWrite,     // + the error: presets.json could not be saved

    // plan 14c task 3 (P14c-R0, R5..R7): collections
    SecCollections,                // the left panel's Collections section
    CollectionAllPhotos,           // the section's first fixed row (the catalog's photo list)
    ActNewCollection,              // Library > New Collection…; the section's + tooltip
    CollectionIncludeSelected,     // the New Collection window's check box
    CollectionCreateButton,        // the New Collection window's button
    MenuAddToCollection,           // Library > Add to Collection ▸ and the cell menu's
    ActRemoveFromCollection,       // Library > Remove from Collection (the source is a collection)
    CollectionsNone,               // the submenu's one line that is not pressable
    CollectionDeleteQuestion,      // the confirmation: "%1" the collection's name; the photos stay
    StepNewCollection,             // the History names of the collection list's three steps ("collection_list"); also the New Collection window's title
    StepRenameCollection,          // also the rename window's title
    StepDeleteCollection,
    StatusCollectionAdded,         // "%1" the collection, "%2" the photos added, "%3" already there
    StatusCollectionRemoved,       // "%1" the collection, "%2" the photos removed, "%3" not in it
    StatusCollectionListSkipped,   // a collection list step that does not fit the list now; "%1" its name
    ErrorCollectionsWrite,         // + the error: collections.json could not be saved
    StatusCollectionsUnreadable,   // opening a catalog whose collections.json is no collections file
    StatusCollectionsNewer,        // collections.json is a newer OTARU's: read only

    // plan 14c task 4 (P14c-R8, R9): Reset Settings and the top bar's more menu
    ActResetSettings,              // Photo > Reset Settings; the more menu's entry
    ActMore,                       // the top bar's ⋯ button: its tool tip and accessible name
    StatusReset,                   // the info line after Reset Settings: "%1" the photos changed, "%2" the number unchanged
    WorkReset,                     // the bar's text; "%1" is the percent

    // plan 14c task 5 (P14c-R11, R12): Library > Sort and the wait for the folder index
    MenuSort,                      // Library > Sort ▸
    ActSortName,                   // File Name
    ActSortTime,                   // Capture Time
    ActSortAsc,                    // Ascending
    ActSortDesc,                   // Descending
    WorkReading,                   // the bar's text while the folder index is read; "%1" is the percent

    // plan 14c task 6 (P14c-R13): the grid's header card
    GridCellSize,                  // the cell size slider's tool tip
    GridSquare,                    // the layout buttons' tool tips (owner 2026-12-29)
    GridMasonry,

    // plan 14c task 7 (P14c-R14): the Library right panel's Info section
    SecInfo,                       // the section's title
    InfoFileName,                  // its rows' labels
    InfoFormat,
    InfoCaptured,
    InfoCamera,
    InfoLens,
    InfoExposure,
    InfoSize,
    InfoSelected,                  // under the title while 2 or more photos are picked: "%1" the count (count_text)

    // plan 15 task 1 (P15-R6): the titles of the three marks groups (the copy dialog's boxes, the section's ↺ and its History row)
    SecBorder,
    SecDateStamp,
    SecLightLeak,

    // plan 15 task 3 (P15-R3, P15-R12): File > Export LUT... and its window
    ActExportLut,
    LutTitle,
    LutSize,
    LutInput,
    LutOutput,
    LutExposure,                   // "Exposure (EV)"
    LutNote,                       // the window's one line: what is baked
    SpaceRec709G24,
    SpaceDwg,
    FilterCube,
    StatusBakingLut,
    StatusLutWrote,                // + the file name
    ErrorLut,                      // + the error text
    ErrorLutPhotoFolder,           // the chosen path is in a photo folder

    // plan 15 task 6 (P15-R5, R6): the Light Leak, Date Stamp and Border sections' rows. The choices run in kLeakKinds, kStampFormats,
    // kStampCameras, kStampCorners and kBorderStyles order (controls.hpp), so a name is Str(first + index)
    LeakKind,
    LeakAmount,
    LeakSize,
    LeakNew,                       // the button; also the History step "New Leak"
    LeakRandom,
    LeakRollEnd,
    LeakBands,
    LeakWash,
    LeakHoles,
    LeakEdge,
    LeakStreaks,
    LeakWindow,
    LeakFront,
    StampCamera,
    StampFormat,
    StampCorner,
    StampSize,
    StampBrightness,
    StampFormatYmd,                // "'YY MM DD"
    StampFormatDmy,
    StampFormatYyyy,
    StampCameraT2,                 // kStampCameras order
    StampCameraBigMini,
    StampCameraAf600,
    StampCameraNatura,
    CornerCamera,
    CornerFlip,
    BorderStyle,
    BorderWidth,
    BorderNone,
    BorderBlack,
    BorderWhite,
    BorderFilm35,
    BorderFilm,
    BorderFilm120,
    BorderSlide,
    PaperWidth,                    // the width row's name with the film edge (its width is the paper's)
    UnitPercent,                  // after the border width: " %"
    StatusNoCaptureTime,           // the info line, once per photo, when the date stamp is on and the file has no capture time
    // The export dialog's Resize to Fit (plan 15b task 2, P15b-R1): the row, its four modes in ResizeMode order, the Resolution row and the units
    // (px, in, cm, mm in SizeUnit order, then ppi)
    ResizeToFit,
    ResizeOriginal,
    ResizeWidthHeight,
    ResizeLongEdge,
    ResizeShortEdge,
    ExportResolution,
    SizeUnitPx,
    SizeUnitIn,
    SizeUnitCm,
    SizeUnitMm,
    SizeUnitPpi,

    // Library's view icons and the two-photo Compare view (plan 15b task 3, P15b-R2)
    ActCompare,         // View > Compare (C) and the third icon's tooltip
    CompareReference, CompareDropHere,   // the left side without a reference; its name's prefix
    CompareNoPhoto,                      // the right side without a photo

    // plan 15c task 2 (P15c-R7, R11): the Crop & Rotate group's title (the copy dialog's box, the section's ↺ and its History row "<title> Reset")
    // and the History rows of its steps (the control names crop, crop_angle, crop_aspect, rotate_left, rotate_right, flip_horizontal,
    // flip_vertical, crop_cancel)
    SecCrop,
    StepCrop,
    StepCropAngle,
    StepCropAspect,
    StepRotateLeft,
    StepRotateRight,
    StepFlipHorizontal,
    StepFlipVertical,
    StepCropCancel,
    // plan 15c task 5 (P15c-R6, R9, R11): the section's rows (the aspect names in AspectPreset order), Photo > Reset Crop, the degree unit, and the
    // library step's texts ("%1" the photos changed, "%2" unchanged; "%1" the percent)
    ActResetCrop,
    CropAngle,
    CropAspect,
    AspectOriginal,
    AspectAsShot,
    Aspect1x1,
    Aspect4x5,
    Aspect5x7,
    Aspect2x3,
    Aspect16x9,
    AspectCustom,
    CropLockTip,
    CropSwapTip,
    UnitDeg,
    StatusOriented,
    WorkOrient,

    // plan 16 task 2 (P16-R6)
    StepVirtualCopy,       // the History step "virtual_copy"

    // plan 16 task 3 (P16-R6, R7)
    ActCreateVirtualCopy,  // Photo > Create Virtual Copy (Ctrl+')
    ActRemoveVirtualCopy,  // Photo > Remove Virtual Copy... (Delete)
    VirtualCopy1,          // "%1 virtual copy"
    VirtualCopies,         // "%1 virtual copies"
    StatusCopyCreated,     // "Created %1"
    StatusCopyRemoved,     // "Removed %1"
    StatusCopyOnly,        // Delete with a master among the photos
    CopyRemoveQuestion,    // the box
    CopyRemoveButton,
    WorkCopying,           // the bar's text

    // plan 16 task 4 (P16-R9)
    CopyName,              // "Copy %1": a copy's name after the file name

    // plan 16 task 6 (P16-R11)
    WbSelector,            // Photo > White Balance Selector (W), its History step "wb_pick"
    WbSelectorTip,         // the White Balance section's eyedropper button
    WbPickOutside,         // the info line: a click off the photo
    WbPickDark,            // ... a patch with no light to balance
    WbPickClamped,         // ... the light outside the sliders

    // plan 16b task 3
    ErrorWatermarkImage,        // the info line: the watermark PNG cannot be read (no export is started)
    ErrorExportTooLarge,        // the info line: Resize to Fit asks for a file larger than the export makes (kExportMaxPixels)

    // plan 16b task 4: the export dialog's Keep grain size and Watermark group
    ExportKeepGrain,            // the checkbox
    ExportKeepGrainTip,         // its tooltip
    ExportWatermark,            // the group's title (the header button that opens and closes it; plan 29 task 3)
    WmOn,                       // the header's check box (plan 29 task 3): the watermark is laid on this export
    ExportDefaultPath,          // plan 29 task 3 (decision 3): the check box beside the File row
    ExportDefaultPathTip,       // its tooltip
    ExportOpenFolder,           // plan 29 task 3 (decision 5): the check box at the dialog's foot
    WmChoose,                   // the button that opens the PNG file dialog
    WmNoFile,                   // the file's name label with no PNG chosen
    WmPngFilter,                // the file dialog's filter
    WmTopLeft,
    WmTopRight,
    WmBottomLeft,
    WmBottomRight,
    WmBottomCentre,
    WmPosition,                 // the row of the five places
    WmFromSide,                 // px from the left or right edge
    WmFromTop,                  // px from the top edge
    WmFromBottom,               // px from the bottom edge
    WmOpacity,

    // plan 16b task 5 (P16b-R12)
    ActNegative,                // View > Show Negative (N), the top bar's button
    InfoNegative,               // the info line: in the paper's place while the negative is shown

    // plan 18 task 1 (P18-R10, R11): the Calibration group's title (the copy dialog's box; the panel section comes with task 5)
    SecCalibration,

    // plan 18 task 5 (P18-R11): the panel rows and the History names of the scene adjustments (the Step* run in the order the controls' table uses)
    CalShadowsTint,
    CalRedHue, CalRedSat, CalGreenHue, CalGreenSat, CalBlueHue, CalBlueSat,                      // rows
    StepCalRedHue, StepCalRedSat, StepCalGreenHue, StepCalGreenSat, StepCalBlueHue, StepCalBlueSat,   // History
    EditDehaze,
    NoiseReduction,                                          // the fold header in Grain
    NrLuminance, NrDetail, NrContrast, NrColor, NrSmoothness,   // rows (Detail serves both Luminance and Color)
    StepNrLuminance, StepNrLumDetail, StepNrLumContrast, StepNrColor, StepNrColorDetail, StepNrColorSmooth,   // History

    // plan 19 task 1 (P19-R11): the Detail group's title (the copy dialog's box; the panel section comes with task 3)
    SecDetail,

    // plan 19 task 3 (P19-R12): the Detail rows (Detail's own row reuses NrDetail) and the History names
    SharpAmount, SharpRadius, SharpMasking,
    StepSharpAmount, StepSharpRadius, StepSharpDetail, StepSharpMasking,

    // plan 20 task 1 (P20-R11): the Lens group's title (the copy dialog's box and the panel section's head)
    SecLens,

    // plan 20 task 5 (P20-R14): the Lens Corrections rows and the profile line
    LensProfile, LensCa, LensDistortion, LensVignetting,
    LensInfoSony, LensInfoDng, LensInfoNone,
    // plan 20b task 5 (P20b-R12): the info lines of the three brands (the Sony and DNG ones are above), the Manual fold, its nine rows (the Distortion row reuses
    // LensDistortion) and the History names
    LensInfoOlympus, LensInfoPanasonic, LensInfoFujifilm,
    LensManual, DefringePurpleAmount, DefringePurpleHueLo, DefringePurpleHueHi, DefringeGreenAmount, DefringeGreenHueLo, DefringeGreenHueHi,
    LensVigAmount, LensVigMidpoint,
    StepManualDistortion, StepDefringePurpleAmount, StepDefringePurpleHue, StepDefringeGreenAmount, StepDefringeGreenHue, StepLensVigAmount,
    StepLensVigMidpoint,

    // plan 21 task 1 (P21-R13): the Transform group's title (the copy dialog's box; the panel section's head comes with task 4)
    SecTransform,

    // plan 21 task 4 (P21-R15): the Transform section's rows (the History names are the labels)
    TfUpright, TfUprightOff, TfUprightGuided,
    TfVertical, TfHorizontal, TfRotate, TfAspect, TfScale, TfXOffset, TfYOffset, TfConstrain,

    // plan 21 task 5 (P21-R15): the Guided tool's History steps ("guide_add", "guide_move", "guide_remove") and the info line's two notices
    StepGuideAdd, StepGuideMove, StepGuideRemove,
    TfGuideHint, TfGuideInvalid,

    // plan 21b task 4 (P21b-R9): the four found modes' chips (and History names) and the info line's two notices
    TfUprightAuto, TfUprightLevel, TfUprightVertical, TfUprightFull,
    TfUprightNone, TfUprightWait,

    // owner 2026-12-14: Remove from Catalog (Delete; the photo files are never touched)
    ActRemoveFromCatalog,      // Photo > Remove from Catalog... (Delete), the cell menus
    RemoveCatalogTitle,        // the box's title
    RemoveCatalogQuestion,     // the box: "%1" photos; the files stay on the disk
    RemoveCatalogDontShow,     // the box's checkbox
    StatusRemovedFromCatalog,  // "Removed %1 from the catalog"
    StatusUndoInGrid,          // added to it after a removal made in Loupe

    // plan 22c task 2 (R4): Settings > the saved previews' limit slider's name (its value reads "N GiB" in both languages)
    SettingsStandardLimit,

    // plan 24 task 8 (P24-R8, R11): Masking mode, the masks list panel and the mask History steps
    MaskingAct, MasksHead, MaskNumbered /* "Mask %1" */, MaskNone, MaskNew, MaskAddJoin, MaskSubtractJoin, MaskIntersectJoin,
    MaskBrush, MaskLinear, MaskRadial, MaskInvert, MaskShowOverlay, MaskRename, MaskDuplicate, MaskDelete, MaskDone,
    StepMaskBrush, StepMaskErase, StepMaskMove, StepMaskDelete, StepMaskPartDelete, StepMaskDuplicate, StepMaskInvert,
    StepMaskRename, StepMaskShow, StepMaskHide,
    MaskAmount,   // plan 24 task 9: the selected mask's Amount row
    MaskFeather,  // plan 24 task 10: the selected radial part's Feather row
    BrushA, BrushB, BrushErase, BrushSize, BrushFlow, BrushDensity,   // plan 24 task 11 (P24-R12): the brush's chips and rows (Feather is MaskFeather)

    // plan 25 task 3 (P25-R5..R7): the Keywords and Metadata panel
    SecKeywords, SecKeywordList, SecMetadata,   // the three sections' titles
    KeywordTags,                                // the Keyword Tags box's name (its tool tip)
    KeywordsPlaceholder,                        // the empty box's hint
    KeywordsNone,                               // the Keyword List when there is no keyword
    MetaTitle, MetaCaption, MetaCreator, MetaCopyright, MetaSublocation, MetaCity, MetaState, MetaCountry,   // MetaField order
    MetaMixed,                                  // a field whose photos differ: the grey hint in the empty box
    // plan 25 task 4 (P25-R8): the info line for a metadata change
    StatusKeywordsChanged,                      // "%1" the photos ("3 photos")
    StatusMetadataChanged,                      // "%1" the field's name, "%2" the photos
    StatusMetadataUnreadable,                   // a change is asked of a catalog whose metadata.json cannot be read (it is left as it is)
    StatusMetadataNewer,                        // metadata.json is a newer OTARU's: read only

    MaskMoire,   // plan 25b task 4 (P25b-R12): the selected mask's Moire row in its Detail block

    // plan 26 task 1 (P26-R3): the text and keyword conditions in PhotoFilter::describe
    FilterText,       // "Text: \"kyoto\""
    FilterKeywords,   // "Keyword: Kyoto, Temple"

    // plan 26 task 3 (P26-R1, R10, R11): the search box and the smart collection window
    SearchBox,        // the search box's hint
    SmartNew,         // New Smart Collection…
    SmartEdit,        // Edit Smart Collection…
    SmartMatch,       // "Match [all] of the following rules:"
    SmartAll,
    SmartAny,
    SmartRulesOf,
    SmartAddRule,
    SmartDays,        // "is in the last [30] days"
    SmartAnd,         // "is between [a] and [b]"
    SmartNone,        // the Film box's first item
    SmartFieldAnyText, SmartFieldCaptureDate, SmartFieldEdited, SmartFieldFileType,   // the rule items with no word elsewhere (smart_field_str)
    SmartOpContains,  // the eleven comparisons in RuleOp order (smart_op_str)
    SmartOpNotContains, SmartOpIs, SmartOpIsNot, SmartOpIsEmpty, SmartOpAtLeast, SmartOpAtMost, SmartOpInLastDays, SmartOpBefore, SmartOpAfter,
    SmartOpBetween,

    // plan 26 task 4 (P26-R1, R12): Library > Find…, Remove Rejected Photos from Catalog…
    ActFind,                       // Find…
    ActRemoveRejected,             // Remove Rejected Photos from Catalog…
    StatusNoRejected,              // "No rejected photos in this source"
    StatusRemoveRejectedReading,   // "Can't remove rejected photos while reading: %1 / %2"

    // plan 26 task 5 (P26-R9, R10): the smart collection list's steps; "%1" the collection's name
    StepNewSmart,                  // "New Smart Collection: %1"
    StepEditSmart,                 // "Edit Smart Collection: %1" (a rename too)
    StepDeleteSmart,               // "Delete Smart Collection: %1"
    StepSmartList,                 // "Smart Collection": the step's name in the undo and redo lines

    // plan 27 task 2 (R8): why one photo was not copied (ImportFailure::why)
    ImportReadFailed,              // "Could not read the photo: %1"
    ImportWriteFailed,             // "Could not write the copy: %1"
    ImportMismatch,                // "The copy did not match the photo"
    ImportNameTaken,               // "A file with this name appeared during the copy"

    // plan 27 task 3 (R3, R13): the small Import window
    ImportTitle,                   // "Import Photos": the window's title
    ImportFrom,                    // "From"
    ImportChoosePhotos,            // "Choose Photos…"
    ImportChooseFolder,            // "Choose Folder…"
    ImportSubfolders,              // "Include Subfolders"
    ImportModeCopy,                // "Copy to a folder"
    ImportModeAdd,                 // "Add in place (no copy)"
    ImportTo,                      // "To"
    ImportChoose,                  // "Choose…"
    ImportOrganize,                // "Organize"
    ImportByDate,                  // "By Date"
    ImportOneFolder,               // "Into Selected Folder"
    ImportFree,                    // "Free: %1"
    ImportPhotosFrom,              // "%1 from %2": "%1" photos_phrase, "%2" the folder
    ImportPhotosFromMany,          // "%1 from %2 folders"
    ImportSumNew,                  // "%1 to import (%2)": the count, the size text
    ImportSumCatalog,              // "%1 already in the catalog"
    ImportSumDestination,          // "%1 already in the destination"
    ImportSumDuplicate,            // "%1 duplicates"
    ImportSumSkipped,              // "skipped: %1"
    ImportNeedPick,                // "Choose photos or a folder"
    ImportReading,                 // "Reading…"
    ImportNeedDest,                // "Choose a destination folder"
    ImportNothing,                 // "Nothing to import"
    ImportNoSpace,                 // "Not enough space: %1 needed, %2 free"
    ImportCopying,                 // "Copying %1 of %2"
    ImportBytesOf,                 // "%1 of %2 · %3/s"
    ImportButton,                  // "Import"
    ImportSumAdd,                  // "%1 to add": Add mode's New photos (nothing is copied, so no size)
    ImportNoDrive,                 // "Cannot read the destination's drive": free space unknown
    // plan 26 final review: the remove box's added sentence when copies go with their master; the Collections [+] tooltip (two choices)
    RemoveCatalogCopies,           // " Virtual copies of these photos are removed with them."
    ActAddCollectionTip,           // "New Collection or Smart Collection"

    // plan 27 task 4 (R9, R11): the end of an import (the info line and the notice box), the Collections row
    ImportDone,                    // "Imported %1 (%2 copied, %3 already in the destination)": "%1" photos_text, "%2" and "%3" numbers
    ImportStoppedGone,             // "Import stopped: the source is gone"
    ImportStoppedFull,             // "Import stopped: the disk is full"
    ImportCancelled,               // "Import cancelled"
    ImportNotCopied,               // "Not copied: %1": a number
    ImportRenamed,                 // "Copied with a new name: %1 → %2": file names
    ImportMore,                    // "and %1 more"
    ImportPrevious,                // "Previous Import": the Collections row (+ " · N") and the source's name
    ImportTempLeft,                // "A temporary file could not be deleted; delete it by hand: %1"
    ImportDestOnSource,            // "Choose a destination outside the source": the destination is, is in, is above or shares a card with the source (plan 27 final review I1)
    RelinkDiffTaken,               // "taken": Locate's box line label (plan 28 R8 3)
    RelinkDiffCamera,              // "camera"
    RelinkDiffSize,                // "size"
    RelinkUnknown,                 // "unknown": the found file's value when its header cannot be read
    StatusRelinked,                // "Relinked %1": "%1" photos_text (plan 28 task 3)
    StatusRelinkSkipped,           // "(%1 skipped)": a number
    StatusRelinkFinished,          // "An interrupted relink was finished": at catalog open
    StatusRelinkUnreadable,        // "relink.json could not be read; nothing was changed"
    StatusRelinkNotFinished,       // "The relink could not be finished now; it is finished the next time this catalog opens"
    StatusFileChangedKept,         // R15: "The photo file changed; its edits stay with the old file version"
    WorkRelinking,                 // "Relinking %1%": the bar's text (%1 the percent)
    RelinkSkipNotListed,           // RelinkSkipWhy::FromNotListed: "is no longer in the catalog"
    RelinkSkipRecordUnreadable,    // FromRecordUnreadable: "has edits that cannot be read"
    RelinkSkipStoreReadOnly,       // FromStoreReadOnly: "has keywords or collections in a file a newer OTARU wrote (read only)"
    RelinkSkipListed,              // ToListed: "is already in the catalog"
    RelinkSkipHasEdits,            // ToHasRecord: "already has edits"
    RelinkSkipHasKeywords,         // ToHasMetadata and ToInCollection: "has keywords or collections"
    RelinkSkipGone,                // ToGone: "is no longer there"
    RelinkSkipInBatch,             // ToInBatch: "is taken by another photo of this relink"

    // plan 28 task 4 (R9, R4): the Find Missing Photos window
    RelinkTitle,                   // "Find Missing Photos"
    RelinkSearchIn,                // "Search in"
    RelinkSumFound,                // "Found %1 of %2 missing photos": two numbers
    RelinkSumAmbiguous,            // "%1 match more than one file"
    RelinkSumDiffers,              // "%1 same name but a different photo"
    RelinkSumLocate,               // "%1 need Locate"
    RelinkSumBlocked,              // "%1 already in the catalog with edits"
    RelinkSumNotFound,             // "%1 not found"
    RelinkHelp,                    // the help line
    RelinkNeedFolder,              // "Choose a folder to search"
    RelinkSearching,               // "Searching…"
    RelinkStopped,                 // "Search stopped"
    RelinkNoneHere,                // "No missing photos were found here"
    RelinkCapNote,                 // "Stopped after %1 items. Choose a smaller folder to search the rest."
    RelinkButton,                  // "Relink %1": "%1" photos_phrase
    RelinkSumFoundOne,             // "Found %1 of %2 missing photo": one missing photo in all

    // plan 28 task 5 (R2, R3, R7..R9): Locate…, Find Missing Photos…, the Missing Photos row, the boxes
    ActLocate,                     // "Locate…": the cell menu's entry on a missing photo
    LocateTitle,                   // "Locate %1": the file window's and the boxes' title; %1 the missing photo's file name
    ActFindMissing,                // "Find Missing Photos…": Library menu
    MissingPhotos,                 // "Missing Photos": the Collections row (+ " · N") and the source's name
    PhotoNotFound,                 // "Photo file not found: %1. Right-click › Locate… or Library › Find Missing Photos…": the info line when the open photo's file is gone
    DriveNotConnected,             // "Drive %1 is not connected": the photo's drive (%1 "X:") is not there
    RelinkBlocked,                 // "The found file is already in the catalog with its own edits, rating or keywords": Locate's box
    NotPhotoFile,                  // "Not a photo file"
    RelinkDiffers,                 // "This file differs from the missing photo (catalog / picked file):\n%1\nRelink anyway?": the confirm box; %1 the difference lines
    RelinkNow,                     // "Relink": the confirm box's button
    RelinkOnlyThis,                // "Only This Photo": the pairing box's button
    RelinkPairBox,                 // "%1 more missing photos from the same folder are here. Relink them too?"
    RelinkPairBoxOne,              // "1 more missing photo from the same folder is here. Relink it too?"
    WorkChecking,                  // "Checking… %1 / %2": the bar's text while the folder is paired
    RelinkLocateHint,              // "Right-click a missing photo › Locate… to point at its file": the end box's last line
    FindNoMissing,                 // "No missing photos": the info line when Find Missing Photos' re-check finds none
    WorkCheckingPlain,             // "Checking…": the info line while Find Missing Photos reads the missing set again (no progress to count)

    PaperInvert,                   // plan 29 task 4: the Paper "Invert" (Scan film only on a negative): the Paper box, the info line, {paper}

    MaskExposure,                  // plan 29 task 5b: the selected mask's Exposure row (the light before the film) and its History step
    MaskExposureTip,               // its tooltip

    ExportPresetJpegOriginal,      // plan 30 task 1 (R3): the built-in export presets' names, in this order
    ExportPresetJpeg2048,
    ExportPresetTiffAdobe,
    ErrorExportFolder,             // plan 30 task 3: the info line: the export path is not a full path (export_file posts nothing)

    // plan 30 task 4: the new export dialog. R3: the preset row
    ExportPreset,
    PresetAdd,
    ExportPresetUpdate,
    PresetRemove,
    PresetNewTitle,                // the name box's title
    PresetRemoveAsk,               // %1 = the preset's name
    PresetsNewer,                  // the note under the box when the file is from a newer OTARU
    PresetsUnreadable,             // ... when it could not be read
    PresetsNotSaved,               // + the error's text
    // the section heads (Watermark is ExportWatermark)
    SecLocation,
    SecNaming,
    SecFile,
    SecSizing,
    SecExportMetadata,
    // R4
    ExportFolder,
    ExportChoose,
    ExportSubfolder,
    // R5
    ExportRule,
    RuleOriginal,
    RuleTextSeq,
    RuleDateOriginal,
    RuleCustom,
    TokenSeq,
    ExportSeqStart,
    ExportSeqDigits,
    ExportExtension,
    ExtLower,
    ExtUpper,
    ExampleExists,                 // %1 = the file name that is there
    // R6, in Collision order
    ExportIfExists,
    CollAsk,
    CollNewName,
    CollOverwrite,
    CollSkip,
    OverwriteNote,
    CollisionTitle,                // the box
    CollisionText,                 // %1 = the file's name
    CollisionUseNew,
    // R7
    ExportBitDepth,
    Bits8,
    Bits16,
    ExportPng,
    // R8
    ResizeDimensions,
    ResizeMegapixels,
    ResizePercent,
    UnitMp,
    UnitPercentSuffix,
    // R9
    MetaInclude,
    MetaAll,
    MetaCopyrightOnly,
    MetaNone,
    MetaLeaveGps,
    MetaLeaveSerials,
    PngMetaNote,
    ExportFileNotFound,        // plan 31 task 1 (R14): why one photo of a run was not exported: its file is not there
    ExportFileChanged,         // R4: its size or time is not the list's
    ExportRecordUnreadable,    // + ": " + RecordError's text
    ExportCountTitle,          // plan 31 task 4: "Export %1 Photos", the dialog's button
    ExportFirstOf,             // the example line's end: "(1 of %1)"
    ExportChooseLater,         // R3: the Location check box
    CollisionApplyAll,         // %1 = the clashes still to come
    CollisionStop,             // a run's box: nothing is exported
    ExportRunTitle,            // the progress window's title
    ExportPreparing,           // "%1 / %2"
    ExportMinLeft,             // %1 = minutes
    ExportUnderMinute,
    ExportWaiting,             // the screen's jobs hold the run back
    ExportStopping,
    ExportedCount,             // %1 = photos
    ExportSkippedCount,
    ExportFailedCount,
    ExportNotDoneCount,
    ExportRunDone,             // the summary's heading, by how the run ended
    ExportRunStopped,
    ExportRunDiskFull,
    ExportRunGpuEnded,
    ExportRunClose,
    ExportQuitAsk,             // R16: the box when the window is closed during a run
    ExportQuitKeep,
    ExportQuitStop,
    ExportInBackground,        // plan 31 task 7
    ExportRunInBackground,

    // plan 32 task 1: the catalog converter (convert/). The report's title, its always-there line and summary ("%1" a count; Found: "%1" of "%2")
    ConvertReportTitle,
    ConvertNoDevelop,
    ConvertPhotos,
    ConvertCopies,
    ConvertFound,
    ConvertCollections,
    ConvertSmart,
    ConvertMoreLines,          // "%1" the names left out
    // the titles of convert::Loss, in its order
    LossRootNotChosen, LossMissingFile, LossNotPhoto, LossPairedJpeg, LossSameFileTwice, LossLabelName, LossKeywordDropped, LossKeywordChanged,
    LossFieldCut, LossCopyMetadata, LossCopyName, LossSynonym, LossUnusedKeyword, LossCaptureTimeEdited, LossCollectionName, LossSmartSkipped,
    LossSmartApproximate, LossPublished, LossStack, LossCrop, LossOrientation, LossXmpDiffers, LossXmpOnly, LossXmpUnreadable, LossXmpInside,
    LossTableMissing, LossUnplaced, LossOddValue, LossTempLeft, LossXmpOther, LossFolderNotEntered, LossEmptySet, LossKeywordGone,
    LossTextGone,
    // why a target is refused, and why a conversion failed
    ConvertNotOtaruName,
    ConvertTargetExists,
    ConvertTargetNotEmpty,
    ConvertTargetNotFolder,
    ConvertTargetInSource,
    ConvertTargetInPhotos,
    ConvertWriteFailed,
    ConvertNotRemoved,
    // Progress stages
    ConvertStageFind,
    ConvertStageRecords,
    ConvertStageMetadata,
    ConvertStageCollections,
    ConvertStagePhotos,
    // plan 32 task 3: reading a .lrcat. Why it cannot be read, then the progress stages
    ConvertInUse,
    ConvertChanged,
    ConvertNoSpace,
    ConvertCopyFailed,
    ConvertUnreadable,
    ConvertNotLightroom,
    ConvertStageCopy,
    ConvertStageRead,
    // XMP sidecars and a folder of them (plan 32 task 4)
    ConvertStageSidecars,
    ConvertFolderUnreadable,
    ConvertTooMany,
    ConvertXmpNotUsed,
    ConvertXmpNoPhoto,
    // why a smart collection is left out, or differs (R11)
    SmartWhyUnreadable,
    SmartWhyNested,
    SmartWhyTooMany,
    SmartWhyNoRule,
    SmartWhyMonths,            // "%1" the months, "%2" the days
    // otaru-convert's window (plan 32 task 5)
    ConvertWindowTitle,
    ConvertChooseLrcat,
    ConvertChooseXmp,
    ConvertReadOnly,
    ConvertTrust,
    ConvertNeedSource,
    ConvertFoundPhotos,        // "%1" found of "%2"
    ConvertRootCount,          // "%1" found of "%2", under one folder
    ConvertRootUnset,          // "%1" the photos of a folder not chosen yet
    ConvertMissingAdded,
    ConvertLeftOut,            // "%1" the photos of the folders not chosen yet
    ConvertNetwork,
    ConvertNoneFound,
    ConvertTarget,
    ConvertNeedTarget,
    ConvertButton,
    ConvertBack,
    ConvertDone,
    ConvertOpenIt,
    ConvertNotBrought,

    // plan 33 task 4 (R14, R17): an AI program changes the open photo
    ActAiControl,      // Settings' entry, checkable
    AiControlTip,
    AiControlWarning,  // the box before it is switched on, and its button
    AiControlAllow,
    ActAiCatalogs,     // Settings' entry under it (owner 2027-01-01), and its window
    AiCatalogsTitle,
    AiCatalogsWarning,
    AiCatalogsNote,
    AiCatalogsEach,
    AiCatalogsAll,
    AiCatalogsSave,
    AiUnsaved,
    ActConfirmRemove,  // Settings' entry, checkable: the way back from the box's RemoveCatalogDontShow
    StepAiChange,      // the History step "ai_change"
    InfoAiChanged,     // the info line: the changed settings' names follow, up to four
    InfoAiMore,        // "%1" how many more; after the fourth name
    // the export's fixed size for Instagram (ResizeMode::Canvas)
    ResizeCanvas,
    CanvasPost34,
    CanvasPost45,
    CanvasStory,
    CanvasCustom,
    CanvasGround,
    CanvasMargin,
    ExportPresetInstagram,

    Count
};

// The text is a string literal: .data() is NUL-terminated, for the Win32 calls that take a wide C string.
std::wstring_view tr(Str id, Lang lang);
std::wstring_view tr(Str id);   // the current language
// The current language; read from the render thread too (its status messages), hence atomic inside.
Lang language();
void set_language(Lang lang);   // callers repaint

// UTF-8 <-> UTF-16 (Qt Core). widen: invalid bytes become U+FFFD, never throws.
std::wstring widen(std::string_view utf8);
std::string narrow(std::wstring_view text);

inline Str wb_preset_name(int preset) { return Str(int(Str::WbAsShot) + preset); }
inline Str mist_family_name(int family) { return Str(int(Str::MistBlackProMist) + family); }
inline Str camera_filter_name(int filter) { return Str(int(Str::CameraFilterNone) + filter); }
inline Str leak_kind_name(int kind) { return Str(int(Str::LeakRandom) + kind); }
inline Str stamp_format_name(int format) { return Str(int(Str::StampFormatYmd) + format); }
inline Str stamp_corner_name(int corner) { return Str(int(Str::CornerCamera) + corner); }
inline Str stamp_camera_name(int camera) { return Str(int(Str::StampCameraT2) + camera); }
inline Str border_style_name(int style) { return Str(int(Str::BorderNone) + style); }

}  // namespace otaru::app
