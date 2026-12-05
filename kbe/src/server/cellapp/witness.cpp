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

#include "witness.h"
#include "witness_volatile_budget.h"
#include "witness_update_scheduler.h"
#include "witness_volatile_lod.h"
#include "entity.h"	
#include "profile.h"
#include "cellapp.h"
#include "view_trigger.h"
#include "server/asyncio_helper.h"
#include "server/script_stage_timing.h"
#include "network/channel.h"	
#include "network/bundle.h"
#include "network/network_stats.h"
#include "math/math.h"
#include "client_lib/client_interface.h"
#include "common/timestamp.h"

#include "../../server/baseapp/baseapp_interface.h"

#ifndef CODE_INLINE
#include "witness.inl"
#endif

#define UPDATE_FLAG_NULL				0x00000000
#define UPDATE_FLAG_XZ					0x00000001
#define UPDATE_FLAG_XYZ					0x00000002
#define UPDATE_FLAG_YAW					0x00000004
#define UPDATE_FLAG_ROLL				0x00000008
#define UPDATE_FLAG_PITCH				0x00000010
#define UPDATE_FLAG_YAW_PITCH_ROLL		0x00000020
#define UPDATE_FLAG_YAW_PITCH			0x00000040
#define UPDATE_FLAG_YAW_ROLL			0x00000080
#define UPDATE_FLAG_PITCH_ROLL			0x00000100
#define UPDATE_FLAG_ONGOUND				0x00000200

namespace KBEngine{	

namespace
{
uint64 g_witnessActiveCount = 0;
uint64 g_witnessPendingCount = 0;
WitnessLoadMetrics g_witnessLoadMetrics;
WitnessUpdateScheduler g_witnessUpdateScheduler;

// A congested client still needs a small rotating stream of latest positions. A lower
// byte ceiling plus a relation-count cap prevents one dirty burst from monopolizing a
// Tick while preserving motion liveness without rebuilding stale intermediate states.
// 拥塞客户端仍需轮转接收少量最新位置；较低字节上限配合关系条数上限，防止单次dirty洪峰
// 独占Tick，并且只发送最新状态、不重建陈旧中间轨迹，从而兼顾移动活性与带宽。
const size_t SUPPRESSED_VOLATILE_MAX_UPDATES_PER_TICK = 8;
const uint32 SUPPRESSED_VOLATILE_MAX_BYTES_PER_TICK = 256;
}

//-------------------------------------------------------------------------------------
Witness::Witness():
pEntity_(NULL),
viewRadius_(0.0f),
viewHysteresisArea_(5.0f),
pViewTrigger_(NULL),
pViewHysteresisAreaTrigger_(NULL),
viewEntities_(),
viewEntities_map_(),
clientViewSize_(0),
fullScanRequired_(true),
detailLevelScanRequired_(false),
volatileQueueCompactionPending_(false),
trackedViewEntityCount_(0),
nextEntityRefGeneration_(1),
volatileDirtyQueue_(),
delayedVolatileQueue_(),
structuralDirtyQueue_(),
volatileUpdatesEnabled_(true),
schedulerPending_(false)
{
	updatableName = "Witness";
}

//-------------------------------------------------------------------------------------
Witness::~Witness()
{
	pEntity_ = NULL;
	SAFE_RELEASE(pViewTrigger_);
	SAFE_RELEASE(pViewHysteresisAreaTrigger_);
}

//-------------------------------------------------------------------------------------
void Witness::addToStream(KBEngine::MemoryStream& s, bool handoff)
{
	if (handoff)
	{
		// 客户端不换图，只迁移已发送的可见实体及其别名；未发送的进入项由目标重新判断。
		s << viewRadius_ << viewHysteresisArea_ << clientViewSize_;
		for (const auto* ref : viewEntities_)
			if (ref->flags() & ENTITYREF_FLAG_NORMAL)
				s << ref->id() << ref->aliasID() << ref->detailLevel();
		return;
	}
	/**
	 * @TODO(phw): 注释下面的原始代码，简单修正如下的问题：
	 * 想象一下：A、B、C三个玩家互相能看见对方，那么它们的viewEntities_里面必须会互相记录着对方的entityID，
	 * 那么假如三个玩家都在同一时间传送到另一个cellapp的地图的同一点上，
	 * 这时三个玩家还原的时候都会为另两个玩家生成一个flags_ == ENTITYREF_FLAG_UNKONWN的EntityRef实例，
	 * 把它们记录在自己的viewEntities_，
	 * 但是，Witness::update()并没有针对flags_ == ENTITYREF_FLAG_UNKONWN的情况做特殊处理——把玩家entity数据发送给客户端，
	 * 所以进入了默认的updateVolatileData()流程，
	 * 使得客户端在没有别的玩家entity的情况下就收到了别的玩家的坐标更新的信息，导致客户端错误发生。
	
	s << viewRadius_ << viewHysteresisArea_ << clientViewSize_;	
	
	uint32 size = viewEntitiesmap_.size();
	s << size;

	EntityRef::VIEW_ENTITIES::iterator iter = viewEntities_.begin();
	for(; iter != viewEntities_.end(); ++iter)
	{
		(*iter)->addToStream(s);
	}
	*/

	// 当前这么做能解决问题，但是在space多cell分割的情况下将会出现问题
	s << viewRadius_ << viewHysteresisArea_ << (uint16)0;	
	s << (uint32)0; // viewEntities_map_.size();
}

//-------------------------------------------------------------------------------------
void Witness::createFromStream(KBEngine::MemoryStream& s, bool handoff)
{
	if (handoff)
	{
		restoreHandoffView(readHandoffView(s));
		return;
	}

	clearVolatileDirtyQueue();
	uint32 size;
	s >> viewRadius_ >> viewHysteresisArea_ >> clientViewSize_ >> size;
	for (uint32 i = 0; i < size; ++i)
	{
		auto* pEntityRef = EntityRef::createPoolObject(OBJECTPOOL_POINT);
		pEntityRef->createFromStream(s);
		pEntityRef->aliasID(i);
		initializeEntityRefLifecycle(pEntityRef);
		viewEntities_.push_back(pEntityRef);
		viewEntities_map_[pEntityRef->id()] = pEntityRef;
	}
	activateRestoredView();
}

Witness::HandoffView Witness::readHandoffView(MemoryStream& s)
{
	HandoffView state{};
	uint16 count;
	s >> state.radius >> state.hysteresis >> count;
	for (uint16 i = 0; i < count; ++i)
	{
		HandoffView::Entry entry{};
		s >> entry.id >> entry.alias >> entry.detail;
		state.entries.push_back(entry);
	}
	return state;
}

void Witness::restoreHandoffView(const HandoffView& state)
{
	clearVolatileDirtyQueue();
	viewRadius_ = state.radius;
	viewHysteresisArea_ = state.hysteresis;
	clientViewSize_ = static_cast<uint16>(state.entries.size());
	for (const auto& entry : state.entries)
	{
		auto* ref = EntityRef::createPoolObject(OBJECTPOOL_POINT);
		ref->id(entry.id);
		ref->aliasID(entry.alias);
		initializeEntityRefLifecycle(ref);
		// 客户端已看到这些实体，保留原有别名和 LOD，等待目标重新匹配本地 AOI。
		ref->detailLevel(entry.detail);
		ref->flags(ENTITYREF_FLAG_NORMAL | ENTITYREF_FLAG_LEAVE_CLIENT_PENDING | ENTITYREF_FLAG_HANDOFF_PENDING);
		viewEntities_.push_back(ref);
		viewEntities_map_[entry.id] = ref;
		queueEntityRefVolatile(ref);
	}
	activateRestoredView();
}

void Witness::activateRestoredView()
{
	fullScanRequired_ = true;
	detailLevelScanRequired_ = false;
	synchronizeViewEntityMetrics();
	setViewRadius(viewRadius_, viewHysteresisArea_);

	lastBasePos_.z = -FLT_MAX;
	lastBaseDir_.yaw(-FLT_MAX);
	Cellapp::getSingleton().addUpdatable(this);
	++g_witnessActiveCount;
	refreshSchedulerPending();
}

//-------------------------------------------------------------------------------------
void Witness::attach(Entity* pEntity)
{
	//DEBUG_MSG(fmt::format("Witness::attach: {}({}).\n", 
	//	pEntity->scriptName(), pEntity->id()));

	pEntity_ = pEntity;
	clearVolatileDirtyQueue();
	fullScanRequired_ = true;
	detailLevelScanRequired_ = false;
	++g_witnessActiveCount;

	lastBasePos_.z = -FLT_MAX;
	lastBaseDir_.yaw(-FLT_MAX);

	if(g_kbeSrvConfig.getCellApp().use_coordinate_system)
	{
		// 初始化默认View范围；若初始化脚本在 Witness 绑定前调用了 setViewRadius，优先使用脚本配置。
		// Initialize the default View range, preferring a script-configured value staged before Witness attachment.
		ENGINE_COMPONENT_INFO& ecinfo = ServerConfig::getSingleton().getCellApp();
		float radius = ecinfo.defaultViewRadius;
		float hyst = ecinfo.defaultViewHysteresisArea;
		pEntity_->takePendingViewRadius(radius, hyst);
		setViewRadius(radius, hyst);
	}

	Cellapp::getSingleton().addUpdatable(this);
	refreshSchedulerPending();

	onAttach(pEntity);
}

//-------------------------------------------------------------------------------------
void Witness::onAttach(Entity* pEntity)
{
	lastBasePos_.z = -FLT_MAX;
	lastBaseDir_.yaw(-FLT_MAX);

	// 通知客户端enterworld
	Network::Bundle* pSendBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	NETWORK_ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pEntity_->id(), (*pSendBundle));
	
	ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pSendBundle, ClientInterface::onUpdatePropertys, updatePropertys);
	MemoryStream* s1 = MemoryStream::createPoolObject(OBJECTPOOL_POINT);
	(*pSendBundle) << pEntity_->id();
	pEntity_->addPositionAndDirectionToStream(*s1, true);
	(*pSendBundle).append(*s1);
	MemoryStream::reclaimPoolObject(s1);
	ENTITY_MESSAGE_FORWARD_CLIENT_END(pSendBundle, ClientInterface::onUpdatePropertys, updatePropertys);
	
	ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pSendBundle, ClientInterface::onEntityEnterWorld, entityEnterWorld);

	(*pSendBundle) << pEntity_->id();
	pEntity_->pScriptModule()->addSmartUTypeToBundle(pSendBundle);
	if(!pEntity_->isOnGround())
		(*pSendBundle) << pEntity_->isOnGround();

	ENTITY_MESSAGE_FORWARD_CLIENT_END(pSendBundle, ClientInterface::onEntityEnterWorld, entityEnterWorld);
	pEntity_->clientEntityCall()->sendCall(pSendBundle);
}

//-------------------------------------------------------------------------------------
void Witness::detach(Entity* pEntity)
{
	//DEBUG_MSG(fmt::format("Witness::detach: {}({}).\n", 
	//	pEntity->scriptName(), pEntity->id()));

	EntityCall* pClientMB = pEntity_->clientEntityCall();
	if(pClientMB)
	{
		Network::Channel* pChannel = pClientMB->getChannel();
		if(pChannel)
		{
			pChannel->send();

			// 通知客户端leaveworld
			Network::Bundle* pSendBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
			NETWORK_ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pEntity_->id(), (*pSendBundle));

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pSendBundle, ClientInterface::onEntityLeaveWorld, entityLeaveWorld);
			(*pSendBundle) << pEntity->id();
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pSendBundle, ClientInterface::onEntityLeaveWorld, entityLeaveWorld);
			pClientMB->sendCall(pSendBundle);
		}
	}

	clear(pEntity);
}

//-------------------------------------------------------------------------------------
void Witness::clear(Entity* pEntity)
{
	KBE_ASSERT(pEntity == pEntity_);
	uninstallViewTrigger();

	VIEW_ENTITIES::iterator iter = viewEntities_.begin();
	for(; iter != viewEntities_.end(); ++iter)
	{
		if((*iter)->pEntity())
		{
			(*iter)->pEntity()->delWitnessed(pEntity_);
		}
		
		EntityRef::reclaimPoolObject((*iter));
	}
	
	setVolatileUpdatesEnabled(true);
	pEntity_ = NULL;
	viewRadius_ = 0.0f;
	viewHysteresisArea_ = 5.0f;
	clientViewSize_ = 0;

	// 不需要销毁，后面还可以重用
	// 此处销毁可能会产生错误，因为enterView过程中可能导致实体销毁
	// 在pViewTrigger_流程没走完之前这里销毁了pViewTrigger_就crash
	//SAFE_RELEASE(pViewTrigger_);
	//SAFE_RELEASE(pViewHysteresisAreaTrigger_);

	viewEntities_.clear();
	viewEntities_map_.clear();
	synchronizeViewEntityMetrics();
	clearVolatileDirtyQueue();
	fullScanRequired_ = true;
	detailLevelScanRequired_ = false;
	KBE_ASSERT(g_witnessActiveCount > 0);
	setSchedulerPending(false);
	--g_witnessActiveCount;

	Cellapp::getSingleton().removeUpdatable(this);
}

//-------------------------------------------------------------------------------------
static ObjectPool<Witness> _g_objPool("Witness");
ObjectPool<Witness>& Witness::ObjPool()
{
	return _g_objPool;
}

//-------------------------------------------------------------------------------------
Witness* Witness::createPoolObject(const std::string& logPoint)
{
	return _g_objPool.createObject(logPoint);
}

//-------------------------------------------------------------------------------------
void Witness::reclaimPoolObject(Witness* obj)
{
	_g_objPool.reclaimObject(obj);
}

//-------------------------------------------------------------------------------------
void Witness::destroyObjPool()
{
	DEBUG_MSG(fmt::format("Witness::destroyObjPool(): size {}.\n",
		_g_objPool.size()));

	_g_objPool.destroy();
}

//-------------------------------------------------------------------------------------
Witness::SmartPoolObjectPtr Witness::createSmartPoolObj(const std::string& logPoint)
{
	return SmartPoolObjectPtr(new SmartPoolObject<Witness>(ObjPool().createObject(logPoint), _g_objPool));
}

//-------------------------------------------------------------------------------------
void Witness::onReclaimObject()
{
	setSchedulerPending(false);
	setVolatileUpdatesEnabled(true);
	synchronizeViewEntityMetrics();
	clearVolatileDirtyQueue();
	fullScanRequired_ = true;
	detailLevelScanRequired_ = false;
	nextEntityRefGeneration_ = 1;
}

//-------------------------------------------------------------------------------------
const Position3D& Witness::basePos()
{
	return pEntity()->position();
}

//-------------------------------------------------------------------------------------
const Direction3D& Witness::baseDir()
{
	return pEntity()->direction();
}

