#!/bin/sh
#
# Host tests for the S2 span IR (tasks/plan-s2-span-ir.md D11). Model:
# tools/test_sheetpack.sh. Compiles engine/src/spanir_math.h (shared
# verbatim with the Amiga cross build) with the system cc and runs the
# hand-derived goldens + deterministic property sweeps in
# tools/spanir_host.c, then a mutation-test pass that proves a broken
# golden actually fails the build.

set -e
HERE="$(cd "$(dirname "$0")/.." && pwd)"
cd "$HERE"

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

echo "== spanir host tests =="

cc -std=gnu99 -Wall -Wextra -O2 -o "$WORK/spanir_host" tools/spanir_host.c
"$WORK/spanir_host"

echo
echo "== mutation test (confirms a broken golden actually fails) =="
cc -std=gnu99 -Wall -Wextra -O2 -DSPANIR_MUTATE -o "$WORK/spanir_host_mutated" tools/spanir_host.c
if "$WORK/spanir_host_mutated" >"$WORK/mutate.log" 2>&1; then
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
echo "ALL SPANIR TESTS PASSED"
