#include "api.h"
#include "pyscript/py_binding.h"

#include <algorithm>
#include <functional>
#include <initializer_list>
#include <stdexcept>

namespace KBEngine::ScriptCheck
{
namespace
{
// 只约束绑定层必定拒绝的实参。O、真值转换、缓冲区和掩码整数不能照搬 DEF 的类型规则。
template<size_t N>
Signature describe(const script::sig::Signature<N>& native)
{
	Signature result;
	result.required = native.required;
	result.names.assign(native.names.begin(), native.names.end() - 1);
	for (auto p = native.format; *p && *p != ':'; ++p)
	{
		if (*p == '|' || *p == '#') continue;
		const char* check = "ANY";
		if (*p == 'i') check = "INT32";
		if (*p == 'f') check = "FLOAT";
		if (*p == 's' && p[1] != '#') check = "STRING";
		if (*p == 'b') check = "UINT8";
		if (*p == 'I' || *p == 'K' || *p == 'H' || *p == 'n') check = "INDEX";
		result.checks.emplace_back(check);
	}
	return result;
}

// 只有原生实现进一步校验的参数才补充约束。按名称关联，避免签名调整顺序时检查错位。
void check(Signature& signature, const char* parameter, const char* type)
{
	const auto it = std::find(signature.names.begin(), signature.names.end(), parameter);
	if (it == signature.names.end())
		throw std::logic_error(std::string("Unknown parameter in script check binding: ") + parameter);
	signature.checks.at(it - signature.names.begin()) = type;
}
}

BoundCall Api::bind(const Use& use) const
{
	BoundCall result;
	for (const auto& sig : overloads)
	{
		std::vector<const Value*> slots(sig.names.size());
		if (use.args.size() > slots.size() && !sig.variadic) continue;
		for (size_t i = 0; i < std::min(slots.size(), use.args.size()); ++i) slots[i] = &use.args[i];
		bool rejected = false;
		for (size_t i = 0; i < use.keywords.size(); ++i)
		{
			const auto& key = use.keywords[i];
			auto it = std::find(sig.names.begin(), sig.names.end(), key);
			if (it == sig.names.end())
			{
				result.error = "does not accept keyword argument '" + key + "'.";
				rejected = true;
				break;
			}
			auto& slot = slots[it - sig.names.begin()];
			if (slot)
			{
				result.error = "got multiple values for argument '" + key + "'.";
				rejected = true;
				break;
			}
			slot = &use.keywordValues[i];
		}
		if (rejected) continue;
		const auto missing = std::find(slots.begin(), slots.begin() + sig.required, nullptr);
		if (missing != slots.begin() + sig.required)
		{
			if (!use.keywords.empty())
				result.error = "is missing required argument '" + sig.names[missing - slots.begin()] + "'.";
			continue;
		}
		// 后续新增相同形状的重载时，不能根据声明顺序选一个类型进行报错。
		if (result.signature) return {};
		result.signature = &sig;
		result.slots = std::move(slots);
	}
	if (result.signature) result.error.clear();
	else if (overloads.size() > 1) result.error = "does not match any registered overload.";
	else if (result.error.empty() && !overloads.empty())
	{
		const auto& sig = overloads.front();
		std::string count = std::to_string(sig.required);
		if (sig.variadic) count = "at least " + count;
		else if (sig.required != sig.names.size()) count += " to " + std::to_string(sig.names.size());
		result.error = "expects " + count + " argument(s), got " +
			std::to_string(use.args.size() + use.keywords.size()) + ".";
	}
	return result;
}

Bindings::Bindings()
{
	// 只复用原生参数签名。哪些接口在哪些端可用，由 kbcmd 独立维护。
#define KBE_SIGNATURE(ID, FORMAT, ...) auto ID = describe(script::sig::ID);
#include "pyscript/py_signatures.def"
#undef KBE_SIGNATURE
#include "bindings/checks.inl"

	using Apps = std::initializer_list<const char*>;
	using Overloads = std::initializer_list<std::reference_wrapper<const Signature>>;
	const Apps allApps = {"baseapp", "cellapp", "bots", "client", "dbmgr", "interfaces", "loginapp", "logger"};
	const Apps entityApps = {"baseapp", "cellapp", "bots", "client"};
	std::vector<const char*> apps;
	std::string owner;
	auto group = [&](const char* type, Apps targets) {
		owner = type;
		apps = targets;
	};
	auto inherits = [&](const char* base) {
		for (auto app : apps)
			if (!bases[app].emplace(owner, base).second)
				throw std::logic_error(std::string("Duplicate Python base: ") + app + "." + owner);
	};
	auto add = [&](const std::string& name, Api::Kind kind, Overloads signatures) {
		Api api{kind, {}};
		// 共享的向量签名按实际注册类型特化，不依赖诊断中显示的名称或调用别名。
		const auto& type = owner == "Math" ? name : owner;
		for (const Signature& sig : signatures)
		{
			auto& overload = api.overloads.emplace_back(sig);
			for (auto& check : overload.checks)
				if (check == "VECTOR_SELF") check = std::string("VECTOR") + type.back();
		}
		// 检查声明冲突时不能按清单顺序选一份签名去诊断业务脚本。
		for (auto app : apps)
			if (!table[app][owner].emplace(name, api).second)
				throw std::logic_error(std::string("Duplicate Python API: ") + app + "." + owner + "." + name);
	};
	auto method = [&](const char* name, Overloads signatures) { add(name, Api::Method, signatures); };
	auto readOnly = [&](const char* name) { add(name, Api::ReadOnly, {}); };
	auto writable = [&](const char* name) { add(name, Api::Writable, {}); };
	auto checkedCallback = [&](const char* name, size_t arity) {
		for (auto app : apps)
			if (!checkedCallbacks[app][owner].emplace(name, arity).second)
				throw std::logic_error(std::string("Duplicate Python callback: ") + app + "." + owner + "." + name);
	};

	// {empty} 表示确定无参；{} 表示只知道接口存在，不能校验参数。
	const Signature empty{};
#include "bindings/common.inl"
#include "bindings/baseapp.inl"
#include "bindings/cellapp.inl"
#include "bindings/bots.inl"
#include "bindings/client.inl"
#include "bindings/services.inl"
#include "bindings/math.inl"
}

const Api* Bindings::find(const std::string& app, const std::string& owner, const std::string& name) const
{
	if (app == "common")
	{
		const Api* match = nullptr;
		for (auto runtimeApp : {"baseapp", "cellapp", "bots", "interfaces", "loginapp", "logger", "dbmgr"})
		{
			const auto* candidate = find(runtimeApp, owner, name);
			if (!candidate || (match && !(*candidate == *match))) return nullptr;
			match = candidate;
		}
		return match;
	}
	auto group = table.find(app);
	if (group == table.end()) return nullptr;
	auto parents = bases.find(app);
	const auto* current = &owner;
	for (size_t depth = 0; depth <= group->second.size(); ++depth)
	{
		auto type = group->second.find(*current);
		if (type != group->second.end())
		{
			auto item = type->second.find(name);
			if (item != type->second.end()) return &item->second;
		}
		if (parents == bases.end()) break;
		auto parent = parents->second.find(*current);
		if (parent == parents->second.end()) break;
		current = &parent->second;
	}
	return nullptr;
}

bool Bindings::known(const std::string& app, const std::string& owner, const std::string& name) const
{
	// Proxy 只在 Base 端存在。跨端对照必须以当前端的继承链为准。
	const auto parents = bases.find(app);
	const auto* current = &owner;
	for (size_t depth = 0; depth <= table.size(); ++depth)
	{
		for (const auto& group : table)
			if (find(group.first, *current, name)) return true;
		if (parents == bases.end()) break;
		const auto parent = parents->second.find(*current);
		if (parent == parents->second.end()) break;
		current = &parent->second;
	}
	return false;
}

const Bindings::Callbacks& Bindings::callbacks(const std::string& app, const std::string& owner) const
{
	static const Callbacks empty;
	auto group = checkedCallbacks.find(app);
	if (group == checkedCallbacks.end()) return empty;
	auto type = group->second.find(owner);
	return type == group->second.end() ? empty : type->second;
}

void Bindings::coverage(Report& report) const
{
	for (const auto& [app, owners] : table)
		for (const auto& [owner, members] : owners)
			for (const auto& [name, api] : members)
			{
				auto& counts = report.bindings[app];
				++counts["members"];
				if (api.kind == Api::Method)
					++counts[api.overloads.empty() ? "unknownSignatures" : "knownSignatures"];
			}
}
}
