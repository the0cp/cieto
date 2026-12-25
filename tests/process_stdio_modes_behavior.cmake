set(cieto_command "${CIETO}")
if(NO_OPT)
    list(APPEND cieto_command --no-opt)
endif()

execute_process(
    COMMAND
        "${CMAKE_COMMAND}" -E env
        "CIETO_PROCESS_STDIO_CHILD=${CHILD}"
        ${cieto_command}
        "${SCRIPT}"
    WORKING_DIRECTORY "${WORKING_DIRECTORY}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE output
    ERROR_VARIABLE error
)

if(NOT result EQUAL 0)
    message(FATAL_ERROR "stdio mode script failed (${result})\nstdout:\n${output}\nstderr:\n${error}")
endif()

string(FIND "${output}" "inherited stdout" inherited_stdout)
string(FIND "${error}" "inherited stderr" inherited_stderr)
if(inherited_stdout EQUAL -1 OR inherited_stderr EQUAL -1)
    message(FATAL_ERROR "inherit did not reach the parent\nstdout:\n${output}\nstderr:\n${error}")
endif()

if(NOT output MATCHES "piped stdout" OR NOT error MATCHES "piped stderr")
    message(FATAL_ERROR "pipeline did not inherit the parent's output streams")
endif()

string(FIND "${output}" "mixed-out stdout" mixed_stdout)
string(FIND "${error}" "mixed-err stderr" mixed_stderr)
string(FIND "${error}" "mixed-out stderr" leaked_mixed_stderr)
string(FIND "${output}" "mixed-err stdout" leaked_mixed_stdout)
if(mixed_stdout EQUAL -1 OR mixed_stderr EQUAL -1 OR
    NOT leaked_mixed_stderr EQUAL -1 OR NOT leaked_mixed_stdout EQUAL -1)
    message(FATAL_ERROR "mixed stdio modes were not kept independent")
endif()

foreach(prefix IN ITEMS captured discarded)
    string(FIND "${output}" "${prefix} stdout" leaked_stdout)
    string(FIND "${error}" "${prefix} stderr" leaked_stderr)
    if(NOT leaked_stdout EQUAL -1 OR NOT leaked_stderr EQUAL -1)
        message(FATAL_ERROR "${prefix} output leaked to the parent")
    endif()
endforeach()

string(REGEX MATCHALL "process\\.run: failed to (execute|start) process" start_errors "${error}")
list(LENGTH start_errors start_error_count)
if(NOT start_error_count EQUAL 1)
    message(FATAL_ERROR "expected exactly one inherited start error, got ${start_error_count}\nstderr:\n${error}")
endif()
