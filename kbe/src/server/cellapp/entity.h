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

#ifndef KBE_ENTITY_H
#define KBE_ENTITY_H
	
// common include
//#include "entitymovecontroller.h"
#include "profile.h"
#include "common/timer.h"
#include "common/common.h"
#include "common/smartpointer.h"
#include "helper/debug_helper.h"
#include "entitydef/entity_call.h"
#include "pyscript/math.h"
#include "pyscript/scriptobject.h"
#include "entitydef/datatypes.h"	
#include "entitydef/entitydef.h"	
#include "entitydef/scriptdef_module.h"
#include "entitydef/entity_macro.h"
#include "entitydef/entity_component.h"
#include "server/script_timers.h"	
#include "server/cell_backup.h"
#include "navigation_collider.h"
#include <optional>
#include <recastnavigation/DetourNavMesh.h>
	
namespace KBEngine{

class Chunk;
class Entity;
class EntityCall;
class Cellapp;
class Witness;
class ServerView;
class AllClients;
class CoordinateSystem;
class EntityCoordinateNode;
class Controller;
class Controllers;
class Space;
class VolatileInfo;
namespace CellHandoff { class CopyReservation; }

namespace Network
{
class Channel;
class Bundle;
}

typedef SmartPointer<Entity> EntityPtr;
typedef std::vector<EntityPtr> SPACE_ENTITIES;

class Entity : public script::ScriptObject
{
	/** 子类化 将一些py操作填充进派生类 */
	BASE_SCRIPT_HREADER(Entity, ScriptObject)	
	ENTITY_HEADER_WITH_ATTRIBUTE_FALLBACK(Entity, setUndeclaredScriptAttribute)

private:
	int setUndeclaredScriptAttribute(PyObject* attr, PyObject* value);

public:
	typedef std::vector<ENTITY_ID> WITNESS_IDS;

	static PyObject* __py_pyRegisterEvent(PyObject* self, PyObject* args);
	static PyObject* __py_pyDeregisterEvent(PyObject* self, PyObject* args);
	static PyObject* __py_pyFireEvent(PyObject* self, PyObject* args);

	Entity(ENTITY_ID id, const ScriptDefModule* pScriptModule,
		PyTypeObject* pyType = getScriptType(), bool isInitialised = true);
	~Entity();
	
	/** 
		销毁这个entity 
	*/
	void onDestroy(bool callScript);
	
	/**
		销毁场景
	*/
	DECLARE_PY_MOTHOD_ARG0(pyDestroySpace);
	void destroySpace(void);

	/** 
		当前实体所在的space将要销毁时触发  
	*/
	void onSpaceGone();
	
	/** 
		判断自身是否是一个realEntity 
	*/
	INLINE bool isReal(void) const;
	bool isBoundaryGhost() const { return hasFlags(ENTITY_FLAGS_BOUNDARY_GHOST); }
	void setBoundaryGhost(COMPONENT_ID source) { realCell(source); addFlags(ENTITY_FLAGS_BOUNDARY_GHOST); }
	bool writeBoundaryGhostProperties(MemoryStream& stream, size_t limit);
	bool initBoundaryGhostProperties(MemoryStream& stream);
	bool applyBoundaryGhostProperty(MemoryStream& stream, bool notify);
	void setBoundaryGhostLayer(int8 layer) { layer_ = layer; }
	uint64 boundaryGhostSnapshot() const { return boundaryGhostSnapshot_; }
	void boundaryGhostSnapshot(uint64 value) { boundaryGhostSnapshot_ = value; }

	// 标记实体是否拥有其所在空间，兼容普通 Entity 创建空间的 Nex 行为。
	// Marks whether the entity owns its space, preserving Nex behavior for spaces created by regular Entity types.
	bool isSpace() const { return isSpace_; }
	void isSpace(bool value) { isSpace_ = value; }

	/** 
		判断自身是否有ghostEntity 
	*/
	INLINE bool hasGhost(void) const;

	/** 
		判断自身是否是一个realEntity 
	*/
	INLINE COMPONENT_ID realCell(void) const;
	INLINE void realCell(COMPONENT_ID cellID);

	/** 
		判断自身是否有ghostEntity 
	*/
	INLINE COMPONENT_ID ghostCell(void) const;
	INLINE void ghostCell(COMPONENT_ID cellID);
	INLINE uint64 routingEpoch(void) const;
	void routingEpoch(uint64 epoch) { routingEpoch_ = epoch; }
	INLINE COMPONENT_ID migrationRelayCell(void) const;
	INLINE void migrationRelayCell(COMPONENT_ID cellID);

