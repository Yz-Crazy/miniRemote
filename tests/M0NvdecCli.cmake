function(expect_probe_error message_text)
    execute_process(COMMAND "${PROBE}" --h264 "${CMAKE_CURRENT_LIST_FILE}" ${ARGN}
        RESULT_VARIABLE result ERROR_VARIABLE errors TIMEOUT 4)
    string(FIND "${errors}" "${message_text}" match)
    if(NOT result STREQUAL "2" OR match EQUAL -1)
        message(FATAL_ERROR "Expected exit 2 and '${message_text}', got ${result}: ${errors}")
    endif()
endfunction()

expect_probe_error("Expected 120 High 5.1 Annex B frames")
expect_probe_error("omit --seconds" --seconds 1)
expect_probe_error("new output file" --live "${CMAKE_CURRENT_LIST_FILE}")
expect_probe_error("without --live" --decode-only --live "${CMAKE_CURRENT_LIST_FILE}")
expect_probe_error("Expected 120 High 5.1 Annex B frames" --decode-only)
