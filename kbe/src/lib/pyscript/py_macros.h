/*
This source file is part of KBEngine
For the latest info, see http://www.kbengine.org/

Copyright (c) 2008-2018 KBEngine.

KBEngine is free software: you can redistribute it and/or modify
it under the terms of the GNU Lesser General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

KBEngine is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU Lesser General Public License for more details.
 
You should have received a copy of the GNU Lesser General Public License
along with KBEngine.  If not, see <http://www.gnu.org/licenses/>.
*/

#ifndef _PY_MACROS_H
#define _PY_MACROS_H

#include "common/common.h"
#include "helper/debug_helper.h"
#include "server/asyncio_helper.h"
#include "py_binding.h"
#include <cstring>

namespace KBEngine{ namespace script{

/** 定义暴露给脚本的方法宏
*/
#define SCRIPT_METHOD_DECLARE_BEGIN(CLASS)													bool CLASS::_##CLASS##_py_installed = false; PyMethodDef CLASS::_##CLASS##_scriptMethods[] = {
#define TEMPLATE_SCRIPT_METHOD_DECLARE_BEGIN(TEMPLATE_HEADER, TEMPLATE_CLASS, CLASSNAME)	TEMPLATE_HEADER bool TEMPLATE_CLASS::_##CLASSNAME##_py_installed = false;  TEMPLATE_HEADER PyMethodDef TEMPLATE_CLASS::_##CLASSNAME##_scriptMethods[] = {
#define SCRIPT_METHOD_DECLARE(METHOD_NAME, METHOD_FUNC, FLAGS, DOC)							{METHOD_NAME, (PyCFunction)&__py_##METHOD_FUNC, FLAGS, DOC},
#define SCRIPT_DIRECT_METHOD_DECLARE(METHOD_NAME, METHOD_FUNC, FLAGS, DOC)					{METHOD_NAME, (PyCFunction)&METHOD_FUNC, FLAGS, DOC},
#define SCRIPT_METHOD_DECLARE_END()															{0, 0, 0, 0}};

#define SCRIPT_NOARGS_METHOD(NAME, FUNC) \
	{NAME, (PyCFunction)&KBEngine::script::noArgs<ThisClass, &ThisClass::FUNC>, METH_NOARGS, nullptr},
#define SCRIPT_TYPED_METHOD(NAME, FUNC, SIG) \
	{NAME, (PyCFunction)&KBEngine::script::TypedMethod<&ThisClass::FUNC, KBEngine::script::sig::SIG>::call, \
		METH_FASTCALL | METH_KEYWORDS, nullptr},
#define SCRIPT_FAST_METHOD(NAME, FUNC) \
	{NAME, (PyCFunction)&KBEngine::script::fastCall<&FUNC>, METH_FASTCALL | METH_KEYWORDS, nullptr},
#define APPEND_SCRIPT_FAST_METHOD(MODULE, NAME, FUNC) \
	APPEND_SCRIPT_MODULE_METHOD(MODULE, NAME, KBEngine::script::fastCall<&FUNC>, METH_FASTCALL | METH_KEYWORDS, 0)

// 向模块追加方法
#define APPEND_SCRIPT_MODULE_METHOD(MODULE, NAME, FUNC, FLAGS, SELF)						\
	static PyMethodDef __pymethod_##NAME = {#NAME, (PyCFunction) FUNC, FLAGS, NULL};		\
	if(PyModule_Add(MODULE, #NAME, PyCFunction_New(&__pymethod_##NAME, SELF)) != 0)			\
	{																						\
		SCRIPT_ERROR_CHECK();																\
		ERROR_MSG("append " #NAME " to pyscript error!\n");									\
	}																						\
	
/** 定义暴露给脚本的属性宏
*/
#define SCRIPT_MEMBER_DECLARE_BEGIN(CLASS)													PyMemberDef CLASS::_##CLASS##_scriptMembers[] =	{
#define TEMPLATE_SCRIPT_MEMBER_DECLARE_BEGIN(TEMPLATE_HEADER, TEMPLATE_CLASS, CLASSNAME)	TEMPLATE_HEADER PyMemberDef TEMPLATE_CLASS::_##CLASSNAME##_scriptMembers[] =	{
#define SCRIPT_MEMBER_DECLARE(MEMBER_NAME, MEMBER_REF, MEMBER_TYPE, FLAGS, DOC)				{const_cast<char*>(MEMBER_NAME), MEMBER_TYPE, offsetof(ThisClass, MEMBER_REF), FLAGS, DOC},
#define SCRIPT_MEMBER_DECLARE_END()															{0, 0, 0, 0, 0}};

/** 定义暴露给脚本的getset属性宏
*/
#define SCRIPT_GETSET_DECLARE_BEGIN(CLASS)													PyGetSetDef CLASS::_##CLASS##_scriptGetSeters[] =	{
#define TEMPLATE_SCRIPT_GETSET_DECLARE_BEGIN(TEMPLATE_HEADER, TEMPLATE_CLASS, CLASSNAME)	TEMPLATE_HEADER PyGetSetDef TEMPLATE_CLASS::_##CLASSNAME##_scriptGetSeters[] =	{
#define SCRIPT_GETSET_DECLARE(NAME, GET, SET, DOC, CLOSURE)									{const_cast<char*>(NAME), (getter)__pyget_##GET, (setter)__pyset_##SET, DOC, CLOSURE},
#define SCRIPT_GET_DECLARE(NAME, GET, DOC, CLOSURE)											{const_cast<char*>(NAME), (getter)__pyget_##GET, (setter)__py_readonly_descr, DOC, const_cast<char*>(NAME)},
#define SCRIPT_SET_DECLARE(NAME, SET, DOC, CLOSURE)											{const_cast<char*>(NAME), (getter)__pyset_##SET, (setter)__py_writeonly_descr, DOC, const_cast<char*>(NAME)},
#define SCRIPT_GETSET_DECLARE_END()															{0, 0, 0, 0, 0}};

//-----------------------------------------------------------------------------------------------------------
/* 声明一个脚本get方法 */
#define DECLARE_PY_GET_MOTHOD(MNAME)												\
	PyObject* MNAME();																\
	static PyObject* __pyget_##MNAME(PyObject *self, void *closure)					\
	{																				\
		return static_cast<ThisClass*>(self)->MNAME();								\
	}																				\


/* 声明一个脚本set方法 */
#define DECLARE_PY_SET_MOTHOD(MNAME)												\
	int MNAME(PyObject *value);														\
	static int __pyset_##MNAME(PyObject *self,										\
									PyObject *value, void *closure)					\
	{																				\
		return static_cast<ThisClass*>(self)->MNAME(value);							\
	}																				\

/* 声明一个脚本getset方法 */
#define DECLARE_PY_GETSET_MOTHOD(GETNAME, SETNAME)									\
	DECLARE_PY_GET_MOTHOD(GETNAME)													\
	DECLARE_PY_SET_MOTHOD(SETNAME)													\

//-----------------------------------------------------------------------------------------------------------
//-----------------------------------------------------------------------------------------------------------
// 每次按名称取一次绑定方法，避免重复触发描述符，也不跨脚本重载持有旧方法。
inline PyObject* findScriptCallback(PyObject* object, const char* name, bool required)
{
	if (!object)
	{
		ERROR_MSG(fmt::format("call {}, OBJ is NULL!\n", name));
		return nullptr;
	}

	PyObject* callback = nullptr;
	const int found = PyObject_GetOptionalAttrString(object, name, &callback);
	if (found > 0)
		return callback;
	if (found == 0 && !required)
		return nullptr;
	if (found == 0)
		PyErr_Format(PyExc_AttributeError, "'%s' object has no attribute '%s'", Py_TYPE(object)->tp_name, name);
	PyErr_PrintEx(0);
	return nullptr;
}

template<typename... Args>
inline PyObject* invokeScriptCallback(PyObject* callback, const char* format, Args... args)
{
	return PyObject_CallFunction(callback, format, args...);
}

inline PyObject* invokeScriptCallback(PyObject* callback, const char* format, PyObject* arg)
{
	// CPython 的 "O" 会将单个元组展开成位置参数，不能将此情形改成传入一个元组。
	if (arg && !PyTuple_Check(arg) && format && std::strcmp(format, "O") == 0)
		return PyObject_CallOneArg(callback, arg);
	return PyObject_CallFunction(callback, format, arg);
}

inline PyObject* invokeScriptCallback(PyObject* callback, const char* format, PyObject* first, PyObject* second)
{
	if (first && second && format && std::strcmp(format, "OO") == 0)
	{
		// 为绑定方法的 self 预留一个槽，参数仅在本次同步调用期间借用。
		PyObject* stack[] = { nullptr, first, second };
		return PyObject_Vectorcall(callback, stack + 1, 2 | PY_VECTORCALL_ARGUMENTS_OFFSET, nullptr);
	}
	return PyObject_CallFunction(callback, format, first, second);
}

inline void finishScriptCallback(PyObject* callback, PyObject* result)
{
	Py_DECREF(callback);
	if (!result)
	{
		PyErr_PrintEx(0);
		return;
	}
	AsyncioHelper::submitCoroutine(result);
	Py_DECREF(result);
}

// 参数表达式仍在找到方法后才求值，避免缺少可选回调时创建临时 Python 对象。
#define KBE_CALL_SCRIPT_CALLBACK(OBJ, NAME, GETERROR, CALL) \
	do { \
		if (PyObject* kbeCallback = ::KBEngine::script::findScriptCallback(OBJ, NAME, GETERROR)) \
			::KBEngine::script::finishScriptCallback(kbeCallback, CALL); \
	} while (false)

#define SCRIPT_OBJECT_CALL_ARGS0(OBJ, NAME, GETERROR) \
	KBE_CALL_SCRIPT_CALLBACK(OBJ, NAME, GETERROR, PyObject_CallNoArgs(kbeCallback))
#define SCRIPT_OBJECT_CALL_ARGS1(OBJ, NAME, FORMAT, A, GETERROR) \
	KBE_CALL_SCRIPT_CALLBACK(OBJ, NAME, GETERROR, ::KBEngine::script::invokeScriptCallback(kbeCallback, FORMAT, A))
#define SCRIPT_OBJECT_CALL_ARGS2(OBJ, NAME, FORMAT, A, B, GETERROR) \
	KBE_CALL_SCRIPT_CALLBACK(OBJ, NAME, GETERROR, ::KBEngine::script::invokeScriptCallback(kbeCallback, FORMAT, A, B))
#define SCRIPT_OBJECT_CALL_ARGS3(OBJ, NAME, FORMAT, A, B, C, GETERROR) \
	KBE_CALL_SCRIPT_CALLBACK(OBJ, NAME, GETERROR, PyObject_CallFunction(kbeCallback, FORMAT, A, B, C))
#define SCRIPT_OBJECT_CALL_ARGS4(OBJ, NAME, FORMAT, A, B, C, D, GETERROR) \
	KBE_CALL_SCRIPT_CALLBACK(OBJ, NAME, GETERROR, PyObject_CallFunction(kbeCallback, FORMAT, A, B, C, D))
#define SCRIPT_OBJECT_CALL_ARGS5(OBJ, NAME, FORMAT, A, B, C, D, E, GETERROR) \
	KBE_CALL_SCRIPT_CALLBACK(OBJ, NAME, GETERROR, PyObject_CallFunction(kbeCallback, FORMAT, A, B, C, D, E))

}
}
#endif
