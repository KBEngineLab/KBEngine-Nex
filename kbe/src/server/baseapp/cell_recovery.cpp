#include "baseapp.h"
#include "cellapp/cellapp_interface.h"
#include "cellappmgr/cellappmgr_interface.h"
#include "client_lib/client_interface.h"
#include "proxy.h"
#include "restore_entity_handler.h"
#include "server/cell_recovery.h"
#include "server/component_routing_guard.h"

#include <utility>

namespace KBEngine
{
namespace
{
void sendRecoveryAction(Network::Channel& target, const CellRecovery::StageKey& key,
	uint64 targetProcess, CellRecovery::RestoreAction action, bool flag = false)
{
	auto* bundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	bundle->newMessage(CellappInterface::reqStageRecoveryCellBackup);
	key.write(*bundle);
	CellRecovery::RecoveryProcesses{CellRecovery::recoveryProcessID(), targetProcess}.write(*bundle);
	(*bundle) << static_cast<uint8>(action) << static_cast<uint8>(flag);
	target.send(bundle);
}
}

void Baseapp::onCellRunRevoked(Network::Channel* channel, COMPONENT_ID cid, uint64 process)
{
	auto& components = Components::getSingleton();
	if (!channel || channel->isExternal() || channel->isDestroyed() || channel->condemn() || !cid || !process ||
		isShuttingdown() || channel != components.getCellappmgrChannel() ||
		!revokedCellApps_.emplace(cid, process).second)
		return;

	const auto saved = recoveryPeers_.find(cid);
	if (saved != recoveryPeers_.end() && saved->second.process == process)
		forgetRecoveryPeer(cid);
	// 管理连接先断时，业务连接可能还活着。主动关闭，由原有断线处理保留恢复所需的路由与备份。
	if (auto* peer = components.findComponentChannel(CELLAPP_TYPE, cid); peer && cellProcessOn(*peer) == process)
		peer->condemn("CellApp run authorization revoked");
}

void Baseapp::onCellProcessExit(Network::Channel* channel, COMPONENT_ID cid, uint64 process, uint32 ip, uint16 port)
{
	if (!channel || channel->isExternal() || channel->isDestroyed() || channel->condemn() != 0 ||
		channel != Components::getSingleton().getCellappmgrChannel() || !cid || !process || isShuttingdown())
		return;

	const auto now = timestamp();
	for (auto it = recentCellProcessExits_.begin(); it != recentCellProcessExits_.end();)
	{
		if (it->second <= now)
			it = recentCellProcessExits_.erase(it);
		else
			++it;
	}
	// 保留到本轮传送登记和下一次重试都能看到退出确认。
	const auto first = recentCellProcessExits_.insert_or_assign({cid, process}, now + 30 * stampsPerSecond()).second;
	const auto reconnecting = recoveryPeers_.find(cid);
	if (reconnecting != recoveryPeers_.end() && reconnecting->second.process == process)
		forgetRecoveryPeer(cid);
	INFO_MSG(fmt::format("Baseapp::cellRecovery: process exit confirmed, cellapp={}, process={}.\n", cid, process));
	const auto handoffs = cellHandoffsByPeer_.find(cid);
	if (handoffs != cellHandoffsByPeer_.end())
	{
		for (const auto id : handoffs->second)
		{
			if (auto* entity = findEntity(id))
				entity->confirmTeleportPeerExit(cid, process);
		}
	}
	for (auto& [key, staging] : cellRecoveryStaging_)
	{
		const auto target = staging.targets.find(cid);
		if (staging.loss.managerSession == channel->sessionEpoch() && target != staging.targets.end() &&
			target->second.process == process)
			staging.confirmTargetUnavailable(target->second);
	}
	for (auto& [id, activation] : recoveryActivations_)
	{
		if (activation.managerSession == channel->sessionEpoch() && activation.target == cid &&
			activation.targetProcess == process)
			activation.targetExited = true;
	}

	// 地址属于退出实例，不能在同一组件 ID 已重连时从当前连接读取。
	if (first && ip && port && ServerConfig::getSingleton().getCellAppMgr().cellappmgr_space_partitioning_enabled)
		notifyCellAppDeath(Network::Address(ip, port));
}

bool Baseapp::hasConfirmedCellProcessExit(COMPONENT_ID cid, uint64 process) const
{
	const auto exit = recentCellProcessExits_.find({cid, process});
	return exit != recentCellProcessExits_.end() && exit->second > timestamp();
}

uint64 Baseapp::cellProcessOn(const Network::Channel& channel) const
{
	const auto peer = cellProcesses_.find(channel.componentID());
	return peer != cellProcesses_.end() && peer->second.session == channel.sessionEpoch() ?
		peer->second.instance : 0;
}

void Baseapp::deferCellLoss(Network::Channel& channel)
{
	const COMPONENT_ID cid = channel.componentID();
	if (!cid)
		return;
	const auto process = cellProcessOn(channel);
	CellLoss loss;
	if (process)
	{
		loss.legacySpaces = std::move(cellProcesses_.find(cid)->second.legacySpaces);
		cellProcesses_.erase(cid);
	}

	loss.session = channel.sessionEpoch();
	uint64 backupProcess = 0;
	bool conflictingBackups = false;
	auto* manager = Components::getSingleton().getCellappmgrChannel();
	if (manager && !manager->isDestroyed() && manager->condemn() == 0)
		loss.managerSession = manager->sessionEpoch();
	for (const auto& entry : pEntities_->getEntities())
	{
		const auto* entity = static_cast<const Entity*>(entry.second.get());
		const auto* cell = entity->cellEntityCall();
		if (!cell || !entity->spaceID())
			continue;
		if (cell->componentID() == cid)
		{
			auto& group = loss.pending[entity->spaceID()];
			group.routed.push_back(entity->id());
			if (!process && !conflictingBackups)
			{
				// 注册回执可能未到；备份绑定的是当前实体归属，连接换过也不改变它的进程身份。
				if (const auto candidate = entity->recoveryCellBackupProcess(cid))
				{
					conflictingBackups = backupProcess && backupProcess != candidate;
					backupProcess = candidate;
				}
			}
			if (const auto epoch = entity->teleportSourceEpoch(cid, entity->spaceID()))
				legacyRestoreHandler({cid, entity->teleportSourceProcess()}).watchTeleport(entity->id(), entity->spaceID(), epoch);
			// 换图回执可能仍在等待确认，但旧 Space 的恢复记录不能代表新 Space 已分区。
			const auto activation = recoveryActivations_.find(entity->id());
			group.managed = group.managed || (activation != recoveryActivations_.end() &&
				activation->second.target == cid && activation->second.key.space == entity->spaceID());
		}
		// 路由可能已切到存活目标，也可能仍指向存活源，但两种情况都需要核对交接。
		if (entity->hasCellHandoffWith(cid))
			loss.pending[entity->spaceID()].handoffs.push_back(entity->id());
	}
	for (const auto& [id, activation] : recoveryActivations_)
	{
		if (activation.target != cid)
			continue;
		const auto* entity = findEntity(id);
		if (!entity || !entity->cellEntityCall() || entity->cellEntityCall()->componentID() != cid ||
			entity->spaceID() != activation.key.space)
		{
			auto& group = loss.pending[activation.key.space];
			group.managed = true;
			group.routed.push_back(id);
		}
	}

	loss.process = process ? process : (conflictingBackups ? 0 : backupProcess);
	// 本地换图的首个请求可能尚未到达；只要被中断的连接仍有实体路由，就尝试原 TCP 地址。
	if (loss.process && !revokedCellApps_.count({cid, loss.process}) && !hasConfirmedCellProcessExit(cid, loss.process) &&
		(!loss.pending.empty() || cellHandoffsByPeer_.count(cid) ||
		std::any_of(cellRecoveryStaging_.begin(), cellRecoveryStaging_.end(),
			[cid](const auto& entry) { return entry.second.committed && entry.second.hasTarget(cid); }) ||
		std::any_of(recoveryActivations_.begin(), recoveryActivations_.end(),
			[cid](const auto& entry) { return entry.second.target == cid; })))
	{
		const auto* peer = Components::getSingleton().findComponent(&channel);
		if (peer && peer->pIntAddr && peer->pExtAddr)
		{
			forgetRecoveryPeer(cid);
			auto& saved = recoveryPeers_[cid];
			saved.process = loss.process;
			saved.component = *peer;
			saved.component.pChannel = nullptr;
		}
	}
	if (loss.pending.empty())
		return;
	for (auto it = loss.legacySpaces.begin(); it != loss.legacySpaces.end();)
	{
		if (!loss.pending.count(it->first))
			it = loss.legacySpaces.erase(it);
		else
			++it;
	}

	// Base 的断线通知可能先于管理器，也可能发生在路由切换途中。先保留原引用。
	INFO_MSG(fmt::format("Baseapp::cellRecovery: waiting for scope, cellapp={}, session={}, spaces={}.\n",
		cid, loss.session, loss.pending.size()));
	cellLosses_.insert_or_assign({cid, loss.session}, std::move(loss));
}

void Baseapp::queryCellRecoveryScopes()
{
	nextCellLossQuery_ = timestamp() + stampsPerSecond();
	auto& components = Components::getSingleton();
	auto* manager = components.getCellappmgrChannel();
	if (!manager || manager->isDestroyed() || manager->condemn() != 0)
		return;

	auto it = cellLosses_.upper_bound(lastQueriedCellLoss_);
	if (it == cellLosses_.end())
		it = cellLosses_.begin();
	lastQueriedCellLoss_ = it->first;
	auto& loss = it->second;
	if (!loss.managerSession || loss.managerSession != manager->sessionEpoch())
	{
		// 管理器重连后不能确认原布局仍在，不能把原来的分区当成旧式 Space。
		return;
	}

	auto group = loss.pending.upper_bound(loss.lastQueried);
	if (group == loss.pending.end())
		group = loss.pending.begin();
	std::vector<SPACE_ID> spaces;
	for (; group != loss.pending.end() && spaces.size() < CellRecovery::MAX_SPACES_PER_QUERY; ++group)
		spaces.push_back(group->first);
	loss.lastQueried = spaces.back();

	auto* bundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	bundle->newMessage(CellappmgrInterface::reqCellRecoveryScope);
	(*bundle) << it->first.first << loss.session << static_cast<uint16>(spaces.size()) << loss.process;
	for (const auto space : spaces)
		(*bundle) << space;
	manager->send(bundle);
}

void Baseapp::onCellRecoveryScope(Network::Channel* channel, MemoryStream& stream)
{
	auto& components = Components::getSingleton();
	if (!channel || channel->isExternal() || channel->isDestroyed() || channel->condemn() != 0 ||
		channel != components.getCellappmgrChannel())
	{
		stream.done();
		return;
	}

	BoundedStreamReader reader(stream);
	CellRecovery::Reply reply;
	const bool parsed = reply.read(reader);
	stream.done();
	if (!parsed || isShuttingdown())
		return;

	using CellRecovery::Scope;
	using Retirement = CellRecoveryStaging::Retirement;
	for (auto& result : reply.scopes)
	{
		const auto entry = cellRecoveryStaging_.find({reply.lost, result.space});
		if (entry == cellRecoveryStaging_.end())
			continue;
		auto& staging = entry->second;
		if (staging.loss.cellSession != reply.session || staging.loss.managerSession != channel->sessionEpoch())
			continue;
		if (result.scope == Scope::REMOVED)
		{
			staging.retire(Retirement::Gone);
			continue;
		}
		if (staging.retirement == Retirement::Gone)
			continue;
		staging.mayInstall = false;
		if (!CellRecovery::canRecoverManagedSpace(result.scope) || staging.loss.layoutVersion != result.layoutVersion ||
			staging.loss.cellProcess != result.sourceProcess)
		{
			staging.retire(Retirement::Discard);
			continue;
		}
		if (staging.retirement != Retirement::None)
			continue;
		if (result.replacement == reply.lost)
			continue;
		// 存活目标可能需要先重连才能丢弃旧安装，不能等旧安装清空后才登记地址。
		for (const auto& [cid, address] : reply.targetRoutes)
		{
			if (cid == result.replacement)
				queueRecoveryPeer(cid, address, result.replacementProcess);
			else if (result.shrink)
			{
				const auto target = result.shrink->processes.find(cid);
				if (target != result.shrink->processes.end())
					queueRecoveryPeer(cid, address, target->second);
			}
		}
		if (staging.committed)
		{
			if (!result.committed || result.replacementVersion < staging.version)
				continue;
			if (result.replacementVersion > staging.version)
			{
				// 已切换路由的实体另走激活；对未切换的先清理旧安装，再按新布局重发备份。
				staging.replanning = true;
				if (staging.hasPendingInstall())
					continue;
			}
			else if (staging.replanning)
				continue;
		}
		staging.mayInstall = result.committed;
		if (staging.target != result.replacement || staging.version != result.replacementVersion ||
			staging.committed != result.committed)
		{
			staging.target = result.replacement;
			staging.version = result.replacementVersion;
			staging.committed = result.committed;
			staging.replanning = false;
			staging.targetProcess = result.replacementProcess;
			staging.shrink = std::move(result.shrink);
			staging.nextEntity = 0;
			staging.lastTarget = 0;
			staging.targets.clear();
		}
	}

	auto waiting = cellLosses_.find({reply.lost, reply.session});
	if (waiting == cellLosses_.end())
		return;
	auto& loss = waiting->second;
	if (loss.session != reply.session || loss.managerSession != channel->sessionEpoch())
		return;
	const CellRecovery::LegacyRestoreSource lostSource{reply.lost, loss.process};
	const auto* current = components.findComponentChannel(CELLAPP_TYPE, reply.lost);
	// 同编号的替代进程可能先于范围回执连上，只有旧进程重连才取消恢复。
	const bool oldProcessConnected = current && !current->isDestroyed() && !current->condemn() &&
		lostSource.isSameConnection(loss.session, current->sessionEpoch(), cellProcessOn(*current));

	for (const auto& result : reply.scopes)
	{
		const auto space = result.space;
		const auto scope = result.scope;
		const bool recoverable = CellRecovery::canRecoverManagedSpace(scope);
		const auto group = loss.pending.find(space);
		if (group == loss.pending.end() || scope == Scope::UNKNOWN ||
			(recoverable && loss.process && loss.process != result.sourceProcess))
			continue;
		auto& candidates = group->second;
		const auto hasPendingActivation = [&]()
		{
			return std::any_of(candidates.routed.begin(), candidates.routed.end(), [&](ENTITY_ID id)
			{
				const auto pending = recoveryActivations_.find(id);
				return pending != recoveryActivations_.end() && pending->second.target == reply.lost &&
					pending->second.key.space == space && pending->second.managerSession == loss.managerSession;
			});
		};
		if (scope == Scope::MANAGED || scope == Scope::RETIRED || recoverable ||
			scope == Scope::CLOSING)
		{
			if (!candidates.managed)
			{
				candidates.managed = true;
				++heldCellRecoveryScopes_;
				INFO_MSG(fmt::format("Baseapp::cellRecovery: managed Space held, space={}, cellapp={}, entities={}.\n",
					space, reply.lost, candidates.routed.size()));
			}
			if (recoverable)
			{
				if (!candidates.handoffs.empty() || !candidates.routed.empty())
					confirmedCellLosses_.push_back({reply.lost, loss.session, result.sourceProcess, loss.managerSession,
						space, result.layoutVersion, std::move(candidates.handoffs), std::move(candidates.routed)});
			}
			else if (scope == Scope::CLOSING)
			{
				// 重连也不会补发断链期间的 onLoseCell，保留路由直到收到 REMOVED。
				continue;
			}
			else if (scope == Scope::MANAGED && !oldProcessConnected)
				continue;
			else if (scope == Scope::RETIRED && hasPendingActivation() &&
				!oldProcessConnected)
				continue;
			// 旧 Cell 已重新连接时丢弃本轮断线记录；下一次断线会重新检查路由。
		}
		else if (scope == Scope::REMOVED)
		{
			// 布局已经删除，即使 Base 尚未收到退出确认，也不再保留指向此 Space 的旧路由。
			INFO_MSG(fmt::format("Baseapp::cellRecovery: Space already removed, space={}, cellapp={}.\n",
				space, reply.lost));
			if (!candidates.routed.empty())
				confirmedCellLosses_.push_back({reply.lost, loss.session, 0, loss.managerSession, space, 0,
					{}, std::move(candidates.routed)});
		}
		else if (scope == Scope::LEGACY && !candidates.managed && candidates.handoffs.empty())
		{
			INFO_MSG(fmt::format("Baseapp::cellRecovery: legacy Space, space={}, cellapp={}.\n", space, reply.lost));
			for (const auto id : candidates.routed)
			{
				if (auto* entity = findEntity(id))
					entity->onLegacyTeleportSourceScope(reply.lost, space, lostSource.process);
				loss.legacy.emplace_back(space, id);
			}
		}
		if (scope != Scope::LEGACY || candidates.managed || !candidates.handoffs.empty())
			loss.legacySpaces.erase(space);
		loss.pending.erase(group);
	}
	// 已确定属于分区的交接仍可等待退出确认，但不应阻塞同一进程上的旧式 Space。
	if (!loss.pending.empty() && (loss.legacy.empty() ||
		std::any_of(loss.pending.begin(), loss.pending.end(), [](const auto& entry) { return !entry.second.managed; })))
		return;

	std::vector<ENTITY_ID> legacy;
	std::map<SPACE_ID, LegacySpaceResult> spaces;
	for (const auto& [space, id] : loss.legacy)
	{
		const auto* entity = findEntity(id);
		if (entity && entity->spaceID() == space)
			legacy.push_back(id);
		if (auto result = loss.legacySpaces.extract(space); !result.empty())
			spaces.insert(std::move(result));
	}
	loss.legacy.clear();
	if (loss.pending.empty())
		cellLosses_.erase(waiting);
	if (!oldProcessConnected)
		restoreLegacyCellEntities(lostSource, legacy, true, spaces);
}

void Baseapp::processConfirmedCellLosses()
{
	auto& components = Components::getSingleton();
	auto* manager = components.getCellappmgrChannel();
	if (!manager || manager->isDestroyed() || manager->condemn() != 0)
	{
		confirmedCellLosses_.clear();
		return;
	}

	// 每 Tick 只核对有限数量，不遍历存活 Cell 上的实体。
	constexpr size_t maxPerTick = 64;
	for (size_t i = 0; i < maxPerTick && !confirmedCellLosses_.empty(); ++i)
	{
		auto& batch = confirmedCellLosses_.front();
		// 本批只接受原管理器的结果。换连接后不能沿用旧的恢复范围。
		if (batch.managerSession != manager->sessionEpoch())
		{
			confirmedCellLosses_.pop_front();
			continue;
		}
		const bool isHandoff = !batch.handoffs.empty();
		auto& ids = isHandoff ? batch.handoffs : batch.routed;
		const CellRecovery::LostReal loss{batch.lost, batch.session, batch.process, batch.space, batch.version,
			batch.managerSession};
		SmartPointer<Entity> entity(findEntity(ids.back()));
		const auto activation = recoveryActivations_.find(ids.back());
		bool awaitTeleport = false;
		if (activation != recoveryActivations_.end() && activation->second.target == batch.lost &&
			(activation->second.key.space == batch.space ||
			 (batch.version && activation->second.resumingTeleport)) &&
			(!batch.version || (activation->second.key.replacementVersion <= batch.version &&
				activation->second.targetProcess == batch.process)) &&
			activation->second.managerSession == batch.managerSession)
		{
			if (!batch.version && activation->second.resumingTeleport && entity && entity->cellEntityCall() &&
				entity->cellEntityCall()->componentID() == batch.lost)
			{
				// 旧 Space 删除时，目标进程可能还在等待 Base 应用新 Space 的快照。
				activation->second.spaceRemoved = true;
				activation->second.retryAt = 0;
				awaitTeleport = true;
			}
			else
			{
				if (entity)
					entity->cancelPartitionRestore();
				releaseRecoveryActivation(activation->second.key);
				recoveryActivations_.erase(activation);
			}
		}
		if (entity && batch.version)
		{
			entity->onPartitionCellLost(loss);
			if (recoverPartitionReal(*entity, loss))
				++batch.lostReals;
		}
		else if (!awaitTeleport && entity && !entity->isDestroyed())
		{
			entity->onCellTransferSpaceRemoved(batch.lost, batch.space);
			if (!entity->hasPendingCellTransfer() && entity->spaceID() == batch.space && entity->cellEntityCall() &&
				entity->cellEntityCall()->componentID() == batch.lost)
				entity->loseCell();
		}
		ids.pop_back();
		if (batch.handoffs.empty() && batch.routed.empty())
		{
			INFO_MSG(fmt::format("Baseapp::cellRecovery: checked lost Reals, cellapp={}, space={}, version={}, lost={}.\n",
				batch.lost, batch.space, batch.version, batch.lostReals));
			confirmedCellLosses_.pop_front();
		}
	}
}

bool Baseapp::recoverPartitionReal(Entity& entity, const CellRecovery::LostReal& loss)
{
	if (!entity.markPartitionRealLost(loss))
		return false;

	++confirmedRealLosses_;
	if (entity.partitionRecoveryCellData(loss))
	{
		++confirmedLossesWithBackup_;
		auto& staging = cellRecoveryStaging_[{loss.cellapp, loss.space}];
		staging.loss = loss;
		staging.entities.push_back(entity.id());
	}
	else
	{
		INFO_MSG(fmt::format("Baseapp::cellRecovery: no usable backup, entity={}, space={}, cellapp={}.\n",
			entity.id(), loss.space, loss.cellapp));
		entity.loseCell();
	}
	return true;
}

void Baseapp::processCellRecoveryStaging()
{
	using Retirement = CellRecoveryStaging::Retirement;
	using CellRecovery::RestoreAction;
	auto entry = cellRecoveryStaging_.upper_bound(lastStagingGroup_);
	if (entry == cellRecoveryStaging_.end())
		entry = cellRecoveryStaging_.begin();
	lastStagingGroup_ = entry->first;
	auto& staging = entry->second;
	const auto& loss = staging.loss;
	auto& components = Components::getSingleton();
	auto* manager = components.getCellappmgrChannel();
	const bool managerMatches = manager && !manager->isDestroyed() && manager->condemn() == 0 &&
		manager->sessionEpoch() == loss.managerSession;
	if ((manager && !managerMatches) || isShuttingdown())
		staging.retire(Retirement::Discard);

	const auto now = timestamp();
	const bool retired = staging.retirement != Retirement::None;
	if (staging.retirement != Retirement::Gone && managerMatches && !isShuttingdown() && now >= staging.nextQuery)
	{
		// READY 可以晚于丢失确认，也可能因替代节点变化而撤销。只向原管理器查询。
		staging.nextQuery = now + stampsPerSecond();
		auto* bundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
		bundle->newMessage(CellappmgrInterface::reqCellRecoveryScope);
		(*bundle) << loss.cellapp << loss.cellSession << uint16(1) << loss.cellProcess << loss.space << uint8(1);
		manager->send(bundle);
	}
	constexpr size_t maxPerTick = 8;
	constexpr size_t maxBytesPerTick = 1024 * 1024;
	const bool maySend = !retired && managerMatches && (!staging.committed || staging.mayInstall) &&
		(staging.target || staging.shrink);
	const auto loseOldRoute = [&](ENTITY_ID id)
	{
		if (auto* entity = findEntity(id); entity && entity->isLostPartitionReal(loss))
			entity->loseCell();
	};
	// 单独推进备份分流。离线目标不占发送名额，也不阻塞尚未分流的实体。
	for (size_t work = 0; (retired || maySend) && work < maxPerTick &&
		staging.nextEntity < staging.entities.size(); ++work)
	{
		const auto id = staging.entities[staging.nextEntity++];
		if (retired)
		{
			loseOldRoute(id);
			continue;
		}
		auto* entity = findEntity(id);
		if (!entity || !entity->partitionRecoveryCellData(loss))
			continue;
		COMPONENT_ID target = staging.target;
		uint64 process = staging.targetProcess;
		if (staging.shrink)
		{
			const auto& plan = *staging.shrink;
			float x = 0.f, z = 0.f;
			entity->partitionRecoveryPosition(x, z);
			const auto* cell = plan.layout.cellAt(x, z);
			// 属主的业务实体不按坐标分流，否则新的属主无法接管业务 Space。
			target = entity->isCreatedSpace() ? plan.layout.owner : cell ? cell->cellappID : 0;
			const auto found = plan.processes.find(target);
			if (found == plan.processes.end())
			{
				loseOldRoute(id);
				continue;
			}
			process = found->second;
		}
		auto& queue = staging.targets[target];
		queue.process = process;
		queue.queued.push_back(id);
	}

	size_t remaining = maxPerTick;
	size_t bytes = 0;
	const auto send = [&](Network::Channel& channel, uint64 process, Entity& entity, const std::vector<uint8>& backup)
	{
		if (bytes && backup.size() > maxBytesPerTick - bytes)
			return false;
		auto* bundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
		bundle->newMessage(CellappInterface::reqStageRecoveryCellBackup);
		CellRecovery::StageKey{loss.cellapp, loss.space, loss.layoutVersion, staging.version, entity.id()}.write(*bundle);
		CellRecovery::RecoveryProcesses{CellRecovery::recoveryProcessID(), process}.write(*bundle);
		(*bundle) << static_cast<uint8>(staging.committed ? RestoreAction::Install : RestoreAction::Stage)
			<< static_cast<uint8>(entity.isCreatedSpace()) << entity.pScriptModule()->getUType()
			<< entity.recoveryRoutingEpoch();
		bundle->appendBlob(backup.data(), backup.size());
		channel.send(bundle);
		bytes += backup.size();
		return true;
	};
	const auto retryAt = now + 3 * stampsPerSecond();
	bool hasOutstanding = false;
	if (staging.retirement != Retirement::Gone)
	{
		auto peer = staging.targets.upper_bound(staging.lastTarget);
		// 等回执的窗口按目标隔离，实际工作和备份字节仍共用整个 BaseApp 的 Tick 预算。
		for (size_t checked = 0, count = staging.targets.size(); checked < count && remaining &&
			bytes < maxBytesPerTick; ++checked)
		{
			if (peer == staging.targets.end())
				peer = staging.targets.begin();
			auto& [cid, queue] = *peer++;
			staging.lastTarget = cid;
			if (!queue.unavailable && queue.process && (hasConfirmedCellProcessExit(cid, queue.process) ||
				revokedCellApps_.count({cid, queue.process})))
				staging.confirmTargetUnavailable(queue);
			auto* channel = components.findComponentChannel(CELLAPP_TYPE, cid);
			const bool connected = channel && !channel->isDestroyed() && channel->condemn() == 0;
			for (auto pending = queue.awaiting.begin(); pending != queue.awaiting.end() && remaining &&
				bytes < maxBytesPerTick;)
			{
				const auto id = pending->first;
				if (queue.unavailable)
				{
					pending = queue.awaiting.erase(pending);
					--remaining;
					if (retired)
						loseOldRoute(id);
					continue;
				}
				auto& request = pending->second;
				if (!connected || (request.retryAt > now && request.session == channel->sessionEpoch()))
				{
					++pending;
					continue;
				}
				auto* entity = findEntity(id);
				const auto* backup = entity ? entity->partitionRecoveryCellData(loss) : nullptr;
				if (request.discarding || retired || staging.replanning || !backup)
				{
					--remaining;
					if (!staging.committed)
					{
						pending = queue.awaiting.erase(pending);
						continue;
					}
					request.discarding = true;
					sendRecoveryAction(*channel, {loss.cellapp, loss.space, loss.layoutVersion, staging.version, id},
						queue.process, RestoreAction::Discard);
				}
				else
				{
					if (!maySend || staging.replanning)
					{
						++pending;
						continue;
					}
					--remaining;
					if (!send(*channel, queue.process, *entity, *backup))
						break;
				}
				request.session = channel->sessionEpoch();
				request.retryAt = retryAt;
				++pending;
			}
			while (!retired && !staging.replanning && !queue.unavailable && maySend && connected &&
				remaining && bytes < maxBytesPerTick && !queue.queued.empty() && queue.awaiting.size() < maxPerTick)
			{
				--remaining;
				const auto id = queue.queued.front();
				auto* entity = findEntity(id);
				const auto* backup = entity ? entity->partitionRecoveryCellData(loss) : nullptr;
				if (backup)
				{
					if (!send(*channel, queue.process, *entity, *backup))
						break;
					queue.awaiting.emplace(id, CellRecoveryStaging::Pending{channel->sessionEpoch(), retryAt});
				}
				queue.queued.pop_front();
			}
		}
		hasOutstanding = std::any_of(staging.targets.begin(), staging.targets.end(), [&](const auto& peer)
		{
			const auto& queue = peer.second;
			return (staging.committed && !queue.awaiting.empty()) || (!retired && !queue.queued.empty());
		});
	}
	if ((retired || (staging.committed && !staging.replanning)) && staging.nextEntity == staging.entities.size() &&
		!hasOutstanding && !staging.activating)
		cellRecoveryStaging_.erase(entry);
}

void Baseapp::releaseRecoveryActivation(const CellRecovery::StageKey& key)
{
	const auto staging = cellRecoveryStaging_.find({key.lost, key.space});
	if (staging != cellRecoveryStaging_.end() && staging->second.loss.layoutVersion == key.originalVersion &&
		staging->second.activating)
		--staging->second.activating;
}

void Baseapp::onStageRecoveryCellBackup(Network::Channel* channel, MemoryStream& stream)
{
	using CellRecovery::RestoreAction;
	using Retirement = CellRecoveryStaging::Retirement;
	BoundedStreamReader reader(stream);
	CellRecovery::StageKey key;
	CellRecovery::RecoveryProcesses processes;
	uint8 action = 0;
	uint8 accepted = 0;
	uint8 resumeTeleport = 0;
	const bool parsed = key.read(reader) && processes.read(reader) && reader.read(action) &&
		action <= static_cast<uint8>(RestoreAction::ResumeTeleport) && reader.read(accepted) && accepted <= 1 &&
		(reader.empty() || (action == static_cast<uint8>(RestoreAction::Activate) && accepted &&
			reader.read(resumeTeleport) && resumeTeleport == 1 && reader.empty()));
	stream.done();
	auto& components = Components::getSingleton();
	if (!parsed || !channel || channel->isExternal() || channel->isDestroyed() ||
		channel->condemn() != 0 || !components.isExpectedComponentChannel(CELLAPP_TYPE, channel) ||
		processes.base != CellRecovery::recoveryProcessID())
		return;
	const auto operation = static_cast<RestoreAction>(action);
	if (operation == RestoreAction::Activate || operation == RestoreAction::Discard ||
		operation == RestoreAction::ResumeTeleport)
	{
		const auto pending = recoveryActivations_.find(key.entity);
		if (pending != recoveryActivations_.end() && pending->second.key == key &&
			pending->second.targetProcess == processes.target && pending->second.target == channel->componentID() &&
			pending->second.session == channel->sessionEpoch())
		{
			if (pending->second.resumingTeleport)
			{
				if (operation == RestoreAction::ResumeTeleport && accepted)
				{
					const bool spaceRemoved = pending->second.spaceRemoved;
					releaseRecoveryActivation(key);
					recoveryActivations_.erase(pending);
					auto* entity = findEntity(key.entity);
					if (spaceRemoved && entity && entity->spaceID() == key.space && entity->cellEntityCall() &&
						entity->cellEntityCall()->componentID() == channel->componentID())
						entity->loseCell();
				}
				return;
			}
			if (operation == RestoreAction::ResumeTeleport)
				return;
			if (pending->second.discarding != (operation == RestoreAction::Discard))
				return;
			const auto staging = cellRecoveryStaging_.find({key.lost, key.space});
			const bool gone = staging != cellRecoveryStaging_.end() &&
				staging->second.loss.layoutVersion == key.originalVersion && staging->second.retirement == Retirement::Gone;
			SmartPointer<Entity> entity(findEntity(key.entity));
			const bool applies = operation == RestoreAction::Activate && entity && entity->partitionRestorePending() &&
				entity->spaceID() == key.space && entity->cellEntityCall() &&
				entity->cellEntityCall()->componentID() == channel->componentID();
			const bool resume = applies && accepted && !gone && resumeTeleport;
			if (resume)
			{
				pending->second.resumingTeleport = true;
				pending->second.retryAt = timestamp() + 3 * stampsPerSecond();
			}
			else
			{
				releaseRecoveryActivation(key);
				recoveryActivations_.erase(pending);
			}
			if (!applies)
				return;
			if (accepted && !gone)
			{
				entity->finishPartitionRestore();
				// Base 已解除恢复等待，Cell 才能执行回调里提交的跨 Space 传送。
				if (resume && !entity->isDestroyed() && entity->cellEntityCall() &&
					entity->cellEntityCall()->componentID() == channel->componentID() && entity->spaceID() == key.space)
					sendRecoveryAction(*channel, key, processes.target, RestoreAction::ResumeTeleport);
				INFO_MSG(fmt::format("Baseapp::cellRecovery: restored entity={}, space={}, version={}, target={}.\n",
					key.entity, key.space, key.replacementVersion, channel->componentID()));
			}
			else
			{
				// 同一个替代进程已明确拒绝激活，不能留下指向未安装实体的 Cell 引用。
				entity->cancelPartitionRestore();
				entity->onLoseCell(channel, stream);
			}
			return;
		}
		if (operation != RestoreAction::Discard)
			return;
	}

	const auto entry = cellRecoveryStaging_.find({key.lost, key.space});
	if (entry == cellRecoveryStaging_.end())
		return;
	auto& staging = entry->second;
	if ((operation != RestoreAction::Stage) != staging.committed || key.originalVersion != staging.loss.layoutVersion ||
		key.replacementVersion != staging.version || staging.retirement == Retirement::Gone)
		return;
	const auto target = channel->componentID();
	const auto peer = staging.targets.find(target);
	if (peer == staging.targets.end() || processes.target != peer->second.process)
		return;
	auto& queue = peer->second;
	const auto pending = queue.awaiting.find(key.entity);
	if (pending == queue.awaiting.end() || pending->second.discarding != (operation == RestoreAction::Discard) ||
		channel->sessionEpoch() != pending->second.session)
		return;
	auto& request = pending->second;
	const auto targetProcess = queue.process;
	const auto targetSession = request.session;
	if (operation == RestoreAction::Discard)
	{
		if (accepted)
		{
			queue.awaiting.erase(pending);
			INFO_MSG(fmt::format("Baseapp::cellRecovery: discarded installation, entity={}, space={}, version={}, target={}.\n",
				key.entity, key.space, key.replacementVersion, target));
			if (auto* entity = findEntity(key.entity); staging.retirement != Retirement::None &&
				entity && entity->isLostPartitionReal(staging.loss))
				entity->loseCell();
		}
		return;
	}

	auto* entity = findEntity(key.entity);
	if (operation == RestoreAction::Install && accepted)
	{
		const auto* manager = components.getCellappmgrChannel();
		if (isShuttingdown() || staging.retirement != Retirement::None || staging.replanning ||
			queue.unavailable || hasConfirmedCellProcessExit(target, targetProcess) || !manager ||
			manager->isDestroyed() || manager->condemn() != 0 || manager->sessionEpoch() != staging.loss.managerSession ||
			!entity || !entity->routeRecoveredCell(staging.loss, *channel, targetProcess))
		{
			request.discarding = true;
			request.retryAt = timestamp() + 3 * stampsPerSecond();
			sendRecoveryAction(*channel, key, targetProcess, RestoreAction::Discard);
			return;
		}
		queue.awaiting.erase(pending);
		const bool hasClient = entity->pScriptModule()->hasClient() && static_cast<Proxy*>(entity)->hasClient();
		if (hasClient)
		{
			// 切到恢复后的 Cell 前，客户端需要先清掉原视野和场景数据。
			auto* bundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
			bundle->newMessage(ClientInterface::onEntityLeaveSpace);
			(*bundle) << key.entity;
			static_cast<Proxy*>(entity)->sendToClient(ClientInterface::onEntityLeaveSpace, bundle);
		}
		recoveryActivations_.emplace(key.entity, RecoveryActivation{key, target, targetProcess,
			targetSession, staging.loss.managerSession, timestamp() + 3 * stampsPerSecond()});
		++staging.activating;
		sendRecoveryAction(*channel, key, targetProcess, RestoreAction::Activate, hasClient);
		return;
	}
	// 暂停或重规划期间的拒绝不能判定备份无效。原方案恢复后可重发，换版则按旧安装清理。
	if (operation == RestoreAction::Install && staging.retirement == Retirement::None &&
		(staging.replanning || !staging.mayInstall || queue.unavailable))
		return;
	queue.awaiting.erase(pending);
	if (!entity || !entity->isLostPartitionReal(staging.loss))
		return;
	if (accepted)
	{
		++stagedCellRecoveryReceipts_;
		INFO_MSG(fmt::format("Baseapp::cellRecovery: backup staged, entity={}, space={}, version={}, target={}.\n",
			key.entity, key.space, key.replacementVersion, target));
	}
	else
	{
		WARNING_MSG(fmt::format("Baseapp::cellRecovery: restore step rejected, action={}, entity={}, space={}, version={}, target={}.\n",
			action, key.entity, key.space, key.replacementVersion, target));
		// 预存失败还可以正式安装。当前替代 Cell 明确拒绝安装时，旧路由已无法使用。
		if (operation == RestoreAction::Install)
			entity->loseCell();
	}
}

void Baseapp::processRecoveryActivations()
{
	auto& components = Components::getSingleton();
	const auto now = timestamp();
	auto pending = recoveryActivations_.upper_bound(lastRecoveryActivation_);
	const auto count = std::min<size_t>(8, recoveryActivations_.size());
	for (size_t i = 0; i < count; ++i)
	{
		if (pending == recoveryActivations_.end())
			pending = recoveryActivations_.begin();
		auto current = pending++;
		lastRecoveryActivation_ = current->first;
		auto& activation = current->second;
		const auto staging = cellRecoveryStaging_.find({activation.key.lost, activation.key.space});
		const bool gone = staging != cellRecoveryStaging_.end() &&
			staging->second.loss.layoutVersion == activation.key.originalVersion &&
			staging->second.retirement == CellRecoveryStaging::Retirement::Gone;
		auto* entity = findEntity(current->first);
		const bool sameCell = entity && entity->cellEntityCall() &&
			entity->cellEntityCall()->componentID() == activation.target;
		const bool currentRoute = sameCell && entity->spaceID() == activation.key.space;
		activation.spaceRemoved |= gone;
		// 目标的进程退出由 Space 级查询收口；不能在布局明确前丢掉新路由的备份。
		const bool recentlyExited = hasConfirmedCellProcessExit(activation.target, activation.targetProcess);
		const bool removedRouteExited = activation.resumingTeleport && activation.spaceRemoved && currentRoute &&
			(recentlyExited || activation.targetExited);
		if (recentlyExited && !removedRouteExited)
			continue;
		if (activation.spaceRemoved && (!activation.resumingTeleport || !sameCell || removedRouteExited))
		{
			const bool loseOldRoute = currentRoute && (entity->partitionRestorePending() || activation.resumingTeleport);
			releaseRecoveryActivation(activation.key);
			recoveryActivations_.erase(current);
			if (loseOldRoute)
				entity->loseCell();
			continue;
		}
		if (now < activation.retryAt)
			continue;
		auto* channel = components.findComponentChannel(CELLAPP_TYPE, activation.target);
		activation.retryAt = now + 3 * stampsPerSecond();
		if (!channel || channel->isDestroyed() || channel->condemn() != 0)
			continue;
		activation.session = channel->sessionEpoch();
		if (activation.resumingTeleport)
		{
			// 本地换图已更新 Space 时仍允许补发，直到 Cell 确认收到新路由的应用回执。
			if (sameCell)
				sendRecoveryAction(*channel, activation.key, activation.targetProcess, CellRecovery::RestoreAction::ResumeTeleport);
			else
			{
				releaseRecoveryActivation(activation.key);
				recoveryActivations_.erase(current);
			}
			continue;
		}
		if (!currentRoute)
		{
			activation.discarding = true;
			sendRecoveryAction(*channel, activation.key, activation.targetProcess, CellRecovery::RestoreAction::Discard);
			continue;
		}
		const bool hasClient = entity->pScriptModule()->hasClient() && static_cast<Proxy*>(entity)->hasClient();
		sendRecoveryAction(*channel, activation.key, activation.targetProcess, CellRecovery::RestoreAction::Activate, hasClient);
	}
}

void Baseapp::queueRecoveryPeer(COMPONENT_ID cid, const SpaceLayout::CellPeerRoute& address, uint64 process)
{
	if (!process || revokedCellApps_.count({cid, process}) || hasConfirmedCellProcessExit(cid, process))
		return;
	auto* channel = Components::getSingleton().findComponentChannel(CELLAPP_TYPE, cid);
	if (channel && !channel->isDestroyed() && channel->condemn() == 0)
		return;
	const Network::Address endpoint(address.internalIP, address.internalPort);
	const auto saved = recoveryPeers_.find(cid);
	if (saved != recoveryPeers_.end() && saved->second.process == process && *saved->second.component.pIntAddr == endpoint)
		return;

	// 目标可能在本 Base 得到方案前就断链，此时只能用管理器确认的注册地址。
	forgetRecoveryPeer(cid);
	auto& savedPeer = recoveryPeers_[cid];
	savedPeer.process = process;
	auto& peer = savedPeer.component;
	peer.uid = getUserUID();
	peer.cid = cid;
	peer.componentType = CELLAPP_TYPE;
	peer.pid = address.pid;
	peer.globalOrderid = address.globalOrder;
	peer.groupOrderid = address.groupOrder;
	peer.gus = address.gus;
	peer.extradata3 = 0;
	peer.pIntAddr.reset(new Network::Address(endpoint));
	peer.pExtAddr.reset(new Network::Address(address.externalIP, address.externalPort));
	std::memcpy(peer.username, address.username.c_str(), address.username.size() + 1);
	std::memcpy(peer.externalAddressEx, address.externalAddress.c_str(), address.externalAddress.size() + 1);
}

void Baseapp::cancelRecoveryConnection()
{
	recoveryEndpoint_.reset();
	if (auto* channel = std::exchange(recoveryChannel_, nullptr))
		channel->condemn("CellApp recovery registration not confirmed");
}

void Baseapp::forgetRecoveryPeer(COMPONENT_ID cid)
{
	if (recoveryPeer_ == cid)
		cancelRecoveryConnection();
	recoveryPeers_.erase(cid);
}

void Baseapp::reconnectRecoveryPeer()
{
	const auto now = timestamp();
	auto& components = Components::getSingleton();
	if (isShuttingdown())
	{
		cancelRecoveryConnection();
		recoveryPeers_.clear();
		return;
	}
	if (recoveryChannel_)
	{
		if (now >= recoveryConnectDeadline_ || recoveryChannel_->condemn() != 0)
			cancelRecoveryConnection();
		return;
	}
	if (!recoveryEndpoint_)
	{
		if (now < nextRecoveryConnect_)
			return;
		auto next = recoveryPeers_.upper_bound(recoveryPeer_);
		if (next == recoveryPeers_.end())
			next = recoveryPeers_.begin();
		recoveryPeer_ = next->first;
		const auto needsPeer = [this](const auto& entry) { return entry.second.target == recoveryPeer_; };
		const auto needsStagingPeer = [this](const auto& entry) { return entry.second.hasTarget(recoveryPeer_); };
		const auto loss = cellLosses_.lower_bound({recoveryPeer_, 0});
		const bool hasLoss = loss != cellLosses_.end() && loss->first.first == recoveryPeer_;
		if (hasConfirmedCellProcessExit(recoveryPeer_, next->second.process) ||
			components.findComponentChannel(CELLAPP_TYPE, recoveryPeer_) ||
			(!hasLoss && !cellHandoffsByPeer_.count(recoveryPeer_) &&
			 !std::any_of(cellRecoveryStaging_.begin(), cellRecoveryStaging_.end(), needsStagingPeer) &&
			 !std::any_of(recoveryActivations_.begin(), recoveryActivations_.end(), needsPeer)))
		{
			forgetRecoveryPeer(recoveryPeer_);
			return;
		}

		// 只由 Base 重连，使用断线前登记的地址，不阻塞游戏 Tick。
		nextRecoveryConnect_ = now + stampsPerSecond();
		recoveryEndpoint_.reset(Network::EndPoint::createPoolObject(OBJECTPOOL_POINT));
		auto& endpoint = *recoveryEndpoint_;
		endpoint.socket(SOCK_STREAM);
		if (!endpoint.good() || endpoint.setnonblocking(true) != 0)
		{
			recoveryEndpoint_.reset();
			return;
		}
		endpoint.addr(*next->second.component.pIntAddr);
		endpoint.setnodelay(true);
		if (endpoint.connect(false) != 0)
		{
			const int error = kbe_lasterror();
#if KBE_PLATFORM == PLATFORM_WIN32
			const bool connecting = error == WSAEWOULDBLOCK || error == WSAEINPROGRESS;
#else
			const bool connecting = error == EINPROGRESS || error == EINTR;
#endif
			if (!connecting)
			{
				recoveryEndpoint_.reset();
				return;
			}
		}
		recoveryConnectDeadline_ = now + 2 * stampsPerSecond();
	}

	auto& endpoint = *recoveryEndpoint_;
	if (endpoint.getremoteaddress(nullptr, nullptr) != 0)
	{
		int error = 0;
		socklen_t length = sizeof(error);
		if (now >= recoveryConnectDeadline_ ||
			getsockopt(endpoint.socket(), SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &length) != 0 ||
			error != 0)
			recoveryEndpoint_.reset();
		return;
	}

	auto& saved = recoveryPeers_.at(recoveryPeer_);
	const auto& peer = saved.component;
	const auto* route = components.findComponent(recoveryPeer_);
	if (hasConfirmedCellProcessExit(recoveryPeer_, saved.process) ||
		(route && (route->componentType != CELLAPP_TYPE || route->pChannel ||
		 !route->pIntAddr || !(*route->pIntAddr == *peer.pIntAddr) || (route->pid && peer.pid && route->pid != peer.pid))))
	{
		forgetRecoveryPeer(recoveryPeer_);
		return;
	}
	// TCP 已建立，但注册用途可能已换成同编号的新进程；在收到同实例回执前不提供实体路由。
	if (components.registerConnectedComponent(saved.component, recoveryEndpoint_.release(),
		recoveryPeer_, false, &recoveryChannel_) == 0)
		recoveryConnectDeadline_ = now + 2 * stampsPerSecond();
}

void Baseapp::onCellRecoveryPeerProcess(Network::Channel* channel, uint64 process)
{
	if (!channel || !channel->isInternal() || channel->isDestroyed() || channel->condemn() != 0 ||
		!process || isShuttingdown())
		return;
	const auto cid = channel->componentID();
	auto& components = Components::getSingleton();
	if (channel != recoveryChannel_)
	{
		if (components.isExpectedComponentChannel(CELLAPP_TYPE, channel))
		{
			const auto known = cellProcessOn(*channel);
			if ((!known || known == process) && revokedCellApps_.count({cid, process}))
			{
				channel->condemn("CellApp run authorization revoked");
				return;
			}
			if (!known)
				cellProcesses_[cid] = {channel->sessionEpoch(), process, {}};
		}
		return;
	}

	const auto saved = recoveryPeers_.find(cid);
	if (cid != recoveryPeer_ || saved == recoveryPeers_.end() || saved->second.process != process ||
		revokedCellApps_.count({cid, process}) || hasConfirmedCellProcessExit(cid, process))
	{
		forgetRecoveryPeer(recoveryPeer_);
		return;
	}
	if (timestamp() >= recoveryConnectDeadline_)
	{
		cancelRecoveryConnection();
		return;
	}
	const auto& peer = saved->second.component;
	auto* route = components.findComponent(cid);
	if (!route)
	{
		std::string externalAddress(peer.externalAddressEx);
		components.addComponent(peer.uid, peer.username, CELLAPP_TYPE, peer.cid, peer.globalOrderid,
			peer.groupOrderid, peer.gus, peer.pIntAddr->ip, peer.pIntAddr->port, peer.pExtAddr->ip,
			peer.pExtAddr->port, externalAddress, peer.pid, peer.cpu, peer.mem, peer.usedmem,
			peer.extradata, peer.extradata1, peer.extradata2, peer.extradata3, channel);
		route = components.findComponent(CELLAPP_TYPE, peer.uid, cid);
	}
	else if (route->componentType == CELLAPP_TYPE && !route->pChannel && route->pIntAddr &&
		*route->pIntAddr == *peer.pIntAddr && (!route->pid || !peer.pid || route->pid == peer.pid))
		route->pChannel = channel;

	if (route && route->pChannel == channel)
	{
		cellProcesses_[cid] = {channel->sessionEpoch(), process, {}};
		recoveryChannel_ = nullptr;
		INFO_MSG(fmt::format("Baseapp::cellRecovery: reconnected CellApp {}, process={}.\n", cid, process));
	}
	forgetRecoveryPeer(cid);
}

void Baseapp::onRecoveryCellBackup(Network::Channel* channel, MemoryStream& stream)
{
	BoundedStreamReader reader(stream);
	ENTITY_ID id = 0;
	if (channel && channel->isInternal() && !channel->isDestroyed() && channel->condemn() == 0 &&
		reader.read(id) && id > 0)
	{
		SmartPointer<Entity> entity(findEntity(id));
		if (entity)
		{
			stream.read_skip(sizeof(id));
			entity->onRecoveryCellBackup(*channel, stream);
		}
	}
	stream.done();
}

void Baseapp::restoreLegacyCellEntities(CellRecovery::LegacyRestoreSource source,
	const std::vector<ENTITY_ID>& ids, bool excludeTransfers, const std::map<SPACE_ID, LegacySpaceResult>& spaces)
{
	RestoreEntityHandler* handler = nullptr;
	for (const auto id : ids)
	{
		SmartPointer<Entity> entity(findEntity(id));
		if (!entity || !entity->cellEntityCall() || entity->cellEntityCall()->componentID() != source.cid ||
			(excludeTransfers && entity->hasPendingCellTransfer()))
			continue;
		const auto backupProcess = entity->recoveryCellBackupProcess(source.cid);
		if (source.process && backupProcess && source.process != backupProcess)
			continue;

		auto* cell = entity->cellEntityCall();
		S_RELEASE(cell);
		entity->cellEntityCall(nullptr);
		entity->onCellAppDeath(ServerConfig::getSingleton().getCellAppMgr().cellappmgr_space_partitioning_enabled);
		entity->installCellDataAttr(entity->getCellData());
		if (entity->isDestroyed())
			continue;
		if (!handler)
			handler = &legacyRestoreHandler(source);
		handler->pushEntity(id);
	}
	if (handler)
	{
		for (const auto& [space, result] : spaces)
			handler->onRestoreSpaceCellFromOtherBaseapp(result.cellapp, space,
				result.entity, result.type, result.destroyed);
	}
}

RestoreEntityHandler& Baseapp::legacyRestoreHandler(CellRecovery::LegacyRestoreSource source)
{
	for (const auto& handler : pRestoreEntityHandlers_)
	{
		if (handler->source() == source)
			return *handler;
	}
	auto* handler = new RestoreEntityHandler(source, networkInterface());
	pRestoreEntityHandlers_.emplace_back(handler);
	return *handler;
}

void Baseapp::recoverLegacyTeleportSource(Entity& entity, const CellRecovery::LostReal& loss)
{
	SmartPointer<Entity> held(&entity);
	const auto id = entity.id();
	const bool createdSpace = entity.isCreatedSpace();
	if (entity.prepareLegacyTeleportRecovery(loss))
	{
		legacyRestoreHandler({loss.cellapp, loss.cellProcess}).pushEntity(id);
		return;
	}
	WARNING_MSG(fmt::format("Baseapp::cellRecovery: no usable teleport source backup, entity={}, "
		"cellapp={}, space={}.\n", id, loss.cellapp, loss.space));
	if (!entity.isDestroyed() && entity.spaceID() == loss.space && entity.cellEntityCall() &&
		entity.cellEntityCall()->componentID() == loss.cellapp && !entity.hasPendingCellTransfer())
		entity.loseCell();
	if (createdSpace)
		legacyRestoreHandler({loss.cellapp, loss.cellProcess}).failSpace(id, loss.space);
}
}
