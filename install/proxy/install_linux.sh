#!/bin/sh
set -eu

CONFIGURATION="${1:-Release}"
ROOT_DIR="$(CDPATH='' cd "$(dirname "$0")/../.." && pwd)"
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

case "$CONFIGURATION" in
    Debug|Release|--prepare-only) ;;
    *) error "Expected Debug, Release or --prepare-only." ;;
esac

getconf GNU_LIBC_VERSION >/dev/null 2>&1 || error "The Linux mirror requires glibc."
case "$(uname -m)" in
    x86_64) bootstrap=vcpkg-glibc; hash_key=VCPKG_GLIBC_SHA ;;
    aarch64|arm64) bootstrap=vcpkg-glibc-arm64; hash_key=VCPKG_GLIBC_ARM64_SHA ;;
    *) error "The Linux mirror only supports x86_64 and ARM64." ;;
esac

if [ "$CONFIGURATION" != "--prepare-only" ]; then
    if ! command -v python3 >/dev/null 2>&1; then
        error "Building libpq on Linux requires Python 3.7 or later. Install python3 first."
    fi
    kbe_python_version="$(python3 -c 'import sys; print(".".join(map(str, sys.version_info[:3])))' 2>/dev/null)" ||
        error "Cannot run python3. Check your Python installation."
    if ! python3 -c 'import sys; sys.exit(0 if sys.version_info >= (3, 7) else 1)' >/dev/null 2>&1; then
        error "Building libpq on Linux requires Python 3.7 or later. Found $kbe_python_version."
    fi
    echo "[INFO] Host Python: $kbe_python_version"
    sh "$ROOT_DIR/install/linux/install_dependencies.sh"
    sh "$ROOT_DIR/install/linux/verify_build_dependencies.sh"
fi

ensure_checkout() {
    checkout_dir="$1"
    repository="$2"
    revision="$3"
    shift 3
    if [ ! -e "$checkout_dir/.git" ]; then
        [ ! -e "$checkout_dir" ] || error "$checkout_dir is not a Git worktree. Move it aside and retry."
        git init -q "$checkout_dir"
        git -C "$checkout_dir" remote add origin "$repository"
    fi
    # Retry an interrupted fetch, but never switch an existing checkout.
    if head="$(git -C "$checkout_dir" rev-parse --verify --quiet HEAD)"; then
        [ "$head" = "$revision" ] ||
            error "Found $head in $checkout_dir. Check out $revision or move the directory aside and retry."
    else
        [ "$(git -C "$checkout_dir" remote get-url origin)" = "$repository" ] ||
            error "Unexpected origin for the empty worktree at $checkout_dir."
        echo "[INFO] Fetching $repository at $revision"
        git -C "$checkout_dir" fetch --no-tags "$@" origin "$revision"
        git -C "$checkout_dir" checkout -q --detach "$revision"
    fi
}

ensure_vcpkg() {
    command -v git >/dev/null 2>&1 || error "Required tool not found: git"
    command -v cmake >/dev/null 2>&1 || error "Required tool not found: cmake"
    mirror="$VCPKG_ROOT/downloads/mirror-linux"
    downloads="${VCPKG_DOWNLOADS:-$VCPKG_ROOT/downloads}"
    case "$downloads" in
        /*) ;;
        *) error "VCPKG_DOWNLOADS must be an absolute path." ;;
    esac

    # The manifest baseline and overrides need historical ports. Only the mirror can be shallow.
    ensure_checkout "$VCPKG_ROOT" https://gitcode.com/GitHub_Trending/vc/vcpkg.git \
        d7d5eee2611cd25a114e65ac4d148738f206be81
    [ "$(git -C "$VCPKG_ROOT" rev-parse --is-shallow-repository)" = false ] ||
        error "A full vcpkg history is required. Unshallow $VCPKG_ROOT or move it aside and retry."
    git -C "$VCPKG_ROOT" diff --exit-code --stat HEAD ||
        error "The vcpkg checkout at $VCPKG_ROOT has local changes. Move it aside and retry."
    ensure_checkout "$mirror" https://gitcode.com/KBEngineLab/kbe-vcpkg-proxy-v2-linux.git \
        2638956cf7d95b35c545b4ff8e768b96307ee659 --depth=1

    # Restore missing files without overwriting edits or copying untracked files.
    git -C "$mirror" ls-files --deleted -z | git -C "$mirror" checkout-index --stdin -z
    git -C "$mirror" diff --exit-code --stat HEAD ||
        error "The mirror at $mirror has local changes. Move it aside and retry."
    expected="$(sed -n "s/^$hash_key=//p" "$VCPKG_ROOT/scripts/vcpkg-tool-metadata.txt")"
    actual="$(sha512sum "$mirror/$bootstrap")"
    [ "${actual%% *}" = "$expected" ] || error "SHA512 mismatch for $bootstrap at the pinned vcpkg revision."

    mkdir -p "$downloads"
    packages="$(git -C "$mirror" ls-files -- ':!.gitattributes' ':!vcpkg-*')"
    [ -n "$packages" ] || error "The Linux mirror contains no packages."
    printf '%s\n' "$packages" | while IFS= read -r name; do
        cmake -E copy_if_different "$mirror/$name" "$downloads"
    done
    cmake -E copy_if_different "$mirror/$bootstrap" "$VCPKG_ROOT/vcpkg"
    chmod +x "$VCPKG_ROOT/vcpkg"
    echo "[INFO] Linux mirror ready: $downloads ($bootstrap)"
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
        error "Failed to fetch CMake via vcpkg. Check the CMake archive in the Linux mirror."
    fi
    kbe_fetched_cmake="$(printf '%s\n' "$kbe_vcpkg_fetch_output" | tail -n 1)"
    [ -x "$kbe_fetched_cmake" ] || error "The CMake executable from vcpkg is missing or not executable."
    cmake_meets_minimum_version "$kbe_fetched_cmake" || error "The CMake version from vcpkg is older than 3.25."
    CMAKE_COMMAND="$kbe_fetched_cmake"
}

ensure_vcpkg
[ "$CONFIGURATION" != "--prepare-only" ] || exit 0
export X_VCPKG_ASSET_SOURCES='clear;x-block-origin'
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
