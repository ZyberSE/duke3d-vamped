#!/bin/sh
#
# Host tests for the CPU HD samplers' addressing arithmetic
# (tasks/plan-hd-full.md D10). Model: tools/test_spanir.sh. Compiles
# engine/src/hdart.h (shared verbatim with the Amiga cross build and with
# tools/sheetpack.c) with the system cc and runs the hand-derived goldens,
# the agreement sweeps against PR 1's certified Maggie arms, and the
# dorotatesprite DDA equivalence -- then a mutation pass that proves a broken
# golden actually fails the build.

set -e
HERE="$(cd "$(dirname "$0")/.." && pwd)"
cd "$HERE"

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

echo "== hdart host tests =="

cc -std=gnu99 -Wall -Wextra -O2 -o "$WORK/hdart_host" tools/hdart_host.c
"$WORK/hdart_host"

echo
echo "== mutation test (confirms a broken golden actually fails) =="
cc -std=gnu99 -Wall -Wextra -O2 -DHDART_MUTATE -o "$WORK/hdart_host_mutated" tools/hdart_host.c
if "$WORK/hdart_host_mutated" >"$WORK/mutate.log" 2>&1; then
	echo "FAIL: mutated build exited 0 -- the test cannot detect a broken header"
	cat "$WORK/mutate.log"
	exit 1
fi
grep -q "mutation check" "$WORK/mutate.log" || {
	echo "FAIL: mutated build failed for the wrong reason"
	cat "$WORK/mutate.log"
	exit 1
}
echo "mutation test: OK (deliberately wrong golden was caught, exit != 0)"

echo
echo "ALL HDART TESTS PASSED"
