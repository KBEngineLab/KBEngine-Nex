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
#include "py_memorystream.h"
#include "py_gc.h"
#include <cmath>
#include <limits>

#ifndef CODE_INLINE
#include "py_memorystream.inl"
#endif

namespace KBEngine{ namespace script{

PySequenceMethods PyMemoryStream::seqMethods =
{
	seq_length,		// inquiry sq_length;				len(x)
	0,				// binaryfunc sq_concat;			x + y
	0,				// intargfunc sq_repeat;			x * n
	0,				// intargfunc sq_item;				x[i]
	0,				//seq_slice,				// intintargfunc sq_slice;			x[i:j]
	0,				// intobjargproc sq_ass_item;		x[i] = v
	0,				//seq_ass_slice,			// intintobjargproc sq_ass_slice;	x[i:j] = v
	0,				// objobjproc sq_contains;			v in x
	0,				// binaryfunc sq_inplace_concat;	x += y
	0				// intargfunc sq_inplace_repeat;	x *= n
};

SCRIPT_METHOD_DECLARE_BEGIN(PyMemoryStream)
SCRIPT_METHOD_DECLARE("append",				append,			METH_VARARGS, 0)
SCRIPT_METHOD_DECLARE("pop",				pop,			METH_VARARGS, 0)
SCRIPT_METHOD_DECLARE("bytes",				bytes,			METH_VARARGS, 0)
SCRIPT_METHOD_DECLARE("rpos",				rpos,			METH_VARARGS, 0)
SCRIPT_METHOD_DECLARE("wpos",				wpos,			METH_VARARGS, 0)
SCRIPT_METHOD_DECLARE("fill",				fill,			METH_VARARGS, 0)
SCRIPT_METHOD_DECLARE("__reduce_ex__",		reduce_ex__,	METH_VARARGS, 0)
SCRIPT_METHOD_DECLARE_END()

SCRIPT_MEMBER_DECLARE_BEGIN(PyMemoryStream)
SCRIPT_MEMBER_DECLARE_END()

SCRIPT_GETSET_DECLARE_BEGIN(PyMemoryStream)
SCRIPT_GETSET_DECLARE_END()
SCRIPT_INIT(PyMemoryStream, 0, &PyMemoryStream::seqMethods, 0, 0, 0)		
	
//-------------------------------------------------------------------------------------
PyMemoryStream::PyMemoryStream(PyTypeObject* pyType, bool isInitialised, bool readonly):
ScriptObject(pyType, isInitialised),
readonly_(readonly)
{
	// 所有构造路径都必须参与同一追踪协议，确保统一析构不会产生负计数。
	// Every construction path must join the same tracing protocol so unified destruction can never produce a negative count.
	script::PyGC::incTracing("MemoryStream");
}

//-------------------------------------------------------------------------------------
PyMemoryStream::PyMemoryStream(std::string& strDictInitData, bool readonly) :
ScriptObject(getScriptType(), false),
readonly_(readonly)
{
	initialize(strDictInitData);
	script::PyGC::incTracing("MemoryStream");
}

//-------------------------------------------------------------------------------------
PyMemoryStream::PyMemoryStream(PyObject* pyDictInitData, bool readonly) :
ScriptObject(getScriptType(), false),
readonly_(readonly)
{
	initialize(pyDictInitData);
	script::PyGC::incTracing("MemoryStream");
}

//-------------------------------------------------------------------------------------
PyMemoryStream::PyMemoryStream(MemoryStream* streamInitData, bool readonly) :
ScriptObject(getScriptType(), false),
readonly_(readonly)
{
	initialize(streamInitData);
	script::PyGC::incTracing("MemoryStream");
}

//-------------------------------------------------------------------------------------
PyMemoryStream::PyMemoryStream(bool readonly) :
ScriptObject(getScriptType(), false),
readonly_(readonly)
{
	initialize("");
	script::PyGC::incTracing("MemoryStream");
}

//-------------------------------------------------------------------------------------
PyMemoryStream::~PyMemoryStream()
{
	// 与构造计数严格配对，否则长时间运行时GC诊断会把已释放对象持续报告为泄漏。
	// Pair construction exactly so long-running GC diagnostics do not report released objects as persistent leaks.
	script::PyGC::decTracing("MemoryStream");
}

//-------------------------------------------------------------------------------------
void PyMemoryStream::initialize(std::string strDictInitData)
{
	if (strDictInitData.size() > 0)
		stream_.append(strDictInitData.data(), strDictInitData.size());
}

//-------------------------------------------------------------------------------------
void PyMemoryStream::initialize(PyObject* pyBytesInitData)
{
	char *buffer;
	Py_ssize_t length;

	if (PyBytes_AsStringAndSize(pyBytesInitData, &buffer, &length) < 0)
	{
		SCRIPT_ERROR_CHECK();
		return;
	}

	if (length > 0)
		stream_.append(buffer, length);
}

//-------------------------------------------------------------------------------------
void PyMemoryStream::initialize(MemoryStream* streamInitData)
{
	if (streamInitData)
		stream_ = *streamInitData;
}

//-------------------------------------------------------------------------------------
PyObject* PyMemoryStream::__py_reduce_ex__(PyObject* self, PyObject* protocol)
{
	PyMemoryStream* pPyMemoryStream = static_cast<PyMemoryStream*>(self);
	PyObject* args = PyTuple_New(2);
	PyObject* unpickleMethod = script::Pickler::getUnpickleFunc("MemoryStream");
	PyTuple_SET_ITEM(args, 0, unpickleMethod);
	PyObject* args1 = PyTuple_New(3);

	PyTuple_SET_ITEM(args1, 0, PyLong_FromSize_t(pPyMemoryStream->stream().rpos()));
	PyTuple_SET_ITEM(args1, 1, PyLong_FromSize_t(pPyMemoryStream->stream().wpos()));
	PyTuple_SET_ITEM(args1, 2, pPyMemoryStream->pyBytes());

	PyTuple_SET_ITEM(args, 1, args1);

	if (unpickleMethod == NULL){
		Py_DECREF(args);
		return NULL;
	}

	return args;
}

//-------------------------------------------------------------------------------------
PyObject* PyMemoryStream::__unpickle__(PyObject* self, PyObject* args)
{
	Py_ssize_t size = PyTuple_Size(args);
	if (size != 3)
	{
		ERROR_MSG("PyMemoryStream::__unpickle__: args is wrong! (size != 3)");
		S_Return;
	}

	PyObject* pyRpos = PyTuple_GET_ITEM(args, 0);
	PyObject* pyWpos = PyTuple_GET_ITEM(args, 1);

	PyObject* pybytes = PyTuple_GET_ITEM(args, 2);
	if (pybytes == NULL)
	{
		ERROR_MSG("PyMemoryStream::__unpickle__: args is wrong!");
		S_Return;
	}

	PyMemoryStream* pPyMemoryStream = new PyMemoryStream(pybytes);
	pPyMemoryStream->stream().rpos(PyLong_AsUnsignedLong(pyRpos));
	pPyMemoryStream->stream().wpos(PyLong_AsUnsignedLong(pyWpos));
	return pPyMemoryStream;
}

//-------------------------------------------------------------------------------------
void PyMemoryStream::onInstallScript(PyObject* mod)
{
	static PyMethodDef __unpickle__Method =
	{ "MemoryStream", (PyCFunction)&PyMemoryStream::__unpickle__, METH_VARARGS, 0 };

	PyObject* pyFunc = PyCFunction_New(&__unpickle__Method, NULL);
	script::Pickler::registerUnpickleFunc(pyFunc, "MemoryStream");
	Py_DECREF(pyFunc);
}

//-------------------------------------------------------------------------------------
PyObject* PyMemoryStream::py_new()
{
	return new PyMemoryStream();
}

//-------------------------------------------------------------------------------------
void PyMemoryStream::addToStream(MemoryStream* mstream)
{
	KBE_ASSERT(stream().size() <= static_cast<size_t>(std::numeric_limits<ArraySize>::max()));
	const ArraySize size = static_cast<ArraySize>(stream().size());

	(*mstream) << size;
	if(size > 0)
	{
		const ArraySize rpos = static_cast<ArraySize>(stream().rpos());
		const ArraySize wpos = static_cast<ArraySize>(stream().wpos());
		(*mstream) << rpos;
		(*mstream) << wpos;
		(*mstream).append(stream().data(), size);
	}
}

//-------------------------------------------------------------------------------------
void PyMemoryStream::createFromStream(MemoryStream* mstream)
{
	ArraySize size;
	ArraySize rpos, wpos;

	(*mstream) >> size;
	if(size > 0)
	{
		(*mstream) >> rpos;
		(*mstream) >> wpos;

		stream().append(mstream->data() + mstream->rpos(), size);
		stream().rpos(rpos);
		stream().wpos(wpos);

		mstream->read_skip(size);
	}
}

//-------------------------------------------------------------------------------------
PyObject* PyMemoryStream::tp_repr()
{
	PyObject* pybytes = this->pyBytes();
	PyObject* pyStr = PyObject_Str(pybytes);
	Py_DECREF(pybytes);
	return pyStr;
}

//-------------------------------------------------------------------------------------
PyObject* PyMemoryStream::tp_str()
{
	return tp_repr();
}

//-------------------------------------------------------------------------------------
Py_ssize_t PyMemoryStream::seq_length(PyObject* self)
{
	PyMemoryStream* seq = static_cast<PyMemoryStream*>(self);
	return seq->length();
}

//-------------------------------------------------------------------------------------
PyObject* PyMemoryStream::__py_bytes(PyObject* self, PyObject* args, PyObject* kwargs)
{
	PyMemoryStream* pyobj = static_cast<PyMemoryStream*>(self);
	return pyobj->pyBytes();
}

//-------------------------------------------------------------------------------------
// Python 转换失败时返回的数值也可能是合法数据，必须在缩窄和写入之前检查异常。
template<typename T, typename Value>
static PyObject* appendNumber(MemoryStream& stream, Value value, const char* type)
{
	if (PyErr_Occurred())
		return nullptr;
	if ((value < (std::numeric_limits<T>::lowest)() || value > (std::numeric_limits<T>::max)()) &&
		(std::numeric_limits<T>::is_integer || std::isfinite(value)))
	{
		PyErr_Format(PyExc_OverflowError, "MemoryStream.append: value out of range for %s", type);
		return nullptr;
	}
	stream << static_cast<T>(value);
	Py_RETURN_NONE;
}

PyObject* PyMemoryStream::__py_append(PyObject* self, PyObject* args, PyObject* kwargs)
{
	PyMemoryStream* pyobj = static_cast<PyMemoryStream*>(self);
	if(pyobj->readonly())
	{
		PyErr_Format(PyExc_AssertionError, "PyMemoryStream::append: read only!");
		return nullptr;
	}
	
	char* type;
	PyObject* pyVal = NULL;

	if (!PyArg_ParseTuple(args, "sO:append", &type, &pyVal))
		return nullptr;

	if(strcmp(type, "UINT8") == 0)
	{
		return appendNumber<uint8>(pyobj->stream(), PyLong_AsUnsignedLongLong(pyVal), type);
	}
	else if(strcmp(type, "UINT16") == 0)
	{
		return appendNumber<uint16>(pyobj->stream(), PyLong_AsUnsignedLongLong(pyVal), type);
	}
	else if(strcmp(type, "UINT32") == 0)
	{
		return appendNumber<uint32>(pyobj->stream(), PyLong_AsUnsignedLongLong(pyVal), type);
	}
	else if(strcmp(type, "UINT64") == 0)
	{
		return appendNumber<uint64>(pyobj->stream(), PyLong_AsUnsignedLongLong(pyVal), type);
	}
	else if(strcmp(type, "INT8") == 0)
	{
		return appendNumber<int8>(pyobj->stream(), PyLong_AsLongLong(pyVal), type);
	}
	else if(strcmp(type, "INT16") == 0)
	{
		return appendNumber<int16>(pyobj->stream(), PyLong_AsLongLong(pyVal), type);
	}
	else if(strcmp(type, "INT32") == 0)
	{
		return appendNumber<int32>(pyobj->stream(), PyLong_AsLongLong(pyVal), type);
	}
	else if(strcmp(type, "INT64") == 0)
	{
		return appendNumber<int64>(pyobj->stream(), PyLong_AsLongLong(pyVal), type);
	}
	else if(strcmp(type, "FLOAT") == 0)
	{
		return appendNumber<float>(pyobj->stream(), PyFloat_AsDouble(pyVal), type);
	}
	else if(strcmp(type, "DOUBLE") == 0)
	{
		return appendNumber<double>(pyobj->stream(), PyFloat_AsDouble(pyVal), type);
	}
	else if(strcmp(type, "STRING") == 0)
	{
		const char* s = PyUnicode_AsUTF8AndSize(pyVal, NULL);
		if (!s)
			return nullptr;
		pyobj->stream() << s;
	}
	else if(strcmp(type, "UNICODE") == 0)
	{
		Py_ssize_t size;
		const char* s = PyUnicode_AsUTF8AndSize(pyVal, &size);
		if(s == NULL)
			return nullptr;

		pyobj->stream().appendBlob(s, size);
	}
	else if(strcmp(type, "PYTHON") == 0 || strcmp(type, "PY_DICT") == 0
		 || strcmp(type, "PY_TUPLE") == 0  || strcmp(type, "PY_LIST") == 0)
	{
		std::string datas = Pickler::pickle(pyVal);
		if (datas.empty())
		{
			PyErr_SetString(PyExc_ValueError, "MemoryStream.append: pickle failed");
			return nullptr;
		}
		pyobj->stream().appendBlob(datas);
	}
	else if(strcmp(type, "BLOB") == 0)
	{
		if(!PyObject_TypeCheck(pyVal, PyMemoryStream::getScriptType()) && !PyBytes_Check(pyVal))
		{
			PyErr_Format(PyExc_TypeError, "PyMemoryStream::append: val is not BLOB!");
			return nullptr;
		}

		if(PyBytes_Check(pyVal))
		{
			char *buffer;
			Py_ssize_t length;
			
			if(PyBytes_AsStringAndSize(pyVal, &buffer, &length) < 0)
				return nullptr;

			pyobj->stream().appendBlob(buffer, length);
		}
		else
		{
			PyMemoryStream* obj = static_cast<PyMemoryStream*>(pyVal);
			pyobj->stream().appendBlob(&obj->stream());
		}
	}
	else
	{
		PyErr_Format(PyExc_TypeError, "PyMemoryStream::append: type %s no support!", type);
		return nullptr;
	}

	S_Return;	
}

//-------------------------------------------------------------------------------------
PyObject* PyMemoryStream::__py_pop(PyObject* self, PyObject* args, PyObject* kwargs)
{
	PyMemoryStream* pyobj = static_cast<PyMemoryStream*>(self);

	if(pyobj->readonly())
	{
		PyErr_Format(PyExc_AssertionError, "PyMemoryStream::pop: read only!");
		PyErr_PrintEx(0);
		S_Return;
	}

	Py_ssize_t argCount = PyTuple_Size(args);
	if(argCount != 1)
	{
		PyErr_Format(PyExc_AssertionError, "PyMemoryStream::pop: args error! arg1 is type[UINT8|STRING|...].");
		PyErr_PrintEx(0);
	}
	
	char* type;
	if(!PyArg_ParseTuple(args, "s", &type))
	{
		PyErr_Format(PyExc_TypeError, "PyMemoryStream::pop: args error!");
		PyErr_PrintEx(0);
		S_Return;
	}

	try
	{
		if(strcmp(type, "UINT8") == 0)
		{
			uint8 v;
			pyobj->stream() >> v;
			return PyLong_FromUnsignedLong(v);
		}
		else if(strcmp(type, "UINT16") == 0)
		{
			uint16 v;
			pyobj->stream() >> v;
			return PyLong_FromUnsignedLong(v);
		}
		else if(strcmp(type, "UINT32") == 0)
		{
			uint32 v;
			pyobj->stream() >> v;
			return PyLong_FromUnsignedLong(v);
		}
		else if(strcmp(type, "UINT64") == 0)
		{
			uint64 v;
			pyobj->stream() >> v;
			return PyLong_FromUnsignedLongLong(v);
		}
		else if(strcmp(type, "INT8") == 0)
		{
			int8 v;
			pyobj->stream() >> v;
			return PyLong_FromLong(v);
		}
		else if(strcmp(type, "INT16") == 0)
		{
			int16 v;
			pyobj->stream() >> v;
			return PyLong_FromLong(v);
		}
		else if(strcmp(type, "INT32") == 0)
		{
			int32 v;
			pyobj->stream() >> v;
			return PyLong_FromLong(v);
		}
		else if(strcmp(type, "INT64") == 0)
		{
			int64 v;
			pyobj->stream() >> v;
			return PyLong_FromLongLong(v);
		}
		else if(strcmp(type, "FLOAT") == 0)
		{
			float v;
			pyobj->stream() >> v;
			return PyFloat_FromDouble(v);
		}
		else if(strcmp(type, "DOUBLE") == 0)
		{
			double v;
			pyobj->stream() >> v;
			return PyFloat_FromDouble(v);
		}
		else if(strcmp(type, "STRING") == 0)
		{
			std::string s;
			pyobj->stream() >> s;
			return PyUnicode_FromString(s.c_str());
			
		}
		else if(strcmp(type, "UNICODE") == 0)
		{
			std::string s;
			pyobj->stream().readBlob(s);

			PyObject* ret = PyUnicode_DecodeUTF8(s.data(), s.length(), NULL);
			if(ret == NULL)
			{
				SCRIPT_ERROR_CHECK();
				PyErr_Format(PyExc_TypeError, "PyMemoryStream::pop: val is not UNICODE!");
				PyErr_PrintEx(0);
				S_Return;
			}

			return ret;
		}
		else if(strcmp(type, "PYTHON") == 0 || strcmp(type, "PY_DICT") == 0
			 || strcmp(type, "PY_TUPLE") == 0  || strcmp(type, "PY_LIST") == 0)
		{
			std::string s;
			pyobj->stream().readBlob(s);
			return Pickler::unpickle(s);
		}
		else if (strcmp(type, "BLOB") == 0)
		{
			std::string s;
			pyobj->stream().readBlob(s);

			PyObject* ret = PyBytes_FromStringAndSize((char*)s.data(), s.length());
			if (ret == NULL)
			{
				SCRIPT_ERROR_CHECK();
				PyErr_Format(PyExc_TypeError, "PyMemoryStream::pop: val is not BLOB!");
				PyErr_PrintEx(0);
				S_Return;
			}

			return ret;
		}
		else
		{
			PyErr_Format(PyExc_TypeError, "PyMemoryStream::pop: type %s no support!", type);
			PyErr_PrintEx(0);
			S_Return;
		}
	}
	catch(MemoryStreamException &)
	{
		PyErr_Format(PyExc_Exception, "PyMemoryStream::pop: stream error!");
		PyErr_PrintEx(0);
		S_Return;
	}

	S_Return;	
}

//-------------------------------------------------------------------------------------
PyObject* PyMemoryStream::__py_rpos(PyObject* self, PyObject* args, PyObject* kwargs)
{
	PyMemoryStream* pyobj = static_cast<PyMemoryStream*>(self);

	Py_ssize_t argCount = PyTuple_Size(args);
	if (argCount > 1)
	{
		PyErr_Format(PyExc_AssertionError, "PyMemoryStream::rpos: args error! arg1 is type[UINT32].");
		PyErr_PrintEx(0);
	}
	else if (argCount == 1)
	{
		uint32 pos = 0;
		if (!PyArg_ParseTuple(args, "I", &pos))
		{
			PyErr_Format(PyExc_TypeError, "PyMemoryStream::rpos: args error!");
			PyErr_PrintEx(0);
			S_Return;
		}

		pyobj->stream().rpos(pos);
	}
	else
	{
		return PyLong_FromSize_t(pyobj->stream().rpos());
	}

	S_Return;
}

//-------------------------------------------------------------------------------------
PyObject* PyMemoryStream::__py_wpos(PyObject* self, PyObject* args, PyObject* kwargs)
{
	PyMemoryStream* pyobj = static_cast<PyMemoryStream*>(self);

	Py_ssize_t argCount = PyTuple_Size(args);
	if (argCount > 1)
	{
		PyErr_Format(PyExc_AssertionError, "PyMemoryStream::wpos: args error! arg1 is type[UINT32].");
		PyErr_PrintEx(0);
	}

	if (argCount > 0 && pyobj->readonly())
	{
		PyErr_Format(PyExc_AssertionError, "PyMemoryStream::wpos: read only!");
		PyErr_PrintEx(0);
		S_Return;
	}

	if (argCount == 1)
	{
		uint32 pos = 0;
		if (!PyArg_ParseTuple(args, "I", &pos))
		{
			PyErr_Format(PyExc_TypeError, "PyMemoryStream::wpos: args error!");
			PyErr_PrintEx(0);
			S_Return;
		}

		pyobj->stream().wpos(pos);
	}
	else
	{
		return PyLong_FromSize_t(pyobj->stream().wpos());
	}

	S_Return;
}

//-------------------------------------------------------------------------------------
PyObject* PyMemoryStream::__py_fill(PyObject* self, PyObject* args, PyObject* kwargs)
{
	PyMemoryStream* pyobj = static_cast<PyMemoryStream*>(self);

	if (pyobj->readonly())
	{
		PyErr_Format(PyExc_AssertionError, "PyMemoryStream::fill: read only!");
		PyErr_PrintEx(0);
		S_Return;
	}

	Py_ssize_t argCount = PyTuple_Size(args);
	if (argCount != 1)
	{
		PyErr_Format(PyExc_AssertionError, "PyMemoryStream::fill: args error! arg1 is [bytes|PyMemoryStream].");
		PyErr_PrintEx(0);
	}

	PyObject* pyVal = NULL;

	if (!PyArg_ParseTuple(args, "O", &pyVal))
	{
		PyErr_Format(PyExc_TypeError, "PyMemoryStream::fill: args error!");
		PyErr_PrintEx(0);
		S_Return;
	}


	if (!PyObject_TypeCheck(pyVal, PyMemoryStream::getScriptType()) && !PyBytes_Check(pyVal))
	{
		PyErr_Format(PyExc_TypeError, "PyMemoryStream::fill: val is not [bytes|PyMemoryStream]!");
		PyErr_PrintEx(0);
		S_Return;
	}

	if (PyBytes_Check(pyVal))
	{
		char *buffer;
		Py_ssize_t length;

		if (PyBytes_AsStringAndSize(pyVal, &buffer, &length) < 0)
		{
			SCRIPT_ERROR_CHECK();
			S_Return;
		}

		pyobj->stream().append(buffer, length);
	}
	else
	{
		PyMemoryStream* obj = static_cast<PyMemoryStream*>(pyVal);
		pyobj->stream().append(obj->stream());
	}

	S_Return;
}

//-------------------------------------------------------------------------------------
}
}

