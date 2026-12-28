#!/bin/sh
set -eu

SCRIPT_DIR="$(CDPATH='' cd "$(dirname "$0")" && pwd)"

if [ "${KBE_SKIP_SYSTEM_DEPS:-0}" = "1" ]; then
    echo "[INFO] Skipping system package installation. Checking existing dependencies."
    exit 0
fi

for package_manager in apt-get dnf yum zypper pacman apk; do
    if command -v "$package_manager" >/dev/null 2>&1; then
        exec sh "$SCRIPT_DIR/$package_manager.sh"
    fi
done

echo "[ERROR] Unsupported Linux package manager. Install the build dependencies manually and set KBE_SKIP_SYSTEM_DEPS=1." >&2
exit 1
