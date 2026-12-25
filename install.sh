#!/bin/sh
set -eu

ROOT="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
PREFIX="${M4_MONITOR_PREFIX:-$HOME/.local/bin}"
C3C="${M4_MONITOR_C3C:-c3c}"

if ! command -v "$C3C" >/dev/null 2>&1; then
    echo "m4-monitor: c3c not found in PATH (set M4_MONITOR_C3C or install c3c 0.8.7)" >&2
    exit 1
fi

EXTRA_ARGS=""
if [ "$(uname -s)" = "Darwin" ]; then
    EXTRA_ARGS="-z -framework -z IOKit -z -framework -z CoreFoundation -z -framework -z SystemConfiguration"
fi

cd "$ROOT"
# shellcheck disable=SC2086
"$C3C" test $EXTRA_ARGS
# shellcheck disable=SC2086
"$C3C" build $EXTRA_ARGS

./build/m4-monitor --version

mkdir -p "$PREFIX"
TMP="$PREFIX/.m4-monitor.tmp.$$"
cp ./build/m4-monitor "$TMP"
chmod 755 "$TMP"
mv -f "$TMP" "$PREFIX/m4-monitor"
echo "Installed $PREFIX/m4-monitor"
