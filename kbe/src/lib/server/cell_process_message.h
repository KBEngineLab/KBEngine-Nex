#ifndef KBE_SERVER_CELL_PROCESS_MESSAGE_H
#define KBE_SERVER_CELL_PROCESS_MESSAGE_H

#include "cell_process_watch.h"

namespace KBEngine
{
class MemoryStream;

namespace CellRecovery
{
enum class ProcessCommand : uint8
{
	Watch = 1,
	Check,
	Terminate,
	Watching,
	Exited
};

struct ProcessMessage
{
	static constexpr size_t BODY_BYTES = sizeof(uint8) + sizeof(int32) + sizeof(COMPONENT_ID) +
		6 * sizeof(uint64) + 2 * sizeof(uint32) + sizeof(uint16);
	static constexpr size_t WIRE_BYTES = BODY_BYTES + 32;

	ProcessCommand command = ProcessCommand::Watch;
	int32 uid = 0;
	COMPONENT_ID cell = 0;
	uint64 process = 0;
	uint64 request = 0;
	uint64 probe = 0;
	uint64 ticket = 0;
	ProcessIdentity identity;
	uint32 ip = 0;
	uint16 port = 0;

	bool sameBinding(const ProcessMessage& other) const;
	bool read(MemoryStream& stream, const std::string& key);
	bool write(MemoryStream& stream, const std::string& key) const;
};

bool validProcessKey(const std::string& key);
uint64 newProcessTicket();
}
}

#endif
