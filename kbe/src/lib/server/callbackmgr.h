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

	
/*
	CallbackMgr( 回调管理器 )
		由于一些回调操作都是异步的， 我们通过一个管理器将这些回调管理起来， 并对外返回一个
		标识该回调的唯一id， 外部可以通过该id来触发这个回调。
		
	用法:
	typedef CallbackMgr<std::function<void(Entity*, int64, bool)>> CALLBACK_MGR;
	CALLBACK_MGR callbackMgr;
	void xxx(Entity*, int64, bool){}
	CALLBACK_ID callbackID = callbackMgr.save(&xxx); // 可以使用bind来绑定一个类成员函数
*/

#ifndef KBE_CALLBACKMGR_H
#define KBE_CALLBACKMGR_H
	
#include "pyscript/kbe_python.h"
#include "idallocate.h"
#include "serverconfig.h"
#include "helper/debug_helper.h"
#include "common/common.h"
#include "common/memorystream.h"
#include "common/timer.h"
#include "pyscript/pyobject_pointer.h"
#include "pyscript/pickler.h"
	
namespace KBEngine{

// 回调来源上下文绑定组件身份和具体 Channel 生命周期，避免重连后的新会话消费旧请求。
// Callback source context binds component identity and Channel lifetime so a reconnect cannot consume an old request.
struct CallbackSourceContext
{
	uint32 componentTypeMask;
	COMPONENT_ID componentID;
	uint64 sessionEpoch;

	CallbackSourceContext(uint32 mask = 0, COMPONENT_ID cid = 0, uint64 epoch = 0):
		componentTypeMask(mask), componentID(cid), sessionEpoch(epoch) {}

	static CallbackSourceContext component(COMPONENT_TYPE type, COMPONENT_ID cid = 0,
		uint64 epoch = 0)
	{
		const uint32 typeIndex = static_cast<uint32>(type);
		return CallbackSourceContext(typeIndex < 32 ? (uint32(1) << typeIndex) : 0, cid, epoch);
	}

	bool matches(const CallbackSourceContext& actual) const
	{
		return (componentTypeMask == 0 ||
			(actual.componentTypeMask != 0 && (componentTypeMask & actual.componentTypeMask) != 0)) &&
			(componentID == 0 || componentID == actual.componentID) &&
			(sessionEpoch == 0 || sessionEpoch == actual.sessionEpoch);
	}
};

template<typename T>
class CallbackMgr
{
public:
	typedef std::map< CALLBACK_ID, std::pair< T, uint64 > > CALLBACKS;
	typedef std::map<CALLBACK_ID, CallbackSourceContext> SOURCES;

	CallbackMgr():
		cbMap_(),
		cbSources_(),
	idAlloc_(),
	nextTimeout_(0)
	{
	}

	~CallbackMgr()
	{
		finalise();
	}	
	
	void finalise()
	{
		cbMap_.clear();
		cbSources_.clear();
		nextTimeout_ = 0;
	}


	void addToStream(KBEngine::MemoryStream& s);

	void createFromStream(KBEngine::MemoryStream& s);

	struct SavedCallbacks
	{
		struct Entry
		{
			CALLBACK_ID id;
			std::string pickle;
			uint64 timeout;
			CallbackSourceContext source;
		};
		CALLBACK_ID lastID;
		std::vector<Entry> entries;
	};

	static SavedCallbacks readCallbacks(KBEngine::MemoryStream& s)
	{
		SavedCallbacks saved{};
		uint32 size;
		s >> saved.lastID >> size;
		for (uint32 i = 0; i < size; ++i)
		{
			typename SavedCallbacks::Entry entry{};
			s >> entry.id;
			entry.pickle = s.readBlobChecked();
			s >> entry.timeout >> entry.source.componentTypeMask >>
				entry.source.componentID >> entry.source.sessionEpoch;
			saved.entries.push_back(std::move(entry));
		}
		return saved;
	}

	void installCallbacks(const SavedCallbacks& saved);

	/** 
		向管理器添加一个回调 
	*/
	CALLBACK_ID save(T callback, uint64 timeout = 0/*secs*/)
	{
		return save(callback, CallbackSourceContext(), timeout);
	}

	CALLBACK_ID save(T callback, const CallbackSourceContext& source, uint64 timeout = 0/*secs*/)
	{
		if(timeout == 0)
			timeout = uint64(ServerConfig::getSingleton().callback_timeout_);

		CALLBACK_ID cbID = idAlloc_.alloc();
		const uint64 expiry = timestamp() + (timeout * stampsPerSecond());
		cbMap_.insert(typename CALLBACKS::value_type(cbID,
			std::pair< T, uint64 >(callback, expiry)));
		cbSources_[cbID] = source;
		if(nextTimeout_ == 0 || expiry < nextTimeout_)
			nextTimeout_ = expiry;

		tick();
		return cbID;
	}
	
	/** 
		通过callbackID取走回调 
	*/
	T take(CALLBACK_ID cbID)
	{
		return take(cbID, CallbackSourceContext());
	}

	bool pending(CALLBACK_ID cbID) const
	{
		auto it = cbMap_.find(cbID);
		return it != cbMap_.end() && timestamp() <= it->second.second;
	}

