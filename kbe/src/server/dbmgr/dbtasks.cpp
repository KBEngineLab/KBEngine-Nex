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

#include "dbtasks.h"
#include <stdexcept>
#include "dbmgr.h"
#include "buffered_dbtasks.h"
#include "network/common.h"
#include "network/message_handler.h"
#include "thread/threadpool.h"
#include "server/components.h"
#include "server/serverconfig.h"
#include "db_interface/db_interface.h"
#include "db_interface/kbe_tables.h"
#include "entitydef/scriptdef_module.h"
#include "openssl/md5.h"

#include "baseapp/baseapp_interface.h"
#include "cellapp/cellapp_interface.h"
#include "baseappmgr/baseappmgr_interface.h"
#include "cellappmgr/cellappmgr_interface.h"
#include "loginapp/loginapp_interface.h"
#include "tools/interfaces/interfaces_interface.h"

namespace KBEngine{

//-------------------------------------------------------------------------------------
DBTask::DBTask(const Network::Address& addr, MemoryStream& datas):
DBTaskBase(),
pDatas_(0),
addr_(addr),
routeComponentID_(0)
{
	pDatas_ = MemoryStream::createPoolObject(OBJECTPOOL_POINT);
	*pDatas_ = datas;
}

//-------------------------------------------------------------------------------------
DBTask::~DBTask()
{
	if(pDatas_)
		MemoryStream::reclaimPoolObject(pDatas_);
}

//-------------------------------------------------------------------------------------
bool DBTask::send(Network::Bundle* pBundle)
{
	Network::Channel* pChannel = Dbmgr::getSingleton().networkInterface().findChannel(addr_);
	
	if(pChannel && !pChannel->isDestroyed() && pChannel->condemn() == 0 &&
		(routeComponentID_ == 0 || pChannel->componentID() == routeComponentID_)){
		pChannel->send(pBundle);
	}
	else{
		return false;
	}

	return true;
}

//-------------------------------------------------------------------------------------
thread::TPTask::TPTaskState DBTask::presentMainThread()
{
	if (!transactionCommitted())
	{
		// 未提交与结果未知都不能发送成功响应；UNKNOWN 也不能自动重放，否则可能产生重复写入。
		// Neither a definite failure nor an unknown outcome may emit success; UNKNOWN also forbids automatic replay because it may duplicate writes.
		return presentMainThreadFailed();
	}

	return presentMainThreadCommitted();
}

//-------------------------------------------------------------------------------------
thread::TPTask::TPTaskState DBTask::presentMainThreadCommitted()
{
	return DBTaskBase::presentMainThread();
}

//-------------------------------------------------------------------------------------
thread::TPTask::TPTaskState DBTask::presentMainThreadFailed()
{
	// 没有通用的 DBMgr 失败消息，默认只结束任务；需要响应的派生任务必须映射到自身已有协议错误。
	// DBMgr has no universal failure message, so the default only finishes the task; derived request tasks must map failure to their existing protocol error.
	return DBTaskBase::presentMainThread();
}

//-------------------------------------------------------------------------------------
std::string DBTask::transactionFailureError() const
{
	// 复用原始数据库命令的既有错误字符串通道，避免为事务结果新增不兼容的网络字段。
	// Reuse the existing raw-command error string so transaction outcomes do not add an incompatible wire field.
	return fmt::format("database transaction did not commit ({})", dbTransactionResultName(transactionResult()));
}

//-------------------------------------------------------------------------------------
DBTask* EntityDBTask::tryGetNextTask()
{
	KBE_ASSERT(_pBuffered_DBTasks != NULL);
	return _pBuffered_DBTasks->tryGetNextTask(this);
}

//-------------------------------------------------------------------------------------
thread::TPTask::TPTaskState EntityDBTask::presentMainThreadCommitted()
{
	return DBTask::presentMainThreadCommitted();
}

//-------------------------------------------------------------------------------------
DBTaskExecuteRawDatabaseCommand::DBTaskExecuteRawDatabaseCommand(const Network::Address& addr, MemoryStream& datas):
DBTask(addr, datas),
componentID_(0),
componentType_(UNKNOWN_COMPONENT_TYPE),
sdatas_(),
callbackID_(0),
error_(),
pExecret_(NULL)
{
	pExecret_ = MemoryStream::createPoolObject(OBJECTPOOL_POINT);
	(*pDatas_) >> componentID_ >> componentType_;
	(*pDatas_) >> callbackID_;
	(*pDatas_).readBlob(sdatas_);
	bindRouteComponent(componentID_);
}

//-------------------------------------------------------------------------------------
DBTaskExecuteRawDatabaseCommand::~DBTaskExecuteRawDatabaseCommand()
{
	MemoryStream::reclaimPoolObject(pExecret_);
}

//-------------------------------------------------------------------------------------
void DBTask::executeRawCommand(const std::string& command, MemoryStream* result, std::string& error)
{
	// 原始命令可能包含非幂等写操作。保留首个错误供脚本处理，恢复连接后也不自动重放。
	try
	{
		if (!pdbi_->checkRawDatabaseCommandAllowed(command, error))
			return;
		if (pdbi_->query(command.data(), (uint32)command.size(), false, result))
			return;
		error = pdbi_->getstrerror();
	}
	catch (std::exception& e)
	{
		error = e.what();
		pdbi_->processException(e);
	}
	requestRollback();
}

bool DBTaskExecuteRawDatabaseCommand::db_thread_process()
{
	executeRawCommand(sdatas_, pExecret_, error_);
	return false;
}

//-------------------------------------------------------------------------------------
DBTaskExecuteRawDatabaseCommandByEntity::DBTaskExecuteRawDatabaseCommandByEntity(const Network::Address& addr, MemoryStream& datas, ENTITY_ID entityID):
EntityDBTask(addr, datas, entityID, 0),
componentID_(0),
componentType_(UNKNOWN_COMPONENT_TYPE),
sdatas_(),
callbackID_(0),
error_(),
pExecret_(NULL)
{
	pExecret_ = MemoryStream::createPoolObject(OBJECTPOOL_POINT);
	(*pDatas_) >> componentID_ >> componentType_;
	(*pDatas_) >> callbackID_;
	(*pDatas_).readBlob(sdatas_);
	bindRouteComponent(componentID_);
}

//-------------------------------------------------------------------------------------
DBTaskExecuteRawDatabaseCommandByEntity::~DBTaskExecuteRawDatabaseCommandByEntity()
{
	MemoryStream::reclaimPoolObject(pExecret_);
}

//-------------------------------------------------------------------------------------
bool DBTaskExecuteRawDatabaseCommandByEntity::db_thread_process()
{
	executeRawCommand(sdatas_, pExecret_, error_);
	return false;
}

//-------------------------------------------------------------------------------------
thread::TPTask::TPTaskState DBTaskExecuteRawDatabaseCommandByEntity::presentMainThreadCommitted()
{
	// 原始命令可能包含密码、令牌或业务数据，日志仅保留诊断所需的元数据。
	// Raw commands may contain credentials, tokens, or business data; log only diagnostic metadata.
	DEBUG_MSG(fmt::format(
		"Dbmgr::ExecuteRawDatabaseCommandByEntity::presentMainThread: callbackID={}, commandSize={}.\n",
		callbackID_, sdatas_.size()));

	// 如果不需要回调则结束
	if(callbackID_ <= 0)
		return EntityDBTask::presentMainThreadCommitted();

	if (componentType_ != DBMGR_TYPE)
	{
		Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);

		if (componentType_ == BASEAPP_TYPE)
			(*pBundle).newMessage(BaseappInterface::onExecuteRawDatabaseCommandCB);
		else if (componentType_ == CELLAPP_TYPE)
			(*pBundle).newMessage(CellappInterface::onExecuteRawDatabaseCommandCB);
		else if (componentType_ == INTERFACES_TYPE)
			(*pBundle).newMessage(InterfacesInterface::onExecuteRawDatabaseCommandCB);
		else
		{
			KBE_ASSERT(false && "no support!\n");
		}

		(*pBundle) << callbackID_;
		(*pBundle) << error_;

		if (error_.size() <= 0)
			(*pBundle).append(pExecret_);

		if (!this->send(pBundle))
		{
			ERROR_MSG(fmt::format("DBTask::ExecuteRawDatabaseCommandByEntity::presentMainThread: route unavailable, componentType={}, componentID={}, addr={}.\n",
				componentType_, componentID_, addr_.c_str()));

			Network::Bundle::reclaimPoolObject(pBundle);
		}
	}
	else
	{
		// 只能由自己发出
		KBE_ASSERT(componentID_ == g_componentID);

		MemoryStream* pMemoryStream = MemoryStream::createPoolObject(OBJECTPOOL_POINT);

		(*pMemoryStream) << callbackID_;
		(*pMemoryStream) << error_;

		if (error_.size() <= 0)
			(*pMemoryStream).append(*pExecret_);

		Dbmgr::getSingleton().onExecuteRawDatabaseCommandCB(*pMemoryStream);
		MemoryStream::reclaimPoolObject(pMemoryStream);
	}

	return EntityDBTask::presentMainThreadCommitted();
}

//-------------------------------------------------------------------------------------
thread::TPTask::TPTaskState DBTaskExecuteRawDatabaseCommandByEntity::presentMainThreadFailed()
{
	if (error_.empty())
		error_ = transactionFailureError();
	pExecret_->clear(false);
	return presentMainThreadCommitted();
}

