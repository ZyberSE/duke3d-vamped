/*
 * introart.c -- the intro's BACKGROUND COMPOSITIONS, and nothing else.
 *
 * Split out of introui.c for one reason: art has to be iterated, and iterating
 * it on the Amiga costs a 90-second load per look, which is a hopeless loop for
 * something this subjective. With no engine dependencies the same file compiles
 * into tools/introart_host.c, which renders the compositions on the host in a
 * second -- so a background can be judged, and rejected, before it is ever
 * deployed.
 *
 * Integer only, self-contained, writing into a caller-supplied RGB565 buffer.
 * It owns its own sine table and its own atan2 rather than borrowing Build's:
 * two small routines are a cheaper dependency than the engine.
 */

#include "introart.h"

static unsigned short *G;
static int GW, GH;

#define R5(c) (((c) >> 11) & 31)
#define G6(c) (((c) >> 5) & 63)
#define B5(c) ((c) & 31)

static unsigned short pack565(int r, int g, int b)
{
	if (r < 0) r = 0;
	if (r > 255) r = 255;
	if (g < 0) g = 0;
	if (g > 255) g = 255;
	if (b < 0) b = 0;
	if (b > 255) b = 255;
	return (unsigned short)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}

static void gr_put(int x, int y, int r, int g, int b)
{
	if (x < 0 || x >= GW || y < 0 || y >= GH) return;
	G[y * GW + x] = pack565(r, g, b);
}

static void gr_get(int x, int y, int *r, int *g, int *b)
{
	unsigned short c;
	if (x < 0 || x >= GW || y < 0 || y >= GH) { *r = *g = *b = 0; return; }
	c = G[y * GW + x];
	*r = (R5(c) << 3) | (R5(c) >> 2);
	*g = (G6(c) << 2) | (G6(c) >> 4);
	*b = (B5(c) << 3) | (B5(c) >> 2);
}

/* sin over 2048 units scaled by 16384 -- Build's convention, our own table. */
static short isin[2048];
static char isin_done;

static void isin_build(void)
{
	int i;

	for (i = 0; i < 2048; i++) {
		long x = (long)i * 180 / 1024, sgn = 1, num, den;
		if (x > 180) { x -= 180; sgn = -1; }
		num = 4 * x * (180 - x);
		den = 40500 - x * (180 - x);
		isin[i] = (short)(sgn * (den ? (16384 * num) / den : 0));
	}
	isin_done = 1;
}

static int isqrt32(unsigned int v)
{
	unsigned int rem = 0, root = 0, i;

	for (i = 0; i < 16; i++) {
		root <<= 1;
		rem = (rem << 2) | (v >> 30);
		v <<= 2;
		if (root < rem) rem -= ++root;
	}
	return (int)(root >> 1);
}

/* 0..2047 over the circle, Build's getangle convention. */
static int iangle(int x, int y)
{
	int ax = x < 0 ? -x : x, ay = y < 0 ? -y : y, oct;

	if (!ax && !ay) return 0;
	oct = (ax >= ay) ? (128 * ay) / ax : 256 - (128 * ax) / ay;
	if (x >= 0 && y >= 0) return oct;
	if (x < 0 && y >= 0) return 1024 - oct;
	if (x < 0) return 1024 + oct;
	return 2048 - oct;
}

/* Deterministic noise: a screen that reshuffles its own scratches every launch
   looks broken rather than organic. */
static unsigned long lcg_s = 2463534242UL;
static void lcg_seed(unsigned long v) { lcg_s = v ? v : 1; }
static unsigned int lcg(void)
{
	lcg_s ^= lcg_s << 13;
	lcg_s ^= lcg_s >> 17;
	lcg_s ^= lcg_s << 5;
	return (unsigned int)(lcg_s & 0x7fffffffUL);
}

