// Copyright 2008-2018 Yolo Technologies, Inc. All Rights Reserved. https://www.comblockengine.com

#ifndef KBE_IOCP_POLLER_H
#define KBE_IOCP_POLLER_H

#include "poller_completion.h"
#include "completion_context_pool.h"
#include "completion_udp_receive_depth.h"

#if KBE_PLATFORM == PLATFORM_WIN32

#include "network/address.h"

namespace KBEngine {
namespace Network
{

class IocpPoller : public CompletionPoller
{
public:
	// 创建 IOCP 完成端口并初始化共享 completion 状态。
	IocpPoller();

	// 取消 outstanding IO 并释放 IOCP 相关资源。
	~IocpPoller() override;

	// 等待并处理一批 IOCP completion。
	int processPendingEvents(double maxWait) override;

	// IOCP 入队后在下一 dispatcher 轮次投递，同轮小包可合并为一次 WSASend。
	// Submit on the next dispatcher round so small writes produced in one callback can share a WSASend.
	bool queueTcpSend(KBESOCKET fd, const void* data, int len, size_t maxPendingBytes = 0) override;

	// IOCP 入队后立即尝试投递 WSASendTo，避免 UDP/KCP 发送只滞留在队列里。
	bool queueUdpSend(KBESOCKET fd, const void* data, int len, const Address& dstAddr) override;
	uint64 contextAllocationCount() const override;
	uint64 contextReuseCount() const override;
	uint64 contextOutstandingCount() const override;
	uint64 contextCachedCount() const override;
	uint64 contextPeakOutstandingCount() const override;
	uint64 contextOutstandingBytes() const override;
	uint64 contextCachedBytes() const override;
	uint64 completionDequeueCallCount() const override;
	uint64 completionDequeuedCount() const override;
	uint64 completionMaxDequeuedBatchCount() const override;
	uint64 completionPendingLocalCount() const override;
	uint64 tcpSendSubmissionCount() const override;
	uint64 tcpSendSubmittedBytes() const override;
	uint64 tcpSendMaxSubmissionBytes() const override;

protected:
	// 将 fd 绑定到 IOCP 并投递读侧 completion。
	bool doRegisterForRead(KBESOCKET fd) override;

	// 写侧注册只保存 handler，真实发送由发送队列驱动。
	bool doRegisterForWrite(KBESOCKET fd) override;

	// 注销读侧并取消 outstanding read/accept 操作。
	bool doDeregisterForRead(KBESOCKET fd, bool preserveWrites) override;

	// 注销写侧并取消 outstanding send 操作。
	bool doDeregisterForWrite(KBESOCKET fd) override;

private:
	enum Operation
	{
		// IOCP 本身只返回 OVERLAPPED 完成事件，这里用 operation 标记
		// 本次完成到底属于 accept/recv/send 的哪条路径，避免再回到
		// select/readiness 模型里二次判断 socket 是否可读可写。
		OP_ACCEPT = 0,
		OP_TCP_RECV,
		OP_UDP_RECV,
		OP_TCP_SEND,
		OP_UDP_SEND
	};

	struct IocpContext
	{
		IocpContext();
		void reset(KBESOCKET fdArg, KBESOCKET socketArg, SocketKind kindArg, Operation operationArg, uint64 generationArg);
		size_t retainedBytes() const;

		// 每一次异步调用都拥有独立的 OVERLAPPED 和数据缓冲。
		// 完成回调回来前，buffer 必须一直有效，所以不能使用栈内存。
		OVERLAPPED overlapped;
		KBESOCKET fd;
		KBESOCKET socket;
		SocketKind kind;
		Operation operation;
		// generation 用来识别“旧 socket 的迟到完成事件”。
		// fd 在 Windows 上可能被复用，如果 channel 已经销毁又创建了新连接，
		// 旧 completion 不能误投递到新连接上。
		uint64 generation;
		WSABUF buffer;
		DWORD flags;
		int submissionError = 0;
		std::vector<char> data;
		CompletionTcpSendBuffer tcpSendData;
		KBESOCKET acceptSocket;
		char acceptBuffer[(sizeof(sockaddr_in) + 16) * 2];
		sockaddr_in udpAddr;
		int udpAddrLen;
	};

