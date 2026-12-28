#include "api.h"
#include "properties.h"

#include <algorithm>
#include <sstream>

namespace KBEngine::ScriptCheck
{
namespace
{
struct Hierarchy
{
	std::string engine;
	std::map<std::string, const Function*> methods;
	std::set<std::string> ambiguous, fields, assigned, uncertainMethods;
	std::set<const Class*> classes;
	bool dynamic = false, dynamicWrites = false;

	bool uncertain(const std::string& name) const
	{
		return uncertainMethods.count("") || uncertainMethods.count(name);
	}

	bool interceptsRead(const std::string& name) const
	{
		return uncertain(name) || fields.count(name) || methods.count("__getattribute__") || uncertain("__getattribute__");
	}

	bool replaced(const std::string& name) const
	{
		return dynamicWrites || assigned.count(name) || interceptsRead(name);
	}

	bool interceptsWrite(const std::string& name) const
	{
		// assigned 也包含本次赋值，不能单凭它放弃原生只读检查。
		return fields.count(name) || uncertain(name) || methods.count("__setattr__") || uncertain("__setattr__");
	}

	bool sameSignature(const std::string& name, const Function* original) const
	{
		auto it = methods.find(name);
		if (it == methods.end() || replaced(name)) return false;
		if (ambiguous.count(name))
		{
			// 多继承时不猜测最终选中的实现。所有同名方法都能按相同规则绑定参数时，仍可检查签名。
			for (const auto* cls : classes)
				if (const auto* fn = cls->method(name); fn && !original->sameSignature(*fn))
					return false;
			return true;
		}
		return it->second == original || original->sameSignature(*it->second);
	}
};

struct ByName
{
	bool operator()(const Definition* a, const Definition* b) const { return a->name < b->name; }
};
// 多个宿主共享声明时，保持相关位置和报告顺序不受对象地址影响。
using Hosts = std::set<Definition*, ByName>;

bool specialMethod(std::string_view name)
{
	return name.size() >= 4 && name.substr(0, 2) == "__" && name.substr(name.size() - 2) == "__";
}

std::vector<std::string> split(const std::string& path)
{
	std::istringstream input(path);
	std::vector<std::string> result;
	std::string part;
	while (std::getline(input, part, '.')) result.push_back(part);
	return result;
}

class Checker
{
	Project& project;
	Report& report;
	Bindings bindings;
	std::map<std::pair<std::string, const Class*>, Hierarchy> hierarchies;
	std::map<std::pair<std::string, const Class*>, Hosts> hosts;
	std::map<std::pair<std::string, const Definition*>, const Hierarchy*> implementationsByApp;
	std::set<const Class*> players;
	std::map<const Class*, std::vector<const Hierarchy*>> subclasses;
	DefMethods defMethods;
	std::set<std::pair<std::string, std::string>> injected;

	bool isInjected(const std::string& app, const std::string& path) const
	{
		if (injected.empty()) return false;
		if (injected.count({app, path}) || injected.count({"common", path})) return true;
		// 公共脚本可能由任一启用端加载，不能假设它调用的仍是未替换的原生接口。
		return app == "common" && std::any_of(project.enabledApps.begin(), project.enabledApps.end(),
			[&](const std::string& host) { return injected.count({host, path}); });
	}

	bool nativeBase(const std::string& app, const Module& module, const Class& cls, const std::string& path) const
	{
		return engineBase(path) && !module.updated(cls.scopeId, "KBEngine") && !isInjected(app, path);
	}

	// 实体加载和基类查找都按模块导出的名称解析，重导出后的相对导入以所在文件为准。
	std::pair<const Module*, const Class*> resolveClass(const std::string& app, const Module& source,
		std::string path, bool* uncertain = nullptr) const
	{
		const Module* module = &source;
		std::set<std::pair<const Module*, std::string>> seen;
		auto unknown = [uncertain]() -> std::pair<const Module*, const Class*> {
			if (uncertain) *uncertain = true;
			return {};
		};
		while (true)
		{
			if (seen.size() >= 48) return unknown();
			const bool local = path.find('$') == 0;
			auto dot = local ? std::string::npos : path.rfind('.');
			auto name = path.substr(dot + 1);
			if (dot != std::string::npos)
			{
				// Impl.Registry.Agent 中 Registry 也可能是外层类。优先保留最长的有效模块前缀。
				const auto first = path.find_first_not_of('.');
				const Module* provider = nullptr;
				for (; dot != std::string::npos; dot = path.rfind('.', dot - 1))
				{
					const auto length = first > dot ? dot + 1 : dot;
					provider = resolveModule(project, app, path.substr(0, length), module);
					if (provider || first > dot) break;
				}
				module = provider;
				// 外部依赖、导入歧义和编译失败都不能证明转导的类不存在。
				if (!module || module->failed) return unknown();
				name = path.substr(dot + 1);
			}
			else if (local) name.erase(0, 1);
			if (!seen.emplace(module, name).second) return unknown();
			// 模块属性取初始化后的导出值，已在基类表达式中捕获的本地类仍指向原定义。
			auto it = module->classes.find(name);
			if (local && it != module->classes.end())
				return {module, &it->second};
			auto prefix = name.substr(0, name.find('.'));
			if (module->hiddenClasses.count(prefix)) break;
			if (module->uncertainClasses.count(prefix)) return unknown();
			// 中间模块可能只转导外层类。保留嵌套类后缀，继续沿别名解析。
			if (auto alias = module->aliases.find(prefix); alias != module->aliases.end())
			{
				path = alias->second + name.substr(prefix.size());
				continue;
			}
			if (it != module->classes.end()) return {module, &it->second};
			// 引擎通过 PyObject_GetAttrString 取实体类，模块的动态导出在转导时也生效。
			if (module->dynamic || module->names.count("__getattr__")) return unknown();
			if (module->names.count(name) || name.empty()) break;
			// 通配符导入没有显式别名。导出集合不完整或多个来源都可能提供此类时，不能断言缺失。
			const Module* provider = nullptr;
			for (const auto& wildcard : module->wildcardImports)
			{
				auto* other = resolveModule(project, app, wildcard, module);
				if (!other || !other->usesDefaultExports() || !other->wildcardImports.empty() ||
					(provider && other->names.count(name))) return unknown();
				if (name.front() != '_' && other->names.count(name)) provider = other;
			}
			if (!provider) break;
			module = provider;
			path = name;
		}
		return {};
	}

