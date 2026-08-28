/*
 * magpoly.c -- Maggie 3D polygon backend for Polymost.
 *
 * Why this exists: every span-level measurement of Maggie lands on the same
 * curve. Long spans (floors) win 2.8x, medium ones (walls) break even, short
 * ones (masked walls, sprites) LOSE 2x. That is a fixed setup cost per
 * primitive, not a property of the surfaces -- so the cure is fewer and
 * bigger primitives. Maggie is a polygon rasteriser; we were using it as a
 * span blitter.
 *
 * Polymost already produces exactly what a polygon rasteriser wants. Inside
 * drawpoly() each vertex carries screen x/y plus (u/z, v/z, 1/z) -- the
 * classic perspective-correct plane equations. We hand those straight to
 * magDrawTrianglesUP as a triangle fan.
 *
 * The library API and its LVOs are taken from maggiebench/libbench.c, which
 * exercises this path already; nothing here is guessed.
 */

#include <stdint.h>
#include <string.h>
#include <math.h>		/* sqrt for the analytic fragment length (67) */

#include "compat.h"
#include "build.h"
#include "baselayer.h"
#include "dxt1pack.h"
#include "magpoly.h"
#include "mag16.h"
#include "spanir_math.h"

#ifdef __AMIGA__

#include <exec/types.h>
#include <exec/memory.h>
#include <exec/libraries.h>
#include <proto/exec.h>
#include <proto/dos.h>

/*****************************************************************************/
/* Library binding (LVOs from maggiebench/libbench.c)                        */
/*****************************************************************************/

#define LVO_SetScreenMemory   (-30)
#define LVO_SetTexture        (-36)
#define LVO_SetDrawMode       (-42)
#define LVO_SetWorldMatrix    (-60)
#define LVO_SetViewMatrix     (-66)
#define LVO_SetPerspMatrix    (-72)
#define LVO_DrawTrianglesUP   (-78)
#define LVO_SetVertexBuffer   (-96)
#define LVO_DrawTriangles    (-108)
#define LVO_AllocVertexBuf   (-138)
#define LVO_UploadVertexBuf  (-144)
#define LVO_AllocateTexture  (-174)
#define LVO_UploadTexture    (-180)
#define LVO_Clear            (-246)
#define LVO_BeginScene       (-192)
#define LVO_EndScene         (-198)

#define MAG_DRAWMODE_NORMAL         0x0000
#define MAG_DRAWMODE_AFFINE_MAPPING 0x1000
#define MAG_DRAWMODE_CULL_CCW       0x0010	/* MaggieLibrary include/maggie_flags.h */
#define MAG_TEXFMT_DXT1             0x0000

/* include/maggie_vertex.h: vec3 pos, vec3 normal, {u,v,w}, ULONG colour */
typedef struct {
	float px, py, pz;
	float nx, ny, nz;
	float u, v, w;
	ULONG colour;
} MagVertex;

static struct Library *MaggieBase;

int magpoly_on = 0;
int magwall_on = 0;
static int mp_active = 0;		/* library open and set up (either front end) */
static intptr_t mw_screen;		/* screen memory the library was last told about */
static int mw_sx, mw_sy;
static int mw_mode;			/* DUKEWALLPOLY: 1 draw, 2 maths only, 3 no submit */
static int mw_verbose;		/* DUKEWALLPOLYV: log this many quads, then stop */
static int mw_maxq;			/* DUKEWALLPOLYQ: quads per frame, 0 = no limit */
static int mw_qleft;
static int mw_usebuf;		/* DUKEWALLPOLYBUF: retained vertex buffer path */
static UWORD mw_vbuf = 0xffff;	/* our own small vertex buffer, 0xffff = none */
static int mw_raw;			/* DUKEWALLRAW=1: raw horizontal spans, no library */
/*
 * DUKEWALLRAWCHECK=1: originally the wall pass-B differential judge too
 * (handover section 25); D14's deletion commit removes that half (gone
 * with mw_rawrow, its writer -- DUKEIRCHECK/D9 is its replacement), but
 * magslope_scan's OWN differential judge (ms_do, below) shares this same
 * flag and the magwall_chk_* counters, and stays live and in scope. Kept
 * for that reason -- "the code wins" over the plan's D14 text, which did
 * not know slopes shared this mechanism.
 */
static int mw_rawcheck;

/*
 * DUKEPOLYPROF=1 (handover section 46): measure the polygon architecture
 * WHERE IT ALREADY RENDERS, instead of rebuilding an environment for it.
 * magpoly_drawpoly with DUKEREND=2 DUKEMAGPOLY=1 is the configuration
 * section 13 verified draws a correct image on this machine; five generations
 * of standalone bench produced two hangs and no number, because every one of
 * them had to reinvent init, LVOs and vertex conventions. This needs none of
 * that -- it is a CCC bracket around code that works.
 *
 * Reported per demo pass: triangles/frame, us/triangle end to end, px/triangle
 * (shoelace area of the real polygons), and the split between the texture path
 * (Thellier's bottleneck 2: binds and uploads) and the draw call itself.
 */
static int mw_slopeswap;	/* DUKESLOPESWAP=1: emit slope u/v transposed (A/B) */
/* Fas C PR2 (plan D8): DUKESLOPEIRLEN, IR mode only -- ms_rawrow's initial
   piece-length cap, raw mode keeps the literal 16 (see ms_rawrow). */
static int ms_ir_maxlen = 16;
/*
 * D14 (deletion commit): mw_fast/mw_cont/mw_minseg/mw_fpu/mw_analytic/
 * mw_safe and their diagnostic counters (mwa_*, mwc_*) tuned or measured
 * pass A's segmentation search -- gone with mw_rawrun/mw_rawrow, their
 * only reader.
 */
/*
 * DUKEMAGPOLYSOLO=1: claim the polygons Maggie DECLINES as well, so nothing
 * falls through to the software rasteriser. Diagnostic only. Polymost's
 * fallback writes 8-bit palette indices, and in DUKE16 the frame is RGB565 --
 * so every declined polygon lands as colour noise. Suppressing the fallback
 * turns those areas black instead, which is what tells the two apart.
 */
static int mp_solo;
static long mp_rej_dd, mp_rej_xy, mp_rej_tex, mp_acc;
static int mp_prof;
static unsigned int mpp_cyc_draw, mpp_cyc_tex;
static long mpp_tris, mpp_polys, mpp_px, mpp_texcalls;
static int mw_rawprof = 1;	/* DUKEWALLRAWPROF=0 disables the rawprof: line */
/*
 * D14 (deletion commit): only index [2] (slope) is populated any more --
 * [0]/[1] (wall/sky) were pass-A/B's own instrumentation, gone with
 * mw_rawrun/mw_rawrow. Left at [3][4] rather than reshaped to [4]: the
 * four increment sites inside magslope_scan below already index it as
 * mwp_cyc[2][...], and reshaping is pure risk for a diagnostic array.
 * mwp_b1 (wall-only span-list-event timing) is gone outright -- nothing
 * else ever populated it.
 */
static unsigned int mwp_cyc[3][4];
static long mw_frames;

/* CCC cycle counter, the dukeprof pattern (engine.c:120-128), 99.4 MHz. */
static inline unsigned int mw_ccc(void)
{
	register unsigned int _r __asm__("d0");
	__asm__ __volatile__(".word 0x4e7a,0x0809" : "=d"(_r) : : "memory");
	return _r;
}
int magwall_sky;			/* DUKESKYRAW=1 (needs DUKEWALLRAW): raw path also
							   takes parascan's sky -- see section 24 */

#ifdef DUKEMAGSTATIC
/*
 * SECTION 76: the library linked in, not opened.
 *
 * Every call below used to be `jsr LVO(a6)` into maggie.library's jump table.
 * Section 45 spent four benchmark generations on offsets that were never
 * proven against the INSTALLED library (1.30, May 2025) rather than the fd
 * file in the source tree, and section 75 hung the quad path inside exactly
 * that family -- magAllocateVertexBuffer / magUploadVertexBuffer /
 * magSetVertexBuffer / magDrawTriangles, the four the proven path never
 * touches. Chasing that against a jump table we cannot see is guessing.
 *
 * Linked statically there is no jump table: the linker resolves every call
 * by symbol, and we run exactly the code in ~/GitRepos/MaggieLibrary that we
 * can read. The archive is built with our own toolchain and WITHOUT
 * -mregparm, so the ABI matches this build.
 *
 * The public entry points all carry explicit register annotations, so the
 * boundary convention is pinned per function and matches what the LVO
 * wrappers were doing by hand. magDeleteContext does NOT carry them, which
 * is why nothing here calls it -- the context lives for the process.
 */
extern void   ms_BeginScene(APTR b __asm("a6")) __asm__("_magBeginScene");
extern void   ms_EndScene(APTR b __asm("a6")) __asm__("_magEndScene");
extern void   ms_SetScreenMemory(APTR p __asm("a0"), UWORD x __asm("d0"),
	UWORD y __asm("d1"), APTR b __asm("a6")) __asm__("_magSetScreenMemory");
extern void   ms_SetDrawMode(UWORD m __asm("d0"), APTR b __asm("a6"))
	__asm__("_magSetDrawMode");
extern void   ms_SetTexture(UWORD u __asm("d0"), UWORD t __asm("d1"),
	APTR b __asm("a6")) __asm__("_magSetTexture");
extern void   ms_SetWorldMatrix(APTR m __asm("a0"), APTR b __asm("a6"))
	__asm__("_magSetWorldMatrix");
extern void   ms_SetViewMatrix(APTR m __asm("a0"), APTR b __asm("a6"))
	__asm__("_magSetViewMatrix");
extern void   ms_SetPerspectiveMatrix(APTR m __asm("a0"), APTR b __asm("a6"))
	__asm__("_magSetPerspectiveMatrix");
extern UWORD  ms_AllocateTexture(UWORD sz __asm("d0"), APTR b __asm("a6"))
	__asm__("_magAllocateTexture");
extern void   ms_UploadTexture(UWORD t __asm("d0"), UWORD mip __asm("d1"),
	APTR d __asm("a0"), UWORD f __asm("d2"), APTR b __asm("a6"))
	__asm__("_magUploadTexture");
extern void   ms_DrawTrianglesUP(APTR v __asm("a0"), UWORD n __asm("d0"),
	APTR b __asm("a6")) __asm__("_magDrawTrianglesUP");
extern UWORD  ms_AllocateVertexBuffer(UWORD n __asm("d0"), APTR b __asm("a6"))
	__asm__("_magAllocateVertexBuffer");
extern void   ms_UploadVertexBuffer(UWORD vb __asm("d0"), APTR v __asm("a0"),
	UWORD sv __asm("d1"), UWORD n __asm("d2"), APTR b __asm("a6"))
	__asm__("_magUploadVertexBuffer");
extern void   ms_SetVertexBuffer(UWORD vb __asm("d0"), APTR b __asm("a6"))
	__asm__("_magSetVertexBuffer");
extern void   ms_DrawTriangles(UWORD sv __asm("d0"), UWORD n __asm("d1"),
	APTR b __asm("a6")) __asm__("_magDrawTriangles");
/* No asm label: an ordinary declaration gets the _ prefix automatically. */
extern struct Library *magCreateContext(void);

#define MAGCALL(f, ...) ms_##f(__VA_ARGS__, (APTR)MaggieBase)
#endif

static void magBeginScene(void)
{
#ifdef DUKEMAGSTATIC
	ms_BeginScene((APTR)MaggieBase);
	return;
#else
	register struct Library *a6 __asm("a6") = MaggieBase;
	__asm __volatile ("jsr %c1(%%a6)" : : "r"(a6), "i"(LVO_BeginScene)
		: "d0","d1","a0","a1","cc","fp0","memory");
#endif
}

static void magEndScene(void)
{
#ifdef DUKEMAGSTATIC
	ms_EndScene((APTR)MaggieBase);
	return;
#else
	register struct Library *a6 __asm("a6") = MaggieBase;
	__asm __volatile ("jsr %c1(%%a6)" : : "r"(a6), "i"(LVO_EndScene)
		: "d0","d1","a0","a1","cc","fp0","memory");
#endif
}

static void magSetScreenMemory(APTR pixels, UWORD xres, UWORD yres)
{
#ifdef DUKEMAGSTATIC
	ms_SetScreenMemory(pixels, xres, yres, (APTR)MaggieBase);
	return;
#else
	register struct Library *a6 __asm("a6") = MaggieBase;
	register APTR  a0 __asm("a0") = pixels;
	register ULONG d0 __asm("d0") = xres;
	register ULONG d1 __asm("d1") = yres;
	__asm __volatile ("jsr %c4(%%a6)"
		: : "r"(a6), "r"(a0), "r"(d0), "r"(d1), "i"(LVO_SetScreenMemory)
		: "a1","cc","fp0","memory");
#endif
}

static void magSetDrawMode(UWORD mode)
{
#ifdef DUKEMAGSTATIC
	ms_SetDrawMode(mode, (APTR)MaggieBase);
	return;
#else
	register struct Library *a6 __asm("a6") = MaggieBase;
	register ULONG d0 __asm("d0") = mode;
	__asm __volatile ("jsr %c2(%%a6)" : : "r"(a6), "r"(d0), "i"(LVO_SetDrawMode)
		: "d1","a0","a1","cc","fp0","memory");
#endif
}

static void magSetTexture(UWORD unit, UWORD txtr)
{
#ifdef DUKEMAGSTATIC
	ms_SetTexture(unit, txtr, (APTR)MaggieBase);
	return;
#else
	register struct Library *a6 __asm("a6") = MaggieBase;
	register ULONG d0 __asm("d0") = unit;
	register ULONG d1 __asm("d1") = txtr;
	__asm __volatile ("jsr %c3(%%a6)" : : "r"(a6), "r"(d0), "r"(d1), "i"(LVO_SetTexture)
		: "a0","a1","cc","fp0","memory");
#endif
}

static void magSetMatrix(int lvo, float *m)
{
#ifdef DUKEMAGSTATIC
	if (lvo == LVO_SetWorldMatrix)      ms_SetWorldMatrix((APTR)m, (APTR)MaggieBase);
	else if (lvo == LVO_SetViewMatrix)  ms_SetViewMatrix((APTR)m, (APTR)MaggieBase);
	else                                ms_SetPerspectiveMatrix((APTR)m, (APTR)MaggieBase);
	return;
#else
	register struct Library *a6 __asm("a6") = MaggieBase;
	register APTR a0 __asm("a0") = (APTR)m;
	__asm __volatile ("jsr %c2(%%a6)" : : "r"(a6), "r"(a0), "i"(lvo)
		: "d0","d1","a1","cc","fp0","memory");
#endif
}

static UWORD magAllocateTexture(UWORD size)
{
#ifdef DUKEMAGSTATIC
	return ms_AllocateTexture(size, (APTR)MaggieBase);
#else
	register struct Library *a6 __asm("a6") = MaggieBase;
	register ULONG d0 __asm("d0") = size;
	__asm __volatile ("jsr %c2(%%a6)" : "+r"(d0) : "r"(a6), "i"(LVO_AllocateTexture)
		: "d1","a0","a1","cc","fp0","memory");
	return (UWORD)d0;
#endif
}

static void magUploadTexture(UWORD txtr, UWORD mip, APTR data, UWORD format)
{
#ifdef DUKEMAGSTATIC
	ms_UploadTexture(txtr, mip, data, format, (APTR)MaggieBase);
	return;
#else
	register struct Library *a6 __asm("a6") = MaggieBase;
	register ULONG d0 __asm("d0") = txtr;
	register ULONG d1 __asm("d1") = mip;
	register APTR  a0 __asm("a0") = data;
	register ULONG d2 __asm("d2") = format;
	__asm __volatile ("jsr %c5(%%a6)"
		: : "r"(a6), "r"(d0), "r"(d1), "r"(a0), "r"(d2), "i"(LVO_UploadTexture)
		: "a1","cc","fp0","memory");
#endif
}

static void magDrawTrianglesUP(MagVertex *vtx, UWORD nVerts)
{
#ifdef DUKEMAGSTATIC
	ms_DrawTrianglesUP((APTR)vtx, nVerts, (APTR)MaggieBase);
	return;
#else
	register struct Library *a6 __asm("a6") = MaggieBase;
	register APTR  a0 __asm("a0") = (APTR)vtx;
	register ULONG d0 __asm("d0") = nVerts;
	__asm __volatile ("jsr %c3(%%a6)"
		: : "r"(a6), "r"(a0), "r"(d0), "i"(LVO_DrawTrianglesUP)
		: "d1","a1","cc","fp0","fp1","memory");
#endif
}

/*
 * The retained-buffer path (DUKEWALLPOLYBUF=1). Signatures verified against
 * the library source, not guessed:
 *
 *   magAllocateVertexBuffer  REG(d0 nVerts) -> UWORD in d0
 *                            (maggie_funcs.c:149, fd: (nVerts)(d0), LVO -138)
 *   magUploadVertexBuffer    REG(d0 vBuffer, a0 vtx, d1 startVtx, d2 nVerts)
 *                            (maggie_funcs.c:336, fd: (d0,a0,d1,d2), LVO -144)
 *   magSetVertexBuffer       REG(d0 vBuffer)
 *                            (maggie_funcs.c:99,  fd: (d0),          LVO -96)
 *   magDrawTriangles         REG(d0 startVtx, d1 nVerts)
 *                            (maggie_draw.c:427,  fd: (d0,d1),       LVO -108)
 *
 * All four LVOs sit inside the -246 range this project has exercised against
 * the installed library (libbench). d2 is callee-saved through the library
 * (compiled C + movem in the raster), so it is a plain input. The caller-saved
 * inputs are "+r" so GCC does not assume they survive; the draw call clobbers
 * fp0/fp1 via the library's compiled C and DrawLineAsm's register arguments.
 */
static UWORD magAllocateVertexBuffer(UWORD nVerts)
{
#ifdef DUKEMAGSTATIC
	return ms_AllocateVertexBuffer(nVerts, (APTR)MaggieBase);
#else
	register struct Library *a6 __asm("a6") = MaggieBase;
	register ULONG d0 __asm("d0") = nVerts;
	__asm __volatile ("jsr %c2(%%a6)"
		: "+r"(d0) : "r"(a6), "i"(LVO_AllocVertexBuf)
		: "d1","a0","a1","cc","fp0","memory");
	return (UWORD)d0;
#endif
}

static void magUploadVertexBuffer(UWORD vBuffer, MagVertex *vtx, UWORD startVtx, UWORD nVerts)
{
#ifdef DUKEMAGSTATIC
	ms_UploadVertexBuffer(vBuffer, (APTR)vtx, startVtx, nVerts, (APTR)MaggieBase);
	return;
#else
	register struct Library *a6 __asm("a6") = MaggieBase;
	register ULONG d0 __asm("d0") = vBuffer;
	register APTR  a0 __asm("a0") = (APTR)vtx;
	register ULONG d1 __asm("d1") = startVtx;
	register ULONG d2 __asm("d2") = nVerts;
	__asm __volatile ("jsr %c5(%%a6)"
		: "+r"(d0), "+r"(a0), "+r"(d1)
		: "r"(a6), "r"(d2), "i"(LVO_UploadVertexBuf)
		: "a1","cc","fp0","fp1","memory");
#endif
}

static void magSetVertexBuffer(UWORD vBuffer)
{
#ifdef DUKEMAGSTATIC
	ms_SetVertexBuffer(vBuffer, (APTR)MaggieBase);
	return;
#else
	register struct Library *a6 __asm("a6") = MaggieBase;
	register ULONG d0 __asm("d0") = vBuffer;
	__asm __volatile ("jsr %c2(%%a6)"
		: "+r"(d0) : "r"(a6), "i"(LVO_SetVertexBuffer)
		: "d1","a0","a1","cc","fp0","memory");
#endif
}

