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

#ifndef KBE_CLIENT_OBJECT_H
#define KBE_CLIENT_OBJECT_H

#include "tcp_packet_receiver_ex.h"
#include "tcp_packet_sender_ex.h"
#include "kcp_packet_receiver_ex.h"
#include "kcp_packet_sender_ex.h"
#include "client_lib/entity.h"
#include "client_lib/clientobjectbase.h"
#include "network/encryption_filter.h"
#include "pyscript/pyobject_pointer.h"
#include <map>

namespace KBEngine { 

/*
*/

class ClientObject : public ClientObjectBase
{
	/** 
		子类化 将一些py操作填充进派生类 
	*/
	INSTANCE_SCRIPT_HREADER(ClientObject, ClientObjectBase)	

public:
	enum C_ERROR
	{
		C_ERROR_NONE = 0,
		C_ERROR_INIT_NETWORK_FAILED = 1,
		C_ERROR_CREATE_FAILED = 2,
		C_ERROR_LOGIN_FAILED = 3,
		C_ERROR_LOGIN_BASEAPP_FAILED = 4,
	};

	enum C_STATE
	{
		C_STATE_INIT = 0,
		C_STATE_CREATE = 1,
		C_STATE_LOGIN = 2,
		C_STATE_LOGIN_BASEAPP_CREATE = 3,
		C_STATE_LOGIN_BASEAPP_KCP_HANDSHAKE = 4,
		C_STATE_LOGIN_BASEAPP_HELLO = 5,
		C_STATE_LOGIN_BASEAPP = 6,
		C_STATE_PLAY = 7,
		C_STATE_DESTROYED = 8,
	};

	ClientObject(std::string name, Network::NetworkInterface& ninterface);
	virtual ~ClientObject();
	
	virtual void finalise();
	virtual void reset(void);

	void clearStates(void);

	bool initCreate();
	bool initLoginBaseapp();

	void gameTick();
	void updatePlayerToServer() override;

	ClientObject::C_ERROR lasterror() { return error_; }

	bool isDestroyed() { return state_ == C_STATE_DESTROYED; }
	C_STATE state() const { return state_; }
	bool isKcpHandshakePending() const { return state_ == C_STATE_LOGIN_BASEAPP_KCP_HANDSHAKE; }
	bool isKcpTransport() const;
	bool isTcpTransport() const;
	// 握手接收器和已激活的 KCP 接收器必须共享同一套严格 ACK 校验，避免重复 ACK 被误判为 KCP 数据。
	// The handshake and active KCP receivers must share strict ACK validation so duplicate ACKs cannot be misclassified as KCP data.
	static bool parseKcpHelloAck(const char* data, size_t length, uint32& channelID);
	void destroy() { state_ = C_STATE_DESTROYED; }
	void onNetworkError(const std::string& err);

	DECLARE_PY_MOTHOD_ARG3(pySendMeasuredPosition, float, float, float);
	DECLARE_PY_MOTHOD_ARG3(pyStageMeasuredPosition, float, float, float);
	DECLARE_PY_MOTHOD_ARG0(pyReloginForTest);
	DECLARE_PY_MOTHOD_ARG3(pyWatchMeasuredPosition, ENTITY_ID, float, float);
	DECLARE_PY_MOTHOD_ARG0(pyReadMeasuredPositions);

	virtual void onHelloCB_(Network::Channel* pChannel, const std::string& verInfo,
		const std::string& scriptVerInfo, const std::string& protocolMD5, 
		const std::string& entityDefMD5, COMPONENT_TYPE componentType);

	/** 网络接口
		创建账号成功和失败回调
	   @failedcode: 失败返回码 NETWORK_ERR_SRV_NO_READY:服务器没有准备好, 
									NETWORK_ERR_ACCOUNT_CREATE:创建失败（已经存在）, 
									NETWORK_SUCCESS:账号创建成功

									SERVER_ERROR_CODE failedcode;
		@二进制附带数据:二进制额外数据: uint32长度 + bytearray
	*/
	virtual void onCreateAccountResult(Network::Channel * pChannel, MemoryStream& s);

	/** 网络接口
	   登录失败回调
	   @failedcode: 失败返回码 NETWORK_ERR_SRV_NO_READY:服务器没有准备好, 
									NETWORK_ERR_SRV_OVERLOAD:服务器负载过重, 
									NETWORK_ERR_NAME_PASSWORD:用户名或者密码不正确
	*/
	virtual void onLoginFailed(Network::Channel * pChannel, MemoryStream& s);

	/** 网络接口
	   登录成功
	   @ip: 服务器ip地址
	   @port: 服务器端口
	*/
	virtual void onLoginSuccessfully(Network::Channel * pChannel, MemoryStream& s);

	virtual void onLoginBaseappFailed(Network::Channel * pChannel, SERVER_ERROR_CODE failedcode);

	virtual void onLogin(Network::Bundle* pBundle);

protected:
	struct PositionSamples : EventHandle
	{
		struct Sample
		{
			float x;
			float z;
			uint64 received;
		};

		void kbengine_onEvent(const EventData* event) override;
		std::map<ENTITY_ID, Sample> expected;
	};

	PositionSamples positionSamples_;
	bool measuredMovementOnly_ = false;
	bool reloginAfterHello_ = false;

	bool startKcpHandshake();
	void processKcpHandshake();
	bool completeKcpHandshake(uint32 channelID);
	bool connectBaseappTcp();
	bool sendKcpHello();
	bool retryKcpTransportSetup(const char* operation, int errorCode);
	void sendBaseappActiveTick(bool force);
	bool fallbackToBaseappTcp(const char* reason);
	bool handleKcpFailure(const char* reason);
	void deregisterReceiverEndPoint(Network::PacketReceiver* pPacketReceiver);

	C_ERROR error_;
	C_STATE state_;
	Network::BlowfishFilter* pBlowfishFilter_;

	Network::TCPPacketSenderEx* pTCPPacketSenderEx_;
	Network::TCPPacketReceiverEx* pTCPPacketReceiverEx_;
	Network::KCPPacketSenderEx* pKCPPacketSenderEx_;
	Network::KCPPacketReceiverEx* pKCPPacketReceiverEx_;
	uint64 kcpHandshakeStartTime_;
	uint64 kcpHelloSentTime_;
	// 记录实际 hello 发送尝试，便于区分首包成功、重试恢复和超时回退。
	// Track actual hello attempts so logs distinguish first-send success, retry recovery, and timeout fallback.
	uint32 kcpHelloAttempts_;
	uint32 kcpTransportSetupAttempts_;
};


}

#endif // KBE_CLIENT_OBJECT_H
