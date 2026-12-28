group("KBEngine", {"bots"});
method("addBots", {addBots, addBotsTick});
method("scriptLogType", {scriptLogType});

group("ClientObject", {"bots"});
inherits("ClientObjectBase");
method("stageMeasuredPosition", {stageMeasuredPosition});
method("reloginForTest", {empty});
method("sendMeasuredPosition", {sendMeasuredPosition});
method("watchMeasuredPosition", {watchMeasuredPosition});
method("readMeasuredPositions", {empty});

group("PyBots", {"bots"});
method("has_key", {has_key});
method("keys", {empty});
method("values", {empty});
method("items", {empty});
method("get", {get});
