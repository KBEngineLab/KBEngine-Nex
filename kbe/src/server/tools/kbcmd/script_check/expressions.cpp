#include "types.h"

namespace KBEngine::ScriptCheck
{
namespace
{
bool integral(Value::Kind kind)
{
	return kind == Value::Integer || kind == Value::Boolean;
}

bool numeric(Value::Kind kind)
{
	return integral(kind) || kind == Value::Real;
}

Value element(const Project& project, const Value& expression)
{
	const auto& container = expression.items.front();
	if (!container.declared) return {};
	const auto* type = underlying(project, *container.declared);
	if (!type) return {};
	if (type->custom)
	{
		Value result;
		result.unknownReason = "customType";
		return result;
	}
	const auto* index = expression.items.size() == 2 ? &expression.items.back() : nullptr;
	const DataType* field = nullptr;
	if (type->name == "ARRAY" && type->fields.count("of"))
	{
		// 只在取单个元素或遍历时沿用元素声明，不对下标是否越界做假设。
		if (expression.text != "Iterate" && (!index || !integral(scalarKind(project, *index)))) return {};
		field = &type->fields.at("of");
	}
	else if (type->name == "FIXED_DICT" && index && index->kind == Value::String && index->exact)
	{
		auto it = type->fields.find(index->text);
		if (it != type->fields.end()) field = &it->second;
	}
	if (!field) return {};
	Value result{container.kind};
	result.declared = field;
	return result;
}

Value::Kind operation(const Project& project, const Value& expression)
{
	const auto& op = expression.text;
	const auto left = scalarKind(project, expression.items.front());
	if (op == "USub" || op == "UAdd")
		return integral(left) ? Value::Integer : left == Value::Real ? Value::Real : Value::Unknown;
	if (expression.items.size() != 2) return Value::Unknown;
	const auto& operand = expression.items.back();
	const auto right = scalarKind(project, operand);
	if (left == Value::Unknown || right == Value::Unknown) return Value::Unknown;
	if (op == "Equal") return Value::Boolean;
	if (op == "Order")
		return (numeric(left) && numeric(right)) || left == right ? Value::Boolean : Value::Unknown;
	if (op == "Add" && left == Value::String && right == Value::String) return Value::String;
	if (op == "Mult" && ((left == Value::String && integral(right)) || (right == Value::String && integral(left))))
		return Value::String;
	if (!numeric(left) || !numeric(right)) return Value::Unknown;
	if ((op == "Div" || op == "FloorDiv" || op == "Mod") &&
		operand.kind == Value::Integer && operand.exact && operand.text == "0") return Value::Unknown;
	if (op == "Div" || left == Value::Real || right == Value::Real) return Value::Real;
	return Value::Integer;
}
}

void resolveExpression(const Project& project, Value& value)
{
	Value result;
	if (value.text == "Index" || value.text == "Iterate")
		result = element(project, value);
	else result.kind = operation(project, value);
	if (result.kind == Value::Unknown)
		for (const auto& operand : value.items)
			if (operand.kind == Value::Unknown || (!operand.declared &&
				(operand.kind == Value::Path || operand.kind == Value::Argument)))
			{
				result.unknownReason = operand.unknownReason;
				break;
			}
	result.exact = false;
	result.at = std::move(value.at);
	value = std::move(result);
}
}
