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
make CC="$CC" PREFIX="$PREFIX" install
