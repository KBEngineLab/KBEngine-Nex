#include "entitydef/entity_events.h"
#include "common/memorystream.h"
#include "helper/debug_helper.h"
#include "server/cellapp/boundary_ghosts.h"
#include "server/cellapp/cell_handoff_snapshot.h"
#include "server/callbackmgr.h"

#include <cstdlib>
#include <iostream>

namespace
{
bool require(bool condition, const char* message)
{
	if (condition)
		return true;

	std::cerr << message << std::endl;
	if (PyErr_Occurred())
		PyErr_PrintEx(0);
	return false;
}

bool checkCopyReservations()
{
	using namespace KBEngine;
	using namespace CellHandoff;
	CopyBudget budget;
	const CopyPeers both{{8001, 1}, {8002, 2}};
	size_t slowBytes = CopyBudget::ORDINARY_BYTES;
	auto queued = [&](COMPONENT_ID app) { return app == 8002 ? slowBytes : 0; };
	std::vector<std::unique_ptr<CopyReservation>> admitted;
	for (size_t i = 0; i < CopyBudget::SLOTS; ++i)
	{
		auto copy = budget.tryReserve(both, queued);
		if (!require(copy && copy->peers == both, "handoff lost reserved first-snapshot capacity"))
			return false;
		admitted.emplace_back(std::move(copy));
	}
	if (!require(!budget.tryReserve(both, queued), "concurrent handoffs exceeded reserved queue limit"))
		return false;
	admitted.clear();
	slowBytes += (CopyBudget::SLOTS - 1) * CopyBudget::SLOT;
	auto last = budget.tryReserve(both, queued);
	if (!require(last != nullptr, "exact queue limit should admit one reserved handoff"))
		return false;
	++slowBytes;
	last.reset();
	if (!require(!budget.tryReserve(both, queued), "congested peer admitted beyond hard limit"))
		return false;
	for (size_t i = 0; i < CopyBudget::SLOTS; ++i)
		admitted.emplace_back(budget.tryReserve({both.front()}, queued));
	return require(admitted.back() != nullptr, "rejection on slow peer leaked capacity on ready peer");
}

bool checkCopyRequest(KBEngine::COMPONENT_ID base)
{
	using namespace KBEngine;
	using namespace CellHandoff;
	const CopyRequest sent{base, 17, {8001, 8002, 9, 101, 0, 1, 2, base ? 11u : 0u, base ? 22u : 0u},
		base ? PeerProcesses{} : PeerProcesses{11, 22}, {{8003, 3}}};
	MemoryStream wire;
	sent.write(wire);
	BoundedStreamReader reader(wire);
	CopyRequest received;
	if (!require(received.read(reader) && reader.empty(), "copy reservation request did not round trip"))
		return false;

	auto dispatch = sent.route;
	dispatch.targetPid = base ? 102 : 0;
	if (!require(received.matches(base, sent.generation, dispatch, sent.processes, sent.peers),
			"Base confirmation invalidated matching copy reservation") ||
		!require(!received.matches(base, sent.generation + 1, dispatch, sent.processes, sent.peers),
			"replacement Ghost reused an old reservation") ||
		!require(!received.matches(base, sent.generation, dispatch, sent.processes, {{8003, 4}}),
			"changed copy destinations reused an old reservation"))
		return false;

	++dispatch.epoch;
	return require(!received.matches(base, sent.generation, dispatch, sent.processes, sent.peers),
		"a newer migration reused an old reservation");
}

bool checkHandoffAbsenceOrdering()
{
	using KBEngine::HandoffCopyAbsence;
	const HandoffCopyAbsence before{8001, 1, 101, 7}, after{8002, 2, 102, 8};
	HandoffCopyAbsence pending;
	if (!require(!pending.receive(after, before, false) && pending.matches(after),
		"an early ABSENT must wait for the matching MOVED"))
		return false;
	for (const HandoffCopyAbsence other : {HandoffCopyAbsence{8003, 2, 102, 8}, {8002, 3, 102, 8},
		{8002, 2, 103, 8}, {8002, 2, 102, 9}})
		if (!require(!pending.matches(other), "stale ABSENT matched a different handoff"))
			return false;
	pending = {};
	return require(pending.receive(after, after, true), "MOVED then ABSENT must withdraw the placeholder") &&
		require(!pending.receive(after, after, false) && !pending.epoch, "late ABSENT removed a formal CREATE") &&
		require(!pending.receive(before, after, true) && !pending.epoch, "late ABSENT superseded newer ownership");
}

bool checkHandoffBody(KBEngine::COMPONENT_ID base)
{
	using namespace KBEngine;
	const CellHandoff::Route route{8001, 8002, 2, 101, base ? 102u : 0u, 1, 2,
		base ? uint64(11) : uint64(0), base ? uint64(22) : uint64(0)};
	const CellHandoff::PeerProcesses processes{11, 22};
	const Position3D pos(1.f, 2.f, 3.f);
	const Direction3D dir;
	const CellHandoff::CopyPeers peers{{8003, 3}, {8004, 4}};
	const auto write = [&](MemoryStream& body, const auto& snapshot) {
		return CellHandoff::writeSnapshotBody(body, 1, 1, pos, dir, base, 3, route, processes, peers, snapshot);
	};
	MemoryStream prefix;
	const auto offset = write(prefix, [](MemoryStream&) {});
	std::vector<uint8> data(MemoryStream::MAX_SIZE - offset, 7);
	MemoryStream valid;
	const auto start = write(valid, [&](MemoryStream& stream) { stream.append(data.data(), data.size() - 1); });
	valid.rpos(start);
	if (!require(valid.wpos() == MemoryStream::MAX_SIZE - 1 && valid.length() == data.size() - 1 &&
		valid.data()[valid.rpos()] == 7, "handoff rollback must start at the snapshot"))
		return false;
	MemoryStream rejected;
	try
	{
		write(rejected, [&](MemoryStream& stream) { stream.append(data.data(), data.size()); });
		return require(false, "handoff body at the stream limit was accepted");
	}
	catch (const MemoryStreamWriteOverflow&)
	{
		return require(rejected.wpos() == offset, "partial handoff snapshot written");
	}
}

bool checkCallbackPreparation()
{
	using namespace KBEngine;
	MemoryStream body;
	body << CALLBACK_ID(7) << uint32(1) << CALLBACK_ID(7);
	body.appendBlob("opaque", 6);
	body << uint64(91) << uint32(5) << COMPONENT_ID(8002) << uint64(12);
	const auto saved = PY_CALLBACKMGR::readCallbacks(body);
	if (!require(body.length() == 0 && saved.lastID == 7 && saved.entries.size() == 1 &&
		saved.entries.front().pickle == "opaque" && saved.entries.front().timeout == 91 &&
		saved.entries.front().source.componentID == 8002, "callback preparation did not retain the source and payload"))
		return false;
	body.rpos(0);
	body.wpos(body.wpos() - 1);
	try
	{
		PY_CALLBACKMGR::readCallbacks(body);
		return require(false, "truncated callback section was accepted");
	}
	catch (const MemoryStreamException&)
	{
		return true;
	}
}
}

