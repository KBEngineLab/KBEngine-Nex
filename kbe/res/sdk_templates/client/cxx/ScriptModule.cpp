
#include "ScriptModule.h"
#include "MemoryStream.h"
#include "Method.h"
#include "Property.h"
#include "Entity.h"
#include "EntityDef.h"
#include "KBDebug.h"

namespace KBEngine
{

ScriptModule::ScriptModule(const KBString& moduleName, int type):
	name(moduleName),
	usePropertyDescrAlias(false),
	useMethodDescrAlias(false),
	propertys(),
	idpropertys(),
	methods(),
	base_methods(),
	cell_methods(),
	idmethods(),
	idbase_methods(),
	idcell_methods(),
	utype(checkedUint16(type, "ScriptModule type"))
{
}

ScriptModule::~ScriptModule()
{
}

Entity* ScriptModule::createEntity()
{
	return EntityDef::createEntity(utype);
}

uint16 ScriptModule::readPropertyID(MemoryStream& stream) const
{
	return usePropertyDescrAlias ? stream.readUint8() : stream.readUint16();
}

uint16 ScriptModule::readMethodID(MemoryStream& stream) const
{
	return useMethodDescrAlias ? stream.readUint8() : stream.readUint16();
}

}
