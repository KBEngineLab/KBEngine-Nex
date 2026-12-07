#include <nlohmann/json.hpp>
#include "navigation_tile_cache.h"

#include "helper/debug_helper.h"
#include "helper/profile.h"
#include "common/performance_probes.h"
#include "thread/threadpool.h"
#include <recastnavigation/DetourNavMeshBuilder.h>
#include <fastlz.h>
#include <openssl/sha.h>
#include <zip.h>

#include <cmath>
#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <stdexcept>
#include <ctime>

namespace KBEngine {
namespace {

constexpr int cacheMagic = 'T' << 24 | 'S' << 16 | 'E' << 8 | 'T';
constexpr int meshMagic = 'M' << 24 | 'S' << 16 | 'E' << 8 | 'T';
constexpr zip_uint64_t maxAssetBytes = 256 * 1024 * 1024;
// Detour 先移除再添加，单阶段最多 8 * DT_MAX_TOUCHED_TILES，正好容纳在 64 项更新队列中。
constexpr int maxBatchObstacles = 8;
std::uint64_t totalWorkerCpuMicros = 0;
std::uint64_t maxPreparedTileBytes = 0;
// 只在 CellApp 主线程记录成功发布的 Tile，按批次大小计数，采样时再序列化。
std::array<std::uint64_t, 2 * DT_MAX_TOUCHED_TILES * maxBatchObstacles + 1> publicationSizes{};
std::uint64_t multiBatchTicks = 0;
std::size_t batchesThisTick = 0, tilesThisTick = 0;
std::size_t peakBatchesPerTick = 0, peakTilesPerTick = 0;

std::uint64_t threadCpuMicros()
{
#if KBE_PLATFORM == PLATFORM_WIN32
	FILETIME creation{}, exit{}, kernel{}, user{};
	if (!GetThreadTimes(GetCurrentThread(), &creation, &exit, &kernel, &user))
		return 0;
	const auto ticks = [](const FILETIME& time) {
		return (static_cast<std::uint64_t>(time.dwHighDateTime) << 32) | time.dwLowDateTime;
	};
	return (ticks(kernel) + ticks(user)) / 10;
#elif defined(CLOCK_THREAD_CPUTIME_ID)
	timespec time{};
	if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &time) != 0)
		return 0;
	return static_cast<std::uint64_t>(time.tv_sec) * 1000000 + time.tv_nsec / 1000;
#else
	return 0;
#endif
}

struct CacheHeader
{
	int magic, version, tileCount;
	dtNavMeshParams mesh;
	dtTileCacheParams cache;
};

struct TileHeader
{
	dtCompressedTileRef ref;
	int size;
};

static_assert(sizeof(CacheHeader) == 92 && sizeof(TileHeader) == 8,
	"Unsupported recast-navigation-js TSET layout");

std::vector<unsigned char> readEntry(zip_t* zip, const char* name, zip_uint64_t limit)
{
	zip_stat_t stat;
	zip_stat_init(&stat);
	if (zip_stat(zip, name, 0, &stat) != 0 || !stat.size || stat.size > limit)
		throw std::runtime_error(std::string("missing or oversized entry: ") + name);
	std::unique_ptr<zip_file_t, decltype(&zip_fclose)> file(zip_fopen_index(zip, stat.index, 0), zip_fclose);
	if (!file)
		throw std::runtime_error(std::string("cannot open entry: ") + name);
	std::vector<unsigned char> bytes(static_cast<size_t>(stat.size));
	for (size_t read = 0; read < bytes.size();)
	{
		const auto count = zip_fread(file.get(), bytes.data() + read, bytes.size() - read);
		if (count <= 0)
			throw std::runtime_error(std::string("cannot read entry: ") + name);
		read += static_cast<size_t>(count);
	}
	return bytes;
}

bool matchesEntry(const nlohmann::json& info, const char* format, const std::vector<unsigned char>& bytes)
{
	if (info.at("format") != format || info.at("sizeBytes") != bytes.size())
		return false;
	unsigned char digest[SHA256_DIGEST_LENGTH];
	SHA256(bytes.data(), bytes.size(), digest);
	std::string hash;
	for (auto byte : digest)
		hash += fmt::format("{:02x}", byte);
	return info.at("sha256") == hash;
}

bool finite3(const float* v)
{
	return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

dtObstacleOrientedBox orientedBox(const NavigationObstacle& obstacle)
{
	dtObstacleOrientedBox box{};
	for (int axis = 0; axis < 3; ++axis)
	{
		box.center[axis] = obstacle.position[axis];
		box.halfExtents[axis] = obstacle.dimensions[axis] * 0.5f;
	}
	box.center[1] += box.halfExtents[1];
	return box;
}

}

