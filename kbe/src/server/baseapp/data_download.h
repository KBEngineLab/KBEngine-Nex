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

#ifndef KBE_DATA_DOWNLOAD_H
#define KBE_DATA_DOWNLOAD_H

#include <fstream>
#include <vector>

#include "common/common.h"
#include "pyscript/pyobject_pointer.h"
#include "thread/threadtask.h"

namespace KBEngine{

class Proxy;

class DataDownload : public thread::TPTask
{
public:
	DataDownload(const std::string& descr, int16 id);

	thread::TPTask::TPTaskState presentMainThread() override;

	void bindProxy(Proxy& proxy);
	ENTITY_ID entityID() const{ return entityID_; }

	void id(int16 i){ id_ = i; }
	int16 id() const{ return id_; }

	virtual int8 type() = 0;

protected:
	std::vector<char> chunk_;
	uint32 totalBytes_ = 0;
	uint32 totalSentBytes_ = 0;
	uint32 chunkOffset_ = 0;
	bool error_ = false;

private:
	std::string descr_;
	int16 id_;
	ENTITY_ID entityID_ = 0;
	uint64 sessionEpoch_ = 0;
	bool sentStart_ = false;
};

class StringDataDownload : public DataDownload
{
public:
	StringDataDownload(PyObjectPtr objptr, 
		const std::string & descr, int16 id);

	bool process() override;
	int8 type() override;
};

class FileDataDownload : public DataDownload
{
public:
	FileDataDownload(PyObjectPtr objptr, 
		const std::string & descr, int16 id);

	bool process() override;
	int8 type() override;

private:
	std::string path_;
	std::ifstream file_;
};

}

#endif // KBE_DATA_DOWNLOAD_H
