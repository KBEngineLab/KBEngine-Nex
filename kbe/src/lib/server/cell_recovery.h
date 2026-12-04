#ifndef KBE_SERVER_CELL_RECOVERY_H
#define KBE_SERVER_CELL_RECOVERY_H

#include "server/cell_backup.h"
#include "server/space_layout.h"
#include "entitydef/common.h"

#include <map>
#include <random>

namespace KBEngine::CellRecovery
{
constexpr uint16 MAX_SPACES_PER_QUERY = 64;

enum class Scope : uint8
{
	UNKNOWN,
	LEGACY,
	MANAGED,
	RETIRED,
	CONFIRMED_EXIT,
	REMOVED,
	CLOSING,
	RUN_REVOKED
};

inline bool canRecoverManagedSpace(Scope scope)
{
	return scope == Scope::CONFIRMED_EXIT || scope == Scope::RUN_REVOKED;
}

struct LegacyRestoreSource
{
	COMPONENT_ID cid = 0;
	uint64 process = 0;

	bool operator==(const LegacyRestoreSource& other) const
	{
		return cid == other.cid && process == other.process;
	}

	bool isSameConnection(uint64 lostSession, uint64 currentSession, uint64 currentProcess) const
	{
		return currentSession && (lostSession == currentSession || (process && process == currentProcess));
	}

	bool read(BoundedStreamReader& reader)
	{
		return reader.read(cid) && cid && reader.read(process);
	}

	template<class Stream>
	void write(Stream& stream) const
	{
		stream << cid << process;
	}
};

struct LostReal
{
	COMPONENT_ID cellapp;
	uint64 cellSession;
	uint64 cellProcess;
	SPACE_ID space;
	uint64 layoutVersion;
	uint64 managerSession;

	bool operator==(const LostReal& other) const
	{
		return cellapp == other.cellapp && cellSession == other.cellSession && cellProcess == other.cellProcess &&
			space == other.space && layoutVersion == other.layoutVersion &&
			managerSession == other.managerSession;
	}
};

struct ScopeHeader
{
	COMPONENT_ID lost = 0;
	uint64 session = 0;

	bool readHeader(BoundedStreamReader& reader, uint16& count)
	{
		return reader.read(lost) && lost && reader.read(session) && session &&
			reader.read(count) && count && count <= MAX_SPACES_PER_QUERY;
	}
};

struct Query : ScopeHeader
{
	uint64 process = 0;
	std::vector<SPACE_ID> spaces;
	bool restoring = false;

	bool read(BoundedStreamReader& reader)
	{
		uint16 count = 0;
		if (!readHeader(reader, count) || !reader.read(process))
			return false;
		spaces.resize(count);
		SPACE_ID previous = 0;
		for (auto& space : spaces)
		{
			if (!reader.read(space) || space <= previous)
				return false;
			previous = space;
		}
		uint8 restore = 0;
		if (!reader.empty() && (count != 1 || !reader.read(restore) || restore != 1))
			return false;
		restoring = restore != 0;
		return reader.empty();
	}

};

struct ShrinkPlan
{
	SpaceLayout::Layout layout;
	std::map<COMPONENT_ID, uint64> processes;

	template<class Stream>
	void write(Stream& stream) const
	{
		layout.write(stream);
		for (const auto& [cid, process] : processes)
			stream << cid << process;
	}

	bool read(BoundedStreamReader& reader)
	{
		if (!layout.read(reader))
			return false;
		processes.clear();
		for (size_t i = 0, count = layout.participants().size(); i < count; ++i)
		{
			COMPONENT_ID cid = 0;
			uint64 process = 0;
			if (!reader.read(cid) || !reader.read(process) || !process || !layout.cellForApp(cid) ||
				!processes.emplace(cid, process).second)
				return false;
		}
		return true;
	}
};

struct ScopeResult
{
	SPACE_ID space = 0;
	Scope scope = Scope::UNKNOWN;
	uint64 layoutVersion = 0;
	uint64 sourceProcess = 0;
	COMPONENT_ID replacement = 0;
	uint64 replacementVersion = 0;
	bool committed = false;
	uint64 replacementProcess = 0;
	bool replacementExited = false;
	std::optional<ShrinkPlan> shrink{};

	template<class Stream>
	void write(Stream& stream) const
	{
		stream << space << static_cast<uint8>(scope) << layoutVersion << sourceProcess << replacement << replacementVersion
			<< static_cast<uint8>(shrink ? 2 : committed) << replacementProcess << static_cast<uint8>(replacementExited);
		if (shrink)
			shrink->write(stream);
	}

	bool read(BoundedStreamReader& reader)
	{
		uint8 value = 0;
		uint8 active = 0, exited = 0;
		if (!reader.read(space) || !space || !reader.read(value) ||
			value > static_cast<uint8>(Scope::RUN_REVOKED) || !reader.read(layoutVersion) ||
			!reader.read(sourceProcess) || !reader.read(replacement) || !reader.read(replacementVersion) || !reader.read(active) ||
			!reader.read(replacementProcess) || !reader.read(exited) || active > 2 || exited > 1 ||
			(active == 1 && (!replacement || !replacementProcess || exited)) || (exited && replacement))
			return false;
		committed = active != 0;
		replacementExited = exited != 0;
		scope = static_cast<Scope>(value);
		shrink.reset();
		if (canRecoverManagedSpace(scope) != (sourceProcess != 0))
			return false;
		if (active == 2)
			return canRecoverManagedSpace(scope) && layoutVersion && replacementVersion > layoutVersion &&
				!replacement && !replacementProcess && !exited && shrink.emplace().read(reader);
		return canRecoverManagedSpace(scope) == (layoutVersion != 0) &&
			(!replacementExited || layoutVersion) && (!replacementProcess || replacement) &&
			(replacement ? layoutVersion && replacementVersion > layoutVersion : !replacementVersion);
	}
};

struct Reply : ScopeHeader
{
	using TargetRoutes = std::map<COMPONENT_ID, SpaceLayout::CellPeerRoute>;
	std::vector<ScopeResult> scopes;
	TargetRoutes targetRoutes;

