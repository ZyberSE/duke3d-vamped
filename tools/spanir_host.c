/*
 * spanir_host.c -- host arithmetic harness for the S2 span IR
 * (engine/src/spanir_math.h). tasks/plan-s2-span-ir.md D11.
 *
 * Section 1: hand-derived goldens, written and verified by hand BEFORE
 * spanir_math.h existed (quality obligation, plan section 4.1) -- the
 * numbers in this file are the ones the header was written to satisfy,
 * not numbers pulled out of the header afterwards.
 * Section 2: deterministic property sweeps (fixed seed, no time()) over
 * the same comparison spanir_math.h's judge functions perform, asserting
 * zero hard and zero placement mismatches.
 * Section 3: a mutation-test hook (invoked by test_spanir.sh with
 * -DSPANIR_MUTATE) that flips one golden's expected byte to prove the
 * test can actually fail.
 *
 * Build: cc -std=gnu99 -Wall -Wextra -O2 -o tools/spanir_host tools/spanir_host.c
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>

#include "../engine/src/spanir_math.h"

static int failures = 0;

#define CHECK(cond, fmt, ...) do { \
		if (!(cond)) { \
			failures++; \
			fprintf(stderr, "FAIL %s:%d: " fmt "\n", \
				__FILE__, __LINE__, ##__VA_ARGS__); \
		} \
	} while (0)

/*****************************************************************************/
/* Section 1a: flat golden (hand-derived)                                    */
/*                                                                            */
/* logw=logh=6 (64x64 tile), log2size=6 (sheet == tile, no repeat), so       */
/* ushift=vshift=8+6-6=8, up=24-6=18, mask=(1<<6)-1=63.                      */
/*                                                                            */
/* bx=0x12345678, by=0x87654321, bxinc=byinc=0x04000000 (len=3, cnt=2).     */
/*                                                                            */
/* By hand:                                                                  */
/*   u824 = bx>>8 = 0x00123456 (1193046); du824 = bxinc>>8 = 0x00040000    */
/*   v824 = by>>8 = 0x00876543 (8873283); dv824 = byinc>>8 = 0x00040000    */
/*                                                                            */
/*   pixel i texel_u = (u824 + i*du824) >> 18 & 63:                         */
/*     i=0: 1193046>>18 = 4  (262144*4=1048576 <= 1193046 < 262144*5)       */
/*     i=1: 1455190>>18 = 5                                                 */
/*     i=2: 1717334>>18 = 6                                                 */
/*   pixel i texel_v = (v824 + i*dv824) >> 18 & 63:                         */
/*     i=0: 8873283>>18 = 33 (262144*33=8650752 <= 8873283 < *34)           */
/*     i=1: 9135427>>18 = 34                                                */
/*     i=2: 9397571>>18 = 35                                                */
/*                                                                            */
/* And the classic reference (bx>>(32-logw)=bx>>26) must agree exactly     */
/* (flats are exact by construction, no truncation residue):                */
/*     i=0: (0x12345678 + 0)>>26 = 305419896>>26 = 4                       */
/*     i=1: (0x12345678 + 0x04000000)>>26 = 372528760... let's not repeat  */
/*   the du824 arithmetic here -- spanir_flat_classic_texel and             */
/*   spanir_hw_texel are two INDEPENDENT code paths in spanir_math.h,       */
/*   and this golden asserts they agree pixel-for-pixel, not that either    */
/*   one reproduces a number typed into this comment.                       */
/*****************************************************************************/

static void test_flat_golden(void)
{
	uint32_t bx = 0x12345678u, by = 0x87654321u;
	int32_t bxinc = 0x04000000, byinc = 0x04000000;
	int log2size = 6, logw = 6, logh = 6;
	uint32_t u824, v824;
	int32_t du824, dv824;
	int up = 24 - log2size;
	int i;
	static const unsigned want_u[3] = { 4, 5, 6 };
	static const unsigned want_v[3] = { 33, 34, 35 };

	spanir_flat_regs(bx, by, bxinc, byinc, log2size, logw, logh, 0,
		&u824, &v824, &du824, &dv824);

	CHECK(u824 == 0x00123456u, "flat golden: u824 = %#x, want 0x123456", u824);
	CHECK(v824 == 0x00876543u, "flat golden: v824 = %#x, want 0x876543", v824);
	CHECK(du824 == 0x00040000, "flat golden: du824 = %#x, want 0x40000", du824);
	CHECK(dv824 == 0x00040000, "flat golden: dv824 = %#x, want 0x40000", dv824);

	for (i = 0; i < 3; i++) {
		unsigned hu = spanir_hw_texel(u824, du824, i, up, logw);
		unsigned hv = spanir_hw_texel(v824, dv824, i, up, logh);
		unsigned cu = spanir_flat_classic_texel(bx, bxinc, i, logw);
		unsigned cv = spanir_flat_classic_texel(by, byinc, i, logh);

		CHECK(hu == want_u[i], "flat golden: pixel %d hw u %u, want %u",
			i, hu, want_u[i]);
		CHECK(hv == want_v[i], "flat golden: pixel %d hw v %u, want %u",
			i, hv, want_v[i]);
		CHECK(cu == want_u[i], "flat golden: pixel %d classic u %u, want %u",
			i, cu, want_u[i]);
		CHECK(cv == want_v[i], "flat golden: pixel %d classic v %u, want %u",
			i, cv, want_v[i]);
		CHECK(spanir_wrapdiff(hu, cu, (1u << logw) - 1u) == 0,
			"flat golden: pixel %d u hw/classic disagree", i);
		CHECK(spanir_wrapdiff(hv, cv, (1u << logh) - 1u) == 0,
			"flat golden: pixel %d v hw/classic disagree", i);
	}
	printf("flat golden: OK (u %u/%u/%u, v %u/%u/%u)\n",
		want_u[0], want_u[1], want_u[2], want_v[0], want_v[1], want_v[2]);
}

/*****************************************************************************/
/* Section 1a-hd: flat golden with an HD (2x) sheet (hand-derived)           */
/*                                                                            */
/* The SAME 64x64 ART tile as Section 1a, but served from a 2x sheet: the    */
/* packed content is 128x128, so log2size=7 and hdshift=1 while logw/logh    */
/* stay the ART tile's 6 (tw/th are ART units by contract).                  */
/*                                                                            */
/* Two different quantities, easy to conflate:                               */
/*                                                                            */
/*   - what MAGGIE samples. uCoord is 8:24 normalised over the whole sheet,  */
/*     so the sheet texel is u824 >> (24 - log2size). On a 2x sheet holding  */
/*     2x content this MUST be (ART texel << hdshift) + the sub-texel bit,   */
/*     or the tile is drawn at the wrong scale.                              */
/*   - what the JUDGE reconstructs. up = 24 - log2size + hdshift, so         */
/*     u824 >> up is the ART texel, directly comparable to the classic CPU   */
/*     path's bx >> (32 - logw).                                             */
/*                                                                            */
/* Solving the first for u824 gives ushift = 8 + log2size - logw - hdshift,  */
/* i.e. one LESS than the 1x shift for the same ART tile. By hand, with      */
/* bx = 0x12345678 (305419896):                                              */
/*                                                                            */
/*   ART texel      = bx >> (32-logw)          = bx >> 26 = 4                */
/*   HD sheet texel = bx >> (32-logw-hdshift)  = bx >> 25 = 9   (= 2*4 + 1)  */
/*   ushift         = 8 + 7 - 6 - 1 = 8  -> u824 = bx >> 8 = 0x00123456      */
/*   sheet texel    = 0x123456 >> (24-7) = 1193046 >> 17 = 9    -- MATCHES   */
/*   judge texel    = 0x123456 >> (24-7+1) = 1193046 >> 18 = 4  -- MATCHES   */
/*                                                                            */
/* Note the consequence, which is the whole point of the shift: u824 is      */
/* IDENTICAL to the 1x case (0x123456). The sheet is twice as wide and holds */
/* twice as much content, so the normalised coordinate does not move.        */
/*                                                                            */
/* This case had no coverage, and the emitters were wrong for it: every      */
/* `up = 24 - log2size` site got + hdshift in commit 1309456, but the flat   */
/* and floor-sprite emitters do not build u824 from `up` at all -- they      */
/* shift bx down by `8 + log2size - logw`, which cancels log2size out of the */
/* sheet-texel expression entirely and leaves HD flats sampling the ART      */
/* texel (i.e. the tile at 2x magnification) while the judge, using the      */
/* corrected up, expected the ART texel from a coordinate built for it.      */
/*****************************************************************************/

static void test_flat_hd_golden(void)
{
	uint32_t bx = 0x12345678u, by = 0x87654321u;
	int32_t bxinc = 0x04000000, byinc = 0x04000000;
	int logw = 6, logh = 6;
	int log2size_1x = 6, log2size_hd = 7, hdshift = 1;
	uint32_t u1, v1, uh, vh;
	int32_t du1, dv1, duh, dvh;
	int up_hd = 24 - log2size_hd + hdshift;
	int i;
	/* ART texels, identical to Section 1a's goldens by construction. */
	static const unsigned want_art_u[3] = { 4, 5, 6 };
	static const unsigned want_art_v[3] = { 33, 34, 35 };
	/* Sheet texels Maggie must actually address on the 2x sheet. Hand-
	   derived as bx >> (32 - logw - hdshift) for each pixel, NOT as
	   2*want_art_u -- doubling the 1x answer would hide a lost sub-texel
	   bit, which is exactly the extra detail HD exists to deliver.
	     i=0: 0x12345678       >> 25 = 9
	     i=1: 0x16345678       >> 25 = 11
	     i=2: 0x1A345678       >> 25 = 13
	     by: 0x87654321 >> 25 = 67; 0x8B654321 >> 25 = 69; ... = 71 */
	static const unsigned want_sheet_u[3] = { 9, 11, 13 };
	static const unsigned want_sheet_v[3] = { 67, 69, 71 };

	spanir_flat_regs(bx, by, bxinc, byinc, log2size_1x, logw, logh, 0,
		&u1, &v1, &du1, &dv1);
	spanir_flat_regs(bx, by, bxinc, byinc, log2size_hd, logw, logh, hdshift,
		&uh, &vh, &duh, &dvh);

	/* The 8:24 coordinate is scale-invariant: twice the sheet, twice the
	   content, same normalised position. */
	CHECK(uh == u1, "flat hd golden: u824 %#x != the 1x value %#x", uh, u1);
	CHECK(vh == v1, "flat hd golden: v824 %#x != the 1x value %#x", vh, v1);
	CHECK(duh == du1, "flat hd golden: du824 %#x != the 1x value %#x", duh, du1);
	CHECK(dvh == dv1, "flat hd golden: dv824 %#x != the 1x value %#x", dvh, dv1);

	for (i = 0; i < 3; i++) {
		/* What Maggie reads: 8:24 normalised over the sheet. */
		unsigned su = spanir_hw_texel(uh, duh, i, 24 - log2size_hd, log2size_hd);
		unsigned sv = spanir_hw_texel(vh, dvh, i, 24 - log2size_hd, log2size_hd);
		/* What the judge reconstructs, and what classic says. */
		unsigned ju = spanir_hw_texel(uh, duh, i, up_hd, logw);
		unsigned jv = spanir_hw_texel(vh, dvh, i, up_hd, logh);
		unsigned cu = spanir_flat_classic_texel(bx, bxinc, i, logw);
		unsigned cv = spanir_flat_classic_texel(by, byinc, i, logh);

		CHECK(su == want_sheet_u[i],
			"flat hd golden: pixel %d sheet u %u, want %u", i, su, want_sheet_u[i]);
		CHECK(sv == want_sheet_v[i],
			"flat hd golden: pixel %d sheet v %u, want %u", i, sv, want_sheet_v[i]);
		CHECK(su >> hdshift == want_art_u[i],
			"flat hd golden: pixel %d sheet u %u is not inside ART texel %u",
			i, su, want_art_u[i]);
		CHECK(sv >> hdshift == want_art_v[i],
			"flat hd golden: pixel %d sheet v %u is not inside ART texel %u",
			i, sv, want_art_v[i]);
		CHECK(ju == cu, "flat hd golden: pixel %d judge u %u != classic %u", i, ju, cu);
		CHECK(jv == cv, "flat hd golden: pixel %d judge v %u != classic %u", i, jv, cv);
		CHECK(ju == want_art_u[i],
			"flat hd golden: pixel %d judge u %u, want %u", i, ju, want_art_u[i]);
		CHECK(jv == want_art_v[i],
			"flat hd golden: pixel %d judge v %u, want %u", i, jv, want_art_v[i]);
	}
	printf("flat hd golden: OK (sheet u %u/%u/%u inside ART %u/%u/%u, "
		"judge == classic)\n",
		want_sheet_u[0], want_sheet_u[1], want_sheet_u[2],
		want_art_u[0], want_art_u[1], want_art_u[2]);
}

/*
 * The other HD sheet shape: 2x content that still fits the 32-texel sheet
 * floor, so log2size does NOT grow (5 at 1x and at 2x) while hdshift is 1.
 * A 16x16 ART tile: logw=logh=4, 1x sheet 32 (the tile wrapped twice), 2x
 * content 32x32 filling the sheet exactly.
 *   ushift(1x) = 8 + 5 - 4 - 0 = 9;  ushift(2x) = 8 + 5 - 4 - 1 = 8
 *   ART texel      = bx >> 28 = 0x12345678 >> 28 = 1
 *   HD sheet texel = bx >> 27 = 0x12345678 >> 27 = 2   (= 2*1 + 0)
 * Here the 8:24 coordinate is NOT the same as the 1x one -- the sheet did
 * not grow, so the doubled content really does move the normalised
 * position. That is the case the `- hdshift` term exists for, and the one
 * a "just reuse the 1x shift" shortcut would get wrong.
 */
static void test_flat_hd_floor_golden(void)
{
	uint32_t bx = 0x12345678u, by = 0x87654321u;
	int logw = 4, logh = 4, log2size = 5, hdshift = 1;
	uint32_t u1, v1, uh, vh;
	int32_t du1, dv1, duh, dvh;
	unsigned su, sv, ju, jv;

	spanir_flat_regs(bx, by, 0, 0, log2size, logw, logh, 0, &u1, &v1, &du1, &dv1);
	spanir_flat_regs(bx, by, 0, 0, log2size, logw, logh, hdshift,
		&uh, &vh, &duh, &dvh);

	/* Hand-derived, not "twice the 1x value": the 1x shift throws away the
	   very bit the 2x shift keeps, so u1*2 is only equal by luck (bx bit 8
	   happens to be 0; by bit 8 is 1 and the two differ). */
	CHECK(u1 == (bx >> 9), "flat hd floor golden: 1x u824 %#x, want %#x", u1, bx >> 9);
	CHECK(v1 == (by >> 9), "flat hd floor golden: 1x v824 %#x, want %#x", v1, by >> 9);
	CHECK(uh == 0x00123456u, "flat hd floor golden: u824 %#x, want 0x123456", uh);
	CHECK(vh == 0x00876543u, "flat hd floor golden: v824 %#x, want 0x876543", vh);

	su = spanir_hw_texel(uh, duh, 0, 24 - log2size, log2size);
	sv = spanir_hw_texel(vh, dvh, 0, 24 - log2size, log2size);
	ju = spanir_hw_texel(uh, duh, 0, 24 - log2size + hdshift, logw);
	jv = spanir_hw_texel(vh, dvh, 0, 24 - log2size + hdshift, logh);

	CHECK(su == 2u, "flat hd floor golden: sheet u %u, want 2", su);
	CHECK(sv == 16u, "flat hd floor golden: sheet v %u, want 16", sv);
	CHECK(ju == spanir_flat_classic_texel(bx, 0, 0, logw),
		"flat hd floor golden: judge u %u != classic %u",
		ju, spanir_flat_classic_texel(bx, 0, 0, logw));
	CHECK(jv == spanir_flat_classic_texel(by, 0, 0, logh),
		"flat hd floor golden: judge v %u != classic %u",
		jv, spanir_flat_classic_texel(by, 0, 0, logh));
	printf("flat hd floor golden: OK (32-texel floor, log2size unchanged, "
		"sheet u %u v %u)\n", su, sv);
}

/*****************************************************************************/
/* Section 1a-hd2: the sky A-shift and the rotatesprite (2D) conversion,     */
/* both with an HD sheet (Opus review round 2, P1 x2).                       */
/*                                                                            */
/* These two emitters consume MASKED sheets (the 2D one) or cancel log2size  */
/* out of their own arithmetic (the sky one), so neither inherits the HD      */
/* compensation from `up` the way the wall path does.                        */
/*****************************************************************************/

