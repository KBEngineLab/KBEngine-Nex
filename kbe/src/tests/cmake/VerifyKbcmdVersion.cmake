foreach(_kbe_required_argument IN ITEMS KBE_EXECUTABLE KBE_REPOSITORY_ROOT)
    if(NOT DEFINED ${_kbe_required_argument} OR "${${_kbe_required_argument}}" STREQUAL "")
        message(FATAL_ERROR "${_kbe_required_argument} is required")
    endif()
endforeach()

get_filename_component(_kbe_binary_dir "${KBE_EXECUTABLE}" DIRECTORY)
foreach(_kbe_version_argument IN ITEMS --version --pythonVersion)
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E env
            "KBE_ROOT=${KBE_REPOSITORY_ROOT}"
            "KBE_RES_PATH=${KBE_REPOSITORY_ROOT}/kbe/res"
            "KBE_BIN_PATH=${_kbe_binary_dir}"
            "${KBE_EXECUTABLE}" "${_kbe_version_argument}"
        RESULT_VARIABLE _kbe_result
        OUTPUT_VARIABLE _kbe_stdout
        ERROR_VARIABLE _kbe_stderr
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_STRIP_TRAILING_WHITESPACE
        TIMEOUT 15
    )
    if(NOT _kbe_result EQUAL 0 OR NOT _kbe_stdout MATCHES "^[0-9]+\\.[0-9]+\\.[0-9]+$" OR
       NOT "${_kbe_stderr}" STREQUAL "")
        message(FATAL_ERROR
            "kbcmd ${_kbe_version_argument} failed with exit code ${_kbe_result}.\n"
            "stdout:\n${_kbe_stdout}\n"
            "stderr:\n${_kbe_stderr}"
        )
    endif()
endforeach()

message(STATUS "Verified kbcmd server and Python version commands")
