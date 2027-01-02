# otaru_test(<name> <source>... [ARGS <args>...])
# Creates executable target `test_<name>` and registers CTest test `<name>`.
# Later tasks link libraries with: target_link_libraries(test_<name> PRIVATE ...)
if(APPLE)   # the names of Windows' libraries that some tests link stand for nothing here
    foreach(l ole32 windowscodecs uuid bcrypt psapi)
        add_library(${l} INTERFACE)
    endforeach()
    # the tests of reading and writing pictures read the files back with ImageIO there
    target_link_libraries(windowscodecs INTERFACE "-framework ImageIO" "-framework CoreGraphics" "-framework CoreFoundation")
endif()
function(otaru_test_openmp target)   # a test with OpenMP of its own; Apple's clang has it behind -Xpreprocessor, as app/CMakeLists.txt
    if(APPLE)
        target_link_libraries(${target} PRIVATE ${OTARU_OMP})
        target_compile_options(${target} PRIVATE -Xpreprocessor -fopenmp)
        target_include_directories(${target} SYSTEM PRIVATE ${OTARU_OMP_DIR}/include)
    else()
        target_link_libraries(${target} PRIVATE gomp)
        target_compile_options(${target} PRIVATE -fopenmp)
    endif()
endfunction()
function(otaru_test name)
    cmake_parse_arguments(T "" "" "ARGS" ${ARGN})
    add_executable(test_${name} ${T_UNPARSED_ARGUMENTS})
    target_include_directories(test_${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    otaru_warnings(test_${name})
    add_test(NAME ${name} COMMAND test_${name} ${T_ARGS})
endfunction()

otaru_test(toolchain test_toolchain.cpp)

otaru_test(data_layout test_data_layout.cpp)
target_link_libraries(test_data_layout PRIVATE otaru_engine)
add_dependencies(test_data_layout otaru_data)

otaru_test(npy test_npy.cpp)
target_link_libraries(test_npy PRIVATE otaru_engine)
add_dependencies(test_npy otaru_data)

otaru_test(profile test_profile.cpp)
target_link_libraries(test_profile PRIVATE otaru_engine)
target_include_directories(test_profile PRIVATE ${CMAKE_SOURCE_DIR}/third_party)
add_dependencies(test_profile otaru_data)

otaru_test(baked test_baked.cpp)
target_link_libraries(test_baked PRIVATE otaru_engine)
add_dependencies(test_baked otaru_data)

otaru_test(gpu test_gpu.cpp)
target_link_libraries(test_gpu PRIVATE otaru_engine)
otaru_add_shaders(test_gpu ${CMAKE_CURRENT_SOURCE_DIR}/shaders/scale_add.comp)

# curves (plan 11 task 1, P11-R2): the curve model of engine/curves and the CPU references of the two curve passes.
otaru_test(curves test_curves.cpp)
target_link_libraries(test_curves PRIVATE otaru_engine)

# edit_layer (plan 12 task 1, P12-R2): the edit layer's model, its one number table, JSON and checks.
otaru_test(edit_layer test_edit_layer.cpp)
target_link_libraries(test_edit_layer PRIVATE otaru_engine)
target_include_directories(test_edit_layer PRIVATE ${CMAKE_SOURCE_DIR}/third_party)

# scene_adjust (plan 18 task 1, P18-R2): the pre-film scene adjustments' model, its one number table, JSON and the settings' "scene" key. CPU.
otaru_test(scene_adjust test_scene_adjust.cpp)
target_link_libraries(test_scene_adjust PRIVATE otaru_engine)
target_include_directories(test_scene_adjust PRIVATE ${CMAKE_SOURCE_DIR}/third_party)
add_dependencies(test_scene_adjust otaru_data)   # digest() takes the data dir
# scene_adjust_gpu (plan 18 task 2, P18-R3, P18-R4, P18-R8): the scene stage's Calibration on the GPU against apply_calibration,
# its place (after the white balance, before the gain), K1 and the identity scene's bits, on a synthetic 512x341 ACES. Oracle-free.
otaru_test(scene_adjust_gpu test_scene_adjust_gpu.cpp)
target_link_libraries(test_scene_adjust_gpu PRIVATE otaru_engine)
add_dependencies(test_scene_adjust_gpu otaru_data)
# sharpen_gpu (plan 19 task 2, P19-R3..R9): the scene stage's sharpening on the GPU against apply_sharpen_cpu, its place (after the
# noise reduction, before W and the gain), the caches keyed on it, lite frames, the preview, film None, memory. Synthetic ACES. Oracle-free.
otaru_test(sharpen_gpu test_sharpen_gpu.cpp)
target_link_libraries(test_sharpen_gpu PRIVATE otaru_engine)
add_dependencies(test_sharpen_gpu otaru_data)
# defringe_gpu (plan 20b task 4, P20b-R11): the scene stage's Defringe on the GPU against apply_defringe_cpu (a synthetic picture and,
# when present, the CC0 Sony ARW's middle 1024 x 1024, read-only), its place (after the noise reduction, before the sharpening), the
# amount-0 bits, the preview's radius, the caches, memory.
if(EXISTS ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW)
    set(defringe_cc0_arg ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW)
else()
    set(defringe_cc0_arg "")
endif()
otaru_test(defringe_gpu test_defringe_gpu.cpp ARGS ${defringe_cc0_arg})
target_link_libraries(test_defringe_gpu PRIVATE otaru_engine otaru_raw)
add_dependencies(test_defringe_gpu otaru_data)

# film_marks (plan 15 task 1, P15-R5): the marks' model (border, date stamp, light leak), the checks and the JSON. CPU.
otaru_test(film_marks test_film_marks.cpp)
target_link_libraries(test_film_marks PRIVATE otaru_engine)
target_include_directories(test_film_marks PRIVATE ${CMAKE_SOURCE_DIR}/third_party)
add_dependencies(test_film_marks otaru_data)   # task 4: film_light_rgb reads a film

# film_light_gpu (plan 15 task 4, P15-R7): the light leak and the date stamp (film_light.comp) on the GPU against the CPU
# reference, identity bits, the scene-referred gain and the K1 cache (oracle-free).
otaru_test(film_light_gpu test_film_light_gpu.cpp)
target_link_libraries(test_film_light_gpu PRIVATE otaru_engine)
add_dependencies(test_film_light_gpu otaru_data)

# edit_layer_gpu (plan 12 task 2, P12-R3, P12-R4): the pointwise pass on the GPU against apply_edit_pointwise (oracle-free).
otaru_test(edit_layer_gpu test_edit_layer_gpu.cpp)
target_link_libraries(test_edit_layer_gpu PRIVATE otaru_engine)
add_dependencies(test_edit_layer_gpu otaru_data)

# lut_bake (plan 15 task 2, P15-R2, P15-R3, P15-R12): the .cube grid, text, neutralisation table and the six LUT spaces. CPU.
otaru_test(lut_bake test_lut_bake.cpp)
target_link_libraries(test_lut_bake PRIVATE otaru_engine)
add_dependencies(test_lut_bake otaru_data)

# lut_gpu (plan 15 task 2): bake_lut through the Pipeline on small grids (Film None, grey axis, direct render, +-8 EV).
otaru_test(lut_gpu test_lut_gpu.cpp)
target_link_libraries(test_lut_gpu PRIVATE otaru_engine)
add_dependencies(test_lut_gpu otaru_data)

otaru_test(rng test_rng.cpp)
target_link_libraries(test_rng PRIVATE otaru_engine)
otaru_add_shaders(test_rng ${CMAKE_CURRENT_SOURCE_DIR}/shaders/rng_probe.comp)

set(OTARU_ORACLE_PYTHON "" CACHE FILEPATH "Python of the spektrafilm oracle venv (tools/oracle/setup-oracle.ps1); enables the oracle_* tests")

# Precompute goldens (fixture precompute_goldens): one folder per case of tools/oracle/cases.json. Fixture
# digest_films (plan 10 task 1): one digest.json-shaped <stock>.json per colour film stock, default settings.
set(precompute_goldens_dir ${CMAKE_BINARY_DIR}/oracle/precompute)
set(digest_films_dir ${CMAKE_BINARY_DIR}/oracle/digest_films)
if(OTARU_ORACLE_PYTHON)
    add_test(NAME oracle_precompute
        COMMAND ${CMAKE_COMMAND}
            -DPYTHON=${OTARU_ORACLE_PYTHON}
            -DSCRIPT=${CMAKE_SOURCE_DIR}/tools/oracle/dump_precompute.py
            -DOUTDIR=${precompute_goldens_dir}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/oracle_precompute.cmake)
    set_tests_properties(oracle_precompute PROPERTIES FIXTURES_SETUP precompute_goldens RESOURCE_LOCK oracle_python)
    add_test(NAME oracle_digest_films
        COMMAND ${CMAKE_COMMAND}
            -DPYTHON=${OTARU_ORACLE_PYTHON}
            -DSCRIPT=${CMAKE_SOURCE_DIR}/tools/oracle/dump_precompute.py
            -DOUTDIR=${digest_films_dir}
            -DFLAG=--films
            -P ${CMAKE_CURRENT_SOURCE_DIR}/oracle_precompute.cmake)
    set_tests_properties(oracle_digest_films PROPERTIES FIXTURES_SETUP digest_films RESOURCE_LOCK oracle_python)
    set(settings_args ARGS ${precompute_goldens_dir} ${digest_films_dir})
else()
    message(STATUS "OTARU_ORACLE_PYTHON not set: tests 'oracle_precompute' and 'oracle_digest_films' are NOT registered; 'settings' skips its golden checks")
endif()

otaru_test(settings test_settings.cpp ${settings_args})
target_link_libraries(test_settings PRIVATE otaru_engine)
target_include_directories(test_settings PRIVATE ${CMAKE_SOURCE_DIR}/third_party)
add_dependencies(test_settings otaru_data)
set_tests_properties(settings PROPERTIES FIXTURES_REQUIRED "precompute_goldens;digest_films")

if(OTARU_ORACLE_PYTHON)
    otaru_test(precompute_filming test_precompute_filming.cpp ARGS ${precompute_goldens_dir})
    target_link_libraries(test_precompute_filming PRIVATE otaru_engine)
    add_dependencies(test_precompute_filming otaru_data)
    set_tests_properties(precompute_filming PROPERTIES FIXTURES_REQUIRED precompute_goldens)
    otaru_test(precompute_print test_precompute_print.cpp ARGS ${precompute_goldens_dir})
    target_link_libraries(test_precompute_print PRIVATE otaru_engine)
    add_dependencies(test_precompute_print otaru_data)
    set_tests_properties(precompute_print PROPERTIES FIXTURES_REQUIRED precompute_goldens)
    otaru_test(precompute_scan test_precompute_scan.cpp ARGS ${precompute_goldens_dir})
    target_link_libraries(test_precompute_scan PRIVATE otaru_engine)
    target_include_directories(test_precompute_scan PRIVATE ${CMAKE_SOURCE_DIR}/third_party)
    add_dependencies(test_precompute_scan otaru_data)
    set_tests_properties(precompute_scan PROPERTIES FIXTURES_REQUIRED precompute_goldens)
    # np_interp (plan 11 task 6b, P11-R23): np.interp on axes that do not increase, numpy's bits (dump_interp.py).
    set(np_interp_dir ${CMAKE_BINARY_DIR}/oracle/np_interp)
    add_test(NAME oracle_np_interp
        COMMAND ${CMAKE_COMMAND}
            -DPYTHON=${OTARU_ORACLE_PYTHON}
            -DSCRIPT=${CMAKE_SOURCE_DIR}/tools/oracle/dump_interp.py
            -DOUTDIR=${np_interp_dir}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/oracle_precompute.cmake)
    set_tests_properties(oracle_np_interp PROPERTIES FIXTURES_SETUP np_interp_samples RESOURCE_LOCK oracle_python)
    otaru_test(np_interp test_np_interp.cpp ARGS ${np_interp_dir})
    target_link_libraries(test_np_interp PRIVATE otaru_engine)
    target_include_directories(test_np_interp PRIVATE ${CMAKE_SOURCE_DIR}/third_party)
    set_tests_properties(np_interp PROPERTIES FIXTURES_REQUIRED np_interp_samples)
else()
    message(STATUS "OTARU_ORACLE_PYTHON not set: test 'precompute_filming' is NOT registered")
    message(STATUS "OTARU_ORACLE_PYTHON not set: test 'precompute_print' is NOT registered")
    message(STATUS "OTARU_ORACLE_PYTHON not set: test 'precompute_scan' is NOT registered")
    message(STATUS "OTARU_ORACLE_PYTHON not set: tests 'oracle_np_interp' and 'np_interp' are NOT registered")
endif()

otaru_test(png test_png.cpp)
target_link_libraries(test_png PRIVATE otaru_export ole32 windowscodecs uuid)

# JPEG/TIFF export. The test leaves its files in test_export/; oracle_export_check reads them with Pillow, tifffile, exiv2.
set(export_test_dir ${CMAKE_BINARY_DIR}/test_export)
otaru_test(export test_export.cpp ARGS ${export_test_dir})
target_link_libraries(test_export PRIVATE otaru_engine otaru_export ole32 windowscodecs uuid bcrypt)   # otaru_engine: plan 24 task 6 (GPU masks)
add_dependencies(test_export otaru_data)   # export_icc reads data/spektrafilm/icc (P10-R24)

# write_image (plan 30 task 2): every export format, XMP, GPS, serial numbers. export_formats_perf: the same exe's speed lines (slow, alone).
otaru_test(export_formats test_export_formats.cpp ARGS ${CMAKE_BINARY_DIR}/test_export_formats)
target_link_libraries(test_export_formats PRIVATE otaru_export ole32 windowscodecs uuid)
add_dependencies(test_export_formats otaru_data)   # export_icc reads data/spektrafilm/icc
add_test(NAME export_formats_perf COMMAND test_export_formats ${CMAKE_BINARY_DIR}/test_export_formats_perf --perf)
set_tests_properties(export_formats_perf PROPERTIES LABELS slow RUN_SERIAL TRUE TIMEOUT 900)
if(OTARU_ORACLE_PYTHON)
    set_tests_properties(export PROPERTIES FIXTURES_SETUP export_files)
    add_test(NAME oracle_export_check
        COMMAND ${OTARU_ORACLE_PYTHON} -I ${CMAKE_SOURCE_DIR}/tools/oracle/icc_check.py ${export_test_dir})
    set_tests_properties(oracle_export_check PROPERTIES FIXTURES_REQUIRED export_files RESOURCE_LOCK oracle_python)
else()
    message(STATUS "OTARU_ORACLE_PYTHON not set: test 'oracle_export_check' is NOT registered")
endif()

# Export colour spaces (P10-R23, P10-R24): export_spaces (GPU) renders one scene inside the sRGB gamut per space, writes
# TIFF 16-bit x4 and JPEG x3 into export_spaces/ and, decoded with WIC (no colour conversion), each file's pixels
# (<file>_raw.npy) and embedded profile (<file>.icc). export_spaces_compare_<file> (tests/export_spaces_compare.cmake)
# converts the file and the sRGB TIFF through their own profiles with exact ICC maths (tools/oracle/icc_decode.py) and
# judges the file against the sRGB TIFF in CIE 2000 (controller ruling 2026-11-20: WIC's colour transform measured wrong
# on dark saturated colours, p99 2.0-5.2 where the files match the exact conversion to 1e-5).
# Limits: TIFF 16-bit mean <= 0.5, p99 <= 1.5. JPEG quality 100, 8-bit (sRGB, Display P3, Adobe RGB): mean <= 0.75,
# p99 <= 2.2 (ruling 2026-11-20): 8-bit plus the codec; the sRGB JPEG alone is 0.47 / 1.16 and a wider space has coarser
# 8-bit steps (measured with exact maths: Display P3 0.579 / 1.509, Adobe RGB 0.674 / 1.923).
set(export_spaces_dir ${CMAKE_BINARY_DIR}/export_spaces)
otaru_test(export_spaces test_export_spaces.cpp ARGS ${export_spaces_dir})
target_link_libraries(test_export_spaces PRIVATE otaru_engine otaru_export ole32 windowscodecs uuid)
add_dependencies(test_export_spaces otaru_data)
set_tests_properties(export_spaces PROPERTIES RUN_SERIAL TRUE FIXTURES_SETUP export_spaces_files)
if(OTARU_ORACLE_PYTHON)
    foreach(file p3_tif adobergb_tif prophoto_tif srgb_jpg p3_jpg adobergb_jpg)
        if(file MATCHES "_jpg$")
            set(limits -DMEAN=0.75 -DP99=2.2)
        else()
            set(limits -DMEAN=0.5 -DP99=1.5)
        endif()
        add_test(NAME export_spaces_compare_${file}
            COMMAND ${CMAKE_COMMAND} -DPYTHON=${OTARU_ORACLE_PYTHON} -DTOOLS=${CMAKE_SOURCE_DIR}/tools/oracle
                    -DDIR=${export_spaces_dir} -DNAME=${file} ${limits}
                    -P ${CMAKE_CURRENT_SOURCE_DIR}/export_spaces_compare.cmake)
        set_tests_properties(export_spaces_compare_${file} PROPERTIES FIXTURES_REQUIRED export_spaces_files
                             RESOURCE_LOCK oracle_python)
    endforeach()
else()
    message(STATUS "OTARU_ORACLE_PYTHON not set: tests 'export_spaces_compare_*' are NOT registered")
endif()

# image_meta (plan 17 task 2, P17-R3, R5, R8): orientation, the EXIF block parser, ICC to ACES2065-1 (load_baked, data/spektrafilm/icc)
otaru_test(image_meta test_image_meta.cpp)
target_link_libraries(test_image_meta PRIVATE otaru_raw otaru_engine otaru_export)   # otaru_export: icc_srgb_v2
add_dependencies(test_image_meta otaru_data)

# image_decode (plan 17 task 3, P17-R2..R10): JPEG, TIFF, PNG and HEIC through WIC. The synthetic files go to build/.../image_decode (tasks 4-6 read them);
# the public samples and the CC0 Sony RAW are used when their folders are there (each part says so when it is not).
if(EXISTS ${OTARU_TEST_IMAGE_SAMPLES_DIR}/manifest.json)
    set(image_samples_arg ${OTARU_TEST_IMAGE_SAMPLES_DIR})
else()
    set(image_samples_arg -)
    message(STATUS "Image samples not found in ${OTARU_TEST_IMAGE_SAMPLES_DIR}: test 'image_decode' runs without the sample parts")
endif()
if(EXISTS ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW)
    set(image_cc0_arg ${OTARU_TEST_SAMPLES_DIR})
else()
    set(image_cc0_arg -)
    message(STATUS "CC0 Sony ARW not found in ${OTARU_TEST_SAMPLES_DIR}: test 'image_decode' runs without the RAW parts")
endif()
otaru_test(image_decode test_image_decode.cpp ARGS ${CMAKE_CURRENT_BINARY_DIR}/image_decode ${image_samples_arg} ${image_cc0_arg})
target_link_libraries(test_image_decode PRIVATE otaru_raw otaru_export otaru_engine otaru_zlib)   # otaru_zlib: the PNG chunk CRC
add_dependencies(test_image_decode otaru_data)
set_tests_properties(image_decode PROPERTIES FIXTURES_SETUP image_files ENVIRONMENT OMP_NUM_THREADS=1)
# big_pictures (plan 17d task 1): three 24 MP JPEGs (6000x4000) and three 50 MP 16-bit TIFFs (8192x6144) under the build tree, about 0.93 GB
# (the TIFFs 906 MB); the memory tests of the picture decode and the picture hold read them. Written when absent.
add_test(NAME big_pictures_make COMMAND test_image_decode --make-big ${CMAKE_CURRENT_BINARY_DIR}/big_pictures)
set_tests_properties(big_pictures_make PROPERTIES FIXTURES_SETUP big_pictures LABELS slow)

if(EXISTS ${OTARU_TEST_RAW_DIR}/_DSC3615.ARW AND EXISTS ${OTARU_TEST_RAW_DIR}/_DSC5615.ARW)
    otaru_test(raw test_raw.cpp ARGS ${OTARU_TEST_RAW_DIR})
    target_link_libraries(test_raw PRIVATE otaru_raw otaru_engine)   # engine/geometry.hpp: preview_geometry_flip
else()
    message(STATUS "RAW fixtures not found in ${OTARU_TEST_RAW_DIR}: test 'raw' is NOT registered")
endif()

if(EXISTS ${OTARU_TEST_SAMPLES_DIR}/manifest.json)
    otaru_test(raw_samples test_raw_samples.cpp ARGS ${OTARU_TEST_SAMPLES_DIR} ${CMAKE_CURRENT_BINARY_DIR}/raw_samples)
    target_link_libraries(test_raw_samples PRIVATE otaru_raw otaru_export libraw)   # libraw: the as-shot neutral check
    target_include_directories(test_raw_samples PRIVATE ${CMAKE_SOURCE_DIR}/third_party)   # nlohmann: the manifest
else()
    message(STATUS "CC0 samples not found in ${OTARU_TEST_SAMPLES_DIR}: test 'raw_samples' is NOT registered")
endif()

if(EXISTS ${OTARU_TEST_SAMPLES_DIR}/manifest.json)
    # raw_header (plan 14c task 5, P14c-R10): read_header on the CC0 samples (read-only); a scratch folder under the build tree
    otaru_test(raw_header test_raw_header.cpp ARGS ${OTARU_TEST_SAMPLES_DIR} ${CMAKE_CURRENT_BINARY_DIR}/raw_header)
    target_link_libraries(test_raw_header PRIVATE otaru_raw)
else()
    message(STATUS "CC0 samples not found in ${OTARU_TEST_SAMPLES_DIR}: test 'raw_header' is NOT registered")
endif()

# lens_profile (plan 20 task 2, P20-R3, P20-R5): Radial (SpektraLab's model), Sony's entries and a DNG's OpcodeList3 into a LensProfile,
# the centre by the flip, broken input (no throw). CPU, no files.
otaru_test(lens_profile test_lens_profile.cpp)
target_link_libraries(test_lens_profile PRIVATE otaru_raw)
if(EXISTS ${OTARU_TEST_SAMPLES_DIR}/manifest.json)
    # raw_lens_samples (plan 20 task 2): the profile each CC0 sample carries (read_lens), none in the picture samples (read-only)
    if(EXISTS ${OTARU_TEST_IMAGE_SAMPLES_DIR}/manifest.json)
        set(lens_pictures_arg ${OTARU_TEST_IMAGE_SAMPLES_DIR})
    else()
        set(lens_pictures_arg "")
    endif()
    otaru_test(raw_lens_samples test_raw_lens_samples.cpp ARGS ${OTARU_TEST_SAMPLES_DIR} ${lens_pictures_arg})
    target_link_libraries(test_raw_lens_samples PRIVATE otaru_raw)
    set_tests_properties(raw_lens_samples PROPERTIES LABELS slow)
else()
    message(STATUS "CC0 samples not found in ${OTARU_TEST_SAMPLES_DIR}: test 'raw_lens_samples' is NOT registered")
endif()

# The seven public CC0 Fujifilm RAFs (plan 17 task 4b, tests only, never in the repo): fuji_raws are the manifest entries that are
# present on disk (same rule as cc0_raws); every Fuji test needs all seven, else none is registered.
set(fuji_raws)
set(fuji_manifest_file ${OTARU_TEST_FUJI_DIR}/manifest.json)
if(EXISTS ${fuji_manifest_file})
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${fuji_manifest_file})
    file(READ ${fuji_manifest_file} fuji_manifest)
    string(JSON n_fuji LENGTH "${fuji_manifest}")
    math(EXPR last_fuji "${n_fuji} - 1")
    foreach(i RANGE ${last_fuji})
        string(JSON fuji_file GET "${fuji_manifest}" ${i} file)
        string(JSON fuji_license GET "${fuji_manifest}" ${i} license)
        if(fuji_license MATCHES "^CC0" AND fuji_file MATCHES "^[^/\\\\]+$" AND NOT fuji_file MATCHES "^\\.\\.?$"
           AND EXISTS ${OTARU_TEST_FUJI_DIR}/${fuji_file} AND NOT IS_DIRECTORY ${OTARU_TEST_FUJI_DIR}/${fuji_file})
            list(APPEND fuji_raws ${OTARU_TEST_FUJI_DIR}/${fuji_file})
        endif()
    endforeach()
endif()
list(LENGTH fuji_raws n_fuji_raws)
if(NOT n_fuji_raws EQUAL 7)
    set(fuji_raws)
    message(STATUS "Fujifilm CC0 samples (7 files) not complete in ${OTARU_TEST_FUJI_DIR}: tests 'raw_fuji', 'raw_header_fuji', 'look_fuji', 'oracle_decode_parity_fuji_*' and 'fullframe_fuji_*' are NOT registered")
else()
    otaru_test(raw_fuji test_raw_fuji.cpp ARGS ${OTARU_TEST_FUJI_DIR})
    target_link_libraries(test_raw_fuji PRIVATE otaru_raw libraw)
    target_include_directories(test_raw_fuji PRIVATE ${CMAKE_SOURCE_DIR}/third_party)
    set_tests_properties(raw_fuji PROPERTIES ENVIRONMENT OMP_NUM_THREADS=1)
    add_test(NAME raw_header_fuji COMMAND test_raw_header ${OTARU_TEST_FUJI_DIR} ${CMAKE_CURRENT_BINARY_DIR}/raw_header_fuji)
endif()

if(EXISTS ${OTARU_TEST_RAW_DIR}/_DSC3615.ARW AND EXISTS ${OTARU_TEST_RAW_DIR}/_DSC5615.ARW
   AND EXISTS ${OTARU_TEST_RAW_DIR}/_DSC3772.ARW AND EXISTS ${OTARU_TEST_RAW_DIR}/_DSC7166.ARW)
    otaru_test(raw_m6 test_raw_m6.cpp ARGS ${OTARU_TEST_RAW_DIR})
    target_link_libraries(test_raw_m6 PRIVATE otaru_raw)
else()
    message(STATUS "RAW fixtures (_DSC3615, _DSC5615, _DSC3772, _DSC7166) not found in ${OTARU_TEST_RAW_DIR}: test 'raw_m6' is NOT registered")
endif()

set(fx3_arg "")
if(APPLE)   # no FX3 photos there: the CC0 RAWs only
    set(fx3_arg -)
elseif(EXISTS ${OTARU_TEST_RAW_DIR}/_DSC3615.ARW AND EXISTS ${OTARU_TEST_RAW_DIR}/_DSC5615.ARW
       AND EXISTS ${OTARU_TEST_RAW_DIR}/_DSC3772.ARW AND EXISTS ${OTARU_TEST_RAW_DIR}/_DSC7166.ARW)
    set(fx3_arg ${OTARU_TEST_RAW_DIR})
endif()
if(EXISTS ${OTARU_TEST_SAMPLES_DIR}/manifest.json AND NOT fx3_arg STREQUAL "")
    # raw_decode_hashes (plan 17 task 1, P17-R14): the decode of the 12 CC0 RAWs and 4 FX3 photos is bit-identical across LibRaw changes
    otaru_test(raw_decode_hashes test_raw_hashes.cpp ARGS ${OTARU_TEST_SAMPLES_DIR} ${fx3_arg})
    target_link_libraries(test_raw_decode_hashes PRIVATE otaru_raw)
    target_include_directories(test_raw_decode_hashes PRIVATE ${CMAKE_SOURCE_DIR}/third_party)   # nlohmann: the manifest
    set_tests_properties(raw_decode_hashes PROPERTIES LABELS slow RUN_SERIAL TRUE)
    # raw_decode_peak_* (plan 17c tasks 1, 4): the peak commit of one decode_as_shot in a fresh process, at most LibRaw's image (8 bytes
    # a pixel) and the codes (6) plus 64 MiB
    target_link_libraries(test_raw_decode_hashes PRIVATE psapi)
    foreach(peak_case hasselblad:Hasselblad_X1D_II_50C_16bit_43.3FR sony:Sony_ILCE-7M4_14bit_32.ARW)
        string(REPLACE ":" ";" peak_parts ${peak_case})
        list(GET peak_parts 0 peak_name)
        list(GET peak_parts 1 peak_file)
        add_test(NAME raw_decode_peak_${peak_name} COMMAND test_raw_decode_hashes --peak ${OTARU_TEST_SAMPLES_DIR}/${peak_file}
                 --max-bytes-per-px 14 --slack-mib 64)
        set_tests_properties(raw_decode_peak_${peak_name} PROPERTIES LABELS slow RUN_SERIAL TRUE)
    endforeach()
    # raw_half_* (plan 17d task 1): decode_half's peak commit and stages in a fresh process, and its 24 output hashes. The limits (task 5,
    # targets T1, T2): 300 MB (286 MiB) at the Hasselblad's 51.39 MP, owner 2026-12-07; the Nikon at the same 5.84 bytes a RAW pixel,
    # 4 x 3032 x 2020 = 24.50 MP -> 136.4 MiB
    add_test(NAME raw_half_hashes COMMAND test_raw_decode_hashes --half-hashes ${OTARU_TEST_SAMPLES_DIR})
    add_test(NAME raw_half_peak_hasselblad COMMAND test_raw_decode_hashes --half-peak ${OTARU_TEST_SAMPLES_DIR}/Hasselblad_X1D_II_50C_16bit_43.3FR
             --max-mib 286)
    add_test(NAME raw_half_peak_nikon COMMAND test_raw_decode_hashes --half-peak ${OTARU_TEST_SAMPLES_DIR}/Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF
             --max-mib 136.4)
    set_tests_properties(raw_half_hashes raw_half_peak_hasselblad raw_half_peak_nikon PROPERTIES LABELS slow RUN_SERIAL TRUE)
    if(APPLE)   # macOS keeps freed large blocks otherwise, which the peaks would count
        set_tests_properties(raw_decode_peak_hasselblad raw_decode_peak_sony raw_half_peak_hasselblad raw_half_peak_nikon
                             PROPERTIES ENVIRONMENT MallocLargeCache=0)
    endif()
    set(OTARU_TEST_NEW_CAMERAS_DIR "${OTARU_TEST_SAMPLES_DIR}/../otaru-new-cameras" CACHE PATH "RAWs of cameras newer than the manifest (read-only)")
    if(EXISTS ${OTARU_TEST_NEW_CAMERAS_DIR}/Sony_A7V_hq.ARW)
        add_test(NAME raw_new_cameras COMMAND test_raw_decode_hashes --new-cameras ${OTARU_TEST_NEW_CAMERAS_DIR})
        set_tests_properties(raw_new_cameras PROPERTIES LABELS slow RUN_SERIAL TRUE)
    endif()
    # picture_decode_peak_* (plan 17d tasks 1, 4): the peak commit of one decode_as_shot of a 24 MP JPEG and a 50 MP TIFF. The limits are
    # targets N1, N2 (P17d-R6): the decode kept 6 bytes a pixel of codes and made 12 of floats; it keeps the codes only, 3 (8-bit) or 6
    # (16-bit). j24: before 18.05 bytes a pixel (413.1 MiB, task 1) less 90 % of the 15 saved = 18.05 - 13.5 = 4.55 (104.1 MiB);
    # t50: before 18.06 (867.0 MiB) less 90 % of the 12 saved = 18.06 - 10.8 = 7.26 (348.5 MiB). No slack.
    add_test(NAME picture_decode_peak_j24 COMMAND test_raw_decode_hashes --peak ${CMAKE_CURRENT_BINARY_DIR}/big_pictures/j1.jpg
             --max-bytes-per-px 4.55 --slack-mib 0)
    add_test(NAME picture_decode_peak_t50 COMMAND test_raw_decode_hashes --peak ${CMAKE_CURRENT_BINARY_DIR}/big_pictures/t1.tif
             --max-bytes-per-px 7.26 --slack-mib 0)
    set_tests_properties(picture_decode_peak_j24 picture_decode_peak_t50 PROPERTIES LABELS slow RUN_SERIAL TRUE FIXTURES_REQUIRED big_pictures)
else()
    message(STATUS "CC0 samples or the four FX3 photos not found: test 'raw_decode_hashes' is NOT registered")
endif()

# raw_finish (plan 37 task 2): the threaded end of LibRaw's decode gives the unmodified LibRaw's bytes at every thread count
if(EXISTS ${OTARU_TEST_SAMPLES_DIR}/Panasonic_DC-S5_32.RW2)
    otaru_test(raw_finish test_raw_finish.cpp ARGS ${OTARU_TEST_SAMPLES_DIR})
    target_link_libraries(test_raw_finish PRIVATE libraw)
    set_tests_properties(raw_finish PROPERTIES LABELS slow RUN_SERIAL TRUE)
endif()

# raw_xtrans_threads (plan 17 task 4c, owner 2026-12-05): the X-Trans demosaic gives the one-thread bits on every thread count
if(fuji_raws AND EXISTS ${OTARU_TEST_SAMPLES_DIR}/Fujifilm_X-T5_14bit_14bit_compressed_32.RAF)
    otaru_test(raw_xtrans_threads test_raw_xtrans_threads.cpp ARGS ${OTARU_TEST_SAMPLES_DIR} ${OTARU_TEST_FUJI_DIR})
    target_link_libraries(test_raw_xtrans_threads PRIVATE otaru_raw)
    otaru_test_openmp(test_raw_xtrans_threads)
    set_tests_properties(raw_xtrans_threads PROPERTIES LABELS slow RUN_SERIAL TRUE TIMEOUT 900)
else()
    message(STATUS "Fujifilm X-T5 or the Fujifilm samples not found: test 'raw_xtrans_threads' is NOT registered")
endif()

# raw_dng_twins (plan 17 task 1): deflate and lossy-JPEG DNGs and a RAW without a JPEG, made by the oracle venv from a CC0 Sony ARW
if(OTARU_ORACLE_PYTHON AND EXISTS ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW)
    add_test(NAME raw_dng_twins_make
        COMMAND ${CMAKE_COMMAND}
            -DPYTHON=${OTARU_ORACLE_PYTHON}
            -DSCRIPT=${CMAKE_SOURCE_DIR}/tools/oracle/make_test_dng.py
            -DARW=${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW
            -DOUTDIR=${CMAKE_CURRENT_BINARY_DIR}/raw_dng_twins
            -P ${CMAKE_CURRENT_SOURCE_DIR}/raw_dng_twins_make.cmake)
    set_tests_properties(raw_dng_twins_make PROPERTIES FIXTURES_SETUP raw_dng_twins RESOURCE_LOCK oracle_python LABELS slow)
    otaru_test(raw_dng_twins test_raw_dng_twins.cpp ARGS ${CMAKE_CURRENT_BINARY_DIR}/raw_dng_twins)
    target_link_libraries(test_raw_dng_twins PRIVATE otaru_raw)
    set_tests_properties(raw_dng_twins PROPERTIES FIXTURES_REQUIRED raw_dng_twins LABELS slow)
else()
    message(STATUS "OTARU_ORACLE_PYTHON or the CC0 Sony ARW not found: test 'raw_dng_twins' is NOT registered")
endif()

if(EXISTS ${OTARU_TEST_RAW_DIR}/_DSC3615.ARW)
    # argv[2]: a scratch folder under the build tree (the --output-gamut render, P10-R2), removed by exact name
    otaru_test(cli test_cli.cpp ARGS ${OTARU_TEST_RAW_DIR} ${CMAKE_CURRENT_BINARY_DIR}/cli_gamut)
    target_link_libraries(test_cli PRIVATE otaru_cli_core)
    target_include_directories(test_cli PRIVATE ${CMAKE_SOURCE_DIR}/third_party)   # nlohmann: engine/settings_json.hpp (cli_render_geometry)
    add_dependencies(test_cli otaru_data)
else()
    message(STATUS "RAW fixture _DSC3615.ARW not found in ${OTARU_TEST_RAW_DIR}: test 'cli' is NOT registered")
endif()

# Decode parity against the Python oracle (needs OTARU_ORACLE_PYTHON and the fixture).
if(OTARU_ORACLE_PYTHON)
    add_custom_target(oracle_parity_deps ALL DEPENDS otaru-cli)
    foreach(pair landscape:_DSC3615 portrait:_DSC5615)
        string(REPLACE ":" ";" pair_l ${pair})
        list(GET pair_l 0 kind)
        list(GET pair_l 1 stem)
        if(EXISTS ${OTARU_TEST_RAW_DIR}/${stem}.ARW)
            add_test(NAME oracle_decode_parity_${kind}
                COMMAND ${CMAKE_COMMAND}
                    -DCLI=$<TARGET_FILE:otaru-cli>
                    -DPYTHON=${OTARU_ORACLE_PYTHON}
                    -DTOOLS=${CMAKE_SOURCE_DIR}/tools/oracle
                    -DINPUT=${OTARU_TEST_RAW_DIR}/${stem}.ARW
                    -DOUTDIR=${CMAKE_BINARY_DIR}/oracle/${kind}
                    -P ${CMAKE_CURRENT_SOURCE_DIR}/oracle_decode_parity.cmake)
        else()
            message(WARNING "OTARU_ORACLE_PYTHON is set but ${stem}.ARW not found in ${OTARU_TEST_RAW_DIR}: test 'oracle_decode_parity_${kind}' is NOT registered")
        endif()
    endforeach()
else()
    message(STATUS "OTARU_ORACLE_PYTHON not set: tests 'oracle_decode_parity_landscape' and 'oracle_decode_parity_portrait' are NOT registered")
endif()

# Baked colour-science data must match a fresh bake from the oracle, byte for byte.
if(OTARU_ORACLE_PYTHON)
    add_test(NAME oracle_baked_check
        COMMAND ${OTARU_ORACLE_PYTHON} -I ${CMAKE_SOURCE_DIR}/tools/oracle/bake_constants.py
                ${CMAKE_SOURCE_DIR}/data/baked --check)
else()
    message(STATUS "OTARU_ORACLE_PYTHON not set: test 'oracle_baked_check' is NOT registered")
endif()

# Stage taps from spektrafilm (tools/oracle/dump_taps.py), one folder per <case>_<input>:
#   fixture oracle_taps_synth: every case of cases.json x synthetic 257x131 (seed 1), plus portra400_endura x 1x7 (seed 2),
#     portra400_endura_spatial x 1x7 (seed 2), mist_cinebloom x 9x4 (seed 3) and mist_black_pro_mist x 1x7 (seed 2)
#   fixture oracle_taps_crops: centred 1024x1024 crops of the decoded _DSC3615 / _DSC5615
#   fixture oracle_taps_lights: 1024x1024 light-source crops of _DSC3772 / _DSC7166 (spatial-effect cases)
#   fixture oracle_taps_grain: 512x512 crops of the four photos for the stochastic cases (plan 4)
#   fixture oracle_units: unit references of the spatial filters (tools/oracle/dump_spatial_units.py)
# Folder lists: synth_dirs / crop_dirs hold the plan-2 per-pixel cases (plan2_cases); every other case of cases.json
# lands in spatial_synth_dirs / spatial_crop_dirs, except the cases with stochastic effects on (no "stochastic_effects"
# key or true): stochastic_synth_dirs / stochastic_crop_dirs. Every folder gets every stage test, render_* and oracle_compare_*;
# print_* lists leave out scan_film cases (no print taps).
# Every fixture that runs Python holds RESOURCE_LOCK oracle_python: heavy Python never runs twice at once, also with ctest -j.
set(taps_synth_dir ${CMAKE_BINARY_DIR}/oracle/taps_synth)
set(taps_crops_dir ${CMAKE_BINARY_DIR}/oracle/taps_crops)
set(taps_lights_dir ${CMAKE_BINARY_DIR}/oracle/taps_lights)
set(taps_grain_dir ${CMAKE_BINARY_DIR}/oracle/taps_grain)
set(units_dir ${CMAKE_BINARY_DIR}/oracle/units)
set(decode_dir ${CMAKE_BINARY_DIR}/oracle/decode)
set(plan2_cases portra400_endura velvia100_scan vision3_500t_2383 ektar100_crystal portra400_endura_ctrl)
set(synth_dirs)
set(crop_dirs)
set(print_synth_dirs)   # print-route cases only: scan_film cases have no log_e_print / cmy_print taps
set(print_crop_dirs)
set(spatial_synth_dirs)
set(spatial_crop_dirs)
set(print_spatial_synth_dirs)
set(print_spatial_crop_dirs)
set(stochastic_synth_dirs)
set(stochastic_crop_dirs)
set(print_stochastic_synth_dirs)
set(print_stochastic_crop_dirs)
if(OTARU_ORACLE_PYTHON)
    set(cases_json_file ${CMAKE_SOURCE_DIR}/tools/oracle/cases.json)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${cases_json_file})
    file(READ ${cases_json_file} cases_json)
    string(JSON n_cases LENGTH "${cases_json}")
    math(EXPR last_case "${n_cases} - 1")
    set(synth_jobs)
    foreach(i RANGE ${last_case})
        string(JSON case MEMBER "${cases_json}" ${i})
        if(case MATCHES "^negs_")   # plan 15d: full-frame and precompute only, no synthetic GPU taps (P15d-R13)
            continue()
        endif()
        list(APPEND synth_jobs "--case,${case},--synthetic,257,131,1")
        set(dir ${taps_synth_dir}/${case}_synth257x131s1)
        string(JSON scan_film ERROR_VARIABLE no_scan_film GET "${cases_json}" ${case} scan_film)
        string(JSON stochastic ERROR_VARIABLE no_stochastic GET "${cases_json}" ${case} stochastic_effects)
        string(JSON space ERROR_VARIABLE no_space GET "${cases_json}" ${case} output_space)
        if(NOT no_space)   # P10-R23: oracle_compare_<folder> decodes in the case's output space (render_tests)
            set(output_space_${case}_synth257x131s1 "${space}")
        endif()
        if(no_stochastic OR stochastic)
            list(APPEND stochastic_synth_dirs ${dir})
            if(no_scan_film OR NOT scan_film)
                list(APPEND print_stochastic_synth_dirs ${dir})
            endif()
        elseif(case IN_LIST plan2_cases)
            list(APPEND synth_dirs ${dir})
            if(no_scan_film OR NOT scan_film)
                list(APPEND print_synth_dirs ${dir})
            endif()
        else()
            list(APPEND spatial_synth_dirs ${dir})
            if(no_scan_film OR NOT scan_film)
                list(APPEND print_spatial_synth_dirs ${dir})
            endif()
        endif()
    endforeach()
    list(APPEND synth_jobs "--case,portra400_endura,--synthetic,1,7,2")
    list(APPEND synth_dirs ${taps_synth_dir}/portra400_endura_synth1x7s2)
    list(APPEND print_synth_dirs ${taps_synth_dir}/portra400_endura_synth1x7s2)
    foreach(job portra400_endura_spatial:1:7:2 mist_cinebloom:9:4:3 mist_black_pro_mist:1:7:2)   # case:W:H:seed
        string(REPLACE ":" ";" job_l ${job})
        list(GET job_l 0 case)
        list(GET job_l 1 w)
        list(GET job_l 2 h)
        list(GET job_l 3 seed)
        list(APPEND synth_jobs "--case,${case},--synthetic,${w},${h},${seed}")
        list(APPEND spatial_synth_dirs ${taps_synth_dir}/${case}_synth${w}x${h}s${seed})
        list(APPEND print_spatial_synth_dirs ${taps_synth_dir}/${case}_synth${w}x${h}s${seed})
    endforeach()
    list(APPEND synth_jobs "--case,portra400_endura_stochastic,--synthetic,1,7,2")
    list(APPEND stochastic_synth_dirs ${taps_synth_dir}/portra400_endura_stochastic_synth1x7s2)
    list(APPEND print_stochastic_synth_dirs ${taps_synth_dir}/portra400_endura_stochastic_synth1x7s2)
    list(JOIN synth_jobs "|" synth_jobs)
    add_test(NAME oracle_taps_synth
        COMMAND ${CMAKE_COMMAND}
            -DPYTHON=${OTARU_ORACLE_PYTHON}
            -DSCRIPT=${CMAKE_SOURCE_DIR}/tools/oracle/dump_taps.py
            -DOUTDIR=${taps_synth_dir}
            "-DJOBS=${synth_jobs}"
            -P ${CMAKE_CURRENT_SOURCE_DIR}/oracle_taps.cmake)
    set_tests_properties(oracle_taps_synth PROPERTIES FIXTURES_SETUP oracle_taps_synth RESOURCE_LOCK oracle_python)

    if(EXISTS ${OTARU_TEST_RAW_DIR}/_DSC3615.ARW AND EXISTS ${OTARU_TEST_RAW_DIR}/_DSC5615.ARW)
        set(size__DSC3615 2848 4256)   # decoded H W: landscape
        set(size__DSC5615 4256 2848)   # portrait
        set(crop_jobs)
        foreach(pair portra400_endura:_DSC3615 portra400_endura:_DSC5615 velvia100_scan:_DSC3615 vision3_500t_2383:_DSC5615)
            string(REPLACE ":" ";" pair_l ${pair})
            list(GET pair_l 0 case)
            list(GET pair_l 1 stem)
            list(GET size_${stem} 0 h)
            list(GET size_${stem} 1 w)
            math(EXPR y "(${h} - 1024) / 2")
            math(EXPR x "(${w} - 1024) / 2")
            list(APPEND crop_jobs "--case,${case},--input,${decode_dir}/${stem}.npy,--crop,${y},${x},1024,1024")
            list(APPEND crop_dirs ${taps_crops_dir}/${case}_${stem}_${y}_${x}_1024x1024)
            string(JSON scan_film ERROR_VARIABLE no_scan_film GET "${cases_json}" ${case} scan_film)
            if(no_scan_film OR NOT scan_film)
                list(APPEND print_crop_dirs ${taps_crops_dir}/${case}_${stem}_${y}_${x}_1024x1024)
            endif()
        endforeach()
        list(JOIN crop_jobs "|" crop_jobs)
        set(decodes)
        foreach(stem _DSC3615 _DSC5615)
            list(JOIN size_${stem} "," size)
            list(APPEND decodes "${stem},${size}")
        endforeach()
        list(JOIN decodes "|" decodes)
        add_test(NAME oracle_taps_crops
            COMMAND ${CMAKE_COMMAND}
                -DPYTHON=${OTARU_ORACLE_PYTHON}
                -DSCRIPT=${CMAKE_SOURCE_DIR}/tools/oracle/dump_taps.py
                -DOUTDIR=${taps_crops_dir}
                "-DJOBS=${crop_jobs}"
                -DCLI=$<TARGET_FILE:otaru-cli>
                -DRAW_DIR=${OTARU_TEST_RAW_DIR}
                -DDECODE_DIR=${decode_dir}
                "-DDECODES=${decodes}"
                -P ${CMAKE_CURRENT_SOURCE_DIR}/oracle_taps.cmake)
        set_tests_properties(oracle_taps_crops PROPERTIES FIXTURES_SETUP oracle_taps_crops RESOURCE_LOCK oracle_python)
    else()
        message(WARNING "OTARU_ORACLE_PYTHON is set but _DSC3615.ARW/_DSC5615.ARW not found in ${OTARU_TEST_RAW_DIR}: test 'oracle_taps_crops' and its stage_*, render_* and oracle_compare_* tests are NOT registered; 'autoexposure' skips the full photos")
    endif()

    # Light-source photos (plan 3): 1024x1024 crops around the street lamps (_DSC3772) and the neon signs (_DSC7166).
    if(EXISTS ${OTARU_TEST_RAW_DIR}/_DSC3772.ARW AND EXISTS ${OTARU_TEST_RAW_DIR}/_DSC7166.ARW)
        set(size__DSC3772 4256 2848)   # decoded H W: portrait
        set(size__DSC7166 2848 4256)   # landscape
        set(crop__DSC3772 400 1000)    # y x
        set(crop__DSC7166 1000 2200)
        set(light_jobs)
        foreach(pair portra400_endura_spatial:_DSC3772 portra400_endura_spatial:_DSC7166
                gold200_supra_spatial:_DSC7166 velvia100_scan_spatial:_DSC7166 portra400_endura_halation_x3:_DSC7166
                vision3_500t_2383_spatial:_DSC3772 portra400_endura_boost_lens:_DSC3772 portra400_endura_boost_nospatial:_DSC3772
                mist_glimmerglass:_DSC3772 mist_black_pro_mist:_DSC7166 mist_pro_mist:_DSC3772 mist_cinebloom:_DSC7166
                enlarger_mist_pro_mist:_DSC7166)
            string(REPLACE ":" ";" pair_l ${pair})
            list(GET pair_l 0 case)
            list(GET pair_l 1 stem)
            list(GET crop_${stem} 0 y)
            list(GET crop_${stem} 1 x)
            list(APPEND light_jobs "--case,${case},--input,${decode_dir}/${stem}.npy,--crop,${y},${x},1024,1024")
            set(dir ${taps_lights_dir}/${case}_${stem}_${y}_${x}_1024x1024)
            list(APPEND spatial_crop_dirs ${dir})
            string(JSON scan_film ERROR_VARIABLE no_scan_film GET "${cases_json}" ${case} scan_film)
            if(no_scan_film OR NOT scan_film)
                list(APPEND print_spatial_crop_dirs ${dir})
            endif()
        endforeach()
        list(JOIN light_jobs "|" light_jobs)
        set(light_decodes)
        foreach(stem _DSC3772 _DSC7166)
            list(JOIN size_${stem} "," size)
            list(APPEND light_decodes "${stem},${size}")
        endforeach()
        list(JOIN light_decodes "|" light_decodes)
        add_test(NAME oracle_taps_lights
            COMMAND ${CMAKE_COMMAND}
                -DPYTHON=${OTARU_ORACLE_PYTHON}
                -DSCRIPT=${CMAKE_SOURCE_DIR}/tools/oracle/dump_taps.py
                -DOUTDIR=${taps_lights_dir}
                "-DJOBS=${light_jobs}"
                -DCLI=$<TARGET_FILE:otaru-cli>
                -DRAW_DIR=${OTARU_TEST_RAW_DIR}
                -DDECODE_DIR=${decode_dir}
                "-DDECODES=${light_decodes}"
                -P ${CMAKE_CURRENT_SOURCE_DIR}/oracle_taps.cmake)
        set_tests_properties(oracle_taps_lights PROPERTIES FIXTURES_SETUP oracle_taps_lights RESOURCE_LOCK oracle_python)
    else()
        message(WARNING "OTARU_ORACLE_PYTHON is set but _DSC3772.ARW/_DSC7166.ARW not found in ${OTARU_TEST_RAW_DIR}: test 'oracle_taps_lights' and its stage_* tests are NOT registered")
    endif()

    # Stochastic cases (plan 4): 512x512 crops of all four photos (eye / sky / wall / lights), the cases of the plan's task 2.
    if(EXISTS ${OTARU_TEST_RAW_DIR}/_DSC3615.ARW AND EXISTS ${OTARU_TEST_RAW_DIR}/_DSC5615.ARW
       AND EXISTS ${OTARU_TEST_RAW_DIR}/_DSC3772.ARW AND EXISTS ${OTARU_TEST_RAW_DIR}/_DSC7166.ARW)
        set(grain_jobs)
        foreach(entry portra400_endura_stochastic:_DSC3772:3712:0
                portra400_endura_grain:_DSC3615:0:3200 vision3_500t_2383_grain:_DSC3615:0:3200
                gold200_supra_grain:_DSC5615:2560:256
                portra400_endura_stochastic:_DSC7166:1000:2200 velvia100_scan_grain:_DSC7166:1000:2200
                portra400_endura_grain_coarse:_DSC7166:1000:2200)   # case:photo:y:x
            string(REPLACE ":" ";" entry_l ${entry})
            list(GET entry_l 0 case)
            list(GET entry_l 1 stem)
            list(GET entry_l 2 y)
            list(GET entry_l 3 x)
            list(APPEND grain_jobs "--case,${case},--input,${decode_dir}/${stem}.npy,--crop,${y},${x},512,512")
            set(dir ${taps_grain_dir}/${case}_${stem}_${y}_${x}_512x512)
            list(APPEND stochastic_crop_dirs ${dir})
            string(JSON scan_film ERROR_VARIABLE no_scan_film GET "${cases_json}" ${case} scan_film)
            if(no_scan_film OR NOT scan_film)
                list(APPEND print_stochastic_crop_dirs ${dir})
            endif()
        endforeach()
        list(JOIN grain_jobs "|" grain_jobs)
        set(grain_decodes "_DSC3615,2848,4256|_DSC5615,4256,2848|_DSC3772,4256,2848|_DSC7166,2848,4256")   # stem,H,W
        add_test(NAME oracle_taps_grain
            COMMAND ${CMAKE_COMMAND}
                -DPYTHON=${OTARU_ORACLE_PYTHON}
                -DSCRIPT=${CMAKE_SOURCE_DIR}/tools/oracle/dump_taps.py
                -DOUTDIR=${taps_grain_dir}
                "-DJOBS=${grain_jobs}"
                -DCLI=$<TARGET_FILE:otaru-cli>
                -DRAW_DIR=${OTARU_TEST_RAW_DIR}
                -DDECODE_DIR=${decode_dir}
                "-DDECODES=${grain_decodes}"
                -P ${CMAKE_CURRENT_SOURCE_DIR}/oracle_taps.cmake)
        set_tests_properties(oracle_taps_grain PROPERTIES FIXTURES_SETUP oracle_taps_grain RESOURCE_LOCK oracle_python)
    else()
        message(WARNING "OTARU_ORACLE_PYTHON is set but one of _DSC3615/_DSC5615/_DSC3772/_DSC7166.ARW is missing in ${OTARU_TEST_RAW_DIR}: test 'oracle_taps_grain' and its stage_* tests are NOT registered")
    endif()

    # Unit references of the spatial filters; the C++ filter tests (later tasks) require fixture oracle_units.
    add_test(NAME oracle_units
        COMMAND ${OTARU_ORACLE_PYTHON} -I ${CMAKE_SOURCE_DIR}/tools/oracle/dump_spatial_units.py ${units_dir} --self-check)
    set_tests_properties(oracle_units PROPERTIES FIXTURES_SETUP oracle_units RESOURCE_LOCK oracle_python)
else()
    message(STATUS "OTARU_ORACLE_PYTHON not set: tests 'oracle_taps_synth', 'oracle_taps_crops' and all stage_*, render_* and oracle_compare_* tests are NOT registered; 'autoexposure' checks edge images only")
endif()

# Blur library (engine/blur.hpp): blur_basic always; blur_gauss / blur_expo run test_blur on every gauss_* / expo_*
# folder of the fixture oracle_units (one CTest per kind: the folders exist only after the fixture has run).
add_executable(test_blur test_blur.cpp)
target_include_directories(test_blur PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/third_party)
otaru_warnings(test_blur)
target_link_libraries(test_blur PRIVATE otaru_engine)
add_test(NAME blur_basic COMMAND test_blur basic)
if(OTARU_ORACLE_PYTHON)
    foreach(kind gauss expo)
        add_test(NAME blur_${kind} COMMAND test_blur ${kind} ${units_dir})
        set_tests_properties(blur_${kind} PROPERTIES FIXTURES_REQUIRED oracle_units)
    endforeach()
else()
    message(STATUS "OTARU_ORACLE_PYTHON not set: tests 'blur_gauss' and 'blur_expo' are NOT registered")
endif()

# Highlight boost (otaru::Boost): boost_near_onset always; boost_units runs test_boost on every boost_* folder of the
# fixture oracle_units.
add_executable(test_boost test_boost.cpp)
target_include_directories(test_boost PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/third_party)
otaru_warnings(test_boost)
target_link_libraries(test_boost PRIVATE otaru_engine)
add_test(NAME boost_near_onset COMMAND test_boost near_onset)
if(OTARU_ORACLE_PYTHON)
    add_test(NAME boost_units COMMAND test_boost ${units_dir})
    set_tests_properties(boost_units PROPERTIES FIXTURES_REQUIRED oracle_units)
else()
    message(STATUS "OTARU_ORACLE_PYTHON not set: test 'boost_units' is NOT registered")
endif()

# GPU FFT (otaru::Fft2d): fft_basic always; fft_units runs test_fft on every fft_* folder of the fixture oracle_units.
add_executable(test_fft test_fft.cpp)
target_include_directories(test_fft PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
otaru_warnings(test_fft)
target_link_libraries(test_fft PRIVATE otaru_engine)
add_test(NAME fft_basic COMMAND test_fft basic)
if(OTARU_ORACLE_PYTHON)
    add_test(NAME fft_units COMMAND test_fft ${units_dir})
    set_tests_properties(fft_units PROPERTIES FIXTURES_REQUIRED oracle_units)
else()
    message(STATUS "OTARU_ORACLE_PYTHON not set: test 'fft_units' is NOT registered")
endif()

# Sub-layer interpolation of the grain (engine/shaders/layer_interp.glsl): layer_interp_units runs test_layer_interp on
# every layer_interp_* folder of the fixture oracle_units.
if(OTARU_ORACLE_PYTHON)
    add_executable(test_layer_interp test_layer_interp.cpp)
    target_include_directories(test_layer_interp PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/third_party)
    otaru_warnings(test_layer_interp)
    target_link_libraries(test_layer_interp PRIVATE otaru_engine)
    add_dependencies(test_layer_interp otaru_data)
    otaru_add_shaders(test_layer_interp ${CMAKE_CURRENT_SOURCE_DIR}/shaders/layer_interp_probe.comp)
    add_test(NAME layer_interp_units COMMAND test_layer_interp ${units_dir})
    set_tests_properties(layer_interp_units PROPERTIES FIXTURES_REQUIRED oracle_units)
else()
    message(STATUS "OTARU_ORACLE_PYTHON not set: test 'layer_interp_units' is NOT registered")
endif()

# Mist (engine/mist.hpp): mist_basic always; mist_kernel_units / mist_units run test_mist on every mist_kernel_* /
# mist_* folder of the fixture oracle_units.
add_executable(test_mist test_mist.cpp)
target_include_directories(test_mist PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/third_party)
otaru_warnings(test_mist)
target_link_libraries(test_mist PRIVATE otaru_engine)
add_test(NAME mist_basic COMMAND test_mist basic)
if(OTARU_ORACLE_PYTHON)
    add_test(NAME mist_kernel_units COMMAND test_mist kernel ${units_dir})
    add_test(NAME mist_units COMMAND test_mist apply ${units_dir})
    set_tests_properties(mist_kernel_units mist_units PROPERTIES FIXTURES_REQUIRED oracle_units)
else()
    message(STATUS "OTARU_ORACLE_PYTHON not set: tests 'mist_kernel_units' and 'mist_units' are NOT registered")
endif()

# Stage tests: test_stage <stage> <case_dir> -> CTest stage_<stage>_<case_dir name>
add_executable(test_stage test_stage.cpp)
target_include_directories(test_stage PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/third_party)
otaru_warnings(test_stage)
target_link_libraries(test_stage PRIVATE otaru_engine)
add_dependencies(test_stage otaru_data)
function(stage_tests stage fixture)
    foreach(dir ${ARGN})
        get_filename_component(name ${dir} NAME)
        add_test(NAME stage_${stage}_${name} COMMAND test_stage ${stage} ${dir})
        set_tests_properties(stage_${stage}_${name} PROPERTIES FIXTURES_REQUIRED ${fixture})
    endforeach()
endfunction()
stage_tests(expose oracle_taps_synth ${synth_dirs})
stage_tests(expose oracle_taps_crops ${crop_dirs})
stage_tests(develop oracle_taps_synth ${synth_dirs})
stage_tests(develop oracle_taps_crops ${crop_dirs})
stage_tests(print_expose oracle_taps_synth ${print_synth_dirs})
stage_tests(print_expose oracle_taps_crops ${print_crop_dirs})
stage_tests(print_develop oracle_taps_synth ${print_synth_dirs})
stage_tests(print_develop oracle_taps_crops ${print_crop_dirs})
foreach(stage scan compress encode)
    stage_tests(${stage} oracle_taps_synth ${synth_dirs})
    stage_tests(${stage} oracle_taps_crops ${crop_dirs})
endforeach()
# Spatial-effect cases.
stage_tests(expose oracle_taps_synth ${spatial_synth_dirs})
stage_tests(expose oracle_taps_lights ${spatial_crop_dirs})
stage_tests(develop oracle_taps_synth ${spatial_synth_dirs})
stage_tests(develop oracle_taps_lights ${spatial_crop_dirs})
stage_tests(print_expose oracle_taps_synth ${print_spatial_synth_dirs})
stage_tests(print_expose oracle_taps_lights ${print_spatial_crop_dirs})
stage_tests(print_develop oracle_taps_synth ${print_spatial_synth_dirs})
stage_tests(print_develop oracle_taps_lights ${print_spatial_crop_dirs})
foreach(stage scan compress encode)
    stage_tests(${stage} oracle_taps_synth ${spatial_synth_dirs})
    stage_tests(${stage} oracle_taps_lights ${spatial_crop_dirs})
endforeach()

# Stochastic cases: the stages that take Python taps as input and are untouched by grain and glare (plan 4 task 2), and
# develop with the grain (task 4; test_stage injects the folder's grain_counts.npy), scan with the glare (task 5;
# glare_field.npy), and render_* / oracle_compare_* with both injected.
stage_tests(develop oracle_taps_synth ${stochastic_synth_dirs})
stage_tests(develop oracle_taps_grain ${stochastic_crop_dirs})
foreach(stage expose scan compress encode)
    stage_tests(${stage} oracle_taps_synth ${stochastic_synth_dirs})
    stage_tests(${stage} oracle_taps_grain ${stochastic_crop_dirs})
endforeach()
stage_tests(print_expose oracle_taps_synth ${print_stochastic_synth_dirs})
stage_tests(print_expose oracle_taps_grain ${print_stochastic_crop_dirs})
stage_tests(print_develop oracle_taps_synth ${print_stochastic_synth_dirs})
stage_tests(print_develop oracle_taps_grain ${print_stochastic_crop_dirs})

# cam16_classic (P10-R2, P10-R22, F4): the output gamut stage in today's CAM16-UCS form against each synthetic
# folder's rgb_compressed_classic.npy (28bf883's cam16ucs with 3bb2c2d's defaults). stage_compress_* is oklch.
foreach(dir ${synth_dirs} ${spatial_synth_dirs} ${stochastic_synth_dirs})
    get_filename_component(name ${dir} NAME)
    add_test(NAME stage_compress_classic_${name} COMMAND test_stage compress ${dir} --gamut cam16_classic)
    set_tests_properties(stage_compress_classic_${name} PROPERTIES FIXTURES_REQUIRED oracle_taps_synth)
endforeach()

# Auto-exposure (research E): edge images always; with the oracle, |ev - ae.json ev| <= 1e-9 per case folder.
otaru_test(autoexposure test_autoexposure.cpp ARGS ${synth_dirs} ${crop_dirs} ${spatial_synth_dirs} ${spatial_crop_dirs} ${stochastic_synth_dirs} ${stochastic_crop_dirs})
target_link_libraries(test_autoexposure PRIVATE otaru_engine)
target_include_directories(test_autoexposure PRIVATE ${CMAKE_SOURCE_DIR}/third_party)
add_dependencies(test_autoexposure otaru_data)
set(autoexposure_fixtures oracle_taps_synth oracle_taps_crops oracle_taps_lights)
if(stochastic_crop_dirs)
    list(APPEND autoexposure_fixtures oracle_taps_grain)
endif()
set_tests_properties(autoexposure PROPERTIES FIXTURES_REQUIRED "${autoexposure_fixtures}")

# One Pipeline across image sizes A -> B -> A with mists on (oracle-free).
add_executable(test_size_change test_size_change.cpp)
target_include_directories(test_size_change PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/third_party)
otaru_warnings(test_size_change)
target_link_libraries(test_size_change PRIVATE otaru_engine)
add_dependencies(test_size_change otaru_data)
add_test(NAME size_change COMMAND test_size_change)

# stage_strips (plan 17b review I1): a 2400x2400 input (two strips) through set_input, render_gpu and read_output: the Host
# peak grows by at most Pipeline::kStageBytes and the bytes are unchanged (GPU, oracle-free).
otaru_test(stage_strips test_stage_strips.cpp)
target_link_libraries(test_stage_strips PRIVATE otaru_engine otaru_raw)   # otaru_raw: to_aces_into, the app's fill (plan 17d)
add_dependencies(test_stage_strips otaru_data)
# picture_render_same (plan 17d task 4, P17d-R9): picture files rendered from their kept codes through the app's fill and from plan 17c's
# floats (decode_image_codes, to_aces, set_input), whole and through a turn, mirror, straighten and crop: the same output bytes. The synthetic files of image_decode (8-bit turned, Adobe RGB,
# 16-bit P3, 8-bit PNG, 16-bit gray) and the samples S1 (8-bit, Orientation 6) and S2 (16-bit) when they are there.
add_test(NAME picture_render_same COMMAND test_stage_strips --files ${CMAKE_CURRENT_BINARY_DIR}/image_decode/o6_8.jpg
         ${CMAKE_CURRENT_BINARY_DIR}/image_decode/clay_8.jpg ${CMAKE_CURRENT_BINARY_DIR}/image_decode/p3_16.tif
         ${CMAKE_CURRENT_BINARY_DIR}/image_decode/png8_plain.png ${CMAKE_CURRENT_BINARY_DIR}/image_decode/gray16.png
         ${OTARU_TEST_IMAGE_SAMPLES_DIR}/Samsung_GalaxyS9_orient6_CC0.jpg ${OTARU_TEST_IMAGE_SAMPLES_DIR}/Nikon_D90_16bit_CC-BY-3.0.tif)
set_tests_properties(picture_render_same PROPERTIES FIXTURES_REQUIRED image_files)

# Stage cache K1/K2 and the exposure gain in to_log (P5-R4, P5-R5): a settings sequence on one Pipeline equals fresh
# renders bit for bit, along the expected path (oracle-free).
otaru_test(stage_cache test_stage_cache.cpp)
target_link_libraries(test_stage_cache PRIVATE otaru_engine)
add_dependencies(test_stage_cache otaru_data)

# Prototype: a drag frame's stages after K2 on a part of the picture only (Pipeline::set_drag_area): the whole render's bits there
# (oracle-free).
otaru_test(visible_area test_visible_area.cpp)
target_link_libraries(test_visible_area PRIVATE otaru_engine)
add_dependencies(test_visible_area otaru_data)

# The two curve passes (plan 11 task 2, P11-R3, P11-R4): scene_curve.comp and tone_curve.comp against the CPU
# references of engine/curves on a synthetic 64x48 scene; identity curves add no pass (oracle-free).
otaru_test(curves_gpu test_curves_gpu.cpp)
target_link_libraries(test_curves_gpu PRIVATE otaru_engine)
add_dependencies(test_curves_gpu otaru_data)

# Two resolutions (P5-R6, P5-R7): `preview` (oracle-free) checks preview_size, the GPU area downscale and
# set_input_downscaled. With the four photos and the oracle (LABELS slow): preview_photos writes per photo the preview
# rgb_out at long sides 3000 and 2400 and its reference (the full render area-averaged in linear light) to
# oracle/preview/; preview_compare_<stem>_<L> judges each pair with tools/oracle/compare_rgb.py (research E17 measured
# 0.05-0.25 mean / <= 1.2 p99). preview_grain_photos checks the grain noise of three flat crops (split off
# preview_photos in plan 10 task 5, so that the stochastic-off previews stay checked while the grain moves).
otaru_test(preview test_preview.cpp)
target_link_libraries(test_preview PRIVATE otaru_engine otaru_raw otaru_export)   # write_png8: the look renders
add_dependencies(test_preview otaru_data)
if(OTARU_ORACLE_PYTHON AND EXISTS ${OTARU_TEST_RAW_DIR}/_DSC3615.ARW AND EXISTS ${OTARU_TEST_RAW_DIR}/_DSC5615.ARW
   AND EXISTS ${OTARU_TEST_RAW_DIR}/_DSC3772.ARW AND EXISTS ${OTARU_TEST_RAW_DIR}/_DSC7166.ARW)
    set(preview_dir ${CMAKE_BINARY_DIR}/oracle/preview)
    add_test(NAME preview_photos COMMAND test_preview photos ${OTARU_TEST_RAW_DIR} ${preview_dir})
    set_tests_properties(preview_photos PROPERTIES FIXTURES_SETUP preview_photos LABELS slow RESOURCE_LOCK oracle_python)
    add_test(NAME preview_grain_photos COMMAND test_preview photos-grain ${OTARU_TEST_RAW_DIR} ${preview_dir})
    set_tests_properties(preview_grain_photos PROPERTIES LABELS slow RESOURCE_LOCK oracle_python RUN_SERIAL TRUE)
    foreach(stem _DSC3615 _DSC5615 _DSC3772 _DSC7166)
        foreach(L 3000 2400)
            add_test(NAME preview_compare_${stem}_${L}
                COMMAND ${OTARU_ORACLE_PYTHON} -I ${CMAKE_SOURCE_DIR}/tools/oracle/compare_rgb.py
                        ${preview_dir}/${stem}_preview${L}.npy ${preview_dir}/${stem}_ref${L}.npy --mean-de 0.35 --p99-de 2.0)
            set_tests_properties(preview_compare_${stem}_${L} PROPERTIES FIXTURES_REQUIRED preview_photos LABELS slow
                                 RESOURCE_LOCK oracle_python)
        endforeach()
    endforeach()
else()
    message(STATUS "OTARU_ORACLE_PYTHON not set or one of _DSC3615/_DSC5615/_DSC3772/_DSC7166.ARW is missing in ${OTARU_TEST_RAW_DIR}: tests 'preview_photos', 'preview_grain_photos' and 'preview_compare_*' are NOT registered")
endif()
# App-default look renders of the CC0 samples (P10-R10, LABELS slow): test_preview look writes <stem>_look.npy and
# <stem>_look_grain.png per sample to look_cc0/ (preview_photos does the same for the four photos in oracle/preview/).
# The files are the folder's manifest.json entries only (a CC0 licence, a plain file name other than "." and "..",
# present on disk and not a directory): any other file that lands in the folder is never opened.
set(cc0_raws)
set(cc0_manifest_file ${OTARU_TEST_SAMPLES_DIR}/manifest.json)
if(EXISTS ${cc0_manifest_file})
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${cc0_manifest_file})
    file(READ ${cc0_manifest_file} cc0_manifest)
    string(JSON n_cc0 LENGTH "${cc0_manifest}")
    if(n_cc0 GREATER 0)
        math(EXPR last_cc0 "${n_cc0} - 1")
        foreach(i RANGE ${last_cc0})
            string(JSON cc0_file GET "${cc0_manifest}" ${i} file)
            string(JSON cc0_license GET "${cc0_manifest}" ${i} license)
            if(cc0_license MATCHES "^CC0" AND cc0_file MATCHES "^[^/\\\\]+$" AND NOT cc0_file MATCHES "^\\.\\.?$"
               AND EXISTS ${OTARU_TEST_SAMPLES_DIR}/${cc0_file} AND NOT IS_DIRECTORY ${OTARU_TEST_SAMPLES_DIR}/${cc0_file})
                list(APPEND cc0_raws ${OTARU_TEST_SAMPLES_DIR}/${cc0_file})
            endif()
        endforeach()
    endif()
endif()
if(cc0_raws)
    add_test(NAME look_cc0 COMMAND test_preview look ${CMAKE_BINARY_DIR}/look_cc0 ${cc0_raws})
    set_tests_properties(look_cc0 PROPERTIES LABELS slow RUN_SERIAL TRUE TIMEOUT 600)
else()
    message(STATUS "No CC0 samples listed in ${cc0_manifest_file}: test 'look_cc0' is NOT registered")
endif()
if(fuji_raws)
    add_test(NAME look_fuji COMMAND test_preview look ${CMAKE_BINARY_DIR}/look_fuji ${fuji_raws})
    set_tests_properties(look_fuji PROPERTIES LABELS slow RUN_SERIAL TRUE TIMEOUT 600 ENVIRONMENT OMP_NUM_THREADS=1)
endif()
# thumb_route (plan 14b task 1, P14b-R3, R4; LABELS slow): the film thumbnail's two routes on one RenderThread (its canvas a
# window never shown), on the CC0 samples only; gates 1 to 5 in the source.
add_executable(test_thumb_route test_thumb_route.cpp ${CMAKE_SOURCE_DIR}/app/render_thread.cpp ${OTARU_PLATFORM})
target_include_directories(test_thumb_route PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
otaru_warnings(test_thumb_route)
target_link_libraries(test_thumb_route PRIVATE otaru_app_core otaru_display otaru_engine otaru_raw otaru_export
                      ${OTARU_PLATFORM_LIBS})
otaru_qt_executable(test_thumb_route)
add_dependencies(test_thumb_route otaru_data)
add_test(NAME thumb_marks COMMAND test_thumb_route --marks)
set_tests_properties(thumb_marks PROPERTIES LABELS slow RUN_SERIAL TRUE TIMEOUT 300)
if(cc0_raws AND EXISTS ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW)
    add_test(NAME thumb_route COMMAND test_thumb_route ${cc0_raws})
    set_tests_properties(thumb_route PROPERTIES LABELS slow RUN_SERIAL TRUE TIMEOUT 1800)
else()
    message(STATUS "CC0 samples not found in ${OTARU_TEST_SAMPLES_DIR}: test 'thumb_route' is NOT registered")
endif()

# render_geometry (plan 15c task 3, P15c-R2, R10; LABELS gui, a CC0 photo): the geometry on the render thread's host input: the pixel size,
# the border, the exports, crop mode, the thumbnails; one RenderThread on a window that is never shown. Scratch folder under the build tree.
add_executable(test_render_geometry test_render_geometry.cpp ${CMAKE_SOURCE_DIR}/app/render_thread.cpp ${OTARU_PLATFORM})
target_include_directories(test_render_geometry PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
otaru_warnings(test_render_geometry)
target_link_libraries(test_render_geometry PRIVATE otaru_app_core otaru_display otaru_engine otaru_raw otaru_export
                      ${OTARU_PLATFORM_LIBS})
otaru_qt_executable(test_render_geometry)
add_dependencies(test_render_geometry otaru_data)
if(EXISTS ${OTARU_TEST_SAMPLES_DIR}/Olympus_E-M1MarkIII_16bit_43.ORF)
    add_test(NAME render_geometry COMMAND test_render_geometry ${OTARU_TEST_SAMPLES_DIR}/Olympus_E-M1MarkIII_16bit_43.ORF
             ${CMAKE_CURRENT_BINARY_DIR}/render_geometry)
    set_tests_properties(render_geometry PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 900)
else()
    message(STATUS "CC0 sample Olympus_E-M1MarkIII_16bit_43.ORF not found in ${OTARU_TEST_SAMPLES_DIR}: test 'render_geometry' is NOT registered")
endif()

# batch_render (plan 31 task 2, R7..R9; LABELS gui, five CC0 photos): JobKind::Batch against Exports of the same photos, the screen left alone,
# the borrowed pipeline, the memory; as render_geometry, one RenderThread on a window that is never shown.
add_executable(test_batch_render test_batch_render.cpp ${CMAKE_SOURCE_DIR}/app/render_thread.cpp ${OTARU_PLATFORM})
target_include_directories(test_batch_render PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
otaru_warnings(test_batch_render)
target_link_libraries(test_batch_render PRIVATE otaru_app_core otaru_display otaru_engine otaru_raw otaru_export
                      ${OTARU_PLATFORM_LIBS})
otaru_qt_executable(test_batch_render)
if(APPLE)   # their never-shown window is otaru-mcp's: a Metal layer of no window
    foreach(t test_thumb_route test_render_geometry test_batch_render)
        target_sources(${t} PRIVATE ${CMAKE_SOURCE_DIR}/mcp/system_mac.mm)
    endforeach()
endif()
add_dependencies(test_batch_render otaru_data)
if(EXISTS ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW AND EXISTS ${OTARU_TEST_SAMPLES_DIR}/Canon_EOS_6D_Mark_II_RAW_32.CR2
   AND EXISTS ${OTARU_TEST_SAMPLES_DIR}/Fujifilm_X-T5_14bit_14bit_compressed_32.RAF AND EXISTS ${OTARU_TEST_SAMPLES_DIR}/Olympus_E-M1MarkIII_16bit_43.ORF
   AND EXISTS ${OTARU_TEST_SAMPLES_DIR}/Apple_iPhone_12_Pro_8bit_43.DNG)
    add_test(NAME batch_render COMMAND test_batch_render ${OTARU_TEST_SAMPLES_DIR} ${CMAKE_CURRENT_BINARY_DIR}/batch_render)
    set_tests_properties(batch_render PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 1800)
else()
    message(STATUS "CC0 samples not found in ${OTARU_TEST_SAMPLES_DIR}: test 'batch_render' is NOT registered")
endif()

# console_render (plan 33 task 1; LABELS gui, a CC0 photo): BatchRun and RenderThread in a console program whose stdin, stdout and stderr are pipes:
# nothing on stdout, the pixels of batch_render's path. Its hidden window is a Windows one; on a Mac mcp_render does the same with the real server.
if(WIN32)
add_executable(test_console_render test_console_render.cpp ${CMAKE_SOURCE_DIR}/app/render_thread.cpp ${OTARU_PLATFORM})
target_include_directories(test_console_render PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
otaru_warnings(test_console_render)
target_link_libraries(test_console_render PRIVATE otaru_app_core otaru_display otaru_engine otaru_raw otaru_export
                      ${OTARU_PLATFORM_LIBS})
otaru_qt_executable(test_console_render)
add_dependencies(test_console_render otaru_data)
if(EXISTS ${OTARU_TEST_SAMPLES_DIR}/Apple_iPhone_12_Pro_8bit_43.DNG)
    add_test(NAME console_render COMMAND test_console_render ${OTARU_TEST_SAMPLES_DIR}/Apple_iPhone_12_Pro_8bit_43.DNG
             ${CMAKE_CURRENT_BINARY_DIR}/console_render)
    set_tests_properties(console_render PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 600)
else()
    message(STATUS "CC0 sample Apple_iPhone_12_Pro_8bit_43.DNG not found in ${OTARU_TEST_SAMPLES_DIR}: test 'console_render' is NOT registered")
endif()
endif()

# lut_vs_render (plan 15 task 8, P15-R2, P15-R11; LABELS slow, a CC0 photo): the 33 and 65 point LUT of the default film and paper applied
# by trilinear interpolation to the photo's 8-bit sRGB version against the Pipeline's render of the same input; CIEDE2000 mean and p99.
if(EXISTS ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW)
    otaru_test(lut_vs_render test_lut_vs_render.cpp ARGS ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW)
    target_link_libraries(test_lut_vs_render PRIVATE otaru_engine otaru_raw)
    add_dependencies(test_lut_vs_render otaru_data)
    set_tests_properties(lut_vs_render PROPERTIES LABELS slow RUN_SERIAL TRUE TIMEOUT 900)
else()
    message(STATUS "Sony_ILCE-7M4_14bit_32.ARW not found in ${OTARU_TEST_SAMPLES_DIR}: test 'lut_vs_render' is NOT registered")
endif()

# Grain reproducibility: seeds, a render of another size in between, stochastic effects off (oracle-free).
otaru_test(grain_repeat test_grain_repeat.cpp)
target_link_libraries(test_grain_repeat PRIVATE otaru_engine)
add_dependencies(test_grain_repeat otaru_data)

# End to end, per case folder: render_<name> (test_render) writes oracle/render/<name>.npy; oracle_compare_<name>
# compares it with the case's rgb_out.npy (tools/oracle/compare_rgb.py, CIE 2000 delta E in the case's output space,
# sRGB unless the case names one: P10-R23); render_ae_<name>
# (synthetic folders) checks the oracle auto-exposure of ae.json (test_render --ae).
add_executable(test_render test_render.cpp)
target_include_directories(test_render PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/third_party)
otaru_warnings(test_render)
target_link_libraries(test_render PRIVATE otaru_engine)
add_dependencies(test_render otaru_data)
function(render_tests fixture)
    foreach(dir ${ARGN})
        get_filename_component(name ${dir} NAME)
        set(out ${CMAKE_BINARY_DIR}/oracle/render/${name}.npy)
        add_test(NAME render_${name} COMMAND test_render ${dir} ${out})
        set_tests_properties(render_${name} PROPERTIES FIXTURES_REQUIRED ${fixture} FIXTURES_SETUP render_${name})
        set(space_arg)   # the case's output space (P10-R23), else compare_rgb.py's sRGB
        if(DEFINED output_space_${name})
            set(space_arg --space "${output_space_${name}}")
        endif()
        add_test(NAME oracle_compare_${name}
            COMMAND ${OTARU_ORACLE_PYTHON} -I ${CMAKE_SOURCE_DIR}/tools/oracle/compare_rgb.py ${out} ${dir}/rgb_out.npy
                    --mean-de 0.005 --max-de 0.05 --max-abs 5e-3 ${space_arg})
        set_tests_properties(oracle_compare_${name} PROPERTIES FIXTURES_REQUIRED render_${name})
        # Synthetic folders (their ae.json measured their own aces_in): the oracle AE in its own test (plan 10 task 1),
        # so a failing AE never keeps oracle_compare_<name> from running.
        if(name MATCHES "_synth[0-9]+x[0-9]+s[0-9]+$")
            add_test(NAME render_ae_${name} COMMAND test_render --ae ${dir})
            set_tests_properties(render_ae_${name} PROPERTIES FIXTURES_REQUIRED ${fixture})
        endif()
    endforeach()
endfunction()
render_tests(oracle_taps_synth ${synth_dirs})
render_tests(oracle_taps_crops ${crop_dirs})
render_tests(oracle_taps_synth ${spatial_synth_dirs})
render_tests(oracle_taps_lights ${spatial_crop_dirs})
render_tests(oracle_taps_synth ${stochastic_synth_dirs})
render_tests(oracle_taps_grain ${stochastic_crop_dirs})

# Full-frame parity (LABELS slow, tests/oracle_fullframe.cmake): fullframe_portra400_endura_<stem> compares
# `otaru-cli render` (case portra400_endura with AE on, stochastic effects off via --settings; the CLI default has grain on) with the whole-frame spektrafilm reference of
# tools/oracle/render_reference_full.py (AE inside the pipeline, plan 10 F2), made once (tools/oracle/make-refs.sh) by the fixture <name>_ref into the dataset OTARU_ORACLE_REF_DIR/<name>/; the normal run only checks its key.
# Plan 20 (P20-R13): every full-frame test's DECODE is oracle/decode_lens/<stem or name>.npy, otaru-cli decode --lens (the photo's lens profile
# applied; the same bytes as oracle/decode/ for a photo without one, so its key does not move). oracle/decode/ stays the taps' and parity's.
foreach(stem _DSC3615 _DSC5615)
    set(name fullframe_portra400_endura_${stem})
    if(OTARU_ORACLE_PYTHON AND EXISTS ${OTARU_TEST_RAW_DIR}/${stem}.ARW)
        set(args -DPYTHON=${OTARU_ORACLE_PYTHON} -DTOOLS=${CMAKE_SOURCE_DIR}/tools/oracle -DCLI=$<TARGET_FILE:otaru-cli>
                 -DRAW=${OTARU_TEST_RAW_DIR}/${stem}.ARW -DDECODE=${CMAKE_BINARY_DIR}/oracle/decode_lens/${stem}.npy
                 -DOUTDIR=${CMAKE_BINARY_DIR}/oracle/fullframe/${stem} -DCASE=portra400_endura
                 -DNAME=${name} -DREFDIR=${OTARU_ORACLE_REF_DIR}/${name} -DSCRIPT=render_reference_full.py -DMEAN_DE=0.5 -DP99_DE=1.5)
        add_test(NAME ${name}_ref COMMAND ${CMAKE_COMMAND} -DMODE=ref ${args} -P ${CMAKE_CURRENT_SOURCE_DIR}/oracle_fullframe.cmake)
        add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} -DMODE=compare ${args} -P ${CMAKE_CURRENT_SOURCE_DIR}/oracle_fullframe.cmake)
        set_tests_properties(${name}_ref PROPERTIES FIXTURES_SETUP ${name}_ref LABELS slow RESOURCE_LOCK oracle_python)
        set_tests_properties(${name} PROPERTIES FIXTURES_REQUIRED ${name}_ref LABELS slow)
    else()
        message(STATUS "OTARU_ORACLE_PYTHON not set or ${stem}.ARW not found in ${OTARU_TEST_RAW_DIR}: test '${name}' is NOT registered")
    endif()
endforeach()

# Full-frame spatial parity (research E.3): the whole frame through spektrafilm with spatial effects on
# (tools/oracle/render_reference_full.py), stricter than the plan-2 limits: dE2000 mean <= 0.005, p99 <= 0.05.
# The optional fourth argument is the script's --crop "CX CY SX SY" (plan 15c task 3, spektrafilm's io.crop; oracle_fullframe.cmake -DCROP).
function(fullframe_spatial name stem case)
    if(OTARU_ORACLE_PYTHON AND EXISTS ${OTARU_TEST_RAW_DIR}/${stem}.ARW)
        set(args -DPYTHON=${OTARU_ORACLE_PYTHON} -DTOOLS=${CMAKE_SOURCE_DIR}/tools/oracle -DCLI=$<TARGET_FILE:otaru-cli>
                 -DRAW=${OTARU_TEST_RAW_DIR}/${stem}.ARW -DDECODE=${CMAKE_BINARY_DIR}/oracle/decode_lens/${stem}.npy
                 -DOUTDIR=${CMAKE_BINARY_DIR}/oracle/fullframe_spatial/${name} -DCASE=${case}
                 -DNAME=${name} -DREFDIR=${OTARU_ORACLE_REF_DIR}/${name} -DSCRIPT=render_reference_full.py -DMEAN_DE=0.005 -DP99_DE=0.05)
        if(NOT "${ARGV3}" STREQUAL "")
            list(APPEND args "-DCROP=${ARGV3}")
        endif()
        add_test(NAME ${name}_ref COMMAND ${CMAKE_COMMAND} -DMODE=ref ${args} -P ${CMAKE_CURRENT_SOURCE_DIR}/oracle_fullframe.cmake)
        add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} -DMODE=compare ${args} -P ${CMAKE_CURRENT_SOURCE_DIR}/oracle_fullframe.cmake)
        set_tests_properties(${name}_ref PROPERTIES FIXTURES_SETUP ${name}_ref LABELS slow RESOURCE_LOCK oracle_python)
        set_tests_properties(${name} PROPERTIES FIXTURES_REQUIRED ${name}_ref LABELS slow)
    else()
        message(STATUS "OTARU_ORACLE_PYTHON not set or ${stem}.ARW not found in ${OTARU_TEST_RAW_DIR}: test '${name}' is NOT registered")
    endif()
endfunction()
foreach(stem _DSC3615 _DSC5615 _DSC3772 _DSC7166)
    fullframe_spatial(fullframe_spatial_${stem} ${stem} portra400_endura_spatial)
endforeach()
fullframe_spatial(fullframe_mist_black_pro_mist__DSC7166 _DSC7166 mist_black_pro_mist)
fullframe_spatial(fullframe_mist_cinebloom__DSC3772 _DSC3772 mist_cinebloom)
# Crop only (plan 15c task 3, P15c-R2): spektrafilm's io.crop (the pixel size and the AE from the uncropped frame) against `otaru-cli render` of
# the exact "geometry" of the rectangle it cut; dE2000 mean <= 0.005, p99 <= 0.05 (slow; run in Task 6)
fullframe_spatial(fullframe_crop_spatial__DSC3615 _DSC3615 portra400_endura_spatial "0.4 0.55 0.5 0.3")
# negs data under 28bf883 (plan 15d task 4, P15d-R13, oracle_common.use_negs_data): a new negative (no midscale, BB3200, its grain row,
# a negs filter pair) and Vision3 250D on the new print film Eterna-CP 3513DI (a negs filter pair)
fullframe_spatial(fullframe_negs_cinestill800t__DSC3615 _DSC3615 negs_cinestill800t_endura_spatial)
fullframe_spatial(fullframe_negs_3513di__DSC3615 _DSC3615 negs_vision3_250d_3513di_spatial)

# Plan 17 task 4 (P17-R12, LABELS slow, RESOURCE_LOCK oracle_python). fullframe_file(name path case): the full-frame parity of
# fullframe_portra400_endura_* (dE2000 mean <= 0.5, p99 <= 1.5) for any file otaru-cli opens (RAW, JPEG, TIFF); its decode is cached in
# oracle/decode_lens/<name>.npy (plan 20) and its reference in oracle/fullframe/<name>/. Extra arguments: fixtures both tests also require.
# oracle_reference_bands (plan 17b review I2): render_reference_full.py's band path, its whole path and pipe.process give the same
# bits on a small random picture for every case it bands (tools/oracle/check_reference_bands.py, about 30 s)
# oracle_ref_key (plan 17b, owner 2026-12-06, fast): the dataset key ignores the runner script's text and changes with the case, the decode's
# SHA256, the crop, the oracle state and REF_VERSION (tests/oracle_ref_key_selftest.cmake)
add_test(NAME oracle_ref_key COMMAND ${CMAKE_COMMAND} -DDIR=${CMAKE_BINARY_DIR}/oracle_ref_key_selftest -P ${CMAKE_CURRENT_SOURCE_DIR}/oracle_ref_key_selftest.cmake)
if(OTARU_ORACLE_PYTHON)
    add_test(NAME oracle_reference_bands COMMAND ${OTARU_ORACLE_PYTHON} -I ${CMAKE_SOURCE_DIR}/tools/oracle/check_reference_bands.py)
    set_tests_properties(oracle_reference_bands PROPERTIES RESOURCE_LOCK oracle_python)
endif()
function(fullframe_file name path case)
    set(args -DPYTHON=${OTARU_ORACLE_PYTHON} -DTOOLS=${CMAKE_SOURCE_DIR}/tools/oracle -DCLI=$<TARGET_FILE:otaru-cli>
             -DRAW=${path} -DDECODE=${CMAKE_BINARY_DIR}/oracle/decode_lens/${name}.npy
             -DOUTDIR=${CMAKE_BINARY_DIR}/oracle/fullframe/${name} -DCASE=${case}
             -DNAME=${name} -DREFDIR=${OTARU_ORACLE_REF_DIR}/${name} -DSCRIPT=render_reference_full.py -DMEAN_DE=0.5 -DP99_DE=1.5)
    add_test(NAME ${name}_ref COMMAND ${CMAKE_COMMAND} -DMODE=ref ${args} -P ${CMAKE_CURRENT_SOURCE_DIR}/oracle_fullframe.cmake)
    add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} -DMODE=compare ${args} -P ${CMAKE_CURRENT_SOURCE_DIR}/oracle_fullframe.cmake)
    set(required ${name}_ref ${ARGN})
    set_tests_properties(${name}_ref PROPERTIES FIXTURES_SETUP ${name}_ref FIXTURES_REQUIRED "${ARGN}" LABELS slow RESOURCE_LOCK oracle_python)
    set_tests_properties(${name} PROPERTIES FIXTURES_REQUIRED "${required}" LABELS slow RESOURCE_LOCK oracle_python)
