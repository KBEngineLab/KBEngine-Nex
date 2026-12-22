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


#include "baseapp.h"
#include "server/bounded_stream_reader.h"
#include "server/client_request_guard.h"
#include "server/component_routing_guard.h"
#include "server/interfaces_payload_guard.h"
#include "proxy.h"
#include "entity.h"
#include "space.h"
#include "baseapp_interface.h"
#include "entity_remotemethod.h"
#include "archiver.h"
#include "backuper.h"
#include "initprogress_handler.h"
#include "restore_entity_handler.h"
#include "entity_messages_forward_handler.h"
#include "forward_message_over_handler.h"
#include "sync_entitystreamtemplate_handler.h"
#include "server/asyncio_helper.h"
#include "server/script_stage_metrics.h"
#include "common/timestamp.h"
#include "common/kbeversion.h"
#include "common/sha1.h"
#include "network/common.h"
#include "network/tcp_packet.h"
#include "network/udp_packet.h"
#include "network/fixed_messages.h"
#include "network/encryption_filter.h"
#include "network/threshold_hysteresis.h"
#include "server/components.h"
#include "server/telnet_server.h"
#include "server/py_file_descriptor.h"
#include "server/sendmail_threadtasks.h"
#include "math/math.h"
#include "pyscript/py_memorystream.h"
#include "client_lib/client_interface.h"

#include "../../server/baseappmgr/baseappmgr_interface.h"
#include "../../server/cellappmgr/cellappmgr_interface.h"
#include "../../server/baseapp/baseapp_interface.h"
#include "../../server/cellapp/cellapp_interface.h"
#include "../../server/dbmgr/dbmgr_interface.h"
#include "../../server/loginapp/loginapp_interface.h"

namespace KBEngine{
	
ServerConfig g_serverConfig;
KBE_SINGLETON_INIT(Baseapp);

namespace
{
const size_t ENTITY_TYPE_MAX_LENGTH = 128;

bool validateDBIDCallbackHeader(const MemoryStream& stream, bool hasSourceComponent)
{
	BoundedStreamReader reader(stream);
	COMPONENT_ID sourceComponentID = 0;
	COMPONENT_ID targetComponentID = 0;
	uint16 dbInterfaceIndex = 0;
	DBID entityDBID = 0;
	CALLBACK_ID callbackID = 0;
	bool success = false;
	ENTITY_ID entityID = 0;
	bool wasActive = false;
	if (hasSourceComponent && (!reader.read(sourceComponentID) || sourceComponentID == 0))
		return false;
	return reader.read(targetComponentID) && targetComponentID > 0 &&
		reader.read(dbInterfaceIndex) &&
		reader.skipString(ENTITY_TYPE_MAX_LENGTH, false) &&
		reader.read(entityDBID) && entityDBID > 0 &&
		reader.read(callbackID) && reader.read(success) &&
		reader.read(entityID) && reader.read(wasActive) &&
		(!wasActive || (reader.read(sourceComponentID) && sourceComponentID > 0 &&
			reader.read(entityID) && entityID > 0));
}

bool validateRestoreSpaceCallbackHeader(const MemoryStream& stream)
{
	BoundedStreamReader reader(stream);
	COMPONENT_ID baseappID = 0;
	COMPONENT_ID cellappID = 0;
	SPACE_ID spaceID = 0;
	ENTITY_ID spaceEntityID = 0;
	ENTITY_SCRIPT_UID scriptType = 0;
	bool destroyed = false;
	CellRecovery::LegacyRestoreSource source;
	return reader.read(baseappID) && baseappID > 0 &&
		reader.read(cellappID) &&
		reader.read(spaceID) && spaceID > 0 &&
		reader.read(spaceEntityID) && spaceEntityID > 0 &&
		reader.read(scriptType) && reader.read(destroyed) && (destroyed || cellappID > 0) &&
		source.read(reader) && reader.empty();
}

bool validateEntityCallbackHeader(const MemoryStream& stream)
{
	BoundedStreamReader reader(stream);
	CALLBACK_ID callbackID = 0;
	ENTITY_ID entityID = 0;
	COMPONENT_ID componentID = 0;
	return reader.read(callbackID) && reader.skipString(ENTITY_TYPE_MAX_LENGTH, false) &&
		reader.read(entityID) && entityID > 0 && reader.read(componentID) && componentID > 0 &&
		reader.empty();
}
}

// 创建一个用于生成实体的字典，包含了实体所有的持久化属性和数据
PyObject* createDictDataFromPersistentStream(MemoryStream& s, const char* entityType)
{
	PyObject* pyDict = PyDict_New();
	ScriptDefModule* pScriptModule = EntityDef::findScriptModule(entityType);

	if (!pScriptModule)
	{
		ERROR_MSG(fmt::format("Baseapp::createDictDataFromPersistentStream: not found script[{}]!\n",
			entityType));

		return pyDict;
	}

	// 先将celldata中的存储属性取出
	ScriptDefModule::PROPERTYDESCRIPTION_MAP& propertyDescrs = pScriptModule->getPersistentPropertyDescriptions();
	ScriptDefModule::PROPERTYDESCRIPTION_MAP::const_iterator iter = propertyDescrs.begin();

	try
	{
		for (; iter != propertyDescrs.end(); ++iter)
		{
			PropertyDescription* propertyDescription = iter->second;
			const char* attrname = propertyDescription->getName();
			PyObject* pyVal = NULL;

			if (propertyDescription->getDataType()->type() == DATA_TYPE_ENTITY_COMPONENT)
			{
				EntityComponentType* pComponentType =
					static_cast<EntityComponentType*>(propertyDescription->getDataType());

				// 无 Cell 的宿主不会产生纯 Cell 组件数据，加载字段集合必须与建表和写流保持一致。
				// An owner without a Cell part cannot produce Cell-only component data, so loading must match schema and write filtering.
				if (!pScriptModule->hasCell() && !propertyDescription->hasBase())
					continue;

				// 空组件没有数据库字段，MySQL 子表不会向流中写入存在位。
				// A component without persistent fields has no database columns, so its MySQL child table emits no presence bit.
				if (pComponentType->pScriptDefModule()->getPersistentPropertyDescriptions().empty())
					continue;

				bool hasComponentData = false;
				s >> hasComponentData;

				if (hasComponentData)
				{
					// 纯 Cell 组件恢复为 cellData 字典；含 Base 的组件恢复为脚本组件对象。
					// A Cell-only component restores into a cellData dictionary, while a Base component restores into its script object.
					if (!propertyDescription->hasBase())
					{
						pyVal = pComponentType->createCellDataFromPersistentStream(&s);
					}
					else
					{
						pyVal = pComponentType->createFromPersistentStream(pScriptModule, &s);
					}
				}
				else
				{
					// 组件定义晚于实体存档时，构造当前定义的默认值，保持旧数据可加载。
					// When the component definition postdates the archived entity, construct current defaults so legacy rows remain loadable.
					if (!propertyDescription->hasBase())
						pyVal = pComponentType->createCellDataFromPersistentStream(NULL);
					else
						pyVal = propertyDescription->getDataType()->parseDefaultStr("");
				}
			}
			else
			{
				pyVal = propertyDescription->createFromPersistentStream(&s);
			}

			// 纯 Cell 组件以字典承载，必须使用持久化类型校验；Base 组件仍使用严格的组件对象校验。
			// A Cell-only component is represented by a dictionary and needs persistent-type validation; a Base component keeps strict object validation.
			bool isSameType = propertyDescription->getDataType()->type() == DATA_TYPE_ENTITY_COMPONENT &&
				!propertyDescription->hasBase() ?
				static_cast<EntityComponentType*>(propertyDescription->getDataType())->isSamePersistentType(pyVal) :
				propertyDescription->getDataType()->isSameType(pyVal);

			if (!isSameType)
			{
				if (pyVal)
				{
					Py_DECREF(pyVal);
				}

				ERROR_MSG(fmt::format("Baseapp::createDictDataFromPersistentStream: {}.{} error, set to default!\n",
					entityType, attrname));

				// 失败回退必须保留运行域所需的对象形态，Cell-only 组件不能替换为 Base 组件对象。
				// Failure fallback must preserve the runtime-domain representation; a Cell-only component cannot become a Base component object.
				if (propertyDescription->getDataType()->type() == DATA_TYPE_ENTITY_COMPONENT &&
					!propertyDescription->hasBase())
				{
					pyVal = static_cast<EntityComponentType*>(propertyDescription->getDataType())->
						createCellDataFromPersistentStream(NULL);
				}
				else
				{
					pyVal = propertyDescription->getDataType()->parseDefaultStr("");
				}
			}

			PyDict_SetItemString(pyDict, attrname, pyVal);
			Py_DECREF(pyVal);
		}

		if (pScriptModule->hasCell())
		{
#ifdef CLIENT_NO_FLOAT
			int32 v1, v2, v3;
			int32 vv1, vv2, vv3;
#else
			float v1, v2, v3;
			float vv1, vv2, vv3;
#endif

			s >> v1 >> v2 >> v3;
			s >> vv1 >> vv2 >> vv3;

			PyObject* position = PyTuple_New(3);
			PyTuple_SET_ITEM(position, 0, PyFloat_FromDouble((float)v1));
			PyTuple_SET_ITEM(position, 1, PyFloat_FromDouble((float)v2));
			PyTuple_SET_ITEM(position, 2, PyFloat_FromDouble((float)v3));

			PyObject* direction = PyTuple_New(3);
			PyTuple_SET_ITEM(direction, 0, PyFloat_FromDouble((float)vv1));
			PyTuple_SET_ITEM(direction, 1, PyFloat_FromDouble((float)vv2));
			PyTuple_SET_ITEM(direction, 2, PyFloat_FromDouble((float)vv3));

			PyDict_SetItemString(pyDict, "position", position);
			PyDict_SetItemString(pyDict, "direction", direction);

			Py_DECREF(position);
			Py_DECREF(direction);
		}
	}
	catch (MemoryStreamException & e)
	{
		e.PrintPosError();

		for (; iter != propertyDescrs.end(); ++iter)
		{
			PropertyDescription* propertyDescription = iter->second;

			const char* attrname = propertyDescription->getName();

			ERROR_MSG(fmt::format("Baseapp::createDictDataFromPersistentStream: set({}.{}) to default!\n",
				entityType, attrname));

			PyObject* pyVal = propertyDescription->getDataType()->parseDefaultStr("");

			PyDict_SetItemString(pyDict, attrname, pyVal);
			Py_DECREF(pyVal);
		}

		PyObject* position = PyTuple_New(3);
		PyTuple_SET_ITEM(position, 0, PyFloat_FromDouble(0.f));
		PyTuple_SET_ITEM(position, 1, PyFloat_FromDouble(0.f));
		PyTuple_SET_ITEM(position, 2, PyFloat_FromDouble(0.f));

		PyObject* direction = PyTuple_New(3);
		PyTuple_SET_ITEM(direction, 0, PyFloat_FromDouble(0.f));
		PyTuple_SET_ITEM(direction, 1, PyFloat_FromDouble(0.f));
		PyTuple_SET_ITEM(direction, 2, PyFloat_FromDouble(0.f));

		PyDict_SetItemString(pyDict, "position", position);
		PyDict_SetItemString(pyDict, "direction", direction);

		Py_DECREF(position);
		Py_DECREF(direction);
	}

	return pyDict;
}

//-------------------------------------------------------------------------------------
Baseapp::Baseapp(Network::EventDispatcher& dispatcher, 
			 Network::NetworkInterface& ninterface, 
			 COMPONENT_TYPE componentType,
			 COMPONENT_ID componentID):
	EntityApp<Entity>(dispatcher, ninterface, componentType, componentID),
	loopCheckTimerHandle_(),
	pBaseAppData_(NULL),
	pendingLoginMgr_(ninterface),
	forward_messagebuffer_(ninterface),
	pBackuper_(),
	numProxices_(0),
	pTelnetServer_(NULL),
	pRestoreEntityHandlers_(),
	pResmgrTimerHandle_(),
	pInitProgressHandler_(NULL),
	flags_(APP_FLAGS_NONE),
	pBundleImportEntityDefDatas_(NULL),
	volatileBackpressuredProxies_(),
	volatileBackpressureSuppressions_(0),
	volatileBackpressureResumes_(0),
	volatileBackpressureEvaluations_(0),
	volatileBackpressureMaxPendingSegments_(0),
	volatileBackpressureMaxPendingBytes_(0),
	staleClientInputNoCellDrops_(0)
{
	KBEngine::Network::MessageHandlers::pMainMessageHandlers = &BaseappInterface::messageHandlers;

	// hook entitycall
	static EntityCall::EntityCallCallHookFunc entityCallHookFunc = std::bind(&Baseapp::createEntityCallCallEntityRemoteMethod, this,
		std::placeholders::_1, std::placeholders::_2);

	EntityCall::setEntityCallCallHookFunc(&entityCallHookFunc);
}

//-------------------------------------------------------------------------------------
Baseapp::~Baseapp()
{
	// 不需要主动释放
	pInitProgressHandler_ = NULL;

	EntityCall::resetCallHooks();
}

//-------------------------------------------------------------------------------------	
ShutdownHandler::CAN_SHUTDOWN_STATE Baseapp::canShutdown()
{
	Components::COMPONENTS& cellapp_components = Components::getSingleton().getComponents(CELLAPP_TYPE);
	if (cellapp_components.size() > 0)
	{
		std::string s;
		for (size_t i = 0; i < cellapp_components.size(); ++i)
		{
			s += fmt::format("{}, ", cellapp_components[i].cid);
		}

		INFO_MSG(fmt::format("Baseapp::canShutdown(): Waiting for cellapp[{}] destruction!\n",
			s));

		return ShutdownHandler::CAN_SHUTDOWN_STATE_FALSE;
	}

	if (getEntryScript().get() && PyObject_HasAttrString(getEntryScript().get(), "onReadyForShutDown") > 0)
	{
		// 所有脚本都加载完毕
		PyObject* pyResult = PyObject_CallMethod(getEntryScript().get(),
			const_cast<char*>("onReadyForShutDown"),
			const_cast<char*>(""));

		if (pyResult != NULL)
		{
			bool isReady = (pyResult == Py_True);
			Py_DECREF(pyResult);

			if (!isReady)
				return ShutdownHandler::CAN_SHUTDOWN_STATE_USER_FALSE;
		}
		else
		{
			SCRIPT_ERROR_CHECK();
			return ShutdownHandler::CAN_SHUTDOWN_STATE_USER_FALSE;
		}
	}

	int count = 0;
	Entities<Entity>::ENTITYS_MAP& entities = this->pEntities()->getEntities();
	Entities<Entity>::ENTITYS_MAP::iterator iter = entities.begin();
	for (; iter != entities.end(); ++iter)
	{
		//if(static_cast<Entity*>(iter->second.get())->hasDB())
		{
			count++;
		}
	}

	if (count > 0)
	{
		lastShutdownFailReason_ = "destroyHasDBBases";
		INFO_MSG(fmt::format("Baseapp::canShutdown(): Wait for the entity's into the database! The remaining {}.\n",
			count));

		return ShutdownHandler::CAN_SHUTDOWN_STATE_FALSE;
	}

	return ShutdownHandler::CAN_SHUTDOWN_STATE_TRUE;
}

//-------------------------------------------------------------------------------------	
void Baseapp::onShutdownBegin()
{
	EntityApp<Entity>::onShutdownBegin();

	// 通知脚本
	SCOPED_PROFILE(SCRIPTCALL_PROFILE);
	SCRIPT_OBJECT_CALL_ARGS1(getEntryScript().get(), const_cast<char*>("onBaseAppShutDown"), 
		const_cast<char*>("i"), 0, false);

	pRestoreEntityHandlers_.clear();
	cellLosses_.clear();
	confirmedCellLosses_.clear();
}

//-------------------------------------------------------------------------------------	
void Baseapp::onShutdown(bool first)
{
	EntityApp<Entity>::onShutdown(first);

	if(first)
	{
		// 通知脚本
		SCOPED_PROFILE(SCRIPTCALL_PROFILE);
		SCRIPT_OBJECT_CALL_ARGS1(getEntryScript().get(), const_cast<char*>("onBaseAppShutDown"), 
			const_cast<char*>("i"), 1, false);
	}

	Components::COMPONENTS& cellapp_components = Components::getSingleton().getComponents(CELLAPP_TYPE);
	if(cellapp_components.size() == 0)
	{
		int count = g_serverConfig.getBaseApp().perSecsDestroyEntitySize;
		Entities<Entity>::ENTITYS_MAP& entities =  this->pEntities()->getEntities();

		while(count > 0 && entities.size() > 0)
		{
			std::vector<ENTITY_ID> vecs;
			
			Entities<Entity>::ENTITYS_MAP::iterator iter = entities.begin();
			for(; iter != entities.end(); ++iter)
			{
				//if(static_cast<Entity*>(iter->second.get())->hasDB() && 
				//	static_cast<Entity*>(iter->second.get())->cellEntityCall() == NULL)
				{
					vecs.push_back(static_cast<Entity*>(iter->second.get())->id());

					if(--count == 0)
						break;
				}
			}

			std::vector<ENTITY_ID>::iterator iter1 = vecs.begin();
			for(; iter1 != vecs.end(); ++iter1)
			{
				Entity* e = this->findEntity((*iter1));
				if(!e)
					continue;
				
				this->destroyEntity((*iter1), true);
			}
		}
	}
}

//-------------------------------------------------------------------------------------	
void Baseapp::onShutdownEnd()
{
	EntityApp<Entity>::onShutdownEnd();

	// 通知脚本
	SCOPED_PROFILE(SCRIPTCALL_PROFILE);
	SCRIPT_OBJECT_CALL_ARGS1(getEntryScript().get(), const_cast<char*>("onBaseAppShutDown"), 
		const_cast<char*>("i"), 2, false);
}

//-------------------------------------------------------------------------------------		
bool Baseapp::initializeWatcher()
{
	ProfileVal::setWarningPeriod(stampsPerSecond() / g_kbeSrvConfig.gameUpdateHertz());
	// Publish zero-sample latency windows before the first script or timer callback.
	// 在首次脚本或 Timer 回调前发布零样本延迟窗口，避免空载场景缺少指标目录。
	SCRIPTCALL_PROFILE.initializeWatcher();
	ONTIMER_PROFILE.initializeWatcher();

	ScriptStageMetrics& scriptMetrics = scriptStageMetrics();
	WATCH_OBJECT("scriptStages/rpcCalls", &scriptMetrics, &ScriptStageMetrics::rpcCalls);
	WATCH_OBJECT("scriptStages/rpcSampleRate", &scriptMetrics, &ScriptStageMetrics::rpcSampleRate);
	for (int stageValue = 0; stageValue < SCRIPT_STAGE_COUNT; ++stageValue)
	{
		const ScriptStage stage = static_cast<ScriptStage>(stageValue);
		ScriptStageStats* pStats = &scriptMetrics.stats(stage);
		const std::string prefix = std::string("scriptStages/") + ScriptStageMetrics::stageName(stage);
		WATCH_OBJECT(prefix + "Calls", pStats, &ScriptStageStats::calls);
		WATCH_OBJECT(prefix + "SampledCalls", pStats, &ScriptStageStats::sampledCalls);
		WATCH_OBJECT(prefix + "TotalNanos", pStats, &ScriptStageStats::totalNanos);
		WATCH_OBJECT(prefix + "AverageNanos", pStats, &ScriptStageStats::averageNanos);
		WATCH_OBJECT(prefix + "MaxNanos", pStats, &ScriptStageStats::maxNanos);
		WATCH_OBJECT(prefix + "SlowOver1ms", pStats, &ScriptStageStats::slowOver1ms);
	}
	for (size_t slot = 0; slot < ScriptStageMetrics::SLOW_TOP_CAPACITY; ++slot)
	{
		SlowScriptStage* pSlow = const_cast<SlowScriptStage*>(&scriptMetrics.slow(slot));
		const std::string prefix = std::string("scriptStages/slow") + std::to_string(slot);
		WATCH_OBJECT(prefix + "Name", pSlow->name);
		WATCH_OBJECT(prefix + "Stage", pSlow->stageName);
		WATCH_OBJECT(prefix + "DurationNanos", pSlow->durationNanos);
	}

	WATCH_OBJECT("numProxices", this, &Baseapp::numProxices);
	WATCH_OBJECT("numClients", this, &Baseapp::numClients);
	WATCH_OBJECT("cellRecovery/heldScopes", this, &Baseapp::heldCellRecoveryScopes);
	WATCH_OBJECT("cellRecovery/confirmedRealLosses", this, &Baseapp::confirmedRealLosses);
	WATCH_OBJECT("cellRecovery/confirmedLossesWithBackup", this, &Baseapp::confirmedLossesWithBackup);
	WATCH_OBJECT("cellRecovery/stagedBackupReceipts", this, &Baseapp::stagedCellRecoveryReceipts);
	WATCH_OBJECT("cellRecovery/pendingActivations", this, &Baseapp::pendingRecoveryActivations);
	WATCH_OBJECT("cellRecovery/pendingPeers", this, &Baseapp::pendingCellRecoveryPeers);
	WATCH_OBJECT("load", this, &Baseapp::_getLoad);
	WATCH_OBJECT("network/clientVolatileBackpressure/activeClients", this, &Baseapp::volatileBackpressuredClients);
	WATCH_OBJECT("network/clientVolatileBackpressure/suppressions", this, &Baseapp::volatileBackpressureSuppressions);
	WATCH_OBJECT("network/clientVolatileBackpressure/resumes", this, &Baseapp::volatileBackpressureResumes);
	WATCH_OBJECT("network/clientVolatileBackpressure/evaluations", this, &Baseapp::volatileBackpressureEvaluations);
	WATCH_OBJECT("network/clientVolatileBackpressure/maxPendingSegments", this, &Baseapp::volatileBackpressureMaxPendingSegments);
	WATCH_OBJECT("network/clientVolatileBackpressure/maxPendingBytes", this, &Baseapp::volatileBackpressureMaxPendingBytes);
	WATCH_OBJECT("network/clientVolatileBackpressure/configuredHighSegments", this, &Baseapp::volatileBackpressureHighSegments);
	WATCH_OBJECT("network/clientVolatileBackpressure/configuredLowSegments", this, &Baseapp::volatileBackpressureLowSegments);
	WATCH_OBJECT("network/clientVolatileBackpressure/configuredHighBytes", this, &Baseapp::volatileBackpressureHighBytes);
	WATCH_OBJECT("network/clientVolatileBackpressure/configuredLowBytes", this, &Baseapp::volatileBackpressureLowBytes);
	WATCH_OBJECT("network/clientVolatileBackpressure/configuredWriteQueueMaxBytes", this, &Baseapp::kcpWriteQueueMaxBytes);
	WATCH_OBJECT("network/clientInput/staleNoCellDrops", this, &Baseapp::staleClientInputNoCellDrops);
	WATCH_OBJECT("stats/runningTime", &runningTime);
	return EntityApp<Entity>::initializeWatcher();
}

//-------------------------------------------------------------------------------------
bool Baseapp::installPyModules()
{
	Entity::installScript(getScript().getModule());
	Proxy::installScript(getScript().getModule());
	Space::installScript(getScript().getModule());
	EntityComponent::installScript(getScript().getModule());
	GlobalDataClient::installScript(getScript().getModule());

	registerScript(Entity::getScriptType());
	registerScript(Proxy::getScriptType());
	registerScript(Space::getScriptType());
	// 组件脚本必须在实体定义加载前继承已注册的 Base 侧类型，否则组件模块无法绑定可实例化的 Python 类型。
	// Component scripts must inherit the registered base-side type before entity definitions load, or their modules cannot bind an instantiable Python type.
	registerScript(EntityComponent::getScriptType());

	// 将app标记注册到脚本
	std::map<uint32, std::string> flagsmaps = createAppFlagsMaps();
	std::map<uint32, std::string>::iterator fiter = flagsmaps.begin();
	for (; fiter != flagsmaps.end(); ++fiter)
	{
		if (PyModule_AddIntConstant(getScript().getModule(), fiter->second.c_str(), fiter->first))
		{
			ERROR_MSG(fmt::format("Baseapp::onInstallPyModules: Unable to set KBEngine.{}.\n", fiter->second));
		}
	}

	// 注册创建entity的方法到py 
	APPEND_SCRIPT_MODULE_METHOD(getScript().getModule(),		time,							__py_gametime,												METH_VARARGS,			0);
	APPEND_SCRIPT_MODULE_METHOD(getScript().getModule(),		createEntity,					__py_createEntity,											METH_VARARGS,			0);
	APPEND_SCRIPT_MODULE_METHOD(getScript().getModule(),		createEntityLocally,			__py_createEntity,											METH_VARARGS,			0);
	APPEND_SCRIPT_MODULE_METHOD(getScript().getModule(), 		createEntityAnywhere,			__py_createEntityAnywhere,									METH_VARARGS,			0);
	APPEND_SCRIPT_MODULE_METHOD(getScript().getModule(),		createEntityRemotely,			__py_createEntityRemotely,									METH_VARARGS,			0);
	APPEND_SCRIPT_MODULE_METHOD(getScript().getModule(), 		createEntityFromDBID,			__py_createEntityFromDBID,									METH_VARARGS,			0);
	APPEND_SCRIPT_MODULE_METHOD(getScript().getModule(), 		createEntityAnywhereFromDBID,	__py_createEntityAnywhereFromDBID,							METH_VARARGS,			0);
	APPEND_SCRIPT_MODULE_METHOD(getScript().getModule(),		createEntityRemotelyFromDBID,	__py_createEntityRemotelyFromDBID,							METH_VARARGS,			0);
	APPEND_SCRIPT_MODULE_METHOD(getScript().getModule(), 		executeRawDatabaseCommand,		__py_executeRawDatabaseCommand,								METH_VARARGS,			0);
	APPEND_SCRIPT_MODULE_METHOD(getScript().getModule(), 		quantumPassedPercent,			__py_quantumPassedPercent,									METH_VARARGS,			0);
	APPEND_SCRIPT_MODULE_METHOD(getScript().getModule(), 		charge,							__py_charge,												METH_VARARGS,			0);
	APPEND_SCRIPT_MODULE_METHOD(getScript().getModule(), 		registerReadFileDescriptor,		PyFileDescriptor::__py_registerReadFileDescriptor,			METH_VARARGS,			0);
	APPEND_SCRIPT_MODULE_METHOD(getScript().getModule(), 		registerWriteFileDescriptor,	PyFileDescriptor::__py_registerWriteFileDescriptor,			METH_VARARGS,			0);
	APPEND_SCRIPT_MODULE_METHOD(getScript().getModule(), 		deregisterReadFileDescriptor,	PyFileDescriptor::__py_deregisterReadFileDescriptor,		METH_VARARGS,			0);
	APPEND_SCRIPT_MODULE_METHOD(getScript().getModule(), 		deregisterWriteFileDescriptor,	PyFileDescriptor::__py_deregisterWriteFileDescriptor,		METH_VARARGS,			0);
	// BaseApp 同时导出完成式接口，使服务器脚本模块与 Nex 2.8 的公共 API 保持一致。
	// BaseApp exports completion APIs as well, keeping the server script module aligned with the Nex 2.8 public API.
	APPEND_SCRIPT_MODULE_METHOD(getScript().getModule(), 		registerReadDataFileDescriptor,	PyFileDescriptor::__py_registerReadDataFileDescriptor,		METH_VARARGS,			0);
	APPEND_SCRIPT_MODULE_METHOD(getScript().getModule(), 		deregisterReadDataFileDescriptor,	PyFileDescriptor::__py_deregisterReadDataFileDescriptor,	METH_VARARGS,			0);
	APPEND_SCRIPT_MODULE_METHOD(getScript().getModule(), 		registerAcceptFileDescriptor,	PyFileDescriptor::__py_registerAcceptFileDescriptor,		METH_VARARGS,			0);
	APPEND_SCRIPT_MODULE_METHOD(getScript().getModule(), 		deregisterAcceptFileDescriptor,	PyFileDescriptor::__py_deregisterAcceptFileDescriptor,	METH_VARARGS,			0);
	APPEND_SCRIPT_MODULE_METHOD(getScript().getModule(), 		writeFileDescriptor,			PyFileDescriptor::__py_writeFileDescriptor,			METH_VARARGS,			0);
	APPEND_SCRIPT_MODULE_METHOD(getScript().getModule(),		reloadScript,					__py_reloadScript,											METH_VARARGS,			0);
	APPEND_SCRIPT_MODULE_METHOD(getScript().getModule(),		isShuttingDown,					__py_isShuttingDown,										METH_VARARGS,			0);
	APPEND_SCRIPT_MODULE_METHOD(getScript().getModule(),		address,						__py_address,												METH_VARARGS,			0);
	APPEND_SCRIPT_MODULE_METHOD(getScript().getModule(),		deleteEntityByDBID,				__py_deleteEntityByDBID,									METH_VARARGS,			0);
	APPEND_SCRIPT_MODULE_METHOD(getScript().getModule(),		lookUpEntityByDBID,				__py_lookUpEntityByDBID,									METH_VARARGS,			0);
	APPEND_SCRIPT_MODULE_METHOD(getScript().getModule(), 		setAppFlags,					__py_setFlags,												METH_VARARGS,			0);
	APPEND_SCRIPT_MODULE_METHOD(getScript().getModule(), 		getAppFlags,					__py_getFlags,												METH_VARARGS,			0);
		
	return EntityApp<Entity>::installPyModules();
}

//-------------------------------------------------------------------------------------
void Baseapp::onInstallPyModules()
{
	// 添加globalData, globalBases支持
	pBaseAppData_ = new GlobalDataClient(DBMGR_TYPE, GlobalDataServer::BASEAPP_DATA);
	registerPyObjectToScript("baseAppData", pBaseAppData_);

	if(PyModule_AddIntMacro(this->getScript().getModule(), LOG_ON_REJECT))
	{
		ERROR_MSG( "Baseapp::onInstallPyModules: Unable to set KBEngine.LOG_ON_REJECT.\n");
	}

	if(PyModule_AddIntMacro(this->getScript().getModule(), LOG_ON_ACCEPT))
	{
		ERROR_MSG( "Baseapp::onInstallPyModules: Unable to set KBEngine.LOG_ON_ACCEPT.\n");
	}

	if(PyModule_AddIntMacro(this->getScript().getModule(), LOG_ON_WAIT_FOR_DESTROY))
	{
		ERROR_MSG( "Baseapp::onInstallPyModules: Unable to set KBEngine.LOG_ON_WAIT_FOR_DESTROY.\n");
	}
}

//-------------------------------------------------------------------------------------
bool Baseapp::uninstallPyModules()
{	
	if(g_kbeSrvConfig.getBaseApp().profiles.open_pyprofile)
	{
		script::PyProfile::stop("kbengine");

		char buf[MAX_BUF];
		kbe_snprintf(buf, MAX_BUF, "baseapp%u.pyprofile", startGroupOrder_);
		script::PyProfile::dump("kbengine", buf);
		script::PyProfile::remove("kbengine");
	}

	unregisterPyObjectToScript("baseAppData");
	S_RELEASE(pBaseAppData_); 

	Entity::uninstallScript();
	Proxy::uninstallScript();
	Space::uninstallScript();
	EntityComponent::uninstallScript();
	GlobalDataClient::uninstallScript();
	return EntityApp<Entity>::uninstallPyModules();
}

//-------------------------------------------------------------------------------------
PyObject* Baseapp::__py_gametime(PyObject* self, PyObject* args)
{
	return PyLong_FromUnsignedLong(Baseapp::getSingleton().time());
}

//-------------------------------------------------------------------------------------
PyObject* Baseapp::__py_quantumPassedPercent(PyObject* self, PyObject* args)
{
	return PyLong_FromLong(Baseapp::getSingleton().tickPassedPercent());
}

//-------------------------------------------------------------------------------------
void Baseapp::onUpdateLoad()
{
	Network::Channel* pChannel = Components::getSingleton().getBaseappmgrChannel();
	if(pChannel != NULL)
	{
		Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
		(*pBundle).newMessage(BaseappmgrInterface::updateBaseapp);
		BaseappmgrInterface::updateBaseappArgs6::staticAddToBundle((*pBundle),
			componentID_, (ENTITY_ID)(pEntities_->getEntities().size() - numProxices()),
			(ENTITY_ID)numProxices(), (ENTITY_ID)numClients(), getLoad(), flags_);

		pChannel->send(pBundle);
	}
}

//-------------------------------------------------------------------------------------
bool Baseapp::run()
{
	return EntityApp<Entity>::run();
}

//-------------------------------------------------------------------------------------
void Baseapp::handleTimeout(TimerHandle handle, void * arg)
{
	switch (reinterpret_cast<uintptr>(arg))
	{
		case TIMEOUT_CHECK_STATUS:
			this->handleCheckStatusTick();
			return;
		default:
			break;
	}

	EntityApp<Entity>::handleTimeout(handle, arg);
}

//-------------------------------------------------------------------------------------
void Baseapp::handleCheckStatusTick()
{
	pendingLoginMgr_.process();
	refreshClientVolatileBackpressure();
}

//-------------------------------------------------------------------------------------
uint64 Baseapp::volatileBackpressuredClients() const
{
	return static_cast<uint64>(volatileBackpressuredProxies_.size());
}

//-------------------------------------------------------------------------------------
uint64 Baseapp::volatileBackpressureSuppressions() const { return volatileBackpressureSuppressions_; }
uint64 Baseapp::volatileBackpressureResumes() const { return volatileBackpressureResumes_; }
uint64 Baseapp::volatileBackpressureEvaluations() const { return volatileBackpressureEvaluations_; }
uint64 Baseapp::volatileBackpressureMaxPendingSegments() const { return volatileBackpressureMaxPendingSegments_; }
uint64 Baseapp::volatileBackpressureMaxPendingBytes() const { return volatileBackpressureMaxPendingBytes_; }
uint32 Baseapp::volatileBackpressureHighSegments() const { return Network::g_rudp_extVolatileBackpressureHighSegments; }
uint32 Baseapp::volatileBackpressureLowSegments() const { return Network::g_rudp_extVolatileBackpressureLowSegments; }
uint32 Baseapp::volatileBackpressureHighBytes() const { return Network::g_rudp_extVolatileBackpressureHighBytes; }
uint32 Baseapp::volatileBackpressureLowBytes() const { return Network::g_rudp_extVolatileBackpressureLowBytes; }
uint32 Baseapp::kcpWriteQueueMaxBytes() const { return Network::g_rudp_extWriteQueueMaxBytes; }

//-------------------------------------------------------------------------------------
void Baseapp::notifyCellVolatileUpdates(Proxy* pProxy, bool enabled)
{
	if (pProxy == NULL || pProxy->cellEntityCall() == NULL)
		return;

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	(*pBundle).newMessage(CellappInterface::setWitnessVolatileUpdatesEnabled);
	(*pBundle) << pProxy->id() << static_cast<uint8>(enabled ? 1 : 0);
	pProxy->sendToCellapp(pBundle);
}

//-------------------------------------------------------------------------------------
void Baseapp::setClientVolatileBackpressure(Proxy* pProxy, bool suppressed)
{
	if (pProxy == NULL)
		return;

	const ENTITY_ID entityID = pProxy->id();
	const bool wasSuppressed = volatileBackpressuredProxies_.find(entityID) != volatileBackpressuredProxies_.end();
	if (wasSuppressed == suppressed)
		return;

	if (suppressed)
	{
		volatileBackpressuredProxies_.insert(entityID);
		++volatileBackpressureSuppressions_;
	}
	else
	{
		volatileBackpressuredProxies_.erase(entityID);
		++volatileBackpressureResumes_;
	}

	notifyCellVolatileUpdates(pProxy, !suppressed);
}

//-------------------------------------------------------------------------------------
void Baseapp::evaluateClientVolatileBackpressure(Proxy* pProxy, Network::Channel* pClientChannel)
{
	if (pProxy == NULL)
		return;

	++volatileBackpressureEvaluations_;
	const bool wasSuppressed = volatileBackpressuredProxies_.find(pProxy->id()) != volatileBackpressuredProxies_.end();
	const uint32 highSegments = Network::g_rudp_extVolatileBackpressureHighSegments;
	const uint32 highBytes = Network::g_rudp_extVolatileBackpressureHighBytes;
	if ((highSegments == 0 && highBytes == 0) || pClientChannel == NULL ||
		!pClientChannel->isExternal() || !pClientChannel->isKcpTransport())
	{
		if (wasSuppressed)
			setClientVolatileBackpressure(pProxy, false);
		return;
	}

	const uint32 pendingSegments = pClientChannel->kcpPendingSegments();
	volatileBackpressureMaxPendingSegments_ = KBE_MAX(
		volatileBackpressureMaxPendingSegments_, static_cast<uint64>(pendingSegments));
	const uint64 pendingBytes = pClientChannel->kcpPendingPayloadBytes();
	volatileBackpressureMaxPendingBytes_ = KBE_MAX(volatileBackpressureMaxPendingBytes_, pendingBytes);
	// Either limit may activate suppression, while recovery requires both enabled
	// dimensions to fall below their low watermarks.
	// 任一维度越过高水位即可抑制；恢复则要求所有已启用维度均降到各自低水位以下。
	const bool segmentSuppressed = Network::ThresholdHysteresis::next(wasSuppressed,
		pendingSegments, highSegments, Network::g_rudp_extVolatileBackpressureLowSegments);
	const bool byteSuppressed = Network::ThresholdHysteresis::next(wasSuppressed,
		pendingBytes, highBytes, Network::g_rudp_extVolatileBackpressureLowBytes);
	const bool shouldSuppress = segmentSuppressed || byteSuppressed;
	if (shouldSuppress != wasSuppressed)
		setClientVolatileBackpressure(pProxy, shouldSuppress);
}

//-------------------------------------------------------------------------------------
void Baseapp::refreshClientVolatileBackpressure()
{
	// setClientVolatileBackpressure 会修改集合，因此每轮先复制有限的拥塞 ID 集合。
	// setClientVolatileBackpressure mutates the set, so iterate over a bounded snapshot of congested IDs.
	const std::vector<ENTITY_ID> entityIDs(volatileBackpressuredProxies_.begin(), volatileBackpressuredProxies_.end());
	for (std::vector<ENTITY_ID>::const_iterator iter = entityIDs.begin(); iter != entityIDs.end(); ++iter)
	{
		Proxy* pProxy = static_cast<Proxy*>(pEntities_->find(*iter));
		if (pProxy == NULL)
		{
			volatileBackpressuredProxies_.erase(*iter);
			continue;
		}

		Network::Channel* pClientChannel = pProxy->clientEntityCall() != NULL
			? pProxy->clientEntityCall()->getChannel() : NULL;
		evaluateClientVolatileBackpressure(pProxy, pClientChannel);
	}
}

//-------------------------------------------------------------------------------------
void Baseapp::handleGameTick()
{
	AUTO_SCOPED_PROFILE_LATENCY("gameTick");

	// 一定要在最前面
	updateLoad();

	EntityApp<Entity>::handleGameTick();

	if (!cellHandoffs_.empty() && timestamp() >= nextCellHandoffRetry_)
	{
		nextCellHandoffRetry_ = timestamp() + stampsPerSecond();
		for (auto it = cellHandoffs_.begin(); it != cellHandoffs_.end();)
		{
			auto* entity = findEntity(it->first);
			if (entity && entity->retryCellHandoff())
				++it;
			else
			{
				untrackCellHandoffPeers(it->first, it->second);
				it = cellHandoffs_.erase(it);
			}
		}
	}

	if (!cellLosses_.empty() && timestamp() >= nextCellLossQuery_ && !isShuttingdown())
		queryCellRecoveryScopes();
	if (!confirmedCellLosses_.empty() && !isShuttingdown())
		processConfirmedCellLosses();
	if (!cellRecoveryStaging_.empty())
		processCellRecoveryStaging();
	if (!recoveryActivations_.empty())
		processRecoveryActivations();
	if (!recoveryPeers_.empty())
		reconnectRecoveryPeer();

	handleBackup();
	handleArchive();
}

void Baseapp::trackCellHandoff(ENTITY_ID id, COMPONENT_ID source, COMPONENT_ID target)
{
	const CellHandoffPeers peers{source, target};
	const auto [entry, added] = cellHandoffs_.try_emplace(id, peers);
	if (!added)
	{
		if (entry->second == peers)
			return;
		untrackCellHandoffPeers(id, entry->second);
		entry->second = peers;
	}
	cellHandoffsByPeer_[source].insert(id);
	cellHandoffsByPeer_[target].insert(id);
}

void Baseapp::untrackCellHandoffPeers(ENTITY_ID id, const CellHandoffPeers& peers)
{
	for (const auto cid : {peers.first, peers.second})
	{
		const auto peer = cellHandoffsByPeer_.find(cid);
		if (peer == cellHandoffsByPeer_.end())
			continue;
		peer->second.erase(id);
		if (peer->second.empty())
			cellHandoffsByPeer_.erase(peer);
	}
}

//-------------------------------------------------------------------------------------
void Baseapp::handleBackup()
{
	AUTO_SCOPED_PROFILE("backup");
	pBackuper_->tick();
}

//-------------------------------------------------------------------------------------
void Baseapp::handleArchive()
{
	AUTO_SCOPED_PROFILE("archive");
	if (!cellArchiveDeadlines_.empty())
	{
		const auto now = timestamp();
		// 大批实体同时迁移时，限制每帧执行的失败回调数量。
		for (size_t count = 0; count < 128 && !cellArchiveDeadlines_.empty(); ++count)
		{
			const auto next = cellArchiveDeadlines_.begin();
			const auto [deadline, request] = next->first;
			if (deadline > now)
				break;

			const auto [session, id] = next->second;
			cellArchiveDeadlines_.erase(next);
			SmartPointer<Entity> entity(findEntity(id));
			if (entity)
				entity->cancelCellArchive(session, request);
		}
	}

	pArchiver_->tick();
}

CellArchive::RequestID Baseapp::trackCellArchive(uint64 session, ENTITY_ID id, uint64 deadline)
{
	const auto request = cellArchiveRequests_.alloc();
	pendingCellArchives_[session].insert(id);
	cellArchiveDeadlines_.emplace(std::make_pair(deadline, request), std::make_pair(session, id));
	return request;
}

void Baseapp::untrackCellArchive(const CellArchive::Pending& archive, ENTITY_ID id)
{
	cellArchiveDeadlines_.erase({archive.deadline, archive.request});
	const auto pending = pendingCellArchives_.find(archive.session);
	if (pending == pendingCellArchives_.end())
		return;
	pending->second.erase(id);
	if (pending->second.empty())
		pendingCellArchives_.erase(pending);
}

void Baseapp::expireCellArchive(CellArchive::Pending& archive)
{
	if (!archive.request || !archive.deadline)
		return;

	// 迁移提交还在更新状态；把失败回调留给归档 tick，避免脚本重入提交过程。
	auto entry = cellArchiveDeadlines_.extract({archive.deadline, archive.request});
	archive.deadline = 0;
	if (!entry.empty())
	{
		entry.key().first = 0;
		cellArchiveDeadlines_.insert(std::move(entry));
	}
}

//-------------------------------------------------------------------------------------
bool Baseapp::initialize()
{
	if (!EntityApp<Entity>::initialize())
		return false;

	ScriptDefModule* pModule = EntityDef::findScriptModule(g_kbeSrvConfig.getDBMgr().dbAccountEntityScriptType);

	if (!PyType_IsSubtype(pModule->getScriptType(), Proxy::getScriptType()))
	{
		ERROR_MSG(fmt::format("Baseapp::initialize: kbengine[_defs].xml->dbmgr->account_system->AccountEntityScriptType({}), entity must be inherited from KBEngine.Proxy!\n",
			g_kbeSrvConfig.getDBMgr().dbAccountEntityScriptType));

		return false;
	}

	return true;
}

//-------------------------------------------------------------------------------------
bool Baseapp::initializeBegin()
{
	return true;
}

//-------------------------------------------------------------------------------------
bool Baseapp::initializeEnd()
{
	// 添加一个timer， 每秒检查一些状态
	loopCheckTimerHandle_ = this->dispatcher().addTimer(1000000, this,
							reinterpret_cast<void *>(TIMEOUT_CHECK_STATUS));

	if(Resmgr::respool_checktick > 0)
	{
		pResmgrTimerHandle_ = this->dispatcher().addTimer(int(Resmgr::respool_checktick * 1000000),
			Resmgr::getSingletonPtr(), NULL);

		INFO_MSG(fmt::format("Baseapp::initializeEnd: started resmgr tick({}s)!\n", 
			Resmgr::respool_checktick));
	}

	pBackuper_.reset(new Backuper());
	pArchiver_.reset(new Archiver());

	new SyncEntityStreamTemplateHandler(this->networkInterface());

	// 如果需要pyprofile则在此处安装
	// 结束时卸载并输出结果
	if(g_kbeSrvConfig.getBaseApp().profiles.open_pyprofile)
	{
		script::PyProfile::start("kbengine");
	}

	pTelnetServer_ = new TelnetServer(&this->dispatcher(), &this->networkInterface());
	pTelnetServer_->pScript(&this->getScript());

	bool ret = pTelnetServer_->start(g_kbeSrvConfig.getBaseApp().telnet_passwd, 
		g_kbeSrvConfig.getBaseApp().telnet_deflayer, 
		g_kbeSrvConfig.getBaseApp().telnet_port);

	Components::getSingleton().extraData4(pTelnetServer_->port());
	return ret;
}

//-------------------------------------------------------------------------------------
void Baseapp::finalise()
{
	if(pTelnetServer_)
	{
		pTelnetServer_->stop();
		SAFE_RELEASE(pTelnetServer_);
	}

	pRestoreEntityHandlers_.clear();
	cellLosses_.clear();
	confirmedCellLosses_.clear();
	loopCheckTimerHandle_.cancel();
	pResmgrTimerHandle_.cancel();
	forward_messagebuffer_.clear();

	if (pBundleImportEntityDefDatas_)
	{
		Network::Bundle::reclaimPoolObject(pBundleImportEntityDefDatas_);
		pBundleImportEntityDefDatas_ = NULL;
	}

	EntityApp<Entity>::finalise();
}

//-------------------------------------------------------------------------------------
void Baseapp::onCellAppDeath(Network::Channel * pChannel)
{
	if (!pChannel || pChannel->isExternal() || shuttingdown_ != SHUTDOWN_STATE_STOP)
		return;

	if (g_serverConfig.getCellAppMgr().cellappmgr_space_partitioning_enabled)
	{
		deferCellLoss(*pChannel);
		return;
	}

	notifyCellAppDeath(pChannel->addr());
	const COMPONENT_ID cid = pChannel->componentID();
	const uint64 process = cellProcessOn(*pChannel);
	std::map<SPACE_ID, LegacySpaceResult> spaces;
	if (process)
	{
		spaces = std::move(cellProcesses_.find(cid)->second.legacySpaces);
		cellProcesses_.erase(cid);
	}
	std::vector<ENTITY_ID> ids;
	for (const auto& entry : pEntities_->getEntities())
	{
		auto* entity = static_cast<Entity*>(entry.second.get());
		if (entity->cellEntityCall() && entity->cellEntityCall()->componentID() == cid)
			ids.push_back(entity->id());
	}
	restoreLegacyCellEntities({cid, process}, ids, false, spaces);
}

//-------------------------------------------------------------------------------------
void Baseapp::notifyCellAppDeath(const Network::Address& addr)
{
	PyObject* pyarg = PyTuple_New(1);

	PyObject* pyobj = PyTuple_New(2);

	PyTuple_SetItem(pyobj, 0, PyLong_FromUnsignedLong(addr.ip));
	PyTuple_SetItem(pyobj, 1, PyLong_FromUnsignedLong(addr.port));
	PyTuple_SetItem(pyarg, 0, pyobj);

	SCRIPT_ERROR_CHECK();

	{
		SCOPED_PROFILE(SCRIPTCALL_PROFILE);
		PyObject* pyResult = PyObject_CallMethod(getEntryScript().get(), 
											const_cast<char*>("onCellAppDeath"), 
											const_cast<char*>("O"), 
											pyarg);

		Py_DECREF(pyarg);

		if(pyResult != NULL)
		{
			AsyncioHelper::submitCoroutine(pyResult);
			Py_DECREF(pyResult);
		}
		else
			SCRIPT_ERROR_CHECK();
	}
}

//-------------------------------------------------------------------------------------
void Baseapp::onRequestRestoreCB(Network::Channel* pChannel, KBEngine::MemoryStream& s)
{
	if(pChannel == NULL || pChannel->isExternal() || pChannel->isDestroyed() || pChannel->condemn() != 0)
		return;
	BoundedStreamReader reader(s);
	COMPONENT_ID responder = 0;
	CellRecovery::LegacyRestoreSource lost;
	uint8 canRestore = 0;
	const bool parsed = reader.read(responder) && responder && lost.read(reader) &&
		reader.read(canRestore) && canRestore <= 1 && reader.empty();
	s.done();
	if (!parsed)
	{
		WARNING_MSG("Baseapp::onRequestRestoreCB: rejected malformed reply.\n");
		return;
	}
	auto& components = Components::getSingleton();
	if (components.findComponentChannel(CELLAPP_TYPE, responder) != pChannel)
	{
		WARNING_MSG(fmt::format("Baseapp::onRequestRestoreCB: rejected unbound CellApp, responder={}, lost={}.\n",
			responder, lost.cid));
		return;
	}

	DEBUG_MSG(fmt::format("Baseapp::onRequestRestoreCB: cid={}, source_cid={}, canRestore={}, channel={}.\n", 
		responder, lost.cid, canRestore != 0, pChannel->c_str()));

	std::vector< KBEShared_ptr< RestoreEntityHandler > >::iterator resiter = pRestoreEntityHandlers_.begin();
	for(; resiter != pRestoreEntityHandlers_.end(); ++resiter)
	{
		if((*resiter)->source() == lost)
		{
			(*resiter)->onRestoreProbeReply(responder, pChannel->sessionEpoch(), canRestore != 0);
			break;
		}
	}
}

//-------------------------------------------------------------------------------------
void Baseapp::onRestoreEntitiesOver(RestoreEntityHandler* pRestoreEntityHandler)
{
	std::vector< KBEShared_ptr< RestoreEntityHandler > >::iterator resiter = pRestoreEntityHandlers_.begin();
	for(; resiter != pRestoreEntityHandlers_.end(); ++resiter)
	{
		if((*resiter).get() == pRestoreEntityHandler)
		{
			pRestoreEntityHandlers_.erase(resiter);
			return;
		}
	}
}

//-------------------------------------------------------------------------------------
void Baseapp::onRestoreSpaceCellFromOtherBaseapp(Network::Channel* pChannel, KBEngine::MemoryStream& s)
{
	if(pChannel->isExternal())
		return;
	const bool partitioning = g_serverConfig.getCellAppMgr().cellappmgr_space_partitioning_enabled;
	if (!validateRestoreSpaceCallbackHeader(s))
	{
		WARNING_MSG("Baseapp::onRestoreSpaceCellFromOtherBaseapp: rejected malformed fixed header.\n");
		s.done();
		return;
	}
	
	COMPONENT_ID baseappID = 0, cellappID = 0;
	SPACE_ID spaceID = 0;
	ENTITY_ID spaceEntityID = 0;
	bool destroyed = false;
	ENTITY_SCRIPT_UID utype = 0;
	CellRecovery::LegacyRestoreSource lost;

	s >> baseappID >> cellappID >> spaceID >> spaceEntityID >> utype >> destroyed;
	s >> lost.cid >> lost.process;
	Components::ComponentInfos* sourceInfos = Components::getSingleton().findComponent(pChannel);
	if (sourceInfos == NULL || sourceInfos->componentType != BASEAPP_TYPE ||
		sourceInfos->cid != baseappID)
	{
		WARNING_MSG(fmt::format("Baseapp::onRestoreSpaceCellFromOtherBaseapp: rejected unbound BaseApp source, baseappID={}.\n",
			baseappID));
		s.done();
		return;
	}

	INFO_MSG(fmt::format("Baseapp::onRestoreSpaceCellFromOtherBaseapp: baseappID={0}, cellappID={5}, spaceID={1}, spaceEntityID={2}, destroyed={3}, "
		"restoreEntityHandlers({4})\n",
		baseappID, spaceID, spaceEntityID, destroyed, pRestoreEntityHandlers_.size(), cellappID));

	if (partitioning && lost.process)
	{
		// 远端可能比本地更早看到源断链。只为匹配此 Space 的预约保留落点。
		const auto pending = cellHandoffsByPeer_.find(lost.cid);
		if (pending != cellHandoffsByPeer_.end())
		{
			for (const auto id : pending->second)
			{
				const auto* entity = findEntity(id);
				if (const auto epoch = entity ? entity->teleportSourceEpoch(lost.cid, spaceID, lost.process) : 0)
					legacyRestoreHandler(lost).watchTeleport(id, spaceID, epoch);
			}
		}
	}
	const LegacySpaceResult result{cellappID, spaceEntityID, utype, destroyed};
	// 两条连接的事件顺序独立。若本地还未处理断线，先将结果绑到旧连接。
	const auto current = cellProcesses_.find(lost.cid);
	if (lost.process && current != cellProcesses_.end() && current->second.instance == lost.process)
		current->second.legacySpaces.try_emplace(spaceID, result);
	if (partitioning)
	{
		// 范围回执可能晚于 Space 恢复通知，此时本地实体还没有进入恢复队列。
		for (auto it = cellLosses_.lower_bound({lost.cid, 0});
			it != cellLosses_.end() && it->first.first == lost.cid; ++it)
		{
			auto& loss = it->second;
			if (loss.process != lost.process)
				continue;
			const auto pending = loss.pending.find(spaceID);
			if ((pending != loss.pending.end() && !pending->second.routed.empty()) ||
				std::any_of(loss.legacy.begin(), loss.legacy.end(),
					[spaceID](const auto& entry) { return entry.first == spaceID; }))
			{
				loss.legacySpaces.try_emplace(spaceID, result);
			}
		}
	}
	std::vector< KBEShared_ptr< RestoreEntityHandler > >::iterator resiter = pRestoreEntityHandlers_.begin();
	for(; resiter != pRestoreEntityHandlers_.end(); ++resiter)
	{
		if ((*resiter)->source() == lost)
			(*resiter)->onRestoreSpaceCellFromOtherBaseapp(cellappID, spaceID, spaceEntityID, utype, destroyed);
	}
}

//-------------------------------------------------------------------------------------
void Baseapp::onChannelDeregister(Network::Channel * pChannel)
{
	ENTITY_ID pid = pChannel->proxyID();
	const auto session = pChannel->sessionEpoch();
	if (recoveryChannel_ == pChannel)
		recoveryChannel_ = nullptr;

	// 如果是cellapp死亡了
	if(pChannel->isInternal())
	{
		Components::ComponentInfos* cinfo = Components::getSingleton().findComponent(pChannel);
		if(cinfo)
		{
			if(cinfo->componentType == CELLAPP_TYPE)
			{
				onCellAppDeath(pChannel);
			}
		}
	}

	EntityApp<Entity>::onChannelDeregister(pChannel);

	// 回调可能销毁其他实体或发起新存档；先摘下旧连接的等待列表。
	if (auto pending = pendingCellArchives_.extract(session); !pending.empty())
	{
		for (const auto id : pending.mapped())
		{
			SmartPointer<Entity> entity(findEntity(id));
			if (entity)
				entity->cancelCellArchive(session);
		}
	}
	
	// 有关联entity的客户端退出则需要设置entity的client
	if(pid > 0)
	{
		Proxy* proxy = static_cast<Proxy*>(this->findEntity(pid));
		if(proxy)
		{
			setClientVolatileBackpressure(proxy, false);
			proxy->onClientDeath();
		}
	}
}

//-------------------------------------------------------------------------------------
void Baseapp::onRegisterNewApp(Network::Channel* channel, int32 uid, std::string& username,
	COMPONENT_TYPE type, COMPONENT_ID cid, COMPONENT_ORDER globalOrder, COMPONENT_ORDER groupOrder,
	uint32 intIP, uint16 intPort, uint32 extIP, uint16 extPort, std::string& extAddress)
{
	if (registerNewApp(channel, uid, username, type, cid, globalOrder, groupOrder,
		intIP, intPort, extIP, extPort, extAddress) && type == CELLAPP_TYPE)
	{
		auto* bundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
		bundle->newMessage(CellappInterface::onTeleportPeerProcess);
		(*bundle) << uint64(0);
		channel->send(bundle);
	}
}

//-------------------------------------------------------------------------------------
void Baseapp::onGetEntityAppFromDbmgr(Network::Channel* pChannel, int32 uid, std::string& username,
						COMPONENT_TYPE componentType, COMPONENT_ID componentID, COMPONENT_ORDER globalorderID, COMPONENT_ORDER grouporderID,
						uint32 intaddr, uint16 intport, uint32 extaddr, uint16 extport, std::string& extaddrEx)
{
	if (!Components::getSingleton().isExpectedComponentChannel(DBMGR_TYPE, pChannel))
	{
		WARNING_MSG(fmt::format("Baseapp::onGetEntityAppFromDbmgr: rejected non-DBMgr source, addr={}.\n",
			pChannel != NULL ? pChannel->c_str() : "none"));
		return;
	}

	if ((componentType != BASEAPP_TYPE && componentType != CELLAPP_TYPE) || componentID == 0)
	{
		WARNING_MSG(fmt::format("Baseapp::onGetEntityAppFromDbmgr: rejected componentType={}, componentID={}, addr={}.\n",
			componentType, componentID, pChannel->c_str()));
		return;
	}

	Components::ComponentInfos* cinfos = Components::getSingleton().findComponent((
		KBEngine::COMPONENT_TYPE)componentType, uid, componentID);

	if(cinfos)
	{
		if(cinfos->pIntAddr->ip != intaddr || cinfos->pIntAddr->port != intport)
		{
			ERROR_MSG(fmt::format("Baseapp::onGetEntityAppFromDbmgr: Illegal app(uid:{0}, username:{1}, componentType:{2}, "
					"componentID:{3}, globalorderID={9}, grouporderID={10}, intaddr:{4}, intport:{5}, extaddr:{6}, extport:{7},  from {8})\n",
					uid, 
					username,
					COMPONENT_NAME_EX((COMPONENT_TYPE)componentType), 
					componentID,
					inet_ntoa((struct in_addr&)intaddr),
					ntohs(intport),
					(extaddr != 0 ? inet_ntoa((struct in_addr&)extaddr) : "nonsupport"),
					ntohs(extport),
					pChannel->c_str(),
					((int32)globalorderID), 
					((int32)grouporderID)));

			Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
			(*pBundle).newMessage(DbmgrInterface::reqKillServer);
			(*pBundle) << g_componentID << g_componentType << KBEngine::getUsername() << KBEngine::getUserUID() << "Duplicate app-id.";
			pChannel->send(pBundle);
		}
	}

	EntityApp<Entity>::onRegisterNewApp(pChannel, uid, username, componentType, componentID, globalorderID, grouporderID,
									intaddr, intport, extaddr, extport, extaddrEx);

	KBEngine::COMPONENT_TYPE tcomponentType = (KBEngine::COMPONENT_TYPE)componentType;
	
	cinfos = 
		Components::getSingleton().findComponent(tcomponentType, uid, componentID);

	if (cinfos == NULL)
	{
		ERROR_MSG(fmt::format("Baseapp::onGetEntityAppFromDbmgr: Illegal app(uid:{0}, username:{1}, componentType:{2}, "
				"componentID:{3}, globalorderID={9}, grouporderID={10}, intaddr:{4}, intport:{5}, extaddr:{6}, extport:{7},  from {8})\n",
				uid, 
				username,
				COMPONENT_NAME_EX((COMPONENT_TYPE)componentType), 
				componentID,
				inet_ntoa((struct in_addr&)intaddr),
				ntohs(intport),
				(extaddr != 0 ? inet_ntoa((struct in_addr&)extaddr) : "nonsupport"),
				ntohs(extport),
				pChannel->c_str(),
				((int32)globalorderID), 
				((int32)grouporderID)));

		return;
	}

	cinfos->pChannel = NULL;

	int ret = Components::getSingleton().connectComponent(tcomponentType, uid, componentID);

	if (ret == -1)
	{
		if (!pInitProgressHandler_)
			pInitProgressHandler_ = new InitProgressHandler(this->networkInterface());

		pInitProgressHandler_->updateInfos(componentID_, startGlobalOrder_, startGroupOrder_);

		InitProgressHandler::PendingConnectEntityApp appInfos;
		appInfos.componentID = componentID;
		appInfos.componentType = tcomponentType;
		appInfos.uid = uid;
		appInfos.count = 0;
		pInitProgressHandler_->addPendingConnectEntityApps(appInfos);

		ERROR_MSG(fmt::format("Baseapp::onGetEntityAppFromDbmgr: Add to the pending list and try connecting later! uid:{}, componentType:{}, componentID:{}\n",
			uid,
			COMPONENT_NAME_EX((COMPONENT_TYPE)tcomponentType),
			componentID));

		return;
	}

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);

