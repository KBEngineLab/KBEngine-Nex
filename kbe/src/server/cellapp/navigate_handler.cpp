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
#include "navigate_handler.h"	
#include "navigation/navigation.h"
#include "space.h"
#include "navigation/navigation_tile_cache.h"
#include "entity_coordinate_node.h"
#include "common/performance_probes.h"
#include "helper/profile.h"
#include "server/serverconfig.h"
#include <optional>
#include <recastnavigation/DetourObstacleAvoidance.h>
#include "spaces.h"

namespace KBEngine{	

namespace {
constexpr float arrivalTolerance = 0.05f;
}

//-------------------------------------------------------------------------------------
NavigateHandler::NavigateHandler(KBEShared_ptr<Controller>& pController, const Position3D& destPos, 
											 float velocity, float distance, bool faceMovement, 
											 float maxMoveDistance, VECTOR_POS3D_PTR paths_ptr,
											PyObject* userarg, int8 layer):
MoveToPointHandler(pController, layer, pController->pEntity()->position(), velocity, distance, faceMovement, false, userarg),
destPosIdx_(0),
paths_(paths_ptr),
maxMoveDistance_(maxMoveDistance),
useDetour_(false),
navHandle_(),
straightPath_(),
currentPathIndex_(0),
lookAheadDistance_(2.0f),
retryCount_(0)
{
	destPos_ = (*paths_)[destPosIdx_++];
	finalDestination_ = destPos;
	auto* space = Spaces::findSpace(pController->pEntity()->spaceID());
	if (space)
	{
		geometryLoadGeneration_ = space->geometryLoadGeneration();
		tracksGeometry_ = true;
	}
	auto handle = space ? space->pNavHandle() : NavigationHandlePtr();
	if (handle && handle->type() == NavigationHandle::NAV_MESH)
	{
		if (const auto* cache = static_cast<NavMeshHandle*>(handle.get())->tileCache(layer))
		{
			navHandle_ = handle;
			meshRevision_ = cache->revision();
		}
	}
	
	updatableName = "NavigateHandler";
}

//-------------------------------------------------------------------------------------
NavigateHandler::NavigateHandler(KBEShared_ptr<Controller>& pController, const Position3D& destPos,
	float velocity, float distance, bool faceMovement, float maxMoveDistance,
	int8 layer, VECTOR_POS3D_PTR paths_ptr, PyObject* userarg, NavMeshPath&& path):
MoveToPointHandler(pController, layer, destPos, velocity, distance, faceMovement, false, userarg),
destPosIdx_(0),
paths_(),
maxMoveDistance_(maxMoveDistance),
useDetour_(true),
navHandle_(),
path_(NavMeshPath::Policy::AllowPartial),
straightPath_(),
currentPathIndex_(0),
lookAheadDistance_(2.0f),
retryCount_(0)
{
	// 起始面与点列来自同一次查询，避免起步时用另一套投影范围重新找面。
	if (paths_ptr && !paths_ptr->empty() && pController->pEntity())
	{
		Space* pSpace = Spaces::findSpace(pController->pEntity()->spaceID());
		if (pSpace && pSpace->isGood())
		{
			geometryLoadGeneration_ = pSpace->geometryLoadGeneration();
			tracksGeometry_ = true;
			navHandle_ = pSpace->pNavHandle();
			if (navHandle_ && navHandle_->type() == NavigationHandle::NAV_MESH)
			{
				straightPath_ = std::move(*paths_ptr);
				path_ = std::move(path);
				startDetourPath(pController->pEntity()->position());
			}
		}
	}

	updatableName = "NavigateHandler";
}

//-------------------------------------------------------------------------------------
NavigateHandler::NavigateHandler(bool useDetour):
MoveToPointHandler(),
destPosIdx_(0),
paths_(),
maxMoveDistance_(0.f),
useDetour_(useDetour),
navHandle_(),
path_(useDetour ? NavMeshPath::Policy::AllowPartial : NavMeshPath::Policy::CompleteOnly),
straightPath_(),
currentPathIndex_(0),
lookAheadDistance_(2.0f),
retryCount_(0)
{
	updatableName = "NavigateHandler";
}

//-------------------------------------------------------------------------------------
NavigateHandler::~NavigateHandler()
{
}

//-------------------------------------------------------------------------------------
void NavigateHandler::writeNavigationState(MemoryStream& s) const
{
	const auto& target = useDetour_ ? destPos_ : finalDestination_;
	s << target.x << target.y << target.z << maxSearchDistance_ << maxMoveDistance_;
}

//-------------------------------------------------------------------------------------
void NavigateHandler::readNavigationState(MemoryStream& s, bool extended)
{
	// 旧点列快照只保存了当前移动点。
	auto& target = useDetour_ ? destPos_ : finalDestination_;
	target = destPos_;
	if (extended)
		s >> target.x >> target.y >> target.z >> maxSearchDistance_ >> maxMoveDistance_;
}

//-------------------------------------------------------------------------------------
bool NavigateHandler::resetNavigate(const Position3D& destPos, float velocity, float distance, bool faceMovement,
	float maxMoveDistance, VECTOR_POS3D_PTR paths_ptr, int8 layer, PyObject* userarg,
	NavMeshPath& path)
{
	if (isDestroyed_ || !useDetour_ || !paths_ptr || paths_ptr->empty() || !pController_ ||
		path.currentPolygon == NavMeshHandle::INVALID_NAVMESH_POLYREF)
		return false;

	Entity* pEntity = pController_->pEntity();
	if (!pEntity)
		return false;

	Space* pSpace = Spaces::findSpace(pEntity->spaceID());
	if (!pSpace || !pSpace->isGood() || pSpace->isGeometryLoading())
		return false;

	NavigationHandlePtr currentNavHandle = pSpace->pNavHandle();
	if (!currentNavHandle || currentNavHandle->type() != NavigationHandle::NAV_MESH)
		return false;

	destPos_ = destPos;
	velocity_ = velocity;
	distance_ = distance;
	faceMovement_ = faceMovement;
	maxMoveDistance_ = maxMoveDistance;
	layer_ = layer;

	if (pyuserarg_ != userarg)
	{
		Py_INCREF(userarg);
		Py_DECREF(pyuserarg_);
		pyuserarg_ = userarg;
	}

	navHandle_ = currentNavHandle;
	geometryLoadGeneration_ = pSpace->geometryLoadGeneration();
	tracksGeometry_ = true;
	straightPath_ = std::move(*paths_ptr);
	path_ = std::move(path);
	startDetourPath(pEntity->position());
	retryCount_ = 0;
	blockedTicks_ = 0;
	++navigationRequestRevision_;
	return true;
}

//-------------------------------------------------------------------------------------
bool NavigateHandler::atPathEnd(const Position3D& position, const Position3D& end)
{
	return (end - position).squaredLength() <= arrivalTolerance * arrivalTolerance;
}

bool NavigateHandler::shouldStopDetour(const Position3D& position) const
{
	const auto& end = straightPath_.back();
	if (path_.result == NavMeshPath::Result::Partial)
	{
		// distance 是相对请求目标的距离。把它再从可达边界扣除会让实体过早停下。
		return atPathEnd(position, end) ||
			(distance_ > 0.f && (destPos_ - position).squaredLength() <= distance_ * distance_);
	}
	const float range = std::max(distance_, arrivalTolerance);
	return (end - position).squaredLength() <= range * range;
}

void NavigateHandler::startDetourPath(const Position3D& currentPosition)
{
	currentPathIndex_ = 0;
	while (currentPathIndex_ < static_cast<int>(straightPath_.size()) &&
		atPathEnd(currentPosition, straightPath_[currentPathIndex_]))
		++currentPathIndex_;

	const auto* cache = static_cast<NavMeshHandle*>(navHandle_.get())->tileCache(layer_);
	meshRevision_ = cache ? cache->revision() : 0;
	recheckPartialPath_ = false;
	avoidanceWaypoint_ = -1;
}

//-------------------------------------------------------------------------------------
bool NavigateHandler::requestMoveOver(const Position3D& oldPos)
{
	if (useDetour_)
		return MoveToPointHandler::requestMoveOver(oldPos);

	if(destPosIdx_ == ((int)paths_->size()))
		return MoveToPointHandler::requestMoveOver(oldPos);
	else
		destPos_ = (*paths_)[destPosIdx_++];

	return false;
}

//-------------------------------------------------------------------------------------
void NavigateHandler::invalidateDetourPath()
{
	path_.clear();
	straightPath_.clear();
	currentPathIndex_ = 0;
}

//-------------------------------------------------------------------------------------
bool NavigateHandler::buildDetourPath(const Position3D& currentPosition)
{
	if (!pController_ || !pController_->pEntity())
		return false;

	Space* pSpace = Spaces::findSpace(pController_->pEntity()->spaceID());
	if (pSpace == NULL || !pSpace->isGood())
		return false;

	// 每次重建路径都从 Space 重新取得句柄，使几何重载后的控制器不会继续使用旧网格。
	// Reacquire the handle for every rebuild so a controller never keeps using stale geometry after a space reload.
	navHandle_ = pSpace->pNavHandle();
	if (!navHandle_ || navHandle_->type() != NavigationHandle::NAV_MESH)
		return false;

	NavMeshHandle* pNavMesh = static_cast<NavMeshHandle*>(navHandle_.get());
	straightPath_.clear();
	if (pNavMesh->findStraightPath(layer_, currentPosition, destPos_, maxSearchDistance_, straightPath_, &path_) <= 0)
		return false;

	startDetourPath(currentPosition);
	geometryLoadGeneration_ = pSpace->geometryLoadGeneration();
	tracksGeometry_ = true;

	return true;
}

//-------------------------------------------------------------------------------------
bool NavigateHandler::requestMoveFailure()
{
	if (pController_)
	{
		if (pController_->pEntity())
			pController_->pEntity()->onMoveFailure(pController_->id(), pyuserarg_);

		pController_->destroy();
	}

	return true;
}

//-------------------------------------------------------------------------------------
void NavigateHandler::trackAvoidanceProgress(const Position3D& position)
{
	int waypoint = destPosIdx_;
	Position3D target = destPos_;
	if (useDetour_)
	{
		waypoint = std::max(0, avoidanceWaypoint_);
		const int last = static_cast<int>(straightPath_.size()) - 1;
		// 前视可能反复越过同一拐角。只有实体到达或越过拐角时才推进受阻计时的目标。
		while (waypoint < last)
		{
			const auto& corner = straightPath_[waypoint];
			const auto offset = position - corner;
			if (offset.squaredLength() > 0.0025f)
			{
				if (waypoint >= currentPathIndex_)
					break;

				auto direction = straightPath_[waypoint + 1] - corner;
				KBEVec3Normalize(&direction, &direction);
				if (waypoint > 0)
				{
					auto incoming = corner - straightPath_[waypoint - 1];
					KBEVec3Normalize(&incoming, &incoming);
					direction += incoming;
				}
				// 用入弯和出弯方向的平分面判断是否通过，允许正常切过拐角。
				if (KBEVec3Dot(&offset, &direction) <= 0.f)
					break;
			}
			++waypoint;
		}
		target = straightPath_[waypoint];
	}
	const float remaining = (target - position).length();
	const float step = useDetour_ && maxMoveDistance_ > 0.f ? std::min(velocity_, maxMoveDistance_) : velocity_;
	// 进展门槛随每 Tick 的步长缩小，避免持续低速前进也触发受阻超时。
	const float progressThreshold = std::min(0.02f, step * 0.1f);
	// 允许暂时侧让；来回振荡不能持续刷新受阻计时。
	const float progress = avoidanceBestDistance_ - remaining;
	if (avoidanceWaypoint_ < 0)
	{
		// 重算后只能建立新的距离基线，已有受阻时间应继续累计。
		avoidanceWaypoint_ = waypoint;
		avoidanceBestDistance_ = remaining;
		++blockedTicks_;
	}
	else if (avoidanceWaypoint_ != waypoint || (progress > 0.f && progress >= progressThreshold))
	{
		avoidanceWaypoint_ = waypoint;
		avoidanceBestDistance_ = remaining;
		blockedTicks_ = 0;
	}
	else
		++blockedTicks_;
}

bool NavigateHandler::adjustNavigationStep(Entity& entity, const Position3D& from, Position3D& to)
{
	return adjustAvoidanceStep(entity, from, to);
}

bool NavigateHandler::adjustAvoidanceStep(Entity& entity, const Position3D& from, Position3D& to)
{
	const float radius = entity.navigationAvoidanceRadius();
	if (radius <= 0.f || !entity.pEntityCoordinateNode())
	{
		blockedTicks_ = 0;
		avoidanceWaypoint_ = -1;
		return false;
	}
	const auto desired = to - from;
	const float speed = std::hypot(desired.x, desired.z);
	if (speed == 0.f)
		return false;
	auto* space = Spaces::findSpace(entity.spaceID());
	auto handle = space ? space->pNavHandle() : NavigationHandlePtr();
	if (!handle || handle->type() != NavigationHandle::NAV_MESH)
		return false;

	std::optional<ScopedProfile> profile;
	if (g_performanceProbesEnabled)
	{
		static ProfileVal avoidanceProfile("navigationAvoidance", nullptr, true);
		profile.emplace(avoidanceProfile, __FILE__, __LINE__);
	}
	std::vector<Entity*> neighbors;
	// 圆柱的高度重叠由下方判断，不能用水平搜索半径裁掉 Y 轴候选。
	EntityCoordinateNode::entitiesInRange(neighbors, entity.pEntityCoordinateNode(), from,
		radius + 5.f + 4.f * speed, -1, nullptr, EntityCoordinateNode::RangeAxes::XZ);
	neighbors.erase(std::remove_if(neighbors.begin(), neighbors.end(), [&](Entity* other) {
		return other == &entity || other->isDestroyed() || other->layer() != layer_ ||
			other->navigationAvoidanceRadius() <= 0.f ||
			other->position().y >= from.y + entity.navigationAvoidanceHeight() ||
			from.y >= other->position().y + other->navigationAvoidanceHeight() ||
			std::hypot(other->position().x - from.x, other->position().z - from.z) >
				radius + other->navigationAvoidanceRadius() + 4.f * speed;
	}), neighbors.end());
	if (neighbors.empty())
	{
		blockedTicks_ = 0;
		avoidanceWaypoint_ = -1;
		return false;
	}
	trackAvoidanceProgress(from);

	// 微小步进也要检查避让；容差不能大到允许角色每 Tick 继续向内重叠。
	const float separationTolerance = std::min(0.0001f, speed * 0.1f);
	auto clear = [&](const Position3D& end) {
		const auto step = end - from;
		const float lengthSq = step.x * step.x + step.z * step.z;
		for (auto* other : neighbors)
		{
			const auto offset = other->position() - from;
			const float dot = offset.x * step.x + offset.z * step.z;
			const float t = lengthSq > 0.f ? std::clamp(dot / lengthSq, 0.f, 1.f) : 0.f;
			const float limit = std::min(radius + other->navigationAvoidanceRadius(), std::hypot(offset.x, offset.z));
			// 已经重叠的实体可以向外分开，但这一步不能进一步缩小间距。
			if (std::hypot(offset.x - step.x * t, offset.z - step.z * t) + separationTolerance < limit)
				return false;
		}
		return true;
	};

	constexpr size_t maxSamples = 8;
	const auto sampleCount = std::min(neighbors.size(), maxSamples);
	std::partial_sort(neighbors.begin(), neighbors.begin() + sampleCount, neighbors.end(),
		[&](Entity* a, Entity* b) {
			const float da = (a->position() - from).squaredLength();
			const float db = (b->position() - from).squaredLength();
			return da == db ? a->id() < b->id() : da < db;
		});
	// 移动控制器在主线程串行运行。只在附近有避让对象时分配采样缓冲。
	static thread_local const auto query = [] {
		std::unique_ptr<dtObstacleAvoidanceQuery, decltype(&dtFreeObstacleAvoidanceQuery)> value(
			dtAllocObstacleAvoidanceQuery(), dtFreeObstacleAvoidanceQuery);
		if (value && !value->init(static_cast<int>(maxSamples), 1))
			value.reset();
		return value;
	}();
	const bool originalClear = clear(to);
	if (query)
	{
		query->reset();
		const float idle[] = {0.f, 0.f, 0.f};
		for (size_t i = 0; i < sampleCount; ++i)
		{
			const auto& p = neighbors[i]->position();
			const float position[] = {p.x, p.y, p.z};
			query->addCircle(position, neighbors[i]->navigationAvoidanceRadius(), idle, idle);
		}
		const dtObstacleAvoidanceParams params{0.4f, 2.f, 0.f, 0.9f, 2.5f, 4.f, 0, 7, 2, 4};
		const float position[] = {from.x, from.y, from.z};
		const float wanted[] = {desired.x, 0.f, desired.z};
		float sampled[3]{};
		query->sampleVelocityAdaptive(position, radius, speed, idle, wanted, sampled, &params);
		auto* mesh = static_cast<NavMeshHandle*>(handle.get());
		auto poly = mesh->findNearestPoly(layer_, from, nullptr);
		Position3D adjusted;
		if (poly && mesh->moveAlongSurface(layer_, poly, from,
			Position3D(from.x + sampled[0], to.y, from.z + sampled[2]), adjusted) &&
			adjusted != from && clear(adjusted))
		{
			// 临近目标且原步进安全时，保留精确到达与回调行为。
			const auto& target = useDetour_ ? straightPath_.back() : destPos_;
			if (originalClear && (path_.result == NavMeshPath::Result::Partial ? shouldStopDetour(to) :
				(to - target).squaredLength() <= distance_ * distance_ + 0.000001f))
				return false;
			to = adjusted;
			return true;
		}
	}
	if (originalClear)
		return false;
	to = from;
	return true;
}

bool NavigateHandler::updateDetour(bool deleteOnFinish)
{
	if (isDestroyed_)
	{
		if (deleteOnFinish)
			delete this;
		return false;
	}

	if (!pController_ || !pController_->pEntity())
	{
		requestMoveFailure();
		if (deleteOnFinish)
			delete this;
		return false;
	}

	Entity* pEntity = pController_->pEntity();
	Py_INCREF(pEntity);
	Position3D currentPosition = pEntity->position();
	Position3D oldPosition = currentPosition;
	pEntity->isOnNavigate(true);
	const auto requestRevision = navigationRequestRevision_;

	// 只有实际位移才清零。重算成功并不代表角色已经从卡住的位置走出来。
	const auto retryWithoutProgress = [&]()
	{
		const bool retry = ++retryCount_ <= 5;
		if (!retry)
			requestMoveFailure();
		Py_DECREF(pEntity);
		if (!retry && deleteOnFinish)
			delete this;
		return retry;
	};

	Space* pSpace = Spaces::findSpace(pEntity->spaceID());
	if (pSpace == NULL || !pSpace->isGood())
	{
		requestMoveFailure();
		Py_DECREF(pEntity);
		if (deleteOnFinish)
			delete this;
		return false;
	}

	if (pSpace->isGeometryLoading())
	{
		Py_DECREF(pEntity);
		return true;
	}

	NavigationHandlePtr currentNavHandle = pSpace->pNavHandle();
	auto* mesh = currentNavHandle && currentNavHandle->type() == NavigationHandle::NAV_MESH ?
		static_cast<NavMeshHandle*>(currentNavHandle.get()) : nullptr;
	const auto* cache = mesh ? mesh->tileCache(layer_) : nullptr;
	if (cache && navHandle_.get() == currentNavHandle.get() && meshRevision_ != cache->revision())
	{
		meshRevision_ = cache->revision();
		if (path_.result != NavMeshPath::Result::Failed && !mesh->isPathCurrent(layer_, path_.polygons, path_.currentPolygon))
		{
			invalidateDetourPath();
			retryCount_ = 0;
		}
		else if (path_.result == NavMeshPath::Result::Partial)
		{
			// 通道可能在走廊以外重新打开。合并多次无关 Tile 更新，抵达边界时只补查一次。
			recheckPartialPath_ = true;
		}
	}
	if (navHandle_.get() != currentNavHandle.get())
	{
		// Space 重载或切换 NavMesh 后，旧 polyRef 不能继续用于 Detour corridor。
		// After a Space reload or NavMesh switch, stale polyRef must not remain in the corridor.
		navHandle_.clear();
		invalidateDetourPath();
		retryCount_ = 0;
	}

	if (path_.result == NavMeshPath::Result::Failed && !buildDetourPath(currentPosition))
		return retryWithoutProgress();

	const auto finishDetour = [&](const Position3D& position)
	{
		if (!isDestroyed_ && recheckPartialPath_)
		{
			invalidateDetourPath();
			if (!buildDetourPath(position))
				return retryWithoutProgress();
			if (!shouldStopDetour(position))
			{
				Py_DECREF(pEntity);
				return true;
			}
		}
		if (!isDestroyed_)
		{
			if (path_.result == NavMeshPath::Result::Partial)
				requestMoveFailure();
			else
				requestMoveOver(position);
		}
		Py_DECREF(pEntity);
		if (deleteOnFinish)
			delete this;
		return false;
	};
	if (shouldStopDetour(currentPosition))
		return finishDetour(currentPosition);

	Position3D moveTarget = currentPosition;
	float remainingLookAhead = lookAheadDistance_;
	const int cornerPathIndex = currentPathIndex_;
	int pathIndex = currentPathIndex_;
	while (pathIndex < (int)straightPath_.size() && remainingLookAhead > 0.f)
	{
		Vector3 segment = straightPath_[pathIndex] - moveTarget;
		float segmentLength = segment.length();
		if (segmentLength > remainingLookAhead)
		{
			segment *= 1.f / segmentLength;
			moveTarget += segment * remainingLookAhead;
			break;
		}

		moveTarget = straightPath_[pathIndex];
		remainingLookAhead -= segmentLength;
		++pathIndex;
	}

	// 前视距离可以先看到终点，仍需逐 Tick 走完剩余距离。
	currentPathIndex_ = std::min(pathIndex, static_cast<int>(straightPath_.size()) - 1);
	Vector3 movement = moveTarget - currentPosition;
	float movementLength = movement.length();
	if (movementLength <= arrivalTolerance)
	{
		if (currentPathIndex_ + 1 < static_cast<int>(straightPath_.size()))
			++currentPathIndex_;
		else
			invalidateDetourPath();
		return retryWithoutProgress();
	}

	movement *= 1.f / movementLength;
	float stepDistance = std::min(velocity_, movementLength);
	if (maxMoveDistance_ > 0.f)
		stepDistance = std::min(stepDistance, maxMoveDistance_);
	movement *= stepDistance;

	NavMeshHandle* pNavMesh = static_cast<NavMeshHandle*>(navHandle_.get());
	auto& polyRef = path_.currentPolygon;
	if (polyRef == NavMeshHandle::INVALID_NAVMESH_POLYREF)
	{
		invalidateDetourPath();
		return retryWithoutProgress();
	}

	Position3D nextPosition;
	if (!pNavMesh->moveAlongSurface(layer_, polyRef, currentPosition,
		currentPosition + movement, nextPosition))
	{
		invalidateDetourPath();
		return retryWithoutProgress();
	}

	if (nextPosition == currentPosition &&
		cornerPathIndex < (int)straightPath_.size())
	{
		// 前视目标可能越过拐角并撞到障碍边界；先尝试当前拐点，
		// 避免每 tick 重复向同一条被阻挡的前视线投影。
		// Look-ahead can cross a corner and project to the obstacle boundary;
		// try the current corner first so subsequent ticks can leave the corner.
		Vector3 cornerMovement = straightPath_[cornerPathIndex] - currentPosition;
		const float cornerLength = cornerMovement.length();
		if (cornerLength > arrivalTolerance)
		{
			cornerMovement *= 1.f / cornerLength;
			float cornerStepDistance = std::min(velocity_, cornerLength);
			if (maxMoveDistance_ > 0.f)
				cornerStepDistance = std::min(cornerStepDistance, maxMoveDistance_);
			cornerMovement *= cornerStepDistance;

			dtPolyRef cornerPolyRef = polyRef;
			Position3D cornerPosition;
			if (pNavMesh->moveAlongSurface(layer_, cornerPolyRef, currentPosition,
				currentPosition + cornerMovement, cornerPosition) &&
				cornerPosition != currentPosition)
			{
				polyRef = cornerPolyRef;
				currentPathIndex_ = cornerPathIndex;
				nextPosition = cornerPosition;
				movement = cornerMovement;
			}
		}
	}

	if (adjustNavigationStep(*pEntity, currentPosition, nextPosition))
	{
		polyRef = pNavMesh->findNearestPoly(layer_, nextPosition, nullptr);
		currentPathIndex_ = cornerPathIndex;
		movement = nextPosition - currentPosition;
		if (nextPosition == currentPosition)
		{
			Py_DECREF(pEntity);
			return true;
		}
	}
	float groundHeight = nextPosition.y;
	// 多边形边界上的高度查询可能瞬时失败，但 moveAlongSurface 已经给出了合法的表面位置。
	// 老版 Nex 会保留 Detour 返回的 Y 并继续提交本 Tick 位移；若在这里重建路径，
	// 尖锐转角会反复回到同一个 funnel 起点，表现为没有 onMoveFailure 的原地卡顿。
	// Height lookup can transiently fail on a polygon boundary even though moveAlongSurface
	// returned a valid surface position. Preserve that Y value so the entity can leave the corner.
	if (pNavMesh->getPolyHeight(layer_, polyRef, nextPosition, groundHeight))
		nextPosition.y = groundHeight;

	if (nextPosition == currentPosition)
	{
		// Detour may report success without progress exactly at a corner. Keep the
		// current path context and advance one waypoint before rebuilding.
		if (currentPathIndex_ + 1 < (int)straightPath_.size())
			++currentPathIndex_;
		else
			invalidateDetourPath();

		return retryWithoutProgress();
	}

	retryCount_ = 0;
	Direction3D direction = pEntity->direction();
	if (faceMovement_ && (movement.x != 0.f || movement.z != 0.f))
		direction.yaw(movement.yaw());

	// Detour 已确认坐标发生变化，保留小于 Entity 默认过滤阈值的步进。
	if (!isDestroyed_)
		pEntity->setPositionAndDirection(nextPosition, direction, true);
	if (!isDestroyed_)
		pEntity->isOnGround(true);
	if (!isDestroyed_ && requestRevision == navigationRequestRevision_)
		pEntity->onMove(pController_->id(), layer_, oldPosition, pyuserarg_);

	// 回调可能复用控制器；新请求从下一 Tick 开始独立判断是否到达。
	if (isDestroyed_ || (requestRevision == navigationRequestRevision_ && shouldStopDetour(nextPosition)))
		return finishDetour(nextPosition);

	Py_DECREF(pEntity);
	return true;
}

//-------------------------------------------------------------------------------------
bool NavigateHandler::update()
{
	if (!isDestroyed_ && pController_ && pController_->pEntity())
	{
		auto* entity = pController_->pEntity();
		auto* space = Spaces::findSpace(entity->spaceID());
		if ((tracksGeometry_ && space && geometryLoadGeneration_ != space->geometryLoadGeneration()) ||
			(entity->navigationAvoidanceRadius() > 0.f && blockedTicks_ >= 5u * g_kbeSrvConfig.gameUpdateHertz()))
		{
			requestMoveFailure();
			delete this;
			return false;
		}
		// accelerate 可改变运行中的速度。暂停时保留控制器和路径，两种寻路都能恢复。
		if (velocity_ <= 0.f || !std::isfinite(velocity_))
			return true;
	}
	if (useDetour_)
		return updateDetour(true);

	if (isDestroyed_ || !pController_ || !pController_->pEntity())
		return MoveToPointHandler::update();
	if (paths_ && !navHandle_)
		return MoveToPointHandler::update();
	auto* entity = pController_->pEntity();
	auto* space = Spaces::findSpace(entity->spaceID());
	if (!paths_ && space && space->isGeometryLoading())
		return true;
	auto handle = space ? space->pNavHandle() : NavigationHandlePtr();
	auto* mesh = handle && handle->type() == NavigationHandle::NAV_MESH ?
		static_cast<NavMeshHandle*>(handle.get()) : nullptr;
	const auto* cache = mesh ? mesh->tileCache(layer_) : nullptr;
	const bool pathChanged = cache && navHandle_.get() == handle.get() &&
		meshRevision_ != cache->revision() && !mesh->isPathCurrent(layer_, path_.polygons);
	if (!paths_ || pathChanged ||
		(navHandle_ && navHandle_.get() != handle.get()))
	{
		auto path = VECTOR_POS3D_PTR(new std::vector<Position3D>());
		if (!entity->navigatePathPoints(*path, finalDestination_, maxSearchDistance_, layer_, &path_))
		{
			requestMoveFailure();
			delete this;
			return false;
		}
		destPosIdx_ = 0;
		if (path->empty())
			path->push_back(entity->position());
		destPos_ = (*path)[destPosIdx_++];
		paths_ = path;
		geometryLoadGeneration_ = space->geometryLoadGeneration();
		tracksGeometry_ = true;
	}
	if (cache)
	{
		navHandle_ = handle;
		meshRevision_ = cache->revision();
	}
	return MoveToPointHandler::update();
}

//-------------------------------------------------------------------------------------
}

