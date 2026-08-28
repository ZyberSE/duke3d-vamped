/*
 * sheetpack -- offline DXT1 sheet-cache packer for Duke3D Vamped's Maggie path
 * (tasks/plan-msc2.md, decisions D1-D5; superseded MSC1 rules from
 * tasks/plan-s1-sheetpack.md where unchanged).
 *
 * Reads Duke3D's ART tiles + PALETTE.DAT (from loose files or a GRP) and
 * writes an MSC2 cache file: for every eligible tile, a full DXT1 mip
 * chain for masked=0 (if the tile's width is power-of-two) and masked=1
 * (always, for any 1..1024 tile). The base level of every chain is
 * byte-identical to engine/src/mag16.c's mag16_sheet() at brightness 0
 * (curpalettefaded == curpalette, verified via engine.c's britable[0]
 * being the identity map -- see tasks/handover-s1-sheetpack.md).
 *
 * Portable C99: every multi-byte field is assembled/read byte by byte, so
 * this runs unchanged on a little-endian host (building the cache) and on
 * the big-endian 68k target (should anyone want to pack on the Amiga
 * itself). No stdint-endian assumptions, no unaligned casts.
 *
 * Cache format MSC2 -- tasks/plan-msc2.md section 3, decisions D1-D3:
 * a 32-byte header (magic "MSC2", version 2, entrycount, indexoffset,
 * payloadoffset, payloadbytes, artcrc content ID, reserved), the same
 * 16-byte index records as MSC1 but with fileoffset now PAYLOAD-RELATIVE
 * and a multiple of 2048 (gaps zero-filled), and a content ID (artcrc)
 * that lets the runtime detect a package packed against different ART/
 * palette data and disable the cache wholesale instead of trusting it.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdarg.h>
#include <dirent.h>	/* D5 --manifest: scan a directory for loose *.MAP files */

#include "../engine/src/dxt1pack.h"
#include "../engine/src/msc_crc.h"
#include "../engine/src/hdart.h"

#define MAXTILES_TOOL 9216U		/* generous bound; largest known MAXTILES */
/* MSC_CRC_TILES comes from msc_crc.h -- shared with engine/src/mag16.c
   (D3; opus review round 3, P2). Deliberately NOT MAXTILES_TOOL. */
/* D1/D2: MSC2 payloads and payload-relative entry offsets are 2048-byte
   aligned, matching the runtime's Maggie texture alignment (decision A6). */
#define MSC_ALIGN 2048U

typedef unsigned char UBYTE;
typedef unsigned short UWORD;
typedef unsigned int ULONG;

/*****************************************************************************/
/* Byte-explicit field access -- portable on LE host and BE 68k target      */
/*****************************************************************************/

static ULONG get_u32le(const UBYTE *p)
{
	return (ULONG)p[0] | ((ULONG)p[1] << 8) | ((ULONG)p[2] << 16) | ((ULONG)p[3] << 24);
}
static UWORD get_u16le(const UBYTE *p)
{
	return (UWORD)(p[0] | (p[1] << 8));
}
static void put_u32be(UBYTE *p, ULONG v)
{
	p[0] = (UBYTE)(v >> 24); p[1] = (UBYTE)(v >> 16);
	p[2] = (UBYTE)(v >> 8);  p[3] = (UBYTE)v;
}
static void put_u16be(UBYTE *p, UWORD v)
{
	p[0] = (UBYTE)(v >> 8); p[1] = (UBYTE)v;
}

/* decision D3's artcrc engine + per-tile serialization live in
   msc_crc.h, shared verbatim with engine/src/mag16.c. */

static void fatal(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
	exit(1);
}

static int g_verbose = 0;
static ULONG g_artcrc = 0;	/* D3: computed in main() before it's needed for the header */

/*****************************************************************************/
/* Path helpers -- AmigaDOS paths use ':' as a volume/assign separator too  */
/*****************************************************************************/

static void path_dirname(const char *path, char *out, size_t outsz)
{
	size_t len = strlen(path);
	long i;
	for (i = (long)len - 1; i >= 0; i--) {
		if (path[i] == '/' || path[i] == ':') {
			size_t n = (size_t)i + 1;
			if (n >= outsz) n = outsz - 1;
			memcpy(out, path, n);
			out[n] = '\0';
			return;
		}
	}
	out[0] = '\0';
}

static void path_join(char *out, size_t outsz, const char *dir, const char *name)
{
	snprintf(out, outsz, "%s%s", dir, name);
}

/*****************************************************************************/
/* Whole-file reads                                                          */
/*****************************************************************************/

static int read_whole_file(const char *path, UBYTE **buf, long *len)
{
	FILE *f = fopen(path, "rb");
	long n;
	UBYTE *b;

	if (!f) return 0;
	if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return 0; }
	n = ftell(f);
	if (n < 0) { fclose(f); return 0; }
	if (fseek(f, 0, SEEK_SET) != 0) { fclose(f); return 0; }
	b = (UBYTE *)malloc((size_t)n > 0 ? (size_t)n : 1);
	if (!b) { fclose(f); return 0; }
	if (n > 0 && fread(b, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(b); return 0; }
	fclose(f);
	*buf = b; *len = n;
	return 1;
}

/*****************************************************************************/
/* GRP reading (KenSilverman format, decision-doc facts section)            */
/*****************************************************************************/

typedef struct { char name[13]; ULONG size; ULONG offset; } grpent;

typedef struct {
	FILE *f;
	grpent *ents;
	ULONG nents;
} grpfile;

static int grp_open(const char *path, grpfile *g)
{
	UBYTE hdr[16];
	ULONG i, dataoff;
	FILE *f = fopen(path, "rb");

	if (!f) return 0;
	if (fread(hdr, 1, 16, f) != 16 || memcmp(hdr, "KenSilverman", 12) != 0) {
		fclose(f);
		return 0;
	}
	g->nents = get_u32le(hdr + 12);
	g->ents = (grpent *)malloc(sizeof(grpent) * (g->nents ? g->nents : 1));
	if (!g->ents) { fclose(f); return 0; }

	dataoff = 16 + 16 * g->nents;
	for (i = 0; i < g->nents; i++) {
		UBYTE ent[16];
		if (fread(ent, 1, 16, f) != 16) { fclose(f); free(g->ents); return 0; }
		memcpy(g->ents[i].name, ent, 12);
		g->ents[i].name[12] = '\0';
		g->ents[i].size = get_u32le(ent + 12);
		g->ents[i].offset = dataoff;
		dataoff += g->ents[i].size;
	}
	g->f = f;
	return 1;
}

static int grp_read_member(grpfile *g, const char *name, UBYTE **buf, long *len)
{
	ULONG i;
	for (i = 0; i < g->nents; i++) {
		if (strcasecmp(g->ents[i].name, name) != 0) continue;
		*buf = (UBYTE *)malloc(g->ents[i].size ? g->ents[i].size : 1);
		if (!*buf) return 0;
		if (fseek(g->f, (long)g->ents[i].offset, SEEK_SET) != 0) { free(*buf); return 0; }
		if (g->ents[i].size > 0 &&
		    fread(*buf, 1, g->ents[i].size, g->f) != g->ents[i].size) {
			free(*buf); return 0;
		}
		*len = (long)g->ents[i].size;
		return 1;
	}
	return 0;
}

/* Loose file in dir overrides a same-named GRP member (decision 2). */
static int get_resource(const char *dir, grpfile *g, const char *name, UBYTE **buf, long *len)
{
	char path[600];
	path_join(path, sizeof path, dir, name);
	if (read_whole_file(path, buf, len)) return 1;
	if (g) return grp_read_member(g, name, buf, len);
	return 0;
}

/*****************************************************************************/
/* ART tiles                                                                 */
/*****************************************************************************/

static int tilesizx[MAXTILES_TOOL];
static int tilesizy[MAXTILES_TOOL];
static const UBYTE *tiledata[MAXTILES_TOOL];
/* D3: picanm is part of the artcrc content ID, alongside tilesizx/y and
   the raw palette. Zero-initialized (BSS), overwritten unconditionally
   for any tile an ART file's range covers -- same "even 0x0" semantics
   as tilesizx/y below and the engine's own loadpics(). */
static ULONG tilepicanm[MAXTILES_TOOL];

