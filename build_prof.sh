#!/bin/sh
#
# Build the two binaries the profiling run needs, from one source tree.
#
#   duke3d.080p   profiler compiled in
#   duke3d.080n   identical, -DDUKEPROF_OFF, profiler compiled out
#   duke3d.080x   -DDUKEPROF_PIXELS=1, also counts pixels per span routine
#
# The pair is the point: the report can only account for brackets it knows
# about, so the instrument's real cost is the fps difference between these two
# on the same demo, not a number the instrument computes about itself.
#
# TWO BUILD-SYSTEM TRAPS this works around, both of which silently produce a
# binary that does not contain your changes:
#
#  1. Makefile:164 `$(ENGINEROOT)/%:` has NO prerequisites. Once
#     engine/libengine.a exists, make considers it up to date and never
#     descends into engine -- so edits to engine/src/*.c are ignored by
#     build.sh forever. The library has to be deleted to force it.
#  2. Both builds write the same object paths (src/game.o,
#     engine/src/engine.o), so the second build would otherwise link the
#     first build's objects.
#
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
cd "$HERE"

build_one() {
	suffix="$1"
	extra="$2"
	echo "=== building duke3d$suffix ${extra:-(profiler on)} ==="
	rm -f src/game.o engine/src/engine.o engine/libengine.a
	OPT="-O3 $extra" SUF="$suffix" ./build.sh
}

build_one .080p ""
build_one .080n "-DDUKEPROF_OFF"
build_one .080x "-DDUKEPROF_PIXELS=1"

echo
echo "a_68k.s sha256 (must be 8deff664...1ea7, slopevlin8x rounded-steps era):"
shasum -a 256 engine/src/a_68k.s
ls -l duke3d.080p duke3d.080n
