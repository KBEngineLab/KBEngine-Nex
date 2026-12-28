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

require_command() {
    command -v "$1" >/dev/null 2>&1 || error "Required tool not found: $1"
}

ensure_xcode_command_line_tools() {
    command -v xcode-select >/dev/null 2>&1 || error "xcode-select not found. Install Xcode Command Line Tools first."
    if ! xcode-select -p >/dev/null 2>&1; then
        echo "[INFO] Run xcode-select --install, then rerun this script after installation." >&2
        exit 1
    fi

    require_command xcrun
    xcrun --find clang >/dev/null 2>&1 || error "Xcode Command Line Tools is missing clang."
    xcrun --find clang++ >/dev/null 2>&1 || error "Xcode Command Line Tools is missing clang++."
}

install_brew_dependency() {
    kbe_brew_formula="$1"
    if brew list --formula "$kbe_brew_formula" >/dev/null 2>&1; then
        echo "[INFO] $kbe_brew_formula is already installed."
        return
    fi

    echo "[INFO] Installing $kbe_brew_formula via Homebrew."
    brew install "$kbe_brew_formula"
}

install_system_dependencies() {
    require_command brew

    echo "[INFO] Checking host tools for KBEngine and vcpkg."
    # vcpkg-make loads autoconf-archive macros through aclocal; autoconf/automake alone cannot build jemalloc.
    for kbe_system_formula in cmake ninja autoconf autoconf-archive automake libtool pkg-config bison flex m4 perl libtirpc; do
        install_brew_dependency "$kbe_system_formula"
    done
}

configure_homebrew_environment() {
    if ! command -v brew >/dev/null 2>&1; then
        return
    fi

    # Some Homebrew build tools are keg-only; prepend them so vcpkg does not select older system tools.
    for kbe_environment_formula in bison flex libtool m4 perl; do
        if kbe_formula_prefix="$(brew --prefix "$kbe_environment_formula" 2>/dev/null)"; then
            export PATH="$kbe_formula_prefix/bin:$PATH"
        fi
    done

    if kbe_formula_prefix="$(brew --prefix libtirpc 2>/dev/null)"; then
        export PKG_CONFIG_PATH="$kbe_formula_prefix/lib/pkgconfig:${PKG_CONFIG_PATH:-}"
        export CPPFLAGS="-I$kbe_formula_prefix/include ${CPPFLAGS:-}"
        export LDFLAGS="-L$kbe_formula_prefix/lib ${LDFLAGS:-}"
    fi

}

verify_system_dependencies() {
    for kbe_required_tool in git curl zip unzip tar patch file cmake ninja pkg-config make autoconf automake glibtoolize bison flex m4 perl; do
        require_command "$kbe_required_tool"
    done

    pkg-config --exists libtirpc || error "pkg-config cannot find the Homebrew installation of libtirpc."
}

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
    require_command git
    require_command cmake
    mirror="$VCPKG_ROOT/downloads/mirror-macos"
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
    ensure_checkout "$mirror" https://gitcode.com/KBEngineLab/kbe-vcpkg-proxy-v2-macos.git \
        83f582bdc74bd1a92a08bd3dbef447f45437b991 --depth=1

    # Restore missing files without overwriting edits or copying untracked files.
    git -C "$mirror" ls-files --deleted -z | git -C "$mirror" checkout-index --stdin -z
    git -C "$mirror" diff --exit-code --stat HEAD ||
        error "The mirror at $mirror has local changes. Move it aside and retry."
    expected="$(sed -n 's/^VCPKG_MACOS_SHA=//p' "$VCPKG_ROOT/scripts/vcpkg-tool-metadata.txt")"
    actual="$(shasum -a 512 "$mirror/vcpkg-macos")"
    [ "${actual%% *}" = "$expected" ] || error "SHA512 mismatch for vcpkg-macos at the pinned vcpkg revision."

    mkdir -p "$downloads"
    packages="$(git -C "$mirror" ls-files -- ':!.gitattributes' ':!vcpkg-*')"
    [ -n "$packages" ] || error "The macOS mirror contains no packages."
    printf '%s\n' "$packages" | while IFS= read -r name; do
        cmake -E copy_if_different "$mirror/$name" "$downloads"
    done
    # Intel and Apple Silicon share the same universal binary.
    cmake -E copy_if_different "$mirror/vcpkg-macos" "$VCPKG_ROOT/vcpkg"
    chmod +x "$VCPKG_ROOT/vcpkg"
    echo "[INFO] macOS mirror ready: $downloads (vcpkg-macos)"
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

if [ "$(uname -s)" != "Darwin" ]; then
    error "This script only supports macOS. On Linux, run install_linux.sh."
fi

case "$CONFIGURATION" in
    Debug|Release) ;;
    --prepare-only) ensure_vcpkg; exit 0 ;;
    *) error "Expected Debug, Release or --prepare-only." ;;
esac

ensure_xcode_command_line_tools
if [ "${KBE_SKIP_SYSTEM_DEPS:-0}" != "1" ]; then
    if ! command -v brew >/dev/null 2>&1; then
        error "Homebrew not found. Follow the instructions at https://brew.sh/ and retry."
    fi
    install_system_dependencies
else
    echo "[INFO] Skipping Homebrew installation. Checking existing dependencies."
fi

configure_homebrew_environment
verify_system_dependencies
ensure_vcpkg
export X_VCPKG_ASSET_SOURCES='clear;x-block-origin'

CMAKE_COMMAND="$(command -v cmake)"
cmake_meets_minimum_version "$CMAKE_COMMAND" || error "CMake 3.25 or later is required."

cd "$SOURCE_DIR"
"$CMAKE_COMMAND" --fresh --preset macos-ninja
"$CMAKE_COMMAND" --build "$SOURCE_DIR/out/build/macos-ninja" --config "$CONFIGURATION" \
    --target kbe_servers kbe_tests --parallel

echo "[SUCCESS] Task completed."
echo "[OUTPUT] CMake build directory: kbe/src/out/build/macos-ninja"
echo "[OUTPUT] Runtime directory: kbe/bin/server"
if [ -z "${CI:-}" ] && [ -t 0 ] && [ -t 1 ]; then
    printf "Press Enter to exit..."
    IFS= read -r _ || true
fi
