/*
 * introui.c -- the intro screens, composited directly in RGB565.
 *
 * Why not the 8-bit path: everything here is gradients, glows and small text,
 * and those are exactly what a 256-colour palette ruins. In DUKE16 mode the
 * frame IS RGB565 (a16.c), so writing it directly buys true-colour ramps with
 * no banding and lets the type be ANTI-ALIASED, which is the single thing
 * that separates a 1996 loading screen from a 2026 one. The engine is not
 * involved: during the intro nothing else draws, so there is no interop to
 * respect -- one pass over the frame and a nextpage().
 *
 * Cost: the static ground is composed ONCE into an off-screen RGB565 buffer,
 * then each frame is a straight copy of it plus the few live elements (bar,
 * label, breathing ember). That is cheaper than the full-screen ANM blit it
 * replaces -- which measured ~39 ms a frame before it was unrotated, and
 * ~7 ms after (tasks/hd-coverage-2026-08-23.md).
 *
 * Falls back to a plain clear when duke16live is 0, so a non-DUKE16 build
 * shows something sane rather than garbage.
 *
 * Layout is native 640x360. The HD logo tiles are blitted 1:1 -- no scaling,
 * so they are pixel-exact rather than resampled.
 */

#include "duke3d.h"
#include "introart.h"

extern intptr_t frameplace;
extern int ylookup[];
extern int duke16live;
/* a16.c. uint16_t is unsigned short on this target; spelled that way so this
   file needs no stdint.h and cannot disagree with the engine's own headers. */
extern unsigned short a16_color(int idx);

/*****************************************************************************/
/* Colour                                                                    */
/*****************************************************************************/

#define R5(c) (((c) >> 11) & 31)
#define G6(c) (((c) >> 5) & 63)
#define B5(c) ((c) & 31)
/* 565 channel -> 8 bits by replication, not by division: (v*255)/31 is a
   divide per channel per pixel and these run in inner loops. */
#define R8(c) ((R5(c) << 3) | (R5(c) >> 2))
#define G8(c) ((G6(c) << 2) | (G6(c) >> 4))
#define B8(c) ((B5(c) << 3) | (B5(c) >> 2))

static inline unsigned short rgb565(int r, int g, int b)
{
	if (r < 0) r = 0;
	if (r > 255) r = 255;
	if (g < 0) g = 0;
	if (g > 255) g = 255;
	if (b < 0) b = 0;
	if (b > 255) b = 255;
	return (unsigned short)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}

/*
 * c over dst at coverage a (0..255), interpolated INSIDE 565 space.
 *
 * The obvious form expands both sides to 8 bits per channel, which costs three
 * integer divides per pixel (x*255/31, /63, /31). On 68k a divide is tens of
 * cycles, and the menu scrim alone covers ~93000 pixels a frame -- that was
 * the "menus are sluggish when you press up/down" report: roughly 280000
 * divides per frame. Interpolating in the packed widths needs three multiplies
 * and three shifts, no divides and no clamping, because an interpolation
 * between two in-range values cannot leave the range. The precision lost is
 * below one step of the channel it lives in.
 */
static inline unsigned short mix565(unsigned short dst, int r, int g, int b, int a)
{
	int dr = R5(dst), dg = G6(dst), db = B5(dst);
	int sr = r >> 3, sg = g >> 2, sb = b >> 3;

	dr += ((sr - dr) * a) >> 8;
	dg += ((sg - dg) * a) >> 8;
	db += ((sb - db) * a) >> 8;
	return (unsigned short)((dr << 11) | (dg << 5) | db);
}

static unsigned short *ground;		/* xdim*ydim RGB565, composed once */
static int ground_w, ground_h;
static int ground_kind;			/* which composition is in the buffer */

/* used by ground_want() to bake the menu furniture, defined further down */
static void mnu_rule(int y);
static void ground_logo(int cx, int cy);
static void ground_want(int kind);

/*
 * Ground access for the one thing introui still composes into it: the logo
 * and its bloom, which needs the asset and so cannot live in introart.c.
 */
static void gr_put(int x, int y, int r, int g, int b)
{
	if (!ground || x < 0 || x >= ground_w || y < 0 || y >= ground_h) return;
	ground[y * ground_w + x] = rgb565(r, g, b);
}
static void gr_get(int x, int y, int *r, int *g, int *b)
{
	unsigned short c;
	if (!ground || x < 0 || x >= ground_w || y < 0 || y >= ground_h) {
		*r = *g = *b = 0; return;
	}
	c = ground[y * ground_w + x];
	*r = R8(c); *g = G8(c); *b = B8(c);
}

/*****************************************************************************/
/* Draw target                                                               */
/*                                                                           */
/* Always the frame. This used to also address the ground buffer directly,   */
/* for baking the menu's now-removed credit line into it once instead of      */
/* redrawing every frame; nothing else ever needed that second target.       */
/*****************************************************************************/

static inline unsigned short *tgt_row(int y)
{
	return (unsigned short *)frameplace + ylookup[y];
}
static inline int tgt_w(void) { return xdim; }
static inline int tgt_h(void) { return ydim; }

/*****************************************************************************/
/* The 5x7 face                                                              */
/*                                                                           */
/* Duke's own fonts are chunky display faces; a small letter-spaced caps face */
/* is what makes a modern screen read as designed rather than as a HUD. Drawn */
/* through a coverage buffer so it can be anti-aliased -- see intro_text().   */
/*****************************************************************************/

typedef struct { const char *rows[7]; unsigned char w; } glyph_t;

static const glyph_t FONT[] = {
#define G(c,w,a,b,d,e,f,g,h) { { a,b,d,e,f,g,h }, w }
	/* index by ASCII - 32, sparse: unknown glyphs advance as a space */
	G(' ',3, "000","000","000","000","000","000","000"),
	G('!',1, "1","1","1","1","1","0","1"),
	G('"',3, "101","101","000","000","000","000","000"),
	G('#',5, "01010","11111","01010","01010","11111","01010","00000"),
	G('$',5, "01110","10100","01110","00101","01110","00100","00000"),
	G('%',5, "10001","00010","00100","01000","10001","00000","00000"),
	G('&',5, "01100","10010","01100","10101","10010","10010","01101"),
	G('\'',1,"1","1","0","0","0","0","0"),
	G('(',2, "01","10","10","10","10","10","01"),
	G(')',2, "10","01","01","01","01","01","10"),
	G('*',3, "101","010","101","000","000","000","000"),
	G('+',5, "00000","00100","00100","11111","00100","00100","00000"),
	G(',',2, "00","00","00","00","00","01","10"),
	G('-',5, "00000","00000","00000","11111","00000","00000","00000"),
	G('.',1, "0","0","0","0","0","0","1"),
	G('/',5, "00001","00010","00010","00100","01000","01000","10000"),
	G('0',5, "01110","10001","10011","10101","11001","10001","01110"),
	G('1',5, "00100","01100","00100","00100","00100","00100","01110"),
	G('2',5, "01110","10001","00001","00110","01000","10000","11111"),
	G('3',5, "11110","00001","00001","01110","00001","00001","11110"),
	G('4',5, "00010","00110","01010","10010","11111","00010","00010"),
	G('5',5, "11111","10000","11110","00001","00001","10001","01110"),
	G('6',5, "01110","10000","11110","10001","10001","10001","01110"),
	G('7',5, "11111","00001","00010","00100","01000","01000","01000"),
	G('8',5, "01110","10001","10001","01110","10001","10001","01110"),
	G('9',5, "01110","10001","10001","01111","00001","00001","01110"),
	G(':',1, "0","1","0","0","0","1","0"),
	G(';',2, "00","01","00","00","00","01","10"),
	G('<',3, "001","010","100","100","100","010","001"),
	G('=',5, "00000","00000","11111","00000","11111","00000","00000"),
	G('>',3, "100","010","001","001","001","010","100"),
	G('?',5, "01110","10001","00001","00110","00100","00000","00100"),
	G('@',5, "01110","10001","10111","10101","10111","10000","01110"),
	G('A',5, "01110","10001","10001","11111","10001","10001","10001"),
	G('B',5, "11110","10001","10001","11110","10001","10001","11110"),
	G('C',5, "01111","10000","10000","10000","10000","10000","01111"),
	G('D',5, "11110","10001","10001","10001","10001","10001","11110"),
	G('E',5, "11111","10000","10000","11110","10000","10000","11111"),
	G('F',5, "11111","10000","10000","11110","10000","10000","10000"),
	G('G',5, "01111","10000","10000","10111","10001","10001","01111"),
	G('H',5, "10001","10001","10001","11111","10001","10001","10001"),
	G('I',3, "111","010","010","010","010","010","111"),
	G('J',5, "00111","00010","00010","00010","00010","10010","01100"),
	G('K',5, "10001","10010","10100","11000","10100","10010","10001"),
	G('L',5, "10000","10000","10000","10000","10000","10000","11111"),
	G('M',5, "10001","11011","10101","10001","10001","10001","10001"),
	G('N',5, "10001","11001","10101","10011","10001","10001","10001"),
	G('O',5, "01110","10001","10001","10001","10001","10001","01110"),
	G('P',5, "11110","10001","10001","11110","10000","10000","10000"),
	G('Q',5, "01110","10001","10001","10001","10101","10010","01101"),
	G('R',5, "11110","10001","10001","11110","10100","10010","10001"),
	G('S',5, "01111","10000","10000","01110","00001","00001","11110"),
	G('T',5, "11111","00100","00100","00100","00100","00100","00100"),
	G('U',5, "10001","10001","10001","10001","10001","10001","01110"),
	G('V',5, "10001","10001","10001","10001","01010","01010","00100"),
	G('W',5, "10001","10001","10001","10101","10101","11011","10001"),
	G('X',5, "10001","10001","01010","00100","01010","10001","10001"),
	G('Y',5, "10001","10001","01010","00100","00100","00100","00100"),
	G('Z',5, "11111","00001","00010","00100","01000","10000","11111"),
#undef G
};
#define FONT_N ((int)(sizeof FONT / sizeof FONT[0]))

