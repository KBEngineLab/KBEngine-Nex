#include "pyscript/pickler.h"
#include "pyscript/py_binding.h"
#include "pyscript/pythread_lock.h"
#include "pyscript/scriptstdouterr.h"
#include "pyscript/vector3.h"
#include "server/server_errors.h"
#include "python_test_runtime.h"

#include <cstdlib>
#include <iostream>
#include <thread>

namespace
{
using KBEngine::script::Pickler;
using KBEngine::script::PyThreadStateLock;
using KBEngine::script::ScriptStdErr;
using KBEngine::script::ScriptStdOut;
using KBEngine::script::ScriptStdOutErr;

// 与 Entity 共用绑定模板和签名，验证出错时不会进入定时器逻辑。
struct TimerTarget : PyObject
{
	int calls = 0;
	PyObject* add(float initial, float repeat, int userArg)
	{
		++calls;
		return PyBool_FromLong(initial == 1.0f && repeat == 2.0f && userArg == 42);
	}
};

bool checkBindings()
{
	using Binding = KBEngine::script::TypedMethod<&TimerTarget::add, KBEngine::script::sig::addTimer>;
	TimerTarget target{};
	PyObject* values[] = {PyFloat_FromDouble(1), PyLong_FromLong(42), PyFloat_FromDouble(2)};
	PyObject* names = Py_BuildValue("(ss)", "userArg", "repeatOffset");
	PyObject* result = Binding::call(&target, values, 1, names);
	const bool mixed = result == Py_True;
	Py_XDECREF(result);
	Py_DECREF(names);
	names = Py_BuildValue("(sss)", "initialOffset", "userArg", "repeatOffset");
	result = Binding::call(&target, values, 0, names);
	const bool named = result == Py_True;
	Py_XDECREF(result);
	Py_DECREF(names);
	std::swap(values[1], values[2]);
	result = Binding::call(&target, values, 3, nullptr);
	const bool positional = result == Py_True;
	Py_XDECREF(result);
	result = Binding::call(&target, values, 2, nullptr);
	const bool missing = !result && PyErr_ExceptionMatches(PyExc_TypeError);
	Py_XDECREF(result);
	PyErr_Clear();
	names = Py_BuildValue("(s)", "initialOffset");
	result = Binding::call(&target, values, 2, names);
	const bool duplicate = !result && PyErr_ExceptionMatches(PyExc_TypeError);
	Py_XDECREF(result);
	PyErr_Clear();
	Py_DECREF(names);
	for (auto* value : values)
		Py_DECREF(value);
	return mixed && named && positional && missing && duplicate && target.calls == 3;
}

bool checkUnsignedIdentifiers()
{
	using KBEngine::script::parseUnsigned;
	uint32_t cell = 7;
	uint64_t dbid = 0;
	PyObject* negative = PyLong_FromLong(-1);
	PyObject* tooLarge = PyLong_FromUnsignedLongLong(1ULL << 32);
	PyObject* maximum = PyLong_FromUnsignedLongLong(UINT64_MAX);
	// 创建失败后脚本可以重试，索引和已有的属性值都不能被错误返回值覆盖。
	const bool underflow = !parseUnsigned(negative, cell) && PyErr_ExceptionMatches(PyExc_OverflowError) && cell == 7;
	PyErr_Clear();
	const bool overflow = !parseUnsigned(tooLarge, cell) && PyErr_ExceptionMatches(PyExc_OverflowError) && cell == 7;
	PyErr_Clear();
	const bool typeError = !parseUnsigned(Py_None, cell) && PyErr_ExceptionMatches(PyExc_TypeError) && cell == 7;
	PyErr_Clear();
	const bool valid = parseUnsigned(maximum, dbid) && dbid == UINT64_MAX;
	Py_DECREF(negative);
	Py_DECREF(tooLarge);
	Py_DECREF(maximum);
	return underflow && overflow && typeError && valid;
}

bool checkSpaceIDs()
{
	using namespace KBEngine::script;
	uint32_t space = 12;
	PyObject* values[] = {PyLong_FromUnsignedLongLong((1ULL << 32) + 1), PyUnicode_FromString("key"),
		PyUnicode_FromString("value")};
	const char *key, *value;
	const bool overflow = !Args{values, 3, nullptr}.parseUnsignedFirst(sig::setSpaceData, &space, &key, &value) &&
		PyErr_ExceptionMatches(PyExc_OverflowError) && space == 12;
	PyErr_Clear();
	for (auto* item : values)
		Py_DECREF(item);
	PyObject* names = Py_BuildValue("(s)", "spaceID");
	PyObject* id = PyLong_FromLong(-1);
	const Args args{&id, 0, names};
	const bool negative = !args.parseUnsignedFirst(sig::entitiesForSpace, &space) &&
		PyErr_ExceptionMatches(PyExc_OverflowError) && space == 12;
	PyErr_Clear();
	Py_DECREF(id);
	id = PyLong_FromUnsignedLong(UINT32_MAX);
	const bool valid = args.parseUnsignedFirst(sig::getSpaceLayout, &space) && space == UINT32_MAX;
	Py_DECREF(id);
	Py_DECREF(names);
	return overflow && negative && valid;
}

bool checkRandomPointCount()
{
	using namespace KBEngine::script;
	PyObject* names = Py_BuildValue("(ss)", "layer", "maxPoints");
	PyObject* values[] = {Py_None, PyFloat_FromDouble(1), PyLong_FromLong(0), nullptr};
	const Args args{values, 2, names};
	const auto check = [&](long long input, PyObject* error) {
		values[3] = PyLong_FromLongLong(input);
		PyObject *center, *count;
		float radius;
		unsigned char layer;
		uint32_t result = 7;
		const bool ok = args.parse(sig::getRandomPoints, &center, &radius, &count, &layer) &&
			parseBoundedUnsigned(count, result, uint32_t{4096}, "maxPoints");
		const bool valid = error ? !ok && PyErr_ExceptionMatches(error) && result == 7 :
			ok && result == input;
		PyErr_Clear();
		Py_DECREF(values[3]);
		return valid;
	};
	const bool valid = check(-1, PyExc_OverflowError) && check(1LL << 32, PyExc_OverflowError) &&
		check(4097, PyExc_ValueError) && check(4096, nullptr) && check(0, nullptr);
	Py_DECREF(names);
	Py_DECREF(values[1]);
	Py_DECREF(values[2]);
	return valid;
}

bool checkResponseCodes()
{
	using namespace KBEngine::script;
	PyObject* values[] = {PyUnicode_FromString("order"), PyBytes_FromString(""), nullptr};
	PyObject* names = Py_BuildValue("(s)", "errorCode");
	const auto check = [&](long input, PyObject* error) {
		values[2] = PyLong_FromLong(input);
		const char *order, *data;
		Py_ssize_t length;
		PyObject* raw;
		uint16_t code = SERVER_ERR_MAX;
		const bool ok = Args{values, 2, names}.parse(sig::chargeResponse, &order, &data, &length, &raw) &&
			parseBoundedUnsigned(raw, code, uint16_t{SERVER_ERR_MAX - 1}, "errorCode");
		const bool valid = error ? !ok && PyErr_ExceptionMatches(error) && code == SERVER_ERR_MAX :
			ok && code == input;
		PyErr_Clear();
		Py_DECREF(values[2]);
		return valid;
	};
	const bool valid = check(SERVER_SUCCESS, nullptr) && check(SERVER_ERR_MAX - 1, nullptr) &&
		check(SERVER_ERR_MAX, PyExc_ValueError) && check(65536, PyExc_OverflowError) && check(-1, PyExc_OverflowError);
	Py_DECREF(names);
	Py_DECREF(values[0]);
	Py_DECREF(values[1]);
	return valid;
}

bool checkDestroyArgs()
{
	using namespace KBEngine::script;
	int remove = 0, write = -1;
	PyObject* values[] = {Py_False, Py_True};
	PyObject* names = Py_BuildValue("(s)", "writeToDB");
	const bool named = Args{values, 0, names}.parse(sig::destroy, &remove, &write) && remove == 0 && write == 0;
	Py_DECREF(names);
	names = Py_BuildValue("(s)", "deleteFromDB");
	const bool duplicate = !Args{values, 1, names}.parse(sig::destroy, &remove, &write) &&
		PyErr_ExceptionMatches(PyExc_TypeError);
	PyErr_Clear();
	Py_DECREF(names);
	names = Py_BuildValue("(s)", "unknown");
	const bool unknown = !Args{values, 0, names}.parse(sig::destroy, &remove, &write) &&
		PyErr_ExceptionMatches(PyExc_TypeError);
	PyErr_Clear();
	Py_DECREF(names);
	PyObject* globals = PyModule_GetDict(PyImport_AddModule("__main__"));
	PyObject* broken = PyRun_String("type('BadFlag', (), {'__bool__': lambda self: 1/0})()",
		Py_eval_input, globals, globals);
	const bool failed = broken && !Args{&broken, 1, nullptr}.parse(sig::destroy, &remove, &write) &&
		PyErr_ExceptionMatches(PyExc_ZeroDivisionError);
	PyErr_Clear();
	Py_XDECREF(broken);
	return named && duplicate && unknown && failed;
}

bool checkStreamRollback()
{
	ScriptStdOut::installScript(nullptr);
	ScriptStdErr::installScript(nullptr);
	ScriptStdOutErr streams;
	// 在两个流都已替换后让 print 查找失败，覆盖部分安装时的异常保留和还原。
	const bool prepared = PyRun_SimpleString(
		"import sys, builtins\n"
		"saved_out, saved_err, saved_print = sys.stdout, sys.stderr, builtins.print\n"
		"del builtins.print\n") == 0;
	const bool failed = prepared && !streams.install() && PyErr_ExceptionMatches(PyExc_AttributeError);
	PyErr_Clear();
	if (streams.isInstall())
		streams.uninstall();
	const bool restored = prepared && PyRun_SimpleString(
		"builtins.print = saved_print\n"
		"assert sys.stdout is saved_out and sys.stderr is saved_err\n") == 0;
	const bool retry = restored && streams.install() && streams.uninstall();
	ScriptStdErr::uninstallScript();
	ScriptStdOut::uninstallScript();
	return failed && retry;
}

bool checkVectorView()
{
	using KBEngine::script::ScriptVector3;
	int changes = 0;
	ScriptVector3* view = nullptr;
	bool detachOnChange = false;
	ScriptVector3::PYVector3ChangedCallback notify = [&] {
		++changes;
		if (detachOnChange)
			view->onLoseRef();
	};
	Vector3 position(0.f, 0.f, 0.f);
	ScriptVector3::installScript(PyImport_AddModule("__main__"), "Vector3");
	// 两个导航接口共用同一转换路径。列表必须是新建路径点唯一的持有者。
	PyObject* points = ScriptVector3::toList({position, Vector3(1.f, 2.f, 3.f)});
	const bool owned = points && PyList_GET_SIZE(points) == 2 &&
		Py_REFCNT(PyList_GET_ITEM(points, 0)) == 1 && Py_REFCNT(PyList_GET_ITEM(points, 1)) == 1;
	Py_XDECREF(points);
	view = new ScriptVector3(&position, &notify);
	PyObject* globals = PyModule_GetDict(PyImport_AddModule("__main__"));
	const bool ok = PyDict_SetItemString(globals, "view", view) == 0 && PyRun_SimpleString(R"(
view.set(z=3, x=1, y=2)
for op in (lambda: view.set(4, None, 6), lambda: setattr(view, 'x', None)):
    try:
        op()
    except TypeError:
        pass
    else:
        raise AssertionError("invalid coordinate accepted")
assert view.tuple() == (1., 2., 3.)
view[1] = 4.
)") == 0 && changes == 2 && position.x == 1.f && position.y == 4.f && position.z == 3.f;
	// 模拟转换脚本触发实体销毁：乘法只能修改分离后的副本，不能再写回原坐标。
	detachOnChange = true;
	const bool detached = PyRun_SimpleString(R"(
class Scale:
    def __float__(self):
        view.x = 5.
        return 2.
view *= Scale()
assert view.tuple() == (10., 8., 6.)
view.set(9, 8, 7)
del view, Scale
)") == 0 && changes == 3 && position.x == 5.f && position.y == 4.f && position.z == 3.f;
	Py_DECREF(view);
	ScriptVector3::uninstallScript();
	return owned && ok && detached;
}

bool checkPickle()
{
	if (!Pickler::initialize())
		return false;
	Pickler::finalise();
	if (Pickler::getUnpickleFuncTableModule() || !Pickler::initialize() ||
		!Pickler::getUnpickleFuncTableModule())
		return false;

	// 由升级前的 3.12.13 生成。读写两端同时改用新协议时，单纯的往返测试仍会通过。
	const std::string legacy("\x80\x04K*.", 5);
	PyObject* value = Pickler::unpickle(legacy);
	if (!value)
		return false;
	std::string data;
	const bool compatible = PyLong_Check(value) && PyLong_AsLong(value) == 42 &&
		Pickler::tryPickle(value, data) && data == legacy &&
		Pickler::pickle(value) == legacy && Pickler::pickle(value, 0) == "I42\n.";
	Py_DECREF(value);

	// 失败不能被解释为没有初始化参数，也不能清除脚本本身抛出的异常。
	PyObject* globals = PyModule_GetDict(PyImport_AddModule("__main__"));
	PyObject* params = PyRun_String("{'bad': type('Bad', (), {'__reduce__': lambda self: 1/0})()}",
		Py_eval_input, globals, globals);
	const bool rejected = params && !Pickler::tryPickle(params, data) &&
		PyErr_ExceptionMatches(PyExc_ZeroDivisionError) && data == legacy;
	PyErr_Clear();
	Py_XDECREF(params);
	return compatible && rejected;
}

bool checkThreadState()
{
	bool attached = false;
	std::thread worker([&attached] {
		try
		{
			PyThreadStateLock outer;
			PyThreadState* state = PyThreadState_GetUnchecked();
			{
				PyThreadStateLock inner;
				attached = state && PyThreadState_GetUnchecked() == state;
			}
			attached = attached && PyThreadState_GetUnchecked() == state;
		}
		catch (const std::exception& error)
		{
			std::cerr << error.what() << '\n';
			attached = false;
		}
	});
	// 工作线程需要获取 GIL，主线程不能持有 GIL 等待 join。
	Py_BEGIN_ALLOW_THREADS
	worker.join();
	Py_END_ALLOW_THREADS
	return attached;
}
}

