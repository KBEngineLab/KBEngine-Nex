#include "model.h"
#include "pyscript/kbe_python.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <string_view>
#include <tuple>

namespace KBEngine::ScriptCheck
{
namespace
{
struct Release
{
	void operator()(PyObject* object) const { Py_DECREF(object); }
};
using Ref = std::unique_ptr<PyObject, Release>;

Ref checked(PyObject* result)
{
	if (!result) throw std::runtime_error("Cannot read the CPython compilation result.");
	return Ref(result);
}

std::string text(PyObject* value)
{
	if (!value || value == Py_None) return {};
	auto str = checked(PyObject_Str(value));
	Py_ssize_t size = 0;
	const char* data = PyUnicode_AsUTF8AndSize(str.get(), &size);
	if (data) return std::string(data, size);
	// 孤立代理项无法写进 UTF-8 报告。用替换字符保留非 ASCII 特征，避免误判成空字符串。
	if (!PyErr_ExceptionMatches(PyExc_UnicodeEncodeError))
		throw std::runtime_error("Cannot encode a Python compiler field.");
	PyErr_Clear();
	auto bytes = checked(PyUnicode_AsEncodedString(str.get(), "utf-8", "surrogatepass"));
	auto decoded = checked(PyUnicode_FromEncodedObject(bytes.get(), "utf-8", "replace"));
	data = PyUnicode_AsUTF8AndSize(decoded.get(), &size);
	if (!data) throw std::runtime_error("Cannot encode a Python compiler field.");
	return std::string(data, size);
}

struct Node
{
	PyObject* obj;
	Node(PyObject* object = nullptr) : obj(Py_XNewRef(object)) {}
	Node(const Node& other) : Node(other.obj) {}
	Node& operator=(const Node&) = delete;
	~Node() { Py_XDECREF(obj); }

	std::string_view kind() const { return obj ? Py_TYPE(obj)->tp_name : ""; }
	bool present() const { return obj && obj != Py_None; }

	Node field(const char* key) const
	{
		if (!present()) return {};
		PyObject* value = nullptr;
		if (PyObject_GetOptionalAttrString(obj, key, &value) < 0)
			throw std::runtime_error("Cannot read a Python compiler field.");
		Ref owned(value);
		return {value};
	}

	std::string name(const char* key) const { return text(field(key).obj); }
	int number(const char* key) const
	{
		auto n = field(key);
		return n.present() && PyLong_Check(n.obj) ? static_cast<int>(PyLong_AsLong(n.obj)) : 0;
	}

	std::vector<Node> list(const char* key) const
	{
		std::vector<Node> result;
		auto value = field(key);
		if (value.present() && PyList_Check(value.obj))
			for (Py_ssize_t i = 0; i < PyList_GET_SIZE(value.obj); ++i)
				result.push_back({PyList_GET_ITEM(value.obj, i)});
		return result;
	}
};

using Scope = std::map<std::string, Value>;
using Wildcards = std::map<PyObject*, const Module*>;

struct ModuleImport
{
	Node node;
	bool conditional;
	std::string wildcard;
	const Module* source = nullptr;
};

std::optional<bool> compareIntegers(PyObject* left, std::string_view op, PyObject* right)
{
	if (!left || !right || !PyLong_Check(left) || !PyLong_Check(right)) return {};
	int code = op == "Lt" ? Py_LT : op == "LtE" ? Py_LE : op == "Gt" ? Py_GT :
		op == "GtE" ? Py_GE : op == "Eq" ? Py_EQ : op == "NotEq" ? Py_NE : -1;
	if (code < 0) return {};
	const auto result = PyObject_RichCompareBool(left, right, code);
	if (result < 0) throw std::runtime_error("Cannot compare integer constants.");
	return result != 0;
}

// 预扫描和正式遍历共用不依赖作用域的常量判断。
std::optional<bool> literalCondition(Node test)
{
	// compileFile 固定使用 optimize=0，__debug__ 在所有作用域中都是编译期常量。
	if (test.kind() == "Name" && test.name("id") == "__debug__") return true;
	if (test.kind() == "Constant") return PyObject_IsTrue(test.field("value").obj) != 0;
	if (test.kind() != "Compare") return {};
	auto ops = test.list("ops");
	if (ops.size() != 1) return {};
	auto left = test.field("left"), right = test.list("comparators").front();
	if (left.kind() != "Constant" || right.kind() != "Constant") return {};
	return compareIntegers(left.field("value").obj, ops.front().kind(), right.field("value").obj);
}

// 只判断与运行时取值无关的结果。正式遍历仍需访问短路前的操作数，保留调用和写入。
std::optional<bool> staticCondition(Node test, int depth = 0)
{
	if (depth > 192) return {};
	if (test.kind() == "UnaryOp" && test.field("op").kind() == "Not")
	{
		auto result = staticCondition(test.field("operand"), depth + 1);
		if (result) return !*result;
		return {};
	}
	if (test.kind() != "BoolOp") return literalCondition(test);
	const bool conjunction = test.field("op").kind() == "And";
	std::optional<bool> result = conjunction;
	for (auto item : test.list("values"))
	{
		// 前项未知时，后续的 and False 或 or True 仍能确定整个条件的真假。
		auto operand = staticCondition(item, depth + 1);
		if (!operand) result.reset();
		else if (*operand != conjunction) return operand;
	}
	return result;
}

// 模块中的控制语句不会创建新作用域。函数可能在后面的 import * 之后才被调用，
// 因此需要预先看到这些覆盖，但不能把条件导入当成一定存在的绑定。
void collectModuleImports(const std::vector<Node>& body, std::vector<ModuleImport>& imports, int depth = 0)
{
	if (depth > 192) throw std::length_error("Module import depth limit exceeded.");
	for (auto node : body)
	{
		auto kind = node.kind();
		// 断言失败只终止当前语句块，外层的异常处理和 finally 仍由各自的遍历收集。
		if (kind == "Assert" && staticCondition(node.field("test")) == false) break;
		if (kind == "ImportFrom" || kind == "Import")
		{
			auto names = node.list("names");
			if (kind == "ImportFrom" && names.size() == 1 && names.front().name("name") == "*")
				imports.push_back({node, depth != 0, std::string(node.number("level"), '.') + node.name("module")});
			else if (!depth) imports.push_back({node, false, {}});
			continue;
		}
		if (kind == "If" || kind == "While")
		{
			if (auto known = staticCondition(node.field("test")))
			{
				collectModuleImports(node.list(*known ? "body" : "orelse"), imports, depth + 1);
				continue;
			}
		}
		if (kind == "match_case" && staticCondition(node.field("guard")) == false) continue;
		if (kind != "If" && kind != "Try" && kind != "TryStar" && kind != "ExceptHandler" &&
			kind != "Match" && kind != "match_case" && kind != "For" && kind != "While" && kind != "With") continue;
		for (auto key : {"body", "handlers", "orelse", "finalbody", "cases"})
			collectModuleImports(node.list(key), imports, depth + 1);
	}
}

bool sameSource(const Value& left, const Value& right)
{
	if (left.kind != right.kind || left.text != right.text || left.typeGuarded != right.typeGuarded ||
		left.importedEnd != right.importedEnd || left.nullableProbe != right.nullableProbe) return false;
	// 未被分支改写的索引表达式仍可保留 DEF 声明。仅运算符相同不能证明来源相同。
	if (left.kind == Value::Expression || left.kind == Value::Result || left.kind == Value::Lambda)
		return left.at.line == right.at.line && left.at.column == right.at.column;
	return true;
}

// 只有所有可能到达的分支都保留同一来源，才能继续用它推断属性类型或函数参数。
void mergeScope(Scope& result, const Scope& other)
{
	for (auto& [name, value] : result)
	{
		auto it = other.find(name);
		if (it == other.end() || !sameSource(value, it->second)) value = {};
		else value.optionalMember |= it->second.optionalMember;
	}
	for (const auto& pair : other) result.try_emplace(pair.first);
}

// 仅对 AST 中已知的内置整数计算常量，按 Python 规则处理负数整除和余数，不调用业务对象。
Value foldInteger(const std::string& op, const Value& left, const Value& right, const Location& at)
{
	if (left.text.size() > 80 || right.text.size() > 80) return {};
	if ((op == "FloorDiv" || op == "Mod") && right.text == "0") return {};
	auto a = checked(PyLong_FromString(left.text.c_str(), nullptr, 10));
	auto b = checked(PyLong_FromString(right.text.c_str(), nullptr, 10));
	auto operation = op == "Add" ? PyNumber_Add : op == "Sub" ? PyNumber_Subtract :
		op == "Mult" ? PyNumber_Multiply : op == "FloorDiv" ? PyNumber_FloorDivide : PyNumber_Remainder;
	auto number = checked(operation(a.get(), b.get()));
	return {Value::Integer, text(number.get()), at};
}

Value foldConstant(const std::string& op, const Location& at, const Value& left, const Value& right = {})
{
	if (!left.exact || !right.exact) return {};
	if ((op == "USub" || op == "UAdd") && (left.kind == Value::Integer || left.kind == Value::Real))
	{
		Value result{left.kind, left.text, at};
		if (op == "USub" && result.kind == Value::Integer && result.text != "0")
			result.text = result.text.front() == '-' ? result.text.substr(1) : "-" + result.text;
		return result;
	}
	if (left.kind == Value::Integer && right.kind == Value::Integer &&
		(op == "Add" || op == "Sub" || op == "Mult" || op == "FloorDiv" || op == "Mod"))
		return foldInteger(op, left, right, at);
	if (op == "Add" && left.kind == Value::String && right.kind == Value::String &&
		left.text.size() + right.text.size() <= 4096)
		return {Value::String, left.text + right.text, at};
	return {};
}

bool smallExpression(const Value& value, unsigned& remaining)
{
	if (!remaining || value.kind == Value::List || value.kind == Value::Tuple || value.kind == Value::Dict)
		return false;
	--remaining;
	for (const auto& item : value.items)
		if (!smallExpression(item, remaining)) return false;
	return true;
}

Value expression(std::string op, Location at, Value left, Value right = {})
{
	// 连续的 x = x + x 会成倍复制来源。限制保存的表达式大小，也不追踪可变容器快照。
	unsigned remaining = 63;
	if (!smallExpression(left, remaining) || !smallExpression(right, remaining)) return {};
	Value result{Value::Expression, std::move(op), std::move(at)};
	result.items.push_back(std::move(left));
	if (right.kind != Value::Unknown) result.items.push_back(std::move(right));
	return result;
}

class Extractor
{
	struct Writes
	{
		std::multimap<int, std::string> lines;
		std::multimap<int, const Module*> wildcards;
		std::set<std::string> locals, changedCells, byNestedFunction, externalEndpoints;
	};

	struct NameRead
	{
		std::string name;
		Location at;
		bool local = false;
	};

	struct ModuleBinding
	{
		size_t stores = 0, imports = 0;
		std::string path;
	};
	using ModuleBindings = std::map<std::string, ModuleBinding>;

	struct ClassBody
	{
		struct MethodBody
		{
			Node node;
			Function* function;
			int depth;
			const char* receiver;
		};
		std::vector<MethodBody> methods;
		std::set<const Function*> wrapped;
		std::set<std::string> properties;
		std::string privatePrefix;
		std::string directEngine;

		// 单独调用 staticmethod(f) 不改变 f。未知包装器只有在 f = wrap(f) 时才影响原方法，
		// 避免把 other = helper(f) 这样的普通调用当作装饰器。
		void bindWrapper(const Class& cls, const Use& call, const std::string& name, const Scope& scope)
		{
			if (call.expanded || !call.keywords.empty() || call.args.size() != 1 ||
				call.args.front().kind != Value::Path) return;
			if (call.path != "$staticmethod" && call.path != "builtins.staticmethod" &&
				call.path != "$classmethod" && call.path != "builtins.classmethod")
			{
				auto target = scope.find(name);
				if (target == scope.end() || !sameSource(target->second, call.args.front())) return;
			}
			auto it = cls.definitions.find(call.args.front().text);
			if (it != cls.definitions.end()) wrapped.insert(&it->second);
		}
	};

