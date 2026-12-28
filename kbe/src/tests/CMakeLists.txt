set(_kbe_runtime_executables
    "${KBE_RUNTIME_BIN_DIR}/machine${CMAKE_EXECUTABLE_SUFFIX}"
    "${KBE_RUNTIME_BIN_DIR}/baseappmgr${CMAKE_EXECUTABLE_SUFFIX}"
    "${KBE_RUNTIME_BIN_DIR}/cellappmgr${CMAKE_EXECUTABLE_SUFFIX}"
    "${KBE_RUNTIME_BIN_DIR}/dbmgr${CMAKE_EXECUTABLE_SUFFIX}"
    "${KBE_RUNTIME_BIN_DIR}/loginapp${CMAKE_EXECUTABLE_SUFFIX}"
    "${KBE_RUNTIME_BIN_DIR}/baseapp${CMAKE_EXECUTABLE_SUFFIX}"
    "${KBE_RUNTIME_BIN_DIR}/cellapp${CMAKE_EXECUTABLE_SUFFIX}"
    "${KBE_RUNTIME_BIN_DIR}/bots${CMAKE_EXECUTABLE_SUFFIX}"
    "${KBE_RUNTIME_BIN_DIR}/logger${CMAKE_EXECUTABLE_SUFFIX}"
    "${KBE_RUNTIME_BIN_DIR}/interfaces${CMAKE_EXECUTABLE_SUFFIX}"
    "${KBE_RUNTIME_BIN_DIR}/kbcmd${CMAKE_EXECUTABLE_SUFFIX}"
)
list(JOIN _kbe_runtime_executables "|" _kbe_runtime_executables_arg)
list(JOIN KBE_RUNTIME_PYTHON_FILES "|" _kbe_runtime_python_files_arg)

add_test(NAME runtime.layout
    COMMAND "${CMAKE_COMMAND}"
        "-DKBE_EXECUTABLES=${_kbe_runtime_executables_arg}"
        "-DKBE_PYTHON_STDLIB=${KBE_RUNTIME_PYTHON_STDLIB}"
        "-DKBE_PYTHON_EXTENSION=${KBE_RUNTIME_PYTHON_EXTENSION}"
        "-DKBE_PYTHON_RUNTIME_FILES=${_kbe_runtime_python_files_arg}"
        "-DKBE_LOG4J_CONFIG=${KBE_RUNTIME_BIN_DIR}/log4j.properties"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyRuntime.cmake"
)
set_tests_properties(runtime.layout PROPERTIES LABELS "smoke;runtime")

add_test(NAME runtime.kbcmd_new_assets
    COMMAND "${CMAKE_COMMAND}"
        "-DKBE_EXECUTABLE=${KBE_RUNTIME_BIN_DIR}/kbcmd${CMAKE_EXECUTABLE_SUFFIX}"
        "-DKBE_REPOSITORY_ROOT=${CMAKE_SOURCE_DIR}/../.."
        "-DKBE_OUTPUT_ROOT=${CMAKE_BINARY_DIR}/Testing/kbcmd-new-assets-$<CONFIG>"
        "-DKBE_BINARY_ROOT=${CMAKE_BINARY_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/RunKbcmdNewAssetsSmoke.cmake"
)
set_tests_properties(runtime.kbcmd_new_assets PROPERTIES
    LABELS "assets;runtime;smoke"
    TIMEOUT 90
)

add_test(NAME runtime.kbcmd_version
    COMMAND "${CMAKE_COMMAND}"
        "-DKBE_EXECUTABLE=${KBE_RUNTIME_BIN_DIR}/kbcmd${CMAKE_EXECUTABLE_SUFFIX}"
        "-DKBE_REPOSITORY_ROOT=${CMAKE_SOURCE_DIR}/../.."
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyKbcmdVersion.cmake"
)
set_tests_properties(runtime.kbcmd_version PROPERTIES LABELS "runtime;smoke")

add_test(NAME runtime.kbcmd_script_check
    COMMAND "${CMAKE_COMMAND}"
        "-DKBE_EXECUTABLE=${KBE_RUNTIME_BIN_DIR}/kbcmd${CMAKE_EXECUTABLE_SUFFIX}"
        "-DKBE_TEST_DIR=${CMAKE_CURRENT_BINARY_DIR}/script-check-$<CONFIG>"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyScriptCheck.cmake"
)
set_tests_properties(runtime.kbcmd_script_check PROPERTIES LABELS "runtime;python;smoke" TIMEOUT 120)

