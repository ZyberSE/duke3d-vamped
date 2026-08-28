/*
 * hdart_host.c -- host arithmetic harness for the CPU HD samplers
 * (engine/src/hdart.h). tasks/plan-hd-full.md D10.
 *
 * Section 1: hand-derived goldens. Every number below was computed by hand
 * from the shift arithmetic in the comment above it, BEFORE the samplers in
 * engine/src/a16.c were written -- they are what the samplers were written
 * to satisfy, not numbers read back out of them.
 * Section 2: reference models of each sampler arm's index computation
 * (one function per class, mirroring the kernel's own variables), driven by
 * the same goldens plus deterministic sweeps.
 * Section 3: agreement with PR 1's CERTIFIED Maggie arms. The CPU HD arms
 * must sample the texel Maggie already samples for the same surface, or a
 * wall drawn half by hardware and half by the CPU fallback would show a
 * seam. These sweeps derive the Maggie side from engine/src/spanir_math.h
 * -- the shipped definition, not a retyped copy.
 * Section 4: the dorotatesprite DDA equivalence -- the 16.16 walk the HD
 * arms use must reproduce the 1x kernels' pointer/borrow walk pixel for
 * pixel, or the HD arm would drift away from the picture it replaces.
 * Section 5: an HDT container parse, independent of the packer's writer.
 * Section 6: a mutation hook (-DHDART_MUTATE) proving the tests can fail.
 *
 * Build: cc -std=gnu99 -Wall -Wextra -O2 -o tools/hdart_host tools/hdart_host.c
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "../engine/src/hdart.h"
#include "../engine/src/spanir_math.h"

static int failures = 0;

#define CHECK(cond, fmt, ...) do { \
		if (!(cond)) { \
			failures++; \
			fprintf(stderr, "FAIL %s:%d: " fmt "\n", \
				__FILE__, __LINE__, ##__VA_ARGS__); \
		} \
	} while (0)

/* Deterministic pseudo-random source: no time(), no rand() -- a failing
   sweep must reproduce exactly from the source alone. */
static uint32_t rng_state = 0x1D0C5A11u;
static uint32_t rnd(void)
{
	rng_state = rng_state * 1664525u + 1013904223u;
	return rng_state;
}

/*****************************************************************************/
/* Section 2: reference models of the sampler arms                           */
/*                                                                            */
/* Each model takes the SAME variables the kernel in a16.c has in scope and  */
/* returns the byte offset into the 2x column-major tile. The kernels call   */
/* the same hdart.h primitives in the same order; these models are what the  */
/* goldens below are stated against.                                         */
/*****************************************************************************/

/* w16_vlineasm1/4, w16_mvlineasm1/4, w16_tvlineasm1: an ART column index
   (from the bufplc pointer), the sub-texel offset engine.c publishes for that
   column through the hd_ufrac side channel (hd-recovery D4), and a
   fixed-point v with `vshift` fraction bits. */
static long model_vline(int col1x, int ufrac, unsigned int vplc, int vshift,
	int tw, int th)
{
	unsigned int hu = hd_col_sub((unsigned int)col1x, ufrac);
	unsigned int hv = hd_idx2(vplc >> vshift, vplc, vshift);
	if (hu >= (unsigned)(tw * 2)) hu = (unsigned)(tw * 2 - 1);
	if (hv >= (unsigned)(th * 2)) hv = (unsigned)(th * 2 - 1);
	return (long)hu * (long)(th * 2) + hv;
}

/* w16_hlineasm4 (flats), w16_mhline/w16_thline (floor sprites),
   w16_slopevlin (slopes): two 0.32 coordinates over a pow2 tile. */
static long model_hline(unsigned int bx, unsigned int by, int logx, int logy)
{
	int xsh = 32 - logx, ysh = 32 - logy;
	unsigned int hu = hd_idx2(bx >> xsh, bx, xsh);
	unsigned int hv = hd_idx2(by >> ysh, by, ysh);
	int hh2 = (1 << logy) * 2;
	return (long)hu * (long)hh2 + hv;
}

/* w16_rhlineasm4 / w16_rmhlineasm4 / w16_tspritevline: the 16.16 pair
   rebuilt from the tile-relative offset and the two `coord<<16` fractions. */
static long model_rotspr(long off, unsigned int bxf, unsigned int byf,
	int tw, int th)
{
	int u1, v1, u16, v16;
	unsigned int hu, hv;
	hd_rs_split(off, th, &u1, &v1);
	u16 = hd_rs_coord(u1, bxf);
	v16 = hd_rs_coord(v1, byf);
	hu = hd_idx2_16(u16);
	hv = hd_idx2_16(v16);
	if (hu >= (unsigned)(tw * 2)) hu = (unsigned)(tw * 2 - 1);
	if (hv >= (unsigned)(th * 2)) hv = (unsigned)(th * 2 - 1);
	return (long)hu * (long)(th * 2) + hv;
}

/*****************************************************************************/
/* Section 1: hand-derived goldens                                           */
/*****************************************************************************/

static void test_idx2_golden(void)
{
	/*
	 * hd_idx2 is one more bit of the SAME fixed-point value.
	 *
	 * shift 6, coord 197 = 0b11000101:
	 *   1x index  = 197 >> 6 = 3
	 *   2x index  = 197 >> 5 = 6      (and 6>>1 == 3, the range invariant)
	 * shift 6, coord 229 = 0b11100101:
	 *   1x index  = 229 >> 6 = 3
	 *   2x index  = 229 >> 5 = 7
	 * The two coords share a 1x index and differ in the 2x one: that is the
	 * whole point of the definition, and doubling the 1x index could not
	 * tell them apart.
	 */
	CHECK(hd_idx2(197u >> 6, 197u, 6) == 6u, "hd_idx2(197,6) = %u, want 6",
		hd_idx2(197u >> 6, 197u, 6));
	CHECK(hd_idx2(229u >> 6, 229u, 6) == 7u, "hd_idx2(229,6) = %u, want 7",
		hd_idx2(229u >> 6, 229u, 6));

	/* shift 1 is the smallest legal shift: the coordinate IS the 2x index. */
	CHECK(hd_idx2(11u >> 1, 11u, 1) == 11u, "hd_idx2(11,1) = %u, want 11",
		hd_idx2(11u >> 1, 11u, 1));

	/*
	 * hd_col_sub: the vline family's sub-column, now that engine.c publishes
	 * the sub-texel offset prepwall used to discard (hd-recovery D4).
	 * Offsets below 128 select the EVEN sub-column -- the half of the HD art
	 * this branch could not address at all before the recovery.
	 */
	CHECK(hd_col_sub(0u, 0) == 0u, "hd_col_sub(0,0) = %u, want 0",
		hd_col_sub(0u, 0));
	CHECK(hd_col_sub(0u, 127) == 0u, "hd_col_sub(0,127) = %u, want 0",
		hd_col_sub(0u, 127));
	CHECK(hd_col_sub(0u, 128) == 1u, "hd_col_sub(0,128) = %u, want 1",
		hd_col_sub(0u, 128));
	CHECK(hd_col_sub(7u, 255) == 15u, "hd_col_sub(7,255) = %u, want 15",
		hd_col_sub(7u, 255));
	CHECK(hd_col_sub(7u, 0) == 14u, "hd_col_sub(7,0) = %u, want 14",
		hd_col_sub(7u, 0));
	/* The side channel's resting value reproduces the pre-recovery
	   2*col+1 exactly, so a call site that publishes nothing is unchanged. */
	CHECK(hd_col_sub(7u, 128) == 15u, "hd_col_sub(7,128) = %u, want 15",
		hd_col_sub(7u, 128));
}