endfunction()
# oracle_image_decode_<name> (tests/oracle_image_decode.cmake): otaru-cli's colour maths on the file's own codes against
# tools/oracle/decode_image.py (P17-R3 in numpy and colour), max |d| <= 4e-6, and WIC's codes against Pillow / tifffile.
# The synthetic files come from the fixture image_files (test image_decode); the samples S1 and S2 when the manifest lists them.
function(image_decode_oracle key path)   # extra argument: a fixture the test requires
    add_test(NAME oracle_image_decode_${key}
        COMMAND ${CMAKE_COMMAND} -DCLI=$<TARGET_FILE:otaru-cli> -DPYTHON=${OTARU_ORACLE_PYTHON} -DTOOLS=${CMAKE_SOURCE_DIR}/tools/oracle
                -DINPUT=${path} -DOUTDIR=${CMAKE_BINARY_DIR}/oracle/image_decode/${key}
                -P ${CMAKE_CURRENT_SOURCE_DIR}/oracle_image_decode.cmake)
    set_tests_properties(oracle_image_decode_${key} PROPERTIES LABELS slow RESOURCE_LOCK oracle_python)
    if(ARGN)
        set_tests_properties(oracle_image_decode_${key} PROPERTIES FIXTURES_REQUIRED "${ARGN}")
    endif()