	/**
		定义属性数据被改变，组件属性通过 pEntityComponent 标识所属父属性。
		A def property changed; pEntityComponent identifies the parent for component properties.
	*/
	void onDefDataChanged(EntityComponent* pEntityComponent, const PropertyDescription* propertyDescription,
		PyObject* pyData);
	void onDefDataChangedImpl(EntityComponent* component, const PropertyDescription* property,
		PyObject* value, bool fromBoundaryGhost);

	/**
		将指定详情级别范围内、可广播给其他客户端的当前属性写入更新流。
		Writes current OTHER_CLIENT property values in the requested detail-level range.
	*/
	uint32 addOtherClientDataToStreamByDetailRange(MemoryStream* pStream,
		DETAIL_TYPE minimumDetailLevel, DETAIL_TYPE maximumDetailLevel,
		const PropertyDescription* pLastProperty = NULL, ENTITY_PROPERTY_UID lastPropertyParentUID = 0);
	
	/** 
		该entity通信通道
	*/
	INLINE void pChannel(Network::Channel* pchannel);
	INLINE Network::Channel* pChannel(void) const ;

public:
	/** 
		entityCall section
	*/
	INLINE EntityCall* baseEntityCall() const;
	DECLARE_PY_GET_MOTHOD(pyGetBaseEntityCall);
	INLINE void baseEntityCall(EntityCall* entityCall);
	
	INLINE EntityCall* clientEntityCall() const;
	DECLARE_PY_GET_MOTHOD(pyGetClientEntityCall);
	INLINE void clientEntityCall(EntityCall* entityCall);

	/**
		all_clients
	*/
	INLINE AllClients* allClients() const;
	DECLARE_PY_GET_MOTHOD(pyGetAllClients);
	INLINE void allClients(AllClients* clients);

	/**
		other_clients
	*/
	INLINE AllClients* otherClients() const;
	DECLARE_PY_GET_MOTHOD(pyGetOtherClients);
	INLINE void otherClients(AllClients* clients);

	/**
		脚本获取controlledBy属性
	*/
	INLINE bool isControlledNotSelfClient() const;
	INLINE EntityCall* controlledBy() const;
	INLINE void controlledBy(EntityCall* baseEntityCall);
	DECLARE_PY_GETSET_MOTHOD(pyGetControlledBy, pySetControlledBy);
	bool setControlledBy(EntityCall* baseEntityCall);
	void sendControlledByStatusMessage(EntityCall* baseEntityCall, int8 isControlled);

	/** 
		脚本获取和设置entity的position 
	*/
	INLINE Position3D& position();
	INLINE void position(const Position3D& pos, bool exact = false);
	DECLARE_PY_GETSET_MOTHOD(pyGetPosition, pySetPosition);

	/** 
		脚本获取和设置entity的方向 
	*/
	INLINE Direction3D& direction();
	INLINE void direction(const Direction3D& dir);
	DECLARE_PY_GETSET_MOTHOD(pyGetDirection, pySetDirection);

	/**
		是否在地面上
	*/
	INLINE void isOnGround(bool v);
	INLINE bool isOnGround() const;
	DECLARE_PY_GET_MOTHOD(pyGetIsOnGround);

	/**
		是否处于导航移动中
	*/
	INLINE void isOnNavigate(bool v);
	INLINE bool isOnNavigate() const;

	/** 
		设置entity方向和位置 
	*/
	void setPositionAndDirection(const Position3D& pos, 
		const Direction3D& dir, bool exactPosition = false);
	
	void onPositionChanged();
	void onDirectionChanged();
	
	void onPyPositionChanged();
	void onPyDirectionChanged();
	
	void updateLastPos();

	bool checkMoveForTopSpeed(const Position3D& position);

	/** 网络接口
		客户端设置新位置
	*/
	void setPosition_XZ_int(Network::Channel* pChannel, int32 x, int32 z);

	/** 网络接口
		客户端设置新位置
	*/
	void setPosition_XYZ_int(Network::Channel* pChannel, int32 x, int32 y, int32 z);

	/** 网络接口
		客户端设置位置
	*/
	void setPosition_XZ_float(Network::Channel* pChannel, float x, float z);

	/** 网络接口
		客户端设置位置
	*/
	void setPosition_XYZ_float(Network::Channel* pChannel, float x, float y, float z);