static const glyph_t *glyph_of(char c)
{
	int i = (unsigned char)c;

	if (i >= 'a' && i <= 'z') i -= 32;
	i -= 32;
	if (i < 0 || i >= FONT_N) return &FONT[0];
	return &FONT[i];
}

/*
 * Coverage-rendered text. The 5x7 bitmap is expanded by `sc` and the coverage
 * is BOX-FILTERED as it is expanded, which is what softens the edges: a
 * hard-edged 5x7 face blown up 2x looks like 1996, the same face with a one-
 * sample soft edge reads as type. `track` is extra letter spacing -- the
 * spacing is the design, so it is a parameter rather than a constant.
 */
static int text_width(const char *s, int sc, int track)
{
	int w = 0;

	for (; *s; s++) w += glyph_of(*s)->w * sc + track;
	return w > track ? w - track : 0;
}

/*
 * Coverage per glyph cell, computed once. The neighbour scan that softens the
 * edges depends only on the glyph, so doing it per draw meant 315 tests per
 * character per frame -- pure waste at 11 fps.
 */
static unsigned char cov_tab[FONT_N][7][5];
static char cov_done;

static void cov_build(void)
{
	int g, px, py;

	for (g = 0; g < FONT_N; g++) {
		const glyph_t *gl = &FONT[g];
		int cw = gl->w;
		for (py = 0; py < 7; py++)
			for (px = 0; px < 5; px++) {
				int nb = 0, cnt = 0, dx, dy;
				if (px >= cw) { cov_tab[g][py][px] = 0; continue; }
				if (gl->rows[py][px] == '1') { cov_tab[g][py][px] = 255; continue; }
				for (dy = -1; dy <= 1; dy++)
					for (dx = -1; dx <= 1; dx++) {
						int qx = px + dx, qy = py + dy;
						if (qx < 0 || qx >= cw || qy < 0 || qy >= 7) continue;
						cnt++;
						if (gl->rows[qy][qx] == '1') nb++;
					}
				cov_tab[g][py][px] = (unsigned char)(cnt ? (nb * 70) / cnt : 0);
			}
	}
	cov_done = 1;
}

static void intro_text(int x, int y, const char *s, int r, int g, int b,
	int sc, int track, int alpha)
{
	int gx = x, W = tgt_w(), H = tgt_h();

	if (!cov_done) cov_build();
	for (; *s; s++) {
		const glyph_t *gl = glyph_of(*s);
		int gi = (int)(gl - FONT), cw = gl->w, px, py, sx, sy;

		for (py = 0; py < 7; py++) {
			for (sy = 0; sy < sc; sy++) {
				int fy = y + py * sc + sy;
				unsigned short *row;
				if (fy < 0 || fy >= H) continue;
				row = tgt_row(fy);
				for (px = 0; px < cw; px++) {
					int cv = cov_tab[gi][py][px], a;
					if (!cv) continue;
					a = (cv * alpha) >> 8;
					if (a <= 4) continue;
					for (sx = 0; sx < sc; sx++) {
						int fx = gx + px * sc + sx;
						if (fx < 0 || fx >= W) continue;
						row[fx] = mix565(row[fx], r, g, b, a);
					}
				}
			}
		}
		gx += cw * sc + track;
	}
}

/*****************************************************************************/
/* The ground                                                                */
/*****************************************************************************/



/*****************************************************************************/
/* The logo assets                                                           */
/*                                                                           */
/* duke3d.dlg -- "DLG2", u16 count, then per image u16 w, u16 h and w*h of    */
/* { u16 rgb565, u8 alpha }, row-major. Image 0 is the Duke Nukem 3D lockup,  */
/* image 1 the Apollo/Vampire mark.                                          */
/*                                                                           */
/* True colour with real alpha, because the logo is what this screen is built */
/* around and the 1x tile doubled was its one weak element -- 187x41 of       */
/* palette art cannot carry a 640-wide frame. Kept as a FILE rather than      */
/* baked into the binary: an asset is an asset, and it can be re-cut without  */
/* a rebuild. A missing file falls back to the tiles, so the screen never     */
/* depends on it.                                                            */
/*****************************************************************************/

#define DLG_MAX 8

static unsigned char *dlg;			/* the whole file */
static const unsigned char *dlg_px[DLG_MAX];	/* pixels of each image */
static int dlg_w[DLG_MAX], dlg_h[DLG_MAX], dlg_n;

static void dlg_load(void)
{
	int fh, len, i;
	unsigned char *p;
	long left;

	if (dlg) return;
	fh = kopen4load("duke3d.dlg", 0);
	if (fh == -1) return;
	len = kfilelength(fh);
	if (len < 6) { kclose(fh); return; }
	dlg = (unsigned char *)Bmalloc((size_t)len);
	if (!dlg) { kclose(fh); return; }
	if (kread(fh, dlg, len) != len) { kclose(fh); Bfree(dlg); dlg = NULL; return; }
	kclose(fh);
	if (Bmemcmp(dlg, "DLG2", 4)) { Bfree(dlg); dlg = NULL; return; }

	dlg_n = (dlg[4] << 8) | dlg[5];
	if (dlg_n < 1 || dlg_n > DLG_MAX) { dlg_n = 0; Bfree(dlg); dlg = NULL; return; }
	p = dlg + 6;
	left = (long)len - 6;
	for (i = 0; i < dlg_n; i++) {
		long need;
		if (left < 4) { dlg_n = i; break; }
		dlg_w[i] = (p[0] << 8) | p[1];
		dlg_h[i] = (p[2] << 8) | p[3];
		p += 4; left -= 4;
		need = (long)dlg_w[i] * dlg_h[i] * 3;
		if (dlg_w[i] < 1 || dlg_h[i] < 1 || need > left) { dlg_n = i; break; }
		dlg_px[i] = p;
		p += need; left -= need;
	}
}

/*
 * A full-frame dlg image copied into the ground buffer.
 *
 * This is how the title gets its picture: the owner supplied real Duke art and
 * three attempts at synthesising that look procedurally had produced, in order,
 * a tidy skyline, a sunset, and a beige nebula. Procedural noise does not make
 * a painted fireball look painted. Using the painting does.
 */
