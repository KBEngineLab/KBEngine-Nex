#ifndef KBE_COMPONENT_LOOKUP_H
#define KBE_COMPONENT_LOOKUP_H

#include "scriptdef_module.h"

namespace KBEngine { namespace ComponentLookup {

inline bool parse(PyObject* args, const char*& name, int& all)
{
	all = 0;
	return PyArg_ParseTuple(args, "s|p:getComponent", &name, &all) != 0;
}

// 按类型匹配，按挂载名取值。同类型的多个挂载必须保留各自的实例或代理。
template<class T>
std::vector<T*> find(const std::string& name, PyObject* owner, ScriptDefModule* module, COMPONENT_TYPE side)
{
	std::vector<T*> found;
	for (const auto& mount : module->getComponentDescrs())
	{
		const auto component = mount.second;
		if (name != component->getName())
			continue;
		if (!(side == BASEAPP_TYPE ? component->hasBase() :
			side == CELLAPP_TYPE ? component->hasCell() : component->hasClient()))
			continue;

		PyObject* value = PyObject_GetAttrString(owner, mount.first.c_str());
		if (!value)
		{
			// 初始化期间挂载可能尚未就绪，其他脚本异常必须交还调用者。
			if (PyErr_ExceptionMatches(PyExc_AttributeError))
			{
				PyErr_Clear();
				continue;
			}
			for (auto item : found)
				Py_DECREF(item);
			return {};
		}
		if (PyObject_TypeCheck(value, T::getScriptType()))
			found.push_back(static_cast<T*>(value));
		else
			Py_DECREF(value);
	}
	return found;
}

// GetAttr 返回新引用。单结果只转交第一项，元组则接管所有项。
template<class T>
PyObject* result(const std::vector<T*>& found, bool all)
{
	if (PyErr_Occurred())
		return nullptr;
	if (!all)
	{
		if (found.empty())
			Py_RETURN_NONE;
		for (size_t i = 1; i < found.size(); ++i)
			Py_DECREF(found[i]);
		return found.front();
	}
	PyObject* tuple = PyTuple_New(static_cast<Py_ssize_t>(found.size()));
	if (!tuple)
	{
		for (auto item : found)
			Py_DECREF(item);
		return nullptr;
	}
	for (size_t i = 0; i < found.size(); ++i)
		PyTuple_SET_ITEM(tuple, static_cast<Py_ssize_t>(i), found[i]);
	return tuple;
}

} }
#endif