static void magDrawTriangles(UWORD startVtx, UWORD nVerts)
{
#ifdef DUKEMAGSTATIC
	ms_DrawTriangles(startVtx, nVerts, (APTR)MaggieBase);
	return;
#else
	register struct Library *a6 __asm("a6") = MaggieBase;
	register ULONG d0 __asm("d0") = startVtx;
	register ULONG d1 __asm("d1") = nVerts;
	__asm __volatile ("jsr %c3(%%a6)"
		: "+r"(d0), "+r"(d1) : "r"(a6), "i"(LVO_DrawTriangles)
		: "a0","a1","cc","fp0","fp1","memory");
#endif
}

/*****************************************************************************/
/* Texture cache: picnum -> Maggie handle                                    */
/*****************************************************************************/

/*
 * Maggie textures are square and power of two (TEXMIP, 32..1024 --
 * docs/apollo/maggie3d-registers.md §2.6), so a Build tile has to be
 * repacked. The tile is column-major; the sheet is row-major and the tile
 * repeats into it, which also gives free wrapping.
 */
#define MP_HASHSZ 1024
/*
 * `used` is separate from `txtr` because 0 is a VALID handle -- the library
 * signals failure with 0xFFFF. Testing !txtr as "free slot" would re-create
 * texture 0 on every lookup and leak a handle each time.
 */
static struct { int picnum; int pal; int masked; UWORD txtr; int log2s; int used; } mptab[MP_HASHSZ];
/* The library's texture memory is finite and we never free; bound it. */
#define MP_MAXTEX 192
static int mp_ntex;
static int mp_full;
static int mp_verbose;
static int mp_affine;		/* DUKEMAGPOLYAFF=1 goes back to affine mapping */
static int mp_maxlog2 = 10;	/* DUKEMAGPOLYMAX caps texture size for bisecting */
static long mp_built;
static int mp_null;

static UWORD mp_texture(int picnum, int pal, int masked, int *log2out)
{
	unsigned int h;
	int probes, w, hgt, s, log2s, x, y;
	unsigned char *img;
	unsigned char *dxt1;
	UWORD txtr;

	h = ((unsigned int)((picnum * 8 + pal) * 2 + masked) * 2654435761u)
		& (MP_HASHSZ - 1);
	for (probes = 0; probes < 32; probes++, h = (h + 1) & (MP_HASHSZ - 1)) {
		if (!mptab[h].used) break;
		if (mptab[h].picnum == picnum && mptab[h].pal == pal
		 && mptab[h].masked == masked) {
			if (mptab[h].txtr == 0xFFFF) return 0xFFFF;	/* remembered no */
			*log2out = mptab[h].log2s;
			return mptab[h].txtr;
		}
	}
	if (probes == 32 || mp_full) return 0xFFFF;

	w = tilesizx[picnum]; hgt = tilesizy[picnum];
	if (w < 1 || hgt < 1 || w > 1024 || hgt > 1024 || !waloff[picnum]
	 || mp_ntex >= MP_MAXTEX) {
		mptab[h].used = 1; mptab[h].picnum = picnum;
		mptab[h].pal = pal; mptab[h].masked = masked; mptab[h].txtr = 0xFFFF;
		return 0xFFFF;
	}

	s = 32;
	while (s < w || s < hgt) s <<= 1;
	log2s = 0; while ((1 << log2s) < s) log2s++;
	if (log2s > mp_maxlog2) {	/* decline, do not guess */
		mptab[h].used = 1; mptab[h].picnum = picnum;
		mptab[h].pal = pal; mptab[h].masked = masked; mptab[h].txtr = 0xFFFF;
		return 0xFFFF;
	}

	img = (unsigned char *)Bmalloc((ULONG)s * s);
	if (!img) { mp_full = 1; return 0xFFFF; }
	{
		const unsigned char *tile = (const unsigned char *)waloff[picnum];
		for (y = 0; y < s; y++) {
			unsigned char *row = img + (ULONG)y * s;
			int ty = y % hgt;
			for (x = 0; x < s; x++)
				row[x] = tile[(ULONG)(x % w) * hgt + ty];
		}
	}

	dxt1 = (unsigned char *)Bmalloc((ULONG)(s / 4) * (s / 4) * 8);
	if (!dxt1) { Bfree(img); mp_full = 1; return 0xFFFF; }
	{
		static uint8_t rgb[768];
		int i;
		const unsigned char *pl = palookup[pal] ? palookup[pal] : palookup[0];
		for (i = 0; i < 256; i++) {
			int c = pl ? pl[i] : i;
			rgb[i*3+0] = curpalettefaded[c].r;
			rgb[i*3+1] = curpalettefaded[c].g;
			rgb[i*3+2] = curpalettefaded[c].b;
		}
		/*
		 * masked: 255 stays transparent -- masked walls and sprites rely on
		 * it, and DXT1's 3-colour mode IS the hardware's transparency
		 * (Gunnar). SOLID surfaces must NOT key it: wallscan's walls are
		 * opaque, and keying 255 there leaves those texels unwritten so the
		 * previous frame shows through (mag16.c hit exactly that).
		 */
		dxt1_encode(dxt1, img, s, rgb, masked ? 255 : -1);
	}
	Bfree(img);

	if (mp_verbose)
		buildprintf("magpoly: tile %d (%dx%d) -> sheet %d, alloc log2 %d\n",
			picnum, w, hgt, s, log2s);

	txtr = magAllocateTexture((UWORD)log2s);
	if (mp_verbose)
		buildprintf("magpoly:   handle %u\n", (unsigned)txtr);
	if (txtr == 0xFFFF) { Bfree(dxt1); mp_full = 1; return 0xFFFF; }

	magUploadTexture(txtr, (UWORD)log2s, (APTR)dxt1, MAG_TEXFMT_DXT1);
	if (mp_verbose)
		buildprintf("magpoly:   uploaded, freeing source\n");
	/*
	 * Safe to free: magAllocateTexture allocates the texture itself
	 * (maggie_texture.c:139-148 allocates size+32 and aligns the base), so
	 * UploadTexture copies into the library's own buffer. Documented in
	 * tasks/handover-maggie-span-bench.md 2.2.
	 */
	Bfree(dxt1);
	mp_built++;
	if (mp_verbose)
		buildprintf("magpoly:   freed ok (%ld built)\n", mp_built);

	mptab[h].used = 1;
	mptab[h].picnum = picnum;
	mptab[h].pal = pal;
	mptab[h].masked = masked;
	mptab[h].txtr = txtr;
	mptab[h].log2s = log2s;
	mp_ntex++;
	*log2out = log2s;
	return txtr;
}

/*****************************************************************************/
/* Lifecycle                                                                 */
/*****************************************************************************/

static float m_world[16], m_view[16], m_persp[16];

static void identity(float *m)
{
	int i;
	for (i = 0; i < 16; i++) m[i] = 0.0f;
	m[0] = m[5] = m[10] = m[15] = 1.0f;
}

int magpoly_init(void *screen16, int xres, int yres)
{
	char v[8], pv[8];
	int wantpoly = 0, wantwall = 0;

	magpoly_on = 0;
	magwall_on = 0;
	mp_active = 0;
	pv[0] = '0'; pv[1] = 0;
	if (GetVar((STRPTR)"DUKEMAGPOLY", pv, sizeof(pv), 0) > 0 && pv[0] != '0')
		wantpoly = 1;
	if (GetVar((STRPTR)"DUKEWALLPOLY", v, sizeof(v), 0) > 0 && v[0] != '0') {
		wantwall = 1;
		mw_mode = atoi(v);
		/*
		 * THIS CLAMP ONCE SAID "> 3" AND SILENTLY TURNED MODE 4 INTO MODE 1.
		 * The 2026-08-18 "fixed quad" run (duke3d.wq1) therefore never ran the
		 * fixed quad at all -- it was another full mode-1 run, and every
		 * conclusion drawn from it was void. Keep this bound equal to the
		 * highest mode magwall_scan implements.
		 */
		if (mw_mode < 1 || mw_mode > 4) mw_mode = 1;
	}
	if (GetVar((STRPTR)"DUKEWALLPOLYV", v, sizeof(v), 0) > 0)
		mw_verbose = atoi(v);
	/*
	 * DUKEWALLPOLYQ caps how many quads a frame may reach the hardware; the
	 * rest of the walls fall back to spans. At 1 it asks the smallest possible
	 * question -- does ONE polygon through this library, from this renderer,
	 * survive -- with the picture otherwise intact to look at.
	 */
	if (GetVar((STRPTR)"DUKEWALLPOLYQ", v, sizeof(v), 0) > 0)
		mw_maxq = atoi(v);
	/*
	 * DUKEWALLPOLYBUF=1: submit through a retained 576-vertex buffer we
	 * allocate ourselves (magAllocateVertexBuffer REPORTS failure; the UP
	 * path's internal 65535-vertex buffer is a 4.39MB unchecked AllocMem --
	 * maggie_funcs.c:8-43 -- whose NULL path scribbles low memory, AbsExecBase
	 * included). Default off; the UP path stays byte-for-byte untouched.
	 */
	mw_usebuf = 0;
	mw_vbuf = 0xffff;
	if (GetVar((STRPTR)"DUKEWALLPOLYBUF", v, sizeof(v), 0) > 0 && v[0] != '0')
		mw_usebuf = 1;
	/*
	 * DUKEWALLRAW=1: walls as raw horizontal Maggie spans through mag16's
	 * batch -- handover section 20.4, no maggie.library anywhere in the path.
	 */
	mw_raw = 1;			/* production default; DUKEWALLRAW=0 falls back */
	if (GetVar((STRPTR)"DUKEWALLRAW", v, sizeof(v), 0) > 0 && v[0] == '0')
		mw_raw = 0;
	/*
	 * D14 (deletion commit): DUKEWALLRAWERR/DUKEWALLRAWCONT/
	 * DUKEWALLRAWMINSEG/DUKEWALLRAWFPU/DUKEWALLRAWANALYTIC/
	 * DUKEWALLRAWSAFE/DUKEWALLRAWFAST and mw_recip[] (the pass-A
	 * segment-fit reciprocal table) are gone with pass A/B, their only
	 * reader. DUKEWALLRAWCHECK/mw_rawprof/DUKEWALLRAWPROF stay below --
	 * the slope raw path (magslope_scan) still reads both for its own
	 * differential judge and C-bracket instrumentation.
	 */
	mw_rawcheck = 0;
	if (GetVar((STRPTR)"DUKEWALLRAWCHECK", v, sizeof(v), 0) > 0 && v[0] != '0')
		mw_rawcheck = 1;
	magwall_sky = mw_raw;	/* sky rides on the raw machinery; default on */
	if (GetVar((STRPTR)"DUKESKYRAW", v, sizeof(v), 0) > 0 && v[0] == '0')
		magwall_sky = 0;
	mw_rawprof = 0;		/* opt-in instrument; DUKEWALLRAWPROF=1 enables */
	if (GetVar((STRPTR)"DUKEWALLRAWPROF", v, sizeof(v), 0) > 0 && v[0] != '0')
		mw_rawprof = 1;
	mp_prof = 0;
	if (GetVar((STRPTR)"DUKEPOLYPROF", v, sizeof(v), 0) > 0 && v[0] != '0')
		mp_prof = 1;
	mp_solo = 0;
	if (GetVar((STRPTR)"DUKEMAGPOLYSOLO", v, sizeof(v), 0) > 0 && v[0] != '0')
		mp_solo = 1;
	/* DUKESLOPERAW (section 33): default OFF until the differential has
	   judged it. Independent of DUKEWALLRAW -- it shares only mag16. */
	magslope_on = 0;
	if (GetVar((STRPTR)"DUKESLOPERAW", v, sizeof(v), 0) > 0 && v[0] != '0')
		magslope_on = 1;
	mw_slopeswap = 0;
	if (GetVar((STRPTR)"DUKESLOPESWAP", v, sizeof(v), 0) > 0 && v[0] != '0')
		mw_slopeswap = 1;
	/*
	 * Fas C PR2 (plan D8): DUKESLOPEIRLEN, IR mode only -- value-parsed
	 * (not opt-out: existence alone must not change the cap), clamped to
	 * [4, 256]. The fine-halving verification (ms_rawrow) stays active
	 * regardless of the cap, so a larger cap is error-bounded by the same
	 * interior-texel test; this is the hardware session's lever for
	 * pushing the IR feed cost down (plan section 0). Raw mode (D5) keeps
	 * the literal 16 unconditionally -- see ms_rawrow.
	 */
	ms_ir_maxlen = 16;
	if (GetVar((STRPTR)"DUKESLOPEIRLEN", v, sizeof(v), 0) > 0) {
		int n = atoi(v);
		if (n < 4) n = 4;
		if (n > 256) n = 256;
		ms_ir_maxlen = n;
	}
	if (!wantpoly && !wantwall && !mw_raw && !magslope_on)
		return 0;

	/*
	 * Raw-only: no OpenLibrary, no scene, no semaphore, no FPCR -- the
	 * entire library half of this file stays cold. mp_active stays 0, so
	 * magpoly_beginframe/endframe are no-ops; completion is mag16_barrier's
	 * job exactly as for every other mag16 span.
	 */
	if (mw_raw && !wantpoly && !wantwall) {
		magwall_on = 1;
		buildprintf("magwall: RAW wall path on (no maggie.library), "
			"screen %dx%d\n", xres, yres);
		return 1;
	}
	/*
	 * DUKEMAGPOLY=2 is the null rasteriser: every polygon is accepted and
	 * nothing is drawn. The frame time that remains IS Polymost's front end
	 * -- transform, clipping, visibility, per-polygon setup -- which is the
	 * ceiling no rasteriser can lift. Cheaper and sharper than instrumenting
	 * across translation units.
	 */
	mp_null = (pv[0] == '2');

	/*
	 * Memory state before the library is ever touched. The first UP draw
	 * needs a 4,390,877-byte CONTIGUOUS block; if "largest" is below that
	 * here, hypothesis 1 of handover section 16 is live.
	 */
	buildprintf("magwall: availmem largest %lu (chip largest %lu)\n",
		(unsigned long)AvailMem(MEMF_LARGEST),
		(unsigned long)AvailMem(MEMF_CHIP | MEMF_LARGEST));

#ifdef DUKEMAGSTATIC
	/* No OpenLibrary and therefore no jump table. magDeleteContext is
	   deliberately never called: it is the one entry point without register
	   annotations in the static header, so its convention is the compiler's
	   default and would not match this build. The context lives for the
	   process, which ends anyway. */
	MaggieBase = magCreateContext();
#else
	MaggieBase = OpenLibrary((STRPTR)"maggie.library", 0);
#endif
	if (!MaggieBase) {
		buildprintf("magpoly: maggie.library did not open\n");
		if (mw_raw) {	/* the raw wall path does not need it */
			magwall_on = 1;
			buildprintf("magwall: RAW wall path on (no maggie.library)\n");
			return 1;
		}
		return 0;
	}

	if (GetVar((STRPTR)"DUKEMAGPOLYV", v, sizeof(v), 0) > 0 && v[0] != '0')
		mp_verbose = 1;
	if (GetVar((STRPTR)"DUKEMAGPOLYMAX", v, sizeof(v), 0) > 0) {
		mp_maxlog2 = atoi(v);
		if (mp_maxlog2 < 5) mp_maxlog2 = 5;
	}
	buildprintf("magpoly: max texture log2 %d, verbose %d\n", mp_maxlog2, mp_verbose);

	if (GetVar((STRPTR)"DUKEMAGPOLYAFF", v, sizeof(v), 0) > 0 && v[0] != '0')
		mp_affine = 1;

	identity(m_world); identity(m_view); identity(m_persp);
	/*
	 * PERSPECTIVE IS THE DEFAULT MODE, and this was never a question that
	 * needed asking. MaggieLibrary_API.md on magSetDrawMode:
	 *   "MAG_DRAWMODE_AFFINE_MAPPING -- Turns off perspective correct
	 *    textures. This runs a lot faster for smaller triangles."
	 * and maggie_draw.c:103 picks DrawLineAffineAsm only when that flag is
	 * set. So the library corrects perspective unless told not to.
	 *
	 * To use it the vertex has to reach the rasteriser with w = z, and with
	 * identity matrices it cannot: vec3_tformh passes w = 1.0, so an identity
	 * matrix yields pos.w = 1 and every vertex looks equidistant. Hence a
	 * projection matrix that puts z into w:
	 *
	 *   res.x = pos.x ; res.y = pos.y ; res.z = 0.5*pos.z ; res.w = pos.z
	 *
	 * We then feed pos = (ndcx*z, ndcy*z, z). The library divides by w, so
	 * x,y land back on the ndc we wanted, and u,v are divided by z as
	 * perspective-correct setup requires (maggie_draw.c:206-224).
	 *
	 * res.z = 0.5*res.w rather than res.w is deliberate: ClipCode
	 * (maggie_clip.c:34) sets the far bit on `w <= z`, so z == w would clip
	 * EVERY vertex out and draw nothing. Half-way through the frustum is
	 * always inside, and depth is unused here anyway -- Build's classic
	 * visibility draws at ~1.0x overdraw, so there is nothing for a depth
	 * buffer to do.
	 */
	if (!mp_affine) {
		m_persp[10] = 0.5f;	/* res.z = 0.5 * pos.z */
		m_persp[11] = 1.0f;	/* res.w = pos.z       */
		m_persp[15] = 0.0f;
	}
	magSetScreenMemory((APTR)screen16, (UWORD)xres, (UWORD)yres);
	mw_screen = (intptr_t)screen16;
	mw_sx = xres; mw_sy = yres;
	/*
	 * CULL_CCW is the other half of section 64's y fix. Unflipping y
	 * reverses every triangle's screen-space winding, so the library's
	 * default clockwise cull rejected the whole scene -- a grey screen,
	 * which is exactly what the first attempt produced. Orientation and
	 * winding are one change, not two.
	 */
	magSetDrawMode((mp_affine ? MAG_DRAWMODE_AFFINE_MAPPING
				 : MAG_DRAWMODE_NORMAL) | MAG_DRAWMODE_CULL_CCW);
	magSetWorldMatrixWrap(m_world);
	magSetMatrix(LVO_SetViewMatrix, m_view);
	magSetMatrix(LVO_SetPerspMatrix, m_persp);

	/*
	 * The retained buffer is exactly one flush deep (MW_MAXQUAD * 6 = 576
	 * vertices), allocated once and never freed -- the library's buffers are
	 * global and outlive the caller by design (maggie_internal.h:420).
	 * 0xffff is the library's failure signal; on failure we say so in the log
	 * and run on the unchanged UP path rather than silently changing route.
	 */
	if (mw_usebuf) {
		mw_vbuf = magAllocateVertexBuffer(576);
		if (mw_vbuf == 0xffff) {
			buildprintf("magwall: vertex buffer alloc FAILED, falling back to UP path\n");
			mw_usebuf = 0;
		} else {
			buildprintf("magwall: retained vertex buffer %u (576 verts)\n",
				(unsigned)mw_vbuf);
		}
	}

	mp_active = 1;
	magpoly_on = wantpoly;
	magwall_on = wantwall;
	buildprintf("magpoly: backend on, screen %dx%d%s (wallpoly mode %d)\n",
		xres, yres,
		mp_null ? " (NULL RASTERISER -- measuring the front end)" : "",
		wantwall ? mw_mode : 0);
	return 1;
}

void magSetWorldMatrixWrap(float *m) { magSetMatrix(LVO_SetWorldMatrix, m); }

