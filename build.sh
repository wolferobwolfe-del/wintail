#!/usr/bin/env bash
# build.sh - release build of tail, more and less for Windows (32 + 64-bit)
#
#   ./build.sh            bump build number, build both, make release zips
#   ./build.sh --no-bump  rebuild with the current build number
#
# Needs the MinGW-w64 cross compilers (Debian/Ubuntu:
#   apt install g++-mingw-w64-i686-posix g++-mingw-w64-x86-64-posix zip)
#
# (C)opyright 2026 by Robert Wolfe & Lone Wolfe Software.
# Program Written by Robert Wolfe <rwolfe@twc.com>
# Support BBS - <http://brinkbbs.org>
set -euo pipefail
cd "$(dirname "$0")"

if [ "${1:-}" != "--no-bump" ]; then
    n=$(cat build.num 2>/dev/null || echo 0)
    echo $((n + 1)) > build.num
fi
VERSION=$(sed -n 's/^VERSION *:= *//p' Makefile)
BUILD=$(cat build.num)
echo "Building version $VERSION build $BUILD"

rm -rf obj bin
make -j4 ARCH=win32
make -j4 ARCH=win64

mkdir -p release
for arch in win32 win64; do
    zipname="release/lw-tail-more-less-$VERSION-$arch.zip"
    stage=$(mktemp -d)
    cp bin/$arch/tail.exe bin/$arch/more.exe bin/$arch/less.exe "$stage/"
    sed 's/$/\r/' README.md > "$stage/README.txt"
    rm -f "$zipname"
    (cd "$stage" && zip -9 -q -X "$OLDPWD/$zipname" tail.exe more.exe less.exe README.txt)
    rm -rf "$stage"
    echo "  $zipname ($(stat -c %s "$zipname") bytes)"
done