static int dlg_to_ground(int idx)
{
	const unsigned char *p;
	int x, y;

	if (idx < 0 || idx >= dlg_n || !dlg_px[idx] || !ground) return 0;
	if (dlg_w[idx] != ground_w || dlg_h[idx] != ground_h) return 0;
	p = dlg_px[idx];
	for (y = 0; y < ground_h; y++)
		for (x = 0; x < ground_w; x++, p += 3)
			ground[y * ground_w + x] = (unsigned short)((p[0] << 8) | p[1]);
	return 1;
}

/*
 * The logo and its bloom. The bloom is a box-blurred copy of the logo's own
 * alpha, added as warm light -- what makes the lockup sit IN the plate rather
 * than on top of it.
 */
static void ground_logo(int cx, int cy)
{
	/*
	 * PAD must clear the blur's reach on each side, or the glow gets a hard
	 * cutoff at the coverage buffer's edge -- the opposite of diffuse. Three
	 * box-blur passes at radius BLOOM_R spread influence roughly 3*BLOOM_R
	 * px past the source edge, so PAD stays comfortably above that.
	 */
#define BLOOM_R 18
#define PAD 80
	int bw, bh, bx, by, x, y, pass;
	unsigned char *cov, *tmp;
	const unsigned char *p;

	if (dlg_n < 1 || !dlg_px[0]) return;
	bw = dlg_w[0] + PAD * 2; bh = dlg_h[0] + PAD * 2;
	bx = cx - bw / 2; by = cy - bh / 2;
	cov = (unsigned char *)Bcalloc((size_t)bw * bh, 1);
	tmp = (unsigned char *)Bcalloc((size_t)bw * bh, 1);
	if (cov && tmp) {
		p = dlg_px[0];
		for (y = 0; y < dlg_h[0]; y++)
			for (x = 0; x < dlg_w[0]; x++, p += 3)
				cov[(y + PAD) * bw + (x + PAD)] = p[2];
		for (pass = 0; pass < 3; pass++) {		/* separable box blur */
			int r = BLOOM_R;
			for (y = 0; y < bh; y++) {
				int acc = 0;
				for (x = 0; x < bw; x++) {
					acc += cov[y * bw + x];
					if (x > 2 * r) acc -= cov[y * bw + x - 2 * r - 1];
					tmp[y * bw + (x - r < 0 ? 0 : x - r)] =
						(unsigned char)(acc / (2 * r + 1));
				}
			}
			for (x = 0; x < bw; x++) {
				int acc = 0;
				for (y = 0; y < bh; y++) {
					acc += tmp[y * bw + x];
					if (y > 2 * r) acc -= tmp[(y - 2 * r - 1) * bw + x];
					cov[(y - r < 0 ? 0 : y - r) * bw + x] =
						(unsigned char)(acc / (2 * r + 1));
				}
			}
		}
		for (y = 0; y < bh; y++)
			for (x = 0; x < bw; x++) {
				int a = cov[y * bw + x], r, g, b;
				if (a < 3) continue;
				/*
				 * Gain raised alongside BLOOM_R (2026-08-25, owner: make it
				 * read as floating, not pasted on): a wider box blur spreads
				 * the same coverage over more pixels, so peak brightness
				 * drops roughly with the radius ratio unless gain rises to
				 * match -- otherwise "more diffuse" would just mean
				 * "fainter", not softer.
				 */
				a = a * 6;
				if (a > 255) a = 255;
				gr_get(bx + x, by + y, &r, &g, &b);
				gr_put(bx + x, by + y,
					r + ((196 - r) * a >> 8), g + ((104 - g) * a >> 8),
					b + ((20 - b) * a >> 8));
			}
	}
	if (cov) Bfree(cov);
	if (tmp) Bfree(tmp);
#undef BLOOM_R
#undef PAD

	/* then the lockup itself, straight on */
	p = dlg_px[0];
	for (y = 0; y < dlg_h[0]; y++)
		for (x = 0; x < dlg_w[0]; x++, p += 3) {
			int a = p[2], r, g, b;
			unsigned short c;
			if (a < 6) continue;
			c = (unsigned short)((p[0] << 8) | p[1]);
			gr_get(cx - dlg_w[0] / 2 + x, cy - dlg_h[0] / 2 + y, &r, &g, &b);
			gr_put(cx - dlg_w[0] / 2 + x, cy - dlg_h[0] / 2 + y,
				r + ((R8(c) - r) * a >> 8),
				g + ((G8(c) - g) * a >> 8),
				b + ((B8(c) - b) * a >> 8));
		}
}




/*
 * The ground onto the frame, a long at a time. Bmemcpy here is 460 KB per
 * frame and the library's version cannot know the pointers are aligned; two
 * pixels per move is the difference between a copy that fits in a frame and
 * one that does not.
 */
static void ground_blit(void)
{
	unsigned short *fb = (unsigned short *)frameplace;
	int y, n = ground_w >> 1, i;

	for (y = 0; y < ydim; y++) {
		unsigned long *d = (unsigned long *)(fb + ylookup[y]);
		const unsigned long *s = (const unsigned long *)(ground + y * ground_w);

		for (i = 0; i < n; i++) d[i] = s[i];
		if (ground_w & 1)
			(fb + ylookup[y])[ground_w - 1] = ground[y * ground_w + ground_w - 1];
	}
}

/*****************************************************************************/
/* Elements                                                                  */
/*****************************************************************************/

/*
 * Darken a band of the FRAME (not the ground): a legibility plate under text
 * that has to sit over whatever is behind it -- the skyline, the tape, rust.
 * Cheap, and it keeps the type readable without a hard box around it.
 */
static void frame_shade(int x0, int x1, int y0, int y1, int keep)
{
	int x, y;

	if (x0 < 0) x0 = 0;
	if (y0 < 0) y0 = 0;
	if (x1 > tgt_w()) x1 = tgt_w();
	if (y1 > tgt_h()) y1 = tgt_h();
	for (y = y0; y < y1; y++) {
		unsigned short *row = tgt_row(y);
		int k = keep;

		/* soften the top and bottom row so the plate has no hard edge */
		if (y == y0 || y == y1 - 1) k = keep + (256 - keep) / 2;
		for (x = x0; x < x1; x++) {
			unsigned short c = row[x];
			int kk = k;

			/* only the eight-pixel ends taper; the middle is one constant */
			if (x < x0 + 8) kk = 256 - (((256 - k) * ((x - x0) * 32)) >> 8);
			else if (x > x1 - 9) kk = 256 - (((256 - k) * ((x1 - 1 - x) * 32)) >> 8);

			row[x] = (unsigned short)
				(((((c >> 11) & 31) * kk >> 8) << 11)
				| ((((c >> 5) & 63) * kk >> 8) << 5)
				|  (( c        & 31) * kk >> 8));
		}
	}
}

/*
 * The progress bar: a 1px track, a 3px fill that warms along its length, and
 * a specular that travels with the head. Deliberately thin -- a chunky bar is
 * the most dated thing a loading screen can have.
 */
static void intro_bar(int x0, int x1, int y, int num, int den, int phase)
{
	unsigned short *fb = (unsigned short *)frameplace;
	int n = x1 - x0, x, fx, yy;

	if (n <= 1 || y < 1 || y + 4 >= ydim) return;
	fx = den > 0 ? x0 + (int)(((long long)n * num) / den) : x0;
	if (fx > x1) fx = x1;

	for (x = x0; x < x1; x++) {
		if (x < 0 || x >= xdim) continue;
		fb[ylookup[y] + x]     = mix565(fb[ylookup[y] + x], 118, 96, 60, 90);
		fb[ylookup[y + 4] + x] = mix565(fb[ylookup[y + 4] + x], 40, 32, 22, 90);
	}
	for (x = x0; x < fx; x++) {
		int t = ((x - x0) * 256) / n;
		int r = 128 + (t * 90 >> 8), g = 84 + (t * 68 >> 8), b = 22 + (t * 18 >> 8);
		if (x < 0 || x >= xdim) continue;
		for (yy = y + 1; yy <= y + 3; yy++)
			fb[ylookup[yy] + x] = rgb565(r, g, b);
	}
	/* specular: a soft 24px comet behind the head, plus a breathing pulse */
	for (x = fx - 24; x < fx; x++) {
		int d, a;
		if (x < x0 || x < 0 || x >= xdim) continue;
		d = 24 - (fx - x);
		a = (d * d * 255) / (24 * 24);
		a = (a * (200 + phase)) >> 8;
		if (a > 255) a = 255;
		for (yy = y + 1; yy <= y + 3; yy++)
			fb[ylookup[yy] + x] = mix565(fb[ylookup[yy] + x], 255, 226, 150, a);
	}
}

