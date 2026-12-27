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

#ifndef KBE_PY_FILE_DESCRIPTOR_H
#define KBE_PY_FILE_DESCRIPTOR_H

#include "common/common.h"
#include "pyscript/scriptobject.h"
#include "common/smartpointer.h"
#include <deque>
#include <map>

namespace KBEngine{
typedef SmartPointer<PyObject> PyObjectPtr;

class PyFileDescriptor : public Network::InputNotificationHandler, public Network::OutputNotificationHandler
{
public:
	PyFileDescriptor(KBESOCKET fd, PyObject* pyCallback, bool write);
	PyFileDescriptor(KBESOCKET fd, PyObject* pyCallback, bool accept, int reserved);
	virtual ~PyFileDescriptor();
	
	/**
		旧 readiness 名称保留用于给迁移中的脚本返回明确错误；实际 IO 必须使用 completion API。
		Legacy readiness names remain only to return explicit migration errors; actual IO must use completion APIs.
	*/
	static PyObject* __py_registerReadFileDescriptor(PyObject* self, PyObject* args);
	static PyObject* __py_registerWriteFileDescriptor(PyObject* self, PyObject* args);
	static PyObject* __py_deregisterReadFileDescriptor(PyObject* self, PyObject* args);
	static PyObject* __py_deregisterWriteFileDescriptor(PyObject* self, PyObject* args);
	static PyObject* __py_registerReadDataFileDescriptor(PyObject* self, const script::Args& args);
	static PyObject* __py_deregisterReadDataFileDescriptor(PyObject* self, const script::Args& args);
	static PyObject* __py_registerAcceptFileDescriptor(PyObject* self, const script::Args& args);
	static PyObject* __py_deregisterAcceptFileDescriptor(PyObject* self, const script::Args& args);
	static PyObject* __py_writeFileDescriptor(PyObject* self, const script::Args& args);
protected:

	virtual int handleInputNotification(KBESOCKET fd);
	virtual int handleOutputNotification(KBESOCKET fd);
	void handleOutputError(KBESOCKET fd, int errorCode) override;
	void recordOutputProgress(size_t bytes) override { completedWriteBytes_ += bytes; }

	void callbackAccept();
	void callback();
	void callbackReadData();
	void callbackWriteComplete(const PyObjectPtr& callback, int bytesWritten, int errorCode);
	bool enqueueWrite(PyObject* pyData, PyObject* pyCallback);
	static int lastErrorCode();

	enum Mode
	{
		MODE_READ_READY = 0,
		MODE_WRITE_READY,
		MODE_ACCEPT,
		MODE_READ_DATA,
		MODE_WRITE_COMPLETION
	};

	void detach();
	void retire();

	class CallbackScope
	{
	public:
		explicit CallbackScope(PyFileDescriptor& owner) : owner_(owner) { ++owner_.callbackDepth_; }
		~CallbackScope();
	private:
		PyFileDescriptor& owner_;
	};

	struct WriteRequest
	{
		WriteRequest(int bytesArg, PyObject* pyCallbackArg);

		int bytes;
		// 写请求持有回调的强引用，确保异步发送结束前临时 Python 对象不会被回收。
		// Each write request owns a strong callback reference so temporary Python objects survive until completion.
		PyObjectPtr pyCallback;
	};

	KBESOCKET fd_;
	PyObjectPtr pyCallback_;

	bool write_;
	Mode mode_;
	bool attached_ = false;
	bool retired_ = false;
	unsigned int callbackDepth_ = 0;
	size_t completedWriteBytes_ = 0;
	std::deque<WriteRequest> writeRequests_;

	// 不同完成语义分别维护所有权，允许同一连接同时注册读数据并提交写请求。
	// Separate ownership maps allow one connection to receive data while independently submitting writes.
	static std::map<KBESOCKET, PyFileDescriptor*> readDataDescriptors_;
	static std::map<KBESOCKET, PyFileDescriptor*> acceptDescriptors_;
	static std::map<KBESOCKET, PyFileDescriptor*> writeCompletionDescriptors_;
};

}

#endif // KBE_PY_FILE_DESCRIPTOR_H
