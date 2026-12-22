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


#include "baseappmgr.h"
#include "baseapp_placement.h"
#include "server/bounded_stream_reader.h"
#include "server/component_routing_guard.h"
#include "baseappmgr_interface.h"
#include "network/common.h"
#include "network/tcp_packet.h"
#include "network/udp_packet.h"
#include "network/message_handler.h"
#include "thread/threadpool.h"
#include "server/components.h"
#include "helper/console_helper.h"

#include <algorithm>
#include <limits>

#include "../../server/cellappmgr/cellappmgr_interface.h"
#include "../../server/baseapp/baseapp_interface.h"
#include "../../server/cellapp/cellapp_interface.h"
#include "../../server/dbmgr/dbmgr_interface.h"
#include "../../server/loginapp/loginapp_interface.h"

namespace KBEngine{
	
ServerConfig g_serverConfig;
KBE_SINGLETON_INIT(Baseappmgr);

namespace
{
const size_t ENTITY_TYPE_MAX_LENGTH = 128;
const size_t ACCOUNT_FIELD_MAX_LENGTH = 128;
const size_t PASSWORD_MAX_LENGTH = 255;

Components::ComponentInfos* findBoundComponentSource(Network::Channel* pChannel,
	COMPONENT_TYPE expectedType, COMPONENT_ID expectedID = 0)
{
	if (pChannel == NULL || pChannel->isExternal() || pChannel->isDestroyed() ||
		pChannel->condemn() != 0)
	{
		return NULL;
	}

	Components& components = Components::getSingleton();
	Components::ComponentInfos* infos = expectedID == 0 ?
		components.findComponent(pChannel) : components.findComponent(expectedType, expectedID);
	if (infos == NULL && expectedID == 0 && pChannel->componentID() != 0)
		infos = components.findComponent(expectedType, pChannel->componentID());

	if (infos == NULL || infos->componentType != expectedType || infos->cid == 0 ||
		(expectedID != 0 && infos->cid != expectedID) ||
		!Security::isBoundBidirectionalComponentSource(infos->cid, infos, pChannel,
			pChannel->componentID()))
	{
		return NULL;
	}

	return infos;
}

bool isAvailableBaseappTarget(Components::ComponentInfos* infos, bool requireRunning)
{
	return infos != NULL && infos->componentType == BASEAPP_TYPE && infos->cid != 0 &&
		infos->pChannel != NULL && !infos->pChannel->isExternal() &&
		!infos->pChannel->isDestroyed() && infos->pChannel->condemn() == 0 &&
		infos->pChannel->componentID() == infos->cid &&
		(!requireRunning || infos->state == COMPONENT_STATE_RUN);
}

bool validateForwardHeader(const MemoryStream& stream)
{
	BoundedStreamReader reader(stream);
	COMPONENT_ID senderID = 0;
	COMPONENT_ID targetID = 0;
	return reader.read(senderID) && reader.read(targetID);
}

bool validateEntityCreationRequest(const MemoryStream& stream, bool hasExplicitTarget,
	COMPONENT_ID& sourceID)
{
	BoundedStreamReader reader(stream);
	COMPONENT_ID targetID = 0;
	CALLBACK_ID callbackID = 0;
	return (!hasExplicitTarget || (reader.read(targetID) && targetID > 0)) &&
		reader.skipString(ENTITY_TYPE_MAX_LENGTH, false) &&
		reader.skipBlob(NETWORK_MESSAGE_MAX_SIZE) &&
		reader.read(sourceID) && sourceID > 0 &&
		reader.read(callbackID) && reader.empty();
}

bool validateDBIDQueryRequest(const MemoryStream& stream)
{
	BoundedStreamReader reader(stream);
	DBID entityDBID = 0;
	CALLBACK_ID callbackID = 0;
	uint16 dbInterfaceIndex = 0;
	return reader.skipString(ENTITY_TYPE_MAX_LENGTH, false) &&
		reader.read(entityDBID) && entityDBID > 0 &&
		reader.read(callbackID) && reader.read(dbInterfaceIndex) && reader.empty();
}

bool validateDBIDCreationForward(const MemoryStream& stream, COMPONENT_ID& sourceID)
{
	BoundedStreamReader reader(stream);
	COMPONENT_ID targetID = 0;
	COMPONENT_ID echoedTargetID = 0;
	uint16 dbInterfaceIndex = 0;
	DBID entityDBID = 0;
	CALLBACK_ID callbackID = 0;
	bool success = false;
	ENTITY_ID entityID = 0;
	bool wasActive = false;
	if (!reader.read(targetID) || targetID == 0 ||
		!reader.read(sourceID) || sourceID == 0 ||
		!reader.read(echoedTargetID) || echoedTargetID != targetID ||
		!reader.read(dbInterfaceIndex) ||
		!reader.skipString(ENTITY_TYPE_MAX_LENGTH, false) ||
		!reader.read(entityDBID) || entityDBID == 0 ||
		!reader.read(callbackID) || !reader.read(success) ||
		!reader.read(entityID) || !reader.read(wasActive))
	{
		return false;
	}

	if (success && entityID <= 0)
		return false;

	if (wasActive)
	{
		COMPONENT_ID activeComponentID = 0;
		ENTITY_ID activeEntityID = 0;
		if (!reader.read(activeComponentID) || activeComponentID == 0 ||
			!reader.read(activeEntityID) || activeEntityID <= 0)
		{
			return false;
		}
	}

	return true;
}

bool validatePendingLoginRequest(const MemoryStream& stream, bool hasExplicitTarget)
{
	BoundedStreamReader reader(stream);
	COMPONENT_ID targetID = 0;
	bool needCheckPassword = false;
	ENTITY_ID entityID = 0;
	DBID entityDBID = 0;
	uint32 flags = 0;
	uint64 deadline = 0;
	int clientType = 0;
	bool forceInternalLogin = false;
	return (!hasExplicitTarget || (reader.read(targetID) && targetID > 0)) &&
		reader.skipString(ACCOUNT_FIELD_MAX_LENGTH, false) &&
		reader.skipString(ACCOUNT_FIELD_MAX_LENGTH, false) &&
		reader.skipString(PASSWORD_MAX_LENGTH, true) &&
		reader.read(needCheckPassword) &&
		(!hasExplicitTarget || reader.read(entityID)) &&
		reader.read(entityDBID) && reader.read(flags) && reader.read(deadline) &&
		reader.read(clientType) && reader.read(forceInternalLogin) &&
		reader.skipBlob(NETWORK_MESSAGE_MAX_SIZE) && reader.empty();
}
}


class AppForwardItem : public ForwardItem
{
public:
	virtual bool isOK()
	{
		// 必须存在一个准备好的进程
		Components::COMPONENTS& cts = Components::getSingleton().getComponents(BASEAPP_TYPE);
		Components::COMPONENTS::iterator ctiter = cts.begin();
		for (; ctiter != cts.end(); ++ctiter)
		{
			if (Baseappmgr::getSingleton().componentReady((*ctiter).cid))
			{
				std::map< COMPONENT_ID, Baseapp >& baseapps = Baseappmgr::getSingleton().baseapps();
				std::map< COMPONENT_ID, Baseapp >::iterator baseapps_iter = baseapps.find((*ctiter).cid);
				if (baseapps_iter == baseapps.end())
					continue;

				if ((baseapps_iter->second.flags() & APP_FLAGS_NOT_PARTCIPATING_LOAD_BALANCING) > 0)
					continue;

				if (baseapps_iter->second.isDestroyed())
					continue;

				if (baseapps_iter->second.initProgress() < 1.f)
					continue;

				return true;
			}
		}

		return false;
	}
};

//-------------------------------------------------------------------------------------
Baseappmgr::Baseappmgr(Network::EventDispatcher& dispatcher, 
			 Network::NetworkInterface& ninterface, 
			 COMPONENT_TYPE componentType,
			 COMPONENT_ID componentID):
	ServerApp(dispatcher, ninterface, componentType, componentID),
	gameTimer_(),
	forward_anywhere_baseapp_messagebuffer_(ninterface, BASEAPP_TYPE),
	forward_baseapp_messagebuffer_(ninterface),
	bestBaseappID_(0),
	baseapps_(),
	pending_logins_(),
	baseappsInitProgress_(0.f)
{
	KBEngine::Network::MessageHandlers::pMainMessageHandlers = &BaseappmgrInterface::messageHandlers;
}

//-------------------------------------------------------------------------------------
Baseappmgr::~Baseappmgr()
{
	baseapps_.clear();
}

//-------------------------------------------------------------------------------------
std::map< COMPONENT_ID, Baseapp >& Baseappmgr::baseapps()
{
	return baseapps_;
}

//-------------------------------------------------------------------------------------
uint32 Baseappmgr::readyForLoginApps()
{
	uint32 count = 0;
	for (std::map< COMPONENT_ID, Baseapp >::const_iterator iter = baseapps_.begin(); iter != baseapps_.end(); ++iter)
	{
		if (!iter->second.isDestroyed() && iter->second.initProgress() >= 1.f)
			++count;
	}
	return count;
}

//-------------------------------------------------------------------------------------
uint32 Baseappmgr::totalReadyForLoginApps()
{
	uint32 count = 0;
	for (std::map< COMPONENT_ID, Baseapp >::const_iterator iter = baseapps_.begin(); iter != baseapps_.end(); ++iter)
	{
		if (!iter->second.isDestroyed())
			++count;
	}
	return count;
}

//-------------------------------------------------------------------------------------
float Baseappmgr::minReadyForLoginProgress()
{
	float progress = 1.f;
	bool found = false;
	for (std::map< COMPONENT_ID, Baseapp >::const_iterator iter = baseapps_.begin(); iter != baseapps_.end(); ++iter)
	{
		if (iter->second.isDestroyed())
			continue;
		found = true;
		progress = std::min(progress, iter->second.initProgress());
	}
	return found ? progress : 0.f;
}

//-------------------------------------------------------------------------------------
bool Baseappmgr::readyForLogin()
{
	const uint32 total = totalReadyForLoginApps();
	return total > 0 && readyForLoginApps() == total;
}

//-------------------------------------------------------------------------------------
bool Baseappmgr::initializeWatcher()
{
	// Manager 已经聚合每个 BaseApp 的 onReadyForLogin 进度；Watcher 只扫描
	// 少量组件状态，不进入 Entity 或网络包热路径。
	// The manager already aggregates every BaseApp onReadyForLogin result. These
	// watchers scan only the small component map, never entities or packet queues.
	WATCH_OBJECT("readiness/readyForLogin", this, &Baseappmgr::readyForLogin);
	WATCH_OBJECT("readiness/readyApps", this, &Baseappmgr::readyForLoginApps);
	WATCH_OBJECT("readiness/totalApps", this, &Baseappmgr::totalReadyForLoginApps);
	WATCH_OBJECT("readiness/minProgress", this, &Baseappmgr::minReadyForLoginProgress);
	WATCH_OBJECT("allocation/confirmedProxies", this, &Baseappmgr::confirmedProxyCount);
	WATCH_OBJECT("allocation/confirmedClients", this, &Baseappmgr::confirmedClientCount);
	WATCH_OBJECT("allocation/pendingLogins", this, &Baseappmgr::pendingLoginCount);
	WATCH_OBJECT("allocation/minAssignedClients", this, &Baseappmgr::minAssignedClientCount);
	WATCH_OBJECT("allocation/maxAssignedClients", this, &Baseappmgr::maxAssignedClientCount);
	return ServerApp::initializeWatcher();
}

//-------------------------------------------------------------------------------------
uint64 Baseappmgr::confirmedProxyCount() const
{
	uint64 count = 0;
	for (std::map<COMPONENT_ID, Baseapp>::const_iterator iter = baseapps_.begin(); iter != baseapps_.end(); ++iter)
		count += static_cast<uint64>(iter->second.numProxices());
	return count;
}

//-------------------------------------------------------------------------------------
uint64 Baseappmgr::confirmedClientCount() const
{
	uint64 count = 0;
	for (std::map<COMPONENT_ID, Baseapp>::const_iterator iter = baseapps_.begin(); iter != baseapps_.end(); ++iter)
		count += static_cast<uint64>(iter->second.numClients());
	return count;
}

//-------------------------------------------------------------------------------------
uint64 Baseappmgr::pendingLoginCount() const
{
	uint64 count = 0;
	for (std::map<COMPONENT_ID, Baseapp>::const_iterator iter = baseapps_.begin(); iter != baseapps_.end(); ++iter)
		count += static_cast<uint64>(iter->second.pendingLogins());
	return count;
}

//-------------------------------------------------------------------------------------
uint64 Baseappmgr::minAssignedClientCount() const
{
	if (baseapps_.empty())
		return 0;

	uint64 count = std::numeric_limits<uint64>::max();
	for (std::map<COMPONENT_ID, Baseapp>::const_iterator iter = baseapps_.begin(); iter != baseapps_.end(); ++iter)
		count = std::min<uint64>(count, static_cast<uint64>(iter->second.assignedClients()));
	return count;
}

//-------------------------------------------------------------------------------------
uint64 Baseappmgr::maxAssignedClientCount() const
{
	uint64 count = 0;
	for (std::map<COMPONENT_ID, Baseapp>::const_iterator iter = baseapps_.begin(); iter != baseapps_.end(); ++iter)
		count = std::max<uint64>(count, static_cast<uint64>(iter->second.assignedClients()));
	return count;
}

//-------------------------------------------------------------------------------------
bool Baseappmgr::run()
{
	return ServerApp::run();
}

//-------------------------------------------------------------------------------------
void Baseappmgr::handleTimeout(TimerHandle handle, void * arg)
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
void Baseappmgr::handleGameTick()
{
	// time_t t = ::time(NULL);
	// DEBUG_MSG(fmt::format("Baseappmgr::handleGameTick[{}]:{}\n", t, g_kbetime));
	
	++g_kbetime;
	threadPool_.onMainThreadTick();
	networkInterface().processChannels(&BaseappmgrInterface::messageHandlers);
}

//-------------------------------------------------------------------------------------
void Baseappmgr::onChannelDeregister(Network::Channel * pChannel)
{
	// 如果是app死亡了
	if(pChannel->isInternal())
	{
		Components::ComponentInfos* cinfo = Components::getSingleton().findComponent(pChannel);
		if(cinfo)
		{
			cinfo->state = COMPONENT_STATE_STOP;
			std::map< COMPONENT_ID, Baseapp >::iterator iter = baseapps_.find(cinfo->cid);
			if(iter != baseapps_.end())
			{
				WARNING_MSG(fmt::format("Baseappmgr::onChannelDeregister: erase baseapp[{}], currsize={}\n", 
					cinfo->cid, (baseapps_.size() - 1)));

				baseapps_.erase(iter);
				updateBestBaseapp();
			}

			if (cinfo->componentType == BASEAPP_TYPE)
			{
				for (auto pending = pending_logins_.begin(); pending != pending_logins_.end(); )
				{
					auto current = pending++;
					if (current->second.baseappID != cinfo->cid)
						continue;

					// 空地址通知 LoginApp 结束本次登录，发送函数同时移除等待项。
					std::string loginName = current->first;
					std::string accountName;
					sendAllocatedBaseappAddr(pChannel, loginName, accountName, "", 0, 0);
				}
			}
		}
	}

	ServerApp::onChannelDeregister(pChannel);
}

//-------------------------------------------------------------------------------------
void Baseappmgr::onAddComponent(const Components::ComponentInfos* pInfos)
{
	Components::ComponentInfos* cinfo = Components::getSingleton().findComponent(pInfos->cid);

	if(pInfos->componentType == LOGINAPP_TYPE && cinfo->pChannel != NULL)
	{
		Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);

		(*pBundle).newMessage(LoginappInterface::onBaseappInitProgress);
		(*pBundle) << baseappsInitProgress_;
		cinfo->pChannel->send(pBundle);
	}

