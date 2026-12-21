#ifndef KBE_CLIENT_PROPERTY_H
#define KBE_CLIENT_PROPERTY_H

#include "scriptdef_module.h"
#include "datatype.h"

namespace KBEngine { namespace ClientProperty {

// 挂载编号属于宿主。只有先确定挂载，才能知道下一个编号按哪个模块的别名表读写。
inline ScriptDefModule& fieldModule(ScriptDefModule& owner, const PropertyDescription* mount)
{
	return mount ? *static_cast<EntityComponentType*>(mount->getDataType())->pScriptDefModule() : owner;
}

template<class Stream>
void writeID(Stream& stream, const ScriptDefModule& module, const PropertyDescription* property)
{
	if (module.usePropertyDescrAlias())
		stream << static_cast<ENTITY_DEF_ALIASID>(property ? property->aliasIDAsUint8() : 0);
	else
		stream << static_cast<ENTITY_PROPERTY_UID>(property ? property->getUType() : 0);
}

// 这里只写客户端增量。整组件快照内部已有组件上下文，服务端之间也另有固定的 UID 格式。
template<class Stream>
void writeHeader(Stream& stream, ScriptDefModule& owner,
	const PropertyDescription* mount, const PropertyDescription& field)
{
	writeID(stream, owner, mount);
	writeID(stream, fieldModule(owner, mount), &field);
}

inline ENTITY_PROPERTY_UID readID(MemoryStream& stream, const ScriptDefModule& module)
{
	return module.usePropertyDescrAlias() ? stream.read<ENTITY_DEF_ALIASID>() : stream.read<ENTITY_PROPERTY_UID>();
}

inline PropertyDescription* find(ScriptDefModule& module, ENTITY_PROPERTY_UID id)
{
	return module.usePropertyDescrAlias() ?
		module.findAliasPropertyDescription(static_cast<ENTITY_DEF_ALIASID>(id)) :
		module.findClientPropertyDescription(id);
}

} }
#endif
