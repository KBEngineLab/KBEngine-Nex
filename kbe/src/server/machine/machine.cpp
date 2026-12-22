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


#include "machine.h"
#include "machine_interface.h"
#include "network/common.h"
#include "network/tcp_packet.h"
#include "network/udp_packet.h"
#include "network/message_handler.h"
#include "network/bundle_broadcast.h"
#include "helper/sys_info.h"
#include "thread/threadpool.h"
#include "server/component_active_report_handler.h"

#include "../baseappmgr/baseappmgr_interface.h"
#include "../cellappmgr/cellappmgr_interface.h"
#include "../baseapp/baseapp_interface.h"
#include "../cellapp/cellapp_interface.h"
#include "../dbmgr/dbmgr_interface.h"
#include "../loginapp/loginapp_interface.h"
#include "../tools/logger/logger_interface.h"
#include "../../server/tools/interfaces/interfaces_interface.h"
#include "../../server/tools/bots/bots_interface.h"
#include "common/md5.h"

namespace KBEngine{
	
ServerConfig g_serverConfig;
KBE_SINGLETON_INIT(Machine);

namespace
{
bool isLoopbackAddress(uint32 ip)
{
	return ip == Network::LOCALHOST;
}

void sendLifecycleReply(Network::Channel* pChannel, uint16 finderRecvPort, bool success, const char* operationName)
{
	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	(*pBundle) << success;

	if (finderRecvPort != 0)
	{
		Network::EndPoint ep;
		ep.socket(SOCK_DGRAM);

		if (!ep.good())
		{
			ERROR_MSG(fmt::format("Machine::{}: Failed to create socket.\n", operationName));
			Network::Bundle::reclaimPoolObject(pBundle);
			return;
		}

		// finderRecvPort is already encoded in network byte order by the client.
		// finderRecvPort 已由客户端按网络字节序编码，不能再次 htons。
		ep.sendto(pBundle, finderRecvPort, pChannel->addr().ip);
		Network::Bundle::reclaimPoolObject(pBundle);
		return;
	}

	pChannel->send(pBundle);
}

bool isMachineLocalAddress(const Network::NetworkInterface& networkInterface, uint32 broadcastAddr, uint32 ip)
{
	return networkInterface.intaddr().ip == ip ||
		networkInterface.extaddr().ip == ip ||
		(broadcastAddr != 0 && broadcastAddr == ip);
}

bool canReturnLocalComponent(const Network::NetworkInterface& networkInterface,
	uint32 broadcastAddr, const Components::ComponentInfos* info, uint32 requesterAddr)
{
	if(isMachineLocalAddress(networkInterface, broadcastAddr, info->pIntAddr->ip))
		return true;

	// Some single-machine deployments bind server components to 127.0.0.1 while
	// Machine listens on a physical interface for broadcast discovery. The confirmed
	// broadcast interface is part of Machine's local identity even when the main TCP
	// endpoint stays on loopback, so local consoles using that interface can still
	// inspect loopback-bound components without exposing them to remote machines.
	// 部分单机部署会让服务组件绑定 127.0.0.1，而 Machine 使用物理网卡处理广播发现。
	// 已确认的广播网卡也是 Machine 的本机身份；本机控制台经该网卡访问时仍可查看
	// loopback 组件，但远端机器不会拿到不可达的 loopback 地址。
	if(isLoopbackAddress(info->pIntAddr->ip))
	{
		return requesterAddr == 0 ||
			isLoopbackAddress(requesterAddr) ||
			isMachineLocalAddress(networkInterface, broadcastAddr, requesterAddr);
	}

	return false;
}

bool canAcceptLocalBroadcast(const Network::NetworkInterface& networkInterface,
	uint32 broadcastAddr, uint32 componentIntAddr, uint32 packetAddr)
{
	if(isMachineLocalAddress(networkInterface, broadcastAddr, componentIntAddr))
		return true;

	// Components can bind internally to loopback while their UDP discovery packet
	// reaches Machine through the physical broadcast interface. Accept that only
	// when the packet itself is from this host, preserving the multi-machine guard.
	// 组件内部地址可能绑定 loopback，但 UDP 发现包经物理广播网卡抵达 Machine。
	// 只有包本身来自本机时才接受，继续保留多机部署的隔离边界。
	return isLoopbackAddress(componentIntAddr) &&
		(isLoopbackAddress(packetAddr) || isMachineLocalAddress(networkInterface, broadcastAddr, packetAddr));
}
}

//-------------------------------------------------------------------------------------
Machine::Machine(Network::EventDispatcher& dispatcher, 
				 Network::NetworkInterface& ninterface, 
				 COMPONENT_TYPE componentType,
				 COMPONENT_ID componentID):
	ServerApp(dispatcher, ninterface, componentType, componentID),
	broadcastAddr_(0),
	ep_(),
	epBroadcast_(),
	epLocal_(),
	pEPPacketReceiver_(NULL),
	pEBPacketReceiver_(NULL),
	pEPLocalPacketReceiver_(NULL),
	localuids_(),
	discoveryRequestCount_(0),
	discoveryHitCount_(0),
	discoveryMissCount_(0),
	discoveryReplyCount_(0),
	discoveryHandlerTotalMicros_(0),
	discoveryHandlerMaxMicros_(0)
{
	SystemInfo::getSingleton().getCPUPer();
	KBEngine::Network::MessageHandlers::pMainMessageHandlers = &MachineInterface::messageHandlers;
}

//-------------------------------------------------------------------------------------
Machine::~Machine()
{
	ep_.close();
	epBroadcast_.close();
	epLocal_.close();
	localuids_.clear();

	SAFE_RELEASE(pEPPacketReceiver_);
	SAFE_RELEASE(pEBPacketReceiver_);
	SAFE_RELEASE(pEPLocalPacketReceiver_);
}

//-------------------------------------------------------------------------------------
void Machine::onBroadcastInterface(Network::Channel* pChannel, int32 uid, std::string& username,
								   COMPONENT_TYPE componentType, COMPONENT_ID componentID, COMPONENT_ID componentIDEx, 
								   COMPONENT_ORDER globalorderid, COMPONENT_ORDER grouporderid, COMPONENT_GUS gus,
									uint32 intaddr, uint16 intport, uint32 extaddr, uint16 extport, std::string& extaddrEx, uint32 pid,
									float cpu, float mem, uint32 usedmem, int8 state, uint32 machineID, uint64 extradata,
									uint64 extradata1, uint64 extradata2, uint64 extradata3, uint32 backRecvAddr, uint16 backRecvPort)
{
	// 先查询一下是否存在相同身份，如果是相同身份且不是一个进程我们需要告知对方启动非法
	Components::ComponentInfos* pinfos = Components::getSingleton().findComponent(componentID);
	if(pinfos && isGameServerComponentType((COMPONENT_TYPE)componentType) && checkComponentUsable(pinfos, false, true))
	{
		if(pinfos->pid != pid || pinfos->pIntAddr->ip != intaddr ||
			username != pinfos->username || uid != pinfos->uid)
		{
			Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);

			MachineInterface::onBroadcastInterfaceArgs25::staticAddToBundle((*pBundle), pinfos->uid,
				pinfos->username, pinfos->componentType, pinfos->cid, componentIDEx, pinfos->globalOrderid, pinfos->groupOrderid, pinfos->gus,
				pinfos->pIntAddr->ip, pinfos->pIntAddr->port,
				pinfos->pExtAddr->ip, pinfos->pExtAddr->port, pinfos->externalAddressEx, pinfos->pid, pinfos->cpu, pinfos->mem, pinfos->usedmem, 
				(int8)pinfos->state, KBEngine::getProcessPID(), pinfos->extradata, pinfos->extradata1, pinfos->extradata2, pinfos->extradata3, 0, 0);

			if(backRecvAddr != 0 && backRecvPort != 0)
			{
				Network::EndPoint ep;
				ep.socket(SOCK_DGRAM);

				if (!ep.good())
				{
					ERROR_MSG("Machine::onBroadcastInterface: Failed to create socket.\n");
					return;
				}

				ep.sendto(pBundle, backRecvPort, backRecvAddr);
				Network::Bundle::reclaimPoolObject(pBundle);
			}
			else
			{
				pChannel->send(pBundle);
			}

			return;
		}
	}

