group("KBEngine", {"dbmgr"});
method("executeRawDatabaseCommand", {executeRawDatabaseCommand});

group("KBEngine", {"interfaces"});
method("chargeResponse", {chargeResponse});
method("accountLoginResponse", {accountLoginResponse});
method("createAccountResponse", {createAccountResponse});
method("executeRawDatabaseCommand", {executeRawDatabaseCommand});

group("KBEngine", {"dbmgr", "interfaces", "loginapp", "logger"});
method("MemoryStream", {empty});
method("publish", {empty});
method("getCustomCfg", {getCustomCfg});
method("scriptLogType", {scriptLogType});
method("getResFullPath", {getResFullPath});
method("hasRes", {hasRes});
method("open", {open});
method("listPathRes", {listPathRes});
method("matchPath", {matchPath});
method("debugTracing", {empty});
method("addTimer", {moduleAddTimer});
method("delTimer", {moduleDelTimer});