//-------------------------------------------------------------------------------------
void Witness::setViewRadius(float radius, float hyst)
{
	if(!g_kbeSrvConfig.getCellApp().use_coordinate_system)
		return;

	viewRadius_ = radius;
	viewHysteresisArea_ = hyst;

	// 由于位置同步使用了相对位置压缩传输，可用范围为-512~512之间，因此超过范围将出现同步错误
	// 这里做一个限制，如果需要过大的数值客户端应该调整坐标单位比例，将其放大使用。
	// 参考: MemoryStream::appendPackXZ
	if(viewRadius_ + viewHysteresisArea_ > 512)
	{
		if (g_kbeSrvConfig.getCellApp().entity_posdir_updates_type > 0)
		{
			viewRadius_ = 512 - 5.0f;
			viewHysteresisArea_ = 5.0f;

			ERROR_MSG(fmt::format("Witness::setViewRadius({}): viewRadius({}) cannot be greater than 512! Beyond 512, please set kbengine[_defaults].xml->entity_posdir_updates->type to 0.\n",
				(pEntity_ ? pEntity_->id() : 0), (viewRadius_ + viewHysteresisArea_)));

			// 不返回，继续生效
			// return;
		}
	}

	if (viewRadius_ > 0.f && pEntity_)
	{
		if (pViewTrigger_ == NULL)
		{
			pViewTrigger_ = new ViewTrigger((CoordinateNode*)pEntity_->pEntityCoordinateNode(), viewRadius_, viewRadius_);

			// 如果实体已经在场景中，那么需要安装
			if (((CoordinateNode*)pEntity_->pEntityCoordinateNode())->pCoordinateSystem())
				pViewTrigger_->install();
		}
		else
		{
			pViewTrigger_->update(viewRadius_, viewRadius_);

			// 如果实体已经在场景中，那么需要安装
			if (!pViewTrigger_->isInstalled() && ((CoordinateNode*)pEntity_->pEntityCoordinateNode())->pCoordinateSystem())
				pViewTrigger_->reinstall((CoordinateNode*)pEntity_->pEntityCoordinateNode());
		}

		if (viewHysteresisArea_ > 0.01f && pEntity_/*上面update流程可能导致销毁 */)
		{
			if (pViewHysteresisAreaTrigger_ == NULL)
			{
				pViewHysteresisAreaTrigger_ = new ViewTrigger((CoordinateNode*)pEntity_->pEntityCoordinateNode(),
					viewHysteresisArea_ + viewRadius_, viewHysteresisArea_ + viewRadius_);

				if (((CoordinateNode*)pEntity_->pEntityCoordinateNode())->pCoordinateSystem())
					pViewHysteresisAreaTrigger_->install();
			}
			else
			{
				pViewHysteresisAreaTrigger_->update(viewHysteresisArea_ + viewRadius_, viewHysteresisArea_ + viewRadius_);

				// 如果实体已经在场景中，那么需要安装
				if (!pViewHysteresisAreaTrigger_->isInstalled() && ((CoordinateNode*)pEntity_->pEntityCoordinateNode())->pCoordinateSystem())
					pViewHysteresisAreaTrigger_->reinstall((CoordinateNode*)pEntity_->pEntityCoordinateNode());
			}
		}
		else
		{
			// 注意：此处如果不销毁pViewHysteresisAreaTrigger_则必须是update
			// 因为离开View的判断如果pViewHysteresisAreaTrigger_存在，那么必须出了pViewHysteresisAreaTrigger_才算出View
			if (pViewHysteresisAreaTrigger_)
				pViewHysteresisAreaTrigger_->update(viewHysteresisArea_ + viewRadius_, viewHysteresisArea_ + viewRadius_);
		}
	}
	else
	{
		uninstallViewTrigger();
	}
}

//-------------------------------------------------------------------------------------
void Witness::onEnterView(ViewTrigger* pViewTrigger, Entity* pEntity)
{
	if (!pEntity_->allowsAOI(*pEntity))
		return;

	const auto ref = viewEntities_map_.find(pEntity->id());
	const uint32 flags = ref != viewEntities_map_.end() ? ref->second->flags() : ENTITYREF_FLAG_UNKONWN;
	const bool handoff = (flags & ENTITYREF_FLAG_HANDOFF_PENDING) != 0;
	// 迁入 Witness 带来的可见引用已经占用客户端别名，可以绑定占位节点等正式快照。
	// 其他观察者须等新 Real 确认位置后才可建立关系。
	if (pEntity->isBoundaryGhost() && !pEntity->boundaryGhostSnapshot() &&
		!(handoff && (flags & ENTITYREF_FLAG_NORMAL)))
		return;
	if (pViewHysteresisAreaTrigger_ == pViewTrigger && !handoff)
	{
		// 外圈不能接纳新实体；只允许仍在客户端可见的旧 Ghost 被同 ID 的新 Ghost 替换。
		const uint32 rebindFlags = ENTITYREF_FLAG_NORMAL | ENTITYREF_FLAG_LEAVE_CLIENT_PENDING |
			ENTITYREF_FLAG_GHOST_REBIND_PENDING;
		if ((flags & rebindFlags) != rebindFlags || !pEntity->isBoundaryGhost() || pEntity->isDestroyed())
			return;
	}

	// 先增加一个引用，避免实体在回调中被销毁造成后续判断出错
	Py_INCREF(pEntity);

	// 在onEnteredView和addWitnessed可能导致自己销毁然后
	// pEntity_将被设置为NULL，后面没有机会DECREF
	Entity* pSelfEntity = pEntity_;
	Py_INCREF(pSelfEntity);

	if (ref != viewEntities_map_.end())
	{
		EntityRef* pEntityRef = ref->second;
		if ((pEntityRef->flags() & ENTITYREF_FLAG_LEAVE_CLIENT_PENDING) > 0)
		{
			//DEBUG_MSG(fmt::format("Witness::onEnterView: {} entity={}\n", 
			//	pEntity_->id(), pEntity->id()));

			// Leave is still queued and has not reached the client. Coalesce the reversal instead of
			// emitting a synthetic Leave+Enter pair, which shifts every later alias and amplifies AOI
			// churn. Keep the current generation and queue ownership: the retained structural entry
			// becomes a state-skip, while queueEntityRefVolatile adds at most one missing volatile item.
			// Leave 仍在队列中且尚未到达客户端；直接合并反向状态，避免额外 Leave+Enter 使后续
			// 所有别名移位并放大 AOI 抖动。保留当前 generation 与队列所有权：旧结构项自然变为
			// state-skip，queueEntityRefVolatile 最多只补入一个缺失的 volatile 项。
			const bool wasVisibleToClient =
				(pEntityRef->flags() & ENTITYREF_FLAG_NORMAL) > 0;
			// 重连重建期间可能发生 AOI 离开后立即返回。只有尚未到达新客户端的 Entity
			// 才保留待重放状态；已可见实体必须回到纯 NORMAL，满足后续更新状态约束。
			// AOI may leave and re-enter during a reconnect rebuild. Preserve replay only for an
			// Entity not yet delivered to the new client; visible entities must return to pure NORMAL.
			const uint32 controlReplayFlag = wasVisibleToClient ? 0 :
				(pEntityRef->flags() & ENTITYREF_FLAG_CONTROL_REPLAY_PENDING);
			pEntityRef->flags((wasVisibleToClient ?
				ENTITYREF_FLAG_NORMAL : ENTITYREF_FLAG_ENTER_CLIENT_PENDING) | controlReplayFlag);
			pEntityRef->pEntity(pEntity);
			// 交接只保留客户端别名与 LOD，不能认定目标 Ghost 快照已经发过。
			// Real 沿用原来的 LOD 补发；Ghost 由下面的队列按新快照补发。
			if (handoff && !pEntity->isBoundaryGhost())
			{
				pEntityRef->detailLevel(DETAIL_LEVEL_NONE);
				pEntityRef->boundaryGhostSnapshot(pEntity->boundaryGhostSnapshot());
			}
			queueEntityRefVolatile(pEntityRef);
			g_witnessLoadMetrics.recordCancelledPendingLeave();
			pEntity->addWitnessed(pEntity_);
			if (!handoff)
				pSelfEntity->onEnteredView(pEntity);
		}

		Py_DECREF(pEntity);
		Py_DECREF(pSelfEntity);
		return;
	}

	//DEBUG_MSG(fmt::format("Witness::onEnterView: {} entity={}\n", 
	//	pEntity_->id(), pEntity->id()));
	
	EntityRef* pEntityRef = EntityRef::createPoolObject(OBJECTPOOL_POINT);
	pEntityRef->pEntity(pEntity);
	initializeEntityRefLifecycle(pEntityRef);
	pEntityRef->flags(pEntityRef->flags() | ENTITYREF_FLAG_ENTER_CLIENT_PENDING);
	viewEntities_.push_back(pEntityRef);
	viewEntities_map_[pEntityRef->id()] = pEntityRef;
	synchronizeViewEntityMetrics();
	KBE_ASSERT(viewEntities_map_.size() <= static_cast<size_t>(std::numeric_limits<int>::max()));
	// pending-enter 实体尚未存在于客户端别名表，不能占用可见实体的连续编号。
	// A pending-enter entity is absent from the client alias table and must not reserve a visible alias.
	pEntityRef->aliasID(-1);
	queueEntityRefVolatile(pEntityRef);
	
	pEntity->addWitnessed(pEntity_);
	pSelfEntity->onEnteredView(pEntity);

	Py_DECREF(pEntity);
	Py_DECREF(pSelfEntity);
}

void Witness::reconcileAOIFilter()
{
	for (auto* ref : viewEntities_)
		if (ref->pEntity() && !pEntity_->allowsAOI(*ref->pEntity()))
			_onLeaveView(ref);

	if (pViewTrigger_)
		pViewTrigger_->forEachEntityNode([this](CoordinateNode* node) { pViewTrigger_->onEnter(node); });
}

//-------------------------------------------------------------------------------------
void Witness::onLeaveView(ViewTrigger* pViewTrigger, Entity* pEntity)
{
	// 如果设置过Hysteresis区域，那么离开Hysteresis区域才算离开View
	if (pViewHysteresisAreaTrigger_ && pViewHysteresisAreaTrigger_ != pViewTrigger)
		return;

	VIEW_ENTITIES_MAP::iterator iter = viewEntities_map_.find(pEntity->id());
	// 旧坐标节点的离开通知不能解除同 ID 新 Ghost 已恢复的观察关系。
	if (iter == viewEntities_map_.end() || iter->second->pEntity() != pEntity)
		return;

	_onLeaveView(iter->second);
}

//-------------------------------------------------------------------------------------
void Witness::_onLeaveView(EntityRef* pEntityRef)
{
	//DEBUG_MSG(fmt::format("Witness::onLeaveView: {} entity={}\n", 
	//	pEntity_->id(), pEntityRef->id()));

	// 这里不delete， 我们需要待update将此行为更新至客户端时再进行
	//EntityRef::reclaimPoolObject((*iter));
	//viewEntities_.erase(iter);
	//viewEntities_map_.erase(iter);

	pEntityRef->flags(((pEntityRef->flags() | ENTITYREF_FLAG_LEAVE_CLIENT_PENDING) & ~(ENTITYREF_FLAG_ENTER_CLIENT_PENDING)));

	if(pEntityRef->pEntity())
	{
		if ((pEntityRef->flags() & ENTITYREF_FLAG_NORMAL) && pEntityRef->pEntity()->isBoundaryGhost() &&
			pEntityRef->pEntity()->isDestroyed())
			pEntityRef->flags(pEntityRef->flags() | ENTITYREF_FLAG_GHOST_REBIND_PENDING);

		if (pEntityRef->producerPending())
		{
			pEntityRef->pEntity()->onWitnessVolatileDequeued();
			pEntityRef->producerPending(false);
		}
		pEntityRef->pEntity()->delWitnessed(pEntity_);
	}

	pEntityRef->pEntity(NULL);
	queueEntityRefVolatile(pEntityRef);
}

//-------------------------------------------------------------------------------------
void Witness::resetViewEntities()
{
	requireFullScan();
	clientViewSize_ = 0;
	VIEW_ENTITIES::iterator iter = viewEntities_.begin();
	for(; iter != viewEntities_.end(); )
	{
		if(((*iter)->flags() & ENTITYREF_FLAG_LEAVE_CLIENT_PENDING) > 0)
		{
			viewEntities_map_.erase((*iter)->id());
			EntityRef::reclaimPoolObject((*iter));
			iter = viewEntities_.erase(iter);
			continue;
		}

		// resetViewEntities() 表示客户端世界被整体重建。服务端保留的 controlledBy
		// 不会再次触发 setControlledBy()，因此随 EnterWorld 标记一次控制状态重放。
		// resetViewEntities() rebuilds the client's world. The retained controlledBy value does
		// not call setControlledBy() again, so replay its state with the next EnterWorld.
		(*iter)->flags(ENTITYREF_FLAG_ENTER_CLIENT_PENDING | ENTITYREF_FLAG_CONTROL_REPLAY_PENDING);
		++iter;
	}
	synchronizeViewEntityMetrics();
	
	updateEntitiesAliasID();
}

//-------------------------------------------------------------------------------------
void Witness::onEnterSpace(Space* pSpace, bool recordMigrationStages)
{
	const uint64 networkNotifyStart = recordMigrationStages ? scriptStageStartStamps() : 0;
	Network::Bundle* pSendBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	NETWORK_ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pEntity_->id(), (*pSendBundle));

	// 通知位置强制改变
	Position3D &pos = pEntity_->position();
	Direction3D &dir = pEntity_->direction();
	ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pSendBundle, ClientInterface::onSetEntityPosAndDir, setEntityPosAndDir);
	(*pSendBundle) << pEntity_->id();
	(*pSendBundle) << pos.x << pos.y << pos.z;
	(*pSendBundle) << dir.roll() << dir.pitch() << dir.yaw();
	ENTITY_MESSAGE_FORWARD_CLIENT_END(pSendBundle, ClientInterface::onSetEntityPosAndDir, setEntityPosAndDir);
	
	// 通知进入了新地图
	ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pSendBundle, ClientInterface::onEntityEnterSpace, entityEnterSpace);

	(*pSendBundle) << pEntity_->id();
	(*pSendBundle) << pSpace->id();
	if(!pEntity_->isOnGround())
		(*pSendBundle) << pEntity_->isOnGround();

	ENTITY_MESSAGE_FORWARD_CLIENT_END(pSendBundle, ClientInterface::onEntityEnterSpace, entityEnterSpace);

	// 发送消息并清理
	pEntity_->clientEntityCall()->sendCall(pSendBundle);
	if (recordMigrationStages)
	{
		scriptStageMetrics().record(SCRIPT_STAGE_MIGRATION_WITNESS_NETWORK_NOTIFY,
			scriptStageDurationNanos(networkNotifyStart), true, "reqTeleportToCellApp");
	}

	const uint64 viewTriggerInstallStart = recordMigrationStages ? scriptStageStartStamps() : 0;
	installViewTrigger();
	if (recordMigrationStages)
	{
		scriptStageMetrics().record(SCRIPT_STAGE_MIGRATION_WITNESS_VIEW_TRIGGER_INSTALL,
			scriptStageDurationNanos(viewTriggerInstallStart), true, "reqTeleportToCellApp");
	}
}

//-------------------------------------------------------------------------------------
void Witness::onLeaveSpace(Space* pSpace)
{
	uninstallViewTrigger();

	Network::Bundle* pSendBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	NETWORK_ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pEntity_->id(), (*pSendBundle));

	ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pSendBundle, ClientInterface::onEntityLeaveSpace, entityLeaveSpace);
	(*pSendBundle) << pEntity_->id();
	ENTITY_MESSAGE_FORWARD_CLIENT_END(pSendBundle, ClientInterface::onEntityLeaveSpace, entityLeaveSpace);
	pEntity_->clientEntityCall()->sendCall(pSendBundle);

	lastBasePos_.z = -FLT_MAX;
	lastBaseDir_.yaw(-FLT_MAX);

	VIEW_ENTITIES::iterator iter = viewEntities_.begin();
	for(; iter != viewEntities_.end(); ++iter)
	{
		if((*iter)->pEntity())
		{
			(*iter)->pEntity()->delWitnessed(pEntity_);
		}

		EntityRef::reclaimPoolObject((*iter));
	}

	viewEntities_.clear();
	viewEntities_map_.clear();
	synchronizeViewEntityMetrics();
	clearVolatileDirtyQueue();
	fullScanRequired_ = true;

	clientViewSize_ = 0;
}

