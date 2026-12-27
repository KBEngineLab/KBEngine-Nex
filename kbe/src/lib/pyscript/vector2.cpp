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


#include "vector2.h"
#include "vector_arguments.h"
#include "vector3.h"
#include "pyscript/py_gc.h"
#include "vector_repr.h"

namespace KBEngine{ namespace script{

const int ScriptVector2::VECTOR_SIZE = sizeof(Vector2) / sizeof(float);

PySequenceMethods ScriptVector2::seqMethods =
{
	ScriptVector2::seq_length,		/* sq_length */
	0,								/* sq_concat */
	0,								/* sq_repeat */
	ScriptVector2::seq_item,		/* sq_item */
	0,//ScriptVector2::seq_slice,		/* sq_slice */
	ScriptVector2::seq_ass_item,	/* sq_ass_item */
	0,								/* sq_ass_slice */
	0,								/* sq_contains */
	0,								/* sq_inplace_concat */
	0,								/* sq_inplace_repeat */
};

PyNumberMethods ScriptVector2::numberMethods = 
{
	ScriptVector2::py_add,				//binaryfunc nb_add;
	ScriptVector2::py_subtract,			//binaryfunc nb_subtract;
	ScriptVector2::py_multiply,			//binaryfunc nb_multiply;
	//ScriptVector2::py_divide,			//binaryfunc nb_divide;
	0,									//binaryfunc nb_remainder;
	0,									//binaryfunc nb_divmod;
	0,									//ternaryfunc nb_power;
	ScriptVector2::py_negative,			//unaryfunc nb_negative;
	ScriptVector2::py_positive,			//unaryfunc nb_positive;
	0,									//unaryfunc nb_absolute;
	ScriptVector2::py_nonzero,			//inquiry nb_nonzero  nb_nonzero重命名为nb_bool,__nonzero__()重命名为__bool__();
	0,									//unaryfunc nb_invert;
	0,									//binaryfunc nb_lshift;
	0,									//binaryfunc nb_rshift;
	0,									//binaryfunc nb_and;
	0,									//binaryfunc nb_xor;
	0,									//binaryfunc nb_or;
	//0,								//coercion nb_coerce;
	0,									//unaryfunc nb_int;
	0,									// void *nb_reserved;
	//0,								//unaryfunc nb_long;
	0,									//unaryfunc nb_float;
	//0,								//unaryfunc nb_oct;
	//0,								//unaryfunc nb_hex;
	ScriptVector2::py_inplace_add,		//binaryfunc nb_inplace_add;
	ScriptVector2::py_inplace_subtract,	//binaryfunc nb_inplace_subtract;
	ScriptVector2::py_inplace_multiply,	//binaryfunc nb_inplace_multiply;
	//ScriptVector2::py_inplace_divide,	//binaryfunc nb_inplace_divide;
	0,									//binaryfunc nb_inplace_remainder;
	0,									//ternaryfunc nb_inplace_power;
	0,									//binaryfunc nb_inplace_lshift;
	0,									//binaryfunc nb_inplace_rshift;
	0,									//binaryfunc nb_inplace_and;
	0,									//binaryfunc nb_inplace_xor;
	0,									//binaryfunc nb_inplace_or;
	// Added in release 2.2
	0,									//binaryfunc nb_floor_divide;
	0,									//binaryfunc nb_true_divide;
	0,									//binaryfunc nb_inplace_floor_divide;
	0,									//binaryfunc nb_inplace_true_divide;
};
/*
static int tp_compare(PyObject* v, PyObject* w)
{
	if (ScriptVector2::check(v) && ScriptVector2::check(w)){
		const Vector2& a = ((ScriptVector2 *)v)->getVector();
		const Vector2& b = ((ScriptVector2 *)w)->getVector();
		return (a < b) ? -1 : (b < a) ? 1 : 0;
	}
	return 0;
}
*/
SCRIPT_METHOD_DECLARE_BEGIN(ScriptVector2)
SCRIPT_FAST_METHOD("distTo", __py_pyDistTo)
SCRIPT_FAST_METHOD("distSqrTo", __py_pyDistSqrTo)
SCRIPT_FAST_METHOD("cross2D", __py_pyCross2D)
SCRIPT_FAST_METHOD("scale", __py_pyScale)
SCRIPT_FAST_METHOD("dot", __py_pyDot)
SCRIPT_METHOD_DECLARE("normalise", pyNormalise, METH_NOARGS, 0)
SCRIPT_METHOD_DECLARE("tuple", pyTuple, METH_NOARGS, 0)
SCRIPT_METHOD_DECLARE("list", pyList, METH_NOARGS, 0)
SCRIPT_FAST_METHOD("set", __py_pySet)
SCRIPT_DIRECT_METHOD_DECLARE("__reduce_ex__",			__reduce_ex__,				METH_VARARGS,		0)
SCRIPT_METHOD_DECLARE_END()

SCRIPT_MEMBER_DECLARE_BEGIN(ScriptVector2)
SCRIPT_MEMBER_DECLARE_END()

SCRIPT_GETSET_DECLARE_BEGIN(ScriptVector2)
SCRIPT_GETSET_DECLARE("x",				pyGetX,							pySetX,				0,		0)
SCRIPT_GETSET_DECLARE("y",				pyGetY,							pySetY,				0,		0)
SCRIPT_GET_DECLARE("length",			pyGetVectorLength,				0,					0)
SCRIPT_GET_DECLARE("lengthSquared",		pyGetVectorLengthSquared,		0,					0)
SCRIPT_GETSET_DECLARE_END()
SCRIPT_INIT(ScriptVector2, 0, &ScriptVector2::seqMethods, 0, 0, 0)	

//-------------------------------------------------------------------------------------
ScriptVector2::ScriptVector2(Vector2* v):
ScriptObject(getScriptType(), false),
val_(v),
isCopy_(true)
{
	script::PyGC::incTracing("Vector2");
}

//-------------------------------------------------------------------------------------
ScriptVector2::ScriptVector2(Vector2 v):
ScriptObject(getScriptType(), false),
isCopy_(false)
{
	val_ = new Vector2(v);
	script::PyGC::incTracing("Vector2");
}

//-------------------------------------------------------------------------------------
ScriptVector2::ScriptVector2(float x, float y):
ScriptObject(getScriptType(), false),
isCopy_(false)
{
	val_ = new Vector2(x, y);
	script::PyGC::incTracing("Vector2");
}

//-------------------------------------------------------------------------------------
ScriptVector2::~ScriptVector2()
{
	if(!isCopy_)
		delete val_;

	script::PyGC::decTracing("Vector2");
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector2::tp_new(PyTypeObject* type, PyObject* args, PyObject* kwds)
{
	Vector2 value(0, 0);
	if (!vectorArgs::construct<2, ScriptVector2>(args, kwds, value))
		return nullptr;
	return new ScriptVector2(value);
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector2::tp_repr()
{
	const Vector2& v = this->getVector();
	// 极大浮点值的定点表示可能远超旧的 128 字节缓冲区；动态格式化保持原有六位小数协议，同时消除截断和越界。
	// Fixed-point text for extreme floats can exceed the former 128-byte buffer; dynamic formatting preserves six decimals without truncation or overflow.
	const std::string repr = detail::formatVector2Repr(v);
	return PyUnicode_FromStringAndSize(repr.data(), static_cast<Py_ssize_t>(repr.size()));
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector2::tp_str()
{
	return tp_repr();
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector2::pyGetVectorLength()
{ 
	return PyFloat_FromDouble(KBEVec2Length(&getVector())); 
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector2::pyGetVectorLengthSquared()
{ 
	return PyFloat_FromDouble(KBEVec2LengthSq(&getVector()));
}

//-------------------------------------------------------------------------------------
Py_ssize_t ScriptVector2::seq_length(PyObject* self)
{
	ScriptVector2* seq = static_cast<ScriptVector2*>(self);
	return seq->length();
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector2::seq_item(PyObject* self, Py_ssize_t index)
{
	if (index < 0 || VECTOR_SIZE <= index)
	{
		PyErr_SetString(PyExc_IndexError, "Vector2 index out of range");
		//PyErr_PrintEx(0);
		return NULL;
	}

	ScriptVector2* sv = static_cast<ScriptVector2*>(self);
	return PyFloat_FromDouble(sv->getVector()[static_cast<int32>(static_cast<int>(index))]);
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector2::seq_slice(PyObject* self, Py_ssize_t startIndex, Py_ssize_t endIndex)
{
	if(startIndex < 0)
		startIndex = 0;

	if(endIndex > VECTOR_SIZE)
		endIndex = VECTOR_SIZE;

	if(endIndex < startIndex)
		endIndex = startIndex;

	ScriptVector2* sv = static_cast<ScriptVector2*>(self);
	Vector2& my_v = sv->getVector();
	PyObject* pyResult = NULL;

	int length = (int)(endIndex - startIndex);

	if (length == VECTOR_SIZE)
	{
		pyResult = sv;
		Py_INCREF(pyResult);
	}
	else
		switch(length)
		{
			case 0:
				pyResult = PyTuple_New(0);
				break;
			case 1:
				pyResult = PyTuple_New(1);
				PyTuple_SET_ITEM(pyResult, 0, PyFloat_FromDouble(sv->getVector()[static_cast<int>(startIndex)]));
				break;
			case 2:
			{
				Vector2 v;
				
				for (int i = (int)startIndex; i < (int)endIndex; ++i){
					v[i - static_cast<int>(startIndex)] = my_v[i];
				}

				pyResult = new ScriptVector2(v);
				break;
			}
			case 3:
			{
				Vector3 v;
				for (int i = (int)startIndex; i < (int)endIndex; ++i){
					v[i - static_cast<int>(startIndex)] = my_v[i];
				}

				pyResult = new ScriptVector3(v);
				break;
			}
			default:
				PyErr_Format(PyExc_IndexError, "Bad slice indexes [%d, %d] for Vector%d", startIndex, endIndex, VECTOR_SIZE);
				PyErr_PrintEx(0);
				break;
		}

	return pyResult;
}

//-------------------------------------------------------------------------------------
int ScriptVector2::seq_ass_item(PyObject* self, Py_ssize_t index, PyObject* value)
{
	return vectorArgs::assign<2>(*static_cast<ScriptVector2*>(self), index, value);
}

//-------------------------------------------------------------------------------------
int ScriptVector2::pySetX(PyObject *value)
{ 
	return seq_ass_item(this, 0, value);
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector2::pyGetX()
{ 
	return PyFloat_FromDouble(getVector().x); 
}

//-------------------------------------------------------------------------------------
int ScriptVector2::pySetY(PyObject *value)
{ 
	return seq_ass_item(this, 1, value);
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector2::pyGetY()
{ 
	return PyFloat_FromDouble(getVector().y); 
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector2::__reduce_ex__(PyObject* self, PyObject* protocol)
{
	ScriptVector2* sv = static_cast<ScriptVector2*>(self);
	Vector2& v = sv->getVector();
	PyObject* args = PyTuple_New(2);
	PyObject* unpickleMethod = script::Pickler::getUnpickleFunc("Vector2");
	PyTuple_SET_ITEM(args, 0, unpickleMethod);
	PyObject* args1 = PyTuple_New(VECTOR_SIZE);
	PyTuple_SET_ITEM(args1, 0, PyFloat_FromDouble(v.x));
	PyTuple_SET_ITEM(args1, 1, PyFloat_FromDouble(v.y));
	PyTuple_SET_ITEM(args, 1, args1);
	
	if(unpickleMethod == NULL){
		Py_DECREF(args);
		return NULL;
	}
	return args;
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector2::__unpickle__(PyObject* self, PyObject* args)
{
	float x, y;
	Py_ssize_t size = PyTuple_Size(args);
	if(size != VECTOR_SIZE)
	{
		ERROR_MSG("ScriptVector2::__unpickle__: args error! size != 2");
		S_Return;
	}

	if(!PyArg_ParseTuple(args, "ff", &x, &y))
	{
		ERROR_MSG("ScriptVector2::__unpickle__: args error!");
		S_Return;
	}

	return new ScriptVector2(x, y);
}

//-------------------------------------------------------------------------------------
void ScriptVector2::onInstallScript(PyObject* mod)
{
	static PyMethodDef __unpickle__Method = {"Vector2", (PyCFunction)&ScriptVector2::__unpickle__, METH_VARARGS, 0};
	PyObject* pyFunc = PyCFunction_New(&__unpickle__Method, NULL);
	script::Pickler::registerUnpickleFunc(pyFunc, "Vector2");
	Py_DECREF(pyFunc);
	ScriptVector2::_scriptType.tp_as_number = &ScriptVector2::numberMethods;
	// ScriptVector2::_scriptType.tp_reserved = tp_compare;
	ScriptVector2::_scriptType.tp_name = "Vector2";
}

//-------------------------------------------------------------------------------------
bool ScriptVector2::check(PyObject* value, bool isPrintErr)
{
	if(value == NULL || PySequence_Check(value) <= 0)
	{
		if(isPrintErr)
		{
			PyErr_Format(PyExc_TypeError, "ScriptVector2::check(): args is must a sequence.");
			PyErr_PrintEx(0);
		}

		return false;
	}

	Py_ssize_t size = PySequence_Size(value);
	if(size != VECTOR_SIZE)
	{
		if(isPrintErr)
		{
			PyErr_Format(PyExc_TypeError, "ScriptVector2::check(): len(args) != %d. can't set.", VECTOR_SIZE);
			PyErr_PrintEx(0);
		}

		return false;
	}
	
	return true;
}

//-------------------------------------------------------------------------------------
bool ScriptVector2::convertPyObjectToVector2(Vector2& v, PyObject* obj)
{
	Vector2 parsed;
	if (!vectorArgs::read<2, ScriptVector2>(obj, parsed, false))
		return false;
	v = parsed;
	return true;
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector2::py_add(PyObject *a, PyObject *b)
{
	Vector2 av;
	Vector2 bv;
	if (!vectorArgs::readOperand<2, ScriptVector2>(a, av) || !vectorArgs::readOperand<2, ScriptVector2>(b, bv))
		return vectorArgs::operandFailure();
	return new ScriptVector2(av + bv);
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector2::py_subtract(PyObject *a, PyObject *b)
{
	Vector2 av;
	Vector2 bv;
	if (!vectorArgs::readOperand<2, ScriptVector2>(a, av) || !vectorArgs::readOperand<2, ScriptVector2>(b, bv))
		return vectorArgs::operandFailure();
	return new ScriptVector2(av - bv);
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector2::py_multiply(PyObject *a, PyObject *b)
{
	if (!PyObject_TypeCheck(a, getScriptType()))
		std::swap(a, b);
	if (!PyObject_TypeCheck(a, getScriptType()) || !PyNumber_Check(b))
		Py_RETURN_NOTIMPLEMENTED;
	float f;
	if (!vectorArgs::component(b, f))
		return nullptr;
	return new ScriptVector2(static_cast<ScriptVector2*>(a)->getVector() * f);
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector2::py_divide(PyObject *a, PyObject *b)
{
	if(!check(a))
	{
		PyErr_Clear();
		Py_INCREF(Py_NotImplemented);
		return Py_NotImplemented;
	}

	Vector2 av;
	float f;
	if (!convertPyObjectToVector2(av, a) || !vectorArgs::component(b, f))
		return nullptr;
	return new ScriptVector2(av / f);
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector2::py_negative(PyObject *self)
{
	//ScriptVector2* sv = static_cast<ScriptVector2*>(self);
	S_Return;
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector2::py_positive(PyObject *self)
{
	ScriptVector2* sv = static_cast<ScriptVector2*>(self);
	return new ScriptVector2(sv->getVector() * -1.f);
}

//-------------------------------------------------------------------------------------
int ScriptVector2::py_nonzero(PyObject *self)
{
	ScriptVector2* sv = static_cast<ScriptVector2*>(self);
	// 点乘
	Vector2 v = sv->getVector();
	float val = v.x * v.x + v.y * v.y;
	return val > 0.f;
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector2::py_inplace_add(PyObject *self, PyObject *b)
{
	Vector2 bv;
	if (!vectorArgs::readOperand<2, ScriptVector2>(b, bv))
		return vectorArgs::operandFailure();
	ScriptVector2* sv = static_cast<ScriptVector2*>(self);
	Vector2& v = sv->getVector();
	v += bv;
	Py_INCREF(sv);
	return sv;
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector2::py_inplace_subtract(PyObject *self, PyObject *b)
{
	Vector2 bv;
	if (!vectorArgs::readOperand<2, ScriptVector2>(b, bv))
		return vectorArgs::operandFailure();
	ScriptVector2* sv = static_cast<ScriptVector2*>(self);
	Vector2& v = sv->getVector();
	v -= bv;
	Py_INCREF(sv);
	return sv;
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector2::py_inplace_multiply(PyObject *self, PyObject *b)
{
	float value;
	if (!vectorArgs::component(b, value))
		return nullptr;
	ScriptVector2* sv = static_cast<ScriptVector2*>(self);
	sv->setVector(sv->getVector() * value);
	Py_INCREF(sv);
	return sv;
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector2::py_inplace_divide(PyObject *self, PyObject *b)
{
	ScriptVector2* sv = static_cast<ScriptVector2*>(self);
	float f;
	if (!vectorArgs::component(b, f))
		return nullptr;
	sv->getVector() /= f;

	Py_INCREF(sv);
	return sv;
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector2::__py_pyDistTo(PyObject* self, const script::Args& args)
{
	PyObject* other;
	Vector2 v1;
	if (!args.parse(sig::distTo, &other) ||
		!vectorArgs::read<2, ScriptVector2>(other, v1, false))
		return nullptr;
	const Vector2& v = static_cast<ScriptVector2*>(self)->getVector();

	
	Vector2 rv = (v - v1);
	return PyFloat_FromDouble(KBEVec2Length(&rv)); //计算长度并返回
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector2::__py_pyDistSqrTo(PyObject* self, const script::Args& args)
{
	PyObject* other;
	Vector2 v1;
	if (!args.parse(sig::distSqrTo, &other) ||
		!vectorArgs::read<2, ScriptVector2>(other, v1, false))
		return nullptr;
	const Vector2& v = static_cast<ScriptVector2*>(self)->getVector();

	
	Vector2 rv = (v - v1);
	return PyFloat_FromDouble(KBEVec2LengthSq(&rv)); //计算点乘并返回
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector2::__py_pyCross2D(PyObject* self, const script::Args& args)
{
	Vector2 other;
	if (!vectorArgs::parse<2, ScriptVector2>(args, other))
		return nullptr;
	Vector2& v = static_cast<ScriptVector2*>(self)->getVector();
	return PyFloat_FromDouble(v[0] * other[1] - v[1] * other[0]);
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector2::__py_pyScale(PyObject* self, const script::Args& args)
{
	float factor;
	if (!args.parse(sig::scale, &factor))
		return nullptr;
	return new ScriptVector2(static_cast<ScriptVector2*>(self)->getVector() * factor);
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector2::__py_pyDot(PyObject* self, const script::Args& args)
{
	Vector2 other;
	if (!vectorArgs::parse<2, ScriptVector2>(args, other))
		return nullptr;
	Vector2& v = static_cast<ScriptVector2*>(self)->getVector();
	return PyFloat_FromDouble(KBEVec2Dot(&v, &other));
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector2::__py_pyNormalise(PyObject* self, PyObject* args)
{
	ScriptVector2* sv = static_cast<ScriptVector2*>(self);
	Vector2& v = sv->getVector();
	KBEVec2Normalize(&v, &v);
	S_Return;
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector2::__py_pyTuple(PyObject* self, PyObject* args)
{
	PyObject* pyTup = PyTuple_New(VECTOR_SIZE);
	ScriptVector2* sv = static_cast<ScriptVector2*>(self);
	Vector2& v = sv->getVector();

	for(int i = 0; i < VECTOR_SIZE; ++i)
		PyTuple_SetItem(pyTup, i, PyFloat_FromDouble(v[i]));

	return pyTup;
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector2::__py_pyList(PyObject* self, PyObject* args)
{
	PyObject* pyList = PyList_New(VECTOR_SIZE);
	ScriptVector2* sv = static_cast<ScriptVector2*>(self);
	Vector2& v = sv->getVector();
	
	for (int i=0; i < VECTOR_SIZE; ++i)
		PyList_SetItem(pyList, i, PyFloat_FromDouble(v[i]));

	return pyList;
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector2::__py_pySet(PyObject* self, const script::Args& args)
{
	Vector2 value;
	if (!vectorArgs::parse<2, ScriptVector2>(args, value))
		return nullptr;
	static_cast<ScriptVector2*>(self)->setVector(value);
	Py_RETURN_NONE;
}

//-------------------------------------------------------------------------------------

}
}