static void test_vline_golden(void)
{
	/*
	 * A 64x64 wall tile. Build's globalshiftval for it is 32 - logy = 26,
	 * so the CPU loop reads buf[vplc >> 26] and the HD arm one bit finer.
	 *
	 *   vplc = 0x0A000000 = 167772160
	 *   1x row = 167772160 >> 26 = 2   (67108864*2 = 134217728 <= v < *3)
	 *   2x row = 167772160 >> 25 = 5   (33554432*5 = 167772160)
	 *   column 7, offset 200 -> sub-column 2*7 + (200>>7) = 15
	 *   offset = 15 * (2*64) + 5 = 15*128 + 5 = 1925
	 */
	CHECK(model_vline(7, 200, 0x0A000000u, 26, 64, 64) == 1925,
		"vline golden = %ld, want 1925",
		model_vline(7, 200, 0x0A000000u, 26, 64, 64));

	/*
	 * The same column and the same 1x row, with the sub-texel offset in the
	 * LOW half of the ART texel: sub-column 2*7 + 0 = 14, which is the
	 * even sub-column the pre-recovery 2*col+1 could never reach.
	 *   offset = 14*128 + 5 = 1797
	 */
	CHECK(model_vline(7, 100, 0x0A000000u, 26, 64, 64) == 1797,
		"vline golden even = %ld, want 1797",
		model_vline(7, 100, 0x0A000000u, 26, 64, 64));

	/*
	 * Same column and same 1x row, one sub-row lower:
	 *   vplc = 0x08000000 = 134217728
	 *   1x row = 134217728 >> 26 = 2
	 *   2x row = 134217728 >> 25 = 4
	 *   offset = 15*128 + 4 = 1924
	 * The 1x path cannot distinguish this from the case above; the HD arm
	 * must.
	 */
	CHECK(model_vline(7, 200, 0x08000000u, 26, 64, 64) == 1924,
		"vline golden 2 = %ld, want 1924",
		model_vline(7, 200, 0x08000000u, 26, 64, 64));

	/*
	 * dorotatesprite's axis-aligned arm: setupvlineasm(24), v is 8.24 and
	 * the tile is the sprite. 32x64 sprite, column 3, vplc = 0x0F800000.
	 *   1x row = 0x0F800000 >> 24 = 15
	 *   2x row = 0x0F800000 >> 23 = 31
	 *   sub-column = 2*3 + (255>>7) = 7, offset = 7 * 128 + 31 = 927
	 */
	CHECK(model_vline(3, 255, 0x0F800000u, 24, 32, 64) == 927,
		"vline golden 3 = %ld, want 927",
		model_vline(3, 255, 0x0F800000u, 24, 32, 64));
}

static void test_hline_golden(void)
{
	/*
	 * A 64x32 flat: logx = 6, logy = 5, so xsh = 26 and ysh = 27.
	 *
	 *   bx = 0x91234567
	 *     1x u = 0x91234567 >> 26 = 0x24 = 36  (0x24 * 0x4000000 = 0x90000000)
	 *     2x u = 0x91234567 >> 25 = 0x48 = 72
	 *   by = 0x12345678
	 *     1x v = 0x12345678 >> 27 = 0x02 = 2   (0x2 * 0x8000000 = 0x10000000)
	 *     2x v = 0x12345678 >> 26 = 0x04 = 4
	 *   offset = 72 * (2*32) + 4 = 72*64 + 4 = 4612
	 */
	CHECK(model_hline(0x91234567u, 0x12345678u, 6, 5) == 4612,
		"hline golden = %ld, want 4612",
		model_hline(0x91234567u, 0x12345678u, 6, 5));

	/*
	 * A 16x128 slope tile: logx = 4, logy = 7, xsh = 28, ysh = 25.
	 *
	 *   u = 0xF0000001
	 *     1x = 0xF0000001 >> 28 = 15
	 *     2x = 0xF0000001 >> 27 = 30
	 *   v = 0x03FFFFFF
	 *     1x = 0x03FFFFFF >> 25 = 1   (0x2000000 <= v < 0x4000000)
	 *     2x = 0x03FFFFFF >> 24 = 3
	 *   offset = 30 * (2*128) + 3 = 30*256 + 3 = 7683
	 */
	CHECK(model_hline(0xF0000001u, 0x03FFFFFFu, 4, 7) == 7683,
		"slope golden = %ld, want 7683",
		model_hline(0xF0000001u, 0x03FFFFFFu, 4, 7));
}

