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

#ifndef KBE_NAVIGATEHANDLER_H
#define KBE_NAVIGATEHANDLER_H

#include "move_controller.h"	
#include "math/math.h"
#include "navigation/navigation_handle.h"
#include "navigation/navigation_mesh_handle.h"

namespace KBEngine{

class NavigateHandler : public MoveToPointHandler
{
public:
	NavigateHandler(KBEShared_ptr<Controller>& pController, const Position3D& destPos, float velocity, float distance, bool faceMovement, 
		float maxMoveDistance, VECTOR_POS3D_PTR paths_ptr, PyObject* userarg, int8 layer);
	NavigateHandler(KBEShared_ptr<Controller>& pController, const Position3D& destPos,
		float velocity, float distance, bool faceMovement, float maxMoveDistance,
		int8 layer, VECTOR_POS3D_PTR paths_ptr, PyObject* userarg, NavMeshPath&& path);

	explicit NavigateHandler(bool useDetour);
	virtual ~NavigateHandler();
	
	void writeNavigationState(MemoryStream& s) const;
	void readNavigationState(MemoryStream& s, bool extended);

	virtual bool requestMoveOver(const Position3D& oldPos);
	virtual bool update();
	bool resetNavigate(const Position3D& destPos, float velocity, float distance, bool faceMovement,
		float maxMoveDistance, VECTOR_POS3D_PTR paths_ptr, int8 layer, PyObject* userarg,
		NavMeshPath& path);
	void maxSearchDistance(float value) { maxSearchDistance_ = value; }
	void pathPolygons(std::vector<dtPolyRef>&& polygons) { path_.polygons = std::move(polygons); }
	static bool atPathEnd(const Position3D& position, const Position3D& end);

	virtual bool isOnGround(){ return true; }

	virtual MoveType type() const { return useDetour_ ? MOVE_TYPE_NAV_DETOUR : MOVE_TYPE_NAV; }

protected:
	bool adjustNavigationStep(Entity& entity, const Position3D& from, Position3D& to) override;
	bool adjustAvoidanceStep(Entity& entity, const Position3D& from, Position3D& to);
	bool updateDetour(bool deleteOnFinish);
	bool buildDetourPath(const Position3D& currentPosition);
	bool shouldStopDetour(const Position3D& position) const;
	void startDetourPath(const Position3D& currentPosition);
	bool requestMoveFailure();
	void invalidateDetourPath();
	void trackAvoidanceProgress(const Position3D& position);

	int destPosIdx_;
	VECTOR_POS3D_PTR paths_;

	float maxMoveDistance_;
	bool useDetour_;
	NavigationHandlePtr navHandle_;
	NavMeshPath path_;
	std::vector<Position3D> straightPath_;
	int currentPathIndex_;
	bool recheckPartialPath_ = false;
	// Detour 移动保留一点前视距离，避免每 tick 只追最近拐点导致贴边、极短步长和误判失败。
	// Detour movement keeps a small look-ahead distance to avoid chasing the nearest corner every tick.
	float lookAheadDistance_;
	uint8 retryCount_;
	uint64 navigationRequestRevision_ = 0;
	Position3D finalDestination_{};
	float maxSearchDistance_ = 2.f;
	uint64 meshRevision_ = 0;
	uint64 geometryLoadGeneration_ = 0;
	bool tracksGeometry_ = false;
	unsigned int blockedTicks_ = 0;
	int avoidanceWaypoint_ = -1;
	float avoidanceBestDistance_ = 0.f;
};
 
}
#endif // KBE_NAVIGATEHANDLER_H