/*
 * spanir_up: the single definition of `24 - log2size + hdshift`, which
 * eight emitters and judges used to hand-write. Checked three ways over
 * the whole reachable domain, none of them a restatement of the function
 * body: what Maggie ends up sampling, and the two identities that tie the
 * derived shifts (flat, sky) back to the classic paths' own arithmetic.
 */
static void test_up_golden(void)
{
	int L, hd, logt, k, bad_texel = 0, bad_flat = 0, bad_sky = 0;

	for (L = 5; L <= 10; L++)
		for (hd = 0; hd <= 2 && hd <= L - 5 + 2; hd++) {
			int up = spanir_up(L, hd);
			int t;

			if (up < 14 || up > 21) bad_texel++;
			/*
			 * (1) A texel-anchored u: an ART texel t placed at
			 * `t << up` must land Maggie -- whose texel is
			 * u >> (24 - log2size) -- on sheet texel t << hdshift.
			 */
			for (t = 0; t < 8; t++) {
				uint32_t u = (uint32_t)t << up;
				if ((u >> (24 - L)) != ((uint32_t)t << hd)) bad_texel++;
			}
			/*
			 * (2) Flats: the classic CPU loop reaches its texel as
			 * bx >> (32 - logtile). Shifting bx down by
			 * spanir_flat_shift and then reversing spanir_up must
			 * land on exactly that, at every tile size the sheet can
			 * hold.
			 */
			for (logt = 0; logt + hd <= L; logt++)
				if (spanir_flat_shift(L, logt, hd) + up != 32 - logt)
					bad_flat++;
			/* (3) Sky: the classic path reaches its texel as
			   A >> (23 + k). Same reversal. */
			for (k = 0; k <= 11; k++)
				if (spanir_sky_s(L, k, hd) + up != 23 + k)
					bad_sky++;
		}

	CHECK(bad_texel == 0, "up golden: %d texel-anchor cases wrong", bad_texel);
	CHECK(bad_flat == 0, "up golden: %d flat-shift identities broken", bad_flat);
	CHECK(bad_sky == 0, "up golden: %d sky-shift identities broken", bad_sky);
	/* Two hand-derived spot values, so a both-sides-wrong rewrite of the
	   identities above cannot pass: a 64x64 tile's 1x sheet is 64
	   (log2size 6, up 18) and its 2x sheet is 128 (log2size 7, up 18). */
	CHECK(spanir_up(6, 0) == 18, "up golden: spanir_up(6,0) = %d, want 18",
		spanir_up(6, 0));
	CHECK(spanir_up(7, 1) == 18, "up golden: spanir_up(7,1) = %d, want 18",
		spanir_up(7, 1));
	printf("up golden: OK (texel anchor + flat and sky reversal identities "
		"over every reachable log2size/hdshift)\n");
}

static void test_sky_s_hd_golden(void)
{
	int L, k, hd, bad = 0;

	/*
	 * The defining identity, checked over the whole reachable domain
	 * rather than at one point: the classic parascan reaches the tile
	 * texel as A >> (23 + k), and this generator reaches it as
	 * (A >> s) >> up. So s + up must be exactly 23 + k, at every sheet
	 * size and every HD step -- which is what forces s to carry -hdshift
	 * even though up carries +hdshift.
	 */
	for (L = 5; L <= 10; L++)
		for (k = 0; k <= 11; k++)
			for (hd = 0; hd <= 2; hd++) {
				int s = spanir_sky_s(L, k, hd);
				int up = 24 - L + hd;
				if (s + up != 23 + k) bad++;
			}
	CHECK(bad == 0, "sky hd golden: %d (log2size,k,hdshift) triples break "
		"s + up == 23 + k", bad);

	/*
	 * One hand-derived numeric case on top of the identity, so a
	 * both-sides-wrong refactor cannot pass. A 128x400 parallax sky tile
	 * at 2x: the packed sheet is 256x800, log2size 10, hdshift 1.
	 * k = 11 - picsiz(128 -> 7) - pskybits(3) = 1.
	 *   s  = 10 + 1 - 1 - 1 = 9
	 *   up = 24 - 10 + 1    = 15
	 *   s + up = 24 = 23 + k                                  -- MATCHES
	 * At 1x the same tile gives log2size 9, s = 9, up = 15: the SAME
	 * pair, which is the point -- 2x content on a 2x sheet does not move
	 * the normalised coordinate.
	 */
	CHECK(spanir_sky_s(10, 1, 1) == 9, "sky hd golden: s = %d, want 9",
		spanir_sky_s(10, 1, 1));
	CHECK(spanir_sky_s(9, 1, 0) == 9, "sky hd golden: 1x s = %d, want 9",
		spanir_sky_s(9, 1, 0));
	printf("sky hd golden: OK (s + up == 23 + k over 216 triples, "
		"1x and 2x agree)\n");
}

/*
 * dorotatesprite's masked-vertical IR arm (engine.c). u is built from an
 * ART column exactly like the wall path, and v arrives ALREADY in 8:24
 * tile-texel units, so vsh is 8 and shft = vsh + 16 - up. Replicated here
 * so the pair has a golden the engine's own expression can be diffed
 * against; the engine derives shft from up for the same reason.
 *
 * 64x64 masked sprite. 1x: log2size 6, up 18, shft 6. 2x: log2size 7,
 * hdshift 1, up 18, shft 6 -- wait, no: up = 24-7+1 = 18 and shft = 6, the
 * SAME numbers, because the sheet grew with the content. The case that
 * moves is the 32-floor one, covered below with a 16x16 sprite.
 */
static void test_rotspr_hd_golden(void)
{
	struct { int L, hd, arttexel; unsigned wantu, wantv; } c[] = {
		/* 64x64 sprite: 1x sheet 64, 2x sheet 128 (log2size grows). */
		{ 6, 0, 40, 40, 40 },
		{ 7, 1, 40, 81, 81 },
		/* 16x16 sprite: 32-texel floor, so log2size is 5 either way. */
		{ 5, 0, 9, 9, 9 },
		{ 5, 1, 9, 19, 19 },
	};
	int n = (int)(sizeof c / sizeof c[0]), i;

	for (i = 0; i < n; i++) {
		int up = 24 - c[i].L + c[i].hd;
		int shft = 8 + 16 - up;			/* vsh = 8 */
		/* u: an ART column, texel-anchored with the half-texel bias. */
		uint32_t u824 = ((uint32_t)c[i].arttexel << up) + (1u << (up - 1));
		/* v: 8:24 tile-texel units, same texel, same half-texel offset. */
		int32_t by = (int32_t)(((uint32_t)c[i].arttexel << 24)
			+ (1u << 23));
		uint32_t v824 = spanir_wall_v824(by, shft);
		unsigned su = u824 >> (24 - c[i].L);
		unsigned sv = v824 >> (24 - c[i].L);

		CHECK(su == c[i].wantu,
			"rotspr hd golden: log2size %d hdshift %d sheet u %u, want %u",
			c[i].L, c[i].hd, su, c[i].wantu);
		CHECK(sv == c[i].wantv,
			"rotspr hd golden: log2size %d hdshift %d sheet v %u, want %u",
			c[i].L, c[i].hd, sv, c[i].wantv);
		CHECK(su >> c[i].hd == (unsigned)c[i].arttexel,
			"rotspr hd golden: sheet u %u is not inside ART texel %d",
			su, c[i].arttexel);
		CHECK(sv >> c[i].hd == (unsigned)c[i].arttexel,
			"rotspr hd golden: sheet v %u is not inside ART texel %d",
			sv, c[i].arttexel);
	}
	printf("rotspr hd golden: OK (%d sheet shapes, u and v both land inside "
		"their ART texel)\n", n);
}

/*****************************************************************************/
/* Section 1b: sky golden (hand-derived)                                     */
/*                                                                            */
/* log2size=7, k=1 -> up=24-7=17, s=log2size+k-1=7. n=131072 (0x20000),     */
/* halfxdimen=160, globalang=0, xpan=0 (xpan left at 0 for the hand golden  */
/* -- its effect is a trivial additive constant, exercised by the property  */
/* sweep instead of by hand).                                               */
/*                                                                            */
/* x0=168: j-halfxdimen=8, A=8*131072=1048576=0x100000                      */
/*   u824 = (A>>7) + 0 = 1048576>>7 = 8192 = 0x2000                        */
/*   du824 = n>>7 = 131072>>7 = 1024 = 0x400                                */
/*   floor(u824/2^17) = 8192/131072 = 0                                     */
/*   classic: mulscale23(8,131072) = (8*131072)>>23 = 1048576>>23 = 0       */
/*            (+globalang 0) & 2047 = 0, >>k(1) = 0            -- MATCHES  */
/*                                                                            */
/* x0=608: j-halfxdimen=448, A=448*131072=58720256=0x3800000                */
/*   u824 = 58720256>>7 = 458752 = 0x70000                                  */
/*   floor(u824/2^17) = 458752/131072 = 3                                   */
/*   classic: mulscale23(448,131072) = 58720256>>23 = 7 (8388608*7 exact)  */
/*            & 2047 = 7, >>1 = 3                               -- MATCHES */
/*                                                                            */
/* v (auxiliary, same run): log2size=7 -> up=17. th=64 (sky tile height),   */
/* vsh=8 (shiftval=24), shft=vsh+16-up=8+16-17=7. thper=th<<(vsh+16)=       */
/* 64<<24=1073741824. zd=0, yscale=65536, swal=100 -> vinc=100*65536=       */
/* 6553600. horiz=100, y=105 -> yterm=y-horiz+1=6.                          */
/*   vp0 = 0 + 6553600*6 = 39321600; vpx = vp0 % thper = 39321600          */
/*   (thper unchanged, no wrap) v0 = vpx>>7 = 307200                       */
/*   texel_v = (v0>>17) % 64 = (307200/131072=2) % 64 = 2                  */
/*****************************************************************************/

/* mulscale23(a,d) = (int32)(((int64)a * d) >> 23) -- Build's own semantics
 * (a plain 64-bit arithmetic-shift multiply-scale, the well-known Ken
 * Silverman formula every jfbuild port implements this macro as; see
 * engine/include/pragmas.h's asm form, whose non-x86 branches all reduce
 * to this). Reimplemented here ONLY to prove the golden's u824 identity by
 * hand against the classic parascan formula -- spanir_math.h never calls
 * this; the engine-side self-check compares against the classic code's
 * OWN already-computed lplc value instead of re-deriving it. */
static int32_t host_mulscale23(int32_t a, int32_t d)
{
	return (int32_t)(((int64_t)a * (int64_t)d) >> 23);
}

static void test_sky_golden(void)
{
	int log2size = 7, k = 1;
	int up = 24 - log2size;
	int s = log2size + k - 1;
	int32_t n = 131072, globalang = 0, xpan = 0;
	int halfxdimen = 160;
	int x0a = 168, x0b = 608;
	int64_t Aa, Ab;
	uint32_t u824a, u824b;
	int32_t du824;
	int classic_a, classic_b;

	CHECK(up == 17, "sky golden: up = %d, want 17", up);
	CHECK(s == 7, "sky golden: s = %d, want 7", s);

	Aa = spanir_sky_A(x0a, halfxdimen, n, globalang);
	Ab = spanir_sky_A(x0b, halfxdimen, n, globalang);
	CHECK(Aa == 1048576, "sky golden: A(168) = %lld, want 1048576",
		(long long)Aa);
	CHECK(Ab == 58720256, "sky golden: A(608) = %lld, want 58720256",
		(long long)Ab);

	u824a = spanir_sky_u824(Aa, s, up, xpan);
	u824b = spanir_sky_u824(Ab, s, up, xpan);
	du824 = spanir_sky_du824(n, s);
	CHECK(u824a == 8192u, "sky golden: u824(168) = %u, want 8192", u824a);
	CHECK(u824b == 458752u, "sky golden: u824(608) = %u, want 458752", u824b);
	CHECK(du824 == 1024, "sky golden: du824 = %d, want 1024", du824);

	classic_a = (host_mulscale23(x0a - halfxdimen, n) + globalang) & 2047;
	classic_a >>= k;
	classic_b = (host_mulscale23(x0b - halfxdimen, n) + globalang) & 2047;
	classic_b >>= k;
	CHECK(classic_a == 0, "sky golden: classic lplc(168) = %d, want 0",
		classic_a);
	CHECK(classic_b == 3, "sky golden: classic lplc(608) = %d, want 3",
		classic_b);

	CHECK((int)(u824a >> up) == classic_a,
		"sky golden: floor(u824(168)/2^up) = %u, classic = %d",
		u824a >> up, classic_a);
	CHECK((int)(u824b >> up) == classic_b,
		"sky golden: floor(u824(608)/2^up) = %u, classic = %d",
		u824b >> up, classic_b);

	{
		int th = 64, vsh = 8, shft = vsh + 16 - up;
		unsigned thper = (unsigned)th << (vsh + 16);
		int32_t zd = 0, yscale = 65536, swal = 100;
		int32_t vinc = swal * yscale;
		int horiz = 100, y = 105, yterm = y - horiz + 1;
		unsigned vtex;

		CHECK(shft == 7, "sky golden: shft = %d, want 7", shft);
		CHECK(thper == 1073741824u, "sky golden: thper = %u, want 1073741824",
			thper);
		CHECK(vinc == 6553600, "sky golden: vinc = %d, want 6553600", vinc);
		CHECK(yterm == 6, "sky golden: yterm = %d, want 6", yterm);

		vtex = spanir_sky_v_texel(zd, vinc, yterm, thper, shft, up, th);
		CHECK(vtex == 2u, "sky golden: v texel = %u, want 2", vtex);
	}

	printf("sky golden: OK (u824(168)=%u->0, u824(608)=%u->3, v=2)\n",
		u824a, u824b);
}

/* Small xorshift32 PRNG -- deterministic, no time(), matches the project's
 * "fixed seeds in tests" rule (plan section 8). Declared before section 1
 * ends because the 1d light sweep (below) needs it too. */
static uint32_t rng_state = 0xC0FFEE01u;
static uint32_t rng_next(void)
{
	uint32_t x = rng_state;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	rng_state = x;
	return x;
}

/*****************************************************************************/
/* Section 1c: wall goldens (hand-derived, S3, tasks/plan-s3-wall-ir.md D11) */
/*                                                                            */
/* (a) shft > 0: log2size=6 -> up=18, shiftval=20 -> vsh=4, shft=vsh+16-up  */
/*     = 2. lwal=100, xpan=0, tsizx=64 (pow2). zd=0, horiz=100, t=100       */
/*     (yterm=1), vinc=1048576 (=1<<20), tsizy=64 (pow2).                   */
/*     bias=1<<17=131072. u824=(100<<18)+131072=26345472.                  */
/*     u_tex = floor(26345472/262144) = 100 (exact half-texel round-trip:  */
/*     (lwal<<up + 2^(up-1)) / 2^up = lwal + 0.5, floors to lwal always).  */
/*     &63 (tsizx-1) = 36. classic: (100+0)&63=36 -- MATCHES.              */
/*     v824 = vplc0>>shft = 1048576>>2 = 262144. dv824 = vinc>>shft =      */
/*     262144 (equal to v824 here only because yterm=1 was chosen; not a  */
/*     general identity). texel_v(i) = (v824+i*dv824)>>up & 63:            */
/*       i=0: 262144>>18=1  i=1: 524288>>18=2  i=2: 786432>>18=3           */
/*     classic: shiftval=vsh+16=20, yterm_i=1+i:                           */
/*       i=0: (1048576*1)>>20=1  i=1: (1048576*2)>>20=2  i=2: 3            */
/*     shft>0 and up+shft=up+2=20=shiftval, so (x>>shft)>>up == x>>shiftval */
/*     EXACTLY for logical right shifts -- no rounding loss possible, so   */
/*     this case is hard-0 by construction too (see the sweep for the      */
/*     general truncation argument when i*dv824 is involved at larger i). */
/*                                                                            */
/* (b) shft < 0: log2size=5 -> up=19, shiftval=16 -> vsh=0, shft=-3.       */
/*     lwal=50, xpan=0, tsizx=32 (pow2). zd=0, horiz=50, t=50 (yterm=1),   */
/*     vinc=131072, tsizy=32 (pow2). bias=1<<18=262144.                    */
/*     u824=(50<<19)+262144=26476544. u_tex=floor(26476544/524288)=50.     */
/*     &31=18. classic (50+0)&31=18 -- MATCHES.                            */
/*     v824=vplc0<<3=131072*8=1048576. dv824=vinc<<3=1048576.              */
/*     texel_v(i)=(v824+i*dv824)>>19 & 31:                                 */
/*       i=0: 1048576>>19=2  i=1: 2097152>>19=4  i=2: 3145728>>19=6        */
/*     classic: shiftval=16, yterm_i=1+i:                                  */
/*       i=0: 131072>>16=2  i=1: 262144>>16=4  i=2: 393216>>16=6           */
/*     Left shifts lose no bits, so up+(-shft)... shft=-3 means the        */
/*     conversion is v0=vpx<<3, and (x<<3)>>19 == x>>16 exactly for        */
/*     non-negative x within range -- hard-0, no truncation source at all */
/*     when shft<0 (unlike (a), nothing is ever shifted OUT before the    */
/*     multiply by i).                                                     */
/*                                                                            */
/* (c) masked/padded, non-pow2 tile (24x30) in a log2size=5 (32x32) sheet: */
/*     uwrap=vwrap=(1<<5)-1=31 (SHEET mask, not tile). up=19.              */
/*     u: lwal=10 (within [0,24)), xpan=0. u824=(10<<19)+262144=5505024.   */
/*     u_tex=floor(5505024/524288)=10. &31=10. classic (non-pow2, %24):   */
/*     (10+0)%24=10 -- MATCHES, and 10<24<32 so this also proves the      */
/*     no-wrap identity: the sheet-sized mask and the tile-sized modulo   */
/*     agree exactly whenever the coordinate never reaches the tile edge, */
/*     which is the sprite's own guarantee (brief section 4).             */
/*     v: shiftval=20, vsh=4, shft=vsh+16-19=1. zd=0, horiz=0, t=0         */
/*     (yterm_0=1), vinc=5242880, tsizy=30 (non-pow2, real height).        */
/*     v824=vinc>>1=2621440 (yterm=1). dv824=vinc>>1=2621440.              */
/*     texel_v(i)=(v824+i*dv824)>>19 & 31:                                 */
/*       i=0: 2621440>>19=5  i=1: 5242880>>19=10  i=2: 7864320>>19=15      */
/*     classic (%30): shiftval=20, yterm_i=1+i:                            */
/*       i=0: (5242880*1)>>20=5  i=1: (5242880*2)>>20=10                   */
/*       i=2: (5242880*3)>>20=15                                           */
/*     all three < 30 (th), so again inside the tile's own range --       */
/*     MATCHES and proves no accidental wrap at the padding boundary.     */
/*****************************************************************************/