endfunction()
if(OTARU_ORACLE_PYTHON)
    set(synth ${CMAKE_CURRENT_BINARY_DIR}/image_decode)
    image_decode_oracle(o6_jpeg ${synth}/o6_8.jpg image_files)
    image_decode_oracle(clay_jpeg ${synth}/clay_8.jpg image_files)
    image_decode_oracle(p3_tiff16 ${synth}/p3_16.tif image_files)
    fullframe_file(fullframe_image_o6_jpeg ${synth}/o6_8.jpg portra400_endura image_files)
    fullframe_file(fullframe_image_p3_tiff16 ${synth}/p3_16.tif portra400_endura image_files)
    # S1 and S2 only when the samples' manifest lists them (P17-R15)
    set(image_manifest_file ${OTARU_TEST_IMAGE_SAMPLES_DIR}/manifest.json)
    if(EXISTS ${image_manifest_file})
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${image_manifest_file})
        file(READ ${image_manifest_file} image_manifest)
        string(JSON n_images LENGTH "${image_manifest}")
        math(EXPR last_image "${n_images} - 1")
        foreach(i RANGE ${last_image})
            string(JSON image_file GET "${image_manifest}" ${i} file)
            set(path ${OTARU_TEST_IMAGE_SAMPLES_DIR}/${image_file})
            if(image_file STREQUAL "Samsung_GalaxyS9_orient6_CC0.jpg" AND EXISTS ${path})
                set(key s1)
            elseif(image_file STREQUAL "Nikon_D90_16bit_CC-BY-3.0.tif" AND EXISTS ${path})
                set(key s2)
            else()
                continue()
            endif()
            image_decode_oracle(${key} ${path})
            fullframe_file(fullframe_image_${key} ${path} portra400_endura)
        endforeach()
    else()
        message(STATUS "Image samples not found in ${OTARU_TEST_IMAGE_SAMPLES_DIR}: tests 'oracle_image_decode_s1/s2' and 'fullframe_image_s1/s2' are NOT registered")
    endif()
    # The twelve CC0 brands (the files of look_cc0): oracle_decode_parity_cc0_<stem> (rawpy through spektrafilm's decode, 1.6e-5)
    # and fullframe_cc0_<stem>. LibRaw's X-Trans demosaic (Fujifilm X-T5) differed run to run with several threads, in otaru-cli and
    # in rawpy alike (measured 2026-12-05: one thread each side 0.0, several threads up to 0.032). OTARU's LibRaw no longer does (plan
    # 17 task 4c): oracle_decode_parity runs otaru-cli on every thread and pins only rawpy to one (oracle_decode_parity.cmake). The
    # fullframe pair keeps OMP_NUM_THREADS=1.
    foreach(raw ${cc0_raws})
        get_filename_component(stem ${raw} NAME_WLE)
        add_test(NAME oracle_decode_parity_cc0_${stem}
            COMMAND ${CMAKE_COMMAND} -DCLI=$<TARGET_FILE:otaru-cli> -DPYTHON=${OTARU_ORACLE_PYTHON} -DTOOLS=${CMAKE_SOURCE_DIR}/tools/oracle
                    -DINPUT=${raw} -DOUTDIR=${CMAKE_BINARY_DIR}/oracle/cc0/${stem}
                    -P ${CMAKE_CURRENT_SOURCE_DIR}/oracle_decode_parity.cmake)
        set_tests_properties(oracle_decode_parity_cc0_${stem} PROPERTIES LABELS slow RESOURCE_LOCK oracle_python)
        fullframe_file(fullframe_cc0_${stem} ${raw} portra400_endura)
        set_tests_properties(fullframe_cc0_${stem}_ref fullframe_cc0_${stem} PROPERTIES ENVIRONMENT OMP_NUM_THREADS=1)
        # Plan 17b (owner 2026-12-06): the reference walks spektrafilm tap by tap in row bands and compare_rgb.py reads row bands, so a
        # full frame needs about 2.1 GiB + 46 MiB per MP. Every full frame, the Leica M10-R, Canon R5 and Hasselblad included, made its
        # reference within 4.5 GB (2026-12-07), so no test carries a 'big' or 'huge' label. The references are a dataset (OTARU_ORACLE_REF_DIR),
        # made on request by tools/oracle/make-refs.sh; the normal suites only compare.
    endforeach()
    # The seven Fujifilm RAFs (plan 17 task 4b): the same two tests per file; the GFX 50S is Bayer, the rest X-Trans (threads as for
    # the CC0 brands above).
    foreach(raw ${fuji_raws})
        get_filename_component(stem ${raw} NAME_WLE)
        add_test(NAME oracle_decode_parity_fuji_${stem}
            COMMAND ${CMAKE_COMMAND} -DCLI=$<TARGET_FILE:otaru-cli> -DPYTHON=${OTARU_ORACLE_PYTHON} -DTOOLS=${CMAKE_SOURCE_DIR}/tools/oracle
                    -DINPUT=${raw} -DOUTDIR=${CMAKE_BINARY_DIR}/oracle/fuji/${stem}
                    -P ${CMAKE_CURRENT_SOURCE_DIR}/oracle_decode_parity.cmake)
        set_tests_properties(oracle_decode_parity_fuji_${stem} PROPERTIES LABELS slow RESOURCE_LOCK oracle_python)
        fullframe_file(fullframe_fuji_${stem} ${raw} portra400_endura)
        set_tests_properties(fullframe_fuji_${stem}_ref fullframe_fuji_${stem} PROPERTIES ENVIRONMENT OMP_NUM_THREADS=1)
    endforeach()
else()
    message(STATUS "OTARU_ORACLE_PYTHON not set: tests 'oracle_image_decode_*', 'fullframe_image_*', 'oracle_decode_parity_cc0_*' and 'fullframe_cc0_*' are NOT registered")
endif()

