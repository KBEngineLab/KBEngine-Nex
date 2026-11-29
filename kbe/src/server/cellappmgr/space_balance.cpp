#include "cellappmgr.h"
#include "server/serverconfig.h"

namespace KBEngine {
namespace {

bool loadSupportsExpansion(const Cellapp& app, SPACE_ID space, uint64 now)
{
	return !(app.flags() & APP_FLAGS_NOT_PARTCIPATING_LOAD_BALANCING) &&
		app.hasSustainedSpaceLoad(space, now, stampsPerSecond());
}

float maximumBalanceTargetLoad(const Cellapp& source)
{
	return std::min(source.load() - SpaceBalance::TARGET_LOAD_GAP,
		g_kbeSrvConfig.getCellAppMgr().cellappmgr_space_balance_load_threshold);
}

}

bool Cellappmgr::spaceBalanceEnabled() const
{
	return g_kbeSrvConfig.getCellAppMgr().cellappmgr_space_balance_enabled;
}

void Cellappmgr::updateSpaceBalance()
{
	using namespace SpaceLayout;
	const uint64 now = timestamp();
	if (isShuttingdown() || now < nextBalanceCheck_)
		return;
	nextBalanceCheck_ = now + SpaceBalance::CHECK_SECONDS * stampsPerSecond();
	if (balanceProbe_ && now < balanceProbe_->expires)
		return;
	balanceProbe_.reset();
	if (cellapps_.size() < 2 || balanceProbeId_ == std::numeric_limits<uint64>::max())
		return;

	// 不把进程负载均摊给多个 Space。只有独占进程的 Space 有可归因的持续压力。
	// 每轮只探测一个源，按组件编号轮转，避免忙区或不可切热点阻塞其他地图。
	constexpr size_t maxTargetSearches = 4;
	size_t targetSearches = 0;
	auto it = cellapps_.upper_bound(lastBalanceSource_);
	for (size_t i = 0; i < cellapps_.size(); ++i, ++it)
	{
		if (it == cellapps_.end())
			it = cellapps_.begin();
		const auto source = it->first;
		const SPACE_ID space = it->second.balanceSpace();
		if (!space || !loadSupportsExpansion(it->second, space, now) || !componentReady(source))
			continue;
		const auto existing = spaceLayouts_.find(space);
		const auto* layout = existing == spaceLayouts_.end() ? nullptr : &existing->second;
		const bool enroll = SpaceBalance::canStartEnrollment(layout, source);
		if (!enroll && !SpaceBalance::canSplitAutomatically(*layout, source, now))
			continue;
		if (targetSearches == maxTargetSearches)
			return;
		++targetSearches;
		lastBalanceSource_ = source;
		if (!findFreeCellapp(space, enroll ? nullptr : layout, maximumBalanceTargetLoad(it->second), source))
			continue;
		const auto* channel = Components::getSingleton().findComponentChannel(CELLAPP_TYPE, source);
		if (!channel || channel->isDestroyed() || channel->condemn() != 0)
			continue;

		Packet probe;
		probe.sender = componentID_;
		probe.operation = BALANCE_PROBE;
		probe.spaceID = space;
		// ABORT 后属主已解除纳管，但保留上次版本号；用首次纳管探测让它提交下一版。
		probe.version = enroll ? 0 : layout->version;
		probe.revision = enroll ? 0 : layout->boundaryRevision;
		probe.balanceProbe = ++balanceProbeId_;
		if (sendSpaceLayout(source, probe))
		{
			balanceProbe_ = BalanceProbe{space, source, channel->sessionEpoch(), probe.balanceProbe,
				probe.version, probe.revision, now + SpaceBalance::SAMPLE_MAX_AGE_SECONDS * stampsPerSecond()};
		}
		return;
	}
}

bool Cellappmgr::matchesSpaceBalanceProbe(const SpaceLayout::Packet& packet, const Network::Channel& channel) const
{
	const uint64 now = timestamp();
	if (!spaceBalanceEnabled() || isShuttingdown() || !balanceProbe_ ||
		balanceProbe_->space != packet.spaceID || balanceProbe_->source != packet.sender ||
		balanceProbe_->session != channel.sessionEpoch() || balanceProbe_->id != packet.balanceProbe ||
		now >= balanceProbe_->expires)
		return false;
	const auto source = cellapps_.find(packet.sender);
	if (source == cellapps_.end() || !loadSupportsExpansion(source->second, packet.spaceID, now))
		return false;
	return packet.operation == SpaceLayout::BALANCE_ENROLL ? balanceProbe_->version == 0 :
		balanceProbe_->version != 0 && balanceProbe_->version == packet.version &&
		balanceProbe_->revision == packet.revision;
}

void Cellappmgr::handleSpaceBalancePlan(const SpaceLayout::Packet& packet, const Network::Channel& channel)
{
	if (!matchesSpaceBalanceProbe(packet, channel))
		return;
	balanceProbe_.reset();
	const auto app = cellapps_.find(packet.sender);
	const auto layout = spaceLayouts_.find(packet.spaceID);
	const uint64 now = timestamp();
	if (app == cellapps_.end() || layout == spaceLayouts_.end() || !componentReady(packet.sender))
		return;
	auto& transaction = layout->second;
	if (transaction.version != packet.version || transaction.boundaryRevision != packet.revision ||
		!SpaceBalance::canSplitAutomatically(transaction, packet.sender, now))
		return;
	const auto* cell = transaction.layout.cellForApp(packet.sender);
	transaction.nextBalanceAt = now + SpaceBalance::COOLDOWN_SECONDS * stampsPerSecond();
	const char* error = requestSpaceSplit(packet.spaceID, transaction, packet.version, packet.revision,
		cell->cellID, packet.balanceAxis, packet.boundaryPosition, maximumBalanceTargetLoad(app->second));
	if (error)
	{
		INFO_MSG(fmt::format("Cellappmgr::spaceBalance: automatic split skipped, space={}, source={}: {}.\n",
			packet.spaceID, packet.sender, error));
		return;
	}
	++automaticSplitRequests_;
	INFO_MSG(fmt::format("Cellappmgr::spaceBalance: automatic split requested, space={}, source={}, load={}, axis={}, at={}.\n",
		packet.spaceID, packet.sender, app->second.load(), packet.balanceAxis, packet.boundaryPosition));
}

}
