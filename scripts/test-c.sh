#!/bin/sh
# Build and run standalone C unit tests for pure sampler logic.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
CC="${CC:-cc}"
BIN="$(mktemp "${TMPDIR:-/tmp}/m4-counter-test.XXXXXX")"
trap 'rm -f "$BIN"' EXIT
"$CC" -std=c11 -Wall -Wextra -Werror -O2 -Icsource test/counter_test.c csource/counter.c -o "$BIN"
"$BIN"