//-------------------------------------------------------------------------------------
thread::TPTask::TPTaskState DBTaskExecuteRawDatabaseCommand::presentMainThreadCommitted()
{
	// 与实体命令使用相同的日志边界，避免 Debug 构建泄露完整查询内容。
	// Keep the same logging boundary as entity commands so Debug builds never expose full query contents.
	DEBUG_MSG(fmt::format(
		"Dbmgr::DBTaskExecuteRawDatabaseCommand::presentMainThread: callbackID={}, commandSize={}.\n",
		callbackID_, sdatas_.size()));

	// 如果不需要回调则结束
	if(callbackID_ <= 0)
		return thread::TPTask::TPTASK_STATE_COMPLETED;

	if (componentType_ != DBMGR_TYPE)
	{
		Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);

		if (componentType_ == BASEAPP_TYPE)
			(*pBundle).newMessage(BaseappInterface::onExecuteRawDatabaseCommandCB);
		else if (componentType_ == CELLAPP_TYPE)
			(*pBundle).newMessage(CellappInterface::onExecuteRawDatabaseCommandCB);
		else if (componentType_ == INTERFACES_TYPE)
			(*pBundle).newMessage(InterfacesInterface::onExecuteRawDatabaseCommandCB);
		else
		{
			KBE_ASSERT(false && "no support!\n");
		}

		(*pBundle) << callbackID_;
		(*pBundle) << error_;

		if (error_.size() <= 0)
			(*pBundle).append(pExecret_);

		if (!this->send(pBundle))
		{
			ERROR_MSG(fmt::format("DBTask::DBTaskExecuteRawDatabaseCommand::presentMainThread: route unavailable, componentType={}, componentID={}, addr={}.\n",
				componentType_, componentID_, addr_.c_str()));

			Network::Bundle::reclaimPoolObject(pBundle);
		}
	}
	else
	{
		// 只能由自己发出
		KBE_ASSERT(componentID_ == g_componentID);

		MemoryStream* pMemoryStream = MemoryStream::createPoolObject(OBJECTPOOL_POINT);

		(*pMemoryStream) << callbackID_;
		(*pMemoryStream) << error_;

		if (error_.size() <= 0)
			(*pMemoryStream).append(*pExecret_);

		Dbmgr::getSingleton().onExecuteRawDatabaseCommandCB(*pMemoryStream);
		MemoryStream::reclaimPoolObject(pMemoryStream);
	}

	return thread::TPTask::TPTASK_STATE_COMPLETED;
}

//-------------------------------------------------------------------------------------
thread::TPTask::TPTaskState DBTaskExecuteRawDatabaseCommand::presentMainThreadFailed()
{
	if (error_.empty())
		error_ = transactionFailureError();
	pExecret_->clear(false);
	return presentMainThreadCommitted();
}

//-------------------------------------------------------------------------------------
DBTaskWriteEntity::DBTaskWriteEntity(const Network::Address& addr, 
									 COMPONENT_ID componentID, ENTITY_ID eid, 
									 DBID entityDBID, MemoryStream& datas):
EntityDBTask(addr, datas, eid, entityDBID),
componentID_(componentID),
eid_(eid),
entityDBID_(entityDBID),
sid_(0),
callbackID_(0),
shouldAutoLoad_(-1),
success_(false)
{
	bindRouteComponent(componentID_);
	// 回调路由字段必须在事务开始前解析，BEGIN 失败时才能释放 BaseApp 中等待的回调。
	// Callback routing fields are parsed before BEGIN so a begin failure can release the waiting BaseApp callback.
	(*pDatas_) >> sid_ >> callbackID_ >> shouldAutoLoad_;
	payloadStart_ = pDatas_->rpos();
}

//-------------------------------------------------------------------------------------
DBTaskWriteEntity::~DBTaskWriteEntity()
{
}

//-------------------------------------------------------------------------------------
bool DBTaskWriteEntity::db_thread_process()
{
	// 事务回滚不会复原读游标或撤销本地保存的自增 ID。重试必须从同一份输入开始。
	pDatas_->rpos(payloadStart_);
	entityDBID_ = EntityDBTask_entityDBID();
	success_ = false;
	ScriptDefModule* pModule = EntityDef::findScriptModule(sid_);
	bool writeEntityLog = (entityDBID_ == 0);

	uint32 ip = 0;
	uint16 port = 0;

	if(writeEntityLog)
	{
		if (pDatas_->length() < (sizeof(uint32) + sizeof(uint16)))
		{
			ERROR_MSG(fmt::format("DBTaskWriteEntity::db_thread_process(): MemoryStream exception(rpos={}, wpos={})! entityID={}, sid={}, callbackID={}, shouldAutoLoad={}, address={}\n",
				pDatas_->rpos(), pDatas_->wpos(), eid_, sid_, callbackID_, shouldAutoLoad_, addr_.c_str()));

			success_ = false;
			return false;
		}

		(*pDatas_) >> ip >> port;
	}

	EntityTables& entityTables = EntityTables::findByInterfaceName(pdbi_->name());

	entityDBID_ = entityTables.writeEntity(pdbi_, entityDBID_, shouldAutoLoad_, pDatas_, pModule);
	success_ = entityDBID_ > 0;

	if(writeEntityLog && success_)
	{
		success_ = false;

		// 先写log， 如果写失败则可能这个entity已经在线
		KBEEntityLogTable* pELTable = static_cast<KBEEntityLogTable*>(entityTables.findKBETable(KBE_TABLE_PERFIX "_entitylog"));
		KBE_ASSERT(pELTable);

		success_ = pELTable->logEntity(pdbi_, inet_ntoa((struct in_addr&)ip), port, entityDBID_, 
			componentID_, eid_, pModule->getUType());

		if(!success_)
		{
			entityDBID_ = 0;
		}
	}

	return false;
}

//-------------------------------------------------------------------------------------
thread::TPTask::TPTaskState DBTaskWriteEntity::presentMainThreadCommitted()
{
	ScriptDefModule* pModule = EntityDef::findScriptModule(sid_);
	DEBUG_MSG(fmt::format("Dbmgr::writeEntity: {0}({1}).\n", pModule->getName(), entityDBID_));

	// 返回写entity的结果， 成功或者失败

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	(*pBundle).newMessage(BaseappInterface::onWriteToDBCallback);
	BaseappInterface::onWriteToDBCallbackArgs5::staticAddToBundle((*pBundle), 
		eid_, entityDBID_, pdbi_->dbIndex(), callbackID_, success_);

	if(!this->send(pBundle))
	{
		ERROR_MSG(fmt::format("DBTaskWriteEntity::presentMainThread: channel({0}) not found.\n", addr_.c_str()));
		Network::Bundle::reclaimPoolObject(pBundle);
	}
	
	return EntityDBTask::presentMainThreadCommitted();
}

//-------------------------------------------------------------------------------------
thread::TPTask::TPTaskState DBTaskWriteEntity::presentMainThreadFailed()
{
	// 新实体的自增 ID 在 UNKNOWN 状态下不可信，失败响应必须阻止 BaseApp 绑定该 ID。
	// A generated ID is unreliable for UNKNOWN, so the failure response must prevent BaseApp from binding it.
	success_ = false;
	entityDBID_ = 0;
	return presentMainThreadCommitted();
}

//-------------------------------------------------------------------------------------
DBTaskRemoveEntity::DBTaskRemoveEntity(const Network::Address& addr, 
									 COMPONENT_ID componentID, ENTITY_ID eid, 
									 DBID entityDBID, MemoryStream& datas):
EntityDBTask(addr, datas, eid, entityDBID),
componentID_(componentID),
eid_(eid),
entityDBID_(entityDBID),
sid_(0)
{
	bindRouteComponent(componentID_);
}

//-------------------------------------------------------------------------------------
DBTaskRemoveEntity::~DBTaskRemoveEntity()
{
}

//-------------------------------------------------------------------------------------
bool DBTaskRemoveEntity::db_thread_process()
{
	(*pDatas_) >> sid_;

	EntityTables& entityTables = EntityTables::findByInterfaceName(pdbi_->name());
	KBEEntityLogTable* pELTable = static_cast<KBEEntityLogTable*>(entityTables.findKBETable(KBE_TABLE_PERFIX "_entitylog"));

	KBE_ASSERT(pELTable);
	pELTable->eraseEntityLog(pdbi_, entityDBID_, sid_);

	entityTables.removeEntity(pdbi_, entityDBID_, EntityDef::findScriptModule(sid_));
	return false;
}

//-------------------------------------------------------------------------------------
thread::TPTask::TPTaskState DBTaskRemoveEntity::presentMainThreadCommitted()
{
	ScriptDefModule* pModule = EntityDef::findScriptModule(sid_);
	DEBUG_MSG(fmt::format("Dbmgr::removeEntity: {}({}).\n", pModule->getName(), entityDBID_));
	return EntityDBTask::presentMainThreadCommitted();
}

//-------------------------------------------------------------------------------------
DBTaskDeleteEntityByDBID::DBTaskDeleteEntityByDBID(const Network::Address& addr, COMPONENT_ID componentID, 
		DBID entityDBID, CALLBACK_ID callbackID, ENTITY_SCRIPT_UID sid):
DBTask(addr),
componentID_(componentID),
callbackID_(callbackID),
entityDBID_(entityDBID),
sid_(sid),
success_(false),
entityID_(0),
entityInAppID_(0)
{
	bindRouteComponent(componentID_);
}

//-------------------------------------------------------------------------------------
DBTaskDeleteEntityByDBID::~DBTaskDeleteEntityByDBID()
{
}

//-------------------------------------------------------------------------------------
bool DBTaskDeleteEntityByDBID::db_thread_process()
{
	EntityTables& entityTables = EntityTables::findByInterfaceName(pdbi_->name());
	KBEEntityLogTable* pELTable = static_cast<KBEEntityLogTable*>
		(entityTables.findKBETable(KBE_TABLE_PERFIX "_entitylog"));

	KBE_ASSERT(pELTable);

	bool haslog = false;
	KBEEntityLogTable::EntityLog entitylog;

	ScriptDefModule* pModule = EntityDef::findScriptModule(sid_);

	haslog = pELTable->queryEntity(pdbi_, entityDBID_, entitylog, pModule->getUType());

	// 如果有在线纪录
	if(haslog)
	{
		success_ = false;
		entityInAppID_ = entitylog.componentID;
		entityID_ = entitylog.entityID;
		KBE_ASSERT(entityID_ > 0 && entityInAppID_ > 0);
		return false;
	}

	entityTables.removeEntity(pdbi_, entityDBID_, pModule);
	success_ = true;
	return false;
}

