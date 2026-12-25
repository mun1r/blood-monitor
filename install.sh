#!/bin/sh
# Install blood-monitor: build from source with the pinned Blood
# toolchain, then atomically replace ~/.local/bin/blood-monitor.
# Never touches PATH or shell profiles; if the install dir is not
# on PATH it prints the line to add manually.
#
# Overrides (used by tests / non-standard layouts):
#   BLOOD_MONITOR_TOOLCHAIN   path to the blood binary
#   BLOOD_MONITOR_INSTALL_DIR install directory (default ~/.local/bin)
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROBE_DIR="$SCRIPT_DIR/probe"
TOOLCHAIN=${BLOOD_MONITOR_TOOLCHAIN:-"$HOME/BloodProbe/toolchain/0.0.22/blood"}
if [ ! -x "$TOOLCHAIN" ] && [ -x "$SCRIPT_DIR/toolchain/0.0.22/blood" ]; then
    TOOLCHAIN="$SCRIPT_DIR/toolchain/0.0.22/blood"
fi
INSTALL_DIR=${BLOOD_MONITOR_INSTALL_DIR:-"$HOME/.local/bin"}
DEST="$INSTALL_DIR/blood-monitor"

if [ ! -f "$PROBE_DIR/package.blood" ]; then
    echo "install.sh: $PROBE_DIR/package.blood tidak ditemukan" >&2
    echo "Jalankan install.sh dari folder hasil ekstrak zip blood-monitor." >&2
    exit 1
fi
if [ ! -x "$TOOLCHAIN" ]; then
    echo "install.sh: toolchain Blood tidak ditemukan: $TOOLCHAIN" >&2
    echo "Pasang Blood 0.0.22 di ~/BloodProbe/toolchain/0.0.22 dulu," >&2
    echo "atau set BLOOD_MONITOR_TOOLCHAIN ke path binary blood." >&2
    exit 1
fi
if [ -d "$DEST" ]; then
    echo "install.sh: $DEST adalah direktori, tidak ditimpa" >&2
    exit 1
fi

mkdir -p "$INSTALL_DIR"
BUILD_TMP=$(mktemp -d "${TMPDIR:-/tmp}/blood-monitor-build.XXXXXX")
STAGE="$INSTALL_DIR/.blood-monitor.tmp.$$"
cleanup() {
    rm -rf "$BUILD_TMP"
    rm -f "$STAGE"
}
trap cleanup EXIT INT TERM

echo "Build blood-monitor dari $PROBE_DIR ..."
cd "$PROBE_DIR"
BLOOD_TOOLCHAIN_AUTO=0 "$TOOLCHAIN" pkg fetch
BLOOD_TOOLCHAIN_AUTO=0 "$TOOLCHAIN" check
BLOOD_TOOLCHAIN_AUTO=0 "$TOOLCHAIN" test
BLOOD_TOOLCHAIN_AUTO=0 "$TOOLCHAIN" build -o "$BUILD_TMP/blood-monitor"

# Smoke-test the fresh binary before it replaces anything.
"$BUILD_TMP/blood-monitor" --version >/dev/null

# Atomic install: stage inside the destination directory (same
# filesystem), then rename over the old binary in one step. A
# running blood-monitor keeps its old inode and is undisturbed.
cp "$BUILD_TMP/blood-monitor" "$STAGE"
chmod 755 "$STAGE"
mv -f "$STAGE" "$DEST"
trap - EXIT INT TERM
rm -rf "$BUILD_TMP"

echo "Terpasang: $DEST"
"$DEST" --version

case ":$PATH:" in
    *":$INSTALL_DIR:"*)
        RESOLVED=$(command -v blood-monitor || true)
        if [ -n "$RESOLVED" ] && [ "$RESOLVED" != "$DEST" ]; then
            echo "Peringatan: 'blood-monitor' di PATH menunjuk ke $RESOLVED," >&2
            echo "bukan $DEST. Periksa urutan PATH-mu." >&2
        fi
        echo "Jalankan: blood-monitor   (snapshot: blood-monitor --snapshot / --json)"
        ;;
    *)
        echo ""
        echo "Peringatan: $INSTALL_DIR belum ada di PATH,"
        echo "jadi perintah 'blood-monitor' belum bisa dipanggil langsung."
        echo "install.sh tidak mengubah PATH/profile. Tambahkan baris ini"
        echo "sendiri ke ~/.zshrc:"
        echo ""
        echo "    export PATH=\"$INSTALL_DIR:\$PATH\""
        echo ""
        echo "Lalu buka terminal baru (atau jalankan: source ~/.zshrc)."
        echo "Sementara itu jalankan dengan path penuh: $DEST"
        ;;
esac
