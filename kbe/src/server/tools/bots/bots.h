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


#ifndef KBE_BOTS_H
#define KBE_BOTS_H
	
// common include	
#include "profile.h"
#include "create_and_login_handler.h"
#include "common/timer.h"
#include "pyscript/script.h"
#include "network/endpoint.h"
#include "helper/debug_helper.h"
#include "helper/profile_latency.h"
#include <memory>
#include "helper/script_loglevel.h"
#include "xml/xml.h"	
#include "common/singleton.h"
#include "common/smartpointer.h"
#include "common/timer.h"
#include "network/interfaces.h"
#include "network/event_dispatcher.h"
#include "network/network_interface.h"
#include "network/event_poller.h"
#include "client_lib/clientapp.h"
#include "pyscript/pyobject_pointer.h"
#include "entitydef/entitydef.h"

//#define NDEBUG
// windows include	
#if KBE_PLATFORM == PLATFORM_WIN32
#else
// linux include
#endif
	
namespace KBEngine{

extern bool g_botsDevMode;
extern bool g_botsPublishComponent;
extern bool g_botsReuseAccounts;
// 命令行覆盖使用三态值，-1 表示沿用 XML，避免默认参数无意覆盖项目配置。
extern int8 g_botsTransportOverride;
extern int8 g_botsAllowTcpFallbackOverride;

bool botsUseTcpTransport();
bool botsAllowTcpFallback();

class ClientObject;
class PyBots;
class TelnetServer;
class BotsActiveReportHandler;

class Bots  : public ClientApp, public Task
{
public:
	Bots(Network::EventDispatcher& dispatcher, 
		Network::NetworkInterface& ninterface, 
		COMPONENT_TYPE componentType,
		COMPONENT_ID componentID);

	~Bots();

	virtual bool initialize() override;
	bool initializeWatcher();
	virtual void finalise() override;

	virtual bool initializeBegin() override;
	virtual bool initializeEnd() override;

	virtual bool installPyModules() override;
	virtual void onInstallPyModules() override {};
	virtual bool uninstallPyModules() override;
	bool uninstallPyScript() override;
	bool installEntityDef() override;

	virtual void handleTimeout(TimerHandle, void * pUser) override;
	virtual void onChannelTimeOut(Network::Channel* pChannel) override;
	virtual void handleGameTick() override;
	virtual bool process() override;
	void processClientTickBatch();

	static Bots& getSingleton(){ 
		return *static_cast<Bots*>(ClientApp::getSingletonPtr()); 
	}

	/**
		设置脚本输出类型前缀
	*/
	static PyObject* __py_setScriptLogType(PyObject* self, const script::Args& args);

	bool run(void) override;

	/**
		由entitycall来尝试获取一个channel的实例
	*/
	virtual Network::Channel* findChannelByEntityCall(EntityCall& entitycall) override;

	/**
		先按机器人 appID 定位客户端，再在其实体容器内查找 owner。
		Locate the bot client by app ID before resolving the owner in that client's entity collection.
	*/
	virtual PyObject* tryGetEntity(COMPONENT_ID componentID, ENTITY_ID entityID) override;

	/** 网络接口
		某个app请求查看该app
	*/
	virtual void lookApp(Network::Channel* pChannel);

	/** 网络接口
		请求关闭服务器
	*/
	virtual void reqCloseServer(Network::Channel* pChannel, MemoryStream& s);

	/** 网络接口
		请求关闭服务器
	*/
	void reqKillServer(Network::Channel* pChannel, MemoryStream& s);

	void onExecScriptCommand(Network::Channel* pChannel, KBEngine::MemoryStream& s);

