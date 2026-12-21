#pragma once

#include "pyscript/kbe_python.h"

// 只从已部署的两个目录加载模块，避免本机 Python 环境掩盖部署缺失。
inline void initializeTestPython(char** argv)
{
	PyConfig config;
	PyConfig_InitIsolatedConfig(&config);
	config.site_import = 0;
	config.write_bytecode = 0;
	config.module_search_paths_set = 1;
	PyStatus status = PyConfig_SetBytesArgv(&config, 3, argv);
	if (!PyStatus_Exception(status))
		status = PyWideStringList_Append(&config.module_search_paths, config.argv.items[1]);
	if (!PyStatus_Exception(status))
		status = PyWideStringList_Append(&config.module_search_paths, config.argv.items[2]);
	if (!PyStatus_Exception(status))
		status = Py_InitializeFromConfig(&config);
	PyConfig_Clear(&config);
	if (PyStatus_Exception(status))
		Py_ExitStatusException(status);
}