	// 只记录本机启动的进程
	if(canAcceptLocalBroadcast(this->networkInterface(), broadcastAddr_, intaddr, pChannel->addr().ip))
	{
		pinfos = Components::getSingleton().findComponent((COMPONENT_TYPE)componentType, uid, componentID);
		if(pinfos)
		{
			if(checkComponentUsable(pinfos, false, true))
			{
				DEBUG_MSG(fmt::format("Machine::onBroadcastInterface: {} update, pid={}, uid={}, globalorderid={}, grouporderid={}!\n", 
					COMPONENT_NAME_EX((COMPONENT_TYPE)componentType), pid, uid, globalorderid, grouporderid));

				pinfos->globalOrderid = globalorderid;
				pinfos->groupOrderid = grouporderid;
				return;
			}
		}

		// 一台硬件上只能存在一个machine
		if(componentType == MACHINE_TYPE)
		{
			ERROR_MSG("Machine::onBroadcastInterface: A single computer cannot run multiple \"machine\" process!\n");
			return;
		}
	
		std::vector<int32>::iterator iter = std::find(localuids_.begin(), localuids_.end(), uid);
		if(iter == localuids_.end())
		{
			INFO_MSG(fmt::format("Machine::onBroadcastInterface: added newUID {0}.\n", uid));
			localuids_.push_back(uid);
		}

		INFO_MSG(fmt::format("Machine::onBroadcastInterface[{0}]: uid:{1}, username:{2}, componentType:{3}, "
			"componentID:{4}, globalorderid={9}, grouporderid={10}, pid:{11}, intaddr:{5}, intport:{6}, extaddr:{7}, extport:{8}.\n",
				pChannel->c_str(),
				uid,
				username.c_str(),
				COMPONENT_NAME_EX((COMPONENT_TYPE)componentType),
				componentID,
				inet_ntoa((struct in_addr&)intaddr),
				ntohs(intport),
				(extaddr != 0 ? inet_ntoa((struct in_addr&)extaddr) : "nonsupport"),
				ntohs(extport),
				((int32)globalorderid),
				((int32)grouporderid),
				pid));

		Components::getSingleton().addComponent(uid, username.c_str(), 
			(KBEngine::COMPONENT_TYPE)componentType, componentID, globalorderid, grouporderid, gus, intaddr, intport, extaddr, extport, extaddrEx,
			pid, cpu, mem, usedmem, extradata, extradata1, extradata2, extradata3);
	}
}

//-------------------------------------------------------------------------------------
void Machine::checkCellProcess(Network::Channel* channel, MemoryStream& stream)
{
	using namespace CellRecovery;
	const auto& key = g_serverConfig.cellRecoveryKey();
	ProcessMessage request;
	if (!request.read(stream, key) || !channel || channel->protocoltype() != Network::PROTOCOL_UDP)
		return;

	const bool bind = request.command == ProcessCommand::Watch;
	const bool terminate = request.command == ProcessCommand::Terminate;
	if ((bind && request.ticket) || (terminate && (!request.ticket || !g_serverConfig.cellRecoveryTerminate())) ||
		(!bind && !terminate && request.command != ProcessCommand::Check))
		return;

	auto it = cellProcesses_.find(request.request);
	if (it == cellProcesses_.end())
	{
		// 查询只使用之前拿到的句柄，不以查无此进程或 Machine 重启作为退出依据。
		if (!bind)
			return;
		const auto* cell = Components::getSingleton().findComponent(CELLAPP_TYPE, request.uid, request.cell);
		if (!cell || !cell->pIntAddr || cell->pIntAddr->ip != request.ip || cell->pIntAddr->port != request.port ||
			cell->pid != request.identity.pid ||
			(!isLoopbackAddress(request.ip) && !isMachineLocalAddress(networkInterface(), broadcastAddr_, request.ip)))
			return;
		auto watch = ProcessWatch::open(request.identity, g_serverConfig.cellRecoveryTerminate());
		if (!watch)
			return;
		request.ticket = newProcessTicket();
		if (!request.ticket)
			return;
		it = cellProcesses_.emplace(request.request,
			CellProcess{request, channel->addr(), std::move(watch), 0}).first;
		INFO_MSG(fmt::format("Machine::cellRecovery: monitoring CellApp process, cellapp={}, process={}, pid={}.\n",
			request.cell, request.process, request.identity.pid));
	}

	auto& cell = it->second;
	if (cell.requester != channel->addr() || !cell.binding.sameBinding(request) ||
		(request.ticket && cell.binding.ticket != request.ticket))
		return;

	cell.expires = timestamp() + 120 * stampsPerSecond();
	if (terminate && !cell.terminationRequested && !cell.watch->exited())
	{
		cell.terminationRequested = cell.watch->terminate();
		if (cell.terminationRequested)
			INFO_MSG(fmt::format("Machine::cellRecovery: termination requested, cellapp={}, process={}.\n",
				request.cell, request.process));
		else if (!cell.terminationAttempted)
			WARNING_MSG(fmt::format("Machine::cellRecovery: unable to terminate CellApp, cellapp={}, process={}.\n",
				request.cell, request.process));
		cell.terminationAttempted = true;
	}

	auto reply = cell.binding;
	reply.probe = request.probe;
	reply.command = cell.watch->exited() ? ProcessCommand::Exited : ProcessCommand::Watching;
	MemoryStream body;
	if (reply.write(body, key))
		ep_.sendto(body.data(), body.length(), cell.requester.port, cell.requester.ip);
}

//-------------------------------------------------------------------------------------
void Machine::onFindInterfaceAddr(Network::Channel* pChannel, int32 uid, std::string& username, COMPONENT_TYPE componentType, COMPONENT_ID componentID,
								  COMPONENT_TYPE findComponentType, uint32 finderAddr, uint16 finderRecvPort)
{
	KBEngine::COMPONENT_TYPE tfindComponentType = (KBEngine::COMPONENT_TYPE)findComponentType;
	KBEngine::COMPONENT_TYPE tComponentType = (KBEngine::COMPONENT_TYPE)componentType;

	// 如果不是guiconsole发出的, uid也不等于当前服务器的uid则不理会。
	if(tComponentType != CONSOLE_TYPE)
	{
		std::vector<int32>::iterator iter = std::find(localuids_.begin(), localuids_.end(), uid);
		if(iter == localuids_.end())
			return;
	}

	const uint64 handlerStart = timestamp();
	++discoveryRequestCount_;

	// 启动风暴会产生大量重复发现请求；逐请求 INFO 会放大 Machine 的串行日志 IO。
	// Startup bursts generate many duplicate discoveries; per-request INFO amplifies Machine's serialized log IO.
	DEBUG_MSG(fmt::format("Machine::onFindInterfaceAddr[{0}]: uid:{1}, username:{2}, "
			"componentType:{3}, componentID:{7}, find:{4}, finderaddr:{5}, finderRecvPort:{6}.\n",
		pChannel->c_str(), uid, username.c_str(), 
		COMPONENT_NAME_EX((COMPONENT_TYPE)componentType),
		COMPONENT_NAME_EX((COMPONENT_TYPE)findComponentType),
		inet_ntoa((struct in_addr&)finderAddr), ntohs(finderRecvPort),
		componentID));

	Network::EndPoint ep;
	ep.socket(SOCK_DGRAM);

	if (!ep.good())
	{
		ERROR_MSG("Machine::onFindInterfaceAddr: Failed to create socket.\n");
		return;
	}
	
	Components::COMPONENTS& components = Components::getSingleton().getComponents(tfindComponentType);
	Components::COMPONENTS::iterator iter = components.begin();

	bool found = false;
	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);

	for(; iter != components.end(); )
	{
		if(tComponentType != CONSOLE_TYPE)
		{
			if((*iter).uid != uid)
			{
				++iter;
				continue;
			}
		}

		const Components::ComponentInfos* pinfos = &(*iter);
		
		bool usable = checkComponentUsable(pinfos, false, false);

		if(usable)
		{
			if(canReturnLocalComponent(this->networkInterface(), broadcastAddr_, pinfos, finderAddr))
			{
				found = true;

				MachineInterface::onBroadcastInterfaceArgs25::staticAddToBundle((*pBundle), pinfos->uid, 
					pinfos->username, findComponentType, pinfos->cid, componentID, pinfos->globalOrderid, pinfos->groupOrderid, pinfos->gus,
					pinfos->pIntAddr->ip, pinfos->pIntAddr->port,
					pinfos->pExtAddr->ip, pinfos->pExtAddr->port, pinfos->externalAddressEx, pinfos->pid, pinfos->cpu, pinfos->mem, pinfos->usedmem, 
					(int8)pinfos->state, KBEngine::getProcessPID(), pinfos->extradata, pinfos->extradata1, pinfos->extradata2, pinfos->extradata3, 0, 0);
			}

			++iter;
		}
		else
		{
			WARNING_MSG(fmt::format("Machine::onFindInterfaceAddr: {}[{}] invalid, erase {}.\n",
				COMPONENT_NAME_EX(pinfos->componentType),
				pinfos->cid,
				COMPONENT_NAME_EX(pinfos->componentType)));

			removeComponentID(pinfos->componentType, pinfos->cid, uid);
			iter = components.erase(iter);
		}
	}

	if(!found)
	{
		++discoveryMissCount_;
		// 如果是控制台， 且uid不是一致的则无需返回找不到消息
		// 控制台可能广播到其他组去了
		if(tComponentType == CONSOLE_TYPE)
		{
			std::vector<int32>::iterator iter = std::find(localuids_.begin(), localuids_.end(), uid);
			if(iter == localuids_.end())
				return;
		}

		WARNING_MSG(fmt::format("Machine::onFindInterfaceAddr: {} not found {}.\n",
			COMPONENT_NAME_EX(tComponentType),
			COMPONENT_NAME_EX(tfindComponentType)));

		MachineInterface::onBroadcastInterfaceArgs25::staticAddToBundle((*pBundle), KBEngine::getUserUID(),
			"", UNKNOWN_COMPONENT_TYPE, 0, componentID, -1, -1, -1, 0, 0, 0, 0, "", 0, 0.f, 0.f, 0, 0, 0, 0, 0, 0, 0, 0, 0);
	}
	else
	{
		++discoveryHitCount_;
	}

	if(finderAddr != 0 && finderRecvPort != 0)
	{
		ep.sendto(pBundle, finderRecvPort, finderAddr);
		Network::Bundle::reclaimPoolObject(pBundle);
	}
	else
	{
		pChannel->send(pBundle);
	}

	++discoveryReplyCount_;
	const uint64 handlerMicros = static_cast<uint64>(
		static_cast<double>(timestamp() - handlerStart) * 1000000.0 / stampsPerSecondD());
	discoveryHandlerTotalMicros_ += handlerMicros;
	discoveryHandlerMaxMicros_ = std::max(discoveryHandlerMaxMicros_, handlerMicros);
}

