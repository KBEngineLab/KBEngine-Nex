#pragma once

#include "model.h"

namespace KBEngine::ScriptCheck
{
struct Validation
{
	bool known = true;
	std::string error;
	const char* reason = "dynamicValue";
};

Validation validateValue(const Project& project, const DataType& type, const Value& value, bool rpc = false);
const DataType* underlying(const Project& project, const DataType& type);
bool sameType(const Project& project, const DataType& left, const DataType& right);
bool sameMethod(const Project& project, const Method& left, const Method& right);
Value::Kind scalarKind(const Project& project, const Value& value);
void resolveExpression(const Project& project, Value& value);
}
