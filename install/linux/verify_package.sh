#!/bin/sh
set -eu

package="${1:?Usage: verify_package.sh PACKAGE.deb or PACKAGE.rpm}"
install_root=/opt/kbengine-nex
server_dir="$install_root/kbe/bin/server"
extensions_dir="$install_root/kbe/res/scripts/common/lib-dynload"

case "$package" in
    *.deb)
        test "$(dpkg-deb --field "$package" Package)" = kbengine-nex
        test "$(dpkg-deb --field "$package" Architecture)" = amd64
        dpkg-deb --field "$package" Depends | grep -F 'libc6 (>= 2.35)'
        apt-get update
        apt-get install -y coreutils
        apt-get install -y "$package"
        dpkg-query --status kbengine-nex
        ;;
    *.rpm)
        test "$(rpm -qp --queryformat '%{NAME} %{ARCH}' "$package")" = 'kbengine-nex x86_64'
        rpm -qp --requires "$package" | grep -F 'glibc >= 2.34'
        dnf install -y diffutils
        dnf install -y "$package"
        rpm -q kbengine-nex
        ;;
    *) echo "[ERROR] Unsupported package format: $package" >&2; exit 1 ;;
esac

for binary in machine baseappmgr cellappmgr dbmgr loginapp baseapp cellapp bots logger interfaces kbcmd; do
    test -x "$server_dir/$binary"
done

# Run the installed entry point from a clean directory to verify the bundled templates.
smoke_dir="$(mktemp -d)"
trap 'rm -rf "$smoke_dir"' EXIT
(
    cd "$smoke_dir"
    sh "$install_root/new_assets.sh"
    template="$install_root/kbe/res/sdk_templates/server/python_assets"
    cmp "$template/entities.xml" server_assets/entities.xml
    cmp "$template/res/server/kbengine.xml" server_assets/res/server/kbengine.xml
)
set -- "$extensions_dir"/*.so
test -f "$1"

# Checking the server binaries alone misses dependencies loaded by Python extensions.
for binary in "$server_dir"/* "$server_dir"/lib/* "$extensions_dir"/*.so; do
    [ -f "$binary" ] || continue
    case "$binary" in *.properties) continue ;; esac
    printf '\n%s\n' "$binary"
    dependencies="$(ldd "$binary")"
    printf '%s\n' "$dependencies"
    if printf '%s\n' "$dependencies" | grep -Fq 'not found'; then
        echo "[ERROR] Unresolved runtime dependencies: $binary" >&2
        exit 1
    fi
done
