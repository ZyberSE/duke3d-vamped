#!/bin/sh
#
# Build sheetpack for the host (to run the packer + host tests) and cross
# for the Amiga target (m68k-amigaos-gcc, -noixemul -m68080 -m68881), same
# rules as build.sh. See tasks/plan-s1-sheetpack.md decision 1.
#
#   ./tools/build_sheetpack.sh          -> both: sheetpack, sheetpack.amiga
#   ./tools/build_sheetpack.sh host     -> host binary only
#   ./tools/build_sheetpack.sh cross    -> cross binary only

set -e
HERE="$(cd "$(dirname "$0")/.." && pwd)"
cd "$HERE"

SRCS="tools/sheetpack.c engine/src/dxt1pack.c"
WHAT="${1:-all}"

build_host() {
	echo "=== sheetpack (host) ==="
	# gnu99, not c99: plain c99 defines __STRICT_ANSI__ on glibc, which
	# hides strcasecmp() (POSIX, <strings.h>) and breaks the Linux host
	# build; macOS's headers don't guard it, so this was invisible here.
	cc -std=gnu99 -Wall -Wextra -O2 -DSHEETPACK_HD -o tools/sheetpack $SRCS -lz
}

build_cross() {
	APOLLOROOT="${APOLLOROOT:-$HOME/ApolloCrossDevLocal}"
	PREFIX="$APOLLOROOT/Compilers/GCC-6.50-Stable"
	CC="$PREFIX/bin/m68k-amigaos-gcc"
	if [ ! -x "$CC" ]; then
		echo "sheetpack: cross compiler not found at $CC" >&2
		exit 1
	fi
	echo "=== sheetpack.amiga (cross) ==="
	"$CC" -noixemul -m68080 -m68881 -O2 -Wall -o tools/sheetpack.amiga $SRCS
}

case "$WHAT" in
	host) build_host ;;
	cross) build_cross ;;
	all) build_host; build_cross ;;
	*) echo "usage: $0 [host|cross|all]" >&2; exit 1 ;;
esac