	typedef std::map< Network::Channel*, ClientObject* > CLIENTS;
	CLIENTS& clients(){ return clients_; }
	uint32 numKcpClients() const;
	uint32 numTcpClients() const;
	uint64 tcpClientBytesReceived() const;
	uint32 numKcpHandshakes() const;
	uint32 numClientsInState(int state) const;
	uint32 numClientsInit() const;
	uint32 numClientsCreate() const;
	uint32 numClientsLogin() const;
	uint32 numClientsBaseappCreate() const;
	uint32 numClientsKcpHandshaking() const;
	uint32 numClientsBaseappHello() const;
	uint32 numClientsBaseappLogin() const;
	uint32 numClientsPlay() const;
	enum class LoginResult { Success, LoginRejected, BaseRejected, Transport };
	uint64 beginLogin();
	void finishLogin(ClientObject& client, LoginResult result);
	uint64 loginAttempts() const { return loginAttempts_; }
	uint64 loginSuccesses() const { return loginSuccesses_; }
	uint64 loginFailures() const { return loginRejected_ + baseRejected_ + loginTransportErrors_; }
	uint64 loginRejected() const { return loginRejected_; }
	uint64 baseRejected() const { return baseRejected_; }
	uint64 loginTransportErrors() const { return loginTransportErrors_; }
	uint64 loginElapsedMicros() const;
	uint64 loginSamples() const;
	double loginP50Micros() const;
	double loginP95Micros() const;
	double loginP99Micros() const;
	uint32 numDestroyedClients() const;
	uint64 numClientEntities() const;
	uint64 staleViewMessageDrops() const;
	uint64 kcpFixedAllocatedBytes() const;
	uint64 kcpDynamicAllocatedBytes() const;
	void recordPythonPerformanceLatency(uint64 startNs, uint64 endNs) override;
	void recordPythonPerformanceTransaction(
		uint64 requestID,
		uint64 clientStartedNs,
		uint64 baseReceivedNs,
		uint64 cellReceivedNs,
		uint64 baseReturnedNs,
		uint64 clientCompletedNs) override;
	void recordPythonPerformanceProbeTimeout(uint64 requestID) override;
	void recordPythonPerformanceProbeInvalidResponse(uint64 requestID) override;
	uint64 pythonPerformanceLatencyCount() const;
	uint64 pythonPerformanceLatencyP99Micros() const;
	uint64 pythonPerformanceLatencyWindowCount() const;
	uint64 pythonPerformanceLatencyWindowP99Micros() const;
	bool pythonLatencyEnabled() const { return pythonLatencyEnabled_; }
	uint64 pythonLatencySuccesses() const { return pythonLatencySuccesses_; }
	uint64 pythonLatencyTimeouts() const { return pythonLatencyTimeouts_; }
	uint64 pythonLatencyInvalidTimestamps() const { return pythonLatencyInvalidTimestamps_; }
	uint64 pythonLatencyInvalidResponses() const { return pythonLatencyInvalidResponses_; }
	uint64 pythonLatencyAllocatedBytes() const;
	double pythonLatencySuccessRatePercent() const;

#define KBE_DECLARE_PYTHON_LATENCY_GETTERS(SUFFIX) \
	uint64 pythonLatency##SUFFIX##Count() const; \
	double pythonLatency##SUFFIX##MeanMicros() const; \
	double pythonLatency##SUFFIX##P50Micros() const; \
	double pythonLatency##SUFFIX##P95Micros() const; \
	double pythonLatency##SUFFIX##P99Micros() const; \
	double pythonLatency##SUFFIX##P999Micros() const; \
	double pythonLatency##SUFFIX##MaxMicros() const; \
	bool pythonLatency##SUFFIX##P999Available() const;