NavigationTileCache::NavigationTileCache() : cache_(dtAllocTileCache(), dtFreeTileCache) {}

bool NavigationTileCache::isPackage(const std::string& path)
{
	return std::filesystem::path(path).extension() == ".zip";
}

std::shared_ptr<NavigationTileCache> NavigationTileCache::load(const std::string& path,
	std::vector<unsigned char>& meshBytes)
{
	try
	{
		std::unique_ptr<zip_t, decltype(&zip_discard)> zip(zip_open(path.c_str(), ZIP_RDONLY | ZIP_CHECKCONS, nullptr), zip_discard);
		if (!zip)
			throw std::runtime_error("cannot open ZIP");
		const auto manifestBytes = readEntry(zip.get(), "manifest.json", 64 * 1024);
		const auto manifest = nlohmann::json::parse(manifestBytes);
		if (manifest.at("version") != 1)
			throw std::runtime_error("unsupported manifest version");
		const auto& files = manifest.at("files");
		auto mesh = readEntry(zip.get(), "navmesh.bin", maxAssetBytes);
		const auto cache = readEntry(zip.get(), "navmesh.tilecache", maxAssetBytes);
		int magic = 0;
		if (mesh.size() >= sizeof(magic))
			std::memcpy(&magic, mesh.data(), sizeof(magic));
		if (magic != meshMagic || !matchesEntry(files.at("navmesh.bin"), "MSET", mesh) ||
			!matchesEntry(files.at("navmesh.tilecache"), "TSET", cache))
			throw std::runtime_error("manifest does not match navigation entries");
		auto result = std::make_shared<NavigationTileCache>();
		if (!result->read(cache))
			throw std::runtime_error("invalid or unsupported TSET");
		meshBytes = std::move(mesh);
		return result;
	}
	catch (const std::exception& e)
	{
		ERROR_MSG(fmt::format("NavigationTileCache::load: {}: {}\n", path, e.what()));
		return nullptr;
	}
}

bool NavigationTileCache::read(const std::vector<unsigned char>& bytes)
{
	CacheHeader header;
	if (!cache_ || bytes.size() < sizeof(header))
		return false;
	std::memcpy(&header, bytes.data(), sizeof(header));
	const auto& p = header.cache;
	if (header.magic != cacheMagic || header.version != 1 || header.tileCount <= 0 ||
		header.tileCount > p.maxTiles || p.maxTiles > (1 << 20) || p.maxObstacles <= 0 || p.maxObstacles > 65535 ||
		!finite3(p.orig) || !std::isfinite(p.cs) || p.cs <= 0 || !std::isfinite(p.ch) || p.ch <= 0 ||
		p.width <= 0 || p.width > 255 || p.height <= 0 || p.height > 255 ||
		!std::isfinite(p.walkableHeight) || p.walkableHeight <= 0 ||
		!std::isfinite(p.walkableRadius) || p.walkableRadius < 0 ||
		!std::isfinite(p.walkableClimb) || p.walkableClimb < 0 ||
		!std::isfinite(p.maxSimplificationError) || p.maxSimplificationError < 0)
		return false;
	if (dtStatusFailed(cache_->init(&p, &allocator_, &compressor_, this)))
		return false;
	meshParams_ = header.mesh;
	size_t offset = sizeof(header);
	std::vector<unsigned char> cells;
	for (int i = 0; i < header.tileCount; ++i)
	{
		TileHeader tile;
		if (bytes.size() - offset < sizeof(tile))
			return false;
		std::memcpy(&tile, bytes.data() + offset, sizeof(tile));
		offset += sizeof(tile);
		constexpr size_t layerHeaderBytes = (sizeof(dtTileCacheLayerHeader) + 3) & ~size_t(3);
		if (!tile.ref || tile.size <= static_cast<int>(layerHeaderBytes) ||
			static_cast<size_t>(tile.size) > bytes.size() - offset)
			return false;
		dtTileCacheLayerHeader layer;
		std::memcpy(&layer, bytes.data() + offset, sizeof(layer));
		if (layer.magic != DT_TILECACHE_MAGIC || layer.version != DT_TILECACHE_VERSION ||
			!layer.width || !layer.height || layer.width > p.width || layer.height > p.height ||
			layer.minx > layer.maxx || layer.miny > layer.maxy || layer.maxx >= layer.width || layer.maxy >= layer.height ||
			!finite3(layer.bmin) || !finite3(layer.bmax))
			return false;
		// 先核对压缩层是否可以完整解码，避免地图上线后才在关门时发现坏数据。
		cells.resize(3u * layer.width * layer.height);
		const int size = fastlz_decompress(bytes.data() + offset + layerHeaderBytes,
			tile.size - static_cast<int>(layerHeaderBytes), cells.data(), static_cast<int>(cells.size()));
		if (size != static_cast<int>(cells.size()))
			return false;
		auto* data = static_cast<unsigned char*>(dtAlloc(tile.size, DT_ALLOC_PERM));
		if (!data)
			return false;
		std::memcpy(data, bytes.data() + offset, tile.size);
		if (dtStatusFailed(cache_->addTile(data, tile.size, DT_COMPRESSEDTILE_FREE_DATA, nullptr)))
		{
			dtFree(data);
			return false;
		}
		offset += tile.size;
	}
	return offset == bytes.size();
}