int main()
{
	// 损坏数据校验会记录日志，先建立测试日志实例，避免异常路径触发单例断言。
	KBEngine::DebugHelper debugHelper;
	Py_Initialize();
	if (!checkCopyReservations() || !checkCopyRequest(7001) || !checkCopyRequest(0) ||
		!checkHandoffAbsenceOrdering() || !checkHandoffBody(7001) || !checkHandoffBody(0) ||
		!checkCallbackPreparation())
	{
		Py_Finalize();
		return EXIT_FAILURE;
	}

	PyObject* mainModule = PyImport_AddModule("__main__");
	PyObject* globals = mainModule ? PyModule_GetDict(mainModule) : NULL;
	const char* script =
		"class MigratingEntity:\n"
		"    def __init__(self):\n"
		"        self.total = 0\n"
		"    def on_ping(self, value=1):\n"
		"        self.total += value\n"
		"class TargetEntity(MigratingEntity):\n"
		"    bindings = 0\n"
		"    @property\n"
		"    def on_ping(self):\n"
		"        self.bindings += 1\n"
		"        return super().on_ping\n"
		"source = MigratingEntity()\n"
		"target = TargetEntity()\n";

	PyObject* scriptResult = globals ?
		PyRun_String(script, Py_file_input, globals, globals) : NULL;
	const bool fixturesCreated = require(scriptResult != NULL,
		"failed to create Python migration fixtures");
	Py_XDECREF(scriptResult);
	if (!fixturesCreated)
	{
		Py_Finalize();
		return EXIT_FAILURE;
	}

	PyObject* source = PyDict_GetItemString(globals, "source");
	PyObject* target = PyDict_GetItemString(globals, "target");
	PyObject* callback = source ? PyObject_GetAttrString(source, "on_ping") : NULL;
	PyObject* eventName = PyUnicode_FromString("ping");
	PyObject* registerArgs[] = {eventName, callback};
	PyObject* registered = callback && eventName ?
		KBEngine::EntityEvents::pyRegister(source, {registerArgs, 2, nullptr}) : NULL;
	const bool registrationOk = require(registered == Py_True,
		"failed to register source Entity event callback");
	Py_XDECREF(registered);
	Py_XDECREF(eventName);
	Py_XDECREF(callback);
	if (!registrationOk)
	{
		Py_Finalize();
		return EXIT_FAILURE;
	}

	KBEngine::MemoryStream migrationStream;
	KBEngine::EntityEvents::addToStream(source, migrationStream);
	KBEngine::EntityEvents::MigratedEvents preparedEvents;
	if (!require(KBEngine::EntityEvents::readMigratedEvents(migrationStream, preparedEvents),
		"failed to prepare Entity event subscriptions"))
	{
		Py_Finalize();
		return EXIT_FAILURE;
	}
	KBEngine::PyObjectPtr bindings(PyObject_GetAttrString(target, "bindings"), KBEngine::PyObjectPtr::STEAL_REF);
	const bool ranNoScript = require(bindings && PyLong_AsLong(bindings.get()) == 0,
		"event preparation executed Python attribute lookup");
	bindings = nullptr;
	if (!ranNoScript)
	{
		Py_Finalize();
		return EXIT_FAILURE;
	}
	KBEngine::EntityEvents::installMigratedEvents(target, preparedEvents);

	PyObject* fireArgs[] = {PyUnicode_FromString("ping"), PyLong_FromLong(7)};
	PyObject* fired = fireArgs[0] && fireArgs[1] ?
		KBEngine::EntityEvents::pyFire(target, {fireArgs, 2, nullptr}) : NULL;
	const bool positionalOk = fired == Py_True;
	Py_XDECREF(fired);
	PyObject* names = Py_BuildValue("(s)", "eventName");
	fired = names && fireArgs[0] ? KBEngine::EntityEvents::pyFire(target, {fireArgs, 0, names}) : NULL;
	const bool namedOk = fired == Py_True;
	Py_XDECREF(fired);
	Py_XDECREF(names);
	names = Py_BuildValue("(s)", "value");
	fired = names && fireArgs[0] && fireArgs[1] ? KBEngine::EntityEvents::pyFire(target, {fireArgs, 1, names}) : NULL;
	const bool rejectedPayload = !fired && PyErr_ExceptionMatches(PyExc_TypeError);
	PyErr_Clear();
	Py_XDECREF(fired);
	Py_XDECREF(names);
	Py_XDECREF(fireArgs[0]);
	Py_XDECREF(fireArgs[1]);
	PyObject* total = PyObject_GetAttrString(target, "total");
	const bool firedOnTarget = require(positionalOk && namedOk && rejectedPayload && total && PyLong_AsLong(total) == 8,
		"restored Entity event callback did not execute on the target object");
	Py_XDECREF(total);
	if (!firedOnTarget)
	{
		Py_Finalize();
		return EXIT_FAILURE;
	}

	KBEngine::MemoryStream malformedEventPayload;
	malformedEventPayload << static_cast<KBEngine::uint32>(1);
	KBEngine::MemoryStream malformedMigrationStream;
	malformedMigrationStream.appendBlob(&malformedEventPayload);
	const KBEngine::uint32 sentinel = 0x51A7B10B;
	malformedMigrationStream << sentinel;
	if (!require(!KBEngine::EntityEvents::createFromStream(target, malformedMigrationStream),
		"malformed Entity event payload was accepted"))
	{
		Py_Finalize();
		return EXIT_FAILURE;
	}

	KBEngine::uint32 restoredSentinel = 0;
	malformedMigrationStream >> restoredSentinel;
	if (!require(restoredSentinel == sentinel,
		"malformed Entity event payload consumed the following migration section"))
	{
		Py_Finalize();
		return EXIT_FAILURE;
	}

	Py_Finalize();
	std::cout << "CELL_EVENT_MIGRATION_TEST_PASS" << std::endl;
	return EXIT_SUCCESS;
}
