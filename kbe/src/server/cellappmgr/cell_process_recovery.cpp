#include "cellappmgr.h"
#include "../baseapp/baseapp_interface.h"
#include "../cellapp/cellapp_interface.h"
#include "../machine/machine_interface.h"
#include "network/event_poller.h"

#include <algorithm>

namespace KBEngine
{
namespace
{
using namespace CellRecovery;

bool isLocalCell(const Network::Channel& channel, const Network::Address& address)
{
	u_int32_t local = 0;
	return channel.pEndPoint() && channel.pEndPoint()->getlocaladdress(nullptr, &local) == 0 &&
		local && local == channel.addr().ip && local == address.ip;
}

void sendProcessProbe(Network::EndPoint& socket, uint32 machine, const ProcessMessage& request)
{
	MemoryStream body;
	if (!request.write(body, ServerConfig::getSingleton().cellRecoveryKey()))
		return;
	Network::Bundle bundle(nullptr, Network::PROTOCOL_UDP);
	bundle.newMessage(MachineInterface::checkCellProcess);
	bundle.append(&body);
	bundle.finiMessage();
	auto* packet = bundle.packets().front();
	// 发送失败留到下次查询，不能在组件 Tick 中等待套接字可写。
	socket.sendto(packet->data(), packet->length(), htons(KBE_MACHINE_BROADCAST_SEND_PORT), machine);
}
}

class Cellappmgr::CellProcessReceiver : public Network::InputNotificationHandler
{
public:
	explicit CellProcessReceiver(Cellappmgr& manager) : manager_(manager) {}