//-------------------------------------------------------------------------------------
thread::TPTask::TPTaskState DBTaskDeleteEntityByDBID::presentMainThreadCommitted()
{
	ScriptDefModule* pModule = EntityDef::findScriptModule(sid_);

	DEBUG_MSG(fmt::format("Dbmgr::DBTaskDeleteEntityByDBID: {}({}), entityInAppID({}).\n", 
		pModule->getName(), entityDBID_, entityInAppID_));

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	(*pBundle).newMessage(BaseappInterface::deleteEntityByDBIDCB);

	(*pBundle) << success_ << entityID_ << entityInAppID_ << callbackID_ << sid_ << entityDBID_;

	if(!this->send(pBundle))
	{
		ERROR_MSG(fmt::format("DBTaskDeleteEntityByDBID::presentMainThread: channel({}) not found.\n", addr_.c_str()));
		Network::Bundle::reclaimPoolObject(pBundle);
	}

	return thread::TPTask::TPTASK_STATE_COMPLETED;
}

//-------------------------------------------------------------------------------------
thread::TPTask::TPTaskState DBTaskDeleteEntityByDBID::presentMainThreadFailed()
{
	success_ = false;
	entityID_ = 0;
	entityInAppID_ = 0;
	return presentMainThreadCommitted();
}

//-------------------------------------------------------------------------------------
DBTaskEntityAutoLoad::DBTaskEntityAutoLoad(const Network::Address& addr, COMPONENT_ID componentID, 
		ENTITY_SCRIPT_UID entityType, ENTITY_ID start, ENTITY_ID end):
DBTask(addr),
componentID_(componentID),
entityType_(entityType),
start_(start),
end_(end),
outs_()
{
	bindRouteComponent(componentID_);
}

//-------------------------------------------------------------------------------------
DBTaskEntityAutoLoad::~DBTaskEntityAutoLoad()
{
}

//-------------------------------------------------------------------------------------
bool DBTaskEntityAutoLoad::db_thread_process()
{
	outs_.clear();
	ScriptDefModule* pModule = EntityDef::findScriptModule(entityType_);
	EntityTables::findByInterfaceName(pdbi_->name()).queryAutoLoadEntities(this->pdbi_, pModule, start_, end_, outs_);
	return false;
}

//-------------------------------------------------------------------------------------
thread::TPTask::TPTaskState DBTaskEntityAutoLoad::presentMainThreadCommitted()
{
	return sendResult(static_cast<int>(outs_.size()));
}

thread::TPTask::TPTaskState DBTaskEntityAutoLoad::presentMainThreadFailed()
{
	// 零条记录代表正常结束。失败时不能让 BaseApp 跳过整批实体继续启动。
	outs_.clear();
	return sendResult(-1);
}

thread::TPTask::TPTaskState DBTaskEntityAutoLoad::sendResult(int size)
{
	if(size > 0)
	{
		ScriptDefModule* pModule = EntityDef::findScriptModule(entityType_);
		DEBUG_MSG(fmt::format("Dbmgr::DBTaskEntityAutoLoad: {}, size({}).\n", 
			pModule->getName(), size));
	}

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	(*pBundle).newMessage(BaseappInterface::onEntityAutoLoadCBFromDBMgr);

	(*pBundle) << pdbi_->dbIndex() << size << entityType_;

	std::vector<DBID>::iterator iter = outs_.begin();
	for(; iter != outs_.end(); iter++)
	{
		(*pBundle) << (*iter);
	}

	if(!this->send(pBundle))
	{
		ERROR_MSG(fmt::format("DBTaskEntityAutoLoad::presentMainThread: channel({}) not found.\n", addr_.c_str()));
		Network::Bundle::reclaimPoolObject(pBundle);
	}

	return thread::TPTask::TPTASK_STATE_COMPLETED;
}

//-------------------------------------------------------------------------------------
DBTaskLookUpEntityByDBID::DBTaskLookUpEntityByDBID(const Network::Address& addr, COMPONENT_ID componentID, 
		DBID entityDBID, CALLBACK_ID callbackID, ENTITY_SCRIPT_UID sid):
DBTask(addr),
componentID_(componentID),
callbackID_(callbackID),
entityDBID_(entityDBID),
sid_(sid),
success_(false),
entityID_(0),
entityInAppID_(0),
serverGroupID_(0)
{
	bindRouteComponent(componentID_);
}

//-------------------------------------------------------------------------------------
DBTaskLookUpEntityByDBID::~DBTaskLookUpEntityByDBID()
{
}

//-------------------------------------------------------------------------------------
bool DBTaskLookUpEntityByDBID::db_thread_process()
{
	EntityTables& entityTables = EntityTables::findByInterfaceName(pdbi_->name());
	KBEEntityLogTable* pELTable = static_cast<KBEEntityLogTable*>
		(entityTables.findKBETable(KBE_TABLE_PERFIX "_entitylog"));

	KBE_ASSERT(pELTable);

	KBEEntityLogTable::EntityLog entitylog;

	ScriptDefModule* pModule = EntityDef::findScriptModule(sid_);

	// 如果有在线纪录
	if(pELTable->queryEntity(pdbi_, entityDBID_, entitylog, pModule->getUType()))
	{
		if(entitylog.serverGroupID != (COMPONENT_ID)getUserUID())
		{
			success_ = false;
			entityInAppID_ = 0;
			entityID_ = 0;
			serverGroupID_ = entitylog.serverGroupID;
			return false;
		}
		
		success_ = true;
		entityInAppID_ = entitylog.componentID;
		entityID_ = entitylog.entityID;
		KBE_ASSERT(entityID_ > 0 && entityInAppID_ > 0);
		return false;
	}

	MemoryStream s;
	success_ = entityTables.queryEntity(pdbi_, entityDBID_, &s, pModule);
	return false;
}

//-------------------------------------------------------------------------------------
thread::TPTask::TPTaskState DBTaskLookUpEntityByDBID::presentMainThreadCommitted()
{
	ScriptDefModule* pModule = EntityDef::findScriptModule(sid_);
	
	DEBUG_MSG(fmt::format("Dbmgr::DBTaskLookUpEntityByDBID: {}({}), entityInAppID({}).\n", 
		pModule->getName(), entityDBID_, entityInAppID_));

	if(serverGroupID_ > 0)
	{
		ERROR_MSG(fmt::format("DBTaskLookUpEntityByDBID::presentMainThread: entitylog({}) serverGroupID not match. serverGroupID={}, self={}\n", 
			entityDBID_, serverGroupID_, (uint64)getUserUID()));
	}
	
	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	(*pBundle).newMessage(BaseappInterface::lookUpEntityByDBIDCB);

	(*pBundle) << success_ << entityID_ << entityInAppID_ << callbackID_ << sid_ << entityDBID_;

	if(!this->send(pBundle))
	{
		ERROR_MSG(fmt::format("DBTaskLookUpEntityByDBID::presentMainThread: channel({}) not found.\n", addr_.c_str()));
		Network::Bundle::reclaimPoolObject(pBundle);
	}

	return thread::TPTask::TPTASK_STATE_COMPLETED;
}

//-------------------------------------------------------------------------------------
thread::TPTask::TPTaskState DBTaskLookUpEntityByDBID::presentMainThreadFailed()
{
	// 提交失败后在线实体日志也不可信，必须返回普通查询失败而不是错误的 EntityCall。
	// Entity-log data is unreliable after commit failure, so return a plain lookup failure instead of a stale EntityCall.
	success_ = false;
	entityID_ = 0;
	entityInAppID_ = 0;
	serverGroupID_ = 0;
	return presentMainThreadCommitted();
}

//-------------------------------------------------------------------------------------
DBTaskCreateAccount::DBTaskCreateAccount(const Network::Address& addr,
										 COMPONENT_ID routeComponentID,
										 std::string& registerName,
										 std::string& accountName, 
										 std::string& password, 
										 std::string& postdatas, 
										std::string& getdatas):
DBTask(addr),
registerName_(registerName),
accountName_(accountName),
password_(password),
postdatas_(postdatas),
getdatas_(getdatas),
success_(false)
{
	bindRouteComponent(routeComponentID);
}

//-------------------------------------------------------------------------------------
DBTaskCreateAccount::~DBTaskCreateAccount()
{
}

//-------------------------------------------------------------------------------------
bool DBTaskCreateAccount::db_thread_process()
{
	ACCOUNT_INFOS info;
	success_ = DBTaskCreateAccount::writeAccount(pdbi_, accountName_, password_, postdatas_, info) && info.dbid > 0;
	return false;
}

