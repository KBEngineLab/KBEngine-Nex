#pragma once

#include "pyscript/kbe_python.h"
#include <array>
#include <climits>
#include <cstring>
#include <limits>
#include <tuple>
#include <type_traits>

namespace KBEngine::script
{
namespace sig
{
template<size_t N>
struct Signature
{
	const char* format;
	std::array<const char*, N + 1> names;
	std::array<size_t, N> lengths;
	size_t required;
};

// 参数名和格式串共享静态存储，不跨解释器缓存 Python 对象。
template<size_t... Lengths>
constexpr auto make(const char* format, const char (&... names)[Lengths])
{
	size_t required = 0;
	for (const char* p = format; *p && *p != ':' && *p != '|'; ++p)
		if (*p != '#')
			++required;
	return Signature<sizeof...(Lengths)>{format, {names..., nullptr}, {(Lengths - 1)...}, required};
}

// 此表只使用标量格式；长度修饰符 # 会额外占用一个输出指针，但不是公开参数。
constexpr size_t arity(const char* format)
{
	size_t result = 0;
	for (; *format && *format != ':'; ++format)
		if (*format != '|' && *format != '#')
			++result;
	return result;
}

#define KBE_SIGNATURE(ID, FORMAT, ...) \
	inline constexpr auto ID = make(FORMAT, __VA_ARGS__); \
	static_assert(arity(FORMAT) + 1 == ID.names.size());
#include "py_signatures.def"
#undef KBE_SIGNATURE
}

// I/K 适合位掩码，但不能用于标识符：截断可能把请求投递给另一个实体。
// 保留整数协议，且只在转换成功后更新目标，避免属性赋值失败时污染原值。
template<class T>
bool parseUnsigned(PyObject* value, T& out)
{
	static_assert(std::is_unsigned_v<T> && sizeof(T) <= sizeof(unsigned long long));
	if (!value)
	{
		PyErr_SetString(PyExc_TypeError, "cannot delete an unsigned integer attribute");
		return false;
	}
	PyObject* index = PyNumber_Index(value);
	if (!index)
		return false;
	const auto number = PyLong_AsUnsignedLongLong(index);
	Py_DECREF(index);
	if (number == ULLONG_MAX && PyErr_Occurred())
		return false;
	if constexpr (sizeof(T) < sizeof(number))
	{
		if (number > (std::numeric_limits<T>::max)())
		{
			PyErr_Format(PyExc_OverflowError, "integer exceeds unsigned %zu-bit range", sizeof(T) * CHAR_BIT);
			return false;
		}
	}
	out = static_cast<T>(number);
	return true;
}

template<class T>
bool parseBoundedUnsigned(PyObject* value, T& out, T maximum, const char* name)
{
	T parsed;
	if (!parseUnsigned(value, parsed))
		return false;
	if (parsed > maximum)
	{
		PyErr_Format(PyExc_ValueError, "%s must not exceed %llu", name, static_cast<unsigned long long>(maximum));
		return false;
	}
	out = parsed;
	return true;
}

// FASTCALL 借用的参数只在调用期间有效。关键字值紧随位置参数，names 只包含名称。
struct Args
{
	PyObject* const* values;
	Py_ssize_t count;
	PyObject* names;

	Py_ssize_t size() const { return count + (names ? PyTuple_GET_SIZE(names) : 0); }

	// 只处理连续提供的参数。跳过可选项、重复、未知名称及 str 子类交回 CPython，
	// 快速匹配阶段不做类型转换，避免失败回退时执行两次用户的 __index__ / __float__。
	template<size_t N>
	bool bindKeywords(const sig::Signature<N>& signature, PyObject** ordered, size_t total) const
	{
		if (total > N || total < signature.required)
			return false;
		const size_t positional = static_cast<size_t>(count);
		for (size_t i = 0; i < positional; ++i)
			ordered[i] = values[i];
		size_t firstFree = positional;
		for (size_t i = positional; i < total; ++i)
		{
			PyObject* name = PyTuple_GET_ITEM(names, i - positional);
			if (!PyUnicode_CheckExact(name) || !PyUnicode_IS_ASCII(name))
				return false;
			const size_t length = static_cast<size_t>(PyUnicode_GET_LENGTH(name));
			const auto* data = PyUnicode_1BYTE_DATA(name);
			// 顺序传参时已匹配的前缀无需重扫；乱序时保留前面的空位。
			size_t slot = firstFree;
			for (; slot < total; ++slot)
				if (!ordered[slot] && signature.lengths[slot] == length &&
					std::memcmp(data, signature.names[slot], length) == 0)
					break;
			if (slot == total)
				return false;
			ordered[slot] = values[i];
			if (slot == firstFree)
				++firstFree;
		}
		return true;
	}

