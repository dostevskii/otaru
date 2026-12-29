# Testable pieces (command line, job schedule, panel controls, export path and before-film matrix, 100 % panning, the
# info line's sentence, the scopes card's numbers, the print's ends, the photo list and identity, the thumbnail cache,
# the self-tests' data-folder guard, the film strip's and grid's cell maths, the catalog folder, the per-photo records,
# the film and paper cards' settings and picture cache - QImage, hence Qt6::Gui):
# the tests link this, not the GUI. view.cpp clamps as display::one_to_one_view, hence otaru_display; ends.cpp renders
# with the engine (no window); thumbs.cpp reads RAW/JPEG thumbnails (otaru_raw) and writes JPEGs (otaru_export).
add_library(otaru_app_core STATIC options.cpp schedule.cpp controls.cpp export_ui.cpp strings.cpp app_config.cpp history.cpp
            view.cpp info.cpp scopes.cpp curve_edit.cpp ends.cpp library.cpp thumbs.cpp data_guard.cpp thumb_layout.cpp catalog.cpp
            edits.cpp save_file.cpp auto_exposure.cpp cards.cpp guides.cpp marks.cpp crop_tool.cpp guide_tool.cpp mask_tool.cpp grade_math.cpp copy_settings.cpp library_steps.cpp library_worker.cpp presets.cpp collections.cpp metadata_store.cpp
            selection.cpp edited_marks.cpp reduce.cpp film_key.cpp film_store.cpp standard_store.cpp film_thumbs.cpp photo_meta.cpp photo_filter.cpp photo_sort.cpp folder_index.cpp compare_pair.cpp watermark.cpp import_copy.cpp free_name.cpp relink.cpp export_presets.cpp export_meta.cpp export_batch.cpp export_write.cpp batch_run.cpp setting_changes.cpp film_border.cpp border_screen.cpp)   # export_write.cpp (batch_run.cpp uses it) calls platform_win.cpp's replace_file: who uses it brings that file
target_include_directories(otaru_app_core PUBLIC ${CMAKE_SOURCE_DIR})
target_include_directories(otaru_app_core PRIVATE ${CMAKE_SOURCE_DIR}/third_party)   # app_config, catalog, edits: nlohmann
target_compile_definitions(otaru_app_core PUBLIC _WIN32_WINNT=0x0A00 WINVER=0x0A00 NTDDI_VERSION=0x0A00000F)
target_compile_definitions(otaru_app_core PRIVATE "OTARU_VERSION=\"${PROJECT_VERSION}\"")   # About (strings.cpp)
target_link_libraries(otaru_app_core PUBLIC otaru_display otaru_engine Qt6::Core Qt6::Gui)   # RenderSettings, kPreviewMinLongSide
target_link_libraries(otaru_app_core PRIVATE otaru_raw otaru_export otaru_jxl)   # standard_store.cpp: lossless JPEG XL (plan 22c)
target_link_libraries(otaru_app_core PRIVATE gomp)   # batch_run.cpp: its decoders' OpenMP threads (the LibRaw target brings the same library)
set_source_files_properties(batch_run.cpp PROPERTIES COMPILE_OPTIONS -fopenmp)
otaru_warnings(otaru_app_core)

# Manifest resource. windres splits paths at spaces (this repo lives in "Spektrafilm Local App"), so it runs inside the
# source folder on the bare file name: no -I, no absolute input path.
find_program(OTARU_WINDRES windres REQUIRED)
set(otaru_rc_object ${CMAKE_CURRENT_BINARY_DIR}/app_rc.o)
add_custom_command(OUTPUT ${otaru_rc_object}
    COMMAND ${OTARU_WINDRES} -O coff -i app.rc -o ${otaru_rc_object}
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    DEPENDS app.rc app.manifest otaru.ico version.rci)

