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


#include "cellapp.h"
#include "entity.h"
#include "navigation/navigation_tile_cache.h"
#include "witness.h"	
#include "profile.h"
#include "space.h"
#include "range_trigger.h"
#include "server_view.h"
#include "all_clients.h"
#include "client_entity.h"
#include "controllers.h"	
#include "real_entity_method.h"
#include "entity_coordinate_node.h"
#include "proximity_controller.h"
#include "move_controller.h"	
#include "moveto_point_handler.h"	
#include "moveto_entity_handler.h"	
#include "navigate_handler.h"	
#include "rotator_handler.h"
#include "turn_controller.h"
#include "server/asyncio_helper.h"
#include "server/cell_archive.h"
#include "server/script_stage_timing.h"
#include "pyscript/py_gc.h"
#include "entitydef/volatileinfo.h"
#include "entitydef/entity_call.h"
#include "entitydef/entity_events.h"
#include "network/channel.h"	
#include "network/bundle.h"	
#include "network/fixed_messages.h"
#include "network/network_stats.h"
#include "client_lib/client_interface.h"
#include "helper/eventhistory_stats.h"
#include "navigation/navigation.h"
#include "math/math.h"
#include "common/sha1.h"

#include <algorithm>
#include <optional>

#include "../../server/baseapp/baseapp_interface.h"
#include "../../server/cellapp/cellapp_interface.h"

#ifndef CODE_INLINE
#include "entity.inl"
#endif

namespace KBEngine{

//-------------------------------------------------------------------------------------
ENTITY_METHOD_DECLARE_BEGIN(Cellapp, Entity)
SCRIPT_METHOD_DECLARE("setViewRadius",				pySetViewRadius,				METH_VARARGS,				0)
SCRIPT_METHOD_DECLARE("getViewRadius",				pyGetViewRadius,				METH_VARARGS,				0)
SCRIPT_METHOD_DECLARE("getViewHystArea",			pyGetViewHystArea,				METH_VARARGS,				0)
SCRIPT_METHOD_DECLARE("setViewFilter",				pySetViewFilter,				METH_VARARGS,				0)
SCRIPT_METHOD_DECLARE("getViewFilter",				pyGetViewFilter,				METH_VARARGS,				0)
SCRIPT_METHOD_DECLARE("isReal",						pyIsReal,						METH_VARARGS,				0)	
SCRIPT_METHOD_DECLARE("addProximity",				pyAddProximity,					METH_VARARGS,				0)
SCRIPT_METHOD_DECLARE("addYawRotator",				pyAddYawRotator,				METH_VARARGS,				0)
SCRIPT_METHOD_DECLARE("clientEntity",				pyClientEntity,					METH_VARARGS,				0)
SCRIPT_METHOD_DECLARE("cancelController",			pyCancelController,				METH_VARARGS,				0)
SCRIPT_METHOD_DECLARE("canNavigate",				pycanNavigate,					METH_VARARGS,				0)
SCRIPT_METHOD_DECLARE("navigatePathPoints",			pyNavigatePathPoints,			METH_VARARGS,				0)
SCRIPT_METHOD_DECLARE("navigate",					pyNavigate,						METH_VARARGS,				0)
SCRIPT_METHOD_DECLARE("navigateToDetour",		pyNavigateToDetour,				METH_VARARGS,				0)
SCRIPT_METHOD_DECLARE("setNavigationBlockCollider", pySetNavigationBlockCollider, METH_VARARGS, 0)
SCRIPT_METHOD_DECLARE("setNavigationAvoidCollider", pySetNavigationAvoidCollider, METH_VARARGS, 0)
SCRIPT_METHOD_DECLARE("clearNavigationCollider", pyClearNavigationCollider, METH_NOARGS, 0)
SCRIPT_METHOD_DECLARE("getRandomPoints",			pyGetRandomPoints,				METH_VARARGS,				0)
SCRIPT_METHOD_DECLARE("moveToPoint",				pyMoveToPoint,					METH_VARARGS,				0)
SCRIPT_METHOD_DECLARE("moveToEntity",				pyMoveToEntity,					METH_VARARGS,				0)
SCRIPT_METHOD_DECLARE("accelerate",					pyAccelerate,					METH_VARARGS,				0)
SCRIPT_METHOD_DECLARE("entitiesInRange",			pyEntitiesInRange,				METH_VARARGS,				0)
SCRIPT_METHOD_DECLARE("entitiesInView",				pyEntitiesInView,				METH_VARARGS,				0)
SCRIPT_METHOD_DECLARE("teleport",					pyTeleport,						METH_VARARGS,				0)
SCRIPT_METHOD_DECLARE("destroySpace",				pyDestroySpace,					METH_VARARGS,				0)
SCRIPT_METHOD_DECLARE("debugView",					pyDebugView,					METH_VARARGS,				0)
SCRIPT_METHOD_DECLARE("getWitnesses",				pyGetWitnesses,					METH_VARARGS,				0)
ENTITY_METHOD_DECLARE_END()

SCRIPT_MEMBER_DECLARE_BEGIN(Entity)
SCRIPT_MEMBER_DECLARE_END()

ENTITY_GETSET_DECLARE_BEGIN(Entity)
SCRIPT_GET_DECLARE("base",							pyGetBaseEntityCall,			0,							0)
SCRIPT_GET_DECLARE("client",						pyGetClientEntityCall,			0,							0)
SCRIPT_GET_DECLARE("allClients",					pyGetAllClients,				0,							0)
SCRIPT_GET_DECLARE("otherClients",					pyGetOtherClients,				0,							0)
SCRIPT_GET_DECLARE("isWitnessed",					pyIsWitnessed,					0,							0)
SCRIPT_GET_DECLARE("hasWitness",					pyHasWitness,					0,							0)
SCRIPT_GET_DECLARE("isOnGround",					pyGetIsOnGround,				0,							0)
SCRIPT_GET_DECLARE("spaceID",						pyGetSpaceID,					0,							0)
SCRIPT_GETSET_DECLARE("layer",						pyGetLayer,						pySetLayer,					0,		0)
SCRIPT_GET_DECLARE("navigationColliderMode", pyGetNavigationColliderMode, 0, 0)
SCRIPT_GETSET_DECLARE("position",					pyGetPosition,					pySetPosition,				0,		0)
SCRIPT_GETSET_DECLARE("direction",					pyGetDirection,					pySetDirection,				0,		0)
SCRIPT_GETSET_DECLARE("topSpeed",					pyGetTopSpeed,					pySetTopSpeed,				0,		0)
SCRIPT_GETSET_DECLARE("topSpeedY",					pyGetTopSpeedY,					pySetTopSpeedY,				0,		0)
SCRIPT_GETSET_DECLARE("controlledBy",				pyGetControlledBy,				pySetControlledBy,			0,		0)
SCRIPT_GETSET_DECLARE("volatileInfo",				pyGetVolatileinfo,				pySetVolatileinfo,			0,		0)
ENTITY_GETSET_DECLARE_END()
BASE_SCRIPT_INIT(Entity, 0, 0, 0, 0, 0)	

Entity::BufferedScriptCallArray Entity::_scriptCallbacksBuffer;
int32 Entity::_scriptCallbacksBufferCount = 0;
int32 Entity::_scriptCallbacksBufferNum = 0;

//-------------------------------------------------------------------------------------
int Entity::setUndeclaredScriptAttribute(PyObject* attr, PyObject* value)
{
	const int result = ScriptObject::onScriptSetAttribute(attr, value);
	if (result != 0 || !Cellapp::getSingleton().spacePartitioningEnabled() ||
		!isReal() || isDestroyed() || !pScriptModule_)
		return result;

	Py_ssize_t length = 0;
	const char* utf8 = PyUnicode_AsUTF8AndSize(attr, &length);
	if (!utf8)
	{
		PyErr_Clear();
		return result;
	}

	const std::string_view name(utf8, length);
	if (pScriptModule_->isTempProperty(name))
		return result;

	// 直接查找描述符，避免为了诊断再次执行脚本的 getter。
	PyObject* descriptor = _PyType_Lookup(Py_TYPE(this), attr);
	if ((descriptor && PyDescr_IsData(descriptor)) || _PyType_Lookup(Entity::getScriptType(), attr))
		return result;

	const std::string_view diagnosticName = name.substr(0, 128);
	if (pScriptModule_->markUndeclaredPropertyWarning(diagnosticName))
	{
		WARNING_MSG(fmt::format("Entity::setUndeclaredScriptAttribute: {}.{:?} is not declared in <Properties> "
			"or <TempProperties>; it will not be transferred between Cells (entityID={}).\n",
			pScriptModule_->getName(), diagnosticName, id()));
	}
	return result;
}

//-------------------------------------------------------------------------------------
Entity::Entity(ENTITY_ID id, const ScriptDefModule* pScriptModule,
	PyTypeObject* pyType, bool isInitialised) :
ScriptObject(pyType, isInitialised),
ENTITY_CONSTRUCTION(Entity),
clientEntityCall_(NULL),
baseEntityCall_(NULL),
realCell_(0),
ghostCell_(0),
routingEpoch_(1),
migrationRelayCell_(0),
lastpos_(),
position_(),
pPyPosition_(NULL),
direction_(),
pPyDirection_(NULL),
posChangedTime_(0),
dirChangedTime_(0),
isSpace_(false),
isOnGround_(false),
isOnNavigate_(false),
topSpeed_(-0.1f),
topSpeedY_(-0.1f),
lastTopSpeedCheckTick_(g_kbetime),
accumulatedMoveForTick_(),
topSpeedCheckInitialized_(false),
topSpeedAllowance_(0.f),
topSpeedYAllowance_(0.f),
topSpeedWindowAccumDist_(0.f),
topSpeedWindowAccumDistY_(0.f),
topSpeedWindowTickCount_(0),
witnesses_(),
witnesses_count_(0),
witnessesVolatilePendingCount_(0),
pendingViewRadius_(0.0f),
pendingViewHysteresisArea_(0.0f),
pendingViewRadiusSet_(false),
pWitness_(NULL),
allClients_(new AllClients(pScriptModule, id, false)),
otherClients_(new AllClients(pScriptModule, id, true)),
pEntityCoordinateNode_(NULL),
pControllers_(new Controllers(id)),
pyPositionChangedCallback_(),
pyDirectionChangedCallback_(),
layer_(0),
pCustomVolatileinfo_(NULL)
{
	setDirty();

	pyPositionChangedCallback_ = std::bind(&Entity::onPyPositionChanged, this);
	pyDirectionChangedCallback_ = std::bind(&Entity::onPyDirectionChanged, this);
	pPyPosition_ = new script::ScriptVector3(&position(), &pyPositionChangedCallback_);
	pPyDirection_ = new script::ScriptVector3(&direction().dir, &pyDirectionChangedCallback_);

	ENTITY_INIT_PROPERTYS(Entity);

	if(g_kbeSrvConfig.getCellApp().use_coordinate_system)
	{
		pEntityCoordinateNode_ = new EntityCoordinateNode(this);
	}

	script::PyGC::incTracing("Entity");
}

//-------------------------------------------------------------------------------------
Entity::~Entity()
{
	ENTITY_DECONSTRUCTION(Entity);

	S_RELEASE(pCustomVolatileinfo_);

	S_RELEASE(clientEntityCall_);
	S_RELEASE(baseEntityCall_);
	S_RELEASE(allClients_);
	S_RELEASE(otherClients_);
	
	KBE_ASSERT(pWitness_ == NULL);

	SAFE_RELEASE(pControllers_);
	KBE_ASSERT(pEntityCoordinateNode_ == NULL);

	Py_DECREF(pPyPosition_);
	pPyPosition_ = NULL;
	
	Py_DECREF(pPyDirection_);
	pPyDirection_ = NULL;

	if(Cellapp::getSingleton().pEntities())
		Cellapp::getSingleton().pEntities()->pGetbages()->erase(id());

	script::PyGC::decTracing("Entity");
}	

//-------------------------------------------------------------------------------------
PyObject* Entity::__py_pyRegisterEvent(PyObject* self, PyObject* args)
{
	return EntityEvents::pyRegister(self, args);
}

//-------------------------------------------------------------------------------------
PyObject* Entity::__py_pyDeregisterEvent(PyObject* self, PyObject* args)
{
	return EntityEvents::pyDeregister(self, args);
}

//-------------------------------------------------------------------------------------
PyObject* Entity::__py_pyFireEvent(PyObject* self, PyObject* args)
{
	return EntityEvents::pyFire(self, args);
}

//-------------------------------------------------------------------------------------
void Entity::onInitializeScript()
{
	// Cell 实体当前无需额外初始化；该钩子保证组件完成 owner 绑定后再扩展空间逻辑。
	// Cell entities currently need no extra work; this hook allows space logic to extend only after component owners are bound.
}

//-------------------------------------------------------------------------------------
void Entity::installCoordinateNodes(CoordinateSystem* pCoordinateSystem)
{
	auto* node = pEntityCoordinateNode();
	if (g_kbeSrvConfig.getCellApp().use_coordinate_system && node && !node->pCoordinateSystem())
	{
		pCoordinateSystem->insert(node);
		installServerView();
	}
}

//-------------------------------------------------------------------------------------
void Entity::uninstallCoordinateNodes(CoordinateSystem* pCoordinateSystem)
{
	if (g_kbeSrvConfig.getCellApp().use_coordinate_system &&
		pEntityCoordinateNode() && pEntityCoordinateNode()->pCoordinateSystem() == pCoordinateSystem)
	{
		serverView_.reset();
		pCoordinateSystem->remove((KBEngine::CoordinateNode*)pEntityCoordinateNode());
		pEntityCoordinateNode_ = new EntityCoordinateNode(this);
	}
}

//-------------------------------------------------------------------------------------
void Entity::onCoordinateNodesDestroy(EntityCoordinateNode* pEntityCoordinateNode)
{
	if (pEntityCoordinateNode_ == pEntityCoordinateNode)
		pEntityCoordinateNode_ = NULL;
}

//-------------------------------------------------------------------------------------
void Entity::onDestroy(bool callScript)
{
	Cellapp::getSingleton().forgetLocalTeleport(id());
	activatingRecovery_ = false;
	deferredRecoveryTeleport_.reset();
	handoffCopies_.reset();
	if(callScript && isReal())
	{
		SCOPED_PROFILE(SCRIPTCALL_PROFILE);
		SCRIPT_OBJECT_CALL_ARGS0(this, const_cast<char*>("onDestroy"), false);
		
		// 如果不通知脚本， 那么也不会产生这个回调
		// 通常销毁一个entity不通知脚本可能是迁移或者传送造成的
		if(baseEntityCall_ != NULL)
		{
			this->backupCellData();

			Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
			(*pBundle).newMessage(BaseappInterface::onLoseCell);
			(*pBundle) << id_;
			baseEntityCall_->sendCall(pBundle);
		}
	}

	// 绑定方法会反向持有 Entity，必须在最终 Py_DECREF 前断开事件引用环。
	// Bound methods retain the Entity, so break the event reference cycle before the final Py_DECREF.
	EntityEvents::clear(this);

	stopMove();

	// 解除控制者的引用
	S_RELEASE(controlledBy_);

	if(pWitness_)
	{
		pWitness_->detach(this);
		Witness::reclaimPoolObject(pWitness_);
		pWitness_ = NULL;
	}
	serverView_.reset();

	// 将entity从场景中剔除
	Space* space = Spaces::findSpace(this->spaceID());
	if(space)
	{
		space->removeEntity(this);
	}
	else
	{
		WARNING_MSG(fmt::format("{}::onDestroy(): {}, not found space({})!\n", 
			this->scriptName(), this->id(), spaceID()));
	}
	
	// 在进程强制关闭时这里可能不为0
	//KBE_ASSERT(spaceID() == 0);

	// Coordinate/AOI 离开通知可以排在 Entity 销毁之后。销毁路径必须同步拆除双方关系，
	// 否则 observer 仍会保留指向即将释放对象的 EntityRef。该清理是幂等的：已由
	// onLeaveView 完成的关系会直接跳过，仍活跃的关系通过 Witness::_onLeaveView 正常收口。
	// Coordinate/AOI leave notifications may trail Entity destruction. Synchronously detach both
	// sides so observers never retain EntityRefs to freed objects. The cleanup is idempotent: relations
	// already removed by onLeaveView are skipped, while live relations use Witness::_onLeaveView.
	if (witnesses_count_ > 0)
	{
		WITNESS_IDS witnesses_copy = witnesses_;
		WITNESS_IDS::iterator it = witnesses_copy.begin();
		for (; it != witnesses_copy.end(); ++it)
		{
			if (!entityInWitnessed(*it))
				continue;

			Entity* ent = Cellapp::getSingleton().findEntity(*it);

			if (ent && ent->pWitness())
			{
				EntityRef* pEntityRef = ent->pWitness()->getViewEntityRef(id());
				if (pEntityRef && pEntityRef->pEntity() == this)
				{
					ent->pWitness()->_onLeaveView(pEntityRef);
				}
			}

			// 缺失 observer 或半关系表示对端已先完成生命周期清理。只移除本地残留，
			// 避免在销毁中的 Entity 上触发脚本回调或制造二次错误日志。
			// A missing observer or half-relation means the peer already completed lifecycle cleanup.
			// Remove only the local residue without invoking script callbacks on a destroying Entity.
			if (entityInWitnessed(*it))
			{
				WITNESS_IDS::iterator relation = std::find(witnesses_.begin(), witnesses_.end(), *it);
				if (relation != witnesses_.end())
					witnesses_.erase(relation);

				witnesses_count_ = witnesses_.size();
			}
		}

		KBE_ASSERT(witnesses_.empty());
		witnesses_count_ = 0;
	}

	if (Cellapp::getSingleton().spacePartitioningEnabled())
		if (auto* timeout = Cellapp::getSingleton().pWitnessedTimeoutHandler())
			timeout->delWitnessed(this);

	pPyPosition_->onLoseRef();
	pPyDirection_->onLoseRef();

	SAFE_RELEASE(pEntityCoordinateNode_);
}

//-------------------------------------------------------------------------------------
PyObject* Entity::__py_pyDestroyEntity(PyObject* self, PyObject* args, PyObject * kwargs)
{
	Py_ssize_t currargsSize = PyTuple_Size(args);
	Entity* pobj = static_cast<Entity*>(self);

	if (pobj->isBoundaryGhost())
	{
		PyErr_SetString(PyExc_RuntimeError, "Cannot destroy a boundary Ghost from script.");
		return NULL;
	}

	if(pobj->initing())
	{
		PyErr_Format(PyExc_AssertionError,
			"%s::destroy(): %d initing, reject the request!\n",
			pobj->scriptName(), pobj->id());
		PyErr_PrintEx(0);
		return NULL;
	}
	else if (pobj->isDestroyed())
	{
		PyErr_Format(PyExc_AssertionError, "%s::destroy: %d is destroyed!\n",
			pobj->scriptName(), pobj->id());
		PyErr_PrintEx(0);
		return NULL;
	}
	else if(currargsSize > 0)
	{
		PyErr_Format(PyExc_AssertionError,
			"%s: args max require %d args, gived %d! is script(%s), id(%d)!\n",	
			__FUNCTION__, 0, currargsSize, pobj->scriptName(), pobj->id());
		PyErr_PrintEx(0);
		return NULL;
	}

	if (Cellapp::getSingleton().deferLocalTeleportDestroy(pobj->id()))
		S_Return;

	Space* pSpace = Spaces::findSpace(pobj->spaceID());
	if ((pobj->isReal() && pobj->hasFlags(ENTITY_FLAGS_TELEPORT_START)) ||
		(pobj->isSpace() && pSpace != NULL && pSpace->hasPendingMigrationEntities()))
	{
		if (pobj->destroyAfterCellHandoff_)
			S_Return;

		// 交接完成前目标必须存活，一次性定时器不会重试，由目标保留本轮销毁请求。
		if (pobj->isReal() && pobj->isCellHandoffTarget())
			pobj->destroyAfterCellHandoff_ = true;

		WARNING_MSG(fmt::format("{}::destroy: deferred entity {} while migration commit is pending.\n",
			pobj->scriptName(), pobj->id()));
		S_Return;
	}

	pobj->destroyEntity();

	S_Return;
}

//-------------------------------------------------------------------------------------
PyObject* Entity::pyDestroySpace()
{
	if(!isReal())
	{
		PyErr_Format(PyExc_AssertionError, "%s::destroySpace: not is real entity(%d).", 
			scriptName(), id());
		PyErr_PrintEx(0);
		return 0;
	}

	if (!hasFlags(ENTITY_FLAGS_DESTROYING) && this->isDestroyed())
	{
		PyErr_Format(PyExc_AssertionError, "%s::destroySpace: %d is destroyed!\n",
			scriptName(), id());		
		PyErr_PrintEx(0);
		return 0;
	}
	
	if(spaceID() == 0)
	{
		PyErr_Format(PyExc_TypeError, "%s::destroySpace: spaceID is 0.\n", scriptName());
		PyErr_PrintEx(0);
		S_Return;
	}

	Space* space = Spaces::findSpace(spaceID());
	if (space != NULL && space->hasManagedCell() && space->layout().owner != g_componentID)
	{
		PyErr_SetString(PyExc_RuntimeError, "Only the Space owner CellApp can request logical Space destruction.");
		return NULL;
	}
	destroySpace();
	S_Return;
}	

//-------------------------------------------------------------------------------------
void Entity::destroySpace()
{
	if(spaceID() == 0)
		return;

	Spaces::destroySpace(spaceID(), this->id());
}

//-------------------------------------------------------------------------------------
void Entity::onSpaceGone()
{
	SCOPED_PROFILE(SCRIPTCALL_PROFILE);
	CALL_ENTITY_AND_COMPONENTS_METHOD(this,
		SCRIPT_OBJECT_CALL_ARGS0(pyTempObj, const_cast<char*>("onSpaceGone"), false));
}

//-------------------------------------------------------------------------------------
PyObject* Entity::pyGetBaseEntityCall()
{ 
	EntityCall* entityCall = baseEntityCall();
	if(entityCall == NULL)
		S_Return;

	Py_INCREF(entityCall);
	return entityCall; 
}

//-------------------------------------------------------------------------------------
PyObject* Entity::pyGetControlledBy()
{
	EntityCall* entityCall = controlledBy();
	if(entityCall == NULL)
		S_Return;

	Py_INCREF(entityCall);
	return entityCall; 
}

//-------------------------------------------------------------------------------------
int Entity::pySetControlledBy(PyObject *value)
{
	if (isDestroyed())
	{
		PyErr_Format(PyExc_AssertionError, "%s: %d is destroyed!\n",		
			scriptName(), id());		
		PyErr_PrintEx(0);
		return 0;
	}

	if (!isReal())
	{
		PyErr_Format(PyExc_AssertionError, "%s::controlledBy: is not real entity(%d).",
			scriptName(), id());
		PyErr_PrintEx(0);
		return 0;
	}

	EntityCall* entityCall = NULL;

	if (value != Py_None)
	{
		if (!PyObject_TypeCheck(value, EntityCall::getScriptType()) || !((EntityCall *)value)->isBase())
		{
			PyErr_Format(PyExc_AssertionError, "%s: param must be base entity entityCall!\n",
				scriptName());
			PyErr_PrintEx(0);
			return 0;
		}

		entityCall = static_cast<EntityCall *>(value);

		// 如果看不见我，就不要控制我
		if (!entityInWitnessed(entityCall->id()) && entityCall->id() != id())
		{
			PyErr_Format(PyExc_AssertionError, "%s: entity '%d' can't witnessed me!\n",
				scriptName(), entityCall->id());
			PyErr_PrintEx(0);
			return 0;
		}

		Entity *ent = Cellapp::getSingleton().findEntity(entityCall->id());
		if (!ent || !ent->clientEntityCall())
		{
			PyErr_Format(PyExc_AssertionError, "%s: entity(%d) entityCall has no 'client' entityCall!\n",
				scriptName());
			PyErr_PrintEx(0);
			return 0;
		}
	}

	setControlledBy(entityCall);
	return 0;
}

bool Entity::setControlledBy(EntityCall* controllerBaseEntityCall)
{
	EntityCall *oldEntityCall = controlledBy();

	//  如果新旧的entityCall是同一个人，则不做任何更改
	if (oldEntityCall != NULL && controllerBaseEntityCall != NULL &&
		oldEntityCall->id() == controllerBaseEntityCall->id())
	{
		ERROR_MSG(fmt::format("Entity {0} is already a controller, don't repeat settings\n", oldEntityCall->id()));
		return false;
	}

	if (oldEntityCall != NULL)
	{
		// 如果旧的控制者是我自己的客户端，
		// 那就需要通知自己的客户端：你不能再控制你自己了，也就是你被其它人控制了
		if (oldEntityCall->id() == id())
			sendControlledByStatusMessage(oldEntityCall, 1);

		// 如果旧的控制者也是我的观察者之一，那就表示它的客户端能看到我，
		// 所以，需要通知旧的客户端：你不能再控制某人的位移了
		else if (entityInWitnessed(oldEntityCall->id()))
			sendControlledByStatusMessage(oldEntityCall, 0);

		if (controllerBaseEntityCall != NULL)
		{
			controlledBy(controllerBaseEntityCall);

			// 如果是恢复自我控制，那么需要通知我的客户端：没有人控制你了
			if (controllerBaseEntityCall->id() == id())
			{
				KBE_ASSERT(clientEntityCall_);
				sendControlledByStatusMessage(controllerBaseEntityCall, 0);
			}

			// 如果是别人接手了控制，那么只需要通知接手者即可，
			//     ——因为之前自己还是被别人控制着的，所以不需要另行通知，
			// 所以，通知接手的控制者：你控制了谁
			else
			{
				sendControlledByStatusMessage(controllerBaseEntityCall, 1);
			}

		}
		else  // NULL表示交由系统控制，所以不需要通知其他人
		{
			controlledBy(NULL);
		}
	}
	else if (controllerBaseEntityCall != NULL)
	{
		controlledBy(controllerBaseEntityCall);
		
		// 既然有新的控制者了，系统的移动行为也就必须停止了
		stopMove();
		
		// 如果是恢复自我控制，那么需要通知我的客户端：没有人控制你了
		if (controllerBaseEntityCall->id() == id())
		{
			KBE_ASSERT(clientEntityCall_);
			sendControlledByStatusMessage(controllerBaseEntityCall, 0);
		}

		// 如果是别人接手了控制，那么只需要通知接手者即可，
		//     ——因为之前自己还是被别人控制着的，所以不需要另行通知，
		// 所以，通知接手的控制者：你控制了谁
		else
		{
			sendControlledByStatusMessage(controllerBaseEntityCall, 1);
		}
	}

	return true;
}

void Entity::sendControlledByStatusMessage(EntityCall* baseEntityCall, int8 isControlled)
{
	KBE_ASSERT(baseEntityCall);

	Network::Channel* pChannel = NULL;

	PyObject* clientMB = PyObject_GetAttrString(baseEntityCall, "client");
	if (clientMB != Py_None)
	{
		pChannel = (static_cast<EntityCall*>(clientMB))->getChannel();
	}

	Py_DECREF(clientMB);

	if (!pChannel)
		return;

	Network::Bundle* pSendBundle = Network::Bundle::ObjPool().createObject(OBJECTPOOL_POINT);
	Network::Bundle* pForwardBundle = Network::Bundle::ObjPool().createObject(OBJECTPOOL_POINT);

	(*pForwardBundle).newMessage(ClientInterface::onControlEntity);
	(*pForwardBundle) << id();
	(*pForwardBundle) << isControlled;

	NETWORK_ENTITY_MESSAGE_FORWARD_CLIENT(baseEntityCall->id(), (*pSendBundle), (*pForwardBundle));
	pChannel->send(pSendBundle);
	Network::Bundle::ObjPool().reclaimObject(pForwardBundle);
}

//-------------------------------------------------------------------------------------
PyObject* Entity::pyGetClientEntityCall()
{ 
	EntityCall* entityCall = clientEntityCall();
	if(entityCall == NULL)
		S_Return;

	Py_INCREF(entityCall);
	return entityCall; 
}

//-------------------------------------------------------------------------------------
PyObject* Entity::pyGetAllClients()
{ 
	AllClients* clients = allClients();
	if(clients == NULL)
		S_Return;

	Py_INCREF(clients);
	return clients; 
}

//-------------------------------------------------------------------------------------
PyObject* Entity::pyGetOtherClients()
{ 
	AllClients* clients = otherClients();
	if(clients == NULL)
		S_Return;

	Py_INCREF(clients);
	return clients; 
}

//-------------------------------------------------------------------------------------
PyObject* Entity::pyGetIsOnGround()
{ 
	return PyBool_FromLong(isOnGround());
}

//-------------------------------------------------------------------------------------
int Entity::pySetTopSpeedY(PyObject *value)
{
	topSpeedY(float(PyFloat_AsDouble(value)) / g_kbeSrvConfig.gameUpdateHertz()); 
	return 0; 
};

//-------------------------------------------------------------------------------------
PyObject* Entity::pyGetTopSpeedY()
{ 
	return PyFloat_FromDouble(topSpeedY() * g_kbeSrvConfig.gameUpdateHertz()); 
}

//-------------------------------------------------------------------------------------
PyObject* Entity::pyGetTopSpeed()
{ 
	return PyFloat_FromDouble(topSpeed() * g_kbeSrvConfig.gameUpdateHertz()); 
}

//-------------------------------------------------------------------------------------
int Entity::pySetTopSpeed(PyObject *value)
{ 
	topSpeed(float(PyFloat_AsDouble(value)) / g_kbeSrvConfig.gameUpdateHertz()); 
	return 0; 
}

//-------------------------------------------------------------------------------------
PyObject* Entity::onScriptGetAttribute(PyObject* attr)
{
	DEBUG_OP_ATTRIBUTE("get", attr)

	// 如果是ghost调用def方法则需要rpc调用。
	if(!isReal())
	{
		const char* ccattr = PyUnicode_AsUTF8AndSize(attr, NULL);
		MethodDescription* pMethodDescription = const_cast<ScriptDefModule*>(pScriptModule())->findCellMethodDescription(ccattr);
		
		if(pMethodDescription)
		{
			return new RealEntityMethod(NULL, pMethodDescription, this);
		}
	}
	else
	{
	}
	
	return ScriptObject::onScriptGetAttribute(attr);
}	

//-------------------------------------------------------------------------------------
void Entity::onDefDataChanged(EntityComponent* pEntityComponent,
	const PropertyDescription* propertyDescription, PyObject* pyData)
{
	onDefDataChangedImpl(pEntityComponent, propertyDescription, pyData, false);
}

//-------------------------------------------------------------------------------------
void Entity::onDefDataChangedImpl(EntityComponent* pEntityComponent,
	const PropertyDescription* propertyDescription, PyObject* pyData, bool fromBoundaryGhost)
{
	// 如果不是一个realEntity或者在初始化则不理会
	if((!isReal() && !fromBoundaryGhost) || initing())
		return;

	if(!fromBoundaryGhost && propertyDescription->isPersistent())
		setDirty();

	ENTITY_PROPERTY_UID componentPropertyUID = 0;
	int8 componentPropertyAliasID = 0;
	if(pEntityComponent)
	{
		PropertyDescription* pComponentPropertyDescription = pEntityComponent->pPropertyDescription();
		if(!pComponentPropertyDescription)
		{
			ERROR_MSG(fmt::format("{}::onDefDataChanged: EntityComponent({}) has no parent property description!\n",
				pScriptModule_->getName(), pEntityComponent->pComponentScriptDefModuleDescrs()->getName()));
			return;
		}

		// 2.8 属性更新协议用父属性标识组件，普通实体属性的父标识保持为零。
		// The 2.8 property-update protocol identifies components by their parent property; direct entity properties keep parent zero.
		componentPropertyUID = pComponentPropertyDescription->getUType();
		componentPropertyAliasID = pComponentPropertyDescription->aliasIDAsUint8();
	}

	uint32 flags = propertyDescription->getFlags();
	if (!fromBoundaryGhost && (flags & ENTITY_BROADCAST_CELL_FLAGS) != 0 &&
		propertyDescription->getDataType()->type() != DATA_TYPE_ENTITY_COMPONENT &&
		(pEntityComponent || pScriptModule_->findCellPropertyDescription(propertyDescription->getUType()) == propertyDescription) &&
		Cellapp::getSingleton().spacePartitioningEnabled())
	{
		auto* space = Spaces::findSpace(spaceID());
		if (space && space->boundaryGhosts().hasCopies(id()))
		{
			const auto previousContext = EntityDef::context();
			EntityDef::context().currComponentType = CELLAPP_TYPE;
			EntityDef::context().currEntityID = id();
			try
			{
				MemoryStream state;
				state << componentPropertyUID << propertyDescription->getUType();
				propertyDescription->getDataType()->addToStream(&state, pyData);
				space->boundaryGhosts().property(*space, *this, state);
			}
			catch (const MemoryStreamWriteOverflow&)
			{
				WARNING_MSG(fmt::format("Entity::onDefDataChanged: boundary Ghost property is too large, entity={}.\n", id()));
			}
			EntityDef::context() = previousContext;
		}
	}

	if (fromBoundaryGhost && (flags & ENTITY_BROADCAST_OTHER_CLIENT_FLAGS) == 0)
		return;

	// 首先创建一个需要广播的模板流
	MemoryStream* mstream = MemoryStream::createPoolObject(OBJECTPOOL_POINT);

	// 面向客户端的组件流只能包含 Client 域字段，避免把服务端私有数据写入网络包。
	// Component streams sent to clients must contain only Client-domain fields, never server-private data.
	COMPONENT_TYPE previousComponentType = EntityDef::context().currComponentType;
	EntityDef::context().currComponentType = CLIENT_TYPE;
	propertyDescription->getDataType()->addToStream(mstream, pyData);
	EntityDef::context().currComponentType = previousComponentType;

	// 判断是否需要广播给其他的cellapp, 这还需一个前提是entity必须拥有ghost实体
	// 只有在cell边界一定范围内的entity才拥有ghost实体, 或者在跳转space时也会短暂的置为ghost状态
	if(!fromBoundaryGhost && (flags & ENTITY_BROADCAST_CELL_FLAGS) > 0 && hasGhost())
	{
		GhostManager* gm = Cellapp::getSingleton().pGhostManager();
		if(gm)
		{
			Network::Bundle* pForwardBundle = gm->createSendBundle(ghostCell());
			(*pForwardBundle).newMessage(CellappInterface::onUpdateGhostPropertys);
			(*pForwardBundle) << id();
			(*pForwardBundle) << componentPropertyUID;
			(*pForwardBundle) << propertyDescription->getUType();

			if(propertyDescription->getDataType()->type() == DATA_TYPE_ENTITY_COMPONENT)
			{
				// Ghost 需要服务器域的完整组件数据，不能复用上面的 Client 域序列化结果。
				// Ghosts require complete server-domain component data and cannot reuse the Client-domain stream above.
				MemoryStream* serverStream = MemoryStream::createPoolObject(OBJECTPOOL_POINT);
				EntityDef::context().currComponentType = g_componentType;
				propertyDescription->getDataType()->addToStream(serverStream, pyData);
				EntityDef::context().currComponentType = previousComponentType;
				pForwardBundle->append(*serverStream);
				MemoryStream::reclaimPoolObject(serverStream);
			}
			else
			{
				pForwardBundle->append(*mstream);
			}

			// 记录这个事件产生的数据量大小
			g_publicCellEventHistoryStats.trackEvent(scriptName(), 
				propertyDescription->getName(), 
				pForwardBundle->currMsgLength());

			gm->pushMessage(ghostCell(), pForwardBundle);
		}
	}
	
	if((flags & ENTITY_BROADCAST_OTHER_CLIENT_FLAGS) > 0)
	{
		DETAIL_TYPE propertyDetailLevel = propertyDescription->getDetailLevel();

		WITNESS_IDS::iterator witer = witnesses_.begin();
		for(; witer != witnesses_.end(); ++witer)
		{
			Entity* pEntity = Cellapp::getSingleton().findEntity((*witer));
			if(pEntity == NULL || pEntity->pWitness() == NULL)
				continue;

			EntityCall* clientEntityCall = pEntity->clientEntityCall();
			if(clientEntityCall == NULL)
				continue;

			Network::Channel* pChannel = clientEntityCall->getChannel();
			if(pChannel == NULL)
				continue;

			Witness* pTargetWitness = pEntity->pWitness();
			EntityRef* pEntityRef = pTargetWitness->getViewEntityRef(id());
			if (!pEntityRef || pEntityRef->pEntity() != this || pEntityRef->flags() != ENTITYREF_FLAG_NORMAL)
				continue;

			// Ghost 已应用增量；如果还欠一次完整补发，就用包含新值的快照代替这条增量。
			if (fromBoundaryGhost && pTargetWitness->sendPendingBoundaryGhostSnapshotForProperty(
				*pEntityRef, *propertyDescription, componentPropertyUID))
				continue;

			if(pScriptModule_->getDetailLevel().isVisible(propertyDetailLevel, pEntityRef->detailLevel()))
			{
				Network::Bundle* pSendBundle = pChannel->createSendBundle();
				NETWORK_ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pEntity->id(), (*pSendBundle));
				
				int ialiasID = -1;
				const Network::MessageHandler& msgHandler = pEntity->pWitness()->getViewEntityMessageHandler(ClientInterface::onUpdatePropertys, 
					ClientInterface::onUpdatePropertysOptimized, id(), ialiasID);
				
				ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pSendBundle, msgHandler, viewEntityMessage);
				
				if(ialiasID != -1)
				{
					KBE_ASSERT(msgHandler.msgID == ClientInterface::onUpdatePropertysOptimized.msgID);
					(*pSendBundle)  << (uint8)ialiasID;
				}
				else
				{
					KBE_ASSERT(msgHandler.msgID == ClientInterface::onUpdatePropertys.msgID);
					(*pSendBundle)  << id();
				}
				
				if(pScriptModule_->usePropertyDescrAlias())
				{
					(*pSendBundle) << componentPropertyAliasID;
					(*pSendBundle) << propertyDescription->aliasIDAsUint8();
				}
				else
				{
					(*pSendBundle) << componentPropertyUID;
					(*pSendBundle) << propertyDescription->getUType();
				}

				pSendBundle->append(*mstream);
				
				// 记录这个事件产生的数据量大小
				g_publicClientEventHistoryStats.trackEvent(scriptName(), 
					propertyDescription->getName(), 
					pSendBundle->currMsgLength());

				ENTITY_MESSAGE_FORWARD_CLIENT_END(pSendBundle, msgHandler, viewEntityMessage);

				pEntity->pWitness()->sendToClient(ClientInterface::onUpdatePropertysOptimized, pSendBundle);
			}
		}
	}

	// 判断这个属性是否还需要广播给自己的客户端
	if((flags & ENTITY_BROADCAST_OWN_CLIENT_FLAGS) > 0 && clientEntityCall_ != NULL && pWitness_)
	{
		Network::Bundle* pSendBundle = NULL;
		
		Network::Channel* pChannel = pWitness_->pChannel();
		if(!pChannel)
			pSendBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
		else
			pSendBundle = pChannel->createSendBundle();
		
		NETWORK_ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(id(), (*pSendBundle));
		
		ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pSendBundle, ClientInterface::onUpdatePropertys, updatePropertys);
		(*pSendBundle) << id();

		if(pScriptModule_->usePropertyDescrAlias())
		{
			(*pSendBundle) << componentPropertyAliasID;
			(*pSendBundle) << propertyDescription->aliasIDAsUint8();
		}
		else
		{
			(*pSendBundle) << componentPropertyUID;
			(*pSendBundle) << propertyDescription->getUType();
		}

		pSendBundle->append(*mstream);
		
		// 记录这个事件产生的数据量大小
		if((flags & ENTITY_BROADCAST_OTHER_CLIENT_FLAGS) <= 0)
		{
			g_privateClientEventHistoryStats.trackEvent(scriptName(), 
				propertyDescription->getName(), 
				pSendBundle->currMsgLength());
		}

		ENTITY_MESSAGE_FORWARD_CLIENT_END(pSendBundle, ClientInterface::onUpdatePropertys, updatePropertys);

		pWitness_->sendToClient(ClientInterface::onUpdatePropertys, pSendBundle);
	}

	MemoryStream::reclaimPoolObject(mstream);
}

