#!/bin/sh
#
# Build the Amiga port with the ApolloCrossDev toolchain. Apollo Vampire
# 68080 is the only target this project builds for -- CPU is fixed below,
# not overridable.
#
# The optimisation level and binary suffix are pulled out into variables, so
# the same tree can produce a control build and the build under test without
# editing anything.
#
#   ./build.sh                                -> -m68080 -O3, duke3d.080
#   ./build.sh clean                          -> clean
#
# Everything else is upstream's: -noixemul, -ffast-math, -fbbb=-, USE_ASM=0
# (that only disables the *x86* asm; a_68k.s still goes in via
# RENDERTYPE=AMIGA).
#
# include/ holds the three headers ApolloCrossDev does not ship:
# the SDI headers, a minimal newmouse.h, and a psxport.h stand-in (see the
# comment at the top of that file - PSX gamepad support is not functional).
#
# DROPPED FROM UPSTREAM: -fno-peephole2. That pass is what emits Bebbo's
# 68080-only instructions (dbral, addiw.l, cmpiw.l), so with it on, a -m68080
# build got zero 68080-specific opcodes - verified in engine.o. Upstream
# presumably added the flag to dodge a miscompile on some target, so a build
# made without it needs the rendering checked by eye, not just benchmarked.
# Put it back here if anything looks wrong on screen.

set -e

APOLLOROOT="${APOLLOROOT:-$HOME/ApolloCrossDevLocal}"
PREFIX="$APOLLOROOT/Compilers/GCC-6.50-Stable"
PATH="$PREFIX/bin:$PATH"
export PATH

HERE="$(cd "$(dirname "$0")" && pwd)"
EXTRAINC="-I$HERE/include"

CPU="-m68080"
OPT="${OPT:--O3}"
SUF="${SUF:-.080}"

# libmaggie.a is the LVO stub archive Maggie calls link against regardless of
# static vs dynamic runtime mode (DUKEMAGSTATIC only changes the runtime
# dispatch, not whether the link stage needs this archive) -- without it the
# plain build fails with undefined references to every magSet*/magDraw*
# call. Default it so a bare ./build.sh keeps working; still overridable.
MAGGIELIB="${MAGGIELIB:-$HERE/lib/libmaggie.a}"

# CAMD MIDI, CD audio and MPEG are off because ApolloCrossDev ships no
# midi/camd.h, libraries/cdplayer.h or proto/mhi.h. That costs external-MIDI
# music, CD audio and MPEG playback; Paula digital audio is unaffected. Drop
# these overrides once the real headers are available.
# -ffast-math below IMPLIES -fexcess-precision=fast, and that matters more than
# it looks: without it, -std=c99 puts the compiler in excess-precision=standard,
# where every float intermediate is rounded to single by round-tripping through
# a DATA register (fmove.s fpN,dM / fsmove.s dM,fpN). Measured in this
# toolchain on a float chain: 7 such round-trips and 129 lines without it,
# 0 and 86 with. If anyone ever drops -ffast-math to protect some numerics,
# ADD -fexcess-precision=fast explicitly in the same edit, or the whole engine
# silently gains those round-trips. (Handover section 52.)
make USE_POLYMOST=0 USE_OPENGL=0 USE_ASM=0 \
  JFAUDIOLIB_HAVE_CAMD=0 JFAUDIOLIB_HAVE_CDPLAYER=0 JFAUDIOLIB_HAVE_MPEG=0 \
  CC="m68k-amigaos-gcc -noixemul $CPU -m68881 -fbbb=- -ffast-math" \
  CXX="m68k-amigaos-g++ -noixemul $CPU -m68881 -fbbb=- -ffast-math" \
  CFLAGS="-fomit-frame-pointer $OPT $EXTRAINC" \
  AS="vasmm68k_mot -Fhunk -quiet -phxass $CPU -I$PREFIX/m68k-amigaos/ndk-include" \
  AR=m68k-amigaos-ar RANLIB=m68k-amigaos-ranlib \
  PLATFORM=AMIGA AMISUFFIX="$SUF" MAGGIELIB="${MAGGIELIB:-}" "$@"

# The plain default invocation (no SUF override) is the one binary meant to be
# launched by name, not picked out of a suffixed set like build_prof.sh's
# .080p/.080n/.080x -- so it drops its suffix and always overwrites the
# previous one, rather than accumulating a new stale copy per build.
if [ "$SUF" = ".080" ] && [ -f "duke3d$SUF" ]; then
  mv -f "duke3d$SUF" duke3d
fi
