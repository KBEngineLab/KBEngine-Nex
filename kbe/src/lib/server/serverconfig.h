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
		ServerConfig::getSingleton().loadConfig("../../res/server/KBEngine.xml");
		ENGINE_COMPONENT_INFO& ecinfo = ServerConfig::getSingleton().getCellApp();													
*/
#ifndef KBE_SERVER_CONFIG_H
#define KBE_SERVER_CONFIG_H

#define __LIB_DLLAPI__	

#include "common/common.h"
#if KBE_PLATFORM == PLATFORM_WIN32
#pragma warning (disable : 4996)
#endif

#include <stdio.h>
#include <stdlib.h>
#include <assert.h>
#include <iostream>	
#include <stdarg.h> 
#include "common/singleton.h"
#include "thread/threadmutex.h"
#include "thread/threadguard.h"
#include "xml/xml.h"	

	
namespace KBEngine{
namespace Network
{
class Address;
}

struct Profiles_Config
{
	Profiles_Config():
		open_pyprofile(false),
		open_cprofile(false),
		open_eventprofile(false),
		open_networkprofile(false)
	{
	}

	bool open_pyprofile;
	bool open_cprofile;
	bool open_eventprofile;
	bool open_networkprofile;
};

struct ChannelCommon
{
	float channelInternalTimeout;
	float channelExternalTimeout;
	uint32 extReadBufferSize;
	uint32 extWriteBufferSize;
	uint32 intReadBufferSize;
	uint32 intWriteBufferSize;
	uint32 intReSendInterval;
	uint32 intReSendRetries;
	uint32 extReSendInterval;
	uint32 extReSendRetries;
};

struct EmailServerInfo
{
	std::string smtp_server;
	uint32 smtp_port;
	std::string username;
	std::string password;
	uint8 smtp_auth;
};

struct EmailSendInfo
{
	std::string subject;
	std::string message;
	std::string backlink_success_message, backlink_fail_message, backlink_hello_message;

	uint32 deadline;
};

struct DBMysqlTLSInfo
{
	DBMysqlTLSInfo() :
		enabled(false),
		verifyServerCert(true)
	{
	}

	// TLS默认关闭以保持现有部署兼容；启用后默认验证服务端证书，避免静默降级为不可信连接。
	// TLS stays disabled for existing deployments; once enabled, server certificates are verified by default to avoid silently accepting untrusted connections.
	bool enabled;
	bool verifyServerCert;

	// 客户端证书和私钥必须成对配置，CA路径可以独立用于单向TLS验证。
	// The client certificate and private key form a required pair, while the CA path may be used independently for one-way TLS verification.
	std::string caPath;
	std::string clientCertPath;
	std::string clientKeyPath;
};

struct DBInterfaceInfo
{
	enum DBID_TYPE
	{
		DBID_TYPE_DEFAULT,
		DBID_TYPE_UUID64
	};

	DBInterfaceInfo()
	{
		index = 0;
		isPure = false;
		db_numConnections = 5;
		db_passwordEncrypt = true;
		db_autoIncrementInit = 1;
		db_idType = DBID_TYPE_DEFAULT;

		memset(name, 0, sizeof(name));
		memset(db_type, 0, sizeof(db_type));
		memset(db_ip, 0, sizeof(db_ip));
		memset(db_username, 0, sizeof(db_username));
		memset(db_password, 0, sizeof(db_password));
		memset(db_authSource, 0, sizeof(db_authSource));
		memset(db_replicaSet, 0, sizeof(db_replicaSet));
		memset(db_name, 0, sizeof(db_name));
	}