bool NavigationTileCache::matches(const dtNavMesh& mesh)
{
	const auto& p = *mesh.getParams();
	if (std::memcmp(p.orig, meshParams_.orig, sizeof(p.orig)) != 0 ||
		p.tileWidth != meshParams_.tileWidth || p.tileHeight != meshParams_.tileHeight ||
		p.maxTiles != meshParams_.maxTiles || p.maxPolys != meshParams_.maxPolys)
		return false;
	for (int i = 0; i < mesh.getMaxTiles(); ++i)
	{
		const auto* header = mesh.getTile(i)->header;
		if (header)
		{
			if (!cache_->getTileAt(header->x, header->y, header->layer))
				return false;
			++publishedTileCount_;
		}
	}
	return true;
}

bool NavigationObstacle::operator==(const NavigationObstacle& other) const
{
	return shape == other.shape && yaw == other.yaw &&
		std::equal(position, position + 3, other.position) &&
		std::equal(dimensions, dimensions + 3, other.dimensions);
}

void NavigationTileCache::enqueue(int entityID, ObstacleState& state)
{
	if (!state.queued)
		state.queued = requests_.insert(requests_.end(), entityID);
}

struct NavigationTileCache::Batch
{
	struct Obstacle
	{
		int id;
		dtObstacleRef ref;
		std::optional<NavigationObstacle> desired;
		bool touchesTiles;
		bool rebuild = true;
	};
	struct Tile
	{
		int x, y, layer;
		std::unique_ptr<unsigned char, decltype(&dtFree)> data{nullptr, dtFree};
		int size = 0;
	};
	std::vector<Obstacle> obstacles;
	std::vector<Tile> tiles;
	dtStatus status = DT_SUCCESS;
	bool ready = false;
};

class NavigationTileCache::BuildTask final : public thread::TPTask
{
public:
	BuildTask(std::shared_ptr<NavigationTileCache> cache, std::shared_ptr<Batch> batch) :
		cache_(std::move(cache)), batch_(std::move(batch)) {}

	bool process() override
	{
		const auto started = g_performanceProbesEnabled ? threadCpuMicros() : 0;
		cache_->build(*batch_);
		if (g_performanceProbesEnabled)
		{
			const auto finished = threadCpuMicros();
			cpuMicros_ = finished >= started ? finished - started : 0;
		}
		return false;
	}

	TPTaskState presentMainThread() override
	{
		if (g_performanceProbesEnabled)
		{
			totalWorkerCpuMicros += cpuMicros_;
			std::uint64_t bytes = 0;
			for (const auto& tile : batch_->tiles)
				bytes += tile.size;
			maxPreparedTileBytes = std::max(maxPreparedTileBytes, bytes);
		}
		batch_->ready = true;
		return TPTASK_STATE_COMPLETED;
	}

private:
	std::shared_ptr<NavigationTileCache> cache_;
	std::shared_ptr<Batch> batch_;
	std::uint64_t cpuMicros_ = 0;
};

std::uint64_t NavigationTileCache::workerCpuMicros() { return totalWorkerCpuMicros; }
std::uint64_t NavigationTileCache::peakPreparedTileBytes() { return maxPreparedTileBytes; }

void NavigationTileCache::beginPublicationTick()
{
	batchesThisTick = 0;
	tilesThisTick = 0;
}