/*
 * An indexed tile onto the frame, coloured from an EXPLICIT 6-bit palette and
 * optionally doubled with bilinear filtering.
 *
 * Two things this has to get right, both learned on hardware:
 *
 * The colour does NOT come from the installed palette. waloff[] is the 1x ART
 * tile -- the HD art is not reachable here, because the loading screen runs
 * WHILE the HD pack is being read -- and the logo tiles' indices are authored
 * for titlepal, not for the game palette. Read through the wrong one they come
 * out violet, which is exactly what the first hardware run showed. Composing
 * in true colour means the palette can simply be named at the call site and
 * converted straight to RGB, with no index round-trip to get wrong.
 *
 * And 187x41 is small on a 640-wide screen, so the logo is doubled. Bilinear
 * rather than nearest: in a dark composition a soft edge reads as depth, a
 * blocky one reads as a 1996 upscale.
 */
static void intro_tile_pal(int picnum, int cx, int cy, const unsigned char *pal6,
	int dbl, int alpha)
{
	unsigned short *fb = (unsigned short *)frameplace;
	unsigned char *src;
	int w, h, x, y, x0, y0;

	if (picnum < 0 || picnum >= MAXTILES) return;
	if (!waloff[picnum]) loadtile((short)picnum);
	src = (unsigned char *)waloff[picnum];
	if (!src) return;
	w = tilesizx[picnum]; h = tilesizy[picnum];
	if (w < 1 || h < 1) return;

	if (!dbl) {
		x0 = cx - w / 2; y0 = cy - h / 2;
		for (x = 0; x < w; x++) {
			int fx = x0 + x;
			if (fx < 0 || fx >= xdim) continue;
			for (y = 0; y < h; y++) {
				int fy = y0 + y;
				unsigned char k = src[x * h + y];	/* ART is column-major */
				if (k == 255 || fy < 0 || fy >= ydim) continue;
				fb[ylookup[fy] + fx] = mix565(fb[ylookup[fy] + fx],
					pal6[k*3+0] << 2, pal6[k*3+1] << 2, pal6[k*3+2] << 2, alpha);
			}
		}
		return;
	}

	/*
	 * 2x bilinear. Each output pixel averages the four 1x texels around its
	 * half-pixel centre, weighting only the OPAQUE ones and carrying their
	 * share into the coverage -- so the silhouette gets a soft edge instead
	 * of a fringe against whatever the background happens to be.
	 */
	x0 = cx - w; y0 = cy - h;
	for (x = 0; x < w * 2; x++) {
		int fx = x0 + x, sx = x >> 1, ox = x & 1;
		if (fx < 0 || fx >= xdim) continue;
		for (y = 0; y < h * 2; y++) {
			int fy = y0 + y, sy = y >> 1, oy = y & 1;
			int ar = 0, ag = 0, ab = 0, aw = 0, i, j;

			if (fy < 0 || fy >= ydim) continue;
			for (i = 0; i <= 1; i++) {
				int tx = sx + (ox ? i : -i);
				if (tx < 0) tx = 0;
				if (tx >= w) tx = w - 1;
				for (j = 0; j <= 1; j++) {
					int ty = sy + (oy ? j : -j);
					int wt = ((i ? 1 : 3) * (j ? 1 : 3));
					unsigned char k;
					if (ty < 0) ty = 0;
					if (ty >= h) ty = h - 1;
					k = src[tx * h + ty];
					if (k == 255) continue;
					ar += (pal6[k*3+0] << 2) * wt;
					ag += (pal6[k*3+1] << 2) * wt;
					ab += (pal6[k*3+2] << 2) * wt;
					aw += wt;
				}
			}
			if (aw < 1) continue;
			{
				int a = (alpha * aw) / 16;
				if (a > 255) a = 255;
				fb[ylookup[fy] + fx] = mix565(fb[ylookup[fy] + fx],
					ar / aw, ag / aw, ab / aw, a);
			}
		}
	}
}

/*****************************************************************************/
/* Screens                                                                   */
/*****************************************************************************/

/*
 * Present an intro/front-end frame. These are not gameplay frames and must not
 * reach the frame-rate instruments: the title runs at ~150 fps and the loading
 * screen at ~10, and both were being folded into the session average and --
 * worse -- were satisfying the warm-up detector before the level they precede
 * had drawn a single world frame (2026-08-26).
 *
 * duke_fps_hold is the same flag the front-end menu raises, and both game
 * loops reassign it every frame, so raising it here cannot leak into
 * gameplay: the next loop iteration that draws a world sets it back to 0.
 */
static void intro_present(void)
{
	extern int duke_fps_hold;	/* engine/src/amilayer.c */

	duke_fps_hold = 1;
	nextpage();
}

int intro_ready(void)
{
	return duke16live && ground != NULL;
}

void intro_init(void)
{
	if (!duke16live) return;
	if (ground && (ground_w != xdim || ground_h != ydim)) {
		Bfree(ground); ground = NULL;
	}
	dlg_load();
	if (!ground) {
		ground_w = xdim; ground_h = ydim;
		ground = (unsigned short *)Bmalloc((size_t)ground_w * ground_h * 2);
		if (!ground) return;
		ground_want(1);
	}
}

void intro_shutdown(void)
{
	if (ground) { Bfree(ground); ground = NULL; }
	if (dlg) { Bfree(dlg); dlg = NULL; dlg_n = 0; }
}

/*
 * The loading screen. `what` is the phase, num/den the real byte counters --
 * a progress bar driven by a timer is a lie, and this one is not.
 */
void intro_loading(const char *what, unsigned long num, unsigned long den, int tick)
{
	static const char *const QUIP[] = {
		"COME GET SOME", "LET'S ROCK", "HAIL TO THE KING BABY",
		"IT'S TIME TO KICK ASS", "GROOVY", "DAMN I'M GOOD"
	};
	int cx = xdim / 2, plate = (dlg_n > 4);
	/*
	 * Measured off the plate, never estimated. A row-brightness profile puts
	 * its hazard tape at 266..269 and its bar recess at 271..288, and the
	 * tape's stripe runs put both between x 161 and 480. An earlier plate was
	 * read off a coarser profile and the bar hung out the bottom of its
	 * recess, which is what the owner saw -- so these come from the picture.
	 *
	 * The percentage sits on the LABEL row, right-aligned: inside the recess
	 * there is nowhere for it that does not touch the bar.
	 */
	int x0 = plate ? 165 : cx - 208, x1 = plate ? 476 : cx + 208;
	int y_label = plate ? 232 : 200;
	int y_bar   = plate ? 277 : 250;	/* centres 5 rows in 271..288 */
	int y_quip  = plate ? 198 : 296;
	int y_pct   = plate ? 232 : 268;
	int y_cred  = plate ? 322 : ydim - 26;
	int pulse = (tick & 63) < 32 ? (tick & 31) : 31 - (tick & 31);
	int w;

	if (!intro_ready()) { clearallviews(0); return; }
	ground_blit();

	if (dlg_n < 1) {
		intro_tile_pal(DUKENUKEM, cx, 70, titlepal, 1, 255);
		intro_tile_pal(THREEDEE, cx + 2, 122, titlepal, 1, 255);
	}

	/*
	 * Label alone when the plate is up -- no percentage (2026-08-25, owner:
	 * the bar already shows it, and the two lines were fighting for the
	 * same width). track dropped 4 -> 3 so the widest label, "WARMING UP
	 * HIGH DETAIL ART", renders at 307 px against the bar's 311 -- at
	 * track 4 it was 332, wider than the bar it sits above.
	 */
	if (plate) {
		w = text_width(what, 2, 3);
		intro_text(cx - w / 2, y_label, what, 232, 214, 182, 2, 3, 240);
	} else {
		w = text_width(what, 2, 4);
		intro_text(cx - w / 2, y_label, what, 232, 214, 182, 2, 4, 240);
	}

	intro_bar(x0, x1, y_bar, (int)(num >> 8), (int)(den >> 8), pulse * 2);

	if (!plate && den) {
		unsigned long p = num / (den / 100 ? den / 100 : 1);
		char pct[8];
		if (p > 100) p = 100;
		Bsnprintf(pct, sizeof pct, "%lu%%", p);
		w = text_width(pct, 2, 3);
		intro_text(x1 - w, y_pct, pct, 238, 178, 70, 2, 3, 255);
	}

	{
		static int pick = -1;
		const char *q;
		if (pick < 0) pick = (int)(getticks() % (sizeof QUIP / sizeof QUIP[0]));
		q = QUIP[pick];
		w = text_width(q, 3, 5);
		intro_text(cx - w / 2, y_quip, q, 186, 138, 52, 3, 5, 255);
	}

	/*
	 * The plate now bakes its own Vampire mark (top-right) and credit line
	 * (bottom) into the art (2026-08-25) -- the code-drawn one would double
	 * both. Only the no-plate fallback still needs it drawn.
	 */
	if (!plate) intro_credit(y_cred);
}