//-------------------------------------------------------------------------------------
bool DBTaskCreateAccount::writeAccount(DBInterface* pdbi, const std::string& accountName, 
									   const std::string& passwd, const std::string& datas, ACCOUNT_INFOS& info)
{
	info.dbid = 0;
	if(accountName.size() == 0)
	{
		return false;
	}

	// 寻找dblog是否有此账号， 如果有则创建失败
	// 如果没有则向account表新建一个entity数据同时在accountlog表写入一个log关联dbid
	EntityTables& entityTables = EntityTables::findByInterfaceName(pdbi->name());
	KBEAccountTable* pTable = static_cast<KBEAccountTable*>(entityTables.findKBETable(KBE_TABLE_PERFIX "_accountinfos"));
	KBE_ASSERT(pTable);

	ScriptDefModule* pModule = EntityDef::findScriptModule(DBUtil::accountScriptName());
	if(pModule == NULL)
	{
		ERROR_MSG(fmt::format("DBTaskCreateAccount::writeAccount(): not found account script[{}], create[{}] error!\n", 
			DBUtil::accountScriptName(), accountName));

		return false;
	}

	if(pTable->queryAccount(pdbi, accountName, info) && (info.flags & ACCOUNT_FLAG_NOT_ACTIVATED) <= 0)
	{
		if(pdbi->getlasterror() > 0)
		{
			WARNING_MSG(fmt::format("DBTaskCreateAccount::writeAccount({}): queryAccount error: {}\n", 
				accountName, pdbi->getstrerror()));
		}

		return false;
	}

	bool hasset = (info.dbid != 0);
	if(!hasset)
	{
		info.flags = g_kbeSrvConfig.getDBMgr().accountDefaultFlags;
		info.deadline = g_kbeSrvConfig.getDBMgr().accountDefaultDeadline;
	}

	DBID entityDBID = info.dbid;
	
	if(entityDBID == 0)
	{
		// 防止多线程问题， 这里做一个拷贝。
		MemoryStream copyAccountDefMemoryStream(pTable->accountDefMemoryStream());

		entityDBID = EntityTables::findByInterfaceName(pdbi->name()).writeEntity(pdbi, 0, -1,
				&copyAccountDefMemoryStream, pModule);

		if (entityDBID <= 0)
		{
			WARNING_MSG(fmt::format("DBTaskCreateAccount::writeAccount({}): writeEntity error: {}\n",
				accountName, pdbi->getstrerror()));

			return false;
		}
	}

	info.name = accountName;
	info.email = accountName + "@0.0";
	info.password = passwd;
	info.dbid = entityDBID;
	info.datas = datas;
	
	if(!hasset)
	{
		if(!pTable->logAccount(pdbi, info))
		{
			if(pdbi->getlasterror() > 0)
			{
				WARNING_MSG(fmt::format("DBTaskCreateAccount::writeAccount(): logAccount error:{}\n", 
					pdbi->getstrerror()));
			}

			return false;
		}
	}
	else
	{
		if(!pTable->setFlagsDeadline(pdbi, accountName, info.flags & ~ACCOUNT_FLAG_NOT_ACTIVATED, info.deadline))
		{
			if(pdbi->getlasterror() > 0)
			{
				WARNING_MSG(fmt::format("DBTaskCreateAccount::writeAccount(): logAccount error:{}\n", 
					pdbi->getstrerror()));
			}

			return false;
		}
	}

	return true;
}

//-------------------------------------------------------------------------------------
thread::TPTask::TPTaskState DBTaskCreateAccount::presentMainThreadCommitted()
{
	DEBUG_MSG(fmt::format("Dbmgr::reqCreateAccount: {}, success={}.\n", registerName_.c_str(), success_));

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	(*pBundle).newMessage(LoginappInterface::onReqCreateAccountResult);
	SERVER_ERROR_CODE failedcode = SERVER_SUCCESS;

	if(!success_)
		failedcode = transactionCommitted() ? SERVER_ERR_ACCOUNT_CREATE_FAILED : SERVER_ERR_DB;

	(*pBundle) << failedcode << registerName_ << password_;
	(*pBundle).appendBlob(getdatas_);

	if(!this->send(pBundle))
	{
		ERROR_MSG(fmt::format("DBTaskCreateAccount::presentMainThread: channel({}) not found.\n", addr_.c_str()));
		Network::Bundle::reclaimPoolObject(pBundle);
	}

	return thread::TPTask::TPTASK_STATE_COMPLETED;
}

//-------------------------------------------------------------------------------------
thread::TPTask::TPTaskState DBTaskCreateAccount::presentMainThreadFailed()
{
	success_ = false;
	getdatas_.clear();
	return presentMainThreadCommitted();
}

//-------------------------------------------------------------------------------------
std::string genmail_code(const std::string& str)
{
	std::string datas = KBEngine::StringConv::val2str(KBEngine::genUUID64());
	datas += KBE_MD5::getDigest(str.data(), (int)str.length());

	srand(getSystemTime());
	datas += KBEngine::StringConv::val2str(rand());
	return datas;
}

//-------------------------------------------------------------------------------------
DBTaskCreateMailAccount::DBTaskCreateMailAccount(const Network::Address& addr,
										 COMPONENT_ID routeComponentID,
										 std::string& registerName,
										 std::string& accountName, 
										 std::string& password, 
										 std::string& postdatas, 
										std::string& getdatas):
DBTask(addr),
registerName_(registerName),
accountName_(accountName),
password_(password),
postdatas_(postdatas),
getdatas_(getdatas),
success_(false)
{
	bindRouteComponent(routeComponentID);
}

//-------------------------------------------------------------------------------------
DBTaskCreateMailAccount::~DBTaskCreateMailAccount()
{
}

//-------------------------------------------------------------------------------------
bool DBTaskCreateMailAccount::db_thread_process()
{
	success_ = false;
	ACCOUNT_INFOS info;
	if(accountName_.size() == 0)
	{
		ERROR_MSG("DBTaskCreateMailAccount::db_thread_process(): accountName is NULL!\n");
		return false;
	}

	// 未激活账号只需重发激活邮件，不能重新分配 DBID。
	EntityTables& entityTables = EntityTables::findByInterfaceName(pdbi_->name());
	KBEAccountTable* pTable = static_cast<KBEAccountTable*>(entityTables.findKBETable(KBE_TABLE_PERFIX "_accountinfos"));
	KBE_ASSERT(pTable);
	
	info.flags = 0;
	const bool exists = pTable->queryAccount(pdbi_, accountName_, info);
	if (exists && !(info.flags & ACCOUNT_FLAG_NOT_ACTIVATED))
		return false;

	// 生成激活码并存储激活码到数据库
	// 发送smtp邮件到邮箱， 用户点击确认后即可激活
	std::string codestr = genmail_code(password_);
	KBEEmailVerificationTable* pTable1 = static_cast<KBEEmailVerificationTable*>(entityTables.findKBETable(KBE_TABLE_PERFIX "_email_verification"));
	KBE_ASSERT(pTable1);
	
	if (!exists)
	{
		info.datas = getdatas_;
		info.name = registerName_;
		info.password = password_;
		info.flags |= ACCOUNT_FLAG_NOT_ACTIVATED;
		info.email = info.name;
		info.dbid = KBEngine::genUUID64();

		if (!pTable->logAccount(pdbi_, info))
			throw std::runtime_error("DBTaskCreateMailAccount: account insert failed");
	}

	// 两次写入交给 DBThread 统一提交或回滚，异常重试前保留原始输入。
	const std::string digest = KBE_MD5::getDigest(password_.data(), (int)password_.length());
	if (!pTable1->logAccount(pdbi_, (int8)KBEEmailVerificationTable::V_TYPE_CREATEACCOUNT,
		registerName_, digest, codestr))
		throw std::runtime_error("DBTaskCreateMailAccount: verification insert failed");

	password_ = digest;
	getdatas_ = codestr;
	success_ = true;
	return false;
}

//-------------------------------------------------------------------------------------
thread::TPTask::TPTaskState DBTaskCreateMailAccount::presentMainThreadCommitted()
{
	DEBUG_MSG(fmt::format("Dbmgr::reqCreateMailAccount: {}, success={}.\n", registerName_, success_));

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	(*pBundle).newMessage(LoginappInterface::onReqCreateMailAccountResult);
	SERVER_ERROR_CODE failedcode = SERVER_SUCCESS;

	if(!success_)
		failedcode = transactionCommitted() ? SERVER_ERR_ACCOUNT_CREATE_FAILED : SERVER_ERR_DB;

	(*pBundle) << failedcode << registerName_ << (success_ ? password_ : std::string());
	(*pBundle).appendBlob(getdatas_);

	if(!this->send(pBundle))
	{
		ERROR_MSG(fmt::format("DBTaskCreateMailAccount::presentMainThread: channel({}) not found.\n", addr_.c_str()));
		Network::Bundle::reclaimPoolObject(pBundle);
	}

	return thread::TPTask::TPTASK_STATE_COMPLETED;
}

//-------------------------------------------------------------------------------------
thread::TPTask::TPTaskState DBTaskCreateMailAccount::presentMainThreadFailed()
{
	success_ = false;
	getdatas_.clear();
	return presentMainThreadCommitted();
}

//-------------------------------------------------------------------------------------
DBTaskActivateAccount::DBTaskActivateAccount(const Network::Address& addr,
										 COMPONENT_ID routeComponentID,
										 std::string& code):
DBTask(addr),
code_(code),
success_(false)
{
	bindRouteComponent(routeComponentID);
}

//-------------------------------------------------------------------------------------
DBTaskActivateAccount::~DBTaskActivateAccount()
{
}

//-------------------------------------------------------------------------------------
bool DBTaskActivateAccount::db_thread_process()
{
	ACCOUNT_INFOS info;

	KBEEmailVerificationTable* pTable1 = 
		static_cast<KBEEmailVerificationTable*>(EntityTables::findByInterfaceName(pdbi_->name()).findKBETable(KBE_TABLE_PERFIX "_email_verification"));

	KBE_ASSERT(pTable1);

	success_ = pTable1->activateAccount(pdbi_, code_, info);
	if(!success_)
	{
		ERROR_MSG(fmt::format("DBTaskActivateAccount::db_thread_process(): activateAccount error: {}\n",
				pdbi_->getstrerror()));
		return false;
	}

	return false;
}

//-------------------------------------------------------------------------------------
thread::TPTask::TPTaskState DBTaskActivateAccount::presentMainThreadCommitted()
{
	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);

	(*pBundle).newMessage(LoginappInterface::onAccountActivated);
	(*pBundle) << code_ << success_;

	if(!this->send(pBundle))
	{
		ERROR_MSG(fmt::format("DBTaskActivateAccount::presentMainThread: channel({}) not found.\n", addr_.c_str()));
		Network::Bundle::reclaimPoolObject(pBundle);
	}

	return thread::TPTask::TPTASK_STATE_COMPLETED;
}

//-------------------------------------------------------------------------------------
thread::TPTask::TPTaskState DBTaskActivateAccount::presentMainThreadFailed()
{
	success_ = false;
	return presentMainThreadCommitted();
}