void magpoly_shutdown(void)
{
	int i;

	if (MaggieBase) { CloseLibrary(MaggieBase); MaggieBase = NULL; }
	for (i = 0; i < MP_HASHSZ; i++) {
		mptab[i].picnum = 0; mptab[i].pal = 0; mptab[i].masked = 0;
		mptab[i].txtr = 0; mptab[i].used = 0;
	}
	mp_full = 0; mp_ntex = 0;
	magpoly_on = 0;
	magwall_on = 0;
	mp_active = 0;
}

void magpoly_beginframe(void)
{
	mw_frames++;
	mw_qleft = mw_maxq;
	if (mp_active) {
		/*
		 * SECTION 71. depthDest is a DANGLING POINTER on the library path,
		 * and this is the difference between the two paths that matches
		 * the hang statistics exactly.
		 *
		 * Our own raw path sets it on every batch (mag16.c:620,
		 * "z off; never dangling") because Z is disabled but the register
		 * still has to point somewhere. The LIBRARY only ever writes
		 * depthDest from the two depth-enabled rasterisers
		 * (raster/raster_affine_depth.inc:72,
		 * raster/raster_perspective16_depth.inc:49). With the depth buffer
		 * off -- which is our configuration -- it never writes it at all.
		 *
		 * And with DUKEWALLRAW=0 the raw path's batch_open() never runs
		 * either, so on the polygon configuration NOBODY writes depthDest.
		 * On a fresh boot that register holds whatever the hardware came
		 * up with. Registers are write-only and persist, so the value is
		 * both unknown and different every boot -- which is what a ~50%
		 * hang rate that survives every code change looks like.
		 *
		 * Costs one register write per frame. Whether Maggie actually
		 * writes Z with the mode bit clear is the one thing we cannot
		 * read out of the documentation; pointing it at 4 KB of our own
		 * memory is correct either way.
		 */
		extern void *mag16_scratch(void);
		void *sc = mag16_scratch();
		/* depthDest is offset 8 in the DFF250 block; MWMAG's struct is
		   declared further down this file, so address it directly. */
		if (sc) *(volatile APTR *)0xDFF258 = (APTR)sc;
		magBeginScene();
	}
}
void magpoly_endframe(void)   { if (mp_active) magEndScene(); }

/*****************************************************************************/
/* The polygon                                                               */
/*****************************************************************************/

static MagVertex vbuf[3 * 16];

/*
 * THREE CONVENTIONS THAT ARE COIN FLIPS UNTIL SEEN ON SCREEN. None of them
 * crashes; each has a distinct signature, so one run should identify them:
 *
 *   1. Winding. libbench notes culling is always on (cullSign is never zero),
 *      so if our fan winds the wrong way EVERY polygon is culled and the view
 *      is empty. Symptom: black 3D view, HUD fine. Fix: swap idx[1]/idx[2].
 *   2. NDC y direction. If y is down-positive the world renders upside down.
 *      Symptom: mirrored view. Fix: drop the 1.0 - in sy.
 *   3. u/v scale. If the library wants texel counts rather than 0..1, the
 *      textures come out tiny and repeated. Symptom: correct geometry,
 *      wrong texture scale. Fix: drop the isx/isy divide.
 *
 * ORDERING: we only EndScene at showframe, but Duke draws its HUD and menus
 * with the CPU after the world. Those CPU writes can race the queued polygons
 * exactly like the mag16 span backend did. Expect artefacts around the HUD
 * until EndScene moves to the end of the world render.
 *
 * px/py are screen pixels; uu/vv/dd are Polymost's plane equations, so the
 * real texel is (uu/dd, vv/dd). With identity matrices the library takes
 * positions in normalised device coordinates, and u/v are divided by w --
 * so handing it u=uu/tsizx, v=vv/tsizy, w=dd asks the hardware to do the
 * perspective divide Polymost would otherwise do per span.
 */
int magpoly_drawpoly(const double *px, const double *py, const double *dd,
	const double *uu, const double *vv, int n, int picnum, int pal, int shade)
{
	int i, nv, log2s = 0;
	UWORD txtr;
	float sx, sy, tu, tv, lit;

	if (!magpoly_on || n < 3 || n > 16) return 0;

	/*
	 * Reject the polygon outright unless every vertex is safe to divide by.
	 * dd is 1/z, so a vertex at or behind the near plane makes 1/dd blow up,
	 * and feeding a non-finite coordinate to the library's triangle setup
	 * HUNG the machine (grey screen, Break would not bite). polymost.c uses
	 * SCISDIST = 1.0 as its own close-plane guard for exactly this reason;
	 * dd is already scaled by ghalfx/oz, so guard the reciprocal instead of
	 * guessing an equivalent in dd's units.
	 */
	/*
	 * Section 65. The old bounds here were 1e5 on px/py and 1e6 on dd, which
	 * are not bounds at all: with z = 1/dd up to 1e6 and ndc up to ~300, the
	 * vertex handed to the library could reach 3e8. Finite, so the NaN-safe
	 * test passed, but far outside anything its clipper and edge walker were
	 * built for -- and section 45 already recorded that bad vertex values
	 * HANG this machine (grey screen, Break will not bite). Three Polymost
	 * runs hung today; the raw span path ran fifteen times and never did.
	 *
	 * Polymost has already clipped the polygon to the viewport before it
	 * calls us, so a legitimate vertex is within a small multiple of the
	 * screen. Anything past that is a degenerate case, and the software
	 * rasteriser below is the right place for it.
	 */
	{
		/*
		 * Section 65 REVISED. The first version of this tightened dd to
		 * 1e-4..1e4 -- a hundredfold on both ends -- on the reasoning that
		 * the old 1e-6..1e6 was "not a bound at all". It was a GUESS at a
		 * quantity whose scale had never been measured, and it declined
		 * essentially every polygon: with DUKEMAGPOLYSOLO=1, which stops
		 * declined polygons falling through to the software rasteriser,
		 * the screen went black. dd keeps its original range.
		 *
		 * The px/py tightening does stand on evidence: Polymost clips the
		 * polygon to the viewport before calling us, so a legitimate
		 * vertex is within a small multiple of the screen, and 1e5 on a
		 * 640-pixel screen bounds nothing.
		 *
		 * The counters exist so the next question about declines is
		 * answered by reading a number instead of reasoning about one.
		 */
		const double pxlim = 8.0 * (double)xdim;
		const double pylim = 8.0 * (double)ydim;

		for (i = 0; i < n; i++) {
			double d = dd[i];
			if (!(d > 1e-6) || !(d < 1e6)) { mp_rej_dd++; return mp_solo; }
			if (!(px[i] > -pxlim && px[i] < pxlim)) { mp_rej_xy++; return mp_solo; }
			if (!(py[i] > -pylim && py[i] < pylim)) { mp_rej_xy++; return mp_solo; }
		}
	}

	mp_acc++;
	if (mp_null) return 1;		/* accepted, deliberately not drawn */

	/* Polymost hands over masked walls and sprites too, so key index 255. */
	if (mp_prof) {
		unsigned int t0 = mw_ccc();
		txtr = mp_texture(picnum, pal, 1, &log2s);
		if (txtr == 0xFFFF) { mpp_cyc_tex += mw_ccc() - t0; mp_rej_tex++; return mp_solo; }
		magSetTexture(0, txtr);
		mpp_cyc_tex += mw_ccc() - t0;
		mpp_texcalls++;
	} else {
		txtr = mp_texture(picnum, pal, 1, &log2s);
		if (txtr == 0xFFFF) { mp_rej_tex++; return mp_solo; }
		magSetTexture(0, txtr);
	}

	/* Build's shade is a table index; Maggie's light is a scalar. This is
	   the lighting-model change the span-bench handover flagged as a visual
	   decision, approximated here as a linear ramp. */
	lit = 1.0f - (float)(shade & 31) * (1.0f / 40.0f);
	if (lit < 0.15f) lit = 0.15f;
	{
		ULONG l = (ULONG)(lit * 255.0f);
		ULONG col = 0xFF000000UL | (l << 16) | (l << 8) | l;
		int tsx = tilesizx[picnum], tsy = tilesizy[picnum];
		float isx = (tsx > 0) ? (1.0f / (float)tsx) : 1.0f;
		float isy = (tsy > 0) ? (1.0f / (float)tsy) : 1.0f;

		/* Triangle fan around vertex 0. */
		nv = 0;
		for (i = 1; i + 1 < n; i++) {
			int idx[3];
			int k;
			idx[0] = 0; idx[1] = i; idx[2] = i + 1;
			for (k = 0; k < 3; k++) {
				int j = idx[k];
				double rz = (dd[j] != 0.0) ? (1.0 / dd[j]) : 0.0;
				/*
				 * Section 64. Two deviations lived on this line and both
				 * are section 52's caveat 1.
				 *
				 * 1. y was FLIPPED (1.0 - py*2/ydim), mapping screen top
				 *    to ndc +1. The library maps ndc back with
				 *    (yres + 0.5) * 0.5 * (y + 1), so +1 is the BOTTOM.
				 *    That is section 15's upside-down bug, still here
				 *    because the raw span path took over before anyone
				 *    fixed it -- and section 45's tribench deliberately
				 *    COPIED it, to mirror what draws rather than what is
				 *    right.
				 * 2. the scale divided by xdim/ydim, not xdim+0.5 --
				 *    the stretch the comment above magpoly_wallquad
				 *    already documents, and which the wall-quad path at
				 *    ndy uses correctly.
				 *
				 * x was already right; y now has the identical form.
				 */
				sx = (float)(px[j] * (2.0 / ((double)xdim + 0.5)) - 1.0);
				sy = (float)(py[j] * (2.0 / ((double)ydim + 0.5)) - 1.0);
				/*
				 * u,v are the TRUE texel coordinates in both modes: the
				 * texel really is uu/dd, vv/dd. In affine that is all there
				 * is -- the rasteriser interpolates them linearly in screen
				 * space, which warps big floors. In perspective the library
				 * divides them by w on the way in and the hardware divides
				 * back per pixel, so the same numbers come out corrected.
				 */
				tu = (float)(uu[j] * rz) * isx;
				tv = (float)(vv[j] * rz) * isy;
				if (!mp_affine) {
					/* pos = (ndc * z, z); the projection matrix set in
					   magpoly_init turns pos.z into the homogeneous w. */
					float z = (float)rz;
					sx *= z;
					sy *= z;
					vbuf[nv].pz = z;
				} else {
					vbuf[nv].pz = 0.5f;
				}
				vbuf[nv].px = sx;
				vbuf[nv].py = sy;
				vbuf[nv].nx = 0.0f; vbuf[nv].ny = 0.0f; vbuf[nv].nz = -1.0f;
				vbuf[nv].u = tu;
				vbuf[nv].v = tv;
				vbuf[nv].w = 1.0f;	/* divide already done above */
				vbuf[nv].colour = col;
				nv++;
			}
		}
	}

	if (nv < 3) return 0;		/* nothing emitted: let the caller draw it */
	if (mp_prof) {
		unsigned int t0;
		double area = 0.0;
		int q;

		/* Shoelace on the SCREEN polygon: the real pixel count these
		   triangles cover, so us/triangle can be put next to px/triangle
		   rather than guessed from a synthetic size ladder. */
		for (q = 0; q < n; q++) {
			int r2 = (q + 1) % n;
			area += px[q] * py[r2] - px[r2] * py[q];
		}
		if (area < 0.0) area = -area;
		mpp_px += (long)(area * 0.5);
		mpp_polys++;
		mpp_tris += nv / 3;

		t0 = mw_ccc();
		magDrawTrianglesUP(vbuf, (UWORD)nv);
		mpp_cyc_draw += mw_ccc() - t0;
	} else
		magDrawTrianglesUP(vbuf, (UWORD)nv);
	return 1;
}

/*****************************************************************************/
/* THE WALL EMITTER: Build's classic visibility -> quads -> Maggie           */
/*****************************************************************************/
/*
 * WHY. At 640x360 the classic renderer issues 2731 wall column-spans a frame
 * and Maggie breaks even on those: the chip's cost is per primitive, not per
 * pixel. The probe in wallscan (tasks/handover-core-upgrade.md §11) measured
 * what those columns cost as polygons instead: 94% of visible wallscans are a
 * single contiguous column run, and Douglas-Peucker at 1px tolerance turns the
 * runs into 1.44 quads each -- 28.8 quads a frame for the same pixels.
 *
 * WHAT IS EXACT AND WHAT IS APPROXIMATE. The texture mapping is exact, not a
 * fit. For a wall, 1/z, u/z and v/z are all linear in screen (x,y) -- proven
 * from prepwall's own algebra: swall[x] is affine in the wall parameter l,
 * l = top/bot with both linear in the screen column, and the depth that falls
 * out is const/bot, so its reciprocal is linear. That is exactly the function
 * space the hardware interpolates in, so specifying it at the corners
 * reproduces it everywhere. Only the SILHOUETTE is approximated.
 *
 * AND THE SILHOUETTE MUST NEVER UNDER-COVER. Overdraw is 1.00x: every pixel
 * is written exactly once, so a pixel the quad misses is not "slightly wrong",
 * it is last frame's content. Each fitted edge is therefore shifted outward by
 * its own worst deviation over the columns it spans, which makes coverage a
 * theorem rather than a hope; the cost is up to ~1px of wall bleeding over the
 * neighbouring floor or ceiling where the fit was not exact.
 *
 * THE SAMPLING RULE, WHICH IS NOT THE OBVIOUS ONE. Both DDAs pre-step by a
 * whole unit: an edge's stored x for row Y is x(Y+1) (maggie_linedraw.c sets
 * preStep = 1 + y0 - ytop, and DrawLineAsm applies it to the position as well
 * as the attributes), and a span's attributes for pixel c are taken at
 * polygon-x c+1 (raster_perspective16.inc). Combined with the span's own
 * `xStart <= c < xEnd` truncation, the rule is:
 *
 *     pixel (c,Y) is drawn  <=>  xLeft < c+1 <= xRight  at polygon row Y+1
 *
 * So the whole polygon lives one unit ahead of the wall, and the covered rows
 * of a column are bounded by the edge at HALF-INTEGER y. Hence the two
 * constants below that look arbitrary and are not: the vertex at polygon x X
 * carries wall column X-1, and every vertex y is a wall row plus 0.5. Checked
 * against all three edge orientations (top sloping down, up, and exactly
 * horizontal, where the edge contributes no scanlines at all and the vertical
 * side edges decide) -- the +0.5 is the one choice that is exact in all three.
 *
 * The ndc scale divides by (xdim + 0.5), not xdim, because the library maps
 * ndc back with `(xres + 0.5) * 0.5 * (x + 1)`. Using xdim leaves a stretch
 * that reaches half a pixel at the bottom of a 360-line screen -- exactly the
 * margin the +0.5 relies on -- and it is free to cancel it here.
 */

#define MW_MAXRUN	64		/* runs per wallscan; more and we decline */
#define MW_MAXQUAD	96		/* quads buffered before a flush */

/* magpoly_init sizes the retained library buffer as a literal 576; if the
   flush depth changes, this line fails the build instead of truncating. */
typedef char mw_vbuf_size_check[(MW_MAXQUAD * 6 == 576) ? 1 : -1];

static MagVertex wvbuf[MW_MAXQUAD * 6];
static int wvn;

long magwall_walls, magwall_runs, magwall_quads;
long magwall_rej_size, magwall_rej_tex, magwall_rej_geom, magwall_rej_runs;
/*
 * D14 (deletion commit): magwall_raw_spans/magwall_raw_segs (pass B/pass A
 * counters) and magwall_hist[]/magwall_raw_x1 (pass A fragment-length
 * diagnostics) are gone -- their only incrementers were inside
 * mw_rawrow/mw_rawrun.
 */
long magwall_raw_walls, magwall_raw_rows;
long magwall_rej_raw;		/* raw path: pal!=0 / vsh<0 / mag16 off / geometry */
long magwall_rej_rawsheet;	/* S5a Task 5: split from magwall_rej_raw --
				   mag16_sheet() returned NULL (its own
				   m16_decl_* family attributes the cause) */
long magwall_wall_lenskip;	/* S3 D6: defensive counted skip, len>2047 */
long m16ir_wall_decl_padwrap;	/* S3 D7 (round-1 review P1): masked+padded
				   run declined, a column would sample past
				   the tile's real (non-replicated) extent */
long magwall_raw_evof;	/* wr12: span-list overflows -> scan fallback (still
			   incremented by magslope_scan's own event chain) */
long magslope_planes, magslope_spans, magslope_rows, magslope_rej;
/*
 * wr22: the ROTATION judge. M3 proved the defect is in the slope path's axis
 * convention (slopes off => correct picture), yet six independent readings of
 * the mapping -- classic slopevlin's tile index, mag16_sheet's packing, the
 * u32->8:24 conversion, the orientation bits, the per-column advance and the
 * deltas -- all agree on paper. When derivation keeps saying "correct" and the
 * screen keeps saying "rotated", it is the derivation that must be tested.
 *
 * A rotation IS a transposition: our (u,v) would equal classic's (v,u). The
 * index differential cannot see that, because it compares u against u and v
 * against v and each is "right" on its own axis. So compare BOTH ways in the
 * same run and count. If the swapped column wins, the fix is named without
 * another guess.
 */
long magslope_ok_direct, magslope_ok_swapped, magslope_cmp;
/*
 * DUKESLOPESWAP=1: emit the slope's u/v (and their deltas) TRANSPOSED.
 *
 * Seven independent derivations -- classic slopevlin's tile index, the sheet
 * packing, the u32->8:24 conversion, the orientation bits, the per-column
 * advance, the deltas, and a full-chain simulation that packs a sheet and
 * performs the hardware fetch -- all say our mapping is correct (the sim:
 * 100% match against classic, 1% for transposed, i.e. coincidence). The
 * screen says otherwise, and the screen outranks the derivation.
 *
 * So stop deriving and ask the hardware directly: one flag, one A/B, five
 * seconds of looking. If the picture becomes correct with this set, the
 * defect is a transposition somewhere below the level our differential can
 * observe, and we will have the fact before we have the explanation.
 */
/* (declared with the other statics: magpoly_init, which reads the env, lives
   earlier in the file) */
long magslope_rej_anim;
long magslope_rej_sheet, magslope_rej_bz, magslope_texmis;
static int magslope_texmis_logged;
long magslope_fine;		/* rowspans forced to anchored 2-px pieces (wr14) */
int magslope_on;		/* DUKESLOPERAW=1 (default off until judged) */
/*
 * magwall_chk_* (DUKEWALLRAWCHECK's counters): D14's deletion commit
 * removes wall's OWN writer (mw_rawrow -- DUKEIRCHECK/D9's m16ir_wchk_/
 * m16ir_mchk_ counters are its replacement there), but magslope_scan's
 * ms_do (below) still writes these same counters for its own
 * differential judge, so the declarations stay.
 */
long magwall_chk_px, magwall_chk_u1, magwall_chk_uh;
long magwall_chk_v1, magwall_chk_vh, magwall_chk_l;
static int magwall_chk_logged;

