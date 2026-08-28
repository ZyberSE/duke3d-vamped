/*
 * hdart.h -- the `duke3d.hdt` container layout plus every piece of
 * addressing arithmetic the CPU HD samplers use. See tasks/plan-hd-full.md
 * D7/D8/D10.
 *
 * Header-only, zero OS/hardware includes, so the SAME implementation
 * compiles into tools/sheetpack.c (the host packer), engine/src/mag16.c
 * (the Amiga runtime loader), engine/src/a16.c (the samplers) and
 * tools/hdart_host.c (the golden harness, tools/test_hdart.sh) -- one set of
 * goldens proves one set of code.
 *
 * This exists for the reason spanir_math.h exists: PR 1's review found the
 * same defect class four times, and every instance was a call site that
 * hand-wrote a shift or a mask instead of calling a shared definition
 * (tasks/lessons.md 2026-08-22). No sampler in a16.c may spell any of the
 * expressions below itself.
 *
 * Integer arithmetic only, C89-compatible declarations, tabs.
 */

#ifndef HDART_H
#define HDART_H

/*****************************************************************************/
/* Container (D7)                                                            */
/*****************************************************************************/

/*
 * duke3d.hdt -- CPU-side 2x indexed art, the sidecar to duke3d.msc.
 *
 *   header  20 bytes: "HDT1", u16 version, u16 reserved, u32 count,
 *                     u32 payloadbytes, u32 artcrc      (all big-endian)
 *   index   count * 8 bytes: u16 picnum, u16 reserved, u32 payload offset
 *   payload payloadbytes: per entry, 2*tilesizx[p] * 2*tilesizy[p] indexed
 *                     bytes, COLUMN-major, exactly like ART
 *
 * artcrc is the MSC artcrc -- same algorithm, same inputs (msc_crc.h), so a
 * package and a sidecar built from the same GRP agree, and a sidecar that
 * does not match the running ART is refused WHOLE. Dimensions are implied
 * by ART rather than stored, which is what makes a geometry mismatch a
 * detectable whole-file error instead of a per-entry guess.
 */
#define HDT_MAGIC      "HDT1"
#define HDT_MAGICBYTES 4
#define HDT_VERSION    1
#define HDT_HDRBYTES   20
#define HDT_ENTBYTES   8

/* The 2x dimension of a 1x one. Spelled once so the packer, the loader and
   every sampler cannot drift apart on what "2x" means (Opus review round 1,
   item 5: six sites were writing `* 2` or `<< 1` inline). */
static inline int hdt_dim2(int d1x)
{
	return d1x * 2;
}

/* Its inverse -- the 1x dimension a 2x one came from. Used where only the
   validated 2x width is in scope and the 1x tile's own extent is wanted. */
static inline int hdt_dim1(int d2x)
{
	return d2x / 2;
}

/* Bytes of payload one tile occupies: the 2x tile, column-major. */
static inline unsigned long hdt_tilebytes(int tilew, int tileh)
{
	return (unsigned long)hdt_dim2(tilew) * (unsigned long)hdt_dim2(tileh);
}

/*****************************************************************************/
/* Container validation                                                      */
/*                                                                           */
/* Extracted here rather than left inline in the Amiga-only loader, for the  */
/* reason msc_validate.h exists: a validator the host cannot run is a        */
/* validator whose REJECT paths are never tested, and every one of them is a */
/* path where a corrupt or foreign file must not reach a sampler (Opus       */
/* review round 1, P2). tools/hdart_host.c drives each reason below.         */
/*****************************************************************************/

enum {
	HDT_OK = 0,
	HDT_BAD_MAGIC,
	HDT_BAD_VERSION,
	HDT_BAD_RESERVED,
	HDT_BAD_ARTCRC,
	HDT_BAD_COUNTS,
	HDT_BAD_LENGTH,
	HDT_BAD_PICNUM,
	HDT_BAD_ORDER,
	HDT_BAD_ENTRESERVED,
	HDT_BAD_NOART,
	HDT_BAD_GEOMETRY
};

