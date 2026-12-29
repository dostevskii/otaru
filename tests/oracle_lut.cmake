# cmake -DMODE=ref|compare -DPYTHON=... -DTOOLS=... -DCLI=... -DOUTDIR=... -DCASE=... -DMEAN_DE=... -DP99_DE=...
#       -P oracle_lut.cmake
# The .cube LUT against spektrafilm_lut_creator (plan 15 task 2, P15-R11):
#   MODE=ref (fixture): render_reference_lut.py OUTDIR --case CASE (OUTDIR/ref.npy, settings.json, lut.json), its
#     output kept in OUTDIR/ref.log. Cached while ref.npy, ref.log, ref.key, settings.json and lut.json exist and the key
#     (the case name, the SHA256 of render_reference_lut.py, oracle_common.py, cases.json and requirements.lock, the
#     oracle's spektrafilm commit and the SHA256 of its git status --porcelain, as oracle_fullframe.cmake) is current.
#   MODE=compare: `otaru-cli lut OUTDIR/ours.cube --settings OUTDIR/settings.json` with lut.json's size, spaces and ev
#     (output gamut oklch, the default), then compare_lut.py ours.cube ref.npy: dE2000 mean <= MEAN_DE, p99 <= P99_DE.
foreach(v MODE PYTHON TOOLS CLI OUTDIR CASE MEAN_DE P99_DE)
    if(NOT DEFINED ${v})
        message(FATAL_ERROR "missing -D${v}")
    endif()
endforeach()

set(ref ${OUTDIR}/ref.npy)
set(ref_log ${OUTDIR}/ref.log)
set(ref_key ${OUTDIR}/ref.key)

if(MODE STREQUAL "ref")
    set(key "case ${CASE}")
    foreach(f render_reference_lut.py oracle_common.py cases.json requirements.lock)
        file(SHA256 ${TOOLS}/${f} h)
        string(APPEND key "\n${f} ${h}")
    endforeach()
    execute_process(COMMAND ${PYTHON} -I -c   # inline: a single argument keeps its semicolons
        "import hashlib, pathlib, subprocess, spektrafilm; d = str(pathlib.Path(spektrafilm.__file__).parent); g = lambda *a: subprocess.run(['git', '-C', d, *a], capture_output=True, text=True, check=True).stdout; print(g('rev-parse', 'HEAD').strip(), hashlib.sha256(g('status', '--porcelain').encode()).hexdigest())"
        OUTPUT_VARIABLE oracle_state OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE rc)
    if(NOT rc EQUAL 0 OR NOT oracle_state MATCHES "^([0-9a-f]+) ([0-9a-f]+)$")
        message(FATAL_ERROR "reading the oracle commit and status failed (exit ${rc}): ${oracle_state}")
    endif()
    string(APPEND key "\noracle ${CMAKE_MATCH_1}\noracle status ${CMAKE_MATCH_2}")
    if(EXISTS ${ref} AND EXISTS ${ref_log} AND EXISTS ${ref_key} AND EXISTS ${OUTDIR}/settings.json
       AND EXISTS ${OUTDIR}/lut.json)
        file(READ ${ref_key} old_key)
        if(old_key STREQUAL key)
            file(READ ${ref_log} log)
            message(STATUS "cached reference ${ref}: ${log}")
            return()
        endif()
    endif()
    file(REMOVE ${ref} ${ref}.partial ${ref_log} ${ref_key} ${OUTDIR}/settings.json ${OUTDIR}/lut.json)
    execute_process(COMMAND ${PYTHON} -I ${TOOLS}/render_reference_lut.py ${OUTDIR} --case ${CASE}
                    OUTPUT_VARIABLE log RESULT_VARIABLE rc)
    message(STATUS "${log}")
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "render_reference_lut.py failed (exit ${rc})")
    endif()
    file(WRITE ${ref_log} "${log}")
    file(WRITE ${ref_key} "${key}")
elseif(MODE STREQUAL "compare")
    file(READ ${OUTDIR}/lut.json lut)
    foreach(k size input output ev oracle_output)
        string(JSON ${k} GET "${lut}" ${k})
    endforeach()
    file(REMOVE ${OUTDIR}/ours.cube)
    execute_process(COMMAND ${CLI} lut ${OUTDIR}/ours.cube --settings ${OUTDIR}/settings.json --size ${size}
                            --input ${input} --output ${output} --ev ${ev}
                    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE rc)
    message(STATUS "otaru-cli lut: ${out}${err}")
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "otaru-cli lut failed (exit ${rc})")
    endif()
    execute_process(COMMAND ${PYTHON} -I ${TOOLS}/compare_lut.py ${OUTDIR}/ours.cube ${ref} --space ${oracle_output}
                            --mean-de ${MEAN_DE} --p99-de ${P99_DE} RESULT_VARIABLE rc)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "compare_lut.py failed (exit ${rc})")
    endif()
else()
    message(FATAL_ERROR "MODE must be ref or compare, got ${MODE}")
endif()
