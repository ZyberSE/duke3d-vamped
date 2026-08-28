/*
 * spanir_math.h -- pure integer conversion + judge arithmetic for the S2
 * span IR (opaque flats and parallaxtype-0 sky). See
 * tasks/plan-s2-span-ir.md D3/D9/D11.
 *
 * Header-only, zero OS/hardware includes, so the SAME implementation
 * compiles into engine/src/mag16.c and engine/src/magpoly.c (the Amiga
 * cross build) and tools/spanir_host.c (the host arithmetic harness,
 * tools/test_spanir.sh) -- one set of goldens proves one set of code, not
 * two independently-typed copies that could silently drift apart.
 *
 * Integer/64-bit math only (no floating point), C99, tabs. Every function
 * here mirrors an already-certified conversion elsewhere in the tree
 * (mag16_flatspan for flats, mw_rawrow's sky v conversion for sky) -- see
 * each function's comment for its source anchor. Where this plan's math
 * and that certified code disagree, the certified code wins (plan
 * section 8); no disagreement was found while writing this file.
 */

#ifndef SPANIR_MATH_H
#define SPANIR_MATH_H

#include <stdint.h>

/*****************************************************************************/
/* The sheet-scale primitive, shared by every class below                    */
/*****************************************************************************/

/*
 * One ART texel in 8:24 sheet units -- the shift the wall, masked, sky and
 * 2D emitters build `u = arttexel << up` with, and the one every judge
 * reverses to recover an ART texel from an 8:24 coordinate.
 *
 * Maggie's uCoord/vCoord are 8:24 normalised over the WHOLE sheet, so its
 * texel is `u >> (24 - log2size)`; an HD sheet is 2^hdshift larger and
 * holds 2^hdshift times the content, so one ART texel spans 2^hdshift of
 * its texels and `up` must be that much larger.
 *
 * Header-only and host-goldened so there is exactly ONE definition of this
 * derivation, the way msc_crc.h and msc_validate.h hold theirs -- eight
 * hand-written copies is how commit 1309456 came to correct some of them
 * and miss others (Opus review round 4, P2).
 */
static inline int spanir_up(int log2size, int hdshift)
{
	return 24 - log2size + hdshift;
}

/*****************************************************************************/
/* Flats                                                                     */
/*****************************************************************************/

/*
 * Packed-hline coords (bx/by, already LEFT-anchored by the caller, exactly
 * as a16.c's divert re-anchors before calling mag16_flatspan) to 8:24 sheet
 * units. Mirrors mag16_flatspan()'s conversion (mag16.c) verbatim -- this is
 * the certified encoding, copied, not re-derived.
 *
 * hdshift: unlike the wall/sky emitters, which BUILD u824 as
 * `arttexel << up` and therefore inherit the HD compensation from `up`
 * alone, this conversion shifts bx DOWN by a term containing log2size --
 * which cancels log2size straight out of the sheet-texel expression
 * (u824 >> (24 - log2size) reduces to bx >> (32 - logw), the ART texel).
 * On a 2^hdshift-larger sheet holding 2^hdshift-larger content the sheet
 * texel has to be the ART texel scaled by the same factor, so the shift
 * must lose hdshift bits. Without it an HD flat/floor sprite draws its
 * tile at 2^hdshift magnification while the judge, whose
 * up = 24 - log2size + hdshift is written for the corrected coordinate,
 * reports a mismatch on every pixel.
 *
 * msc_geometry_ok guarantees the sheet covers the scaled tile
 * (log2size >= logw + hdshift), so the result stays >= 8.
 */
static inline int spanir_flat_shift(int log2size, int logtile, int hdshift)
{
	return 8 + log2size - logtile - hdshift;
}

static inline void spanir_flat_regs(
	uint32_t bx, uint32_t by, int32_t bxinc, int32_t byinc,
	int log2size, int logw, int logh, int hdshift,
	uint32_t *u824, uint32_t *v824, int32_t *du824, int32_t *dv824)
{
	int ushift = spanir_flat_shift(log2size, logw, hdshift);
	int vshift = spanir_flat_shift(log2size, logh, hdshift);
	*u824  = bx >> ushift;
	*v824  = by >> vshift;
	*du824 = bxinc >> ushift;
	*dv824 = byinc >> vshift;
}

