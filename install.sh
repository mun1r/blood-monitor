#!/bin/sh
set -eu

ROOT="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
PREFIX="${M4_MONITOR_PREFIX:-$HOME/.local/bin}"
C3C="${M4_MONITOR_C3C:-c3c}"
C3_PIN="0.8.7"

if ! command -v "$C3C" >/dev/null 2>&1; then
    echo "m4-monitor: c3c $C3_PIN not found in PATH." >&2
    echo "Install it from https://github.com/c3lang/c3c/releases/tag/v$C3_PIN" >&2
    echo "  macOS arm64: c3-macos.zip (then: xattr -d com.apple.quarantine c3c)" >&2
    echo "  Linux x64:   c3-linux-static.tar.gz" >&2
    echo "or point M4_MONITOR_C3C at an existing c3c $C3_PIN binary." >&2
    exit 1
fi

C3_VER="$("$C3C" --version 2>/dev/null | sed -n 's/.*Version:[[:space:]]*\([0-9][0-9.]*\).*/\1/p' | head -n 1)"
if [ "$C3_VER" != "$C3_PIN" ]; then
    echo "m4-monitor: need c3c $C3_PIN, found '${C3_VER:-unknown}' ($C3C)." >&2
    echo "C3 is pre-1.0; other versions are not supported. See README." >&2
    exit 1
fi

EXTRA_ARGS=""
if [ "$(uname -s)" = "Darwin" ]; then
    # Align C objects and the final link on one deployment target so
    # ld never warns "built for newer macOS than being linked", while
    # staying runnable on macOS 15/26 as well as macOS 27+.
    HOST_MACOS_MAJOR="$(sw_vers -productVersion 2>/dev/null | cut -d. -f1 || true)"
    MACOSX_DEPLOYMENT_TARGET="${MACOSX_DEPLOYMENT_TARGET:-${HOST_MACOS_MAJOR:-15}.0}"
    export MACOSX_DEPLOYMENT_TARGET
    EXTRA_ARGS="--macos-min-version $MACOSX_DEPLOYMENT_TARGET -z -framework -z IOKit -z -framework -z CoreFoundation -z -framework -z SystemConfiguration"
fi

cd "$ROOT"
sh ./scripts/check-ffi.sh
sh ./scripts/test-c.sh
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