/*
 * Dark tread plate: the industrial floor, not brushed steel.
 *
 * The first version was a vertical grain, and the owner's word for it was
 * "ränderna" -- it read as corduroy, because a per-column offset repeated down
 * 360 rows is a stripe whatever you call it. A diamond tread breaks the eye
 * in two directions at once, and it is the surface Duke actually walks on.
 * Plate seams with rivets give the frame some architecture, and the rust is
 * heavier than before.
 */
static void iart_p_steel(void)
{
	int x, y;

	lcg_seed(20260823UL);

	for (y = 0; y < GH; y++) {
		/* lit from above, but only gently -- this is a dark room */
		int dl = y - GH * 22 / 100;
		int lit;

		if (dl < 0) dl = -dl;
		lit = 20 - (dl * 20) / (GH * 85 / 100);
		if (lit < 0) lit = 0;

		for (x = 0; x < GW; x++) {
			/*
			 * The tread. Two diagonal families 90 degrees apart, on a 14 px
			 * pitch, each raised for a few pixels of its period: the lit face
			 * of the bump, then a dark face under it.
			 */
			int d1 = (x + y) % 14, d2 = (x - y + 4096) % 14;
			int bump = 0;

			if (d1 < 5) bump = (d1 < 2) ? 16 : -12;
			if (d2 < 5) { int t = (d2 < 2) ? 16 : -12; if (t > bump) bump = t; }

			{
				int n = ((x * 7 + y * 13) % 7) - 3;
				int r = 24 + lit + bump + n;
				int g = 19 + lit * 78 / 100 + bump + n;
				int b = 16 + lit * 55 / 100 + bump + n;
				gr_put(x, y, r, g, b);
			}
		}
	}

	/* plate seams, with rivets: architecture, and it breaks the tread up */
	for (x = 168; x < GW; x += 168) {
		int i;
		for (y = 0; y < GH; y++) {
			int r, g, b;
			gr_get(x, y, &r, &g, &b);
			gr_put(x, y, r / 3, g / 3, b / 3);
			gr_get(x + 1, y, &r, &g, &b);
			gr_put(x + 1, y, r + 14, g + 12, b + 9);
		}
		for (i = 12; i < GH; i += 34) {
			int rx, ry, r, g, b;
			for (ry = -2; ry <= 2; ry++)
				for (rx = -2; rx <= 2; rx++) {
					if (rx * rx + ry * ry > 4) continue;
					gr_get(x - 4 + rx, i + ry, &r, &g, &b);
					gr_put(x - 4 + rx, i + ry,
						r + (ry < 0 ? 26 : -10), g + (ry < 0 ? 22 : -8),
						b + (ry < 0 ? 16 : -6));
				}
		}
	}
}

/*
 * The radiation mark, big, rotated, bleeding off the top-right corner and
 * barely there. Duke3D's own icon used as a graphic device rather than as an
 * illustration -- the most recognisable shape the game owns.
 */
static void iart_p_trefoil(int cx, int cy, int rad)
{
	int x, y;

	for (y = cy - rad; y <= cy + rad; y++) {
		if (y < 0 || y >= GH) continue;
		for (x = cx - rad; x <= cx + rad; x++) {
			int dx = x - cx, dy = y - cy, r, on = 0, R, g, b;

			if (x < 0 || x >= GW) continue;
			r = isqrt32((unsigned)(dx * dx + dy * dy));
			if (r > rad) continue;
			if (r < rad * 13 / 100) on = 1;
			else if (r > rad * 30 / 100) {
				/* three 60-degree blades, 120 degrees apart: getangle is
				   Build's own integer atan2, 0..2047 over the circle */
				int a = (iangle(dx, dy) + 1160) % 683;
				if (a < 341) on = 1;
			}
			if (!on) continue;
			gr_get(x, y, &R, &g, &b);
			gr_put(x, y, R + 22, g + 13, b + 3);
		}
	}
}