/*
 * Hardware-simulated sheet texel at pixel i of a span: u_i = u824 + i*du824
 * (32-bit wrap, correct because 2^32 is a whole number of sheet periods --
 * the sheet is 2^log2size texels wide and 2^up is one texel in 8:24 units),
 * then the sheet texel index is texel_u = (u_i >> up) & ((1<<logbits)-1)
 * (mask to the TILE's own width -- the sheet is the tile repeated, so the
 * low logbits bits of the sheet-relative index are the tile-relative one).
 * up = 24 - log2size for both flats and sky (up is the caller's to compute
 * and pass, since it needs the sheet's log2size, which this header does not
 * track). Shared by the flat and sky judges alike.
 */
static inline unsigned spanir_hw_texel(uint32_t u824, int32_t du824, int i,
	int up, int logbits)
{
	uint32_t ui = u824 + (uint32_t)((int64_t)i * (int64_t)du824);
	uint32_t mask = (logbits >= 32) ? 0xFFFFFFFFu : ((1u << logbits) - 1u);
	return (unsigned)((ui >> up) & mask);
}

/*
 * Classic flat reference texel at pixel i: the CPU loop's own arithmetic
 * (a16.c w16_hlineasm4's fallback: buf[(bx>>xsh)<<ysz + ...]), computed with
 * classic 32-bit unsigned wrap, not the IR's 8:24 encoding -- the judge must
 * compare two INDEPENDENT derivations, not the same one read back.
 */
static inline unsigned spanir_flat_classic_texel(uint32_t left, int32_t inc,
	int i, int logbits)
{
	uint32_t v = left + (uint32_t)((int64_t)i * (int64_t)inc);
	return (unsigned)(v >> (32 - logbits));
}

/* Wrap-aware absolute difference in a ring of (mask+1) values (mask =
 * (1<<logbits)-1), exactly as magpoly.c's DUKEWALLRAWCHECK judge computes
 * it (magpoly.c ~2044-2051): the shorter way around the ring. */
static inline unsigned spanir_wrapdiff(unsigned a, unsigned b, unsigned mask)
{
	unsigned d = (a > b) ? (a - b) : (b - a);
	unsigned wrapd = mask + 1u - d;
	return (d < wrapd) ? d : wrapd;
}

/* Same, generalised to an arbitrary modulus (sky v wraps on the tile's
 * REAL height, not a power-of-two mask). */
static inline unsigned spanir_moddiff(unsigned a, unsigned b, unsigned modulus)
{
	unsigned d = (a > b) ? (a - b) : (b - a);
	unsigned wrapd = modulus - d;
	return (d < wrapd) ? d : wrapd;
}

/*****************************************************************************/
/* Sky (parallaxtype 0 only)                                                 */
/*****************************************************************************/

/*
 * The exact-u generator (plan D7). A(j) is the SAME angle-space numerator
 * the classic path folds through mulscale23 + globalang, just kept in full
 * 64-bit precision instead of being truncated at intermediate steps:
 *
 *     A(j) = (j - halfxdimen) * n + (globalang << 23)
 *
 * n = mulscale16(xdimenrecip, viewingrange), the SAME per-frame constant
 * parascan computes (engine.c). Computed here as int64 explicitly so the
 * caller cannot accidentally truncate before the shift below.
 */
static inline int64_t spanir_sky_A(int j, int halfxdimen, int32_t n,
	int32_t globalang)
{
	return (int64_t)(j - halfxdimen) * (int64_t)n
	     + ((int64_t)globalang << 23);
}

/*
 * The A-shift. Its defining identity is s + up == 23 + k: the classic path
 * reaches the tile texel as mulscale23(...) >> k, i.e. A >> (23 + k), and
 * this generator reaches the same texel as (A >> s) >> up. Since
 * up = 24 - log2size + hdshift, s = log2size + k - 1 - hdshift.
 *
 * The -hdshift is NOT optional and does not come for free with `up`: the
 * xpan term below is scaled by up and therefore self-corrects, but the A
 * term is scaled by s alone. Getting only one of the two right leaves the
 * generator disagreeing with itself, which the run's mandatory 3-point
 * self-check then reports as a decline -- every parallax sky silently
 * falling back to the CPU.
 */
static inline int spanir_sky_s(int log2size, int k, int hdshift)
{
	return log2size + k - 1 - hdshift;
}

/*
 * u824(j) = (A(j) >> s) + (xpan << up). NO half-texel bias (unlike the wall
 * path's mwr_u824, whose "+ (1<<(up-1))" bias is for a texel-ANCHORED u;
 * here the anchor carries a sub-texel fraction of its own and a bias could
 * cross a texel boundary -- see the plan's D7 rationale).
 *
 * du824 = n >> s, exact same shift, one call per run (constant per sky
 * row-run since parascan holds swal constant for parallaxtype 0/1).
 */
