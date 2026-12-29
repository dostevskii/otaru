add_library(otaru_cli_core STATIC cli.cpp)
target_include_directories(otaru_cli_core PUBLIC ${CMAKE_SOURCE_DIR})
target_link_libraries(otaru_cli_core PUBLIC otaru_engine otaru_raw otaru_export psapi)
otaru_warnings(otaru_cli_core)
target_compile_definitions(otaru_cli_core PRIVATE "OTARU_VERSION=\"${PROJECT_VERSION}\"")   # the .cube comment (lut)

add_executable(otaru-cli main.cpp)
target_link_libraries(otaru-cli PRIVATE otaru_cli_core shell32)
otaru_warnings(otaru-cli)
