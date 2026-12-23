"""满足引擎 Logger 回调契约，网络基准不在脚本中处理日志。"""


def onLoggerAppReady():
    """保持 Logger 启动确定性，不增加脚本层工作。"""
    pass


def onReadyForShutDown():
    return True


def onLogWrote(logData):
    return True