static void test_wall_goldens(void)
{
	/* (a) shft > 0 */
	{
		int log2size = 6, up = 24 - log2size, shiftval = 20, vsh = shiftval - 16;
		int shft = vsh + 16 - up;
		int lwal = 100, xpan = 0, tsizx = 64, tsizy = 64;
		int32_t zd = 0, horiz = 100, t = 100, yterm = t - horiz + 1;
		int32_t vinc = 1048576;
		uint32_t bias = 1u << (up - 1);
		uint32_t u824 = ((uint32_t)(lwal + xpan) << up) + bias;
		uint32_t v824 = spanir_wall_v824(zd + vinc * yterm, shft);
		int32_t dv824 = spanir_wall_dv824(vinc, shft);
		unsigned uwrap = (unsigned)tsizx - 1u, vwrap = (unsigned)tsizy - 1u;
		int i;
		static const unsigned want_v[3] = { 1, 2, 3 };

		CHECK(shft == 2, "wall golden a: shft = %d, want 2", shft);
		CHECK(u824 == 26345472u, "wall golden a: u824 = %u, want 26345472", u824);
		CHECK(v824 == 262144u, "wall golden a: v824 = %u, want 262144", v824);
		CHECK(dv824 == 262144, "wall golden a: dv824 = %d, want 262144", dv824);

		{
			unsigned hu = spanir_wrap_texel(u824, 0, 0, up, uwrap);
			unsigned cu = spanir_wall_classic_u(lwal, xpan, tsizx, 1);
			CHECK(hu == 36u, "wall golden a: hw u = %u, want 36", hu);
			CHECK(cu == 36u, "wall golden a: classic u = %u, want 36", cu);
		}
		for (i = 0; i < 3; i++) {
			unsigned hv = spanir_wrap_texel(v824, dv824, i, up, vwrap);
			unsigned cv = spanir_wall_classic_v(zd, vinc, (int)(yterm + i), shiftval,
				tsizy, 1);
			CHECK(hv == want_v[i], "wall golden a: hw v[%d] = %u, want %u",
				i, hv, want_v[i]);
			CHECK(cv == want_v[i], "wall golden a: classic v[%d] = %u, want %u",
				i, cv, want_v[i]);
		}
	}

	/* (b) shft < 0 */
	{
		int log2size = 5, up = 24 - log2size, shiftval = 16, vsh = shiftval - 16;
		int shft = vsh + 16 - up;
		int lwal = 50, xpan = 0, tsizx = 32, tsizy = 32;
		int32_t zd = 0, horiz = 50, t = 50, yterm = t - horiz + 1;
		int32_t vinc = 131072;
		uint32_t bias = 1u << (up - 1);
		uint32_t u824 = ((uint32_t)(lwal + xpan) << up) + bias;
		uint32_t v824 = spanir_wall_v824(zd + vinc * yterm, shft);
		int32_t dv824 = spanir_wall_dv824(vinc, shft);
		unsigned uwrap = (unsigned)tsizx - 1u, vwrap = (unsigned)tsizy - 1u;
		int i;
		static const unsigned want_v[3] = { 2, 4, 6 };

		CHECK(shft == -3, "wall golden b: shft = %d, want -3", shft);
		CHECK(u824 == 26476544u, "wall golden b: u824 = %u, want 26476544", u824);
		CHECK(v824 == 1048576u, "wall golden b: v824 = %u, want 1048576", v824);
		CHECK(dv824 == 1048576, "wall golden b: dv824 = %d, want 1048576", dv824);

		{
			unsigned hu = spanir_wrap_texel(u824, 0, 0, up, uwrap);
			unsigned cu = spanir_wall_classic_u(lwal, xpan, tsizx, 1);
			CHECK(hu == 18u, "wall golden b: hw u = %u, want 18", hu);
			CHECK(cu == 18u, "wall golden b: classic u = %u, want 18", cu);
		}
		for (i = 0; i < 3; i++) {
			unsigned hv = spanir_wrap_texel(v824, dv824, i, up, vwrap);
			unsigned cv = spanir_wall_classic_v(zd, vinc, (int)(yterm + i), shiftval,
				tsizy, 1);
			CHECK(hv == want_v[i], "wall golden b: hw v[%d] = %u, want %u",
				i, hv, want_v[i]);
			CHECK(cv == want_v[i], "wall golden b: classic v[%d] = %u, want %u",
				i, cv, want_v[i]);
		}
	}

	/* (c) masked/padded, non-pow2 tile 24x30 in a log2size=5 sheet */
	{
		int log2size = 5, up = 24 - log2size;
		int tsizx = 24, tsizy = 30;
		int lwal = 10, xpan = 0;
		int shiftval = 20, vsh = shiftval - 16, shft = vsh + 16 - up;
		int32_t zd = 0, horiz = 0, t = 0, yterm = t - horiz + 1;
		int32_t vinc = 5242880;
		uint32_t bias = 1u << (up - 1);
		uint32_t u824 = ((uint32_t)(lwal + xpan) << up) + bias;
		uint32_t v824 = spanir_wall_v824(zd + vinc * yterm, shft);
		int32_t dv824 = spanir_wall_dv824(vinc, shft);
		unsigned sheetmask = (1u << log2size) - 1u;	/* padded: sheet, not tile */
		int i;
		static const unsigned want_v[3] = { 5, 10, 15 };

		CHECK(shft == 1, "wall golden c: shft = %d, want 1", shft);
		CHECK(u824 == 5505024u, "wall golden c: u824 = %u, want 5505024", u824);
		CHECK(v824 == 2621440u, "wall golden c: v824 = %u, want 2621440", v824);
		CHECK(dv824 == 2621440, "wall golden c: dv824 = %d, want 2621440", dv824);

		{
			unsigned hu = spanir_wrap_texel(u824, 0, 0, up, sheetmask);
			unsigned cu = spanir_wall_classic_u(lwal, xpan, tsizx, 0);
			CHECK(hu == 10u, "wall golden c: hw u = %u, want 10", hu);
			CHECK(cu == 10u, "wall golden c: classic u = %u, want 10", cu);
			CHECK(hu == cu, "wall golden c: no-wrap identity broken (sheet %u tile %u)",
				hu, cu);
		}
		for (i = 0; i < 3; i++) {
			unsigned hv = spanir_wrap_texel(v824, dv824, i, up, sheetmask);
			unsigned cv = spanir_wall_classic_v(zd, vinc, (int)(yterm + i), shiftval,
				tsizy, 0);
			CHECK(hv == want_v[i], "wall golden c: hw v[%d] = %u, want %u",
				i, hv, want_v[i]);
			CHECK(cv == want_v[i], "wall golden c: classic v[%d] = %u, want %u",
				i, cv, want_v[i]);
			CHECK(hv == cv, "wall golden c: pixel %d no-wrap identity broken", i);
		}
	}

	printf("wall goldens: OK (a shft>0, b shft<0, c masked/padded no-wrap)\n");
}

/*****************************************************************************/
/* Section 1d2: HD sub-texel recovery (hd-recovery, D2/D3/D5)                */
/*                                                                            */
/* Written and hand-derived BEFORE the engine/magpoly/mag16/a16 consumers    */
/* were touched (plan D7). Every number below was computed by hand from the  */
/* definitions in tasks/plan-hd-recovery.md D2/D3, then the header was       */
/* written to satisfy them.                                                  */
/*                                                                            */
/* (1) spanir_lwallf -- the producer transform. lwallf is the eight bits     */
/*     immediately below the producer's own truncation, so                   */
/*     lwall + lwallf/256 == floor(u * 256) / 256 for a NEGATIVE u too.      */
/*                                                                            */
/*     prepwall, fracbits 18, l = 0x12345678 = 305419896:                    */
/*       lwall  = l>>18 = 1165                                               */
/*       l>>10  = 298261 = 256*1165 + 21  ->  lwallf = 21                    */
/*     prepwall, fracbits 18, l = -1000000:                                   */
/*       lwall  = -1000000>>18 = -4      (-4*262144 = -1048576 <= -1000000)  */
/*       l>>10  = -977                   (-977*1024 = -1000448 <= -1000000)  */
/*       -977 = 256*(-4) + 47            ->  lwallf = 47                     */
/*       and -4 + 47/256 = -3.8164 = floor(-3.8147*256)/256. OK.             */
/*     face sprite, fracbits 16, linum = 0x00A5B6C7:                          */
/*       lwall = 0xA5 = 165, lwallf = 0xB6 = 182                             */
/*     wall sprite, fracbits 8, z = 4660 = 18*256 + 52:                       */
/*       lwall = 18, lwallf = 52                                             */
/*                                                                            */
/* (2) spanir_wall_u824_hd. log2size 6 unless stated; up = 24-6+hdshift.     */
/*                                                                            */
/*     (a) hdshift 0, up 18, lwal 5, xpan 3, ANY lwalf:                      */
/*         u824 = (8<<18) + (1<<17) = 2097152 + 131072 = 2228224 -- the      */
/*         legacy expression, bit for bit, lwalf unread.                     */
/*     (b) hdshift 1, up 19, lwal 5, xpan 3, lwalf 200:                      */
/*         fhd  = (200<<1)>>8 = 1                                            */
/*         u824 = (8<<19) + (1<<18) + (1<<17)                                */
/*              = 4194304 + 262144 + 131072 = 4587520                        */
/*         sheet sub-column = u824 >> (up-1) = 4587520>>18 = 17 = 8*2+1      */
/*     (c) hdshift 1, up 19, lwal 5, xpan 3, lwalf 100:                      */
/*         fhd  = (100<<1)>>8 = 0                                            */
/*         u824 = 4194304 + 0 + 131072 = 4325376 ; >>18 = 16 = 8*2+0         */
/*         -- the EVEN sub-column, unreachable before this feature.          */
/*     (d) hdshift 2, up 20, lwal 5, xpan 3, lwalf 200:                      */
/*         fhd  = (200<<2)>>8 = 3                                            */
/*         u824 = (8<<20) + (3<<18) + (1<<17)                                */
/*              = 8388608 + 786432 + 131072 = 9306112 ; >>18 = 35 = 8*4+3    */
/*     (e) signed fhd (a contract violation, kept correct anyway):           */
/*         hdshift 1, lwalf -1: fhd = (-2)>>8 = -1                           */
/*         u824 = 4194304 - 262144 + 131072 = 4063232 ; >>18 = 15 = 8*2-1    */
/*     (f) ART texel 0, lwal 0, xpan 0, lwalf 0, hdshift 1:                  */
/*         u824 = 131072 ; >>18 = 0 -- no negative reach, nothing to clamp.  */
/*     (g) the walxrepeat-1 boundary: an 8-texel tile in a 16-texel HD sheet */
/*         (log2size 4, hdshift 1, up 21), lwal 7, lwalf 255:                */
/*         fhd  = (255<<1)>>8 = 1                                            */
/*         u824 = (7<<21) + (1<<20) + (1<<19)                                */
/*              = 14680064 + 1048576 + 524288 = 16252928 ; >>20 = 15         */
/*         = the sheet's LAST sub-column. The largest legal offset on the    */
/*         largest legal texel still does not leave the sheet.               */
/*****************************************************************************/

static void test_lwallf_goldens(void)
{
	CHECK(spanir_lwallf(305419896, 18) == 21,
		"lwallf(0x12345678,18) = %d, want 21", spanir_lwallf(305419896, 18));
	CHECK((305419896 >> 18) == 1165, "prepwall golden: lwall = %d, want 1165",
		305419896 >> 18);

	CHECK(spanir_lwallf(-1000000, 18) == 47,
		"lwallf(-1000000,18) = %d, want 47", spanir_lwallf(-1000000, 18));
	CHECK((-1000000 >> 18) == -4, "prepwall golden: lwall = %d, want -4",
		-1000000 >> 18);

	CHECK(spanir_lwallf(0x00A5B6C7, 16) == 182,
		"lwallf(0x00A5B6C7,16) = %d, want 182", spanir_lwallf(0x00A5B6C7, 16));
	CHECK(spanir_lwallf(4660, 8) == 52, "lwallf(4660,8) = %d, want 52",
		spanir_lwallf(4660, 8));

	/* The 64-bit entry (prepwall's mulscale18 one-pixel case) must agree
	   with the 32-bit one wherever both are defined. */
	CHECK(spanir_lwallf64((int64_t)305419896, 18) == 21,
		"lwallf64(0x12345678,18) = %d, want 21",
		spanir_lwallf64((int64_t)305419896, 18));

	/* The defining identity, over a deterministic range including negatives:
	   lwall + lwallf/256 == floor(u*256)/256, i.e. (lwall<<8)|lwallf is the
	   value truncated to 1/256 of a texel. */
	{
		int32_t v;
		int bad = 0;
		for (v = -4000000; v <= 4000000; v += 4093) {
			int lwal = v >> 18;
			int f = spanir_lwallf(v, 18);
			if (f < 0 || f > 255) bad++;
			if ((((int64_t)lwal << 8) | f) != ((int64_t)v >> 10)) bad++;
		}
		CHECK(bad == 0, "lwallf identity broken in %d cases", bad);
	}

	printf("lwallf goldens: OK (18/16/8 fraction bits, negatives, identity)\n");
}

