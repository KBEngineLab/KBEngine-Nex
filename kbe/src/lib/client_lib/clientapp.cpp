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


#include "clientapp.h"
#include "event.h"
#include "entity.h"
#include "config.h"
#include "common/kbeversion.h"
#include "helper/script_loglevel.h"
#include "pyscript/py_resource.h"
#include "network/channel.h"
#include "network/tcp_packet_sender.h"
#include "network/tcp_packet_receiver.h"
#include "thread/threadpool.h"
#include "entitydef/entity_call.h"
#include "entitydef/entitydef.h"
#include "server/components.h"
#include "server/serverconfig.h"
#include "helper/profile.h"
#include "client_lib/client_interface.h"

#include "../../server/baseapp/baseapp_interface.h"
#include "../../server/loginapp/loginapp_interface.h"

namespace KBEngine{

COMPONENT_TYPE g_componentType = UNKNOWN_COMPONENT_TYPE;
COMPONENT_ID g_componentID = 0;
COMPONENT_ORDER g_componentGlobalOrder = 1;
COMPONENT_ORDER g_componentGroupOrder = 1;
COMPONENT_GUS g_genuuid_sections = -1;

GAME_TIME g_kbetime = 0;

KBE_SINGLETON_INIT(ClientApp);
//-------------------------------------------------------------------------------------
ClientApp::ClientApp(Network::EventDispatcher& dispatcher, 
					 Network::NetworkInterface& ninterface, 
					 COMPONENT_TYPE componentType,
					 COMPONENT_ID componentID):
ClientObjectBase(ninterface, getScriptType()),
TimerHandler(),
Network::ChannelTimeOutHandler(),
scriptBaseTypes_(),
gameTimer_(),
componentType_(componentType),
componentID_(componentID),
dispatcher_(dispatcher),
networkInterface_(ninterface),
pTCPPacketSender_(NULL),
pTCPPacketReceiver_(NULL),
pBlowfishFilter_(NULL),
threadPool_(),
entryScript_(),
state_(C_STATE_INIT)
{
	networkInterface_.pChannelTimeOutHandler(this);
	networkInterface_.pChannelDeregisterHandler(this);

	// 初始化entitycall模块获取channel函数地址
	EntityCall::setFindChannelFunc(std::bind(&ClientApp::findChannelByEntityCall, this,
		std::placeholders::_1));

	KBEngine::Network::MessageHandlers::pMainMessageHandlers = &ClientInterface::messageHandlers;

	Components::getSingleton().initialize(&ninterface, CLIENT_TYPE, g_componentID);
}

//-------------------------------------------------------------------------------------
ClientApp::~ClientApp()
{
	EntityCall::resetCallHooks();
	SAFE_RELEASE(pBlowfishFilter_);
}

//-------------------------------------------------------------------------------------		
void ClientApp::reset(void)
{
	state_ = C_STATE_INIT;

	if(pServerChannel_ && pServerChannel_->pEndPoint())
	{
		pServerChannel_->stopSend();
		networkInterface().dispatcher().deregisterReadFileDescriptor(*pServerChannel_->pEndPoint());
		networkInterface().deregisterChannel(pServerChannel_);
	}

	pServerChannel_->pFilter(NULL);
	pServerChannel_->pPacketSender(NULL);
	pServerChannel_->stopInactivityDetection();

	SAFE_RELEASE(pTCPPacketSender_);
	SAFE_RELEASE(pTCPPacketReceiver_);
	SAFE_RELEASE(pBlowfishFilter_);

	ClientObjectBase::reset();
}

//-------------------------------------------------------------------------------------
int ClientApp::registerPyObjectToScript(const char* attrName, PyObject* pyObj)
{ 
	return getScript().registerToModule(attrName, pyObj); 
}

//-------------------------------------------------------------------------------------
int ClientApp::unregisterPyObjectToScript(const char* attrName)
{ 
	return getScript().unregisterToModule(attrName); 
}

//-------------------------------------------------------------------------------------	
bool ClientApp::initializeBegin()
{
	gameTimer_ = this->dispatcher().addTimer(1000000 / g_kbeConfig.gameUpdateHertz(), this,
							reinterpret_cast<void *>(TIMEOUT_GAME_TICK));

	ProfileVal::setWarningPeriod(stampsPerSecond() / g_kbeConfig.gameUpdateHertz());

	Network::g_extReceiveWindowBytesOverflow = 0;
	Network::g_intReceiveWindowBytesOverflow = 0;
	Network::g_intReceiveWindowMessagesOverflow = 0;
	Network::g_extReceiveWindowMessagesOverflow = 0;
	Network::g_receiveWindowMessagesOverflowCritical = 0;
	return true;
}

//-------------------------------------------------------------------------------------	
bool ClientApp::initializeEnd()
{
	// 所有脚本都加载完毕
	PyObject* pyResult = PyObject_CallMethod(getEntryScript().get(), 
										const_cast<char*>("onInit"), 
										const_cast<char*>("i"), 
										0);

	if(pyResult != NULL)
	{
		Py_DECREF(pyResult);
	}
	else
	{
		SCRIPT_ERROR_CHECK();
		return false;
	}

	if(g_kbeConfig.useLastAccountName())
	{
		EventData_LastAccountInfo eventdata;
		eventdata.name = g_kbeConfig.accountName();
		eventHandler_.fire(&eventdata);
	}

	return true;
}

//-------------------------------------------------------------------------------------		
bool ClientApp::initialize()
{
	if(!threadPool_.isInitialize())
		threadPool_.createThreadPool(1, 1, 4);
	
	if(!initializeBegin())
		return false;

	if(!installPyModules())
		return false;
	
	if(!installEntityDef())
		return false;

	if(!inInitialize())
		return false;

	return initializeEnd();
}


//-------------------------------------------------------------------------------------
bool ClientApp::installEntityDef()
{
	if(!EntityDef::installScript(getScript().getModule()))
		return false;

	// 初始化所有扩展模块
	// assets/scripts/
	if(!EntityDef::initialize(scriptBaseTypes_, g_componentType)){
		return false;
	}

	// 注册一些接口到kbengine
	APPEND_SCRIPT_MODULE_METHOD(getScript().getModule(), publish, __py_getAppPublish, METH_NOARGS, 0)
	APPEND_SCRIPT_FAST_METHOD(getScript().getModule(), fireEvent, __py_fireEvent)
	APPEND_SCRIPT_FAST_METHOD(getScript().getModule(), recordPerformanceLatency, __py_recordPerformanceLatency)
	APPEND_SCRIPT_FAST_METHOD(getScript().getModule(), recordPerformanceTransaction, __py_recordPerformanceTransaction)
	APPEND_SCRIPT_FAST_METHOD(getScript().getModule(), recordPerformanceProbeTimeout, __py_recordPerformanceProbeTimeout)
	APPEND_SCRIPT_FAST_METHOD(getScript().getModule(), recordPerformanceProbeInvalidResponse, __py_recordPerformanceProbeInvalidResponse)
	APPEND_SCRIPT_MODULE_METHOD(getScript().getModule(), player, __py_getPlayer, METH_NOARGS, 0)
	APPEND_SCRIPT_FAST_METHOD(getScript().getModule(), getSpaceData, __py_GetSpaceData)
	APPEND_SCRIPT_FAST_METHOD(getScript().getModule(), callback, __py_callback)
	APPEND_SCRIPT_FAST_METHOD(getScript().getModule(), cancelCallback, __py_cancelCallback)
	APPEND_SCRIPT_FAST_METHOD(getScript().getModule(), getWatcher, __py_getWatcher)
	APPEND_SCRIPT_FAST_METHOD(getScript().getModule(), getWatcherDir, __py_getWatcherDir)
	APPEND_SCRIPT_FAST_METHOD(getScript().getModule(), disconnect, __py_disconnect)
	APPEND_SCRIPT_MODULE_METHOD(getScript().getModule(),	kbassert,			__py_assert,									METH_VARARGS,	0)

	// 获得资源全路径
	APPEND_SCRIPT_FAST_METHOD(getScript().getModule(), getResFullPath, __py_getResFullPath)

	// 是否存在某个资源
	APPEND_SCRIPT_FAST_METHOD(getScript().getModule(), hasRes, __py_hasRes)

	// 打开一个文件
	APPEND_SCRIPT_FAST_METHOD(getScript().getModule(), open, __py_kbeOpen)

	// 列出目录下所有文件
	APPEND_SCRIPT_FAST_METHOD(getScript().getModule(), listPathRes, __py_listPathRes)

	// 匹配相对路径获得全路径
	APPEND_SCRIPT_FAST_METHOD(getScript().getModule(), matchPath, __py_matchPath)
	return true;
}

// Python supplies perf_counter_ns timestamps at the probe boundary; derived clients may aggregate them.
// Python 在探针边界提供 perf_counter_ns 时间戳；派生客户端负责聚合，默认客户端保持无开销空实现。
void ClientApp::recordPythonPerformanceLatency(uint64 startNs, uint64 endNs)
{
	(void)startNs;
	(void)endNs;
}

void ClientApp::recordPythonPerformanceTransaction(
	uint64 requestID,
	uint64 clientStartedNs,
	uint64 baseReceivedNs,
	uint64 cellReceivedNs,
	uint64 baseReturnedNs,
	uint64 clientCompletedNs)
{
	(void)requestID;
	(void)clientStartedNs;
	(void)baseReceivedNs;
	(void)cellReceivedNs;
	(void)baseReturnedNs;
	(void)clientCompletedNs;
}

void ClientApp::recordPythonPerformanceProbeTimeout(uint64 requestID)
{
	(void)requestID;
}

void ClientApp::recordPythonPerformanceProbeInvalidResponse(uint64 requestID)
{
	(void)requestID;
}

PyObject* ClientApp::__py_recordPerformanceLatency(PyObject* self, const script::Args& args)
{
	unsigned long long startNs = 0;
	unsigned long long endNs = 0;
	if (!args.parse(script::sig::recordPerformanceLatency, &startNs, &endNs))
		return nullptr;
	if (endNs < startNs)
	{
		PyErr_SetString(PyExc_ValueError, "recordPerformanceLatency expects end_ns >= start_ns");
		return NULL;
	}
	ClientApp::getSingleton().recordPythonPerformanceLatency(static_cast<uint64>(startNs), static_cast<uint64>(endNs));
	S_Return;
}

PyObject* ClientApp::__py_recordPerformanceTransaction(PyObject* self, const script::Args& args)
{
	unsigned long long requestID = 0;
	unsigned long long clientStartedNs = 0;
	unsigned long long baseReceivedNs = 0;
	unsigned long long cellReceivedNs = 0;
	unsigned long long baseReturnedNs = 0;
	unsigned long long clientCompletedNs = 0;
	if (!args.parse(script::sig::recordPerformanceTransaction, &requestID, &clientStartedNs, &baseReceivedNs,
		&cellReceivedNs, &baseReturnedNs, &clientCompletedNs))
		return nullptr;
	ClientApp::getSingleton().recordPythonPerformanceTransaction(
		static_cast<uint64>(requestID),
		static_cast<uint64>(clientStartedNs),
		static_cast<uint64>(baseReceivedNs),
		static_cast<uint64>(cellReceivedNs),
		static_cast<uint64>(baseReturnedNs),
		static_cast<uint64>(clientCompletedNs));
	S_Return;
}

PyObject* ClientApp::__py_recordPerformanceProbeTimeout(PyObject* self, const script::Args& args)
{
	unsigned long long requestID = 0;
	if (!args.parse(script::sig::recordPerformanceProbeTimeout, &requestID))
		return NULL;
	ClientApp::getSingleton().recordPythonPerformanceProbeTimeout(static_cast<uint64>(requestID));
	S_Return;
}

PyObject* ClientApp::__py_recordPerformanceProbeInvalidResponse(PyObject* self, const script::Args& args)
{
	unsigned long long requestID = 0;
	if (!args.parse(script::sig::recordPerformanceProbeInvalidResponse, &requestID))
		return NULL;
	ClientApp::getSingleton().recordPythonPerformanceProbeInvalidResponse(static_cast<uint64>(requestID));
	S_Return;
}

//-------------------------------------------------------------------------------------
void ClientApp::registerScript(PyTypeObject* pto)
{
	scriptBaseTypes_.push_back(pto);
}

//-------------------------------------------------------------------------------------
bool ClientApp::uninstallPyScript()
{
	unregisterPyObjectToScript("entities");
	return uninstallPyModules() && EntityDef::uninstallScript();
}

//-------------------------------------------------------------------------------------
bool ClientApp::installPyModules()
{
	registerScript(client::Entity::getScriptType());
	onInstallPyModules();

	// 注册设置脚本输出类型
	APPEND_SCRIPT_FAST_METHOD(getScript().getModule(), scriptLogType, __py_setScriptLogType)
	if(PyModule_AddIntConstant(this->getScript().getModule(), "LOG_TYPE_NORMAL", log4cxx::ScriptLevel::SCRIPT_INT))
	{
		ERROR_MSG( "ClientApp::installPyModules: Unable to set KBEngine.LOG_TYPE_NORMAL.\n");
	}

	if(PyModule_AddIntConstant(this->getScript().getModule(), "LOG_TYPE_INFO", log4cxx::ScriptLevel::SCRIPT_INFO))
	{
		ERROR_MSG( "ClientApp::installPyModules: Unable to set KBEngine.LOG_TYPE_INFO.\n");
	}

	if(PyModule_AddIntConstant(this->getScript().getModule(), "LOG_TYPE_ERR", log4cxx::ScriptLevel::SCRIPT_ERR))
	{
		ERROR_MSG( "ClientApp::installPyModules: Unable to set KBEngine.LOG_TYPE_ERR.\n");
	}

	if(PyModule_AddIntConstant(this->getScript().getModule(), "LOG_TYPE_DBG", log4cxx::ScriptLevel::SCRIPT_DBG))
	{
		ERROR_MSG( "ClientApp::installPyModules: Unable to set KBEngine.LOG_TYPE_DBG.\n");
	}

	if(PyModule_AddIntConstant(this->getScript().getModule(), "LOG_TYPE_WAR", log4cxx::ScriptLevel::SCRIPT_WAR))
	{
		ERROR_MSG( "ClientApp::installPyModules: Unable to set KBEngine.LOG_TYPE_WAR.\n");
	}

	registerPyObjectToScript("entities", pEntities_);

	// 安装入口模块
	PyObject *entryScriptFileName = PyUnicode_FromString(g_kbeConfig.entryScriptFile());
	if(entryScriptFileName != NULL)
	{
		entryScript_ = PyImport_Import(entryScriptFileName);

		if (PyErr_Occurred())
		{
			INFO_MSG(fmt::format("EntityApp::installPyModules: importing scripts/client/{}.py...\n",
				g_kbeConfig.entryScriptFile()));

			PyErr_PrintEx(0);
		}

		S_RELEASE(entryScriptFileName);

		if(entryScript_.get() == NULL)
		{
			return false;
		}
	}

	return true;
}

//-------------------------------------------------------------------------------------
bool ClientApp::uninstallPyModules()
{
	return true;
}

//-------------------------------------------------------------------------------------		
void ClientApp::finalise(void)
{
	// 结束通知脚本
	PyObject* pyResult = PyObject_CallMethod(getEntryScript().get(), 
										const_cast<char*>("onFinish"),
										const_cast<char*>(""));

	if(pyResult != NULL)
	{
		Py_DECREF(pyResult);
	}
	else
	{
		SCRIPT_ERROR_CHECK();
	}

	finaliseClientResources();
}

//-------------------------------------------------------------------------------------
void ClientApp::finaliseClientResources()
{
	if(pServerChannel_ && pServerChannel_->pEndPoint())
	{
		pServerChannel_->stopSend();
		networkInterface().dispatcher().deregisterReadFileDescriptor(*pServerChannel_->pEndPoint());
		networkInterface().deregisterChannel(pServerChannel_);
	}

	pServerChannel_->pPacketSender(NULL);
	SAFE_RELEASE(pTCPPacketSender_);
	SAFE_RELEASE(pTCPPacketReceiver_);
	
	gameTimer_.cancel();
	threadPool_.finalise();
	ClientObjectBase::finalise();
	Network::finalise();

	// uninstallPyScript 会按实际宿主调用 uninstallPyModules，只执行一次类型和模块卸载。
	uninstallPyScript();
}

//-------------------------------------------------------------------------------------		
double ClientApp::gameTimeInSeconds() const
{
	return double(g_kbetime) / 10;
}

//-------------------------------------------------------------------------------------
void ClientApp::handleTimeout(TimerHandle, void * arg)
{
	switch (reinterpret_cast<uintptr>(arg))
	{
		case TIMEOUT_GAME_TICK:
		{
			handleGameTick();
		}
		default:
			break;
	}
}

//-------------------------------------------------------------------------------------
void ClientApp::onServerClosed()
{
	ClientObjectBase::onServerClosed();
	state_ = C_STATE_INIT;
}

//-------------------------------------------------------------------------------------
void ClientApp::handleGameTick()
{
	++g_kbetime;
	threadPool_.onMainThreadTick();
	
	networkInterface().processChannels(KBEngine::Network::MessageHandlers::pMainMessageHandlers);
	tickSend();

	switch(state_)
	{
		case C_STATE_INIT:
			state_ = C_STATE_PLAY;
			break;
		case C_STATE_INITLOGINAPP_CHANNEL:
			state_ = C_STATE_PLAY;
			break;
		case C_STATE_LOGIN:

			state_ = C_STATE_PLAY;

			if(!ClientObjectBase::login())
			{
				WARNING_MSG("ClientApp::handleGameTick: login is failed!\n");
				return;
			}

			break;
		case C_STATE_LOGIN_BASEAPP_CHANNEL:
			{
				state_ = C_STATE_PLAY;

				bool ret = updateChannel(false, "", "", "", 0);
				if(ret)
				{
					// 先握手然后等helloCB之后再进行登录
					Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
					(*pBundle).newMessage(BaseappInterface::hello);
					(*pBundle) << KBEVersion::versionString();
					(*pBundle) << KBEVersion::scriptVersionString();

					if(Network::g_channelExternalEncryptType == 1)
					{
						pBlowfishFilter_ = new Network::BlowfishFilter();
						(*pBundle).appendBlob(pBlowfishFilter_->key());
						pServerChannel_->pFilter(NULL);
					}
					else
					{
						std::string key = "";
						(*pBundle).appendBlob(key);
					}

					pServerChannel_->pEndPoint()->send(pBundle);
					Network::Bundle::reclaimPoolObject(pBundle);
					// ret = ClientObjectBase::loginBaseapp();
				}
			}
			break;
		case C_STATE_LOGIN_BASEAPP:

			state_ = C_STATE_PLAY;

			if(!ClientObjectBase::loginBaseapp())
			{
				WARNING_MSG("ClientApp::handleGameTick: loginBaseapp is failed!\n");
				return;
			}

			break;
		case C_STATE_PLAY:
			break;
		default:
			KBE_ASSERT(false);
			break;
	};
}

//-------------------------------------------------------------------------------------		
bool ClientApp::run(void)
{
	dispatcher_.processUntilBreak();
	return true;
}

//-------------------------------------------------------------------------------------		
int ClientApp::processOnce(bool shouldIdle)
{
	return dispatcher_.processOnce(shouldIdle);
}

//-------------------------------------------------------------------------------------
void ClientApp::onTargetChanged()
{ 
	// 所有脚本都加载完毕
	PyObject* pyResult = PyObject_CallMethod(getEntryScript().get(), 
										const_cast<char*>("onTargetChanged"), 
										const_cast<char*>("i"), 
										targetID_);

	if(pyResult != NULL)
	{
		Py_DECREF(pyResult);
	}
	else
	{
		SCRIPT_ERROR_CHECK();
	}
}

//-------------------------------------------------------------------------------------		
PyObject* ClientApp::__py_getAppPublish(PyObject* self, PyObject* args)
{
	return PyLong_FromLong(g_appPublish);
}

//-------------------------------------------------------------------------------------		
PyObject* ClientApp::__py_getPlayer(PyObject* self, PyObject* args)
{
	client::Entity* pEntity = ClientApp::getSingleton().pPlayer();
	if(pEntity)
	{
		Py_INCREF(pEntity);
		return pEntity;
	}

	S_Return;
}

//-------------------------------------------------------------------------------------		
PyObject* ClientApp::__py_fireEvent(PyObject* self, const script::Args& args)
{
	const char* name;
	const char* data = nullptr;
	if (!args.parse(script::sig::clientFireEvent, &name, &data))
		return nullptr;
	EventData_Script eventdata;
	eventdata.name = name;
	if (data)
		eventdata.datas = data;
	ClientApp::getSingleton().fireEvent(&eventdata);
	Py_RETURN_NONE;
}

//-------------------------------------------------------------------------------------	
PyObject* ClientApp::__py_setScriptLogType(PyObject* self, const script::Args& args)
{
	int type = -1;

	if (!args.parse(script::sig::scriptLogType, &type))
		return nullptr;

	DebugHelper::getSingleton().setScriptMsgType(type);
	S_Return;
}

//-------------------------------------------------------------------------------------	
void ClientApp::shutDown()
{
	INFO_MSG("ClientApp::shutDown: shutting down\n");
	dispatcher_.breakProcessing();
}

//-------------------------------------------------------------------------------------	
void ClientApp::onChannelDeregister(Network::Channel * pChannel)
{
}

//-------------------------------------------------------------------------------------	
void ClientApp::onChannelTimeOut(Network::Channel * pChannel)
{
	INFO_MSG(fmt::format("ClientApp::onChannelTimeOut: "
		"Channel {} timeout!\n", pChannel->c_str()));

	pChannel->condemn("timedout");
	pChannel->destroy();
	Network::Channel::reclaimPoolObject(pChannel);
}

//-------------------------------------------------------------------------------------	
bool ClientApp::updateChannel(bool loginapp, std::string accountName, std::string passwd, 
								   std::string ip, KBEngine::uint32 port)
{
	if(pServerChannel_->pEndPoint())
	{
		pServerChannel_->stopSend();
		networkInterface().dispatcher().deregisterReadFileDescriptor(*pServerChannel_->pEndPoint());
		networkInterface().deregisterChannel(pServerChannel_);
	}

	bool ret = loginapp ? (initLoginappChannel(accountName, passwd, ip, port) != NULL) : (initBaseappChannel() != NULL);
	if(ret)
	{
		if(pTCPPacketReceiver_)
			pTCPPacketReceiver_->pEndPoint(pServerChannel_->pEndPoint());
		else
			pTCPPacketReceiver_ = new Network::TCPPacketReceiver(*pServerChannel_->pEndPoint(), networkInterface());

		if(pTCPPacketSender_)
			pTCPPacketSender_->pEndPoint(pServerChannel_->pEndPoint());
		else
			pTCPPacketSender_ = new Network::TCPPacketSender(*pServerChannel_->pEndPoint(), networkInterface());

		pServerChannel_->pPacketSender(pTCPPacketSender_);
		pServerChannel_->startInactivityDetection(Network::g_channelExternalTimeout, Network::g_channelExternalTimeout / 2.f);

		networkInterface().registerChannel(pServerChannel_);
		networkInterface().dispatcher().registerReadFileDescriptor(*pServerChannel_->pEndPoint(), pTCPPacketReceiver_);
	}

	return ret;
}

//-------------------------------------------------------------------------------------	
bool ClientApp::createAccount(std::string accountName, std::string passwd, std::string datas,
								   std::string ip, KBEngine::uint32 port)
{
	connectedBaseapp_ = false;

	if(canReset_)
		reset();

	clientDatas_ = datas;

	bool ret = updateChannel(true, accountName, passwd, ip, port);
	if(ret)
	{
		ret = ClientObjectBase::createAccount();
	}

	return ret;
}

//-------------------------------------------------------------------------------------	
bool ClientApp::login(std::string accountName, std::string passwd, std::string datas,
								   std::string ip, KBEngine::uint32 port)
{
	connectedBaseapp_ = false;

	if(canReset_)
		reset();

	clientDatas_ = datas;

	bool ret = updateChannel(true, accountName, passwd, ip, port);
	if(ret)
	{
		// 先握手然后等helloCB之后再进行登录
		Network::Bundle* pBundle = Network::Bundle::createPoolObject(OBJECTPOOL_POINT);
		(*pBundle).newMessage(LoginappInterface::hello);
		(*pBundle) << KBEVersion::versionString();
		(*pBundle) << KBEVersion::scriptVersionString();

		if(Network::g_channelExternalEncryptType == 1)
		{
			pBlowfishFilter_ = new Network::BlowfishFilter();
			(*pBundle).appendBlob(pBlowfishFilter_->key());
		}
		else
		{
			std::string key = "";
			(*pBundle).appendBlob(key);
		}

		pServerChannel_->pEndPoint()->send(pBundle);
		Network::Bundle::reclaimPoolObject(pBundle);
		//ret = ClientObjectBase::login();
	}

	return ret;
}

//-------------------------------------------------------------------------------------	
void ClientApp::onHelloCB_(Network::Channel* pChannel, const std::string& verInfo, 
		const std::string& scriptVerInfo, const std::string& protocolMD5, const std::string& entityDefMD5, 
		COMPONENT_TYPE componentType)
{
	if(Network::g_channelExternalEncryptType == 1)
	{
		pServerChannel_->pFilter(pBlowfishFilter_);
		pBlowfishFilter_ = NULL;
	}

	if(componentType == LOGINAPP_TYPE)
	{
		state_ = C_STATE_LOGIN;
	}
	else
	{
		state_ = C_STATE_LOGIN_BASEAPP;
	}
}

//-------------------------------------------------------------------------------------	
void ClientApp::onVersionNotMatch(Network::Channel * pChannel, MemoryStream& s)
{
	ClientObjectBase::onVersionNotMatch(pChannel, s);
}

//-------------------------------------------------------------------------------------	
void ClientApp::onScriptVersionNotMatch(Network::Channel * pChannel, MemoryStream& s)
{
	ClientObjectBase::onScriptVersionNotMatch(pChannel, s);
}

//-------------------------------------------------------------------------------------	
void ClientApp::onLoginSuccessfully(Network::Channel * pChannel, MemoryStream& s)
{
	ClientObjectBase::onLoginSuccessfully(pChannel, s);
	Config::getSingleton().writeAccountName(name_.c_str());

	state_ = C_STATE_LOGIN_BASEAPP_CHANNEL;
}

//-------------------------------------------------------------------------------------	
void ClientApp::onLoginFailed(Network::Channel * pChannel, MemoryStream& s)
{
	ClientObjectBase::onLoginFailed(pChannel, s);
	canReset_ = true;
}

//-------------------------------------------------------------------------------------	
void ClientApp::onLoginBaseappFailed(Network::Channel * pChannel, SERVER_ERROR_CODE failedcode)
{
	ClientObjectBase::onLoginBaseappFailed(pChannel, failedcode);
	canReset_ = true;
}

//-------------------------------------------------------------------------------------	
void ClientApp::onReloginBaseappFailed(Network::Channel * pChannel, SERVER_ERROR_CODE failedcode)
{
	ClientObjectBase::onReloginBaseappFailed(pChannel, failedcode);
	canReset_ = true;
}

//-------------------------------------------------------------------------------------	
void ClientApp::onReloginBaseappSuccessfully(Network::Channel * pChannel, MemoryStream& s)
{
	ClientObjectBase::onReloginBaseappSuccessfully(pChannel, s);
}

//-------------------------------------------------------------------------------------	
void ClientApp::onAddSpaceGeometryMapping(SPACE_ID spaceID, const std::string& respath)
{
}

//-------------------------------------------------------------------------------------
PyObject* ClientApp::__py_getResFullPath(PyObject* self, const script::Args& args)
{
	char* respath = NULL;

	if (!args.parse(script::sig::getResFullPath, &respath))
		return nullptr;

	if (!Resmgr::getSingleton().hasRes(respath))
		return PyUnicode_FromString("");

	std::string fullpath = Resmgr::getSingleton().matchRes(respath);
	return PyUnicode_FromString(fullpath.c_str());
}

//-------------------------------------------------------------------------------------
PyObject* ClientApp::__py_hasRes(PyObject* self, const script::Args& args)
{
	char* respath = NULL;

	if (!args.parse(script::sig::hasRes, &respath))
		return nullptr;

	return PyBool_FromLong(Resmgr::getSingleton().hasRes(respath));
}

//-------------------------------------------------------------------------------------
PyObject* ClientApp::__py_kbeOpen(PyObject* self, const script::Args& args)
{
	return script::openResource<false>(args);
}

//-------------------------------------------------------------------------------------
PyObject* ClientApp::__py_matchPath(PyObject* self, const script::Args& args)
{
	char* respath = NULL;

	if (!args.parse(script::sig::matchPath, &respath))
		return nullptr;

	std::string path = Resmgr::getSingleton().matchPath(respath);
	return PyUnicode_FromStringAndSize(path.c_str(), path.size());
}

//-------------------------------------------------------------------------------------
PyObject* ClientApp::__py_listPathRes(PyObject* self, const script::Args& args)
{
	return script::listPathRes(args);
}
//-------------------------------------------------------------------------------------		
}