	template<class Stream>
	static void writeTargetRoutes(Stream& stream, const TargetRoutes& routes)
	{
		if (routes.empty())
			return;
		stream << static_cast<uint16>(routes.size());
		for (const auto& [cid, route] : routes)
		{
			stream << cid;
			route.write(stream);
		}
	}

	bool read(BoundedStreamReader& reader)
	{
		uint16 count = 0;
		if (!readHeader(reader, count))
			return false;
		scopes.resize(count);
		SPACE_ID previous = 0;
		for (auto& scope : scopes)
		{
			if (!scope.read(reader) || scope.space <= previous ||
				(scope.shrink && scope.shrink->layout.cellForApp(lost)))
				return false;
			previous = scope.space;
		}
		targetRoutes.clear();
		if (reader.empty())
			return true;

		// 只有查询单个已提交恢复方案时才会附带地址，且不得引入方案以外的节点。
		if (scopes.size() != 1 || !scopes.front().committed || !reader.read(count) ||
			!count || count > SpaceLayout::MAX_CELLS)
			return false;
		const auto& scope = scopes.front();
		for (uint16 i = 0; i < count; ++i)
		{
			COMPONENT_ID cid = 0;
			SpaceLayout::CellPeerRoute route;
			if (!reader.read(cid) || !cid || (scope.shrink ? !scope.shrink->processes.count(cid) : cid != scope.replacement) ||
				!route.read(reader) || !targetRoutes.emplace(cid, std::move(route)).second)
				return false;
		}
		return reader.empty();
	}
};

enum class RestoreAction : uint8 { Stage, Install, Activate, Discard, ResumeTeleport };

inline uint64 recoveryProcessID()
{
	static const uint64 id = []()
	{
		std::random_device random;
		uint64 value = 0;
		do
		{
			value = (uint64(static_cast<uint32>(random())) << 32) | static_cast<uint32>(random());
		} while (!value);
		return value;
	}();
	return id;
}

struct RecoveryProcesses
{
	uint64 base = 0;
	uint64 target = 0;

	template<class Stream>
	void write(Stream& stream) const { stream << base << target; }

	bool read(BoundedStreamReader& reader) { return reader.read(base) && base && reader.read(target); }
};

struct StageKey
{
	COMPONENT_ID lost = 0;
	SPACE_ID space = 0;
	uint64 originalVersion = 0;
	uint64 replacementVersion = 0;
	ENTITY_ID entity = 0;

	bool operator==(const StageKey& other) const
	{
		return lost == other.lost && space == other.space && originalVersion == other.originalVersion &&
			replacementVersion == other.replacementVersion && entity == other.entity;
	}

	template<class Stream>
	void write(Stream& stream) const
	{
		stream << lost << space << originalVersion << replacementVersion << entity;
	}

	bool read(BoundedStreamReader& reader)
	{
		return reader.read(lost) && lost && reader.read(space) && space &&
			reader.read(originalVersion) && originalVersion &&
			reader.read(replacementVersion) && replacementVersion > originalVersion &&
			reader.read(entity) && entity > 0;
	}
};

class StagedBackups
{
public:
	bool stage(const StageKey& key, COMPONENT_ID base, ENTITY_SCRIPT_UID type, std::string data)
	{
		if (data.empty() || data.size() > MAX_STAGED_BACKUP_BYTES)
			return false;

		const auto attempt = std::make_pair(key.space, key.replacementVersion);
		const auto space = spaces_.find(attempt);
		if (space != spaces_.end())
		{
			const auto entity = space->second.find(key.entity);
			if (entity != space->second.end())
				return entity->second.base == base && entity->second.type == type && entity->second.data == data;
		}
		if (count_ >= MAX_ENTITIES || data.size() > MAX_BYTES - bytes_)
			return false;

		bytes_ += data.size();
		++count_;
		spaces_[attempt].emplace(key.entity, Entry{base, type, std::move(data)});
		return true;
	}

	void erase(SPACE_ID space, uint64 version)
	{
		const auto attempt = spaces_.find({space, version});
		if (attempt == spaces_.end())
			return;
		for (const auto& entry : attempt->second)
			bytes_ -= entry.second.data.size();
		count_ -= attempt->second.size();
		spaces_.erase(attempt);
	}

	size_t size() const { return count_; }

private:
	static constexpr size_t MAX_ENTITIES = 65536;
	static constexpr size_t MAX_BYTES = 64 * 1024 * 1024;

	struct Entry
	{
		COMPONENT_ID base;
		ENTITY_SCRIPT_UID type;
		std::string data;
	};
	std::map<std::pair<SPACE_ID, uint64>, std::map<ENTITY_ID, Entry>> spaces_;
	size_t bytes_ = 0;
	size_t count_ = 0;
};
}

#endif
