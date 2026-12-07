#ifndef KBE_NAVIGATION_TILE_CACHE_H
#define KBE_NAVIGATION_TILE_CACHE_H

#include <memory>
#include <cstdint>
#include <list>
#include <map>
#include <optional>
#include <string>
#include <vector>
#include <recastnavigation/DetourNavMesh.h>
#include <recastnavigation/DetourTileCache.h>
#include <recastnavigation/DetourTileCacheBuilder.h>

namespace KBEngine {
namespace thread { class ThreadPool; }

struct NavigationObstacle
{
	enum Shape { Box, Cylinder };
	Shape shape = Box;
	float position[3]{};
	float dimensions[3]{};
	float yaw = 0.f;
	bool operator==(const NavigationObstacle& other) const;
};

struct NavigationObstacleChange
{
	int entityID;
	const char* kind;
	int layer;
};

class NavigationTileCache final : private dtTileCacheMeshProcess,
	public std::enable_shared_from_this<NavigationTileCache>
{
public:
	NavigationTileCache();
	static bool isPackage(const std::string& path);
	static std::shared_ptr<NavigationTileCache> load(const std::string& path,
		std::vector<unsigned char>& meshBytes);
	bool matches(const dtNavMesh& mesh);
	bool setObstacle(int entityID, const NavigationObstacle& obstacle);
	void removeObstacle(int entityID);
	void update(dtNavMesh& mesh, int layer, thread::ThreadPool* pool, std::vector<NavigationObstacleChange>& changes);
	bool pending() const { return active_ || !requests_.empty(); }
	std::size_t pendingUpdates() const;
	bool failed() const { return failed_; }
	unsigned long long revision() const { return revision_; }
	static std::uint64_t workerCpuMicros();
	static std::uint64_t peakPreparedTileBytes();
	static void beginPublicationTick();
	static std::string publicationWork();

private:
	class Compressor final : public dtTileCacheCompressor
	{
	public:
		int maxCompressedSize(int size) override;
		dtStatus compress(const unsigned char* input, int size, unsigned char* output,
			int capacity, int* written) override;
		dtStatus decompress(const unsigned char* input, int size, unsigned char* output,
			int capacity, int* written) override;
	};
	void process(dtNavMeshCreateParams* params, unsigned char* areas, unsigned short* flags) override;
	bool read(const std::vector<unsigned char>& bytes);

	dtNavMeshParams meshParams_{};
	dtTileCacheAlloc allocator_;
	Compressor compressor_;
	std::unique_ptr<dtTileCache, decltype(&dtFreeTileCache)> cache_;
	using RequestQueue = std::list<int>;
	struct Tiles
	{
		dtCompressedTileRef refs[DT_MAX_TOUCHED_TILES + 1]{};
		int count = 0;
	};
	struct ObstacleState
	{
		dtObstacleRef ref = 0;
		std::optional<NavigationObstacle> desired;
		std::optional<NavigationObstacle> applied;
		bool touchesTiles = false;
		bool inFlight = false;
		std::optional<RequestQueue::iterator> queued;
	};
	struct Batch;
	class BuildTask;
	void enqueue(int entityID, ObstacleState& state);
	void submit(thread::ThreadPool* pool);
	void build(Batch& batch);
	bool publish(dtNavMesh& mesh, Batch& batch);
	std::map<int, ObstacleState> obstacles_;
	RequestQueue requests_;
	std::shared_ptr<Batch> active_;
	int publishedTileCount_ = 0;
	unsigned long long revision_ = 0;
	bool failed_ = false;
};

}
#endif
