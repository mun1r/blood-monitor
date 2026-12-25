#!/bin/sh
set -eu

PREFIX="${M4_MONITOR_PREFIX:-$HOME/.local/bin}"
TARGET="$PREFIX/m4-monitor"

if [ -e "$TARGET" ]; then
    rm -f "$TARGET"
    echo "Removed $TARGET"
else
    echo "Not installed at $TARGET"
fi