//-------------------------------------------------------------------------------------
void Witness::installViewTrigger()
{
	if (pViewTrigger_)
	{
		// 在设置View半径为0后掉线重登陆会出现这种情况
		if (viewRadius_ <= 0.f)
			return;

		// 必须先安装pViewHysteresisAreaTrigger_，否则一些极端情况会出现错误的结果
		// 例如：一个Avatar正好进入到世界此时正在安装View触发器，而安装过程中这个实体onWitnessed触发导致自身被销毁了
		// 由于View触发器并未完全安装完毕导致触发器的节点old_xx等都为-FLT_MAX，所以该实体在离开坐标管理器时Avatar的View触发器判断错误
		// 如果先安装pViewHysteresisAreaTrigger_则不会触发实体进入View事件，这样在安装pViewTrigger_时触发事件导致上面出现的问题时也能之前捕获离开事件了
		if (pViewHysteresisAreaTrigger_ && pEntity_/*上面流程可能导致销毁 */)
			pViewHysteresisAreaTrigger_->reinstall((CoordinateNode*)pEntity_->pEntityCoordinateNode());

		if (pEntity_/*上面流程可能导致销毁 */)
			pViewTrigger_->reinstall((CoordinateNode*)pEntity_->pEntityCoordinateNode());
	}
	else
	{
		KBE_ASSERT(pViewHysteresisAreaTrigger_ == NULL);
	}
}

//-------------------------------------------------------------------------------------
void Witness::uninstallViewTrigger()
{
	requireFullScan();
	if (pViewTrigger_)
		pViewTrigger_->uninstall();

	if (pViewHysteresisAreaTrigger_)
		pViewHysteresisAreaTrigger_->uninstall();

	// 通知所有实体离开View
	VIEW_ENTITIES::iterator iter = viewEntities_.begin();
	for (; iter != viewEntities_.end(); ++iter)
	{
		_onLeaveView((*iter));
	}
}

//-------------------------------------------------------------------------------------
bool Witness::pushBundle(Network::Bundle* pBundle)
{
	Network::Channel* pc = pChannel();
	if(!pc)
		return false;

	pc->send(pBundle);
	return true;
}

//-------------------------------------------------------------------------------------
Network::Channel* Witness::pChannel()
{
	if(pEntity_ == NULL)
		return NULL;

	EntityCall* clientMB = pEntity_->clientEntityCall();
	if(!clientMB)
		return NULL;

	Network::Channel* pChannel = clientMB->getChannel();
	if(!pChannel)
		return NULL;
	
	return pChannel;
}

//-------------------------------------------------------------------------------------
void Witness::_addViewEntityIDToBundle(Network::Bundle* pBundle, EntityRef* pEntityRef)
{
	if(!EntityDef::entityAliasID())
	{
		(*pBundle) << pEntityRef->id();
	}
	else
	{
		// 注意：不可在该模块外部使用，否则可能出现客户端表找不到entityID的情况
		// clientViewSize_需要实体真正同步到客户端时才会增加
		if(clientViewSize_ > 255)
		{
			(*pBundle) << pEntityRef->id();
		}
		else
		{
			if ((pEntityRef->flags() & (ENTITYREF_FLAG_NORMAL)) > 0)
			{
				KBE_ASSERT(pEntityRef->aliasID() <= 255);
				(*pBundle) << (uint8)pEntityRef->aliasID();
			}
			else
			{
				(*pBundle) << pEntityRef->id();
			}
		}
	}
}

//-------------------------------------------------------------------------------------
const Network::MessageHandler& Witness::getViewEntityMessageHandler(const Network::MessageHandler& normalMsgHandler,
	const Network::MessageHandler& optimizedMsgHandler, ENTITY_ID entityID, int& ialiasID)
{
	(void)optimizedMsgHandler;
	(void)entityID;
	ialiasID = -1;

	// Property updates and RPCs are produced independently from the deferred AOI structural queue.
	// A compacted one-byte view alias can therefore identify a different Entity during intense
	// Enter/Leave churn. Preserve aliases for high-frequency volatile movement, but carry the full
	// EID for semantic messages where misdelivery corrupts state or dispatches the wrong method.
	// 属性更新和 RPC 与延迟 AOI 结构队列独立产生；高频 Enter/Leave 中压紧的一字节别名可能指向另一实体。
	// 高频位姿仍使用别名，而会修改状态或调用方法的语义消息固定携带完整 EID。
	return normalMsgHandler;
}

//-------------------------------------------------------------------------------------
bool Witness::entityID2AliasID(ENTITY_ID id, uint8& aliasID)
{
	VIEW_ENTITIES_MAP::iterator iter = viewEntities_map_.find(id);
	if (iter == viewEntities_map_.end())
	{
		aliasID = 0;
		return false;
	}

	EntityRef* pEntityRef = iter->second;
	if ((pEntityRef->flags() & (ENTITYREF_FLAG_NORMAL)) <= 0)
	{
		aliasID = 0;
		return false;
	}

	// 溢出
	if (pEntityRef->aliasID() > 255)
	{
		aliasID = 0;
		return false;
	}
	
	aliasID = (uint8)pEntityRef->aliasID();
	return true;
}

//-------------------------------------------------------------------------------------
void Witness::updateEntitiesAliasID(int removedAliasID)
{
	VIEW_ENTITIES::iterator iter = viewEntities_.begin();
	for(; iter != viewEntities_.end(); ++iter)
	{
		EntityRef* pEntityRef = (*iter);
		if ((pEntityRef->flags() & ENTITYREF_FLAG_NORMAL) == 0)
		{
			pEntityRef->aliasID(-1);
			continue;
		}

		// 客户端以 EnterWorld 处理顺序尾插，并在 LeaveWorld 时 vector::erase；空间容器顺序不能重建该表。
		// The client appends in EnterWorld order and uses vector::erase on leave; spatial container order cannot rebuild it.
		if (removedAliasID >= 0 && pEntityRef->aliasID() > removedAliasID)
			pEntityRef->aliasID(pEntityRef->aliasID() - 1);
	}
}

//-------------------------------------------------------------------------------------
void Witness::requireFullScan()
{
	fullScanRequired_ = true;
	refreshSchedulerPending();
}

//-------------------------------------------------------------------------------------
void Witness::prepareFullScanQueue()
{
	// 全量恢复只重建待发送顺序，不在一个 Tick 内直接序列化整个视野。
	// A full recovery rebuilds send order only; it must not serialize the entire view in one tick.
	clearVolatileDirtyQueue();
	const size_t scannedEntities = viewEntities_.size();
	for (VIEW_ENTITIES::iterator iter = viewEntities_.begin(); iter != viewEntities_.end(); ++iter)
	{
		(*iter)->volatileQueued(false);
		(*iter)->structuralQueued(false);
		queueEntityRefVolatile(*iter);
	}

	fullScanRequired_ = false;
	volatileQueueCompactionPending_ = true;
	g_witnessLoadMetrics.recordFullScan(scannedEntities);
}

//-------------------------------------------------------------------------------------
void Witness::clearVolatileDirtyQueue()
{
	VIEW_ENTITIES::iterator iter = viewEntities_.begin();
	for (; iter != viewEntities_.end(); ++iter)
	{
		if ((*iter)->producerPending())
		{
			if ((*iter)->pEntity())
				(*iter)->pEntity()->onWitnessVolatileDequeued();
			(*iter)->producerPending(false);
		}
		(*iter)->volatileQueued(false);
		(*iter)->structuralQueued(false);
	}

	const size_t volatileQueuedCount = volatileDirtyQueue_.size() + delayedVolatileQueue_.size();
	const size_t structuralQueuedCount = structuralDirtyQueue_.size();
	g_witnessLoadMetrics.recordDirtyDequeued(volatileQueuedCount, false);
	g_witnessLoadMetrics.recordDirtyDequeued(structuralQueuedCount, true);
	volatileDirtyQueue_.clear();
	delayedVolatileQueue_.clear();
	structuralDirtyQueue_.clear();
	refreshSchedulerPending();
}

//-------------------------------------------------------------------------------------
void Witness::synchronizeViewEntityMetrics()
{
	g_witnessLoadMetrics.synchronizeViewCount(trackedViewEntityCount_, viewEntities_.size());
}

//-------------------------------------------------------------------------------------
void Witness::initializeEntityRefLifecycle(EntityRef* pEntityRef)
{
	// generation 将队列条目绑定到一次可见生命周期，避免对象池地址复用或同 ID 重入让旧条目命中新引用。
	// The generation binds a queue entry to one visibility lifetime, preventing pooled-address reuse or same-ID re-entry from matching a stale entry.
	if (nextEntityRefGeneration_ == 0)
		++nextEntityRefGeneration_;

	pEntityRef->generation(nextEntityRefGeneration_++);
	pEntityRef->volatileQueued(false);
	pEntityRef->structuralQueued(false);
	pEntityRef->producerPending(false);
	pEntityRef->detailLevel(resolveEntityRefDetailLevel(pEntityRef));
}

//-------------------------------------------------------------------------------------
DETAIL_TYPE Witness::resolveEntityRefDetailLevel(EntityRef* pEntityRef) const
{
	if(pEntity_ == NULL || pEntityRef == NULL || pEntityRef->pEntity() == NULL)
		return DETAIL_LEVEL_NONE;

	Entity* pOtherEntity = pEntityRef->pEntity();
	const Position3D& observerPosition = pEntity_->position();
	const Position3D& targetPosition = pOtherEntity->position();
	const float deltaX = targetPosition.x - observerPosition.x;
	const float deltaZ = targetPosition.z - observerPosition.z;
	const float distanceSquared = deltaX * deltaX + deltaZ * deltaZ;
	return pOtherEntity->pScriptModule()->getDetailLevel().resolveLevel(
		distanceSquared, pEntityRef->detailLevel());
}

//-------------------------------------------------------------------------------------
uint32 Witness::appendEntityRefDetailLevelProperties(Network::Bundle* pSendBundle,
	EntityRef* pEntityRef, DETAIL_TYPE minimumDetailLevel, DETAIL_TYPE maximumDetailLevel,
	const PropertyDescription* pLastProperty, ENTITY_PROPERTY_UID lastPropertyParentUID)
{
	if(pSendBundle == NULL || pEntityRef == NULL || pEntityRef->pEntity() == NULL ||
		minimumDetailLevel > maximumDetailLevel || maximumDetailLevel >= DETAIL_LEVEL_COUNT)
	{
		return 0;
	}

	MemoryStream* pStream = MemoryStream::createPoolObject(OBJECTPOOL_POINT);
	Entity* pOtherEntity = pEntityRef->pEntity();
	const uint32 propertyCount = pOtherEntity->addOtherClientDataToStreamByDetailRange(
		pStream, minimumDetailLevel, maximumDetailLevel, pLastProperty, lastPropertyParentUID);
	if(propertyCount > 0)
	{
		ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pSendBundle, ClientInterface::onUpdatePropertys, updatePropertys);
		(*pSendBundle) << pOtherEntity->id();
		pSendBundle->append(*pStream);
		ENTITY_MESSAGE_FORWARD_CLIENT_END(pSendBundle, ClientInterface::onUpdatePropertys, updatePropertys);
	}

	MemoryStream::reclaimPoolObject(pStream);
	return propertyCount;
}

//-------------------------------------------------------------------------------------
bool Witness::hasPendingBoundaryGhostSnapshot(const EntityRef& entityRef)
{
	const Entity* pEntity = entityRef.pEntity();
	const uint64 snapshot = pEntity ? pEntity->boundaryGhostSnapshot() : 0;
	return snapshot != 0 && snapshot != entityRef.boundaryGhostSnapshot();
}

//-------------------------------------------------------------------------------------
bool Witness::appendPendingBoundaryGhostSnapshot(Network::Bundle* pSendBundle, EntityRef& entityRef,
	const PropertyDescription* pLastProperty, ENTITY_PROPERTY_UID lastPropertyParentUID)
{
	KBE_ASSERT(entityRef.flags() == ENTITYREF_FLAG_NORMAL && entityRef.pEntity());
	const uint64 snapshot = entityRef.pEntity()->boundaryGhostSnapshot();
	if (snapshot == entityRef.boundaryGhostSnapshot())
		return false;
	if (snapshot == 0)
	{
		entityRef.boundaryGhostSnapshot(0);
		return false;
	}

	// 客户端仍使用原对象；只补发当前 LOD 可见的属性，不重建组件或分配 alias。
	const DETAIL_TYPE detailLevel = resolveEntityRefDetailLevel(&entityRef);
	appendEntityRefDetailLevelProperties(pSendBundle, &entityRef, detailLevel, DETAIL_LEVEL_FAR,
		pLastProperty, lastPropertyParentUID);

	// 观察者也在交接时，BaseApp 会等源端释放再按序放行目标端消息。
	entityRef.detailLevel(detailLevel);
	entityRef.boundaryGhostSnapshot(snapshot);
	return true;
}

//-------------------------------------------------------------------------------------
bool Witness::sendPendingBoundaryGhostSnapshotForProperty(EntityRef& entityRef,
	const PropertyDescription& property, ENTITY_PROPERTY_UID parentUID)
{
	if (!hasPendingBoundaryGhostSnapshot(entityRef))
		return false;

	// 详情等级可能没有可补发的属性；独立 Bundle 为空时可直接回收，不碰 Channel 的队尾。
	Network::Bundle* pSendBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
	NETWORK_ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pEntity_->id(), (*pSendBundle));
	const auto headerLength = pSendBundle->currMsgLength();
	appendPendingBoundaryGhostSnapshot(pSendBundle, entityRef, &property, parentUID);
	if (pSendBundle->currMsgLength() > headerLength)
		sendToClient(ClientInterface::onUpdatePropertys, pSendBundle);
	else
		Network::Bundle::reclaimPoolObject(pSendBundle);
	return true;
}

//-------------------------------------------------------------------------------------
void Witness::updateEntityRefDetailLevel(Network::Bundle* pSendBundle, EntityRef* pEntityRef)
{
	if(pEntityRef == NULL || pEntityRef->pEntity() == NULL)
		return;

	const DETAIL_TYPE previousLevel = pEntityRef->detailLevel();
	const DETAIL_TYPE currentLevel = resolveEntityRefDetailLevel(pEntityRef);
	if(currentLevel == previousLevel)
		return;

	pEntityRef->detailLevel(currentLevel);
	if((pEntityRef->flags() & ENTITYREF_FLAG_NORMAL) == 0 || currentLevel >= previousLevel)
		return;

	const DETAIL_TYPE maximumDetailLevel = previousLevel > DETAIL_LEVEL_FAR ?
		DETAIL_LEVEL_FAR : static_cast<DETAIL_TYPE>(previousLevel - 1);
	appendEntityRefDetailLevelProperties(pSendBundle, pEntityRef, currentLevel, maximumDetailLevel);
}