void magwall_report(void)
{
	if (mp_prof && mw_frames > 0) {
		long f = mw_frames;
		long dus = (long)(mpp_cyc_draw / 994) * 10 / f;
		long tus = (long)(mpp_cyc_tex / 994) * 10 / f;
		long tri = mpp_tris / f;
		long ns = mpp_tris ? (long)((mpp_cyc_draw / 994) * 10000 / mpp_tris)
		                   : 0;

		buildprintf("polyprof: %ld frames | polys %ld/f tris %ld/f "
			"px %ld/f | draw %ld us/f tex %ld us/f | "
			"%ld.%03ld us/tri | %ld px/tri | texcalls %ld/f\n",
			f, mpp_polys / f, tri, mpp_px / f, dus, tus,
			ns / 1000, ns % 1000,
			mpp_tris ? mpp_px / mpp_tris : 0, mpp_texcalls / f);
		buildprintf("polyrej: accepted %ld | declined dd %ld xy %ld "
			"texture %ld (a declined polygon falls through to the "
			"software rasteriser unless DUKEMAGPOLYSOLO=1)\n",
			mp_acc, mp_rej_dd, mp_rej_xy, mp_rej_tex);
		mpp_cyc_draw = mpp_cyc_tex = 0;
		mpp_tris = mpp_polys = mpp_px = mpp_texcalls = 0;
		mp_acc = mp_rej_dd = mp_rej_xy = mp_rej_tex = 0;
	}
	if (!magwall_on) return;
	buildprintf("magwall: walls %ld, runs %ld, quads %ld (%ld.%02ld per run) | "
		"declined size %ld tex %ld geom %ld runs %ld\n",
		magwall_walls, magwall_runs, magwall_quads,
		magwall_runs ? magwall_quads / magwall_runs : 0,
		magwall_runs ? (magwall_quads * 100 / magwall_runs) % 100 : 0,
		magwall_rej_size, magwall_rej_tex, magwall_rej_geom, magwall_rej_runs);
	if (mw_raw) {
		/*
		 * D14 (deletion commit): "segs"/"exact1" (magwall_raw_segs/
		 * magwall_raw_x1, pass-A-only) dropped from this line -- their
		 * only incrementers were inside mw_rawrun.
		 */
		buildprintf("magwall: raw walls %ld, rowspans %ld | raw declined "
			"%ld (sheet %ld) evof %ld\n",
			magwall_raw_walls, magwall_raw_rows, magwall_rej_raw,
			magwall_rej_rawsheet, magwall_raw_evof);
		if (magwall_wall_lenskip)
			buildprintf("magwall: wall IR len>2047 skips %ld (should be "
				"unreachable -- ydim <= 480)\n", magwall_wall_lenskip);
		if (m16ir_wall_decl_padwrap)
			buildprintf("magwall: wall IR masked+padded declines %ld "
				"(a column would sample past the tile's real extent)\n",
				m16ir_wall_decl_padwrap);
		if (magslope_on)
			if (magslope_cmp)
				buildprintf("magslope AXIS: compared %ld | direct %ld (%ld%%) "
					"| transposed %ld (%ld%%)\n",
					magslope_cmp, magslope_ok_direct,
					magslope_ok_direct * 100 / magslope_cmp,
					magslope_ok_swapped,
					magslope_ok_swapped * 100 / magslope_cmp);
			buildprintf("magslope: planes %ld, rowspans %ld (rows %ld) | "
				"declined %ld (anim %ld sheet %ld bz %ld) fine %ld "
				"texmis %ld\n", magslope_planes, magslope_spans,
				magslope_rows, magslope_rej, magslope_rej_anim,
				magslope_rej_sheet, magslope_rej_bz, magslope_fine,
				magslope_texmis);
		/*
		 * D14 (deletion commit): the seglen histogram (pass A) and
		 * rawanalytic/rawpremise (DUKEWALLRAWANALYTIC) and rawcont
		 * (DUKEWALLRAWCONT) lines are gone -- pass-A/B-only diagnostics,
		 * superseded for WALLS by DUKEIRCHECK (D9). rawchk stays: it is
		 * now purely magslope_scan's own differential judge (ms_do,
		 * writing the SAME magwall_chk_* counters wall's pass B used to
		 * share) -- wall's own contribution is permanently 0 with
		 * mw_rawrow gone, so this line reads as a slope-only judge now.
		 */
		if (mw_rawcheck)
			buildprintf("rawchk: px %ld | u +-1 %ld hard %ld | "
				"v +-1 %ld hard %ld | light %ld\n",
				magwall_chk_px, magwall_chk_u1, magwall_chk_uh,
				magwall_chk_v1, magwall_chk_vh, magwall_chk_l);
		/*
		 * rawprof now only has a slope reader (magslope_scan); the
		 * wall/sky rows it used to print would be permanently zero, so
		 * the loop over [wall,sky,slope] became a direct slope-only
		 * report.
		 */
		if (mw_rawprof && mw_frames > 0) {
			long a2 = (long)(mwp_cyc[2][0] / 994) * 10 / mw_frames;
			long c2 = (long)(mwp_cyc[2][2] / 994) * 10 / mw_frames;
			long d2 = (long)(mwp_cyc[2][3] / 994) * 10 / mw_frames;
			long b2 = (long)(mwp_cyc[2][1] / 994) * 10 / mw_frames - c2 - d2;

			buildprintf("rawprof legend: A=segmentation (per run), "
				"B=row pass excl C+D (piece+emit -- slope has no B1 "
				"span-list split), C=register writes ONLY (+2 CCC "
				"reads/piece of self-cost), D=pace calls\n");
			buildprintf("rawprof slop: A %ld B %ld C %ld D %ld us/frame "
				"(%ld frames)\n", a2, b2, c2, d2, mw_frames);
		}
	}
	magwall_walls = magwall_runs = magwall_quads = 0;
	magwall_rej_size = magwall_rej_tex = magwall_rej_geom = magwall_rej_runs = 0;
	magwall_raw_walls = magwall_raw_rows = 0;
	magwall_rej_raw = 0;
	magwall_rej_rawsheet = 0;
	magwall_wall_lenskip = 0;
	m16ir_wall_decl_padwrap = 0;
	magwall_chk_px = magwall_chk_u1 = magwall_chk_uh = 0;
	magwall_chk_v1 = magwall_chk_vh = magwall_chk_l = 0;
	magwall_chk_logged = 0;
	mwp_cyc[2][0] = mwp_cyc[2][1] = mwp_cyc[2][2] = mwp_cyc[2][3] = 0;
	magslope_planes = magslope_spans = magslope_rows = magslope_rej = 0;
	magslope_fine = 0;
	magslope_rej_anim = magslope_rej_sheet = magslope_rej_bz = 0;
	magslope_texmis = 0;
	magslope_texmis_logged = 0;
	magslope_ok_direct = magslope_ok_swapped = magslope_cmp = 0;
	mw_frames = 0;
}

/* The visible window rows of column c, exactly as the span loop computes them. */
/* clipyoff is 0 for wallscan and windowy1 for maskwallscan; see magwallreq. */
#define MW_TB(r, c, tt, bb) do { \
		int _u = (r)->umost[c] - (r)->clipyoff; \
		int _d = (r)->dmost[c] - (r)->clipyoff; \
		(tt) = (r)->uwal[c]; if (_u > (tt)) (tt) = _u; \
		(bb) = (r)->dwal[c]; if (_d < (bb)) (bb) = _d; \
	} while (0)

/*
 * hd-recovery D4: column c's sub-texel offset, or the ART texel's centre
 * (128) for a request that carries none.
 *
 * Stated precisely, because "unchanged" here is a SAMPLING claim, not a bit
 * one: at 128 the emitted u824 is the legacy value plus half a SHEET texel,
 * and every sub-column, ART texel and mip level it selects is identical --
 * the extra term is below the smallest unit any sampler resolves. It is bit-
 * identical only at hdshift 0, where the primitive returns the legacy
 * expression itself.
 *
 * No SHIPPING request actually takes this branch: wallscan and maskwallscan
 * always pass lwallf, and parascan's sky (which passes NULL, plan D6) is
 * routed to mw_skyir, not here. It exists so a future caller that has no
 * offsets still samples the pre-recovery sub-column.
 */
#define MW_LWALF(r, c)	((r)->lwalf ? (r)->lwalf[c] : 128)

static void mw_flush(void)
{
	/* The dry-run modes must stay dry even when a wide wall fills the buffer
	   from inside mw_quad, which is the one place a flush is not chosen. */
	if (mw_mode == 2 || mw_mode == 3) { wvn = 0; return; }
	if (wvn >= 3) {
		/*
		 * Bracketed by log lines when tracing, because the difference between
		 * "the emitter's arithmetic hangs" and "the library's rasteriser
		 * hangs" is one line in the log and several hours otherwise. The log
		 * is unbuffered (engine.c sets _IONBF), so the pair survives a hang.
		 */
		static int first = 1;
		if (first) {
			/* Memory state at the exact moment the UP path would attempt
			   its 4.39MB unchecked allocation. */
			first = 0;
			buildprintf("magwall: first submit, availmem largest %lu, path %s\n",
				(unsigned long)AvailMem(MEMF_LARGEST),
				mw_usebuf ? "vbuf" : "UP");
		}
		if (mw_verbose > 0)
			buildprintf("magwall: submit %d verts\n", wvn);
		if (mw_usebuf) {
			magUploadVertexBuffer(mw_vbuf, wvbuf, 0, (UWORD)wvn);
			magSetVertexBuffer(mw_vbuf);
			magDrawTriangles(0, (UWORD)wvn);
		} else {
			magDrawTrianglesUP(wvbuf, (UWORD)wvn);
		}
		if (mw_verbose > 0)
			buildprintf("magwall: submit returned\n");
	}
	wvn = 0;
}

/*
 * The largest multiple of `period` at or below x. Written out rather than
 * calling floor() so nothing here depends on libm being linked, and clamped
 * because the caller's guarantee is only that x is finite.
 */
static double mw_wrapref(double x, double period)
{
	double q = x / period, n;

	if (!(q > -1.0e9) || !(q < 1.0e9))
		return 0.0;
	n = (double)(long)q;
	if (n > q) n -= 1.0;
	return n * period;
}

/*
 * A fixed 100x100 screen square at a constant depth, in the same vertex format
 * and through the same call. Nothing about it depends on the wall, so if this
 * hangs the emitter's geometry is exonerated and the library call is the
 * suspect; if it draws, the geometry is where to look.
 */
static void mw_fixedquad(void)
{
	static const float qx[4] = { 100.0f, 100.0f, 200.0f, 200.0f };
	static const float qy[4] = { 100.0f, 200.0f, 200.0f, 100.0f };
	static const float qu[4] = { 0.0f, 0.0f, 1.0f, 1.0f };
	static const float qv[4] = { 0.0f, 1.0f, 1.0f, 0.0f };
	static const int idx[6] = { 0, 1, 2, 0, 2, 3 };
	const float z = 100.0f;
	int i;

	for (i = 0; i < 6; i++) {
		int j = idx[i];
		float ndx = qx[j] * (2.0f / ((float)xdim + 0.5f)) - 1.0f;
		float ndy = qy[j] * (2.0f / ((float)ydim + 0.5f)) - 1.0f;
		wvbuf[i].px = ndx * z;
		wvbuf[i].py = ndy * z;
		wvbuf[i].pz = z;
		wvbuf[i].nx = 0.0f; wvbuf[i].ny = 0.0f; wvbuf[i].nz = -1.0f;
		wvbuf[i].u = qu[j];
		wvbuf[i].v = qv[j];
		wvbuf[i].w = 1.0f;
		wvbuf[i].colour = 0xFFFFFFFFUL;
	}
	wvn = 6;
}

/* Build's own shade for a column, then mag16's calibrated light for it. */
static ULONG mw_colour(const magwallreq *r, int col)
{
	int vis = (int)(((long long)r->swal[col] * (long long)r->vis) >> 16);
	int s = r->shade + (vis >> 8);
	ULONG g;

	if (s < 0) s = 0;
	if (s > numpalookups - 1) s = numpalookups - 1;
	/* The library greys the vertex colour and feeds it as light|light<<8, so
	   the top byte of mag16's curve is exactly the byte it wants. */
	g = (ULONG)(mag16_shadelight(s) >> 8);
	return 0xFF000000UL | (g << 16) | (g << 8) | g;
}

/*
 * One quad covering wall columns a..e. Never fails: every rejection happened
 * in magwall_scan before a single vertex was written.
 */
static void mw_quad(const magwallreq *r, int a, int e, int tsx, int tsy)
{
	int ta, ba, te, be, k, i;
	double st = 0.0, sbo = 0.0, devT = 0.0, devB = 0.0;
	double oowa, oowe, doow, dp, pa, pe;
	double oowl, oowr, pl, pr, zl, zr, ul, ur;
	double ytl, ytr, ybl, ybr, xl, xr;
	double vtl, vbl, vtr, vbr, nu, nv, invs, iu, iv;
	double kx, ky;
	ULONG cl, cr;
	MagVertex *vp;

	MW_TB(r, a, ta, ba);
	MW_TB(r, e, te, be);
	if (e > a) {
		st  = (double)(te - ta) / (double)(e - a);
		sbo = (double)(be - ba) / (double)(e - a);
		for (k = a + 1; k < e; k++) {
			int tt, bb;
			double d;
			MW_TB(r, k, tt, bb);
			d = ta + st * (k - a) - tt;		/* line below the true top */
			if (d > devT) devT = d;
			d = bb - (ba + sbo * (k - a));	/* line above the true bottom */
			if (d > devB) devB = d;
		}
	}
	/*
	 * Edge y as a function of polygon x: L(X) = fit(X-1) + 0.5, pushed out by
	 * the fit's own worst deviation so the quad can only ever cover MORE than
	 * the wall, never less. devT/devB are >= 0 by construction -- the fit is
	 * exact at both endpoints, so 0 is always in the max.
	 */
	xl = a; xr = e + 1;
	ytl = ta - st - devT + 0.5;
	ytr = te - devT + 0.5;
	ybl = ba - sbo + devB + 0.5;
	ybr = be + devB + 0.5;

	/* Attributes: linear in (1/z, u/z), sampled at columns a-1 and e. */
	oowa = 1.0 / (double)r->swal[a];
	oowe = 1.0 / (double)r->swal[e];
	pa = (double)(r->lwal[a] + r->xpanning) * oowa;
	pe = (double)(r->lwal[e] + r->xpanning) * oowe;
	if (e > a) {
		doow = (oowe - oowa) / (double)(e - a);
		dp   = (pe - pa) / (double)(e - a);
	} else {
		doow = dp = 0.0;
	}
	oowl = oowa - doow;  pl = pa - dp;
	oowr = oowe;         pr = pe;
	/*
	 * The left vertex extrapolates one column past the run. 1/z can only go
	 * non-positive there if the wall's plane crosses the eye inside that one
	 * column; fall back to the run's own first column rather than bail, since
	 * bailing here would leave a hole and a one-column texture slip will not.
	 */
	if (!(oowl > 0.0)) { oowl = oowa; pl = pa; magwall_rej_geom++; }
	zl = 1.0 / oowl;  zr = 1.0 / oowr;
	ul = pl * zl;     ur = pr * zr;

	/* v(row Y) = (zd + z*yscale*(Y - horiz)) >> shiftval, in tile texels. */
	invs = 1.0 / (double)(1UL << r->shiftval);
	kx = (double)r->yscale * invs;
	ky = (double)r->zd * invs;
	vtl = ky + zl * kx * (ytl - r->horiz);
	vbl = ky + zl * kx * (ybl - r->horiz);
	vtr = ky + zr * kx * (ytr - r->horiz);
	vbr = ky + zr * kx * (ybr - r->horiz);

	/*
	 * Fold the texture repeats away before they reach the hardware. uCoord is
	 * 8:24 and the library scales u by 2^24 into a 32-bit fmove.l, so a v of a
	 * few thousand tile repeats overflows it. Subtracting a whole number of
	 * tile widths is exact -- the sheet wraps on that period -- and it is the
	 * same constant for all four corners, so the projective map is unchanged.
	 */
	nu = (ul < ur) ? ul : ur;
	nu = mw_wrapref(nu, (double)tsx);
	nv = vtl; if (vbl < nv) nv = vbl; if (vtr < nv) nv = vtr; if (vbr < nv) nv = vbr;
	nv = mw_wrapref(nv, (double)tsy);
	iu = 1.0 / (double)tsx;
	iv = 1.0 / (double)tsy;

	cl = mw_colour(r, a);
	cr = mw_colour(r, e);

	if (wvn + 6 > MW_MAXQUAD * 6)
		mw_flush();
	vp = &wvbuf[wvn];

	{
		int bad = 0;
		/* TL, BL, BR, TR wound counter-clockwise with y downward, which is
		   what survives the cull: MaggieSetupTri drops dx1*dy2 - dx2*dy1 > 0. */
		const double qx[4] = { xl,  xl,  xr,  xr  };
		const double qy[4] = { ytl, ybl, ybr, ytr };
		const double qz[4] = { zl,  zl,  zr,  zr  };
		const double qu[4] = { ul,  ul,  ur,  ur  };
		const double qv[4] = { vtl, vbl, vbr, vtr };
		const ULONG  qc[4] = { cl,  cl,  cr,  cr  };
		static const int idx[6] = { 0, 1, 2, 0, 2, 3 };
		double sx2 = 2.0 / ((double)r->xdim + 0.5);
		double sy2 = 2.0 / ((double)r->ydim + 0.5);

		for (i = 0; i < 6; i++) {
			int j = idx[i];
			double z = qz[j];
			double ndx = (qx[j] + r->winx) * sx2 - 1.0;
			double ndy = (qy[j] + r->winy) * sy2 - 1.0;
			double uu2 = (qu[j] - nu) * iu;
			double vv2 = (qv[j] - nv) * iv;

			/*
			 * Non-finite vertex data HANGS the library's triangle setup --
			 * grey screen, process alive, Break will not bite (§7 of the
			 * handover). Negated compares so a NaN fails them.
			 */
			if (!(z > 1.0e-6 && z < 1.0e9)) bad = 1;
			if (!(ndx > -64.0 && ndx < 64.0)) bad = 1;
			if (!(ndy > -64.0 && ndy < 64.0)) bad = 1;
			if (!(uu2 > -1.0e5 && uu2 < 1.0e5)) bad = 1;
			if (!(vv2 > -1.0e5 && vv2 < 1.0e5)) bad = 1;

			vp[i].px = (float)(ndx * z);
			vp[i].py = (float)(ndy * z);
			vp[i].pz = (float)z;
			vp[i].nx = 0.0f; vp[i].ny = 0.0f; vp[i].nz = -1.0f;
			vp[i].u  = (float)uu2;
			vp[i].v  = (float)vv2;
			vp[i].w  = 1.0f;
			vp[i].colour = qc[j];
		}
		if (bad) { magwall_rej_geom++; return; }	/* a hole beats a hang */
	}
	wvn += 6;
	magwall_quads++;
	mw_qleft--;

	if (mw_verbose > 0) {
		mw_verbose--;
		buildprintf("magwall: q cols %d..%d  x %.1f..%.1f  yt %.2f/%.2f "
			"yb %.2f/%.2f  z %.1f/%.1f  u %.3f/%.3f  v %.3f/%.3f\n",
			a, e, xl, xr, ytl, ytr, ybl, ybr, zl, zr,
			(double)vp[0].u, (double)vp[2].u,
			(double)vp[0].v, (double)vp[1].v);
	}
}

/*
 * Douglas-Peucker over one contiguous column run: split at the worst-fitting
 * column until every piece is within 1px of the straight line between its own
 * endpoints, then emit each piece as a quad. The pieces do not share a column
 * -- [a,k] and [k+1,e] -- so nothing is drawn twice.
 */
static void mw_run(const magwallreq *r, int a0, int e0, int tsx, int tsy)
{
	int sa[MW_MAXRUN * 2], sb[MW_MAXRUN * 2], sp = 0;

	sa[sp] = a0; sb[sp] = e0; sp++;
	magwall_runs++;
	while (sp > 0) {
		int a, e, k, kbest = -1;
		double worst = 0.0;

		sp--; a = sa[sp]; e = sb[sp];
		if (e > a + 1 && sp + 2 < MW_MAXRUN * 2) {
			int ta, ba, te, be;
			double st, sbo;
			MW_TB(r, a, ta, ba);
			MW_TB(r, e, te, be);
			st  = (double)(te - ta) / (double)(e - a);
			sbo = (double)(be - ba) / (double)(e - a);
			for (k = a + 1; k < e; k++) {
				int tt, bb;
				double d1, d2;
				MW_TB(r, k, tt, bb);
				d1 = ta + st * (k - a) - tt;   if (d1 < 0.0) d1 = -d1;
				d2 = ba + sbo * (k - a) - bb;  if (d2 < 0.0) d2 = -d2;
				if (d2 > d1) d1 = d2;
				if (d1 > worst) { worst = d1; kbest = k; }
			}
		}
		if (worst <= 1.0 || kbest < 0) {
			mw_quad(r, a, e, tsx, tsy);
			continue;
		}
		sa[sp] = kbest + 1; sb[sp] = e;     sp++;
		sa[sp] = a;         sb[sp] = kbest; sp++;
	}
}

