#include "model.h"

#include <algorithm>

namespace KBEngine::ScriptCheck
{
// 使用扫描时记录的文件名，避免 Windows 的文件系统大小写规则掩盖 Linux 上的导入问题。
std::string foldedModulePath(const fs::path& path)
{
	auto key = path.generic_u8string();
	for (char& c : key)
		if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
	return key;
}

namespace
{
struct Match
{
	const Module* module = nullptr;
	bool ambiguous = false;
};

using CaseIndex = std::map<std::string, const Module*>;

Match find(const Project& project, const std::string& app, std::string name,
	const Module* source, const CaseIndex* index = nullptr)
{
	if (name.empty() || name.front() == '$' || name.front() == '@') return {};
	auto level = name.find_first_not_of('.');
	if (level == std::string::npos) level = name.size();
	name.erase(0, level);
	if (level)
	{
		if (!source) return {};
		// 相对导入以 __package__ 为准。命名空间包可以跨多个搜索目录，不能仅在当前文件旁查找。
		std::set<std::string> inferred;
		if (source->packages.empty())
		{
			auto dir = (project.report.assets / fs::u8path(source->file)).parent_path();
			for (const auto& [target, paths] : project.searchPaths)
			{
				if (app != "common" && target != app) continue;
				for (const auto& root : paths)
				{
					auto relative = dir.lexically_relative(root);
					if (relative.empty() || relative == "." || *relative.begin() == "..") continue;
					auto package = relative.generic_u8string();
					if (package.find('.') != std::string::npos) continue;
					std::replace(package.begin(), package.end(), '/', '.');
					inferred.insert(std::move(package));
				}
			}
		}
		Match result;
		for (auto package : source->packages.empty() ? inferred : source->packages)
		{
			for (size_t i = 1; i < level && !package.empty(); ++i)
			{
				auto dot = package.rfind('.');
				package.resize(dot == std::string::npos ? 0 : dot);
			}
			if (package.empty()) continue;
			if (!name.empty()) package += "." + name;
			auto match = find(project, app, package, nullptr, index);
			if (match.ambiguous || (result.module && match.module && result.module != match.module))
				return {nullptr, true};
			if (match.module) result.module = match.module;
		}
		return result;
	}
	if (project.runtimeModules.count(name.substr(0, name.find('.')))) return {};
	std::replace(name.begin(), name.end(), '.', '/');
	auto entry = [&](const fs::path& path) -> const Module* {
		if (index)
		{
			auto it = index->find(foldedModulePath(path));
			return it == index->end() ? nullptr : it->second;
		}
		auto it = project.modules.find(path);
		return it == project.modules.end() ? nullptr : &it->second;
	};
	auto file = [&](fs::path path) -> const Module* {
		if (auto* source = entry(path)) return source;
		return entry(path.replace_extension(".pyc"));
	};
	const auto package = fs::u8path(name + "/__init__.py"), script = fs::u8path(name + ".py");
	auto lookup = [&](const fs::path& dir) -> const Module* {
		if (auto* init = file(dir / package)) return init;
		return file(dir / script);
	};
	Match result;
	for (const auto& [target, paths] : project.searchPaths)
	{
		if (app != "common" && target != app) continue;
		// 逐层确定父包。普通包会终止同层命名空间目录的合并，后续只能在该包内找子模块。
		auto begin = paths.begin(), end = paths.end();
		for (auto pos = name.find('/'); pos != std::string::npos; pos = name.find('/', pos + 1))
		{
			const auto prefix = name.substr(0, pos);
			const auto init = fs::u8path(prefix + "/__init__.py"), parent = fs::u8path(prefix + ".py");
			for (auto dir = begin; dir != end; ++dir)
			{
				if (file(*dir / init))
				{
					begin = dir;
					end = dir + 1;
					break;
				}
				// 普通模块没有静态子包。动态提供的 __path__ 无法在离线检查中确定。
				if (file(*dir / parent))
				{
					begin = end;
					break;
				}
			}
			if (begin == end) break;
		}
		for (auto dir = begin; dir != end; ++dir)
		{
			auto* candidate = lookup(*dir);
			if (!candidate) continue;
			if (result.module && result.module != candidate) return {nullptr, true};
			result.module = candidate;
			// 每端以搜索路径中的第一个实现为准。同名公共模块可以是有意保留的默认实现。
			if (app == "common" || !index) break;
		}
	}
	return result;
}

bool openExports(const Module& module)
{
	return !module.usesDefaultExports() || !module.wildcardImports.empty() || module.names.count("__path__");
}

class Dependencies
{
	Project& project;
	CaseIndex index;
	bool caseMismatch(const Module& source, const Import& entry, const std::string& name)
	{
		auto* other = find(project, source.app, name, &source, &index).module;
		if (!other) return false;
		project.report.add(1102, entry.at, "Import '" + name + "' differs in case from '" +
			other->file + "'.", source.app, {other->file}, true);
		return true;
	}