static void test_rotspr_golden(void)
{
	/*
	 * An 8-tall sprite tile, 16 wide. engine.c hands the kernel
	 * (bx>>16)*ysiz + (by>>16) + bufplc, i.e. tile offset 3*8 + 5 = 29,
	 * with the fractions passed as bx<<16 and by<<16.
	 *
	 *   bxf = 0x40000000 -> fraction 0x4000 -> u16 = 0x00034000
	 *     0x00034000 >> 15 = 6 (0x8000*6 = 0x30000 <= 0x34000 < 0x38000)
	 *     2x u = 6                 (and 6>>1 == 3, the 1x column)
	 *   byf = 0x80000000 -> fraction 0x8000 -> v16 = 0x00058000
	 *     0x00058000 >> 15 = 11
	 *     2x v = 11                (and 11>>1 == 5, the 1x row)
	 *   offset = 6 * (2*8) + 11 = 96 + 11 = 107
	 */
	CHECK(model_rotspr(29, 0x40000000u, 0x80000000u, 16, 8) == 107,
		"rotspr golden = %ld, want 107",
		model_rotspr(29, 0x40000000u, 0x80000000u, 16, 8));

	/*
	 * Same whole texels, fractions just under a half: both sub-indices
	 * drop back to the even one.
	 *   bxf = 0x7FFF0000 -> frac 0x7FFF -> u16 = 0x00037FFF -> >>15 = 6
	 *   byf = 0x7FFF0000 -> frac 0x7FFF -> v16 = 0x00057FFF -> >>15 = 10
	 *   offset = 6*16 + 10 = 106
	 */
	CHECK(model_rotspr(29, 0x7FFF0000u, 0x7FFF0000u, 16, 8) == 106,
		"rotspr golden 2 = %ld, want 106",
		model_rotspr(29, 0x7FFF0000u, 0x7FFF0000u, 16, 8));
}

static void test_texel_clamp_golden(void)
{
	unsigned char t[16];
	int i;
	for (i = 0; i < 16; i++) t[i] = (unsigned char)i;

	/* In range: hd_texel(2,3) on a 4x4 = t[2*4+3] = t[11] = 11. */
	CHECK(hd_texel(t, 2, 3, 4, 4) == 11, "hd_texel in range = %d, want 11",
		hd_texel(t, 2, 3, 4, 4));
	/*
	 * hd_texel CLAMPS both axes -- the edge column/row, which is what the 1x
	 * loops it mirrors actually read when they step past their tile (the
	 * ADJACENT column, never the opposite edge). The tile's legitimate
	 * repeat is hd_row_vline's job, below.
	 */
	CHECK(hd_texel(t, 5, 2, 4, 4) == 14, "hd_texel u clamp = %d, want 14",
		hd_texel(t, 5, 2, 4, 4));
	CHECK(hd_texel(t, 1, 9, 4, 4) == 7, "hd_texel v clamp = %d, want 7",
		hd_texel(t, 1, 9, 4, 4));
	/* A negative index is treated as far past the edge, not as an offset
	   backwards -- the unsigned compare is what makes that true. */
	CHECK(hd_texel(t, -1, 0, 4, 4) == 12, "hd_texel u<0 = %d, want 12",
		hd_texel(t, -1, 0, 4, 4));
	CHECK(hd_texel(t, 0, -3, 4, 4) == 3, "hd_texel v<0 = %d, want 3",
		hd_texel(t, 0, -3, 4, 4));
}

static void test_row_vline_golden(void)
{
	/*
	 * hd_row_vline: the vline family's 2x row, brought into the tile's own
	 * period.
	 *
	 * A power-of-two tile never leaves its extent, so the repeat is inert:
	 * a 64-row tile has v_shift 26 (32 - 6), hh2 = 128, and vplc = 0x0A000000
	 * gives 0x0A000000 >> 25 = 5, unchanged.
	 */
	CHECK(hd_row_vline(0x0A000000u, 26, 128) == 5,
		"hd_row_vline pow2 = %u, want 5", hd_row_vline(0x0A000000u, 26, 128));

	/*
	 * The case it exists for, at Duke's real numbers: the 128x300 parallax
	 * sky. Build rounds its height log UP to 9 (300 is not a power of two),
	 * so v_shift is 32 - 9 = 23 and the 2x row index runs to 1023 against a
	 * 600-row payload.
	 *
	 *   vplc = 0xFFE00000 -> >> 22 = 1023 -> 1023 - 600 = 423
	 *
	 * 423 is the row the DXT1 sheet's own `y % h` replication places there,
	 * so the CPU fallback and Maggie sample the same texel. Clamping would
	 * have given 599 and streaked the bottom of every sky column.
	 */
	CHECK(hd_row_vline(0xFFE00000u, 23, 600) == 423,
		"hd_row_vline sky = %u, want 423", hd_row_vline(0xFFE00000u, 23, 600));
	/* One texel inside the payload is untouched. */
	CHECK(hd_row_vline(0x95C00000u, 23, 600) == 599,
		"hd_row_vline sky in range = %u, want 599",
		hd_row_vline(0x95C00000u, 23, 600));
	/* And the first row past it is the top of the repeat, not the bottom. */
	CHECK(hd_row_vline(0x96000000u, 23, 600) == 0,
		"hd_row_vline sky first repeated row = %u, want 0",
		hd_row_vline(0x96000000u, 23, 600));
}

/*
 * The bound that makes ONE subtract exact, swept over every extent a tile can
 * have. Build addresses a tile of height h with P = 2^ceil(log2 h) rows, so
 * the 2x index is below 2P; the single period is exact exactly when 2P is at
 * or below twice the 2x extent, i.e. P < 2h.
 *
 * Starts at 2 ON PURPOSE: engine.c floors picsiz's log at 1, so a one-texel
 * tile is addressed with P = 4 against an extent of 1 and reaches four
 * periods. hd_get() (engine/src/a16.c) declines any tile under two texels on
 * either axis, which turns that boundary into an enforced precondition rather
 * than a caveat -- and this sweep asserts the exclusion is REAL by checking
 * that extent 1 would indeed have broken the invariant.
 */
static long sweep_period_n, sweep_period_bad;

static void sweep_single_period(void)
{
	int ext, p;

	for (ext = 2; ext <= 1024; ext++) {
		p = 1;
		while (p < ext) p <<= 1;
		sweep_period_n++;
		if (2 * p > 2 * (2 * ext)) sweep_period_bad++;
	}
	/* The excluded boundary, asserted rather than assumed: for ext == 1
	   Build's floor gives P = 4, and 2P = 8 is four times the 2x extent. */
	p = 4;
	CHECK(2 * p > 2 * (2 * 1),
		"extent 1 no longer breaks the single-period bound -- hd_get's "
		"two-texel floor may no longer be needed, or this sweep is wrong");
}

/*****************************************************************************/
/* Section 2b: the range invariant, swept                                     */
/*****************************************************************************/

static long sweep_range_n, sweep_range_bad, sweep_range_halfbad;

