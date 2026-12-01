#include "server/cell_archive.h"

#include <cstdio>

namespace
{
bool check(bool condition, const char* name)
{
	if (!condition)
		std::fprintf(stderr, "CELL_ARCHIVE_TEST_FAIL check=%s\n", name);
	return condition;
}

template<typename Message>
bool parse(const KBEngine::MemoryStream& wire, Message& message)
{
	KBEngine::BoundedStreamReader reader(wire);
	return message.read(reader);
}

bool testWire()
{
	using namespace KBEngine;
	using namespace KBEngine::CellArchive;

	constexpr RequestID requestID = (uint64{1} << 32) + 41;
	MemoryStream wire;
	Request request;
	wire << ENTITY_ID{7} << CALLBACK_ID{41} << int8{1};
	if (!check(!parse(wire, request), "old_request_has_no_space"))
		return false;

	wire.clear(false);
	Request{7, requestID, 23, 1}.write(wire);
	if (!check(parse(wire, request) && request.entity == 7 && request.id == requestID &&
		request.space == 23 && request.shouldAutoLoad == 1, "request_round_trip"))
		return false;
	wire << uint8{0};
	if (!check(!parse(wire, request), "request_rejects_trailing_data"))
		return false;

	Reply reply;
	wire.clear(false);
	wire << ENTITY_ID{7} << CALLBACK_ID{41} << int8{-1} << int32{-1};
	if (!check(!parse(wire, reply), "old_reply_has_no_snapshot"))
		return false;

	wire.clear(false);
	Reply{7, requestID, 23, -1, -1}.write(wire);
	if (!check(wire.length() == Reply::HEADER_SIZE && !parse(wire, reply), "success_requires_snapshot"))
		return false;
	wire << uint8{42};
	BoundedStreamReader reader(wire);
	uint8 snapshot = 0;
	if (!check(reply.read(reader) && reply.id == requestID && reply.space == 23 &&
		reply.dbInterface == -1 && reader.read(snapshot) && snapshot == 42 && reader.empty(),
		"success_reads_data_from_its_own_reply"))
		return false;

	wire.clear(false);
	Reply{7, requestID, 23, -1}.write(wire);
	if (!check(parse(wire, reply) && reply.dbInterface == BACKUP_FAILED, "failure_without_snapshot"))
		return false;
	wire << uint8{42};
	if (!check(!parse(wire, reply), "failure_rejects_trailing_data"))
		return false;

	wire.clear(false);
	Reply{7, 0, 23, -1}.write(wire);
	if (!check(!parse(wire, reply), "failure_requires_pending_request"))
		return false;

	wire.clear(false);
	Reply{7, 0, 23, 0, 2}.write(wire);
	wire << uint8{42};
	if (!check(parse(wire, reply) && !reply.id && reply.dbInterface == 2, "cell_script_archive_carries_snapshot"))
		return false;
	wire.wpos(Reply::HEADER_SIZE - 1);
	return check(!parse(wire, reply), "truncated_reply_header");
}
}

int main()
{
	using KBEngine::CellArchive::BackupWait;
	using KBEngine::CellArchive::Pending;
	const BackupWait backup{12, 500};
	if (!check(backup.pendingOn(12, 499) && !backup.pendingOn(12, 500) &&
		!backup.pendingOn(13, 499) && !BackupWait{}.pendingOn(12, 499),
		"ordinary_backup_retries_after_timeout_or_reconnect"))
		return 1;

	Pending pending{12, 40, 70, -1, false, 23, 3, 500};
	if (!check(!pending.waitsOn(13) && pending.waitsOn(12), "disconnect_matches_only_its_session") ||
		!check(!pending.matches(12, 0), "cell_initiated_archive_is_not_a_receipt") ||
		!check(pending.accepts(3, 499) && !pending.accepts(3, 500) && !pending.accepts(3, 501),
			"reply_expires_at_deadline") ||
		!check(!pending.accepts(4, 499), "same_session_cannot_write_after_route_changed"))
		return 1;

	const auto failed = pending.release();
	if (!check(failed.callback == 70 && !pending.waitsOn(12) && pending.release().callback == 0,
		"disconnect_releases_explicit_callback_once"))
		return 1;

	pending = {13, 41, 0, 1, true, 23, 4, 900};
	if (!check(!pending.matches(12, 40) && !pending.matches(13, 40) && !pending.matches(12, 41),
		"late_receipt_cannot_complete_retry") ||
		!check(pending.matches(13, 41), "retry_accepts_matching_receipt"))
		return 1;

	const auto ready = pending.release();
	if (!check(ready.consumeNextArchive && ready.shouldAutoLoad == 1 && !pending.waitsOn(13),
		"completed_request_leaves_no_cell_wait_to_cancel") || !testWire())
		return 1;

	std::puts("CELL_ARCHIVE_TEST_PASS");
	return 0;
}