std::string NavigationTileCache::publicationWork()
{
	return nlohmann::json{{"tiles_per_batch", publicationSizes}, {"multi_batch_ticks", multiBatchTicks},
		{"peak_batches_per_tick", peakBatchesPerTick}, {"peak_tiles_per_tick", peakTilesPerTick}}.dump();
}
std::size_t NavigationTileCache::pendingUpdates() const
{
	return requests_.size() + (active_ ? active_->obstacles.size() : 0);
}

bool NavigationTileCache::setObstacle(int entityID, const NavigationObstacle& obstacle)
{
	if (failed_ || !finite3(obstacle.position) || !finite3(obstacle.dimensions) ||
		!std::isfinite(obstacle.yaw))
		return false;
	auto existing = obstacles_.find(entityID);
	if (existing != obstacles_.end() && existing->second.desired == obstacle)
		return true;
	const auto* p = cache_->getParams();
	dtTileCacheObstacle bounds{};
	if (obstacle.shape == NavigationObstacle::Box)
	{
		bounds.type = DT_OBSTACLE_ORIENTED_BOX;
		bounds.orientedBox = orientedBox(obstacle);
	}
	else
	{
		bounds.type = DT_OBSTACLE_CYLINDER;
		bounds.cylinder = {{obstacle.position[0], obstacle.position[1], obstacle.position[2]},
			obstacle.dimensions[0], obstacle.dimensions[1]};
	}
	float minimum[3], maximum[3];
	cache_->getObstacleBounds(&bounds, minimum, maximum);
	const float w = p->width * p->cs, h = p->height * p->cs;
	// Detour 固定只记录八个受影响层。查询前先限制网格跨度，避免大尺寸输入触发无界扫描。
	if (!finite3(minimum) || !finite3(maximum) || obstacle.dimensions[0] <= 0 ||
		obstacle.dimensions[1] <= 0 || maximum[0] - minimum[0] > DT_MAX_TOUCHED_TILES * std::min(w, h))
		return false;
	for (int axis = 0; axis <= 2; axis += 2)
		if (std::fabs((minimum[axis] - p->orig[axis]) / (axis == 0 ? w : h)) > 1e6f ||
			std::fabs((maximum[axis] - p->orig[axis]) / (axis == 0 ? w : h)) > 1e6f)
			return false;
	Tiles tiles;
	if (dtStatusFailed(cache_->queryTiles(minimum, maximum, tiles.refs, &tiles.count, DT_MAX_TOUCHED_TILES + 1)) ||
		tiles.count > DT_MAX_TOUCHED_TILES)
		return false;
	if (existing == obstacles_.end())
	{
		if (obstacles_.size() >= static_cast<size_t>(cache_->getObstacleCount()))
			return false;
		existing = obstacles_.try_emplace(entityID).first;
	}
	auto& state = existing->second;
	state.desired = obstacle;
	state.touchesTiles = tiles.count > 0;
	enqueue(entityID, state);
	return true;
}

void NavigationTileCache::removeObstacle(int entityID)
{
	const auto existing = obstacles_.find(entityID);
	if (existing == obstacles_.end())
		return;
	auto& state = existing->second;
	if (state.applied || state.inFlight)
	{
		state.desired.reset();
		enqueue(entityID, state);
	}
	else
	{
		if (state.queued)
			requests_.erase(*state.queued);
		obstacles_.erase(existing);
	}
}

void NavigationTileCache::update(dtNavMesh& mesh, int layer, thread::ThreadPool* pool,
	std::vector<NavigationObstacleChange>& changes)
{
	if (failed_ || (active_ && !active_->ready))
		return;
	if (active_)
	{
		auto& batch = *active_;
		if (dtStatusSucceed(batch.status))
		{
			bool restore = false;
			bool changed = false;
			for (auto& obstacle : batch.obstacles)
			{
				const auto& state = obstacles_.at(obstacle.id);
				// 已提交的状态若在发布前抵消，后台先恢复该障碍，再发布整批。
				obstacle.rebuild = state.desired == state.applied && !(obstacle.desired == state.applied);
				if (obstacle.rebuild)
				{
					obstacle.desired = state.applied;
					obstacle.touchesTiles = state.desired && state.touchesTiles;
					restore = true;
				}
				changed |= !(obstacle.desired == state.applied);
			}
			if (restore)
			{
				submit(pool);
				return;
			}
			if (changed && !publish(mesh, batch))
				batch.status = DT_FAILURE | DT_OUT_OF_MEMORY;
		}
		if (dtStatusFailed(batch.status))
		{
			ERROR_MSG(fmt::format("NavigationTileCache::update: tile batch for {} obstacles failed ({:#x})\n",
				batch.obstacles.size(), batch.status));
			failed_ = true;
			active_.reset();
			return;
		}
		for (const auto& obstacle : batch.obstacles)
		{
			auto existing = obstacles_.find(obstacle.id);
			auto& state = existing->second;
			if (!(state.applied == obstacle.desired))
				changes.push_back({obstacle.id, obstacle.desired ? (state.applied ? "updated" : "added") : "removed", layer});
			state.ref = obstacle.ref;
			state.applied = obstacle.desired;
			state.inFlight = false;
			if (!state.applied && !state.queued)
				obstacles_.erase(existing);
		}
		active_.reset();
	}

	while (!requests_.empty() && (!active_ || active_->obstacles.size() < maxBatchObstacles))
	{
		const int id = requests_.front();
		requests_.pop_front();
		auto existing = obstacles_.find(id);
		auto& state = existing->second;
		state.queued.reset();
		if (state.applied == state.desired)
		{
			if (!state.applied)
				obstacles_.erase(existing);
			continue;
		}
		if (!active_)
			active_ = std::make_shared<Batch>();
		active_->obstacles.push_back({id, state.ref, state.desired, state.desired && state.touchesTiles});
		state.inFlight = true;
	}
	if (active_)
		submit(pool);
}