static void sweep_range_invariant(void)
{
	int trial;

	for (trial = 0; trial < 200000; trial++) {
		int shift = 1 + (int)(rnd() % 30u);
		unsigned int coord = rnd();
		unsigned int idx1x = coord >> shift;
		unsigned int hd = hd_idx2(idx1x, coord, shift);

		sweep_range_n++;
		/* The definition: exactly one more bit of the same value. */
		if (hd != (coord >> (shift - 1))) sweep_range_bad++;
		/* The range invariant every caller relies on: halving the HD index
		   returns the 1x index, so hd < 2*N whenever idx1x < N. Total over
		   the whole uint32 domain, which is why hd_idx2 is unsigned. */
		if ((hd >> 1) != idx1x) sweep_range_halfbad++;
	}
}

/*****************************************************************************/
/* Section 3: agreement with PR 1's certified Maggie arms                     */
/*                                                                            */
/* Maggie's sheet texel is coord824 >> (24 - log2size) -- the sheet is 8:24  */
/* normalised over its WHOLE self. spanir_up()'s +hdshift is for BUILDING an  */
/* 8:24 coordinate from an ART texel, which is the other direction.           */
/*****************************************************************************/

static long sweep_wallu_n, sweep_wallu_bad;
static long sweep_wallv_n, sweep_wallv_bad;
static long sweep_flat_n, sweep_flat_bad;

static void sweep_maggie_agreement(void)
{
	int trial;

	for (trial = 0; trial < 100000; trial++) {
		int log2size = 5 + (int)(rnd() % 6u);	/* 5..10 */
		int hdshift = 1;
		int up = spanir_up(log2size, hdshift);
		int down = 24 - log2size;

		/*
		 * --- wall/masked u: mag16_wallspan's sub-column (hd-recovery D4)
		 *
		 * Re-goldened from the pre-recovery "column centre" definition: the
		 * Maggie arm now builds u through spanir_wall_u824_hd() from the
		 * SAME (column, sub-texel offset) pair engine.c publishes to the CPU
		 * arm, so the two must agree for every offset -- not just for the
		 * odd sub-column both used to be pinned to. Every offset 0..255 is
		 * swept, so the even sub-columns are covered too.
		 */
		{
			int utexel = (int)(rnd() % (unsigned)(1 << (log2size - 1)));
			int ufrac = (int)(rnd() % 256u);
			uint32_t u = spanir_wall_u824_hd(utexel, ufrac, 0, up, hdshift);
			unsigned maggie = (unsigned)(u >> down);

			sweep_wallu_n++;
			if (maggie != hd_col_sub((unsigned)utexel, ufrac))
				sweep_wallu_bad++;
			/* And the pre-recovery behaviour is exactly offset 128, which is
			   the side channel's resting value -- a call site that publishes
			   nothing samples what it sampled before. */
			if (ufrac == 128 && maggie != ((unsigned)utexel << 1 | 1u))
				sweep_wallu_bad++;
		}

		/* --- wall/masked v: mag16_wallspan's 8.16 -> 8:24 conversion --- */
		{
			int logy = 4 + (int)(rnd() % 5u);		/* 4..8 */
			int vshift = 32 - logy;					/* Build's globalshiftval */
			int vsh = vshift - 16;
			unsigned int vplc = rnd();
			unsigned int vplc16 = vplc >> vsh;
			uint32_t v = (up >= 16) ? (vplc16 << (up - 16))
			                        : (vplc16 >> (16 - up));
			unsigned maggie = (unsigned)(v >> down);
			unsigned cpu = hd_idx2(vplc >> vshift, vplc, vshift);

			/* Compare inside the tile's own 2x period: Maggie's coordinate
			   is normalised over the sheet, the CPU's over the tile, and a
			   sheet is the tile repeated. */
			sweep_wallv_n++;
			if ((maggie & (unsigned)((1 << (logy + 1)) - 1))
			 != (cpu & (unsigned)((1 << (logy + 1)) - 1)))
				sweep_wallv_bad++;
		}

		/* --- flats: mag16_flatspan's packed-hline conversion --- */
		{
			int logw = 2 + (int)(rnd() % (unsigned)(log2size - 2));
			int ushift = spanir_flat_shift(log2size, logw, hdshift);
			unsigned int bx = rnd();
			unsigned maggie = (unsigned)((bx >> ushift) >> down);
			unsigned cpu = hd_idx2(bx >> (32 - logw), bx, 32 - logw);

			sweep_flat_n++;
			if ((maggie & (unsigned)((1 << (logw + 1)) - 1))
			 != (cpu & (unsigned)((1 << (logw + 1)) - 1)))
				sweep_flat_bad++;
		}
	}
}

/*
 * The same seam for the 2D / dorotatesprite AXIS-ALIGNED branch
 * (hd-recovery D9). That branch has two arms over one coordinate: the
 * masked-vertical span IR, whose u824 the Maggie sampler reads, and the CPU
 * mvline/vline kernels, which read hd_col_sub() off the side channel. Both
 * are now derived from the same pre-truncation 16.16 `bx`:
 *
 *     IR  : spanir_wall_u824_hd(bx>>16, spanir_lwallf(bx,16), 0, up, hdshift)
 *     CPU : hd_col_sub(bx>>16, spanir_lwallf(bx,16))
 *
 * so a weapon sprite drawn through hardware and the same sprite drawn
 * through the CPU fallback must land on one sub-column, not two. hdshift is
 * 1 here because the sidecar the CPU arm reads is implicitly 2x
 * (plan-hd-recovery F11) -- that is the configuration in which both arms can
 * be live at once, and the only one where "they must agree" has meaning.
 */
static long sweep_2dlane_n, sweep_2dlane_bad, sweep_2dlane_even;

static void sweep_2d_lane_agreement(void)
{
	int trial;

	for (trial = 0; trial < 100000; trial++) {
		int log2size = 5 + (int)(rnd() % 6u);		/* 5..10 */
		int hdshift = 1;
		int up = spanir_up(log2size, hdshift);
		int down = 24 - log2size;
		int32_t bx = (int32_t)((rnd() % (unsigned)(1 << (log2size - hdshift)))
			<< 16) | (int32_t)(rnd() & 0xFFFFu);
		int lwal = bx >> 16;
		int ufrac = spanir_lwallf(bx, 16);
		uint32_t u = spanir_wall_u824_hd(lwal, ufrac, 0, up, hdshift);
		unsigned maggie = (unsigned)(u >> down);

		sweep_2dlane_n++;
		if (maggie != hd_col_sub((unsigned)lwal, ufrac))
			sweep_2dlane_bad++;
		if ((maggie & 1u) == 0u) sweep_2dlane_even++;
	}
}

