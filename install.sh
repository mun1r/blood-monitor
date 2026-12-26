#!/bin/sh
set -eu

ROOT="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
PREFIX="${M4_MONITOR_PREFIX:-$HOME/.local/bin}"
CC="${CC:-cc}"

if ! command -v "$CC" >/dev/null 2>&1; then
    echo "m4-monitor: C compiler '$CC' not found (install Xcode Command Line Tools on macOS or gcc/clang on Linux)." >&2
    exit 1
fi

cd "$ROOT"
make CC="$CC" test
make CC="$CC" all

./build/m4-monitor --version

mkdir -p "$PREFIX"
TMP="$PREFIX/.m4-monitor.tmp.$$"
cp ./build/m4-monitor "$TMP"
chmod 755 "$TMP"
mv -f "$TMP" "$PREFIX/m4-monitor"
echo "Installed $PREFIX/m4-monitor"
