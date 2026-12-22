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

#ifndef KBE_MOVETOPOINTHANDLER_H
#define KBE_MOVETOPOINTHANDLER_H

#include "controller.h"
#include "updatable.h"
#include "pyscript/scriptobject.h"	
#include "math/math.h"

namespace KBEngine{

class Entity;

class MoveToPointHandler : public Updatable
{
public:
	enum MoveType
	{
		MOVE_TYPE_POINT = 0,		// 常规类型
		MOVE_TYPE_ENTITY = 1,		// 范围触发器类型
		MOVE_TYPE_NAV = 2,			// 移动控制器类型
		// 使用新类型隔离 Detour 的流格式，保证旧导航控制器备份仍可读取。
		// A distinct type isolates the Detour stream format so legacy navigation backups remain readable.
		MOVE_TYPE_NAV_DETOUR = 3,
	};

	virtual void addToStream(KBEngine::MemoryStream& s);
	virtual void createFromStream(KBEngine::MemoryStream& s, std::string* deferredUserArg = nullptr);
	void restoreUserArg(const std::string& data);

	MoveToPointHandler(KBEShared_ptr<Controller>& pController, int layer, const Position3D& destPos, float velocity, float distance, bool faceMovement, 
		bool moveVertically, PyObject* userarg);

	MoveToPointHandler();
	virtual ~MoveToPointHandler();
	
	virtual bool update();

	virtual const Position3D& destPos() { return destPos_; }
	virtual bool requestMoveOver(const Position3D& oldPos);

	virtual bool isOnGround() { return false; }

	virtual MoveType type() const { return MOVE_TYPE_POINT; }

	void destroy() { isDestroyed_ = true; }

	float velocity() const {
		return velocity_;
	}

	void velocity(float v) {
		velocity_ = v;
	}

	// 反序列化处理器时构造函数无法取得拥有它的共享控制器，因此由实体恢复流程显式回填。
	// A deserialized handler cannot obtain its owning shared controller in the constructor, so entity restoration binds it explicitly.
	void pController(const KBEShared_ptr<Controller>& controller) {
		pController_ = controller;
	}

protected:
	virtual bool adjustNavigationStep(Entity&, const Position3D&, Position3D&) { return false; }

	Position3D destPos_;
	float velocity_;			// 速度
	bool faceMovement_;			// 是否不改变面向移动
	bool moveVertically_;		// true则可以飞起来移动否则贴地
	PyObject* pyuserarg_;
	float distance_;
	KBEShared_ptr<Controller> pController_;
	int layer_;
	bool isDestroyed_;
};
 
}
#endif // KBE_MOVETOPOINTHANDLER_H