static inline const char *hdt_reason(int r)
{
	switch (r) {
	case HDT_OK:              return "ok";
	case HDT_BAD_MAGIC:       return "bad magic";
	case HDT_BAD_VERSION:     return "unsupported version";
	case HDT_BAD_RESERVED:    return "header reserved not zero";
	case HDT_BAD_ARTCRC:      return "artcrc does not match this ART";
	case HDT_BAD_COUNTS:      return "implausible header counts";
	case HDT_BAD_LENGTH:      return "file length disagrees with the header";
	case HDT_BAD_PICNUM:      return "picnum out of range";
	case HDT_BAD_ORDER:       return "index is not in ascending picnum order";
	case HDT_BAD_ENTRESERVED: return "entry reserved not zero";
	case HDT_BAD_NOART:       return "entry names a tile with no ART";
	case HDT_BAD_GEOMETRY:    return "entry geometry does not tile the payload";
	}
	return "unknown";
}

static inline unsigned long hdt_be32(const unsigned char *p)
{
	return ((unsigned long)p[0] << 24) | ((unsigned long)p[1] << 16)
	     | ((unsigned long)p[2] << 8) | (unsigned long)p[3];
}

static inline unsigned int hdt_be16(const unsigned char *p)
{
	return ((unsigned int)p[0] << 8) | (unsigned int)p[1];
}

/*
 * The 20-byte header. `filelen` is the file's real length, `artcrc_now` the
 * artcrc recomputed from the RUNNING ART, `maxtiles` the caller's MAXTILES.
 * On HDT_OK, *count and *payloadbytes are filled; on anything else they are
 * untouched and the caller must refuse the WHOLE file.
 *
 * The count bound is checked as a DIVISION before any multiply, the same way
 * mag16_cache_init bounds the MSC index: count is file-supplied, and
 * count*HDT_ENTBYTES can wrap a 32-bit unsigned and defeat a post-multiply
 * check entirely.
 */
static inline int hdt_header_ok(const unsigned char *hdr, unsigned long filelen,
	unsigned long artcrc_now, unsigned long maxtiles,
	unsigned long *count, unsigned long *payloadbytes)
{
	unsigned long c, pb;

	if (hdr[0] != 'H' || hdr[1] != 'D' || hdr[2] != 'T' || hdr[3] != '1')
		return HDT_BAD_MAGIC;
	if (hdt_be16(hdr + 4) != (unsigned int)HDT_VERSION)
		return HDT_BAD_VERSION;
	if (hdt_be16(hdr + 6) != 0)
		return HDT_BAD_RESERVED;
	c  = hdt_be32(hdr + 8);
	pb = hdt_be32(hdr + 12);
	if (hdt_be32(hdr + 16) != artcrc_now)
		return HDT_BAD_ARTCRC;
	if (c == 0 || c > maxtiles || pb == 0 || pb > 0x7FFFFFFFUL
	 || c > (0x7FFFFFFFUL - (unsigned long)HDT_HDRBYTES) / (unsigned long)HDT_ENTBYTES)
		return HDT_BAD_COUNTS;
	if (filelen != (unsigned long)HDT_HDRBYTES
	    + c * (unsigned long)HDT_ENTBYTES + pb)
		return HDT_BAD_LENGTH;
	*count = c;
	*payloadbytes = pb;
	return HDT_OK;
}

/*
 * One 8-byte index entry, validated IN SEQUENCE: `lastpic` is the previous
 * entry's picnum (-1 before the first) and `expect` the running payload
 * offset, so the index has to be strictly ascending AND tile the payload
 * from 0 with no gap and no overlap. aw/ah are the tile's ART dimensions as
 * the CALLER knows them -- the loader passes the artcrc-covered snapshot, so
 * a geometry disagreement here means a sidecar built for different ART.
 *
 * On HDT_OK, *nextexpect and *picout are filled.
 */
static inline int hdt_entry_ok(const unsigned char *e, long lastpic,
	unsigned long expect, unsigned long payloadbytes, int aw, int ah,
	unsigned long maxtiles, unsigned long *nextexpect, long *picout)
{
	unsigned long picnum = (unsigned long)hdt_be16(e);
	unsigned long offset = hdt_be32(e + 4);
	unsigned long need;

	if (hdt_be16(e + 2) != 0)
		return HDT_BAD_ENTRESERVED;
	if (picnum >= maxtiles)
		return HDT_BAD_PICNUM;
	if ((long)picnum <= lastpic)
		return HDT_BAD_ORDER;
	if (aw <= 0 || ah <= 0 || aw > 1024 || ah > 1024)
		return HDT_BAD_NOART;
	need = hdt_tilebytes(aw, ah);
	if (offset != expect || need > payloadbytes - expect)
		return HDT_BAD_GEOMETRY;
	*nextexpect = expect + need;
	*picout = (long)picnum;
	return HDT_OK;
}