//-------------------------------------------------------------------------------------
void Witness::processDetailLevelScan(Network::Bundle* pSendBundle)
{
	if(!detailLevelScanRequired_)
		return;

	detailLevelScanRequired_ = false;
	for(VIEW_ENTITIES::iterator iter = viewEntities_.begin(); iter != viewEntities_.end(); ++iter)
	{
		EntityRef* pEntityRef = *iter;
		// 同一份快照负责当前 LOD 的全部可见属性，不能先从独立的 LOD 扫描发出其中一部分。
		if ((pEntityRef->flags() & ENTITYREF_FLAG_NORMAL) > 0 && !hasPendingBoundaryGhostSnapshot(*pEntityRef))
			updateEntityRefDetailLevel(pSendBundle, pEntityRef);
	}
}

//-------------------------------------------------------------------------------------
bool Witness::queueEntityRefVolatile(EntityRef* pEntityRef, bool requeue)
{
	// 结构消息必须绕过 volatile 背压，因此使用独立优先队列；generation + 双 queued 标记
	// 允许结构事件提升已经排队的 volatile 项，而不需要在线性容器中搜索和删除旧条目。
	// Structural messages must bypass volatile backpressure, so they use a dedicated priority queue.
	// Generation plus two queued flags promotes an already queued volatile item without searching a linear container.
	if (!pEntityRef || pEntityRef->flags() == ENTITYREF_FLAG_UNKONWN)
		return false;
	setSchedulerPending(true);

	if (isStructuralUpdate(pEntityRef))
	{
		const bool promoted = pEntityRef->volatileQueued();
		if (structuralDirtyQueue_.enqueue(
			pEntityRef->id(), pEntityRef->generation(), pEntityRef->structuralQueuedRef()))
		{
			g_witnessLoadMetrics.recordDirtyEnqueued(
				volatileDirtyQueue_.size() + structuralDirtyQueue_.size(), requeue, true, promoted);
		}
		else
		{
			g_witnessLoadMetrics.recordQueueDeduplicated();
		}
		return pEntityRef->structuralQueued();
	}

	if (volatileDirtyQueue_.enqueue(
		pEntityRef->id(), pEntityRef->generation(), pEntityRef->volatileQueuedRef()))
	{
		g_witnessLoadMetrics.recordDirtyEnqueued(
			volatileDirtyQueue_.size() + structuralDirtyQueue_.size(), requeue, false, false);
	}
	else
	{
		g_witnessLoadMetrics.recordQueueDeduplicated();
	}
	return pEntityRef->volatileQueued();
}

//-------------------------------------------------------------------------------------
uint32 Witness::volatileUpdateIntervalTicks(Entity* pOtherEntity) const
{
	if (!pEntity_ || !pOtherEntity)
		return 1;

	const EngineComponentInfo& config = g_kbeSrvConfig.getCellApp();
	const Position3D& observerPosition = pEntity_->position();
	const Position3D& targetPosition = pOtherEntity->position();
	const float deltaX = targetPosition.x - observerPosition.x;
	const float deltaZ = targetPosition.z - observerPosition.z;
	const float distanceSquared = deltaX * deltaX + deltaZ * deltaZ;
	const WitnessVolatileLodConfig lodConfig = {
		config.witness_volatile_lod_enabled,
		config.witness_volatile_lod_minimum_view_entities,
		config.witness_volatile_lod_near_distance,
		config.witness_volatile_lod_medium_distance,
		config.witness_volatile_lod_medium_interval_ticks,
		config.witness_volatile_lod_far_interval_ticks
	};
	return witnessVolatileIntervalTicks(lodConfig, viewEntities_.size(), distanceSquared);
}

//-------------------------------------------------------------------------------------
void Witness::scheduleEntityRefVolatile(EntityRef* pEntityRef)
{
	if (!pEntityRef || !pEntityRef->pEntity() || isStructuralUpdate(pEntityRef))
		return;

	const uint32 intervalTicks = volatileUpdateIntervalTicks(pEntityRef->pEntity());
	const uint32 phaseKey = witnessVolatilePhaseKey(pEntity_->id(), pEntityRef->id());
	const uint64 dueTick = witnessNextVolatileTick(g_kbetime, intervalTicks, phaseKey);
	const EngineComponentInfo& config = g_kbeSrvConfig.getCellApp();
	const uint32 maximumIntervalTicks = KBE_MAX(
		config.witness_volatile_lod_medium_interval_ticks,
		config.witness_volatile_lod_far_interval_ticks);
	if (delayedVolatileQueue_.schedule(
		pEntityRef->id(), pEntityRef->generation(), g_kbetime, dueTick,
		maximumIntervalTicks, pEntityRef->volatileQueuedRef()))
	{
		g_witnessLoadMetrics.recordDirtyEnqueued(
			volatileDirtyQueue_.size() + delayedVolatileQueue_.size() + structuralDirtyQueue_.size(),
			true, false, false);
		g_witnessLoadMetrics.recordLodScheduled(intervalTicks);
	}
}

//-------------------------------------------------------------------------------------
void Witness::activateDueVolatileUpdates()
{
	// Buckets transfer ownership in O(1) per relation. Generation validation remains in the normal active path.
	// 时间轮按关系 O(1) 转移所有权，generation 校验仍由统一的活跃队列路径完成。
	delayedVolatileQueue_.activateDue(g_kbetime, volatileDirtyQueue_);
	if (volatileDirtyQueue_.size() > 0)
		setSchedulerPending(true);
}

// Immediate queues and a required full scan are the only work eligible for the
// global admission window. Delayed LOD entries intentionally remain outside it.
// 即时队列或待执行全量扫描才占用全局准入窗口，延迟 LOD 条目不占用该窗口。
void Witness::setSchedulerPending(bool pending)
{
	if (schedulerPending_ == pending)
		return;
	schedulerPending_ = pending;
	if (pending)
	{
		++g_witnessPendingCount;
		g_witnessLoadMetrics.recordPendingArrival();
	}
	else
	{
		KBE_ASSERT(g_witnessPendingCount > 0);
		--g_witnessPendingCount;
	}
}

void Witness::refreshSchedulerPending()
{
	setSchedulerPending((fullScanRequired_ && !viewEntities_.empty()) ||
		(detailLevelScanRequired_ && !viewEntities_.empty()) || volatileDirtyQueue_.size() > 0 ||
		structuralDirtyQueue_.size() > 0);
}

//-------------------------------------------------------------------------------------
void Witness::releaseVolatileProducerIfDelivered(EntityRef* pEntityRef)
{
	// processEntityRefUpdate 可能立即把持续移动的关系重新排入 volatile 队列，结构提升也可能
	// 已经在优先队列等待。只有两个队列都不再负责交付该实体最新位姿时，才允许 Entity 的
	// 下一次坐标变化重新扫描观察者；否则每个 Tick 都会产生 O(观察者数) 的无效 dedupe 扫描。
	// processEntityRefUpdate may immediately requeue a continuously moving relation, while a structural
	// promotion may already be waiting in the priority queue. Release the Entity producer only when neither
	// queue still owns delivery of its latest pose, avoiding an O(observer count) dedupe scan every tick.
	if (!pEntityRef || pEntityRef->volatileQueued() || pEntityRef->structuralQueued())
		return;

	Entity* pEntity = pEntityRef->pEntity();
	if (pEntityRef->producerPending())
	{
		pEntityRef->producerPending(false);
		if (pEntity)
			pEntity->onWitnessVolatileDequeued();
	}
}

//-------------------------------------------------------------------------------------
void Witness::setVolatileUpdatesEnabled(bool enabled)
{
	if (volatileUpdatesEnabled_ == enabled)
		return;

	volatileUpdatesEnabled_ = enabled;
	g_witnessLoadMetrics.recordVolatileSuppression(!enabled);
}

//-------------------------------------------------------------------------------------
void Witness::markViewEntityVolatileDirty(ENTITY_ID entityID)
{
	VIEW_ENTITIES_MAP::iterator iter = viewEntities_map_.find(entityID);
	if (iter == viewEntities_map_.end())
		return;

	EntityRef* pEntityRef = iter->second;
	const bool wasQueued = pEntityRef->volatileQueued() || pEntityRef->structuralQueued();
	if (queueEntityRefVolatile(pEntityRef) && !wasQueued && !pEntityRef->producerPending())
	{
		pEntityRef->producerPending(true);
		if (pEntityRef->pEntity())
			pEntityRef->pEntity()->onWitnessVolatileQueued();
	}
}

//-------------------------------------------------------------------------------------
void Witness::onOwnerPositionChanged()
{
	// 观察者一次 Tick 内可能被多个控制器修正坐标，只保留一次关系扫描请求。
	// Multiple controllers may adjust the observer in one tick; one relationship scan is sufficient.
	if(viewEntities_.empty() || detailLevelScanRequired_)
		return;

	detailLevelScanRequired_ = true;
	setSchedulerPending(true);
}

//-------------------------------------------------------------------------------------
bool Witness::needsVolatileUpdate(Entity* pEntity)
{
	return getEntityVolatileDataUpdateFlags(pEntity) != UPDATE_FLAG_NULL;
}

//-------------------------------------------------------------------------------------
bool Witness::isStructuralUpdate(const EntityRef* pEntityRef) const
{
	const uint32 structuralFlags = ENTITYREF_FLAG_ENTER_CLIENT_PENDING | ENTITYREF_FLAG_LEAVE_CLIENT_PENDING;
	return (pEntityRef->flags() & structuralFlags) != 0;
}

//-------------------------------------------------------------------------------------
bool Witness::processEntityRefUpdate(Network::Bundle* pSendBundle, EntityRef* pEntityRef)
{
	if ((pEntityRef->flags() & ENTITYREF_FLAG_ENTER_CLIENT_PENDING) > 0)
	{
		// 进入通知必须重新按 ID 查找实体；脚本回调可能已经销毁原对象，不能使用缓存指针。
		// Enter notification must resolve the entity by ID because script callbacks may have destroyed the cached object.
		Entity* pOtherEntity = Cellapp::getSingleton().findEntity(pEntityRef->id());
		if (pOtherEntity == NULL)
			return false;

		const bool replayControlledBy =
			(pEntityRef->flags() & ENTITYREF_FLAG_CONTROL_REPLAY_PENDING) > 0;
		pEntityRef->removeflags(ENTITYREF_FLAG_ENTER_CLIENT_PENDING |
			ENTITYREF_FLAG_CONTROL_REPLAY_PENDING);

		MemoryStream* pStream = MemoryStream::createPoolObject(OBJECTPOOL_POINT);
		pOtherEntity->addPositionAndDirectionToStream(*pStream, true);
		pOtherEntity->addClientDataToStream(pStream, true);

		ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pSendBundle, ClientInterface::onUpdatePropertys, updatePropertys);
		(*pSendBundle) << pOtherEntity->id();
		(*pSendBundle).append(*pStream);
		MemoryStream::reclaimPoolObject(pStream);
		ENTITY_MESSAGE_FORWARD_CLIENT_END(pSendBundle, ClientInterface::onUpdatePropertys, updatePropertys);

		ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pSendBundle, ClientInterface::onEntityEnterWorld, entityEnterWorld);
		(*pSendBundle) << pOtherEntity->id();
		pOtherEntity->pScriptModule()->addSmartUTypeToBundle(pSendBundle);
		if (!pOtherEntity->isOnGround())
			(*pSendBundle) << pOtherEntity->isOnGround();
		ENTITY_MESSAGE_FORWARD_CLIENT_END(pSendBundle, ClientInterface::onEntityEnterWorld, entityEnterWorld);

		// 客户端收到 EnterWorld 后才创建 Entity。控制状态必须紧随其后写入同一有序
		// 消息流，否则 onControlEntity 会因目标尚不存在而被客户端丢弃。
		// The client creates the Entity when handling EnterWorld. Append the control state to the
		// same ordered stream so onControlEntity cannot arrive before its target exists.
		if (replayControlledBy && pOtherEntity->controlledBy() != NULL &&
			pOtherEntity->controlledBy()->id() == pEntity_->id())
		{
			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pSendBundle, ClientInterface::onControlEntity, controlEntity);
			(*pSendBundle) << pOtherEntity->id() << static_cast<int8>(1);
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pSendBundle, ClientInterface::onControlEntity, controlEntity);
		}

		pEntityRef->flags(ENTITYREF_FLAG_NORMAL);
		pEntityRef->detailLevel(resolveEntityRefDetailLevel(pEntityRef));
		pEntityRef->boundaryGhostSnapshot(pOtherEntity->boundaryGhostSnapshot());
		// EnterWorld 在客户端按尾插建立别名；这里必须使用发送前的客户端可见数量。
		// EnterWorld appends to the client alias table, so use the visible count before incrementing it.
		pEntityRef->aliasID(static_cast<int>(clientViewSize_));
		KBE_ASSERT(clientViewSize_ != 65535);
		++clientViewSize_;

		if (needsVolatileUpdate(pOtherEntity))
			scheduleEntityRefVolatile(pEntityRef);

		return true;
	}

	if ((pEntityRef->flags() & ENTITYREF_FLAG_LEAVE_CLIENT_PENDING) > 0)
	{
		pEntityRef->removeflags(ENTITYREF_FLAG_LEAVE_CLIENT_PENDING);
		if ((pEntityRef->flags() & ENTITYREF_FLAG_NORMAL) > 0)
		{
			// Leave changes the client's alias table and therefore must identify the entity by its
			// stable ID. A stale one-byte alias can erase a different entity and corrupt every later
			// alias; the three-byte saving is not worth that structural risk under heavy AOI churn.
			// Leave 会改变客户端别名表，因此必须使用稳定的完整实体 ID。过期的一字节别名会
			// 删除错误实体并污染后续所有别名；在高频 AOI 抖动下不值得为节省三字节承担该风险。
			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pSendBundle, ClientInterface::onEntityLeaveWorld, leaveWorld);
			(*pSendBundle) << pEntityRef->id();
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pSendBundle, ClientInterface::onEntityLeaveWorld, leaveWorld);

			KBE_ASSERT(clientViewSize_ > 0);
			--clientViewSize_;
		}

		return false;
	}

	Entity* pOtherEntity = pEntityRef->pEntity();
	if (pOtherEntity == NULL)
	{
		KBE_ASSERT(clientViewSize_ > 0);
		--clientViewSize_;
		return false;
	}

	if (!appendPendingBoundaryGhostSnapshot(pSendBundle, *pEntityRef))
		updateEntityRefDetailLevel(pSendBundle, pEntityRef);
	const uint32 flags = getEntityVolatileDataUpdateFlags(pOtherEntity);
	addUpdateToStream(pSendBundle, flags, pEntityRef);
	if (flags != UPDATE_FLAG_NULL)
		scheduleEntityRefVolatile(pEntityRef);

	return true;
}

//-------------------------------------------------------------------------------------
void Witness::removeViewEntityRef(EntityRef* pEntityRef)
{
	if (pEntityRef->producerPending())
	{
		if (pEntityRef->pEntity())
			pEntityRef->pEntity()->onWitnessVolatileDequeued();
		pEntityRef->producerPending(false);
		pEntityRef->volatileQueued(false);
	}

	const int removedAliasID = pEntityRef->aliasID();
	viewEntities_map_.erase(pEntityRef->id());
	for (VIEW_ENTITIES::iterator iter = viewEntities_.begin(); iter != viewEntities_.end(); ++iter)
	{
		if (*iter == pEntityRef)
		{
			viewEntities_.erase(iter);
			break;
		}
	}

	EntityRef::reclaimPoolObject(pEntityRef);
	synchronizeViewEntityMetrics();
	updateEntitiesAliasID(removedAliasID);
}