	ServerApp::onAddComponent(pInfos);
}

//-------------------------------------------------------------------------------------
void Baseappmgr::onRegisterNewApp(Network::Channel* pChannel,
	int32 uid, std::string& username,
	COMPONENT_TYPE componentType, COMPONENT_ID componentID,
	COMPONENT_ORDER globalorderID, COMPONENT_ORDER grouporderID,
	uint32 intaddr, uint16 intport, uint32 extaddr, uint16 extport,
	std::string& extaddrEx)
{
	if (!registerNewApp(pChannel, uid, username, componentType, componentID,
		globalorderID, grouporderID, intaddr, intport, extaddr, extport, extaddrEx))
	{
		return;
	}

	// Runtime state is created only after component identity and Channel binding
	// succeed. This preserves fail-closed updates without relying on map[].
	// 仅在组件身份与 Channel 绑定成功后创建运行状态，既保持拒绝式更新，
	// 也不再依赖网络载荷触发 map[] 隐式插入。
	if (componentType == BASEAPP_TYPE && baseapps_.find(componentID) == baseapps_.end())
	{
		baseapps_.insert(std::make_pair(componentID, Baseapp()));
		INFO_MSG(fmt::format("Baseappmgr::onRegisterNewApp: added registered BaseApp({}).\n",
			componentID));
	}
}

