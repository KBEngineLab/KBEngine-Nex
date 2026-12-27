#pragma once

#include "entitydef/common.h"

#include <optional>
#include <unordered_map>

namespace KBEngine
{
// 只保存创建期间的登记信息，不持有连接或持久化数据。由 DBMgr 主线程独占。
struct DBIDCreation
{
	ENTITY_ID entityID;
	DBID dbid;
	ENTITY_SCRIPT_UID scriptID;
	uint16 dbInterfaceIndex;
	COMPONENT_ID requester;
	uint64 requesterSession;
	COMPONENT_ID owner;
	uint64 ownerSession;
	uint64 expires;
};

class PendingDBIDCreations
{
public:
	bool add(const DBIDCreation& creation)
	{
		return pending_.emplace(creation.entityID, creation).second;
	}

	std::optional<DBIDCreation> take(ENTITY_ID entityID, DBID dbid, COMPONENT_ID source,
		uint64 session, bool created)
	{
		auto it = pending_.find(entityID);
		if (it == pending_.end() || it->second.dbid != dbid)
			return std::nullopt;

		// 请求端仅可报告转发失败；只有实际持有实体的进程能确认创建成功。
		const auto& entry = it->second;
		const bool owner = entry.owner == source && entry.ownerSession == session;
		const bool requester = entry.requester == source && entry.requesterSession == session;
		if (!owner && (created || !requester))
			return std::nullopt;

		auto result = entry;
		pending_.erase(it);
		return result;
	}

	size_t expire(uint64 now)
	{
		// 丢失回执不等于创建失败。只回收跟踪项，进程退出时仍按原有机制清理在线记录。
		const auto previous = pending_.size();
		for (auto it = pending_.begin(); it != pending_.end();)
		{
			if (it->second.expires <= now)
				it = pending_.erase(it);
			else
				++it;
		}
		return previous - pending_.size();
	}

private:
	std::unordered_map<ENTITY_ID, DBIDCreation> pending_;
};
}