/*****************************************************************************/
/* Addressing                                                                */
/*****************************************************************************/

/*
 * The 2x index of a texel whose 1x index is `idx1x`, taken from ONE MORE BIT
 * of the same PRE-TRUNCATION fixed-point coordinate the 1x index came from
 * (plan D8: never by doubling an already-truncated index).
 *
 * `coord` is the fixed-point value, `shift` the number of fraction bits the
 * 1x path drops (`idx1x == coord >> shift`). The result is arithmetically
 * `coord >> (shift-1)`; it is written as `(idx1x<<1)|bit` on purpose, so the
 * HD index is in range for the 2x tile exactly when the 1x index is in range
 * for the 1x tile. Every caller therefore inherits its own already-certified
 * range invariant (a wall column's natural 32-bit wrap, Build's clipping of a
 * sprite span) instead of needing a new one.
 *
 * `shift` must be >= 1. Every caller's shift is a Build `picsiz`-derived log
 * or the 16 of a 16.16 coordinate, so that is structural, not defensive.
 *
 * UNSIGNED throughout, and unsigned is what makes the range invariant total:
 * a signed return would overflow into a negative value for an idx1x at or
 * above 2^30, and `hd >> 1 == idx1x` -- the property every caller leans on --
 * would stop holding exactly where a wild coordinate needs it most. A
 * coordinate that HAS left its tile therefore arrives at hd_texel() below as
 * a huge unsigned index and is clamped, never as a negative offset backwards.
 */
static inline unsigned int hd_idx2(unsigned int idx1x, unsigned int coord, int shift)
{
	return (idx1x << 1) | ((coord >> (shift - 1)) & 1u);
}

/*
 * The 2x sub-column of the vline family -- the whole wall/masked/translucent
 * column class, where Build hands the sampler a column POINTER.
 *
 * Until hd-recovery this was `2*col+1` unconditionally (hd_col_centre), for
 * the reason that prepwall() truncated u into lwall[x] = l>>18 long before
 * the sampler could see it and the odd sub-column was what Maggie sampled
 * for the same column. engine.c now carries the discarded offset in
 * lwallf[] and publishes it to these kernels through the hd_ufrac/hd_ufrace
 * side channel beside bufplce/vince/vplce (tasks/plan-hd-recovery.md D2/D4),
 * so both sub-columns are reachable.
 *
 * `ufrac` is that offset in 1/256 ART texel, 0..255. The sidecar is 2x, so
 * this is spanir_wall_u824_hd()'s sheet sub-column at hdshift 1 written
 * without the 8:24 detour:
 *
 *     (col<<1) + floor(ufrac*2/256)  ==  (col<<1) | (ufrac>>7)
 *
 * -- which tools/hdart_host.c sweeps against the Maggie expression itself
 * rather than asserting here. ufrac == 128 reproduces the old 2*col+1
 * exactly, which is why 128 is the side channel's resting value: a caller
 * that never publishes a fraction still samples what this branch sampled
 * before the recovery.
 */
static inline unsigned int hd_col_sub(unsigned int col1x, int ufrac)
{
	return (col1x << 1) | (unsigned int)((ufrac >> 7) & 1);
}

/*
 * The ONE read of a 2x column-major tile. hw2/hh2 are the 2x dimensions
 * (2*tilesizx, 2*tilesizy).
 *
 * Both axes CLAMP. The 1x loops this mirrors tolerate a benign over-read of a
 * texel or two past their tile -- they land in the neighbouring tile inside
 * the same ART allocation and produce one wrong pixel. The HD payload is one
 * packed arena with no such slack at its end, so the same step here would
 * leave the arena. Clamping to the edge is also the closer answer to what
 * those 1x loops actually do: they read the ADJACENT column, never the
 * opposite edge.
 *
 * The tile's legitimate REPEAT is not this function's job -- see
 * hd_row_vline() below, which is the one place a coordinate is genuinely
 * periodic and the only place that periodicity is justified.
 */
static inline unsigned char hd_texel(const unsigned char *hd,
	unsigned int hu, unsigned int hv, int hw2, int hh2)
{
	if (hu >= (unsigned int)hw2) hu = (unsigned int)(hw2 - 1);
	if (hv >= (unsigned int)hh2) hv = (unsigned int)(hh2 - 1);
	return hd[(unsigned long)hu * (unsigned long)hh2 + (unsigned long)hv];
}