void NavigationTileCache::submit(thread::ThreadPool* pool)
{
	active_->ready = false;
	if (pool)
		pool->addTask(new BuildTask(shared_from_this(), active_));
	else
	{
		build(*active_);
		active_->ready = true;
	}
}

void NavigationTileCache::build(Batch& batch)
{
	// 没有相交层时不占 Detour 槽位，其零 Tile 的移除请求无法单独释放槽位。
	if (std::none_of(batch.obstacles.begin(), batch.obstacles.end(),
		[](const Batch::Obstacle& obstacle) {
			return obstacle.rebuild && (obstacle.ref || obstacle.touchesTiles);
		}))
		return;
	// 32 位引用要求 16 位多边形编号时最多保留 64 个 Tile 槽。大批次分阶段复用这些槽。
	std::unique_ptr<dtNavMesh, decltype(&dtFreeNavMesh)> scratch(dtAllocNavMesh(), dtFreeNavMesh);
	auto params = meshParams_;
	const int maxTouched = 2 * DT_MAX_TOUCHED_TILES * static_cast<int>(batch.obstacles.size());
	params.maxTiles = std::min(maxTouched, 64);
	params.maxPolys = std::min(params.maxPolys, 1 << 16);
	batch.status = scratch ? scratch->init(&params) : DT_FAILURE | DT_OUT_OF_MEMORY;
	if (dtStatusFailed(batch.status))
		return;

	std::vector<dtCompressedTileRef> touched;
	touched.reserve(maxTouched);
	const auto remember = [&](dtObstacleRef ref) {
		const auto& obstacle = *cache_->getObstacleByRef(ref);
		touched.insert(touched.end(), obstacle.touched, obstacle.touched + obstacle.ntouched);
	};
	const auto rebuild = [&] {
		bool done = false;
		while (!done && dtStatusSucceed(batch.status))
			batch.status = cache_->update(0.f, scratch.get(), &done);
	};
	const auto prepareTiles = [&](bool reuseScratch) {
		std::sort(touched.begin(), touched.end());
		touched.erase(std::unique(touched.begin(), touched.end()), touched.end());
		batch.tiles.reserve(std::max(batch.tiles.size(), touched.size()));
		for (const auto ref : touched)
		{
			const auto& header = *cache_->getTileByRef(ref)->header;
			Batch::Tile tile{header.tx, header.ty, header.tlayer};
			if (const auto* source = scratch->getTileAt(tile.x, tile.y, tile.layer))
			{
				tile.size = source->dataSize;
				tile.data.reset(static_cast<unsigned char*>(dtAlloc(tile.size, DT_ALLOC_PERM)));
				if (!tile.data)
				{
					batch.status = DT_FAILURE | DT_OUT_OF_MEMORY;
					return false;
				}
				std::memcpy(tile.data.get(), source->data, tile.size);
				if (reuseScratch)
					scratch->removeTile(scratch->getTileRef(source), nullptr, nullptr);
			}
			const auto existing = std::find_if(batch.tiles.begin(), batch.tiles.end(), [&](const Batch::Tile& old) {
				return old.x == tile.x && old.y == tile.y && old.layer == tile.layer;
			});
			if (existing == batch.tiles.end())
				batch.tiles.push_back(std::move(tile));
			else
				*existing = std::move(tile);
		}
		touched.clear();
		return true;
	};
	for (auto& update : batch.obstacles)
	{
		if (!update.rebuild || !update.ref)
			continue;
		remember(update.ref);
		batch.status = cache_->removeObstacle(update.ref);
		if (dtStatusFailed(batch.status))
			return;
		update.ref = 0;
	}
	// 先释放旧障碍槽位。添加阶段覆盖重叠 Tile，两个阶段最后一起发布。
	if (!touched.empty())
	{
		rebuild();
		if (dtStatusFailed(batch.status) || (maxTouched > params.maxTiles && !prepareTiles(true)))
			return;
	}
	for (auto& update : batch.obstacles)
	{
		if (!update.rebuild || !update.touchesTiles)
			continue;
		const auto& obstacle = *update.desired;
		if (obstacle.shape == NavigationObstacle::Box)
		{
			const auto box = orientedBox(obstacle);
			batch.status = cache_->addBoxObstacle(box.center, box.halfExtents, obstacle.yaw, &update.ref);
		}
		else
			batch.status = cache_->addObstacle(obstacle.position, obstacle.dimensions[0],
				obstacle.dimensions[1], &update.ref);
		if (dtStatusFailed(batch.status))
			return;
	}
	rebuild();
	if (dtStatusFailed(batch.status))
		return;
	for (const auto& update : batch.obstacles)
	{
		if (update.rebuild && update.ref)
			remember(update.ref);
	}
	prepareTiles(false);
}

