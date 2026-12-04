// Copyright 2008-2018 Yolo Technologies, Inc. All Rights Reserved. https://www.comblockengine.com

#include "poller_epoll.h"

#ifdef HAS_EPOLL
#include "helper/profile.h"
#include <cmath>
#include <fcntl.h>
#include <sys/epoll.h>
#include <unistd.h>

namespace KBEngine {
namespace Network
{
namespace
{
constexpr int MAX_EVENTS = 16;
constexpr int SOCKET_IO_BUDGET = 16;
ProfileVal g_epollIdleProfile("Idle");

bool wouldBlock(int error)
{
	return error == EAGAIN || error == EWOULDBLOCK;
}
}

EpollPoller::EpollPoller() :
	epfd_(epoll_create1(EPOLL_CLOEXEC))
{
}

EpollPoller::~EpollPoller()
{
	if (epfd_ >= 0)
		close(epfd_);
}

bool EpollPoller::updateInterest(KBESOCKET fd, bool read, bool write, bool replace)
{
	const uint32 events = (read ? EPOLLIN | EPOLLRDHUP : 0) | (write ? EPOLLOUT : 0);
	auto current = interests_.find(fd);
	if (current == interests_.end() && events == 0)
		return true;
	if (current != interests_.end() && current->second.events == events && !replace)
		return true;

	const int op = events == 0 ? EPOLL_CTL_DEL :
		(current == interests_.end() ? EPOLL_CTL_ADD : EPOLL_CTL_MOD);
	// 回调可能注销并重新使用同一个 fd，旧的就绪事件不能交给新注册的 socket。
	const uint64 token = (static_cast<uint64>(++nextToken_) << 32) | static_cast<uint32>(fd);
	epoll_event event{};
	event.events = events;
	event.data.u64 = token;
	if (epoll_ctl(epfd_, op, fd, &event) < 0 &&
		!(op == EPOLL_CTL_DEL && (errno == ENOENT || errno == EBADF)))
	{
		const int error = errno;
		ERROR_MSG(fmt::format("EpollPoller: epoll_ctl failed, fd={}, op={}, error={}.\n", fd, op, error));
		errno = error;
		return false;
	}

	if (events == 0)
		interests_.erase(current);
	else
		interests_.insert_or_assign(fd, Interest{events, token});
	return true;
}

bool EpollPoller::isCurrent(KBESOCKET fd, uint64 token) const
{
	const auto current = interests_.find(fd);
	return current != interests_.end() && current->second.token == token;
}

bool EpollPoller::doRegisterForRead(KBESOCKET fd)
{
	SocketKind kind = SOCKET_KIND_UNKNOWN;
	if (!tryDetermineSocketKind(fd, kind))
		return false;
	if (kind == SOCKET_KIND_LISTENER)
	{
		// accept4 的 flags 只作用于新连接。监听 socket 也必须非阻塞才能安全批量 accept。
		const int flags = fcntl(fd, F_GETFL);
		if (flags < 0 || (!(flags & O_NONBLOCK) && fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0))
			return false;
	}
	auto& state = socketStateForFd(fd);
	if (!updateInterest(fd, true, state.writeArmed, true))
	{
		cleanupStateIfUnused(fd);
		return false;
	}

	clearReceivedData(fd);
	state.kind = kind;
	state.registeredRead = true;
	state.readArmed = true;
	state.readBackpressured = false;
	return true;
}

bool EpollPoller::doRegisterForWrite(KBESOCKET fd)
{
	// 写回调消费发送完成，实际有数据入队时才订阅 EPOLLOUT。
	(void)fd;
	return true;
}

bool EpollPoller::doDeregisterForRead(KBESOCKET fd, bool preserveWrites)
{
	const auto it = socketStates_.find(fd);
	if (it == socketStates_.end())
		return true;

	auto& state = *it->second;
	const bool removed = updateInterest(fd, false, preserveWrites && state.writeArmed);
	state.registeredRead = false;
	state.readArmed = false;
	state.readBackpressured = false;
	if (!preserveWrites)
	{
		state.writeArmed = false;
		clearPendingSends(state);
	}
	clearReceivedData(fd);
	cleanupStateIfUnused(fd);
	return removed;
}

bool EpollPoller::doDeregisterForWrite(KBESOCKET fd)
{
	const auto it = socketStates_.find(fd);
	if (it == socketStates_.end())
		return true;

	auto& state = *it->second;
	if (!updateInterest(fd, state.readArmed, false))
		return false;
	state.writeArmed = false;
	clearPendingSends(state);
	cleanupStateIfUnused(fd);
	return true;
}

bool EpollPoller::queueTcpSend(KBESOCKET fd, const void* data, int len, size_t maxPendingBytes)
{
	if (len <= 0)
		return true;
	auto& state = socketStateForFd(fd);
	if (state.kind == SOCKET_KIND_UNKNOWN && !tryDetermineSocketKind(fd, state.kind))
	{
		cleanupStateIfUnused(fd);
		return false;
	}
	if (state.kind != SOCKET_KIND_TCP)
	{
		errno = EPROTOTYPE;
		cleanupStateIfUnused(fd);
		return false;
	}
	if (!state.writeArmed && !updateInterest(fd, state.readArmed, true))
	{
		cleanupStateIfUnused(fd);
		return false;
	}
	if (!CompletionPoller::queueTcpSend(fd, data, len, maxPendingBytes))
	{
		const int error = errno;
		if (!state.writeArmed)
			doDeregisterForWrite(fd);
		errno = error;
		return false;
	}
	state.writeArmed = true;
	return true;
}

bool EpollPoller::queueUdpSend(KBESOCKET fd, const void* data, int len, const Address& dstAddr)
{
	if (len <= 0)
		return true;
	auto& state = socketStateForFd(fd);
	if (state.kind == SOCKET_KIND_UNKNOWN && !tryDetermineSocketKind(fd, state.kind))
	{
		cleanupStateIfUnused(fd);
		return false;
	}
	if (state.kind != SOCKET_KIND_UDP)
	{
		errno = EPROTOTYPE;
		cleanupStateIfUnused(fd);
		return false;
	}
	if (!state.writeArmed && !updateInterest(fd, state.readArmed, true))
	{
		cleanupStateIfUnused(fd);
		return false;
	}
	if (!CompletionPoller::queueUdpSend(fd, data, len, dstAddr))
	{
		const int error = errno;
		if (!state.writeArmed)
			doDeregisterForWrite(fd);
		errno = error;
		return false;
	}
	state.writeArmed = true;
	return true;
}

bool EpollPoller::takeAcceptedSocket(KBESOCKET fd, KBESOCKET& acceptedSocket)
{
	const bool taken = CompletionPoller::takeAcceptedSocket(fd, acceptedSocket);
	resumeRead(fd);
	return taken;
}

bool EpollPoller::takeTcpReceivedData(KBESOCKET fd, std::vector<char>& data, bool& disconnected, int& errorCode)
{
	const bool taken = CompletionPoller::takeTcpReceivedData(fd, data, disconnected, errorCode);
	resumeRead(fd);
	return taken;
}

bool EpollPoller::takeUdpReceivedData(KBESOCKET fd, std::vector<char>& data, Address& srcAddr, int& errorCode)
{
	const bool taken = CompletionPoller::takeUdpReceivedData(fd, data, srcAddr, errorCode);
	resumeRead(fd);
	return taken;
}

void EpollPoller::resumeRead(KBESOCKET fd)
{
	const auto it = socketStates_.find(fd);
	if (it == socketStates_.end())
		return;

	auto& state = *it->second;
	if (!state.registeredRead || !state.readBackpressured || state.tcpReadTerminated)
		return;

	const bool ready = state.kind == SOCKET_KIND_TCP ? shouldResumeTcpReceive(fd) :
		(state.kind == SOCKET_KIND_UDP ? shouldResumeUdpReceive(fd) : canQueueAcceptedSocket(fd));
	if (ready && updateInterest(fd, true, state.writeArmed))
	{
		state.readArmed = true;
		state.readBackpressured = false;
	}
}

bool EpollPoller::canRead(KBESOCKET fd, const SocketState& state) const
{
	switch (state.kind)
	{
	case SOCKET_KIND_LISTENER: return canQueueAcceptedSocket(fd);
	case SOCKET_KIND_TCP: return canArmTcpReceive(fd);
	case SOCKET_KIND_UDP: return canArmUdpReceive(fd);
	default: return false;
	}
}

void EpollPoller::drainRead(KBESOCKET fd, SocketState& state, uint32 events, uint64 token)
{
	for (int i = 0; i < SOCKET_IO_BUDGET; ++i)
	{
		if (!canRead(fd, state))
		{
			if (updateInterest(fd, false, state.writeArmed))
			{
				state.readArmed = false;
				state.readBackpressured = true;
			}
			break;
		}

		if (state.kind == SOCKET_KIND_LISTENER)
		{
			const int accepted = accept4(fd, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
			if (accepted >= 0)
			{
				if (pushAcceptedSocket(fd, accepted))
				{
					triggerRead(fd);
					if (!isCurrent(fd, token))
						return;
				}
				continue;
			}
			if (errno == EINTR || errno == ECONNABORTED)
				continue;
			if (!wouldBlock(errno))
				WARNING_MSG(fmt::format("EpollPoller: accept failed, fd={}, error={}.\n", fd, errno));
			break;
		}

		const bool tcp = state.kind == SOCKET_KIND_TCP;
		std::vector<char> data(tcp ? PACKET_MAX_SIZE_TCP : PACKET_MAX_SIZE_UDP);
		sockaddr_in source{};
		socklen_t sourceSize = sizeof(source);
		const ssize_t size = tcp ? recv(fd, data.data(), data.size(), MSG_DONTWAIT) :
			recvfrom(fd, data.data(), data.size(), MSG_DONTWAIT, reinterpret_cast<sockaddr*>(&source), &sourceSize);
		if (size > 0 || (!tcp && size == 0))
		{
			data.resize(static_cast<size_t>(size));
			const bool queued = tcp ? pushTcpReceivedData(fd, data, false, 0) :
				pushUdpReceivedData(fd, data, source, 0);
			// PacketReceiver 每次通知只取一条完成记录。批量读取也要逐条通知，
			// 否则最后一批数据可能留在队列里，等不到下一次读事件。
			if (queued)
			{
				triggerRead(fd);
				if (!isCurrent(fd, token))
					return;
			}
			continue;
		}
		int error = size == 0 ? 0 : errno;
		if (error == EINTR)
			continue;
		if (wouldBlock(error))
		{
			if ((events & EPOLLERR) == 0)
				break;
			socklen_t length = sizeof(error);
			if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &length) < 0)
				error = errno;
			if (error == 0)
				break;
		}

		if (tcp)
		{
			// HUP 可能和最后一批数据同时到达，先读完数据，再交付 EOF。
			if (updateInterest(fd, false, state.writeArmed))
				state.readArmed = false;
			data.clear();
			if (pushTcpReceivedData(fd, data, size == 0, error))
				triggerRead(fd);
		}
		else
			WARNING_MSG(fmt::format("EpollPoller: recvfrom failed, fd={}, error={}.\n", fd, error));
		break;
	}
}

void EpollPoller::flushSends(KBESOCKET fd, SocketState& state)
{
	const bool tcp = state.kind == SOCKET_KIND_TCP;
	int error = 0;
	for (int i = 0; i < SOCKET_IO_BUDGET; ++i)
	{
		if (tcp)
		{
			if (state.pendingTcpSends.empty())
				break;
			checkTraffic();
			const size_t size = state.pendingTcpSends.frontSize();
			const ssize_t sent = send(fd, state.pendingTcpSends.frontData(), size, MSG_DONTWAIT | MSG_NOSIGNAL);
			if (sent > 0)
			{
				state.pendingTcpSends.consumeFront(static_cast<size_t>(sent));
				state.lastTcpSendProgressTime = timestamp();
				recordWriteProgress(fd, static_cast<size_t>(sent));
				if (static_cast<size_t>(sent) < size)
					++tcpPartialSendCount_;
				continue;
			}
			error = sent == 0 ? EPIPE : errno;
			if (error == EINTR)
				continue;
			if (wouldBlock(error))
				return;
			clearPendingSends(state);
			break;
		}

		if (state.pendingUdpSends.empty())
			break;
		const auto& packet = state.pendingUdpSends.front();
		const ssize_t sent = sendto(fd, packet.data.data(), packet.data.size(), MSG_DONTWAIT | MSG_NOSIGNAL,
			reinterpret_cast<const sockaddr*>(&packet.dstAddr), sizeof(packet.dstAddr));
		if (sent < 0)
		{
			const int udpError = errno;
			if (udpError == EINTR)
				continue;
			if (wouldBlock(udpError))
				return;
			WARNING_MSG(fmt::format("EpollPoller: sendto failed, fd={}, error={}.\n", fd, udpError));
		}
		PendingUdpSend completed;
		dequeueUdpSend(state, completed);
	}

	if (!state.pendingTcpSends.empty() || !state.pendingUdpSends.empty())
		return;

	const bool reportError = error != 0 && state.registeredRead && !state.tcpReadTerminated;
	if (updateInterest(fd, state.readArmed && !reportError, false))
	{
		state.writeArmed = false;
		if (reportError)
			state.readArmed = false;
	}
	if (error != 0)
		reportTcpSendError(fd, error);
	else
	{
		cleanupStateIfUnused(fd);
		triggerWrite(fd);
	}
}

int EpollPoller::processPendingEvents(double maxWait)
{
	epoll_event events[MAX_EVENTS];
	g_epollIdleProfile.start();
	KBEConcurrency::onStartMainThreadIdling();
	const int count = epoll_wait(epfd_, events, MAX_EVENTS, static_cast<int>(std::ceil(maxWait * 1000)));
	const int error = errno;
	KBEConcurrency::onEndMainThreadIdling();
	g_epollIdleProfile.stop();
	spareTime_ += g_epollIdleProfile.lastTime_;

	if (count < 0)
	{
		if (error != EINTR)
			WARNING_MSG(fmt::format("EpollPoller: epoll_wait failed, error={}.\n", error));
		return 0;
	}

	for (int i = 0; i < count; ++i)
	{
		const uint64 token = events[i].data.u64;
		const auto fd = static_cast<KBESOCKET>(static_cast<uint32>(token));
		auto current = socketStates_.find(fd);
		if (!isCurrent(fd, token) || current == socketStates_.end())
			continue;
		const uint32 flags = events[i].events;
		const bool readTerminal = current->second->kind == SOCKET_KIND_TCP && current->second->readArmed &&
			(flags & (EPOLLHUP | EPOLLERR));
		const bool readyToWrite = !readTerminal && current->second->writeArmed &&
			(flags & (EPOLLOUT | EPOLLHUP | EPOLLERR));
		if (current->second->readArmed && (flags & (EPOLLIN | EPOLLRDHUP | EPOLLHUP | EPOLLERR)))
			drainRead(fd, *current->second, flags, token);
		if (readyToWrite && isCurrent(fd, token))
		{
			current = socketStates_.find(fd);
			if (current != socketStates_.end() && current->second->writeArmed)
				flushSends(fd, *current->second);
		}
	}
	return count;
}
}
}
#endif