# LUT parity (plan 15 task 2, P15-R11, LABELS slow, tests/oracle_lut.cmake): oracle_lut_<case> compares `otaru-cli lut` with
# spektrafilm_lut_creator's own 33^3 bake (tools/oracle/render_reference_lut.py, the cases in its LUT_CASES), made once by
# the fixture oracle_lut_<case>_ref and cached in oracle/lut/<case>/: dE2000 mean <= 0.05, p99 <= 0.5 (first values).
if(OTARU_ORACLE_PYTHON)
    foreach(case portra400_endura vision3_250d_2383 doublex_2302 velvia100_scan portra400_endura_prophoto portra400_endura_p3
                 portra400_endura_ev1 vision3_250d_2383_dwg_rec709 vision3_250d_2383_rec709)
        set(name oracle_lut_${case})
        set(args -DPYTHON=${OTARU_ORACLE_PYTHON} -DTOOLS=${CMAKE_SOURCE_DIR}/tools/oracle -DCLI=$<TARGET_FILE:otaru-cli>
                 -DOUTDIR=${CMAKE_BINARY_DIR}/oracle/lut/${case} -DCASE=${case} -DMEAN_DE=0.05 -DP99_DE=0.5)
        add_test(NAME ${name}_ref COMMAND ${CMAKE_COMMAND} -DMODE=ref ${args} -P ${CMAKE_CURRENT_SOURCE_DIR}/oracle_lut.cmake)
        add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} -DMODE=compare ${args} -P ${CMAKE_CURRENT_SOURCE_DIR}/oracle_lut.cmake)
        set_tests_properties(${name}_ref PROPERTIES FIXTURES_SETUP ${name}_ref LABELS slow RESOURCE_LOCK oracle_python)
        set_tests_properties(${name} PROPERTIES FIXTURES_REQUIRED ${name}_ref LABELS slow)
    endforeach()
else()
    message(STATUS "OTARU_ORACLE_PYTHON not set: the oracle_lut_* tests are NOT registered")
endif()

# Statistics parity of grain and glare noise (P4-R7, LABELS slow, tests/oracle_grain_stats.cmake): grain_stats_<input>
# renders the input with OTARU (test_grain_stats: noise-free, grain seeds 1 2, glare seeds 1 2) and judges the noise
# statistics against the Python library-path ensemble that the fixture grain_stats_<input>_ref makes once (8 grain
# realizations, 8 glare runs; tools/oracle/grain_stats.py) and caches in oracle/grain_stats/<input>/.
# Inputs: flat grey patches 512x512 at ev -6..+6 step 2 (Portra 400 / Endura, Gold 200 / Supra Endura, Double-X / 2302,
# Tri-X scanned) and 512x512
# crops of the four photos (Portra 400 / Endura, AE of the whole frame).
add_executable(test_grain_stats test_grain_stats.cpp)
target_include_directories(test_grain_stats PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/third_party)
otaru_warnings(test_grain_stats)
target_link_libraries(test_grain_stats PRIVATE otaru_engine)
add_dependencies(test_grain_stats otaru_data)
function(grain_stats_test name case input)   # input: flat:<ev> or <stem>:<y>:<x>
    set(stem)
    set(args -DPYTHON=${OTARU_ORACLE_PYTHON} -DTOOLS=${CMAKE_SOURCE_DIR}/tools/oracle -DCASE=${case}
             -DOUTDIR=${CMAKE_BINARY_DIR}/oracle/grain_stats/${name})
    if(input MATCHES "^flat:")
        list(APPEND args -DINPUT=${input})
    else()
        string(REPLACE ":" ";" input_l ${input})
        list(GET input_l 0 stem)
        list(GET input_l 1 y)
        list(GET input_l 2 x)
        if(NOT EXISTS ${OTARU_TEST_RAW_DIR}/${stem}.ARW)
            message(STATUS "${stem}.ARW not found in ${OTARU_TEST_RAW_DIR}: test 'grain_stats_${name}' is NOT registered")
            return()
        endif()
        list(APPEND args -DINPUT=${decode_dir}/${stem}.npy -DCROP=${y},${x} -DRAW=${OTARU_TEST_RAW_DIR}/${stem}.ARW
                         -DCLI=$<TARGET_FILE:otaru-cli>)
    endif()
    add_test(NAME grain_stats_${name}_ref COMMAND ${CMAKE_COMMAND} -DMODE=ref ${args} -P ${CMAKE_CURRENT_SOURCE_DIR}/oracle_grain_stats.cmake)
    add_test(NAME grain_stats_${name} COMMAND ${CMAKE_COMMAND} -DMODE=compare ${args} -DEXE=$<TARGET_FILE:test_grain_stats>
             -P ${CMAKE_CURRENT_SOURCE_DIR}/oracle_grain_stats.cmake)
    set_tests_properties(grain_stats_${name}_ref PROPERTIES FIXTURES_SETUP grain_stats_${name}_ref LABELS slow RESOURCE_LOCK oracle_python)
    set_tests_properties(grain_stats_${name} PROPERTIES FIXTURES_REQUIRED grain_stats_${name}_ref LABELS slow)
endfunction()
if(OTARU_ORACLE_PYTHON)
    foreach(ev -6 -4 -2 0 2 4 6)
        string(REPLACE "-" "m" ev_name ${ev})
        if(ev GREATER 0)
            set(ev_name p${ev})
        endif()
        grain_stats_test(portra400_endura_ev${ev_name} portra400_endura_stochastic flat:${ev})
        grain_stats_test(gold200_supra_ev${ev_name} gold200_supra_grain flat:${ev})
        # BW (plan 13, P13-R8): Double-X / 2302 and Tri-X scanned; the one channel against OTARU's three lanes
        grain_stats_test(doublex_ev${ev_name} doublex_2302_grain flat:${ev})
        grain_stats_test(trix_ev${ev_name} trix_scan_grain flat:${ev})
    endforeach()
    grain_stats_test(portra400_endura__DSC3772 portra400_endura_stochastic _DSC3772:3712:0)
    grain_stats_test(portra400_endura__DSC3615 portra400_endura_stochastic _DSC3615:0:3200)
    grain_stats_test(portra400_endura__DSC5615 portra400_endura_stochastic _DSC5615:2560:256)
    grain_stats_test(portra400_endura__DSC7166 portra400_endura_stochastic _DSC7166:1000:2200)
else()
    message(STATUS "OTARU_ORACLE_PYTHON not set: tests 'grain_stats_*' are NOT registered")
endif()
if(OTARU_ORACLE_PYTHON)   # the judge on synthetic statistics: NaN and no-noise channels never pass silently (no reference needed)
    add_test(NAME grain_stats_judge COMMAND ${OTARU_ORACLE_PYTHON} -I ${CMAKE_SOURCE_DIR}/tools/oracle/compare_grain_stats.py --self-test)
endif()

# Bit-exact guard (P5-R10): FNV-1a hashes of synthetic renders and blurs, recorded with the plan-4 engine (oracle-free).
otaru_test(bitexact test_bitexact.cpp)
target_link_libraries(test_bitexact PRIVATE otaru_engine)
add_dependencies(test_bitexact otaru_data)

# keep_grain (plan 16b task 3b, P16b-R21): "keep grain size" on a reduced export, Pipeline::render_reduced_grain (GPU, oracle-free).
otaru_test(keep_grain test_keep_grain.cpp)
target_link_libraries(test_keep_grain PRIVATE otaru_engine)
add_dependencies(test_keep_grain otaru_data)

# White-balance shift (P6-R8): `white_balance` (oracle-free) checks directions, the bit-exact default, the stage cache
# with W in the K1 key and the settings; `oracle_white_balance` compares wb_matrix and Robertson with colour-science.
otaru_test(geometry test_geometry.cpp)
target_link_libraries(test_geometry PRIVATE otaru_engine)
# lens (plan 20 task 3, P20-R4, R5, R7): LensMap's tables and hide zoom against lens_point_exact, the lens + geometry resample on
# synthetic pictures (coordinates, straight lines, gain, no empty edge, the fused crop, strips and threads, the ends, tiny). CPU.
otaru_test(lens test_lens.cpp)
target_link_libraries(test_lens PRIVATE otaru_engine)
# transform (plan 21 task 2, P21-R3..R8, R10, R14): the homography and its map against a long-double reference, the lens + transform + geometry
# resample on synthetic pictures (keystone grid, coordinates, strips and threads, empty areas at 0), the transform-free path bit for bit, the
# rotate and flip conjugates, constrain_crop, the Guided solve and its bad guides, the ends, tiny frames. CPU.
otaru_test(transform test_transform.cpp)
target_link_libraries(test_transform PRIVATE otaru_engine)
# lines (plan 21b task 2, P21b-R3): find_lines on synthetic pictures (six strips at 0..90 degrees: length, angle and ends; noise and a
# ramp with no lines; the order; bit-identical twice; tiny pictures and bad sizes). CPU.
otaru_test(lines test_lines.cpp)
target_link_libraries(test_lines PRIVATE otaru_engine)
# mask_units (plan 24 task 2, P24-R2..R4): the mask model, SpektraLab's gradient, brush and join formulas with Density (the CPU
# references), the limits, and mask_frame against upright_point (angle, turn, mirror, transform, crop and crop-mode views). CPU.
otaru_test(mask_units test_mask.cpp)
target_link_libraries(test_mask_units PRIVATE otaru_engine)
# mask_gpu (plan 24 task 4, P24-R6): brush planes stamped on the GPU against stamp_cpu, the prefix rule's incremental stamping
# bit-identical to one bake and to other batches, the undo rebake (its ms, U1), the soft LRU cap, the plane size rule, freed memory.
# Block "apply" (plan 24 task 5, P24-R5): masks in Pipeline's encode tail on synthetic inputs (no photo files).
otaru_test(mask_gpu test_mask_gpu.cpp)
target_link_libraries(test_mask_gpu PRIVATE otaru_engine)
add_dependencies(test_mask_gpu otaru_data)
# upright (plan 21b task 3, P21b-R5, R6): solve_upright's Level, Vertical, Full and Auto on synthetic lines (accuracy, stray lines trimmed,
# too few lines, the Auto chain, a grid of 200 distortions in range, determinism), Guided's bits unchanged, acts() of a solved value, and
# find_lines -> solve_upright on synthetic buildings and a horizon. CPU, no files.
otaru_test(upright test_upright.cpp)
target_link_libraries(test_upright PRIVATE otaru_engine)

otaru_test(white_balance test_white_balance.cpp)
target_link_libraries(test_white_balance PRIVATE otaru_engine)
target_include_directories(test_white_balance PRIVATE ${CMAKE_SOURCE_DIR}/third_party)
add_dependencies(test_white_balance otaru_data)
if(OTARU_ORACLE_PYTHON)
    set(wb_reference_json ${CMAKE_BINARY_DIR}/oracle/wb_reference.json)
    add_test(NAME oracle_wb_reference
        COMMAND ${OTARU_ORACLE_PYTHON} -I ${CMAKE_SOURCE_DIR}/tools/oracle/wb_reference.py ${wb_reference_json})
    set_tests_properties(oracle_wb_reference PROPERTIES FIXTURES_SETUP wb_reference RESOURCE_LOCK oracle_python)
    add_test(NAME oracle_white_balance COMMAND test_white_balance --oracle ${wb_reference_json})
    set_tests_properties(oracle_white_balance PROPERTIES FIXTURES_REQUIRED wb_reference)
else()
    message(STATUS "OTARU_ORACLE_PYTHON not set: test 'oracle_white_balance' is NOT registered")
endif()

otaru_test(display_color test_display_color.cpp)
target_link_libraries(test_display_color PRIVATE otaru_display otaru_export)   # icc_srgb_v2 (P9-R28)

otaru_test(canvas test_canvas.cpp)
target_link_libraries(test_canvas PRIVATE otaru_display)
# Scopes pass (P8-R15): synthetic pictures counted on the GPU (validation on), three timing medians printed.
otaru_test(scopes test_scopes.cpp)
target_link_libraries(test_scopes PRIVATE otaru_display otaru_app_core)   # task 7: app::vector_bin, the CPU reference
otaru_qt_executable(test_scopes)

