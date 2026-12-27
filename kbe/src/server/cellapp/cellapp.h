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

#ifndef KBE_CELLAPP_H
#define KBE_CELLAPP_H

#include "entity.h"
#include "spaces.h"
#include "cells.h"
#include "space_viewer.h"
#include "updatables.h"
#include "ghost_manager.h"
#include "witnessed_timeout_handler.h"
#include "network/endpoint.h"
#include "server/entity_app.h"
#include "server/forward_messagebuffer.h"
#include "server/cell_handoff.h"
#include "server/cell_run_lease.h"
#include "cell_handoff_snapshot.h"
#include "transfer_metrics.h"
#include "server/teleport_status.h"

#include <memory>
#include <set>
#include <tuple>
	
namespace KBEngine{

class TelnetServer;
class InitProgressHandler;

class Cellapp:	public EntityApp<Entity>, 
				public Singleton<Cellapp>
{
public:
	enum TimeOutType
	{
		TIMEOUT_LOADING_TICK = TIMEOUT_ENTITYAPP_MAX + 1
	};
	
	Cellapp(Network::EventDispatcher& dispatcher, 
		Network::NetworkInterface& ninterface, 
		COMPONENT_TYPE componentType,
		COMPONENT_ID componentID);

	~Cellapp();

	virtual bool installPyModules();
	virtual void onInstallPyModules();
	virtual bool uninstallPyModules();
	virtual Entity* onCreateEntity(PyObject* pyEntity, ScriptDefModule* sm, ENTITY_ID eid);
	
	bool run();
	
	virtual bool initializeWatcher();

	/**  
		相关处理接口 
	*/
	virtual void handleTimeout(TimerHandle handle, void * arg);
	virtual void handleGameTick();
	void onRemoveComponent(const Components::ComponentInfos* component) override;
	void onRegisterNewApp(Network::Channel* channel, int32 uid, std::string& username,
		COMPONENT_TYPE type, COMPONENT_ID cid, COMPONENT_ORDER globalOrder, COMPONENT_ORDER groupOrder,
		uint32 intIP, uint16 intPort, uint32 extIP, uint16 extPort, std::string& extAddress) override;

	/**  
		初始化相关接口 
	*/
	bool initializeBegin();
	bool initializeEnd();
	void finalise();

	virtual ShutdownHandler::CAN_SHUTDOWN_STATE canShutdown();
	virtual void onShutdown(bool first);

	void destroyObjPool();

	float _getLoad() const { return getLoad(); }
	virtual void onUpdateLoad();
	bool spacePartitioningEnabled() const;
	bool spacePartitioningConfirmed() const
	{
		return spacePartitioningConfirmed_ && runLease_.granted();
	}
	void markReadyForRestore() { readyForRestore_ = true; }
	bool canRegisterWith(COMPONENT_TYPE type) override;
	bool confirmSpacePartitioningMode(Network::Channel* pChannel);
	void onCellRunLease(Network::Channel* channel, uint64 process, uint64 request);
	void onCellRunRevoked(Network::Channel* channel, COMPONENT_ID cid, uint64 process);
	void onSpacePartitioningMode(Network::Channel* pChannel, COMPONENT_ID managerID,
		uint8 mode, bool accepted, bool autoHandoff, float handoffMargin);
	bool autoCellHandoffEnabled() const { return autoCellHandoffEnabled_ && spacePartitioningConfirmed_; }
	float cellHandoffMargin() const { return cellHandoffMargin_; }
	void considerAutoCellHandoff(Space& space, Entity& entity);
	bool hasUnreleasedCellHandoff(SPACE_ID space, uint64 layoutVersion, COMPONENT_ID target = 0) const;
	bool hasUnfinishedIncomingCellHandoff(SPACE_ID space, uint64 layoutVersion, COMPONENT_ID source);
	void onSpaceLayout(Network::Channel* pChannel, MemoryStream& stream);
	void reqStageRecoveryCellBackup(Network::Channel* channel, MemoryStream& stream);
	void discardStagedRecoveryBackups(SPACE_ID space, uint64 version) { stagedRecoveryBackups_.erase(space, version); }
	bool takeRecoveryInstallBudget(size_t bytes);
	bool takeRecoveryActivationBudget() { return recoveryActivationsThisTick_ < 8 && ++recoveryActivationsThisTick_; }
	void onBoundaryGhost(Network::Channel* pChannel, MemoryStream& stream);
	bool sendSpaceLayout(const SpaceLayout::Packet& packet);
	bool sendSpaceLayout(const SpaceLayout::Packet& packet, Network::Channel* channel);
	void requestSpaceLayoutShutdown(Space& space);
	bool publishSpaceResources(const Space& space, SpaceLayout::Resources resources);
	void publishSpaceData(Space& space, const std::string& key,
		const std::string& value, bool deleted);
	static PyObject* __py_setSpaceLayout(PyObject* self, const script::Args& args);
	static PyObject* __py_moveSpaceBoundary(PyObject* self, const script::Args& args);
	static PyObject* __py_getSpaceLayout(PyObject* self, const script::Args& args);
	static PyObject* __py_cellForPosition(PyObject* self, const script::Args& args);
	static PyObject* __py_requestCellHandoff(PyObject* self, const script::Args& args);
	void onCellHandoff(Network::Channel* channel, MemoryStream& stream);
	void reqCellHandoff(Network::Channel* channel, MemoryStream& stream);
	void checkCellHandoffSnapshot(Network::Channel* channel, MemoryStream& stream);
	void onCellHandoffCopies(Network::Channel* channel, MemoryStream& stream);
	void onCellProcessExit(Network::Channel* channel, COMPONENT_ID cid, uint64 process);
	void reconcileLostPeerCellHandoffs(COMPONENT_ID lost, uint64 process, SPACE_ID space = 0, uint64 version = 0);
	uint64 staleClientInputEntityDrops() const { return staleClientInputEntityDrops_; }
	uint64 staleControlledClientInputEntityDrops() const { return staleControlledClientInputEntityDrops_; }

	/**  网络接口
		dbmgr告知已经启动的其他baseapp或者cellapp的地址
		当前app需要主动的去与他们建立连接
	*/
	virtual void onGetEntityAppFromDbmgr(Network::Channel* pChannel, 
							int32 uid, 
							std::string& username, 
							COMPONENT_TYPE componentType, COMPONENT_ID componentID, COMPONENT_ORDER globalorderID, COMPONENT_ORDER grouporderID,
							uint32 intaddr, uint16 intport, uint32 extaddr, uint16 extport, std::string& extaddrEx);

	/**  
		创建一个entity 
	*/
	static PyObject* __py_createEntity(PyObject* self, const script::Args& args);

	/** 
		向dbmgr请求执行一个数据库命令
	*/
	static PyObject* __py_executeRawDatabaseCommand(PyObject* self, const script::Args& args);
	void executeRawDatabaseCommand(const char* datas, uint32 size, PyObject* pycallback, ENTITY_ID eid, const std::string& dbInterfaceName);
	void onExecuteRawDatabaseCommandCB(Network::Channel* pChannel, KBEngine::MemoryStream& s);

	/** 网络接口
		dbmgr发送初始信息
		startID: 初始分配ENTITY_ID 段起始位置
		endID: 初始分配ENTITY_ID 段结束位置
		startGlobalOrder: 全局启动顺序 包括各种不同组件
		startGroupOrder: 组内启动顺序， 比如在所有baseapp中第几个启动。
		machineGroupOrder: 在machine中真实的组顺序, 提供底层在某些时候判断是否为第一个cellapp时使用
	*/
	void onDbmgrInitCompleted(Network::Channel* pChannel, GAME_TIME gametime, 
		ENTITY_ID startID, ENTITY_ID endID, COMPONENT_ORDER startGlobalOrder, COMPONENT_ORDER startGroupOrder, 
		const std::string& digest);

	/** 网络接口
		dbmgr广播global数据的改变
	*/
	void onBroadcastCellAppDataChanged(Network::Channel* pChannel, KBEngine::MemoryStream& s);

	/** 网络接口
		baseEntity请求创建在一个新的space中
	*/
	void onCreateCellEntityInNewSpaceFromBaseapp(Network::Channel* pChannel, KBEngine::MemoryStream& s);
	void completeNewSpaceCellCreation(Entity& entity, SPACE_ID spaceID, PyObject* attributes, bool restore);

	/** 网络接口
		baseEntity请求创建在一个新的space中
	*/
	void onRestoreSpaceInCellFromBaseapp(Network::Channel* pChannel, KBEngine::MemoryStream& s);
	
	/** 网络接口
	工具请求改变space查看器（含添加和删除功能）
	如果是请求更新并且服务器上不存在该地址的查看器则自动创建，如果是删除则明确给出删除要求
	*/
	void setSpaceViewer(Network::Channel* pChannel, MemoryStream& s);

	/** 网络接口
		其他APP请求在此灾难恢复
	*/
	void requestRestore(Network::Channel* pChannel, KBEngine::MemoryStream& s);

	/** 网络接口
		baseapp请求在这个cellapp上创建一个entity
	*/
	void onCreateCellEntityFromBaseapp(Network::Channel* pChannel, KBEngine::MemoryStream& s);
	void _onCreateCellEntityFromBaseapp(std::string& entityType, ENTITY_ID createToEntityID, ENTITY_ID entityID, 
		MemoryStream* pCellData, bool hasClient, bool inRescore, COMPONENT_ID componentID, SPACE_ID spaceID);

	/** 网络接口
		销毁某个cellEntity
	*/
	void onDestroyCellEntityFromBaseapp(Network::Channel* pChannel, ENTITY_ID eid);

	/** 网络接口
		entity收到远程call请求, 由某个app上的entitycall发起
	*/
	void onEntityCall(Network::Channel* pChannel, KBEngine::MemoryStream& s);
	
	/** 网络接口
		client访问entity的cell方法由baseapp转发
	*/
	void onRemoteCallMethodFromClient(Network::Channel* pChannel, KBEngine::MemoryStream& s);

	/** 网络接口
		client更新数据
	*/
	void onUpdateDataFromClient(Network::Channel* pChannel, KBEngine::MemoryStream& s);
	void onUpdateDataFromClientForControlledEntity(Network::Channel* pChannel, KBEngine::MemoryStream& s);
	void setWitnessVolatileUpdatesEnabled(Network::Channel* pChannel, ENTITY_ID entityID, uint8 enabled);
	uint64 staleWitnessVolatileControlDrops() const { return staleWitnessVolatileControlDrops_; }

	/** 网络接口
		real请求更新属性到ghost
	*/
	void onUpdateGhostPropertys(Network::Channel* pChannel, KBEngine::MemoryStream& s);
	
	/** 网络接口
		ghost请求调用def方法real
	*/
	void onRemoteRealMethodCall(Network::Channel* pChannel, KBEngine::MemoryStream& s);

	/** 网络接口
		real请求更新属性到ghost
	*/
	void onUpdateGhostVolatileData(Network::Channel* pChannel, KBEngine::MemoryStream& s);

	/** 网络接口
		base请求获取celldata
	*/
	void reqBackupEntityCellData(Network::Channel* pChannel, KBEngine::MemoryStream& s);
	void reqRecoveryCellBackup(Network::Channel* channel, MemoryStream& stream);

	/** 网络接口
		base请求获取WriteToDB
	*/
	void reqWriteToDBFromBaseapp(Network::Channel* pChannel, KBEngine::MemoryStream& s);

	/** 网络接口
		客户端直接发送消息给cell实体
	*/
	void forwardEntityMessageToCellappFromClient(Network::Channel* pChannel, MemoryStream& s);

	/**
		获取游戏时间
	*/
	static PyObject* __py_gametime(PyObject* self, PyObject* args);

	/**
		添加与删除一个Updatable对象
	*/
	bool addUpdatable(Updatable* pObject);
	bool removeUpdatable(Updatable* pObject);

	/**
		hook entitycallcall
	*/
	RemoteEntityMethod* createEntityCallCallEntityRemoteMethod(MethodDescription* pMethodDescription, EntityCall* pEntityCall);

	/** 网络接口
		某个app请求查看该app
	*/
	virtual void lookApp(Network::Channel* pChannel);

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

	WitnessedTimeoutHandler	* pWitnessedTimeoutHandler(){ return pWitnessedTimeoutHandler_; }

	/**
		网络接口
		另一个cellapp的entity要teleport到本cellapp上的space中
	*/
	void reqTeleportToCellApp(Network::Channel* pChannel, MemoryStream& s);
	void reqTeleportToCellAppCB(Network::Channel* pChannel, MemoryStream& s);
	void reqTeleportToCellAppCheck(Network::Channel* pChannel, MemoryStream& s);
	void reqTeleportToCellAppPrepare(Network::Channel* pChannel, MemoryStream& s);
	void reqTeleportToCellAppOver(Network::Channel* pChannel, MemoryStream& s);
	void onLocalTeleportResult(Network::Channel* channel, ENTITY_ID id, uint64 sequence, uint64 process, uint8 committed);
	bool prepareLocalTeleport(Entity& entity, SPACE_ID target, const Position3D& pos, const Direction3D& dir,
		const Entity& nearby);
	bool hasPendingLocalTeleport(ENTITY_ID id) const;
	bool deferLocalTeleportDestroy(ENTITY_ID id);
	void forgetLocalTeleport(ENTITY_ID id);
	void onTeleportDispatchPermission(Network::Channel* channel, MemoryStream& stream);
	void onTeleportPeerProcess(Network::Channel* channel, uint64 process);
	bool requestTeleportDispatch(Entity& entity, EntityCall& destination, const Position3D& pos,
		const Direction3D& dir);
	void trackTeleportSource(Entity& entity, COMPONENT_ID target, uint64 session, MemoryStream& snapshot);
	TransferMetrics& teleportMetrics() { return teleportMetrics_; }
	bool deferTeleportWitness(Entity& entity, Network::Channel* base);

	/**
		获取和设置ghost管理器
	*/
	void pGhostManager(GhostManager* v){ pGhostManager_ = v; }
	GhostManager* pGhostManager() const{ return pGhostManager_; }

	ArraySize spaceSize() const { return (ArraySize)Spaces::size(); }

	/** 
		射线 
	*/
	int raycast(SPACE_ID spaceID, int layer, const Position3D& start, const Position3D& end, std::vector<Position3D>& hitPos);
	static PyObject* __py_raycast(PyObject* self, const script::Args& args);

	uint32 flags() const { return flags_; }
	void flags(uint32 v) { flags_ = v; }
	void reqSetFlags(Network::Channel* pChannel, MemoryStream& s);
	static PyObject* __py_setFlags(PyObject* self, const script::Args& args);
	static PyObject* __py_getFlags(PyObject* self, PyObject* args);

protected:
	struct CellCreationBackup
	{
		uint64 sequence = 0;
		uint64 session = 0;
		CellRecovery::BackupDigest digest{};
	};
	bool publishCreatedCell(Entity& entity, Network::Channel& channel, SPACE_ID space, CellCreationBackup* creation = nullptr);
	void refreshCreatedCellBackup(Entity& entity, SPACE_ID space, const CellCreationBackup& creation);
	struct OutgoingCellHandoff;
	void processCellHandoffs();
	bool beginCellHandoff(ENTITY_ID id, bool automatic);
	void dispatchCellHandoff(Entity& entity, OutgoingCellHandoff& pending);
	void sendCellHandoffCopies(Network::Channel& target, ENTITY_ID id, CellHandoff::CopyAction action,
		const OutgoingCellHandoff& pending);
	void cancelCellHandoffCopies(ENTITY_ID id, const OutgoingCellHandoff& pending);
	void releaseCellHandoffSource(Entity& entity, const CellHandoff::Route& route, uint64 session);
	void restoreCellHandoffSource(Entity& entity, OutgoingCellHandoff& pending);
	void retryCellHandoffMessages();
	void onPeerCellHandoff(Network::Channel& channel, ENTITY_ID id, uint8 action,
		const CellHandoff::Route& route, const CellHandoff::PeerProcesses& processes);
	void finishPeerCellHandoff(ENTITY_ID id, const CellHandoff::Route& route);
	bool hasPendingPeerCellHandoff(COMPONENT_ID peer) const;
	uint64 queryCellPeerProcess(Network::Channel& channel);
	void sendRecoveryPeerProcess(Network::Channel& channel);
	void retryTeleports();
	void retryLocalTeleports();
	void restoreTeleportSource(ENTITY_ID id, COMPONENT_ID target, uint64 epoch);
	struct PendingTeleportDispatch
	{
		TeleportStatus::Dispatch route;
		ENTITY_ID targetEntity = 0;
		COMPONENT_ID base = 0;
		uint64 baseSession = 0;
		uint64 targetSession = 0;
		uint64 deadline = 0;
		Position3D pos;
		Direction3D dir;
	};
	std::map<ENTITY_ID, PendingTeleportDispatch> pendingTeleportDispatches_;
	struct TeleportPeer
	{
		uint64 session = 0;
		uint64 process = 0;
		uint64 queryAt = 0;
	};
	std::map<COMPONENT_ID, TeleportPeer> teleportPeers_;
	void sendPendingTeleportDispatch(ENTITY_ID id, PendingTeleportDispatch& pending);
	void cancelTeleportDispatch(Entity& entity, const PendingTeleportDispatch& pending);
	// 指标必须比所有在途记录活得更久。
	TransferMetrics teleportMetrics_;
	TransferMetrics handoffMetrics_;
	struct OutgoingTeleport
	{
		TransferMeasurement measurement;
		COMPONENT_ID target = 0;
		COMPONENT_ID base = 0;
		uint64 epoch = 0;
		uint64 session = 0;
		uint64 checkAt = 0;
		MemoryStream snapshot;
		bool restored = false;
	};
	std::map<ENTITY_ID, std::unique_ptr<OutgoingTeleport>> outgoingTeleports_;
	struct StagedCellTransfer
	{
		MemoryStream::SmartPoolObjectPtr snapshot;
		MemoryStream::SmartPoolObjectPtr backup;
		CellRecovery::BackupDigest digest{};
	};
	void stageCellTransfer(Space& space, const MemoryStream& stream, size_t offset, size_t backupLength,
		StagedCellTransfer& transfer);
	void releaseStagedCellTransfer(SPACE_ID space, const StagedCellTransfer& transfer);
	size_t stagedCellTransferBytes_ = 0;
	struct IncomingTeleport
	{
		COMPONENT_ID base = 0;
		COMPONENT_ID source = 0;
		uint64 epoch = 0;
		uint64 sourceProcess = 0;
		SPACE_ID origin = 0;
		SPACE_ID space = 0;
		ENTITY_ID nearby = 0;
		ENTITY_SCRIPT_UID type = 0;
		Position3D pos;
		Direction3D dir;
		StagedCellTransfer transfer;
		bool snapshotValidated = false;
	};
	void stageIncomingTeleport(Network::Channel& source, MemoryStream& stream, ENTITY_ID id,
		IncomingTeleport&& incoming);
	bool activateIncomingTeleport(ENTITY_ID id, IncomingTeleport& incoming, Network::Channel& base);
	std::map<ENTITY_ID, IncomingTeleport> incomingTeleports_;
	IncomingTeleport takeIncomingTeleport(std::map<ENTITY_ID, IncomingTeleport>::iterator entry);
	struct LocalTeleport
	{
		COMPONENT_ID base = 0;
		TeleportStatus::LocalRoute route;
		ENTITY_ID nearby = 0;
		Position3D pos;
		Direction3D dir;
		uint64 retryAt = 0;
		MemoryStream::SmartPoolObjectPtr snapshot;
		CellRecovery::BackupDigest digest{};
		bool destroy = false;
		TransferMeasurement measurement;
	};
	void sendLocalTeleport(ENTITY_ID id, LocalTeleport& pending);
	std::map<ENTITY_ID, LocalTeleport> localTeleports_;
	ENTITY_ID lastLocalTeleportRetry_ = 0;
	uint64 nextLocalTeleportSequence_ = 0;
	// 源 Cell 确认前，即使目标实体已离开，也要能答复本轮传送结果。
	using CellOnlyTeleport = std::tuple<COMPONENT_ID, ENTITY_ID, uint64>;
	std::map<CellOnlyTeleport, uint64> acceptedCellOnlyTeleports_;
	uint64 nextTeleportRetry_ = 0;
	std::set<ENTITY_ID> pendingCellHandoffs_;
	std::set<ENTITY_ID> pendingAutoCellHandoffs_;
	bool autoCellHandoffEnabled_ = false;
	float cellHandoffMargin_ = 0.f;
	struct OutgoingCellHandoff
	{
		TransferMeasurement measurement;
		CellHandoff::Route route;
		CellHandoff::PeerProcesses processes;
		COMPONENT_ID base = 0;
		uint64 session = 0;
		uint64 checkAt = 0;
		uint64 copyGeneration = 0;
		uint64 copyExpiresAt = 0;
		CellHandoff::CopyPeers copyPeers;
		MemoryStream snapshot;
		bool automatic = false;
		bool copiesGranted = false;
		bool dispatched = false;
		bool unsent = false;
		bool released = false;
	};
	struct IncomingPeerCellHandoff
	{
		CellHandoff::Route route;
		CellHandoff::PeerProcesses processes;
	};
	CellHandoff::CopyBudget handoffCopyBudget_;
	std::map<ENTITY_ID, std::unique_ptr<OutgoingCellHandoff>> outgoingCellHandoffs_;
	struct ReservedCellHandoffCopies
	{
		CellHandoff::CopyRequest request;
		uint64 session;
		uint64 expiresAt;
		std::unique_ptr<CellHandoff::CopyReservation> copies;
	};
	std::map<ENTITY_ID, ReservedCellHandoffCopies> reservedCellHandoffCopies_;
	struct AdmittedCellHandoff
	{
		CellHandoff::Route route;
		COMPONENT_ID base;
		Position3D pos;
		Direction3D dir;
		StagedCellTransfer transfer;
		std::unique_ptr<CellHandoff::CopyReservation> copies;
		EntityPtr ghost;
		std::shared_ptr<Entity::PreparedCellHandoff> prepared;
	};
	std::map<ENTITY_ID, AdmittedCellHandoff> admittedCellHandoffs_;
	std::map<ENTITY_ID, IncomingPeerCellHandoff> incomingPeerCellHandoffs_;
	uint64 nextCellHandoffStartRetry_ = 0;
	void queueCellPeerReconnect(const Components::ComponentInfos& peer, uint64 process = 0);
	void queueLayoutPeerConnections(const SpaceLayout::Packet& packet, COMPONENT_ID only = 0);
	void reportLayoutPresence(Space& space);
	void updateCellPeerConnections();

	struct DisconnectedCellPeer
	{
		Components::ComponentInfos component;
		uint64 process = 0;
	};
	std::map<COMPONENT_ID, DisconnectedCellPeer> disconnectedCellPeers_;
	std::unique_ptr<Network::EndPoint, decltype(&Network::EndPoint::reclaimPoolObject)>
		reconnectingEndpoint_{nullptr, &Network::EndPoint::reclaimPoolObject};
	COMPONENT_ID reconnectingPeer_ = 0;
	uint64 reconnectDeadline_ = 0;
	uint64 nextCellPeerAttempt_ = 0;

	// cellAppData
	GlobalDataClient*					pCellAppData_;

	ForwardComponent_MessageBuffer		forward_messagebuffer_;

	Updatables							updatables_;

	// 所有的cell
	Cells								cells_;

	TelnetServer*						pTelnetServer_;

	WitnessedTimeoutHandler	*			pWitnessedTimeoutHandler_;

	GhostManager*						pGhostManager_;
	
	// APP的标志
	uint32								flags_;

	// 通过工具查看space
	SpaceViewers						spaceViewers_;

	InitProgressHandler*				pInitProgressHandler_;

	// BaseApp 控制消息可能晚于 Cell 迁移目标生命周期；计数该正常竞态，避免放大为错误日志。
	uint64								staleWitnessVolatileControlDrops_;

	// 客户端易变移动可能在迁移后到达旧 Cell；先验证 BaseApp 来源，再计数该生命周期竞态。
	uint64								staleClientInputEntityDrops_;
	uint64								staleControlledClientInputEntityDrops_;
	uint8								spacePartitioningMode_;
	bool								spacePartitioningConfirmed_;
	bool								spacePartitioningRejected_;
	uint64								spacePartitioningRequestTime_;
	CellRecovery::CellRunLease			runLease_;
	bool						readyForRestore_ = false;
	std::set<std::pair<COMPONENT_ID, uint64>>	revokedCellApps_;
	void updateRunLease();
	void checkRunLease() const;
	[[noreturn]] void stopForLostRunLease(const char* reason) const;
	bool acceptsBeforeRunLease(Network::MessageID message) const;
	CellRecovery::StagedBackups			stagedRecoveryBackups_;
	size_t recoveryInstallsThisTick_ = 0;
	size_t recoveryBytesThisTick_ = 0;
	size_t recoveryActivationsThisTick_ = 0;
	uint64 stagedRecoveryBackups() const { return stagedRecoveryBackups_.size(); }
};

}

#endif // KBE_CELLAPP_H