/*
 * The credit line, text only (2026-08-25, owner: drop the Vampire mark on
 * the title screen -- "by ZyBeR" already lives on the loading screen's own
 * plate art, so a second mark here read as tacky rather than as a credit).
 * `mark` keeps the badge for callers that still want it (none currently
 * do, but the plumbing costs nothing and the level-entry/menu screens may
 * want it back).
 *
 * Text names the game's actual content version (Atomic Edition), not the
 * port.
 */
void intro_credit(int y)
{
	static const char *const T = "DUKE NUKEM 3D - ATOMIC EDITION";
	int w = text_width(T, 1, 3);
	int cx = xdim / 2;

	frame_shade(cx - w / 2 - 14, cx + w / 2 + 14, y - 4, y + 11, 105);
	intro_text(cx - w / 2, y, T, 120, 102, 80, 1, 3, 255);
}


/*
 * The chunk hook. mag16 calls this between the 256 KB reads of both payloads,
 * so it is the one place that knows how far the load has got -- the bar is
 * driven by those byte counters, not by a timer.
 */
void intro_loading_step(void)
{
	extern unsigned long mag16_load_total, mag16_load_done;
	extern const char *mag16_load_what;
	extern int dukeanimms;
	static unsigned int last;
	static int tick;
	unsigned int now = getticks();
	char label[48];
	/*
	 * The LAST update is never paced away. The throttle exists to stop the
	 * animation eating the load (tasks/lessons.md 2026-08-23: drawing a frame
	 * per 256 KB cost 45 s of a 125 s load), but it is a pure frame pace and
	 * it has no idea which call is the final one. The final chunk is whatever
	 * the payload leaves over -- 230684 bytes for today's sidecar, ~72 ms of
	 * read at the measured ~3 MB/s, i.e. UNDER the 80 ms pace -- so the frame
	 * that would have shown the finished load was the one most likely to be
	 * dropped, and the last thing ever drawn stayed a chunk short of 100%.
	 * One extra frame per load, only when there is no more work to pace
	 * against.
	 */
	int finished = mag16_load_total && mag16_load_done >= mag16_load_total;

	if (!intro_ready()) return;
	if (!finished && last
	 && now - last < (unsigned int)(dukeanimms > 0 ? dukeanimms : 80))
		return;
	last = now;
	tick++;

	if (mag16_load_what)
		Bsnprintf(label, sizeof label, "WARMING UP %s", mag16_load_what);
	else
		Bstrcpy(label, "WARMING UP");

	intro_loading(label, mag16_load_done, mag16_load_total, tick);
	intro_present();
}

/*****************************************************************************/
/* Frozen-frame menus                                                        */
/*                                                                           */
/* A menu over a live game re-rendered the whole 3D scene every frame for a   */
/* scene that cannot change while the menu holds the game. Snapshot it once   */
/* and blit the snapshot instead: the player still sees their own room behind */
/* the menu, at the cost of a memory copy rather than a render.               */
/*****************************************************************************/

static unsigned short *freeze;
static int freeze_w, freeze_h, freeze_valid;

void menufreeze_drop(void)
{
	freeze_valid = 0;
}

int menufreeze_capture(void)
{
	unsigned short *fb = (unsigned short *)frameplace;
	int y;

	if (!duke16live) return 0;
	if (freeze && (freeze_w != xdim || freeze_h != ydim)) {
		Bfree(freeze); freeze = NULL;
	}
	if (!freeze) {
		freeze_w = xdim; freeze_h = ydim;
		freeze = (unsigned short *)Bmalloc((size_t)freeze_w * freeze_h * 2);
		if (!freeze) return 0;
	}
	for (y = 0; y < freeze_h; y++)
		Bmemcpy(freeze + y * freeze_w, fb + ylookup[y],
			(size_t)freeze_w * sizeof *freeze);
	freeze_valid = 1;
	return 1;
}

int menufreeze_blit(void)
{
	unsigned short *fb = (unsigned short *)frameplace;
	int y;

	if (!freeze_valid || !freeze || !duke16live) return 0;
	if (freeze_w != xdim || freeze_h != ydim) { freeze_valid = 0; return 0; }
	for (y = 0; y < freeze_h; y++)
		Bmemcpy(fb + ylookup[y], freeze + y * freeze_w,
			(size_t)freeze_w * sizeof *freeze);
	return 1;
}

/*****************************************************************************/
/* The title                                                                 */
/*                                                                           */
/* Replaces the stock sequence outright -- the fiery still, the spinning      */
/* logo, the ATOMIC fly-in and the "LOADING..." card that followed it. Those  */
/* are 320x200 art scaled to 640x360, and no amount of filtering makes a      */
/* 1996 screen look designed at this resolution.                             */
/*                                                                           */
/* What replaces it keeps the loading screen's material -- rusted steel, the  */
/* trefoil, hazard tape -- so the intro reads as one suite, and adds the one  */
/* image the game is most known for: the LA skyline at night, which is where  */
/* E1L1 starts. Drawn, not sampled, so it is native 640x360.                 */
/*****************************************************************************/

/*
 * KB_KeyWaiting() only sees keys which produce an ASCII character. The
 * scan-code queue also catches arrows, function keys and modifiers; consume
 * both so "ANY KEY" means every normally mapped Amiga key.
 */
int intro_any_key(void)
{
	int sc, hit = KB_KeyWaiting();

	while ((sc = KB_GetLastScanCode()) != sc_None)
		if (sc > sc_None) hit = 1;
	return hit;
}



/*
 * The sequence. Timed on getticks() because totalclock does not advance
 * outside the game loop, which is the same trap the loading animation fell
 * into.
 *
 * Returns 1 when a key ended it, 0 when the thirty seconds ran out. That is
 * the whole attract decision (owner, 2026-08-28): "PRESS ANY KEY" means the
 * menu, and letting it time out means the demo. playback() falls back to the
 * menu by itself if no demo will open, so the timeout answer is safe even on
 * an install with no demos.
 */
