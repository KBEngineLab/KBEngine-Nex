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


#include "event_poller.h"
#include "poller_epoll.h"
#include "poller_iocp.h"
#include "poller_kqueue.h"
#include "poller_io_uring.h"
#include "helper/profile.h"
#include <cstdlib>
#include <memory>

namespace KBEngine { 
namespace Network
{
	
//-------------------------------------------------------------------------------------
EventPoller::EventPoller() : 
	fdReadHandlers_(), 
	fdWriteHandlers_(), 
	spareTime_(0)
{
}

//-------------------------------------------------------------------------------------
EventPoller::~EventPoller()
{
}

//-------------------------------------------------------------------------------------
bool EventPoller::registerForRead(KBESOCKET fd,
		InputNotificationHandler * handler)
{
	if (!this->doRegisterForRead(fd))
	{
		return false;
	}

	fdReadHandlers_[ fd ] = handler;

	return true;
}

//-------------------------------------------------------------------------------------
bool EventPoller::registerForWrite(KBESOCKET fd,
		OutputNotificationHandler * handler)
{
	if (!this->doRegisterForWrite(fd))
	{
		return false;
	}

	fdWriteHandlers_[ fd ] = handler;

	return true;
}

//-------------------------------------------------------------------------------------
bool EventPoller::deregisterForRead(KBESOCKET fd, bool preserveWrites)
{
	fdReadHandlers_.erase(fd);

	return this->doDeregisterForRead(fd, preserveWrites);
}

//-------------------------------------------------------------------------------------
bool EventPoller::deregisterForWrite(KBESOCKET fd)
{
	fdWriteHandlers_.erase(fd);

	return this->doDeregisterForWrite(fd);
}

//-------------------------------------------------------------------------------------
bool EventPoller::triggerRead(KBESOCKET fd)
{
	FDReadHandlers::iterator iter = fdReadHandlers_.find(fd);

	if (iter == fdReadHandlers_.end())
	{
		return false;
	}

	iter->second->handleInputNotification(fd);

	return true;
}

//-------------------------------------------------------------------------------------
bool EventPoller::triggerWrite(KBESOCKET fd)
{
	FDWriteHandlers::iterator iter = fdWriteHandlers_.find(fd);

	if (iter == fdWriteHandlers_.end())
	{
		return false;
	}

	iter->second->handleOutputNotification(fd);

	return true;
}

//-------------------------------------------------------------------------------------
bool EventPoller::triggerError(KBESOCKET fd)
{
	if (!this->triggerRead(fd))
	{
		return this->triggerWrite(fd);
	}

	return true;
}

void EventPoller::triggerWriteError(KBESOCKET fd, int errorCode)
{
	if (auto* handler = findForWrite(fd))
		handler->handleOutputError(fd, errorCode);
}

void EventPoller::recordWriteProgress(KBESOCKET fd, size_t bytes)
{
	if (auto* handler = findForWrite(fd))
		handler->recordOutputProgress(bytes);
}

//-------------------------------------------------------------------------------------
bool EventPoller::isRegistered(KBESOCKET fd, bool isForRead) const
{
	return isForRead ? (fdReadHandlers_.find(fd) != fdReadHandlers_.end()) : 
		(fdWriteHandlers_.find(fd) != fdWriteHandlers_.end());
}

//-------------------------------------------------------------------------------------
InputNotificationHandler* EventPoller::findForRead(KBESOCKET fd)
{
	FDReadHandlers::iterator iter = fdReadHandlers_.find(fd);
	
	if(iter == fdReadHandlers_.end())
		return NULL;

	return iter->second;
}

//-------------------------------------------------------------------------------------
OutputNotificationHandler* EventPoller::findForWrite(KBESOCKET fd)
{
	FDWriteHandlers::iterator iter = fdWriteHandlers_.find(fd);
	
	if(iter == fdWriteHandlers_.end())
		return NULL;

	return iter->second;
}

//-------------------------------------------------------------------------------------
int EventPoller::getFileDescriptor() const
{
	return -1;
}

//-------------------------------------------------------------------------------------
const char* EventPoller::ioModelName() const
{
	return EventPoller::defaultIOModelName();
}

//-------------------------------------------------------------------------------------
bool EventPoller::supportsCompletion() const
{
	return false;
}

// 这些默认实现刻意保持无操作，确保旧 select/epoll 后端在完成模型接入期间可以继续编译和运行。
// These default implementations are intentionally no-ops so legacy select/epoll backends keep compiling and running while completion support is introduced.

//-------------------------------------------------------------------------------------
bool EventPoller::takeAcceptedSocket(KBESOCKET fd, KBESOCKET& acceptedSocket)
{
	(void)fd;
	(void)acceptedSocket;
	return false;
}

//-------------------------------------------------------------------------------------
bool EventPoller::takeTcpReceivedData(KBESOCKET fd, std::vector<char>& data, bool& disconnected, int& errorCode)
{
	(void)fd;
	(void)data;
	disconnected = false;
	errorCode = 0;
	return false;
}

//-------------------------------------------------------------------------------------
bool EventPoller::takeUdpReceivedData(KBESOCKET fd, std::vector<char>& data, Address& srcAddr, int& errorCode)
{
	(void)fd;
	(void)data;
	(void)srcAddr;
	errorCode = 0;
	return false;
}

//-------------------------------------------------------------------------------------
bool EventPoller::queueTcpSend(KBESOCKET fd, const void* data, int len, size_t maxPendingBytes)
{
	(void)fd;
	(void)data;
	(void)len;
	(void)maxPendingBytes;
	return false;
}

//-------------------------------------------------------------------------------------
bool EventPoller::queueUdpSend(KBESOCKET fd, const void* data, int len, const Address& dstAddr)
{
	(void)fd;
	(void)data;
	(void)len;
	(void)dstAddr;
	return false;
}

//-------------------------------------------------------------------------------------
bool EventPoller::hasPendingSend(KBESOCKET fd) const
{
	(void)fd;
	return false;
}

//-------------------------------------------------------------------------------------
uint32 EventPoller::pendingRearmCount() const
{
	return 0;
}

//-------------------------------------------------------------------------------------
uint64 EventPoller::rearmAttemptCount() const
{
	return 0;
}

//-------------------------------------------------------------------------------------
uint64 EventPoller::rearmRetryCount() const
{
	return 0;
}

//-------------------------------------------------------------------------------------
uint64 EventPoller::contextAllocationCount() const { return 0; }
uint64 EventPoller::contextReuseCount() const { return 0; }
uint64 EventPoller::contextOutstandingCount() const { return 0; }
uint64 EventPoller::contextCachedCount() const { return 0; }
uint64 EventPoller::contextPeakOutstandingCount() const { return 0; }
uint64 EventPoller::contextOutstandingBytes() const { return 0; }
uint64 EventPoller::contextCachedBytes() const { return 0; }
uint64 EventPoller::tcpSendPendingBytes(KBESOCKET) const { return 0; }
uint64 EventPoller::tcpSendLastProgressTime(KBESOCKET) const { return 0; }
uint64 EventPoller::tcpSendOwnershipTransferCount() const { return 0; }
uint64 EventPoller::tcpSendBatchCopyCount() const { return 0; }
uint64 EventPoller::tcpSendBatchCopiedBytes() const { return 0; }
uint64 EventPoller::tcpSendSubmissionCount() const { return 0; }
uint64 EventPoller::tcpSendSubmittedBytes() const { return 0; }
uint64 EventPoller::tcpSendMaxSubmissionBytes() const { return 0; }
uint64 EventPoller::tcpSendInlineCompletionCount() const { return 0; }
uint64 EventPoller::tcpSendBacklogBytes() const { return 0; }
uint64 EventPoller::tcpSendBacklogPeakBytes() const { return 0; }
uint64 EventPoller::tcpSendBackpressureCount() const { return 0; }
uint64 EventPoller::tcpSendOversizedRejectCount() const { return 0; }
uint64 EventPoller::tcpPartialSendCount() const { return 0; }
uint64 EventPoller::receiveOwnershipTransferCount() const { return 0; }
uint64 EventPoller::receiveOwnershipTransferredBytes() const { return 0; }
uint64 EventPoller::udpSendBacklogBytes() const { return 0; }
uint64 EventPoller::udpSendBacklogPeakBytes() const { return 0; }
uint64 EventPoller::udpSendBackpressureCount() const { return 0; }
uint64 EventPoller::completionProcessRounds() const { return 0; }
uint64 EventPoller::completionProcessedCount() const { return 0; }
uint64 EventPoller::completionLastBatchCount() const { return 0; }
uint64 EventPoller::completionMaxBatchCount() const { return 0; }
uint64 EventPoller::completionBudgetExhaustionCount() const { return 0; }
uint64 EventPoller::completionConsecutiveBudgetExhaustions() const { return 0; }
uint64 EventPoller::completionMaxConsecutiveBudgetExhaustions() const { return 0; }
uint64 EventPoller::completionTimeBudgetExhaustionCount() const { return 0; }
uint64 EventPoller::completionDequeueCallCount() const { return 0; }
uint64 EventPoller::completionDequeuedCount() const { return 0; }
uint64 EventPoller::completionMaxDequeuedBatchCount() const { return 0; }
uint64 EventPoller::completionPendingLocalCount() const { return 0; }
uint64 EventPoller::ioUringSubmitCallCount() const { return 0; }
uint64 EventPoller::ioUringSubmitFailureCount() const { return 0; }
uint64 EventPoller::ioUringSubmitPartialCount() const { return 0; }
uint64 EventPoller::ioUringSqCapacityExhaustionCount() const { return 0; }
uint64 EventPoller::ioUringSqDroppedCount() const { return 0; }
uint64 EventPoller::ioUringCqOverflowCount() const { return 0; }
uint64 EventPoller::ioUringCancelRequestCount() const { return 0; }
uint64 EventPoller::ioUringCancelCompletionCount() const { return 0; }
uint64 EventPoller::ioUringStaleCompletionCount() const { return 0; }
uint64 EventPoller::ioUringUdpReceiveDepthDeficitCount() const { return 0; }
uint64 EventPoller::ioUringUdpReceiveWouldBlockCount() const { return 0; }
uint64 EventPoller::ioUringSqEntryCount() const { return 0; }
uint64 EventPoller::ioUringCqEntryCount() const { return 0; }

//-------------------------------------------------------------------------------------
const char* EventPoller::defaultIOModelName()
{
#if KBE_PLATFORM == PLATFORM_WIN32
	return "iocp completion";
#elif defined(__linux__)
	return "io_uring completion";
#elif defined(HAS_KQUEUE)
	return "kqueue completion adapter";
#elif defined(HAS_EPOLL)
	return "epoll readiness";
#else
	return "unsupported IO backend";
#endif // KBE_PLATFORM == PLATFORM_WIN32
}

//-------------------------------------------------------------------------------------
KBESOCKET EventPoller::maxFD() const
{
	KBESOCKET readMaxFD = 0;

	FDReadHandlers::const_iterator iFDReadHandler = fdReadHandlers_.begin();
	while (iFDReadHandler != fdReadHandlers_.end())
	{
		if (iFDReadHandler->first > readMaxFD)
		{
			readMaxFD = iFDReadHandler->first;
		}

		++iFDReadHandler;
	}

	KBESOCKET writeMaxFD = 0;

	FDWriteHandlers::const_iterator iFDWriteHandler = fdWriteHandlers_.begin();
	while (iFDWriteHandler != fdWriteHandlers_.end())
	{
		if (iFDWriteHandler->first > writeMaxFD)
		{
			writeMaxFD = iFDWriteHandler->first;
		}

		++iFDWriteHandler;
	}

	return std::max(readMaxFD, writeMaxFD);
}

//-------------------------------------------------------------------------------------
EventPoller * EventPoller::create()
{
#if KBE_PLATFORM == PLATFORM_WIN32
	return new IocpPoller();
#elif defined(__linux__)
	auto uring = std::make_unique<IoUringPoller>();
	if (uring->getFileDescriptor() >= 0)
		return uring.release();

	const int error = uring->initializationError();
	if (error == ENOSYS || error == EPERM || error == EACCES || error == ENOTSUP)
	{
		uring.reset();
		WARNING_MSG(fmt::format("EventPoller: io_uring unavailable ({}, {}), using epoll.\n",
			error, std::strerror(error)));
		auto epoll = std::make_unique<EpollPoller>();
		if (epoll->getFileDescriptor() >= 0)
			return epoll.release();
		const int epollError = errno;
		ERROR_MSG(fmt::format("EventPoller: epoll initialization failed ({}, {}).\n",
			epollError, std::strerror(epollError)));
	}
	else
		ERROR_MSG(fmt::format("EventPoller: io_uring initialization failed ({}, {}).\n",
			error, std::strerror(error)));
	std::exit(EXIT_FAILURE);
#elif defined(HAS_KQUEUE)
	return new KqueuePoller();
#else
	// 没有完成模型后端时明确失败，避免悄悄回退到已移除的 select。
	// Fail explicitly when no completion backend exists instead of silently falling back to the removed select path.
	return NULL;
#endif // KBE_PLATFORM == PLATFORM_WIN32
}

}
}
