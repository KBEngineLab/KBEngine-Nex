#ifndef KBE_TELEPORT_STATUS_H
#define KBE_TELEPORT_STATUS_H

#include "server/bounded_stream_reader.h"

namespace KBEngine::TeleportStatus
{
enum Value : uint8
{
	WAIT,
	READY,
	REJECTED,
	NOT_INSTALLED,
	SOURCE_RELEASED,
	TARGET_FINISHED,
	TARGET_UNAVAILABLE
};

enum CompletionAction : uint8
{
	COMPLETE,
	RESTORE_SOURCE,
	RELEASE_SOURCE,
	FINISH_TARGET
};

enum class PrepareAction : uint8
{
	Validate,
	CheckAfterSourceExit,
	DiscardTarget
};

struct PrepareRequest
{
	ENTITY_ID entity = 0;
	COMPONENT_ID source = 0;
	COMPONENT_ID target = 0;
	uint64 epoch = 0;
	PrepareAction action = PrepareAction::Validate;
	uint64 targetProcess = 0;
	uint64 sourceProcess = 0;

	template<class Stream>
	void write(Stream& stream, bool partitioning) const
	{
		stream << entity << source << target << epoch;
		if (partitioning)
			stream << static_cast<uint8>(action) << targetProcess << sourceProcess;
	}

	bool read(BoundedStreamReader& reader, bool partitioning)
	{
		if (!reader.read(entity) || entity <= 0 || !reader.read(source) || !source ||
			!reader.read(target) || !target || source == target || !reader.read(epoch) || !epoch)
			return false;
		if (!partitioning)
			return reader.empty();

		uint8 value = 0;
		if (!reader.read(value) || value > static_cast<uint8>(PrepareAction::DiscardTarget) ||
			!reader.read(targetProcess) || !targetProcess ||
			!reader.read(sourceProcess) || !sourceProcess || !reader.empty())
			return false;
		action = static_cast<PrepareAction>(value);
		return true;
	}
};

struct LocalRoute
{
	SPACE_ID origin = 0;
	SPACE_ID space = 0;
	uint64 sequence = 0;
	uint64 process = 0;

	template<class Stream>
	void write(Stream& stream) const { stream << origin << space << sequence << process; }

	bool read(BoundedStreamReader& reader)
	{
		return reader.read(origin) && origin && reader.read(space) && space && origin != space &&
			reader.read(sequence) && sequence && reader.read(process) && process;
	}
};

struct LocalReceipt
{
	uint64 process = 0;
	uint64 sequence = 0;
	bool committed = false;

	bool matches(const LocalRoute& route) const
	{
		return process == route.process && sequence == route.sequence;
	}

	bool isNew(const LocalRoute& route) const
	{
		return process != route.process || sequence < route.sequence;
	}
};

struct Prepared
{
	COMPONENT_ID source = 0;
	COMPONENT_ID target = 0;
	uint64 epoch = 0;
	uint8 status = WAIT;
	SPACE_ID space = 0;
	uint64 process = 0;

	template<class Stream>
	void write(Stream& stream) const
	{
		stream << source << target << epoch << status;
		if (space)
			stream << space;
		if (process)
			stream << process;
	}

	bool read(BoundedStreamReader& reader, bool partitioning)
	{
		if (!reader.read(source) || !source || !reader.read(target) || !target ||
			!reader.read(epoch) || !epoch || !reader.read(status) ||
			status > (partitioning ? TARGET_UNAVAILABLE : NOT_INSTALLED))
			return false;
		if (partitioning && status == READY)
			return reader.read(space) && space && !reader.empty();
		if (partitioning && status >= REJECTED)
			return reader.read(process) && process && reader.empty();
		return reader.empty();
	}
};

struct Dispatch
{
	COMPONENT_ID target = 0;
	SPACE_ID origin = 0;
	uint64 epoch = 0;
	uint64 targetProcess = 0;
	uint64 sourceProcess = 0;

	template<class Stream>
	void write(Stream& stream) const
	{
		stream << target << origin << epoch << targetProcess << sourceProcess;
	}

	bool read(BoundedStreamReader& reader)
	{
		return reader.read(target) && target && reader.read(origin) && origin &&
			reader.read(epoch) && epoch && reader.read(targetProcess) && targetProcess &&
			reader.read(sourceProcess) && sourceProcess;
	}
};

struct Completion
{
	ENTITY_ID entity = 0;
	COMPONENT_ID source = 0;
	COMPONENT_ID target = 0;
	uint64 epoch = 0;
	uint8 action = COMPLETE;
	uint64 receiverProcess = 0;

	template<class Stream>
	void write(Stream& stream, bool partitioning) const
	{
		stream << entity << source << target << epoch << action;
		if (partitioning)
			stream << receiverProcess;
	}

	bool read(BoundedStreamReader& reader, bool partitioning)
	{
		return reader.read(entity) && entity > 0 && reader.read(source) && source &&
			reader.read(target) && target && reader.read(epoch) && epoch &&
			reader.read(action) && action <= (partitioning ? FINISH_TARGET : RESTORE_SOURCE) &&
			(action == COMPLETE || source != target) &&
			(!partitioning || (reader.read(receiverProcess) && receiverProcess)) && reader.empty();
	}

	bool matchesReceiver(COMPONENT_ID cid, uint64 process, bool partitioning) const
	{
		return (action == COMPLETE ? (cid == source || cid == target) :
			(action == FINISH_TARGET ? cid == target : cid == source)) &&
			(!partitioning || process == receiverProcess);
	}
};

struct SourceExit
{
	bool confirmed = false;
	bool legacySpace = false;

	bool canRecoverLegacy() const { return confirmed && legacySpace; }
};
}

#endif