/*****************************************************************************/
/* magwallraw: library-free walls -- raw horizontal Maggie spans             */
/*                                                                           */
/* Etapp 1 of handover section 20.4. No maggie.library anywhere in this      */
/* path: the wall's column extents are transposed into row runs (pixel-exact */
/* against the span path, no Douglas-Peucker, no overdraw) and emitted as    */
/* horizontal spans through mag16's existing batch. Perspective is the       */
/* library's own recipe -- exact values every 16 pixels, linear between --   */
/* except the "fdiv at the boundary" is replaced by direct evaluation from   */
/* the very arrays the classic span loop uses, which is both cheaper and     */
/* exactly right at every boundary:                                          */
/*                                                                           */
/*   u texel  at column c        = lwal[c] + xpanning        (engine.c:2547) */
/*   vinc(c)                     = swal[c] * yscale          (engine.c:2549) */
/*   v(c,y) as 32-bit wrapping   = zd + vinc(c)*(y-horiz+1)  (engine.c:2550) */
/*   v in 8.16 tile texels       = ((unsigned)v) >> (shiftval-16)           */
/*   sheet 8:24                  = texel << (24-log2size), tile pow2 divides */
/*                                 the sheet so unwrapped u/v wrap correctly */
/*   shade(c)                    = clamp(shade + (((swal[c]*vis)>>16)>>8))   */
/*                                 through mag16_shadelight ($FF00-kalibr.)  */
/*                                                                           */
/* Etapp 1 issues every <=16px segment as its OWN span (fresh startLength,   */
/* full register set). Bit-15 continuation is NOT usable here -- see below.  */
/* separately because a mis-sequenced bit 15 is documented guru-bait.        */
/*****************************************************************************/

/* Clamped Build shade index for a column; shared with mw_colour's maths. */
static int mw_shadeidx(const magwallreq *r, int col)
{
	int vis = (int)(((long long)r->swal[col] * (long long)r->vis) >> 16);
	int s = r->shade + (vis >> 8);

	if (s < 0) s = 0;
	if (s > numpalookups - 1) s = numpalookups - 1;
	return s;
}

/*
 * D14 (deletion commit): mwr_u824/mwr_vinc/mwr_light (the pass-A/B per-
 * column tables) and mws_gs/mws_du/mws_dvpp/mws_ld (pass A's own
 * segmentation output) are gone with mw_rawrun/mw_rawrow, their only
 * users. mwr_t/mwr_b stay -- mw_skyir still fills and reads them for its
 * own row extraction (magpoly.c, S2). mw_rdiv_tab/mw_rdiv_fpu/mw_rdiv and
 * the mw_recip[] reciprocal table (declared with the other statics) are
 * gone too: pass A's segment-fit divisions were their only caller.
 */
static short mwr_t[MAXXDIM], mwr_b[MAXXDIM];

/* The DFF250 block for the inline emitter (section 28a). Layout locked by
   maggiebench and identical to mag16.c's private copy and
   raster/raster_structs.i -- the offsets are hardware, not convention. */
typedef struct
{
	APTR	texture;		/*  0 */
	APTR	pixDest;		/*  4 */
	APTR	depthDest;		/*  8 */
	UWORD	unused0;		/* 12 */
	UWORD	startLength;	/* 14 | writing this FIRES the span */
	UWORD	texSize;		/* 16 */
	UWORD	mode;			/* 18 */
	UWORD	unused1;		/* 20 */
	UWORD	modulo;			/* 22 */
	ULONG	uDeltaDelta;	/* 24 */
	ULONG	vDeltaDelta;	/* 28 */
	ULONG	uCoord;			/* 32 */
	ULONG	vCoord;			/* 36 */
	LONG	uDelta;			/* 40 */
	LONG	vDelta;			/* 44 */
	UWORD	light;			/* 48 */
	WORD	lightDelta;		/* 50 */
	ULONG	lightRGBA;		/* 52 */
	ULONG	depthStart;		/* 56 */
	LONG	depthDelta;		/* 60 */
} __attribute__((packed)) MwMagRegs;
#define MWMAG ((volatile MwMagRegs *)0xDFF250)


/*****************************************************************************/
/* wr12 F1: event-driven rowspans. Column c is visible for rows [t,b): it   */
/* fires an ON event at t[c] and an OFF event at b[c]. The span list is     */
/* only touched on event rows -- a constant silhouette (the sky, frontal    */
/* walls) costs ZERO update work per row, where wr11 paid 8-9 instructions  */
/* per column per row (rawprof: 9.1-9.5 ms wall B, 6.4-6.7 ms sky B).      */
/* Coverage identity proven in simulation against the brute-force scan on   */
/* five silhouette classes incl. portal staircases and random extents       */
/* (section 32); the scan FALLBACK below is the same brute force, used for  */
/* the rest of a run if the span list ever overflows (counted in evof).     */
/*****************************************************************************/

#define MW_MAXSP 64

static short mwe_onh[MAXYDIM + 2], mwe_offh[MAXYDIM + 2];	/* heads, y-ymin */
static short mwe_on[MAXXDIM], mwe_off[MAXXDIM];				/* next chains */
static short msx[MW_MAXSP], mse[MW_MAXSP];
static int mns;

/* Insert column c into the span list. 0 = overflow (caller falls back). */
static int mw_span_on(int c)
{
	int i = 0, j;

	while (i < mns && mse[i] < c - 1) i++;
	if (i < mns && mse[i] == c - 1) {
		if (i + 1 < mns && msx[i + 1] == c + 1) {		/* merge */
			mse[i] = mse[i + 1];
			for (j = i + 1; j < mns - 1; j++) {
				msx[j] = msx[j + 1]; mse[j] = mse[j + 1];
			}
			mns--;
		} else
			mse[i] = (short)c;
	} else if (i < mns && msx[i] == c + 1)
		msx[i] = (short)c;
	else {
		if (mns >= MW_MAXSP)
			return 0;
		for (j = mns; j > i; j--) {
			msx[j] = msx[j - 1]; mse[j] = mse[j - 1];
		}
		msx[i] = mse[i] = (short)c;
		mns++;
	}
	return 1;
}

/* Remove column c. 0 = overflow (an interior split needs a free slot). */
static int mw_span_off(int c)
{
	int i = 0, j;

	while (i < mns && !(msx[i] <= c && c <= mse[i])) i++;
	if (i == mns)
		return 1;					/* defensive; cannot happen */
	if (msx[i] == c && mse[i] == c) {
		for (j = i; j < mns - 1; j++) {
			msx[j] = msx[j + 1]; mse[j] = mse[j + 1];
		}
		mns--;
	} else if (msx[i] == c)
		msx[i] = (short)(c + 1);
	else if (mse[i] == c)
		mse[i] = (short)(c - 1);
	else {
		if (mns >= MW_MAXSP)
			return 0;
		for (j = mns; j > i + 1; j--) {
			msx[j] = msx[j - 1]; mse[j] = mse[j - 1];
		}
		msx[i + 1] = (short)(c + 1); mse[i + 1] = mse[i];
		mse[i] = (short)(c - 1);
		mns++;
	}
	return 1;
}

/*
 * D14 (deletion commit): mw_rawrow (pass B) and mw_rawrun (pass A: the
 * O(len) segmentation/validation search this whole S3 stage exists to
 * delete) are gone. mw_wallir (S3) and mw_skyir (S2) replaced them --
 * one exact span per column/row, no search, no per-run validation. The
 * event-chain layer above (mwe_ arrays, mw_span_on/off, msx/mse/mns)
 * stays: both mw_skyir and magslope_scan below still use it for their row
 * extraction. mwr_t/mwr_b (declared above, with mw_shadeidx) stay for
 * the same reason -- mw_skyir fills and reads them.
 */

/*****************************************************************************/
/* DUKESLOPERAW (section 33): sloped planes as raw horizontal spans.         */
/*                                                                           */
/* Build's slope model makes depth a function of y alone (the slopalookup   */
/* trick), so every row is AFFINE: one krecip per row, u/v exactly linear   */
/* in x, light constant per row. No segmentation, no bisection, no bias --  */
/* endpoints are full-precision u32, and the linear model was simulated at  */
/* max 0.001 texel deviation from the classic per-pixel formula over 108k   */
/* px (hard 0, +-1 0.02%).                                                  */
/*****************************************************************************/

/* The engine's own krecipasm and getpalookup, replicated verbatim (both are
   static inline in engine.c and unreachable from here; engine.c:898 and
   engine.c:1070). Any divergence would show in the differential. */
static inline int ms_krecip(int i)
{
	if (i > 0) return (int)(0x40000000u / (unsigned int)i);
	if (i < 0) return (int)~(0x40000000u / (unsigned int)(-i));
	return 1 << 29;
}

static inline int ms_palidx(int davis, int shade)
{
	int s2 = shade + (davis >> 8);

	if (s2 < 0) s2 = 0;
	if (s2 > numpalookups - 1) s2 = numpalookups - 1;
	return s2;
}

/* Row-invariant context for the slope row emitter (the mwc pattern). */
static struct {
	const magslopereq *r;
	mag16sheet *sh;
	int shu, shv;			/* u32 -> 8:24 sheet shifts (>= 8, section 33) */
	long paceon;
	int ir;				/* Fas C PR2 D5: this call targets the span-IR,
					   not the raw MWMAG register path */
} msc;

/*
 * ms_do, wr17 restructure: THE STAGED-REGISTER MODEL. Both branches build
 * the identical register image `st`; emission writes st verbatim, and the
 * differential DECODES from st -- the very bits the hardware would get --
 * plus validates PLACEMENT (pixDest/startLength), which no earlier
 * differential ever judged. Blind-spot family, documented: an instrument
 * that sits before the last transformation can pass while the hardware
 * mirrors/misplaces; the judge must read the final encoding. (wr15 closed
 * the binding hole the same way; this closes coding + placement.)
 * The wr17 sign audit itself came back clean: the slope deltas are signed
 * 64-bit multiplies and sign-corrected shifts, simulated 0 hard and 0
 * direction errors over 200 mirrored-camera trials -- mw_recip's unsigned
 * multiply is the WALL path, abs/negate-wrapped there, unused here.
 */
/* defined below; ms_do's differential needs it for the independent reference */
static void ms_exact(const magslopereq *r, int c, int ybase,
	unsigned int *pu, unsigned int *pv, int *pm);

/*
 * Fas C PR2 (plan D9): DUKEIRCHECK slope judge, IR mode's append-time
 * counterpart to the mw_rawcheck branch below in ms_do -- SAME per-column
 * arithmetic (ms_exact reference, the uR/vR reconstruction from the
 * staged uCoord/uDelta/vCoord/vDelta at column offset k, the wrap-aware
 * distance reduction), reused verbatim rather than shared by refactor so
 * the byte-identical raw branch stays completely untouched. Unlike that
 * branch, this one does not judge placement (pixDest/startLength) or
 * light -- D9 explicitly narrows the slope judge's scope to u/v, matching
 * the raw judge's own scope for light (F14) and keeping the new "irchk:
 * slope" report line (D10) to exactly px/u/v.
 */
static void ms_ir_judge_piece(const magslopereq *r, int ybase, int xs, int len,
	ULONG uCoord, LONG uDelta, ULONG vCoord, LONG vDelta)
{
	const int tw = msc.sh->tw, th = msc.sh->th;
	/* +hdshift: an HD sheet is 2^hdshift larger while holding the same
	   tile content, so the shift must be restored exactly. Without this
	   every HD wall and sky samples at half scale. */
	const int up2 = spanir_up(msc.sh->log2size, msc.sh->hdshift);
	int k;

	for (k = 0; k < len; k++) {
		unsigned int ucl, vcl, uR, vR, cu, cv;
		int dU, dV;

		ms_exact(r, xs + k, ybase, &ucl, &vcl, NULL);
		uR = (((ULONG)uCoord + (ULONG)((LONG)k * uDelta)) >> up2)
			& (unsigned int)(tw - 1);
		vR = (((ULONG)vCoord + (ULONG)((LONG)k * vDelta)) >> up2)
			& (unsigned int)(th - 1);
		cu = (ucl >> (32 - r->logx)) & (tw - 1);
		cv = (vcl >> (32 - r->logy)) & (th - 1);

		dU = (int)uR - (int)cu;
		dV = (int)vR - (int)cv;
		if (dU < 0) dU = -dU;
		if (dU > tw - dU) dU = tw - dU;
		if (dV < 0) dV = -dV;
		if (dV > th - dV) dV = th - dV;

		m16ir_slope_chk_px++;
		if (dU == 1) m16ir_slope_chk_u1++;
		else if (dU > 1) m16ir_slope_chk_uh++;
		if (dV == 1) m16ir_slope_chk_v1++;
		else if (dV > 1) m16ir_slope_chk_vh++;
	}
}

static void ms_do(unsigned char *rowbase, int y, int ybase, int xs, int len,
	unsigned int uu, unsigned int vv, int du824, int dv824, UWORD l0, short ld)
{
	const magslopereq *r = msc.r;
	struct {
		APTR pixDest;
		ULONG uCoord, vCoord;
		LONG uDelta, vDelta;
		UWORD light;
		WORD lightDelta;
		UWORD startLength;
	} st;

	st.pixDest = (APTR)(rowbase + (intptr_t)xs * 2);
	if (mw_slopeswap) {
		st.uCoord = vv >> msc.shv;
		st.vCoord = uu >> msc.shu;
		st.uDelta = dv824;
		st.vDelta = du824;
	} else {
		st.uCoord = uu >> msc.shu;
		st.vCoord = vv >> msc.shv;
		st.uDelta = du824;
		st.vDelta = dv824;
	}
	st.light = l0;
	st.lightDelta = ld;
	st.startLength = (UWORD)len;

	if (msc.ir) {
		/*
		 * Fas C PR2 D4/D5: IR target mode. `st` above is the SAME
		 * staged register image the raw path below would poke into
		 * MWMAG -- same chunking, same fine-halving, same ms_exact
		 * endpoints, same DUKESLOPESWAP handling, same 8.24
		 * conversion (all already done, before this branch). Only the
		 * destination differs: an appended IR record instead of a
		 * direct register write.
		 *
		 * D9: under DUKEIRCHECK, judge instead of appending (sky/wall
		 * check-mode contract -- nothing emitted, magslope_scan
		 * returns 0 so classic draws the reference picture).
		 */
		if (mag16_ir_checkmode)
			ms_ir_judge_piece(r, ybase, xs, len,
				st.uCoord, st.uDelta, st.vCoord, st.vDelta);
		else
			mag16_ir_slope_span(msc.sh, st.pixDest, st.startLength,
				st.uCoord, st.vCoord, st.uDelta, st.vDelta,
				st.light, st.lightDelta);
	} else if (mw_rawcheck) {
		const int tw = msc.sh->tw, th = msc.sh->th;
		/* +hdshift: an HD sheet is 2^hdshift larger while holding the
		   same tile content, so the shift must be restored exactly.
		   Without this every HD wall and sky samples at half scale. */
		const int up2 = spanir_up(msc.sh->log2size, msc.sh->hdshift);
		unsigned char *expect = (unsigned char *)r->frame +
			((intptr_t)ylookup[y] + r->frameoffset + xs) * 2;
		int k;

		if ((unsigned char *)st.pixDest != expect
		 || (int)st.startLength != len) {
			magwall_chk_uh++;
			if (magwall_chk_logged < 50) {
				magwall_chk_logged++;
				buildprintf("rawchk: slope PLACE pic %d y %d xs %d "
					"dest %lx expect %lx len %d/%d\n",
					r->picnum, y, xs, (unsigned long)st.pixDest,
					(unsigned long)expect, (int)st.startLength, len);
			}
		}
		for (k = 0; k < len; k++) {
			/*
			 * INDEPENDENT REFERENCE (wr23). This used to take the row's
			 * single reciprocal as a parameter and rebuild u/v from it --
			 * i.e. it recomputed our own premise and compared it against
			 * itself, which is why it reported hard 0 while the picture was
			 * visibly wrong. It now evaluates the classic expression at
			 * every column, reciprocal included, from grouscan's own
			 * per-column depth advance.
			 */
			unsigned int ucl, vcl, uR, vR;
			int dU, dV;

			ms_exact(r, xs + k, ybase, &ucl, &vcl, NULL);
			uR = (((ULONG)st.uCoord + (ULONG)((LONG)k * st.uDelta)) >> up2)
				& (unsigned int)(tw - 1);
			vR = (((ULONG)st.vCoord + (ULONG)((LONG)k * st.vDelta)) >> up2)
				& (unsigned int)(th - 1);
			{
				const unsigned int cu = (ucl >> (32 - r->logx)) & (tw - 1);
				const unsigned int cv = (vcl >> (32 - r->logy)) & (th - 1);

				magslope_cmp++;
				if (uR == cu && vR == cv)
					magslope_ok_direct++;
				if (uR == (cv & (unsigned int)(tw - 1))
				 && vR == (cu & (unsigned int)(th - 1)))
					magslope_ok_swapped++;
				dU = (int)uR - (int)cu;
				dV = (int)vR - (int)cv;
			}
			if (dU < 0) dU = -dU;
			if (dU > tw - dU) dU = tw - dU;
			if (dV < 0) dV = -dV;
			if (dV > th - dV) dV = th - dV;
			magwall_chk_px++;
			if (dU == 1) magwall_chk_u1++;
			else if (dU > 1) magwall_chk_uh++;
			if (dV == 1) magwall_chk_v1++;
			else if (dV > 1) magwall_chk_vh++;
			if ((dU > 1 || dV > 1) && magwall_chk_logged < 50) {
				magwall_chk_logged++;
				buildprintf("rawchk: slope pic %d c %d y %d "
					"| u %u/%u | v %u/%u\n",
					r->picnum, xs + k, y, uR,
					(ucl >> (32 - r->logx)) & (tw - 1), vR,
					(vcl >> (32 - r->logy)) & (th - 1));
			}
		}
	} else {
		unsigned int pc0 = 0;

		if (mag16_boundpic() != r->picnum) {
			magslope_texmis++;
			if (magslope_texmis_logged < 10) {
				magslope_texmis_logged++;
				buildprintf("magslope: TEXMIS expected pic %d bound %d "
					"(y %d xs %d)\n", r->picnum, mag16_boundpic(), y, xs);
			}
		}
		if (mw_rawprof)
			pc0 = mw_ccc();
		MWMAG->pixDest     = st.pixDest;
		MWMAG->uCoord      = st.uCoord;
		MWMAG->vCoord      = st.vCoord;
		MWMAG->uDelta      = st.uDelta;
		MWMAG->vDelta      = st.vDelta;
		MWMAG->light       = st.light;
		MWMAG->lightDelta  = st.lightDelta;
		MWMAG->startLength = st.startLength;
		if (mw_rawprof)
			mwp_cyc[2][2] += mw_ccc() - pc0;
	}
}

