add_library(kbcmd_script_check STATIC
    script_check/api.cpp
    script_check/assets.cpp
    script_check/command.cpp
    script_check/compiler.cpp
    script_check/expressions.cpp
    script_check/imports.cpp
    script_check/properties.cpp
    script_check/python.cpp
    script_check/rules.cpp
    script_check/types.cpp
)
kbe_configure_target(kbcmd_script_check)
set_target_properties(kbcmd_script_check PROPERTIES FOLDER "Server/Tools")
target_link_libraries(kbcmd_script_check PRIVATE KBE::PythonRuntime EXPAT::EXPAT nlohmann_json::nlohmann_json)
if(WIN32)
    target_link_libraries(kbcmd_script_check PRIVATE shell32)
endif()

kbe_add_server_executable(kbcmd KBE_CMD
    SOURCES
        client_sdk.cpp
        client_sdk_csharp.cpp
        client_sdk_cxx.cpp
        client_sdk_gdscript.cpp
        client_sdk_typescript.cpp
        entity_component.cpp
        kbcmd.cpp
        kbcmd_interface.cpp
        main.cpp
        profile.cpp
        server_assets.cpp
    DEFINITIONS
        USE_PYTHON
        USE_KBE_MYSQL
    LIBRARIES
        entitydef
        jwsmtp
        kbcmd_script_check
)

# 独立检查包保留引擎原有相对路径，不带服务程序、服务器配置或业务资产。
set(_bundle COMPONENT kbcmd EXCLUDE_FROM_ALL)
if(MSVC)
    set(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS_SKIP TRUE)
    include(InstallRequiredSystemLibraries)
    if(NOT CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS)
        install(CODE "message(FATAL_ERROR \"Missing MSVC redistributable libraries\")" ${_bundle})
    endif()
    install(CODE [[
        if(CMAKE_INSTALL_CONFIG_NAME STREQUAL "Debug")
            message(FATAL_ERROR "Use Release for a portable MSVC kbcmd package")
        endif()
    ]] ${_bundle})
    install(FILES ${CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS} DESTINATION bin/server ${_bundle})
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # sigar 引用 libtirpc，后者还依赖其他动态库。让随包目录同样适用于间接依赖。
    target_link_options(kbcmd PRIVATE "LINKER:--disable-new-dtags")
    install(RUNTIME_DEPENDENCY_SET kbcmd_dependencies
        PRE_EXCLUDE_REGEXES "^ld-linux" "^lib(c|m|pthread|rt|dl|util|resolv|anl)[.]" "^libpython"
        LIBRARY DESTINATION bin/server ${_bundle})
endif()
install(TARGETS kbcmd RUNTIME_DEPENDENCY_SET kbcmd_dependencies RUNTIME DESTINATION bin/server ${_bundle})
install(FILES ${KBE_PYTHON_RUNTIME_FILES} DESTINATION bin/server ${_bundle})
install(DIRECTORY "${KBE_PYTHON_STDLIB_SOURCE}/" DESTINATION res/scripts/common/Lib ${_bundle}
    PATTERN "__pycache__" EXCLUDE PATTERN "lib-dynload" EXCLUDE)
install(DIRECTORY "${KBE_PYTHON_EXTENSIONS_SOURCE}" DESTINATION res/scripts/common ${_bundle}
    PATTERN "__pycache__" EXCLUDE)
install(FILES "${CMAKE_SOURCE_DIR}/../../LGPL-LICENSE.txt" "${CMAKE_SOURCE_DIR}/../../GPL-LICENSE.txt"
    DESTINATION licenses ${_bundle} OPTIONAL)
install(FILES "${KBE_PYTHON_ROOT}/share/python3/copyright"
    DESTINATION licenses ${_bundle} RENAME python3.txt)
