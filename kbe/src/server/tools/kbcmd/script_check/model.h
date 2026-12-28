#pragma once

#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace KBEngine::ScriptCheck
{
namespace fs = std::filesystem;

struct Location
{
	std::string file;
	int line = 0, column = 0, endLine = 0, endColumn = 0;
};

struct Diagnostic
{
	int code;
	Location at;
	std::string message, app;
	Location related;
	bool warning;
};

struct CoverageDetail
{
	Location at;
	std::string category, method, reason;
	bool partial;
	size_t argument;
};

struct Use;

struct Report
{
	fs::path assets, scripts;
	int status = 0;
	size_t files = 0, failed = 0, bytes = 0, checked = 0, partial = 0, skipped = 0;
	size_t pythonChecked = 0, pythonSkipped = 0;
	std::map<std::string, size_t> reasons;
	std::map<std::string, std::map<std::string, size_t>> bindings;
	std::vector<Diagnostic> diagnostics;
	std::vector<CoverageDetail> details;
	size_t omittedDetails = 0;

	void add(int code, Location at, std::string message, std::string app = {},
		Location related = {}, bool warning = false);
	void detail(const Location& at, const std::string& category, const std::string& method,
		const std::string& reason, bool partly = false, size_t argument = 0);
	void skip(const Use& use, const std::string& reason, const std::string& method = {}, bool partly = false);
	std::string relative(const fs::path& path) const;
	std::string read(const fs::path& path);
};

struct DataType
{
	std::string name;
	Location at;
	std::map<std::string, DataType> fields;
	bool custom = false;
};

struct Method
{
	// 只有解析出实际实现后，才能区分带 callerID 的暴露方法和普通暴露方法。
	enum class Caller { Absent, Required, Unknown };
	Location at;
	std::vector<DataType> args;
	bool exposed = false;
	Caller caller = Caller::Absent;
};

struct Property
{
	DataType type;
	std::string flags;
};

struct Definition
{
	std::string name;
	Location at;
	bool component = false, valid = true;
	std::set<std::string> required, disabled;
	std::map<std::string, std::map<std::string, Method>> methods;
	// 引擎按端注册属性。仅当可见端完全不重叠时，多个声明才能共用名称。
	std::multimap<std::string, Property> properties;
	std::map<std::string, std::string> components;
	std::set<std::string> owners;
};

// 路径用 @self、@new 和 @vector 区分实例、实体工厂结果和 Math 向量，避免与用户模块名冲突。
struct Value
{
	enum Kind { Unknown, Path, Integer, Real, String, Bytes, None, List, Tuple, Dict, Lambda, Argument, Result,
		Expression, Boolean };
	Kind kind = Unknown;
	std::string text;
	Location at;
	std::vector<Value> items;
	std::vector<std::string> keys;
	bool acceptsZero = false, acceptsOne = false;
	// 在宿主和继承关系确定后绑定，嵌套字典与数组中的值也使用调用者的声明。
	const DataType* declared = nullptr;
	const char* unknownReason = "dynamicValue";
	// 类型已知时仍要区分常量和运行时值，避免把一般字符串当成实体名或字典键。
	bool exact = true;
	// 类型探测只限制值校验，接收者路径仍可用于核对接口签名。
	bool typeGuarded = false;
	// try 内成功取出的接口可以通过别名调用，不能因此豁免对同名属性的再次读取。
	bool optionalMember = false;
	// hasattr 和 callable 返回布尔值，只有 getattr(..., None) 在缺失时返回 None。
	bool nullableProbe = false;
	// from 包 import 成员 绑定的是包属性。记录该成员在路径中的结束位置，后续取属性时仍可追溯。
	size_t importedEnd = 0;
	bool dynamicBinding() const
	{
		return kind == Result || (kind == Expression && text == "Index");
	}
	bool unresolved() const
	{
		return kind == Unknown || kind == Argument || kind == Result || kind == Expression;
	}
	// Python 字典的同名键以后一个值为准。
	std::map<std::string, size_t> keyIndices() const
	{
		std::map<std::string, size_t> result;
		for (size_t i = 0; i < keys.size(); ++i) result[keys[i]] = i;
		return result;
	}
};

struct Function
{
	Location at;
	int positional = 0, required = 0, positionalOnly = 0;
	bool variable = false, decorated = false, requiredKeyword = false;
	bool keywordRest = false;
	std::vector<std::string> parameters;
	std::set<std::string> defaults;
	// 只记录直接写入的成员名。空名表示写入范围不明，不保存新值或调用顺序。
	std::map<std::string, std::set<std::string>> writes;
	size_t scopeId = 0;

	bool accepts(int count) const
	{
		return !requiredKeyword && required <= count && (variable || positional >= count);
	}

	bool sameSignature(const Function& other) const
	{
		return !decorated && !other.decorated && parameters == other.parameters && positional == other.positional &&
			positionalOnly == other.positionalOnly && variable == other.variable &&
			keywordRest == other.keywordRest && defaults == other.defaults;
	}
};

// Python 创建类时自动包装这三个特殊方法。签名检查和方法体分析要遵循同一绑定规则。
enum class MethodBinding { Instance, Class, Static };

inline MethodBinding methodBinding(std::string_view name)
{
	if (name == "__new__") return MethodBinding::Static;
	if (name == "__init_subclass__" || name == "__class_getitem__") return MethodBinding::Class;
	return MethodBinding::Instance;
}

inline bool engineBase(std::string_view name)
{
	return name == "KBEngine.Entity" || name == "KBEngine.Proxy" ||
		name == "KBEngine.EntityComponent" || name == "KBEngine.Space";
}

struct Class
{
	struct MethodSource
	{
		std::string path;
		size_t importedEnd = 0;
	};

	struct EndpointBinding
	{
		Location at;
		std::string name;
		bool member;
		std::string directEngine;
	};

	Location at;
	std::vector<std::string> bases;
	// definitions 按声明的内部路径持有函数，methods 只保存当前类字典里的名称绑定。
	std::map<std::string, Function> definitions;
	std::map<std::string, const Function*> methods;
	std::map<std::string, MethodSource> methodSources;
	std::set<std::string> fields, assigned, subclassWrites, ambiguousOverrides;
	std::vector<EndpointBinding> endpointBindings;
	size_t scopeId = 0;
	bool topLevel = false, dynamic = false, dynamicWrites = false, redefined = false;

	const Function* method(const std::string& name) const
	{
		auto it = methods.find(name);
		return it == methods.end() ? nullptr : it->second;
	}
};

// 共享实现只有在每个宿主都给出相同声明时才能绑定 DEF 参数类型。
struct DefBinding
{
	const Method* method = nullptr;
	std::string app;
	size_t hosts = 0;
};
using DefMethods = std::map<const Function*, DefBinding>;

struct Use
{
	enum Kind { Call, Write, Injection };
	Kind kind;
	Location at;
	std::string owner, path;
	std::vector<Value> args;
	bool expanded = false;
	std::vector<std::string> keywords;
	std::vector<Value> keywordValues;
	const Function* caller = nullptr;
	// 嵌套函数和 lambda 没有可导出的签名，仍需与模块顶层隔离动态写入。
	size_t scopeId = 0;
	bool optionalMember = false;
	size_t importedEnd = 0;
};

struct Import
{
	Location at;
	std::string module, member;
};

inline bool reservedEndpointName(std::string_view name)
{
	return name == "base" || name == "cell" || name == "client" ||
		name == "allClients" || name == "otherClients";
}

struct Module
{
	std::string file, app;
	std::map<std::string, Class> classes;
	std::map<std::string, Function> functions;
	std::vector<Use> uses;
	std::vector<Import> directImports;
	std::set<std::string> packages;
	std::set<std::string> wildcardImports, names, globalWrites;
	std::map<std::string, Location> unresolved;
	std::map<std::string, std::string> aliases;
	// 未知键使当前作用域的模块契约失效；顶层改写也可能影响同文件中的函数。
	std::set<std::pair<size_t, std::string>> dynamicUpdates;
	bool updated(size_t scope, const std::string& name) const
	{
		return !dynamicUpdates.empty() && (dynamicUpdates.count({0, name}) || dynamicUpdates.count({scope, name}));
	}
	// 旧类仍可能被其他类继承，模块导出失效时不能直接删除类定义。
	std::set<std::string> hiddenClasses, uncertainClasses;
	bool failed = false, dynamic = false, bytecodeOnly = false;

	// 模块的 __getattr__ 也能提供 __all__，此时不能按名称前缀判断通配符导出。
	bool usesDefaultExports() const
	{
		return !failed && !dynamic && !names.count("__all__") && !names.count("__getattr__");
	}
};

struct Project
{
	Report report;
	std::map<std::string, DataType> types;
	std::map<std::string, Definition> definitions;
	std::map<fs::path, Module> modules;
	std::map<std::string, std::vector<fs::path>> searchPaths;
	std::set<std::string> enabledApps;
	std::set<std::string> runtimeModules;
};

void loadAssets(Project& project);
void analyzeScripts(Project& project, const fs::path& executable);
std::string foldedModulePath(const fs::path& path);
const Module* resolveModule(const Project& project, const std::string& app, const std::string& name,
	const Module* source = nullptr);
void checkImports(Project& project);
void indexPackages(Project& project);
const Function* resolveFunction(const Project& project, const Module& module, const std::string& path,
	size_t importedEnd = 0);
void analyzePython(Project& project);
void checkPythonCall(Report& report, const Module& module, const Use& use,
	const Function& function, const std::string& label, bool bound);
void checkScripts(Project& project);
}
