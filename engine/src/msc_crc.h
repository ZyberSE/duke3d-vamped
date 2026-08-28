/*
 * msc_crc.h -- CRC-32/ISO-HDLC (poly 0xEDB88320, init 0xFFFFFFFF, final
 * XOR 0xFFFFFFFF) plus decision D3's per-tile byte serialization, shared
 * VERBATIM between tools/sheetpack.c (the offline packer, host build)
 * and engine/src/mag16.c (the Amiga runtime loader) -- one algorithm,
 * compiled twice, instead of two hand-typed copies that could silently
 * diverge (tasks/plan-msc2.md D3; Opus review round 2 flagged the
 * two-copies risk after round 1's artcrc bug: the CRC engine itself was
 * always correct, but nothing enforced that the packer and the runtime
 * agreed, only careful reading did).
 *
 * Portable C89/gnu99: only unsigned-integer arithmetic on caller-supplied
 * byte buffers -- no platform headers, no stdint.h dependency. Every
 * symbol is `static`, so each translation unit that includes this header
 * gets its own private copy with no linker conflict (the same pattern
 * engine/src/dxt1pack.h/.c and tools/spanir_host.c already use for
 * host-vs-cross shared code in this repo).
 */
#ifndef MSC_CRC_H
#define MSC_CRC_H

/*
 * D3: artcrc spans picnum 0..MSC_CRC_TILES-1. This MUST equal the AMIGA
 * engine/include/build.h MAXTILES (6144), because the runtime
 * recomputing this CRC is always the Amiga build -- NOT the host tool's
 * own MAXTILES_TOOL (9216, a generous host-side ART-parsing bound
 * covering the largest known MAXTILES across all targets). Defined here,
 * once, so both tools/sheetpack.c and engine/src/mag16.c read the same
 * literal (opus review round 3, P2: two independently hardcoded 6144s
 * were the same "nothing enforces agreement" risk class as the CRC
 * engine itself). engine/src/mag16.c additionally #errors at compile
 * time if this ever disagrees with the live MAXTILES macro.
 */
#define MSC_CRC_TILES 6144UL

static unsigned long msc_crc32_table[256];
static int msc_crc32_table_ready = 0;

static void msc_crc32_build_table(void)
{
	unsigned long c;
	int n, k;
	if (msc_crc32_table_ready) return;
	for (n = 0; n < 256; n++) {
		c = (unsigned long)n;
		for (k = 0; k < 8; k++)
			c = (c & 1) ? (0xEDB88320UL ^ (c >> 1)) : (c >> 1);
		msc_crc32_table[n] = c;
	}
	msc_crc32_table_ready = 1;
}

static unsigned long msc_crc32_update(unsigned long crc, const unsigned char *buf, unsigned long len)
{
	unsigned long i;
	for (i = 0; i < len; i++)
		crc = msc_crc32_table[(crc ^ buf[i]) & 0xFFUL] ^ (crc >> 8);
	return crc;
}

/*
 * D3: the 8-byte record fed into the CRC for one tile -- tilesizx as
 * u16be, tilesizy as u16be, picanm as u32be. `tw`/`th` are widened to
 * `unsigned int` and `picanm` to `unsigned long` by the caller (both
 * sides do this the same way: a promoted-then-cast negative `short`
 * still yields the correct low-order 16 bits here, since only the low
 * byte and the next-to-low byte are ever extracted).
 */
static void msc_artcrc_tile_bytes(unsigned char out[8],
	unsigned int tw, unsigned int th, unsigned long picanmval)
{
	out[0] = (unsigned char)(tw >> 8);
	out[1] = (unsigned char)tw;
	out[2] = (unsigned char)(th >> 8);
	out[3] = (unsigned char)th;
	out[4] = (unsigned char)(picanmval >> 24);
	out[5] = (unsigned char)(picanmval >> 16);
	out[6] = (unsigned char)(picanmval >> 8);
	out[7] = (unsigned char)picanmval;
}

#endif