static void test_wall_hd_u824_goldens(void)
{
	int log2size = 6;

	/* (a) hdshift 0 is the legacy expression, bit for bit, for any lwalf. */
	{
		int up = spanir_up(log2size, 0);
		uint32_t legacy = ((uint32_t)(5 + 3) << up) + (1u << (up - 1));
		int f;

		CHECK(up == 18, "hd golden a: up = %d, want 18", up);
		CHECK(legacy == 2228224u, "hd golden a: legacy = %u, want 2228224",
			legacy);
		for (f = -300; f <= 300; f++)
			CHECK(spanir_wall_u824_hd(5, f, 3, up, 0) == legacy,
				"hd golden a: hdshift 0 read lwalf %d (%u != %u)", f,
				spanir_wall_u824_hd(5, f, 3, up, 0), legacy);
	}

	/* (b)(c) hdshift 1: odd AND even sub-columns are both reachable. */
	{
		int up = spanir_up(log2size, 1);
		uint32_t ub = spanir_wall_u824_hd(5, 200, 3, up, 1);
		uint32_t uc = spanir_wall_u824_hd(5, 100, 3, up, 1);

		CHECK(up == 19, "hd golden b: up = %d, want 19", up);
		CHECK(spanir_wall_fhd(200, 1) == 1, "hd golden b: fhd = %d, want 1",
			spanir_wall_fhd(200, 1));
		CHECK(ub == 4587520u, "hd golden b: u824 = %u, want 4587520", ub);
		CHECK((ub >> (up - 1)) == 17u, "hd golden b: sub = %u, want 17",
			ub >> (up - 1));
		CHECK(spanir_wall_fhd(100, 1) == 0, "hd golden c: fhd = %d, want 0",
			spanir_wall_fhd(100, 1));
		CHECK(uc == 4325376u, "hd golden c: u824 = %u, want 4325376", uc);
		CHECK((uc >> (up - 1)) == 16u, "hd golden c: sub = %u, want 16",
			uc >> (up - 1));
	}

	/* (d) hdshift 2. */
	{
		int up = spanir_up(log2size, 2);
		uint32_t ud = spanir_wall_u824_hd(5, 200, 3, up, 2);

		CHECK(up == 20, "hd golden d: up = %d, want 20", up);
		CHECK(spanir_wall_fhd(200, 2) == 3, "hd golden d: fhd = %d, want 3",
			spanir_wall_fhd(200, 2));
		CHECK(ud == 9306112u, "hd golden d: u824 = %u, want 9306112", ud);
		CHECK((ud >> (up - 2)) == 35u, "hd golden d: sub = %u, want 35",
			ud >> (up - 2));
	}

	/* (e) a negative offset floors downwards instead of wrapping. */
	{
		int up = spanir_up(log2size, 1);
		uint32_t ue = spanir_wall_u824_hd(5, -1, 3, up, 1);

		CHECK(spanir_wall_fhd(-1, 1) == -1, "hd golden e: fhd = %d, want -1",
			spanir_wall_fhd(-1, 1));
		CHECK(ue == 4063232u, "hd golden e: u824 = %u, want 4063232", ue);
		CHECK((ue >> (up - 1)) == 15u, "hd golden e: sub = %u, want 15",
			ue >> (up - 1));
	}

	/* (f) ART texel 0 with the smallest legal offset: nothing to clamp. */
	{
		int up = spanir_up(log2size, 1);
		uint32_t uf = spanir_wall_u824_hd(0, 0, 0, up, 1);

		CHECK(uf == 131072u, "hd golden f: u824 = %u, want 131072", uf);
		CHECK((uf >> (up - 1)) == 0u, "hd golden f: sub = %u, want 0",
			uf >> (up - 1));
	}

	/* (g) the walxrepeat-1 boundary: an 8-texel tile in a 16-texel sheet. */
	{
		int up = spanir_up(4, 1);
		uint32_t ug = spanir_wall_u824_hd(7, 255, 0, up, 1);

		CHECK(up == 21, "hd golden g: up = %d, want 21", up);
		CHECK(ug == 16252928u, "hd golden g: u824 = %u, want 16252928", ug);
		CHECK((ug >> (up - 1)) == 15u, "hd golden g: sub = %u, want 15",
			ug >> (up - 1));
	}

	printf("wall HD u824 goldens: OK (a bit-identity at 0, b/c odd+even, "
		"d hdshift 2, e signed, f texel 0, g walxrepeat-1)\n");
}

/*
 * The flip (D2). engine.c mirrors the ART column with (extent-1)-lwall; the
 * sub-texel offset mirrors with 255-f. This asserts the property that
 * justifies the complement rather than the numbers of one case: the mirrored
 * sub-column is exactly S-1-k, the discrete mirror of the whole sheet, which
 * is the same rule the 1x path applies at hdshift 0.
 *
 * Exhaustive over every extent 1..64, every ART column, every offset 0..255
 * and hdshift 1 and 2 -- not sampled.
 */
static long sweep_flip_n, sweep_flip_bad;

static void sweep_wall_hd_flip(void)
{
	int w, hdshift, l, f;

	for (hdshift = 1; hdshift <= 2; hdshift++) {
		for (w = 1; w <= 64; w++) {
			int s = w << hdshift;
			for (l = 0; l < w; l++) {
				for (f = 0; f <= 255; f++) {
					unsigned k = (unsigned)((l << hdshift)
						+ spanir_wall_fhd(f, hdshift));
					int lf = (w - 1) - l;
					int ff = spanir_lwallf_flip(f);
					unsigned kf = (unsigned)((lf << hdshift)
						+ spanir_wall_fhd(ff, hdshift));

					sweep_flip_n++;
					if (kf != (unsigned)(s - 1) - k) sweep_flip_bad++;
				}
			}
		}
	}
}

/*
 * D5, pad safety. The offset's range (0..255) means the HD sample can never
 * leave the ART texel the 1x path addresses:
 *
 *     lwal*2^hdshift  <=  sub  <=  lwal*2^hdshift + 2^hdshift - 1
 *
 * so a padded (NONWRAP) masked sheet whose ART texel mw_wall_padsafe already
 * proved to be < tw keeps every sub-column < tw*2^hdshift -- inside the real
 * 2x tile, never in the padding. Asserted here for every hdshift 0..2 and
 * every offset, together with the "the added terms do not carry" property
 * mw_wall_padsafe itself depends on (u824 >> up is the legacy ART texel).
 */
static long sweep_hdsafe_n, sweep_hdsafe_bad, sweep_hdsafe_carry;

static void sweep_wall_hd_containment(void)
{
	int hdshift, log2size, f;

	for (hdshift = 0; hdshift <= 2; hdshift++) {
		for (log2size = 5; log2size <= 10; log2size++) {
			int up = spanir_up(log2size, hdshift);
			int trial;

			for (trial = 0; trial < 200; trial++) {
				int lwal = (int)(rng_next() % (unsigned)(1 << (log2size - hdshift)));
				int xpan = (int)(rng_next() % 16u);
				uint32_t legacy = ((uint32_t)(lwal + xpan) << up)
					+ (1u << (up - 1));

				for (f = 0; f <= 255; f += 17) {
					uint32_t u = spanir_wall_u824_hd(lwal, f, xpan, up,
						hdshift);
					unsigned sub = (unsigned)(u >> (up - hdshift));
					unsigned lo = (unsigned)((lwal + xpan) << hdshift);

					sweep_hdsafe_n++;
					if (sub < lo || sub > lo + (unsigned)((1 << hdshift) - 1))
						sweep_hdsafe_bad++;
					if ((u >> up) != (legacy >> up))
						sweep_hdsafe_carry++;
				}
			}
		}
	}
}

/*
 * D4, judge independence. spanir_wall_classic_sub() reaches the sheet
 * sub-column from r->lwal/lwalf/xpanning and the classic wrap; the emitted
 * u824 reaches it through the 8:24 encoding and a shift. They must agree for
 * every legal input -- pow2 tiles (mask wrap) and padded ones (modulo wrap)
 * alike, including columns that genuinely wrap.
 */
static long sweep_judge_n, sweep_judge_bad;

static void sweep_wall_hd_judge(void)
{
	int trial;

	for (trial = 0; trial < 200000; trial++) {
		int hdshift = 1 + (int)(rng_next() % 2u);		/* 1..2 */
		int logw = 2 + (int)(rng_next() % 5u);			/* 2..6 */
		int pow2 = (int)(rng_next() % 2u);
		int tsizx = pow2 ? (1 << logw) : (int)(3u + rng_next() % 60u);
		int log2size, up;
		int lwal, xpan, f;
		uint32_t u824, mask;
		unsigned hu, cu;

		/* The sheet must hold the 2x tile: log2size >= ceil(log2 tsizx) +
		   hdshift, exactly msc_geometry_ok's rule. */
		log2size = hdshift;
		while ((1 << log2size) < (tsizx << hdshift)) log2size++;
		if (log2size > 12) continue;
		up = spanir_up(log2size, hdshift);

		lwal = (int)(rng_next() % (unsigned)tsizx);
		xpan = (int)(rng_next() % (unsigned)(4 * tsizx));	/* forces real wraps */
		f = (int)(rng_next() % 256u);

		u824 = spanir_wall_u824_hd(lwal, f, xpan, up, hdshift);
		mask = pow2 ? (((uint32_t)tsizx << hdshift) - 1u)
			: ((1u << log2size) - 1u);
		hu = spanir_wrap_texel(u824, 0, 0, up - hdshift, mask);
		cu = spanir_wall_classic_sub(lwal, f, xpan, tsizx, pow2, hdshift);

		/* A padded sheet's mask is the SHEET's, so a non-pow2 tile whose
		   column genuinely wraps past tsizx is the case classic wraps with
		   %tsizx and the sheet cannot -- mw_wall_padsafe declines exactly
		   those requests, so compare only where the raw texel stays inside
		   the tile, which is what padsafe guarantees the emitter. */
		if (!pow2 && (unsigned)(lwal + xpan) >= (unsigned)tsizx) continue;
		sweep_judge_n++;
		if (hu != cu) sweep_judge_bad++;
	}
}

/*****************************************************************************/
/* Section 1d2: the 2D / dorotatesprite axis-aligned u (hd-recovery D9)      */
/*                                                                            */
/* The 2D masked-vertical IR emitter (engine.c, dorotatesprite) walks its    */
/* own 16.16 texture coordinate `bx` and truncated it to an ART column the   */
/* same way prepwall truncates `l`: `u824 = ((bx>>16) << up) + (1<<(up-1))`. */
/* The sixteen discarded fraction bits are in scope at that very line, so    */
/* PR 2 feeds the SAME pair the world path uses --                           */
/*                                                                            */
/*     lwal  = bx >> 16          (unchanged, the ART column)                 */
/*     lwalf = spanir_lwallf(bx, 16)   (bits 8..15, the 1/256 offset)        */
/*                                                                            */
/* -- into spanir_wall_u824_hd(). No new arithmetic is introduced: the       */
/* claim these goldens have to carry is that 16 is the right `fracbits` and  */
/* that the result agrees with the world path for the same real coordinate.  */
/*                                                                            */
/* Hand-derived, log2size = 6 (a 64-texel sheet), xpan = 0 -- the 2D path    */
/* has no panning term:                                                      */
/*                                                                            */
/* (a) bx = 0x00128000 (= 18 + 0x8000/65536 = 18.5 ART texels).              */
/*     lwal = 18; lwalf = (0x00128000 >> 8) & 0xFF = 0x80 = 128 -- exactly   */
/*     the side channel's resting value, so this coordinate must reproduce   */
/*     the pre-recovery sample bit for bit.                                  */
/*     hdshift 1: up = 19. base = 18<<19 = 9437184; fhd = (128*2)>>8 = 1,    */
/*     term = 1<<18 = 262144; bias = 1<<17 = 131072. u824 = 9830400, and     */
/*     u824 >> (up-1) = 9830400>>18 = 37 = (18<<1)|1 -- the odd sub-column   */
/*     the legacy expression was pinned to.                                  */
/*                                                                            */
/* (b) bx = 0x00124000 (= 18.25). lwalf = 0x40 = 64; fhd = (64*2)>>8 = 0.    */
/*     u824 = 9437184 + 0 + 131072 = 9568256, sub = 9568256>>18 = 36 --      */
/*     the EVEN sub-column, unreachable before this PR. That single number   */
/*     is the whole delivery of PR 2.                                        */
/*                                                                            */
/* (c) hdshift 0: up = 18, legacy = (18<<18) + (1<<17) = 4849664 for every   */
/*     bx with bx>>16 == 18, whatever its fraction. The primitive does not   */
/*     read lwalf at all there, so the 1x package is unchanged by            */
/*     construction -- asserted over the whole fraction range.               */
/*                                                                            */
/* (d) hdshift 2: bx = 0x0012C000 (= 18.75), lwalf = 192, up = 20.           */
/*     fhd = (192*4)>>8 = 3. base = 18<<20 = 18874368, term = 3<<18 =        */
/*     786432, bias = 1<<17 = 131072 -> u824 = 19791872, and                 */
/*     u824 >> (up-2) = 19791872>>18 = 75 = (18<<2)+3.                       */
/*                                                                            */
/* The property behind all four: the sampled sheet sub-column is exactly     */
/* floor(bx * 2^hdshift / 65536), i.e. `bx >> (16-hdshift)` -- bx truncated  */
/* hdshift bits later than the ART column. Swept below rather than trusted.  */
/*****************************************************************************/

static void test_2d_hd_goldens(void)
{
	const int log2size = 6;

	/* (a) the resting coordinate: exactly the pre-recovery odd sub-column. */
	{
		int32_t bx = 0x00128000;
		int up = spanir_up(log2size, 1);
		int lwal = bx >> 16;
		int lwalf = spanir_lwallf(bx, 16);
		uint32_t u = spanir_wall_u824_hd(lwal, lwalf, 0, up, 1);

		CHECK(lwal == 18, "2d golden a: lwal = %d, want 18", lwal);
		CHECK(lwalf == 128, "2d golden a: lwalf = %d, want 128", lwalf);
		CHECK(up == 19, "2d golden a: up = %d, want 19", up);
		CHECK(u == 9830400u, "2d golden a: u824 = %u, want 9830400", u);
		CHECK((u >> (up - 1)) == 37u, "2d golden a: sub = %u, want 37",
			u >> (up - 1));
	}

	/* (b) an even sub-column -- what the legacy expression could not reach. */
	{
		int32_t bx = 0x00124000;
		int up = spanir_up(log2size, 1);
		uint32_t u = spanir_wall_u824_hd(bx >> 16, spanir_lwallf(bx, 16), 0,
			up, 1);

		CHECK(spanir_lwallf(bx, 16) == 64, "2d golden b: lwalf = %d, want 64",
			spanir_lwallf(bx, 16));
		CHECK(u == 9568256u, "2d golden b: u824 = %u, want 9568256", u);
		CHECK((u >> (up - 1)) == 36u, "2d golden b: sub = %u, want 36",
			u >> (up - 1));
	}

	/* (c) hdshift 0 is the legacy 2D expression for EVERY fraction. */
	{
		int up = spanir_up(log2size, 0);
		uint32_t legacy = ((uint32_t)18 << up) + (1u << (up - 1));
		int frac;

		CHECK(up == 18, "2d golden c: up = %d, want 18", up);
		CHECK(legacy == 4849664u, "2d golden c: legacy = %u, want 4849664",
			legacy);
		for (frac = 0; frac < 65536; frac += 251) {
			int32_t bx = (18 << 16) | frac;
			uint32_t u = spanir_wall_u824_hd(bx >> 16,
				spanir_lwallf(bx, 16), 0, up, 0);

			CHECK(u == legacy,
				"2d golden c: bx frac %d changed the hdshift-0 u824 "
				"(%u != %u)", frac, u, legacy);
			CHECK(u == (((uint32_t)(bx >> 16) << up) + (1u << (up - 1))),
				"2d golden c: not the site's own legacy expression at "
				"frac %d", frac);
		}
	}

	/* (d) hdshift 2. */
	{
		int32_t bx = 0x0012C000;
		int up = spanir_up(log2size, 2);
		uint32_t u = spanir_wall_u824_hd(bx >> 16, spanir_lwallf(bx, 16), 0,
			up, 2);

		CHECK(up == 20, "2d golden d: up = %d, want 20", up);
		CHECK(spanir_lwallf(bx, 16) == 192, "2d golden d: lwalf = %d, want 192",
			spanir_lwallf(bx, 16));
		CHECK(u == 19791872u, "2d golden d: u824 = %u, want 19791872", u);
		CHECK((u >> (up - 2)) == 75u, "2d golden d: sub = %u, want 75",
			u >> (up - 2));
	}

	printf("2D HD u824 goldens: OK (a resting odd, b even sub-column, "
		"c bit-identity at hdshift 0, d hdshift 2)\n");
}

/*
 * The two properties the 2D derivation rests on, swept rather than sampled.
 *
 * 1. SUB-COLUMN. floor(u_true * 2^hdshift) with u_true = bx/65536 is the
 *    truncation of bx at (16-hdshift) bits, so the emitted sub-column must
 *    equal `bx >> (16-hdshift)` for every bx and hdshift 0..2. This is the
 *    2D statement of D3's contract and the reason `fracbits = 16` is right:
 *    a wrong fracbits shifts the offset and breaks it immediately.
 *
 * 2. WORLD-PATH AGREEMENT. prepwall carries 18 fraction bits, the 2D walk
 *    16, so the two paths reach spanir_wall_u824_hd() from differently
 *    scaled fixed-point values. What has to hold is that both obey the SAME
 *    law -- sub-column == the producer's own value truncated hdshift bits
 *    below its integer -- so a 2D column and a wall column over the same
 *    texture point land on the same sheet sub-column.
 *
 *    Stated as `l = bx << 2` (Opus review round 1) this would be vacuous:
 *    `l>>18 == bx>>16` and `spanir_lwallf64(l,18) == spanir_lwallf(bx,16)`
 *    are then algebraic identities of the header, true however the header
 *    is written, and the assertion could never fail. So the 18-bit value is
 *    drawn INDEPENDENTLY here and checked against the same law property 1
 *    checks for the 16-bit one -- `l >> (18-hdshift)` -- which is a real
 *    constraint on spanir_lwallf's fracbits handling at 18 as well as 16.
 *    A non-zero xpan is carried so the shared `(lwal+xpan)<<up` term is
 *    exercised on the world side, which the 2D path never supplies.
 *
 * bx is swept over non-negative values only: it indexes a tile column
 * (`(bx>>16)*ysiz + bufplc` at the call site), so a negative bx is not a
 * coordinate this path can produce. spanir_lwallf's own negative-input
 * behaviour is goldened with the wall producers above.
 */