	void invalidateBindings()
	{
		// 先汇总可能被写入的目标，再统一失效。文件扫描顺序不代表脚本加载顺序。
		using Names = std::set<std::string>;
		std::map<const Module*, Names> modules;
		std::map<const Class*, Names> classes;
		for (auto& [file, module] : project.modules)
		{
			for (auto& use : module.uses)
			{
				auto invalidate = [&](const std::string& target, const std::string& name) {
					if (target == "KBEngine" || target == "Math")
					{
						if (!name.empty()) injected.emplace(module.app, target + "." + name);
						else module.dynamicUpdates.emplace(use.scopeId, target);
					}
					else if (target == "builtins" || target == "$__builtins__")
						injected.emplace(module.app, "builtins." + name);
					else if (target == "@self" && !use.owner.empty())
					{
						auto& cls = module.classes.at(use.owner);
						if (name.empty()) cls.dynamicWrites = true;
						else cls.assigned.insert(name);
					}
					else if (!target.empty() && target.front() != '@')
					{
						if (auto* cls = resolveClass(module.app, module, target).second)
							classes[cls].insert(name);
						else if (auto* source = resolveModule(project, module.app, target, &module))
							modules[source].insert(name);
					}
				};
				if (use.kind == Use::Injection)
					invalidate(use.path, use.args.front().text);
				else if (use.kind == Use::Write && use.path.rfind("@", 0) != 0)
				{
					auto dot = use.path.rfind('.');
					if (dot != std::string::npos) invalidate(use.path.substr(0, dot), use.path.substr(dot + 1));
				}
				if (use.kind != Use::Call) continue;
				const bool instance = use.path.rfind("@self.", 0) == 0 && !use.owner.empty();
				auto* fn = instance ? module.classes.at(use.owner).method(use.path.substr(6)) :
					resolveFunction(project, module, use.path, use.importedEnd);
				if (!fn || fn->writes.empty()) continue;
				if (auto it = fn->writes.find("@module"); it != fn->writes.end())
					for (const auto& target : it->second) module.dynamicUpdates.emplace(use.scopeId, target);
				// 只认直接传入的目标，不展开参数、不沿调用链追踪键和值。
				auto argument = [&](const Value& arg, const std::string& parameter) {
					if (arg.kind != Value::Path) return;
					const bool dict = arg.text.rfind("@dict.", 0) == 0;
					auto it = fn->writes.find(dict ? "@dict." + parameter : parameter);
					if (it == fn->writes.end()) return;
					for (const auto& name : it->second) invalidate(dict ? arg.text.substr(6) : arg.text, name);
				};
				const bool bound = instance && methodBinding(std::string_view(use.path).substr(6)) != MethodBinding::Static;
				for (size_t i = 0; i < use.args.size() && i + bound < size_t(fn->positional); ++i)
					argument(use.args[i], fn->parameters[i + bound]);
				for (size_t i = 0; i < use.keywords.size(); ++i)
					argument(use.keywordValues[i], use.keywords[i]);
			}
		}
		for (auto& [file, module] : project.modules)
		{
			// 内置名称是全局读取的最后一个来源。只撤销缺失诊断，不把它当成模块导出。
			const bool openBuiltins = isInjected(module.app, "builtins.");
			for (auto it = module.unresolved.begin(); it != module.unresolved.end();)
			{
				if (openBuiltins || isInjected(module.app, "builtins." + it->first))
				{
					report.detail(it->second, "python", it->first, "injectedMember");
					it = module.unresolved.erase(it);
				}
				else ++it;
			}
			if (auto it = modules.find(&module); it != modules.end())
			{
				if (it->second.count(""))
				{
					module.dynamic = true;
					report.detail({module.file}, "python", module.file, "dynamicUpdate");
				}
				else for (const auto& name : it->second)
				{
					module.names.insert(name);
					module.globalWrites.insert(name);
					module.uncertainClasses.insert(name);
				}
			}
			for (auto& [name, cls] : module.classes)
				if (auto it = classes.find(&cls); it != classes.end())
					for (const auto& member : it->second)
					{
						if (member.empty()) cls.dynamic = true;
						else cls.methodSources[member] = {};
					}
		}
	}

	void bindMethods()
	{
		for (auto& [file, module] : project.modules)
			for (auto& [owner, cls] : module.classes)
			{
				for (const auto& [name, source] : cls.methodSources)
				{
					const auto& path = source.path;
					const Function* fn = nullptr;
					if (path.rfind("@method.", 0) == 0)
					{
						auto it = cls.definitions.find(path);
						if (it != cls.definitions.end()) fn = &it->second;
					}
					else if (!path.empty())
					{
						fn = resolveFunction(project, module, path, source.importedEnd);
						auto dot = path.rfind('.');
						if (!fn && dot != std::string::npos && dot > 0)
						{
							auto base = resolveClass(module.app, module, path.substr(0, dot)).second;
							auto member = path.substr(dot + 1);
							// 引用类字典中的原始定义，不依赖其他类的别名解析顺序。
							if (base && !base->dynamic && !base->methodSources.count(member))
								fn = base->method(member);
						}
					}
					if (fn)
					{
						cls.methods[name] = fn;
						cls.fields.erase(name);
					}
					else cls.assigned.insert(name);
				}
			}
	}