	switch(tcomponentType)
	{
	case BASEAPP_TYPE:
		(*pBundle).newMessage(BaseappInterface::onRegisterNewApp);
		BaseappInterface::onRegisterNewAppArgs11::staticAddToBundle((*pBundle), 
			getUserUID(), getUsername(), BASEAPP_TYPE, componentID_, startGlobalOrder_, startGroupOrder_,
			this->networkInterface().intaddr().ip, this->networkInterface().intaddr().port, 
			this->networkInterface().extaddr().ip, this->networkInterface().extaddr().port, g_kbeSrvConfig.getConfig().externalAddress);
		break;
	case CELLAPP_TYPE:
		(*pBundle).newMessage(CellappInterface::onRegisterNewApp);
		CellappInterface::onRegisterNewAppArgs11::staticAddToBundle((*pBundle), 
			getUserUID(), getUsername(), BASEAPP_TYPE, componentID_, startGlobalOrder_, startGroupOrder_,
			this->networkInterface().intaddr().ip, this->networkInterface().intaddr().port, 
			this->networkInterface().extaddr().ip, this->networkInterface().extaddr().port, g_kbeSrvConfig.getConfig().externalAddress);
		break;
	default:
		Network::Bundle::reclaimPoolObject(pBundle);
		return;
	};
	
	cinfos->pChannel->send(pBundle);
}

//-------------------------------------------------------------------------------------
Entity* Baseapp::onCreateEntity(PyObject* pyEntity, ScriptDefModule* sm, ENTITY_ID eid)
{
	if(PyType_IsSubtype(sm->getScriptType(), Proxy::getScriptType()))
	{
		return new(pyEntity) Proxy(eid, sm);
	}
	else if (PyType_IsSubtype(sm->getScriptType(), Space::getScriptType()))
	{
		return new(pyEntity) Space(eid, sm);
	}

	return EntityApp<Entity>::onCreateEntity(pyEntity, sm, eid);
}

//-------------------------------------------------------------------------------------
PyObject* Baseapp::__py_createEntity(PyObject* self, PyObject* args)
{
	int argCount = (int)PyTuple_Size(args);
	PyObject* params = NULL;
	char* entityType = NULL;
	int ret = 0;

	if(argCount == 2)
		ret = PyArg_ParseTuple(args, "s|O", &entityType, &params);
	else
		ret = PyArg_ParseTuple(args, "s", &entityType);

	if(entityType == NULL || !ret)
	{
		PyErr_Format(PyExc_AssertionError, "Baseapp::createEntity: args error!");
		PyErr_PrintEx(0);
		return NULL;
	}
	
	PyObject* e = Baseapp::getSingleton().createEntity(entityType, params);
	if(e != NULL)
		Py_INCREF(e);

	return e;
}

//-------------------------------------------------------------------------------------
PyObject* Baseapp::__py_createEntityAnywhere(PyObject* self, PyObject* args)
{
	int argCount = (int)PyTuple_Size(args);
	PyObject* params = NULL, *pyCallback = NULL;
	char* entityType = NULL;
	int ret = 0;

	switch(argCount)
	{
	case 3:
		ret = PyArg_ParseTuple(args, "s|O|O", &entityType, &params, &pyCallback);
		break;
	case 2:
		ret = PyArg_ParseTuple(args, "s|O", &entityType, &params);
		break;
	default:
		ret = PyArg_ParseTuple(args, "s", &entityType);
	};


	if(entityType == NULL || !ret)
	{
		PyErr_Format(PyExc_AssertionError, "Baseapp::createEntityAnywhere: args error!");
		PyErr_PrintEx(0);
		return NULL;
	}

	if (EntityDef::findScriptModule(entityType) == NULL)
	{
		PyErr_Format(PyExc_AssertionError, "Baseapp::createEntityAnywhere: entityType(%s) error!", entityType);
		PyErr_PrintEx(0);
		return NULL;
	}

	if(!PyCallable_Check(pyCallback))
		pyCallback = NULL;

	Baseapp::getSingleton().createEntityAnywhere(entityType, params, pyCallback);
	S_Return;
}