/*****************************************************************************/
/* Section 4: the dorotatesprite DDA equivalence                              */
/*                                                                            */
/* w16_rhlineasm4/w16_rmhlineasm4 walk BACKWARDS with a borrow; the HD arm    */
/* walks a 16.16 pair with `-= uinc`. w16_tspritevline walks FORWARDS with a  */
/* carry; the HD arm uses `+= uinc`. Both must track the 1x kernel's own      */
/* (u,v) exactly, pixel for pixel, or the HD picture drifts off the 1x one.   */
/*****************************************************************************/

static long sweep_rh_px, sweep_rh_bad, sweep_ts_px, sweep_ts_bad;

/* The 1x rhlineasm4 walk, transcribed from a16.c (which is itself decoded
   from a_68k.s): pointer + adj, one borrow per fraction, texel read BEFORE
   the step. Reduced here to the tile-relative index it reads. */
static void ref_rh_walk(int u0, int v0, unsigned int uf0, unsigned int vf0,
	int uinc, int vinc, int ysiz, int cnt, long *out)
{
	long base = (long)u0 * ysiz + v0;		/* what engine.c passed */
	long adj = 0;
	uint32_t uf = uf0, vf = vf0;
	uint32_t uincf = (uint32_t)uinc << 16;
	uint32_t vincf = (uint32_t)vinc << 16;
	int istep = (uinc >> 16) * ysiz + (vinc >> 16);
	int i;

	for (i = 0; i < cnt; i++) {
		int bu, bv;
		out[i] = base + adj;
		bu = uf < uincf; uf -= uincf;
		bv = vf < vincf; vf -= vincf;
		base -= istep + bv;
		if (bu) adj -= ysiz;
	}
}

/* The 1x tspritevline walk, same treatment: forward, carry, ofs. */
static void ref_ts_walk(int u0, int v0, unsigned int uf0, unsigned int vf0,
	int uinc, int vinc, int ysiz, int cnt, long *out)
{
	long base = (long)u0 * ysiz + v0;
	long ofs = 0;
	uint32_t uf = uf0, vf = vf0;
	uint32_t uincf = (uint32_t)uinc << 16;
	uint32_t vincf = (uint32_t)vinc << 16;
	int istep = (vinc >> 16) + (uinc >> 16) * ysiz;
	int istep_y = istep + ysiz;
	int i;

	for (i = 0; i < cnt; i++) {
		uint32_t nu, nv;
		int cu, cv;
		out[i] = base + ofs;
		nu = uf + uincf; cu = nu < uf; uf = nu;
		nv = vf + vincf; cv = nv < vf; vf = nv;
		ofs += (cu ? istep_y : istep) + cv;
	}
}

static void sweep_rotspr_dda(void)
{
	long ref[64];
	int trial;

	for (trial = 0; trial < 20000; trial++) {
		int ysiz = 1 + (int)(rnd() % 128u);
		int u0 = (int)(rnd() % 128u);
		int v0 = (int)(rnd() % (unsigned)ysiz);
		unsigned int uf0 = rnd() & 0xFFFF0000u;
		unsigned int vf0 = rnd() & 0xFFFF0000u;
		int uinc = (int)(rnd() % 0x40000u) - 0x20000;
		int vinc = (int)(rnd() % 0x40000u) - 0x20000;
		int cnt = 1 + (int)(rnd() % 64u);
		int u16, v16, i;

		/* --- backward (rhlineasm4 / rmhlineasm4) --- */
		ref_rh_walk(u0, v0, uf0, vf0, uinc, vinc, ysiz, cnt, ref);
		u16 = hd_rs_coord(u0, uf0);
		v16 = hd_rs_coord(v0, vf0);
		for (i = 0; i < cnt; i++) {
			long got = (long)(u16 >> 16) * ysiz + (v16 >> 16);
			sweep_rh_px++;
			if (got != ref[i]) sweep_rh_bad++;
			u16 -= uinc;
			v16 -= vinc;
		}

		/* --- forward (tspritevline) --- */
		ref_ts_walk(u0, v0, uf0, vf0, uinc, vinc, ysiz, cnt, ref);
		u16 = hd_rs_coord(u0, uf0);
		v16 = hd_rs_coord(v0, vf0);
		for (i = 0; i < cnt; i++) {
			long got = (long)(u16 >> 16) * ysiz + (v16 >> 16);
			sweep_ts_px++;
			if (got != ref[i]) sweep_ts_bad++;
			u16 += uinc;
			v16 += vinc;
		}
	}
}

/* hd_rs_split must invert engine.c's (bx>>16)*ysiz + (by>>16). */
static long sweep_split_n, sweep_split_bad;

static void sweep_rs_split(void)
{
	int trial;

	for (trial = 0; trial < 100000; trial++) {
		int ysiz = 1 + (int)(rnd() % 512u);
		int u = (int)(rnd() % 1024u);
		int v = (int)(rnd() % (unsigned)ysiz);
		long off = (long)u * ysiz + v;
		int gu, gv;

		hd_rs_split(off, ysiz, &gu, &gv);
		sweep_split_n++;
		if (gu != u || gv != v) sweep_split_bad++;
	}
}

/*****************************************************************************/
/* Section 4b: HDT container validation -- every REJECT path                  */
/*                                                                            */
/* engine/src/mag16.c's loader is Amiga-only, so its reject paths could not  */
/* be exercised at all until hdt_header_ok/hdt_entry_ok moved into hdart.h.   */
/* This is the msc_validate_host.c precedent: build a KNOWN-GOOD container in */
/* memory, then break exactly one thing at a time and demand the specific     */
/* reason back. A validator whose rejections are untested is a validator that */
/* can silently start accepting (Opus review round 1, P2).                    */
/*****************************************************************************/

#define HDTT_TILES 3
static const int hdtt_pic[HDTT_TILES] = { 7, 40, 900 };
static const int hdtt_w[HDTT_TILES]   = { 8, 10,  64 };
static const int hdtt_h[HDTT_TILES]   = { 8, 12,  32 };
#define HDTT_CRC 0xA0D2E3B5UL
#define HDTT_MAXTILES 6144UL