static void iart_p_grunge(void)
{
	int i;

	lcg_seed(777777UL);
	for (i = 0; i < 26; i++) {			/* rust blooms */
		int cx = (int)(lcg() % (unsigned)GW);
		int cy = (int)(lcg() % (unsigned)GH);
		int rr = 18 + (int)(lcg() % 43);
		int amp = 20 + (int)(lcg() % 36);
		int x, y;

		for (y = cy - rr; y <= cy + rr; y++)
			for (x = cx - rr; x <= cx + rr; x++) {
				int dx = x - cx, dy = y - cy;
				int d = isqrt32((unsigned)(dx * dx + dy * dy));
				int k, r, g, b;
				if (d > rr) continue;
				k = ((rr - d) * (rr - d) * amp) / (rr * rr);
				gr_get(x, y, &r, &g, &b);
				gr_put(x, y, r + k * 52 / 100, g + k * 20 / 100, b + k * 6 / 100);
			}
	}
	for (i = 0; i < 34; i++) {			/* scratches */
		int x0 = (int)(lcg() % (unsigned)GW);
		int y0 = (int)(lcg() % (unsigned)GH);
		int L = 10 + (int)(lcg() % 71), br = 10 + (int)(lcg() % 17);
		int sl = (int)(lcg() % 21) - 10, t;

		for (t = 0; t < L; t++) {
			int x = x0 + t, y = y0 + (t * sl) / 30, r, g, b;
			gr_get(x, y, &r, &g, &b);
			gr_put(x, y, r + br, g + br - 3, b + br - 6);
		}
	}
	for (i = 0; i < 7; i++) {			/* pits */
		int cx = (int)(lcg() % (unsigned)GW);
		int cy = (int)(lcg() % (unsigned)GH);
		int rr = 2 + (int)(lcg() % 3), x, y;

		for (y = cy - rr; y <= cy + rr; y++)
			for (x = cx - rr; x <= cx + rr; x++) {
				int dx = x - cx, dy = y - cy, r, g, b;
				if (isqrt32((unsigned)(dx * dx + dy * dy)) > rr) continue;
				gr_get(x, y, &r, &g, &b);
				gr_put(x, y, r / 3, g / 3, b / 3);
			}
	}
}

static void iart_p_vignette(void)
{
	int x, y;

	for (y = 0; y < GH; y++)
		for (x = 0; x < GW; x++) {
			int vx = (x - GW / 2) * 256 / (GW * 62 / 100);
			int vy = (y - GH / 2) * 256 / (GH * 72 / 100);
			int d = isqrt32((unsigned)(vx * vx + vy * vy));
			int k = 333 - d;			/* 1.30 in 8.8 */
			int r, g, b;
			if (k > 256) k = 256;
			if (k < 64) k = 64;			/* never crush to black */
			gr_get(x, y, &r, &g, &b);
			gr_put(x, y, (r * k) >> 8, (g * k) >> 8, (b * k) >> 8);
		}
}

/*
 * Hazard tape, worn. A clean repeat looks printed; this one is chipped at the
 * edges and dirtied unevenly, which is how tape on a floor in an industrial
 * building actually looks after anything has happened to it.
 */
static void GHazard(int x0, int x1, int y, int th)
{
	int x, t;

	lcg_seed(4242424UL);
	for (x = x0; x < x1; x++) {
		int chip = (int)(lcg() % 100) < 7;	/* a missing bite of tape */
		int dirt = (int)(lcg() % 5);

		for (t = 0; t < th; t++) {
			int r, g, b, on = (((x + t * 2) / 7) % 2) != 0;
			if (chip) continue;
			gr_get(x, y + t, &r, &g, &b);
			if (on) {
				int k = 168 - dirt * 14;
				gr_put(x, y + t, k, k * 70 / 100, 22);
			} else
				gr_put(x, y + t, r / 2, g / 2, b / 2);
		}
	}
	/* a grimy shadow under the tape, so it sits ON something */
	for (x = x0; x < x1; x++) {
		int r, g, b;
		gr_get(x, y + th, &r, &g, &b);
		gr_put(x, y + th, r / 2, g / 2, b / 2);
	}
}