//-------------------------------------------------------------------------------------
bool Machine::checkComponentUsable(const Components::ComponentInfos* info, bool getdatas, bool autoerase)
{
	bool ret = false;
	
	if(!getdatas)
		ret = Components::getSingleton().lookupLocalComponentRunning(info->pid) != NULL;
	else
		ret = Components::getSingleton().updateComponentInfos(info);

	// 如果已经不可用且允许自动擦除则擦除它
	if(!ret && autoerase)
		Components::getSingleton().delComponent(info->uid, info->componentType, info->cid);

	return ret;
}

//-------------------------------------------------------------------------------------
void Machine::onQueryMachines(Network::Channel* pChannel, int32 uid, std::string& username,
	uint16 finderRecvPort)
{
	INFO_MSG(fmt::format("Machine::onQueryMachines[{}]: uid:{}, username:{}, "
		"finderRecvPort:{}.\n",
		pChannel->c_str(), uid, username.c_str(),
		ntohs(finderRecvPort)));

	Network::EndPoint ep;
	ep.socket(SOCK_DGRAM);

	if (!ep.good())
	{
		ERROR_MSG("Machine::onQueryMachines: Failed to create socket.\n");
		return;
	}

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);

	uint64 cidex = 0;
	float cpu = SystemInfo::getSingleton().getCPUPer();
	uint64 totalmem = SystemInfo::getSingleton().getMemInfos().total;
	uint64 totalusedmem = SystemInfo::getSingleton().getMemInfos().used;

	MachineInterface::onBroadcastInterfaceArgs25::staticAddToBundle((*pBundle), getUserUID(), getUsername(),
		g_componentType, g_componentID, cidex, g_componentGlobalOrder, g_componentGroupOrder, g_genuuid_sections,
		networkInterface_.intaddr().ip, networkInterface_.intaddr().port,
		networkInterface_.extaddr().ip, networkInterface_.extaddr().port, "", getProcessPID(),
		cpu, float((totalusedmem * 1.0 / totalmem) * 100.0), (uint32)SystemInfo::getSingleton().getMemUsedByPID(), 0,
		getProcessPID(), totalmem, totalusedmem, uint64(SystemInfo::getSingleton().getCPUPerByPID() * 100), 0, 0, 0);

	if (finderRecvPort != 0)
	{
		ep.sendto(pBundle, finderRecvPort, pChannel->addr().ip);
		Network::Bundle::reclaimPoolObject(pBundle);
	}
	else
	{
		pChannel->send(pBundle);
	}
}

//-------------------------------------------------------------------------------------
void Machine::queryComponentID(Network::Channel* pChannel, COMPONENT_TYPE componentType, COMPONENT_ID componentID, 
	int32 uid, uint16 finderRecvPort, int macMD5, int32 pid)
{
	INFO_MSG(fmt::format("Machine::queryComponentID[{}]: component:{}({}) uid:{} finderRecvPort:{} macMD5:{} pid:{}.\n",
		pChannel->c_str(), COMPONENT_NAME_EX(componentType), componentID, uid, finderRecvPort, macMD5, pid));

	uint32 ip = pChannel->addr().ip;
	std::string data = std::to_string(ip) + std::to_string(pid) + std::to_string(finderRecvPort);
	std::string md5 = std::to_string(getMD5(data));
	std::string pidMD5 = std::to_string(pid) + "-" + md5;

	std::map<std::string, COMPONENT_ID>::iterator pidIter = pidMD5Map_.find(pidMD5);
	if (pidIter != pidMD5Map_.end())
	{
		WARNING_MSG(fmt::format("Machine::queryComponentID[{}]: component({}) process({}) has queried componentID({}).\n", 
			pChannel->c_str(), COMPONENT_NAME_EX(componentType), pid, pidIter->second));

		return;
	}

	if (isMachineLocalAddress(this->networkInterface(), broadcastAddr_, ip))
	{
		COMPONENT_ID cid1 = (COMPONENT_ID)uid * COMPONENT_ID_MULTIPLE;
		COMPONENT_ID cid2 = (COMPONENT_ID)macMD5 * 10000;
		COMPONENT_ID cid3 = (COMPONENT_ID)componentType * 100;

		COMPONENT_ID cid = cid1 + cid2 + cid3 + 1;

		std::map<int32, CID_MAP>::iterator iter = cidMap_.find(uid);
		if (iter == cidMap_.end())
		{
			ID_LOGS cidLog;
			cidLog.push_back(cid);

			CID_MAP cidMap;
			cidMap.insert(std::make_pair(componentType, cidLog));
			cidMap_.insert(std::make_pair(uid, cidMap));
		}
		else
		{
			CID_MAP cids = iter->second;
			CID_MAP::iterator iter1 = cids.find(componentType);

			if (iter1 == cids.end())
			{
				ID_LOGS cidLog;
				cidLog.push_back(cid);
				cids.insert(std::make_pair(componentType, cidLog));
			}
			else
			{
				ID_LOGS::iterator idIter;
				ID_LOGS cidLog = iter1->second;

				for (idIter = cidLog.begin(); idIter != cidLog.end();)
				{
					bool found = false;

					std::map<std::string, COMPONENT_ID>::iterator pidIter = pidMD5Map_.begin();
					for (; pidIter != pidMD5Map_.end(); pidIter++)
					{
						if (pidIter->second == *idIter)
						{
							std::vector<std::string> vec;
							strutil::kbe_split(pidIter->first, '-', vec);
							if (vec.size() == 2)
							{
								int32 oldPid = std::stoi(vec[0]);
								std::string oldMD5 = vec[1];
								SystemInfo::PROCESS_INFOS sysinfos = SystemInfo::getSingleton().getProcessInfo(oldPid);

								if (sysinfos.error || (pid == oldPid && oldMD5 != md5))
								{
									pidMD5Map_.erase(pidIter);
									idIter = cidLog.erase(idIter);
									found = true;
									break;
								}
							}
						}
					}

					if (!found)
						idIter++;
				}
				
				while((idIter = std::find(cidLog.begin(), cidLog.end(), cid)) != cidLog.end())
				{
					cid += 1;
				}

				cidLog.push_back(cid);
				cids[componentType] = cidLog;
			}

			cidMap_[uid] = cids;
		}

		Network::EndPoint ep;
		ep.socket(SOCK_DGRAM);

		Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
		MachineInterface::queryComponentIDArgs6::staticAddToBundle((*pBundle), componentType, cid, uid, finderRecvPort, macMD5, pid);
		ep.sendto(pBundle, finderRecvPort, ip);
		Network::Bundle::reclaimPoolObject(pBundle);

		pidMD5Map_.insert(std::make_pair(pidMD5, cid));

		INFO_MSG(fmt::format("Machine::queryComponentID[{}], set componentID success: component:{}({}) uid:{} pidMD5:{}.\n",
			pChannel->c_str(), COMPONENT_NAME_EX(componentType), cid, uid, pidMD5));
	}
	else
	{
		WARNING_MSG(fmt::format(
			"Machine::queryComponentID[{}]: reject non-local component request, machineInt={}, machineExt={}, broadcast={}. component:{}({}) uid:{} pid:{}.\n",
			pChannel->c_str(),
			this->networkInterface().intaddr().c_str(),
			this->networkInterface().extaddr().c_str(),
			inet_ntoa((struct in_addr&)broadcastAddr_),
			COMPONENT_NAME_EX(componentType),
			componentID,
			uid,
			pid));
	}
}

