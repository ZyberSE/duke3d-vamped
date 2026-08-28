/*
 * msc_validate_host.c -- host test harness for
 * engine/src/msc_validate.h's D2/D6 fail-closed index-entry predicates
 * (msc_chainbytes, msc_geometry_ok, msc_entry_ok). Opus review round 3,
 * P2: tools/test_sheetpack.sh's corruption sub-tests only ever drive an
 * INDEPENDENT Python reparser -- real, but they exercise a Python mirror
 * of these rules, never the actual C functions engine/src/mag16.c calls
 * on real hardware. This harness includes msc_validate.h directly (same
 * header, same object code mag16.c compiles) and drives it with
 * hand-derived goldens plus tests that isolate ONE rule at a time --
 * every other field in each case is a value that would otherwise be
 * accepted, so a test can only pass if the rule under test is the one
 * actually doing the rejecting.
 *
 * Build: cc -std=gnu99 -Wall -Wextra -O2 -o tools/msc_validate_host tools/msc_validate_host.c
 */

#include <stdio.h>

#include "../engine/src/msc_validate.h"

static int failures = 0;

#define CHECK(cond, fmt, ...) do { \
		if (!(cond)) { \
			failures++; \
			fprintf(stderr, "FAIL %s:%d: " fmt "\n", \
				__FILE__, __LINE__, ##__VA_ARGS__); \
		} \
	} while (0)

/*****************************************************************************/
/* msc_chainbytes: hand-derived, level by level (NOT a re-derivation of the */
/* function's own loop -- each level's byte count is computed by hand from  */
/* the DXT1 rule, (size/4)^2*8, then summed).                               */
/*****************************************************************************/

static void test_chainbytes(void)
{
	unsigned long got;

	/* log2size=5 (32x32), mips=1: one level, (32/4)^2*8 = 8*8*8 = 512. */
	got = msc_chainbytes(5, 1);
	CHECK(got == 512UL, "chainbytes(5,1) = %lu, want 512", got);

	/* log2size=6 (64x64), mips=2: 64-level (64/4)^2*8=2048, plus
	   32-level 512. Sum 2560. */
	got = msc_chainbytes(6, 2);
	CHECK(got == 2560UL, "chainbytes(6,2) = %lu, want 2560", got);

	/* log2size=10 (1024x1024), mips=6: full chain 1024..32.
	   1024: (1024/4)^2*8 = 256*256*8   = 524288
	    512: (512/4)^2*8  = 128*128*8   = 131072
	    256: (256/4)^2*8  = 64*64*8     =  32768
	    128: (128/4)^2*8  = 32*32*8     =   8192
	     64: (64/4)^2*8   = 16*16*8     =   2048
	     32: (32/4)^2*8   = 8*8*8       =    512
	   sum = 524288+131072+32768+8192+2048+512 = 698880 */
	got = msc_chainbytes(10, 6);
	CHECK(got == 698880UL, "chainbytes(10,6) = %lu, want 698880", got);
}

/*****************************************************************************/
/* msc_geometry_ok                                                          */
/*****************************************************************************/

static void test_geometry_ok(void)
{
	/* unmasked, pow2-both square: must pass. */
	CHECK(msc_geometry_ok(64, 64, 0, 6, 0) == 1,
		"geometry: unmasked 64x64 log2size=6 should pass");

	/* unmasked, non-pow2 width: the wrap-repack rule forbids this
	   regardless of log2size/range -- must fail. */
	CHECK(msc_geometry_ok(48, 64, 0, 6, 0) == 0,
		"geometry: unmasked non-pow2 width should fail");

	/* masked, non-pow2 both axes, PADDED flag correctly set: must pass.
	   s: 32<47 -> 64; 64<48 false -> s=64, log2size=6. */
	CHECK(msc_geometry_ok(47, 48, MSC_MASKED | MSC_PADDED, 6, 0) == 1,
		"geometry: masked non-pow2 WITH padded flag should pass");

	/* Same tile, PADDED flag missing: must fail (flag/geometry
	   disagreement, isolated -- tw/th/log2size are otherwise the exact
	   values the line above just proved acceptable). */
	CHECK(msc_geometry_ok(47, 48, MSC_MASKED, 6, 0) == 0,
		"geometry: masked non-pow2 WITHOUT padded flag should fail");

	/* tw=0 / tw>1024: range rejects, isolated from every other rule. */
	CHECK(msc_geometry_ok(0, 64, 0, 6, 0) == 0, "geometry: tw=0 should fail");
	CHECK(msc_geometry_ok(1025, 64, MSC_MASKED, 6, 0) == 0,
		"geometry: tw=1025 should fail");

	/* log2size disagrees with tw/th (tw/th need s=64, log2size says 32):
	   isolated -- tw/th/flags are otherwise exactly the passing case
	   above. */
	CHECK(msc_geometry_ok(64, 64, 0, 5, 0) == 0,
		"geometry: log2size undersized for tw/th should fail");
}