	Module& module;
	Report& report;
	std::vector<std::string_view> lines;
	std::string owner;
	const Scope* enclosing = nullptr;
	ClassBody* classBody = nullptr;
	Function* caller = nullptr;
	size_t scopeId = 0, nextScopeId = 0;
	Scope engineImports;
	Wildcards pendingWildcards;
	std::set<std::string>* comprehensionWrites = nullptr;
	std::map<PyObject*, size_t> calls;
	std::set<std::string> possibleAliases;
	std::map<PyObject*, Value> reads;
	std::map<std::pair<int, int>, NameRead> unresolvedReads;
	std::map<std::pair<int, std::string>, Writes> codeWrites;
	Writes* currentWrites = nullptr;
	size_t visited = 0;

	int column(int line, int offset) const
	{
		if (line <= 0 || size_t(line) > lines.size()) return 0;
		auto prefix = lines[line - 1].substr(0, offset);
		return 1 + static_cast<int>(std::count_if(prefix.begin(), prefix.end(),
			[](unsigned char c) { return (c & 0xc0) != 0x80; }));
	}

	Location position(Node node) const
	{
		int line = node.number("lineno"), end = node.number("end_lineno");
		return {module.file, line, column(line, node.number("col_offset")),
			end, column(end, node.number("end_col_offset"))};
	}

	// 字节码仍可能保留常量短路后的读取。按源码的半开区间剔除，保留同行后续语句。
	void discardReads(Node first, Node last, bool optionalGlobal = false, bool optionalLocal = false)
	{
		if (unresolvedReads.empty()) return;
		// def/class 的起点不含装饰器，整条声明不可达时也要排除装饰器的求值。
		auto decorators = first.list("decorator_list");
		auto begin = position(decorators.empty() ? first : decorators.front()), end = position(last);
		if (std::tie(begin.line, begin.column) >= std::tie(end.endLine, end.endColumn)) return;
		auto it = unresolvedReads.lower_bound({begin.line, begin.column});
		auto stop = unresolvedReads.lower_bound({end.endLine, end.endColumn});
		if (!optionalGlobal && !optionalLocal)
		{
			unresolvedReads.erase(it, stop);
			return;
		}
		while (it != stop)
		{
			const auto& read = it->second;
			if (read.local ? optionalLocal : optionalGlobal)
			{
				report.detail(read.at, "python", read.name, "optionalName");
				it = unresolvedReads.erase(it);
			}
			else ++it;
		}
	}

	void discardReads(const std::vector<Node>& nodes, size_t start = 0)
	{
		if (start < nodes.size()) discardReads(nodes[start], nodes.back());
	}

