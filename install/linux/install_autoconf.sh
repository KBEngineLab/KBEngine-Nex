#!/bin/sh
set -eu

prefix="${1:?Autoconf install prefix is required}"
downloads="${2:?Download cache path is required}"
archive=autoconf-2.71.tar.xz
checksum=f14c83cfebcc9427f2c3cea7258bd90df972d92eb26752da4ddad81c87a0faa4

if [ ! -f "$downloads/$archive" ]; then
    mkdir -p "$downloads"
    download="$(mktemp "$downloads/$archive.XXXXXX")"
    trap 'rm -f "$download"' EXIT
    curl --fail --location --retry 3 --connect-timeout 15 \
        --output "$download" "https://ftp.gnu.org/gnu/autoconf/$archive"
    printf '%s  %s\n' "$checksum" "$download" | sha256sum --check
    mv -f "$download" "$downloads/$archive"
fi
printf '%s  %s\n' "$checksum" "$downloads/$archive" | sha256sum --check

cd "$prefix"
cmake -E tar xf "$downloads/$archive"
cd "$prefix/autoconf-2.71"
./configure --prefix="$prefix"
make
make install
