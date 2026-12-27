#pragma once

#include "dbmgr_interface.h"
#include "network/channel.h"
#include "pyscript/py_binding.h"
#include "server/callbackmgr.h"
#include "server/components.h"

namespace KBEngine
{
// 命令和回调借用当前 Python 调用的参数，必须在返回脚本前完成写流和回调登记。
struct RawDatabaseCommand
{
	static constexpr size_t headerSize = sizeof(ENTITY_ID) + sizeof(uint16) +
		sizeof(COMPONENT_ID) + sizeof(COMPONENT_TYPE) + sizeof(CALLBACK_ID) + sizeof(ArraySize);

	const char* data = nullptr;
	PyObject* callback = nullptr;
	ENTITY_ID entityID = -1;
	uint16 dbInterfaceIndex = 0;
	ArraySize size = 0;

	bool parse(const script::Args& args)
	{
		const char* name = "default";
		Py_ssize_t length;
		if (!args.parse(script::sig::executeRawDatabaseCommand, &data, &length, &callback, &entityID, &name))
			return false;
		if (callback == Py_None)
			callback = nullptr;
		if (callback && !PyCallable_Check(callback))
		{
			PyErr_SetString(PyExc_TypeError, "executeRawDatabaseCommand callback must be callable or None");
			return false;
		}
		// 原始命令也允许纯数据库接口，不能套用实体持久化的接口限制。
		const int index = g_kbeSrvConfig.dbInterfaceName2dbInterfaceIndex(name);
		if (index < 0 || index > UINT16_MAX)
		{
			PyErr_Format(PyExc_TypeError, "executeRawDatabaseCommand: invalid dbInterfaceName '%s'", name);
			return false;
		}
		// DBMgr 本地和网络请求均由 MemoryStream 解码，达到 MAX_SIZE 即会溢出。
		if (length < 0 || static_cast<size_t>(length) >= MemoryStream::MAX_SIZE - headerSize)
		{
			PyErr_SetString(PyExc_OverflowError, "executeRawDatabaseCommand: command too large");
			return false;
		}
		dbInterfaceIndex = static_cast<uint16>(index);
		size = static_cast<ArraySize>(length);
		return true;
	}

	template<class Stream>
	void write(Stream& stream, CALLBACK_ID callbackID) const
	{
		stream << entityID << dbInterfaceIndex << g_componentID << g_componentType << callbackID << size;
		stream.append(data, size);
	}

	bool send(Components::ComponentInfos* manager, PY_CALLBACKMGR& callbacks) const
	{
		if (!manager || !manager->cid || !manager->pChannel ||
			manager->pChannel->isDestroyed() || manager->pChannel->condemn())
		{
			PyErr_SetString(PyExc_RuntimeError, "executeRawDatabaseCommand: DBMgr unavailable");
			return false;
		}

		auto* bundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
		bundle->newMessage(DbmgrInterface::executeRawDatabaseCommand);
		const CALLBACK_ID id = callback ? callbacks.save(callback,
			CallbackSourceContext::component(DBMGR_TYPE, manager->cid, manager->pChannel->sessionEpoch())) : 0;
		write(*bundle, id);
		manager->pChannel->send(bundle);
		return true;
	}
};
}