//-------------------------------------------------------------------------------------
uint32 Entity::addOtherClientDataToStreamByDetailRange(MemoryStream* pStream,
	DETAIL_TYPE minimumDetailLevel, DETAIL_TYPE maximumDetailLevel,
	const PropertyDescription* pLastProperty, ENTITY_PROPERTY_UID lastPropertyParentUID)
{
	if(pStream == NULL || minimumDetailLevel > maximumDetailLevel ||
		maximumDetailLevel >= DETAIL_LEVEL_COUNT)
	{
		return 0;
	}

	const COMPONENT_TYPE previousComponentType = EntityDef::context().currComponentType;
	const ENTITY_ID previousEntityID = EntityDef::context().currEntityID;
	EntityDef::context().currComponentType = CLIENT_TYPE;
	EntityDef::context().currEntityID = id();

	PyObject* pydict = PyObject_GetAttrString(this, "__dict__");
	if(pydict == NULL)
	{
		SCRIPT_ERROR_CHECK();
		EntityDef::context().currComponentType = previousComponentType;
		EntityDef::context().currEntityID = previousEntityID;
		return 0;
	}

	const bool useAliasID = pScriptModule_->usePropertyDescrAlias();
	auto writePropertyHeader = [pStream, useAliasID](const PropertyDescription* pParent,
		const PropertyDescription* pProperty)
	{
		if(useAliasID)
		{
			(*pStream) << static_cast<uint8>(pParent ? pParent->aliasIDAsUint8() : 0);
			(*pStream) << pProperty->aliasIDAsUint8();
		}
		else
		{
			(*pStream) << static_cast<ENTITY_PROPERTY_UID>(pParent ? pParent->getUType() : 0);
			(*pStream) << pProperty->getUType();
		}
	};

	uint32 propertyCount = 0;
	PyObjectPtr lastValue;
	const PropertyDescription* pLastPropertyParent = NULL;
	ScriptDefModule::PROPERTYDESCRIPTION_MAP& propertyDescrs =
		pScriptModule_->getClientPropertyDescriptions();
	for(ScriptDefModule::PROPERTYDESCRIPTION_MAP::const_iterator iter = propertyDescrs.begin();
		iter != propertyDescrs.end(); ++iter)
	{
		PropertyDescription* pProperty = iter->second;
		if((pProperty->getFlags() & ENTITY_BROADCAST_OTHER_CLIENT_FLAGS) == 0)
			continue;

		PyObject* pyValue = PyDict_GetItemString(pydict, pProperty->getName());
		if(pyValue == NULL)
			continue;

		if(pProperty->getDataType()->type() != DATA_TYPE_ENTITY_COMPONENT)
		{
			const DETAIL_TYPE detailLevel = pProperty->getDetailLevel();
			if(detailLevel < minimumDetailLevel || detailLevel > maximumDetailLevel)
				continue;

			if (pProperty == pLastProperty && lastPropertyParentUID == 0)
			{
				lastValue = PyObjectPtr(pyValue);
				continue;
			}

			writePropertyHeader(NULL, pProperty);
			pProperty->getDataType()->addToStream(pStream, pyValue);
			++propertyCount;
			continue;
		}

		// 组件只补发落入新可见等级的子属性，不能整组件重发；否则会把 OWN_CLIENT
		// 字段和仍处于更近等级的字段一起带给其他客户端。
		// Components resend only newly visible child properties. Re-serializing the whole
		// component would also expose OWN_CLIENT and still-nearer fields to other clients.
		EntityComponentType* pComponentType =
			static_cast<EntityComponentType*>(pProperty->getDataType());
		ScriptDefModule* pComponentModule = pComponentType->pScriptDefModule();
		for(DETAIL_TYPE detailLevel = minimumDetailLevel;
			detailLevel <= maximumDetailLevel; ++detailLevel)
		{
			ScriptDefModule::PROPERTYDESCRIPTION_MAP& childDescrs =
				pComponentModule->getCellPropertyDescriptionsByDetailLevel(detailLevel);
			for(ScriptDefModule::PROPERTYDESCRIPTION_MAP::const_iterator childIter = childDescrs.begin();
				childIter != childDescrs.end(); ++childIter)
			{
				PropertyDescription* pChildProperty = childIter->second;
				if((pChildProperty->getFlags() & ENTITY_BROADCAST_OTHER_CLIENT_FLAGS) == 0)
					continue;

				PyObject* pyChildValue = PyObject_GetAttrString(pyValue, pChildProperty->getName());
				if(pyChildValue == NULL)
				{
					SCRIPT_ERROR_CHECK();
					continue;
				}

				if (pChildProperty == pLastProperty && pProperty->getUType() == lastPropertyParentUID)
				{
					pLastPropertyParent = pProperty;
					lastValue = PyObjectPtr(pyChildValue, PyObjectPtr::STEAL_REF);
					continue;
				}

				writePropertyHeader(pProperty, pChildProperty);
				pChildProperty->getDataType()->addToStream(pStream, pyChildValue);
				Py_DECREF(pyChildValue);
				++propertyCount;
			}
		}
	}

	// 客户端逐字段应用并立即执行回调。让触发补发的属性最后生效，回调才能读到其余可见属性的新值。
	if (lastValue.get())
	{
		writePropertyHeader(pLastPropertyParent, pLastProperty);
		pLastProperty->getDataType()->addToStream(pStream, lastValue.get());
		++propertyCount;
	}

	Py_DECREF(pydict);
	EntityDef::context().currComponentType = previousComponentType;
	EntityDef::context().currEntityID = previousEntityID;
	return propertyCount;
}

//-------------------------------------------------------------------------------------
void Entity::onRemoteMethodCall(Network::Channel* pChannel, MemoryStream& s)
{
	ScriptStageMetrics& stageMetrics = scriptStageMetrics();
	const bool sampleStages = stageMetrics.beginRpcCall();
	const uint64 lookupStart = sampleStages ? timestamp() : 0;

	// Nex 2.8 的 Cell RPC 与 Base RPC 使用同一双 UID 帧，避免实体方法与组件方法发生歧义。
	// Nex 2.8 Cell and Base RPCs share the same two-UID frame to disambiguate entity and component methods.
	ENTITY_PROPERTY_UID componentPropertyUID = 0;
	s >> componentPropertyUID;

	ENTITY_METHOD_UID utype = 0;
	s >> utype;

	ScriptDefModule* pCallScriptModule = pScriptModule_;
	PropertyDescription* pComponentPropertyDescription = NULL;
	if (componentPropertyUID > 0)
	{
		pComponentPropertyDescription = pScriptModule_->findCellPropertyDescription(componentPropertyUID);
		if (pComponentPropertyDescription == NULL ||
			pComponentPropertyDescription->getDataType()->type() != DATA_TYPE_ENTITY_COMPONENT)
		{
			ERROR_MSG(fmt::format("{}::onRemoteMethodCall: can't find EntityComponent({}), methodUID={}, callerID={}.\n",
				this->scriptName(), componentPropertyUID, utype, id_));
			s.done();
			return;
		}

		pCallScriptModule = static_cast<EntityComponentType*>(
			pComponentPropertyDescription->getDataType())->pScriptDefModule();
	}

	MethodDescription* pMethodDescription = pCallScriptModule->findCellMethodDescription(utype);

	if(pMethodDescription == NULL)
	{
		ERROR_MSG(fmt::format("{}::onRemoteMethodCall: can't find {}method, methodUID={}, callerID={}.\n",
			this->scriptName(), pComponentPropertyDescription ? "component " : "", utype, id_));

		s.done();
		return;
	}

	const uint64 lookupNanos = sampleStages ? scriptStageDurationNanos(lookupStart) : 0;
	onRemoteMethodCall_(pComponentPropertyDescription, pMethodDescription, id(), s,
		sampleStages, lookupNanos);
}

//-------------------------------------------------------------------------------------
void Entity::onRemoteCallMethodFromClient(Network::Channel* pChannel, ENTITY_ID srcEntityID, MemoryStream& s)
{
	ScriptStageMetrics& stageMetrics = scriptStageMetrics();
	const bool sampleStages = stageMetrics.beginRpcCall();
	const uint64 lookupStart = sampleStages ? timestamp() : 0;

	ENTITY_PROPERTY_UID componentPropertyUID = 0;
	s >> componentPropertyUID;

	ENTITY_METHOD_UID utype = 0;
	s >> utype;

	ScriptDefModule* pCallScriptModule = pScriptModule_;
	PropertyDescription* pComponentPropertyDescription = NULL;
	if (componentPropertyUID > 0)
	{
		pComponentPropertyDescription = pScriptModule_->findCellPropertyDescription(componentPropertyUID);
		if (pComponentPropertyDescription == NULL ||
			pComponentPropertyDescription->getDataType()->type() != DATA_TYPE_ENTITY_COMPONENT)
		{
			ERROR_MSG(fmt::format("{}::onRemoteCallMethodFromClient: can't find EntityComponent({}), methodUID={}, callerID={}.\n",
				this->scriptName(), componentPropertyUID, utype, srcEntityID));
			s.done();
			return;
		}

		pCallScriptModule = static_cast<EntityComponentType*>(
			pComponentPropertyDescription->getDataType())->pScriptDefModule();
	}

	MethodDescription* pMethodDescription = pCallScriptModule->findCellMethodDescription(utype);
	if(pMethodDescription)
	{
		if(!pMethodDescription->isExposed())
		{
			ERROR_MSG(fmt::format("{}::onRemoteCallMethodFromClient: {} is not exposed, entityID={}.\n",
				this->scriptName(), pMethodDescription->getName(), this->id()));

			s.done();
			return;
		}
	}
	else
	{
		ERROR_MSG(fmt::format("{}::onRemoteCallMethodFromClient: can't find {}method, methodUID={}, callerID={}.\n",
			this->scriptName(), pComponentPropertyDescription ? "component " : "", utype, id_));

		s.done();
		return;
	}

	const uint64 lookupNanos = sampleStages ? scriptStageDurationNanos(lookupStart) : 0;
	onRemoteMethodCall_(pComponentPropertyDescription, pMethodDescription, srcEntityID, s,
		sampleStages, lookupNanos);
}

//-------------------------------------------------------------------------------------
void Entity::onRemoteMethodCall_(PropertyDescription* pComponentPropertyDescription,
	MethodDescription* pMethodDescription, ENTITY_ID srcEntityID, MemoryStream& s,
	bool sampleStages, uint64 lookupNanos)
{
	SCOPED_PROFILE(SCRIPTCALL_PROFILE);

	if (isDestroyed())
	{
		ERROR_MSG(fmt::format("{}::onRemoteMethodCall: {} is destroyed!\n",
			scriptName(), id()));

		s.done();
		return;
	}

	if(pMethodDescription == NULL)
	{
		ERROR_MSG(fmt::format("{1}::onRemoteMethodCall: can't found method, callerID:{0}.\n",
			id_, this->scriptName()));

		return;
	}

	ScriptStageMetrics& stageMetrics = scriptStageMetrics();
	const char* handlerName = pMethodDescription->getName();
	stageMetrics.record(SCRIPT_STAGE_RPC_LOOKUP, lookupNanos, sampleStages, handlerName);

	if(g_debugEntity)
	{
		DEBUG_MSG(fmt::format("Entity::onRemoteMethodCall: {}, {}::{}{}(utype={}).\n",
			id_, this->scriptName(), pComponentPropertyDescription ? "component::" : "",
			pMethodDescription->getName(), pMethodDescription->getUType()));
	}

	pMethodDescription->currCallerID(srcEntityID);
	// 组件 RPC 参数必须关联真实调用方实体，避免流解码产生无 owner 的组件对象。
	// Component RPC arguments must bind to the real caller entity to avoid ownerless objects during stream decoding.
	EntityDef::context().currEntityID = srcEntityID;

	const uint64 pythonLookupStart = sampleStages ? timestamp() : 0;
	PyObject* pyCallObject = this;
	if (pComponentPropertyDescription)
	{
		pyCallObject = PyObject_GetAttrString(this, pComponentPropertyDescription->getName());
		if (pyCallObject == NULL)
		{
			stageMetrics.record(SCRIPT_STAGE_PYTHON_LOOKUP,
				sampleStages ? scriptStageDurationNanos(pythonLookupStart) : 0,
				sampleStages, handlerName);
			SCRIPT_ERROR_CHECK();
			s.done();
			return;
		}
	}

	PyObject* pyFunc = PyObject_GetAttrString(pyCallObject, const_cast<char*>
						(pMethodDescription->getName()));
	stageMetrics.record(SCRIPT_STAGE_PYTHON_LOOKUP,
		sampleStages ? scriptStageDurationNanos(pythonLookupStart) : 0,
		sampleStages, handlerName);
	uint64 cleanupStart = 0;

	if(pMethodDescription != NULL)
	{
		if(!pMethodDescription->isExposed() && pMethodDescription->getArgSize() == 0)
		{
			stageMetrics.record(SCRIPT_STAGE_ARGUMENT_DECODE, 0, sampleStages, handlerName);
			const uint64 pythonCallStart = sampleStages ? timestamp() : 0;
			pMethodDescription->call(pyFunc, NULL);
			stageMetrics.record(SCRIPT_STAGE_PYTHON_CALL,
				sampleStages ? scriptStageDurationNanos(pythonCallStart) : 0,
				sampleStages, handlerName);
			cleanupStart = sampleStages ? timestamp() : 0;
		}
		else
		{
			const uint64 decodeStart = sampleStages ? timestamp() : 0;
			PyObject* pyargs = pMethodDescription->createFromStream(&s);
			stageMetrics.record(SCRIPT_STAGE_ARGUMENT_DECODE,
				sampleStages ? scriptStageDurationNanos(decodeStart) : 0,
				sampleStages, handlerName);
			if(pyargs)
			{
				const uint64 pythonCallStart = sampleStages ? timestamp() : 0;
				pMethodDescription->call(pyFunc, pyargs);
				stageMetrics.record(SCRIPT_STAGE_PYTHON_CALL,
					sampleStages ? scriptStageDurationNanos(pythonCallStart) : 0,
					sampleStages, handlerName);
				cleanupStart = sampleStages ? timestamp() : 0;
				Py_XDECREF(pyargs);
			}
			else
			{
				SCRIPT_ERROR_CHECK();
				s.done();
			}
		}
	}
	else
	{
		s.done();
	}

	if (sampleStages && cleanupStart == 0)
		cleanupStart = timestamp();
	Py_XDECREF(pyFunc);
	if (pyCallObject != static_cast<PyObject*>(this))
		Py_DECREF(pyCallObject);

	SCRIPT_ERROR_CHECK();
	stageMetrics.record(SCRIPT_STAGE_CLEANUP,
		sampleStages ? scriptStageDurationNanos(cleanupStart) : 0,
		sampleStages, handlerName);
}

//-------------------------------------------------------------------------------------
void Entity::addCellDataToStream(COMPONENT_TYPE sendTo, uint32 flags, MemoryStream* mstream, bool useAliasID)
{
	EntityDef::context().currComponentType = g_componentType;
	addPositionAndDirectionToStream(*mstream, useAliasID);
	addCellPropertiesToStream(flags, mstream, useAliasID);
}

void Entity::addTeleportBackupToStream(MemoryStream& stream, const Position3D& pos, const Direction3D& dir)
{
	ADD_POSDIR_TO_STREAM(stream, pos, dir.dir);
	addCellPropertiesToStream(ENTITY_CELL_DATA_FLAGS, &stream, false);
}

void Entity::addCellPropertiesToStream(uint32 flags, MemoryStream* mstream, bool useAliasID)
{
	// Cell 实体属性流中的组件必须保留 Cell 域，sendTo 仅描述本次流的接收方。
	// Components in a Cell entity stream remain in the Cell domain; sendTo only identifies this stream's recipient.
	EntityDef::context().currComponentType = g_componentType;

	PyObjectPtr cellData(PyObject_GetAttrString(this, "__dict__"), PyObjectPtr::STEAL_REF);

	ScriptDefModule::PROPERTYDESCRIPTION_MAP& propertyDescrs =
					pScriptModule_->getCellPropertyDescriptions();

	ScriptDefModule::PROPERTYDESCRIPTION_MAP::const_iterator iter = propertyDescrs.begin();

	for(; iter != propertyDescrs.end(); ++iter)
	{
		PropertyDescription* propertyDescription = iter->second;
		if((flags & propertyDescription->getFlags()) > 0)
		{
			if(propertyDescription->getDataType()->type() == DATA_TYPE_ENTITY_COMPONENT)
			{
				EntityComponentType* pComponentType = static_cast<EntityComponentType*>(propertyDescription->getDataType());
				if(pComponentType->pScriptDefModule()->getPropertyDescrs().empty())
					continue;
			}

			// DEBUG_MSG(fmt::format("Entity::addCellDataToStream: {}.\n", propertyDescription->getName()));
			PyObject* pyVal = PyDict_GetItemString(cellData.get(), propertyDescription->getName());

			if(useAliasID && pScriptModule_->usePropertyDescrAlias())
			{
				(*mstream) << static_cast<uint8>(0);
				(*mstream) << propertyDescription->aliasIDAsUint8();
			}
			else
			{
				(*mstream) << static_cast<ENTITY_PROPERTY_UID>(0);
				(*mstream) << propertyDescription->getUType();
			}

			if(!propertyDescription->getDataType()->isSameType(pyVal))
			{
				ERROR_MSG(fmt::format("{}::addCellDataToStream: {}({}) not is ({})!\n", this->scriptName(), 
					propertyDescription->getName(), (pyVal ? pyVal->ob_type->tp_name : "unknown"), propertyDescription->getDataType()->getName()));
				
				PyObjectPtr defaultValue(propertyDescription->parseDefaultStr(""), PyObjectPtr::STEAL_REF);
				propertyDescription->addToStream(mstream, defaultValue.get());
			}
			else
			{
				propertyDescription->addToStream(mstream, pyVal);
			}

			if (PyErr_Occurred())
 			{	
				PyErr_PrintEx(0);
				DEBUG_MSG(fmt::format("{}::addCellDataToStream: {} error!\n", this->scriptName(),
					propertyDescription->getName()));
			}
		}
	}

	SCRIPT_ERROR_CHECK();
}

//-------------------------------------------------------------------------------------
void Entity::backupCellData()
{
	if (auto* channel = isReal() && baseEntityCall_ ? baseEntityCall_->getChannel() : nullptr)
		sendCellBackup(*channel);
}