//-------------------------------------------------------------------------------------
DBTaskReqAccountResetPassword::DBTaskReqAccountResetPassword(const Network::Address& addr,
	COMPONENT_ID routeComponentID, std::string& accountName):
DBTask(addr),
code_(),
email_(),
accountName_(accountName),
success_(false)
{
	bindRouteComponent(routeComponentID);
}

//-------------------------------------------------------------------------------------
DBTaskReqAccountResetPassword::~DBTaskReqAccountResetPassword()
{
}

//-------------------------------------------------------------------------------------
bool DBTaskReqAccountResetPassword::db_thread_process()
{
	ACCOUNT_INFOS info;
	if(accountName_.size() == 0)
	{
		return false;
	}

	EntityTables& entityTables = EntityTables::findByInterfaceName(pdbi_->name());
	KBEAccountTable* pTable = static_cast<KBEAccountTable*>(entityTables.findKBETable(KBE_TABLE_PERFIX "_accountinfos"));
	KBE_ASSERT(pTable);

	if(!pTable->queryAccountAllInfos(pdbi_, accountName_, info))
	{
		return false;
	}

	if(info.dbid == 0 || info.flags != ACCOUNT_FLAG_NORMAL)
		return false;
	
	// 生成激活码并存储激活码到数据库
	// 发送smtp邮件到邮箱， 用户点击确认后即可激活
	KBEEmailVerificationTable* pTable1 = 
		static_cast<KBEEmailVerificationTable*>(entityTables.findKBETable(KBE_TABLE_PERFIX "_email_verification"));
	KBE_ASSERT(pTable1);

	info.datas = genmail_code(accountName_);
	code_ = info.datas;
	email_ = info.email;
	success_ = pTable1->logAccount(pdbi_, (int8)KBEEmailVerificationTable::V_TYPE_RESETPASSWORD, accountName_, email_, code_);
	return false;
}

//-------------------------------------------------------------------------------------
thread::TPTask::TPTaskState DBTaskReqAccountResetPassword::presentMainThreadCommitted()
{
	DEBUG_MSG(fmt::format("Dbmgr::DBTaskReqAccountResetPassword: accountName={}, success={}.\n",
		accountName_, success_));

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	(*pBundle).newMessage(LoginappInterface::onReqAccountResetPasswordCB);
	SERVER_ERROR_CODE failedcode = SERVER_SUCCESS;

	if(!success_)
		failedcode = transactionCommitted() ? SERVER_ERR_OP_FAILED : SERVER_ERR_DB;

	(*pBundle) << accountName_;
	(*pBundle) << email_;
	(*pBundle) << failedcode;
	(*pBundle) << code_;

	if(!this->send(pBundle))
	{
		ERROR_MSG(fmt::format("DBTaskReqAccountResetPassword::presentMainThread: channel({}) not found.\n", addr_.c_str()));
		Network::Bundle::reclaimPoolObject(pBundle);
	}

	return thread::TPTask::TPTASK_STATE_COMPLETED;
}

//-------------------------------------------------------------------------------------
thread::TPTask::TPTaskState DBTaskReqAccountResetPassword::presentMainThreadFailed()
{
	success_ = false;
	code_.clear();
	email_.clear();
	return presentMainThreadCommitted();
}

//-------------------------------------------------------------------------------------
DBTaskAccountResetPassword::DBTaskAccountResetPassword(const Network::Address& addr,
		COMPONENT_ID routeComponentID, std::string& accountName,
		std::string& newpassword, std::string& code):
DBTask(addr),
code_(code),
accountName_(accountName),
newpassword_(newpassword),
success_(false)
{
	bindRouteComponent(routeComponentID);
}

//-------------------------------------------------------------------------------------
DBTaskAccountResetPassword::~DBTaskAccountResetPassword()
{
}

//-------------------------------------------------------------------------------------
bool DBTaskAccountResetPassword::db_thread_process()
{
	KBEEmailVerificationTable* pTable1 = static_cast<KBEEmailVerificationTable*>(
		EntityTables::findByInterfaceName(pdbi_->name()).findKBETable(KBE_TABLE_PERFIX "_email_verification"));

	KBE_ASSERT(pTable1);

	success_ = pTable1->resetpassword(pdbi_, accountName_, newpassword_, code_);
	return false;
}

//-------------------------------------------------------------------------------------
thread::TPTask::TPTaskState DBTaskAccountResetPassword::presentMainThreadCommitted()
{
	DEBUG_MSG(fmt::format("Dbmgr::DBTaskAccountResetPassword: success={}.\n", success_));

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	(*pBundle).newMessage(LoginappInterface::onAccountResetPassword);

	(*pBundle) << code_;
	(*pBundle) << success_;

	if(!this->send(pBundle))
	{
		ERROR_MSG(fmt::format("DBTaskAccountResetPassword::presentMainThread: channel({}) not found.\n", addr_.c_str()));
		Network::Bundle::reclaimPoolObject(pBundle);
	}

	return thread::TPTask::TPTASK_STATE_COMPLETED;
}

//-------------------------------------------------------------------------------------
thread::TPTask::TPTaskState DBTaskAccountResetPassword::presentMainThreadFailed()
{
	success_ = false;
	return presentMainThreadCommitted();
}

//-------------------------------------------------------------------------------------
DBTaskReqAccountBindEmail::DBTaskReqAccountBindEmail(const Network::Address& addr,
		COMPONENT_ID routeComponentID, ENTITY_ID entityID, std::string& accountName,
		std::string password,std::string& email):
DBTask(addr),
code_(),
password_(password),
accountName_(accountName),
email_(email),
success_(false),
entityID_(entityID)
{
	bindRouteComponent(routeComponentID);
}

//-------------------------------------------------------------------------------------
DBTaskReqAccountBindEmail::~DBTaskReqAccountBindEmail()
{
}

//-------------------------------------------------------------------------------------
bool DBTaskReqAccountBindEmail::db_thread_process()
{
	ACCOUNT_INFOS info;
	if(accountName_.size() == 0)
	{
		return false;
	}

	// 生成激活码并存储激活码到数据库
	// 发送smtp邮件到邮箱， 用户点击确认后即可激活
	KBEEmailVerificationTable* pTable1 = static_cast<KBEEmailVerificationTable*>(
		EntityTables::findByInterfaceName(pdbi_->name()).findKBETable(KBE_TABLE_PERFIX "_email_verification"));

	KBE_ASSERT(pTable1);

	info.datas = genmail_code(accountName_);
	info.name = accountName_;
	code_ = info.datas;
	success_ = pTable1->logAccount(pdbi_, (int8)KBEEmailVerificationTable::V_TYPE_BIND_MAIL, accountName_, email_, code_);
	return false;
}

//-------------------------------------------------------------------------------------
thread::TPTask::TPTaskState DBTaskReqAccountBindEmail::presentMainThreadCommitted()
{
	DEBUG_MSG(fmt::format("Dbmgr::DBTaskReqAccountBindEmail: success={}.\n", success_));

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	(*pBundle).newMessage(BaseappInterface::onReqAccountBindEmailCBFromDBMgr);

	SERVER_ERROR_CODE failedcode = SERVER_SUCCESS;

	if(!success_)
		failedcode = transactionCommitted() ? SERVER_ERR_OP_FAILED : SERVER_ERR_DB;

	(*pBundle) << entityID_; 
	(*pBundle) << accountName_;
	(*pBundle) << email_;
	(*pBundle) << failedcode;
	(*pBundle) << code_;

	if(!this->send(pBundle))
	{
		ERROR_MSG(fmt::format("DBTaskReqAccountBindEmail::presentMainThread: channel({}) not found.\n", addr_.c_str()));
		Network::Bundle::reclaimPoolObject(pBundle);
	}

	return thread::TPTask::TPTASK_STATE_COMPLETED;
}

//-------------------------------------------------------------------------------------
thread::TPTask::TPTaskState DBTaskReqAccountBindEmail::presentMainThreadFailed()
{
	success_ = false;
	code_.clear();
	return presentMainThreadCommitted();
}

//-------------------------------------------------------------------------------------
DBTaskAccountBindEmail::DBTaskAccountBindEmail(const Network::Address& addr,
		COMPONENT_ID routeComponentID, std::string& accountName,
		std::string& code):
DBTask(addr),
code_(code),
accountName_(accountName),
success_(false)
{
	bindRouteComponent(routeComponentID);
}

//-------------------------------------------------------------------------------------
DBTaskAccountBindEmail::~DBTaskAccountBindEmail()
{
}

//-------------------------------------------------------------------------------------
bool DBTaskAccountBindEmail::db_thread_process()
{
	KBEEmailVerificationTable* pTable1 = static_cast<KBEEmailVerificationTable*>(
		EntityTables::findByInterfaceName(pdbi_->name()).findKBETable(KBE_TABLE_PERFIX "_email_verification"));

	KBE_ASSERT(pTable1);

	success_ = pTable1->bindEMail(pdbi_, accountName_, code_);
	return false;
}

//-------------------------------------------------------------------------------------
thread::TPTask::TPTaskState DBTaskAccountBindEmail::presentMainThreadCommitted()
{
	DEBUG_MSG(fmt::format("Dbmgr::DBTaskAccountBindEmail: success={}.\n", success_));

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	(*pBundle).newMessage(LoginappInterface::onAccountBindedEmail);

	(*pBundle) << code_;
	(*pBundle) << success_;

	if(!this->send(pBundle))
	{
		ERROR_MSG(fmt::format("DBTaskAccountBindEmail::presentMainThread: channel({}) not found.\n", addr_.c_str()));
		Network::Bundle::reclaimPoolObject(pBundle);
	}

	return thread::TPTask::TPTASK_STATE_COMPLETED;
}

//-------------------------------------------------------------------------------------
thread::TPTask::TPTaskState DBTaskAccountBindEmail::presentMainThreadFailed()
{
	success_ = false;
	return presentMainThreadCommitted();
}