static void hdtt_put16(unsigned char *p, unsigned int v)
{ p[0] = (unsigned char)(v >> 8); p[1] = (unsigned char)v; }
static void hdtt_put32(unsigned char *p, unsigned long v)
{
	p[0] = (unsigned char)(v >> 24); p[1] = (unsigned char)(v >> 16);
	p[2] = (unsigned char)(v >> 8);  p[3] = (unsigned char)v;
}

/* Build the good header + index. Returns the total file length. */
static unsigned long hdtt_build(unsigned char *hdr, unsigned char *idx)
{
	unsigned long payload = 0;
	int i;

	for (i = 0; i < HDTT_TILES; i++) {
		hdtt_put16(idx + i * HDT_ENTBYTES, (unsigned int)hdtt_pic[i]);
		hdtt_put16(idx + i * HDT_ENTBYTES + 2, 0);
		hdtt_put32(idx + i * HDT_ENTBYTES + 4, payload);
		payload += hdt_tilebytes(hdtt_w[i], hdtt_h[i]);
	}
	memcpy(hdr, HDT_MAGIC, HDT_MAGICBYTES);
	hdtt_put16(hdr + 4, HDT_VERSION);
	hdtt_put16(hdr + 6, 0);
	hdtt_put32(hdr + 8, HDTT_TILES);
	hdtt_put32(hdr + 12, payload);
	hdtt_put32(hdr + 16, HDTT_CRC);
	return (unsigned long)HDT_HDRBYTES
	     + (unsigned long)HDTT_TILES * HDT_ENTBYTES + payload;
}

/* Run the whole container through the validators exactly as the loader does.
   Returns HDT_OK or the first reason. */
static int hdtt_validate(const unsigned char *hdr, const unsigned char *idx,
	unsigned long filelen, const int *aw, const int *ah)
{
	unsigned long count = 0, payloadbytes = 0, expect = 0;
	long lastpic = -1;
	int r, i;

	r = hdt_header_ok(hdr, filelen, HDTT_CRC, HDTT_MAXTILES,
		&count, &payloadbytes);
	if (r != HDT_OK) return r;
	for (i = 0; i < (int)count; i++) {
		r = hdt_entry_ok(idx + (long)i * HDT_ENTBYTES, lastpic, expect,
			payloadbytes, aw[i], ah[i], HDTT_MAXTILES, &expect, &lastpic);
		if (r != HDT_OK) return r;
	}
	if (expect != payloadbytes) return HDT_BAD_GEOMETRY;
	return HDT_OK;
}

static void test_hdt_validation(void)
{
	unsigned char hdr[HDT_HDRBYTES], idx[HDT_ENTBYTES * HDTT_TILES];
	int aw[HDTT_TILES], ah[HDTT_TILES];
	unsigned long len;
	int i;

	for (i = 0; i < HDTT_TILES; i++) { aw[i] = hdtt_w[i]; ah[i] = hdtt_h[i]; }

#define HDTT_CASE(what, want) do { \
		int got__; \
		len = hdtt_build(hdr, idx); \
		for (i = 0; i < HDTT_TILES; i++) { aw[i] = hdtt_w[i]; ah[i] = hdtt_h[i]; } \
		what; \
		got__ = hdtt_validate(hdr, idx, len, aw, ah); \
		CHECK(got__ == (want), "hdt validation: got '%s', want '%s' (%s)", \
			hdt_reason(got__), hdt_reason(want), #what); \
	} while (0)

	/* The unbroken container must pass -- otherwise every case below would
	   "pass" for the wrong reason. */
	HDTT_CASE((void)0, HDT_OK);

	HDTT_CASE(hdr[1] = 'X', HDT_BAD_MAGIC);
	HDTT_CASE(hdtt_put16(hdr + 4, 2), HDT_BAD_VERSION);
	HDTT_CASE(hdtt_put16(hdr + 4, 0), HDT_BAD_VERSION);
	HDTT_CASE(hdtt_put16(hdr + 6, 1), HDT_BAD_RESERVED);
	HDTT_CASE(hdtt_put32(hdr + 16, HDTT_CRC ^ 1), HDT_BAD_ARTCRC);

	/* Counts: zero, past MAXTILES, zero payload, oversize payload. */
	HDTT_CASE(hdtt_put32(hdr + 8, 0), HDT_BAD_COUNTS);
	HDTT_CASE(hdtt_put32(hdr + 8, HDTT_MAXTILES + 1), HDT_BAD_COUNTS);
	HDTT_CASE(hdtt_put32(hdr + 12, 0), HDT_BAD_COUNTS);
	HDTT_CASE(hdtt_put32(hdr + 12, 0x80000000UL), HDT_BAD_COUNTS);

	/* Length: truncated, and one byte too long. */
	HDTT_CASE(len -= 1, HDT_BAD_LENGTH);
	HDTT_CASE(len += 1, HDT_BAD_LENGTH);

	/* Index: reserved, range, order, and the three ways an entry can fail
	   to tile the payload. */
	HDTT_CASE(hdtt_put16(idx + HDT_ENTBYTES + 2, 1), HDT_BAD_ENTRESERVED);
	HDTT_CASE(hdtt_put16(idx + HDT_ENTBYTES, (unsigned int)HDTT_MAXTILES),
		HDT_BAD_PICNUM);
	HDTT_CASE(hdtt_put16(idx + HDT_ENTBYTES, (unsigned int)hdtt_pic[0]),
		HDT_BAD_ORDER);
	HDTT_CASE(hdtt_put16(idx + 2 * HDT_ENTBYTES, 1), HDT_BAD_ORDER);
	HDTT_CASE(hdtt_put32(idx + HDT_ENTBYTES + 4, 1), HDT_BAD_GEOMETRY);
	HDTT_CASE(hdtt_put32(idx + HDT_ENTBYTES + 4, 0), HDT_BAD_GEOMETRY);

	/* Geometry against the RUNNING ART: a tile the sidecar claims but this
	   ART does not have, one whose size moved, and one over the 1024 cap.
	   This is the check that makes a sidecar built for a different GRP a
	   detectable whole-file error rather than a per-entry guess. */
	HDTT_CASE(aw[1] = 0, HDT_BAD_NOART);
	HDTT_CASE(ah[1] = 0, HDT_BAD_NOART);
	HDTT_CASE(aw[1] = 2048, HDT_BAD_NOART);
	HDTT_CASE(aw[1] = hdtt_w[1] + 1, HDT_BAD_GEOMETRY);
	HDTT_CASE(ah[2] = hdtt_h[2] * 2, HDT_BAD_GEOMETRY);

	/* Payload bytes no entry claims: the header says more than the index
	   tiles. Caught by the loader's trailing expect != payloadbytes test. */
	HDTT_CASE(hdtt_put32(hdr + 12, hdt_be32(hdr + 12) + 4); len += 4,
		HDT_BAD_GEOMETRY);

#undef HDTT_CASE

	/*
	 * The index-size bound must be a DIVISION, applied BEFORE any multiply.
	 * On the Amiga's 32-bit long, count * HDT_ENTBYTES for a count near 2^29
	 * wraps and would satisfy a post-multiply test outright. MAXTILES is
	 * what normally rejects such a count, so the division has to be checked
	 * on its own, with a permissive maxtiles -- otherwise deleting it leaves
	 * every case above green.
	 */
	{
		unsigned char h2[HDT_HDRBYTES], i2[HDT_ENTBYTES * HDTT_TILES];
		unsigned long c2 = 0, p2 = 0;
		int r2;

		hdtt_build(h2, i2);
		hdtt_put32(h2 + 8, 0x30000000UL);
		r2 = hdt_header_ok(h2, 0xFFFFFFFFUL, HDTT_CRC, 0xFFFFFFFFUL, &c2, &p2);
		CHECK(r2 == HDT_BAD_COUNTS,
			"hdt: count 0x30000000 accepted (%s) -- the index-size bound "
			"must be a division, not a multiply", hdt_reason(r2));
	}
}