//-------------------------------------------------------------------------------------
void Machine::removeComponentID(COMPONENT_TYPE componentType, COMPONENT_ID componentID, int32 uid)
{
	INFO_MSG(fmt::format("Machine::removeComponentID: component={}({}), uid={} \n", 
		COMPONENT_NAME[componentType], componentID, uid));

	std::map<int32, CID_MAP>::iterator iter = cidMap_.find(uid);
	if (iter != cidMap_.end())
	{
		CID_MAP cids = iter->second;
		if (cids.size() > 0)
		{
			CID_MAP::iterator iter1 = cids.find(componentType);
			if (iter1 != cids.end())
			{
				ID_LOGS cidLogs = iter1->second;

				if (cidLogs.size() > 0)
				{
					ID_LOGS::iterator iter2 = cidLogs.begin();
					for (; iter2 != cidLogs.end(); )
					{
						if (*iter2 == componentID)
						{
							INFO_MSG(fmt::format("--> remove componentID({})\n", componentID));
							iter2 = cidLogs.erase(iter2);
							std::map<std::string, COMPONENT_ID>::iterator pidIter = pidMD5Map_.begin();
							for (; pidIter != pidMD5Map_.end(); pidIter++)
							{
								if (pidIter->second == componentID)
								{
									INFO_MSG(fmt::format("--> remove pidMD5({})\n", pidIter->first));
									pidMD5Map_.erase(pidIter);
									break;
								}
							}
							break;
						}
						else
						{
							iter2++;
						}
					}
				}

				cids[componentType] = cidLogs;
				
				if (cidLogs.size() == 0)
				{
					cids.erase(iter1);
				}
			}
		}
		
		if (cids.size() == 0)
		{
			cidMap_.erase(iter);
		}
		else
		{
			cidMap_[uid] = cids;
		}
	}
}

//-------------------------------------------------------------------------------------
void Machine::onQueryAllInterfaceInfos(Network::Channel* pChannel, int32 uid, std::string& username, 
	uint16 finderRecvPort)
{
	const TimeStamp now = timestamp();
	const TimeStamp duplicateWindow = 5 * stampsPerSecond();

	// 同一 UDP 广播可能经多个本机接口抵达；重复请求仍需回包，但不应再次同步探测所有组件。
	// The same UDP broadcast may arrive through multiple local interfaces; duplicates still receive replies but must not synchronously probe every component again.
	for (std::map<QueryRequestKey, TimeStamp>::iterator iter = recentQueryRequests_.begin();
		iter != recentQueryRequests_.end();)
	{
		if (now - iter->second > duplicateWindow)
			iter = recentQueryRequests_.erase(iter);
		else
			++iter;
	}

	const QueryRequestKey requestKey(pChannel->addr().ip, uid, finderRecvPort);
	const bool refreshComponentData = recentQueryRequests_.find(requestKey) == recentQueryRequests_.end();

	INFO_MSG(fmt::format("Machine::onQueryAllInterfaceInfos[{}]: uid:{}, username:{}, "
			"finderRecvPort:{}, refresh:{}.\n",
		pChannel->c_str(), uid, username.c_str(),
		ntohs(finderRecvPort), refreshComponentData));

	Network::EndPoint ep;
	ep.socket(SOCK_DGRAM);

	if (!ep.good())
	{
		ERROR_MSG("Machine::onQueryAllInterfaceInfos: Failed to create socket.\n");
		return;
	}

	{
		Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
		
		uint64 cidex = 0;
		float cpu = SystemInfo::getSingleton().getCPUPer();
		uint64 totalmem = SystemInfo::getSingleton().getMemInfos().total;
		uint64 totalusedmem = SystemInfo::getSingleton().getMemInfos().used;

		MachineInterface::onBroadcastInterfaceArgs25::staticAddToBundle((*pBundle), getUserUID(), getUsername(), 
			g_componentType, g_componentID, cidex, g_componentGlobalOrder, g_componentGroupOrder, g_genuuid_sections,
			networkInterface_.intaddr().ip, networkInterface_.intaddr().port,
			networkInterface_.extaddr().ip, networkInterface_.extaddr().port, "", getProcessPID(),
			cpu, float((totalusedmem * 1.0 / totalmem) * 100.0), (uint32)SystemInfo::getSingleton().getMemUsedByPID(), 0, 
			getProcessPID(), totalmem, totalusedmem, uint64(SystemInfo::getSingleton().getCPUPerByPID() * 100), 0, 0, 0);

		if(finderRecvPort != 0)
		{
			ep.sendto(pBundle, finderRecvPort, pChannel->addr().ip);
			Network::Bundle::reclaimPoolObject(pBundle);
		}
		else
		{
			pChannel->send(pBundle);
		}
	}

	// uid不等于当前服务器的uid则不理会。
	if (uid > 0)
	{
		std::vector<int32>::iterator iter = std::find(localuids_.begin(), localuids_.end(), uid);
		if (iter == localuids_.end())
			return;
	}

	int i = 0;

	while(ALL_SERVER_COMPONENT_TYPES[i] != UNKNOWN_COMPONENT_TYPE)
	{
		COMPONENT_TYPE findComponentType = ALL_SERVER_COMPONENT_TYPES[i++];
		Components::COMPONENTS& components = Components::getSingleton().getComponents(findComponentType);
		Components::COMPONENTS::iterator iter = components.begin();

		for(; iter != components.end(); )
		{
			if(uid > 0 && (*iter).uid != uid)
			{
				++iter;
				continue;
			}

			const Components::ComponentInfos* pinfos = &(*iter);
			
			bool islocal = canReturnLocalComponent(this->networkInterface(), broadcastAddr_, pinfos, pChannel->addr().ip);

			// 首个请求刷新进程和运行时数据；重复包使用刚完成的缓存，避免每个组件最多两次 300ms 同步等待。
			// The first request refreshes process and runtime data; duplicates use the just-completed cache to avoid up to two 300 ms synchronous waits per component.
			bool usable = refreshComponentData ? checkComponentUsable(pinfos, true, false) : true;

			if(usable)
			{
				if(islocal)
				{
					Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
					
					MachineInterface::onBroadcastInterfaceArgs25::staticAddToBundle((*pBundle), pinfos->uid, 
						pinfos->username, findComponentType, pinfos->cid, pinfos->cid, pinfos->globalOrderid, pinfos->groupOrderid, pinfos->gus,
						pinfos->pIntAddr->ip, pinfos->pIntAddr->port,
						pinfos->pExtAddr->ip, pinfos->pExtAddr->port, pinfos->externalAddressEx, pinfos->pid, 
						pinfos->cpu, pinfos->mem, pinfos->usedmem, 
						(int8)pinfos->state, KBEngine::getProcessPID(), pinfos->extradata, pinfos->extradata1, pinfos->extradata2, pinfos->extradata3, 0, 0);

					if(finderRecvPort != 0)
					{
						ep.sendto(pBundle, finderRecvPort, pChannel->addr().ip);
						Network::Bundle::reclaimPoolObject(pBundle);
					}
					else
					{
						pChannel->send(pBundle);
					}
				}

				++iter;
			}
			else
			{
				WARNING_MSG(fmt::format("Machine::onQueryAllInterfaceInfos: {}[{}] invalid, erase {}.\n",
					COMPONENT_NAME_EX(pinfos->componentType),
					pinfos->cid,
					COMPONENT_NAME_EX(pinfos->componentType)));

				removeComponentID(pinfos->componentType, pinfos->cid, uid);
				iter = components.erase(iter);

				if(islocal)
					SystemInfo::getSingleton().clear();
			}
		}
	}

	if (refreshComponentData)
		recentQueryRequests_[requestKey] = timestamp();
}

