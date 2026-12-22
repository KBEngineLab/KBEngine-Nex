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

namespace KBEngine{	

//-------------------------------------------------------------------------------------
DataDownload * DataDownloadFactory::create(DataDownloadType dltype, PyObjectPtr objptr, 
		const std::string & desc, int16 id)
{
	switch(dltype)
	{
		case DATA_DOWNLOAD_STREAM_STRING:
			return new StringDataDownload(objptr, desc, id);
		case DATA_DOWNLOAD_STREAM_FILE:
			return new FileDataDownload(objptr, desc, id);
		default:
			break;
	};

	return NULL;
}
	
//-------------------------------------------------------------------------------------
bool DataDownloads::contains(const DataDownload& task) const
{
	const auto it = downloads_.find(task.id());
	return it != downloads_.end() && it->second == &task;
}

//-------------------------------------------------------------------------------------
int16 DataDownloads::freeID(int16 id) const
{
	if (id != -1 && downloads_.count(id) == 0)
		return id;

	// 按序寻找第一个空位，避免编号回绕后覆盖仍在传输的任务。
	int32 next = 1;
	for (const auto& entry : downloads_)
	{
		if (entry.first > next)
			break;
		if (entry.first == next)
			++next;
	}

	return next <= INT16_MAX ? static_cast<int16>(next) : -1;
}

//-------------------------------------------------------------------------------------
int16 DataDownloads::pushDownload(DataDownload* pdl)
{
	const int16 id = freeID(pdl->id());
	if (id == -1)
	{
		ERROR_MSG(fmt::format("DataDownloads::pushDownload: no free ID for proxy({}).\n", pdl->entityID()));
		delete pdl;
		return -1;
	}

	pdl->id(id);
	downloads_.emplace(id, pdl);
	auto& pool = Baseapp::getSingleton().threadPool();
	// 字符串在脚本线程已经转成 UTF-8，无需再占用工作线程执行空任务。
	if (pdl->type() == DataDownloadFactory::DATA_DOWNLOAD_STREAM_STRING)
		pool.addFiniTask(pdl);
	else
		pool.addTask(pdl);
	return id;
}

//-------------------------------------------------------------------------------------
}