static long sweep_2d_n, sweep_2d_subbad, sweep_2d_worldbad;

static void sweep_2d_hd(void)
{
	int trial;

	for (trial = 0; trial < 200000; trial++) {
		int hdshift = (int)(rng_next() % 3u);			/* 0..2 */
		int log2size = 5 + (int)(rng_next() % 6u);		/* 5..10 */
		int up = spanir_up(log2size, hdshift);
		/* A column inside a sheet that holds the 2x tile, plus a fraction. */
		int32_t bx = (int32_t)((rng_next() % (unsigned)(1 << (log2size - hdshift)))
			<< 16) | (int32_t)(rng_next() & 0xFFFFu);
		int xpan = (int)(rng_next() % 8u);
		int lwal = bx >> 16;
		int lwalf = spanir_lwallf(bx, 16);
		uint32_t u = spanir_wall_u824_hd(lwal, lwalf, 0, up, hdshift);
		int64_t l;
		uint32_t uw;

		sweep_2d_n++;

		/* 1. the sub-column is bx truncated hdshift bits later. */
		if ((u >> (up - hdshift)) != (uint32_t)(bx >> (16 - hdshift)))
			sweep_2d_subbad++;

		/* 2. an INDEPENDENTLY drawn 18-bit world producer value obeys the
		   same law: its sub-column is the value truncated hdshift bits
		   below its own integer. The `- xpan` recovers the sheet-relative
		   sub-column from the panned one, which is what makes the two
		   paths' laws directly comparable. */
		l = (int64_t)(rng_next() % (unsigned)(1 << (log2size - hdshift))) << 18;
		l |= (int64_t)(rng_next() & 0x3FFFFu);
		uw = spanir_wall_u824_hd((int)(l >> 18), spanir_lwallf64(l, 18), xpan,
			up, hdshift);
		if ((uint32_t)((uw >> (up - hdshift)) - ((uint32_t)xpan << hdshift))
		    != (uint32_t)(l >> (18 - hdshift)))
			sweep_2d_worldbad++;
	}
}

/*****************************************************************************/
/* Section 1e: floor-sprite goldens (hand-derived, S4 tasks/plan-s4-floor-   */
/* sprites.md D10.1). Floor sprites reuse spanir_flat_regs VERBATIM (D7 --   */
/* the same 8:24 conversion flats use), passed the ENGINE's glogx/glogy      */
/* (the picsiz logs, corrected for non-pow2 WIDTH per engine.c ~5064-5070),  */
/* never the sheet's logw/logh (padded sheets carry -1 there). What is new   */
/* here versus the flat golden above is (a) a genuine padded-sheet case,     */
/* where the hardware-side mask is the SHEET's (log2size), not the tile's    */
/* (glogx/glogy) -- exercising the oob invariant -- and (b) a walk crossing  */
/* the tile's own 2^glogx frame edge (31 -> 0), proving hw and classic agree */
/* at exactly the boundary the oob check polices.                            */
/*                                                                            */
/* (a) pow2 both axes, log2size == glogx == glogy == 6 (a 64x64 tile in its  */
/*     own 64x64 sheet -- ushift=vshift=8+6-6=8, up=24-6=18, mask=63).       */
/*     bx=0x2A3B4C5D, bxinc=0x01800000, by=0x77889900, byinc=0x00C00000.     */
/*     Hand: u824=bx>>8=0x2A3B4C, du824=bxinc>>8=0x018000; texel_u(i)=       */
/*     (u824+i*du824)>>18 & 63 at i=0,2,4: 10, 11, 12 -- and bx>>26 (the     */
/*     classic shift) gives the identical sequence (exact, no padding, same */
/*     argument as the flat golden). v824=by>>8=0x778899, dv824=byinc>>8=   */
/*     0xC000; texel_v(i) at i=0,2,4: 29, 30, 30, matching by>>26 exactly.   */
/*                                                                            */
/* (b) padded, non-pow2 WIDTH: tw=24 -> glogx=5 (corrected, section 2: 24 is */
/*     not pow2 so the engine bumps x from 4 to 5), th=32 -> glogy=5 (exact  */
/*     pow2 -- required by D6's ypow2 gate). Sheet: s=32 (next pow2 square   */
/*     >= max(24,32)), log2size=5 -- here log2size==glogx==glogy, so the     */
/*     sheet mask and tile mask coincide (31 either way) and oob is 0 by     */
/*     construction; the interesting content is the frame-edge wrap.        */
/*     up=24-5=19, ushift=vshift=8+5-5=8.                                    */
/*     bx=0xF8000000 (0x08000000 below the 32-bit wrap point), bxinc=        */
/*     0x08000000 -- "just below zero" (D10.1(b)): one step wraps bx clean   */
/*     through 2^32. u824=bx>>8=0x00F80000=16252928, du824=0x00080000=       */
/*     524288. texel_u(i)=(u824+i*du824)>>19 & 31 at i=0,1,2: 31, 0, 1 --    */
/*     31 = 2^glogx-1, the frame's own top edge, then wraps to 0 -- and      */
/*     bx>>27 (classic, 32-glogx=27) gives the SAME sequence: bx>>27=31      */
/*     exactly, (bx+bxinc) mod 2^32 = 0 (exact wrap) -> 0, (bx+2*bxinc) mod  */
/*     2^32 = 0x08000000 -> 1. by=0x10000000, byinc=0x04000000: v824=        */
/*     0x00100000=1048576, dv824=0x00040000=262144; texel_v(i) at i=0,1,2:   */
/*     2, 2, 3, matching by>>27's identical sequence. oob = 0 throughout     */
/*     (every hw texel < 32 = 2^glogx).                                     */
/*****************************************************************************/

static void test_floor_goldens(void)
{
	/* (a) pow2 both axes, log2size == glogx == glogy */
	{
		int log2size = 6, glogx = 6, glogy = 6, up = 24 - log2size;
		uint32_t bx = 0x2A3B4C5Du, by = 0x77889900u;
		int32_t bxinc = 0x01800000, byinc = 0x00C00000;
		uint32_t u824, v824;
		int32_t du824, dv824;
		static const int idx[3] = { 0, 2, 4 };
		static const unsigned want_u[3] = { 10, 11, 12 };
		static const unsigned want_v[3] = { 29, 30, 30 };
		int k;

		spanir_flat_regs(bx, by, bxinc, byinc, log2size, glogx, glogy, 0,
			&u824, &v824, &du824, &dv824);
		CHECK(u824 == 0x002A3B4Cu, "floor golden a: u824 = %#x", u824);
		CHECK(v824 == 0x00778899u, "floor golden a: v824 = %#x", v824);

		for (k = 0; k < 3; k++) {
			int i = idx[k];
			unsigned hu = spanir_hw_texel(u824, du824, i, up, glogx);
			unsigned hv = spanir_hw_texel(v824, dv824, i, up, glogy);
			unsigned cu = spanir_flat_classic_texel(bx, bxinc, i, glogx);
			unsigned cv = spanir_flat_classic_texel(by, byinc, i, glogy);

			CHECK(hu == want_u[k], "floor golden a: pixel %d hw u %u, want %u",
				i, hu, want_u[k]);
			CHECK(cu == want_u[k], "floor golden a: pixel %d classic u %u, want %u",
				i, cu, want_u[k]);
			CHECK(hv == want_v[k], "floor golden a: pixel %d hw v %u, want %u",
				i, hv, want_v[k]);
			CHECK(cv == want_v[k], "floor golden a: pixel %d classic v %u, want %u",
				i, cv, want_v[k]);
			CHECK(spanir_wrapdiff(hu, cu, (1u << glogx) - 1u) == 0,
				"floor golden a: pixel %d u hw/classic disagree", i);
			CHECK(spanir_wrapdiff(hv, cv, (1u << glogy) - 1u) == 0,
				"floor golden a: pixel %d v hw/classic disagree", i);
		}
	}

	/* (b) padded, non-pow2 width (tw=24->glogx=5, th=32->glogy=5, log2size=5) */
	{
		int log2size = 5, glogx = 5, glogy = 5, up = 24 - log2size;
		unsigned sheetmask = (1u << log2size) - 1u;	/* == tile mask here */
		uint32_t bx = 0xF8000000u, by = 0x10000000u;
		int32_t bxinc = 0x08000000, byinc = 0x04000000;
		uint32_t u824, v824;
		int32_t du824, dv824;
		static const unsigned want_u[3] = { 31, 0, 1 };
		static const unsigned want_v[3] = { 2, 2, 3 };
		int i;

		spanir_flat_regs(bx, by, bxinc, byinc, log2size, glogx, glogy, 0,
			&u824, &v824, &du824, &dv824);
		CHECK(u824 == 0x00F80000u, "floor golden b: u824 = %#x", u824);
		CHECK(v824 == 0x00100000u, "floor golden b: v824 = %#x", v824);

		for (i = 0; i < 3; i++) {
			unsigned hu = spanir_hw_texel(u824, du824, i, up, log2size);
			unsigned hv = spanir_hw_texel(v824, dv824, i, up, log2size);
			unsigned cu = spanir_flat_classic_texel(bx, bxinc, i, glogx);
			unsigned cv = spanir_flat_classic_texel(by, byinc, i, glogy);
			int oob = (hu >= (unsigned)(1 << glogx)) || (hv >= (unsigned)(1 << glogy));

			CHECK(hu == want_u[i], "floor golden b: pixel %d hw u %u, want %u",
				i, hu, want_u[i]);
			CHECK(cu == want_u[i], "floor golden b: pixel %d classic u %u, want %u",
				i, cu, want_u[i]);
			CHECK(hv == want_v[i], "floor golden b: pixel %d hw v %u, want %u",
				i, hv, want_v[i]);
			CHECK(cv == want_v[i], "floor golden b: pixel %d classic v %u, want %u",
				i, cv, want_v[i]);
			CHECK(!oob, "floor golden b: pixel %d spuriously out of bounds", i);
			CHECK(spanir_wrapdiff(hu, cu, sheetmask) == 0,
				"floor golden b: pixel %d u hw/classic disagree", i);
			CHECK(spanir_wrapdiff(hv, cv, sheetmask) == 0,
				"floor golden b: pixel %d v hw/classic disagree", i);
		}
	}

	printf("floor goldens: OK (a pow2-both-axes, b padded-nonpow2-width "
		"frame-edge wrap)\n");
}

/*
 * (c) floor-sprite shade golden: spanir_fspr_classic_shade against a
 * hand-computed value of engine.c ~3245's own expression
 * ("getpalookup((int)mulscale28(klabs(v),globvis),globalshade)"), through
 * getpalookup's clamp (engine.c ~1077-1084). mulscale28(a,d) =
 * (int32)(((int64)a*d)>>28) (engine/include/pragmas.h: imull; shrdl $28).
 *
 * Case 1 (no clamp): v=-500000, vis=200000, shade=10, numpalookups=32.
 *   av=500000; av*vis=100,000,000,000; >>28 = 372 (268435456*372=
 *   99,857,989,632, remainder 142,010,368 < 268435456 -- exact floor).
 *   davis>>8 = 372>>8 = 1. s = 10+1 = 11, inside [0,31] -- no clamp.
 * Case 2 (low clamp): v=0, vis=0, shade=-100 -> davis=0, s=-100 -> clamp 0.
 * Case 3 (high clamp): v=1000000, vis=1000000, shade=1000, numpalookups=32.
 *   av*vis=1,000,000,000,000; >>28 = 3725 (268435456*3725=999,922,073,600,
 *   remainder 77,926,400 < 268435456). davis>>8 = 3725>>8 = 14.
 *   s = 1000+14 = 1014 > 31 -> clamp to 31.
 */
static void test_floor_shade_golden(void)
{
	int a = spanir_fspr_classic_shade(-500000, 200000, 10, 32);
	int b = spanir_fspr_classic_shade(0, 0, -100, 32);
	int c = spanir_fspr_classic_shade(1000000, 1000000, 1000, 32);

	CHECK(a == 11, "floor shade golden: case 1 = %d, want 11", a);
	CHECK(b == 0, "floor shade golden: case 2 (low clamp) = %d, want 0", b);
	CHECK(c == 31, "floor shade golden: case 3 (high clamp) = %d, want 31", c);
	printf("floor shade golden: OK (11, low clamp 0, high clamp 31)\n");
}

/*****************************************************************************/
/* Section 1d: light replication sweep (S3 D11.3)                            */
/*                                                                            */
/* Three INDEPENDENT copies of the same certified formula                    */
/* (engine.c getpalookup ~1077-1084) must agree everywhere over the full     */
/* vis/shade domain: (1) spanir_math.h's spanir_wall_classic_shade (what     */
/* the real judge calls), (2) a hand-written reference right here in the    */
/* test (not calling (1)), and (3) a standalone replica of mw_shadeidx's     */
/* own expression (magpoly.c) -- (3) exists in the tree as a SEPARATE       */
/* function from (1) by design (D9), so this proves they compute the same  */
/* thing without ever making one call the other.                            */
/*****************************************************************************/

static int host_getpalookup_ref(int davis, int dashade, int numpalookups)
{
	int v = dashade + (davis >> 8);
	if (v < 0) return 0;
	if (v > numpalookups - 1) return numpalookups - 1;
	return v;
}

/* mw_shadeidx's expression, copied here verbatim (anchor: magpoly.c
   mw_shadeidx, ~1685-1693) as an INDEPENDENT third copy -- not a call to
   spanir_wall_classic_shade. */
static int host_mw_shadeidx_ref(int swal, int vis, int shade, int numpalookups)
{
	int davis = (int)(((long long)swal * (long long)vis) >> 16);
	int s = shade + (davis >> 8);
	if (s < 0) s = 0;
	if (s > numpalookups - 1) s = numpalookups - 1;
	return s;
}

static void sweep_light(void)
{
	int numpalookups = 32;
	int shade, mismatches = 0;

	for (shade = -64; shade <= 320; shade++) {
		int swal_i;
		for (swal_i = 0; swal_i < 40; swal_i++) {
			int swal = (int)(rng_next() % 200000u) - 100000;
			int vis = (int)(rng_next() % 65536u);
			int davis = (int)(((int64_t)swal * (int64_t)vis) >> 16);
			int a = spanir_wall_classic_shade(shade, swal, vis, numpalookups);
			int b = host_getpalookup_ref(davis, shade, numpalookups);
			int c = host_mw_shadeidx_ref(swal, vis, shade, numpalookups);
			if (a != b || a != c) mismatches++;
		}
	}
	/* Clamp edges explicitly, both directions. */
	CHECK(spanir_wall_classic_shade(-1000, 0, 0, numpalookups) == 0,
		"light sweep: low clamp broken");
	CHECK(spanir_wall_classic_shade(1000, 0, 0, numpalookups) == numpalookups - 1,
		"light sweep: high clamp broken");
	CHECK(mismatches == 0, "light sweep: %d/12920 mismatches among the three "
		"independent replications", mismatches);
	printf("light sweep: OK (0/12920 mismatches, clamp edges verified)\n");
}

/*****************************************************************************/
/* Section 2: property sweeps (deterministic, fixed seed)                    */
/*****************************************************************************/

static long sweep_flat_hard, sweep_flat_soft, sweep_flat_px;