bool Entity::sendCellBackup(Network::Channel& channel)
{
	AUTO_SCOPED_PROFILE("backup");
	EntityPtr held(this);
	if (channel.isDestroyed() || channel.condemn() != 0)
		return false;

	const auto space = spaceID();
	const auto epoch = routingEpoch();
	const bool destroying = isDestroyed();
	auto data = MemoryStream::createSmartPoolObj(OBJECTPOOL_POINT);
	auto* stream = data->get();
	try
	{
		addCellDataToStream(BASEAPP_TYPE, ENTITY_CELL_DATA_FLAGS, stream);
	}
	catch (const MemoryStreamWriteOverflow& err)
	{
		ERROR_MSG(fmt::format("{}::backupCellData({}): {}\n", scriptName(), id(), err.what()));
		return false;
	}
	if (!isReal() || (!destroying && isDestroyed()) || spaceID() != space || routingEpoch() != epoch ||
		channel.isDestroyed() || channel.condemn() != 0)
		return false;

	KBE_SHA1 sha;
	uint32 digest[5];
	sha.Input(stream->data(), stream->length());
	sha.Result(digest);

	// 摘要相同不代表新连接上的 Base 收到过数据；重连后的首份备份必须完整发送。
	const auto session = channel.sessionEpoch();
	const bool dataDirty = cellBackupSession_ != session || cellBackupSpace_ != space || cellBackupEpoch_ != epoch ||
		memcmp(persistentDigest_, digest, sizeof(persistentDigest_)) != 0;
	auto* bundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	bundle->newMessage(BaseappInterface::onBackupEntityCellData);
	(*bundle) << id() << space << static_cast<uint8>(dataDirty);
	if (dataDirty)
		bundle->append(stream);
	channel.send(bundle);
	SCRIPT_ERROR_CHECK();
	if (channel.isDestroyed() || channel.condemn() != 0)
		return false;
	if (dataDirty)
	{
		setDirty(digest);
		cellBackupSession_ = session;
		cellBackupSpace_ = space;
		cellBackupEpoch_ = epoch;
	}
	return true;
}

//-------------------------------------------------------------------------------------
void Entity::writeToDB(void*, void* extra1, void* extra2)
{
	int8 shouldAutoLoad = -1;
	if (extra1)
		shouldAutoLoad = *static_cast<int8*>(extra1);

	int dbInterfaceIndex = -1;

	if (extra2)
	{
		if (strlen(static_cast<char*>(extra2)) > 0)
		{
			DBInterfaceInfo* pDBInterfaceInfo = g_kbeSrvConfig.dbInterface(static_cast<char*>(extra2));
			if (pDBInterfaceInfo->isPure)
			{
				ERROR_MSG(fmt::format("Entity::writeToDB: dbInterface({}) is a pure database does not support Entity! "
					"kbengine[_defs].xml->dbmgr->databaseInterfaces->*->pure\n",
					static_cast<char*>(extra2)));

				return;
			}

			int fdbInterfaceIndex = pDBInterfaceInfo->index;
			if (fdbInterfaceIndex >= 0)
			{
				dbInterfaceIndex = fdbInterfaceIndex;
			}
			else
			{
				ERROR_MSG(fmt::format("Entity::writeToDB: not found dbInterface({})!\n",
					static_cast<char*>(extra2)));

				return;
			}
		}
	}

	archiveThroughBase(0, spaceID(), shouldAutoLoad, dbInterfaceIndex, nullptr);
}

void Entity::writeToDBFromBase(Network::Channel& channel, uint64 request, SPACE_ID space, int8 shouldAutoLoad)
{
	archiveThroughBase(request, space, shouldAutoLoad, -1, &channel);
}

void Entity::archiveThroughBase(uint64 request, SPACE_ID space, int8 shouldAutoLoad, int dbInterfaceIndex,
	Network::Channel* replyChannel)
{
	EntityPtr held(this);
	const auto epoch = routingEpoch();
	const auto current = [&]()
	{
		return !isDestroyed() && isReal() && baseEntityCall_ && space && spaceID() == space &&
			routingEpoch() == epoch && !hasFlags(ENTITY_FLAGS_TELEPORT_START);
	};
	MemoryStream::SmartPoolObjectPtr data;
	if (current())
	{
		onWriteToDB();
		if (current())
		{
			try
			{
				data = MemoryStream::createSmartPoolObj(OBJECTPOOL_POINT);
				addCellDataToStream(BASEAPP_TYPE, ENTITY_CELL_DATA_FLAGS, data->get());
			}
			catch (const MemoryStreamWriteOverflow& err)
			{
				ERROR_MSG(fmt::format("{}::archiveThroughBase({}): {}\n", scriptName(), id(), err.what()));
				data.reset();
			}
		}
	}
	if (!replyChannel && baseEntityCall_)
		replyChannel = baseEntityCall_->getChannel();
	const bool backedUp = data && data->get()->length() < MemoryStream::MAX_SIZE - CellArchive::Reply::HEADER_SIZE &&
		current();
	if (!replyChannel || replyChannel->isDestroyed() || replyChannel->condemn() != 0 || (!backedUp && !request))
		return;

	// 写库只使用本次回执内的快照，普通备份即使乱序也不能冒充这次写库的数据。
	auto* bundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	bundle->newMessage(BaseappInterface::onCellWriteToDBCompleted);
	CellArchive::Reply{id(), request, space, shouldAutoLoad,
		backedUp ? dbInterfaceIndex : CellArchive::BACKUP_FAILED}.write(*bundle);
	if (backedUp)
		bundle->append(data->get());
	replyChannel->send(bundle);
}

//-------------------------------------------------------------------------------------
void Entity::onWriteToDB()
{
	SCOPED_PROFILE(SCRIPTCALL_PROFILE);

	//DEBUG_MSG(fmt::format("{}::onWriteToDB(): {}.\n", 
	//	this->scriptName(), this->id()));

	CALL_ENTITY_AND_COMPONENTS_METHOD(this,
		SCRIPT_OBJECT_CALL_ARGS0(pyTempObj, const_cast<char*>("onWriteToDB"), GETERR));
}

//-------------------------------------------------------------------------------------
bool Entity::bufferOrExeCallback(const char* funcName, PyObject* funcArgs,
	bool notFoundIsOK, bool recordMigrationDispatchStages, bool finishHandoffAfterCallback)
{
	// 同 Space 交接后的源端只转发旧路由消息，不再执行拆除 AOI 或控制器产生的回调。
	if (isBoundaryGhost() || isCellHandoffSource())
	{
		Py_XDECREF(funcArgs);
		return false;
	}

	bool canBuffer = _scriptCallbacksBufferCount > 0;

	PyObject* pyCallable = PyObject_GetAttrString(this, const_cast<char*>(funcName));
	bool hasEntityCallable = pyCallable != NULL;

	if (!hasEntityCallable)
	{
		if (!notFoundIsOK)
		{
			ERROR_MSG(fmt::format("{}::bufferOrExeCallback({}): method({}) not found on entity!\n",
				scriptName(), id(), funcName));
		}

		PyErr_Clear();
	}

	if (canBuffer)
	{
		BufferedScriptCall* pBufferedScriptCall = new BufferedScriptCall();
		pBufferedScriptCall->entityPtr = this;
		pBufferedScriptCall->pyFuncArgs = funcArgs;
		pBufferedScriptCall->pyCallable = pyCallable;
		pBufferedScriptCall->funcName = funcName;
		pBufferedScriptCall->recordMigrationDispatchStages = recordMigrationDispatchStages;
		pBufferedScriptCall->finishHandoffAfterCallback = finishHandoffAfterCallback;
		_scriptCallbacksBuffer.push_back(pBufferedScriptCall);
		++_scriptCallbacksBufferNum;
		return hasEntityCallable;
	}

	// owner 或组件回调都可能销毁 Entity；强引用必须覆盖完整分发过程。
	// Either the owner or a component callback may destroy the Entity, so retain it for the entire dispatch.
	Py_INCREF(this);

	if (hasEntityCallable)
	{
		const uint64 ownerCallbackStart = recordMigrationDispatchStages ? timestamp() : 0;
		PyObject* pyResult = PyObject_CallObject(pyCallable, funcArgs);

		Py_DECREF(pyCallable);

		if (pyResult)
		{
			AsyncioHelper::submitCoroutine(pyResult);
			Py_DECREF(pyResult);
		}
		else
		{
			PyErr_PrintEx(0);
		}

		if (recordMigrationDispatchStages)
		{
			scriptStageMetrics().record(SCRIPT_STAGE_MIGRATION_OWNER_CALLBACK,
				scriptStageDurationNanos(ownerCallbackStart), true, funcName);
		}
	}

	// owner 是否实现回调与组件是否实现回调相互独立，不能用 owner 的查找结果提前结束分发。
	// Owner and component callback availability are independent, so an owner lookup miss must not terminate component dispatch.
	const uint64 componentCallbackStart = recordMigrationDispatchStages ? timestamp() : 0;
	ScriptDefModule::COMPONENTDESCRIPTION_MAP& componentDescrs = pScriptModule_->getComponentDescrs();
	for (ScriptDefModule::COMPONENTDESCRIPTION_MAP::iterator iter = componentDescrs.begin();
		!isDestroyed() && iter != componentDescrs.end();
		++iter)
	{
		if (!iter->second->hasCell())
			continue;

		PyObject* pyComponent = PyObject_GetAttrString(this, iter->first.c_str());
		if (!pyComponent)
		{
			SCRIPT_ERROR_CHECK();
			continue;
		}

		PyObject* pyComponentCallable = PyObject_GetAttrString(pyComponent, const_cast<char*>(funcName));
		if (!pyComponentCallable)
		{
			PyErr_Clear();
			Py_DECREF(pyComponent);
			continue;
		}

		PyObject* pyResult = PyObject_CallObject(pyComponentCallable, funcArgs);
		Py_DECREF(pyComponentCallable);
		Py_DECREF(pyComponent);

		if (pyResult)
		{
			AsyncioHelper::submitCoroutine(pyResult);
			Py_DECREF(pyResult);
		}
		else
		{
			PyErr_PrintEx(0);
		}
	}
	if (recordMigrationDispatchStages)
	{
		scriptStageMetrics().record(SCRIPT_STAGE_MIGRATION_COMPONENT_CALLBACK,
			scriptStageDurationNanos(componentCallbackStart), true, funcName);
	}

	if (funcArgs)
		Py_DECREF(funcArgs);

	if (finishHandoffAfterCallback)
		finishCellHandoffEntry();

	Py_DECREF(this);

	return hasEntityCallable;
}

//-------------------------------------------------------------------------------------
void Entity::bufferCallback(bool enable)
{
	if (enable)
	{
		++_scriptCallbacksBufferCount;
	}
	else
	{
		if (_scriptCallbacksBufferCount - 1 == 0)
		{
			// 既然将要取消缓存了，那么执行所有callback，但需要注意在执行过程中可能又产生了callback缓存
			// 那么需要加入到队列后面
			while (_scriptCallbacksBufferNum > 0)
			{
				BufferedScriptCall* pBufferedScriptCall = (*_scriptCallbacksBuffer.begin());
				_scriptCallbacksBuffer.pop_front();
				--_scriptCallbacksBufferNum;

				if (pBufferedScriptCall->pyCallable)
				{
					const uint64 ownerCallbackStart = pBufferedScriptCall->recordMigrationDispatchStages ? timestamp() : 0;
					PyObject* pyResult = PyObject_CallObject(
						pBufferedScriptCall->pyCallable, pBufferedScriptCall->pyFuncArgs);
					if (pyResult)
					{
						AsyncioHelper::submitCoroutine(pyResult);
						Py_DECREF(pyResult);
					}
					else
					{
						PyErr_PrintEx(0);
					}

					if (pBufferedScriptCall->recordMigrationDispatchStages)
					{
						scriptStageMetrics().record(SCRIPT_STAGE_MIGRATION_OWNER_CALLBACK,
							scriptStageDurationNanos(ownerCallbackStart), true,
							pBufferedScriptCall->funcName.c_str());
					}
				}

				// 组件在回放时重新解析，确保使用当前仍挂载的组件对象，并保持与 owner 相同的缓冲顺序。
				// Resolve components during replay so the currently attached objects run in the same buffered order as the owner.
				const uint64 componentCallbackStart = pBufferedScriptCall->recordMigrationDispatchStages ? timestamp() : 0;
				ScriptDefModule::COMPONENTDESCRIPTION_MAP& componentDescrs =
					pBufferedScriptCall->entityPtr->pScriptModule()->getComponentDescrs();
				for (ScriptDefModule::COMPONENTDESCRIPTION_MAP::iterator iter = componentDescrs.begin();
					!pBufferedScriptCall->entityPtr->isDestroyed() && iter != componentDescrs.end(); ++iter)
				{
					if (!iter->second->hasCell())
						continue;

					PyObject* pyComponent = PyObject_GetAttrString(
						pBufferedScriptCall->entityPtr.get(), iter->first.c_str());
					if (!pyComponent)
					{
						SCRIPT_ERROR_CHECK();
						continue;
					}

					PyObject* pyComponentCallable = PyObject_GetAttrString(
						pyComponent, pBufferedScriptCall->funcName.c_str());
					if (pyComponentCallable)
					{
						PyObject* pyComponentResult = PyObject_CallObject(
							pyComponentCallable, pBufferedScriptCall->pyFuncArgs);
						Py_DECREF(pyComponentCallable);
						if (pyComponentResult)
						{
							AsyncioHelper::submitCoroutine(pyComponentResult);
							Py_DECREF(pyComponentResult);
						}
						else
						{
							PyErr_PrintEx(0);
						}
					}
					else
					{
						PyErr_Clear();
					}

					Py_DECREF(pyComponent);
				}
				if (pBufferedScriptCall->recordMigrationDispatchStages)
				{
					scriptStageMetrics().record(SCRIPT_STAGE_MIGRATION_COMPONENT_CALLBACK,
						scriptStageDurationNanos(componentCallbackStart), true,
						pBufferedScriptCall->funcName.c_str());
				}

				Py_XDECREF(pBufferedScriptCall->pyCallable);
				if (pBufferedScriptCall->pyFuncArgs)
					Py_DECREF(pBufferedScriptCall->pyFuncArgs);

				if (pBufferedScriptCall->finishHandoffAfterCallback)
					pBufferedScriptCall->entityPtr->finishCellHandoffEntry();

				delete pBufferedScriptCall;
			}
		}

		// 最后再执行减操作，防止执行callback期间又请求缓存callback
		--_scriptCallbacksBufferCount;
		KBE_ASSERT(_scriptCallbacksBufferCount >= 0);
	}
}

//-------------------------------------------------------------------------------------
PyObject* Entity::pyIsReal()
{
	return PyBool_FromLong(isReal());
}

//-------------------------------------------------------------------------------------
void Entity::addWitnessed(Entity* entity)
{
	const bool alreadyWitnessed = isWitnessed();
	witnesses_.push_back(entity->id());
	++witnesses_count_;

	auto& app = Cellapp::getSingleton();
	if (isBoundaryGhost())
	{
		if (!alreadyWitnessed)
			if (auto* space = Spaces::findSpace(spaceID()))
				space->boundaryGhosts().witnessed(*space, *this, true);
		return;
	}

	if (app.spacePartitioningEnabled())
	{
		if (!alreadyWitnessed && isReal() && !handoffCopies_)
			onFirstWitnessed();
	}
	else
	{
		if (auto* timeout = app.pWitnessedTimeoutHandler())
			timeout->delWitnessed(this);
		if (witnesses_count_ == 1)
		{
			SCOPED_PROFILE(SCRIPTCALL_PROFILE);
			bufferOrExeCallback(const_cast<char*>("onWitnessed"),
				Py_BuildValue(const_cast<char*>("(O)"), PyBool_FromLong(1)));
		}
	}
}

//-------------------------------------------------------------------------------------
void Entity::onFirstWitnessed()
{
	// 延时结束前重新被观察，脚本还没收到 False，不再发送 True。
	auto* timeout = Cellapp::getSingleton().pWitnessedTimeoutHandler();
	if (timeout)
		timeout->delWitnessed(this);
	if (witnessedCallbackActive_)
		return;

	witnessedCallbackActive_ = true;
	SCOPED_PROFILE(SCRIPTCALL_PROFILE);
	bufferOrExeCallback(const_cast<char*>("onWitnessed"),
		Py_BuildValue(const_cast<char*>("(O)"), PyBool_FromLong(1)));
}

//-------------------------------------------------------------------------------------
void Entity::setBoundaryWitnessed(bool observed)
{
	const bool alreadyWitnessed = isWitnessed();
	boundaryWitnessed_ = observed;
	if (alreadyWitnessed == isWitnessed() || isDestroyed() || !isReal() ||
		hasFlags(ENTITY_FLAGS_TELEPORT_START) || handoffCopies_)
		return;

	if (observed)
		onFirstWitnessed();
	else if (auto* timeout = Cellapp::getSingleton().pWitnessedTimeoutHandler())
		timeout->addWitnessed(this);
}

//-------------------------------------------------------------------------------------
void Entity::reconcileCellHandoffWitness()
{
	// 回滚复用同一个脚本对象。以已派发的状态为准，合并等待批准及降级期间的本地和远端变化。
	if (!isReal() || isDestroyed())
		return;
	if (isWitnessed())
		onFirstWitnessed();
	else if (witnessedCallbackActive_)
	{
		auto* timeout = Cellapp::getSingleton().pWitnessedTimeoutHandler();
		if (timeout && !timeout->hasPendingExit(id()))
			timeout->addWitnessed(this);
	}
}

//-------------------------------------------------------------------------------------
void Entity::delWitnessed(Entity* entity)
{
	if (witnesses_count_ == 0)
	{
		ERROR_MSG(fmt::format("{}::delWitnessed({}): witness is empty!\n",
			scriptName(), id()));

		return;
	}

	WITNESS_IDS::iterator observer = std::find(witnesses_.begin(), witnesses_.end(), entity->id());
	if (observer == witnesses_.end())
	{
		ERROR_MSG(fmt::format("{}::delWitnessed({}): observer {} was not registered!\n",
			scriptName(), id(), entity->id()));
		return;
	}

	// 保持观察者遍历顺序与迁移序列化稳定；连续搬移 32 位 ID 比逐节点释放更适合离开低频、广播高频的负载。
	// Preserve observer iteration and migration order; shifting contiguous 32-bit IDs suits infrequent leaves and frequent broadcasts.
	witnesses_.erase(observer);
	--witnesses_count_;

	if (controlledBy_ != NULL && entity->id() == controlledBy_->id())
	{
		if (clientEntityCall_ && clientEntityCall_->getChannel())
			setControlledBy(baseEntityCall_);
		else
			setControlledBy(NULL);

		SCOPED_PROFILE(SCRIPTCALL_PROFILE);

		CALL_ENTITY_AND_COMPONENTS_METHOD(this,
			SCRIPT_OBJECT_CALL_ARGS1(pyTempObj, const_cast<char*>("onLoseControlledBy"),
				const_cast<char*>("i"), entity->id(), false));
	}

	if (isBoundaryGhost())
	{
		if (witnesses_count_ == 0)
			if (auto* space = Spaces::findSpace(spaceID()))
				space->boundaryGhosts().witnessed(*space, *this, false);
		return;
	}

	auto& app = Cellapp::getSingleton();
	if (!app.spacePartitioningEnabled() || (!isDestroyed() && isReal() && !isWitnessed() && !handoffCopies_))
		if (auto* timeout = app.pWitnessedTimeoutHandler())
			timeout->addWitnessed(this);
}

//-------------------------------------------------------------------------------------
void Entity::onWitnessVolatileQueued()
{
	++witnessesVolatilePendingCount_;
}

//-------------------------------------------------------------------------------------
void Entity::onWitnessVolatileDequeued()
{
	if (witnessesVolatilePendingCount_ > 0)
		--witnessesVolatilePendingCount_;
}

//-------------------------------------------------------------------------------------
void Entity::onDelWitnessed()
{
	if (!isWitnessed() && !isBoundaryGhost() && !handoffCopies_ &&
		(!Cellapp::getSingleton().spacePartitioningEnabled() || (isReal() && !isDestroyed() && witnessedCallbackActive_)))
	{
		witnessedCallbackActive_ = false;
		SCOPED_PROFILE(SCRIPTCALL_PROFILE);

		bufferOrExeCallback(const_cast<char*>("onWitnessed"),
			Py_BuildValue(const_cast<char*>("(O)"), PyBool_FromLong(0)));
	}
}

//-------------------------------------------------------------------------------------
bool Entity::entityInWitnessed(ENTITY_ID entityID)
{
	WITNESS_IDS::iterator it = witnesses_.begin();
	for (; it != witnesses_.end(); ++it)
	{
		if (*it == entityID)
			return true;
	}

	return false;
}

//-------------------------------------------------------------------------------------
PyObject* Entity::pyIsWitnessed()
{
	return PyBool_FromLong(isWitnessed());
}

//-------------------------------------------------------------------------------------
PyObject* Entity::pyHasWitness()
{
	return PyBool_FromLong(hasWitness());
}

//-------------------------------------------------------------------------------------
void Entity::restoreProximitys(bool recordMigrationStages)
{
	const uint64 witnessTriggerStart = recordMigrationStages ? timestamp() : 0;
	if(this->pWitness())
		this->pWitness()->installViewTrigger();
	else if (!serverView_)
		installServerView();
	if (recordMigrationStages)
	{
		scriptStageMetrics().record(SCRIPT_STAGE_MIGRATION_WITNESS_TRIGGER_RESTORE,
			scriptStageDurationNanos(witnessTriggerStart), true, "onTeleportSuccess");
	}

	const uint64 proximityRestoreStart = recordMigrationStages ? timestamp() : 0;
	if (pControllers_)
	{
		for (const auto& entry : pControllers_->objects())
		{
			if (entry.second->type() == Controller::CONTROLLER_TYPE_PROXIMITY)
			{
				auto* proximity = static_cast<ProximityController*>(entry.second.get());
				proximity->reinstall(static_cast<CoordinateNode*>(pEntityCoordinateNode()));
			}
		}
	}
	if (recordMigrationStages)
	{
		scriptStageMetrics().record(SCRIPT_STAGE_MIGRATION_PROXIMITY_RESTORE,
			scriptStageDurationNanos(proximityRestoreStart), true, "onTeleportSuccess");
	}
}

//-------------------------------------------------------------------------------------
uint32 Entity::addProximity(float range_xz, float range_y, int32 userarg)
{
	if(range_xz <= 0.0f || (CoordinateSystem::hasY && range_y <= 0.0f))
	{
		ERROR_MSG(fmt::format("Entity::addProximity: range(xz={}, y={}) <= 0.0f! entity[{}:{}]\n", 
			range_xz, range_y, scriptName(), id()));

		return 0;
	}
	
	if(this->pEntityCoordinateNode() == NULL || this->pEntityCoordinateNode()->pCoordinateSystem() == NULL)
	{
		ERROR_MSG(fmt::format("Entity::addProximity: {}({}) not in world!\n", 
			scriptName(), id()));

		return 0;
	}

	// 在space中投放一个陷阱
	KBEShared_ptr<Controller> p( new ProximityController(this, range_xz, range_y, userarg, pControllers_->freeID()) );

	bool ret = pControllers_->add(p);
	KBE_ASSERT(ret);
	return p->id();
}

//-------------------------------------------------------------------------------------
PyObject* Entity::pyAddProximity(float range_xz, float range_y, int32 userarg)
{
	if(!isReal())
	{
		PyErr_Format(PyExc_AssertionError, "%s::addProximity: not is real entity(%d).", 
			scriptName(), id());
		PyErr_PrintEx(0);
		return 0;
	}

	if(this->isDestroyed())
	{
		PyErr_Format(PyExc_AssertionError, "%s::addProximity: %d is destroyed!\n",		
			scriptName(), id());		
		PyErr_PrintEx(0);
		return 0;
	}

	return PyLong_FromLong(addProximity(range_xz, range_y, userarg));
}

//-------------------------------------------------------------------------------------
PyObject* Entity::pyClientEntity(ENTITY_ID entityID)
{
	if(!isReal())
	{
		PyErr_Format(PyExc_AssertionError, "%s::clientEntity: not is real entity(%d).", 
			scriptName(), id());
		PyErr_PrintEx(0);
		return 0;
	}

	if(this->isDestroyed())
	{
		PyErr_Format(PyExc_AssertionError, "%s::clientEntity: %d is destroyed!\n",		
			scriptName(), id());		
		PyErr_PrintEx(0);
		return 0;
	}

	if (entityID == id())
	{
		PyErr_Format(PyExc_AssertionError, "%s::clientEntity: call your own method using entity.client! id=%d\n",
			scriptName(), id());
		PyErr_PrintEx(0);
		return 0;
	}

	return new ClientEntity(id(), entityID);
}

//-------------------------------------------------------------------------------------
void Entity::cancelController(uint32 id)
{
	if(this->isDestroyed())
	{
		return;
	}

	if(!pControllers_->remove(id))
	{
		ERROR_MSG(fmt::format("{}::cancel: {} not found {}.\n", 
			this->scriptName(), this->id(), id));
	}
}

//-------------------------------------------------------------------------------------
PyObject* Entity::__py_pyCancelController(PyObject* self, PyObject* args)
{
	Py_ssize_t currargsSize = PyTuple_Size(args);
	Entity* pobj = static_cast<Entity*>(self);
	
	if(!pobj->isReal())
	{
		PyErr_Format(PyExc_AssertionError, "%s::clientEntity: not is real entity(%d).", 
			pobj->scriptName(), pobj->id());
		PyErr_PrintEx(0);
		return 0;
	}

	uint32 id = 0;
	PyObject* pyargobj = NULL;

	if(currargsSize != 1)
	{
		PyErr_Format(PyExc_AssertionError, "%s::cancel: args require 1 args(controllerID|int or \"Movement\"|str), gived %d! is script[%s].\n",								
			pobj->scriptName(), currargsSize);														
																																
		PyErr_PrintEx(0);																										
		return 0;																								
	}

	if(!PyArg_ParseTuple(args, "O", &pyargobj))
	{
		PyErr_Format(PyExc_TypeError, "%s::cancel: args(controllerID|int or \"Movement\"|str) error!", pobj->scriptName());
		PyErr_PrintEx(0);
		return 0;
	}
	
	if(pyargobj == NULL)
	{
		PyErr_Format(PyExc_TypeError, "%s::cancel: args(controllerID|int or \"Movement\"|str) error!", pobj->scriptName());
		PyErr_PrintEx(0);
		return 0;
	}

	if(PyUnicode_Check(pyargobj))
	{
		if (strcmp(PyUnicode_AsUTF8AndSize(pyargobj, NULL), "Movement") == 0)
		{
			pobj->stopMove();
		}
		else
		{
			PyErr_Format(PyExc_TypeError, "%s::cancel: args not is \"Movement\"!", pobj->scriptName());
			PyErr_PrintEx(0);
			return 0;
		}

		S_Return;
	}
	else
	{
		if(!PyLong_Check(pyargobj))
		{
			PyErr_Format(PyExc_TypeError, "%s::cancel: args(controllerID|int) error!", pobj->scriptName());
			PyErr_PrintEx(0);
			return 0;
		}

		id = PyLong_AsLong(pyargobj);
	}

	// 只要是属于移动控制器的范畴，就应该走stopMove()，以避免多种方式的存在引发调用上的歧议
	if ((pobj->pMoveController_ && pobj->pMoveController_->id() == id) || 
		(pobj->pTurnController_ && pobj->pTurnController_->id() == id))
	{
		pobj->stopMove();
	}
	else
	{
		pobj->cancelController(id);
	}

	S_Return;
}

//-------------------------------------------------------------------------------------
void Entity::onEnterTrap(Entity* entity, float range_xz, float range_y, uint32 controllerID, int32 userarg)
{
	SCOPED_PROFILE(SCRIPTCALL_PROFILE);

	bufferOrExeCallback(const_cast<char*>("onEnterTrap"), 
		Py_BuildValue(const_cast<char*>("(OffIi)"), entity, range_xz, range_y, controllerID, userarg));
}

//-------------------------------------------------------------------------------------
void Entity::onLeaveTrap(Entity* entity, float range_xz, float range_y, uint32 controllerID, int32 userarg)
{
	SCOPED_PROFILE(SCRIPTCALL_PROFILE);

	bufferOrExeCallback(const_cast<char*>("onLeaveTrap"), 
		Py_BuildValue(const_cast<char*>("(OffIi)"), entity, range_xz, range_y, controllerID, userarg));
}

//-------------------------------------------------------------------------------------
void Entity::onLeaveTrapID(ENTITY_ID entityID, float range_xz, float range_y, uint32 controllerID, int32 userarg)
{
	SCOPED_PROFILE(SCRIPTCALL_PROFILE);

	bufferOrExeCallback(const_cast<char*>("onLeaveTrapID"), 
		Py_BuildValue(const_cast<char*>("(kffIi)"), entityID, range_xz, range_y, controllerID, userarg));
}

//-------------------------------------------------------------------------------------
void Entity::onEnteredView(Entity* entity)
{
	SCOPED_PROFILE(SCRIPTCALL_PROFILE);

	bufferOrExeCallback(const_cast<char*>("onEnteredView"),
		Py_BuildValue(const_cast<char*>("(O)"), entity));
}

void Entity::onLeftServerView(Entity* entity)
{
	bufferOrExeCallback("onLeftView", Py_BuildValue("(O)", entity));
}

//-------------------------------------------------------------------------------------
int Entity::pySetPosition(PyObject *value)
{
	if (isBoundaryGhost())
	{
		PyErr_SetString(PyExc_AttributeError, "Cannot set the position of a boundary Ghost.");
		return -1;
	}

	if(isDestroyed())	
	{
		PyErr_Format(PyExc_AssertionError, "%s: %d is destroyed!\n",		
			scriptName(), id());		
		PyErr_PrintEx(0);
		return -1;																				
	}

	if(!script::ScriptVector3::check(value))
		return -1;

	Position3D pos;
	script::ScriptVector3::convertPyObjectToVector3(pos, value);
	position(pos);

	isOnGround_ = false;

	static ENTITY_PROPERTY_UID posuid = 0;
	if(posuid == 0)
	{
		posuid = ENTITY_BASE_PROPERTY_UTYPE_POSITION_XYZ;
		Network::FixedMessages::MSGInfo* msgInfo =
					Network::FixedMessages::getSingleton().isFixed("Property::position");

		if(msgInfo != NULL)
			posuid = msgInfo->msgid;
	}

	static PropertyDescription positionDescription(posuid, "VECTOR3", "position", ED_FLAG_ALL_CLIENTS, true, DataTypes::getDataType("VECTOR3"), false, "", 0, "", DETAIL_LEVEL_FAR);
	if(pScriptModule_->usePropertyDescrAlias() && positionDescription.aliasID() == -1)
		positionDescription.aliasID(ENTITY_BASE_PROPERTY_ALIASID_POSITION_XYZ);

	onDefDataChanged(NULL, &positionDescription, value);
	return 0;
}

