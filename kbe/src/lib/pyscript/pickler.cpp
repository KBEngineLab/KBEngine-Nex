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


#include "pickler.h"
#include "helper/profile.h"

namespace KBEngine{ namespace script {

PyObject* Pickler::picklerMethod_ = NULL;
PyObject* Pickler::unPicklerMethod_ = NULL;
PyObject* Pickler::pyPickleFuncTableModule_ = NULL;
bool Pickler::isInit = false;


//-------------------------------------------------------------------------------------
bool Pickler::initialize(void)
{
	if (isInit)
		return true;

	PyObject* cPickleModule = PyImport_ImportModule("pickle");

	if (cPickleModule)
	{
		picklerMethod_ = PyObject_GetAttrString(cPickleModule, "dumps");
		unPicklerMethod_ = PyObject_GetAttrString(cPickleModule, "loads");
		Py_DECREF(cPickleModule);

		if (!picklerMethod_)
		{
			ERROR_MSG("Pickler::initialize: get dumps error!\n");
			SCRIPT_ERROR_CHECK();
			finalise();
			return false;
		}

		if (!unPicklerMethod_)
		{
			ERROR_MSG("Pickler::init: get loads error!\n");
			SCRIPT_ERROR_CHECK();
			finalise();
			return false;
		}
	}
	else
	{
		ERROR_MSG("Pickler::initialize: can't import pickle!\n");
		SCRIPT_ERROR_CHECK();
		finalise();
		return false;
	}

	// 自定义类从 sys.modules 查找反序列化函数，注册时必须使用同一个模块。
	pyPickleFuncTableModule_ = PyImport_AddModuleRef("_upf");
	if (!pyPickleFuncTableModule_)
	{
		SCRIPT_ERROR_CHECK();
		finalise();
		return false;
	}

	isInit = true;
	return true;
}

//-------------------------------------------------------------------------------------
void Pickler::finalise(void)
{
	isInit = false;
	Py_CLEAR(picklerMethod_);
	Py_CLEAR(unPicklerMethod_);
	Py_CLEAR(pyPickleFuncTableModule_);
}

//-------------------------------------------------------------------------------------
PyObject* Pickler::getUnpickleFunc(const char* funcName)
{ 
	PyObject* pyfunc = PyObject_GetAttrString(pyPickleFuncTableModule_, funcName); 
	if(pyfunc == NULL)
	{
		SCRIPT_ERROR_CHECK();
	}

	return pyfunc;
}

//-------------------------------------------------------------------------------------
std::string Pickler::pickle(PyObject* pyobj)
{
	AUTO_SCOPED_PROFILE("pickle");

	// Python 3.14 起默认协议为 5，存档和跨进程消息继续沿用 3.12 的协议 4。
	return pickleWithProtocol(pyobj, 4);
}

//-------------------------------------------------------------------------------------
std::string Pickler::pickle(PyObject* pyobj, int8 protocol)
{
	AUTO_SCOPED_PROFILE("pickleEx");
	return pickleWithProtocol(pyobj, protocol);
}

//-------------------------------------------------------------------------------------
std::string Pickler::pickleWithProtocol(PyObject* pyobj, int8 protocol)
{
	std::string result;
	if (!tryPickle(pyobj, result, protocol))
		SCRIPT_ERROR_CHECK();
	return result;
}

bool Pickler::tryPickle(PyObject* pyobj, std::string& out, int8 protocol)
{
	PyObject* pyRet = PyObject_CallFunction(picklerMethod_, "Oi", pyobj, protocol);
	if (!pyRet)
		return false;
	char* data;
	Py_ssize_t size;
	if (PyBytes_AsStringAndSize(pyRet, &data, &size) < 0)
	{
		Py_DECREF(pyRet);
		return false;
	}
	out.assign(data, size);
	Py_DECREF(pyRet);
	return true;
}

//-------------------------------------------------------------------------------------
PyObject* Pickler::unpickle(const std::string& str)
{
	AUTO_SCOPED_PROFILE("unpickle");

	PyObject* pyRet = PyObject_CallFunction(unPicklerMethod_,
		"y#", str.data(), static_cast<Py_ssize_t>(str.size()));
	
	if (!pyRet)
	{
		std::string buff;
		for (size_t i = 0; i < str.length(); ++i)
		{
			if ((uchar)str[i] >= 32 && (uchar)str[i] <= 126)
				buff += str[i];
			else
				buff += fmt::format("\\x{:02x}", (uchar)str[i]);
		}

		ERROR_MSG(fmt::format("Pickler::unpickle: failed to unpickle[{}] len={}.\n",
			buff, str.length()));
	}
	
	SCRIPT_ERROR_CHECK();
	return pyRet;	
}

//-------------------------------------------------------------------------------------
void Pickler::registerUnpickleFunc(PyObject* pyFunc, const char* funcName)
{
	if(PyObject_SetAttrString(pyPickleFuncTableModule_, funcName, pyFunc) == -1)
	{
		SCRIPT_ERROR_CHECK();
		return;
	}
}

//-------------------------------------------------------------------------------------

}
}