	/**
		cell上的传送方法
	*/
	DECLARE_PY_MOTHOD_ARG3(pyTeleport, PyObject_ptr, PyObject_ptr, PyObject_ptr);
	void teleport(PyObject_ptr nearbyMBRef, Position3D& pos, Direction3D& dir);
	void beginRecoveryActivation() { activatingRecovery_ = true; }
	bool finishRecoveryActivation();
	bool hasDeferredRecoveryTeleport() const { return deferredRecoveryTeleport_ != nullptr; }
	void resumeRecoveryTeleport();
	void teleportLocal(PyObject_ptr nearbyMBRef, Position3D& pos, Direction3D& dir);
	void teleportRefEntity(Entity* entity, Position3D& pos, Direction3D& dir);
	void moveToLocalSpace(Space& source, Space& target, const Position3D& pos, const Direction3D& dir);
	void teleportRefEntityCall(EntityCall* nearbyMBRef, Position3D& pos, Direction3D& dir);
	void addTeleportBackupToStream(MemoryStream& stream, const Position3D& pos, const Direction3D& dir);
	bool dispatchTeleport(ENTITY_ID targetEntity, COMPONENT_ID target, const Position3D& pos,
		const Direction3D& dir, uint64 epoch = 0, uint64 targetProcess = 0);

	/**
		传送前置决策以及成功、失败回调；onTeleport返回false时拒绝传送。
		Pre-teleport decision and completion callbacks; returning false from onTeleport rejects the teleport.
	*/
	bool onTeleport();
	void onTeleportFailure();
	void onTeleportSuccess(PyObject* nearbyEntity, SPACE_ID lastSpaceID, bool notifyBase = true);
	void onReqTeleportOtherAck(Network::Channel* pChannel, ENTITY_ID nearbyMBRefID, 
		SPACE_ID destSpaceID, COMPONENT_ID componentID);

	/**
		进入离开cell等回调
	*/
	void onEnteredCell();
	void onEnteringCell();
	void onLeavingCell();
	void onLeftCell();
	
	/**
		进入离开space等回调
	*/
	void onEnterSpace(Space* pSpace);
	void onLeaveSpace(Space* pSpace);

	/** 
		当cellapp意外终止后， baseapp如果能找到合适的cellapp则将其恢复后
		会调用此方法
	*/
	void onRestore();

	/**
		脚本调试view
	*/
	void debugView();
	DECLARE_PY_MOTHOD_ARG0(pyDebugView);

	/** 
		当前entity设置自身的View半径范围 
	*/
	int32 setViewRadius(float radius, float hyst);
	float getViewRadius(void) const;
	float getViewHystArea(void) const;
	/**
		初始化脚本可能先于 Witness 绑定执行；取出该阶段暂存的 View 配置。
		Initialization scripts may run before Witness attachment; consume the staged View configuration.
	*/
	bool takePendingViewRadius(float& radius, float& hyst);
	DECLARE_PY_MOTHOD_ARG2(pySetViewRadius, float, float);
	DECLARE_PY_MOTHOD_ARG0(pyGetViewRadius);
	DECLARE_PY_MOTHOD_ARG0(pyGetViewHystArea);
	static PyObject* __py_pySetViewFilter(PyObject* self, PyObject* args);
	static PyObject* __py_pyGetViewFilter(PyObject* self, PyObject* args);
	const AOIFilter& aoiFilter() const
	{
		return aoiFilterOverride_ ? *aoiFilterOverride_ : pScriptModule()->aoiFilter();
	}
	bool allowsAOI(const Entity& target) const
	{
		const auto& filter = aoiFilter();
		return filter.all() || filter.allows(target.pScriptModule()->getUType());
	}

	/**
		返回观察该实体的所有观察者
	*/
	DECLARE_PY_MOTHOD_ARG0(pyGetWitnesses);

	/** 
		当前entity是否为real 
	*/
	DECLARE_PY_MOTHOD_ARG0(pyIsReal);
	
	/** 
		向baseapp发送备份数据
	*/
	void backupCellData();
	void writeToDBFromBase(Network::Channel& channel, uint64 request, SPACE_ID space, int8 shouldAutoLoad);

	/** 
		将要保存到数据库之前的通知 
	*/
	void onWriteToDB();

	/** 
		脚本获取和设置entity的position 
	*/
	INLINE int8 layer() const;
	DECLARE_PY_GETSET_MOTHOD(pyGetLayer, pySetLayer);

