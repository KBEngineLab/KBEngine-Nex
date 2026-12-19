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

#ifndef KBE_KBEMAIN_H
#define KBE_KBEMAIN_H

#include "helper/memory_helper.h"

#include "serverapp.h"
#include "pyscript/kbe_python.h"
#include "common/common.h"
#include "common/kbekey.h"
#include "common/stringconv.h"
#include "helper/debug_helper.h"
#include "network/event_dispatcher.h"
#include "network/message_handler.h"
#include "network/network_interface.h"
#include "server/components.h"
#include "server/machine_infos.h"
#include "server/id_component_querier.h"
#include "resmgr/resmgr.h"

#if KBE_PLATFORM == PLATFORM_WIN32
#include "helper/crashhandler.h"
#endif

namespace KBEngine{

inline std::string& selectedKBEngineConfig()
{
	static std::string configFile = "server/kbengine.xml";
	return configFile;
}

inline bool fetchCommandArgValue(const std::string& command, const std::string& key, std::string& value)
{
	if(command.find(key) != 0)
		return false;

	value = command.substr(key.size());
	return !value.empty();
}

inline bool isConfigOverrideArg(const std::string& command)
{
	return command == "--config" || command.compare(0, 9, "--config=") == 0;
}

inline std::vector<std::string> parseLoadConfigCommandArgs(int argc, char* argv[])
{
	std::string property;
	std::string location;
	bool logToConsole = false;
	std::vector<std::string> overrides;
	for(int index = 1; index < argc; ++index)
	{
		const std::string command = argv[index];
		std::string value;
		if(command == "--log-to-console")
			logToConsole = true;
		else if(fetchCommandArgValue(command, "--KBE_ROOT=", value))
			setenv("KBE_ROOT", value.c_str(), 1);
		else if(fetchCommandArgValue(command, "--KBE_RES_PATH=", value))
			setenv("KBE_RES_PATH", value.c_str(), 1);
		else if(fetchCommandArgValue(command, "--KBE_BIN_PATH=", value))
			setenv("KBE_BIN_PATH", value.c_str(), 1);
		else if(fetchCommandArgValue(command, "--KBE_VENV_PATH=", value))
			setenv("KBE_VENV_PATH", value.c_str(), 1);
		else if(fetchCommandArgValue(command, "--prop=", value))
			property = strutil::kbe_trim(value);
		else if(fetchCommandArgValue(command, "--location=", value))
			location = strutil::kbe_trim(value);
		else if(isConfigOverrideArg(command))
			overrides.push_back(command.size() > 9 ? command.substr(9) : "");
	}

	DebugHelper::setLogToConsoleEnabled(logToConsole);

	if(!location.empty())
		selectedKBEngineConfig() = location;
	else if(!property.empty())
		selectedKBEngineConfig() = "server/kbengine_" + property + ".xml";

	return overrides;
}

inline void START_MSG(const char * name, uint64 appuid)
{
	MachineInfos machineInfo;
	
	std::string s = (fmt::format("---- {} "
			"Version: {}. "
			"ScriptVersion: {}. "
			"Pythoncore: {}. "
			"Protocol: {}. "
			"ConfigFile: {}. "
			"Config: {} {}. "
			"Built: {} {}. "
			"AppID: {}. "
			"UID: {}. "
			"PID: {} ----\n",
		name, KBEVersion::versionString(), KBEVersion::scriptVersionString(), PY_VERSION,
		Network::MessageHandlers::getDigestStr(), selectedKBEngineConfig(),
		KBE_CONFIG, KBE_ARCH, __TIME__, __DATE__,
		appuid, getUserUID(), getProcessPID()));

	INFO_MSG(s);
	
#if KBE_PLATFORM == PLATFORM_WIN32
	if (!DebugHelper::logToConsoleEnabled())
	{
		printf("%s", s.c_str());
		fflush(stdout);
	}
#endif

	s = (fmt::format("Server {}: {} with {} RAM\n",
		machineInfo.machineName(),
		machineInfo.cpuInfo(),
		machineInfo.memInfo()));

	INFO_MSG(s);

#if KBE_PLATFORM == PLATFORM_WIN32
	if (!DebugHelper::logToConsoleEnabled())
	{
		printf("%s\n", s.c_str());
		fflush(stdout);
	}
#endif

}

inline bool loadConfig(const std::vector<std::string>& overrides = {})
{
	Resmgr::getSingleton().initialize();

	std::string resolvedConfig = Resmgr::getSingleton().matchRes(selectedKBEngineConfig());
	if(resolvedConfig.empty() || access(resolvedConfig.c_str(), 0) != 0)
	{
		printf("[ERROR] config file not found: %s (resolved: %s)\n",
			selectedKBEngineConfig().c_str(), resolvedConfig.c_str());
		return false;
	}

	if (!g_kbeSrvConfig.loadStartupConfig("server/kbengine_defaults.xml", selectedKBEngineConfig(), overrides))
		return false;

	// spacePartitioning必须要要求coordinateSystem开启，这里做一遍显示检查
	if (g_kbeSrvConfig.getCellAppMgr().cellappmgr_space_partitioning_enabled &&
		!g_kbeSrvConfig.getCellApp().use_coordinate_system)
	{
		ERROR_MSG("loadConfig: space partitioning requires cellapp/coordinate_system/enable=true.\n");
		return false;
	}

	return true;
}

inline bool loadConfigFromCommandLine(int argc, char* argv[])
{
	return loadConfig(parseLoadConfigCommandArgs(argc, argv));
}

inline void setEvns()
{
	std::string scomponentGroupOrder = "0";
	std::string scomponentGlobalOrder = "0";
	std::string scomponentID = "0";

	if(g_componentGroupOrder > 0)
	{
		int32 icomponentGroupOrder = g_componentGroupOrder;
		scomponentGroupOrder = KBEngine::StringConv::val2str(icomponentGroupOrder);
	}
	
	if(g_componentGlobalOrder > 0)
	{
		int32 icomponentGlobalOrder = g_componentGlobalOrder;
		scomponentGlobalOrder = KBEngine::StringConv::val2str(icomponentGlobalOrder);
	}

	{
		uint64 v = g_componentID;
		scomponentID = KBEngine::StringConv::val2str(v);
	}

	setenv("KBE_COMPONENTID", scomponentID.c_str(), 1);
	setenv("KBE_BOOTIDX_GLOBAL", scomponentGlobalOrder.c_str(), 1);
	setenv("KBE_BOOTIDX_GROUP", scomponentGroupOrder.c_str(), 1);
}

inline bool checkComponentID(COMPONENT_TYPE componentType)
{
	if (getUserUID() <= 0)
		autoFixUserDigestUID();

	int32 uid = getUserUID();
	if ((componentType == MACHINE_TYPE || componentType == LOGGER_TYPE) && g_componentID == (COMPONENT_ID)-1)
	{
		int macMD5 = getMacMD5();
		
		COMPONENT_ID cid1 = (COMPONENT_ID)uid * COMPONENT_ID_MULTIPLE;
		COMPONENT_ID cid2 = (COMPONENT_ID)macMD5 * 10000;
		COMPONENT_ID cid3 = (COMPONENT_ID)componentType * 100;
		g_componentID = cid1 + cid2 + cid3 + 1;
	}
	else
	{
		if (g_componentID == (COMPONENT_ID)-1)
		{
			IDComponentQuerier cidQuerier;
			if (cidQuerier.good())
			{
				g_componentID = cidQuerier.query(componentType, uid);
				if (g_componentID <= 0)
					return false;
			}
			else
			{
				return false;
			}
		}
	}

	return true;
}

inline bool isAbsoluteCredentialKeyPath(const std::string& path)
{
	if (path.empty())
		return false;

#if KBE_PLATFORM == PLATFORM_WIN32
	const char drive = path[0];
	const bool hasDrive = (drive >= 'A' && drive <= 'Z') || (drive >= 'a' && drive <= 'z');
	return path[0] == '/' || path[0] == '\\' ||
		(hasDrive && path.size() >= 3 && path[1] == ':' && (path[2] == '/' || path[2] == '\\'));
#else
	return path[0] == '/';
#endif
}

inline std::string resolveCredentialKeyPath(const std::string& path)
{
	if (isAbsoluteCredentialKeyPath(path))
		return path;

	std::string projectPath = Resmgr::getSingleton().getPyUserResPath() + path;
	strutil::kbe_replace(projectPath, "\\", "/");
	if (access(projectPath.c_str(), 0) == 0)
		return projectPath;

	return Resmgr::getSingleton().matchRes(path);
}

inline bool validateCredentialKeyPair(const std::string& publicKeyPath, const std::string& privateKeyPath)
{
	KBE_RSA keyPair;
	if (!keyPair.loadPublic(publicKeyPath) || !keyPair.loadPrivate(privateKeyPath))
		return false;

	const std::string challenge = "KBEngine credential key validation";
	std::string encrypted;
	std::string decrypted;
	return keyPair.encrypt(challenge, encrypted) > 0 &&
		keyPair.decrypt(encrypted, decrypted) > 0 && decrypted == challenge;
}

template <class SERVER_APP>
int kbeMainT(int argc, char * argv[], COMPONENT_TYPE componentType, 
			int32 extlisteningPort_min = -1, int32 extlisteningPort_max = -1, const char * extlisteningInterface = "",
			int32 intlisteningPort_min = 0, int32 intlisteningPort_max = 0, const char * intlisteningInterface = "",
			int32 extlisteningUdpPort_min = -1, int32 extlisteningUdpPort_max = -1)
{
	int getuid = getUserUID();

	bool success = checkComponentID(componentType);
	if (!success)
		return -1;

	setEvns();
	startLeakDetection(componentType, g_componentID);

	g_componentType = componentType;
#if KBE_PLATFORM == PLATFORM_WIN32
	// 组件 ID 已确定后刷新 dump 标签，后续崩溃文件可直接定位进程角色。
	// Refresh the dump identity once the component ID is known so artifacts identify the process role.
	KBEngine::exception::installCrashHandler(COMPONENT_NAME_EX(componentType), g_componentID);
#endif
	DebugHelper::initialize(componentType);

	g_kbeSrvConfig.warnAboutManagementAdminToken();

	INFO_MSG( "-----------------------------------------------------------------------------------------\n\n\n");

	const auto& configuredPublicKeyPath = g_kbeSrvConfig.credentialEncryptionPublicKeyPath();
	const auto& configuredPrivateKeyPath = g_kbeSrvConfig.credentialEncryptionPrivateKeyPath();
	const bool hasConfiguredPublicKey = !configuredPublicKeyPath.empty();
	const bool hasConfiguredPrivateKey = !configuredPrivateKeyPath.empty();
	std::string publicKeyPath;
	std::string privateKeyPath;

	if (!hasConfiguredPublicKey || !hasConfiguredPrivateKey)
	{
		ERROR_MSG("credentialEncryption requires non-empty publicKeyPath and privateKeyPath.\n");
		DebugHelper::getSingleton().finalise();
		return -1;
	}

	publicKeyPath = resolveCredentialKeyPath(configuredPublicKeyPath);
	privateKeyPath = resolveCredentialKeyPath(configuredPrivateKeyPath);
	if (!validateCredentialKeyPair(publicKeyPath, privateKeyPath))
	{
		ERROR_MSG(fmt::format("credentialEncryption key files are unreadable or do not match: publicKeyPath={}, privateKeyPath={}.\n",
			publicKeyPath, privateKeyPath));
		DebugHelper::getSingleton().finalise();
		return -1;
	}

	KBEKey kbekey(publicKeyPath, privateKeyPath);

	Resmgr::getSingleton().print();

	Network::EventDispatcher dispatcher;
	DebugHelper::getSingleton().pDispatcher(&dispatcher);

	const ChannelCommon& channelCommon = g_kbeSrvConfig.channelCommon();

	Network::g_SOMAXCONN = g_kbeSrvConfig.tcp_SOMAXCONN(g_componentType);

	Network::NetworkInterface networkInterface(&dispatcher, 
		extlisteningPort_min, extlisteningPort_max, extlisteningInterface, 
		channelCommon.extReadBufferSize, channelCommon.extWriteBufferSize,
		intlisteningPort_min, intlisteningPort_max, intlisteningInterface,
		channelCommon.intReadBufferSize, channelCommon.intWriteBufferSize,
		extlisteningUdpPort_min, extlisteningUdpPort_max);
	
	DebugHelper::getSingleton().pNetworkInterface(&networkInterface);
	if (!networkInterface.good())
	{
		// Listener bind failures are recoverable startup failures. Return before publishing
		// invalid component addresses or constructing an application around unusable sockets.
		// 监听端口绑定失败是可恢复的启动失败；在发布无效组件地址或使用不可用 socket
		// 构造应用之前直接返回，避免 Debug CRT abort 弹窗。
		ERROR_MSG(fmt::format("{}({}) network initialization failed; check configured port ranges and port ownership.\n",
			COMPONENT_NAME_EX(componentType), g_componentID));
		DebugHelper::getSingleton().finalise();
		DebugHelper::getSingleton().pNetworkInterface(NULL);
		return -1;
	}

	g_kbeSrvConfig.updateInfos(true, componentType, g_componentID, 
			networkInterface.intaddr(), networkInterface.extaddr());
	
	if (getuid <= 0)
	{
		WARNING_MSG(fmt::format("invalid UID({}) <= 0, please check UID for environment! automatically set to {}.\n", getuid, getUserUID()));
	}

	Components::getSingleton().initialize(&networkInterface, componentType, g_componentID);
	
	SERVER_APP app(dispatcher, networkInterface, componentType, g_componentID);
	// 先输出进程基础信息，再尝试发现 Logger。组件发现可能因启动顺序等待数秒，
	// 不能让日志面板在这段时间里只有插件生成的 PID 状态而看不到真实进程信息。
	START_MSG(COMPONENT_NAME_EX(componentType), g_componentID);
	Components::getSingleton().findLogger();

	if(!app.initialize())
	{
		ERROR_MSG("app::initialize(): initialization failed!\n");

		Components::getSingleton().finalise();
		app.finalise();

		// 如果还有日志未同步完成， 这里会继续同步完成才结束
		DebugHelper::getSingleton().finalise();

#if KBE_PLATFORM == PLATFORM_WIN32
		// 等待几秒，让用户能够在窗口上看到信息
		Beep(587, 500);
		KBEngine::sleep(5000);
#endif
		return -1;
	}
	
	INFO_MSG(fmt::format("---- {} is running ----\n", COMPONENT_NAME_EX(componentType)));

#if KBE_PLATFORM == PLATFORM_WIN32
	if (!DebugHelper::logToConsoleEnabled())
	{
		printf("[INFO]: %s", (fmt::format("---- {} is running ----\n", COMPONENT_NAME_EX(componentType))).c_str());
		fflush(stdout);
	}
#endif

	const bool runSucceeded = app.run();

	Components::getSingleton().finalise();
	app.finalise();
	INFO_MSG(fmt::format("{}({}) has shut down.\n", COMPONENT_NAME_EX(componentType), g_componentID));

	// 如果还有日志未同步完成， 这里会继续同步完成才结束
	DebugHelper::getSingleton().finalise();
	// run() 的布尔结果与进程退出码含义相反，正常退出统一返回零。
	return runSucceeded ? 0 : 1;
}

inline void parseMainCommandArgs(int argc, char* argv[])
{
	if(argc < 2)
	{
		return;
	}

	bool isSeted = false;
	for(int argIdx=1; argIdx<argc; ++argIdx)
	{
		std::string cmd = argv[argIdx];
		if(isConfigOverrideArg(cmd))
			continue;
		if(cmd == "--log-to-console")
			continue;
		
		std::string findcmd = "--cid=";
		std::string::size_type fi1 = cmd.find(findcmd);
		if(fi1 != std::string::npos)
		{
			cmd.erase(fi1, findcmd.size());
			if(cmd.size() > 0)
			{
				COMPONENT_ID cid = 0;
				try
				{
					StringConv::str2value(cid, cmd.c_str());
					g_componentID = cid;
					isSeted = true;
				}
				catch(...)
				{
					ERROR_MSG("parseCommandArgs: --cid=? invalid, no set! type is uint64\n");
				}
			}

			continue;
		}
		else
		{
			if (!isSeted)
				g_componentID = (COMPONENT_ID)-1;
		}

		findcmd = "--gus=";
		fi1 = cmd.find(findcmd);
		if(fi1 != std::string::npos)
		{
			cmd.erase(fi1, findcmd.size());
			if(cmd.size() > 0)
			{
				int32 gus = 0;
				try
				{
					StringConv::str2value(gus, cmd.c_str());

					KBE_ASSERT(gus <= 65535);
					g_genuuid_sections = gus;
				}
				catch(...)
				{
					ERROR_MSG("parseCommandArgs: --gus=? invalid, no set! type is uint16\n");
				}
			}

			continue;
		}

		findcmd = "--hide=";
		fi1 = cmd.find(findcmd);
		if (fi1 != std::string::npos)
		{
			cmd.erase(fi1, findcmd.size());
			if (cmd.size() > 0)
			{
				int32 hide = 0;
				try
				{
					StringConv::str2value(hide, cmd.c_str());
				}
				catch (...)
				{
					ERROR_MSG("parseCommandArgs: --hide=? invalid, no set! type is int8\n");
				}

				if (hide > 0)
				{
#if KBE_PLATFORM == PLATFORM_WIN32
					ShowWindow(GetConsoleWindow(), SW_HIDE);
#else
#endif
				}
			}

			continue;
		}

		findcmd = "--KBE_ROOT=";
		fi1 = cmd.find(findcmd);
		if (fi1 != std::string::npos)
		{
			cmd.erase(fi1, findcmd.size());
			if (cmd.size() > 0)
			{
				setenv("KBE_ROOT", cmd.c_str(), 1);
			}

			continue;
		}

		findcmd = "--KBE_RES_PATH=";
		fi1 = cmd.find(findcmd);
		if (fi1 != std::string::npos)
		{
			cmd.erase(fi1, findcmd.size());
			if (cmd.size() > 0)
			{
				setenv("KBE_RES_PATH", cmd.c_str(), 1);
			}

			continue;
		}

		findcmd = "--KBE_BIN_PATH=";
		fi1 = cmd.find(findcmd);
		if (fi1 != std::string::npos)
		{
			cmd.erase(fi1, findcmd.size());
			if (cmd.size() > 0)
			{
				setenv("KBE_BIN_PATH", cmd.c_str(), 1);
			}

			continue;
		}
	}
}

#if KBE_PLATFORM == PLATFORM_WIN32
#define KBENGINE_MAIN \
kbeMain(int argc, char* argv[]); \
int main(int argc, char* argv[]) \
{ \
	KBEngine::exception::installCrashHandler("bootstrap", g_componentID); \
	int retcode = -1; \
	THREAD_TRY_EXECUTION; \
	if(!loadConfigFromCommandLine(argc, argv)) return -1; \
	g_componentID = genUUID64(); \
	parseMainCommandArgs(argc, argv); \
	KBEngine::exception::installCrashHandler("bootstrap", g_componentID); \
	retcode = kbeMain(argc, argv); \
	THREAD_HANDLE_CRASH; \
	return retcode; \
} \
int kbeMain
#else
#define KBENGINE_MAIN																									\
kbeMain(int argc, char* argv[]);																						\
int main(int argc, char* argv[])																						\
{																														\
	if(!loadConfigFromCommandLine(argc, argv)) return -1;																\
	g_componentID = genUUID64();																						\
	parseMainCommandArgs(argc, argv);																					\
	return kbeMain(argc, argv);																							\
}																														\
int kbeMain
#endif
}

#endif // KBE_KBEMAIN_H
