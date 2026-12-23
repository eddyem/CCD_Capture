if(EXISTS "${RU_FILE}")
    execute_process(
        COMMAND ${GETTEXT_MSGMERGE_EXECUTABLE} -Uis ${RU_FILE} ${PO_FILE}
        RESULT_VARIABLE rc)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "msgmerge failed: ${rc}")
    endif()
else()
    file(COPY_FILE ${PO_FILE} ${RU_FILE})
endif()