	/** 
		entity移动导航 
	*/
	bool canNavigate();
	uint32 navigate(const Position3D& destination, float velocity, float distance,
					float maxMoveDistance, float maxSearchDistance,
					bool faceMovement, int8 layer, PyObject* userData, bool useDetour = false);
	bool navigatePathPoints(std::vector<Position3D>& outPaths, const Position3D& destination,
		float maxSearchDistance, int8 layer, std::vector<dtPolyRef>* polygons = nullptr,
		dtPolyRef* startPolygon = nullptr);

	DECLARE_PY_MOTHOD_ARG0(pycanNavigate);
	DECLARE_PY_MOTHOD_ARG3(pyNavigatePathPoints, PyObject_ptr, float, int8);
	DECLARE_PY_MOTHOD_ARG8(pyNavigate, PyObject_ptr, float, float, float, float, int8, int8, PyObject_ptr);
	DECLARE_PY_MOTHOD_ARG8(pyNavigateToDetour, PyObject_ptr, float, float, float, float, int8, int8, PyObject_ptr);
	DECLARE_PY_MOTHOD_ARG2(pySetNavigationBlockCollider, PyObject_ptr, PyObject_ptr);
	DECLARE_PY_MOTHOD_ARG2(pySetNavigationAvoidCollider, float, float);
	DECLARE_PY_MOTHOD_ARG0(pyClearNavigationCollider);
	DECLARE_PY_GET_MOTHOD(pyGetNavigationColliderMode);
	const NavigationCollider& navigationCollider() const { return navigationCollider_; }
	float navigationAvoidanceRadius() const { return navigationCollider_.mode == NavigationCollider::Avoid ? navigationCollider_.width : 0.f; }
	float navigationAvoidanceHeight() const { return navigationCollider_.height; }
	void applyNavigationCollider(const NavigationCollider& collider);
	void clearNavigationBlockCollider();
	void removeNavigationObstacle();
	void refreshNavigationObstacle();

private:
	SmartPointer<class NavigationHandle> obstacleNavHandle_;
	int obstacleLayer_ = 0;
	NavigationCollider navigationCollider_;
	bool registerNavigationObstacle(Space& space, const NavigationCollider& collider);

public:

	/** 
		entity获得随机点 
	*/
	bool getRandomPoints(std::vector<Position3D>& outPoints, const Position3D& centerPos, float maxRadius, uint32 maxPoints, int8 layer);
	DECLARE_PY_MOTHOD_ARG4(pyGetRandomPoints, PyObject_ptr, float, uint32, int8);

	/** 
		entity移动到某个点 
	*/
	uint32 moveToPoint(const Position3D& destination, float velocity, float distance,
			PyObject* userData, bool faceMovement, bool moveVertically);
	
	DECLARE_PY_MOTHOD_ARG6(pyMoveToPoint, PyObject_ptr, float, float, PyObject_ptr, int32, int32);

	/** 
		entity移动到某个entity 
	*/
	uint32 moveToEntity(ENTITY_ID targetID, float velocity, float distance,
			PyObject* userData, bool faceMovement, bool moveVertically, const Position3D& offsetPos);
	
	static PyObject* __py_pyMoveToEntity(PyObject* self, PyObject* args);

	/**
	entity移动加速
	*/
	float accelerate(const char* type, float acceleration);
	DECLARE_PY_MOTHOD_ARG2(pyAccelerate, const_charptr, float);

	/** 
		脚本获取和设置entity的最高xz移动速度 
	*/
	float topSpeed() const{ return topSpeed_; }
	INLINE void topSpeed(float speed);
	DECLARE_PY_GETSET_MOTHOD(pyGetTopSpeed, pySetTopSpeed);
	
	/** 
		脚本获取和设置entity的最高y移动速度 
	*/
	INLINE float topSpeedY() const;
	INLINE void topSpeedY(float speed);
	DECLARE_PY_GETSET_MOTHOD(pyGetTopSpeedY, pySetTopSpeedY);
	
	/** 
		脚本请求获得一定范围内的某种类型的entities 
	*/
	static PyObject* __py_pyEntitiesInRange(PyObject* self, PyObject* args);

	/** 
		脚本请求获得View范围内的entities 
	*/
	static PyObject* __py_pyEntitiesInView(PyObject* self, PyObject* args);
	PyObject* entitiesInView(bool pending);

	/**
		设置获取是否自动备份
	*/
	INLINE int8 shouldAutoBackup() const;
	INLINE void shouldAutoBackup(int8 v);
	DECLARE_PY_GETSET_MOTHOD(pyGetShouldAutoBackup, pySetShouldAutoBackup);

