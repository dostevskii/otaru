# cmake -DCLI=... -DPYTHON=... -DTOOLS=... -DINPUT=<jpg|tif> -DOUTDIR=... -P oracle_image_decode.cmake
# The image-decode oracle (plan 17 task 4, P17-R12): `otaru-cli decode INPUT ours.npy --codes codes.npy`, then
# decode_image.py codes.npy INPUT ref.npy --check-pillow (P17-R3 in numpy and colour, and the decoder against Pillow/tifffile),
# then compare_npy.py ours.npy ref.npy --max-abs 4e-6.
foreach(v CLI PYTHON TOOLS INPUT OUTDIR)
    if(NOT DEFINED ${v})
        message(FATAL_ERROR "missing -D${v}")
    endif()
endforeach()

set(ours ${OUTDIR}/ours.npy)
set(codes ${OUTDIR}/codes.npy)
set(ref ${OUTDIR}/ref.npy)
file(REMOVE ${ours} ${codes} ${ref})
file(MAKE_DIRECTORY ${OUTDIR})

function(run_step what)
    execute_process(COMMAND ${ARGN} RESULT_VARIABLE rc)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "${what} failed (exit ${rc})")
    endif()
endfunction()

run_step("otaru-cli decode --codes" ${CLI} decode ${INPUT} ${ours} --codes ${codes})
run_step("decode_image.py" ${PYTHON} -I ${TOOLS}/decode_image.py ${codes} ${INPUT} ${ref} --check-pillow)
# P17-R12: the colour maths alone (the same codes on both sides); float32 output and the 3x3 in float vs float64
run_step("compare_npy.py" ${PYTHON} -I ${TOOLS}/compare_npy.py ${ours} ${ref} --max-abs 4e-6)