//-------------------------------------------------------------------------------------
DBTaskAccountNewPassword::DBTaskAccountNewPassword(const Network::Address& addr,
		COMPONENT_ID routeComponentID, ENTITY_ID entityID, std::string& accountName,
		std::string& oldpassword_, std::string& newpassword):
DBTask(addr),
accountName_(accountName),
oldpassword_(oldpassword_), newpassword_(newpassword),
success_(false),
entityID_(entityID)
{
	bindRouteComponent(routeComponentID);
}

//-------------------------------------------------------------------------------------
DBTaskAccountNewPassword::~DBTaskAccountNewPassword()
{
}

//-------------------------------------------------------------------------------------
bool DBTaskAccountNewPassword::db_thread_process()
{
	KBEAccountTable* pTable = static_cast<KBEAccountTable*>(
		EntityTables::findByInterfaceName(pdbi_->name()).findKBETable(KBE_TABLE_PERFIX "_accountinfos"));

	KBE_ASSERT(pTable);

	ACCOUNT_INFOS info;
	if(!pTable->queryAccount(pdbi_, accountName_, info))
	{
		return false;
	}

	if(info.dbid == 0 || info.flags != ACCOUNT_FLAG_NORMAL)
		return false;

	if (kbe_stricmp(info.password.c_str(), KBE_MD5::getDigest(oldpassword_.data(), (int)oldpassword_.length()).c_str()) != 0)
	{
		return false;
	}

	success_ = pTable->updatePassword(pdbi_, accountName_, KBE_MD5::getDigest(newpassword_.data(), (int)newpassword_.length()));
	return false;
}

//-------------------------------------------------------------------------------------
thread::TPTask::TPTaskState DBTaskAccountNewPassword::presentMainThreadCommitted()
{
	DEBUG_MSG(fmt::format("Dbmgr::DBTaskAccountNewPassword: success={}.\n", success_));

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	(*pBundle).newMessage(BaseappInterface::onReqAccountNewPasswordCB);

	SERVER_ERROR_CODE failedcode = SERVER_SUCCESS;

	if(!success_)
		failedcode = transactionCommitted() ? SERVER_ERR_OP_FAILED : SERVER_ERR_DB;

	(*pBundle) << entityID_;
	(*pBundle) << accountName_;
	(*pBundle) << failedcode;

	if(!this->send(pBundle))
	{
		ERROR_MSG(fmt::format("DBTaskAccountNewPassword::presentMainThread: channel({}) not found.\n", addr_.c_str()));
		Network::Bundle::reclaimPoolObject(pBundle);
	}

	return thread::TPTask::TPTASK_STATE_COMPLETED;
}

//-------------------------------------------------------------------------------------
thread::TPTask::TPTaskState DBTaskAccountNewPassword::presentMainThreadFailed()
{
	success_ = false;
	return presentMainThreadCommitted();
}

//-------------------------------------------------------------------------------------
DBTaskQueryAccount::DBTaskQueryAccount(const Network::Address& addr, std::string& accountName, std::string& password, bool needCheckPassword,
		COMPONENT_ID componentID, ENTITY_ID entityID, DBID entityDBID, uint32 ip, uint16 port):
EntityDBTask(addr, entityID, entityDBID),
accountName_(accountName),
password_(password),
success_(false),
s_(NULL),
dbid_(entityDBID),
componentID_(componentID),
entityID_(entityID),
error_(),
ip_(ip),
port_(port),
flags_(0),
deadline_(0),
bindatas_(),
needCheckPassword_(needCheckPassword)
{
	bindRouteComponent(componentID_);
	s_ = MemoryStream::createPoolObject(OBJECTPOOL_POINT);
}

//-------------------------------------------------------------------------------------
DBTaskQueryAccount::~DBTaskQueryAccount()
{
	MemoryStream::reclaimPoolObject(s_);
}

//-------------------------------------------------------------------------------------
bool DBTaskQueryAccount::db_thread_process()
{
	// 账号和 DBID 查询共用在线登记操作，登记异常导致整笔重试时不能拼接上一次查询结果。
	s_->clear(false);
	success_ = false;
	error_.clear();
	dbid_ = EntityDBTask_entityDBID();
	if(accountName_.size() == 0)
	{
		error_ = "accountName_ is NULL";
		return false;
	}

	EntityTables& entityTables = EntityTables::findByInterfaceName(pdbi_->name());
	KBEAccountTable* pTable = static_cast<KBEAccountTable*>(entityTables.findKBETable(KBE_TABLE_PERFIX "_accountinfos"));
	KBE_ASSERT(pTable);

	ACCOUNT_INFOS info;
	info.name = "";
	info.password = "";
	info.dbid = dbid_;
	info.datas = "";

	// 为了每次都能获得bindata因此这里需要每次都查询
	//if(dbid_ == 0)
	{
		if(!pTable->queryAccount(pdbi_, accountName_, info))
		{
			error_ = "pTable->queryAccount() failed!";
			
			if(pdbi_->getlasterror() > 0)
			{
				error_ += pdbi_->getstrerror();
			}
	
			return false;
		}

		if(info.dbid == 0)
		{
			error_ = "dbid is 0";
			return false;
		}

		if(info.dbid == 0 || info.flags != ACCOUNT_FLAG_NORMAL)
		{
			error_ = "flags != ACCOUNT_FLAG_NORMAL";
			flags_ = info.flags;
			return false;
		}

		if (needCheckPassword_ && kbe_stricmp(info.password.c_str(), KBE_MD5::getDigest(password_.data(), (int)password_.length()).c_str()) != 0)
		{
			error_ = "password error";
			return false;
		}
	}

	ScriptDefModule* pModule = EntityDef::findScriptModule(DBUtil::accountScriptName());
	success_ = entityTables.queryEntity(pdbi_, info.dbid, s_, pModule);

	if(!success_ && pdbi_->getlasterror() > 0)
	{
		error_ += "queryEntity: ";
		error_ += pdbi_->getstrerror();
	}

	dbid_ = info.dbid;

	if(!success_)
		return false;

	success_ = false;

	// 先写log， 如果写失败则可能这个entity已经在线
	KBEEntityLogTable* pELTable = static_cast<KBEEntityLogTable*>
		(entityTables.findKBETable(KBE_TABLE_PERFIX "_entitylog"));
	
	KBE_ASSERT(pELTable);
	
	success_ = pELTable->logEntity(pdbi_, inet_ntoa((struct in_addr&)ip_), port_, dbid_, 
		componentID_, entityID_, pModule->getUType());

	if(!success_ && pdbi_->getlasterror() > 0)
	{
		error_ += "logEntity: ";
		error_ += pdbi_->getstrerror();
	}

	flags_ = info.flags;
	deadline_ = info.deadline;
	bindatas_ = info.datas;

	return false;
}

//-------------------------------------------------------------------------------------
thread::TPTask::TPTaskState DBTaskQueryAccount::presentMainThreadCommitted()
{
	DEBUG_MSG(fmt::format("Dbmgr::queryAccount: {}, success={}, flags={}, deadline={}.\n", 
		 accountName_.c_str(), success_, flags_, deadline_));

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	(*pBundle).newMessage(BaseappInterface::onQueryAccountCBFromDbmgr);
	(*pBundle) << pdbi_->dbIndex();
	(*pBundle) << accountName_;
	(*pBundle) << password_;
	(*pBundle) << dbid_;
	(*pBundle) << success_;
	(*pBundle) << entityID_;
	(*pBundle) << flags_;
	(*pBundle) << deadline_;

	if(success_)
	{
		pBundle->appendBlob(bindatas_.data(), bindatas_.length());
		pBundle->append(s_);
	}
	else
	{
		(*pBundle) << error_;
	}

	if(!this->send(pBundle))
	{
		ERROR_MSG(fmt::format("DBTaskQueryAccount::presentMainThread: channel({}) not found.\n", addr_.c_str()));
		Network::Bundle::reclaimPoolObject(pBundle);
	}

	return EntityDBTask::presentMainThreadCommitted();
}

//-------------------------------------------------------------------------------------
thread::TPTask::TPTaskState DBTaskQueryAccount::presentMainThreadFailed()
{
	// BaseApp 依赖失败回调移除 PendingLogin；清空查询数据后复用现有失败分支可避免登录状态泄漏。
	// BaseApp relies on the failure callback to remove PendingLogin; clearing query data and reusing that branch prevents login-state leaks.
	success_ = false;
	s_->clear(false);
	dbid_ = 0;
	flags_ = 0;
	deadline_ = 0;
	bindatas_.clear();
	error_ = transactionFailureError();
	return presentMainThreadCommitted();
}

//-------------------------------------------------------------------------------------
DBTaskAccountOnline::DBTaskAccountOnline(const Network::Address& addr, std::string& accountName,
		COMPONENT_ID componentID, ENTITY_ID entityID):
EntityDBTask(addr, entityID, 0),
accountName_(accountName),
componentID_(componentID)
{
}

//-------------------------------------------------------------------------------------
DBTaskAccountOnline::~DBTaskAccountOnline()
{
}

//-------------------------------------------------------------------------------------
bool DBTaskAccountOnline::db_thread_process()
{
	return false;
}

//-------------------------------------------------------------------------------------
thread::TPTask::TPTaskState DBTaskAccountOnline::presentMainThreadCommitted()
{
	DEBUG_MSG(fmt::format("Dbmgr::onAccountOnline: componentID:{}, entityID:{}.\n", componentID_, EntityDBTask_entityID()));

	/*
	// 如果没有连接db则从log中查找账号是否还在线
	if(!pDBInterface_)
	{
		PROXICES_ONLINE_LOG::iterator iter = proxicesOnlineLogs_.find(accountName_);
		if(iter != proxicesOnlineLogs_.end())
		{
			iter->second.cid = componentID_;
			iter->second.eid = entityID_;
		}
		else
		{
			proxicesOnlineLogs_[accountName].cid = componentID_;
			proxicesOnlineLogs_[accountName].eid = entityID_;
		}
	}
	*/

	return EntityDBTask::presentMainThreadCommitted();
}