static void load_art_file(const UBYTE *buf, long len, const char *dbgname)
{
	ULONG version, localstart, localend, count, i, dataoff;

	if (len < 16) fatal("%s: truncated ART header", dbgname);
	version = get_u32le(buf + 0);
	if (version != 1) fatal("%s: unsupported ART version %lu", dbgname, (unsigned long)version);
	localstart = get_u32le(buf + 8);
	localend = get_u32le(buf + 12);
	if (localend < localstart) fatal("%s: localtileend < localtilestart", dbgname);
	count = localend - localstart + 1;
	if (count > MAXTILES_TOOL) fatal("%s: tile range too large (%lu tiles)", dbgname, (unsigned long)count);

	if (16 + count * 2 + count * 2 + count * 4 > (ULONG)len)
		fatal("%s: truncated ART tables", dbgname);

	dataoff = 16 + count * 8;
	for (i = 0; i < count; i++) {
		ULONG picnum = localstart + i;
		int w = (int)get_u16le(buf + 16 + i * 2);
		int h = (int)get_u16le(buf + 16 + count * 2 + i * 2);
		ULONG pa = get_u32le(buf + 16 + count * 4 + i * 4);
		long tsize = (long)w * (long)h;

		if (picnum >= MAXTILES_TOOL) {
			if (g_verbose) fprintf(stderr, "%s: picnum %lu beyond %u, skipped\n",
				dbgname, (unsigned long)picnum, MAXTILES_TOOL);
		} else {
			/*
			 * Match the engine's own ART loader (engine.c's loadpics):
			 * tilesizx/y/picanm are set from whatever this file says,
			 * unconditionally, even 0x0 -- so a later ART file can
			 * "erase" an earlier one's tile at the same picnum, exactly
			 * as it does in-game. Only the data pointer is conditional
			 * on there being data to point at.
			 */
			tilesizx[picnum] = w;
			tilesizy[picnum] = h;
			tilepicanm[picnum] = pa;
			if (w > 0 && h > 0) {
				if (dataoff + (ULONG)tsize > (ULONG)len)
					fatal("%s: tile data runs past end of file (picnum %lu)", dbgname, (unsigned long)picnum);
				tiledata[picnum] = buf + dataoff;
			} else {
				tiledata[picnum] = NULL;
			}
		}
		if (w > 0 && h > 0) dataoff += (ULONG)tsize;
	}
}

static void load_all_art(const char *dir, grpfile *g)
{
	int n;
	for (n = 0; n < 1000; n++) {
		char name[32];
		UBYTE *buf; long len;
		snprintf(name, sizeof name, "TILES%03d.ART", n);
		if (!get_resource(dir, g, name, &buf, &len)) break;
		load_art_file(buf, len, name);
		/* buf deliberately kept alive: tiledata[] points into it for the
		   life of this one-shot batch tool. */
		if (g_verbose) fprintf(stderr, "loaded %s (%ld bytes)\n", name, len);
	}
	if (n == 0) fatal("no TILES000.ART found (loose file or GRP member)");
}

/*****************************************************************************/
/* Repack + mip chain -- decisions 5 and 6                                  */
/*****************************************************************************/

static int ilog2_pow2(int s)
{
	int l = 0;
	while ((1 << l) < s) l++;
	return l;
}

/*
 * Base-level repack: verbatim port of mag16.c:328-349 (mag16_sheet). Tile
 * bytes are column-major (tile[x*h+y]); img is the row-major s*s sheet.
 */
static UBYTE *repack_base(const UBYTE *tile, int w, int h, int s, int padded)
{
	UBYTE *img = (UBYTE *)malloc((size_t)s * (size_t)s);
	int x, y;

	if (!img) fatal("out of memory (repack %dx%d)", s, s);

	if (padded) {
		for (y = 0; y < s; y++) {
			UBYTE *row = img + (size_t)y * s;
			if (y >= h) { memset(row, 255, (size_t)s); continue; }
			for (x = 0; x < w; x++) row[x] = tile[(size_t)x * h + y];
			if (s > w) memset(row + w, 255, (size_t)(s - w));
		}
	} else {
		for (y = 0; y < s; y++) {
			UBYTE *row = img + (size_t)y * s;
			int ty = ((h & (h - 1)) == 0) ? (y & (h - 1)) : (y % h);
			for (x = 0; x < s; x++)
				row[x] = tile[(size_t)(x & (w - 1)) * h + ty];
		}
	}
	return img;
}

/*
 * One mip step: 2x2 box filter on the previous level's INDEXED image.
 * masked sheets: a destination texel is transparent iff >=2 of its 4
 * contributors are index 255; opaque texels average the opaque
 * contributors' RGB (through pal8) and map to the nearest palette index,
 * never 255. Unmasked sheets: plain 4-texel RGB average. Deterministic
 * integer arithmetic only (decision 6).
 */
static UBYTE *mip_step(const UBYTE *prev, int prevs, int masked, const UBYTE *pal8)
{
	int news = prevs / 2;
	UBYTE *out = (UBYTE *)malloc((size_t)news * (size_t)news);
	int nx, ny;

	if (!out) fatal("out of memory (mip %dx%d)", news, news);

	for (ny = 0; ny < news; ny++) {
		for (nx = 0; nx < news; nx++) {
			int ix[4];
			int i, ntrans = 0, cnt = 0;
			long sr = 0, sg = 0, sb = 0;
			int best, bestd;

			ix[0] = prev[(size_t)(2 * ny) * prevs + 2 * nx];
			ix[1] = prev[(size_t)(2 * ny) * prevs + 2 * nx + 1];
			ix[2] = prev[(size_t)(2 * ny + 1) * prevs + 2 * nx];
			ix[3] = prev[(size_t)(2 * ny + 1) * prevs + 2 * nx + 1];

			if (masked)
				for (i = 0; i < 4; i++) if (ix[i] == 255) ntrans++;

			if (masked && ntrans >= 2) {
				out[(size_t)ny * news + nx] = 255;
				continue;
			}
			for (i = 0; i < 4; i++) {
				if (masked && ix[i] == 255) continue;
				sr += pal8[ix[i] * 3 + 0];
				sg += pal8[ix[i] * 3 + 1];
				sb += pal8[ix[i] * 3 + 2];
				cnt++;
			}
			{
				long ar = sr / cnt, ag = sg / cnt, ab = sb / cnt;
				best = 0; bestd = -1;
				for (i = 0; i < 256; i++) {
					long dr, dg, db, d;
					if (masked && i == 255) continue;
					dr = pal8[i * 3 + 0] - ar;
					dg = pal8[i * 3 + 1] - ag;
					db = pal8[i * 3 + 2] - ab;
					d = dr * dr + dg * dg + db * db;
					if (bestd < 0 || d < bestd) { bestd = (int)d; best = i; }
				}
			}
			out[(size_t)ny * news + nx] = (UBYTE)best;
		}
	}
	return out;
}

/* Build the full contiguous, largest-first DXT1 chain for one entry. */
static UBYTE *build_chain(const UBYTE *tile, int w, int h, int masked,
	const UBYTE *pal8, long *outlen, int *out_log2size, int *out_mips)
{
	int s = 32;
	int padded = masked && ((w & (w - 1)) || (h & (h - 1)));
	int log2s, mips, k;
	long total = 0, off;
	UBYTE *img, *payload;

	while (s < w || s < h) s <<= 1;
	log2s = ilog2_pow2(s);
	mips = log2s - 4;

	for (k = log2s; k >= 5; k--) {
		long bs = (long)(1 << (k - 2)) * (long)(1 << (k - 2)) * 8;
		total += bs;
	}
	payload = (UBYTE *)malloc((size_t)total);
	if (!payload) fatal("out of memory (chain, %ld bytes)", total);

	img = repack_base(tile, w, h, s, padded);

	off = 0;
	{
		long bs = (long)(s / 4) * (long)(s / 4) * 8;
		if (dxt1_encode(payload, img, s, pal8, masked ? 255 : -1) != 0)
			fatal("dxt1_encode failed (base level, size %d)", s);
		off += bs;
	}

	{
		UBYTE *cur = img;
		int curs = s;
		for (k = log2s - 1; k >= 5; k--) {
			int news = curs / 2;
			long bs = (long)(news / 4) * (long)(news / 4) * 8;
			UBYTE *next = mip_step(cur, curs, masked, pal8);
			free(cur);
			if (dxt1_encode(payload + off, next, news, pal8, masked ? 255 : -1) != 0)
				fatal("dxt1_encode failed (mip level, size %d)", news);
			off += bs;
			cur = next; curs = news;
		}
		free(cur);
	}

	*outlen = total;
	*out_log2size = log2s;
	*out_mips = mips;
	return payload;
}

/*****************************************************************************/
/* Index + file assembly                                                    */
/*****************************************************************************/
/* HD source tiles (host build only)                                         */
/*****************************************************************************/
/*
 * Optional 2x replacement art, e.g. Phredreeke's upscale pack as shipped in
 * the Enhanced Resource Pack. Those PNGs are 8-bit COLORMAP with a Duke
 * palette (every PLTE component is a real PALETTE.DAT value << 2) and a
 * single tRNS index, so the whole index-domain pipeline downstream --
 * repack_base, the index-space mip filter, dxt1_encode(.., transparent=255)
 * -- works unchanged. We only have to get back to Duke indices.
 *
 * Host-only: it needs zlib for the IDAT stream, and the packer's cross build
 * (which runs on the Amiga) has no use for it. Without SHEETPACK_HD both
 * accessors are constant, so every entry is 1x exactly as before.
 */
#ifdef SHEETPACK_HD
#include <zlib.h>