//-------------------------------------------------------------------------------------
PyObject* Baseapp::__py_createEntityRemotely(PyObject* self, PyObject* args)
{
	int argCount = (int)PyTuple_Size(args);
	PyObject* params = NULL, *pyCallback = NULL, *pyEntityCall = NULL;
	char* entityType = NULL;
	int ret = 0;

	switch (argCount)
	{
	case 4:
		ret = PyArg_ParseTuple(args, "s|O|O|O", &entityType, &pyEntityCall, &params, &pyCallback);
		break;
	case 3:
		ret = PyArg_ParseTuple(args, "s|O|O", &entityType, &pyEntityCall, &params);
		break;
	default:
		ret = PyArg_ParseTuple(args, "s|O", &entityType, &pyEntityCall);
	};

	if (entityType == NULL || !ret)
	{
		PyErr_Format(PyExc_AssertionError, "Baseapp::createEntityRemotely: args error!");
		PyErr_PrintEx(0);
		return NULL;
	}

	if (EntityDef::findScriptModule(entityType) == NULL)
	{
		PyErr_Format(PyExc_AssertionError, "Baseapp::createEntityRemotely: entityType(%s) error!", entityType);
		PyErr_PrintEx(0);
		return NULL;
	}

	if (!PyCallable_Check(pyCallback))
		pyCallback = NULL;

	if (pyEntityCall == NULL || !PyObject_TypeCheck(pyEntityCall, EntityCall::getScriptType()))
	{
		PyErr_Format(PyExc_TypeError, "create %s arg2 is not baseEntityCall!",
			entityType);

		PyErr_PrintEx(0);
		return 0;
	}

	EntityCallAbstract* baseEntityCall = static_cast<EntityCallAbstract*>(pyEntityCall);
	if (baseEntityCall->type() != ENTITYCALL_TYPE_BASE)
	{
		PyErr_Format(PyExc_TypeError, "create %s args2 not is a direct baseEntityCall!",
			entityType);

		PyErr_PrintEx(0);
		return 0;
	}

	Baseapp::getSingleton().createEntityRemotely(entityType, baseEntityCall->componentID(), params, pyCallback);
	S_Return;
}

//-------------------------------------------------------------------------------------
PyObject* Baseapp::__py_createEntityFromDBID(PyObject* self, PyObject* args)
{
	int argCount = (int)PyTuple_Size(args);
	PyObject* pyCallback = NULL;
	const char* entityType = NULL;
	int ret = 0;
	DBID dbid = 0;
	PyObject* pyEntityType = NULL;
	PyObject* pyDBInterfaceName = NULL;
	std::string dbInterfaceName = "default";

	switch(argCount)
	{
	case 4:
		{
			ret = PyArg_ParseTuple(args, "O|K|O|O", &pyEntityType, &dbid, &pyCallback, &pyDBInterfaceName);
			break;
		}
	case 3:
		{
			ret = PyArg_ParseTuple(args, "O|K|O", &pyEntityType, &dbid, &pyCallback);
			break;
		}
	case 2:
		{
			ret = PyArg_ParseTuple(args, "O|K", &pyEntityType, &dbid);
			break;
		}
	default:
		{
			PyErr_Format(PyExc_AssertionError, "%s: args require 2 or 3 args, gived %d!\n",
				__FUNCTION__, argCount);	
			PyErr_PrintEx(0);
			return NULL;
		}
	};

	if (!ret)
	{
		PyErr_Format(PyExc_TypeError, "KBEngine::createEntityFromDBID: args error!");
		PyErr_PrintEx(0);
		return NULL;
	}

	if (pyDBInterfaceName)
	{
		dbInterfaceName = PyUnicode_AsUTF8AndSize(pyDBInterfaceName, NULL);

		DBInterfaceInfo* pDBInterfaceInfo = g_kbeSrvConfig.dbInterface(dbInterfaceName);
		if (pDBInterfaceInfo->isPure)
		{
			ERROR_MSG(fmt::format("KBEngine::createEntityFromDBID: dbInterface({}) is a pure database does not support Entity! "
				"kbengine[_defs].xml->dbmgr->databaseInterfaces->*->pure\n",
				dbInterfaceName));

			return NULL;
		}

		int dbInterfaceIndex = pDBInterfaceInfo->index;
		if (dbInterfaceIndex < 0)
		{
			PyErr_Format(PyExc_TypeError, "Baseapp::createEntityFromDBID: not found dbInterface(%s)!",
				dbInterfaceName.c_str());

			PyErr_PrintEx(0);
			return NULL;
		}
	}

	if(pyEntityType)
	{
		entityType = PyUnicode_AsUTF8AndSize(pyEntityType, NULL);
		if (!entityType)
		{
			SCRIPT_ERROR_CHECK();
		}
	}

	if(entityType == NULL || strlen(entityType) <= 0 || ret == -1)
	{
		PyErr_Format(PyExc_AssertionError, "Baseapp::createEntityFromDBID: args error, entityType=%s!", 
			(entityType ? entityType : "NULL"));

		PyErr_PrintEx(0);
		return NULL;
	}

	if (EntityDef::findScriptModule(entityType) == NULL)
	{
		PyErr_Format(PyExc_AssertionError, "Baseapp::createEntityFromDBID: entityType(%s) error!", entityType);
		PyErr_PrintEx(0);
		return NULL;
	}

	if(dbid <= 0)
	{
		PyErr_Format(PyExc_AssertionError, "Baseapp::createEntityFromDBID: dbid error!");
		PyErr_PrintEx(0);
		return NULL;
	}

	if(pyCallback && !PyCallable_Check(pyCallback))
	{
		pyCallback = NULL;

		PyErr_Format(PyExc_AssertionError, "Baseapp::createEntityFromDBID: callback error!");
		PyErr_PrintEx(0);
		return NULL;
	}

	Baseapp::getSingleton().createEntityFromDBID(entityType, dbid, pyCallback, dbInterfaceName);
	S_Return;
}

//-------------------------------------------------------------------------------------
void Baseapp::createEntityFromDBID(const char* entityType, DBID dbid, PyObject* pyCallback, const std::string& dbInterfaceName)
{
	Components::ComponentInfos* dbmgrinfos = Components::getSingleton().getDbmgr();
	if(dbmgrinfos == NULL || dbmgrinfos->pChannel == NULL || dbmgrinfos->cid == 0)
	{
		PyErr_Format(PyExc_AssertionError, "Baseapp::createEntityFromDBID: not found dbmgr!\n");
		PyErr_PrintEx(0);
		return;
	}

	DBInterfaceInfo* pDBInterfaceInfo = g_kbeSrvConfig.dbInterface(dbInterfaceName);
	if (pDBInterfaceInfo->isPure)
	{
		ERROR_MSG(fmt::format("Baseapp::createEntityFromDBID: dbInterface({}) is a pure database does not support Entity! "
			"kbengine[_defs].xml->dbmgr->databaseInterfaces->*->pure\n",
			dbInterfaceName));

		return;
	}

	int dbInterfaceIndex = pDBInterfaceInfo->index;
	if (dbInterfaceIndex < 0)
	{
		PyErr_Format(PyExc_TypeError, "Baseapp::createEntityFromDBID: not found dbInterface(%s)!", 
			dbInterfaceName.c_str());

		PyErr_PrintEx(0);
		return;
	}

	CALLBACK_ID callbackID = 0;
	if(pyCallback != NULL)
	{
		callbackID = callbackMgr().save(pyCallback,
			CallbackSourceContext::component(DBMGR_TYPE, dbmgrinfos->cid,
				dbmgrinfos->pChannel->sessionEpoch()));
	}

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	pBundle->newMessage(DbmgrInterface::queryEntity);

	ENTITY_ID entityID = idClient_.alloc();
	KBE_ASSERT(entityID > 0);

	DbmgrInterface::queryEntityArgs7::staticAddToBundle((*pBundle), 
		dbInterfaceIndex, g_componentID, 0, dbid, entityType, callbackID, entityID);
	
	dbmgrinfos->pChannel->send(pBundle);
}

//-------------------------------------------------------------------------------------
void Baseapp::onCreateEntityFromDBIDCallback(Network::Channel* pChannel, KBEngine::MemoryStream& s)
{
	if (!Components::getSingleton().isExpectedComponentChannel(DBMGR_TYPE, pChannel))
	{
		WARNING_MSG(fmt::format("Baseapp::onCreateEntityFromDBIDCallback: rejected non-DBMgr source, addr={}.\n",
			pChannel->c_str()));
		s.done();
		return;
	}
	if (!validateDBIDCallbackHeader(s, false))
	{
		WARNING_MSG("Baseapp::onCreateEntityFromDBIDCallback: rejected malformed or oversized payload.\n");
		s.done();
		return;
	}
	Components::ComponentInfos* callbackSourceInfos =
		Components::getSingleton().findComponent(pChannel);
	const CallbackSourceContext callbackSource = CallbackSourceContext::component(
		DBMGR_TYPE, callbackSourceInfos != NULL ? callbackSourceInfos->cid : 0,
		pChannel != NULL ? pChannel->sessionEpoch() : 0);
	
	std::string entityType;
	DBID dbid;
	CALLBACK_ID callbackID;
	bool success = false;
	bool wasActive = false;
	ENTITY_ID entityID;
	COMPONENT_ID wasActiveCID = 0;
	ENTITY_ID wasActiveEntityID = 0;
	uint16 dbInterfaceIndex = 0;
	COMPONENT_ID createToComponentID = 0;

	s >> createToComponentID;
	s >> dbInterfaceIndex;
	s >> entityType;
	s >> dbid;
	s >> callbackID;
	s >> success;
	s >> entityID;
	s >> wasActive;

	if(wasActive)
	{
		s >> wasActiveCID;
		s >> wasActiveEntityID;
	}

	if (createToComponentID != g_componentID)
	{
		ERROR_MSG(fmt::format("Baseapp::onCreateEntityFromDBID: createToComponentID({}) != currComponentID({}), "
			"dbInterfaceIndex={}, entityType={}, dbid={}, callbackID={}, success={}, entityID={}, wasActive={}, wasActiveCID={}, wasActiveEntityID={}!\n",
			createToComponentID, g_componentID, dbInterfaceIndex, entityType, dbid, callbackID, success, entityID, wasActive, wasActiveCID, wasActiveEntityID));

		s.done();
		return;
	}

	if(!success)
	{
		if(callbackID > 0)
		{
			PyObject* baseEntityRef = NULL;

			if(wasActive && wasActiveCID > 0 && wasActiveEntityID > 0)
			{
				Entity* pEntity = this->findEntity(wasActiveEntityID);
				if(pEntity)
				{
					baseEntityRef = static_cast<PyObject*>(pEntity);
					Py_INCREF(baseEntityRef);
				}
				else
				{
					// 如果createEntityFromDBID类接口返回实体已经检出且在当前进程上，但是当前进程上无法找到实体时应该给出错误
					// 这种情况通常是异步的环境中从db查询到已经检出，但等回调时可能实体已经销毁了而造成的
					if(wasActiveCID != g_componentID)
					{
						baseEntityRef = static_cast<PyObject*>(new EntityCall(EntityDef::findScriptModule(entityType.c_str()), 
							NULL, wasActiveCID, wasActiveEntityID, ENTITYCALL_TYPE_BASE));
					}
					else
					{
						ERROR_MSG(fmt::format("Baseapp::onCreateEntityFromDBID: create {}({}) is failed! A local reference, But it has been destroyed!\n",
							entityType.c_str(), dbid));

						baseEntityRef = Py_None;
						Py_INCREF(baseEntityRef);
						wasActive = false;
					}
				}
			}
			else
			{
				baseEntityRef = Py_None;
				Py_INCREF(baseEntityRef);
				wasActive = false;

				ERROR_MSG(fmt::format("Baseapp::onCreateEntityFromDBID: create {}({}) is failed!\n",
					entityType.c_str(), dbid));
			}

			// baseEntityRef, dbid, wasActive
			PyObjectPtr pyfunc = pyCallbackMgr_.take(callbackID, callbackSource);
			if(pyfunc != NULL)
			{
				SCOPED_PROFILE(SCRIPTCALL_PROFILE);
				PyObject* pyResult = PyObject_CallFunction(pyfunc.get(), 
													const_cast<char*>("OKi"), 
													baseEntityRef, dbid, wasActive);

				if(pyResult != NULL)
					Py_DECREF(pyResult);
				else
					SCRIPT_ERROR_CHECK();
			}
			else
			{
				ERROR_MSG(fmt::format("Baseapp::onCreateEntityFromDBID: not found callback:{}.\n",
					callbackID));
			}

			Py_DECREF(baseEntityRef);
		}
		
		s.done();
		return;
	}

	// 持久化流可能直接构造组件对象，解析前必须恢复目标实体和 Base 域上下文。
	// Persistent streams may construct components directly, so restore the target entity and Base domain before parsing.
	if (entityID <= 0)
	{
		ERROR_MSG(fmt::format("Baseapp::onCreateEntityFromDBID: invalid entityID={} from DBMgr.\n", entityID));
		s.done();
		return;
	}
	EntityDef::context().currEntityID = entityID;
	EntityDef::context().currComponentType = BASEAPP_TYPE;
	PyObject* pyDict = createDictDataFromPersistentStream(s, entityType.c_str());
	PyObject* e = Baseapp::getSingleton().createEntity(entityType.c_str(), pyDict, false, entityID);
	if(e)
	{
		static_cast<Entity*>(e)->dbid(dbInterfaceIndex, dbid);
		static_cast<Entity*>(e)->initializeEntity(pyDict);
		Py_DECREF(pyDict);

		KBE_SHA1 sha;
		uint32 digest[5];
		sha.Input(s.data(), s.length());
		sha.Result(digest);
		static_cast<Entity*>(e)->setDirty((uint32*)&digest[0]);
	}
	else
	{
		ERROR_MSG(fmt::format("Baseapp::onCreateEntityFromDBID: create {}({}) is failed, e == NULL!\n", 
			entityType.c_str(), dbid));

		if(callbackID > 0)
		{
			PyObjectPtr pyfunc = pyCallbackMgr_.take(callbackID, callbackSource);
			if(pyfunc)
			{
				// 不需要通知脚本
			}
		}

		return;
	}

	if(callbackID > 0)
	{
		//if(e != NULL)
		//	Py_INCREF(e);

		// baseEntityRef, dbid, wasActive
		PyObjectPtr pyfunc = pyCallbackMgr_.take(callbackID, callbackSource);
		if(pyfunc != NULL)
		{
			SCOPED_PROFILE(SCRIPTCALL_PROFILE);
			PyObject* pyResult = PyObject_CallFunction(pyfunc.get(), 
												const_cast<char*>("OKi"), 
												e, dbid, wasActive);

			if(pyResult != NULL)
				Py_DECREF(pyResult);
			else
				SCRIPT_ERROR_CHECK();
		}
		else
		{
			ERROR_MSG(fmt::format("Baseapp::onCreateEntityFromDBID: not found callback:{}.\n",
				callbackID));
		}
	}
}

//-------------------------------------------------------------------------------------
PyObject* Baseapp::__py_createEntityAnywhereFromDBID(PyObject* self, PyObject* args)
{
	int argCount = (int)PyTuple_Size(args);
	PyObject* pyCallback = NULL;
	const char* entityType = NULL;
	int ret = 0;
	DBID dbid = 0;
	PyObject* pyEntityType = NULL;
	PyObject* pyDBInterfaceName = NULL;
	std::string dbInterfaceName = "default";

	switch(argCount)
	{
		case 4:
		{
			ret = PyArg_ParseTuple(args, "O|K|O|O", &pyEntityType, &dbid, &pyCallback, &pyDBInterfaceName);
			break;
		}
		case 3:
		{
				ret = PyArg_ParseTuple(args, "O|K|O", &pyEntityType, &dbid, &pyCallback);
				break;
		}
		case 2:
		{
				ret = PyArg_ParseTuple(args, "O|K", &pyEntityType, &dbid);
				break;
		}
		default:
		{
				PyErr_Format(PyExc_AssertionError, "%s: args require 2 or 3 args, gived %d!\n",
					__FUNCTION__, argCount);	
				PyErr_PrintEx(0);
				return NULL;
		}
	};

	if (!ret)
	{
		PyErr_Format(PyExc_TypeError, "KBEngine::createEntityAnywhereFromDBID: args error!");
		PyErr_PrintEx(0);
		return NULL;
	}

	if (pyDBInterfaceName)
	{
		dbInterfaceName = PyUnicode_AsUTF8AndSize(pyDBInterfaceName, NULL);

		DBInterfaceInfo* pDBInterfaceInfo = g_kbeSrvConfig.dbInterface(dbInterfaceName);
		if (pDBInterfaceInfo->isPure)
		{
			ERROR_MSG(fmt::format("Baseapp::createEntityAnywhereFromDBID: dbInterface({}) is a pure database does not support Entity! "
				"kbengine[_defs].xml->dbmgr->databaseInterfaces->*->pure\n",
				dbInterfaceName));

			return NULL;
		}

		int dbInterfaceIndex = pDBInterfaceInfo->index;
		if (dbInterfaceIndex < 0)
		{
			PyErr_Format(PyExc_TypeError, "Baseapp::createEntityAnywhereFromDBID: not found dbInterface(%s)!",
				dbInterfaceName.c_str());

			PyErr_PrintEx(0);
			return NULL;
		}
	}

	if(pyEntityType)
	{
		entityType = PyUnicode_AsUTF8AndSize(pyEntityType, NULL);
		if (!entityType)
		{
			SCRIPT_ERROR_CHECK();
		}
	}

	if(entityType == NULL || strlen(entityType) <= 0 || ret == -1)
	{
		PyErr_Format(PyExc_AssertionError, "Baseapp::createEntityAnywhereFromDBID: args error, entityType=%s!", 
			(entityType ? entityType : "NULL"));

		PyErr_PrintEx(0);
		return NULL;
	}

	if(EntityDef::findScriptModule(entityType) == NULL)
	{
		PyErr_Format(PyExc_AssertionError, "Baseapp::createEntityAnywhereFromDBID: entityType error!");
		PyErr_PrintEx(0);
		return NULL;
	}

	if(dbid <= 0)
	{
		PyErr_Format(PyExc_AssertionError, "Baseapp::createEntityAnywhereFromDBID: dbid error!");
		PyErr_PrintEx(0);
		return NULL;
	}

	if(pyCallback && !PyCallable_Check(pyCallback))
	{
		pyCallback = NULL;

		PyErr_Format(PyExc_AssertionError, "Baseapp::createEntityAnywhereFromDBID: callback error!");
		PyErr_PrintEx(0);
		return NULL;
	}

	Baseapp::getSingleton().createEntityAnywhereFromDBID(entityType, dbid, pyCallback, dbInterfaceName);
	S_Return;
}

//-------------------------------------------------------------------------------------
void Baseapp::createEntityAnywhereFromDBID(const char* entityType, DBID dbid, PyObject* pyCallback, const std::string& dbInterfaceName)
{
	Network::Channel* pBaseappmgrChannel = Components::getSingleton().getBaseappmgrChannel();
	if (pBaseappmgrChannel == NULL)
	{
		ERROR_MSG(fmt::format("Baseapp::createEntityAnywhereFromDBID: create {}({}) error, not found baseappmgr!\n",
			entityType, dbid));

		return;
	}

	DBInterfaceInfo* pDBInterfaceInfo = g_kbeSrvConfig.dbInterface(dbInterfaceName);
	if (pDBInterfaceInfo->isPure)
	{
		ERROR_MSG(fmt::format("Baseapp::createEntityAnywhereFromDBID: dbInterface({}) is a pure database does not support Entity! "
			"kbengine[_defs].xml->dbmgr->databaseInterfaces->*->pure\n",
			dbInterfaceName));

		return;
	}

	int dbInterfaceIndex = pDBInterfaceInfo->index;
	if (dbInterfaceIndex < 0)
	{
		PyErr_Format(PyExc_TypeError, "Baseapp::createEntityAnywhereFromDBID: not found dbInterface(%s)!", 
			dbInterfaceName.c_str());

		PyErr_PrintEx(0);
		return;
	}

	uint16 udbInterfaceIndex = dbInterfaceIndex;

	CALLBACK_ID callbackID = 0;
	if(pyCallback != NULL)
	{
		callbackID = callbackMgr().save(pyCallback,
			CallbackSourceContext((uint32(1) << DBMGR_TYPE) | (uint32(1) << BASEAPP_TYPE) |
				(uint32(1) << BASEAPPMGR_TYPE)));
	}

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	pBundle->newMessage(BaseappmgrInterface::reqCreateEntityAnywhereFromDBIDQueryBestBaseappID);
	(*pBundle) << entityType << dbid << callbackID << udbInterfaceIndex;
	pBaseappmgrChannel->send(pBundle);
}

//-------------------------------------------------------------------------------------
void Baseapp::onGetCreateEntityAnywhereFromDBIDBestBaseappID(Network::Channel* pChannel, KBEngine::MemoryStream& s)
{
	if (!Components::getSingleton().isExpectedComponentChannel(BASEAPPMGR_TYPE, pChannel))
	{
		WARNING_MSG(fmt::format("Baseapp::onGetCreateEntityAnywhereFromDBIDBestBaseappID: rejected non-BaseAppMgr source, addr={}.\n",
			pChannel->c_str()));
		s.done();
		return;
	}
	Components::ComponentInfos* callbackSourceInfos = Components::getSingleton().findComponent(pChannel);
	const CallbackSourceContext callbackSource = CallbackSourceContext::component(
		BASEAPPMGR_TYPE, callbackSourceInfos != NULL ? callbackSourceInfos->cid : 0,
		pChannel != NULL ? pChannel->sessionEpoch() : 0);
	
	COMPONENT_ID targetComponentID;
	s >> targetComponentID;

	// 如果为0说明没有可用的，那么就用自己来创建好了
	if (targetComponentID == 0)
		targetComponentID = g_componentID;

	std::string entityType;
	DBID dbid;
	CALLBACK_ID callbackID;
	uint16 dbInterfaceIndex;

	s >> entityType;
	s >> dbid;
	s >> callbackID;
	s >> dbInterfaceIndex;

	Components::ComponentInfos* dbmgrinfos = Components::getSingleton().getDbmgr();
	if (dbmgrinfos == NULL || dbmgrinfos->pChannel == NULL || dbmgrinfos->cid == 0)
	{
		ERROR_MSG(fmt::format("Baseapp::createEntityAnywhereFromDBID: not found dbmgr!\n"));

		if (callbackID > 0)
		{
			PyObjectPtr pyfunc = pyCallbackMgr_.take(callbackID, callbackSource);
			if (pyfunc != NULL)
			{
			}
		}

		return;
	}

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	pBundle->newMessage(DbmgrInterface::queryEntity);

	ENTITY_ID entityID = idClient_.alloc();
	KBE_ASSERT(entityID > 0);

	DbmgrInterface::queryEntityArgs7::staticAddToBundle((*pBundle),
		dbInterfaceIndex, targetComponentID, 1, dbid, entityType, callbackID, entityID);

	dbmgrinfos->pChannel->send(pBundle);
}

//-------------------------------------------------------------------------------------
void Baseapp::onCreateEntityAnywhereFromDBIDCallback(Network::Channel* pChannel, KBEngine::MemoryStream& s)
{
	if (!Components::getSingleton().isExpectedComponentChannel(DBMGR_TYPE, pChannel))
	{
		WARNING_MSG(fmt::format("Baseapp::onCreateEntityAnywhereFromDBIDCallback: rejected non-DBMgr source, addr={}.\n",
			pChannel->c_str()));
		s.done();
		return;
	}
	if (!validateDBIDCallbackHeader(s, false))
	{
		WARNING_MSG("Baseapp::onCreateEntityAnywhereFromDBIDCallback: rejected malformed or oversized payload.\n");
		s.done();
		return;
	}
	Components::ComponentInfos* callbackSourceInfos = Components::getSingleton().findComponent(pChannel);
	const CallbackSourceContext callbackSource = CallbackSourceContext::component(
		DBMGR_TYPE, callbackSourceInfos != NULL ? callbackSourceInfos->cid : 0,
		pChannel != NULL ? pChannel->sessionEpoch() : 0);
	
	size_t currpos = s.rpos();

	std::string entityType;
	DBID dbid;
	CALLBACK_ID callbackID;
	bool success = false;
	bool wasActive = false;
	ENTITY_ID entityID;
	COMPONENT_ID wasActiveCID;
	ENTITY_ID wasActiveEntityID;
	uint16 dbInterfaceIndex;
	COMPONENT_ID createToComponentID = 0;

	s >> createToComponentID;
	s >> dbInterfaceIndex;
	s >> entityType;
	s >> dbid;
	s >> callbackID;
	s >> success;
	s >> entityID;
	s >> wasActive;

	if(wasActive)
	{
		s >> wasActiveCID;
		s >> wasActiveEntityID;
	}

	if(!success)
	{
		if(callbackID > 0)
		{
			PyObject* baseEntityRef = NULL;

			if(wasActive && wasActiveCID > 0 && wasActiveEntityID > 0)
			{
				Entity* pEntity = this->findEntity(wasActiveEntityID);
				if(pEntity)
				{
					baseEntityRef = static_cast<PyObject*>(pEntity);
					Py_INCREF(baseEntityRef);
				}
				else
				{
					// 如果createEntityFromDBID类接口返回实体已经检出且在当前进程上，但是当前进程上无法找到实体时应该给出错误
					// 这种情况通常是异步的环境中从db查询到已经检出，但等回调时可能实体已经销毁了而造成的
					if(wasActiveCID != g_componentID)
					{
						baseEntityRef = static_cast<PyObject*>(new EntityCall(EntityDef::findScriptModule(entityType.c_str()), 
							NULL, wasActiveCID, wasActiveEntityID, ENTITYCALL_TYPE_BASE));
					}
					else
					{
						ERROR_MSG(fmt::format("Baseapp::createEntityAnywhereFromDBID: create {}({}) is failed! A local reference, But it has been destroyed!\n",
							entityType.c_str(), dbid));

						baseEntityRef = Py_None;
						Py_INCREF(baseEntityRef);
						wasActive = false;
					}
				}
			}
			else
			{
				ERROR_MSG(fmt::format("Baseapp::createEntityAnywhereFromDBID: create {}({}) is failed.\n", 
					entityType.c_str(), dbid));

				wasActive = false;
				baseEntityRef = Py_None;
				Py_INCREF(baseEntityRef);
			}

			// baseEntityRef, dbid, wasActive
			PyObjectPtr pyfunc = pyCallbackMgr_.take(callbackID, callbackSource);
			if(pyfunc != NULL)
			{
				SCOPED_PROFILE(SCRIPTCALL_PROFILE);
				PyObject* pyResult = PyObject_CallFunction(pyfunc.get(), 
													const_cast<char*>("OKi"), 
													baseEntityRef, dbid, wasActive);

				if(pyResult != NULL)
					Py_DECREF(pyResult);
				else
					SCRIPT_ERROR_CHECK();
			}
			else
			{
				ERROR_MSG(fmt::format("Baseapp::createEntityAnywhereFromDBID: not found callback:{}.\n",
					callbackID));
			}

			Py_DECREF(baseEntityRef);
		}
		
		s.done();
		return;
	}

	Network::Channel* pBaseappmgrChannel = Components::getSingleton().getBaseappmgrChannel();
	if(pBaseappmgrChannel == NULL)
	{
		ERROR_MSG(fmt::format("Baseapp::createEntityAnywhereFromDBID: create {}({}) error, not found baseappmgr!\n", 
			entityType.c_str(), dbid));

		if (callbackID > 0)
		{
			PyObjectPtr pyfunc = pyCallbackMgr_.take(callbackID, callbackSource);
			if (pyfunc != NULL)
			{
			}
		}

		return;
	}

	s.rpos((int)currpos);

	MemoryStream* stream = MemoryStream::createPoolObject(OBJECTPOOL_POINT);
	(*stream) << createToComponentID << g_componentID;
	stream->append(s);
	s.done();

	// 通知baseappmgr在其他baseapp上创建entity
	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	pBundle->newMessage(BaseappmgrInterface::reqCreateEntityAnywhereFromDBID);
	pBundle->append((*stream));
	pBaseappmgrChannel->send(pBundle);
	MemoryStream::reclaimPoolObject(stream);
}

//-------------------------------------------------------------------------------------
void Baseapp::createEntityAnywhereFromDBIDOtherBaseapp(Network::Channel* pChannel, KBEngine::MemoryStream& s)
{
	if (!Components::getSingleton().isExpectedComponentChannel(BASEAPPMGR_TYPE, pChannel))
	{
		WARNING_MSG(fmt::format("Baseapp::createEntityAnywhereFromDBIDOtherBaseapp: rejected non-BaseAppMgr source, addr={}.\n",
			pChannel->c_str()));
		s.done();
		return;
	}
	if (!validateDBIDCallbackHeader(s, true))
	{
		WARNING_MSG("Baseapp::createEntityAnywhereFromDBIDOtherBaseapp: rejected malformed or oversized payload.\n");
		s.done();
		return;
	}
	
	std::string entityType;
	DBID dbid;
	CALLBACK_ID callbackID;
	bool success = false;
	bool wasActive = false;
	ENTITY_ID entityID;
	COMPONENT_ID sourceBaseappID;
	uint16 dbInterfaceIndex;
	COMPONENT_ID createToComponentID = 0;

	s >> sourceBaseappID;
	s >> createToComponentID;
	s >> dbInterfaceIndex;
	s >> entityType;
	s >> dbid;
	s >> callbackID;
	s >> success;
	s >> entityID;
	s >> wasActive;

	if (createToComponentID != g_componentID)
	{
		ERROR_MSG(fmt::format("Baseapp::createEntityAnywhereFromDBIDOtherBaseapp: createToComponentID({}) != currComponentID({}), "
			"sourceBaseappID={}, dbInterfaceIndex={}, entityType={}, dbid={}, callbackID={}, success={}, entityID={}, wasActive={}!\n",
			createToComponentID, g_componentID, sourceBaseappID, dbInterfaceIndex, entityType, dbid, callbackID, success, entityID, wasActive));

		s.done();
		return;
	}

	if (entityID <= 0)
	{
		ERROR_MSG(fmt::format("Baseapp::createEntityAnywhereFromDBIDOtherBaseapp: invalid entityID={}.\n", entityID));
		s.done();
		return;
	}
	EntityDef::context().currEntityID = entityID;
	EntityDef::context().currComponentType = BASEAPP_TYPE;
	PyObject* pyDict = createDictDataFromPersistentStream(s, entityType.c_str());
	PyObject* e = Baseapp::getSingleton().createEntity(entityType.c_str(), pyDict, false, entityID);
	if(e)
	{
		static_cast<Entity*>(e)->dbid(dbInterfaceIndex, dbid);
		static_cast<Entity*>(e)->initializeEntity(pyDict);
		Py_DECREF(pyDict);

		KBE_SHA1 sha;
		uint32 digest[5];
		sha.Input(s.data(), s.length());
		sha.Result(digest);
		static_cast<Entity*>(e)->setDirty((uint32*)&digest[0]);
	}
	else
	{
		ERROR_MSG(fmt::format("Baseapp::createEntityAnywhereFromDBIDOtherBaseapp: create {}({}) is failed, e == NULL!\n", 
			entityType.c_str(), dbid));

		if(callbackID > 0 && g_componentID == sourceBaseappID)
		{
			PyObjectPtr pyfunc = pyCallbackMgr_.take(callbackID);
			if(pyfunc)
			{
				// 不需要通知脚本
			}
		}

		return;
	}

	// 是否本地组件就是发起源， 如果是直接在本地调用回调
	if(g_componentID == sourceBaseappID)
	{
		onCreateEntityAnywhereFromDBIDOtherBaseappCallback(NULL, g_componentID, entityType, static_cast<Entity*>(e)->id(), callbackID, dbid);
	}
	else
	{
		// 通知baseapp, 创建好了
		Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
		pBundle->newMessage(BaseappInterface::onCreateEntityAnywhereFromDBIDOtherBaseappCallback);


		BaseappInterface::onCreateEntityAnywhereFromDBIDOtherBaseappCallbackArgs5::staticAddToBundle((*pBundle), 
			g_componentID, entityType, static_cast<Entity*>(e)->id(), callbackID, dbid);

		Components::ComponentInfos* baseappinfos = Components::getSingleton().findComponent(BASEAPP_TYPE, sourceBaseappID);
		if(baseappinfos == NULL || baseappinfos->pChannel == NULL || baseappinfos->cid == 0)
		{
			ForwardItem* pFI = new ForwardItem();
			pFI->pHandler = NULL;
			pFI->pBundle = pBundle;
			forward_messagebuffer_.push(sourceBaseappID, pFI);
			WARNING_MSG(fmt::format("Baseapp::createEntityAnywhereFromDBID: not found sourceBaseapp({}), message is buffered.\n", sourceBaseappID));
			return;
		}
		
		baseappinfos->pChannel->send(pBundle);
	}
}