/*
 * The vline family's 2x ROW: one more bit of the pre-truncation vplc, brought
 * into the tile's own period.
 *
 * This is the one coordinate in the whole delivery that is genuinely periodic
 * past its extent, and the reason is Build's, not ours. For a tile whose
 * height is not a power of two, Build rounds the height log UP
 * (engine/src/engine.c: `if (pow2long[globalshiftval] != tilesizy[...])
 * globalshiftval++`), so Duke's 128x300 parallax sky is addressed with a
 * 9-bit row index reaching 511 at 1x and 1023 at 2x. Those are not overruns:
 * they are the tile repeated, exactly as the DXT1 sheet builders lay it out
 * ("replicated modulo its real height", engine/src/mag16.c) and exactly what
 * Maggie samples for the same wall. Clamping them would streak the bottom row
 * of every such tile and disagree with the hardware arm (Codex review, P1).
 *
 * ONE conditional subtract is EXACT, not an approximation: the 1x index is
 * below P = 2^ceil(log2 h), so the 2x index is below 2P, and P < 2h for every
 * h >= 2 -- so the index is always below twice the 2x extent and a single
 * period brings it home. h >= 2 is not an assumption but an enforced
 * precondition: hd_get() (engine/src/a16.c) declines any tile under two
 * texels on either axis, because Build floors picsiz's log at 1 and a 1-row
 * tile would otherwise reach four periods (Opus review of the Codex fixes,
 * P2). tools/hdart_host.c sweeps the bound over every extent 2..1024.
 *
 * Only the vline family gets this. The flat, slope and floor-sprite arms are
 * gated on a power-of-two tile, where the index cannot leave its extent at
 * all; the rotated dorotatesprite arms walk a DDA whose coordinate is bounded
 * only at span start, so for them the edge clamp in hd_texel() -- the
 * neighbouring column, as their 1x kernels read -- is the right answer rather
 * than a jump to the opposite edge.
 */
static inline unsigned int hd_row_vline(unsigned int vplc, int shift, int hh2)
{
	unsigned int hv = hd_idx2(vplc >> shift, vplc, shift);

	if (hv >= (unsigned int)hh2) hv -= (unsigned int)hh2;
	return hv;
}

/*****************************************************************************/
/* dorotatesprite's rotated arms                                             */
/*****************************************************************************/

/*
 * rhlineasm4 / rmhlineasm4 / tspritevline walk the tile as a POINTER plus a
 * borrow/carry DDA on the two fractions, so no (u,v) pair exists inside the
 * kernel. These two rebuild it exactly.
 *
 * hd_rs_split: engine.c hands the kernel `(bx>>16)*ysiz + (by>>16) + bufplc`,
 * so the tile-relative offset splits back into the two whole texels by one
 * division. `th` is the tile's REAL height (Build's `ysiz`), which is the
 * stride that offset was built with.
 *
 * hd_rs_coord: the setup passes the fractions as `coord << 16`, so the low
 * 16 bits of the 16.16 coordinate are the top 16 bits of that word. Put back
 * together with the whole texel this reconstructs engine.c's own `bx`/`by`
 * bit for bit.
 *
 * With (u,v) in 16.16 the per-pixel step is plain `-= xv2` / `+= xv`: the
 * kernels' borrow (`uf < uincf`, then `adj -= ysiz`) and carry
 * (`nu < uf`, then `ofs += ysiz`) are exactly the borrow and carry out of
 * those subtractions and additions. tools/hdart_host.c asserts that
 * equivalence over the whole sequence, per pixel, rather than asserting it
 * here in a comment.
 */
static inline void hd_rs_split(long off, int th, int *u, int *v)
{
	int q = (int)(off / (long)th);
	*u = q;
	*v = (int)(off - (long)q * (long)th);
}

static inline int hd_rs_coord(int whole, unsigned int fracshl16)
{
	return (int)(((unsigned int)whole << 16) | (fracshl16 >> 16));
}

/*
 * The 2x index of a 16.16 coordinate: hd_idx2 at shift 16. Named so the
 * rotated arms do not spell the 16 themselves.
 */
static inline unsigned int hd_idx2_16(int coord1616)
{
	return hd_idx2((unsigned int)coord1616 >> 16, (unsigned int)coord1616, 16);
}

#endif /* HDART_H */