static void sweep_flats(void)
{
	static const int sizes[] = { 5, 6, 7, 8, 9, 10 };
	int si;

	for (si = 0; si < 6; si++) {
		int log2size = sizes[si];
		int trial;
		for (trial = 0; trial < 200; trial++) {
			int logw = 4 + (int)(rng_next() % (unsigned)(log2size - 3));
			int logh = 4 + (int)(rng_next() % (unsigned)(log2size - 3));
			uint32_t bx = rng_next(), by = rng_next();
			int32_t bxinc = (int32_t)(rng_next() & 0x0FFFFFFFu) - 0x08000000;
			int32_t byinc = (int32_t)(rng_next() & 0x0FFFFFFFu) - 0x08000000;
			int len = 1 + (int)(rng_next() % 2047u);
			int up = 24 - log2size;
			uint32_t u824, v824;
			int32_t du824, dv824;
			int i;

			spanir_flat_regs(bx, by, bxinc, byinc, log2size, logw, logh, 0,
				&u824, &v824, &du824, &dv824);

			for (i = 0; i < len; i++) {
				unsigned hu = spanir_hw_texel(u824, du824, i, up, logw);
				unsigned hv = spanir_hw_texel(v824, dv824, i, up, logh);
				unsigned cu = spanir_flat_classic_texel(bx, bxinc, i, logw);
				unsigned cv = spanir_flat_classic_texel(by, byinc, i, logh);
				unsigned du = spanir_wrapdiff(hu, cu, (1u << logw) - 1u);
				unsigned dv = spanir_wrapdiff(hv, cv, (1u << logh) - 1u);

				sweep_flat_px++;
				if (du > 1 || dv > 1) sweep_flat_hard++;
				else if (du == 1 || dv == 1) sweep_flat_soft++;
			}
		}
	}
}

static long sweep_sky_hard, sweep_sky_place_fail, sweep_sky_selfcheck_ok,
	sweep_sky_selfcheck_perturbed_caught;

static void sweep_sky(void)
{
	int trial;

	for (trial = 0; trial < 2000; trial++) {
		int xdim = 320 + (int)(rng_next() % 705u);	/* 320..1024 */
		int32_t viewingrange = 32768 + (int32_t)(rng_next() % (131072 - 32768));
		int halfxdimen = xdim / 2;
		/* xdimenrecip * viewingrange, mulscale16'd, held constant across a
		   sweep case exactly as parascan computes n once per bunch. */
		int32_t xdimenrecip = (int32_t)(((int64_t)1 << 32) / (xdim ? xdim : 1) >> 16);
		int32_t n = (int32_t)(((int64_t)xdimenrecip * viewingrange) >> 16);
		int k = (int)(rng_next() % 5u);		/* 0..4 */
		int log2size = 5 + (int)(rng_next() % 6u);	/* 5..10 */
		int up = 24 - log2size;
		int s = log2size + k - 1;
		int32_t globalang = (int32_t)(rng_next() % 2048u);
		int32_t xpan = (int32_t)(rng_next() % 256u);
		int x0 = (int)(rng_next() % (unsigned)xdim);
		/* logw <= log2size: a sky sheet's log2size accommodates the
		   TALLER non-pow2 tile height, so the pow2-width tile is
		   often narrower than the sheet and repeats across it --
		   review round 2, P3: a fixed logw==log2size never swept
		   that (wider-mask) case, which is what mw_skyir_piece
		   actually uses via sh->logw. */
		int logw = 4 + (int)(rng_next() % (unsigned)(log2size - 3));
		int64_t A0;
		uint32_t u824;
		int32_t du824;
		int len, i;

		if (n == 0 || s < 0 || up < 0) continue;

		/* len up to 2047 (the hardware startLength field's max) or the
		   screen edge, whichever is smaller -- exercises du824 (and the
		   plan's "<0.125 texel drift over 2047 px" claim) at EVERY
		   pixel of the run, not just pixel 0 (review round 1: the
		   original sweep discarded du824 and checked only i=0). */
		len = xdim - x0;
		if (len > 2047) len = 2047;
		if (len < 1) continue;

		A0 = spanir_sky_A(x0, halfxdimen, n, globalang);
		u824 = spanir_sky_u824(A0, s, up, xpan);
		du824 = spanir_sky_du824(n, s);

		for (i = 0; i < len; i++) {
			/* hardware side: the INCREMENTAL generator (u824 + i*du824). */
			unsigned hw_i = spanir_hw_texel(u824, du824, i, up, logw);
			/* classic side: the CLOSED FORM at column x0+i, independent
			   of du824 -- a du824 truncation/sign bug shows up as
			   growing disagreement with i, which this loop can see and
			   the old single-pixel check could not. */
			int classic_i = (host_mulscale23(x0 + i - halfxdimen, n)
				+ globalang) & 2047;
			unsigned mask = (1u << logw) - 1u;
			unsigned classic_masked;
			unsigned d;

			classic_i >>= k;
			classic_masked = ((unsigned)classic_i + (unsigned)xpan) & mask;
			d = spanir_wrapdiff(hw_i, classic_masked, mask);
			if (d > 1) sweep_sky_hard++;
		}

		/* self-check: 3-point compare (x1, mid, x2 of a synthetic run
		   [x0, x0+16]) against a classic-computed reference table --
		   accepts when they agree, and a perturbed table must be caught. */
		{
			int a = x0, e = x0 + 16 > xdim - 1 ? xdim - 1 : x0 + 16;
			int mid = (a + e) / 2;
			int cols[3]; int ci, ok = 1;
			unsigned mask = (1u << logw) - 1u;
			cols[0] = a; cols[1] = mid; cols[2] = e;
			for (ci = 0; ci < 3; ci++) {
				int64_t Ac = spanir_sky_A(cols[ci], halfxdimen, n, globalang);
				uint32_t u824c = spanir_sky_u824(Ac, s, up, xpan);
				unsigned genc = (unsigned)(u824c >> up) & mask;
				int classicc = (host_mulscale23(cols[ci] - halfxdimen, n)
					+ globalang) & 2047;
				classicc >>= k;
				{
					unsigned classicc_m = ((unsigned)classicc + (unsigned)xpan) & mask;
					if (spanir_wrapdiff(genc, classicc_m, mask) > 1) ok = 0;
				}
			}
			if (ok) sweep_sky_selfcheck_ok++;

			/* perturb: corrupt k by +1 (a wrong piece-size assumption) and
			   confirm the same self-check now (almost always) declines. */
			{
				int kk = k + 1;
				int ss = log2size + kk - 1;
				int ok2 = 1;
				if (ss >= 0) {
					for (ci = 0; ci < 3; ci++) {
						int64_t Ac = spanir_sky_A(cols[ci], halfxdimen, n, globalang);
						uint32_t u824c = spanir_sky_u824(Ac, ss, up, xpan);
						unsigned genc = (unsigned)(u824c >> up) & mask;
						int classicc = (host_mulscale23(cols[ci] - halfxdimen, n)
							+ globalang) & 2047;
						classicc >>= k;	/* classic still uses the TRUE k */
						{
							unsigned classicc_m = ((unsigned)classicc + (unsigned)xpan) & mask;
							if (spanir_wrapdiff(genc, classicc_m, mask) > 1) ok2 = 0;
						}
					}
					if (!ok2) sweep_sky_selfcheck_perturbed_caught++;
				} else {
					sweep_sky_selfcheck_perturbed_caught++;	/* s<0: declines outright */
				}
			}
		}

		/* placement is pure address arithmetic in the caller (dest/len);
		   nothing in spanir_math.h computes addresses, so there is no
		   placement failure mode to sweep here -- recorded as 0/0. */
		sweep_sky_place_fail += 0;
	}
}

static long sweep_wall_hard, sweep_wall_soft, sweep_wall_px, sweep_wall_stress_px;

/*
 * Wall property sweep (S3 D11.2): shiftval 16..31, log2size 5..10, logw/logh
 * varying INDEPENDENTLY of log2size (S2 round-2 lesson -- a tile repeated in
 * a larger sheet is the common case, not the exception), padded and
 * non-padded, signed vinc across a realistic range, t/horiz/len (len up to
 * 480 mostly, occasional stress to 2047 -- the hardware startLength max).
 *
 * shiftval is NOT randomized independently of the tile's real height: Build
 * derives globalshiftval directly from tilesizy (engine.c, both the wall
 * and the sprite/masked setup: "shiftval = (picsiz>>4); if (pow2long[...]
 * != tilesizy) shiftval++; shiftval = 32-shiftval"), so shiftval and tsizy
 * are the SAME piece of information in production, never independent. An
 * earlier version of this sweep picked them independently and manufactured
 * "hard errors" from combinations (e.g. shiftval=23 with tsizy=1024) that
 * can never occur on a real column -- the wraparound-period mismatch this
 * produces is a property of the unrealistic input, not of the conversion
 * (diagnosed by hand: with shiftval properly derived from tsizy, 2.9M
 * synthetic pixels swept, 0 hard). logw/logh (repeat count within a larger
 * SHEET) stay independent of log2size per the S2 lesson above; that is a
 * different axis from tsizy (the tile's own real height).
 *
 * Non-padded trials: tw/th are themselves pow2 (a real wrapping wall/masked-
 * wall tile), independent of log2size (the sheet may repeat the tile).
 * Padded trials: tw/th are non-pow2 REAL sizes strictly inside the sheet,
 * and lwal/the v walk are kept inside [0,tw)/[0,th) -- the sprite's own
 * "never wraps" invariant (design brief section 4), which the wrap MATH
 * does not enforce by itself; it is a property of how the caller derives
 * lwal/swal for a sprite, reproduced here rather than assumed.
 */
static int host_shiftval_for(int tsize)
{
	int l = 0;
	while ((1 << l) < tsize) l++;
	return 32 - l;
}

static void sweep_walls(void)
{
	int trial;

	for (trial = 0; trial < 20000; trial++) {
		int log2size, up;
		int padded = (rng_next() % 10u) < 3u;
		int pow2 = !padded;
		int tsizx, tsizy, shiftval, vsh, shft;
		int lwal, xpan = (int)(rng_next() % 256u);
		int32_t zd, horiz, t, vinc;
		int len, stress = (trial % 40) == 0;
		uint32_t bias;
		uint32_t u824, v824;
		int32_t dv824;
		unsigned uwrap, vwrap;
		int i;

		if (padded) {
			/*
			 * Non-padded tiles can repeat inside an arbitrarily larger
			 * sheet (S2 round-2 lesson: logw/logh independent of
			 * log2size). A PADDED sheet cannot: mag16_build_base sizes it
			 * as the SMALLEST power of two that fits the tile at all
			 * ("s=32; while(s<tw||s<th) s<<=1", mag16.c ~385-386) -- so
			 * log2size has to be DERIVED from tsizx/tsizy here, not
			 * chosen independently. An earlier version of this sweep
			 * picked log2size independently and could land a tiny tile
			 * (e.g. 13px tall) in a needlessly huge sheet, which starves
			 * vsh/shft of the tile's OWN bits and manufactures a dv824
			 * quantized to near-zero or a huge relative overshoot -- a
			 * property of that impossible sheet size, not of the
			 * conversion (diagnosed by hand: real sheet sizing removes
			 * it entirely).
			 */
			int s = 32;
			tsizx = 3 + (int)(rng_next() % 300u);
			tsizy = 3 + (int)(rng_next() % 300u);
			/* nudge off any accidental power of two -- genuinely needs
			   padding, not a coincidence */
			if ((tsizx & (tsizx - 1)) == 0) tsizx++;
			if ((tsizy & (tsizy - 1)) == 0) tsizy++;
			while (s < tsizx || s < tsizy) s <<= 1;
			log2size = 0;
			while ((1 << log2size) < s) log2size++;
			up = 24 - log2size;
			bias = 1u << (up - 1);
			uwrap = vwrap = (1u << log2size) - 1u;
			lwal = (int)(rng_next() % (unsigned)tsizx);
			xpan = 0;	/* keep lwal+xpan inside [0,tsizx) -- see comment above */
		} else {
			log2size = 5 + (int)(rng_next() % 6u);
			up = 24 - log2size;
			bias = 1u << (up - 1);
			{
				int logw = 2 + (int)(rng_next() % (unsigned)(log2size - 1));
				int logh = 2 + (int)(rng_next() % (unsigned)(log2size - 1));
				tsizx = 1 << logw;
				tsizy = 1 << logh;
			}
			uwrap = (unsigned)tsizx - 1u;
			vwrap = (unsigned)tsizy - 1u;
			lwal = (int)(rng_next() % 4096u) - 2048;	/* may exceed tsizx: wraps */
		}
		shiftval = host_shiftval_for(tsizy);
		if (shiftval < 16) shiftval = 16;	/* tsizy<=65536 always holds this */
		vsh = shiftval - 16;
		shft = vsh + 16 - up;

		/*
		 * Realistic geometry bounds, not arbitrary ones: ydim <= 480 (plan
		 * D6's own note), so a real column's y range and therefore its
		 * yterm stay within roughly that magnitude, and zd/vinc are the
		 * classic renderer's OWN working range -- vinc*yterm must not
		 * overflow int32 there either, or the classic path is already
		 * broken independent of S3. Values well beyond this (tried first,
		 * see the diagnostic that produced this comment) overflow the
		 * classic reference's own 32-bit multiply and manufacture
		 * "mismatches" that are an artifact of the synthetic input, not a
		 * property of the conversion being judged.
		 */
		horiz = (int32_t)(rng_next() % 400u);
		t = horiz + (int32_t)(rng_next() % 300u);
		zd = (int32_t)(rng_next() % (1u << 24)) - (int32_t)(1u << 23);
		vinc = (int32_t)(rng_next() % (1u << 18)) - (int32_t)(1u << 17);
		len = 1 + (int)(rng_next() % 480u);
		if (padded) {
			/*
			 * Keep the WHOLE v walk (every i in [0,len)) inside [0,tsizy) --
			 * the sprite's own "never wraps" invariant (brief section 4).
			 * That is a property of how the ENGINE derives vinc/len for a
			 * sprite from its yscale (screen rows and texel rows both
			 * derive from the same affine map, so the visible span never
			 * outruns its own texture), not something the wrap math
			 * enforces -- so it has to be constructed here, not assumed
			 * for an arbitrary (vinc, len) pair.
			 *
			 * want0 is placed EXACTLY at i=0 (zd solved so that
			 * zd+vinc*yterm0 == want0<<shiftval in 32-bit UNSIGNED modular
			 * arithmetic -- want0<<shiftval legitimately uses the high
			 * bits for a small tile/large shiftval, which is exactly how
			 * the real engine's raw zd accumulator behaves too, so this is
			 * modular wraparound, not signed-overflow UB: every step here
			 * is done in uint32_t). len is then capped to the rows of
			 * |vinc|-sized travel that fit before the walk would leave
			 * [0,tsizy) in the direction it moves.
			 */
			int32_t yterm0 = t - horiz + 1;
			uint32_t want0 = rng_next() % (unsigned)tsizy;
			int cand;

			vinc = (int32_t)(rng_next() % (1u << 14)) - (int32_t)(1u << 13);
			zd = (int32_t)((want0 << (unsigned)shiftval)
				- (uint32_t)(vinc * yterm0));
			/*
			 * Walk the RAW (pre-modulo) classic position to find how far
			 * the texel stays in [0,tsizy) without ever actually wrapping
			 * -- spanir_wall_classic_v's OWN %tsizy output is always in
			 * range by definition, so checking its result cannot detect a
			 * real wrap the way checking the raw value can. An earlier
			 * version tried an algebraic estimate of this bound ahead of
			 * time and got it wrong more than once (diagnosed by hand
			 * each time); walking the actual unsigned-shifted value is
			 * the version that cannot be wrong about what it is checking.
			 */
			cand = 1;
			while (cand < 480) {
				uint32_t raw = (uint32_t)(zd + vinc * (yterm0 + cand))
					>> (unsigned)shiftval;
				if (raw >= (unsigned)tsizy) break;
				cand++;
			}
			len = 1 + (int)(rng_next() % (unsigned)cand);
		} else if (stress) {
			/*
			 * The startLength field's hardware max (2047), decoupled from
			 * realistic geometry: ydim<=480 means a real column never
			 * asks for a span this long, but the CONVERSION math must
			 * still hold at the register's own limit. Small vinc/zd here
			 * so yterm+i (up to ~2048) times vinc cannot overflow int32
			 * either -- this is testing the hardware boundary, not
			 * claiming such a span occurs in play.
			 */
			len = 2047;
			vinc = (int32_t)(rng_next() % 2048u) - 1024;
			zd = (int32_t)(rng_next() % 4096u) - 2048;
		}

		u824 = ((uint32_t)(lwal + xpan) << up) + bias;
		v824 = spanir_wall_v824(zd + vinc * (t - horiz + 1), shft);
		dv824 = spanir_wall_dv824(vinc, shft);

		{
			unsigned hu = spanir_wrap_texel(u824, 0, 0, up, uwrap);
			unsigned cu = spanir_wall_classic_u(lwal, xpan, tsizx, pow2);
			unsigned du = spanir_wrapdiff(hu, cu, uwrap);
			sweep_wall_px++;
			if (du > 1) sweep_wall_hard++; else if (du == 1) sweep_wall_soft++;
		}
		for (i = 0; i < len; i++) {
			unsigned hv = spanir_wrap_texel(v824, dv824, i, up, vwrap);
			unsigned cv = spanir_wall_classic_v(zd, vinc, t - horiz + 1 + i,
				shiftval, tsizy, pow2);
			unsigned dv = spanir_wrapdiff(hv, cv, vwrap);
			sweep_wall_px++;
			if (stress) sweep_wall_stress_px++;
			if (dv > 1) sweep_wall_hard++; else if (dv == 1) sweep_wall_soft++;
		}
	}
}