	KBE_DECLARE_PYTHON_LATENCY_GETTERS(RoundTrip)
	KBE_DECLARE_PYTHON_LATENCY_GETTERS(ClientToBase)
	KBE_DECLARE_PYTHON_LATENCY_GETTERS(BaseToCell)
	KBE_DECLARE_PYTHON_LATENCY_GETTERS(CellToBase)
	KBE_DECLARE_PYTHON_LATENCY_GETTERS(BaseToClient)
#undef KBE_DECLARE_PYTHON_LATENCY_GETTERS
	uint32 numClients() const { return static_cast<uint32>(clients_.size()); }
	uint64 totalKcpHandshakeSuccesses() const { return totalKcpHandshakeSuccesses_; }
	uint64 totalKcpHandshakeInvalidPackets() const { return totalKcpHandshakeInvalidPackets_; }
	uint64 totalTcpConnections() const { return totalTcpConnections_; }
	uint64 totalTcpFallbacks() const { return totalTcpFallbacks_; }
	uint64 totalTransportFailures() const { return totalTransportFailures_; }
	std::string configuredTransport() const;
	bool configuredAllowTcpFallback() const { return botsAllowTcpFallback(); }
	uint64 totalNetworkErrors() const { return totalNetworkErrors_; }
	uint64 totalRemovedClients() const { return totalRemovedClients_; }
	uint64 totalDetachedEntities() const { return totalDetachedEntities_; }
	uint64 totalClearedEntityGarbages() const { return totalClearedEntityGarbages_; }
	uint64 lastBotsTickMicros() const { return lastBotsTickMicros_; }
	uint64 maxBotsTickMicros() const { return maxBotsTickMicros_; }
	// 时间预算是主要公平边界；放宽数量上限可让低开销客户端利用剩余切片，避免再等一轮IOCP/KCP。
	uint32 clientTickBatchSize() const { return 256; }
	uint32 clientTickBudgetMicros() const { return 8000; }
	uint64 clientTickBatches() const { return clientTickBatches_; }
	uint64 clientTickMaxBatchMicros() const { return clientTickMaxBatchMicros_; }
	uint64 clientTickBudgetExhaustions() const { return clientTickBudgetExhaustions_; }
	uint64 clientTickCompletedRounds() const { return clientTickCompletedRounds_; }
	uint64 clientTickOverdueGameTicks() const { return clientTickOverdueGameTicks_; }
	void onKcpHandshakeSucceeded() { ++totalKcpHandshakeSuccesses_; }
	void onKcpHandshakeInvalidPacket() { ++totalKcpHandshakeInvalidPackets_; }
	void onTcpConnected() { ++totalTcpConnections_; }
	void onTcpFallback() { ++totalTcpFallbacks_; }
	void onTransportFailure() { ++totalTransportFailures_; }
	void onClientNetworkError() { ++totalNetworkErrors_; }

	uint32 reqCreateAndLoginTotalCount(){ return reqCreateAndLoginTotalCount_; }
	void reqCreateAndLoginTotalCount(uint32 v){ reqCreateAndLoginTotalCount_ = v; }

	uint32 reqCreateAndLoginTickCount(){ return reqCreateAndLoginTickCount_; }
	void reqCreateAndLoginTickCount(uint32 v){ reqCreateAndLoginTickCount_ = v; }

	float reqCreateAndLoginTickTime(){ return reqCreateAndLoginTickTime_; }
	void reqCreateAndLoginTickTime(float v){ reqCreateAndLoginTickTime_ = v; }

	bool addClient(ClientObject* pClient);
	bool delClient(ClientObject* pClient);
	bool delClient(Network::Channel * pChannel);

	ClientObject* findClient(Network::Channel * pChannel);
	ClientObject* findClientByAppID(int32 appID);

	static PyObject* __py_addBots(PyObject* self, const script::Args& args);

	/** 网络接口
	   添加bots
	   @total uint32: 总共添加的个数
	   @ticknum uint32: 每个tick添加多少个
	   @ticktime float: 一个tick的时间
	*/
	virtual void addBots(Network::Channel * pChannel, MemoryStream& s);

	/** 网络接口
		某个app向本app告知处于活动状态。
	*/
	void onAppActiveTick(Network::Channel* pChannel, COMPONENT_TYPE componentType, COMPONENT_ID componentID);