static UBYTE *hd_tile[MAXTILES_TOOL];
static int    hd_shift[MAXTILES_TOOL];

static int hd_shift_of(int picnum) { return hd_shift[picnum]; }
static const UBYTE *hd_data_of(int picnum) { return hd_tile[picnum]; }

/* 6-bit RGB -> Duke palette index. Exact, because every colour in these
   PNGs IS a palette entry; unknown colours fall back to 255 (transparent). */
static UBYTE *hd_lut;
static const UBYTE *hd_pal8;

static void hd_build_lut(const UBYTE *pal8)
{
	int i;
	hd_lut = (UBYTE *)malloc(64 * 64 * 64);
	if (!hd_lut) fatal("out of memory (hd lut)");
	memset(hd_lut, 255, 64 * 64 * 64);
	hd_pal8 = pal8;
	for (i = 0; i < 256; i++) {
		/* pal8 is ALREADY <<2 (sheetpack.c reads PALETTE.DAT and shifts
		   it), so shift back down to the 6-bit key the PNG side uses.
		   Masking with 63 here was the bug that turned every wall
		   magenta: 63<<2 = 252, and 252 & 63 = 60, so the table was
		   filled at nonsense keys and every lookup fell through to the
		   255 default -- which in Duke's palette is pure magenta. */
		int r = pal8[i * 3 + 0] >> 2, g = pal8[i * 3 + 1] >> 2, b = pal8[i * 3 + 2] >> 2;
		int key = (r << 12) | (g << 6) | b;
		/*
		 * FIRST index wins, not the last (hd-full PR 2). Duke's palette
		 * has four duplicate-RGB groups -- (0,0,0) at 0/32/80/96/128/160,
		 * (1,1,1) at 1/81/97, (1,1,0) at 33/161 and (54,13,5) at 143/239
		 * -- and an unconditional store handed every one of them the
		 * HIGHEST alias. That is invisible in the DXT1 package, where the
		 * index is resolved to RGB before anything shades it, but it is
		 * NOT invisible to the CPU HD samplers this delivery adds, which
		 * keep the index and hand it to palookup: measured against
		 * LOOKUP.DAT, alias 97 remaps to a different colour than 1 under
		 * sector palettes 19 and 25, 161 differs from 33 under 17/19/20,
		 * and 239 differs from 143 under ten of the twenty-five. That
		 * contradicts D8's "pal != 0 index remaps apply unchanged".
		 *
		 * The lowest alias is also the one the ART itself overwhelmingly
		 * uses (index 0 appears in 3.58% of ART texels against 0.09% for
		 * 160; 1 in 2.09% against 0.39% for 97; 33 in 0.054% against
		 * 0.11%... and 143 in 0.086% against 0.0012% for 239), so keeping
		 * it makes an HD texel shade and remap exactly like the 1x texel
		 * it replaces.
		 *
		 * The `i == 255` exception is deliberate and keeps the magenta
		 * behaviour EXACTLY as it was: index 245 has the same (63,0,63)
		 * as 255, so first-wins alone would hand every genuinely-magenta
		 * HD pixel index 245 (opaque) where it used to get 255, which on
		 * a masked sheet is the transparency marker. That is a change to
		 * what the SHIPPED package draws and is out of this delivery's
		 * scope; letting 255 claim its own colour leaves it untouched.
		 *
		 * `!= 255` rather than a separate "seen" table: the array starts
		 * filled with 255, so an untouched key and the magenta key are
		 * the only 255s, and the exception above covers the second.
		 */
		if (hd_lut[key] == 255 || i == 255)
			hd_lut[key] = (UBYTE)i;
	}
}

/*
 * Exact hit, or the nearest palette entry. About 2% of the pack's colours
 * are not literal PALETTE.DAT entries; defaulting those to 255 would speckle
 * every texture with magenta, because index 255 IS pure magenta (63,0,63)
 * and is only "transparent" on a masked sheet. Same nearest-colour rule
 * mip_step already uses, and it runs once per PNG palette entry, not per
 * pixel.
 */
static UBYTE hd_index_for(int r6, int g6, int b6)
{
	UBYTE hit = hd_lut[(r6 << 12) | (g6 << 6) | b6];
	int best = -1, bestd = 1 << 30, i;

	if (hit != 255) return hit;
	if (r6 == 63 && g6 == 0 && b6 == 63) return 255;	/* genuinely magenta */
	for (i = 0; i < 255; i++) {			/* 255 excluded on purpose */
		int dr = (hd_pal8[i * 3 + 0] >> 2) - r6;
		int dg = (hd_pal8[i * 3 + 1] >> 2) - g6;
		int db = (hd_pal8[i * 3 + 2] >> 2) - b6;
		int d = dr * dr + dg * dg + db * db;
		if (d < bestd) { bestd = d; best = i; }
	}
	return (UBYTE)(best < 0 ? 0 : best);
}

static ULONG rd32(const UBYTE *p)
{
	return ((ULONG)p[0] << 24) | ((ULONG)p[1] << 16) | ((ULONG)p[2] << 8) | p[3];
}

/*
 * Minimal PNG reader: colormap (colour type 3), non-interlaced, bit depth
 * 1/2/4/8 -- which is all this pack contains. Returns a row-major index
 * bitmap in the PNG's own palette space plus its PLTE/tRNS, or NULL.
 * Deliberately strict -- anything unexpected is refused rather than guessed
 * at.
 *
 * Bit depths below 8 were originally refused, on the assumption that the
 * pack was uniformly 8-bit. It is not: 119 of its 2781 tiles are 4-bit and 5
 * are 1-bit (every tile whose upscale happens to use <= 16 colours), and
 * every one of them was being dropped silently -- they met every acceptance
 * rule and still came out 1x. Sub-byte samples are packed MSB-first with
 * each scanline padded to a byte, and PNG defines the filter's `bpp` as
 * bytes-per-pixel ROUNDED UP TO ONE, so the unfilter step is byte-wise and
 * identical for every depth; only the expansion afterwards differs.
 */
static UBYTE *png_read_indexed(const char *path, int *w, int *h,
	UBYTE *plte, int *nplte, UBYTE *trns)
{
	FILE *f = fopen(path, "rb");
	UBYTE *file, *idat = NULL, *raw = NULL, *lines = NULL, *img = NULL;
	long flen; ULONG idatlen = 0, idatcap = 0;
	int bitdepth = 0, colour = -1, interlace = 0;
	uLongf rawlen;
	long i, y, W = 0, H = 0, stride;

	if (!f) return NULL;
	fseek(f, 0, SEEK_END); flen = ftell(f); fseek(f, 0, SEEK_SET);
	file = (UBYTE *)malloc((size_t)flen);
	if (!file || fread(file, 1, (size_t)flen, f) != (size_t)flen) { fclose(f); free(file); return NULL; }
	fclose(f);
	if (flen < 8 || file[0] != 0x89 || file[1] != 'P') { free(file); return NULL; }

	memset(trns, 0, 256); *nplte = 0;
	i = 8;
	while (i + 8 <= flen) {
		ULONG len = rd32(file + i);
		const UBYTE *typ = file + i + 4, *dat = file + i + 8;
		if (i + 12 + (long)len > flen) break;
		if (!memcmp(typ, "IHDR", 4)) {
			W = (long)rd32(dat); H = (long)rd32(dat + 4);
			bitdepth = dat[8]; colour = dat[9]; interlace = dat[12];
		} else if (!memcmp(typ, "PLTE", 4)) {
			*nplte = (int)(len / 3);
			if (*nplte > 256) *nplte = 256;
			memcpy(plte, dat, (size_t)(*nplte) * 3);
		} else if (!memcmp(typ, "tRNS", 4)) {
			/*
			 * EVERY fully transparent palette entry, not just the first
			 * (Opus review round 2, P1). For colour type 3 the tRNS
			 * chunk is an alpha value per palette index, and 382 of the
			 * upscale pack's 2781 tiles mark more than one index alpha
			 * 0 -- up to 32 of them. Honouring only the first turned the
			 * rest into opaque near-black pixels along sprite edges
			 * (tile0490: 390 px, tile0516: 800 px). Those tiles were
			 * either non-pow2-skipped or masked-forced-to-1x before this
			 * delivery, so the single-index read was never load-bearing;
			 * it is now. Entries past the chunk are opaque by spec, and
			 * DXT1 has no partial alpha, so only alpha 0 counts as
			 * transparent -- a partially transparent index draws opaque,
			 * which is the closest the format can get.
			 */
			ULONG k;
			for (k = 0; k < len && k < 256; k++)
				if (dat[k] == 0) trns[k] = 1;
		} else if (!memcmp(typ, "IDAT", 4)) {
			if (idatlen + len > idatcap) {
				idatcap = (idatlen + len) * 2 + 4096;
				idat = (UBYTE *)realloc(idat, idatcap);
				if (!idat) fatal("out of memory (idat)");
			}
			memcpy(idat + idatlen, dat, len); idatlen += len;
		} else if (!memcmp(typ, "IEND", 4)) break;
		i += 12 + (long)len;
	}
	if (colour != 3 || interlace != 0 || !idat
	 || (bitdepth != 1 && bitdepth != 2 && bitdepth != 4 && bitdepth != 8)
	 || W < 1 || H < 1 || W > 4096 || H > 4096) {
		free(file); free(idat); return NULL;
	}

	stride = (W * bitdepth + 7) / 8;		/* bytes per scanline, no filter byte */
	rawlen = (uLongf)((stride + 1) * H);
	raw = (UBYTE *)malloc(rawlen);
	if (!raw) fatal("out of memory (png raw)");
	if (uncompress(raw, &rawlen, idat, (uLong)idatlen) != Z_OK || (long)rawlen != (stride + 1) * H) {
		free(file); free(idat); free(raw); return NULL;
	}
	free(file); free(idat);

	/* Undo the per-scanline filters. bpp (the filter's left-neighbour
	   distance) is 1 byte for every colormap depth. */
	lines = (UBYTE *)malloc((size_t)(stride * H));
	if (!lines) fatal("out of memory (png lines)");
	for (y = 0; y < H; y++) {
		const UBYTE *src = raw + y * (stride + 1);
		UBYTE ft = src[0];
		UBYTE *cur = lines + y * stride, *prv = (y > 0) ? lines + (y - 1) * stride : NULL;
		long x;
		for (x = 0; x < stride; x++) {
			int a = (x > 0) ? cur[x - 1] : 0;
			int b = prv ? prv[x] : 0;
			int c = (prv && x > 0) ? prv[x - 1] : 0;
			int v = src[1 + x];
			switch (ft) {
				case 0: break;
				case 1: v += a; break;
				case 2: v += b; break;
				case 3: v += (a + b) >> 1; break;
				case 4: {
					int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
					v += (pa <= pb && pa <= pc) ? a : (pb <= pc ? b : c);
					break;
				}
				default: free(raw); free(lines); return NULL;
			}
			cur[x] = (UBYTE)v;
		}
	}
	free(raw);

	/* Expand to one palette index per pixel; sub-byte samples are packed
	   MSB-first within each byte (PNG spec 7.2). */
	img = (UBYTE *)malloc((size_t)(W * H));
	if (!img) fatal("out of memory (png img)");
	for (y = 0; y < H; y++) {
		const UBYTE *cur = lines + y * stride;
		UBYTE *dst = img + y * W;
		long x;
		if (bitdepth == 8) {
			memcpy(dst, cur, (size_t)W);
		} else {
			int mask = (1 << bitdepth) - 1;
			for (x = 0; x < W; x++) {
				long bit = x * bitdepth;
				dst[x] = (UBYTE)((cur[bit >> 3] >> (8 - bitdepth - (bit & 7))) & mask);
			}
		}
	}
	free(lines);
	*w = (int)W; *h = (int)H;
	return img;
}

