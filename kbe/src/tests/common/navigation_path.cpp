#include "navigation/navigation_mesh_handle.h"

#include <cstdio>
#include <stdexcept>

// 导航库依赖资源管理器，独立测试不启动负责定义组件类型的 ServerApp。
KBEngine::COMPONENT_TYPE KBEngine::g_componentType = KBEngine::CELLAPP_TYPE;

namespace
{
using namespace KBEngine;

void require(bool condition, const char* message)
{
	if (!condition)
		throw std::runtime_error(message);
}

// 连续的单元格后留出两米空隙，再放置一个高三米的孤岛。
// 用真实 Detour 数据同时验证走廊连通性、终点投影以及受限查询的状态位。
void buildStrip(NavMeshHandle& handle, int length, int nodes)
{
	std::vector<unsigned short> vertices, polygons;
	std::vector<unsigned short> flags(length + 1, 1);
	std::vector<unsigned char> areas(length + 1, 0);
	for (int i = 0; i <= length + 2; ++i)
	{
		const auto x = static_cast<unsigned short>(i <= length ? i : i + 1);
		const auto y = static_cast<unsigned short>(i <= length ? 0 : 3);
		vertices.insert(vertices.end(), {x, y, 0, x, y, 2});
	}
	constexpr unsigned short wall = 0xffff;
	for (int i = 0; i <= length; ++i)
	{
		const int first = 2 * (i == length ? i + 1 : i);
		for (int j : {0, 1, 3, 2})
			polygons.push_back(static_cast<unsigned short>(first + j));
		const auto left = i > 0 && i < length ? static_cast<unsigned short>(i - 1) : wall;
		const auto right = i + 1 < length ? static_cast<unsigned short>(i + 1) : wall;
		polygons.insert(polygons.end(), {left, wall, right, wall});
	}
	dtNavMeshCreateParams params{};
	params.verts = vertices.data();
	params.vertCount = static_cast<int>(vertices.size() / 3);
	params.polys = polygons.data();
	params.polyCount = length + 1;
	params.polyFlags = flags.data();
	params.polyAreas = areas.data();
	params.nvp = 4;
	params.cs = params.ch = 1.f;
	params.bmax[0] = static_cast<float>(length + 3);
	params.bmax[1] = 4.f;
	params.bmax[2] = 2.f;
	params.walkableHeight = 2.f;
	params.walkableClimb = 0.5f;
	auto& layer = handle.navmeshLayer[0];
	layer = {dtAllocNavMesh(), dtAllocNavMeshQuery()};
	require(layer.pNavmesh && layer.pNavmeshQuery, "allocate Detour");
	unsigned char* data = nullptr;
	int size = 0;
	require(dtCreateNavMeshData(&params, &data, &size), "create tile");
	if (dtStatusFailed(layer.pNavmesh->init(data, size, DT_TILE_FREE_DATA)))
	{
		dtFree(data);
		throw std::runtime_error("initialize mesh");
	}
	require(dtStatusSucceed(layer.pNavmeshQuery->init(layer.pNavmesh, nodes)), "initialize query");
}

void checkDestination()
{
	NavMeshHandle handle;
	buildStrip(handle, 6, 16);
	const Position3D start(0.5f, 0.f, 1.f), island(8.5f, 3.f, 1.f);
	std::vector<Position3D> points;
	NavMeshPath strict;
	require(handle.findStraightPath(0, start, island, points) < 0 && points.empty(), "strict point query");
	require(handle.findStraightPath(0, start, island, 2.f, points, &strict) < 0 &&
		strict.result == NavMeshPath::Result::Failed && points.empty(), "strict movement");

	NavMeshPath path(NavMeshPath::Policy::AllowPartial);
	require(handle.findStraightPath(0, start, island, 2.f, points, &path) > 0 &&
		path.result == NavMeshPath::Result::Partial && path.currentPolygon &&
		points.back() == Position3D(6.f, 0.f, 1.f), "partial path must stop on the reachable floor");
	const Position3D boundary = points.back();
	points.clear();
	require(handle.findStraightPath(0, boundary, island, 2.f, points, &path) == 1 &&
		path.result == NavMeshPath::Result::Partial && points.front() == boundary,
		"repeating at the boundary must yield no further movement");
	points.clear();
	require(handle.findStraightPath(0, island, start, 2.f, points, &path) > 0 &&
		path.result == NavMeshPath::Result::Partial && points.back() == Position3D(8.f, 3.f, 1.f),
		"single polygon island must keep its height");
	points.clear();
	require(handle.findStraightPath(0, start, Position3D(5.f, 1.f, 1.f), 2.f, points, &path) > 0 &&
		path.result == NavMeshPath::Result::Complete && points.back() == Position3D(5.f, 0.f, 1.f),
		"redirect must replace partial status with projected complete destination");
	points.clear();
	require(handle.findStraightPath(0, start, Position3D(50.f, 0.f, 1.f), 2.f, points, &path) ==
		NavMeshHandle::NAV_ERROR_NEARESTPOLY && path.result == NavMeshPath::Result::Failed &&
		!path.currentPolygon && points.empty(), "missing projection must discard previous result");
}

void checkLimit(int length, int nodes, int error)
{
	NavMeshHandle handle;
	buildStrip(handle, length, nodes);
	NavMeshPath path(NavMeshPath::Policy::AllowPartial);
	std::vector<Position3D> points;
	require(handle.findStraightPath(0, Position3D(0.5f, 0.f, 1.f), Position3D(length - 0.5f, 0.f, 1.f),
		2.f, points, &path) == error && path.result == NavMeshPath::Result::Failed && points.empty(),
		"search or buffer limit must not become a partial path");
}
}

int main()
{
	KBEngine::DebugHelper debug;
	try
	{
		checkDestination();
		checkLimit(12, 4, KBEngine::NavMeshHandle::NAV_ERROR_SEARCH_BUDGET);
		checkLimit(1025, 2048, KBEngine::NavMeshHandle::NAV_ERROR);
		std::puts("DETOUR_PATH_TEST_PASS");
		return 0;
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "Detour path test failed: %s\n", error.what());
		return 1;
	}
}
