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


#include "scriptstderr.h"
#include "scriptstdouterr.h"

#ifndef CODE_INLINE
#include "scriptstderr.inl"
#endif

namespace KBEngine{ namespace script{

SCRIPT_METHOD_DECLARE_BEGIN(ScriptStdErr)
SCRIPT_METHOD_DECLARE("write",				write,				METH_VARARGS,			0)	
SCRIPT_METHOD_DECLARE("flush",				flush,				METH_VARARGS,			0)	
SCRIPT_METHOD_DECLARE_END()

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Winvalid-offsetof"
#endif
SCRIPT_MEMBER_DECLARE_BEGIN(ScriptStdErr)
SCRIPT_MEMBER_DECLARE("softspace",			softspace_,			Py_T_CHAR,				0,			0)
SCRIPT_MEMBER_DECLARE_END()
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

SCRIPT_GETSET_DECLARE_BEGIN(ScriptStdErr)
SCRIPT_GETSET_DECLARE_END()
SCRIPT_INIT(ScriptStdErr, 0, 0, 0, 0, 0)									

//-------------------------------------------------------------------------------------
ScriptStdErr::ScriptStdErr(ScriptStdOutErr* pScriptStdOutErr):
ScriptObject(getScriptType(), false),
softspace_(0),
old_stdobj_(NULL),
isInstall_(false),
pScriptStdOutErr_(pScriptStdOutErr)
{
}

//-------------------------------------------------------------------------------------
ScriptStdErr::~ScriptStdErr()
{
}

//-------------------------------------------------------------------------------------
bool ScriptStdErr::install(void)
{
	PyObject* sysModule = PyImport_ImportModule("sys");
	if (!sysModule)
	{
		ERROR_MSG("ScriptStdErr: Failed to import sys module\n");
		return false;
	}
	

	old_stdobj_ = PyObject_GetAttrString(sysModule, "stderr");
	if (!old_stdobj_)
	{
		Py_DECREF(sysModule);
		return false;
	}

	if (PyObject_SetAttrString(sysModule, "stderr", (PyObject *)this) != 0)
	{
		Py_DECREF(old_stdobj_);
		old_stdobj_ = NULL;
		Py_DECREF(sysModule);
		return false;
	}

	isInstall_ = true;
	Py_DECREF(sysModule);
	return true;	
}

//-------------------------------------------------------------------------------------
bool ScriptStdErr::uninstall(void)
{
	PyObject* sysModule = PyImport_ImportModule("sys");
	if (!sysModule)
	{
		ERROR_MSG("ScriptStdErr: Failed to import sys module\n");
		return false;
	}

	if (old_stdobj_)
	{
		if (PyObject_SetAttrString(sysModule, "stderr", old_stdobj_) != 0)
		{
			Py_DECREF(sysModule);
			return false;
		}

		Py_DECREF(old_stdobj_);
		old_stdobj_ = NULL;
	}

	Py_DECREF(sysModule);
	isInstall_ = false;
	return true;	
}

//-------------------------------------------------------------------------------------
PyObject* ScriptStdErr::__py_write(PyObject* self, PyObject *args)
{
	PyObject* pyText = NULL;
	bool ownsText = false;

	if (!PyArg_ParseTuple(args, "O", &pyText))
	{
		ERROR_MSG("ScriptStdErr::write: Bad args\n");
		return NULL;
	}

	if (!PyUnicode_Check(pyText))
	{
		pyText = PyUnicode_FromObject(pyText);
		ownsText = true;
		if (!pyText)
		{
			ERROR_MSG("ScriptStdErr::write: failed to convert text to unicode\n");
			return NULL;
		}
	}

	Py_ssize_t size = 0;
	const char* sdata = PyUnicode_AsUTF8AndSize(pyText, &size);
	if (!sdata)
	{
		ERROR_MSG("ScriptStdErr::write: failed to read utf-8 text\n");
		if (ownsText)
			Py_DECREF(pyText);
		return NULL;
	}
		
	static_cast<ScriptStdErr*>(self)->pScriptStdOutErr()->error_msg(sdata, static_cast<uint32>(size));

	if (ownsText)
		Py_DECREF(pyText);
	S_Return;
}

//-------------------------------------------------------------------------------------
PyObject* ScriptStdErr::__py_flush(PyObject* self, PyObject *args)
{
	static_cast<ScriptStdErr*>(self)->pScriptStdOutErr()->flush_error();
	S_Return;
}

//-------------------------------------------------------------------------------------

}
}