	virtual void onHelloCB_(Network::Channel* pChannel, const std::string& verInfo,
		const std::string& scriptVerInfo, const std::string& protocolMD5, 
		const std::string& entityDefMD5, COMPONENT_TYPE componentType) override;

	/** 网络接口
		和服务端的版本不匹配
	*/
	virtual void onVersionNotMatch(Network::Channel* pChannel, MemoryStream& s) override;

	/** 网络接口
		和服务端的脚本层版本不匹配
	*/
	virtual void onScriptVersionNotMatch(Network::Channel* pChannel, MemoryStream& s) override;

	/** 网络接口
		创建账号成功和失败回调
	   @failedcode: 失败返回码 NETWORK_ERR_SRV_NO_READY:服务器没有准备好, 
									NETWORK_ERR_ACCOUNT_CREATE:创建失败（已经存在）, 
									NETWORK_SUCCESS:账号创建成功

									SERVER_ERROR_CODE failedcode;
		@二进制附带数据:二进制额外数据: uint32长度 + bytearray
	*/
	virtual void onCreateAccountResult(Network::Channel * pChannel, MemoryStream& s) override;

	/** 网络接口
	   登录失败回调
	   @failedcode: 失败返回码 NETWORK_ERR_SRV_NO_READY:服务器没有准备好, 
									NETWORK_ERR_SRV_OVERLOAD:服务器负载过重, 
									NETWORK_ERR_NAME_PASSWORD:用户名或者密码不正确
	*/
	virtual void onLoginFailed(Network::Channel * pChannel, MemoryStream& s) override;

	/** 网络接口
	   登录成功
	   @ip: 服务器ip地址
	   @port: 服务器端口
	*/
	virtual void onLoginSuccessfully(Network::Channel * pChannel, MemoryStream& s) override;

	/** 网络接口
	   登录失败回调
	   @failedcode: 失败返回码 NETWORK_ERR_SRV_NO_READY:服务器没有准备好, 
									NETWORK_ERR_ILLEGAL_LOGIN:非法登录, 
									NETWORK_ERR_NAME_PASSWORD:用户名或者密码不正确
	*/
	virtual void onLoginBaseappFailed(Network::Channel * pChannel, SERVER_ERROR_CODE failedcode) override;

	/** 网络接口
	   重登陆baseapp成功
	*/
	virtual void onReloginBaseappSuccessfully(Network::Channel * pChannel, MemoryStream& s) override;

	/** 网络接口
		服务器端已经创建了一个与客户端关联的代理Entity
	   在登录时也可表达成功回调
	   @datas: 账号entity的信息
	*/
	virtual void onCreatedProxies(Network::Channel * pChannel, uint64 rndUUID, 
		ENTITY_ID eid, std::string& entityType) override;

	/** 网络接口
		服务器上的entity已经进入游戏世界了
	*/
	virtual void onEntityEnterWorld(Network::Channel * pChannel, MemoryStream& s) override;


	/** 网络接口
		服务器上的entity已经离开游戏世界了
	*/
	virtual void onEntityLeaveWorld(Network::Channel * pChannel, ENTITY_ID eid) override;
	virtual void onEntityLeaveWorldOptimized(Network::Channel * pChannel, MemoryStream& s) override;

	/** 网络接口
		告诉客户端某个entity销毁了， 此类entity通常是还未onEntityEnterWorld
	*/
	virtual void onEntityDestroyed(Network::Channel * pChannel, ENTITY_ID eid) override;

	/** 网络接口
		服务器上的entity已经进入space了
	*/
	virtual void onEntityEnterSpace(Network::Channel * pChannel, MemoryStream& s) override;

	/** 网络接口
		服务器上的entity已经离开space了
	*/
	virtual void onEntityLeaveSpace(Network::Channel * pChannel, ENTITY_ID eid) override;

