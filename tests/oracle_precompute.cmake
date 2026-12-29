# cmake -DPYTHON=... -DSCRIPT=... -DOUTDIR=... [-DFLAG=--films] -P oracle_precompute.cmake
# Fixture setup: dump_precompute.py refuses to overwrite, so the previous goldens are removed first. With FLAG the
# script runs as `SCRIPT FLAG OUTDIR` (--films: the colour film digests, plan 10 task 1).
foreach(v PYTHON SCRIPT OUTDIR)
    if(NOT DEFINED ${v})
        message(FATAL_ERROR "missing -D${v}")
    endif()
endforeach()

file(REMOVE_RECURSE ${OUTDIR})
execute_process(COMMAND ${PYTHON} -I ${SCRIPT} ${FLAG} ${OUTDIR} RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "${SCRIPT} failed (exit ${rc})")
endif()
