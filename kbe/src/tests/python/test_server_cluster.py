"""保留 CTest 的脚本入口，实际进程管理由发布包中的公共控制器负责。"""

from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools"))

from server.runtime.isolated_cluster import (
    ERROR_PATTERN, all_run_logs, main, read_text, run_cluster, select_interfaces_port,
)


if __name__ == "__main__":
    sys.exit(main())