	void inherit(Hierarchy& result, const std::string& app, const Module& module, const Class& cls,
		std::set<const Class*>& active)
	{
		if (active.size() > 96) throw std::length_error("Python inheritance depth limit exceeded in " + module.file);
		// 同名类共用一份记录，无法把各次声明的基类、方法和 self 可靠地对应起来。
		// 停在这一级，其他明确的基类仍可独立提供实体身份。
		if (cls.redefined)
		{
			result.dynamic = true;
			// 仍要保留可能遮蔽原生 API 的名称，否则另一个明确的引擎基类会提供错误的签名。
			result.uncertainMethods.insert(cls.fields.begin(), cls.fields.end());
			result.uncertainMethods.insert(cls.assigned.begin(), cls.assigned.end());
			result.uncertainMethods.insert(cls.subclassWrites.begin(), cls.subclassWrites.end());
			for (const auto& method : cls.methods) result.uncertainMethods.insert(method.first);
			for (const auto& source : cls.methodSources) result.uncertainMethods.insert(source.first);
			result.dynamicWrites |= cls.dynamicWrites || cls.methods.count("__getattribute__");
			return;
		}
		if (active.count(&cls))
		{
			report.add(1003, cls.at, "Circular Python class inheritance.", app);
			result.dynamic = true;
			return;
		}
		if (!result.classes.insert(&cls).second) return;
		if (!active.empty())
			result.uncertainMethods.insert(cls.subclassWrites.begin(), cls.subclassWrites.end());
		active.insert(&cls);
		result.dynamic |= cls.dynamic || cls.methods.count("__getattr__") || cls.methods.count("__getattribute__");
		// 类装饰器、元类和未知的类字典更新都能覆盖继承的原生成员。
		if (cls.dynamic) result.uncertainMethods.insert("");
		result.dynamicWrites |= cls.dynamicWrites;
		result.fields.insert(cls.fields.begin(), cls.fields.end());
		result.assigned.insert(cls.assigned.begin(), cls.assigned.end());
		for (const auto& source : cls.methodSources)
			if (!cls.methods.count(source.first) || cls.assigned.count(source.first))
				result.uncertainMethods.insert(source.first);
		for (const auto& [name, method] : cls.methods)
			if (!result.methods.emplace(name, method).second) result.ambiguous.insert(name);
		for (const auto& base : cls.bases)
		{
			if (base == "$object") continue;
			if (nativeBase(app, module, cls, base))
			{
				result.engine = base.substr(9);
				continue;
			}
			auto [parent, type] = resolveClass(app, module, base);
			if (type) inherit(result, app, *parent, *type, active);
			else
			{
				// 未解析的混入或被替换的基类可能先于原生实现接管任意成员。
				result.dynamic = true;
				result.uncertainMethods.insert("");
			}
		}
		active.erase(&cls);
	}

	const Hierarchy& hierarchy(const std::string& app, const Module& module, const Class& cls)
	{
		auto [it, added] = hierarchies.try_emplace(std::make_pair(app, &cls));
		if (added)
		{
			std::set<const Class*> active;
			inherit(it->second, app, module, cls, active);
			// 当前类显式覆盖的方法优先。多个祖先都提供的方法不依赖遍历顺序猜测。
			for (const auto& method : cls.methods) it->second.ambiguous.erase(method.first);
		}
		return it->second;
	}

	void implementations(Definition& def, const std::string& app)
	{
		if (!def.valid || def.disabled.count(app)) return;
		if (app == "bots" && !project.enabledApps.count(app)) return;
		// 项目路径排在随包标准库之前，但同名模块也可能已加载。离线时不猜测导入缓存。
		if (project.runtimeModules.count(def.name)) return report.detail(def.at, "import", def.name, "ambiguousModule");
		auto* module = resolveModule(project, app, def.name);
		if (!module)
		{
			if (def.required.count(app))
				report.add(3101, def.at, "Missing implementation script " + def.name + ".py", app);
			return;
		}
		if (module->failed) return;
		if (module->bytecodeOnly) return report.detail(def.at, "import", def.name, "bytecodeOnly");
		bool uncertain = false;
		auto [source, type] = resolveClass(app, *module, def.name, &uncertain);
		if (!type)
		{
			if (uncertain || module->dynamic) return report.detail(def.at, "import", def.name, "dynamicExports");
			report.add(3102, {module->file}, "Missing class '" + def.name + "'.", app, def.at);
			return;
		}
		const auto& cls = *type;
		const auto& chain = hierarchy(app, *source, cls);
		implementationsByApp.emplace(std::make_pair(app, &def), &chain);
		for (auto* base : chain.classes) hosts[{app, base}].insert(&def);
		// onBecomePlayer 只切换同模块的玩家类。它不替代普通实体，也不承担必需的 DEF 实现。
		if (app == "bots" && !def.component && !chain.dynamic && !module->globalWrites.count(def.name))
		{
			auto player = module->classes.find("Player" + def.name);
			if (player != module->classes.end() && !project.definitions.count(player->first) &&
				player->second.topLevel && !module->globalWrites.count(player->first))
			{
				const auto& subclass = hierarchy(app, *module, player->second);
				if (!subclass.dynamic && subclass.classes.count(&cls))
				{
					players.insert(&player->second);
					hosts[{app, &player->second}].insert(&def);
				}
			}
		}
		if (!chain.dynamic && (chain.engine.empty() || def.component != (chain.engine == "EntityComponent")))
			report.add(3103, cls.at, def.name + " is missing the required KBEngine base class.", app, def.at);
		auto uncertainMethod = [&](const std::string& name) {
			return chain.uncertain(name) || (chain.dynamic && !cls.method(name));
		};
		// 仅检查声明中明确标记为固定调用约定的回调，不能把所有文档回调都当成必需方法。
		for (const auto& [name, count] : bindings.callbacks(app, def.component ? "EntityComponent" : "Entity"))
		{
			auto fn = chain.methods.find(name);
			if (fn == chain.methods.end() || uncertainMethod(name) || chain.ambiguous.count(name) ||
				fn->second->decorated || chain.replaced(name)) continue;
			if (!fn->second->accepts(static_cast<int>(count + 1)))
				report.add(3106, fn->second->at, def.name + "." + name + " must accept " +
					std::to_string(count) + " positional argument(s) after self.", app, def.at);
		}
		for (auto& [name, method] : def.methods[app])
		{
			auto match = chain.methods.find(name);
			auto label = def.name + "." + name;
			if (uncertainMethod(name))
			{
				report.detail(cls.at, "python", label, "dynamicMember");
				continue;
			}
			if (match == chain.methods.end())
			{
				if (!chain.dynamic) report.add(3104, cls.at, "Missing implementation of DEF method " + label + ".", app, method.at);
				continue;
			}
			auto& fn = *match->second;
			auto& binding = defMethods[&fn];
			if (!binding.hosts) binding.app = app;
			++binding.hosts;
			auto* previous = binding.method;
			binding.method = nullptr;
			if (fn.decorated || chain.ambiguous.count(name)) continue;
			// EntityDef::checkDefMethod 只统计固定位置参数，*args 不能补足 DEF 声明的数量。
			// callerID 只改变实现签名，不能给所有 RPC 统一加一。
			int expected = static_cast<int>(method.args.size());
			const bool caller = method.exposed && fn.positional == expected + 2;
			if ((!caller && fn.positional != expected + 1) || fn.requiredKeyword)
				report.add(3105, fn.at, label + " must accept " + std::to_string(expected) +
					" positional argument(s) after self" + (method.exposed ? " with an optional leading callerID" : "") +
					" and no required keyword-only arguments.", app, method.at);
			else
			{
				method.caller = caller ? Method::Caller::Required : Method::Caller::Absent;
				if (binding.app == app && !chain.dynamic && !chain.fields.count(name) && !chain.assigned.count(name) &&
					(binding.hosts == 1 || (previous && sameMethod(project, *previous, method))))
					binding.method = &method;
				if (app == "cellapp" && method.exposed && !caller)
					report.add(8101, fn.at, label + " is exposed to clients. Consider adding callerID and verifying the caller.", app, method.at, true);
			}
		}
	}

