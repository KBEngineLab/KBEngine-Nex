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

#include "baseapp.h"
#include "data_download.h"
#include "data_downloads.h"
#include "resmgr/resmgr.h"

#include "client_lib/client_interface.h"

namespace KBEngine{	

//-------------------------------------------------------------------------------------
DataDownload::DataDownload(const std::string& descr, int16 id):
descr_(descr),
id_(id)
{
}

//-------------------------------------------------------------------------------------
void DataDownload::bindProxy(Proxy& proxy)
{
	entityID_ = proxy.id();
	// 重连时 Proxy 可能不变，旧任务的剩余分片不能发给新连接。
	auto* channel = proxy.pChannel();
	if (channel)
		sessionEpoch_ = channel->sessionEpoch();
	else
		error_ = true;
}

//-------------------------------------------------------------------------------------
thread::TPTask::TPTaskState DataDownload::presentMainThread()
{
	// 读文件期间原 Proxy 可能已销毁，即使实体编号被复用也不能向新实体发送数据。
	SmartPointer<Entity> entity(Baseapp::getSingleton().findEntity(entityID_));
	if (!entity || entity->isDestroyed() || !PyObject_TypeCheck(entity.get(), Proxy::getScriptType()))
		return TPTASK_STATE_COMPLETED;

	auto* proxy = static_cast<Proxy*>(entity.get());
	if (!proxy->ownsDownload(*this))
		return TPTASK_STATE_COMPLETED;

	const auto finish = [this, proxy](bool success)
	{
		proxy->onStreamComplete(id_, success);
		return TPTASK_STATE_COMPLETED;
	};

	auto* channel = proxy->pChannel();
	if (error_ || !channel || channel->isDestroyed() || channel->condemn() > 0 ||
		channel->sessionEpoch() != sessionEpoch_)
		return finish(false);

	auto* bundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	if (!sentStart_)
	{
		bundle->newMessage(ClientInterface::onStreamDataStarted);
		(*bundle) << id_ << totalBytes_ << descr_ << type();
		if (!proxy->sendToClient(ClientInterface::onStreamDataStarted, bundle))
			return finish(false);

		sentStart_ = true;
		return TPTASK_STATE_CONTINUE_MAINTHREAD;
	}

	// 每个 Tick 最多发送一个数据分片，只有成功加入发送队列后才推进偏移量。
	constexpr uint32 maxPayload = GAME_PACKET_MAX_SIZE_TCP - sizeof(int16) - sizeof(uint32);
	const uint32 size = std::min(maxPayload, static_cast<uint32>(chunk_.size()) - chunkOffset_);
	bundle->newMessage(ClientInterface::onStreamDataRecv);
	(*bundle) << id_ << size;
	if (size > 0)
		bundle->append(chunk_.data() + chunkOffset_, size);

	if (!proxy->sendToClient(ClientInterface::onStreamDataRecv, bundle))
		return finish(false);

	chunkOffset_ += size;
	totalSentBytes_ += size;
	if (chunkOffset_ < chunk_.size())
		return TPTASK_STATE_CONTINUE_MAINTHREAD;
	if (totalSentBytes_ < totalBytes_)
		return TPTASK_STATE_CONTINUE_CHILDTHREAD;

	bundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	bundle->newMessage(ClientInterface::onStreamDataCompleted);
	(*bundle) << id_;
	return finish(proxy->sendToClient(ClientInterface::onStreamDataCompleted, bundle));
}

//-------------------------------------------------------------------------------------
StringDataDownload::StringDataDownload(PyObjectPtr objptr, 
							const std::string & descr, int16 id):
DataDownload(descr, id)
{
	Py_ssize_t size = 0;
	const char* data = PyUnicode_AsUTF8AndSize(objptr.get(), &size);
	if (!data || static_cast<uint64>(size) > UINT32_MAX)
	{
		if (!data)
			SCRIPT_ERROR_CHECK();
		error_ = true;
		return;
	}

	totalBytes_ = static_cast<uint32>(size);
	chunk_.assign(data, data + size);
}

//-------------------------------------------------------------------------------------
bool StringDataDownload::process()
{
	return false;
}

//-------------------------------------------------------------------------------------
int8 StringDataDownload::type()
{
	return static_cast<int8>(DataDownloadFactory::DATA_DOWNLOAD_STREAM_STRING);
}

//-------------------------------------------------------------------------------------
FileDataDownload::FileDataDownload(PyObjectPtr objptr, 
							const std::string & descr, int16 id):
DataDownload(descr, id)
{
	const char* path = PyUnicode_AsUTF8(objptr.get());
	if (!path)
	{
		SCRIPT_ERROR_CHECK();
		error_ = true;
		return;
	}
	path_ = path;
}

//-------------------------------------------------------------------------------------
bool FileDataDownload::process()
{
	if (error_)
		return false;

	// 资源池按路径共享读指针。每个任务单独打开一次，后续分块顺序读，不受缓存过期时间影响。
	if (!file_.is_open())
	{
		file_.open(Resmgr::getSingleton().matchRes(path_), std::ios::binary | std::ios::ate);
		const std::streamoff size = file_.tellg();
		if (size < 0 || size > UINT32_MAX || !file_.seekg(0))
		{
			ERROR_MSG(fmt::format("FileDataDownload::process: cannot read {} (size={}).\n", path_, size));
			error_ = true;
			return false;
		}
		totalBytes_ = static_cast<uint32>(size);
	}

	constexpr uint32 chunkSize = 65535;
	const uint32 size = std::min(chunkSize, totalBytes_ - totalSentBytes_);
	chunk_.resize(size);
	chunkOffset_ = 0;
	// 文件可能在传输期间被截短，不能把未读到的部分算作下一批有效数据。
	if (size > 0 && !file_.read(chunk_.data(), size))
	{
		ERROR_MSG(fmt::format("FileDataDownload::process: short read {} at {}, expected {}, got {}.\n",
			path_, totalSentBytes_, size, file_.gcount()));
		error_ = true;
	}

	if (error_ || totalSentBytes_ + size == totalBytes_)
		file_.close();

	return false;
}

//-------------------------------------------------------------------------------------
int8 FileDataDownload::type()
{
	return static_cast<int8>(DataDownloadFactory::DATA_DOWNLOAD_STREAM_FILE);
}


//-------------------------------------------------------------------------------------
}
