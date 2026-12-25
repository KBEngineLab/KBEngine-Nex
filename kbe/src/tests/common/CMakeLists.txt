add_executable(kbe_test_common_pooling
    debug_helper_stubs.cpp
    pooling.cpp
)
target_link_libraries(kbe_test_common_pooling PRIVATE common)
set_target_properties(kbe_test_common_pooling PROPERTIES FOLDER "Tests/Common")

if(MSVC)
    target_compile_options(kbe_test_common_pooling PRIVATE /W4 /WX /utf-8)
else()
    target_compile_options(kbe_test_common_pooling PRIVATE
        -Wall -Wextra -Wpedantic -Werror
    )
endif()

add_test(NAME common.pooling COMMAND kbe_test_common_pooling)
set_tests_properties(common.pooling PROPERTIES
    LABELS "common;cxx;unit;portable;performance"
    PASS_REGULAR_EXPRESSION "COMMON_POOLING_TEST_PASS"
)

add_executable(kbe_test_common_strutil_conversion
	debug_helper_stubs.cpp
	strutil_conversion.cpp
)
target_link_libraries(kbe_test_common_strutil_conversion PRIVATE common)
set_target_properties(kbe_test_common_strutil_conversion PROPERTIES FOLDER "Tests/Common")

if(MSVC)
	target_compile_options(kbe_test_common_strutil_conversion PRIVATE /W4 /WX /utf-8)
