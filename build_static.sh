#!/bin/sh
#
# Section 76: build with maggie.library linked STATICALLY.
#
# Why this exists: section 45 lost four benchmark generations to LVO offsets
# that were never proven against the INSTALLED library, and section 75 hung
# the quad path inside exactly that family of calls. Linked statically there
# is no jump table at all -- every call is resolved by the linker against the
# archive we built ourselves from ~/GitRepos/MaggieLibrary.
#
# The archive MUST be built without -mregparm so its ABI matches this build;
# lib/libmaggie.a already is.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
cd "$HERE"
rm -f src/game.o engine/src/engine.o engine/src/magpoly.o engine/libengine.a
OPT="-O3 -DDUKEMAGSTATIC" SUF=".080s" MAGGIELIB="$HERE/lib/libmaggie.a" \
	./build.sh
ls -l duke3d.080s