/*****************************************************************************/
/* msc_geometry_ok, hdshift branches (hd-full D4b). tw/th stay ART units for */
/* an HD entry; the sheet that was actually packed is hdshift steps larger,  */
/* so the size derivation runs on the SCALED dimensions. Each case below     */
/* changes exactly one thing away from a case proven acceptable on the line  */
/* above it.                                                                 */
/*****************************************************************************/

static void test_geometry_hdshift(void)
{
	/*
	 * Baseline pair, unmasked pow2: the SAME tile at 1x and at 2x, whose
	 * only difference is hdshift -- and log2size must follow. 64x64 at 1x
	 * gives s=64 (log2size 6); at 2x the packed sheet is 128x128
	 * (log2size 7).
	 */
	CHECK(msc_geometry_ok(64, 64, 0, 6, 0) == 1,
		"geometry hd: 64x64 hdshift=0 log2size=6 should pass");
	CHECK(msc_geometry_ok(64, 64, 0, 7, 1) == 1,
		"geometry hd: 64x64 hdshift=1 log2size=7 should pass");

	/*
	 * The two cross terms, which is what proves hdshift actually drives
	 * the derivation rather than being ignored: the 1x log2size with
	 * hdshift=1, and the 2x log2size with hdshift=0. Both must fail.
	 * (A build that dropped the `<< hdshift` would accept the first.)
	 */
	CHECK(msc_geometry_ok(64, 64, 0, 6, 1) == 0,
		"geometry hd: hdshift=1 with the 1x log2size should fail");
	CHECK(msc_geometry_ok(64, 64, 0, 7, 0) == 0,
		"geometry hd: hdshift=0 with the 2x log2size should fail");

	/*
	 * hdshift > 2 rejected. Isolated: 64x64 at hdshift=3 would scale to
	 * 512x512, i.e. s=512 and log2size=9 -- exactly what is passed here,
	 * so every OTHER rule in msc_geometry_ok is satisfied and only the
	 * `hdshift > 2` guard can be doing the rejecting.
	 */
	CHECK(msc_geometry_ok(64, 64, 0, 9, 3) == 0,
		"geometry hd: hdshift=3 should fail even with a self-consistent log2size");
	CHECK(msc_geometry_ok(64, 64, 0, 8, 2) == 1,
		"geometry hd: hdshift=2 (4x, 256x256 sheet) is in range and should pass");

	/*
	 * Maggie's 1024-texel ceiling applied to the SCALED size. 1024x1024
	 * at hdshift=1 scales to 2048x2048; log2size=11 is what the
	 * s-derivation loop would produce if the ceiling test were missing,
	 * so passing it here isolates that test specifically.
	 */
	CHECK(msc_geometry_ok(1024, 1024, 0, 11, 1) == 0,
		"geometry hd: scaled 2048x2048 should fail the 1024 ceiling");
	CHECK(msc_geometry_ok(512, 512, 0, 10, 1) == 1,
		"geometry hd: scaled 1024x1024 is exactly at the ceiling and should pass");

	/*
	 * The case hd-full PR 1 adds: a masked, non-pow2, PADDED sprite tile
	 * at 2x -- 47x48 ART scales to 94x96, s=128, log2size=7. The padded
	 * flag is still derived from the ART dimensions (scaling by two
	 * preserves non-pow2-ness), and tw/th stay ART units.
	 */
	CHECK(msc_geometry_ok(47, 48, MSC_MASKED | MSC_PADDED, 7, 1) == 1,
		"geometry hd: masked padded 47x48 at hdshift=1 (log2size 7) should pass");
	CHECK(msc_geometry_ok(47, 48, MSC_MASKED | MSC_PADDED, 6, 1) == 0,
		"geometry hd: masked padded 47x48 at hdshift=1 with the 1x log2size should fail");
	CHECK(msc_geometry_ok(47, 48, MSC_MASKED, 7, 1) == 0,
		"geometry hd: masked padded 47x48 at hdshift=1 WITHOUT the padded flag should fail");

	/*
	 * The min-32 sheet floor is applied AFTER scaling, so a small tile
	 * can legitimately keep its 1x log2size at hdshift=1: 5x3 ART scales
	 * to 10x6, still under 32, so s stays 32 for both. The padded layout
	 * is corner-anchored, so sheet texel = ART texel << hdshift holds
	 * regardless -- and the runtime's `up = 24 - log2size + hdshift`
	 * shift is what carries the difference in that case.
	 */
	CHECK(msc_geometry_ok(5, 3, MSC_MASKED | MSC_PADDED, 5, 0) == 1,
		"geometry hd: masked padded 5x3 at 1x should pass with log2size=5");
	CHECK(msc_geometry_ok(5, 3, MSC_MASKED | MSC_PADDED, 5, 1) == 1,
		"geometry hd: masked padded 5x3 at 2x still fits the 32 floor (log2size=5)");
}