/*
 * Load every tileNNNN.png in `dir` whose ART tile exists and whose size is
 * exactly 2x it. Stores COLUMN-major index data, because that is what the
 * ART format -- and therefore repack_base -- expects; the PNG is row-major,
 * and skipping this transpose is the one mistake that would silently rotate
 * every HD texture.
 */
/*
 * Diagnostic HD source: synthesise a 2x checkerboard of Duke palette 245
 * (pure magenta) and 242 (yellow) for every eligible tile, instead of
 * reading art. Nothing subtle about the result -- if a surface class can
 * reach an HD sheet at all, it turns into a loud chequerboard. Used to
 * prove the data path before judging real upscales, where a resolution
 * difference is easy to miss.
 */
static void hd_make_test(void)
{
	int picnum, made = 0;

	for (picnum = 0; picnum < (int)MAXTILES_TOOL; picnum++) {
		int aw = tilesizx[picnum], ah = tilesizy[picnum];
		int w, h, x, y;
		UBYTE *out;

		if (aw <= 0 || ah <= 0) continue;
		/*
		 * Wall/floor class only: power-of-two width (so the tile wraps
		 * as a real surface rather than being padded as a sprite) and
		 * small enough that 2x does not balloon the package. These are
		 * the surfaces that are always on screen, which is the point.
		 */
		if (aw & (aw - 1)) continue;
		if (aw > 128 || ah > 128) continue;
		w = aw * 2; h = ah * 2;
		out = (UBYTE *)malloc((size_t)(w * h));
		if (!out) fatal("out of memory (hd test %d)", picnum);
		for (y = 0; y < h; y++)
			for (x = 0; x < w; x++)
				out[(size_t)x * h + y] =		/* column-major */
					(((x >> 3) ^ (y >> 3)) & 1) ? 245 : 242;
		hd_tile[picnum] = out;
		hd_shift[picnum] = 1;
		made++;
	}
	printf("sheetpack: HD TEST pattern -- %d tiles replaced with 2x checkerboard\n", made);
}

static void hd_load_dir(const char *dir, const UBYTE *pal8)
{
	int picnum, loaded = 0, skipped = 0, unreadable = 0;

	hd_build_lut(pal8);
	for (picnum = 0; picnum < (int)MAXTILES_TOOL; picnum++) {
		char path[1024]; UBYTE plte[768], trns[256]; int nplte, w, h, x, y;
		UBYTE *px, *out;
		int aw = tilesizx[picnum], ah = tilesizy[picnum];

		if (aw <= 0 || ah <= 0) continue;
		/*
		 * Every tile with ART present is eligible, wrapped wall/floor
		 * sheet or padded sprite alike. The power-of-two-width skip that
		 * used to sit here came from commit 4981769's premise that
		 * sprites are CPU-drawn (w16_tspritevline) and could never read
		 * a DXT1 sheet. That premise is wrong: opaque face sprites, wall
		 * sprites and masked walls all reach Maggie's masked sheets via
		 * maskwallscan (engine.c:1409/4557/4808) and m16_try_wall_x
		 * (a16.c:290); w16_tspritevline's only callers are
		 * dorotatesprite's 2D/HUD paths. Skipping non-pow2 widths was
		 * therefore the reason every enemy stayed 1x.
		 *
		 * The only hard limit is Maggie's 1024-texel ceiling, applied to
		 * the SCALED dimensions -- a tile whose 2x sheet would exceed it
		 * simply stays 1x.
		 */
		/*
		 * hd-recovery follow-up (2026-08-22): hdshift is validated up to
		 * 2 (msc_validate.h) but this loader had only ever produced 1
		 * (exact 2x). Some donor packs ship certain tiles (menu font
		 * glyphs, specifically) at exact 4x instead -- accept those too,
		 * at hdshift 2, rather than leaving them 1x forever because no
		 * exact-2x source exists. 2x is tried first and wins on a match;
		 * 4x is a fallback, not a preference. UNTESTED ON HARDWARE at
		 * hdshift 2 before this session -- verify with a hardware pass,
		 * not host tests alone.
		 *
		 * BUG (found live, 2026-08-22): this eligibility gate was changed
		 * to test aw*4/ah*4 against the 1024 ceiling, on the assumption
		 * that the largest attempted scale should gate entry. That is
		 * backwards: if 2x already exceeds 1024, 4x (which is strictly
		 * larger) can never pass either, so 2x is the correct -- and
		 * only necessary -- gate. Testing 4x here silently dropped every
		 * tile whose width/height sits between 257 and 512 (2x fits in
		 * 1024, 4x does not), which is exactly BOTTOMSTATUSBAR
		 * (320-wide): it went from "2x, loaded" to "excluded before the
		 * file is even opened", regressing the status bar back to 1x.
		 * Reverted to the 2x-only gate.
		 */
		if (aw * 2 > 1024 || ah * 2 > 1024) continue;
		snprintf(path, sizeof path, "%s/tile%04d.png", dir, picnum);
		/*
		 * Probe for the file first, so a PNG the reader REFUSES can be
		 * told apart from a tile the pack simply does not cover -- a
		 * refusal is a silent 1x degrade for a tile that met every
		 * acceptance rule, and it has to be counted and printed rather
		 * than disappear into the same `continue` as the ~3400 tiles
		 * that have no HD art at all.
		 */
		{
			FILE *probe = fopen(path, "rb");
			if (!probe) continue;
			fclose(probe);
		}
		px = png_read_indexed(path, &w, &h, plte, &nplte, trns);
		if (!px) {
			printf("sheetpack: HD tile %d: %s is present but unreadable "
				"(not an 8/4/2/1-bit non-interlaced colormap PNG?) -- skipped\n",
				picnum, path);
			unreadable++; continue;
		}
		{
			int this_shift;
			if (w == aw * 2 && h == ah * 2) this_shift = 1;
			else if (w == aw * 4 && h == ah * 4) this_shift = 2;
			else {
				printf("sheetpack: HD tile %d is %dx%d, expected %dx%d (or %dx%d) -- skipped\n",
					picnum, w, h, aw * 2, ah * 2, aw * 4, ah * 4);
				free(px); skipped++; continue;
			}
			out = (UBYTE *)malloc((size_t)(w * h));
			if (!out) fatal("out of memory (hd tile %d)", picnum);
			for (y = 0; y < h; y++)
				for (x = 0; x < w; x++) {
					int pi = px[y * w + x];
					int di;
					if (trns[pi] || pi >= nplte) di = 255;
					else di = hd_index_for(plte[pi * 3 + 0] >> 2,
					                       plte[pi * 3 + 1] >> 2,
					                       plte[pi * 3 + 2] >> 2);
					out[(size_t)x * h + y] = (UBYTE)di;	/* column-major */
				}
			free(px);
			hd_tile[picnum] = out;
			hd_shift[picnum] = this_shift;
			loaded++;
		}
	}
	printf("sheetpack: HD source %s -- %d tiles loaded, %d skipped (not 2x), "
		"%d unreadable\n", dir, loaded, skipped, unreadable);
}
#else
static int hd_shift_of(int picnum) { (void)picnum; return 0; }
static const UBYTE *hd_data_of(int picnum) { (void)picnum; return NULL; }
#endif

