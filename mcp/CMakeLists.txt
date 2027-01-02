# Plan 33: otaru-mcp.exe, OTARU for AI programs (Model Context Protocol, stdin and stdout). A console program that shows no window (its render thread's
# is never shown); otaru.exe never links it. OBJECT, not STATIC: render_thread.cpp and platform_win.cpp need otaru_app_core, whose batch_run.cpp needs
# platform_win.cpp, which no order of static libraries gives.
if(APPLE)
    set(mcp_system system_mac.mm)
else()
    set(mcp_system system_win.cpp)
endif()
add_library(otaru_mcp_core OBJECT protocol.cpp tools.cpp library_view.cpp render.cpp app_client.cpp ${mcp_system} ${CMAKE_SOURCE_DIR}/app/render_thread.cpp
            ${OTARU_PLATFORM} ${CMAKE_SOURCE_DIR}/app/pipe_peer.cpp ${CMAKE_SOURCE_DIR}/app/pipe_peer_${OTARU_OS}.cpp)
target_include_directories(otaru_mcp_core PUBLIC ${CMAKE_SOURCE_DIR}/third_party)   # nlohmann
target_compile_definitions(otaru_mcp_core PRIVATE "OTARU_VERSION=\"${PROJECT_VERSION}\"")
target_link_libraries(otaru_mcp_core PUBLIC otaru_app_core otaru_display otaru_engine otaru_raw otaru_export Qt6::Network ${OTARU_PLATFORM_LIBS})
otaru_warnings(otaru_mcp_core)

if(WIN32)
    set(otaru_mcp_rc_object ${CMAKE_CURRENT_BINARY_DIR}/mcp_rc.o)
    add_custom_command(OUTPUT ${otaru_mcp_rc_object}
        COMMAND ${OTARU_WINDRES} ${OTARU_RC_VERSION} -O coff -i mcp.rc -o ${otaru_mcp_rc_object}
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
        DEPENDS mcp.rc ${CMAKE_SOURCE_DIR}/app/otaru.ico ${CMAKE_SOURCE_DIR}/app/version.rci)
endif()
add_executable(otaru-mcp main.cpp ${otaru_mcp_rc_object})
otaru_qt_executable(otaru-mcp)
target_link_libraries(otaru-mcp PRIVATE otaru_mcp_core)
otaru_warnings(otaru-mcp)
add_dependencies(otaru-mcp otaru_data)   # the films and papers