/*****************************************************************************/
/* msc_entry_ok with hdshift set -- the full predicate, not just geometry.   */
/*****************************************************************************/

static void test_entry_ok_hdshift(void)
{
	unsigned long chainbytes;
	int ok;

	/* Masked padded 47x48 at 2x: log2size=7, mips=3, chain = 2048*... ;
	   chainbytes(7,3) = (128/4)^2*8 + (64/4)^2*8 + (32/4)^2*8
	                   = 8192 + 2048 + 512 = 10752. */
	chainbytes = 0;
	ok = msc_entry_ok(7, 3, 47, 48, MSC_MASKED | MSC_PADDED, 1, 0UL, 10752UL, &chainbytes);
	CHECK(ok == 1, "entry_ok hd: masked padded 2x baseline should pass");
	CHECK(chainbytes == 10752UL, "entry_ok hd: chainbytes = %lu, want 10752", chainbytes);

	/* Same entry with hdshift cleared: log2size=7 no longer matches the
	   unscaled 47x48 (which needs s=64), so the entry must be dropped --
	   the exact shape a truncated/zeroed byte 14 would produce. */
	chainbytes = 0;
	ok = msc_entry_ok(7, 3, 47, 48, MSC_MASKED | MSC_PADDED, 0, 0UL, 10752UL, &chainbytes);
	CHECK(ok == 0, "entry_ok hd: masked padded 2x entry with hdshift=0 should fail");

	/* hdshift out of range, everything else identical to the baseline
	   except the log2size the scaled size would then require. */
	chainbytes = 0;
	ok = msc_entry_ok(9, 5, 64, 64, 0, 3, 0UL, 1000000UL, &chainbytes);
	CHECK(ok == 0, "entry_ok hd: hdshift=3 should fail");
}

/*****************************************************************************/
/* msc_entry_ok -- each case changes exactly ONE field away from a baseline */
/* that is otherwise fully valid, so a pass/fail can only be attributed to  */
/* the rule under test (opus review round 3, P2: the Python-side           */
/* corruption tests for the analogous rules did not hold to this           */
/* discipline in every case; these do).                                    */
/*****************************************************************************/