	const Hierarchy* implementation(const std::string& app, const Definition* def) const
	{
		auto it = implementationsByApp.find({app, def});
		return it == implementationsByApp.end() ? nullptr : it->second;
	}

	// 基类方法里的 self 可能是子类实例。访问路径的第一段已被接管时，后续成员不再有可靠的宿主。
	enum class Access { Read, Write, Call };
	bool overridden(const Class& cls, const std::string& member, Access access) const
	{
		auto derived = subclasses.find(&cls);
		return derived != subclasses.end() && std::any_of(derived->second.begin(), derived->second.end(),
			[&](const Hierarchy* child) {
				if (child->methods.count(member)) return true;
				if (access == Access::Write) return child->interceptsWrite(member);
				if (access == Access::Read) return child->interceptsRead(member);
				return child->replaced(member);
			});
	}

	void bindSource(const Module& module, const Use& use, Value& value)
	{
		for (auto& item : value.items) bindSource(module, use, item);
		if (value.kind == Value::Expression) return resolveExpression(project, value);
		if (value.kind == Value::Path && value.text.rfind("@vector.", 0) == 0 &&
			(module.updated(use.scopeId, "Math") || isInjected(module.app, "Math." + value.text.substr(8))))
		{
			value.kind = Value::Unknown;
			value.unknownReason = "injectedMember";
			return;
		}
		if (value.typeGuarded) return;
		if (value.kind != Value::Argument &&
			(value.kind != Value::Path || value.text.rfind("@self.", 0) != 0)) return;
		// 普通 Python 形参没有协议声明，与实体的宿主数量无关。
		if (value.kind == Value::Argument && !defMethods.count(use.caller)) return;
		auto cls = module.classes.find(use.owner);
		if (cls == module.classes.end()) return;
		// 实参的 self 始终指调用者。跨端 RPC 目标或赋值左侧的组件不能用来解释右侧。
		auto it = hosts.find({module.app, &cls->second});
		if (it == hosts.end())
		{
			value.unknownReason = "unknownHost";
			return;
		}
		const auto& candidates = it->second;
		if (candidates.size() > 1) value.unknownReason = "multipleHosts";
		if (value.kind == Value::Argument)
		{
			const auto& binding = defMethods.at(use.caller);
			if (!binding.method || binding.app != module.app || binding.hosts != candidates.size()) return;
			const auto& method = *binding.method;
			const auto& names = use.caller->parameters;
			const auto first = names.begin() + 1 + (method.caller == Method::Caller::Required);
			auto index = size_t(std::find(first, names.end(), value.text) - first);
			if (index < method.args.size()) value.declared = &method.args[index];
			return;
		}
		const auto path = split(value.text);
		const DataType* agreed = nullptr;
		for (auto* def : candidates)
		{
			auto* type = propertySource(module, cls->second, def, path, value);
			if (!type) return;
			if (agreed && !sameType(project, *agreed, *type)) return;
			agreed = type;
		}
		value.declared = agreed;
	}

	const DataType* propertySource(const Module& module, const Class& cls, const Definition* def,
		const std::vector<std::string>& path, Value& value)
	{
		for (size_t i = 1; i < path.size(); ++i)
		{
			auto* chain = i == 1 && players.count(&cls) ?
				&hierarchy(module.app, module, cls) : implementation(module.app, def);
			const auto& part = path[i];
			if (!def->valid || !chain || chain->dynamic || chain->interceptsRead(part) ||
				chain->methods.count(part) || (i == 1 && overridden(cls, part, Access::Read)))
			{
				value.unknownReason = "dynamicMember";
				return nullptr;
			}
			if (i + 1 == path.size())
			{
				if (auto* property = findProperty(*def, module.app, part)) return &property->type;
				if (def->properties.count(part)) value.unknownReason = "unsynchronizedProperty";
				return nullptr;
			}
			if (part == "owner" && def->owners.size() == 1)
				def = &project.definitions.at(*def->owners.begin());
			else if (def->components.count(part))
				def = &project.definitions.at(def->components.at(part));
			else return nullptr;
		}
		return nullptr;
	}