	int handleInputNotification(KBESOCKET fd) override
	{
		auto& poller = *manager_.dispatcher().pPoller();
		for (int i = 0; i < 32; ++i)
		{
			Network::Address source;
			MemoryStream stream;
			if (poller.supportsCompletion())
			{
				std::vector<char> data;
				int error = 0;
				if (!poller.takeUdpReceivedData(fd, data, source, error))
					break;
				if (error || data.size() != ProcessMessage::WIRE_BYTES)
					continue;
				stream.append(data.data(), data.size());
			}
			else
			{
				char data[ProcessMessage::WIRE_BYTES + 1];
				u_int32_t ip = 0;
				const int length = manager_.cellProcessSocket_.recvfrom(data, sizeof(data), &source.port, &ip);
				if (length < 0)
					break;
				if (length != ProcessMessage::WIRE_BYTES)
					continue;
				source.ip = ip;
				stream.append(data, static_cast<size_t>(length));
			}
			manager_.onMachineCellProcess(source, stream);
		}
		return 0;
	}

private:
	Cellappmgr& manager_;
};

bool Cellappmgr::startCellProcessChecks()
{
	auto& config = ServerConfig::getSingleton();
	const auto& key = config.cellRecoveryKey();
	if (!spacePartitioningEnabled() || key.empty())
		return true;
	if (!validProcessKey(key))
	{
		ERROR_MSG("Cellappmgr::startCellProcessChecks: machine/cellRecoveryKey must be 64 hexadecimal characters.\n");
		return false;
	}

	for (const auto& host : config.getKBMachine().machine_addresses)
	{
		u_int32_t ip = 0;
		if (Network::Address::string2ip(host.c_str(), ip) == 0 && ip &&
			std::find(recoveryMachines_.begin(), recoveryMachines_.end(), ip) == recoveryMachines_.end())
			recoveryMachines_.push_back(ip);
	}
	if (recoveryMachines_.empty())
	{
		ERROR_MSG("Cellappmgr::startCellProcessChecks: remote recovery requires machine/addresses.\n");
		return false;
	}

	cellProcessSocket_.socket(SOCK_DGRAM);
	if (!cellProcessSocket_.good() || cellProcessSocket_.bind(0, networkInterface().intaddr().ip) != 0 ||
		cellProcessSocket_.setnonblocking(true) != 0)
	{
		ERROR_MSG("Cellappmgr::startCellProcessChecks: cannot open UDP socket.\n");
		return false;
	}
	const auto local = cellProcessSocket_.getLocalAddress();
	if (!local.port)
		return false;
	cellProcessSocket_.addr(local);
	auto receiver = std::make_unique<CellProcessReceiver>(*this);
	if (!dispatcher().registerReadFileDescriptor(cellProcessSocket_, receiver.get()))
	{
		ERROR_MSG("Cellappmgr::startCellProcessChecks: cannot register the UDP socket.\n");
		return false;
	}
	cellProcessReceiver_ = std::move(receiver);
	return true;
}

void Cellappmgr::stopCellProcessChecks()
{
	if (cellProcessReceiver_)
		dispatcher().deregisterReadFileDescriptor(cellProcessSocket_);
	cellProcessReceiver_.reset();
	cellProcessSocket_.close();
}

bool Cellappmgr::watchPartitionCell(Network::Channel& channel, const Components::ComponentInfos& source,
	const ProcessIdentity& identity, uint64 process)
{
	if (source.pChannel != &channel || channel.protocoltype() != Network::PROTOCOL_TCP ||
		!source.pIntAddr || !process || revokedCellApps_.count({source.cid, process}) ||
		(identity.pid && source.pid && source.pid != identity.pid))
		return false;
	if (const auto current = partitionCellProcesses_.find(source.cid); current != partitionCellProcesses_.end())
		return current->second.session == channel.sessionEpoch() && current->second.process == process;

	PartitionCellProcess cell;
	cell.session = channel.sessionEpoch();
	cell.process = process;
	cell.firstRequestUntil = leaseTime() + 30000;
	cell.address = *source.pIntAddr;
	if (identity.pid && identity.started && isLocalCell(channel, cell.address))
		cell.watch = ProcessWatch::open(identity);
	if (cell.watch)
	{
		INFO_MSG(fmt::format("Cellappmgr::cellRecovery: monitoring CellApp process, cellapp={}, session={}, pid={}.\n",
			source.cid, cell.session, identity.pid));
	}
	else if (identity.pid && identity.started && cellProcessReceiver_)
	{
		cell.remote.uid = source.uid;
		cell.remote.cell = source.cid;
		cell.remote.process = process;
		cell.remote.request = newProcessTicket();
		cell.remote.identity = identity;
		cell.remote.ip = cell.address.ip;
		cell.remote.port = cell.address.port;
		cell.warnAt = timestamp() + 10 * stampsPerSecond();
	}

	probeCellProcess(cell, true, timestamp());
	disconnectedCellProcesses_.erase({source.cid, process});
	partitionCellProcesses_.emplace(source.cid, std::move(cell));
	return true;
}

bool Cellappmgr::hasCellRunLease(COMPONENT_ID cid, const Network::Channel* channel) const
{
	const auto cell = partitionCellProcesses_.find(cid);
	return channel && cell != partitionCellProcesses_.end() &&
		cell->second.session == channel->sessionEpoch() &&
		(!spacePartitioningEnabled() || cell->second.lease.active(leaseTime()));
}

void Cellappmgr::reqCellRunLease(Network::Channel* channel, uint64 process, uint64 request, uint8 acknowledged)
{
	if (!spacePartitioningEnabled() || !channel || channel->isExternal() || channel->condemn() || acknowledged > 1)
		return;
	const auto cid = channel->componentID();
	const auto* source = Components::getSingleton().findComponent(CELLAPP_TYPE, cid);
	const auto cell = partitionCellProcesses_.find(cid);
	const auto now = leaseTime();
	if (!source || source->pChannel != channel || cell == partitionCellProcesses_.end() ||
		cell->second.session != channel->sessionEpoch() || cell->second.process != process ||
		now < firstCellGrantAt_ ||
		(!cell->second.lease.granted() && now >= cell->second.firstRequestUntil) ||
		!cell->second.lease.renew(request, now, acknowledged != 0))
		return;

	auto* bundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	bundle->newMessage(CellappInterface::onCellRunLease);
	(*bundle) << process << request;
	channel->send(bundle);
}

void Cellappmgr::checkCellRunLeases()
{
	if (!spacePartitioningEnabled() || partitionCellProcesses_.empty())
		return;
	const auto now = leaseTime();
	for (const auto& [cid, cell] : partitionCellProcesses_)
	{
		if (cell.lease.granted() ? cell.lease.active(now) : now < cell.firstRequestUntil)
			continue;
		auto* channel = Components::getSingleton().findComponentChannel(CELLAPP_TYPE, cid);
		if (channel && channel->sessionEpoch() == cell.session && !channel->condemn())
			channel->condemn("CellApp run lease renewal timed out");
	}
}

void Cellappmgr::sendCellRunRevoked(Network::Channel& channel, COMPONENT_TYPE type, COMPONENT_ID cid, uint64 process)
{
	auto* bundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	bundle->newMessage(type == BASEAPP_TYPE ?
		static_cast<const Network::MessageHandler&>(BaseappInterface::onCellRunRevoked) :
		static_cast<const Network::MessageHandler&>(CellappInterface::onCellRunRevoked));
	(*bundle) << cid << process;
	channel.send(bundle);
}

void Cellappmgr::revokeCellRunLease(COMPONENT_ID cid, uint64 process)
{
	if (!process || !revokedCellApps_.emplace(cid, process).second)
		return;
	INFO_MSG(fmt::format("Cellappmgr::cellRecovery: run lease revoked, cellapp={}, process={}.\n", cid, process));
	auto& components = Components::getSingleton();
	for (auto type : {BASEAPP_TYPE, CELLAPP_TYPE})
		for (const auto& peer : components.getComponents(type))
			if (peer.cid != cid && peer.pChannel && !peer.pChannel->isDestroyed() && !peer.pChannel->condemn())
				sendCellRunRevoked(*peer.pChannel, type, cid, process);
}

void Cellappmgr::probeCellProcess(PartitionCellProcess& cell, bool connected, uint64 now, bool terminate)
{
	if (!cell.remote.request || cell.remoteExited)
		return;
	if (cell.warnAt && now >= cell.warnAt)
	{
		if (!connected || !cell.remote.ticket)
			WARNING_MSG(fmt::format("Cellappmgr::cellRecovery: no process {} confirmation, cellapp={}, process={}.\n",
				connected ? "watch" : "exit", cell.remote.cell, cell.process));
		cell.warnAt = 0;
	}
	if (now < cell.nextProbe)
		return;

	cell.remote.probe = newProcessTicket();
	if (!cell.remote.probe)
		return;
	auto request = cell.remote;
	if (connected)
	{
		request.command = ProcessCommand::Watch;
		request.ticket = 0;
		cell.nextProbe = now + 5 * stampsPerSecond();
	}
	else
	{
		request.command = terminate && request.ticket ? ProcessCommand::Terminate : ProcessCommand::Check;
		cell.nextProbe = now + (uint64(1) << cell.retries) * stampsPerSecond();
		if (cell.retries < 3)
			++cell.retries;
	}

	if (cell.machine)
		sendProcessProbe(cellProcessSocket_, cell.machine, request);
	else
		for (const auto machine : recoveryMachines_)
			sendProcessProbe(cellProcessSocket_, machine, request);
}

bool Cellappmgr::cellProcessExited(PartitionCellProcess& cell, uint64 now, bool terminate)
{
	if (cell.watch)
		return cell.watch->exited();
	probeCellProcess(cell, false, now, terminate);
	return cell.remoteExited;
}

void Cellappmgr::onMachineCellProcess(const Network::Address& source, MemoryStream& stream)
{
	ProcessMessage reply;
	if (source.port != htons(KBE_MACHINE_BROADCAST_SEND_PORT) ||
		std::find(recoveryMachines_.begin(), recoveryMachines_.end(), source.ip) == recoveryMachines_.end() ||
		!reply.read(stream, ServerConfig::getSingleton().cellRecoveryKey()) || !reply.ticket ||
		(reply.command != ProcessCommand::Watching && reply.command != ProcessCommand::Exited))
		return;

	PartitionCellProcess* cell = nullptr;
	bool connected = false;
	const auto live = partitionCellProcesses_.find(reply.cell);
	const auto lost = lostPartitionCells_.find(reply.cell);
	if (live != partitionCellProcesses_.end() && live->second.remote.sameBinding(reply))
	{
		cell = &live->second;
		connected = true;
	}
	else if (lost != lostPartitionCells_.end() && !lost->second.exited && lost->second.remote.sameBinding(reply))
		cell = &lost->second;
	else if (const auto other = disconnectedCellProcesses_.find({reply.cell, reply.process});
		other != disconnectedCellProcesses_.end() && other->second.remote.sameBinding(reply))
		cell = &other->second;
	if (!cell || cell->remoteExited || cell->remote.probe != reply.probe ||
		(cell->machine && cell->machine != source.ip) ||
		(!connected && cell->remote.ticket && cell->remote.ticket != reply.ticket))
		return;

	if (reply.command == ProcessCommand::Exited && connected)
		return;
	if (!cell->remote.ticket)
		INFO_MSG(fmt::format("Cellappmgr::cellRecovery: Machine is monitoring CellApp, cellapp={}, process={}, machine={}.\n",
			reply.cell, reply.process, source.c_str()));
	cell->machine = source.ip;
	cell->remote.ticket = reply.ticket;
	cell->remoteExited = reply.command == ProcessCommand::Exited;
}
}
