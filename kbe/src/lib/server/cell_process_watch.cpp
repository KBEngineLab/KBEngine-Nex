#include "cell_process_watch.h"

#include <string_view>

#if defined(__linux__)
#include <csignal>
#include <fstream>
#include <poll.h>
#include <sstream>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace KBEngine::CellRecovery
{
namespace
{
#if KBE_PLATFORM == PLATFORM_WIN32
uint64 processStart(HANDLE handle)
{
	FILETIME created{}, exited{}, kernel{}, user{};
	if (!GetProcessTimes(handle, &created, &exited, &kernel, &user))
		return 0;
	return (static_cast<uint64>(created.dwHighDateTime) << 32) | created.dwLowDateTime;
}

bool isCellApp(HANDLE handle)
{
	wchar_t path[32768];
	DWORD length = static_cast<DWORD>(sizeof(path) / sizeof(path[0]));
	if (!QueryFullProcessImageNameW(handle, 0, path, &length))
		return false;
	const std::wstring_view image(path, length);
	const auto separator = image.find_last_of(L"\\/");
	return separator != std::wstring_view::npos && _wcsicmp(path + separator + 1, L"cellapp.exe") == 0;
}
#elif defined(__linux__) && defined(SYS_pidfd_open)
ProcessIdentity readLinuxIdentity(const std::string& path)
{
	struct stat ns{};
	if (::stat((path + "/ns/pid").c_str(), &ns) != 0)
		return {};

	std::ifstream statFile(path + "/stat");
	std::string line;
	if (!std::getline(statFile, line))
		return {};
	const auto commEnd = line.rfind(')');
	if (commEnd == std::string::npos || line.size() <= commEnd + 2)
		return {};

	ProcessIdentity identity;
	std::istringstream pidField(line);
	std::istringstream fields(line.substr(commEnd + 2));
	std::string field;
	// comm 可以包含空格和括号；从最后一个右括号之后数到进程启动时间。
	for (int index = 3; index < 22; ++index)
		if (!(fields >> field))
			return {};
	if (!(pidField >> identity.pid) || !(fields >> identity.started))
		return {};
	identity.pidNamespace = static_cast<uint64>(ns.st_ino);
	return identity;
}

bool isCellApp(const std::string& procPath)
{
	char path[4096];
	const auto length = ::readlink((procPath + "/exe").c_str(), path, sizeof(path));
	if (length <= 0 || static_cast<size_t>(length) == sizeof(path))
		return false;
	const std::string_view image(path, static_cast<size_t>(length));
	const auto separator = image.find_last_of('/');
	return separator != std::string_view::npos && image.substr(separator + 1) == "cellapp";
}
#endif
}

ProcessIdentity ProcessIdentity::current()
{
#if KBE_PLATFORM == PLATFORM_WIN32
	return { GetCurrentProcessId(), processStart(GetCurrentProcess()), 0 };
#elif defined(__linux__) && defined(SYS_pidfd_open)
	auto identity = readLinuxIdentity("/proc/self");
	// /proc 可能来自外层 PID 命名空间，不能用其中的 PID 打开本进程。
	return identity.pid == static_cast<uint32>(getpid()) ? identity : ProcessIdentity{};
#else
	return {};
#endif
}

std::unique_ptr<ProcessWatch> ProcessWatch::open(const ProcessIdentity& identity, bool canTerminate)
{
	if (!identity.pid || !identity.started)
		return {};

#if KBE_PLATFORM == PLATFORM_WIN32
	if (identity.pidNamespace != 0)
		return {};
	const DWORD access = SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION;
	auto handle = OpenProcess(access | (canTerminate ? PROCESS_TERMINATE : 0), FALSE, identity.pid);
	if (!handle && canTerminate)
	{
		handle = OpenProcess(access, FALSE, identity.pid);
		canTerminate = false;
	}
	if (!handle)
		return {};
	std::unique_ptr<ProcessWatch> watch(new ProcessWatch(handle));
	watch->canTerminate_ = canTerminate && isCellApp(handle);
	if (processStart(handle) != identity.started || WaitForSingleObject(handle, 0) != WAIT_TIMEOUT)
		return {};
	return watch;
#elif defined(__linux__) && defined(SYS_pidfd_open)
	const auto local = ProcessIdentity::current();
	if (!local.pidNamespace || identity.pidNamespace != local.pidNamespace)
		return {};
	const auto handle = ::syscall(SYS_pidfd_open, static_cast<pid_t>(identity.pid), 0);
	if (handle < 0)
		return {};
	std::unique_ptr<ProcessWatch> watch(new ProcessWatch(static_cast<int>(handle)));
	const auto procPath = "/proc/" + std::to_string(identity.pid);
	const auto actual = readLinuxIdentity(procPath);
	watch->canTerminate_ = canTerminate && isCellApp(procPath);
	struct pollfd state{static_cast<int>(handle), POLLIN, 0};
	// 读 /proc 期间如果旧进程退出，就不能把新 PID 对应的资料与旧 pidfd 混用。
	if (actual.pid != identity.pid || actual.started != identity.started ||
		actual.pidNamespace != identity.pidNamespace || ::poll(&state, 1, 0) != 0)
		return {};
	return watch;
#else
	(void)canTerminate;
	return {};
#endif
}

ProcessWatch::~ProcessWatch()
{
#if KBE_PLATFORM == PLATFORM_WIN32
	CloseHandle(handle_);
#elif defined(__linux__)
	::close(handle_);
#endif
}

bool ProcessWatch::exited() const
{
#if KBE_PLATFORM == PLATFORM_WIN32
	return WaitForSingleObject(handle_, 0) == WAIT_OBJECT_0;
#elif defined(__linux__) && defined(SYS_pidfd_open)
	struct pollfd state{handle_, POLLIN, 0};
	return ::poll(&state, 1, 0) == 1 && (state.revents & POLLIN) != 0;
#else
	return false;
#endif
}

bool ProcessWatch::terminate() const
{
	if (!canTerminate_)
		return false;
#if KBE_PLATFORM == PLATFORM_WIN32
	return TerminateProcess(handle_, 1) != FALSE;
#elif defined(__linux__) && defined(SYS_pidfd_send_signal)
	return ::syscall(SYS_pidfd_send_signal, handle_, SIGKILL, nullptr, 0) == 0;
#else
	return false;
#endif
}
}
