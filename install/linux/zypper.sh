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
    run_as_root zypper --non-interactive refresh
fi
run_as_root zypper --non-interactive install --no-recommends \
    autoconf autoconf-archive automake bison gcc gcc-c++ cmake curl file flex \
    git libbz2-devel libcurl-devel libffi-devel libtirpc-devel libtool make m4 \
    ninja patch perl pkg-config tar unzip util-linux-devel zip zlib-devel