/*****************************************************************************/

typedef struct {
	int picnum, masked, padded, log2size, mips, tw, th;
	int hdshift;			/* 0 = 1x from ART, 1 = 2x from an HD PNG */
	UBYTE *payload; long len;
	ULONG fileoffset;
} entry;

static entry *entries;
static long nentries, capentries;

static void push_entry(int picnum, int masked, int w, int h, const UBYTE *pal8)
{
	entry *e;
	long len; int log2size, mips;
	/*
	 * An HD tile is packed from a 2x source but keeps the ART tw/th: the
	 * runtime's staleness guard compares them against tilesizx/tilesizy and
	 * the flat/sky gates compare logw against picsiz, so both must stay in
	 * ART units. Only log2size grows, and mag16's `up = 24 - log2size +
	 * hdshift` cancels that.
	 *
	 * Masked entries are included: the masked emit path is already
	 * hdshift-correct (all eight `up = 24 - log2size + hdshift` sites, and
	 * mw_wall_padsafe tests ART units because tw/th are ART units), and a
	 * padded masked sheet places its 2x content with the exact same
	 * corner-anchored layout algorithm as the 1x one -- sheet texel =
	 * ART texel << hdshift on both axes, which is precisely what the
	 * runtime's `up` shift produces.
	 */
	int hdshift = hd_shift_of(picnum);
	const UBYTE *src = hdshift ? hd_data_of(picnum) : tiledata[picnum];
	int sw = w << hdshift, sh_ = h << hdshift;
	UBYTE *payload = build_chain(src, sw, sh_, masked, pal8, &len, &log2size, &mips);
	int padded = masked && ((w & (w - 1)) || (h & (h - 1)));

	if (nentries == capentries) {
		capentries = capentries ? capentries * 2 : 256;
		entries = (entry *)realloc(entries, (size_t)capentries * sizeof(entry));
		if (!entries) fatal("out of memory (index)");
	}
	e = &entries[nentries++];
	e->picnum = picnum; e->masked = masked; e->padded = padded;
	e->log2size = log2size; e->mips = mips; e->tw = w; e->th = h;
	e->hdshift = hdshift;
	e->payload = payload; e->len = len;
}

static int cmp_entry(const void *a, const void *b)
{
	const entry *ea = (const entry *)a, *eb = (const entry *)b;
	int fa = (ea->masked ? 1 : 0) | (ea->padded ? 2 : 0);
	int fb = (eb->masked ? 1 : 0) | (eb->padded ? 2 : 0);
	if (ea->picnum != eb->picnum) return ea->picnum - eb->picnum;
	return fa - fb;
}

/*****************************************************************************/
/* Level manifest -- decision D5 (offline analysis, NOT consumed by the    */
/* runtime this delivery). --manifest <out.txt> parses every *.MAP member  */
/* of the GRP/dir (Build map format v7) and reports, per pal value, the    */
/* sorted picnum list actually referenced (after picanm animation-closure  */
/* expansion), for Fas B step 5 (palette/brightness variants) to consume.  */
/*****************************************************************************/

/* Lazily allocated per pal (most pals never appear in a real map); index
   by picnum, value = reference count after closure expansion. */
static long *manifest_counts[256];
static int manifest_pal_used[256];

static void manifest_touch(int pal, int picnum)
{
	if (pal < 0 || pal > 255) return;
	if (picnum < 0 || picnum >= (int)MAXTILES_TOOL) return;
	if (!manifest_counts[pal]) {
		manifest_counts[pal] = (long *)calloc(MAXTILES_TOOL, sizeof(long));
		if (!manifest_counts[pal]) fatal("out of memory (manifest counts)");
	}
	manifest_counts[pal][picnum]++;
	manifest_pal_used[pal] = 1;
}

/*
 * Animation closure -- byte-identical rule to src/premap.c's tloadtile()
 * (F18): picanm bits 0-5 are the frame count, bits 6-7 select direction
 * (both set = backward from picnum, otherwise forward from picnum).
 * KNOWN APPROXIMATION (stated again in the emitted report, D5): this is
 * the MAP-TIME closure only. src/premap.c's cachespritenum() additionally
 * drives game-side actor state machines at runtime (different weapon/
 * damage/death frames); that expansion is not visible to static map
 * analysis and is NOT replicated here.
 */
static void manifest_add(int pal, int picnum)
{
	if (picnum < 0 || picnum >= (int)MAXTILES_TOOL) return;
	if ((tilepicanm[picnum] & 63) > 0) {
		int i, j;
		if ((tilepicanm[picnum] & 192) == 192) {
			i = picnum - (int)(tilepicanm[picnum] & 63);
			j = picnum;
		} else {
			i = picnum;
			j = picnum + (int)(tilepicanm[picnum] & 63);
		}
		for (; i <= j; i++) manifest_touch(pal, i);
	} else {
		manifest_touch(pal, picnum);
	}
}

static int has_map_ext(const char *name)
{
	size_t n = strlen(name);
	return n >= 4 && strcasecmp(name + n - 4, ".MAP") == 0;
}

/*
 * One Build v7 .MAP file: header (version, start pos/ang/sector), then
 * sector/wall/sprite tables. Only the fields the manifest needs (picnum,
 * overpicnum, pal) are read, at their fixed byte offsets within each
 * fixed-size little-endian record (engine/include/build.h's sectortype/
 * walltype/spritetype layouts, verified against engine/src/engine.c's
 * own loadboard(), which reads maxsectors/walls/sprites-bounded arrays of
 * exactly these records for mapversion==7). picnum/overpicnum fields are
 * `short` in those structs (can be -1, walltype's "no overlay" sentinel)
 * so they are read as signed; pal is `unsigned char`, read as a plain
 * byte. A truncated/malformed file is skipped with a message, never
 * fatal -- this is a best-effort offline report, not the pack path.
 */
static void manifest_scan_map_buf(const UBYTE *buf, long len, const char *name)
{
	ULONG version, numsectors, numwalls, numsprites;
	ULONG secoff, walloff_, sproff, i;

	if (len < 20) { fprintf(stderr, "manifest: %s: truncated header, skipped\n", name); return; }
	version = get_u32le(buf + 0);
	if (version != 7) {
		fprintf(stderr, "manifest: %s: map version %lu != 7, skipped\n", name, (unsigned long)version);
		return;
	}

	/*
	 * Codex review: validate EVERY table's bounds first, in one pass
	 * that calls manifest_add() nowhere -- only once the whole file is
	 * known well-formed does a second pass record any references. The
	 * previous single-pass version called manifest_add() for the sector
	 * table before the wall/sprite table bounds were even checked, so a
	 * map truncated in its wall or sprite table still polluted the
	 * report with that map's sector references while claiming (via the
	 * "skipped" message) that nothing from it was recorded.
	 */
	secoff = 20;	/* version(4) + startpos xyz(12) + startang(2) + startcursectnum(2) */
	if (secoff + 2 > (ULONG)len) { fprintf(stderr, "manifest: %s: truncated, skipped\n", name); return; }
	numsectors = get_u16le(buf + secoff); secoff += 2;
	if (secoff + numsectors * 40UL > (ULONG)len) {
		fprintf(stderr, "manifest: %s: truncated sector table, skipped\n", name); return;
	}

	walloff_ = secoff + numsectors * 40UL;
	if (walloff_ + 2 > (ULONG)len) { fprintf(stderr, "manifest: %s: truncated, skipped\n", name); return; }
	numwalls = get_u16le(buf + walloff_); walloff_ += 2;
	if (walloff_ + numwalls * 32UL > (ULONG)len) {
		fprintf(stderr, "manifest: %s: truncated wall table, skipped\n", name); return;
	}

	sproff = walloff_ + numwalls * 32UL;
	if (sproff + 2 > (ULONG)len) { fprintf(stderr, "manifest: %s: truncated, skipped\n", name); return; }
	numsprites = get_u16le(buf + sproff); sproff += 2;
	if (sproff + numsprites * 44UL > (ULONG)len) {
		fprintf(stderr, "manifest: %s: truncated sprite table, skipped\n", name); return;
	}

	/* Whole file validated -- now the only pass that touches manifest state. */
	for (i = 0; i < numsectors; i++) {
		const UBYTE *s = buf + secoff + i * 40;
		int ceilpic = (short)get_u16le(s + 16), ceilpal = s[21];
		int floorpic = (short)get_u16le(s + 24), floorpal = s[29];
		manifest_add(ceilpal, ceilpic);
		manifest_add(floorpal, floorpic);
	}
	for (i = 0; i < numwalls; i++) {
		const UBYTE *w = buf + walloff_ + i * 32;
		int picnum = (short)get_u16le(w + 16);
		int overpicnum = (short)get_u16le(w + 18);
		int pal = w[21];
		manifest_add(pal, picnum);
		if (overpicnum >= 0) manifest_add(pal, overpicnum);
	}
	for (i = 0; i < numsprites; i++) {
		const UBYTE *sp = buf + sproff + i * 44;
		int picnum = (short)get_u16le(sp + 14);
		int pal = sp[17];
		manifest_add(pal, picnum);
	}

	if (g_verbose) fprintf(stderr, "manifest: %s: %lu sectors, %lu walls, %lu sprites\n",
		name, (unsigned long)numsectors, (unsigned long)numwalls, (unsigned long)numsprites);
}

