#pragma once

#include "types.h"

namespace KBEngine::ScriptCheck
{
bool visible(const std::string& app, const Property& property);
const Property* findProperty(const Definition& def, const std::string& app, const std::string& name);
Validation validateCreation(Project& project, const Module& module, const Value& entity, const Value& data);
}
