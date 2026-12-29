cmake_minimum_required(VERSION 3.25)
project(OTARU VERSION 0.1.1 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

# No MinGW runtime DLLs next to the executables.
add_link_options(-static)

find_package(Vulkan 1.3 REQUIRED COMPONENTS glslc)
include(cmake/Shaders.cmake)
include(cmake/LibRaw.cmake)
include(cmake/Jxl.cmake)
include(cmake/Qt.cmake)

set(OTARU_TEST_RAW_DIR "" CACHE PATH "Folder with test ARW files (read-only)")
# plan 17b (owner 2026-12-06): the spektrafilm reference renders of the full-frame tests are a dataset kept outside the build tree
# (<dir>/<test name>/ref.npy, ref.log, ref.key, settings.json); the normal suites only compare against it (tests/oracle_ref_key.cmake)
set(OTARU_ORACLE_REF_DIR "C:/tmp/otaru-oracle-refs" CACHE PATH "Dataset of the spektrafilm reference renders (made by tools/oracle/make-refs.sh)")
set(OTARU_TEST_SAMPLES_DIR "C:/tmp/otaru-raw-samples" CACHE PATH "CC0 RAW samples of many brands (raw.pixls.us, read-only)")
set(OTARU_TEST_FUJI_DIR "C:/tmp/otaru-fuji-samples" CACHE PATH "Seven public CC0 Fujifilm RAFs (raw.pixls.us, read-only, tests only)")
# plan 17 task 3 (P17-R15): public JPEG, TIFF and HEIC samples (S1..S4, manifest.json), tests only, never in the repo
set(OTARU_TEST_IMAGE_SAMPLES_DIR "C:/tmp/otaru-image-samples" CACHE PATH "Public image samples (JPEG, TIFF, HEIC), read-only")
# plan 9 task 10 (owner 2026-11-19): the owner's photos on an external USB HDD, read-only, for the HDD vs SSD comparison
set(OTARU_TEST_HK_DIR "" CACHE PATH "Owner's photos on an external HDD (read-only)")

function(otaru_warnings target)
    target_compile_options(${target} PRIVATE -Wall -Wextra)
endfunction()

add_custom_target(otaru_data ALL
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            ${CMAKE_SOURCE_DIR}/data ${CMAKE_BINARY_DIR}/bin/data)

add_subdirectory(engine)
add_subdirectory(raw)
add_subdirectory(export)
add_subdirectory(display)
add_subdirectory(cli)
add_subdirectory(app)
add_subdirectory(convert)
add_subdirectory(mcp)
add_subdirectory(tools)
enable_testing()
add_subdirectory(tests)
