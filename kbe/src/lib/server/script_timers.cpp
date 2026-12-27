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


#include "script_timers.h"
#include "server/serverapp.h"
#include "pyscript/pickler.h"
#include "pyscript/script.h"
#include "pyscript/pyobject_pointer.h"
#include "common/smartpointer.h"
#include <cmath>
#include <limits>

namespace KBEngine
{

ServerApp * g_pApp = NULL;
ScriptTimers * g_pTimers = NULL;

//-------------------------------------------------------------------------------------
ScriptTimers::ScriptTimers()
{
}

//-------------------------------------------------------------------------------------
ScriptTimers::~ScriptTimers()
{
	// DEBUG_MSG("ScriptTimers::~ScriptTimers: timers_size(%d).\n", map_.size());
	cancelAll();
}

//-------------------------------------------------------------------------------------
void ScriptTimers::initialize(ServerApp & app)
{
	KBE_ASSERT(g_pApp == NULL);
	g_pApp = &app;
}

//-------------------------------------------------------------------------------------
void ScriptTimers::finalise(ServerApp & app)
{
	KBE_ASSERT(g_pApp == &app);
	g_pApp = NULL;
}

//-------------------------------------------------------------------------------------
ScriptID ScriptTimers::addTimer( float initialOffset,
		float repeatOffset, int userArg, TimerHandler * pHandler )
{
	if (!g_pApp)
		return 0;
	return addTimer(g_pApp->timers(), g_kbeSrvConfig.gameUpdateHertz(),
		initialOffset, repeatOffset, userArg, pHandler);
}

// 客户端和服务器都按游戏 Tick 推进，但每个 Bot 有独立的队列，不能借用 ServerApp。
ScriptID ScriptTimers::addTimer(Timers& queue, int hertz, float initialOffset,
	float repeatOffset, int userArg, TimerHandler* pHandler)
{
	if (hertz <= 0 || !std::isfinite(initialOffset) || !std::isfinite(repeatOffset))
		return 0;
	if (initialOffset < 0.f)
	{
		WARNING_MSG(fmt::format("ScriptTimers::addTimer: Negative timer offset ({})\n",
				initialOffset));

		initialOffset = 0.f;
	}

	// 仅将相对间隔转为浮点数，避免长时间运行后当前 Tick 被 float 舍入。
	const float delay = initialOffset * hertz;
	const float period = repeatOffset * hertz;
	const auto remaining = (std::numeric_limits<GameTime>::max)() - g_kbetime;
	if (static_cast<double>(delay) > remaining || static_cast<double>(period) > remaining)
		return 0;
	const GameTime initialTicks = g_kbetime + static_cast<GameTime>(delay);
	GameTime repeatTicks = 0;

	if (repeatOffset > 0.f)
	{
		repeatTicks = static_cast<GameTime>(period);
		if (repeatTicks < 1)
		{
			repeatTicks = 1;
		}
	}

	const ScriptID id = getNewID();
	if (!id)
		return 0;
	const TimerHandle handle = queue.add(initialTicks, repeatTicks, pHandler, (void *)(intptr_t)userArg);
	map_.emplace_hint(map_.end(), id, handle);
	return id;
}

//-------------------------------------------------------------------------------------
ScriptID ScriptTimers::getNewID()
{
	// ID 从 1 开始。连续分配时可直接追加；有空洞（包括迁移恢复）时仍优先复用最小 ID。
	if (map_.empty())
		return 1;
	if (map_.size() >= (std::numeric_limits<ScriptID>::max)())
		return 0;
	if (map_.begin()->first == 1 && static_cast<size_t>(map_.rbegin()->first) == map_.size())
		return static_cast<ScriptID>(map_.size() + 1);

	ScriptID id = 1;
	for (const auto& entry : map_)
	{
		if (entry.first > id)
			break;
		if (entry.first == id)
			++id;
	}
	return id;
}

//-------------------------------------------------------------------------------------
bool ScriptTimers::delTimer(ScriptID timerID)
{
	Map::iterator iter = map_.find( timerID );

	if (iter != map_.end())
	{
		TimerHandle handle = iter->second;
		handle.cancel();
		return true;
	}

	return false;
}

//-------------------------------------------------------------------------------------
void ScriptTimers::releaseTimer( TimerHandle handle )
{
	const auto iter = findTimer(handle);
	KBE_ASSERT(iter != map_.end());
	if (iter != map_.end())
		map_.erase(iter);
}

//-------------------------------------------------------------------------------------
void ScriptTimers::cancelAll()
{
	// 释放 Python 回调可能触发析构并同步取消同一实体的其他定时器。
	while (!map_.empty())
	{
		TimerHandle handle = map_.begin()->second;
		handle.cancel();
	}
}

//-------------------------------------------------------------------------------------
ScriptID ScriptTimers::getIDForHandle(TimerHandle handle) const
{
	Map::const_iterator iter = this->findTimer( handle );

	return (iter != map_.end()) ? iter->first : 0;
}

//-------------------------------------------------------------------------------------
ScriptTimers::Map::const_iterator ScriptTimers::findTimer(TimerHandle handle) const
{
	Map::const_iterator iter = map_.begin();

	while (iter != map_.end())
	{
		if (iter->second == handle)
		{
			return iter;
		}

		++iter;
	}

	return iter;
}

//-------------------------------------------------------------------------------------
void ScriptTimers::directAddTimer(ScriptID tid, TimerHandle handle)
{
	map_[tid] = handle;
}

//-------------------------------------------------------------------------------------
namespace ScriptTimersUtil
{

ScriptID addTimer( ScriptTimers ** ppTimers,
								float initialOffset, float repeatOffset, int userArg,
								TimerHandler * pHandler )
{
	ScriptTimers *& rpTimers = *ppTimers;

	if (rpTimers == NULL)
	{
		rpTimers = new ScriptTimers;
	}

	return rpTimers->addTimer( initialOffset, repeatOffset,
			userArg, pHandler );
}

//-------------------------------------------------------------------------------------
bool delTimer(ScriptTimers * pTimers, ScriptID timerID)
{
	return pTimers && pTimers->delTimer( timerID );
}

//-------------------------------------------------------------------------------------
void cancelAll( ScriptTimers * pTimers )
{
	if (pTimers)
	{
		pTimers->cancelAll();
	}
}

//-------------------------------------------------------------------------------------
void releaseTimer( ScriptTimers ** ppTimers, TimerHandle handle )
{
	ScriptTimers *& rpTimers = *ppTimers;
	KBE_ASSERT( rpTimers );

	rpTimers->releaseTimer( handle );

	if (rpTimers->isEmpty())
	{
		delete rpTimers;
		rpTimers = NULL;
	}
}

//-------------------------------------------------------------------------------------
ScriptID getIDForHandle( ScriptTimers * pTimers,
		TimerHandle handle )
{
	if (pTimers == NULL)
	{
		return 0;
	}

	return pTimers->getIDForHandle( handle );
}

//-------------------------------------------------------------------------------------

}

}



