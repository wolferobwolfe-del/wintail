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

# BBS upload archive: 8.3 names, FILE_ID.DIZ, ASCII docs (CR/LF), both builds
VER83=$(echo "$VERSION" | awk -F. '{print $1 $2}')
bbszip="release/LWTAIL$VER83.ZIP"
stage=$(mktemp -d)
mkdir -p "$stage/WIN32" "$stage/WIN64"
for f in LWTAIL.DOC FILE_ID.DIZ; do tr -d '\r' < "bbs/$f" | sed 's/$/\r/' > "$stage/$f"; done
for arch in win32 win64; do
    A=$(echo $arch | tr a-z A-Z)
    for p in tail more less; do cp bin/$arch/$p.exe "$stage/$A/$(echo $p | tr a-z A-Z).EXE"; done
done
printf '%s\r\n' "=============================================" \
    "  TAIL, MORE & LESS for Windows  v$VERSION" \
    "  (C)opyright 2026 by Robert Wolfe &" "  Lone Wolfe Software." \
    "  Program Written by Robert Wolfe" "  <rwolfe@twc.com>" \
    "  Support BBS - <http://brinkbbs.org>" \
    "=============================================" > "$stage/comment.txt"
rm -f "$bbszip"
(cd "$stage" && zip -9 -X -q -D "$OLDPWD/$bbszip" FILE_ID.DIZ LWTAIL.DOC \
    WIN32/TAIL.EXE WIN32/MORE.EXE WIN32/LESS.EXE WIN64/TAIL.EXE WIN64/MORE.EXE WIN64/LESS.EXE)
zip -z "$bbszip" < "$stage/comment.txt" > /dev/null
rm -rf "$stage"
echo "  $bbszip ($(stat -c %s "$bbszip") bytes)  <- BBS upload"