# WIN32: -mwindows; Qt's entry point calls main(). platform_win.cpp (P7-R7) reads DWM's dark frame flag (dwmapi) and
# reads exports back with WIC (windowscodecs, ole32) and finds the Documents folder (shell32, uuid: FOLDERID_Documents).
add_executable(otaru WIN32 main.cpp main_window.cpp canvas_widget.cpp panel.cpp slider_row.cpp curve_editor.cpp hsl_panel.cpp crop_panel.cpp point_color_panel.cpp mask_panel.cpp selftest_masks.cpp color_wheel.cpp grading_panel.cpp export_dialog.cpp export_progress.cpp selftest_export_batch.cpp copy_dialog.cpp lut_dialog.cpp
               navigator.cpp style.cpp widgets.cpp grid_header.cpp info_panel.cpp metadata_panel.cpp smart_dialog.cpp import_dialog.cpp relink_dialog.cpp selftest.cpp selftest_util.cpp selftest_open.cpp selftest_shell.cpp selftest_drag.cpp
               selftest_undo.cpp selftest_export.cpp selftest_zoom.cpp selftest_mist.cpp selftest_browse.cpp
               selftest_folder.cpp selftest_thumbfill.cpp selftest_catalog.cpp selftest_edits.cpp selftest_ae.cpp selftest_curves.cpp selftest_edit.cpp selftest_bw.cpp selftest_bw_more.cpp selftest_cards.cpp selftest_overlays.cpp selftest_none.cpp selftest_library.cpp selftest_film.cpp selftest_rating.cpp selftest_lib14c.cpp selftest_vcopy.cpp selftest_remove.cpp selftest_relink.cpp selftest_search.cpp selftest_import.cpp selftest_metadata.cpp selftest_wbpick.cpp selftest_m7j.cpp selftest_crop.cpp selftest_scene.cpp selftest_ux3.cpp selftest_sharpen.cpp selftest_lens.cpp selftest_lens20b.cpp selftest_lensjump.cpp selftest_transform.cpp selftest_upright.cpp selftest_m7k2.cpp selftest_export_dialog.cpp selftest_m7b2.cpp selftest_start.cpp selftest_compare.cpp selftest_preview.cpp selftest_ai.cpp ai_channel.cpp pipe_peer.cpp thumb_strip.cpp compare_view.cpp card_strip.cpp render_thread.cpp loader.cpp platform_win.cpp
               ${otaru_rc_object})
otaru_qt_executable(otaru)
# plan 26 task 5: main_window.cpp's debug object passed the 32768 sections of a plain COFF object ("too many sections"; release is smaller); the MinGW assembler's big
# object format has no such limit, and it is used for the file in every configuration
if(MINGW)
    set_source_files_properties(main_window.cpp PROPERTIES COMPILE_OPTIONS "-Wa,-mbig-obj")
endif()
target_include_directories(otaru PRIVATE ${CMAKE_SOURCE_DIR}/third_party)   # selftest_bw: a hand-made version 4 record (edits_json.hpp: nlohmann)
# The fonts and the window icon inside a program: otaru.exe and otaru-convert.exe (convert/, plan 32).
#
# Pretendard is always part of the program (owner decision 2026-11-15): its files, unmodified, inside otaru.exe as Qt
# resources :/fonts/Pretendard-*.ttf (app/style.cpp registers them): the release's TrueType files, Light the menu bar's
# (P9-R25), Regular, Medium and SemiBold too since the owner's "TTF로 바꿔" (2026-11-19); its licence travels beside the
# exe (bin/fonts/pretendard/LICENSE.txt, cmake/Qt.cmake).
#
# Martian Mono Regular, the I info overlay's font (owner decision 2026-11-17, P8-R29), and Light, the English right
# panel's (P9-R25), the same way: unmodified, inside otaru.exe as :/fonts/MartianMono-*.ttf; its licence beside the exe
# (bin/fonts/martian-mono/LICENSE.txt).
#
# The window icon: every size of the owner's icon (2026-11-19) as :/icons/otaru-icon-N.png (style::app_window_icon).
function(otaru_app_resources target)
    set(pretendard ${CMAKE_SOURCE_DIR}/third_party/pretendard)
    qt_add_resources(${target} "fonts" PREFIX "/fonts" BASE ${pretendard}
        FILES ${pretendard}/Pretendard-Regular.ttf ${pretendard}/Pretendard-Medium.ttf
              ${pretendard}/Pretendard-SemiBold.ttf ${pretendard}/Pretendard-Light.ttf)
    set(mono ${CMAKE_SOURCE_DIR}/third_party/martian-mono)
    qt_add_resources(${target} "font_mono" PREFIX "/fonts" BASE ${mono}
        FILES ${mono}/MartianMono-Regular.ttf ${mono}/MartianMono-Light.ttf)
    set(icons)
    foreach(n 16 20 24 32 40 48 64 96 128 256)
        list(APPEND icons ${CMAKE_SOURCE_DIR}/app/icons/otaru-icon-${n}.png)
    endforeach()
    qt_add_resources(${target} "icons" PREFIX "/icons" BASE ${CMAKE_SOURCE_DIR}/app/icons FILES ${icons})