int main(int argc, char** argv)
{
	if (argc != 3)
		return EXIT_FAILURE;

	KBEngine::DebugHelper debugHelper;
	initializeTestPython(argv);

	const bool modules = Py_Version == PY_VERSION_HEX &&
		PyRun_SimpleString("import _ctypes, _decimal, _sqlite3, _ssl, _zstd, cProfile, pickle\n") == 0;
	const bool bindings = modules && checkBindings() && checkUnsignedIdentifiers() &&
		checkRandomPointCount() && checkSpaceIDs() && checkResponseCodes() && checkDestroyArgs();
	const bool pickle = modules && checkPickle();
	const bool vectorView = pickle && checkVectorView();
	Pickler::finalise();
	const bool streams = modules && checkStreamRollback();
	const bool threads = checkThreadState();
	const int finalised = Py_FinalizeEx();
	if (!modules || !bindings || !pickle || !vectorView || !streams || !threads || finalised != 0)
	{
		std::cerr << "Python " PY_VERSION " modules=" << modules << " bindings=" << bindings << " pickle=" << pickle
			<< " vectorView=" << vectorView << " streams=" << streams << " threads=" << threads << " finalised=" << finalised << '\n';
		return EXIT_FAILURE;
	}
	return EXIT_SUCCESS;
}