//-------------------------------------------------------------------------------------
void Baseapp::onCreateEntityAnywhereFromDBIDOtherBaseappCallback(Network::Channel* pChannel, COMPONENT_ID createByBaseappID,
															   std::string entityType, ENTITY_ID createdEntityID, CALLBACK_ID callbackID, DBID dbid)
{
	if (pChannel != NULL)
	{
		Components::ComponentInfos* sourceInfos =
			Components::getSingleton().findComponent(BASEAPP_TYPE, createByBaseappID);
		if (!Security::isBoundComponentSource(createByBaseappID, sourceInfos, pChannel))
		{
			WARNING_MSG(fmt::format("Baseapp::onCreateEntityAnywhereFromDBIDOtherBaseappCallback: "
				"rejected unbound createByBaseappID={}, addr={}.\n", createByBaseappID, pChannel->c_str()));
			return;
		}
	}
	const CallbackSourceContext callbackSource = CallbackSourceContext::component(
		BASEAPP_TYPE, createByBaseappID,
		pChannel != NULL ? pChannel->sessionEpoch() : 0);
	
	if(callbackID > 0)
	{
		ScriptDefModule* sm = EntityDef::findScriptModule(entityType.c_str());
		if(sm == NULL)
		{
			ERROR_MSG(fmt::format("Baseapp::onCreateEntityAnywhereFromDBIDOtherBaseappCallback: not found entityType:{}.\n",
				entityType.c_str()));

			if (callbackID > 0)
			{
				PyObjectPtr pyfunc = pyCallbackMgr_.take(callbackID, callbackSource);
				if (pyfunc != NULL)
				{
				}
			}

			return;
		}

		// baseEntityRef, dbid, wasActive
		PyObjectPtr pyfunc = pyCallbackMgr_.take(callbackID, callbackSource);
		if(pyfunc != NULL)
		{
			Entity* pEntity = this->findEntity(createdEntityID);

			PyObject* pyResult = NULL;
			
			SCOPED_PROFILE(SCRIPTCALL_PROFILE);

			if(pEntity)
			{
				pyResult = PyObject_CallFunction(pyfunc.get(), 
												const_cast<char*>("OKi"), 
												pEntity, dbid, 0);
			}
			else
			{
				PyObject* mb = static_cast<PyObject*>(new EntityCall(sm, NULL, createByBaseappID, createdEntityID, ENTITYCALL_TYPE_BASE));
				pyResult = PyObject_CallFunction(pyfunc.get(), 
												const_cast<char*>("OKi"), 
												mb, dbid, 0);
				Py_DECREF(mb);
			}

			if(pyResult != NULL)
				Py_DECREF(pyResult);
			else
				SCRIPT_ERROR_CHECK();
		}
		else
		{
			ERROR_MSG(fmt::format("Baseapp::createEntityAnywhereFromDBID: not found callback:{}.\n",
				callbackID));
		}
	}
}

//-------------------------------------------------------------------------------------
PyObject* Baseapp::__py_createEntityRemotelyFromDBID(PyObject* self, PyObject* args)
{
	int argCount = (int)PyTuple_Size(args);
	PyObject* pyCallback = NULL, *pyEntityCall = NULL;
	const char* entityType = NULL;
	int ret = 0;
	DBID dbid = 0;
	PyObject* pyEntityType = NULL;
	PyObject* pyDBInterfaceName = NULL;
	std::string dbInterfaceName = "default";

	switch(argCount)
	{
		case 5:
		{
			ret = PyArg_ParseTuple(args, "O|K|O|O|O", &pyEntityType, &dbid, &pyEntityCall, &pyCallback, &pyDBInterfaceName);
			break;
		}
		case 4:
		{
				ret = PyArg_ParseTuple(args, "O|K|O|O", &pyEntityType, &dbid, &pyEntityCall, &pyCallback);
				break;
		}
		case 3:
		{
				ret = PyArg_ParseTuple(args, "O|K|O", &pyEntityType, &dbid, &pyEntityCall);
				break;
		}
		default:
		{
				PyErr_Format(PyExc_AssertionError, "%s: args require 3 ~ 5 args, gived %d!\n",
					__FUNCTION__, argCount);	
				PyErr_PrintEx(0);
				return NULL;
		}
	};

	if (!ret)
	{
		PyErr_Format(PyExc_TypeError, "KBEngine::createEntityRemotelyFromDBID: args error!");
		PyErr_PrintEx(0);
		return NULL;
	}

	if (pyDBInterfaceName)
	{
		dbInterfaceName = PyUnicode_AsUTF8AndSize(pyDBInterfaceName, NULL);

		DBInterfaceInfo* pDBInterfaceInfo = g_kbeSrvConfig.dbInterface(dbInterfaceName);
		if (pDBInterfaceInfo->isPure)
		{
			ERROR_MSG(fmt::format("Baseapp::createEntityRemotelyFromDBID: dbInterface({}) is a pure database does not support Entity! "
				"kbengine[_defs].xml->dbmgr->databaseInterfaces->*->pure\n",
				dbInterfaceName));

			return NULL;
		}

		int dbInterfaceIndex = pDBInterfaceInfo->index;
		if (dbInterfaceIndex < 0)
		{
			PyErr_Format(PyExc_TypeError, "Baseapp::createEntityRemotelyFromDBID: not found dbInterface(%s)!",
				dbInterfaceName.c_str());

			PyErr_PrintEx(0);
			return NULL;
		}
	}

	if(pyEntityType)
	{
		entityType = PyUnicode_AsUTF8AndSize(pyEntityType, NULL);
		if (!entityType)
		{
			SCRIPT_ERROR_CHECK();
		}
	}

	if(entityType == NULL || strlen(entityType) <= 0 || ret == -1)
	{
		PyErr_Format(PyExc_AssertionError, "Baseapp::createEntityRemotelyFromDBID: args error, entityType=%s!", 
			(entityType ? entityType : "NULL"));

		PyErr_PrintEx(0);
		return NULL;
	}

	if(EntityDef::findScriptModule(entityType) == NULL)
	{
		PyErr_Format(PyExc_AssertionError, "Baseapp::createEntityRemotelyFromDBID: entityType error!");
		PyErr_PrintEx(0);
		return NULL;
	}

	if(dbid <= 0)
	{
		PyErr_Format(PyExc_AssertionError, "Baseapp::createEntityRemotelyFromDBID: dbid error!");
		PyErr_PrintEx(0);
		return NULL;
	}

	if(pyCallback && !PyCallable_Check(pyCallback))
	{
		pyCallback = NULL;

		PyErr_Format(PyExc_AssertionError, "Baseapp::createEntityRemotelyFromDBID: callback error!");
		PyErr_PrintEx(0);
		return NULL;
	}

	if (pyEntityCall == NULL || !PyObject_TypeCheck(pyEntityCall, EntityCall::getScriptType()))
	{
		PyErr_Format(PyExc_TypeError, "create %s arg2 is not baseEntityCall!",
			entityType);

		PyErr_PrintEx(0);
		return 0;
	}

	EntityCallAbstract* baseEntityCall = static_cast<EntityCallAbstract*>(pyEntityCall);
	if (baseEntityCall->type() != ENTITYCALL_TYPE_BASE)
	{
		PyErr_Format(PyExc_TypeError, "create %s args2 not is a direct baseEntityCall!",
			entityType);

		PyErr_PrintEx(0);
		return 0;
	}

	Baseapp::getSingleton().createEntityRemotelyFromDBID(entityType, dbid, baseEntityCall->componentID(), pyCallback, dbInterfaceName);
	S_Return;
}

//-------------------------------------------------------------------------------------
void Baseapp::createEntityRemotelyFromDBID(const char* entityType, DBID dbid, COMPONENT_ID createToComponentID, PyObject* pyCallback, const std::string& dbInterfaceName)
{
	Components::ComponentInfos* dbmgrinfos = Components::getSingleton().getDbmgr();
	if (dbmgrinfos == NULL || dbmgrinfos->pChannel == NULL || dbmgrinfos->cid == 0)
	{
		ERROR_MSG(fmt::format("Baseapp::createEntityRemotelyFromDBID: not found dbmgr!\n"));
		return;
	}

	DBInterfaceInfo* pDBInterfaceInfo = g_kbeSrvConfig.dbInterface(dbInterfaceName);
	if (pDBInterfaceInfo->isPure)
	{
		ERROR_MSG(fmt::format("Baseapp::createEntityRemotelyFromDBID: dbInterface({}) is a pure database does not support Entity! "
			"kbengine[_defs].xml->dbmgr->databaseInterfaces->*->pure\n",
			dbInterfaceName));

		return;
	}

	int dbInterfaceIndex = pDBInterfaceInfo->index;
	if (dbInterfaceIndex < 0)
	{
		PyErr_Format(PyExc_TypeError, "Baseapp::createEntityRemotelyFromDBID: not found dbInterface(%s)!", 
			dbInterfaceName.c_str());

		PyErr_PrintEx(0);
		return;
	}

	CALLBACK_ID callbackID = 0;
	if(pyCallback != NULL)
	{
		callbackID = callbackMgr().save(pyCallback,
			CallbackSourceContext((uint32(1) << DBMGR_TYPE) | (uint32(1) << BASEAPP_TYPE) |
				(uint32(1) << BASEAPPMGR_TYPE)));
	}

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	pBundle->newMessage(DbmgrInterface::queryEntity);

	ENTITY_ID entityID = idClient_.alloc();
	KBE_ASSERT(entityID > 0);

	DbmgrInterface::queryEntityArgs7::staticAddToBundle((*pBundle),
		dbInterfaceIndex, createToComponentID, 2, dbid, entityType, callbackID, entityID);

	dbmgrinfos->pChannel->send(pBundle);
}

//-------------------------------------------------------------------------------------
void Baseapp::onCreateEntityRemotelyFromDBIDCallback(Network::Channel* pChannel, KBEngine::MemoryStream& s)
{
	if (!Components::getSingleton().isExpectedComponentChannel(DBMGR_TYPE, pChannel))
	{
		WARNING_MSG(fmt::format("Baseapp::onCreateEntityRemotelyFromDBIDCallback: rejected non-DBMgr source, addr={}.\n",
			pChannel->c_str()));
		s.done();
		return;
	}
	if (!validateDBIDCallbackHeader(s, false))
	{
		WARNING_MSG("Baseapp::onCreateEntityRemotelyFromDBIDCallback: rejected malformed or oversized payload.\n");
		s.done();
		return;
	}
	Components::ComponentInfos* callbackSourceInfos = Components::getSingleton().findComponent(pChannel);
	const CallbackSourceContext callbackSource = CallbackSourceContext::component(
		DBMGR_TYPE, callbackSourceInfos != NULL ? callbackSourceInfos->cid : 0,
		pChannel != NULL ? pChannel->sessionEpoch() : 0);
	
	size_t currpos = s.rpos();

	std::string entityType;
	DBID dbid;
	CALLBACK_ID callbackID;
	bool success = false;
	bool wasActive = false;
	ENTITY_ID entityID;
	COMPONENT_ID wasActiveCID;
	ENTITY_ID wasActiveEntityID;
	uint16 dbInterfaceIndex;
	COMPONENT_ID createToComponentID = 0;

	s >> createToComponentID;
	s >> dbInterfaceIndex;
	s >> entityType;
	s >> dbid;
	s >> callbackID;
	s >> success;
	s >> entityID;
	s >> wasActive;

	if(wasActive)
	{
		s >> wasActiveCID;
		s >> wasActiveEntityID;
	}

	if(!success)
	{
		if(callbackID > 0)
		{
			PyObject* baseEntityRef = NULL;

			if(wasActive && wasActiveCID > 0 && wasActiveEntityID > 0)
			{
				Entity* pEntity = this->findEntity(wasActiveEntityID);
				if(pEntity)
				{
					baseEntityRef = static_cast<PyObject*>(pEntity);
					Py_INCREF(baseEntityRef);
				}
				else
				{
					// 如果createEntityFromDBID类接口返回实体已经检出且在当前进程上，但是当前进程上无法找到实体时应该给出错误
					// 这种情况通常是异步的环境中从db查询到已经检出，但等回调时可能实体已经销毁了而造成的
					if(wasActiveCID != g_componentID)
					{
						baseEntityRef = static_cast<PyObject*>(new EntityCall(EntityDef::findScriptModule(entityType.c_str()), 
							NULL, wasActiveCID, wasActiveEntityID, ENTITYCALL_TYPE_BASE));
					}
					else
					{
						ERROR_MSG(fmt::format("Baseapp::createEntityRemotelyFromDBID: create {}({}) is failed! A local reference, But it has been destroyed!\n",
							entityType.c_str(), dbid));

						baseEntityRef = Py_None;
						Py_INCREF(baseEntityRef);
						wasActive = false;
					}
				}
			}
			else
			{
				ERROR_MSG(fmt::format("Baseapp::createEntityRemotelyFromDBID: create {}({}) is failed.\n", 
					entityType.c_str(), dbid));

				wasActive = false;
				baseEntityRef = Py_None;
				Py_INCREF(baseEntityRef);
			}

			// baseEntityRef, dbid, wasActive
			PyObjectPtr pyfunc = pyCallbackMgr_.take(callbackID, callbackSource);
			if(pyfunc != NULL)
			{
				SCOPED_PROFILE(SCRIPTCALL_PROFILE);
				PyObject* pyResult = PyObject_CallFunction(pyfunc.get(), 
													const_cast<char*>("OKi"), 
													baseEntityRef, dbid, wasActive);

				if(pyResult != NULL)
					Py_DECREF(pyResult);
				else
					SCRIPT_ERROR_CHECK();
			}
			else
			{
				ERROR_MSG(fmt::format("Baseapp::createEntityRemotelyFromDBID: not found callback:{}.\n",
					callbackID));
			}

			Py_DECREF(baseEntityRef);
		}
		
		s.done();
		return;
	}

	Network::Channel* pBaseappmgrChannel = Components::getSingleton().getBaseappmgrChannel();
	if(pBaseappmgrChannel == NULL)
	{
		ERROR_MSG(fmt::format("Baseapp::createEntityRemotelyFromDBID: create {}({}) error, not found baseappmgr!\n", 
			entityType.c_str(), dbid));

		if (callbackID > 0)
		{
			PyObjectPtr pyfunc = pyCallbackMgr_.take(callbackID, callbackSource);
			if (pyfunc != NULL)
			{
			}
		}

		return;
	}

	s.rpos((int)currpos);

	MemoryStream* stream = MemoryStream::createPoolObject(OBJECTPOOL_POINT);
	(*stream) << createToComponentID << g_componentID;
	stream->append(s);
	s.done();

	// 通知baseappmgr在其他baseapp上创建entity
	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	pBundle->newMessage(BaseappmgrInterface::reqCreateEntityRemotelyFromDBID);
	pBundle->append((*stream));
	pBaseappmgrChannel->send(pBundle);
	MemoryStream::reclaimPoolObject(stream);
}

//-------------------------------------------------------------------------------------
void Baseapp::createEntityRemotelyFromDBIDOtherBaseapp(Network::Channel* pChannel, KBEngine::MemoryStream& s)
{
	if (!Components::getSingleton().isExpectedComponentChannel(BASEAPPMGR_TYPE, pChannel))
	{
		WARNING_MSG(fmt::format("Baseapp::createEntityRemotelyFromDBIDOtherBaseapp: rejected non-BaseAppMgr source, addr={}.\n",
			pChannel->c_str()));
		s.done();
		return;
	}
	if (!validateDBIDCallbackHeader(s, true))
	{
		WARNING_MSG("Baseapp::createEntityRemotelyFromDBIDOtherBaseapp: rejected malformed or oversized payload.\n");
		s.done();
		return;
	}
	
	std::string entityType;
	DBID dbid;
	CALLBACK_ID callbackID;
	bool success = false;
	bool wasActive = false;
	ENTITY_ID entityID;
	COMPONENT_ID sourceBaseappID;
	uint16 dbInterfaceIndex;
	COMPONENT_ID createToComponentID = 0;

	s >> sourceBaseappID;
	s >> createToComponentID;
	s >> dbInterfaceIndex;
	s >> entityType;
	s >> dbid;
	s >> callbackID;
	s >> success;
	s >> entityID;
	s >> wasActive;

	if (createToComponentID != g_componentID)
	{
		ERROR_MSG(fmt::format("Baseapp::createEntityRemotelyFromDBIDOtherBaseapp: createToComponentID({}) != currComponentID({}), "
			"sourceBaseappID={}, dbInterfaceIndex={}, entityType={}, dbid={}, callbackID={}, success={}, entityID={}, wasActive={}!\n",
			createToComponentID, g_componentID, sourceBaseappID, dbInterfaceIndex, entityType, dbid, callbackID, success, entityID, wasActive));

		s.done();
		return;
	}

	if (entityID <= 0)
	{
		ERROR_MSG(fmt::format("Baseapp::createEntityRemotelyFromDBIDOtherBaseapp: invalid entityID={}.\n", entityID));
		s.done();
		return;
	}
	EntityDef::context().currEntityID = entityID;
	EntityDef::context().currComponentType = BASEAPP_TYPE;
	PyObject* pyDict = createDictDataFromPersistentStream(s, entityType.c_str());
	PyObject* e = Baseapp::getSingleton().createEntity(entityType.c_str(), pyDict, false, entityID);
	if(e)
	{
		static_cast<Entity*>(e)->dbid(dbInterfaceIndex, dbid);
		static_cast<Entity*>(e)->initializeEntity(pyDict);
		Py_DECREF(pyDict);

		KBE_SHA1 sha;
		uint32 digest[5];
		sha.Input(s.data(), s.length());
		sha.Result(digest);
		static_cast<Entity*>(e)->setDirty((uint32*)&digest[0]);
	}
	else
	{
		ERROR_MSG(fmt::format("Baseapp::createEntityRemotelyFromDBIDOtherBaseapp: create {}({}) is failed, e == NULL!\n", 
			entityType.c_str(), dbid));

		if(callbackID > 0 && g_componentID == sourceBaseappID)
		{
			PyObjectPtr pyfunc = pyCallbackMgr_.take(callbackID);
			if(pyfunc)
			{
				// 不需要通知脚本
			}
		}

		return;
	}

	// 是否本地组件就是发起源， 如果是直接在本地调用回调
	if(g_componentID == sourceBaseappID)
	{
		onCreateEntityRemotelyFromDBIDOtherBaseappCallback(NULL, g_componentID, entityType, static_cast<Entity*>(e)->id(), callbackID, dbid);
	}
	else
	{
		// 通知baseapp, 创建好了
		Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
		pBundle->newMessage(BaseappInterface::onCreateEntityRemotelyFromDBIDOtherBaseappCallback);


		BaseappInterface::onCreateEntityRemotelyFromDBIDOtherBaseappCallbackArgs5::staticAddToBundle((*pBundle), 
			g_componentID, entityType, static_cast<Entity*>(e)->id(), callbackID, dbid);

		Components::ComponentInfos* baseappinfos = Components::getSingleton().findComponent(BASEAPP_TYPE, sourceBaseappID);
		if(baseappinfos == NULL || baseappinfos->pChannel == NULL || baseappinfos->cid == 0)
		{
			ForwardItem* pFI = new ForwardItem();
			pFI->pHandler = NULL;
			pFI->pBundle = pBundle;
			forward_messagebuffer_.push(sourceBaseappID, pFI);
			WARNING_MSG(fmt::format("Baseapp::createEntityRemotelyFromDBID: not found sourceBaseapp({}), message is buffered.\n", sourceBaseappID));
			return;
		}
		
		baseappinfos->pChannel->send(pBundle);
	}
}

//-------------------------------------------------------------------------------------
void Baseapp::onCreateEntityRemotelyFromDBIDOtherBaseappCallback(Network::Channel* pChannel, COMPONENT_ID createByBaseappID,
														   std::string entityType, ENTITY_ID createdEntityID, CALLBACK_ID callbackID, DBID dbid)
{
	if (pChannel != NULL)
	{
		Components::ComponentInfos* sourceInfos =
			Components::getSingleton().findComponent(BASEAPP_TYPE, createByBaseappID);
		if (!Security::isBoundComponentSource(createByBaseappID, sourceInfos, pChannel))
		{
			WARNING_MSG(fmt::format("Baseapp::onCreateEntityRemotelyFromDBIDOtherBaseappCallback: "
				"rejected unbound createByBaseappID={}, addr={}.\n", createByBaseappID, pChannel->c_str()));
			return;
		}
	}
	const CallbackSourceContext callbackSource = CallbackSourceContext::component(
		BASEAPP_TYPE, createByBaseappID,
		pChannel != NULL ? pChannel->sessionEpoch() : 0);
	
	if(callbackID > 0)
	{
		ScriptDefModule* sm = EntityDef::findScriptModule(entityType.c_str());
		if(sm == NULL)
		{
			ERROR_MSG(fmt::format("Baseapp::onCreateEntityRemotelyFromDBIDOtherBaseappCallback: not found entityType:{}.\n",
				entityType.c_str()));

			if (callbackID > 0)
			{
				PyObjectPtr pyfunc = pyCallbackMgr_.take(callbackID, callbackSource);
				if (pyfunc != NULL)
				{
				}
			}

			return;
		}

		// baseEntityRef, dbid, wasActive
		PyObjectPtr pyfunc = pyCallbackMgr_.take(callbackID, callbackSource);
		if(pyfunc != NULL)
		{
			Entity* pEntity = this->findEntity(createdEntityID);

			PyObject* pyResult = NULL;
			
			SCOPED_PROFILE(SCRIPTCALL_PROFILE);

			if(pEntity)
			{
				pyResult = PyObject_CallFunction(pyfunc.get(), 
												const_cast<char*>("OKi"), 
												pEntity, dbid, 0);
			}
			else
			{
				PyObject* mb = static_cast<PyObject*>(new EntityCall(sm, NULL, createByBaseappID, createdEntityID, ENTITYCALL_TYPE_BASE));
				pyResult = PyObject_CallFunction(pyfunc.get(), 
												const_cast<char*>("OKi"), 
												mb, dbid, 0);
				Py_DECREF(mb);
			}

			if(pyResult != NULL)
				Py_DECREF(pyResult);
			else
				SCRIPT_ERROR_CHECK();
		}
		else
		{
			ERROR_MSG(fmt::format("Baseapp::createEntityRemotelyFromDBID: not found callback:{}.\n",
				callbackID));
		}
	}
}

//-------------------------------------------------------------------------------------
void Baseapp::createCellEntityInNewSpace(Entity* pEntity, PyObject* pyCellappIndex)
{
	ScriptDefModule* pScriptModule = pEntity->pScriptModule();
	if (!pScriptModule || !pScriptModule->hasCell())
	{
		ERROR_MSG(fmt::format("{}::createCellEntityInNewSpace: cannot find the cellapp script({})!\n",
			pEntity->scriptName(), pEntity->scriptName()));

		return;
	}

	// 如果cellappIndex为0，则代表不强制指定cellapp
	// 非0的情况下，选择的cellapp可以用1,2,3,4来代替
	// 假如预期有4个cellapp， 假如不够4个， 只有3个， 那么4代表1
	uint32 cellappIndex = 0;

	if (PyLong_Check(pyCellappIndex))
		cellappIndex = (uint32)PyLong_AsUnsignedLong(pyCellappIndex);

	ENTITY_ID id = pEntity->id();
	std::string entityType = pEntity->ob_type->tp_name;

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);

	(*pBundle).newMessage(CellappmgrInterface::reqCreateCellEntityInNewSpace);

	(*pBundle) << entityType;
	(*pBundle) << id;
	(*pBundle) << cellappIndex;
	(*pBundle) << componentID_;

	EntityCall* clientEntityCall = pEntity->clientEntityCall();
	bool hasClient = (clientEntityCall != NULL);
	(*pBundle) << hasClient;

	MemoryStream* s = MemoryStream::createPoolObject(OBJECTPOOL_POINT);

	try
	{
		pEntity->addCellDataToStream(CELLAPP_TYPE, ED_FLAG_ALL, s);
	}
	catch (MemoryStreamWriteOverflow & err)
	{
		ERROR_MSG(fmt::format("{}::createCellEntityInNewSpace({}): {}\n",
			pEntity->scriptName(), pEntity->id(), err.what()));

		MemoryStream::reclaimPoolObject(s);
		Network::Bundle::reclaimPoolObject(pBundle);
		return;
	}

	(*pBundle).append(*s);
	MemoryStream::reclaimPoolObject(s);
	
	Components::ComponentInfos* pComponents = Components::getSingleton().getCellappmgr();
	if(pComponents)
	{
		if(pComponents->pChannel != NULL)
		{
			pComponents->pChannel->send(pBundle);
		}
		else
		{
			ERROR_MSG("Baseapp::createCellEntityInNewSpace: cellappmgr channel is NULL.\n");
			Network::Bundle::reclaimPoolObject(pBundle);
		}
		
		return;
	}

	Network::Bundle::reclaimPoolObject(pBundle);
	ERROR_MSG("Baseapp::createCellEntityInNewSpace: not found cellappmgr.\n");
}

//-------------------------------------------------------------------------------------
void Baseapp::restoreSpaceInCell(Entity* pEntity, COMPONENT_ID lostCell)
{
	ENTITY_ID id = pEntity->id();
	std::string entityType = pEntity->ob_type->tp_name;

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);

	(*pBundle).newMessage(CellappmgrInterface::reqRestoreSpaceInCell);

	(*pBundle) << entityType;
	(*pBundle) << id;
	(*pBundle) << componentID_;
	(*pBundle) << pEntity->spaceID();
	(*pBundle) << lostCell;

	EntityCall* clientEntityCall = pEntity->clientEntityCall();
	bool hasClient = (clientEntityCall != NULL);
	(*pBundle) << hasClient;
	if (g_serverConfig.getCellAppMgr().cellappmgr_space_partitioning_enabled)
		(*pBundle) << pEntity->recoveryRoutingEpoch();

	MemoryStream* s = MemoryStream::createPoolObject(OBJECTPOOL_POINT);

	try
	{
		pEntity->addCellDataToStream(CELLAPP_TYPE, ED_FLAG_ALL, s);
	}
	catch (MemoryStreamWriteOverflow & err)
	{
		ERROR_MSG(fmt::format("{}::restoreSpaceInCell({}): {}\n",
			pEntity->scriptName(), pEntity->id(), err.what()));

		MemoryStream::reclaimPoolObject(s);
		Network::Bundle::reclaimPoolObject(pBundle);
		return;
	}

	(*pBundle).append(*s);
	MemoryStream::reclaimPoolObject(s);
	
	Components::ComponentInfos* pComponents = Components::getSingleton().getCellappmgr();
	if(pComponents)
	{
		if(pComponents->pChannel != NULL)
		{
			pComponents->pChannel->send(pBundle);
		}
		else
		{
			ERROR_MSG("Baseapp::restoreSpaceInCell: cellappmgr channel is NULL.\n");
			Network::Bundle::reclaimPoolObject(pBundle);
		}
		
		return;
	}
	
	Network::Bundle::reclaimPoolObject(pBundle);
	ERROR_MSG("Baseapp::restoreSpaceInCell: not found cellappmgr.\n");
}

//-------------------------------------------------------------------------------------
void Baseapp::createEntityAnywhere(const char* entityType, PyObject* params, PyObject* pyCallback)
{
	std::string strInitData = "";
	uint32 initDataLength = 0;
	if(params != NULL && PyDict_Check(params))
	{
		strInitData = script::Pickler::pickle(params);
		initDataLength = (uint32)strInitData.length();
	}

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	(*pBundle).newMessage(BaseappmgrInterface::reqCreateEntityAnywhere);

	(*pBundle) << entityType;
	(*pBundle) << initDataLength;
	if(initDataLength > 0)
		(*pBundle).append(strInitData.data(), initDataLength);

	(*pBundle) << componentID_;

	CALLBACK_ID callbackID = 0;
	if(pyCallback != NULL)
	{
		callbackID = callbackMgr().save(pyCallback,
			CallbackSourceContext::component(BASEAPP_TYPE));
	}

	(*pBundle) << callbackID;

	Components::ComponentInfos* pComponents = Components::getSingleton().getBaseappmgr();
	if(pComponents)
	{
		if(pComponents->pChannel != NULL)
		{
			pComponents->pChannel->send(pBundle);
		}
		else
		{
			ERROR_MSG("Baseapp::createEntityAnywhere: baseappmgr channel is NULL.\n");
			Network::Bundle::reclaimPoolObject(pBundle);
		}
		
		return;
	}

	Network::Bundle::reclaimPoolObject(pBundle);
	ERROR_MSG("Baseapp::createEntityAnywhere: not found baseappmgr.\n");
}

//-------------------------------------------------------------------------------------
void Baseapp::onCreateEntityAnywhere(Network::Channel* pChannel, MemoryStream& s)
{
	if(pChannel->isExternal())
		return;

	std::string strInitData = "";
	PyObject* params = NULL;
	std::string entityType;
	COMPONENT_ID componentID;
	CALLBACK_ID callbackID;

	s >> entityType;
	s.readBlob(strInitData);

	s >> componentID;
	s >> callbackID;

	if(strInitData.size() > 0)
		params = script::Pickler::unpickle(strInitData);

	Entity* pEntity = createEntity(entityType.c_str(), params);
	Py_XDECREF(params);

	if(pEntity == NULL)
	{
		ERROR_MSG(fmt::format("Baseapp::onCreateEntityAnywhere: create error! entityType={}, componentID={}, callbackID={}\n", 
			entityType, componentID, callbackID));

		return;
	}

	// 如果不是在发起创建entity的baseapp上创建则需要转发回调到发起方
	if(componentID != componentID_)
	{
		Components::ComponentInfos* cinfos = Components::getSingleton().findComponent(BASEAPP_TYPE, componentID);
		if(cinfos == NULL || cinfos->pChannel == NULL)
		{
			Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
			ForwardItem* pFI = new ForwardItem();
			pFI->pHandler = NULL;
			pFI->pBundle = pBundle;

			(*pBundle).newMessage(BaseappInterface::onCreateEntityAnywhereCallback);
			(*pBundle) << callbackID;
			(*pBundle) << entityType;
			(*pBundle) << pEntity->id();
			(*pBundle) << componentID_;
			forward_messagebuffer_.push(componentID, pFI);
			WARNING_MSG("Baseapp::onCreateEntityAnywhere: not found baseapp, message is buffered.\n");
			return;
		}

		Network::Channel* lpChannel = cinfos->pChannel;

		// 需要baseappmgr转发给目的baseapp
		Network::Bundle* pForwardbundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
		(*pForwardbundle).newMessage(BaseappInterface::onCreateEntityAnywhereCallback);
		(*pForwardbundle) << callbackID;
		(*pForwardbundle) << entityType;
		(*pForwardbundle) << pEntity->id();
		(*pForwardbundle) << componentID_;
		lpChannel->send(pForwardbundle);
	}
	else
	{
		ENTITY_ID eid = pEntity->id();
		_onCreateEntityAnywhereCallback(NULL, callbackID, entityType, eid, componentID_);
	}
}

//-------------------------------------------------------------------------------------
void Baseapp::onCreateEntityAnywhereCallback(Network::Channel* pChannel, KBEngine::MemoryStream& s)
{
	if(pChannel->isExternal())
		return;
	if (!validateEntityCallbackHeader(s))
	{
		WARNING_MSG("Baseapp::onCreateEntityAnywhereCallback: rejected malformed or oversized payload.\n");
		s.done();
		return;
	}

	CALLBACK_ID callbackID = 0;
	std::string entityType;
	ENTITY_ID eid = 0;
	COMPONENT_ID componentID = 0;
	
	s >> callbackID;
	s >> entityType;
	s >> eid;
	s >> componentID;
	_onCreateEntityAnywhereCallback(pChannel, callbackID, entityType, eid, componentID);
}

