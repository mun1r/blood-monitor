#!/bin/sh
# Syntax/warning-gate production C modules and run standalone C unit tests
# with AddressSanitizer + UndefinedBehaviorSanitizer.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
CC="${CC:-cc}"

# Gate all production C sources with -Wall -Wextra -Werror.
for src in csource/*.c; do
    "$CC" -fsyntax-only -Wall -Wextra -Werror -Icsource "$src"
done

BIN="$(mktemp "${TMPDIR:-/tmp}/m4-counter-test.XXXXXX")"
trap 'rm -f "$BIN"' EXIT
"$CC" -std=c11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -Icsource \
    test/counter_test.c csource/counter.c -o "$BIN"
"$BIN"
