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

#ifndef KBE_EPOLL_POLLER_H
#define KBE_EPOLL_POLLER_H

#include "poller_completion.h"

#if defined(__linux__)
#define HAS_EPOLL
#endif

namespace KBEngine { 
namespace Network
{

#ifdef HAS_EPOLL
class EpollPoller : public CompletionPoller
{
public:
	EpollPoller();
	~EpollPoller() override;

	int getFileDescriptor() const override { return epfd_; }
	const char* ioModelName() const override { return "epoll completion adapter"; }
	int processPendingEvents(double maxWait) override;
	bool queueTcpSend(KBESOCKET fd, const void* data, int len, size_t maxPendingBytes = 0) override;
	bool queueUdpSend(KBESOCKET fd, const void* data, int len, const Address& dstAddr) override;
	bool takeAcceptedSocket(KBESOCKET fd, KBESOCKET& acceptedSocket) override;
	bool takeTcpReceivedData(KBESOCKET fd, std::vector<char>& data, bool& disconnected, int& errorCode) override;
	bool takeUdpReceivedData(KBESOCKET fd, std::vector<char>& data, Address& srcAddr, int& errorCode) override;

protected:
	bool doRegisterForRead(KBESOCKET fd) override;
	bool doRegisterForWrite(KBESOCKET fd) override;
	bool doDeregisterForRead(KBESOCKET fd, bool preserveWrites) override;
	bool doDeregisterForWrite(KBESOCKET fd) override;

private:
	struct Interest
	{
		uint32 events;
		uint64 token;
	};

	bool updateInterest(KBESOCKET fd, bool read, bool write, bool replace = false);
	bool isCurrent(KBESOCKET fd, uint64 token) const;
	void resumeRead(KBESOCKET fd);
	bool canRead(KBESOCKET fd, const SocketState& state) const;
	void drainRead(KBESOCKET fd, SocketState& state, uint32 events, uint64 token);
	void flushSends(KBESOCKET fd, SocketState& state);

	std::map<KBESOCKET, Interest> interests_;
	uint32 nextToken_ = 0;
	int epfd_;
};
#endif // HAS_EPOLL

}
}
#endif // KBE_EPOLL_POLLER_H
