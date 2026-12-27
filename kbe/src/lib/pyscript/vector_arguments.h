#pragma once

#include "py_binding.h"

namespace KBEngine::script::vectorArgs
{
inline bool component(PyObject* value, float& out)
{
	if (!value)
	{
		PyErr_SetString(PyExc_TypeError, "cannot delete a vector component");
		return false;
	}
	if (PyFloat_CheckExact(value))
	{
		out = static_cast<float>(PyFloat_AS_DOUBLE(value));
		return true;
	}
	const double number = PyFloat_AsDouble(value);
	if (number == -1.0 && PyErr_Occurred())
		return false;
	out = static_cast<float>(number);
	return true;
}

template<int N, class Vector>
int assign(Vector& vector, Py_ssize_t index, PyObject* value)
{
	if (index < 0 || index >= N)
	{
		PyErr_SetString(PyExc_IndexError, "Vector assignment index out of range");
		return -1;
	}
	// __float__ 能执行脚本并解除实体引用，转换成功后再取得写入目标。
	float number;
	if (!component(value, number))
		return -1;
	vector.getVector()[static_cast<int>(index)] = number;
	return 0;
}

// 运算符遇到不匹配的类型或维数应允许 Python 尝试反向运算；序列自身的异常则必须保留。
// 将长度检查与读取放在一起，避免重复执行自定义序列的 __len__。
template<int N, class ScriptVector, class Vector>
bool readOperand(PyObject* object, Vector& out)
{
	// 直接复制引擎向量，避免逐分量创建 Python float 和重复分派序列协议。
	if (PyObject_TypeCheck(object, ScriptVector::getScriptType()))
	{
		out = static_cast<ScriptVector*>(object)->getVector();
		return true;
	}
	if (!PySequence_Check(object) || PySequence_Size(object) != N)
		return false;
	for (int i = 0; i < N; ++i)
	{
		PyObject* item = PySequence_GetItem(object, i);
		if (!item)
			return false;
		const bool ok = component(item, out[i]);
		Py_DECREF(item);
		if (!ok)
			return false;
	}
	return true;
}

inline PyObject* operandFailure()
{
	if (PyErr_Occurred())
		return nullptr;
	Py_RETURN_NOTIMPLEMENTED;
}

template<int N, class ScriptVector, class Vector>
bool read(PyObject* object, Vector& out, bool allowScalar)
{
	if (!object)
	{
		PyErr_SetString(PyExc_TypeError, "cannot delete a vector");
		return false;
	}
	if (readOperand<N, ScriptVector>(object, out))
		return true;
	if (PyErr_Occurred())
		return false;
	if (allowScalar && !PySequence_Check(object))
	{
		float scalar;
		if (!component(object, scalar))
			return false;
		for (int i = 0; i < N; ++i)
			out[i] = scalar;
		return true;
	}
	PyErr_Format(PyExc_TypeError, "expected a sequence of %d numbers", N);
	return false;
}

template<size_t N, class Vector, size_t... I>
bool coordinates(const Args& args, const sig::Signature<N>& signature, Vector& out,
	std::index_sequence<I...>)
{
	PyObject* const* values = args.values;
	std::array<PyObject*, N> ordered{};
	if (args.size() != N || (args.names && !args.bindKeywords(signature, ordered.data(), N)))
		return PyArg_ParseArrayAndKeywords(args.values, args.count, args.names, signature.format,
			signature.names.data(), &out[I]...) != 0;
	if (args.names)
		values = ordered.data();
	for (int i = 0; i < static_cast<int>(N); ++i)
	{
		if (!component(values[i], out[i]))
			return false;
	}
	return true;
}

template<int N, class ScriptVector, class Vector>
bool parse(const Args& args, Vector& out)
{
	if (args.size() == 1)
	{
		PyObject* value;
		if (!args.names)
			value = args.values[0];
		else if (!args.parse(sig::value, &value))
			return false;
		return read<N, ScriptVector>(value, out, true);
	}
	if constexpr (N == 2)
		return coordinates(args, sig::xy, out, std::make_index_sequence<N>{});
	else if constexpr (N == 3)
		return coordinates(args, sig::xyz, out, std::make_index_sequence<N>{});
	else
		return coordinates(args, sig::xyzw, out, std::make_index_sequence<N>{});
}

// tp_new 的 ABI 固定为 tuple/dict，不将普通方法的 FASTCALL 参数重新打包。
template<int N, class ScriptVector, class Vector>
bool construct(PyObject* args, PyObject* kwargs, Vector& out)
{
	const auto size = PyTuple_GET_SIZE(args) + (kwargs ? PyDict_Size(kwargs) : 0);
	if (!size)
		return true;
	if (size == 1)
	{
		PyObject* value;
		return PyArg_ParseTupleAndKeywords(args, kwargs, sig::value.format, sig::value.names.data(), &value) &&
			read<N, ScriptVector>(value, out, true);
	}
	if constexpr (N == 2)
		return PyArg_ParseTupleAndKeywords(args, kwargs, sig::xy.format, sig::xy.names.data(), &out[0], &out[1]);
	else if constexpr (N == 3)
		return PyArg_ParseTupleAndKeywords(args, kwargs, sig::xyz.format, sig::xyz.names.data(), &out[0], &out[1], &out[2]);
	else
		return PyArg_ParseTupleAndKeywords(args, kwargs, sig::xyzw.format, sig::xyzw.names.data(), &out[0], &out[1], &out[2], &out[3]);
}
}
