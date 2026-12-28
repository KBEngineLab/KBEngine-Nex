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



#ifndef KBE_BASE_ENTITY_H
#define KBE_BASE_ENTITY_H
	
#include "profile.h"
#include "common/common.h"
#include "helper/debug_helper.h"
#include "pyscript/math.h"
#include "pyscript/scriptobject.h"
#include "entitydef/datatypes.h"	
#include "entitydef/entitydef.h"	
#include "entitydef/scriptdef_module.h"
#include "entitydef/entity_macro.h"	
#include "entitydef/entity_component.h"
#include "server/script_timers.h"		
#include "server/cell_archive.h"
#include "server/cell_handoff.h"
#include "server/cell_recovery.h"
#include "server/teleport_status.h"
#include <optional>
	
namespace KBEngine{

class EntityCall;
class EntityMessagesForwardCellappHandler;
class BaseMessagesForwardClientHandler;

namespace Network
{
class Channel;
}


class Entity : public script::ScriptObject
{
	/** 子类化 将一些py操作填充进派生类 */
	BASE_SCRIPT_HREADER(Entity, ScriptObject)
	ENTITY_HEADER(Entity)
public:
	static PyObject* __py_pyRegisterEvent(PyObject* self, const script::Args& args);
	static PyObject* __py_pyDeregisterEvent(PyObject* self, const script::Args& args);
	static PyObject* __py_pyFireEvent(PyObject* self, const script::Args& args);

	Entity(ENTITY_ID id, const ScriptDefModule* pScriptModule,
		PyTypeObject* pyType = getScriptType(), bool isInitialised = true);
	~Entity();

	/** 
		是否存储数据库 
	*/
	INLINE bool hasDB() const;
	INLINE void hasDB(bool has);

	/** 
		数据库关联ID
	*/
	INLINE DBID dbid() const;
	INLINE void dbid(uint16 dbInterfaceIndex, DBID id);
	DECLARE_PY_GET_MOTHOD(pyGetDBID);

	/**
	数据库关联名称
	*/
	INLINE uint16 dbInterfaceIndex() const;
	DECLARE_PY_GET_MOTHOD(pyGetDBInterfaceName);

	/** 
		销毁cell部分的实体 
	*/
	bool destroyCellEntity(void);

	PyObject* pyDestroyCellEntity();
	
	/** 
		脚本获取entitycall 
	*/
	DECLARE_PY_GET_MOTHOD(pyGetCellEntityCall);

	EntityCall* cellEntityCall(void) const;

	void cellEntityCall(EntityCall* entitycall);
	
	/** 
		脚本获取entitycall 
	*/
	DECLARE_PY_GET_MOTHOD(pyGetClientEntityCall);

	EntityCall* clientEntityCall() const;

	void clientEntityCall(EntityCall* entitycall);

	/**
		是否创建过space
	*/
	INLINE bool isCreatedSpace();

	/** 
		cellData部分 
	*/
	bool installCellDataAttr(PyObject* dictData = NULL, bool installpy = true);

	void createCellData(void);

	void destroyCellData(void);

	bool addPersistentsDataToStream(uint32 flags, MemoryStream* s);

	PyObject* createCellDataDict(uint32 flags);

	INLINE PyObject* getCellData(void) const;
	
	INLINE bool creatingCell(void) const;

	/**
		请求cell部分将entity的celldata更新一份过来
	*/
	void reqBackupCellData();
	
	/** 
		写备份信息到流
	*/
	void writeBackupData(MemoryStream* s);
	void onBackup();

	/** 
		写存档信息到流
	*/
	void writeArchiveData(MemoryStream* s);

	/** 
		将要保存到数据库之前的通知 
	*/
	void onWriteToDB();
	void archiveToDB();
	void onCellArchiveReply(Network::Channel& channel, const CellArchive::Reply& reply, MemoryStream& stream);
	void cancelCellArchive(uint64 session, CellArchive::RequestID request = 0);
	void onWriteToDBCallback(ENTITY_ID eid, DBID entityDBID, uint16 dbInterfaceIndex,
		CALLBACK_ID callbackID, int8 shouldAutoLoad, bool success);

	/** 网络接口
		entity第一次写数据库由dbmgr返回的dbid
	*/
	void onGetDBID(Network::Channel* pChannel, DBID dbid);

	/** 
		创建cell失败回调 
	*/
	void onCreateCellFailure(void);

	/** 
		创建cell成功回调 
	*/
	void onGetCell(Network::Channel* pChannel, COMPONENT_ID componentID);
	bool acceptInitialCellBackup(Network::Channel& channel, SPACE_ID space, uint64 creation, MemoryStream& stream);
	void refreshInitialCellBackup(Network::Channel& channel, SPACE_ID space, uint64 creation, MemoryStream& stream);