/* A recessed plate for the bar to sit in, with a lit top edge. */
static void iart_p_plate(int x0, int x1, int y0, int y1)
{
	int x, y, r, g, b;

	for (y = y0; y < y1; y++)
		for (x = x0; x < x1; x++) {
			gr_get(x, y, &r, &g, &b);
			gr_put(x, y, r * 45 / 100, g * 45 / 100, b * 45 / 100);
		}
	for (x = x0; x < x1; x++) {
		gr_get(x, y0 - 1, &r, &g, &b);
		gr_put(x, y0 - 1, r + 26, g + 20, b + 12);
	}
}

/* Deep teal shadow with a cold vertical falloff: the canvas the blast lights. */
static void iart_p_teal(void)
{
	int x, y;

	for (y = 0; y < GH; y++) {
		int up = 255 - (y * 255) / GH;
		int r = 4 + (up * 4 >> 8), g = 14 + (up * 18 >> 8), b = 22 + (up * 34 >> 8);

		for (x = 0; x < GW; x++) {
			int n = ((x * 5 + y * 11) % 5) - 2;
			gr_put(x, y, r + n, g + n, b + n);
		}
	}
}

/*
 * The blast: a blown core with volumetric falloff. NOT a ray burst -- the
 * first attempt threw 46 symmetric spokes and read as a cartoon sun, and it
 * washed the whole frame warm, which destroyed the very teal-against-orange
 * contrast the reference is built on. So the heat is confined: white at the
 * core, hot to a tight radius, and gone well before the edges of the frame.
 */
static void iart_p_blast(int cx, int cy, int rad)
{
	int x, y, i;

	for (y = cy - rad; y <= cy + rad; y++) {
		if (y < 0 || y >= GH) continue;
		for (x = cx - rad; x <= cx + rad; x++) {
			int dx = x - cx, dy = (y - cy) * 6 / 5;
			int d, k, r, g, b;

			if (x < 0 || x >= GW) continue;
			d = isqrt32((unsigned)(dx * dx + dy * dy));
			if (d > rad) continue;
			k = ((rad - d) * 255) / rad;
			k = (k * k) >> 8;
			k = (k * k) >> 8;
			k = (k * k) >> 8;			/* very tight: the core, not the sky */
			if (k < 2) continue;
			/*
			 * Ordered dither on the additive term. Without it a squared
			 * falloff quantised into 5 bits of red draws visible concentric
			 * RINGS around the core -- which is exactly what the first look
			 * showed. A 4x4 threshold spread costs nothing and breaks them.
			 */
			{
				static const unsigned char dth[16] = {
					0, 8, 2,10, 12, 4,14, 6, 3,11, 1, 9, 15, 7,13, 5
				};
				int t = dth[((y & 3) << 2) | (x & 3)];
				gr_get(x, y, &r, &g, &b);
				gr_put(x, y, r + ((k * 255 + t * 16) >> 8),
					g + ((k * 196 + t * 16) >> 8),
					b + ((k * 120 + t * 16) >> 8));
			}
		}
	}
	/*
	 * A handful of asymmetric shafts, short and uneven -- light cutting
	 * through smoke, which is what the reference actually shows. Six, not
	 * forty-six, and none of them reaching the frame edge.
	 */
	lcg_seed(31337UL);
	for (i = 0; i < 7; i++) {
		int ang = (int)(lcg() % 2048);
		int len = rad / 3 + (int)(lcg() % (unsigned)(rad / 2));
		int wide = 2 + (int)(lcg() % 4), t, o;

		for (t = rad / 8; t < len; t++)
			for (o = -wide; o <= wide; o++) {
				int px = cx + (int)(((long)isin[(ang + 512) & 2047] * t) >> 14) + o;
				int py = cy + (int)(((long)isin[ang & 2047] * t * 4 / 5) >> 14);
				int k = ((len - t) * 150) / len, r, g, b;
				if (px < 0 || px >= GW || py < 0 || py >= GH) continue;
				k = (k * k) >> 8;
				k = k * (wide + 1 - (o < 0 ? -o : o)) / (wide + 1);
				gr_get(px, py, &r, &g, &b);
				gr_put(px, py, r + (k * 220 >> 8), g + (k * 130 >> 8),
					b + (k * 50 >> 8));
			}
	}
}