/* Up to this many loose *.MAP filenames tracked for the GRP-override
   check below; a real install has a few dozen maps at most, so this is
   generous, not a tight limit. */
#define MANIFEST_MAX_LOOSE_MAPS 4096
/* 256, not GRP's 12-char member-name cap: a loose filename on a real
   filesystem isn't bounded by the GRP format, and truncating one to 12
   chars before the case-insensitive compare below could mangle away the
   ".MAP" suffix and silently defeat the override match for a long name
   (safe -- just falls back to double-counting, the round-1 bug -- but
   avoidable at negligible cost). */
static char manifest_loose_names[MANIFEST_MAX_LOOSE_MAPS][256];
static int manifest_loose_count;

static int manifest_has_loose(const char *name)
{
	int i;
	for (i = 0; i < manifest_loose_count; i++)
		if (strcasecmp(manifest_loose_names[i], name) == 0) return 1;
	return 0;
}

/* Scans every *.MAP member of the GRP (if any) AND every loose *.MAP file
   in `dir` -- the SAME override relationship F6 already gives PALETTE.DAT/
   ART (get_resource(): a loose file overrides a same-named GRP member),
   applied here explicitly: a GRP member is skipped when a same-named
   loose file exists, so the directory-scan loop is the ONLY source for an
   overridden map. Opus review round 1, P2: an earlier version scanned
   both sources unconditionally, double-counting (and, worse, counting
   the STALE GRP copy alongside the edited loose one) any map present in
   both places. Opus review round 5, P2: a later version's "does a loose
   override exist" probe was an EXACT-NAME fopen(), while has_map_ext()
   below (and the engine's own ART/GRP member matching) is case-
   INSENSITIVE -- on a case-sensitive filesystem (Linux; this tool's own
   build script has a comment about exactly that portability gap) a
   same-named-but-different-case loose file failed the probe, so BOTH the
   stale GRP copy and the loose override got counted. Fixed by scanning
   the directory ONCE, first, into a case-insensitive name list used for
   BOTH the skip decision and the actual scan, instead of a second,
   differently-cased comparison. */
static void run_manifest(const char *dir, grpfile *g, const char *outpath)
{
	FILE *out;
	int pal;
	const char *scandir_path;

	memset(manifest_counts, 0, sizeof(manifest_counts));
	memset(manifest_pal_used, 0, sizeof(manifest_pal_used));
	manifest_loose_count = 0;

	/* Opus review round 2, P2: `dir` is "" for a bare GRP filename with
	   no path separator (path_dirname() leaves it empty) -- opendir("")
	   fails (ENOENT). "." matches what a bare/empty dir already means
	   everywhere else in this file (relative to the process's CWD). */
	scandir_path = dir[0] ? dir : ".";

	{
		DIR *dh = opendir(scandir_path);
		if (dh) {
			struct dirent *de;
			while ((de = readdir(dh)) != NULL) {
				UBYTE *buf; long len;
				char path[600];
				if (!has_map_ext(de->d_name)) continue;
				path_join(path, sizeof path, dir, de->d_name);
				if (!read_whole_file(path, &buf, &len)) continue;
				/*
				 * Codex review: register the override name only AFTER a
				 * successful read -- registering it on sight (readdir
				 * found the name, but e.g. a permissions error or the
				 * name belonging to a directory made read_whole_file()
				 * fail) would still make the GRP loop below skip its
				 * member, losing the map from BOTH sources silently
				 * (the same "override wins" mechanism, applied to a
				 * source that turned out not to actually have data).
				 */
				if (manifest_loose_count < MANIFEST_MAX_LOOSE_MAPS) {
					snprintf(manifest_loose_names[manifest_loose_count],
						sizeof manifest_loose_names[0], "%s", de->d_name);
					manifest_loose_count++;
				}
				manifest_scan_map_buf(buf, len, de->d_name);
				free(buf);
			}
			closedir(dh);
		}
	}

	if (g) {
		ULONG mi;
		for (mi = 0; mi < g->nents; mi++) {
			UBYTE *buf; long len;
			if (!has_map_ext(g->ents[mi].name)) continue;
			if (manifest_has_loose(g->ents[mi].name)) continue;	/* loose override exists */
			if (!grp_read_member(g, g->ents[mi].name, &buf, &len)) continue;
			manifest_scan_map_buf(buf, len, g->ents[mi].name);
			free(buf);
		}
	}

	out = fopen(outpath, "w");
	if (!out) fatal("cannot create '%s'", outpath);

	fprintf(out, "# sheetpack manifest (tasks/plan-msc2.md decision D5)\n");
	fprintf(out, "#\n");
	fprintf(out, "# Per-pal picnum usage across every *.MAP member found, after\n");
	fprintf(out, "# expanding each map-placed picnum through its picanm animation\n");
	fprintf(out, "# closure (the same rule src/premap.c's tloadtile() applies).\n");
	fprintf(out, "#\n");
	fprintf(out, "# KNOWN APPROXIMATION: game-side actor frame expansion\n");
	fprintf(out, "# (src/premap.c's cachespritenum(), state-machine-driven sprite\n");
	fprintf(out, "# animation) is NOT replicated here -- entries below are\n");
	fprintf(out, "# map-placed picnums plus the picanm closure only. A monster's\n");
	fprintf(out, "# full in-game animation set is not visible to static map\n");
	fprintf(out, "# analysis. This report is the INPUT for Fas B step 5 (palette/\n");
	fprintf(out, "# brightness variants), not a complete asset manifest on its own.\n");
	fprintf(out, "#\n");
	fprintf(out, "# Format: \"pal <n>: <count> distinct picnums\" followed by one\n");
	fprintf(out, "# \"  <picnum> x<references>\" line per picnum, sorted by picnum.\n\n");

	for (pal = 0; pal < 256; pal++) {
		long ndistinct = 0, tp;
		if (!manifest_pal_used[pal]) continue;
		for (tp = 0; tp < (long)MAXTILES_TOOL; tp++) if (manifest_counts[pal][tp] > 0) ndistinct++;
		fprintf(out, "pal %d: %ld distinct picnums\n", pal, ndistinct);
		for (tp = 0; tp < (long)MAXTILES_TOOL; tp++) {
			if (manifest_counts[pal][tp] > 0)
				fprintf(out, "  %ld x%ld\n", tp, manifest_counts[pal][tp]);
		}
		fprintf(out, "\n");
	}

	{
		long nonzero_distinct = 0, nonzero_refs = 0, tp;
		int p2;
		for (p2 = 1; p2 < 256; p2++) {
			if (!manifest_pal_used[p2]) continue;
			for (tp = 0; tp < (long)MAXTILES_TOOL; tp++)
				if (manifest_counts[p2][tp] > 0) { nonzero_distinct++; nonzero_refs += manifest_counts[p2][tp]; }
		}
		fprintf(out, "# summary: non-zero-pal usage: %ld distinct (pal,picnum) pairs, "
			"%ld total references\n", nonzero_distinct, nonzero_refs);
	}

	/* Opus review round 5, P2: an unchecked fclose() can swallow a late
	   write failure (e.g. ENOSPC flushing stdio's buffer) and still
	   print success with exit 0 -- fflush+ferror+fclose, in that order,
	   catches it before the "written" line is ever printed. */
	if (fflush(out) != 0 || ferror(out) || fclose(out) != 0)
		fatal("write error (close, manifest)");
	fprintf(stderr, "sheetpack: manifest written -> %s\n", outpath);
}

/* D2: alignment gaps (index-end -> payloadoffset, and between payload
   entries) are zero-filled, not left as holes -- sparse files aren't
   portable and the runtime's Seek+Read expects real bytes. */
