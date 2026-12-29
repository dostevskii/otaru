# cmake -DMODE=ref|compare -DPYTHON=... -DTOOLS=... -DCLI=... -DRAW=<photo>.ARW -DDECODE=<decode>.npy -DOUTDIR=... -DREFDIR=...
#       -DCASE=... -DSCRIPT=<reference script in TOOLS> -DMEAN_DE=... -DP99_DE=... [-DCROP="CX CY SX SY"] -P oracle_fullframe.cmake
# Full-frame parity of one photo (research H). The references are a dataset outside the build tree (plan 17b, owner 2026-12-06):
# REFDIR = ${OTARU_ORACLE_REF_DIR}/<test name>/ holds ref.npy, ref.log, ref.key and settings.json; OUTDIR (in the build tree) holds only ours.npy.
#   MODE=ref (fixture): `otaru-cli decode RAW DECODE --lens` (plan 20: the lens-corrected decode, the same bytes for a photo without a
#     lens profile) unless DECODE exists, then the key of tests/oracle_ref_key.cmake (the case, the
#     SHA256 of DECODE, the crop, the oracle's spektrafilm commit and git status, REF_VERSION; never the script's text) is compared with
#     REFDIR/ref.key. A match passes at once. A missing or stale entry FAILS with the expected and found key and the command to regenerate it:
#     spektrafilm is never run unless OTARU_MAKE_REFS=1 is in the environment (tools/oracle/make-refs.sh sets it), and then only for a missing
#     or stale entry: SCRIPT DECODE REFDIR/ref.npy --case CASE, its output kept in REFDIR/ref.log, and REFDIR/settings.json (the case's
#     settings, auto_exposure true) next to it. CROP ("CX CY SX SY", spektrafilm's io.crop, plan 15c task 3) is in the key, and the settings.json
#     the script writes then holds the exact "geometry" of the pixel rectangle it cut, so MODE=compare renders the same crop.
#   MODE=compare: `otaru-cli render RAW OUTDIR/ours.npy --settings REFDIR/settings.json --timings`,
#     then |ae - reference ae| <= 1e-9 and compare_rgb.py ours.npy ref.npy: dE2000 mean <= MEAN_DE, p99 <= P99_DE,
#     no non-finite values (spec section 4). No --dump-taps: with spatial effects the taps are several GB. A passing run deletes ours.npy.
foreach(v MODE NAME PYTHON TOOLS CLI RAW DECODE OUTDIR REFDIR CASE SCRIPT MEAN_DE P99_DE)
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

set(crop_args)
if(DEFINED CROP AND NOT CROP STREQUAL "")
    separate_arguments(crop_args UNIX_COMMAND "${CROP}")
    list(LENGTH crop_args n_crop)
    if(NOT n_crop EQUAL 4)
        message(FATAL_ERROR "CROP needs four numbers (CX CY SX SY), got: ${CROP}")
    endif()
    list(PREPEND crop_args --crop)
endif()

set(ref ${REFDIR}/ref.npy)
set(ref_log ${REFDIR}/ref.log)
set(ref_key ${REFDIR}/ref.key)
set(ref_settings ${REFDIR}/settings.json)

if(MODE STREQUAL "ref")
    if(NOT EXISTS ${DECODE})
        get_filename_component(decode_dir ${DECODE} DIRECTORY)
        file(MAKE_DIRECTORY ${decode_dir})
        run_step("otaru-cli decode --lens" ${CLI} decode ${RAW} ${DECODE} --lens)   # plan 20 (P20-R13): the photo's lens profile applied
    endif()
    include(${CMAKE_CURRENT_LIST_DIR}/oracle_ref_key.cmake)
    oracle_ref_state(oracle_state ${PYTHON})
    set(crop_text "")
    if(crop_args)
        set(crop_text "${CROP}")
    endif()
    oracle_ref_key(key ${CASE} ${DECODE} "${crop_text}" "${oracle_state}")
    set(old_key "(no ref.key)")
    if(EXISTS ${ref} AND EXISTS ${ref_log} AND EXISTS ${ref_key} AND EXISTS ${ref_settings})
        file(READ ${ref_key} old_key)
        if(old_key STREQUAL key)
            file(READ ${ref_log} log)
            message(STATUS "dataset hit ${REFDIR}: ${log}")
            return()
        endif()
    endif()
    if(NOT "$ENV{OTARU_MAKE_REFS}" STREQUAL "1")
        message(FATAL_ERROR "the reference of ${NAME} in the dataset is missing or stale (${REFDIR}).\n"
            "expected key:\n${key}\n\nfound key:\n${old_key}\n\n"
            "Regenerate it (runs spektrafilm, minutes): bash tools/oracle/make-refs.sh ${NAME}")
    endif()
    file(REMOVE ${ref} ${ref}.partial ${ref_log} ${ref_key} ${ref_settings})
    execute_process(COMMAND ${PYTHON} -I ${TOOLS}/${SCRIPT} ${DECODE} ${ref} --case ${CASE} ${crop_args}
                    OUTPUT_VARIABLE log RESULT_VARIABLE rc)
    message(STATUS "${log}")
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "${SCRIPT} failed (exit ${rc})")
    endif()
    file(WRITE ${ref_log} "${log}")
    file(WRITE ${ref_key} "${key}")
elseif(MODE STREQUAL "compare")
    file(READ ${ref_log} log)
    if(NOT log MATCHES "ae=([^,]+),")
        message(FATAL_ERROR "no ae= in ${ref_log}: ${log}")
    endif()
    set(ae_ref ${CMAKE_MATCH_1})
    file(REMOVE_RECURSE ${OUTDIR}/ours ${OUTDIR}/ours.png ${OUTDIR}/ours.npy)
    file(MAKE_DIRECTORY ${OUTDIR})   # a fresh build tree has none
    execute_process(COMMAND ${CLI} render ${RAW} ${OUTDIR}/ours.npy --settings ${ref_settings} --timings
                    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE rc)
    message(STATUS "otaru-cli render:\n${out}${err}")
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "otaru-cli render failed (exit ${rc})")
    endif()
    if(NOT err MATCHES "\nae=([^\n]+)")
        message(FATAL_ERROR "no full-precision ae= line in the --timings output")
    endif()
    set(ae_ours ${CMAKE_MATCH_1})
    execute_process(COMMAND ${PYTHON} -I -c   # inline: run_step's ARGN would split the code at its semicolons
        "import sys; a, b = map(float, sys.argv[1:]); d = abs(a - b); print(f'ae ours {a!r} reference {b!r} |d| = {d:.3e} (limit 1e-9)'); sys.exit(0 if d <= 1e-9 else 1)"
        ${ae_ours} ${ae_ref} RESULT_VARIABLE rc)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "ae check failed (exit ${rc})")
    endif()
    run_step("compare_rgb.py" ${PYTHON} -I ${TOOLS}/compare_rgb.py ${OUTDIR}/ours.npy ${ref}
             --mean-de ${MEAN_DE} --p99-de ${P99_DE})
    file(REMOVE ${OUTDIR}/ours.npy)   # passed: the next run rebuilds it
else()
    message(FATAL_ERROR "MODE must be ref or compare, got ${MODE}")
endif()
