"""Verify automatic splitting through real CellApp load reports and layout transactions."""

from time import sleep

from space_layout_runtime import require, wait_for
from space_split_runtime import space_command


def verify_automatic_split(cells, owner, repository, endpoint, environment):
    source = owner["cid"]
    space = owner["space"]
    actor = owner["id"]
    origin = cells[source]
    command = space_command(repository, endpoint, environment, space)
    before = command("show")
    require(before["state"] == "active" and len(before["cells"]) == 1
            and before["cells"][0]["cellapp"] == source and before["splitAttempt"] == 0,
            f"默认布局未在原 CellApp 上完成登记：{before}")

    # 两批静止实体验证真实迁移，不把布局已发布当成实体已经分流。
    positions = [(x, 1., float(z)) for x in (-150., 150.) for z in range(-16, 16)]
    npcs = origin.evaluate(
        f"[KBEngine.createEntity('NPC', {space}, pos, (0., 0., 0.), {{}}).id for pos in {positions!r}]"
    )
    # 覆盖负载持续判定和至少一次决策周期；仅有空闲 CellApp 和可切的实体分布不应触发扩容。
    sleep(10)
    after = command("show")
    require(after["state"] == "active" and after["cells"] == before["cells"] and after["splitAttempt"] == 0,
            f"低负载时不应尝试拆分：{after}")

    pressure = f"""
from time import perf_counter
_balance_type = type(KBEngine.entities[{actor}])
_balance_local_timer = _balance_type.__dict__.get('onTimer')
_balance_original_timer = getattr(_balance_type, 'onTimer', None)
def _balance_pressure(self, timer_id, user_arg):
    if self.id == {actor} and user_arg == 480621:
        until = perf_counter() + 0.062
        while perf_counter() < until:
            pass
    elif _balance_original_timer is not None:
        _balance_original_timer(self, timer_id, user_arg)
_balance_type.onTimer = _balance_pressure
_balance_timer = KBEngine.entities[{actor}].addTimer(0.1, 0.1, 480621)
"""
    restore = f"""
if {actor} in KBEngine.entities:
    KBEngine.entities[{actor}].delTimer(_balance_timer)
if _balance_local_timer is None:
    del _balance_type.onTimer
else:
    _balance_type.onTimer = _balance_local_timer
"""
    try:
        origin.evaluate(f"exec({pressure!r})")

        def layout():
            local = origin.evaluate(f"KBEngine.getSpaceLayout({space})")
            return command("show") if local and local["state"] == "active" else None

        split = wait_for(
            "自动切分并完成迁移",
            layout,
            lambda result: result is not None and len(result["cells"]) == 2
            and result["splitState"] == "active" and result["migrationState"] == "complete",
            timeout=75,
        )
    finally:
        origin.evaluate(f"exec({restore!r}) if '_balance_timer' in globals() else None")

    real_by_app = {
        cid: console.evaluate(
            f"[eid for eid in {npcs!r} if eid in KBEngine.entities and KBEngine.entities[eid].isReal() "
            f"and KBEngine.entities[eid].spaceID == {space}]"
        )
        for cid, console in cells.items()
    }
    hosts = {cid for cid, ids in real_by_app.items() if ids}
    require(source in hosts and hosts == {entry["cellapp"] for entry in split["cells"]},
            f"自动切分未分流 Real：{real_by_app}")
    require(sorted(eid for ids in real_by_app.values() for eid in ids) == sorted(npcs),
            "自动切分出现重复或丢失的 Real 实体")
    require(origin.evaluate(f"KBEngine.entities[{actor}].isReal()"),
            "自动切分不应迁走 Space 管理实体")
    print(f"DEMO_AUTO_SPLIT_PASS space={space} real_by_cellapp="
          f"{ {cid: len(ids) for cid, ids in real_by_app.items()} }", flush=True)
    return {"layout": split, "real_by_cellapp": {cid: len(ids) for cid, ids in real_by_app.items()}}