//-------------------------------------------------------------------------------------
void Witness::processVolatileDirtyQueue(Network::Bundle* pSendBundle)
{
	activateDueVolatileUpdates();
	const bool volatileSuppressed = !volatileUpdatesEnabled_;
	if (volatileSuppressed && structuralDirtyQueue_.size() == 0 && volatileDirtyQueue_.size() == 0)
	{
		// No queued work means there is nothing useful to refresh while congested.
		// 拥塞时若两个队列均为空，则没有值得发送的保活状态。
		g_witnessLoadMetrics.recordSuppressedUpdateSkip();
		refreshSchedulerPending();
		return;
	}

	const EngineComponentInfo& config = g_kbeSrvConfig.getCellApp();
	uint32 volatileByteLimit = config.witness_volatile_bytes_per_tick;
	if (volatileSuppressed &&
		(volatileByteLimit == 0 || volatileByteLimit > SUPPRESSED_VOLATILE_MAX_BYTES_PER_TICK))
	{
		volatileByteLimit = SUPPRESSED_VOLATILE_MAX_BYTES_PER_TICK;
	}
	WitnessVolatileBudget volatileBudget(volatileByteLimit);
	WitnessVolatileBudget sendBudget(witnessEffectiveByteLimit(
		config.witness_total_bytes_per_tick,
		config.witness_global_bytes_per_tick,
		g_witnessActiveCount));
	bool volatileExhaustionRecorded = false;

	// Enter/Leave 独立排队并始终先于 volatile 项处理。结构队列只消费 Tick 开始时的快照，
	// 回调中新产生的结构事件留到下一 Tick，保持单 Tick 工作量有界。
	// Enter/Leave use a separate priority queue. Only the tick-start snapshot is consumed;
	// structural work created by callbacks remains for the next tick, keeping one tick bounded.
	const size_t structuralBatchSize = structuralDirtyQueue_.batchSize();
	for (size_t i = 0; i < structuralBatchSize; ++i)
	{
		if (!sendBudget.canSend(false))
		{
			g_witnessLoadMetrics.recordSendBudgetExhaustion();
			break;
		}

		WitnessDirtyQueue::Entry entry;
		if (!structuralDirtyQueue_.pop(entry))
			break;
		g_witnessLoadMetrics.recordDirtyDequeued(1, true);

		VIEW_ENTITIES_MAP::iterator iter = viewEntities_map_.find(entry.entityID);
		if (iter == viewEntities_map_.end() || iter->second->generation() != entry.generation)
		{
			g_witnessLoadMetrics.recordStaleDiscard();
			continue;
		}

		EntityRef* pEntityRef = iter->second;
		pEntityRef->structuralQueued(false);
		if (!isStructuralUpdate(pEntityRef))
		{
			g_witnessLoadMetrics.recordStateSkip();
			continue;
		}

		const size_t beforeBytes = static_cast<size_t>(pSendBundle->currMsgLength());
		const uint32 flagsBeforeUpdate = pEntityRef->flags();
		const bool isEnter = (flagsBeforeUpdate & ENTITYREF_FLAG_ENTER_CLIENT_PENDING) != 0;
		const bool sampleProcessing = isEnter ?
			g_witnessLoadMetrics.beginEnterProcessing() :
			g_witnessLoadMetrics.beginLeaveProcessing();
		const uint64 processingStarted = sampleProcessing ? timestamp() : 0;
		const bool retained = processEntityRefUpdate(pSendBundle, pEntityRef);
		releaseVolatileProducerIfDelivered(pEntityRef);
		if (sampleProcessing)
		{
			const uint64 durationNanos = static_cast<uint64>(
				static_cast<long double>(timestamp() - processingStarted) * 1000000000.0L /
				stampsPerSecondD());
			if (isEnter)
				g_witnessLoadMetrics.recordEnterProcessing(durationNanos);
			else
				g_witnessLoadMetrics.recordLeaveProcessing(durationNanos);
		}
		const size_t afterBytes = static_cast<size_t>(pSendBundle->currMsgLength());
		const uint64 encodedBytes = afterBytes > beforeBytes ? static_cast<uint64>(afterBytes - beforeBytes) : 0;
		if (isEnter)
			g_witnessLoadMetrics.recordEnter(encodedBytes);
		else
			g_witnessLoadMetrics.recordLeave(encodedBytes);

		sendBudget.recordBundleGrowth(beforeBytes, afterBytes);
		g_witnessLoadMetrics.recordStructuralProcessed();
		if (!volatileUpdatesEnabled_)
			g_witnessLoadMetrics.recordStructuralWhileSuppressed();
		g_witnessLoadMetrics.recordDirtyProcessed();
		if (!retained)
			removeViewEntityRef(pEntityRef);
	}

	const size_t queuedBatchSize = volatileDirtyQueue_.batchSize();
	const size_t batchSize = volatileSuppressed
		? KBE_MIN(queuedBatchSize, SUPPRESSED_VOLATILE_MAX_UPDATES_PER_TICK)
		: queuedBatchSize;
	for (size_t i = 0; i < batchSize; ++i)
	{
		// 总预算采用软上限：上一条完整消息达到上限后停止，绝不拆断协议消息。
		// The total budget is soft: stop after the previous complete message reaches it; never split protocol messages.
		if (!sendBudget.canSend(false))
		{
			g_witnessLoadMetrics.recordSendBudgetExhaustion();
			break;
		}

		WitnessDirtyQueue::Entry entry;
		if (!volatileDirtyQueue_.pop(entry))
			break;
		g_witnessLoadMetrics.recordDirtyDequeued(1, false);

		VIEW_ENTITIES_MAP::iterator iter = viewEntities_map_.find(entry.entityID);
		if (iter == viewEntities_map_.end() || iter->second->generation() != entry.generation)
		{
			g_witnessLoadMetrics.recordStaleDiscard();
			continue;
		}

		EntityRef* pEntityRef = iter->second;
		pEntityRef->volatileQueued(false);
		if (isStructuralUpdate(pEntityRef))
		{
			// 该项已被提升到结构队列。保留的旧 volatile 环形条目只需跳过一次，
			// 不再执行出队再入队的 O(queue) 放大路径。
			// This item was promoted to the structural queue. Its retained volatile ring entry
			// is skipped once instead of entering the dequeue/requeue amplification path.
			if (!pEntityRef->structuralQueued())
				queueEntityRefVolatile(pEntityRef, true);
			releaseVolatileProducerIfDelivered(pEntityRef);
			g_witnessLoadMetrics.recordPromotedVolatileSkip();
			continue;
		}
		if (!volatileBudget.canSend(false))
		{
			// 普通易变更新回队后在下 Tick 读取实体最新状态，不保留中间位置快照。
			// Deferred volatile entries read the entity's latest state next tick without retaining intermediate positions.
			queueEntityRefVolatile(pEntityRef, true);
			g_witnessLoadMetrics.recordVolatileBudgetDeferred();
			if (!volatileExhaustionRecorded)
			{
				g_witnessLoadMetrics.recordVolatileBudgetExhaustion();
				volatileExhaustionRecorded = true;
			}
			continue;
		}

		// 外层实体转发消息尚未完成时 packetsLength() 只反映分包边界，currMsgLength() 才是连续增长的真实编码字节数。
		// While the outer entity-forward message is open, packetsLength() reflects packet boundaries; currMsgLength() is the continuously growing encoded byte count.
		const size_t beforeBytes = static_cast<size_t>(pSendBundle->currMsgLength());
		const bool retained = processEntityRefUpdate(pSendBundle, pEntityRef);
		releaseVolatileProducerIfDelivered(pEntityRef);
		const size_t afterBytes = static_cast<size_t>(pSendBundle->currMsgLength());
		const uint64 encodedBytes = afterBytes > beforeBytes ? static_cast<uint64>(afterBytes - beforeBytes) : 0;
		g_witnessLoadMetrics.recordVolatileUpdate(encodedBytes);
		if (volatileSuppressed)
			g_witnessLoadMetrics.recordSuppressedVolatileRefresh();
		sendBudget.recordBundleGrowth(beforeBytes, afterBytes);
		volatileBudget.recordBundleGrowth(beforeBytes, afterBytes);
		g_witnessLoadMetrics.recordDirtyProcessed();
		if (!retained)
			removeViewEntityRef(pEntityRef);
	}

	g_witnessLoadMetrics.recordVolatileBytes(volatileBudget.bytesSent());
	g_witnessLoadMetrics.recordSendBytes(sendBudget.bytesSent());
	if (volatileQueueCompactionPending_ && volatileDirtyQueue_.size() == 0)
	{
		// One-time post-full-scan compaction avoids allocator churn during steady movement.
		// 全量扫描后仅收缩一次，避免稳态移动期间反复触发分配器抖动。
		volatileDirtyQueue_.trimEmpty(32);
		volatileQueueCompactionPending_ = false;
	}
}

//-------------------------------------------------------------------------------------
uint64 Witness::activeCount()
{
	return g_witnessActiveCount;
}

//-------------------------------------------------------------------------------------
uint64 Witness::dirtyQueuedCount()
{
	return g_witnessLoadMetrics.dirtyQueued();
}

//-------------------------------------------------------------------------------------
uint64 Witness::fullScanCount()
{
	return g_witnessLoadMetrics.fullScans();
}

//-------------------------------------------------------------------------------------
uint64 Witness::fullScanEntityCount()
{
	return g_witnessLoadMetrics.fullScanEntities();
}

//-------------------------------------------------------------------------------------
uint64 Witness::dirtyProcessedCount()
{
	return g_witnessLoadMetrics.dirtyProcessed();
}

//-------------------------------------------------------------------------------------
uint64 Witness::maxQueueDepth()
{
	return g_witnessLoadMetrics.maxQueueDepth();
}

//-------------------------------------------------------------------------------------
uint64 Witness::viewEntityCount()
{
	return g_witnessLoadMetrics.viewEntities();
}

//-------------------------------------------------------------------------------------
uint64 Witness::maxViewEntityCount()
{
	return g_witnessLoadMetrics.maxViewEntities();
}

//-------------------------------------------------------------------------------------
uint64 Witness::dirtyEnqueuedCount()
{
	return g_witnessLoadMetrics.dirtyEnqueued();
}

//-------------------------------------------------------------------------------------
uint64 Witness::dirtyRequeueCount()
{
	return g_witnessLoadMetrics.dirtyRequeues();
}

//-------------------------------------------------------------------------------------
uint64 Witness::staleDiscardCount()
{
	return g_witnessLoadMetrics.staleDiscards();
}

//-------------------------------------------------------------------------------------
uint64 Witness::stateSkipCount()
{
	return g_witnessLoadMetrics.stateSkips();
}

//-------------------------------------------------------------------------------------
uint64 Witness::volatileBytesSentCount()
{
	return g_witnessLoadMetrics.volatileBytesSent();
}

//-------------------------------------------------------------------------------------
uint64 Witness::volatileBudgetDeferredCount()
{
	return g_witnessLoadMetrics.volatileBudgetDeferred();
}

//-------------------------------------------------------------------------------------
uint64 Witness::volatileBudgetExhaustionCount()
{
	return g_witnessLoadMetrics.volatileBudgetExhaustions();
}

//-------------------------------------------------------------------------------------
uint64 Witness::sendBytesCount()
{
	return g_witnessLoadMetrics.sendBytes();
}

//-------------------------------------------------------------------------------------
uint64 Witness::sendBudgetExhaustionCount()
{
	return g_witnessLoadMetrics.sendBudgetExhaustions();
}

//-------------------------------------------------------------------------------------
uint64 Witness::structuralProcessedCount()
{
	return g_witnessLoadMetrics.structuralProcessed();
}

//-------------------------------------------------------------------------------------
uint64 Witness::structuralQueuedCount() { return g_witnessLoadMetrics.structuralQueued(); }
uint64 Witness::volatileQueuedCount() { return g_witnessLoadMetrics.volatileQueued(); }
uint64 Witness::structuralEnqueuedCount() { return g_witnessLoadMetrics.structuralEnqueued(); }
uint64 Witness::volatileEnqueuedCount() { return g_witnessLoadMetrics.volatileEnqueued(); }
uint64 Witness::queueDeduplicatedCount() { return g_witnessLoadMetrics.queueDeduplicated(); }
uint64 Witness::producerCoalescedCount() { return g_witnessLoadMetrics.producerCoalesced(); }
void Witness::recordProducerCoalesced() { g_witnessLoadMetrics.recordProducerCoalesced(); }
uint64 Witness::structuralPromotionCount() { return g_witnessLoadMetrics.structuralPromotions(); }
uint64 Witness::promotedVolatileSkipCount() { return g_witnessLoadMetrics.promotedVolatileSkips(); }
uint64 Witness::cancelledPendingLeaveCount() { return g_witnessLoadMetrics.cancelledPendingLeaves(); }

//-------------------------------------------------------------------------------------
void Witness::beginUpdateTick()
{
	g_witnessUpdateScheduler.beginTick(
		g_witnessActiveCount, g_kbeSrvConfig.getCellApp().witness_global_updates_per_tick,
		g_witnessPendingCount);
}

uint64 Witness::globalPendingCount() { return g_witnessPendingCount; }
uint64 Witness::globalPendingSnapshot() { return g_witnessUpdateScheduler.pendingSnapshot(); }
uint64 Witness::globalPendingAdmittedCount() { return g_witnessLoadMetrics.pendingAdmitted(); }
uint64 Witness::globalPendingDeferredCount() { return g_witnessLoadMetrics.pendingDeferred(); }
uint64 Witness::globalPendingArrivalCount() { return g_witnessLoadMetrics.pendingArrivals(); }

//-------------------------------------------------------------------------------------
uint64 Witness::globalAdmittedCount() { return g_witnessLoadMetrics.globalAdmitted(); }
uint64 Witness::globalDeferredCount() { return g_witnessLoadMetrics.globalDeferred(); }
uint64 Witness::globalUpdateLimit() { return g_kbeSrvConfig.getCellApp().witness_global_updates_per_tick; }
uint64 Witness::enterUpdateCount() { return g_witnessLoadMetrics.enterUpdates(); }
uint64 Witness::enterBytesCount() { return g_witnessLoadMetrics.enterBytes(); }
uint64 Witness::leaveUpdateCount() { return g_witnessLoadMetrics.leaveUpdates(); }
uint64 Witness::leaveBytesCount() { return g_witnessLoadMetrics.leaveBytes(); }
uint64 Witness::enterProcessingSampleRate() { return g_witnessLoadMetrics.enterProcessing().sampleRate(); }
uint64 Witness::enterProcessingSamples() { return g_witnessLoadMetrics.enterProcessing().sampledCalls(); }
uint64 Witness::enterProcessingTotalNanos() { return g_witnessLoadMetrics.enterProcessing().sampledTotalNanos(); }
uint64 Witness::enterProcessingAverageNanos() { return g_witnessLoadMetrics.enterProcessing().sampledAverageNanos(); }
uint64 Witness::enterProcessingMaxNanos() { return g_witnessLoadMetrics.enterProcessing().sampledMaxNanos(); }
uint64 Witness::enterProcessingSlowSamplesOver1ms() { return g_witnessLoadMetrics.enterProcessing().slowSamplesOver1ms(); }
uint64 Witness::leaveProcessingSampleRate() { return g_witnessLoadMetrics.leaveProcessing().sampleRate(); }
uint64 Witness::leaveProcessingSamples() { return g_witnessLoadMetrics.leaveProcessing().sampledCalls(); }
uint64 Witness::leaveProcessingTotalNanos() { return g_witnessLoadMetrics.leaveProcessing().sampledTotalNanos(); }
uint64 Witness::leaveProcessingAverageNanos() { return g_witnessLoadMetrics.leaveProcessing().sampledAverageNanos(); }
uint64 Witness::leaveProcessingMaxNanos() { return g_witnessLoadMetrics.leaveProcessing().sampledMaxNanos(); }
uint64 Witness::leaveProcessingSlowSamplesOver1ms() { return g_witnessLoadMetrics.leaveProcessing().slowSamplesOver1ms(); }
uint64 Witness::volatileUpdateCount() { return g_witnessLoadMetrics.volatileUpdates(); }
uint64 Witness::volatileUpdateBytesCount() { return g_witnessLoadMetrics.volatileUpdateBytes(); }
uint64 Witness::lodNearUpdateCount() { return g_witnessLoadMetrics.lodNearUpdates(); }
uint64 Witness::lodMediumUpdateCount() { return g_witnessLoadMetrics.lodMediumUpdates(); }
uint64 Witness::lodFarUpdateCount() { return g_witnessLoadMetrics.lodFarUpdates(); }
uint64 Witness::lodDeferredRelationCount() { return g_witnessLoadMetrics.lodDeferredRelations(); }
uint64 Witness::lodDistanceFilteredFieldCount() { return g_witnessLoadMetrics.lodDistanceFilteredFields(); }