//-------------------------------------------------------------------------------------
bool Baseappmgr::initializeBegin()
{
	return true;
}

//-------------------------------------------------------------------------------------
bool Baseappmgr::inInitialize()
{
	return true;
}

//-------------------------------------------------------------------------------------
bool Baseappmgr::initializeEnd()
{
	gameTimer_ = this->dispatcher().addTimer(1000000 / 50, this,
							reinterpret_cast<void *>(TIMEOUT_GAME_TICK));
	return true;
}

//-------------------------------------------------------------------------------------
void Baseappmgr::finalise()
{
	gameTimer_.cancel();
	forward_anywhere_baseapp_messagebuffer_.clear();
	forward_baseapp_messagebuffer_.clear();

	ServerApp::finalise();
}

//-------------------------------------------------------------------------------------
void Baseappmgr::forwardMessage(Network::Channel* pChannel, MemoryStream& s)
{
	if (!validateForwardHeader(s))
	{
		WARNING_MSG("Baseappmgr::forwardMessage: rejected incomplete header.\n");
		s.done();
		return;
	}

	COMPONENT_ID sender_componentID, forward_componentID;

	s >> sender_componentID >> forward_componentID;
	Components& components = Components::getSingleton();
	Components::ComponentInfos* senderInfos =
		findBoundComponentSource(pChannel, BASEAPP_TYPE, sender_componentID);
	if (senderInfos == NULL)
	{
		WARNING_MSG(fmt::format("Baseappmgr::forwardMessage: rejected unbound senderComponent({}), channel={}!\n",
			sender_componentID, (pChannel != NULL ? pChannel->c_str() : "null")));
		s.done();
		return;
	}

	Components::ComponentInfos* targetInfos =
		components.findComponent(BASEAPP_TYPE, forward_componentID);
	if (!isAvailableBaseappTarget(targetInfos, false))
	{
		WARNING_MSG(fmt::format("Baseappmgr::forwardMessage: rejected unavailable targetComponent({})!\n",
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
bool Baseappmgr::componentsReady()
{
	Components::COMPONENTS& cts = Components::getSingleton().getComponents(BASEAPP_TYPE);
	Components::COMPONENTS::iterator ctiter = cts.begin();
	for(; ctiter != cts.end(); ++ctiter)
	{
		if (!isAvailableBaseappTarget(&(*ctiter), true))
			return false;
	}

	return true;
}

//-------------------------------------------------------------------------------------
bool Baseappmgr::componentReady(COMPONENT_ID cid)
{
	Components::ComponentInfos* cinfos = Components::getSingleton().findComponent(BASEAPP_TYPE, cid);
	return isAvailableBaseappTarget(cinfos, true);
}

//-------------------------------------------------------------------------------------
uint32 Baseappmgr::numLoadBalancingApp()
{
	uint32 num = 0;
	std::map< COMPONENT_ID, Baseapp >::iterator iter = baseapps_.begin();

	for (; iter != baseapps_.end(); ++iter)
	{
		if ((iter->second.flags() & APP_FLAGS_NOT_PARTCIPATING_LOAD_BALANCING) > 0)
			continue;

		++num;
	}

	return num;
}

//-------------------------------------------------------------------------------------
void Baseappmgr::updateBaseapp(Network::Channel* pChannel, COMPONENT_ID componentID,
							ENTITY_ID numEntitys, ENTITY_ID numProxices, ENTITY_ID numClients,
							float load, uint32 flags)
{
	Components& components = Components::getSingleton();
	Components::ComponentInfos* sourceInfos =
		componentID == 0 ? NULL : components.findComponent(BASEAPP_TYPE, componentID);
	std::map<COMPONENT_ID, Baseapp>::iterator baseappIter = baseapps_.find(componentID);
	if (pChannel == NULL || pChannel->isExternal() ||
		!Security::isBoundComponentSource(componentID, sourceInfos, pChannel) ||
		baseappIter == baseapps_.end() || numEntitys < 0 || numProxices < 0 || numClients < 0 ||
		!Security::isValidComponentMetric(load))
	{
		WARNING_MSG(fmt::format("Baseappmgr::updateBaseapp: rejected componentID({}), load({})!\n",
			componentID, load));
		return;
	}

	Baseapp& baseapp = baseappIter->second;
	
	baseapp.load(load);
	baseapp.numProxices(numProxices);
	baseapp.updateConfirmedClients(numClients);
	baseapp.numEntitys(numEntitys);
	baseapp.flags(flags);

	sourceInfos->appFlags = flags;
	
	updateBestBaseapp();
}

//-------------------------------------------------------------------------------------
COMPONENT_ID Baseappmgr::findFreeBaseapp()
{
	const uint64 now = timestamp();
	const float reservationSeconds = std::max(30.f, Network::g_channelExternalTimeout);
	const uint64 reservationMaximumAge = static_cast<uint64>(reservationSeconds * stampsPerSecond());
	for (std::map<COMPONENT_ID, Baseapp>::iterator iter = baseapps_.begin(); iter != baseapps_.end(); ++iter)
		iter->second.expirePendingLogins(now, reservationMaximumAge);

	std::size_t totalAssignedClients = 0;
	std::size_t appCount = 0;
	for (std::map<COMPONENT_ID, Baseapp>::const_iterator iter = baseapps_.begin(); iter != baseapps_.end(); ++iter)
	{
		if ((iter->second.flags() & APP_FLAGS_NOT_PARTCIPATING_LOAD_BALANCING) == 0 &&
			!iter->second.isDestroyed() && iter->second.initProgress() > 1.f)
		{
			totalAssignedClients += iter->second.assignedClients();
			++appCount;
		}
	}

	COMPONENT_ID cid = 0;
	double bestScore = std::numeric_limits<double>::max();
	std::size_t bestAssignedClients = std::numeric_limits<std::size_t>::max();
	ENTITY_ID bestConfirmedEntities = std::numeric_limits<ENTITY_ID>::max();

	for (std::map<COMPONENT_ID, Baseapp>::iterator iter = baseapps_.begin(); iter != baseapps_.end(); ++iter)
	{
		if ((iter->second.flags() & APP_FLAGS_NOT_PARTCIPATING_LOAD_BALANCING) > 0)
			continue;
		
		// 首先进程必须活着且初始化完毕
		if(!iter->second.isDestroyed() && iter->second.initProgress() > 1.f)
		{
			const std::size_t assignedClients = iter->second.assignedClients();
			const double score = baseappPlacementScore(
				iter->second.load(), assignedClients, totalAssignedClients, appCount);
			if (score < bestScore ||
				(score == bestScore && assignedClients < bestAssignedClients) ||
				(score == bestScore && assignedClients == bestAssignedClients &&
					iter->second.numEntities() < bestConfirmedEntities))
			{
				cid = iter->first;
				bestScore = score;
				bestAssignedClients = assignedClients;
				bestConfirmedEntities = iter->second.numEntities();
			}
		}
	}

	return cid;
}

//-------------------------------------------------------------------------------------
void Baseappmgr::updateBestBaseapp()
{
	bestBaseappID_ = findFreeBaseapp();
}

//-------------------------------------------------------------------------------------
void Baseappmgr::reqCreateEntityAnywhere(Network::Channel* pChannel, MemoryStream& s) 
{
	COMPONENT_ID sourceID = 0;
	if (!validateEntityCreationRequest(s, false, sourceID))
	{
		WARNING_MSG("Baseappmgr::reqCreateEntityAnywhere: rejected malformed or oversized payload.\n");
		s.done();
		return;
	}

	Components::ComponentInfos* cinfos =
		findBoundComponentSource(pChannel, BASEAPP_TYPE, sourceID);
	if (cinfos == NULL)
	{
		WARNING_MSG(fmt::format("Baseappmgr::reqCreateEntityAnywhere: rejected unbound BaseApp componentID={}.\n",
			sourceID));
		s.done();
		return;
	}

	// 此时肯定是在运行状态中，但有可能在等待创建space
	// 所以初始化进度没有完成, 在只有一个baseapp的情况下如果这
	// 里不进行设置将是一个相互等待的状态
	if(cinfos)
		cinfos->state = COMPONENT_STATE_RUN;

	updateBestBaseapp();

	if (bestBaseappID_ == 0 && numLoadBalancingApp() == 0)
	{
		ERROR_MSG(fmt::format("Baseappmgr::reqCreateEntityAnywhere: Unable to allocate baseapp for load balancing! baseappSize={}.\n",
			baseapps_.size()));
	}

	cinfos = Components::getSingleton().findComponent(BASEAPP_TYPE, bestBaseappID_);
	if (!isAvailableBaseappTarget(cinfos, true))
	{
		Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
		ForwardItem* pFI = new AppForwardItem();
		pFI->pBundle = pBundle;
		(*pBundle).newMessage(BaseappInterface::onCreateEntityAnywhere);
		(*pBundle).append((char*)s.data() + s.rpos(), (int)s.length());
		s.done();

		int runstate = -1;
		if (cinfos)
			runstate = (int)cinfos->state;

		WARNING_MSG(fmt::format("Baseappmgr::reqCreateEntityAnywhere: not found baseapp({}, runstate={}, pChannel={}), message is buffered.\n",
			bestBaseappID_, runstate, (cinfos && cinfos->pChannel ? cinfos->pChannel->c_str() : "NULL")));

		pFI->pHandler = NULL;
		forward_anywhere_baseapp_messagebuffer_.push(pFI);
		return;
	}
	
	//DEBUG_MSG("Baseappmgr::reqCreateEntityAnywhere: %s opsize=%d, selBaseappIdx=%d.\n", 
	//	pChannel->c_str(), s.opsize(), currentBaseappIndex);

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	(*pBundle).newMessage(BaseappInterface::onCreateEntityAnywhere);

	(*pBundle).append((char*)s.data() + s.rpos(), (int)s.length());
	cinfos->pChannel->send(pBundle);
	s.done();

	// 预先将实体数量增加
	std::map< COMPONENT_ID, Baseapp >::iterator baseapps_iter = baseapps_.find(bestBaseappID_);
	if (baseapps_iter != baseapps_.end())
	{
		baseapps_iter->second.incNumEntities();
	}
}

//-------------------------------------------------------------------------------------
void Baseappmgr::reqCreateEntityRemotely(Network::Channel* pChannel, MemoryStream& s)
{
	COMPONENT_ID sourceID = 0;
	if (!validateEntityCreationRequest(s, true, sourceID))
	{
		WARNING_MSG("Baseappmgr::reqCreateEntityRemotely: rejected malformed or oversized payload.\n");
		s.done();
		return;
	}

	Components::ComponentInfos* cinfos =
		findBoundComponentSource(pChannel, BASEAPP_TYPE, sourceID);
	if (cinfos == NULL)
	{
		WARNING_MSG(fmt::format("Baseappmgr::reqCreateEntityRemotely: rejected unbound BaseApp componentID={}.\n",
			sourceID));
		s.done();
		return;
	}

	// 此时肯定是在运行状态中，但有可能在等待创建space
	// 所以初始化进度没有完成, 在只有一个baseapp的情况下如果这
	// 里不进行设置将是一个相互等待的状态
	if (cinfos)
		cinfos->state = COMPONENT_STATE_RUN;

	COMPONENT_ID createToComponentID = 0;
	s >> createToComponentID;

	cinfos = Components::getSingleton().findComponent(BASEAPP_TYPE, createToComponentID);
	if (!isAvailableBaseappTarget(cinfos, true))
	{
		Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
		ForwardItem* pFI = new AppForwardItem();
		pFI->pBundle = pBundle;
		(*pBundle).newMessage(BaseappInterface::onCreateEntityRemotely);
		(*pBundle).append((char*)s.data() + s.rpos(), (int)s.length());
		s.done();

		int runstate = -1;
		if (cinfos)
			runstate = (int)cinfos->state;

		WARNING_MSG(fmt::format("Baseappmgr::reqCreateEntityRemotely: not found baseapp({}, runstate={}, pChannel={}), message is buffered.\n",
			createToComponentID, runstate, (cinfos && cinfos->pChannel ? cinfos->pChannel->c_str() : "NULL")));

		pFI->pHandler = NULL;
		forward_baseapp_messagebuffer_.push(createToComponentID, pFI);
		return;
	}

	//DEBUG_MSG("Baseappmgr::reqCreateEntityRemotely: %s opsize=%d, selBaseappIdx=%d.\n", 
	//	pChannel->c_str(), s.opsize(), currentBaseappIndex);

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	(*pBundle).newMessage(BaseappInterface::onCreateEntityRemotely);

	(*pBundle).append((char*)s.data() + s.rpos(), (int)s.length());
	cinfos->pChannel->send(pBundle);
	s.done();

	// 预先将实体数量增加
	std::map< COMPONENT_ID, Baseapp >::iterator baseapps_iter = baseapps_.find(createToComponentID);
	if (baseapps_iter != baseapps_.end())
	{
		baseapps_iter->second.incNumEntities();
	}
}

//-------------------------------------------------------------------------------------
void Baseappmgr::reqCreateEntityAnywhereFromDBIDQueryBestBaseappID(Network::Channel* pChannel, MemoryStream& s)
{
	if (!validateDBIDQueryRequest(s))
	{
		WARNING_MSG("Baseappmgr::reqCreateEntityAnywhereFromDBIDQueryBestBaseappID: rejected malformed or oversized payload.\n");
		s.done();
		return;
	}

	Components::ComponentInfos* cinfos =
		findBoundComponentSource(pChannel, BASEAPP_TYPE);
	if (cinfos == NULL)
	{
		WARNING_MSG("Baseappmgr::reqCreateEntityAnywhereFromDBIDQueryBestBaseappID: rejected unbound BaseApp source.\n");
		s.done();
		return;
	}

	// 此时肯定是在运行状态中，但有可能在等待创建space
	// 所以初始化进度没有完成, 在只有一个baseapp的情况下如果这
	// 里不进行设置将是一个相互等待的状态
	if (cinfos)
		cinfos->state = COMPONENT_STATE_RUN;

	updateBestBaseapp();

	if (bestBaseappID_ == 0 && numLoadBalancingApp() == 0)
	{
		ERROR_MSG(fmt::format("Baseappmgr::reqCreateEntityAnywhereFromDBIDQueryBestBaseappID: Unable to allocate baseapp for load balancing! baseappSize={}.\n",
			baseapps_.size()));
	}

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	(*pBundle).newMessage(BaseappInterface::onGetCreateEntityAnywhereFromDBIDBestBaseappID);

	(*pBundle) << bestBaseappID_;
	(*pBundle).append((char*)s.data() + s.rpos(), (int)s.length());
	pChannel->send(pBundle);

	s.done();
}

//-------------------------------------------------------------------------------------
void Baseappmgr::reqCreateEntityAnywhereFromDBID(Network::Channel* pChannel, MemoryStream& s) 
{
	COMPONENT_ID sourceID = 0;
	if (!validateDBIDCreationForward(s, sourceID))
	{
		WARNING_MSG("Baseappmgr::reqCreateEntityAnywhereFromDBID: rejected malformed or oversized payload.\n");
		s.done();
		return;
	}

	Components::ComponentInfos* cinfos =
		findBoundComponentSource(pChannel, BASEAPP_TYPE, sourceID);
	if (cinfos == NULL)
	{
		WARNING_MSG(fmt::format("Baseappmgr::reqCreateEntityAnywhereFromDBID: rejected unbound BaseApp componentID={}.\n",
			sourceID));
		s.done();
		return;
	}

	// 此时肯定是在运行状态中，但有可能在等待创建space
	// 所以初始化进度没有完成, 在只有一个baseapp的情况下如果这
	// 里不进行设置将是一个相互等待的状态
	if(cinfos)
		cinfos->state = COMPONENT_STATE_RUN;

	COMPONENT_ID targetComponentID = 0;
	s >> targetComponentID;

	cinfos = Components::getSingleton().findComponent(BASEAPP_TYPE, targetComponentID);
	if (!isAvailableBaseappTarget(cinfos, true))
	{
		Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
		ForwardItem* pFI = new AppForwardItem();
		pFI->pBundle = pBundle;
		(*pBundle).newMessage(BaseappInterface::createEntityAnywhereFromDBIDOtherBaseapp);
		(*pBundle).append((char*)s.data() + s.rpos(), (int)s.length());
		s.done();

		int runstate = -1;
		if (cinfos)
			runstate = (int)cinfos->state;

		WARNING_MSG(fmt::format("Baseappmgr::reqCreateEntityAnywhereFromDBID: not found baseapp({}, runstate={}, pChannel={}), message is buffered.\n",
			targetComponentID, runstate, (cinfos && cinfos->pChannel ? cinfos->pChannel->c_str() : "NULL")));

		pFI->pHandler = NULL;
		forward_anywhere_baseapp_messagebuffer_.push(pFI);
		return;
	}
	
	//DEBUG_MSG("Baseappmgr::reqCreateEntityAnywhereFromDBID: %s opsize=%d, selBaseappIdx=%d.\n", 
	//	pChannel->c_str(), s.opsize(), currentBaseappIndex);

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	(*pBundle).newMessage(BaseappInterface::createEntityAnywhereFromDBIDOtherBaseapp);

	(*pBundle).append((char*)s.data() + s.rpos(), (int)s.length());
	cinfos->pChannel->send(pBundle);
	s.done();

	// 预先将实体数量增加
	std::map< COMPONENT_ID, Baseapp >::iterator baseapps_iter = baseapps_.find(targetComponentID);
	if (baseapps_iter != baseapps_.end())
	{
		baseapps_iter->second.incNumEntities();
	}
}

//-------------------------------------------------------------------------------------
void Baseappmgr::reqCreateEntityRemotelyFromDBID(Network::Channel* pChannel, MemoryStream& s)
{
	COMPONENT_ID sourceID = 0;
	if (!validateDBIDCreationForward(s, sourceID))
	{
		WARNING_MSG("Baseappmgr::reqCreateEntityRemotelyFromDBID: rejected malformed or oversized payload.\n");
		s.done();
		return;
	}

	Components::ComponentInfos* cinfos =
		findBoundComponentSource(pChannel, BASEAPP_TYPE, sourceID);
	if (cinfos == NULL)
	{
		WARNING_MSG(fmt::format("Baseappmgr::reqCreateEntityRemotelyFromDBID: rejected unbound BaseApp componentID={}.\n",
			sourceID));
		s.done();
		return;
	}

	// 此时肯定是在运行状态中，但有可能在等待创建space
	// 所以初始化进度没有完成, 在只有一个baseapp的情况下如果这
	// 里不进行设置将是一个相互等待的状态
	if (cinfos)
		cinfos->state = COMPONENT_STATE_RUN;

	COMPONENT_ID targetComponentID = 0;
	s >> targetComponentID;

	cinfos = Components::getSingleton().findComponent(BASEAPP_TYPE, targetComponentID);
	if (!isAvailableBaseappTarget(cinfos, true))
	{
		Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
		ForwardItem* pFI = new AppForwardItem();
		pFI->pBundle = pBundle;
		(*pBundle).newMessage(BaseappInterface::createEntityRemotelyFromDBIDOtherBaseapp);
		(*pBundle).append((char*)s.data() + s.rpos(), (int)s.length());
		s.done();

		int runstate = -1;
		if (cinfos)
			runstate = (int)cinfos->state;

		WARNING_MSG(fmt::format("Baseappmgr::reqCreateEntityRemotelyFromDBID: not found baseapp({}, runstate={}, pChannel={}), message is buffered.\n", 
			targetComponentID, runstate, (cinfos && cinfos->pChannel ? cinfos->pChannel->c_str() : "NULL")));

		pFI->pHandler = NULL;
		forward_baseapp_messagebuffer_.push(targetComponentID, pFI);
		return;
	}

	//DEBUG_MSG("Baseappmgr::reqCreateEntityRemotelyFromDBID: %s opsize=%d, selBaseappIdx=%d.\n", 
	//	pChannel->c_str(), s.opsize(), currentBaseappIndex);

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	(*pBundle).newMessage(BaseappInterface::createEntityRemotelyFromDBIDOtherBaseapp);

	(*pBundle).append((char*)s.data() + s.rpos(), (int)s.length());
	cinfos->pChannel->send(pBundle);
	s.done();

	// 预先将实体数量增加
	std::map< COMPONENT_ID, Baseapp >::iterator baseapps_iter = baseapps_.find(targetComponentID);
	if (baseapps_iter != baseapps_.end())
	{
		baseapps_iter->second.incNumEntities();
	}
}

//-------------------------------------------------------------------------------------
void Baseappmgr::registerPendingAccountToBaseapp(Network::Channel* pChannel, MemoryStream& s)
{
	if (!validatePendingLoginRequest(s, false))
	{
		WARNING_MSG("Baseappmgr::registerPendingAccountToBaseapp: rejected malformed or oversized payload.\n");
		s.done();
		return;
	}

	Components::ComponentInfos* sourceInfos =
		findBoundComponentSource(pChannel, LOGINAPP_TYPE);
	if (sourceInfos == NULL)
	{
		WARNING_MSG("Baseappmgr::registerPendingAccountToBaseapp: rejected unbound LoginApp source.\n");
		s.done();
		return;
	}

	std::string loginName;
	std::string accountName;
	std::string password;
	std::string datas;
	DBID entityDBID;
	uint32 flags;
	uint64 deadline;
	int clientType;
	bool forceInternalLogin;
	bool needCheckPassword;

	s >> loginName >> accountName >> password >> needCheckPassword >> entityDBID >> flags >> deadline >> clientType >> forceInternalLogin;
	s.readBlob(datas);

	if (pending_logins_.find(loginName) != pending_logins_.end())
	{
		ERROR_MSG(fmt::format("Baseappmgr::registerPendingAccountToBaseapp: Already registered! accountName={}.\n",
			 loginName));

		return;
	}

	pending_logins_[loginName] = PendingLogin(sourceInfos->cid, 0);

	updateBestBaseapp();

	if (bestBaseappID_ == 0 && numLoadBalancingApp() == 0)
	{
		ERROR_MSG(fmt::format("Baseappmgr::registerPendingAccountToBaseapp: Unable to allocate baseapp for load balancing! baseappSize={}, accountName={}.\n",
			baseapps_.size(), loginName));
	}

	ENTITY_ID eid = 0;
	Components::ComponentInfos* cinfos =
		Components::getSingleton().findComponent(BASEAPP_TYPE, bestBaseappID_);

	if (!isAvailableBaseappTarget(cinfos, true))
	{
		Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
		ForwardItem* pFI = new AppForwardItem();

		pFI->pBundle = pBundle;
		(*pBundle).newMessage(BaseappInterface::registerPendingLogin);
		(*pBundle) << loginName << accountName << password << needCheckPassword << eid << entityDBID << flags << deadline << clientType << forceInternalLogin;
		pBundle->appendBlob(datas);

		int runstate = -1;
		if (cinfos)
			runstate = (int)cinfos->state;

		WARNING_MSG(fmt::format("Baseappmgr::registerPendingAccountToBaseapp: not found baseapp({}, runstate={}, pChannel={}), message is buffered.\n",
			bestBaseappID_, runstate, (cinfos && cinfos->pChannel ? cinfos->pChannel->c_str() : "NULL")));

		pFI->pHandler = NULL;
		forward_anywhere_baseapp_messagebuffer_.push(pFI);
		return;
	}

	std::map< COMPONENT_ID, Baseapp >::iterator baseapps_iter = baseapps_.find(bestBaseappID_);

	DEBUG_MSG(fmt::format("Baseappmgr::registerPendingAccountToBaseapp:{}. allocBaseapp={}, numEntities={}.\n",
		accountName, bestBaseappID_, (bestBaseappID_ > 0 ? baseapps_iter->second.numEntities() : 0)));
	
	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	(*pBundle).newMessage(BaseappInterface::registerPendingLogin);
	(*pBundle) << loginName << accountName << password << needCheckPassword << eid << entityDBID << flags << deadline << clientType << forceInternalLogin;
	pBundle->appendBlob(datas);
	cinfos->pChannel->send(pBundle);

	// 待确认登录必须独立于 BaseApp 周期上报保留，否则状态覆盖会让突发登录持续命中同一实例。
	// Pending logins stay separate from periodic BaseApp reports so a status update cannot erase burst reservations.
	pending_logins_[loginName].baseappID = bestBaseappID_;
	if (baseapps_iter != baseapps_.end())
		baseapps_iter->second.reservePendingLogin(timestamp());
}

//-------------------------------------------------------------------------------------
void Baseappmgr::registerPendingAccountToBaseappAddr(Network::Channel* pChannel, MemoryStream& s)
{
	if (!validatePendingLoginRequest(s, true))
	{
		WARNING_MSG("Baseappmgr::registerPendingAccountToBaseappAddr: rejected malformed or oversized payload.\n");
		s.done();
		return;
	}

	Components::ComponentInfos* sourceInfos =
		findBoundComponentSource(pChannel, LOGINAPP_TYPE);
	if (sourceInfos == NULL)
	{
		WARNING_MSG("Baseappmgr::registerPendingAccountToBaseappAddr: rejected unbound LoginApp source.\n");
		s.done();
		return;
	}

	COMPONENT_ID componentID;
	std::string loginName;
	std::string accountName;
	std::string password;
	std::string datas;
	ENTITY_ID entityID;
	DBID entityDBID;
	uint32 flags;
	uint64 deadline;
	int clientType;
	bool forceInternalLogin;
	bool needCheckPassword;

	s >> componentID >> loginName >> accountName >> password >> needCheckPassword >> entityID >> entityDBID >> flags >> deadline >> clientType >> forceInternalLogin;
	s.readBlob(datas);

	DEBUG_MSG(fmt::format("Baseappmgr::registerPendingAccountToBaseappAddr:{0}, componentID={1}, entityID={2}.\n",
		accountName, componentID, entityID));

	if (pending_logins_.find(loginName) != pending_logins_.end())
	{
		ERROR_MSG(fmt::format("Baseappmgr::registerPendingAccountToBaseappAddr: Already registered! accountName={}.\n",
			loginName));

		return;
	}

	pending_logins_[loginName] = PendingLogin(sourceInfos->cid, 0);

	Components::ComponentInfos* cinfos =
		Components::getSingleton().findComponent(BASEAPP_TYPE, componentID);
	if (!isAvailableBaseappTarget(cinfos, true))
	{
		ERROR_MSG(fmt::format("Baseappmgr::registerPendingAccountToBaseappAddr: not found baseapp({}).\n", componentID));
		sendAllocatedBaseappAddr(pChannel, loginName, accountName, "", 0, 0);
		return;
	}
	
	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	(*pBundle).newMessage(BaseappInterface::registerPendingLogin);
	(*pBundle) << loginName << accountName << password << needCheckPassword << entityID << entityDBID << flags << deadline << clientType << forceInternalLogin;
	pBundle->appendBlob(datas);
	cinfos->pChannel->send(pBundle);

	std::map<COMPONENT_ID, Baseapp>::iterator baseappIter = baseapps_.find(componentID);
	pending_logins_[loginName].baseappID = componentID;
	if (baseappIter != baseapps_.end())
		baseappIter->second.reservePendingLogin(timestamp());
}

//-------------------------------------------------------------------------------------
void Baseappmgr::onPendingAccountGetBaseappAddr(Network::Channel* pChannel, 
							  std::string& loginName, std::string& accountName, std::string& addr, uint16 tcp_port, uint16 udp_port)
{
	auto pending = pending_logins_.find(loginName);
	auto* source = Components::getSingleton().findComponent(pChannel);
	if (pending == pending_logins_.end() || !source || source->componentType != BASEAPP_TYPE ||
		(pending->second.baseappID != 0 && pending->second.baseappID != source->cid))
		return;

	sendAllocatedBaseappAddr(pChannel, loginName, accountName, addr, tcp_port, udp_port);
}

//-------------------------------------------------------------------------------------
void Baseappmgr::sendAllocatedBaseappAddr(Network::Channel* pChannel, 
							  std::string& loginName, std::string& accountName, const std::string& addr, uint16 tcp_port, uint16 udp_port)
{
	KBEUnordered_map< std::string, PendingLogin >::iterator iter = pending_logins_.find(loginName);
	if(iter == pending_logins_.end())
	{
		ERROR_MSG(fmt::format("Baseappmgr::sendAllocatedBaseappAddr: not found accountName({}), pending_logins error!\n", loginName));
		return;
	}
	
	Components::ComponentInfos* cinfos = Components::getSingleton().findComponent(iter->second.loginappID);
	if(cinfos == NULL || cinfos->pChannel == NULL)
	{
		ERROR_MSG(fmt::format("Baseappmgr::sendAllocatedBaseappAddr: not found loginapp! accountName={}\n", loginName));
		if (iter->second.baseappID != 0)
		{
			std::map<COMPONENT_ID, Baseapp>::iterator baseappIter = baseapps_.find(iter->second.baseappID);
			if (baseappIter != baseapps_.end())
				baseappIter->second.releasePendingLogin();
		}
		pending_logins_.erase(iter);
		return;
	}

	Network::Bundle* pBundleToLoginapp = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	(*pBundleToLoginapp).newMessage(LoginappInterface::onLoginAccountQueryBaseappAddrFromBaseappmgr);

	LoginappInterface::onLoginAccountQueryBaseappAddrFromBaseappmgrArgs5::staticAddToBundle((*pBundleToLoginapp), loginName,
		accountName, addr, tcp_port, udp_port);

	cinfos->pChannel->send(pBundleToLoginapp);
	if ((addr.empty() || (tcp_port == 0 && udp_port == 0)) && iter->second.baseappID != 0)
	{
		std::map<COMPONENT_ID, Baseapp>::iterator baseappIter = baseapps_.find(iter->second.baseappID);
		if (baseappIter != baseapps_.end())
			baseappIter->second.releasePendingLogin();
	}
	pending_logins_.erase(iter);
}

//-------------------------------------------------------------------------------------
void Baseappmgr::onBaseappInitProgress(Network::Channel* pChannel, COMPONENT_ID cid, float progress)
{
	Components& components = Components::getSingleton();
	Components::ComponentInfos* sourceInfos =
		cid == 0 ? NULL : components.findComponent(BASEAPP_TYPE, cid);
	std::map<COMPONENT_ID, Baseapp>::iterator baseappIter = baseapps_.find(cid);
	if (pChannel == NULL || pChannel->isExternal() ||
		!Security::isBoundComponentSource(cid, sourceInfos, pChannel) ||
		baseappIter == baseapps_.end() || !Security::isValidComponentMetric(progress))
	{
		WARNING_MSG(fmt::format("Baseappmgr::onBaseappInitProgress: rejected cid({}), progress({})!\n",
			cid, progress));
		return;
	}

	if(progress > 1.f)
	{
		INFO_MSG(fmt::format("Baseappmgr::onBaseappInitProgress: cid={0}, progress={1}.\n",
			cid , (progress > 1.f ? 1.f : progress)));
	}

	baseappIter->second.initProgress(progress);

	size_t completedCount = 0;

	std::map< COMPONENT_ID, Baseapp >::iterator iter1 = baseapps_.begin();
	for(; iter1 != baseapps_.end(); ++iter1)
	{
		if((*iter1).second.initProgress() > 1.f)
		{
			Components::ComponentInfos* cinfos = components.findComponent(BASEAPP_TYPE, iter1->first);
			if(cinfos)
				cinfos->state = COMPONENT_STATE_RUN;

			completedCount++;
		}
	}

	if(completedCount >= baseapps_.size())
	{
		baseappsInitProgress_ = 100.f;
		INFO_MSG("Baseappmgr::onBaseappInitProgress: all completed!\n");
	}
	else
	{
		baseappsInitProgress_ = float(completedCount) / float(baseapps_.size());
	}

	Components::COMPONENTS& cts = Components::getSingleton().getComponents(LOGINAPP_TYPE);

	Components::COMPONENTS::iterator iter = cts.begin();
	for(; iter != cts.end(); ++iter)
	{
		if((*iter).pChannel == NULL)
			continue;

		Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);

		(*pBundle).newMessage(LoginappInterface::onBaseappInitProgress);
		(*pBundle) << baseappsInitProgress_;
		(*iter).pChannel->send(pBundle);
	}
}

//-------------------------------------------------------------------------------------
void Baseappmgr::queryAppsLoads(Network::Channel* pChannel, MemoryStream& s)
{
	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	ConsoleInterface::ConsoleQueryAppsLoadsHandler msgHandler;
	(*pBundle).newMessage(msgHandler);

	//(*pBundle) << g_componentType;

	std::map< COMPONENT_ID, Baseapp >::iterator iter1 = baseapps_.begin();
	for (; iter1 != baseapps_.end(); ++iter1)
	{
		Baseapp& baseappref = iter1->second;
		(*pBundle) << iter1->first;
		(*pBundle) << baseappref.load();
		(*pBundle) << baseappref.numEntitys();
		(*pBundle) << baseappref.numEntities();
		(*pBundle) << baseappref.numProxices();
		(*pBundle) << baseappref.flags();
	}

	pChannel->send(pBundle);
}

//-------------------------------------------------------------------------------------
void Baseappmgr::reqAccountBindEmailAllocCallbackLoginapp(Network::Channel* pChannel, COMPONENT_ID reqBaseappID, ENTITY_ID entityID, std::string& accountName, std::string& email,
	SERVER_ERROR_CODE failedcode, std::string& code)
{
	INFO_MSG(fmt::format("Baseappmgr::reqAccountBindEmailAllocCallbackLoginapp: {}({}) failedcode={}! reqBaseappID={}\n",
		accountName, entityID, failedcode, reqBaseappID));

	Components::COMPONENTS& cts = Components::getSingleton().getComponents(LOGINAPP_TYPE);

	Components::COMPONENTS::iterator iter = cts.begin();
	for (; iter != cts.end(); ++iter)
	{
		if ((*iter).groupOrderid != 1)
			continue;

		if ((*iter).pChannel == NULL)
			continue;

		Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);

		(*pBundle).newMessage(LoginappInterface::onReqAccountBindEmailAllocCallbackLoginapp);

		LoginappInterface::onReqAccountBindEmailAllocCallbackLoginappArgs6::staticAddToBundle((*pBundle), reqBaseappID,
			entityID, accountName, email, failedcode, code);

		(*iter).pChannel->send(pBundle);
		break;
	}
}

//-------------------------------------------------------------------------------------
void Baseappmgr::onReqAccountBindEmailCBFromLoginapp(Network::Channel* pChannel, COMPONENT_ID reqBaseappID, ENTITY_ID entityID, std::string& accountName, std::string& email,
	SERVER_ERROR_CODE failedcode, std::string& code, std::string& loginappCBHost, uint16 loginappCBPort)
{
	INFO_MSG(fmt::format("Baseappmgr::onReqAccountBindEmailCBFromLoginapp: {}({}) failedcode={}! loginappAddr={}:{}, reqBaseappID={}\n",
		accountName, entityID, failedcode, loginappCBHost, loginappCBPort, reqBaseappID));

	Components::ComponentInfos* cinfos = Components::getSingleton().findComponent(reqBaseappID);
	if (cinfos == NULL || cinfos->pChannel == NULL)
	{
		ERROR_MSG("Baseappmgr::onReqAccountBindEmailCBFromLoginapp: not found baseapp!\n");
		return;
	}

	Network::Bundle* pBundleToBaseapp = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	(*pBundleToBaseapp).newMessage(BaseappInterface::onReqAccountBindEmailCBFromBaseappmgr);

	BaseappInterface::onReqAccountBindEmailCBFromBaseappmgrArgs7::staticAddToBundle((*pBundleToBaseapp),
		entityID, accountName, email, failedcode, code, loginappCBHost, loginappCBPort);

	cinfos->pChannel->send(pBundleToBaseapp);
}

//-------------------------------------------------------------------------------------

}
