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

#include "trap_trigger.h"
#include "entity.h"
#include "entity_coordinate_node.h"
#include "proximity_controller.h"	

#ifndef CODE_INLINE
#include "trap_trigger.inl"
#endif

namespace KBEngine{	


//-------------------------------------------------------------------------------------
TrapTrigger::TrapTrigger(CoordinateNode* origin, ProximityController* pProximityController, float xz, float y):
RangeTrigger(origin, xz, y),
pProximityController_(pProximityController)
{
}

//-------------------------------------------------------------------------------------
TrapTrigger::~TrapTrigger()
{
}

//-------------------------------------------------------------------------------------
void TrapTrigger::onEnter(CoordinateNode * pNode)
{
	if((pNode->flags() & COORDINATE_NODE_FLAG_ENTITY) <= 0)
		return;

	Entity* pEntity = static_cast<EntityCoordinateNode*>(pNode)->pEntity();
	if (pEntity == NULL || pEntity->isDestroyed() || pEntity->isMigrationSource() ||
		(pEntity->isBoundaryGhost() && !pEntity->boundaryGhostSnapshot()))
	{
		// 普通 Ghost 也要进入陷阱；迁移源副本和无快照的交接占位副本不参与逻辑。
		return;
	}

	pProximityController_->onEnter(pEntity, range_xz_, range_y_);
}

//-------------------------------------------------------------------------------------
void TrapTrigger::onLeave(CoordinateNode * pNode)
{
	if((pNode->flags() & COORDINATE_NODE_FLAG_ENTITY) <= 0)
		return;

	Entity* pEntity = static_cast<EntityCoordinateNode*>(pNode)->pEntity();
	if (pEntity == NULL || pEntity->isDestroyed() || pEntity->isMigrationSource() ||
		(pEntity->isBoundaryGhost() && !pEntity->boundaryGhostSnapshot()))
	{
		// 迁移过程中坐标遍历可能继续访问旧位置的重叠陷阱，不能对源副本重复回调。
		return;
	}

	pProximityController_->onLeave(pEntity, range_xz_, range_y_);
}

//-------------------------------------------------------------------------------------
}
