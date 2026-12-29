# cmake -DCLI=... -DRAW=... -DOUT=... -DSETTINGS=... -P cli_film_none.cmake
# cli_film_none (film-none plan task 2, P-N1): `otaru-cli render RAW OUT --film none` renders one CC0 sample with no film;
# exit 0, the "film=none" line, and OUT written. OUT is removed first (the CLI refuses to overwrite).
# Final review M5: `otaru-cli bench RAW --settings SETTINGS --runs 1` with SETTINGS film "" (auto exposure on, the engine's
# default): exit 0 and the neutral pass in its scope lines (no profile load, no film-raw AE).
foreach(v CLI RAW OUT SETTINGS)
    if(NOT DEFINED ${v})
        message(FATAL_ERROR "missing -D${v}")
    endif()
endforeach()
file(REMOVE ${OUT})
execute_process(COMMAND ${CLI} render ${RAW} ${OUT} --film none RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
message(STATUS "${out}${err}")
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "otaru-cli render --film none failed (exit ${rc})")
endif()
if(NOT out MATCHES "film=none print=none")
    message(FATAL_ERROR "no 'film=none print=none' in the output")
endif()
if(NOT EXISTS ${OUT})
    message(FATAL_ERROR "${OUT} was not written")
endif()
execute_process(COMMAND ${CLI} bench ${RAW} --settings ${SETTINGS} --runs 1 RESULT_VARIABLE rc OUTPUT_VARIABLE out
                ERROR_VARIABLE err)
message(STATUS "${out}${err}")
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "otaru-cli bench with film None failed (exit ${rc})")
endif()
if(NOT out MATCHES "scope neutral")
    message(FATAL_ERROR "no 'scope neutral' line in the bench output")
endif()
