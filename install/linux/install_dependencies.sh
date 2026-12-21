#!/bin/sh
set -eu

SCRIPT_DIR="$(CDPATH='' cd "$(dirname "$0")" && pwd)"

if [ "${KBE_SKIP_SYSTEM_DEPS:-0}" = "1" ]; then
    echo "[INFO] 已跳过系统依赖安装，将仅执行依赖验证。"
    exit 0
fi

for package_manager in apt-get dnf yum zypper pacman apk; do
    if command -v "$package_manager" >/dev/null 2>&1; then
        exec sh "$SCRIPT_DIR/$package_manager.sh"
    fi
done

echo "[ERROR] 不支持当前 Linux 包管理器，请手动安装构建依赖后设置 KBE_SKIP_SYSTEM_DEPS=1。" >&2
exit 1