//-------------------------------------------------------------------------------------
PyObject* Entity::pyGetPosition()
{
	if (isBoundaryGhost())
		return new script::ScriptVector3(position());

	Py_INCREF(pPyPosition_);
	return pPyPosition_;
}

//-------------------------------------------------------------------------------------
void Entity::setPosition_XZ_int(Network::Channel* pChannel, int32 x, int32 z)
{
	setPosition_XZ_float(pChannel, float(x), float(z));
}

//-------------------------------------------------------------------------------------
void Entity::setPosition_XYZ_int(Network::Channel* pChannel, int32 x, int32 y, int32 z)
{
	setPosition_XYZ_float(pChannel, float(x), float(y), float(z));
}

//-------------------------------------------------------------------------------------
void Entity::setPosition_XZ_float(Network::Channel* pChannel, float x, float z)
{
	Position3D& pos = position();
	if(almostEqual(x, pos.x) && almostEqual(z, pos.z))
		return;

	Position3D newPos = pos;
	newPos.x = x;
	newPos.z = z;

	if(!checkMoveForTopSpeed(newPos))
	{
		Position3D movement = newPos - pos;
		movement.y = 0.f;
		float xzDist = movement.length();

		DEBUG_MSG(fmt::format("{}::setPosition_XZ_float: {} position[({},{},{}) -> ({},{},{}), xzDist={} > topSpeed={}] invalid.\n",
			this->scriptName(), this->id(), pos.x, pos.y, pos.z, x, pos.y, z, xzDist, topSpeed_));

		SCOPED_PROFILE(SCRIPTCALL_PROFILE);
		bufferOrExeCallback(const_cast<char*>("onMoveOverTopSpeed"),
			Py_BuildValue(const_cast<char*>("(fffff)"), x, pos.y, z, xzDist, 0.f));
		return;
	}

	pos.x = x;
	pos.z = z;
	onPositionChanged();
}

//-------------------------------------------------------------------------------------
void Entity::setPosition_XYZ_float(Network::Channel* pChannel, float x, float y, float z)
{
	Position3D& pos = position();
	if(almostEqual(x, pos.x) && almostEqual(y, pos.y) && almostEqual(z, pos.z))
		return;

	Position3D newPos(x, y, z);
	if(!checkMoveForTopSpeed(newPos))
	{
		Position3D movement = newPos - pos;
		float yDist = fabs(movement.y);
		movement.y = 0.f;
		float xzDist = movement.length();

		DEBUG_MSG(fmt::format("{}::setPosition_XYZ_float: {} position[({},{},{}) -> ({},{},{}), (xzDist={})>(topSpeed={}) || (yDist={})>(topSpeedY={})] invalid.\n",
			this->scriptName(), this->id(), pos.x, pos.y, pos.z, x, y, z,
			xzDist, topSpeed_, yDist, topSpeedY_));

		SCOPED_PROFILE(SCRIPTCALL_PROFILE);
		bufferOrExeCallback(const_cast<char*>("onMoveOverTopSpeed"),
			Py_BuildValue(const_cast<char*>("(fffff)"), x, y, z, xzDist, yDist));
		return;
	}

	pos.x = x;
	pos.y = y;
	pos.z = z;
	onPositionChanged();
}

//-------------------------------------------------------------------------------------
int Entity::pySetDirection(PyObject *value)
{
	if (isBoundaryGhost())
	{
		PyErr_SetString(PyExc_AttributeError, "Cannot set the direction of a boundary Ghost.");
		return -1;
	}

	if(isDestroyed())	
	{
		PyErr_Format(PyExc_AssertionError, "%s: %d is destroyed!\n",		
			scriptName(), id());		
		PyErr_PrintEx(0);
		return -1;																				
	}

	if(PySequence_Check(value) <= 0)
	{
		PyErr_Format(PyExc_TypeError, "args of direction is must a sequence.");
		PyErr_PrintEx(0);
		return -1;
	}

	Py_ssize_t size = PySequence_Size(value);
	if(size != 3)
	{
		PyErr_Format(PyExc_TypeError, "len(direction) != 3. can't set.");
		PyErr_PrintEx(0);
		return -1;
	}

	Direction3D& dir = direction();
	PyObject* pyItem = PySequence_GetItem(value, 0);

	if(!PyFloat_Check(pyItem))
	{
		PyErr_Format(PyExc_TypeError, "args of direction is must a float(curr=%s).", pyItem->ob_type->tp_name);
		PyErr_PrintEx(0);
		Py_DECREF(pyItem);
		return -1;
	}

	dir.roll(float(PyFloat_AsDouble(pyItem)));
	Py_DECREF(pyItem);

	pyItem = PySequence_GetItem(value, 1);

	if(!PyFloat_Check(pyItem))
	{
		PyErr_Format(PyExc_TypeError, "args of direction is must a float(curr=%s).", pyItem->ob_type->tp_name);
		PyErr_PrintEx(0);
		Py_DECREF(pyItem);
		return -1;
	}

	dir.pitch(float(PyFloat_AsDouble(pyItem)));
	Py_DECREF(pyItem);

	pyItem = PySequence_GetItem(value, 2);

	if(!PyFloat_Check(pyItem))
	{
		PyErr_Format(PyExc_TypeError, "args of direction is must a float(curr=%s).", pyItem->ob_type->tp_name);
		PyErr_PrintEx(0);
		Py_DECREF(pyItem);
		return -1;
	}

	dir.yaw(float(PyFloat_AsDouble(pyItem)));
	Py_DECREF(pyItem);

	static ENTITY_PROPERTY_UID diruid = 0;
	if(diruid == 0)
	{
		diruid = ENTITY_BASE_PROPERTY_UTYPE_DIRECTION_ROLL_PITCH_YAW;
		Network::FixedMessages::MSGInfo* msgInfo = Network::FixedMessages::getSingleton().isFixed("Property::direction");
		if(msgInfo != NULL)	
			diruid = msgInfo->msgid;
	}

	static PropertyDescription directionDescription(diruid, "VECTOR3", "direction", ED_FLAG_ALL_CLIENTS, true, DataTypes::getDataType("VECTOR3"), false, "", 0, "", DETAIL_LEVEL_FAR);
	if(pScriptModule_->usePropertyDescrAlias() && directionDescription.aliasID() == -1)
		directionDescription.aliasID(ENTITY_BASE_PROPERTY_ALIASID_DIRECTION_ROLL_PITCH_YAW);

	onDefDataChanged(NULL, &directionDescription, value);

	return 0;
}

//-------------------------------------------------------------------------------------
PyObject* Entity::pyGetDirection()
{
	if (isBoundaryGhost())
		return new script::ScriptVector3(direction().dir);

	Py_INCREF(pPyDirection_);
	return pPyDirection_;
}

//-------------------------------------------------------------------------------------
void Entity::setPositionAndDirection(const Position3D& pos, const Direction3D& dir, bool exactPosition)
{
	if(this->isDestroyed())
		return;

	position(pos, exactPosition);
	direction(dir);
}

//-------------------------------------------------------------------------------------
void Entity::onPyPositionChanged()
{
	if(this->isDestroyed())
		return;
	if (navigationCollider_.blocks())
		refreshNavigationObstacle();

	isOnGround_ = false;

	static ENTITY_PROPERTY_UID posuid = 0;
	if(posuid == 0)
	{
		posuid = ENTITY_BASE_PROPERTY_UTYPE_POSITION_XYZ;
		Network::FixedMessages::MSGInfo* msgInfo =
					Network::FixedMessages::getSingleton().isFixed("Property::position");

		if(msgInfo != NULL)
			posuid = msgInfo->msgid;
	}

	static PropertyDescription positionDescription(posuid, "VECTOR3", "position", ED_FLAG_ALL_CLIENTS, true, DataTypes::getDataType("VECTOR3"), false, "", 0, "", DETAIL_LEVEL_FAR);
	if(pScriptModule_->usePropertyDescrAlias() && positionDescription.aliasID() == -1)
		positionDescription.aliasID(ENTITY_BASE_PROPERTY_ALIASID_POSITION_XYZ);

	onDefDataChanged(NULL, &positionDescription, pPyPosition_);

	if (this->pEntityCoordinateNode())
	{
		Entity::bufferCallback(true);
		this->pEntityCoordinateNode()->update();
		Entity::bufferCallback(false);
	}

	// 脚本直接修改 position 已经即时广播坐标，但详情等级仍需进入统一 Witness 队列，
	// 才能为靠近的观察者补发此前被过滤的属性。
	// Direct script position changes already broadcast the pose immediately, but detail-level
	// transitions still enter the Witness queue so approaching observers receive filtered properties.
	markWitnessesVolatileDataDirty();
	if(!this->isDestroyed() && pWitness_)
		pWitness_->onOwnerPositionChanged();

	updateLastPos();
}

//-------------------------------------------------------------------------------------
void Entity::onPositionChanged()
{
	if(this->isDestroyed())
		return;
	if (navigationCollider_.blocks())
		refreshNavigationObstacle();

	posChangedTime_ = g_kbetime;

	markWitnessesVolatileDataDirty();

	if (this->pEntityCoordinateNode())
	{
		Entity::bufferCallback(true);
		this->pEntityCoordinateNode()->update();
		Entity::bufferCallback(false);
	}

	if(!this->isDestroyed() && pWitness_)
		pWitness_->onOwnerPositionChanged();

	updateLastPos();
}

//-------------------------------------------------------------------------------------
void Entity::updateLastPos()
{
	lastpos_ = this->position();
}

//-------------------------------------------------------------------------------------
void Entity::onPyDirectionChanged()
{
	if(this->isDestroyed())
		return;
	if (navigationCollider_.mode == NavigationCollider::BlockBox)
		refreshNavigationObstacle();

	// onDirectionChanged();
	static ENTITY_PROPERTY_UID diruid = 0;
	if(diruid == 0)
	{
		diruid = ENTITY_BASE_PROPERTY_UTYPE_DIRECTION_ROLL_PITCH_YAW;
		Network::FixedMessages::MSGInfo* msgInfo = Network::FixedMessages::getSingleton().isFixed("Property::direction");
		if(msgInfo != NULL)	
			diruid = msgInfo->msgid;
	}

	static PropertyDescription directionDescription(diruid, "VECTOR3", "direction", ED_FLAG_ALL_CLIENTS, true, DataTypes::getDataType("VECTOR3"), false, "", 0, "", DETAIL_LEVEL_FAR);
	if(pScriptModule_->usePropertyDescrAlias() && directionDescription.aliasID() == -1)
		directionDescription.aliasID(ENTITY_BASE_PROPERTY_ALIASID_DIRECTION_ROLL_PITCH_YAW);

	onDefDataChanged(NULL, &directionDescription, pPyDirection_);
}

//-------------------------------------------------------------------------------------
void Entity::onDirectionChanged()
{
	if(this->isDestroyed())
		return;
	if (navigationCollider_.mode == NavigationCollider::BlockBox)
		refreshNavigationObstacle();

	dirChangedTime_ = g_kbetime;

	markWitnessesVolatileDataDirty();
}

//-------------------------------------------------------------------------------------
void Entity::markWitnessesVolatileDataDirty()
{
	// 队列条目在消费时读取实体当前坐标，因此所有观察关系仍在排队时，重复变化只需保留最新值。
	// Queue entries read the entity's current pose when consumed, so repeated changes coalesce while every observer relation remains queued.
	if (witnessesVolatilePendingCount_ > 0)
	{
		Witness::recordProducerCoalesced();
		return;
	}

	// Witness 仅保存实体 ID；变化时重新解析观察者可避免跨 Entity/Witness 生命周期持有悬空指针。
	// Witnesses are stored by entity ID; resolving observers on change avoids retaining dangling pointers across Entity/Witness lifetimes.
	WITNESS_IDS::const_iterator witnessIter = witnesses_.begin();
	for (; witnessIter != witnesses_.end(); ++witnessIter)
	{
		Entity* pWitnessEntity = Cellapp::getSingleton().findEntity(*witnessIter);
		if (pWitnessEntity && pWitnessEntity->pWitness())
			pWitnessEntity->pWitness()->markViewEntityVolatileDirty(id());
	}

}

//-------------------------------------------------------------------------------------
void Entity::setWitness(Witness* pWitness)
{
	KBE_ASSERT(this->baseEntityCall() != NULL && !this->hasWitness());
	serverView_.reset();
	pWitness_ = pWitness;
	pWitness_->attach(this);
}

//-------------------------------------------------------------------------------------
void Entity::onGetWitnessFromBase(Network::Channel* pChannel)
{
	if (Cellapp::getSingleton().deferTeleportWitness(*this, pChannel))
		return;

	if (!isReal())
	{
		// 需要做中转
		GhostManager* gm = Cellapp::getSingleton().pGhostManager();
		if (gm)
		{
			Network::Bundle* pBundle = gm->createSendBundle(realCell());
			pBundle->newMessage(CellappInterface::onGetWitnessFromBase);
			(*pBundle) << id();
			gm->pushMessage(realCell(), pBundle);
		}

		return;
	}

	onGetWitness(true);
}

//-------------------------------------------------------------------------------------
void Entity::onGetWitness(bool fromBase)
{
	KBE_ASSERT(this->baseEntityCall() != NULL);

	if(fromBase)
	{
		// proxy的giveClientTo功能或者reloginBaseapp， 如果一个entity已经创建了cell， 并将控制权绑定
		// 到该entity时是一定没有clientEntityCall的。
		if(clientEntityCall() == NULL)
		{
			PyObject* clientMB = PyObject_GetAttrString(baseEntityCall(), "client");
			KBE_ASSERT(clientMB != Py_None);

			EntityCall* client = static_cast<EntityCall*>(clientMB);	
			// Py_INCREF(clientEntityCall); 这里不需要增加引用， 因为每次都会产生一个新的对象
			clientEntityCall(client);
		}

		// 如果一个实体已经有cell的情况下giveToClient，那么需要将最新的客户端属性值更新到客户端
		Network::Bundle* pSendBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
		NETWORK_ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(id(), (*pSendBundle));

		ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pSendBundle, ClientInterface::onUpdatePropertys, updatePropertys);
		MemoryStream* s1 = MemoryStream::createPoolObject(OBJECTPOOL_POINT);
		(*pSendBundle) << id();

		ENTITY_PROPERTY_UID spaceuid = ENTITY_BASE_PROPERTY_UTYPE_SPACEID;

		Network::FixedMessages::MSGInfo* msgInfo =
			Network::FixedMessages::getSingleton().isFixed("Property::spaceID");

		if (msgInfo != NULL)
			spaceuid = msgInfo->msgid;

		if (pScriptModule()->usePropertyDescrAlias())
		{
			uint8 aliasID = ENTITY_BASE_PROPERTY_ALIASID_SPACEID;
			(*s1) << (uint8)0 << aliasID << this->spaceID();
		}
		else
		{
			(*s1) << (ENTITY_PROPERTY_UID)0 << spaceuid << this->spaceID();
		}

		addClientDataToStream(s1);
		(*pSendBundle).append(*s1);
		MemoryStream::reclaimPoolObject(s1);
		ENTITY_MESSAGE_FORWARD_CLIENT_END(pSendBundle, ClientInterface::onUpdatePropertys, updatePropertys);

		clientEntityCall()->sendCall(pSendBundle);

		if(pWitness_ == NULL)
		{
			setWitness(Witness::createPoolObject(OBJECTPOOL_POINT));
		}
		else
		{
			/*
				重新绑定，通常是客户端重登陆或者重连或者一个账号挤掉
				另一个客户端登陆的客户端, 而Entity还在内存中并且已经
				绑定了witness(这种情况也可能是服务端还未侦查到客户端断线)

				这种情况我们仍然需要做一些事情保证客户端的正确性， 例如发送enterworld
			*/
			pWitness_->onAttach(this);

			// View中的实体也需要重置，重新同步给客户端
			pWitness_->resetViewEntities();
		}
	}

	// 防止自己在一些脚本回调中被销毁，这里对自己做一次引用
	Py_INCREF(this);

	Space* space = Spaces::findSpace(this->spaceID());
	if(space && space->isGood())
	{
		space->onEntityAttachWitness(this);
	}

	// 最后，设置controlledBy为自己的base
	controlledBy(baseEntityCall());
	
	{
		SCOPED_PROFILE(SCRIPTCALL_PROFILE);
		CALL_ENTITY_AND_COMPONENTS_METHOD(this,
			SCRIPT_OBJECT_CALL_ARGS0(pyTempObj, const_cast<char*>("onGetWitness"), false));
	}

	Py_DECREF(this);
}

//-------------------------------------------------------------------------------------
void Entity::onLoseWitness(Network::Channel* pChannel)
{
	//INFO_MSG(fmt::format("{}::onLoseWitness: {}.\n", 
	//	this->scriptName(), this->id()));

	if (!isReal())
	{
		// 需要做中转
		GhostManager* gm = Cellapp::getSingleton().pGhostManager();
		if (gm)
		{
			Network::Bundle* pBundle = gm->createSendBundle(realCell());
			pBundle->newMessage(CellappInterface::onLoseWitness);
			(*pBundle) << id();
			gm->pushMessage(realCell(), pBundle);
		}

		return;
	}

	KBE_ASSERT(this->clientEntityCall() != NULL && this->hasWitness());

	clientEntityCall()->addr(Network::Address::NONE);
	Py_DECREF(clientEntityCall());
	clientEntityCall(NULL);

	pWitness_->detach(this);
	Witness::reclaimPoolObject(pWitness_);
	pWitness_ = NULL;

	SCOPED_PROFILE(SCRIPTCALL_PROFILE);

	CALL_ENTITY_AND_COMPONENTS_METHOD(this,
		SCRIPT_OBJECT_CALL_ARGS0(pyTempObj, const_cast<char*>("onLoseWitness"), false));
}

//-------------------------------------------------------------------------------------
void Entity::setWitnessVolatileUpdatesEnabled(Network::Channel* pChannel, uint8 enabled)
{
	if (pChannel == NULL || pChannel->isExternal())
		return;

	if (!isReal())
	{
		// 跨 Cell 迁移期间 BaseApp 可能仍命中旧 Ghost；沿现有 GhostManager 路由到当前 Real。
		// During cross-cell migration BaseApp may still reach the old ghost; route through GhostManager to the current real.
		GhostManager* gm = Cellapp::getSingleton().pGhostManager();
		if (gm)
		{
			Network::Bundle* pBundle = gm->createSendBundle(realCell());
			pBundle->newMessage(CellappInterface::setWitnessVolatileUpdatesEnabled);
			(*pBundle) << id() << enabled;
			gm->pushMessage(realCell(), pBundle);
		}
		return;
	}

	if (pWitness_)
		pWitness_->setVolatileUpdatesEnabled(enabled != 0);
}

//-------------------------------------------------------------------------------------
int Entity::pySetLayer(PyObject *value)
{
	if(isDestroyed())	
	{
		PyErr_Format(PyExc_AssertionError, "%s: %d is destroyed!\n",		
			scriptName(), id());		
		PyErr_PrintEx(0);
		return 0;																				
	}

	if(!PyLong_Check(value))
	{
		PyErr_Format(PyExc_AssertionError, "%s: %d set layer value is not int!\n",		
			scriptName(), id());		
		PyErr_PrintEx(0);
		return 0;	
	}

	const auto oldLayer = layer_;
	layer_ = (int8)PyLong_AsLong(value);
	if (layer_ != oldLayer && navigationCollider_.blocks())
		refreshNavigationObstacle();
	return 0;
}

//-------------------------------------------------------------------------------------
PyObject* Entity::pyGetLayer()
{
	return PyLong_FromLong(layer_);
}

//-------------------------------------------------------------------------------------
int Entity::pySetVolatileinfo(PyObject *value)
{
	if (isDestroyed())
	{
		PyErr_Format(PyExc_AssertionError, "%s: %d is destroyed!\n",
			scriptName(), id());
		PyErr_PrintEx(0);
		return 0;
	}


	if (!PySequence_Check(value))
	{
		PyErr_Format(PyExc_AssertionError, "%s: %d set volatileInfo value is not tuple!\n",
			scriptName(), id());
		PyErr_PrintEx(0);
		return 0;
	}

	if (PySequence_Size(value) != 4)
	{
		PyErr_Format(PyExc_AssertionError, "%s: %d set volatileInfo value is not tuple(position, yaw, pitch, roll)!\n",
			scriptName(), id());
		PyErr_PrintEx(0);
		return 0;
	}

	if (pCustomVolatileinfo_ == NULL)
		pCustomVolatileinfo_ = new VolatileInfo();

	PyObject* pyPos = PySequence_GetItem(value, 0);
	PyObject* pyYaw = PySequence_GetItem(value, 1);
	PyObject* pyPitch = PySequence_GetItem(value, 2);
	PyObject* pyRoll = PySequence_GetItem(value, 3);

	pCustomVolatileinfo_->position(float(PyFloat_AsDouble(pyPos)));
	pCustomVolatileinfo_->yaw(float(PyFloat_AsDouble(pyYaw)));
	pCustomVolatileinfo_->pitch(float(PyFloat_AsDouble(pyPitch)));
	pCustomVolatileinfo_->roll(float(PyFloat_AsDouble(pyRoll)));

	Py_DECREF(pyPos);
	Py_DECREF(pyYaw);
	Py_DECREF(pyPitch);
	Py_DECREF(pyRoll);

	return 0;
}

//-------------------------------------------------------------------------------------
PyObject* Entity::pyGetVolatileinfo()
{
	if (pCustomVolatileinfo_ == NULL)
	{
		VolatileInfo* pVolatileInfo = const_cast<ScriptDefModule*>(pScriptModule())->getPVolatileInfo();
		pCustomVolatileinfo_ = new VolatileInfo(*pVolatileInfo);
	}

	Py_INCREF(pCustomVolatileinfo_);
	return pCustomVolatileinfo_;
}

//-------------------------------------------------------------------------------------
bool Entity::checkMoveForTopSpeed(const Position3D& position)
{
	Position3D movement = position - this->position();

	// 客户端上报周期与服务端 Tick 不会严格同相。使用一个上限为两 Tick 的令牌额度吸收
	// 首次加载、GC 和帧调度造成的短时抖动；经过再久也只补两 Tick，避免静止后积攒传送额度。
	// Client reports are not phase-locked to server ticks. A two-tick token allowance absorbs short
	// loading, GC, and scheduling stalls, while the hard cap prevents idle time from banking a teleport.
	static const GAME_TIME MAX_TOP_SPEED_ALLOWANCE_TICKS = 2;
	GAME_TIME elapsedTicks = 0;
	if (!topSpeedCheckInitialized_)
	{
		topSpeedCheckInitialized_ = true;
		elapsedTicks = g_kbetime - lastTopSpeedCheckTick_;
		if (elapsedTicks == 0)
			elapsedTicks = 1;
		else if (elapsedTicks > MAX_TOP_SPEED_ALLOWANCE_TICKS)
			elapsedTicks = MAX_TOP_SPEED_ALLOWANCE_TICKS;

		lastTopSpeedCheckTick_ = g_kbetime;
		topSpeedAllowance_ = topSpeed_ > 0.01f ?
			topSpeed_ * elapsedTicks : 0.f;
		topSpeedYAllowance_ = topSpeedY_ > 0.01f ?
			topSpeedY_ * elapsedTicks : 0.f;
	}
	else if (g_kbetime != lastTopSpeedCheckTick_)
	{
		elapsedTicks = g_kbetime - lastTopSpeedCheckTick_;
		Position3D previousTickMove = accumulatedMoveForTick_;
		Position3D previousTickXZ = previousTickMove;
		previousTickXZ.y = 0.f;

		topSpeedWindowAccumDist_ += previousTickXZ.length();
		topSpeedWindowAccumDistY_ += fabs(previousTickMove.y);

		const int windowSize = g_kbeSrvConfig.gameUpdateHertz();
		if (windowSize > 0)
		{
			const GAME_TIME remainingWindowTicks = topSpeedWindowTickCount_ < windowSize ?
				static_cast<GAME_TIME>(windowSize - topSpeedWindowTickCount_) : 0;
			topSpeedWindowTickCount_ += static_cast<int>(
				std::min(elapsedTicks, remainingWindowTicks));
		}

		if (windowSize > 0 && topSpeedWindowTickCount_ >= windowSize)
		{
			const bool xzViolation = topSpeed_ > 0.01f &&
				topSpeedWindowAccumDist_ > topSpeed_ * windowSize;
			const bool yViolation = topSpeedY_ > 0.01f &&
				topSpeedWindowAccumDistY_ > topSpeedY_ * windowSize;

			if (xzViolation || yViolation)
			{
				SCOPED_PROFILE(SCRIPTCALL_PROFILE);
				bufferOrExeCallback(const_cast<char*>("onMoveOverTopSpeed"),
					Py_BuildValue(const_cast<char*>("(fffff)"),
						this->position().x, this->position().y, this->position().z,
						topSpeedWindowAccumDist_, topSpeedWindowAccumDistY_));
			}

			topSpeedWindowAccumDist_ = 0.f;
			topSpeedWindowAccumDistY_ = 0.f;
			topSpeedWindowTickCount_ = 0;
		}

		const GAME_TIME allowanceTicks = std::min(
			elapsedTicks, MAX_TOP_SPEED_ALLOWANCE_TICKS);

		if (topSpeed_ > 0.01f)
		{
			const float maxAllowance = topSpeed_ * MAX_TOP_SPEED_ALLOWANCE_TICKS;
			topSpeedAllowance_ = std::min(maxAllowance,
				topSpeedAllowance_ + topSpeed_ * allowanceTicks);
		}

		if (topSpeedY_ > 0.01f)
		{
			const float maxAllowanceY = topSpeedY_ * MAX_TOP_SPEED_ALLOWANCE_TICKS;
			topSpeedYAllowance_ = std::min(maxAllowanceY,
				topSpeedYAllowance_ + topSpeedY_ * allowanceTicks);
		}

		accumulatedMoveForTick_ = Position3D();
		lastTopSpeedCheckTick_ = g_kbetime;
	}

	// 运行时调低 topSpeed 时立即收紧旧额度，不能等到下一 Tick 才生效。
	// Clamp an existing allowance immediately when topSpeed is lowered at runtime.
	if (topSpeed_ > 0.01f)
		topSpeedAllowance_ = std::min(topSpeedAllowance_,
			topSpeed_ * MAX_TOP_SPEED_ALLOWANCE_TICKS);

	if (topSpeedY_ > 0.01f)
		topSpeedYAllowance_ = std::min(topSpeedYAllowance_,
			topSpeedY_ * MAX_TOP_SPEED_ALLOWANCE_TICKS);

	bool move = true;
	// 保持原有语义：topSpeedY 只限制向上移动，正常坠落不消耗垂直额度。
	// Preserve the existing contract: topSpeedY limits ascent only, so falling consumes no vertical allowance.
	const float requiredY = movement.y > 0.f ? movement.y : 0.f;
	Position3D movementXZ = movement;
	movementXZ.y = 0.f;
	const float requiredXZ = movementXZ.length();

	if(topSpeedY_ > 0.01f && requiredY > topSpeedYAllowance_)
	{
		move = false;
	}

	if(move && topSpeed_ > 0.01f && requiredXZ > topSpeedAllowance_)
	{
		move = false;
	}

	if (move)
	{
		if (topSpeed_ > 0.01f)
			topSpeedAllowance_ -= requiredXZ;

		if (topSpeedY_ > 0.01f)
			topSpeedYAllowance_ -= requiredY;

		// 这里只累计已接受的位移，拒绝包不能污染后续窗口审计。
		// Only accepted movement contributes to the audit window; rejected packets cannot poison it.
		accumulatedMoveForTick_ += movement;
	}

	return move;
}

