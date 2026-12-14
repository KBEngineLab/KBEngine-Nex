#include "common/kbeversion.h"
#include "resmgr/resmgr.h"
#include "server/kbemain.h"

#include "baseapp/baseapp_interface.h"
#define DEFINE_IN_INTERFACE
#include "baseapp/baseapp_interface.h"
#undef DEFINE_IN_INTERFACE
#include "baseappmgr/baseappmgr_interface.h"
#define DEFINE_IN_INTERFACE
#include "baseappmgr/baseappmgr_interface.h"
#undef DEFINE_IN_INTERFACE
#include "cellapp/cellapp_interface.h"
#define DEFINE_IN_INTERFACE
#include "cellapp/cellapp_interface.h"
#undef DEFINE_IN_INTERFACE
#include "cellappmgr/cellappmgr_interface.h"
#define DEFINE_IN_INTERFACE
#include "cellappmgr/cellappmgr_interface.h"
#undef DEFINE_IN_INTERFACE
#include "dbmgr/dbmgr_interface.h"
#define DEFINE_IN_INTERFACE
#include "dbmgr/dbmgr_interface.h"
#undef DEFINE_IN_INTERFACE
#include "loginapp/loginapp_interface.h"
#define DEFINE_IN_INTERFACE
#include "loginapp/loginapp_interface.h"
#undef DEFINE_IN_INTERFACE
#include "machine/machine_interface.h"
#define DEFINE_IN_INTERFACE
#include "machine/machine_interface.h"
#undef DEFINE_IN_INTERFACE
#include "tools/bots/bots_interface.h"
#define DEFINE_IN_INTERFACE
#include "tools/bots/bots_interface.h"
#undef DEFINE_IN_INTERFACE
#include "tools/interfaces/interfaces_interface.h"
#define DEFINE_IN_INTERFACE
#include "tools/interfaces/interfaces_interface.h"
#undef DEFINE_IN_INTERFACE
#include "tools/logger/logger_interface.h"
#define DEFINE_IN_INTERFACE
#include "tools/logger/logger_interface.h"
#undef DEFINE_IN_INTERFACE

namespace {

bool check(bool condition, const char* message)
{
	if (!condition)
		std::fprintf(stderr, "%s\n", message);
	return condition;
}

} // namespace

int main()
{
	using namespace KBEngine;
	// 模拟 BaseApp 启动，并让静态链接器从 server 库拉入组件状态的定义。
	g_componentType = BASEAPP_TYPE;
	auto resources = Resmgr::getSingletonPtr() ? nullptr : std::make_unique<Resmgr>();
	const std::string defaults = "server/kbengine_defaults.xml";
	const std::string project = "sdk_templates/server/python_assets/res/server/kbengine.xml";

	{
		char program[] = "baseapp";
		char* args[] = { program };
		parseLoadConfigCommandArgs(sizeof(args) / sizeof(args[0]), args);
		if (!check(!DebugHelper::logToConsoleEnabled(), "console logging should be disabled by default"))
			return 1;
	}

	{
		ServerConfig config;
		char program[] = "baseapp";
		char fixed[] = "--config=baseapp.externalTcpPort=21000";
		char upper[] = "--config=baseapp.externalTcpPorts_max=21003";
		char addresses[] = "--config=machine.addresses=127.0.0.1, 127.0.0.2";
		char disables[] = "--config=trace_packet.disables=one, two";
		char version[] = "--config=publish.script_version=  test value, with=equals --cid=123  ";
		char blacklist[] = "--config=dbmgr.rawDatabaseCommandBlacklist.enable=true";
		char password[] = "--config=baseapp.telnet_service.password=test-password";
		char adminToken[] = "--config=management.adminToken=test-admin-token";
		char recoveryKey[] = "--config=machine.cellRecoveryKey=test-recovery-key";
		char logToConsole[] = "--log-to-console";
		char* args[] = { program, fixed, upper, addresses, disables, version, blacklist,
			password, adminToken, recoveryKey, logToConsole };
		const auto overrides = parseLoadConfigCommandArgs(sizeof(args) / sizeof(args[0]), args);
		if (!check(config.loadStartupConfig(defaults, project, overrides), "valid overrides were rejected") ||
			!check(DebugHelper::logToConsoleEnabled(), "--log-to-console was not enabled") ||
			!check(overrides.size() == 9, "--log-to-console was treated as a config override") ||
			!check(config.getBaseApp().externalTcpPorts_min == 21000 &&
				config.getBaseApp().externalTcpPorts_max == 21003, "ordered port overrides failed") ||
			!check(config.getKBMachine().machine_addresses == std::vector<std::string>{"127.0.0.1", "127.0.0.2"},
				"machine addresses were not parsed") ||
			!check(Network::g_trace_packet_disables == std::vector<std::string>{"one", "two"},
				"trace list retained inherited entries") ||
			!check(KBEVersion::scriptVersionString() == "test value, with=equals --cid=123",
				"scalar override did not preserve interior characters") ||
			!check(config.enableRawDatabaseCommandBlacklist() && !config.rawDatabaseCommandBlacklist("mysql").empty(),
				"blacklist did not inherit its default rules") ||
			!check(config.getBaseApp().telnet_passwd == "test-password" &&
				config.matchesManagementAdminToken("test-admin-token") &&
				config.cellRecoveryKey() == "test-recovery-key", "credential overrides did not reach the configuration"))
			return 1;
	}

	{
		char program[] = "baseapp";
		char logToConsole[] = "--log-to-console";
		char* args[] = { program, logToConsole };
		g_componentID = 123;
		parseMainCommandArgs(sizeof(args) / sizeof(args[0]), args);
		if (!check(g_componentID == 123, "--log-to-console changed the component ID"))
			return 1;
		DebugHelper::setLogToConsoleEnabled(false);
	}

	{
		ServerConfig config;
		if (!check(config.loadStartupConfig(defaults, project, {
			"baseapp.externalTcpPorts_max=1", "baseapp.externalTcpPort=21000", "trace_packet.disables="
		}), "valid replacements were rejected") ||
			!check(config.getBaseApp().externalTcpPorts_min == 21000 &&
				config.getBaseApp().externalTcpPorts_max == 21000, "later fixed port did not replace both bounds") ||
			!check(Network::g_trace_packet_disables.empty(), "empty override did not clear list"))
			return 1;
	}

	const char* invalid[] = {
		"", "baseapp.unknown=1", "gameUpdateHertz=60oops", "performanceProbes.enabled=invalid",
		"baseapp.externalUdpPort=0", "baseapp.externalTcpPort=65536", "baseapp.externalTcpPorts_max=1",
		"customCfg.foo=1", "trace_packet.disables.item=1"
	};
	for (const char* value : invalid)
	{
		ServerConfig config;
		if (!check(!config.loadStartupConfig(defaults, project, { value }), value))
			return 1;
	}

	return 0;
}
