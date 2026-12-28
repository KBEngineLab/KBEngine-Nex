#!/bin/sh
set -eu

VERSION="${1:?Usage: package_linux.sh VERSION OUTPUT_DIR}"
OUTPUT_DIR="${2:?Usage: package_linux.sh VERSION OUTPUT_DIR}"
PACKAGE_FORMAT="${3:?Usage: package_linux.sh VERSION OUTPUT_DIR deb|rpm|tar.gz [include_tarball]}"
INCLUDE_TARBALL="${4:-false}"
ROOT_DIR="$(CDPATH= cd "$(dirname "$0")/.." && pwd)"
STAGE_ROOT="$(mktemp -d "${TMPDIR:-/tmp}/kbengine-nex-package.XXXXXX")"
PACKAGE_ROOT="$STAGE_ROOT/KBEngine-Nex-$VERSION-linux-x86_64"
KBE_DIR="$PACKAGE_ROOT/kbe"
SERVER_DIR="$KBE_DIR/bin/server"
PYTHON_EXTENSIONS="$KBE_DIR/res/scripts/common/lib-dynload"

error() {
    echo "[ERROR] $*" >&2
    exit 1
}

cleanup() {
    rm -rf "$STAGE_ROOT"
}
trap cleanup EXIT HUP INT TERM

case "$INCLUDE_TARBALL" in
    true|false) ;;
    *) error "include_tarball must be true or false." ;;
esac

case "$VERSION" in
    v[0-9A-Za-z]*)
        version_suffix="${VERSION#v}"
        case "$version_suffix" in
            *[!0-9A-Za-z._-]*) error "The version contains unsupported characters: $VERSION" ;;
        esac
        ;;
    *) error "The version must start with v and contain a valid release identifier: $VERSION" ;;
esac

command -v patchelf >/dev/null 2>&1 || error "patchelf is required to bundle Linux libraries."
case "$PACKAGE_FORMAT" in
    deb|rpm)
        command -v nfpm >/dev/null 2>&1 || error "nfpm is required to build Linux packages."
        ;;
    tar.gz) ;;
    *) error "Unsupported Linux package format: $PACKAGE_FORMAT" ;;
esac
PACKAGE_VERSION="${VERSION#v}"
[ -n "$PACKAGE_VERSION" ] || error "The package version cannot be empty."
[ "$(uname -sm)" = "Linux x86_64" ] || error "This package requires a Linux x86_64 build environment."

mkdir -p "$SERVER_DIR/lib" "$OUTPUT_DIR"

if [ -d "$ROOT_DIR/docs" ]; then
    cp -a "$ROOT_DIR/docs" "$PACKAGE_ROOT/"
fi
for directory in res tools; do
    source_directory="$ROOT_DIR/kbe/$directory"
    if [ -d "$source_directory" ]; then
        cp -a "$source_directory" "$KBE_DIR/"
    fi
done
source_server_dir="$ROOT_DIR/kbe/bin/server"
# Select Linux binaries explicitly to exclude Windows builds and runtime logs.
for binary in machine baseappmgr cellappmgr dbmgr loginapp baseapp cellapp bots logger interfaces kbcmd; do
    readelf -h "$source_server_dir/$binary" >/dev/null ||
        error "Missing or invalid Linux server binary: $source_server_dir/$binary"
    install -m 0755 "$source_server_dir/$binary" "$SERVER_DIR/$binary"
done
install -m 0644 "$source_server_dir/log4j.properties" "$SERVER_DIR/"
for library in "$source_server_dir"/libpython3*.so*; do
    [ -f "$library" ] || error "Missing Linux Python shared library."
    install -m 0644 "$library" "$SERVER_DIR/"
done
if [ -d "$KBE_DIR/res/scripts/common/DLLs" ]; then
    rm -rf "$KBE_DIR/res/scripts/common/DLLs"
fi
set -- "$PYTHON_EXTENSIONS"/*.so
[ -f "$1" ] || error "Missing Linux Python extension modules."

for binary in "$SERVER_DIR"/* "$PYTHON_EXTENSIONS"/*.so; do
    [ -f "$binary" ] || continue
    case "$binary" in *.properties) continue ;; esac
    dependencies="$(LD_LIBRARY_PATH="$SERVER_DIR" ldd "$binary")" ||
        error "Unable to inspect runtime dependencies: $binary"
    if printf '%s\n' "$dependencies" | grep -Fq 'not found'; then
        printf '%s\n' "$dependencies" >&2
        error "Unresolved runtime dependencies: $binary"
    fi
    printf '%s\n' "$dependencies" | awk '/=> \// { print $1, $3 }' >> "$STAGE_ROOT/libraries.txt"
done

# The target system supplies and updates glibc and the ELF loader.
sort -u "$STAGE_ROOT/libraries.txt" > "$STAGE_ROOT/libraries.sorted"
while read -r name library; do
    case "$name" in
        libpython3*.so*|ld-linux*.so.*|libc.so.*|libm.so.*|libdl.so.*|libpthread.so.*|librt.so.*|libresolv.so.*|libutil.so.*|libanl.so.*|libnss_*.so.*)
            continue ;;
    esac
    install -m 0644 "$library" "$SERVER_DIR/lib/$name"
done < "$STAGE_ROOT/libraries.sorted"

# Python loads extensions at runtime, so each module and bundled library needs its own relative search path.
for binary in "$SERVER_DIR"/*; do
    [ -f "$binary" ] || continue
    case "$binary" in *.properties) continue ;; esac
    patchelf --set-rpath '$ORIGIN/lib:$ORIGIN' "$binary"
done
for library in "$SERVER_DIR"/lib/*; do
    [ -f "$library" ] || continue
    patchelf --set-rpath '$ORIGIN' "$library"
done
for module in "$PYTHON_EXTENSIONS"/*.so; do
    patchelf --set-rpath '$ORIGIN/../../../../bin/server/lib:$ORIGIN/../../../../bin/server' "$module"
done

for file in new_assets.sh UPDATE.md README.md GPL-LICENSE.txt LGPL-LICENSE.txt; do
    if [ -f "$ROOT_DIR/$file" ]; then
        cp -a "$ROOT_DIR/$file" "$PACKAGE_ROOT/"
    fi
done

export KBE_PACKAGE_VERSION="$PACKAGE_VERSION"
export KBE_PACKAGE_ROOT="$PACKAGE_ROOT"
case "$PACKAGE_FORMAT" in
    deb|rpm)
        nfpm package --config "$ROOT_DIR/install/nfpm.yaml" \
            --packager "$PACKAGE_FORMAT" \
            --target "$OUTPUT_DIR/KBEngine-Nex-$VERSION-linux-x86_64.$PACKAGE_FORMAT"
        ;;
    tar.gz)
        tar -czf "$OUTPUT_DIR/KBEngine-Nex-$VERSION-linux-x86_64.tar.gz" \
            -C "$STAGE_ROOT" "KBEngine-Nex-$VERSION-linux-x86_64"
        ;;
esac

if [ "$INCLUDE_TARBALL" = "true" ] && [ "$PACKAGE_FORMAT" != "tar.gz" ]; then
    tar -czf "$OUTPUT_DIR/KBEngine-Nex-$VERSION-linux-x86_64.tar.gz" \
        -C "$STAGE_ROOT" "KBEngine-Nex-$VERSION-linux-x86_64"
    echo "[SUCCESS] Linux tarball created in $OUTPUT_DIR"
fi

echo "[SUCCESS] Linux $PACKAGE_FORMAT package created in $OUTPUT_DIR"
