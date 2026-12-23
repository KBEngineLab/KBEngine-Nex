"""不创建套接字、定时器或外部 IO 的最小 Interfaces 回调。"""

import KBEngine


def onInterfaceAppReady():
    """保持 Interfaces 可用，但基线不创建额外监听套接字。"""
    pass


def onInterfaceAppShutDown():
    pass


def onRequestCreateAccount(registerName, password, datas):
    KBEngine.createAccountResponse(registerName, registerName, datas, KBEngine.SERVER_SUCCESS)


def onRequestAccountLogin(loginName, password, datas):
    # 登录保留 DBMgr 的密码及账号状态校验，跳过外部平台 IO。
    KBEngine.accountLoginResponse(
        loginName,
        loginName,
        datas,
        KBEngine.SERVER_ERR_LOCAL_PROCESSING,
    )


def onRequestCharge(ordersID, entityDBID, datas):
    KBEngine.chargeResponse(ordersID, datas, KBEngine.SERVER_SUCCESS)