	/** 
		丢失cell了的通知 
	*/
	void onLoseCell(Network::Channel* pChannel, MemoryStream& s);

	/** 
		当cellapp意外终止后， baseapp如果能找到合适的cellapp则将其恢复后
		会调用此方法
	*/
	void onRestore();

	/** 
		备份cell数据
	*/
	void onBackupCellData(Network::Channel* pChannel, MemoryStream& s);

	/** 
		客户端丢失 
	*/
	void onClientDeath();

	/** 网络接口
		远程呼叫本entity的方法 
	*/
	void onRemoteMethodCall(Network::Channel* pChannel, MemoryStream& s);

	/** 
		销毁这个entity 
	*/
	void onDestroy(bool callScript);

	/** 
		为一个baseEntity在指定的cell上创建一个cellEntity 
	*/
	PyObject* createCellEntity(PyObject*);
	
	/** 
		为一个baseEntity在指定的cell上还原一个cellEntity 
	*/
	void restoreCell(EntityCallAbstract* cellEntityCall, COMPONENT_ID lostCell = 0);
	INLINE bool inRestore();

	/** 
		创建一个cellEntity在一个新的space上 
	*/
	PyObject* createCellEntityInNewSpace(PyObject*);

	/** 网络接口
		客户端直接发送消息给cell实体
	*/
	void forwardEntityMessageToCellappFromClient(Network::Channel* pChannel, MemoryStream& s);
	Network::Channel* cellChannelForClientInput();
	
	/**
		发送消息到cellapp上
	*/
	void sendToCellapp(Network::Bundle* pBundle);
	void sendToCellapp(Network::Channel* pChannel, Network::Bundle* pBundle);

	/**
		传送回调
	*/
	void onTeleportCB(Network::Channel* pChannel, SPACE_ID spaceID, bool fromCellTeleport);  
	void onLocalTeleport(Network::Channel* channel, MemoryStream& stream);
	void onMigrationCellappReserve(Network::Channel* channel, MemoryStream& stream);
	void onTeleportFailure();  
	void onTeleportSuccess(SPACE_ID spaceID);

	/** 网络接口
		entity请求迁移到另一个cellapp上的过程开始和结束。
	*/
	void onMigrationCellappStart(Network::Channel* pChannel, MemoryStream& stream);
	void onMigrationCellappEnd(Network::Channel* pChannel, MemoryStream& stream);
	void onMigrationCellappPrepared(Network::Channel* channel, MemoryStream& stream);
	void onCellHandoff(Network::Channel* channel, MemoryStream& stream);
	bool retryCellHandoff();
	void onMigrationCellappOver(COMPONENT_ID sourceCellAppID, COMPONENT_ID targetCellAppID);
	void commitMigrationCellapp(COMPONENT_ID sourceCellAppID, COMPONENT_ID targetCellAppID,
		Network::Channel* channel = nullptr, std::unique_ptr<CellRecovery::CellBackup> backup = {},
		PyObject* cellData = nullptr);
	
	/**
		设置获取是否自动存档
	*/
	INLINE int8 shouldAutoArchive() const;
	INLINE void shouldAutoArchive(int8 v);
	DECLARE_PY_GETSET_MOTHOD(pyGetShouldAutoArchive, pySetShouldAutoArchive);

	/**
		设置获取是否自动备份
	*/
	INLINE int8 shouldAutoBackup() const;
	INLINE void shouldAutoBackup(int8 v);
	DECLARE_PY_GETSET_MOTHOD(pyGetShouldAutoBackup, pySetShouldAutoBackup);

	/**
		cellapp宕了
	*/
	void onCellAppDeath(bool preserveRoutingEpoch = false);
	uint64 teleportSourceEpoch(COMPONENT_ID cid, SPACE_ID space, uint64 process = 0) const;
	uint64 teleportSourceProcess() const { return migrationSourceProcess_; }
	void confirmTeleportPeerExit(COMPONENT_ID cid, uint64 process);
	void onLegacyTeleportSourceScope(COMPONENT_ID cid, SPACE_ID space, uint64 process);
	bool prepareLegacyTeleportRecovery(const CellRecovery::LostReal& loss);
	void onLegacyRestoreSpaceMissing();
	bool hasPendingCellTransfer() const
	{
		return cellHandoffAction_ != CellHandoff::NONE || migrationEpoch_ != 0;
	}
	bool hasCellHandoffWith(COMPONENT_ID cid) const
	{
		return cellHandoffAction_ != CellHandoff::NONE &&
			(cellHandoffRoute_.source == cid || cellHandoffRoute_.target == cid);
	}
	bool deferCellHandoffClientMessage(Network::Channel* sender, Network::Channel* client,
		const MemoryStream& stream);
	void onPartitionCellLost(const CellRecovery::LostReal& loss);
	void onCellTransferSpaceRemoved(COMPONENT_ID cid, SPACE_ID space);
	bool markPartitionRealLost(const CellRecovery::LostReal& loss);
	bool isLostPartitionReal(const CellRecovery::LostReal& expected) const;
	void loseCell();
	const std::vector<uint8>* partitionRecoveryCellData(const CellRecovery::LostReal& expected) const;
	uint64 recoveryCellBackupProcess(COMPONENT_ID cell) const;
	void partitionRecoveryPosition(float& x, float& z) const;
	bool routeRecoveredCell(const CellRecovery::LostReal& expected, const Network::Channel& target, uint64 targetProcess);
	bool partitionRestorePending() const { return partitionRestorePending_; }
	void finishPartitionRestore();
	void cancelPartitionRestore();
	uint64 recoveryRoutingEpoch() const { return std::max(completedMigrationEpoch_, cellHandoffRoute_.epoch); }
	void onRecoveryCellBackup(Network::Channel& channel, MemoryStream& stream);