//-------------------------------------------------------------------------------------
void Entity::onUpdateDataFromClient(KBEngine::MemoryStream& s)
{
	if(spaceID_ == 0)
	{
		s.done();
		return;
	}

	Position3D pos;
	Direction3D dir;
	uint8 isOnGround = 0;
	float yaw, pitch, roll;
	SPACE_ID currSpace;

	s >> pos.x >> pos.y >> pos.z >> roll >> pitch >> yaw >> isOnGround >> currSpace;
	isOnGround_ = isOnGround > 0;

	if(spaceID_ != currSpace)
	{
		s.done();
		return;
	}

	dir.yaw(yaw);
	dir.pitch(pitch);
	dir.roll(roll);
	this->direction(dir);

	if(checkMoveForTopSpeed(pos))
	{
		this->position(pos);
	}
	else
	{
		Position3D currpos = this->position();
		Position3D movement = pos - currpos;
		float ydist = fabs(movement.y);
		movement.y = 0.f;
		float xzDist = movement.length();

		// 超速回调属于逻辑审计，不依赖 Witness；客户端位置纠正仍需要可用的发送来源。
		// Overspeed reporting is independent of Witness availability; client correction is not.
		{
			SCOPED_PROFILE(SCRIPTCALL_PROFILE);
			bufferOrExeCallback(const_cast<char*>("onMoveOverTopSpeed"),
				Py_BuildValue(const_cast<char*>("(fffff)"), pos.x, pos.y, pos.z, xzDist, ydist));
		}

		if (this->pWitness() == NULL && this->controlledBy_ == NULL)
			return;

		DEBUG_MSG(fmt::format("{}::onUpdateDataFromClient: {} position[({},{},{}) -> ({},{},{}), (xzDist={})>(xzAllowance={}, topSpeedPerTick={}) || (yDist={})>(yAllowance={}, topSpeedYPerTick={})] invalid. reset client!\n",
			this->scriptName(), this->id(),
			this->position().x, this->position().y, this->position().z,
			pos.x, pos.y, pos.z,
			xzDist, topSpeedAllowance_, topSpeed_,
			ydist, topSpeedYAllowance_, topSpeedY_));
		
		// this->position(currpos);

		// 如果我已经被控制，那么，数据的来源则是控制者的客户端，
		// 所以，我们需要做的是通知来源客户端，而不仅仅是自己的客户端。
		Witness* pW = NULL;
		KBEngine::ENTITY_ID targetID = 0;

		if (controlledBy_ != NULL)
		{
			targetID = controlledBy_->id();
			Entity* entity = Cellapp::getSingleton().findEntity(targetID);
			
			if(entity->isReal())
				pW = entity->pWitness();
		}
		else
		{
			targetID = id();
			
			if(isReal())
				pW = this->pWitness();
		}
		
		// 在跨进程teleport时，极端情况（ghost）在某种状态下witness此时可能为None
		if(pW)
		{
			// 通知重置
			Network::Bundle* pSendBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
			NETWORK_ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(targetID, (*pSendBundle));
			
			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pSendBundle, ClientInterface::onSetEntityPosAndDir, setEntityPosAndDir);

			(*pSendBundle) << id();
			(*pSendBundle) << currpos.x << currpos.y << currpos.z;
			(*pSendBundle) << direction().roll() << direction().pitch() << direction().yaw();

			ENTITY_MESSAGE_FORWARD_CLIENT_END(pSendBundle, ClientInterface::onSetEntityPosAndDir, setEntityPosAndDir);
			pW->sendToClient(ClientInterface::onSetEntityPosAndDir, pSendBundle);
		}
	}
}

//-------------------------------------------------------------------------------------
int32 Entity::setViewRadius(float radius, float hyst)
{
	if(pWitness_)
	{
		pWitness_->setViewRadius(radius, hyst);
		return 1;
	}

	// 初始化脚本执行时 Witness 可能尚未绑定。先保存配置，attach 时会在安装触发器前应用，
	// 这样既不打乱 BaseApp/EnterWorld 的消息顺序，也不会让默认半径短暂建立错误的 AOI 关系。
	// Initialization scripts may run before Witness attachment. Stage the configuration and apply it
	// before trigger installation, preserving BaseApp/EnterWorld ordering without creating a transient
	// AOI relation set with the default radius.
	pendingViewRadius_ = radius;
	pendingViewHysteresisArea_ = hyst;
	pendingViewRadiusSet_ = true;
	installServerView();
	return 1;
}

void Entity::installServerView()
{
	auto* node = pEntityCoordinateNode();
	// 具备客户端表现的 NPC 也能观察；仅已有客户端调用的实体要等待 Witness 绑定。
	if (pWitness_ || clientEntityCall() || !pendingViewRadiusSet_ || !node || !node->pCoordinateSystem() ||
		!isReal() || isDestroyed())
		return;

	bufferCallback(true);
	if (!serverView_)
		serverView_ = std::make_unique<ServerView>(*this);
	serverView_->install(node, pendingViewRadius_, pendingViewHysteresisArea_);
	bufferCallback(false);
}

//-------------------------------------------------------------------------------------
bool Entity::takePendingViewRadius(float& radius, float& hyst)
{
	if(!pendingViewRadiusSet_)
		return false;

	radius = pendingViewRadius_;
	hyst = pendingViewHysteresisArea_;
	pendingViewRadiusSet_ = false;
	return true;
}

//-------------------------------------------------------------------------------------
PyObject* Entity::pySetViewRadius(float radius, float hyst)
{
	if(!isReal())
	{
		PyErr_Format(PyExc_AssertionError, "%s::setViewRadius: not is real entity(%d).", 
			scriptName(), id());
		PyErr_PrintEx(0);
		return 0;
	}

	if (!std::isfinite(radius) || !std::isfinite(hyst) || !std::isfinite(radius + hyst) ||
		radius < 0.f || hyst < 0.f ||
		(Cellapp::getSingleton().spacePartitioningEnabled() &&
			radius + hyst > g_kbeSrvConfig.getCellApp().ghostDistance))
	{
		PyErr_SetString(PyExc_ValueError, "setViewRadius: radius and hysteresis must fit within cellapp/ghostDistance.");
		return NULL;
	}

	return PyLong_FromLong(setViewRadius(radius, hyst));
}

PyObject* Entity::__py_pyGetViewFilter(PyObject* self, PyObject* args)
{
	if (!PyArg_ParseTuple(args, ":getViewFilter"))
		return nullptr;

	const auto& filter = static_cast<Entity*>(self)->aoiFilter();
	if (filter.all() || filter.types().empty())
		return PyUnicode_FromString(filter.all() ? "all" : "none");

	PyObjectPtr result(PyTuple_New(filter.types().size()), PyObjectPtr::STEAL_REF);
	if (!result)
		return nullptr;
	for (size_t i = 0; i < filter.types().size(); ++i)
	{
		auto* module = EntityDef::findScriptModule(filter.types()[i]);
		auto* name = PyUnicode_FromString(module->getName());
		if (!name)
			return nullptr;
		PyTuple_SET_ITEM(result.get(), i, name);
	}
	Py_INCREF(result.get());
	return result.get();
}

PyObject* Entity::__py_pySetViewFilter(PyObject* self, PyObject* args)
{
	auto* entity = static_cast<Entity*>(self);
	PyObject* value;
	if (!PyArg_ParseTuple(args, "O:setViewFilter", &value))
		return nullptr;
	if (!entity->isReal() || entity->isDestroyed())
	{
		PyErr_SetString(PyExc_RuntimeError, "setViewFilter requires a live real Cell entity");
		return nullptr;
	}

	std::optional<AOIFilter> next;
	if (PyUnicode_Check(value))
	{
		if (PyUnicode_CompareWithASCIIString(value, "all") == 0)
			next.emplace();
		else if (PyUnicode_CompareWithASCIIString(value, "none") == 0)
			next.emplace(AOIFilter::Types{});
		else
		{
			PyErr_SetString(PyExc_ValueError, "setViewFilter: expected 'all', 'none' or a list/tuple of entity types");
			return nullptr;
		}
	}
	else if (PyTuple_Check(value) || PyList_Check(value))
	{
		const auto count = PySequence_Fast_GET_SIZE(value);
		if (!count)
		{
			PyErr_SetString(PyExc_ValueError, "setViewFilter: use 'none' instead of an empty whitelist");
			return nullptr;
		}
		AOIFilter::Types types;
		types.reserve(count);
		for (Py_ssize_t i = 0; i < count; ++i)
		{
			auto* item = PySequence_Fast_GET_ITEM(value, i);
			if (!PyUnicode_Check(item))
			{
				PyErr_SetString(PyExc_TypeError, "setViewFilter: entity type names must be strings");
				return nullptr;
			}
			Py_ssize_t length;
			const char* name = PyUnicode_AsUTF8AndSize(item, &length);
			if (!name)
				return nullptr;
			auto* module = std::string_view(name, length).find('\0') == std::string_view::npos ?
				EntityDef::findScriptModule(name) : nullptr;
			if (!module || module->isComponentModule())
			{
				PyErr_Format(PyExc_ValueError, "setViewFilter: unknown entity type %R", item);
				return nullptr;
			}
			types.push_back(module->getUType());
		}
		next.emplace(std::move(types));
	}
	else if (value != Py_None)
	{
		PyErr_SetString(PyExc_TypeError, "setViewFilter: expected None, a mode string, or a list/tuple");
		return nullptr;
	}

	const AOIFilter previous = entity->aoiFilter();
	entity->aoiFilterOverride_ = next ? std::make_unique<AOIFilter>(std::move(*next)) : nullptr;
	if (previous == entity->aoiFilter())
		Py_RETURN_NONE;

	// 禁止回调在遍历坐标链表或控制器时销毁对象，所有关系更新完后再交给脚本。
	bufferCallback(true);
	if (entity->pWitness_)
		entity->pWitness_->reconcileAOIFilter();
	if (entity->serverView_)
		entity->serverView_->reconcile();
	if (entity->pControllers_)
	{
		for (const auto& entry : entity->pControllers_->objects())
			if (entry.second->type() == Controller::CONTROLLER_TYPE_PROXIMITY)
				static_cast<ProximityController*>(entry.second.get())->reconcileAOIFilter(previous);
	}
	bufferCallback(false);
	Py_RETURN_NONE;
}

//-------------------------------------------------------------------------------------
float Entity::getViewRadius(void) const
{
	if(pWitness_)
		return pWitness_->viewRadius();
	if(pendingViewRadiusSet_)
		return pendingViewRadius_;
		
	return 0.0; 
}

//-------------------------------------------------------------------------------------
PyObject* Entity::pyGetViewRadius()
{
	return PyFloat_FromDouble(getViewRadius());
}

//-------------------------------------------------------------------------------------
PyObject* Entity::pyGetWitnesses()
{
	std::vector<Entity*> entities;

	WITNESS_IDS::iterator witer = witnesses_.begin();
	for (; witer != witnesses_.end(); ++witer)
	{
		Entity* pEntity = Cellapp::getSingleton().findEntity((*witer));
		if (pEntity == NULL || pEntity->pWitness() == NULL)
			continue;

		EntityCall* clientEntityCall = pEntity->clientEntityCall();
		if (clientEntityCall == NULL)
			continue;

		Network::Channel* pChannel = clientEntityCall->getChannel();
		if (pChannel == NULL)
			continue;

		// 这个可能性是存在的，例如数据来源于createWitnessFromStream()
		// 又如自己的entity还未在目标客户端上创建
		if (!pEntity->pWitness()->entityInView(id()))
			continue;

		entities.push_back(pEntity);
	}

	int i = 0;
	PyObject * pTuple = PyTuple_New(entities.size());

	std::vector<Entity*>::const_iterator iter = entities.begin();
	for (; iter != entities.end(); iter++, i++)
	{
		Py_INCREF(*iter);
		PyTuple_SET_ITEM(pTuple, i, *iter);
	}

	return pTuple;
}

//-------------------------------------------------------------------------------------
float Entity::getViewHystArea(void) const
{
	if(pWitness_)
		return pWitness_->viewHysteresisArea();
	if(pendingViewRadiusSet_)
		return pendingViewHysteresisArea_;
		
	return 0.0; 
}

//-------------------------------------------------------------------------------------
PyObject* Entity::pyGetViewHystArea()
{
	return PyFloat_FromDouble(getViewHystArea());
}

//-------------------------------------------------------------------------------------
bool Entity::stopMove()
{
	bool done = false;
	
	if(pMoveController_)
	{
		cancelController(pMoveController_->id());
		pMoveController_->destroy();
		pMoveController_.reset();
		done = true;
	}

	if(pTurnController_)
	{
		cancelController(pTurnController_->id());
		pTurnController_->destroy();
		pTurnController_.reset();
		done = true;
	}

	return done;
}

//-------------------------------------------------------------------------------------
PyObject* Entity::pycanNavigate()
{
	if(canNavigate())
	{
		Py_RETURN_TRUE;
	}

	Py_RETURN_FALSE;
}

//-------------------------------------------------------------------------------------
bool Entity::canNavigate()
{
	if(spaceID() <= 0)
		return false;

	Space* pSpace = Spaces::findSpace(spaceID());
	if(pSpace == NULL || !pSpace->isGood())
		return false;

	if(pSpace->pNavHandle() == NULL)
		return false;

	return true;
}

PyObject* Entity::pySetNavigationBlockCollider(PyObject_ptr shape, PyObject_ptr size)
{
	const bool hasName = PyUnicode_Check(shape);
	const bool box = hasName && PyUnicode_CompareWithASCIIString(shape, "box") == 0;
	if (!box && !(hasName && PyUnicode_CompareWithASCIIString(shape, "cylinder") == 0))
	{
		PyErr_SetString(PyExc_ValueError, "Expected shape 'box' or 'cylinder'.");
		return nullptr;
	}

	float width, colliderHeight, depth = 0.f;
	if (!(box ? PyArg_Parse(size, "(fff):setNavigationBlockCollider", &width, &colliderHeight, &depth) :
		PyArg_Parse(size, "(ff):setNavigationBlockCollider", &width, &colliderHeight)))
		return nullptr;
	NavigationCollider collider{box ? NavigationCollider::BlockBox : NavigationCollider::BlockCylinder,
		width, colliderHeight, depth};
	if (!collider.valid())
	{
		PyErr_SetString(PyExc_ValueError, "Collider dimensions must be finite and positive.");
		return nullptr;
	}

	if (!isReal() || isDestroyed())
		Py_RETURN_FALSE;
	auto* space = Spaces::findSpace(spaceID());
	if (!space || !registerNavigationObstacle(*space, collider))
		Py_RETURN_FALSE;

	// 只有新配置被 TileCache 接受才替换旧模式。
	collider.geometryRevision = space->geometryRevision();
	navigationCollider_ = collider;
	Py_RETURN_TRUE;
}

bool Entity::registerNavigationObstacle(Space& space, const NavigationCollider& collider)
{
	if (!space.isGood())
		return false;
	const auto handle = space.pNavHandle();
	const int navLayer = layer();
	auto* cache = handle && handle->type() == NavigationHandle::NAV_MESH ?
		static_cast<NavMeshHandle*>(handle.get())->tileCache(navLayer) : nullptr;
	const auto& pos = position();
	const bool box = collider.mode == NavigationCollider::BlockBox;
	const NavigationObstacle obstacle{box ? NavigationObstacle::Box : NavigationObstacle::Cylinder,
		{pos.x, pos.y, pos.z}, {collider.width, collider.height, collider.depth}, box ? direction().yaw() : 0.f};
	if (!cache || !cache->setObstacle(id(), obstacle))
		return false;
	if (obstacleNavHandle_.get() != handle.get() || obstacleLayer_ != navLayer)
		removeNavigationObstacle();
	obstacleNavHandle_ = handle;
	obstacleLayer_ = navLayer;
	return true;
}

PyObject* Entity::pySetNavigationAvoidCollider(float radius, float height)
{
	const NavigationCollider collider{NavigationCollider::Avoid, radius, height};
	if (!collider.valid())
	{
		PyErr_SetString(PyExc_ValueError, "Expected radius in (0, 5] and finite positive height.");
		return nullptr;
	}
	if (!isReal() || isDestroyed())
		Py_RETURN_FALSE;

	applyNavigationCollider(collider);
	Py_RETURN_TRUE;
}

PyObject* Entity::pyClearNavigationCollider()
{
	if (isReal())
		applyNavigationCollider({});
	Py_RETURN_NONE;
}

PyObject* Entity::pyGetNavigationColliderMode()
{
	if (navigationCollider_.mode == NavigationCollider::Avoid)
		return PyUnicode_FromString("avoid");
	if (navigationCollider_.blocks())
		if (auto* space = Spaces::findSpace(spaceID()); space && navigationCollider_.geometryRevision == space->geometryRevision())
			return PyUnicode_FromString("block");
	return PyUnicode_FromString("none");
}

void Entity::applyNavigationCollider(const NavigationCollider& collider)
{
	navigationCollider_ = collider;
	if (collider.blocks())
	{
		// 旧映射的 Ghost 消息可能比管理器的换图通知晚到。
		if (auto* space = Spaces::findSpace(spaceID()); space && collider.geometryRevision < space->geometryRevision())
			navigationCollider_ = {};
	}
	if (navigationCollider_.blocks())
		refreshNavigationObstacle();
	else
		removeNavigationObstacle();
}

void Entity::clearNavigationBlockCollider()
{
	if (navigationCollider_.blocks())
		applyNavigationCollider({});
}

void Entity::removeNavigationObstacle()
{
	if (!obstacleNavHandle_)
		return;
	static_cast<NavMeshHandle*>(obstacleNavHandle_.get())->tileCache(obstacleLayer_)->removeObstacle(id());
	obstacleNavHandle_.clear();
}

void Entity::refreshNavigationObstacle()
{
	// 当前位置不可登记时只撤掉旧注册；实体移回后仍能恢复原配置。
	auto* space = Spaces::findSpace(spaceID());
	if (!space || navigationCollider_.geometryRevision != space->geometryRevision() ||
		!registerNavigationObstacle(*space, navigationCollider_))
		removeNavigationObstacle();
}

//-------------------------------------------------------------------------------------
bool Entity::navigatePathPoints(std::vector<Position3D>& outPaths, const Position3D& destination,
	float maxSearchDistance, int8 layer, std::vector<dtPolyRef>* polygons, dtPolyRef* startPolygon)
{
	Space* pSpace = Spaces::findSpace(spaceID());
	if(pSpace == NULL || !pSpace->isGood())
	{
		ERROR_MSG(fmt::format("Entity::navigatePathPoints(): not found space({}), entityID({})!\n",
			spaceID(), id()));

		return false;
	}

	NavigationHandlePtr pNavHandle = pSpace->pNavHandle();

	if(!pNavHandle)
	{
		WARNING_MSG(fmt::format("Entity::navigatePathPoints(): space({}), entityID({}), not found navhandle!\n",
			spaceID(), id()));

		return false;
	}

	const int count = (polygons || startPolygon) && pNavHandle->type() == NavigationHandle::NAV_MESH ?
		static_cast<NavMeshHandle*>(pNavHandle.get())->findStraightPath(layer, position_, destination,
			maxSearchDistance, outPaths, polygons, startPolygon) :
		pNavHandle->findStraightPath(layer, position_, destination, maxSearchDistance, outPaths);
	if (count < 0)
	{
		return false;
	}

	std::vector<Position3D>::iterator iter = outPaths.begin();
	while(iter != outPaths.end())
	{
		Vector3 movement = (*iter) - position_;
		if(KBEVec3LengthSq(&movement) <= 0.00001f * 0.00001f)
		{
			iter++;
			continue;
		}

		break;
	}

	// 第一个坐标点是当前位置，因此可以过滤掉
	if (iter != outPaths.begin())
	{
		outPaths.erase(outPaths.begin(), iter);
	}

	return true;
}

//-------------------------------------------------------------------------------------
PyObject* Entity::pyNavigatePathPoints(PyObject_ptr pyDestination, float maxSearchDistance, int8 layer)
{
	Position3D destination;

	if(!PySequence_Check(pyDestination))
	{
		PyErr_Format(PyExc_TypeError, "%s::navigatePathPoints: args1(position) not is PySequence!", scriptName());
		PyErr_PrintEx(0);
		return 0;
	}

	if(PySequence_Size(pyDestination) != 3)
	{
		PyErr_Format(PyExc_TypeError, "%s::navigatePathPoints: args1(position) invalid!", scriptName());
		PyErr_PrintEx(0);
		return 0;
	}

	// 将坐标信息提取出来
	script::ScriptVector3::convertPyObjectToVector3(destination, pyDestination);

	std::vector<Position3D> outPaths;
	navigatePathPoints(outPaths, destination, maxSearchDistance, layer);
	
	PyObject* pyList = PyList_New(outPaths.size());

	int i = 0;
	std::vector<Position3D>::iterator iter = outPaths.begin();
	for(; iter != outPaths.end(); ++iter)
	{
		script::ScriptVector3 *pos = new script::ScriptVector3(*iter);
		Py_INCREF(pos);
		PyList_SET_ITEM(pyList, i++, pos);
	}

	return pyList;
}

//-------------------------------------------------------------------------------------
uint32 Entity::navigate(const Position3D& destination, float velocity, float distance, float maxMoveDistance, float maxSearchDistance,
	bool faceMovement, int8 layer, PyObject* userData, bool useDetour)
{
	if (velocity <= 0.f || !std::isfinite(velocity))
		return 0;

	VECTOR_POS3D_PTR paths_ptr( new std::vector<Position3D>() );
	std::vector<dtPolyRef> polygons;
	dtPolyRef startPolygon = NavMeshHandle::INVALID_NAVMESH_POLYREF;
	navigatePathPoints(*paths_ptr, destination, maxSearchDistance, layer, &polygons, useDetour ? &startPolygon : nullptr);
	if (paths_ptr->size() <= 0)
	{
		return 0;
	}

	velocity = velocity / g_kbeSrvConfig.gameUpdateHertz();

	if (useDetour && pMoveController_)
	{
		// 高频 Detour 重定向复用现有 handler，避免 stopMove() 到下一 Tick 之间出现移动空窗。
		// Reuse the active Detour handler during frequent retargeting to avoid a movement gap between ticks.
		MoveController* pCurrentMoveController = static_cast<MoveController*>(pMoveController_.get());
		if (pCurrentMoveController->resetNavigate(destination, velocity, distance,
			faceMovement, maxMoveDistance, maxSearchDistance, paths_ptr, layer, userData, startPolygon, polygons))
		{
			return pCurrentMoveController->id();
		}
	}

	stopMove();

	KBEShared_ptr<Controller> p(new MoveController(this, NULL));
	NavigateHandler* handler;
	if (useDetour)
	{
		handler = new NavigateHandler(p, destination, velocity, distance,
			faceMovement, maxMoveDistance, layer, paths_ptr, userData, startPolygon, std::move(polygons));
	}
	else
	{
		handler = new NavigateHandler(p, destination, velocity,
			distance, faceMovement, maxMoveDistance, paths_ptr, userData, layer);
		handler->pathPolygons(std::move(polygons));
	}
	handler->maxSearchDistance(maxSearchDistance);

	bool ret = pControllers_->add(p);
	KBE_ASSERT(ret);

	pMoveController_ = p;
	return p->id();
}

//-------------------------------------------------------------------------------------
PyObject* Entity::pyNavigate(PyObject_ptr pyDestination, float velocity, float distance, float maxMoveDistance, float maxDistance,
								 int8 faceMovement, int8 layer, PyObject_ptr userData)
{
	if(!isReal())
	{
		PyErr_Format(PyExc_AssertionError, "%s::navigate: not is real entity(%d).", 
			scriptName(), id());
		PyErr_PrintEx(0);
		return 0;
	}

	if(this->isDestroyed())
	{
		PyErr_Format(PyExc_AssertionError, "%s::navigate: %d is destroyed!\n",		
			scriptName(), id());		
		PyErr_PrintEx(0);
		return 0;
	}

	Position3D destination;

	if(!PySequence_Check(pyDestination))
	{
		PyErr_Format(PyExc_TypeError, "%s::navigate: args1(position) not is PySequence!", scriptName());
		PyErr_PrintEx(0);
		return 0;
	}

	if(PySequence_Size(pyDestination) != 3)
	{
		PyErr_Format(PyExc_TypeError, "%s::navigate: args1(position) invalid!", scriptName());
		PyErr_PrintEx(0);
		return 0;
	}

	// 将坐标信息提取出来
	script::ScriptVector3::convertPyObjectToVector3(destination, pyDestination);

	return PyLong_FromLong(navigate(destination, velocity, distance, maxMoveDistance, 
		maxDistance, faceMovement > 0, layer, userData));
}

//-------------------------------------------------------------------------------------
PyObject* Entity::pyNavigateToDetour(PyObject_ptr pyDestination, float velocity, float distance,
	float maxMoveDistance, float maxDistance, int8 faceMovement, int8 layer, PyObject_ptr userData)
{
	if(!isReal())
	{
		PyErr_Format(PyExc_AssertionError, "%s::navigateToDetour: not is real entity(%d).",
			scriptName(), id());
		PyErr_PrintEx(0);
		return 0;
	}

	if(this->isDestroyed())
	{
		PyErr_Format(PyExc_AssertionError, "%s::navigateToDetour: %d is destroyed!\n",
			scriptName(), id());
		PyErr_PrintEx(0);
		return 0;
	}

	if(!PySequence_Check(pyDestination) || PySequence_Size(pyDestination) != 3)
	{
		PyErr_Format(PyExc_TypeError, "%s::navigateToDetour: args1(position) invalid!", scriptName());
		PyErr_PrintEx(0);
		return 0;
	}

	Position3D destination;
	script::ScriptVector3::convertPyObjectToVector3(destination, pyDestination);

	return PyLong_FromLong(navigate(destination, velocity, distance, maxMoveDistance,
		maxDistance, faceMovement > 0, layer, userData, true));
}

//-------------------------------------------------------------------------------------
bool Entity::getRandomPoints(std::vector<Position3D>& outPoints, const Position3D& centerPos,
	float maxRadius, uint32 maxPoints, int8 layer)
{
	Space* pSpace = Spaces::findSpace(spaceID());
	if(pSpace == NULL || !pSpace->isGood())
	{
		ERROR_MSG(fmt::format("Entity::getRandomPoints(): not found space({}), entityID({})!\n",
			spaceID(), id()));

		return false;
	}

	NavigationHandlePtr pNavHandle = pSpace->pNavHandle();

	if(!pNavHandle)
	{
		WARNING_MSG(fmt::format("Entity::getRandomPoints(): space({}), entityID({}), not found navhandle!\n",
			spaceID(), id()));
		return false;
	}

	return pNavHandle->findRandomPointAroundCircle(layer, centerPos, outPoints, maxPoints, maxRadius) > 0;
}

//-------------------------------------------------------------------------------------
PyObject* Entity::pyGetRandomPoints(PyObject_ptr pyCenterPos, float maxRadius, uint32 maxPoints, int8 layer)
{
	Position3D centerPos;

	if (!PySequence_Check(pyCenterPos))
	{
		PyErr_Format(PyExc_TypeError, "%s::getRandomPoints: args1(position) not is PySequence!", scriptName());
		PyErr_PrintEx(0);
		return 0;
	}

	if (PySequence_Size(pyCenterPos) != 3)
	{
		PyErr_Format(PyExc_TypeError, "%s::getRandomPoints: args1(position) invalid!", scriptName());
		PyErr_PrintEx(0);
		return 0;
	}

	// 将坐标信息提取出来
	script::ScriptVector3::convertPyObjectToVector3(centerPos, pyCenterPos);

	std::vector<Position3D> outPoints;
	getRandomPoints(outPoints, centerPos, maxRadius, maxPoints, layer);
	
	PyObject* pyList = PyList_New(outPoints.size());

	int i = 0;
	std::vector<Position3D>::iterator iter = outPoints.begin();
	for (; iter != outPoints.end(); ++iter)
	{
		script::ScriptVector3 *pos = new script::ScriptVector3(*iter);
		PyList_SET_ITEM(pyList, i++, pos);
	}

	return pyList;
}

//-------------------------------------------------------------------------------------
uint32 Entity::moveToPoint(const Position3D& destination, float velocity, float distance, PyObject* userData, 
						 bool faceMovement, bool moveVertically)
{
	stopMove();

	velocity = velocity / g_kbeSrvConfig.gameUpdateHertz();

	KBEShared_ptr<Controller> p(new MoveController(this, NULL));

	new MoveToPointHandler(p, layer(), destination, velocity, 
		distance, faceMovement, moveVertically, userData);

	bool ret = pControllers_->add(p);
	KBE_ASSERT(ret);
	
	pMoveController_ = p;
	return p->id();
}

//-------------------------------------------------------------------------------------
PyObject* Entity::pyMoveToPoint(PyObject_ptr pyDestination, float velocity, float distance, PyObject_ptr userData,
								 int32 faceMovement, int32 moveVertically)
{
	if(!isReal())
	{
		PyErr_Format(PyExc_AssertionError, "%s::moveToPoint: not is real entity(%d).", 
			scriptName(), id());
		PyErr_PrintEx(0);
		return 0;
	}

	if(this->isDestroyed())
	{
		PyErr_Format(PyExc_AssertionError, "%s::moveToPoint: %d is destroyed!\n",		
			scriptName(), id());		
		PyErr_PrintEx(0);
		return 0;
	}

	Position3D destination;

	if(!PySequence_Check(pyDestination))
	{
		PyErr_Format(PyExc_TypeError, "%s::moveToPoint: args1(position) not is PySequence!", scriptName());
		PyErr_PrintEx(0);
		return 0;
	}

	if(PySequence_Size(pyDestination) != 3)
	{
		PyErr_Format(PyExc_TypeError, "%s::moveToPoint: args1(position) invalid!", scriptName());
		PyErr_PrintEx(0);
		return 0;
	}

	// 将坐标信息提取出来
	script::ScriptVector3::convertPyObjectToVector3(destination, pyDestination);

	return PyLong_FromLong(moveToPoint(destination, velocity, distance, userData, faceMovement > 0, moveVertically > 0));
}

//-------------------------------------------------------------------------------------
uint32 Entity::moveToEntity(ENTITY_ID targetID, float velocity, float distance, PyObject* userData, 
						 bool faceMovement, bool moveVertically, const Position3D& offsetPos)
{
	stopMove();

	velocity = velocity / g_kbeSrvConfig.gameUpdateHertz();

	KBEShared_ptr<Controller> p(new MoveController(this, NULL));

	new MoveToEntityHandler(p, targetID, velocity, distance,
		faceMovement, moveVertically, userData, offsetPos);

	bool ret = pControllers_->add(p);
	KBE_ASSERT(ret);
	
	pMoveController_ = p;
	return p->id();
}