/*
 * A burned horizon, not a city at night.
 *
 * The first version was tidy blocks with lit windows in three temperatures.
 * The owner's verdict: "för barnslig och snäll, vi behöver mer hardcore duke
 * feeling". Duke's LA is on fire, so this draws that -- black broken
 * silhouettes with jagged tops, fire behind them rather than office light,
 * smoke, and embers in the rubble. Deterministic, like the grunge.
 */
static void iart_p_skyline(int horizon)
{
	int x = 0;

	lcg_seed(19960129UL);			/* the game's release date, why not */

	/* the fire behind everything: hot and low, falling off upward fast */
	{
		int y, xx;
		for (y = horizon - 150; y < GH; y++) {
			int d, k;
			if (y < 0) continue;
			d = y - (horizon - 150);
			k = (d * 255) / 150;
			if (k > 255) k = 255;
			k = (k * k) >> 8;		/* squared: the glow hugs the ground */
			for (xx = 0; xx < GW; xx++) {
				int r, g, b;
				/* a slow horizontal swell so the fire is not a flat wash */
				int sw = 128 + (int)(isin[(xx * 9) & 2047] >> 9);
				int kk = (k * sw) >> 7;
				if (kk > 255) kk = 255;
				gr_get(xx, y, &r, &g, &b);
				gr_put(xx, y, r + (kk * 96 >> 8), g + (kk * 26 >> 8),
					b + (kk * 8 >> 8));
			}
		}
	}

	/* smoke: dark plumes leaning with the wind, over the fire */
	{
		int i;
		for (i = 0; i < 7; i++) {
			int px = (int)(lcg() % (unsigned)GW);
			int w = 20 + (int)(lcg() % 46), top = horizon - 120 - (int)(lcg() % 90);
			int y;
			for (y = top; y < horizon; y++) {
				int lean = ((horizon - y) * 5) / 8;
				int xx, x0 = px - w / 2 + lean, x1 = x0 + w;
				int fade = ((y - top) * 200) / (horizon - top);
				for (xx = x0; xx < x1; xx++) {
					int r, g, b, e = fade;
					int m = xx - x0;
					if (m < w / 4) e = (e * m * 4) / w;
					else if (m > w - w / 4 - 1) e = (e * (x1 - 1 - xx) * 4) / w;
					gr_get(xx, y, &r, &g, &b);
					gr_put(xx, y, r - (r * e >> 9), g - (g * e >> 9),
						b - (b * e >> 9));
				}
			}
		}
	}

	while (x < GW) {
		int bw = 40 + (int)(lcg() % 92);
		int bh = 34 + (int)(lcg() % 128);
		int top, xx, yy, notch;

		if (x + bw > GW) bw = GW - x;
		/*
		 * Jagged: the top is broken in two or three places rather than flat.
		 * A ruler-straight roofline is what made the first version read as a
		 * skyline postcard.
		 */
		for (notch = 0; notch < bw; ) {
			int seg = 4 + (int)(lcg() % 14);
			int drop = (int)(lcg() % 22);
			if (notch + seg > bw) seg = bw - notch;
			top = horizon - bh + drop;
			for (xx = x + notch; xx < x + notch + seg; xx++)
				for (yy = top; yy < GH; yy++) {
					int r, g, b;
					int edge = (yy == top);
					gr_get(xx, yy, &r, &g, &b);
					if (edge) gr_put(xx, yy, 128, 82, 34);
					else gr_put(xx, yy, r / 7 + 3, g / 7 + 3, b / 7 + 4);
				}
			notch += seg;
		}
		/*
		 * Sparse light, and most of it is FIRE rather than a lit office: a
		 * few windows glowing hot, the odd one blown out white.
		 */
		for (yy = horizon - bh + 8; yy < GH - 4; yy += 9)
			for (xx = x + 4; xx < x + bw - 4; xx += 8) {
				unsigned int roll = lcg() % 100;
				int wr, wg, wb, i, j;
				if (roll > 7) continue;
				if (roll < 2)      { wr = 236; wg = 214; wb = 168; }	/* blown */
				else if (roll < 8) { wr = 206; wg = 74;  wb = 18; }	/* fire */
				else               { wr = 96;  wg = 34;  wb = 12; }	/* embers */
				for (j = 0; j < 3; j++)
					for (i = 0; i < 3; i++)
						gr_put(xx + i, yy + j, wr, wg, wb);
			}
		x += bw + 1 + (int)(lcg() % 4);
	}

	/* embers in the rubble along the very bottom */
	{
		int i;
		for (i = 0; i < 90; i++) {
			int ex = (int)(lcg() % (unsigned)GW);
			int ey = GH - 1 - (int)(lcg() % 26);
			int hot = (int)(lcg() % 3);
			gr_put(ex, ey, hot ? 208 : 128, hot ? 78 : 40, hot ? 20 : 12);
		}
	}
}

