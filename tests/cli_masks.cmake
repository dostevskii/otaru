# cmake -DCLI=... -DRAW=<CC0 RAW> -DSETTINGS=<tests/settings> -DOUTDIR=... -P cli_masks.cmake
# cli_masks (plan 25b task 5): `otaru-cli render RAW a.npy --settings s0.json` (no "masks") and with mask1.json (a brush mask and a linear mask,
# Contrast +30, Clarity +30) must differ. Commit 30bbb20: render read "masks" from --settings but never put them on the pipeline, so the
# bytes were the same. OUTDIR is emptied first and removed at the end.
foreach(v CLI RAW SETTINGS OUTDIR)
    if(NOT DEFINED ${v})
        message(FATAL_ERROR "missing -D${v}")
    endif()
endforeach()
file(REMOVE_RECURSE ${OUTDIR})
file(MAKE_DIRECTORY ${OUTDIR})
file(WRITE ${OUTDIR}/s0.json "{}\n")

function(render settings out)
    execute_process(COMMAND ${CLI} render ${RAW} ${out} --settings ${settings} RESULT_VARIABLE rc OUTPUT_VARIABLE o ERROR_VARIABLE e)
    message(STATUS "otaru-cli render ${RAW} ${out} --settings ${settings}: ${o}${e}")
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "otaru-cli render failed (exit ${rc})")
    endif()
endfunction()

render(${OUTDIR}/s0.json ${OUTDIR}/a.npy)
render(${SETTINGS}/mask1.json ${OUTDIR}/b.npy)
execute_process(COMMAND ${CMAKE_COMMAND} -E compare_files ${OUTDIR}/a.npy ${OUTDIR}/b.npy RESULT_VARIABLE differ)
if(differ EQUAL 0)
    message(FATAL_ERROR "settings with masks (mask1.json) gave the bytes of no masks: otaru-cli render ignores the masks")
endif()
message(STATUS "mask1.json render differs from the no-mask render")
file(REMOVE_RECURSE ${OUTDIR})
