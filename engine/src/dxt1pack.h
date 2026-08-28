/*
 * dxt1pack -- palette-art-aware DXT1 encoder for the Maggie span renderer.
 *
 * Portable C (host quality-harness now, Amiga in-game packer in Fas 2).
 *
 * Transparency model, confirmed by Gunnar (Apollo) 2026-08-17:
 *
 *   "Maggie has no colorkey mode ... mode 00 = use color from texture,
 *    there is no color keying"
 *   "DXT has 2 modes: 1) 4 colors per block 2) 3 colors per block and
 *    transparent pixel ... the order of the 2 colors in the block does set
 *    the mode"
 *
 * So there is NO key on RGB 0 -- a texel decoding to RGB 0 is drawn black.
 * Transparency is DXT1's own, chosen per block by endpoint order:
 *   c0 >  c1  -> 4 colours, every texel written
 *   c0 <= c1  -> 3 colours, INDEX 3 IS TRANSPARENT AND NOT WRITTEN
 *
 * mag16bench E3 measured this correctly; the earlier "RGB != 0 colour key"
 * contract here came from over-reading the vendor doc's wording and is wrong.
 *
 * Consequences for callers:
 *   - Opaque surfaces (floors, solid walls, sky) MUST pass transparent = -1
 *     AND must not land in 3-colour mode with index 3 in use. Encoding index
 *     255 as transparent on an opaque floor made those texels unwritten, and
 *     the previous frame showed through.
 *   - Masked surfaces CAN use the hardware: put the transparent index on
 *     index 3 and emit c0 <= c1.
 *   - The never-zero clamp on opaque blacks is no longer a correctness
 *     requirement (RGB 0 is just black), but is harmless and retained.
 *
 * See docs/apollo/maggie3d-registers.md §2.2.
 */

#ifndef DXT1PACK_H
#define DXT1PACK_H

#include <stdint.h>

/*
 * Encode a square, power-of-two, 8-bit-palette image to DXT1.
 *
 *   src        size*size bytes, ROW-major (src[y*size + x])
 *   size       32..1024, power of two (the Maggie TEXMIP range)
 *   pal        768 bytes RGB, 8-bit per component
 *   transparent  palette index treated as transparent, or -1 for none
 *   dst        (size/4)^2 * 8 bytes, blocks row-major, little-endian words
 *
 * Returns 0 on success, -1 on bad arguments.
 */
int dxt1_encode(uint8_t *dst, const uint8_t *src, int size,
	const uint8_t *pal, int transparent);

/* Decode for verification/quality checks: dst is size*size RGB565 words. */
void dxt1_decode(uint16_t *dst, const uint8_t *src, int size);

/* The RGB565 a palette index encodes to (with the never-zero clamp). */
uint16_t dxt1_pal565(const uint8_t *pal, int index, int transparent);

#endif