	int index;
	bool isPure;											// 是否为纯净库（没有引擎创建的实体表）
	char name[MAX_BUF];										// 数据库的接口名称
	char db_type[MAX_BUF];									// 数据库的类别
	uint32 db_port;											// 数据库的端口
	char db_ip[MAX_BUF];									// 数据库的ip地址
	char db_username[MAX_NAME];								// 数据库的用户名
	char db_password[MAX_BUF * 10];							// 数据库的密码
	// MongoDB 认证数据库；为空时使用业务数据库以保持现有配置兼容。
	// MongoDB authentication database; an empty value uses the application database for backward compatibility.
	char db_authSource[MAX_NAME];
	// MongoDB 副本集名称；为空时保持单节点部署行为。
	// MongoDB replica-set name; an empty value preserves standalone deployment behavior.
	char db_replicaSet[MAX_NAME];
	bool db_passwordEncrypt;								// db密码是否是加密的
	char db_name[MAX_NAME];									// 数据库名
	uint16 db_numConnections;								// 数据库最大连接
	// 自增起始值使用数值类型保存，避免未经校验的配置文本进入建表 SQL。
	// Store the initial auto-increment value as a number so unchecked configuration text never reaches schema SQL.
	uint64 db_autoIncrementInit;
	DBID_TYPE db_idType;									// 数据库ID类型: Default(数据库生成) / UUID64(引擎生成)
	std::string db_unicodeString_characterSet;				// 设置数据库字符集
	std::string db_unicodeString_collation;
	// MySQL专属TLS配置由MySQL适配层消费，其他数据库接口保持无感知。
	// MySQL-specific TLS settings are consumed only by the MySQL adapter and remain invisible to other database backends.
	DBMysqlTLSInfo db_mysqlTLS;
};

// 引擎组件信息结构体
typedef struct EngineComponentInfo
{
	EngineComponentInfo()
	{
		tcp_SOMAXCONN = 5;
		notFoundAccountAutoCreate = false;
		account_registration_enable = false;
		account_reset_password_enable = false;
		use_coordinate_system = true;
		account_type = 3;
		debugDBMgr = false;
		enableRawDatabaseCommandBlacklist = false;

		externalAddress[0] = '\0';
		externalTcpPorts_min = 0;
		externalTcpPorts_max = 0;
		externalUdpPorts_min = -1;
		externalUdpPorts_max = -1;

		isOnInitCallPropertysSetMethods = true;
		forceInternalLogin = false;
		bots_transport = "kcp";
		bots_allow_tcp_fallback = true;
		witness_volatile_bytes_per_tick = 512;
		witness_total_bytes_per_tick = 2048;
		witness_global_bytes_per_tick = 1048576;
		witness_global_updates_per_tick = 1024;
		witness_volatile_lod_enabled = true;
		witness_volatile_lod_minimum_view_entities = 32;
		witness_volatile_lod_near_distance = 20.f;
		witness_volatile_lod_medium_distance = 50.f;
		witness_volatile_lod_medium_interval_ticks = 2;
		witness_volatile_lod_far_interval_ticks = 4;
		cellappmgr_space_assignment_max_skew = 2;
		cellappmgr_witness_pending_pressure_weight = 1.f;
		cellappmgr_space_partitioning_enabled = false;
		cellappmgr_space_partitioning_auto_handoff = false;
		cellappmgr_space_partitioning_handoff_margin = 2.f;
		cellappmgr_space_partitioning_preparation_timeout_seconds = 30;
		cellappmgr_space_balance_enabled = false;
		cellappmgr_space_balance_load_threshold = 0.65f;
	}

	~EngineComponentInfo()
	{
	}

	uint32 port;											// 组件的运行后监听的端口
	char ip[MAX_BUF];										// 组件的运行期ip地址

	std::vector< std::string > machine_addresses;			// 配置中给出的所有的machine的地址
	
	char entryScriptFile[MAX_NAME];							// 组件的入口脚本文件
	char dbAccountEntityScriptType[MAX_NAME];				// 数据库帐号脚本类别
	float defaultViewRadius;								// 配置在cellapp节点中的player的view半径大小
	float defaultViewHysteresisArea;						// 配置在cellapp节点中的player的view的滞后范围
	uint16 witness_timeout;									// 观察者默认超时时间(秒)
	const Network::Address* externalAddr;					// 外部地址
	const Network::Address* internalAddr;					// 内部地址
	COMPONENT_ID componentID;

	float ghostDistance;									// ghost区域距离
	uint16 ghostingMaxPerCheck;								// 每秒检查ghost次数
	uint16 ghostUpdateHertz;								// ghost更新hz
	
	bool use_coordinate_system;								// 是否使用坐标系统 如果为false, view, trap, move等功能将不再维护
	bool coordinateSystem_hasY;								// 范围管理器是管理Y轴， 注：有y轴则view、trap等功能有了高度， 但y轴的管理会带来一定的消耗
	uint16 entity_posdir_additional_updates;				// 实体位置停止发生改变后，引擎继续向客户端更新tick次的位置信息，为0则总是更新。
	// 每个 Witness 每 Tick 的位置方向字节预算，0表示不限制。
	uint32 witness_volatile_bytes_per_tick;
	// 每个 Witness 以及整个 CellApp 每 Tick 的总同步预算，0表示不限制。
	uint32 witness_total_bytes_per_tick;
	uint32 witness_global_bytes_per_tick;
	// 每 Tick 允许执行 AOI 序列化的 Witness 数；窗口会轮转，0表示不限制。
	uint32 witness_global_updates_per_tick;
	// 高密度 AOI 仅降低位置/方向刷新频率，结构消息始终实时发送。
	bool witness_volatile_lod_enabled;
	uint32 witness_volatile_lod_minimum_view_entities;
	float witness_volatile_lod_near_distance;
	float witness_volatile_lod_medium_distance;
	uint32 witness_volatile_lod_medium_interval_ticks;
	uint32 witness_volatile_lod_far_interval_ticks;
	// 自动分配的新 Space 在 CellApp 间允许的最大数量差；0关闭。
	uint32 cellappmgr_space_assignment_max_skew;
	// 新 Space 分配时，CellApp Witness pending/active 比例的评分权重；0关闭。
	float cellappmgr_witness_pending_pressure_weight;
	// 旧项目缺省时保持单个 Space 由一个 Cell 承载，不关闭已有显式传送。
	bool cellappmgr_space_partitioning_enabled;
	bool cellappmgr_space_partitioning_auto_handoff;
	float cellappmgr_space_partitioning_handoff_margin;
	uint16 cellappmgr_space_partitioning_preparation_timeout_seconds;
	bool cellappmgr_space_balance_enabled;
	float cellappmgr_space_balance_load_threshold;
	uint16 entity_posdir_updates_type;						// 实体位置更新方式，0：非优化高精度同步, 1:优化同步, 2:智能选择模式
	uint16 entity_posdir_updates_smart_threshold;			// 实体位置更新智能模式下的同屏人数阈值

	bool aliasEntityID;										// 优化EntityID，view范围内小于255个EntityID, 传输到client时使用1字节伪ID 
	bool entitydefAliasID;									// 优化entity属性和方法广播时占用的带宽，entity客户端属性或者客户端不超过255个时， 方法uid和属性uid传输到client时使用1字节别名ID

	char internalInterface[MAX_NAME];						// 内部网卡接口名称
	char externalInterface[MAX_NAME];						// 外部网卡接口名称
	char externalAddress[MAX_NAME];							// 外部IP地址
	// 对外 TCP socket 使用独立端口范围。/ External TCP sockets use an independent port range.
	int32 externalTcpPorts_min;
	int32 externalTcpPorts_max;
	// UDP 使用独立端口范围；-1 表示该组件不创建外部 UDP endpoint。
	// UDP uses an independent port range; -1 means the component does not create an external UDP endpoint.
	int32 externalUdpPorts_min;
	int32 externalUdpPorts_max;

	std::vector<DBInterfaceInfo> dbInterfaceInfos;			// 数据库接口
	bool notFoundAccountAutoCreate;							// 登录合法时游戏数据库找不到游戏账号则自动创建
	bool allowEmptyDigest;									// 是否检查defs-MD5
	bool account_registration_enable;						// 是否开放注册
	bool account_reset_password_enable;						// 是否开放重设密码功能
	bool isShareDB;											// 是否共享数据库

	float archivePeriod;									// entity存储数据库周期
	float backupPeriod;										// entity备份周期
	bool backUpUndefinedProperties;							// entity是否备份未定义属性
	uint16 entityRestoreSize;								// entity restore每tick数量 

	float loadSmoothingBias;								// baseapp负载滤平衡调整值， 
	uint32 login_port;										// 服务器登录端口 目前bots在用
	uint32 login_port_min;									// 服务器登录端口使用指定范围 目前bots在用
	uint32 login_port_max;
	char login_ip[MAX_BUF];									// 服务器登录ip地址

	ENTITY_ID ids_criticallyLowSize;						// id剩余这么多个时向dbmgr申请新的id资源
	ENTITY_ID ids_increasing_range;							// 申请ID时id每次递增范围

	uint32 downloadBitsPerSecondTotal;						// 所有客户端每秒下载带宽总上限
	uint32 downloadBitsPerSecondPerClient;					// 每个客户端每秒的下载带宽

	Profiles_Config profiles;

	uint32 defaultAddBots_totalCount;						// 默认启动进程后自动添加这么多个bots 添加总数量
	float defaultAddBots_tickTime;							// 默认启动进程后自动添加这么多个bots 每次添加所用时间(s)
	uint32 defaultAddBots_tickCount;						// 默认启动进程后自动添加这么多个bots 每次添加数量

	bool forceInternalLogin;								// 对应baseapp的externalAddress的解决方案，当externalAddress强制下发公网IP提供登陆时，
													// 如果局域网内部使用机器人测试也走公网IP和流量可能会不合适，此时可以设置为true，登陆时强制直接使用内网环境
	// Bots 的 LoginApp 链路始终使用 TCP；这里只选择登录成功后的 BaseApp 游戏传输。
	// Bots always use TCP for LoginApp; this selects only the BaseApp gameplay transport after login.
	std::string bots_transport;
	// KCP 建立失败是否允许降级到 TCP；正式纯协议压测应关闭，避免样本混杂。
	// Whether failed KCP setup may fall back to TCP; pure protocol benchmarks disable it to avoid mixed samples.
	bool bots_allow_tcp_fallback;

	std::string bots_account_name_prefix;					// 机器人账号名称的前缀
	uint32 bots_account_name_suffix_inc;					// 机器人账号名称的后缀递增, 0使用随机数递增， 否则按照baseNum填写的数递增
	std::string bots_account_passwd;						// 机器人账号的密码

	uint32 tcp_SOMAXCONN;									// listen监听队列最大值

	int8 encrypt_login;										// 加密登录信息

	uint32 telnet_port;
	std::string telnet_passwd;
	std::string telnet_deflayer;

	uint32 perSecsDestroyEntitySize;						// 每秒销毁entity数量

	uint64 respool_timeout;
	uint32 respool_buffersize;

	uint8 account_type;										// 1: 普通账号, 2: email账号(需要激活), 3: 智能账号(自动识别email， 普通号码等) 
	uint32 accountDefaultFlags;								// 新账号默认标记(ACCOUNT_FLAGS可叠加， 填写时按十进制格式) 
	uint64 accountDefaultDeadline;							// 新账号默认过期时间(秒, 引擎会加上当前时间)
	
	std::string http_cbhost;
	uint16 http_cbport;										// 用户http回调接口，处理认证、密码重置等

	bool debugDBMgr;										// debug模式下可输出读写操作信息

	// 原始数据库命令黑名单默认关闭，避免改变现有项目行为；启用后按数据库类型读取独立策略。
	// The raw database command blacklist defaults to disabled for compatibility and uses a separate policy per backend when enabled.
	bool enableRawDatabaseCommandBlacklist;
	std::map<std::string, std::vector<std::string> > rawDatabaseCommandBlacklist;

	bool isOnInitCallPropertysSetMethods;					// 机器人(bots)专用：在Entity初始化时是否触发属性的set_*事件
} ENGINE_COMPONENT_INFO;

class ServerConfig : public Singleton<ServerConfig>
{
public:
	/**
		脚本层只读的自定义配置项，保留 XML 声明的类型和值，Python 导出层按需转换。
		Read-only script configuration that retains the XML type and value for on-demand Python conversion.
	*/
	struct CustomCfgItem
	{
		std::string name;
		std::string type;
		std::string value;
	};

