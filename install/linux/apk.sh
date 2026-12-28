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
    run_as_root apk update
fi
run_as_root apk add --no-cache \
    autoconf autoconf-archive automake build-base bison bzip2-dev ca-certificates \
    cmake curl-dev file flex git libffi-dev libtirpc-dev libtool linux-headers \
    m4 ninja patch perl pkgconf tar unzip util-linux-dev zip zlib-dev
