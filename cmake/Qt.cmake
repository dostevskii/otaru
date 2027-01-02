# Qt 6 (Core, Gui, Widgets): CMAKE_PREFIX_PATH comes from the preset (P7-R6). Release-only Qt, also used by Debug builds.
# Sql with its SQLite plugin is the catalog converter's only (plan 32, Q2): otaru.exe and otaru_app_core do not link it.
# Network is for QLocalServer and QLocalSocket alone, the named pipe between otaru.exe and otaru-mcp.exe (plan 33): nothing here opens a network connection.
find_package(Qt6 6.11.3 REQUIRED COMPONENTS Core Gui Widgets Sql Network)
message(STATUS "Qt ${Qt6_VERSION} found: ${Qt6_DIR}")

set(otaru_dlls)
set(otaru_plugin_cmds)
if(WIN32)
# The runtime DLLs sit beside the executables, so tests and the app run without PATH.
get_filename_component(OTARU_COMPILER_BIN ${CMAKE_CXX_COMPILER} DIRECTORY)
set(otaru_dlls $<TARGET_FILE:Qt6::Core> $<TARGET_FILE:Qt6::Gui> $<TARGET_FILE:Qt6::Widgets> $<TARGET_FILE:Qt6::Sql> $<TARGET_FILE:Qt6::Network>)
foreach(name libstdc++-6.dll libgcc_s_seh-1.dll libwinpthread-1.dll libgomp-1.dll libdl.dll)
    list(APPEND otaru_dlls ${OTARU_COMPILER_BIN}/${name})
endforeach()
set(otaru_plugin_cmds
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/bin/platforms
    COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:Qt6::QWindowsIntegrationPlugin>
            ${CMAKE_BINARY_DIR}/bin/platforms/$<TARGET_FILE_NAME:Qt6::QWindowsIntegrationPlugin>
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/bin/sqldrivers
    COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:Qt6::QSQLiteDriverPlugin>
            ${CMAKE_BINARY_DIR}/bin/sqldrivers/$<TARGET_FILE_NAME:Qt6::QSQLiteDriverPlugin>)
endif()   # a Mac's build finds Qt by its run path; the application bundle gets its own copies (plan 39 step 7)
set(otaru_copy_cmds)
foreach(f IN LISTS otaru_dlls)
    list(APPEND otaru_copy_cmds COMMAND ${CMAKE_COMMAND} -E copy_if_different ${f} ${CMAKE_BINARY_DIR}/bin)
endforeach()
# The UI fonts (owner decisions 2026-11-15), SIL OFL 1.1, unmodified. Pretendard 1.3.9 is inside otaru.exe (Qt
# resources, app/CMakeLists.txt); its licence travels beside it. Inter 4.1 (Latin when Pretendard is missing) and
# Pretendard JP 1.3.9 (Japanese and hanja, owner 2026-12-30; Hangul when Pretendard is missing) are loose files, each set with its licence in bin/fonts/<set>/
# (app/style.cpp registers them all at startup). Martian Mono Regular (the info overlay's, 2026-11-17) is inside
# otaru.exe as Pretendard is; its licence travels beside it.
set(otaru_fonts pretendard/LICENSE.txt inter/Inter-Regular.otf inter/Inter-Medium.otf inter/Inter-SemiBold.otf
    inter/LICENSE.txt pretendard-jp/PretendardJP-Regular.ttf pretendard-jp/PretendardJP-Medium.ttf
    pretendard-jp/PretendardJP-SemiBold.ttf pretendard-jp/LICENSE.txt martian-mono/LICENSE.txt)
foreach(f IN LISTS otaru_fonts)
    list(APPEND otaru_copy_cmds COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_SOURCE_DIR}/third_party/${f}
         ${CMAKE_BINARY_DIR}/bin/fonts/${f})
endforeach()
add_custom_target(otaru_qt_runtime ALL
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/bin/fonts/pretendard
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/bin/fonts/inter
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/bin/fonts/pretendard-jp
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/bin/fonts/martian-mono
    ${otaru_plugin_cmds}
    ${otaru_copy_cmds})

# An executable that links Qt: drops the directory's -static (one GCC runtime per process, P7-R6). Call it before any
# target_link_options on the target.
function(otaru_qt_executable target)
    set_property(TARGET ${target} PROPERTY LINK_OPTIONS "")
    add_dependencies(${target} otaru_qt_runtime)
endfunction()
