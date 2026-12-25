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

#include "navigation_mesh_handle.h"	
#include "navigation/navigation.h"
#include "navigation_tile_cache.h"
#include "common/memorystream.h"
#include "resmgr/resmgr.h"
#include "thread/threadguard.h"
#include "math/math.h"

#include <cfloat>
#include <algorithm>

namespace KBEngine{

namespace {
constexpr int queryMaxNodes = 1024;
}

// Returns a random number [0..1)
static float frand()
{
//	return ((float)(rand() & 0xffff)/(float)0xffff);
	return (float)rand()/(float)RAND_MAX;
}

// 先用 tile 包围盒剔除不可能命中的区域，避免每条射线扫描全部 detail triangle。
// Reject tiles by bounds first so each ray does not scan every detail triangle.
static bool overlapSegmentAABB(const float* start, const float* end, const float* boundsMin, const float* boundsMax)
{
	const float epsilon = 0.001f;
	for (int axis = 0; axis < 3; ++axis)
	{
		const float segmentMin = dtMin(start[axis], end[axis]) - epsilon;
		const float segmentMax = dtMax(start[axis], end[axis]) + epsilon;
		if (segmentMax < boundsMin[axis] || segmentMin > boundsMax[axis])
			return false;
	}

	return true;
}

// Detour raycast 描述导航平面内移动；检测 detail mesh 可补齐斜射线和垂直射线。
// Detour raycast describes planar navigation; detail geometry adds sloped and vertical rays.
static bool intersectSegmentTriangle(const float* start, const float* end, const float* vertex0,
	const float* vertex1, const float* vertex2, float& distanceRatio)
{
	const float epsilon = 0.000001f;
	float direction[3], edge1[3], edge2[3], perpendicular[3], startOffset[3], cross[3];
	dtVsub(direction, end, start);
	dtVsub(edge1, vertex1, vertex0);
	dtVsub(edge2, vertex2, vertex0);
	dtVcross(perpendicular, direction, edge2);

	const float determinant = dtVdot(edge1, perpendicular);
	if (fabsf(determinant) < epsilon)
		return false;

	const float inverseDeterminant = 1.0f / determinant;
	dtVsub(startOffset, start, vertex0);
	const float u = dtVdot(startOffset, perpendicular) * inverseDeterminant;
	if (u < -epsilon || u > 1.0f + epsilon)
		return false;

	dtVcross(cross, startOffset, edge1);
	const float v = dtVdot(direction, cross) * inverseDeterminant;
	if (v < -epsilon || u + v > 1.0f + epsilon)
		return false;

	distanceRatio = dtVdot(edge2, cross) * inverseDeterminant;
	return distanceRatio >= -epsilon && distanceRatio <= 1.0f + epsilon;
}

static const float* getDetailTriangleVertex(const dtMeshTile* tile, const dtPoly* polygon,
	const dtPolyDetail* detail, unsigned char vertexIndex)
{
	if (vertexIndex < polygon->vertCount)
		return tile->verts ? &tile->verts[polygon->verts[vertexIndex] * 3] : NULL;

	return tile->detailVerts ?
		&tile->detailVerts[(detail->vertBase + vertexIndex - polygon->vertCount) * 3] : NULL;
}

static bool passesDefaultQueryFilter(const dtQueryFilter& filter, const dtPoly* polygon)
{
	return (polygon->flags & filter.getIncludeFlags()) != 0 &&
		(polygon->flags & filter.getExcludeFlags()) == 0;
}

static bool raycastNavmeshGeometry(const dtNavMesh* navmesh, const float* start, const float* end,
	const dtQueryFilter& filter, float* hitPoint)
{
	float nearestDistanceRatio = FLT_MAX;
	bool found = false;

	for (int tileIndex = 0; tileIndex < navmesh->getMaxTiles(); ++tileIndex)
	{
		const dtMeshTile* tile = navmesh->getTile(tileIndex);
		if (!tile || !tile->header || !tile->detailMeshes || !tile->detailTris ||
			!overlapSegmentAABB(start, end, tile->header->bmin, tile->header->bmax))
		{
			continue;
		}

		for (int polygonIndex = 0; polygonIndex < tile->header->polyCount; ++polygonIndex)
		{
			const dtPoly* polygon = &tile->polys[polygonIndex];
			if (polygon->getType() != DT_POLYTYPE_GROUND || !passesDefaultQueryFilter(filter, polygon))
				continue;

			const dtPolyDetail* detail = &tile->detailMeshes[polygonIndex];
			for (int triangleIndex = 0; triangleIndex < detail->triCount; ++triangleIndex)
			{
				const unsigned char* triangle = &tile->detailTris[(detail->triBase + triangleIndex) * 4];
				const float* vertex0 = getDetailTriangleVertex(tile, polygon, detail, triangle[0]);
				const float* vertex1 = getDetailTriangleVertex(tile, polygon, detail, triangle[1]);
				const float* vertex2 = getDetailTriangleVertex(tile, polygon, detail, triangle[2]);
				if (!vertex0 || !vertex1 || !vertex2)
					continue;

				float distanceRatio = 0.0f;
				if (intersectSegmentTriangle(start, end, vertex0, vertex1, vertex2, distanceRatio) &&
					distanceRatio < nearestDistanceRatio)
				{
					nearestDistanceRatio = dtClamp(distanceRatio, 0.0f, 1.0f);
					found = true;
				}
			}
		}
	}

	if (!found)
		return false;

	hitPoint[0] = start[0] + (end[0] - start[0]) * nearestDistanceRatio;
	hitPoint[1] = start[1] + (end[1] - start[1]) * nearestDistanceRatio;
	hitPoint[2] = start[2] + (end[2] - start[2]) * nearestDistanceRatio;
	return true;
}

//-------------------------------------------------------------------------------------
NavMeshHandle::NavMeshHandle():
NavigationHandle(),
navmeshLayer()
{
}

//-------------------------------------------------------------------------------------
NavMeshHandle::~NavMeshHandle()
{
	std::map<int, NavmeshLayer>::iterator iter = navmeshLayer.begin();
	for(; iter != navmeshLayer.end(); ++iter)
	{
		dtFreeNavMeshQuery(iter->second.pNavmeshQuery);
		dtFreeNavMesh(iter->second.pNavmesh);
	}
	
	DEBUG_MSG(fmt::format("NavMeshHandle::~NavMeshHandle(): ({}) is destroyed!\n", resPath));
}

//-------------------------------------------------------------------------------------
int NavMeshHandle::findStraightPath(int layer, const Position3D& start, const Position3D& end, std::vector<Position3D>& paths)
{
	return findStraightPath(layer, start, end, 2.f, paths);
}

//-------------------------------------------------------------------------------------
int NavMeshHandle::findStraightPath(int layer, const Position3D& start, const Position3D& end,
	float maxSearchDistance, std::vector<Position3D>& paths)
{
	return findStraightPath(layer, start, end, maxSearchDistance, paths, nullptr);
}

int NavMeshHandle::findStraightPath(int layer, const Position3D& start, const Position3D& end,
	float maxSearchDistance, std::vector<Position3D>& paths, NavMeshPath* path)
{
	if (path)
		path->clear();

	std::map<int, NavmeshLayer>::iterator iter = navmeshLayer.find(layer);
	if(iter == navmeshLayer.end())
	{
		ERROR_MSG(fmt::format("NavMeshHandle::findStraightPath: not found layer({})\n",  layer));
		return NAV_ERROR;
	}

	dtNavMeshQuery* navmeshQuery = iter->second.pNavmeshQuery;

	float spos[3];
	spos[0] = start.x;
	spos[1] = start.y;
	spos[2] = start.z;

	float epos[3];
	epos[0] = end.x;
	epos[1] = end.y;
	epos[2] = end.z;

	dtQueryFilter filter;
	filter.setIncludeFlags(0xffff);
	filter.setExcludeFlags(0);

	// Keep the historical 2m projection radius when callers pass a non-positive value.
	// 调用方未设置有效距离时保留历史 2 米投影范围，避免改变旧接口行为。
	const float searchDistance = maxSearchDistance > 0.f ? maxSearchDistance : 2.f;
	const float extents[3] = {searchDistance, 4.f, searchDistance};

	dtPolyRef startRef = INVALID_NAVMESH_POLYREF;
	dtPolyRef endRef = INVALID_NAVMESH_POLYREF;

	float startNearestPt[3] = {0.f, 0.f, 0.f};
	float endNearestPt[3] = {0.f, 0.f, 0.f};
	const dtStatus startStatus = navmeshQuery->findNearestPoly(spos, extents, &filter, &startRef, startNearestPt);
	const dtStatus endStatus = navmeshQuery->findNearestPoly(epos, extents, &filter, &endRef, endNearestPt);

	if (dtStatusFailed(startStatus) || dtStatusFailed(endStatus) || !startRef || !endRef)
	{
		ERROR_MSG(fmt::format("NavMeshHandle::findStraightPath({2}): Could not find any nearby poly's ({0}, {1})\n", startRef, endRef, resPath));
		return NAV_ERROR_NEARESTPOLY;
	}

	dtPolyRef polys[queryMaxNodes];
	int npolys = 0;
	float straightPath[(queryMaxNodes + 2) * 3];
	int nstraightPath = 0;

	const dtStatus pathStatus = navmeshQuery->findPath(startRef, endRef, startNearestPt, endNearestPt,
		&filter, polys, &npolys, queryMaxNodes);
	if (dtStatusFailed(pathStatus))
		return NAV_ERROR;
	if (!npolys || dtStatusDetail(pathStatus, DT_BUFFER_TOO_SMALL))
		return dtStatusDetail(pathStatus, DT_OUT_OF_NODES) ? NAV_ERROR_SEARCH_BUDGET : NAV_ERROR;

	const bool partial = polys[npolys - 1] != endRef;
	if (partial)
	{
		// 搜索预算耗尽也可能带有 DT_PARTIAL_RESULT，此时不能把搜索中断处当作可达边界。
		if (dtStatusDetail(pathStatus, DT_OUT_OF_NODES))
			return NAV_ERROR_SEARCH_BUDGET;
		if (!path || path->policy != NavMeshPath::Policy::AllowPartial ||
			!dtStatusDetail(pathStatus, DT_PARTIAL_RESULT))
			return NAV_ERROR;

		// 在最后一个可达面上取点，保留该面的高度，避免跨楼层追逐不可达的原目标。
		float reachableEnd[3];
		if (dtStatusFailed(navmeshQuery->closestPointOnPoly(polys[npolys - 1], endNearestPt, reachableEnd, nullptr)))
			return NAV_ERROR;
		dtVcopy(endNearestPt, reachableEnd);
	}

	// 给终点和 Detour 的满缓冲区判断留空间。
	const dtStatus straightPathStatus = navmeshQuery->findStraightPath(startNearestPt, endNearestPt,
		polys, npolys, straightPath, nullptr, nullptr, &nstraightPath, npolys + 2);
	if (dtStatusFailed(straightPathStatus) || !nstraightPath ||
		dtStatusDetail(straightPathStatus, DT_BUFFER_TOO_SMALL | DT_PARTIAL_RESULT))
		return NAV_ERROR;

	if (path)
	{
		path->result = partial ? NavMeshPath::Result::Partial : NavMeshPath::Result::Complete;
		path->currentPolygon = startRef;
		// 静态网格只需起始引用。Tile 可能更新时才保留整条走廊用于失效检查。
		if (tileCache(layer))
			path->polygons.assign(polys, polys + npolys);
	}
	for (int i = 0; i < nstraightPath * 3; i += 3)
		paths.emplace_back(straightPath[i], straightPath[i + 1], straightPath[i + 2]);
	return nstraightPath;
}

bool NavMeshHandle::isPathCurrent(int layer, const std::vector<dtPolyRef>& polygons, dtPolyRef current) const
{
	const auto* mesh = navmeshLayer.at(layer).pNavmesh;
	return (!current || mesh->isValidPolyRef(current)) &&
		std::all_of(polygons.begin(), polygons.end(), [mesh](dtPolyRef ref) { return mesh->isValidPolyRef(ref); });
}

//-------------------------------------------------------------------------------------
int NavMeshHandle::findRandomPointAroundCircle(int layer, const Position3D& centerPos,
	std::vector<Position3D>& points, uint32 max_points, float maxRadius)
{
	std::map<int, NavmeshLayer>::iterator iter = navmeshLayer.find(layer);
	if (iter == navmeshLayer.end())
	{
		ERROR_MSG(fmt::format("NavMeshHandle::findRandomPointAroundCircle: not found layer({})\n", layer));
		return NAV_ERROR;
	}

	dtNavMeshQuery* navmeshQuery = iter->second.pNavmeshQuery;

	dtQueryFilter filter;
	filter.setIncludeFlags(0xffff);
	filter.setExcludeFlags(0);

	if (maxRadius <= 0.0001f)
	{
		Position3D currpos;

		for (uint32 i = 0; i < max_points; i++)
		{
			float pt[3];
			dtPolyRef ref;
			dtStatus status = navmeshQuery->findRandomPoint(&filter, frand, &ref, pt);

			if (dtStatusSucceed(status))
			{
				currpos.x = pt[0];
				currpos.y = pt[1];
				currpos.z = pt[2];

				points.push_back(currpos);
			}
		}

		return (int)points.size();
	}

	const float extents[3] = { 2.f, 4.f, 2.f };

	dtPolyRef startRef = INVALID_NAVMESH_POLYREF;

	float spos[3];
	spos[0] = centerPos.x;
	spos[1] = centerPos.y;
	spos[2] = centerPos.z;

	float startNearestPt[3];
	navmeshQuery->findNearestPoly(spos, extents, &filter, &startRef, startNearestPt);

	if (!startRef)
	{
		ERROR_MSG(fmt::format("NavMeshHandle::findRandomPointAroundCircle({1}): Could not find any nearby poly's ({0})\n", startRef, resPath));
		return NAV_ERROR_NEARESTPOLY;
	}

	const float squareSize = (float)maxRadius;
	float squareVerts[12] = {
		spos[0] - squareSize, spos[1], spos[2] + squareSize,\
		spos[0] + squareSize, spos[1], spos[2] + squareSize,\
		spos[0] + squareSize, spos[1], spos[2] - squareSize,\
		spos[0] - squareSize, spos[1], spos[2] - squareSize,\
	};

	static const int maxResult = 32;
	dtPolyRef polyRefs[maxResult];
	dtPolyRef parentPolyRefs[maxResult];
	int polyCount = 0;
	float cost[maxResult];

	navmeshQuery->findPolysAroundShape(startRef, squareVerts, 4, &filter, polyRefs, parentPolyRefs, cost, &polyCount, maxResult);

	if (polyCount == 0)
	{
		return (int)points.size();
	}

	float* allPolyAreas = new float[polyCount]();
	Position3D currpos;
	const float radiusSquared = maxRadius * maxRadius;
	// 外接正方形的四角会落在圆外，限制补采次数以约束单次查询耗时。
	const uint64 maxAttempts = uint64(max_points) * 2;
	uint32 accepted = 0;
	for (uint64 time = 0; time < maxAttempts && accepted < max_points; ++time)
	{
		const dtMeshTile* randomTile = 0;
		const dtPoly* randomPoly = 0;
		dtPolyRef randomPolyRef = 0;
		float areaSum = 0.0f;

		for (int i = 0; i < polyCount; i++)
		{
			float polyArea = 0.0f;

			if (time == 0)
			{
				const dtMeshTile* tile = 0;
				const dtPoly* poly = 0;
				dtPolyRef ref = polyRefs[i];
				navmeshQuery->getAttachedNavMesh()->getTileAndPolyByRefUnsafe(ref, &tile, &poly);

				if (poly->getType() != DT_POLYTYPE_GROUND) continue;

				// Place random locations on on ground.
				if (poly->getType() == DT_POLYTYPE_GROUND)
				{
					// Calc area of the polygon.
					for (int j = 2; j < poly->vertCount; ++j)
					{
						const float* va = &tile->verts[poly->verts[0] * 3];
						const float* vb = &tile->verts[poly->verts[j - 1] * 3];
						const float* vc = &tile->verts[poly->verts[j] * 3];
						polyArea += dtTriArea2D(va, vb, vc);
					}

					allPolyAreas[i] = polyArea;
					areaSum += polyArea;
					const float u = frand();

					if (u*areaSum <= polyArea)
					{
						randomTile = tile;
						randomPoly = poly;
						randomPolyRef = ref;
					}
				}
			}
			else
			{
				// Choose random polygon weighted by area, using reservoi sampling.
				areaSum += allPolyAreas[i];
				const float u = frand();

				if (u*areaSum <= allPolyAreas[i])
				{
					const dtMeshTile* tile = 0;
					const dtPoly* poly = 0;
					dtPolyRef ref = polyRefs[i];
					navmeshQuery->getAttachedNavMesh()->getTileAndPolyByRefUnsafe(ref, &tile, &poly);

					if (poly->getType() != DT_POLYTYPE_GROUND) continue;

					randomTile = tile;
					randomPoly = poly;
					randomPolyRef = ref;
				}
			}
		}

		// Randomly pick point on polygon.
		dtPolyRef randomRef = INVALID_NAVMESH_POLYREF;
		const float* v = &randomTile->verts[randomPoly->verts[0] * 3];
		float verts[3 * DT_VERTS_PER_POLYGON];
		float areas[DT_VERTS_PER_POLYGON + 4];
		dtVcopy(&verts[0 * 3], v);

		for (int j = 1; j < randomPoly->vertCount; ++j)
		{
			v = &randomTile->verts[randomPoly->verts[j] * 3];
			dtVcopy(&verts[j * 3], v);
		}

		float overlapPolyVerts[(DT_VERTS_PER_POLYGON + 4) * 3];
		int nOverlapPolyVerts = 0;

		getOverlapPolyPoly2D(squareVerts, 4, verts, randomPoly->vertCount, overlapPolyVerts, &nOverlapPolyVerts);

		if (nOverlapPolyVerts <= 0)
		{
			delete[] allPolyAreas;
			return (int)points.size();
		}

		const float s = frand();
		const float t = frand();
		float pt[3];
		dtRandomPointInConvexPoly(overlapPolyVerts, nOverlapPolyVerts, areas, s, t, pt);

		float h = 0.0f;
		dtStatus status = navmeshQuery->getPolyHeight(randomPolyRef, pt, &h);

		if (dtStatusFailed(status))
		{
			delete[] allPolyAreas;
			return (int)points.size();
		}

		pt[1] = h;
		randomRef = randomPolyRef;

		if (randomRef)
		{
			currpos.x = pt[0];
			currpos.y = pt[1];
			currpos.z = pt[2];

			const float dx = centerPos.x - currpos.x;
			const float dz = centerPos.z - currpos.z;
			if (dx * dx + dz * dz > radiusSquared)
				continue;

			points.push_back(currpos);
			++accepted;
		}
	}

	delete[] allPolyAreas;

	return (int)points.size();
}

//-------------------------------------------------------------------------------------
int NavMeshHandle::raycast(int layer, const Position3D& start, const Position3D& end, std::vector<Position3D>& hitPointVec)
{
	const float spos[] = {start.x, start.y, start.z};
	const float epos[] = {end.x, end.y, end.z};
	std::map<int, NavmeshLayer>::iterator iter = navmeshLayer.find(layer);
	if(iter == navmeshLayer.end())
	{
		ERROR_MSG(fmt::format("NavMeshHandle::raycast: not found layer({})\n",  layer));
		return NAV_ERROR;
	}

	dtNavMeshQuery* navmeshQuery = iter->second.pNavmeshQuery;

	float hitPoint[3];

	dtQueryFilter filter;
	filter.setIncludeFlags(0xffff);
	filter.setExcludeFlags(0);

	if (raycastNavmeshGeometry(iter->second.pNavmesh, spos, epos, filter, hitPoint))
	{
		hitPointVec.push_back(Position3D(hitPoint[0], hitPoint[1], hitPoint[2]));
		return 1;
	}

	const float extents[3] = {2.f, 4.f, 2.f};

	dtPolyRef startRef = INVALID_NAVMESH_POLYREF;

	float nearestPt[3];
	navmeshQuery->findNearestPoly(spos, extents, &filter, &startRef, nearestPt);

	if (!startRef)
	{
		return NAV_ERROR_NEARESTPOLY;
	}

	float t = 0;
	float hitNormal[3];
	memset(hitNormal, 0, sizeof(hitNormal));

	dtPolyRef polys[MAX_POLYS];
	int npolys;

	navmeshQuery->raycast(startRef, spos, epos, &filter, &t, hitNormal, polys, &npolys, MAX_POLYS);

	if (t > 1)
	{
		// no hit
		return NAV_ERROR;
	}
	else
	{
		// Hit
		hitPoint[0] = spos[0] + (epos[0] - spos[0]) * t;
		hitPoint[1] = spos[1] + (epos[1] - spos[1]) * t;
		hitPoint[2] = spos[2] + (epos[2] - spos[2]) * t;
		if (npolys)
		{
			float h = 0;
			navmeshQuery->getPolyHeight(polys[npolys-1], hitPoint, &h);
			hitPoint[1] = h;
		}
	}
	
	hitPointVec.push_back(Position3D(hitPoint[0], hitPoint[1], hitPoint[2]));
	return 1;
}

//-------------------------------------------------------------------------------------
bool NavMeshHandle::getBounds(float& minimumX, float& minimumZ, float& maximumX, float& maximumZ) const
{
	bool found = false;
	for (std::map<int, NavmeshLayer>::const_iterator layerIter = navmeshLayer.begin();
		layerIter != navmeshLayer.end(); ++layerIter)
	{
		const dtNavMesh* navmesh = layerIter->second.pNavmesh;
		if (navmesh == NULL)
			continue;

		for (int tileIndex = 0; tileIndex < navmesh->getMaxTiles(); ++tileIndex)
		{
			const dtMeshTile* tile = navmesh->getTile(tileIndex);
			if (tile == NULL || tile->header == NULL)
				continue;

			const dtMeshHeader* header = tile->header;
			if (!found)
			{
				minimumX = header->bmin[0];
				minimumZ = header->bmin[2];
				maximumX = header->bmax[0];
				maximumZ = header->bmax[2];
				found = true;
			}
			else
			{
				minimumX = std::min(minimumX, header->bmin[0]);
				minimumZ = std::min(minimumZ, header->bmin[2]);
				maximumX = std::max(maximumX, header->bmax[0]);
				maximumZ = std::max(maximumZ, header->bmax[2]);
			}
		}
	}

	return found && maximumX > minimumX && maximumZ > minimumZ;
}

//-------------------------------------------------------------------------------------
uint32 NavMeshHandle::writeViewerSegments(MemoryStream& stream, uint32 maxSegments) const
{
	MemoryStream segments;
	uint32 segmentCount = 0;
	for (std::map<int, NavmeshLayer>::const_iterator layerIter = navmeshLayer.begin();
		layerIter != navmeshLayer.end() && segmentCount < maxSegments; ++layerIter)
	{
		const dtNavMesh* navmesh = layerIter->second.pNavmesh;
		if (navmesh == NULL)
			continue;

		for (int tileIndex = 0; tileIndex < navmesh->getMaxTiles() && segmentCount < maxSegments; ++tileIndex)
		{
			const dtMeshTile* tile = navmesh->getTile(tileIndex);
			if (tile == NULL || tile->header == NULL || tile->polys == NULL || tile->verts == NULL)
				continue;

			for (int polyIndex = 0; polyIndex < tile->header->polyCount && segmentCount < maxSegments; ++polyIndex)
			{
				const dtPoly& poly = tile->polys[polyIndex];
				if (poly.getType() != DT_POLYTYPE_GROUND)
					continue;

				for (int edgeIndex = 0; edgeIndex < poly.vertCount && segmentCount < maxSegments; ++edgeIndex)
				{
					// 只发送没有邻接多边形的外边界，避免把 Detour 内部三角剖分线当成地图轮廓。
					// Only boundary edges are exported so the viewer shows walkable outlines instead of internal triangulation.
					if (poly.neis[edgeIndex] != 0)
						continue;

					const int nextEdgeIndex = (edgeIndex + 1) % poly.vertCount;
					const float* start = &tile->verts[poly.verts[edgeIndex] * 3];
					const float* end = &tile->verts[poly.verts[nextEdgeIndex] * 3];
					segments << start[0] << start[2] << end[0] << end[2];
					++segmentCount;
				}
			}
		}
	}

	stream << segmentCount;
	stream.append(segments.data() + segments.rpos(), segments.length());
	return segmentCount;
}

//-------------------------------------------------------------------------------------
dtPolyRef NavMeshHandle::findNearestPoly(int layer, const Position3D& position, Position3D* nearestPoint)
{
	std::map<int, NavmeshLayer>::iterator iter = navmeshLayer.find(layer);
	if (iter == navmeshLayer.end())
		return INVALID_NAVMESH_POLYREF;

	dtQueryFilter filter;
	filter.setIncludeFlags(0xffff);
	filter.setExcludeFlags(0);

	const float point[3] = { position.x, position.y, position.z };
	const float extents[3] = { 2.f, 4.f, 2.f };
	float projectedPoint[3] = { position.x, position.y, position.z };
	dtPolyRef polygon = INVALID_NAVMESH_POLYREF;

	dtStatus status = iter->second.pNavmeshQuery->findNearestPoly(
		point, extents, &filter, &polygon, projectedPoint);

	if (dtStatusFailed(status) || polygon == INVALID_NAVMESH_POLYREF)
		return INVALID_NAVMESH_POLYREF;

	if (nearestPoint != NULL)
	{
		nearestPoint->x = projectedPoint[0];
		nearestPoint->y = projectedPoint[1];
		nearestPoint->z = projectedPoint[2];
	}

	return polygon;
}

//-------------------------------------------------------------------------------------
bool NavMeshHandle::moveAlongSurface(int layer, dtPolyRef& polygon, const Position3D& start,
	const Position3D& end, Position3D& result)
{
	if (polygon == INVALID_NAVMESH_POLYREF)
		return false;

	std::map<int, NavmeshLayer>::iterator iter = navmeshLayer.find(layer);
	if (iter == navmeshLayer.end())
		return false;

	dtQueryFilter filter;
	filter.setIncludeFlags(0xffff);
	filter.setExcludeFlags(0);

	const float startPoint[3] = { start.x, start.y, start.z };
	const float endPoint[3] = { end.x, end.y, end.z };
	float movedPoint[3] = { start.x, start.y, start.z };
	dtPolyRef visitedPolygons[16];
	int visitedCount = 0;

	dtStatus status = iter->second.pNavmeshQuery->moveAlongSurface(
		polygon, startPoint, endPoint, &filter, movedPoint,
		visitedPolygons, &visitedCount, 16);

	if (dtStatusFailed(status))
		return false;

	if (visitedCount > 0)
		polygon = visitedPolygons[visitedCount - 1];

	result.x = movedPoint[0];
	result.y = movedPoint[1];
	result.z = movedPoint[2];
	return true;
}

//-------------------------------------------------------------------------------------
bool NavMeshHandle::getPolyHeight(int layer, dtPolyRef polygon, const Position3D& position, float& height)
{
	if (polygon == INVALID_NAVMESH_POLYREF)
		return false;

	std::map<int, NavmeshLayer>::iterator iter = navmeshLayer.find(layer);
	if (iter == navmeshLayer.end())
		return false;

	const float point[3] = { position.x, position.y, position.z };
	float result = height;
	dtStatus status = iter->second.pNavmeshQuery->getPolyHeight(polygon, point, &result);
	if (dtStatusFailed(status))
		return false;

	height = result;
	return true;
}

//-------------------------------------------------------------------------------------
NavigationHandle* NavMeshHandle::create(std::string resPath, const std::map< int, std::string >& params)
{
	if(resPath == "")
		return NULL;
	
	NavMeshHandle* pNavMeshHandle = NULL;

	std::string path = resPath;
	path = Resmgr::getSingleton().matchPath(path);
	wchar_t* wpath = strutil::char2wchar(path.c_str());
	std::wstring wspath = wpath;
	free(wpath);

	if (NavigationTileCache::isPackage(path))
	{
		if (!params.empty())
			return nullptr;
		pNavMeshHandle = new NavMeshHandle();
		_create(0, resPath, path, pNavMeshHandle);
	}
	else if(params.size() == 0)
	{
		std::vector<std::wstring> results;
		// 加载器必须与 Navigation 的类型探测规则一致，否则会出现探测成功但句柄创建失败。
		// The loader must match Navigation's type detection or detection can succeed while handle creation fails.
		Resmgr::getSingleton().listPathRes(wspath, L"bin", results);

		if(results.size() == 0)
		{
			Resmgr::getSingleton().listPathRes(wspath, L"navmesh", results);
		}

		if(results.size() == 0)
		{
			ERROR_MSG(fmt::format("NavMeshHandle::create: path({}) not found navmesh.!\n", 
				Resmgr::getSingleton().matchRes(path)));

			return NULL;
		}

		pNavMeshHandle = new NavMeshHandle();
		std::vector<std::wstring>::iterator iter = results.begin();
		int layer = 0;
		
		for(; iter != results.end(); ++iter)
		{
			char* cpath = strutil::wchar2char((*iter).c_str());
			path = cpath;
			free(cpath);
			
			_create(layer++, resPath, path, pNavMeshHandle);
		}
	}
	else
	{
		pNavMeshHandle = new NavMeshHandle();
		std::map< int, std::string >::const_iterator iter = params.begin();

		for(; iter != params.end(); ++iter)
		{
			_create(iter->first, resPath, path + "/" + iter->second, pNavMeshHandle);
		}
	}

	// 文件存在不代表 Detour 数据有效，所有 layer 都失败时必须让上层获得明确失败。
	// File presence does not make Detour data valid; report failure when every layer fails to load.
	if(pNavMeshHandle->navmeshLayer.empty())
	{
		delete pNavMeshHandle;
		return NULL;
	}

	return pNavMeshHandle;
}

//-------------------------------------------------------------------------------------
static bool hasCompleteTileData(const uint8* data, size_t size)
{
	dtMeshHeader header;
	std::memcpy(&header, data, sizeof(header));
	if (header.magic != DT_NAVMESH_MAGIC || header.version != DT_NAVMESH_VERSION ||
		header.polyCount <= 0 || header.vertCount <= 0 || header.maxLinkCount <= 0 ||
		header.detailMeshCount < 0 || header.detailVertCount < 0 || header.detailTriCount < 0 ||
		header.bvNodeCount < 0 || header.offMeshConCount < 0 ||
		header.offMeshBase < 0 || header.offMeshBase > header.polyCount ||
		header.offMeshConCount > header.polyCount - header.offMeshBase)
		return false;
	// addTile 按头部计数拆分内部数组；必须先确认每段数据都在文件边界内。
	const auto aligned = [](int count, size_t width) {
		return (static_cast<uint64>(count) * width + 3) & ~uint64(3);
	};
	const auto expected = aligned(1, sizeof(dtMeshHeader)) +
		aligned(header.vertCount, 3 * sizeof(float)) + aligned(header.polyCount, sizeof(dtPoly)) +
		aligned(header.maxLinkCount, sizeof(dtLink)) + aligned(header.detailMeshCount, sizeof(dtPolyDetail)) +
		aligned(header.detailVertCount, 3 * sizeof(float)) + aligned(header.detailTriCount, 4) +
		aligned(header.bvNodeCount, sizeof(dtBVNode)) + aligned(header.offMeshConCount, sizeof(dtOffMeshConnection));
	return expected <= size;
}

template<typename NAVMESH_SET_HEADER>
dtNavMesh* tryReadNavmesh(const uint8* data, size_t readsize, const std::string& res, bool showlog)
{
	if (readsize < sizeof(NAVMESH_SET_HEADER))
	{
		if(showlog)
		{
			ERROR_MSG(fmt::format("NavMeshHandle::tryReadNavmesh: open({}), NavMeshSetHeader error!\n", 
				Resmgr::getSingleton().matchRes(res)));
		}

		return NULL;
	}
	
	size_t pos = 0;
	int size = 0;
	
	NAVMESH_SET_HEADER header;
	size = sizeof(NAVMESH_SET_HEADER);
	
	memcpy(&header, data, size);
	if (header.tileCount < 0 || header.tileCount > header.params.maxTiles ||
		header.params.maxTiles <= 0 || header.params.maxTiles > (1 << 20) ||
		header.params.maxPolys <= 0 || header.params.maxPolys > (1 << 22) ||
		!std::isfinite(header.params.tileWidth) || !std::isfinite(header.params.tileHeight) ||
		header.params.tileWidth <= 0 || header.params.tileHeight <= 0 ||
		static_cast<size_t>(header.tileCount) > (readsize - sizeof(header)) / sizeof(NavMeshTileHeader))
		return nullptr;

	if (header.version != NavMeshHandle::RCN_NAVMESH_VERSION)
	{
		if(showlog)
		{
			ERROR_MSG(fmt::format("NavMeshHandle::tryReadNavmesh: navmesh version({}) is not match({})!\n", 
				header.version, ((int)NavMeshHandle::RCN_NAVMESH_VERSION)));
		}
		
		return NULL;
	}

	dtNavMesh* mesh = dtAllocNavMesh();
	if (!mesh)
	{
		if(showlog)
		{
			ERROR_MSG("NavMeshHandle::tryReadNavmesh: dtAllocNavMesh is failed!\n");
		}
		
		return NULL;
	}

	dtStatus status = mesh->init(&header.params);
	if (dtStatusFailed(status))
	{
		if(showlog)
		{
			ERROR_MSG(fmt::format("NavMeshHandle::tryReadNavmesh: mesh init error({})!\n", status));
		}
		
		dtFreeNavMesh(mesh);
		return NULL;
	}

	// Read tiles.
	bool success = true;
	pos += size;

	for (int i = 0; i < header.tileCount; ++i)
	{
		NavMeshTileHeader tileHeader;
		size = sizeof(NavMeshTileHeader);
		if (readsize - pos < sizeof(tileHeader))
		{
			success = false;
			break;
		}

		memcpy(&tileHeader, &data[pos], size);
		pos += size;

		size = tileHeader.dataSize;
		if (!tileHeader.tileRef || size < static_cast<int>(sizeof(dtMeshHeader)) ||
			static_cast<size_t>(size) > readsize - pos || !hasCompleteTileData(data + pos, size))
		{
			success = false;
			status = DT_FAILURE + DT_INVALID_PARAM;
			break;
		}
		
		unsigned char* tileData = 
			(unsigned char*)dtAlloc(size, DT_ALLOC_PERM);

		if (!tileData)
		{
			success = false;
			status = DT_FAILURE + DT_OUT_OF_MEMORY;
			break;
		}
		memcpy(tileData, &data[pos], size);
		pos += size;

		status = mesh->addTile(tileData
			, size
			, DT_TILE_FREE_DATA
			, tileHeader.tileRef
			, 0);

		if (dtStatusFailed(status))
		{
			dtFree(tileData);
			success = false;
			break;
		}
	}
	
	if (!success)
	{
		if(showlog)
		{
			ERROR_MSG(fmt::format("NavMeshHandle::tryReadNavmesh:  error({})!\n", status));
		}
		
		dtFreeNavMesh(mesh);
		return NULL;
	}
	
	return mesh;
}

NavigationTileCache* NavMeshHandle::tileCache(int layer) const
{
	const auto found = tileCaches_.find(layer);
	return found == tileCaches_.end() ? nullptr : found->second.get();
}

void NavMeshHandle::updateTileCaches(thread::ThreadPool* pool, std::vector<NavigationObstacleChange>& changes)
{
	for (auto& entry : tileCaches_)
		entry.second->update(*navmeshLayer.at(entry.first).pNavmesh, entry.first, pool, changes);
}

std::size_t NavMeshHandle::pendingTileCacheUpdates() const
{
	std::size_t count = 0;
	for (const auto& entry : tileCaches_)
		count += entry.second->pendingUpdates();
	return count;
}

static dtNavMesh* loadLegacyMesh(const std::string& res)
{
	const std::unique_ptr<FILE, decltype(&fclose)> file(fopen(res.c_str(), "rb"), fclose);
	if (!file || fseek(file.get(), 0, SEEK_END) != 0)
	{
		ERROR_MSG(fmt::format("NavMeshHandle::create: cannot open {}\n", res));
		return nullptr;
	}
	const long size = ftell(file.get());
	if (size <= 0 || fseek(file.get(), 0, SEEK_SET) != 0)
		return nullptr;

	std::vector<uint8> data(static_cast<size_t>(size));
	if (fread(data.data(), 1, data.size(), file.get()) != data.size())
	{
		ERROR_MSG(fmt::format("NavMeshHandle::create: cannot read {}\n", res));
		return nullptr;
	}
	auto* mesh = tryReadNavmesh<NavMeshSetHeader>(data.data(), data.size(), res, false);
	return mesh ? mesh : tryReadNavmesh<NavMeshSetHeaderEx>(data.data(), data.size(), res, true);
}

bool NavMeshHandle::_create(int layer, const std::string& resPath, const std::string& res, NavMeshHandle* pNavMeshHandle)
{
	KBE_ASSERT(pNavMeshHandle);
	std::shared_ptr<NavigationTileCache> tileCache;
	dtNavMesh* mesh = nullptr;
	if (NavigationTileCache::isPackage(res))
	{
		std::vector<uint8> meshBytes;
		tileCache = NavigationTileCache::load(res, meshBytes);
		if (!tileCache)
			return false;
		mesh = tryReadNavmesh<NavMeshSetHeaderEx>(meshBytes.data(), meshBytes.size(), res, true);
		if (!mesh || !tileCache->matches(*mesh))
		{
			dtFreeNavMesh(mesh);
			ERROR_MSG(fmt::format("NavMeshHandle::create: incompatible MSET and TSET in {}\n", res));
			return false;
		}
	}
	else
	{
		mesh = loadLegacyMesh(res);
		if (!mesh)
			return false;
	}

	// Detour objects must be allocated and freed through the same allocator family.
	// dtFreeNavMeshQuery() is used in the destructor, so using new here corrupts
	// the allocator on shutdown when a cellapp has loaded navmesh data.
	// Detour 对象必须使用同一组分配/释放接口；析构中使用 dtFreeNavMeshQuery()，
	// 如果这里用 new，cellapp 关闭释放 navmesh 时会触发 macOS malloc 非法释放。
	dtNavMeshQuery* pMavmeshQuery = dtAllocNavMeshQuery();
	if (!pMavmeshQuery)
	{
		ERROR_MSG("NavMeshHandle::create: dtAllocNavMeshQuery is failed!\n");
		dtFreeNavMesh(mesh);
		return false;
	}

	dtStatus queryStatus = pMavmeshQuery->init(mesh, queryMaxNodes);
	if (dtStatusFailed(queryStatus))
	{
		ERROR_MSG(fmt::format("NavMeshHandle::create: navmesh query init error({})!\n", queryStatus));
		dtFreeNavMeshQuery(pMavmeshQuery);
		dtFreeNavMesh(mesh);
		return false;
	}

	pNavMeshHandle->resPath = resPath;
	pNavMeshHandle->navmeshLayer[layer].pNavmeshQuery = pMavmeshQuery;
	pNavMeshHandle->navmeshLayer[layer].pNavmesh = mesh;
	if (tileCache)
		pNavMeshHandle->tileCaches_.emplace(layer, std::move(tileCache));
	
	uint32 tileCount = 0;
	uint32 nodeCount = 0;
	uint32 polyCount = 0;
	uint32 vertCount = 0;
	uint32 triCount = 0;
	uint32 triVertCount = 0;
	uint32 dataSize = 0;

	const dtNavMesh* navmesh = mesh;
	for (int32 i = 0; i < navmesh->getMaxTiles(); ++i)
	{
		const dtMeshTile* tile = navmesh->getTile(i);
		if (!tile || !tile->header)
			continue;

		tileCount ++;
		nodeCount += tile->header->bvNodeCount;
		polyCount += tile->header->polyCount;
		vertCount += tile->header->vertCount;
		triCount += tile->header->detailTriCount;
		triVertCount += tile->header->detailVertCount;
		dataSize += tile->dataSize;

		// DEBUG_MSG(fmt::format("NavMeshHandle::create: verts({}, {}, {})\n", tile->verts[0], tile->verts[1], tile->verts[2]));
	}

	DEBUG_MSG(fmt::format("\t==> tiles loaded: {}\n", tileCount));
	DEBUG_MSG(fmt::format("\t==> BVTree nodes: {}\n", nodeCount));
	DEBUG_MSG(fmt::format("\t==> {} polygons ({} vertices)\n", polyCount, vertCount));
	DEBUG_MSG(fmt::format("\t==> {} triangles ({} vertices)\n", triCount, triVertCount));
	DEBUG_MSG(fmt::format("\t==> {:.2f} MB of data (not including pointers)\n", (((float)dataSize / sizeof(unsigned char)) / 1048576)));
	
	return true;
}

//-------------------------------------------------------------------------------------
inline float calAtan(float* srcPoint, float* point)
{
	return atan2(point[2] - srcPoint[2], point[0] - srcPoint[0]);
}

inline void swapPoint(float* a, float* b)
{
	float tmp[3] = { a[0],a[1],a[2] };
	a[0] = b[0];
	a[1] = b[1];
	a[2] = b[2];
	b[0] = tmp[0];
	b[1] = tmp[1];
	b[2] = tmp[2];
}

void NavMeshHandle::getOverlapPolyPoly2D(const float* polyVertsA, const int nPolyVertsA, const float* polyVertsB, const int nPolyVertsB, float* intsectPt, int* intsectPtCount)
{
	*intsectPtCount = 0;

	///Find polyA's verts which in polyB.
	for (int i = 0; i < nPolyVertsA; ++i)
	{
		const float* va = &polyVertsA[i * 3];
		if (dtPointInPolygon(va, polyVertsB, nPolyVertsB))
		{
			intsectPt[*intsectPtCount * 3] = va[0];
			intsectPt[*intsectPtCount * 3 + 1] = va[1];
			intsectPt[*intsectPtCount * 3 + 2] = va[2];
			*intsectPtCount += 1;
		}
	}

	///Find polyB's verts which in polyA.
	for (int i = 0; i < nPolyVertsB; ++i)
	{
		const float* va = &polyVertsB[i * 3];
		if (dtPointInPolygon(va, polyVertsA, nPolyVertsA))
		{
			intsectPt[*intsectPtCount * 3] = va[0];
			intsectPt[*intsectPtCount * 3 + 1] = va[1];
			intsectPt[*intsectPtCount * 3 + 2] = va[2];
			*intsectPtCount += 1;
		}
	}

	///Find edge intersection of polyA and polyB.
	for (int i = 0; i < nPolyVertsA; ++i)
	{
		const float* p1 = &polyVertsA[i * 3];
		int p2_idx = (i + 1) % nPolyVertsA;
		const float* p2 = &polyVertsA[p2_idx * 3];

		for (int j = 0; j < nPolyVertsB; ++j)
		{
			const float* q1 = &polyVertsB[j * 3];
			int q2_idx = (j + 1) % nPolyVertsB;
			const float* q2 = &polyVertsB[q2_idx * 3];

			if (isSegSegCross2D(p1, p2, q1, q2))				 ///If two segment is cross
			{
				float s, t;
				if (dtIntersectSegSeg2D(p1, p2, q1, q2, s, t))	///Caculate intersection point
				{
					float pt[3];
					dtVlerp(pt, q1, q2, t);
					intsectPt[*intsectPtCount * 3] = pt[0];
					intsectPt[*intsectPtCount * 3 + 1] = pt[1];
					intsectPt[*intsectPtCount * 3 + 2] = pt[2];
					*intsectPtCount += 1;
				}
			}
		}
	}

	///sort intersection to clockwise.
	if (*intsectPtCount > 0)
	{
		clockwiseSortPoints(intsectPt, *intsectPtCount);
	}

}

void NavMeshHandle::clockwiseSortPoints(float* verts, const int nVerts)
{
	//Put most left point in first position.
	for (int i = 0; i < nVerts; i++)
	{
		if (verts[i * 3] < verts[0])
		{
			swapPoint(&verts[i * 3], &verts[0]);
		}
		else if (verts[i * 3] == verts[0] && verts[i * 3 + 2] < verts[2])
		{
			swapPoint(&verts[i * 3], &verts[0]);
		}
	}

	//Sort points by slope.
	for (int i = 1; i < nVerts; i++)
	{
		for (int j = 1; j < nVerts - i; j++)
		{
			int index = j * 3;
			int n_index = (j + 1) * 3;
			float angle = calAtan(&verts[0], &verts[index]);
			float n_angle = calAtan(&verts[0], &verts[n_index]);
			if (angle < n_angle)
			{
				swapPoint(&verts[index], &verts[n_index]);
			}
		}
	}
}

bool NavMeshHandle::isSegSegCross2D(const float* p1, const float *p2, const float* q1, const float* q2)
{
	bool ret = dtMin(p1[0], p2[0]) <= dtMax(q1[0], q2[0]) &&
		dtMin(q1[0], q2[0]) <= dtMax(p1[0], p2[0]) &&
		dtMin(p1[2], p2[2]) <= dtMax(q1[2], q2[2]) &&
		dtMin(q1[2], q2[2]) <= dtMax(p1[2], p2[2]);

	if (!ret)
	{
		return false;
	}

	long line1, line2;
	line1 = (long)(p1[0] * (q1[2] - p2[2]) + p2[0] * (p1[2] - q1[2]) + q1[0] * (p2[2] - p1[2]));
	line2 = (long)(p1[0] * (q2[2] - p2[2]) + p2[0] * (p1[2] - q2[2]) + q2[0] * (p2[2] - p1[2]));
	if (((line1 ^ line2) >= 0) && !(line1 == 0 && line2 == 0))
	{
		return false;
	}

	line1 = (long)(q1[0] * (p1[2] - q2[2]) + q2[0] * (q1[2] - p1[2]) + p1[0] * (q2[2] - q1[2]));
	line2 = (long)(q1[0] * (p2[2] - q2[2]) + q2[0] * (q1[2] - p2[2]) + p2[0] * (q2[2] - q1[2]));
	if (((line1 ^ line2) >= 0) && !(line1 == 0 && line2 == 0))
	{
		return false;
	}

	return true;
}

//-------------------------------------------------------------------------------------

}

