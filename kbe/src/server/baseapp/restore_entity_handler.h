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

#ifndef KBE_RESTORE_ENTITY_HANDLER_H
#define KBE_RESTORE_ENTITY_HANDLER_H

#include "helper/debug_helper.h"
#include "common/common.h"
#include "server/cell_recovery.h"

#include <map>

namespace KBEngine{

class Entity;
class EntityCall;

class RestoreEntityHandler : public Task
{
	struct RestoreData
	{
		ENTITY_ID id = 0;
		bool creatingCell = false;
		bool processed = false;
		SPACE_ID spaceID = 0;
		EntityCall* cell = nullptr;
	};
	struct WatchedTeleport
	{
		SPACE_ID space;
		uint64 epoch;
	};
	struct RestoreProbe
	{
		uint64 session;
		bool ready;
	};

public:
	RestoreEntityHandler(CellRecovery::LegacyRestoreSource source, Network::NetworkInterface& networkInterface);
	~RestoreEntityHandler();
	
	bool process();
	
	void pushEntity(ENTITY_ID id);
	void watchTeleport(ENTITY_ID id, SPACE_ID space, uint64 epoch);
	void failSpace(ENTITY_ID id, SPACE_ID space);

	/** 
		某个baseapp上的space恢复了cell， 判断当前baseapp是否有相关entity需要恢复cell
	*/
	void onRestoreSpaceCellFromOtherBaseapp(COMPONENT_ID cellappID,
		SPACE_ID spaceID, ENTITY_ID spaceEntityID, ENTITY_SCRIPT_UID utype, bool destroyed);

	/** 
		是否允许进行恢复
	*/
	void onRestoreProbeReply(COMPONENT_ID cid, uint64 session, bool ready);

	const CellRecovery::LegacyRestoreSource& source() const { return source_; }
	COMPONENT_ID cellappID() const { return source_.cid; }
private:
	void start();
	void publishRestoredSpace(RestoreData& data, Entity* entity);
	bool probeForRestore(uint64 now);

	Network::NetworkInterface & networkInterface_;
	std::vector<RestoreData> entities_;
	bool inProcess_;

	std::vector<RestoreData> restoreSpaces_;
	std::vector<RestoreData> otherRestoredSpaces_;

	// 目标尚未拒绝时只记录 Space 的恢复结果，不创建实体。
	std::map<ENTITY_ID, WatchedTeleport> watchedTeleports_;
	uint64 nextTeleportWatchCheck_ = 0;

	uint64 tickReport_;

	std::vector<SPACE_ID> spaceIDs_;

	CellRecovery::LegacyRestoreSource source_;

	std::map<COMPONENT_ID, RestoreProbe> restoreProbes_;
	uint64 nextProbeAt_ = 0;
	std::pair<bool, COMPONENT_ID> lastProbeTarget_{};
};


}

#endif // KBE_RESTORE_ENTITY_HANDLER_H