	/** 网络接口
		远程调用entity的方法 
	*/
	virtual void onRemoteMethodCall(Network::Channel* pChannel, MemoryStream& s) override;
	virtual void onRemoteMethodCallOptimized(Network::Channel* pChannel, MemoryStream& s) override;

	/** 网络接口
	   被踢出服务器
	*/
	virtual void onKicked(Network::Channel * pChannel, SERVER_ERROR_CODE failedcode) override;

	/** 网络接口
		服务器更新entity属性
	*/
	virtual void onUpdatePropertys(Network::Channel* pChannel, MemoryStream& s) override;
	virtual void onUpdatePropertysOptimized(Network::Channel* pChannel, MemoryStream& s) override;

	/** 网络接口
		服务器更新avatar基础位置和朝向
	*/
	virtual void onUpdateBasePos(Network::Channel* pChannel, float x, float y, float z) override;
	virtual void onUpdateBasePosXZ(Network::Channel* pChannel, float x, float z) override;
	virtual void onUpdateBaseDir(Network::Channel* pChannel, MemoryStream& s) override;

	/** 网络接口
		服务器强制设置entity的位置与朝向
	*/
	virtual void onSetEntityPosAndDir(Network::Channel* pChannel, MemoryStream& s) override;

	/** 网络接口
		服务器更新VolatileData
	*/
	virtual void onUpdateData(Network::Channel* pChannel, MemoryStream& s) override;

	/** 网络接口
		非优化高精度同步
	*/
	virtual void onUpdateData_ypr(Network::Channel* pChannel, MemoryStream& s) override;
	virtual void onUpdateData_yp(Network::Channel* pChannel, MemoryStream& s) override;
	virtual void onUpdateData_yr(Network::Channel* pChannel, MemoryStream& s) override;
	virtual void onUpdateData_pr(Network::Channel* pChannel, MemoryStream& s) override;
	virtual void onUpdateData_y(Network::Channel* pChannel, MemoryStream& s) override;
	virtual void onUpdateData_p(Network::Channel* pChannel, MemoryStream& s) override;
	virtual void onUpdateData_r(Network::Channel* pChannel, MemoryStream& s) override;

	virtual void onUpdateData_xz(Network::Channel* pChannel, MemoryStream& s) override;
	virtual void onUpdateData_xz_ypr(Network::Channel* pChannel, MemoryStream& s) override;
	virtual void onUpdateData_xz_yp(Network::Channel* pChannel, MemoryStream& s) override;
	virtual void onUpdateData_xz_yr(Network::Channel* pChannel, MemoryStream& s) override;
	virtual void onUpdateData_xz_pr(Network::Channel* pChannel, MemoryStream& s) override;
	virtual void onUpdateData_xz_y(Network::Channel* pChannel, MemoryStream& s) override;
	virtual void onUpdateData_xz_p(Network::Channel* pChannel, MemoryStream& s) override;
	virtual void onUpdateData_xz_r(Network::Channel* pChannel, MemoryStream& s) override;

	virtual void onUpdateData_xyz(Network::Channel* pChannel, MemoryStream& s) override;
	virtual void onUpdateData_xyz_ypr(Network::Channel* pChannel, MemoryStream& s) override;
	virtual void onUpdateData_xyz_yp(Network::Channel* pChannel, MemoryStream& s) override;
	virtual void onUpdateData_xyz_yr(Network::Channel* pChannel, MemoryStream& s) override;
	virtual void onUpdateData_xyz_pr(Network::Channel* pChannel, MemoryStream& s) override;
	virtual void onUpdateData_xyz_y(Network::Channel* pChannel, MemoryStream& s) override;
	virtual void onUpdateData_xyz_p(Network::Channel* pChannel, MemoryStream& s) override;
	virtual void onUpdateData_xyz_r(Network::Channel* pChannel, MemoryStream& s) override;

