# One-off fitting aid for engine/neutral_curve.hpp (film None tone curve); built, never installed.
add_executable(fit_neutral_curve fit_neutral_curve.cpp)
target_link_libraries(fit_neutral_curve PRIVATE otaru_app_core otaru_raw otaru_export)
otaru_warnings(fit_neutral_curve)
otaru_qt_executable(fit_neutral_curve)
add_dependencies(fit_neutral_curve otaru_data)

# One-off refit of Multigrade IV RC's grade table (plan 13b, P13b-R8; GPU); built, never installed.
add_executable(fit_paper_grades fit_paper_grades.cpp)
target_link_libraries(fit_paper_grades PRIVATE otaru_engine)
target_include_directories(fit_paper_grades PRIVATE ${CMAKE_SOURCE_DIR}/third_party)
otaru_warnings(fit_paper_grades)
add_dependencies(fit_paper_grades otaru_data)