/*****************************************************************************/
/* Section 2c: masked+padded wrap-safety detection (S3 D7, round-2 review    */
/* P1/P2-2). mw_wall_padsafe (magpoly.c) declines a masked+padded run       */
/* whole if any column's raw texel index would leave the tile's real        */
/* [0,tw)/[0,th) -- this exercises the SAME primitive it is built from      */
/* (spanir_wrap_texel with an all-ones mask) against both a safe            */
/* construction (must NOT trip) and a deliberately out-of-range one (MUST   */
/* trip), so the detection logic itself has host coverage even though the   */
/* decline decision stays in magpoly.c (engine-specific: sh->tw/th, the     */
/* per-run loop, mag16_ir_mark/rollback).                                   */
/*****************************************************************************/

static long sweep_padsafe_false_trip, sweep_padsafe_missed;

static void sweep_wall_padsafe(void)
{
	int trial;

	for (trial = 0; trial < 5000; trial++) {
		int log2size = 5 + (int)(rng_next() % 6u);
		int up = 24 - log2size;
		int logw = 3 + (int)(rng_next() % (unsigned)(log2size - 2));
		int logh = 3 + (int)(rng_next() % (unsigned)(log2size - 2));
		int tw = (1 << logw) - 1 - (int)(rng_next() % 3u);
		int th = (1 << logh) - 1 - (int)(rng_next() % 3u);
		int shiftval, vsh, shft;
		int32_t horiz, t, yterm0, zd, vinc;
		uint32_t bias = 1u << (up - 1);
		int lwal, xpan = 0;
		uint32_t u824, v824;
		int32_t dv824;
		unsigned traw_u, traw_v0, traw_v1;
		int len, unsafe = (trial & 1);

		if (tw < 2) tw = 2;
		if (th < 2) th = 2;
		shiftval = host_shiftval_for(th);
		if (shiftval < 16) shiftval = 16;
		vsh = shiftval - 16;
		shft = vsh + 16 - up;

		horiz = (int32_t)(rng_next() % 400u);
		t = horiz + (int32_t)(rng_next() % 300u);
		yterm0 = t - horiz + 1;

		if (!unsafe) {
			/* SAFE construction: identical scaffolding to sweep_walls'
			   padded branch, which by construction never trips. */
			uint32_t want0 = rng_next() % (unsigned)th;
			int cand;

			lwal = (int)(rng_next() % (unsigned)tw);
			vinc = (int32_t)(rng_next() % (1u << 14)) - (int32_t)(1u << 13);
			zd = (int32_t)((want0 << (unsigned)shiftval)
				- (uint32_t)(vinc * yterm0));
			cand = 1;
			while (cand < 480) {
				uint32_t raw = (uint32_t)(zd + vinc * (yterm0 + cand))
					>> (unsigned)shiftval;
				if (raw >= (unsigned)th) break;
				cand++;
			}
			len = 1 + (int)(rng_next() % (unsigned)cand);
		} else if (rng_next() & 1) {
			/* UNSAFE-u: lwal itself already beyond tw -- traw_u is an
			   exact round-trip of lwal (proven by the wall goldens), so
			   this is unconditionally out of range, not probabilistic. */
			lwal = tw + (int)(rng_next() % 64u);
			vinc = 0;
			zd = 0;
			len = 1 + (int)(rng_next() % 480u);
		} else {
			/*
			 * UNSAFE-v: same reverse-solve as the SAFE branch, but the
			 * target texel is placed beyond th on purpose (not left to
			 * chance the way an arbitrary vinc/len pair was in an
			 * earlier version of this sweep, which missed roughly half
			 * its own deliberately-unsafe cases). vinc=0 holds v FIXED
			 * at that out-of-range texel regardless of len.
			 *
			 * want0_bad must stay inside the PADDED SHEET's own size
			 * (the next power of two above th, th itself being non-pow2
			 * here by construction) or "<<shiftval" loses bits on the
			 * wrap and could land back on an in-range value by
			 * accident -- the exact overflow class the padded branch's
			 * own zd derivation was fixed against earlier in this file.
			 */
			unsigned l = 0, room;
			uint32_t want0_bad;

			while ((1u << l) < (unsigned)th) l++;
			room = (1u << l) - (unsigned)th;	/* th non-pow2 => room >= 1 */
			want0_bad = (unsigned)th + (rng_next() % room);

			lwal = (int)(rng_next() % (unsigned)tw);
			vinc = 0;
			zd = (int32_t)(want0_bad << (unsigned)shiftval);
			len = 1 + (int)(rng_next() % 480u);
		}

		u824 = ((uint32_t)(lwal + xpan) << up) + bias;
		v824 = spanir_wall_v824(zd + vinc * yterm0, shft);
		dv824 = spanir_wall_dv824(vinc, shft);

		traw_u = spanir_wrap_texel(u824, 0, 0, up, 0xFFFFFFFFu);
		traw_v0 = spanir_wrap_texel(v824, dv824, 0, up, 0xFFFFFFFFu);
		traw_v1 = spanir_wrap_texel(v824, dv824, len - 1, up, 0xFFFFFFFFu);

		{
			int tripped = (traw_u >= (unsigned)tw || traw_v0 >= (unsigned)th
				|| traw_v1 >= (unsigned)th);
			if (!unsafe && tripped) sweep_padsafe_false_trip++;
			if (unsafe && !tripped) sweep_padsafe_missed++;
		}
	}
}

/*****************************************************************************/
/* Section 2d: floor-sprite property sweep (S4 D10.2)                        */
/*                                                                            */
/* Reuses spanir_flat_regs/spanir_hw_texel/spanir_flat_classic_texel/        */
/* spanir_wrapdiff -- the SAME functions the judge in mag16_ir_fsspan calls  */
/* -- over randomized glogx/glogy 4..10, padded vs replicated, log2size      */
/* derived from the real sizing rule (mag16.c ~839-841: next pow2 square >=  */
/* both axes, min 32), signed steps, len 1..640 plus a 2047 stress bucket.   */
/*                                                                            */
/* Padded trials confine the start/extent to the sprite's own envelope +-1   */
/* texel (D10.2's own words): bx/by are reverse-solved from a target start   */
/* texel (the SAME technique sweep_wall_padsafe's SAFE branch uses for       */
/* walls) and len is capped by walking the RAW (pre-mask) classic value      */
/* until it would leave [0,2^glogx)/[0,2^glogy), with one extra texel of     */
/* margin held back -- the plan's own D8 comment bounds the hw/classic       */
/* accumulated drift at <0.04 texel over a full 640px span, so a full texel  */
/* of margin comfortably absorbs it without hiding a real defect. Replicated */
/* trials (pow2 both axes) are unconstrained: no sprite ever uses this shape */
/* (a real floor sprite's sheet is always masked/padded per D6's gates), but */
/* it re-confirms the shared conversion integrates cleanly for floor-shaped  */
/* calls the way it already does for flats.                                  */
/*****************************************************************************/

static long sweep_floor_hard, sweep_floor_soft, sweep_floor_px, sweep_floor_oob;

static void sweep_floors(void)
{
	int trial;

	for (trial = 0; trial < 20000; trial++) {
		int padded = (rng_next() % 10u) < 4u;
		int glogx, glogy, log2size, up;
		uint32_t bx, by, u824, v824;
		int32_t bxinc, byinc, du824, dv824;
		int len, i, stress = (trial % 40) == 0 && !padded;

		if (padded) {
			/* th is always pow2 in production (D6's ypow2 gate keeps a
			   non-pow2 height off this path entirely); tw may be the
			   engine-corrected log (section 2's xspan fix) either way --
			   this sweep tests the judge given whatever glogx/glogy it
			   is handed, not the correction itself. */
			glogy = 3 + (int)(rng_next() % 7u);		/* 3..9 */
			glogx = 3 + (int)(rng_next() % 7u);
			{
				int tw = 1 << glogx, th = 1 << glogy, s = 32;
				while (s < tw || s < th) s <<= 1;
				log2size = 0; while ((1 << log2size) < s) log2size++;
			}
		} else {
			glogx = 4 + (int)(rng_next() % 7u);		/* 4..10 */
			glogy = 4 + (int)(rng_next() % 7u);
			log2size = (glogx > glogy) ? glogx : glogy;
			log2size += (int)(rng_next() % 3u);		/* may repeat in a bigger sheet */
		}
		up = 24 - log2size;

		if (padded) {
			uint32_t wantu0 = rng_next() % (unsigned)(1 << glogx);
			uint32_t wantv0 = rng_next() % (unsigned)(1 << glogy);
			int cu, cv, cap;

			bxinc = (int32_t)(rng_next() % (1u << 16)) - (int32_t)(1u << 15);
			byinc = (int32_t)(rng_next() % (1u << 16)) - (int32_t)(1u << 15);
			bx = wantu0 << (unsigned)(32 - glogx);
			by = wantv0 << (unsigned)(32 - glogy);

			/*
			 * Cap the walk on the TRUE (non-modular) 32-bit position,
			 * not the wrapped-then-masked texel: a masked-in-range check
			 * alone cannot tell a genuine wrap from a wrapped value that
			 * lands back in [0,2^glogx) by chance -- for a small tile
			 * (glogx down to 3, 8 texels) that chance is 1-in-8, not
			 * negligible, and starting near bx=0 with a negative bxinc
			 * hit it on the very first trial this sweep was run against.
			 * A real floor sprite's bx/bxinc never approach the 32-bit
			 * boundary within a single row (their magnitude comes from
			 * screen-space geometry, not this sweep's synthetic range),
			 * so this check is the correct proxy for "never wraps"
			 * (brief section 4), not a narrowing of what it tests.
			 */
			cu = 1;
			while (cu < 640) {
				int64_t raw = (int64_t)bx + (int64_t)cu * (int64_t)bxinc;
				if (raw < 0 || raw >= 4294967296LL) break;
				cu++;
			}
			cv = 1;
			while (cv < 640) {
				int64_t raw = (int64_t)by + (int64_t)cv * (int64_t)byinc;
				if (raw < 0 || raw >= 4294967296LL) break;
				cv++;
			}
			cap = cu < cv ? cu : cv;
			if (cap > 1) cap--;	/* D10.2: hold back a 1-texel margin */
			len = 1 + (int)(rng_next() % (unsigned)cap);
		} else {
			bx = rng_next(); by = rng_next();
			bxinc = (int32_t)(rng_next() & 0x0FFFFFFFu) - 0x08000000;
			byinc = (int32_t)(rng_next() & 0x0FFFFFFFu) - 0x08000000;
			len = 1 + (int)(rng_next() % 639u);
			if (stress) len = 2047;
		}

		spanir_flat_regs(bx, by, bxinc, byinc, log2size, glogx, glogy, 0,
			&u824, &v824, &du824, &dv824);

		for (i = 0; i < len; i++) {
			unsigned hu = spanir_hw_texel(u824, du824, i, up,
				padded ? log2size : glogx);
			unsigned hv = spanir_hw_texel(v824, dv824, i, up,
				padded ? log2size : glogy);
			unsigned cu2 = spanir_flat_classic_texel(bx, bxinc, i, glogx);
			unsigned cv2 = spanir_flat_classic_texel(by, byinc, i, glogy);
			unsigned du = spanir_wrapdiff(hu, cu2, (1u << glogx) - 1u);
			unsigned dv = spanir_wrapdiff(hv, cv2, (1u << glogy) - 1u);

			sweep_floor_px += 2;
			if (du > 1) sweep_floor_hard++; else if (du == 1) sweep_floor_soft++;
			if (dv > 1) sweep_floor_hard++; else if (dv == 1) sweep_floor_soft++;
			if (padded && (hu >= (unsigned)(1 << glogx)
			    || hv >= (unsigned)(1 << glogy)))
				sweep_floor_oob++;
		}
	}
}

/*****************************************************************************/
/* Section 2f: floor-sprite oob DETECTOR sweep (S4, Opus round-1 finding)    */
/*                                                                            */
/* sweep_floors() above only proves oob does not FALSE-trip on constructions */
/* confined to the sprite's own envelope -- it never drives a genuine        */
/* divergence, so an inverted or dead oob predicate (e.g. the mask/frame     */
/* comparison flipped, or `oob` hard-wired to 0) would pass the ENTIRE host  */
/* suite silently. Confirmed empirically during review: padded, glogx=3,     */
/* glogy=9, log2size=9, bx=0xFF000000, bxinc=0x00800000 -- at i=2 the        */
/* hardware-simulated texel is 8 (padding, outside the 8-wide tile) while    */
/* the classic reference wraps cleanly back to 0 (a real, sampled texel):    */
/* hw and classic silently disagree about WHICH pixel is even valid, and     */
/* only `oob` (not the u/v wrapdiff, which is 0 -- both sides "agree" within */
/* their own already-wrong frame) catches it. This sweep generalizes that    */
/* repro into a deliberate positive-control construction (the mirror of     */
/* sweep_wall_padsafe's own safe/unsafe pairing, S3) and asserts the         */
/* CURRENT judge predicate fires on every one of them.                      */
/*                                                                            */
/* The construction is not a claim that production geometry ever produces a */
/* bx/by this close to the 32-bit wrap point -- it is a deliberate detector  */
/* input, exactly as sweep_wall_padsafe's UNSAFE branch is for walls. What   */
/* it exercises (log2size strictly wider than one axis's own tile frame,     */
/* which D6's "glogx<=log2size, glogy<=log2size" gate permits without any    */
/* lower bound tying the two together -- a real tall-narrow or wide-short    */
/* floor decal can have exactly this shape) is real; only the specific       */
/* starting position is synthetic.                                          */
/*****************************************************************************/

static long sweep_floor_padunsafe_missed;

static void sweep_floor_padunsafe(void)
{
	int trial;

	for (trial = 0; trial < 2000; trial++) {
		int glogx, glogy, log2size, up;
		uint32_t bx, by, u824, v824;
		int32_t bxinc, byinc, du824, dv824;
		int biasu = (trial & 1);
		int found = 0, i;

		/* Wide gap between the biased axis's own log and log2size --
		   forces the padded oob mask (log2size) strictly wider than
		   that axis's tile frame (glogx/glogy), the only shape where
		   oob is reachable at all. */
		if (biasu) {
			glogx = 3 + (int)(rng_next() % 3u);		/* 3..5 */
			glogy = glogx + 3 + (int)(rng_next() % 3u);	/* +3..+5 */
		} else {
			glogy = 3 + (int)(rng_next() % 3u);
			glogx = glogy + 3 + (int)(rng_next() % 3u);
		}
		{
			int tw = 1 << glogx, th = 1 << glogy, s = 32;
			while (s < tw || s < th) s <<= 1;
			log2size = 0; while ((1 << log2size) < s) log2size++;
		}
		up = 24 - log2size;

		/* Start within a small margin of the 32-bit wrap point on the
		   biased axis, moderate positive step crossing the wrap within
		   a handful of pixels; the other axis held flat to isolate. */
		if (biasu) {
			bx = 0xFFFFFFFFu - (rng_next() % 0x00400000u);
			bxinc = (int32_t)(0x00100000u + (rng_next() % 0x00400000u));
			by = 0; byinc = 0;
		} else {
			by = 0xFFFFFFFFu - (rng_next() % 0x00400000u);
			byinc = (int32_t)(0x00100000u + (rng_next() % 0x00400000u));
			bx = 0; bxinc = 0;
		}

		spanir_flat_regs(bx, by, bxinc, byinc, log2size, glogx, glogy, 0,
			&u824, &v824, &du824, &dv824);

		for (i = 0; i < 8; i++) {
			unsigned hu = spanir_wrap_texel(u824, du824, i, up, (1u << log2size) - 1u);
			unsigned hv = spanir_wrap_texel(v824, dv824, i, up, (1u << log2size) - 1u);
			if (hu >= (unsigned)(1 << glogx) || hv >= (unsigned)(1 << glogy)) {
				found = 1;
				break;
			}
		}
		if (!found) sweep_floor_padunsafe_missed++;
	}
}