//-------------------------------------------------------------------------------------
uint64 Witness::activeSuppressedCount()
{
	return g_witnessLoadMetrics.activeSuppressed();
}

//-------------------------------------------------------------------------------------
uint64 Witness::suppressionTransitionCount()
{
	return g_witnessLoadMetrics.suppressionTransitions();
}

//-------------------------------------------------------------------------------------
uint64 Witness::resumeTransitionCount()
{
	return g_witnessLoadMetrics.resumeTransitions();
}

//-------------------------------------------------------------------------------------
uint64 Witness::suppressedUpdateSkipCount()
{
	return g_witnessLoadMetrics.suppressedUpdateSkips();
}

//-------------------------------------------------------------------------------------
uint64 Witness::suppressedVolatileRefreshCount()
{
	return g_witnessLoadMetrics.suppressedVolatileRefreshes();
}

//-------------------------------------------------------------------------------------
uint64 Witness::structuralWhileSuppressedCount()
{
	return g_witnessLoadMetrics.structuralWhileSuppressed();
}

//-------------------------------------------------------------------------------------
uint64 Witness::producerBackpressureDeferredCount()
{
	return g_witnessLoadMetrics.producerBackpressureDeferred();
}

//-------------------------------------------------------------------------------------
uint64 Witness::immediateBundleCount() { return g_witnessLoadMetrics.immediateBundles(); }
uint64 Witness::immediateBytesCount() { return g_witnessLoadMetrics.immediateBytes(); }
uint64 Witness::immediateBackpressuredBundleCount() { return g_witnessLoadMetrics.immediateBackpressuredBundles(); }
uint64 Witness::immediatePropertyBundleCount() { return g_witnessLoadMetrics.immediateKindBundles(WitnessLoadMetrics::IMMEDIATE_PROPERTY); }
uint64 Witness::immediatePropertyBytesCount() { return g_witnessLoadMetrics.immediateKindBytes(WitnessLoadMetrics::IMMEDIATE_PROPERTY); }
uint64 Witness::immediateRpcBundleCount() { return g_witnessLoadMetrics.immediateKindBundles(WitnessLoadMetrics::IMMEDIATE_RPC); }
uint64 Witness::immediateRpcBytesCount() { return g_witnessLoadMetrics.immediateKindBytes(WitnessLoadMetrics::IMMEDIATE_RPC); }
uint64 Witness::immediatePositionBundleCount() { return g_witnessLoadMetrics.immediateKindBundles(WitnessLoadMetrics::IMMEDIATE_POSITION); }
uint64 Witness::immediatePositionBytesCount() { return g_witnessLoadMetrics.immediateKindBytes(WitnessLoadMetrics::IMMEDIATE_POSITION); }
uint64 Witness::immediateSpaceDataBundleCount() { return g_witnessLoadMetrics.immediateKindBundles(WitnessLoadMetrics::IMMEDIATE_SPACE_DATA); }
uint64 Witness::immediateSpaceDataBytesCount() { return g_witnessLoadMetrics.immediateKindBytes(WitnessLoadMetrics::IMMEDIATE_SPACE_DATA); }
uint64 Witness::immediateOtherBundleCount() { return g_witnessLoadMetrics.immediateKindBundles(WitnessLoadMetrics::IMMEDIATE_OTHER); }
uint64 Witness::immediateOtherBytesCount() { return g_witnessLoadMetrics.immediateKindBytes(WitnessLoadMetrics::IMMEDIATE_OTHER); }

//-------------------------------------------------------------------------------------
uint64 Witness::bundlesSentCount()
{
	return g_witnessLoadMetrics.bundlesSent();
}

//-------------------------------------------------------------------------------------
uint64 Witness::maxBundleBytes()
{
	return g_witnessLoadMetrics.maxBundleBytes();
}

//-------------------------------------------------------------------------------------
bool Witness::update()
{
	SCOPED_PROFILE(CLIENT_UPDATE_PROFILE);

	// BaseApp 收到源端的释放确认后，才通知目标完成交接。确认与源端已排队的
	// Enter/Leave 共用一条 TCP 连接，目标提前发送会让源端的 Leave 删掉刚进入的实体。
	if (!pEntity_ || !pEntity_->clientEntityCall() || pEntity_->isCellHandoffTarget())
		return true;

	// schedulerPending_ already includes a non-empty full scan. An empty Witness may keep
	// fullScanRequired_ set for future AOI entries, but must not consume a pending slot.
	// schedulerPending_ 已包含非空全量扫描；空视野保留 fullScanRequired_ 仅供后续 AOI 进入使用，
	// 不能因此占用 pending 准入槽位。
	const bool hasPendingWork = schedulerPending_;
	const bool globallyAdmitted = g_witnessUpdateScheduler.admit(hasPendingWork);
	g_witnessLoadMetrics.recordGlobalAdmission(globallyAdmitted);
	if (hasPendingWork)
		g_witnessLoadMetrics.recordPendingAdmission(globallyAdmitted);
	if (!globallyAdmitted)
		return true;

	Network::Channel* pChannel = pEntity_->clientEntityCall()->getChannel();
	if(!pChannel)
		return true;

	// CellApp 到 BaseApp 的共享 completion TCP 链路一旦达到高水位，就把可靠结构消息
	// 留在按 Witness 去重的业务队列中，易变位姿也只保留最新状态。这样不会把同一拥塞
	// 复制成数万个 Channel Bundle，也不会丢弃 Enter/Leave、属性、RPC 或迁移消息。
	// Once the shared CellApp-to-BaseApp completion TCP link reaches its high watermark, reliable
	// structural work stays in the per-Witness deduplicated queue while volatile poses retain only
	// their latest state. This avoids cloning congestion into Channel bundles without dropping semantics.
	if (pChannel->completionSendBackpressured())
	{
		g_witnessLoadMetrics.recordProducerBackpressureDeferred();
		return true;
	}

	Py_INCREF(pEntity_);

	static bool notificationScriptBegin = PyObject_HasAttrString(pEntity_, "onUpdateBegin") > 0;
	if (notificationScriptBegin)
	{
		PyObject* pyResult = PyObject_CallMethod(pEntity_,
			const_cast<char*>("onUpdateBegin"),
			const_cast<char*>(""));

		if (pyResult != NULL)
		{
			AsyncioHelper::submitCoroutine(pyResult);
			Py_DECREF(pyResult);
		}
		else
		{
			SCRIPT_ERROR_CHECK();
		}
	}

	if (viewEntities_map_.size() > 0 || pEntity_->isControlledNotSelfClient())
	{
		if (fullScanRequired_)
			prepareFullScanQueue();

		Network::Bundle* pSendBundle = pChannel->createSendBundle();
		
		// 得到当前pSendBundle中是否有数据，如果有数据表示该bundle是重用的缓存的数据包
		bool isBufferedSendBundleMessageLength = pSendBundle->packets().size() > 0 ? true : 
			(pSendBundle->pCurrPacket() && pSendBundle->pCurrPacket()->length() > 0);
		
		NETWORK_ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pEntity_->id(), (*pSendBundle));
		if (volatileUpdatesEnabled_)
			addBaseDataToStream(pSendBundle);

		processDetailLevelScan(pSendBundle);
		processVolatileDirtyQueue(pSendBundle);
		refreshSchedulerPending();

		size_t pSendBundleMessageLength = pSendBundle->currMsgLength();
		if (pSendBundleMessageLength > 8/*NETWORK_ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN产生的基础包大小*/)
		{
			// 超过单包大小会由网络层正常分包；热路径只累计 Watcher 指标，避免日志 IO 放大拥塞。
			// The network layer fragments oversized bundles normally; retain metrics without hot-path log amplification.
			g_witnessLoadMetrics.recordBundle(pSendBundleMessageLength);
			AUTO_SCOPED_PROFILE("sendToClient");
			pChannel->send(pSendBundle);
		}
		else
		{
			// 如果bundle是channel缓存的包
			// 取出来重复利用的如果想丢弃本次消息发送
			// 此时应该将NETWORK_ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN从其中抹除掉
			if(isBufferedSendBundleMessageLength)
			{
				KBE_ASSERT(pSendBundleMessageLength == 8);
				pSendBundle->revokeMessage(8);
				pChannel->pushBundle(pSendBundle);
			}
			else
			{
				Network::Bundle::reclaimPoolObject(pSendBundle);
			}
		}
	}

	static bool notificationScriptEnd = PyObject_HasAttrString(pEntity_, "onUpdateEnd") > 0;
	if (notificationScriptEnd)
	{
		PyObject* pyResult = PyObject_CallMethod(pEntity_,
			const_cast<char*>("onUpdateEnd"),
			const_cast<char*>(""));

		if (pyResult != NULL)
		{
			AsyncioHelper::submitCoroutine(pyResult);
			Py_DECREF(pyResult);
		}
		else
		{
			SCRIPT_ERROR_CHECK();
		}
	}

	Py_DECREF(pEntity_);
	return true;
}

//-------------------------------------------------------------------------------------
void Witness::addBaseDataToStream(Network::Bundle* pSendBundle)
{
	if (pEntity_->isControlledNotSelfClient())
	{
		const Direction3D& bdir = baseDir();
		Vector3 changeDir = bdir.dir - lastBaseDir_.dir;

		if (KBEVec3LengthSq(&changeDir) > 0.0004f * 0.0004f)
		{
			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pSendBundle, ClientInterface::onUpdateBaseDir, onUpdateBaseDir);
			(*pSendBundle) << bdir.yaw() << bdir.pitch() << bdir.roll();
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pSendBundle, ClientInterface::onUpdateBaseDir, onUpdateBaseDir);
			lastBaseDir_ = bdir;
		}
	}

	const Position3D& bpos = basePos();
	Vector3 movement = bpos - lastBasePos_;

	if(KBEVec3LengthSq(&movement) < 0.0004f * 0.0004f)
		return;

	if (fabs(lastBasePos_.y - bpos.y) > 0.0004f)
	{
		ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pSendBundle, ClientInterface::onUpdateBasePos, basePos);
		pSendBundle->appendPackAnyXYZ(bpos.x, bpos.y, bpos.z, 0.f);
		ENTITY_MESSAGE_FORWARD_CLIENT_END(pSendBundle, ClientInterface::onUpdateBasePos, basePos);
	}
	else
	{
		ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pSendBundle, ClientInterface::onUpdateBasePosXZ, basePos);
		pSendBundle->appendPackAnyXZ(bpos.x, bpos.z, 0.f);
		ENTITY_MESSAGE_FORWARD_CLIENT_END(pSendBundle, ClientInterface::onUpdateBasePosXZ, basePos);
	}

	lastBasePos_ = bpos;
}