//-------------------------------------------------------------------------------------
void Baseapp::_onCreateEntityAnywhereCallback(Network::Channel* pChannel, CALLBACK_ID callbackID,
	std::string& entityType, ENTITY_ID eid, COMPONENT_ID componentID)
{
	if(callbackID == 0)
	{
		// 没有设定回调
		//ERROR_MSG(fmt::format("Baseapp::_onCreateEntityAnywhereCallback: error(callbackID == 0)! entityType={}, componentID={}\n", 
		//	entityType, componentID));

		return;
	}

	if (pChannel != NULL)
	{
		Components::ComponentInfos* sourceInfos =
			Components::getSingleton().findComponent(BASEAPP_TYPE, componentID);
		if (!Security::isBoundComponentSource(componentID, sourceInfos, pChannel))
		{
			WARNING_MSG(fmt::format("Baseapp::onCreateEntityAnywhereCallback: rejected unbound sourceComponent({}), channel={}!\n",
				componentID, pChannel->c_str()));
			return;
		}
	}

	// Validate the callback source before take(); an invalid packet must not consume
	// the legitimate pending callback. 在 take() 前校验来源，非法封包不得消费合法回调。
	const CallbackSourceContext callbackSource = CallbackSourceContext::component(
		BASEAPP_TYPE, pChannel != NULL ? componentID : g_componentID,
		pChannel != NULL ? pChannel->sessionEpoch() : 0);
	PyObjectPtr pyCallback = callbackMgr().take(callbackID, callbackSource);
	PyObject* pyargs = PyTuple_New(1);

	if(pChannel != NULL)
	{
		ScriptDefModule* sm = EntityDef::findScriptModule(entityType.c_str());
		if(sm == NULL)
		{
			ERROR_MSG(fmt::format("Baseapp::onCreateEntityAnywhereCallback: can't found entityType:{}.\n",
				entityType.c_str()));

			Py_DECREF(pyargs);
			return;
		}
		
		// 如果entity属于另一个baseapp创建则设置它的entitycall
		PyObject* mb = static_cast<EntityCall*>(new EntityCall(sm, NULL, componentID, eid, ENTITYCALL_TYPE_BASE));
		PyTuple_SET_ITEM(pyargs, 0, mb);
		
		if(pyCallback != NULL)
		{
			PyObject* pyRet = PyObject_CallObject(pyCallback.get(), pyargs);
			if(pyRet == NULL)
			{
				SCRIPT_ERROR_CHECK();
			}
			else
			{
				Py_DECREF(pyRet);
			}
		}
		else
		{
			ERROR_MSG(fmt::format("Baseapp::onCreateEntityAnywhereCallback: not found callback:{}.\n",
				callbackID));
		}

		//Py_DECREF(mb);
	}
	else
	{
		Entity* pEntity = pEntities_->find(eid);
		if(pEntity == NULL)
		{
			ERROR_MSG(fmt::format("Baseapp::onCreateEntityAnywhereCallback: can't found entity:{}.\n", eid));
			Py_DECREF(pyargs);
			return;
		}

		Py_INCREF(pEntity);
		PyTuple_SET_ITEM(pyargs, 0, pEntity);

		SCOPED_PROFILE(SCRIPTCALL_PROFILE);

		if(pyCallback != NULL)
		{
			PyObject* pyRet = PyObject_CallObject(pyCallback.get(), pyargs);
			if(pyRet == NULL)
			{
				SCRIPT_ERROR_CHECK();
			}
			else
			{
				Py_DECREF(pyRet);
			}
		}
		else
		{
			ERROR_MSG(fmt::format("Baseapp::onCreateEntityAnywhereCallback: not found callback:{}.\n",
				callbackID));
		}
	}

	SCRIPT_ERROR_CHECK();
	Py_DECREF(pyargs);
}

//-------------------------------------------------------------------------------------
void Baseapp::createEntityRemotely(const char* entityType, COMPONENT_ID componentID, PyObject* params, PyObject* pyCallback)
{
	std::string strInitData = "";
	uint32 initDataLength = 0;
	if (params != NULL && PyDict_Check(params))
	{
		strInitData = script::Pickler::pickle(params);
		initDataLength = (uint32)strInitData.length();
	}

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	(*pBundle).newMessage(BaseappmgrInterface::reqCreateEntityRemotely);

	// 创建到这个组件上
	(*pBundle) << componentID;

	(*pBundle) << entityType;
	(*pBundle) << initDataLength;

	if (initDataLength > 0)
		(*pBundle).append(strInitData.data(), initDataLength);

	(*pBundle) << componentID_;

	CALLBACK_ID callbackID = 0;
	if (pyCallback != NULL)
	{
		callbackID = callbackMgr().save(pyCallback,
			CallbackSourceContext::component(BASEAPP_TYPE));
	}

	(*pBundle) << callbackID;

	Components::ComponentInfos* pComponents = Components::getSingleton().getBaseappmgr();
	if (pComponents)
	{
		if (pComponents->pChannel != NULL)
		{
			pComponents->pChannel->send(pBundle);
		}
		else
		{
			ERROR_MSG("Baseapp::createEntityRemotely: baseappmgr channel is NULL.\n");
			Network::Bundle::reclaimPoolObject(pBundle);
		}

		return;
	}

	Network::Bundle::reclaimPoolObject(pBundle);
	ERROR_MSG("Baseapp::createEntityRemotely: not found baseappmgr.\n");
}

//-------------------------------------------------------------------------------------
void Baseapp::onCreateEntityRemotely(Network::Channel* pChannel, MemoryStream& s)
{
	if (pChannel->isExternal())
		return;

	std::string strInitData = "";
	PyObject* params = NULL;
	std::string entityType;
	COMPONENT_ID reqComponentID;
	CALLBACK_ID callbackID;

	s >> entityType;
	s.readBlob(strInitData);

	s >> reqComponentID;
	s >> callbackID;

	if (strInitData.size() > 0)
		params = script::Pickler::unpickle(strInitData);

	Entity* pEntity = createEntity(entityType.c_str(), params);
	Py_XDECREF(params);

	if (pEntity == NULL)
	{
		ERROR_MSG(fmt::format("Baseapp::onCreateEntityRemotely: create error! entityType={}, reqComponentID={}, callbackID={}\n",
			entityType, reqComponentID, callbackID));

		return;
	}

	// 如果不是在发起创建entity的baseapp上创建则需要转发回调到发起方
	if (reqComponentID != componentID_)
	{
		Components::ComponentInfos* cinfos = Components::getSingleton().findComponent(BASEAPP_TYPE, reqComponentID);
		if (cinfos == NULL || cinfos->pChannel == NULL)
		{
			Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
			ForwardItem* pFI = new ForwardItem();
			pFI->pHandler = NULL;
			pFI->pBundle = pBundle;

			(*pBundle).newMessage(BaseappInterface::onCreateEntityAnywhereCallback);
			(*pBundle) << callbackID;
			(*pBundle) << entityType;
			(*pBundle) << pEntity->id();
			(*pBundle) << componentID_;
			forward_messagebuffer_.push(reqComponentID, pFI);
			WARNING_MSG("Baseapp::onCreateEntityRemotely: not found baseapp, message is buffered.\n");
			return;
		}

		Network::Channel* lpChannel = cinfos->pChannel;

		// 需要baseappmgr转发给目的baseapp
		Network::Bundle* pForwardbundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
		(*pForwardbundle).newMessage(BaseappInterface::onCreateEntityRemotelyCallback);
		(*pForwardbundle) << callbackID;
		(*pForwardbundle) << entityType;
		(*pForwardbundle) << pEntity->id();
		(*pForwardbundle) << componentID_;
		lpChannel->send(pForwardbundle);
	}
	else
	{
		ENTITY_ID eid = pEntity->id();
		_onCreateEntityAnywhereCallback(NULL, callbackID, entityType, eid, componentID_);
	}
}

//-------------------------------------------------------------------------------------
void Baseapp::onCreateEntityRemotelyCallback(Network::Channel* pChannel, KBEngine::MemoryStream& s)
{
	if (pChannel->isExternal())
		return;
	if (!validateEntityCallbackHeader(s))
	{
		WARNING_MSG("Baseapp::onCreateEntityRemotelyCallback: rejected malformed or oversized payload.\n");
		s.done();
		return;
	}

	CALLBACK_ID callbackID = 0;
	std::string entityType;
	ENTITY_ID eid = 0;
	COMPONENT_ID componentID = 0;

	s >> callbackID;
	s >> entityType;
	s >> eid;
	s >> componentID;
	_onCreateEntityRemotelyCallback(pChannel, callbackID, entityType, eid, componentID);
}

//-------------------------------------------------------------------------------------
void Baseapp::_onCreateEntityRemotelyCallback(Network::Channel* pChannel, CALLBACK_ID callbackID,
	std::string& entityType, ENTITY_ID eid, COMPONENT_ID componentID)
{
	if (callbackID == 0)
	{
		// 没有设定回调
		//ERROR_MSG(fmt::format("Baseapp::_onCreateEntityRemotelyCallback: error(callbackID == 0)! entityType={}, componentID={}\n", 
		//	entityType, componentID));

		return;
	}

	if (pChannel != NULL)
	{
		Components::ComponentInfos* sourceInfos =
			Components::getSingleton().findComponent(BASEAPP_TYPE, componentID);
		if (!Security::isBoundComponentSource(componentID, sourceInfos, pChannel))
		{
			WARNING_MSG(fmt::format("Baseapp::onCreateEntityRemotelyCallback: rejected unbound sourceComponent({}), channel={}!\n",
				componentID, pChannel->c_str()));
			return;
		}
	}

	// Validate the callback source before take(); an invalid packet must not consume
	// the legitimate pending callback. 在 take() 前校验来源，非法封包不得消费合法回调。
	const CallbackSourceContext callbackSource = CallbackSourceContext::component(
		BASEAPP_TYPE, pChannel != NULL ? componentID : g_componentID,
		pChannel != NULL ? pChannel->sessionEpoch() : 0);
	PyObjectPtr pyCallback = callbackMgr().take(callbackID, callbackSource);
	PyObject* pyargs = PyTuple_New(1);

	if (pChannel != NULL)
	{
		ScriptDefModule* sm = EntityDef::findScriptModule(entityType.c_str());
		if (sm == NULL)
		{
			ERROR_MSG(fmt::format("Baseapp::onCreateEntityRemotelyCallback: can't found entityType:{}.\n",
				entityType.c_str()));

			Py_DECREF(pyargs);
			return;
		}

		// 如果entity属于另一个baseapp创建则设置它的entitycall
		PyObject* mb = static_cast<EntityCall*>(new EntityCall(sm, NULL, componentID, eid, ENTITYCALL_TYPE_BASE));
		PyTuple_SET_ITEM(pyargs, 0, mb);

		if (pyCallback != NULL)
		{
			PyObject* pyRet = PyObject_CallObject(pyCallback.get(), pyargs);
			if (pyRet == NULL)
			{
				SCRIPT_ERROR_CHECK();
			}
			else
			{
				Py_DECREF(pyRet);
			}
		}
		else
		{
			ERROR_MSG(fmt::format("Baseapp::onCreateEntityRemotelyCallback: not found callback:{}.\n",
				callbackID));
		}

		//Py_DECREF(mb);
	}
	else
	{
		Entity* pEntity = pEntities_->find(eid);
		if (pEntity == NULL)
		{
			ERROR_MSG(fmt::format("Baseapp::onCreateEntityRemotelyCallback: can't found entity:{}.\n", eid));
			Py_DECREF(pyargs);
			return;
		}

		Py_INCREF(pEntity);
		PyTuple_SET_ITEM(pyargs, 0, pEntity);

		SCOPED_PROFILE(SCRIPTCALL_PROFILE);

		if (pyCallback != NULL)
		{
			PyObject* pyRet = PyObject_CallObject(pyCallback.get(), pyargs);
			if (pyRet == NULL)
			{
				SCRIPT_ERROR_CHECK();
			}
			else
			{
				Py_DECREF(pyRet);
			}
		}
		else
		{
			ERROR_MSG(fmt::format("Baseapp::onCreateEntityRemotelyCallback: not found callback:{}.\n",
				callbackID));
		}
	}

	SCRIPT_ERROR_CHECK();
	Py_DECREF(pyargs);
}

//-------------------------------------------------------------------------------------
void Baseapp::createCellEntity(EntityCallAbstract* createToCellEntityCall, Entity* pEntity)
{
	if(pEntity->cellEntityCall())
	{
		ERROR_MSG(fmt::format("Baseapp::createCellEntity: {} {} has a cell!\n",
			pEntity->scriptName(), pEntity->id()));

		return;
	}

	if(createToCellEntityCall->type() == ENTITYCALL_TYPE_CELL_VIA_BASE)
	{
		Entity* pSpaceEntity = pEntities_->find(createToCellEntityCall->id());
		if(pSpaceEntity != NULL && pSpaceEntity->cellEntityCall() != NULL &&
			pSpaceEntity->cellEntityCall()->getChannel() != NULL)
		{
			createToCellEntityCall = pSpaceEntity->cellEntityCall();
		}
		else
		{
			forwardCreateCellEntityToOtherBaseapp(createToCellEntityCall, pEntity);
			return;
		}
	}

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	(*pBundle).newMessage(CellappInterface::onCreateCellEntityFromBaseapp);

	ENTITY_ID id = pEntity->id();
	std::string entityType = pEntity->ob_type->tp_name;

	EntityCall* clientEntityCall = pEntity->clientEntityCall();
	bool hasClient = (clientEntityCall != NULL);
	
	(*pBundle) << createToCellEntityCall->id();				// 在这个entitycall所在的cellspace上创建
	(*pBundle) << entityType;
	(*pBundle) << id;
	(*pBundle) << componentID_;
	(*pBundle) << hasClient;
	(*pBundle) << pEntity->inRestore();
	if (pEntity->inRestore() && g_serverConfig.getCellAppMgr().cellappmgr_space_partitioning_enabled)
		(*pBundle) << pEntity->recoveryRoutingEpoch();

	MemoryStream* s = MemoryStream::createPoolObject(OBJECTPOOL_POINT);

	try
	{
		pEntity->addCellDataToStream(CELLAPP_TYPE, ED_FLAG_ALL, s);
	}
	catch (MemoryStreamWriteOverflow & err)
	{
		ERROR_MSG(fmt::format("{}::createCellEntity({}): {}\n",
			pEntity->scriptName(), pEntity->id(), err.what()));

		MemoryStream::reclaimPoolObject(s);
		Network::Bundle::reclaimPoolObject(pBundle);
		return;
	}

	(*pBundle).append(*s);
	MemoryStream::reclaimPoolObject(s);
	
	if(createToCellEntityCall->getChannel() == NULL)
	{
		ERROR_MSG(fmt::format("Baseapp::createCellEntity: not found cellapp(createToCellEntityCall:"
			"componentID={}, entityID={}), create error!\n",
			createToCellEntityCall->componentID(), createToCellEntityCall->id()));

		pEntity->onCreateCellFailure();
		Network::Bundle::reclaimPoolObject(pBundle);
		return;
	}

	createToCellEntityCall->getChannel()->send(pBundle);
}

//-------------------------------------------------------------------------------------
void Baseapp::forwardCreateCellEntityToOtherBaseapp(EntityCallAbstract* createToCellEntityCall, Entity* pEntity)
{
	Network::Channel* pTargetChannel = createToCellEntityCall->getChannel();
	Components::ComponentInfos* pTargetInfo =
		Components::getSingleton().findComponent(BASEAPP_TYPE, createToCellEntityCall->componentID());

	// CELL_VIA_BASE 只能指向已注册 BaseApp 的权威内部 Channel，避免把高权限转发发往伪造连接。
	// CELL_VIA_BASE must resolve to the authoritative internal Channel of a registered BaseApp.
	if(pTargetInfo == NULL || pTargetChannel == NULL || pTargetInfo->pChannel != pTargetChannel ||
		pTargetChannel->isExternal())
	{
		ERROR_MSG(fmt::format("Baseapp::forwardCreateCellEntityToOtherBaseapp: invalid target "
			"BaseApp(componentID={}, entityID={}), create failed.\n",
			createToCellEntityCall->componentID(), createToCellEntityCall->id()));
		pEntity->onCreateCellFailure();
		return;
	}

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	pBundle->newMessage(BaseappInterface::onForwardCreateCellEntity);

	(*pBundle) << createToCellEntityCall->id();
	(*pBundle) << pEntity->ob_type->tp_name;
	(*pBundle) << pEntity->id();
	(*pBundle) << componentID_;
	(*pBundle) << (pEntity->clientEntityCall() != NULL);
	(*pBundle) << pEntity->inRestore();
	if (pEntity->inRestore() && g_serverConfig.getCellAppMgr().cellappmgr_space_partitioning_enabled)
		(*pBundle) << pEntity->recoveryRoutingEpoch();

	MemoryStream* pCellData = MemoryStream::createPoolObject(OBJECTPOOL_POINT);
	try
	{
		pEntity->addCellDataToStream(CELLAPP_TYPE, ED_FLAG_ALL, pCellData);
	}
	catch (MemoryStreamWriteOverflow& err)
	{
		ERROR_MSG(fmt::format("{}::forwardCreateCellEntityToOtherBaseapp({}): {}\n",
			pEntity->scriptName(), pEntity->id(), err.what()));
		MemoryStream::reclaimPoolObject(pCellData);
		Network::Bundle::reclaimPoolObject(pBundle);
		pEntity->onCreateCellFailure();
		return;
	}

	pBundle->append(*pCellData);
	MemoryStream::reclaimPoolObject(pCellData);
	pTargetChannel->send(pBundle);
}

//-------------------------------------------------------------------------------------
void Baseapp::onForwardCreateCellEntity(Network::Channel* pChannel, MemoryStream& s)
{
	if(pChannel->isExternal())
		return;

	ENTITY_ID spaceEntityID = 0;
	std::string entityType;
	ENTITY_ID newEntityID = 0;
	COMPONENT_ID sourceComponentID = 0;
	bool hasClient = false;
	bool inRestore = false;
	s >> spaceEntityID >> entityType >> newEntityID >> sourceComponentID >> hasClient >> inRestore;

	Components::ComponentInfos* pSourceInfo =
		Components::getSingleton().findComponent(BASEAPP_TYPE, sourceComponentID);
	if(pSourceInfo == NULL || pSourceInfo->pChannel != pChannel)
	{
		WARNING_MSG(fmt::format("Baseapp::onForwardCreateCellEntity: reject unauthoritative "
			"source componentID={}, addr={}.\n", sourceComponentID, pChannel->c_str()));
		return;
	}

	Entity* pSpaceEntity = pEntities_->find(spaceEntityID);
	EntityCallAbstract* pCellCall = pSpaceEntity != NULL ? pSpaceEntity->cellEntityCall() : NULL;
	if(pCellCall == NULL || pCellCall->getChannel() == NULL)
	{
		ERROR_MSG(fmt::format("Baseapp::onForwardCreateCellEntity: target Space entity({}) "
			"or its cell is unavailable.\n", spaceEntityID));

		Network::Bundle* pFailureBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
		pFailureBundle->newMessage(BaseappInterface::onCreateCellFailure);
		BaseappInterface::onCreateCellFailureArgs1::staticAddToBundle(*pFailureBundle, newEntityID);
		pChannel->send(pFailureBundle);
		return;
	}

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	pBundle->newMessage(CellappInterface::onCreateCellEntityFromBaseapp);
	(*pBundle) << pCellCall->id() << entityType << newEntityID << sourceComponentID
		<< hasClient << inRestore;
	pBundle->append(s);
	pCellCall->getChannel()->send(pBundle);
}

//-------------------------------------------------------------------------------------
void Baseapp::onCreateCellFailure(Network::Channel* pChannel, ENTITY_ID entityID)
{
	if(pChannel->isExternal())
		return;

	Entity* pEntity = pEntities_->find(entityID);

	// 可能客户端在期间掉线了
	if(pEntity == NULL)
	{
		ERROR_MSG(fmt::format("Baseapp::onCreateCellFailure: not found entity({})!\n", entityID));
		return;
	}

	pEntity->onCreateCellFailure();
}

//-------------------------------------------------------------------------------------
void Baseapp::reqSetFlags(Network::Channel* pChannel, MemoryStream& s)
{
	if(pChannel->isExternal())
		return;

	uint32 flags = APP_FLAGS_NONE;
	s >> flags;
	if (!validateManagementAdminToken(pChannel, s, "reqSetFlags"))
	{
		Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
		(*pBundle) << false;
		pChannel->send(pBundle);
		return;
	}

	const uint32 allowedFlags = APP_FLAGS_NOT_PARTCIPATING_LOAD_BALANCING;
	bool success = (flags & ~allowedFlags) == 0;
	if(success)
		this->flags(flags);
	else
		WARNING_MSG(fmt::format("Baseapp::reqSetFlags: reject unsupported flags=0x{:08x}.\n", flags));

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	(*pBundle) << success;
	pChannel->send(pBundle);
}

//-------------------------------------------------------------------------------------
void Baseapp::onEntityGetCell(Network::Channel* channel, MemoryStream& stream)
{
	BoundedStreamReader reader(stream);
	ENTITY_ID id = 0;
	COMPONENT_ID componentID = 0;
	SPACE_ID space = 0;
	CellRecovery::CreationBackupStamp creation;
	const bool partitioning = g_serverConfig.getCellAppMgr().cellappmgr_space_partitioning_enabled;
	if (!Components::getSingleton().isExpectedComponentChannel(CELLAPP_TYPE, channel) ||
		!reader.read(id) || id <= 0 || !reader.read(componentID) || componentID != channel->componentID() ||
		!reader.read(space) || !space || (partitioning ? !creation.read(reader) : !reader.empty()))
	{
		stream.done();
		return;
	}

	SmartPointer<Entity> entity(findEntity(id));
	if (creation.refresh)
	{
		stream.read_skip(stream.length() - reader.remaining());
		if (entity)
			entity->refreshInitialCellBackup(*channel, space, creation.sequence, stream);
		stream.done();
		return;
	}
	if (entity && (entity->cellEntityCall() || !entity->pScriptModule()->hasCell()))
	{
		stream.done();
		return;
	}

	stream.read_skip(stream.length() - reader.remaining());
	const bool accepted = entity && (!partitioning || entity->acceptInitialCellBackup(*channel, space, creation.sequence, stream));
	stream.done();
	if (!accepted)
	{
		auto* bundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
		bundle->newMessage(CellappInterface::onDestroyCellEntityFromBaseapp);
		(*bundle) << id;
		channel->send(bundle);
		WARNING_MSG(fmt::format("Baseapp::onEntityGetCell: rejected creation, entity={}, cellapp={}, space={}.\n",
			id, componentID, space));
		if (entity && !entity->isDestroyed() && !entity->cellEntityCall())
			entity->onCreateCellFailure();
		return;
	}

	entity->spaceID(space);

	// 如果是有客户端的entity则需要告知客户端， 自身entity已经进入世界了。
	if (entity->clientEntityCall())
		onClientEntityEnterWorld(static_cast<Proxy*>(entity.get()), componentID);

	if (!entity->isDestroyed())
		entity->onGetCell(channel, componentID);
	if (!entity->isDestroyed() && volatileBackpressuredProxies_.count(id))
		notifyCellVolatileUpdates(static_cast<Proxy*>(entity.get()), false);
}

//-------------------------------------------------------------------------------------
void Baseapp::onClientEntityEnterWorld(Proxy* pEntity, COMPONENT_ID componentID)
{
	Py_INCREF(pEntity);
	pEntity->initClientCellPropertys();
	pEntity->onClientGetCell(NULL, componentID);
	Py_DECREF(pEntity);
}

//-------------------------------------------------------------------------------------
bool Baseapp::createClientProxies(Proxy* pEntity, Network::Channel* pChannel, bool reload,
	ENTITY_ID expectedPreviousProxyID)
{
	if (pEntity == NULL || pEntity->clientEntityCall() == NULL || pChannel == NULL)
	{
		ERROR_MSG("Baseapp::createClientProxies: invalid Proxy, Client EntityCall, or Channel.\n");
		return false;
	}

	// 首次登录时 Channel 尚未绑定 proxyID；giveClientTo 则只允许从调用方证明的旧 owner 原子换绑。
	// Bootstrap an unbound login Channel, or atomically transfer only from the caller-proven previous owner.
	const ENTITY_ID boundProxyID = pChannel->proxyID();
	const bool validOwner = boundProxyID == 0 || boundProxyID == pEntity->id() ||
		(expectedPreviousProxyID > 0 && boundProxyID == expectedPreviousProxyID);
	const bool external = pChannel->isExternal();
	const bool destroyed = pChannel->isDestroyed();
	const uint32 condemnFlags = pChannel->condemn();
	const bool addressMatched = pChannel->addr() == pEntity->clientEntityCall()->addr();
	if (!external || destroyed || condemnFlags > 0 || !addressMatched || !validOwner)
	{
		ERROR_MSG(fmt::format(
			"Baseapp::createClientProxies: rejected channel binding, entityID={}, channel={}, protocol={}, "
			"epoch={}, external={}, destroyed={}, condemn={}, addressMatched={}, boundProxyID={}, expectedPreviousProxyID={}.\n",
			pEntity->id(), pChannel->c_str(), static_cast<int>(pChannel->protocoltype()),
			pChannel->sessionEpoch(), external, destroyed, condemnFlags, addressMatched,
			boundProxyID, expectedPreviousProxyID));
		return false;
	}

	Py_INCREF(pEntity);
	
	// 将通道代理的关系与该entity绑定， 在后面通信中可提供身份合法性识别
	pChannel->proxyID(pEntity->id());
	pEntity->addr(pChannel->addr());

	// 重新生成一个ID
	if(reload)
		pEntity->rndUUID(genUUID64());
	
	// 一些数据必须在实体创建后立即访问
	pEntity->initClientBasePropertys();

	// 让客户端知道已经创建了proxices, 并初始化一部分属性
	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	(*pBundle).newMessage(ClientInterface::onCreatedProxies);
	(*pBundle) << pEntity->rndUUID();
	(*pBundle) << pEntity->id();
	(*pBundle) << pEntity->ob_type->tp_name;
	//pEntity->clientEntityCall()->sendCall((*pBundle));
	pEntity->sendToClient(ClientInterface::onCreatedProxies, pBundle);

	// 本应该由客户端告知已经创建好entity后调用这个接口。
	//if(!reload)
	pEntity->onClientEnabled();
	Py_DECREF(pEntity);
	return true;
}

//-------------------------------------------------------------------------------------
PyObject* Baseapp::__py_executeRawDatabaseCommand(PyObject* self, PyObject* args)
{
	int argCount = (int)PyTuple_Size(args);
	PyObject* pycallback = NULL;
	PyObject* pyDBInterfaceName = NULL;
	int ret = 0;
	ENTITY_ID eid = -1;

	char* data = NULL;
	Py_ssize_t size;
	
	if (argCount == 4)
		ret = PyArg_ParseTuple(args, "s#|O|i|O", &data, &size, &pycallback, &eid, &pyDBInterfaceName);
	else if(argCount == 3)
		ret = PyArg_ParseTuple(args, "s#|O|i", &data, &size, &pycallback, &eid);
	else if(argCount == 2)
		ret = PyArg_ParseTuple(args, "s#|O", &data, &size, &pycallback);
	else if(argCount == 1)
		ret = PyArg_ParseTuple(args, "s#", &data, &size);

	if(!ret)
	{
		PyErr_Format(PyExc_TypeError, "KBEngine::executeRawDatabaseCommand: args error!");
		PyErr_PrintEx(0);
		S_Return;
	}
	
	std::string dbInterfaceName = "default";
	if (pyDBInterfaceName)
	{
		dbInterfaceName = PyUnicode_AsUTF8AndSize(pyDBInterfaceName, NULL);
		
		if (!g_kbeSrvConfig.dbInterface(dbInterfaceName))
		{
			PyErr_Format(PyExc_TypeError, "KBEngine::executeRawDatabaseCommand: args4, incorrect dbInterfaceName(%s)!", 
				dbInterfaceName.c_str());
			
			PyErr_PrintEx(0);
			S_Return;
		}
	}

	Baseapp::getSingleton().executeRawDatabaseCommand(data, (uint32)size, pycallback, eid, dbInterfaceName);
	S_Return;
}

//-------------------------------------------------------------------------------------
void Baseapp::executeRawDatabaseCommand(const char* datas, uint32 size, PyObject* pycallback, ENTITY_ID eid, const std::string& dbInterfaceName)
{
	if(datas == NULL)
	{
		ERROR_MSG("KBEngine::executeRawDatabaseCommand: execute error!\n");
		return;
	}

	Components::ComponentInfos* dbmgrinfos = Components::getSingleton().getDbmgr();
	if(dbmgrinfos == NULL || dbmgrinfos->pChannel == NULL || dbmgrinfos->cid == 0)
	{
		ERROR_MSG("KBEngine::executeRawDatabaseCommand: not found dbmgr!\n");
		return;
	}

	int dbInterfaceIndex = g_kbeSrvConfig.dbInterfaceName2dbInterfaceIndex(dbInterfaceName);
	if (dbInterfaceIndex < 0)
	{
		ERROR_MSG(fmt::format("KBEngine::executeRawDatabaseCommand: not found dbInterface({})!\n",
			dbInterfaceName));

		return;
	}

	//INFO_MSG(fmt::format("KBEngine::executeRawDatabaseCommand{}:{}.\n", 
	//	(eid > 0 ? (fmt::format("(entityID={})", eid)) : ""), datas));

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	(*pBundle).newMessage(DbmgrInterface::executeRawDatabaseCommand);
	(*pBundle) << eid;
	(*pBundle) << (uint16)dbInterfaceIndex;
	(*pBundle) << componentID_ << componentType_;

	CALLBACK_ID callbackID = 0;

	if(pycallback && PyCallable_Check(pycallback))
		callbackID = callbackMgr().save(pycallback,
			CallbackSourceContext::component(DBMGR_TYPE, dbmgrinfos->cid,
				dbmgrinfos->pChannel->sessionEpoch()));

	(*pBundle) << callbackID;
	(*pBundle) << size;
	(*pBundle).append(datas, size);
	dbmgrinfos->pChannel->send(pBundle);
}

