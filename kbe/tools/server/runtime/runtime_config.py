"""创建隔离的 KBE 配置覆盖层。"""

from __future__ import annotations

import os
import socket
import xml.etree.ElementTree as ET
from pathlib import Path
from typing import Any


def find_server_config(assets_root: Path) -> Path:
    for candidate in (assets_root / "res/server/kbengine.xml", assets_root / "kbengine.xml"):
        if candidate.is_file():
            return candidate
    raise FileNotFoundError(f"assets do not contain kbengine.xml: {assets_root}")


def select_interfaces_port() -> int:
    # 探测所有本地网卡上的端口冲突，实际绑定由随后启动的 Interfaces 完成。
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as reservation:
        reservation.bind(("", 0))
        return reservation.getsockname()[1]


def isolate_interfaces(root: ET.Element) -> None:
    interfaces = root.find("./interfaces")
    if interfaces is None:
        interfaces = ET.SubElement(root, "interfaces")
    port = select_interfaces_port()
    set_xml_value(interfaces, "host", "127.0.0.1")
    set_xml_value(interfaces, "port_min", port)
    set_xml_value(interfaces, "port_max", port)


def create_config_overlay(
    assets_root: Path,
    output_root: Path,
    bots: int,
    tick_time: float = 0.1,
    tick_count: int | None = None,
    external_receive_messages: int | None = None,
    external_receive_bytes: int | None = None,
    external_timeout_seconds: float | None = None,
    reliable_udp_tick_interval_ms: int | None = None,
    reliable_udp_min_rto_ms: int | None = None,
    runtime_log_level: str | None = None,
    server_runtime_log_level: str | None = None,
    bots_account_suffix_start: int | None = None,
    baseapp_external_port_count: int | None = None,
    performance_probes_enabled: bool = False,
    bots_transport: str = "kcp",
    bots_allow_tcp_fallback: bool = True,
    local_cluster: bool = False,
) -> Path:
    """只写入本次运行的 XML 覆盖文件，源资产保持只读。"""
    if bots < 1:
        raise ValueError("bots must be positive")
    if tick_time <= 0:
        raise ValueError("bots tick time must be positive")
    if tick_count is None:
        tick_count = max(1, min(50, bots // 10))
    if tick_count < 1:
        raise ValueError("bots tick count must be positive")

    tree = ET.parse(find_server_config(assets_root))
    root = tree.getroot()
    if local_cluster:
        isolate_interfaces(root)
    performance_probes = root.find("./performanceProbes")
    if performance_probes is None:
        performance_probes = ET.SubElement(root, "performanceProbes")
    # 性能场景必须显式声明是否承担探针成本，避免普通启动意外继承压测配置。
    set_xml_value(performance_probes, "enabled", str(performance_probes_enabled).lower())

    bots_node = root.find("./bots")
    if bots_node is None:
        bots_node = ET.SubElement(root, "bots")
    if bots_transport not in {"kcp", "tcp"}:
        raise ValueError("Bots transport must be 'kcp' or 'tcp'")
    # 协议属于本轮实验契约，必须写入隔离 overlay，不能依赖业务资产中的隐式默认值。
    set_xml_value(bots_node, "transport", bots_transport)
    set_xml_value(bots_node, "allowTcpFallback", str(bots_allow_tcp_fallback).lower())
    default_add = bots_node.find("defaultAddBots")
    if default_add is None:
        default_add = ET.SubElement(bots_node, "defaultAddBots")
    set_xml_value(default_add, "totalCount", bots)
    set_xml_value(default_add, "tickTime", tick_time)
    set_xml_value(default_add, "tickCount", tick_count)
    if bots_account_suffix_start is not None:
        if bots_account_suffix_start < 1:
            raise ValueError("Bots account suffix start must be positive")
        # 账号名还包含唯一 Component ID，因此所有进程可共享同一起始后缀并在后续轮次稳定复用。
        account_infos = bots_node.find("account_infos")
        if account_infos is None:
            account_infos = ET.SubElement(bots_node, "account_infos")
        set_xml_value(account_infos, "account_name_suffix_inc", bots_account_suffix_start)

    if baseapp_external_port_count is not None:
        if not 1 <= baseapp_external_port_count <= 1000:
            raise ValueError("BaseApp external port count must be between 1 and 1000")
        baseapp = root.find("./baseapp")
        if baseapp is None:
            baseapp = ET.SubElement(root, "baseapp")
        # 压测 overlay 与引擎配置统一使用协议明确的 TCP 字段。
        port_min = int(baseapp.findtext("externalTcpPorts_min", "20015"))
        if port_min < 1 or port_min + baseapp_external_port_count - 1 > 65535:
            raise ValueError("BaseApp external TCP port range is invalid")
        set_xml_value(baseapp, "externalTcpPorts_min", port_min)
        set_xml_value(
            baseapp,
            "externalTcpPorts_max",
            port_min + baseapp_external_port_count - 1,
        )

    if (external_receive_messages is not None or external_receive_bytes is not None or
            external_timeout_seconds is not None or reliable_udp_tick_interval_ms is not None or
            reliable_udp_min_rto_ms is not None):
        channel_common = root.find("./channelCommon")
        if channel_common is None:
            channel_common = ET.SubElement(root, "channelCommon")

        if external_timeout_seconds is not None:
            if external_timeout_seconds <= 0:
                raise ValueError("external channel timeout must be positive")
            timeout = channel_common.find("timeout")
            if timeout is None:
                timeout = ET.SubElement(channel_common, "timeout")
            set_xml_value(timeout, "external", external_timeout_seconds)

    if external_receive_messages is not None or external_receive_bytes is not None:
        window_overflow = channel_common.find("windowOverflow")
        if window_overflow is None:
            window_overflow = ET.SubElement(channel_common, "windowOverflow")
        receive = window_overflow.find("receive")
        if receive is None:
            receive = ET.SubElement(window_overflow, "receive")
        if external_receive_messages is not None:
            if external_receive_messages < 1:
                raise ValueError("external receive message limit must be positive")
            messages = receive.find("messages")
            if messages is None:
                messages = ET.SubElement(receive, "messages")
            # critical 只是软告警门槛；若仍保留默认 24，高吞吐 KCP 在未接近外部
            # 硬上限前就会为大量正常突发写 WARNING，反过来放大 Logger 和磁盘 IO。
            set_xml_value(messages, "critical", external_receive_messages)
            set_xml_value(messages, "external", external_receive_messages)
        if external_receive_bytes is not None:
            if external_receive_bytes < 1:
                raise ValueError("external receive byte limit must be positive")
            receive_bytes = receive.find("bytes")
            if receive_bytes is None:
                receive_bytes = ET.SubElement(receive, "bytes")
            set_xml_value(receive_bytes, "external", external_receive_bytes)

    if reliable_udp_tick_interval_ms is not None or reliable_udp_min_rto_ms is not None:
        # ServerConfig 从 channelCommon/reliableUDP 读取 KCP 参数；写入其他同名
        # 节点不会报错但也不会生效，因此必须与引擎配置契约保持一致。
        reliable_udp = channel_common.find("./reliableUDP")
        if reliable_udp is None:
            reliable_udp = ET.SubElement(channel_common, "reliableUDP")
        if reliable_udp_tick_interval_ms is not None:
            if not 1 <= reliable_udp_tick_interval_ms <= 1000:
                raise ValueError("reliable UDP tick interval must be between 1 and 1000 milliseconds")
            set_xml_value(reliable_udp, "tickInterval", reliable_udp_tick_interval_ms)
        if reliable_udp_min_rto_ms is not None:
            if not 1 <= reliable_udp_min_rto_ms <= 60000:
                raise ValueError("reliable UDP minimum RTO must be between 1 and 60000 milliseconds")
            set_xml_value(reliable_udp, "minRTO", reliable_udp_min_rto_ms)

    destination = output_root / "config-overlay/res/server/kbengine.xml"
    destination.parent.mkdir(parents=True, exist_ok=True)
    tree.write(destination, encoding="utf-8", xml_declaration=True)
    if runtime_log_level is not None:
        create_log_config_overlay(
            output_root,
            runtime_log_level,
            server_runtime_log_level or runtime_log_level,
        )
    return destination


def create_log_config_overlay(output_root: Path, bots_level: str, server_level: str) -> None:
    """创建本轮专用 log4cxx 配置，不修改仓库默认值或业务资产。
    性能运行保留警告和错误，同时过滤会反过来形成负载的连接/实体 INFO、DEBUG 日志。
    """
    normalized_bots_level = bots_level.strip().lower()
    normalized_server_level = server_level.strip().lower()
    allowed_levels = {"debug", "info", "warn", "error", "off"}
    if normalized_bots_level not in allowed_levels or normalized_server_level not in allowed_levels:
        raise ValueError(
            f"unsupported runtime log level: bots={bots_level}, server={server_level}"
        )

    resource_root = output_root / "config-overlay/res"
    (resource_root / "log4j.properties").write_text(
        _log4cxx_properties(normalized_bots_level, "bots"),
        encoding="utf-8",
    )
    properties_root = resource_root / "server/log4cxx_properties"
    properties_root.mkdir(parents=True, exist_ok=True)
    for component in (
        "bots",
        "machine",
        "logger",
        "interfaces",
        "dbmgr",
        "baseappmgr",
        "cellappmgr",
        "baseapp",
        "cellapp",
        "loginapp",
    ):
        component_level = normalized_bots_level if component == "bots" else normalized_server_level
        (properties_root / f"{component}.properties").write_text(
            _log4cxx_properties(component_level, component),
            encoding="utf-8",
        )


def _log4cxx_properties(level: str, component: str) -> str:
    if level == "off":
        # 不挂载文件 appender，避免即使没有消息也为每个进程创建日志文件。
        return "log4j.rootLogger=OFF\n"
    component_id = "${KBE_COMPONENTID}"
    return f"""log4j.rootLogger={level}, R
log4j.appender.R=org.apache.log4j.rolling.RollingFileAppender
log4j.appender.R.File=logs/{component}.{component_id}.log
log4j.appender.R.DatePattern='.'yyyy-MM-dd
log4j.appender.R.MaxFileSize=1048576KB
log4j.appender.R.MaxBackupIndex=10
log4j.appender.R.layout=org.apache.log4j.PatternLayout
log4j.appender.R.layout.ConversionPattern=%6p %c [%t] [%d] - %m
"""


def set_xml_value(parent: ET.Element, name: str, value: Any) -> None:
    node = parent.find(name)
    if node is None:
        node = ET.SubElement(parent, name)
    node.text = str(value)


def isolated_environment() -> dict[str, str]:
    # 只让显式配置的场景开关进入子进程，避免继承测试库口令与上次的负载模式。
    return {k: v for k, v in os.environ.items() if not k.startswith("KBE_PERF_") and k != "KBE_TEST_MODE"}


def build_environment(
    repository_root: Path,
    assets_root: Path,
    run_root: Path,
) -> dict[str, str]:
    """构造隔离运行路径，不修改全局环境。"""
    environment = isolated_environment()
    resource_roots = [run_root / "config-overlay/res"]
    resource_roots.extend(
        (
            repository_root / "kbe/res",
            assets_root,
            assets_root / "scripts",
            assets_root / "res",
        )
    )
    environment.update(
        {
            "KBE_ROOT": str(repository_root),
            "KBE_RES_PATH": os.pathsep.join(str(path) for path in resource_roots),
            "KBE_BIN_PATH": str(repository_root / "kbe/bin/server"),
        }
    )
    return environment