//-------------------------------------------------------------------------------------
void Witness::addUpdateToStream(Network::Bundle* pForwardBundle, uint32 flags, EntityRef* pEntityRef)
{
	Entity* otherEntity = pEntityRef->pEntity();

	static uint16 type = g_kbeSrvConfig.getCellApp().entity_posdir_updates_type;
	static uint16 threshold = g_kbeSrvConfig.getCellApp().entity_posdir_updates_smart_threshold;
	
	bool isOptimized = true;
	if ((type == 2 && clientViewSize_ <= threshold) || type == 0)
	{
		isOptimized = false;
	} 
	
	if (isOptimized)
	{
		switch (flags)
		{
		case UPDATE_FLAG_NULL:
		{
			// (*pForwardBundle).newMessage(ClientInterface::onUpdateData);
		}
		break;
		case UPDATE_FLAG_XZ:
		{
			Position3D relativePos = otherEntity->position() - this->pEntity()->position();

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pForwardBundle, ClientInterface::onUpdateData_xz_optimized, update);
			_addViewEntityIDToBundle(pForwardBundle, pEntityRef);
			pForwardBundle->appendPackXZ(relativePos.x, relativePos.z);
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pForwardBundle, ClientInterface::onUpdateData_xz_optimized, update);
		}
		break;
		case UPDATE_FLAG_XYZ:
		{
			Position3D relativePos = otherEntity->position() - this->pEntity()->position();

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pForwardBundle, ClientInterface::onUpdateData_xyz_optimized, update);
			_addViewEntityIDToBundle(pForwardBundle, pEntityRef);
			pForwardBundle->appendPackXZ(relativePos.x, relativePos.z);
			pForwardBundle->appendPackY(relativePos.y);
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pForwardBundle, ClientInterface::onUpdateData_xyz_optimized, update);
		}
		break;
		case UPDATE_FLAG_YAW:
		{
			const Direction3D& dir = otherEntity->direction();

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pForwardBundle, ClientInterface::onUpdateData_y_optimized, update);
			_addViewEntityIDToBundle(pForwardBundle, pEntityRef);
			(*pForwardBundle) << angle2int8(dir.yaw());
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pForwardBundle, ClientInterface::onUpdateData_y_optimized, update);
		}
		break;
		case UPDATE_FLAG_ROLL:
		{
			const Direction3D& dir = otherEntity->direction();

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pForwardBundle, ClientInterface::onUpdateData_r_optimized, update);
			_addViewEntityIDToBundle(pForwardBundle, pEntityRef);
			(*pForwardBundle) << angle2int8(dir.roll());
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pForwardBundle, ClientInterface::onUpdateData_r_optimized, update);
		}
		break;
		case UPDATE_FLAG_PITCH:
		{
			const Direction3D& dir = otherEntity->direction();

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pForwardBundle, ClientInterface::onUpdateData_p_optimized, update);
			_addViewEntityIDToBundle(pForwardBundle, pEntityRef);
			(*pForwardBundle) << angle2int8(dir.pitch());
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pForwardBundle, ClientInterface::onUpdateData_p_optimized, update);
		}
		break;
		case UPDATE_FLAG_YAW_PITCH_ROLL:
		{
			const Direction3D& dir = otherEntity->direction();

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pForwardBundle, ClientInterface::onUpdateData_ypr_optimized, update);
			_addViewEntityIDToBundle(pForwardBundle, pEntityRef);
			(*pForwardBundle) << angle2int8(dir.yaw());
			(*pForwardBundle) << angle2int8(dir.pitch());
			(*pForwardBundle) << angle2int8(dir.roll());
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pForwardBundle, ClientInterface::onUpdateData_ypr_optimized, update);
		}
		break;
		case UPDATE_FLAG_YAW_PITCH:
		{
			const Direction3D& dir = otherEntity->direction();

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pForwardBundle, ClientInterface::onUpdateData_yp_optimized, update);
			_addViewEntityIDToBundle(pForwardBundle, pEntityRef);
			(*pForwardBundle) << angle2int8(dir.yaw());
			(*pForwardBundle) << angle2int8(dir.pitch());
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pForwardBundle, ClientInterface::onUpdateData_yp_optimized, update);
		}
		break;
		case UPDATE_FLAG_YAW_ROLL:
		{
			const Direction3D& dir = otherEntity->direction();

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pForwardBundle, ClientInterface::onUpdateData_yr_optimized, update);
			_addViewEntityIDToBundle(pForwardBundle, pEntityRef);
			(*pForwardBundle) << angle2int8(dir.yaw());
			(*pForwardBundle) << angle2int8(dir.roll());
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pForwardBundle, ClientInterface::onUpdateData_yr_optimized, update);
		}
		break;
		case UPDATE_FLAG_PITCH_ROLL:
		{
			const Direction3D& dir = otherEntity->direction();

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pForwardBundle, ClientInterface::onUpdateData_pr_optimized, update);
			_addViewEntityIDToBundle(pForwardBundle, pEntityRef);
			(*pForwardBundle) << angle2int8(dir.pitch());
			(*pForwardBundle) << angle2int8(dir.roll());
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pForwardBundle, ClientInterface::onUpdateData_pr_optimized, update);
		}
		break;
		case (UPDATE_FLAG_XZ | UPDATE_FLAG_YAW):
		{
			Position3D relativePos = otherEntity->position() - this->pEntity()->position();
			const Direction3D& dir = otherEntity->direction();

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pForwardBundle, ClientInterface::onUpdateData_xz_y_optimized, update);
			_addViewEntityIDToBundle(pForwardBundle, pEntityRef);
			pForwardBundle->appendPackXZ(relativePos.x, relativePos.z);
			(*pForwardBundle) << angle2int8(dir.yaw());
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pForwardBundle, ClientInterface::onUpdateData_xz_y_optimized, update);
		}
		break;
		case (UPDATE_FLAG_XZ | UPDATE_FLAG_PITCH):
		{
			Position3D relativePos = otherEntity->position() - this->pEntity()->position();
			const Direction3D& dir = otherEntity->direction();

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pForwardBundle, ClientInterface::onUpdateData_xz_p_optimized, update);
			_addViewEntityIDToBundle(pForwardBundle, pEntityRef);
			pForwardBundle->appendPackXZ(relativePos.x, relativePos.z);
			(*pForwardBundle) << angle2int8(dir.pitch());
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pForwardBundle, ClientInterface::onUpdateData_xz_p_optimized, update);
		}
		break;
		case (UPDATE_FLAG_XZ | UPDATE_FLAG_ROLL):
		{
			Position3D relativePos = otherEntity->position() - this->pEntity()->position();
			const Direction3D& dir = otherEntity->direction();

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pForwardBundle, ClientInterface::onUpdateData_xz_r_optimized, update);
			_addViewEntityIDToBundle(pForwardBundle, pEntityRef);
			pForwardBundle->appendPackXZ(relativePos.x, relativePos.z);
			(*pForwardBundle) << angle2int8(dir.roll());
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pForwardBundle, ClientInterface::onUpdateData_xz_r_optimized, update);
		}
		break;
		case (UPDATE_FLAG_XZ | UPDATE_FLAG_YAW_ROLL):
		{
			Position3D relativePos = otherEntity->position() - this->pEntity()->position();
			const Direction3D& dir = otherEntity->direction();

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pForwardBundle, ClientInterface::onUpdateData_xz_yr_optimized, update);
			_addViewEntityIDToBundle(pForwardBundle, pEntityRef);
			pForwardBundle->appendPackXZ(relativePos.x, relativePos.z);
			(*pForwardBundle) << angle2int8(dir.yaw());
			(*pForwardBundle) << angle2int8(dir.roll());
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pForwardBundle, ClientInterface::onUpdateData_xz_yr_optimized, update);
		}
		break;
		case (UPDATE_FLAG_XZ | UPDATE_FLAG_YAW_PITCH):
		{
			Position3D relativePos = otherEntity->position() - this->pEntity()->position();
			const Direction3D& dir = otherEntity->direction();

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pForwardBundle, ClientInterface::onUpdateData_xz_yp_optimized, update);
			_addViewEntityIDToBundle(pForwardBundle, pEntityRef);
			pForwardBundle->appendPackXZ(relativePos.x, relativePos.z);
			(*pForwardBundle) << angle2int8(dir.yaw());
			(*pForwardBundle) << angle2int8(dir.pitch());
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pForwardBundle, ClientInterface::onUpdateData_xz_yp_optimized, update);
		}
		break;
		case (UPDATE_FLAG_XZ | UPDATE_FLAG_PITCH_ROLL):
		{
			Position3D relativePos = otherEntity->position() - this->pEntity()->position();
			const Direction3D& dir = otherEntity->direction();

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pForwardBundle, ClientInterface::onUpdateData_xz_pr_optimized, update);
			_addViewEntityIDToBundle(pForwardBundle, pEntityRef);
			pForwardBundle->appendPackXZ(relativePos.x, relativePos.z);
			(*pForwardBundle) << angle2int8(dir.pitch());
			(*pForwardBundle) << angle2int8(dir.roll());
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pForwardBundle, ClientInterface::onUpdateData_xz_pr_optimized, update);
		}
		break;
		case (UPDATE_FLAG_XZ | UPDATE_FLAG_YAW_PITCH_ROLL):
		{
			Position3D relativePos = otherEntity->position() - this->pEntity()->position();
			const Direction3D& dir = otherEntity->direction();

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pForwardBundle, ClientInterface::onUpdateData_xz_ypr_optimized, update);
			_addViewEntityIDToBundle(pForwardBundle, pEntityRef);
			pForwardBundle->appendPackXZ(relativePos.x, relativePos.z);
			(*pForwardBundle) << angle2int8(dir.yaw());
			(*pForwardBundle) << angle2int8(dir.pitch());
			(*pForwardBundle) << angle2int8(dir.roll());
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pForwardBundle, ClientInterface::onUpdateData_xz_ypr_optimized, update);
		}
		break;
		case (UPDATE_FLAG_XYZ | UPDATE_FLAG_YAW):
		{
			Position3D relativePos = otherEntity->position() - this->pEntity()->position();
			const Direction3D& dir = otherEntity->direction();

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pForwardBundle, ClientInterface::onUpdateData_xyz_y_optimized, update);
			_addViewEntityIDToBundle(pForwardBundle, pEntityRef);
			pForwardBundle->appendPackXZ(relativePos.x, relativePos.z);
			pForwardBundle->appendPackY(relativePos.y);
			(*pForwardBundle) << angle2int8(dir.yaw());
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pForwardBundle, ClientInterface::onUpdateData_xyz_y_optimized, update);
		}
		break;
		case (UPDATE_FLAG_XYZ | UPDATE_FLAG_PITCH):
		{
			Position3D relativePos = otherEntity->position() - this->pEntity()->position();
			const Direction3D& dir = otherEntity->direction();

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pForwardBundle, ClientInterface::onUpdateData_xyz_p_optimized, update);
			_addViewEntityIDToBundle(pForwardBundle, pEntityRef);
			pForwardBundle->appendPackXZ(relativePos.x, relativePos.z);
			pForwardBundle->appendPackY(relativePos.y);
			(*pForwardBundle) << angle2int8(dir.pitch());
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pForwardBundle, ClientInterface::onUpdateData_xyz_p_optimized, update);
		}
		break;
		case (UPDATE_FLAG_XYZ | UPDATE_FLAG_ROLL):
		{
			Position3D relativePos = otherEntity->position() - this->pEntity()->position();
			const Direction3D& dir = otherEntity->direction();

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pForwardBundle, ClientInterface::onUpdateData_xyz_r_optimized, update);
			_addViewEntityIDToBundle(pForwardBundle, pEntityRef);
			pForwardBundle->appendPackXZ(relativePos.x, relativePos.z);
			pForwardBundle->appendPackY(relativePos.y);
			(*pForwardBundle) << angle2int8(dir.roll());
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pForwardBundle, ClientInterface::onUpdateData_xyz_r_optimized, update);
		}
		break;
		case (UPDATE_FLAG_XYZ | UPDATE_FLAG_YAW_ROLL):
		{
			Position3D relativePos = otherEntity->position() - this->pEntity()->position();
			const Direction3D& dir = otherEntity->direction();

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pForwardBundle, ClientInterface::onUpdateData_xyz_yr_optimized, update);
			_addViewEntityIDToBundle(pForwardBundle, pEntityRef);
			pForwardBundle->appendPackXZ(relativePos.x, relativePos.z);
			pForwardBundle->appendPackY(relativePos.y);
			(*pForwardBundle) << angle2int8(dir.yaw());
			(*pForwardBundle) << angle2int8(dir.roll());
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pForwardBundle, ClientInterface::onUpdateData_xyz_yr_optimized, update);
		}
		break;
		case (UPDATE_FLAG_XYZ | UPDATE_FLAG_YAW_PITCH):
		{
			Position3D relativePos = otherEntity->position() - this->pEntity()->position();
			const Direction3D& dir = otherEntity->direction();

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pForwardBundle, ClientInterface::onUpdateData_xyz_yp_optimized, update);
			_addViewEntityIDToBundle(pForwardBundle, pEntityRef);
			pForwardBundle->appendPackXZ(relativePos.x, relativePos.z);
			pForwardBundle->appendPackY(relativePos.y);
			(*pForwardBundle) << angle2int8(dir.yaw());
			(*pForwardBundle) << angle2int8(dir.pitch());
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pForwardBundle, ClientInterface::onUpdateData_xyz_yp_optimized, update);
		}
		break;
		case (UPDATE_FLAG_XYZ | UPDATE_FLAG_PITCH_ROLL):
		{
			Position3D relativePos = otherEntity->position() - this->pEntity()->position();
			const Direction3D& dir = otherEntity->direction();

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pForwardBundle, ClientInterface::onUpdateData_xyz_pr_optimized, update);
			_addViewEntityIDToBundle(pForwardBundle, pEntityRef);
			pForwardBundle->appendPackXZ(relativePos.x, relativePos.z);
			pForwardBundle->appendPackY(relativePos.y);
			(*pForwardBundle) << angle2int8(dir.pitch());
			(*pForwardBundle) << angle2int8(dir.roll());
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pForwardBundle, ClientInterface::onUpdateData_xyz_pr_optimized, update);
		}
		break;
		case (UPDATE_FLAG_XYZ | UPDATE_FLAG_YAW_PITCH_ROLL):
		{
			Position3D relativePos = otherEntity->position() - this->pEntity()->position();
			const Direction3D& dir = otherEntity->direction();

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pForwardBundle, ClientInterface::onUpdateData_xyz_ypr_optimized, update);
			_addViewEntityIDToBundle(pForwardBundle, pEntityRef);
			pForwardBundle->appendPackXZ(relativePos.x, relativePos.z);
			pForwardBundle->appendPackY(relativePos.y);
			(*pForwardBundle) << angle2int8(dir.yaw());
			(*pForwardBundle) << angle2int8(dir.pitch());
			(*pForwardBundle) << angle2int8(dir.roll());
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pForwardBundle, ClientInterface::onUpdateData_xyz_ypr_optimized, update);
		}
		break;
		default:
			KBE_ASSERT(false);
			break;
		};
	}
	else
	{
		switch (flags)
		{
		case UPDATE_FLAG_NULL:
		{
			// (*pForwardBundle).newMessage(ClientInterface::onUpdateData);
		}
		break;
		case UPDATE_FLAG_XZ:
		{
			const Position3D& pos = otherEntity->position();

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pForwardBundle, ClientInterface::onUpdateData_xz, update);
			_addViewEntityIDToBundle(pForwardBundle, pEntityRef);
			(*pForwardBundle) << pos.x;
			(*pForwardBundle) << pos.z;
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pForwardBundle, ClientInterface::onUpdateData_xz, update);
		}
		break;
		case UPDATE_FLAG_XYZ:
		{
			const Position3D& pos = otherEntity->position();

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pForwardBundle, ClientInterface::onUpdateData_xyz, update);
			_addViewEntityIDToBundle(pForwardBundle, pEntityRef);
			(*pForwardBundle) << pos.x;
			(*pForwardBundle) << pos.y;
			(*pForwardBundle) << pos.z;
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pForwardBundle, ClientInterface::onUpdateData_xyz, update);
		}
		break;
		case UPDATE_FLAG_YAW:
		{
			const Direction3D& dir = otherEntity->direction();

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pForwardBundle, ClientInterface::onUpdateData_y, update);
			_addViewEntityIDToBundle(pForwardBundle, pEntityRef);
			(*pForwardBundle) << dir.yaw();
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pForwardBundle, ClientInterface::onUpdateData_y, update);
		}
		break;
		case UPDATE_FLAG_ROLL:
		{
			const Direction3D& dir = otherEntity->direction();

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pForwardBundle, ClientInterface::onUpdateData_r, update);
			_addViewEntityIDToBundle(pForwardBundle, pEntityRef);
			(*pForwardBundle) << dir.roll();
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pForwardBundle, ClientInterface::onUpdateData_r, update);
		}
		break;
		case UPDATE_FLAG_PITCH:
		{
			const Direction3D& dir = otherEntity->direction();

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pForwardBundle, ClientInterface::onUpdateData_p, update);
			_addViewEntityIDToBundle(pForwardBundle, pEntityRef);
			(*pForwardBundle) << dir.pitch();
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pForwardBundle, ClientInterface::onUpdateData_p, update);
		}
		break;
		case UPDATE_FLAG_YAW_PITCH_ROLL:
		{
			const Direction3D& dir = otherEntity->direction();

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pForwardBundle, ClientInterface::onUpdateData_ypr, update);
			_addViewEntityIDToBundle(pForwardBundle, pEntityRef);
			(*pForwardBundle) << dir.yaw();
			(*pForwardBundle) << dir.pitch();
			(*pForwardBundle) << dir.roll();
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pForwardBundle, ClientInterface::onUpdateData_ypr, update);
		}
		break;
		case UPDATE_FLAG_YAW_PITCH:
		{
			const Direction3D& dir = otherEntity->direction();

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pForwardBundle, ClientInterface::onUpdateData_yp, update);
			_addViewEntityIDToBundle(pForwardBundle, pEntityRef);
			(*pForwardBundle) << dir.yaw();
			(*pForwardBundle) << dir.pitch();
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pForwardBundle, ClientInterface::onUpdateData_yp, update);
		}
		break;
		case UPDATE_FLAG_YAW_ROLL:
		{
			const Direction3D& dir = otherEntity->direction();

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pForwardBundle, ClientInterface::onUpdateData_yr, update);
			_addViewEntityIDToBundle(pForwardBundle, pEntityRef);
			(*pForwardBundle) << dir.yaw();
			(*pForwardBundle) << dir.roll();
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pForwardBundle, ClientInterface::onUpdateData_yr, update);
		}
		break;
		case UPDATE_FLAG_PITCH_ROLL:
		{
			const Direction3D& dir = otherEntity->direction();

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pForwardBundle, ClientInterface::onUpdateData_pr, update);
			_addViewEntityIDToBundle(pForwardBundle, pEntityRef);
			(*pForwardBundle) << dir.pitch();
			(*pForwardBundle) << dir.roll();
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pForwardBundle, ClientInterface::onUpdateData_pr, update);
		}
		break;
		case (UPDATE_FLAG_XZ | UPDATE_FLAG_YAW):
		{
			const Position3D& pos = otherEntity->position();
			const Direction3D& dir = otherEntity->direction();

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pForwardBundle, ClientInterface::onUpdateData_xz_y, update);
			_addViewEntityIDToBundle(pForwardBundle, pEntityRef);
			(*pForwardBundle) << pos.x;
			(*pForwardBundle) << pos.z;
			(*pForwardBundle) << dir.yaw();
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pForwardBundle, ClientInterface::onUpdateData_xz_y, update);
		}
		break;
		case (UPDATE_FLAG_XZ | UPDATE_FLAG_PITCH):
		{
			const Position3D& pos = otherEntity->position();
			const Direction3D& dir = otherEntity->direction();

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pForwardBundle, ClientInterface::onUpdateData_xz_p, update);
			_addViewEntityIDToBundle(pForwardBundle, pEntityRef);
			(*pForwardBundle) << pos.x;
			(*pForwardBundle) << pos.z;
			(*pForwardBundle) << dir.pitch();
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pForwardBundle, ClientInterface::onUpdateData_xz_p, update);
		}
		break;
		case (UPDATE_FLAG_XZ | UPDATE_FLAG_ROLL):
		{
			const Position3D& pos = otherEntity->position();
			const Direction3D& dir = otherEntity->direction();

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pForwardBundle, ClientInterface::onUpdateData_xz_r, update);
			_addViewEntityIDToBundle(pForwardBundle, pEntityRef);
			(*pForwardBundle) << pos.x;
			(*pForwardBundle) << pos.z;
			(*pForwardBundle) << dir.roll();
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pForwardBundle, ClientInterface::onUpdateData_xz_r, update);
		}
		break;
		case (UPDATE_FLAG_XZ | UPDATE_FLAG_YAW_ROLL):
		{
			const Position3D& pos = otherEntity->position();
			const Direction3D& dir = otherEntity->direction();

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pForwardBundle, ClientInterface::onUpdateData_xz_yr, update);
			_addViewEntityIDToBundle(pForwardBundle, pEntityRef);
			(*pForwardBundle) << pos.x;
			(*pForwardBundle) << pos.z;
			(*pForwardBundle) << dir.yaw();
			(*pForwardBundle) << dir.roll();
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pForwardBundle, ClientInterface::onUpdateData_xz_yr, update);
		}
		break;
		case (UPDATE_FLAG_XZ | UPDATE_FLAG_YAW_PITCH):
		{
			const Position3D& pos = otherEntity->position();
			const Direction3D& dir = otherEntity->direction();

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pForwardBundle, ClientInterface::onUpdateData_xz_yp, update);
			_addViewEntityIDToBundle(pForwardBundle, pEntityRef);
			(*pForwardBundle) << pos.x;
			(*pForwardBundle) << pos.z;
			(*pForwardBundle) << dir.yaw();
			(*pForwardBundle) << dir.pitch();
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pForwardBundle, ClientInterface::onUpdateData_xz_yp, update);
		}
		break;
		case (UPDATE_FLAG_XZ | UPDATE_FLAG_PITCH_ROLL):
		{
			const Position3D& pos = otherEntity->position();
			const Direction3D& dir = otherEntity->direction();

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pForwardBundle, ClientInterface::onUpdateData_xz_pr, update);
			_addViewEntityIDToBundle(pForwardBundle, pEntityRef);
			(*pForwardBundle) << pos.x;
			(*pForwardBundle) << pos.z;
			(*pForwardBundle) << dir.pitch();
			(*pForwardBundle) << dir.roll();
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pForwardBundle, ClientInterface::onUpdateData_xz_pr, update);
		}
		break;
		case (UPDATE_FLAG_XZ | UPDATE_FLAG_YAW_PITCH_ROLL):
		{
			const Position3D& pos = otherEntity->position();
			const Direction3D& dir = otherEntity->direction();

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pForwardBundle, ClientInterface::onUpdateData_xz_ypr, update);
			_addViewEntityIDToBundle(pForwardBundle, pEntityRef);
			(*pForwardBundle) << pos.x;
			(*pForwardBundle) << pos.z;
			(*pForwardBundle) << dir.yaw();
			(*pForwardBundle) << dir.pitch();
			(*pForwardBundle) << dir.roll();
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pForwardBundle, ClientInterface::onUpdateData_xz_ypr, update);
		}
		break;
		case (UPDATE_FLAG_XYZ | UPDATE_FLAG_YAW):
		{
			const Position3D& pos = otherEntity->position();
			const Direction3D& dir = otherEntity->direction();

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pForwardBundle, ClientInterface::onUpdateData_xyz_y, update);
			_addViewEntityIDToBundle(pForwardBundle, pEntityRef);
			(*pForwardBundle) << pos.x;
			(*pForwardBundle) << pos.y;
			(*pForwardBundle) << pos.z;
			(*pForwardBundle) << dir.yaw();
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pForwardBundle, ClientInterface::onUpdateData_xyz_y, update);
		}
		break;
		case (UPDATE_FLAG_XYZ | UPDATE_FLAG_PITCH):
		{
			const Position3D& pos = otherEntity->position();
			const Direction3D& dir = otherEntity->direction();

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pForwardBundle, ClientInterface::onUpdateData_xyz_p, update);
			_addViewEntityIDToBundle(pForwardBundle, pEntityRef);
			(*pForwardBundle) << pos.x;
			(*pForwardBundle) << pos.y;
			(*pForwardBundle) << pos.z;
			(*pForwardBundle) << dir.pitch();
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pForwardBundle, ClientInterface::onUpdateData_xyz, update);
		}
		break;
		case (UPDATE_FLAG_XYZ | UPDATE_FLAG_ROLL):
		{
			const Position3D& pos = otherEntity->position();
			const Direction3D& dir = otherEntity->direction();

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pForwardBundle, ClientInterface::onUpdateData_xyz_r, update);
			_addViewEntityIDToBundle(pForwardBundle, pEntityRef);
			(*pForwardBundle) << pos.x;
			(*pForwardBundle) << pos.y;
			(*pForwardBundle) << pos.z;
			(*pForwardBundle) << dir.roll();
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pForwardBundle, ClientInterface::onUpdateData_xyz_r, update);
		}
		break;
		case (UPDATE_FLAG_XYZ | UPDATE_FLAG_YAW_ROLL):
		{
			const Position3D& pos = otherEntity->position();
			const Direction3D& dir = otherEntity->direction();

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pForwardBundle, ClientInterface::onUpdateData_xyz_yr, update);
			_addViewEntityIDToBundle(pForwardBundle, pEntityRef);
			(*pForwardBundle) << pos.x;
			(*pForwardBundle) << pos.y;
			(*pForwardBundle) << pos.z;
			(*pForwardBundle) << dir.yaw();
			(*pForwardBundle) << dir.roll();
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pForwardBundle, ClientInterface::onUpdateData_xyz_yr, update);
		}
		break;
		case (UPDATE_FLAG_XYZ | UPDATE_FLAG_YAW_PITCH):
		{
			const Position3D& pos = otherEntity->position();
			const Direction3D& dir = otherEntity->direction();

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pForwardBundle, ClientInterface::onUpdateData_xyz_yp, update);
			_addViewEntityIDToBundle(pForwardBundle, pEntityRef);
			(*pForwardBundle) << pos.x;
			(*pForwardBundle) << pos.y;
			(*pForwardBundle) << pos.z;
			(*pForwardBundle) << dir.yaw();
			(*pForwardBundle) << dir.pitch();
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pForwardBundle, ClientInterface::onUpdateData_xyz_yp, update);
		}
		break;
		case (UPDATE_FLAG_XYZ | UPDATE_FLAG_PITCH_ROLL):
		{
			const Position3D& pos = otherEntity->position();
			const Direction3D& dir = otherEntity->direction();

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pForwardBundle, ClientInterface::onUpdateData_xyz_pr, update);
			_addViewEntityIDToBundle(pForwardBundle, pEntityRef);
			(*pForwardBundle) << pos.x;
			(*pForwardBundle) << pos.y;
			(*pForwardBundle) << pos.z;
			(*pForwardBundle) << dir.pitch();
			(*pForwardBundle) << dir.roll();
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pForwardBundle, ClientInterface::onUpdateData_xyz_pr, update);
		}
		break;
		case (UPDATE_FLAG_XYZ | UPDATE_FLAG_YAW_PITCH_ROLL):
		{
			const Position3D& pos = otherEntity->position();
			const Direction3D& dir = otherEntity->direction();

			ENTITY_MESSAGE_FORWARD_CLIENT_BEGIN(pForwardBundle, ClientInterface::onUpdateData_xyz_ypr, update);
			_addViewEntityIDToBundle(pForwardBundle, pEntityRef);
			(*pForwardBundle) << pos.x;
			(*pForwardBundle) << pos.y;
			(*pForwardBundle) << pos.z;
			(*pForwardBundle) << dir.yaw();
			(*pForwardBundle) << dir.pitch();
			(*pForwardBundle) << dir.roll();
			ENTITY_MESSAGE_FORWARD_CLIENT_END(pForwardBundle, ClientInterface::onUpdateData_xyz_ypr, update);
		}
		break;
		default:
			KBE_ASSERT(false);
			break;
		};
	}
}