	/** 
		转发消息完成 
	*/
	void onBufferedForwardToCellappMessagesOver();
	void onBufferedForwardToClientMessagesOver();
	
	INLINE BaseMessagesForwardClientHandler* pBufferedSendToClientMessages();
	
	/** 
		设置实体持久化数据是否已脏，脏了会自动存档 
	*/
	INLINE void setDirty(uint32* digest = NULL);
	INLINE bool isDirty() const;
	
protected:
	void requestWriteToDB(void* data, void* extra1, void* extra2, bool autoArchive);
	bool cellArchiveRouteReady() const;
	void advanceCellRouteVersion();
	CellArchive::Pending clearCellArchive();
	void invokeWriteToDBCallback(CALLBACK_ID callbackID, bool success);
	struct ArchiveSource
	{
		Network::Channel& channel;
		uint64 session;
		uint64 routeVersion;
		SPACE_ID space;
	};
	bool isCurrentArchiveSource(const ArchiveSource& source) const;
	void onCellWriteToDBCompleted(CALLBACK_ID callbackID, int8 shouldAutoLoad, int dbInterfaceIndex,
		const ArchiveSource* source = nullptr, bool consumeNextArchive = false);

	/**
		定义属性数据被改变，组件属性通过 pEntityComponent 标识所属父属性。
		A def property changed; pEntityComponent identifies the parent for component properties.
	*/
	void onDefDataChanged(EntityComponent* pEntityComponent, const PropertyDescription* propertyDescription,
			PyObject* pyData);

	/**
		从db擦除在线log
	*/
	void eraseEntityLog();
	struct DestroyOptions
	{
		bool deleteFromDB;
		bool writeToDB;
	};
	bool requestDestroy(DestroyOptions options);
	void finishPendingDestroy();
	std::optional<DestroyOptions> pendingDestroy_;

protected:
	// 这个entity的客户端entitycall cellapp entitycall
	EntityCall*								clientEntityCall_;
	EntityCall*								cellEntityCall_;

	// entity创建后，在cell部分未创建时，将一些cell属性数据保存在这里
	PyObject*								cellDataDict_;

	// 是否是存储到数据库中的entity
	bool									hasDB_;
	DBID									DBID_;

	// 普通 Cell 备份等待状态
	CellArchive::BackupWait					cellBackupWait_;

	// 是否正在存档中
	bool									isArchiveing_;
	CellArchive::Pending					pendingCellArchive_;

	// 是否进行自动存档 <= 0为false, 1为true, KBE_NEXT_ONLY为执行一次后自动为false
	int8									shouldAutoArchive_;
	
	// 是否进行自动备份 <= 0为false, 1为true, KBE_NEXT_ONLY为执行一次后自动为false
	int8									shouldAutoBackup_;

	// 是否正在创建cell中
	bool									creatingCell_;

	// 是否已经创建了一个space
	bool									createdSpace_;

	// 是否正在恢复
	bool									inRestore_;
	bool									partitionRestorePending_ = false;
	
