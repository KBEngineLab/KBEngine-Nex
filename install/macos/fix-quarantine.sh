#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
KBE_DIR="$SCRIPT_DIR/../../kbe"

if [[ ! -d "$KBE_DIR" ]]; then
    echo "[ERROR] Directory not found: $KBE_DIR"
    exit 1
fi

echo "[INFO] Removing the quarantine attribute recursively from $KBE_DIR..."
sudo xattr -rd com.apple.quarantine "$KBE_DIR"

echo "[SUCCESS] Quarantine attribute removed."