add_test(NAME runtime.relocated_kbcmd
    COMMAND "${CMAKE_COMMAND}"
        "-DKBE_EXECUTABLE=${KBE_RUNTIME_BIN_DIR}/kbcmd${CMAKE_EXECUTABLE_SUFFIX}"
        "-DKBE_PYTHON_RUNTIME_FILES=${_kbe_runtime_python_files_arg}"
        "-DKBE_RELOCATED_DIR=${CMAKE_CURRENT_BINARY_DIR}/relocated-runtime"
        "-DKBE_ROOT=${CMAKE_SOURCE_DIR}/../.."
        "-DKBE_RES_PATH=${CMAKE_SOURCE_DIR}/../res"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyRelocatedRuntime.cmake"
)
set_tests_properties(runtime.relocated_kbcmd PROPERTIES LABELS "python;runtime;smoke")

set(KBE_TEST_ASSETS "" CACHE PATH "Assets directory used by CMake integration tests")
option(KBE_TEST_SERVER_CLUSTER "Enable the server cluster integration test" OFF)
set(KBE_TEST_DATABASE_HOST "127.0.0.1" CACHE STRING "Database host used by CMake integration tests")
set(KBE_TEST_DATABASE_USERNAME "" CACHE STRING "Database username used by CMake integration tests")
set(KBE_TEST_DATABASE_PASSWORD "" CACHE STRING "Database password used by CMake integration tests")
set(KBE_TEST_DATABASES "" CACHE STRING
    "Semicolon-separated database integration tests to enable: mysql, mongodb, postgresql")
if((KBE_TEST_SERVER_CLUSTER OR KBE_TEST_DATABASES) AND NOT KBE_TEST_ASSETS)
    message(FATAL_ERROR
        "KBE_TEST_ASSETS is required when server cluster or database integration tests are enabled")