	// CPython 已区分局部变量、闭包和全局读取。通过随包 dis 取得名称和源码位置，
	// 避免自行解释字节码编号，也不会把另一个函数的参数或类属性算成模块变量。
	std::set<std::string> collectNames(Node code, PyObject* instructions, ModuleBindings* top = nullptr)
	{
		static const std::set<std::string> implicit{"__file__", "__name__", "__package__", "__spec__",
			"__builtins__", "__loader__", "__cached__", "__annotations__", "__doc__"};
		std::set<std::string> local;
		auto& writes = codeWrites[{code.number("co_firstlineno"), code.name("co_name")}];
		// 局部绑定由编译器决定，与分支是否执行无关。闭包捕获的局部名可能只在 co_cellvars 中。
		for (auto key : {"co_varnames", "co_cellvars"})
		{
			auto names = code.field(key);
			for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(names.obj); ++i)
				writes.locals.insert(text(PyTuple_GET_ITEM(names.obj, i)));
		}
		std::set<std::string> freeNames, changed;
		auto freeVars = code.field("co_freevars");
		for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(freeVars.obj); ++i)
			freeNames.insert(text(PyTuple_GET_ITEM(freeVars.obj, i)));
		bool straight = true;
		auto* builtins = PyEval_GetBuiltins();
		auto iterator = checked(PyObject_CallOneArg(instructions, code.obj));
		while (auto* item = PyIter_Next(iterator.get()))
		{
			Ref owned(item);
			Node instruction{item};
			auto op = instruction.name("opname");
			// LOAD_FAST_CHECK 也用于可能未赋值的分支合流点，只诊断直线代码中的确定错误。
			if (op.find("JUMP") != std::string::npos || op == "FOR_ITER") straight = false;
			if (straight && op == "LOAD_FAST_CHECK")
			{
				auto name = instruction.name("argval");
				if (local.insert(name).second)
				{
					auto at = position(instruction.field("positions"));
					unresolvedReads.try_emplace({at.line, at.column}, NameRead{std::move(name), at, true});
				}
			}
			const bool fast = op.rfind("STORE_FAST", 0) == 0;
			const bool cell = op == "STORE_DEREF" || op == "DELETE_DEREF";
			if (fast || cell || op == "DELETE_FAST" || op == "STORE_NAME" || op == "DELETE_NAME" ||
				op == "STORE_GLOBAL" || op == "DELETE_GLOBAL")
			{
				auto line = instruction.field("positions").number("lineno");
				auto store = [&](const std::string& name) {
					if (straight && fast) local.insert(name);
					if (line) writes.lines.emplace(line, name);
					// global / nonlocal 只更新已有作用域，不在当前方法声明局部端点名。
					if ((op == "STORE_GLOBAL" || (cell && freeNames.count(name))) && reservedEndpointName(name))
						writes.externalEndpoints.insert(name);
					if (!cell) return;
					if (freeNames.count(name)) changed.insert(name);
					else writes.changedCells.insert(name);
				};
				auto names = instruction.field("argval");
				if (PyTuple_Check(names.obj))
				{
					// STORE_FAST_LOAD_FAST 只有第一个操作数是写入，不能连同读取的名称一起失效。
					store(text(PyTuple_GET_ITEM(names.obj, 0)));
					if (op == "STORE_FAST_STORE_FAST") store(text(PyTuple_GET_ITEM(names.obj, 1)));
				}
				else store(text(names.obj));
			}
			if ((top && op == "DELETE_NAME") || op == "DELETE_GLOBAL")
				module.globalWrites.insert(instruction.name("argval"));
			if (op == "STORE_NAME" || op == "STORE_GLOBAL")
			{
				auto name = instruction.name("argval");
				if (top) ++(*top)[name].stores;
				else if (op == "STORE_GLOBAL") module.globalWrites.insert(name);
				(top || op == "STORE_GLOBAL" ? module.names : local).insert(name);
				continue;
			}
			if (op != "LOAD_GLOBAL" && op != "LOAD_NAME") continue;
			auto name = instruction.name("argval");
			if (name == "exec" || name == "globals" || name == "locals") module.dynamic = true;
			if ((op == "LOAD_NAME" && local.count(name)) || implicit.count(name) ||
				module.names.count(name) || PyDict_GetItemString(builtins, name.c_str())) continue;
			auto at = position(instruction.field("positions"));
			if (!at.line) continue;
			// AST 还要排除受 NameError 保护的探测。保留每次读取，避免漏掉后续未保护的同名引用。
			unresolvedReads.try_emplace({at.line, at.column}, NameRead{std::move(name), at});
		}
		if (PyErr_Occurred()) throw std::runtime_error("Cannot read Python instructions.");
		auto constants = code.field("co_consts");
		for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(constants.obj); ++i)
		{
			Node child{PyTuple_GET_ITEM(constants.obj, i)};
			if (!PyCode_Check(child.obj) || child.name("co_name") == "__annotate__") continue;
			// nonlocal 可能跨越多层函数。只沿自由变量传递，遇到所属作用域就停止。
			for (const auto& name : collectNames(child, instructions))
			{
				writes.byNestedFunction.insert(name);
				if (freeNames.count(name)) changed.insert(name);
			}
		}
		return changed;
	}

	Writes* writesFor(Node node)
	{
		auto decorators = node.list("decorator_list");
		auto line = decorators.empty() ? node.number("lineno") : decorators.front().number("lineno");
		auto name = node.kind() == "Lambda" ? "<lambda>" : node.name("name");
		auto it = codeWrites.find({line, name});
		return it != codeWrites.end() ? &it->second : nullptr;
	}

	static bool mayExport(const Module* source, const std::string& name)
	{
		// 只有确认使用默认导出规则时才能排除下划线名称，__all__ 可以显式导出这些名称。
		return !name.empty() && name.front() != '@' &&
			(!source || (name.front() != '_' && source->names.count(name)));
	}

	static bool exportsEngine(const Module* source, const std::string& name)
	{
		if (!source || (name != "KBEngine" && name != "Math")) return false;
		auto it = source->aliases.find(name);
		return it != source->aliases.end() && it->second == name && !source->globalWrites.count(name);
	}

	bool pendingReplacement(const std::string& name, const Value& binding) const
	{
		for (const auto& [node, source] : pendingWildcards)
			if (mayExport(source, name) && (binding.text != name || !exportsEngine(source, name))) return true;
		return false;
	}

	enum class ImportMode { Apply, Preview, Conditional };

	// 来源不明时只撤销可能被覆盖的绑定。普通转导由模块解析器处理，
	// 只有确定的引擎模块才需要在提取表达式前恢复，否则会丢失向量、实体和属性字典的来源。
	void importWildcard(Scope& scope, const Module* source, ImportMode mode)
	{
		// 内置 property 没有显式导入记录。仅在可能被覆盖时阻止名称回退到内置装饰器。
		if (mayExport(source, "property")) scope["property"] = {};
		// 通配符也可能先于首次显式导入。保留未知绑定，防止函数提前使用后面的引擎接口。
		if (&scope != &engineImports)
			for (const auto& [name, binding] : engineImports)
				if (mayExport(source, name)) scope.try_emplace(name);
		for (auto& [name, binding] : scope)
		{
			if (!mayExport(source, name)) continue;
			binding = {};
			// IMPORT_STAR 不为每个名字生成 STORE，跨模块调用也不能再引用被覆盖的函数。
			if (mode == ImportMode::Apply && module.functions.count(name)) module.globalWrites.insert(name);
		}
		if (!source || module.dynamic || mode == ImportMode::Conditional) return;
		for (const std::string name : {"KBEngine", "Math"})
		{
			if (!exportsEngine(source, name)) continue;
			// 模块中还有显式绑定时，函数执行时未必仍指向当前转导。后续显式引擎导入可重新确认。
			const bool competing = module.globalWrites.count(name) || (module.names.count(name) && !scope.count(name));
			scope[name] = mode == ImportMode::Preview && competing ? Value{} : Value{Value::Path, name};
		}
	}

	// 函数体可能出现在模块导入之前。只预收集无条件的稳定导入，模块初始化仍按源码顺序求值。
	void collectEngineImports(const std::vector<ModuleImport>& imports, Writes& writes, ModuleBindings& bindings)
	{
		for (const auto& entry : imports)
		{
			const auto& node = entry.node;
			if (!entry.wildcard.empty())
			{
				pendingWildcards.emplace(node.obj, entry.source);
				// import * 不生成逐名 STORE。即使已遍历过导入，异常和循环出口仍需按范围撤销绑定。
				writes.wildcards.emplace(node.number("lineno"), entry.source);
				importWildcard(engineImports, entry.source, entry.conditional ? ImportMode::Conditional : ImportMode::Preview);
				continue;
			}
			const bool from = node.kind() == "ImportFrom";
			if (node.number("level")) continue;
			for (auto item : node.list("names"))
			{
				auto name = item.name("name");
				auto source = from ? node.name("module") : name;
				if (source != "KBEngine" && source != "Math") continue;
				auto alias = item.name("asname");
				if (alias.empty()) alias = name;
				auto path = from ? source + "." + name : source;
				auto& binding = bindings[alias];
				if (binding.path.empty()) binding.path = path;
				if (binding.path == path) ++binding.imports;
				if (!module.globalWrites.count(alias)) engineImports[alias] = {Value::Path, std::move(path)};
			}
		}
		// 仅当所有写入都是相同的无条件引擎导入时，重复 STORE 才不会改变函数读取到的接口。
		// 删除和嵌套作用域的 global 写入已单独记录，不能被重复导入抵消。
		for (const auto& [name, binding] : bindings)
		{
			if (binding.stores <= 1 || binding.stores == binding.imports) continue;
			module.globalWrites.insert(name);
			engineImports.erase(name);
		}
	}

	void invalidateCaptures(Scope& scope, bool nested) const
	{
		// 预收集的导入和已有绑定都可能被函数定义之后的 import * 替换。
		if (!nested) scope.insert(engineImports.begin(), engineImports.end());
		// 函数和生成器何时执行并不确定。跨作用域仅保留稳定的接口引用，不捕获标量快照。
		for (auto& [name, binding] : scope)
		{
			const bool changed = nested && currentWrites ?
				currentWrites->changedCells.count(name) || currentWrites->byNestedFunction.count(name) :
				module.globalWrites.count(name);
			if (changed || binding.kind != Value::Path)
			{
				binding = {};
				continue;
			}
			if (nested) continue;
			// 函数可能在后续 import * 前后被调用，不能沿用会被替换的旧签名。
			auto it = engineImports.find(name);
			if ((it != engineImports.end() && it->second.kind == Value::Unknown) || pendingReplacement(name, binding))
				binding = {};
		}
	}

	// 异常可发生在任意两次写入之间，即使语句块首尾的值相同也不能沿用。只排除当前代码对象的写入。
	void invalidateWrites(Scope& scope, const std::vector<Node>& body, int first = 0)
	{
		if (!currentWrites || body.empty()) return;
		if (!first) first = body.front().number("lineno");
		const int last = body.back().number("end_lineno");
		const auto& writes = currentWrites->lines;
		for (auto it = writes.lower_bound(first); it != writes.end() && it->first <= last; ++it)
			scope[it->second] = {};
		const auto& wildcards = currentWrites->wildcards;
		for (auto it = wildcards.lower_bound(first); it != wildcards.end() && it->first <= last; ++it)
			importWildcard(scope, it->second, ImportMode::Conditional);
	}

	// 只标识属性字典的所有者，用于使可能被改写的签名失效。
	static Value attributeDictionary(const Value& owner, const Location& at)
	{
		if (owner.kind == Value::Argument) return {Value::Path, "@dict.@arg." + owner.text, at};
		if (owner.kind == Value::Path && (owner.text == "@self" || owner.text == "@subclass" ||
			owner.text.find_first_of("@$") != 0))
			return {Value::Path, "@dict." + owner.text, at};
		return {};
	}

	static bool declarationSource(const Value& v)
	{
		return v.kind == Value::Argument || (v.kind == Value::Path && v.text.rfind("@self.", 0) == 0);
	}

	Value value(Node node, const Scope& scope, int depth = 0) const
	{
		if (!node.present() || depth >= 32) return {};
		const auto kind = node.kind();
		if (kind == "Name")
		{
			auto it = reads.find(node.obj);
			if (it != reads.end()) return it->second;
		}
		Value result;
		result.at = position(node);
		if (kind == "Name")
		{
			auto id = privateName(node.name("id"));
			if (currentWrites && currentWrites->byNestedFunction.count(id)) return result;
			auto it = scope.find(id);
			if (it != scope.end())
			{
				result = it->second;
				result.at = position(node);
			}
			else if (id == "getattr" && !module.names.count(id))
				result = {Value::Path, id, result.at};
			else result = {Value::Path, "$" + id, result.at};
		}
		else if (kind == "NamedExpr")
			return value(node.field("value"), scope, depth + 1);
		else if (kind == "IfExp")
		{
			auto test = node.field("test");
			if (test.kind() == "Constant")
				return value(node.field(PyObject_IsTrue(test.field("value").obj) ? "body" : "orelse"), scope, depth + 1);
		}
		else if (kind == "Attribute")
		{
			auto parent = value(node.field("value"), scope, depth + 1);
			auto name = privateName(node.name("attr"));
			if (name == "__dict__")
				result = attributeDictionary(parent, result.at);
			else if (parent.kind == Value::Result)
				result.kind = Value::Result;
			else if (parent.kind == Value::Path)
			{
				result = {Value::Path, parent.text + "." + name, result.at};
				result.importedEnd = parent.importedEnd;
				result.optionalMember = parent.optionalMember;
			}
		}
		else if (kind == "Constant")
		{
			auto constant = node.field("value");
			auto* object = constant.obj;
			if (object == Py_None) result.kind = Value::None;
			else if (PyLong_Check(object))
			{
				result.kind = Value::Integer;
				result.text = PyBool_Check(object) ? (object == Py_True ? "1" : "0") : text(object);
			}
			else if (PyFloat_Check(object)) result.kind = Value::Real;
			else if (PyUnicode_Check(object)) result = {Value::String, text(object), result.at};
			else if (PyBytes_Check(object))
				result = {Value::Bytes, std::to_string(PyBytes_GET_SIZE(object)), result.at};
		}
		else if (kind == "UnaryOp")
		{
			auto op = node.field("op").kind();
			auto arg = value(node.field("operand"), scope, depth + 1);
			if (op == "Not") return {Value::Boolean, {}, result.at};
			if (op == "USub" || op == "UAdd")
			{
				auto folded = foldConstant(std::string(op), result.at, arg);
				if (folded.kind != Value::Unknown) return folded;
				return expression(std::string(op), result.at, std::move(arg));
			}
		}
		else if (kind == "BinOp")
		{
			auto op = std::string(node.field("op").kind());
			if (op != "Add" && op != "Sub" && op != "Mult" && op != "Div" && op != "FloorDiv" && op != "Mod")
				return result;
			auto left = value(node.field("left"), scope, depth + 1);
			auto right = value(node.field("right"), scope, depth + 1);
			auto folded = foldConstant(op, result.at, left, right);
			if (folded.kind != Value::Unknown) return folded;
			return expression(op, result.at, std::move(left), std::move(right));
		}
		else if (kind == "Compare")
		{
			auto ops = node.list("ops");
			if (ops.size() != 1) return result;
			auto op = ops.front().kind();
			if (op == "Is" || op == "IsNot" || op == "In" || op == "NotIn")
				return {Value::Boolean, {}, result.at};
			return expression(op == "Eq" || op == "NotEq" ? "Equal" : "Order", result.at,
				value(node.field("left"), scope, depth + 1),
				value(node.list("comparators").front(), scope, depth + 1));
		}
		else if (kind == "Subscript" && node.field("ctx").kind() == "Load")
		{
			auto index = node.field("slice");
			if (index.kind() != "Slice")
				return expression("Index", result.at, value(node.field("value"), scope, depth + 1),
					value(index, scope, depth + 1));
		}
		else if (kind == "List" || kind == "Tuple" || kind == "Dict")
		{
			result.kind = kind == "List" ? Value::List : kind == "Tuple" ? Value::Tuple : Value::Dict;
			for (auto key : node.list("keys"))
			{
				auto keyValue = value(key, scope, depth + 1);
				if (keyValue.kind != Value::String) return {};
				result.keys.push_back(std::move(keyValue.text));
			}
			for (auto element : node.list(kind == "Dict" ? "values" : "elts"))
			{
				if (element.kind() == "Starred") return {};
				result.items.push_back(value(element, scope, depth + 1));
			}
		}
		else if (kind == "Call")
		{
			result.kind = Value::Result;
			auto it = calls.find(node.obj);
			if (it == calls.end()) return result;
			const auto& call = module.uses[it->second];
			const auto& target = call.path;
			if ((target == "$vars" || target == "builtins.vars") && call.args.size() == 1 &&
				!call.expanded && call.keywords.empty())
				result = attributeDictionary(call.args.front(), result.at);
			else if (target == "Math.Vector2" || target == "Math.Vector3" || target == "Math.Vector4")
				result = {Value::Path, "@vector." + target.substr(5), result.at};
			else if (!call.expanded && (target == "KBEngine.createEntityLocally" || target == "KBEngine.createEntity"))
			{
				const auto key = std::find(call.keywords.begin(), call.keywords.end(), "entityType");
				const Value* type = call.args.empty() ? nullptr : &call.args.front();
				if (key != call.keywords.end())
					type = type ? nullptr : &call.keywordValues[key - call.keywords.begin()];
				if (type && type->kind == Value::String && type->exact && type->text.find('.') == std::string::npos)
					result = {Value::Path, "@new." + target.substr(9) + "." + type->text, result.at};
			}
			else if (!call.expanded && call.keywords.empty() && call.args.size() >= 2 &&
				call.args[0].kind == Value::Path &&
				call.args[1].kind == Value::String &&
				(((target == "$hasattr" || target == "builtins.hasattr") && call.args.size() == 2) ||
				 ((target == "getattr" || target == "builtins.getattr") && call.args.size() == 3 &&
					call.args[2].kind == Value::None)))
			{
				result.text = call.args[0].text + "." + call.args[1].text;
				result.nullableProbe = call.args.size() == 3;
			}
			else if ((target == "$callable" || target == "builtins.callable") &&
				!call.expanded && call.keywords.empty() && call.args.size() == 1 && call.args.front().nullableProbe)
				result.text = call.args.front().text;
		}
		else if (kind == "Lambda")
		{
			auto sig = signature(node);
			result.kind = Value::Lambda;
			result.acceptsZero = sig.accepts(0);
			result.acceptsOne = sig.accepts(1);
		}
		if (result.kind == Value::Path)
		{
			// 探测的可能是链式调用的接收者，例如 hasattr(self.client, "panel")。
			auto guard = scope.find("@has." + result.text);
			if (guard != scope.end() && guard->second.kind == Value::Boolean) result.optionalMember = true;
		}
		if (declarationSource(result))
		{
			auto guard = scope.find("@type." + result.text);
			if (guard != scope.end() && guard->second.kind == Value::Boolean) result.typeGuarded = true;
		}
		return result;
	}

	// CPython 按定义处最内层的类名改写标识符和属性名。调用关键字和字符串不参与改写。
	std::string privateName(std::string name) const
	{
		if (!classBody || name.rfind("__", 0) != 0 || name.compare(name.size() - 2, 2, "__") == 0 ||
			name.find('.') != std::string::npos)
			return name;
		return classBody->privatePrefix + name;
	}

	Function signature(Node node) const
	{
		auto args = node.field("args");
		Function result{position(node)};
		for (auto key : {"posonlyargs", "args", "kwonlyargs"})
			for (auto arg : args.list(key)) result.parameters.push_back(privateName(arg.name("arg")));
		result.positionalOnly = static_cast<int>(args.list("posonlyargs").size());
		result.positional = result.positionalOnly + static_cast<int>(args.list("args").size());
		auto defaults = args.list("defaults");
		result.required = result.positional - static_cast<int>(defaults.size());
		result.variable = args.field("vararg").present();
		result.keywordRest = args.field("kwarg").present();
		result.decorated = !node.list("decorator_list").empty();
		size_t index = result.required;
		while (index < size_t(result.positional))
			result.defaults.insert(result.parameters[index++]);
		for (auto item : args.list("kw_defaults"))
		{
			if (!item.present()) result.requiredKeyword = true;
			else result.defaults.insert(result.parameters[index]);
			++index;
		}
		return result;
	}

	Function& defineMethod(Node node, const std::string& name, Scope& scope, bool direct)
	{
		auto& cls = module.classes.at(owner);
		// 类字典覆盖或删除同名方法时，旧别名和已记录的调用仍指向原声明。
		// 每次声明都分配独立的内部路径，不能用可变的成员名查回函数。
		auto path = "@method." + std::to_string(cls.definitions.size());
		auto& fn = cls.definitions.emplace(path, signature(node)).first->second;
		cls.methods[name] = &fn;
		scope[name] = {Value::Path, std::move(path)};
		if (direct)
		{
			cls.fields.erase(name);
			cls.methodSources.erase(name);
		}
		else cls.methodSources[name] = {};
		return fn;
	}

	bool propertyDecorator(Node decorator, const Scope& scope) const
	{
		auto path = value(decorator, scope);
		if (path.kind != Value::Path) return false;
		if (path.text == "builtins.property") return true;
		// 类体立即求值装饰器，模块后续同名赋值不会替换已创建的描述符。
		// 局部类的创建时机不确定，删除类内同名属性后也可能回退到外层绑定。
		if (path.text == "$property")
			return !module.dynamic && !module.globalWrites.count("property") && !scope.count("property") &&
				!enclosing->count("property") && (!scopeId || !module.names.count("property"));
		if (decorator.kind() != "Attribute") return false;
		auto accessor = decorator.name("attr");
		if (accessor != "getter" && accessor != "setter" && accessor != "deleter") return false;
		// 只信任本类中已确认的描述符，不能仅凭 setter 等同名属性推断实例身份。
		auto base = value(decorator.field("value"), scope);
		return base.kind == Value::Path && classBody->properties.count(base.text);
	}

	// 函数和直接绑定到类的 lambda 都遵守描述符规则。延后分析函数体，才能看到后续的包装操作。
	void queueMethod(Node node, Node target, const std::string& name, Scope& scope, int depth, bool direct)
	{
		auto decorators = node.list("decorator_list");
		// @status.setter 读取的是新声明覆盖 status 之前的描述符。
		const bool property = decorators.size() == 1 && propertyDecorator(decorators.front(), scope);
		endpointBinding(target, name, true);
		auto& fn = defineMethod(node, name, scope, direct);
		if (property) classBody->properties.insert(scope.at(name).text);
		const char* receiver = nullptr;
		if (fn.positional > 0 && (decorators.empty() || property))
		{
			if (name == "__init_subclass__") receiver = "@subclass";
			else if (methodBinding(name) == MethodBinding::Instance) receiver = "@self";
		}
		classBody->methods.push_back({node, &fn, depth, receiver});
	}

	Class* memberClass(bool inFunction)
	{
		return classBody && !inFunction ? &module.classes.at(owner) : nullptr;
	}

	static void dynamicMember(Class& cls, const std::string& name)
	{
		// 类字典里的同名绑定可能已被覆盖，旧别名仍要能找到原函数。
		cls.fields.insert(name);
		cls.methodSources[name] = {};
	}

	void bind(Node target, const Value& source, Scope& scope, int depth, bool inFunction,
		Class* members = nullptr, Node rhs = {})
	{
		if (depth > 192) throw std::length_error("AST depth limit exceeded in " + module.file);
		if (target.kind() == "Name")
		{
			const auto name = privateName(target.name("id"));
			endpointBinding(target, name, !inFunction);
			if (members) dynamicMember(*members, name);
			if (classBody && !inFunction && rhs.kind() == "Call")
			{
				auto it = calls.find(rhs.obj);
				if (it != calls.end()) classBody->bindWrapper(module.classes.at(owner), module.uses[it->second], name, scope);
			}
			// 可变容器不能作为常量保存在作用域中。
			auto& bound = scope[name];
			bound = source.kind >= Value::List && source.kind <= Value::Dict ? Value{} : source;
		}
		else if (target.kind() == "Attribute")
		{
			walk(target.field("value"), scope, depth + 1, inFunction);
			auto parent = value(target.field("value"), scope);
			const auto name = privateName(target.name("attr"));
			Value path{Value::Path, (parent.kind == Value::Path ? parent.text : "@other") + "." + name,
				position(target)};
			if (parent.kind == Value::Argument || parent.text == "@self" || parent.text == "@subclass")
				recordMutation(parent, name, path.at);
			if (parent.kind == Value::Path && parent.text == "@self") endpointBinding(target, name, true);
			module.uses.push_back({Use::Write, path.at, owner, path.text, {source}});
			module.uses.back().caller = caller;
			module.uses.back().scopeId = scopeId;
		}
		else if (target.kind() == "Subscript")
			walk(target, scope, depth, inFunction);
		else if (target.kind() == "Starred")
			// 星号目标接收新的列表。只失效旧绑定，不推测解包后的元素。
			bind(target.field("value"), {}, scope, depth + 1, inFunction, members);
		else
		{
			// 右侧在写入任何目标前已求值。只按等长字面量绑定类成员，交换方法时保留原声明。
			auto targets = target.list("elts");
			const bool paired = members && (source.kind == Value::Tuple || source.kind == Value::List) &&
				targets.size() == source.items.size() &&
				std::none_of(targets.begin(), targets.end(), [](const Node& item) { return item.kind() == "Starred"; });
			auto items = paired ? rhs.list("elts") : std::vector<Node>{};
			const Value unknown;
			for (size_t i = 0; i < targets.size(); ++i)
				bind(targets[i], paired ? source.items[i] : unknown, scope, depth + 1, inFunction, members,
					i < items.size() ? items[i] : Node{});
		}
	}

	void endpointBinding(const Node& node, const std::string& name, bool member)
	{
		if (!classBody || !reservedEndpointName(name)) return;
		// global / nonlocal 不影响 self 的属性，推导式的迭代变量也有自己的作用域。
		if (currentWrites && currentWrites->externalEndpoints.count(name) && node.kind() != "Attribute" &&
			(!comprehensionWrites || comprehensionWrites->count(name))) return;
		module.classes.at(owner).endpointBindings.push_back({position(node), name, member, classBody->directEngine});
	}

	void bindIteration(Node node, Scope& scope, const Scope& source, bool asynchronous, int depth, bool inFunction)
	{
		auto target = node.field("target");
		// 只保留 ARRAY 的元素声明，不展开 range 或猜测某一轮迭代的值。
		Value element;
		if (!asynchronous && target.kind() == "Name")
			element = expression("Iterate", position(target), value(node.field("iter"), source));
		bind(target, element, scope, depth + 1, inFunction, memberClass(inFunction));
	}

	// 生成器的元素表达式仍能引用 DEF 形参，但这些写入不会在调用外层函数时发生。
	Function* mutationOwner() const
	{
		return caller && caller->scopeId == scopeId ? caller : nullptr;
	}

	void recordMutation(const Value& target, const std::string& name, const Location& at)
	{
		auto* fn = mutationOwner();
		if (target.kind == Value::Argument)
		{
			if (fn) fn->writes[target.text].insert(name);
			return;
		}
		if (target.kind != Value::Path) return;
		auto path = target.text;
		if (path.rfind("@dict.", 0) == 0) path.erase(0, 6);
		if (path.rfind("@arg.", 0) == 0)
		{
			if (fn) fn->writes[path.substr(5)].insert(name);
		}
		else if (path == "@subclass" && !owner.empty())
			module.classes.at(owner).subclassWrites.insert(name);
		else if (path == "@self" && !owner.empty())
		{
			auto& cls = module.classes.at(owner);
			if (name.empty()) cls.dynamicWrites = true;
			else cls.assigned.insert(name);
		}
		else if ((path == "KBEngine" || path == "Math") && name.empty())
		{
			module.dynamicUpdates.emplace(scopeId, path);
			if (fn) fn->writes["@module"].insert(path);
		}
		else if (!path.empty() && path.front() != '@')
		{
			module.uses.push_back({Use::Injection, at, owner, path, {{Value::String, name}}});
			module.uses.back().scopeId = scopeId;
		}
	}

	void recordUpdate(const Value& target, const Value& data, const Location& at)
	{
		// 仅直接字典字面量提供确定的键。映射、解包及间接写入一律放弃旧绑定。
		if (data.kind != Value::Dict) return recordMutation(target, {}, at);
		for (const auto& key : data.keys) recordMutation(target, key, at);
	}

	struct Branches
	{
		// 空作用域仍可执行，只有缺失的分支才表示条件一定不成立。
		std::optional<Scope> yes, no;

		Scope joined()
		{
			if (!yes) return std::move(*no);
			if (no) mergeScope(*yes, *no);
			return std::move(*yes);
		}
	};

	const Use* typeProbe(Node test, bool compared = false) const
	{
		auto it = calls.find(test.obj);
		if (it == calls.end()) return nullptr;
		const auto& call = module.uses[it->second];
		if (call.expanded || !call.keywords.empty()) return nullptr;
		if (call.args.size() == 2 && (call.path == "$isinstance" || call.path == "builtins.isinstance"))
			return &call;
		if (compared && call.args.size() == 1 && (call.path == "$type" || call.path == "builtins.type"))
			return &call;
		return nullptr;
	}

	bool incompatibleLiteral(const Value& arg, const Value& type) const
	{
		// 只排除与内置字面量直接矛盾的 isinstance，不把守卫条件变成新的类型声明。
		if (module.names.count("isinstance") || module.dynamic || !module.wildcardImports.empty()) return false;
		if (type.kind != Value::Path || type.text.empty() || type.text.front() != '$' ||
			module.names.count(type.text.substr(1)) || !arg.exact ||
			arg.kind < Value::Integer || arg.kind > Value::None) return false;
		return (type.text == "$int" && arg.kind != Value::Integer) ||
			(type.text == "$str" && arg.kind != Value::String) ||
			(type.text == "$bytes" && arg.kind != Value::Bytes) ||
			(type.text == "$float" && arg.kind != Value::Real);
	}

	// 链式比较的中间项只求值一次。确定为假时后续项不会执行，未知时合并可能短路的写入。
	std::optional<bool> walkComparison(Node test, Scope& scope, int depth, bool inFunction)
	{
		std::optional<Scope> continued;
		auto integer = [&](Node node) -> Ref {
			auto& path = continued ? *continued : scope;
			walk(node, path, depth + 1, inFunction);
			if (continued) mergeScope(scope, path);
			auto n = value(node, path);
			if (n.kind != Value::Integer || !n.exact || n.text.size() > 80) return {};
			return checked(PyLong_FromString(n.text.c_str(), nullptr, 10));
		};
		auto left = integer(test.field("left"));
		auto ops = test.list("ops"), values = test.list("comparators");
		for (size_t i = 0; i < ops.size(); ++i)
		{
			auto right = integer(values[i]);
			if (auto result = compareIntegers(left.get(), ops[i].kind(), right.get()))
			{
				if (!*result)
				{
					discardReads(values, i + 1);
					return false;
				}
			}
			else
			{
				if (i + 1 == ops.size()) return {};
				if (!continued) continued = scope;
			}
			left = std::move(right);
		}
		if (continued) return {};
		return true;
	}

	// 按实际求值顺序访问每个条件一次。and 只有真路径继续，or 只有假路径继续。
	// 短路退出的路径单独合并，避免把某一项成立时的限制泄漏到另一分支。
	Branches condition(Node test, Scope scope, int depth, bool inFunction)
	{
		if (depth > 192) throw std::length_error("AST depth limit exceeded in " + module.file);
		if (auto known = literalCondition(test))
		{
			if (*known) return {std::move(scope), std::nullopt};
			return {std::nullopt, std::move(scope)};
		}
		if (test.kind() == "UnaryOp" && test.field("op").kind() == "Not")
		{
			auto branches = condition(test.field("operand"), std::move(scope), depth + 1, inFunction);
			branches.yes.swap(branches.no);
			return branches;
		}
		if (test.kind() != "BoolOp")
		{
			std::optional<bool> known;
			if (test.kind() == "Compare") known = walkComparison(test, scope, depth, inFunction);
			else walk(test, scope, depth, inFunction);
			const auto* probe = typeProbe(test);
			if (probe && incompatibleLiteral(probe->args.front(), probe->args.back()))
				return {std::nullopt, std::move(scope)};
			// 比较形式的类型探测只撤销相关声明，不根据比较结果推断实际运行时类型。
			if (test.kind() == "Compare" && test.list("ops").size() == 1)
			{
				probe = typeProbe(test.field("left"), true);
				if (!probe) probe = typeProbe(test.list("comparators").front(), true);
			}
			if (probe && declarationSource(probe->args.front()))
			{
				// 两个分支都可能依赖实际类型，合流后不同标记自然失效。
				auto key = "@type." + probe->args.front().text;
				Scope no = scope;
				scope[key] = {Value::Boolean, "yes"};
				no[key] = {Value::Boolean, "no"};
				return {std::move(scope), std::move(no)};
			}
			auto source = value(test, scope);
			if (source.kind == Value::Integer && source.exact) known = source.text != "0";
			// 只接受明确导入的标准库标记，业务代码中同名的开关不作推断。
			if (source.kind == Value::Path && source.text == "typing.TYPE_CHECKING") known = false;
			if (known)
			{
				if (*known) return {std::move(scope), std::nullopt};
				return {std::nullopt, std::move(scope)};
			}
			Scope no = scope;
			// 接口存在性探测只保护对应名称，不据此推断任何业务参数的值或类型。
			bool positive = true;
			if (test.kind() == "Compare" && test.list("ops").size() == 1)
			{
				auto a = test.field("left"), b = test.list("comparators").front();
				const bool reverse = a.kind() == "Constant";
				const auto& left = reverse ? b : a;
				const auto& right = reverse ? a : b;
				auto op = test.list("ops").front().kind();
				auto literal = right.field("value");
				if (right.kind() == "Constant" && (literal.obj == Py_None || PyBool_Check(literal.obj)) &&
					(op == "Eq" || op == "Is" || op == "NotEq" || op == "IsNot"))
				{
					source = value(left, scope);
					const bool equal = op == "Eq" || op == "Is";
					// hasattr / callable 始终返回布尔值。与 None 比较只能判定可达性，不能证明接口存在。
					if (source.kind == Value::Result && !source.text.empty() &&
						!source.nullableProbe && literal.obj == Py_None)
					{
						if (equal) return {std::nullopt, std::move(no)};
						return {std::move(scope), std::nullopt};
					}
					positive = equal != (source.nullableProbe ? literal.obj == Py_None : literal.obj == Py_False);
				}
			}
			if (source.kind == Value::Result && !source.text.empty())
				(positive ? scope : no)["@has." + source.text] = {Value::Boolean};
			return {std::move(scope), std::move(no)};
		}
		const bool conjunction = test.field("op").kind() == "And";
		Branches result;
		auto& continued = conjunction ? result.yes : result.no;
		auto& stopped = conjunction ? result.no : result.yes;
		continued = std::move(scope);
		auto values = test.list("values");
		for (size_t i = 0; i < values.size(); ++i)
		{
			auto next = condition(values[i], std::move(*continued), depth + 1, inFunction);
			if (!conjunction) next.yes.swap(next.no);
			if (!stopped) stopped = std::move(next.no);
			else if (next.no) mergeScope(*stopped, *next.no);
			continued = std::move(next.yes);
			if (!continued)
			{
				discardReads(values, i + 1);
				break;
			}
		}
		return result;
	}

	// 只从内置模块取得异常类，借用 CPython 的继承关系，不加载业务模块或实例化异常。
	PyObject* builtinException(const Value& type) const
	{
		if (type.kind != Value::Path || type.text.empty()) return nullptr;
		const char* name = type.text.c_str();
		if (type.text.rfind("builtins.", 0) == 0) name += 9;
		else if (*name == '$' && !module.names.count(name + 1)) ++name;
		else return nullptr;
		auto* cls = PyDict_GetItemString(PyEval_GetBuiltins(), name);
		return cls && PyExceptionClass_Check(cls) ? cls : nullptr;
	}

	bool matchesException(const Value& item, PyObject* error) const
	{
		auto* cls = builtinException(item);
		return !cls || PyErr_GivenExceptionMatches(error, cls);
	}

	bool hasFallback(const std::vector<Node>& handlers, const Scope& scope, PyObject* error) const
	{
		for (const auto& handler : handlers)
		{
			auto type = value(handler.field("type"), scope);
			auto matches = [&](const Value& item) { return matchesException(item, error); };
			if (type.kind == Value::Tuple ? !std::any_of(type.items.begin(), type.items.end(), matches) :
				!matches(type)) continue;
			// 只认直接重抛；不推测条件、嵌套异常及业务函数会走哪条退出路径。
			return handler.list("body").front().kind() != "Raise";
		}
		return false;
	}

	template<typename Handles>
	void optionalLookups(const std::vector<Node>& body, Scope& normal, size_t firstUse, Handles handles)
	{
		if (body.empty()) return;
		// 仅撤销受保护范围内的名称诊断。回退分支、else、finally 和后续语句仍独立检查。
		const bool global = handles(PyExc_NameError);
		const bool local = handles(PyExc_UnboundLocalError);
		if (global || local) discardReads(body.front(), body.back(), global, local);
		if (!handles(PyExc_AttributeError)) return;
		// 可选接口只放弃可用端判断，已知签名的实参仍需校验。
		for (size_t i = firstUse; i < module.uses.size(); ++i)
			module.uses[i].optionalMember = true;
		const int first = body.front().number("lineno"), last = body.back().number("end_lineno");
		for (auto& [name, binding] : normal)
		{
			if (binding.kind == Value::Path && binding.at.line >= first && binding.at.line <= last)
				binding.optionalMember = true;
		}
	}

	bool statements(const std::vector<Node>& body, Scope& scope, int depth, bool inFunction,
		Class* directClass = nullptr)
	{
		for (size_t i = 0; i < body.size(); ++i)
		{
			const auto& child = body[i];
			bool terminates = false;
			walk(child, scope, depth, inFunction, &terminates, directClass);
			auto statement = child.kind();
			// 赋值表达式只影响当前语句的求值顺序，跨语句只需保留作用域中的最终绑定。
			reads.clear();
			if (terminates || statement == "Return" || statement == "Raise" ||
				statement == "Break" || statement == "Continue")
			{
				// 字节码可能保留常量比较后的读取，名称检查应与已跳过的 API 调用保持一致。
				discardReads(body, i + 1);
				return false;
			}
		}
		return true;
	}

	void functionBody(Node node, const Scope& scope, int depth, bool inFunction, Function* fn, const char* receiver)
	{
		auto* previous = caller;
		caller = fn;
		// 类属性不会自动成为方法的闭包变量，默认值和装饰器已按定义处的作用域求值。
		Scope local = !owner.empty() && !inFunction && enclosing ? *enclosing : scope;
		invalidateCaptures(local, inFunction);
		auto* outerWrites = comprehensionWrites;
		auto* outerCode = currentWrites;
		currentWrites = writesFor(node);
		if (currentWrites)
			for (const auto& name : currentWrites->locals) local[name] = {};
		comprehensionWrites = nullptr;
		auto args = node.field("args");
		size_t parameter = 0;
		for (auto key : {"posonlyargs", "args", "kwonlyargs"})
			for (auto arg : args.list(key))
			{
				auto name = privateName(arg.name("arg"));
				endpointBinding(arg, name, false);
				local[name] = receiver ? Value{Value::Path, receiver} :
					caller ? Value{Value::Argument, caller->parameters[parameter]} : Value{};
				++parameter;
				receiver = nullptr;
			}
		for (std::string_view key : {"vararg", "kwarg"})
		{
			auto arg = args.field(key.data());
			if (!arg.present()) continue;
			auto name = privateName(arg.name("arg"));
			endpointBinding(arg, name, false);
			local[name] = caller && key == "kwarg" ? Value{Value::Argument, name} : Value{};
		}
		const auto outerScope = scopeId;
		scopeId = ++nextScopeId;
		if (caller) caller->scopeId = scopeId;
		if (node.kind() == "Lambda") walk(node.field("body"), local, depth + 1, true);
		else statements(node.list("body"), local, depth + 1, true);
		comprehensionWrites = outerWrites;
		currentWrites = outerCode;
		scopeId = outerScope;
		caller = previous;
	}

	void walk(Node node, Scope& scope, int depth = 0, bool inFunction = false, bool* terminates = nullptr,
		Class* directClass = nullptr)
	{
		if (!node.present()) return;
		if (++visited > 1000000 || depth > 192)
			throw std::length_error("AST size or depth limit exceeded in " + module.file);
		const auto kind = node.kind();
		auto visit = [&](Node child) { walk(child, scope, depth + 1, inFunction); };
		auto visitDefaults = [&](Node function) {
			auto args = function.field("args");
			for (const char* key : {"defaults", "kw_defaults"})
				for (auto child : args.list(key)) visit(child);
		};
		if (kind == "Module")
		{
			statements(node.list("body"), scope, depth + 1, false);
			return;
		}
		// 只有类体直接执行的删除能确定移除绑定。嵌套类和解包目标都会增加 AST 深度，
		// 因此只沿删除目标传递所属类，不将这个标记传入不确定分支或属性表达式。
		if (directClass && (kind == "Delete" || kind == "Tuple" || kind == "List"))
		{
			for (auto target : node.list(kind == "Delete" ? "targets" : "elts"))
				walk(target, scope, depth + 1, false, nullptr, directClass);
			return;
		}
		if (kind == "Name")
		{
			if (node.field("ctx").kind() == "Del")
			{
				const auto name = privateName(node.name("id"));
				scope.erase(name);
				if (directClass)
				{
					directClass->methods.erase(name);
					directClass->fields.erase(name);
					directClass->methodSources.erase(name);
				}
				else if (!owner.empty() && !inFunction) module.classes.at(owner).methodSources[name] = {};
				return;
			}
			// 后面的 := 可能覆盖前面已读取的名称。按 AST 节点保存本语句内的原始读取值。
			if (node.field("ctx").kind() == "Load") reads.emplace(node.obj, value(node, scope));
			return;
		}
		if (kind == "Global" || kind == "Nonlocal")
		{
			for (auto item : node.list("names"))
			{
				const auto name = privateName(text(item.obj));
				// 生成器中 := 的 STORE 位于单独的代码对象里，应以外层显式声明为准。
				if (currentWrites && reservedEndpointName(name)) currentWrites->externalEndpoints.insert(name);
				if (kind == "Nonlocal") continue;
				// 显式声明的全局变量不会捕获外层函数的同名局部变量。
				auto it = engineImports.find(name);
				if (it == engineImports.end()) scope[name] = {Value::Path, "$" + name};
				else scope[name] = pendingReplacement(name, it->second) ? Value{} : it->second;
			}
			return;
		}
		if (kind == "Import" || kind == "ImportFrom")
		{
			auto prefix = std::string(node.number("level"), '.') + privateName(node.name("module"));
			for (auto item : node.list("names"))
			{
				auto name = item.name("name"), alias = item.name("asname");
				// 可选依赖常放在 try、条件分支或函数中。只对无条件顶层导入作依赖诊断。
				if (depth == 1)
					module.directImports.push_back({position(item), prefix.empty() ? name : prefix,
						prefix.empty() ? "" : name});
				if (name == "*")
				{
					module.wildcardImports.insert(prefix);
					auto it = pendingWildcards.find(node.obj);
					importWildcard(scope, it == pendingWildcards.end() ? nullptr : it->second, ImportMode::Apply);
					if (it != pendingWildcards.end()) pendingWildcards.erase(it);
					continue;
				}
				if (alias.empty()) alias = name.substr(0, name.find('.'));
				// IMPORT_FROM 和 STORE 各自改写私有名称，as 别名不改变被导入的成员。
				if (kind == "ImportFrom") name = prefix + (node.name("module").empty() ? "" : ".") + privateName(name);
				else if (item.name("asname").empty() && name.find('.') != std::string::npos) name = alias;
				else name = privateName(std::move(name));
				alias = privateName(std::move(alias));
				endpointBinding(item, alias, !inFunction);
				scope[alias] = {Value::Path, name};
				if (kind == "ImportFrom" && prefix != "KBEngine" && prefix != "Math")
					scope[alias].importedEnd = name.size();
				if (!inFunction && owner.empty()) possibleAliases.insert(alias);
				if (!owner.empty() && !inFunction) module.classes.at(owner).fields.insert(alias);
			}
			return;
		}
		if (kind == "ClassDef")
		{
			// 装饰器、基类和元类参数均在外层求值，里面的 API 调用属于当前调用者。
			for (auto decorator : node.list("decorator_list")) visit(decorator);
			auto bases = node.list("bases");
			for (auto base : bases) visit(base);
			for (auto keyword : node.list("keywords")) visit(keyword.field("value"));
			auto previous = owner;
			auto* outer = enclosing;
			// 嵌套类的基类表达式仍在外层类体中求值，内层类体却不会捕获外层类的属性。
			if (previous.empty() || inFunction || !outer) enclosing = &scope;
			// 模块导出的类、嵌套类和函数内的局部类可以同名。只有模块级类参与同名 DEF 查找。
			const auto className = node.name("name");
			auto name = privateName(className);
			endpointBinding(node, name, !inFunction);
			owner = inFunction ? "<local:" + std::to_string(node.number("lineno")) + ">." + name :
				previous.empty() ? name : previous + "." + name;
			auto& cls = module.classes[owner];
			cls.topLevel = depth == 1;
			cls.scopeId = scopeId;
			cls.redefined = cls.at.line != 0;
			cls.dynamic = cls.redefined || !node.list("decorator_list").empty() || !node.list("keywords").empty();
			cls.at = position(node);
			ClassBody body;
			// 嵌套类自身的私有前缀取原始类名，与它在外层类字典中的绑定名无关。
			const auto start = className.find_first_not_of('_');
			if (start != std::string::npos) body.privatePrefix = "_" + className.substr(start);
			for (auto base : bases)
			{
				auto path = value(base, scope).text;
				if (engineBase(path)) body.directEngine = path;
				// class A(A) 在新类绑定前读取旧类。旧类的基类已被记录，不能再连回当前类。
				if (!cls.redefined || path != "$" + owner) cls.bases.push_back(std::move(path));
			}
			scope[name] = {Value::Path, "$" + owner};
			Scope local = *enclosing;
			auto* outerCode = currentWrites;
			currentWrites = writesFor(node);
			auto* outerBody = classBody;
			classBody = &body;
			statements(node.list("body"), local, depth + 1, false, &cls);
			// f = staticmethod(f) 在声明之后才改变接收者。按原函数区分同名声明和别名，
			// 待类体绑定完成再遍历方法体，避免先记录错误的实体写入和 RPC。
			for (const auto& method : body.methods)
				functionBody(method.node, local, method.depth, false, method.function,
					body.wrapped.count(method.function) ? nullptr : method.receiver);
			classBody = outerBody;
			currentWrites = outerCode;
			// 导入的函数和基类方法可能来自尚未扫描的文件，等所有文件解析完再绑定。
			for (const auto& name : cls.fields)
			{
				auto binding = local.find(name);
				if (binding == local.end()) continue;
				const auto& member = binding->second;
				if (member.kind == Value::Path || member.kind == Value::Lambda)
					cls.methodSources[name] = {member.text, member.importedEnd};
				// 工厂和映射选出的实现可能是可绑定的函数，其他 DEF 方法仍按原有规则检查。
				else if (member.dynamicBinding())
					cls.methodSources[name] = {};
			}
			owner = previous;
			enclosing = outer;
			// 嵌套类会覆盖外层类的同名方法，调用时不能再按原实例方法补 self。
			if (auto* parent = memberClass(inFunction)) dynamicMember(*parent, name);
			return;
		}
		if (kind == "FunctionDef" || kind == "AsyncFunctionDef" || kind == "Lambda")
		{
			for (auto child : node.list("decorator_list")) visit(child);
			visitDefaults(node);
			if (classBody && !inFunction && kind != "Lambda")
			{
				queueMethod(node, node, privateName(node.name("name")), scope, depth, directClass != nullptr);
				return;
			}
			Function* fn = nullptr;
			if (!inFunction && kind != "Lambda")
			{
				auto name = privateName(node.name("name"));
				auto [it, added] = module.functions.emplace(name, signature(node));
				// 同一名称有多份候选定义时，不把第一份的参数规则套在其他实现上。
				if (!added) it->second.decorated = true;
				else fn = &it->second;
				scope[name] = {Value::Path, "$" + name};
			}
			else if (kind != "Lambda")
			{
				auto name = privateName(node.name("name"));
				endpointBinding(node, name, false);
				scope[name] = {};
			}
			functionBody(node, scope, depth, inFunction, fn, nullptr);
			return;
		}
		if (kind == "With" || kind == "AsyncWith")
		{
			auto items = node.list("items");
			for (auto item : items) visit(item);
			auto body = node.list("body");
			const auto firstUse = module.uses.size();
			const bool reachable = statements(body, scope, depth + 1, inFunction);
			for (auto item : items)
			{
				auto it = calls.find(item.field("context_expr").obj);
				if (it == calls.end()) continue;
				const auto& call = module.uses[it->second];
				if (call.path != "contextlib.suppress") continue;
				optionalLookups(body, scope, firstUse, [&](PyObject* error) {
					return call.expanded || std::any_of(call.args.begin(), call.args.end(),
						[&](const Value& arg) { return matchesException(arg, error); });
				});
			}
			// 单个上下文直接返回字面量时，块内没有可能被 __exit__ 抑制的求值异常。
			if (!reachable && terminates && items.size() == 1 && !items.front().field("optional_vars").present() &&
				body.size() == 1 && body.front().kind() == "Return" &&
				(!body.front().field("value").present() || body.front().field("value").kind() == "Constant"))
				*terminates = true;
			// __exit__ 可以抑制异常，后续语句也可能从块中途继续。
			invalidateWrites(scope, body);
			return;
		}
		if (kind == "withitem")
		{
			// as 绑定的是上下文管理器的返回值，不能继续使用同名的 DEF 形参。
			visit(node.field("context_expr"));
			auto target = node.field("optional_vars");
			if (target.present()) bind(target, {}, scope, depth + 1, inFunction, memberClass(inFunction));
			return;
		}
		if (kind == "ListComp" || kind == "SetComp" || kind == "DictComp" || kind == "GeneratorExp")
		{
			// 迭代变量属于推导式，赋值表达式却会改写最近的外层函数或模块。
			auto* outerWrites = comprehensionWrites;
			std::set<std::string> writes;
			comprehensionWrites = &writes;
			// 类体中的推导式仅最外层迭代源读取类命名空间，其余部分从类外查找自由名称。
			const bool inClass = !owner.empty() && !inFunction && enclosing;
			Scope local = inClass ? *enclosing : scope;
			const auto outerScope = scopeId;
			// 内层推导式和 lambda 要捕获当前迭代变量，只有进入第一层时才跳过类作用域。
			auto inner = [&](Node child) { walk(child, local, depth + 1, inFunction || inClass); };
			bool first = true;
			bool reachable = true;
			for (auto generator : node.list("generators"))
			{
				auto filters = generator.list("ifs");
				if (!reachable)
				{
					discardReads(generator.field("target"), generator.field("iter"));
					discardReads(filters);
					continue;
				}
				auto& source = first ? scope : local;
				walk(generator.field("iter"), source, depth + 1, inFunction || (inClass && !first));
				// 生成器创建时只求值最外层迭代表达式。其余表达式在迭代时才读取闭包。
				if (first && kind == "GeneratorExp")
				{
					invalidateCaptures(local, inFunction);
					scopeId = ++nextScopeId;
				}
				const bool asynchronous = generator.number("is_async") != 0;
				bindIteration(generator, local, source, asynchronous, depth, inFunction || inClass);
				first = false;
				for (size_t i = 0; i < filters.size(); ++i)
				{
					auto branches = condition(filters[i], std::move(local), depth + 1, inFunction || inClass);
					reachable = branches.yes.has_value();
					if (!reachable)
					{
						discardReads(filters, i + 1);
						break;
					}
					local = std::move(*branches.yes);
				}
			}
			// 结果表达式位于源码最前面，不能把仍需执行的第一个迭代源一起排除。
			for (auto key : {"elt", "key", "value"})
			{
				auto item = node.field(key);
				if (reachable) inner(item);
				else if (item.present()) discardReads(item, item);
			}
			// 空序列和延迟求值的生成器都可能不执行赋值，不能假定新值或旧值仍然有效。
			comprehensionWrites = outerWrites;
			scopeId = outerScope;
			for (const auto& name : writes) scope[name] = {};
			if (outerWrites) outerWrites->insert(writes.begin(), writes.end());
			return;
		}
		if (kind == "TypeAlias")
		{
			// type 立即绑定别名，右侧类型表达式延迟求值。
			bind(node.field("name"), {}, scope, depth + 1, inFunction, memberClass(inFunction));
			return;
		}
		if (kind == "Assign" || kind == "AnnAssign" || kind == "NamedExpr" || kind == "AugAssign")
		{
			auto rhs = node.field("value");
			auto targets = kind == "Assign" ? node.list("targets") : std::vector<Node>{node.field("target")};
			if (kind == "AnnAssign" && !rhs.present())
			{
				// 纯注解只求值属性所属对象或下标表达式，不触发 STORE，也不改变已有别名。
				auto target = targets.front();
				if (inFunction && target.kind() == "Name") endpointBinding(target, target.name("id"), false);
				visit(target.field("value"));
				visit(target.field("slice"));
				return;
			}
			const bool augmentedTarget = kind == "AugAssign" && targets.front().kind() != "Name";
			// 增强赋值先确定目标对象，右侧可能重新绑定该对象的名称。
			if (augmentedTarget) bind(targets.front(), {}, scope, depth + 1, inFunction);
			if (directClass && kind != "AugAssign" && targets.size() == 1 &&
				targets.front().kind() == "Name" && rhs.kind() == "Lambda")
			{
				visitDefaults(rhs);
				queueMethod(rhs, targets.front(), privateName(targets.front().name("id")), scope, depth + 1, true);
				return;
			}
			visit(rhs);
			Value source = kind == "AugAssign" ? Value{} : value(rhs, scope);
			if (kind == "AugAssign" && node.field("op").kind() == "BitOr")
			{
				auto target = value(targets.front(), scope);
				if (target.kind == Value::Path && target.text.rfind("@dict.", 0) == 0)
				{
					recordUpdate(target, value(rhs, scope), position(node));
					source = target;
				}
			}
			if (augmentedTarget) return;
			auto assign = [&](Node target) {
				if (target.kind() == "Name")
				{
					const auto name = privateName(target.name("id"));
					if (kind == "NamedExpr" && comprehensionWrites) comprehensionWrites->insert(name);
					auto possibleClass = [](const Value& v) { return v.kind == Value::Path || v.dynamicBinding(); };
					if (!inFunction && owner.empty() && (possibleClass(source) ||
						(rhs.kind() == "IfExp" && (possibleClass(value(rhs.field("body"), scope)) ||
							possibleClass(value(rhs.field("orelse"), scope))))))
						possibleAliases.insert(name);
					if (depth == 1 && rhs.kind() == "Lambda")
					{
						// 模块级 lambda 也能通过别名成为实例方法。保留完整签名及回调检查所需的信息。
						module.functions.emplace(name, signature(rhs));
						source.text = "$" + name;
					}
					if (classBody && !inFunction)
					{
						auto& cls = module.classes.at(owner);
						if (rhs.kind() == "Lambda" && directClass)
						{
							// 多目标赋值可能混合不同绑定方式，只保留各名称的签名。
							endpointBinding(target, name, true);
							defineMethod(rhs, name, scope, true);
							return;
						}
						cls.fields.insert(name);
						// 候选方法经分支合流后可能只剩一个未知名称，转赋别名时仍须保留不确定性。
						auto alias = rhs.kind() == "Name" ? privateName(rhs.name("id")) : std::string{};
						const bool uncertainAlias = source.kind == Value::Unknown && !alias.empty() &&
							(cls.methodSources.count(alias) || possibleAliases.count(alias));
						if (directClass) cls.methodSources.erase(name);
						// 分支合并会丢失不同函数的来源。保留可能绑定方法的成员，纯常量分支仍诊断缺失实现。
						if (uncertainAlias || (!directClass && (possibleClass(source) || source.kind == Value::Lambda)))
							cls.methodSources[name] = {};
						if (rhs.kind() == "IfExp" && source.kind == Value::Unknown &&
							(rhs.field("body").kind() != "Constant" || rhs.field("orelse").kind() != "Constant"))
							cls.methodSources[name] = {};
					}
				}
				if (!owner.empty() && !inFunction && (target.kind() == "Tuple" || target.kind() == "List"))
				{
					const Value unknown;
					bind(target, directClass ? source : unknown, scope, depth + 1, false, &module.classes.at(owner), rhs);
				}
				else bind(target, source, scope, depth + 1, inFunction, nullptr, rhs);
			};
			for (auto target : targets) assign(target);
			return;
		}
		if (kind == "Dict")
		{
			// AST 将键和值分开保存，执行时却是按键值对交替求值。
			auto keys = node.list("keys"), values = node.list("values");
			for (size_t i = 0; i < keys.size(); ++i)
			{
				visit(keys[i]);
				visit(values[i]);
			}
			return;
		}
		if (kind == "BoolOp")
		{
			scope = condition(node, std::move(scope), depth, inFunction).joined();
			return;
		}
		if (kind == "Compare")
		{
			walkComparison(node, scope, depth, inFunction);
			return;
		}
		if (kind == "Assert")
		{
			// 消息只在断言失败时求值，其中的赋值不会传到断言成功的后续语句。
			auto branches = condition(node.field("test"), std::move(scope), depth + 1, inFunction);
			auto message = node.field("msg");
			if (message.present())
			{
				if (branches.no) walk(message, *branches.no, depth + 1, inFunction);
				else discardReads(message, message);
			}
			if (!branches.yes && terminates) *terminates = true;
			scope = std::move(branches.yes ? *branches.yes : *branches.no);
			return;
		}
		if (kind == "If" || kind == "IfExp")
		{
			auto branches = condition(node.field("test"), std::move(scope), depth + 1, inFunction);
			// 进入分支前就必须确定唯一可达路径，不能因另一条路径在执行中终止而认定定义无条件生效。
			auto* branchClass = branches.yes && branches.no ? nullptr : directClass;
			auto branch = [&](const char* key, std::optional<Scope>& path) {
				if (!path)
				{
					if (kind == "IfExp") discardReads(node.field(key), node.field(key));
					else discardReads(node.list(key));
					return;
				}
				if (kind == "IfExp") walk(node.field(key), *path, depth + 1, inFunction);
				else if (!statements(node.list(key), *path, depth + 1, inFunction, branchClass)) path.reset();
			};
			branch("body", branches.yes);
			branch("orelse", branches.no);
			if (branches.yes || branches.no) scope = branches.joined();
			else if (terminates) *terminates = true;
			return;
		}
		if (kind == "While" || kind == "For" || kind == "AsyncFor")
		{
			visit(node.field("iter"));
			auto body = node.list("body");
			auto otherwiseBody = node.list("orelse");
			auto known = kind == "While" ? staticCondition(node.field("test")) : std::nullopt;
			if (known == false)
			{
				// 首次判断必定失败，仍需保留条件本身的副作用，循环体则没有机会改写绑定。
				scope = condition(node.field("test"), std::move(scope), depth + 1, inFunction).joined();
				discardReads(body);
				if (!statements(otherwiseBody, scope, depth + 1, inFunction, directClass) && terminates)
					*terminates = true;
				return;
			}
			// 循环可以不执行，也可以在任意位置退出。循环内改写的名字不能沿用上一轮或入口的值。
			Scope local = scope;
			invalidateWrites(local, body, node.number("lineno"));
			if (kind == "While")
			{
				auto branches = condition(node.field("test"), std::move(local), depth + 1, inFunction);
				if (branches.yes) statements(body, *branches.yes, depth + 1, inFunction);
				else discardReads(body);
			}
			else
			{
				bindIteration(node, local, scope, kind == "AsyncFor", depth, inFunction);
				statements(body, local, depth + 1, inFunction);
			}
			invalidateWrites(scope, body, node.number("lineno"));
			// 只有每次判断都恒真时才能排除 else，首轮为真不足以证明后续迭代不会正常结束。
			if (known == true)
			{
				discardReads(otherwiseBody);
				return;
			}
			Scope otherwise = scope;
			statements(otherwiseBody, otherwise, depth + 1, inFunction);
			mergeScope(scope, otherwise);
			return;
		}
		if (kind == "Try" || kind == "TryStar")
		{
			Scope normal = scope;
			auto body = node.list("body"), otherwise = node.list("orelse"), handlers = node.list("handlers");
			auto finalBody = node.list("finalbody");
			const auto firstUse = module.uses.size();
			bool reachable = statements(body, normal, depth + 1, inFunction);
			// 调用在遍历 try 体时才登记。处理异常类型仍使用进入 try 前的作用域。
			if (!handlers.empty())
				optionalLookups(body, normal, firstUse, [&](PyObject* error) { return hasFallback(handlers, scope, error); });
			invalidateWrites(scope, body);
			if (reachable) reachable = statements(otherwise, normal, depth + 1, inFunction);
			else discardReads(otherwise);
			for (auto handler : handlers)
			{
				Scope branch = scope;
				walk(handler.field("type"), branch, depth + 1, inFunction);
				auto name = privateName(handler.name("name"));
				if (!name.empty())
				{
					// except ... as 会在退出时删除捕获名，可能使同名方法回退到基类。
					branch[name] = {};
					endpointBinding(handler, name, !inFunction);
					if (auto* cls = memberClass(inFunction)) dynamicMember(*cls, name);
				}
				if (!statements(handler.list("body"), branch, depth + 2, inFunction)) continue;
				if (!name.empty()) branch[name] = {};
				if (reachable) mergeScope(normal, branch);
				else normal = std::move(branch);
				reachable = true;
			}
			if (!finalBody.empty())
			{
				// finally 也会在异常退出时执行，不能沿用正常路径独有的绑定。
				invalidateWrites(scope, otherwise);
				invalidateWrites(scope, handlers);
				mergeScope(normal, scope);
				if (!statements(finalBody, normal, depth + 1, inFunction)) reachable = false;
			}
			scope = std::move(normal);
			if (!reachable && terminates) *terminates = true;
			return;
		}
		if (kind == "Match")
		{
			auto subject = node.field("subject");
			visit(subject);
			auto source = value(subject, scope);
			// 遍历所有分支检查接口，捕获变量没有声明类型。守卫里的赋值可能影响后续分支。
			for (auto item : node.list("cases"))
			{
				Scope branch = scope;
				auto pattern = item.field("pattern");
				auto matched = pattern.kind() == "MatchAs" ? pattern.field("pattern") : pattern;
				if (declarationSource(source) && (matched.kind() == "MatchClass" || matched.kind() == "MatchOr"))
					branch["@type." + source.text] = {Value::Boolean};
				walk(pattern, branch, depth + 1, inFunction);
				auto guard = item.field("guard");
				if (guard.present())
				{
					auto paths = condition(guard, std::move(branch), depth + 1, inFunction);
					if (paths.no) mergeScope(scope, *paths.no);
					if (!paths.yes)
					{
						discardReads(item.list("body"));
						continue;
					}
					branch = std::move(*paths.yes);
				}
				statements(item.list("body"), branch, depth + 1, inFunction);
				mergeScope(scope, branch);
			}
			return;
		}
		if (kind == "MatchAs" || kind == "MatchStar" || kind == "MatchMapping")
		{
			auto name = privateName(node.name(kind == "MatchMapping" ? "rest" : "name"));
			if (!name.empty())
			{
				scope[name] = {};
				endpointBinding(node, name, !inFunction);
				if (auto* cls = memberClass(inFunction)) dynamicMember(*cls, name);
			}
		}
		if (kind == "Call")
		{
			// Python 先确定调用目标，再从左到右求值。后续实参中的 := 不能改变已求值的实参。
			auto func = node.field("func");
			auto mapping = func.field("value");
			const auto member = func.kind() == "Attribute" ? func.name("attr") : "";
			visit(func);
			auto fn = value(func, scope);
			Use use{Use::Call, position(node), owner, fn.text};
			use.importedEnd = fn.importedEnd;
			use.caller = caller;
			use.scopeId = scopeId;
			use.optionalMember = fn.optionalMember;
			for (auto arg : node.list("args"))
			{
				visit(arg);
				if (arg.kind() == "Starred") use.expanded = true;
				use.args.push_back(value(arg, scope));
			}
			for (auto kw : node.list("keywords"))
			{
				visit(kw.field("value"));
				if (kw.field("arg").present())
				{
					use.keywords.push_back(kw.name("arg"));
					use.keywordValues.push_back(value(kw.field("value"), scope));
				}
				else use.expanded = true;
			}
			if (member == "update")
			{
				auto target = value(mapping, scope);
				if (target.kind == Value::Path && target.text.rfind("@dict.", 0) == 0)
				{
					if (use.expanded) recordMutation(target, {}, use.at);
					for (const auto& arg : use.args) recordUpdate(target, arg, use.at);
					for (const auto& key : use.keywords) recordMutation(target, key, use.at);
					return;
				}
				if (target.kind == Value::Argument)
					if (auto* fn = mutationOwner()) fn->writes["@dict." + target.text].insert("");
			}
			if (fn.kind == Value::Path)
			{
				// 模块顶层无参 vars() 与 globals() 暴露同一字典，不再假定全局名称集合完整。
				if (!inFunction && owner.empty() && (fn.text == "$vars" || fn.text == "builtins.vars") &&
					use.args.empty() && use.keywords.empty()) module.dynamic = true;
				if (!use.args.empty() && (fn.text == "$setattr" || fn.text == "builtins.setattr" ||
					fn.text == "$delattr" || fn.text == "builtins.delattr" || fn.text == "$object.__setattr__" ||
					fn.text == "$object.__delattr__" || fn.text == "builtins.object.__setattr__" ||
					fn.text == "builtins.object.__delattr__"))
					recordMutation(use.args.front(), use.args.size() >= 2 && use.args[1].kind == Value::String ?
						use.args[1].text : "", use.at);
				if (fn.text == "getattr" && !use.args.empty() && use.args.front().kind == Value::Path &&
					(use.args.front().text.rfind("@self", 0) == 0 || use.args.front().text == "KBEngine" || use.args.front().text == "$KBEngine"))
				{
					report.skip(use, "dynamicMember");
					if (use.args.size() == 3 && use.args.back().kind == Value::None)
					{
						calls.emplace(node.obj, module.uses.size());
						module.uses.push_back(std::move(use));
					}
				}
				else if (fn.text.find('.') != std::string::npos || fn.text.rfind("$", 0) == 0)
				{
					calls.emplace(node.obj, module.uses.size());
					module.uses.push_back(std::move(use));
				}
			}
			return;
		}
		if (kind == "Subscript" && node.field("ctx").kind() != "Load")
		{
			visit(node.field("value"));
			visit(node.field("slice"));
			auto target = value(node.field("value"), scope);
			auto key = value(node.field("slice"), scope);
			auto name = key.kind == Value::String ? key.text : "";
			if (target.kind == Value::Path && target.text.rfind("@dict.", 0) == 0)
				recordMutation(target, name, position(node));
			else if (target.kind == Value::Argument)
				if (auto* fn = mutationOwner()) fn->writes["@dict." + target.text].insert(name);
			return;
		}
		if (kind == "Attribute")
		{
			visit(node.field("value"));
			if (node.field("ctx").kind() == "Del")
				recordMutation(value(node.field("value"), scope), privateName(node.name("attr")), position(node));
			return;
		}
		auto fields = node.field("_fields");
		if (!fields.present() || !PyTuple_Check(fields.obj)) return;
		for (Py_ssize_t i = 0; i < PyTuple_GET_SIZE(fields.obj); ++i)
		{
			auto name = text(PyTuple_GET_ITEM(fields.obj, i));
			auto child = node.field(name.c_str());
			if (!child.present()) continue;
			if (PyList_Check(child.obj))
			{
				if (name == "body") statements(node.list("body"), scope, depth + 1, inFunction);
				else for (auto item : node.list(name.c_str())) visit(item);
			}
			else if (child.field("_fields").present()) visit(child);
		}
	}