//-------------------------------------------------------------------------------------
bool Machine::findBroadcastInterface()
{

	std::map<u_int32_t, std::string> interfaces;
	Network::BundleBroadcast bhandler(networkInterface_, KBE_PORT_BROADCAST_DISCOVERY);

	if (!bhandler.epListen().getInterfaces(interfaces))
	{
		ERROR_MSG("Machine::findBroadcastInterface: Failed to discover network interfaces\n");
		return false;
	}

	uint8 data = 1;
	bhandler << data;
	if (!bhandler.broadcast(KBE_PORT_BROADCAST_DISCOVERY))
	{
		ERROR_MSG(fmt::format("Machine::findBroadcastInterface:Failed to send broadcast discovery message. error:{}\n",
			kbe_strerror()));
		return false;
	}
	
	sockaddr_in	sin;
	memset(&sin, 0, sizeof(sin));

	if(bhandler.receive(NULL, &sin))
	{
		INFO_MSG(fmt::format("Machine::findBroadcastInterface:Machine::findBroadcastInterface: Broadcast discovery receipt from {}.\n",
					inet_ntoa((struct in_addr&)sin.sin_addr.s_addr)));

		std::map< u_int32_t, std::string >::iterator iter;

		iter = interfaces.find( (u_int32_t &)sin.sin_addr.s_addr );
		if (iter != interfaces.end())
		{
			INFO_MSG(fmt::format("Machine::findBroadcastInterface: Confirmed {} ({}) as default broadcast route interface.\n",
				inet_ntoa((struct in_addr&)sin.sin_addr.s_addr),
				iter->second.c_str()));

			broadcastAddr_ = sin.sin_addr.s_addr;
			return true;
		}
	}

	// macOS may not loop a limited broadcast back to the sending process even
	// though the interface is healthy. The network layer has already resolved a
	// usable default interface, so use it only when the broadcast probe times out.
	// macOS 即使网卡正常也可能不把受限广播回送给发送进程。网络层此前已经解析出
	// 可用的默认接口，因此仅在广播探测超时时使用该结果，避免 Machine 随机启动失败。
	u_int32_t defaultAddress = 0;
	if (bhandler.epListen().getDefaultInterfaceAddress(defaultAddress) == 0)
	{
		std::map<u_int32_t, std::string>::const_iterator defaultIter = interfaces.find(defaultAddress);
		if (defaultIter != interfaces.end() && defaultAddress != Network::LOCALHOST)
		{
			INFO_MSG(fmt::format(
				"Machine::findBroadcastInterface: Broadcast probe timed out; using default interface {} ({}).\n",
				inet_ntoa((struct in_addr&)defaultAddress), defaultIter->second.c_str()));

			broadcastAddr_ = defaultAddress;
			return true;
		}
	}
	
	std::string sinterface = "\t[";
	std::map< u_int32_t, std::string >::iterator iter = interfaces.begin();
	for(; iter != interfaces.end(); ++iter)
	{
		sinterface += inet_ntoa((struct in_addr&)iter->first);
		sinterface += ", ";
	}

	sinterface += "]";

	ERROR_MSG(fmt::format("Machine::findBroadcastInterface: Broadcast discovery [{}] "
		"not a valid interface. available interfaces:{}\n",
		inet_ntoa((struct in_addr&)sin.sin_addr.s_addr), sinterface.c_str()));

	return false;
}

//-------------------------------------------------------------------------------------
bool Machine::initNetwork()
{
	epBroadcast_.socket(SOCK_DGRAM);
	ep_.socket(SOCK_DGRAM);
	epLocal_.socket(SOCK_DGRAM); 

	Network::Address address;
	address.ip = 0;
	address.port = 0;

	if (broadcastAddr_ == 0 && !this->findBroadcastInterface())
	{
		ERROR_MSG("Machine::initNetwork: Failed to determine default broadcast interface. "
				"Make sure that your broadcast route is set correctly. "
				"e.g. /sbin/ip route add broadcast 255.255.255.255 dev eth0, eth0 is internalInterface!\n" );

		return false;
	}

	if (!ep_.good() ||
		ep_.bind(htons(KBE_MACHINE_BROADCAST_SEND_PORT), broadcastAddr_) == -1)
	{
		ERROR_MSG(fmt::format("Machine::initNetwork: Failed to bind UDP-socket to '{}:{}'. {}.\n",
							inet_ntoa((struct in_addr &)broadcastAddr_),
							(KBE_MACHINE_BROADCAST_SEND_PORT),
							kbe_strerror()));

		return false;
	}

	address.ip = broadcastAddr_;
	address.port = htons(KBE_MACHINE_BROADCAST_SEND_PORT);
	ep_.setbroadcast( true );
	ep_.setnonblocking(true);
	ep_.addr(address);
	pEPPacketReceiver_ = new Network::UDPPacketReceiver(ep_, this->networkInterface());

	if(!this->dispatcher().registerReadFileDescriptor(ep_, pEPPacketReceiver_))
	{
		ERROR_MSG("Machine::initNetwork: registerReadFileDescriptor ep is failed!\n");
		return false;
	}
	
#if KBE_PLATFORM == PLATFORM_WIN32
	u_int32_t baddr = htonl(INADDR_ANY);
#elif defined(__APPLE__)
	// macOS/BSD 不允许 bind 广播地址（EADDRNOTAVAIL），改绑 INADDR_ANY；
	// 需 SO_REUSEADDR 才能与 ep_ 绑定的接口 IP 共用同一端口。
	// macOS/BSD refuse to bind a broadcast address (EADDRNOTAVAIL); bind INADDR_ANY
	// instead, with SO_REUSEADDR so the interface-IP bind on ep_ can share the port.
	u_int32_t baddr = htonl(INADDR_ANY);
#else
	u_int32_t baddr = Network::BROADCAST;
#endif

#if defined(__APPLE__)
	epBroadcast_.setreuseaddr(true);
#endif

	if (!epBroadcast_.good() ||
		epBroadcast_.bind(htons(KBE_MACHINE_BROADCAST_SEND_PORT), baddr) == -1)
	{
		ERROR_MSG(fmt::format("Machine::initNetwork: Failed to bind socket to '{}:{}'. {}.\n",
							inet_ntoa((struct in_addr &)baddr),
							(KBE_MACHINE_BROADCAST_SEND_PORT),
							kbe_strerror()));

#if KBE_PLATFORM != PLATFORM_WIN32
		return false;
#endif
	}
	else
	{
		address.ip = baddr;
		address.port = htons(KBE_MACHINE_BROADCAST_SEND_PORT);
		epBroadcast_.setnonblocking(true);
		epBroadcast_.addr(address);
		pEBPacketReceiver_ = new Network::UDPPacketReceiver(epBroadcast_, this->networkInterface());
	
		if(!this->dispatcher().registerReadFileDescriptor(epBroadcast_, pEBPacketReceiver_))
		{
			ERROR_MSG("Machine::initNetwork: registerReadFileDescriptor epBroadcast is failed!\n");
			return false;
		}

	}

#if defined(__APPLE__)
	epLocal_.setreuseaddr(true);
#endif

	if (!epLocal_.good() ||
		epLocal_.bind(htons(KBE_MACHINE_BROADCAST_SEND_PORT), Network::LOCALHOST) == -1)
	{
		ERROR_MSG(fmt::format("Machine::initNetwork: Failed to bind socket to (lo). {}.\n",
							kbe_strerror()));

		return false;
	}

	address.ip = Network::LOCALHOST;
	address.port = htons(KBE_MACHINE_BROADCAST_SEND_PORT);
	epLocal_.setnonblocking(true);
	epLocal_.addr(address);
	pEPLocalPacketReceiver_ = new Network::UDPPacketReceiver(epLocal_, this->networkInterface());

	if(!this->dispatcher().registerReadFileDescriptor(epLocal_, pEPLocalPacketReceiver_))
	{
		ERROR_MSG("Machine::initNetwork: registerReadFileDescriptor epLocal is failed!\n");
		return false;
	}

	INFO_MSG(fmt::format("Machine::initNetwork: bind broadcast successfully! addr:{}\n", ep_.addr().c_str()));
	return true;
}

