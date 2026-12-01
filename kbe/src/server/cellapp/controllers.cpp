/*
This source file is part of KBEngine
For the latest info, see http://www.kbengine.org/

Copyright (c) 2008-2018 KBEngine.

KBEngine is free software: you can redistribute it and/or modify
it under the terms of the GNU Lesser General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

KBEngine is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU Lesser General Public License for more details.
 
You should have received a copy of the GNU Lesser General Public License
along with KBEngine.  If not, see <http://www.gnu.org/licenses/>.
*/

#include "controllers.h"	
#include "cellapp.h"	
#include "entity.h"	
#include "helper/profile.h"	
#include "common/memorystream.h"	

#include "proximity_controller.h"	
#include "moveto_point_handler.h"	
#include "moveto_entity_handler.h"	
#include "navigate_handler.h"	

namespace KBEngine{	


//-------------------------------------------------------------------------------------
Controllers::Controllers(ENTITY_ID entityID):
lastid_(0),
entityID_(entityID)
{
}

//-------------------------------------------------------------------------------------
Controllers::~Controllers()
{
	clear();
}

//-------------------------------------------------------------------------------------
void Controllers::clear()
{
	objects_.clear();
	lastid_ = 0;
}

//-------------------------------------------------------------------------------------
bool Controllers::add(KBEShared_ptr<Controller> pController)
{
	uint32 id = pController->id();
	if(id == 0)
	{
		id = freeID();
	}
	else
	{
		// 刷新id计数器
		if(lastid_ < id)
			lastid_ = id;
	}

	objects_[id] = pController;
	pController->id(id);
	pController->pControllers(this);

	if(objects_.size() > 32)
	{
		WARNING_MSG(fmt::format("Controllers::add: size = {}.\n", objects_.size()));
	}

	return true;
}

//-------------------------------------------------------------------------------------
bool Controllers::remove(KBEShared_ptr<Controller> pController)
{
	return remove(pController->id());
}

//-------------------------------------------------------------------------------------
bool Controllers::remove(uint32 id)
{
	CONTROLLERS_MAP::iterator iter = objects_.find(id);
	if (iter == objects_.end())
		return true;

	// 做个引用，防止在Controller析构中导致某些情况下在erase未结束的情况下又进入这里执行erase而产生问题
	KBEShared_ptr< Controller > pController = iter->second;
	objects_.erase(iter);
	return pController != NULL;
}

//-------------------------------------------------------------------------------------
void Controllers::addToStream(KBEngine::MemoryStream& s, bool proximityOnly)
{
	uint32 size = (uint32)objects_.size();
	if (proximityOnly)
	{
		// 移动和转向已由 Entity 单独写入；交接前不能停止它们来过滤这里的列表。
		size = 0;
		for (const auto& entry : objects_)
			if (entry.second->type() == Controller::CONTROLLER_TYPE_PROXIMITY)
				++size;
	}
	s << lastid_ << size;

	CONTROLLERS_MAP::iterator iter = objects_.begin();
	for(; iter != objects_.end(); ++iter)
	{
		if (proximityOnly && iter->second->type() != Controller::CONTROLLER_TYPE_PROXIMITY)
			continue;
		uint8 itype = (uint8)iter->second->type();
		s << itype;
		iter->second->addToStream(s);
	}
}

//-------------------------------------------------------------------------------------
void Controllers::createFromStream(KBEngine::MemoryStream& s, bool strict)
{
	Entity* entity = Cellapp::getSingleton().findEntity(entityID_);
	KBE_ASSERT(entity);
	readFromStream(s, entity, strict);
}

void Controllers::readFromStream(KBEngine::MemoryStream& s, Entity* entity, bool strict)
{
	uint32 size = 0;
	s >> lastid_ >> size;

	for(uint32 i=0; i<size; ++i)
	{
		uint8 itype;
		s >> itype;

		Controller::ControllerType type = (Controller::ControllerType)itype;
		
		KBEShared_ptr<Controller> pController;

		switch(type)
		{
		case Controller::CONTROLLER_TYPE_PROXIMITY:
			pController = KBEShared_ptr<Controller>(new ProximityController(entity));
			break;
		case Controller::CONTROLLER_TYPE_ROTATE:
		case Controller::CONTROLLER_TYPE_MOVE:
		default:
			if (strict)
				throw MemoryStreamException(false, s.rpos(), sizeof(itype), s.length());
			KBE_ASSERT(false);
			break;
		};
		
		if(pController == NULL)
			continue;
		
		pController->type(type);
		pController->createFromStream(s);
		if (strict && (!pController->id() || objects_.count(pController->id())))
			throw MemoryStreamException(false, s.rpos(), 0, s.length());

		add(pController);
	}
}

void Controllers::installPrepared(const Controllers& prepared)
{
	lastid_ = std::max(lastid_, prepared.lastid_);
	for (const auto& entry : prepared.objects_)
		add(entry.second);
}

//-------------------------------------------------------------------------------------
}
