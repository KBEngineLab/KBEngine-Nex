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

#include "cellapp.h"
#include "entity.h"
#include "move_controller.h"	
#include "moveto_point_handler.h"	
#include "moveto_entity_handler.h"	
#include "navigate_handler.h"	

namespace KBEngine{	

namespace {
// 使用独立的流类型，旧快照仍可按原长度读取。
constexpr uint8 pointNavigationSnapshot = 4;
constexpr uint8 detourNavigationSnapshot = 5;
constexpr uint8 followEntitySnapshot = 6;
}

//-------------------------------------------------------------------------------------
MoveController::MoveController(Entity* pEntity, MoveToPointHandler* pMoveToPointHandler, uint32 id):
Controller(Controller::CONTROLLER_TYPE_MOVE, pEntity, 0, id),
pMoveToPointHandler_(pMoveToPointHandler)
{
}

//-------------------------------------------------------------------------------------
MoveController::~MoveController()
{
	// DEBUG_MSG(fmt::format("MoveController::~MoveController(): {:p}\n", (void*)this);
	if (pMoveToPointHandler_)
	{
		pMoveToPointHandler_->destroy();
		pMoveToPointHandler_ = NULL;
	}
}

//-------------------------------------------------------------------------------------
void MoveController::addToStream(KBEngine::MemoryStream& s)
{
	Controller::addToStream(s);

	uint8 utype = pMoveToPointHandler_->type();
	const bool navigation = utype == MoveToPointHandler::MOVE_TYPE_NAV ||
		utype == MoveToPointHandler::MOVE_TYPE_NAV_DETOUR;
	if (navigation)
		utype = utype == MoveToPointHandler::MOVE_TYPE_NAV ? pointNavigationSnapshot : detourNavigationSnapshot;
	else if (utype == MoveToPointHandler::MOVE_TYPE_ENTITY)
		utype = followEntitySnapshot;
	s << utype;

	pMoveToPointHandler_->addToStream(s);
	if (navigation)
		static_cast<NavigateHandler*>(pMoveToPointHandler_)->writeNavigationState(s);
}

//-------------------------------------------------------------------------------------
void MoveController::createFromStream(KBEngine::MemoryStream& s)
{
	activateHandler(readHandler(s));
}

std::unique_ptr<MoveToPointHandler> MoveController::readHandler(MemoryStream& s, std::string* deferredUserArg)
{
	Controller::createFromStream(s);
	KBE_ASSERT(pMoveToPointHandler_ == NULL);

	uint8 utype;
	s >> utype;

	std::unique_ptr<MoveToPointHandler> handler;
	const bool extendedNavigation = utype == pointNavigationSnapshot || utype == detourNavigationSnapshot;
	const bool navigation = extendedNavigation || utype == MoveToPointHandler::MOVE_TYPE_NAV ||
		utype == MoveToPointHandler::MOVE_TYPE_NAV_DETOUR;
	if (navigation)
		handler = std::make_unique<NavigateHandler>(
			utype == detourNavigationSnapshot || utype == MoveToPointHandler::MOVE_TYPE_NAV_DETOUR);
	else if (utype == followEntitySnapshot || utype == MoveToPointHandler::MOVE_TYPE_ENTITY)
		handler = std::make_unique<MoveToEntityHandler>();
	else if(utype == MoveToPointHandler::MOVE_TYPE_POINT)
		handler = std::make_unique<MoveToPointHandler>();
	else
		throw MemoryStreamException(false, s.rpos(), sizeof(utype), s.length());

	// 旧跟随快照只写了基类字段，不能将下一个控制器的数据读作目标和偏移。
	if (utype == MoveToPointHandler::MOVE_TYPE_ENTITY)
		handler->MoveToPointHandler::createFromStream(s, deferredUserArg);
	else
		handler->createFromStream(s, deferredUserArg);
	if (navigation)
		static_cast<NavigateHandler*>(handler.get())->readNavigationState(s, extendedNavigation);
	return handler;
}

void MoveController::activateHandler(std::unique_ptr<MoveToPointHandler> handler)
{
	Cellapp::getSingleton().addUpdatable(handler.get());
	pMoveToPointHandler_ = handler.release();
}

//-------------------------------------------------------------------------------------
bool MoveController::resetNavigate(const Position3D& destPos, float velocity, float distance, bool faceMovement,
	float maxMoveDistance, float maxSearchDistance, VECTOR_POS3D_PTR paths_ptr, int8 layer, PyObject* userarg,
	dtPolyRef startPolygon, std::vector<dtPolyRef>& polygons)
{
	if (pMoveToPointHandler_ == NULL)
		return false;

	if (pMoveToPointHandler_->type() != MoveToPointHandler::MOVE_TYPE_NAV_DETOUR)
		return false;

	NavigateHandler* pNavigateHandler = static_cast<NavigateHandler*>(pMoveToPointHandler_);
	pNavigateHandler->maxSearchDistance(maxSearchDistance);
	return pNavigateHandler->resetNavigate(destPos, velocity, distance, faceMovement,
		maxMoveDistance, paths_ptr, layer, userarg, startPolygon, polygons);
}

//-------------------------------------------------------------------------------------
void MoveController::destroy()
{
	Controller::destroy();

	// 既然自己要销毁了，那么与自己相联的updatable也应该停止了
	if (pMoveToPointHandler_)
	{
		pMoveToPointHandler_->destroy();
		pMoveToPointHandler_ = NULL;
	}
}

//-------------------------------------------------------------------------------------
}