/*
 * Exact classic values at screen column c on this row.
 *
 * wr23 -- THE CORRECTION. Section 33 asserted "depth is a function of y alone
 * (the slopalookup trick), so the reciprocal is row-constant". That is FALSE:
 * grouscan advances `globalzx += globalz` inside the PER-COLUMN loop
 * (engine.c:3359), so
 *
 *     bz(c,y) = mulscale16(y,gzd) + ((gzx + (c-dax1)*gz) >> 6)
 *
 * varies along a row, and with it i = krecip(bz>>6). u and v are therefore a
 * PRODUCT of two column-varying terms, not a linear ramp.
 *
 * Measured cost of the false premise: with typical slope steepness, 80% of
 * sampled columns miss by more than one texel and the worst case is 32 texels
 * -- half a 64-tile. Near-flat planes show ~0%, which is exactly why some
 * surfaces looked right, and why FLATS (genuinely constant depth per row) were
 * never affected.
 *
 * And it is why the differential reported hard 0 while the screen was wrong:
 * ms_do's "classic" reference took the single per-row i as a PARAMETER, so it
 * recomputed our own mistake and compared it to itself. A reference that
 * shares a premise with the thing it judges cannot see that premise fail.
 */
static void ms_exact(const magslopereq *r, int c, int ybase,
	unsigned int *pu, unsigned int *pv, int *pm)
{
	const int dc = c - r->dax1;
	const int zx = r->gzx + dc * r->gz;
	const int bz = ybase + (zx >> 6);
	const int i = ms_krecip(bz >> 6);
	const int guard = (r->gzd > 0) ? (r->gzd >> 16) : -(r->gzd >> 16);

	*pu = (unsigned int)(r->gx1
		+ ((int)((unsigned int)(r->gx2 + dc * r->gx)) >> 10) * i);
	*pv = (unsigned int)(r->gy1
		+ ((int)((unsigned int)(r->gy2 + dc * r->gy)) >> 10) * i);
	if (pm)
		*pm = ybase + (zx >> 6) + guard;
}

/*
 * One row. Pieces are anchored on EXACT classic values at both ends and
 * accepted only if every interior column lands within one texel -- the same
 * machinery that certified the wall path, for the same reason: the model is
 * now an approximation of a rational function, so it must be tested, not
 * assumed. Floor 2, where a piece has no interior and both ends are exact.
 */
static long __attribute__((noinline))
ms_rawrow(int y, const short *sxs, const short *sxe, int ns)
{
	const magslopereq *r = msc.r;
	unsigned char *rowbase = (unsigned char *)r->frame +
		((intptr_t)ylookup[y] + r->frameoffset) * 2;
	const int ybase = (int)(((long long)y * r->gzd) >> 16);
	const int tw = msc.sh->tw, th = msc.sh->th;
	/* +hdshift: an HD sheet is 2^hdshift larger while holding the same
	   tile content, so the shift must be restored exactly. Without this
	   every HD wall and sky samples at half scale. */
	const int up2 = spanir_up(msc.sh->log2size, msc.sh->hdshift);
	long rowpx = 0;
	int si;

	for (si = 0; si < ns; si++) {
		const int xs = sxs[si], xe = sxe[si];
		int p = xs;

		magslope_spans++;
		while (p <= xe) {
			int len = xe - p + 1;
			unsigned int ua, va, ub, vb;
			int ml, du = 0, dv = 0, ld = 0;
			/* D8: raw mode keeps the literal cap (byte-identical
			   diagnostic path); IR mode uses the tunable one. */
			const int cap = msc.ir ? ms_ir_maxlen : 16;
			UWORD l0;

			if (len > cap)
				len = cap;
			ms_exact(r, p, ybase, &ua, &va, &ml);
			l0 = mag16_shadelight(ms_palidx(
				(int)(((long long)ms_krecip(ml) * r->vis) >> 24), r->shade));

			for (;;) {
				int ok = 1, k;

				if (len > 1) {
					int mb, d;

					ms_exact(r, p + len - 1, ybase, &ub, &vb, &mb);
					d = (int)(ub - ua);
					du = (d >= 0) ? (d / (len - 1)) : -((-d) / (len - 1));
					d = (int)(vb - va);
					dv = (d >= 0) ? (d / (len - 1)) : -((-d) / (len - 1));
					ld = ((int)mag16_shadelight(ms_palidx(
							(int)(((long long)ms_krecip(mb) * r->vis) >> 24),
							r->shade)) - (int)l0) / (len - 1);
				} else {
					du = dv = ld = 0;
				}
				if (len <= 2)
					break;
				for (k = 1; k < len - 1 && ok; k++) {
					unsigned int ec, ev2;
					int d2;

					ms_exact(r, p + k, ybase, &ec, &ev2, NULL);
					d2 = (int)(((ua + (unsigned int)(k * du)) >> (32 - r->logx))
							& (tw - 1))
					   - (int)((ec >> (32 - r->logx)) & (tw - 1));
					if (d2 < 0) d2 = -d2;
					if (d2 > tw - d2) d2 = tw - d2;
					if (d2 > 1) { ok = 0; break; }
					d2 = (int)(((va + (unsigned int)(k * dv)) >> (32 - r->logy))
							& (th - 1))
					   - (int)((ev2 >> (32 - r->logy)) & (th - 1));
					if (d2 < 0) d2 = -d2;
					if (d2 > th - d2) d2 = th - d2;
					if (d2 > 1) { ok = 0; break; }
				}
				if (ok)
					break;
				len >>= 1;
				magslope_fine++;
			}

			ms_do(rowbase, y, ybase, p, len, ua, va,
				(du >= 0) ? (du >> msc.shu) : -((-du) >> msc.shu),
				(dv >= 0) ? (dv >> msc.shv) : -((-dv) >> msc.shv),
				l0, (short)ld);
			rowpx += len;
			p += len;
		}
	}
	(void)up2;
	return rowpx;
}

/*
 * The slope gate. All or nothing per grouscan call: any decline routes the
 * whole plane to the classic column loop.
 */
int magslope_scan(const magslopereq *r)
{
	mag16sheet *sh;
	int c, y, ymin = 0x7fffffff, ymax = -0x7fffffff;
	unsigned int pt0 = 0, pt1 = 0;
	/*
	 * Fas C PR2 D5/D7: precedence is "raw wins when magslope_on is set,
	 * IR otherwise" -- ir_mode is true only when the raw diagnostic is
	 * off AND the IR flag is on, so DUKESLOPERAW=1 still runs the raw
	 * path byte-identically regardless of DUKESLOPEIR (the new flag,
	 * opt-out, default ON -- D7), and setting DUKESLOPEIR=0 explicitly
	 * (with DUKESLOPERAW also off) reproduces the pre-PR2 decline
	 * exactly, since the entry gate below then behaves exactly as its
	 * single `!magslope_on` condition did before this change (see the
	 * entry gate below). Read once per call; every decline/success site
	 * downstream uses it to attribute itself to the new "mag16 ir
	 * slope:" report line (D10) in addition to (not instead of) the
	 * existing shared magslope_* counters below, which keep counting
	 * declines/planes for the whole mechanism exactly as they always
	 * have (F4: these gates are frame-invariant and sit before any
	 * raw/IR branch decision).
	 */
	int ir_mode;
	/* Codex review round 1: snapshot of m16ir_slope_pieces/px taken
	   right before mag16_ir_mark() below, so a CLEAN evof rollback (see
	   the evof handling further down) can restore them exactly -- see
	   that comment for why the drain-lost sub-case cannot be restored
	   this precisely. */
	long mark_pieces = 0, mark_px = 0;

	if ((!magslope_on && !mag16_ir_slope_on)
	 || !mag16_on || r->pal != 0 || r->dax2 < r->dax1) {
		magslope_rej++;
		return 0;
	}
	ir_mode = !magslope_on && mag16_ir_slope_on;
	/*
	 * Opus review round 1, P1: mag16_ir_slope_span()'s own duke16live
	 * guard (mag16.c) sits BELOW the accept decision -- it silently
	 * no-ops per piece instead of declining, so with only that guard a
	 * duke16live-false render (setviewtotile()'s quicksave/security-
	 * camera/tilt-buffer path, same offscreen-render family the flats
	 * duke16live fix already covers) would have every ms_do call for
	 * this plane append nothing while magslope_scan still returns 1,
	 * leaving the plane undrawn by EITHER pipeline. Flats/floor sprites
	 * avoid exactly this by declining at open time (mag16_ir_flatopen/
	 * mag16_ir_fsopen, mag16.c) before their own per-row calls ever
	 * run. Decline here, at plane level, for the same reason -- but
	 * ONLY for the IR path: raw mode (magslope_on) has never checked
	 * duke16live (F16) and must stay byte-identical (D11).
	 */
	if (ir_mode) {
		extern int duke16live;
		if (!duke16live) {
			magslope_rej++;
			return 0;
		}
	}
	/*
	 * ANIMATED TILES DECLINE UNCONDITIONALLY (wr15). An animated plane
	 * cycles picnums; if any frame of the cycle lacks a sheet (m16full
	 * budget, cached negative), accept/decline ALTERNATES in animation
	 * rhythm -- and the two pipelines render the same tile visibly
	 * differently (DXT1 + light curve vs palette): the reported per-frame
	 * texture flicker. Consistency beats optimisation: the whole cycle
	 * renders classic.
	 */
	if (r->anim) {
		magslope_rej++;
		magslope_rej_anim++;
		if (ir_mode) m16ir_slope_decl_anim++;
		return 0;
	}
	sh = mag16_sheet(r->picnum, 0);
	if (!sh || sh->logw < 0 || sh->logh < 0
	 || sh->logw != r->logx || sh->logh != r->logy) {
		magslope_rej++;
		magslope_rej_sheet++;
		if (ir_mode) m16ir_slope_decl_sheet++;
		return 0;
	}

	if (mw_rawprof)
		pt0 = mw_ccc();

	/* Column extents, exactly the classic loop's (engine.c grouscan):
	   ceiling: [umost, min(dmost,uplc)-1]; floor: [max(umost,dplc), dmost-1].
	   Stored as [t, b) like the wall path. */
	for (c = r->dax1; c <= r->dax2; c++) {
		int t, b;

		if (r->dastat == 0) {
			t = r->umost[c];
			b = r->dmost[c]; if (r->uplc[c] < b) b = r->uplc[c];
		} else {
			t = r->umost[c]; if (r->dplc[c] > t) t = r->dplc[c];
			b = r->dmost[c];
		}
		mwr_t[c] = (short)t; mwr_b[c] = (short)b;
		if (t < b) {
			if (t < ymin) ymin = t;
			if (b > ymax) ymax = b;
		}
	}
	if (ymax <= ymin) {
		magslope_planes++;
		if (ir_mode) m16ir_slope_planes++;
		/* D9: checkmode's "classic always draws" contract, same as the
		   occluded case costs nothing either way in pixels (there is
		   nothing here for either pipeline to draw) but keeps the
		   contract uniform, matching mw_skyir's own occluded return. */
		return (ir_mode && mag16_ir_checkmode) ? 0 : 1;
	}
	/*
	 * NO bz GATE (wr16). wr15's plane-level bz decline was the flicker:
	 * planes near the positivity margin flipped accept/decline per frame
	 * with camera motion, and the two pipelines render the same tile
	 * VISIBLY differently (DXT1 + light curve vs palette) -- counter
	 * evidence anim 0 / sheet 0 / bz 150-153 with texmis 0. The gate was
	 * caution, not need: classic slopevlin itself draws bz <= 0 rows
	 * through krecip's defined zero/negative branches (engine.c:898-903),
	 * ms_krecip replicates them verbatim, and such rows always fail the
	 * ifine test (negative/huge i reads as huge unsigned) so they route
	 * to the ANCHORED 2-px path, which follows the classic values exactly
	 * -- simulated at 0 mismatches over 49450 px of bz <= 0 rows (s37).
	 *
	 * THE GENERAL LESSON (coordinator's, worth its ink): every
	 * accept/decline boundary that can flip per frame is a flicker source
	 * as long as the two pipelines are not pixel-identical IN COLOUR --
	 * coordinate exactness is not enough. Plane-level declines must
	 * depend only on FRAME-INVARIANT properties (tile identity, pal,
	 * pow2, animation), never on view geometry.
	 */
	magslope_rows += ymax - ymin;

	/* event chains (the wr12 machinery, shared arrays) */
	{
		int h = ymax - ymin;

		for (c = 0; c <= h; c++) {
			mwe_onh[c] = -1;
			mwe_offh[c] = -1;
		}
		for (c = r->dax2; c >= r->dax1; c--) {
			if (mwr_t[c] < mwr_b[c]) {
				int yo = mwr_t[c] - ymin, yf = mwr_b[c] - ymin;

				if (yf > h) yf = h;
				mwe_on[c] = mwe_onh[yo]; mwe_onh[yo] = (short)c;
				mwe_off[c] = mwe_offh[yf]; mwe_offh[yf] = (short)c;
			}
		}
	}

	msc.r = r; msc.sh = sh;
	/* spanir_flat_shift, not a hand-copy of its expression (Opus review
	   round 2, P2): this conversion shifts the classic 32-bit coordinate
	   DOWN by a term containing log2size, which cancels log2size out of
	   the sheet texel, so it does not inherit the HD compensation the way
	   the wall path's `u = arttexel << up` does. The judge shifts here
	   (up2, above) already assume the corrected coordinate. */
	msc.shu = spanir_flat_shift(sh->log2size, r->logx, sh->hdshift);
	msc.shv = spanir_flat_shift(sh->log2size, r->logy, sh->hdshift);
	msc.ir = ir_mode;
	/* D5: skip the per-row mag16_pace call (and its profiling bracket) in
	   IR mode -- pacing happens at drain time for every IR class, not
	   per raw-register poke. */
	msc.paceon = (mw_rawcheck || ir_mode) ? 0 : mag16_pace_get();

	if (mw_rawprof) {
		pt1 = mw_ccc();
		mwp_cyc[2][0] += pt1 - pt0;
	}

	if (!mw_rawcheck && !ir_mode)
		mag16_rawbatch(sh);
	/*
	 * D6: ONE mark for the whole call, taken after every decline gate
	 * above and before the row loop's first ms_rawrow/ms_do call (the
	 * first possible append) -- mirrors mw_rawscan's own D13 mark
	 * (magpoly.c, mag16_ir_mark/rollback is a single global mark, not a
	 * stack). magslope_scan is not called from within mw_rawscan's own
	 * marked window (grouscan and wallscan/parascan run sequentially,
	 * never nested -- F5/F10), so owning the mark here for this call's
	 * duration is safe.
	 */
	if (ir_mode) {
		mark_pieces = m16ir_slope_pieces;
		mark_px = m16ir_slope_px;
		mag16_ir_mark();
	}

	{
		int fallback = 0;
		/*
		 * D6, comment corrected per Opus review round 2 (the previous
		 * wording claimed IR mode has no brute-force fallback block;
		 * the block below IS reachable code IR mode shares with raw
		 * mode -- what actually keeps IR mode out of it is control
		 * flow: `ir_mode` routes an mw_span_on/off failure to `evof`
		 * instead of `fallback` below, via a `break` that leaves the
		 * `while` before `fallback = 1` can run, so `fallback` never
		 * becomes true while ir_mode is set. The result is an
		 * all-or-nothing decline instead of the raw path's per-row
		 * fallback-and-keep-drawing. This IS a frame-invariance
		 * exception the function's own "THE GENERAL LESSON" comment
		 * above would otherwise forbid (an mwe overflow is a
		 * view-geometry-dependent condition, so this decline could in
		 * principle flip per frame) -- accepted anyway (plan A4):
		 * correctness first, and the alternative (drawing through the
		 * IR on overflow, like the raw path does) would need its own
		 * per-row fallback mechanism this PR does not build. Measured
		 * evof 0 in every raw-path lap to date; the next hardware
		 * session's report line (D10) is what actually closes this.
		 */
		int evof = 0;

		mns = 0;
		for (y = ymin; y < ymax; y++) {
			long rowpx;

			if (!fallback) {
				int ec = mwe_onh[y - ymin];

				while (ec >= 0) {
					if (!mw_span_on(ec)) {
						if (ir_mode) { evof = 1; break; }
						fallback = 1; magwall_raw_evof++; break;
					}
					ec = mwe_on[ec];
				}
				if (evof) break;
				ec = mwe_offh[y - ymin];
				while (!fallback && ec >= 0) {
					if (!mw_span_off(ec)) {
						if (ir_mode) { evof = 1; break; }
						fallback = 1; magwall_raw_evof++; break;
					}
					ec = mwe_off[ec];
				}
				if (evof) break;
			}
			if (fallback) {
				static short zsx[MW_MAXSP * 4], zse[MW_MAXSP * 4];
				int fn = 0;

				c = r->dax1;
				while (c <= r->dax2 && fn < MW_MAXSP * 4) {
					while (c <= r->dax2 && !(mwr_t[c] <= y && y < mwr_b[c])) c++;
					if (c > r->dax2) break;
					zsx[fn] = (short)c;
					while (c <= r->dax2 && mwr_t[c] <= y && y < mwr_b[c]) c++;
					zse[fn++] = (short)(c - 1);
				}
				rowpx = ms_rawrow(y, zsx, zse, fn);
			} else if (mns > 0)
				rowpx = ms_rawrow(y, msx, mse, mns);
			else
				rowpx = 0;

			if (msc.paceon && rowpx > 0) {
				unsigned int pd0 = 0;

				if (mw_rawprof)
					pd0 = mw_ccc();
				mag16_pace(rowpx);
				if (mw_rawprof)
					mwp_cyc[2][3] += mw_ccc() - pd0;
			}
		}
		if (evof) {
			/*
			 * D6, REVISED per Opus review round 1, P2 (evidence in the
			 * handover): the original design read a rollback() report of
			 * "mark lost to a drain" as "everything up to here is safely
			 * on hardware, decline nothing further" and returned 1. That
			 * is false. ms_rawrow only appends row y AFTER mw_span_on/off
			 * has succeeded for row y (above), so evof breaking the loop
			 * leaves row y_evof itself and every row after it
			 * (y_evof..ymax) completely unattempted -- never appended at
			 * all, drain or no drain. Combined with rollback()'s own
			 * "lost to a drain" branch discarding whatever WAS appended
			 * after the last auto-drain but before y_evof (mag16.c), the
			 * real gap when a pool-overflow drain and this event-chain
			 * overflow coincide is every row from the last auto-drain
			 * through ymax -- not just the appended-but-undrained tail
			 * F10 assumed. There is no cheap way to identify exactly
			 * which rows that band covers from here, so the safe
			 * correction is to always decline to classic on evof now,
			 * regardless of rollback()'s report -- classic redrawing the
			 * prefix that WAS already committed to hardware is redundant
			 * work (same accepted-cost class as the raw path's own
			 * fallback-and-keep-drawing decline elsewhere in this
			 * function), which is strictly better than a silently
			 * undrawn band of stale framebuffer content.
			 *
			 * Codex review round 1, P2: "redundant work" is not the only
			 * hazard in the drain-lost sub-case -- mag16_ir_drain()'s
			 * Maggie writes for the auto-drained prefix are DMA, not
			 * synchronous, and F15's "CPU fallbacks never overlap
			 * hardware spans, so no barrier is needed" invariant does
			 * NOT hold here: this is the one place a CPU fallback
			 * (classic, about to redraw the whole plane) targets the
			 * SAME pixels a just-submitted hardware batch is still
			 * writing. mag16_barrier()'s own comment documents exactly
			 * this class of race ("everything the CPU draws after a
			 * barrier ... writes the very pixels Maggie has just
			 * filled"). Barrier before declining, but ONLY in the
			 * drain-lost sub-case -- a clean rollback never submitted
			 * anything to hardware for this call, so there is nothing to
			 * wait for.
			 *
			 * Codex review round 1, P2 (second finding): pieces/px are
			 * bumped at APPEND time (mag16_ir_slope_span), so a clean
			 * rollback -- which undoes every append since the mark, none
			 * of which ever reached hardware -- must restore them
			 * exactly, or D10's "pieces" economics line overcounts by
			 * whatever this call appended before evof struck. The
			 * drain-lost sub-case cannot be restored this precisely
			 * (there is no cheap way to attribute exactly how many of
			 * the appended-since-mark pieces made it into the auto-drain
			 * vs. were discarded by rollback, same limitation as the row
			 * question above) and is left counted -- a bounded overcount
			 * in an already-rare sub-case, not hidden.
			 */
			if (mag16_ir_rollback()) {
				magslope_ir_partial++;
				mag16_barrier();
			} else {
				m16ir_slope_pieces = mark_pieces;
				m16ir_slope_px = mark_px;
			}
			magslope_rej++;
			magslope_rej_evof++;
			return 0;
		}
	}
	if (mw_rawprof)
		mwp_cyc[2][1] += mw_ccc() - pt1;

	magslope_planes++;
	if (ir_mode) m16ir_slope_planes++;
	/*
	 * D9: ir_mode's own checkmode judged every piece at append time
	 * above (ms_ir_judge_piece) instead of calling mag16_ir_slope_span,
	 * so nothing was appended -- return 0 here too, same "judge only:
	 * classic draws the frame" contract as the existing mw_rawcheck
	 * line right below it.
	 *
	 * Opus review round 1, P2: `mw_rawcheck` (DUKEWALLRAWCHECK) is a
	 * WALL-diagnostic flag this function has always also read for its
	 * OWN raw-mode differential -- harmless pre-PR2 because this
	 * function was unreachable unless magslope_on was set, so
	 * mw_rawcheck and "we are in raw mode" were never independent here.
	 * Post-PR2 that is no longer true: DUKESLOPEIR defaults ON, so a
	 * DUKEWALLRAWCHECK=1 run testing ONLY the wall path (DUKESLOPERAW
	 * unset) would reach this line with ir_mode true and mw_rawcheck
	 * true, appending real IR spans above (ms_do's `msc.ir` branch,
	 * which does not read mw_rawcheck at all) and then returning 0 here
	 * unconditionally -- classic would redraw the same plane a second
	 * time, and the appended spans were never marked/rolled back (this
	 * function's own mark is only rolled back on evof). Gate mw_rawcheck
	 * on !ir_mode so it keeps affecting only the raw-mode branch it was
	 * always meant for; ir_mode's own judge-only contract is
	 * mag16_ir_checkmode alone, matching sky/wall's precedent.
	 */
	if ((!ir_mode && mw_rawcheck) || (ir_mode && mag16_ir_checkmode))
		return 0;			/* judge only: classic draws the frame */
	return 1;
}

