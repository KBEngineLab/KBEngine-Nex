#ifndef KBE_SPACE_BALANCE_H
#define KBE_SPACE_BALANCE_H

#include "server/space_layout.h"

#include <algorithm>

namespace KBEngine { namespace SpaceBalance {

constexpr size_t MAX_SAMPLES = 512;
constexpr size_t MIN_SAMPLES = 8;
constexpr size_t MAX_AUTO_CELLS = 4;
constexpr uint64 SAMPLE_MAX_AGE_SECONDS = 5;
constexpr uint64 SUSTAINED_LOAD_SECONDS = 6;
constexpr uint64 CHECK_SECONDS = 3;
constexpr uint64 COOLDOWN_SECONDS = 30;
constexpr float TARGET_LOAD_GAP = 0.10f;

inline bool shouldAutoBalance(uint8 operation, bool enabled)
{
	// 脚本指定的固定布局也可能只有一个 Cell，不能用区域数量区分登记来源。
	return enabled && (operation == SpaceLayout::DEFAULT_LAYOUT_REQUEST || operation == SpaceLayout::BALANCE_ENROLL);
}

inline bool canStartEnrollment(const SpaceLayout::Transaction* transaction, COMPONENT_ID source)
{
	// 只有从未激活的自动布局才会在 ABORT 后回到未纳管；已纳管布局必须走恢复流程。
	return !transaction || (transaction->autoBalance && !transaction->activated &&
		!transaction->shutdownRequested && transaction->layout.owner == source &&
		transaction->canRestart(std::numeric_limits<uint64>::max()));
}

inline bool canSplitAutomatically(const SpaceLayout::Transaction& transaction, COMPONENT_ID source, uint64 now)
{
	using namespace SpaceLayout;
	return transaction.autoBalance && transaction.state == ACTIVE && !transaction.shutdownRequested &&
		!transaction.boundaryConfirmation && !transaction.split && !transaction.merge && !transaction.replacement &&
		(transaction.splitMigration == Transaction::SplitMigration::None ||
		 transaction.splitMigration == Transaction::SplitMigration::Complete) &&
		transaction.layout.nodes.size() < MAX_AUTO_CELLS * 2 - 1 &&
		transaction.layout.cellForApp(source) && now >= transaction.nextBalanceAt && now >= transaction.recoveryQuietUntil;
}

struct LoadWindow
{
	uint64 last = 0;
	uint64 highSince = 0;

	bool fresh(uint64 now, uint64 second) const
	{
		return last && now - last <= SAMPLE_MAX_AGE_SECONDS * second;
	}

	void observe(uint64 now, uint64 second, float load, float threshold)
	{
		if (load < threshold)
			highSince = 0;
		else if (!highSince || !fresh(now, second))
			highSince = now;
		last = now;
	}

	bool sustained(uint64 now, uint64 second) const
	{
		return highSince && fresh(now, second) && now - highSince >= SUSTAINED_LOAD_SECONDS * second;
	}
};

struct Cut
{
	uint8 axis = SpaceLayout::LEAF;
	float position = 0.f;
	size_t useful = 0;
};

inline Cut chooseCut(std::vector<float>& x, std::vector<float>& z,
	const SpaceLayout::Bounds& bounds, float margin)
{
	Cut best;
	if (x.size() < MIN_SAMPLES || x.size() != z.size())
		return best;

	auto tryAxis = [&](std::vector<float>& coordinates, uint8 axis, float min, float max)
	{
		std::sort(coordinates.begin(), coordinates.end());
		// 选中位附近的边界，且两侧都要有足够实体真正离开交接缓冲带。
		// 只挪动边界却无法迁走实体会增加 Ghost 和导航成本，不能算扩容收益。
		size_t left = 0, right = 0;
		const size_t minimum = (coordinates.size() + 3) / 4;
		for (size_t index = minimum; index <= coordinates.size() - minimum; ++index)
		{
			const double low = coordinates[index - 1];
			const double high = coordinates[index];
			if (low == high)
				continue;
			const float midpoint = static_cast<float>((low + high) * 0.5);
			const float cut = midpoint > low ? midpoint : coordinates[index];
			if (!(cut > min && cut < max))
				continue;
			const double leftLimit = static_cast<double>(cut) - margin;
			const double rightLimit = static_cast<double>(cut) + margin;
			while (left < coordinates.size() && coordinates[left] < leftLimit)
				++left;
			while (right < coordinates.size() && coordinates[right] < rightLimit)
				++right;
			const size_t useful = std::min(left, coordinates.size() - right);
			if (useful >= minimum && useful > best.useful)
				best = {axis, cut, useful};
		}
	};
	tryAxis(x, SpaceLayout::X, bounds.minX, bounds.maxX);
	tryAxis(z, SpaceLayout::Z, bounds.minZ, bounds.maxZ);
	return best;
}

} }

#endif