	/** 网络接口
		远程呼叫本entity的方法 
	*/
	void onRemoteMethodCall(Network::Channel* pChannel, MemoryStream& s);
	void onRemoteCallMethodFromClient(Network::Channel* pChannel, ENTITY_ID srcEntityID, MemoryStream& s);
	void onRemoteMethodCall_(PropertyDescription* pComponentPropertyDescription,
		MethodDescription* pMethodDescription, ENTITY_ID srcEntityID, MemoryStream& s,
		bool sampleStages, uint64 lookupNanos);

	/**
		观察者
	*/
	INLINE Witness* pWitness() const;
	INLINE void pWitness(Witness* w);

	/** 
		是否被任何proxy监视到, 如果这个entity没有客户端， 则这个值有效 
	*/
	INLINE bool isWitnessed(void) const;
	DECLARE_PY_GET_MOTHOD(pyIsWitnessed);

	/** 
		entity是否是一个观察者 
	*/
	INLINE bool hasWitness(void) const;
	DECLARE_PY_GET_MOTHOD(pyHasWitness);

	/** 
		自身被一个观察者观察到了 
	*/
	void addWitnessed(Entity* entity);

	/** 
		移除一个观察自身的观察者 
	*/
	void delWitnessed(Entity* entity);
	void onDelWitnessed();
	void setBoundaryWitnessed(bool observed);
	void reconcileCellHandoffWitness();

	/** 某个观察关系加入或完成待发送位姿时维护聚合计数。 */
	/** Maintains the aggregate count while observer relations queue or complete pose delivery. */
	void onWitnessVolatileQueued();
	void onWitnessVolatileDequeued();

	/**
		 指定的entity是否是观察自己的人之一
	*/
	bool entityInWitnessed(ENTITY_ID entityID);

	INLINE const WITNESS_IDS&	witnesses();
	INLINE size_t witnessesSize() const;

	/** 网络接口
		entity绑定了一个观察者(客户端)

	*/
	void setWitness(Witness* pWitness);
	void onGetWitnessFromBase(Network::Channel* pChannel);
	void onGetWitness(bool fromBase = false);

	/** 网络接口
		entity丢失了一个观察者(客户端)

	*/
	void onLoseWitness(Network::Channel* pChannel);
	void setWitnessVolatileUpdatesEnabled(Network::Channel* pChannel, uint8 enabled);

	/** 
		client更新数据
	*/
	void onUpdateDataFromClient(KBEngine::MemoryStream& s);

	/** 
		添加一个范围触发器  
	*/
	uint32 addProximity(float range_xz, float range_y, int32 userarg);
	DECLARE_PY_MOTHOD_ARG3(pyAddProximity, float, float, int32);

	/** 
		调用客户端实体的方法  
	*/
	DECLARE_PY_MOTHOD_ARG1(pyClientEntity, ENTITY_ID);

	/** 
		恢复所有的范围触发器 
		在teleport时会出现这样的情况
	*/
	void restoreProximitys(bool recordMigrationStages = false);

	/** 
		删除一个控制器 
	*/
	void cancelController(uint32 id);
	static PyObject* __py_pyCancelController(PyObject* self, PyObject* args);

	/** 
		一个entity进入了这个entity的某个范围触发器  
	*/
	void onEnterTrap(Entity* entity, float range_xz, float range_y, 
							uint32 controllerID, int32 userarg);

	/** 
		一个entity离开了这个entity的某个范围触发器  
	*/
	void onLeaveTrap(Entity* entity, float range_xz, float range_y, 
							uint32 controllerID, int32 userarg);

	/** 
		当entity跳到一个新的space上去后，离开范围触发器事件将触发这个接口 
	*/
	void onLeaveTrapID(ENTITY_ID entityID, 
							float range_xz, float range_y, 
							uint32 controllerID, int32 userarg);

	/** 
		一个entity进入了View区域
	*/
	void onEnteredView(Entity* entity);
	void onLeftServerView(Entity* entity);

	/** 
		停止任何移动行为
	*/
	bool stopMove();

	/** 
		entity的一次移动完成 
	*/
	void onMove(uint32 controllerId, int layer, const Position3D& oldPos, PyObject* userarg);
	void onNavigationBlockChanged(const char* change, int layer);

	/** 
		entity的移动完成 
	*/
	void onMoveOver(uint32 controllerId, int layer, const Position3D& oldPos, PyObject* userarg);