int intro_title_run(void)
{
	unsigned int t0, t, tpresent = 0;
	int cx, keyed = 0;

	if (!intro_ready()) return 1;
	ground_want(2);
	cx = xdim / 2;

	t0 = getticks();
	KB_FlushKeyboardQueue();
	KB_ClearLastScanCode();
	KB_ClearKeysDown();
	for (;;) {
		int i;

		t = getticks() - t0;

		/*
		 * Paced to roughly field rate (20 ms) instead of running flat out.
		 * SAGA latches BPLHPTR at the next vblank (Gunnar, 2026-08-24 --
		 * see the shutdown-path comment in amilayer.c) and does not hold
		 * the CPU back from writing again before that latch happens, so an
		 * unthrottled loop with only FRAME169N buffers can lap the display
		 * and start drawing into a buffer it is still being scanned out of
		 * -- real tearing on the physical screen, not a capture artifact,
		 * which is what this screen's text flashing (reported 2026-08-27)
		 * traced to: this loop measured ~150 fps against a ~50 Hz field.
		 * Nothing here benefits from faster than field rate -- the hairline
		 * and the PRESS ANY KEY plate are the only things that move at all.
		 */
		if (t - tpresent >= 20 || tpresent == 0) {
			tpresent = t;

			ground_blit();

			/*
			 * The logo and the ATOMIC EDITION subtitle used to fade in here,
			 * with a PIPEBOMB_EXPLODE cue on the logo landing and a FLY_BY cue
			 * on the subtitle. Removed at the owner's request: the background
			 * plate carries the screen on its own. The sound cues went with the
			 * visuals they celebrated -- a cue on a timer with nothing on screen
			 * is just a noise.
			 */

			/* a hairline that draws itself outward from the centre */
			if (t > 1500 && dlg_n <= 2) {
				int n = (int)((t - 1500) * 210 / 600);
				if (n > 210) n = 210;
				for (i = 0; i < n; i++) {
					unsigned short *fb = (unsigned short *)frameplace;
					int a = 150 - (i * 150) / 210;
					int xx;
					xx = cx + i; if (xx < xdim)
						fb[ylookup[222] + xx] = mix565(fb[ylookup[222] + xx], 196, 140, 40, a);
					xx = cx - i; if (xx >= 0)
						fb[ylookup[222] + xx] = mix565(fb[ylookup[222] + xx], 196, 140, 40, a);
				}
			}

			/* Static on purpose: alpha animation flickers on the real display. */
			if (t > 2300) {
				const char *pr = "PRESS ANY KEY";
				int w = text_width(pr, 2, 6);
				int py = dlg_n > 2 ? 312 : 258;
				frame_shade(cx - w / 2 - 20, cx + w / 2 + 20, py - 6, py + 16, 92);
				intro_text(cx - w / 2, py, pr, 226, 210, 180, 2, 6, 255);
			}

			intro_credit(ydim - 26);

			intro_present();
		}
		handleevents();
		getpackets();

		if (t > 250 && intro_any_key()) { keyed = 1; break; }
		if (t > 30000u) break;
		/* On the way out of the program: answer "menu", never "start a
		   demo", so nothing loads a level while the game is quitting. */
		if (quitevent) { keyed = 1; break; }
	}
	KB_FlushKeyboardQueue();
	KB_ClearLastScanCode();
	KB_ClearKeysDown();
	return keyed;
}

/*
 * The card that used to say "LOADING..." over a still. Same suite, and it
 * says something useful instead: where you are going.
 */
void intro_level(const char *name, const char *episode)
{
	int cx, w;

	if (!intro_ready()) return;
	if (!ground) return;
	ground_want(2);
	cx = xdim / 2;
	ground_blit();

	w = text_width("ENTERING", 1, 6);
	intro_text(cx - w / 2, 96, "ENTERING", 150, 132, 104, 1, 6, 255);
	if (name) {
		w = text_width(name, 3, 5);
		if (w > xdim - 60) { w = text_width(name, 2, 4);
			intro_text(cx - w / 2, 120, name, 236, 222, 190, 2, 4, 255); }
		else intro_text(cx - w / 2, 116, name, 236, 222, 190, 3, 5, 255);
	}
	if (episode) {
		w = text_width(episode, 1, 4);
		intro_text(cx - w / 2, 168, episode, 168, 148, 116, 1, 4, 255);
	}
	/* Vampire mark dropped here too (2026-08-27) -- same call as the title
	   screen (line ~1032), just missed when that one was fixed. */
	intro_credit(ydim - 26);
	intro_present();
}

/*****************************************************************************/
/* Menus, in the intro's language                                            */
/*                                                                           */
/* Duke's menu code computes its layout from the old font's metrics, through  */
/* the return values of gametext()/menutext(), at some 350 call sites -- so   */
/* swapping the face underneath shifts every centring in the game. This draws */
/* instead of substituting: the layer owns its layout in native 640x360, and  */
/* the existing probe*() input handling is untouched. probe_() skips its own  */
/* cursor when passed x=y=0, which is what lets the caller keep the input and */
/* hand the drawing over.                                                     */
/*                                                                           */
/* Colour is the other half. SHX/PHX are both 0 in menues.c, so the stock     */
/* menus carry no highlight colour at all -- the selection is conveyed only   */
/* by the spinning icon, which is why they read as flat.                      */
/*****************************************************************************/

/*
 * Compact mode for long lists. GAME OPTIONS has sixteen rows and two gaps; at
 * the normal size they fit inside 360 lines only by touching each other and
 * the credit line. The owner's direction was big heading, small list, and this
 * is where the small list earns it.
 */
static int mnu_compact;
void mnu_set_compact(int on) { mnu_compact = on ? 1 : 0; }

#define MNU_L	112		/* label column */
#define MNU_R	528		/* value column, right-aligned */


/* Rebuild the ground only when the wanted composition is not the one loaded:
   these are full-screen procedural composites, far too slow to do per frame. */
static void ground_want(int kind)
{
	if (!ground || ground_kind == kind) return;
	iart_target(ground, ground_w, ground_h);
	switch (kind) {
	case 2:
		/* the supplied art if it is there, the procedural yard if not.
		   Shared with the menu (mnu_ground() asks for this same kind,
		   2026-08-27) -- see mnu_ground() for why that's safe: it dims
		   its OWN copy in the frame after the blit, never this buffer. */
		if (!dlg_to_ground(2)) iart_title();
		break;
	default:
		/*
		 * Image 4 is the supplied loading plate. It already carries the
		 * hazard tape and the bar's recess, so iart_loading's own furniture
		 * must NOT be drawn over it -- that is what the two branches are
		 * for, not a preference. As of 2026-08-25 the plate also carries
		 * its OWN Duke Nukem 3D logo baked in, so the code-drawn one
		 * (ground_logo, dlg index 0) would double it -- only draw that
		 * when there is no plate to fall back on iart_loading's own bare
		 * ground, which still needs it.
		 */
		if (!dlg_to_ground(4)) {
			iart_loading();
			ground_logo(ground_w / 2, 84);
		}
		break;
	}
	ground_kind = kind;
}

/*
 * DIAGNOSTIC (2026-08-26, owner: the menu alternates with a black screen every
 * few seconds without any input). Reports, once every 16 presented menu
 * frames -- about 1.2 s at the menu's 12.8 fps, fine enough to resolve a 5 s
 * cycle -- the state that decides what the screen shows: whether the ground
 * buffer exists and which composition is in it, where the engine is drawing,
 * and whether the ground blit ran at all. DUKESTATS only.
 */
