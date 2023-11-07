function(check_cli expected_status expected_stdout expected_stderr)
    execute_process(
        COMMAND "${GATEWAY}" ${ARGN}
        RESULT_VARIABLE status
        OUTPUT_VARIABLE stdout
        ERROR_VARIABLE stderr
    )
    if(NOT status STREQUAL expected_status OR
       NOT stdout STREQUAL expected_stdout OR
       NOT stderr STREQUAL expected_stderr)
        message(FATAL_ERROR "Arguments [${ARGN}] returned ${status}, stdout [${stdout}], stderr [${stderr}]")
    endif()
endfunction()

function(check_invalid)
    execute_process(
        COMMAND "${GATEWAY}" ${ARGN}
        RESULT_VARIABLE status
        OUTPUT_VARIABLE stdout
        ERROR_VARIABLE stderr
    )
    if(NOT status EQUAL 2 OR NOT stdout STREQUAL "" OR NOT stderr MATCHES "Usage:")
        message(FATAL_ERROR "Arguments [${ARGN}] returned ${status}, stdout [${stdout}], stderr [${stderr}]")
    endif()
endfunction()

check_cli(0 "jazebeh-gateway ${EXPECTED_VERSION}\n" "" --version)
check_invalid()
check_invalid(--unknown)
check_invalid(--version extra)
