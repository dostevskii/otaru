cmake_minimum_required(VERSION 3.25)
# The version, only here (owner 2027-01-01): every build given to a person has a new one. Only corrections: the last number; something new: the
# middle one, the last 0. The change log has the same number.
project(OTARU VERSION 0.7.1 LANGUAGES C CXX)
set(OTARU_SHOWN_VERSION "${PROJECT_VERSION}")   # About; between releases "${PROJECT_VERSION} beta"
set(OTARU_RC_VERSION -DOTARU_V1=${PROJECT_VERSION_MAJOR} -DOTARU_V2=${PROJECT_VERSION_MINOR} -DOTARU_V3=${PROJECT_VERSION_PATCH})   # app/version.rci

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

# What differs between the systems is in files of its own: name_win.cpp, name_mac.cpp (plan 39)
if(APPLE)
    set(OTARU_OS mac)
    add_compile_options(-Wno-unused-private-field -ffp-contract=off)   # no fused multiply-add: the rounding of the Windows build
else()
    set(OTARU_OS win)
    # No MinGW runtime DLLs next to the executables.
    add_link_options(-static)
endif()

find_package(Vulkan 1.3 REQUIRED COMPONENTS glslc)
include(cmake/Shaders.cmake)
include(cmake/LibRaw.cmake)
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

# The app's platform code (app/platform.hpp) and what it links: compiled into each program that uses it
if(WIN32)
    set(OTARU_PLATFORM ${CMAKE_SOURCE_DIR}/app/platform_win.cpp)
    set(OTARU_PLATFORM_LIBS dwmapi windowscodecs ole32 shell32 uuid)
else()
    enable_language(OBJCXX)
    set(CMAKE_OBJCXX_FLAGS "${CMAKE_OBJCXX_FLAGS} -fobjc-arc")
    set(OTARU_PLATFORM ${CMAKE_SOURCE_DIR}/app/platform_mac.mm)
    set(OTARU_PLATFORM_LIBS "-framework AppKit" "-framework QuartzCore")
endif()

add_subdirectory(engine)
add_subdirectory(raw)
add_subdirectory(export)
add_subdirectory(cli)
add_subdirectory(display)
add_subdirectory(app)
add_subdirectory(convert)
add_subdirectory(mcp)
if(WIN32)
    add_subdirectory(tools)
endif()
enable_testing()
add_subdirectory(tests)
if(APPLE)
    add_subdirectory(tests/mac)
endif()
