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

#ifndef KBE_BUFFERED_DBTASKS_H
#define KBE_BUFFERED_DBTASKS_H

// common include	
// #define NDEBUG
#include "dbtasks.h"
#include "common/common.h"
#include "common/memorystream.h"
#include "thread/threadtask.h"
#include "thread/threadguard.h"
#include "helper/debug_helper.h"

namespace KBEngine { 

/*
	数据库线程任务buffer
*/

class Buffered_DBTasks
{
public:
	typedef std::multimap<DBID, EntityDBTask*> DBID_TASKS_MAP;  
	typedef std::multimap<ENTITY_ID, EntityDBTask*> ENTITYID_TASKS_MAP;  
	
	Buffered_DBTasks();
	virtual ~Buffered_DBTasks();
	
	void addTask(EntityDBTask* pTask);

	EntityDBTask* tryGetNextTask(EntityDBTask* pTask);

	size_t size()
	{
		thread::ThreadGuard guard(&mutex_);
		return dbid_tasks_.size() + entityid_tasks_.size();
	}

	std::string getTasksinfos(size_t* count = nullptr)
	{
		// 任务出队后可能立即销毁，锁内只复制日志需要的数据。
		std::vector<std::pair<uint64, std::string>> tasks;
		size_t dbidCount;
		{
			thread::ThreadGuard guard(&mutex_);
			dbidCount = dbid_tasks_.size();
			tasks.reserve(dbidCount + entityid_tasks_.size());
			for (const auto& entry : dbid_tasks_)
				tasks.emplace_back(entry.first, entry.second ? entry.second->name() : "Null");
			for (const auto& entry : entityid_tasks_)
				tasks.emplace_back(entry.first, entry.second ? entry.second->name() : "Null");
		}

		if (count)
			*count = tasks.size();

		std::string ret;
		for (size_t i = 0; i < tasks.size(); ++i)
		{
			if (i == 0 || i == dbidCount || tasks[i - 1].first != tasks[i].first)
				ret += fmt::format("{}:(", tasks[i].first);
			ret += tasks[i].second;
			if (i + 1 == tasks.size() || i + 1 == dbidCount || tasks[i + 1].first != tasks[i].first)
				ret += "), ";
			else
				ret += ",";
		}

		return ret;
	}

	void dbInterfaceName(const std::string& dbInterfaceName) { dbInterfaceName_ = dbInterfaceName; }
	const std::string& dbInterfaceName() { return dbInterfaceName_; }

	/**
		提供给watcher使用
	*/
	uint32 dbid_tasksSize()
	{ 
		mutex_.lockMutex();
		uint32 ret = (uint32)dbid_tasks_.size(); 
		mutex_.unlockMutex();
		return ret;
	}

	/**
		提供给watcher使用
	*/
	uint32 entityid_tasksSize()
	{ 
		mutex_.lockMutex();
		uint32 ret = (uint32)entityid_tasks_.size(); 
		mutex_.unlockMutex();
		return ret;
	}

	/**
		提供给watcher使用
	*/
	std::string printBuffered_dbid();
	std::string printBuffered_entityID();
	std::string printBuffered_dbid_();
	std::string printBuffered_entityID_();

protected:
	bool hasTask_(DBID dbid);
	bool hasTask_(ENTITY_ID entityID);

	DBID_TASKS_MAP dbid_tasks_;
	ENTITYID_TASKS_MAP entityid_tasks_;

	KBEngine::thread::ThreadMutex mutex_;

	std::string dbInterfaceName_;
};

}

#endif // KBE_BUFFERED_DBTASKS_H