	/** 网络接口
		优化的位置同步
	*/
	virtual void onUpdateData_ypr_optimized(Network::Channel* pChannel, MemoryStream& s) override;
	virtual void onUpdateData_yp_optimized(Network::Channel* pChannel, MemoryStream& s) override;
	virtual void onUpdateData_yr_optimized(Network::Channel* pChannel, MemoryStream& s) override;
	virtual void onUpdateData_pr_optimized(Network::Channel* pChannel, MemoryStream& s) override;
	virtual void onUpdateData_y_optimized(Network::Channel* pChannel, MemoryStream& s) override;
	virtual void onUpdateData_p_optimized(Network::Channel* pChannel, MemoryStream& s) override;
	virtual void onUpdateData_r_optimized(Network::Channel* pChannel, MemoryStream& s) override;

	virtual void onUpdateData_xz_optimized(Network::Channel* pChannel, MemoryStream& s) override;
	virtual void onUpdateData_xz_ypr_optimized(Network::Channel* pChannel, MemoryStream& s) override;
	virtual void onUpdateData_xz_yp_optimized(Network::Channel* pChannel, MemoryStream& s) override;
	virtual void onUpdateData_xz_yr_optimized(Network::Channel* pChannel, MemoryStream& s) override;
	virtual void onUpdateData_xz_pr_optimized(Network::Channel* pChannel, MemoryStream& s) override;
	virtual void onUpdateData_xz_y_optimized(Network::Channel* pChannel, MemoryStream& s) override;
	virtual void onUpdateData_xz_p_optimized(Network::Channel* pChannel, MemoryStream& s) override;
	virtual void onUpdateData_xz_r_optimized(Network::Channel* pChannel, MemoryStream& s) override;

	virtual void onUpdateData_xyz_optimized(Network::Channel* pChannel, MemoryStream& s) override;
	virtual void onUpdateData_xyz_ypr_optimized(Network::Channel* pChannel, MemoryStream& s) override;
	virtual void onUpdateData_xyz_yp_optimized(Network::Channel* pChannel, MemoryStream& s) override;
	virtual void onUpdateData_xyz_yr_optimized(Network::Channel* pChannel, MemoryStream& s) override;
	virtual void onUpdateData_xyz_pr_optimized(Network::Channel* pChannel, MemoryStream& s) override;
	virtual void onUpdateData_xyz_y_optimized(Network::Channel* pChannel, MemoryStream& s) override;
	virtual void onUpdateData_xyz_p_optimized(Network::Channel* pChannel, MemoryStream& s) override;
	virtual void onUpdateData_xyz_r_optimized(Network::Channel* pChannel, MemoryStream& s) override;

	/** 网络接口
		download stream开始了 
	*/
	virtual void onStreamDataStarted(Network::Channel* pChannel, int16 id, uint32 datasize, std::string& descr) override;

	/** 网络接口
		接收到streamData
	*/
	virtual void onStreamDataRecv(Network::Channel* pChannel, MemoryStream& s) override;

	/** 网络接口
		download stream完成了 
	*/
	virtual void onStreamDataCompleted(Network::Channel* pChannel, int16 id) override;

	/** 网络接口
		space相关操作接口
		服务端添加了某个space的几何映射
	*/
	virtual void initSpaceData(Network::Channel* pChannel, MemoryStream& s) override;
	virtual void setSpaceData(Network::Channel* pChannel, SPACE_ID spaceID, const std::string& key, const std::string& value) override;
	virtual void delSpaceData(Network::Channel* pChannel, SPACE_ID spaceID, const std::string& key) override;

	/** 网络接口
		请求查看watcher
	*/
	void queryWatcher(Network::Channel* pChannel, MemoryStream& s);

	/** 网络接口
		console请求开始profile
	*/
	void startProfile(Network::Channel* pChannel, KBEngine::MemoryStream& s);
	virtual void startProfile_(Network::Channel* pChannel, std::string profileName, int8 profileType, uint32 timelen);