/*****************************************************************************/
/* S2: sky span IR builder (plan D7). Exact-u generator, no pass A, no      */
/* validation search -- v reuses mw_rawrow's certified conversion verbatim, */
/* row extraction reuses mw_rawrun's event-chain machinery (same shared     */
/* scratch arrays; sky runs sequentially with wall/slope runs, never        */
/* concurrent, exactly as today). Declines fall through to mw_rawrun.       */
/*****************************************************************************/

/* mulscale16(a,d) reimplemented locally -- magpoly.c does not include
 * pragmas.h (engine.c does, directly). (int32)(((int64)a*d)>>16) is the
 * SAME arithmetic-shift semantics pragmas.h's asm implements on every
 * platform (the Build engine's universal mulscale contract) -- used only
 * to reproduce n = mulscale16(xdimenrecip, viewingrange), the identical
 * per-bunch constant parascan computes from the identical two globals,
 * not an independently-derived value. */
static int32_t mw_mulscale16(int32_t a, int32_t d)
{
	return (int32_t)(((int64_t)a * (int64_t)d) >> 16);
}

extern int xdimenrecip, halfxdimen;
extern short globalang;
extern unsigned char picsiz[MAXTILES];

/* Per-run generator constants, hoisted out of the row/piece loops. */
static struct {
	const magwallreq *r;
	mag16sheet *sh;
	int32_t n, du824, xpan;
	int up, s, shft, zd, horiz, vinc;
	unsigned int thper, umask;
	int th;
	unsigned short light;
} skc;

/* One emitted piece: append through mag16_ir_sky_span, and under
 * DUKEIRCHECK judge every pixel against classic reference computed from
 * r->lwal[]/r->swal[] -- an INDEPENDENT per-column recomputation, not the
 * hoisted skc.vinc the emission itself used (D9's "classic reference,
 * computed with the CLASSIC arithmetic, not the IR's"). */
static void mw_skyir_piece(int y, int x0, int len)
{
	unsigned char *rowbase = (unsigned char *)skc.r->frame +
		((intptr_t)ylookup[y] + skc.r->frameoffset) * 2;
	int yterm = y - skc.horiz + 1;
	int64_t A0 = spanir_sky_A(x0, halfxdimen, skc.n, globalang);
	uint32_t u824 = spanir_sky_u824(A0, skc.s, skc.up, skc.xpan);
	uint32_t vp0 = (uint32_t)(skc.zd + skc.vinc * yterm);
	uint32_t vpx = vp0 % skc.thper;
	uint32_t v824 = (skc.shft >= 0) ? (vpx >> skc.shft) : (vpx << (-skc.shft));

	mag16_ir_sky_span(skc.sh, (void *)(rowbase + (intptr_t)x0 * 2),
		(unsigned int)len, u824, v824, skc.du824, skc.light);

	if (mag16_ir_checkmode) {
		int i;

		for (i = 0; i < len; i++) {
			int c = x0 + i;
			unsigned hu = spanir_hw_texel(u824, skc.du824, i, skc.up,
				skc.sh->logw);
			unsigned cu = ((unsigned)skc.r->lwal[c] + (unsigned)skc.xpan)
				& skc.umask;
			unsigned du = spanir_wrapdiff(hu, cu, skc.umask);
			int32_t vinc_c = skc.r->swal[c] * skc.r->yscale;
			unsigned hv = (unsigned)((v824 >> skc.up) % (unsigned)skc.th);
			unsigned cv = spanir_sky_v_texel(skc.zd, vinc_c, yterm,
				skc.thper, skc.shft, skc.up, skc.th);
			unsigned dv = spanir_moddiff(hv, cv, (unsigned)skc.th);
			int dl = (int)skc.light - (int)mag16_shadelight(mw_shadeidx(skc.r, c));

			m16ir_sky_chk_px++;
			if (du == 1) m16ir_sky_chk_u1++; else if (du > 1) m16ir_sky_chk_uh++;
			if (dv == 1) m16ir_sky_chk_v1++; else if (dv > 1) m16ir_sky_chk_vh++;
			if (dl < 0) dl = -dl;
			if (dl > 256) m16ir_sky_chk_l++;
		}
	}
}

static int mw_skyir(const magwallreq *r, mag16sheet *sh, int vsh, int up,
	int a, int e)
{
	int32_t n, xpan;
	int k, s, shft, c, y, ymin, ymax, h;
	unsigned int thper, umask;
	unsigned short light;
	int mid, fail;

	if (parallaxtype != 0) { m16ir_sky_decl_partype++; return 0; }
	if (r->pal != 0) { m16ir_sky_decl_pal++; return 0; }
	if (r->swal[a] != r->swal[e]) { m16ir_sky_decl_swal++; return 0; }
	if (sh->logw < 0) { m16ir_sky_decl_pow2++; return 0; }

	k = 11 - (picsiz[r->picnum] & 15) - pskybits;
	if (k < 0 || k > 11) { m16ir_sky_decl_k++; return 0; }
	/* -hdshift: see spanir_sky_s. `up` already carries +hdshift, which
	   corrects the xpan term of spanir_sky_u824 but NOT its A term. */
	s = spanir_sky_s(sh->log2size, k, sh->hdshift);
	if (s < 0) { m16ir_sky_decl_k++; return 0; }

	n = mw_mulscale16(xdimenrecip, viewingrange);
	xpan = r->xpanning;
	thper = (unsigned int)sh->th << (vsh + 16);
	shft = vsh + 16 - up;
	umask = (1u << sh->logw) - 1u;

	/* Mandatory 3-point self-check (D7): verifies the k/picsiz/piece-size
	 * assumptions against the classic path's OWN already-computed lplc
	 * values (r->lwal[]) at x1/mid/x2 of THIS run -- per run, not assumed
	 * once for the whole frame. */
	mid = (a + e) / 2;
	fail = 0;
	{
		int cols[3]; int ci;
		cols[0] = a; cols[1] = mid; cols[2] = e;
		for (ci = 0; ci < 3; ci++) {
			int64_t A = spanir_sky_A(cols[ci], halfxdimen, n, globalang);
			uint32_t u824c = spanir_sky_u824(A, s, up, xpan);
			unsigned genc = (unsigned)(u824c >> up) & umask;
			unsigned classicc = ((unsigned)r->lwal[cols[ci]] + (unsigned)xpan)
				& umask;
			if (spanir_wrapdiff(genc, classicc, umask) > 1) { fail = 1; break; }
		}
	}
	if (fail) { m16ir_sky_decl_selfcheck++; return 0; }

	light = mag16_shadelight(mw_shadeidx(r, a));

	skc.r = r; skc.sh = sh;
	skc.n = n; skc.du824 = spanir_sky_du824(n, s); skc.xpan = xpan;
	skc.up = up; skc.s = s; skc.shft = shft;
	skc.zd = r->zd; skc.horiz = r->horiz; skc.vinc = r->swal[a] * r->yscale;
	skc.thper = thper; skc.umask = umask; skc.th = sh->th;
	skc.light = light;

	/* Row extraction: the SAME event-chain machinery mw_rawrun uses
	 * (magpoly.c ~2495-2515), on the SAME shared scratch arrays -- sky
	 * runs sequentially with wall/slope runs, never concurrently. */
	ymin = 0x7fffffff; ymax = -0x7fffffff;
	for (c = a; c <= e; c++) {
		int t, b;
		MW_TB(r, c, t, b);
		mwr_t[c] = (short)t; mwr_b[c] = (short)b;
		if (t < ymin) ymin = t;
		if (b > ymax) ymax = b;
	}
	if (ymax <= ymin)
		return mag16_ir_checkmode ? 0 : 1;	/* fully occluded: nothing to draw */

	h = ymax - ymin;
	for (c = 0; c <= h; c++) { mwe_onh[c] = -1; mwe_offh[c] = -1; }
	for (c = e; c >= a; c--) {
		if (mwr_t[c] < mwr_b[c]) {
			int yo = mwr_t[c] - ymin, yf = mwr_b[c] - ymin;
			if (yf > h) yf = h;
			mwe_on[c] = mwe_onh[yo]; mwe_onh[yo] = (short)c;
			mwe_off[c] = mwe_offh[yf]; mwe_offh[yf] = (short)c;
		}
	}

	mns = 0;
	/*
	 * D14 (deletion commit): the mark/rollback pair that used to live
	 * here is gone -- mw_rawscan now takes ONE mark before its whole
	 * per-run loop (D13), and a mid-run decline here just returns 0.
	 * mag16_ir_mark/rollback is a single global mark, not a stack: a
	 * second mark taken here would silently supersede the request-level
	 * one and corrupt its rollback. The caller's request-scope rollback
	 * still undoes exactly what round 1 built this for -- earlier rows
	 * of THIS run left double-drawn by the old mw_rawrun fallback -- and
	 * now also correctly covers any earlier RUNS in the same request,
	 * which the old per-run mark could not.
	 */
	for (y = ymin; y < ymax; y++) {
		int ec, i;

		ec = mwe_onh[y - ymin];
		while (ec >= 0) {
			if (!mw_span_on(ec)) {
				m16ir_sky_decl_evof++;
				return 0;
			}
			ec = mwe_on[ec];
		}
		ec = mwe_offh[y - ymin];
		while (ec >= 0) {
			if (!mw_span_off(ec)) {
				m16ir_sky_decl_evof++;
				return 0;
			}
			ec = mwe_off[ec];
		}
		for (i = 0; i < mns; i++)
			mw_skyir_piece(y, msx[i], mse[i] - msx[i] + 1);
	}

	if (mag16_ir_checkmode)
		return 0;	/* judge only: classic draws the frame (D14 deletion
				   commit: no longer mw_rawrun -- see mw_rawscan) */
	magwall_raw_rows += ymax - ymin;
	return 1;	/* mw_rawscan's own tail counts magwall_walls once per wall */
}

/* Wall/masked judge counters (D9), owned by mag16_ir_report(); mw_wallir
   increments them (declared in mag16.h, defined in mag16.c). */
extern long m16ir_wchk_px, m16ir_wchk_u1, m16ir_wchk_uh, m16ir_wchk_v1,
	m16ir_wchk_vh, m16ir_wchk_l, m16ir_wchk_place;
extern long m16ir_mchk_px, m16ir_mchk_u1, m16ir_mchk_uh, m16ir_mchk_v1,
	m16ir_mchk_vh, m16ir_mchk_l, m16ir_mchk_place;
/* hd-recovery D4: the sheet sub-column judge's counters (new line in
   mag16_ir_report(); every existing line keeps its exact format, D11). */
extern long m16ir_wchk_s1, m16ir_wchk_sh, m16ir_mchk_s1, m16ir_mchk_sh;

/* magwall_wall_lenskip declared near the other magwall_* counters
   (~line 1170): D6's defensive counted skip, len>2047 (unreachable in
   practice, ydim <= 480), visible in magwall_report() rather than
   silently dropped. */

/*****************************************************************************/
/* S3 wall builder (D6): opaque solid walls, masked walls, wall sprites and */
/* face sprites as ONE exact vertical span per column -- no pass A, no      */
/* search, no per-run decline. Every gate that matters is frame-invariant   */
/* and sits at request level (magwall_scan's pow2 relaxation for masked,    */
/* mw_rawscan's sheet/pal/vsh gate below); this builder itself never        */
/* declines a column once it owns the request.                             */
/*****************************************************************************/

static int mw_wallir(const magwallreq *r, mag16sheet *sh, int vsh, int up,
	int a, int e)
{
	const int shft = vsh + 16 - up;
	const int pow2 = !sh->padded;
	/*
	 * hd-recovery D3/D4. hdsh is the sheet's own HD shift; the u below goes
	 * through spanir_wall_u824_hd(), which at hdsh == 0 is the legacy
	 * `(lwal+xpan)<<up) + (1<<(up-1))` bit for bit. usub is the wrap mask in
	 * SHEET texels (the ART mask scaled), for the sub-column judge -- the
	 * ART-texel judge below keeps uwrap unchanged.
	 */
	const int hdsh = sh->hdshift;
	unsigned int uwrap, vwrap, usub;
	int c;

	if (sh->padded) {
		/* The sheet's wrap expressed in ART texels, because the value it
		   masks came out of spanir_wrap_texel at `up` (Opus review round
		   3, P2 -- the same correction the floor-sprite judge needed).
		   Inert here either way: mw_wall_padsafe has already declined any
		   request whose raw texel reaches tw/th, so nothing this mask
		   could clip ever arrives. Kept consistent so the rule "a mask
		   used with `up` is in ART texels" holds without exception. */
		uwrap = vwrap = (1u << (sh->log2size - sh->hdshift)) - 1u;
		usub  = (1u << sh->log2size) - 1u;
	} else {
		uwrap = (unsigned int)sh->tw - 1u;
		vwrap = (unsigned int)sh->th - 1u;
		usub  = ((unsigned int)sh->tw << hdsh) - 1u;
	}

	/*
	 * D14 (deletion commit): mw_wallir no longer marks/rolls back itself.
	 * D13 lands here too -- mw_rawscan now marks ONCE, before its whole
	 * per-run loop (mag16_ir_mark/rollback is a single global mark, not a
	 * stack, so a SECOND mark taken inside a per-run builder would
	 * silently supersede the request-level one and corrupt an outer
	 * rollback). A decline here (len>2047, purely defensive -- ydim<=480
	 * makes it unreachable) just returns 0; the caller's request-scope
	 * rollback undoes whatever this or earlier runs in the SAME request
	 * already appended. The padded+masked wrap check that used to live
	 * here (round-1 P1) moved to mw_rawscan's own pre-pass (round-2
	 * review P1) for the same "declining just this run" reason.
	 */
	for (c = a; c <= e; c++) {
		int t, b, len;
		uint32_t u824, v824;
		int32_t vinc, vplc0, dv824;
		unsigned short light;
		ULONG dest;

		MW_TB(r, c, t, b);
		if (b <= t) continue;
		len = b - t;
		if (len > 2047) {
			magwall_wall_lenskip++;
			return 0;
		}

		u824 = spanir_wall_u824_hd(r->lwal[c], MW_LWALF(r, c),
			r->xpanning, up, hdsh);
		vinc = r->swal[c] * r->yscale;
		vplc0 = r->zd + vinc * (t - r->horiz + 1);
		v824 = spanir_wall_v824(vplc0, shft);
		dv824 = spanir_wall_dv824(vinc, shft);
		light = mag16_shadelight(mw_shadeidx(r, c));
		dest = (ULONG)((unsigned char *)r->frame +
			((intptr_t)ylookup[t] + r->frameoffset + c) * 2);

		if (mag16_ir_checkmode) {
			/*
			 * D9: every classic reference below is a FRESH expression
			 * reading r-> fields directly -- never u824/vinc/v824/dv824
			 * (the values just built above for the append), and never
			 * any per-run cached table (this builder keeps none). u is
			 * checked ONCE per column (D9: i-independent); v and
			 * placement are checked per pixel/per column respectively.
			 */
			unsigned hu = spanir_wrap_texel(u824, 0, 0, up, uwrap);
			unsigned cu = spanir_wall_classic_u(r->lwal[c], r->xpanning,
				sh->tw, pow2);
			unsigned du = spanir_wrapdiff(hu, cu, uwrap);
			/*
			 * hd-recovery D4: the SHEET sub-column, judged separately from
			 * the ART texel above. The ART judge cannot see this axis at
			 * all -- the sub-texel term is by construction too small to
			 * change u824 >> up -- so before this feature the whole
			 * horizontal half of an HD wall was unjudged. The reference is
			 * spanir_wall_classic_sub(), built from r->lwal/lwalf/xpanning
			 * and the classic wrap, never from u824 (D9).
			 */
			unsigned hs = spanir_wrap_texel(u824, 0, 0, up - hdsh, usub);
			unsigned cs = spanir_wall_classic_sub(r->lwal[c],
				MW_LWALF(r, c), r->xpanning, sh->tw, pow2, hdsh);
			unsigned ds = spanir_wrapdiff(hs, cs, usub);
			int idx_j = spanir_wall_classic_shade(r->shade, r->swal[c],
				r->vis, numpalookups);
			int dl = (int)light - (int)mag16_shadelight(idx_j);
			/*
			 * Placement judge (D9): a SECOND, independent MW_TB call
			 * (round-1 review P2: the first version reused the t/b
			 * locals from above, which is a tautology against len) --
			 * this catches local corruption/aliasing between the main
			 * MW_TB call and here, and the bounds check catches a
			 * corrupt frameoffset/ylookup that a same-formula recompute
			 * alone could not.
			 */
			int t2, b2;
			ULONG expect_dest;
			int expect_len;
			ULONG frame_lo = (ULONG)(unsigned char *)r->frame;
			ULONG frame_hi = frame_lo + (ULONG)r->xdim * (ULONG)r->ydim * 2u;
			int oob;
			int i;

			MW_TB(r, c, t2, b2);
			expect_dest = (ULONG)((unsigned char *)r->frame +
				((intptr_t)ylookup[t2] + r->frameoffset + c) * 2);
			expect_len = b2 - t2;
			oob = (dest < frame_lo || dest >= frame_hi);

			if (dl < 0) dl = -dl;

			/*
			 * D9: first 20 soft / 50 total mismatches logged as irchk:
			 * lines with picnum, c, y, expected vs got (rawchk pattern,
			 * magpoly.c mw_rawrow ~2060-2068) -- a Fable-final-pass
			 * finding: the counters existed but the log lines a
			 * hardware R1 investigation would actually need did not.
			 */
			if (r->masked) {
				if (du == 1) m16ir_mchk_u1++; else if (du > 1) m16ir_mchk_uh++;
				if (ds == 1) m16ir_mchk_s1++; else if (ds > 1) m16ir_mchk_sh++;
				if (dl > 256) m16ir_mchk_l++;
				if (expect_dest != dest || expect_len != len || oob)
					m16ir_mchk_place++;
				if ((du > 1 || ds > 1 || dl > 256 || expect_dest != dest
				     || expect_len != len || oob
				     || ((du || ds) && m16ir_mchk_logged < 20))
				    && m16ir_mchk_logged < 50) {
					m16ir_mchk_logged++;
					buildprintf("irchk: masked pic %d c %d y %d | "
						"u %u/%u | l %d | place %u/%u len %d/%d oob %d\n",
						r->picnum, c, t, hu, cu, dl,
						(unsigned)dest, (unsigned)expect_dest,
						len, expect_len, oob);
					/* D11: the line above keeps its exact previous format;
					   the sub-column is NEW information, so it is a new
					   line. */
					if (ds)
						buildprintf("irchk: masked hd pic %d c %d y %d | "
							"sub %u/%u\n", r->picnum, c, t, hs, cs);
				}
			} else {
				if (du == 1) m16ir_wchk_u1++; else if (du > 1) m16ir_wchk_uh++;
				if (ds == 1) m16ir_wchk_s1++; else if (ds > 1) m16ir_wchk_sh++;
				if (dl > 256) m16ir_wchk_l++;
				if (expect_dest != dest || expect_len != len || oob)
					m16ir_wchk_place++;
				if ((du > 1 || ds > 1 || dl > 256 || expect_dest != dest
				     || expect_len != len || oob
				     || ((du || ds) && m16ir_wchk_logged < 20))
				    && m16ir_wchk_logged < 50) {
					m16ir_wchk_logged++;
					buildprintf("irchk: wall pic %d c %d y %d | "
						"u %u/%u | l %d | place %u/%u len %d/%d oob %d\n",
						r->picnum, c, t, hu, cu, dl,
						(unsigned)dest, (unsigned)expect_dest,
						len, expect_len, oob);
					/* D11: the line above keeps its exact previous format;
					   the sub-column is NEW information, so it is a new
					   line. */
					if (ds)
						buildprintf("irchk: wall hd pic %d c %d y %d | "
							"sub %u/%u\n", r->picnum, c, t, hs, cs);
				}
			}

			for (i = 0; i < len; i++) {
				unsigned hv = spanir_wrap_texel(v824, dv824, i, up, vwrap);
				int32_t vinc_j = r->swal[c] * r->yscale;
				unsigned cv = spanir_wall_classic_v(r->zd, vinc_j,
					(t + i) - r->horiz + 1, r->shiftval, sh->th, pow2);
				unsigned dv = spanir_wrapdiff(hv, cv, vwrap);

				if (r->masked) {
					m16ir_mchk_px++;
					if (dv == 1) m16ir_mchk_v1++;
					else if (dv > 1) m16ir_mchk_vh++;
					if ((dv > 1 || (dv && m16ir_mchk_logged < 20))
					    && m16ir_mchk_logged < 50) {
						m16ir_mchk_logged++;
						buildprintf("irchk: masked pic %d c %d y %d | "
							"v %u/%u\n", r->picnum, c, t + i, hv, cv);
					}
				} else {
					m16ir_wchk_px++;
					if (dv == 1) m16ir_wchk_v1++;
					else if (dv > 1) m16ir_wchk_vh++;
					if ((dv > 1 || (dv && m16ir_wchk_logged < 20))
					    && m16ir_wchk_logged < 50) {
						m16ir_wchk_logged++;
						buildprintf("irchk: wall pic %d c %d y %d | "
							"v %u/%u\n", r->picnum, c, t + i, hv, cv);
					}
				}
			}
		}

		/*
		 * Round-1 review P1: append UNCONDITIONALLY, matching the S2
		 * flat/sky precedent (mag16_ir_flatspan/mag16_ir_sky_span always
		 * append; only the DRAIN differs between judge and emit). The
		 * previous version appended nothing in check mode, so no V/VM
		 * run ever existed at drain time and mag16_ir_drain's class<->
		 * modulo integrity counter (D9) could never fire.
		 */
		mag16_ir_vspan(sh, (void *)dest, (unsigned int)len, u824, v824,
			dv824, light, r->masked);
	}

	return mag16_ir_checkmode ? 0 : 1;
}