	template<size_t N, class... T>
	bool parse(const sig::Signature<N>& signature, T*... outputs) const
	{
		if (names)
		{
			std::array<PyObject*, N> ordered{};
			const auto total = size();
			if (bindKeywords(signature, ordered.data(), total))
				return Args{ordered.data(), total, nullptr}.parsePositional(signature, outputs...);
			return PyArg_ParseArrayAndKeywords(values, count, names, signature.format,
				signature.names.data(), outputs...) != 0;
		}
		return parsePositional(signature, outputs...);
	}

	// 同一组以无符号标识符开头的接口共用转换，避免某个重载又按位掩码解析。
	template<size_t N, class Id, class... T>
	bool parseUnsignedFirst(const sig::Signature<N>& signature, Id* id, T*... outputs) const
	{
		PyObject* value;
		return parse(signature, &value, outputs...) && parseUnsigned(value, *id);
	}

private:
	template<size_t N, class... T>
	bool parsePositional(const sig::Signature<N>& signature, T*... outputs) const
	{
		// 常见的单参数调用无须遍历格式串。非内置类型仍由 CPython 处理。
		if (count == 1 && (signature.format[1] == ':' || signature.format[1] == '|'))
		{
			auto* first = std::get<0>(std::tie(outputs...));
			using First = std::remove_pointer_t<decltype(first)>;
			if constexpr (std::is_same_v<First, PyObject*>)
			{
				if (signature.format[0] == 'O')
				{
					*first = values[0];
					return true;
				}
			}
			else if constexpr (std::is_same_v<First, int>)
			{
				if (signature.format[0] == 'i' && PyLong_CheckExact(values[0]))
				{
					*first = PyLong_AsInt(values[0]);
					return *first != -1 || !PyErr_Occurred();
				}
			}
			else if constexpr (std::is_same_v<First, unsigned int>)
			{
				if (signature.format[0] == 'I' && PyLong_CheckExact(values[0]))
				{
					// 常用偏移量直接取整数。负数和超宽整数交给 I 解析器处理掩码和溢出警告。
					int overflow;
					const auto value = PyLong_AsLongLongAndOverflow(values[0], &overflow);
					if (!overflow && value >= 0 && value <= UINT_MAX)
					{
						*first = static_cast<unsigned int>(value);
						return true;
					}
				}
			}
		}
		return PyArg_ParseArray(values, count, signature.format, outputs...) != 0;
	}
};

template<PyObject* (*Handler)(PyObject*, const Args&)>
PyObject* fastCall(PyObject* self, PyObject* const* values, Py_ssize_t count, PyObject* names)
{
	return Handler(self, {values, count, names});
}

template<class C, auto Method>
PyObject* noArgs(PyObject* self, PyObject*)
{
	return (static_cast<C*>(self)->*Method)();
}

template<auto Method, const auto& Signature>
struct TypedMethod
{
	template<class C, class... T>
	static PyObject* invoke(PyObject* self, const Args& args, PyObject* (C::*method)(T...))
	{
		static_assert(sizeof...(T) + 1 == Signature.names.size());
		std::tuple<T...> params;
		return std::apply([&](auto&... values) -> PyObject* {
			if (!args.parse(Signature, &values...))
				return nullptr;
			return (static_cast<C*>(self)->*method)(values...);
		}, params);
	}

	static PyObject* call(PyObject* self, PyObject* const* values, Py_ssize_t count, PyObject* names)
	{
		return invoke(self, {values, count, names}, Method);
	}
};
}
