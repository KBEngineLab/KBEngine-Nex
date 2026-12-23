#pragma once

#include "common/common.h"
#include "common/runtime_health.h"
#include "helper/watcher.h"

namespace KBEngine
{
// 构建与进程身份必须由提供指标的进程自己报告，避免控制器猜测二进制版本。
inline void initializeRuntimeWatcher(const char* pythonVersion)
{
	static const std::string build(KBE_CONFIG);
	static const std::string python(pythonVersion);
	static const std::string component(COMPONENT_NAME_EX(g_componentType));
	WATCH_OBJECT("runtime/build", build);
	WATCH_OBJECT("runtime/python", python);
	WATCH_OBJECT("runtime/component", component);
	WATCH_OBJECT("runtime/cid", +[]() { return g_componentID; });
	WATCH_OBJECT("runtime/pid", &KBEngine::getProcessPID);
	WATCH_OBJECT("runtime/unknownMessages", +[]() { return RuntimeHealth::unknownMessages.load(std::memory_order_relaxed); });
	WATCH_OBJECT("runtime/sendBackpressure", +[]() { return RuntimeHealth::sendBackpressure.load(std::memory_order_relaxed); });
	WATCH_OBJECT("runtime/sendFailures", +[]() { return RuntimeHealth::sendFailures.load(std::memory_order_relaxed); });
	WATCH_OBJECT("runtime/pythonExceptions", +[]() { return RuntimeHealth::pythonExceptions.load(std::memory_order_relaxed); });
}
}