	// 确保 fd 已关联到 IOCP completion port。
	bool ensureAssociated(SocketState& state, KBESOCKET fd);
	// 根据 socket 类型投递 accept/recv/recvfrom。
	bool ensureReadArmed(KBESOCKET fd, SocketState& state);
	// 只重试此前投递失败或尚未就绪的 fd，避免每轮扫描完整 socketStates_。
	// Retry only descriptors whose submission failed or was deferred, avoiding a full socketStates_ scan each round.
	void processRearmRequests();
	// 投递一次 TCP WSARecv。
	bool armTcpRead(KBESOCKET fd, SocketState& state);
	// 投递一次 UDP WSARecvFrom。
	bool armUdpRead(KBESOCKET fd, SocketState& state);
	// 补足当前 UDP socket 的有界并发接收深度。
	bool ensureUdpReadsArmed(KBESOCKET fd, SocketState& state);
	uint32 udpReceiveDepth(const SocketState& state) const;
	bool isReadArmComplete(const SocketState& state) const;
	// 投递一次 TCP WSASend。
	bool armTcpSend(KBESOCKET fd, SocketState& state);
	// 在业务回调仍运行时仅收割当前 socket 已成功的 send completion，保持单 outstanding 和字节顺序。
	// Harvest only a successful send completion for the current socket while business code is still running, preserving one outstanding request and byte order.
	bool progressTcpSend(KBESOCKET fd, SocketState& state);
	// 投递一次 UDP WSASendTo。
	bool armUdpSend(KBESOCKET fd, SocketState& state);
	// 投递一次 AcceptEx。
	bool armAccept(KBESOCKET fd, SocketState& state);
	// 加载 listener socket 对应的 AcceptEx 函数指针。
	bool loadAcceptEx(SocketState& state);
	// 登记已经由 Windows 接管、必定会返回 completion 的上下文。
	// Track contexts owned by Windows that must eventually return through the completion port.
	void trackContext(IocpContext& context);
	// 清理一次完成上下文持有的 pending 指针。
	void cleanupContext(IocpContext& context);
	// 从 outstanding 表移除并释放一个已经完成的上下文。
	// Remove and release a context only after its completion has been dequeued.
	void releaseContext(IocpContext& context);
	IocpContext* acquireContext(KBESOCKET fd, KBESOCKET socket, SocketKind kind, Operation operation, uint64 generation);
	void recycleContext(IocpContext* context);
	// 析构前取消并排空所有 outstanding IO，防止内核访问已释放的 OVERLAPPED。
	// Cancel and drain all outstanding IO before destruction so the kernel cannot access freed OVERLAPPED memory.
	void cancelAndDrainContexts();
	// 从内核一次批量取出 completion；用户态队列保留预算用尽后的尾项。
	// Dequeue a bounded batch from the kernel and retain the tail when the processing budget yields.
	struct PendingCompletion
	{
		ULONG_PTR completionKey;
		LPOVERLAPPED overlapped;
		DWORD bytesTransferred;
		bool success;
		DWORD errorCode;
	};
	DWORD dequeueCompletions(DWORD timeoutMs);
	void releasePendingCompletions();
	// 处理一个 IOCP 返回的 OVERLAPPED 完成结果。
	void handleCompletion(ULONG_PTR completionKey, LPOVERLAPPED overlapped, DWORD bytesTransferred, bool success, DWORD errorCode);

	typedef std::map<LPOVERLAPPED, IocpContext*> OutstandingContexts;
	OutstandingContexts outstandingContexts_;
	CompletionContextPool<IocpContext> contextPool_;
	HANDLE completionPort_;
	uint64 lastCompletionBudgetWarningTime_;
	std::deque<PendingCompletion> pendingCompletions_;
	// Keep TCP send completions visible while receive callbacks consume the tick budget.
	// 接收回调耗尽本轮预算时，TCP 发送完成仍保持可调度。
	std::deque<PendingCompletion> pendingTcpSendCompletions_;
	uint32 consecutiveTcpSendCompletionCount_;
	uint64 completionDequeueCallCount_;
	uint64 completionDequeuedCount_;
	uint64 completionMaxDequeuedBatchCount_;
	uint64 tcpSendSubmissionCount_;
	uint64 tcpSendSubmittedBytes_;
	uint64 tcpSendMaxSubmissionBytes_;
};

}
}

#endif // KBE_PLATFORM == PLATFORM_WIN32

#endif // KBE_IOCP_POLLER_H