endfunction()
otaru_app_resources(otaru)
target_link_libraries(otaru PRIVATE otaru_app_core Qt6::Widgets Qt6::Network otaru_display otaru_engine otaru_raw otaru_export
                      dwmapi windowscodecs ole32 shell32 uuid)
# The ICC profiles' licences (P10-R24): the profiles an export embeds come from data/spektrafilm/icc (bin/data); their
# licence texts travel beside the exe in bin/licenses/icc/, as the font licences do (cmake/Qt.cmake).
set(otaru_icc_licences)
foreach(f saucecontrol-LICENSE.txt ellelstone-NOTICE.txt README.md)
    list(APPEND otaru_icc_licences COMMAND ${CMAKE_COMMAND} -E copy_if_different
         ${CMAKE_SOURCE_DIR}/third_party/icc-licenses/${f} ${CMAKE_BINARY_DIR}/bin/licenses/icc/${f})
endforeach()
add_custom_target(otaru_icc_licences ALL
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/bin/licenses/icc
    ${otaru_icc_licences})
add_dependencies(otaru otaru_icc_licences)
# zlib and libjpeg-turbo (inside LibRaw's DNG reader, plan 17 task 1): their licence texts beside the exe, bin/licenses/zlib/ and
# bin/licenses/libjpeg-turbo/ (third_party/zlib, third_party/libjpeg-turbo; the sources themselves are git-ignored downloads)
add_custom_target(otaru_zlib_jpeg_licences ALL
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/bin/licenses/zlib ${CMAKE_BINARY_DIR}/bin/licenses/libjpeg-turbo
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_SOURCE_DIR}/third_party/zlib/LICENSE.txt ${CMAKE_BINARY_DIR}/bin/licenses/zlib/LICENSE.txt
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_SOURCE_DIR}/third_party/libjpeg-turbo/LICENSE.md ${CMAKE_BINARY_DIR}/bin/licenses/libjpeg-turbo/LICENSE.md
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_SOURCE_DIR}/third_party/libjpeg-turbo/README.ijg ${CMAKE_BINARY_DIR}/bin/licenses/libjpeg-turbo/README.ijg)
add_dependencies(otaru otaru_zlib_jpeg_licences)
# LibRaw (LGPL-2.1 or CDDL-1.0): its licence texts beside the exe too, bin/licenses/libraw/ (third_party/libraw, copies of the
# files in the git-ignored LibRaw-a8f6488f download; the gap existed before plan 17)
add_custom_target(otaru_libraw_licences ALL
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/bin/licenses/libraw
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_SOURCE_DIR}/third_party/libraw/COPYRIGHT ${CMAKE_BINARY_DIR}/bin/licenses/libraw/COPYRIGHT
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_SOURCE_DIR}/third_party/libraw/LICENSE.CDDL ${CMAKE_BINARY_DIR}/bin/licenses/libraw/LICENSE.CDDL
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_SOURCE_DIR}/third_party/libraw/LICENSE.LGPL ${CMAKE_BINARY_DIR}/bin/licenses/libraw/LICENSE.LGPL)
add_dependencies(otaru otaru_libraw_licences)
# libjxl, highway, brotli and skcms (the Standard Preview store, plan 22c): their licence texts beside the exe, bin/licenses/libjxl/
# (third_party/libjxl, copies of the files in the git-ignored libjxl-0.13.0 download)
set(otaru_jxl_licences)
foreach(f LICENSE PATENTS LICENSE.highway LICENSE-BSD3.highway LICENSE.brotli LICENSE.skcms)
    list(APPEND otaru_jxl_licences COMMAND ${CMAKE_COMMAND} -E copy_if_different
         ${CMAKE_SOURCE_DIR}/third_party/libjxl/${f} ${CMAKE_BINARY_DIR}/bin/licenses/libjxl/${f})
endforeach()
add_custom_target(otaru_jxl_licences ALL
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/bin/licenses/libjxl
    ${otaru_jxl_licences})
add_dependencies(otaru otaru_jxl_licences)
# selftest_undo.cpp's press_down sets the left-button state a real press holds (QGuiApplicationPrivate::mouse_buttons;
# no public API sets it): Qt's private headers, for that self-test only (final fix wave F1). The exe is built against
# this exact Qt (6.11.3, ours), so the configure-time private-module warning is switched off.
set(QT_NO_PRIVATE_MODULE_WARNING ON)
find_package(Qt6 6.11.3 REQUIRED COMPONENTS GuiPrivate)
target_link_libraries(otaru PRIVATE Qt6::GuiPrivate)
otaru_warnings(otaru)