	Validation callback(const Value& arg, const Module& module, const Hierarchy& chain,
		const std::string& owner, int count) const
	{
		const Function* fn = nullptr;
		int bound = 0;
		if (arg.unresolved()) return {false};
		if (arg.kind == Value::Lambda && (count ? arg.acceptsOne : arg.acceptsZero)) return {};
		if (arg.kind == Value::Path)
		{
			if (arg.text.compare(0, 6, "@self.") == 0)
			{
				const auto member = arg.text.substr(6);
				auto cls = module.classes.find(owner);
				if (chain.ambiguous.count(member) ||
					(cls != module.classes.end() && cls->second.ambiguousOverrides.count(member)))
					return {false, {}, "ambiguousMethod"};
				if (chain.dynamic || chain.replaced(member) || !chain.methods.count(member)) return {false};
				fn = chain.methods.at(member);
				bound = methodBinding(member) != MethodBinding::Static;
			}
			else fn = resolveFunction(project, module, arg.text, arg.importedEnd);
			if (!fn || fn->decorated) return {false};
			if (fn->accepts(bound + count)) return {};
		}
		return {true, count ? "expected a callback accepting one timerID." : "expected a callback callable without arguments."};
	}

	void arguments(const Module& module, const Hierarchy& chain, const Use& use,
		const std::string& label, const Api* api, const Method* method = nullptr,
		Method::Caller caller = Method::Caller::Absent)
	{
		const bool rpc = method != nullptr;
		const auto related = rpc ? method->at : Location{};
		if (use.expanded) return report.skip(use, "expandedArguments", label);
		BoundCall bound;
		bool cellCaller = false;
		bool partial = false;
		if (rpc)
		{
			// 装饰器等可能改变 callerID 约定。两种数量都允许，但每种数量只对应一种 DEF 参数偏移。
			const auto minimum = method->args.size() + (caller == Method::Caller::Required);
			const auto maximum = method->args.size() + (caller != Method::Caller::Absent);
			if (!use.keywords.empty() || use.args.size() < minimum || use.args.size() > maximum)
			{
				auto count = std::to_string(minimum);
				if (maximum != minimum) count += " or " + std::to_string(maximum);
				report.add(4002, use.at, label + " expects " + count +
					" positional argument(s) only.", module.app, related);
				++report.checked;
				return;
			}
			cellCaller = use.args.size() > method->args.size();
			if (caller == Method::Caller::Unknown)
			{
				partial = true;
				++report.reasons["unknownCaller"];
				report.detail(use.at, "engine", label, "unknownCaller", true);
			}
			for (const auto& arg : use.args) bound.slots.push_back(&arg);
		}
		else
		{
			if (api->overloads.empty()) return report.skip(use, "unknownSignature", label, true);
			bound = api->bind(use);
			if (!bound.error.empty())
			{
				report.add(use.keywords.empty() ? 2002 : 2003, use.at, label + " " + bound.error, module.app);
				++report.checked;
				return;
			}
			if (!bound.signature) return report.skip(use, "ambiguousOverload", label, true);
		}
		for (size_t i = 0; i < bound.slots.size(); ++i)
		{
			if (!bound.slots[i]) continue;
			const auto& arg = *bound.slots[i];
			// Cell 间的 caller 可以是整数或带有整数 id 的对象，并非 DEF 中的 INT32 参数。
			DataType parameter{rpc ? "INDEX" : bound.signature->checks[i]};
			if (!rpc && parameter.name.rfind("VECTOR", 0) == 0 && bound.signature->names[i] == "value" &&
				(arg.kind == Value::Integer || arg.kind == Value::Real || arg.kind == Value::Boolean))
				parameter.name = "FLOAT";
			const auto& type = rpc && i >= size_t(cellCaller) ? method->args[i - cellCaller] : parameter;
			Validation check;
			if (!rpc && type.name == "INITIAL_PROPERTIES?")
			{
				if (arg.kind == Value::None) continue;
				const auto& checks = bound.signature->checks;
				const auto entity = std::find(checks.begin(), checks.end(), "ENTITY");
				const auto* target = entity == checks.end() ? nullptr : bound.slots[entity - checks.begin()];
				check = target ? validateCreation(project, module, *target, arg) : Validation{false};
			}
			else if (!rpc && (type.name == "CALLBACK" || type.name == "CALLBACK0"))
				check = callback(arg, module, chain, use.owner, type.name == "CALLBACK" ? 1 : 0);
			else check = validateValue(project, type, arg, rpc);
			if (!check.error.empty())
				report.add(rpc ? 4003 : 2004, arg.at, label + " argument " + std::to_string(i + 1) + ": " +
					check.error, module.app, rpc ? type.at : Location{});
			if (check.known) continue;
			// 一个调用可能有多个未知参数。汇总按调用计数，明细按参数定位。
			if (!partial) ++report.reasons[check.reason];
			partial = true;
			report.detail(arg.at.line ? arg.at : use.at, "engine", label, check.reason, true, i + 1);
		}
		if (partial) ++report.partial;
		else ++report.checked;
	}

	void moduleCall(const Module& module, const Hierarchy& chain, const Use& use,
		const std::string& name)
	{
		auto api = bindings.find(module.app, "KBEngine", name);
		if (!api)
		{
			if (use.optionalMember) return report.skip(use, "optionalMember");
			const bool other = bindings.known(module.app, "KBEngine", name);
			if (module.app == "common" && other) return report.skip(use, "unknownApp");
			if (!name.empty() && std::isupper(static_cast<unsigned char>(name[0]))) return report.skip(use, "constructor");
			// 检查器的清单不保证穷举引擎扩展，不能据此判定接口不存在。
			if (!other) return report.skip(use, "unknownApi");
			report.add(2001, use.at, use.path + " is unavailable in this app.", module.app);
			++report.checked;
			return;
		}
		arguments(module, chain, use, use.path, api);
	}