	ServerConfig();
	~ServerConfig();
	
	bool loadConfig(std::string fileName);
	bool loadStartupConfig(const std::string& defaults, const std::string& project,
		const std::vector<std::string>& overrides);
	void warnAboutManagementAdminToken() const;
	bool matchesManagementAdminToken(const std::string& token) const;
	const std::string& cellRecoveryKey() const { return cellRecoveryKey_; }
	bool cellRecoveryTerminate() const { return cellRecoveryTerminate_; }
	const std::string& credentialEncryptionPublicKeyPath() const { return credentialEncryptionPublicKeyPath_; }
	const std::string& credentialEncryptionPrivateKeyPath() const { return credentialEncryptionPrivateKeyPath_; }
	
	INLINE ENGINE_COMPONENT_INFO& getCellApp(void);
	INLINE ENGINE_COMPONENT_INFO& getBaseApp(void);
	INLINE ENGINE_COMPONENT_INFO& getDBMgr(void);
	INLINE ENGINE_COMPONENT_INFO& getLoginApp(void);
	INLINE ENGINE_COMPONENT_INFO& getCellAppMgr(void);
	INLINE ENGINE_COMPONENT_INFO& getBaseAppMgr(void);
	INLINE ENGINE_COMPONENT_INFO& getKBMachine(void);
	INLINE ENGINE_COMPONENT_INFO& getBots(void);
	INLINE ENGINE_COMPONENT_INFO& getLogger(void);
	INLINE ENGINE_COMPONENT_INFO& getInterfaces(void);