public:
	Extractor(Module& m, Report& r) : module(m), report(r) {}

	void collect(PyObject* tree, PyObject* code, const std::string& source, PyObject* instructions,
		const std::vector<ModuleImport>& imports)
	{
		std::string_view remaining(source);
		while (!remaining.empty())
		{
			auto end = remaining.find_first_of("\r\n");
			lines.push_back(remaining.substr(0, end));
			if (end == std::string_view::npos) break;
			const bool crlf = remaining.substr(end, 2) == "\r\n";
			remaining.remove_prefix(end + (crlf ? 2 : 1));
		}
		ModuleBindings bindings;
		collectNames({code}, instructions, &bindings);
		auto& writes = codeWrites.at({Node{code}.number("co_firstlineno"), "<module>"});
		collectEngineImports(imports, writes, bindings);
		currentWrites = &writes;
		Scope scope;
		walk({tree}, scope);
		for (auto& [pos, read] : unresolvedReads)
		{
			if (read.local)
				report.add(1006, read.at, "Local variable '" + read.name + "' is used before assignment.", module.app);
			else module.unresolved.try_emplace(read.name, std::move(read.at));
		}
		// 类体全部扫描后再识别 Class.method(self, ...)，避免依赖方法的声明顺序。
		for (auto& use : module.uses)
		{
			if (use.kind != Use::Call || use.owner.empty() || use.args.empty() ||
				use.args.front().kind != Value::Path || use.args.front().text != "@self" ||
				use.path.rfind("$" + use.owner + ".", 0) != 0) continue;
			auto member = use.path.substr(use.owner.size() + 2);
			if (methodBinding(member) != MethodBinding::Instance) continue;
			auto* method = module.classes.at(use.owner).method(member);
			if (!method || method->decorated) continue;
			use.path = "@self." + member;
			use.args.erase(use.args.begin());
		}
		if (!module.dynamic)
		{
			for (const auto& [name, cls] : module.classes)
			{
				if (name.find('.') != std::string::npos) continue;
				auto it = scope.find(name);
				if (it == scope.end() || (it->second.kind >= Value::Integer && it->second.kind <= Value::None))
					module.hiddenClasses.insert(name);
				else if (it->second.kind != Value::Path)
					module.uncertainClasses.insert(name);
			}
			for (auto& [name, v] : scope)
			{
				if (v.kind == Value::Path && v.text != "$" + name)
					module.aliases.emplace(name, std::move(v.text));
				else if (v.dynamicBinding() || (v.kind == Value::Unknown && possibleAliases.count(name)))
					module.uncertainClasses.insert(name);
			}
		}
	}
};

