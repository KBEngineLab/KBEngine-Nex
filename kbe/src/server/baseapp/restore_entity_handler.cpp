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
#include "entity.h"
#include "baseapp.h"
#include "restore_entity_handler.h"
#include "server/components.h"
#include "entitydef/entity_call.h"
#include "entitydef/entitydef.h"

#include "../../server/baseapp/baseapp_interface.h"
#include "../../server/cellapp/cellapp_interface.h"

namespace KBEngine{	

//-------------------------------------------------------------------------------------
RestoreEntityHandler::RestoreEntityHandler(COMPONENT_ID cellappID, Network::NetworkInterface & networkInterface):
Task(),
networkInterface_(networkInterface),
entities_(),
inProcess_(false),
restoreSpaces_(),
otherRestoredSpaces_(),
tickReport_(0),
spaceIDs_(),
cellappID_(cellappID),
canRestore_(false)
{
	// networkInterface_.dispatcher().addTask(this);
}

//-------------------------------------------------------------------------------------
RestoreEntityHandler::~RestoreEntityHandler()
{
	if(inProcess_)
		networkInterface_.dispatcher().cancelTask(this);

	std::vector<RestoreData>::iterator restoreSpacesIter = otherRestoredSpaces_.begin();
	for(; restoreSpacesIter != otherRestoredSpaces_.end(); ++restoreSpacesIter)
	{
		if((*restoreSpacesIter).cell)
		{
			Py_DECREF((*restoreSpacesIter).cell);
			(*restoreSpacesIter).cell = NULL;
		}
	}

	DEBUG_MSG(fmt::format("RestoreEntityHandler::~RestoreEntityHandler({})\n", cellappID_));
}

//-------------------------------------------------------------------------------------
void RestoreEntityHandler::pushEntity(ENTITY_ID id)
{
	RestoreData data;
	data.id = id;

	Entity* pEntity = Baseapp::getSingleton().findEntity(data.id);
	if (!pEntity || pEntity->isDestroyed())
		return;
	data.spaceID = pEntity->spaceID();

	if (pEntity->isCreatedSpace())
		restoreSpaces_.push_back(data);
	else
	{
		entities_.push_back(data);
		const auto known = [&](const RestoreData& item) { return item.spaceID == data.spaceID && item.processed; };
		if (std::none_of(restoreSpaces_.begin(), restoreSpaces_.end(), known) &&
			std::none_of(otherRestoredSpaces_.begin(), otherRestoredSpaces_.end(), known) &&
			std::find(spaceIDs_.begin(), spaceIDs_.end(), data.spaceID) == spaceIDs_.end())
		{
			spaceIDs_.push_back(data.spaceID);
		}
	}
	watchedTeleports_.erase(id);
	start();
}

void RestoreEntityHandler::watchTeleport(ENTITY_ID id, SPACE_ID space, uint64 epoch)
{
	watchedTeleports_.insert_or_assign(id, WatchedTeleport{space, epoch});
	start();
}

void RestoreEntityHandler::start()
{
	if (!inProcess_)
	{
		inProcess_ = true;
		tickReport_ = timestamp();
		networkInterface_.dispatcher().addTask(this);
	}
}

void RestoreEntityHandler::failSpace(ENTITY_ID id, SPACE_ID space)
{
	RestoreData data;
	data.id = id;
	data.spaceID = space;
	publishRestoredSpace(data, nullptr);
	restoreSpaces_.push_back(data);
	start();
}

void RestoreEntityHandler::publishRestoredSpace(RestoreData& data, Entity* entity)
{
	data.processed = true;
	spaceIDs_.erase(std::remove(spaceIDs_.begin(), spaceIDs_.end(), data.spaceID), spaceIDs_.end());
	const bool destroyed = !entity || entity->isDestroyed() || entity->spaceID() != data.spaceID ||
		!entity->cellEntityCall();
	const auto target = destroyed ? COMPONENT_ID(0) : entity->cellEntityCall()->componentID();
	const auto type = destroyed ? ENTITY_SCRIPT_UID(0) : entity->pScriptModule()->getUType();
	for (const auto& peer : Components::getSingleton().getComponents(BASEAPP_TYPE))
	{
		auto* channel = peer.pChannel;
		if (!channel || channel->isDestroyed() || channel->condemn() != 0)
			continue;
		auto* bundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
		bundle->newMessage(BaseappInterface::onRestoreSpaceCellFromOtherBaseapp);
		(*bundle) << g_componentID << target << data.spaceID << data.id << type << destroyed;
		if (ServerConfig::getSingleton().getCellAppMgr().cellappmgr_space_partitioning_enabled)
			(*bundle) << cellappID_;
		channel->send(bundle);
	}
}

//-------------------------------------------------------------------------------------
bool RestoreEntityHandler::process()
{
	auto& base = Baseapp::getSingleton();
	if (!watchedTeleports_.empty() && timestamp() >= nextTeleportWatchCheck_)
	{
		nextTeleportWatchCheck_ = timestamp() + stampsPerSecond();
		for (auto it = watchedTeleports_.begin(); it != watchedTeleports_.end();)
		{
			const auto* entity = base.findEntity(it->first);
			if (!entity || entity->teleportSourceEpoch(cellappID_, it->second.space) != it->second.epoch)
				it = watchedTeleports_.erase(it);
			else
				++it;
		}
	}
	// 只保留落点时不发起恢复，也不探测其他 CellApp。
	if (entities_.empty() && std::all_of(restoreSpaces_.begin(), restoreSpaces_.end(),
		[](const RestoreData& data) { return data.processed; }))
	{
		if (!watchedTeleports_.empty())
			return true;
		inProcess_ = false;
		base.onRestoreEntitiesOver(this);
		return false;
	}

	Components::COMPONENTS& cts = Components::getSingleton().getComponents(CELLAPP_TYPE);
	Network::Channel* pChannel = NULL;

	for (const auto& peer : cts)
	{
		if (peer.cid != cellappID_ && peer.pChannel &&
			!peer.pChannel->isDestroyed() && peer.pChannel->condemn() == 0)
		{
			pChannel = peer.pChannel;
			break;
		}
	}

	if(pChannel == NULL)
	{
		canRestore(false);
		return true;
	}

	if(!canRestore())
	{
		if(timestamp() - tickReport_ > uint64( 3 * stampsPerSecond() ))
		{
			// 探测发出后立即重置窗口，避免在响应到达前每个 Tick 都重复占用网络队列。
			// Reset the window as soon as a probe is sent so every tick cannot flood the network queue before the response arrives.
			tickReport_ = timestamp();

			Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
			(*pBundle).newMessage(CellappInterface::requestRestore);
			(*pBundle) << cellappID();
			pChannel->send(pBundle);
		}

		return true;
	}

	int count = 0;

	// 首先需要找到这个cell上的space
	// KBE_ASSERT(restoreSpaces_.size() > 0);
	// 如果spaceEntity不在这个baseapp上创建则继续等待
	// 当spaceEntity的cell创建好了之后会广播给所有的baseapp， 每个baseapp
	// 去判断是否有需要恢复的entity
	if(restoreSpaces_.size() > 0)
	{
		if(timestamp() - tickReport_ > uint64( 3 * stampsPerSecond() ))
		{
			tickReport_ = timestamp();
			INFO_MSG(fmt::format("RestoreEntityHandler::process({2}): wait for localSpace to get cell!, entitiesSize({0}), spaceSize={1}\n", 
				entities_.size(), restoreSpaces_.size(), cellappID_));
		}

		bool waiting = false;
		for (auto& data : restoreSpaces_)
		{
			if (data.processed)
				continue;
			if (++count > g_kbeSrvConfig.getBaseApp().entityRestoreSize)
				return true;
			SmartPointer<Entity> entity(base.findEntity(data.id));
			if (!entity || entity->isDestroyed())
				publishRestoredSpace(data, nullptr);
			else if (!data.creatingCell)
			{
				data.creatingCell = true;
				entity->restoreCell(nullptr);
				waiting = true;
			}
			else if (entity->cellEntityCall())
			{
				entity->onRestore();
				publishRestoredSpace(data, entity.get());
			}
			else if (entity->creatingCell())
				waiting = true;
			else
				publishRestoredSpace(data, nullptr);
		}
		if (waiting)
			return true;
	}

	if(spaceIDs_.size() > 0)
	{
		if(timestamp() - tickReport_ > uint64( 3 * stampsPerSecond() ))
		{
			tickReport_ = timestamp();
			INFO_MSG(fmt::format("RestoreEntityHandler::process({}): wait for otherBaseappSpaces to get cell!, entitiesSize({}), spaceSize={}\n", 
				cellappID_, entities_.size(), spaceIDs_.size()));
		}

		return true;
	}

	// 恢复其他entity
	std::vector<RestoreData>::iterator iter = entities_.begin();
	for(; iter != entities_.end(); )
	{
		RestoreData& data = (*iter);
		SmartPointer<Entity> held(base.findEntity(data.id));
		auto* pEntity = held.get();

		if(pEntity && !pEntity->isDestroyed())
		{
			if(++count > g_kbeSrvConfig.getBaseApp().entityRestoreSize)
			{
				return true;
			}

			if(pEntity->cellEntityCall() != NULL)
			{
				if(!data.processed)
				{
					data.processed = true;
					pEntity->onRestore();
				}

				iter = entities_.erase(iter);
			}
			else
			{
				if(!data.creatingCell)
				{
					data.creatingCell = true;
					
					EntityCallAbstract* cellEntityCall = NULL;
					std::vector<RestoreData>::iterator restoreSpacesIter = restoreSpaces_.begin();
					for(; restoreSpacesIter != restoreSpaces_.end(); ++restoreSpacesIter)
					{
						Entity* pSpace = Baseapp::getSingleton().findEntity((*restoreSpacesIter).id);
						if(pSpace && pEntity->spaceID() == pSpace->spaceID())
						{
							cellEntityCall = pSpace->cellEntityCall();
							break;
						}
					}
					
					if(cellEntityCall == NULL)
					{
						restoreSpacesIter = otherRestoredSpaces_.begin();
						for(; restoreSpacesIter != otherRestoredSpaces_.end(); ++restoreSpacesIter)
						{
							if(pEntity->spaceID() == (*restoreSpacesIter).spaceID && (*restoreSpacesIter).cell)
							{
								cellEntityCall = (*restoreSpacesIter).cell;
								break;
							}
						}
					}

					if(cellEntityCall)
					{
						pEntity->restoreCell(cellEntityCall);
					}
					else
					{
						iter = entities_.erase(iter);
						WARNING_MSG(fmt::format("RestoreEntityHandler::process({}): no restored Cell for space={}, entity={}.\n",
							cellappID_, pEntity->spaceID(), pEntity->id()));
						pEntity->onLegacyRestoreSpaceMissing();
						continue;
					}
				}

				if (data.creatingCell && !pEntity->creatingCell() && !pEntity->cellEntityCall())
				{
					iter = entities_.erase(iter);
					pEntity->loseCell();
				}
				else
					++iter;
			}
		}
		else
		{
			iter = entities_.erase(iter);
		}
	}

	return true;
}

//-------------------------------------------------------------------------------------
void RestoreEntityHandler::onRestoreSpaceCellFromOtherBaseapp(COMPONENT_ID baseappID, COMPONENT_ID cellappID,
															 SPACE_ID spaceID, ENTITY_ID spaceEntityID, ENTITY_SCRIPT_UID utype, bool destroyed)
{
	const auto awaitingSpace = std::find(spaceIDs_.begin(), spaceIDs_.end(), spaceID) != spaceIDs_.end();
	const auto watchingSpace = std::any_of(watchedTeleports_.begin(), watchedTeleports_.end(),
		[&](const auto& item) { return item.second.space == spaceID; });
	if ((!awaitingSpace && !watchingSpace) ||
		std::any_of(otherRestoredSpaces_.begin(), otherRestoredSpaces_.end(),
			[&](const RestoreData& item) { return item.spaceID == spaceID; }))
		return;
	spaceIDs_.erase(std::remove(spaceIDs_.begin(), spaceIDs_.end(), spaceID), spaceIDs_.end());

	RestoreData data;
	data.id = spaceEntityID;
	data.creatingCell = false;
	data.processed = true;
	data.spaceID = spaceID;
	data.cell = NULL;

	if(!destroyed)
	{
		ScriptDefModule* sm = EntityDef::findScriptModule(utype);
		if(sm == NULL)
		{
			ERROR_MSG(fmt::format("RestoreEntityHandler::onRestoreSpaceCellFromOtherBaseapp({}): not found utype {}!\n", 
				cellappID_, utype));
		}
		else
		{
			if(!destroyed)
				data.cell = new EntityCall(sm, NULL, cellappID, spaceEntityID, ENTITYCALL_TYPE_CELL);
		}
	}

	otherRestoredSpaces_.push_back(data);
}


//-------------------------------------------------------------------------------------

}