//-------------------------------------------------------------------------------------
void Baseapp::onExecuteRawDatabaseCommandCB(Network::Channel* pChannel, KBEngine::MemoryStream& s)
{
	if (!Components::getSingleton().isExpectedComponentChannel(DBMGR_TYPE, pChannel))
	{
		WARNING_MSG(fmt::format("Baseapp::onExecuteRawDatabaseCommandCB: rejected non-DBMgr source, addr={}.\n",
			pChannel->c_str()));
		s.done();
		return;
	}
	Components::ComponentInfos* callbackSourceInfos =
		Components::getSingleton().findComponent(pChannel);
	const CallbackSourceContext callbackSource = CallbackSourceContext::component(
		DBMGR_TYPE, callbackSourceInfos != NULL ? callbackSourceInfos->cid : 0,
		pChannel != NULL ? pChannel->sessionEpoch() : 0);
	
	std::string err;
	CALLBACK_ID callbackID = 0;
	uint32 nrows = 0;
	uint32 nfields = 0;
	uint64 affectedRows = 0;
	uint64 lastInsertID = 0;

	PyObject* pResultSet = NULL;
	PyObject* pAffectedRows = NULL;
	PyObject* pLastInsertID = NULL;
	PyObject* pErrorMsg = NULL;

	s >> callbackID;
	s >> err;

	if(err.size() <= 0)
	{
		s >> nfields;

		pErrorMsg = Py_None;
		Py_INCREF(pErrorMsg);

		if(nfields > 0)
		{
			pAffectedRows = Py_None;
			Py_INCREF(pAffectedRows);

			pLastInsertID = Py_None;
			Py_INCREF(pLastInsertID);

			s >> nrows;

			pResultSet = PyList_New(nrows);
			for (uint32 i = 0; i < nrows; ++i)
			{
				PyObject* pRow = PyList_New(nfields);
				for(uint32 j = 0; j < nfields; ++j)
				{
					std::string cell;
					s.readBlob(cell);

					PyObject* pCell = NULL;
						
					if(cell == "KBE_QUERY_DB_NULL")
					{
						Py_INCREF(Py_None);
						pCell = Py_None;
					}
					else
					{
						pCell = PyBytes_FromStringAndSize(cell.data(), cell.length());
					}

					PyList_SET_ITEM(pRow, j, pCell);
				}

				PyList_SET_ITEM(pResultSet, i, pRow);
			}
		}
		else
		{
			pResultSet = Py_None;
			Py_INCREF(pResultSet);

			pErrorMsg = Py_None;
			Py_INCREF(pErrorMsg);

			s >> affectedRows;

			pAffectedRows = PyLong_FromUnsignedLongLong(affectedRows);

			s >> lastInsertID;
			pLastInsertID = PyLong_FromUnsignedLongLong(lastInsertID);
		}
	}
	else
	{
			pResultSet = Py_None;
			Py_INCREF(pResultSet);

			pErrorMsg = PyUnicode_FromString(err.c_str());

			pAffectedRows = Py_None;
			Py_INCREF(pAffectedRows);

			pLastInsertID = Py_None;
			Py_INCREF(pLastInsertID);
	}

	s.done();

	//DEBUG_MSG(fmt::format("Baseapp::onExecuteRawDatabaseCommandCB: nrows={}, nfields={}, err={}.\n", 
	//	nrows, nfields, err.c_str()));

	if(callbackID > 0)
	{
		SCOPED_PROFILE(SCRIPTCALL_PROFILE);

		PyObjectPtr pyfunc = pyCallbackMgr_.take(callbackID, callbackSource);
		if(pyfunc != NULL)
		{
			PyObject* pyResult = PyObject_CallFunction(pyfunc.get(), 
												const_cast<char*>("OOOO"), 
												pResultSet, pAffectedRows, pLastInsertID, pErrorMsg);

			if(pyResult != NULL)
				Py_DECREF(pyResult);
			else
				SCRIPT_ERROR_CHECK();
		}
		else
		{
			ERROR_MSG(fmt::format("Baseapp::onExecuteRawDatabaseCommandCB: not found callback:{}.\n",
				callbackID));
		}
	}

	Py_XDECREF(pResultSet);
	Py_XDECREF(pAffectedRows);
	Py_XDECREF(pLastInsertID);
	Py_XDECREF(pErrorMsg);
}

//-------------------------------------------------------------------------------------
PyObject* Baseapp::__py_charge(PyObject* self, PyObject* args)
{
	if(PyTuple_Size(args) != 4)
	{
		PyErr_Format(PyExc_TypeError, "KBEngine::charge: args != (ordersID, dbid, byteDatas[bytes], pycallback)!");
		PyErr_PrintEx(0);
		return NULL;
	}

	PyObject* pyDatas = NULL, *pycallback = NULL;
	char* pChargeID = NULL;
	DBID dbid = 0;

	if(!PyArg_ParseTuple(args, "s|K|O|O", &pChargeID, &dbid, &pyDatas, &pycallback))
	{
		PyErr_Format(PyExc_TypeError, "KBEngine::charge: args error!");
		PyErr_PrintEx(0);
		return NULL;
	}
	
	if (pChargeID == NULL)
	{
		PyErr_Format(PyExc_TypeError, "KBEngine::charge: ordersID not is string!");
		PyErr_PrintEx(0);
		return NULL;
	}

	const size_t chargeIDLength = strlen(pChargeID);
	if(chargeIDLength <= 0)
	{
		PyErr_Format(PyExc_TypeError, "KBEngine::charge: ordersID is NULL!");
		PyErr_PrintEx(0);
		return NULL;
	}
	if(chargeIDLength > InterfacesPayloadGuard::CHARGE_ID_MAX_LENGTH)
	{
		PyErr_Format(PyExc_ValueError, "KBEngine::charge: ordersID is too long!");
		PyErr_PrintEx(0);
		return NULL;
	}

	if(dbid == 0)
	{
		PyErr_Format(PyExc_TypeError, "KBEngine::charge: dbid is 0!");
		PyErr_PrintEx(0);
		return NULL;
	}

	if (!PyBytes_Check(pyDatas))
	{
		PyErr_Format(PyExc_TypeError, "KBEngine::charge: byteDatas != bytes!");
		PyErr_PrintEx(0);
		return NULL;
	}
	
	if(!PyCallable_Check(pycallback))
	{
		PyErr_Format(PyExc_TypeError, "KBEngine::charge: invalid pycallback!");
		PyErr_PrintEx(0);
		return NULL;
	}

	std::string datas;

	char *buffer;
	Py_ssize_t length;

	if(PyBytes_AsStringAndSize(pyDatas, &buffer, &length) < 0)
	{
		SCRIPT_ERROR_CHECK();
		return NULL;
	}
	if (length < 0 || static_cast<size_t>(length) > NETWORK_MESSAGE_MAX_SIZE)
	{
		PyErr_Format(PyExc_ValueError, "KBEngine::charge: byteDatas is too large!");
		PyErr_PrintEx(0);
		return NULL;
	}

	datas.assign(buffer, length);

	if(Baseapp::getSingleton().isShuttingdown())
	{
		PyErr_Format(PyExc_TypeError, "KBEngine::charge(%s): shuttingdown, operation not allowed! dbid=%" PRIu64, 
			pChargeID, dbid);

		PyErr_PrintEx(0);
		return NULL;
	}

	Baseapp::getSingleton().charge(pChargeID, dbid, datas, pycallback);
	S_Return;
}

//-------------------------------------------------------------------------------------
void Baseapp::charge(std::string chargeID, DBID dbid, const std::string& datas, PyObject* pycallback)
{
	Network::Channel* pChannel = Components::getSingleton().getDbmgrChannel();
	if(pChannel == NULL || pChannel->isDestroyed() || pChannel->condemn() != 0)
	{
		ERROR_MSG("Baseapp::charge: not found available dbmgr.\n");
		return;
	}

	CALLBACK_ID callbackID = callbackMgr().save(pycallback,
		CallbackSourceContext::component(DBMGR_TYPE, pChannel->componentID(),
			pChannel->sessionEpoch()),
		uint64(g_kbeSrvConfig.interfaces_orders_timeout_ + g_kbeSrvConfig.callback_timeout_));

	INFO_MSG(fmt::format("Baseapp::charge: chargeIDSize={0}, dbid={2}, pycallback={1}.\n",
		chargeID.size(),
		callbackID,
		dbid));

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);

	(*pBundle).newMessage(DbmgrInterface::charge);
	(*pBundle) << chargeID;
	(*pBundle) << dbid;
	(*pBundle).appendBlob(datas);
	(*pBundle) << callbackID;

	pChannel->send(pBundle);
}

//-------------------------------------------------------------------------------------
void Baseapp::onChargeCB(Network::Channel* pChannel, KBEngine::MemoryStream& s)
{
	if (!Components::getSingleton().isExpectedComponentChannel(DBMGR_TYPE, pChannel))
	{
		WARNING_MSG(fmt::format("Baseapp::onChargeCB: rejected non-DBMgr source, addr={}.\n",
			pChannel->c_str()));
		s.done();
		return;
	}
	Components::ComponentInfos* callbackSourceInfos =
		Components::getSingleton().findComponent(pChannel);
	const CallbackSourceContext callbackSource = CallbackSourceContext::component(
		DBMGR_TYPE, callbackSourceInfos != NULL ? callbackSourceInfos->cid : 0,
		pChannel != NULL ? pChannel->sessionEpoch() : 0);
	if (!InterfacesPayloadGuard::validateBaseappChargeCallbackStream(s))
	{
		WARNING_MSG("Baseapp::onChargeCB: rejected malformed or oversized payload.\n");
		s.done();
		return;
	}
	
	std::string chargeID;
	CALLBACK_ID callbackID;
	std::string datas;
	DBID dbid;
	SERVER_ERROR_CODE retcode;

	s >> chargeID;
	s >> dbid;
	s.readBlob(datas);
	s >> callbackID;
	s >> retcode;

	INFO_MSG(fmt::format("Baseapp::onChargeCB: chargeIDSize={0}, dbid={2}, pycallback={1}.\n",
		chargeID.size(),
		callbackID,
		dbid));

	PyObject* pyOrder = PyUnicode_FromString(chargeID.c_str());
	PyObject* pydbid = PyLong_FromUnsignedLongLong(dbid);
	PyObject* pySuccess = PyBool_FromLong((retcode == SERVER_SUCCESS));
	PyObject* pyBytes = PyBytes_FromStringAndSize(datas.data(), datas.length());

	if(callbackID > 0)
	{
		PyObjectPtr pycallback = callbackMgr().take(callbackID, callbackSource);

		if(pycallback != NULL)
		{
			SCOPED_PROFILE(SCRIPTCALL_PROFILE);
			PyObject* pyResult = PyObject_CallFunction(pycallback.get(), 
												const_cast<char*>("OOOO"), 
												pyOrder, pydbid, pySuccess, pyBytes);

			if(pyResult != NULL)
				Py_DECREF(pyResult);
			else
				SCRIPT_ERROR_CHECK();
		}
		else
		{
			ERROR_MSG(fmt::format("Baseapp::onChargeCB: not found callback:{}.\n",
				callbackID));
		}
	}
	else
	{
		SCOPED_PROFILE(SCRIPTCALL_PROFILE);
		PyObject* pyResult = PyObject_CallMethod(getEntryScript().get(), 
										const_cast<char*>("onLoseChargeCB"), 
										const_cast<char*>("OOOO"), 
										pyOrder, pydbid, pySuccess, pyBytes);

		if(pyResult != NULL)
		{
			AsyncioHelper::submitCoroutine(pyResult);
			Py_DECREF(pyResult);
		}
		else
			SCRIPT_ERROR_CHECK();
	}

	Py_DECREF(pyOrder);
	Py_DECREF(pydbid);
	Py_DECREF(pySuccess);
	Py_DECREF(pyBytes);
}

//-------------------------------------------------------------------------------------
void Baseapp::onDbmgrInitCompleted(Network::Channel* pChannel,
		GAME_TIME gametime, ENTITY_ID startID, ENTITY_ID endID,
		COMPONENT_ORDER startGlobalOrder, COMPONENT_ORDER startGroupOrder,
		const std::string& digest)
{
	if (!Components::getSingleton().isExpectedComponentChannel(DBMGR_TYPE, pChannel))
	{
		WARNING_MSG(fmt::format("Baseapp::onDbmgrInitCompleted: rejected non-DBMgr source, addr={}.\n",
			pChannel->c_str()));
		return;
	}

	EntityApp<Entity>::onDbmgrInitCompleted(pChannel, gametime, startID, endID, 
		startGlobalOrder, startGroupOrder, digest);

	// 再次同步自己的新信息(startGlobalOrder, startGroupOrder等)到machine
	Components::getSingleton().broadcastSelf();

	// 这里需要更新一下python的环境变量
	this->getScript().setenv("KBE_BOOTIDX_GLOBAL", getenv("KBE_BOOTIDX_GLOBAL"));
	this->getScript().setenv("KBE_BOOTIDX_GROUP", getenv("KBE_BOOTIDX_GROUP"));

	SCOPED_PROFILE(SCRIPTCALL_PROFILE);

	PyObject* pyResult = PyObject_CallMethod(getEntryScript().get(), 
										const_cast<char*>("onInit"), 
										const_cast<char*>("i"), 
										0);

	if(pyResult != NULL)
	{
		AsyncioHelper::submitCoroutine(pyResult);
		Py_DECREF(pyResult);
	}
	else
		SCRIPT_ERROR_CHECK();

	if (!pInitProgressHandler_)
		pInitProgressHandler_ = new InitProgressHandler(this->networkInterface());

	pInitProgressHandler_->start();
}

//-------------------------------------------------------------------------------------
void Baseapp::onBroadcastBaseAppDataChanged(Network::Channel* pChannel, KBEngine::MemoryStream& s)
{
	if (!Components::getSingleton().isExpectedComponentChannel(DBMGR_TYPE, pChannel))
	{
		WARNING_MSG(fmt::format("Baseapp::onBroadcastBaseAppDataChanged: rejected non-DBMgr source, addr={}.\n",
			pChannel->c_str()));
		s.done();
		return;
	}

	std::string key, value;
	bool isDelete;
	
	s >> isDelete;

	s.readBlob(key);

	if(!isDelete)
	{
		s.readBlob(value);
	}

	PyObject * pyKey = script::Pickler::unpickle(key);
	if(pyKey == NULL)
	{
		ERROR_MSG("Baseapp::onBroadcastBaseAppDataChanged: no has key!\n");
		return;
	}

	if(isDelete)
	{
		if(pBaseAppData_->del(pyKey))
		{
			SCOPED_PROFILE(SCRIPTCALL_PROFILE);

			// 通知脚本
			SCRIPT_OBJECT_CALL_ARGS1(getEntryScript().get(), const_cast<char*>("onBaseAppDataDel"), 
				const_cast<char*>("O"), pyKey, false);
		}
	}
	else
	{
		PyObject * pyValue = script::Pickler::unpickle(value);
		if(pyValue == NULL)
		{
			ERROR_MSG("Baseapp::onBroadcastBaseAppDataChanged: no has value!\n");
			Py_DECREF(pyKey);
			return;
		}

		if(pBaseAppData_->write(pyKey, pyValue))
		{
			SCOPED_PROFILE(SCRIPTCALL_PROFILE);

			// 通知脚本
			SCRIPT_OBJECT_CALL_ARGS2(getEntryScript().get(), const_cast<char*>("onBaseAppData"), 
				const_cast<char*>("OO"), pyKey, pyValue, false);
		}

		Py_DECREF(pyValue);
	}

	Py_DECREF(pyKey);
}

//-------------------------------------------------------------------------------------
void Baseapp::registerPendingLogin(Network::Channel* pChannel, KBEngine::MemoryStream& s)
{
	if (!Components::getSingleton().isExpectedComponentChannel(BASEAPPMGR_TYPE, pChannel))
	{
		WARNING_MSG(fmt::format("Baseapp::registerPendingLogin: rejected non-BaseAppMgr source, addr={}.\n",
			pChannel->c_str()));
		s.done();
		return;
	}

	std::string									loginName; 
	std::string									accountName;
	std::string									password;
	std::string									datas;
	ENTITY_ID									entityID;
	DBID										entityDBID;
	uint32										flags;
	uint64										deadline;
	int											clientType;
	bool										forceInternalLogin;
	bool										needCheckPassword;

	s >> loginName >> accountName >> password >> needCheckPassword >> entityID >> entityDBID >> flags >> deadline >> clientType >> forceInternalLogin;
	s.readBlob(datas);

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	(*pBundle).newMessage(BaseappmgrInterface::onPendingAccountGetBaseappAddr);

	(*pBundle) << loginName;
	(*pBundle) << accountName;
	
	if (!forceInternalLogin && strlen((const char*)&g_kbeSrvConfig.getBaseApp().externalAddress) > 0)
	{
		(*pBundle) << g_kbeSrvConfig.getBaseApp().externalAddress;
	}
	else
	{
		(*pBundle) << inet_ntoa((struct in_addr&)networkInterface().extaddr().ip);
	}

	(*pBundle) << this->networkInterface().extaddr().port;
	// 登录应答下发实际绑定端口，客户端才能在 TCP 登录后切换到同一 BaseApp 的 KCP endpoint。
	// The login reply carries the bound port so the client can switch to the same BaseApp's KCP endpoint after TCP login.
	(*pBundle) << this->networkInterface().extUdpAddr().port;
	pChannel->send(pBundle);

	PendingLoginMgr::PLInfos* ptinfos = new PendingLoginMgr::PLInfos;
	ptinfos->accountName = accountName;
	ptinfos->password = password;
	ptinfos->entityID = entityID;
	ptinfos->entityDBID = entityDBID;
	ptinfos->flags = flags;
	ptinfos->deadline = deadline;
	ptinfos->ctype = (COMPONENT_CLIENT_TYPE)clientType;
	ptinfos->datas = datas;
	ptinfos->needCheckPassword = needCheckPassword;
	pendingLoginMgr_.add(ptinfos);
}

//-------------------------------------------------------------------------------------
void Baseapp::loginBaseappFailed(Network::Channel* pChannel, std::string& accountName, 
								 SERVER_ERROR_CODE failedcode, bool relogin)
{
	if(failedcode == SERVER_ERR_NAME)
	{
		DEBUG_MSG(fmt::format("Baseapp::login: not found user[{}], login is failed!\n",
			accountName.c_str()));

		failedcode = SERVER_ERR_NAME_PASSWORD;
	}
	else if(failedcode == SERVER_ERR_PASSWORD)
	{
		DEBUG_MSG(fmt::format("Baseapp::login: user[{}] password error, login is failed!\n",
			accountName.c_str()));

		failedcode = SERVER_ERR_NAME_PASSWORD;
	}

	if(pChannel == NULL)
		return;

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);

	if(relogin)
		(*pBundle).newMessage(ClientInterface::onReloginBaseappFailed);
	else
		(*pBundle).newMessage(ClientInterface::onLoginBaseappFailed);

	ClientInterface::onLoginBaseappFailedArgs1::staticAddToBundle((*pBundle), failedcode);
	pChannel->send(pBundle);
}

//-------------------------------------------------------------------------------------
void Baseapp::loginBaseapp(Network::Channel* pChannel, 
						   std::string& accountName, 
						   std::string& password)
{
	accountName = KBEngine::strutil::kbe_trim(accountName);
	if(accountName.size() > ACCOUNT_NAME_MAX_LENGTH)
	{
		ERROR_MSG(fmt::format("Baseapp::loginBaseapp: accountName too big, size={}, limit={}.\n",
			accountName.size(), ACCOUNT_NAME_MAX_LENGTH));

		return;
	}

	if(password.size() > ACCOUNT_PASSWD_MAX_LENGTH)
	{
		ERROR_MSG(fmt::format("Baseapp::loginBaseapp: password too big, size={}, limit={}.\n",
			password.size(), ACCOUNT_PASSWD_MAX_LENGTH));

		return;
	}

	INFO_MSG(fmt::format("Baseapp::loginBaseapp: new user[{0}], channel[{1}].\n", 
		accountName, pChannel->c_str()));

	Components::ComponentInfos* dbmgrinfos = Components::getSingleton().getDbmgr();
	if(dbmgrinfos == NULL || dbmgrinfos->pChannel == NULL || dbmgrinfos->cid == 0)
	{
		loginBaseappFailed(pChannel, accountName, SERVER_ERR_SRV_NO_READY);
		return;
	}

	PendingLoginMgr::PLInfos* ptinfos = pendingLoginMgr_.find(accountName);
	if(ptinfos == NULL)
	{
		loginBaseappFailed(pChannel, accountName, SERVER_ERR_ILLEGAL_LOGIN);
		return;
	}
	else if (!ptinfos->addr.isNone() && ptinfos->addr != pChannel->addr())
	{
		loginBaseappFailed(pChannel, accountName, SERVER_ERR_ILLEGAL_LOGIN);
		return;
	}

	if(ptinfos->password != password)
	{
		loginBaseappFailed(pChannel, accountName, SERVER_ERR_PASSWORD);
		pendingLoginMgr_.removeNextTick(accountName);
		return;
	}

	if((ptinfos->flags & ACCOUNT_FLAG_LOCK) > 0)
	{
		loginBaseappFailed(pChannel, accountName, SERVER_ERR_ACCOUNT_LOCK);
		pendingLoginMgr_.removeNextTick(accountName);
		return;
	}

	if((ptinfos->flags & ACCOUNT_FLAG_NOT_ACTIVATED) > 0)
	{
		loginBaseappFailed(pChannel, accountName, SERVER_ERR_ACCOUNT_NOT_ACTIVATED);
		pendingLoginMgr_.removeNextTick(accountName);
		return;
	}

	if(ptinfos->deadline > 0 && ::time(NULL) - ptinfos->deadline <= 0)
	{
		loginBaseappFailed(pChannel, accountName, SERVER_ERR_ACCOUNT_DEADLINE);
		pendingLoginMgr_.removeNextTick(accountName);
		return;
	}

	if(idClient_.size() == 0)
	{
		ERROR_MSG("Baseapp::loginBaseapp: idClient size is 0.\n");
		loginBaseappFailed(pChannel, accountName, SERVER_ERR_SRV_NO_READY);
		pendingLoginMgr_.removeNextTick(accountName);
		return;
	}

	// 如果entityID大于0则说明此entity是存活状态登录
	if(ptinfos->entityID > 0)
	{
		INFO_MSG(fmt::format("Baseapp::loginBaseapp: user[{}] has entity({}).\n",
			accountName.c_str(), ptinfos->entityID));

		pendingLoginMgr_.removeNextTick(accountName);

		Proxy* pEntity = static_cast<Proxy*>(findEntity(ptinfos->entityID));
		if(pEntity == NULL || pEntity->isDestroyed())
		{
			loginBaseappFailed(pChannel, accountName, SERVER_ERR_BUSY);
			return;
		}

		// 防止在onLogOnAttempt中销毁了
		Py_INCREF(pEntity);

		// 通知脚本异常登录请求有脚本决定是否允许这个通道强制登录
		int32 ret = pEntity->onLogOnAttempt(pChannel->addr().ipAsString(), 
			ntohs(pChannel->addr().port), password.c_str());

		if (pEntity->isDestroyed())
		{
			Py_DECREF(pEntity);

			loginBaseappFailed(pChannel, accountName, SERVER_ERR_OP_FAILED);
			return;
		}

		switch(ret)
		{
		case LOG_ON_ACCEPT:
			if(pEntity->clientEntityCall() != NULL)
			{
				// 通告在别处登录
				Network::Channel* pOldClientChannel = pEntity->clientEntityCall()->getChannel();
				if(pOldClientChannel != NULL)
				{
					INFO_MSG(fmt::format("Baseapp::loginBaseapp: script LOG_ON_ACCEPT. oldClientChannel={}\n",
						pOldClientChannel->c_str()));
					
					kickChannel(pOldClientChannel, SERVER_ERR_ACCOUNT_LOGIN_ANOTHER);
				}
				else
				{
					INFO_MSG("Baseapp::loginBaseapp: script LOG_ON_ACCEPT.\n");
				}
				
				pEntity->clientEntityCall()->addr(pChannel->addr());
				pEntity->addr(pChannel->addr());
				pEntity->setClientType(ptinfos->ctype);
				pEntity->setLoginDatas(ptinfos->datas);
				createClientProxies(pEntity, pChannel, true);
				pEntity->onGetWitness();
			}
			else
			{
				// 创建entity的客户端entitycall
				EntityCall* entityClientEntityCall = new EntityCall(pEntity->pScriptModule(), 
					&pChannel->addr(), 0, pEntity->id(), ENTITYCALL_TYPE_CLIENT);

				pEntity->clientEntityCall(entityClientEntityCall);
				pEntity->addr(pChannel->addr());
				pEntity->setClientType(ptinfos->ctype);
				pEntity->setLoginDatas(ptinfos->datas);

				createClientProxies(pEntity, pChannel, true);
				pEntity->onGetWitness();
			}
			break;
		case LOG_ON_WAIT_FOR_DESTROY:
		default:
			INFO_MSG("Baseapp::loginBaseapp: script LOG_ON_REJECT.\n");
			loginBaseappFailed(pChannel, accountName, SERVER_ERR_ACCOUNT_IS_ONLINE);
			Py_DECREF(pEntity);
			return;
		};

		Py_DECREF(pEntity);
	}
	else
	{
		Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
		(*pBundle).newMessage(DbmgrInterface::queryAccount);

		ENTITY_ID entityID = idClient_.alloc();
		KBE_ASSERT(entityID > 0);

		// DBMgr 回调必须恢复发起查询的同一条外部 Channel，不能在 TCP/KCP 同地址命名空间中重新猜测。
		// The DBMgr callback must recover the exact external Channel that initiated the query instead of guessing across TCP/KCP namespaces sharing one address.
		ptinfos->addr = pChannel->addr();
		ptinfos->clientProtocolType = pChannel->protocoltype();
		ptinfos->clientChannelEpoch = pChannel->sessionEpoch();

		DbmgrInterface::queryAccountArgs8::staticAddToBundle((*pBundle), accountName, password, ptinfos->needCheckPassword, g_componentID,
			entityID, ptinfos->entityDBID, pChannel->addr().ip, pChannel->addr().port);

		dbmgrinfos->pChannel->send(pBundle);
	}

	// 记录客户端地址
	ptinfos->addr = pChannel->addr();
}

//-------------------------------------------------------------------------------------
void Baseapp::logoutBaseapp(Network::Channel* pChannel, uint64 key, ENTITY_ID entityID)
{
	INFO_MSG(fmt::format("Baseapp::logoutBaseapp: entityID={}.\n", entityID));

	Entity* pEntity = findEntity(entityID);
	if (pEntity == NULL || !PyObject_TypeCheck(pEntity, Proxy::getScriptType()) || pEntity->isDestroyed())
	{
		return;
	}

	Proxy* proxy = static_cast<Proxy*>(pEntity);

	if (key == 0 || proxy->rndUUID() != key)
	{
		return;
	}

	if (pChannel && !pChannel->isDestroyed())
	{
		pChannel->condemn("");
	}
}

//-------------------------------------------------------------------------------------
void Baseapp::reloginBaseapp(Network::Channel* pChannel, std::string& accountName, 
							 std::string& password, uint64 key, ENTITY_ID entityID)
{
	accountName = KBEngine::strutil::kbe_trim(accountName);
	INFO_MSG(fmt::format("Baseapp::reloginBaseapp: accountName={}, entityID={}.\n",
		accountName, entityID));

	Entity* pEntity = findEntity(entityID);
	if(pEntity == NULL)
	{
		WARNING_MSG(fmt::format("Baseapp::reloginBaseapp: rejected accountName={}, entityID={} because the entity does not exist.\n",
			accountName, entityID));
		loginBaseappFailed(pChannel, accountName, SERVER_ERR_ILLEGAL_LOGIN, true);
		return;
	}

	if(!PyObject_TypeCheck(pEntity, Proxy::getScriptType()))
	{
		WARNING_MSG(fmt::format("Baseapp::reloginBaseapp: rejected accountName={}, entityID={} because the entity is not a Proxy.\n",
			accountName, entityID));
		loginBaseappFailed(pChannel, accountName, SERVER_ERR_ILLEGAL_LOGIN, true);
		return;
	}

	if(pEntity->isDestroyed())
	{
		WARNING_MSG(fmt::format("Baseapp::reloginBaseapp: rejected accountName={}, entityID={} because the Proxy is being destroyed.\n",
			accountName, entityID));
		loginBaseappFailed(pChannel, accountName, SERVER_ERR_ILLEGAL_LOGIN, true);
		return;
	}
	
	Proxy* proxy = static_cast<Proxy*>(pEntity);
	
	if(key == 0 || proxy->rndUUID() != key)
	{
		WARNING_MSG(fmt::format("Baseapp::reloginBaseapp: rejected accountName={}, entityID={} because the relogin key is invalid.\n",
			accountName, entityID));
		loginBaseappFailed(pChannel, accountName, SERVER_ERR_ILLEGAL_LOGIN, true);
		return;
	}

	EntityCall* entityClientEntityCall = proxy->clientEntityCall();
	if(entityClientEntityCall != NULL)
	{
		Network::Channel* pMBChannel = entityClientEntityCall->getChannel();

		WARNING_MSG(fmt::format("Baseapp::reloginBaseapp: accountName={}, "
			"entityID={}, ClientEntityCall({}) is exist, will be kicked out!\n",
			accountName, entityID,
			(pMBChannel ? pMBChannel->c_str() : "unknown")));
		
		if(pMBChannel)
		{
			pMBChannel->proxyID(0);
			pMBChannel->condemn("", true);
			Py_INCREF(entityClientEntityCall);
			// 不再调用onClientDeath，可能脚本会在此时立即销毁了实体导致后面无法继续流程
			//proxy->onClientDeath();
			proxy->clientEntityCall(entityClientEntityCall);
		}

		entityClientEntityCall->addr(pChannel->addr());
	}
	else
	{
		// 创建entity的客户端entitycall
		entityClientEntityCall = new EntityCall(proxy->pScriptModule(), 
			&pChannel->addr(), 0, proxy->id(), ENTITYCALL_TYPE_CLIENT);

		proxy->clientEntityCall(entityClientEntityCall);
	}

	// 将通道代理的关系与该entity绑定， 在后面通信中可提供身份合法性识别
	proxy->addr(pChannel->addr());
	pChannel->proxyID(proxy->id());
	proxy->rndUUID(KBEngine::genUUID64());

	// 客户端重连也需要将完整的数据重发给客户端， 相当于登录之后获得的数据。
	// 因为断线期间不能确保包括场景等数据已发生变化
	// 客户端需要重建所有数据
	Py_INCREF(proxy);
	createClientProxies(proxy, pChannel, true);
	proxy->onGetWitness();
	Py_DECREF(proxy);
	// proxy->onClientEnabled();

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	(*pBundle).newMessage(ClientInterface::onReloginBaseappSuccessfully);
	(*pBundle) << proxy->rndUUID();
	pChannel->send(pBundle);
}

//-------------------------------------------------------------------------------------
void Baseapp::kickChannel(Network::Channel* pChannel, SERVER_ERROR_CODE failedcode)
{
	if(pChannel == NULL)
		return;

	INFO_MSG(fmt::format("Baseapp::kickChannel: pChannel={}, failedcode={}, proxyID={}.\n",
		pChannel->c_str(), failedcode, pChannel->proxyID()));

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	(*pBundle).newMessage(ClientInterface::onKicked);
	ClientInterface::onKickedArgs1::staticAddToBundle((*pBundle), failedcode);
	pChannel->send(pBundle);

	pChannel->proxyID(0);
	pChannel->condemn("", true);
}

