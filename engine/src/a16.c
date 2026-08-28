/*
 * a16.c -- the 16-bit (RGB565) span-primitive family for DUKE16 mode.
 *
 * Design (tasks/handover-tex16-fas0.md, Fas 1): the engine is untouched and
 * keeps all its pixel-index arithmetic (bytesperline stays xdim, ylookup is
 * pixel-scaled), while every a_68k.s span primitive carries a three-
 * instruction trampoline that jumps here when `duke16live` is set. Each
 * function below takes ITS ASM CONTRACT's register arguments (the REG()
 * signatures mirror a.h exactly -- the trampoline is a plain jmp, the
 * arguments are already in the right registers) and interprets the incoming
 * frame pointer as frameplace + PIXEL INDEX, writing UWORDs at
 * frameplace + index*2.
 *
 * Colour: 8-bit palookup table pointers arriving in the arguments are mapped
 * to lazily built RGB565 twins (numpalookups*256 UWORDs per palookup) generated
 * from curpalettefaded -- the exact colours the 8-bit DAC would show,
 * attenuated by 255/256 to match the Maggie light path (Fas 0 E4), so the
 * Fas 2 hardware spans and these CPU spans agree. setpalette() bumps
 * a16_palette_version and every table regenerates on next use, which is what
 * makes palette fades work at all on a truecolour frame.
 *
 * Translucency has no palette table in RGB565; both directions become
 * masked-average mixes in colour space, see blend16().
 *
 * Correctness first: these are straight ports of the proven a-c.c/a_68k.s
 * semantics with no unrolling. Fas 2 replaces the hot ones with Maggie.
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "compat.h"
#include "build.h"
#include "baselayer.h"
/* also included further down with the hardware-handoff section; the guard
   makes that a no-op. Needed up here for mag16_fade_mul() in
   a16_build_base(). */
#include "mag16.h"

#ifdef __AMIGA__

#include <SDI_compiler.h>
#include <exec/types.h>
#include <proto/dos.h>

int duke16 = 1;			/* DUKE16=1: the frame is RGB565 (set by amilayer) */
int duke16live = 0;		/* duke16 AND rendering to the real frame (not a tile) */
int a16_palette_version = 1;	/* bumped by setpalette(); invalidates LUTs */

/* engine.c globals the asm contracts read (same set a_68k.s XREFs) */
extern int asm1, asm2, asm4;
extern intptr_t asm3;
extern int vplce[4], vince[4];
extern intptr_t palookupoffse[4], bufplce[4];
/*
 * hd-recovery D4: the sub-texel u side channel engine.c publishes beside
 * bufplc/bufplce -- 0..255 in 1/256 ART texel. hd_ufrace[l] belongs to
 * bufplce[l]; hd_ufrac belongs to the bufplc argument of the single-column
 * kernels below. Both rest at 128, the ART texel centre, which is exactly
 * what these arms sampled before the recovery.
 */
extern int hd_ufrac, hd_ufrace[4];
extern int ylookup[];
extern int krecip(int num);
extern int globalx3, globaly3;

/* TEX8 wall columns for DUKE16: engine.c's 256x256 sheet cache, a_68k.s loop */
extern unsigned char *tex8sheet_get(int picnum);
extern unsigned char *tex8sheet_getB(int picnum);
extern void w16_vline2x(REG(d0,int),REG(d1,int),REG(d2,int),REG(d3,int),
	REG(d4,int),REG(d5,int),REG(a0,void *),REG(a1,void *),REG(a2,void *),
	REG(a3,int),REG(a4,int));
extern void w16_vline2xr(REG(d0,int),REG(d1,int),REG(d2,int),REG(d3,int),
	REG(d4,int),REG(d5,int),REG(d6,int),REG(a0,void *),REG(a1,void *),
	REG(a2,void *),REG(a3,int),REG(a4,int));
static int t16_on = -1;			/* 0 off, 1 TEX+sheets, 2 REX/TEX on raw tiles */
/* How often the missing hardware wrap costs us a pair. Printed at shutdown. */
long t16_pairs_taken = 0, t16_wrap_reject = 0, t16_other_reject = 0;
/*
 * Dry run for the masked family: would a TEX gate accept these columns?
 * wr18: these were DECLARED and PRINTED since the TEX16 work but never
 * incremented anywhere -- every "cols ok 0, wrap 0, other 0, nopic 0" line
 * in every log meant "no measurement", not "no candidates" (section 39).
 * They are now counted for real, behind DUKET16MASKDRY, and the report says
 * so when the instrument did not run.
 */
long t16_mask_taken = 0, t16_mask_wrap = 0, t16_mask_other = 0;
long t16_mask_nopic = 0;
long t16_mask_total = 0;	/* pairs examined */
long t16_mask_opq = 0;		/* of taken: tile has no transparent texel */
int t16_maskdry = -1;		/* DUKET16MASKDRY: 0 off, 1 count */
int t16_maskopq = -1;		/* DUKET16MASKOPQ: route opaque masked pairs */

/*
 * Is this tile free of the transparent index (255)? For such a tile the
 * masked and opaque column loops are BIT-IDENTICAL in output -- the test can
 * never fire -- so a masked column may take the proven opaque REX pair path.
 * Scanned once per picnum and cached; tile content per picnum is static.
 */
static signed char t16_opq[MAXTILES];	/* 0 unknown, 1 opaque, -1 has 255 */

static int t16_tile_opaque(int pic)
{
	const unsigned char *t;
	int n;

	if (pic < 0 || pic >= MAXTILES)
		return 0;
	if (t16_opq[pic])
		return t16_opq[pic] > 0;
	if (waloff[pic] == 0)
		return 0;			/* not loaded yet: do not cache a guess */
	t = (const unsigned char *)waloff[pic];
	n = tilesizx[pic] * tilesizy[pic];
	if (n <= 0)
		return 0;
	while (n-- > 0) {
		if (*t++ == 255) {
			t16_opq[pic] = -1;
			return 0;
		}
	}
	t16_opq[pic] = 1;
	return 1;
}

/*****************************************************************************/
/* RGB565 palette machinery                                                  */
/*****************************************************************************/

static uint16_t base565[256];		/* curpalettefaded -> 565, x255/256 */
static int base565_ver = 0;

static uint16_t *pal16[MAXPALOOKUPS];
static int pal16_ver[MAXPALOOKUPS];
static int pal16_shades[MAXPALOOKUPS];