//-------------------------------------------------------------------------------------
DBTaskEntityOffline::DBTaskEntityOffline(const Network::Address& addr, DBID dbid, ENTITY_SCRIPT_UID sid,
	COMPONENT_ID ownerID, ENTITY_ID entityID):
EntityDBTask(addr, entityID, dbid),
sid_(sid),
ownerID_(ownerID)
{
}

//-------------------------------------------------------------------------------------
DBTaskEntityOffline::~DBTaskEntityOffline()
{
}

//-------------------------------------------------------------------------------------
bool DBTaskEntityOffline::db_thread_process()
{
	KBEEntityLogTable* pELTable = static_cast<KBEEntityLogTable*>
		(EntityTables::findByInterfaceName(pdbi_->name()).findKBETable(KBE_TABLE_PERFIX "_entitylog"));

	KBE_ASSERT(pELTable);

	const KBEEntityLogTable::Owner expected{ownerID_, EntityDBTask_entityID()};
	if (!pELTable->eraseEntityLog(pdbi_, EntityDBTask_entityDBID(), sid_, ownerID_ ? &expected : nullptr))
	{
		ERROR_MSG(fmt::format("DBTaskEntityOffline: failed to remove online record, dbid={}, sid={}, owner={}, entityID={}.\n",
			EntityDBTask_entityDBID(), sid_, ownerID_, expected.entityID));
		requestRollback();
	}
	return false;
}

//-------------------------------------------------------------------------------------
thread::TPTask::TPTaskState DBTaskEntityOffline::presentMainThreadCommitted()
{
	DEBUG_MSG(fmt::format("Dbmgr::onEntityOffline: {}, entityType={}.\n", EntityDBTask_entityDBID(), sid_));
	return EntityDBTask::presentMainThreadCommitted();
}

//-------------------------------------------------------------------------------------
DBTaskAccountLogin::DBTaskAccountLogin(const Network::Address& addr,
									   COMPONENT_ID routeComponentID,
									   std::string& loginName, 
									   std::string& accountName, 
									   std::string& password, 
									   SERVER_ERROR_CODE retcode,
									   std::string& postdatas, 
									   std::string& getdatas,
									   bool needCheckPassword) :
DBTask(addr),
loginName_(loginName),
accountName_(accountName),
password_(password),
postdatas_(postdatas),
getdatas_(getdatas),
interfacesRetcode_(retcode),
retcode_(retcode),
componentID_(0),
entityID_(0),
dbid_(0),
flags_(0),
deadline_(0),
needCheckPassword_(needCheckPassword),
serverGroupID_(0)
{
	bindRouteComponent(routeComponentID);
}

//-------------------------------------------------------------------------------------
DBTaskAccountLogin::~DBTaskAccountLogin()
{
}

//-------------------------------------------------------------------------------------
bool DBTaskAccountLogin::db_thread_process()
{
	// 如果Interfaces已经判断不成功就没必要继续下去
	if(interfacesRetcode_ != SERVER_SUCCESS)
	{
		ERROR_MSG(fmt::format("DBTaskAccountLogin::db_thread_process(): interfaces report failed(errcode={})!\n", interfacesRetcode_));
		return false;
	}

	// 数据库异常会从头重放整个任务，每次尝试必须从干净的输出状态开始。
	// Database exceptions replay the whole task, so every attempt must begin with clean output state.
	retcode_ = SERVER_ERR_OP_FAILED;
	componentID_ = 0;
	entityID_ = 0;
	dbid_ = 0;
	flags_ = 0;
	deadline_ = 0;
	serverGroupID_ = 0;

	if(accountName_.size() == 0)
	{
		ERROR_MSG(fmt::format("DBTaskAccountLogin::db_thread_process(): accountName is NULL!\n"));
		retcode_ = SERVER_ERR_NAME;
		return false;
	}

	ScriptDefModule* pModule = EntityDef::findScriptModule(DBUtil::accountScriptName());

	if(pModule == NULL)
	{
		ERROR_MSG(fmt::format("DBTaskAccountLogin::db_thread_process(): not found account script[{}], login[{}] failed!\n", 
			DBUtil::accountScriptName(), accountName_));

		retcode_ = SERVER_ERR_SRV_NO_READY;
		return false;
	}

	EntityTables& entityTables = EntityTables::findByInterfaceName(pdbi_->name());
	KBEEntityLogTable* pELTable = static_cast<KBEEntityLogTable*>
		(entityTables.findKBETable(KBE_TABLE_PERFIX "_entitylog"));

	KBE_ASSERT(pELTable);

	KBEAccountTable* pTable = static_cast<KBEAccountTable*>(entityTables.findKBETable(KBE_TABLE_PERFIX "_accountinfos"));
	KBE_ASSERT(pTable);

	ACCOUNT_INFOS info;
	info.dbid = 0;
	info.flags = 0;
	info.deadline = 0;

	if(!pTable->queryAccount(pdbi_, accountName_, info))
	{
		flags_ = info.flags;
		deadline_ = info.deadline;

		if(ACCOUNT_TYPE(g_kbeSrvConfig.getLoginApp().account_type) != ACCOUNT_TYPE_NORMAL)
		{
			if (email_isvalid(accountName_.c_str()))
			{
				ERROR_MSG(fmt::format("DBTaskAccountLogin::db_thread_process(): account[{}] is email, autocreate failed!\n", 
					accountName_));

				retcode_ = SERVER_ERR_CANNOT_USE_MAIL;
				return false;
			}
		}

		if (g_kbeSrvConfig.getDBMgr().notFoundAccountAutoCreate || 
			(g_kbeSrvConfig.interfacesAddrs().size() > 0 && !needCheckPassword_/*第三方处理成功则自动创建账号*/))
		{
			if(!DBTaskCreateAccount::writeAccount(pdbi_, accountName_, password_, postdatas_, info) || info.dbid == 0 || info.flags != ACCOUNT_FLAG_NORMAL)
			{
				ERROR_MSG(fmt::format("DBTaskAccountLogin::db_thread_process(): writeAccount[{}] error!\n",
					accountName_));

				retcode_ = SERVER_ERR_DB;
				return false;
			}

			INFO_MSG(fmt::format("DBTaskAccountLogin::db_thread_process(): not found account[{}], autocreate successfully!\n", 
				accountName_));

			info.password = KBE_MD5::getDigest(password_.data(), (int)password_.length());
		}
		else
		{
			ERROR_MSG(fmt::format("DBTaskAccountLogin::db_thread_process(): not found account[{}], login failed!\n", 
				accountName_));

			retcode_ = SERVER_ERR_NOT_FOUND_ACCOUNT;
			return false;
		}
	}

	if(info.dbid == 0)
		return false;

	if(info.flags != ACCOUNT_FLAG_NORMAL)
	{
		flags_ = info.flags;
		return false;
	}

	if (needCheckPassword_ || g_kbeSrvConfig.interfacesAddrs().size() == 0)
	{
		if (kbe_stricmp(info.password.c_str(), KBE_MD5::getDigest(password_.data(), (int)password_.length()).c_str()) != 0)
		{
			retcode_ = SERVER_ERR_PASSWORD;
			return false;
		}
	}

	pTable->updateCount(pdbi_, accountName_, info.dbid);

	retcode_ = SERVER_ERR_ACCOUNT_IS_ONLINE;
	KBEEntityLogTable::EntityLog entitylog;
	bool success = !pELTable->queryEntity(pdbi_, info.dbid, entitylog, pModule->getUType());

	// 如果有在线纪录
	if(!success)
	{
		componentID_ = entitylog.componentID;
		entityID_ = entitylog.entityID;
		
		if(entitylog.serverGroupID != (uint64)getUserUID())
		{
			serverGroupID_ = entitylog.serverGroupID;
			retcode_ = SERVER_ERR_ACCOUNT_LOGIN_ANOTHER_SERVER;
		}
	}
	else
	{
		retcode_ = SERVER_SUCCESS;
	}

	dbid_ = info.dbid;
	flags_ = info.flags;
	deadline_ = info.deadline;
	return false;
}

//-------------------------------------------------------------------------------------
thread::TPTask::TPTaskState DBTaskAccountLogin::presentMainThreadCommitted()
{
	DEBUG_MSG(fmt::format("Dbmgr::onAccountLogin:loginName={}, accountName={}, success={}, componentID={}, entityID={}, dbid={}, flags={}, deadline={}.\n", 
		loginName_,
		accountName_,
		retcode_,
		componentID_,
		entityID_,
		dbid_,
		flags_,
		deadline_
		));

	if(serverGroupID_ > 0)
	{
		ERROR_MSG(fmt::format("DBTaskAccountLogin::presentMainThread: entitylog serverGroupID not match. loginName={}, accountName={}, self={}\n", 
			loginName_, accountName_, serverGroupID_, (uint64)getUserUID()));
		
		componentID_ = 0;
		entityID_ = 0;
	}
	
	// 一个用户登录， 构造一个数据库查询指令并加入到执行队列， 执行完毕将结果返回给loginapp
	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	(*pBundle).newMessage(LoginappInterface::onLoginAccountQueryResultFromDbmgr);

	(*pBundle) << retcode_;
	(*pBundle) << loginName_;
	(*pBundle) << accountName_;
	(*pBundle) << password_;
	(*pBundle) << needCheckPassword_;
	(*pBundle) << componentID_;   // 如果大于0则表示账号还存活在某个baseapp上
	(*pBundle) << entityID_;
	(*pBundle) << dbid_;
	(*pBundle) << flags_;
	(*pBundle) << deadline_;
	(*pBundle).appendBlob(getdatas_);

	if(!this->send(pBundle))
	{
		ERROR_MSG(fmt::format("DBTaskAccountLogin::presentMainThread: channel({}) not found.\n", addr_.c_str()));
		Network::Bundle::reclaimPoolObject(pBundle);
	}

	return DBTask::presentMainThreadCommitted();
}