//-------------------------------------------------------------------------------------
bool Machine::run()
{
	bool ret = true;

	while(!this->dispatcher().hasBreakProcessing())
	{
		threadPool_.onMainThreadTick();
		// IOCP/readiness pollers sleep until IO or the next timer and wake immediately
		// for discovery traffic. This preserves idle CPU without imposing 100 ms latency
		// on every startup request.
		// IOCP/readiness poller 会等待 IO 或下一个 Timer，并在发现请求到达时立即唤醒；
		// 既保持空闲低 CPU，也不再给每个启动请求附加 100ms 延迟。
		this->dispatcher().processOnce(true);
		networkInterface().processChannels(&MachineInterface::messageHandlers);
	};

	return ret;
}

//-------------------------------------------------------------------------------------
void Machine::handleTimeout(TimerHandle handle, void * arg)
{
	if (handle == cellProcessTimer_)
	{
		const auto now = timestamp();
		for (auto it = cellProcesses_.begin(); it != cellProcesses_.end();)
		{
			if (it->second.expires <= now)
				it = cellProcesses_.erase(it);
			else
				++it;
		}
		return;
	}
	ServerApp::handleTimeout(handle, arg);
}

//-------------------------------------------------------------------------------------
bool Machine::initializeBegin()
{
	const auto& key = g_serverConfig.cellRecoveryKey();
	if (!key.empty() && !CellRecovery::validProcessKey(key))
	{
		ERROR_MSG("Machine::initializeBegin: machine/cellRecoveryKey must be 64 hexadecimal characters.\n");
		return false;
	}
	if(!initNetwork())
		return false;

	return true;
}

//-------------------------------------------------------------------------------------
bool Machine::inInitialize()
{
	return true;
}

//-------------------------------------------------------------------------------------
bool Machine::initializeEnd()
{
	pActiveTimerHandle_->cancel(); // machine不需要与其他组件保持活动状态关系
	if (!g_serverConfig.cellRecoveryKey().empty())
		cellProcessTimer_ = dispatcher().addTimer(5000000, this);
	return true;
}

//-------------------------------------------------------------------------------------
bool Machine::initializeWatcher()
{
	WATCH_OBJECT("discovery/requests", discoveryRequestCount_);
	WATCH_OBJECT("discovery/hits", discoveryHitCount_);
	WATCH_OBJECT("discovery/misses", discoveryMissCount_);
	WATCH_OBJECT("discovery/replies", discoveryReplyCount_);
	WATCH_OBJECT("discovery/handlerTotalMicros", discoveryHandlerTotalMicros_);
	WATCH_OBJECT("discovery/handlerMaxMicros", discoveryHandlerMaxMicros_);
	return ServerApp::initializeWatcher();
}

//-------------------------------------------------------------------------------------
void Machine::finalise()
{
	cellProcessTimer_.cancel();
	cellProcesses_.clear();
	ServerApp::finalise();
}

//-------------------------------------------------------------------------------------
void Machine::startserver(Network::Channel* pChannel, KBEngine::MemoryStream& s)
{
	int32 uid = 0;
	COMPONENT_TYPE componentType;
	uint64 cid = 0;
	uint16 gus = 0;
	std::string KBE_ROOT, KBE_RES_PATH, KBE_BIN_PATH;

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	bool success = true;

	uint16 finderRecvPort = 0;

	s >> uid;
	s >> componentType;
	s >> cid;
	s >> gus;
	
	if(s.length() > 0)
	{
		s >> finderRecvPort;
	}

	if (s.length() > 0)
	{
		s >> KBE_ROOT;
		s >> KBE_RES_PATH;
		s >> KBE_BIN_PATH;
	}

	if (!validateManagementAdminToken(pChannel, s, "startserver"))
	{
		Network::Bundle::reclaimPoolObject(pBundle);
		sendLifecycleReply(pChannel, finderRecvPort, false, "startserver");
		return;
	}

	INFO_MSG(fmt::format("Machine::startserver: uid={}, [{}], addr={}, cid={}, gus={}, KBE_ROOT={}, KBE_RES_PATH={}, KBE_BIN_PATH={}\n", 
		uid, COMPONENT_NAME_EX(componentType), pChannel->c_str(), cid, gus, KBE_ROOT, KBE_RES_PATH, KBE_BIN_PATH));
	
	if(ComponentName2ComponentType(COMPONENT_NAME_EX(componentType)) == UNKNOWN_COMPONENT_TYPE)
		return;

#if KBE_PLATFORM == PLATFORM_WIN32
	if (startWindowsProcess(uid, componentType, cid, gus, KBE_ROOT, KBE_RES_PATH, KBE_BIN_PATH) <= 0)
	{
		success = false;
	}
#else
	if (startLinuxProcess(uid, componentType, cid, gus, KBE_ROOT, KBE_RES_PATH, KBE_BIN_PATH) <= 0)
	{
		success = false;
	}
#endif
	
	(*pBundle) << success;

	if(finderRecvPort != 0)
	{
		Network::EndPoint ep;
		ep.socket(SOCK_DGRAM);

		if (!ep.good())
		{
			ERROR_MSG("Machine::startserver: Failed to create socket.\n");
			return;
		}
	
		// finderRecvPort is already encoded in network byte order by the client.
		// Applying htons() again sends the acknowledgement to a different port on
		// little-endian hosts, making UDP lifecycle starts appear to time out.
		// finderRecvPort 已由客户端按网络字节序编码；再次 htons() 会在小端平台把
		// 回执发往错误端口，从而使 UDP 启动操作表现为超时。
		ep.sendto(pBundle, finderRecvPort, pChannel->addr().ip);
		Network::Bundle::reclaimPoolObject(pBundle);
	}
	else
	{
		pChannel->send(pBundle);
	}
}

