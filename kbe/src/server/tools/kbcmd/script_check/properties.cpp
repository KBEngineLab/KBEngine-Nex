#include "properties.h"

namespace KBEngine::ScriptCheck
{
bool visible(const std::string& app, const Property& property)
{
	const auto& flags = property.flags;
	const bool base = flags == "BASE" || flags == "BASE_AND_CLIENT";
	if (app == "baseapp") return base;
	if (app == "cellapp") return !base;
	return app == "bots" && flags != "BASE" && flags != "CELL_PUBLIC" && flags != "CELL_PRIVATE";
}

const Property* findProperty(const Definition& def, const std::string& app, const std::string& name)
{
	const Property* result = nullptr;
	auto [first, last] = def.properties.equal_range(name);
	for (; first != last; ++first)
	{
		if (!app.empty() && !visible(app, first->second)) continue;
		// 未指定端且有多个候选时，由调用方按创建路径决定是否能选定声明。
		if (result) return nullptr;
		result = &first->second;
	}
	return result;
}

namespace
{
class InitialProperties
{
	Project& project;
	const Module& module;
	Validation result;

	void unknown(const char* reason)
	{
		if (result.known) result = {false, {}, reason};
	}

	void fields(const Definition& def, const Value& data, const std::string& path,
		const std::string& app, const Value* overrides = nullptr)
	{
		if (!def.valid) return unknown("unknownTarget");
		if (data.kind != Value::Dict)
		{
			// 组件还可以直接接收组件对象，不能要求所有表达式都是字典。
			if (data.unresolved() || data.kind == Value::Path) return unknown("dynamicValue");
			project.report.add(3108, data.at, path + (def.component ?
				" expects a component instance or a dictionary." : " expects a dictionary."), module.app, def.at);
			return;
		}
		auto indices = data.keyIndices();
		auto replaced = overrides ? overrides->keyIndices() : std::map<std::string, size_t>{};
		for (const auto& [key, index] : indices)
		{
			const auto& value = data.items[index];
			const auto label = path + "." + key;
			if (!def.component && (key == "position" || key == "direction")) continue;
			if (!def.component && app.empty() && key == "cellData")
			{
				// createNamespace 先合并 cellData，再写入外层同名字段。组件字典按字段合并。
				fields(def, value, label, "cellapp", &data);
				continue;
			}
			const auto* replacement = replaced.count(key) ? &overrides->items[replaced.at(key)] : nullptr;
			if (auto component = def.components.find(key); component != def.components.end())
			{
				if (replacement && (replacement->kind != Value::Dict || value.kind != Value::Dict))
				{
					unknown("dynamicValue");
					continue;
				}
				fields(project.definitions.at(component->second), value, label, app, replacement);
				continue;
			}
			// createNamespace 优先给已有的 Base 属性赋值，只有没有同名属性时才覆盖 cellData。
			if (replacement && (def.component || !findProperty(def, "baseapp", key))) continue;
			const auto* property = app.empty() && !def.component ? findProperty(def, "baseapp", key) : nullptr;
			if (!property) property = findProperty(def, app, key);
			if (!property)
			{
				if (def.properties.count(key))
				{
					unknown(app.empty() ? "ambiguousProperty" : "unsynchronizedProperty");
					continue;
				}
				unknown("unknownInitialProperty");
				continue;
			}
			const auto& type = property->type;
			auto check = validateValue(project, type, value);
			if (!check.error.empty())
				project.report.add(3108, value.at, "Initial property " + label + ": " + check.error, module.app, type.at);
			if (!check.known) unknown(check.reason);
		}
	}

public:
	InitialProperties(Project& p, const Module& m) : project(p), module(m) {}

	Validation check(const Value& entity, const Value& data)
	{
		auto it = project.definitions.find(entity.text);
		if (entity.kind != Value::String || !entity.exact || it == project.definitions.end() || it->second.component)
			return {false, {}, "unknownTarget"};
		const auto& def = it->second;
		// Base 可同时初始化自身属性和 Cell 数据。显式禁用 Cell 的实体只检查 Base 属性。
		fields(def, data, def.name, module.app == "baseapp" && !def.disabled.count("cellapp") ? "" : module.app);
		return result;
	}
};
}

Validation validateCreation(Project& project, const Module& module, const Value& entity, const Value& data)
{
	return InitialProperties(project, module).check(entity, data);
}
}