/*
 * Round-2 review P1: is a masked+padded run safe to wrap against the
 * SHEET mask at all? A padded sheet does not replicate its tile
 * (mag16_build_base copies it once into the corner), so any column whose
 * u or v walk reaches the tile's real edge would sample transparent
 * padding instead of wrapping -- correct for a sprite (never wraps by
 * construction, brief section 4) but WRONG for a masked wall, which can
 * pan/repeat past a non-pow2 tile's real width exactly like an opaque
 * wall. u is checked once per column (constant down it); v at both
 * endpoints of [0,len) (monotone: dv824 has one sign for the whole
 * column, and ydim<=480 keeps len*|vinc| far short of the 32-bit walk
 * wrapping past its own endpoints). O(1) per column, not a search --
 * the same class of check the builder's own per-column loop already does.
 *
 * MUST be called before anything owns this request: round 1 called an
 * equivalent check from inside mw_wallir and declined just the ONE run on
 * failure, which fell through to mw_rawrun -- which wraps against the
 * IDENTICAL sheet mask and has the IDENTICAL defect, just relocated, not
 * fixed. The caller (mw_rawscan) declines the WHOLE request instead, so
 * classic maskwallscan (which wraps correctly, %tsizx/%tsizy) owns it.
 */
static int mw_wall_padsafe(const magwallreq *r, mag16sheet *sh, int vsh,
	int up, int a, int e)
{
	const int shft = vsh + 16 - up;
	int c;

	for (c = a; c <= e; c++) {
		int t, b, len;
		uint32_t u824, v824;
		int32_t vinc, vplc0, dv824;
		unsigned traw_u, traw_v0, traw_v1;

		MW_TB(r, c, t, b);
		if (b <= t) continue;
		len = b - t;
		if (len > 2047) continue;	/* mw_wallir's own skip counts it */

		u824 = spanir_wall_u824_hd(r->lwal[c], MW_LWALF(r, c),
			r->xpanning, up, sh->hdshift);
		vinc = r->swal[c] * r->yscale;
		vplc0 = r->zd + vinc * (t - r->horiz + 1);
		v824 = spanir_wall_v824(vplc0, shft);
		dv824 = spanir_wall_dv824(vinc, shft);

		/*
		 * The RAW (unwrapped) texel index, reusing spanir_wrap_texel
		 * (spanir_math.h, already host-golden/swept for S3) with an
		 * all-ones mask instead of a fresh shift here -- the same
		 * shared, tested primitive the append path and the judge both
		 * use, not a fourth independent reimplementation of >>up.
		 */
		/*
		 * hd-recovery D5. This test is still the right one, and still in
		 * ART texels: spanir_wall_u824_hd()'s sub-texel term is by
		 * construction below one ART texel, so `u824 >> up` is the same
		 * value the pre-recovery expression produced. And since the offset
		 * is 0..255, the SHEET sub-column it selects is
		 * traw_u*2^hdshift + fhd with fhd <= 2^hdshift-1, i.e. strictly
		 * inside the 2x image of the ART texel this test accepts -- so a
		 * request that passes here can never address the sheet's padding,
		 * exactly as before. (tools/spanir_host.c sweeps the containment.)
		 */
		traw_u = spanir_wrap_texel(u824, 0, 0, up, 0xFFFFFFFFu);
		traw_v0 = spanir_wrap_texel(v824, dv824, 0, up, 0xFFFFFFFFu);
		traw_v1 = spanir_wrap_texel(v824, dv824, len - 1, up, 0xFFFFFFFFu);
		if (traw_u >= (unsigned)sh->tw || traw_v0 >= (unsigned)sh->th
		    || traw_v1 >= (unsigned)sh->th)
			return 0;
	}
	return 1;
}

/*
 * The raw gate: called from magwall_scan once the wall has passed the shared
 * validation (pow2 tile, finite geometry, runs found). All or nothing, like
 * the library path: any decline routes the WHOLE wall to the span loops.
 */
static int mw_rawscan(const magwallreq *r, const int *rs, const int *re, int nrun)
{
	mag16sheet *sh;
	int vsh = r->shiftval - 16;
	int up, i;

	/* Same eligibility the vertical Maggie wall path enforces (a16.c
	   m16_try_wall_x): calibrated sheets exist for pal 0 only, and the
	   8.16 v conversion needs shiftval >= 16. mag16 must own a batch. */
	if (!mag16_on || r->pal != 0 || vsh < 0) {
		magwall_rej_raw++;
		return 0;
	}
	sh = mag16_sheet(r->picnum, r->masked);
	/*
	 * S5a Task 5: the `!sh` case is the mag16_sheet() NULL family Tasks
	 * 1-4 now instrument (m16_decl_full/negative/ineligible/allocfail/
	 * fade) -- split into its own counter so a future budget/probe-class
	 * event is attributable straight from a standard hardware log,
	 * without conflating it with the geometry-driven padded/log-mismatch
	 * decline below.
	 */
	if (!sh) {
		magwall_rej_rawsheet++;
		return 0;
	}
	/*
	 * A padded masked sheet has logw/logh of -1 on purpose (the tile is not
	 * a power of two) and that is fine here: the raw path wraps against the
	 * SHEET, which is. The logw test exists for tiles that really do wrap.
	 */
	if (!sh->padded && (sh->logw < 0 || (!r->issky && sh->logh < 0))) {
		magwall_rej_raw++;
		return 0;
	}
	/*
	 * Round-2 review P1: request-scoped, BEFORE any run is touched (frame-
	 * invariant accept/decline, plan quality obligation 4 -- this must not
	 * flip run-by-run or frame-by-frame for the same geometry). One
	 * picnum/sheet per request, so checking every run up front and
	 * declining the WHOLE request on any violation is both correct and
	 * cheap (same O(1)-per-column cost the runs would pay anyway).
	 */
	if (r->masked && sh->padded) {
		for (i = 0; i < nrun; i++) {
			if (!mw_wall_padsafe(r, sh, vsh,
					spanir_up(sh->log2size, sh->hdshift), rs[i], re[i])) {
				m16ir_wall_decl_padwrap++;
				magwall_rej_raw++;
				return 0;
			}
		}
	}
	/* Sky: the v start value is folded into the first tile copy with one
	   modulo in vplc space per segment; the tile period must fit 32 bits. */
	if (r->issky &&
	    ((unsigned long long)sh->th << (vsh + 16)) > 0xFFFFFFFFull) {
		magwall_rej_raw++;
		return 0;
	}
	/* +hdshift: an HD sheet is 2^hdshift larger while holding the same
	   tile content, so the shift must be restored exactly. Without this
	   every HD wall and sky samples at half scale. */
	up = spanir_up(sh->log2size, sh->hdshift);

	/*
	 * D14 (deletion commit): mw_rawrun is gone, so a run this request's
	 * IR builder declines has no separate hardware path left to draw it
	 * -- D13 lands here. The whole request either goes through the IR
	 * builder (sky: mw_skyir: walls/masked: mw_wallir) or it does not:
	 * ir_on is a REQUEST-level decision (r->issky and r->masked are both
	 * request-level fields, constant across every run in nrun), checked
	 * once instead of per run. If the relevant flag is off, classic owns
	 * the whole request immediately (D12) -- no mark needed, nothing was
	 * ever going to be appended.
	 */
	{
		int ir_on = r->issky ? mag16_ir_skyir_on
			: (r->masked ? mag16_ir_masked_on : mag16_ir_walls_on);
		if (!ir_on) {
			magwall_rej_raw++;
			return 0;
		}
	}

	/*
	 * D13: ONE mark for the whole request, taken here -- not inside
	 * mw_skyir/mw_wallir (mag16_ir_mark/rollback is a single global
	 * mark, not a stack, so marking again per run would silently
	 * supersede this one). Any run's decline outside check mode rolls
	 * back to here and hands the WHOLE request to classic, undoing
	 * whatever earlier runs in this same request already appended --
	 * nothing else can append between this mark and its rollback inside
	 * one magwall_scan call (single-threaded; the S2 round-3 verified
	 * pattern). In check mode, mw_skyir/mw_wallir returning 0 is the
	 * checkmode CONTRACT (append + judge, classic draws), not a decline:
	 * appends from every run stay, feeding the per-pixel judge and the
	 * drain-time class-integrity check.
	 */
	mag16_ir_mark();
	for (i = 0; i < nrun; i++) {
		int ok = r->issky
			? mw_skyir(r, sh, vsh, up, rs[i], re[i])
			: mw_wallir(r, sh, vsh, up, rs[i], re[i]);
		if (!ok && !mag16_ir_checkmode) {
			mag16_ir_rollback();
			/* S5a Task 5: split by class, same request-scope rollback
			   site -- was a single counter silently lumping sky and
			   wall/masked request-falls together. */
			if (r->issky) m16ir_sky_reqfall++;
			else m16ir_wall_reqfall++;
			return 0;
		}
	}

	magwall_raw_walls++;
	if (mag16_ir_checkmode)
		return 0;	/* judge only: classic draws the frame */
	magwall_walls++;
	return 1;
}

int magwall_scan(const magwallreq *r)
{
	int tsx, tsy, log2s = 0, i, nrun = 0, x, inrun = -1;
	int rs[MW_MAXRUN], re[MW_MAXRUN];
	UWORD txtr;

	if (!magwall_on || r->x2 < r->x1)
		return 0;
	if (mw_maxq && mw_qleft <= 0)
		return 0;			/* budget spent this frame: spans draw the rest */

	tsx = tilesizx[r->picnum];
	tsy = tilesizy[r->picnum];
	/*
	 * Power of two in BOTH axes. The sheet is square and pow2 with the tile
	 * repeated into it, and the hardware wraps u and v on the SHEET. That
	 * agrees with wrapping on the tile only when the tile size divides the
	 * sheet size, which for a repeated tile means a power of two. A 128x300
	 * sky would wrap at 512, not at 300, and smear at every repeat.
	 */
	{
		/* Sky (128x300): pow2 is required in x only -- horizontal rows never
		   WALK v, so the height never wraps on the sheet (section 24). The
		   quad/library path never takes sky at all. */
		int skyok = (r->issky && mw_raw && magwall_sky);
		/*
		 * S3 (plan D7): masked requests (masked walls, wall/face sprites)
		 * skip the tile pow2 requirement in BOTH axes -- their sheet may
		 * be a PADDED one (mag16sheet.padded), where the hardware wraps
		 * against the sheet's own pow2 size, not the tile's real
		 * (possibly non-pow2) size; a sprite never wraps within its own
		 * extent (brief section 4), so wrapping against the larger sheet
		 * mask is safe. Non-pow2 masked tiles then reach mw_rawscan,
		 * whose sheet gate (below in this file) already requires
		 * padded-or-valid-logs.
		 */
		int maskok = r->masked;
		if (tsx < 1 || tsy < 1
		 || (!maskok && (tsx & (tsx - 1)))
		 || (!skyok && !maskok && (tsy & (tsy - 1)))
		 || r->shiftval < 1 || r->shiftval > 31) {
			magwall_rej_size++;
			return 0;
		}
		if (r->issky && !skyok)
			return 0;
	}

	/*
	 * Find the runs and validate every column they contain BEFORE anything is
	 * emitted: a wallscan is all or nothing, because a half-drawn wall would
	 * leave the rest of it as last frame's pixels.
	 */
	for (x = r->x1; x <= r->x2 + 1; x++) {
		int t = 0, b = 0, vis = 0;
		if (x <= r->x2) {
			MW_TB(r, x, t, b);
			vis = (b > t);
		}
		if (vis) {
			double z = (double)r->swal[x];
			/* z > 0 is required for the divide; the yscale bound keeps the
			   engine's own int vinc from having wrapped, which is the only
			   case where its span output and ours would legitimately differ. */
			if (!(z > 0.0) || z * (double)r->yscale > 1.0e9
			                || z * (double)r->yscale < -1.0e9) {
				magwall_rej_geom++;
				return 0;
			}
			if (inrun < 0) inrun = x;
			continue;
		}
		if (inrun < 0) continue;
		if (nrun >= MW_MAXRUN) { magwall_rej_runs++; return 0; }
		rs[nrun] = inrun; re[nrun] = x - 1; nrun++;
		inrun = -1;
	}
	if (nrun == 0) {
		magwall_walls++;
		return 1;			/* fully occluded: the span path draws nothing too */
	}

	/*
	 * DUKEWALLRAW: the library-free path takes the wall here, after the
	 * shared validation but before anything library-flavoured (mp_texture
	 * builds maggie.library textures; the raw path uses mag16 sheets).
	 */
	if (mw_raw)
		return mw_rawscan(r, rs, re, nrun);

	txtr = mp_texture(r->picnum, r->pal, 0, &log2s);
	if (txtr == 0xFFFF) { magwall_rej_tex++; return 0; }

	/*
	 * The 16:9 path flips between two frames, so the target moves every frame.
	 *
	 * NO magScissor HERE. Its LVO is -300, far past -246, which is the highest
	 * offset this project has ever exercised against the INSTALLED
	 * maggie.library (maggiebench/libbench.c). Calling into a jump table that
	 * may be shorter than the source tree on disk is a jsr into nothing, and
	 * that is not a trade worth making to save a pixel of overshoot at the
	 * edge of a full-screen 3D view.
	 */
	if ((intptr_t)r->frame != mw_screen || r->xdim != mw_sx || r->ydim != mw_sy) {
		magSetScreenMemory((APTR)r->frame, (UWORD)r->xdim, (UWORD)r->ydim);
		mw_screen = (intptr_t)r->frame;
		mw_sx = r->xdim; mw_sy = r->ydim;
	}

	/*
	 * The bisecting modes. Both of these do every bit of the arithmetic and
	 * differ only in what reaches the hardware.
	 *   2 -- keep the picture correct (the span loops still run): isolates
	 *        "does the emitter's own maths hang or crawl".
	 *   3 -- claim the wall and draw nothing: isolates the library call.
	 */
	if (mw_mode == 2 || mw_mode == 3) {
		wvn = 0;
		for (i = 0; i < nrun; i++)
			mw_run(r, rs[i], re[i], tsx, tsy);
		wvn = 0;
		if (mw_mode == 3) { magwall_walls++; return 1; }
		return 0;
	}

	/*
	 * Bind BEFORE building. A wall wider than the vertex buffer flushes from
	 * inside mw_quad, and a flush that happens before magSetTexture submits
	 * against whatever texture was last bound -- or against 0xffff, where
	 * CanDraw() drops the batch silently and the wall is simply missing.
	 */
	mag16_poly_enter();
	magSetTexture(0, txtr);

	/*
	 * Mode 4 replaces the wall with a fixed screen-space square, submitted
	 * once: it isolates "is this library call usable at all from the classic
	 * renderer" from "is my geometry what it dislikes".
	 */
	wvn = 0;
	if (mw_mode == 4) {
		static int once = 0;
		if (once) { mag16_poly_leave(); return 0; }
		once = 1;
		mw_fixedquad();
	} else {
		for (i = 0; i < nrun; i++)
			mw_run(r, rs[i], re[i], tsx, tsy);
	}
	mw_flush();
	mag16_poly_leave();
	magwall_walls++;
	return 1;
}

#endif /* __AMIGA__ */