static void write_zeros(FILE *out, ULONG n)
{
	static const UBYTE zero[4096] = { 0 };
	while (n > 0) {
		ULONG chunk = (n > (ULONG)sizeof(zero)) ? (ULONG)sizeof(zero) : n;
		if (fwrite(zero, 1, chunk, out) != chunk) fatal("write error (padding)");
		n -= chunk;
	}
}

/* Round v up to the next multiple of a (a a power of two); 0 stays 0. */
static ULONG align_up(ULONG v, ULONG a)
{
	return (v + (a - 1)) & ~(a - 1);
}

/*****************************************************************************/

#ifdef SHEETPACK_HD
/*
 * D11: the duke3d.hdt sidecar -- CPU-side 2x indexed art for the samplers
 * Maggie never reaches (translucent walls and sprites, floor sprites on the
 * CPU arm, slopes, the whole dorotatesprite family). Written from the SAME
 * hd_tile[]/hd_shift[] arrays --hd/--hdtest filled, so the sidecar's
 * coverage is by construction the package's HD coverage: one acceptance
 * rule, not two that could drift.
 *
 * Layout and constants come from engine/src/hdart.h, which the Amiga
 * loader includes too. Payload is the tile exactly as hd_load_dir stored
 * it: column-major, 2*aw by 2*ah, Duke indices with 255 transparent.
 *
 * Bounded by MSC_CRC_TILES, the TARGET's MAXTILES, not by the host parser's
 * MAXTILES_TOOL (9216). The runtime validates every entry against its own
 * MAXTILES of 6144 and refuses the WHOLE file on an out-of-range picnum, so
 * a single host-only high tile would otherwise cost CPU HD art for every
 * valid tile below it -- fail-closed applied to input the packer had no
 * business emitting (Codex review, P2). It also makes the u16 picnum field
 * unrepresentable-by-construction rather than checked.
 */
/*
 * The sidecar's consumer has a precondition the DXT1 sheet path does not: the
 * CPU samplers' single-period repeat (hd_row_vline, engine/src/hdart.h) is
 * exact only from two texels up, so engine/src/a16.c's hd_get() declines any
 * thinner tile. Writing one anyway would put a tile in the file, count it in
 * the runtime's "resident" total, and then silently never serve it -- the
 * silent degrade this feature exists to abolish. Skipped here rather than in
 * hd_load_dir(), which is D1's shared acceptance rule and governs duke3d.msc
 * too. Unreachable with the ERP pack: its thinnest covered tile is 4x2, and
 * none of the GRP's ten sub-two-texel tiles has a PNG at all.
 */
static int hdt_tile_usable(int aw, int ah)
{
	return aw >= 2 && ah >= 2;
}

static void write_hdt(const char *path)
{
	UBYTE hdr[HDT_HDRBYTES], ent[HDT_ENTBYTES];
	FILE *out;
	long picnum, count = 0;
	unsigned long payloadbytes = 0, relpos = 0;

	for (picnum = 0; picnum < (long)MSC_CRC_TILES; picnum++) {
		int aw = tilesizx[picnum], ah = tilesizy[picnum];
		if (aw <= 0 || ah <= 0) continue;
		if (!hd_shift_of((int)picnum) || !hd_data_of((int)picnum)) continue;
		if (!hdt_tile_usable(aw, ah)) continue;
		count++;
		payloadbytes += hdt_tilebytes(aw, ah);
		if (payloadbytes > 0x7FFFFFFFUL)
			fatal("hdt: payload would exceed 2GB (picnum %ld)", picnum);
	}

	/*
	 * A sidecar with no tiles is a packaging mistake, not a valid output:
	 * --hdt without --hd (or with an --hd directory that ingested nothing)
	 * would otherwise write a well-formed empty container with a valid
	 * artcrc, which the runtime then refuses as "implausible header counts"
	 * -- a true diagnosis of the wrong problem, a boot later (Opus review
	 * round 2, P2). Fail here, where the cause is visible.
	 */
	if (count == 0)
		fatal("--hdt: no HD tiles were ingested -- give --hd <dir> (or "
			"--hdtest) as well, and check its ingest counts above");

	out = fopen(path, "wb");
	if (!out) fatal("cannot create '%s'", path);

	memcpy(hdr, HDT_MAGIC, HDT_MAGICBYTES);
	put_u16be(hdr + 4, (UWORD)HDT_VERSION);
	put_u16be(hdr + 6, 0);					/* reserved */
	put_u32be(hdr + 8, (ULONG)count);
	put_u32be(hdr + 12, (ULONG)payloadbytes);
	put_u32be(hdr + 16, g_artcrc);
	if (fwrite(hdr, 1, HDT_HDRBYTES, out) != HDT_HDRBYTES)
		fatal("write error (hdt header)");

	/* Index, ascending picnum -- the loop order IS ascending, which is what
	   lets the runtime walk it once and lets the host parse check sorting. */
	for (picnum = 0; picnum < (long)MSC_CRC_TILES; picnum++) {
		int aw = tilesizx[picnum], ah = tilesizy[picnum];
		if (aw <= 0 || ah <= 0) continue;
		if (!hd_shift_of((int)picnum) || !hd_data_of((int)picnum)) continue;
		if (!hdt_tile_usable(aw, ah)) continue;
		put_u16be(ent + 0, (UWORD)picnum);
		put_u16be(ent + 2, 0);				/* reserved */
		put_u32be(ent + 4, (ULONG)relpos);
		if (fwrite(ent, 1, HDT_ENTBYTES, out) != HDT_ENTBYTES)
			fatal("write error (hdt index)");
		relpos += hdt_tilebytes(aw, ah);
	}

	relpos = 0;
	for (picnum = 0; picnum < (long)MSC_CRC_TILES; picnum++) {
		int aw = tilesizx[picnum], ah = tilesizy[picnum];
		unsigned long n;
		const UBYTE *src;
		if (aw <= 0 || ah <= 0) continue;
		if (!hd_shift_of((int)picnum) || !hd_data_of((int)picnum)) continue;
		if (!hdt_tile_usable(aw, ah)) continue;
		src = hd_data_of((int)picnum);
		n = hdt_tilebytes(aw, ah);
		if (fwrite(src, 1, (size_t)n, out) != (size_t)n)
			fatal("write error (hdt payload, picnum %ld)", picnum);
		relpos += n;
	}
	if (relpos != payloadbytes)
		fatal("internal error: hdt payload size mismatch (%lu != %lu)",
			relpos, payloadbytes);

	if (fflush(out) != 0 || ferror(out) || fclose(out) != 0)
		fatal("write error (close, %s)", path);

	fprintf(stderr, "sheetpack: hdt %ld tiles, %lu payload bytes -> %s\n",
		count, payloadbytes, path);
}
#endif /* SHEETPACK_HD */