//-------------------------------------------------------------------------------------
thread::TPTask::TPTaskState DBTaskAccountLogin::presentMainThreadFailed()
{
	// 提交失败后账号数据和在线记录都不可信，使用既有数据库错误响应并清除实体定位信息。
	// Account data and online records are unreliable after commit failure, so use the existing database error and clear entity routing data.
	retcode_ = SERVER_ERR_DB;
	componentID_ = 0;
	entityID_ = 0;
	dbid_ = 0;
	flags_ = 0;
	deadline_ = 0;
	serverGroupID_ = 0;
	return presentMainThreadCommitted();
}

//-------------------------------------------------------------------------------------
DBTaskQueryEntity::DBTaskQueryEntity(const Network::Channel& requester, const Network::Channel& owner,
	int8 queryMode, const std::string& entityType, DBID dbid, CALLBACK_ID callbackID, ENTITY_ID entityID):
EntityDBTask(requester.addr(), entityID, dbid),
queryMode_(queryMode),
entityType_(entityType),
dbid_(dbid),
ownerAddress_(owner.addr()),
ownerID_(owner.componentID()),
requesterSession_(requester.sessionEpoch()),
ownerSession_(owner.sessionEpoch()),
scriptID_(0),
callbackID_(callbackID),
success_(false),
s_(NULL),
entityID_(entityID),
wasActive_(false),
wasActiveCID_(0),
wasActiveEntityID_(0),
serverGroupID_(0)
{
	// 只复制路由信息，不让数据库线程持有 Channel。在线记录归目标进程，回包只归请求进程。
	bindRouteComponent(requester.componentID());
	s_ = MemoryStream::createPoolObject(OBJECTPOOL_POINT);
}

//-------------------------------------------------------------------------------------
DBTaskQueryEntity::~DBTaskQueryEntity()
{
	MemoryStream::reclaimPoolObject(s_);
}

//-------------------------------------------------------------------------------------
bool DBTaskQueryEntity::db_thread_process()
{
	// 事务重试不能复用前一次的字节或在线状态。
	s_->clear(false);
	success_ = false;
	wasActive_ = false;
	wasActiveCID_ = 0;
	wasActiveEntityID_ = 0;
	serverGroupID_ = 0;
	EntityTables& entityTables = EntityTables::findByInterfaceName(pdbi_->name());
	ScriptDefModule* pModule = EntityDef::findScriptModule(entityType_.c_str());
	if (!pModule)
		return false;
	scriptID_ = pModule->getUType();

	if (entityTables.queryEntity(pdbi_, dbid_, s_, pModule))
	{
		// 先写log， 如果写失败则可能这个entity已经在线
		KBEEntityLogTable* pELTable = static_cast<KBEEntityLogTable*>
			(entityTables.findKBETable(KBE_TABLE_PERFIX "_entitylog"));

		KBE_ASSERT(pELTable);

		// 只有成功插入在线记录才允许构造实体；异常交给线程池回滚并按后端策略重试。
		success_ = pELTable->logEntity(pdbi_, ownerAddress_.ipAsString(), ownerAddress_.port, dbid_,
			ownerID_, entityID_, scriptID_);

		if(!success_)
		{
			KBEEntityLogTable::EntityLog entitylog{};
			if (!pELTable->queryEntity(pdbi_, dbid_, entitylog, scriptID_))
				return false;

			if(entitylog.serverGroupID != (uint64)getUserUID())
			{
				success_ = false;
				serverGroupID_ = entitylog.serverGroupID;
				return false;
			}
			
			// 不可路由的在线记录不能编码成已激活，否则接收端会因引用无效拒收整个回包。
			wasActive_ = entitylog.componentID > 0 && entitylog.entityID > 0;
			wasActiveCID_ = entitylog.componentID;
			wasActiveEntityID_ = entitylog.entityID;
		}
	}

	return false;
}

//-------------------------------------------------------------------------------------
Network::Bundle* DBTaskQueryEntity::newReply(int8 queryMode)
{
	auto* bundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	if (queryMode == 0)
		bundle->newMessage(BaseappInterface::onCreateEntityFromDBIDCallback);
	else if (queryMode == 1)
		bundle->newMessage(BaseappInterface::onCreateEntityAnywhereFromDBIDCallback);
	else
		bundle->newMessage(BaseappInterface::onCreateEntityRemotelyFromDBIDCallback);
	return bundle;
}

thread::TPTask::TPTaskState DBTaskQueryEntity::presentMainThreadCommitted()
{
	DEBUG_MSG(fmt::format("Dbmgr::DBTaskQueryEntity: {}, dbid={}, entityID={}, wasActive={}, queryMode={}, componentID={}, success={}.\n", 
		entityType_, dbid_, entityID_, wasActive_, ((int)queryMode_), ownerID_, success_));

	if(serverGroupID_ > 0)
	{
		ERROR_MSG(fmt::format("DBTaskQueryEntity::presentMainThread: entitylog serverGroupID not match. {}, dbid={}, serverGroupID={}， currentServerGroupID={}!\n",
			entityType_, dbid_, serverGroupID_, (uint64)getUserUID()));
	}
	
	auto& dbmgr = Dbmgr::getSingleton();
	auto* requester = dbmgr.networkInterface().findChannel(addr_);
	const bool canReply = requester && !requester->isDestroyed() && !requester->condemn() &&
		requester->componentID() == routeComponentID_ && requester->sessionEpoch() == requesterSession_ &&
		Components::getSingleton().isExpectedComponentChannel(BASEAPP_TYPE, requester);
	if (success_)
	{
		const DBIDCreation creation{entityID_, dbid_, scriptID_, pdbi_->dbIndex(), routeComponentID_,
			requesterSession_, ownerID_, ownerSession_, timestamp() + uint64(300 * stampsPerSecond())};
		if (!transactionCommitted() || !canReply || !dbmgr.trackDBIDCreation(creation))
		{
			dbmgr.rollbackDBIDCreation(creation);
			success_ = false;
		}
	}
	if (!canReply)
	{
		ERROR_MSG(fmt::format("DBTaskQueryEntity: requester {} disconnected, entityID={}.\n", routeComponentID_, entityID_));
		return EntityDBTask::presentMainThreadCommitted();
	}

	Network::Bundle* pBundle = newReply(queryMode_);
	(*pBundle) << ownerID_;
	(*pBundle) << pdbi_->dbIndex();
	(*pBundle) << entityType_;
	(*pBundle) << dbid_;
	(*pBundle) << callbackID_;
	(*pBundle) << success_;
	(*pBundle) << entityID_;
	(*pBundle) << wasActive_;

	if(wasActive_)
	{
		(*pBundle) << wasActiveCID_;
		(*pBundle) << wasActiveEntityID_;
	}

	if(success_)
	{
		pBundle->append(s_);
	}

	requester->send(pBundle);

	return EntityDBTask::presentMainThreadCommitted();
}

//-------------------------------------------------------------------------------------
thread::TPTask::TPTaskState DBTaskQueryEntity::presentMainThreadFailed()
{
	// 提交结果未知时可能已登记，但一定不会发出创建请求，按本次归属做条件删除。
	if (transactionResult() != DB_TRANSACTION_UNKNOWN)
		success_ = false;
	s_->clear(false);
	wasActive_ = false;
	wasActiveCID_ = 0;
	wasActiveEntityID_ = 0;
	serverGroupID_ = 0;
	return presentMainThreadCommitted();
}

//-------------------------------------------------------------------------------------
DBTaskServerLog::DBTaskServerLog():
DBTask()
{
}

//-------------------------------------------------------------------------------------
DBTaskServerLog::~DBTaskServerLog()
{
}

//-------------------------------------------------------------------------------------
bool DBTaskServerLog::db_thread_process()
{
	EntityTables& entityTables = EntityTables::findByInterfaceName(pdbi_->name());
	KBEServerLogTable* pTable = static_cast<KBEServerLogTable*>(entityTables.findKBETable(KBE_TABLE_PERFIX "_serverlog"));
	KBE_ASSERT(pTable);
	
	pTable->updateServer(pdbi_);
	return false;
}

//-------------------------------------------------------------------------------------
thread::TPTask::TPTaskState DBTaskServerLog::presentMainThreadCommitted()
{
	DEBUG_MSG(fmt::format("Dbmgr::DBTaskServerLog()\n"));
	return DBTask::presentMainThreadCommitted();
}

//-------------------------------------------------------------------------------------
DBTaskEraseBaseappEntityLog::DBTaskEraseBaseappEntityLog(COMPONENT_ID componentID) :
	DBTask(),
	componentID_(componentID),
	success_(false)
{
}

//-------------------------------------------------------------------------------------
DBTaskEraseBaseappEntityLog::~DBTaskEraseBaseappEntityLog()
{
}

//-------------------------------------------------------------------------------------
bool DBTaskEraseBaseappEntityLog::db_thread_process()
{
	EntityTables& entityTables = EntityTables::findByInterfaceName(pdbi_->name());
	KBEEntityLogTable* pELTable = static_cast<KBEEntityLogTable*>(entityTables.findKBETable(KBE_TABLE_PERFIX "_entitylog"));

	if (!pELTable)
	{
		success_ = true;
		return false;
	}

	success_ = pELTable->eraseBaseappEntityLog(pdbi_, componentID_);
	return false;
}

//-------------------------------------------------------------------------------------
thread::TPTask::TPTaskState DBTaskEraseBaseappEntityLog::presentMainThreadCommitted()
{
	WARNING_MSG(fmt::format("Dbmgr::DBTaskEraseBaseappEntityLog(): erase all baseapp({}) entitylogs! success={}, dbInterface={}\n", 
		componentID_, success_, pdbi_->name()));

	return DBTask::presentMainThreadCommitted();
}

//-------------------------------------------------------------------------------------
}
