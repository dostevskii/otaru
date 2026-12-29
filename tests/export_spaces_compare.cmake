# cmake -DPYTHON=... -DTOOLS=... -DDIR=... -DNAME=... -DMEAN=... -DP99=... -P export_spaces_compare.cmake
# export_spaces_compare_<NAME> (P10-R23, controller ruling 2026-11-20): tools/oracle/icc_decode.py converts NAME and the
# sRGB TIFF (srgb_tif, the reference) through their embedded profiles to sRGB with exact ICC maths, then
# tools/oracle/compare_rgb.py judges NAME_as_srgb.npy against srgb_tif_as_srgb.npy (CIE 2000, mean <= MEAN, p99 <= P99).
foreach(v PYTHON TOOLS DIR NAME MEAN P99)
    if(NOT DEFINED ${v})
        message(FATAL_ERROR "missing -D${v}")
    endif()
endforeach()

execute_process(COMMAND ${PYTHON} -I ${TOOLS}/icc_decode.py ${DIR} ${NAME} srgb_tif --dst srgb_tif RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "icc_decode.py failed (exit ${rc})")
endif()
execute_process(COMMAND ${PYTHON} -I ${TOOLS}/compare_rgb.py ${DIR}/${NAME}_as_srgb.npy ${DIR}/srgb_tif_as_srgb.npy
                        --mean-de ${MEAN} --p99-de ${P99}
                RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "compare_rgb.py: ${NAME} over the limits (exit ${rc})")
endif()