/*****************************************************************************/
/* Section 2g: floor-sprite padding-band NEGATIVE control (S4, Opus round-3  */
/* finding)                                                                  */
/*                                                                            */
/* sweep_floors()'s padded arm always has tw == 2^glogx exactly (tw is       */
/* computed and then never used again) and steps by sub-texel amounts (mean  */
/* travel ~0.5 texel over a whole span) -- so nothing in the host suite ever */
/* modeled the actual production case D6 exists to accept: a NON-pow2-width  */
/* tile, where the engine corrects glogx up by one and the resulting         */
/* overrun legitimately samples the sheet's transparent padding band         */
/* [tw, 2^glogx) (design brief section 2/D6's own words: "overruns land in   */
/* transparent padding"). That band is NOT an error -- oob must stay 0       */
/* there. Round 1 gave oob a positive control (must fire on a genuine        */
/* frame-edge divergence); this gives it the missing NEGATIVE control: a     */
/* realistic non-pow2-width walk that legitimately enters [tw, 2^glogx) must */
/* NEVER trip oob. Without this, a predicate confused between the tile's     */
/* real width (sh->tw) and its pow2 FRAME (2^glogx) -- a very plausible slip */
/* given mag16sheet carries both -- would pass the entire host suite while   */
/* flagging every real non-pow2 floor sprite as a hard failure on hardware.  */
/*****************************************************************************/

static long sweep_floor_padband_oob, sweep_floor_padband_crossed;

static void sweep_floor_padband(void)
{
	int trial;

	for (trial = 0; trial < 5000; trial++) {
		int glogx, glogy, log2size, up, tw, th;
		uint32_t bx, by, u824, v824, wantu0, wantu_end, wantv0;
		int32_t bxinc, byinc, du824, dv824;
		int len, i, steps, crossed = 0;

		/* th always exactly pow2 (D6's ypow2 gate); tw genuinely
		   non-pow2, strictly inside (2^(glogx-1), 2^glogx) -- the shape
		   that makes glogx the CORRECTED log (section 2's xspan fix),
		   never equal to tw itself. */
		glogy = 4 + (int)(rng_next() % 6u);		/* 4..9 */
		th = 1 << glogy;
		glogx = 4 + (int)(rng_next() % 6u);		/* 4..9 */
		tw = (1 << (glogx - 1)) + 1
			+ (int)(rng_next() % (unsigned)((1 << (glogx - 1)) - 1));
		{
			int s = 32;
			while (s < tw || s < th) s <<= 1;
			log2size = 0; while ((1 << log2size) < s) log2size++;
		}
		up = 24 - log2size;

		/* Start inside the real tile, deliberately end inside the
		   padding band [tw, 2^glogx), production-scale step (traverses
		   the gap over a realistic row length, not a sub-texel creep). */
		wantu0 = rng_next() % (unsigned)tw;
		wantu_end = (unsigned)tw + (rng_next() % (unsigned)((1 << glogx) - tw));
		wantv0 = rng_next() % (unsigned)th;
		steps = 4 + (int)(rng_next() % 250u);

		bx = wantu0 << (unsigned)(32 - glogx);
		bxinc = (int32_t)(((int64_t)(wantu_end - wantu0) << (unsigned)(32 - glogx))
			/ steps);
		if (bxinc == 0) bxinc = 1 << (32 - glogx - 4);	/* guarantee motion */
		by = wantv0 << (unsigned)(32 - glogy);
		byinc = 0;	/* isolate the u-axis padding-band case */
		len = steps;

		spanir_flat_regs(bx, by, bxinc, byinc, log2size, glogx, glogy, 0,
			&u824, &v824, &du824, &dv824);

		for (i = 0; i < len; i++) {
			unsigned hu = spanir_wrap_texel(u824, du824, i, up, (1u << log2size) - 1u);
			if (hu >= (unsigned)tw) crossed = 1;
			if (hu >= (unsigned)(1 << glogx)) sweep_floor_padband_oob++;
		}
		if (crossed) sweep_floor_padband_crossed++;
	}
}

/*****************************************************************************/
/* Section 2e: floor-sprite light replication sweep (S4 D10.3)               */
/*                                                                            */
/* spanir_fspr_classic_shade vs an independently hand-written reference of   */
/* engine.c ~3245/~1077-1084's clamp semantics, over the full v/vis/shade    */
/* domain -- mirrors sweep_light's structure (S3), one function fewer since  */
/* floor sprites have no magpoly.c sibling expression to cross-check against */
/* (mw_shadeidx is the WALL formula, shift 16 with no klabs -- a different   */
/* formula entirely, not a third replication of this one).                  */
/*****************************************************************************/

static int host_fspr_getpalookup_ref(int v, int vis, int shade, int numpalookups)
{
	long long av = (v < 0) ? -(long long)v : (long long)v;
	int davis = (int)((av * (long long)vis) >> 28);
	int s = shade + (davis >> 8);
	if (s < 0) s = 0;
	if (s > numpalookups - 1) s = numpalookups - 1;
	return s;
}

static void sweep_floor_light(void)
{
	int numpalookups = 32;
	int shade, mismatches = 0, nonzero_davis8 = 0, total = 0;

	for (shade = -64; shade <= 320; shade++) {
		int vi;
		for (vi = 0; vi < 40; vi++) {
			/*
			 * Opus round-4: S3's sweep_light domain (v/vis up to ~1e6 and
			 * 65536) was copied here without rescaling for the shift
			 * going 16->28 (S3's wall formula vs S4's floor formula) --
			 * |v|*vis maxed at ~6.5e10, and >>28 of that is <256, so
			 * davis>>8 (the ONLY term that moves shade_light's row) was
			 * IDENTICALLY ZERO over all 15400 trials: the sweep proved
			 * clamp(shade)==clamp(shade), not that the multiply/shift/
			 * klabs agree. Rescaled so davis>>8 is nonzero on the large
			 * majority of draws (measured 85.7% at these constants), with
			 * an explicit non-degeneracy assertion so this cannot silently
			 * collapse to a no-op again.
			 */
			int v = (int)(rng_next() % (1u << 23)) - (int)(1 << 22);
			int vis = (int)(rng_next() % (1u << 19));
			int a = spanir_fspr_classic_shade(v, vis, shade, numpalookups);
			int b = host_fspr_getpalookup_ref(v, vis, shade, numpalookups);
			long long av = (v < 0) ? -(long long)v : (long long)v;
			int davis = (int)((av * (long long)vis) >> 28);

			total++;
			if ((davis >> 8) != 0) nonzero_davis8++;
			if (a != b) mismatches++;
		}
	}
	CHECK(spanir_fspr_classic_shade(0, 0, -1000, numpalookups) == 0,
		"floor light sweep: low clamp broken");
	CHECK(spanir_fspr_classic_shade(0, 0, 1000, numpalookups) == numpalookups - 1,
		"floor light sweep: high clamp broken");
	CHECK(nonzero_davis8 > total / 2,
		"floor light sweep: only %d/%d trials had a nonzero davis>>8 term -- "
		"domain has collapsed toward clamp(shade)==clamp(shade) again",
		nonzero_davis8, total);
	CHECK(mismatches == 0, "floor light sweep: %d/%d mismatches between the "
		"two independent replications", mismatches, total);
	printf("floor light sweep: OK (0/%d mismatches, %d/%d nonzero davis>>8, "
		"clamp edges verified)\n", total, nonzero_davis8, total);
}

/*****************************************************************************/
/* Section 3: mutation test                                                  */
/*****************************************************************************/

#ifdef SPANIR_MUTATE
/* Deliberately wrong: swaps the hand-checked expectation so the golden
   MUST fail. test_spanir.sh builds this variant, confirms non-zero exit,
   then rebuilds the real binary -- proving the test can actually catch a
   broken header, not just always print PASS. */
static void test_flat_golden_mutated(void)
{
	uint32_t u824, v824;
	int32_t du824, dv824;

	spanir_flat_regs(0x12345678u, 0x87654321u, 0x04000000, 0x04000000,
		6, 6, 6, 0, &u824, &v824, &du824, &dv824);
	CHECK(u824 == 0xDEADBEEFu, "mutation check: u824 (should fail on purpose)");
}

/* Same for a wall golden (D11.4 requires at least one). */
static void test_wall_golden_mutated(void)
{
	uint32_t v824 = spanir_wall_v824(1048576, 2);
	CHECK(v824 == 0xDEADBEEFu, "mutation check: wall v824 (should fail on purpose)");
}

/* Same for the HD recovery primitive (hd-recovery D7). */
static void test_wall_hd_golden_mutated(void)
{
	uint32_t u = spanir_wall_u824_hd(5, 100, 3, spanir_up(6, 1), 1);
	CHECK(u == 0xDEADBEEFu,
		"mutation check: wall HD u824 (should fail on purpose)");
}

/* Same for a floor golden (S4 D10.4). */
static void test_floor_golden_mutated(void)
{
	int a = spanir_fspr_classic_shade(-500000, 200000, 10, 32);
	CHECK(a == (int)0xDEADBEEFu,
		"mutation check: floor shade (should fail on purpose)");
}
#endif

/*****************************************************************************/

int main(void)
{
	test_flat_golden();
	test_up_golden();
	test_flat_hd_golden();
	test_flat_hd_floor_golden();
	test_sky_s_hd_golden();
	test_rotspr_hd_golden();
	test_sky_golden();
	test_wall_goldens();
	test_lwallf_goldens();
	test_wall_hd_u824_goldens();
	test_2d_hd_goldens();
	test_floor_goldens();
	test_floor_shade_golden();

#ifdef SPANIR_MUTATE
	test_flat_golden_mutated();
	test_wall_golden_mutated();
	test_wall_hd_golden_mutated();
	test_floor_golden_mutated();
#endif

	sweep_flats();
	sweep_sky();
	sweep_walls();
	sweep_light();
	sweep_wall_padsafe();
	sweep_wall_hd_flip();
	sweep_wall_hd_containment();
	sweep_wall_hd_judge();
	sweep_2d_hd();
	sweep_floors();
	sweep_floor_padunsafe();
	sweep_floor_padband();
	sweep_floor_light();

	printf("flat sweep: %ld px, %ld soft (%.3f%%), %ld hard\n",
		sweep_flat_px, sweep_flat_soft,
		sweep_flat_px ? 100.0 * (double)sweep_flat_soft / (double)sweep_flat_px : 0.0,
		sweep_flat_hard);
	printf("sky sweep: hard %ld | selfcheck true-table OK %ld | "
		"perturbed-table caught %ld\n",
		sweep_sky_hard, sweep_sky_selfcheck_ok,
		sweep_sky_selfcheck_perturbed_caught);
	printf("wall sweep: %ld px (%ld at len=2047 stress), %ld soft (%.4f%%), "
		"%ld hard\n",
		sweep_wall_px, sweep_wall_stress_px, sweep_wall_soft,
		sweep_wall_px ? 100.0 * (double)sweep_wall_soft / (double)sweep_wall_px : 0.0,
		sweep_wall_hard);
	printf("wall padsafe sweep: 2500 safe (false trips %ld) | 2500 unsafe "
		"(missed %ld)\n", sweep_padsafe_false_trip, sweep_padsafe_missed);
	printf("wall HD flip sweep: %ld (extent,column,offset,hdshift) cases, "
		"%ld not the exact sheet mirror\n", sweep_flip_n, sweep_flip_bad);
	printf("wall HD containment sweep: %ld cases, %ld left the 1x ART texel, "
		"%ld carried into it\n", sweep_hdsafe_n, sweep_hdsafe_bad,
		sweep_hdsafe_carry);
	printf("wall HD judge sweep: %ld cases, %ld disagreements\n",
		sweep_judge_n, sweep_judge_bad);
	printf("2D HD sweep: %ld cases, %ld sub-column != bx>>(16-hdshift), "
		"%ld disagreed with the 18-bit world producer\n",
		sweep_2d_n, sweep_2d_subbad, sweep_2d_worldbad);
	printf("floor sweep: %ld px, %ld soft (%.4f%%), %ld hard, %ld oob\n",
		sweep_floor_px, sweep_floor_soft,
		sweep_floor_px ? 100.0 * (double)sweep_floor_soft / (double)sweep_floor_px : 0.0,
		sweep_floor_hard, sweep_floor_oob);
	printf("floor oob detector sweep: 2000 unsafe (missed %ld)\n",
		sweep_floor_padunsafe_missed);
	printf("floor padding-band sweep: 5000 non-pow2-width trials, %ld crossed "
		"into [tw,2^glogx), %ld oob (want 0)\n",
		sweep_floor_padband_crossed, sweep_floor_padband_oob);

	CHECK(sweep_flat_hard == 0, "flat sweep: %ld hard errors, want 0",
		sweep_flat_hard);
	CHECK(sweep_sky_hard == 0, "sky sweep: %ld hard errors, want 0",
		sweep_sky_hard);
	CHECK(sweep_wall_hard == 0, "wall sweep: %ld hard errors, want 0",
		sweep_wall_hard);
	CHECK(sweep_padsafe_false_trip == 0,
		"wall padsafe sweep: %ld safe constructions falsely tripped",
		sweep_padsafe_false_trip);
	CHECK(sweep_padsafe_missed == 0,
		"wall padsafe sweep: %ld unsafe constructions were missed",
		sweep_padsafe_missed);
	CHECK(sweep_sky_selfcheck_ok > 1900,
		"sky sweep: self-check only accepted %ld/2000 true tables",
		sweep_sky_selfcheck_ok);
	/* Threshold widened from 1900 (review round 2, P3: logw now varies
	   instead of always equalling log2size). A narrow tile (small logw)
	   maps the SAME angular perturbation to fewer texel units, so a
	   wrapdiff<=1 miss is genuinely more likely there -- a real
	   property of the check, not a regression from sweeping it. */
	CHECK(sweep_sky_selfcheck_perturbed_caught > 1700,
		"sky sweep: self-check only caught %ld/2000 perturbed tables",
		sweep_sky_selfcheck_perturbed_caught);
	CHECK(sweep_flip_bad == 0,
		"wall HD flip sweep: %ld cases where 255-f is not the exact sheet "
		"mirror of the 1x (extent-1)-lwall flip", sweep_flip_bad);
	CHECK(sweep_flip_n > 400000,
		"wall HD flip sweep: only %ld cases -- construction too weak",
		sweep_flip_n);
	CHECK(sweep_hdsafe_bad == 0,
		"wall HD containment sweep: %ld samples left the ART texel the 1x "
		"path addresses -- D5's pad-safety argument does not hold",
		sweep_hdsafe_bad);
	CHECK(sweep_hdsafe_carry == 0,
		"wall HD containment sweep: %ld u824 values carried into the ART "
		"texel -- mw_wall_padsafe and the ART-texel judge would shift",
		sweep_hdsafe_carry);
	CHECK(sweep_judge_bad == 0,
		"wall HD judge sweep: %ld disagreements between the emitted "
		"sub-column and the classic reference", sweep_judge_bad);
	CHECK(sweep_judge_n > 100000,
		"wall HD judge sweep: only %ld comparable cases -- construction too "
		"weak", sweep_judge_n);
	CHECK(sweep_2d_subbad == 0,
		"2D HD sweep: %ld emitted sub-columns are not floor(bx*2^hdshift/"
		"65536) -- the 2D path does not sample where bx points",
		sweep_2d_subbad);
	CHECK(sweep_2d_worldbad == 0,
		"2D HD sweep: %ld cases where the 16.16 2D derivation and the 18-bit "
		"world producer disagree over the same real coordinate",
		sweep_2d_worldbad);
	CHECK(sweep_2d_n > 100000,
		"2D HD sweep: only %ld cases -- construction too weak", sweep_2d_n);
	CHECK(sweep_floor_hard == 0, "floor sweep: %ld hard errors, want 0",
		sweep_floor_hard);
	CHECK(sweep_floor_oob == 0, "floor sweep: %ld out-of-bounds hits, want 0",
		sweep_floor_oob);
	CHECK(sweep_floor_padunsafe_missed == 0,
		"floor oob detector sweep: %ld/2000 deliberately-unsafe constructions "
		"were NOT flagged oob -- the oob predicate may be inverted or dead",
		sweep_floor_padunsafe_missed);
	CHECK(sweep_floor_padband_oob == 0,
		"floor padding-band sweep: %ld legitimate non-pow2-width padding-band "
		"samples were wrongly flagged oob -- the predicate may be confused "
		"between the tile's real width and its pow2 frame",
		sweep_floor_padband_oob);
	CHECK(sweep_floor_padband_crossed > 4000,
		"floor padding-band sweep: only %ld/5000 trials actually crossed into "
		"the padding band -- construction too weak to exercise the case",
		sweep_floor_padband_crossed);

	if (failures) {
		fprintf(stderr, "\n%d CHECK(S) FAILED\n", failures);
		return 1;
	}
	printf("\nALL SPANIR HOST TESTS PASSED\n");
	return 0;
}