	void vectorCall(const Module& module, const Hierarchy& chain, const Use& use, const std::string& name)
	{
		const auto* api = bindings.find(module.app, "Math", name);
		if (!api) return report.skip(use, "unknownMathMember");
		arguments(module, chain, use, use.path, api);
	}

	void rpcArguments(const Module& module, const Hierarchy& chain, const Use& use,
		const std::string& app, const std::string& label, const Method& method, bool disabled)
	{
		if (disabled || (module.app == "bots" && app != "bots" && !method.exposed))
			report.add(4004, use.at, "RPC " + label + " is not exposed to the caller.", module.app, method.at);
		arguments(module, chain, use, label, nullptr, &method,
			app == "cellapp" && module.app == "cellapp" ? method.caller : Method::Caller::Absent);
	}

	void rpc(const Module& module, const Hierarchy& chain, const Use& use, Definition* def,
		const std::string& app, const std::string& name)
	{
		if (!def || !def->valid) return report.skip(use, "unknownTarget");
		auto& methods = def->methods[app];
		const auto label = def->name + "." + app + "." + name;
		if (!methods.count(name))
		{
			// DEF 未声明时，EntityCall 仍会回退到 Python 对象协议和代理自身的特殊方法。
			if (use.optionalMember) return report.skip(use, "optionalMember", label);
			if (specialMethod(name))
				return report.skip(use, "entityCallMember", label);
			if (auto* api = bindings.find(module.app, "EntityCall", name))
			{
				if (api->kind == Api::Method) return arguments(module, chain, use, "EntityCall." + name, api);
				return report.skip(use, "entityCallMember", label, true);
			}
			report.add(4001, use.at, "Undeclared RPC " + label + ".", module.app, def->at);
			++report.checked;
			return;
		}
		rpcArguments(module, chain, use, app, label, methods.at(name), def->disabled.count(app) != 0);
	}

	void assignment(const Module& module, const Use& use, const std::string& label, const DataType& type)
	{
		auto result = validateValue(project, type, use.args.front());
		if (!result.error.empty())
			report.add(3107, use.at, label + ": " + result.error, module.app, type.at);
		if (!result.known) report.detail(use.at, "property", label, result.reason);
	}

	bool pythonMember(const Module& module, const Hierarchy& target, const Use& use,
		const std::string& owner, const std::string& member)
	{
		if (target.fields.count(member)) return true;
		auto method = target.methods.find(member);
		if (method == target.methods.end()) return false;
		if (use.kind != Use::Call) return true;
		auto cls = module.classes.find(use.owner);
		const bool local = use.path == "@self." + member && cls != module.classes.end();
		auto label = owner + "." + member;
		const bool ambiguous = target.ambiguous.count(member) || (local && cls->second.ambiguousOverrides.count(member));
		if (target.dynamic || ambiguous || target.replaced(member))
		{
			++report.pythonSkipped;
			report.detail(use.at, "python", label, ambiguous ? "ambiguousMethod" : "dynamicMember");
		}
		else checkPythonCall(report, module, use, *method->second, label, methodBinding(member) != MethodBinding::Static);
		return true;
	}

