#pragma once

#include "py_binding.h"
#include "resmgr/resmgr.h"

namespace KBEngine::script
{
inline bool appendExtension(PyObject* item, std::wstring& extensions)
{
	if (!PyUnicode_Check(item))
	{
		PyErr_SetString(PyExc_TypeError, "listPathRes extension must contain only strings");
		return false;
	}
	wchar_t* text = PyUnicode_AsWideCharString(item, nullptr);
	if (!text)
		return false;
	extensions += text;
	PyMem_Free(text);
	return true;
}

// 三种应用共用同一套路径和扩展名语义。取序列元素可能执行 Python 代码，
// 每次只持有当前元素，在成功和异常路径上都要释放。
inline PyObject* listPathRes(const Args& args)
{
	PyObject* path;
	PyObject* extension = nullptr;
	if (!args.parse(sig::listPathRes, &path, &extension))
		return nullptr;
	if (!PyUnicode_Check(path) || !PyUnicode_GET_LENGTH(path))
	{
		PyErr_SetString(PyExc_TypeError, "listPathRes path must be a non-empty string");
		return nullptr;
	}
	std::wstring filter;
	if (!extension)
		filter = L"*";
	else if (PyUnicode_Check(extension))
	{
		if (!appendExtension(extension, filter))
			return nullptr;
	}
	else
	{
		const Py_ssize_t count = PySequence_Size(extension);
		if (count < 0)
			return nullptr;
		for (Py_ssize_t i = 0; i < count; ++i)
		{
			PyObject* item = PySequence_GetItem(extension, i);
			if (!item)
				return nullptr;
			const bool ok = appendExtension(item, filter);
			Py_DECREF(item);
			if (!ok)
				return nullptr;
			filter += L'|';
		}
	}
	if (filter.empty())
	{
		PyErr_SetString(PyExc_TypeError, "listPathRes extension must not be empty");
		return nullptr;
	}
	if (filter.front() == L'.')
		filter.erase(filter.begin());
	if (filter.empty())
		filter = L"*";

	Py_ssize_t length;
	const char* resource = PyUnicode_AsUTF8AndSize(path, &length);
	if (!resource)
		return nullptr;
	if (std::memchr(resource, '\0', length))
	{
		PyErr_SetString(PyExc_ValueError, "listPathRes path contains a null character");
		return nullptr;
	}
	std::wstring resolved;
	if (!strutil::utf82wchar(Resmgr::getSingleton().matchPath(resource), resolved))
	{
		PyErr_SetString(PyExc_UnicodeError, "listPathRes cannot decode resource path");
		return nullptr;
	}
	std::vector<std::wstring> results;
	Resmgr::getSingleton().listPathRes(resolved, filter, results);
	PyObject* tuple = PyTuple_New(results.size());
	if (!tuple)
		return nullptr;
	for (size_t i = 0; i < results.size(); ++i)
	{
		PyObject* entry = PyUnicode_FromWideChar(results[i].data(), results[i].size());
		if (!entry)
		{
			Py_DECREF(tuple);
			return nullptr;
		}
		PyTuple_SET_ITEM(tuple, i, entry);
	}
	return tuple;
}

// 只有 EntityApp 的签名包含 encoding。省略 mode 时必须使用 "r"，
// 否则 Py_BuildValue 的空指针会变成 None，而不是 io.open 的默认模式。
template<bool WithEncoding>
PyObject* openResource(const Args& args)
{
	const char* resource;
	const char* mode = "r";
	const char* encoding = nullptr;
	if constexpr (WithEncoding)
	{
		if (!args.parse(sig::openEncoded, &resource, &mode, &encoding))
			return nullptr;
	}
	else if (!args.parse(sig::open, &resource, &mode))
		return nullptr;

	const std::string path = Resmgr::getSingleton().matchRes(resource);
	PyObject* io = PyImport_ImportModule("io");
	if (!io)
		return nullptr;
	PyObject* file = encoding ?
		PyObject_CallMethod(io, "open", "ssis", path.c_str(), mode, -1, encoding) :
		PyObject_CallMethod(io, "open", "ss", path.c_str(), mode);
	Py_DECREF(io);
	return file;
}
}