//-------------------------------------------------------------------------------------
void Machine::stopserver(Network::Channel* pChannel, KBEngine::MemoryStream& s)
{
	int32 uid = 0;
	COMPONENT_TYPE componentType;
	COMPONENT_ID componentID;
	bool success = true;

	uint16 finderRecvPort = 0;

	s >> uid;
	s >> componentType;
	
	// 如果组件ID大于0则仅停止指定ID的组件
	s >> componentID;
	
	if(s.length() > 0)
	{
		s >> finderRecvPort;
	}

	if (!validateManagementAdminToken(pChannel, s, "stopserver"))
	{
		sendLifecycleReply(pChannel, finderRecvPort, false, "stopserver");
		return;
	}

	INFO_MSG(fmt::format("Machine::stopserver: request uid={}, componentType={}, componentID={},  addr={}\n", 
		uid,  COMPONENT_NAME_EX(componentType), componentID, pChannel->c_str()));

	if(ComponentName2ComponentType(COMPONENT_NAME_EX(componentType)) == UNKNOWN_COMPONENT_TYPE)
	{
		ERROR_MSG(fmt::format("Machine::stopserver: component({}) error!", 
			(int)ComponentName2ComponentType(COMPONENT_NAME_EX(componentType))));

		return;
	}

	Components::COMPONENTS& components = Components::getSingleton().getComponents(componentType);

	if(components.size() > 0)
	{
		Components::COMPONENTS::iterator iter = components.begin();

		for(; iter != components.end(); )
		{
			Components::ComponentInfos* cinfos = &(*iter);

			if(componentID > 0 && componentID != cinfos->cid)
			{
				iter++;
				continue;
			}

			if(cinfos->uid != uid)
			{
				iter++;
				continue;
			}

			if(componentType != cinfos->componentType)
			{
				iter++;
				continue;
			}

			if(((*iter).flags & COMPONENT_FLAG_SHUTTINGDOWN) > 0)
			{
				iter++;
				continue;
			}

			INFO_MSG(fmt::format("--> stop {}({}), addr={}\n", 
				(*iter).cid, COMPONENT_NAME[componentType], (cinfos->pIntAddr != NULL ? cinfos->pIntAddr->c_str() : "unknown")));

			bool usable = checkComponentUsable(&(*iter), false, false);
		
			if(!usable)
			{
				removeComponentID(componentType, (*iter).cid, uid);
				iter = components.erase(iter);
				continue;
			}

			Network::Bundle closebundle;
			if(componentType != BOTS_TYPE)
			{
				COMMON_NETWORK_MESSAGE(componentType, closebundle, reqCloseServer);
			}
			else
			{
				closebundle.newMessage(BotsInterface::reqCloseServer);
			}

			Network::EndPoint ep1;
			ep1.socket(SOCK_STREAM);

			if (!ep1.good())
			{
				ERROR_MSG("Machine::stopserver: Failed to create socket.\n");
				success = false;
				break;
			}
		
			if(ep1.connect((*iter).pIntAddr.get()->port, (*iter).pIntAddr.get()->ip) == -1)
			{
				ERROR_MSG(fmt::format("Machine::stopserver: connect server error({})!\n", kbe_strerror()));
				success = false;
				break;
			}

			ep1.setnonblocking(false);
			ep1.send(&closebundle);

			Network::TCPPacket recvpacket;
			recvpacket.resize(255);

			fd_set	fds;
			struct timeval tv;
			// macOS/BSD requires tv_usec to be smaller than 1000000; using
			// {0, 1000000} makes select() fail with EINVAL immediately and closes
			// this short-lived control socket before the target app can ACK.
			// macOS/BSD 要求 tv_usec 小于 1000000；{0, 1000000} 会让 select()
			// 立刻 EINVAL，短连接控制包还没等到目标 ACK 就被关闭。
			tv.tv_sec = 1;
			tv.tv_usec = 0;

			FD_ZERO( &fds );
			FD_SET(ep1, &fds);

#if KBE_PLATFORM == PLATFORM_WIN32
			int selgot = select(0, &fds, NULL, NULL, &tv);
#else
			int selgot = select(ep1 + 1, &fds, NULL, NULL, &tv);
#endif
			if(selgot == 0)
			{
				// 超时, 可能对方繁忙
				ERROR_MSG(fmt::format("--> stop {}({}), addr={}, timeout!\n", 
					(*iter).cid, COMPONENT_NAME[componentType], (cinfos->pIntAddr != NULL ? 
					cinfos->pIntAddr->c_str() : "unknown")));

				success = false;
				iter++;
				continue;
			}
			else if(selgot == -1)
			{
				WARNING_MSG(fmt::format("--> stop {}({}), addr={}, select failed: {}.\n",
					(*iter).cid, COMPONENT_NAME[componentType], (cinfos->pIntAddr != NULL ? 
					cinfos->pIntAddr->c_str() : "unknown"), kbe_strerror()));

				success = false;
				iter++;
				continue;
			}

			(*iter).flags |= COMPONENT_FLAG_SHUTTINGDOWN;

			int len = ep1.recv(recvpacket.data(), 1);
			if(len != 1)
			{
				ERROR_MSG(fmt::format("--> stop {}({}), addr={}, recv_len != 1!\n", 
					(*iter).cid, COMPONENT_NAME[componentType], (cinfos->pIntAddr != NULL ? 
					cinfos->pIntAddr->c_str() : "unknown")));

				success = false;
				break;
			}

			recvpacket >> success;
			if (success)
			{
				removeComponentID(componentType, (*iter).cid, uid);
			}
			
			iter++;
		}
	}
	else
	{
		INFO_MSG(fmt::format("Machine::stopserver: uid={}, {} size is 0, addr={}\n", 
			uid,  COMPONENT_NAME_EX(componentType), pChannel->c_str()));
	}

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	(*pBundle) << success;

	if(finderRecvPort != 0)
	{
		Network::EndPoint ep;
		ep.socket(SOCK_DGRAM);

		if (!ep.good())
		{
			ERROR_MSG("Machine::stopserver: Failed to create socket.\n");
			Network::Bundle::reclaimPoolObject(pBundle);
			return;
		}
	
		ep.sendto(pBundle, finderRecvPort, pChannel->addr().ip);
		Network::Bundle::reclaimPoolObject(pBundle);
	}
	else
	{
		pChannel->send(pBundle);
	}
}

//-------------------------------------------------------------------------------------		
void Machine::killserver(Network::Channel* pChannel, KBEngine::MemoryStream& s)
{
	int32 uid = 0;
	COMPONENT_TYPE componentType;
	COMPONENT_ID componentID;
	bool success = true;

	uint16 finderRecvPort = 0;

	s >> uid;
	s >> componentType;

	// 如果组件ID大于0则仅停止指定ID的组件
	s >> componentID;

	if (s.length() > 0)
	{
		s >> finderRecvPort;
	}

	if (!validateManagementAdminToken(pChannel, s, "killserver"))
	{
		sendLifecycleReply(pChannel, finderRecvPort, false, "killserver");
		return;
	}

	INFO_MSG(fmt::format("Machine::killserver: request uid={}, componentType={}, componentID={},  addr={}\n",
		uid, COMPONENT_NAME_EX(componentType), componentID, pChannel->c_str()));

	if (ComponentName2ComponentType(COMPONENT_NAME_EX(componentType)) == UNKNOWN_COMPONENT_TYPE)
	{
		ERROR_MSG(fmt::format("Machine::killserver: component({}) error!",
			(int)ComponentName2ComponentType(COMPONENT_NAME_EX(componentType))));

		return;
	}

	Components::COMPONENTS& components = Components::getSingleton().getComponents(componentType);

	if (components.size() > 0)
	{
		Components::COMPONENTS::iterator iter = components.begin();

		for (; iter != components.end();)
		{
			Components::ComponentInfos* cinfos = &(*iter);

			if (componentID > 0 && componentID != cinfos->cid)
			{
				iter++;
				continue;
			}

			if (cinfos->uid != uid)
			{
				iter++;
				continue;
			}

			if (componentType != cinfos->componentType)
			{
				iter++;
				continue;
			}

			INFO_MSG(fmt::format("--> kill {}({}), addr={}\n",
				(*iter).cid, COMPONENT_NAME[componentType], (cinfos->pIntAddr != NULL ? cinfos->pIntAddr->c_str() : "unknown")));

			int killtry = 0;
			bool killed = false;

			while (killtry++ < 10)
			{
				// 杀死进程
				std::string killcmd;

#if KBE_PLATFORM == PLATFORM_WIN32
				killcmd = fmt::format("taskkill /f /t /pid {}", cinfos->pid);
				
#else
				killcmd = fmt::format("kill -s 9 {}", cinfos->pid);
#endif

				if (-1 == system(killcmd.c_str()))
				{
					ERROR_MSG(fmt::format("Machine::killserver: system({}) error!",
						killcmd));
				}

				bool usable = checkComponentUsable(&(*iter), false, false);

				if (!usable)
				{
					removeComponentID(componentType, (*iter).cid, uid);
					iter = components.erase(iter);
					killed = true;
					break;
				}

				sleep(100);
			}

			if (killed)
				continue;

			success = false;
			break;
		}
	}
	else
	{
		INFO_MSG(fmt::format("Machine::killserver: uid={}, {} size is 0, addr={}\n",
			uid, COMPONENT_NAME_EX(componentType), pChannel->c_str()));
	}

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	(*pBundle) << success;

	if (finderRecvPort != 0)
	{
		Network::EndPoint ep;
		ep.socket(SOCK_DGRAM);

		if (!ep.good())
		{
			ERROR_MSG("Machine::killserver: Failed to create socket.\n");
			Network::Bundle::reclaimPoolObject(pBundle);
			return;
		}

		ep.sendto(pBundle, finderRecvPort, pChannel->addr().ip);
		Network::Bundle::reclaimPoolObject(pBundle);
	}
	else
	{
		pChannel->send(pBundle);
	}
}