	void instance(const Module& module, const Hierarchy& chain, const Use& use,
		Definition* def, const std::vector<std::string>& path)
	{
		const bool call = use.kind == Use::Call;
		const auto& member = path.back();
		std::string remote;
		bool switched = false;
		std::string engine = chain.engine;
		size_t begin = 1;
		if (path[0] == "@vector" || path[0] == "@new")
		{
			const std::string source = path[0] == "@vector" ? "Math" : "KBEngine";
			const bool dynamic = module.updated(use.scopeId, source);
			if (dynamic || isInjected(module.app, source + "." + path[1]))
			{
				if (call) report.skip(use, dynamic ? "dynamicUpdate" : "injectedMember");
				return;
			}
		}
		if (path[0] == "@vector")
		{
			if (path.size() != 3) return;
			engine = path[1];
			def = nullptr;
			begin = 2;
		}
		else if (path[0] == "@new")
		{
			if (path.size() < 4 || !project.definitions.count(path[2])) return;
			def = &project.definitions.at(path[2]);
			begin = 3;
		}
		if (def)
		{
			// 工厂、组件 owner 和混入类中的 self 都以实际宿主为准，例如 Proxy 还有独立的 API。
			if (auto* host = implementation(module.app, def)) engine = host->engine;
			else if (path[0] == "@new") engine.clear();
		}
		if (engine.empty() && !def)
		{
			if (path.size() == 2) pythonMember(module, chain, use, use.owner, member);
			return;
		}
		if (engine.empty()) engine = def->component ? "EntityComponent" : "Entity";
		for (size_t i = begin; i + 1 < path.size(); ++i)
		{
			const auto& part = path[i];
			if (remote.empty())
			{
				// 普通业务字段上的调用不属于引擎覆盖率，只有这些路径可以继续解析。
				if (!reservedEndpointName(part) && !(def && (def->components.count(part) ||
					(part == "owner" && def->owners.size() == 1)))) return;
				const auto* target = def ? implementation(module.app, def) : &chain;
				if ((i == 1 && path[0] == "@self" && overridden(module.classes.at(use.owner), part, Access::Call)) ||
					!target || target->replaced(part) || target->methods.count(part) ||
					(def && findProperty(*def, module.app, part)))
				{
					if (call) report.skip(use, "dynamicMember");
					return;
				}
			}
			if (part == "owner" && def && def->owners.size() == 1)
			{
				if (!remote.empty()) return report.skip(use, "unknownTarget");
				def = &project.definitions.at(*def->owners.begin());
				const auto* host = implementation(module.app, def);
				engine = host && !host->engine.empty() ? host->engine : "Entity";
			}
			else if (def && def->components.count(part))
			{
				def = &project.definitions.at(def->components.at(part));
				engine = "EntityComponent";
			}
			else if (reservedEndpointName(part))
			{
				if (!call) return;
				const std::string targetApp = part == "base" ? "baseapp" : part == "cell" ? "cellapp" : "bots";
				if (!remote.empty())
				{
					// EntityCall::switchTarget 只处理代理上的直接换端。广播代理、转发后的再次
					// 换端和可能被同名方法截获的访问，不能按最后一个属性猜测 RPC 的 DEF。
					if (switched || remote == "bots" || !def || !def->valid || chain.dynamic ||
						(def->methods.count(remote) && def->methods.at(remote).count(part)))
						return report.skip(use, "unknownTarget");
					if (remote == targetApp || part == "allClients" || part == "otherClients" ||
						(module.app == "bots" && def->component))
					{
						if (use.optionalMember) return report.skip(use, "optionalMember");
						report.add(4004, use.at, "RPC target '" + part + "' is unavailable on this proxy.", module.app);
						++report.checked;
						return;
					}
					// Bots 的实体代理换端时返回原对象，仍按初始端检查暴露性和参数。
					if (module.app != "bots") remote = targetApp;
					switched = true;
					continue;
				}
				if (!bindings.find(module.app, engine, part))
				{
					if (use.optionalMember) return report.skip(use, "optionalMember");
					if (module.app == "common") return report.skip(use, "unknownApp");
					if (chain.dynamic) return report.skip(use, "dynamicMember");
					report.add(4004, use.at, "RPC target '" + part + "' is unavailable in this app.", module.app);
					++report.checked;
					return;
				}
				remote = targetApp;
			}
			else
			{
				if (call && !remote.empty())
				{
					if (def && def->valid)
					{
						// 代理的 id 等属性和已取得的远端方法都是对象，不是未声明的组件。
						if (specialMethod(part) || bindings.find(module.app, "EntityCall", part) ||
							(def->methods.count(remote) && def->methods.at(remote).count(part)))
							return report.skip(use, "entityCallMember");
						if (use.optionalMember) return report.skip(use, "optionalMember");
						report.add(4001, use.at, "Undeclared remote component '" + part + "'.", module.app, def->at);
						++report.checked;
					}
					else report.skip(use, "unknownTarget");
				}
				return;
			}
		}
		if (!remote.empty())
		{
			if (call) rpc(module, chain, use, def, remote, member);
			return;
		}
		const auto* target = def ? implementation(module.app, def) : path.size() == 2 ? &chain : nullptr;
		if (path[0] == "@self" && path.size() == 2 && module.classes.count(use.owner) &&
			players.count(&module.classes.at(use.owner))) target = &chain;
		if (target && pythonMember(module, *target, use, def ? def->name : use.owner, member)) return;
		if (target && use.kind == Use::Write && target->interceptsWrite(member)) return;
		if (path[0] == "@self" && path.size() == 2 &&
			overridden(module.classes.at(use.owner), member, call ? Access::Call : Access::Write))
		{
			if (call) report.skip(use, "ambiguousMethod");
			return;
		}
		if (def && def->properties.count(member))
		{
			const auto* property = findProperty(*def, module.app, member);
			if (property && use.kind == Use::Write)
				assignment(module, use, def->name + "." + member, property->type);
			return;
		}
		// DEF 只能确定协议，不能证明缺少源码的实现没有覆盖同名原生方法。
		if (def && (!target || target->engine.empty()))
		{
			if (call) report.skip(use, "unknownTarget");
			return;
		}
		if (call && target && target->replaced(member)) return report.skip(use, "dynamicMember");
		auto* api = bindings.find(module.app, engine, member);
		if (!api)
		{
			if (call && !chain.dynamic && bindings.known(module.app, engine, member))
			{
				if (use.optionalMember) return report.skip(use, "optionalMember");
				if (module.app == "common") return report.skip(use, "unknownApp");
				report.add(2001, use.at, engine + "." + member + " is unavailable in this app.", module.app);
				++report.checked;
			}
			return;
		}
		if (use.kind == Use::Write && api->kind == Api::ReadOnly)
			report.add(2006, use.at, "Cannot assign to read-only property " + engine + "." + member + ".", module.app);
		if (!call) return;
		if (api->kind != Api::Method)
		{
			report.add(2007, use.at, "Property '" + member + "' is not callable.", module.app);
			++report.checked;
			return;
		}
		arguments(module, chain, use, (engine == "Proxy" && member == "destroy" ? "Entity" : engine) +
			"." + member, api);
	}

