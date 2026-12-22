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


#include "bundle_broadcast.h"
#ifndef CODE_INLINE
#include "bundle_broadcast.inl"
#endif

#include "network/address.h"
#include "network/event_dispatcher.h"
#include "network/network_interface.h"
#include "network/event_poller.h"


namespace KBEngine { 
namespace Network
{
//-------------------------------------------------------------------------------------
BundleBroadcast::BundleBroadcast(NetworkInterface & networkInterface, 
								   uint16 bindPort, uint32 recvWindowSize):
	Bundle(NULL, Network::PROTOCOL_UDP),
	epListen_(),
	networkInterface_(networkInterface),
	recvWindowSize_(recvWindowSize),
	good_(false),
	itry_(5),
	machine_addresses_()
{
	epListen_.socket(SOCK_DGRAM);
	epBroadcast_.socket(SOCK_DGRAM);

	if (!epListen_.good() || !epBroadcast_.good())
	{
		ERROR_MSG(fmt::format("BundleBroadcast::BundleBroadcast: Socket initialization failed! {}\n", 
			kbe_strerror()));

		networkInterface_.dispatcher().breakProcessing();
	}
	else
	{
		int count = 0;
		bool bound = false;

		while(true)
		{
			if (epListen_.bind(htons(bindPort), htonl(INADDR_ANY)) != 0)
			{
				good_ = false;
				KBEngine::sleep(10);
				count++;

				if(count > 30)
				{
					WARNING_MSG(fmt::format("BundleBroadcast::BundleBroadcast: Cannot bind to port {}, {}\n",
						bindPort, kbe_strerror()));

					break;
				}
			}
			else
			{
				bound = true;
				break;
			}
		}

		if (bound)
		{
			// 端口 0 的实际端口只能在绑定后查询；协议消息必须携带这个网络字节序端口。
			// The actual port for port zero is known only after bind; protocol messages must carry this network-order port.
			u_int16_t localPort = 0;
			u_int32_t localAddr = htonl(INADDR_ANY);
			if (epListen_.getlocaladdress(&localPort, &localAddr) == 0)
			{
				epListen_.addr(localPort, localAddr);
				good_ = true;
			}
			else
			{
				ERROR_MSG(fmt::format("BundleBroadcast::BundleBroadcast: Cannot query the bound address, {}\n",
					kbe_strerror()));
			}
		}
	}

	pCurrPacket()->data_resize(recvWindowSize_);
}

//-------------------------------------------------------------------------------------
BundleBroadcast::~BundleBroadcast()
{
	close();
}

//-------------------------------------------------------------------------------------
void BundleBroadcast::close()
{
	// DEBUG_MSG("BundleBroadcast::close()\n");
	epListen_.close();
	epBroadcast_.close();
}

//-------------------------------------------------------------------------------------
EventDispatcher & BundleBroadcast::dispatcher()
{
	return networkInterface_.dispatcher();
}

//-------------------------------------------------------------------------------------
void BundleBroadcast::addBroadCastAddress(std::string addr)
{
	machine_addresses_.push_back(addr);
}

//-------------------------------------------------------------------------------------
bool BundleBroadcast::broadcast(uint16 port)
{
	if (!epBroadcast_.good())
		return false;
	
	if(port == 0)
		port = KBE_MACHINE_BROADCAST_SEND_PORT;

	epBroadcast_.addr(port, Network::BROADCAST);

	if (epBroadcast_.setbroadcast(true) != 0)
	{
		ERROR_MSG(fmt::format("BundleBroadcast::broadcast: Cannot broadcast socket on port {}, {}\n",
			port, kbe_strerror()));

		networkInterface_.dispatcher().breakProcessing();
		return false;
	}

	this->finiMessage();
	KBE_ASSERT(packets().size() == 1);

	auto* packet = packets()[0];
	const bool broadcastSent = epBroadcast_.sendto(packet->data(), packet->length(), htons(port), Network::BROADCAST) >= 0;
	if (machine_addresses_.empty())
		return broadcastSent;

	// 配置地址可能跨网段，局域网广播成功并不代表已发送给指定的 Machine。
	bool sent = false;
	for (const auto& address : machine_addresses_)
	{
		u_int32_t uaddress;
		if (Network::Address::string2ip(address.c_str(), uaddress) != 0)
		{
			ERROR_MSG(fmt::format("BundleBroadcast::broadcast: cannot resolve Machine address '{}'\n", address));
			continue;
		}

		Network::EndPoint ep;
		ep.socket(SOCK_DGRAM);

		if (!ep.good())
		{
			ERROR_MSG("BundleBroadcast::broadcast: ep error!\n");
			continue;
		}

		if (ep.sendto(packet->data(), packet->length(), htons(KBE_MACHINE_BROADCAST_SEND_PORT), uaddress) >= 0)
			sent = true;
		else
			ERROR_MSG(fmt::format("BundleBroadcast::broadcast: send to {} failed, {}\n", address, kbe_strerror()));
	}

	return sent;
}

//-------------------------------------------------------------------------------------
#if KBE_PLATFORM != PLATFORM_UNIX
bool BundleBroadcast::receive(MessageArgs* recvArgs, sockaddr_in* psin, int32 timeout, bool showerr)
{
	if (!epListen_.good())
		return false;

	struct timeval tv;
	fd_set fds;
	
	int icount = 1;
	// BSD/macOS 的 select 要求 tv_usec < 1000000，超出返回 EINVAL（Linux 虽会内部规范化，但拆分后全平台一致）。
	// BSD/macOS select requires tv_usec < 1000000 and returns EINVAL otherwise;
	// Linux normalizes internally, but splitting the timeout works on every platform.
	tv.tv_sec = timeout / 1000000;
	tv.tv_usec = timeout % 1000000;
	
	if(!pCurrPacket())
		newPacket();

	while (1)
	{
		FD_ZERO( &fds );
		FD_SET(epListen_, &fds);
#if KBE_PLATFORM == PLATFORM_WIN32
		int selgot = select(0, &fds, NULL, NULL, &tv);
#else
		int selgot = select(epListen_ + 1, &fds, NULL, NULL, &tv);
#endif

		if (selgot == 0)
		{
			if(icount > itry_)
			{
				if(showerr)
				{
					ERROR_MSG("BundleBroadcast::receive: failed! It can be caused by the firewall, the broadcastaddr, etc."
					"Maybe broadcastaddr is not a LAN ADDR, or the Machine process is not running.\n");
				}
				
				return false;
			}
			else
			{
				//DEBUG_MSG(fmt::format("BundleBroadcast::receive: retries({}), bind_addr({}) ...\n", 
				//	icount, epListen_.addr()));
			}

			icount++;
			continue;
		}
		else if (selgot == -1)
		{
			if(showerr)
			{
				ERROR_MSG(fmt::format("BundleBroadcast::receive: select error. {}.\n",
						kbe_strerror()));
			}

			return false;
		}
		else
		{
			sockaddr_in	sin;
			pCurrPacket()->resetPacket();
			
			if(psin == NULL)
				psin = &sin;

			pCurrPacket()->data_resize(recvWindowSize_);

			int len = epListen_.recvfrom(pCurrPacket()->data(), recvWindowSize_, *psin);
			if (len == -1)
			{
				if(showerr)
				{
					ERROR_MSG(fmt::format("BundleBroadcast::receive: recvfrom error. {}.\n",
							kbe_strerror()));
				}

				continue;
			}
			
			//DEBUG_MSG(fmt::format("BundleBroadcast::receive: from {}, datalen={}.\n",
			//	inet_ntoa((struct in_addr&)psin->sin_addr.s_addr), len));

			pCurrPacket()->wpos(len);

			if(recvArgs != NULL)
			{
				try
				{
					recvArgs->createFromStream(*pCurrPacket());
				}
				catch(MemoryStreamException &)
				{
					ERROR_MSG(fmt::format("BundleBroadcast::receive: data wrong. size={}, from {}.\n",
							len, inet_ntoa((struct in_addr&)psin->sin_addr.s_addr)));

					continue;
				}
			}

			break;
		}
	}
	
	return true;
}

#else
#include <sys/poll.h>
bool BundleBroadcast::receive(MessageArgs* recvArgs, sockaddr_in* psin, int32 timeout, bool showerr)
{
	if (!epListen_.good())
		return false;

	int maxi = 0;
	int icount = 1;
	struct pollfd clientfds[1024];

	clientfds[0].fd = epListen_;
	clientfds[0].events = POLLIN;

	for (int i = 1; i < 1024; i++)
		clientfds[i].fd = -1;

	if (!pCurrPacket())
		newPacket();

	while (1)
	{
		// poll() writes revents for every call, but clearing it explicitly keeps the
		// receive loop deterministic on BSD/macOS when a socket transitions through
		// an error state between component-discovery requests.
		// poll() 每次都会写入 revents；这里仍显式清零，保证 BSD/macOS 上套接字在
		// 组件发现请求之间进入错误状态时，不会沿用上一次事件造成不可诊断的忙循环。
		clientfds[0].revents = 0;
		int nready = poll(clientfds, maxi + 1, timeout / 1000);

		if (nready == -1)
		{
			if (showerr)
			{
				ERROR_MSG(fmt::format("BundleBroadcast::receive: select error. {}.\n",
					kbe_strerror()));
			}

			return false;
		}
		else if (nready == 0)
		{
			if (icount > itry_)
			{
				if (showerr)
				{
					ERROR_MSG("BundleBroadcast::receive: failed! It can be caused by the firewall, the broadcastaddr, etc."
						"Maybe broadcastaddr is not a LAN ADDR, or the Machine process is not running.\n");
				}

				return false;
			}
			else
			{
				//DEBUG_MSG(fmt::format("BundleBroadcast::receive: retries({}), bind_addr({}) ...\n", 
				//	icount, epListen_.addr()));
			}

			icount++;
			continue;
		}
		else if (clientfds[0].revents & POLLIN)
		{
			sockaddr_in	sin;
			pCurrPacket()->resetPacket();

			if (psin == NULL)
				psin = &sin;

			pCurrPacket()->data_resize(recvWindowSize_);

			int len = epListen_.recvfrom(pCurrPacket()->data(), recvWindowSize_, *psin);
			if (len == -1)
			{
				if (showerr)
				{
					ERROR_MSG(fmt::format("BundleBroadcast::receive: recvfrom error. {}.\n",
						kbe_strerror()));
				}

				continue;
			}

			//DEBUG_MSG(fmt::format("BundleBroadcast::receive: from {}, datalen={}.\n",
			//	inet_ntoa((struct in_addr&)psin->sin_addr.s_addr), len));

			pCurrPacket()->wpos(len);

			if (recvArgs != NULL)
			{
				try
				{
					recvArgs->createFromStream(*pCurrPacket());
				}
				catch (MemoryStreamException &)
				{
					ERROR_MSG(fmt::format("BundleBroadcast::receive: data wrong. size={}, from {}.\n",
						len, inet_ntoa((struct in_addr&)psin->sin_addr.s_addr)));

					continue;
				}
			}

			break;
		}
		else
		{
			// Error-only poll events must terminate this receive attempt. The previous
			// implementation looped immediately without consuming an event, pinning a
			// server process at 100% CPU and preventing app discovery from advancing.
			// 仅包含错误的 poll 事件必须结束本次接收。旧实现不会消费事件却立即重试，
			// 会让服务进程占满单核并阻止 app 发现状态机继续推进。
			if (showerr)
			{
				ERROR_MSG(fmt::format(
					"BundleBroadcast::receive: unexpected poll events=0x{:x}, {}.\n",
					static_cast<unsigned int>(clientfds[0].revents), kbe_strerror()));
			}

			return false;
		}
	}

	return true;

}

#endif

//-------------------------------------------------------------------------------------
}
}
