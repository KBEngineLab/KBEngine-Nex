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


#include "vector3.h"
#include "vector_arguments.h"
#include "vector2.h"
#include "pyscript/py_gc.h"
#include "vector_repr.h"

namespace KBEngine{ namespace script{

const int ScriptVector3::VECTOR_SIZE = sizeof(Vector3) / sizeof(float);

PySequenceMethods ScriptVector3::seqMethods =
{
	ScriptVector3::seq_length,			/* sq_length */
	0,									/* sq_concat */
	0,									/* sq_repeat */
	ScriptVector3::seq_item,			/* sq_item */
	0,//ScriptVector3::seq_slice,			/* sq_slice */
	ScriptVector3::seq_ass_item,		/* sq_ass_item */
	0,									/* sq_ass_slice */
	0,									/* sq_contains */
	0,									/* sq_inplace_concat */
	0,									/* sq_inplace_repeat */
};

PyNumberMethods ScriptVector3::numberMethods = 
{
	ScriptVector3::py_add,				//binaryfunc nb_add;
	ScriptVector3::py_subtract,			//binaryfunc nb_subtract;
	ScriptVector3::py_multiply,			//binaryfunc nb_multiply;
	//ScriptVector3::py_divide,			//binaryfunc nb_divide;
	0,									//binaryfunc nb_remainder;
	0,									//binaryfunc nb_divmod;
	0,									//ternaryfunc nb_power;
	ScriptVector3::py_negative,			//unaryfunc nb_negative;
	ScriptVector3::py_positive,			//unaryfunc nb_positive;
	0,									//unaryfunc nb_absolute;
	ScriptVector3::py_nonzero,			//inquiry nb_nonzero  nb_nonzero重命名为nb_bool,__nonzero__()重命名为__bool__();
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
	ScriptVector3::py_inplace_add,		//binaryfunc nb_inplace_add;
	ScriptVector3::py_inplace_subtract,	//binaryfunc nb_inplace_subtract;
	ScriptVector3::py_inplace_multiply,	//binaryfunc nb_inplace_multiply;
	//ScriptVector3::py_inplace_divide,	//binaryfunc nb_inplace_divide;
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
	if (ScriptVector3::check(v) && ScriptVector3::check(w)){
		const Vector3& a = ((ScriptVector3 *)v)->getVector();
		const Vector3& b = ((ScriptVector3 *)w)->getVector();
		return (a < b) ? -1 : (b < a) ? 1 : 0;
	}
	return 0;
}
*/
SCRIPT_METHOD_DECLARE_BEGIN(ScriptVector3)
SCRIPT_FAST_METHOD("flatDistTo", __py_pyFlatDistTo)
SCRIPT_FAST_METHOD("flatDistSqrTo", __py_pyFlatDistSqrTo)
SCRIPT_FAST_METHOD("distTo", __py_pyDistTo)
SCRIPT_FAST_METHOD("distSqrTo", __py_pyDistSqrTo)
SCRIPT_FAST_METHOD("cross2D", __py_pyCross2D)
SCRIPT_FAST_METHOD("scale", __py_pyScale)
SCRIPT_FAST_METHOD("dot", __py_pyDot)
SCRIPT_METHOD_DECLARE("normalise", pyNormalise, METH_NOARGS, 0)
SCRIPT_METHOD_DECLARE("tuple", pyTuple, METH_NOARGS, 0)
SCRIPT_METHOD_DECLARE("list", pyList, METH_NOARGS, 0)
SCRIPT_FAST_METHOD("set", __py_pySet)
SCRIPT_DIRECT_METHOD_DECLARE("__reduce_ex__",			__reduce_ex__,				METH_VARARGS,				0)
SCRIPT_METHOD_DECLARE_END()

SCRIPT_MEMBER_DECLARE_BEGIN(ScriptVector3)
SCRIPT_MEMBER_DECLARE_END()

SCRIPT_GETSET_DECLARE_BEGIN(ScriptVector3)
SCRIPT_GETSET_DECLARE("x",								pyGetX,						pySetX,						0,		0)
SCRIPT_GETSET_DECLARE("y",								pyGetY,						pySetY,						0,		0)
SCRIPT_GETSET_DECLARE("z",								pyGetZ,						pySetZ,						0,		0)
SCRIPT_GET_DECLARE("length",							pyGetVectorLength,			0,							0)
SCRIPT_GET_DECLARE("lengthSquared",						pyGetVectorLengthSquared,	0,							0)
SCRIPT_GETSET_DECLARE_END()
SCRIPT_INIT(ScriptVector3, 0, &ScriptVector3::seqMethods, 0, 0, 0)	

//-------------------------------------------------------------------------------------
ScriptVector3::ScriptVector3(Vector3* v, PYVector3ChangedCallback* pyVector3ChangedCallback):
ScriptObject(getScriptType(), false),
val_(v),
isRef_(true),
_pyVector3ChangedCallback(pyVector3ChangedCallback)
{
	script::PyGC::incTracing("Vector3");
}

//-------------------------------------------------------------------------------------
ScriptVector3::ScriptVector3(Vector3 v):
ScriptObject(getScriptType(), false),
isRef_(false),
_pyVector3ChangedCallback(NULL)
{
	val_ = new Vector3(v);
	script::PyGC::incTracing("Vector3");
}

//-------------------------------------------------------------------------------------
ScriptVector3::ScriptVector3(float x, float y, float z):
ScriptObject(getScriptType(), false),
isRef_(false),
_pyVector3ChangedCallback(NULL)
{
	val_ = new Vector3(x, y, z);
	script::PyGC::incTracing("Vector3");
}

//-------------------------------------------------------------------------------------
ScriptVector3::~ScriptVector3()
{
	if(!isRef_)
		delete val_;

	_pyVector3ChangedCallback = NULL;
	script::PyGC::decTracing("Vector3");
}

//-------------------------------------------------------------------------------------
void ScriptVector3::onLoseRef()
{
	setPYVector3ChangedCallback(NULL);
	isRef_ = false;
	val_ = new Vector3((*val_));
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector3::tp_new(PyTypeObject* type, PyObject* args, PyObject* kwds)
{
	Vector3 value(0, 0, 0);
	if (!vectorArgs::construct<3, ScriptVector3>(args, kwds, value))
		return nullptr;
	return new ScriptVector3(value);
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector3::tp_repr()
{
	const Vector3& v = this->getVector();
	// Entity 定时器日志会隐式调用 repr；动态字符串使异常坐标值只能扩大日志文本，不能破坏 CellApp 进程内存。
	// Entity timer logs invoke repr implicitly; a dynamic string lets exceptional coordinates grow only the log text, never corrupt CellApp memory.
	const std::string repr = detail::formatVector3Repr(v, isRef_);
	return PyUnicode_FromStringAndSize(repr.data(), static_cast<Py_ssize_t>(repr.size()));
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector3::tp_str()
{
	return tp_repr();
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector3::pyGetVectorLength()
{ 
	return PyFloat_FromDouble(KBEVec3Length(&getVector())); 
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector3::pyGetVectorLengthSquared()
{ 
	return PyFloat_FromDouble(KBEVec3LengthSq(&getVector()));
}

//-------------------------------------------------------------------------------------
Py_ssize_t ScriptVector3::seq_length(PyObject* self)
{
	ScriptVector3* seq = static_cast<ScriptVector3*>(self);
	return seq->length();
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector3::seq_item(PyObject* self, Py_ssize_t index)
{
	if (index < 0 || VECTOR_SIZE <= index)
	{
		PyErr_SetString(PyExc_IndexError, "Vector3 index out of range");
		//PyErr_PrintEx(0);
		return NULL;
	}

	ScriptVector3* sv = static_cast<ScriptVector3*>(self);
	return PyFloat_FromDouble(sv->getVector()[static_cast<int>(index)]);
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector3::seq_slice(PyObject* self, Py_ssize_t startIndex, Py_ssize_t endIndex)
{
	if(startIndex < 0)
		startIndex = 0;

	if(endIndex > VECTOR_SIZE)
		endIndex = VECTOR_SIZE;

	if(endIndex < startIndex)
		endIndex = startIndex;

	ScriptVector3* sv = static_cast<ScriptVector3*>(self);
	Vector3& my_v = sv->getVector();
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
int ScriptVector3::seq_ass_item(PyObject* self, Py_ssize_t index, PyObject* value)
{
	ScriptVector3* sv = static_cast<ScriptVector3*>(self);

	if (vectorArgs::assign<3>(*sv, index, value) != 0)
		return -1;
	sv->onPyPositionChanged();
	return 0;
}

//-------------------------------------------------------------------------------------
int ScriptVector3::pySetX(PyObject *value)
{ 
	return seq_ass_item(this, 0, value);
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector3::pyGetX()
{ 
	return PyFloat_FromDouble(getVector().x); 
}

//-------------------------------------------------------------------------------------
int ScriptVector3::pySetY(PyObject *value)
{ 
	return seq_ass_item(this, 1, value);
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector3::pyGetY()
{ 
	return PyFloat_FromDouble(getVector().y); 
}

//-------------------------------------------------------------------------------------
int ScriptVector3::pySetZ(PyObject *value)
{
	return seq_ass_item(this, 2, value);
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector3::pyGetZ()
{ 
	return PyFloat_FromDouble(getVector().z); 
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector3::__reduce_ex__(PyObject* self, PyObject* protocol)
{
	ScriptVector3* sv = static_cast<ScriptVector3*>(self);
	Vector3& v = sv->getVector();
	PyObject* args = PyTuple_New(2);
	PyObject* unpickleMethod = script::Pickler::getUnpickleFunc("Vector3");
	PyTuple_SET_ITEM(args, 0, unpickleMethod);
	PyObject* args1 = PyTuple_New(VECTOR_SIZE);
	PyTuple_SET_ITEM(args1, 0, PyFloat_FromDouble(v.x));
	PyTuple_SET_ITEM(args1, 1, PyFloat_FromDouble(v.y));
	PyTuple_SET_ITEM(args1, 2, PyFloat_FromDouble(v.z));
	PyTuple_SET_ITEM(args, 1, args1);
	
	if(unpickleMethod == NULL){
		Py_DECREF(args);
		return NULL;
	}

	return args;
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector3::__unpickle__(PyObject* self, PyObject* args)
{
	float x, y, z;
	Py_ssize_t size = PyTuple_Size(args);
	if(size != VECTOR_SIZE)
	{
		ERROR_MSG("ScriptVector3::__unpickle__: args error! size != 3");
		S_Return;
	}

	if(!PyArg_ParseTuple(args, "fff", &x, &y, &z))
	{
		ERROR_MSG("ScriptVector3::__unpickle__: args error!");
		S_Return;
	}

	return new ScriptVector3(x, y, z);
}

//-------------------------------------------------------------------------------------
void ScriptVector3::onInstallScript(PyObject* mod)
{
	static PyMethodDef __unpickle__Method = {"Vector3", (PyCFunction)&ScriptVector3::__unpickle__, METH_VARARGS, 0};
	PyObject* pyFunc = PyCFunction_New(&__unpickle__Method, NULL);
	script::Pickler::registerUnpickleFunc(pyFunc, "Vector3");
	Py_DECREF(pyFunc);
	ScriptVector3::_scriptType.tp_as_number = &ScriptVector3::numberMethods;
	//ScriptVector3::_scriptType.tp_compare = tp_compare;
	ScriptVector3::_scriptType.tp_name = "Vector3";
}

//-------------------------------------------------------------------------------------
bool ScriptVector3::check(PyObject* value, bool isPrintErr)
{
	if(value == NULL || PySequence_Check(value) <= 0)
	{
		if(isPrintErr)
		{
			PyErr_Format(PyExc_TypeError, "ScriptVector3::check(): args is must a sequence.");
			PyErr_PrintEx(0);
		}

		return false;
	}

	Py_ssize_t size = PySequence_Size(value);
	if(size != VECTOR_SIZE)
	{
		if(isPrintErr)
		{
			PyErr_Format(PyExc_TypeError, "ScriptVector3::check(): len(args) != %d. can't set.", VECTOR_SIZE);
			PyErr_PrintEx(0);
		}

		return false;
	}
	
	return true;
}

//-------------------------------------------------------------------------------------
bool ScriptVector3::convertPyObjectToVector3(Vector3& v, PyObject* obj)
{
	// 输出可能直接引用实体坐标；全部分量转换成功后才可写入。
	Vector3 parsed;
	if (!vectorArgs::read<3, ScriptVector3>(obj, parsed, false))
		return false;
	v = parsed;
	return true;
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector3::toList(const std::vector<Vector3>& points)
{
	PyObject* result = PyList_New(static_cast<Py_ssize_t>(points.size()));
	if (!result)
		return nullptr;
	// 每个新向量的初始引用直接转交给列表，路径释放后不应残留额外引用。
	Py_ssize_t index = 0;
	for (const auto& point : points)
	{
		PyList_SET_ITEM(result, index, new ScriptVector3(point));
		++index;
	}
	return result;
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector3::py_add(PyObject *a, PyObject *b)
{
	Vector3 av;
	Vector3 bv;
	if (!vectorArgs::readOperand<3, ScriptVector3>(a, av) || !vectorArgs::readOperand<3, ScriptVector3>(b, bv))
		return vectorArgs::operandFailure();
	return new ScriptVector3(av + bv);
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector3::py_subtract(PyObject *a, PyObject *b)
{
	Vector3 av;
	Vector3 bv;
	if (!vectorArgs::readOperand<3, ScriptVector3>(a, av) || !vectorArgs::readOperand<3, ScriptVector3>(b, bv))
		return vectorArgs::operandFailure();
	return new ScriptVector3(av - bv);
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector3::py_multiply(PyObject *a, PyObject *b)
{
	if (!PyObject_TypeCheck(a, getScriptType()))
		std::swap(a, b);
	if (!PyObject_TypeCheck(a, getScriptType()) || !PyNumber_Check(b))
		Py_RETURN_NOTIMPLEMENTED;

	float scalar;
	if (!vectorArgs::component(b, scalar))
		return nullptr;
	return new ScriptVector3(static_cast<ScriptVector3*>(a)->getVector() * scalar);
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector3::py_divide(PyObject *a, PyObject *b)
{
	if(!check(a))
	{
		PyErr_Clear();
		Py_INCREF(Py_NotImplemented);
		return Py_NotImplemented;
	}

	Vector3 av;
	float f;
	if (!convertPyObjectToVector3(av, a) || !vectorArgs::component(b, f))
		return nullptr;
	return new ScriptVector3(av / f);
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector3::py_negative(PyObject *self)
{
	//ScriptVector3* sv = static_cast<ScriptVector3*>(self);
	S_Return;
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector3::py_positive(PyObject *self)
{
	ScriptVector3* sv = static_cast<ScriptVector3*>(self);
	return new ScriptVector3(sv->getVector() * -1.f);
}

//-------------------------------------------------------------------------------------
int ScriptVector3::py_nonzero(PyObject *self)
{
	ScriptVector3* sv = static_cast<ScriptVector3*>(self);
	// 点乘
	Vector3 v = sv->getVector();
	float val = v.x * v.x + v.y * v.y + v.z * v.z;
	return val > 0.f;
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector3::py_inplace_add(PyObject *self, PyObject *b)
{
	Vector3 bv;
	if (!vectorArgs::readOperand<3, ScriptVector3>(b, bv))
		return vectorArgs::operandFailure();
	ScriptVector3* sv = static_cast<ScriptVector3*>(self);
	Vector3& v = sv->getVector();
	v += bv;
	sv->onPyPositionChanged();
	Py_INCREF(sv);
	return sv;
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector3::py_inplace_subtract(PyObject *self, PyObject *b)
{
	Vector3 bv;
	if (!vectorArgs::readOperand<3, ScriptVector3>(b, bv))
		return vectorArgs::operandFailure();
	ScriptVector3* sv = static_cast<ScriptVector3*>(self);
	Vector3& v = sv->getVector();
	v -= bv;
	sv->onPyPositionChanged();
	Py_INCREF(sv);
	return sv;
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector3::py_inplace_multiply(PyObject *self, PyObject *b)
{
	ScriptVector3* sv = static_cast<ScriptVector3*>(self);
	// 序列读取和数值转换都可能回调 Python 并解除实体引用，转换完成后再取写入目标。
	Vector3 bv;
	if (vectorArgs::readOperand<3, ScriptVector3>(b, bv))
	{
		Vector3& v = sv->getVector();
		// 叉乘的每个分量都必须读取变更前的向量。
		v = Vector3(v.y * bv.z - v.z * bv.y, v.z * bv.x - v.x * bv.z, v.x * bv.y - v.y * bv.x);
	}
	else
	{
		float f;
		if (PyErr_Occurred() || !vectorArgs::component(b, f))
			return nullptr;
		sv->getVector() *= f;
	}
	sv->onPyPositionChanged();
	Py_INCREF(sv);
	return sv;
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector3::py_inplace_divide(PyObject *self, PyObject *b)
{
	ScriptVector3* sv = static_cast<ScriptVector3*>(self);
	float f;
	if (!vectorArgs::component(b, f))
		return nullptr;
	sv->getVector() /= f;
	sv->onPyPositionChanged();

	Py_INCREF(sv);
	return sv;
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector3::__py_pyFlatDistSqrTo(PyObject* self, const script::Args& args)
{
	PyObject* other;
	Vector3 v1;
	if (!args.parse(sig::flatDistSqrTo, &other) ||
		!vectorArgs::read<3, ScriptVector3>(other, v1, false))
		return nullptr;
	const Vector3& v = static_cast<ScriptVector3*>(self)->getVector();

	
	float x = v.x - v1.x;
	float z = v.z - v1.z;
	return PyFloat_FromDouble(x*x + z*z);
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector3::__py_pyFlatDistTo(PyObject* self, const script::Args& args)
{
	PyObject* other;
	Vector3 v1;
	if (!args.parse(sig::flatDistTo, &other) ||
		!vectorArgs::read<3, ScriptVector3>(other, v1, false))
		return nullptr;
	const Vector3& v = static_cast<ScriptVector3*>(self)->getVector();

	return PyFloat_FromDouble(KBEVec3CalcVec2Length(v, v1));
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector3::__py_pyDistTo(PyObject* self, const script::Args& args)
{
	PyObject* other;
	Vector3 v1;
	if (!args.parse(sig::distTo, &other) ||
		!vectorArgs::read<3, ScriptVector3>(other, v1, false))
		return nullptr;
	const Vector3& v = static_cast<ScriptVector3*>(self)->getVector();

	
	Vector3 rv = (v - v1);
	return PyFloat_FromDouble(KBEVec3Length(&rv)); //计算长度并返回
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector3::__py_pyDistSqrTo(PyObject* self, const script::Args& args)
{
	PyObject* other;
	Vector3 v1;
	if (!args.parse(sig::distSqrTo, &other) ||
		!vectorArgs::read<3, ScriptVector3>(other, v1, false))
		return nullptr;
	const Vector3& v = static_cast<ScriptVector3*>(self)->getVector();

	
	Vector3 rv = (v - v1);
	return PyFloat_FromDouble(KBEVec3LengthSq(&rv)); //计算点乘并返回
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector3::__py_pyCross2D(PyObject* self, const script::Args& args)
{
	Vector3 other;
	if (!vectorArgs::parse<3, ScriptVector3>(args, other))
		return nullptr;
	Vector3& v = static_cast<ScriptVector3*>(self)->getVector();
	return PyFloat_FromDouble(v[0] * other[2] - v[2] * other[0]);
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector3::__py_pyScale(PyObject* self, const script::Args& args)
{
	float factor;
	if (!args.parse(sig::scale, &factor))
		return nullptr;
	return new ScriptVector3(static_cast<ScriptVector3*>(self)->getVector() * factor);
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector3::__py_pyDot(PyObject* self, const script::Args& args)
{
	Vector3 other;
	if (!vectorArgs::parse<3, ScriptVector3>(args, other))
		return nullptr;
	Vector3& v = static_cast<ScriptVector3*>(self)->getVector();
	return PyFloat_FromDouble(KBEVec3Dot(&v, &other));
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector3::__py_pyNormalise(PyObject* self, PyObject* args)
{
	ScriptVector3* sv = static_cast<ScriptVector3*>(self);
	Vector3& v = sv->getVector();
	KBEVec3Normalize(&v, &v);
	sv->onPyPositionChanged();
	S_Return;
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector3::__py_pyTuple(PyObject* self, PyObject* args)
{
	PyObject* pyTup = PyTuple_New(VECTOR_SIZE);
	ScriptVector3* sv = static_cast<ScriptVector3*>(self);
	Vector3& v = sv->getVector();

	for(int i = 0; i < VECTOR_SIZE; ++i)
		PyTuple_SetItem(pyTup, i, PyFloat_FromDouble(v[i]));

	return pyTup;
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector3::__py_pyList(PyObject* self, PyObject* args)
{
	PyObject* pyList = PyList_New(VECTOR_SIZE);
	ScriptVector3* sv = static_cast<ScriptVector3*>(self);
	Vector3& v = sv->getVector();
	
	for (int i=0; i < VECTOR_SIZE; ++i)
		PyList_SetItem(pyList, i, PyFloat_FromDouble(v[i]));

	return pyList;
}

//-------------------------------------------------------------------------------------
PyObject* ScriptVector3::__py_pySet(PyObject* self, const script::Args& args)
{
	Vector3 value;
	if (!vectorArgs::parse<3, ScriptVector3>(args, value))
		return nullptr;
	static_cast<ScriptVector3*>(self)->setVectorFromPy(value);
	Py_RETURN_NONE;
}

//-------------------------------------------------------------------------------------
void ScriptVector3::setVector(const Vector3& v)
{
	*val_ = v; 
}

//-------------------------------------------------------------------------------------
void ScriptVector3::setVectorFromPy(const Vector3& v)
{
	setVector(v);
	onPyPositionChanged();
}

//-------------------------------------------------------------------------------------
void ScriptVector3::onPyPositionChanged()
{
	if(isRef_ && _pyVector3ChangedCallback != NULL)
	{
		(*_pyVector3ChangedCallback)();
	}
}

//-------------------------------------------------------------------------------------

}
}
