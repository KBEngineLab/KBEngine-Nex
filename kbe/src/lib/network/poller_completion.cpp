// Copyright 2008-2018 Yolo Technologies, Inc. All Rights Reserved. https://www.comblockengine.com

#include "poller_completion.h"

#if KBE_PLATFORM_UNIX_FAMILY
#include <sys/socket.h>
#include <unistd.h>
#endif
#if KBE_PLATFORM == PLATFORM_APPLE
#include <netinet/tcp.h>
#include <netinet/tcp_fsm.h>
#endif
#include <algorithm>
#include <utility>

namespace KBEngine {
namespace Network
{
namespace
{
const size_t COMPLETION_TCP_SEND_BACKLOG_BYTES = 1024 * 1024;
const size_t COMPLETION_UDP_SEND_BACKLOG_BYTES = 4 * 1024 * 1024;
const size_t COMPLETION_UDP_DESTINATION_BACKLOG_BYTES = 128 * 1024;
const size_t COMPLETION_TCP_RECV_BACKLOG_BYTES = 1024 * 1024;
const size_t COMPLETION_UDP_RECV_BACKLOG_BYTES = 4 * 1024 * 1024;
// accept 队列也必须有界。登录风暴下 listener 可能比 NetworkInterface 注册 Channel 更快，
// 如果无限缓存 accepted fd，就算数据队列受控，进程 fd/内存仍然会被连接对象拖爆。
const size_t COMPLETION_ACCEPT_BACKLOG_ITEMS = 1024;
const size_t COMPLETION_TCP_RECV_BACKLOG_ITEMS = 1024;
const size_t COMPLETION_UDP_RECV_BACKLOG_ITEMS = 4096;
// 恢复读事件的低水位比例。高水位停读、半水位恢复，避免在临界点频繁抖动。
const size_t COMPLETION_RECV_RESUME_RATIO = 2;
}

//-------------------------------------------------------------------------------------
CompletionPoller::SocketState::SocketState(KBESOCKET socketArg) :
	socket(socketArg),
	kind(SOCKET_KIND_UNKNOWN),
	associated(false),
	registeredRead(false),
	readBackpressured(false),
	readArmed(false),
	writeArmed(false),
	tcpReadTerminated(false),
	generation(0),
	pPendingReadContext(NULL),
	pendingReadContexts(),
	pPendingWriteContext(NULL),
	pendingTcpWriteBytes(0),
	lastTcpSendProgressTime(0),
	pendingTcpSends(),
	pendingUdpSends(),
	pendingUdpSendBytes(0),
	pendingUdpSendBudget(),
	pendingTcpReceiveBytes(0),
	pendingUdpReceiveBytes(0)
#if KBE_PLATFORM == PLATFORM_WIN32
	,
	acceptExFn(NULL)
#endif
{
}

//-------------------------------------------------------------------------------------
CompletionPoller::CompletionPoller() :
	EventPoller(),
	socketStates_(),
	acceptedSockets_(),
	tcpReceived_(),
	udpReceived_(),
	rearmQueue_(),
	rearmAttemptCount_(0),
	rearmRetryCount_(0),
	tcpSendOwnershipTransferCount_(0),
	tcpSendBatchCopyCount_(0),
	tcpSendBatchCopiedBytes_(0),
	tcpSendInlineCompletionCount_(0),
	tcpSendBacklogPeakBytes_(0),
	tcpSendBackpressureCount_(0),
	tcpSendOversizedRejectCount_(0),
	tcpPartialSendCount_(0),
	receiveOwnershipTransferCount_(0),
	receiveOwnershipTransferredBytes_(0),
	udpSendBacklogPeakBytes_(0),
	udpSendBackpressureCount_(0),
	completionProcessRounds_(0),
	completionProcessedCount_(0),
	completionLastBatchCount_(0),
	completionMaxBatchCount_(0),
	completionBudgetExhaustionCount_(0),
	completionConsecutiveBudgetExhaustions_(0),
	completionMaxConsecutiveBudgetExhaustions_(0),
	completionTimeBudgetExhaustionCount_(0)
{
}

//-------------------------------------------------------------------------------------
CompletionPoller::~CompletionPoller()
{
	for (auto& item : acceptedSockets_)
	{
		closeAcceptedSockets(item.second);
	}
}

//-------------------------------------------------------------------------------------
bool CompletionPoller::supportsCompletion() const
{
	// completion poller 对上层声明自己已经接管 accept/recv/send。
	return true;
}

//-------------------------------------------------------------------------------------
bool CompletionPoller::takeAcceptedSocket(KBESOCKET fd, KBESOCKET& acceptedSocket)
{
	// accept completion 由 poller 放入队列，listener 只负责消费。
	auto iter = acceptedSockets_.find(fd);
	if (iter == acceptedSockets_.end() || iter->second.empty())
	{
		return false;
	}

	acceptedSocket = iter->second.front();
	iter->second.pop_front();

	if (iter->second.empty())
	{
		acceptedSockets_.erase(iter);
	}

	// take 后可能已经没有注册、没有 outstanding IO、没有队列数据。
	// 这里主动 cleanup，避免只消费不注销的边界路径让 SocketState 长时间残留。
	cleanupStateIfUnused(fd);
	return true;
}

//-------------------------------------------------------------------------------------
bool CompletionPoller::takeTcpReceivedData(KBESOCKET fd, std::vector<char>& data, bool& disconnected, int& errorCode)
{
	// TCP completion 队列保持到达顺序，PacketReceiver 按旧解析逻辑消费。
	auto iter = tcpReceived_.find(fd);
	if (iter == tcpReceived_.end() || iter->second.empty())
	{
		return false;
	}

	TcpCompletionData& item = iter->second.front();
	auto stateIter = socketStates_.find(fd);
	if (stateIter != socketStates_.end())
	{
		// pendingTcpReceiveBytes 只统计真实 payload 字节。
		// 空的断开/错误 completion 不会改变 bytes，但仍会被 tcpReceivedItemCount 追踪。
		stateIter->second->pendingTcpReceiveBytes -= item.payload.size();
	}

	data.swap(item.payload);
	disconnected = item.disconnected;
	errorCode = item.errorCode;
	iter->second.pop_front();

	if (iter->second.empty())
	{
		tcpReceived_.erase(iter);
	}

	cleanupStateIfUnused(fd);
	return true;
}

//-------------------------------------------------------------------------------------
bool CompletionPoller::takeUdpReceivedData(KBESOCKET fd, std::vector<char>& data, Address& srcAddr, int& errorCode)
{
	// UDP completion 队列按 datagram 粒度保存来源地址和数据。
	auto iter = udpReceived_.find(fd);
	if (iter == udpReceived_.end() || iter->second.empty())
	{
		return false;
	}

	UdpCompletionData& item = iter->second.front();
	auto stateIter = socketStates_.find(fd);
	if (stateIter != socketStates_.end())
	{
		// UDP 按 datagram 入队，bytes 用于限制总体缓存，item 数用于限制小包风暴。
		stateIter->second->pendingUdpReceiveBytes -= item.payload.size();
	}

	data.swap(item.payload);
	srcAddr = item.srcAddr;
	errorCode = item.errorCode;
	iter->second.pop_front();

	if (iter->second.empty())
	{
		udpReceived_.erase(iter);
	}

	cleanupStateIfUnused(fd);
	return true;
}

//-------------------------------------------------------------------------------------
bool CompletionPoller::queueTcpSend(KBESOCKET fd, const void* data, int len, size_t maxPendingBytes)
{
	// 上层交来的 TCP 数据只入队，真正发送由具体 poller arm/write 完成。
	// The upper layer only queues TCP data here; the concrete poller performs the actual arm/write.
	if (len <= 0)
	{
		return true;
	}

	// 仅在首次建立状态时验证 socket，既能拦住注销后仍使用的已关闭 fd，又避免每个包调用 getsockopt。
	// Validate only when creating state so a closed fd reused after deregistration is rejected without a getsockopt call per packet.
	if (socketStates_.find(fd) == socketStates_.end())
	{
		SocketKind detectedKind = SOCKET_KIND_UNKNOWN;
		if (!tryDetermineSocketKind(static_cast<KBESOCKET>(fd), detectedKind))
		{
			return false;
		}

		if (detectedKind != SOCKET_KIND_TCP)
		{
#if KBE_PLATFORM == PLATFORM_WIN32
			WSASetLastError(WSAESOCKTNOSUPPORT);
#else
			errno = EPROTOTYPE;
#endif
			return false;
		}
	}

	SocketState& state = socketStateForFd(fd);
	if (state.kind == SOCKET_KIND_UNKNOWN)
	{
		state.kind = SOCKET_KIND_TCP;
	}

	const size_t backlogLimit = maxPendingBytes > 0 ? maxPendingBytes : COMPLETION_TCP_SEND_BACKLOG_BYTES;
	const CompletionTcpSendQueue::PushResult result = state.pendingTcpSends.pushResult(
		data, static_cast<size_t>(len), backlogLimit);
	if (result != CompletionTcpSendQueue::PUSH_ACCEPTED)
	{
		if (result == CompletionTcpSendQueue::PUSH_BACKPRESSURED)
		{
			++tcpSendBackpressureCount_;
		}
		else if (result == CompletionTcpSendQueue::PUSH_OVERSIZED)
		{
			++tcpSendOversizedRejectCount_;
		}
#if KBE_PLATFORM == PLATFORM_WIN32
		WSASetLastError(result == CompletionTcpSendQueue::PUSH_INVALID ? WSAEINVAL :
			(result == CompletionTcpSendQueue::PUSH_OVERSIZED ? WSAEMSGSIZE : WSAEWOULDBLOCK));
#else
		errno = result == CompletionTcpSendQueue::PUSH_INVALID ? EINVAL :
			(result == CompletionTcpSendQueue::PUSH_OVERSIZED ? EMSGSIZE : EAGAIN);
#endif
		return false;
	}

	tcpSendBacklogPeakBytes_ = std::max<uint64>(tcpSendBacklogPeakBytes_,
		static_cast<uint64>(state.pendingTcpSends.pendingBytes() + state.pendingTcpWriteBytes));

	return true;
}

//-------------------------------------------------------------------------------------
bool CompletionPoller::queueUdpSend(KBESOCKET fd, const void* data, int len, const Address& dstAddr)
{
	// UDP 数据同样入队，具体 poller 保证按队列顺序投递 sendto。
	if (len <= 0)
	{
		return true;
	}

	SocketState& state = socketStateForFd(fd);
	state.kind = SOCKET_KIND_UDP;

	PendingUdpSend pending;
	pending.data.assign(static_cast<const char*>(data), static_cast<const char*>(data) + len);
	memset(&pending.dstAddr, 0, sizeof(pending.dstAddr));
	pending.dstAddr.sin_family = AF_INET;
	pending.dstAddr.sin_addr.s_addr = dstAddr.ip;
	pending.dstAddr.sin_port = dstAddr.port;
	const uint64 destination = udpDestinationKey(pending.dstAddr);
	if (state.pendingUdpSendBytes + pending.data.size() > COMPLETION_UDP_SEND_BACKLOG_BYTES)
	{
		++udpSendBackpressureCount_;
#if KBE_PLATFORM == PLATFORM_WIN32
		WSASetLastError(WSAEWOULDBLOCK);
#else
		errno = EAGAIN;
#endif
		return false;
	}
	if (!state.pendingUdpSendBudget.tryReserve(destination, pending.data.size(), COMPLETION_UDP_DESTINATION_BACKLOG_BYTES))
	{
		++udpSendBackpressureCount_;
#if KBE_PLATFORM == PLATFORM_WIN32
		WSASetLastError(WSAEWOULDBLOCK);
#else
		errno = EAGAIN;
#endif
		return false;
	}
	state.pendingUdpSendBytes += pending.data.size();
	state.pendingUdpSends.push_back(std::move(pending));
	// 峰值在入队热路径只比较当前 socket，避免每个数据报扫描全部 fd；UDP listener 的 KCP Channel 本就共享该 socket。
	// Compare only the current socket on the enqueue hot path to avoid scanning every fd per datagram; listener KCP Channels already share that socket.
	udpSendBacklogPeakBytes_ = std::max<uint64>(udpSendBacklogPeakBytes_, static_cast<uint64>(state.pendingUdpSendBytes));
	return true;
}

//-------------------------------------------------------------------------------------
bool CompletionPoller::hasPendingSend(KBESOCKET fd) const
{
	// writeArmed 表示内核或 adapter 已经持有一次发送请求。
	auto iter = socketStates_.find(fd);
	if (iter == socketStates_.end())
	{
		return false;
	}

	const SocketState& state = *iter->second;
	return state.writeArmed || state.pPendingWriteContext != NULL || !state.pendingTcpSends.empty() ||
		state.pendingTcpSends.pendingBytes() > 0 || !state.pendingUdpSends.empty() || state.pendingUdpSendBytes > 0;
}

//-------------------------------------------------------------------------------------
uint64 CompletionPoller::tcpSendPendingBytes(KBESOCKET fd) const
{
	SocketStates::const_iterator iter = socketStates_.find(fd);
	if (iter == socketStates_.end())
		return 0;

	return static_cast<uint64>(iter->second->pendingTcpSends.pendingBytes() +
		iter->second->pendingTcpWriteBytes);
}

//-------------------------------------------------------------------------------------
uint64 CompletionPoller::tcpSendLastProgressTime(KBESOCKET fd) const
{
	SocketStates::const_iterator iter = socketStates_.find(fd);
	return iter != socketStates_.end() ? iter->second->lastTcpSendProgressTime : 0;
}

//-------------------------------------------------------------------------------------
uint32 CompletionPoller::pendingRearmCount() const
{
	return static_cast<uint32>(rearmQueue_.size());
}

//-------------------------------------------------------------------------------------
uint64 CompletionPoller::rearmAttemptCount() const
{
	return rearmAttemptCount_;
}

//-------------------------------------------------------------------------------------
uint64 CompletionPoller::rearmRetryCount() const
{
	return rearmRetryCount_;
}

//-------------------------------------------------------------------------------------
uint64 CompletionPoller::tcpSendOwnershipTransferCount() const { return tcpSendOwnershipTransferCount_; }
uint64 CompletionPoller::tcpSendBatchCopyCount() const { return tcpSendBatchCopyCount_; }
uint64 CompletionPoller::tcpSendBatchCopiedBytes() const { return tcpSendBatchCopiedBytes_; }
uint64 CompletionPoller::tcpSendInlineCompletionCount() const { return tcpSendInlineCompletionCount_; }
uint64 CompletionPoller::tcpSendBacklogBytes() const
{
	uint64 bytes = 0;
	for (SocketStates::const_iterator iter = socketStates_.begin(); iter != socketStates_.end(); ++iter)
	{
		bytes += static_cast<uint64>(iter->second->pendingTcpSends.pendingBytes() +
			iter->second->pendingTcpWriteBytes);
	}
	return bytes;
}
uint64 CompletionPoller::tcpSendBacklogPeakBytes() const { return tcpSendBacklogPeakBytes_; }
uint64 CompletionPoller::tcpSendBackpressureCount() const { return tcpSendBackpressureCount_; }
uint64 CompletionPoller::tcpSendOversizedRejectCount() const { return tcpSendOversizedRejectCount_; }
uint64 CompletionPoller::tcpPartialSendCount() const { return tcpPartialSendCount_; }
uint64 CompletionPoller::receiveOwnershipTransferCount() const { return receiveOwnershipTransferCount_; }
uint64 CompletionPoller::receiveOwnershipTransferredBytes() const { return receiveOwnershipTransferredBytes_; }
uint64 CompletionPoller::udpSendBacklogBytes() const
{
	uint64 bytes = 0;
	for (SocketStates::const_iterator iter = socketStates_.begin(); iter != socketStates_.end(); ++iter)
	{
		bytes += static_cast<uint64>(iter->second->pendingUdpSendBytes);
	}
	return bytes;
}
uint64 CompletionPoller::udpSendBacklogPeakBytes() const { return udpSendBacklogPeakBytes_; }
uint64 CompletionPoller::udpSendBackpressureCount() const { return udpSendBackpressureCount_; }
uint64 CompletionPoller::completionProcessRounds() const { return completionProcessRounds_; }
uint64 CompletionPoller::completionProcessedCount() const { return completionProcessedCount_; }
uint64 CompletionPoller::completionLastBatchCount() const { return completionLastBatchCount_; }
uint64 CompletionPoller::completionMaxBatchCount() const { return completionMaxBatchCount_; }
uint64 CompletionPoller::completionBudgetExhaustionCount() const { return completionBudgetExhaustionCount_; }
uint64 CompletionPoller::completionConsecutiveBudgetExhaustions() const { return completionConsecutiveBudgetExhaustions_; }
uint64 CompletionPoller::completionMaxConsecutiveBudgetExhaustions() const { return completionMaxConsecutiveBudgetExhaustions_; }
uint64 CompletionPoller::completionTimeBudgetExhaustionCount() const { return completionTimeBudgetExhaustionCount_; }

//-------------------------------------------------------------------------------------
void CompletionPoller::recordCompletionBatch(uint32 processedCount, bool countBudgetExhausted,
	bool timeBudgetExhausted)
{
	++completionProcessRounds_;
	completionProcessedCount_ += processedCount;
	completionLastBatchCount_ = processedCount;
	completionMaxBatchCount_ = std::max<uint64>(completionMaxBatchCount_, processedCount);
	if (timeBudgetExhausted)
		++completionTimeBudgetExhaustionCount_;
	if (countBudgetExhausted || timeBudgetExhausted)
	{
		++completionBudgetExhaustionCount_;
		++completionConsecutiveBudgetExhaustions_;
		completionMaxConsecutiveBudgetExhaustions_ = std::max(completionMaxConsecutiveBudgetExhaustions_,
			completionConsecutiveBudgetExhaustions_);
	}
	else
	{
		completionConsecutiveBudgetExhaustions_ = 0;
	}
}

//-------------------------------------------------------------------------------------
void CompletionPoller::requestRearm(KBESOCKET fd, uint8 flags)
{
	rearmQueue_.request(fd, flags);
}

//-------------------------------------------------------------------------------------
void CompletionPoller::cancelRearm(KBESOCKET fd, uint8 flags)
{
	rearmQueue_.cancel(fd, flags);
}

//-------------------------------------------------------------------------------------
bool CompletionPoller::takeRearmRequest(KBESOCKET& fd, uint8& flags)
{
	return rearmQueue_.take(fd, flags);
}

//-------------------------------------------------------------------------------------
size_t CompletionPoller::rearmBatchSize() const
{
	// 调用方只处理本轮开始时存在的请求；本轮失败重新入队后必须等下一轮，避免忙循环。
	// Process only requests present at the start of this round; failed submissions wait for the next round to prevent a busy loop.
	return rearmQueue_.size();
}

//-------------------------------------------------------------------------------------
void CompletionPoller::recordRearmAttempt(bool retryRequired)
{
	++rearmAttemptCount_;
	if (retryRequired)
	{
		++rearmRetryCount_;
	}
}

//-------------------------------------------------------------------------------------
CompletionPoller::SocketState& CompletionPoller::socketStateForFd(KBESOCKET fd)
{
	// fd 可能先由发送路径创建状态，也可能由读注册创建状态。
	auto iter = socketStates_.find(fd);
	if (iter == socketStates_.end())
	{
		SocketStatePtr state(new SocketState(fd));
		iter = socketStates_.insert(std::make_pair(fd, std::move(state))).first;
	}

	SocketState& state = *iter->second;
	state.socket = fd;
	return state;
}

//-------------------------------------------------------------------------------------
bool CompletionPoller::tryDetermineSocketKind(KBESOCKET socket, SocketKind& kind) const
{
	int socketType = 0;
#if KBE_PLATFORM == PLATFORM_WIN32
	int socketTypeLen = sizeof(socketType);
	if (getsockopt(socket, SOL_SOCKET, SO_TYPE, reinterpret_cast<char*>(&socketType), &socketTypeLen) != 0)
#else
	socklen_t socketTypeLen = sizeof(socketType);
	if (getsockopt(socket, SOL_SOCKET, SO_TYPE, &socketType, &socketTypeLen) != 0)
#endif
	{
		return false;
	}

	if (socketType == SOCK_DGRAM)
	{
		kind = SOCKET_KIND_UDP;
		return true;
	}

#if KBE_PLATFORM == PLATFORM_APPLE
	if (socketType != SOCK_STREAM)
		return false;

	// macOS 上 SO_ACCEPTCONN 可能返回 ENOPROTOOPT，改用 TCP 状态区分 accept 和 recv。
	// macOS can reject SO_ACCEPTCONN with ENOPROTOOPT. Use the TCP state to select accept or recv.
	tcp_connection_info info{};
	socklen_t infoLen = sizeof(info);
	if (getsockopt(socket, IPPROTO_TCP, TCP_CONNECTION_INFO, &info, &infoLen) == 0 && infoLen > 0)
	{
		kind = info.tcpi_state == TCPS_LISTEN ? SOCKET_KIND_LISTENER : SOCKET_KIND_TCP;
		return true;
	}

	// socketpair 等非 TCP 流没有 TCP 状态；只有确认已连接后才能安全地走 recv。
	// Non-TCP streams such as socket pairs have no TCP state. Only a confirmed peer makes recv safe.
	sockaddr_storage peer{};
	socklen_t peerLen = sizeof(peer);
	if (getpeername(socket, reinterpret_cast<sockaddr*>(&peer), &peerLen) != 0)
		return false;
#else
	int acceptConn = 0;
#if KBE_PLATFORM == PLATFORM_WIN32
	int acceptConnLen = sizeof(acceptConn);
	if (getsockopt(socket, SOL_SOCKET, SO_ACCEPTCONN, reinterpret_cast<char*>(&acceptConn), &acceptConnLen) == 0 && acceptConn != 0)
#else
	socklen_t acceptConnLen = sizeof(acceptConn);
	if (getsockopt(socket, SOL_SOCKET, SO_ACCEPTCONN, &acceptConn, &acceptConnLen) == 0 && acceptConn != 0)
#endif
	{
		kind = SOCKET_KIND_LISTENER;
		return true;
	}
#endif

	if (socketType == SOCK_STREAM)
	{
		kind = SOCKET_KIND_TCP;
		return true;
	}

	return false;
}

//-------------------------------------------------------------------------------------
bool CompletionPoller::pushAcceptedSocket(KBESOCKET fd, KBESOCKET acceptedSocket)
{
	// accept socket 必须等 listener 消费后才会被包装成 EndPoint。
	if (!canQueueAcceptedSocket(fd))
	{
		WARNING_MSG(fmt::format("CompletionPoller::pushAcceptedSocket: accept backlog full, fd={}, items={}, itemLimit={}\n",
			fd, acceptedSocketCount(fd), COMPLETION_ACCEPT_BACKLOG_ITEMS));
		// 这里已经从内核 accept 出来了；如果不能交给上层，就必须立即关闭，
		// 否则 accepted fd 会泄漏，而且客户端侧会误以为连接仍被服务端持有。
		closeSocket(acceptedSocket);
		return false;
	}

	acceptedSockets_[fd].push_back(acceptedSocket);
	return true;
}

//-------------------------------------------------------------------------------------
bool CompletionPoller::pushTcpReceivedData(KBESOCKET fd, std::vector<char>& data, bool disconnected, int errorCode)
{
	// data 用 swap 转移所有权，避免大包复制。
	SocketState& state = socketStateForFd(fd);
	const bool terminal = isTcpTerminalCompletion(data, disconnected, errorCode);
	if (terminal && state.tcpReadTerminated)
	{
		// 同一个 TCP fd 的 EOF/错误 completion 只需要交给上层一次。
		// 断连后某些后端可能因为迟到 completion、kqueue EOF 重复唤醒或旧逻辑重挂 recv，
		// 继续产生 0 字节 completion；这里直接吞掉重复终止事件，避免把 handoff 队列刷满。
		return false;
	}

	if (!canQueueTcpReceivedData(fd, data.size()))
	{
		if (!terminal)
		{
			// 普通 payload completion 仍然严格遵守队列上限，避免慢消费者把内存拖爆。
			WARNING_MSG(fmt::format("CompletionPoller::pushTcpReceivedData: recv backlog full, fd={}, bytes={}, items={}, byteLimit={}, itemLimit={}\n",
				fd, state.pendingTcpReceiveBytes, tcpReceivedItemCount(fd),
				COMPLETION_TCP_RECV_BACKLOG_BYTES, COMPLETION_TCP_RECV_BACKLOG_ITEMS));
			return false;
		}

		// 终止 completion 是 fd 生命周期的最后通知，不能因为 item 上限刚好满了而丢掉。
		// 它通常是 0 字节，只额外占一个队列 item；上面的 tcpReadTerminated 去重保证
		// 不会出现 1024 个 EOF/错误 completion 把队列刷满的情况。
	}

	state.pendingTcpReceiveBytes += data.size();
	if (terminal)
	{
		// 标记终止后，IOCP/io_uring 的自动补投递逻辑会停住；
		// kqueue 也会保持 read filter disabled。这个标记只随 fd 生命周期清理，
		// 不在 takeTcpReceivedData 时重置，避免上层取走 EOF 后又被重复 EOF 唤醒。
		state.tcpReadTerminated = true;
	}

	TcpCompletionData item;
	++receiveOwnershipTransferCount_;
	receiveOwnershipTransferredBytes_ += data.size();
	item.payload.swap(data);
	item.disconnected = disconnected;
	item.errorCode = errorCode;
	tcpReceived_[fd].push_back(std::move(item));
	return true;
}

void CompletionPoller::reportTcpSendError(KBESOCKET fd, int errorCode)
{
	auto* writer = findForWrite(fd);
	std::vector<char> empty;
	if (findForRead(fd) != NULL && pushTcpReceivedData(fd, empty, false, errorCode))
		triggerRead(fd);
	if (writer != NULL && findForWrite(fd) == writer)
		triggerWriteError(fd, errorCode);
}

//-------------------------------------------------------------------------------------
bool CompletionPoller::isTcpTerminalCompletion(const std::vector<char>& data, bool disconnected, int errorCode) const
{
	// TCP payload completion 即使 data 为空也不一定代表终止，所以显式看断开/错误标记。
	// 当前所有调用点都只会用 disconnected 或 errorCode 表达 EOF/错误；
	// 发送失败转读侧错误也会带 errorCode，应该走同一条关闭路径。
	(void)data;
	return disconnected || errorCode != 0;
}

//-------------------------------------------------------------------------------------
bool CompletionPoller::pushUdpReceivedData(KBESOCKET fd, std::vector<char>& data, const sockaddr_in& srcAddr, int errorCode)
{
	// UDP completion 保留源地址，避免上层再调用 recvfrom。
	SocketState& state = socketStateForFd(fd);
	if (!canQueueUdpReceivedData(fd, data.size()))
	{
		WARNING_MSG(fmt::format("CompletionPoller::pushUdpReceivedData: recv backlog full, fd={}, bytes={}, items={}, byteLimit={}, itemLimit={}\n",
			fd, state.pendingUdpReceiveBytes, udpReceivedItemCount(fd),
			COMPLETION_UDP_RECV_BACKLOG_BYTES, COMPLETION_UDP_RECV_BACKLOG_ITEMS));
		return false;
	}

	state.pendingUdpReceiveBytes += data.size();
	UdpCompletionData item;
	++receiveOwnershipTransferCount_;
	receiveOwnershipTransferredBytes_ += data.size();
	item.payload.swap(data);
	item.srcAddr.ip = srcAddr.sin_addr.s_addr;
	item.srcAddr.port = srcAddr.sin_port;
	item.errorCode = errorCode;
	udpReceived_[fd].push_back(std::move(item));
	return true;
}

//-------------------------------------------------------------------------------------
bool CompletionPoller::canQueueTcpReceivedData(KBESOCKET fd, size_t len) const
{
	// TCP 接收队列必须同时按 bytes 和 item 数有界：
	// 1) bytes 限制大包/流量 burst；
	// 2) item 限制零字节错误、断开事件和大量小包。
	// 这两个条件任意一个达到上限，都不能继续把 completion 搬进用户态队列。
	auto iter = socketStates_.find(fd);
	if (iter == socketStates_.end())
	{
		return len <= COMPLETION_TCP_RECV_BACKLOG_BYTES;
	}

	auto queueIter = tcpReceived_.find(fd);
	const size_t items = queueIter != tcpReceived_.end() ? queueIter->second.size() : 0;
	return items < COMPLETION_TCP_RECV_BACKLOG_ITEMS &&
		iter->second->pendingTcpReceiveBytes + len <= COMPLETION_TCP_RECV_BACKLOG_BYTES;
}

//-------------------------------------------------------------------------------------
bool CompletionPoller::canQueueUdpReceivedData(KBESOCKET fd, size_t len) const
{
	// UDP/KCP datagram 天然按包入队，小包数量可能比总 bytes 更早成为问题。
	// 因此和 TCP 一样使用 bytes + items 双上限。
	auto iter = socketStates_.find(fd);
	if (iter == socketStates_.end())
	{
		return len <= COMPLETION_UDP_RECV_BACKLOG_BYTES;
	}

	auto queueIter = udpReceived_.find(fd);
	const size_t items = queueIter != udpReceived_.end() ? queueIter->second.size() : 0;
	return items < COMPLETION_UDP_RECV_BACKLOG_ITEMS &&
		iter->second->pendingUdpReceiveBytes + len <= COMPLETION_UDP_RECV_BACKLOG_BYTES;
}

//-------------------------------------------------------------------------------------
void CompletionPoller::clearPendingSends(SocketState& state)
{
	// 发送队列和字节计数必须一起清理。
	// 之前多个后端各自写一遍 clear + 归零，未来一旦新增队列字段很容易漏改；
	// 这里集中处理，保证 TCP/UDP 两条发送路径的状态始终同步。
	state.pendingTcpSends.clear();
	state.pendingTcpWriteBytes = 0;
	state.pendingUdpSends.clear();
	state.pendingUdpSendBytes = 0;
	state.pendingUdpSendBudget.clear();
}

//-------------------------------------------------------------------------------------
bool CompletionPoller::popTcpSendBatch(SocketState& state, size_t maxBytes, CompletionTcpSendBuffer& batch, bool& copied)
{
	// 队列统一处理所有权转移、合批和 offset，三个后端不再各自复制或移动发送尾部。
	// The queue centralizes ownership transfer, batching, and offsets so the three backends no longer copy or shift send tails independently.
	if (!state.pendingTcpSends.popBatch(maxBytes, batch, copied))
	{
		return false;
	}

	if (copied)
	{
		++tcpSendBatchCopyCount_;
		tcpSendBatchCopiedBytes_ += batch.size();
	}
	else
	{
		++tcpSendOwnershipTransferCount_;
	}

	return true;
}

//-------------------------------------------------------------------------------------
bool CompletionPoller::pushTcpSendFront(SocketState& state, CompletionTcpSendBuffer& data, size_t consumedBytes)
{
	// 只推进 offset 并转移原 buffer，部分发送不会再分配和复制剩余尾部。
	// Advance only an offset and transfer the original buffer so partial sends no longer allocate and copy the remaining tail.
	return state.pendingTcpSends.restore(data, consumedBytes);
}

//-------------------------------------------------------------------------------------
uint64 CompletionPoller::udpDestinationKey(const sockaddr_in& address) const
{
	return (static_cast<uint64>(address.sin_addr.s_addr) << 16) | static_cast<uint64>(address.sin_port);
}

//-------------------------------------------------------------------------------------
void CompletionPoller::dequeueUdpSend(SocketState& state, PendingUdpSend& pending)
{
	KBE_ASSERT(!state.pendingUdpSends.empty());
	pending = std::move(state.pendingUdpSends.front());
	state.pendingUdpSends.pop_front();
	state.pendingUdpSendBytes -= pending.data.size();
	const uint64 destination = udpDestinationKey(pending.dstAddr);
	state.pendingUdpSendBudget.release(destination, pending.data.size());
}

//-------------------------------------------------------------------------------------
void CompletionPoller::restoreUdpSendFront(SocketState& state, PendingUdpSend&& pending)
{
	const uint64 destination = udpDestinationKey(pending.dstAddr);
	state.pendingUdpSendBytes += pending.data.size();
	state.pendingUdpSendBudget.restore(destination, pending.data.size());
	state.pendingUdpSends.push_front(std::move(pending));
}

//-------------------------------------------------------------------------------------
bool CompletionPoller::canQueueAcceptedSocket(KBESOCKET fd) const
{
	return acceptedSocketCount(fd) < COMPLETION_ACCEPT_BACKLOG_ITEMS;
}

//-------------------------------------------------------------------------------------
bool CompletionPoller::canArmTcpReceive(KBESOCKET fd) const
{
	// 只给 kqueue readiness adapter 使用。
	// IOCP/io_uring 不用这个水位判断阻止 recv/accept 投递，避免 completion 后端
	// 因用户态 handoff 队列短暂堆积而额外引入读延迟。
	return canQueueTcpReceivedData(fd, PACKET_MAX_SIZE_TCP);
}

//-------------------------------------------------------------------------------------
bool CompletionPoller::canArmUdpReceive(KBESOCKET fd) const
{
	return canQueueUdpReceivedData(fd, PACKET_MAX_SIZE_UDP);
}

//-------------------------------------------------------------------------------------
bool CompletionPoller::shouldResumeTcpReceive(KBESOCKET fd) const
{
	// kqueue 使用此低水位判断恢复 EVFILT_READ。
	// io_uring/IOCP 不需要显式 resume 标记，因为它们每轮都会在没有 outstanding read
	// 且队列重新有空间时自然重新投递。
	auto iter = socketStates_.find(fd);
	if (iter == socketStates_.end())
	{
		return true;
	}

	return tcpReceivedItemCount(fd) <= COMPLETION_TCP_RECV_BACKLOG_ITEMS / COMPLETION_RECV_RESUME_RATIO &&
		iter->second->pendingTcpReceiveBytes <= COMPLETION_TCP_RECV_BACKLOG_BYTES / COMPLETION_RECV_RESUME_RATIO;
}

//-------------------------------------------------------------------------------------
bool CompletionPoller::shouldResumeUdpReceive(KBESOCKET fd) const
{
	auto iter = socketStates_.find(fd);
	if (iter == socketStates_.end())
	{
		return true;
	}

	return udpReceivedItemCount(fd) <= COMPLETION_UDP_RECV_BACKLOG_ITEMS / COMPLETION_RECV_RESUME_RATIO &&
		iter->second->pendingUdpReceiveBytes <= COMPLETION_UDP_RECV_BACKLOG_BYTES / COMPLETION_RECV_RESUME_RATIO;
}

//-------------------------------------------------------------------------------------
void CompletionPoller::clearReceivedData(KBESOCKET fd)
{
	// 读侧注销或 fd 生命周期重置时，旧的接收 completion 不应继续被新 channel 消费。
	// 这里只清 recv/udp 队列，不清 acceptedSockets_：accepted socket 是 listener 生命周期的
	// 独立资源，cleanupStateIfUnused 会在 fd 状态真正不用时统一关闭。
	tcpReceived_.erase(fd);
	udpReceived_.erase(fd);

	auto iter = socketStates_.find(fd);
	if (iter != socketStates_.end())
	{
		iter->second->pendingTcpReceiveBytes = 0;
		iter->second->pendingUdpReceiveBytes = 0;
		iter->second->readBackpressured = false;
		iter->second->tcpReadTerminated = false;
	}
}

//-------------------------------------------------------------------------------------
size_t CompletionPoller::acceptedSocketCount(KBESOCKET fd) const
{
	auto iter = acceptedSockets_.find(fd);
	return iter != acceptedSockets_.end() ? iter->second.size() : 0;
}

//-------------------------------------------------------------------------------------
size_t CompletionPoller::tcpReceivedItemCount(KBESOCKET fd) const
{
	auto iter = tcpReceived_.find(fd);
	return iter != tcpReceived_.end() ? iter->second.size() : 0;
}

//-------------------------------------------------------------------------------------
size_t CompletionPoller::udpReceivedItemCount(KBESOCKET fd) const
{
	auto iter = udpReceived_.find(fd);
	return iter != udpReceived_.end() ? iter->second.size() : 0;
}

//-------------------------------------------------------------------------------------
void CompletionPoller::closeAcceptedSockets(AcceptedSockets& acceptedSockets)
{
	// 关闭还没被 listener 消费的连接，避免 poller 析构时泄漏 fd。
	while (!acceptedSockets.empty())
	{
		KBESOCKET acceptedSocket = acceptedSockets.front();
		acceptedSockets.pop_front();
		if (acceptedSocket != invalidSocket())
		{
			closeSocket(acceptedSocket);
		}
	}
}

//-------------------------------------------------------------------------------------
void CompletionPoller::closeSocket(KBESOCKET socket)
{
	// socket 关闭函数在 Windows 和 Unix 上不同，基类统一封装。
#if KBE_PLATFORM == PLATFORM_WIN32
	closesocket(socket);
#else
	::close(socket);
#endif
}

//-------------------------------------------------------------------------------------
KBESOCKET CompletionPoller::invalidSocket() const
{
	// 不同平台的无效 socket 值不同，清理队列时需要统一判断。
#if KBE_PLATFORM == PLATFORM_WIN32
	return INVALID_SOCKET;
#else
	return -1;
#endif
}

//-------------------------------------------------------------------------------------
void CompletionPoller::cleanupStateIfUnused(KBESOCKET fd)
{
	// 只有 fd 完全没有注册、pending IO、发送积压和接收队列时才移除状态。
	// 特别注意：不能只看 pendingTcpReceiveBytes/pendingUdpReceiveBytes，
	// 因为错误/断开 completion 可能是空 payload，但仍然需要被上层消费。
	auto iter = socketStates_.find(fd);
	if (iter == socketStates_.end())
	{
		return;
	}

	SocketState& state = *iter->second;
	if (state.registeredRead || state.readArmed || state.writeArmed ||
		state.pPendingReadContext != NULL || state.pPendingWriteContext != NULL ||
		!state.pendingReadContexts.empty() ||
		state.pendingTcpReceiveBytes > 0 || state.pendingUdpReceiveBytes > 0 ||
		tcpReceivedItemCount(fd) > 0 || udpReceivedItemCount(fd) > 0 ||
		!state.pendingTcpSends.empty() || state.pendingTcpSends.pendingBytes() > 0 ||
		!state.pendingUdpSends.empty() || state.pendingUdpSendBytes > 0 || this->findForWrite(fd) != NULL)
	{
		return;
	}

	auto acceptedIter = acceptedSockets_.find(fd);
	if (acceptedIter != acceptedSockets_.end())
	{
		closeAcceptedSockets(acceptedIter->second);
		acceptedSockets_.erase(acceptedIter);
	}

	cancelRearm(fd);
	socketStates_.erase(iter);
}

//-------------------------------------------------------------------------------------
bool CompletionPoller::hasPendingReadContext(KBESOCKET fd) const
{
	auto iter = socketStates_.find(fd);
	if (iter == socketStates_.end())
		return false;

	const SocketState& state = *iter->second;
	return state.pPendingReadContext != NULL || !state.pendingReadContexts.empty();
}

}
}
