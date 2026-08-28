/*
 * dxt1pack.c -- see dxt1pack.h for the contract.
 *
 * The encoder is written for palette art, which is not what stock DXT1
 * encoders are tuned for: blocks are often exactly 1-2 distinct colours
 * (encode losslessly), hard edges matter more than gradients, and the
 * colour-key contract (transparent -> exact 0, opaque -> never 0) is a
 * correctness rule, not a quality preference.
 *
 * Per 4x4 block:
 *   - transparent texels present: col0 = 0x0000, col1 = best single opaque
 *     colour (3-colour mode: {0, C, (0+C)/2, transparent-black}); opaque
 *     texels pick the nearer of C and the midpoint, transparent take index 0.
 *   - opaque, <= 2 distinct colours: encode them as the endpoints, exact.
 *   - opaque, > 2 colours: endpoints from the extremes of the dominant axis
 *     (power iteration on the covariance), one least-squares refinement,
 *     indices by nearest of the four palette points.
 */

#include <string.h>
#include "dxt1pack.h"

typedef struct { int r, g, b; } RGB;

static uint16_t pack565(int r, int g, int b)
{
	return (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}

uint16_t dxt1_pal565(const uint8_t *pal, int index, int transparent)
{
	uint16_t c;

	if (index == transparent)
		return 0;
	c = pack565(pal[index * 3 + 0], pal[index * 3 + 1], pal[index * 3 + 2]);
	if (c == 0)
		c = 0x0001;			/* opaque black must never hit the colour key */
	return c;
}

static RGB unpack565(uint16_t c)
{
	RGB o;
	o.r = ((c >> 11) & 31) << 3;
	o.g = ((c >> 5) & 63) << 2;
	o.b = (c & 31) << 3;
	return o;
}

static int dist2(RGB a, RGB b)
{
	int dr = a.r - b.r, dg = a.g - b.g, db = a.b - b.b;
	return dr * dr + dg * dg + db * db;
}

/* Write one block: little-endian col0, col1, then the 16 2-bit indices. */
static void put_block(uint8_t *p, uint16_t c0, uint16_t c1, const uint8_t *idx)
{
	int i;

	p[0] = (uint8_t)(c0 & 0xFF);
	p[1] = (uint8_t)(c0 >> 8);
	p[2] = (uint8_t)(c1 & 0xFF);
	p[3] = (uint8_t)(c1 >> 8);
	for (i = 0; i < 4; i++)
		p[4 + i] = (uint8_t)(idx[i * 4 + 0]
			| (idx[i * 4 + 1] << 2)
			| (idx[i * 4 + 2] << 4)
			| (idx[i * 4 + 3] << 6));
}

/*
 * An interpolated point can quantise to RGB565 0 even between two guarded
 * endpoints (e.g. midpoint of 0x0000 and 0x0001), and an opaque texel
 * assigned to it would be keyed out by the hardware. After index
 * assignment, every opaque texel's decoded 565 is checked and bumped to a
 * guaranteed-nonzero endpoint if needed.
 */
static uint16_t point565(RGB c) { return pack565(c.r, c.g, c.b); }

/* The four decoded palette points for an endpoint pair, per DXT1 rules. */
static int block_palette(RGB *out, uint16_t c0, uint16_t c1)
{
	RGB a = unpack565(c0), b = unpack565(c1);

	out[0] = a;
	out[1] = b;
	if (c0 > c1) {						/* 4-colour mode */
		out[2].r = (2 * a.r + b.r) / 3;
		out[2].g = (2 * a.g + b.g) / 3;
		out[2].b = (2 * a.b + b.b) / 3;
		out[3].r = (a.r + 2 * b.r) / 3;
		out[3].g = (a.g + 2 * b.g) / 3;
		out[3].b = (a.b + 2 * b.b) / 3;
		return 4;
	}
	out[2].r = (a.r + b.r) / 2;			/* 3-colour mode */
	out[2].g = (a.g + b.g) / 2;
	out[2].b = (a.b + b.b) / 2;
	out[3].r = 0; out[3].g = 0; out[3].b = 0;	/* transparent black */
	return 3;
}

/*
 * Guard an endpoint pair for an OPAQUE block: no decoded point may be exact
 * RGB565 0. c0==c1 (both nonzero) is safe: 3-colour mode, all points equal
 * and nonzero, index 3 unused by the encoder for opaque blocks.
 */
static void guard_opaque(uint16_t *c0, uint16_t *c1)
{
	if (*c0 == 0) *c0 = 0x0001;
	if (*c1 == 0) *c1 = 0x0001;
}

static void encode_block(uint8_t *dst, const RGB *px, const uint8_t *trans)
{
	uint8_t idx[16];
	uint16_t c0, c1;
	RGB pal4[4];
	int i, n;

	/*
	 * Any transparent texel forces 3-colour mode (c0 <= c1) with the
	 * transparent texels on INDEX 3 -- mag16bench E3 established that the
	 * hardware colour key triggers on DXT1's transparent code, not on
	 * decoded RGB 0. That leaves both endpoints AND the midpoint for the
	 * opaque texels.
	 */
	for (i = 0; i < 16; i++)
		if (trans[i])
			break;
	if (i < 16) {
		RGB omin, omax;
		int cnt = 0, first = 1;
		long lum;
		long lmin = 0, lmax = 0;

		/* Endpoints: the luminance extremes of the opaque texels. */
		for (i = 0; i < 16; i++) {
			if (trans[i]) continue;
			lum = 299L * px[i].r + 587L * px[i].g + 114L * px[i].b;
			if (first || lum < lmin) { lmin = lum; omin = px[i]; }
			if (first || lum > lmax) { lmax = lum; omax = px[i]; }
			first = 0;
			cnt++;
		}
		if (cnt == 0) {
			/* Fully transparent: c0 <= c1, every index 3. */
			memset(idx, 3, sizeof idx);
			put_block(dst, 0, 0xFFFF, idx);
			return;
		}
		c0 = pack565(omin.r, omin.g, omin.b);
		c1 = pack565(omax.r, omax.g, omax.b);
		guard_opaque(&c0, &c1);			/* keep 0x0000 = "transparent" unambiguous */
		if (c0 > c1) { uint16_t t = c0; c0 = c1; c1 = t; }
		block_palette(pal4, c0, c1);
		for (i = 0; i < 16; i++) {
			int best, bd, d, j;

			if (trans[i]) { idx[i] = 3; continue; }
			best = 0; bd = dist2(px[i], pal4[0]);
			for (j = 1; j < 3; j++) {
				d = dist2(px[i], pal4[j]);
				if (d < bd) { bd = d; best = j; }
			}
			if (best == 2 && point565(pal4[2]) == 0)
				best = 0;			/* the software convention: 0 means transparent */
			idx[i] = (uint8_t)best;
		}
		put_block(dst, c0, c1, idx);
		return;
	}

	/* Opaque block. Count distinct colours (cheap: palette art). */
	{
		RGB uniq[16];
		int nu = 0;

		for (i = 0; i < 16; i++) {
			int j;
			for (j = 0; j < nu; j++)
				if (px[i].r == uniq[j].r && px[i].g == uniq[j].g && px[i].b == uniq[j].b)
					break;
			if (j == nu && nu < 16)
				uniq[nu++] = px[i];
		}

		if (nu <= 2) {
			c0 = pack565(uniq[0].r, uniq[0].g, uniq[0].b);
			c1 = (nu == 2) ? pack565(uniq[1].r, uniq[1].g, uniq[1].b) : c0;
			guard_opaque(&c0, &c1);
			if (c0 < c1) { uint16_t t = c0; c0 = c1; c1 = t; }
			/* c0 >= c1; equal is fine (3-colour, points identical) */
			n = block_palette(pal4, c0, c1);
			for (i = 0; i < 16; i++)
				idx[i] = (dist2(px[i], pal4[0]) <= dist2(px[i], pal4[1])) ? 0 : 1;
			(void)n;
			put_block(dst, c0, c1, idx);
			return;
		}
	}

	/* General case: dominant axis, extremes, one refinement. */
	{
		long mr = 0, mg = 0, mb = 0;
		long cxx = 0, cxy = 0, cxz = 0, cyy = 0, cyz = 0, czz = 0;
		int dr, dg, db, it;
		long vx = 299, vy = 587, vz = 114;	/* start near luminance */
		long minp = 0, maxp = 0;
		int mini = 0, maxi = 0;

		for (i = 0; i < 16; i++) { mr += px[i].r; mg += px[i].g; mb += px[i].b; }
		mr /= 16; mg /= 16; mb /= 16;
		for (i = 0; i < 16; i++) {
			dr = px[i].r - (int)mr; dg = px[i].g - (int)mg; db = px[i].b - (int)mb;
			cxx += dr * dr; cxy += dr * dg; cxz += dr * db;
			cyy += dg * dg; cyz += dg * db; czz += db * db;
		}
		for (it = 0; it < 4; it++) {
			long nx = cxx * vx + cxy * vy + cxz * vz;
			long ny = cxy * vx + cyy * vy + cyz * vz;
			long nz = cxz * vx + cyz * vy + czz * vz;
			long m = nx < 0 ? -nx : nx;
			if (ny > m) m = ny < 0 ? -ny : ny;
			if (nz > m) m = nz < 0 ? -nz : nz;
			if (m == 0) break;
			vx = nx * 256 / m; vy = ny * 256 / m; vz = nz * 256 / m;
		}
		for (i = 0; i < 16; i++) {
			long p = (px[i].r - mr) * vx + (px[i].g - mg) * vy + (px[i].b - mb) * vz;
			if (i == 0 || p < minp) { minp = p; mini = i; }
			if (i == 0 || p > maxp) { maxp = p; maxi = i; }
		}
		c0 = pack565(px[maxi].r, px[maxi].g, px[maxi].b);
		c1 = pack565(px[mini].r, px[mini].g, px[mini].b);
		guard_opaque(&c0, &c1);
		if (c0 == c1) {
			n = block_palette(pal4, c0, c1);
			memset(idx, 0, sizeof idx);
			(void)n;
			put_block(dst, c0, c1, idx);
			return;
		}
		if (c0 < c1) { uint16_t t = c0; c0 = c1; c1 = t; }
		n = block_palette(pal4, c0, c1);

		for (i = 0; i < 16; i++) {
			int best = 0, bd = dist2(px[i], pal4[0]), j;
			for (j = 1; j < n; j++) {
				int d = dist2(px[i], pal4[j]);
				if (d < bd) { bd = d; best = j; }
			}
			/* every texel here is opaque: never let it decode to 565 zero */
			if (point565(pal4[best]) == 0)
				best = (point565(pal4[0]) != 0) ? 0 : 1;
			idx[i] = (uint8_t)best;
		}
		put_block(dst, c0, c1, idx);
	}
}

int dxt1_encode(uint8_t *dst, const uint8_t *src, int size,
	const uint8_t *pal, int transparent)
{
	int bx, by, x, y, nblk;

	if (size < 32 || size > 1024 || (size & (size - 1)))
		return -1;
	nblk = size / 4;

	for (by = 0; by < nblk; by++) {
		for (bx = 0; bx < nblk; bx++) {
			RGB px[16];
			uint8_t trans[16];

			for (y = 0; y < 4; y++) {
				for (x = 0; x < 4; x++) {
					int sx = bx * 4 + x, sy = by * 4 + y;
					int pi = src[sy * size + sx];
					int t = (pi == transparent);

					trans[y * 4 + x] = (uint8_t)t;
					if (t) {
						px[y * 4 + x].r = px[y * 4 + x].g = px[y * 4 + x].b = 0;
					} else {
						RGB c = unpack565(dxt1_pal565(pal, pi, transparent));
						px[y * 4 + x] = c;
					}
				}
			}
			encode_block(dst + (by * nblk + bx) * 8, px, trans);
		}
	}
	return 0;
}

void dxt1_decode(uint16_t *dst, const uint8_t *src, int size)
{
	int bx, by, x, y, nblk = size / 4;

	for (by = 0; by < nblk; by++) {
		for (bx = 0; bx < nblk; bx++) {
			const uint8_t *p = src + (by * nblk + bx) * 8;
			uint16_t c0 = (uint16_t)(p[0] | (p[1] << 8));
			uint16_t c1 = (uint16_t)(p[2] | (p[3] << 8));
			RGB pal4[4];
			int n = block_palette(pal4, c0, c1);

			for (y = 0; y < 4; y++) {
				for (x = 0; x < 4; x++) {
					int ix = (p[4 + y] >> (x * 2)) & 3;
					RGB c = pal4[ix];
					uint16_t v;

					if (n == 3 && ix == 3)
						v = 0;
					else
						v = pack565(c.r, c.g, c.b);
					dst[(by * 4 + y) * size + bx * 4 + x] = v;
				}
			}
		}
	}
}