int main(int argc, char **argv)
{
	const char *input = NULL;
	const char *manifest_out = NULL;
	char outpath[600] = { 0 };
	const char *hdpath = NULL;
	const char *hdtpath = NULL;
	int hdtest = 0;
	char dir[512];
	grpfile grp, *g = NULL;
	UBYTE *palbuf; long pallen;
	UBYTE pal8[768];
	int i;
	long picnum;
	FILE *out;
	UBYTE hdrbuf[32], entbuf[16];
	ULONG indexoff, payloadoff, payloadbytes;

	for (i = 1; i < argc; i++) {
		if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) {
			snprintf(outpath, sizeof outpath, "%s", argv[++i]);
		} else if (strcmp(argv[i], "--manifest") == 0 && i + 1 < argc) {
			manifest_out = argv[++i];
		} else if (strcmp(argv[i], "--hdtest") == 0) {
			hdtest = 1;
		} else if (strcmp(argv[i], "--hd") == 0 && i + 1 < argc) {
			hdpath = argv[++i];
		} else if (strcmp(argv[i], "--hdt") == 0 && i + 1 < argc) {
			hdtpath = argv[++i];
		} else if (strcmp(argv[i], "-v") == 0) {
			g_verbose = 1;
		} else if (!input) {
			input = argv[i];
		} else {
			fatal("unexpected argument: %s", argv[i]);
		}
	}
	if (!input) {
		fprintf(stderr, "usage: sheetpack <duke3d.grp | directory> [-o out] [-v]\n");
		fprintf(stderr, "       sheetpack <duke3d.grp | directory> --manifest <out.txt> [-v]\n");
#ifdef SHEETPACK_HD
		/* Host build only -- the cross build fatals on both flags, so it
		   must not advertise them (tools/build_sheetpack.sh: -DSHEETPACK_HD
		   is passed for `host`, never for the `cross` target). */
		fprintf(stderr, "       sheetpack <duke3d.grp | directory> --hd <dir> [-o out] [-v]\n");
		fprintf(stderr, "         --hd <dir>   2x replacement art, one tileNNNN.png per tile\n");
		fprintf(stderr, "         --hdtest     synthesise a 2x checkerboard instead (data-path probe)\n");
		fprintf(stderr, "         --hdt <out>  also write the duke3d.hdt CPU-side sidecar (D11)\n");
#endif
		return 1;
	}

	if (grp_open(input, &grp)) {
		g = &grp;
		path_dirname(input, dir, sizeof dir);
		if (g_verbose) fprintf(stderr, "GRP: %s (%lu members), dir '%s'\n",
			input, (unsigned long)grp.nents, dir);
	} else {
		snprintf(dir, sizeof dir, "%s", input);
		{
			size_t n = strlen(dir);
			if (n > 0 && dir[n - 1] != '/' && dir[n - 1] != ':') {
				if (n + 1 < sizeof dir) { dir[n] = '/'; dir[n + 1] = '\0'; }
			}
		}
		if (g_verbose) fprintf(stderr, "directory mode: '%s'\n", dir);
	}

	if (!get_resource(dir, g, "PALETTE.DAT", &palbuf, &pallen))
		fatal("cannot find PALETTE.DAT under '%s' (neither a valid GRP nor "
			"a directory with loose files)", input);
	if (pallen < 768) fatal("PALETTE.DAT too short (%ld bytes)", pallen);
	/* PALETTE.DAT is 6-bit RGB; curpalette bakes the <<2 (decision 5). */
	for (i = 0; i < 768; i++) pal8[i] = (UBYTE)(palbuf[i] << 2);

	load_all_art(dir, g);

	/* D5: --manifest is a separate offline-analysis mode -- generates its
	   text report and exits, never writes duke3d.msc. tilepicanm[] (just
	   populated by load_all_art above) is all it needs beyond the raw
	   MAP data itself. */
	if (manifest_out) {
		free(palbuf);
		run_manifest(dir, g, manifest_out);
		return 0;
	}

	/*
	 * D3: artcrc content ID. CRC32 over (tilesizx, tilesizy, picanm) as
	 * u16be/u16be/u32be for picnum 0..MSC_CRC_TILES-1, an absent tile
	 * (never covered by any loaded ART file, or explicitly zeroed by one)
	 * contributing zeros -- then the 768 RAW (pre-shift) PALETTE.DAT
	 * bytes, read from palbuf above before the <<2 conversion into pal8.
	 * Computed here, before palbuf is freed.
	 */
	{
		unsigned long artcrc = 0xFFFFFFFFUL;
		long tp;
		msc_crc32_build_table();
		for (tp = 0; tp < (long)MSC_CRC_TILES; tp++) {
			UBYTE tmp[8];
			msc_artcrc_tile_bytes(tmp, (unsigned int)tilesizx[tp],
				(unsigned int)tilesizy[tp], (unsigned long)tilepicanm[tp]);
			artcrc = msc_crc32_update(artcrc, tmp, 8);
		}
		artcrc = msc_crc32_update(artcrc, palbuf, 768);
		artcrc ^= 0xFFFFFFFFUL;
		g_artcrc = (ULONG)artcrc;
	}
	free(palbuf);

	if (outpath[0] == '\0') path_join(outpath, sizeof outpath, dir, "duke3d.msc");

	if (hdtest) {
#ifdef SHEETPACK_HD
		hd_make_test();
#else
		fatal("--hdtest needs the host build (SHEETPACK_HD)");
#endif
	}
	if (hdpath) {
#ifdef SHEETPACK_HD
		hd_load_dir(hdpath, pal8);
#else
		fatal("--hd needs the host build (SHEETPACK_HD)");
#endif
	}
	if (hdtpath) {
#ifdef SHEETPACK_HD
		/* After --hd/--hdtest filled the arrays and after g_artcrc was
		   computed above: the sidecar stamps the SAME artcrc the package
		   does, which is what lets the runtime refuse a stale pair. */
		write_hdt(hdtpath);
#else
		fatal("--hdt needs the host build (SHEETPACK_HD)");
#endif
	}

	for (picnum = 0; picnum < (long)MAXTILES_TOOL; picnum++) {
		int w = tilesizx[picnum], h = tilesizy[picnum];
		if (w <= 0 || h <= 0) continue;
		if (w > 1024 || h > 1024) continue;
		if ((w & (w - 1)) == 0) push_entry((int)picnum, 0, w, h, pal8);
		push_entry((int)picnum, 1, w, h, pal8);
	}

	qsort(entries, (size_t)nentries, sizeof(entry), cmp_entry);

	/*
	 * D1/D2: header is 32 bytes, index follows immediately, payload starts
	 * at the next 2048-aligned position after the index, and each entry's
	 * own (payload-relative) offset is independently 2048-aligned too --
	 * the tool zero-fills every gap this creates.
	 */
	indexoff = 32;
	{
		ULONG indexend = indexoff + 16 * (ULONG)nentries;
		ULONG relpos = 0;

		if (indexend > 0x7FFFFFFFu)
			fatal("output index would exceed 2GB");
		payloadoff = align_up(indexend, MSC_ALIGN);
		if (payloadoff < indexend || payloadoff > 0x7FFFFFFFu)
			fatal("output index would exceed 2GB");

		for (i = 0; i < nentries; i++) {
			ULONG aligned = align_up(relpos, MSC_ALIGN);
			/* The index's offset field is a u32 (decision D2), and the
			   loader's file-length arithmetic (mag16_cache_init) assumes
			   a file under 2GB; fail loudly rather than silently wrap.
			   Checked against payloadoff + aligned, the real absolute
			   file position this entry lands at. */
			if (aligned < relpos || payloadoff > 0x7FFFFFFFu - aligned
			 || (ULONG)entries[i].len > 0x7FFFFFFFu - (payloadoff + aligned))
				fatal("output would exceed 2GB (picnum %d)", entries[i].picnum);
			entries[i].fileoffset = aligned;
			relpos = aligned + (ULONG)entries[i].len;
		}
		payloadbytes = relpos;
	}

	out = fopen(outpath, "wb");
	if (!out) fatal("cannot create '%s'", outpath);

	memcpy(hdrbuf, "MSC2", 4);
	{
		/* v3 only when the package actually contains an HD entry, so
		   ordinary packs stay readable by binaries without HD support
		   and HD packs are refused by them instead of misread. */
		long k; int anyhd = 0;
		for (k = 0; k < nentries; k++) if (entries[k].hdshift) { anyhd = 1; break; }
		put_u16be(hdrbuf + 4, anyhd ? 3 : 2);
	}
	put_u16be(hdrbuf + 6, 0);
	put_u32be(hdrbuf + 8, (ULONG)nentries);
	put_u32be(hdrbuf + 12, indexoff);
	put_u32be(hdrbuf + 16, payloadoff);
	put_u32be(hdrbuf + 20, payloadbytes);
	put_u32be(hdrbuf + 24, g_artcrc);
	put_u32be(hdrbuf + 28, 0);				/* reserved2 */
	if (fwrite(hdrbuf, 1, 32, out) != 32) fatal("write error (header)");

	for (i = 0; i < nentries; i++) {
		entry *e = &entries[i];
		int flags = (e->masked ? 1 : 0) | (e->padded ? 2 : 0);
		put_u16be(entbuf + 0, (UWORD)e->picnum);
		entbuf[2] = 0;						/* pal */
		entbuf[3] = (UBYTE)flags;
		entbuf[4] = (UBYTE)e->log2size;
		entbuf[5] = (UBYTE)e->mips;
		put_u16be(entbuf + 6, (UWORD)e->tw);
		put_u16be(entbuf + 8, (UWORD)e->th);
		put_u32be(entbuf + 10, e->fileoffset);		/* D2: payload-relative */
		entbuf[14] = (UBYTE)e->hdshift;		/* was reserved in MSC2 */
		entbuf[15] = 0;
		if (fwrite(entbuf, 1, 16, out) != 16) fatal("write error (index)");
	}

	write_zeros(out, payloadoff - (indexoff + 16 * (ULONG)nentries));

	{
		ULONG relpos = 0;
		for (i = 0; i < nentries; i++) {
			entry *e = &entries[i];
			write_zeros(out, e->fileoffset - relpos);
			if (fwrite(e->payload, 1, (size_t)e->len, out) != (size_t)e->len)
				fatal("write error (payload, picnum %d)", e->picnum);
			relpos = e->fileoffset + (ULONG)e->len;
		}
		if (relpos != payloadbytes)
			fatal("internal error: payload size mismatch (%lu != %lu)",
				(unsigned long)relpos, (unsigned long)payloadbytes);
	}
	/* Opus review round 5, P2: see the matching fix in run_manifest() --
	   an unchecked fclose() can ship a truncated .msc with exit 0. */
	if (fflush(out) != 0 || ferror(out) || fclose(out) != 0)
		fatal("write error (close, %s)", outpath);

	/* Always printed, -v or not: the one-line confirmation of what was
	   written and where, not a verbose-only diagnostic. */
	fprintf(stderr, "sheetpack: %ld entries -> %s\n", nentries, outpath);

	return 0;
}