std::string decoded(PyObject* bytes)
{
	// tokenize 使用与编译器一致的 BOM 和编码声明规则，不从磁盘重新读取文件。
	auto io = checked(PyImport_ImportModule("io"));
	auto tokenize = checked(PyImport_ImportModule("tokenize"));
	auto stream = checked(PyObject_CallMethod(io.get(), "BytesIO", "O", bytes));
	auto readline = checked(PyObject_GetAttrString(stream.get(), "readline"));
	auto encoding = checked(PyObject_CallMethod(tokenize.get(), "detect_encoding", "O", readline.get()));
	auto source = checked(PyUnicode_FromEncodedObject(bytes, PyUnicode_AsUTF8(PyTuple_GetItem(encoding.get(), 0)), "strict"));
	return text(source.get());
}

struct CompiledFile
{
	Ref tree, code;
	std::string source;
};

CompiledFile compileFile(Module& module, Report& report, const std::string& source, PyObject* compile)
{
	auto bytes = checked(PyBytes_FromStringAndSize(source.data(), static_cast<Py_ssize_t>(source.size())));
	auto filename = checked(PyUnicode_FromString(module.file.c_str()));
	auto invoke = [&](PyObject* input, int flags) {
		return Ref(PyObject_CallFunction(compile, "OOsiii", input, filename.get(), "exec", flags, 1, 0));
	};
	auto tree = invoke(bytes.get(), PyCF_ONLY_AST);
	// AST 解析不会检查函数外 return 等上下文错误。只生成代码对象，绝不求值。
	auto code = tree ? invoke(tree.get(), 0) : Ref{};
	if (!code)
	{
		bool limit = PyErr_ExceptionMatches(PyExc_MemoryError) || PyErr_ExceptionMatches(PyExc_RecursionError);
		auto exception = checked(PyErr_GetRaisedException());
		Node error{exception.get()};
		Location at{module.file, error.number("lineno"), error.number("offset"),
			error.number("end_lineno"), error.number("end_offset")};
		auto message = error.name("msg");
		report.add(limit ? 9999 : 1001, at, message.empty() ? text(exception.get()) : message, module.app);
		module.failed = true;
		++report.failed;
		return {};
	}
	return {std::move(tree), std::move(code), decoded(bytes.get())};
}