bool NavigationTileCache::publish(dtNavMesh& mesh, Batch& batch)
{
	AUTO_SCOPED_PROFILE_LATENCY("navigationTilePublish");
	int tileCount = publishedTileCount_;
	for (auto& tile : batch.tiles)
	{
		const bool present = mesh.getTileRefAt(tile.x, tile.y, tile.layer) != 0;
		tileCount += static_cast<int>(!!tile.data) - static_cast<int>(present);
	}
	if (tileCount > mesh.getMaxTiles())
		return false;

	// 工作线程已生成并验证数据。先腾出所有旧槽位，再安装新 Tile，避免位置交换时超过容量。
	for (const auto& tile : batch.tiles)
	{
		if (const auto ref = mesh.getTileRefAt(tile.x, tile.y, tile.layer))
			mesh.removeTile(ref, nullptr, nullptr);
	}
	for (auto& tile : batch.tiles)
	{
		if (tile.data)
		{
			const auto status = mesh.addTile(tile.data.get(), tile.size, DT_TILE_FREE_DATA, 0, nullptr);
			KBE_ASSERT(dtStatusSucceed(status));
			tile.data.release();
		}
	}
	publishedTileCount_ = tileCount;
	if (!batch.tiles.empty())
	{
		++revision_;
		if (g_performanceProbesEnabled)
		{
			++publicationSizes[batch.tiles.size()];
			tilesThisTick += batch.tiles.size();
			multiBatchTicks += ++batchesThisTick == 2;
			peakBatchesPerTick = std::max(peakBatchesPerTick, batchesThisTick);
			peakTilesPerTick = std::max(peakTilesPerTick, tilesThisTick);
		}
	}
	return true;
}

int NavigationTileCache::Compressor::maxCompressedSize(int size) { return size + size / 16 + 66; }

dtStatus NavigationTileCache::Compressor::compress(const unsigned char* input, int size,
	unsigned char* output, int capacity, int* written)
{
	if (size <= 0 || capacity < maxCompressedSize(size))
		return DT_FAILURE | DT_INVALID_PARAM;
	*written = fastlz_compress_level(1, input, size, output);
	return *written > 0 ? DT_SUCCESS : DT_FAILURE;
}

dtStatus NavigationTileCache::Compressor::decompress(const unsigned char* input, int size,
	unsigned char* output, int capacity, int* written)
{
	if (size <= 0 || capacity <= 0)
		return DT_FAILURE | DT_INVALID_PARAM;
	*written = fastlz_decompress(input, size, output, capacity);
	return *written > 0 ? DT_SUCCESS : DT_FAILURE;
}

void NavigationTileCache::process(dtNavMeshCreateParams* params, unsigned char* areas, unsigned short* flags)
{
	// 与生成器的默认 TileCacheMeshProcess 一致，确保重建后仍可使用现有查询过滤器。
	for (int i = 0; i < params->polyCount; ++i)
	{
		areas[i] = 0;
		flags[i] = 1;
	}
}

}
