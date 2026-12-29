# cmake -DPYTHON=... -DSCRIPT=... -DOUTDIR=... -DJOBS=<job>[|<job>...]
#       [-DCLI=... -DRAW_DIR=... -DDECODE_DIR=... -DDECODES=<stem>,<H>,<W>[|...]] -P oracle_taps.cmake
# Fixture setup for the stage tests: removes OUTDIR, then runs dump_taps.py OUTDIR <job> per job
# (a job is dump_taps.py's arguments after OUT_DIR, comma-separated).
# DECODES: `otaru-cli decode RAW_DIR/<stem>.ARW DECODE_DIR/<stem>.npy` unless the npy exists, then a check that the
# decoded image is H x W (the jobs' crop offsets assume it).
foreach(v PYTHON SCRIPT OUTDIR JOBS)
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

if(DEFINED DECODES)
    string(REPLACE "|" ";" decodes "${DECODES}")
    foreach(d IN LISTS decodes)
        string(REPLACE "," ";" d "${d}")
        list(GET d 0 stem)
        list(GET d 1 h)
        list(GET d 2 w)
        set(npy ${DECODE_DIR}/${stem}.npy)
        if(NOT EXISTS ${npy})
            file(MAKE_DIRECTORY ${DECODE_DIR})
            run_step("otaru-cli decode ${stem}" ${CLI} decode ${RAW_DIR}/${stem}.ARW ${npy})
        endif()
        file(READ ${npy} header OFFSET 10 LIMIT 118)   # .npy v1.0: 10-byte preamble, then the ASCII header dict
        if(NOT header MATCHES "'shape': \\(${h}, ${w}, 3\\)")
            message(FATAL_ERROR "${npy} is not ${h}x${w}x3 (header: ${header}); update the crop offsets in tests/CMakeLists.txt")
        endif()
    endforeach()
endif()

file(REMOVE_RECURSE ${OUTDIR})
string(REPLACE "|" ";" jobs "${JOBS}")
foreach(job IN LISTS jobs)
    string(REPLACE "," ";" args "${job}")
    run_step("dump_taps.py ${job}" ${PYTHON} -I ${SCRIPT} ${OUTDIR} ${args})
endforeach()
