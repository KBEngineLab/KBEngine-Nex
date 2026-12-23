import KBEngine


class Space(KBEngine.Entity):
    def onGetCell(self):
        KBEngine.globalData["performanceSpace"] = self

    def loginToSpace(self, avatarEntityCall):
        avatarEntityCall.createCell(self.cell)

    def onLoseCell(self):
        if "performanceSpace" in KBEngine.globalData:
            del KBEngine.globalData["performanceSpace"]
