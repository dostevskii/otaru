# cmake -DPYTHON=... -DSCRIPT=... -DARW=... -DOUTDIR=... -P raw_dng_twins_make.cmake
# Makes the synthetic DNG twins (tools/oracle/make_test_dng.py) under the build tree; does nothing when they are all there.
foreach(v PYTHON SCRIPT ARW OUTDIR)
    if(NOT DEFINED ${v})
        message(FATAL_ERROR "missing -D${v}")
    endif()
endforeach()

# the last file the script writes (plan 20b task 2: linear_opcodes2.dng); made again when the script is newer than it
if(EXISTS ${OUTDIR}/linear_opcodes2.dng AND NOT ${SCRIPT} IS_NEWER_THAN ${OUTDIR}/linear_opcodes2.dng)
    return()
endif()
file(REMOVE_RECURSE ${OUTDIR})          # left over from a run that stopped half way
execute_process(COMMAND ${PYTHON} -I ${SCRIPT} ${ARW} ${OUTDIR} RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "make_test_dng.py failed (exit ${rc})")
endif()