void analyze(Project& project)
{
	auto& report = project.report;
	project.runtimeModules = {"KBEngine", "KBExtra", "Math"};
	auto sys = checked(PyImport_ImportModule("sys"));
	auto names = checked(PyObject_GetAttrString(sys.get(), "stdlib_module_names"));
	auto iterator = checked(PyObject_GetIter(names.get()));
	while (auto* name = PyIter_Next(iterator.get()))
	{
		Ref owned(name);
		project.runtimeModules.insert(text(name));
	}
	if (PyErr_Occurred()) throw std::runtime_error("Cannot read the bundled standard library names.");
	auto builtins = checked(PyImport_ImportModule("builtins"));
	auto compile = checked(PyObject_GetAttrString(builtins.get(), "compile"));
	auto dis = checked(PyImport_ImportModule("dis"));
	auto instructions = checked(PyObject_GetAttrString(dis.get(), "get_instructions"));
	auto warnings = checked(PyImport_ImportModule("warnings"));
	auto catcher = checked(PyObject_GetAttrString(warnings.get(), "catch_warnings"));
	auto options = checked(Py_BuildValue("{s:O}", "record", Py_True));
	auto empty = checked(PyTuple_New(0));
	auto context = checked(PyObject_Call(catcher.get(), empty.get(), options.get()));
	auto records = checked(PyObject_CallMethod(context.get(), "__enter__", nullptr));
	auto filter = checked(PyObject_CallMethod(warnings.get(), "simplefilter", "s", "always"));
	std::set<const Module*> visited;
	auto scan = [&](auto& self, const fs::path& path, unsigned depth) -> void {
		auto& module = project.modules.at(path);
		if (!visited.insert(&module).second) return;
		// 不读取或反序列化资产字节码，只保留导入解析需要的模块占位。
		if (module.bytecodeOnly) return;
		++report.files;
		auto file = compileFile(module, report, report.read(path), compile.get());
		for (Py_ssize_t i = 0; i < PyList_GET_SIZE(records.get()); ++i)
		{
			Node warning{PyList_GET_ITEM(records.get(), i)};
			report.add(1002, {module.file, warning.number("lineno")}, warning.name("message"), module.app, {}, true);
		}
		PyList_SetSlice(records.get(), 0, PyList_GET_SIZE(records.get()), nullptr);
		if (!file.tree) return;

		// 扫描阶段已收齐模块。通配符导入需要先分析来源，递归到达上限后由外层遍历继续。
		std::vector<ModuleImport> imports;
		collectModuleImports(Node{file.tree.get()}.list("body"), imports);
		for (const auto& entry : imports)
			if (!entry.conditional && !entry.wildcard.empty()) module.wildcardImports.insert(entry.wildcard);
		for (auto& entry : imports)
		{
			if (entry.wildcard.empty()) continue;
			auto* source = resolveModule(project, module.app, entry.wildcard, &module);
			if (source && depth < 32) self(self, report.assets / fs::u8path(source->file), depth + 1);
			if (!source || !visited.count(source) || !source->usesDefaultExports() || !source->wildcardImports.empty())
				continue;
			entry.source = source;
		}
		Extractor(module, report).collect(file.tree.get(), file.code.get(), file.source, instructions.get(), imports);
	};
	for (const auto& item : project.modules) scan(scan, item.first, 0);
	auto exit = checked(PyObject_CallMethod(context.get(), "__exit__", "OOO", Py_None, Py_None, Py_None));
}