/*
 * Industry flanking the frame: a tower of stacked panels and pipes in
 * silhouette, rim-lit on the side facing the blast. The reference leans on
 * these to frame the figure, and they do the same job for a logo.
 */
static void iart_p_tower(int x0, int w, int lightfrom)
{
	int x, y, seg;

	lcg_seed(0xBEEF0000UL + (unsigned)x0);
	for (y = 0; y < GH; y++)
		for (x = x0; x < x0 + w; x++) {
			int r, g, b, rim;
			if (x < 0 || x >= GW) continue;
			rim = (lightfrom > 0) ? (x - x0 > w - 3) : (x - x0 < 2);
			gr_get(x, y, &r, &g, &b);
			if (rim) gr_put(x, y, 96, 74, 40);	/* hot rim off the blast */
			else gr_put(x, y, r / 9 + 1, g / 9 + 2, b / 9 + 3);
		}
	/* panel seams and the odd lit port */
	for (seg = 0; seg < GH; seg += 18 + (int)(lcg() % 14)) {
		int x2;
		for (x2 = x0; x2 < x0 + w; x2++) {
			int r, g, b;
			if (x2 < 0 || x2 >= GW) continue;
			gr_get(x2, seg, &r, &g, &b);
			gr_put(x2, seg, r + 16, g + 14, b + 10);
		}
		if ((lcg() % 100) < 34) {
			int px = x0 + 3 + (int)(lcg() % (unsigned)(w > 8 ? w - 7 : 1));
			int i, j;
			for (j = 0; j < 3; j++)
				for (i = 0; i < 3; i++)
					gr_put(px + i, seg + 5 + j, 208, 96, 24);
		}
	}
}

/* Rubble along the bottom, with a few ember eyes in it. */
static void iart_p_rubble(int top)
{
	int x = 0, i;

	lcg_seed(0xC0FFEEUL);
	while (x < GW) {
		int w = 10 + (int)(lcg() % 34), h = 6 + (int)(lcg() % 26);
		int xx, yy, t = top + (int)(lcg() % 14);

		for (yy = t; yy < GH; yy++)
			for (xx = x; xx < x + w && xx < GW; xx++) {
				int r, g, b, edge = (yy == t);
				gr_get(xx, yy, &r, &g, &b);
				if (edge) gr_put(xx, yy, 62, 50, 30);
				else gr_put(xx, yy, r / 5 + 3, g / 5 + 5, b / 5 + 6);
			}
		x += w + 1;
	}
	for (i = 0; i < 26; i++) {
		int ex = (int)(lcg() % (unsigned)GW);
		int ey = top + 6 + (int)(lcg() % 30);
		gr_put(ex, ey, 214, 52, 18);
		gr_put(ex + 1, ey, 160, 34, 12);
	}
}

/* A recessed plate for the bar to sit in, with a lit top edge. */

