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
	NOT_INSTALLED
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
	uint64 exitedSourceProcess = 0;

	template<class Stream>
	void write(Stream& stream, bool partitioning) const
	{
		stream << entity << source << target << epoch;
		if (partitioning)
			stream << static_cast<uint8>(action) << targetProcess << exitedSourceProcess;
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
			!reader.read(exitedSourceProcess) || !reader.empty())
			return false;
		action = static_cast<PrepareAction>(value);
		return (action == PrepareAction::CheckAfterSourceExit) == (exitedSourceProcess != 0);
	}
};

struct LocalRoute
{
	SPACE_ID space = 0;
	uint64 sequence = 0;

	template<class Stream>
	void write(Stream& stream) const { stream << space << sequence; }

	bool read(BoundedStreamReader& reader)
	{
		return reader.read(space) && space && reader.read(sequence) && sequence;
	}
};

struct LocalReceipt
{
	uint64 process = 0;
	uint64 sequence = 0;

	bool needsApply(uint64 sender, uint64 version) const
	{
		return process != sender || sequence < version;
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
			!reader.read(epoch) || !epoch || !reader.read(status) || status > NOT_INSTALLED)
			return false;
		if (partitioning && status == READY)
			return reader.read(space) && space && !reader.empty();
		if (partitioning && status == REJECTED)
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

	template<class Stream>
	void write(Stream& stream) const
	{
		stream << target << origin << epoch << targetProcess;
	}

	bool read(BoundedStreamReader& reader)
	{
		return reader.read(target) && target && reader.read(origin) && origin &&
			reader.read(epoch) && epoch && reader.read(targetProcess) && targetProcess;
	}
};
}

#endif
