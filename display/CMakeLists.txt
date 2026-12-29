add_library(otaru_display STATIC display_color.cpp canvas.cpp presenter.cpp scopes.cpp)
target_include_directories(otaru_display PUBLIC ${CMAKE_SOURCE_DIR})
target_compile_definitions(otaru_display PUBLIC VK_USE_PLATFORM_WIN32_KHR _WIN32_WINNT=0x0A00 WINVER=0x0A00 NTDDI_VERSION=0x0A00000F)
target_link_libraries(otaru_display PUBLIC mscms gdi32 user32)
otaru_warnings(otaru_display)
target_link_libraries(otaru_display PUBLIC otaru_engine)
otaru_add_shaders(otaru_display ${CMAKE_CURRENT_SOURCE_DIR}/shaders/canvas.comp
                  ${CMAKE_CURRENT_SOURCE_DIR}/shaders/scopes.comp)