//-------------------------------------------------------------------------------------
uint32 Witness::getEntityVolatileDataUpdateFlags(Entity* otherEntity)
{
	uint32 flags = UPDATE_FLAG_NULL;

	/* 如果目标被我控制了，则目标的位置不通知我的客户端。
	   注意：当这个被我控制的entity在服务器中使用moveToPoint()等接口移动时，
	         也会由于这个判定导致坐标不会同步到控制者的客户端中
	*/
	if (otherEntity->controlledBy() && pEntity_->id() == otherEntity->controlledBy()->id())
		return flags;

	const VolatileInfo* pVolatileInfo = otherEntity->pCustomVolatileinfo();
	if (!pVolatileInfo)
		pVolatileInfo = otherEntity->pScriptModule()->getPVolatileInfo();

	const Position3D& observerPosition = pEntity_->position();
	const Position3D& targetPosition = otherEntity->position();
	const float deltaX = targetPosition.x - observerPosition.x;
	const float deltaZ = targetPosition.z - observerPosition.z;
	const float distanceSquared = deltaX * deltaX + deltaZ * deltaZ;
	const bool updatePosition = witnessVolatileWithinDistance(pVolatileInfo->position(), distanceSquared);
	const bool updateYaw = witnessVolatileWithinDistance(pVolatileInfo->yaw(), distanceSquared);
	const bool updatePitch = witnessVolatileWithinDistance(pVolatileInfo->pitch(), distanceSquared);
	const bool updateRoll = witnessVolatileWithinDistance(pVolatileInfo->roll(), distanceSquared);
	uint32 distanceFilteredFields = 0;
	distanceFilteredFields += pVolatileInfo->position() > 0.f && !updatePosition ? 1 : 0;
	distanceFilteredFields += pVolatileInfo->yaw() > 0.f && !updateYaw ? 1 : 0;
	distanceFilteredFields += pVolatileInfo->pitch() > 0.f && !updatePitch ? 1 : 0;
	distanceFilteredFields += pVolatileInfo->roll() > 0.f && !updateRoll ? 1 : 0;
	g_witnessLoadMetrics.recordDistanceFilteredFields(distanceFilteredFields);

	static uint16 entity_posdir_additional_updates = g_kbeSrvConfig.getCellApp().entity_posdir_additional_updates;
	
	if (updatePosition && (entity_posdir_additional_updates == 0 || g_kbetime - otherEntity->posChangedTime() < entity_posdir_additional_updates))
	{
		if (!otherEntity->isOnGround() || otherEntity->isOnNavigate() || !pVolatileInfo->optimized())
		{
			flags |= UPDATE_FLAG_XYZ; 
		}
		else
		{
			flags |= UPDATE_FLAG_XZ; 
		}
	}

	if((entity_posdir_additional_updates == 0) || (g_kbetime - otherEntity->dirChangedTime() < entity_posdir_additional_updates))
	{
		if (updateYaw)
		{
			if (updateRoll)
			{
				if (updatePitch)
				{
					flags |= UPDATE_FLAG_YAW_PITCH_ROLL;
				}
				else
				{
					flags |= UPDATE_FLAG_YAW_ROLL;
				}
			}
			else if (updatePitch)
			{
				flags |= UPDATE_FLAG_YAW_PITCH;
			}
			else
			{
				flags |= UPDATE_FLAG_YAW;
			}
		}
		else if (updateRoll)
		{
			if (updatePitch)
			{
				flags |= UPDATE_FLAG_PITCH_ROLL;
			}
			else
			{
				flags |= UPDATE_FLAG_ROLL;
			}
		}
		else if (updatePitch)
		{
			flags |= UPDATE_FLAG_PITCH; 
		}
	}

	return flags;
}

//-------------------------------------------------------------------------------------
bool Witness::sendToClient(const Network::MessageHandler& msgHandler, Network::Bundle* pBundle)
{
	Network::Channel* pTargetChannel = pChannel();
	if (pTargetChannel)
	{
		WitnessLoadMetrics::ImmediateMessageKind kind = WitnessLoadMetrics::IMMEDIATE_OTHER;
		if (msgHandler.msgID == ClientInterface::onUpdatePropertys.msgID ||
			msgHandler.msgID == ClientInterface::onUpdatePropertysOptimized.msgID)
		{
			kind = WitnessLoadMetrics::IMMEDIATE_PROPERTY;
		}
		else if (msgHandler.msgID == ClientInterface::onRemoteMethodCall.msgID ||
			msgHandler.msgID == ClientInterface::onRemoteMethodCallOptimized.msgID)
		{
			kind = WitnessLoadMetrics::IMMEDIATE_RPC;
		}
		else if (msgHandler.msgID == ClientInterface::onSetEntityPosAndDir.msgID)
		{
			kind = WitnessLoadMetrics::IMMEDIATE_POSITION;
		}
		else if (msgHandler.msgID == ClientInterface::setSpaceData.msgID ||
			msgHandler.msgID == ClientInterface::delSpaceData.msgID ||
			msgHandler.msgID == ClientInterface::initSpaceData.msgID)
		{
			kind = WitnessLoadMetrics::IMMEDIATE_SPACE_DATA;
		}

		// 即时属性和 RPC 路径绕过 Witness::update()，单独统计才能判断业务生产是否在
		// completion 高水位后仍持续增长。这里只读取 Bundle 长度并累加主线程计数，不扫描队列。
		// Immediate property and RPC paths bypass Witness::update(); separate counters reveal
		// whether business production continues after the completion high watermark without queue scans.
		g_witnessLoadMetrics.recordImmediateBundle(kind,
			static_cast<uint64>(pBundle->packetsLength()),
			pTargetChannel->completionSendBackpressured());
		pTargetChannel->send(pBundle);
		return true;
	}

	ERROR_MSG(fmt::format("Witness::sendToClient: {} pBundles is NULL, not found channel.\n", pEntity_->id()));
	Network::Bundle::reclaimPoolObject(pBundle);
	return false;
}

//-------------------------------------------------------------------------------------
}
