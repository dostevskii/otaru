# The key of one reference in the dataset OTARU_ORACLE_REF_DIR (plan 17b, owner 2026-12-06): only what determines the reference's
# bits. Not the runner script's text (editing render_reference_full.py never re-renders; see check in oracle_ref_key_selftest.cmake).

# Bump only when a change alters reference output (a changed cases.json case, oracle_common.py or script that changes the bits,
# new negs data), then regenerate the dataset with tools/oracle/make-refs.sh.
set(OTARU_ORACLE_REF_VERSION 1)

# The spektrafilm checkout's commit and the SHA256 of its `git status --porcelain` (uncommitted edits), found without importing
# it (find_spec does not run spektrafilm): "<commit> <status sha>".
function(oracle_ref_state out python)
    execute_process(COMMAND ${python} -I -c   # inline: a single argument keeps its semicolons
        "import hashlib, pathlib, subprocess, importlib.util as u; d = str(pathlib.Path(u.find_spec('spektrafilm').origin).parent); g = lambda *a: subprocess.run(['git', '-C', d, *a], capture_output=True, text=True, check=True).stdout; print(g('rev-parse', 'HEAD').strip(), hashlib.sha256(g('status', '--porcelain').encode()).hexdigest())"
        OUTPUT_VARIABLE state OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE rc)
    if(NOT rc EQUAL 0 OR NOT state MATCHES "^([0-9a-f]+) ([0-9a-f]+)$")
        message(FATAL_ERROR "reading the oracle commit and status failed (exit ${rc}): ${state}")
    endif()
    set(${out} "${state}" PARENT_SCOPE)
endfunction()

# oracle_ref_key(out case decode crop state): crop is "" or "CX CY SX SY"; state as oracle_ref_state gives it.
function(oracle_ref_key out case decode crop state)
    file(SHA256 ${decode} h)
    set(key "ref_version ${OTARU_ORACLE_REF_VERSION}\ncase ${case}\ndecode ${h}")
    if(NOT crop STREQUAL "")
        string(APPEND key "\ncrop ${crop}")
    endif()
    string(REPLACE " " "\noracle status " state_lines "${state}")
    string(APPEND key "\noracle ${state_lines}")
    set(${out} "${key}" PARENT_SCOPE)
endfunction()
