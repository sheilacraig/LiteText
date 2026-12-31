execute_process(COMMAND "${PROGRAM}" --cycles "${VALUE}"
                RESULT_VARIABLE code ERROR_VARIABLE message TIMEOUT 8)
if(NOT "${code}" STREQUAL "2" OR NOT message MATCHES "--cycles requires an integer")
    message(FATAL_ERROR "参数校验未按预期拒绝输入，退出码 ${code}，输出 ${message}")
endif()