static void a16_build_base(void)
{
	int i;

	/*
	 * Fade with Maggie's multiplicative model, not the engine's additive
	 * one: build from the fade-FREE palette and scale by the shared
	 * multipliers. Using curpalettefaded here instead would apply the
	 * engine's exact additive blend, which made CPU-drawn surfaces flash
	 * a real red on damage while Maggie surfaces only dimmed -- and with
	 * DUKESLOPEIR off the sloped ceiling was the only 3D surface left on
	 * this path, so it alone turned red. See mag16_fade_mul().
	 */
	unsigned int mr, mg, mb;
	int faded;

	mag16_fade_mul(&mr, &mg, &mb);
	faded = (mr != 255 || mg != 255 || mb != 255);

	for (i = 0; i < 256; i++) {
		int r, g, b;

		if (!faded) {
			/*
			 * No fade in force -- the overwhelmingly common case.
			 * Read curpalettefaded exactly as before the fix: with
			 * palfadedelta == 0 it already equals curpalettenofade,
			 * so this is byte-identical output, and it keeps us
			 * independent of curpalettenofade having been populated
			 * yet during early startup.
			 */
			r = curpalettefaded[i].r;
			g = curpalettefaded[i].g;
			b = curpalettefaded[i].b;
		} else {
			r = (curpalettenofade[i].r * (int)mr) >> 8;
			g = (curpalettenofade[i].g * (int)mg) >> 8;
			b = (curpalettenofade[i].b * (int)mb) >> 8;
		}

		r = (r * 255) >> 8;
		g = (g * 255) >> 8;
		b = (b * 255) >> 8;
		base565[i] = (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
	}
	base565_ver = a16_palette_version;
}

uint16_t a16_color(int idx)
{
	if (base565_ver != a16_palette_version)
		a16_build_base();
	return base565[idx & 255];
}

/* The 565 twin of palookup[palnum], numpalookups*256 entries. */
static uint16_t *a16_pal16(int palnum)
{
	uint16_t *t = pal16[palnum];
	int n = numpalookups * 256, i;

	if (base565_ver != a16_palette_version)
		a16_build_base();
	if (t && pal16_ver[palnum] == a16_palette_version
	      && pal16_shades[palnum] == numpalookups)
		return t;
	if (t && pal16_shades[palnum] != numpalookups) {
		Bfree(t);
		t = NULL;
	}
	if (!t) {
		t = (uint16_t *)Bmalloc(n * 2);
		if (!t) return NULL;
		pal16[palnum] = t;
		pal16_shades[palnum] = numpalookups;
	}
	for (i = 0; i < n; i++)
		t[i] = base565[palookup[palnum][i]];
	pal16_ver[palnum] = a16_palette_version;
	return t;
}

/*
 * Map an 8-bit shade-table pointer (palookup[pal] + shade*256) to its 565
 * twin at the same entry offset. The last hit is cached; a miss scans the
 * palookup bases.
 */
static uint16_t *a16_map(const void *tab8)
{
	static int lastpal = 0;
	const unsigned char *p = (const unsigned char *)tab8;
	int i;
	ptrdiff_t off;

	i = lastpal;
	if (palookup[i]) {
		off = p - palookup[i];
		if (off >= 0 && off < numpalookups * 256) {
			uint16_t *t = a16_pal16(i);
			return t ? t + off : NULL;
		}
	}
	for (i = 0; i < MAXPALOOKUPS; i++) {
		if (!palookup[i]) continue;
		off = p - palookup[i];
		if (off >= 0 && off < numpalookups * 256) {
			uint16_t *t;
			lastpal = i;
			t = a16_pal16(i);
			return t ? t + off : NULL;
		}
	}
	return NULL;			/* unknown table: caller draws nothing */
}

/* Frame pointer decode: engine hands frameplace + pixel index. */
static inline uint16_t *P16(void *p)
{
	return (uint16_t *)frameplace + ((intptr_t)p - frameplace);
}

/*****************************************************************************/
/* Maggie dispatch (Fas 2, mag16.c)                                          */
/*                                                                           */
/* Solid-phase spans (walls, flats, sky) hand off to the hardware when the   */
/* tile can be sheeted and the palette is the base one; everything else      */
/* falls through to the CPU loops below. CPU writes that can overlap Maggie  */
/* output (the masked/translucent/sprite family, which runs interleaved in   */
/* drawmasks) call mag16_barrier() first; solid-phase CPU fallbacks never    */
/* overlap hardware spans (Build's spans are exclusive) and skip it.         */
/*****************************************************************************/

#include "mag16.h"
/* hd-full D8: every HD addressing derivation lives in hdart.h -- no sampler
   below spells one itself. Four of PR 1's six review findings were a call
   site that hand-wrote a shift (tasks/lessons.md 2026-08-22). */
#include "hdart.h"

extern intptr_t waloff[];
extern short tilesizx[], tilesizy[];

/* cyc/px accounting shared by both slope arms; see sr16_arm_report() below,
   which is where the reasoning for it is written down. Defined up here
   because w16_slopevlin (the classic arm) is earlier in the file than the
   slope16 block that owns the reporting. */
/* Slot 0 is the classic column kernel, slot 1 the row kernel at whatever
   strip width is configured, slots 2+ the rotated widths of the strip-width
   experiment (see sr16_arm_setslot). */
#define SR16_ARMS 10
unsigned int sr16_armcyc[SR16_ARMS], sr16_armpx[SR16_ARMS];
unsigned int sr16_armcalls[SR16_ARMS];
short sr16_armw[SR16_ARMS];
int sr16_armslot = 1;
int sr16_armcyc_on;			/* DUKESLOPECYC=1: arm the cyc/px brackets */

void sr16_arm_setslot(int w)
{
	int i;

	for (i = 2; i < SR16_ARMS; i++) {
		if (sr16_armw[i] == (short)w || !sr16_armw[i]) {
			sr16_armw[i] = (short)w;
			sr16_armslot = i;
			return;
		}
	}
	sr16_armslot = 1;			/* out of slots: fold into the plain row arm */
}

static inline unsigned int sr16_ccc2(void)
{
	register unsigned int _r __asm__("d0");
	__asm__ __volatile__(".word 0x4e7a,0x0809" : "=d"(_r) : : "memory");
	return _r;
}

/*
 * Recently-resolved picnums. FOUR entries, not one (Opus review round 6, P2):
 * the miss path is a linear scan over all MAXTILES, and a single-entry cache
 * thrashes as soon as two picnums alternate -- which adjacent masked-sprite
 * columns and the four lanes of a 4-wide group routinely do. That was
 * tolerable while only the Maggie divert called this; the HD arms call it for
 * every masked and translucent column too, including columns whose tile has
 * no HD art at all, so a thrashing cache would be paid per column.
 *
 * Cannot change any ANSWER: waloff[] ranges are disjoint allocations, so a
 * pointer belongs to at most one tile and a cache hit is the same picnum the
 * scan would find.
 */
#define M16_PICCACHE 4
static int m16_piccache[M16_PICCACHE];
static int m16_piccachenext = 0;

/* picnum whose tile data contains ptr (walls: base + column*tsizy). */
static int m16_findpic(const void *ptr)
{
	intptr_t a = (intptr_t)ptr;
	int i, k;

	/* MOST-RECENT FIRST. Scanning slot 0 upwards would put the entry just
	   filled at a varying index, so the overwhelmingly common case -- every
	   column of one wall, one picnum -- would pay up to four range tests
	   where the single-entry cache paid one. Walking back from
	   m16_piccachenext keeps that case a first-iteration hit and still
	   catches an alternating pair on the second. */
	for (k = 1; k <= M16_PICCACHE; k++) {
		i = m16_piccache[(m16_piccachenext - k) & (M16_PICCACHE - 1)];
		if (waloff[i] && a >= waloff[i]
		 && a < waloff[i] + (intptr_t)tilesizx[i]*tilesizy[i])
			return i;
	}
	for (i = 0; i < MAXTILES; i++) {
		if (!waloff[i]) continue;
		if (a >= waloff[i] && a < waloff[i] + (intptr_t)tilesizx[i]*tilesizy[i]) {
			m16_piccache[m16_piccachenext] = i;
			m16_piccachenext = (m16_piccachenext + 1) & (M16_PICCACHE - 1);
			return i;
		}
	}
	return -1;
}

/*****************************************************************************/
/* CPU-side HD art (plan hd-full D8)                                         */
/*                                                                           */
/* Every arm below is gated per tile on hd_tileoff[picnum]. With no          */
/* duke3d.hdt loaded, hd_tiles_resident is 0 and each sampler pays exactly   */
/* one predictable load and branch PER SPAN and nothing per pixel, which is  */
/* decision D12's byte-identity claim in code form: no HD arm can be entered */
/* and no 1x expression changed.                                             */
/*                                                                           */
/* The arms sample what PR 1's Maggie arms already sample for the same       */
/* surface -- proved in tools/hdart_host.c against spanir_math.h, not        */
/* asserted here -- so a wall drawn partly by hardware and partly by a CPU   */
/* fallback stays one consistent picture.                                    */
/*****************************************************************************/

/*
 * The 2x art for `pic`, or NULL. hw2/hh2 come from the loader's validated
 * dimensions, never from tilesizx[]*2: a tile whose LIVE ART dimensions have
 * moved since the sidecar was loaded declines here, because Build's
 * coordinates would then be built for a different tile than the payload
 * holds.
 */
static const unsigned char *hd_get(int pic, int *hw2, int *hh2)
{
	const unsigned char *p;

	if ((unsigned)pic >= (unsigned)MAXTILES) return NULL;
	p = (const unsigned char *)hd_tileoff[pic];
	if (!p) return NULL;
	if (hd_w2[pic] != (unsigned short)hdt_dim2(tilesizx[pic])
	 || hd_h2[pic] != (unsigned short)hdt_dim2(tilesizy[pic]))
		return NULL;
	/*
	 * hd_row_vline()'s single-period repeat is exact only for an extent of
	 * two or more: Build floors picsiz's log at 1, so a one-texel tile is
	 * addressed with a log of 2 and its 2x index reaches FOUR periods
	 * (Opus review of the Codex fixes, P2). Declining such a tile makes
	 * that an enforced precondition rather than a caveat -- and a tile one
	 * texel wide or tall has no 2x detail to serve anyway.
	 */
	if (tilesizx[pic] < 2 || tilesizy[pic] < 2)
		return NULL;
	*hw2 = (int)hd_w2[pic];
	*hh2 = (int)hd_h2[pic];
	return p;
}

/*
 * The 2x art for a `bufplc` that points INTO a tile at a column boundary --
 * the whole vline family, where Build hands the sampler a column POINTER.
 * Also returns the ART column that pointer names, by the same
 * (bufplc - waloff) / tilesizy division m16_try_wall_x already uses (a
 * DIVIDE, not a shift: a sky tile's height is 300).
 */
static const unsigned char *hd_get_col(const void *bufplc, int *hw2, int *hh2,
	int *col)
{
	int pic = m16_findpic(bufplc);
	const unsigned char *hd;
	int th;

	if (pic < 0) return NULL;
	hd = hd_get(pic, hw2, hh2);
	if (!hd) return NULL;
	th = tilesizy[pic];
	if (th <= 0) return NULL;
	*col = (int)(((intptr_t)bufplc - waloff[pic]) / th);
	return hd;
}

/*
 * The 2x art for a sampler whose tile base is a plain waloff pointer AND
 * whose addressing uses Build's picsiz logs as the stride -- flats, floor
 * sprites, slopes. The log test is the load-bearing part: those loops index
 * with `<< logy`, which is the tile's real height only for a power-of-two
 * tile. A floor sprite of non-pow2 width arrives here with logx already
 * incremented and its coordinates rescaled (engine.c ~5100), so the strides
 * would disagree with the payload's; it declines and stays 1x.
 */
static const unsigned char *hd_get_logs_pic(int pic, int logx, int logy,
	int *hw2, int *hh2)
{
	if ((unsigned)pic >= (unsigned)MAXTILES) return NULL;
	if ((1 << logx) != tilesizx[pic] || (1 << logy) != tilesizy[pic])
		return NULL;
	return hd_get(pic, hw2, hh2);
}

static const unsigned char *hd_get_logs(const void *base, int logx, int logy,
	int *hw2, int *hh2)
{
	return hd_get_logs_pic(m16_findpic(base), logx, logy, hw2, hh2);
}

/*
 * D9: engine.c's grouscan asks this before routing a slope away from the
 * TEX8 arm. It is the SAME predicate w16_slopevlin's arm applies, not a
 * second spelling of it -- routing on a weaker test would send a slope off
 * the fast road to an arm that then declines: slower AND still 1x, with
 * hd_slope_calls staying 0 so the log could not say it happened (Opus review
 * round 1, P2).
 */
int hd_logs_usable(int picnum, int logx, int logy)
{
	int hw2, hh2;
	return hd_get_logs_pic(picnum, logx, logy, &hw2, &hh2) != NULL;
}

/* One wall column via Maggie; 0 = not eligible, draw on the CPU. */
static int m16_try_wall_x(int vinc, void *paloffs, int cnt, unsigned int vplc,
	void *bufplc, void *p, int shift, int masked, int ufrac)
{
	intptr_t idx;
	int pal, shade, pic, col, vsh;
	mag16sheet *sh;

	if (!mag16_on || cnt < 0)
		return 0;
	if (!(mag16_types & (masked ? 4 : 1)))
		return 0;
	idx = (intptr_t)p - frameplace;
	if (idx < 0 || idx >= (intptr_t)xdim * ydim)
		return 0;
	pal = mag16_decode_pal(paloffs, &shade);
	if (pal != 0)
		return 0;
	pic = m16_findpic(bufplc);
	if (pic < 0)
		return 0;
	sh = mag16_sheet(pic, masked);
	if (!sh)
		return 0;
	vsh = shift - 16;
	if (vsh < 0)
		return 0;
	/* Divide, not shift: sky sheets have a non-pow2 tile height (128x300). */
	col = (int)(((intptr_t)bufplc - waloff[pic]) / sh->th);
	mag16_wallspan((unsigned char *)frameplace + idx * 2, sh, col, ufrac,
		vplc >> vsh, vinc >> vsh, cnt + 1, shade);
	return 1;
}

static int m16_try_wall(int vinc, void *paloffs, int cnt, unsigned int vplc,
	void *bufplc, void *p, int shift, int ufrac)
{
	return m16_try_wall_x(vinc, paloffs, cnt, vplc, bufplc, p, shift, 0, ufrac);
}

/*
 * Translucency. Build's tables are two blend directions of roughly 1/3:2/3.
 * transmode 0 (settransnormal, trans[(dst<<8)+src]) keeps more of the NEW
 * colour; reverse keeps more of the old. Approximated as 3/4:1/4 mixes via
 * two masked averages -- visually close, cheap, and symmetric.
 */
static int a16_transmode = 0;	/* 0 = normal, 1 = reverse */

#define AVG565(a, b) ((uint16_t)((((a) & 0xF7DEu) >> 1) + (((b) & 0xF7DEu) >> 1)))

static inline uint16_t blend16(uint16_t dst, uint16_t src)
{
	uint16_t h = AVG565(dst, src);
	if (a16_transmode)
		return AVG565(h, dst);		/* 3/4 dst + 1/4 src */
	return AVG565(h, src);			/* 1/4 dst + 3/4 src */
}

/*****************************************************************************/
/* State mirrored from the intercepted setup calls                           */
/*****************************************************************************/

static int g_bpl;				/* setvlinebpl, PIXELS (engine passes xdim) */

static int h_logx, h_logy;		/* sethlinesizes */
static const unsigned char *h_buf;
static uint16_t *h_pal;			/* setpalookupaddress, mapped */

static int v_shift;				/* setupvlineasm */
static int mv_shift;			/* setupmvlineasm */
static int tv_shift;			/* setuptvlineasm */

static int sl_logx, sl_logy;	/* setupslopevlin */
static const unsigned char *sl_buf;
static int sl_pinc;				/* PIXELS, negative */

static uint32_t rh_uincf, rh_vincf;		/* setup(q)rhlineasm4 */
static int rh_istep, rh_ysiz;
static uint16_t *rh_pal;
static uint32_t rmh_uincf, rmh_vincf;	/* setuprmhlineasm4 */
static int rmh_istep, rmh_ysiz;
static uint16_t *rmh_pal;

static uint32_t ts_vincf, ts_uincf;		/* tsetupspritevline */
static int ts_istep, ts_istep_y;
static uint16_t *ts_pal;

static int mh_logx, mh_logy;	/* msethlineshift */
static int th_logx, th_logy;	/* tsethlineshift */

/*****************************************************************************/
/* Setups                                                                    */
/*****************************************************************************/

void w16_setvlinebpl(REG(d0, int bpl)) { g_bpl = bpl; }
void w16_fixtransluscence(REG(d0, void *tab)) { (void)tab; }
void w16_settransnormal(void) { a16_transmode = 0; }
void w16_settransreverse(void) { a16_transmode = 1; }

extern unsigned char *globalpalwritten;
static int h_palnum = -1;

void w16_sethlinesizes(REG(d0, int logx), REG(d1, int logy), REG(d2, void *bufplc))
{
	int shade;
	h_logx = logx; h_logy = logy; h_buf = (const unsigned char *)bufplc;
	/*
	 * The palette truth. ceilscan/florscan only call setpalookupaddress()
	 * when the sector palette CHANGES, and globalpalwritten starts equal to
	 * palookup[0] -- so on a map whose first flats are pal 0 the call never
	 * comes and h_pal would stay NULL: floors silently never drawn, showing
	 * as stale leftovers. This cost half a day of boot-state chasing.
	 * sethlinesizes runs on every scan, so refresh from the engine's own
	 * current pointer here.
	 */
	h_pal = a16_map(globalpalwritten);
	h_palnum = mag16_decode_pal(globalpalwritten, &shade);
}

void w16_setpalookupaddress(REG(d0, void *paladdr))
{
	int shade;
	h_pal = a16_map(paladdr);
	h_palnum = mag16_decode_pal(paladdr, &shade);
}

void w16_setupvlineasm(REG(d0, int neglogy)) { v_shift = neglogy & 31; }
void w16_setupmvlineasm(REG(d0, int neglogy)) { mv_shift = neglogy & 31; }
void w16_setuptvlineasm(REG(d0, int neglogy)) { tv_shift = neglogy & 31; }

void w16_setupslopevlin(REG(d0, int logylogx), REG(d1, void *bufplc), REG(d2, int pinc))
{
	sl_logx = logylogx & 255;
	sl_logy = (logylogx >> 8) & 255;
	sl_buf = (const unsigned char *)bufplc;
	sl_pinc = pinc;
}

void w16_setuprhlineasm4(REG(d0, int i1), REG(d1, int i2), REG(d2, int i3),
	REG(d3, void *i4), REG(d4, int i5), REG(d5, int i6))
{
	(void)i6;
	rh_uincf = (uint32_t)i1;
	rh_vincf = (uint32_t)i2;
	rh_istep = i3;
	rh_pal = a16_map(i4);
	rh_ysiz = i5;
}

void w16_setuprmhlineasm4(REG(d0, int i1), REG(d1, int i2), REG(d2, int i3),
	REG(d3, void *i4), REG(d4, int i5), REG(d5, int i6))
{
	(void)i6;
	rmh_uincf = (uint32_t)i1;
	rmh_vincf = (uint32_t)i2;
	rmh_istep = i3;
	rmh_pal = a16_map(i4);
	rmh_ysiz = i5;
}

void w16_tsetupspritevline(REG(d0, void *paloffs), REG(d1, int i2), REG(d2, int i3),
	REG(d3, int i4), REG(d4, int i5), REG(d5, int i6))
{
	(void)i6;
	ts_pal = a16_map(paloffs);
	ts_vincf = ((uint32_t)i5) << 16;			/* eax1 = yv<<16 */
	ts_istep = (i5 >> 16) + i2;					/* eax2 = (yv>>16)+(xv>>16)*ysiz */
	ts_istep_y = ts_istep + i4;					/* eax3 = eax2 + ysiz */
	ts_uincf = (uint32_t)i3;					/* ecx  = xv<<16 */
}

void w16_msethlineshift(REG(d0, int logx), REG(d1, int logy)) { mh_logx = logx; mh_logy = logy; }
void w16_tsethlineshift(REG(d0, int logx), REG(d1, int logy)) { th_logx = logx; th_logy = logy; }

/*****************************************************************************/
/* Ceiling/floor spans                                                       */
/*****************************************************************************/

/* hlineasm4: cnt+1 pixels leftward from p; palette = h_pal + paloffs. */
void w16_hlineasm4(REG(d0, int cnt), REG(d1, int skiploadincs), REG(d2, int paloffs),
	REG(a0, unsigned int by), REG(a1, unsigned int bx), REG(a2, void *p))
{
	static int gbxinc, gbyinc;
	uint16_t *pp = P16(p);
	const uint16_t *pal;

	if (!h_pal) return;
	pal = h_pal + paloffs;
	if (!skiploadincs) { gbxinc = asm1; gbyinc = asm2; }

	/*
	 * S2 (plan D5/D12): when DUKEFLATIR is on (any mode, including
	 * DUKEIRCHECK), the span IR owns flats -- hline() either already
	 * returned before calling hlineasm4 at all, or (check mode) wants
	 * this CPU fallback specifically, as the classic reference the
	 * judge compares against. Single owner per surface: the old divert
	 * below must not also draw these pixels.
	 */
	if (!mag16_ir_flats_on) {
		/* Maggie draws left to right; the leftmost pixel is p - cnt. */
		if (mag16_on && (mag16_types & 2) && h_palnum == 0 && cnt >= 0) {
			intptr_t idx = ((intptr_t)p - frameplace) - cnt;
			if (idx >= 0 && idx + cnt < (intptr_t)xdim * ydim) {
				int pic = m16_findpic(h_buf);
				mag16sheet *sh = (pic >= 0) ? mag16_sheet(pic, 0) : NULL;
				if (sh && sh->logw == h_logx && sh->logh == h_logy) {
					mag16_flatspan((unsigned char *)frameplace + idx * 2, sh,
						bx - (unsigned int)cnt * gbxinc,
						by - (unsigned int)cnt * gbyinc,
						gbxinc, gbyinc, cnt + 1, paloffs >> 8);
					return;
				}
			}
		}
	}

	{
		const unsigned char *buf = h_buf;
		const uint16_t *q = pal;
		int xsh = 32 - h_logx, ysh = 32 - h_logy, ysz = h_logy;
		int dx = gbxinc, dy = gbyinc;

		/* D8: HD flats. bx/by are the SAME 0.32 coordinates the 1x loop
		   below truncates; the HD arm just keeps one more bit of each. */
		if (hd_tiles_resident) {
			int hw2, hh2;
			const unsigned char *hd = hd_get_logs(buf, h_logx, h_logy,
				&hw2, &hh2);
			if (hd) {
				hd_flat_spans++;
				for (; cnt >= 0; cnt--) {
					*pp-- = q[hd_texel(hd,
						hd_idx2(bx >> xsh, bx, xsh),
						hd_idx2(by >> ysh, by, ysh), hw2, hh2)];
					bx -= dx;
					by -= dy;
				}
				return;
			}
		}

		for (; cnt >= 0; cnt--) {
			*pp-- = q[buf[((bx >> xsh) << ysz) + (by >> ysh)]];
			bx -= dx;
			by -= dy;
		}
	}
}

/*****************************************************************************/
/* Wall columns                                                              */
/*****************************************************************************/

int w16_vlineasm1(REG(d0, int vinc), REG(a0, void *paloffs), REG(d1, int cnt),
	REG(d2, unsigned int vplc), REG(a1, void *bufplc), REG(a2, void *p))
{
	uint16_t *pp = P16(p);
	const unsigned char *buf = (const unsigned char *)bufplc;
	const uint16_t *pal;
	const int ufrac = hd_ufrac;		/* hd-recovery D4, read once */

	/*
	 * Fas C PR3 (plan D3): this opaque kernel (and w16_prevlineasm1, which
	 * wraps it) has no barrier-first discipline of its own -- m16_try_wall
	 * below pokes Maggie hardware immediately on accept, and the CPU
	 * fallback loop after a decline writes frameplace directly, neither
	 * preceded by a drain (F7). patchstatusbar (src/game.c) reaches this
	 * kernel from the SAME 2D/HUD phase as dorotatesprite's new masked-
	 * vertical IR emission, interleaved with it -- so a 2D IR run can be
	 * sitting unflushed in the pool right here. mag16_ir_2d_flush() closes
	 * that ordering gap; it is a no-op (single predicated branch) whenever
	 * nothing 2D is pending, which is always true during the world phase
	 * (2D emission is the only thing that ever sets the flag).
	 */
	mag16_ir_2d_flush();
	if (m16_try_wall(vinc, paloffs, cnt, vplc, bufplc, p, v_shift, ufrac))
		return (int)(vplc + vinc * (cnt + 1));
	pal = a16_map(paloffs);
	if (!pal) return (int)(vplc + vinc * (cnt + 1));

	/*
	 * D8: HD solid wall column. The sub-ROW comes from vplc, the same
	 * pre-truncation value the 1x loop below shifts by v_shift. The
	 * sub-COLUMN comes from the offset prepwall() used to discard, which
	 * engine.c now publishes alongside this column pointer (hd-recovery
	 * D2/D4) -- the same (column, offset) pair mag16_wallspan's Maggie arm
	 * is handed for the same column, so hardware and fallback still sample
	 * one consistent set of sub-columns.
	 */
	if (hd_tiles_resident && v_shift >= 1) {
		int hw2, hh2, col;
		const unsigned char *hd = hd_get_col(bufplc, &hw2, &hh2, &col);
		if (hd) {
			unsigned int hu = hd_col_sub((unsigned int)col, ufrac);
			hd_vline_cols++;
			for (; cnt >= 0; cnt--) {
				*pp = pal[hd_texel(hd, hu,
					hd_row_vline(vplc, v_shift, hh2), hw2, hh2)];
				pp += g_bpl;
				vplc += vinc;
			}
			return (int)vplc;
		}
	}

	for (; cnt >= 0; cnt--) {
		*pp = pal[buf[vplc >> v_shift]];
		pp += g_bpl;
		vplc += vinc;
	}
	return (int)vplc;
}

int w16_prevlineasm1(REG(d0, int vinc), REG(a0, void *paloffs), REG(d1, int cnt),
	REG(d2, unsigned int vplc), REG(a1, void *bufplc), REG(a2, void *p))
{
	return w16_vlineasm1(vinc, paloffs, cnt, vplc, bufplc, p);
}

int w16_mvlineasm1(REG(d0, int vinc), REG(a0, void *paloffs), REG(d1, int cnt),
	REG(d2, unsigned int vplc), REG(a1, void *bufplc), REG(a2, void *p))
{
	const int ufrac = hd_ufrac;		/* hd-recovery D4, read once */
	if (m16_try_wall_x(vinc, paloffs, cnt, vplc, bufplc, p, mv_shift, 1, ufrac))
		return (int)(vplc + vinc * (cnt + 1));
	mag16_barrier();
	uint16_t *pp = P16(p);
	const unsigned char *buf = (const unsigned char *)bufplc;
	const uint16_t *pal = a16_map(paloffs);
	unsigned char ch;

	if (!pal) return (int)(vplc + vinc * (cnt + 1));

	/* D8: HD masked column -- same derivation as w16_vlineasm1, and the
	   transparent index is still 255 because the sidecar is stored in the
	   same index domain the ART is. */
	if (hd_tiles_resident && mv_shift >= 1) {
		int hw2, hh2, col;
		const unsigned char *hd = hd_get_col(bufplc, &hw2, &hh2, &col);
		if (hd) {
			unsigned int hu = hd_col_sub((unsigned int)col, ufrac);
			hd_vline_cols++;
			for (; cnt >= 0; cnt--) {
				ch = hd_texel(hd, hu,
					hd_row_vline(vplc, mv_shift, hh2), hw2, hh2);
				if (ch != 255) *pp = pal[ch];
				pp += g_bpl;
				vplc += vinc;
			}
			return (int)vplc;
		}
	}

	for (; cnt >= 0; cnt--) {
		ch = buf[vplc >> mv_shift];
		if (ch != 255) *pp = pal[ch];
		pp += g_bpl;
		vplc += vinc;
	}
	return (int)vplc;
}

int w16_tvlineasm1(REG(d0, int vinc), REG(a0, void *paloffs), REG(d1, int cnt),
	REG(d2, unsigned int vplc), REG(a1, void *bufplc), REG(a2, void *p))
{
	const int ufrac = hd_ufrac;		/* hd-recovery D4, read once */
	mag16_barrier();
	uint16_t *pp = P16(p);
	const unsigned char *buf = (const unsigned char *)bufplc;
	const uint16_t *pal = a16_map(paloffs);
	unsigned char ch;

	if (!pal) return (int)(vplc + vinc * (cnt + 1));

	/* D8: HD translucent column -- the class Maggie never draws at all
	   (F4: no translucent bit in m16_try_wall_x), so this arm is the only
	   way a translucent wall or sprite ever shows 2x art. */
	if (hd_tiles_resident && tv_shift >= 1) {
		int hw2, hh2, col;
		const unsigned char *hd = hd_get_col(bufplc, &hw2, &hh2, &col);
		if (hd) {
			unsigned int hu = hd_col_sub((unsigned int)col, ufrac);
			hd_vline_cols++;
			for (; cnt >= 0; cnt--) {
				ch = hd_texel(hd, hu,
					hd_row_vline(vplc, tv_shift, hh2), hw2, hh2);
				if (ch != 255) *pp = blend16(*pp, pal[ch]);
				pp += g_bpl;
				vplc += vinc;
			}
			return (int)vplc;
		}
	}

	for (; cnt >= 0; cnt--) {
		ch = buf[vplc >> tv_shift];
		if (ch != 255) *pp = blend16(*pp, pal[ch]);
		pp += g_bpl;
		vplc += vinc;
	}
	return (int)vplc;
}

/*
 * D8: one HD column of the 4-wide vline family. Returns 0 when the lane has
 * no HD art -- the caller then leaves it to the existing loops untouched --
 * and 1 when it drew the whole column and advanced vplce[l]. Same derivation
 * as w16_vlineasm1's arm; the masked and opaque loops are separate so the
 * 255 test is not a per-pixel branch on a runtime flag.
 */
static int hd_vline4_lane(uint16_t *pp, int l, int cnt, int vshift,
	const uint16_t *pal, int masked)
{
	int hw2, hh2, col, y;
	const unsigned char *hd;
	unsigned int hu, v, vi;

	if (!pal || vshift < 1) return 0;
	hd = hd_get_col((const void *)bufplce[l], &hw2, &hh2, &col);
	if (!hd) return 0;

	hd_vline_cols++;
	hu = hd_col_sub((unsigned int)col, hd_ufrace[l]);
	v = (unsigned int)vplce[l];
	vi = (unsigned int)vince[l];
	pp += l;
	if (masked) {
		for (y = 0; y < cnt; y++) {
			unsigned char ch = hd_texel(hd, hu,
				hd_row_vline(v, vshift, hh2), hw2, hh2);
			if (ch != 255) *pp = pal[ch];
			pp += g_bpl;
			v += vi;
		}
	} else {
		for (y = 0; y < cnt; y++) {
			*pp = pal[hd_texel(hd, hu,
				hd_row_vline(v, vshift, hh2), hw2, hh2)];
			pp += g_bpl;
			v += vi;
		}
	}
	vplce[l] = (int)v;
	return 1;
}

/* The 4-wide entries: cnt ROWS x 4 adjacent columns; vplce[] written back. */
void w16_vlineasm4(REG(d0, int cnt), REG(d1, void *p))
{
	uint16_t *pp = P16(p);
	const uint16_t *pal[4];
	int done[4];
	int l, y;

	/* Fas C PR3 (plan D3): same ordering gap as w16_vlineasm1 above, closed
	   the same way -- before the FIRST m16_try_wall call of the 4 lanes. */
	mag16_ir_2d_flush();
	for (l = 0; l < 4; l++) {
		done[l] = m16_try_wall(vince[l], (void *)palookupoffse[l], cnt - 1,
			(unsigned int)vplce[l], (void *)bufplce[l],
			(unsigned char *)p + l, v_shift, hd_ufrace[l]);
		if (done[l])
			vplce[l] += vince[l] * cnt;
		pal[l] = done[l] ? NULL : a16_map((void *)palookupoffse[l]);
	}
	/*
	 * D8: HD lanes first. A lane that draws marks done[l], which takes it
	 * out of the TEX8 pair gate, the hoisted fast path and the interleaved
	 * slow path alike -- exactly the way a Maggie-accepted lane already
	 * leaves those loops. With no sidecar loaded this is one load and one
	 * branch for the whole call.
	 */
	if (hd_tiles_resident && cnt > 0) {
		/*
		 * `mixed` charges HD only for cost HD CAUSED, so the test has to
		 * be the ACCELERATED PATHS' own entry condition, not a weaker
		 * one: both the TEX8/REX pair gate below and the hoisted 4-wide
		 * loop after it require all four lanes undone AND all four
		 * palettes live. A call that fails either test had already lost
		 * both paths before HD was consulted (Opus review rounds 2 and 3,
		 * P2).
		 */
		int wasclean = !(done[0] | done[1] | done[2] | done[3])
			&& pal[0] && pal[1] && pal[2] && pal[3];
		int hdlanes = 0;
		for (l = 0; l < 4; l++) {
			if (done[l]) continue;
			if (hd_vline4_lane(pp, l, cnt, v_shift, pal[l], 0)) {
				done[l] = 1;
				pal[l] = NULL;
				hdlanes++;
			}
		}
		if (done[0] && done[1] && done[2] && done[3])
			return;
		if (wasclean && hdlanes) hd_vline_mixed++;
	}
	/*
	 * Fast path: all four columns on the CPU with a live palette, which is
	 * the overwhelmingly common case. The engine keeps this state in global
	 * arrays; reading it per pixel costs four dependent loads per column on
	 * top of the texture fetch, and the done[] test re-branches every pixel.
	 * Hoisting it lets the whole inner loop sit in registers.
	 */
	/*
	 * TEX8 pairs: one AMMX sample per pixel instead of two dependent loads.
	 * Needs v_shift >= 16 (v converts to the 8.16 the instruction wants), a
	 * sheetable tile no taller than the 256-row sheet, and a shared palette
	 * across the pair -- adjacent wall columns almost always share a shade.
	 * Columns that do not qualify fall through to the C loops below.
	 */
	if (t16_on < 0) {
		char ev[8];
		t16_on = 2;	/* REX on raw tiles; the old sheet path (1) is broken
				   on core 12398 -- default is the production config */
		if (GetVar((STRPTR)"DUKET16", ev, sizeof(ev), 0) > 0)
			t16_on = atoi(ev);	/* 0 off, 1 TEX+sheets, 2 REX on raw tiles */
	}

	if (t16_on && v_shift >= 16 && cnt > 0
	 && !(done[0] | done[1] | done[2] | done[3])
	 && pal[0] && pal[1] && pal[2] && pal[3]) {
		int vsh = v_shift - 16;
		int lp, hit = 0;

		/*
		 * PAIRS ONLY, and the sheet lookups stay lazy. A lone column through
		 * w16_vline1x measured SLOWER than leaving it to the interleaved C
		 * loop below (43.43 vs 46.48 fps): one TEX chain is latency-bound --
		 * tex, palette load and store are all dependent. Looking up all four
		 * columns up front cost another fps (45.51), so the shade test comes
		 * first and a pair costs at most two lookups.
		 */
		for (lp = 0; lp < 4; lp += 2) {
			unsigned char *sheet;
			int pic0, pic1, tw, th;

			/* Shade first, then ONE picnum comparison, then ONE sheet
			   lookup: probing the hash per column instead of per pair cost
			   ~0.9 fps (45.55 vs 46.5). */
			unsigned int va, vb, dva, dvb;

			if (pal[lp] != pal[lp+1]) continue;
			pic0 = m16_findpic((const void *)bufplce[lp]);
			pic1 = m16_findpic((const void *)bufplce[lp+1]);
			if (pic0 < 0 || pic0 != pic1) continue;
			tw = tilesizx[pic0]; th = tilesizy[pic0];
			if (th <= 0) continue;
			/*
			 * Power-of-two width and the 512 height cap are SHEET
			 * requirements -- the old TEX had a hardwired 256 stride, so the
			 * tile had to be replicated into a square pow2 sheet. The new
			 * TEX takes the real height in dm, so any tile size works.
			 */
			if (t16_on != 2 && (th > 512 || (tw & (tw-1)))) continue;
			(void)tw;
			/*
			 * DUKET16=2: REX samples the original tile, no sheet at all.
			 * REX does not wrap the way TEX's hardwired &$FF did, so only
			 * take the pair when v stays inside the tile for the whole run.
			 */
			if (t16_on == 2) {
				unsigned int va2 = ((unsigned int)vplce[lp])   >> vsh;
				unsigned int vb2 = ((unsigned int)vplce[lp+1]) >> vsh;
				int dva2 = (int)(((unsigned int)vince[lp])   >> vsh);
				int dvb2 = (int)(((unsigned int)vince[lp+1]) >> vsh);
				unsigned int ea2, eb2;

				if (dva2 <= 0 || dvb2 <= 0) { t16_other_reject++; continue; }
				ea2 = va2 + (unsigned int)(cnt - 1) * (unsigned int)dva2;
				eb2 = vb2 + (unsigned int)(cnt - 1) * (unsigned int)dvb2;
				if ((ea2 >> 16) >= (unsigned int)th
				 || (eb2 >> 16) >= (unsigned int)th) {
					t16_wrap_reject++;	/* v leaves the tile: no hw wrap */
					continue;
				}
				t16_pairs_taken++;

				w16_vline2xr(cnt, g_bpl * 2, (int)va2, (int)vb2, dva2, dvb2, th,
					(void *)waloff[pic0], (void *)(pp + lp), (void *)pal[lp],
					(int)((((intptr_t)bufplce[lp]   - waloff[pic0]) / th) << 16),
					(int)((((intptr_t)bufplce[lp+1] - waloff[pic0]) / th) << 16));
				vplce[lp]   += vince[lp]   * cnt;
				vplce[lp+1] += vince[lp+1] * cnt;
				done[lp] = done[lp+1] = 1;
				hit = 1;
				continue;
			}

			sheet = tex8sheet_get(pic0);
			if (!sheet) continue;

			va  = ((unsigned int)vplce[lp])   >> vsh;
			vb  = ((unsigned int)vplce[lp+1]) >> vsh;
			dva = ((unsigned int)vince[lp])   >> vsh;
			dvb = ((unsigned int)vince[lp+1]) >> vsh;

			if (th > 256) {
				/*
				 * Tall tile (the 128x300 sky): sheet covers v 0..255 and
				 * sheetB 256..511, exactly as engine.c's 8-bit path. Bit 24
				 * of the 8.16 v selects the half. Take the pair only when
				 * both columns stay inside the same half for their whole
				 * run; a crossing column falls through to the C loop.
				 */
				unsigned char *sheetB = tex8sheet_getB(pic0);
				unsigned int ea, eb, all;

				if (!sheetB) continue;
				if ((int)dva <= 0 || (int)dvb <= 0) continue;
				ea = va + (unsigned int)(cnt - 1) * dva;
				eb = vb + (unsigned int)(cnt - 1) * dvb;
				all = va | ea | vb | eb;
				if (((va ^ ea) | (vb ^ eb) | (va ^ vb)) & 0x1000000u) continue;
				if (all >= 0x2000000u) continue;
				if (va & 0x1000000u) sheet = sheetB;
				va &= 0xffffffu;
				vb &= 0xffffffu;
			}

			w16_vline2x(cnt, g_bpl * 2, (int)va, (int)vb, (int)dva, (int)dvb,
				sheet, (void *)(pp + lp), (void *)pal[lp],
				(int)((((intptr_t)bufplce[lp]   - waloff[pic0]) / th) << 16),
				(int)((((intptr_t)bufplce[lp+1] - waloff[pic0]) / th) << 16));

			vplce[lp]   += vince[lp]   * cnt;
			vplce[lp+1] += vince[lp+1] * cnt;
			done[lp] = done[lp+1] = 1;
			hit = 1;
		}
		if (done[0] && done[1] && done[2] && done[3])
			return;
		if (hit)
			goto slowpath;
	}

	if (!(done[0] | done[1] | done[2] | done[3])
	 && pal[0] && pal[1] && pal[2] && pal[3]) {
		const unsigned char *b0 = (const unsigned char *)bufplce[0];
		const unsigned char *b1 = (const unsigned char *)bufplce[1];
		const unsigned char *b2 = (const unsigned char *)bufplce[2];
		const unsigned char *b3 = (const unsigned char *)bufplce[3];
		const uint16_t *q0 = pal[0], *q1 = pal[1], *q2 = pal[2], *q3 = pal[3];
		unsigned int v0 = (unsigned int)vplce[0], v1 = (unsigned int)vplce[1];
		unsigned int v2 = (unsigned int)vplce[2], v3 = (unsigned int)vplce[3];
		int i0 = vince[0], i1 = vince[1], i2 = vince[2], i3 = vince[3];
		int sh = v_shift, bpl = g_bpl;

		for (y = 0; y < cnt; y++) {
			pp[0] = q0[b0[v0 >> sh]];
			pp[1] = q1[b1[v1 >> sh]];
			pp[2] = q2[b2[v2 >> sh]];
			pp[3] = q3[b3[v3 >> sh]];
			v0 += i0; v1 += i1; v2 += i2; v3 += i3;
			pp += bpl;
		}
		vplce[0] = (int)v0; vplce[1] = (int)v1;
		vplce[2] = (int)v2; vplce[3] = (int)v3;
		return;
	}

slowpath:
	for (y = 0; y < cnt; y++) {
		for (l = 0; l < 4; l++) {
			if (done[l]) continue;
			if (pal[l])
				pp[l] = pal[l][((const unsigned char *)bufplce[l])
					[((unsigned int)vplce[l]) >> v_shift]];
			vplce[l] += vince[l];
		}
		pp += g_bpl;
	}
}

void w16_mvlineasm4(REG(d0, int cnt), REG(d1, void *p))
{
	uint16_t *pp;
	const uint16_t *pal[4];
	unsigned char ch;
	int l, y, mdone[4];

	for (l = 0; l < 4; l++) {
		mdone[l] = (mag16_types & 4)
			? m16_try_wall_x(vince[l], (void *)palookupoffse[l], cnt - 1,
				(unsigned int)vplce[l], (void *)bufplce[l],
				(unsigned char *)p + l, mv_shift, 1, hd_ufrace[l])
			: 0;
		if (mdone[l])
			vplce[l] += vince[l] * cnt;
	}
	if (mdone[0] && mdone[1] && mdone[2] && mdone[3])
		return;

	mag16_barrier();
	pp = P16(p);
	for (l = 0; l < 4; l++)
		pal[l] = a16_map((void *)palookupoffse[l]);

	/* D8: HD lanes first -- see the matching block in w16_vlineasm4. */
	if (hd_tiles_resident && cnt > 0) {
		/* See the matching block in w16_vlineasm4 for `wasclean`. */
		int wasclean = !(mdone[0] | mdone[1] | mdone[2] | mdone[3])
			&& pal[0] && pal[1] && pal[2] && pal[3];
		int hdlanes = 0;
		for (l = 0; l < 4; l++) {
			if (mdone[l]) continue;
			if (hd_vline4_lane(pp, l, cnt, mv_shift, pal[l], 1)) {
				mdone[l] = 1;
				pal[l] = NULL;
				hdlanes++;
			}
		}
		if (mdone[0] && mdone[1] && mdone[2] && mdone[3])
			return;
		if (wasclean && hdlanes) hd_vline_mixed++;
	}

	/*
	 * wr18: the masked pair gate. Two jobs, both behind env (section 39):
	 *   DUKET16MASKDRY=1  -- count what a TEX gate WOULD accept, so the
	 *                        coverage that decides this package's value is
	 *                        finally measured instead of assumed.
	 *   DUKET16MASKOPQ=1  -- for pairs whose tile has NO transparent texel,
	 *                        run the PROVEN opaque REX pair routine. Output
	 *                        identity is a theorem there (the 255 test can
	 *                        never fire), so this needs no new asm and
	 *                        carries no new hardware risk.
	 * Conditions mirror w16_vlineasm4's REX gate exactly.
	 */
	if (t16_maskdry < 0) {
		char ev[8];
		t16_maskdry = 0;
		t16_maskopq = 0;
		if (GetVar((STRPTR)"DUKET16MASKDRY", ev, sizeof(ev), 0) > 0
		 && ev[0] != '0')
			t16_maskdry = 1;
		if (GetVar((STRPTR)"DUKET16MASKOPQ", ev, sizeof(ev), 0) > 0
		 && ev[0] != '0')
			t16_maskopq = 1;
	}
	if ((t16_maskdry || t16_maskopq) && t16_on == 2 && mv_shift >= 16
	 && cnt > 0 && !(mdone[0] | mdone[1] | mdone[2] | mdone[3])
	 && pal[0] && pal[1] && pal[2] && pal[3]) {
		int vsh = mv_shift - 16;
		int lp, mhit = 0;

		for (lp = 0; lp < 4; lp += 2) {
			int pic0, pic1, th, opq;
			unsigned int va2, vb2, ea2, eb2;
			int dva2, dvb2;

			if (t16_maskdry)
				t16_mask_total++;
			if (pal[lp] != pal[lp+1]) {
				if (t16_maskdry) t16_mask_other++;
				continue;
			}
			pic0 = m16_findpic((const void *)bufplce[lp]);
			pic1 = m16_findpic((const void *)bufplce[lp+1]);
			if (pic0 < 0 || pic0 != pic1) {
				if (t16_maskdry) t16_mask_nopic++;
				continue;
			}
			th = tilesizy[pic0];
			if (th <= 0) {
				if (t16_maskdry) t16_mask_other++;
				continue;
			}
			va2 = ((unsigned int)vplce[lp])   >> vsh;
			vb2 = ((unsigned int)vplce[lp+1]) >> vsh;
			dva2 = (int)(((unsigned int)vince[lp])   >> vsh);
			dvb2 = (int)(((unsigned int)vince[lp+1]) >> vsh);
			if (dva2 <= 0 || dvb2 <= 0) {
				if (t16_maskdry) t16_mask_other++;
				continue;
			}
			ea2 = va2 + (unsigned int)(cnt - 1) * (unsigned int)dva2;
			eb2 = vb2 + (unsigned int)(cnt - 1) * (unsigned int)dvb2;
			if ((ea2 >> 16) >= (unsigned int)th
			 || (eb2 >> 16) >= (unsigned int)th) {
				if (t16_maskdry) t16_mask_wrap++;
				continue;
			}
			opq = t16_tile_opaque(pic0);
			if (t16_maskdry) {
				t16_mask_taken++;
				if (opq) t16_mask_opq++;
			}
			if (!t16_maskopq || !opq)
				continue;

			/* Output-identical to the masked loop for this tile. */
			w16_vline2xr(cnt, g_bpl * 2, (int)va2, (int)vb2, dva2, dvb2, th,
				(void *)waloff[pic0], (void *)(pp + lp), (void *)pal[lp],
				(int)((((intptr_t)bufplce[lp]   - waloff[pic0]) / th) << 16),
				(int)((((intptr_t)bufplce[lp+1] - waloff[pic0]) / th) << 16));
			vplce[lp]   += vince[lp]   * cnt;
			vplce[lp+1] += vince[lp+1] * cnt;
			mdone[lp] = mdone[lp+1] = 1;
			mhit = 1;
		}
		if (mdone[0] && mdone[1] && mdone[2] && mdone[3])
			return;
		(void)mhit;
	}

	/* Same hoist as w16_vlineasm4; the pal[l] null test also leaves the loop. */
	if (!(mdone[0] | mdone[1] | mdone[2] | mdone[3])
	 && pal[0] && pal[1] && pal[2] && pal[3]) {
		const unsigned char *b0 = (const unsigned char *)bufplce[0];
		const unsigned char *b1 = (const unsigned char *)bufplce[1];
		const unsigned char *b2 = (const unsigned char *)bufplce[2];
		const unsigned char *b3 = (const unsigned char *)bufplce[3];
		const uint16_t *q0 = pal[0], *q1 = pal[1], *q2 = pal[2], *q3 = pal[3];
		unsigned int v0 = (unsigned int)vplce[0], v1 = (unsigned int)vplce[1];
		unsigned int v2 = (unsigned int)vplce[2], v3 = (unsigned int)vplce[3];
		int i0 = vince[0], i1 = vince[1], i2 = vince[2], i3 = vince[3];
		int sh = mv_shift, bpl = g_bpl;
		unsigned char c;

		for (y = 0; y < cnt; y++) {
			c = b0[v0 >> sh]; if (c != 255) pp[0] = q0[c];
			c = b1[v1 >> sh]; if (c != 255) pp[1] = q1[c];
			c = b2[v2 >> sh]; if (c != 255) pp[2] = q2[c];
			c = b3[v3 >> sh]; if (c != 255) pp[3] = q3[c];
			v0 += i0; v1 += i1; v2 += i2; v3 += i3;
			pp += bpl;
		}
		vplce[0] = (int)v0; vplce[1] = (int)v1;
		vplce[2] = (int)v2; vplce[3] = (int)v3;
		return;
	}

	for (y = 0; y < cnt; y++) {
		for (l = 0; l < 4; l++) {
			if (mdone[l]) continue;
			ch = ((const unsigned char *)bufplce[l])
				[((unsigned int)vplce[l]) >> mv_shift];
			if (ch != 255 && pal[l])
				pp[l] = pal[l][ch];
			vplce[l] += vince[l];
		}
		pp += g_bpl;
	}
}

/*****************************************************************************/
/* Sloped spans (grouscan)                                                   */
/*****************************************************************************/

/*
 * a-c.c semantics: the incoming `i` is ignored and the reciprocal is exact
 * per pixel. slopalookup entries are 8-bit shade-table pointers; consecutive
 * lines almost always share the palookup base, so the mapping caches the
 * previous line's base.
 */
void w16_slopevlin(REG(a0, void *p), REG(a1, int i), REG(a2, void *slopaloffs),
	REG(d0, int cnt), REG(d1, int bx), REG(a4, int by))
{
	const unsigned int armc0 = sr16_armcyc_on ? sr16_ccc2() : 0;
	const int armcnt = cnt;
	intptr_t *slopalptr = (intptr_t *)slopaloffs;
	uint16_t *pp = P16(p);
	int bz = (int)asm3, bzinc = (asm1 >> 3);
	unsigned int u, v;

	/*
	 * a16_map() was called per pixel. Consecutive lines of a slope almost
	 * always share the same palookup base, so remember the last one and only
	 * re-map when it actually changes; the rest of the per-pixel state is
	 * file-static and hoisted here so the loop keeps it in registers.
	 */
	const unsigned char *buf = sl_buf;
	int xsh = 32 - sl_logx, ysh = 32 - sl_logy, ysz = sl_logy, pinc = sl_pinc;
	int gx3 = globalx3, gy3 = globaly3;
	intptr_t lastoff = -1;		/* never a valid palookup base */
	const uint16_t *pal = NULL;

	(void)i;

	/*
	 * D8/D9: HD slopes. grouscan (engine.c) routes a tile with HD art away
	 * from the TEX8 slopevlin8x arm and to this routine, so a sloped floor
	 * or ceiling with 2x art is drawn at 2x on both axes -- u/v here are
	 * the full-precision reciprocal-walk coordinates, one bit more of which
	 * is exactly what the HD index needs.
	 */
	if (hd_tiles_resident) {
		int hw2, hh2;
		const unsigned char *hd = hd_get_logs(buf, sl_logx, sl_logy,
			&hw2, &hh2);
		if (hd) {
			hd_slope_calls++;		/* D9: the HD road was actually taken */
			for (; cnt > 0; cnt--) {
				int rec = krecip(bz >> 6);
				intptr_t off = slopalptr[0];
				bz += bzinc;
				u = bx + gx3 * rec;
				v = by + gy3 * rec;
				if (off != lastoff) { lastoff = off; pal = a16_map((void *)off); }
				if (pal)
					*pp = pal[hd_texel(hd,
						hd_idx2(u >> xsh, u, xsh),
						hd_idx2(v >> ysh, v, ysh), hw2, hh2)];
				slopalptr--;
				pp += pinc;
			}
			if (sr16_armcyc_on) {
				sr16_armcyc[0] += sr16_ccc2() - armc0;
				sr16_armpx[0] += (unsigned int)armcnt;
				sr16_armcalls[0]++;
			}
			return;
		}
	}

	for (; cnt > 0; cnt--) {
		int rec = krecip(bz >> 6);
		intptr_t off = slopalptr[0];
		bz += bzinc;
		u = bx + gx3 * rec;
		v = by + gy3 * rec;
		if (off != lastoff) { lastoff = off; pal = a16_map((void *)off); }
		if (pal)
			*pp = pal[buf[((u >> xsh) << ysz) + (v >> ysh)]];
		slopalptr--;
		pp += pinc;
	}
	if (sr16_armcyc_on) {
		sr16_armcyc[0] += sr16_ccc2() - armc0;
		sr16_armpx[0] += (unsigned int)armcnt;
		sr16_armcalls[0]++;
	}
}

/*****************************************************************************/
/* slope16 -- sloped planes as HORIZONTAL row spans (tasks/todo.md D2-D4)    */
/*                                                                           */
/* w16_slopevlin above is the wrong axis for this machine. It is a port of    */
/* Build's REFERENCE C kernel (a-c.c), so it pays one krecip() -- two         */
/* non-inlined calls -- plus two multiplies PER PIXEL, where the asm kernel   */
/* it should have been ported from (a_68k.s .outerloop) pays them once per    */
/* EIGHT pixels; and it walks a column, so every single pixel it writes lands */
/* in a different cache line (1280-byte stride at 640x360x16).               */
/*                                                                           */
/* Transposed to rows, both problems go away at once: the writes are          */
/* sequential (eight pixels per line, and the flip route's frame is in video  */
/* memory where sequential stores are the only pattern that combines at all)  */
/* and the shade table is constant for a whole segment instead of being       */
/* re-fetched per line.                                                      */
/*                                                                           */
/* THE MATH. Build's slope model makes bz affine in BOTH screen axes:         */
/*   bz(x,y) = ((y*globalzd)>>16) + (globalzx(x)>>6),  globalzx += globalz/col */
/* so a row is the same projective walk as a column, transposed: exact        */
/* endpoints every eight pixels, linear u/v in between -- the same            */
/* approximation class as Build's own BITSOFPRECISION=3, not a new one.       */
/* (magpoly.c's DUKESLOPERAW comment claims rows are AFFINE and needs only    */
/* one krecip per row. That is false -- u along a row is a ratio of two       */
/* linear functions of x -- and it is why fasc-pr2's row builder had to run   */
/* a per-texel verifier that then cost more than the kernel it replaced.)     */
/*                                                                           */
/* THE HORIZON, and why the guard here is a PROOF and not a heuristic: bz is  */
/* affine in x, therefore MONOTONE along a row, therefore a row crosses the   */
/* vanishing line (bz == 0) if and only if its two endpoints disagree in      */
/* sign. Testing both endpoints per segment is exact -- when either is <= 0   */
/* the segment falls back to the classic per-pixel arithmetic, which is what  */
/* a column walk does there anyway. One compare per segment; nothing per      */
/* texel. That distinction is the whole difference from fasc-pr2.             */
/*****************************************************************************/

/* Set once per plane by engine.c's slope16_scan. NOT static: the all-asm arm
   (a_68k.s, D4) reads the same words through XREF. */
const unsigned char *sr16_tile;
const uint16_t *sr16_pal;		/* 565 twin of palookup[globalpal], shade 0 */
int sr16_xsh, sr16_ysh, sr16_ysz;	/* 32-logx, 32-logy, logy */
int sr16_gx1, sr16_gy1;			/* globalx1, globaly1 */
int sr16_gxinc, sr16_gyinc, sr16_gzinc;	/* per-COLUMN steps of gx2/gy2/gzx */
int sr16_vis, sr16_shade, sr16_npal;
int sr16_stride;			/* 1<<logy: the TEX5 width register (D4) */
long sr16_exact_segs;			/* horizon-crossing segments, D7 counter */
long sr16_hd_planes;			/* planes drawn from 2x art, D7 counter */

static inline int sr16_mulscale24(int a, int b)
{
	return (int)(((int64_t)a * (int64_t)b) >> 24);
}

/*
 * engine.c's krecipasm, inlined here. engine.c exports only `krecip`, a
 * non-inlined wrapper around its own static inline, so every call from this
 * file was a jsr/divu.l/rts. The four-mode probe priced the per-segment
 * arithmetic at 31 of the kernel's 46 cyc/px -- three of these calls plus a
 * 64-bit multiply per eight pixels. Replicated verbatim (magpoly.c's
 * ms_krecip does the same for the same reason); any divergence would show up
 * as a texture that walks against the classic kernel's.
 */
static inline int sr16_krecip(int i)
{
	if (i > 0) return (int)(0x40000000u / (unsigned int)i);
	if (i < 0) return (int)~(0x40000000u / (unsigned int)(-i));
	return 1 << 29;
}

/*
 * HD ART IS THE SAME LOOP, ONE SHIFT OVER. The 2x sampler the classic arm
 * uses is hd_texel(hd, hd_idx2(u>>xsh,u,xsh), hd_idx2(v>>ysh,v,ysh)), and
 * for the pow2 tile hd_get_logs_pic() insists on that expands to
 *
 *   hd_idx2(u>>xsh, u, xsh) == (u >> xsh << 1) | ((u >> (xsh-1)) & 1)
 *                           == u >> (xsh-1)
 *
 * -- one more bit of the same coordinate, nothing else. The 2x index is
 * therefore (logx+1) bits wide against an extent of hw2 = 2<<logx, so
 * hd_texel's edge CLAMP is provably dead on this path and the address is
 * ((u>>(xsh-1)) << (logy+1)) + (v>>(ysh-1)): the 1x formula with xsh-1,
 * ysh-1 and logy+1. The HD arm below is those three constants and the HD
 * base pointer, not a second sampler -- so it is bit-identical to the arm
 * in w16_slopevlin for the same (u,v), at 1x cost.
 *
 * This matters more than it looks: the first hardware lap of this change
 * measured `declined hd 1334` -- EVERY plane in E1L1 -- because slope tiles
 * are HD-resident here, so an HD decline makes the whole row path dead code.
 */

/* 0 = decline (unknown palookup table): the caller keeps the classic kernel. */
int w16_setupsloperow(const void *tile, const void *paladdr, int picnum,
	int logx, int logy, int gx1, int gy1, int gxinc, int gyinc, int gzinc,
	int vis, int shade, int npal)
{
	uint16_t *pal = a16_map(paladdr);
	const unsigned char *hd = NULL;
	int hw2 = 0, hh2 = 0;

	if (!pal || npal < 1)
		return 0;
	if (hd_tiles_resident)
		hd = hd_get_logs_pic(picnum, logx, logy, &hw2, &hh2);
	if (hd) {
		sr16_tile = hd;
		sr16_xsh = 31 - logx;
		sr16_ysh = 31 - logy;
		sr16_ysz = logy + 1;
		sr16_stride = 2 << logy;
		sr16_hd_planes++;
	} else {
		sr16_tile = (const unsigned char *)tile;
		sr16_xsh = 32 - logx;
		sr16_ysh = 32 - logy;
		sr16_ysz = logy;
		sr16_stride = 1 << logy;
	}
	sr16_pal = pal;
	sr16_gx1 = gx1;
	sr16_gy1 = gy1;
	sr16_gxinc = gxinc;
	sr16_gyinc = gyinc;
	sr16_gzinc = gzinc;
	sr16_vis = vis;
	sr16_shade = shade;
	sr16_npal = npal;
	return 1;
}

/*
 * getpalookup(mulscale24(krecipasm(bz),globvis), globalshade), engine.c:1070
 * -- but fed from the reciprocal the coordinate walk ALREADY computed instead
 * of a third division. rec = krecip(bz>>6) = 64*krecip(bz) to within the two
 * truncations, so krecip(bz) is rec>>6; the result feeds a >>8 and a clamp
 * into 0..numpalookups-1, and the only place the truncation could matter is
 * where bz is small enough that the shade is saturated anyway.
 */
static inline int sr16_shadeof_rec(int rec)
{
	int s = sr16_shade + (sr16_mulscale24(rec >> 6, sr16_vis) >> 8);

	if (s < 0) s = 0;
	else if (s > sr16_npal - 1) s = sr16_npal - 1;
	return s;
}

#define SR16_SEG 8

/*
 * The four-mode cycle probe lived here and is deleted (2026-08-23). It
 * priced the row kernel's parts in ONE run -- full 46.1, no texel read
 * 24.8, no frame store 48.6, no segment math 15.0 cyc/px -- which
 * identified the segment arithmetic as two thirds of the cost and proved
 * the frame stores are free, so rows are the right axis. Job done; the
 * numbers live in tasks/todo.md. The per-arm cyc/px report below is the
 * instrument that STAYS, because it prices any future slope kernel
 * against this one.
 */
/*
 * ALWAYS-ON cyc/px for BOTH slope arms, printed every 256 planes.
 *
 * The per-phase number this change lives or dies by (`slope spans ms/frame`)
 * only exists in the demo LAP report, and the lap report only prints when a
 * full lap completes -- which cost three hardware runs to nearly-but-not-quite
 * reach. These counters are the same measurement without that dependency, and
 * they are symmetric: arm 0 is the classic per-column kernel (w16_slopevlin,
 * reached with DUKESLOPEROW=0), arm 1 is the row kernel. One CCC pair per
 * kernel call -- per COLUMN for the classic, per SPAN for rows, so the
 * instrument's own cost is ~1 cyc/px on the classic arm and negligible on the
 * row arm. That asymmetry favours the classic in the comparison, which is the
 * right direction for a bias we cannot remove.
 */
static int sr16_armplanes;

void sr16_arm_report(void)
{
	int a;

	for (a = 0; a < SR16_ARMS; a++) {
		char lbl[24];

		if (!sr16_armpx[a]) continue;
		if (a == 0) strcpy(lbl, "classic columns");
		else if (a == 1) strcpy(lbl, "rows");
		else sprintf(lbl, "rows strip %d", (int)sr16_armw[a]);
		buildprintf("slope arm %d (%-16s): %u px in %u calls, %u cyc = "
			"%u.%02u cyc/px\n", a, lbl,
			sr16_armpx[a], sr16_armcalls[a], sr16_armcyc[a],
			sr16_armcyc[a] / sr16_armpx[a],
			(unsigned int)(((uint64_t)sr16_armcyc[a] * 100
				/ sr16_armpx[a]) % 100));
		sr16_armcyc[a] = sr16_armpx[a] = sr16_armcalls[a] = 0;
	}
}

/* engine.c calls this once per sloped plane, either arm. */
void sr16_arm_plane(void)
{
	if (!sr16_armcyc_on) return;
	if (++sr16_armplanes >= 256) { sr16_armplanes = 0; sr16_arm_report(); }
}

/*
 * One horizontal run of a sloped plane. p is frameplace + pixel index like
 * every other kernel in this file; gx2/gy2/gzx are the classic per-column
 * accumulators AT THE FIRST PIXEL of the run, ybase is mulscale16(y,globalzd).
 *
 * PLAIN C ARGUMENTS, deliberately -- and the prototype lives in mag16.h so
 * this cannot drift again. Every other kernel in this file is annotated
 * REG(a0,...)/REG(d0,...) because a_68k.s reaches it with a `jmp` and the
 * arguments already in those registers. This one is called from C
 * (engine.c's slope16_scan). The first hardware lap of the row path had the
 * REG() annotations here against a stack-args extern declaration in
 * engine.c: the kernel then read `len` and `p` out of whatever happened to
 * be in d0/a0, which drew mostly-plausible pixels, looped for millions of
 * iterations on a garbage length, and wrote outside the frame -- multi-second
 * freezes with correct-looking output. If the all-asm arm (D4) lands, it gets
 * a register-args entry point of its own plus a wrapper, not a second
 * spelling of this contract.
 */
void w16_sloperow(void *p, int len, int gx2, int gy2, int gzx, int ybase)
{
	uint16_t *pp = P16(p);
	const unsigned char *tile = sr16_tile;
	const uint16_t *pal16 = sr16_pal;
	const int xsh = sr16_xsh, ysh = sr16_ysh, ysz = sr16_ysz;
	const int gx1 = sr16_gx1, gy1 = sr16_gy1;
	const int gxi = sr16_gxinc, gyi = sr16_gyinc, gzi = sr16_gzinc;
	/*
	 * The far endpoint of one segment IS the near endpoint of the next, so
	 * its reciprocal is carried instead of divided again: one division per
	 * eight pixels, not two. `carry` is invalid only after a segment that
	 * took the exact arm (which never computes an endpoint) and at entry.
	 */
	int reccar = 0, carry = 0;
	const unsigned int armc0 = sr16_armcyc_on ? sr16_ccc2() : 0;
	const int armlen = len;

	while (len > 0) {
		int n = (len < SR16_SEG) ? len : SR16_SEG;
		int gx2n = gx2 + gxi * SR16_SEG;
		int gy2n = gy2 + gyi * SR16_SEG;
		int gzxn = gzx + gzi * SR16_SEG;
		int bz = ybase + (gzx >> 6), bzn = ybase + (gzxn >> 6);
		int k;

		/*
		 * Interpolate unless this segment straddles the vanishing line.
		 * SIGN-AGNOSTIC on purpose: bz is affine in x, hence monotone
		 * along the row, so "the endpoints share a sign" IS the exact
		 * no-crossing test -- and Build's bz is negative for a whole class
		 * of planes (ceiling slopes, and either kind depending on which
		 * side of daz the camera is). A `bz > 0` test would have been
		 * correct for half of them and would have quietly sent the other
		 * half down the exact per-pixel arm, i.e. no faster than the
		 * kernel this replaces. The magnitude guard covers the segment
		 * whose endpoints sit inside krecip's own clamp (|bz| < 64 makes
		 * bz>>6 zero), where the interior of the segment is hyperbolic and
		 * a straight line through the endpoints is not good enough.
		 */
		if ((bz ^ bzn) >= 0 && (bz > 64 || bz < -64)
		                    && (bzn > 64 || bzn < -64)) {
			int rec = carry ? reccar : sr16_krecip(bz >> 6);
			int recn = sr16_krecip(bzn >> 6);
			unsigned int u = (unsigned int)(gx1 + (gx2 >> 10) * rec);
			unsigned int v = (unsigned int)(gy1 + (gy2 >> 10) * rec);
			unsigned int un = (unsigned int)(gx1 + (gx2n >> 10) * recn);
			unsigned int vn = (unsigned int)(gy1 + (gy2n >> 10) * recn);
			unsigned int du = (unsigned int)(((int)(un - u)) >> 3);
			unsigned int dv = (unsigned int)(((int)(vn - v)) >> 3);
			const uint16_t *pal = pal16 + (sr16_shadeof_rec(rec) << 8);

			reccar = recn; carry = 1;

			for (k = 0; k < n; k++) {
				*pp++ = pal[tile[((u >> xsh) << ysz) + (v >> ysh)]];
				u += du;
				v += dv;
			}
		} else {
			/* Horizon crossing: the classic per-pixel arithmetic, verbatim. */
			int gx2k = gx2, gy2k = gy2, gzxk = gzx;

			sr16_exact_segs++;
			carry = 0;
			for (k = 0; k < n; k++) {
				int b = ybase + (gzxk >> 6);
				int rec = sr16_krecip(b >> 6);
				unsigned int u = (unsigned int)(gx1 + (gx2k >> 10) * rec);
				unsigned int v = (unsigned int)(gy1 + (gy2k >> 10) * rec);

				*pp++ = pal16[(sr16_shadeof_rec(rec) << 8)
					+ tile[((u >> xsh) << ysz) + (v >> ysh)]];
				gx2k += gxi;
				gy2k += gyi;
				gzxk += gzi;
			}
		}
		gx2 = gx2n;
		gy2 = gy2n;
		gzx = gzxn;
		len -= n;
	}
	if (sr16_armcyc_on) {
		int slot = sr16_armslot;
		sr16_armcyc[slot] += sr16_ccc2() - armc0;
		sr16_armpx[slot] += (unsigned int)armlen;
		sr16_armcalls[slot]++;
	}
}

/*****************************************************************************/
/* dorotatesprite: HD state for the rotated arms (plan hd-full D8)           */
/*                                                                           */
/* rhlineasm4/rmhlineasm4/tspritevline walk the tile as a POINTER plus a     */
/* borrow/carry DDA on two fractions, so no (u,v) pair exists inside the     */
/* kernel and no picnum reaches it either. engine.c's dorotatesprite calls   */
/* hd_rotspr_setup() beside its existing setup call, handing over the four   */
/* things the HD arms cannot derive: the picnum, the per-pixel step in       */
/* 16.16, the tile height that built the pointer, and the tile base.         */
/*                                                                           */
/* The step's SIGN convention mirrors each kernel: the row arms are given    */
/* xv2/yv2 and subtract (they draw leftward), the translucent column arm is  */
/* given xv/yv and adds. tools/hdart_host.c proves both walks reproduce the  */
/* 1x kernels' pointer walk pixel for pixel.                                 */
/*****************************************************************************/

static const unsigned char *hdrs_hd;	/* NULL = this call has no HD art */
static const unsigned char *hdrs_base;
static int hdrs_ysiz, hdrs_uinc, hdrs_vinc, hdrs_hw2, hdrs_hh2;

void hd_rotspr_setup(int picnum, int uinc, int vinc, int ysiz,
	const unsigned char *tilebase)
{
	hdrs_hd = NULL;
	if (!hd_tiles_resident || ysiz <= 0 || !tilebase)
		return;
	hdrs_hd = hd_get(picnum, &hdrs_hw2, &hdrs_hh2);
	if (!hdrs_hd)
		return;
	/* The stride engine.c built the pointer with must be the stride the
	   payload is laid out at, or the split below would name a different
	   texel than the 1x kernel reads. */
	if (hdrs_hh2 != hdt_dim2(ysiz)) {
		hdrs_hd = NULL;
		return;
	}
	hdrs_base = tilebase;
	hdrs_ysiz = ysiz;
	hdrs_uinc = uinc;
	hdrs_vinc = vinc;
}

/*
 * Rebuild the 16.16 (u,v) engine.c folded into the bufplc pointer and the
 * two `coord<<16` fractions. Returns NULL when this call has no HD art or
 * the pointer is not inside the tile the setup named -- the latter is what
 * keeps a stale base (a setup that never ran for this call) from being
 * followed.
 */
static const unsigned char *hd_rotspr_start(const void *bufplc, int bxf,
	int byf, int *u16, int *v16)
{
	intptr_t off;
	int u1, v1;

	if (!hdrs_hd) return NULL;
	off = (const unsigned char *)bufplc - hdrs_base;
	if (off < 0
	 || off >= (intptr_t)hdt_dim1(hdrs_hw2) * (intptr_t)hdrs_ysiz)
		return NULL;
	hd_rs_split((long)off, hdrs_ysiz, &u1, &v1);
	*u16 = hd_rs_coord(u1, (unsigned int)bxf);
	*v16 = hd_rs_coord(v1, (unsigned int)byf);
	return hdrs_hd;
}

/*****************************************************************************/
/* dorotatesprite: rotated row fills                                          */
/*****************************************************************************/

/*
 * rhlineasm4/qrhlineasm4: cnt pixels drawn leftward, first write at p-1.
 * Texel = buf[adj] read BEFORE the coordinate step. The u fraction borrow
 * steps one column back (-ysiz, folded into adj), the v fraction borrow
 * steps one texel back (folded into the buf pointer with the whole-texel
 * step). Decoded from a_68k.s rhlineasm4.
 */
void w16_rhlineasm4(REG(d0, int cnt), REG(d1, void *bufplc), REG(d2, int junk),
	REG(d3, int bxf), REG(d4, int byf), REG(d5, void *p))
{
	mag16_barrier();
	uint16_t *pp = P16(p);
	const unsigned char *buf = (const unsigned char *)bufplc;
	uint32_t uf = (uint32_t)bxf, vf = (uint32_t)byf;
	intptr_t adj = 0;
	unsigned char ch;

	(void)junk;
	if (cnt <= 0 || !rh_pal) return;

	/* D8: HD opaque rotated row. */
	{
		int u16, v16;
		const unsigned char *hd = hd_rotspr_start(bufplc, bxf, byf, &u16, &v16);
		if (hd) {
			hd_rotspr_spans++;
			for (; cnt > 0; cnt--) {
				*--pp = rh_pal[hd_texel(hd, hd_idx2_16(u16),
					hd_idx2_16(v16), hdrs_hw2, hdrs_hh2)];
				u16 -= hdrs_uinc;
				v16 -= hdrs_vinc;
			}
			return;
		}
	}

	for (; cnt > 0; cnt--) {
		int bu, bv;
		ch = buf[adj];
		bu = uf < rh_uincf; uf -= rh_uincf;
		bv = vf < rh_vincf; vf -= rh_vincf;
		buf -= rh_istep + bv;
		if (bu) adj -= rh_ysiz;
		*--pp = rh_pal[ch];
	}
}

void w16_rmhlineasm4(REG(d0, int cnt), REG(d1, void *bufplc), REG(d2, int junk),
	REG(d3, int bxf), REG(d4, int byf), REG(d5, void *p))
{
	mag16_barrier();
	uint16_t *pp = P16(p);
	const unsigned char *buf = (const unsigned char *)bufplc;
	uint32_t uf = (uint32_t)bxf, vf = (uint32_t)byf;
	intptr_t adj = 0;
	unsigned char ch;

	(void)junk;
	if (cnt <= 0 || !rmh_pal) return;

	/* D8: HD masked rotated row. */
	{
		int u16, v16;
		const unsigned char *hd = hd_rotspr_start(bufplc, bxf, byf, &u16, &v16);
		if (hd) {
			hd_rotspr_spans++;
			for (; cnt > 0; cnt--) {
				ch = hd_texel(hd, hd_idx2_16(u16), hd_idx2_16(v16),
					hdrs_hw2, hdrs_hh2);
				--pp;
				if (ch != 255) *pp = rmh_pal[ch];
				u16 -= hdrs_uinc;
				v16 -= hdrs_vinc;
			}
			return;
		}
	}

	for (; cnt > 0; cnt--) {
		int bu, bv;
		ch = buf[adj];
		bu = uf < rmh_uincf; uf -= rmh_uincf;
		bv = vf < rmh_vincf; vf -= rmh_vincf;
		buf -= rmh_istep + bv;
		if (bu) adj -= rmh_ysiz;
		--pp;
		if (ch != 255) *pp = rmh_pal[ch];
	}
}

/*****************************************************************************/
/* dorotatesprite: translucent rotated columns                               */
/*****************************************************************************/

/* cnt-1 pixels down p at g_bpl stride; texel read before the step. */
void w16_tspritevline(REG(d0, int unused), REG(d1, int byf), REG(d2, int cnt),
	REG(d3, int bxf), REG(a0, void *bufplc), REG(a1, void *p))
{
	mag16_barrier();
	uint16_t *pp = P16(p);
	const unsigned char *buf = (const unsigned char *)bufplc;
	uint32_t uf = (uint32_t)bxf, vf = (uint32_t)byf;
	intptr_t ofs = 0;
	unsigned char ch;

	(void)unused;
	if (--cnt <= 0 || !ts_pal) return;

	/* D8: HD translucent rotated column (weapons/HUD/menus). Forward walk,
	   so the step ADDS -- see the sign note at hd_rotspr_setup. */
	{
		int u16, v16;
		const unsigned char *hd = hd_rotspr_start(bufplc, bxf, byf, &u16, &v16);
		if (hd) {
			hd_rotspr_spans++;
			for (; cnt > 0; cnt--) {
				ch = hd_texel(hd, hd_idx2_16(u16), hd_idx2_16(v16),
					hdrs_hw2, hdrs_hh2);
				if (ch != 255) *pp = blend16(*pp, ts_pal[ch]);
				pp += g_bpl;
				u16 += hdrs_uinc;
				v16 += hdrs_vinc;
			}
			return;
		}
	}

	for (; cnt > 0; cnt--) {
		uint32_t nu, nv;
		int cu, cv;
		ch = buf[ofs];
		nu = uf + ts_uincf; cu = nu < uf; uf = nu;
		nv = vf + ts_vincf; cv = nv < vf; vf = nv;
		ofs += (cu ? ts_istep_y : ts_istep) + cv;
		if (ch != 255) *pp = blend16(*pp, ts_pal[ch]);
		pp += g_bpl;
	}
}

/*****************************************************************************/
/* Floor sprites: masked/translucent horizontal lines                        */
/*****************************************************************************/

void w16_mhline(REG(d0, void *bufplc), REG(d1, unsigned int bx), REG(d2, int cntup16),
	REG(d3, int junk), REG(a0, unsigned int by), REG(a1, void *p))
{
	mag16_barrier();
	uint16_t *pp = P16(p);
	const unsigned char *buf = (const unsigned char *)bufplc;
	const uint16_t *pal = a16_map((void *)asm3);
	unsigned char ch;
	/* ONE spelling of the 0.32 shift, shared by both loops below (Opus
	   review round 1, item 5: an HD arm and its 1x twin must not each
	   write the expression -- that is how they drift apart). */
	int xsh = 32 - mh_logx, ysh = 32 - mh_logy;

	(void)junk;
	if (!pal) return;

	/* D8: HD masked floor sprite. Same 0.32 pair as the flat arm; a floor
	   sprite whose width is not a power of two arrives with mh_logx already
	   incremented and its coordinates rescaled (engine.c ~5100), which
	   hd_get_logs declines -- that tile stays 1x. */
	if (hd_tiles_resident) {
		int hw2, hh2;
		const unsigned char *hd = hd_get_logs(buf, mh_logx, mh_logy,
			&hw2, &hh2);
		if (hd) {
			hd_fspr_spans++;
			for (cntup16 >>= 16; cntup16 > 0; cntup16--) {
				ch = hd_texel(hd, hd_idx2(bx >> xsh, bx, xsh),
					hd_idx2(by >> ysh, by, ysh), hw2, hh2);
				if (ch != 255) *pp = pal[ch];
				bx += asm1;
				by += asm2;
				pp++;
			}
			return;
		}
	}

	for (cntup16 >>= 16; cntup16 > 0; cntup16--) {
		ch = buf[((bx >> xsh) << mh_logy) + (by >> ysh)];
		if (ch != 255) *pp = pal[ch];
		bx += asm1;
		by += asm2;
		pp++;
	}
}

void w16_thline(REG(d0, void *bufplc), REG(d1, unsigned int bx), REG(d2, int cntup16),
	REG(d3, int junk), REG(a0, unsigned int by), REG(a1, void *p))
{
	mag16_barrier();
	uint16_t *pp = P16(p);
	const unsigned char *buf = (const unsigned char *)bufplc;
	const uint16_t *pal = a16_map((void *)asm3);
	unsigned char ch;
	/* ONE spelling of the 0.32 shift, shared by both loops below (Opus
	   review round 1, item 5: an HD arm and its 1x twin must not each
	   write the expression -- that is how they drift apart). */
	int xsh = 32 - th_logx, ysh = 32 - th_logy;

	(void)junk;
	if (!pal) return;

	/* D8: HD translucent floor sprite -- see w16_mhline. */
	if (hd_tiles_resident) {
		int hw2, hh2;
		const unsigned char *hd = hd_get_logs(buf, th_logx, th_logy,
			&hw2, &hh2);
		if (hd) {
			hd_fspr_spans++;
			for (cntup16 >>= 16; cntup16 > 0; cntup16--) {
				ch = hd_texel(hd, hd_idx2(bx >> xsh, bx, xsh),
					hd_idx2(by >> ysh, by, ysh), hw2, hh2);
				if (ch != 255) *pp = blend16(*pp, pal[ch]);
				bx += asm1;
				by += asm2;
				pp++;
			}
			return;
		}
	}

	for (cntup16 >>= 16; cntup16 > 0; cntup16--) {
		ch = buf[((bx >> xsh) << th_logy) + (by >> ysh)];
		if (ch != 255) *pp = blend16(*pp, pal[ch]);
		bx += asm1;
		by += asm2;
		pp++;
	}
}

/*****************************************************************************/
/* Voxels                                                                    */
/*****************************************************************************/

static int slab_bpl;
static uint16_t *slab_pal;

void w16_setupdrawslab(int dabpl, void *pal)
{
	slab_bpl = dabpl;
	slab_pal = a16_map(pal);
}

void w16_drawslab(REG(d0, int dx), REG(d1, unsigned int v), REG(d2, unsigned short dy),
	REG(d3, int vi), REG(a0, void *vptr), REG(a1, void *p))
{
	mag16_barrier();
	uint16_t *pp = P16(p);
	const unsigned char *vp = (const unsigned char *)vptr;
	int x;

	if (!slab_pal) return;
	while (dy > 0) {
		uint16_t c = slab_pal[vp[v >> 16]];
		for (x = 0; x < dx; x++) pp[x] = c;
		pp += slab_bpl;
		v += vi;
		dy--;
	}
}

#endif /* __AMIGA__ */
