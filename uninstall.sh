#!/bin/sh
# Uninstall blood-monitor: removes the single installed binary.
# Source, toolchain, PATH, and shell profiles are left untouched.
# Override the location with BLOOD_MONITOR_INSTALL_DIR if needed.
set -eu

INSTALL_DIR=${BLOOD_MONITOR_INSTALL_DIR:-"$HOME/.local/bin"}
DEST="$INSTALL_DIR/blood-monitor"

if [ -d "$DEST" ]; then
    echo "uninstall.sh: $DEST adalah direktori, tidak dihapus" >&2
    exit 1
fi
if [ -e "$DEST" ] || [ -L "$DEST" ]; then
    rm -f "$DEST"
    echo "Dihapus: $DEST"
else
    echo "Tidak ada yang dihapus: $DEST tidak ditemukan"
fi
echo "Source di ~/BloodProbe dan toolchain tidak disentuh."