static inline uint32_t spanir_sky_u824(int64_t A, int s, int up, int32_t xpan)
{
	return (uint32_t)(A >> s) + ((uint32_t)xpan << up);
}

static inline int32_t spanir_sky_du824(int32_t n, int s)
{
	return (int32_t)((int64_t)n >> s);
}

/*
 * v conversion, copied VERBATIM from mw_rawrow's certified sky path
 * (magpoly.c ~1972-1983): thper = th << (vsh+16), vp0 = zd + vinc*yterm
 * (unsigned wrap on the cast), vpx = vp0 % thper (the sky-only modulo;
 * dvr is forced to 0 by the caller, sky v does not step within a row),
 * v0 = vpx >> shft (shft = vsh + 16 - up; shift left by -shft if shft<0,
 * exactly as mw_rawrow's shpos/nshft split does), then the sheet texel is
 * (v0 >> up) % th (modulo the REAL tile height, not a power-of-two mask --
 * sky tiles are not pow2 in y).
 */
static inline unsigned spanir_sky_v_texel(int32_t zd, int32_t vinc, int yterm,
	unsigned int thper, int shft, int up, int th)
{
	uint32_t vp0 = (uint32_t)(zd + vinc * yterm);
	uint32_t vpx = vp0 % thper;
	uint32_t v0  = (shft >= 0) ? (vpx >> shft) : (vpx << (-shft));
	return (unsigned)((v0 >> up) % (unsigned)th);
}

/*****************************************************************************/
/* Walls (S3, tasks/plan-s3-wall-ir.md D6/D9)                                */
/*****************************************************************************/

/*
 * 8.(vsh+16) -> 8:24 conversion, WALL branch only (no thper fold -- that is
 * sky-only, magpoly.c mw_rawrow ~1973-1984). shft = vsh + 16 - up.
 *
 * Position (a vplc0 value) converts as UNSIGNED, mirroring mw_rawrow's
 * `unsigned int vpx`/`v0`. The per-row step (vinc) converts as SIGNED,
 * mirroring mw_rawrow's `int dvr`/`dv` -- a wall receding from the viewer
 * has negative vinc, and the certified code sign-extends it on the
 * shft>=0 branch (arithmetic >>) rather than treating it as unsigned. Two
 * separate functions, not one reused for both, because the two certified
 * call sites use different C types for their operand (unsigned vs int) and
 * a shared function would have to pick one, silently changing the other.
 */
static inline uint32_t spanir_wall_v824(int32_t vplc0, int shft)
{
	uint32_t vpx = (uint32_t)vplc0;
	return (shft >= 0) ? (vpx >> shft) : (vpx << (-shft));
}

static inline int32_t spanir_wall_dv824(int32_t vinc, int shft)
{
	return (shft >= 0) ? (vinc >> shft) : (vinc << (-shft));
}

/*
 * Hardware-simulated sheet texel at pixel i, against an ALREADY-COMPUTED
 * wrap mask (not derived from logbits here): walls and masked sprites wrap
 * against mwc.uwrap/vwrap (magpoly.c ~2521-2526), which is (tw-1)/(th-1)
 * for an ordinary pow2 tile but (1<<log2size)-1 -- the SHEET's mask -- for
 * a padded masked sheet whose real tile size is not a power of two. The
 * flat/sky spanir_hw_texel() derives its mask from a logbits count instead
 * because a flat/sky sheet's tile is always pow2 by construction; walls and
 * masked sprites are the only surfaces where the mask itself can differ
 * from a plain (1<<logbits)-1, so they get their own primitive.
 */
static inline unsigned spanir_wrap_texel(uint32_t coord824, int32_t d824, int i,
	int up, uint32_t mask)
{
	uint32_t ci = coord824 + (uint32_t)((int64_t)i * (int64_t)d824);
	return (unsigned)((ci >> up) & mask);
}

/*
 * Classic wall u reference: the CPU column loop's own wrap (engine.c
 * wallscan ~2904-2906 / maskwallscan ~1534-1536): pow2 tile masks against
 * (tsizx-1); non-pow2 (padded masked sprite) wraps with %tsizx -- which,
 * for a sprite whose lwal+xpan never reaches tsizx (it never wraps by
 * construction, brief section 4), degenerates to the identity and simply
 * proves no accidental wrap occurred.
 */
static inline unsigned spanir_wall_classic_u(int lwal, int xpan, int tsizx,
	int pow2)
{
	unsigned v = (unsigned)(lwal + xpan);
	return pow2 ? (v & (unsigned)(tsizx - 1)) : (v % (unsigned)tsizx);
}

