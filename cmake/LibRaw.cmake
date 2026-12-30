set(LIBRAW_DIR ${CMAKE_SOURCE_DIR}/third_party/LibRaw-a8f6488f)   # the development version a8f6488f of 2026-12-24 (owner 2026-12-28)
if(NOT EXISTS ${LIBRAW_DIR}/libraw/libraw.h)
  message(FATAL_ERROR "LibRaw a8f6488f not found: run tools/fetch-deps.ps1")
endif()
file(GLOB LIBRAW_SOURCES ${LIBRAW_DIR}/src/*.cpp ${LIBRAW_DIR}/src/*/*.cpp)
# OTARU's modified xtrans_demosaic.cpp (plan 17 task 4c, owner 2026-12-05; NOTICE): the X-Trans demosaic in a fixed tile order,
# the same bits on every thread count. It replaces LibRaw's file of the same name.
list(REMOVE_ITEM LIBRAW_SOURCES ${LIBRAW_DIR}/src/demosaic/xtrans_demosaic.cpp)
list(APPEND LIBRAW_SOURCES ${CMAKE_SOURCE_DIR}/third_party/libraw-otaru/xtrans_demosaic.cpp)
# OTARU's modified raw2image.cpp (plan 17d task 5; NOTICE): copy_bayer (Bayer and X-Trans) gives the raw rows of one
# image row to one thread, so the half-size X-Trans decode gives the same bits on every thread count. LibRaw's copy_fuji_uncropped
# (the SuperCCD path of old Fujifilm S-series cameras) has the same last-writer race with half_size and is NOT fixed. It replaces LibRaw's file of the same name.
list(REMOVE_ITEM LIBRAW_SOURCES ${LIBRAW_DIR}/src/preprocessing/raw2image.cpp)
list(APPEND LIBRAW_SOURCES ${CMAKE_SOURCE_DIR}/third_party/libraw-otaru/raw2image.cpp)
# OTARU's modified crx.cpp: one more check for damaged CR3 files (NOTICE).
list(REMOVE_ITEM LIBRAW_SOURCES ${LIBRAW_DIR}/src/decoders/crx.cpp)
list(APPEND LIBRAW_SOURCES ${CMAKE_SOURCE_DIR}/third_party/libraw-otaru/crx.cpp)
# OTARU's modified postprocessing_utils.cpp and mem_image.cpp (plan 37 task 2; NOTICE): the colour scaling, the colour conversion and
# the copy of the result run on every thread, with the same bits.
list(REMOVE_ITEM LIBRAW_SOURCES ${LIBRAW_DIR}/src/postprocessing/postprocessing_utils.cpp ${LIBRAW_DIR}/src/postprocessing/mem_image.cpp)
list(APPEND LIBRAW_SOURCES ${CMAKE_SOURCE_DIR}/third_party/libraw-otaru/postprocessing_utils.cpp ${CMAKE_SOURCE_DIR}/third_party/libraw-otaru/mem_image.cpp)
include(${CMAKE_SOURCE_DIR}/cmake/ZlibJpeg.cmake)
add_library(libraw STATIC ${LIBRAW_SOURCES})
target_include_directories(libraw PUBLIC ${LIBRAW_DIR})
# LIBRAW_FORCE_OPENMP changes libraw_types.h, so it is PUBLIC; gomp comes with it.
target_compile_definitions(libraw PUBLIC LIBRAW_NODLL LIBRAW_FORCE_OPENMP)
target_compile_options(libraw PRIVATE -w -fopenmp)
# deflate and lossy-JPEG DNGs, Kodak JPEG RAWs (P17-R11); the RAWs that opened before decode the same bits (raw_decode_hashes)
target_compile_definitions(libraw PRIVATE USE_ZLIB USE_JPEG)
target_link_libraries(libraw PRIVATE otaru_zlib otaru_jpeg)
target_link_libraries(libraw PUBLIC ws2_32 gomp dl)