//-------------------------------------------------------------------------------------
void Baseapp::onQueryAccountCBFromDbmgr(Network::Channel* pChannel, KBEngine::MemoryStream& s)
{
	if (!Components::getSingleton().isExpectedComponentChannel(DBMGR_TYPE, pChannel))
	{
		WARNING_MSG(fmt::format("Baseapp::onQueryAccountCBFromDbmgr: rejected non-DBMgr source, addr={}.\n",
			pChannel->c_str()));
		s.done();
		return;
	}

	std::string accountName;
	std::string password;
	bool success = false;
	DBID dbid;
	ENTITY_ID entityID;
	uint32 flags;
	uint64 deadline;
	uint16 dbInterfaceIndex;

	s >> dbInterfaceIndex >> accountName >> password >> dbid >> success >> entityID >> flags >> deadline;
	if (entityID <= 0)
	{
		ERROR_MSG(fmt::format("Baseapp::onQueryAccountCBFromDbmgr: invalid entityID={} for account={}.\n",
			entityID, accountName));
		s.done();
		return;
	}

	PendingLoginMgr::PLInfos* ptinfos = pendingLoginMgr_.remove(accountName);
	if(ptinfos == NULL)
	{
		ERROR_MSG(fmt::format("Baseapp::onQueryAccountCBFromDbmgr: PendingLoginMgr not found({})\n",
			accountName.c_str()));

		s.done();
		return;
	}

	Network::Channel* pClientChannel = this->networkInterface().findChannel(
		ptinfos->addr, ptinfos->clientProtocolType);
	if (pClientChannel != NULL && (!pClientChannel->isExternal() ||
		pClientChannel->sessionEpoch() != ptinfos->clientChannelEpoch))
	{
		WARNING_MSG(fmt::format(
			"Baseapp::onQueryAccountCBFromDbmgr: pending client Channel identity changed, account={}, "
			"addr={}, protocol={}, expectedEpoch={}, actualEpoch={}, external={}.\n",
			accountName, ptinfos->addr.c_str(), static_cast<int>(ptinfos->clientProtocolType),
			ptinfos->clientChannelEpoch, pClientChannel->sessionEpoch(), pClientChannel->isExternal()));
		pClientChannel = NULL;
	}

	if (!success)
	{
		std::string error;
		s >> error;
		ERROR_MSG(fmt::format("Baseapp::onQueryAccountCBFromDbmgr: query {} is failed! error({})\n",
			accountName.c_str(), error));

		s.done();
		loginBaseappFailed(pClientChannel, accountName, SERVER_ERR_SRV_NO_READY);
		return;
	}

	std::string bindatas;
	s.readBlob(bindatas);

	Proxy* pEntity = static_cast<Proxy*>(createEntity(g_serverConfig.getDBMgr().dbAccountEntityScriptType,
		NULL, false, entityID));

	if(!pEntity)
	{
		ERROR_MSG(fmt::format("Baseapp::onQueryAccountCBFromDbmgr: create {} is failed! error(baseEntity == NULL)\n",
			accountName.c_str()));
		
		s.done();
		
		loginBaseappFailed(pClientChannel, accountName, SERVER_ERR_SRV_NO_READY);
		return;
	}

	KBE_ASSERT(pEntity != NULL);
	pEntity->hasDB(true);
	pEntity->dbid(dbInterfaceIndex, dbid);
	pEntity->setClientType(ptinfos->ctype);
	pEntity->setLoginDatas(ptinfos->datas);
	pEntity->setCreateDatas(bindatas);

	EntityDef::context().currEntityID = entityID;
	EntityDef::context().currComponentType = BASEAPP_TYPE;
	PyObject* pyDict = createDictDataFromPersistentStream(s, g_serverConfig.getDBMgr().dbAccountEntityScriptType);

	PyObject* py__ACCOUNT_NAME__ = PyUnicode_FromString(accountName.c_str());
	PyDict_SetItemString(pyDict, "__ACCOUNT_NAME__", py__ACCOUNT_NAME__);
	Py_DECREF(py__ACCOUNT_NAME__);

	PyObject* py__ACCOUNT_PASSWD__ = PyUnicode_FromString(KBE_MD5::getDigest(password.data(), (int)password.length()).c_str());
	PyDict_SetItemString(pyDict, "__ACCOUNT_PASSWORD__", py__ACCOUNT_PASSWD__);
	Py_DECREF(py__ACCOUNT_PASSWD__);

	Py_INCREF(pEntity);
	pEntity->initializeEntity(pyDict);
	Py_DECREF(pyDict);

	KBE_SHA1 sha;
	uint32 digest[5];
	sha.Input(s.data(), s.length());
	sha.Result(digest);
	pEntity->setDirty((uint32*)&digest[0]);

	if(pClientChannel != NULL)
	{
		// 创建entity的客户端entitycall
		EntityCall* entityClientEntityCall = new EntityCall(pEntity->pScriptModule(), 
			&pClientChannel->addr(), 0, pEntity->id(), ENTITYCALL_TYPE_CLIENT);

		pEntity->clientEntityCall(entityClientEntityCall);
		pEntity->addr(pClientChannel->addr());

		createClientProxies(pEntity, pClientChannel);
		
		/*
		Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
		(*pBundle).newMessage(DbmgrInterface::onAccountOnline);

		DbmgrInterface::onAccountOnlineArgs3::staticAddToBundle((*pBundle), accountName, 
			componentID_, pEntity->id());

		pChannel->send(pBundle);
		*/
	}

	INFO_MSG(fmt::format("Baseapp::onQueryAccountCBFromDbmgr: user={}, entityID={}, flags={}, deadline={}.\n",
		accountName, pEntity->id(), flags, deadline));

	SAFE_RELEASE(ptinfos);

	if (!pClientChannel)
	{
		pEntity->onClientDeath();
	}

	Py_DECREF(pEntity);
}

//-------------------------------------------------------------------------------------
void Baseapp::forwardMessageToClientFromCellapp(Network::Channel* pChannel, 
												KBEngine::MemoryStream& s)
{
	AUTO_SCOPED_PROFILE("forwardMessageToClientFromCellapp");
	
	if(pChannel->isExternal())
		return;
	
	ENTITY_ID eid;
	s >> eid;

	Entity* pEntity = pEntities_->find(eid);
	if(pEntity == NULL)
	{
		if(s.length() > 0)
		{
			if(Network::g_trace_packet > 0 && s.length() >= sizeof(Network::MessageID))
			{
				Network::MessageID fmsgid = 0;
				s >> fmsgid;

				Network::MessageHandler* pMessageHandler = ClientInterface::messageHandlers.find(fmsgid);
				bool isprint = true;

				if(pMessageHandler)
				{
					std::vector<std::string>::iterator iter = std::find(Network::g_trace_packet_disables.begin(),
															Network::g_trace_packet_disables.end(),
																pMessageHandler->name);	

					if(iter != Network::g_trace_packet_disables.end())
					{
						isprint = false;
					}
				}

				if(isprint)
				{
					WARNING_MSG(fmt::format("Baseapp::forwardMessageToClientFromCellapp: entityID {} not found, {}(msgid={}).\n", 
						eid, (pMessageHandler == NULL ? "unknown" : pMessageHandler->name), fmsgid));
				}
				else
				{
					WARNING_MSG(fmt::format("Baseapp::forwardMessageToClientFromCellapp: entityID {} not found.\n", eid));
				}
			}
			else
			{
				// ERROR_MSG(fmt::format("Baseapp::forwardMessageToClientFromCellapp: entityID {} not found.\n", eid));
			}
		}

		s.done();
		return;
	}

	EntityCallAbstract* entitycall = static_cast<EntityCallAbstract*>(pEntity->clientEntityCall());
	if(entitycall == NULL)
	{
		if(s.length() > 0)
		{
			if(Network::g_trace_packet > 0 && s.length() >= sizeof(Network::MessageID))
			{
				Network::MessageID fmsgid = 0;
				s >> fmsgid;

				Network::MessageHandler* pMessageHandler = ClientInterface::messageHandlers.find(fmsgid);
				bool isprint = true;

				if(pMessageHandler)
				{
					std::vector<std::string>::iterator iter = std::find(Network::g_trace_packet_disables.begin(),
															Network::g_trace_packet_disables.end(),
																pMessageHandler->name);

					if(iter != Network::g_trace_packet_disables.end())
					{
						isprint = false;
					}
				}

				if(isprint)
				{
					ERROR_MSG(fmt::format("Baseapp::forwardMessageToClientFromCellapp: "
						"error(not found clientEntityCall)! entityID({}), {}(msgid={}).\n", 
						eid,(pMessageHandler == NULL ? "unknown" : pMessageHandler->name), fmsgid));
				}
				else
				{
					ERROR_MSG(fmt::format("Baseapp::forwardMessageToClientFromCellapp: "
						"error(not found clientEntityCall)! entityID({}).\n",
						eid));
				}
			}
			else
			{
				/*
				ERROR_MSG(fmt::format("Baseapp::forwardMessageToClientFromCellapp: "
					"error(not found clientEntityCall)! entityID({}).\n",
					eid));
				*/
			}
		}

		s.done();
		return;
	}
	
	if(s.length() <= 0)
		return;

	BaseMessagesForwardClientHandler* pBufferedSendToClientMessages = pEntity->pBufferedSendToClientMessages();

	Network::Channel* pClientChannel = entitycall->getChannel();
	if (pEntity->deferCellHandoffClientMessage(pChannel, pClientChannel, s))
	{
		s.done();
		return;
	}
	Proxy* pProxy = static_cast<Proxy*>(pEntity);
	const bool volatileUpdatesSuppressed =
		volatileBackpressuredProxies_.find(pProxy->id()) != volatileBackpressuredProxies_.end();
	Network::Bundle* pSendBundle = NULL;
	
	static Network::MessageHandler* pMessageHandler = NULL;

	size_t rpos = s.rpos();
	Network::MessageID fmsgid = 0;
	s >> fmsgid;

	if (!pMessageHandler || pMessageHandler->msgID != fmsgid)
		pMessageHandler = ClientInterface::messageHandlers.find(fmsgid);

	s.rpos(rpos);
		
	if (!pClientChannel || pBufferedSendToClientMessages)
		pSendBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	else
		pSendBundle = pClientChannel->createSendBundle();

	(*pSendBundle).append(s);
	pSendBundle->pCurrMsgHandler(pMessageHandler);

	if (!pBufferedSendToClientMessages)
	{
		pProxy->sendToClient(pSendBundle, true);
		// Congested clients are re-evaluated by the bounded status-tick scan. The hot
		// forwarding path only detects a new high-watermark crossing after admission.
		// 拥塞客户端由有限的状态 Tick 扫描恢复；转发热路径只在入队后检测新的高水位越界。
		if (!volatileUpdatesSuppressed)
			evaluateClientVolatileBackpressure(pProxy, pClientChannel);
	}
	else
	{
		pBufferedSendToClientMessages->pushMessages(pSendBundle);
	}

	if(Network::g_trace_packet > 0 && s.length() >= sizeof(Network::MessageID))
	{
		bool isprint = true;

		if(pMessageHandler)
		{
			std::vector<std::string>::iterator iter = std::find(Network::g_trace_packet_disables.begin(),
													Network::g_trace_packet_disables.end(),
														pMessageHandler->name);

			if(iter != Network::g_trace_packet_disables.end())
			{
				isprint = false;
			}
		}

		if(isprint)
		{
			DEBUG_MSG(fmt::format("Baseapp::forwardMessageToClientFromCellapp: {}(msgid={}).\n",
				(pMessageHandler == NULL ? "unknown" : pMessageHandler->name), fmsgid));
		}
	}

	s.done();
}

//-------------------------------------------------------------------------------------
void Baseapp::forwardMessageToCellappFromCellapp(Network::Channel* pChannel, 
												KBEngine::MemoryStream& s)
{
	if(pChannel->isExternal())
		return;
	
	ENTITY_ID eid;
	s >> eid;

	Entity* pEntity = pEntities_->find(eid);
	if(pEntity == NULL)
	{
		ERROR_MSG(fmt::format("Baseapp::forwardMessageToCellappFromCellapp: entityID {} not found.\n", eid));
		s.done();
		return;
	}

	EntityCallAbstract* entitycall = static_cast<EntityCallAbstract*>(pEntity->cellEntityCall());
	if(entitycall == NULL)
	{
		ERROR_MSG(fmt::format("Baseapp::forwardMessageToCellappFromCellapp: "
			"error(not found cellEntityCall)! entityID={}.\n", 
			eid));

		s.done();
		return;
	}
	
	if(s.length() <= 0)
		return;

	Network::Channel* pClientChannel = entitycall->getChannel();
	Network::Bundle* pSendBundle = NULL;
	
	if(!pChannel)
		pSendBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	else
		pSendBundle = pClientChannel->createSendBundle();
	
	(*pSendBundle).append(s);
	pEntity->sendToCellapp(pSendBundle);
	
	if(Network::g_trace_packet > 0 && s.length() >= sizeof(Network::MessageID))
	{
		Network::MessageID fmsgid = 0;
		s >> fmsgid;

		Network::MessageHandler* pMessageHandler = CellappInterface::messageHandlers.find(fmsgid);
		bool isprint = true;

		if(pMessageHandler)
		{
			std::vector<std::string>::iterator iter = std::find(Network::g_trace_packet_disables.begin(),
													Network::g_trace_packet_disables.end(),
														pMessageHandler->name);

			if(iter != Network::g_trace_packet_disables.end())
			{
				isprint = false;
			}
		}

		if(isprint)
		{
			DEBUG_MSG(fmt::format("Baseapp::forwardMessageToCellappFromCellapp: {}(msgid={}).\n",
				(pMessageHandler == NULL ? "unknown" : pMessageHandler->name), fmsgid));
		}
	}

	s.done();
}

//-------------------------------------------------------------------------------------
RemoteEntityMethod* Baseapp::createEntityCallCallEntityRemoteMethod(MethodDescription* pMethodDescription, EntityCall* pEntityCall)
{
	return new EntityRemoteMethod(pMethodDescription, pEntityCall);
}

//-------------------------------------------------------------------------------------
void Baseapp::onEntityCall(Network::Channel* pChannel, KBEngine::MemoryStream& s)
{
	if(pChannel->isExternal())
		return;

	ENTITY_ID eid;
	s >> eid;

	ENTITYCALL_TYPE	calltype;
	s >> calltype;

	// 在本地区尝试查找该收件人信息， 看收件人是否属于本区域
	Entity* pEntity = pEntities_->find(eid);
	if(pEntity == NULL)
	{
		WARNING_MSG(fmt::format("Baseapp::onEntityCall: entityID {} not found.\n", eid));
		s.done();
		return;
	}

	switch(calltype)
	{
		// 本组件是baseapp，那么确认邮件的目的地是这里， 那么执行最终操作
		case ENTITYCALL_TYPE_BASE:		
			pEntity->onRemoteMethodCall(pChannel, s);
			break;

		// entity.cell.base.xxx
		case ENTITYCALL_TYPE_CELL_VIA_BASE: 
			{
				EntityCallAbstract* entitycall = static_cast<EntityCallAbstract*>(pEntity->cellEntityCall());
				if(entitycall == NULL)
				{
					//WARNING_MSG(fmt::format("Baseapp::onEntityCall: not found cellEntityCall! "
					//	"entityCallType={}, entityID={}.\n", calltype, eid));

					break;
				}
				
				Network::Channel* pChannel = entitycall->getChannel();
				if (pChannel)
				{
					Network::Bundle* pBundle = pChannel->createSendBundle();
					entitycall->newCall_(*pBundle);
					pBundle->append(s);
					pChannel->send(pBundle);
				}
			}
			break;

		case ENTITYCALL_TYPE_CLIENT_VIA_BASE: // entity.base.client
			{
				EntityCallAbstract* entitycall = static_cast<EntityCallAbstract*>(pEntity->clientEntityCall());
				if(entitycall == NULL)
				{
					//WARNING_MSG(fmt::format("Baseapp::onEntityCall: not found clientEntityCall! "
					//	"entityCallType={}, entityID={}.\n", 
					//	calltype, eid));

					break;
				}
				
				Network::Channel* pChannel = entitycall->getChannel();
				if (pChannel)
				{
					Network::Bundle* pBundle = pChannel->createSendBundle();
					entitycall->newCall_(*pBundle);
					pBundle->append(s);

					if(Network::g_trace_packet > 0 && s.length() >= sizeof(ENTITY_METHOD_UID))
					{
						ENTITY_METHOD_UID utype = 0;
						s >> utype;

						DEBUG_MSG(fmt::format("Baseapp::onEntityCall: onRemoteMethodCall(entityID={}, method={}).\n",
							eid, utype));
					}

					static_cast<Proxy*>(pEntity)->sendToClient(pBundle);
				}
			}
			break;

		default:
			{
				ERROR_MSG(fmt::format("Baseapp::onEntityCall: entityCallType {} error! must a baseType. entityID={}.\n",
					static_cast<int>(calltype), eid));
			}
	};

	s.done();
}

//-------------------------------------------------------------------------------------
void Baseapp::onRemoteCallCellMethodFromClient(Network::Channel* pChannel, KBEngine::MemoryStream& s)
{
	if(pChannel->isInternal())
		return;

	ENTITY_ID srcEntityID = pChannel->proxyID();
	if(srcEntityID <= 0)
	{
		ERROR_MSG(fmt::format("Baseapp::onRemoteCallCellMethodFromClient: pChannel does not bind proxy! addr={}\n",
			pChannel->c_str()));
				
		pChannel->condemn("Baseapp::onRemoteCallCellMethodFromClient: pChannel does not bind proxy!");
		s.done();
		return;
	}
	
	if(s.length() <= 0)
		return;

	KBEngine::Proxy* e = static_cast<KBEngine::Proxy*>
			(KBEngine::Baseapp::getSingleton().findEntity(srcEntityID));		

	if(e == NULL || e->cellEntityCall() == NULL)
	{
		WARNING_MSG(fmt::format("Baseapp::onRemoteCallCellMethodFromClient: {} {} no cell.\n",
			(e == NULL ? "unknown" : e->scriptName()), srcEntityID));
		
		s.done();
		return;
	}

	auto* cell = e->cellChannelForClientInput();
	if (!cell)
	{
		// 故障期间不能把技能等一次性操作延迟投递给恢复后的 Real。
		s.done();
		return;
	}
	Network::Bundle* pBundle = cell->createSendBundle();
	(*pBundle).newMessage(CellappInterface::onRemoteCallMethodFromClient);
	(*pBundle) << srcEntityID;
	(*pBundle).append(s);
	
	cell->send(pBundle);
	s.done();
}

//-------------------------------------------------------------------------------------
void Baseapp::onUpdateDataFromClient(Network::Channel* pChannel, KBEngine::MemoryStream& s)
{
	if(shuttingdown_ != SHUTDOWN_STATE_STOP)
	{
		s.done();
		return;
	}

	AUTO_SCOPED_PROFILE("onUpdateDataFromClient");

	ENTITY_ID srcEntityID = pChannel->proxyID();
	if(srcEntityID <= 0)
	{
		ERROR_MSG(fmt::format("Baseapp::onUpdateDataFromClient: pChannel does not bind proxy! addr={}\n",
			pChannel->c_str()));
				
		pChannel->condemn("Baseapp::onUpdateDataFromClient: pChannel does not bind proxy!");
		s.done();
		return;
	}
	
	static size_t datasize = (sizeof(float) * 6 + sizeof(uint8) + sizeof(uint32));
	if(s.length() <= 0 || s.length() != datasize)
	{
		ERROR_MSG(fmt::format("Baseapp::onUpdateDataFromClient: invalid data, size({} != {}), srcEntityID={}.\n",
			datasize, s.length(), srcEntityID));

		s.done();
		return;
	}

	KBEngine::Proxy* e = static_cast<KBEngine::Proxy*>
			(KBEngine::Baseapp::getSingleton().findEntity(srcEntityID));	

	auto* cell = e ? e->cellChannelForClientInput() : nullptr;
	if (!cell)
	{
		// The external channel is already bound to srcEntityID, but volatile movement can race
		// with Cell creation, migration, destruction, or Proxy teardown. It cannot be replayed
		// safely, so drop and count it; malformed sizes remain hard protocol errors above.
		// 外部频道已绑定 srcEntityID，但易变移动输入可能与 Cell 创建、迁移、销毁或 Proxy
		// 清理竞态。该输入无法安全重放，因此丢弃并计数；上方非法长度仍是硬协议错误。
		++staleClientInputNoCellDrops_;
		s.done();
		return;
	}

	Network::Bundle* pBundle = cell->createSendBundle();
	(*pBundle).newMessage(CellappInterface::onUpdateDataFromClient);
	(*pBundle) << srcEntityID;
	(*pBundle).append(s);
	
	cell->send(pBundle);
	s.done();
}

//------------------------------------------------------------------------------------- 
void Baseapp::onUpdateDataFromClientForControlledEntity(Network::Channel* pChannel, KBEngine::MemoryStream& s)
{
	if(shuttingdown_ != SHUTDOWN_STATE_STOP)
	{
		s.done();
		return;
	}
	
	ENTITY_ID srcEntityID = pChannel->proxyID();
	if(srcEntityID <= 0)
	{
		s.done();
		return;
	}
	
	static size_t datasize = (sizeof(int32) + sizeof(float) * 6 + sizeof(uint8) + sizeof(uint32));
	if(s.length() <= 0 || s.length() != datasize)
	{
		ERROR_MSG(fmt::format("Baseapp::onUpdateDataFromClientForControlledEntity: invalid data, size({} != {}), srcEntityID={}.\n",
			datasize, s.length(), srcEntityID));

		s.done();
		return;
	}

	KBEngine::Proxy* e = static_cast<KBEngine::Proxy*>
			(KBEngine::Baseapp::getSingleton().findEntity(srcEntityID));	

	auto* cell = e ? e->cellChannelForClientInput() : nullptr;
	if (!cell)
	{
		++staleClientInputNoCellDrops_;
		s.done();
		return;
	}

	Network::Bundle* pBundle = cell->createSendBundle();
	(*pBundle).newMessage(CellappInterface::onUpdateDataFromClientForControlledEntity);
	(*pBundle) << srcEntityID;
	(*pBundle).append(s);
	
	cell->send(pBundle);
	s.done();
}

//-------------------------------------------------------------------------------------
void Baseapp::onBackupEntityCellData(Network::Channel* pChannel, KBEngine::MemoryStream& s)
{
	BoundedStreamReader reader(s);
	ENTITY_ID entityID = 0;
	if (!pChannel->isInternal() || !reader.read(entityID) || entityID <= 0)
	{
		s.done();
		return;
	}

	s.read_skip(s.length() - reader.remaining());
	SmartPointer<Entity> entity(findEntity(entityID));
	if (entity)
		entity->onBackupCellData(pChannel, s);
	s.done();
}

//-------------------------------------------------------------------------------------
void Baseapp::onCellWriteToDBCompleted(Network::Channel* pChannel, KBEngine::MemoryStream& s)
{
	if (!pChannel->isInternal() || pChannel->isDestroyed() || pChannel->condemn() != 0)
	{
		s.done();
		return;
	}

	BoundedStreamReader reader(s);
	CellArchive::Reply reply;
	if (!reply.read(reader))
	{
		s.done();
		return;
	}

	s.rpos(s.wpos() - reader.remaining());
	SmartPointer<Entity> entity(findEntity(reply.entity));
	if (entity)
		entity->onCellArchiveReply(*pChannel, reply, s);
	s.done();
}

//-------------------------------------------------------------------------------------
void Baseapp::onWriteToDBCallback(Network::Channel* pChannel, ENTITY_ID eid,
	DBID entityDBID, uint16 dbInterfaceIndex, CALLBACK_ID callbackID, bool success)
{
	if (!Components::getSingleton().isExpectedComponentChannel(DBMGR_TYPE, pChannel))
	{
		WARNING_MSG(fmt::format("Baseapp::onWriteToDBCallback: rejected non-DBMgr source, addr={}.\n",
			pChannel->c_str()));
		return;
	}

	Entity* pEntity = pEntities_->find(eid);
	if(pEntity == NULL)
	{
		// ERROR_MSG("Baseapp::onWriteToDBCallback: can't found entity:%d.\n", eid);
		return;
	}

	pEntity->onWriteToDBCallback(eid, entityDBID, dbInterfaceIndex, callbackID, -1, success);
}

//-------------------------------------------------------------------------------------
void Baseapp::onClientActiveTick(Network::Channel* pChannel)
{
	if(!pChannel->isExternal())
		return;

	onAppActiveTick(pChannel, CLIENT_TYPE, 0);

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	pBundle->newMessage(ClientInterface::onAppActiveTickCB);
	pChannel->send(pBundle);
}

//-------------------------------------------------------------------------------------
void Baseapp::onEntityAutoLoadCBFromDBMgr(Network::Channel* pChannel, MemoryStream& s)
{
	if (!Components::getSingleton().isExpectedComponentChannel(DBMGR_TYPE, pChannel))
	{
		WARNING_MSG(fmt::format("Baseapp::onEntityAutoLoadCBFromDBMgr: rejected non-DBMgr source, addr={}.\n",
			pChannel->c_str()));
		s.done();
		return;
	}

	pInitProgressHandler_->onEntityAutoLoadCBFromDBMgr(pChannel, s);
}

//-------------------------------------------------------------------------------------
void Baseapp::onHello(Network::Channel* pChannel, 
						const std::string& verInfo, 
						const std::string& scriptVerInfo,
						const std::string& encryptedKey)
{
	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	
	pBundle->newMessage(ClientInterface::onHelloCB);
	(*pBundle) << KBEVersion::versionString();
	(*pBundle) << KBEVersion::scriptVersionString();
	(*pBundle) << Network::MessageHandlers::getDigestStr();
	(*pBundle) << EntityDef::clientMd5().getDigestStr();
	(*pBundle) << g_componentType;

	// 此消息不允许加密，所以设定已加密忽略再次加密，当第一次send消息不是立即发生而是交由epoll通知时会出现这种情况（一般用于测试，正规环境不会出现）
	// web协议必须要加密，所以不能设置为true
	if (pChannel->type() != KBEngine::Network::Channel::CHANNEL_WEB)
		pBundle->pCurrPacket()->encrypted(true);

	pChannel->send(pBundle);
	
	if(Network::g_channelExternalEncryptType > 0)
	{
		if(encryptedKey.size() > 3)
		{
			// 替换为一个加密的过滤器
			pChannel->pFilter(Network::createEncryptionFilter(Network::g_channelExternalEncryptType, encryptedKey));
		}
		else
		{
			WARNING_MSG(fmt::format("Baseapp::onHello: client is not encrypted, addr={}\n"
				, pChannel->c_str()));
		}
	}
}

//-------------------------------------------------------------------------------------
void Baseapp::lookApp(Network::Channel* pChannel)
{
	if(pChannel->isExternal())
		return;

	//DEBUG_MSG(fmt::format("Baseapp::lookApp: {}\n", pChannel->c_str()));

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	
	(*pBundle) << g_componentType;
	(*pBundle) << componentID_;

	ShutdownHandler::SHUTDOWN_STATE state = shuttingdown();
	int8 istate = int8(state);
	(*pBundle) << istate;
	(*pBundle) << this->entitiesSize();
	(*pBundle) << numClients();
	(*pBundle) << numProxices();

	uint32 port = 0;
	if(pTelnetServer_)
		port = pTelnetServer_->port();

	(*pBundle) << port;

	pChannel->send(pBundle);
}

//-------------------------------------------------------------------------------------
void Baseapp::importClientMessages(Network::Channel* pChannel)
{
	static Network::Bundle bundle;

	if(bundle.empty())
	{
		std::map< Network::MessageID, Network::ExposedMessageInfo > messages;

		{
			const Network::MessageHandlers::MessageHandlerMap& msgHandlers = BaseappInterface::messageHandlers.msgHandlers();
			Network::MessageHandlers::MessageHandlerMap::const_iterator iter = msgHandlers.begin();
			for(; iter != msgHandlers.end(); ++iter)
			{
				Network::MessageHandler* pMessageHandler = iter->second;
				if(!iter->second->exposed)
					continue;

				Network::ExposedMessageInfo& info = messages[iter->first];
				info.id = iter->first;
				info.name = pMessageHandler->name;
				info.msgLen = pMessageHandler->msgLen;
				info.argsType = (int8)pMessageHandler->pArgs->type();

				KBEngine::strutil::kbe_replace(info.name, "::", "_");
				std::vector<std::string>::iterator iter1 = pMessageHandler->pArgs->strArgsTypes.begin();
				for(; iter1 !=  pMessageHandler->pArgs->strArgsTypes.end(); ++iter1)
				{
					info.argsTypes.push_back((uint8)datatype2id((*iter1)));
				}
			}
		}

		bundle.newMessage(ClientInterface::onImportClientMessages);
		uint16 size = (uint16)messages.size();
		bundle << size;

		std::map< Network::MessageID, Network::ExposedMessageInfo >::iterator iter = messages.begin();
		for(; iter != messages.end(); ++iter)
		{
			uint8 argsize = (uint8)iter->second.argsTypes.size();
			bundle << iter->second.id << iter->second.msgLen << iter->second.name << iter->second.argsType << argsize;

			std::vector<uint8>::iterator argiter = iter->second.argsTypes.begin();
			for(; argiter != iter->second.argsTypes.end(); ++argiter)
			{
				bundle << (*argiter);
			}
		}
	}

	Network::Bundle* pNewBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	pNewBundle->copy(bundle);
	pChannel->send(pNewBundle);
}

//-------------------------------------------------------------------------------------
void Baseapp::importClientEntityDef(Network::Channel* pChannel)
{
	if (!pBundleImportEntityDefDatas_)
	{
		pBundleImportEntityDefDatas_ = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);

		ENTITY_PROPERTY_UID posuid = ENTITY_BASE_PROPERTY_UTYPE_POSITION_XYZ;
		ENTITY_PROPERTY_UID diruid = ENTITY_BASE_PROPERTY_UTYPE_DIRECTION_ROLL_PITCH_YAW;
		ENTITY_PROPERTY_UID spaceuid = ENTITY_BASE_PROPERTY_UTYPE_SPACEID;

		Network::FixedMessages::MSGInfo* msgInfo =
					Network::FixedMessages::getSingleton().isFixed("Property::position");

		if(msgInfo != NULL)
			posuid = msgInfo->msgid;

		msgInfo = Network::FixedMessages::getSingleton().isFixed("Property::direction");
		if(msgInfo != NULL)
			diruid = msgInfo->msgid;

		msgInfo = Network::FixedMessages::getSingleton().isFixed("Property::spaceID");
		if(msgInfo != NULL)
			spaceuid = msgInfo->msgid;

		pBundleImportEntityDefDatas_->newMessage(ClientInterface::onImportClientEntityDef);
		
		const DataTypes::UID_DATATYPE_MAP& dataTypes = DataTypes::uid_dataTypes();
		uint16 aliassize = (uint16)dataTypes.size();
		(*pBundleImportEntityDefDatas_) << aliassize;

		DataTypes::UID_DATATYPE_MAP::const_iterator dtiter = dataTypes.begin();
		for(; dtiter != dataTypes.end(); ++dtiter)
		{
			const DataType* datatype = dtiter->second;

			(*pBundleImportEntityDefDatas_) << datatype->id();
			(*pBundleImportEntityDefDatas_) << datatype->getName();
			(*pBundleImportEntityDefDatas_) << datatype->aliasName();

			if(strcmp(datatype->getName(), "FIXED_DICT") == 0)
			{
				FixedDictType* dictdatatype = const_cast<FixedDictType*>(static_cast<const FixedDictType*>(datatype));
				
				FixedDictType::FIXEDDICT_KEYTYPE_MAP& keys = dictdatatype->getKeyTypes();

				uint8 keysize = (uint8)keys.size();
				(*pBundleImportEntityDefDatas_) << keysize;
				(*pBundleImportEntityDefDatas_) << dictdatatype->moduleName();

				FixedDictType::FIXEDDICT_KEYTYPE_MAP::const_iterator keyiter = keys.begin();
				for(; keyiter != keys.end(); ++keyiter)
				{
					(*pBundleImportEntityDefDatas_) << keyiter->first;
					(*pBundleImportEntityDefDatas_) << keyiter->second->dataType->id();
				}
			}
			else if(strcmp(datatype->getName(), "ARRAY") == 0)
			{
				(*pBundleImportEntityDefDatas_) << const_cast<FixedArrayType*>(static_cast<const FixedArrayType*>(datatype))->getDataType()->id();
			}
		}

		const EntityDef::SCRIPT_MODULES& modules = EntityDef::getScriptModules();
		EntityDef::SCRIPT_MODULES::const_iterator iter = modules.begin();
		for(; iter != modules.end(); ++iter)
		{
			const ScriptDefModule::PROPERTYDESCRIPTION_MAP& propers = iter->get()->getClientPropertyDescriptions();
			const ScriptDefModule::METHODDESCRIPTION_MAP& methods = iter->get()->getClientMethodDescriptions();
			const ScriptDefModule::METHODDESCRIPTION_MAP& methods1 = iter->get()->getBaseExposedMethodDescriptions();
			const ScriptDefModule::METHODDESCRIPTION_MAP& methods2 = iter->get()->getCellExposedMethodDescriptions();

			if(!iter->get()->hasClient())
				continue;

			uint16 size = (uint16)propers.size() + 3 /* pos, dir, spaceID */;
			uint16 size1 = (uint16)methods.size();
			uint16 size2 = (uint16)methods1.size();
			uint16 size3 = (uint16)methods2.size();

			(*pBundleImportEntityDefDatas_) << iter->get()->getName() << iter->get()->getUType() << size << size1 << size2 << size3;
			
			int16 aliasID = ENTITY_BASE_PROPERTY_ALIASID_POSITION_XYZ;
			if (!iter->get()->usePropertyDescrAlias())
				aliasID = -1;
			(*pBundleImportEntityDefDatas_) << posuid << ((uint32)ED_FLAG_ALL_CLIENTS) << aliasID << "position" << "" << DataTypes::getDataType("VECTOR3")->id();

			aliasID = ENTITY_BASE_PROPERTY_ALIASID_DIRECTION_ROLL_PITCH_YAW;
			if (!iter->get()->usePropertyDescrAlias())
				aliasID = -1;
			(*pBundleImportEntityDefDatas_) << diruid << ((uint32)ED_FLAG_ALL_CLIENTS) << aliasID << "direction" << "" << DataTypes::getDataType("VECTOR3")->id();

			aliasID = ENTITY_BASE_PROPERTY_ALIASID_SPACEID;
			if (!iter->get()->usePropertyDescrAlias())
				aliasID = -1;
			(*pBundleImportEntityDefDatas_) << spaceuid << ((uint32)ED_FLAG_CELL_PRIVATE) << aliasID << "spaceID" << "" << DataTypes::getDataType("UINT32")->id();

			ScriptDefModule::PROPERTYDESCRIPTION_MAP::const_iterator piter = propers.begin();
			for(; piter != propers.end(); ++piter)
			{
				ENTITY_PROPERTY_UID	properUtype = piter->second->getUType();
				int16 aliasID = piter->second->aliasID();
				std::string	name = piter->second->getName();
				std::string	defaultValStr = piter->second->getDefaultValStr();
				uint32 flags = piter->second->getFlags();
				(*pBundleImportEntityDefDatas_) << properUtype << flags << aliasID << name << defaultValStr << piter->second->getDataType()->id();
			}
			
			ScriptDefModule::METHODDESCRIPTION_MAP::const_iterator miter = methods.begin();
			for(; miter != methods.end(); ++miter)
			{
				ENTITY_METHOD_UID methodUtype = miter->second->getUType();
				int16 aliasID = miter->second->aliasID();

				std::string	name = miter->second->getName();
				
				const std::vector<DataType*>& args = miter->second->getArgTypes();
				uint8 argssize = (uint8)args.size();

				(*pBundleImportEntityDefDatas_) << methodUtype << aliasID << name << argssize;
				
				std::vector<DataType*>::const_iterator argiter = args.begin();
				for(; argiter != args.end(); ++argiter)
				{
					(*pBundleImportEntityDefDatas_) << (*argiter)->id();
				}
			}

			miter = methods1.begin();
			for(; miter != methods1.end(); ++miter)
			{
				ENTITY_METHOD_UID methodUtype = miter->second->getUType();
				int16 aliasID = miter->second->aliasID();

				std::string	name = miter->second->getName();
				
				const std::vector<DataType*>& args = miter->second->getArgTypes();
				uint8 argssize = (uint8)args.size();

				(*pBundleImportEntityDefDatas_) << methodUtype << aliasID << name << argssize;
				
				std::vector<DataType*>::const_iterator argiter = args.begin();
				for(; argiter != args.end(); ++argiter)
				{
					(*pBundleImportEntityDefDatas_) << (*argiter)->id();
				}
			}

			miter = methods2.begin();
			for(; miter != methods2.end(); ++miter)
			{
				ENTITY_METHOD_UID methodUtype = miter->second->getUType();
				int16 aliasID = miter->second->aliasID();

				std::string	name = miter->second->getName();
				
				const std::vector<DataType*>& args = miter->second->getArgTypes();
				uint8 argssize = (uint8)args.size();

				(*pBundleImportEntityDefDatas_) << methodUtype << aliasID << name << argssize;
				
				std::vector<DataType*>::const_iterator argiter = args.begin();
				for(; argiter != args.end(); ++argiter)
				{
					(*pBundleImportEntityDefDatas_) << (*argiter)->id();
				}
			}
		}
	}

	Network::Bundle* pNewBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	pNewBundle->copy((*pBundleImportEntityDefDatas_));
	pChannel->send(pNewBundle);
}

