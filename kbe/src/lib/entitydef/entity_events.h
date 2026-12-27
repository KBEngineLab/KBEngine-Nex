/*
This source file is part of KBEngine.
*/

#ifndef KBE_ENTITY_EVENTS_H
#define KBE_ENTITY_EVENTS_H

#include "pyscript/scriptobject.h"

#include <string>
#include <vector>

namespace KBEngine
{

class MemoryStream;

class EntityEvents
{
public:
	static PyObject* pyRegister(PyObject* entity, const script::Args& args)
	{
		const char* eventName = NULL;
		PyObject* callback = NULL;
		if (!args.parse(script::sig::registerEvent, &eventName, &callback))
			return NULL;
		if (!PyCallable_Check(callback))
		{
			PyErr_SetString(PyExc_TypeError, "registerEvent callback must be callable");
			return NULL;
		}

		const int added = registerCallback(entity, eventName, callback);
		if (added < 0)
			return NULL;
		return PyBool_FromLong(added);
	}

	static PyObject* pyDeregister(PyObject* entity, const script::Args& args)
	{
		const char* eventName = NULL;
		PyObject* callback = NULL;
		if (!args.parse(script::sig::deregisterEvent, &eventName, &callback))
			return NULL;

		PyObject* registry = getRegistry(entity, false);
		if (registry == NULL)
		{
			PyErr_Clear();
			Py_RETURN_FALSE;
		}
		PyObject* callbacks = PyDict_GetItemString(registry, eventName);
		if (callbacks == NULL)
		{
			Py_DECREF(registry);
			Py_RETURN_FALSE;
		}

		const Py_ssize_t index = PySequence_Index(callbacks, callback);
		if (index < 0)
		{
			PyErr_Clear();
			Py_DECREF(registry);
			Py_RETURN_FALSE;
		}
		if (PySequence_DelItem(callbacks, index) != 0)
		{
			Py_DECREF(registry);
			return NULL;
		}
		if (PyList_GET_SIZE(callbacks) == 0 && PyDict_DelItemString(registry, eventName) != 0)
			PyErr_Clear();
		Py_DECREF(registry);
		Py_RETURN_TRUE;
	}

	static PyObject* pyFire(PyObject* entity, const script::Args& args)
	{
		// 事件载荷仅允许位置参数。存在关键字时不截断参数，防止漏检重名和未知关键字。
		const char* eventName;
		script::Args head = args;
		if (!head.names && head.count > 1)
			head.count = 1;
		if (!head.parse(script::sig::fireEvent, &eventName))
			return nullptr;

		PyObject* registry = getRegistry(entity, false);
		if (registry == NULL)
		{
			PyErr_Clear();
			Py_RETURN_TRUE;
		}
		PyObject* callbacks = PyDict_GetItemString(registry, eventName);
		if (callbacks == NULL)
		{
			Py_DECREF(registry);
			Py_RETURN_TRUE;
		}

		// 回调允许在触发期间注销自身，快照保证当前轮次的列表迭代稳定。
		// Callbacks may deregister themselves during dispatch; a snapshot keeps this pass stable.
		PyObject* snapshot = PySequence_List(callbacks);
		Py_DECREF(registry);
		if (snapshot == NULL)
			return NULL;

		const Py_ssize_t callbackCount = PyList_GET_SIZE(snapshot);
		for (Py_ssize_t index = 0; index < callbackCount; ++index)
		{
			PyObject* result = PyObject_Vectorcall(PyList_GET_ITEM(snapshot, index),
				args.count > 1 ? args.values + 1 : nullptr, args.count > 1 ? args.count - 1 : 0, nullptr);
			if (result != NULL)
				Py_DECREF(result);
			else
				PyErr_PrintEx(0);
		}
		Py_DECREF(snapshot);
		Py_RETURN_TRUE;
	}

	static void clear(PyObject* entity)
	{
		PyObject* dict = PyObject_GetAttrString(entity, "__dict__");
		if (dict == NULL)
		{
			PyErr_Clear();
			return;
		}
		if (PyDict_DelItemString(dict, registryKey()) != 0)
			PyErr_Clear();
		Py_DECREF(dict);
	}

	static void addToStream(PyObject* entity, MemoryStream& stream);
	static bool createFromStream(PyObject* entity, MemoryStream& stream);

	struct MigratedCallback
	{
		std::string ownerName;
		std::string methodName;
	};
	struct MigratedEvent
	{
		std::string eventName;
		std::vector<MigratedCallback> callbacks;
	};
	using MigratedEvents = std::vector<MigratedEvent>;
	static bool readMigratedEvents(MemoryStream& stream, MigratedEvents& result);
	static void installMigratedEvents(PyObject* entity, const MigratedEvents& events);

private:
	static int registerCallback(PyObject* entity, const char* eventName, PyObject* callback)
	{
		PyObject* registry = getRegistry(entity, true);
		if (registry == NULL)
			return -1;

		PyObject* callbacks = PyDict_GetItemString(registry, eventName);
		if (callbacks == NULL)
		{
			callbacks = PyList_New(0);
			if (callbacks == NULL || PyDict_SetItemString(registry, eventName, callbacks) != 0)
			{
				Py_XDECREF(callbacks);
				Py_DECREF(registry);
				return -1;
			}
			Py_DECREF(callbacks);
			callbacks = PyDict_GetItemString(registry, eventName);
		}

		const int contains = PySequence_Contains(callbacks, callback);
		if (contains < 0)
		{
			Py_DECREF(registry);
			return -1;
		}

		if (contains != 0)
		{
			Py_DECREF(registry);
			return 0;
		}

		const int added = PyList_Append(callbacks, callback);
		Py_DECREF(registry);
		if (added != 0)
			return -1;
		return 1;
	}

	static const char* registryKey()
	{
		return "__kbe_entity_events__";
	}

	static PyObject* getRegistry(PyObject* entity, bool create)
	{
		PyObject* dict = PyObject_GetAttrString(entity, "__dict__");
		if (dict == NULL)
			return NULL;
		PyObject* registry = PyDict_GetItemString(dict, registryKey());
		if (registry != NULL)
		{
			Py_INCREF(registry);
			Py_DECREF(dict);
			return registry;
		}
		if (!create)
		{
			Py_DECREF(dict);
			return NULL;
		}

		registry = PyDict_New();
		if (registry == NULL || PyDict_SetItemString(dict, registryKey(), registry) != 0)
		{
			Py_XDECREF(registry);
			Py_DECREF(dict);
			return NULL;
		}
		Py_DECREF(dict);
		return registry;
	}
};

}

#endif // KBE_ENTITY_EVENTS_H