//-------------------------------------------------------------------------------------
PyObject* Entity::__py_pyMoveToEntity(PyObject* self, PyObject* args)
{
	Py_ssize_t currargsSize = PyTuple_Size(args);
	Entity* pobj = static_cast<Entity*>(self);

	if (!pobj->isReal())
	{
		PyErr_Format(PyExc_AssertionError, "%s::MoveToEntity: not is real entity(%d).",
			pobj->scriptName(), pobj->id());
		PyErr_PrintEx(0);
		return 0;
	}

	if (pobj->isDestroyed())
	{
		PyErr_Format(PyExc_AssertionError, "%s::moveToEntity: %d is destroyed!\n",
			pobj->scriptName(), pobj->id());
		PyErr_PrintEx(0);
		return 0;
	}

	ENTITY_ID targetID = 0;
	float velocity = 0.0, distance = 0.0;
	PyObject* userData = NULL, *pyOffset = NULL;
	int32 faceMovement = 0, moveVertically = 0;

	if (currargsSize == 6)
	{
		if (!PyArg_ParseTuple(args, "iffOii", &targetID, &velocity, &distance, &userData, &faceMovement, &moveVertically))
		{
			PyErr_Format(PyExc_TypeError, "%s::moveToEntity: args error! entity(%d)",
				pobj->scriptName(), pobj->id());
			PyErr_PrintEx(0);
			return 0;
		}
	}
	else if (currargsSize == 7)
	{
		if (!PyArg_ParseTuple(args, "iffOiiO", &targetID, &velocity, &distance, &userData, &faceMovement, &moveVertically, &pyOffset))
		{
			PyErr_Format(PyExc_TypeError, "%s::moveToEntity: args error! entity(%d)",
				pobj->scriptName(), pobj->id());
			PyErr_PrintEx(0);
			return 0;
		}
	}

	Position3D offsetPos;
	if (pyOffset && pyOffset != Py_None)
	{
		// 将坐标信息提取出来
		script::ScriptVector3::convertPyObjectToVector3(offsetPos, pyOffset);
	}

	return PyLong_FromLong(pobj->moveToEntity(targetID, velocity, distance, userData, faceMovement > 0, moveVertically > 0, offsetPos));
}

//-------------------------------------------------------------------------------------
void Entity::onMove(uint32 controllerId, int layer, const Position3D& oldPos, PyObject* userarg)
{
	if(this->isDestroyed())
		return;

	SCOPED_PROFILE(ONMOVE_PROFILE);

	bufferOrExeCallback(const_cast<char*>("onMove"),
		Py_BuildValue(const_cast<char*>("(IO)"), controllerId, userarg));
}

void Entity::onNavigationBlockChanged(const char* change, int layer)
{
	bufferOrExeCallback("onNavigationBlockChanged", Py_BuildValue("(si)", change, layer));
}

//-------------------------------------------------------------------------------------
void Entity::onMoveOver(uint32 controllerId, int layer, const Position3D& oldPos, PyObject* userarg)
{
	if(this->isDestroyed())
		return;

	if(pMoveController_ == NULL)
		return;
	
	pMoveController_->destroy();
	pMoveController_.reset();

	SCOPED_PROFILE(SCRIPTCALL_PROFILE);

	bufferOrExeCallback(const_cast<char*>("onMoveOver"),
		Py_BuildValue(const_cast<char*>("(IO)"), controllerId, userarg));
}

//-------------------------------------------------------------------------------------
void Entity::onMoveFailure(uint32 controllerId, PyObject* userarg)
{
	if(this->isDestroyed())
		return;

	if(pMoveController_ == NULL)
		return;
	
	pMoveController_->destroy();
	pMoveController_.reset();

	SCOPED_PROFILE(SCRIPTCALL_PROFILE);

	bufferOrExeCallback(const_cast<char*>("onMoveFailure"),
		Py_BuildValue(const_cast<char*>("(IO)"), controllerId, userarg));
}

//-------------------------------------------------------------------------------------
float Entity::accelerate(const char* type, float acceleration)
{
	acceleration = acceleration / g_kbeSrvConfig.gameUpdateHertz();

	if (strcmp(type, "Movement") == 0)
	{
		MoveController* pMoveController = static_cast<MoveController*>(pMoveController_.get());
		if (pMoveController != NULL)
		{
			float velocity = pMoveController->velocity() + acceleration;
			pMoveController->velocity(velocity);
			return velocity * g_kbeSrvConfig.gameUpdateHertz();
		}
	}
	else if (strcmp(type, "Turn") == 0)
	{
		TurnController* pTurnController = static_cast<TurnController*>(pTurnController_.get());
		if (pTurnController != NULL)
		{
			float velocity = pTurnController->velocity() + acceleration;
			pTurnController->velocity(velocity);
			return velocity * g_kbeSrvConfig.gameUpdateHertz();
		}
	}
	else
	{
		PyErr_Format(PyExc_AssertionError, "%s::accelerate: %d type error! only support[\"Movement\",\"Turn\"]\n",
			scriptName(), id());
		PyErr_PrintEx(0);
		return 0.f;
	}

	return 0.f;
}

//-------------------------------------------------------------------------------------
PyObject* Entity::pyAccelerate(const_charptr type, float acceleration)
{
	if (!isReal())
	{
		PyErr_Format(PyExc_AssertionError, "%s::accelerate: not is real entity(%d).",
			scriptName(), id());
		PyErr_PrintEx(0);
		return 0;
	}

	if (this->isDestroyed())
	{
		PyErr_Format(PyExc_AssertionError, "%s::accelerate: %d is destroyed!\n",
			scriptName(), id());
		PyErr_PrintEx(0);
		return 0;
	}

	return PyFloat_FromDouble(accelerate(type, acceleration));
}

//-------------------------------------------------------------------------------------
uint32 Entity::addYawRotator(float yaw, float velocity, PyObject* userData)
{
	stopMove();

	velocity = velocity / g_kbeSrvConfig.gameUpdateHertz();

	KBEShared_ptr<Controller> p(new TurnController(this, NULL));

	Direction3D dir;
	dir.yaw(yaw);

	new RotatorHandler(p, dir, velocity,
		userData);

	bool ret = pControllers_->add(p);
	KBE_ASSERT(ret);

	pTurnController_ = p;
	return p->id();
}

//-------------------------------------------------------------------------------------
PyObject* Entity::pyAddYawRotator(float yaw, float velocity, PyObject* userData)
{
	if (!isReal())
	{
		PyErr_Format(PyExc_AssertionError, "%s::addYawRotator: not is real entity(%d).",
			scriptName(), id());
		PyErr_PrintEx(0);
		return 0;
	}

	if (this->isDestroyed())
	{
		PyErr_Format(PyExc_AssertionError, "%s::addYawRotator: %d is destroyed!\n",
			scriptName(), id());
		PyErr_PrintEx(0);
		return 0;
	}

	return PyLong_FromLong(addYawRotator(yaw, velocity, userData));
}

//-------------------------------------------------------------------------------------
void Entity::onTurn(uint32 controllerId, PyObject* userarg)
{
	if (this->isDestroyed())
		return;

	pTurnController_.reset();

	SCOPED_PROFILE(SCRIPTCALL_PROFILE);

	bufferOrExeCallback(const_cast<char*>("onTurn"),
		Py_BuildValue(const_cast<char*>("(IO)"), controllerId, userarg));
}

//-------------------------------------------------------------------------------------
void Entity::debugView()
{
	if(pWitness_ == NULL)
	{
		Cellapp::getSingleton().getScript().pyPrint(fmt::format("{}::debugView: {} has no witness!", scriptName(), this->id()));
		return;
	}
	
	int pending = 0;
	Witness::VIEW_ENTITIES::iterator iter = pWitness_->viewEntities().begin();
	for (; iter != pWitness_->viewEntities().end(); ++iter)
	{
		Entity* pEntity = (*iter)->pEntity();

		if(pEntity)
		{
			if(((*iter)->flags() & ENTITYREF_FLAG_ENTER_CLIENT_PENDING) > 0)
				pending++;
		}
	}

	Cellapp::getSingleton().getScript().pyPrint(fmt::format("{}::debugView: {} size={}, Seen={}, Pending={}, viewRadius={}, viewHyst={}", scriptName(), this->id(), 
		pWitness_->viewEntitiesMap().size(), pWitness_->viewEntitiesMap().size() - pending, pending, pWitness_->viewRadius(), pWitness_->viewHysteresisArea()));

	iter = pWitness_->viewEntities().begin();
	for(; iter != pWitness_->viewEntities().end(); ++iter)
	{
		Entity* pEntity = (*iter)->pEntity();
		Position3D epos;
		float dist = 0.0f;

		if(pEntity)
		{
			epos = pEntity->position();
			Vector3 distvec = epos - this->position();
			dist = KBEVec3Length(&distvec);
		}

		Cellapp::getSingleton().getScript().pyPrint(fmt::format("{7}::debugView: {0} {1}({2}), position({3}.{4}.{5}), dist={6}, Seen={8}", 
			this->id(), 
			(pEntity != NULL ? pEntity->scriptName() : "unknown"),
			(*iter)->id(),
			epos.x, epos.y, epos.z,
			dist,
			this->scriptName(), (((*iter)->flags() & ENTITYREF_FLAG_ENTER_CLIENT_PENDING) ? "false" : "true")));
	}
}

//-------------------------------------------------------------------------------------
PyObject* Entity::pyDebugView()
{
	if(!isReal())
	{
		PyErr_Format(PyExc_AssertionError, "%s::debugView: not is real entity(%d).", 
			scriptName(), id());
		PyErr_PrintEx(0);
		return 0;
	}

	if (!hasFlags(ENTITY_FLAGS_DESTROYING) && this->isDestroyed())
	{
		PyErr_Format(PyExc_AssertionError, "%s::debugView: %d is destroyed!\n",		
			scriptName(), id());		
		PyErr_PrintEx(0);
		return 0;
	}

	debugView();
	S_Return;
}

//-------------------------------------------------------------------------------------
PyObject* Entity::__py_pyEntitiesInView(PyObject* self, PyObject* args)
{
	Entity* pobj = static_cast<Entity*>(self);

	int argCount = (int)PyTuple_Size(args);
	if (argCount > 1)
	{
		PyErr_Format(PyExc_TypeError, "%s::entitiesInView(): args error!", pobj->scriptName());
		PyErr_PrintEx(0);
		return 0;
	}

	bool pending = false;
	if (!PyArg_ParseTuple(args, "|b", &pending))
	{
		PyErr_Format(PyExc_TypeError, "%s::entitiesInView(): args error!", pobj->scriptName());
		PyErr_PrintEx(0);
		return 0;
	}

	return pobj->entitiesInView(pending);
}

//-------------------------------------------------------------------------------------
PyObject* Entity::entitiesInView(bool pending)
{
	if (!isReal())
	{
		PyErr_Format(PyExc_AssertionError, "%s::entitiesInView: not is real entity(%d).",
			scriptName(), id());
		PyErr_PrintEx(0);
		return 0;
	}

	if (this->isDestroyed())
	{
		PyErr_Format(PyExc_AssertionError, "%s::entitiesInView: %d is destroyed!\n",
			scriptName(), id());
		PyErr_PrintEx(0);
		return 0;
	}

	if (!pWitness_)
		return serverView_ ? serverView_->entities() : PyList_New(0);

	PyObject* pyList = PyList_New(0);
	Witness::VIEW_ENTITIES::iterator iter = pWitness_->viewEntities().begin();

	for (; iter != pWitness_->viewEntities().end(); ++iter)
	{
		Entity* pEntity = (*iter)->pEntity();

		if (pEntity && (pending || (pEntity->flags() & ENTITYREF_FLAG_ENTER_CLIENT_PENDING) <= 0))
		{
			PyList_Append(pyList, pEntity);
		}
	}

	return pyList;
}

//-------------------------------------------------------------------------------------
PyObject* Entity::__py_pyEntitiesInRange(PyObject* self, PyObject* args)
{
	Py_ssize_t currargsSize = PyTuple_Size(args);
	Entity* pobj = static_cast<Entity*>(self);

	if (!pobj->isReal())
	{
		PyErr_Format(PyExc_AssertionError, "%s::entitiesInRange: not is real entity(%d).",
			pobj->scriptName(), pobj->id());
		PyErr_PrintEx(0);
		return 0;
	}

	PyObject* pyPosition = NULL, *pyEntityType = NULL;
	float radius = 0.f;

	if (pobj->isDestroyed() && !pobj->hasFlags(ENTITY_FLAGS_DESTROYING) /* 允许在销毁期间调用 */)
	{
		PyErr_Format(PyExc_TypeError, "%s::entitiesInRange: entity(%d) is destroyed!",
			pobj->scriptName(), pobj->id());
		PyErr_PrintEx(0);
		return 0;
	}

	if (currargsSize == 1)
	{
		if (!PyArg_ParseTuple(args, "f", &radius))
		{
			PyErr_Format(PyExc_TypeError, "%s::entitiesInRange: args error! entity(%d)",
				pobj->scriptName(), pobj->id());
			PyErr_PrintEx(0);
			return 0;
		}
	}
	else if (currargsSize == 2)
	{
		if (!PyArg_ParseTuple(args, "fO", &radius, &pyEntityType))
		{
			PyErr_Format(PyExc_TypeError, "%s::entitiesInRange: args error! entity(%d)",
				pobj->scriptName(), pobj->id());
			PyErr_PrintEx(0);
			return 0;
		}

		if (pyEntityType && pyEntityType != Py_None && !PyUnicode_Check(pyEntityType))
		{
			PyErr_Format(PyExc_TypeError, "%s::entitiesInRange: args(entityType) error! entity(%d)",
				pobj->scriptName(), pobj->id());
			PyErr_PrintEx(0);
			return 0;
		}

	}
	else if (currargsSize == 3)
	{
		if (!PyArg_ParseTuple(args, "fOO", &radius, &pyEntityType, &pyPosition))
		{
			PyErr_Format(PyExc_TypeError, "%s::entitiesInRange: args error! entity(%d)",
				pobj->scriptName(), pobj->id());
			PyErr_PrintEx(0);
			return 0;
		}

		if (pyEntityType && pyEntityType != Py_None && !PyUnicode_Check(pyEntityType))
		{
			PyErr_Format(PyExc_TypeError, "%s::entitiesInRange: args(entityType) error! entity(%d)",
				pobj->scriptName(), pobj->id());
			PyErr_PrintEx(0);
			return 0;
		}

		if (pyPosition != Py_None && (!PySequence_Check(pyPosition) || PySequence_Size(pyPosition) < 3))
		{
			PyErr_Format(PyExc_TypeError, "%s::entitiesInRange: args(position) error! entity(%d)",
				pobj->scriptName(), pobj->id());
			PyErr_PrintEx(0);
			return 0;
		}
	}
	else
	{
		PyErr_Format(PyExc_TypeError, "%s::entitiesInRange: args error! entity(%d)",
			pobj->scriptName(), pobj->id());
		PyErr_PrintEx(0);
		return 0;
	}

	const char* pEntityType = NULL;
	Position3D originpos;

	// 将坐标信息提取出来
	if (pyPosition && pyPosition != Py_None)
	{
		script::ScriptVector3::convertPyObjectToVector3(originpos, pyPosition);
	}
	else
	{
		originpos = pobj->position();
	}

	if (pyEntityType && pyEntityType != Py_None)
	{
		pEntityType = PyUnicode_AsUTF8AndSize(pyEntityType, NULL);
	}

	int entityUType = -1;

	if (pEntityType)
	{
		ScriptDefModule* sm = EntityDef::findScriptModule(pEntityType);
		if (sm == NULL)
		{
			return PyList_New(0);
		}

		entityUType = sm->getUType();
	}

	std::vector<Entity*> findentities;

	// 用户总是期望在entity附近搜寻， 因此我们从身边搜索
	const auto& filter = pobj->aoiFilter();
	EntityCoordinateNode::entitiesInRange(findentities, pobj->pEntityCoordinateNode(),
		originpos, radius, entityUType, filter.all() ? nullptr : &filter);

	PyObject* pyList = PyList_New(findentities.size());

	std::vector<Entity*>::iterator iter = findentities.begin();
	int i = 0;
	for (; iter != findentities.end(); ++iter)
	{
		Entity* pEntity = (*iter);

		Py_INCREF(pEntity);
		PyList_SET_ITEM(pyList, i++, pEntity);
	}

	return pyList;
}

//-------------------------------------------------------------------------------------
void Entity::_sendBaseTeleportResult(ENTITY_ID sourceEntityID, COMPONENT_ID sourceBaseAppID, SPACE_ID spaceID, SPACE_ID lastSpaceID, bool fromCellTeleport)
{
	Components::ComponentInfos* cinfos = Components::getSingleton().findComponent(sourceBaseAppID);
	if(cinfos != NULL && cinfos->pChannel != NULL)
	{
		Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
		(*pBundle).newMessage(BaseappInterface::onTeleportCB);
		(*pBundle) << sourceEntityID;
		BaseappInterface::onTeleportCBArgs2::staticAddToBundle((*pBundle), spaceID, fromCellTeleport);
		cinfos->pChannel->send(pBundle);
	}
}

//-------------------------------------------------------------------------------------
PyObject* Entity::pyTeleport(PyObject* nearbyMBRef, PyObject* pyposition, PyObject* pydirection)
{
	if(!isReal())
	{
		PyErr_Format(PyExc_AssertionError, "%s::teleport: not is real entity(%d).", 
			scriptName(), id());
		PyErr_PrintEx(0);
		return 0;
	}

	if(this->isDestroyed())
	{
		PyErr_Format(PyExc_AssertionError, "%s::teleport: %d is destroyed!\n",		
			scriptName(), id());		
		PyErr_PrintEx(0);
		return 0;
	}

	Space* currspace = Spaces::findSpace(this->spaceID());
	if(currspace == NULL || !currspace->isGood())
	{
		PyErr_Format(PyExc_Exception, "%s::teleport: %d, current space has been destroyed!\n", scriptName(), id());
		PyErr_PrintEx(0);
		return 0;
	}
	
	if(!PySequence_Check(pyposition) || PySequence_Size(pyposition) != 3)
	{
		PyErr_Format(PyExc_Exception, "%s::teleport: %d position not is Sequence!\n", scriptName(), id());
		PyErr_PrintEx(0);
		return 0;
	}

	if(!PySequence_Check(pydirection) || PySequence_Size(pydirection) != 3)
	{
		PyErr_Format(PyExc_Exception, "%s::teleport: %d direction not is Sequence!\n", scriptName(), id());
		PyErr_PrintEx(0);
		return 0;
	}

	Position3D pos;
	Direction3D dir;

	PyObject* pyitem = PySequence_GetItem(pyposition, 0);
	pos.x = (float)PyFloat_AsDouble(pyitem);
	Py_DECREF(pyitem);

	pyitem = PySequence_GetItem(pyposition, 1);
	pos.y = (float)PyFloat_AsDouble(pyitem);
	Py_DECREF(pyitem);

	pyitem = PySequence_GetItem(pyposition, 2);
	pos.z = (float)PyFloat_AsDouble(pyitem);
	Py_DECREF(pyitem);

	pyitem = PySequence_GetItem(pydirection, 0);
	dir.roll((float)PyFloat_AsDouble(pyitem));
	Py_DECREF(pyitem);

	pyitem = PySequence_GetItem(pydirection, 1);
	dir.pitch((float)PyFloat_AsDouble(pyitem));
	Py_DECREF(pyitem);

	pyitem = PySequence_GetItem(pydirection, 2);
	dir.yaw((float)PyFloat_AsDouble(pyitem));
	Py_DECREF(pyitem);
	
	teleport(nearbyMBRef, pos, dir);
	S_Return;
}

//-------------------------------------------------------------------------------------
void Entity::teleportRefEntity(Entity* entity, Position3D& pos, Direction3D& dir)
{
	if(entity == NULL)
	{
		PyErr_Format(PyExc_Exception, "%s::teleport: %d nearbyEntityRef is null!\n", scriptName(), id());
		PyErr_PrintEx(0);

		onTeleportFailure();
		return;
	}
	EntityPtr target(entity);
	
	SPACE_ID lastSpaceID = this->spaceID();
	
	/* 即使entity已经销毁， 但内存未释放时spaceID应该是正确的， 所以理论可以找到space
	if(entity->isDestroyed())
	{
		ERROR_MSG("Entity::teleport: nearbyMBRef is destroyed!\n");
		onTeleportFailure();
		return;
	}
	*/

	/* 即使是ghost， 但space肯定是在当前cell上， 直接操作应该不会有问题
	if(!entity->isReal())
	{
		ERROR_MSG("Entity::teleport: nearbyMBRef is ghost!\n");
		onTeleportFailure();
		return;
	}
	*/

	SPACE_ID spaceID = entity->spaceID();

	// 如果是相同space则为本地跳转
	if(spaceID == this->spaceID())
	{
		teleportLocal(entity, pos, dir);
	}
	else
	{
		// 否则为当前cellapp上的space， 那么我们也能够直接执行操作
		Space* currspace = Spaces::findSpace(this->spaceID());
		Space* space = Spaces::findSpace(spaceID);

		// 如果要跳转的space不存在或者引用的entity是这个space的创建者且已经销毁， 那么都应该是跳转失败
		if (!currspace || !currspace->isGood())
		{
			onTeleportFailure();
			return;
		}
		if (space == NULL || !space->canAcceptNewEntities() || entity->isDestroyed())
		{
			if (entity->isDestroyed())
			{
				PyErr_Format(PyExc_Exception, "%s::teleport: %d, nearbyEntityRef has been destroyed!\n", scriptName(), id());
				PyErr_PrintEx(0);
			}
			else if (space != NULL && space->isGood())
			{
				WARNING_MSG(fmt::format("{}::teleport: target space({}) is not accepting new entities, entity={}.\n",
					scriptName(), spaceID, id()));
			}
			else
			{
				PyErr_Format(PyExc_Exception, "%s::teleport: %d, not found space(%d)!\n", scriptName(), id() % spaceID);
				PyErr_PrintEx(0);
			}

			onTeleportFailure();
			return;
		}

		auto& app = Cellapp::getSingleton();
		if (app.spacePartitioningEnabled() && baseEntityCall())
		{
			if (!app.prepareLocalTeleport(*this, spaceID, pos, dir, *entity) && !isDestroyed())
				onTeleportFailure();
			return;
		}

		moveToLocalSpace(*currspace, *space, pos, dir);
		if (!isDestroyed())
			onTeleportSuccess(entity, lastSpaceID);
	}
}

void Entity::moveToLocalSpace(Space& source, Space& target, const Position3D& pos, const Direction3D& dir)
{
	clearNavigationBlockCollider();
	source.removeEntity(this);
	setPositionAndDirection(pos, dir);
	target.addEntityAndEnterWorld(this);
}

//-------------------------------------------------------------------------------------
void Entity::teleportRefEntityCall(EntityCall* nearbyMBRef, Position3D& pos, Direction3D& dir)
{
	if(hasFlags(ENTITY_FLAGS_TELEPORT_START))
	{
		// BaseApp 尚未确认上一次迁移时，当前 Cell 仍是协议状态的一部分；继续迁移会让旧完成包命中已销毁的 Entity。
		// While BaseApp is still confirming the previous migration, this Cell remains part of that protocol state; another migration would leave the old completion targeting a destroyed Entity.
		WARNING_MSG(fmt::format("{}::teleport: entity={} rejected while migration is in progress.\n",
			scriptName(), id()));

		onTeleportFailure();
		return;
	}

	if (nearbyMBRef == NULL || nearbyMBRef->componentID() == 0 ||
		nearbyMBRef->componentID() == g_componentID)
	{
		// teleport() 仅在本地查不到目标实体后才进入此分支；若 EntityCall 仍指向当前
		// CellApp，它已经陈旧。继续执行会把 authoritative Entity 改成指向自身的 Ghost，
		// 后续所有 RPC 都会被 GhostManager 丢弃且无法自动恢复。
		// teleport() reaches this branch only after the local target lookup misses. A call
		// still pointing at this CellApp is therefore stale; proceeding would turn the
		// authoritative Entity into a self-routed Ghost whose RPCs are permanently dropped.
		WARNING_MSG(fmt::format("{}::teleport: entity={} rejected stale local target EntityCall, "
			"targetEntity={}, targetCellapp={}.\n",
			scriptName(), id(), nearbyMBRef != NULL ? nearbyMBRef->id() : 0,
			nearbyMBRef != NULL ? nearbyMBRef->componentID() : 0));

		onTeleportFailure();
		return;
	}
	
	if (!nearbyMBRef->isCellReal())
	{
		char buf[1024];
		nearbyMBRef->c_str(buf, 1024);

		PyErr_Format(PyExc_Exception, "%s::teleport: %d, nearbyRef error, not is cellEntityCall! curr=%s\n", 
			scriptName(), id(), buf);

		PyErr_PrintEx(0);

		onTeleportFailure();
		return;
	}

	auto* target = nearbyMBRef->getChannel();
	if (!target || target->isDestroyed() || target->condemn() != 0)
	{
		WARNING_MSG(fmt::format("{}::teleport: target CellApp {} is not connected, entity={}.\n",
			scriptName(), nearbyMBRef->componentID(), id()));
		onTeleportFailure();
		return;
	}
	if (auto* base = baseEntityCall())
	{
		auto* channel = base->getChannel();
		if (!channel || channel->isDestroyed() || channel->condemn() != 0)
		{
			WARNING_MSG(fmt::format("{}::teleport: BaseApp {} is not connected, entity={}.\n",
				scriptName(), base->componentID(), id()));
			onTeleportFailure();
			return;
		}
	}

	auto& app = Cellapp::getSingleton();
	const bool started = app.spacePartitioningEnabled() && baseEntityCall() ?
		app.requestTeleportDispatch(*this, *nearbyMBRef, pos, dir) :
		dispatchTeleport(nearbyMBRef->id(), nearbyMBRef->componentID(), pos, dir);
	if (!started && !isDestroyed())
		onTeleportFailure();
}

//-------------------------------------------------------------------------------------
bool Entity::dispatchTeleport(ENTITY_ID targetEntity, COMPONENT_ID target, const Position3D& pos,
	const Direction3D& dir, uint64 epoch, uint64 targetProcess)
{
	auto* channel = Components::getSingleton().findComponentChannel(CELLAPP_TYPE, target);
	if (!channel || channel->isDestroyed() || channel->condemn() != 0)
		return false;
	const uint64 session = channel->sessionEpoch();
	const uint64 serializeStart = scriptStageStartStamps();
	Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	(*pBundle).newMessage(CellappInterface::reqTeleportToCellApp);
	(*pBundle) << id();
	(*pBundle) << targetEntity;
	(*pBundle) << spaceID();
	(*pBundle) << pScriptModule()->getUType();
	(*pBundle) << pos.x << pos.y << pos.z;
	(*pBundle) << dir.roll() << dir.pitch() << dir.yaw();
	// 即使目标未创建实体，也能按 BaseApp 和本轮编号返回失败。
	(*pBundle) << (baseEntityCall() != NULL ? baseEntityCall()->componentID() : COMPONENT_ID(0));
	(*pBundle) << g_componentID;
	const bool staged = baseEntityCall() && Cellapp::getSingleton().spacePartitioningEnabled();

	MemoryStream* s = MemoryStream::createPoolObject(OBJECTPOOL_POINT);
	EntityPtr held(this);
	Entity::bufferCallback(true);

	try
	{
		size_t snapshotLimit = MemoryStream::MAX_SIZE;
		if (staged)
		{
			// 目标尚未入场。用指定的目标坐标生成恢复备份，不在目标阶段启动脚本或定时器。
			auto backup = MemoryStream::createSmartPoolObj(OBJECTPOOL_POINT);
			addTeleportBackupToStream(*backup->get(), pos, dir);
			const auto length = backup->get()->length();
			if (!targetProcess || !length || length > CellRecovery::MAX_STAGED_BACKUP_BYTES)
			{
				MemoryStream::reclaimPoolObject(s);
				Network::Bundle::reclaimPoolObject(pBundle);
				Entity::bufferCallback(false);
				return false;
			}
			CellRecovery::BackupDigest digest{};
			KBE_SHA1 sha;
			sha.Input(backup->get()->data(), length);
			sha.Result(digest.data());
			(*pBundle) << CellRecovery::recoveryProcessID() << targetProcess << static_cast<uint32>(length);
			CellRecovery::writeBackupDigest(*pBundle, digest);
			pBundle->append(*backup->get());
			// 接收端按完整消息组包，给显式传送头和恢复备份留出空间。
			snapshotLimit = CellRecovery::MAX_STAGED_BACKUP_BYTES - length;
		}
		changeToGhost(target, *s, epoch, false, snapshotLimit);
	}
	catch (MemoryStreamWriteOverflow & err)
	{
		ERROR_MSG(fmt::format("{}::dispatchTeleport({}): {}\n",
			scriptName(), id(), err.what()));

		MemoryStream::reclaimPoolObject(s);
		Network::Bundle::reclaimPoolObject(pBundle);
		scriptStageMetrics().record(SCRIPT_STAGE_MIGRATION_SERIALIZE,
			scriptStageDurationNanos(serializeStart), true, scriptName());
		Entity::bufferCallback(false);
		return false;
	}

	(*pBundle).append(s);
	scriptStageMetrics().record(SCRIPT_STAGE_MIGRATION_SERIALIZE,
		scriptStageDurationNanos(serializeStart), true, scriptName());

	const uint64 forwardStart = scriptStageStartStamps();
	channel = Components::getSingleton().findComponentChannel(CELLAPP_TYPE, target);
	const bool sent = channel && !channel->isDestroyed() && channel->condemn() == 0 &&
		channel->sessionEpoch() == session;
	if (!sent)
	{
		Network::Bundle::reclaimPoolObject(pBundle);
		changeToReal(0, *s);
		restoreProximitys();
	}
	else
	{
		channel->send(pBundle);
		Cellapp::getSingleton().trackTeleportSource(*this, target, session, *s);
	}
	MemoryStream::reclaimPoolObject(s);
	scriptStageMetrics().record(SCRIPT_STAGE_MIGRATION_FORWARD,
		scriptStageDurationNanos(forwardStart), true, scriptName());

	Entity::bufferCallback(false);
	return sent;
}