	void sharedMember(const Module& module, const Hierarchy& chain, const Use& use,
		const Hosts& candidates, const std::vector<std::string>& path)
	{
		if (path.size() == 2)
		{
			const auto& name = path.back();
			if (use.kind == Use::Call)
			{
				if (pythonMember(module, chain, use, use.owner, name)) return;
				const auto* api = bindings.find(module.app, "Entity", name);
				if (!api) return;
				for (auto* def : candidates)
				{
					auto* host = implementation(module.app, def);
					if (!host || host->dynamic || host->replaced(name) || host->methods.count(name) ||
						def->properties.count(name) || def->components.count(name))
						return report.skip(use, "multipleHosts");
					auto* native = bindings.find(module.app, host->engine, name);
					if (!native || !(*native == *api)) return report.skip(use, "multipleHosts");
				}
				if (api->kind == Api::Method) return arguments(module, chain, use, "Entity." + name, api);
				report.add(2007, use.at, "Property '" + name + "' is not callable.", module.app);
				++report.checked;
				return;
			}
			if (chain.interceptsWrite(name) || overridden(module.classes.at(use.owner), name, Access::Write)) return;
			Value target{Value::Path, use.path, use.at};
			bindSource(module, use, target);
			const auto label = use.owner + "." + name;
			if (target.declared) assignment(module, use, label, *target.declared);
			else if (std::any_of(candidates.begin(), candidates.end(),
				[&](const Definition* def) { return def->properties.count(name); }))
				report.detail(use.at, "property", label, target.unknownReason);
			return;
		}
		if (use.kind != Use::Call) return;
		const auto& endpoint = path[1];
		if (!reservedEndpointName(endpoint)) return;
		if (overridden(module.classes.at(use.owner), endpoint, Access::Call)) return report.skip(use, "multipleHosts");
		const std::string app = endpoint == "base" ? "baseapp" : endpoint == "cell" ? "cellapp" : "bots";
		const Method* agreed = nullptr;
		// 共享接口只有在所有可能宿主都能访问同一签名时才验证一次。缺失或覆盖时不选取某个宿主代替其他宿主。
		for (auto* def : candidates)
		{
			auto* host = implementation(module.app, def);
			if (!host || host->dynamic || host->replaced(endpoint) || host->methods.count(endpoint) ||
				def->properties.count(endpoint) || def->components.count(endpoint) ||
				!bindings.find(module.app, host->engine, endpoint))
				return report.skip(use, "multipleHosts");
			for (size_t i = 2; i + 1 < path.size(); ++i)
			{
				auto component = def->components.find(path[i]);
				if (component == def->components.end()) return report.skip(use, "multipleHosts");
				def = &project.definitions.at(component->second);
			}
			auto group = def->methods.find(app);
			if (!def->valid || def->disabled.count(app) || group == def->methods.end())
				return report.skip(use, "multipleHosts");
			auto method = group->second.find(path.back());
			if (method == group->second.end() || (agreed && !sameMethod(project, *agreed, method->second)))
				return report.skip(use, "multipleHosts");
			agreed = &method->second;
		}
		const auto label = use.owner + "." + app + "." + path.back();
		rpcArguments(module, chain, use, app, label, *agreed, false);
	}

	void check(const Module& module, const Use& use)
	{
		auto path = split(use.path);
		if (path.size() < 2) return;
		const Hierarchy empty;
		auto it = module.classes.find(use.owner);
		auto* cls = it != module.classes.end() ? &it->second : nullptr;
		const auto& chain = cls ? hierarchy(module.app, module, *cls) : empty;
		if (use.kind == Use::Call && path.size() == 2 && (path[0] == "KBEngine" || path[0] == "Math"))
		{
			if (isInjected(module.app, use.path)) return report.skip(use, "injectedMember");
			if (module.updated(use.scopeId, path[0])) return report.skip(use, "dynamicUpdate");
			if (path[0] == "KBEngine") return moduleCall(module, chain, use, path[1]);
			return vectorCall(module, chain, use, path[1]);
		}
		if (path[0] == "@vector" || path[0] == "@new") return instance(module, chain, use, nullptr, path);
		if (path[0] != "@self") return;
		if (!cls || cls->redefined)
		{
			if (use.kind == Use::Call) report.skip(use, "dynamicMember");
			return;
		}
		// 显式覆盖端点统一由保留名规则处理，避免同一处再报只读属性错误。
		if (use.kind == Use::Write && path.size() == 2 && !chain.engine.empty() && reservedEndpointName(path[1]))
			return;
		Definition* def = nullptr;
		auto owners = hosts.find({module.app, cls});
		if (owners != hosts.end())
		{
			if (owners->second.size() == 1) def = *owners->second.begin();
			else return sharedMember(module, chain, use, owners->second, path);
		}
		instance(module, chain, use, def, path);
	}

public:
	explicit Checker(Project& p) : project(p), report(p.report) {}

	void run()
	{
		bindings.coverage(report);
		indexPackages(project);
		invalidateBindings();
		bindMethods();
		// 先收齐跨模块注入，再判断导入名称是否缺失。
		checkImports(project);
		for (auto& item : project.definitions)
			for (auto app : {"baseapp", "cellapp", "bots"})
				implementations(item.second, app);
		for (const auto& [path, module] : project.modules)
		{
			for (const auto& [name, cls] : module.classes)
			{
				if (cls.bases.empty()) continue;
				const auto& chain = hierarchy(module.app, module, cls);
				for (const auto& binding : cls.endpointBindings)
				{
					// 同名类的继承信息可能来自不同声明，只采信当前声明明确写出的引擎基类。
					if (cls.redefined ? !nativeBase(module.app, module, cls, binding.directEngine) :
						chain.engine.empty()) continue;
					const std::string label = binding.member ? "Member" : "Local name";
					report.add(1007, binding.at, label + " '" + binding.name +
						"' is reserved for an engine entity endpoint.", module.app);
				}
				for (auto* parent : chain.classes)
					if (parent != &cls) subclasses[parent].push_back(&chain);
			}
		}
		// 基类方法里的 self 也可能指向实体、玩家类或普通子类。只有全部候选签名相同才继续检查参数。
		for (auto& [path, module] : project.modules)
			for (auto& [name, cls] : module.classes)
			{
				auto derived = subclasses.find(&cls);
				if (derived == subclasses.end()) continue;
				const auto& own = hierarchy(module.app, module, cls);
				for (const auto& [member, fn] : own.methods)
				{
					if (own.replaced(member)) continue;
					if (std::any_of(derived->second.begin(), derived->second.end(),
						[&](const Hierarchy* child) { return !child->sameSignature(member, fn); }))
						cls.ambiguousOverrides.insert(member);
				}
			}
		analyzePython(project);
		for (auto& item : project.modules)
			for (auto& use : item.second.uses)
			{
				if (use.kind == Use::Injection) continue;
				for (auto& arg : use.args) bindSource(item.second, use, arg);
				for (auto& arg : use.keywordValues) bindSource(item.second, use, arg);
				check(item.second, use);
			}
	}
};
}

void checkScripts(Project& project)
{
	Checker(project).run();
}
}
