#!/bin/sh
# Fail when C3 extern declarations and C headers drift apart.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
c3_names=$(grep -rhoE 'extern fn [a-z]+ [a-z0-9_]+\(' src/ | sed -E 's/.* ([a-z0-9_]+)\(/\1/' | sort -u)
h_names=$(grep -hoE '^(int64_t|void) [a-z0-9_]+\(' csource/sampler.h csource/term.h | sed -E 's/^[a-z0-9_]+ ([a-z0-9_]+)\(/\1/' | sort -u)
if [ "$c3_names" != "$h_names" ]; then
    echo "FFI drift between src/*.c3 extern fn and csource/*.h:" >&2
    tmp_c3=$(mktemp)
    tmp_h=$(mktemp)
    trap 'rm -f "$tmp_c3" "$tmp_h"' EXIT
    printf '%s\n' "$c3_names" > "$tmp_c3"
    printf '%s\n' "$h_names" > "$tmp_h"
    diff "$tmp_c3" "$tmp_h" >&2 || true
    exit 1
fi
echo "FFI declarations match ($(echo "$c3_names" | wc -l | tr -d ' ') symbols)"