	// 如果此时实体还没有被设置为ENTITY_FLAGS_TELEPORT_START,  说明onMigrationCellappArrived包优先于
	// onMigrationCellappStart到达(某些压力所致的情况下会导致实体跨进程跳转时（由cell1跳转到cell2），
	// 跳转前所产生的包会比cell2的enterSpace包慢到达)，因此发生这种情况时需要将cell2的包先缓存
	// 等cell1的包到达后执行完毕再执行cell2的包
	BaseMessagesForwardClientHandler*		pBufferedSendToClientMessages_;
	// End may arrive from Target before Start drains from Source's channel. Keep the
	// authoritative End route after the forwarding task times out so a late Start can
	// be consumed idempotently instead of dereferencing a released task. / Target 的 End
	// 可能先于 Source Channel 中的 Start 到达；即使转发任务超时释放，也保留 End 路由，
	// 让迟到 Start 幂等收口而不是访问已释放任务。
	COMPONENT_ID							deferredMigrationSourceCellAppID_;
	COMPONENT_ID							deferredMigrationTargetCellAppID_;
	bool									migrationCommitPending_;
	COMPONENT_ID							migrationCommitSourceCellAppID_;
	COMPONENT_ID							migrationCommitTargetCellAppID_;
	uint64									migrationEpoch_ = 0;
	uint64									completedMigrationEpoch_ = 0;
	struct CompletedTeleport
	{
		COMPONENT_ID source;
		COMPONENT_ID target;
		uint64 sourceProcess;
		uint64 targetProcess;
	};
	std::unique_ptr<CompletedTeleport>		completedTeleport_;
	COMPONENT_ID							migrationAttemptSource_ = 0;
	COMPONENT_ID							migrationAttemptTarget_ = 0;
	SPACE_ID								migrationSpace_ = 0;
	uint64									migrationTargetSession_ = 0;
	uint64									migrationTargetProcess_ = 0;
	uint64									migrationSourceProcess_ = 0;
	uint64									migrationWarningAt_ = 0;
	std::unique_ptr<CellRecovery::LostReal>	migrationSourceLoss_;
	TeleportStatus::SourceExit				migrationSourceExit_;
	bool									migrationTargetExited_ = false;
	bool									migrationTargetLegacy_ = false;
	bool									migrationTargetSpaceRemoved_ = false;
	bool									notifyTeleportFailureOnCellLoss_ = false;
	CellHandoff::Action						migrationCompletionAction_ = CellHandoff::NONE;
	std::unique_ptr<CellRecovery::LostReal>	migrationTargetLoss_;
	bool									migrationDiscardPending_ = false;
	bool									migrationRollbackPending_ = false;
	bool									migrationWitnessPending_ = false;
	bool									retryTeleport();
	bool									canReserveCellTransfer(COMPONENT_ID source, SPACE_ID origin, uint64 epoch,
												uint64 sourceProcess, COMPONENT_ID target, uint64 targetProcess) const;
	void									finishCommittedTeleport();
	void									resolveRejectedTeleport();
	void									resetTeleport();
	void									refreshTeleportWitness();
	void									requestRecoveryCellBackup();
	void									resetRecoveryCellBackup();
	std::unique_ptr<CellRecovery::CellBackup> decodeRecoveryCellBackup(MemoryStream& stream, PyObjectPtr& decoded);
	void									bindRecoveryCellBackup(std::unique_ptr<CellRecovery::CellBackup> backup,
												const Network::Channel& channel);
	void									commitCellTransfer(SPACE_ID space, Network::Channel& target,
												std::unique_ptr<CellRecovery::CellBackup> backup, PyObject* decoded);
	std::unique_ptr<CellRecovery::CellBackup>	recoveryCellBackup_;
	uint64									cellBackupGeneration_ = 0;
	TeleportStatus::LocalReceipt				localTeleportReceipt_;
	CellHandoff::Route						cellHandoffRoute_;
	CellHandoff::Action						cellHandoffAction_ = CellHandoff::NONE;
	uint64									cellHandoffWarningAt_ = 0;
	std::unique_ptr<CellRecovery::LostReal>	cellHandoffSourceLoss_;
	std::unique_ptr<CellRecovery::LostReal>	cellHandoffTargetLoss_;
	struct CellHandoffClientMessages
	{
		uint64 session = 0;
		std::vector<uint8> data;
	};
	std::unique_ptr<CellHandoffClientMessages> cellHandoffClientMessages_;
	void									finishCellHandoffSourceRelease();
	void									restoreCellHandoffSource();
	bool									deferMigratingClientInput(Network::Channel& client, const MemoryStream& stream);
	void									flushMigratingClientInput();
	bool									waitingForClientCellRoute() const;
	std::unique_ptr<CellHandoffClientMessages> migratingClientInput_;
	std::unique_ptr<CellRecovery::LostReal>	lostPartitionReal_;
	bool									destroyCellAfterHandoff_ = false;
	
	// 需要持久化的数据是否变脏（内存sha1），如果没有变脏不需要持久化
	uint32									persistentDigest_[5];
	uint32									pendingDigest_[5]{};
	CALLBACK_ID								latestWrite_ = 0;
	CALLBACK_ID								nextArchiveWrite_ = 0;
	bool									pendingDigestValid_ = false;

	// 如果这个实体已经写到数据库，那么这个属性就是对应的数据库接口的索引
	uint16									dbInterfaceIndex_;
};

}


#ifdef CODE_INLINE
#include "entity.inl"
#endif

#endif // KBE_BASE_ENTITY_H