	/** 
		entity移动失败
	*/
	void onMoveFailure(uint32 controllerId, PyObject* userarg);

	/**
		entity转动朝向
	*/
	uint32 addYawRotator(float yaw, float velocity,
		PyObject* userData);

	DECLARE_PY_MOTHOD_ARG3(pyAddYawRotator, float, float, PyObject_ptr);
	
	/**
		entity转向完成
	*/
	void onTurn(uint32 controllerId, PyObject* userarg);
	
	/**
		获取自身在space的entities中的位置
	*/
	INLINE SPACE_ENTITIES::size_type spaceEntityIdx() const;
	INLINE void spaceEntityIdx(SPACE_ENTITIES::size_type idx);

	/**
		获取entity所在节点
	*/
	INLINE EntityCoordinateNode* pEntityCoordinateNode() const;
	INLINE void pEntityCoordinateNode(EntityCoordinateNode* pNode);

	/**
		安装卸载节点
	*/
	void installCoordinateNodes(CoordinateSystem* pCoordinateSystem);
	void uninstallCoordinateNodes(CoordinateSystem* pCoordinateSystem);
	void onCoordinateNodesDestroy(EntityCoordinateNode* pEntityCoordinateNode);

	/**
		获取entity位置朝向在某时间是否改变过
	*/
	INLINE GAME_TIME posChangedTime() const;
	INLINE GAME_TIME dirChangedTime() const;

	/** 
		real请求更新属性到ghost
	*/
	void onUpdateGhostPropertys(KBEngine::MemoryStream& s);
	
	/** 
		ghost请求调用def方法real
	*/
	void onRemoteRealMethodCall(KBEngine::MemoryStream& s);

	/** 
		real请求更新属性到ghost
	*/
	void onUpdateGhostVolatileData(KBEngine::MemoryStream& s);

	/** 
		转变为ghost, 自身必须为real
	*/
	void changeToGhost(COMPONENT_ID realCell, KBEngine::MemoryStream& s, uint64 epoch = 0, bool handoff = false,
		size_t snapshotLimit = MemoryStream::MAX_SIZE);
	void retainCellHandoffGhost();
	bool isMigrationSource() const { return migrationSource_; }
	bool isCellHandoffSource() const { return handoffSource_; }
	void beginCellHandoffTarget(COMPONENT_ID source, std::unique_ptr<CellHandoff::CopyReservation> copies);
	void completeCellHandoff();
	uint64 reserveRoutingEpoch();
	uint64 cellHandoffEpoch() const { return cellHandoffEpoch_; }
	uint64 autoHandoffRetryAt() const { return autoHandoffRetryAt_; }
	void autoHandoffRetryAt(uint64 value) { autoHandoffRetryAt_ = value; }
	bool isCellHandoffTarget() const { return handoffTarget_; }

	/** 
		转变为real, 自身必须为ghost
	*/
	void changeToReal(COMPONENT_ID ghostCell, KBEngine::MemoryStream& s, bool handoff = false);

	struct PreparedCellHandoff;
	std::shared_ptr<PreparedCellHandoff> prepareCellHandoff(MemoryStream& snapshot);
	bool activateCellHandoff(PreparedCellHandoff& prepared, MemoryStream& snapshot);
	static bool validateTeleportSnapshot(MemoryStream& snapshot, ScriptDefModule& module, ENTITY_ID id,
		SPACE_ID origin, COMPONENT_ID base);

private:
	static std::shared_ptr<PreparedCellHandoff> readMigrationSnapshot(MemoryStream& snapshot,
		ScriptDefModule& module, ENTITY_ID id, SPACE_ID origin, Entity* handoffTarget);
	void promoteGhost(COMPONENT_ID ghostCell);
	void restoreSnapshotCalls(COMPONENT_ID base, ENTITY_ID controller);
	Witness* createRestoredWitness();

public:
	void addToStream(KBEngine::MemoryStream& s, uint64 epoch, bool handoff);
	void createFromStream(KBEngine::MemoryStream& s, bool handoff = false);

	void addTimersToStream(KBEngine::MemoryStream& s);
	void createTimersFromStream(KBEngine::MemoryStream& s);

	void addControllersToStream(KBEngine::MemoryStream& s);
	void createControllersFromStream(KBEngine::MemoryStream& s);

	void addWitnessToStream(KBEngine::MemoryStream& s, bool handoff = false);
	void createWitnessFromStream(KBEngine::MemoryStream& s, bool handoff = false);

	void addMovementHandlerToStream(KBEngine::MemoryStream& s);
	void createMovementHandlerFromStream(KBEngine::MemoryStream& s);
	
