#include "common/memorystream.h"
#include "server/cell_process_message.h"
#include "server/cell_run_lease.h"

#include <cstdio>
#if defined(__linux__)
#include <sys/syscall.h>
#endif

namespace
{
using namespace KBEngine;
using namespace KBEngine::CellRecovery;

bool check(bool condition, const char* name)
{
	if (!condition)
		std::fprintf(stderr, "CELL_PROCESS_TEST_FAIL check=%s\n", name);
	return condition;
}

bool testRunLease()
{
	CellRunLease legacy;
	legacy.start(17, 100, false);
	if (!check(legacy.granted() && legacy.session() == 17 && !legacy.expired(60000) &&
		!legacy.request(60000), "legacy_authority_bound_to_session"))
		return false;

	CellRunLease cell;
	ManagerRunLease manager;
	cell.start(18, 100, true);
	const auto first = cell.request(100);
	if (!check(first && !cell.granted() && manager.renew(first, 101, false) &&
		!cell.acknowledge(17, first, 102) && cell.acknowledge(18, first, 102), "initial_authorization"))
		return false;

	// 请求在管理器主线程停顿前发出。延迟回执不能把这段等待时间计入有效期。
	const auto next = cell.request(1100);
	if (!check(next && !cell.expired(7100) && manager.renew(next, 7100, true) &&
		!cell.acknowledge(18, first, 7101) && cell.acknowledge(18, next, 7101), "manager_pause_survived"))
		return false;
	return check(cell.expired(1100 + CELL_LEASE_MS) && !cell.request(1100 + CELL_LEASE_MS) &&
		!manager.renew(next + 1, 7100 + CELL_LEASE_MS, true) &&
		!manager.replaceable(7100 + CELL_LEASE_MS) && manager.replaceable(7100 + MANAGER_LEASE_MS),
		"expired_authorization_cannot_be_extended_or_replaced_early");
}

bool testMessage()
{
	const std::string key(64, 'a');
	const std::string wrongKey(64, 'b');
	ProcessMessage original;
	original.command = ProcessCommand::Exited;
	original.uid = 10001;
	original.cell = 8002;
	original.process = 91;
	original.request = 92;
	original.probe = 93;
	original.ticket = 94;
	original.identity = {97, 98, 99};
	original.ip = 101;
	original.port = 102;

	MemoryStream wire;
	if (!check(validProcessKey(key) && !validProcessKey("short") &&
		!validProcessKey(std::string(64, 'x')), "key_format") ||
		!check(original.write(wire, key) && wire.length() == ProcessMessage::WIRE_BYTES, "encode"))
		return false;

	ProcessMessage decoded;
	MemoryStream encoded(wire);
	if (!check(decoded.read(encoded, key) && encoded.length() == 0 &&
		decoded.sameBinding(original) && decoded.command == original.command &&
		decoded.ticket == original.ticket && decoded.probe == original.probe, "decode"))
		return false;

	auto stale = original;
	++stale.request;
	if (!check(!stale.sameBinding(decoded), "different_request"))
		return false;
	stale = original;
	++stale.identity.started;
	if (!check(!stale.sameBinding(decoded), "same_pid_different_start"))
		return false;
	stale = original;
	++stale.process;
	if (!check(!stale.sameBinding(decoded), "different_process"))
		return false;

	encoded = wire;
	if (!check(!decoded.read(encoded, wrongKey), "wrong_key"))
		return false;
	encoded = wire;
	encoded.data()[0] = static_cast<uint8>(ProcessCommand::Terminate);
	if (!check(!decoded.read(encoded, key), "tampered_command"))
		return false;
	encoded = wire;
	encoded.wpos(encoded.wpos() - 1);
	if (!check(!decoded.read(encoded, key), "truncated_payload"))
		return false;
	encoded = wire;
	encoded << uint8(0);
	return check(!decoded.read(encoded, key), "extra_bytes");
}

bool testProcessWatch()
{
#if KBE_PLATFORM == PLATFORM_WIN32 || (defined(__linux__) && defined(SYS_pidfd_open))
	const auto self = ProcessIdentity::current();
	auto wrong = self;
	++wrong.started;
	if (!check(!ProcessWatch::open(wrong), "reject_wrong_start"))
		return false;
	auto watch = ProcessWatch::open(self);
	if (!check(static_cast<bool>(watch), "open_running_process"))
		std::fprintf(stderr, "CELL_PROCESS_TEST_DIAGNOSTIC pid=%u started=%llu namespace=%llu\n",
			self.pid, static_cast<unsigned long long>(self.started),
			static_cast<unsigned long long>(self.pidNamespace));
	if (!watch)
		return false;
	if (!check(!watch->exited(), "running_process_not_exited"))
		return false;
	if (!check(!watch->terminate(), "cannot_terminate_unrelated_process"))
		return false;
	auto other = ProcessWatch::open(self, true);
	return check(other && !other->terminate(), "only_cellapp_can_be_terminated");
#else
	return check(!ProcessWatch::open(ProcessIdentity::current()), "unsupported_platform");
#endif
}
}

int main()
{
	if (!testRunLease() || !testMessage() || !testProcessWatch())
		return 1;
	std::puts("CELL_PROCESS_TEST_PASS");
	return 0;
}
