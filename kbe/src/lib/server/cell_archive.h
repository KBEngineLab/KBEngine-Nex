#ifndef KBE_CELL_ARCHIVE_H
#define KBE_CELL_ARCHIVE_H

#include "server/bounded_stream_reader.h"

#include <utility>

namespace KBEngine::CellArchive
{
constexpr int32 BACKUP_FAILED = -2;
using RequestID = uint64;

struct BackupWait
{
	uint64 session = 0;
	uint64 deadline = 0;

	bool pendingOn(uint64 connection, uint64 now) const
	{
		return session == connection && now < deadline;
	}
};

struct Request
{
	ENTITY_ID entity = 0;
	RequestID id = 0;
	SPACE_ID space = 0;
	int8 shouldAutoLoad = -1;

	template<class Stream> void write(Stream& stream) const
	{
		stream << entity << id << space << shouldAutoLoad;
	}

	bool read(BoundedStreamReader& reader)
	{
		return reader.read(entity) && entity > 0 && reader.read(id) && id &&
			reader.read(space) && space && reader.read(shouldAutoLoad) &&
			shouldAutoLoad >= -1 && shouldAutoLoad <= 1 && reader.empty();
	}
};

struct Reply
{
	static constexpr size_t HEADER_SIZE = sizeof(ENTITY_ID) + sizeof(RequestID) + sizeof(SPACE_ID) +
		sizeof(int8) + sizeof(int32);

	ENTITY_ID entity = 0;
	RequestID id = 0;
	SPACE_ID space = 0;
	int8 shouldAutoLoad = -1;
	int32 dbInterface = BACKUP_FAILED;

	template<class Stream> void write(Stream& stream) const
	{
		stream << entity << id << space << shouldAutoLoad << dbInterface;
	}

	bool read(BoundedStreamReader& reader)
	{
		return reader.read(entity) && entity > 0 && reader.read(id) &&
			reader.read(space) && space && reader.read(shouldAutoLoad) &&
			shouldAutoLoad >= -1 && shouldAutoLoad <= 1 && reader.read(dbInterface) &&
			(dbInterface == BACKUP_FAILED ? id && reader.empty() : dbInterface >= -1 && !reader.empty());
	}
};

struct Pending
{
	uint64 session = 0;
	RequestID request = 0;
	CALLBACK_ID callback = 0;
	int8 shouldAutoLoad = -1;
	bool consumeNextArchive = false;
	SPACE_ID space = 0;
	uint64 routeVersion = 0;
	uint64 deadline = 0;
	int dbInterface = -1;

	bool waitsOn(uint64 connection) const { return request && session == connection; }
	bool matches(uint64 connection, RequestID receipt) const
	{
		return waitsOn(connection) && request == receipt;
	}
	bool accepts(uint64 version, uint64 now) const
	{
		return request && routeVersion == version && now < deadline;
	}
	Pending release() { return std::exchange(*this, Pending{}); }
};
}

#endif
