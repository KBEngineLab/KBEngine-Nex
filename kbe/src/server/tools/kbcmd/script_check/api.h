#pragma once

#include "model.h"

namespace KBEngine::ScriptCheck
{
struct Signature
{
	size_t required = 0;
	std::vector<std::string> names, checks;
	bool variadic = false;

	bool operator==(const Signature& other) const
	{
		return required == other.required && names == other.names &&
			checks == other.checks && variadic == other.variadic;
	}
};

struct BoundCall
{
	const Signature* signature = nullptr;
	std::vector<const Value*> slots;
	std::string error;
};

struct Api
{
	enum Kind { Method, ReadOnly, Writable };
	Kind kind = Method;
	std::vector<Signature> overloads;

	BoundCall bind(const Use& use) const;
	bool operator==(const Api& other) const { return kind == other.kind && overloads == other.overloads; }
};

class Bindings
{
	using Members = std::map<std::string, Api>;
	using Callbacks = std::map<std::string, size_t>;
	std::map<std::string, std::map<std::string, Members>> table;
	std::map<std::string, std::map<std::string, std::string>> bases;
	std::map<std::string, std::map<std::string, Callbacks>> checkedCallbacks;

public:
	Bindings();
	const Api* find(const std::string& app, const std::string& owner, const std::string& name) const;
	bool known(const std::string& app, const std::string& owner, const std::string& name) const;
	const Callbacks& callbacks(const std::string& app, const std::string& owner) const;
	void coverage(Report& report) const;
};
}
