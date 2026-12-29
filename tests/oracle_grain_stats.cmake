# cmake -DMODE=ref|compare -DPYTHON=... -DTOOLS=... -DOUTDIR=... -DCASE=... -DINPUT=flat:<ev>|<decode>.npy
#       [-DCROP=y,x -DRAW=<photo>.ARW -DCLI=...] [-DEXE=<test_grain_stats>] -P oracle_grain_stats.cmake
# Statistics parity of grain and glare noise (P4-R7, research D.5), one input:
#   MODE=ref (fixture): tools/oracle/grain_stats.py INPUT OUTDIR/ref.json --case CASE [--crop y x 512 512]: the noise-free
#     run, 8 library-path grain realizations and 8 glare-only runs of spektrafilm, and the case folder OUTDIR/case for the
#     OTARU render. A crop input is decoded first (`otaru-cli decode RAW INPUT`) unless INPUT exists. Cached: skipped while
#     ref.json, ref.log, case/ and ref.key (the case name, INPUT, CROP, the SHA256 of INPUT for a crop, of grain_stats.py,
#     oracle_common.py and requirements.lock, the case's resolved settings as canonical JSON, P4-C1, and the oracle's
#     spektrafilm commit and the SHA256 of its git status --porcelain, P10-R9) are current.
#   MODE=compare: EXE OUTDIR/case OUTDIR/ours renders the input with OTARU (nf, grain seeds 1 2, glare seeds 1 2), then
#     compare_grain_stats.py OUTDIR/ref.json OUTDIR/ours judges it against the P4-R7 criteria (report: OUTDIR/report.txt).
foreach(v MODE PYTHON TOOLS OUTDIR CASE INPUT)
    if(NOT DEFINED ${v})
        message(FATAL_ERROR "missing -D${v}")
    endif()
endforeach()

function(run_step what)
    execute_process(COMMAND ${ARGN} RESULT_VARIABLE rc)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "${what} failed (exit ${rc})")
    endif()
endfunction()

set(ref ${OUTDIR}/ref.json)
set(ref_log ${OUTDIR}/ref.log)
set(ref_key ${OUTDIR}/ref.key)

if(MODE STREQUAL "ref")
    set(key "case ${CASE}\ninput ${INPUT}")
    set(crop_args)
    if(DEFINED CROP)
        string(REPLACE "," ";" crop_l ${CROP})
        set(crop_args --crop ${crop_l} 512 512)
        string(APPEND key "\ncrop ${CROP}")
        if(NOT EXISTS ${INPUT})
            get_filename_component(decode_dir ${INPUT} DIRECTORY)
            file(MAKE_DIRECTORY ${decode_dir})
            run_step("otaru-cli decode" ${CLI} decode ${RAW} ${INPUT})
        endif()
        file(SHA256 ${INPUT} h)
        string(APPEND key "\ndecode ${h}")
    endif()
    foreach(f grain_stats.py oracle_common.py requirements.lock)
        file(SHA256 ${TOOLS}/${f} h)
        string(APPEND key "\n${f} ${h}")
    endforeach()
    execute_process(COMMAND ${PYTHON} -I -c   # inline: a single argument keeps its semicolons
        "import sys, json; sys.path.insert(0, sys.argv[1]); from oracle_common import load_cases; print(json.dumps(load_cases()[sys.argv[2]], sort_keys=True))"
        ${TOOLS} ${CASE} OUTPUT_VARIABLE case_settings RESULT_VARIABLE rc)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "resolving the settings of case ${CASE} failed (exit ${rc})")
    endif()
    string(APPEND key "\nsettings ${case_settings}")
    # P10-R9: the oracle's own commit (git rev-parse HEAD in the folder of the oracle Python's spektrafilm) and the
    # SHA256 of that worktree's `git status --porcelain` (uncommitted edits there), so a new oracle venv, checkout or
    # local edit never reuses an old reference.
    execute_process(COMMAND ${PYTHON} -I -c   # inline: a single argument keeps its semicolons
        "import hashlib, pathlib, subprocess, spektrafilm; d = str(pathlib.Path(spektrafilm.__file__).parent); g = lambda *a: subprocess.run(['git', '-C', d, *a], capture_output=True, text=True, check=True).stdout; print(g('rev-parse', 'HEAD').strip(), hashlib.sha256(g('status', '--porcelain').encode()).hexdigest())"
        OUTPUT_VARIABLE oracle_state OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE rc)
    if(NOT rc EQUAL 0 OR NOT oracle_state MATCHES "^([0-9a-f]+) ([0-9a-f]+)$")
        message(FATAL_ERROR "reading the oracle commit and status failed (exit ${rc}): ${oracle_state}")
    endif()
    string(APPEND key "\noracle ${CMAKE_MATCH_1}\noracle status ${CMAKE_MATCH_2}")
    if(EXISTS ${ref} AND EXISTS ${ref_log} AND EXISTS ${ref_key} AND EXISTS ${OUTDIR}/case/settings.json)
        file(READ ${ref_key} old_key)
        if(old_key STREQUAL key)
            file(READ ${ref_log} log)
            message(STATUS "cached reference ${ref}: ${log}")
            return()
        endif()
    endif()
    file(REMOVE_RECURSE ${OUTDIR}/case ${OUTDIR}/ours)
    file(REMOVE ${ref} ${ref_log} ${ref_key} ${OUTDIR}/report.txt)
    execute_process(COMMAND ${PYTHON} -I ${TOOLS}/grain_stats.py ${INPUT} ${ref} --case ${CASE} ${crop_args}
                    OUTPUT_VARIABLE log RESULT_VARIABLE rc)
    message(STATUS "${log}")
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "grain_stats.py failed (exit ${rc})")
    endif()
    file(WRITE ${ref_log} "${log}")
    file(WRITE ${ref_key} "${key}")
elseif(MODE STREQUAL "compare")
    if(NOT DEFINED EXE)
        message(FATAL_ERROR "missing -DEXE")
    endif()
    file(REMOVE_RECURSE ${OUTDIR}/ours)
    run_step("test_grain_stats" ${EXE} ${OUTDIR}/case ${OUTDIR}/ours)
    run_step("compare_grain_stats.py" ${PYTHON} -I ${TOOLS}/compare_grain_stats.py ${ref} ${OUTDIR}/ours
             --report ${OUTDIR}/report.txt)
else()
    message(FATAL_ERROR "MODE must be ref or compare, got ${MODE}")
endif()