endif()
if(KBE_TEST_ASSETS)
    cmake_path(ABSOLUTE_PATH KBE_TEST_ASSETS NORMALIZE OUTPUT_VARIABLE _kbe_test_assets)
    if(NOT EXISTS "${_kbe_test_assets}/res/server/kbengine.xml" AND NOT EXISTS "${_kbe_test_assets}/kbengine.xml")
        message(FATAL_ERROR "KBE_TEST_ASSETS does not contain kbengine.xml: ${_kbe_test_assets}")
    endif()
    if(NOT EXISTS "${_kbe_test_assets}/scripts/entities.xml" AND NOT EXISTS "${_kbe_test_assets}/entities.xml")
        message(FATAL_ERROR "KBE_TEST_ASSETS does not contain entities.xml: ${_kbe_test_assets}")
    endif()

    add_test(NAME integration.kbcmd_script_check
        COMMAND "${KBE_RUNTIME_BIN_DIR}/kbcmd${CMAKE_EXECUTABLE_SUFFIX}"
            --check-scripts "--assets=${_kbe_test_assets}" --format=json)
    set_tests_properties(integration.kbcmd_script_check PROPERTIES LABELS "assets;python" TIMEOUT 120)

    if(KBE_TEST_SERVER_CLUSTER OR KBE_TEST_DATABASES)
        find_package(Python3 COMPONENTS Interpreter REQUIRED)
        # 链接输出目录不部署 Python DLL，集群测试需与运行时检查使用同一套已部署程序。
        set(_kbe_cluster_components
            "machine::${KBE_RUNTIME_BIN_DIR}/machine${CMAKE_EXECUTABLE_SUFFIX}::1000::1"
            "logger::${KBE_RUNTIME_BIN_DIR}/logger${CMAKE_EXECUTABLE_SUFFIX}::2000::2"
            "interfaces::${KBE_RUNTIME_BIN_DIR}/interfaces${CMAKE_EXECUTABLE_SUFFIX}::3000::3"
            "dbmgr::${KBE_RUNTIME_BIN_DIR}/dbmgr${CMAKE_EXECUTABLE_SUFFIX}::4000::4"
            "baseappmgr::${KBE_RUNTIME_BIN_DIR}/baseappmgr${CMAKE_EXECUTABLE_SUFFIX}::5000::5"
            "cellappmgr::${KBE_RUNTIME_BIN_DIR}/cellappmgr${CMAKE_EXECUTABLE_SUFFIX}::6000::6"
            "baseapp::${KBE_RUNTIME_BIN_DIR}/baseapp${CMAKE_EXECUTABLE_SUFFIX}::7001::7"
            "cellapp::${KBE_RUNTIME_BIN_DIR}/cellapp${CMAKE_EXECUTABLE_SUFFIX}::8001::9"
            "loginapp::${KBE_RUNTIME_BIN_DIR}/loginapp${CMAKE_EXECUTABLE_SUFFIX}::9000::11"
        )
        list(JOIN _kbe_cluster_components "|" _kbe_cluster_components_arg)
    endif()

    if(KBE_TEST_SERVER_CLUSTER)
        # 普通集群会使用 assets 自身的数据库配置，因此必须显式启用，不能由路径存在间接触发。
        add_test(NAME integration.server_cluster
            COMMAND "${Python3_EXECUTABLE}" -B
                "${CMAKE_CURRENT_SOURCE_DIR}/python/test_server_cluster.py"
                --components "${_kbe_cluster_components_arg}"
                --repository-root "${CMAKE_SOURCE_DIR}/../.."
                --assets-root "${_kbe_test_assets}"
                --binary-root "${CMAKE_BINARY_DIR}"
                --run-root "${CMAKE_BINARY_DIR}/Testing/server-cluster-$<CONFIG>"
        )
        set_tests_properties(integration.server_cluster PROPERTIES
            LABELS "integration;portable;runtime;server"
            RUN_SERIAL TRUE
            TIMEOUT 180
        )
    endif()

    if(KBE_TEST_DATABASES)
        if(NOT KBE_TEST_DATABASE_USERNAME)
            message(FATAL_ERROR
                "KBE_TEST_DATABASE_USERNAME is required when KBE_TEST_DATABASES is not empty")
        endif()

        # 数据库测试必须显式选择；仅配置凭据不会让未启动的后端意外阻断常规 CTest。
        set(_kbe_supported_databases mysql mongodb postgresql)
        foreach(_kbe_database_type IN LISTS KBE_TEST_DATABASES)
            if(NOT _kbe_database_type IN_LIST _kbe_supported_databases)
                message(FATAL_ERROR
                    "Unsupported KBE_TEST_DATABASES entry '${_kbe_database_type}'. "
                    "Expected mysql, mongodb, or postgresql.")
            endif()

            if(_kbe_database_type STREQUAL "mysql")
                set(_kbe_database_port 3306)
                set(_kbe_database_name kbe_cmake_mysql_test)
            elseif(_kbe_database_type STREQUAL "mongodb")
                set(_kbe_database_port 27017)
                set(_kbe_database_name kbe_cmake_mongodb_test)
            else()
                set(_kbe_database_port 5432)
                set(_kbe_database_name kbe_cmake_postgresql_test)
            endif()

            # 每个后端使用独立数据库和独立日志目录，避免测试改动项目正在使用的数据。
            add_test(NAME "integration.database_${_kbe_database_type}"
                COMMAND "${Python3_EXECUTABLE}" -B
                    "${CMAKE_CURRENT_SOURCE_DIR}/python/test_server_cluster.py"
                    --components "${_kbe_cluster_components_arg}"
                    --repository-root "${CMAKE_SOURCE_DIR}/../.."
                    --assets-root "${_kbe_test_assets}"
                    --binary-root "${CMAKE_BINARY_DIR}"
                    --run-root "${CMAKE_BINARY_DIR}/Testing/database-${_kbe_database_type}-$<CONFIG>"
                    --database-type "${_kbe_database_type}"
                    --database-host "${KBE_TEST_DATABASE_HOST}"
                    --database-port "${_kbe_database_port}"
                    --database-name "${_kbe_database_name}"
                    --database-username "${KBE_TEST_DATABASE_USERNAME}"
                    --database-password "${KBE_TEST_DATABASE_PASSWORD}"
            )
            set_tests_properties("integration.database_${_kbe_database_type}" PROPERTIES
                LABELS "database;integration;portable;runtime;server;${_kbe_database_type}"
                RUN_SERIAL TRUE
                SKIP_RETURN_CODE 77
                TIMEOUT 240
            )
        endforeach()
    endif()
endif()

add_subdirectory(network)
add_subdirectory(common)
add_subdirectory(security)

add_executable(kbe_test_startup_config startup_config.cpp)
kbe_configure_target(kbe_test_startup_config)
target_link_libraries(kbe_test_startup_config PRIVATE server)
add_test(NAME server.startup_config COMMAND kbe_test_startup_config)
set_tests_properties(server.startup_config PROPERTIES
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/../res"
    LABELS "server;cxx;unit"
)
if(WIN32)
    set_property(TEST server.startup_config APPEND PROPERTY
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${KBE_RUNTIME_BIN_DIR}")
endif()