	INLINE ENGINE_COMPONENT_INFO& getComponent(COMPONENT_TYPE componentType);
 	
	INLINE ENGINE_COMPONENT_INFO& getConfig();

 	void updateInfos(bool isPrint, COMPONENT_TYPE componentType, COMPONENT_ID componentID, 
 				const Network::Address& internalAddr, const Network::Address& externalAddr);
 	
	void updateExternalAddress(char* buf);

	INLINE int16 gameUpdateHertz(void) const;
	INLINE float asyncioRepeatOffset(void) const;
	INLINE bool performanceProbesEnabled(void) const;
	INLINE const std::string& managementAdminToken(void) const;

	std::string interfacesAddress(void) const;
	int32 interfacesPortMin(void) const;
	int32 interfacesPortMax(void) const;
	INLINE std::vector< Network::Address > interfacesAddrs(void) const;
	
	const ChannelCommon& channelCommon(){ return channelCommon_; }

	uint32 tcp_SOMAXCONN(COMPONENT_TYPE componentType);

	float shutdowntime(){ return shutdown_time_; }
	float shutdownWaitTickTime(){ return shutdown_waitTickTime_; }

	uint32 tickMaxBufferedLogs() const { return tick_max_buffered_logs_; }
	uint32 tickMaxSyncLogs() const { return tick_max_sync_logs_; }