# Presentation (P6-R6): context_present (no window) runs a kernel on a Context made with present = true; gui_presenter
# (P6-R14: LABELS gui, RUN_SERIAL) shows a Canvas test pattern in a no-activate window through display::Presenter.
add_executable(test_presenter test_presenter.cpp)
target_include_directories(test_presenter PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
otaru_warnings(test_presenter)
target_link_libraries(test_presenter PRIVATE otaru_display)
otaru_add_shaders(test_presenter ${CMAKE_CURRENT_SOURCE_DIR}/shaders/scale_add.comp)
add_test(NAME context_present COMMAND test_presenter context)
if(WIN32)   # its window is Win32's own
    add_test(NAME gui_presenter COMMAND test_presenter gui)
    set_tests_properties(gui_presenter PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 60)
endif()

# App shell (plan 6 task 7): the pure parts (command line, 100 % panning) link otaru_app_core, not the GUI.
otaru_test(app_options test_app_options.cpp)
target_link_libraries(test_app_options PRIVATE otaru_app_core)
otaru_qt_executable(test_app_options)
otaru_test(app_view test_app_view.cpp)
target_link_libraries(test_app_view PRIVATE otaru_app_core)
otaru_qt_executable(test_app_view)
# UI language (plan 6 task 12, P6-R15): the string table and the saved choice; config files go in a folder under the build tree.
add_executable(test_app_language test_app_language.cpp)
target_include_directories(test_app_language PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
otaru_warnings(test_app_language)
target_link_libraries(test_app_language PRIVATE otaru_app_core)
otaru_qt_executable(test_app_language)
add_test(NAME app_strings COMMAND test_app_language strings)
add_test(NAME app_config COMMAND test_app_language config)
# app_qt_deploy: starts with only the DLLs copied beside it (no mingw or Qt folder on PATH).
add_test(NAME app_qt_deploy COMMAND test_app_language strings)
set_tests_properties(app_qt_deploy PROPERTIES ENVIRONMENT "PATH=$ENV{SystemRoot}\\System32\\;$ENV{SystemRoot}")
# GPU thread's job list (P6-R5) and drag-time preview size (P6-R4), pure.
add_executable(test_schedule test_schedule.cpp)
target_include_directories(test_schedule PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
otaru_warnings(test_schedule)
target_link_libraries(test_schedule PRIVATE otaru_app_core)
otaru_qt_executable(test_schedule)
add_test(NAME app_schedule COMMAND test_schedule schedule)
add_test(NAME app_preview_size COMMAND test_schedule preview_size)
# reduce_aces (plan 14b task 1, P14b-R3): a full decode area-averaged on the CPU to a film thumbnail's input, pure.
otaru_test(app_reduce test_app_reduce.cpp)
target_link_libraries(test_app_reduce PRIVATE otaru_app_core)
otaru_qt_executable(test_app_reduce)
# Adjustment panel table, slider mapping and row layout (plan 6 task 9, P6-R13), pure; digest() needs the data.
otaru_test(controls test_controls.cpp)
target_link_libraries(test_controls PRIVATE otaru_app_core)
otaru_qt_executable(test_controls)
add_dependencies(test_controls otaru_data)
# The Basic section's ten sliders on the edit layer (plan 12 task 6, P12-R8): table, values, History names, reset; pure.
otaru_test(app_edit_controls test_app_edit_controls.cpp)
target_link_libraries(test_app_edit_controls PRIVATE otaru_app_core)
otaru_qt_executable(test_app_edit_controls)
# The Light Leak, Date Stamp and Border sections (plan 15 task 6, P15-R5, R6, R7, R8): table, History names and steps, New Leak, the section resets, the
# stamp's and the edge print's texts, the scope rectangle; pure (the stock names come from data).
otaru_test(app_marks_controls test_app_marks_controls.cpp)
target_link_libraries(test_app_marks_controls PRIVATE otaru_app_core)
otaru_qt_executable(test_app_marks_controls)
# The Color Mixer's calculations (plan 12 task 7, P12-R8, R9): the HSL tabs' fields, History names, the section reset; pure.
otaru_test(app_edit_widgets test_app_edit_widgets.cpp)
target_link_libraries(test_app_edit_widgets PRIVATE otaru_app_core)
otaru_qt_executable(test_app_edit_widgets)
# Film and paper cards (plan 11 task 7, P11-R11): their settings, key and LRU, pure; the profiles need the data.
otaru_test(app_cards test_app_cards.cpp)
target_link_libraries(test_app_cards PRIVATE otaru_app_core)
target_include_directories(test_app_cards PRIVATE ${CMAKE_SOURCE_DIR}/third_party)   # nlohmann: engine/settings_json.hpp
otaru_qt_executable(test_app_cards)
add_dependencies(test_app_cards otaru_data)
# The B&W shelf, the pairing, the development-time chips and the camera filter's History names (plan 13 task 5, P13-R5, R6, R10), pure.
otaru_test(app_bw_controls test_app_bw_controls.cpp)
target_link_libraries(test_app_bw_controls PRIVATE otaru_app_core)
otaru_qt_executable(test_app_bw_controls)
add_dependencies(test_app_bw_controls otaru_data)
# Default export path (P6-R9) and before-film matrix (P6-R12), pure; bypass_matrix needs the data.
# app_watermark (plan 16b task 3): the watermark PNG's reader, colour, resample, placement and blend; Qt reads the PNG, no window.
otaru_test(app_watermark test_app_watermark.cpp)
target_link_libraries(test_app_watermark PRIVATE otaru_app_core)
otaru_qt_executable(test_app_watermark)
add_dependencies(test_app_watermark otaru_data)

# app_film_border (plan 35 task 1): the border renderer, with its own small synthetic scan; no window.
otaru_test(app_film_border test_app_film_border.cpp)
target_link_libraries(test_app_film_border PRIVATE otaru_app_core)
target_include_directories(test_app_film_border PRIVATE ${CMAKE_SOURCE_DIR}/third_party)   # nlohmann: the profiles
otaru_qt_executable(test_app_film_border)
add_dependencies(test_app_film_border otaru_data)

otaru_test(export_ui test_export_ui.cpp)
target_link_libraries(test_export_ui PRIVATE otaru_app_core)
otaru_qt_executable(test_export_ui)
add_dependencies(test_export_ui otaru_data)
# app_export_presets (plan 30 task 1, R2, R3, R13): ExportSettings as JSON, the built-in presets and export-presets.json; pure, its folder is under the build folder.
otaru_test(app_export_presets test_app_export_presets.cpp ARGS ${CMAKE_CURRENT_BINARY_DIR}/app_export_presets)
target_link_libraries(test_app_export_presets PRIVATE otaru_app_core)
target_include_directories(test_app_export_presets PRIVATE ${CMAKE_SOURCE_DIR}/third_party)   # nlohmann
otaru_qt_executable(test_app_export_presets)
# app_export_meta (plan 30 task 3, R9, Review Focus 1): export_metadata, the one guard for Artist, Copyright, serial numbers and GPS; pure.
otaru_test(app_export_meta test_app_export_meta.cpp)
target_link_libraries(test_app_export_meta PRIVATE otaru_app_core)
otaru_qt_executable(test_app_export_meta)
# app_export_batch (plan 31 task 1, R4, R5, R6, R10): the plan of an export of many photos - settings, names, clashes, the memory charge; pure.
otaru_test(app_export_batch test_app_export_batch.cpp)
target_link_libraries(test_app_export_batch PRIVATE otaru_app_core)
otaru_qt_executable(test_app_export_batch)
# export_write (plan 31 task 2, R6, R7, R13): the one way pixels become a file - the writer's bytes, resize, watermark, same names, cancel; no GPU.
# Linked as test_app_import_copy (C1).
otaru_test(export_write test_export_write.cpp ${OTARU_PLATFORM})
target_link_libraries(test_export_write PRIVATE otaru_app_core otaru_display otaru_engine otaru_raw otaru_export
                      ${OTARU_PLATFORM_LIBS})
otaru_qt_executable(test_export_write)
add_dependencies(test_export_write otaru_data)
# app_batch_run (plan 31 task 3, R10, R11, R13, R14): an export of many photos while it runs, with a fake decode and a fake GPU; no window, no GPU. The
# CC0 folder: the decode on one thread and on many (left out when the files are not there). A thread that hangs is a failure after TIMEOUT.
otaru_test(app_batch_run test_app_batch_run.cpp ${OTARU_PLATFORM} ARGS ${OTARU_TEST_SAMPLES_DIR})
target_link_libraries(test_app_batch_run PRIVATE otaru_app_core otaru_display otaru_engine otaru_raw otaru_export
                      ${OTARU_PLATFORM_LIBS})
otaru_test_openmp(test_app_batch_run)   # its own regions, to see the decoders' workers
otaru_qt_executable(test_app_batch_run)
add_dependencies(test_app_batch_run otaru_data)
set_tests_properties(app_batch_run PROPERTIES TIMEOUT 300)
# Undo history model (plan 7 task 2, P7-R10), pure.
otaru_test(app_history test_app_history.cpp)
target_link_libraries(test_app_history PRIVATE otaru_app_core)
otaru_qt_executable(test_app_history)
# Photo info (plan 14b task 5, P14b-R9): rating, flag and color label, what a key asks for applied to one, pure.
otaru_test(app_photo_meta test_app_photo_meta.cpp)
target_link_libraries(test_app_photo_meta PRIVATE otaru_app_core)
otaru_qt_executable(test_app_photo_meta)
# Filtering (plan 14b task 7, P14b-R11, R12): the conditions, the filtered list, the partial index, what is remembered per source, pure.
otaru_test(app_photo_filter test_app_photo_filter.cpp)
target_link_libraries(test_app_photo_filter PRIVATE otaru_app_core)
otaru_qt_executable(test_app_photo_filter)
# Sorting (plan 14c task 5, P14c-R11): name and capture time, the missing last, SortBook (library\view.json), pure.
otaru_test(app_photo_sort test_app_photo_sort.cpp)
target_link_libraries(test_app_photo_sort PRIVATE otaru_app_core)
otaru_qt_executable(test_app_photo_sort)
# The grid's header card (plan 14c task 6, P14c-R13): the filter bar's clicks as a PhotoFilter (pure), the count text, and the card made offscreen.
otaru_test(app_grid_header test_app_grid_header.cpp ${CMAKE_SOURCE_DIR}/app/grid_header.cpp ${CMAKE_SOURCE_DIR}/app/widgets.cpp ${CMAKE_SOURCE_DIR}/app/style.cpp)
target_link_libraries(test_app_grid_header PRIVATE otaru_app_core Qt6::Widgets)
target_compile_definitions(test_app_grid_header PRIVATE OTARU_FONT_DIR="${CMAKE_SOURCE_DIR}/third_party/pretendard")   # --design <folder> writes the design pictures
otaru_qt_executable(test_app_grid_header)
# The Keywords / Keyword List / Metadata panel widget (plan 25 task 3, P25-R5..R7) and InfoPanel::content_height(), offscreen (never shown);
# `test_app_metadata_panel --design <folder>` also writes the design pictures.
otaru_test(app_metadata_panel test_app_metadata_panel.cpp ${CMAKE_SOURCE_DIR}/app/metadata_panel.cpp ${CMAKE_SOURCE_DIR}/app/info_panel.cpp
           ${CMAKE_SOURCE_DIR}/app/widgets.cpp ${CMAKE_SOURCE_DIR}/app/style.cpp)
target_link_libraries(test_app_metadata_panel PRIVATE otaru_app_core Qt6::Widgets)
target_compile_definitions(test_app_metadata_panel PRIVATE OTARU_FONT_DIR="${CMAKE_SOURCE_DIR}/third_party/pretendard")
otaru_qt_executable(test_app_metadata_panel)
# The smart collection's rule window and its Collections row (plan 26 task 3, P26-R10, R11), offscreen (never shown); `test_app_smart_dialog --design <folder>`
# also writes the design pictures.
otaru_test(app_smart_dialog test_app_smart_dialog.cpp ${CMAKE_SOURCE_DIR}/app/smart_dialog.cpp ${CMAKE_SOURCE_DIR}/app/widgets.cpp
           ${CMAKE_SOURCE_DIR}/app/style.cpp)
target_link_libraries(test_app_smart_dialog PRIVATE otaru_app_core Qt6::Widgets)
target_compile_definitions(test_app_smart_dialog PRIVATE OTARU_FONT_DIR="${CMAKE_SOURCE_DIR}/third_party/pretendard")
otaru_qt_executable(test_app_smart_dialog)
# The folder index (plan 14c task 5, P14c-R10): headers through raw::read_header on copies of the CC0 samples (read-only originals) and a fake
# reader; its folder is under the build folder (the test removes that folder by exact name).
otaru_test(app_folder_index test_app_folder_index.cpp ARGS ${CMAKE_CURRENT_BINARY_DIR}/app_folder_index ${OTARU_TEST_SAMPLES_DIR})
target_link_libraries(test_app_folder_index PRIVATE otaru_app_core otaru_raw)
otaru_qt_executable(test_app_folder_index)
# Screen tokens (plan 8 task 2, P8-R2): spec 12.6 colours, the point conversions and the sizes, pure.
otaru_test(app_theme test_app_theme.cpp)
target_link_libraries(test_app_theme PRIVATE otaru_app_core)
otaru_qt_executable(test_app_theme)
# The info line's sentence (plan 8 task 5, P8-R8): EXIF summary, exposure text, pieces and whole-piece dropping, pure.
otaru_test(app_info test_app_info.cpp)
target_link_libraries(test_app_info PRIVATE otaru_app_core)
otaru_qt_executable(test_app_info)
add_dependencies(test_app_info otaru_data)   # the short names of every shipped profile
# The scopes card's numbers (plan 8 task 8, P8-R15): pass choice, histogram shape, clipping, waveform picture, pure.
# Plan 15 task 7: the scopes card's head with the third switch cell, offscreen, both languages.
otaru_test(app_scope_layout test_app_scope_layout.cpp ${CMAKE_SOURCE_DIR}/app/widgets.cpp ${CMAKE_SOURCE_DIR}/app/style.cpp)
target_link_libraries(test_app_scope_layout PRIVATE otaru_app_core Qt6::Widgets)
target_compile_definitions(test_app_scope_layout PRIVATE OTARU_FONT_DIR="${CMAKE_SOURCE_DIR}/third_party/pretendard")
otaru_qt_executable(test_app_scope_layout)
otaru_test(app_scopes test_app_scopes.cpp)
target_link_libraries(test_app_scopes PRIVATE otaru_app_core)
otaru_qt_executable(test_app_scopes)
# Composition guides and aspect rectangles (plan 11 task 9, P11-R14): pure geometry in image px.
otaru_test(app_guides test_app_guides.cpp)
target_link_libraries(test_app_guides PRIVATE otaru_app_core)
otaru_qt_executable(test_app_guides)
# The crop tool's gestures (plan 15c task 4, P15c-R5, R6): hits, cursors, drag limits, angle and aspect, the box's lines; pure.
otaru_test(app_crop_tool test_app_crop_tool.cpp)
target_link_libraries(test_app_crop_tool PRIVATE otaru_app_core)
otaru_qt_executable(test_app_crop_tool)
# The Guided Upright tool's gestures (plan 21 task 5, P21-R8): hits, a guide from a drag and through T, moving an end, the lines and handles; pure.
otaru_test(app_guide_tool test_app_guide_tool.cpp)
target_link_libraries(test_app_guide_tool PRIVATE otaru_app_core)
otaru_qt_executable(test_app_guide_tool)
# The mask tool's gradient handles (plan 24 task 10, P24-R11): hits, gestures in S under a rotated crop and a Transform, the handles' segments; pure.
otaru_test(app_mask_tool test_app_mask_tool.cpp)
target_link_libraries(test_app_mask_tool PRIVATE otaru_app_core)
otaru_qt_executable(test_app_mask_tool)
# The curve editor's gesture rules and readout (plan 11 task 5, P11-R6), pure; every result passes check_curves.
otaru_test(app_curve_edit test_app_curve_edit.cpp)
target_link_libraries(test_app_curve_edit PRIVATE otaru_app_core)
otaru_qt_executable(test_app_curve_edit)
# The photo list and photo identity (plan 9 task 1, P9-R4, P9-R5): a folder of tiny stand-in files under the build
# tree, made and deleted by the test (exact names only), pure.
otaru_test(app_library test_app_library.cpp ARGS ${CMAKE_CURRENT_BINARY_DIR}/app_library)
target_link_libraries(test_app_library PRIVATE otaru_app_core)
otaru_qt_executable(test_app_library)
# Import's copy engine (plan 27 task 1, R2, R6, R7, I3): crc32c, head_tail_hash, copy_verified on synthetic files in a
# QTemporaryDir only; removable_drives (the list only, never a drive's contents). platform_win.cpp linked as test_thumb_route.
otaru_test(app_import_copy test_app_import_copy.cpp ${OTARU_PLATFORM})
target_link_libraries(test_app_import_copy PRIVATE otaru_app_core otaru_display otaru_engine otaru_raw otaru_export
                      ${OTARU_PLATFORM_LIBS})
otaru_qt_executable(test_app_import_copy)
# Every file the app saves, saved while another program reads it (plan 33 task 0): in a QTemporaryDir only. Linked as test_app_import_copy
# (relink.cpp). --perf (by hand): a flush of 2,000 records.
otaru_test(app_save_file test_app_save_file.cpp ${OTARU_PLATFORM})
target_link_libraries(test_app_save_file PRIVATE otaru_app_core otaru_display otaru_engine otaru_raw otaru_export
                      ${OTARU_PLATFORM_LIBS})
otaru_qt_executable(test_app_save_file)
# Relink's model (plan 28 task 1, R2, R4..R7, R20): missing photos, the capped scan, the same-photo comparison, pairing, folder pairing, on synthetic
# files in a QTemporaryDir only. The B4 / I6 measurement (--pair-perf) is its own slow test. Linked as test_app_import_copy (C1).
otaru_test(app_relink test_app_relink.cpp ${OTARU_PLATFORM})
target_link_libraries(test_app_relink PRIVATE otaru_app_core otaru_display otaru_engine otaru_raw otaru_export
                      ${OTARU_PLATFORM_LIBS})
otaru_qt_executable(test_app_relink)
add_test(NAME app_relink_pair_perf COMMAND test_app_relink --pair-perf)
set_tests_properties(app_relink_pair_perf PROPERTIES LABELS slow RUN_SERIAL TRUE TIMEOUT 600)
# Relink's key change (plan 28 task 2, R10..R13): records, journal, metadata, collections, Previous Import and the list rekeyed with the intent
# file, every crash stage finished on open, the caches renamed. Synthetic catalogs and files in a QTemporaryDir only. Linked as test_app_import_copy (C1).
otaru_test(app_relink_apply test_app_relink_apply.cpp ${OTARU_PLATFORM})
target_link_libraries(test_app_relink_apply PRIVATE otaru_app_core otaru_display otaru_engine otaru_raw otaru_export
                      ${OTARU_PLATFORM_LIBS})
target_include_directories(test_app_relink_apply PRIVATE ${CMAKE_SOURCE_DIR}/third_party)   # nlohmann: edits_json.hpp, settings_json.hpp
otaru_qt_executable(test_app_relink_apply)
# R18 B3 / I3 on a synthetic 3,708-photo catalog in a QTemporaryDir (slow; the gate is Task 6's release run).
otaru_test(relink_bench relink_bench.cpp ${OTARU_PLATFORM})
target_link_libraries(test_relink_bench PRIVATE otaru_app_core otaru_display otaru_engine otaru_raw otaru_export
                      ${OTARU_PLATFORM_LIBS})
otaru_qt_executable(test_relink_bench)
set_tests_properties(relink_bench PROPERTIES LABELS slow RUN_SERIAL TRUE TIMEOUT 2700)
# Import's speed against CopyFileExW (plan 27 task 5, R16, rule 18): writes only under C:\tmp\otaru-import-bench\ (its own dst*\ folders are all it deletes).
otaru_test(import_bench import_bench.cpp ${OTARU_PLATFORM})
target_link_libraries(test_import_bench PRIVATE otaru_app_core otaru_display otaru_engine otaru_raw otaru_export
                      ${OTARU_PLATFORM_LIBS})
otaru_qt_executable(test_import_bench)
set_tests_properties(import_bench PROPERTIES LABELS slow RUN_SERIAL TRUE TIMEOUT 2700)
# The small Import window (plan 27 task 3, R3, R13): made and driven, never shown, the Explorer pickers faked (never a native dialog), synthetic cards in a
# QTemporaryDir only; `test_app_import_dialog --design <folder>` also writes the design pictures. platform_win.cpp linked as test_app_import_copy.
otaru_test(app_import_dialog test_app_import_dialog.cpp ${CMAKE_SOURCE_DIR}/app/import_dialog.cpp ${CMAKE_SOURCE_DIR}/app/widgets.cpp
           ${CMAKE_SOURCE_DIR}/app/style.cpp ${OTARU_PLATFORM})
target_link_libraries(test_app_import_dialog PRIVATE otaru_app_core otaru_display otaru_engine otaru_raw otaru_export Qt6::Widgets
                      ${OTARU_PLATFORM_LIBS})
target_compile_definitions(test_app_import_dialog PRIVATE OTARU_FONT_DIR="${CMAKE_SOURCE_DIR}/third_party/pretendard")
otaru_qt_executable(test_app_import_dialog)
# The export dialog (plan 30 task 4, R3..R9, R12): made and driven, never shown, the folder window, the preset name box and the remove question faked (never
# a native dialog), files in a QTemporaryDir only; `test_app_export_dialog --design <folder>` also writes the design pictures.
otaru_test(app_export_dialog test_app_export_dialog.cpp ${CMAKE_SOURCE_DIR}/app/export_dialog.cpp ${CMAKE_SOURCE_DIR}/app/lut_dialog.cpp ${CMAKE_SOURCE_DIR}/app/widgets.cpp
           ${CMAKE_SOURCE_DIR}/app/style.cpp ${OTARU_PLATFORM})
target_link_libraries(test_app_export_dialog PRIVATE otaru_app_core otaru_display otaru_engine otaru_raw otaru_export Qt6::Widgets
                      ${OTARU_PLATFORM_LIBS})
target_compile_definitions(test_app_export_dialog PRIVATE OTARU_FONT_DIR="${CMAKE_SOURCE_DIR}/third_party/pretendard")
otaru_qt_executable(test_app_export_dialog)
# The export's progress window and summary (plan 31 task 4, R13, R15): never shown; `test_app_export_progress --design <folder>` writes the design pictures.
otaru_test(app_export_progress test_app_export_progress.cpp ${CMAKE_SOURCE_DIR}/app/export_progress.cpp ${CMAKE_SOURCE_DIR}/app/widgets.cpp
           ${CMAKE_SOURCE_DIR}/app/style.cpp ${OTARU_PLATFORM})
target_link_libraries(test_app_export_progress PRIVATE otaru_app_core otaru_display otaru_engine otaru_raw otaru_export Qt6::Widgets
                      ${OTARU_PLATFORM_LIBS})
target_compile_definitions(test_app_export_progress PRIVATE OTARU_FONT_DIR="${CMAKE_SOURCE_DIR}/third_party/pretendard")
otaru_qt_executable(test_app_export_progress)
# The "!" badge and the Find Missing Photos window (plan 28 task 4, R3, R9): made and driven, never shown, the folder window faked, stand-in photos in a
# QTemporaryDir only; `test_app_relink_dialog --design <folder>` also writes the design pictures.
otaru_test(app_relink_dialog test_app_relink_dialog.cpp ${CMAKE_SOURCE_DIR}/app/relink_dialog.cpp ${CMAKE_SOURCE_DIR}/app/thumb_strip.cpp
           ${CMAKE_SOURCE_DIR}/app/widgets.cpp ${CMAKE_SOURCE_DIR}/app/style.cpp ${OTARU_PLATFORM})
target_link_libraries(test_app_relink_dialog PRIVATE otaru_app_core otaru_display otaru_engine otaru_raw otaru_export Qt6::Widgets
                      ${OTARU_PLATFORM_LIBS})
target_compile_definitions(test_app_relink_dialog PRIVATE OTARU_FONT_DIR="${CMAKE_SOURCE_DIR}/third_party/pretendard")
otaru_qt_executable(test_app_relink_dialog)
# The thumbnail cache (plan 9 task 3, P9-R8): its disk folders under the build tree, made and deleted by the test (exact
# names only); the CC0 samples (read-only) for its 4-worker check, which alone is skipped without them.
otaru_test(app_thumbs test_app_thumbs.cpp ARGS ${CMAKE_CURRENT_BINARY_DIR}/app_thumbs ${OTARU_TEST_SAMPLES_DIR})
target_link_libraries(test_app_thumbs PRIVATE otaru_app_core otaru_raw otaru_export)
otaru_qt_executable(test_app_thumbs)
if(NOT EXISTS ${OTARU_TEST_SAMPLES_DIR}/manifest.json)
    message(STATUS "CC0 samples not found in ${OTARU_TEST_SAMPLES_DIR}: 'app_thumbs' skips its parallel check")
endif()
# The self-tests' --data-dir guard (plan 9 task 4 fix round 1, P9-R16, F1): its files, folders and junctions under the
# build tree, made and removed by the test (exact names only, never recursively).
# app_thumb_layout (plan 9 task 5, P9-R14): the film strip's and the grid's cell maths, pure.
otaru_test(app_thumb_layout test_app_thumb_layout.cpp)
target_link_libraries(test_app_thumb_layout PRIVATE otaru_app_core)
otaru_qt_executable(test_app_thumb_layout)
otaru_test(app_data_guard test_app_data_guard.cpp ARGS ${CMAKE_CURRENT_BINARY_DIR}/app_data_guard)
target_link_libraries(test_app_data_guard PRIVATE otaru_app_core)
otaru_qt_executable(test_app_data_guard)
# app_catalog (plan 9 task 6b, P9-R26): the catalog folder, its lock and catalog.json, in a scratch folder here.
otaru_test(app_catalog test_app_catalog.cpp ARGS ${CMAKE_CURRENT_BINARY_DIR}/app_catalog)
target_link_libraries(test_app_catalog PRIVATE otaru_app_core)
otaru_qt_executable(test_app_catalog)
# catalog_read_only (plan 33 task 1): Catalog::open_read_only beside another process that holds the catalog, opens it or saves into it 2,000 times.
otaru_test(catalog_read_only test_catalog_read_only.cpp)
target_link_libraries(test_catalog_read_only PRIVATE otaru_app_core)
otaru_qt_executable(test_catalog_read_only)
add_dependencies(test_catalog_read_only otaru_data)   # EditStore::load digests a record's start
set_tests_properties(catalog_read_only PROPERTIES TIMEOUT 600)
# plan 33 task 2: the settings an AI program may change (pure; the profiles), then otaru-mcp: its protocol with stand-in tools, its three reading tools on
# a synthetic catalog in a QTemporaryDir and two CC0 samples (read where they are), and the real exe over pipes. No window. mcp_bench (LABELS slow): a
# synthetic catalog of 50,000 photos with records, times and memory printed.
otaru_test(app_setting_changes test_app_setting_changes.cpp)
target_link_libraries(test_app_setting_changes PRIVATE otaru_app_core)
target_include_directories(test_app_setting_changes PRIVATE ${CMAKE_SOURCE_DIR}/third_party)
otaru_qt_executable(test_app_setting_changes)
add_dependencies(test_app_setting_changes otaru_data)
otaru_test(mcp_protocol test_mcp_protocol.cpp)
target_link_libraries(test_mcp_protocol PRIVATE otaru_mcp_core)
otaru_qt_executable(test_mcp_protocol)
if(EXISTS ${OTARU_TEST_SAMPLES_DIR}/manifest.json)
    otaru_test(mcp_tools test_mcp_tools.cpp ARGS ${OTARU_TEST_SAMPLES_DIR})
    target_link_libraries(test_mcp_tools PRIVATE otaru_mcp_core psapi)
    otaru_qt_executable(test_mcp_tools)
    add_dependencies(test_mcp_tools otaru_data)
    add_test(NAME mcp_bench COMMAND test_mcp_tools --bench)
    set_tests_properties(mcp_bench PROPERTIES LABELS slow RUN_SERIAL TRUE TIMEOUT 1800)
else()
    message(STATUS "CC0 samples not found in ${OTARU_TEST_SAMPLES_DIR}: tests 'mcp_tools' and 'mcp_bench' are NOT registered")
endif()
otaru_test(mcp_process test_mcp_process.cpp ARGS $<TARGET_FILE:otaru-mcp>)
target_link_libraries(test_mcp_process PRIVATE otaru_app_core)
target_include_directories(test_mcp_process PRIVATE ${CMAKE_SOURCE_DIR}/third_party)
otaru_qt_executable(test_mcp_process)
add_dependencies(test_mcp_process otaru-mcp)
# plan 33 task 4: the pipe between otaru.exe and otaru-mcp.exe (its name, who is at the other end, bad peers), with this program as the peer; then
# otaru-mcp's end of it, its two tools against a pretended otaru.exe.
otaru_test(pipe_peer test_pipe_peer.cpp ${CMAKE_SOURCE_DIR}/app/pipe_peer.cpp ${CMAKE_SOURCE_DIR}/app/pipe_peer_${OTARU_OS}.cpp ${CMAKE_SOURCE_DIR}/app/ai_channel.cpp)
target_link_libraries(test_pipe_peer PRIVATE otaru_app_core Qt6::Network)
target_include_directories(test_pipe_peer PRIVATE ${CMAKE_SOURCE_DIR}/third_party)
otaru_qt_executable(test_pipe_peer)
otaru_test(mcp_app_client test_mcp_app_client.cpp ${CMAKE_SOURCE_DIR}/app/ai_channel.cpp)
target_link_libraries(test_mcp_app_client PRIVATE otaru_mcp_core)
otaru_qt_executable(test_mcp_app_client)
# plan 33 task 3: the export folder's rule and the servers' mutex (no window, no GPU); then render_photo and export_photos on CC0 samples, in this process
# and through the real exe (a killed one, two at once), LABELS gui.
otaru_test(mcp_export_dir test_mcp_export_dir.cpp)
target_link_libraries(test_mcp_export_dir PRIVATE otaru_mcp_core)
otaru_qt_executable(test_mcp_export_dir)
add_executable(test_mcp_render test_mcp_render.cpp)
target_include_directories(test_mcp_render PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
otaru_warnings(test_mcp_render)
target_link_libraries(test_mcp_render PRIVATE otaru_mcp_core psapi)
otaru_qt_executable(test_mcp_render)
add_dependencies(test_mcp_render otaru-mcp otaru_data)
if(EXISTS ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW AND EXISTS ${OTARU_TEST_SAMPLES_DIR}/Canon_EOS_R5_32.CR3
   AND EXISTS ${OTARU_TEST_SAMPLES_DIR}/Olympus_E-M1MarkIII_16bit_43.ORF AND EXISTS ${OTARU_TEST_SAMPLES_DIR}/Apple_iPhone_12_Pro_8bit_43.DNG)
    add_test(NAME mcp_render COMMAND test_mcp_render ${OTARU_TEST_SAMPLES_DIR} ${CMAKE_CURRENT_BINARY_DIR}/mcp_render $<TARGET_FILE:otaru-mcp>)
    set_tests_properties(mcp_render PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 1200)
else()
    message(STATUS "CC0 samples not found in ${OTARU_TEST_SAMPLES_DIR}: test 'mcp_render' is NOT registered")
endif()
# app_copy_settings (plan 14 task 2, P14-R2, P14-R3): the copy groups' key table and paste_settings, pure.
otaru_test(app_copy_settings test_app_copy_settings.cpp)
target_link_libraries(test_app_copy_settings PRIVATE otaru_app_core)
target_include_directories(test_app_copy_settings PRIVATE ${CMAKE_SOURCE_DIR}/third_party)   # nlohmann: engine/settings_json.hpp
otaru_qt_executable(test_app_copy_settings)
# app_preset_store (plan 14c task 2, P14c-R3, R4, P14c-R0): presets.json, the PresetStore and the list steps, pure; its folder is under the build folder.
otaru_test(app_preset_store test_app_preset_store.cpp ARGS ${CMAKE_CURRENT_BINARY_DIR}/app_preset_store)
target_link_libraries(test_app_preset_store PRIVATE otaru_app_core)
target_include_directories(test_app_preset_store PRIVATE ${CMAKE_SOURCE_DIR}/third_party)   # nlohmann: engine/settings_json.hpp
otaru_qt_executable(test_app_preset_store)
# app_collections (plan 14c task 3, P14c-R0, R5, R6): collections.json, the CollectionStore, membership groups and list steps, a random model; pure, its folder is under the build folder.
otaru_test(app_collections test_app_collections.cpp ARGS ${CMAKE_CURRENT_BINARY_DIR}/app_collections)
target_link_libraries(test_app_collections PRIVATE otaru_app_core)
target_include_directories(test_app_collections PRIVATE ${CMAKE_SOURCE_DIR}/third_party)   # nlohmann
otaru_qt_executable(test_app_collections)
# app_metadata_store (plan 25 task 1, P25-R1, R2): metadata.json, the MetadataStore and the keyword and field value rules; pure, its folder is under the build folder.
otaru_test(app_metadata_store test_app_metadata_store.cpp ARGS ${CMAKE_CURRENT_BINARY_DIR}/app_metadata_store)
target_link_libraries(test_app_metadata_store PRIVATE otaru_app_core)
target_include_directories(test_app_metadata_store PRIVATE ${CMAKE_SOURCE_DIR}/third_party)   # nlohmann
otaru_qt_executable(test_app_metadata_store)
# convert_write (plan 32 task 1): the catalog converter's model, path matching, writing and report; synthetic sources and files in a QTemporaryDir only.
# Linked as test_app_import_copy (C1).
otaru_test(convert_write test_convert_write.cpp ${OTARU_PLATFORM})
target_link_libraries(test_convert_write PRIVATE otaru_convert_core otaru_app_core otaru_display otaru_engine otaru_raw otaru_export
                      ${OTARU_PLATFORM_LIBS})
target_include_directories(test_convert_write PRIVATE ${CMAKE_SOURCE_DIR}/third_party)   # nlohmann: engine/settings_json.hpp
otaru_qt_executable(test_convert_write)
# convert_lrcat (plan 32 task 3): the .lrcat reader on catalogs the test makes itself with Qt SQL, in a QTemporaryDir only. Linked as convert_write.
otaru_test(convert_lrcat test_convert_lrcat.cpp ${OTARU_PLATFORM})
target_link_libraries(test_convert_lrcat PRIVATE otaru_convert_core otaru_app_core otaru_display otaru_engine otaru_raw otaru_export
                      ${OTARU_PLATFORM_LIBS})
otaru_qt_executable(test_convert_lrcat)
# convert_xmp (plan 32 task 4): XMP sidecars and a folder of them, written by the test in a QTemporaryDir only. Linked as convert_write.
otaru_test(convert_xmp test_convert_xmp.cpp ${OTARU_PLATFORM})
target_link_libraries(test_convert_xmp PRIVATE otaru_convert_core otaru_app_core otaru_display otaru_engine otaru_raw otaru_export
                      ${OTARU_PLATFORM_LIBS})
target_include_directories(test_convert_xmp PRIVATE ${CMAKE_SOURCE_DIR}/third_party)   # nlohmann: engine/settings_json.hpp
otaru_qt_executable(test_convert_xmp)
# convert_smart (plan 32 task 4): Lightroom smart collection texts into OTARU's rules. Linked as convert_write.
otaru_test(convert_smart test_convert_smart.cpp ${OTARU_PLATFORM})
target_link_libraries(test_convert_smart PRIVATE otaru_convert_core otaru_app_core otaru_display otaru_engine otaru_raw otaru_export
                      ${OTARU_PLATFORM_LIBS})
otaru_qt_executable(test_convert_smart)
# convert_window (plan 32 task 5): the converter's window, made and driven, never shown, the pickers faked; `test_convert_window --design <folder>` also
# writes the design pictures. convert_bench (LABELS slow): a synthetic 50,000-photo catalog through the window, measured (R17).
set(otaru_convert_window_sources ${CMAKE_SOURCE_DIR}/convert/convert_window.cpp ${CMAKE_SOURCE_DIR}/app/style.cpp
    ${CMAKE_SOURCE_DIR}/app/widgets.cpp ${OTARU_PLATFORM})
otaru_test(convert_window test_convert_window.cpp ${otaru_convert_window_sources})
target_compile_definitions(test_convert_window PRIVATE OTARU_FONT_DIR="${CMAKE_SOURCE_DIR}/third_party/pretendard")
otaru_test(convert_bench convert_bench.cpp ${otaru_convert_window_sources})
foreach(t test_convert_window test_convert_bench)
    target_link_libraries(${t} PRIVATE otaru_convert_core otaru_app_core otaru_display otaru_engine otaru_raw otaru_export Qt6::Widgets
                          ${OTARU_PLATFORM_LIBS} psapi)
    otaru_qt_executable(${t})
endforeach()
set_tests_properties(convert_bench PROPERTIES LABELS slow RUN_SERIAL TRUE TIMEOUT 2700)
# app_library_steps (plan 14 task 3, P14-R3, P14-R4, P14-R12): library steps against a separately written reference model,
# the journal, records through a real EditStore in a scratch folder here. No window, no photo files.
otaru_test(app_library_steps test_app_library_steps.cpp ARGS ${CMAKE_CURRENT_BINARY_DIR}/app_library_steps)
target_link_libraries(test_app_library_steps PRIVATE otaru_app_core)
target_include_directories(test_app_library_steps PRIVATE ${CMAKE_SOURCE_DIR}/third_party)   # nlohmann: engine/settings_json.hpp
otaru_qt_executable(test_app_library_steps)
# 2,000 sequences of the paste kind and 2,000 more with photo info steps (plan 14b task 5): 887-924 s in plan 15b-15c, 1,523 s on 2026-12-02 with no code change on its path (machine load); about 30 minutes in debug at worst
set_tests_properties(app_library_steps PROPERTIES TIMEOUT 2700)
# the full 2,000-seed meta model (plan 14b Task 5); the default run above uses 400
add_test(NAME app_library_steps_full COMMAND test_app_library_steps ${CMAKE_CURRENT_BINARY_DIR}/app_library_steps_full 2000 2000)
set_tests_properties(app_library_steps_full PROPERTIES LABELS slow TIMEOUT 5400)
# app_library_worker (plan 14b task 4, P14b-R7): the library worker thread over a real EditStore in a scratch folder here: the same
# operations inline and through the worker give the same records, the threshold, busy, the answer on the ctx's thread, closing
# waits, the open photo first, a stopped op, the UI thread's longest block. No window, no photo files.
otaru_test(app_library_worker test_app_library_worker.cpp ARGS ${CMAKE_CURRENT_BINARY_DIR}/app_library_worker)
target_link_libraries(test_app_library_worker PRIVATE otaru_app_core)
otaru_qt_executable(test_app_library_worker)
# app_selection, app_edited_marks (plan 14 task 4, P14-R8, P14-R9): the strip's selection rules, pure; the edited badge's
# rule and its worker thread over a real EditStore in a scratch folder here.
otaru_test(app_selection test_app_selection.cpp)
target_link_libraries(test_app_selection PRIVATE otaru_app_core)
otaru_qt_executable(test_app_selection)
otaru_test(app_edited_marks test_app_edited_marks.cpp ARGS ${CMAKE_CURRENT_BINARY_DIR}/app_edited_marks)
target_link_libraries(test_app_edited_marks PRIVATE otaru_app_core)
target_include_directories(test_app_edited_marks PRIVATE ${CMAKE_SOURCE_DIR}/third_party)   # nlohmann: engine/settings_json.hpp
otaru_qt_executable(test_app_edited_marks)
# app_film_key, app_film_store, app_film_thumbs (plan 14b task 2, P14b-R2, R4..R6): the film thumbnail's key with its coverage
# check, the film folder, the manager with fake hooks. Scratch folders under the build tree, made and removed by the test.
otaru_test(app_film_key test_app_film_key.cpp ARGS ${CMAKE_CURRENT_BINARY_DIR}/app_film_key)
target_link_libraries(test_app_film_key PRIVATE otaru_app_core)
target_include_directories(test_app_film_key PRIVATE ${CMAKE_SOURCE_DIR}/third_party)   # nlohmann: engine/settings_json.hpp
otaru_qt_executable(test_app_film_key)
otaru_test(app_film_store test_app_film_store.cpp ARGS ${CMAKE_CURRENT_BINARY_DIR}/app_film_store)
target_link_libraries(test_app_film_store PRIVATE otaru_app_core otaru_raw otaru_export)
otaru_qt_executable(test_app_film_store)
otaru_test(app_standard_store test_app_standard_store.cpp ARGS ${CMAKE_CURRENT_BINARY_DIR}/app_standard_store)
target_link_libraries(test_app_standard_store PRIVATE otaru_app_core otaru_raw otaru_export)
target_include_directories(test_app_standard_store PRIVATE ${CMAKE_SOURCE_DIR}/third_party)   # nlohmann: engine/settings_json.hpp (film_key.hpp)
otaru_qt_executable(test_app_standard_store)
otaru_test(app_film_thumbs test_app_film_thumbs.cpp ARGS ${CMAKE_CURRENT_BINARY_DIR}/app_film_thumbs)
target_link_libraries(test_app_film_thumbs PRIVATE otaru_app_core otaru_raw otaru_export)
otaru_qt_executable(test_app_film_thumbs)
# app_thumb_prune (plan 14c task 8, P14c-R15): the disk caches' prune and ThumbCache's every-200th-write prune, in a scratch folder under the build tree.
otaru_test(app_thumb_prune test_app_thumb_prune.cpp ARGS ${CMAKE_CURRENT_BINARY_DIR}/app_thumb_prune)
target_link_libraries(test_app_thumb_prune PRIVATE otaru_app_core otaru_raw otaru_export)
otaru_qt_executable(test_app_thumb_prune)
# app_copy_dialog (plan 14 task 5, P14-R2, P14-R3): the Copy Settings window, made and driven, never shown. Plan 29 task 1: `--design <folder>` writes the
# design pictures (style.cpp and the Pretendard files for them, as app_import_dialog).
otaru_test(app_copy_dialog test_app_copy_dialog.cpp ${CMAKE_SOURCE_DIR}/app/copy_dialog.cpp ${CMAKE_SOURCE_DIR}/app/style.cpp)
target_link_libraries(test_app_copy_dialog PRIVATE otaru_app_core otaru_display otaru_engine Qt6::Widgets)
target_compile_definitions(test_app_copy_dialog PRIVATE OTARU_FONT_DIR="${CMAKE_SOURCE_DIR}/third_party/pretendard")
otaru_qt_executable(test_app_copy_dialog)
# app_ai_catalogs_dialog (owner 2027-01-01): Settings › Catalogs AI Can See…, made and driven, never shown. `--picture <folder>` writes its pictures.
otaru_test(app_ai_catalogs_dialog test_app_ai_catalogs_dialog.cpp ${CMAKE_SOURCE_DIR}/app/ai_catalogs_dialog.cpp ${CMAKE_SOURCE_DIR}/app/style.cpp)
target_link_libraries(test_app_ai_catalogs_dialog PRIVATE otaru_app_core otaru_display otaru_engine Qt6::Widgets)
target_compile_definitions(test_app_ai_catalogs_dialog PRIVATE OTARU_FONT_DIR="${CMAKE_SOURCE_DIR}/third_party/pretendard")
otaru_qt_executable(test_app_ai_catalogs_dialog)
# app_lut_dialog (plan 15 task 3, P15-R3, P15-R12): the LUT export window, made and driven, never shown; scratch folder under the build tree.
otaru_test(app_lut_dialog test_app_lut_dialog.cpp ${CMAKE_SOURCE_DIR}/app/lut_dialog.cpp ARGS ${CMAKE_CURRENT_BINARY_DIR}/app_lut_dialog)
target_link_libraries(test_app_lut_dialog PRIVATE otaru_app_core Qt6::Widgets)
otaru_qt_executable(test_app_lut_dialog)
add_dependencies(test_app_lut_dialog otaru_data)
# app_edits (plan 9 task 7, P9-R9, P9-R11): the per-photo records and their write thread, in test catalogs made in a
# scratch folder here (removed through clean_data_dir). No window.
otaru_test(app_edits test_app_edits.cpp ARGS ${CMAKE_CURRENT_BINARY_DIR}/app_edits)
target_link_libraries(test_app_edits PRIVATE otaru_app_core)
target_include_directories(test_app_edits PRIVATE ${CMAKE_SOURCE_DIR}/third_party)   # nlohmann: app/edits_json.hpp
otaru_qt_executable(test_app_edits)
add_dependencies(test_app_edits otaru_data)   # dir_missing digests a record's start (P11-R23)
# The print's own ends for the clipping triangles (plan 8 task 20, P8-R32): a 2x1 render on the GPU, no window.
otaru_test(app_ends test_app_ends.cpp)
target_link_libraries(test_app_ends PRIVATE otaru_app_core)
otaru_qt_executable(test_app_ends)
add_dependencies(test_app_ends otaru_data)   # the profiles (pre-flight 3 F57)
# gui_shell (P7-R11): the Qt window without the GPU: manifest facts, dark theme, menus and keys, Library | Develop and
# the panels, the screen language round trip (English; gui_shell_ko starts in Korean), a drop, About; shown without
# activation, closed by itself. gui_shell starts with only the DLLs beside it (no mingw or Qt folder on PATH).
add_test(NAME gui_shell COMMAND otaru --selftest-shell)
set_tests_properties(gui_shell PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 60
                     ENVIRONMENT "PATH=$ENV{SystemRoot}\\System32\\;$ENV{SystemRoot}")
add_test(NAME gui_shell_ko COMMAND otaru --selftest-shell --lang ko)
set_tests_properties(gui_shell_ko PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 60)
# gui_selftest_busy (the 2026-11-14 incident): with the self-test lock held, one otaru --selftest-shell started and waited
# for exits with code 3 and the busy line within 5 s. A collision fails; it is never a skip.
add_executable(test_selftest_lock test_selftest_lock.cpp)
target_include_directories(test_selftest_lock PRIVATE ${CMAKE_SOURCE_DIR})
otaru_warnings(test_selftest_lock)
add_test(NAME gui_selftest_busy COMMAND test_selftest_lock $<TARGET_FILE:otaru> ${CMAKE_CURRENT_BINARY_DIR}/gui_selftest_busy.txt)
set_tests_properties(gui_selftest_busy PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 30)
# gui_open* (P6-R14): open a photo in the real app, wait for the film render on screen, report the times. Each also
# saves its fitted window picture (P8-R11: the canvas read back) under the build tree, never test-renders/ (private
# photos); a picture not saved fails the test.
foreach(pair gui_open:_DSC3615 gui_open_portrait:_DSC5615)
    string(REPLACE ":" ";" pair ${pair})
    list(GET pair 0 name)
    list(GET pair 1 stem)
    if(EXISTS ${OTARU_TEST_RAW_DIR}/${stem}.ARW)
        add_test(NAME ${name} COMMAND otaru --selftest-open ${OTARU_TEST_RAW_DIR}/${stem}.ARW
                 --out ${CMAKE_CURRENT_BINARY_DIR}/${name}_window.png)
        set_tests_properties(${name} PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 90)
    else()
        message(STATUS "${stem}.ARW not found in ${OTARU_TEST_RAW_DIR}: test '${name}' is NOT registered")
    endif()
endforeach()
if(EXISTS ${OTARU_TEST_RAW_DIR}/_DSC3615.ARW AND EXISTS ${OTARU_TEST_RAW_DIR}/_DSC7166.ARW)
    add_test(NAME gui_open_twice COMMAND otaru --selftest-open ${OTARU_TEST_RAW_DIR}/_DSC3615.ARW ${OTARU_TEST_RAW_DIR}/_DSC7166.ARW)
    set_tests_properties(gui_open_twice PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 90)
else()
    message(STATUS "_DSC3615.ARW or _DSC7166.ARW not found in ${OTARU_TEST_RAW_DIR}: test 'gui_open_twice' is NOT registered")
endif()
# gui_open_cc0 (plan 22 task 6: S1, P1, S6): gui_open on the CC0 Sony photo (no catalog: the embedded JPEG's path), for the before / after table.
if(EXISTS ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW)
    add_test(NAME gui_open_cc0 COMMAND otaru --selftest-open ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW)
    set_tests_properties(gui_open_cc0 PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 90)
else()
    message(STATUS "Sony_ILCE-7M4_14bit_32.ARW not found in ${OTARU_TEST_SAMPLES_DIR}: test 'gui_open_cc0' is NOT registered")
endif()
# gui_export (P6-R9, P7-R4, P7-R13, Review Focus 3 and 4): export a portrait photo while a settings change follows,
# check the file, a refused second export, an export of other settings; a press ended by a deactivation; `\` and the
# won key held, and `\` ended by a deactivation; a close right after an export. The self-test deletes its output itself.
if(EXISTS ${OTARU_TEST_RAW_DIR}/_DSC5615.ARW)
    add_test(NAME gui_export COMMAND otaru --selftest-export ${OTARU_TEST_RAW_DIR}/_DSC5615.ARW
             --out ${CMAKE_CURRENT_BINARY_DIR}/gui_export.jpg)
    set_tests_properties(gui_export PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 90)
else()
    message(STATUS "_DSC5615.ARW not found in ${OTARU_TEST_RAW_DIR}: test 'gui_export' is NOT registered")
endif()
# gui_drag_* (P6-R2, P7-R11, P7-R12): drive the panel's SliderRow with Qt mouse events posted on a timed test thread in
# the real app; passes when the drag frames' median is <= 33 ms and the last frame shown is the final full render.
# gui_drag_validate repeats exposure_ev with the validation layer (no validation error either). Each drag frame is also
# counted for the scopes card (P8-R15: its median after the present <= 1.0 ms); gui_drag_waveform counts the RGB
# waveform, the others the histogram.
if(EXISTS ${OTARU_TEST_RAW_DIR}/_DSC3615.ARW)
    foreach(field exposure_ev halation_amount print_exposure wb_temperature_k)
        add_test(NAME gui_drag_${field} COMMAND otaru --selftest-drag ${field} ${OTARU_TEST_RAW_DIR}/_DSC3615.ARW)
        set_tests_properties(gui_drag_${field} PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 90)
    endforeach()
    add_test(NAME gui_drag_validate COMMAND otaru --selftest-drag exposure_ev ${OTARU_TEST_RAW_DIR}/_DSC3615.ARW --validate)
    set_tests_properties(gui_drag_validate PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 90)
    add_test(NAME gui_drag_waveform COMMAND otaru --selftest-drag wb_temperature_k ${OTARU_TEST_RAW_DIR}/_DSC3615.ARW
             --scope waveform)
    set_tests_properties(gui_drag_waveform PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 90)
    add_test(NAME gui_drag_vector COMMAND otaru --selftest-drag wb_temperature_k ${OTARU_TEST_RAW_DIR}/_DSC3615.ARW
             --scope vectorscope)   # plan 15 task 7: the vectorscope's 128x128 count (P15-R9)
    set_tests_properties(gui_drag_vector PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 90)
    # plan 15 task 8 (P15-R7, M7j): the three marks on (tests/settings/marks_all.json: black border, date stamp, left light leak). gui_drag_marks: the
    # exposure drag (the light follows the gain: the K1 cache's light table changes at each frame, stage_cache allows 2 submits), gui_drag_marks_leak:
    # the Light Leak Amount drag; each passes at a frame median <= 33 ms.
    add_test(NAME gui_drag_marks COMMAND otaru --selftest-drag exposure_ev ${OTARU_TEST_RAW_DIR}/_DSC3615.ARW
             --settings ${CMAKE_CURRENT_SOURCE_DIR}/settings/marks_all.json)
    add_test(NAME gui_drag_marks_leak COMMAND otaru --selftest-drag leak_amount ${OTARU_TEST_RAW_DIR}/_DSC3615.ARW
             --settings ${CMAKE_CURRENT_SOURCE_DIR}/settings/marks_all.json)
    set_tests_properties(gui_drag_marks gui_drag_marks_leak PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 90)
else()
    message(STATUS "_DSC3615.ARW not found in ${OTARU_TEST_RAW_DIR}: tests 'gui_drag_*' are NOT registered")
endif()
# P10-R18: CAM16 drag time recorded once, beside oklch, on a CC0 sample (no new owner-photo test). --output-gamut is
# the run's gamut (never saved); the line names it and every drawn frame must have used it.
if(EXISTS ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW)
    add_test(NAME gui_drag_cc0_oklch COMMAND otaru --selftest-drag halation_amount
             ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW --record-frames)
    add_test(NAME gui_drag_cc0_cam16 COMMAND otaru --selftest-drag halation_amount
             ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW --output-gamut cam16_classic --record-frames)
    set_tests_properties(gui_drag_cc0_oklch gui_drag_cc0_cam16 PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 90)
else()
    message(STATUS "Sony_ILCE-7M4_14bit_32.ARW not found in ${OTARU_TEST_SAMPLES_DIR}: tests 'gui_drag_cc0_oklch', 'gui_drag_cc0_cam16' are NOT registered")
endif()
# P11-R6, P11-R19 (plan 11 task 5): the two curve sections. gui_drag_cc0_scene_curve: the exposure drag with an S-shaped Scene
# Curve on (the curve's tables are rebuilt at every configure), gui_drag_cc0_tone_curve: a Tone Curve point dragged on the
# plot; both pass at a frame median <= 33 ms. gui_curves: every gesture of both editors with Qt events on the real
# widgets, one undo step each, undone and redone to the ends, the extremes, a restart (a test catalog).
if(EXISTS ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW)
    add_test(NAME gui_drag_cc0_scene_curve COMMAND otaru --selftest-drag exposure_ev
             ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW --settings ${CMAKE_CURRENT_SOURCE_DIR}/settings/scene_curve_s.json)
    add_test(NAME gui_drag_cc0_tone_curve COMMAND otaru --selftest-drag tone_curve
             ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW)
    add_test(NAME gui_curves COMMAND otaru --selftest-curves ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW
             --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_curves.otaru)
    set_tests_properties(gui_drag_cc0_scene_curve gui_drag_cc0_tone_curve PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 90)
    # P12-R11 (plan 12 task 6): the Basic section's sliders dragged on the edit layer. edit_contrast: the pointwise pass in
    # every frame; edit_clarity: the slider dragged from Clarity +50 (tests/settings/edit_clarity.json, the blur pair in every
    # frame); _exposure: the exposure drag with that Clarity on (the detail pass behind every frame). Each passes at a frame
    # median <= 33 ms.
    add_test(NAME gui_drag_cc0_edit_contrast COMMAND otaru --selftest-drag edit_contrast
             ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW)
    add_test(NAME gui_drag_cc0_edit_clarity COMMAND otaru --selftest-drag edit_clarity
             ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW --settings ${CMAKE_CURRENT_SOURCE_DIR}/settings/edit_clarity.json)
    add_test(NAME gui_drag_cc0_edit_clarity_exposure COMMAND otaru --selftest-drag exposure_ev
             ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW --settings ${CMAKE_CURRENT_SOURCE_DIR}/settings/edit_clarity.json)
    # P12-R11 (plan 12 task 7): the Color Mixer's Red Hue slider (the Hue tab's first row) dragged, the HSL pass in every frame.
    add_test(NAME gui_drag_cc0_edit_hsl COMMAND otaru --selftest-drag edit_hsl_red_hue
             ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW)
    # P12-R10 (plan 12 task 8): the Color Grading Shadows wheel dragged (3-Way's small wheel), the grading in every frame; the
    # line says grade=ok: the five views change nothing, 3-Way places the wheels, four drags are four History steps.
    add_test(NAME gui_drag_cc0_edit_grading COMMAND otaru --selftest-drag edit_grade_shadows
             ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW)
    # P12-R7 (plan 12 task 9): the Point Color Hue slider of the selected point dragged (tests/settings/edit_points.json: two
    # points), the point pass in every frame; the line says point=ok: the chip starts the pick mode, Esc ends it, a click on a
    # coloured place adds one point (one step), a grey one only says so, the x removes it; and pixel_at is the render's own pixel.
    add_test(NAME gui_drag_cc0_edit_point COMMAND otaru --selftest-drag edit_point_hue
             ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW --settings ${CMAKE_CURRENT_SOURCE_DIR}/settings/edit_points.json)
    set_tests_properties(gui_drag_cc0_edit_contrast gui_drag_cc0_edit_clarity gui_drag_cc0_edit_clarity_exposure
                         gui_drag_cc0_edit_hsl gui_drag_cc0_edit_grading gui_drag_cc0_edit_point PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 90)
    # P11-R13..R16 (plan 11 task 9): the exposure drag with every canvas mark on - the golden spiral (128 segments), a 2.39 mask,
    # the clipping cover and the before / after split. "before" is rendered once, when the split is turned on, by no Drag frame
    # (split=ok on the line); the median stays <= 33 ms (P11-R19).
    add_test(NAME gui_drag_cc0_overlays COMMAND otaru --selftest-drag exposure_ev
             ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW --guide golden_spiral --aspect 2.39 --clipping --split --mid-switch)
    # the marks (and so the split) on before the photo opens, the I overlay off and on: exactly one "before" render, after the open
    add_test(NAME gui_drag_cc0_overlays_open COMMAND otaru --selftest-drag exposure_ev
             ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW --guide thirds --split --marks-first)
    add_test(NAME gui_drag_cc0_overlays_open_info COMMAND otaru --selftest-drag exposure_ev
             ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW --guide thirds --split --marks-first --info-overlay info1)
    set_tests_properties(gui_drag_cc0_overlays gui_drag_cc0_overlays_open gui_drag_cc0_overlays_open_info PROPERTIES
                         LABELS gui RUN_SERIAL TRUE TIMEOUT 90)
    set_tests_properties(gui_curves PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 180)
    # gui_edit (plan 12 task 10, P12-R8, P12-R14, Review Focus 4): the edit layer end to end with Qt events on the real widgets of
    # the Basic, Color Mixer and Color Grading sections and the Point Color eyedropper: every gesture one undo step (Basic ↺, tab
    # switch, double-click on a wheel, ↺ pressed while a slider is held or a value box is open), a mixed history undone and redone
    # to the ends bit for bit, the places the edit shows in (the Navigator, the scopes, the export) and does not (cards, `\`, the I
    # overlay text), Carry Settings, a restart over a test catalog, the identity canvas.
    add_test(NAME gui_edit COMMAND otaru --selftest-edit ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW
             --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_edit.otaru)
    set_tests_properties(gui_edit PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 300)
    # gui_bw (plan 13 task 6, P13-R7, Review Focus 2, 3, 5): the B&W shelf, the development-time chips and the camera filter box with
    # Qt events on the real widgets: every gesture one undo step, the picture R = G = B (the wheels tone it), a mixed history undone
    # and redone to the ends bit for bit, a restart over a test catalog, a hand-made version 4 record opened unchanged, the cards,
    # and the film cards metered through a camera filter with auto exposure on (the pump_cards check).
    add_test(NAME gui_bw COMMAND otaru --selftest-bw ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW
             --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_bw.otaru)
    set_tests_properties(gui_bw PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 600)
    # gui_bw_more (plan 13b task 5, P13b-R7, R11, R12, R13): HP5 Plus on Multigrade IV RC, the paper grade chips, the source tags and their
    # tooltips, the recommended dots, a mixed history of the new films undone and redone to the ends bit for bit, a restart over a test
    # catalog, a hand-made version 6 record opened unchanged, the new cards grey and a colour card without a tag.
    add_test(NAME gui_bw_more COMMAND otaru --selftest-bw-more ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW
             --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_bw_more.otaru)
    set_tests_properties(gui_bw_more PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 600)
    # plan 13b task 5: the drag test of the Paper Grade chips: HP5 Plus on Multigrade IV RC (tests/settings/bw_grade.json), the grade chips
    # pressed in turn like a drag; frame median and first frame <= 33 ms.
    add_test(NAME gui_drag_cc0_grade COMMAND otaru --selftest-drag paper_grade
             ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW --settings ${CMAKE_CURRENT_SOURCE_DIR}/settings/bw_grade.json)
    set_tests_properties(gui_drag_cc0_grade PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 90)
    # P13-R10 (plan 13 task 6): the drag test of a B&W film: Double-X on 2302 (tests/settings/bw_doublex.json), the film's development
    # time chips pressed in turn like a drag (a Drag frame and a Release behind every click); frame median and first frame <= 33 ms.
    add_test(NAME gui_drag_cc0_bw COMMAND otaru --selftest-drag film_development_time
             ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW --settings ${CMAKE_CURRENT_SOURCE_DIR}/settings/bw_doublex.json)
    set_tests_properties(gui_drag_cc0_bw PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 90)
    # film-none plan task 5 (P-N1, P-N3, P-N5, P-N8, Review Focus 1, 2, 4, 5): the exposure drag with film None (tests/settings/none.json:
    # the neutral pass behind every frame; the other drag tests start on Portra 400); frame median and first frame <= 33 ms.
    add_test(NAME gui_drag_cc0_none COMMAND otaru --selftest-drag exposure_ev
             ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW --settings ${CMAKE_CURRENT_SOURCE_DIR}/settings/none.json)
    set_tests_properties(gui_drag_cc0_none PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 90)
    # plan 15c task 6 (P15c-R5, R10): the exposure drag on a cropped photo (0.6 x 0.5, 5 degrees: tests/settings/crop_5deg.json, the host input
    # turned and cut before the film), and the crop tool's angle drag with crop mode on (--crop-mode: its frames are View frames, no render;
    # the line also says leave_crop_ms: R -> the real-geometry full render presented); frame median and first frame <= 33 ms.
    add_test(NAME gui_drag_cc0_crop COMMAND otaru --selftest-drag exposure_ev
             ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW --settings ${CMAKE_CURRENT_SOURCE_DIR}/settings/crop_5deg.json)
    add_test(NAME gui_drag_cc0_crop_view COMMAND otaru --selftest-drag crop_angle
             ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW --settings ${CMAKE_CURRENT_SOURCE_DIR}/settings/crop_5deg.json --crop-mode)
    # final review F3 (option b): the same angle drag with crop mode OFF: the drag turns the mode on, so its frames are the mode's View frames (median <= 33 ms; the
    # first frame is the mode coming on, printed and not gated)
    add_test(NAME gui_drag_cc0_crop_angle COMMAND otaru --selftest-drag crop_angle
             ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW --settings ${CMAKE_CURRENT_SOURCE_DIR}/settings/crop_5deg.json)
    set_tests_properties(gui_drag_cc0_crop gui_drag_cc0_crop_view gui_drag_cc0_crop_angle PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 90)
    # plan 18 task 5 (P18-R13): the drag times of the scene adjustments (CC0 Sony, Portra 400 as the other drags; the settings files carry the
    # "scene" object of all fourteen keys). D9 / D10 are the plain exposure and colour temperature drags after the plan's change (the "after" of the
    # Task 1 "before"); E1 Red Hue, E2 Dehaze, E3 Noise Reduction Luminance with only that adjustment on; E4 / E5 the exposure and temperature drags
    # with all three on, E6 the exposure drag with film None, E7 the Luminance drag with all three on (the worst way). Each line is gated at a frame
    # median <= 33 ms (a row over it is the plan's Task 5b: the line names the number).
    set(scene_cc0 ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW)
    set(scene_dir ${CMAKE_CURRENT_SOURCE_DIR}/settings)
    add_test(NAME gui_drag_cc0_exposure COMMAND otaru --selftest-drag exposure_ev ${scene_cc0})
    add_test(NAME gui_drag_cc0_wb COMMAND otaru --selftest-drag wb_temperature_k ${scene_cc0})
    # owner 2026-12-29: in the 100 % view a drag frame is the full render (7028 x 4688 here), never the enlarged preview; the limits are this PC's times
    # with room to spare. The mist and lens rows are the slow ones.
    add_test(NAME gui_drag_100_exposure COMMAND otaru --selftest-drag exposure_ev ${scene_cc0} --at-100 --frame-limit 150)
    add_test(NAME gui_drag_100_print COMMAND otaru --selftest-drag print_exposure ${scene_cc0} --at-100 --frame-limit 100)
    add_test(NAME gui_drag_100_halation COMMAND otaru --selftest-drag halation_amount ${scene_cc0} --at-100 --frame-limit 250)
    add_test(NAME gui_drag_100_mist COMMAND otaru --selftest-drag halation_amount ${scene_cc0} --settings ${scene_dir}/bpm05.json --at-100 --frame-limit 500)
    add_test(NAME gui_drag_100_lens COMMAND otaru --selftest-drag lens_distortion ${scene_cc0} --at-100 --frame-limit 1000)
    set_tests_properties(gui_drag_100_exposure gui_drag_100_print gui_drag_100_halation gui_drag_100_mist gui_drag_100_lens PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 90)
    add_test(NAME gui_drag_cc0_scene_cal COMMAND otaru --selftest-drag scene_red_hue ${scene_cc0} --settings ${scene_dir}/scene_cal.json)
    add_test(NAME gui_drag_cc0_dehaze COMMAND otaru --selftest-drag scene_dehaze ${scene_cc0} --settings ${scene_dir}/scene_dehaze.json)
    add_test(NAME gui_drag_cc0_nr COMMAND otaru --selftest-drag scene_nr_luminance ${scene_cc0} --settings ${scene_dir}/scene_nr.json)
    add_test(NAME gui_drag_cc0_scene_exposure COMMAND otaru --selftest-drag exposure_ev ${scene_cc0} --settings ${scene_dir}/scene_all.json)
    add_test(NAME gui_drag_cc0_scene_wb COMMAND otaru --selftest-drag wb_temperature_k ${scene_cc0} --settings ${scene_dir}/scene_all.json)
    add_test(NAME gui_drag_cc0_scene_none COMMAND otaru --selftest-drag exposure_ev ${scene_cc0} --settings ${scene_dir}/scene_none.json)
    add_test(NAME gui_drag_cc0_scene_nr COMMAND otaru --selftest-drag scene_nr_luminance ${scene_cc0} --settings ${scene_dir}/scene_all.json --frame-limit 45)
    # plan 19 task 3 (P19-R13): the sharpening's drags. E1 the Amount drag with only the sharpening on, E2 the exposure drag with it on (the K1 path),
    # E3 the temperature drag, E4 / E5 the Amount and temperature drags with the scene adjustments on as well, E6 the exposure drag with film None. Each is gated
    # at a frame median <= 33 ms (a row over it is the plan's Task 3b: the line names the number).
    add_test(NAME gui_drag_cc0_sharpen COMMAND otaru --selftest-drag sharpen_amount ${scene_cc0} --settings ${scene_dir}/sharpen.json)
    add_test(NAME gui_drag_cc0_sharpen_exposure COMMAND otaru --selftest-drag exposure_ev ${scene_cc0} --settings ${scene_dir}/sharpen.json)
    add_test(NAME gui_drag_cc0_sharpen_wb COMMAND otaru --selftest-drag wb_temperature_k ${scene_cc0} --settings ${scene_dir}/sharpen.json)
    # sharpen_all, sharpen_all_wb and defringe_all are held to 33 ms again (owner 2026-12-31; 30.5 to 30.9 ms after spec item 153): never raise it, make it faster
    add_test(NAME gui_drag_cc0_sharpen_all COMMAND otaru --selftest-drag sharpen_amount ${scene_cc0} --settings ${scene_dir}/sharpen_all.json)
    add_test(NAME gui_drag_cc0_sharpen_all_wb COMMAND otaru --selftest-drag wb_temperature_k ${scene_cc0} --settings ${scene_dir}/sharpen_all.json)
    add_test(NAME gui_drag_cc0_sharpen_none COMMAND otaru --selftest-drag exposure_ev ${scene_cc0} --settings ${scene_dir}/sharpen_none.json)
    set_tests_properties(gui_drag_cc0_sharpen gui_drag_cc0_sharpen_exposure gui_drag_cc0_sharpen_wb gui_drag_cc0_sharpen_all gui_drag_cc0_sharpen_all_wb
                         gui_drag_cc0_sharpen_none PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 90)
    # plan 20 task 5 (P20-R9): the lens drags. L1 Distortion, L2 Vignetting (the profile photo, lens on by default), L3 Distortion on a photo cropped
    # (0.8 x 0.8) and turned 5 degrees. Each is gated at a frame median <= 33 ms (a row over it is the plan's Task 5b: the line names the number).
    add_test(NAME gui_drag_cc0_lens_distortion COMMAND otaru --selftest-drag lens_distortion ${scene_cc0} --frame-limit 80)
    add_test(NAME gui_drag_cc0_lens_vignetting COMMAND otaru --selftest-drag lens_vignetting ${scene_cc0})
    add_test(NAME gui_drag_cc0_lens_crop COMMAND otaru --selftest-drag lens_distortion ${scene_cc0} --settings ${scene_dir}/lens_crop.json --frame-limit 80)
    set_tests_properties(gui_drag_cc0_lens_distortion gui_drag_cc0_lens_vignetting gui_drag_cc0_lens_crop PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 90)
    # plan 20b task 5 (P20b-R12): the Manual rows' drags. M1 Manual Distortion (the profile photo, lens on), M2 the same on the Nikon (no profile: the first frame builds
    # lens_src_, held to 200 ms), M3 Lens Vignetting Amount, F1 Purple Amount, F2 Purple Amount with the scene adjustments and the sharpening on. Each is gated at a frame
    # median <= 33 ms (a row over it is the plan's Task 5b: the line names the number).
    add_test(NAME gui_drag_cc0_lens_manual_distortion COMMAND otaru --selftest-drag lens_manual_distortion ${scene_cc0} --frame-limit 80)
    add_test(NAME gui_drag_n_lens_manual_distortion COMMAND otaru --selftest-drag lens_manual_distortion ${OTARU_TEST_SAMPLES_DIR}/Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF --frame-limit 80)
    add_test(NAME gui_drag_cc0_lens_manual_vignetting COMMAND otaru --selftest-drag lens_manual_vignetting ${scene_cc0} --frame-limit 80)
    add_test(NAME gui_drag_cc0_defringe COMMAND otaru --selftest-drag defringe_purple ${scene_cc0} --settings ${scene_dir}/defringe.json)
    add_test(NAME gui_drag_cc0_defringe_all COMMAND otaru --selftest-drag defringe_purple ${scene_cc0} --settings ${scene_dir}/defringe_all.json)
    set_tests_properties(gui_drag_cc0_lens_manual_distortion gui_drag_n_lens_manual_distortion gui_drag_cc0_lens_manual_vignetting gui_drag_cc0_defringe
                         gui_drag_cc0_defringe_all PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 90)
    # plan 21 task 4 (P21-R12): the transform drags. T1 Vertical on the Nikon (no profile), T2 Vertical on the Sony (the lens on), T3 Rotate on the cropped and turned
    # Sony with Constrain Crop on (the crop box moves with every frame). Each is gated at a frame median <= 33 ms (a row over it is the plan's Task 4b).
    add_test(NAME gui_drag_n_transform_vertical COMMAND otaru --selftest-drag transform_vertical ${OTARU_TEST_SAMPLES_DIR}/Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF --frame-limit 80)
    add_test(NAME gui_drag_cc0_transform_vertical COMMAND otaru --selftest-drag transform_vertical ${scene_cc0} --frame-limit 80)
    add_test(NAME gui_drag_cc0_transform_crop COMMAND otaru --selftest-drag transform_rotate ${scene_cc0} --settings ${scene_dir}/transform_crop.json --frame-limit 80)
    # gui_drag_cc0_guide (plan 21 task 5, T6): the Guided tool's end handle dragged on the canvas between two drawn guides, a Drag frame per move
    add_test(NAME gui_drag_cc0_guide COMMAND otaru --selftest-drag guide ${scene_cc0} --frame-limit 80)
    set_tests_properties(gui_drag_n_transform_vertical gui_drag_cc0_transform_vertical gui_drag_cc0_transform_crop gui_drag_cc0_guide PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 90)
    set_tests_properties(gui_drag_cc0_exposure gui_drag_cc0_wb gui_drag_cc0_scene_cal gui_drag_cc0_dehaze gui_drag_cc0_nr gui_drag_cc0_scene_exposure
                         gui_drag_cc0_scene_wb gui_drag_cc0_scene_none gui_drag_cc0_scene_nr PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 90)
    # gui_none (film-none plan task 5): the app as it opens (no start_on_film): a fresh test catalog, the photo opens on film None; exposure
    # and Contrast, the Portra card, `\`, the None card, Reset, Ctrl+Z / Ctrl+Y to the ends (settings and picture bytes), a version 5
    # record opened as Portra with its file untouched, a restart.
    add_test(NAME gui_none COMMAND otaru --selftest-none ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW
             ${OTARU_TEST_SAMPLES_DIR}/Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF
             --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_none.otaru)
    set_tests_properties(gui_none PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 300)
    # P11-R14..R18 (plan 11 task 10): the viewer overlays through the View menu, O, Shift+O, J, Y, the scope card's triangles and
    # the zoom text, with Qt events on the real window (a test catalog, a scratch app.json under the build tree): what is drawn,
    # what app.json keeps, that nothing is an undo step, the split's "before" rendered once (CC0 A7M4, then the Nikon Z6 II).
    if(EXISTS ${OTARU_TEST_SAMPLES_DIR}/Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF)
        add_test(NAME gui_overlays COMMAND otaru --selftest-overlays ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW
                 ${OTARU_TEST_SAMPLES_DIR}/Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF
                 --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_overlays.otaru)
        set_tests_properties(gui_overlays PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 180)
    else()
        message(STATUS "Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF not found in ${OTARU_TEST_SAMPLES_DIR}: test 'gui_overlays' is NOT registered")
    endif()
    # gui_cards (plan 11 task 7, P11-R11): the 20 film and 8 paper cards rendered on the GPU thread one at a time, no
    # Card job between the frames of a drag, no old photo's card after a switch; card times and GPU memory recorded.
    add_test(NAME gui_cards COMMAND otaru --selftest-cards ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW)
    set_tests_properties(gui_cards PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 300)
else()
    message(STATUS "Sony_ILCE-7M4_14bit_32.ARW not found in ${OTARU_TEST_SAMPLES_DIR}: tests 'gui_drag_cc0_scene_curve', 'gui_drag_cc0_tone_curve', 'gui_drag_cc0_edit_contrast', 'gui_drag_cc0_edit_clarity', 'gui_drag_cc0_edit_clarity_exposure', 'gui_drag_cc0_edit_hsl', 'gui_drag_cc0_edit_grading', 'gui_drag_cc0_edit_point', 'gui_drag_cc0_overlays', 'gui_drag_cc0_overlays_open', 'gui_drag_cc0_overlays_open_info', 'gui_curves', 'gui_edit', 'gui_cards' are NOT registered")
endif()
# gui_undo (P7-R10, Review Focus 1 and 5): nine steps made with Qt events on the real panel widgets, undone and redone
# one by one (panel and the full render on screen each time), an Undo burst, a key while a slider is held, Undo after a
# lost let-go, a reopen.
if(EXISTS ${OTARU_TEST_RAW_DIR}/_DSC3615.ARW)
    add_test(NAME gui_undo COMMAND otaru --selftest-undo ${OTARU_TEST_RAW_DIR}/_DSC3615.ARW)
    set_tests_properties(gui_undo PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 90)
else()
    message(STATUS "_DSC3615.ARW not found in ${OTARU_TEST_RAW_DIR}: test 'gui_undo' is NOT registered")
endif()
# gui_zoom (P8-R9): click to zoom to 100 % on the pressed point and back to fit, drag to pan past the drag threshold,
# the magnifier and hand cursors, with Qt mouse events sent to the real canvas; none of it an undo step. A load_fail of
# n/a (the cut copy decoded) fails here: this photo must prove the load-failure path (the exit code decides the rest).
if(EXISTS ${OTARU_TEST_RAW_DIR}/_DSC3615.ARW)
    add_test(NAME gui_zoom COMMAND otaru --selftest-zoom ${OTARU_TEST_RAW_DIR}/_DSC3615.ARW)
    set_tests_properties(gui_zoom PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 90
                         FAIL_REGULAR_EXPRESSION "load_fail=n/a")
else()
    message(STATUS "_DSC3615.ARW not found in ${OTARU_TEST_RAW_DIR}: test 'gui_zoom' is NOT registered")
endif()
# gui_mist (P8-R31 revised, owner feedback 13-3, 13-4): mist on, three quick type changes, a click zoom 200 ms after
# another type change, a switch back; the busy cursor and "Preparing mist" while a type waits for its full render (the
# zoom's wait included), the last type alone rendered full size, the UI thread never held up more than 100 ms, the
# in-job GPU memory peak at most 9,216 MiB; a type change minimised before its full render, restored: neither left
# (final fix 2, M1).
if(EXISTS ${OTARU_TEST_RAW_DIR}/_DSC3615.ARW)
    add_test(NAME gui_mist COMMAND otaru --selftest-mist ${OTARU_TEST_RAW_DIR}/_DSC3615.ARW)
    set_tests_properties(gui_mist PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 120)
else()
    message(STATUS "_DSC3615.ARW not found in ${OTARU_TEST_RAW_DIR}: test 'gui_mist' is NOT registered")
endif()
# gui_hold_33 / gui_hold_51 (plan 17c task 1): the loader's hold of three photos of one camera, the middle one open: held count, bytes and
# process peaks (the "before" and "after" of the memory work). Copies of the CC0 Sony (33 MP) and Hasselblad (51 MP) files under the build tree.
if(EXISTS ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW AND EXISTS ${OTARU_TEST_SAMPLES_DIR}/Hasselblad_X1D_II_50C_16bit_43.3FR)
    set(hold_dir ${CMAKE_CURRENT_BINARY_DIR}/hold)
    file(MAKE_DIRECTORY ${hold_dir})
    foreach(n 1 2 3)   # the fixture hold_files: copy_if_different, so a repeat run costs nothing
        add_test(NAME hold_copy_s${n} COMMAND ${CMAKE_COMMAND} -E copy_if_different ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW ${hold_dir}/s${n}.ARW)
        add_test(NAME hold_copy_h${n} COMMAND ${CMAKE_COMMAND} -E copy_if_different ${OTARU_TEST_SAMPLES_DIR}/Hasselblad_X1D_II_50C_16bit_43.3FR ${hold_dir}/h${n}.3FR)
        set_tests_properties(hold_copy_s${n} hold_copy_h${n} PROPERTIES FIXTURES_SETUP hold_files)
    endforeach()
    add_test(NAME gui_hold_33 COMMAND otaru --selftest-browse ${hold_dir}/s1.ARW ${hold_dir}/s2.ARW ${hold_dir}/s3.ARW
             --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_hold_33.otaru)
    add_test(NAME gui_hold_51 COMMAND otaru --selftest-browse ${hold_dir}/h1.3FR ${hold_dir}/h2.3FR ${hold_dir}/h3.3FR
             --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_hold_51.otaru)
    set_tests_properties(gui_hold_33 PROPERTIES PASS_REGULAR_EXPRESSION "hold held=3 " FAIL_REGULAR_EXPRESSION "WRONG")
    set_tests_properties(gui_hold_51 PROPERTIES PASS_REGULAR_EXPRESSION "hold held=2 " FAIL_REGULAR_EXPRESSION "WRONG")
    set_tests_properties(gui_hold_33 gui_hold_51 PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 300 FIXTURES_REQUIRED hold_files)
else()
    message(STATUS "CC0 Sony ARW or Hasselblad 3FR not found in ${OTARU_TEST_SAMPLES_DIR}: tests 'gui_hold_33' and 'gui_hold_51' are NOT registered")
endif()
# gui_hold_pic24 / gui_hold_pic50 (plan 17d tasks 1, 4): the same hold of three pictures, the middle one open: 24 MP JPEGs and 50 MP 16-bit TIFFs
# of the big_pictures fixture. Held (targets N7, N8, P17d-R7): a 24 MP 8-bit picture holds 68.7 MiB, three 206.0 <= 768; a 50 MP 16-bit one
# 288.0 MiB, two 576.0, a third would make 864 > 768.
add_test(NAME gui_hold_pic24 COMMAND otaru --selftest-browse ${CMAKE_CURRENT_BINARY_DIR}/big_pictures/j1.jpg ${CMAKE_CURRENT_BINARY_DIR}/big_pictures/j2.jpg
         ${CMAKE_CURRENT_BINARY_DIR}/big_pictures/j3.jpg --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_hold_pic24.otaru)
add_test(NAME gui_hold_pic50 COMMAND otaru --selftest-browse ${CMAKE_CURRENT_BINARY_DIR}/big_pictures/t1.tif ${CMAKE_CURRENT_BINARY_DIR}/big_pictures/t2.tif
         ${CMAKE_CURRENT_BINARY_DIR}/big_pictures/t3.tif --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_hold_pic50.otaru)
set_tests_properties(gui_hold_pic24 PROPERTIES PASS_REGULAR_EXPRESSION "hold held=3 " FAIL_REGULAR_EXPRESSION "WRONG")
set_tests_properties(gui_hold_pic50 PROPERTIES PASS_REGULAR_EXPRESSION "hold held=2 " FAIL_REGULAR_EXPRESSION "WRONG")
set_tests_properties(gui_hold_pic24 gui_hold_pic50 PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 300 FIXTURES_REQUIRED big_pictures)
# gui_open_bad (Review Focus 3): a text file named .ARW reports a load error (exit 2), the app closes the photo again
# (background, title "OTARU") and does not crash. The regular expression decides the result (ctest then ignores the exit
# code); the line is printed only after the window and both threads are gone, so a crash before that fails.
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/bad.ARW "This is a text file, not a Sony RAW.\n")
add_test(NAME gui_open_bad COMMAND otaru --selftest-open ${CMAKE_CURRENT_BINARY_DIR}/bad.ARW)
set_tests_properties(gui_open_bad PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 90
                     PASS_REGULAR_EXPRESSION "selftest-open: load error: .* canvas=background title=OTARU open_photo=none window=closed")
# gui_browse_cc0 (plan 9 task 4, P9-R6, P9-R7, P9-R16): three CC0 photos (read-only) and bad.ARW as a source in the real
# app: natural order, a failed photo without a box, Left / Right to the ends, a one-photo source's box, drops of files
# and a folder, Recent Folders, the data-folder guard (its test files under the --data-dir, deleted by exact name);
# plan 9 task 6 (P9-R12, P9-R13): the read-ahead of the neighbours, a held Right, a close while a neighbour decodes.
set(cc0_browse ${OTARU_TEST_SAMPLES_DIR}/Canon_EOS_6D_Mark_II_RAW_32.CR2
    ${OTARU_TEST_SAMPLES_DIR}/Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW)
if(EXISTS ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW)   # the three come together (manifest)
    add_test(NAME gui_browse_cc0 COMMAND otaru --selftest-browse ${cc0_browse} ${CMAKE_CURRENT_BINARY_DIR}/bad.ARW
             --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_browse_cc0.otaru)
    set_tests_properties(gui_browse_cc0 PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 180)
    # F1: a data folder outside the build tree (here the CC0 folder itself) is refused before any window or read
    add_test(NAME gui_data_dir_refused COMMAND otaru --selftest-browse ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW
             --data-dir ${OTARU_TEST_SAMPLES_DIR})
    set_tests_properties(gui_data_dir_refused PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 30
                         PASS_REGULAR_EXPRESSION "selftest-browse: data-dir refused: ")
    # gui_catalog (plan 9 task 6b, P9-R26): test catalogs under the build tree opened in the real app: the first start
    # makes one, Recent Folders and thumbnails go into the open catalog, a switch keeps the source, a locked, unreadable
    # or newer catalog changes nothing, the start box's buttons; the UI thread's time at a switch while thumbnails run.
    add_test(NAME gui_catalog COMMAND otaru --selftest-catalog ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW
             --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_catalog.otaru)
    set_tests_properties(gui_catalog PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 120)
    # P9-R26 (fix round 1, M8): a data folder under the build tree whose name is not *.otaru is refused before any
    # window or read
    add_test(NAME gui_data_dir_not_catalog COMMAND otaru --selftest-catalog ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW
             --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_data_dir_not_catalog)
    set_tests_properties(gui_data_dir_not_catalog PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 30
                         PASS_REGULAR_EXPRESSION "selftest-catalog: data-dir refused: .* is not a catalog folder \\(\\*\\.otaru\\)")
    # gui_edits (plan 9 task 8, P9-R10, P9-R11, P9-R23, P9-R26): the three CC0 photos (read-only) in the real app with a
    # test catalog: each photo's settings and undo history kept across photos, a catalog switch and two restarts, the
    # carry rule for unedited photos, a grain seed per photo, an unreadable record never written, a held slider or a
    # typed value at a switch saved to the photo before, 1,000 steps; the switch timings with records.
    add_test(NAME gui_edits COMMAND otaru --selftest-edits ${cc0_browse} --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_edits.otaru)
    set_tests_properties(gui_edits PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 240)
    # gui_ae (plan 11 task 4, P11-R7, P11-R9): the auto exposure option on the three CC0 photos with a test catalog: off
    # by default, a new untouched photo metered once at its open, kept in its record, re-metered inside the film step,
    # edited photos never changed by the switch, a film change before the photo's preview amended; the G2/G3 timing. Plan 25c task 2:
    # each photo's own auto state (the slider shows the metered value, a change by hand turns it off, undo and reset bring it back,
    # carry and paste move it, a version-20 record moved); more opens, so 300 s.
    # gui_browse_cc0_ae: gui_browse_cc0's checks with the switch on (G1: its film-render times against gui_browse_cc0's).
    add_test(NAME gui_ae COMMAND otaru --selftest-ae ${cc0_browse} --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_ae.otaru)
    add_test(NAME gui_browse_cc0_ae COMMAND otaru --selftest-browse ${cc0_browse} ${CMAKE_CURRENT_BINARY_DIR}/bad.ARW
             --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_browse_cc0_ae.otaru --auto-exposure on)
    set_tests_properties(gui_ae gui_browse_cc0_ae PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 180)
    set_tests_properties(gui_ae PROPERTIES TIMEOUT 300)
    # gui_ae_design (plan 25c task 3, rule 17): the exposure row's pictures (automatic and by hand, EN and KO, Dark and Light Gray) into build/t25c/design
    add_test(NAME gui_ae_design COMMAND otaru --selftest-ae ${cc0_browse} --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_ae_design.otaru
             --pictures ${CMAKE_SOURCE_DIR}/build/t25c/design)
    set_tests_properties(gui_ae_design PROPERTIES LABELS "gui;design" RUN_SERIAL TRUE TIMEOUT 120)
    # gui_library (plan 14 task 7, P14-R2..R10): the library features end to end on the real window with Qt events - selecting
    # cells, the Copy Settings window, paste to several photos as one library step and its undo (also after a restart), the edited
    # badge, a catalog's photo list, Import, Ctrl+S, Save Catalog As, a changed and a deleted file. It copies five CC0 photos into
    # folders beside its test catalog (the CC0 folder is read only) and deletes them by exact name.
    if(EXISTS ${OTARU_TEST_SAMPLES_DIR}/Olympus_E-M1MarkIII_16bit_43.ORF AND EXISTS ${OTARU_TEST_SAMPLES_DIR}/manifest.json)
        add_test(NAME gui_library COMMAND otaru --selftest-library ${OTARU_TEST_SAMPLES_DIR}
                 --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_library.otaru)
        set_tests_properties(gui_library PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 600)
        # gui_film_thumbs (plan 14b task 8, P14b-R2..R6): the film thumbnails of edited photos end to end on the real window with Qt
        # events - edited-only, the open photo's change (T3), the disk hit (T1), unedit and redo (T10), a paste to several photos, a
        # monitor LUT, the auto exposure switch's re-key, the slider drag with a queue of eleven photos (T5) and a held slider. Test
        # catalogs under the build tree; synthetic records only there. gui_rating (P14b-R7..R13, R16): rating, flag and color label
        # keys and menu, the library step and its undo (bit for bit, also after a restart), the filter, a version 8 record, and a
        # 200-photo source on the library worker with every refused input.
        add_test(NAME gui_film_thumbs COMMAND otaru --selftest-film-thumbs ${OTARU_TEST_SAMPLES_DIR}
                 --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_film_thumbs.otaru)
        set_tests_properties(gui_film_thumbs PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 900)
        add_test(NAME gui_rating COMMAND otaru --selftest-rating ${OTARU_TEST_SAMPLES_DIR}
                 --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_rating.otaru)
        set_tests_properties(gui_rating PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 600)
        # gui_lib14c (plan 14c task 9, P14c-R0..R15): the Library of plan 14c end to end on the real window with Qt events - presets (one library step,
        # undo bit for bit, 200 photos on the worker), Reset Settings and the section arrows, collections with undoable membership (also after a restart
        # and a deleted collection), the folder index and capture-time sort (the busy bar, a stale done, a close during the read), the grid header card
        # (filter bar, cell size), the Library Info section, the minimum layout, a window without a catalog, a 14b catalog's files. Test catalogs under the
        # build tree; synthetic records only there.
        add_test(NAME gui_lib14c COMMAND otaru --selftest-lib14c ${OTARU_TEST_SAMPLES_DIR}
                 --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_lib14c.otaru)
        set_tests_properties(gui_lib14c PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 900)
        # gui_preset_preview (plan 34 task 2): the preset under the mouse shown on the viewer and the Navigator: its pixels the applied ones, no record,
        # History or panel change, no flash at the click, the zoom back after another picture size, a photo switch and a close in a preview, the times.
        # A test catalog under the build tree.
        add_test(NAME gui_preset_preview COMMAND otaru --selftest-preset-preview ${OTARU_TEST_SAMPLES_DIR}
                 --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_preset_preview.otaru)
        set_tests_properties(gui_preset_preview PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 600)
        # gui_ai, gui_ai_ko (plan 33 task 4): the otaru-mcp.exe beside otaru.exe sees and changes the open photo of the real window over the pipe: one
        # History step each time, undone exactly, R16's refusals, a preset under the mouse, no picture within 3 s, another catalog, a restart. Test catalogs
        # under the build tree.
        add_test(NAME gui_ai COMMAND otaru --selftest-ai ${OTARU_TEST_SAMPLES_DIR} --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_ai.otaru)
        add_test(NAME gui_ai_ko COMMAND otaru --selftest-ai ${OTARU_TEST_SAMPLES_DIR} --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_ai_ko.otaru --lang ko)
        set_tests_properties(gui_ai gui_ai_ko PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 600)
        # gui_vcopy (plan 16 task 3, P16-R6..R9): virtual copies on the real window with Qt events - Ctrl+' in Develop and Grid (one library step, the
        # copy after its master, its settings and hash the master's), Develop's and Grid's Ctrl+Z and Ctrl+Y round trips, 200 photos on the worker,
        # Delete with its box (Library only, copies only), folder and collection sources, filter, sort and Compare, a mixed undo chain and a restart.
        # A test catalog under the build tree; synthetic records only there.
        add_test(NAME gui_vcopy COMMAND otaru --selftest-vcopy ${OTARU_TEST_SAMPLES_DIR}
                 --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_vcopy.otaru)
        set_tests_properties(gui_vcopy PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 900)
        # gui_remove (owner 2026-12-14, Remove from Catalog): Delete / the cell menus with the box (the "Don't show again" checkbox, OK and Cancel), one library
        # step (Ctrl+Z and Ctrl+Y), a master with its copies, the open photo, a collection, Develop's filmstrip menu only, the photo files untouched, Korean.
        # A test catalog under the build tree; three CC0 photos copied there.
        add_test(NAME gui_remove COMMAND otaru --selftest-remove ${OTARU_TEST_SAMPLES_DIR}
                 --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_remove.otaru)
        set_tests_properties(gui_remove PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 900)
        # gui_relink (plan 28 task 3, R13..R15, R19): the idle index-ahead (waits, yields, fills), a folder renamed in "Explorer" and the four photos relinked on the
        # real window (the records, journal, metadata, collections and copies follow; no undo step; the older Ctrl+Z works; the caches follow; the open photo again), a
        # crashed relink finished at the next open, a changed file keeps its edits, no photo file touched, 3,708 photos' UI gap. A test catalog and the four CC0 photos
        # copied under the build tree.
        add_test(NAME gui_relink COMMAND otaru --selftest-relink ${OTARU_TEST_SAMPLES_DIR}
                 --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_relink.otaru)
        set_tests_properties(gui_relink PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 900)
        # gui_search (plan 26 task 4): the search box (300 ms commit, Ctrl+F, Esc), the keys typed into it, Ctrl+Backspace in the box and out of it (Remove Rejected), the text per
        # source with Lock and Ctrl+L, a switch while typing, the Keyword List's arrow and the chip, the live list on a metadata change, the restart and filters.json's version;
        # plan 26 task 5: smart collections (new, live list, filter, edit, rename, delete, refusals, restart and collections.json's version, date rules on the folder
        # index, the film rule, Remove Rejected, a newer file). --selftest-search-design --pictures <dir> makes the design pictures (no test).
        # A test catalog under the build tree; three CC0 photos copied there.
        add_test(NAME gui_search COMMAND otaru --selftest-search ${OTARU_TEST_SAMPLES_DIR}
                 --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_search.otaru)
        set_tests_properties(gui_search PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 900)
        # gui_import (plan 27 task 4, P27-R1..R12): File > Import… on the real window with Qt events - the Explorer picker at once (a fake), the copy by date
        # with the journal untouched (import is no undo step), Ctrl+Z walking the step before it, Previous Import (remove and put back, a restart, a newer file),
        # an import again (nothing copied twice, no -2), a name clash, a stop (the source is gone) and a cancel, Add in place, the filter reset and Lock, Korean.
        # The card, the destinations and the catalog are under the build tree; the CC0 photos are only read.
        add_test(NAME gui_import COMMAND otaru --selftest-import ${OTARU_TEST_SAMPLES_DIR}
                 --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_import.otaru)
        set_tests_properties(gui_import PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 900)
        # gui_metadata (plan 25 task 4, P25-R3..R11): the Library right card's Keywords, Keyword List and Metadata sections with Ctrl+K and the undo of their steps on the
        # real window with Qt events - the keyword box and its "*", the list's clicks, the Mixed fields, a text pending while another photo is picked, Esc, Grid's Ctrl+Z and
        # Ctrl+Y (also with a photo changed outside the journal), Remove from Catalog and the import again, a virtual copy, Develop's key off, a restart and a metadata.json
        # that cannot be read (its bytes stay). A test catalog under the build tree; three CC0 photos copied there.
        add_test(NAME gui_metadata COMMAND otaru --selftest-metadata ${OTARU_TEST_SAMPLES_DIR}
                 --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_metadata.otaru)
        set_tests_properties(gui_metadata PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 900)
        # the design pictures of the right card (no checks): EN and KO, Dark and Light Gray, one photo and three, into build/t25/design
        add_test(NAME gui_metadata_design COMMAND otaru --selftest-metadata-design ${OTARU_TEST_SAMPLES_DIR}
                 --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_metadata_design.otaru --pictures ${CMAKE_SOURCE_DIR}/build/t25/design)
        set_tests_properties(gui_metadata_design PROPERTIES LABELS "gui;design" RUN_SERIAL TRUE TIMEOUT 900)
    else()
        message(STATUS "Olympus_E-M1MarkIII_16bit_43.ORF not found in ${OTARU_TEST_SAMPLES_DIR}: tests 'gui_library', 'gui_film_thumbs', 'gui_rating' are NOT registered")
    endif()
    # gui_m7j (plan 15 task 8, P15-R1..R12, M7j): the film border, date stamp and light leak (marks off = bit identical to the build before plan 15, on =
    # canvas equals the exported file), the .cube LUT window and its bake while the window works, the vectorscope and the new sections' layout end to end
    # on the real window with Qt events; three CC0 photos (read only) and a copy of one without a capture time in a test folder under the build tree.
    if(EXISTS ${OTARU_TEST_SAMPLES_DIR}/Canon_EOS_6D_Mark_II_RAW_32.CR2 AND EXISTS ${OTARU_TEST_SAMPLES_DIR}/Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF)
        add_test(NAME gui_m7j COMMAND otaru --selftest-m7j ${OTARU_TEST_SAMPLES_DIR}
                 --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_m7j.otaru)
        set_tests_properties(gui_m7j PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 1500)
    else()
        message(STATUS "Canon_EOS_6D_Mark_II_RAW_32.CR2 or the Nikon NEF not found in ${OTARU_TEST_SAMPLES_DIR}: test 'gui_m7j' is NOT registered")
    endif()
    # gui_crop (plan 15c task 5, P15c-R5..R11, Review Focus 3): crop mode and the Crop & Rotate section on the real window with Qt events - R / the top bar's button /
    # the section's tool button, the drags and the angle slider (one step each, no render while held), Enter, Esc, X, A, the Photo menu's keys, the mix of Esc and
    # Ctrl+Z / Ctrl+Y, a photo change and a close during a drag, the Copy and Preset windows, Reset, `\` and the split of a cropped photo; two CC0 photos (read only).
    if(EXISTS ${OTARU_TEST_SAMPLES_DIR}/Canon_EOS_6D_Mark_II_RAW_32.CR2 AND EXISTS ${OTARU_TEST_SAMPLES_DIR}/Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF)
        add_test(NAME gui_crop COMMAND otaru --selftest-crop ${OTARU_TEST_SAMPLES_DIR}
                 --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_crop.otaru)
        set_tests_properties(gui_crop PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 900)
    endif()
    # gui_m7k2 (plan 16b task 3, P16b-R19, R20): the export path on the real window - Resize to Fit enlarging the finished picture (Lanczos-3, clamped),
    # the watermark PNG over the final pixels (no film colour, grain, exposure), the failure hook, the refused size, the screen, History and catalog files
    # as before every export; one CC0 photo (read only), TIFF 16-bit files under the build tree.
    if(EXISTS ${OTARU_TEST_SAMPLES_DIR}/Canon_EOS_6D_Mark_II_RAW_32.CR2)
        add_test(NAME gui_m7k2 COMMAND otaru --selftest-m7k2 ${OTARU_TEST_SAMPLES_DIR}
                 --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_m7k2.otaru)
        set_tests_properties(gui_m7k2 PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 900)
    endif()
    # gui_export_dialog (plan 30 task 3, P30-R6, R9, R10, R11): MainWindow::export_file on the real window - the five formats agree, the Metadata section,
    # film info, GPS and serial numbers only when asked, the same-name rule again on the writer thread, a library photo never the target; one CC0 photo (copied
    # into the build tree), files read back through WIC.
    if(EXISTS ${OTARU_TEST_SAMPLES_DIR}/Canon_EOS_6D_Mark_II_RAW_32.CR2)
        add_test(NAME gui_export_dialog COMMAND otaru --selftest-export-dialog ${OTARU_TEST_SAMPLES_DIR}
                 --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_export_dialog.otaru)
        set_tests_properties(gui_export_dialog PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 900)
    endif()
    # gui_export_batch (plan 31 task 4): the export of many photos on the real window - the picked photos, the same pixels as one by one, the same-name boxes,
    # editing while it runs, cancel, what is never written over, quit; copies of six CC0 photos in the build tree.
    set(export_batch_have ON)
    foreach(f Canon_EOS_6D_Mark_II_RAW_32.CR2 Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF Sony_ILCE-7M4_14bit_32.ARW
              Olympus_E-M1MarkIII_16bit_43.ORF Canon_EOS_R5_32.CR3 Panasonic_DC-S5_32.RW2)
        if(NOT EXISTS ${OTARU_TEST_SAMPLES_DIR}/${f})
            set(export_batch_have OFF)
        endif()
    endforeach()
    if(export_batch_have)
        add_test(NAME gui_export_batch COMMAND otaru --selftest-export-batch ${OTARU_TEST_SAMPLES_DIR} --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_export_batch.otaru)
        set_tests_properties(gui_export_batch PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 900)
    endif()
    # gui_export_batch_perf, gui_export_batch_3708 (plan 31 task 6): the speed, memory and edit-while-running numbers (I1, I2, I5, I6) and one run of
    # 3,708 entries (I7) over the owner's private FX3 copies (read only, numbers only in the output) and the CC0 photos. Each needs about 20 GB of free RAM.
    if(export_batch_have AND OTARU_TEST_FX3_SAMPLES_DIR AND EXISTS ${OTARU_TEST_FX3_SAMPLES_DIR}/kyoto AND EXISTS ${OTARU_TEST_FX3_SAMPLES_DIR}/japan
       AND EXISTS ${OTARU_TEST_FX3_SAMPLES_DIR}/hk)
        add_test(NAME gui_export_batch_perf COMMAND otaru --selftest-export-batch ${OTARU_TEST_SAMPLES_DIR} --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_export_batch_perf.otaru
                 --perf ${OTARU_TEST_FX3_SAMPLES_DIR})
        set_tests_properties(gui_export_batch_perf PROPERTIES LABELS "gui;slow" RUN_SERIAL TRUE TIMEOUT 1800)
        add_test(NAME gui_export_batch_3708 COMMAND otaru --selftest-export-batch ${OTARU_TEST_SAMPLES_DIR} --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_export_batch_3708.otaru
                 --perf ${OTARU_TEST_FX3_SAMPLES_DIR} --count 3708)
        set_tests_properties(gui_export_batch_3708 PROPERTIES LABELS "gui;slow" RUN_SERIAL TRUE TIMEOUT 4200)
        foreach(row beside-33mp mixed 50mp-mists)
            add_test(NAME gui_export_batch_perf_${row} COMMAND otaru --selftest-export-batch ${OTARU_TEST_SAMPLES_DIR}
                     --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_export_batch_perf_${row}.otaru --perf ${OTARU_TEST_FX3_SAMPLES_DIR} --row ${row})
            set_tests_properties(gui_export_batch_perf_${row} PROPERTIES LABELS "gui;slow" RUN_SERIAL TRUE TIMEOUT 1800)
        endforeach()
        # it declines on a PC without the room (exit 77): skipped, not failed
        set_tests_properties(gui_export_batch_perf_50mp-mists PROPERTIES SKIP_RETURN_CODE 77)
    else()
        message(STATUS "OTARU_TEST_FX3_SAMPLES_DIR not set or without kyoto, japan, hk: tests 'gui_export_batch_perf', 'gui_export_batch_3708' are NOT registered")
    endif()
    # gui_m7b2 (plan 17 task 5, P17-R7, P17-R13): the relative white balance of a picture file on the real window - the two relative rows, one History step each,
    # Ctrl+Z / Ctrl+Y and the open frame, a RAW and back, 150 typed, the record file, the catalog reopened, a Tungsten pasted from a RAW, the eyedropper on a JPEG
    # stored turned (Orientation 6); the synthetic JPEG of test image_decode (fixture image_files), one CC0 photo (read only).
    if(EXISTS ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW)
        add_test(NAME gui_m7b2 COMMAND otaru --selftest-m7b2 ${CMAKE_CURRENT_BINARY_DIR}/image_decode ${OTARU_TEST_SAMPLES_DIR} ${image_samples_arg}
                 --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_m7b2.otaru)
        set_tests_properties(gui_m7b2 PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 900 FIXTURES_REQUIRED image_files)
    endif()
    # gui_start (plan 16b task 4b, P16b-R22): the start path (open_start_catalog, then start_rendering) over a test catalog of three CC0 photos
    # (read only): ten starts, each with the catalog's first photo open and loaded; a Lock Filter that hides everything; an empty catalog.
    if(EXISTS ${OTARU_TEST_SAMPLES_DIR}/Canon_EOS_6D_Mark_II_RAW_32.CR2 AND EXISTS ${OTARU_TEST_SAMPLES_DIR}/Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF AND EXISTS ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW)
        add_test(NAME gui_start COMMAND otaru --selftest-start ${OTARU_TEST_SAMPLES_DIR}
                 --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_start.otaru)
        set_tests_properties(gui_start PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 900)
    endif()
    # gui_wbpick (plan 16 task 6, P16-R10, R11): the White Balance Selector on the real window with Qt events - W, the section's button and the Photo menu
    # entry as one state, the cross cursor, Esc and a photo change ending it with no step, one click one "wb_pick" step (the Task 5 functions' own value at that
    # screen point, the patch grey, Ctrl+Z and Ctrl+Y bit for bit), a turned, mirrored, cropped and straightened photo, a click off the photo, a patch too
    # dark, Point Color's chip and the eyedropper one at a time, and `\` pressed; two CC0 photos (read only).
    if(EXISTS ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW AND EXISTS ${OTARU_TEST_SAMPLES_DIR}/Canon_EOS_6D_Mark_II_RAW_32.CR2)
        add_test(NAME gui_wbpick COMMAND otaru --selftest-wbpick ${OTARU_TEST_SAMPLES_DIR}
                 --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_wbpick.otaru)
        set_tests_properties(gui_wbpick PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 600)
    endif()
    # gui_scene (plan 18 task 5, P18-R9, R11, Review Focus 4, 5): the scene adjustments' fourteen rows on the real window with Qt events - their places and words, one step
    # per press-drag-let-go with its History name, the ↺ of Calibration, Basic and Grain, thirteen mixed steps undone to the start and redone to the end (bytes), a
    # restart, a version 12 record opened untouched, film None, Copy and Paste, the white balance eyedropper with Red Hue and the identity canvas; two CC0 photos (read only).
    if(EXISTS ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW AND EXISTS ${OTARU_TEST_SAMPLES_DIR}/Canon_EOS_6D_Mark_II_RAW_32.CR2)
        add_test(NAME gui_scene COMMAND otaru --selftest-scene ${OTARU_TEST_SAMPLES_DIR}
                 --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_scene.otaru)
        set_tests_properties(gui_scene PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 600)
    endif()
    # gui_ux3 (plan 22 task 6, R95, R96, R97, Review Focus 1..5): the value box scrub, the name click and the + / - keys, ten mixed steps undone and redone, the saved Standard Previews of
    # eight CC0 photos (file, Fit size, the Preview before the Load, dE00 against the Fit frame, the Snap's time and memory), the cases that fall back to the embedded JPEG, a virtual copy,
    # Remove and Undo, a catalog switch, the export's bytes, the render's bits; the panel pictures with a selected name and (plan 22c) the Settings menu's limit row go to build/t22c/design (both languages and themes); plan 22c's limit_slider: its 1..20 GiB, app.json, the store's limit.
    set(ux3_files Sony_ILCE-7M4_14bit_32.ARW Canon_EOS_6D_Mark_II_RAW_32.CR2 Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF Panasonic_DC-S5_32.RW2
        Pentax_K-1_Mark_II_14bit_32.PEF Olympus_E-M1MarkIII_16bit_43.ORF Canon_EOS_R5_32.CR3 Fujifilm_X-T5_14bit_14bit_compressed_32.RAF)
    set(ux3_have ON)
    foreach(f ${ux3_files})
        if(NOT EXISTS ${OTARU_TEST_SAMPLES_DIR}/${f})
            set(ux3_have OFF)
        endif()
    endforeach()
    if(ux3_have)
        add_test(NAME gui_ux3 COMMAND otaru --selftest-ux3 ${OTARU_TEST_SAMPLES_DIR}
                 --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_ux3.otaru --pictures ${CMAKE_SOURCE_DIR}/build/t22c/design)
        set_tests_properties(gui_ux3 PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 600)
    else()
        message(STATUS "One of the eight CC0 photos of gui_ux3 not found in ${OTARU_TEST_SAMPLES_DIR}: test 'gui_ux3' is NOT registered")
    endif()
    # gui_masks (plan 24 task 8, P24-R11..R13): Masking mode (its keys, the top bar's button, the exclusive modes, the sections hidden), the masks list panel (every
    # list step one undo step, the limits, the names) and the overlay rule (a row's hover, O, the 0.6 s hold) on the real window with Qt events; one CC0 photo (read only).
    if(EXISTS ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW)
        add_test(NAME gui_masks COMMAND otaru --selftest-masks ${OTARU_TEST_SAMPLES_DIR}
                 --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_masks.otaru)
        set_tests_properties(gui_masks PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 600)
        # gui_mask_brush (plan 24 task 11, Review Focus 3): one 2000-point stroke, undone and redone to the byte; prints the undo's frame ms (U2)
        add_test(NAME gui_mask_brush COMMAND otaru --selftest-mask-brush ${OTARU_TEST_SAMPLES_DIR}
                 --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_mask_brush.otaru)
        set_tests_properties(gui_mask_brush PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 600)
        # gui_drag_mask_brush (task 11, K1): a stroke into mask1.json's brush part, each move a Drag frame; --gates judges the frame times
        add_test(NAME gui_drag_mask_brush COMMAND otaru --selftest-drag mask_brush ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW
                 --settings ${CMAKE_CURRENT_SOURCE_DIR}/settings/mask1.json --mask 1 --gates)
        set_tests_properties(gui_drag_mask_brush PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 90)
        # gui_drag_mask_erase / gui_drag_mask_edge (plan 29 task 5, decision 8): the default eraser (brush) rubbing the edge of a painted part
        # (40 strokes made by the run); frames recorded only (the 33 ms gate is the owner's screen's); prints the planes' dabs and rebakes
        foreach(row IN ITEMS mask_erase mask_edge mask_rub)
            add_test(NAME gui_drag_${row} COMMAND otaru --selftest-drag ${row} ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW
                     --settings ${CMAKE_CURRENT_SOURCE_DIR}/settings/mask1.json --mask 1 --record-frames)
            set_tests_properties(gui_drag_${row} PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 90)
        endforeach()
        # gui_drag_mask_rub_full (fix round 1): the short eraser strokes on mask_full.json's 8th mask (8 masks of 16 parts each over the photo)
        add_test(NAME gui_drag_mask_rub_full COMMAND otaru --selftest-drag mask_rub ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW
                 --settings ${CMAKE_CURRENT_SOURCE_DIR}/settings/mask_full.json --mask 8 --record-frames)
        set_tests_properties(gui_drag_mask_rub_full PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 90)
        # K2..K10 (plan 24 task 13): the mask drags of the measurement table. K2-K9 --gates only (--record-frames would turn the 33 ms gate into "record only");
        # "8" rows pick mask 8 (the worst tail: brush + linear + radial, Contrast, Tone Curve, HSL, wheel, Clarity), "_two" rows add both mists; K10: 64 planes
        # past the plane limit, frames recorded, G2 gated.
        foreach(row IN ITEMS
                "mask_brush8|mask_brush|mask8|8" "mask_brush8_two|mask_brush|mask8_two|8"
                "mask_linear|mask_linear|mask1|1" "mask_linear8|mask_linear|mask8|8" "mask_linear8_two|mask_linear|mask8_two|8"
                "mask_slider|mask_edit_contrast|mask1|1" "mask_slider8|mask_edit_contrast|mask8|8" "mask_slider8_two|mask_edit_contrast|mask8_two|8")
            string(REPLACE "|" ";" row_parts "${row}")
            list(GET row_parts 0 row_name)
            list(GET row_parts 1 row_field)
            list(GET row_parts 2 row_json)
            list(GET row_parts 3 row_mask)
            add_test(NAME gui_drag_${row_name} COMMAND otaru --selftest-drag ${row_field} ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW
                     --settings ${CMAKE_CURRENT_SOURCE_DIR}/settings/${row_json}.json --mask ${row_mask} --gates)
            set_tests_properties(gui_drag_${row_name} PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 90)
        endforeach()
        # M1..M3 (plan 25b task 4): the Moire slider of mask 1 (--gates only); M2 is the stroke into the same mask, M3 adds both mists
        foreach(row IN ITEMS "mask_moire|mask_moire|moire1|33" "mask_brush_moire|mask_brush|moire1|33" "mask_moire_two|mask_moire|moire1_two|75")
            string(REPLACE "|" ";" row_parts "${row}")
            list(GET row_parts 0 row_name)
            list(GET row_parts 1 row_field)
            list(GET row_parts 2 row_json)
            list(GET row_parts 3 row_limit)
            add_test(NAME gui_drag_${row_name} COMMAND otaru --selftest-drag ${row_field} ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW
                     --settings ${CMAKE_CURRENT_SOURCE_DIR}/settings/${row_json}.json --mask 1 --gates --frame-limit ${row_limit})
            set_tests_properties(gui_drag_${row_name} PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 90)
        endforeach()
        add_test(NAME gui_drag_mask_full COMMAND otaru --selftest-drag mask_brush ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW
                 --settings ${CMAKE_CURRENT_SOURCE_DIR}/settings/mask_full.json --mask 8 --record-frames --gates)
        set_tests_properties(gui_drag_mask_full PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 90)
        # gui_drag_cc0_two (plan 24 task 14): gui_drag_two's drag and flags on the CC0 photo, no masks: the mist's part of K3/K6/K9 and G1
        # (in plan 24 both mists at 33 MP were over the 6,144 MiB gate on their own, so --gates failed here with exit code 8; since
        # plan 23b it ends with 0: budget 5,857.4 MiB, under the gate)
        add_test(NAME gui_drag_cc0_two COMMAND otaru --selftest-drag halation_amount ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW
                 --settings ${CMAKE_CURRENT_SOURCE_DIR}/settings/two.json --record-frames --gates --card)
        set_tests_properties(gui_drag_cc0_two PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 90)
    endif()
    # gui_sharpen (plan 19 task 3, P19-R10, R12, Review Focus 3, 4, 5, 6): the Detail section's four rows on the real window with Qt events - their places and words,
    # one step per press-drag-let-go with its History name, the ↺, ten mixed steps undone to the start and redone to the end (bytes), a restart, a version 13
    # record opened untouched, film None, Copy and Paste, the canvas against a 16-bit export and the identity canvas; two CC0 photos (read only).
    if(EXISTS ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW AND EXISTS ${OTARU_TEST_SAMPLES_DIR}/Canon_EOS_6D_Mark_II_RAW_32.CR2)
        add_test(NAME gui_sharpen COMMAND otaru --selftest-sharpen ${OTARU_TEST_SAMPLES_DIR}
                 --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_sharpen.otaru)
        set_tests_properties(gui_sharpen PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 600)
    endif()
    # gui_lens (plan 20 task 4, P20-R4, R6, R9, Review Focus 1, 5, 6): the app's input path on the real window - the full input through the lens (bits), the lens
    # Drag's approximation and the exact Release (canvas, Ctrl+Z, a window opened new), the exposure's Drag frames after it making no input, a cropped photo at 5
    # degrees with the lens off and on, the white balance eyedropper through the lens, the film thumbnail's reduced route, the split's left side, a photo with no
    # profile, the GPU's highest buffers with the lens on and off; two CC0 photos (a Sony with a profile, a Nikon without; read only). The panel's lines come with task 5.
    if(EXISTS ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW AND EXISTS ${OTARU_TEST_SAMPLES_DIR}/Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF)
        add_test(NAME gui_lens COMMAND otaru --selftest-lens ${OTARU_TEST_SAMPLES_DIR}
                 --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_lens.otaru)
        set_tests_properties(gui_lens PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 600)
        # gui_lens20b (plan 20b task 5, P20b-R12, Review Focus 1, 3, 4): the Manual rows of Lens Corrections on the real window - the fold, the nine rows' words and steps,
        # the brands' greys, a photo with no profile on every route, the neutral values' bytes, undo and redo of twelve mixed steps, a version 17 record; the two CC0
        # photos above, the X-T5, Olympus and Panasonic samples and (when there) a picture file (read only)
        if(EXISTS ${OTARU_TEST_SAMPLES_DIR}/Fujifilm_X-T5_14bit_14bit_compressed_32.RAF AND EXISTS ${OTARU_TEST_SAMPLES_DIR}/Olympus_E-M1MarkIII_16bit_43.ORF
           AND EXISTS ${OTARU_TEST_SAMPLES_DIR}/Panasonic_DC-S5_32.RW2)
            set(lens20b_picture "")
            if(EXISTS ${OTARU_TEST_IMAGE_SAMPLES_DIR}/Samsung_GalaxyS9_orient6_CC0.jpg)
                set(lens20b_picture ${OTARU_TEST_IMAGE_SAMPLES_DIR}/Samsung_GalaxyS9_orient6_CC0.jpg)
            endif()
            add_test(NAME gui_lens20b COMMAND otaru --selftest-lens20b ${OTARU_TEST_SAMPLES_DIR}
                     --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_lens20b.otaru ${lens20b_picture})
            set_tests_properties(gui_lens20b PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 600)
        endif()
        # gui_transform (plan 21 task 3, P21-R3, R9, R12, R16, Review Focus 1, 4, 5): the render lines of the Transform on the real window - the card job during a
        # warp Drag (C1), the first Drag frame, the full input through the transform (bits), the half-size Drag and the exact Release (canvas, undo, a window
        # opened new, Constrain), the white balance eyedropper and an empty area, the thumbnail, card, Compare and export routes, the split, the GPU's highest
        # buffers; the same two CC0 photos (read only), the transform of tests/settings/transform_v30.json. Task 4 adds the panel's lines: rows, steps, constrain_step,
        # upright_resets, orient_follows, undo_ends, restart, old_record, copy_paste, identity_bits, follows, canvas_equals_export.
        # the picture file (copy_paste's second target) is the positional argument after the options; none without the image samples
        set(transform_picture "")
        if(EXISTS ${OTARU_TEST_IMAGE_SAMPLES_DIR}/Samsung_GalaxyS9_orient6_CC0.jpg)
            set(transform_picture ${OTARU_TEST_IMAGE_SAMPLES_DIR}/Samsung_GalaxyS9_orient6_CC0.jpg)
        endif()
        add_test(NAME gui_transform COMMAND otaru --selftest-transform ${OTARU_TEST_SAMPLES_DIR}
                 --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_transform.otaru --settings ${CMAKE_CURRENT_SOURCE_DIR}/settings/transform_v30.json ${transform_picture})
        set_tests_properties(gui_transform PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 900)
        # gui_upright (plan 21b task 5, P21b-R2, R6-R10, Review Focus 1-5): Upright's four found modes on the real window - click_ms (U1-U5) on the CC0 Sony as the
        # first heavy thing, then synthetic pictures the test writes (a facade, a facade with a wider lens, a horizon, a flat grey, the facade stored turned): chips, none_found,
        # identity_bits, level_horizon, vertical_straightens, auto_matches, alt_found_to_found, resets, cache, full_both, constrain_upright, turned, orient_follows, undo_mix,
        # restart, old_record_v16, paste (N and the picture file), no_decode; the same two CC0 photos (read only)
        set(upright_picture "")
        if(EXISTS ${OTARU_TEST_IMAGE_SAMPLES_DIR}/Samsung_GalaxyS9_orient6_CC0.jpg)
            set(upright_picture ${OTARU_TEST_IMAGE_SAMPLES_DIR}/Samsung_GalaxyS9_orient6_CC0.jpg)
        endif()
        add_test(NAME gui_upright COMMAND otaru --selftest-upright ${OTARU_TEST_SAMPLES_DIR}
                 --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_upright.otaru ${upright_picture})
        set_tests_properties(gui_upright PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 600)
    endif()
    # gui_compare (plan 15b task 3, P15b-R2): Library's view icons and the two-photo Compare view on the real window with Qt events - the icons' presses and
    # accent, hidden in Develop, the pair of picked photos with a picture in each cell, Right and Left, a film chosen in the loupe reaching the Compare
    # picture, Ctrl+Z leaving the mode, a cell press and double click, a one-photo source's hint. Three CC0 photos (read only); a test catalog under the build tree.
    if(EXISTS ${OTARU_TEST_SAMPLES_DIR}/Canon_EOS_6D_Mark_II_RAW_32.CR2 AND EXISTS ${OTARU_TEST_SAMPLES_DIR}/Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF AND EXISTS ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW)
        add_test(NAME gui_compare COMMAND otaru --selftest-compare ${OTARU_TEST_SAMPLES_DIR}
                 --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_compare.otaru)
        set_tests_properties(gui_compare PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 900)
    else()
        message(STATUS "The three CC0 photos of gui_compare not found in ${OTARU_TEST_SAMPLES_DIR}: test 'gui_compare' is NOT registered")
    endif()
else()
    message(STATUS "CC0 samples not found in ${OTARU_TEST_SAMPLES_DIR}: tests 'gui_browse_cc0', 'gui_data_dir_refused', 'gui_catalog', 'gui_data_dir_not_catalog', 'gui_edits', 'gui_ae', 'gui_browse_cc0_ae' are NOT registered")
endif()
# gui_folder_cc0 (plan 9 task 5, P9-R14, F10, F11, F22, F23, F26): the CC0 folder (read-only) opened in the real app at
# 1,100 x 700: the film strip's head, the visible cells' thumbnails made first, every cell filled, the current cell's
# frame, a cell press, Right to the end, another folder opened while thumbnails run, F6 and Shift+Tab, the UI thread's
# longest gap while the strip scrolls; the thumbnail cache under the --data-dir only.
if(EXISTS ${OTARU_TEST_SAMPLES_DIR}/manifest.json)
    add_test(NAME gui_folder_cc0 COMMAND otaru --selftest-folder ${OTARU_TEST_SAMPLES_DIR}
             --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_folder_cc0.otaru)
    set_tests_properties(gui_folder_cc0 PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 180)
else()
    message(STATUS "CC0 samples not found in ${OTARU_TEST_SAMPLES_DIR}: test 'gui_folder_cc0' is NOT registered")
endif()
# The owner's photo tests (plan 9 task 10, P9-R19, P9-R21; owner 2026-11-18 "5개 모두 등록 (권장)"): his photos read
# only; thumbnails and records in test catalogs under the build tree (clean_data_dir at the start and the end); results
# and pictures on this PC only. --gates judges P9-R19's targets by the exit code (without it they are recorded).
# gui_browse: the four as a file source: Right / Left with the neighbours read, a press out of the hold, an exposure drag
# while a neighbour decodes. gui_folder_japan: the whole folder: the list, the first page cold and warm, the strip and the
# grid to the end, Right ten times, Right held, all thumbnails. gui_drag_two / _bpm05, gui_open_3772: plan 8's unmeasured.
set(fx3_four ${OTARU_TEST_RAW_DIR}/_DSC3615.ARW ${OTARU_TEST_RAW_DIR}/_DSC3772.ARW ${OTARU_TEST_RAW_DIR}/_DSC5615.ARW
    ${OTARU_TEST_RAW_DIR}/_DSC7166.ARW)
if(EXISTS ${OTARU_TEST_RAW_DIR}/_DSC3615.ARW AND EXISTS ${OTARU_TEST_RAW_DIR}/_DSC3772.ARW
   AND EXISTS ${OTARU_TEST_RAW_DIR}/_DSC5615.ARW AND EXISTS ${OTARU_TEST_RAW_DIR}/_DSC7166.ARW)
    add_test(NAME gui_browse COMMAND otaru --selftest-browse ${fx3_four}
             --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_browse.otaru --gates)
    set_tests_properties(gui_browse PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 240)
    add_test(NAME gui_folder_japan COMMAND otaru --selftest-folder ${OTARU_TEST_RAW_DIR}
             --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_folder_japan.otaru --gates)
    set_tests_properties(gui_folder_japan PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 600)
    # the mist drags' frame times are recorded only (M7b1); two's GPU memory decides (--gates: <= 6,144 MiB, P9-R19),
    # with one card rendered first (--card: the card pipeline's memory too, P11-R11)
    add_test(NAME gui_drag_two COMMAND otaru --selftest-drag halation_amount ${OTARU_TEST_RAW_DIR}/_DSC3615.ARW
             --settings ${CMAKE_CURRENT_SOURCE_DIR}/settings/two.json --record-frames --gates --card)
    add_test(NAME gui_drag_bpm05 COMMAND otaru --selftest-drag halation_amount ${OTARU_TEST_RAW_DIR}/_DSC3615.ARW
             --settings ${CMAKE_CURRENT_SOURCE_DIR}/settings/bpm05.json --record-frames)
    set_tests_properties(gui_drag_two gui_drag_bpm05 PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 90)
    # plan 23 task 1: recorded only (the mist drags' frame times; _scene = bpm05 with the Scene Curve on, the K1 path's KM cache does not reach it)
    add_test(NAME gui_drag_bpm05_wb COMMAND otaru --selftest-drag wb_temperature_k ${OTARU_TEST_RAW_DIR}/_DSC3615.ARW
             --settings ${CMAKE_CURRENT_SOURCE_DIR}/settings/bpm05.json --record-frames)
    add_test(NAME gui_drag_two_wb COMMAND otaru --selftest-drag wb_temperature_k ${OTARU_TEST_RAW_DIR}/_DSC3615.ARW
             --settings ${CMAKE_CURRENT_SOURCE_DIR}/settings/two.json --record-frames)
    add_test(NAME gui_drag_two_exposure COMMAND otaru --selftest-drag exposure_ev ${OTARU_TEST_RAW_DIR}/_DSC3615.ARW
             --settings ${CMAKE_CURRENT_SOURCE_DIR}/settings/two.json --record-frames)
    add_test(NAME gui_drag_two_contrast COMMAND otaru --selftest-drag edit_contrast ${OTARU_TEST_RAW_DIR}/_DSC3615.ARW
             --settings ${CMAKE_CURRENT_SOURCE_DIR}/settings/two.json --record-frames)
    add_test(NAME gui_drag_bpm05_scene COMMAND otaru --selftest-drag halation_amount ${OTARU_TEST_RAW_DIR}/_DSC3615.ARW
             --settings ${CMAKE_CURRENT_SOURCE_DIR}/settings/bpm05_scene.json --record-frames)
    set_tests_properties(gui_drag_bpm05_wb gui_drag_two_wb gui_drag_two_exposure gui_drag_two_contrast gui_drag_bpm05_scene PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 90)
    add_test(NAME gui_open_3772 COMMAND otaru --selftest-open ${OTARU_TEST_RAW_DIR}/_DSC3772.ARW)
    set_tests_properties(gui_open_3772 PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 90)
    # gui_film_thumbs_measure (plan 14b task 8, M7b3b-2): the owner's 3,708-photo folder, read only, with 300 synthetic edited records and a
    # synthetic paste in a test catalog under the build tree: the film thumbnails' scroll, first-seen and disk-hit times, the memory and
    # disk numbers, the library worker's paste and undo of every photo. It judges by the exit code (the limits of the research's table).
    if(EXISTS ${OTARU_TEST_SAMPLES_DIR}/manifest.json)
        add_test(NAME gui_film_thumbs_measure COMMAND otaru --selftest-film-thumbs ${OTARU_TEST_SAMPLES_DIR}
                 --folder ${OTARU_TEST_RAW_DIR} --measure --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_film_measure.otaru)
        set_tests_properties(gui_film_thumbs_measure PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 1800)
        # gui_lib14c_measure (plan 14c task 9, M7b3b-3): the same folder: the first capture-time sort (headers read, the bar, the UI thread's gap, memory),
        # the second open's sort, every photo selected for Apply Preset / Reset Settings / Add to Collection and their undo, the cell size drag, the
        # journal's sizes with 100 groups, the cache prune with 12,000 files; synthetic records and the index in a test catalog only.
        add_test(NAME gui_lib14c_measure COMMAND otaru --selftest-lib14c ${OTARU_TEST_SAMPLES_DIR}
                 --folder ${OTARU_TEST_RAW_DIR} --measure --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_lib14c_measure.otaru)
        set_tests_properties(gui_lib14c_measure PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 1800)
        # gui_m7j_measure (plan 15 task 8, M7j): the same folder stepped through (Right) with the border, the date stamp and the light leak on: the UI thread's
        # gap (<= 100 ms), the time to the next photo's film render, memory; a test catalog only.
        add_test(NAME gui_m7j_measure COMMAND otaru --selftest-m7j ${OTARU_TEST_SAMPLES_DIR}
                 --folder ${OTARU_TEST_RAW_DIR} --measure --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_m7j_measure.otaru)
        set_tests_properties(gui_m7j_measure PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 1800)
    endif()
else()
    message(STATUS "one of _DSC3615/_DSC3772/_DSC5615/_DSC7166.ARW not found in ${OTARU_TEST_RAW_DIR}: tests 'gui_browse', 'gui_folder_japan', 'gui_drag_two', 'gui_drag_bpm05', 'gui_open_3772' are NOT registered")
endif()
# The owner's external-HDD comparison (owner 2026-11-19): gui_folder_hk runs gui_folder_japan's script on the K: folder,
# gui_browse_hk gui_browse's on its first four ARW in natural order; read only, test catalogs under the build tree. No
# --gates: only ui_gap_ms <= 100 and written=0 decide; the speeds are recorded beside the SSD's.
file(GLOB hk_arw LIST_DIRECTORIES false "${OTARU_TEST_HK_DIR}/*.ARW")
list(SORT hk_arw COMPARE NATURAL CASE INSENSITIVE)
list(LENGTH hk_arw hk_count)
if(hk_count GREATER_EQUAL 4)
    list(SUBLIST hk_arw 0 4 hk_four)
    add_test(NAME gui_browse_hk COMMAND otaru --selftest-browse ${hk_four}
             --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_browse_hk.otaru)
    set_tests_properties(gui_browse_hk PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 240)
    add_test(NAME gui_folder_hk COMMAND otaru --selftest-folder "${OTARU_TEST_HK_DIR}"
             --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_folder_hk.otaru)
    set_tests_properties(gui_folder_hk PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 600)
else()
    message(STATUS "fewer than four ARW in ${OTARU_TEST_HK_DIR} (the drive not connected?): tests 'gui_browse_hk', 'gui_folder_hk' are NOT registered")
endif()

# bw_profile (plan 13 task 1, P13-R2, R3): the three BW profiles, the development-time fold, the 3-lane colour shape, and
# the colour profiles' array fingerprints.
otaru_test(bw_profile test_bw_profile.cpp)
target_link_libraries(test_bw_profile PRIVATE otaru_engine)
target_include_directories(test_bw_profile PRIVATE ${CMAKE_SOURCE_DIR}/third_party)
add_dependencies(test_bw_profile otaru_data)

# bw_data (plan 13b task 1, P13b-R1..R3): data/fotufilm and data/spektralab, their SOURCE.txt SHA-256s, the three-folder search.
otaru_test(bw_data test_bw_data.cpp)
target_link_libraries(test_bw_data PRIVATE otaru_engine bcrypt)
add_dependencies(test_bw_data otaru_data)

# negs_data (plan 15d task 1, P15d-R1..R6): data/negs, its SOURCE.txt SHA-256s, the fourth folder, all 95 profiles load, BB3100 / BB3200 baked.
otaru_test(negs_data test_negs_data.cpp)
target_link_libraries(test_negs_data PRIVATE otaru_engine bcrypt)
add_dependencies(test_negs_data otaru_data)

# bw_precompute (plan 13 task 2, P13-R2, R3): digest's lanes, BW grain / DIR / halation tables, development time, the
# window-less BW tc_lut, colour unchanged (CPU). bw_render (GPU): neutral output, the lanes share one grain draw, the
# development times in the stage cache, the time's direction.
otaru_test(bw_precompute test_bw_precompute.cpp)
target_link_libraries(test_bw_precompute PRIVATE otaru_engine)
add_dependencies(test_bw_precompute otaru_data)
otaru_test(bw_render test_bw_render.cpp)
target_link_libraries(test_bw_render PRIVATE otaru_engine)
add_dependencies(test_bw_render otaru_data)

# bw_checks (plan 13b task 3, P13b-R9; GPU): SpektraLab's bw_checks 1-4 on OTARU - the new films and Double-X on
# Multigrade: a neutral chart, grade 2's mid-grey, the grade ladder, the lens filters (tests/bw_scene.hpp).
otaru_test(bw_checks test_bw_checks.cpp)
target_link_libraries(test_bw_checks PRIVATE otaru_engine)
add_dependencies(test_bw_checks otaru_data)

# camera_filter (plan 13 task 4, P13-R4): Akima against scipy, the Hoya transmittance curves, "none" leaves the tc_lut
# bit for bit, a filter changes the tc_lut and the print balance's mid-grey (CPU).
otaru_test(camera_filter test_camera_filter.cpp)
target_link_libraries(test_camera_filter PRIVATE otaru_engine)
add_dependencies(test_camera_filter otaru_data)

# neutral_curve (film-none plan task 1, P-N6): the default tone curve's ends, monotone, the fitted values (header only).
otaru_test(neutral_curve test_neutral_curve.cpp)
target_include_directories(test_neutral_curve PRIVATE ${CMAKE_SOURCE_DIR})

# film_none (film-none plan task 2, P-N1, P-N6): the engine's film None render (neutral.comp, the default tone curve,
# the output space's OETF, the edit tail), white balance and exposure, K1/K2 kept across it (film A -> None -> A bit for bit
# from the caches, -> B from the input), digest()'s checks.
otaru_test(film_none test_film_none.cpp)
target_link_libraries(test_film_none PRIVATE otaru_engine)
add_dependencies(test_film_none otaru_data)
# invert (plan 29 task 4): the Paper Invert of a scanned negative (precompute_invert, scan_b.comp): off changes nothing,
# the base black, grey neutral, a ramp monotonic, a slide never inverted.
otaru_test(invert test_invert.cpp)
target_link_libraries(test_invert PRIVATE otaru_engine otaru_raw otaru_export)   # raw, export: --design only
add_dependencies(test_invert otaru_data)
# cli_film_none: `otaru-cli render <CC0 sample> <png> --film none` and `otaru-cli bench <CC0 sample> --settings settings/none.json`
# (tests/cli_film_none.cmake); the png in the build tree.
if(EXISTS ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW)
    add_test(NAME cli_film_none
        COMMAND ${CMAKE_COMMAND} -DCLI=$<TARGET_FILE:otaru-cli> -DRAW=${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW
                -DOUT=${CMAKE_CURRENT_BINARY_DIR}/cli_film_none.png -DSETTINGS=${CMAKE_CURRENT_SOURCE_DIR}/settings/none.json
                -P ${CMAKE_CURRENT_SOURCE_DIR}/cli_film_none.cmake)
else()
    message(STATUS "CC0 sample Sony_ILCE-7M4_14bit_32.ARW not found in ${OTARU_TEST_SAMPLES_DIR}: test 'cli_film_none' is NOT registered")
endif()
# cli_lens (plan 20 task 3, P20-R13): `otaru-cli decode <in> <out> --lens` writes the same bytes as without --lens for a photo with no
# profile (the CC0 Nikon Z 6 II), other bytes for the CC0 Sony (a profile); --lens with --codes is a usage error (tests/cli_lens.cmake).
# CC0 samples only (the protected folder's cli test gets no line); the decodes are written under the build tree and removed.
if(EXISTS ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW AND EXISTS ${OTARU_TEST_SAMPLES_DIR}/Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF)
    add_test(NAME cli_lens
        COMMAND ${CMAKE_COMMAND} -DCLI=$<TARGET_FILE:otaru-cli> -DSONY=${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW
                -DNONE=${OTARU_TEST_SAMPLES_DIR}/Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF -DOUTDIR=${CMAKE_CURRENT_BINARY_DIR}/cli_lens
                -P ${CMAKE_CURRENT_SOURCE_DIR}/cli_lens.cmake)
    set_tests_properties(cli_lens PROPERTIES LABELS slow)
else()
    message(STATUS "CC0 samples Sony_ILCE-7M4 / Nikon_Z_6_2 not found in ${OTARU_TEST_SAMPLES_DIR}: test 'cli_lens' is NOT registered")
endif()
# cli_transform (plan 21 task 2, P21-R14): `otaru-cli render` of the CC0 Nikon Z 6 II (no lens profile) with settings that have no "transform"
# and with Transform{} written out are the same bytes; vertical -30 is not, nor Vertical with solved values (plan 21b) (tests/cli_transform.cmake). GPU; CC0 only; removed at the end.
if(EXISTS ${OTARU_TEST_SAMPLES_DIR}/Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF)
    add_test(NAME cli_transform
        COMMAND ${CMAKE_COMMAND} -DCLI=$<TARGET_FILE:otaru-cli> -DRAW=${OTARU_TEST_SAMPLES_DIR}/Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF
                -DOUTDIR=${CMAKE_CURRENT_BINARY_DIR}/cli_transform -P ${CMAKE_CURRENT_SOURCE_DIR}/cli_transform.cmake)
    set_tests_properties(cli_transform PROPERTIES LABELS slow)
else()
    message(STATUS "CC0 sample Nikon_Z_6_2 not found in ${OTARU_TEST_SAMPLES_DIR}: test 'cli_transform' is NOT registered")
endif()
# cli_masks (plan 25b task 5, commit 30bbb20): `otaru-cli render` of the CC0 Sony A7 IV with settings/mask1.json (a brush and a linear mask with Contrast and
# Clarity) is not the bytes of the render with no masks (tests/cli_masks.cmake). GPU; CC0 only; removed at the end.
if(EXISTS ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW)
    add_test(NAME cli_masks
        COMMAND ${CMAKE_COMMAND} -DCLI=$<TARGET_FILE:otaru-cli> -DRAW=${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW
                -DSETTINGS=${CMAKE_CURRENT_SOURCE_DIR}/settings -DOUTDIR=${CMAKE_CURRENT_BINARY_DIR}/cli_masks -P ${CMAKE_CURRENT_SOURCE_DIR}/cli_masks.cmake)
    set_tests_properties(cli_masks PROPERTIES LABELS slow)
else()
    message(STATUS "CC0 sample Sony_ILCE-7M4 not found in ${OTARU_TEST_SAMPLES_DIR}: test 'cli_masks' is NOT registered")
endif()
# noprofile_render (plan 20b task 3, P20b-R10): `otaru-cli render` of the CC0 Nikon Z 6 II (no lens profile): Manual 0 written out is the bytes
# of no "lens"; Manual Distortion 30 is not, and finite (with the oracle Python) (tests/cli_noprofile_render.cmake). GPU; CC0 only; removed at the end.
if(EXISTS ${OTARU_TEST_SAMPLES_DIR}/Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF)
    add_test(NAME noprofile_render
        COMMAND ${CMAKE_COMMAND} -DCLI=$<TARGET_FILE:otaru-cli> -DRAW=${OTARU_TEST_SAMPLES_DIR}/Nikon_Z_6_2_14bit_14bit_compressed_Lossless_32.NEF
                -DOUTDIR=${CMAKE_CURRENT_BINARY_DIR}/noprofile_render -DPYTHON=${OTARU_ORACLE_PYTHON} -P ${CMAKE_CURRENT_SOURCE_DIR}/cli_noprofile_render.cmake)
    set_tests_properties(noprofile_render PROPERTIES LABELS slow)
else()
    message(STATUS "CC0 sample Nikon_Z_6_2 not found in ${OTARU_TEST_SAMPLES_DIR}: test 'noprofile_render' is NOT registered")
endif()
# lens_sony_jpeg (plan 20 task 3 Step 4, P20-R7 reference 3): the CC0 Sony's knots against its camera-corrected JPEG (registration of
# 64 x 64 patches, the radial residual after scale and shift); CA and vignetting measured against it too (both stay unverified). CPU.
# It needs the Sony sample alone (task 3 review).
if(EXISTS ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW)
    otaru_test(lens_sony_jpeg test_lens_jpeg.cpp ARGS ${OTARU_TEST_SAMPLES_DIR}/Sony_ILCE-7M4_14bit_32.ARW)
    target_link_libraries(test_lens_sony_jpeg PRIVATE otaru_raw)
    set_tests_properties(lens_sony_jpeg PROPERTIES LABELS slow)
else()
    message(STATUS "CC0 sample Sony_ILCE-7M4 not found in ${OTARU_TEST_SAMPLES_DIR}: test 'lens_sony_jpeg' is NOT registered")
endif()
# lens_olympus_jpeg, lens_panasonic_jpeg, lens_fuji_jpeg (plan 20b task 2, P20b-R4..R6): the same measurement on the other makers' profiles
# (test_lens_jpeg.cpp --brand). CPU, the CC0 samples only.
if(EXISTS ${OTARU_TEST_SAMPLES_DIR}/manifest.json)
    add_executable(test_lens_brand_jpeg test_lens_jpeg.cpp)
    target_include_directories(test_lens_brand_jpeg PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    otaru_warnings(test_lens_brand_jpeg)
    target_link_libraries(test_lens_brand_jpeg PRIVATE otaru_raw)
    foreach(b olympus:Olympus_E-M1MarkIII_16bit_43.ORF panasonic:Panasonic_DC-S5_32.RW2 fuji:Fujifilm_X-T5_14bit_14bit_compressed_32.RAF)
        string(REPLACE ":" ";" b ${b})
        list(GET b 0 brand)
        list(GET b 1 file)
        if(EXISTS ${OTARU_TEST_SAMPLES_DIR}/${file})
            add_test(NAME lens_${brand}_jpeg COMMAND test_lens_brand_jpeg ${OTARU_TEST_SAMPLES_DIR}/${file} --brand ${brand})
            set_tests_properties(lens_${brand}_jpeg PROPERTIES LABELS slow)
        endif()
    endforeach()
    # the 23/31/23 layout (Task 2 Step 5: the X-T1 and the X-T2 of the seven Fujifilm samples carry it). Both lenses' distortion is all
    # 0 (no sample for that layout's distortion), the X-T2's vignetting gain 1: the X-T1's vignetting only, no test for the X-T2.
    set(stem Fujifilm_X-T1_14bit_uncompressed_32)
    if(EXISTS ${OTARU_TEST_FUJI_DIR}/${stem}.RAF)
        add_test(NAME lens_fuji_jpeg_${stem} COMMAND test_lens_brand_jpeg ${OTARU_TEST_FUJI_DIR}/${stem}.RAF --brand fuji --vignetting-only)
        set_tests_properties(lens_fuji_jpeg_${stem} PROPERTIES LABELS slow)
    endif()
else()
    message(STATUS "CC0 samples not found in ${OTARU_TEST_SAMPLES_DIR}: tests 'lens_olympus_jpeg', 'lens_panasonic_jpeg', 'lens_fuji_jpeg' are NOT registered")
endif()
# lens_sony_zv1 (plan 20 Q2, owner 2026-12-09): the same measurement on the owner's strongly distorted Sony ZV-1 ARWs (read only, never copied;
# only numbers are printed). Registered only when the files exist. CPU.
set(OTARU_TEST_ZV1_DIR "" CACHE PATH "owner's Sony ZV-1 RAWs (read only, private)")
set(zv1_files)
foreach(f _DSC0523.ARW _DSC0530.ARW _DSC0545.ARW)
    if(EXISTS "${OTARU_TEST_ZV1_DIR}/${f}")
        list(APPEND zv1_files "${OTARU_TEST_ZV1_DIR}/${f}")
    endif()
endforeach()
if(zv1_files)
    otaru_test(lens_sony_zv1 test_lens_jpeg.cpp ARGS ${zv1_files} --zv1)
    target_link_libraries(test_lens_sony_zv1 PRIVATE otaru_raw)
    set_tests_properties(lens_sony_zv1 PROPERTIES LABELS slow)
else()
    message(STATUS "ZV-1 files not found in ${OTARU_TEST_ZV1_DIR}: test 'lens_sony_zv1' is NOT registered")
endif()
# gui_lens_jump_* (plan 22d, owner 2026-12-15): how far the first picture of a photo stands from its film render on the real window
# (app/selftest_lensjump.cpp); a Sony is gated (p95 <= 0.10 %, p99 <= 0.20 % of the half-diagonal, n >= 40), other makes printed; and no
# Preview frame on a step to a held neighbour (F3). cc0: the CC0 Sony A7 IV, Olympus, Panasonic, Fujifilm. japan, kyoto: the owner's FX3
# photos (FE 24-70mm F2.8 GM II, 0x7036 = 0), 12 evenly spaced copies of each trip's folder (the owner's words of 2026-12-15: copied to the
# development path for tests; private: never committed or sent, numbers only).
set(OTARU_TEST_FX3_SAMPLES_DIR "C:/tmp/otaru-fx3-samples" CACHE PATH "owner's FX3 RAW copies, japan/ and kyoto/ (private)")
set(lens_jump_cc0)
foreach(f Sony_ILCE-7M4_14bit_32.ARW Olympus_E-M1MarkIII_16bit_43.ORF Panasonic_DC-S5_32.RW2 Fujifilm_X-T5_14bit_14bit_compressed_32.RAF)
    if(EXISTS "${OTARU_TEST_SAMPLES_DIR}/${f}")
        list(APPEND lens_jump_cc0 "${OTARU_TEST_SAMPLES_DIR}/${f}")
    endif()
endforeach()
file(GLOB lens_jump_japan "${OTARU_TEST_FX3_SAMPLES_DIR}/japan/*.ARW")
file(GLOB lens_jump_kyoto "${OTARU_TEST_FX3_SAMPLES_DIR}/kyoto/*.ARW")
list(SORT lens_jump_japan)
list(SORT lens_jump_kyoto)
# hk: two of the 12 Hong Kong copies (FX3), another lens (FE 70-200mm F2.8 GM OSS II) at 70 and 200 mm
set(lens_jump_hk)
foreach(f _DSC0606.ARW _DSC1410.ARW)
    if(EXISTS "${OTARU_TEST_FX3_SAMPLES_DIR}/hk/${f}")
        list(APPEND lens_jump_hk "${OTARU_TEST_FX3_SAMPLES_DIR}/hk/${f}")
    endif()
endforeach()
# a7m4: three of the owner's 12 A7 IV copies with the same FE 24-70mm F2.8 GM II (0x7036 = 0) at 24, 35 and 70 mm
set(lens_jump_a7m4)
foreach(f DSC05102.ARW DSC05196.ARW DSC05271.ARW)
    if(EXISTS "${OTARU_TEST_FX3_SAMPLES_DIR}/a7m4/${f}")
        list(APPEND lens_jump_a7m4 "${OTARU_TEST_FX3_SAMPLES_DIR}/a7m4/${f}")
    endif()
endforeach()
# lens_jump_units (plan 22d; CPU, no files): F1's place and margins over every flip, F2's rule and its picture bit for bit
otaru_test(lens_jump_units test_lens_jump.cpp)
target_link_libraries(test_lens_jump_units PRIVATE otaru_app_core otaru_raw)
otaru_qt_executable(test_lens_jump_units)
# bkk_lx100: three of the owner's 12 LX100 copies (Bangkok): two at 22.7 mm with the in-file profile (plan 20b), one at 10.9 mm without
set(lens_jump_bkk_lx100)
foreach(f _1310300.RW2 P1320287.RW2 _1310192.RW2)
    if(EXISTS "${OTARU_TEST_FX3_SAMPLES_DIR}/bkk-lx100/${f}")
        list(APPEND lens_jump_bkk_lx100 "${OTARU_TEST_FX3_SAMPLES_DIR}/bkk-lx100/${f}")
    endif()
endforeach()
foreach(set cc0 japan kyoto hk a7m4 bkk_lx100)
    list(LENGTH lens_jump_${set} n)
    if(n GREATER_EQUAL 2)
        add_test(NAME gui_lens_jump_${set} COMMAND otaru --selftest-lensjump ${lens_jump_${set}}
                 --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_lens_jump_${set}.otaru)
        set_tests_properties(gui_lens_jump_${set} PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 600)
    else()
        message(STATUS "lens-jump photos (${set}) not found: test 'gui_lens_jump_${set}' is NOT registered")
    endif()
endforeach()
# nz_zv1: four of the owner's 12 ZV-1 copies (New Zealand), --measure: printed only (the ZV-1 profile residual is a follow-up)
set(lens_jump_nz_zv1)
foreach(f _DSC2245.ARW _DSC2253.ARW _DSC2260.ARW _DSC2268.ARW)
    if(EXISTS "${OTARU_TEST_FX3_SAMPLES_DIR}/nz-zv1/${f}")
        list(APPEND lens_jump_nz_zv1 "${OTARU_TEST_FX3_SAMPLES_DIR}/nz-zv1/${f}")
    endif()
endforeach()
if(lens_jump_nz_zv1)
    add_test(NAME gui_lens_jump_nz_zv1 COMMAND otaru --selftest-lensjump ${lens_jump_nz_zv1} --measure
             --data-dir ${CMAKE_CURRENT_BINARY_DIR}/gui_lens_jump_nz_zv1.otaru)
    set_tests_properties(gui_lens_jump_nz_zv1 PROPERTIES LABELS gui RUN_SERIAL TRUE TIMEOUT 600)
endif()

# negs_presets (plan 15d task 2, P15d-R7, R8, R13; CPU): the grain and DIR coupler rows of the new films against data/negs/presets/*.toml, the
# neutral print filters (spektrafilm's file first, negs' for the pairs it lacks), every new stock through digest and the precompute stages.
otaru_test(negs_presets test_negs_presets.cpp)
target_link_libraries(test_negs_presets PRIVATE otaru_engine)
target_include_directories(test_negs_presets PRIVATE ${CMAKE_SOURCE_DIR}/third_party)
add_dependencies(test_negs_presets otaru_data)

# negs_ramp (plan 15d task 2, P15d-R13; GPU, LABELS slow): a grey ramp through every new negs stock: finite, inside [0, 1], the luma does
# not fall (a fold); the B&W paper neutral on a B&W film. A failing stock is reported, the threshold is not loosened.
otaru_test(negs_ramp test_negs_ramp.cpp)
target_link_libraries(test_negs_ramp PRIVATE otaru_engine)
add_dependencies(test_negs_ramp otaru_data)
set_tests_properties(negs_ramp PROPERTIES LABELS slow RUN_SERIAL TRUE TIMEOUT 900)

# otaru_films (GPU, LABELS slow): the films made with tools/films (data/otaru): listed, monotone, print filters, a neutral grey ramp.
otaru_test(otaru_films test_otaru_films.cpp)
target_link_libraries(test_otaru_films PRIVATE otaru_engine)
add_dependencies(test_otaru_films otaru_data)
set_tests_properties(otaru_films PROPERTIES LABELS slow RUN_SERIAL TRUE TIMEOUT 600)

# A Mac's drags (M3 Pro, 2027-01-01): ms of a frame's median, about 1.2 times what was measured; the limits above are the RTX 3080 Ti's
if(APPLE)
    # The rows of gui_drag_cc0_, then the others: 100 % (33 MP), masks (with 8 of them only the first frame is slow), the Nikon
    foreach(row bw:90 crop:75 defringe:155 defringe_all:185 dehaze:155 edit_clarity:45 edit_clarity_exposure:95 exposure:85 guide:200 lens_crop:120
                lens_distortion:185 lens_manual_distortion:185 lens_manual_vignetting:185 nr:180 overlays:100 overlays_open:85 overlays_open_info:85
                scene_cal:150 scene_curve:150 scene_exposure:85 scene_nr:205 scene_wb:175 sharpen:160 sharpen_all:185 sharpen_all_wb:185
                sharpen_exposure:85 sharpen_wb:160 transform_crop:115 transform_vertical:195 wb:150
                gui_drag_100_exposure:530 gui_drag_100_halation:980 gui_drag_100_mist:1830
                gui_drag_mask_brush8:150 gui_drag_mask_brush8_two:150 gui_drag_mask_linear8:150 gui_drag_mask_linear8_two:150
                gui_drag_mask_slider8:150 gui_drag_mask_slider8_two:150 gui_drag_mask_moire:180 gui_drag_mask_moire_two:540
                gui_drag_n_lens_manual_distortion:185 gui_drag_n_transform_vertical:185)
        string(REPLACE ":" ";" row ${row})
        list(GET row 0 name)
        list(GET row 1 ms)
        if(NOT name MATCHES "^gui_")
            set(name gui_drag_cc0_${name})
        endif()
        if(TEST ${name})
            set_property(TEST ${name} APPEND PROPERTY ENVIRONMENT OTARU_FRAME_LIMIT=${ms})
        endif()
    endforeach()
endif()
