#ifndef KBE_SERVER_VIEW_H
#define KBE_SERVER_VIEW_H

#include "cellapp.h"
#include "entity.h"
#include "entity_coordinate_node.h"
#include "range_trigger.h"

namespace KBEngine
{
// 没有客户端的观察者只维护视野成员，不创建同步队列或客户端别名。
class ServerView
{
	class Boundary : public RangeTrigger
	{
	public:
		Boundary(ServerView& view, CoordinateNode* origin, float radius, bool outer) :
			RangeTrigger(origin, radius, radius), view_(view), outer_(outer) {}

		void onEnter(CoordinateNode* node) override
		{
			if (!outer_)
				view_.enter(node);
		}

		void onLeave(CoordinateNode* node) override
		{
			if (outer_ || !view_.outer_)
				view_.leave(node);
		}

	private:
		ServerView& view_;
		bool outer_;
	};

public:
	explicit ServerView(Entity& owner) : owner_(owner) {}
	~ServerView() { uninstall(); }

	void install(CoordinateNode* node, float radius, float hysteresis)
	{
		auto previous = std::move(members_);
		uninstall();
		rebuilding_ = true;
		if (radius > 0.f)
		{
			if (hysteresis > 0.f)
			{
				outer_ = std::make_unique<Boundary>(*this, node, radius + hysteresis, true);
				if (!outer_->install())
					outer_.reset();
			}
			inner_ = std::make_unique<Boundary>(*this, node, radius, false);
			if (!inner_->install())
				inner_.reset();

			// 缩放时迟滞圈只保留原成员，不能让外圈候选凭空进入视野。
			if (inner_ && outer_)
				outer_->forEachEntityNode([&](CoordinateNode* candidate)
				{
					auto* entity = static_cast<EntityCoordinateNode*>(candidate)->pEntity();
					if (!entity)
						return;
					const auto existing = previous.find(entity->id());
					if (existing != previous.end() && existing->second == entity)
						enter(candidate);
				});
		}
		rebuilding_ = false;

		for (const auto& entry : previous)
		{
			const auto current = members_.find(entry.first);
			if (current == members_.end() || current->second != entry.second)
				if (auto* entity = liveMember(entry))
					owner_.onLeftServerView(entity);
		}
		for (const auto& entry : members_)
		{
			const auto existing = previous.find(entry.first);
			if (existing == previous.end() || existing->second != entry.second)
				owner_.onEnteredView(entry.second);
		}
	}

	void uninstall()
	{
		members_.clear();
		if (inner_)
			inner_->uninstall();
		if (outer_)
			outer_->uninstall();
		inner_.reset();
		outer_.reset();
	}

	void reconcile()
	{
		for (auto iter = members_.begin(); iter != members_.end();)
		{
			auto* entity = liveMember(*iter);
			if (!entity || !owner_.allowsAOI(*entity))
			{
				iter = members_.erase(iter);
				if (entity)
					owner_.onLeftServerView(entity);
			}
			else
				++iter;
		}
		if (inner_)
			inner_->forEachEntityNode([this](CoordinateNode* node) { enter(node); });
	}

	PyObject* entities() const
	{
		PyObjectPtr result(PyList_New(0), PyObjectPtr::STEAL_REF);
		if (!result)
			return nullptr;
		for (const auto& entry : members_)
		{
			auto* entity = liveMember(entry);
			if (entity && PyList_Append(result.get(), entity) < 0)
				return nullptr;
		}
		Py_INCREF(result.get());
		return result.get();
	}

private:
	static Entity* liveMember(const std::pair<const ENTITY_ID, Entity*>& member)
	{
		auto* entity = Cellapp::getSingleton().findEntity(member.first);
		return entity && entity == member.second && !entity->isDestroyed() ? entity : nullptr;
	}

	void enter(CoordinateNode* node)
	{
		if (!node->hasFlags(COORDINATE_NODE_FLAG_ENTITY))
			return;
		auto* entity = static_cast<EntityCoordinateNode*>(node)->pEntity();
		if (!entity || entity->isDestroyed() ||
			(entity->isBoundaryGhost() && !entity->boundaryGhostSnapshot()) || !owner_.allowsAOI(*entity))
			return;

		const auto [member, inserted] = members_.emplace(entity->id(), entity);
		const bool changed = !inserted && member->second != entity;
		if (changed)
			member->second = entity;
		if (!rebuilding_ && (inserted || changed))
			owner_.onEnteredView(entity);
	}

	void leave(CoordinateNode* node)
	{
		if (!node->hasFlags(COORDINATE_NODE_FLAG_ENTITY))
			return;
		auto* entity = static_cast<EntityCoordinateNode*>(node)->pEntity();
		if (!entity)
			return;
		const auto member = members_.find(entity->id());
		if (member != members_.end() && member->second == entity)
		{
			members_.erase(member);
			if (!rebuilding_)
				owner_.onLeftServerView(entity);
		}
	}

	Entity& owner_;
	// 实体坐标节点在销毁前触发离开；只存借用指针，避免观察者之间产生引用环。
	std::map<ENTITY_ID, Entity*> members_;
	std::unique_ptr<Boundary> inner_;
	std::unique_ptr<Boundary> outer_;
	bool rebuilding_ = false;
};
}

#endif
