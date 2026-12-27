#pragma once

#include "server/callbackmgr.h"

namespace KBEngine
{
// 在进入脚本前按来源取走回调，重入或重复回包都不能再次调用。网络保留原 DBID，
// 只有脚本层将取不到实体引用的结果规范为 (None, 0, False)。
inline bool dispatchDBIDCallback(PY_CALLBACKMGR& callbacks, CALLBACK_ID id,
	const CallbackSourceContext& source, PyObject* entity, DBID dbid, bool wasActive)
{
	if (!id)
		return false;
	PyObjectPtr callback = callbacks.take(id, source);
	if (!callback)
		return false;

	const bool valid = entity && entity != Py_None;
	PyObject* result = PyObject_CallFunction(callback.get(), "OKO", valid ? entity : Py_None,
		static_cast<unsigned long long>(valid ? dbid : 0), valid && wasActive ? Py_True : Py_False);
	if (result)
		Py_DECREF(result);
	else
		PyErr_PrintEx(0);
	return true;
}
}
