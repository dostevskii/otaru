# Plan 32: the catalog converter. otaru.exe and otaru_app_core never link it. root_present (relink.cpp) and copy_verified bring the importer and the
# platform code: who links this brings app/platform_win.cpp, as the other users of relink.cpp do.
add_library(otaru_convert_core STATIC lrcat.cpp report.cpp resolve.cpp smart.cpp write_catalog.cpp xmp_read.cpp)
target_link_libraries(otaru_convert_core PUBLIC otaru_app_core Qt6::Sql PRIVATE otaru_zlib)   # zlib: the catalog's XMP, inflated into a bounded buffer
otaru_warnings(otaru_convert_core)

# otaru-convert.exe: the window, with the app's own style and widgets.
if(WIN32)
    set(otaru_convert_rc_object ${CMAKE_CURRENT_BINARY_DIR}/convert_rc.o)
    add_custom_command(OUTPUT ${otaru_convert_rc_object}
        COMMAND ${OTARU_WINDRES} ${OTARU_RC_VERSION} -O coff -i convert.rc -o ${otaru_convert_rc_object}
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
        DEPENDS convert.rc convert.manifest ${CMAKE_SOURCE_DIR}/app/otaru.ico ${CMAKE_SOURCE_DIR}/app/version.rci)
endif()
add_executable(otaru-convert WIN32 main.cpp convert_window.cpp ${CMAKE_SOURCE_DIR}/app/style.cpp ${CMAKE_SOURCE_DIR}/app/widgets.cpp
               ${OTARU_PLATFORM} ${otaru_convert_rc_object})
otaru_qt_executable(otaru-convert)
otaru_app_resources(otaru-convert)
target_link_libraries(otaru-convert PRIVATE otaru_convert_core otaru_app_core otaru_display otaru_engine otaru_raw otaru_export Qt6::Widgets
                      ${OTARU_PLATFORM_LIBS})
otaru_warnings(otaru-convert)
