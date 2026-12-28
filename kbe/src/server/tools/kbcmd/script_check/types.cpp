#include "types.h"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <limits>

namespace KBEngine::ScriptCheck
{
namespace
{
const std::set<std::string> integers{
	"INT8", "INT16", "INT32", "INT64", "UINT8", "UINT16", "UINT32", "UINT64"
};
}

const DataType* underlying(const Project& project, const DataType& type)
{
	// 原生参数不属于用户 DEF 的类型命名空间。
	if (type.at.file.empty()) return &type;
	auto* current = &type;
	for (unsigned depth = 0; depth <= 64; ++depth)
	{
		auto alias = project.types.find(current->name);
		if (alias == project.types.end()) return current;
		current = &alias->second;
	}
	return nullptr;
}

bool sameType(const Project& project, const DataType& left, const DataType& right)
{
	auto* a = &left;
	auto* b = &right;
	for (unsigned depth = 0; depth <= 64; ++depth)
	{
		a = underlying(project, *a);
		b = underlying(project, *b);
		if (!a || !b || a->name != b->name) return false;
		// FIXED_DICT 对象按类型 ID 判断。仅共享同一份类型定义的别名可合并。
		if (a->name == "FIXED_DICT") return a == b;
		if (a->name != "ARRAY") return true;
		if (!a->fields.count("of") || !b->fields.count("of")) return false;
		a = &a->fields.at("of");
		b = &b->fields.at("of");
	}
	return false;
}

bool sameMethod(const Project& project, const Method& left, const Method& right)
{
	if (left.exposed != right.exposed || left.caller != right.caller || left.args.size() != right.args.size())
		return false;
	for (size_t i = 0; i < left.args.size(); ++i)
		if (!sameType(project, left.args[i], right.args[i])) return false;
	return true;
}

Value::Kind scalarKind(const Project& project, const Value& value)
{
	if (value.declared)
	{
		auto* type = underlying(project, *value.declared);
		if (!type || type->custom) return Value::Unknown;
		if (integers.count(type->name)) return Value::Integer;
		if (type->name == "FLOAT" || type->name == "DOUBLE") return Value::Real;
		if (type->name == "STRING" || type->name == "UNICODE") return Value::String;
		// BLOB 也允许 MemoryStream，不能把所有取值都当成内置 bytes 参与运算。
		return Value::Unknown;
	}
	if (value.kind == Value::Boolean || (value.kind >= Value::Integer && value.kind <= Value::Bytes))
		return value.kind;
	return Value::Unknown;
}

namespace
{
Validation compare(const Project& project, const DataType& expected, const DataType& source,
	bool parameter, unsigned depth, unsigned& remaining)
{
	// 别名可反复引用同一个子结构，分别限制递归深度和总访问量。
	if (depth > 64 || !remaining) return {false, {}, "typeLimit"};
	--remaining;
	auto* target = underlying(project, expected);
	auto* origin = underlying(project, source);
	if (!target || !origin) return {false, {}, "unknownPropertyType"};
	const auto& to = target->name;
	const auto& from = origin->name;
	if (to == "PYTHON" || to == "ANY") return {};
	if (target->custom || origin->custom) return {false, {}, "customType"};
	if ((to == "TIMER" || to == "CONTROLLER") && integers.count(from)) return {};
	if (to == "ARRAY" && from == "ARRAY")
	{
		if (!target->fields.count("of") || !origin->fields.count("of")) return {false, {}, "unknownPropertyType"};
		auto result = compare(project, target->fields.at("of"), origin->fields.at("of"), parameter, depth + 1, remaining);
		// 引擎逐项检查序列。空数组没有不匹配的元素，不能仅凭声明断定失败。
		if (!result.error.empty()) return {false, {}, "unknownArrayElements"};
		return result;
	}
	if (to == "FIXED_DICT" && from == "FIXED_DICT")
	{
		if (target->fields.size() != origin->fields.size())
			return {true, "incompatible FIXED_DICT field counts."};
		Validation result;
		for (const auto& [key, type] : target->fields)
		{
			if (!remaining) return {false, {}, "typeLimit"};
			auto field = origin->fields.find(key);
			if (field == origin->fields.end()) return {true, "missing dictionary field '" + key + "'."};
			auto check = compare(project, type, field->second, parameter, depth + 1, remaining);
			if (!check.error.empty()) return {true, "field '" + key + "': " + check.error};
			if (!check.known) result = check;
		}
		// 共享别名对应同一个类型。不同定义的普通字典可能兼容，FixedDict 对象还要求类型 ID 相同。
		if (result.known && target != origin) return {false, {}, "unknownDictIdentity"};
		return result;
	}
	static const std::set<std::string> scalar{"FLOAT", "DOUBLE", "STRING", "UNICODE", "BLOB"};
	auto supported = [](const std::string& name) {
		return integers.count(name) || scalar.count(name) || name == "ARRAY" || name == "FIXED_DICT";
	};
	if (!supported(from) || !supported(to)) return {false, {}, "unknownPropertyType"};
	if (from == to || (from == "STRING" && to == "UNICODE") ||
		((from == "FLOAT" || from == "DOUBLE" || (target->at.file.empty() && integers.count(from))) &&
			(to == "FLOAT" || to == "DOUBLE"))) return {};
	if (to == "ARRAY" && (from == "STRING" || from == "UNICODE" || from == "BLOB"))
		return {false, {}, "unknownArrayElements"};
	// 只有声明范围时，整数收窄和 UNICODE 转 ASCII 仍有可能成功。
	if (from == "UNICODE" && to == "STRING") return {false, {}, "unknownEncoding"};
	if (integers.count(from) && integers.count(to))
	{
		auto bits = [](const std::string& type) { return std::stoi(type.substr(type.front() == 'I' ? 3 : 4)); };
		if ((from.front() == to.front() || from.front() == 'U') && bits(from) < bits(to)) return {};
		return {false, {}, "unknownRange"};
	}
	return {true, "expected " + to + ", got DEF " + (parameter ? "parameter" : "property") + " of type " + from + "."};
}

Validation integer(const std::string& type, const std::string& number)
{
	// 保留十进制整数的全部精度，尤其不能先将 UINT64 的上界转换成 double。
	const bool negative = number.front() == '-';
	const bool sign = type.front() == 'I';
	const int bits = std::stoi(type.substr(sign ? 3 : 4));
	const uint64_t max = (std::numeric_limits<uint64_t>::max)() >> (64 - bits + (sign ? 1 : 0));
	const uint64_t minMagnitude = sign ? max + 1 : 0;
	uint64_t magnitude = 0;
	auto converted = std::from_chars(number.data() + negative, number.data() + number.size(), magnitude);
	if (converted.ec == std::errc{} && magnitude <= (negative ? minMagnitude : max)) return {};
	return {true, number + " is outside the " + type + " range [" +
		(sign ? "-" + std::to_string(minMagnitude) : "0") + ", " + std::to_string(max) + "]."};
}

Validation validate(const Project& project, const DataType& type, const Value& value, bool rpc, unsigned depth)
{
	if (depth > 96) return {false};
	const auto& name = type.name;
	if (name == "PYTHON" || (name == "ANY" && type.at.file.empty())) return {};
	if (type.at.file.empty() && !name.empty() && name.back() == '?')
	{
		if (value.kind == Value::None) return {};
		return validate(project, DataType{name.substr(0, name.size() - 1)}, value, rpc, depth + 1);
	}
	auto alias = project.types.find(name);
	if (!type.at.file.empty() && alias != project.types.end()) return validate(project, alias->second, value, rpc, depth + 1);
	if (value.declared)
	{
		unsigned remaining = 1024;
		return compare(project, type, *value.declared, value.kind == Value::Argument, 0, remaining);
	}
	if (value.unresolved()) return {false, {}, value.unknownReason};
	if (value.kind == Value::Path)
	{
		if (value.text.size() == 15 && value.text.rfind("@vector.Vector", 0) == 0 &&
			(name == "VECTOR2" || name == "VECTOR3" || name == "VECTOR4"))
		{
			if (value.text.back() == name.back()) return {};
			return {true, "expected " + name + ", got " + value.text.substr(8) + "."};
		}
		return {false, {}, value.unknownReason};
	}
	const bool integral = value.kind == Value::Integer || value.kind == Value::Boolean;
	const bool number = integral || value.kind == Value::Real;
	const bool sequence = value.kind == Value::List || value.kind == Value::Tuple;
	bool valid = false;
	if (integers.count(name))
	{
		if (value.kind == Value::Boolean) return {};
		if (integral) return value.exact ? integer(name, value.text) : Validation{false, {}, "unknownRange"};
	}
	else if (type.at.file.empty() && name == "INDEX") valid = integral;
	else if (name == "STRING" || name == "UNICODE")
	{
		valid = value.kind == Value::String;
		// DEF 的 StringType::isSameType 会尝试 ASCII 编码。原生接口中的 STRING 只表示 Python 字符串。
		if (valid && name == "STRING" && !type.at.file.empty())
		{
			if (!value.exact) return {false, {}, "unknownEncoding"};
			if (std::any_of(value.text.begin(), value.text.end(), [](unsigned char c) { return c >= 0x80; }))
				return {true, "expected ASCII text for STRING, got non-ASCII characters."};
		}
	}
	else if (name == "FLOAT" || name == "DOUBLE")
		valid = type.at.file.empty() ? number : value.kind == Value::Real;
	else if (name == "BLOB") valid = value.kind == Value::Bytes;
	else if (name == "PY_LIST") valid = value.kind == Value::List;
	else if (name == "PY_DICT") valid = value.kind == Value::Dict;
	else if (name == "PY_TUPLE") valid = value.kind == Value::Tuple;
	else if (name == "ENTITYCALL") valid = value.kind == Value::None;
	else if (name == "TIMER" || name == "CONTROLLER")
	{
		if (value.kind == Value::String && !value.exact) return {false};
		valid = integral || (value.kind == Value::String && value.text == (name == "TIMER" ? "All" : "Movement"));
	}
	else if (name == "ENTITY")
	{
		if (value.kind == Value::String)
		{
			if (!value.exact) return {false};
			auto def = project.definitions.find(value.text);
			if (def != project.definitions.end() && !def->second.component) return {};
			return {true, "unregistered entity '" + value.text + "'."};
		}
	}
	else if (name == "ARRAY" || name == "VECTOR2" || name == "VECTOR3" || name == "VECTOR4")
	{
		if (name == "ARRAY" && (value.kind == Value::String || value.kind == Value::Bytes))
			return {false, {}, "unknownArrayElements"};
		// 引擎向量转换使用 Python 序列接口，定长 bytes 也能提供整数坐标。
		if (value.kind == Value::Bytes)
		{
			if (!value.exact || value.text.empty()) return {false, {}, "unknownLength"};
			if (value.text == name.substr(6)) return {};
			return {true, "expected " + name + ", got " + value.text + " coordinates."};
		}
		if (sequence)
		{
			if (name != "ARRAY" && value.items.size() != size_t(name.back() - '0'))
				return {true, "expected " + name + ", got " + std::to_string(value.items.size()) + " coordinates."};
			if (name == "ARRAY" && !type.fields.count("of")) return {false};
			const DataType coordinate{"FLOAT"};
			const auto& element = name == "ARRAY" ? type.fields.at("of") : coordinate;
			Validation result;
			for (size_t i = 0; i < value.items.size(); ++i)
			{
				auto check = validate(project, element, value.items[i], rpc, depth + 1);
				if (!check.error.empty()) return {true, "[" + std::to_string(i) + "] " + check.error};
				if (!check.known) result = check;
			}
			return result;
		}
	}
	else if (name == "FIXED_DICT")
	{
		if (type.custom) return {false, {}, "customType"};
		if (value.kind == Value::Dict)
		{
			Validation result;
			auto indices = value.keyIndices();
			for (const auto& [key, index] : indices)
				if (!type.fields.count(key)) return {true, "undeclared dictionary field '" + key + "'."};
			for (const auto& [key, field] : type.fields)
			{
				auto it = indices.find(key);
				if (it == indices.end()) return {true, "missing dictionary field '" + key + "'."};
				auto check = validate(project, field, value.items[it->second], rpc, depth + 1);
				if (!check.error.empty()) return {true, "field '" + key + "': " + check.error};
				if (!check.known) result = check;
			}
			return result;
		}
	}
	else return {false};
	static const char* types[] = {"unknown", "name", "int", "float", "str", "bytes", "None", "list", "tuple", "dict", "lambda"};
	const auto* actual = value.kind == Value::Boolean ? "bool" : types[value.kind];
	return {true, valid ? "" : "expected " + name + ", got " + actual + "."};
}
}

Validation validateValue(const Project& project, const DataType& type, const Value& value, bool rpc)
{
	return validate(project, type, value, rpc, 0);
}

}