	/** 网络接口
	    服务器告诉客户端：你当前（取消）控制谁的位移同步
	*/
	virtual void onControlEntity(Network::Channel* pChannel, int32 entityID, int8 isControlled) override;

	/** 网络接口
		服务器心跳返回
	*/
	void onAppActiveTickCB(Network::Channel* pChannel);

protected:
	PyBots*													pPyBots_;

	CLIENTS													clients_;

	// console请求创建到服务端的bots数量
	uint32													reqCreateAndLoginTotalCount_;
	uint32													reqCreateAndLoginTickCount_;
	float													reqCreateAndLoginTickTime_;

	// 处理创建与登录的handler
	CreateAndLoginHandler*									pCreateAndLoginHandler_;

	TelnetServer*											pTelnetServer_;

	// 组件发布与 Logger 转发相互独立；该状态用于保证注册 Task 与心跳发送器按同一生命周期成对启停。
	bool												componentPublishingEnabled_;
	BotsActiveReportHandler*							pActiveReportHandler_;

	// 累计计数与 Tick 高水位不在客户端删除时回退，用于定位长压测中的瞬时故障和延迟尖峰。
	uint64											totalKcpHandshakeSuccesses_;
	uint64											totalKcpHandshakeInvalidPackets_;
	uint64											totalTcpConnections_;
	uint64											totalTcpFallbacks_;
	uint64											totalTransportFailures_;
	uint64											totalNetworkErrors_;
	uint64											totalRemovedClients_;
	uint64											totalDetachedEntities_;
	uint64											totalClearedEntityGarbages_;
	uint64											lastBotsTickMicros_;
	uint64											maxBotsTickMicros_;
	uint64											clientTickBatches_;
	uint64											clientTickMaxBatchMicros_;
	uint64											clientTickBudgetExhaustions_;
	uint64											clientTickCompletedRounds_;
	uint64											clientTickOverdueGameTicks_;
	CLIENTS::iterator								clientTickIter_;
	uint64											clientTickStartStamps_;
	bool											clientTickActive_;

	enum PythonLatencyOperation
	{
		PYTHON_LATENCY_ROUND_TRIP = 0,
		PYTHON_LATENCY_CLIENT_TO_BASE,
		PYTHON_LATENCY_BASE_TO_CELL,
		PYTHON_LATENCY_CELL_TO_BASE,
		PYTHON_LATENCY_BASE_TO_CLIENT,
		PYTHON_LATENCY_OPERATION_COUNT
	};
	// 探针默认仅产生约 20 TPS；2,048 槽可覆盖十倍突发，同时避免为稀疏采样保留通用 10,000 槽窗口。
	static const size_t PYTHON_LATENCY_WINDOW_CAPACITY = 2048;

	const ProfileLatencyWindow::Snapshot& pythonLatencySnapshot(PythonLatencyOperation operation) const;
	static uint64 monotonicNanoseconds();

	bool pythonLatencyEnabled_;
	uint64 loginAttempts_ = 0;
	uint64 loginSuccesses_ = 0;
	uint64 loginRejected_ = 0;
	uint64 baseRejected_ = 0;
	uint64 loginTransportErrors_ = 0;
	uint64 firstLogin_ = 0;
	uint64 lastLogin_ = 0;
	// 只在启用探针时分配窗口，读取 Watcher 时才计算分位数。
	std::unique_ptr<ProfileLatencyWindow> loginLatency_;
	ProfileLatencyWindow* pythonLatencyWindows_[PYTHON_LATENCY_OPERATION_COUNT];
	uint64 pythonLatencySuccesses_;
	uint64 pythonLatencyTimeouts_;
	uint64 pythonLatencyInvalidTimestamps_;
	uint64 pythonLatencyInvalidResponses_;
};

}

#endif // KBE_BOTS_H
