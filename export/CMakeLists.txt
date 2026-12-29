add_library(otaru_export STATIC png.cpp image_writer.cpp icc.cpp xmp.cpp)
target_include_directories(otaru_export PUBLIC ${CMAKE_SOURCE_DIR})
target_link_libraries(otaru_export PUBLIC otaru_engine)   # icc.cpp uses colormath; raw/raw_decode.hpp is header-only
target_link_libraries(otaru_export PRIVATE ole32 oleaut32 windowscodecs uuid)
otaru_warnings(otaru_export)
