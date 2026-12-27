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


#ifndef KBE_BASEAPP_H
#define KBE_BASEAPP_H
	
// common include	
#include "entity.h"
#include "proxy.h"
#include "profile.h"
#include "server/entity_app.h"
#include "server/pendingLoginmgr.h"
#include "server/forward_messagebuffer.h"
#include "network/endpoint.h"
#include <deque>
#include <set>

//#define NDEBUG
// windows include	
#if KBE_PLATFORM == PLATFORM_WIN32
#else
// linux include
#endif
	
namespace KBEngine{

namespace Network{
	class Channel;
	class Bundle;
}

class Proxy;
class Backuper;
class Archiver;
class TelnetServer;
class RestoreEntityHandler;
class InitProgressHandler;

class Baseapp :	public EntityApp<Entity>, 
				public Singleton<Baseapp>
{
public:
	enum TimeOutType
	{
		TIMEOUT_CHECK_STATUS = TIMEOUT_ENTITYAPP_MAX + 1,
		TIMEOUT_MAX
	};
	
	Baseapp(Network::EventDispatcher& dispatcher, 
		Network::NetworkInterface& ninterface, 
		COMPONENT_TYPE componentType,
		COMPONENT_ID componentID);

	~Baseapp();
	
	virtual bool installPyModules();
	virtual void onInstallPyModules();
	virtual bool uninstallPyModules();

	bool run();
	
	/** 
		相关处理接口 
	*/
	virtual void handleTimeout(TimerHandle handle, void * arg);
	virtual void handleGameTick();
	void trackCellHandoff(ENTITY_ID id, COMPONENT_ID source, COMPONENT_ID target);
	void recoverLegacyTeleportSource(Entity& entity, const CellRecovery::LostReal& loss);
	bool recoverPartitionReal(Entity& entity, const CellRecovery::LostReal& loss);
	void handleCheckStatusTick();
	void evaluateClientVolatileBackpressure(Proxy* pProxy, Network::Channel* pClientChannel);
	void refreshClientVolatileBackpressure();
	void setClientVolatileBackpressure(Proxy* pProxy, bool suppressed);
	void notifyCellVolatileUpdates(Proxy* pProxy, bool enabled);
	uint64 volatileBackpressuredClients() const;
	uint64 volatileBackpressureSuppressions() const;
	uint64 volatileBackpressureResumes() const;
	uint64 volatileBackpressureEvaluations() const;
	uint64 volatileBackpressureMaxPendingSegments() const;
	uint64 volatileBackpressureMaxPendingBytes() const;
	uint32 volatileBackpressureHighSegments() const;
	uint32 volatileBackpressureLowSegments() const;
	uint32 volatileBackpressureHighBytes() const;
	uint32 volatileBackpressureLowBytes() const;
	uint32 kcpWriteQueueMaxBytes() const;
	uint64 staleClientInputNoCellDrops() const { return staleClientInputNoCellDrops_; }
	void handleBackup();
	void handleArchive();
	CellArchive::RequestID trackCellArchive(uint64 session, ENTITY_ID id, uint64 deadline);
	void untrackCellArchive(const CellArchive::Pending& archive, ENTITY_ID id);
	void expireCellArchive(CellArchive::Pending& archive);

	/** 
		初始化相关接口 
	*/
	bool initialize();
	bool initializeBegin();
	bool initializeEnd();
	void finalise();
	
	virtual ShutdownHandler::CAN_SHUTDOWN_STATE canShutdown();
	virtual void onShutdownBegin();
	virtual void onShutdown(bool first);
	virtual void onShutdownEnd();

	virtual bool initializeWatcher();

	static PyObject* __py_quantumPassedPercent(PyObject* self, PyObject* args);
	float _getLoad() const { return getLoad(); }
	virtual void onUpdateLoad();

	virtual void onChannelDeregister(Network::Channel * pChannel);
	void onRegisterNewApp(Network::Channel* channel, int32 uid, std::string& username,
		COMPONENT_TYPE type, COMPONENT_ID cid, COMPONENT_ORDER globalOrder, COMPONENT_ORDER groupOrder,
		uint32 intIP, uint16 intPort, uint32 extIP, uint16 extPort, std::string& extAddress) override;

	/**
		一个cellapp死亡
	*/
	void onCellAppDeath(Network::Channel * pChannel);

	/** 网络接口
		dbmgr告知已经启动的其他baseapp或者cellapp的地址
		当前app需要主动的去与他们建立连接
	*/
	virtual void onGetEntityAppFromDbmgr(Network::Channel* pChannel, 
							int32 uid, 
							std::string& username, 
							COMPONENT_TYPE componentType, COMPONENT_ID componentID, COMPONENT_ORDER globalorderID, COMPONENT_ORDER grouporderID,
							uint32 intaddr, uint16 intport, uint32 extaddr, uint16 extport, std::string& extaddrEx);
	
	/** 网络接口
		某个client向本app告知处于活动状态。
	*/
	void onClientActiveTick(Network::Channel* pChannel);

	/** 网络接口
		数据库中查询的自动entity加载信息返回
	*/
	void onEntityAutoLoadCBFromDBMgr(Network::Channel* pChannel, MemoryStream& s);

	/** 
		创建了一个entity回调
	*/
	virtual Entity* onCreateEntity(PyObject* pyEntity, ScriptDefModule* sm, ENTITY_ID eid);

	/** 
		创建一个entity 
	*/
	static PyObject* __py_createEntity(PyObject* self, const script::Args& args);
	static PyObject* __py_createEntityAnywhere(PyObject* self, const script::Args& args);
	static PyObject* __py_createEntityRemotely(PyObject* self, const script::Args& args);
	static PyObject* __py_createEntityFromDBID(PyObject* self, const script::Args& args);
	static PyObject* __py_createEntityAnywhereFromDBID(PyObject* self, const script::Args& args);
	static PyObject* __py_createEntityRemotelyFromDBID(PyObject* self, const script::Args& args);
	
	/**
		创建一个新的space 
	*/
	bool createCellEntityInNewSpace(Entity* pEntity, uint32 cellappIndex);

	/**
		恢复一个space 
	*/
	void restoreSpaceInCell(Entity* pEntity, COMPONENT_ID lostCell);

	/** 
		在一个负载较低的baseapp上创建一个baseEntity 
	*/
	bool createEntityAnywhere(const char* entityType, PyObject* params, PyObject* pyCallback);

	/** 收到baseappmgr决定将某个baseapp要求createEntityAnywhere的请求在本baseapp上执行 
		@param entityType	: entity的类别， entities.xml中的定义的。
		@param strInitData	: 这个entity被创建后应该给他初始化的一些数据， 需要使用pickle.loads解包.
		@param componentID	: 请求创建entity的baseapp的组件ID
	*/
	void onCreateEntityAnywhere(Network::Channel* pChannel, MemoryStream& s);

	/**
	baseapp 的createEntityAnywhere的回调
	*/
	void onCreateEntityAnywhereCallback(Network::Channel* pChannel, KBEngine::MemoryStream& s);
	void _onCreateEntityAnywhereCallback(Network::Channel* pChannel, CALLBACK_ID callbackID,
		std::string& entityType, ENTITY_ID eid, COMPONENT_ID componentID);

	/**
	在一个负载较低的baseapp上创建一个baseEntity
	*/
	bool createEntityRemotely(const char* entityType, COMPONENT_ID componentID, PyObject* params, PyObject* pyCallback);

	/** 收到baseappmgr决定将某个baseapp要求createEntityAnywhere的请求在本baseapp上执行
	@param entityType	: entity的类别， entities.xml中的定义的。
	@param strInitData	: 这个entity被创建后应该给他初始化的一些数据， 需要使用pickle.loads解包.
	@param componentID	: 请求创建entity的baseapp的组件ID
	*/
	void onCreateEntityRemotely(Network::Channel* pChannel, MemoryStream& s);

	/**
	baseapp 的createEntityAnywhere的回调
	*/
	void onCreateEntityRemotelyCallback(Network::Channel* pChannel, KBEngine::MemoryStream& s);
	void _onCreateEntityRemotelyCallback(Network::Channel* pChannel, CALLBACK_ID callbackID,
		std::string& entityType, ENTITY_ID eid, COMPONENT_ID componentID);

	/** 
		从db获取信息创建一个entity
	*/
	bool createEntityFromDBID(const char* entityType, DBID dbid, PyObject* pyCallback, const std::string& dbInterfaceName);

	/** 网络接口
		createEntityFromDBID的回调。
	*/
	void onCreateEntityFromDBIDCallback(Network::Channel* pChannel, KBEngine::MemoryStream& s);

	/** 
		从db获取信息创建一个entity
	*/
	bool createEntityAnywhereFromDBID(const char* entityType, DBID dbid, PyObject* pyCallback, const std::string& dbInterfaceName);

	/** 网络接口
		createEntityAnywhereFromDBID的回调。
	*/
	// 从baseappmgr查询用于创建实体的组件id回调
	void onGetCreateEntityAnywhereFromDBIDBestBaseappID(Network::Channel* pChannel, KBEngine::MemoryStream& s);

	/** 网络接口
		createEntityAnywhereFromDBID的回调。
	*/
	// 从数据库来的回调
	void onCreateEntityAnywhereFromDBIDCallback(Network::Channel* pChannel, KBEngine::MemoryStream& s);
	void onDBIDCreationForwardFailed(Network::Channel* pChannel, ENTITY_ID entityID, DBID dbid, CALLBACK_ID callbackID);

	// 请求在这个进程上创建这个entity
	void createEntityAnywhereFromDBIDOtherBaseapp(Network::Channel* pChannel, KBEngine::MemoryStream& s);

	// 创建完毕后的回调
	void onCreateEntityAnywhereFromDBIDOtherBaseappCallback(Network::Channel* pChannel, COMPONENT_ID createByBaseappID, 
							std::string entityType, ENTITY_ID createdEntityID, CALLBACK_ID callbackID, DBID dbid);
	
	/**
	从db获取信息创建一个entity
	*/
	bool createEntityRemotelyFromDBID(const char* entityType, DBID dbid, COMPONENT_ID createToComponentID,
		PyObject* pyCallback, const std::string& dbInterfaceName);

	/** 网络接口
	createEntityRemotelyFromDBID的回调。
	*/
	// 从数据库来的回调
	void onCreateEntityRemotelyFromDBIDCallback(Network::Channel* pChannel, KBEngine::MemoryStream& s);

	// 请求在这个进程上创建这个entity
	void createEntityRemotelyFromDBIDOtherBaseapp(Network::Channel* pChannel, KBEngine::MemoryStream& s);

	// 创建完毕后的回调
	void onCreateEntityRemotelyFromDBIDOtherBaseappCallback(Network::Channel* pChannel, COMPONENT_ID createByBaseappID,
		std::string entityType, ENTITY_ID createdEntityID, CALLBACK_ID callbackID, DBID dbid);

	/** 
		为一个baseEntity在指定的cell上创建一个cellEntity 
	*/
	void createCellEntity(EntityCallAbstract* createToCellEntityCall, Entity* pEntity);
	
	/** 网络接口
		createCellEntity失败的回调。
	*/
	void onCreateCellFailure(Network::Channel* pChannel, ENTITY_ID entityID);

	/**
		通过 Space 所在 BaseApp 转发 createCellEntity 请求。
		Forward createCellEntity through the BaseApp that owns the target Space.
	*/
	void forwardCreateCellEntityToOtherBaseapp(EntityCallAbstract* createToCellEntityCall, Entity* pEntity);
	void onForwardCreateCellEntity(Network::Channel* pChannel, MemoryStream& s);

	/** 网络接口
		createCellEntity的cell实体创建成功回调。
	*/
	void onEntityGetCell(Network::Channel* channel, MemoryStream& stream);

	/** 
		通知客户端创建一个proxy对应的实体 
	*/
	bool createClientProxies(Proxy* pEntity, Network::Channel* pChannel, bool reload = false,
		ENTITY_ID expectedPreviousProxyID = 0);

	/** 
		向dbmgr请求执行一个数据库命令
	*/
	static PyObject* __py_executeRawDatabaseCommand(PyObject* self, const script::Args& args);
	static Components::ComponentInfos* availableDBMgr();
	static Components::ComponentInfos* requireDBMgr();
	void onExecuteRawDatabaseCommandCB(Network::Channel* pChannel, KBEngine::MemoryStream& s);

	/** 网络接口
		dbmgr发送初始信息
		startID: 初始分配ENTITY_ID 段起始位置
		endID: 初始分配ENTITY_ID 段结束位置
		startGlobalOrder: 全局启动顺序 包括各种不同组件
		startGroupOrder: 组内启动顺序， 比如在所有baseapp中第几个启动。
		machineGroupOrder: 在machine中真实的组顺序, 提供底层在某些时候判断是否为第一个baseapp时使用
	*/
	void onDbmgrInitCompleted(Network::Channel* pChannel, 
		GAME_TIME gametime, ENTITY_ID startID, ENTITY_ID endID, COMPONENT_ORDER startGlobalOrder, 
		COMPONENT_ORDER startGroupOrder, const std::string& digest);

	/** 网络接口
		dbmgr广播global数据的改变
	*/
	void onBroadcastBaseAppDataChanged(Network::Channel* pChannel, KBEngine::MemoryStream& s);

	/** 网络接口
		注册将要登录的账号, 注册后则允许登录到此网关
	*/
	void registerPendingLogin(Network::Channel* pChannel, KBEngine::MemoryStream& s);

	/** 网络接口
		新用户请求登录到网关上
	*/
	void loginBaseapp(Network::Channel* pChannel, std::string& accountName, std::string& password);

	/** 网络接口
		到网关上登出，仅仅断开连接并触发实体的onClientDead，实体销毁由用户决定
	*/
	void logoutBaseapp(Network::Channel* pChannel, uint64 key, ENTITY_ID entityID);

	/**
		踢出一个Channel
	*/
	void kickChannel(Network::Channel* pChannel, SERVER_ERROR_CODE failedcode);

	/** 网络接口
		重新登录 快速与网关建立交互关系(前提是之前已经登录了， 
		之后断开在服务器判定该前端的Entity未超时销毁的前提下可以快速与服务器建立连接并达到操控该entity的目的)
	*/
	void reloginBaseapp(Network::Channel* pChannel, std::string& accountName, 
		std::string& password, uint64 key, ENTITY_ID entityID);

	/**
	   登录失败
	   @failedcode: 失败返回码 NETWORK_ERR_SRV_NO_READY:服务器没有准备好, 
									NETWORK_ERR_ILLEGAL_LOGIN:非法登录, 
									NETWORK_ERR_NAME_PASSWORD:用户名或者密码不正确
	*/
	void loginBaseappFailed(Network::Channel* pChannel, std::string& accountName, 
		SERVER_ERROR_CODE failedcode, bool relogin = false);

	/** 网络接口
		从dbmgr获取到账号Entity信息
	*/
	void onQueryAccountCBFromDbmgr(Network::Channel* pChannel, KBEngine::MemoryStream& s);
	
	/**
		客户端自身进入世界了
	*/
	void onClientEntityEnterWorld(Proxy* pEntity, COMPONENT_ID componentID);

	/** 网络接口
		entity收到远程call请求, 由某个app上的entityCall发起(只限与服务器内部使用， 客户端的entitycall调用方法走
		onRemoteCellMethodCallFromClient)
	*/
	void onEntityCall(Network::Channel* pChannel, KBEngine::MemoryStream& s);
	
	/** 网络接口
		client访问entity的cell方法
	*/
	void onRemoteCallCellMethodFromClient(Network::Channel* pChannel, KBEngine::MemoryStream& s);

	/** 网络接口
		client更新数据
	*/
	void onUpdateDataFromClient(Network::Channel* pChannel, KBEngine::MemoryStream& s);
	void onUpdateDataFromClientForControlledEntity(Network::Channel* pChannel, KBEngine::MemoryStream& s);


	/** 网络接口
		cellapp备份entity的cell数据
	*/
	void onBackupEntityCellData(Network::Channel* pChannel, KBEngine::MemoryStream& s);

	/** 网络接口
		cellapp writeToDB完成
	*/
	void onCellWriteToDBCompleted(Network::Channel* pChannel, KBEngine::MemoryStream& s);

	/** 网络接口
		cellapp转发entity消息给client
	*/
	void forwardMessageToClientFromCellapp(Network::Channel* pChannel, KBEngine::MemoryStream& s);

	/** 网络接口
		cellapp转发entity消息给某个baseEntity的cellEntity
	*/
	void forwardMessageToCellappFromCellapp(Network::Channel* pChannel, KBEngine::MemoryStream& s);
	
	/**
		获取游戏时间
	*/
	static PyObject* __py_gametime(PyObject* self, PyObject* args);

	/** 网络接口
		写entity到db回调
	*/
	void onWriteToDBCallback(Network::Channel* pChannel, ENTITY_ID eid, DBID entityDBID, 
		uint16 dbInterfaceIndex, CALLBACK_ID callbackID, bool success);

	/**
		增加proxices计数
	*/
	void incProxicesCount() { ++numProxices_; }

	/**
		减少proxices计数
	*/
	void decProxicesCount() { --numProxices_; }

	/**
		获得proxices计数
	*/
	int32 numProxices() const { return numProxices_; }

	/**
		获得numClients计数
	*/
	int32 numClients() { return this->networkInterface().numExtChannels(); }
	
	/** 
		请求充值
	*/
	static PyObject* __py_charge(PyObject* self, const script::Args& args);
	bool charge(std::string chargeID, DBID dbid, const std::string& datas, PyObject* pycallback);
	void onChargeCB(Network::Channel* pChannel, KBEngine::MemoryStream& s);

	/**
		hook entitycall call
	*/
	RemoteEntityMethod* createEntityCallCallEntityRemoteMethod(MethodDescription* pMethodDescription, EntityCall* pEntityCall);

	virtual void onHello(Network::Channel* pChannel, 
		const std::string& verInfo, 
		const std::string& scriptVerInfo, 
		const std::string& encryptedKey);

	// 引擎版本不匹配
	virtual void onVersionNotMatch(Network::Channel* pChannel);

	// 引擎脚本层版本不匹配
	virtual void onScriptVersionNotMatch(Network::Channel* pChannel);

	/** 网络接口
		请求在其他APP灾难恢复返回结果
	*/
	void onRequestRestoreCB(Network::Channel* pChannel, KBEngine::MemoryStream& s);
	void onCellRecoveryScope(Network::Channel* channel, MemoryStream& stream);
	void onCellProcessExit(Network::Channel* channel, COMPONENT_ID cid, uint64 process, uint32 ip, uint16 port);
	void onCellRunRevoked(Network::Channel* channel, COMPONENT_ID cid, uint64 process);
	void onCellRecoveryPeerProcess(Network::Channel* channel, uint64 process);
	bool hasConfirmedCellProcessExit(COMPONENT_ID cid, uint64 process) const;
	void onRecoveryCellBackup(Network::Channel* channel, MemoryStream& stream);
	void onStageRecoveryCellBackup(Network::Channel* channel, MemoryStream& stream);

	/**
		一个cell的entity都恢复完毕
	*/
	void onRestoreEntitiesOver(RestoreEntityHandler* pRestoreEntityHandler);

	/** 网络接口
		某个baseapp上的space恢复了cell， 判断当前baseapp是否有相关entity需要恢复cell
	*/
	void onRestoreSpaceCellFromOtherBaseapp(Network::Channel* pChannel, KBEngine::MemoryStream& s);

	/** 网络接口
		某个app请求查看该app
	*/
	virtual void lookApp(Network::Channel* pChannel);

	/** 网络接口
		客户端协议导出
	*/
	void importClientMessages(Network::Channel* pChannel);

	/** 网络接口
		客户端entitydef导出
	*/
	void importClientEntityDef(Network::Channel* pChannel);

	/**
		重新导入所有的脚本
	*/
	static PyObject* __py_reloadScript(PyObject* self, const script::Args& args);
	virtual void reloadScript(bool fullReload);
	virtual void onReloadScript(bool fullReload);

	/**
		获取进程是否正在关闭中
	*/
	static PyObject* __py_isShuttingDown(PyObject* self, PyObject* args);

	/**
		获取进程内部网络地址
	*/
	static PyObject* __py_address(PyObject* self, PyObject* args);

	/**
		通过dbid从数据库中删除一个实体

		从数据库删除实体， 如果实体不在线则可以直接删除回调返回true， 如果在线则回调返回的是entity的entitycall， 其他任何原因都返回false.
	*/
	static PyObject* __py_deleteEntityByDBID(PyObject* self, const script::Args& args);

	/** 网络接口
		通过dbid从数据库中删除一个实体的回调
	*/
	void deleteEntityByDBIDCB(Network::Channel* pChannel, KBEngine::MemoryStream& s);

	/**
		通过dbid查询一个实体是否从数据库检出

		如果实体在线回调返回baseentitycall，如果实体不在线则回调返回true，其他任何原因都返回false.
	*/
	static PyObject* __py_lookUpEntityByDBID(PyObject* self, const script::Args& args);

	/** 网络接口
		如果实体在线回调返回baseentitycall，如果实体不在线则回调返回true，其他任何原因都返回false.
	*/
	void lookUpEntityByDBIDCB(Network::Channel* pChannel, KBEngine::MemoryStream& s);

	/** 网络接口
		请求绑定email
	*/
	void reqAccountBindEmail(Network::Channel* pChannel, ENTITY_ID entityID, std::string& password, std::string& email);

	/** 网络接口
		请求绑定email, dbmgr返回结果
	*/
	void onReqAccountBindEmailCBFromDBMgr(Network::Channel* pChannel, ENTITY_ID entityID, std::string& accountName, std::string& email,
		SERVER_ERROR_CODE failedcode, std::string& code);

	/** 网络接口
		请求绑定email, baseappmgr返回需要找到loginapp的地址
	*/
	void onReqAccountBindEmailCBFromBaseappmgr(Network::Channel* pChannel, ENTITY_ID entityID, std::string& accountName, std::string& email,
		SERVER_ERROR_CODE failedcode, std::string& code, std::string& loginappCBHost, uint16 loginappCBPort);

	/** 网络接口
		请求绑定email
	*/
	void reqAccountNewPassword(Network::Channel* pChannel, ENTITY_ID entityID, std::string& oldpassworld, std::string& newpassword);

	void onReqAccountNewPasswordCB(Network::Channel* pChannel, ENTITY_ID entityID, std::string& accountName,
		SERVER_ERROR_CODE failedcode);

	uint32 flags() const { return flags_; }
	void flags(uint32 v) { flags_ = v; }
	void reqSetFlags(Network::Channel* pChannel, MemoryStream& s);
	static PyObject* __py_setFlags(PyObject* self, const script::Args& args);
	static PyObject* __py_getFlags(PyObject* self, PyObject* args);
	
protected:
	void handleDBIDQuery(Network::Channel* channel, MemoryStream& stream, const Network::MessageHandler* forward);
	void createFromForwardedDBID(Network::Channel* channel, MemoryStream& stream, const Network::MessageHandler& reply);

	using CellHandoffPeers = std::pair<COMPONENT_ID, COMPONENT_ID>;
	std::map<ENTITY_ID, CellHandoffPeers> cellHandoffs_;
	std::map<COMPONENT_ID, std::set<ENTITY_ID>> cellHandoffsByPeer_;
	void untrackCellHandoffPeers(ENTITY_ID id, const CellHandoffPeers& peers);
	uint64 nextCellHandoffRetry_ = 0;
	TimerHandle												loopCheckTimerHandle_;

	// globalBases
	GlobalDataClient*										pBaseAppData_;

	// 记录登录到服务器但还未处理完毕的账号
	PendingLoginMgr											pendingLoginMgr_;

	ForwardComponent_MessageBuffer							forward_messagebuffer_;

	// 备份存档相关
	KBEShared_ptr< Backuper >								pBackuper_;	
	KBEShared_ptr< Archiver >								pArchiver_;	

	int32													numProxices_;

	TelnetServer*											pTelnetServer_;

	std::vector< KBEShared_ptr< RestoreEntityHandler > >	pRestoreEntityHandlers_;
	struct CellLossSpace
	{
		std::vector<ENTITY_ID> routed;
		std::vector<ENTITY_ID> handoffs;
		bool managed = false;
	};
	struct LegacySpaceResult
	{
		COMPONENT_ID cellapp;
		ENTITY_ID entity;
		ENTITY_SCRIPT_UID type;
		bool destroyed;
	};
	struct CellLoss
	{
		uint64 session = 0;
		uint64 process = 0;
		uint64 managerSession = 0;
		SPACE_ID lastQueried = 0;
		std::map<SPACE_ID, CellLossSpace> pending;
		std::vector<std::pair<SPACE_ID, ENTITY_ID>> legacy;
		std::map<SPACE_ID, LegacySpaceResult> legacySpaces;
	};
	struct ConfirmedCellLoss
	{
		COMPONENT_ID lost;
		uint64 session;
		uint64 process;
		uint64 managerSession;
		SPACE_ID space;
		uint64 version;
		std::vector<ENTITY_ID> handoffs;
		std::vector<ENTITY_ID> routed;
		size_t lostReals = 0;
	};
	std::map<std::pair<COMPONENT_ID, uint64>, CellLoss> cellLosses_;
	std::map<std::pair<COMPONENT_ID, uint64>, uint64> recentCellProcessExits_;
	std::deque<ConfirmedCellLoss> confirmedCellLosses_;
	struct CellRecoveryStaging
	{
		CellRecovery::LostReal loss;
		std::vector<ENTITY_ID> entities;
		COMPONENT_ID target = 0;
		uint64 version = 0;
		uint64 targetProcess = 0;
		uint64 nextQuery = 0;
		size_t nextEntity = 0;
		size_t activating = 0;
		COMPONENT_ID lastTarget = 0;
		bool committed = false;
		bool mayInstall = false;
		bool replanning = false;
		enum class Retirement { None, Discard, Gone };
		Retirement retirement = Retirement::None;
		std::optional<CellRecovery::ShrinkPlan> shrink;
		struct Pending
		{
			uint64 session;
			uint64 retryAt;
			bool discarding = false;
		};
		struct Target
		{
			uint64 process = 0;
			bool unavailable = false;
			std::deque<ENTITY_ID> queued;
			std::map<ENTITY_ID, Pending> awaiting;
		};
		std::map<COMPONENT_ID, Target> targets;

		bool hasTarget(COMPONENT_ID cid) const { return shrink ? shrink->processes.count(cid) != 0 : target == cid; }
		void confirmTargetUnavailable(Target& queue)
		{
			queue.unavailable = true;
			if (committed && retirement == Retirement::None)
			{
				replanning = true;
				mayInstall = false;
			}
		}
		bool hasPendingInstall() const
		{
			return std::any_of(targets.begin(), targets.end(), [](const auto& peer) { return !peer.second.awaiting.empty(); });
		}
		void retire(Retirement state)
		{
			if (retirement == Retirement::None)
				nextEntity = 0;
			if (retirement != Retirement::Gone)
				retirement = state;
		}
	};
	using CellRecoveryGroup = std::pair<COMPONENT_ID, SPACE_ID>;
	std::map<CellRecoveryGroup, CellRecoveryStaging> cellRecoveryStaging_;
	CellRecoveryGroup lastStagingGroup_{};
	struct RecoveryActivation
	{
		CellRecovery::StageKey key;
		COMPONENT_ID target;
		uint64 targetProcess;
		uint64 session;
		uint64 managerSession;
		uint64 retryAt;
		bool discarding = false;
		bool resumingTeleport = false;
		bool spaceRemoved = false;
		bool targetExited = false;
	};
	std::map<ENTITY_ID, RecoveryActivation> recoveryActivations_;
	ENTITY_ID lastRecoveryActivation_ = 0;
	struct RecoveryPeer
	{
		Components::ComponentInfos component;
		uint64 process = 0;
	};
	struct CellProcess
	{
		uint64 session;
		uint64 instance;
		std::map<SPACE_ID, LegacySpaceResult> legacySpaces;
	};
	std::map<COMPONENT_ID, CellProcess> cellProcesses_;
	std::set<std::pair<COMPONENT_ID, uint64>> revokedCellApps_;
	std::map<COMPONENT_ID, RecoveryPeer> recoveryPeers_;
	std::map<uint64, std::set<ENTITY_ID>> pendingCellArchives_;
	std::map<std::pair<uint64, CellArchive::RequestID>, std::pair<uint64, ENTITY_ID>> cellArchiveDeadlines_;
	IDAllocate<CellArchive::RequestID> cellArchiveRequests_;
	std::unique_ptr<Network::EndPoint, void(*)(Network::EndPoint*)> recoveryEndpoint_{
		nullptr, Network::EndPoint::reclaimPoolObject};
	Network::Channel* recoveryChannel_ = nullptr;
	COMPONENT_ID recoveryPeer_ = 0;
	uint64 nextRecoveryConnect_ = 0;
	uint64 recoveryConnectDeadline_ = 0;
	std::pair<COMPONENT_ID, uint64> lastQueriedCellLoss_{};
	uint64 nextCellLossQuery_ = 0;
	uint64 heldCellRecoveryScopes_ = 0;
	uint64 confirmedRealLosses_ = 0;
	uint64 confirmedLossesWithBackup_ = 0;
	uint64 stagedCellRecoveryReceipts_ = 0;
	uint64 heldCellRecoveryScopes() const { return heldCellRecoveryScopes_; }
	uint64 confirmedRealLosses() const { return confirmedRealLosses_; }
	uint64 confirmedLossesWithBackup() const { return confirmedLossesWithBackup_; }
	uint64 pendingCellRecoveryPeers() const { return cellLosses_.size(); }
	uint64 stagedCellRecoveryReceipts() const { return stagedCellRecoveryReceipts_; }
	uint64 pendingRecoveryActivations() const { return recoveryActivations_.size(); }
	void queryCellRecoveryScopes();
	void processConfirmedCellLosses();
	void processCellRecoveryStaging();
	void processRecoveryActivations();
	void releaseRecoveryActivation(const CellRecovery::StageKey& key);
	void queueRecoveryPeer(COMPONENT_ID cid, const SpaceLayout::CellPeerRoute& address, uint64 process);
	uint64 cellProcessOn(const Network::Channel& channel) const;
	void reconnectRecoveryPeer();
	void cancelRecoveryConnection();
	void forgetRecoveryPeer(COMPONENT_ID cid);
	void deferCellLoss(Network::Channel& channel);
	void notifyCellAppDeath(const Network::Address& address);
	void restoreLegacyCellEntities(CellRecovery::LegacyRestoreSource source, const std::vector<ENTITY_ID>& ids,
		bool excludeTransfers, const std::map<SPACE_ID, LegacySpaceResult>& spaces = {});
	RestoreEntityHandler& legacyRestoreHandler(CellRecovery::LegacyRestoreSource source);

	TimerHandle												pResmgrTimerHandle_;

	InitProgressHandler*									pInitProgressHandler_;
	
	// APP的标志
	uint32													flags_;

	// 用于客户端动态导入entitydef协议
	Network::Bundle*										pBundleImportEntityDefDatas_;

	// 只扫描当前受背压的 Proxy，正常运行时不为所有客户端增加周期遍历成本。
	// Scan only currently backpressured proxies so healthy clients add no periodic traversal cost.
	std::set<ENTITY_ID>								volatileBackpressuredProxies_;
	uint64										volatileBackpressureSuppressions_;
	uint64										volatileBackpressureResumes_;
	uint64										volatileBackpressureEvaluations_;
	uint64										volatileBackpressureMaxPendingSegments_;
	uint64										volatileBackpressureMaxPendingBytes_;
	uint64										staleClientInputNoCellDrops_;
};

}

#endif // KBE_BASEAPP_H
