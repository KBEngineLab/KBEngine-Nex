#!/bin/sh
set -eu

CONFIGURATION="${1:-Release}"
ROOT_DIR="$(CDPATH='' cd "$(dirname "$0")/.." && pwd)"
SOURCE_DIR="$ROOT_DIR/kbe/src"
VCPKG_ROOT="$ROOT_DIR/kbe/vcpkg"
export VCPKG_ROOT

error() {
    echo "[ERROR] $*" >&2
    exit 1
}

if [ "$(uname -s)" != "Linux" ]; then
    error "This script only supports Linux. On macOS, run install_macos.sh."
fi

if [ "$CONFIGURATION" != "Debug" ] && [ "$CONFIGURATION" != "Release" ]; then
    error "Configuration must be Debug or Release."
fi

if ! command -v python3 >/dev/null 2>&1; then
    error "Building libpq on Linux requires Python 3.7 or later. Install python3 first."
fi
kbe_python_version="$(python3 -c 'import sys; print(".".join(map(str, sys.version_info[:3])))' 2>/dev/null)" ||
    error "Cannot run python3. Check your Python installation."
if ! python3 -c 'import sys; sys.exit(0 if sys.version_info >= (3, 7) else 1)' >/dev/null 2>&1; then
    error "Building libpq on Linux requires Python 3.7 or later. Found $kbe_python_version."
fi
echo "[INFO] Host Python: $kbe_python_version"

if [ "${KBE_SKIP_SYSTEM_DEPS:-0}" != "1" ]; then
    sh "$ROOT_DIR/install/linux/install_dependencies.sh"
else
    echo "[INFO] Skipping system package installation. Checking existing dependencies."
fi
sh "$ROOT_DIR/install/linux/verify_build_dependencies.sh"

ensure_vcpkg() {
    kbe_vcpkg_repository="${KBE_VCPKG_REPOSITORY:-https://github.com/microsoft/vcpkg.git}"
    kbe_vcpkg_cloned=0

    if [ ! -d "$VCPKG_ROOT/.git" ]; then
        if [ -e "$VCPKG_ROOT" ]; then
            error "$VCPKG_ROOT exists but is not a Git worktree. Move it aside and retry."
        fi

        echo "[INFO] Cloning vcpkg to $VCPKG_ROOT"
        git clone "$kbe_vcpkg_repository" "$VCPKG_ROOT"
        kbe_vcpkg_cloned=1
    fi

    # Checkout is limited to the initial clone so an existing vcpkg worktree is never overwritten.
    if [ "$kbe_vcpkg_cloned" -eq 1 ] && [ -n "${KBE_VCPKG_REF:-}" ]; then
        git -C "$VCPKG_ROOT" checkout "$KBE_VCPKG_REF"
    fi

    if [ ! -x "$VCPKG_ROOT/vcpkg" ]; then
        [ -x "$VCPKG_ROOT/bootstrap-vcpkg.sh" ] || error "bootstrap-vcpkg.sh is missing or not executable."
        "$VCPKG_ROOT/bootstrap-vcpkg.sh"
    fi
}

cmake_meets_minimum_version() {
    kbe_cmake_version="$("$1" --version | awk 'NR == 1 { print $3 }')"
    awk -v version="$kbe_cmake_version" 'BEGIN {
        count = split(version, parts, ".")
        valid = count >= 2 && parts[1] ~ /^[0-9]+$/ && parts[2] ~ /^[0-9]+$/
        supported = parts[1] > 3 || (parts[1] == 3 && parts[2] >= 25)
        exit !(valid && supported)
    }'
}

select_cmake() {
    CMAKE_COMMAND="$(command -v cmake)"
    if cmake_meets_minimum_version "$CMAKE_COMMAND"; then
        return
    fi

    echo "[WARN] System CMake is older than 3.25. Fetching CMake via vcpkg."
    if ! kbe_vcpkg_fetch_output="$("$VCPKG_ROOT/vcpkg" fetch cmake --x-stderr-status)"; then
        error "Failed to fetch CMake via vcpkg. Check your network and KBE_VCPKG_REPOSITORY."
    fi
    kbe_fetched_cmake="$(printf '%s\n' "$kbe_vcpkg_fetch_output" | tail -n 1)"
    [ -x "$kbe_fetched_cmake" ] || error "The CMake executable from vcpkg is missing or not executable."
    cmake_meets_minimum_version "$kbe_fetched_cmake" || error "The CMake version from vcpkg is older than 3.25."
    CMAKE_COMMAND="$kbe_fetched_cmake"
}

ensure_vcpkg
select_cmake

cd "$SOURCE_DIR"
"$CMAKE_COMMAND" --fresh --preset linux-ninja
"$CMAKE_COMMAND" --build "$SOURCE_DIR/out/build/linux-ninja" --config "$CONFIGURATION" \
    --target kbe_servers kbe_tests --parallel

echo "[SUCCESS] Task completed."
echo "[OUTPUT] CMake build directory: kbe/src/out/build/linux-ninja"
echo "[OUTPUT] Runtime directory: kbe/bin/server"
if [ -z "${CI:-}" ] && [ -t 0 ] && [ -t 1 ]; then
    printf "Press Enter to exit..."
    IFS= read -r _ || true
fi