/*****************************************************************************/
/* Section 5: an independent HDT parse                                        */
/*                                                                            */
/* Reads a file the packer wrote, with its own big-endian decode and its own  */
/* geometry rules -- never sheetpack.c's writer code. Used by                  */
/* tools/test_sheetpack.sh; a no-op when no path is given.                    */
/*****************************************************************************/

static unsigned long be32(const unsigned char *p)
{
	return ((unsigned long)p[0] << 24) | ((unsigned long)p[1] << 16)
	     | ((unsigned long)p[2] << 8) | (unsigned long)p[3];
}

static unsigned int be16(const unsigned char *p)
{
	return ((unsigned int)p[0] << 8) | (unsigned int)p[1];
}

/*
 * argv: <hdt> <artcrc-hex> then triples "<picnum>:<tilew>:<tileh>" naming
 * every tile the file is expected to carry, in order. Verifies the header,
 * that the index is sorted and non-overlapping, that each entry's payload
 * bytes are exactly 2w*2h, and that payloadbytes accounts for all of them
 * with nothing left over.
 */
static int hdt_parse_main(int argc, char **argv)
{
	FILE *f = fopen(argv[2], "rb");
	unsigned char hdr[HDT_HDRBYTES];
	unsigned char *idx;
	unsigned long count, payloadbytes, artcrc, expcrc, expect;
	long flen;
	int i, nexp = argc - 4;

	if (!f) { fprintf(stderr, "cannot open %s\n", argv[2]); return 1; }
	if (fread(hdr, 1, HDT_HDRBYTES, f) != HDT_HDRBYTES) {
		fprintf(stderr, "short header\n"); fclose(f); return 1;
	}
	if (memcmp(hdr, HDT_MAGIC, HDT_MAGICBYTES) != 0) {
		fprintf(stderr, "bad magic\n"); fclose(f); return 1;
	}
	if (be16(hdr + 4) != HDT_VERSION) {
		fprintf(stderr, "version %u, want %d\n", be16(hdr + 4), HDT_VERSION);
		fclose(f); return 1;
	}
	if (be16(hdr + 6) != 0) { fprintf(stderr, "reserved not zero\n"); fclose(f); return 1; }
	count        = be32(hdr + 8);
	payloadbytes = be32(hdr + 12);
	artcrc       = be32(hdr + 16);
	expcrc = strtoul(argv[3], NULL, 16);
	if (artcrc != expcrc) {
		fprintf(stderr, "artcrc %08lx, want %08lx\n", artcrc, expcrc);
		fclose(f); return 1;
	}
	if ((long)count != nexp) {
		fprintf(stderr, "count %lu, want %d\n", count, nexp);
		fclose(f); return 1;
	}

	idx = (unsigned char *)malloc(count * HDT_ENTBYTES + 1);
	if (!idx) { fclose(f); return 1; }
	if (fread(idx, 1, count * HDT_ENTBYTES, f) != count * HDT_ENTBYTES) {
		fprintf(stderr, "short index\n"); free(idx); fclose(f); return 1;
	}
	fseek(f, 0, SEEK_END);
	flen = ftell(f);
	fclose(f);

	if ((unsigned long)flen != HDT_HDRBYTES + count * HDT_ENTBYTES + payloadbytes) {
		fprintf(stderr, "length %ld, want %lu\n", flen,
			(unsigned long)(HDT_HDRBYTES + count * HDT_ENTBYTES + payloadbytes));
		free(idx); return 1;
	}

	expect = 0;
	for (i = 0; i < nexp; i++) {
		int wantpic, wantw, wanth;
		unsigned int gotpic = be16(idx + (long)i * HDT_ENTBYTES);
		unsigned long gotoff = be32(idx + (long)i * HDT_ENTBYTES + 4);
		unsigned long want;

		if (sscanf(argv[4 + i], "%d:%d:%d", &wantpic, &wantw, &wanth) != 3) {
			fprintf(stderr, "bad expectation '%s'\n", argv[4 + i]);
			free(idx); return 1;
		}
		if (be16(idx + (long)i * HDT_ENTBYTES + 2) != 0) {
			fprintf(stderr, "entry %d reserved not zero\n", i);
			free(idx); return 1;
		}
		if ((int)gotpic != wantpic) {
			fprintf(stderr, "entry %d picnum %u, want %d\n", i, gotpic, wantpic);
			free(idx); return 1;
		}
		if (gotoff != expect) {
			fprintf(stderr, "entry %d offset %lu, want %lu\n", i, gotoff, expect);
			free(idx); return 1;
		}
		want = hdt_tilebytes(wantw, wanth);
		expect += want;
	}
	if (expect != payloadbytes) {
		fprintf(stderr, "payloadbytes %lu, entries account for %lu\n",
			payloadbytes, expect);
		free(idx); return 1;
	}
	free(idx);
	printf("hdt parse: %lu entries, %lu payload bytes, artcrc %08lx -- OK\n",
		count, payloadbytes, artcrc);
	return 0;
}