//-------------------------------------------------------------------------------------
void Machine::setflags(Network::Channel* pChannel, KBEngine::MemoryStream& s)
{
	int32 uid = 0;
	COMPONENT_TYPE componentType = UNKNOWN_COMPONENT_TYPE;
	COMPONENT_ID componentID = 0;
	uint32 flags = APP_FLAGS_NONE;
	uint16 finderRecvPort = 0;

	s >> uid >> componentType >> componentID >> flags;
	if(s.length() > 0)
		s >> finderRecvPort;

	if (!validateManagementAdminToken(pChannel, s, "setflags"))
	{
		sendLifecycleReply(pChannel, finderRecvPort, false, "setflags");
		return;
	}

	const uint32 allowedFlags = APP_FLAGS_NOT_PARTCIPATING_LOAD_BALANCING;
	if((flags & ~allowedFlags) != 0 ||
		(componentType != BASEAPP_TYPE && componentType != CELLAPP_TYPE))
	{
		WARNING_MSG(fmt::format("Machine::setflags: reject componentType={}, flags=0x{:08x}, addr={}.\n",
			COMPONENT_NAME_EX(componentType), flags, pChannel->c_str()));
		sendLifecycleReply(pChannel, finderRecvPort, false, "setflags");
		return;
	}

	bool success = true;
	bool matched = false;
	Components::COMPONENTS& components = Components::getSingleton().getComponents(componentType);
	for(Components::COMPONENTS::iterator iter = components.begin(); iter != components.end(); ++iter)
	{
		Components::ComponentInfos& info = *iter;
		if(info.uid != uid || (componentID > 0 && info.cid != componentID))
			continue;

		matched = true;
		if(!checkComponentUsable(&info, false, false) || info.pIntAddr == NULL)
		{
			success = false;
			continue;
		}

		Network::Bundle request;
		ENTITTAPP_COMMON_NETWORK_MESSAGE(componentType, request, reqSetFlags);
		request << flags << ServerConfig::getSingleton().managementAdminToken();

		Network::EndPoint endpoint;
		endpoint.socket(SOCK_STREAM);
		if(!endpoint.good() || endpoint.connect(info.pIntAddr->port, info.pIntAddr->ip) == -1)
		{
			ERROR_MSG(fmt::format("Machine::setflags: connect {}({}) failed: {}.\n",
				COMPONENT_NAME_EX(componentType), info.cid, kbe_strerror()));
			success = false;
			continue;
		}

		endpoint.setnonblocking(false);
		endpoint.send(&request);

		Network::TCPPacket reply;
		reply.resize(16);
		fd_set fds;
		struct timeval timeout = { 1, 0 };
		FD_ZERO(&fds);
		FD_SET(endpoint, &fds);
#if KBE_PLATFORM == PLATFORM_WIN32
		int selected = select(0, &fds, NULL, NULL, &timeout);
#else
		int selected = select(endpoint + 1, &fds, NULL, NULL, &timeout);
#endif
		if(selected <= 0 || endpoint.recv(reply.data(), 1) != 1)
		{
			WARNING_MSG(fmt::format("Machine::setflags: {}({}) did not acknowledge.\n",
				COMPONENT_NAME_EX(componentType), info.cid));
			success = false;
			continue;
		}

		bool componentSuccess = false;
		reply >> componentSuccess;
		success = success && componentSuccess;
	}

	if(!matched)
		success = false;

	INFO_MSG(fmt::format("Machine::setflags: uid={}, componentType={}, componentID={}, flags=0x{:08x}, success={}.\n",
		uid, COMPONENT_NAME_EX(componentType), componentID, flags, success));
	sendLifecycleReply(pChannel, finderRecvPort, success, "setflags");
}

//-------------------------------------------------------------------------------------		
bool Machine::installSignals()
{
	ServerApp::installSignals();
	g_kbeSignalHandlers.addSignal(SIGCHLD, this);
	return true;
}

//-------------------------------------------------------------------------------------	
void Machine::onSignalled(int sigNum)
{
	if (sigNum == SIGCHLD)
	{
#if KBE_PLATFORM != PLATFORM_WIN32
		/* Wait for all dead processes.
		* We use a non-blocking call to be sure this signal handler will not
		* block if a child was cleaned up in another part of the program. */
		while (waitpid(-1, NULL, WNOHANG) > 0) {
		}
#endif
	}
	else
	{
		ServerApp::onSignalled(sigNum);
	}
}

//-------------------------------------------------------------------------------------
#if KBE_PLATFORM != PLATFORM_WIN32
pid_t Machine::startLinuxProcess(int32 uid, COMPONENT_TYPE componentType, uint64 cid, uint16 gus,
	std::string& KBE_ROOT, std::string& KBE_RES_PATH, std::string& KBE_BIN_PATH)
{
	const pid_t childpid = fork();
	if (childpid == 0)
	{
		if (setuid(uid) == -1)
		{
			ERROR_MSG(fmt::format("Machine::startLinuxProcess: Failed to setuid to {}, aborting exec for '{}'\n", 
				uid,  COMPONENT_NAME_EX(componentType)));

			exit(1);
		}

		if (KBE_ROOT == "")
		{
			KBE_ROOT = Resmgr::getSingleton().getEnv().root_path;
		}

		if (KBE_RES_PATH == "")
		{
			KBE_RES_PATH = Resmgr::getSingleton().getEnv().res_path;
		}

		if (KBE_BIN_PATH == "")
		{
			KBE_BIN_PATH = Resmgr::getSingleton().getEnv().bin_path;
		}

		std::string bin_path = KBE_BIN_PATH;
		
		setenv("KBE_ROOT", KBE_ROOT.c_str(), 1);
		setenv("KBE_RES_PATH", KBE_RES_PATH.c_str(), 1);
		setenv("KBE_BIN_PATH", bin_path.c_str(), 1);

		std::string cmdLine = bin_path + COMPONENT_NAME_EX(componentType);

		// 改变当前目录，以让出问题的时候core能在此处生成
		//chdir(bin_path.c_str());

		const char *argv[7];
		const char **pArgv = argv;
		std::string scid = fmt::format("--cid={}", cid);
		std::string sgus = fmt::format("--gus={}", gus);
		const std::string logToConsole = "--log-to-console";
		
		*pArgv++ = cmdLine.c_str();
		*pArgv++ = scid.c_str();
		*pArgv++ = sgus.c_str();
		if (DebugHelper::logToConsoleEnabled() && componentType != LOGGER_TYPE)
			*pArgv++ = logToConsole.c_str();
		*pArgv = NULL;

		// 关闭父类的socket
		ep_.close();
		epBroadcast_.close();
		epLocal_.close();

		INFO_MSG(fmt::format("Machine::startLinuxProcess: UID {} execing '{}', cid = {}, gus = {}\n", uid, cmdLine, cid, gus));

		DebugHelper::getSingleton().closeLogger();
		int result = execv(cmdLine.c_str(), (char * const *)argv);

		if (result == -1)
		{
			ERROR_MSG(fmt::format("Machine::startLinuxProcess: Failed to exec '{}'\n", cmdLine));
		}

		exit(1);
		return 0;
	}
	else
		return childpid;

	return 0;
}

#else

DWORD Machine::startWindowsProcess(int32 uid, COMPONENT_TYPE componentType, uint64 cid, uint16 gus,
	std::string& KBE_ROOT, std::string& KBE_RES_PATH, std::string& KBE_BIN_PATH)
{
	STARTUPINFO si;
	PROCESS_INFORMATION pi;

	std::string str = Resmgr::getSingleton().getEnv().bin_path;
	str += COMPONENT_NAME_EX(componentType);
	str += ".exe";

	// 用双引号把命令行括起来，以避免路径中存在空格，从而执行错误
	str = "\"" + str + "\"";

	// 増加参数
	str += fmt::format(" --cid={}", cid);
	str += fmt::format(" --gus={}", gus);
	if (DebugHelper::logToConsoleEnabled() && componentType != LOGGER_TYPE)
		str += " --log-to-console";

	wchar_t* szCmdline = KBEngine::strutil::char2wchar(str.c_str());

	// 使用machine当前的工作目录作为新进程的工作目录，
	// 为一些与相对目录的文件操作操作一致的工作目录（如日志）
	wchar_t currdir[1024];
	GetCurrentDirectory(_countof(currdir), currdir);

	ZeroMemory( &si, sizeof(si));
	si.cb = sizeof(si);
	ZeroMemory( &pi, sizeof(pi));

	if(!CreateProcess( NULL,   // No module name (use command line)
		szCmdline,      // Command line
		NULL,           // Process handle not inheritable
		NULL,           // Thread handle not inheritable
		FALSE,          // Set handle inheritance to FALSE
		CREATE_NEW_CONSOLE,    // No creation flags
		NULL,           // Use parent's environment block
		currdir,        // Use parent's starting directory
		&si,            // Pointer to STARTUPINFO structure
		&pi )           // Pointer to PROCESS_INFORMATION structure
		)
	{
		const DWORD error = GetLastError();
		free(szCmdline);
		ERROR_MSG(fmt::format("Machine::startWindowsProcess: CreateProcess failed ({}).\n", error));

		return 0;
	}

	free(szCmdline);

	return pi.dwProcessId;
}

#endif

}
