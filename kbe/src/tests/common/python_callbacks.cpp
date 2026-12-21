#include "entitydef/method.h"
#include "pyscript/py_macros.h"
#include "server/serverconfig.h"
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
)") != 0)
		return false;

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
	DataTypes::finalise();
	// 退出时推进已提交的协程，验证 C++ 释放返回引用后任务依然可执行。
	AsyncioHelper::shutdown();
	return rpc && PyRun_SimpleString(R"(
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
	const bool ok = globals && (timing ? benchmark(globals) : checkCallbacks(globals));
	if (PyErr_Occurred())
	{
		PyErr_PrintEx(0);
		Py_FinalizeEx();
		return 1;
	}
	return Py_FinalizeEx() == 0 && ok ? 0 : 1;
}
