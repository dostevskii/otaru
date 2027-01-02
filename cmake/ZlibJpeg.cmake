# zlib 1.4 and libjpeg-turbo 3.2.2 for LibRaw (plan 17 task 1, P17-R11): deflate DNGs (USE_ZLIB), lossy-JPEG DNGs and Kodak JPEG
# RAWs (USE_JPEG). Sources come from tools/fetch-deps.ps1; both are built here, from source, by this project's CMake.
set(ZLIB_DIR ${CMAKE_SOURCE_DIR}/third_party/zlib-1.4)
set(LIBJPEG_DIR ${CMAKE_SOURCE_DIR}/third_party/libjpeg-turbo-3.2.2)
if(NOT EXISTS ${ZLIB_DIR}/zlib.h OR NOT EXISTS ${LIBJPEG_DIR}/CMakeLists.txt)
  message(FATAL_ERROR "zlib 1.4 or libjpeg-turbo 3.2.2 not found: run tools/fetch-deps.ps1")
endif()

# zlib: its own .c files, not its CMake.
file(GLOB ZLIB_SOURCES ${ZLIB_DIR}/*.c)
add_library(otaru_zlib STATIC ${ZLIB_SOURCES})
target_include_directories(otaru_zlib PUBLIC ${ZLIB_DIR})
target_compile_options(otaru_zlib PRIVATE -w)
if(APPLE)
    target_compile_definitions(otaru_zlib PRIVATE HAVE_UNISTD_H)   # what its configure script finds out
endif()

# libjpeg-turbo: its CMake refuses add_subdirectory() (CMakeLists.txt:69), so it is built by ExternalProject_Add with the same
# compilers into the build tree. No SIMD: it only serves lossy DNGs, speed does not matter, and the result must be the same on
# every machine. Always Release.
include(ExternalProject)
set(LIBJPEG_PREFIX ${CMAKE_BINARY_DIR}/libjpeg-turbo)
set(LIBJPEG_LIB ${LIBJPEG_PREFIX}/lib/libjpeg.a)
file(MAKE_DIRECTORY ${LIBJPEG_PREFIX}/include)   # an imported target's include directory must exist when CMake generates
ExternalProject_Add(otaru_jpeg_build
  SOURCE_DIR ${LIBJPEG_DIR}
  BINARY_DIR ${CMAKE_BINARY_DIR}/libjpeg-turbo-build
  INSTALL_DIR ${LIBJPEG_PREFIX}
  CMAKE_GENERATOR ${CMAKE_GENERATOR}
  CMAKE_ARGS
    -DCMAKE_BUILD_TYPE=Release
    -DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}
    -DCMAKE_MAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}
    -DCMAKE_INSTALL_PREFIX=${LIBJPEG_PREFIX}
    -DCMAKE_INSTALL_LIBDIR=lib
    -DENABLE_SHARED=OFF
    -DENABLE_STATIC=ON
    -DWITH_TURBOJPEG=OFF
    -DWITH_SIMD=OFF
    -DWITH_TOOLS=OFF
    -DWITH_TESTS=OFF
  BUILD_BYPRODUCTS ${LIBJPEG_LIB})
add_library(otaru_jpeg STATIC IMPORTED)
set_target_properties(otaru_jpeg PROPERTIES IMPORTED_LOCATION ${LIBJPEG_LIB}
  INTERFACE_INCLUDE_DIRECTORIES ${LIBJPEG_PREFIX}/include)
add_dependencies(otaru_jpeg otaru_jpeg_build)
