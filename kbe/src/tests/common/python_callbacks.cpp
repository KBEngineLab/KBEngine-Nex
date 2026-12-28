#include "entitydef/method.h"
#include "entitydef/component_lookup.h"
#include "baseapp/dbid_callback.h"
#include "dbmgr/raw_database_command.h"
#include "pyscript/py_macros.h"
#include "server/serverconfig.h"
#include "server/script_timers.h"
#include "python_test_runtime.h"
#include "../server_interfaces.h"
#include "client_lib/client_interface.h"
#define DEFINE_IN_INTERFACE
#include "client_lib/client_interface.h"
#undef DEFINE_IN_INTERFACE

#include <chrono>
#include <cstdio>
#include <cstring>

namespace
{
using namespace KBEngine;

bool checkDBIDCallbacks(PyObject* globals)
{
	if (PyRun_SimpleString(R"(
dbid_events = []
def dbid_callback(*args):
    dbid_events.append(args)
)") != 0)
		return false;

	PY_CALLBACKMGR callbacks;
	auto* callback = PyDict_GetItemString(globals, "dbid_callback");
	const auto source = CallbackSourceContext::component(DBMGR_TYPE, 1, 7);
	const auto stale = CallbackSourceContext::component(DBMGR_TYPE, 1, 6);
	const auto id = callbacks.save(callback, source, 60);
	if (dispatchDBIDCallback(callbacks, id, stale, nullptr, 42, false) || !callbacks.pending(id) ||
		!dispatchDBIDCallback(callbacks, id, source, nullptr, 42, true) ||
		dispatchDBIDCallback(callbacks, id, source, Py_None, 42, false))
		return false;

	const auto remote = CallbackSourceContext::component(BASEAPP_TYPE, 3);
	const auto manager = CallbackSourceContext::component(BASEAPPMGR_TYPE, 4);
	if (!dispatchDBIDCallback(callbacks, callbacks.save(callback, manager, 60), manager, Py_None, 42, false) ||
		!dispatchDBIDCallback(callbacks, callbacks.save(callback, source, 60), source, callback, 42, false) ||
		!dispatchDBIDCallback(callbacks, callbacks.save(callback, remote, 60), remote, callback, UINT64_MAX, true))
		return false;
	return PyRun_SimpleString(R"(
assert dbid_events == [(None, 0, False), (None, 0, False),
                       (dbid_callback, 42, False), (dbid_callback, 2**64-1, True)]
assert all(type(event[2]) is bool for event in dbid_events)
del dbid_events, dbid_callback
)") == 0;
}

bool checkDatabaseCommand()
{
	auto& interfaces = g_kbeSrvConfig.getDBMgr().dbInterfaceInfos;
	interfaces.emplace_back();
	std::memcpy(interfaces.back().name, "testPure", sizeof("testPure"));
	interfaces.back().isPure = true;
	const size_t index = interfaces.size() - 1;
	PyObjectPtr sql(PyBytes_FromStringAndSize("a\0b", 3), PyObjectPtr::STEAL_REF);
	PyObjectPtr name(PyUnicode_FromString("testPure"), PyObjectPtr::STEAL_REF);
	PyObjectPtr keys(Py_BuildValue("(ss)", "callback", "dbInterfaceName"), PyObjectPtr::STEAL_REF);
	PyObject* values[] = {sql.get(), PyDict_GetItemString(PyEval_GetBuiltins(), "print"), name.get()};
	RawDatabaseCommand command;
	const bool parsed = command.parse({values, 1, keys.get()});
	interfaces.pop_back();
	if (!parsed || command.dbInterfaceIndex != index || command.callback != values[1])
		return false;

	// 不可用的连接不能占用回调 ID，也不能返回 Python 的成功值。
	PY_CALLBACKMGR callbacks;
	const auto refs = Py_REFCNT(values[1]);
	const bool rejected = !command.send(nullptr, callbacks) && PyErr_ExceptionMatches(PyExc_RuntimeError) &&
		Py_REFCNT(values[1]) == refs;
	PyErr_Clear();

	MemoryStream stream;
	command.write(stream, 17);
	if (stream.length() != RawDatabaseCommand::headerSize + 3)
		return false;
	ENTITY_ID entity;
	uint16 db;
	COMPONENT_ID component;
	COMPONENT_TYPE type;
	CALLBACK_ID callback;
	stream >> entity >> db >> component >> type >> callback;
	return rejected && entity == -1 && db == index && component == g_componentID &&
		type == g_componentType && callback == 17 && stream.readBlobChecked() == std::string("a\0b", 3);
}

struct TimerProbe : TimerHandler
{
	ScriptTimers timers;
	ScriptID id = 0;
	int userArg = 0;
	int calls = 0;

	~TimerProbe() override { timers.cancelAll(); }

	void handleTimeout(TimerHandle handle, void* data) override
	{
		id = timers.getIDForHandle(handle);
		userArg = static_cast<int>(reinterpret_cast<intptr_t>(data));
		++calls;
	}

	void onRelease(TimerHandle handle, void*) override { timers.releaseTimer(handle); }
};

bool checkClientTimers()
{
	// 不初始化 ServerApp。两个客户端共享游戏时间，但队列与实体的 ID 空间必须独立。
	Timers firstQueue, secondQueue;
	TimerProbe first, second, sibling;
	const auto now = g_kbetime;
	const auto one = first.timers.addTimer(firstQueue, 10, .5f, 0.f, -7, &first);
	const auto two = second.timers.addTimer(secondQueue, 10, .5f, .1f, 42, &second);
	const auto other = sibling.timers.addTimer(firstQueue, 10, .5f, .1f, 99, &sibling);
	if (!one || one != two || one != other || firstQueue.process(now + 4) != 0)
		return false;
	sibling.timers.cancelAll();
	if (firstQueue.process(now + 5) != 1 || first.id != one || first.userArg != -7 ||
		!first.timers.isEmpty() || second.calls || sibling.calls)
		return false;
	if (secondQueue.process(now + 5) != 1 || secondQueue.process(now + 6) != 1 ||
		second.id != two || second.userArg != 42 || !second.timers.delTimer(two))
		return false;
	return second.timers.isEmpty() && secondQueue.process(now + 7) == 0 &&
		firstQueue.process(now + 7) == 0 && !sibling.calls;
}

bool checkTimerCancellation()
{
	struct CancelSiblings : TimerProbe
	{
		int releases = 0;
		size_t pending = 0;
		Timers queue;

		void onRelease(TimerHandle handle, void* data) override
		{
			TimerProbe::onRelease(handle, data);
			if (++releases == 1)
			{
				// 第二个嵌套取消会触发队列清理，外层节点必须活到 onRelease 返回。
				timers.delTimer(2);
				timers.delTimer(3);
				pending = queue.size();
			}
		}
	} probe;

	for (int id = 1; id <= 3; ++id)
		if (probe.timers.addTimer(probe.queue, 10, 1.f, 0.f, 0, &probe) != id)
			return false;
	probe.timers.cancelAll();
	if (probe.releases != 3 || probe.pending != 1 || !probe.queue.empty() || !probe.timers.isEmpty())
		return false;

	// 模拟迁移恢复的非连续 ID，确保后续分配仍复用最小空位。
	probe.timers.directAddTimer(2, probe.queue.add(g_kbetime + 1, 0, &probe, nullptr));
	const auto first = probe.timers.addTimer(probe.queue, 10, 1.f, 0.f, 0, &probe);
	const auto next = probe.timers.addTimer(probe.queue, 10, 1.f, 0.f, 0, &probe);
	probe.timers.cancelAll();
	return first == 1 && next == 3 && probe.releases == 6 && probe.queue.empty();
}

// 性能数据只在显式选择基准时输出，常规 CTest 不受机器负载和时钟精度影响。
template<class Invoke>
bool measure(const char* name, PyObject* globals, Invoke invoke)
{
	constexpr int iterations = 250000;
	for (int i = 0; i < 10000; ++i)
		invoke();
	if (PyRun_SimpleString("target.calls = 0") != 0)
		return false;
	const auto start = std::chrono::steady_clock::now();
	for (int i = 0; i < iterations; ++i)
		invoke();
	const auto elapsed = std::chrono::steady_clock::now() - start;
	PyObject* calls = PyObject_GetAttrString(PyDict_GetItemString(globals, "target"), "calls");
	const bool valid = calls && PyLong_AsLong(calls) == iterations;
	Py_XDECREF(calls);
	if (!valid || PyErr_Occurred())
		return false;
	std::printf("%s %.2f\n", name, std::chrono::duration<double, std::nano>(elapsed).count() / iterations);
	return true;
}

bool benchmark(PyObject* globals)
{
	if (PyRun_SimpleString(R"(
class Target:
    calls = 0
    def onEnterWorld(self):
        self.calls += 1
    def onControlled(self, value):
        self.calls += 1
    def onGlobalData(self, key, value):
        self.calls += 1
    def onTimer(self, timer_id, user_arg):
        self.calls += 1
target = Target()
)") != 0)
		return false;

	PyObject* target = PyDict_GetItemString(globals, "target");
	MethodDescription rpc(1, BASEAPP_TYPE, "onEnterWorld");
	return measure("callback0", globals, [=] {
		SCRIPT_OBJECT_CALL_ARGS0(target, "onEnterWorld", false);
	}) && measure("callbackO", globals, [=] {
		SCRIPT_OBJECT_CALL_ARGS1(target, "onControlled", "O", Py_True, false);
	}) && measure("callbackOO", globals, [=] {
		SCRIPT_OBJECT_CALL_ARGS2(target, "onGlobalData", "OO", Py_True, Py_None, false);
	}) && measure("timerIi", globals, [=] {
		SCRIPT_OBJECT_CALL_ARGS2(target, "onTimer", "Ii", 12345u, -42, false);
	}) && measure("rpc0", globals, [&] {
		PyObject* func = PyObject_GetAttrString(target, rpc.getName());
		rpc.callAndDiscard(func, nullptr);
		Py_XDECREF(func);
	});
}

bool checkCellSerialization(PyObject* globals)
{
	if (!script::Pickler::initialize() || PyRun_SimpleString(R"(
class CellValue:
    calls = 0
    def __reduce__(self):
        self.calls += 1
        raise LookupError("cell value")
bad_cell = CellValue()
bad_dict = {"item": bad_cell}
bad_list = [bad_cell]
bad_tuple = (bad_cell,)
good_cell = {"item": (1, 2, 3)}
bad_archive = {"gold": 125, "items": good_cell.keys()}
)") != 0)
		return false;

	MemoryStream stream;
	const auto rejected = [&](DataType& type, const char* name, size_t prefix = 0) {
		MemoryStream failedStream;
		const bool failed = !type.tryAddCellValue(failedStream, PyDict_GetItemString(globals, name)) &&
			PyErr_ExceptionMatches(PyExc_LookupError) && failedStream.length() == prefix;
		PyErr_Clear();
		return failed;
	};
	PythonType python;
	PyDictType dict;
	PyListType list;
	PyTupleType tuple;
	struct PythonArray : FixedArrayType
	{
		PythonArray()
		{
			dataType_ = new PythonType();
			dataType_->incRef();
		}
	} array;
	FixedDictType nested;
	FixedDictType::DictItemDataTypePtr field(new FixedDictType::DictItemDataType{new PythonType(), false, 0});
	field->dataType->incRef();
	nested.getKeyTypes().emplace_back("item", field);
	auto* good = PyDict_GetItemString(globals, "good_cell");
	bool ok = rejected(python, "bad_cell") && rejected(dict, "bad_dict") &&
		rejected(list, "bad_list") && rejected(tuple, "bad_tuple") && rejected(nested, "bad_dict") &&
		rejected(array, "bad_list", sizeof(ArraySize)) &&
		PyRun_SimpleString("assert bad_cell.calls == 6") == 0 &&
		dict.tryAddCellValue(stream, good) && stream.readBlobChecked() == script::Pickler::pickle(good);

	// 已有字段不能掩盖后续 pickle 失败；被排除的字段不能执行用户的 __reduce__。
	MemoryStream archive;
	archive << uint32(1);
	struct MissingScalar : UnicodeType
	{
		void addToStream(MemoryStream*, PyObject*) override {}
	} missing;
	PyObjectPtr empty(PyUnicode_FromString(""), PyObjectPtr::STEAL_REF);
	ok = ok && empty && !missing.tryAddPersistentValue(archive, empty.get()) &&
		PyErr_ExceptionMatches(PyExc_ValueError);
	PyErr_Clear();
	ok = ok && !dict.tryAddPersistentValue(archive, PyDict_GetItemString(globals, "bad_archive")) &&
		PyErr_ExceptionMatches(PyExc_TypeError) && archive.length() == sizeof(uint32);
	PyErr_Clear();
	auto* bad = PyDict_GetItemString(globals, "bad_dict");
	ok = ok && nested.tryAddPersistentValue(archive, bad) && archive.length() == sizeof(uint32);
	field->persistent = true;
	ok = ok && !nested.tryAddPersistentValue(archive, bad) && PyErr_ExceptionMatches(PyExc_LookupError);
	PyErr_Clear();
	ok = ok && !array.tryAddPersistentValue(archive, PyDict_GetItemString(globals, "bad_list")) &&
		PyErr_ExceptionMatches(PyExc_LookupError);
	PyErr_Clear();
	MemoryStream retry;
	ok = ok && PyRun_SimpleString("assert bad_cell.calls == 8") == 0 &&
		dict.tryAddPersistentValue(retry, good) && retry.readBlobChecked() == script::Pickler::pickle(good);
	script::Pickler::finalise();
	return ok;
}

bool checkRpc(PyObject* globals)
{
	if (PyRun_SimpleString(R"(
import weakref
class Result:
    pass
refs = []
def rpc(value=0):
    result = Result()
    refs.append(weakref.ref(result))
    events.append(value)
    return result
def rpcAsync():
    coro = target.later()
    refs.append(weakref.ref(coro))
    return coro
def rpcFail():
    raise RuntimeError('rpc')
args = (42,)
empty_kwargs = {}
rpc_kwargs = {'value': 42}
component_keys = ('all', 'componentName')
component_name = 'Inventory'
)") != 0)
		return false;

	// EntityCall 上的组件查询在本地解析参数，DEF 方法只按声明顺序序列化。
	PyObject* values[] = {Py_True, PyDict_GetItemString(globals, "component_name")};
	const char* name = nullptr;
	int all = 0;
	if (!ComponentLookup::parse({values, 0, PyDict_GetItemString(globals, "component_keys")}, name, all) ||
		!all || std::strcmp(name, "Inventory") != 0 ||
		!ComponentLookup::parse({values + 1, 1, nullptr}, name, all) || all)
		return false;
	if (!MethodDescription::checkRpcKeywords(nullptr) ||
		!MethodDescription::checkRpcKeywords(PyDict_GetItemString(globals, "empty_kwargs")) ||
		MethodDescription::checkRpcKeywords(PyDict_GetItemString(globals, "rpc_kwargs")) ||
		!PyErr_ExceptionMatches(PyExc_TypeError))
		return false;
	PyErr_Clear();

	MethodDescription method(1, BASEAPP_TYPE, "rpc");
	PyObject* func = PyDict_GetItemString(globals, "rpc");
	// 保留需要结果的调用形式。只有调用方释放后，弱引用才应失效。
	PyObject* owned = method.call(func, nullptr);
	const bool alive = owned && PyRun_SimpleString("assert refs[0]() is not None") == 0;
	Py_XDECREF(owned);
	if (!alive)
		return false;
	method.callAndDiscard(func, nullptr);
	method.callAndDiscard(PyDict_GetItemString(globals, "rpcFail"), nullptr);
	method.callAndDiscard(PyDict_GetItemString(globals, "rpcAsync"), nullptr);
	method.pushArgType(new UInt32Type());
	method.callAndDiscard(func, PyDict_GetItemString(globals, "args"));
	method.callAndDiscard(func, PyDict_GetItemString(globals, "pair"));
	return PyRun_SimpleString(R"(
assert events[-3:] == [0, 0, 42], events
assert errors == [RuntimeError, AssertionError], errors
assert [ref() is not None for ref in refs] == [False, False, True, False]
sys.excepthook = sys.__excepthook__
)") == 0;
}

bool checkCallbacks(PyObject* globals)
{
	if (PyRun_SimpleString(R"(
import sys
events = []
errors = []
sys.excepthook = lambda typ, value, tb: errors.append(typ)
class Target:
    lookups = 0
    def __getattribute__(self, name):
        if name == 'record':
            self.lookups += 1
        return object.__getattribute__(self, name)
    @property
    def broken(self):
        raise LookupError('descriptor')
    def record(self, *args):
        events.append(args)
    def fail(self):
        raise ValueError('callback')
    async def later(self):
        events.append('async')
target = Target()
pair = (1, 2)
)") != 0)
		return false;
	PyObject* target = PyDict_GetItemString(globals, "target");
	PyObject* pair = PyDict_GetItemString(globals, "pair");
	int evaluated = 0;
	SCRIPT_OBJECT_CALL_ARGS1(target, "missing", "i", ++evaluated, false);
	if (evaluated || AsyncioHelper::rejectAwaitable(Py_None, "record"))
		return false;
	SCRIPT_OBJECT_CALL_ARGS0(target, "missing", true);
	SCRIPT_OBJECT_CALL_ARGS0(target, "broken", false);
	SCRIPT_OBJECT_CALL_ARGS0(target, "fail", false);
	SCRIPT_OBJECT_CALL_ARGS0(target, "record", false);
	SCRIPT_OBJECT_CALL_ARGS1(target, "record", "O", Py_True, false);
	SCRIPT_OBJECT_CALL_ARGS1(target, "record", "O", pair, false);
	SCRIPT_OBJECT_CALL_ARGS2(target, "record", "OO", pair, Py_None, false);
	SCRIPT_OBJECT_CALL_ARGS2(target, "record", "Ii", 12345u, -42, false);
	SCRIPT_OBJECT_CALL_ARGS3(target, "record", "IsO", 42u, "key", Py_True, false);
	SCRIPT_OBJECT_CALL_ARGS4(target, "record", "iiii", 1, 2, 3, 4, false);
	SCRIPT_OBJECT_CALL_ARGS5(target, "record", "iiiii", 1, 2, 3, 4, 5, false);
	if (PyRun_SimpleString(R"(
assert errors == [AttributeError, LookupError, ValueError], errors
errors.clear()
assert events == [(), (True,), pair, (pair, None), (12345, -42), (42, 'key', True), (1,2,3,4), (1,2,3,4,5)]
assert target.lookups == len(events)
Target.record = lambda self: events.append('reloaded')
)") != 0)
		return false;
	SCRIPT_OBJECT_CALL_ARGS0(target, "record", false);
	SCRIPT_OBJECT_CALL_ARGS0(target, "later", false);
	const bool rpc = checkRpc(globals);
	// 各组用例在栈上创建临时类型，析构后必须清掉对应的 UID 注册项。
	DataTypes::finalise();
	const bool cell = checkCellSerialization(globals);
	DataTypes::finalise();
	// 退出时推进已提交的协程，验证 C++ 释放返回引用后任务依然可执行。
	AsyncioHelper::shutdown();
	return rpc && cell && PyRun_SimpleString(R"(
import gc
gc.collect()
assert events[-6:] == ['reloaded', 0, 0, 42, 'async', 'async'], events
assert all(ref() is None for ref in refs)
)") == 0;
}
}

int main(int argc, char** argv)
{
	const bool timing = argc == 4 && std::strcmp(argv[3], "--benchmark") == 0;
	if (argc != 3 && !timing)
		return 1;
	KBEngine::g_componentType = KBEngine::BASEAPP_TYPE;
	KBEngine::ServerConfig config;
	config.asyncioRepeatOffset_ = 0.01f;
	initializeTestPython(argv);
	PyObject* globals = PyModule_GetDict(PyImport_AddModule("__main__"));
	const bool ok = globals && (timing ? benchmark(globals) :
		checkClientTimers() && checkTimerCancellation() && checkDatabaseCommand() &&
		checkDBIDCallbacks(globals) && checkCallbacks(globals));
	if (PyErr_Occurred())
	{
		PyErr_PrintEx(0);
		Py_FinalizeEx();
		return 1;
	}
	return Py_FinalizeEx() == 0 && ok ? 0 : 1;
}