//-------------------------------------------------------------------------------------
void Entity::teleportLocal(PyObject_ptr nearbyMBRef, Position3D& pos, Direction3D& dir)
{
	// 本地跳转在未来需要考虑space被分割为多cell的情况， 当前直接操作
	SPACE_ID lastSpaceID = this->spaceID();

	// 先要从CoordinateSystem中删除entity节点
	Space* currspace = Spaces::findSpace(this->spaceID());
	this->uninstallCoordinateNodes(currspace->pCoordinateSystem());

	// 此时不会扰动ranglist
	this->setPositionAndDirection(pos, dir);

	if(this->pWitness())
	{
		// 通知位置强制改变
		Network::Bundle* pSendBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
		NETWORK_ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(id(), (*pSendBundle));
		
		ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pSendBundle, ClientInterface::onSetEntityPosAndDir, setEntityPosAndDir);
		(*pSendBundle) << id();
		(*pSendBundle) << pos.x << pos.y << pos.z;
		(*pSendBundle) << direction().roll() << direction().pitch() << direction().yaw();

		ENTITY_MESSAGE_FORWARD_CLIENT_END(pSendBundle, ClientInterface::onSetEntityPosAndDir, setEntityPosAndDir);
		this->pWitness()->sendToClient(ClientInterface::onSetEntityPosAndDir, pSendBundle);
	}

	currspace->addEntityToNode(this);

	WITNESS_IDS::iterator witer = witnesses_.begin();
	for (; witer != witnesses_.end(); ++witer)
	{
		Entity* pEntity = Cellapp::getSingleton().findEntity((*witer));
		if (pEntity == NULL || pEntity->pWitness() == NULL)
			continue;

		EntityCall* clientEntityCall = pEntity->clientEntityCall();
		if (clientEntityCall == NULL)
			continue;

		Network::Channel* pChannel = clientEntityCall->getChannel();
		if (pChannel == NULL)
			continue;

		// 这个可能性是存在的，例如数据来源于createWitnessFromStream()
		// 又如自己的entity还未在目标客户端上创建
		if (!pEntity->pWitness()->entityInView(id()))
			continue;

		// 通知位置强制改变
		Network::Bundle* pSendBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
		NETWORK_ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pEntity->id(), (*pSendBundle));
		
		ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pSendBundle, ClientInterface::onSetEntityPosAndDir, setEntityPosAndDir);
		(*pSendBundle) << id();
		(*pSendBundle) << pos.x << pos.y << pos.z;
		(*pSendBundle) << direction().roll() << direction().pitch() << direction().yaw();

		ENTITY_MESSAGE_FORWARD_CLIENT_END(pSendBundle, ClientInterface::onSetEntityPosAndDir, setEntityPosAndDir);
		pEntity->pWitness()->sendToClient(ClientInterface::onSetEntityPosAndDir, pSendBundle);
	}

	onTeleportSuccess(nearbyMBRef, lastSpaceID);
}

//-------------------------------------------------------------------------------------
bool Entity::finishRecoveryActivation()
{
	activatingRecovery_ = hasDeferredRecoveryTeleport();
	return activatingRecovery_;
}

void Entity::resumeRecoveryTeleport()
{
	activatingRecovery_ = false;
	auto pending = std::move(deferredRecoveryTeleport_);
	const auto* space = Spaces::findSpace(spaceID());
	if (pending && !isDestroyed() && isReal() && space && space->isGood())
		executeTeleport(pending->nearby.get(), pending->pos, pending->dir);
	else if (pending && !isDestroyed() && isReal())
		onTeleportFailure();
}

void Entity::teleport(PyObject_ptr nearbyMBRef, Position3D& pos, Direction3D& dir)
{
	// 当前目标仍在等 BaseApp 确认，不能先行离开本次交接的 Space。
	if (isCellHandoffTarget() || (Cellapp::getSingleton().spacePartitioningEnabled() &&
		hasFlags(ENTITY_FLAGS_TELEPORT_START)))
	{
		onTeleportFailure();
		return;
	}
	/*
		1: 任何形式的teleport都被认为是瞬间移动的（可突破空间限制进入到任何空间）， 哪怕是在当前位置只移动了0.1米, 这就造成如果当前entity
			刚好在某个trap中， teleport向前移动0.1米但是没有出trap， 因为这是瞬间移动的特性我们目前认为
			entity会先离开trap并且触发相关回调, 然后瞬时出现在了另一个点， 那么因为该点也是在当前trap中所以又会抛出进入trap回调.

		2: 如果是当前space上跳转则立即进行移动操作

		3: 同 CellApp 跨 Space 时，有 Base 的分区模式实体等待快照校验后再换图；其他实体直接切换。
		
		4: 如果要跳转的目标space在另一个cellapp上：
			4.1: 当前entity没有base部分， 不考虑维护base部分的关系， 但是还是要考虑意外情况导致跳转失败， 那么此时应该返回跳转失败回调并且继续
			正常存在于当前space上。
		
			4.2: 当前entity有base部分， 那么我们需要改变base所映射的cell部分(并且在未正式切换关系时baseapp上所有送达cell的消息都应该不被丢失)， 为了安全我们需要做一些工作
	*/

	EntityPtr held(this);
	// 前置回调是同步决策点，必须在任何本地移动或跨进程迁移状态变更之前执行一次。
	// The pre-teleport callback is a synchronous decision point and must run once before any local move or cross-process migration state change.
	if (!onTeleport())
	{
		// 回调可能已经销毁实体；此时不得再次进入失败回调访问已销毁的脚本状态。
		// The callback may already have destroyed the Entity, in which case the failure callback must not re-enter destroyed script state.
		if (!isDestroyed())
			onTeleportFailure();

		return;
	}

	executeTeleport(nearbyMBRef, pos, dir);
}

void Entity::executeTeleport(PyObject* nearbyMBRef, Position3D& pos, Direction3D& dir)
{
	if (nearbyMBRef == Py_None)
	{
		teleportLocal(nearbyMBRef, pos, dir);
		return;
	}

	Entity* nearby = nullptr;
	EntityCall* mailbox = nullptr;
	if (PyObject_TypeCheck(nearbyMBRef, Entity::getScriptType()))
		nearby = static_cast<Entity*>(nearbyMBRef);
	else if (PyObject_TypeCheck(nearbyMBRef, EntityCall::getScriptType()))
	{
		mailbox = static_cast<EntityCall*>(nearbyMBRef);
		nearby = Cellapp::getSingleton().findEntity(mailbox->id());
	}
	if (activatingRecovery_ && (nearby || mailbox) && (!nearby || nearby->spaceID() != spaceID()))
	{
		// Base 确认激活前仍持有原 Space 路由，换图必须等它解除等待。
		if (!deferredRecoveryTeleport_)
			deferredRecoveryTeleport_ = std::make_unique<RecoveryTeleport>(RecoveryTeleport{PyObjectPtr(nearbyMBRef), pos, dir});
		else
			onTeleportFailure();
		return;
	}
	if (nearby)
		teleportRefEntity(nearby, pos, dir);
	else if (mailbox)
		teleportRefEntityCall(mailbox, pos, dir);
	else
	{
		PyErr_Format(PyExc_Exception, "%s::teleport: %d, nearbyRef error!\n", scriptName(), id());
		PyErr_PrintEx(0);
		onTeleportFailure();
	}
}

//-------------------------------------------------------------------------------------
bool Entity::onTeleport()
{
	SCOPED_PROFILE(SCRIPTCALL_PROFILE);
	const uint64 callbackStart = scriptStageStartStamps();

	bool allowed = true;

	// 此回调必须同步返回拒绝结果，不能进入普通回调缓冲或异步协程提交路径。
	// This callback must return its rejection decision synchronously, so it cannot use the regular callback buffer or coroutine submission path.
	Py_INCREF(this);

	PyObject* pyCallable = PyObject_GetAttrString(this, const_cast<char*>("onTeleport"));
	if (pyCallable)
	{
		PyObject* pyResult = PyObject_CallObject(pyCallable, NULL);
		Py_DECREF(pyCallable);

		if (pyResult)
		{
			// 仅显式 False 拒绝传送；None 和其他返回值保持旧脚本的默认允许行为。
			// Only an explicit False rejects teleportation; None and other values preserve the legacy default-allow behavior.
			allowed = !PyBool_Check(pyResult) || pyResult == Py_True;
			Py_DECREF(pyResult);
		}
		else
		{
			PyErr_PrintEx(0);
		}
	}
	else
	{
		PyErr_Clear();
	}

	// owner 回调可能销毁实体，销毁后不得继续解析组件对象。
	// The owner callback may destroy the Entity, after which component objects must not be resolved.
	if (isDestroyed())
		allowed = false;

	if (allowed)
	{
		ScriptDefModule::COMPONENTDESCRIPTION_MAP& componentDescrs = pScriptModule_->getComponentDescrs();
		for (ScriptDefModule::COMPONENTDESCRIPTION_MAP::iterator iter = componentDescrs.begin();
			iter != componentDescrs.end(); ++iter)
		{
			if (!iter->second->hasCell())
				continue;

			PyObject* pyComponent = PyObject_GetAttrString(this, iter->first.c_str());
			if (!pyComponent)
			{
				SCRIPT_ERROR_CHECK();
				continue;
			}

			PyObject* pyComponentCallable = PyObject_GetAttrString(
				pyComponent, const_cast<char*>("onTeleport"));
			if (!pyComponentCallable)
			{
				PyErr_Clear();
				Py_DECREF(pyComponent);
				continue;
			}

			PyObject* pyComponentResult = PyObject_CallObject(pyComponentCallable, NULL);
			Py_DECREF(pyComponentCallable);
			Py_DECREF(pyComponent);

			if (pyComponentResult)
			{
				allowed = !PyBool_Check(pyComponentResult) || pyComponentResult == Py_True;
				Py_DECREF(pyComponentResult);
			}
			else
			{
				PyErr_PrintEx(0);
			}

			// 任一组件拒绝或销毁实体都立即停止，避免产生部分决策或访问失效组件。
			// Stop immediately when a component rejects or destroys the Entity to avoid partial decisions or invalid component access.
			if (!allowed || isDestroyed())
			{
				allowed = false;
				break;
			}
		}
	}

	Py_DECREF(this);
	scriptStageMetrics().record(SCRIPT_STAGE_MIGRATION_CALLBACK,
		scriptStageDurationNanos(callbackStart), true, "onTeleport");
	return allowed;
}

//-------------------------------------------------------------------------------------
void Entity::onTeleportFailure()
{
	const uint64 callbackStart = scriptStageStartStamps();
	// 失败回调本身是正常控制流；各拒绝点负责记录可操作的具体原因，避免重复 ERROR 放大日志和质量指标。
	// The failure callback itself is normal control flow; rejection sites log actionable causes so this notification must not duplicate them as an ERROR.
	DEBUG_MSG(fmt::format("{}::onTeleportFailure(): entityID={}\n",
		this->scriptName(), id()));

	SCOPED_PROFILE(SCRIPTCALL_PROFILE);

	bufferOrExeCallback(const_cast<char*>("onTeleportFailure"), NULL);
	scriptStageMetrics().record(SCRIPT_STAGE_MIGRATION_CALLBACK,
		scriptStageDurationNanos(callbackStart), true, "onTeleportFailure");
}

//-------------------------------------------------------------------------------------
void Entity::onTeleportSuccess(PyObject* nearbyEntity, SPACE_ID lastSpaceID, bool notifyBase)
{
	const uint64 callbackStart = scriptStageStartStamps();
	const uint64 callbackSetupStart = scriptStageStartStamps();
	const uint64 baseNotifyStart = scriptStageStartStamps();
	EntityCall* mb = this->baseEntityCall();
	if(mb && notifyBase)
	{
		_sendBaseTeleportResult(this->id(), mb->componentID(), this->spaceID(), lastSpaceID, true);
	}
	scriptStageMetrics().record(SCRIPT_STAGE_MIGRATION_BASE_NOTIFY,
		scriptStageDurationNanos(baseNotifyStart), true, "onTeleportSuccess");

	// 如果身上有trap等触发器还得重新添加进去
	restoreProximitys(true);
	scriptStageMetrics().record(SCRIPT_STAGE_MIGRATION_CALLBACK_SETUP,
		scriptStageDurationNanos(callbackSetupStart), true, "onTeleportSuccess");

	SCOPED_PROFILE(SCRIPTCALL_PROFILE);

	bufferOrExeCallback(const_cast<char*>("onTeleportSuccess"),
		Py_BuildValue(const_cast<char*>("(O)"), nearbyEntity), true, true);
	scriptStageMetrics().record(SCRIPT_STAGE_MIGRATION_CALLBACK,
		scriptStageDurationNanos(callbackStart), true, "onTeleportSuccess");
}

//-------------------------------------------------------------------------------------
void Entity::onEnterSpace(Space* pSpace)
{
	SCOPED_PROFILE(SCRIPTCALL_PROFILE);

	bufferOrExeCallback(const_cast<char*>("onEnterSpace"), NULL);
}

//-------------------------------------------------------------------------------------
void Entity::onLeaveSpace(Space* pSpace)
{
	SCOPED_PROFILE(SCRIPTCALL_PROFILE);

	bufferOrExeCallback(const_cast<char*>("onLeaveSpace"), NULL);
}

//-------------------------------------------------------------------------------------
void Entity::onEnteredCell()
{
	SCOPED_PROFILE(SCRIPTCALL_PROFILE);

	bufferOrExeCallback("onEnteredCell", NULL, true, false, true);
}

//-------------------------------------------------------------------------------------
void Entity::onEnteringCell()
{
	SCOPED_PROFILE(SCRIPTCALL_PROFILE);

	bufferOrExeCallback(const_cast<char*>("onEnteringCell"), NULL);
}

//-------------------------------------------------------------------------------------
void Entity::onLeavingCell()
{
	SCOPED_PROFILE(SCRIPTCALL_PROFILE);

	bufferOrExeCallback(const_cast<char*>("onLeavingCell"), NULL);
}

//-------------------------------------------------------------------------------------
void Entity::onLeftCell()
{
	SCOPED_PROFILE(SCRIPTCALL_PROFILE);

	bufferOrExeCallback(const_cast<char*>("onLeftCell"), NULL);
}

//-------------------------------------------------------------------------------------
void Entity::onRestore()
{
	SCOPED_PROFILE(SCRIPTCALL_PROFILE);

	bufferOrExeCallback(const_cast<char*>("onRestore"), NULL);
	removeFlags(ENTITY_FLAGS_INITING);
}

//-------------------------------------------------------------------------------------
bool Entity::_reload(bool fullReload)
{
	allClients_->setScriptModule(pScriptModule_);
	return true;
}

//-------------------------------------------------------------------------------------
void Entity::onUpdateGhostPropertys(KBEngine::MemoryStream& s)
{
	ENTITY_PROPERTY_UID componentPropertyUID = 0;
	ENTITY_PROPERTY_UID propertyUID = 0;
	s >> componentPropertyUID >> propertyUID;

	// Ghost 更新与客户端 2.8 更新统一采用父/子属性 ID；父 ID 为零时直接更新实体属性。
	// Ghost and 2.8 client updates share parent/child property IDs; a zero parent updates the entity directly.
	EntityDef::context().currComponentType = g_componentType;
	PropertyDescription* pPropertyDescription = NULL;
	PyObject* setToObj = this;

	if(componentPropertyUID == 0)
	{
		pPropertyDescription = pScriptModule()->findCellPropertyDescription(propertyUID);
	}
	else
	{
		PropertyDescription* pComponentPropertyDescription =
			pScriptModule()->findCellPropertyDescription(componentPropertyUID);

		if(pComponentPropertyDescription &&
			pComponentPropertyDescription->getDataType()->type() == DATA_TYPE_ENTITY_COMPONENT)
		{
			setToObj = PyObject_GetAttrString(this, pComponentPropertyDescription->getName());
			if(setToObj && PyObject_TypeCheck(setToObj, EntityComponent::getScriptType()))
				pPropertyDescription = static_cast<EntityComponent*>(setToObj)->getProperty(propertyUID);
		}
	}

	if(pPropertyDescription == NULL)
	{
		Py_XDECREF(setToObj == static_cast<PyObject*>(this) ? NULL : setToObj);
		ERROR_MSG(fmt::format("{}::onUpdateGhostPropertys: property not found, parent={}, child={}, entityID={}\n",
			scriptName(), componentPropertyUID, propertyUID, id()));

		s.done();
		return;
	}

	DEBUG_MSG(fmt::format("{}::onUpdateGhostPropertys: property({}), parent={}, entityID({})\n",
		scriptName(), pPropertyDescription->getName(), componentPropertyUID, id()));

	PyObject* pyVal = pPropertyDescription->createFromStream(&s);
	if(pyVal == NULL)
	{
		if(setToObj != static_cast<PyObject*>(this))
			Py_DECREF(setToObj);

		ERROR_MSG(fmt::format("{}::onUpdateGhostPropertys: entityID={}, create({}) error!\n",
			scriptName(), id(), pPropertyDescription->getName()));

		s.done();
		return;
	}

	PyObject_SetAttrString(setToObj,
				pPropertyDescription->getName(), pyVal);

	Py_DECREF(pyVal);
	if(setToObj != static_cast<PyObject*>(this))
		Py_DECREF(setToObj);
}

//-------------------------------------------------------------------------------------
bool Entity::writeBoundaryGhostProperties(MemoryStream& stream, size_t limit)
{
	const auto previousContext = EntityDef::context();
	EntityDef::context().currComponentType = CELLAPP_TYPE;
	EntityDef::context().currEntityID = id();

	bool valid = true;
	auto write = [&](PyObject* object, ENTITY_PROPERTY_UID parent, PropertyDescription& property)
	{
		if ((property.getFlags() & ENTITY_BROADCAST_CELL_FLAGS) == 0)
			return true;
		PyObject* value = PyObject_GetAttrString(object, property.getName());
		if (!value)
			return false;
		PyObjectPtr retained(value, PyObjectPtr::STEAL_REF);
		stream << parent << property.getUType();
		property.addToStream(&stream, value);
		return stream.length() <= limit && !PyErr_Occurred();
	};

	try
	{
		for (const auto& item : pScriptModule()->getCellPropertyDescriptions())
		{
			auto& property = *item.second;
			if (property.getDataType()->type() == DATA_TYPE_ENTITY_COMPONENT)
			{
				PyObject* value = PyObject_GetAttrString(this, property.getName());
				PyObjectPtr retained(value, PyObjectPtr::STEAL_REF);
				if (!value || !PyObject_TypeCheck(value, EntityComponent::getScriptType()))
				{
					valid = false;
					break;
				}
				auto* component = static_cast<EntityComponent*>(value);
				for (const auto& child : component->pComponentScriptDefModuleDescrs()->getCellPropertyDescriptions())
				{
					if (!write(component, property.getUType(), *child.second))
					{
						valid = false;
						break;
					}
				}
			}
			else
				valid = write(this, 0, property);
			if (!valid)
				break;
		}
	}
	catch (const MemoryStreamWriteOverflow&)
	{
		valid = false;
	}

	EntityDef::context() = previousContext;
	if (PyErr_Occurred())
	{
		SCRIPT_ERROR_CHECK();
		return false;
	}
	return valid;
}

//-------------------------------------------------------------------------------------
bool Entity::initBoundaryGhostProperties(MemoryStream& stream)
{
	const auto previousContext = EntityDef::context();
	EntityDef::context().currComponentType = CELLAPP_TYPE;
	EntityDef::context().currEntityID = id();
	initProperty();
	EntityDef::context() = previousContext;
	while (stream.length() > 0)
		if (!applyBoundaryGhostProperty(stream, false))
			return false;
	removeFlags(ENTITY_FLAGS_INITING);
	return true;
}

//-------------------------------------------------------------------------------------
bool Entity::applyBoundaryGhostProperty(MemoryStream& stream, bool notify)
{
	ENTITY_PROPERTY_UID parent = 0, uid = 0;
	BoundedStreamReader header(stream);
	if (!header.read(parent) || !header.read(uid))
		return false;
	stream.rpos(stream.rpos() + sizeof(parent) + sizeof(uid));

	PyObject* object = this;
	PyObjectPtr retained;
	EntityComponent* component = NULL;
	PropertyDescription* property = NULL;
	if (parent == 0)
		property = pScriptModule()->findCellPropertyDescription(uid);
	else
	{
		const auto* definition = pScriptModule()->findCellPropertyDescription(parent);
		if (!definition || definition->getDataType()->type() != DATA_TYPE_ENTITY_COMPONENT)
			return false;
		PyObject* value = PyObject_GetAttrString(this, definition->getName());
		retained = PyObjectPtr(value, PyObjectPtr::STEAL_REF);
		if (!value || !PyObject_TypeCheck(value, EntityComponent::getScriptType()))
		{
			PyErr_Clear();
			return false;
		}
		object = value;
		component = static_cast<EntityComponent*>(object);
		property = component->getProperty(uid);
	}

	if (!property || !(property->getFlags() & ENTITY_BROADCAST_CELL_FLAGS) ||
		property->getDataType()->type() == DATA_TYPE_ENTITY_COMPONENT)
		return false;

	const auto previousContext = EntityDef::context();
	EntityDef::context().currComponentType = CELLAPP_TYPE;
	EntityDef::context().currEntityID = id();
	bool applied = false;
	addFlags(ENTITY_FLAGS_APPLYING_GHOST_PROPERTY);
	try
	{
		PyObject* value = property->createFromStream(&stream);
		PyObjectPtr retainedValue(value, PyObjectPtr::STEAL_REF);
		if (value && (!notify || stream.length() == 0) &&
			PyObject_SetAttrString(object, property->getName(), value) == 0)
		{
			applied = true;
			if (notify)
				onDefDataChangedImpl(component, property, value, true);
		}
	}
	catch (const MemoryStreamException&)
	{
		applied = false;
	}
	removeFlags(ENTITY_FLAGS_APPLYING_GHOST_PROPERTY);
	EntityDef::context() = previousContext;
	SCRIPT_ERROR_CHECK();
	return applied;
}

//-------------------------------------------------------------------------------------
void Entity::onRemoteRealMethodCall(KBEngine::MemoryStream& s)
{
	ScriptStageMetrics& stageMetrics = scriptStageMetrics();
	const bool sampleStages = stageMetrics.beginRpcCall();
	const uint64 lookupStart = sampleStages ? timestamp() : 0;

	ENTITY_PROPERTY_UID componentPropertyUID = 0;
	s >> componentPropertyUID;

	ENTITY_METHOD_UID utype = 0;
	s >> utype;

	ScriptDefModule* pCallScriptModule = pScriptModule();
	PropertyDescription* pComponentPropertyDescription = NULL;
	if (componentPropertyUID > 0)
	{
		pComponentPropertyDescription = pCallScriptModule->findCellPropertyDescription(componentPropertyUID);
		if (pComponentPropertyDescription == NULL ||
			pComponentPropertyDescription->getDataType()->type() != DATA_TYPE_ENTITY_COMPONENT)
		{
			ERROR_MSG(fmt::format("{}::onRemoteRealMethodCall: can't find EntityComponent({}), methodUID={}, entityID={}.\n",
				scriptName(), componentPropertyUID, utype, id()));
			s.done();
			return;
		}

		pCallScriptModule = static_cast<EntityComponentType*>(
			pComponentPropertyDescription->getDataType())->pScriptDefModule();
	}

	MethodDescription* pMethodDescription = pCallScriptModule->findCellMethodDescription(utype);
	if(pMethodDescription == NULL)
	{
		ERROR_MSG(fmt::format("{}::onRemoteRealMethodCall: can't find {}method({}), entityID({}).\n",
			scriptName(), pComponentPropertyDescription ? "component " : "", utype, id()));

		s.done();
		return;
	}

	const uint64 lookupNanos = sampleStages ? scriptStageDurationNanos(lookupStart) : 0;
	onRemoteMethodCall_(pComponentPropertyDescription, pMethodDescription, id(), s,
		sampleStages, lookupNanos);
}

//-------------------------------------------------------------------------------------
void Entity::onUpdateGhostVolatileData(KBEngine::MemoryStream& s)
{
	DEBUG_MSG(fmt::format("{}::onUpdateGhostVolatileData: entityID({})\n", 
		scriptName(), id()));
}

//-------------------------------------------------------------------------------------
void Entity::changeToGhost(COMPONENT_ID realCell, KBEngine::MemoryStream& s, uint64 epoch, bool handoff,
	size_t snapshotLimit)
{
	// 一个entity要转变为ghost
	// 首先需要设置自身的realCell
	// 将所有def数据添加进流
	// 序列化controller并停止所有的controller(timer, navigate, trap,...)
	// 卸载witness， 并且序列化
	KBE_ASSERT(isReal() == true && "Entity::changeToGhost(): not is real.\n");
	KBE_ASSERT(realCell > 0 && realCell != g_componentID);

	const uint64 latestEpoch = std::max(routingEpoch_, cellHandoffEpoch_);
	const uint64 nextEpoch = epoch ? epoch :
		(latestEpoch == std::numeric_limits<uint64>::max() ? 1 : latestEpoch + 1);
	// 快照完整后再停止源实体；写入失败不能改变路由或取消控制器。
	addToStream(s, nextEpoch, handoff);
	if (s.wpos() >= snapshotLimit)
		throw MemoryStreamWriteOverflow(0, s.wpos(), snapshotLimit);

	handoffSource_ = handoff;
	if (handoff)
		realCell_ = realCell;
	// 交接提交前保留旧副本，回滚时还能继续使用；提交时源端再通知它们转向新 Real。
	if (!handoff && Cellapp::getSingleton().spacePartitioningEnabled())
	{
		auto* space = Spaces::findSpace(spaceID());
		if (space && space->hasManagedCell())
			space->boundaryGhosts().remove(*space, *this);
	}

	realCell_ = realCell;
	ghostCell_ = 0;
	migrationRelayCell_ = 0;
	routingEpoch_ = nextEpoch;
	
	GhostManager* gm = Cellapp::getSingleton().pGhostManager();
	if(gm)
	{
		gm->addRoute(id(), realCell_);
	}

	DEBUG_MSG(fmt::format("{}::changeToGhost(): {}, realCell={}, spaceID={}, position=({},{},{}).\n", 
		scriptName(), id(), realCell_, spaceID_, position().x, position().y, position().z));
	
	migrationSource_ = true;
	stopMove();

	//witnesses_.clear();
	//witnesses_count_ = 0;

	if (handoff)
	{
		EntityEvents::clear(this);
	}

	if(pControllers_)
	{
		pControllers_->clear();
		SAFE_RELEASE(pControllers_);
	}

	if(pWitness())
	{
		pWitness()->clear(this);
		Witness::reclaimPoolObject(pWitness_);
		pWitness_ = NULL;
	}
	serverView_.reset();

	scriptTimers_.cancelAll();
	pyCallbackMgr_.finalise();
}

//-------------------------------------------------------------------------------------
void Entity::retainCellHandoffGhost()
{
	KBE_ASSERT(isCellHandoffSource() && isMigrationSource() && !isReal());

	// 已提交的源副本不能回退成 Real，也不能持有 Base/客户端调用权限或阻塞 Space 退役。
	setBoundaryGhost(realCell());
	// 下次在本 Cell 晋升是新的脚本进入周期，旧 Real 的退场定时器不再拥有这个 ID。
	witnessedCallbackActive_ = false;
	if (auto* timeout = Cellapp::getSingleton().pWitnessedTimeoutHandler())
		timeout->delWitnessed(this);
	boundaryGhostSnapshot(0);
	migrationSource_ = false;
	handoffSource_ = false;
	removeFlags(ENTITY_FLAGS_TELEPORT_START);
	S_RELEASE(controlledBy_);
	S_RELEASE(clientEntityCall_);
	S_RELEASE(baseEntityCall_);
}

//-------------------------------------------------------------------------------------
void Entity::changeToReal(COMPONENT_ID ghostCell, KBEngine::MemoryStream& s, bool handoff)
{
	promoteGhost(ghostCell);
	createFromStream(s, handoff);
}

void Entity::promoteGhost(COMPONENT_ID ghostCell)
{
	KBE_ASSERT(isReal() == false && "Entity::changeToReal(): not is ghost.\n");

	ghostCell_ = ghostCell;
	realCell_ = 0;
	migrationRelayCell_ = 0;
	migrationSource_ = false;
	handoffSource_ = false;

	DEBUG_MSG(fmt::format("{}::changeToReal(): {}, ghostCell={}, spaceID={}, position=({},{},{}).\n",
		scriptName(), id(), ghostCell_, spaceID_, position().x, position().y, position().z));
}

//-------------------------------------------------------------------------------------
void Entity::beginCellHandoffTarget(COMPONENT_ID source, std::unique_ptr<CellHandoff::CopyReservation> copies)
{
	handoffCopies_ = std::move(copies);
	handoffTarget_ = true;
	destroyAfterCellHandoff_ = false;
	migrationRelayCell(source);
	addFlags(ENTITY_FLAGS_TELEPORT_START);
}