	INLINE float channelExternalTimeout(void) const;
	INLINE bool isPureDBInterfaceName(const std::string& dbInterfaceName);
	INLINE DBInterfaceInfo* dbInterface(const std::string& name);
	INLINE int dbInterfaceName2dbInterfaceIndex(const std::string& dbInterfaceName);
	INLINE const char* dbInterfaceIndex2dbInterfaceName(size_t dbInterfaceIndex);
	bool enableRawDatabaseCommandBlacklist() const;
	const std::vector<std::string>& rawDatabaseCommandBlacklist(const std::string& dbType) const;
	INLINE const std::map<std::string, CustomCfgItem>& customCfg(void) const { return customCfg_; }

private:
	class StartupConfigXML;
	bool readConfig(const std::string& fileName, StartupConfigXML& xml);
	void _updateEmailInfos();

private:
	ENGINE_COMPONENT_INFO _cellAppInfo;
	ENGINE_COMPONENT_INFO _baseAppInfo;
	ENGINE_COMPONENT_INFO _dbmgrInfo;
	ENGINE_COMPONENT_INFO _loginAppInfo;
	ENGINE_COMPONENT_INFO _cellAppMgrInfo;
	ENGINE_COMPONENT_INFO _baseAppMgrInfo;
	ENGINE_COMPONENT_INFO _kbMachineInfo;
	ENGINE_COMPONENT_INFO _botsInfo;
	ENGINE_COMPONENT_INFO _loggerInfo;
	ENGINE_COMPONENT_INFO _interfacesInfo;
	std::string cellRecoveryKey_;
	bool cellRecoveryTerminate_ = false;
	std::string credentialEncryptionPublicKeyPath_;
	std::string credentialEncryptionPrivateKeyPath_;

public:
	int16 gameUpdateHertz_;
	float asyncioRepeatOffset_;
	bool performanceProbesEnabled_;
	std::string managementAdminToken_;
	uint32 tick_max_buffered_logs_;
	uint32 tick_max_sync_logs_;

	ChannelCommon channelCommon_;

	// 每个客户端每秒占用的最大带宽
	uint32 bitsPerSecondToClient_;		

	std::string interfacesAddress_;
	int32 interfacesPort_min_;
	int32 interfacesPort_max_;
	std::vector< Network::Address > interfacesAddrs_;
	uint32 interfaces_orders_timeout_;

	float shutdown_time_;
	float shutdown_waitTickTime_;

	float callback_timeout_;										// callback默认超时时间(秒)
	float thread_timeout_;											// 默认超时时间(秒)

	uint32 thread_init_create_, thread_pre_create_, thread_max_create_;
	
	EmailServerInfo	emailServerInfo_;
	EmailSendInfo emailAtivationInfo_;
	EmailSendInfo emailResetPasswordInfo_;
	EmailSendInfo emailBindInfo_;

	// 同名配置按默认配置、业务配置的加载顺序覆盖，查询路径保持 O(log n)。
	// Duplicate keys follow default/project load order while lookups remain O(log n).
	std::map<std::string, CustomCfgItem> customCfg_;

};

#define g_kbeSrvConfig ServerConfig::getSingleton()
}


#ifdef CODE_INLINE
#include "serverconfig.inl"
#endif
#endif // KBE_SERVER_CONFIG_H