static void test_entry_ok(void)
{
	unsigned long chainbytes;
	int ok;

	/* Baseline: log2size=6, mips=2, 64x64 unmasked, offset 0 (aligned),
	   payloadbytes EXACTLY chainbytes(6,2)=2560 -- proves the boundary
	   is inclusive (<=), not just "comfortably within". */
	chainbytes = 0;
	ok = msc_entry_ok(6, 2, 64, 64, 0, 0, 0UL, 2560UL, &chainbytes);
	CHECK(ok == 1, "entry_ok: valid baseline (exact payloadbytes boundary) should pass");
	CHECK(chainbytes == 2560UL, "entry_ok: baseline chainbytes = %lu, want 2560", chainbytes);

	/* Isolate the length-bound rule: payloadbytes one byte short of the
	   real chain length, every other field identical to the passing
	   baseline. */
	chainbytes = 0;
	ok = msc_entry_ok(6, 2, 64, 64, 0, 0, 0UL, 2559UL, &chainbytes);
	CHECK(ok == 0, "entry_ok: payloadbytes 1 byte short of chainbytes should fail");

	/* Isolate the 2048-alignment rule: offset=4 (unaligned), payloadbytes
	   generously large so the length-bound rule is nowhere near tripped
	   -- only the alignment check can be rejecting this. */
	chainbytes = 0;
	ok = msc_entry_ok(6, 2, 64, 64, 0, 0, 4UL, 1000000UL, &chainbytes);
	CHECK(ok == 0, "entry_ok: unaligned offset (huge payloadbytes) should fail");

	/*
	 * log2size=20 (out of 5..10), mips=16 (DOES satisfy "mips ==
	 * log2size-4" for this corrupted log2size): this is NOT a clean
	 * isolation from msc_geometry_ok (round 4 review, correcting an
	 * inaccurate claim in an earlier version of this comment) --
	 * geometry_ok's own tw<=1024 range bounds `s` to at most 1024
	 * (log2s<=10), so it independently rejects ANY log2size>10 too when
	 * tw/th are realistic (<=1024); true rule-isolation of "range check
	 * alone, geometry passing" is not constructible with a valid tw/th.
	 * What this case DOES prove is the one thing that actually matters
	 * here: the range check must run FIRST, before msc_geometry_ok's
	 * `1 << log2size` and msc_chainbytes' `1 << (k-2)` shifts, both
	 * undefined behaviour for an out-of-range shift count -- this call
	 * must return 0 without crashing/hanging/reading garbage, which a
	 * reordered or deleted range check would risk regardless of what
	 * geometry_ok separately decides.
	 */
	chainbytes = 0;
	ok = msc_entry_ok(20, 16, 64, 64, 0, 0, 0UL, 1000000UL, &chainbytes);
	CHECK(ok == 0, "entry_ok: log2size=20 (mips=16, itself consistent) should still fail");

	/* Isolate the mips-consistency rule: log2size IS in range, mips is
	   simply wrong for it -- geometry/offset/payloadbytes all otherwise
	   match the passing baseline's tile. */
	chainbytes = 0;
	ok = msc_entry_ok(6, 3, 64, 64, 0, 0, 0UL, 1000000UL, &chainbytes);
	CHECK(ok == 0, "entry_ok: mips=3 for log2size=6 (want 2) should fail");

	/* Isolate the geometry rule: log2size/mips are a self-consistent,
	   in-range pair (5,1), but tw/th describe a much bigger tile than
	   log2size=5 (32x32) can represent. */
	chainbytes = 0;
	ok = msc_entry_ok(5, 1, 1024, 1024, 0, 0, 0UL, 1000000UL, &chainbytes);
	CHECK(ok == 0, "entry_ok: tw/th disagreeing with log2size should fail");

	/*
	 * Isolate the `payloadbytes < offset` underflow guard specifically
	 * (round 4 review, P2): `payloadbytes - offset` is unsigned
	 * arithmetic, so if `offset` alone already exceeds `payloadbytes`
	 * and this clause were missing/deleted, the subtraction wraps to a
	 * huge value that is never `< *chainbytes` -- the entry would be
	 * wrongly ACCEPTED. offset here (0x40000000, 1 GiB) is itself
	 * 2048-aligned and every other field matches the passing baseline,
	 * so only this guard can be rejecting it. This is the exact case an
	 * earlier version of the Python-side corruption test in
	 * tools/test_sheetpack.sh covered and a later "isolation" rewrite of
	 * that same test accidentally stopped covering -- ONE real bug
	 * (round 3's own replacement never re-added it) that a fresh
	 * round-4 review caught: a bad offset here becomes
	 * `msc_arena + offset` in mag16.c's D9 resident-arena serve, a
	 * pointer far outside the arena handed to the renderer and to
	 * Maggie.
	 */
	chainbytes = 0;
	ok = msc_entry_ok(6, 2, 64, 64, 0, 0, 0x40000000UL, 2560UL, &chainbytes);
	CHECK(ok == 0, "entry_ok: offset far beyond payloadbytes (aligned, chainbytes fits alone) should fail");
}

int main(void)
{
	test_chainbytes();
	test_geometry_ok();
	test_geometry_hdshift();
	test_entry_ok();
	test_entry_ok_hdshift();

	if (failures) {
		fprintf(stderr, "\n%d CHECK(S) FAILED\n", failures);
		return 1;
	}
	printf("  msc_validate_host: chainbytes goldens + geometry/entry isolation checks "
		"(incl. hdshift) OK\n");
	return 0;
}