	/** 
		获得实体控制器管理器
	*/
	INLINE Controllers*	pControllers() const;

	/** 
		设置实体持久化数据是否已脏，脏了会自动存档 
	*/
	INLINE void setDirty(uint32* digest = NULL);
	INLINE bool isDirty() const;
	
	/**
		VolatileInfo section
	*/
	INLINE VolatileInfo* pCustomVolatileinfo(void);
	DECLARE_PY_GETSET_MOTHOD(pyGetVolatileinfo, pySetVolatileinfo);

	/**
		调用实体的回调函数，有可能被缓存
	*/
	bool bufferOrExeCallback(const char * funcName, PyObject * funcArgs,
		bool notFoundIsOK = true, bool recordMigrationDispatchStages = false,
		bool finishHandoffAfterCallback = false);
	static void bufferCallback(bool enable);

private:
	void finishCellHandoffEntry();
	void onFirstWitnessed();
	bool sendCellBackup(Network::Channel& channel);
	void archiveThroughBase(uint64 request, SPACE_ID space, int8 shouldAutoLoad, int dbInterfaceIndex,
		Network::Channel* replyChannel);
	/** 
		发送teleport结果到base端
	*/
	void _sendBaseTeleportResult(ENTITY_ID sourceEntityID, COMPONENT_ID sourceBaseAppID, 
		SPACE_ID spaceID, SPACE_ID lastSpaceID, bool fromCellTeleport);

	/** 通知当前观察者在下一批次同步本实体的易变数据。 */
	/** Notifies current observers to synchronize this entity's volatile data in the next batch. */
	void markWitnessesVolatileDataDirty();

private:
	struct BufferedScriptCall
	{
		EntityPtr		entityPtr;
		PyObject *		pyCallable;
		// 可以为NULL， NULL说明没有参数
		PyObject *		pyFuncArgs;
		// 缓冲可能跨越多个 Tick，复制方法名可避免调用方临时字符串失效。
		// Buffering may span multiple ticks, so copy the method name instead of retaining caller-owned storage.
		std::string		funcName;
		// 迁移回调可能延迟到缓冲回放时执行，标记必须随调用保存才能记录真实耗时。
		// Migration callbacks may execute during replay, so retain the flag to measure actual dispatch time.
		bool			recordMigrationDispatchStages;
		bool			finishHandoffAfterCallback;
	};

	typedef std::list<BufferedScriptCall*>					BufferedScriptCallArray;
	static BufferedScriptCallArray							_scriptCallbacksBuffer;
	static int32											_scriptCallbacksBufferNum;
	static int32											_scriptCallbacksBufferCount;

protected:
	// 这个entity的客户端部分的entityCall
	EntityCall*												clientEntityCall_;

	// 这个entity的baseapp部分的entityCall
	EntityCall*												baseEntityCall_;

	/** 这个entity的坐标和朝向当前受谁的客户端控制
	    null表示没有客户端在控制（即系统控制），
	    否则指向控制这个entity的对象的baseEntityCall_，
		玩家自己控制自己则Entity.controlledBy = self.base
	*/
	EntityCall *											controlledBy_;

	// 如果一个entity为ghost，那么entity会存在一个源cell的指向
	COMPONENT_ID											realCell_;

	// 如果一个entity为real，那么entity可能会存在一个ghost的指向
	COMPONENT_ID											ghostCell_;	

	uint64 routingEpoch_;
	uint64 boundaryGhostSnapshot_ = 0;

	// Teleport clears ghostCell_ to prevent property-sync loops, but the previous
	// Source may still own ordered client RPC bytes. Keep that authorization edge
	// separate from Ghost replication state. / 传送会清空 ghostCell_ 以避免属性同步
	// 回环，但旧 Source 仍可能持有有序客户端 RPC，因此单独保存该授权关系。
	COMPONENT_ID											migrationRelayCell_;
	bool												migrationSource_ = false;
	bool												handoffSource_ = false;
	bool												handoffTarget_ = false;
	struct RecoveryTeleport
	{
		PyObjectPtr nearby;
		Position3D pos;
		Direction3D dir;
	};
	bool												activatingRecovery_ = false;
	std::unique_ptr<RecoveryTeleport>					deferredRecoveryTeleport_;
	void executeTeleport(PyObject* nearby, Position3D& pos, Direction3D& dir);
	void addCellPropertiesToStream(uint32 flags, MemoryStream* stream, bool useAliasID);
	std::unique_ptr<CellHandoff::CopyReservation> handoffCopies_;
	bool												destroyAfterCellHandoff_ = false;
	uint64												cellHandoffEpoch_ = 0;
	uint64												autoHandoffRetryAt_ = 0;