std::wstring wide(const fs::path& path)
{
#ifdef _WIN32
	return path.native();
#else
	std::unique_ptr<wchar_t, decltype(&PyMem_RawFree)> data(Py_DecodeLocale(path.c_str(), nullptr), PyMem_RawFree);
	if (!data) throw std::bad_alloc();
	return data.get();
#endif
}
}

void analyzeScripts(Project& project, const fs::path& executable)
{
	const auto home = executable.parent_path().parent_path().parent_path() / "res/scripts/common";
	const auto lib = home / "Lib";
#ifdef _WIN32
	const auto extensions = home / "DLLs";
#else
	const auto extensions = home / "lib-dynload";
#endif
	if (!fs::is_regular_file(lib / "encodings/__init__.py") || !fs::is_regular_file(lib / "tokenize.py") ||
		!fs::is_regular_file(lib / "dis.py"))
	{
		project.report.add(9003, {}, "Missing bundled Python standard library in res/scripts/common/Lib.");
		return;
	}
	PyConfig config;
	PyConfig_InitIsolatedConfig(&config);
	config.site_import = config.user_site_directory = config.use_environment = 0;
	config.write_bytecode = config.parse_argv = config.install_signal_handlers = 0;
	config.module_search_paths_set = 1;
	PyPreConfig pre;
	PyPreConfig_InitIsolatedConfig(&pre);
	pre.utf8_mode = 1;
	auto status = Py_PreInitialize(&pre);
	if (!PyStatus_Exception(status))
		status = PyConfig_SetString(&config, &config.program_name, wide(executable).c_str());
	if (!PyStatus_Exception(status))
		status = PyConfig_SetString(&config, &config.home, wide(home).c_str());
	for (const auto& path : {lib, extensions})
		if (!PyStatus_Exception(status))
			status = PyWideStringList_Append(&config.module_search_paths, wide(path).c_str());
	if (!PyStatus_Exception(status)) status = Py_InitializeFromConfig(&config);
	PyConfig_Clear(&config);
	if (PyStatus_Exception(status))
	{
		project.report.add(9003, {}, "Cannot initialize the bundled Python runtime.");
		return;
	}
	struct Interpreter
	{
		~Interpreter() { Py_FinalizeEx(); }
	} interpreter;
	analyze(project);
	// 跨模块写入全部已知后才可折叠全局常量。保留解释器以复用 Python 的大整数和整除规则。
	if (project.report.status < 2) checkScripts(project);
}
}