/*****************************************************************************/
/* Walls, HD sub-texel recovery (hd-recovery, tasks/plan-hd-recovery.md D2/D3)*/
/*****************************************************************************/

/*
 * THE SUB-TEXEL OFFSET, `lwallf` (D2).
 *
 * Build's three lwall producers all reach the ART column by truncating a
 * fixed-point u: prepwall's `l>>18`, the face sprite's `linum>>16`, the wall
 * sprite's `z>>8`. lwallf keeps the eight bits immediately below that
 * truncation, so
 *
 *     u_true(x) = lwall[x] + lwallf[x] / 256
 *
 * to 1/256 of an ART texel. `>>` is arithmetic everywhere in this file, so
 * both halves floor together and the identity holds for a negative u as well:
 * lwallf is the offset from the FLOORED integer and is therefore always in
 * 0..255. That range is the whole safety argument for D5 -- an HD sample
 * built from it can never leave the ART texel the 1x path already addresses.
 *
 * `fracbits` is how many fraction bits the producer's value carries (18, 16,
 * 8) and must be >= 8.
 */
static inline int spanir_lwallf64(int64_t u_fixed, int fracbits)
{
	return (int)((uint32_t)(u_fixed >> (fracbits - 8)) & 0xFFu);
}

static inline int spanir_lwallf(int32_t u_fixed, int fracbits)
{
	return spanir_lwallf64((int64_t)u_fixed, fracbits);
}

/*
 * THE FLIP (D2). engine.c mirrors a flipped wall or sprite by
 * `lwall[x] = (extent-1) - lwall[x]` -- prepwall spells it as a decremented
 * walxrepeat (engine.c:1938-1939), the wall sprite as `j = xspan-1`
 * (engine.c:4684-4686); the two are the same mirror.
 *
 * The exact generalisation of that to sub-texel resolution is the mirror of
 * the whole sheet: a surface of S sub-columns maps sub-column k to S-1-k.
 * With k = (lwall<<hdshift) + fhd and the mirrored integer (extent-1)-lwall
 * already in lwall[], the offset that reproduces S-1-k for every hdshift is
 * the ONE'S COMPLEMENT of the fraction, 255-f -- NOT its negation:
 *
 *     hdshift 1: floor((255-f)*2/256) == 1 - floor(f*2/256)
 *     hdshift 2: floor((255-f)*4/256) == 3 - floor(f*4/256)
 *
 * (both swept exhaustively over f in tools/spanir_host.c). Negating instead
 * would put the sample one sub-column BELOW the mirrored ART texel's own
 * first sub-column, i.e. in the neighbouring texel, disagreeing with the 1x
 * flip for every f > 0.
 */
static inline int spanir_lwallf_flip(int lwalf)
{
	return 255 - lwalf;
}

/*
 * fhd: the sub-texel offset expressed in SHEET texels of an hdshift sheet,
 * floor(lwalf * 2^hdshift / 256). The scale is a MULTIPLY, not a left shift:
 * left-shifting a negative int is undefined behaviour (C99 6.5.7p4), and a
 * (contract-violating) negative lwalf is exactly the case this expression
 * has to keep well-defined. The right shift is arithmetic, so such a value
 * floors downwards like every other coordinate in this file instead of
 * wrapping to a huge positive one. hdshift <= 2 and |lwalf| stays far inside
 * 32 bits, so the product cannot overflow.
 */
static inline int spanir_wall_fhd(int lwalf, int hdshift)
{
	return (int)(((int32_t)lwalf * (int32_t)(1 << hdshift)) >> 8);
}

/*
 * D3 -- THE wall/masked u in 8:24 sheet units. Every emitter, judge and
 * divert on the wall path calls this; no site spells its own copy
 * (tasks/lessons.md 2026-08-22: remove the defect class, not the instance).
 *
 * hdshift == 0 returns the legacy expression `((lwal+xpan)<<up) +
 * (1<<(up-1))` bit for bit -- lwalf is not read at all, which is what makes
 * the 1x package byte-identical by construction.
 *
 * hdshift > 0 adds the sub-texel term at SHEET resolution and biases by half
 * a SHEET texel instead of half an ART one, so the sampled sheet column is
 *
 *     u824 >> (up-hdshift) == ((lwal+xpan) << hdshift) + fhd
 *
 * i.e. floor(u_true * 2^hdshift) -- genuine full-2x horizontal. The legacy
 * bias made that expression 2k+1 for every column, which is the whole defect
 * this recovers (tasks/hd-full-pr1-hw-results.md, "What HD actually buys").
 *
 * The added terms cannot carry into the ART texel: with fhd <= 2^hdshift-1
 * their sum is 2^up - 2^(up-1-hdshift) < 2^up, so `u824 >> up` -- what
 * mw_wall_padsafe and the ART-texel judge read -- is unchanged from legacy.
 */