	// entity的当前位置
	Position3D												lastpos_;
	Position3D												position_;
	script::ScriptVector3*									pPyPosition_;

	// entity的当前方向
	Direction3D												direction_;	
	script::ScriptVector3*									pPyDirection_;

	// entity位置朝向在某时间是否改变过
	// 此属性可用于如:决定在某期间是否要高度同步该entity
	GAME_TIME												posChangedTime_;
	GAME_TIME												dirChangedTime_;

	// 空间拥有者标志独立于 Python 继承关系，供创建、恢复和空间查询共同使用。
	// The space-owner flag is independent of Python inheritance and shared by creation, recovery, and space queries.
	bool isSpace_;

	// 是否在地面上
	bool													isOnGround_;
	// 是否处于导航移动中
	bool													isOnNavigate_;

	// entity x,z轴最高移动速度
	float													topSpeed_;

	// entity y轴最高移动速度
	float													topSpeedY_;

	// 同一 Tick 内累计客户端移动，避免把一次超速拆成多个小包绕过单包检测。
	// Accumulate client movement within one tick so packet splitting cannot bypass the speed limit.
	GAME_TIME lastTopSpeedCheckTick_;
	Position3D accumulatedMoveForTick_;
	bool topSpeedCheckInitialized_;
	float topSpeedAllowance_;
	float topSpeedYAllowance_;

	// 短时额度与一秒窗口只属于运行时检测状态，不参与 Entity 迁移序列化。
	// The burst allowance and one-second window are transient runtime checks and are not migrated.
	float topSpeedWindowAccumDist_;
	float topSpeedWindowAccumDistY_;
	int topSpeedWindowTickCount_;

	// 自身在space的entities中的位置
	SPACE_ENTITIES::size_type								spaceEntityIdx_;

	// 是否被任何观察者监视到
	// 移动广播频繁遍历观察者；连续 ID 存储减少每条 AOI 关系的节点分配和缓存未命中。
	// Movement broadcasts traverse observers frequently; contiguous IDs avoid per-relation nodes and pointer chasing.
	WITNESS_IDS										witnesses_;
	size_t													witnesses_count_;
	bool													boundaryWitnessed_ = false;
	bool													witnessedCallbackActive_ = false;

	uint32											witnessesVolatilePendingCount_;

	// Witness 绑定被延后到初始化脚本之后时，暂存脚本设置的 View 范围，避免被默认值覆盖。
	// When Witness attachment is deferred past initialization scripts, retain the script-configured
	// View range so it is not lost or replaced by the default radius.
	float										pendingViewRadius_;
	float										pendingViewHysteresisArea_;
	bool										pendingViewRadiusSet_;

	// 观察者对象
	Witness*												pWitness_;
	std::unique_ptr<AOIFilter> aoiFilterOverride_;
	std::unique_ptr<ServerView> serverView_;
	void installServerView();

	AllClients*												allClients_;
	AllClients*												otherClients_;

	// entity节点
	EntityCoordinateNode*									pEntityCoordinateNode_;	

	// 控制器管理器
	Controllers*											pControllers_;
	KBEShared_ptr<Controller>								pMoveController_;
	KBEShared_ptr<Controller>								pTurnController_;
	
	script::ScriptVector3::PYVector3ChangedCallback			pyPositionChangedCallback_;
	script::ScriptVector3::PYVector3ChangedCallback			pyDirectionChangedCallback_;
	
	// entity层，可以做任意表示，基于tile的游戏可以表示为海陆空等层，纯3d也可以表示各种层
	// 在脚本层做搜索的时候可以按层搜索.
	int8													layer_;
	
	// 需要持久化的数据是否变脏（内存sha1），如果没有变脏不需要持久化
	uint32													persistentDigest_[5];
	uint64													cellBackupSession_ = 0;
	SPACE_ID												cellBackupSpace_ = 0;
	uint64													cellBackupEpoch_ = 0;

	// 如果用户有设置过Volatileinfo，则此处创建Volatileinfo，否则为NULL使用ScriptDefModule的Volatileinfo
	VolatileInfo*											pCustomVolatileinfo_;
};

}

#ifdef CODE_INLINE
#include "entity.inl"
#endif
#endif // KBE_ENTITY_H
