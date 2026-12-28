group("EntityComponent", entityApps);
checkedCallback("onTimer", 2);

group("Entities", entityApps);
method("has_key", {has_key});
method("keys", {empty});
method("values", {empty});
method("items", {empty});
method("get", {get});
readOnly("garbages");

group("KBEngine", {"baseapp", "cellapp"});
method("kbassert", {});
method("publish", {empty});
method("getCustomCfg", {getCustomCfg});
method("scriptLogType", {scriptLogType});
method("getResFullPath", {getResFullPath});
method("hasRes", {hasRes});
method("open", {openEncoded});
method("listPathRes", {listPathRes});
method("matchPath", {matchPath});
method("getWatcher", {getWatcher});
method("getWatcherDir", {getWatcherDir});
method("debugTracing", {empty});
method("addWatcher", {addWatcher});
method("delWatcher", {delWatcher});

group("EntityCall", entityApps);
method("getComponent", {getComponent});
readOnly("id");

group("EntityGarbages", entityApps);
method("has_key", {has_key});
method("keys", {empty});
method("values", {empty});
method("items", {empty});
method("get", {get});

group("KBEngine", {"baseapp", "cellapp", "dbmgr", "interfaces", "loginapp", "logger"});
method("registerReadFileDescriptor", {});
method("registerWriteFileDescriptor", {});
method("deregisterReadFileDescriptor", {});
method("deregisterWriteFileDescriptor", {});
method("registerReadDataFileDescriptor", {registerReadDataFileDescriptor});
method("deregisterReadDataFileDescriptor", {deregisterReadDataFileDescriptor});
method("registerAcceptFileDescriptor", {registerAcceptFileDescriptor});
method("deregisterAcceptFileDescriptor", {deregisterAcceptFileDescriptor});
method("writeFileDescriptor", {writeFileDescriptor});

group("FixedArray", entityApps);
method("append", {append});
method("count", {count});
method("extend", {extend});
method("index", {index});
method("insert", {insert});
method("pop", {pop});
method("remove", {remove});
method("clear", {empty});

group("FixedDict", entityApps);
method("has_key", {mapHasKey});
method("keys", {empty});
method("values", {empty});
method("items", {empty});

group("Map", allApps);
method("has_key", {mapHasKey});
method("keys", {empty});
method("values", {empty});
method("items", {empty});
method("update", {update});
method("get", {mapGet});
method("clear", {empty});
method("pop", {mapPop});

group("MemoryStream", allApps);
method("append", {streamAppend});
method("pop", {streamPop});
method("bytes", {empty});
method("rpos", {empty, rpos});
method("wpos", {empty, wpos});
method("fill", {fill});

group("KBEngine", entityApps);
method("MemoryStream", {empty});

group("KBEngine", allApps);
method("genUUID64", {empty});
method("urlopen", {urlopen});

group("VolatileInfo", entityApps);
writable("position");
writable("yaw");
writable("pitch");
writable("roll");
writable("optimized");
