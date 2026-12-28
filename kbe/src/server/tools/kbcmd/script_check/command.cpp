#include "command.h"
#include "model.h"

#include "pyscript/kbe_python.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <tuple>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

namespace KBEngine::ScriptCheck
{
using Json = nlohmann::json;

void Report::add(int code, Location at, std::string message, std::string app, Location related, bool warning)
{
	if (diagnostics.size() >= 10000 && code != 9999)
		throw std::length_error("Diagnostic limit exceeded (10000).");
	if (!warning)
		status = std::max(status, code == 9999 ? 3 : code >= 9000 ? 2 : 1);
	diagnostics.push_back({code, std::move(at), std::move(message), std::move(app), std::move(related), warning});
}

void Report::detail(const Location& at, const std::string& category, const std::string& method,
	const std::string& reason, bool partly, size_t argument)
{
	// 限制大项目的报告开销。明细达到上限后继续完整统计调用次数。
	if (details.size() < 10000)
		details.push_back({at, category, method, reason, partly, argument});
	else ++omittedDetails;
}

void Report::skip(const Use& use, const std::string& reason, const std::string& method, bool partly)
{
	++reasons[reason];
	++(partly ? partial : skipped);
	detail(use.at, "engine", method.empty() ? use.path : method, reason, partly);
}

std::string Report::relative(const fs::path& path) const
{
	return path.lexically_relative(assets).generic_u8string();
}

std::string Report::read(const fs::path& path)
{
	const auto size = fs::file_size(path);
	if (size > 16 * 1024 * 1024 || bytes + size > 256 * 1024 * 1024)
		throw std::length_error("Input size limit exceeded while reading " + relative(path));
	const auto stamp = fs::last_write_time(path);
	std::ifstream stream(path, std::ios::binary);
	std::string data(static_cast<size_t>(size), '\0');
	if (!stream.read(data.data(), static_cast<std::streamsize>(size)) ||
		stream.peek() != std::char_traits<char>::eof() || fs::last_write_time(path) != stamp)
		throw fs::filesystem_error("read", path, std::make_error_code(std::errc::io_error));
	bytes += data.size();
	return data;
}

namespace
{
fs::path executablePath()
{
#if defined(_WIN32)
	std::wstring path(32768, 0);
	const auto length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
	if (!length || length == path.size())
		throw std::system_error(GetLastError(), std::system_category());
	path.resize(length);
	return fs::canonical(path);
#elif defined(__APPLE__)
	uint32_t length = 0;
	_NSGetExecutablePath(nullptr, &length);
	std::vector<char> path(length);
	if (_NSGetExecutablePath(path.data(), &length) != 0)
		throw std::system_error(std::make_error_code(std::errc::io_error));
	return fs::canonical(path.data());
#else
	return fs::canonical("/proc/self/exe");
#endif
}

std::vector<std::string> arguments(int argc, char** argv)
{
#ifdef _WIN32
	// CRT 的窄字符 argv 会丢失当前系统代码页以外的路径字符。
	std::unique_ptr<LPWSTR, decltype(&LocalFree)> wide(
		CommandLineToArgvW(GetCommandLineW(), &argc), LocalFree);
	if (!wide)
		throw std::system_error(GetLastError(), std::system_category());
	std::vector<std::string> result;
	for (int i = 1; i < argc; ++i)
		result.push_back(fs::path(wide.get()[i]).u8string());
	return result;
#else
	return {argv + 1, argv + argc};
#endif
}

bool parse(const std::vector<std::string>& args, Report& report)
{
	std::set<std::string> seen;
	std::string assets;
	bool json = false;
	for (const auto& arg : args)
	{
		const auto split = arg.find('=');
		const auto key = arg.substr(0, split);
		if (arg == "--format=json")
			json = true;
		if (!seen.insert(key).second)
			report.add(9001, {}, "Duplicate option '" + key + "'.");
		else if (arg.compare(0, 9, "--assets=") == 0)
			assets = arg.substr(9);
		else if (arg != "--check-scripts" && arg != "--format=json" && arg != "--format=text")
			report.add(9001, {}, "Invalid option '" + key + "'. Usage: kbcmd --check-scripts --assets=<directory> [--format=text|json]");
	}
	if (assets.empty())
		report.add(9001, {}, "Missing required option --assets=<directory>.");
	if (!report.status)
		report.assets = fs::absolute(fs::u8path(assets));
	return json;
}

Json position(const Location& at)
{
	auto number = [](int n) { return n > 0 ? Json(n) : Json(nullptr); };
	return {{"file", at.file}, {"line", number(at.line)}, {"column", number(at.column)},
		{"endLine", number(at.endLine)}, {"endColumn", number(at.endColumn)}};
}

void output(Report& report, bool json, const std::string& engineVersion)
{
	auto key = [](const Diagnostic& d) {
		return std::tie(d.at.file, d.at.line, d.at.column, d.app, d.code, d.message, d.related.file, d.related.line);
	};
	auto& items = report.diagnostics;
	std::sort(items.begin(), items.end(), [&](const auto& a, const auto& b) { return key(a) < key(b); });
	items.erase(std::unique(items.begin(), items.end(),
		[&](const auto& a, const auto& b) { return key(a) == key(b); }), items.end());
	size_t errors = 0;
	Json diagnostics = Json::array();
	for (const auto& d : items)
	{
		errors += !d.warning;
		const auto code = "KBE" + std::to_string(d.code);
		const auto severity = d.warning ? "warning" : "error";
		if (json)
		{
			auto entry = position(d.at);
			entry.update({{"code", code}, {"severity", severity}, {"app", d.app},
				{"message", d.message}, {"related", Json::array()}});
			if (!d.related.file.empty())
				entry["related"].push_back(position(d.related));
			diagnostics.push_back(std::move(entry));
		}
		else
		{
			std::printf("%s", d.at.file.empty() ? "kbcmd" : d.at.file.c_str());
			if (d.at.line) std::printf(":%d", d.at.line);
			if (d.at.column) std::printf(":%d", d.at.column);
			std::printf(": %s %s: %s", severity, code.c_str(), d.message.c_str());
			if (!d.app.empty()) std::printf(" [%s]", d.app.c_str());
			std::putchar('\n');
			if (!d.related.file.empty())
			{
				std::printf("  -> %s", d.related.file.c_str());
				if (d.related.line) std::printf(":%d", d.related.line);
				if (d.related.column) std::printf(":%d", d.related.column);
				std::putchar('\n');
			}
		}
	}
	if (!json)
	{
		std::printf("Files %zu, errors %zu, warnings %zu. Calls %zu checked, %zu partial, %zu skipped.\n",
			report.files, errors, items.size() - errors, report.checked, report.partial, report.skipped);
		return;
	}
	Json details = Json::array();
	for (const auto& d : report.details)
	{
		auto entry = position(d.at);
		entry.update({{"category", d.category}, {"method", d.method}, {"reason", d.reason},
			{"partial", d.partial}, {"argument", d.argument ? Json(d.argument) : Json(nullptr)}});
		details.push_back(std::move(entry));
	}
	Json document = {
		{"schemaVersion", 1}, {"engineVersion", engineVersion}, {"pythonVersion", PY_VERSION},
		{"scope", {{"assets", report.assets.generic_u8string()},
			{"scripts", report.scripts.empty() ? "" : report.relative(report.scripts)}}},
		{"exitCode", report.status}, {"completed", report.status < 2},
		{"summary", {{"files", report.files}, {"failedFiles", report.failed}, {"bytes", report.bytes},
			{"errors", errors}, {"warnings", items.size() - errors}, {"checkedCalls", report.checked},
			{"partialCalls", report.partial}, {"skippedCalls", report.skipped}}},
		{"coverage", {{"skippedReasons", report.reasons}, {"bindings", report.bindings},
			{"details", std::move(details)}, {"omittedDetails", report.omittedDetails},
			{"python", {{"checkedCalls", report.pythonChecked}, {"skippedCalls", report.pythonSkipped}}}}},
		{"diagnostics", std::move(diagnostics)}
	};
	std::puts(document.dump(-1, ' ', false, Json::error_handler_t::replace).c_str());
}
}

int run(int argc, char** argv, const std::string& engineVersion)
{
	Project project;
	auto& report = project.report;
	bool json = false;
	try
	{
		json = parse(arguments(argc, argv), report);
		if (!report.status)
			loadAssets(project);
		if (report.status < 2)
			analyzeScripts(project, executablePath());
	}
	catch (const fs::filesystem_error& e)
	{
		report.add(9002, {report.relative(e.path1())}, "Cannot access the file or it changed during the check.");
	}
	catch (const std::system_error&)
	{
		report.add(9003, {}, "Cannot determine the executable path or read the command line.");
	}
	catch (const std::length_error& e)
	{
		report.add(9999, {}, e.what());
	}
	catch (const std::exception& e)
	{
		report.add(9999, {}, std::string("Internal checker error: ") + e.what());
	}
	output(report, json, engineVersion);
	return report.status;
}
}
