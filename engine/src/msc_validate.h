/*
 * msc_validate.h -- decision D2/D6's fail-closed MSC2 index-entry
 * predicates, shared VERBATIM between engine/src/mag16.c (the Amiga
 * runtime loader, where this is the real safety boundary between an
 * untrusted file and a shift/AllocMem/Seek) and tools/msc_validate_host.c
 * (a host-compiled test that exercises these exact functions, not a
 * hand-mirrored reimplementation of them -- Opus review round 3, P2: the
 * corruption sub-tests in tools/test_sheetpack.sh only ever drove an
 * independent Python reparser, so these C predicates -- the ones an
 * actual corrupt file meets on real hardware -- had zero executable
 * coverage; the Python side stays as the independent "does the packed
 * container follow the spec" check, this header is now the "does the
 * loader's own C code reject what it's supposed to" check).
 *
 * Portable C89/gnu99: no platform headers, only unsigned-integer
 * arithmetic on caller-supplied scalars. `static`, so each translation
 * unit gets its own private copy -- the same pattern msc_crc.h uses.
 */
#ifndef MSC_VALIDATE_H
#define MSC_VALIDATE_H

/* D2 index-entry flags. */
#define MSC_MASKED 1
#define MSC_PADDED 2

/*
 * Chain byte size for a log2size/mips pair (mip chain, largest level
 * first, DXT1 (size/4)^2*8 bytes per level). Caller must have already
 * validated 5<=log2size<=10 (msc_entry_ok does, before this can be
 * reached) -- log2size drives a `1 << (k-2)` shift here that is
 * undefined for an out-of-range shift count.
 */
static unsigned long msc_chainbytes(int log2size, int mips)
{
	unsigned long total = 0;
	int k;
	for (k = log2size; k > log2size - mips; k--) {
		unsigned long lvlsize = (unsigned long)(1 << (k - 2));
		total += lvlsize * lvlsize * 8;
	}
	return total;
}

/*
 * Fail-closed, the geometry half: log2size and the padded flag both have
 * to independently agree with tw/th under the exact rule mag16_sheet()/
 * sheetpack use to derive a sheet's size from a tile's dimensions. A
 * corrupt index entry can satisfy the offset/length and mips checks
 * while still describing a sheet SMALLER than its own tw/th (e.g.
 * log2size=5 with tw=th=1024) -- and mag16_build_base's padded repack
 * loop writes tw bytes into a (1<<log2size)-wide row with no further
 * bound, overflowing the allocation. Recomputing and comparing here,
 * once, is what makes that impossible regardless of what else later
 * trusts log2size/padded from the entry.
 */
static int msc_geometry_ok(unsigned short tw, unsigned short th,
	unsigned char flags, unsigned char log2size, unsigned char hdshift)
{
	int masked = (flags & MSC_MASKED) ? 1 : 0;
	int wantpadded;
	int s;
	long ew, eh;

	if (hdshift > 2) return 0;			/* 1x, 2x or 4x only */
	if (tw < 1 || th < 1 || tw > 1024 || th > 1024) return 0;
	if (!masked && (tw & (tw - 1))) return 0;	/* unmasked needs pow2 width */

	wantpadded = masked && ((tw & (tw - 1)) || (th & (th - 1)));
	if (((flags & MSC_PADDED) ? 1 : 0) != wantpadded) return 0;

	/*
	 * tw/th stay the ART tile's dimensions even for an HD entry -- the
	 * runtime's staleness guard compares them against tilesizx/tilesizy,
	 * and the flat/sky gates compare logw against picsiz. The sheet that
	 * actually got packed is hdshift steps larger, so derive the expected
	 * size from the scaled dimensions.
	 */
	ew = (long)tw << hdshift;
	eh = (long)th << hdshift;
	if (ew > 1024 || eh > 1024) return 0;		/* Maggie's hard ceiling */

	s = 32;
	while (s < ew || s < eh) s <<= 1;
	if ((1 << log2size) != s) return 0;
	return 1;
}

/*
 * The complete fail-closed predicate (MSC2 decisions D2/D6), called by
 * BOTH the counting pass and the fill pass in mag16_cache_init -- one
 * copy, so the two passes cannot silently drift apart the way an earlier
 * version of this function (duplicated inline in each loop) already once
 * did. *chainbytes is only meaningful when this returns true. `offset` is
 * payload-RELATIVE (D2) and `payloadbytes` is the header's payload size,
 * not the file length -- the header-level check that payloadoffset+
 * payloadbytes<=flen happens once, separately, in mag16_cache_init.
 */
static int msc_entry_ok(unsigned char log2size, unsigned char mips,
	unsigned short tw, unsigned short th, unsigned char flags,
	unsigned char hdshift,
	unsigned long offset, unsigned long payloadbytes, unsigned long *chainbytes)
{
	/* This range check must run FIRST: log2size drives a `1 << log2size`
	   shift (msc_geometry_ok) and msc_chainbytes' `1 << (k-2)` shifts
	   below, both undefined for an out-of-range shift count. */
	if (log2size < 5 || log2size > 10) return 0;
	if (mips != log2size - 4) return 0;		/* decision D3 */
	if (!msc_geometry_ok(tw, th, flags, log2size, hdshift)) return 0;
	if (offset % 2048 != 0) return 0;		/* decision D6 */
	*chainbytes = msc_chainbytes(log2size, mips);
	if (payloadbytes < offset || payloadbytes - offset < *chainbytes) return 0;
	return 1;
}

#endif
