#!/bin/sh
# Fail when C3 extern declarations and C headers drift apart.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
c3_names=$(grep -rhoE 'extern fn [a-z]+ [a-z0-9_]+\(' src/ | sed -E 's/.* ([a-z0-9_]+)\(/\1/' | sort -u)
h_names=$(grep -hoE '^(int64_t|void) [a-z0-9_]+\(' csource/sampler.h csource/term.h | sed -E 's/^[a-z0-9_]+ ([a-z0-9_]+)\(/\1/' | sort -u)
if [ "$c3_names" != "$h_names" ]; then
    echo "FFI drift between src/*.c3 extern fn and csource/*.h:" >&2
    echo "$c3_names" > /tmp/m4-ffi-c3.$$
    echo "$h_names" > /tmp/m4-ffi-h.$$
    diff /tmp/m4-ffi-c3.$$ /tmp/m4-ffi-h.$$ >&2 || true
    rm -f /tmp/m4-ffi-c3.$$ /tmp/m4-ffi-h.$$
    exit 1
fi
echo "FFI declarations match ($(echo "$c3_names" | wc -l | tr -d ' ') symbols)"
