#include "model.h"

#include <algorithm>
#include <optional>

namespace KBEngine::ScriptCheck
{
namespace
{
// 只核对签名。默认值和实参的内容都不参与函数体分析。
std::string signatureError(const Function& fn, const Use& use, bool bound)
{
	const size_t offset = bound ? 1 : 0;
	const size_t count = static_cast<size_t>(fn.positional);
	if (offset + use.args.size() > count && !fn.variable)
		return "expected at most " + std::to_string(count) + " positional argument(s), got " +
			std::to_string(offset + use.args.size()) + (offset ? " including self." : ".");
	const auto filled = std::min(count, offset + use.args.size());
	for (const auto& name : use.keywords)
	{
		auto first = fn.parameters.begin() + fn.positionalOnly;
		auto param = std::find(first, fn.parameters.end(), name);
		if (param == fn.parameters.end())
		{
			if (fn.keywordRest) continue;
			return "unexpected keyword argument '" + name + "'.";
		}
		if (param < fn.parameters.begin() + filled)
			return "multiple values for argument '" + name + "'.";
	}
	for (size_t i = filled; i < fn.parameters.size(); ++i)
	{
		const auto& name = fn.parameters[i];
		if (fn.defaults.count(name)) continue;
		if (i < size_t(fn.positionalOnly) || std::find(use.keywords.begin(), use.keywords.end(), name) == use.keywords.end())
			return "missing required argument '" + name + "'.";
	}
	return {};
}

const Module* member(const Project& project, const Module& module, const std::string& path,
	size_t importedEnd, std::string& name)
{
	auto dot = path.rfind('.');
	if (dot == std::string::npos)
	{
		if (path.empty() || path.front() != '$') return nullptr;
		name = path.substr(1);
		if (!module.names.count(name) && module.wildcardImports.size() == 1 &&
			!module.dynamic && !name.empty() && name.front() != '_')
		{
			auto* other = resolveModule(project, module.app, *module.wildcardImports.begin(), &module);
			if (other && other->usesDefaultExports() && other->names.count(name))
				return other;
		}
		return &module;
	}
	name = path.substr(dot + 1);
	if (importedEnd && importedEnd <= dot)
	{
		// from pkg import rules 先取 pkg.rules 属性，只有属性不存在时才尝试导入同名子模块。
		const auto split = path.rfind('.', importedEnd - 1);
		if (split == std::string::npos) return nullptr;
		const auto parent = path.substr(0, path.find_first_not_of('.') > split ? split + 1 : split);
		const auto exported = path.substr(split + 1, importedEnd - split - 1);
		if (auto* package = resolveModule(project, module.app, parent, &module))
		{
			if (package->failed || package->dynamic || package->globalWrites.count(exported)) return nullptr;
			if (package->names.count(exported))
			{
				auto alias = package->aliases.find(exported);
				// 类、工厂以及动态属性不能按同名文件的函数签名检查。
				if (alias == package->aliases.end() || alias->second.empty() || alias->second.front() == '$')
					return nullptr;
				return resolveModule(project, module.app,
					alias->second + path.substr(importedEnd, dot - importedEnd), package);
			}
			if (package->names.count("__getattr__") || !package->wildcardImports.empty()) return nullptr;
		}
	}
	// from . import value 的模块路径只包含前导点，不能去掉最后一个点。
	const auto length = path.find_first_not_of('.') > dot ? dot + 1 : dot;
	return resolveModule(project, module.app, path.substr(0, length), &module);
}

class PythonAnalysis
{
	Project& project;
	using Names = std::set<std::string>;
	std::map<const Module*, std::optional<Names>> exports;

	const Module* imported(const Module& source, const std::string& name) const
	{
		return resolveModule(project, source.app, name, &source);
	}

	const Names* publicNames(const Module& module, unsigned depth)
	{
		if (depth > 48 || !module.usesDefaultExports()) return nullptr;
		// 先插入未知状态，遇到循环导入时停止。无法确认完整导出集合时不报告缺失名称。
		auto [it, added] = exports.try_emplace(&module);
		if (added)
		{
			Names names;
			for (const auto& name : module.names)
				if (!name.empty() && name.front() != '_') names.insert(name);
			for (const auto& path : module.wildcardImports)
			{
				auto* other = imported(module, path);
				auto* more = other ? publicNames(*other, depth + 1) : nullptr;
				if (!more) return nullptr;
				names.insert(more->begin(), more->end());
			}
			it->second = std::move(names);
		}
		return it->second ? &*it->second : nullptr;
	}

	void checkNames(const Module& module)
	{
		if (module.dynamic || module.unresolved.empty()) return;
		std::vector<const Names*> wildcards;
		for (const auto& path : module.wildcardImports)
		{
			auto* target = imported(module, path);
			auto* names = target ? publicNames(*target, 0) : nullptr;
			if (!names) return;
			wildcards.push_back(names);
		}
		for (const auto& [name, at] : module.unresolved)
		{
			if (module.names.count(name) || std::any_of(wildcards.begin(), wildcards.end(),
				[&](const Names* names) { return names->count(name); })) continue;
			// 注册到 sys.modules 只让模块可导入，并不会给业务脚本创建同名全局变量。
			std::string message = "Undefined name '" + name + "'.";
			if (name == "Math" || name == "KBEngine" || name == "KBExtra" || name == "math")
				message = "Name '" + name + "' is not defined. Did you forget 'import " + name + "'?";
			project.report.add(1004, at, message, module.app);
		}
	}

public:
	explicit PythonAnalysis(Project& p) : project(p) {}

	void run()
	{
		for (const auto& [path, module] : project.modules)
		{
			checkNames(module);
			for (const auto& use : module.uses)
			{
				if (use.kind != Use::Call || use.path.empty() || use.path.front() == '@') continue;
				auto* fn = resolveFunction(project, module, use.path, use.importedEnd);
				if (!fn) continue;
				checkPythonCall(project.report, module, use, *fn, use.path.front() == '$' ? use.path.substr(1) : use.path, false);
			}
		}
	}
};
}

const Function* resolveFunction(const Project& project, const Module& module, const std::string& path,
	size_t importedEnd)
{
	std::string name;
	auto* source = member(project, module, path, importedEnd, name);
	if (!source || source->failed || source->dynamic || source->globalWrites.count(name)) return nullptr;
	auto it = source->functions.find(name);
	return it == source->functions.end() ? nullptr : &it->second;
}

void analyzePython(Project& project)
{
	PythonAnalysis(project).run();
}

void checkPythonCall(Report& report, const Module& module, const Use& use, const Function& fn,
	const std::string& label, bool bound)
{
	if (fn.decorated || use.expanded)
	{
		++report.pythonSkipped;
		report.detail(use.at, "python", label, fn.decorated ? "decoratedFunction" : "expandedArguments");
		return;
	}
	auto error = signatureError(fn, use, bound);
	++report.pythonChecked;
	if (!error.empty()) report.add(1005, use.at, label + "(): " + error, module.app, fn.at);
}
}