void iart_loading(void)
{
	int cx = GW / 2;
	int x0 = cx - 208, x1 = cx + 208;

	if (!G) return;
	iart_p_steel();
	/* Fully on screen and small enough to READ as the trefoil. At 215 it
	   bled off two edges at once and only a slice of it was visible, which
	   is not a mark, it is a texture. */
	iart_p_trefoil(GW - 96, 96, 66);
	iart_p_grunge();
	iart_p_vignette();
	GHazard(x0 - 4, x1 + 4, 222, 4);
	iart_p_plate(x0 - 4, x1 + 4, 246, 260);
}


/*
 * Near-black space with stars, and one distant planet.
 *
 * The sky in the reference is NOT teal -- that was my mistake for two
 * iterations. It is close to black with stars in it, and the cool colour lives
 * in the STRUCTURES, lit by a cold source, against a hot explosion. Getting
 * that the wrong way round is what made the earlier attempts read as a sunset
 * over a city rather than a blast in a machine yard.
 */
static void iart_p_space(void)
{
	int x, y, i;

	for (y = 0; y < GH; y++) {
		int up = 255 - (y * 255) / GH;
		int r = 3 + (up * 3 >> 8), g = 4 + (up * 5 >> 8), b = 7 + (up * 11 >> 8);

		for (x = 0; x < GW; x++) {
			int n = ((x * 5 + y * 11) % 3) - 1;
			gr_put(x, y, r + n, g + n, b + n);
		}
	}
	lcg_seed(0x5747A5UL);
	for (i = 0; i < 190; i++) {
		int sx = (int)(lcg() % (unsigned)GW), sy = (int)(lcg() % (unsigned)(GH * 60 / 100));
		int k = 60 + (int)(lcg() % 190);
		gr_put(sx, sy, k, k, k * 110 / 100);
		if (k > 210) {			/* the bright ones get a cross */
			gr_put(sx - 1, sy, k / 3, k / 3, k / 3);
			gr_put(sx + 1, sy, k / 3, k / 3, k / 3);
			gr_put(sx, sy - 1, k / 3, k / 3, k / 3);
			gr_put(sx, sy + 1, k / 3, k / 3, k / 3);
		}
	}
	/* a small planet, high and off to one side */
	{
		int cx = GW * 22 / 100, cy = GH * 12 / 100, rad = 9;
		for (y = cy - rad; y <= cy + rad; y++)
			for (x = cx - rad; x <= cx + rad; x++) {
				int dx = x - cx, dy = y - cy;
				int d = isqrt32((unsigned)(dx * dx + dy * dy));
				int lit;
				if (d > rad) continue;
				lit = 190 - (d * 90) / rad + (dx * 40) / rad;
				gr_put(x, y, lit, lit * 52 / 100, lit * 28 / 100);
			}
	}
}

/*
 * The fireball. Big -- it owns the middle of the frame the way it owns the
 * reference -- with rust-red cloud structure boiling around a white core.
 */
static void iart_p_fire(int cx, int cy, int rad)
{
	int x, y;
	static const unsigned char dth[16] = {
		0, 8, 2,10, 12, 4,14, 6, 3,11, 1, 9, 15, 7,13, 5
	};

	for (y = cy - rad; y <= cy + rad; y++) {
		if (y < 0 || y >= GH) continue;
		for (x = cx - rad; x <= cx + rad; x++) {
			int dx = x - cx, dy = (y - cy) * 5 / 4;
			int d, t, k, r, g, b, cl;

			if (x < 0 || x >= GW) continue;
			d = isqrt32((unsigned)(dx * dx + dy * dy));
			if (d > rad) continue;

			/*
			 * Two terms: a tight core that blows to white, and a wide cloud
			 * that carries the rust-red out to the edge. The cloud is
			 * modulated by a cheap noise so it boils instead of being a
			 * smooth ramp -- a smooth ramp is what reads as a sunset.
			 */
			t = ((rad - d) * 255) / rad;
			k = (t * t) >> 8;
			k = (k * k) >> 8;			/* core */

			cl = (t * t) >> 9;			/* cloud, much wider */
			{
				int n = ((x * 13 + y * 7) & 31) + ((x * 3 - y * 11) & 15);
				cl = cl * (150 + n * 3) >> 8;
				if (cl > 255) cl = 255;
			}
			{
				int q = dth[((y & 3) << 2) | (x & 3)] * 12;
				gr_get(x, y, &r, &g, &b);
				r += ((k * 255 + cl * 150 + q) >> 8);
				g += ((k * 226 + cl * 52 + q) >> 8);
				b += ((k * 190 + cl * 16 + q) >> 8);
				gr_put(x, y, r, g, b);
			}
		}
	}
}

