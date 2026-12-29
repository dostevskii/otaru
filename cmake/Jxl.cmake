# libjxl 0.13.0 with highway, brotli and skcms (plan 22c, P22c-R5): the Standard Preview store's lossless JPEG XL
# (app/standard_store.cpp). Sources come from tools/fetch-deps.ps1 (git-ignored, SHA-256 checked). libjxl's CMake sets its own
# C++ standard and link flags, so it is built by ExternalProject_Add with the same compilers into the build tree, static, no
# tools, tests, examples or other codecs (libjxl 0.13.0 has no JPEGXL_ENABLE_JPEGLI any more). Always Release.
# -Wa,-muse-unaligned-vector-move: MinGW GCC does not keep the Win64 stack 32-byte aligned, yet spills AVX registers with aligned
# moves (GCC bug 54412); highway's AVX2 code would then crash at random. The assembler turns those moves into unaligned ones.
set(JXL_DIR ${CMAKE_SOURCE_DIR}/third_party/libjxl-0.13.0)
if(NOT EXISTS ${JXL_DIR}/CMakeLists.txt OR NOT EXISTS ${JXL_DIR}/third_party/highway/CMakeLists.txt
   OR NOT EXISTS ${JXL_DIR}/third_party/brotli/c/include/brotli/decode.h OR NOT EXISTS ${JXL_DIR}/third_party/skcms/skcms.h)
  message(FATAL_ERROR "libjxl 0.13.0 (with highway, brotli, skcms) not found: run tools/fetch-deps.ps1")
endif()
include(ExternalProject)
set(JXL_PREFIX ${CMAKE_BINARY_DIR}/libjxl)
set(JXL_LIBS jxl jxl_threads jxl_cms hwy brotlienc brotlidec brotlicommon)
set(JXL_LIB_FILES)
foreach(l ${JXL_LIBS})
  list(APPEND JXL_LIB_FILES ${JXL_PREFIX}/lib/lib${l}.a)
endforeach()
file(MAKE_DIRECTORY ${JXL_PREFIX}/include)   # an imported target's include directory must exist when CMake generates
ExternalProject_Add(otaru_jxl_build
  SOURCE_DIR ${JXL_DIR}
  BINARY_DIR ${CMAKE_BINARY_DIR}/libjxl-build
  INSTALL_DIR ${JXL_PREFIX}
  CMAKE_GENERATOR ${CMAKE_GENERATOR}
  CMAKE_ARGS
    -DCMAKE_BUILD_TYPE=Release
    -DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}
    -DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}
    -DCMAKE_MAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}
    -DCMAKE_INSTALL_PREFIX=${JXL_PREFIX}
    -DCMAKE_INSTALL_LIBDIR=lib
    "-DCMAKE_C_FLAGS=-Wa,-muse-unaligned-vector-move"
    "-DCMAKE_CXX_FLAGS=-Wa,-muse-unaligned-vector-move"
    -DBUILD_SHARED_LIBS=OFF
    -DBUILD_TESTING=OFF
    -DJPEGXL_ENABLE_TOOLS=OFF
    -DJPEGXL_ENABLE_BENCHMARK=OFF
    -DJPEGXL_ENABLE_EXAMPLES=OFF
    -DJPEGXL_ENABLE_JNI=OFF
    -DJPEGXL_ENABLE_SJPEG=OFF
    -DJPEGXL_ENABLE_OPENEXR=OFF
    -DJPEGXL_ENABLE_MANPAGES=OFF
    -DJPEGXL_ENABLE_DOXYGEN=OFF
    -DJPEGXL_ENABLE_TRANSCODE_JPEG=OFF
    -DJPEGXL_ENABLE_BOXES=OFF
    -DJPEGXL_BUNDLE_LIBPNG=OFF
    -DCMAKE_DISABLE_FIND_PACKAGE_PNG=ON
  BUILD_BYPRODUCTS ${JXL_LIB_FILES})
add_library(otaru_jxl INTERFACE)
target_include_directories(otaru_jxl INTERFACE ${JXL_PREFIX}/include)
target_compile_definitions(otaru_jxl INTERFACE JXL_STATIC_DEFINE JXL_THREADS_STATIC_DEFINE JXL_CMS_STATIC_DEFINE)
target_link_libraries(otaru_jxl INTERFACE ${JXL_LIB_FILES})
add_dependencies(otaru_jxl otaru_jxl_build)
