#ifndef KBE_SERVER_CELL_BACKUP_H
#define KBE_SERVER_CELL_BACKUP_H

#include "server/bounded_stream_reader.h"

#include <array>

namespace KBEngine::CellRecovery
{
using BackupDigest = std::array<uint32, 5>;
constexpr size_t MAX_STAGED_BACKUP_BYTES = MemoryStream::MAX_SIZE - 128;

struct CreationBackupStamp
{
	uint64 sequence = 0;
	uint8 refresh = 0;

	template<class Stream>
	void write(Stream& stream) const
	{
		stream << sequence << refresh;
	}

	bool read(BoundedStreamReader& reader)
	{
		return reader.read(sequence) && reader.read(refresh) && refresh <= 1 && (!refresh || sequence);
	}
};

struct BackupStamp
{
	SPACE_ID space = 0;
	uint64 generation = 0;
	uint64 request = 0;

	template<class Stream>
	void write(Stream& stream) const
	{
		stream << space << generation << request;
	}

	bool read(BoundedStreamReader& reader)
	{
		return reader.read(space) && space && reader.read(generation) && generation &&
			reader.read(request) && request;
	}

	bool operator==(const BackupStamp& other) const
	{
		return space == other.space && generation == other.generation && request == other.request;
	}
};

inline bool readBackupDigest(BoundedStreamReader& reader, BackupDigest& digest)
{
	for (auto& word : digest)
		if (!reader.read(word))
			return false;
	return true;
}

template<class Stream>
void writeBackupDigest(Stream& stream, const BackupDigest& digest)
{
	for (const auto word : digest)
		stream << word;
}

inline bool readBackupSnapshotHeader(BoundedStreamReader& reader, uint64& process, BackupDigest& digest)
{
	return reader.read(process) && process && readBackupDigest(reader, digest) &&
		!reader.empty() && reader.remaining() <= MAX_STAGED_BACKUP_BYTES;
}

struct CellBackup
{
	COMPONENT_ID cell = 0;
	uint64 session = 0;
	uint64 process = 0;
	SPACE_ID space = 0;
	uint64 generation = 0;
	uint64 requestSession = 0;
	uint64 request = 0;
	uint64 retryAt = 0;
	uint64 pendingCreation = 0;
	BackupDigest digest{};
	std::vector<uint8> data;
	float x = 0.f, z = 0.f;

	BackupStamp stamp() const { return {space, generation, request}; }

	void bindRoute(COMPONENT_ID source, uint64 connection, uint64 sourceProcess,
		SPACE_ID currentSpace, uint64 currentGeneration)
	{
		cell = source;
		session = connection;
		process = sourceProcess;
		space = currentSpace;
		generation = currentGeneration;
		requestSession = 0;
		request = 0;
		retryAt = 0;
		pendingCreation = 0;
	}

	// 请求重试随连接切换，快照仍归已确认写入它的进程实例所有。
	bool canRequest(uint64 connection, uint64 now) const
	{
		return !request || requestSession != connection || now >= retryAt;
	}

	void beginRequest(uint64 connection, uint64 requestID, uint64 deadline)
	{
		requestSession = connection;
		request = requestID;
		retryAt = deadline;
	}

	bool hasSnapshotOn(uint64 connection) const
	{
		return session == connection && !data.empty();
	}

	bool matches(COMPONENT_ID source, uint64 connection, const BackupStamp& stamp) const
	{
		return request && cell == source && requestSession == connection && this->stamp() == stamp;
	}

	bool matchesRoute(COMPONENT_ID source, SPACE_ID currentSpace, uint64 currentGeneration) const
	{
		return cell == source && space == currentSpace && generation == currentGeneration;
	}

	uint64 snapshotProcess(COMPONENT_ID source, SPACE_ID currentSpace, uint64 currentGeneration) const
	{
		return session && !data.empty() && matchesRoute(source, currentSpace, currentGeneration) ? process : 0;
	}

	bool ownsSnapshot(COMPONENT_ID source, uint64 sourceProcess, SPACE_ID currentSpace, uint64 currentGeneration) const
	{
		return sourceProcess && process == sourceProcess && matchesRoute(source, currentSpace, currentGeneration);
	}

	bool awaitsCreationRefresh(COMPONENT_ID source, uint64 connection, SPACE_ID currentSpace, uint64 currentGeneration,
		uint64 sequence) const
	{
		return sequence && pendingCreation == sequence && session == connection &&
			matchesRoute(source, currentSpace, currentGeneration);
	}
};
}

#endif
