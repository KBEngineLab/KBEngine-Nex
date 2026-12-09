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
    error "该脚本仅支持 Linux，请在 macOS 上运行 install_macos.sh。"
fi

if [ "$CONFIGURATION" != "Debug" ] && [ "$CONFIGURATION" != "Release" ]; then
    error "配置必须是 Debug 或 Release。"
fi

if ! command -v python3 >/dev/null 2>&1; then
    error "Linux 构建 libpq 需要宿主机 Python 3.7 或更新版本，请先安装 python3。"
fi
kbe_python_version="$(python3 -c 'import sys; print(".".join(map(str, sys.version_info[:3])))' 2>/dev/null)" ||
    error "无法运行宿主机 python3，请检查 Python 安装。"
if ! python3 -c 'import sys; sys.exit(0 if sys.version_info >= (3, 7) else 1)' >/dev/null 2>&1; then
    error "Linux 构建 libpq 需要 Python 3.7 或更新版本，当前版本为 $kbe_python_version。"
fi
echo "[INFO] 宿主机 Python: $kbe_python_version"

if [ "${KBE_SKIP_SYSTEM_DEPS:-0}" != "1" ]; then
    sh "$ROOT_DIR/install/linux/install_dependencies.sh"
else
    echo "[INFO] 已跳过系统依赖安装，将仅执行依赖验证。"
fi
sh "$ROOT_DIR/install/linux/verify_build_dependencies.sh"

prepare_build_tools_dir() {
    if [ -z "${kbe_build_tools:-}" ]; then
        kbe_build_tools="$(mktemp -d "${TMPDIR:-/tmp}/kbe-build-tools.XXXXXX")"
        trap 'rm -rf "$kbe_build_tools"' EXIT
        mkdir "$kbe_build_tools/bin"
        export PATH="$kbe_build_tools/bin:$PATH"
    fi
}

ensure_vcpkg() {
    kbe_vcpkg_repository="${KBE_VCPKG_REPOSITORY:-https://github.com/microsoft/vcpkg.git}"
    kbe_vcpkg_cloned=0

    if [ ! -d "$VCPKG_ROOT/.git" ]; then
        if [ -e "$VCPKG_ROOT" ]; then
            error "$VCPKG_ROOT 已存在但不是 Git 工作区，请移走该目录后重试。"
        fi

        echo "[INFO] 克隆 vcpkg 到 $VCPKG_ROOT"
        git clone "$kbe_vcpkg_repository" "$VCPKG_ROOT"
        kbe_vcpkg_cloned=1
    fi

    # 只在首次克隆时检出指定版本，避免安装脚本覆盖已有 vcpkg 工作区的本地状态。
    # Checkout is limited to the initial clone so an existing vcpkg worktree is never overwritten.
    if [ "$kbe_vcpkg_cloned" -eq 1 ] && [ -n "${KBE_VCPKG_REF:-}" ]; then
        git -C "$VCPKG_ROOT" checkout "$KBE_VCPKG_REF"
    fi

    if [ ! -x "$VCPKG_ROOT/vcpkg" ]; then
        [ -x "$VCPKG_ROOT/bootstrap-vcpkg.sh" ] || error "vcpkg 缺少 bootstrap-vcpkg.sh。"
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

    echo "[WARN] 系统 CMake 版本低于 3.25，正在获取 vcpkg 管理的 CMake。"
    if ! kbe_vcpkg_fetch_output="$("$VCPKG_ROOT/vcpkg" fetch cmake --x-stderr-status)"; then
        error "vcpkg 获取 CMake 失败，请检查网络或 KBE_VCPKG_REPOSITORY 配置。"
    fi
    kbe_fetched_cmake="$(printf '%s\n' "$kbe_vcpkg_fetch_output" | tail -n 1)"
    [ -x "$kbe_fetched_cmake" ] || error "无法获取满足版本要求的 CMake。"
    cmake_meets_minimum_version "$kbe_fetched_cmake" || error "vcpkg 提供的 CMake 版本低于 3.25。"
    CMAKE_COMMAND="$kbe_fetched_cmake"
}

ensure_vcpkg
select_cmake

# CPython 的 vcpkg 移植会重新生成 configure；系统 Autoconf 低于 2.71 时需要使用临时版本。
if ! autoconf --version | awk 'NR == 1 {
    split($NF, version, ".");
    exit !(version[1] > 2 || (version[1] == 2 && version[2] >= 71));
}'; then
    prepare_build_tools_dir
    sh "$ROOT_DIR/install/linux/install_autoconf.sh" \
        "$kbe_build_tools" "${VCPKG_DOWNLOADS:-$VCPKG_ROOT/downloads}"
fi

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
