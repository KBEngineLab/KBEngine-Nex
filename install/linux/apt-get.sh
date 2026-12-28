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
    run_as_root apt-get update
fi
run_as_root env DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
    autoconf autoconf-archive automake build-essential bison bzip2 ca-certificates \
    cmake curl file flex git libbz2-dev libcurl4-openssl-dev libffi-dev \
    libtirpc-dev libtool make m4 ninja-build patch perl pkg-config \
    tar unzip uuid-dev zip zlib1g-dev linux-libc-dev