else()
	target_compile_options(kbe_test_common_strutil_conversion PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

add_test(NAME common.strutil_conversion COMMAND kbe_test_common_strutil_conversion)
set_tests_properties(common.strutil_conversion PROPERTIES
	LABELS "common;cxx;unit;portable;runtime"
	PASS_REGULAR_EXPRESSION "COMMON_STRUTIL_CONVERSION_TEST_PASS"
)

add_executable(kbe_test_method_utype_allocator method_utype_allocator.cpp)
target_include_directories(kbe_test_method_utype_allocator PRIVATE
	"${CMAKE_SOURCE_DIR}"
	"${CMAKE_SOURCE_DIR}/lib"
)
target_link_libraries(kbe_test_method_utype_allocator PRIVATE common)
set_target_properties(kbe_test_method_utype_allocator PROPERTIES FOLDER "Tests/Common")

if(MSVC)
	target_compile_options(kbe_test_method_utype_allocator PRIVATE /W4 /WX /utf-8)
else()
	target_compile_options(kbe_test_method_utype_allocator PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

add_test(NAME entitydef.method_utype_allocator COMMAND kbe_test_method_utype_allocator)
set_tests_properties(entitydef.method_utype_allocator PROPERTIES
	LABELS "entitydef;cxx;unit;portable;protocol"
	PASS_REGULAR_EXPRESSION "METHOD_UTYPE_ALLOCATOR_TEST_PASS"
)

add_executable(kbe_test_cell_event_migration
	debug_helper_stubs.cpp
	debug_helper_lifecycle_stubs.cpp
	cell_event_migration.cpp
	"${CMAKE_SOURCE_DIR}/lib/entitydef/entity_events.cpp"
)
target_include_directories(kbe_test_cell_event_migration PRIVATE
	"${CMAKE_SOURCE_DIR}"
	"${CMAKE_SOURCE_DIR}/lib"
)
target_link_libraries(kbe_test_cell_event_migration PRIVATE common network KBE::PythonRuntime)
set_target_properties(kbe_test_cell_event_migration PROPERTIES FOLDER "Tests/Common")

if(MSVC)
	target_compile_options(kbe_test_cell_event_migration PRIVATE /W4 /WX /utf-8)
else()
	# CPython 回调签名由 ABI 固定，部分参数在特定实现中无需使用；保留参数名有助于表达接口语义。
	target_compile_options(kbe_test_cell_event_migration PRIVATE
		-Wall -Wextra -Wpedantic -Werror -Wno-unused-parameter
	)
endif()

add_test(NAME cellapp.event_migration COMMAND kbe_test_cell_event_migration)
if(WIN32)
	set(_kbe_cell_event_python_home "${KBE_PYTHON_ROOT}/tools/python3")
	# 测试程序保留在配置目录中，只为本次测试补充已部署的 Python DLL 路径。
	set_property(TEST cellapp.event_migration APPEND PROPERTY
		ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${KBE_RUNTIME_BIN_DIR}"
	)
else()
	set(_kbe_cell_event_python_home "${KBE_PYTHON_ROOT}")
endif()
set_tests_properties(cellapp.event_migration PROPERTIES
	LABELS "cellapp;cxx;entity;python;teleport;unit"
	PASS_REGULAR_EXPRESSION "CELL_EVENT_MIGRATION_TEST_PASS"
	ENVIRONMENT "PYTHONHOME=${_kbe_cell_event_python_home}"
)

add_executable(kbe_test_python_runtime
	debug_helper_stubs.cpp
	debug_helper_lifecycle_stubs.cpp
	python_runtime.cpp
)
target_link_libraries(kbe_test_python_runtime PRIVATE pyscript network Threads::Threads)
add_dependencies(kbe_test_python_runtime kbe_python_runtime_deploy)
set_target_properties(kbe_test_python_runtime PROPERTIES FOLDER "Tests/Common")
cmake_path(GET KBE_RUNTIME_PYTHON_STDLIB PARENT_PATH _kbe_stdlib_dir)
cmake_path(GET KBE_RUNTIME_PYTHON_EXTENSION PARENT_PATH _kbe_extensions_dir)
add_test(NAME python.runtime COMMAND kbe_test_python_runtime
	"${_kbe_stdlib_dir}" "${_kbe_extensions_dir}"
)
if(WIN32)
	set_property(TEST python.runtime APPEND PROPERTY
		ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${KBE_RUNTIME_BIN_DIR}"
	)
endif()
set_tests_properties(python.runtime PROPERTIES LABELS "python;runtime;cxx" TIMEOUT 30)

add_executable(kbe_test_python_callbacks
	python_callbacks.cpp
	"${CMAKE_SOURCE_DIR}/server/baseapp/entity_component.cpp"
)
kbe_configure_target(kbe_test_python_callbacks)
target_link_libraries(kbe_test_python_callbacks PRIVATE server)
add_dependencies(kbe_test_python_callbacks kbe_python_runtime_deploy)
set_target_properties(kbe_test_python_callbacks PROPERTIES FOLDER "Tests/Common")
add_test(NAME python.callbacks COMMAND kbe_test_python_callbacks
	"${_kbe_stdlib_dir}" "${_kbe_extensions_dir}"
)
if(WIN32)
	set_property(TEST python.callbacks APPEND PROPERTY
		ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${KBE_RUNTIME_BIN_DIR}")
endif()
set_tests_properties(python.callbacks PROPERTIES
	LABELS "python;runtime;cxx;entitydef"
	ENVIRONMENT "KBE_ROOT=${CMAKE_SOURCE_DIR}/../..;KBE_RES_PATH=${CMAKE_SOURCE_DIR}/../res"
	TIMEOUT 30
)

add_executable(kbe_test_blowfish_compat
	debug_helper_stubs.cpp
	blowfish_compat.cpp
)
target_include_directories(kbe_test_blowfish_compat PRIVATE
	"${CMAKE_SOURCE_DIR}"
	"${CMAKE_SOURCE_DIR}/lib"
)
target_link_libraries(kbe_test_blowfish_compat PRIVATE common)
set_target_properties(kbe_test_blowfish_compat PROPERTIES FOLDER "Tests/Common")

if(MSVC)
	target_compile_options(kbe_test_blowfish_compat PRIVATE /W4 /WX /utf-8)
else()
	target_compile_options(kbe_test_blowfish_compat PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

add_test(NAME common.blowfish_compat COMMAND kbe_test_blowfish_compat)
set_tests_properties(common.blowfish_compat PROPERTIES
	LABELS "common;cxx;unit;portable;security"
	PASS_REGULAR_EXPRESSION "BLOWFISH_COMPAT_TEST_PASS"
)

add_executable(kbe_test_timer_fairness
	debug_helper_stubs.cpp
	timer_fairness.cpp
)
target_link_libraries(kbe_test_timer_fairness PRIVATE common)
set_target_properties(kbe_test_timer_fairness PROPERTIES FOLDER "Tests/Common")

add_executable(kbe_test_receive_window_policy
	debug_helper_stubs.cpp
	receive_window_policy.cpp
)
target_include_directories(kbe_test_receive_window_policy PRIVATE
	"${CMAKE_SOURCE_DIR}"
	"${CMAKE_SOURCE_DIR}/lib"
)
target_link_libraries(kbe_test_receive_window_policy PRIVATE common)
set_target_properties(kbe_test_receive_window_policy PROPERTIES FOLDER "Tests/Common")

if(MSVC)
	target_compile_options(kbe_test_timer_fairness PRIVATE /W4 /WX /utf-8)
	target_compile_options(kbe_test_receive_window_policy PRIVATE /W4 /WX /utf-8)
else()
	target_compile_options(kbe_test_timer_fairness PRIVATE -Wall -Wextra -Wpedantic -Werror)
	target_compile_options(kbe_test_receive_window_policy PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

add_test(NAME common.timer_fairness COMMAND kbe_test_timer_fairness)
set_tests_properties(common.timer_fairness PROPERTIES
	LABELS "common;cxx;unit;portable;performance"
	PASS_REGULAR_EXPRESSION "TIMER_FAIRNESS_TEST_PASS"
)

add_test(NAME security.receive_window_policy COMMAND kbe_test_receive_window_policy)
set_tests_properties(security.receive_window_policy PROPERTIES
	LABELS "network;cxx;unit;portable;security;performance"
	PASS_REGULAR_EXPRESSION "RECEIVE_WINDOW_POLICY_TEST_PASS"
)

add_executable(kbe_test_profile_latency profile_latency.cpp)
target_link_libraries(kbe_test_profile_latency PRIVATE helper)
set_target_properties(kbe_test_profile_latency PROPERTIES FOLDER "Tests/Common")

if(MSVC)
	target_compile_options(kbe_test_profile_latency PRIVATE /W4 /WX /utf-8)
else()
	target_compile_options(kbe_test_profile_latency PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

add_test(NAME performance.profile_latency COMMAND kbe_test_profile_latency)
set_tests_properties(performance.profile_latency PROPERTIES
	LABELS "common;cxx;unit;portable;performance"
	PASS_REGULAR_EXPRESSION "PROFILE_LATENCY_TEST_PASS"
)

add_executable(kbe_test_profile_warning_limiter profile_warning_limiter.cpp)
target_include_directories(kbe_test_profile_warning_limiter PRIVATE
	"${CMAKE_SOURCE_DIR}"
	"${CMAKE_SOURCE_DIR}/lib"
)
set_target_properties(kbe_test_profile_warning_limiter PROPERTIES FOLDER "Tests/Common")

if(MSVC)
	target_compile_options(kbe_test_profile_warning_limiter PRIVATE /W4 /WX /utf-8)
else()
	target_compile_options(kbe_test_profile_warning_limiter PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

add_test(NAME performance.profile_warning_limiter COMMAND kbe_test_profile_warning_limiter)
set_tests_properties(performance.profile_warning_limiter PROPERTIES
	LABELS "common;cxx;unit;portable;performance"
	PASS_REGULAR_EXPRESSION "PROFILE_WARNING_LIMITER_TEST_PASS"
)

add_executable(kbe_test_message_processing_metrics message_processing_metrics.cpp)
target_include_directories(kbe_test_message_processing_metrics PRIVATE
	"${CMAKE_SOURCE_DIR}"
	"${CMAKE_SOURCE_DIR}/lib"
)
set_target_properties(kbe_test_message_processing_metrics PROPERTIES FOLDER "Tests/Common")

if(MSVC)
	target_compile_options(kbe_test_message_processing_metrics PRIVATE /W4 /WX /utf-8)
else()
	target_compile_options(kbe_test_message_processing_metrics PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

add_test(NAME performance.message_processing_metrics COMMAND kbe_test_message_processing_metrics)
set_tests_properties(performance.message_processing_metrics PROPERTIES
	LABELS "network;cxx;unit;portable;performance"
	PASS_REGULAR_EXPRESSION "MESSAGE_PROCESSING_METRICS_TEST_PASS"
)

add_executable(kbe_test_script_stage_metrics script_stage_metrics.cpp)
target_include_directories(kbe_test_script_stage_metrics PRIVATE
	"${CMAKE_SOURCE_DIR}"
	"${CMAKE_SOURCE_DIR}/lib"
)
set_target_properties(kbe_test_script_stage_metrics PROPERTIES FOLDER "Tests/Common")

if(MSVC)
	target_compile_options(kbe_test_script_stage_metrics PRIVATE /W4 /WX /utf-8)
else()
	target_compile_options(kbe_test_script_stage_metrics PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

add_test(NAME performance.script_stage_metrics COMMAND kbe_test_script_stage_metrics)
set_tests_properties(performance.script_stage_metrics PROPERTIES
	LABELS "baseapp;cellapp;cxx;unit;portable;performance"
	PASS_REGULAR_EXPRESSION "SCRIPT_STAGE_METRICS_TEST_PASS"
)

add_executable(kbe_test_transfer_metrics debug_helper_stubs.cpp transfer_metrics.cpp)
target_include_directories(kbe_test_transfer_metrics PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(kbe_test_transfer_metrics PRIVATE common)
set_target_properties(kbe_test_transfer_metrics PROPERTIES FOLDER "Tests/Common")

if(MSVC)
	target_compile_options(kbe_test_transfer_metrics PRIVATE /W4 /WX /utf-8)
else()
	target_compile_options(kbe_test_transfer_metrics PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

add_test(NAME cellapp.transfer_metrics COMMAND kbe_test_transfer_metrics)
set_tests_properties(cellapp.transfer_metrics PROPERTIES
	LABELS "cellapp;cxx;unit;portable;performance"
	PASS_REGULAR_EXPRESSION "TRANSFER_METRICS_TEST_PASS"
)

add_executable(kbe_test_witness_dirty_queue witness_dirty_queue.cpp)
target_include_directories(kbe_test_witness_dirty_queue PRIVATE
	"${CMAKE_SOURCE_DIR}"
	"${CMAKE_SOURCE_DIR}/lib"
)
set_target_properties(kbe_test_witness_dirty_queue PROPERTIES FOLDER "Tests/Common")

if(MSVC)
	target_compile_options(kbe_test_witness_dirty_queue PRIVATE /W4 /WX /utf-8)
else()
	target_compile_options(kbe_test_witness_dirty_queue PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

add_test(NAME cellapp.witness_dirty_queue COMMAND kbe_test_witness_dirty_queue)
set_tests_properties(cellapp.witness_dirty_queue PROPERTIES
	LABELS "cellapp;cxx;unit;portable;performance"
	PASS_REGULAR_EXPRESSION "WITNESS_DIRTY_QUEUE_TEST_PASS"
)

add_executable(kbe_test_witness_load_metrics witness_load_metrics.cpp)
target_include_directories(kbe_test_witness_load_metrics PRIVATE
	"${CMAKE_SOURCE_DIR}"
	"${CMAKE_SOURCE_DIR}/lib"
)
set_target_properties(kbe_test_witness_load_metrics PROPERTIES FOLDER "Tests/Common")

if(MSVC)
	target_compile_options(kbe_test_witness_load_metrics PRIVATE /W4 /WX /utf-8)
else()
	target_compile_options(kbe_test_witness_load_metrics PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

add_test(NAME cellapp.witness_load_metrics COMMAND kbe_test_witness_load_metrics)
set_tests_properties(cellapp.witness_load_metrics PROPERTIES
	LABELS "cellapp;cxx;unit;portable;performance"
	PASS_REGULAR_EXPRESSION "WITNESS_LOAD_METRICS_TEST_PASS"
)

add_executable(kbe_test_witness_volatile_budget witness_volatile_budget.cpp)
target_include_directories(kbe_test_witness_volatile_budget PRIVATE
	"${CMAKE_SOURCE_DIR}"
	"${CMAKE_SOURCE_DIR}/lib"
)
set_target_properties(kbe_test_witness_volatile_budget PROPERTIES FOLDER "Tests/Common")

if(MSVC)
	target_compile_options(kbe_test_witness_volatile_budget PRIVATE /W4 /WX /utf-8)
else()
	target_compile_options(kbe_test_witness_volatile_budget PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

add_test(NAME cellapp.witness_volatile_budget COMMAND kbe_test_witness_volatile_budget)
set_tests_properties(cellapp.witness_volatile_budget PROPERTIES
	LABELS "cellapp;cxx;unit;portable;performance"
	PASS_REGULAR_EXPRESSION "WITNESS_VOLATILE_BUDGET_TEST_PASS"
)

add_executable(kbe_test_navigation_path
	debug_helper_stubs.cpp
	debug_helper_lifecycle_stubs.cpp
	navigation_path.cpp
)
target_link_libraries(kbe_test_navigation_path PRIVATE navigation network)
set_target_properties(kbe_test_navigation_path PROPERTIES FOLDER "Tests/Common")
add_test(NAME navigation.detour_path COMMAND kbe_test_navigation_path)
set_tests_properties(navigation.detour_path PROPERTIES
	LABELS "navigation;cellapp;cxx;unit;portable"
	PASS_REGULAR_EXPRESSION "DETOUR_PATH_TEST_PASS"
)

add_executable(kbe_test_cellapp_placement cellapp_placement.cpp)
target_include_directories(kbe_test_cellapp_placement PRIVATE
	"${CMAKE_SOURCE_DIR}"
	"${CMAKE_SOURCE_DIR}/lib"
)
set_target_properties(kbe_test_cellapp_placement PROPERTIES FOLDER "Tests/Common")

if(MSVC)
	target_compile_options(kbe_test_cellapp_placement PRIVATE /W4 /WX /utf-8)
else()
	target_compile_options(kbe_test_cellapp_placement PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

add_test(NAME cellapp.placement COMMAND kbe_test_cellapp_placement)
set_tests_properties(cellapp.placement PROPERTIES
	LABELS "cellappmgr;cxx;unit;portable;performance"
	PASS_REGULAR_EXPRESSION "CELLAPP_PLACEMENT_TEST_PASS"
)

add_executable(kbe_test_baseapp_placement baseapp_placement.cpp)
target_include_directories(kbe_test_baseapp_placement PRIVATE
	"${CMAKE_SOURCE_DIR}"
	"${CMAKE_SOURCE_DIR}/lib"
)
set_target_properties(kbe_test_baseapp_placement PROPERTIES FOLDER "Tests/Common")

if(MSVC)
	target_compile_options(kbe_test_baseapp_placement PRIVATE /W4 /WX /utf-8)
else()
	target_compile_options(kbe_test_baseapp_placement PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

add_test(NAME baseapp.placement COMMAND kbe_test_baseapp_placement)
set_tests_properties(baseapp.placement PROPERTIES
	LABELS "baseappmgr;cxx;unit;portable;performance"
	PASS_REGULAR_EXPRESSION "BASEAPP_PLACEMENT_TEST_PASS"
)

add_executable(kbe_test_coordinate_system_near_insert
	debug_helper_stubs.cpp
	coordinate_system_near_insert.cpp
	${CMAKE_SOURCE_DIR}/server/cellapp/coordinate_node.cpp
	${CMAKE_SOURCE_DIR}/server/cellapp/coordinate_system.cpp
)
target_include_directories(kbe_test_coordinate_system_near_insert PRIVATE
	"${CMAKE_SOURCE_DIR}"
	"${CMAKE_SOURCE_DIR}/lib"
	"${CMAKE_SOURCE_DIR}/server/cellapp"
)
target_compile_definitions(kbe_test_coordinate_system_near_insert PRIVATE
	KBE_COORDINATE_SYSTEM_DISABLE_PROFILE
)
target_link_libraries(kbe_test_coordinate_system_near_insert PRIVATE common)
set_target_properties(kbe_test_coordinate_system_near_insert PROPERTIES FOLDER "Tests/Common")

if(MSVC)
	target_compile_options(kbe_test_coordinate_system_near_insert PRIVATE /W4 /WX /utf-8)
else()
	target_compile_options(kbe_test_coordinate_system_near_insert PRIVATE
		-Wall -Wextra -Wpedantic -Werror
	)
endif()

add_test(NAME cellapp.coordinate_system_near_insert
	COMMAND kbe_test_coordinate_system_near_insert
)
set_tests_properties(cellapp.coordinate_system_near_insert PROPERTIES
	LABELS "cellapp;cxx;unit;portable;performance"
	PASS_REGULAR_EXPRESSION "COORDINATE_SYSTEM_NEAR_INSERT_TEST_PASS"
)

add_executable(kbe_test_space_partitioning space_partitioning.cpp)
target_include_directories(kbe_test_space_partitioning PRIVATE
	"${CMAKE_SOURCE_DIR}/lib"
)
target_link_libraries(kbe_test_space_partitioning PRIVATE common)
set_target_properties(kbe_test_space_partitioning PROPERTIES FOLDER "Tests/Common")
if(MSVC)
	target_compile_options(kbe_test_space_partitioning PRIVATE /W4 /WX /utf-8)
else()
	target_compile_options(kbe_test_space_partitioning PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
add_test(NAME cellapp.space_partitioning_mode COMMAND kbe_test_space_partitioning)
set_tests_properties(cellapp.space_partitioning_mode PROPERTIES
	LABELS "cellapp;cellappmgr;cxx;unit;portable;protocol"
	PASS_REGULAR_EXPRESSION "SPACE_PARTITIONING_TEST_PASS"
)

add_executable(kbe_test_space_layout debug_helper_stubs.cpp space_layout.cpp)
target_include_directories(kbe_test_space_layout PRIVATE "${CMAKE_SOURCE_DIR}/lib")
target_link_libraries(kbe_test_space_layout PRIVATE common)
set_target_properties(kbe_test_space_layout PROPERTIES FOLDER "Tests/Common")
if(MSVC)
	target_compile_options(kbe_test_space_layout PRIVATE /W4 /WX /utf-8)
else()
	target_compile_options(kbe_test_space_layout PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
add_test(NAME cellapp.space_layout COMMAND kbe_test_space_layout)
set_tests_properties(cellapp.space_layout PROPERTIES
	LABELS "cellapp;cellappmgr;cxx;unit;portable;protocol"
	PASS_REGULAR_EXPRESSION "SPACE_LAYOUT_TEST_PASS"
)

add_executable(kbe_test_cell_process
	debug_helper_stubs.cpp
	cell_process.cpp
	"${CMAKE_SOURCE_DIR}/lib/server/cell_process_message.cpp"
	"${CMAKE_SOURCE_DIR}/lib/server/cell_process_watch.cpp"
)
target_include_directories(kbe_test_cell_process PRIVATE "${CMAKE_SOURCE_DIR}/lib")
target_link_libraries(kbe_test_cell_process PRIVATE common)
set_target_properties(kbe_test_cell_process PROPERTIES FOLDER "Tests/Common")
add_test(NAME cellappmgr.cell_process COMMAND kbe_test_cell_process)
set_tests_properties(cellappmgr.cell_process PROPERTIES
	LABELS "cellappmgr;machine;cxx;unit;protocol"
	PASS_REGULAR_EXPRESSION "CELL_PROCESS_TEST_PASS"
)

add_executable(kbe_test_cell_archive debug_helper_stubs.cpp cell_archive.cpp)
target_link_libraries(kbe_test_cell_archive PRIVATE common)
set_target_properties(kbe_test_cell_archive PROPERTIES FOLDER "Tests/Common")
if(MSVC)
	target_compile_options(kbe_test_cell_archive PRIVATE /W4 /WX /utf-8)
else()
	target_compile_options(kbe_test_cell_archive PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
add_test(NAME baseapp.cell_archive COMMAND kbe_test_cell_archive)
set_tests_properties(baseapp.cell_archive PROPERTIES
	LABELS "baseapp;cellapp;cxx;unit;portable;protocol"
	PASS_REGULAR_EXPRESSION "CELL_ARCHIVE_TEST_PASS"
)

# 自动收集本目录的测试程序，避免新增 CTest 后忘记同步聚合目标，导致 CI 只注册测试却没有生成可执行文件。
get_property(_kbe_common_test_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
list(FILTER _kbe_common_test_targets INCLUDE REGEX "^kbe_test_")
add_custom_target(kbe_common_tests DEPENDS ${_kbe_common_test_targets})
set_target_properties(kbe_common_tests PROPERTIES FOLDER "Tests/Common")