void mnu_ground(void)
{
	if (!intro_ready()) {
		extern int dukestats;
		static int nsilent;
		if (dukestats && !(nsilent++ & 15))
			buildprintf("mnu_ground: DECLINED -- duke16live %d ground %p\n",
				duke16live, (void *)ground);
		return;
	}
	ground_want(2);
	ground_blit();

	/*
	 * The menu used to carry its own flat plate (ground_want(3), a distinct
	 * asset). Owner, 2026-08-27: one picture fewer -- sit the menu directly
	 * on the title/entering art instead, under a dark scrim so its fire and
	 * neon don't fight the item list. Menu text draws AFTER this, straight
	 * onto the frame, so the scrim never touches it.
	 *
	 * Bounded, not full-screen (owner, 2026-08-28): a margin all round keeps
	 * the art's own edge visible instead of curtaining the whole picture,
	 * and frame_shade()'s own taper -- it softens both the left/right ends
	 * and the top/bottom row -- reads as a softly rounded corner on a box
	 * this size. The bounds are generous enough for every screen's content
	 * (MNU_L/MNU_R's own -40/+34 padding, same as mnu_scrim(); y30..y350
	 * comfortably spans the title down to the deepest list, e.g. the
	 * controller axes/dead-zone pages' page-of-N line).
	 */
	frame_shade(MNU_L - 40, MNU_R + 34, 30, 350, 110);
	{
		extern int dukestats;
		static int nframe;

		/*
		 * Count non-black pixels in the FRAME on a coarse grid. This is the
		 * one question the log can still answer: the owner reports the screen
		 * alternating between the menu and black, and the menu plate is itself
		 * nearly black -- so "black screen" could equally be the plate with no
		 * menu text on it. A pixel count separates the two without needing
		 * anyone to look at the screen. Sampled, not walked: 64x36 of the
		 * 640x360 costs nothing at this frame rate.
		 *
		 * It cannot prove the frame REACHED the display (see the memory note
		 * on instruments that read back through the writer's own pointer),
		 * and it does not have to -- it decides whether the drawing side or
		 * the display side is at fault, which is exactly what is unknown.
		 */
		if (dukestats && !(nframe++ & 15)) {
			const unsigned short *fb = (const unsigned short *)frameplace;
			int x, y, lit = 0, litg = 0;
			for (y = 0; y < ydim; y += 10)
				for (x = 0; x < xdim; x += 10) {
					if (fb[ylookup[y] + x]) lit++;
					if (ground[y * ground_w + x]) litg++;
				}
			buildprintf("mnu_ground: kind %d frame $%08lx lit %d/%d ground lit %d\n",
				ground_kind, (unsigned long)frameplace, lit, 64 * 36, litg);
		}
	}
}

/* A rule that fades at both ends -- the same device the intro uses. */
static void mnu_rule(int y)
{
	unsigned short *row;
	int x, x0 = MNU_L - 16, x1 = MNU_R + 16, n = x1 - x0;

	if (y < 0 || y >= tgt_h()) return;
	row = tgt_row(y);
	for (x = x0; x < x1; x++) {
		int m = ((x - x0) * 256) / n;
		int t = m < 128 ? m : 255 - m;
		int a = t > 72 ? 72 : t;
		if (x < 0 || x >= tgt_w()) continue;
		row[x] = mix565(row[x], 196, 148, 56, a * 2);
	}
}

void mnu_title(const char *t)
{
	int w;

	if (!intro_ready() || !t) return;
	w = text_width(t, 3, 8);
	intro_text((xdim - w) / 2, 44, t, 236, 214, 176, 3, 8, 255);
	mnu_rule(88);
}

/*
 * The caret triangle at (x, y): 7 rows tall, drawn 1:1 regardless of text
 * scale, its own widest row at j=3. The label it points at is intro_text()'s
 * 7-row glyph scaled by sc -- 7*sc rows tall, centred at (7*sc-1)/2. At sc=1
 * those centres already coincide (3 == 3); at sc=2 (every non-compact menu)
 * the caret's own centre sits 3 px above the text's, which read as "the
 * arrow is too high" (owner, 2026-08-28). Shift it down by that difference
 * so both centre on the same row.
 */
static void mnu_caret(int x, int y, int sc)
{
	unsigned short *fb = (unsigned short *)frameplace;
	int i, j, cshift = 7 * (sc - 1) / 2;

	for (j = 0; j < 7; j++)
		for (i = 0; i < 3 - (j > 3 ? j - 3 : 0) - (j < 3 ? 3 - j : 0) + 2; i++) {
			int fx = x + i, fy = y + j + cshift;
			if (fx < 0 || fx >= xdim || fy < 0 || fy >= ydim) continue;
			fb[ylookup[fy] + fx] = mix565(fb[ylookup[fy] + fx], 248, 186, 62, 235);
		}
}

/*
 * One row. The selection is carried by colour, a plate and a caret -- three
 * cues instead of the stock one, because on a 640-wide screen a single small
 * spinning icon is easy to lose.
 */
void mnu_item(int y, const char *label, const char *value, int selected, int dim)
{
	int lr = 214, lg = 200, lb = 172, vr = 198, vg = 156, vb = 78, w;

	if (!intro_ready()) return;
	if (dim) { lr = 108; lg = 100; lb = 88; vr = 104; vg = 88; vb = 56; }
	else if (selected) {
		frame_shade(MNU_L - 26, MNU_R + 20, y - (mnu_compact ? 3 : 5),
			y + (mnu_compact ? 10 : 16), 150);
		lr = 246; lg = 214; lb = 130; vr = 250; vg = 196; vb = 84;
	}
	if (selected) mnu_caret(MNU_L - 20, y, mnu_compact ? 1 : 2);
	{
		int sc = mnu_compact ? 1 : 2, tr = mnu_compact ? 3 : 4;
		if (label) intro_text(MNU_L, y, label, lr, lg, lb, sc, tr, 255);
		if (value) {
			w = text_width(value, sc, tr);
			intro_text(MNU_R - w, y, value, vr, vg, vb, sc, tr, 255);
		}
	}
}

/*
 * A main-menu row: centred on the screen rather than pinned to MNU_L/MNU_R.
 * The main menu (2026-08-28, owner: centre it) is the one screen with no
 * value column and nothing else sharing its rows, so nothing else needs
 * this -- mnu_item() stays the label+value, fixed-column widget every
 * settings screen still wants.
 */
void mnu_item_center(int y, const char *label, int selected, int dim)
{
	int lr = 214, lg = 200, lb = 172;
	int sc = mnu_compact ? 1 : 2, tr = mnu_compact ? 3 : 4;
	int w, x;

	if (!intro_ready() || !label) return;
	w = text_width(label, sc, tr);
	x = xdim / 2 - w / 2;

	if (dim) { lr = 108; lg = 100; lb = 88; }
	else if (selected) {
		frame_shade(x - 26, x + w + 20, y - (mnu_compact ? 3 : 5),
			y + (mnu_compact ? 10 : 16), 150);
		lr = 246; lg = 214; lb = 130;
	}
	if (selected) mnu_caret(x - 20, y, sc);
	intro_text(x, y, label, lr, lg, lb, sc, tr, 255);
}

/*
 * A scrim behind a whole menu block. The in-game menu sits over the frozen
 * room, which can be any brightness, so the block needs a floor of its own --
 * the per-row plate only covers the selected line.
 */
void mnu_scrim(int y0, int y1)
{
	if (!intro_ready()) return;
	frame_shade(MNU_L - 40, MNU_R + 34, y0, y1, 118);
}

/*
 * A message plate top-anchored at y0: up to MNU_CONFIRM_MAX lines, with its
 * own legibility plate -- for the Y/N and notice dialogs that used to just
 * draw gametext() over whatever was behind them (2026-08-28, owner: finish
 * converting the remaining classic-only menus). Split from mnu_confirm()
 * (which centres on the whole screen) because the load/save overwrite
 * screens have a thumbnail and metadata occupying most of the screen and
 * need this pinned into their original top band instead.
 */
#define MNU_CONFIRM_MAX 6
void mnu_confirm_at(int y0, const char *const *lines, int n)
{
	int i, w, maxw = 0;
	const int sc = 2, tr = 4, lh = 18;
	int cx;

	if (!intro_ready() || n <= 0) return;
	if (n > MNU_CONFIRM_MAX) n = MNU_CONFIRM_MAX;
	cx = xdim / 2;
	for (i = 0; i < n; i++) {
		w = text_width(lines[i], sc, tr);
		if (w > maxw) maxw = w;
	}
	frame_shade(cx - maxw / 2 - 24, cx + maxw / 2 + 24,
		y0 - 10, y0 + (n - 1) * lh + 18, 105);
	for (i = 0; i < n; i++) {
		w = text_width(lines[i], sc, tr);
		intro_text(cx - w / 2, y0 + i * lh, lines[i], 226, 210, 180, sc, tr, 255);
	}
}

/* The common case: nothing else on screen, so centre on it. */
void mnu_confirm(const char *const *lines, int n)
{
	const int lh = 18;
	if (n > MNU_CONFIRM_MAX) n = MNU_CONFIRM_MAX;
	mnu_confirm_at(ydim / 2 - (n * lh) / 2, lines, n);
}

/*
 * One line of small text, centred at cx -- for the supplementary metadata
 * lines (save-slot player/episode/level info) inside compound screens that
 * are otherwise still classic. text_width()/intro_text() are file-local, so
 * this is the seam menues.c calls through, same as every other mnu_*.
 */
