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


#include "cellappmgr.h"
#include "cellapp_placement.h"
#include "server/component_routing_guard.h"
#include "server/bounded_stream_reader.h"
#include "server/space_partitioning.h"
#include "cellappmgr_interface.h"
#include "network/common.h"
#include "network/tcp_packet.h"
#include "network/udp_packet.h"
#include "network/message_handler.h"
#include "thread/threadpool.h"
#include "server/components.h"
#include "helper/console_helper.h"

#include <algorithm>
#include <cmath>

#include "../../server/baseapp/baseapp_interface.h"
#include "../../server/cellapp/cellapp_interface.h"
#include "../../server/dbmgr/dbmgr_interface.h"

namespace KBEngine{
	
ServerConfig g_serverConfig;
KBE_SINGLETON_INIT(Cellappmgr);

namespace
{
const size_t ENTITY_TYPE_MAX_LENGTH = 128;

bool validateCreateSpaceRequest(const MemoryStream& stream)
{
	BoundedStreamReader reader(stream);
	ENTITY_ID entityID = 0;
	uint32 cellappIndex = 0;
	COMPONENT_ID componentID = 0;
	return reader.skipString(ENTITY_TYPE_MAX_LENGTH, false) &&
		reader.read(entityID) && entityID > 0 &&
		reader.read(cellappIndex) &&
		reader.read(componentID) && componentID > 0 &&
		reader.skip(sizeof(uint8));
}

bool validateRestoreSpaceRequest(const MemoryStream& stream)
{
	BoundedStreamReader reader(stream);
	ENTITY_ID entityID = 0;
	COMPONENT_ID componentID = 0;
	SPACE_ID spaceID = 0;
	return reader.skipString(ENTITY_TYPE_MAX_LENGTH, false) &&
		reader.read(entityID) && entityID > 0 &&
		reader.read(componentID) && componentID > 0 &&
		reader.read(spaceID) && spaceID > 0 &&
		reader.skip(sizeof(COMPONENT_ID) + sizeof(uint8));
}

bool validateForwardHeader(const MemoryStream& stream)
{
	BoundedStreamReader reader(stream);
	COMPONENT_ID senderID = 0;
	COMPONENT_ID targetID = 0;
	return reader.read(senderID) && reader.read(targetID);
}

bool isAvailableCellappTarget(Components::ComponentInfos* infos, bool requireRunning)
{
	return infos != NULL && infos->cid != 0 && infos->pChannel != NULL &&
		!infos->pChannel->isExternal() && !infos->pChannel->isDestroyed() &&
		infos->pChannel->condemn() == 0 &&
		infos->pChannel->componentID() == infos->cid &&
		(!requireRunning || infos->state == COMPONENT_STATE_RUN);
}
}

class AppForwardItem : public ForwardItem
{
public:
	virtual bool isOK()
	{
		// 必须存在一个准备好的进程
		Components::COMPONENTS& cts = Components::getSingleton().getComponents(CELLAPP_TYPE);
		Components::COMPONENTS::iterator ctiter = cts.begin();
		for (; ctiter != cts.end(); ++ctiter)
		{
			if (Cellappmgr::getSingleton().componentReady((*ctiter).cid))
			{
				std::map< COMPONENT_ID, Cellapp >& cellapps = Cellappmgr::getSingleton().cellapps();
				std::map< COMPONENT_ID, Cellapp >::iterator cellapp_iter = cellapps.find((*ctiter).cid);
				if (cellapp_iter == cellapps.end())
					continue;

				if ((cellapp_iter->second.flags() & APP_FLAGS_NOT_PARTCIPATING_LOAD_BALANCING) > 0)
					continue;

				if (cellapp_iter->second.isDestroyed())
					continue;

				if (cellapp_iter->second.initProgress() < 1.f)
					continue;

				return true;
			}
		}

		return false;
	}
};

//-------------------------------------------------------------------------------------
Cellappmgr::Cellappmgr(Network::EventDispatcher& dispatcher, 
			 Network::NetworkInterface& ninterface, 
			 COMPONENT_TYPE componentType,
			 COMPONENT_ID componentID):
	ServerApp(dispatcher, ninterface, componentType, componentID),
	gameTimer_(),
	forward_anywhere_cellapp_messagebuffer_(ninterface, CELLAPP_TYPE),
	forward_cellapp_messagebuffer_(ninterface),
	bestCellappID_(0),
	cellapps_(),
	cellapp_cids_(),
	spacePartitioningMode_(0),
	queuedSpaceIDs_()
{
	KBEngine::Network::MessageHandlers::pMainMessageHandlers = &CellappmgrInterface::messageHandlers;
}

//-------------------------------------------------------------------------------------
Cellappmgr::~Cellappmgr()
{
	cellapps_.clear();
	cellapp_cids_.clear();
}

//-------------------------------------------------------------------------------------
bool Cellappmgr::run()
{
	return ServerApp::run();
}

//-------------------------------------------------------------------------------------
void Cellappmgr::onRegisterNewApp(Network::Channel* pChannel,
	int32 uid, std::string& username,
	COMPONENT_TYPE componentType, COMPONENT_ID componentID,
	COMPONENT_ORDER globalorderID, COMPONENT_ORDER grouporderID,
	uint32 intaddr, uint16 intport, uint32 extaddr, uint16 extport,
	std::string& extaddrEx)
{
	if (componentType == CELLAPP_TYPE && spacePartitioningEnabled())
	{
		bool recovering = lostPartitionCells_.count(componentID) != 0;
		for (auto it = disconnectedCellProcesses_.lower_bound({componentID, 0});
			!recovering && it != disconnectedCellProcesses_.end() && it->first.first == componentID; ++it)
			recovering = it->second.lease.granted() && !it->second.revoked;
		if (recovering)
		{
			WARNING_MSG(fmt::format("Cellappmgr::onRegisterNewApp: CellApp({}) recovery is still in progress.\n",
				componentID));
			if (pChannel)
				pChannel->condemn("CellApp recovery is still in progress");
			return;
		}
	}

	if (!registerNewApp(pChannel, uid, username, componentType, componentID,
		globalorderID, grouporderID, intaddr, intport, extaddr, extport, extaddrEx))
	{
		if (pChannel && pChannel->isInternal() && componentType == CELLAPP_TYPE)
			pChannel->condemn("CellApp registration rejected");
		return;
	}

	// Create manager state only for an authenticated CellApp registration.
	// 只为已完成身份与 Channel 绑定的 CellApp 注册创建管理器运行状态。
	if (componentType == CELLAPP_TYPE && cellapps_.find(componentID) == cellapps_.end())
	{
		cellapps_.insert(std::make_pair(componentID, Cellapp()));
		INFO_MSG(fmt::format("Cellappmgr::onRegisterNewApp: added registered CellApp({}).\n",
			componentID));
	}
	if (componentType == CELLAPP_TYPE || componentType == BASEAPP_TYPE)
		for (const auto& [cid, process] : revokedCellApps_)
			sendCellRunRevoked(*pChannel, componentType, cid, process);
}

//-------------------------------------------------------------------------------------
std::map< COMPONENT_ID, Cellapp >& Cellappmgr::cellapps()
{
	return cellapps_;
}

//-------------------------------------------------------------------------------------
uint32 Cellappmgr::readyForLoginApps()
{
	uint32 count = 0;
	for (std::map< COMPONENT_ID, Cellapp >::const_iterator iter = cellapps_.begin(); iter != cellapps_.end(); ++iter)
	{
		if (!iter->second.isDestroyed() && iter->second.spacePartitioningConfirmed() &&
			iter->second.initProgress() >= 1.f)
			++count;
	}
	return count;
}

//-------------------------------------------------------------------------------------
uint32 Cellappmgr::totalReadyForLoginApps()
{
	uint32 count = 0;
	for (std::map< COMPONENT_ID, Cellapp >::const_iterator iter = cellapps_.begin(); iter != cellapps_.end(); ++iter)
	{
		if (!iter->second.isDestroyed())
			++count;
	}
	return count;
}

//-------------------------------------------------------------------------------------
float Cellappmgr::minReadyForLoginProgress()
{
	float progress = 1.f;
	bool found = false;
	for (std::map< COMPONENT_ID, Cellapp >::const_iterator iter = cellapps_.begin(); iter != cellapps_.end(); ++iter)
	{
		if (iter->second.isDestroyed())
			continue;
		found = true;
		progress = std::min(progress, iter->second.initProgress());
	}
	return found ? progress : 0.f;
}

//-------------------------------------------------------------------------------------
bool Cellappmgr::readyForLogin()
{
	const uint32 total = totalReadyForLoginApps();
	return total > 0 && readyForLoginApps() == total;
}

//-------------------------------------------------------------------------------------
bool Cellappmgr::initializeWatcher()
{
	WATCH_OBJECT("readiness/readyForLogin", this, &Cellappmgr::readyForLogin);
	WATCH_OBJECT("readiness/readyApps", this, &Cellappmgr::readyForLoginApps);
	WATCH_OBJECT("readiness/totalApps", this, &Cellappmgr::totalReadyForLoginApps);
	WATCH_OBJECT("readiness/minProgress", this, &Cellappmgr::minReadyForLoginProgress);
	WATCH_OBJECT("spacePartitioning/enabled", this, &Cellappmgr::spacePartitioningEnabled);
	WATCH_OBJECT("spacePartitioning/confirmedApps", this, &Cellappmgr::spacePartitioningConfirmedApps);
	WATCH_OBJECT("spacePartitioning/managedSpaces", this, &Cellappmgr::managedSpaceCount);
	WATCH_OBJECT("spacePartitioning/dynamicEnabled", this, &Cellappmgr::spaceBalanceEnabled);
	WATCH_OBJECT("spacePartitioning/automaticSplitRequests", this, &Cellappmgr::automaticSplitRequests);
	WATCH_OBJECT("cellRecovery/waitingForExit", this, &Cellappmgr::lostPartitionCellsWaiting);
	WATCH_OBJECT("cellRecovery/confirmedExits", this, &Cellappmgr::lostPartitionCellsExited);
	WATCH_OBJECT("cellRecovery/preparedReplacements", this, &Cellappmgr::preparedCellReplacements);
	WATCH_OBJECT("allocation/confirmedSpaces", this, &Cellappmgr::confirmedSpaceCount);
	WATCH_OBJECT("allocation/pendingSpaces", this, &Cellappmgr::pendingSpaceCount);
	WATCH_OBJECT("allocation/minAssignedSpaces", this, &Cellappmgr::minAssignedSpaceCount);
	WATCH_OBJECT("allocation/maxAssignedSpaces", this, &Cellappmgr::maxAssignedSpaceCount);
	WATCH_OBJECT("allocation/minPendingWitnesses", this, &Cellappmgr::minPendingWitnessCount);
	WATCH_OBJECT("allocation/maxPendingWitnesses", this, &Cellappmgr::maxPendingWitnessCount);
	WATCH_OBJECT("allocation/minActiveWitnesses", this, &Cellappmgr::minActiveWitnessCount);
	WATCH_OBJECT("allocation/maxActiveWitnesses", this, &Cellappmgr::maxActiveWitnessCount);
	WATCH_OBJECT("allocation/witnessPendingPressureWeight", this, &Cellappmgr::witnessPendingPressureWeight);
	return ServerApp::initializeWatcher();
}

//-------------------------------------------------------------------------------------
void Cellappmgr::removeCellapp(COMPONENT_ID cid, uint64 session)
{
	onSpaceLayoutCellLost(cid, session);
	std::map< COMPONENT_ID, Cellapp >::iterator iter = cellapps_.find(cid);
	if (iter != cellapps_.end())
	{
		WARNING_MSG(fmt::format("Cellappmgr::removeCellapp: erase cellapp[{0}], currsize={1}\n",
			cid, (cellapps_.size() - 1)));

		cellapps_.erase(iter);
		
		std::vector<COMPONENT_ID>::iterator viter = cellapp_cids_.begin();
		for (; viter != cellapp_cids_.end(); ++viter)
		{
			if ((*viter) == cid)
			{
				cellapp_cids_.erase(viter);
				break;
			}
		}

		updateBestCellapp();
	}
}

//-------------------------------------------------------------------------------------
Cellapp& Cellappmgr::getCellapp(COMPONENT_ID cid)
{
	std::map< COMPONENT_ID, Cellapp >::iterator iter = cellapps_.find(cid);
	if (iter != cellapps_.end())
	{
		return iter->second;
	}

	// 添加了一个新的cellapp
	Cellapp& cellapp = cellapps_[cid];

	INFO_MSG(fmt::format("Cellappmgr::getCellapp: added new cellapp({0}).\n",
		cid));

	return cellapp;
}

//-------------------------------------------------------------------------------------
void Cellappmgr::handleTimeout(TimerHandle handle, void * arg)
{
	switch (reinterpret_cast<uintptr>(arg))
	{
		case TIMEOUT_GAME_TICK:
			this->handleGameTick();
			break;
		default:
			break;
	}

	ServerApp::handleTimeout(handle, arg);
}

//-------------------------------------------------------------------------------------
void Cellappmgr::onChannelDeregister(Network::Channel * pChannel)
{
	// 连接注销不代表进程已经退出。
	if(pChannel->isInternal())
	{
		Components::ComponentInfos* cinfo = Components::getSingleton().findComponent(pChannel);
		if(cinfo)
		{
			cinfo->state = COMPONENT_STATE_STOP;
			if (cinfo->componentType == CELLAPP_TYPE)
				removeCellapp(cinfo->cid, pChannel->sessionEpoch());
		}
	}

	ServerApp::onChannelDeregister(pChannel);
}

//-------------------------------------------------------------------------------------
void Cellappmgr::updateBestCellapp()
{
	bestCellappID_ = findFreeCellapp();
}

//-------------------------------------------------------------------------------------
void Cellappmgr::handleGameTick()
{
	// time_t t = ::time(NULL);
	// DEBUG_MSG(fmt::format("Cellappmgr::handleGameTick[{}]:{}\n", t, g_kbetime));
	
	++g_kbetime;
	checkCellRunLeases();
	threadPool_.onMainThreadTick();
	networkInterface().processChannels(&CellappmgrInterface::messageHandlers);
	updateSpaceLayouts();
	if (spaceBalanceEnabled())
		updateSpaceBalance();
}

//-------------------------------------------------------------------------------------
bool Cellappmgr::initializeBegin()
{
	const auto& config = g_serverConfig.getCellAppMgr();
	spacePartitioningMode_ = SpacePartitioning::modeFlags(
		config.cellappmgr_space_partitioning_enabled,
		g_serverConfig.getCellApp().use_coordinate_system,
		g_serverConfig.getCellApp().coordinateSystem_hasY);
	const bool automatic = spacePartitioningEnabled() && config.cellappmgr_space_partitioning_auto_handoff;
	if (spaceBalanceEnabled() && !automatic)
	{
		ERROR_MSG("Cellappmgr::initializeBegin: dynamic space partitioning requires enabled and autoHandoff.\n");
		return false;
	}
	if (!SpacePartitioning::validHandoffMargin(automatic,
		config.cellappmgr_space_partitioning_handoff_margin, g_serverConfig.getCellApp().ghostDistance))
	{
		ERROR_MSG("Cellappmgr::initializeBegin: cellappmgr/spacePartitioning/handoffMargin must be smaller than cellapp/ghostDistance.\n");
		return false;
	}
	INFO_MSG(fmt::format("Cellappmgr::initializeBegin: spacePartitioning.enabled={}.\n",
		spacePartitioningEnabled()));
	if (spacePartitioningEnabled())
	{
		// 新管理器不继承旧授权。至少等到上一进程可能发出的最后一份授权自然到期。
		firstCellGrantAt_ = CellRecovery::leaseTime() + CellRecovery::MANAGER_LEASE_MS;
	}
	networkInterface().messageFilter([this](const Network::Channel& channel, Network::MessageID message)
	{
		namespace Wire = CellappmgrInterface;
		const auto cid = channel.componentID();
		return !cellapps_.count(cid) || message == Wire::reportSpacePartitioningMode.msgID ||
			message == Wire::reqCellRunLease.msgID || message == Wire::onAppActiveTick.msgID ||
			message == Wire::onRegisterNewApp.msgID || hasCellRunLease(cid, &channel);
	});
	return startCellProcessChecks();
}

//-------------------------------------------------------------------------------------
bool Cellappmgr::inInitialize()
{
	return true;
}

//-------------------------------------------------------------------------------------
bool Cellappmgr::initializeEnd()
{
	gameTimer_ = this->dispatcher().addTimer(1000000 / 50, this,
							reinterpret_cast<void *>(TIMEOUT_GAME_TICK));
	return true;
}

//-------------------------------------------------------------------------------------
void Cellappmgr::finalise()
{
	networkInterface().messageFilter({});
	stopCellProcessChecks();
	spaceViewers_.finalise();
	gameTimer_.cancel();
	forward_anywhere_cellapp_messagebuffer_.clear();
	forward_cellapp_messagebuffer_.clear();
	
	ServerApp::finalise();
}

//-------------------------------------------------------------------------------------
void Cellappmgr::forwardMessage(Network::Channel* pChannel, MemoryStream& s)
{
	if (!validateForwardHeader(s))
	{
		WARNING_MSG("Cellappmgr::forwardMessage: rejected incomplete header.\n");
		s.done();
		return;
	}

	COMPONENT_ID sender_componentID, forward_componentID;

	s >> sender_componentID >> forward_componentID;
	Components& components = Components::getSingleton();
	Components::ComponentInfos* senderInfos = components.findComponent(CELLAPP_TYPE, sender_componentID);
	if (pChannel == NULL || pChannel->isExternal() ||
		!Security::isBoundComponentSource(sender_componentID, senderInfos, pChannel))
	{
		WARNING_MSG(fmt::format("Cellappmgr::forwardMessage: rejected unbound senderComponent({}), channel={}!\n",
			sender_componentID, (pChannel != NULL ? pChannel->c_str() : "null")));
		s.done();
		return;
	}

	Components::ComponentInfos* targetInfos =
		components.findComponent(CELLAPP_TYPE, forward_componentID);
	if (!isAvailableCellappTarget(targetInfos, false))
	{
		WARNING_MSG(fmt::format("Cellappmgr::forwardMessage: rejected unavailable targetComponent({})!\n",
			forward_componentID));
		s.done();
		return;
	}

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	(*pBundle).append((char*)s.data() + s.rpos(), (int)s.length());
	targetInfos->pChannel->send(pBundle);
	s.done();
}

//-------------------------------------------------------------------------------------
COMPONENT_ID Cellappmgr::findFreeCellapp(SPACE_ID spaceID, const SpaceLayout::Transaction* replacement,
	float maximumLoad, COMPONENT_ID exclude)
{
	const bool loadLimited = std::isfinite(maximumLoad);
	const uint64 now = loadLimited ? timestamp() : 0;
	const uint64 second = loadLimited ? stampsPerSecond() : 0;
	const auto eligible = [&](COMPONENT_ID id, Cellapp& app)
	{
		if (id == exclude || (app.flags() & APP_FLAGS_NOT_PARTCIPATING_LOAD_BALANCING) || app.isDestroyed() ||
			!app.spacePartitioningConfirmed() || app.initProgress() <= 1.f)
			return false;
		if (loadLimited && (app.assignedSpaces() || !app.balanceLoadFresh(now, second) || app.load() > maximumLoad))
			return false;
		if ((spacePartitioningEnabled() || spaceID) && !componentReady(id))
			return false;
		if (spaceID && app.hasAssignedSpace(spaceID))
			return false;
		if (!replacement)
			return true;
		if (replacement->layout.cellForApp(id))
			return false;
		const auto rejected = replacement->rejectedReplacements.find(id);
		if (rejected == replacement->rejectedReplacements.end())
			return true;
		const auto* channel = Components::getSingleton().findComponentChannel(CELLAPP_TYPE, id);
		return channel && channel->sessionEpoch() != rejected->second;
	};
	std::map< COMPONENT_ID, Cellapp >::iterator iter;
	COMPONENT_ID cid = 0;
	std::size_t appCount = 0;
	std::size_t totalAssignedSpaces = 0;
	std::size_t minimumAssignedSpaces = std::numeric_limits<std::size_t>::max();

	for (iter = cellapps_.begin(); iter != cellapps_.end(); ++iter)
	{
		if (!eligible(iter->first, iter->second))
			continue;

		++appCount;
		totalAssignedSpaces += iter->second.assignedSpaces();
		minimumAssignedSpaces = std::min(minimumAssignedSpaces, iter->second.assignedSpaces());
	}

	double bestScore = std::numeric_limits<double>::max();
	std::size_t bestAssignedSpaces = std::numeric_limits<std::size_t>::max();
	ENTITY_ID bestNumEntities = std::numeric_limits<ENTITY_ID>::max();

	for (iter = cellapps_.begin(); iter != cellapps_.end(); ++iter)
	{
		if (eligible(iter->first, iter->second))
		{
			const std::size_t assignedSpaces = iter->second.assignedSpaces();
			if (!cellappPlacementWithinSkew(
				assignedSpaces,
				minimumAssignedSpaces,
				g_serverConfig.getCellAppMgr().cellappmgr_space_assignment_max_skew))
			{
				continue;
			}
			const double score = cellappPlacementScore(
				iter->second.load(), assignedSpaces, totalAssignedSpaces, appCount,
				iter->second.pendingWitnesses(), iter->second.activeWitnesses(),
				g_serverConfig.getCellAppMgr().cellappmgr_witness_pending_pressure_weight);
			const bool equalScore = std::abs(score - bestScore) <= 0.000001;
			if (score < bestScore ||
				(equalScore && assignedSpaces < bestAssignedSpaces) ||
				(equalScore && assignedSpaces == bestAssignedSpaces &&
					iter->second.numEntities() < bestNumEntities))
			{
				cid = iter->first;
				bestScore = score;
				bestAssignedSpaces = assignedSpaces;
				bestNumEntities = iter->second.numEntities();
			}
		}
	}

	return cid;
}

//-------------------------------------------------------------------------------------
bool Cellappmgr::componentsReady()
{
	Components::COMPONENTS& cts = Components::getSingleton().getComponents(CELLAPP_TYPE);
	Components::COMPONENTS::iterator ctiter = cts.begin();
	for(; ctiter != cts.end(); ++ctiter)
	{
		if (!componentReady((*ctiter).cid))
			return false;
	}

	return true;
}

//-------------------------------------------------------------------------------------
bool Cellappmgr::componentReady(COMPONENT_ID cid)
{
	Components::ComponentInfos* cinfos = Components::getSingleton().findComponent(CELLAPP_TYPE, cid);
	std::map<COMPONENT_ID, Cellapp>::const_iterator iter = cellapps_.find(cid);
	return isAvailableCellappTarget(cinfos, true) && iter != cellapps_.end() &&
		iter->second.spacePartitioningConfirmed() && hasCellRunLease(cid, cinfos->pChannel);
}

//-------------------------------------------------------------------------------------
bool Cellappmgr::spacePartitioningEnabled() const
{
	return (spacePartitioningMode_ & SpacePartitioning::ENABLED) != 0;
}

//-------------------------------------------------------------------------------------
bool Cellappmgr::spaceAssigned(SPACE_ID spaceID)
{
	if (spaceLayouts_.count(spaceID) || queuedSpaceIDs_.find(spaceID) != queuedSpaceIDs_.end())
		return true;
	for (auto& entry : cellapps_)
	{
		if (!entry.second.isDestroyed() && entry.second.hasAssignedSpace(spaceID))
			return true;
	}
	return false;
}

//-------------------------------------------------------------------------------------
uint32 Cellappmgr::spacePartitioningConfirmedApps() const
{
	uint32 count = 0;
	for (const auto& entry : cellapps_)
	{
		if (!entry.second.isDestroyed() && entry.second.spacePartitioningConfirmed())
			++count;
	}
	return count;
}

//-------------------------------------------------------------------------------------
void Cellappmgr::reportSpacePartitioningMode(Network::Channel* pChannel,
	COMPONENT_ID cid, uint8 mode, uint32 pid, uint64 processStart, uint64 pidNamespace, uint64 process)
{
	Components::ComponentInfos* source = Components::getSingleton().findComponent(CELLAPP_TYPE, cid);
	auto iter = cellapps_.find(cid);
	if (pChannel == NULL || pChannel->isExternal() || pChannel->isDestroyed() ||
		pChannel->condemn() != 0 || iter == cellapps_.end() ||
		!Security::isBoundBidirectionalComponentSource(cid, source, pChannel, pChannel->componentID()))
	{
		WARNING_MSG(fmt::format("Cellappmgr::reportSpacePartitioningMode: rejected unbound CellApp({}).\n", cid));
		return;
	}

	const bool accepted = SpacePartitioning::compatible(spacePartitioningMode_, mode) &&
		watchPartitionCell(*pChannel, *source, {pid, processStart, pidNamespace}, process);
	iter->second.spacePartitioningConfirmed(accepted);
	if (!accepted)
	{
		ERROR_MSG(fmt::format(
			"Cellappmgr::reportSpacePartitioningMode: incompatible CellApp({}), localMode={}, remoteMode={}.\n",
			cid, spacePartitioningMode_, mode));
		updateBestCellapp();
	}
	else
	{
		INFO_MSG(fmt::format("Cellappmgr::reportSpacePartitioningMode: confirmed CellApp({}), enabled={}.\n",
			cid, spacePartitioningEnabled()));
	}

	Network::Bundle* bundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	bundle->newMessage(CellappInterface::onSpacePartitioningMode);
	const auto& config = g_serverConfig.getCellAppMgr();
	CellappInterface::onSpacePartitioningModeArgs5::staticAddToBundle(*bundle,
		componentID_, spacePartitioningMode_, accepted,
		spacePartitioningEnabled() && config.cellappmgr_space_partitioning_auto_handoff,
		config.cellappmgr_space_partitioning_handoff_margin);
	pChannel->send(bundle);
}

//-------------------------------------------------------------------------------------
uint32 Cellappmgr::numLoadBalancingApp()
{
	uint32 num = 0;
	std::map< COMPONENT_ID, Cellapp >::iterator iter = cellapps_.begin();

	for (; iter != cellapps_.end(); ++iter)
	{
		if ((iter->second.flags() & APP_FLAGS_NOT_PARTCIPATING_LOAD_BALANCING) > 0)
			continue;

		++num;
	}

	return num;
}

//-------------------------------------------------------------------------------------
uint64 Cellappmgr::confirmedSpaceCount() const
{
	uint64 count = 0;
	for (std::map<COMPONENT_ID, Cellapp>::const_iterator iter = cellapps_.begin(); iter != cellapps_.end(); ++iter)
		count += static_cast<uint64>(iter->second.numSpaces());
	return count;
}

//-------------------------------------------------------------------------------------
uint64 Cellappmgr::pendingSpaceCount() const
{
	uint64 count = 0;
	for (std::map<COMPONENT_ID, Cellapp>::const_iterator iter = cellapps_.begin(); iter != cellapps_.end(); ++iter)
		count += static_cast<uint64>(iter->second.pendingSpaceCreations());
	return count;
}

//-------------------------------------------------------------------------------------
uint64 Cellappmgr::minAssignedSpaceCount() const
{
	if (cellapps_.empty())
		return 0;

	uint64 count = std::numeric_limits<uint64>::max();
	for (std::map<COMPONENT_ID, Cellapp>::const_iterator iter = cellapps_.begin(); iter != cellapps_.end(); ++iter)
		count = std::min<uint64>(count, static_cast<uint64>(iter->second.assignedSpaces()));
	return count;
}

//-------------------------------------------------------------------------------------
uint64 Cellappmgr::maxAssignedSpaceCount() const
{
	uint64 count = 0;
	for (std::map<COMPONENT_ID, Cellapp>::const_iterator iter = cellapps_.begin(); iter != cellapps_.end(); ++iter)
		count = std::max<uint64>(count, static_cast<uint64>(iter->second.assignedSpaces()));
	return count;
}

//-------------------------------------------------------------------------------------
uint64 Cellappmgr::minPendingWitnessCount() const
{
	if (cellapps_.empty())
		return 0;

	uint64 count = std::numeric_limits<uint64>::max();
	for (std::map<COMPONENT_ID, Cellapp>::const_iterator iter = cellapps_.begin(); iter != cellapps_.end(); ++iter)
		count = std::min(count, iter->second.pendingWitnesses());
	return count;
}

//-------------------------------------------------------------------------------------
uint64 Cellappmgr::maxPendingWitnessCount() const
{
	uint64 count = 0;
	for (std::map<COMPONENT_ID, Cellapp>::const_iterator iter = cellapps_.begin(); iter != cellapps_.end(); ++iter)
		count = std::max(count, iter->second.pendingWitnesses());
	return count;
}

//-------------------------------------------------------------------------------------
uint64 Cellappmgr::minActiveWitnessCount() const
{
	if (cellapps_.empty())
		return 0;

	uint64 count = std::numeric_limits<uint64>::max();
	for (std::map<COMPONENT_ID, Cellapp>::const_iterator iter = cellapps_.begin(); iter != cellapps_.end(); ++iter)
		count = std::min(count, iter->second.activeWitnesses());
	return count;
}

//-------------------------------------------------------------------------------------
uint64 Cellappmgr::maxActiveWitnessCount() const
{
	uint64 count = 0;
	for (std::map<COMPONENT_ID, Cellapp>::const_iterator iter = cellapps_.begin(); iter != cellapps_.end(); ++iter)
		count = std::max(count, iter->second.activeWitnesses());
	return count;
}

//-------------------------------------------------------------------------------------
float Cellappmgr::witnessPendingPressureWeight() const
{
	return g_serverConfig.getCellAppMgr().cellappmgr_witness_pending_pressure_weight;
}

//-------------------------------------------------------------------------------------
void Cellappmgr::reqCreateCellEntityInNewSpace(Network::Channel* pChannel, MemoryStream& s) 
{
	if (!validateCreateSpaceRequest(s))
	{
		WARNING_MSG("Cellappmgr::reqCreateCellEntityInNewSpace: rejected malformed or oversized payload.\n");
		s.done();
		return;
	}

	std::string entityType;
	ENTITY_ID id;
	COMPONENT_ID componentID;
	bool hasClient;

	// 如果cellappIndex为0，则代表不强制指定cellapp
	// 非0的情况下，选择的cellapp可以用1,2,3,4来代替
	// 假如预期有4个cellapp， 假如不够4个， 只有3个， 那么4代表1
	uint32 cellappIndex = 0;

	s >> entityType;
	s >> id;
	s >> cellappIndex;
	s >> componentID;
	s >> hasClient;

	Components::ComponentInfos* sourceInfos = componentID == 0 ? NULL :
		Components::getSingleton().findComponent(BASEAPP_TYPE, componentID);
	if (pChannel == NULL || pChannel->isExternal() || pChannel->isDestroyed() ||
		pChannel->condemn() != 0 ||
		!Security::isBoundBidirectionalComponentSource(componentID, sourceInfos,
			pChannel, pChannel != NULL ? pChannel->componentID() : 0))
	{
		WARNING_MSG(fmt::format("Cellappmgr::reqCreateCellEntityInNewSpace: rejected unbound BaseApp componentID={}, addr={}.\n", componentID,
			pChannel != NULL ? pChannel->c_str() : "none"));
		s.done();
		return;
	}

	static SPACE_ID spaceID = 1;
	// 恢复可能先占用旧编号，新建 Space 不能再次使用已确认或正在创建的编号。
	while (spaceID != 0 && spaceAssigned(spaceID))
		++spaceID;
	if (spaceID == 0)
	{
		ERROR_MSG("Cellappmgr::reqCreateCellEntityInNewSpace: Space ID range exhausted.\n");
		Network::Bundle* failure = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
		failure->newMessage(BaseappInterface::onCreateCellFailure);
		BaseappInterface::onCreateCellFailureArgs1::staticAddToBundle(*failure, id);
		pChannel->send(failure);
		s.done();
		return;
	}
	const SPACE_ID assignedSpaceID = spaceID++;

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	(*pBundle).newMessage(CellappInterface::onCreateCellEntityInNewSpaceFromBaseapp);
	(*pBundle) << entityType;
	(*pBundle) << id;
	(*pBundle) << assignedSpaceID;
	(*pBundle) << componentID;
	(*pBundle) << hasClient;

	(*pBundle).append(&s);
	s.done();

	KBE_ASSERT(cellapp_cids_.size() <= static_cast<size_t>(std::numeric_limits<uint32>::max()));
	const uint32 cellappSize = static_cast<uint32>(cellapp_cids_.size());

	if (cellappSize > 0)
	{
		updateBestCellapp();

		// 选择特定的cellapp创建space
		if (cellappIndex > 0)
		{
			uint32 index = (cellappIndex - 1) % cellappSize;
			bestCellappID_ = cellapp_cids_[index];
		}
		else if (bestCellappID_ == 0 && numLoadBalancingApp() == 0)
		{
			ERROR_MSG(fmt::format("Cellappmgr::reqCreateCellEntityInNewSpace: Unable to allocate cellapp for load balancing! entityType={}, entityID={}, componentID={}, cellappSize={}.\n",
				entityType, id, componentID, cellappSize));
		}
	}

	Components::ComponentInfos* cinfos = NULL;
	if (bestCellappID_ > 0)
		cinfos = Components::getSingleton().findComponent(CELLAPP_TYPE, bestCellappID_);

	if (!componentReady(bestCellappID_))
	{
		WARNING_MSG("Cellappmgr::reqCreateCellEntityInNewSpace: not found cellapp, message is buffered.\n");
		queuedSpaceIDs_.insert(assignedSpaceID);

		ForwardItem* pFI = new AppForwardItem();
		pFI->pHandler = NULL;
		pFI->pBundle = pBundle;

		if (cellappIndex == 0 || bestCellappID_ == 0)
			forward_anywhere_cellapp_messagebuffer_.push(pFI);
		else
			forward_cellapp_messagebuffer_.push(bestCellappID_, pFI);

		return;
	}
	else
	{
		cinfos->pChannel->send(pBundle);
	}

	std::map< COMPONENT_ID, Cellapp >::iterator cellapp_iter = cellapps_.find(bestCellappID_);

	// 预先将实体数量增加
	if (cellapp_iter != cellapps_.end())
	{
		DEBUG_MSG(fmt::format("Cellappmgr::reqCreateCellEntityInNewSpace: entityType={}, entityID={}, componentID={}, cellapp(cid={}, load={}, numEntities={}).\n",
			entityType, id, componentID, bestCellappID_, cellapp_iter->second.load(), cellapp_iter->second.numEntities()));

		cellapp_iter->second.incNumEntities();
		cellapp_iter->second.reserveSpaceCreation(assignedSpaceID);
	}
	else
	{
		ERROR_MSG(fmt::format("Cellappmgr::reqCreateCellEntityInNewSpace: entityType={}, entityID={}, componentID={}, cellapp(cid={}, error).\n",
			entityType, id, componentID, bestCellappID_));
	}
}

//-------------------------------------------------------------------------------------
void Cellappmgr::reqRestoreSpaceInCell(Network::Channel* pChannel, MemoryStream& s) 
{
	if (!validateRestoreSpaceRequest(s))
	{
		WARNING_MSG("Cellappmgr::reqRestoreSpaceInCell: rejected malformed or oversized payload.\n");
		s.done();
		return;
	}

	std::string entityType;
	ENTITY_ID id;
	COMPONENT_ID componentID;
	SPACE_ID spaceID;
	COMPONENT_ID lostCell;
	bool hasClient;

	s >> entityType;
	s >> id;
	s >> componentID;
	s >> spaceID;
	s >> lostCell;
	s >> hasClient;

	Components::ComponentInfos* sourceInfos = componentID == 0 ? NULL :
		Components::getSingleton().findComponent(BASEAPP_TYPE, componentID);
	if (pChannel == NULL || pChannel->isExternal() || pChannel->isDestroyed() ||
		pChannel->condemn() != 0 ||
		!Security::isBoundBidirectionalComponentSource(componentID, sourceInfos,
			pChannel, pChannel != NULL ? pChannel->componentID() : 0))
	{
		WARNING_MSG(fmt::format("Cellappmgr::reqRestoreSpaceInCell: rejected unbound BaseApp componentID={}, addr={}.\n", componentID,
			pChannel != NULL ? pChannel->c_str() : "none"));
		s.done();
		return;
	}

	if (!spacePartitioningEnabled() && spaceAssigned(spaceID))
	{
		ERROR_MSG(fmt::format(
			"Cellappmgr::reqRestoreSpaceInCell: spacePartitioning is disabled, Space({}) is already assigned.\n",
			spaceID));
		Network::Bundle* failure = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
		failure->newMessage(BaseappInterface::onCreateCellFailure);
		BaseappInterface::onCreateCellFailureArgs1::staticAddToBundle(*failure, id);
		pChannel->send(failure);
		s.done();
		return;
	}
	if (spacePartitioningEnabled() && (spaceLayouts_.count(spaceID) || closedSpacesWithCellLoss_.count(spaceID)))
	{
		WARNING_MSG(fmt::format("Cellappmgr::reqRestoreSpaceInCell: refusing legacy restoration of managed Space({}).\n",
			spaceID));
		auto* failure = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
		failure->newMessage(BaseappInterface::onCreateCellFailure);
		BaseappInterface::onCreateCellFailureArgs1::staticAddToBundle(*failure, id);
		pChannel->send(failure);
		s.done();
		return;
	}

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	(*pBundle).newMessage(CellappInterface::onRestoreSpaceInCellFromBaseapp);
	(*pBundle) << entityType;
	(*pBundle) << id;
	(*pBundle) << spaceID;
	(*pBundle) << componentID;
	(*pBundle) << hasClient;

	(*pBundle).append(&s);
	s.done();

	DEBUG_MSG(fmt::format("Cellappmgr::reqRestoreSpaceInCell: entityType={0}, entityID={1}, componentID={2}, spaceID={3}.\n",
		entityType, id, componentID, spaceID));

	auto target = findFreeCellapp(spaceID, nullptr, std::numeric_limits<float>::infinity(), lostCell);
	if (!target)
		target = findFreeCellapp(spaceID);
	Components::ComponentInfos* cinfos = Components::getSingleton().findComponent(CELLAPP_TYPE, target);
	if (!componentReady(target))
	{
		WARNING_MSG("Cellappmgr::reqRestoreSpaceInCell: not found cellapp, message is buffered.\n");
		queuedSpaceIDs_.insert(spaceID);
		ForwardItem* pFI = new AppForwardItem();
		pFI->pHandler = NULL;
		pFI->pBundle = pBundle;
		forward_anywhere_cellapp_messagebuffer_.push(pFI);
		return;
	}
	else
	{
		cinfos->pChannel->send(pBundle);
	}

	// 预先将实体数量增加
	std::map< COMPONENT_ID, Cellapp >::iterator cellapp_iter = cellapps_.find(target);
	if (cellapp_iter != cellapps_.end())
	{
		cellapp_iter->second.incNumEntities();
		cellapp_iter->second.reserveSpaceCreation(spaceID);
	}
}

//-------------------------------------------------------------------------------------
void Cellappmgr::updateCellapp(Network::Channel* pChannel, COMPONENT_ID componentID,
	ENTITY_ID numEntities, float load, uint32 flags, uint64 activeWitnesses, uint64 pendingWitnesses)
{
	Components& components = Components::getSingleton();
	Components::ComponentInfos* sourceInfos =
		componentID == 0 ? NULL : components.findComponent(CELLAPP_TYPE, componentID);
	std::map<COMPONENT_ID, Cellapp>::iterator cellappIter = cellapps_.find(componentID);
	if (pChannel == NULL || pChannel->isExternal() ||
		!Security::isBoundComponentSource(componentID, sourceInfos, pChannel) ||
		cellappIter == cellapps_.end() || !Security::isValidComponentMetric(load) ||
		pendingWitnesses > activeWitnesses)
	{
		WARNING_MSG(fmt::format("Cellappmgr::updateCellapp: rejected componentID({}), load({})!\n",
			componentID, load));
		return;
	}

	Cellapp& cellapp = cellappIter->second;
	
	cellapp.load(load);
	cellapp.numEntities(numEntities);
	cellapp.flags(flags);
	cellapp.activeWitnesses(activeWitnesses);
	cellapp.pendingWitnesses(pendingWitnesses);
	if (spaceBalanceEnabled())
		cellapp.observeBalanceLoad(timestamp(), stampsPerSecond(),
			g_serverConfig.getCellAppMgr().cellappmgr_space_balance_load_threshold);

	sourceInfos->appFlags = flags;
	
	updateBestCellapp();
}

//-------------------------------------------------------------------------------------
void Cellappmgr::onCellappInitProgress(Network::Channel* pChannel, COMPONENT_ID cid, float progress, 
	COMPONENT_ORDER componentGlobalOrder, COMPONENT_ORDER componentGroupOrder)
{
	Components& components = Components::getSingleton();
	Components::ComponentInfos* sourceInfos =
		cid == 0 ? NULL : components.findComponent(CELLAPP_TYPE, cid);
	std::map<COMPONENT_ID, Cellapp>::iterator cellappIter = cellapps_.find(cid);
	if (pChannel == NULL || pChannel->isExternal() ||
		!Security::isBoundComponentSource(cid, sourceInfos, pChannel) ||
		cellappIter == cellapps_.end() || !cellappIter->second.spacePartitioningConfirmed() ||
		!Security::isValidComponentMetric(progress))
	{
		WARNING_MSG(fmt::format("Cellappmgr::onCellappInitProgress: rejected cid({}), progress({})!\n",
			cid, progress));
		return;
	}

	if(progress > 1.f)
	{
		INFO_MSG(fmt::format("Cellappmgr::onCellappInitProgress: cid={0}, progress={1}.\n",
			cid , (progress > 1.f ? 1.f : progress)));

		sourceInfos->state = COMPONENT_STATE_RUN;
	}

	Cellapp& cellapp = cellappIter->second;

	cellapp.globalOrderID(componentGlobalOrder);
	cellapp.groupOrderID(componentGroupOrder);
	cellapp.initProgress(progress);
	addCellappComponentID(cid);
}

//-------------------------------------------------------------------------------------
void Cellappmgr::addCellappComponentID(COMPONENT_ID cid)
{
	if (std::find(cellapp_cids_.begin(), cellapp_cids_.end(), cid) != cellapp_cids_.end())
		return;

	COMPONENT_ORDER newGOID = getCellapp(cid).groupOrderID();

	DEBUG_MSG(fmt::format("Cellappmgr::addCellappComponentID: cellapp component id {}, group order id {}\n", cid, newGOID));

	std::vector<COMPONENT_ID>::iterator iter = cellapp_cids_.begin();
	bool isInserted = false;
	while (iter != cellapp_cids_.end())
	{
		Cellapp& cellapp = getCellapp(*iter);
		if (newGOID < cellapp.groupOrderID())
		{
			cellapp_cids_.insert(iter, cid);
			isInserted = true;
			break;
		}
		++iter;
	}
	
	if (!isInserted)
		cellapp_cids_.push_back(cid);

	// 输出日志，如果要校验cellapp插入的顺序是否正确，可以打开下面的注释进行测试
	/*
	{
		std::string sCID = "";
		std::string sGOID = "";
		for (iter = cellapp_cids_.begin(); iter != cellapp_cids_.end(); ++iter)
		{
			std::string s = fmt::format("{},", *iter);
			sCID += s;
			std::string t = fmt::format("{{:{}d}},", s.length() - 1);
			sGOID += fmt::format(t, getCellapp(*iter).groupOrderID());
		}

		DEBUG_MSG(fmt::format("Cellappmgr::addCellappComponentID: component id list   [{}]\n", sCID));
		DEBUG_MSG(fmt::format("Cellappmgr::addCellappComponentID: group order id list [{}]\n", sGOID));
	}
	*/
}

//-------------------------------------------------------------------------------------
void Cellappmgr::queryAppsLoads(Network::Channel* pChannel, MemoryStream& s)
{
	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	ConsoleInterface::ConsoleQueryAppsLoadsHandler msgHandler;
	(*pBundle).newMessage(msgHandler);

	//(*pBundle) << g_componentType;

	std::map< COMPONENT_ID, Cellapp >::iterator iter1 = cellapps_.begin();
	for (; iter1 != cellapps_.end(); ++iter1)
	{
		Cellapp& cellappref = iter1->second;
		(*pBundle) << iter1->first;
		(*pBundle) << cellappref.load();
		(*pBundle) << cellappref.numEntities();
		(*pBundle) << cellappref.flags();
	}

	pChannel->send(pBundle);
}

//-------------------------------------------------------------------------------------
void Cellappmgr::querySpaces(Network::Channel* pChannel, MemoryStream& s)
{
	const uint32 viewerV2Magic = 0x3253584E;
	const uint32 catalogCellsMagic = 0x314C4543; // CEL1
	if (s.length() >= sizeof(uint32) + sizeof(uint16))
	{
		const size_t initialReadPosition = s.rpos();
		uint32 magic = 0;
		uint16 version = 0;
		s >> magic >> version;
		if (magic == viewerV2Magic)
		{
			if (version != 3)
			{
				WARNING_MSG(fmt::format("Cellappmgr::querySpaces: unsupported viewer version {}.\n", version));
				return;
			}

			if (!validateManagementAdminToken(pChannel, s, "querySpaces"))
			{
				return;
			}

			uint32 catalogExtension = 0;
			if (s.length() == sizeof(catalogExtension))
				s >> catalogExtension;
			const bool includeCells = catalogExtension == catalogCellsMagic;
			const bool lookupCells = includeCells && spacePartitioningEnabled();

			Network::Bundle* v2Bundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
			ConsoleInterface::ConsoleQuerySpacesHandler v2Handler;
			(*v2Bundle).newMessage(v2Handler);
			(*v2Bundle) << g_componentType << g_componentID << (int32)0;
			(*v2Bundle) << viewerV2Magic << (uint16)3 << (uint8)1;

			uint32 spaceCount = 0;
			for (std::map< COMPONENT_ID, Cellapp >::iterator cellIter = cellapps_.begin();
				cellIter != cellapps_.end(); ++cellIter)
			{
				spaceCount += (uint32)cellIter->second.spaces().size();
			}
			(*v2Bundle) << spaceCount;
			std::vector<CELL_ID> cellIDs;
			if (includeCells)
				cellIDs.reserve(spaceCount);

			for (std::map< COMPONENT_ID, Cellapp >::iterator cellIter = cellapps_.begin();
				cellIter != cellapps_.end(); ++cellIter)
			{
				std::map<SPACE_ID, Space>& spaces = cellIter->second.spaces().spaces();
				for (std::map<SPACE_ID, Space>::iterator spaceIter = spaces.begin();
					spaceIter != spaces.end(); ++spaceIter)
				{
					Space& space = spaceIter->second;
					(*v2Bundle) << (uint64)cellIter->first << (uint32)space.id();
					(*v2Bundle) << space.getGeomappingPath() << space.getScriptModuleName();
					(*v2Bundle) << (uint32)0;
					(*v2Bundle) << -50.f << -50.f << 50.f << 50.f << (uint8)0;
					(*v2Bundle) << (int64)0;
					if (includeCells)
					{
						CELL_ID cellID = 0;
						if (lookupCells)
						{
							const auto found = spaceLayouts_.find(space.id());
							if (found != spaceLayouts_.end() && found->second.state == SpaceLayout::ACTIVE)
							{
								if (const auto* node = found->second.layout.cellForApp(cellIter->first))
									cellID = node->cellID;
							}
						}
						cellIDs.push_back(cellID);
					}
				}
			}

			// 只向明确请求的客户端追加按目录顺序排列的 Cell ID，旧版仍能读取原格式。
			if (includeCells)
			{
				(*v2Bundle) << catalogCellsMagic;
				for (const CELL_ID cellID : cellIDs)
					(*v2Bundle) << cellID;
			}
			pChannel->send(v2Bundle);
			return;
		}

		s.rpos(initialReadPosition);
	}

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	ConsoleInterface::ConsoleQuerySpacesHandler msgHandler;
	(*pBundle).newMessage(msgHandler);

	(*pBundle) << g_componentType;
	(*pBundle) << g_componentID;

	std::map< COMPONENT_ID, Cellapp >::iterator iter1 = cellapps_.begin();
	for (; iter1 != cellapps_.end(); ++iter1)
	{
		Cellapp& cellappref = iter1->second;
		Spaces& spaces = cellappref.spaces();

		(*pBundle) << iter1->first;
		
		// 如果不强制，则在win64下，它是8字节，而win32下是4字节
		(*pBundle) << (uint32)spaces.size(); 

		std::map<SPACE_ID, Space>& allSpaces = spaces.spaces();
		std::map<SPACE_ID, Space>::iterator iter2 = allSpaces.begin();
		for (; iter2 != allSpaces.end(); ++iter2)
		{
			Space& space = iter2->second;
			(*pBundle) << space.id();
			(*pBundle) << space.getGeomappingPath();
			(*pBundle) << space.getScriptModuleName();

			Cells& cells = space.cells();
			std::map<CELL_ID, Cell>& allCells = cells.cells();
			(*pBundle) << (uint32)allCells.size(); 

			std::map<CELL_ID, Cell>::iterator iter3 = allCells.begin();
			for (; iter3 != allCells.end(); ++iter3)
			{
				(*pBundle) << iter3->first;

				// 其他信息待分割功能实现后完成
				// 例如cell大小形状等信息
			}
		}
	}

	pChannel->send(pBundle);
}

//-------------------------------------------------------------------------------------
void Cellappmgr::updateSpaceData(Network::Channel* pChannel, MemoryStream& s)
{
	if (pChannel == NULL || pChannel->isExternal() || pChannel->isDestroyed() ||
		pChannel->condemn() != 0)
	{
		s.done();
		return;
	}

	COMPONENT_ID componentID;
	SPACE_ID spaceID;
	bool delspace = false;
	std::string geomappingPath;
	std::string scriptModuleName;

	s >> componentID;
	s >> spaceID;
	s >> scriptModuleName;
	s >> delspace;
	s >> geomappingPath;

	std::map< COMPONENT_ID, Cellapp >::iterator iter = cellapps_.find(componentID);
	Components::ComponentInfos* source = Components::getSingleton().findComponent(CELLAPP_TYPE, componentID);
	if (iter == cellapps_.end() || !iter->second.spacePartitioningConfirmed() ||
		!Security::isBoundBidirectionalComponentSource(componentID, source, pChannel, pChannel->componentID()))
	{
		WARNING_MSG(fmt::format("Cellappmgr::updateSpaceData: rejected unconfirmed CellApp({}).\n", componentID));
		s.done();
		return;
	}

	if (!delspace)
	{
		for (auto& entry : cellapps_)
		{
			if (entry.first != componentID && !entry.second.isDestroyed() &&
				entry.second.hasAssignedSpace(spaceID))
			{
				auto managed = spaceLayouts_.find(spaceID);
				if (spacePartitioningEnabled() && managed != spaceLayouts_.end() &&
					managed->second.layout.cellForApp(componentID) != NULL)
					continue;
				ERROR_MSG(fmt::format(
					"Cellappmgr::updateSpaceData: no confirmed layout permits Space({}) on another CellApp({}).\n",
					spaceID, entry.first));
				s.done();
				return;
			}
		}
	}

	Cellapp& cellappref = iter->second;
	const bool isNewSpace = !delspace && cellappref.spaces().getSpace(spaceID) == NULL;
	cellappref.spaces().updateSpaceData(spaceID, scriptModuleName, geomappingPath, delspace);
	if (isNewSpace)
		cellappref.confirmSpaceCreation(spaceID);
	queuedSpaceIDs_.erase(spaceID);
}

//-------------------------------------------------------------------------------------
void Cellappmgr::setSpaceViewer(Network::Channel* pChannel, MemoryStream& s)
{
	bool del = false;
	s >> del;

	SPACE_ID spaceID;
	s >> spaceID;

	spaceViewers_.updateSpaceViewer(pChannel->addr(), spaceID, del);
}

//-------------------------------------------------------------------------------------

}