//-------------------------------------------------------------------------------------
void Entity::completeCellHandoff()
{
	if (auto* space = Spaces::findSpace(spaceID()))
		space->boundaryGhosts().prepareHandoffCopies(*space, *this, handoffCopies_->peers);
	handoffTarget_ = false;
	// 有待执行的销毁时，先执行进入回调，但禁止回调发起下一轮迁移。
	if (!destroyAfterCellHandoff_)
		removeFlags(ENTITY_FLAGS_TELEPORT_START);
	onEnteredCell();
}

//-------------------------------------------------------------------------------------
void Entity::finishCellHandoffEntry()
{
	handoffCopies_.reset();
	if (destroyAfterCellHandoff_)
	{
		destroyAfterCellHandoff_ = false;
		removeFlags(ENTITY_FLAGS_TELEPORT_START);
		if (!isDestroyed())
			destroyEntity();
	}
	// 快慢副本及本地 AOI 的变化合并到进入回调之后；销毁或已失去权威的实体无需激活。
	else if (!isDestroyed() && isReal() && isWitnessed())
		onFirstWitnessed();
}

//-------------------------------------------------------------------------------------
uint64 Entity::reserveRoutingEpoch()
{
	const uint64 previous = std::max(routingEpoch_, cellHandoffEpoch_);
	if (previous == std::numeric_limits<uint64>::max())
		return 0;
	return cellHandoffEpoch_ = previous + 1;
}

//-------------------------------------------------------------------------------------
void Entity::addToStream(KBEngine::MemoryStream& s, uint64 epoch, bool handoff)
{
	COMPONENT_ID baseEntityCallComponentID = 0;
	if(baseEntityCall_)
	{
		baseEntityCallComponentID = baseEntityCall_->componentID();
	}

	bool hasCustomVolatileinfo = (pCustomVolatileinfo_ != NULL);
	ENTITY_ID controlledByID = (controlledBy_ != NULL ? controlledBy_->id() : 0);
		
	s << pScriptModule_->getUType() << epoch << spaceID_ << isDestroyed_ <<
		isOnGround_ << topSpeed_ << topSpeedY_ << 
		layer_ << baseEntityCallComponentID << hasCustomVolatileinfo << controlledByID;

	s << persistentDigest_[0] << persistentDigest_[1] << persistentDigest_[2] << persistentDigest_[3] << persistentDigest_[4];

	if (pCustomVolatileinfo_)
		pCustomVolatileinfo_->addToStream(s);

	addCellDataToStream(CELLAPP_TYPE, ENTITY_CELL_DATA_FLAGS, &s);
	
	addMovementHandlerToStream(s);
	addControllersToStream(s);
	addWitnessToStream(s, handoff);
	addTimersToStream(s);
	EntityEvents::addToStream(this, s);

	pyCallbackMgr_.addToStream(s);

	// 只有同 Space 交接继承碰撞体；显式跨 Space 传送不迁移旧地图的注册配置。
	const bool serverView = !pWitness_ && pendingViewRadiusSet_;
	const bool collider = handoff && navigationCollider_.mode != NavigationCollider::None;
	const uint8 aoiFlags = (aoiFilterOverride_ ? 1 : 0) | (serverView ? 2 : 0) | (collider ? 4 : 0);
	if (aoiFlags)
	{
		s << aoiFlags;
		if (aoiFilterOverride_)
		{
			s << aoiFilterOverride_->all() << static_cast<uint16>(aoiFilterOverride_->types().size());
			for (auto type : aoiFilterOverride_->types())
				s << type;
		}
		if (serverView)
			s << pendingViewRadius_ << pendingViewHysteresisArea_;
		if (collider)
			navigationCollider_.write(s);
	}
}

namespace
{
struct SavedAOIState
{
	std::optional<AOIFilter> filter;
	std::optional<std::pair<float, float>> view;
	NavigationCollider collider;
};

bool readCellExtensions(MemoryStream& s, SavedAOIState& state, bool handoff)
{
	if (!s.length())
		return true;

	uint8 flags;
	s >> flags;
	if (!flags || (flags & ~(handoff ? 7 : 3)))
		return false;
	if (flags & 1)
	{
		uint8 all;
		uint16 count;
		s >> all >> count;
		if (all > 1 || (all && count) || count > s.length() / sizeof(ENTITY_SCRIPT_UID))
			return false;
		AOIFilter::Types types;
		types.reserve(count);
		for (uint16 i = 0; i < count; ++i)
		{
			ENTITY_SCRIPT_UID type;
			s >> type;
			auto* module = EntityDef::findScriptModule(type);
			if (!module || module->isComponentModule())
				return false;
			types.push_back(type);
		}
		if (all)
			state.filter.emplace();
		else
			state.filter.emplace(std::move(types));
	}
	if (flags & 2)
	{
		float radius, hysteresis;
		s >> radius >> hysteresis;
		if (radius < 0.f || hysteresis < 0.f || !std::isfinite(radius + hysteresis) ||
			(Cellapp::getSingleton().spacePartitioningEnabled() &&
				radius + hysteresis > g_kbeSrvConfig.getCellApp().ghostDistance))
			return false;
		state.view.emplace(radius, hysteresis);
	}
	if ((flags & 4) && !state.collider.read(s))
		return false;
	return !s.length();
}

struct SavedCellScriptTimer
{
	ScriptID id;
	uint32 time;
	uint32 interval;
	int32 userData;
};

SavedCellScriptTimer readCellScriptTimer(MemoryStream& s)
{
	SavedCellScriptTimer timer{};
	s >> timer.id >> timer.time >> timer.interval >> timer.userData;
	return timer;
}

void installCellScriptTimer(Entity& entity, ScriptTimers& timers, const SavedCellScriptTimer& saved)
{
	auto* handler = new EntityScriptTimerHandler(&entity);
	auto handle = Cellapp::getSingleton().timers().add(saved.time, saved.interval,
		handler, reinterpret_cast<void*>(static_cast<intptr_t>(saved.userData)));
	timers.directAddTimer(saved.id, handle);
}

bool deferredHandoffProperty(DATATYPE type)
{
	switch (type)
	{
	case DATA_TYPE_FIXEDARRAY:
	case DATA_TYPE_FIXEDDICT:
	case DATA_TYPE_ENTITYCALL:
	case DATA_TYPE_PYTHON:
	case DATA_TYPE_PYDICT:
	case DATA_TYPE_PYTUPLE:
	case DATA_TYPE_PYLIST:
		return true;
	default:
		return false;
	}
}

bool skipHandoffProperty(DataType& type, MemoryStream& s, unsigned depth = 0)
{
	if (depth == 64)
		return false;
	switch (type.type())
	{
	case DATA_TYPE_FIXEDARRAY:
	{
		const auto count = s.read<ArraySize>();
		if (count > s.length())
			return false;
		auto& itemType = *static_cast<FixedArrayType&>(type).getDataType();
		for (ArraySize i = 0; i < count; ++i)
			if (!skipHandoffProperty(itemType, s, depth + 1))
				return false;
		return true;
	}
	case DATA_TYPE_FIXEDDICT:
		for (const auto& field : static_cast<FixedDictType&>(type).getKeyTypes())
			if (!skipHandoffProperty(*field.second->dataType, s, depth + 1))
				return false;
		return true;
	case DATA_TYPE_ENTITYCALL:
		s.read_skip(sizeof(ENTITY_ID) + sizeof(COMPONENT_ID) + sizeof(uint16) + sizeof(ENTITY_SCRIPT_UID));
		return true;
	case DATA_TYPE_BLOB:
	case DATA_TYPE_UNICODE:
	case DATA_TYPE_PYTHON:
	case DATA_TYPE_PYDICT:
	case DATA_TYPE_PYTUPLE:
	case DATA_TYPE_PYLIST:
		s.read_skip(s.read<ArraySize>());
		return true;
	case DATA_TYPE_STRING:
	{
		BoundedStreamReader reader(s);
		if (!reader.skipString(s.length(), true))
			return false;
		s.read_skip(s.length() - reader.remaining());
		return true;
	}
	case DATA_TYPE_DIGIT:
	case DATA_TYPE_VECTOR2:
	case DATA_TYPE_VECTOR3:
	case DATA_TYPE_VECTOR4:
		return bool(PyObjectPtr(type.createFromStream(&s), PyObjectPtr::STEAL_REF));
	default:
		return false;
	}
}
}

struct Entity::PreparedCellHandoff
{
	struct DeferredProperty
	{
		DataTypePtr type;
		std::string name;
		PyObject* destination;
		size_t offset;
		size_t end;
	};

	uint64 routeVersion;
	COMPONENT_ID base;
	ENTITY_ID controller;
	bool onGround;
	float topSpeed;
	float topSpeedY;
	int8 layer;
	uint32 persistentDigest[5];
	PyObjectPtr volatileInfo;
	PyObjectPtr cellData;
	std::vector<DeferredProperty> properties;
	std::unique_ptr<Controllers> controllers;
	KBEShared_ptr<MoveController> move;
	KBEShared_ptr<TurnController> turn;
	std::unique_ptr<MoveToPointHandler> moveHandler;
	std::unique_ptr<RotatorHandler> turnHandler;
	std::string moveArg;
	std::string turnArg;
	std::optional<Witness::HandoffView> view;
	std::vector<SavedCellScriptTimer> timers;
	EntityEvents::MigratedEvents events;
	PY_CALLBACKMGR::SavedCallbacks callbacks;
	SavedAOIState aoi;
};

std::shared_ptr<Entity::PreparedCellHandoff> Entity::prepareCellHandoff(MemoryStream& s)
{
	return readMigrationSnapshot(s, *pScriptModule(), id(), spaceID(), this);
}

bool Entity::validateTeleportSnapshot(MemoryStream& s, ScriptDefModule& module, ENTITY_ID id,
	SPACE_ID origin, COMPONENT_ID base)
{
	const auto offset = s.rpos();
	const auto previousContext = EntityDef::context();
	std::shared_ptr<PreparedCellHandoff> prepared;
	try
	{
		prepared = readMigrationSnapshot(s, module, id, origin, nullptr);
	}
	catch (const MemoryStreamException&)
	{
	}
	s.rpos(offset);
	EntityDef::context() = previousContext;
	SCRIPT_ERROR_CHECK();
	return prepared && prepared->base == base;
}

std::shared_ptr<Entity::PreparedCellHandoff> Entity::readMigrationSnapshot(MemoryStream& s,
	ScriptDefModule& module, ENTITY_ID id, SPACE_ID origin, Entity* handoffTarget)
{
	auto prepared = std::make_shared<PreparedCellHandoff>();
	ENTITY_SCRIPT_UID type;
	SPACE_ID space;
	bool destroyed, customVolatile, hasMove, hasTurn, hasControllers, hasWitness;
	s >> type >> prepared->routeVersion >> space >> destroyed >> prepared->onGround >>
		prepared->topSpeed >> prepared->topSpeedY >> prepared->layer >> prepared->base >>
		customVolatile >> prepared->controller;
	if (destroyed || space != origin || type != module.getUType() || !prepared->base)
		return {};

	for (auto& digest : prepared->persistentDigest)
		s >> digest;
	if (customVolatile)
	{
		auto* info = new VolatileInfo();
		prepared->volatileInfo = PyObjectPtr(info, PyObjectPtr::STEAL_REF);
		info->createFromStream(s);
	}

	const CellDataValueReader readValue = [&](PropertyDescription& property, MemoryStream& stream, PyObject* target)
		-> PyObject*
	{
		const auto offset = stream.rpos();
		const auto type = property.getDataType()->type();
		if (deferredHandoffProperty(type))
		{
			// 自定义解码、实体引用和容器工厂可能依赖当前 Real。只校验字节边界，激活前不执行它们。
			if (!skipHandoffProperty(*property.getDataType(), stream))
				return nullptr;
			prepared->properties.push_back({DataTypePtr(property.getDataType()), property.getName(), target,
				offset, stream.rpos()});
			Py_RETURN_NONE;
		}
		if (type == DATA_TYPE_BLOB || type == DATA_TYPE_UNICODE || type == DATA_TYPE_STRING)
		{
			if (!skipHandoffProperty(*property.getDataType(), stream))
				return nullptr;
			stream.rpos(offset);
		}
		return property.createFromStream(&stream);
	};
	prepared->cellData = PyObjectPtr(readCellDataFromStream(&s, module, id, true, &readValue), PyObjectPtr::STEAL_REF);
	if (!prepared->cellData)
		return {};

	s >> hasMove;
	if (hasMove)
	{
		prepared->move.reset(new MoveController(handoffTarget));
		prepared->moveHandler = prepared->move->readHandler(s, &prepared->moveArg);
		if (!prepared->move->id())
			return {};
	}
	s >> hasTurn;
	if (hasTurn)
	{
		prepared->turn.reset(new TurnController(handoffTarget));
		prepared->turnHandler = prepared->turn->readHandler(s, &prepared->turnArg);
		if (!prepared->turn->id() || (hasMove && prepared->turn->id() == prepared->move->id()))
			return {};
	}
	s >> hasControllers;
	if (hasMove || hasTurn || hasControllers)
		prepared->controllers = std::make_unique<Controllers>(id);
	if (hasMove)
		prepared->controllers->add(prepared->move);
	if (hasTurn)
		prepared->controllers->add(prepared->turn);
	if (hasControllers)
		prepared->controllers->readFromStream(s, handoffTarget, true);

	uint32 observers;
	s >> observers;
	// 同 Space 交接保留 Ghost 上的观察关系；显式传送快照仍会携带源端观察者编号。
	if ((handoffTarget && observers) || observers > s.length() / sizeof(ENTITY_ID))
		return {};
	s.read_skip(observers * sizeof(ENTITY_ID));
	s >> hasWitness;
	if (hasWitness)
	{
		if (handoffTarget)
			prepared->view = Witness::readHandoffView(s);
		else
		{
			float radius, hysteresis;
			uint16 aliases;
			uint32 entries;
			s >> radius >> hysteresis >> aliases >> entries;
			// 显式换图重新建立客户端视野，同版本发送端不会迁移旧的视野别名。
			if (aliases || entries)
				return {};
		}
	}

	uint32 timerCount;
	s >> timerCount;
	for (uint32 i = 0; i < timerCount; ++i)
	{
		const auto timer = readCellScriptTimer(s);
		// 源端按定时器编号写入，重复编号会留下无法取消的已排队定时器。
		if (!timer.id || (!prepared->timers.empty() && timer.id <= prepared->timers.back().id))
			return {};
		prepared->timers.push_back(timer);
	}
	if (!EntityEvents::readMigratedEvents(s, prepared->events))
		return {};
	if (s.length() < sizeof(CALLBACK_ID) + sizeof(uint32))
		return {};
	prepared->callbacks = PY_CALLBACKMGR::readCallbacks(s);
	return readCellExtensions(s, prepared->aoi, handoffTarget != nullptr) ? prepared : nullptr;
}

bool Entity::activateCellHandoff(PreparedCellHandoff& prepared, MemoryStream& snapshot)
{
	promoteGhost(0);
	routingEpoch_ = prepared.routeVersion;
	isOnGround_ = prepared.onGround;
	topSpeed_ = prepared.topSpeed;
	topSpeedY_ = prepared.topSpeedY;
	layer_ = prepared.layer;
	applyNavigationCollider(prepared.aoi.collider);
	aoiFilterOverride_ = prepared.aoi.filter ?
		std::make_unique<AOIFilter>(std::move(*prepared.aoi.filter)) : nullptr;
	pendingViewRadiusSet_ = prepared.aoi.view.has_value();
	if (prepared.aoi.view)
	{
		pendingViewRadius_ = prepared.aoi.view->first;
		pendingViewHysteresisArea_ = prepared.aoi.view->second;
	}
	std::copy_n(prepared.persistentDigest, 5, persistentDigest_);
	if (prepared.volatileInfo)
	{
		S_RELEASE(pCustomVolatileinfo_);
		pCustomVolatileinfo_ = static_cast<VolatileInfo*>(prepared.volatileInfo.get());
		Py_INCREF(pCustomVolatileinfo_);
	}
	restoreSnapshotCalls(prepared.base, prepared.controller);

	EntityDef::context().currComponentType = CELLAPP_TYPE;
	EntityDef::context().currEntityID = id();
	for (const auto& property : prepared.properties)
	{
		snapshot.rpos(property.offset);
		PyObjectPtr value(property.type->createFromStream(&snapshot), PyObjectPtr::STEAL_REF);
		if (!value || snapshot.rpos() != property.end ||
			PyDict_SetItemString(property.destination, property.name.c_str(), value.get()) != 0)
			return false;
	}
	createNamespace(prepared.cellData.get());
	removeFlags(ENTITY_FLAGS_INITING);

	if (prepared.move || prepared.turn)
		stopMove();
	if (prepared.controllers)
	{
		// 属性安装也可能通过脚本创建控制器；保留它们并恢复快照中的控制器编号。
		if (pControllers_ && !pControllers_->objects().empty())
			pControllers_->installPrepared(*prepared.controllers);
		else
		{
			SAFE_RELEASE(pControllers_);
			pControllers_ = prepared.controllers.release();
		}
	}
	if (prepared.move)
	{
		prepared.moveHandler->restoreUserArg(prepared.moveArg);
		prepared.move->activateHandler(std::move(prepared.moveHandler));
		pMoveController_ = prepared.move;
		prepared.move->bindHandlerController(pMoveController_);
	}
	if (prepared.turn)
	{
		prepared.turnHandler->restoreUserArg(prepared.turnArg);
		pTurnController_ = prepared.turn;
		prepared.turn->activateHandler(std::move(prepared.turnHandler), pTurnController_);
	}
	if (prepared.view)
		createRestoredWitness()->restoreHandoffView(*prepared.view);
	for (const auto& timer : prepared.timers)
		installCellScriptTimer(*this, scriptTimers_, timer);
	EntityEvents::installMigratedEvents(this, prepared.events);
	pyCallbackMgr_.installCallbacks(prepared.callbacks);
	return true;
}

//-------------------------------------------------------------------------------------
void Entity::createFromStream(KBEngine::MemoryStream& s, bool handoff)
{
	ENTITY_SCRIPT_UID scriptUType;
	COMPONENT_ID baseEntityCallComponentID;
	bool hasCustomVolatileinfo;
	ENTITY_ID controlledByID;

	s >> scriptUType >> routingEpoch_ >> spaceID_ >> isDestroyed_ >> isOnGround_ >> topSpeed_ >>
		topSpeedY_ >> layer_ >> baseEntityCallComponentID >> hasCustomVolatileinfo >> controlledByID;

	s >> persistentDigest_[0] >> persistentDigest_[1] >> persistentDigest_[2] >> persistentDigest_[3] >> persistentDigest_[4];

	if (hasCustomVolatileinfo)
	{
		if (!pCustomVolatileinfo_)
			pCustomVolatileinfo_ = new VolatileInfo();

		pCustomVolatileinfo_->createFromStream(s);
	}

	// 此时强制设置为不在地面，无法判定其是否在地面，角色需要客户端上报是否在地面
	// 而服务端的NPC则与移动后是否在地面来判定。
	if (!handoff)
		isOnGround_ = false;

	this->pScriptModule_ = EntityDef::findScriptModule(scriptUType);

	KBE_ASSERT(this->pScriptModule_);

	restoreSnapshotCalls(baseEntityCallComponentID, controlledByID);

	PyObject* cellData = createCellDataFromStream(&s);
	createNamespace(cellData);
	Py_XDECREF(cellData);

	removeFlags(ENTITY_FLAGS_INITING);

	createMovementHandlerFromStream(s);
	createControllersFromStream(s);
	createWitnessFromStream(s, handoff);
	createTimersFromStream(s);
	if (!EntityEvents::createFromStream(this, s))
	{
		WARNING_MSG(fmt::format(
			"{}::createFromStream: failed to restore migrated event subscriptions for entity {}.\n",
			scriptName(), id()));
	}

	pyCallbackMgr_.createFromStream(s);
	SavedAOIState aoi;
	if (readCellExtensions(s, aoi, handoff))
	{
		if (handoff)
			applyNavigationCollider(aoi.collider);
		aoiFilterOverride_ = aoi.filter ? std::make_unique<AOIFilter>(std::move(*aoi.filter)) : nullptr;
		pendingViewRadiusSet_ = aoi.view.has_value();
		if (aoi.view)
		{
			pendingViewRadius_ = aoi.view->first;
			pendingViewHysteresisArea_ = aoi.view->second;
		}
	}
}

void Entity::restoreSnapshotCalls(COMPONENT_ID baseEntityCallComponentID, ENTITY_ID controlledByID)
{
	// 目标端要创建引用；源端回滚时保留原引用，避免覆盖并泄漏。
	if (baseEntityCall_ != NULL && baseEntityCall_->componentID() != baseEntityCallComponentID)
	{
		S_RELEASE(clientEntityCall_);
		S_RELEASE(baseEntityCall_);
	}
	if (baseEntityCallComponentID > 0 && baseEntityCall_ == NULL)
		baseEntityCall(new EntityCall(pScriptModule(), NULL, baseEntityCallComponentID, id_, ENTITYCALL_TYPE_BASE));

	// 如果传送前的控制者是系统或自己的客户端，则继续保持
	// 如果是其它客户端在控制，则尝试恢复控制关系，如果无法恢复，则重置
	if (controlledByID == id())
		controlledBy(baseEntityCall());
	else if (controlledByID == 0)
		controlledBy(NULL);
	else
	{
		Entity* controllerEntity = Cellapp::getSingleton().findEntity(controlledByID);
		if (controllerEntity && spaceID() == controllerEntity->spaceID() && \
			controllerEntity->clientEntityCall())
			controlledBy(controllerEntity->baseEntityCall());
		else
			setControlledBy(baseEntityCall());
	}
}

//-------------------------------------------------------------------------------------
void Entity::addControllersToStream(KBEngine::MemoryStream& s)
{
	if(pControllers_)
	{
		s << true;

		// 移动和转向已单独写入，序列化时不取消正在运行的控制器。
		pControllers_->addToStream(s, true);
	}
	else
	{
		s << false;
	}
}

//-------------------------------------------------------------------------------------
void Entity::createControllersFromStream(KBEngine::MemoryStream& s)
{
	bool hasControllers;
	s >> hasControllers;

	if(hasControllers)
	{
		if(pControllers_ == NULL)
			pControllers_ = new Controllers(id());

		pControllers_->createFromStream(s);
	}
}

//-------------------------------------------------------------------------------------
void Entity::addWitnessToStream(KBEngine::MemoryStream& s, bool handoff)
{
	KBE_ASSERT(witnesses_count_ <= static_cast<size_t>(std::numeric_limits<uint32>::max()));
	const uint32 size = handoff ? 0 : static_cast<uint32>(witnesses_count_);
	s << size;

	if (!handoff)
	{
		for (ENTITY_ID id : witnesses_)
			s << id;
	}

	if(pWitness())
	{
		s << true;
		pWitness()->addToStream(s, handoff);
	}
	else
	{
		s << false;
	}
}

//-------------------------------------------------------------------------------------
void Entity::createWitnessFromStream(KBEngine::MemoryStream& s, bool handoff)
{
	uint32 size;
	s >> size;

	if (handoff)
	{
		// 被谁观察由本地坐标节点决定。目标 Ghost 上已有的观察关系不能用源端列表覆盖。
		for (uint32 i = 0; i < size; ++i)
		{
			ENTITY_ID id;
			s >> id;
		}
	}
	else if (witnesses_count_ > 0)
	{
		WARNING_MSG(fmt::format("{}::createWitnessFromStream: witnesses_count({}/{}) != 0! entityID={}, isReal={}\n",
			scriptName(), witnesses_.size(), witnesses_count_, id(), isReal()));

		/*
		WITNESS_IDS::iterator it = witnesses_.begin();
		for (; it != witnesses_.end(); ++it)
		{
			Entity *ent = Cellapp::getSingleton().findEntity((*it));

			if (ent)
			{
				bool inTargetView = false;

				if (ent->pWitness())
				{
					Witness::VIEW_ENTITIES::iterator view_iter = ent->pWitness()->viewEntities().begin();
					for (; view_iter != ent->pWitness()->viewEntities().end(); ++view_iter)
					{
						if ((*view_iter)->pEntity() == this)
						{
							inTargetView = true;
							break;
						}
					}
				}

				ERROR_MSG(fmt::format("\t=>witnessed={}({}), isDestroyed={}, isReal={}, inTargetView={}, spaceID={}, position=({},{},{})\n",
					ent->scriptName(), (*it), ent->isDestroyed(), ent->isReal(), inTargetView, ent->spaceID(), ent->position().x, ent->position().y, ent->position().z));
			}
			else
			{
				ERROR_MSG(fmt::format("\t=> witnessed={}, not found entity!\n", (*it)));
			}
		}

		KBE_ASSERT(witnesses_count_ == 0);
		*/
		
		for (uint32 i = 0; i < size; ++i)
		{
			ENTITY_ID entityID;
			s >> entityID;
		}
	}
	else
	{
		witnesses_.reserve(witnesses_.size() + size);
		for (uint32 i = 0; i < size; ++i)
		{
			ENTITY_ID entityID;
			s >> entityID;

			Entity* pEntity = Cellapp::getSingleton().findEntity(entityID);
			if (pEntity == NULL || pEntity->spaceID() != spaceID())
				continue;

			witnesses_.push_back(entityID);
			++witnesses_count_;
		}
	}

	bool hasWitness;
	s >> hasWitness;

	if(hasWitness)
		createRestoredWitness()->createFromStream(s, handoff);
}

Witness* Entity::createRestoredWitness()
{
	if (clientEntityCall() == NULL)
	{
		PyObject* clientMB = PyObject_GetAttrString(baseEntityCall(), "client");
		KBE_ASSERT(clientMB != Py_None);
		clientEntityCall(static_cast<EntityCall*>(clientMB));
	}

	// 迁移保留原客户端会话，不经过会再次发送 enterWorld 的 attach。
	pWitness_ = Witness::createPoolObject(OBJECTPOOL_POINT);
	pWitness_->pEntity(this);
	return pWitness_;
}

//-------------------------------------------------------------------------------------
void Entity::addMovementHandlerToStream(KBEngine::MemoryStream& s)
{
	if(pMoveController_)
	{
		s << true;
		pMoveController_->addToStream(s);
	}
	else
	{
		s << false;
	}
	
	if(pTurnController_)
	{
		s << true;
		pTurnController_->addToStream(s);
	}
	else
	{
		s << false;
	}	
}

//-------------------------------------------------------------------------------------
void Entity::createMovementHandlerFromStream(KBEngine::MemoryStream& s)
{
	bool hasMoveHandler;
	s >> hasMoveHandler;

	if(hasMoveHandler)
	{
		stopMove();
		if (!pControllers_)
			pControllers_ = new Controllers(id());

		pMoveController_ = KBEShared_ptr<Controller>(new MoveController(this));
		pMoveController_->createFromStream(s);
		// 控制器必须先完成流恢复，再把同一个共享所有权交还给移动处理器。
		// The controller must restore its stream first, then return the same shared ownership to its movement handler.
		static_cast<MoveController*>(pMoveController_.get())->bindHandlerController(pMoveController_);
		pControllers_->add(pMoveController_);
	}
	
	bool hasTurnHandler;
	s >> hasTurnHandler;

	if(hasTurnHandler)
	{
		if(!hasMoveHandler)
			stopMove();
		if (!pControllers_)
			pControllers_ = new Controllers(id());
		
		pTurnController_ = KBEShared_ptr<Controller>(new TurnController(this));
		pTurnController_->createFromStream(s);
		pControllers_->add(pTurnController_);
	}	
}

//-------------------------------------------------------------------------------------
void Entity::onTimer(ScriptID timerID, int useraAgs)
{
	SCOPED_PROFILE(ONTIMER_PROFILE);

	bufferOrExeCallback(const_cast<char*>("onTimer"),
		Py_BuildValue(const_cast<char*>("(Ii)"), timerID, useraAgs));
}

//-------------------------------------------------------------------------------------
void Entity::addTimersToStream(KBEngine::MemoryStream& s)
{
	ScriptTimers::Map& map = scriptTimers_.map();
	KBE_ASSERT(map.size() <= static_cast<size_t>(std::numeric_limits<uint32>::max()));

	// 取消回调通常会同步移除 ScriptTimers 条目，但迁移序列化不能依赖该时序。
	// getTimerInfo() 对已取消句柄返回 false 且不初始化输出；先计数再写流，既避免
	// 未定义数据，也确保条目数与实际载荷一致。
	// Cancellation normally removes ScriptTimers entries synchronously, but migration
	// serialization must not depend on that timing. getTimerInfo() leaves outputs untouched
	// for cancelled handles, so count valid timers first to keep the stream deterministic.
	uint32 size = 0;
	for (ScriptTimers::Map::const_iterator iter = map.begin(); iter != map.end(); ++iter)
	{
		uint32 time = 0;
		uint32 interval = 0;
		void* pUser = NULL;
		if (Cellapp::getSingleton().timers().getTimerInfo(iter->second, time, interval, pUser))
			++size;
	}

	s << size;

	ScriptTimers::Map::const_iterator iter = map.begin();
	while (iter != map.end())
	{
		uint32 time = 0;
		uint32 interval = 0;
		void* pUser = NULL;
		if (!Cellapp::getSingleton().timers().getTimerInfo(iter->second, time, interval, pUser))
		{
			++iter;
			continue;
		}

		const int32 userData = int32(uintptr(pUser));
		s << iter->first;
		s << time << interval << userData;
		++iter;
	}
}

//-------------------------------------------------------------------------------------
void Entity::createTimersFromStream(KBEngine::MemoryStream& s)
{
	uint32 size;
	s >> size;

	for(uint32 i=0; i<size; ++i)
		installCellScriptTimer(*this, scriptTimers_, readCellScriptTimer(s));
}

//-------------------------------------------------------------------------------------
}