	void check(const Module& source, const Import& entry)
	{
		const auto& name = entry.module;
		if (project.runtimeModules.count(name.substr(0, name.find('.')))) return;
		auto& report = project.report;
		auto match = find(project, source.app, name, &source);
		if (match.ambiguous)
			return report.detail(entry.at, "import", name, name.front() == '.' ? "ambiguousPackage" : "multipleApps");
		auto* target = match.module;
		const auto& member = entry.member;
		const bool named = !member.empty() && member != "*";
		// 包可以重导出名称，也可以通过 from pkg import sub 隐式加载子模块。
		if (named && (!target || !target->names.count(member)))
		{
			auto sub = name + (name.back() == '.' ? "" : ".") + member;
			auto child = find(project, source.app, sub, &source);
			if (child.module) return;
			if (child.ambiguous || (target && openExports(*target)))
				return report.detail(entry.at, "import", sub, "dynamicExports");
			if (caseMismatch(source, entry, sub)) return;
		}
		if (target)
		{
			if (target->failed || target == &source) return;
			if (named && !target->names.count(member))
				report.add(1103, entry.at, "No static export '" + member + "' in '" + name + "'.",
					source.app, {target->file}, true);
			return;
		}
		if (caseMismatch(source, entry, name)) return;
		if (source.app != "common" && name.front() != '.')
		{
			auto* other = find(project, "common", name, &source).module;
			if (other)
			{
				report.add(1104, entry.at, "Module '" + name + "' is outside the " + source.app +
					" search paths.", source.app, {other->file}, true);
				return;
			}
		}
		auto dot = name.find('.');
		auto* root = dot != std::string::npos && dot > 0 ?
			resolveModule(project, source.app, name.substr(0, dot)) : nullptr;
		if ((name.front() == '.' && name.find_first_not_of('.') != std::string::npos) ||
			(root && !openExports(*root)))
			report.add(1101, entry.at, "Cannot find local module '" + name + "'.",
				source.app, root ? Location{root->file} : Location{}, true);
		else report.detail(entry.at, "import", name, "unresolvedImport");
	}

public:
	explicit Dependencies(Project& p) : project(p) {}

	void run()
	{
		for (const auto& [path, module] : project.modules)
		{
			auto [it, added] = index.emplace(foldedModulePath(path), &module);
			if (!added) it->second = nullptr;
		}
		for (const auto& [path, module] : project.modules)
			for (const auto& entry : module.directImports) check(module, entry);
	}
};
}

const Module* resolveModule(const Project& project, const std::string& app, const std::string& name,
	const Module* source)
{
	return find(project, app, name, source).module;
}

void indexPackages(Project& project)
{
	// 同一脚本可能既能以 base.zones.session 加载，也能以 zones.session 加载。
	// 先记录静态导入实际使用的包名；没有导入证据时才尝试各搜索根下的候选名。
	for (const auto& [path, source] : project.modules)
		for (const auto& entry : source.directImports)
		{
			if (entry.module.empty() || entry.module.front() == '.') continue;
			auto record = [&](const std::string& name, const Module* target) {
				if (!target) return;
				auto file = fs::u8path(target->file);
				auto dot = name.rfind('.');
				const bool package = file.filename() == "__init__.py" || file.filename() == "__init__.pyc";
				if (!package && dot == std::string::npos) return;
				auto& module = project.modules.at(project.report.assets / file);
				module.packages.insert(package ? name : name.substr(0, dot));
			};
			auto* target = resolveModule(project, source.app, entry.module);
			record(entry.module, target);
			if (entry.member.empty() || entry.member == "*" || (target && target->names.count(entry.member))) continue;
			auto child = entry.module + "." + entry.member;
			record(child, resolveModule(project, source.app, child));
		}
}

void checkImports(Project& project)
{
	Dependencies(project).run();
}
}