	T take(CALLBACK_ID cbID, const CallbackSourceContext& actual)
	{
		typename CALLBACKS::iterator itr = cbMap_.find(cbID);
		if(itr != cbMap_.end()){
			typename SOURCES::const_iterator sourceItr = cbSources_.find(cbID);
			if (sourceItr != cbSources_.end() && !sourceItr->second.matches(actual))
			{
				tick();
				return NULL;
			}
			T t = itr->second.first;
			const bool removedNextTimeout = itr->second.second <= nextTimeout_;
			if(removedNextTimeout)
				nextTimeout_ = 0;
			idAlloc_.reclaim(itr->first);
			cbSources_.erase(itr->first);
			cbMap_.erase(itr);
			if(removedNextTimeout)
				tick();
			return t;
		}
		
		tick();
		return NULL;
	}

	/**
		tick
	*/
	void tick()
	{
		if(cbMap_.empty())
		{
			nextTimeout_ = 0;
			return;
		}

		const uint64 now = timestamp();
		if(nextTimeout_ != 0 && now <= nextTimeout_)
			return;

		nextTimeout_ = 0;
		typename CALLBACKS::iterator iter = cbMap_.begin();
		for(; iter!= cbMap_.end(); )
		{
			if(now > iter->second.second)
			{
				if(processTimeout(iter->first, iter->second.first))
				{
					idAlloc_.reclaim(iter->first);
					cbSources_.erase(iter->first);
					cbMap_.erase(iter++);
					continue;
				}
			}

			if(nextTimeout_ == 0 || iter->second.second < nextTimeout_)
				nextTimeout_ = iter->second.second;

			++iter;
		}
	}

	/**
		超时的callback
	*/
	bool processTimeout(CALLBACK_ID cbID, T callback)
	{
		INFO_MSG(fmt::format("CallbackMgr::processTimeout: {} timeout!\n", cbID));
		return true;
	}

protected:
	CALLBACKS cbMap_;									// 所有的回调都存储在这个map中
	SOURCES cbSources_;
	IDAllocate<CALLBACK_ID> idAlloc_;					// 回调的id分配器
	uint64 nextTimeout_;
};

template<>
inline void CallbackMgr<PyObjectPtr>::addToStream(KBEngine::MemoryStream& s)
{
	uint32 size = (uint32)cbMap_.size();

	s << idAlloc_.lastID() << size;

	CALLBACKS::iterator iter = cbMap_.begin();
	for(; iter != cbMap_.end(); ++iter)
	{
		s << iter->first;
		s.appendBlob(script::Pickler::pickle(iter->second.first.get()));
		s << iter->second.second;
		// 实体迁移必须携带来源 fence，否则恢复后的回调会退化为仅按 callback ID 匹配。
		// Entity migration must retain the source fence or restored callbacks would match by callback ID alone.
		SOURCES::const_iterator sourceItr = cbSources_.find(iter->first);
		const CallbackSourceContext source = sourceItr != cbSources_.end() ?
			sourceItr->second : CallbackSourceContext();
		s << source.componentTypeMask << source.componentID << source.sessionEpoch;
	}
}

template<>
inline void CallbackMgr<PyObjectPtr>::installCallbacks(const SavedCallbacks& saved)
{
	cbSources_.clear();
	idAlloc_.lastID(saved.lastID);
	for (const auto& entry : saved.entries)
	{
		PyObjectPtr callback(entry.pickle.empty() ? nullptr : script::Pickler::unpickle(entry.pickle),
			PyObjectPtr::STEAL_REF);
		if (!callback || entry.id == 0)
		{
			ERROR_MSG(fmt::format("CallbackMgr::installCallbacks: pyCallback({}) error!\n", entry.id));
			continue;
		}

		cbMap_.emplace(entry.id, std::make_pair(std::move(callback), entry.timeout));
		cbSources_[entry.id] = entry.source;
		if (nextTimeout_ == 0 || entry.timeout < nextTimeout_)
			nextTimeout_ = entry.timeout;
	}
}

template<>
inline void CallbackMgr<PyObjectPtr>::createFromStream(KBEngine::MemoryStream& s)
{
	installCallbacks(readCallbacks(s));
}

template<>
inline void CallbackMgr<PyObject*>::finalise()
{
	std::map< CALLBACK_ID, std::pair< PyObject*, uint64 > >::iterator iter = cbMap_.begin();
	for(; iter!= cbMap_.end(); ++iter)
	{
		Py_DECREF(iter->second.first);
	}

	cbMap_.clear();
}	

template<>
inline bool CallbackMgr<PyObject*>::processTimeout(CALLBACK_ID cbID, PyObject* callback)
{
	PyObject* pystr = PyObject_Str(callback);
	const char* ccattr = PyUnicode_AsUTF8AndSize(callback, NULL);
	Py_DECREF(pystr);

	INFO_MSG(fmt::format("CallbackMgr::processTimeout: callbackID:{}, callback({}) timeout!\n", cbID,
		ccattr));

	Py_DECREF(callback);
	return true;
}

typedef CallbackMgr<PyObjectPtr> PY_CALLBACKMGR;

}

#endif // KBE_CALLBACKMGR_H