/*
 * argv: <hdt> <picnum> <tilew> <tileh> <x> <y> <expected index>
 * Reads one texel of one entry's 2x payload straight out of the file with
 * this file's own column-major rule.
 */
static int hdt_texel_main(int argc, char **argv)
{
	FILE *f = fopen(argv[2], "rb");
	unsigned char hdr[HDT_HDRBYTES];
	unsigned long count, i, off = 0;
	int wantpic = atoi(argv[3]), w = atoi(argv[4]), h = atoi(argv[5]);
	int x = atoi(argv[6]), y = atoi(argv[7]), want = atoi(argv[8]);
	int found = 0, got;
	unsigned char b;

	(void)argc;
	if (!f) { fprintf(stderr, "cannot open %s\n", argv[2]); return 1; }
	if (fread(hdr, 1, HDT_HDRBYTES, f) != HDT_HDRBYTES) { fclose(f); return 1; }
	count = be32(hdr + 8);
	for (i = 0; i < count; i++) {
		unsigned char ent[HDT_ENTBYTES];
		if (fread(ent, 1, HDT_ENTBYTES, f) != HDT_ENTBYTES) { fclose(f); return 1; }
		if ((int)be16(ent) == wantpic) { off = be32(ent + 4); found = 1; }
	}
	if (!found) { fprintf(stderr, "picnum %d not in file\n", wantpic); fclose(f); return 1; }
	if (fseek(f, (long)(HDT_HDRBYTES + count * HDT_ENTBYTES + off
		+ (unsigned long)x * (unsigned long)(h * 2) + (unsigned long)y), SEEK_SET) != 0) {
		fclose(f); return 1;
	}
	if (fread(&b, 1, 1, f) != 1) { fclose(f); return 1; }
	fclose(f);
	got = (int)b;
	(void)w;
	if (got != want) {
		fprintf(stderr, "hdt texel (%d,%d) of pic %d = %d, want %d\n",
			x, y, wantpic, got, want);
		return 1;
	}
	printf("hdt texel (%d,%d) of pic %d = %d -- OK\n", x, y, wantpic, got);
	return 0;
}

/*****************************************************************************/

int main(int argc, char **argv)
{
	if (argc > 2 && strcmp(argv[1], "--hdt-parse") == 0)
		return hdt_parse_main(argc, argv);
	if (argc > 2 && strcmp(argv[1], "--hdt-texel") == 0)
		return hdt_texel_main(argc, argv);

	printf("== hdart host tests ==\n\n");

	test_idx2_golden();
	test_vline_golden();
	test_hline_golden();
	test_rotspr_golden();
	test_texel_clamp_golden();
	test_row_vline_golden();
	test_hdt_validation();

	sweep_range_invariant();
	sweep_maggie_agreement();
	sweep_2d_lane_agreement();
	sweep_rotspr_dda();
	sweep_rs_split();
	sweep_single_period();

#ifdef HDART_MUTATE
	/* Section 6: prove the goldens can fail. */
	CHECK(model_vline(7, 200, 0x0A000000u, 26, 64, 64) == 1926,
		"mutation check: deliberately wrong golden");
#endif

	printf("range invariant sweep: %ld trials, %ld wrong value, %ld broke "
		"hd>>1 == idx1x\n", sweep_range_n, sweep_range_bad, sweep_range_halfbad);
	printf("maggie agreement: wall u %ld/%ld bad, wall v %ld/%ld bad, "
		"flat %ld/%ld bad\n", sweep_wallu_bad, sweep_wallu_n,
		sweep_wallv_bad, sweep_wallv_n, sweep_flat_bad, sweep_flat_n);
	printf("2D lane agreement: %ld cases, %ld bad, %ld landed on an EVEN "
		"sub-column\n", sweep_2dlane_n, sweep_2dlane_bad, sweep_2dlane_even);
	printf("rotatesprite DDA: backward %ld px (%ld bad), forward %ld px "
		"(%ld bad)\n", sweep_rh_px, sweep_rh_bad, sweep_ts_px, sweep_ts_bad);
	printf("rs_split sweep: %ld trials, %ld bad\n", sweep_split_n, sweep_split_bad);
	printf("single-period sweep: %ld extents (2..1024), %ld would need more "
		"than one period\n", sweep_period_n, sweep_period_bad);

	CHECK(sweep_range_bad == 0, "hd_idx2 is not coord >> (shift-1) in %ld cases",
		sweep_range_bad);
	CHECK(sweep_range_halfbad == 0, "hd_idx2 broke hd>>1 == idx1x in %ld cases",
		sweep_range_halfbad);
	CHECK(sweep_wallu_bad == 0, "CPU wall sub-column disagrees with "
		"mag16_wallspan in %ld cases", sweep_wallu_bad);
	CHECK(sweep_2dlane_bad == 0, "the 2D CPU lane's sub-column disagrees with "
		"the 2D span-IR emitter's in %ld cases", sweep_2dlane_bad);
	CHECK(sweep_2dlane_even > 10000, "2D lane agreement: only %ld even "
		"sub-columns -- the sweep is not exercising the recovery",
		sweep_2dlane_even);
	CHECK(sweep_wallv_bad == 0, "CPU wall sub-row disagrees with "
		"mag16_wallspan in %ld cases", sweep_wallv_bad);
	CHECK(sweep_flat_bad == 0, "CPU flat sub-texel disagrees with "
		"mag16_flatspan in %ld cases", sweep_flat_bad);
	CHECK(sweep_rh_bad == 0, "the HD 16.16 walk left the 1x rhlineasm4 walk "
		"in %ld pixels", sweep_rh_bad);
	CHECK(sweep_ts_bad == 0, "the HD 16.16 walk left the 1x tspritevline walk "
		"in %ld pixels", sweep_ts_bad);
	CHECK(sweep_split_bad == 0, "hd_rs_split failed to invert engine.c's "
		"offset in %ld cases", sweep_split_bad);
	CHECK(sweep_period_bad == 0, "hd_row_vline's single subtract is not exact "
		"for %ld extents -- the repeat would leave the index out of period",
		sweep_period_bad);

	if (failures) {
		fprintf(stderr, "\n%d CHECK(S) FAILED\n", failures);
		return 1;
	}
	printf("\nALL HDART HOST TESTS PASSED\n");
	return 0;
}