void mnu_text_c(int cx, int y, const char *s, int r, int g, int b)
{
	char tmp[80];
	int w, n;

	if (!intro_ready() || !s) return;
	/*
	 * Callers pass the same buffers the classic gametext() calls used,
	 * which carry long trailing spaces to blank out a longer PREVIOUS
	 * string on a renderer that never clears its own background. This one
	 * redraws its background every frame and doesn't need that -- but the
	 * padding still counts toward text_width(), which pushed the visible
	 * text well left of cx instead of centring it. Trim it here, once, so
	 * every caller's centring is correct without editing the sprintf()s.
	 */
	n = (int)Bstrlen(s);
	while (n > 0 && s[n - 1] == ' ') n--;
	if (n >= (int)sizeof tmp) n = sizeof tmp - 1;
	Bmemcpy(tmp, s, n); tmp[n] = 0;
	w = text_width(tmp, 1, 3);
	intro_text(cx - w / 2, y, tmp, r, g, b, 1, 3, 255);
}

/*
 * The 10-slot save/load list, replacing dispnames()'s bordered classic
 * window in native mode (2026-08-28). Left-aligned at cx so it sits beside
 * the save-shot thumbnail rather than under it; the selected slot carries
 * the same caret+plate cue as every other list in this file.
 */
void mnu_slotlist(int cx, int y0, int rowh, int sel, char names[][22], int n)
{
	int i;

	if (!intro_ready()) return;
	for (i = 0; i < n; i++) {
		int y = y0 + i * rowh;
		int on = (i == sel);
		const char *nm = names[i][0] ? names[i] : "EMPTY";
		int r = 214, g = 200, b = 172;
		if (!names[i][0]) { r = 130; g = 118; b = 100; }
		if (on) {
			frame_shade(cx - 16, cx + 190, y - 3, y + 12, 150);
			mnu_caret(cx - 14, y, 1);
			r = 246; g = 214; b = 130;
		}
		intro_text(cx, y, nm, r, g, b, 1, 3, 255);
	}
}

/*
 * A slider in the value column. The stock one is a tile with a knob sprite;
 * this is the same hairline the loading bar uses, so a settings screen and the
 * loading screen speak with one voice.
 */
void mnu_slider(int y, const char *label, int value, int maxv, int selected, int dim)
{
	unsigned short *row;
	int x0 = MNU_R - 150, x1 = MNU_R, n = x1 - x0, fx, x, yy;
	int lr = 214, lg = 200, lb = 172;

	if (!intro_ready()) return;
	if (maxv < 1) maxv = 1;
	if (value < 0) value = 0;
	if (value > maxv) value = maxv;

	if (dim) { lr = 108; lg = 100; lb = 88; }
	else if (selected) {
		frame_shade(MNU_L - 26, MNU_R + 20, y - (mnu_compact ? 3 : 5),
			y + (mnu_compact ? 10 : 16), 150);
		lr = 246; lg = 214; lb = 130;
	}
	if (selected) {
		int i, j, sc = mnu_compact ? 1 : 2;
		int cshift = 7 * (sc - 1) / 2;	/* see mnu_item()'s caret comment */
		for (j = 0; j < 7; j++) {
			row = tgt_row(y + j + cshift);
			for (i = 0; i < 4; i++)
				if (MNU_L - 20 + i < tgt_w())
					row[MNU_L - 20 + i] = mix565(row[MNU_L - 20 + i],
						248, 186, 62, 235);
		}
	}
	if (label) intro_text(MNU_L, y, label, lr, lg, lb,
		mnu_compact ? 1 : 2, mnu_compact ? 3 : 4, 255);

	fx = x0 + (n * value) / maxv;
	/* track */
	row = tgt_row(y + (mnu_compact ? 4 : 6));
	for (x = x0; x < x1; x++) row[x] = mix565(row[x], 118, 96, 60, dim ? 45 : 90);
	/* fill, warming along its length, and a lit head */
	for (x = x0; x < fx; x++) {
		int t = ((x - x0) * 256) / n;
		int r = 128 + (t * 90 >> 8), g = 84 + (t * 68 >> 8), b = 22 + (t * 18 >> 8);
		if (dim) { r = r * 45 / 100; g = g * 45 / 100; b = b * 45 / 100; }
		for (yy = y + (mnu_compact ? 2 : 4); yy <= y + (mnu_compact ? 6 : 8); yy++) {
			unsigned short *rr = tgt_row(yy);
			rr[x] = rgb565(r, g, b);
		}
	}
	if (!dim && fx > x0 + 1)
		for (yy = y + (mnu_compact ? 1 : 3); yy <= y + (mnu_compact ? 7 : 9); yy++) {
			unsigned short *rr = tgt_row(yy);
			if (fx - 1 < tgt_w()) rr[fx - 1] = mix565(rr[fx - 1], 255, 226, 150, 230);
		}
}

/*
 * One centred dialog line, in the intro's face.
 *
 * This is where the leverage is for the dozens of small screens -- the
 * shareware notice, the Y/N prompts, the credits, the save-game messages.
 * They are all gametext() calls at x == 160, which is that function's centring
 * case, and none of them measures the result. So gametext() routes its CENTRED
 * calls here and every one of those screens inherits the new type without a
 * single call site changing, and without touching the layouts that DO measure
 * glyph widths (the keys list, the save list, the column tables).
 *
 * y arrives in the game's 320x200 space; the return is a width in that space,
 * so the two callers that use gametext's return value keep working.
 */
int intro_dialog(int y320, const char *t, int dim)
{
	int w, x, y;

	if (!intro_ready() || !t) return 0;
	w = text_width(t, 2, 3);
	x = (xdim - w) / 2;
	y = y320 * ydim / 200;

	/* a dropped shadow rather than a plate: a plate per line would stripe
	   the screen, and these lines can arrive in groups of a dozen */
	intro_text(x + 1, y + 1, t, 0, 0, 0, 2, 3, 190);
	if (dim) intro_text(x, y, t, 132, 122, 104, 2, 3, 255);
	else     intro_text(x, y, t, 226, 214, 190, 2, 3, 255);
	return (w * 200) / ydim;
}

/*
 * A row of a scrolling two- or three-column list, in the intro's face.
 *
 * The binding screens -- keys, mouse buttons, controller buttons and axes --
 * are all the same shape: a scrolling window of rows, each an action and the
 * key or keys bound to it, drawn with minitextshade at hand-placed columns.
 * One widget covers all of them, so their existing scroll arithmetic can stay
 * exactly as it is and only the two or three text calls per row change.
 *
 * Columns are fixed here rather than passed in: the point of the exercise is
 * that these screens stop each inventing their own geometry.
 */
void mnu_row2(int y, const char *left, const char *mid, const char *right,
	int selected, int dim)
{
	int lr = 208, lg = 196, lb = 172, vr = 190, vg = 152, vb = 82;

	if (!intro_ready()) return;
	if (dim) { lr = 104; lg = 98; lb = 88; vr = 100; vg = 86; vb = 56; }
	else if (selected) {
		frame_shade(MNU_L - 24, MNU_R + 18, y - 3, y + 13, 150);
		lr = 246; lg = 216; lb = 140; vr = 250; vg = 200; vb = 92;
	}
	if (selected) {
		unsigned short *row;
		int i, j;
		for (j = 0; j < 7; j++) {
			row = tgt_row(y + j);
			for (i = 0; i < 3; i++)
				if (MNU_L - 18 + i < tgt_w())
					row[MNU_L - 18 + i] = mix565(row[MNU_L - 18 + i],
						248, 186, 62, 230);
		}
	}
	if (left) intro_text(MNU_L, y, left, lr, lg, lb, 1, 3, 255);
	if (mid) intro_text(MNU_L + 200, y, mid, vr, vg, vb, 1, 3, 255);
	if (right) intro_text(MNU_L + 306, y, right, vr, vg, vb, 1, 3, 255);
}

/* Row pitch the binding lists should use, so they all scroll alike. */
int mnu_row_pitch(void) { return 14; }