/*
 * An industrial tower: stacked cylinders and pipe bands, lit COLD. This is
 * where the teal belongs -- against the fire, not in the sky.
 */
static void iart_p_pipes(int x0, int w, int inward)
{
	int x, y, band;

	lcg_seed(0x9BEE0000UL + (unsigned)x0);
	for (y = 0; y < GH; y++)
		for (x = x0; x < x0 + w; x++) {
			int u, sh, r, g, b;
			if (x < 0 || x >= GW) continue;
			/* three cylinders across the tower, each shaded round */
			u = ((x - x0) * 3) % (w / 1) ;
			u = (x - x0) % (w / 3 ? w / 3 : 1);
			sh = (u * 255) / (w / 3 ? w / 3 : 1);		/* 0..255 across one */
			sh = 255 - (sh > 128 ? (sh - 128) * 2 : (128 - sh) * 2);
			r = 10 + sh * 26 / 255;
			g = 26 + sh * 78 / 255;
			b = 34 + sh * 96 / 255;
			gr_put(x, y, r, g, b);
		}
	/* pipe bands across, and the odd lit port */
	for (band = 6; band < GH; band += 14 + (int)(lcg() % 20)) {
		int th = 2 + (int)(lcg() % 3), t;
		for (t = 0; t < th; t++)
			for (x = x0; x < x0 + w; x++) {
				int r, g, b;
				if (x < 0 || x >= GW) continue;
				gr_get(x, band + t, &r, &g, &b);
				gr_put(x, band + t, r + 18, g + 34, b + 40);
			}
		if ((lcg() % 100) < 40) {
			int px = x0 + 4 + (int)(lcg() % (unsigned)(w > 10 ? w - 9 : 1));
			int i, j;
			for (j = 0; j < 4; j++)
				for (i = 0; i < 4; i++)
					gr_put(px + i, band + 5 + j, 226, 128, 34);
		}
	}
	/* the edge facing the fire takes a hot rim; the outer edge stays cold */
	for (y = 0; y < GH; y++) {
		int ex = inward > 0 ? x0 + w - 1 : x0;
		int r, g, b;
		gr_get(ex, y, &r, &g, &b);
		gr_put(ex, y, r + 90, g + 46, b + 10);
		gr_get(ex - inward, y, &r, &g, &b);
		gr_put(ex - inward, y, r + 40, g + 20, b + 6);
	}
}

/*
 * The title: a fireball in a machine yard.
 *
 * Third attempt. The first was a tidy lit skyline (too gentle), the second a
 * small blast on a horizon over a broken city (a sunset). Looking at the
 * reference properly: the explosion OWNS the middle of the frame, the sky
 * behind it is near-black with stars, there is no city at all, and the cool
 * colour lives in the industrial towers that frame the shot. So that is what
 * this draws.
 */
void iart_title(void)
{
	if (!G) return;
	iart_p_space();
	iart_p_fire(GW / 2, GH * 44 / 100, GW * 46 / 100);
	iart_p_pipes(0, 84, +1);
	iart_p_pipes(GW - 84, 84, -1);
	iart_p_rubble(GH - 52);
	iart_p_vignette();
}

void iart_target(unsigned short *buf, int w, int h)
{
	G = buf; GW = w; GH = h;
	if (!isin_done) isin_build();
}