static inline uint32_t spanir_wall_u824_hd(int lwal, int lwalf, int xpan,
	int up, int hdshift)
{
	uint32_t base = (uint32_t)(lwal + xpan) << up;

	if (hdshift <= 0)
		return base + (1u << (up - 1));
	return base
	     + ((uint32_t)spanir_wall_fhd(lwalf, hdshift) << (up - hdshift))
	     + (1u << (up - 1 - hdshift));
}

/*
 * The judge's sibling of the above (D4): the sheet sub-column the classic
 * column reference says this column must sample, built from r->lwal/lwalf/
 * xpanning directly and NEVER from the emitted u824 or its intermediates.
 *
 * The fhd term is deliberately spelled UNSIGNED here rather than calling
 * spanir_wall_fhd(): on the producers' contract domain (lwalf in 0..255) the
 * two expressions agree, and off it they do not -- so a producer that ever
 * emitted a negative offset is caught by the judge instead of being followed
 * into the same wrong answer.
 */
static inline unsigned spanir_wall_classic_sub(int lwal, int lwalf, int xpan,
	int tsizx, int pow2, int hdshift)
{
	unsigned t = spanir_wall_classic_u(lwal, xpan, tsizx, pow2);
	return (t << hdshift) + ((((unsigned)lwalf) << hdshift) >> 8);
}

/*
 * Classic wall v reference at pixel i: r->shiftval applied DIRECTLY (not
 * decomposed into vsh/up/shft the way the builder's conversion is) --
 * r->shiftval == vsh+16 exactly, and D9 requires the judge to use the
 * request's own already-certified field, not the builder's derived one.
 */
static inline unsigned spanir_wall_classic_v(int32_t zd, int32_t vinc, int yterm,
	int shiftval, int tsizy, int pow2)
{
	unsigned vp = (unsigned)(zd + vinc * yterm);
	unsigned vt = vp >> shiftval;
	return pow2 ? (vt & (unsigned)(tsizy - 1)) : (vt % (unsigned)tsizy);
}

/*
 * Classic shade index: a FRESH replication of engine.c's getpalookup
 * (~1077-1084: min(max(dashade+(davis>>8),0),numpalookups-1)) with
 * davis = mulscale16(swal,vis) (a 64-bit product, matching Build's
 * mulscale16 semantics exactly -- swal*vis can exceed 32 bits). Written
 * independently of mw_shadeidx (magpoly.c), which has the identical shape
 * by necessity (both implement the same certified formula) but must stay
 * a SEPARATE piece of code per D9/quality-obligation-3: a judge that calls
 * the thing it judges proves nothing.
 */
static inline int spanir_wall_classic_shade(int shade, int swal, int vis,
	int numpalookups)
{
	int davis = (int)(((int64_t)swal * (int64_t)vis) >> 16);
	int s = shade + (davis >> 8);
	if (s < 0) s = 0;
	if (s > numpalookups - 1) s = numpalookups - 1;
	return s;
}

/*****************************************************************************/
/* Floor sprites (S4, tasks/plan-s4-floor-sprites.md D8)                     */
/*****************************************************************************/

/*
 * Classic floor-sprite shade index: a FRESH replication of
 * ceilspritehline's own expression (engine.c ~3245:
 * "getpalookup((int)mulscale28(klabs(v),globvis),globalshade)"), through
 * getpalookup's clamp (engine.c ~1077-1084: min(max(dashade+(davis>>8),0),
 * numpalookups-1)). mulscale28(a,d) is a signed 64-bit product shifted
 * right 28 (engine/include/pragmas.h: "imull %edx; shrdl $28,%edx,%eax" ==
 * (int32)(((int64)a*d)>>28)); klabs is plain absolute value. Written
 * independently of both spanir_wall_classic_shade (a different formula --
 * shift 16, no klabs) and magpoly.c's mw_shadeidx (D9/quality-obligation-3:
 * a judge must not call the thing it judges, or share its expression with
 * a sibling judge by copy-paste).
 */
static inline int spanir_fspr_classic_shade(int v, int vis, int shade,
	int numpalookups)
{
	int av = (v < 0) ? -v : v;
	int davis = (int)(((int64_t)av * (int64_t)vis) >> 28);
	int s = shade + (davis >> 8);
	if (s < 0) s = 0;
	if (s > numpalookups - 1) s = numpalookups - 1;
	return s;
}

#endif /* SPANIR_MATH_H */
