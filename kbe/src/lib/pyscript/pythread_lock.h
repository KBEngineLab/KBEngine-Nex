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

#ifndef KBENGINE_SCRIPT_LOCK_H
#define KBENGINE_SCRIPT_LOCK_H

#include "pyscript/kbe_python.h"
#include <new>
#include <stdexcept>

namespace KBEngine{ namespace script{


class PyThreadStateLock
{
public:
	PyThreadStateLock()
	{
#ifndef KBE_SINGLE_THREADED
		// 引擎只使用主解释器。关闭期间可能无法附加线程，此时禁止继续调用 Python。
		PyInterpreterView* view = PyInterpreterView_FromMain();
		if (!view)
			throw std::bad_alloc();
		token_ = PyThreadState_EnsureFromView(view);
		PyInterpreterView_Close(view);
		if (!token_)
			throw std::runtime_error("Cannot attach to the Python main interpreter");
#endif
	}

	PyThreadStateLock(const PyThreadStateLock&) = delete;
	PyThreadStateLock& operator=(const PyThreadStateLock&) = delete;

	~PyThreadStateLock()
	{
#ifndef KBE_SINGLE_THREADED
		PyThreadState_Release(token_);
#endif
	}
private:
#ifndef KBE_SINGLE_THREADED
	PyThreadStateToken* token_;
#endif
};

}
}

#endif // KBENGINE_SCRIPT_LOCK_H
