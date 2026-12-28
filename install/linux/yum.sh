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
    run_as_root yum makecache -y
fi
run_as_root yum groupinstall -y "Development Tools"
run_as_root yum install -y \
    autoconf autoconf-archive automake bison bzip2-devel ca-certificates cmake \
    curl-devel file flex git libffi-devel libtool m4 ninja-build patch perl \
    perl-core pkgconfig tar unzip libuuid-devel zip zlib-devel \
    kernel-headers libtirpc-devel