//-------------------------------------------------------------------------------------
PyObject* Baseapp::__py_reloadScript(PyObject* self, PyObject* args)
{
	// 无参数默认只刷新行为层，完整定义重建必须显式传 True。
	// No-argument reload updates behavior only; rebuilding definitions requires an explicit True.
	bool fullReload = false;
	int argCount = (int)PyTuple_Size(args);
	if(argCount == 1)
	{
		if(!PyArg_ParseTuple(args, "b", &fullReload))
		{
			PyErr_Format(PyExc_TypeError, "KBEngine::reloadScript(fullReload): args error!");
			PyErr_PrintEx(0);
			return 0;
		}
	}

	Baseapp::getSingleton().reloadScript(fullReload);
	S_Return;
}

//-------------------------------------------------------------------------------------
void Baseapp::reloadScript(bool fullReload)
{
	if (pBundleImportEntityDefDatas_)
	{
		Network::Bundle::reclaimPoolObject(pBundleImportEntityDefDatas_);
		pBundleImportEntityDefDatas_ = NULL;
	}

	EntityApp<Entity>::reloadScript(fullReload);
}

//-------------------------------------------------------------------------------------
void Baseapp::onReloadScript(bool fullReload)
{
	Entities<Entity>::ENTITYS_MAP& entities = pEntities_->getEntities();
	Entities<Entity>::ENTITYS_MAP::iterator eiter = entities.begin();
	for(; eiter != entities.end(); ++eiter)
	{
		static_cast<Entity*>(eiter->second.get())->reload(fullReload);
	}

	EntityApp<Entity>::onReloadScript(fullReload);

	// onReload 必须在 Entity、EntityCall 和 EntityComponent 都切换完成后触发。
	// onReload runs only after Entity, EntityCall, and EntityComponent have all switched.
	eiter = entities.begin();
	for(; eiter != entities.end(); ++eiter)
		callEntityOnReload(static_cast<Entity*>(eiter->second.get()), fullReload);
}

//-------------------------------------------------------------------------------------
PyObject* Baseapp::__py_isShuttingDown(PyObject* self, PyObject* args)
{
	return PyBool_FromLong(Baseapp::getSingleton().isShuttingdown() ? 1 : 0);
}

//-------------------------------------------------------------------------------------
PyObject* Baseapp::__py_address(PyObject* self, PyObject* args)
{
	PyObject* pyobj = PyTuple_New(2);
	const Network::Address& addr = Baseapp::getSingleton().networkInterface().intEndpoint().addr();
	PyTuple_SetItem(pyobj, 0,  PyLong_FromUnsignedLong(addr.ip));
	PyTuple_SetItem(pyobj, 1,  PyLong_FromUnsignedLong(addr.port));
	return pyobj;
}

//-------------------------------------------------------------------------------------
PyObject* Baseapp::__py_deleteEntityByDBID(PyObject* self, PyObject* args)
{
	uint16 currargsSize = (uint16)PyTuple_Size(args);
	if (currargsSize < 3 || currargsSize > 4)
	{
		PyErr_Format(PyExc_TypeError, "KBEngine::deleteEntityByDBID: args != (entityType, dbID, pycallback, dbInterfaceName)!");
		PyErr_PrintEx(0);
		return NULL;
	}
	
	char* entityType = NULL;
	PyObject* pycallback = NULL;
	PyObject* pyDBInterfaceName = NULL;
	DBID dbid = 0;
	std::string dbInterfaceName = "default";

	if (currargsSize == 3)
	{
		if (!PyArg_ParseTuple(args, "s|K|O", &entityType, &dbid, &pycallback))
		{
			PyErr_Format(PyExc_TypeError, "KBEngine::deleteEntityByDBID: args error!");
			PyErr_PrintEx(0);
			return NULL;
		}
	}
	else if (currargsSize == 4)
	{
		if (!PyArg_ParseTuple(args, "s|K|O|O", &entityType, &dbid, &pycallback, &pyDBInterfaceName))
		{
			PyErr_Format(PyExc_TypeError, "KBEngine::deleteEntityByDBID: args error!");
			PyErr_PrintEx(0);
			return NULL;
		}

		dbInterfaceName = PyUnicode_AsUTF8AndSize(pyDBInterfaceName, NULL);
	}

	ScriptDefModule* sm = EntityDef::findScriptModule(entityType);
	if(sm == NULL)
	{
		PyErr_Format(PyExc_TypeError, "KBEngine::deleteEntityByDBID: entityType(%s) not found!", entityType);
		PyErr_PrintEx(0);
		return NULL;
	}

	if(dbid == 0)
	{
		PyErr_Format(PyExc_TypeError, "KBEngine::deleteEntityByDBID: dbid is 0!");
		PyErr_PrintEx(0);
		return NULL;
	}
	
	if(!PyCallable_Check(pycallback))
	{
		PyErr_Format(PyExc_TypeError, "KBEngine::deleteEntityByDBID: invalid pycallback!");
		PyErr_PrintEx(0);
		return NULL;
	}

	Components::ComponentInfos* dbmgrinfos = Components::getSingleton().getDbmgr();
	if(dbmgrinfos == NULL || dbmgrinfos->pChannel == NULL || dbmgrinfos->cid == 0)
	{
		ERROR_MSG("KBEngine::deleteEntityByDBID({}): not found dbmgr!\n");
		return NULL;
	}

	DBInterfaceInfo* pDBInterfaceInfo = g_kbeSrvConfig.dbInterface(dbInterfaceName);
	if (pDBInterfaceInfo->isPure)
	{
		ERROR_MSG(fmt::format("Baseapp::deleteEntityByDBID: dbInterface({}) is a pure database does not support Entity! "
			"kbengine[_defs].xml->dbmgr->databaseInterfaces->*->pure\n",
			dbInterfaceName));

		return NULL;
	}

	int dbInterfaceIndex = pDBInterfaceInfo->index;
	if (dbInterfaceIndex < 0)
	{
		PyErr_Format(PyExc_TypeError, "KBEngine::deleteEntityByDBID: not found dbInterface(%s)!", dbInterfaceName.c_str());
		PyErr_PrintEx(0);
		return NULL;
	}

	CALLBACK_ID callbackID = Baseapp::getSingleton().callbackMgr().save(pycallback,
		CallbackSourceContext::component(DBMGR_TYPE, dbmgrinfos->cid,
			dbmgrinfos->pChannel->sessionEpoch()));

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	(*pBundle).newMessage(DbmgrInterface::deleteEntityByDBID);
	(*pBundle) << (uint16)dbInterfaceIndex;
	(*pBundle) << g_componentID;
	(*pBundle) << dbid;
	(*pBundle) << callbackID;
	(*pBundle) << sm->getUType();
	dbmgrinfos->pChannel->send(pBundle);

	S_Return;
}

//-------------------------------------------------------------------------------------
void Baseapp::deleteEntityByDBIDCB(Network::Channel* pChannel, KBEngine::MemoryStream& s)
{
	if (!Components::getSingleton().isExpectedComponentChannel(DBMGR_TYPE, pChannel))
	{
		WARNING_MSG(fmt::format("Baseapp::deleteEntityByDBIDCB: rejected non-DBMgr source, addr={}.\n",
			pChannel->c_str()));
		s.done();
		return;
	}
	Components::ComponentInfos* callbackSourceInfos =
		Components::getSingleton().findComponent(pChannel);
	const CallbackSourceContext callbackSource = CallbackSourceContext::component(
		DBMGR_TYPE, callbackSourceInfos != NULL ? callbackSourceInfos->cid : 0,
		pChannel != NULL ? pChannel->sessionEpoch() : 0);
	
	ENTITY_ID entityID = 0;
	COMPONENT_ID entityInAppID = 0;
	bool success = false;
	CALLBACK_ID callbackID;
	DBID entityDBID;
	ENTITY_SCRIPT_UID sid;

	s >> success >> entityID >> entityInAppID >> callbackID >> sid >> entityDBID;

	ScriptDefModule* sm = EntityDef::findScriptModule(sid);
	if(sm == NULL)
	{
		ERROR_MSG(fmt::format("Baseapp::deleteEntityByDBIDCB: entityUType({}) not found!\n", sid));
		return;
	}

	if(callbackID > 0)
	{
		// true or false or entitycall
		PyObjectPtr pyfunc = pyCallbackMgr_.take(callbackID, callbackSource);
		if(pyfunc != NULL)
		{
			PyObject* pyval = NULL;
			if(success)
			{
				pyval = Py_True;
				Py_INCREF(pyval);
			}
			else if(entityID > 0 && entityInAppID > 0)
			{
				Entity* e = static_cast<Entity*>(this->findEntity(entityID));
				if(e != NULL)
				{
					pyval = e;
					Py_INCREF(pyval);
				}
				else
				{
					pyval = static_cast<EntityCall*>(new EntityCall(sm, NULL, entityInAppID, entityID, ENTITYCALL_TYPE_BASE));
				}
			}
			else
			{
				pyval = Py_False;
				Py_INCREF(pyval);
			}

			SCOPED_PROFILE(SCRIPTCALL_PROFILE);
			PyObject* pyResult = PyObject_CallFunction(pyfunc.get(), 
												const_cast<char*>("O"), 
												pyval);

			if(pyResult != NULL)
				Py_DECREF(pyResult);
			else
				SCRIPT_ERROR_CHECK();

			Py_DECREF(pyval);
		}
		else
		{
			ERROR_MSG(fmt::format("Baseapp::deleteEntityByDBIDCB: not found callback:{}.\n",
				callbackID));
		}
	}
}

//-------------------------------------------------------------------------------------
PyObject* Baseapp::__py_lookUpEntityByDBID(PyObject* self, PyObject* args)
{
	uint16 currargsSize = (uint16)PyTuple_Size(args);
	if (currargsSize < 3 || currargsSize > 4)
	{
		PyErr_Format(PyExc_TypeError, "KBEngine::lookUpEntityByDBID: args != (entityType, dbID, pycallback, dbInterfaceName)!");
		PyErr_PrintEx(0);
		return NULL;
	}
	
	char* entityType = NULL;
	PyObject* pycallback = NULL;
	DBID dbid = 0;
	std::string dbInterfaceName = "default";

	if (currargsSize == 3)
	{
		if (!PyArg_ParseTuple(args, "s|K|O", &entityType, &dbid, &pycallback))
		{
			PyErr_Format(PyExc_TypeError, "KBEngine::lookUpEntityByDBID: args error!");
			PyErr_PrintEx(0);
			return NULL;
		}
	}
	else if (currargsSize == 4)
	{
		PyObject* pyDBInterfaceName = NULL;

		if (!PyArg_ParseTuple(args, "s|K|O|O", &entityType, &dbid, &pycallback, &pyDBInterfaceName))
		{
			PyErr_Format(PyExc_TypeError, "KBEngine::lookUpEntityByDBID: args error!");
			PyErr_PrintEx(0);
			return NULL;
		}

		dbInterfaceName = PyUnicode_AsUTF8AndSize(pyDBInterfaceName, NULL);
	}
	else
	{
		KBE_ASSERT(false);
	}

	ScriptDefModule* sm = EntityDef::findScriptModule(entityType);
	if(sm == NULL)
	{
		PyErr_Format(PyExc_TypeError, "KBEngine::lookUpEntityByDBID: entityType(%s) not found!", entityType);
		PyErr_PrintEx(0);
		return NULL;
	}

	if(dbid == 0)
	{
		PyErr_Format(PyExc_TypeError, "KBEngine::lookUpEntityByDBID: dbid is 0!");
		PyErr_PrintEx(0);
		return NULL;
	}
	
	if(!PyCallable_Check(pycallback))
	{
		PyErr_Format(PyExc_TypeError, "KBEngine::lookUpEntityByDBID: invalid pycallback!");
		PyErr_PrintEx(0);
		return NULL;
	}
	
	DBInterfaceInfo* pDBInterfaceInfo = g_kbeSrvConfig.dbInterface(dbInterfaceName);
	if (pDBInterfaceInfo->isPure)
	{
		ERROR_MSG(fmt::format("Baseapp::lookUpEntityByDBID: dbInterface({}) is a pure database does not support Entity! "
			"kbengine[_defs].xml->dbmgr->databaseInterfaces->*->pure\n",
			dbInterfaceName));

		return NULL;
	}

	int dbInterfaceIndex = pDBInterfaceInfo->index;
	if (dbInterfaceIndex < 0)
	{
		PyErr_Format(PyExc_TypeError, "KBEngine::lookUpEntityByDBID: not found dbInterface(%s)!", dbInterfaceName.c_str());
		PyErr_PrintEx(0);
		return NULL;
	}

	Components::ComponentInfos* dbmgrinfos = Components::getSingleton().getDbmgr();
	if(dbmgrinfos == NULL || dbmgrinfos->pChannel == NULL || dbmgrinfos->cid == 0)
	{
		ERROR_MSG("KBEngine::lookUpEntityByDBID({}): not found dbmgr!\n");
		return NULL;
	}

	CALLBACK_ID callbackID = Baseapp::getSingleton().callbackMgr().save(pycallback,
		CallbackSourceContext::component(DBMGR_TYPE, dbmgrinfos->cid,
			dbmgrinfos->pChannel->sessionEpoch()));

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	(*pBundle).newMessage(DbmgrInterface::lookUpEntityByDBID);
	(*pBundle) << (uint16)dbInterfaceIndex;
	(*pBundle) << g_componentID;
	(*pBundle) << dbid;
	(*pBundle) << callbackID;
	(*pBundle) << sm->getUType();
	dbmgrinfos->pChannel->send(pBundle);

	S_Return;
}

//-------------------------------------------------------------------------------------
void Baseapp::lookUpEntityByDBIDCB(Network::Channel* pChannel, KBEngine::MemoryStream& s)
{
	if (!Components::getSingleton().isExpectedComponentChannel(DBMGR_TYPE, pChannel))
	{
		WARNING_MSG(fmt::format("Baseapp::lookUpEntityByDBIDCB: rejected non-DBMgr source, addr={}.\n",
			pChannel->c_str()));
		s.done();
		return;
	}
	Components::ComponentInfos* callbackSourceInfos =
		Components::getSingleton().findComponent(pChannel);
	const CallbackSourceContext callbackSource = CallbackSourceContext::component(
		DBMGR_TYPE, callbackSourceInfos != NULL ? callbackSourceInfos->cid : 0,
		pChannel != NULL ? pChannel->sessionEpoch() : 0);
	
	ENTITY_ID entityID = 0;
	COMPONENT_ID entityInAppID = 0;
	bool success = false;
	CALLBACK_ID callbackID;
	DBID entityDBID;
	ENTITY_SCRIPT_UID sid;

	s >> success >> entityID >> entityInAppID >> callbackID >> sid >> entityDBID;

	ScriptDefModule* sm = EntityDef::findScriptModule(sid);
	if(sm == NULL)
	{
		ERROR_MSG(fmt::format("Baseapp::lookUpEntityByDBIDCB: entityUType({}) not found!\n", sid));
		return;
	}

	if(callbackID > 0)
	{
		// true or false or entitycall
		PyObjectPtr pyfunc = pyCallbackMgr_.take(callbackID, callbackSource);
		if(pyfunc != NULL)
		{
			PyObject* pyval = NULL;

			if(entityID > 0 && entityInAppID > 0)
			{
				Entity* e = static_cast<Entity*>(this->findEntity(entityID));
				if(e != NULL)
				{
					pyval = e;
					Py_INCREF(pyval);
				}
				else
				{
					pyval = static_cast<EntityCall*>(new EntityCall(sm, NULL, entityInAppID, entityID, ENTITYCALL_TYPE_BASE));
				}
			}
			else if(success)
			{
				pyval = Py_True;
				Py_INCREF(pyval);
			}
			else
			{
				pyval = Py_False;
				Py_INCREF(pyval);
			}

			SCOPED_PROFILE(SCRIPTCALL_PROFILE);
			PyObject* pyResult = PyObject_CallFunction(pyfunc.get(), 
												const_cast<char*>("O"), 
												pyval);

			if(pyResult != NULL)
				Py_DECREF(pyResult);
			else
				SCRIPT_ERROR_CHECK();

			Py_DECREF(pyval);
		}
		else
		{
			ERROR_MSG(fmt::format("Baseapp::lookUpEntityByDBIDCB: not found callback:{}.\n",
				callbackID));
		}
	}
}

//-------------------------------------------------------------------------------------
void Baseapp::reqAccountBindEmail(Network::Channel* pChannel, ENTITY_ID entityID, std::string& password, std::string& email)
{
	// 账户身份只能来自已认证 Channel；载荷 ID 仅用于协议兼容，不能决定操作对象。
	// Account identity comes only from the authenticated Channel; the payload ID is retained for wire compatibility.
	if (pChannel->isInternal() || !Security::isBoundClientEntity(pChannel->proxyID(), entityID))
	{
		WARNING_MSG(fmt::format("Baseapp::reqAccountBindEmail: rejected unbound entity, requested={}, proxyID={}, addr={}!\n",
			entityID, pChannel->proxyID(), pChannel->c_str()));

		if (pChannel->isExternal())
		{
			Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
			(*pBundle).newMessage(ClientInterface::onReqAccountBindEmailCB);
			(*pBundle) << static_cast<SERVER_ERROR_CODE>(SERVER_ERR_OP_FAILED);
			pChannel->send(pBundle);
		}

		return;
	}

	Entity* pEntity = pEntities_->find(entityID);
	if(pEntity == NULL)
	{
		ERROR_MSG(fmt::format("Baseapp::reqAccountBindEmail: can't found entity:{}.\n", entityID));
		return;
	}
	
	PyObject* py__ACCOUNT_NAME__ = PyObject_GetAttrString(pEntity, "__ACCOUNT_NAME__");
	if(py__ACCOUNT_NAME__ == NULL)
	{
		DEBUG_MSG(fmt::format("Baseapp::reqAccountBindEmail: {}({}) not found __ACCOUNT_NAME__!\n", pEntity->scriptName(), entityID));
		PyErr_Clear();
		return;
	}

	std::string accountName = PyUnicode_AsUTF8AndSize(py__ACCOUNT_NAME__, NULL);

	Py_DECREF(py__ACCOUNT_NAME__);

	if(accountName.size() == 0)
	{
		DEBUG_MSG(fmt::format("Baseapp::reqAccountBindEmail: {}({}) __ACCOUNT_NAME__ is NULL!\n", pEntity->scriptName(), entityID));
		return;
	}

	password = KBEngine::strutil::kbe_trim(password);
	email = KBEngine::strutil::kbe_trim(email);

	if (!email_isvalid(email.c_str()))
	{
		ERROR_MSG(fmt::format("Baseapp::reqAccountBindEmail(): invalid email({})! accountName={}\n", 
			email, accountName));

		Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
		(*pBundle).newMessage(ClientInterface::onReqAccountBindEmailCB);
		SERVER_ERROR_CODE retcode = SERVER_ERR_NAME_MAIL;
		(*pBundle) << retcode;
		pChannel->send(pBundle);
		return;
	}
			
	INFO_MSG(fmt::format("Baseapp::reqAccountBindEmail: accountName={}, entityID={}!\n", accountName, entityID));

	Components::ComponentInfos* dbmgrinfos = Components::getSingleton().getDbmgr();
	if(dbmgrinfos == NULL || dbmgrinfos->pChannel == NULL || dbmgrinfos->cid == 0)
	{
		ERROR_MSG(fmt::format("Baseapp::reqAccountBindEmail: accountName({}), not found dbmgr!\n", 
			accountName));

		Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
		(*pBundle).newMessage(ClientInterface::onReqAccountBindEmailCB);
		SERVER_ERROR_CODE retcode = SERVER_ERR_SRV_NO_READY;
		(*pBundle) << retcode;
		pChannel->send(pBundle);
		return;
	}

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	(*pBundle).newMessage(DbmgrInterface::accountReqBindMail);
	(*pBundle) << entityID << accountName << password << email;
	dbmgrinfos->pChannel->send(pBundle);
}

//-------------------------------------------------------------------------------------
void Baseapp::onReqAccountBindEmailCBFromDBMgr(Network::Channel* pChannel, ENTITY_ID entityID, std::string& accountName, std::string& email,
	SERVER_ERROR_CODE failedcode, std::string& code)
{
	if (!Components::getSingleton().isExpectedComponentChannel(DBMGR_TYPE, pChannel))
	{
		WARNING_MSG(fmt::format("Baseapp::onReqAccountBindEmailCBFromDBMgr: rejected non-DBMgr source, addr={}.\n",
			pChannel->c_str()));
		return;
	}
	
	INFO_MSG(fmt::format("Baseapp::onReqAccountBindEmailCBFromDBMgr: {}({}) failedcode={}!\n", 
		accountName, entityID, failedcode));

	if (failedcode != SERVER_SUCCESS)
	{
		Entity* pEntity = pEntities_->find(entityID);
		if (pEntity == NULL || pEntity->clientEntityCall() == NULL || pEntity->clientEntityCall()->getChannel() == NULL)
		{
			ERROR_MSG(fmt::format("Baseapp::onReqAccountBindEmailCBFromDBMgr: entity:{}, channel is NULL.\n", entityID));
			return;
		}

		Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
		(*pBundle).newMessage(ClientInterface::onReqAccountBindEmailCB);
		(*pBundle) << failedcode;
		pEntity->clientEntityCall()->getChannel()->send(pBundle);
	}
	else
	{
		Network::Channel* pBaseappmgrChannel = Components::getSingleton().getBaseappmgrChannel();
		if (pBaseappmgrChannel != NULL)
		{
			Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
			(*pBundle).newMessage(BaseappmgrInterface::reqAccountBindEmailAllocCallbackLoginapp);
			BaseappmgrInterface::reqAccountBindEmailAllocCallbackLoginappArgs6::staticAddToBundle((*pBundle), g_componentID,
				entityID, accountName, email, failedcode, code);

			pBaseappmgrChannel->send(pBundle);
		}
		else
		{
			ERROR_MSG(fmt::format("Baseapp::onReqAccountBindEmailCBFromDBMgr: entity:{}, pBaseappmgrChannel is NULL.\n", entityID));
			return;
		}
	}
}

//-------------------------------------------------------------------------------------
void Baseapp::onReqAccountBindEmailCBFromBaseappmgr(Network::Channel* pChannel, ENTITY_ID entityID, std::string& accountName, std::string& email,
	SERVER_ERROR_CODE failedcode, std::string& code, std::string& loginappCBHost, uint16 loginappCBPort)
{
	if (!Components::getSingleton().isExpectedComponentChannel(BASEAPPMGR_TYPE, pChannel))
	{
		WARNING_MSG(fmt::format("Baseapp::onReqAccountBindEmailCBFromBaseappmgr: rejected non-BaseAppMgr source, addr={}.\n",
			pChannel->c_str()));
		return;
	}

	INFO_MSG(fmt::format("Baseapp::onReqAccountBindEmailCBFromBaseappmgr: {}({}) failedcode={}!\n",
		accountName, entityID, failedcode));

	if (failedcode == SERVER_SUCCESS)
	{
		threadPool_.addTask(new SendBindEMailTask(email, code,
			loginappCBHost,
			loginappCBPort));
	}

	Entity* pEntity = pEntities_->find(entityID);
	if (pEntity == NULL || pEntity->clientEntityCall() == NULL || pEntity->clientEntityCall()->getChannel() == NULL)
	{
		ERROR_MSG(fmt::format("Baseapp::onReqAccountBindEmailCBFromBaseappmgr: entity:{}, channel is NULL.\n", entityID));
		return;
	}

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	(*pBundle).newMessage(ClientInterface::onReqAccountBindEmailCB);
	(*pBundle) << failedcode;
	pEntity->clientEntityCall()->getChannel()->send(pBundle);
}

//-------------------------------------------------------------------------------------
void Baseapp::reqAccountNewPassword(Network::Channel* pChannel, ENTITY_ID entityID,
									std::string& oldpassworld, std::string& newpassword)
{
	// 改密与邮箱绑定共享同一主体约束，避免客户端用其他在线实体 ID 发起账户操作。
	// Password changes share the same principal binding so another online entity ID cannot be substituted.
	if (pChannel->isInternal() || !Security::isBoundClientEntity(pChannel->proxyID(), entityID))
	{
		WARNING_MSG(fmt::format("Baseapp::reqAccountNewPassword: rejected unbound entity, requested={}, proxyID={}, addr={}!\n",
			entityID, pChannel->proxyID(), pChannel->c_str()));

		if (pChannel->isExternal())
		{
			Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
			(*pBundle).newMessage(ClientInterface::onReqAccountNewPasswordCB);
			(*pBundle) << static_cast<SERVER_ERROR_CODE>(SERVER_ERR_OP_FAILED);
			pChannel->send(pBundle);
		}

		return;
	}

	Entity* pEntity = pEntities_->find(entityID);
	if(pEntity == NULL)
	{
		ERROR_MSG(fmt::format("Baseapp::reqAccountNewPassword: can't found entity:{}.\n", entityID));
		return;
	}
	
	PyObject* py__ACCOUNT_NAME__ = PyObject_GetAttrString(pEntity, "__ACCOUNT_NAME__");
	if(py__ACCOUNT_NAME__ == NULL)
	{
		DEBUG_MSG(fmt::format("Baseapp::reqAccountNewPassword: {}({}) not found __ACCOUNT_NAME__!\n", pEntity->scriptName(), entityID));
		PyErr_Clear();
		return;
	}

	std::string accountName = PyUnicode_AsUTF8AndSize(py__ACCOUNT_NAME__, NULL);

	Py_DECREF(py__ACCOUNT_NAME__);

	if(accountName.size() == 0)
	{
		DEBUG_MSG(fmt::format("Baseapp::reqAccountNewPassword: {}({}) __ACCOUNT_NAME__ is NULL!\n", pEntity->scriptName(), entityID));
		return;
	}

	oldpassworld = KBEngine::strutil::kbe_trim(oldpassworld);
	newpassword = KBEngine::strutil::kbe_trim(newpassword);

	INFO_MSG(fmt::format("Baseapp::reqAccountNewPassword: {}({})!\n", 
		accountName, entityID));

	Components::ComponentInfos* dbmgrinfos = Components::getSingleton().getDbmgr();
	if(dbmgrinfos == NULL || dbmgrinfos->pChannel == NULL || dbmgrinfos->cid == 0)
	{
		ERROR_MSG(fmt::format("Baseapp::reqAccountNewPassword: accountName({}), not found dbmgr!\n", 
			accountName));

		Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
		(*pBundle).newMessage(ClientInterface::onReqAccountNewPasswordCB);
		SERVER_ERROR_CODE retcode = SERVER_ERR_SRV_NO_READY;
		(*pBundle) << retcode;
		pChannel->send(pBundle);
		return;
	}

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	(*pBundle).newMessage(DbmgrInterface::accountNewPassword);
	(*pBundle) << entityID << accountName << oldpassworld << newpassword;
	dbmgrinfos->pChannel->send(pBundle);
}

//-------------------------------------------------------------------------------------
void Baseapp::onReqAccountNewPasswordCB(Network::Channel* pChannel, ENTITY_ID entityID, std::string& accountName,
	SERVER_ERROR_CODE failedcode)
{
	if (!Components::getSingleton().isExpectedComponentChannel(DBMGR_TYPE, pChannel))
	{
		WARNING_MSG(fmt::format("Baseapp::onReqAccountNewPasswordCB: rejected non-DBMgr source, addr={}.\n",
			pChannel->c_str()));
		return;
	}
	
	INFO_MSG(fmt::format("Baseapp::onReqAccountNewPasswordCB: {}({}) failedcode={}!\n", 
		accountName, entityID, failedcode));

	Entity* pEntity = pEntities_->find(entityID);
	if(pEntity == NULL || pEntity->clientEntityCall() == NULL || pEntity->clientEntityCall()->getChannel() == NULL)
	{
		ERROR_MSG(fmt::format("Baseapp::onReqAccountNewPasswordCB: entity:{}, channel is NULL.\n", entityID));
		return;
	}

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	(*pBundle).newMessage(ClientInterface::onReqAccountNewPasswordCB);
	(*pBundle) << failedcode;
	pEntity->clientEntityCall()->getChannel()->send(pBundle);
}

//-------------------------------------------------------------------------------------
void Baseapp::onVersionNotMatch(Network::Channel* pChannel)
{
	INFO_MSG(fmt::format("Baseapp::onVersionNotMatch: {}.\n", pChannel->c_str()));

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	pBundle->newMessage(ClientInterface::onVersionNotMatch);
	(*pBundle) << KBEVersion::versionString();
	pChannel->send(pBundle);
}

//-------------------------------------------------------------------------------------
void Baseapp::onScriptVersionNotMatch(Network::Channel* pChannel)
{
	INFO_MSG(fmt::format("Baseapp::onScriptVersionNotMatch: {}.\n", pChannel->c_str()));

	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	pBundle->newMessage(ClientInterface::onScriptVersionNotMatch);
	(*pBundle) << KBEVersion::scriptVersionString();
	pChannel->send(pBundle);
}

//-------------------------------------------------------------------------------------
PyObject* Baseapp::__py_getFlags(PyObject* self, PyObject* args)
{
	return PyLong_FromUnsignedLong(Baseapp::getSingleton().flags());
}

//-------------------------------------------------------------------------------------
PyObject* Baseapp::__py_setFlags(PyObject* self, PyObject* args)
{
	if(PyTuple_Size(args) != 1)
	{
		PyErr_Format(PyExc_TypeError, "KBEngine::setFlags: argsSize != 1!");
		PyErr_PrintEx(0);
		return NULL;
	}

	uint32 flags;

	if(!PyArg_ParseTuple(args, "I", &flags))
	{
		PyErr_Format(PyExc_TypeError, "KBEngine::setFlags: args error!");
		PyErr_PrintEx(0);
		return NULL;
	}

	Baseapp::getSingleton().flags(flags);
	S_Return;
}

//-------------------------------------------------------------------------------------

}
