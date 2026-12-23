"""为网络基线启动一个空 Space。"""

import KBEngine


def onInit(isReload):
    """显式提供引擎入口，避免基线因缺少回调产生 Python 异常。"""
    pass


def onBaseAppReady(isBootstrap):
    if isBootstrap:
        KBEngine.createEntityLocally("Space", {}).createCellEntityInNewSpace(None)


def onReadyForLogin(isBootstrap):
    # 登录必须等到 Space cell 可用，否则首批客户端会把资产启动竞态计入连接结果。
    ready = "performanceSpace" in KBEngine.globalData
    return 1.0 if ready else 0.0


def onReadyForShutDown():
    return True
