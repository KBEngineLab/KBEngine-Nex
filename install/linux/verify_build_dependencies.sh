#!/bin/sh
set -eu

error() {
    echo "[ERROR] $*" >&2
    exit 1
}

require_command() {
    command -v "$1" >/dev/null 2>&1 || error "未找到必需工具: $1"
}

for required_tool in git curl zip unzip tar patch file cmake ninja pkg-config make \
    autoconf automake libtoolize bison flex m4 perl cc c++; do
    require_command "$required_tool"
done

# sigar links the host libtirpc through pkg-config rather than the vcpkg manifest.
pkg-config --exists libtirpc || error "pkg-config 无法找到 libtirpc，请安装对应的开发包。"
