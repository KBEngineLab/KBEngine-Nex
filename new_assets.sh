#!/bin/sh
set -eu

currPath="$(pwd)"
export KBE_ROOT="$(CDPATH= cd "$(dirname "$0")" && pwd)"

export KBE_RES_PATH="$KBE_ROOT/kbe/res"
export KBE_BIN_PATH="$KBE_ROOT/kbe/bin/server"

echo KBE_ROOT = \"${KBE_ROOT}\"
echo KBE_RES_PATH = \"${KBE_RES_PATH}\"
echo KBE_BIN_PATH = \"${KBE_BIN_PATH}\"

"$KBE_BIN_PATH/kbcmd" --newassets=python --outpath="$currPath/server_assets"
