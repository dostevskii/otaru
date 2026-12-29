# cmake -DCLI=... -DPYTHON=... -DTOOLS=... -DINPUT=... -DOUTDIR=... -P oracle_decode_parity.cmake
foreach(v CLI PYTHON TOOLS INPUT OUTDIR)
    if(NOT DEFINED ${v})
        message(FATAL_ERROR "missing -D${v}")
    endif()
endforeach()

set(ours ${OUTDIR}/ours.npy)
set(ref ${OUTDIR}/ref.npy)
file(REMOVE ${ours} ${ref})
file(MAKE_DIRECTORY ${OUTDIR})

function(run_step what)
    execute_process(COMMAND ${ARGN} RESULT_VARIABLE rc)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "${what} failed (exit ${rc})")
    endif()
endfunction()

run_step("otaru-cli decode" ${CLI} decode ${INPUT} ${ours})
# rawpy brings its own, unpatched LibRaw, whose X-Trans demosaic differs run to run on several threads: one thread for Python only.
# otaru-cli decodes on every thread, as the app does (its LibRaw gives the one-thread bits on any count, plan 17 task 4c).
run_step("decode_raw.py" ${CMAKE_COMMAND} -E env OMP_NUM_THREADS=1 ${PYTHON} -I ${TOOLS}/decode_raw.py ${INPUT} ${ref})
# One 16-bit step = 1/65535 = 1.5259e-05; 1.6e-05 adds a float32 rounding margin.
run_step("compare_npy.py" ${PYTHON} -I ${TOOLS}/compare_npy.py ${ours} ${ref} --max-abs 1.6e-05)
