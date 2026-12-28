#!/bin/sh
set -eu

run_as_root() {
    if [ "$(id -u)" -eq 0 ]; then "$@"; else sudo "$@"; fi
}

if [ "$(id -u)" -ne 0 ] && ! command -v sudo >/dev/null 2>&1; then
    echo "[ERROR] Installing Linux dependencies requires root access or sudo." >&2
    exit 1
fi

if [ "${KBE_SKIP_PACKAGE_UPDATE:-0}" != "1" ]; then
    run_as_root dnf -y makecache
fi

if grep -qiE '(^ID="?rocky"?|^ID="?almalinux"?|^ID="?rhel"?|^ID="?centos"?)' /etc/os-release; then
    run_as_root dnf install -y dnf-plugins-core
    if grep -qE '^VERSION_ID="?8([.]|")' /etc/os-release; then
        run_as_root dnf config-manager --set-enabled powertools
    else
        run_as_root dnf config-manager --set-enabled crb || true
    fi
fi

run_as_root dnf install -y \
    autoconf autoconf-archive automake bison bzip2-devel ca-certificates cmake \
    curl-devel file flex gcc gcc-c++ git libffi-devel libtool make m4 ninja-build \
    patch perl perl-core perl-IPC-Cmd pkgconf-pkg-config \
    tar unzip libuuid-devel zip zlib-devel kernel-headers libtirpc-devel
