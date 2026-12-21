#include "pyscript/pickler.h"
#include "pyscript/pythread_lock.h"
#include "pyscript/scriptstdouterr.h"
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
	const bool compatible = PyLong_Check(value) && PyLong_AsLong(value) == 42 &&
		Pickler::pickle(value) == legacy && Pickler::pickle(value, 0) == "I42\n.";
	Py_DECREF(value);
	return compatible;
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
	const bool pickle = modules && checkPickle();
	Pickler::finalise();
	const bool streams = modules && checkStreamRollback();
	const bool threads = checkThreadState();
	const int finalised = Py_FinalizeEx();
	if (!modules || !pickle || !streams || !threads || finalised != 0)
	{
		std::cerr << "Python " PY_VERSION " modules=" << modules << " pickle=" << pickle
			<< " streams=" << streams << " threads=" << threads << " finalised=" << finalised << '\n';
		return EXIT_FAILURE;
	}
	return EXIT_SUCCESS;
}
