import KBEngine


class Avatar(KBEngine.Proxy):
    def __init__(self):
        KBEngine.Proxy.__init__(self)
        self.accountEntity = None
        # 拉开客户端间距，避免其他实体的 AOI 广播干扰连接基准。
        self.cellData["position"] = ((self.id % 1000) * 10000.0, 0.0, (self.id // 1000) * 10000.0)
        self.cellData["direction"] = (0.0, 0.0, 0.0)

    def onClientEnabled(self):
        if self.cell is None:
            KBEngine.globalData["performanceSpace"].loginToSpace(self)

    def createCell(self, spaceCell):
        self.createCellEntity(spaceCell)

    def onClientDeath(self):
        if self.cell is not None:
            self.destroyCellEntity()
        else:
            self._destroyBase()

    def onLoseCell(self):
        self._destroyBase()

    def _destroyBase(self):
        account = self.accountEntity
        self.accountEntity = None
        if account is not None and not account.isDestroyed:
            account.destroy()
        if not self.isDestroyed:
            self.destroy()
