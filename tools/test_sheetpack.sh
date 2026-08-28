#!/bin/sh
#
# Host tests for sheetpack (tasks/plan-msc2.md, format MSC2, decisions
# D1-D4). Model carried over unchanged from the MSC1-era harness
# (tasks/plan-s1-sheetpack.md section 4):
#
# Goldens are derived BEFORE sheetpack's logic is trusted: the embedded
# Python self-test (case a/b/c below) hand-computes the exact DXT1 bytes
# for a single-colour block, an all-transparent block, and the wrap-repack
# index formula, and checks the verifier's own encode/repack functions
# against that hand math -- so the verifier is proven correct before it is
# used to judge sheetpack's actual output. A second, unrelated golden --
# the standard CRC-32/ISO-HDLC check value for "123456789" -- is asserted
# before the artcrc machinery (decision D3) is trusted either, using
# Python's stdlib zlib.crc32 as the independent reference implementation
# (a mature, separately-authored implementation of the exact algorithm
# D3 specifies: poly 0xEDB88320, init 0xFFFFFFFF, final XOR 0xFFFFFFFF).
#
# The verifier is an INDEPENDENT reimplementation (Python, not the C tool)
# of decisions 5 and 6 (payload encoding, unchanged from MSC1) plus D1-D3
# (the MSC2 container: 32-byte header, payload-relative 2048-aligned
# entry offsets, artcrc). It recomputes the full expected pixel grid for
# every level of every chain from the same tile bytes and palette, decodes
# the real DXT1 bytes sheetpack wrote to RGB565 per texel, and compares
# those texel grids exactly (not the raw DXT1 bytes themselves -- two
# different endpoint-order block encodings can decode to the same colour,
# so texel comparison is the correct exactness bar, not a looser one).
# The fixture tiles are deliberately chosen so every DXT1 block sheetpack
# must emit is either single-colour, fully-transparent, or a
# uniform-colour + transparent-padding mix -- every case dxt1pack.c's
# encoder reproduces losslessly -- so the comparison has zero tolerance,
# not "close enough".
#
# Runs sheetpack twice: once against a loose-file directory, once against
# a synthetic GRP built from the same tiles, to cover both input modes.
# Then fifteen corruption sub-tests drive an INDEPENDENT Python reparser
# through every fail-closed rule the container format specifies: six
# carried over from the MSC1 era (index-record geometry rules, unchanged
# by D2) plus new ones for the MSC2 container itself (v1 magic including a
# genuinely short 16-byte v1 file, a generic bad-magic check, unaligned
# payloadoffset, unaligned entry offset, entry offset+chainbytes beyond
# payloadbytes, artcrc mismatch, truncated payload) -- each corruption is
# constructed to change exactly the ONE byte/field the test names, so a
# pass can be attributed to that specific rule and not a different one
# that happened to also reject the file (opus review round 3, P2).
#
# This Python reparser is independent BY DESIGN (a from-scratch model of
# the spec, not a transcription of the C code) and therefore never
# exercises engine/src/mag16.c's actual C predicates -- for that,
# tools/msc_validate_host.c host-compiles and directly drives
# engine/src/msc_validate.h, the real header mag16.c includes (opus
# review round 3, P2: this suite's own top-of-file claim used to overstate
# what the corruption sub-tests below prove).

set -e
HERE="$(cd "$(dirname "$0")/.." && pwd)"
cd "$HERE"

./tools/build_sheetpack.sh host

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

# Opus review round 3, P2: host-compile and run the C-level test of the
# ACTUAL runtime fail-closed predicates (engine/src/msc_validate.h,
# shared verbatim with engine/src/mag16.c) -- the corruption sub-tests
# further down only ever drive the independent Python reparser below,
# which never touches this C code at all.
echo "== msc_validate host tests =="
cc -std=gnu99 -Wall -Wextra -O2 -o "$WORK/msc_validate_host" tools/msc_validate_host.c
"$WORK/msc_validate_host"

PY="$WORK/verify.py"
cat > "$PY" <<'PYEOF'
import struct, sys, os, zlib

# ---------------------------------------------------------------------------
# Palette: 6-bit RGB per index (as PALETTE.DAT stores it). Only the indices
# our fixture tiles use are non-zero; sheetpack multiplies by 4 (decision 5).
# ---------------------------------------------------------------------------
PAL6 = {
    10: (60, 4, 4),    # tile A, NW quadrant
    11: (4, 60, 4),    # tile A, NE quadrant
    12: (4, 4, 60),    # tile A, SW quadrant
    13: (60, 60, 4),   # tile A, SE quadrant
    20: (4, 60, 60),   # tile B, solid
    30: (60, 4, 60),   # tile C, left two columns
    31: (30, 30, 30),  # tile C, right two columns
    50: (50, 20, 10),  # tile D, solid
    60: (63, 8, 8),    # tile E, NW quadrant
    61: (8, 63, 8),    # tile E, NE quadrant
    62: (8, 8, 63),    # tile E, SW quadrant
    63: (63, 63, 8),   # tile E, SE quadrant
    70: (60, 10, 10),  # tile F, checkerboard colour 1
    71: (10, 10, 60),  # tile F, checkerboard colour 2
    55: (50, 25, 5),   # tile G, lone-transparent-texel sprite content
    40: (20, 40, 60),  # tile H (1x), NW quadrant
    41: (40, 60, 20),  # tile H (1x), NE quadrant
    42: (60, 20, 40),  # tile H (1x), SW quadrant
    43: (10, 50, 30),  # tile H (1x), SE quadrant
    # --- HD (2x) source colours, deliberately disjoint from every 1x
    # colour above so a sheet built from the WRONG (1x) art cannot decode
    # to the expected HD grid by accident. None of them is (0,0,0): every
    # unused palette index in this fixture is black, so black would be an
    # ambiguous reverse lookup on the packer's side.
    140: (62, 12, 12), 141: (12, 62, 12),   # tile A HD quadrants
    142: (12, 12, 62), 143: (62, 62, 12),
    150: (58, 22, 6),  151: (6, 58, 22),    # tile H HD quadrants
    152: (22, 6, 58),  153: (34, 34, 34),
    160: (46, 14, 2),  161: (2, 46, 14),    # tile D HD bands
    170: (50, 6, 30),                       # tile I HD band
    21: (26, 26, 6),                        # tile I (1x), solid
    # --- duplicate-RGB alias, the regression guard for hd_build_lut.
    # 200 deliberately repeats 141's colour. Duke's own palette has five
    # such groups; the packer must resolve them to the LOWEST index,
    # because that is the one the ART uses and the CPU HD samplers carry
    # the index itself into palookup and the pal != 0 remaps, where two
    # aliases of one colour do NOT behave alike. Tile A's HD NE quadrant
    # is that colour, so the packed sidecar byte must read 141, not 200.
    200: (12, 62, 12),
}

def build_pal768():
    pal = [0] * 768
    for idx, (r, g, b) in PAL6.items():
        pal[idx * 3 + 0] = (r << 2) & 0xFF
        pal[idx * 3 + 1] = (g << 2) & 0xFF
        pal[idx * 3 + 2] = (b << 2) & 0xFF
    return pal

PAL8 = build_pal768()

def pack565(r, g, b):
    return ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)

def pal565(idx, transparent):
    if idx == transparent:
        return 0
    c = pack565(PAL8[idx * 3 + 0], PAL8[idx * 3 + 1], PAL8[idx * 3 + 2])
    if c == 0:
        c = 1
    return c

# ---------------------------------------------------------------------------
# Goldens, quality obligation (tasks/plan-msc2.md section 4): CRC32 first,
# then the hand-derived DXT1/repack cases -- both BEFORE anything else in
# this file is trusted.
# ---------------------------------------------------------------------------
def crc32_golden_checked():
    c = zlib.crc32(b"123456789") & 0xFFFFFFFF
    assert c == 0xCBF43926, "CRC32 golden failed: got %08x, want cbf43926" % c

def golden_self_test_checked():
    # (a) 4x4 single-colour opaque block, palette index with RGB (100,150,200).
    # Hand-derived expected bytes, THEN decoded through the verifier's own
    # block_palette/decode_chain_level (the same code that judges
    # sheetpack's real output below) and checked texel-by-texel -- this is
    # what actually proves those functions correct before they're trusted,
    # not just the standalone pack565 arithmetic.
    c = pack565(100, 150, 200)
    assert c == 0x64B9, "hand math for case (a) pack565 disagrees: %04x" % c
    expected_a = bytes([0xB9, 0x64, 0xB9, 0x64, 0x00, 0x00, 0x00, 0x00])
    decoded_a, _ = decode_chain_level(expected_a, 0, 4)
    for row in decoded_a:
        for texel in row:
            assert texel == c, "case (a): decoded texel %04x != %04x" % (texel, c)

    # (b) 4x4 all-transparent block: c0=0x0000, c1=0xFFFF, every index 3.
    # n==3 (3-colour mode) with ix==3 must decode to RGB565 0 everywhere.
    expected_b = bytes([0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF])
    decoded_b, _ = decode_chain_level(expected_b, 0, 4)
    for row in decoded_b:
        for texel in row:
            assert texel == 0, "case (b): decoded texel %04x != 0000 (should be transparent)" % texel

    # (c) wrap repack of a 2x4 tile into an 8x8 sheet: row[x] =
    # tile[(x&1)*4 + (y&3)]. Hand-enumerate a tile T[x][y] = x*10+y (x in
    # 0..1, y in 0..3, column-major storage tile[x*4+y]), hand-pick a few
    # cells of the expected 8x8 grid, THEN run the actual repack_base
    # function (not a re-derivation of the formula) on that tile and
    # check it reproduces the same grid exactly, at every cell.
    T = {}
    for x in range(2):
        for y in range(4):
            T[(x, y)] = x * 10 + y
    hand_grid = [[T[(x & 1, y & 3)] for x in range(8)] for y in range(8)]
    assert hand_grid[0][0] == 0     # x=0,y=0 -> T[0,0] = 0
    assert hand_grid[0][1] == 10    # x=1,y=0 -> T[1,0] = 10
    assert hand_grid[5][2] == 1     # x=2->x&1=0, y=5->y&3=1 -> T[0,1] = 1
    assert hand_grid[7][3] == 13    # x=3->x&1=1, y=7->y&3=3 -> T[1,3] = 13

    tile_c = bytes([T[(x, y)] for x in range(2) for y in range(4)])  # column-major
    repacked = repack_base(tile_c, 2, 4, 8, padded=False)
    assert repacked == hand_grid, "case (c): repack_base disagrees with the hand-derived grid"
    return expected_a, expected_b

# ---------------------------------------------------------------------------
# DXT1 decode -- independent reimplementation of dxt1pack.c's block_palette
# + decode loop.
# ---------------------------------------------------------------------------
def unpack565(c):
    r = ((c >> 11) & 31) << 3
    g = ((c >> 5) & 63) << 2
    b = (c & 31) << 3
    return (r, g, b)

def block_palette(c0, c1):
    a = unpack565(c0)
    b = unpack565(c1)
    if c0 > c1:
        p2 = tuple((2 * a[i] + b[i]) // 3 for i in range(3))
        p3 = tuple((a[i] + 2 * b[i]) // 3 for i in range(3))
        return [a, b, p2, p3], 4
    p2 = tuple((a[i] + b[i]) // 2 for i in range(3))
    return [a, b, p2, (0, 0, 0)], 3

def decode_chain_level(data, off, size):
    """Return a size x size grid of RGB565 ints decoded from one DXT1 level."""
    nblk = size // 4
    out = [[0] * size for _ in range(size)]
    p = off
    for by in range(nblk):
        for bx in range(nblk):
            c0 = data[p] | (data[p + 1] << 8)
            c1 = data[p + 2] | (data[p + 3] << 8)
            idxbytes = data[p + 4:p + 8]
            pal4, n = block_palette(c0, c1)
            for row in range(4):
                ib = idxbytes[row]
                for col in range(4):
                    ix = (ib >> (col * 2)) & 3
                    if n == 3 and ix == 3:
                        v = 0
                    else:
                        v = pack565(*pal4[ix])
                    out[by * 4 + row][bx * 4 + col] = v
            p += 8
    return out, p

# ---------------------------------------------------------------------------
# Independent repack + mip reimplementation -- decisions 5 and 6 (unchanged
# from MSC1: MSC2 only changes the container, not the payload encoding).
# ---------------------------------------------------------------------------
def repack_base(tile, w, h, s, padded):
    img = [[0] * s for _ in range(s)]
    if padded:
        for y in range(s):
            if y >= h:
                for x in range(s):
                    img[y][x] = 255
                continue
            for x in range(w):
                img[y][x] = tile[x * h + y]
            for x in range(w, s):
                img[y][x] = 255
    else:
        for y in range(s):
            ty = (y & (h - 1)) if (h & (h - 1)) == 0 else (y % h)
            for x in range(s):
                img[y][x] = tile[(x & (w - 1)) * h + ty]
    return img

def mip_step(prev, prevs, masked):
    news = prevs // 2
    out = [[0] * news for _ in range(news)]
    for ny in range(news):
        for nx in range(news):
            ix = [prev[2 * ny][2 * nx], prev[2 * ny][2 * nx + 1],
                  prev[2 * ny + 1][2 * nx], prev[2 * ny + 1][2 * nx + 1]]
            ntrans = sum(1 for v in ix if masked and v == 255) if masked else 0
            if masked and ntrans >= 2:
                out[ny][nx] = 255
                continue
            sr = sg = sb = cnt = 0
            for v in ix:
                if masked and v == 255:
                    continue
                sr += PAL8[v * 3 + 0]; sg += PAL8[v * 3 + 1]; sb += PAL8[v * 3 + 2]
                cnt += 1
            ar, ag, ab = sr // cnt, sg // cnt, sb // cnt
            best, bestd = 0, None
            for i in range(256):
                if masked and i == 255:
                    continue
                dr = PAL8[i * 3 + 0] - ar; dg = PAL8[i * 3 + 1] - ag; db = PAL8[i * 3 + 2] - ab
                d = dr * dr + dg * dg + db * db
                if bestd is None or d < bestd:
                    bestd, best = d, i
            out[ny][nx] = best
    return out

def expected_levels(tile, w, h, masked):
    s = 32
    while s < w or s < h:
        s <<= 1
    padded = masked and ((w & (w - 1)) != 0 or (h & (h - 1)) != 0)
    log2s = s.bit_length() - 1
    mips = log2s - 4
    levels = []
    img = repack_base(tile, w, h, s, padded)
    levels.append(img)
    cur, curs = img, s
    for _ in range(mips - 1):
        nxt = mip_step(cur, curs, masked)
        levels.append(nxt)
        cur, curs = nxt, curs // 2
    return levels, log2s, mips, padded

def grid_to_rgb565(grid, masked):
    size = len(grid)
    out = [[0] * size for _ in range(size)]
    for y in range(size):
        for x in range(size):
            idx = grid[y][x]
            out[y][x] = pal565(idx, 255 if masked else -1)
    return out

# ---------------------------------------------------------------------------
# ART / MSC2 fixture writer
# ---------------------------------------------------------------------------
TILES = {}  # picnum -> (w, h, bytes)
# Non-zero picanm for a couple of tiles (decision D3: picanm is part of the
# artcrc content). Values are arbitrary but must be non-zero so a verifier
# that silently drops the picanm field from the CRC input is caught.
PICANM = {100: 0x01020304, 700: 0x00000102}

def add_quadrant_tile(picnum, w, h, q):
    """4 solid w/2 x h/2 quadrants, aligned to DXT1 block size."""
    data = bytearray(w * h)
    for x in range(w):
        for y in range(h):
            qi = (0 if x < w // 2 else 1) + (0 if y < h // 2 else 2)
            data[x * h + y] = q[qi]
    TILES[picnum] = (w, h, bytes(data))

def add_solid_tile(picnum, w, h, val):
    TILES[picnum] = (w, h, bytes([val]) * (w * h))

def add_column_tile(picnum, w, h, left, right):
    data = bytearray(w * h)
    for x in range(w):
        v = left if x < w // 2 else right
        for y in range(h):
            data[x * h + y] = v
    TILES[picnum] = (w, h, bytes(data))

def add_checker_tile(picnum, w, h, a, b):
    """Per-pixel checkerboard: every aligned 2x2 mip group is exactly 2 of
    `a` + 2 of `b`, forcing a genuine (non-trivial, non-shortcut) RGB
    average + nearest-palette-index search at the first mip step -- the
    arithmetic decision 6 describes, which a uniform or quadrant-solid
    tile never actually exercises (every group in those is already a
    single colour, so "averaging" 4 copies of the same value is a no-op
    that would pass even with the accumulation or the search broken)."""
    data = bytearray(w * h)
    for x in range(w):
        for y in range(h):
            data[x * h + y] = a if (x + y) % 2 == 0 else b
    TILES[picnum] = (w, h, bytes(data))

def add_lone_transparent_tile(picnum, w, h, real_idx):
    """One index-255 texel in every aligned 2x2 mip group, the rest
    `real_idx` -- a POW2-BOTH-DIMS masked sprite (wrap variant, padded=0),
    so the transparency comes from the tile's OWN pixel data, not from
    sheetpack's padding. This is the realistic case: a real Duke sprite's
    own edge pixels are index 255. It forces the masked averaging
    branch's cnt==3 path (3 opaque contributors + 1 transparent) at every
    single mip group -- proven reachable by inspection of what a masked
    sprite tile actually contains, unlike the padded-corner tiles (B, D)
    above, whose padding-only transparency can only ever produce an even
    count of transparent contributors per group, or exactly 3 at the one
    corner where both axes straddle (see the handover for why -- that
    finding stands for PADDING-derived transparency specifically, not
    for transparency baked into the tile's own pixels, which this tile
    is here to cover)."""
    data = bytearray(w * h)
    for x in range(w):
        for y in range(h):
            data[x * h + y] = 255 if (x % 2 == 0 and y % 2 == 0) else real_idx
    TILES[picnum] = (w, h, bytes(data))

def u16le(v): return bytes([v & 0xFF, (v >> 8) & 0xFF])
def u32le(v): return bytes([v & 0xFF, (v >> 8) & 0xFF, (v >> 16) & 0xFF, (v >> 24) & 0xFF])
def u16be(v): return bytes([(v >> 8) & 0xFF, v & 0xFF])
def u32be(v): return bytes([(v >> 24) & 0xFF, (v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF])
def rbe16(b, o): return (b[o] << 8) | b[o + 1]
def rbe32(b, o): return (b[o] << 24) | (b[o + 1] << 16) | (b[o + 2] << 8) | b[o + 3]

def build_palette_dat():
    out = bytearray(768)
    for idx, (r, g, b) in PAL6.items():
        out[idx * 3 + 0] = r
        out[idx * 3 + 1] = g
        out[idx * 3 + 2] = b
    return bytes(out)

def build_art_file():
    localstart = 0
    localend = max(TILES.keys())
    count = localend - localstart + 1
    sizx = bytearray()
    sizy = bytearray()
    picanm = bytearray()
    tiledata = bytearray()
    for p in range(localstart, localend + 1):
        if p in TILES:
            w, h, data = TILES[p]
            sizx += u16le(w); sizy += u16le(h)
            tiledata += data
        else:
            sizx += u16le(0); sizy += u16le(0)
        picanm += u32le(PICANM.get(p, 0))
    hdr = u32le(1) + u32le(count) + u32le(localstart) + u32le(localend)
    return hdr + bytes(sizx) + bytes(sizy) + bytes(picanm) + bytes(tiledata)

def build_grp(members):
    """members: list of (name, bytes)"""
    out = bytearray(b"KenSilverman")
    out += u32le(len(members))
    for name, data in members:
        nm = name.encode("ascii")[:12]
        nm = nm + b"\x00" * (12 - len(nm))
        out += nm + u32le(len(data))
    for _, data in members:
        out += data
    return bytes(out)

# ---------------------------------------------------------------------------
# Minimal Build v7 .MAP fixture -- decision D5 (--manifest). Byte layout
# verified against engine/include/build.h's sectortype (40 bytes) and
# engine/src/engine.c's loadboard() (opus review round 5: this fixture
# closes the "zero test coverage of --manifest" gap that let the GRP/
# loose-override case-sensitivity bug through four review rounds).
# ---------------------------------------------------------------------------
def build_map_v7(ceilpic, floorpic):
    """One sector, no walls, no sprites -- just enough for
    manifest_scan_map_buf() to pick up one (ceilpic, floorpic) pal-0
    reference pair."""
    out = u32le(7)                      # version
    out += u32le(0) + u32le(0) + u32le(0)  # startpos x,y,z
    out += u16le(0) + u16le(0)          # startang, startcursectnum
    out += u16le(1)                     # numsectors
    sect = bytearray(40)
    sect[16:18] = u16le(ceilpic)        # ceilingpicnum
    sect[21] = 0                        # ceilingpal
    sect[24:26] = u16le(floorpic)       # floorpicnum
    sect[29] = 0                        # floorpal
    out += bytes(sect)
    out += u16le(0)                     # numwalls
    out += u16le(0)                     # numsprites
    return bytes(out)

# ---------------------------------------------------------------------------
# artcrc (decision D3): CRC32 over tilesizx/tilesizy/picanm for picnum
# 0..MSC_CRC_TILES-1 (MSC_CRC_TILES = 6144, the AMIGA engine/include/
# build.h MAXTILES -- the runtime side of this check always runs on Amiga,
# so that is the array size that matters; the tool's own MAXTILES_TOOL=9216
# is only a generous host-side parsing bound), then the 768 raw PALETTE.DAT
# bytes. "Absent tile" (never covered by any loaded ART file) = all zeros,
# matching both sheetpack's and the engine's own loadpics()-style
# zero-then-overwrite semantics. This constant is independently
# maintained here in Python by design (the C side ties tools/sheetpack.c
# and engine/src/mag16.c together via engine/src/msc_crc.h's own
# MSC_CRC_TILES plus a #if MAXTILES != MSC_CRC_TILES / #error in mag16.c,
# opus review round 3, P2 -- but a Python literal can't #include a C
# header, so this one number still has to be kept in sync by hand).
# ---------------------------------------------------------------------------
MSC_CRC_TILES = 6144

def compute_expected_artcrc():
    buf = bytearray()
    for i in range(MSC_CRC_TILES):
        w, h, _ = TILES.get(i, (0, 0, None))
        pa = PICANM.get(i, 0)
        buf += u16be(w) + u16be(h) + u32be(pa & 0xFFFFFFFF)
    buf += build_palette_dat()
    return zlib.crc32(bytes(buf)) & 0xFFFFFFFF

# ---------------------------------------------------------------------------
# MSC2 parser (independent of sheetpack.c) + D1-D3/D6 fail-closed rules
# ---------------------------------------------------------------------------
class MscError(Exception):
    pass

def msc_geometry_ok(tw, th, flags, log2size, hdshift=0):
    """Mirrors engine/src/mag16.c's msc_geometry_ok exactly (unchanged by
    D2): log2size and the padded flag both have to independently agree
    with tw/th under the runtime's own size-derivation rule, or the entry
    is untrustworthy regardless of what its offset/length claim.

    hd-full D1: tw/th stay the ART tile's dimensions even for an HD entry
    (the runtime's staleness guard compares them against tilesizx/tilesizy),
    so the sheet size is derived from tw/th SCALED by hdshift. Note that
    scaling by a power of two preserves non-pow2-ness, so the padded-flag
    rule is unaffected by hdshift."""
    masked = bool(flags & 1)
    if hdshift > 2:
        return False
    if tw < 1 or th < 1 or tw > 1024 or th > 1024:
        return False
    if not masked and (tw & (tw - 1)):
        return False
    wantpadded = masked and ((tw & (tw - 1)) != 0 or (th & (th - 1)) != 0)
    if bool(flags & 2) != wantpadded:
        return False
    ew = tw << hdshift
    eh = th << hdshift
    if ew > 1024 or eh > 1024:
        return False
    s = 32
    while s < ew or s < eh:
        s <<= 1
    return (1 << log2size) == s

def parse_msc2(data, fail_closed=False):
    """D1: 32-byte big-endian header. D2: 16-byte index records, sorted by
    (picnum, flags), fileoffset now PAYLOAD-RELATIVE and 2048-aligned.
    D6: magic/version/alignment/bounds violations at the HEADER level
    reject the whole file (mirrors msc_ok=0); a single bad INDEX ENTRY is
    dropped (mirrors the existing two-pass fail-closed load) while its
    siblings survive.

    Ordering matches engine/src/mag16.c's mag16_cache_init() exactly
    (opus review round 3, P2: an earlier version of this function checked
    len(data)<32 BEFORE the magic, disagreeing with the runtime on a
    genuinely valid-but-degenerate 16-byte MSC1 file -- which mag16.c
    deliberately still recognises as v1 and reports as such, not as a
    generic bad header): the v1 magic is checked on whatever prefix is
    present (>=4 bytes) before the full 32-byte length is required."""
    if len(data) < 4:
        raise MscError("file shorter than header")
    if data[0:4] == b"MSC1":
        raise MscError("v1 magic (MSC2 required); regenerate with sheetpack")
    if len(data) < 32:
        raise MscError("file shorter than header")
    if data[0:4] != b"MSC2":
        raise MscError("bad magic")
    version = rbe16(data, 4)
    # hd-full D1: v3 is the same container with a meaningful entry byte 14
    # (hdshift). The Amiga loader accepts v2..v3; a build without HD
    # support refuses v3 outright, which is the fail-closed property.
    if version not in (2, 3):
        raise MscError("bad version %d" % version)
    count = rbe32(data, 8)
    indexoff = rbe32(data, 12)
    payloadoff = rbe32(data, 16)
    payloadbytes = rbe32(data, 20)
    artcrc = rbe32(data, 24)

    if payloadoff % 2048 != 0:
        raise MscError("payloadoffset not 2048-aligned")
    if payloadoff > len(data) or payloadbytes > len(data) - payloadoff:
        raise MscError("payload runs past EOF")
    if indexoff > len(data) or count > (len(data) - indexoff) // 16:
        raise MscError("index runs past EOF")

    entries = []
    dropped = 0
    for i in range(count):
        off = indexoff + i * 16
        e = data[off:off + 16]
        picnum = rbe16(e, 0)
        pal = e[2]
        flags = e[3]
        log2size = e[4]
        mips = e[5]
        tw = rbe16(e, 6)
        th = rbe16(e, 8)
        entoff = rbe32(e, 10)  # payload-relative (D2)
        hdshift = e[14]        # hd-full D1: reserved in v2, 0 there
        chainbytes = sum((1 << (k - 2)) ** 2 * 8
                          for k in range(log2size, log2size - mips, -1)) if mips > 0 else 0
        bad = (log2size < 5 or log2size > 10
               or mips != log2size - 4
               or not msc_geometry_ok(tw, th, flags, log2size, hdshift)
               or entoff % 2048 != 0
               or entoff + chainbytes > payloadbytes)
        if fail_closed and bad:
            dropped += 1
            continue
        entries.append({
            "picnum": picnum, "pal": pal, "flags": flags,
            "masked": bool(flags & 1), "padded": bool(flags & 2),
            "log2size": log2size, "mips": mips, "tw": tw, "th": th,
            "hdshift": hdshift,
            "reloffset": entoff, "offset": payloadoff + entoff,
            "chainbytes": chainbytes,
        })
    return {"version": version, "count": count, "entries": entries, "dropped": dropped,
            "indexoffset": indexoff, "payloadoffset": payloadoff,
            "payloadbytes": payloadbytes, "artcrc": artcrc}

# ---------------------------------------------------------------------------
# Fixture definition -- tiles A, B, C, D (see test_sheetpack.sh header)
# ---------------------------------------------------------------------------
def define_fixture():
    add_quadrant_tile(100, 8, 8, (10, 11, 12, 13))          # A: pow2/pow2, wrap
    add_solid_tile(200, 5, 3, 20)                            # B: non-pow2 both, padded
    add_solid_tile(250, 10, 12, 21)                           # I: masked padded, 2x keeps the 32 floor
    add_column_tile(300, 4, 6, 30, 31)                        # C: w pow2, h non-pow2
    add_quadrant_tile(400, 32, 32, (40, 41, 42, 43))          # H: pow2/pow2, 2x sheet grows (HD case)
    add_solid_tile(500, 47, 48, 50)                           # D: masked mip chain (s=64)
    add_quadrant_tile(600, 128, 128, (60, 61, 62, 63))        # E: unmasked mip chain (s=128, 3 levels)
    add_checker_tile(700, 64, 64, 70, 71)                     # F: genuine 2-colour mip averaging
    add_lone_transparent_tile(800, 64, 64, 55)                # G: masked wrap, ntrans==1 every group

# ---------------------------------------------------------------------------
# HD (2x) fixture -- hd-full decision D1/D4a.
#
# sheetpack --hd <dir> reads one tileNNNN.png per tile, 8-bit colormap,
# non-interlaced, palette entries being Duke PALETTE.DAT values already
# shifted <<2, one tRNS index for transparency. This harness WRITES those
# PNGs itself (stdlib zlib only) and keeps the same 2x index grid in Duke
# index space as the expected model -- so the expected sheet is derived
# from the fixture, never from sheetpack's own ingest code.
#
# Every colour boundary in these HD tiles is placed on a multiple of 4 at
# EVERY mip level, keeping each DXT1 block single-colour, fully
# transparent, or uniform-colour + transparent -- the same losslessness
# precondition the 1x fixture relies on, so the texel comparison below
# stays exact rather than approximate.
# ---------------------------------------------------------------------------
HDTILES = {}  # picnum -> (w2, h2, bytes) column-major, DUKE index space

def add_hd_quadrant(picnum, w2, h2, q):
    data = bytearray(w2 * h2)
    for x in range(w2):
        for y in range(h2):
            qi = (0 if x < w2 // 2 else 1) + (0 if y < h2 // 2 else 2)
            data[x * h2 + y] = q[qi]
    HDTILES[picnum] = (w2, h2, bytes(data))

def add_hd_bands(picnum, w2, h2, bands):
    """bands: list of (y0, y1, duke_index); 255 means transparent."""
    data = bytearray(w2 * h2)
    for x in range(w2):
        for (y0, y1, v) in bands:
            for y in range(y0, y1):
                data[x * h2 + y] = v
    HDTILES[picnum] = (w2, h2, bytes(data))

def define_hd_fixture():
    # A (8x8 pow2): 2x = 16x16, which STILL fits the 32-texel sheet floor,
    # so log2size does NOT grow here -- the runtime's
    # `up = 24 - log2size + hdshift` carries the whole difference. Both the
    # unmasked (wrapped) and masked entries of this tile become HD.
    add_hd_quadrant(100, 16, 16, (140, 141, 142, 143))
    # I (10x12, masked, PADDED): the padded case that does NOT grow --
    # 2x = 20x24, still inside the 32-texel floor, so log2size is 5 both
    # at 1x and at 2x while hdshift is 1. That combination is what makes
    # the runtime's shift, not the sheet size, carry the scale, and the
    # corner-anchored padded layout has to place the 2x content at
    # sheet texel = ART texel << 1 regardless. Sonnet self-review P2: the
    # first version of this fixture had no such tile, so only a synthetic
    # msc_geometry_ok() case covered the arithmetic and nothing exercised
    # the real repack/encode path for it.
    add_hd_bands(250, 20, 24, [(0, 12, 170), (12, 24, 255)])
    # H (32x32 pow2): 2x = 64x64, sheet 32 -> 64, i.e. log2size + 1. The
    # ordinary unmasked-pow2 HD case, with a real mip step.
    add_hd_quadrant(400, 64, 64, (150, 151, 152, 153))
    # D (47x48, masked, PADDED, no unmasked entry because 47 is not a
    # power of two): 2x = 94x96, sheet 64 -> 128. THIS is the entry
    # hd-full PR 1 adds -- before it, masked entries were forced to 1x and
    # non-pow2 widths were not even ingested. The middle band is
    # transparent so the padded layout is checked against real in-tile
    # transparency, not only against sheetpack's own edge padding.
    add_hd_bands(500, 94, 96, [(0, 32, 160), (32, 64, 255), (64, 96, 161)])

# PNG bit depth to write each HD fixture tile at. The real upscale pack is
# NOT uniformly 8-bit: 119 of its 2781 tiles are 4-bit and 5 are 1-bit
# (whichever ones happen to use <= 16 / <= 2 colours), and every one of
# those was being dropped by the reader. Cover 1/2/4/8 here so a
# regression in the sub-byte unpacking is caught by the same byte-exact
# texel comparison as everything else.
HD_PNG_BITDEPTH = {100: 4, 250: 1, 400: 8, 500: 2}
# Tiles whose transparent pixels are split across TWO alpha-0 tRNS entries
# (Opus review round 2, P1: 382 of the real pack's tiles are like this, and
# honouring only the first entry left the rest opaque).
HD_PNG_SPLIT_TRNS = {500}

# Hand-derived (log2size, mips) goldens for the tiles above, at 1x and at
# 2x -- computed here from the size rule by hand (s starts at 32 and
# doubles until it covers both dimensions; mips = log2size - 4), NOT by
# calling the model, so a bug in expected_levels() cannot hide a bug in
# sheetpack by agreeing with it.
#   100: 1x 8x8   -> s=32  (5,1);  2x 16x16 -> s=32  (5,1)
#   250: 1x 10x12 -> s=32  (5,1);  2x 20x24 -> s=32  (5,1)
#   400: 1x 32x32 -> s=32  (5,1);  2x 64x64 -> s=64  (6,2)
#   500: 1x 47x48 -> s=64  (6,2);  2x 94x96 -> s=128 (7,3)
HD_GEOM_1X = {100: (5, 1), 250: (5, 1), 400: (5, 1), 500: (6, 2)}
HD_GEOM_2X = {100: (5, 1), 250: (5, 1), 400: (6, 2), 500: (7, 3)}

def png_chunk(typ, data):
    return u32be(len(data)) + typ + data + u32be(zlib.crc32(typ + data) & 0xFFFFFFFF)

def write_hd_png(path, w2, h2, tile, bitdepth=8, split_transparent=False):
    """Write `tile` (column-major Duke indices) as a colormap PNG.

    The PNG's own palette is built from the Duke indices actually used:
    PLTE holds each one's PALETTE.DAT value <<2 (what the real upscale
    pack stores), and tRNS marks the entry standing in for Duke index 255
    as fully transparent. sheetpack must map that back to exactly the Duke
    indices this fixture started from.

    bitdepth 1/2/4 pack several samples per byte, MSB first, each scanline
    padded to a whole byte (PNG spec 7.2) -- the form 124 tiles of the real
    upscale pack are stored in.

    split_transparent puts the tile's Duke-255 pixels on TWO different PNG
    palette entries, both with tRNS alpha 0 but different RGB. 382 of the
    pack's 2781 tiles are stored that way (up to 32 alpha-0 entries), and
    a reader that honours only the first one turns the rest into opaque
    pixels of whatever RGB they carry."""
    used = sorted(set(tile))
    duke_of_png = list(used)
    png_of_duke = {d: i for i, d in enumerate(used)}
    alt_transparent = None
    if split_transparent:
        assert 255 in png_of_duke, "%s: split_transparent needs transparent pixels" % path
        alt_transparent = len(duke_of_png)
        duke_of_png = duke_of_png + [255]
    assert len(duke_of_png) <= (1 << bitdepth), \
        "%s: %d palette entries do not fit bit depth %d" % (
            path, len(duke_of_png), bitdepth)
    plte = bytearray()
    trns = bytearray()
    for i, d in enumerate(duke_of_png):
        if d == 255:
            # Distinct RGB per transparent entry: magenta for the first,
            # a dark grey for the second. If the second were treated as
            # opaque it would decode to that grey, not to transparent.
            plte += bytes([252, 0, 252] if i != alt_transparent else [32, 28, 24])
            trns.append(0)
        else:
            plte += bytes([PAL8[d * 3 + 0], PAL8[d * 3 + 1], PAL8[d * 3 + 2]])
            trns.append(255)

    def png_index(x, y):
        d = tile[x * h2 + y]
        if d == 255 and alt_transparent is not None and (y & 1):
            return alt_transparent     # alternate rows use the second entry
        return png_of_duke[d]

    rows = bytearray()
    for y in range(h2):
        rows.append(0)                      # filter type 0 (None)
        if bitdepth == 8:
            for x in range(w2):
                rows.append(png_index(x, y))
        else:
            per = 8 // bitdepth
            acc = 0
            n = 0
            for x in range(w2):
                acc = (acc << bitdepth) | png_index(x, y)
                n += 1
                if n == per:
                    rows.append(acc); acc = 0; n = 0
            if n:                            # pad the last partial byte
                rows.append(acc << ((per - n) * bitdepth))
    ihdr = u32be(w2) + u32be(h2) + bytes([bitdepth, 3, 0, 0, 0])
    out = (b"\x89PNG\r\n\x1a\n"
           + png_chunk(b"IHDR", ihdr)
           + png_chunk(b"PLTE", bytes(plte))
           + png_chunk(b"tRNS", bytes(trns))
           + png_chunk(b"IDAT", zlib.compress(bytes(rows), 9))
           + png_chunk(b"IEND", b""))
    with open(path, "wb") as f:
        f.write(out)

def expected_entries():
    """(picnum, masked) -> True if sheetpack must emit this entry."""
    out = {}
    for p, (w, h, _) in TILES.items():
        if (w & (w - 1)) == 0:
            out[(p, 0)] = True
        out[(p, 1)] = True
    return out

# ---------------------------------------------------------------------------
# Driver
# ---------------------------------------------------------------------------
def verify_msc(data, label, expected_artcrc, hd=False):
    parsed = parse_msc2(data)
    # hd-full D1: the magic version is 3 if and only if the package really
    # carries an HD entry -- that is what makes a non-HD binary refuse an
    # HD package outright instead of misreading byte 14.
    want_version = 3 if hd else 2
    assert parsed["version"] == want_version, "%s: header version %d != %d" % (
        label, parsed["version"], want_version)
    anyhd = any(e["hdshift"] != 0 for e in parsed["entries"])
    assert anyhd == hd, "%s: version %d but anyhd=%s" % (label, parsed["version"], anyhd)
    assert parsed["artcrc"] == expected_artcrc, "%s: artcrc %08x != expected %08x" % (
        label, parsed["artcrc"], expected_artcrc)

    exp = expected_entries()
    got = {(e["picnum"], 1 if e["masked"] else 0): e for e in parsed["entries"]}
    assert set(got.keys()) == set(exp.keys()), \
        "%s: entry set mismatch: got=%s expected=%s" % (label, sorted(got), sorted(exp))

    # D1/D2 (opus review round 3, P2: previously unverified -- a
    # duplicated index record was invisible here, since `got`'s dict
    # comprehension silently collapses two records sharing a
    # (picnum,masked) key into one, and only the resulting KEY SET was
    # ever compared): a dict comprehension can only lose entries, never
    # gain them, so a strict count match rules out duplicates entirely.
    assert len(got) == len(parsed["entries"]), \
        "%s: index contains a duplicate (picnum,masked) record (%d records, %d unique)" % (
            label, len(parsed["entries"]), len(got))
    assert parsed["indexoffset"] == 32, \
        "%s: indexoffset %d != 32 (decision D1)" % (label, parsed["indexoffset"])

    # index sorted by (picnum, flags)
    keys = [(e["picnum"], e["flags"]) for e in parsed["entries"]]
    assert keys == sorted(keys), "%s: index not sorted by (picnum, flags)" % label

    # D2: alignment gaps are zero-filled, not left as garbage/sparse holes
    # (opus review round 3, P2: previously unverified -- poisoning every
    # gap byte with 0xAA left this function green). parsed["entries"] is
    # in file/index order here (fail_closed=False, nothing dropped),
    # which the writer also uses as payload layout order, so a single
    # linear walk covers every gap: index-end -> payloadoffset, and
    # between each entry's chain end and the next entry's aligned start.
    gap_start = parsed["indexoffset"] + parsed["count"] * 16
    assert all(b == 0 for b in data[gap_start:parsed["payloadoffset"]]), \
        "%s: index-to-payload padding is not all zero" % label
    prevend = 0  # payload-relative running position
    for e in parsed["entries"]:
        gaplo = parsed["payloadoffset"] + prevend
        gaphi = parsed["payloadoffset"] + e["reloffset"]
        assert all(b == 0 for b in data[gaplo:gaphi]), \
            "%s: inter-entry padding before picnum %d masked=%d is not all zero" % (
                label, e["picnum"], e["masked"])
        prevend = e["reloffset"] + e["chainbytes"]

    maxend = 0
    for (picnum, masked), e in got.items():
        assert e["pal"] == 0, "%s: picnum %d masked=%d pal %d != 0 (pal!=0 is a later PR)" % (
            label, picnum, masked, e["pal"])
        assert e["reloffset"] % 2048 == 0, \
            "%s: picnum %d masked=%d payload offset %d not 2048-aligned" % (
                label, picnum, masked, e["reloffset"])
        w, h, tile = TILES[picnum]

        # hd-full D1. An entry is HD iff this run supplied 2x art for its
        # picnum -- masked and unmasked entries alike (before this change
        # masked entries were forced to 1x and non-pow2 widths were never
        # ingested at all, which is why every enemy sprite stayed 1x).
        want_hdshift = 1 if (hd and picnum in HDTILES) else 0
        assert e["hdshift"] == want_hdshift, \
            "%s: picnum %d masked=%d hdshift %d != %d" % (
                label, picnum, masked, e["hdshift"], want_hdshift)
        if want_hdshift:
            sw, sh, src = HDTILES[picnum]
            assert (sw, sh) == (w * 2, h * 2), \
                "%s: picnum %d HD fixture is %dx%d, not exactly 2x %dx%d" % (
                    label, picnum, sw, sh, w, h)
        else:
            sw, sh, src = w, h, tile

        levels, log2s, mips, padded = expected_levels(src, sw, sh, masked)

        # Hand-derived goldens (HD_GEOM_1X/2X), checked before the model's
        # own derivation is trusted for these tiles.
        golden = (HD_GEOM_2X if want_hdshift else HD_GEOM_1X).get(picnum)
        if golden is not None:
            assert (log2s, mips) == golden, \
                "%s: model disagrees with the hand-derived golden for picnum %d " \
                "(%s != %s)" % (label, picnum, (log2s, mips), golden)

        assert e["log2size"] == log2s, "%s: picnum %d masked=%d log2size %d != %d" % (
            label, picnum, masked, e["log2size"], log2s)
        assert e["mips"] == mips, "%s: picnum %d masked=%d mips %d != %d" % (
            label, picnum, masked, e["mips"], mips)
        assert e["padded"] == padded, "%s: picnum %d masked=%d padded flag wrong" % (label, picnum, masked)
        # The padded flag is derived from the ART dimensions on the runtime
        # side (msc_geometry_ok reads tw/th, which stay ART units); assert
        # both derivations agree, HD or not.
        assert padded == (masked and ((w & (w - 1)) != 0 or (h & (h - 1)) != 0)), \
            "%s: picnum %d masked=%d padded disagrees with the ART-unit rule" % (
                label, picnum, masked)
        # tw/th are ART units even for an HD entry -- the runtime's
        # staleness guard compares them against tilesizx/tilesizy.
        assert (e["tw"], e["th"]) == (w, h), "%s: picnum %d tw/th wrong" % (label, picnum)

        off = e["offset"]
        for li, lvl_grid in enumerate(levels):
            size = 1 << (log2s - li)
            expected_rgb = grid_to_rgb565(lvl_grid, masked)
            actual_rgb, off = decode_chain_level(data, off, size)
            assert actual_rgb == expected_rgb, \
                "%s: picnum %d masked=%d level %d (size %d) pixel mismatch" % (
                    label, picnum, masked, li, size)
        assert off == e["offset"] + e["chainbytes"], "%s: chain length mismatch picnum %d" % (label, picnum)
        maxend = max(maxend, e["reloffset"] + e["chainbytes"])

    # Real-data quality obligation, exercised here on the fixture too: the
    # last chain must end exactly at payloadbytes -- no dangling slack the
    # writer forgot to account for.
    assert maxend == parsed["payloadbytes"], \
        "%s: last chain does not end exactly at payloadbytes (%d != %d)" % (
            label, maxend, parsed["payloadbytes"])

    if hd:
        nhd = sum(1 for e in parsed["entries"] if e["hdshift"])
        assert nhd == sum(1 for (p, _m) in got if p in HDTILES), \
            "%s: %d HD entries, expected one per (picnum,masked) of the HD fixture" % (label, nhd)
        print("  %s: %d entries verified (%d of them HD 2x: v3 magic, hdshift byte, "
              "scaled sheet geometry, exact 2x texel decode)" % (label, len(got), nhd))
    else:
        print("  %s: %d entries verified (levels + mip transparency rule, artcrc, tight packing)" %
              (label, len(got)))

def corruption_tests(good_bytes, expected_artcrc):
    indexoff = rbe32(good_bytes, 12)
    payloadoff = rbe32(good_bytes, 16)
    payloadbytes = rbe32(good_bytes, 20)

    # -- entry-level fail-closed rules, carried over from MSC1 (D2: the
    # index record layout and its geometry rules are unchanged) --

    # Isolated from the mips-consistency rule (opus review round 3, P2:
    # leaving mips at the entry's ORIGINAL value here means BOTH the
    # range check and the mips check reject this corruption, so the test
    # cannot tell which one is actually doing the work -- a broken/
    # deleted range check would still show "1 dropped"). mips=16 DOES
    # satisfy "mips == log2size-4" for the corrupted log2size=20, so only
    # the range check can be rejecting this.
    corrupt = bytearray(good_bytes)
    corrupt[indexoff + 4] = 20  # log2size out of 5..10
    corrupt[indexoff + 5] = 16  # mips = log2size-4 for the CORRUPTED log2size
    parsed_ok = parse_msc2(bytes(good_bytes), fail_closed=False)
    parsed_fc = parse_msc2(bytes(corrupt), fail_closed=True)
    assert parsed_fc["dropped"] == 1, "bad-log2size test: expected exactly one dropped entry"
    assert len(parsed_fc["entries"]) == len(parsed_ok["entries"]) - 1
    print("  corruption: out-of-range log2size drops exactly 1 entry (fail-closed OK)")

    corrupt = bytearray(good_bytes)
    corrupt[indexoff + 5] = 0  # mips, must equal log2size-4
    parsed_fc = parse_msc2(bytes(corrupt), fail_closed=True)
    assert parsed_fc["dropped"] == 1, "bad-mips test: expected exactly one dropped entry"
    print("  corruption: mips != log2size-4 drops exactly 1 entry (fail-closed OK)")

    corrupt = bytearray(good_bytes)
    corrupt[indexoff + 6] = 0x04; corrupt[indexoff + 7] = 0x00  # tw = 1024
    corrupt[indexoff + 8] = 0x04; corrupt[indexoff + 9] = 0x00  # th = 1024
    parsed_fc = parse_msc2(bytes(corrupt), fail_closed=True)
    assert parsed_fc["dropped"] == 1, "bad-tw/geometry test: expected exactly one dropped entry"
    print("  corruption: tw/th disagreeing with log2size drops exactly 1 entry (fail-closed OK)")

    corrupt = bytearray(good_bytes)
    corrupt[indexoff + 6] = 0; corrupt[indexoff + 7] = 0  # tw = 0
    corrupt[indexoff + 8] = 0; corrupt[indexoff + 9] = 0  # th = 0
    parsed_fc = parse_msc2(bytes(corrupt), fail_closed=True)
    assert parsed_fc["dropped"] == 1, "tw=th=0 test: expected exactly one dropped entry"
    print("  corruption: tw=th=0 drops exactly 1 entry (fail-closed OK)")

    corrupt = bytearray(good_bytes)
    corrupt[indexoff + 3] = 2  # flags = PADDED, MASKED clear
    parsed_fc = parse_msc2(bytes(corrupt), fail_closed=True)
    assert parsed_fc["dropped"] == 1, "padded-without-masked test: expected exactly one dropped entry"
    print("  corruption: PADDED without MASKED drops exactly 1 entry (fail-closed OK)")

    corrupt = bytearray(good_bytes)
    corrupt[indexoff + 6] = 0; corrupt[indexoff + 7] = 9  # tw = 9, non-pow2
    parsed_fc = parse_msc2(bytes(corrupt), fail_closed=True)
    assert parsed_fc["dropped"] == 1, "unmasked-non-pow2-width test: expected exactly one dropped entry"
    print("  corruption: unmasked non-pow2 width drops exactly 1 entry (fail-closed OK)")

    # -- new MSC2 container rules (D1-D3, tasks/plan-msc2.md section 4) --

    corrupt = bytearray(good_bytes)
    corrupt[0:4] = b"XSC2"
    try:
        parse_msc2(bytes(corrupt), fail_closed=True)
        raise AssertionError("bad-magic file was not rejected")
    except MscError:
        print("  corruption: bad magic rejected outright (fail-closed OK)")

    corrupt = bytearray(good_bytes)
    corrupt[0:4] = b"MSC1"
    corrupt[4] = 0; corrupt[5] = 1  # version 1, as a genuine v1 file would have
    try:
        parse_msc2(bytes(corrupt), fail_closed=True)
        raise AssertionError("v1-magic file was not rejected")
    except MscError:
        print("  corruption: v1 magic (MSC1) rejected outright (fail-closed OK)")

    # A genuinely short (16-byte, 0-entry) MSC1 file -- the exact case
    # commit 6a36dff fixed in engine/src/mag16.c: shorter than the
    # 32-byte MSC2 header, so it must still get the v1-specific message,
    # not fall through to a generic "too short" rejection (opus review
    # round 3, P2: this ordering was previously untested; parse_msc2's
    # len(data)<4 check above, now checked BEFORE len(data)<32, is what
    # makes this pass).
    short_v1 = b"MSC1" + u16be(1) + u16be(0) + u32be(0) + u32be(16)
    assert len(short_v1) == 16, "short-v1 fixture must be exactly 16 bytes"
    try:
        parse_msc2(short_v1, fail_closed=True)
        raise AssertionError("short v1 file was not rejected")
    except MscError as exc:
        assert "v1" in str(exc), \
            "short v1 file was rejected for the wrong reason: %s" % exc
        print("  corruption: short (16-byte) v1 file gets the v1 message, not a generic one (OK)")

    # Isolated from the payload-past-EOF rule (opus review round 3, P2:
    # payloadoff+4 also pushes payloadoff+payloadbytes past len(data),
    # since the writer packs payloadoff+payloadbytes == filesize exactly
    # -- so a deleted/broken alignment check would still show this
    # rejected, for the wrong reason). Decreasing instead of increasing
    # keeps payloadoff+payloadbytes comfortably <= len(data), so only the
    # %2048 check can be rejecting this.
    corrupt = bytearray(good_bytes)
    corrupt[16:20] = u32be(payloadoff - 4)  # break 2048 alignment, stay within EOF
    try:
        parse_msc2(bytes(corrupt), fail_closed=True)
        raise AssertionError("unaligned payloadoffset was not rejected")
    except MscError:
        print("  corruption: unaligned payloadoffset rejected outright (fail-closed OK)")

    corrupt = bytearray(good_bytes)
    orig_off = rbe32(good_bytes, indexoff + 10)
    corrupt[indexoff + 10:indexoff + 14] = u32be(orig_off + 4)  # break 2048 alignment
    parsed_fc = parse_msc2(bytes(corrupt), fail_closed=True)
    assert parsed_fc["dropped"] == 1, "unaligned entry offset: expected exactly one dropped entry"
    print("  corruption: unaligned entry offset drops exactly 1 entry (fail-closed OK)")

    # Isolated from a trivial "offset alone is out of range" case (opus
    # review round 3, P2: the previous 1 MiB offset put `entoff` itself
    # far past payloadbytes, so the test never actually exercised the
    # "+chainbytes" arithmetic -- a check that only compared `entoff` to
    # `payloadbytes` and ignored chainbytes entirely would have passed
    # this test too, which is exactly the arena-overrun shape D6 exists
    # to prevent). Pick tile 600 unmasked (the largest chain in this
    # fixture, chainbytes > 2048) and move it to the LAST 2048-aligned
    # position still < payloadbytes: offset alone is in range, but
    # offset+chainbytes is not.
    good_parsed = parse_msc2(bytes(good_bytes), fail_closed=False)
    big_entry = [e for e in good_parsed["entries"] if e["picnum"] == 600 and not e["masked"]][0]
    assert big_entry["chainbytes"] > 2048, \
        "test fixture assumption broken: tile 600 unmasked chainbytes too small to isolate this rule"
    big_idx = good_parsed["entries"].index(big_entry)
    big_rec_off = indexoff + big_idx * 16
    new_off = ((payloadbytes - 1) // 2048) * 2048  # largest 2048-aligned value < payloadbytes
    assert new_off < payloadbytes and new_off + big_entry["chainbytes"] > payloadbytes, \
        "test construction failed to isolate offset+chainbytes>payloadbytes"
    corrupt = bytearray(good_bytes)
    corrupt[big_rec_off + 10:big_rec_off + 14] = u32be(new_off)
    parsed_fc = parse_msc2(bytes(corrupt), fail_closed=True)
    assert parsed_fc["dropped"] == 1, \
        "offset+chainbytes>payloadbytes test: expected exactly one dropped entry"
    print("  corruption: entry offset+chainbytes beyond payloadbytes drops exactly 1 entry (fail-closed OK)")

    # Companion case, restored after round 3 accidentally dropped it while
    # fixing the test above (round 4 review, P2): `offset` ITSELF (still
    # 2048-aligned) wildly exceeds payloadbytes, isolating the
    # `payloadbytes < offset` underflow guard specifically -- without it,
    # unsigned `payloadbytes - offset` wraps to a huge value that is never
    # `< chainbytes`, so a corrupt/hostile offset would be wrongly
    # accepted (engine/src/msc_validate.h; the C-level isolation lives in
    # tools/msc_validate_host.c, mutation-proven there). This Python
    # mirror can't itself detect an unsigned-wraparound bug (Python ints
    # don't wrap), so its only job is to keep this specific corruption
    # shape from silently losing coverage again in a future rewrite.
    corrupt = bytearray(good_bytes)
    corrupt[indexoff + 10:indexoff + 14] = u32be(0x40000000)  # 1 GiB, 2048-aligned, far past payloadbytes
    parsed_fc = parse_msc2(bytes(corrupt), fail_closed=True)
    assert parsed_fc["dropped"] == 1, \
        "offset-far-beyond-payloadbytes test: expected exactly one dropped entry"
    print("  corruption: entry offset alone (aligned) far beyond payloadbytes drops exactly 1 entry (fail-closed OK)")

    # Scope of this test, stated precisely (opus review round 2, P2: an
    # earlier version of this comment overclaimed what it proves): the
    # runtime's artcrc COMPARISON (mag16.c: mag16_artcrc() != header
    # artcrc -> whole cache disabled) cannot be exercised from this
    # Python-only harness -- there is no compiled mag16.c to run. What
    # this DOES prove, together with verify_msc()'s
    # "parsed['artcrc'] == expected_artcrc" assertion on the GOOD file
    # above: a corrupted artcrc field is distinguishable from the
    # independently-recomputed correct value, i.e. the field is real
    # data the comparison could act on, not a no-op constant. The actual
    # cross-implementation agreement this exists to protect (tool vs.
    # runtime, byte for byte) is now a STRUCTURAL guarantee instead of a
    # tested one: engine/src/msc_crc.h holds the CRC32 engine and the
    # per-tile serialization ONCE, included verbatim by both
    # tools/sheetpack.c and engine/src/mag16.c, so there is only one
    # implementation to get right, not two hand-typed copies that could
    # silently drift apart (which is exactly how the round-1 P1 bug
    # happened -- not this file's algorithm, but WHEN mag16.c sampled the
    # arrays it fed to that algorithm).
    corrupt = bytearray(good_bytes)
    corrupt[24:28] = u32be(rbe32(good_bytes, 24) ^ 0xFFFFFFFF)
    parsed = parse_msc2(bytes(corrupt), fail_closed=True)
    assert parsed["artcrc"] != expected_artcrc, \
        "artcrc mutation test: mutated value equals the expected one (test is not exercising anything)"
    print("  corruption: artcrc mismatch detectable (runtime disables the cache wholesale on this)")

    trunc = good_bytes[:payloadoff + payloadbytes - 64]
    try:
        parse_msc2(trunc, fail_closed=True)
        raise AssertionError("truncated payload was not rejected")
    except MscError:
        print("  corruption: truncated payload rejected outright (fail-closed OK)")

    def record_offset(picnum, masked):
        p = parse_msc2(bytes(good_bytes), fail_closed=False)
        for i, e in enumerate(p["entries"]):
            if e["picnum"] == picnum and e["masked"] == bool(masked):
                return indexoff + i * 16
        raise AssertionError("no index record for picnum %d masked=%d" % (picnum, masked))

    # hd-full D1: byte 14 (hdshift) is real, load-bearing data, not a
    # reserved byte the loader ignores. Setting it on an entry that was
    # packed at 1x makes log2size disagree with the SCALED dimensions, so
    # the entry must be dropped -- which is exactly what protects a
    # runtime from serving a 1x sheet through an HD (halved) UV shift.
    # Picnum 400 unmasked is 32x32 ART: 1x sheet 32 (log2size 5), 2x sheet
    # 64 (log2size 6), so hdshift alone changes the verdict.
    rec = record_offset(400, 0)
    assert rbe16(good_bytes, rec + 6) == 32 and good_bytes[rec + 4] == 5, \
        "hdshift corruption test assumes picnum 400 unmasked is 32x32 with log2size 5"
    corrupt = bytearray(good_bytes)
    corrupt[rec + 14] = 1
    parsed_fc = parse_msc2(bytes(corrupt), fail_closed=True)
    assert parsed_fc["dropped"] == 1, "hdshift-on-a-1x-entry: expected exactly one dropped entry"
    print("  corruption: hdshift=1 on a 1x entry drops exactly 1 entry (fail-closed OK)")

    # hdshift out of range (>2), isolated from the scaled-geometry rule the
    # case above exercises: picnum 100 unmasked is 8x8 ART, so at hdshift=3
    # the packed sheet would be 64 -- set log2size/mips to match that, and
    # every rule except `hdshift > 2` is satisfied.
    rec = record_offset(100, 0)
    assert rbe16(good_bytes, rec + 6) == 8 and rbe16(good_bytes, rec + 8) == 8, \
        "hdshift-range test assumes picnum 100 unmasked is the 8x8 tile"
    corrupt = bytearray(good_bytes)
    corrupt[rec + 14] = 3
    corrupt[rec + 4] = 6   # log2size 6 == 8<<3 = 64, self-consistent
    corrupt[rec + 5] = 2   # mips = log2size - 4
    parsed_fc = parse_msc2(bytes(corrupt), fail_closed=True)
    assert parsed_fc["dropped"] == 1, "hdshift>2 test: expected exactly one dropped entry"
    print("  corruption: hdshift=3 (out of the 1x/2x/4x range) drops exactly 1 entry (fail-closed OK)")

# ---------------------------------------------------------------------------
# duke3d.hdt -- the CPU-side sidecar (hd-full decision D11)
#
# An INDEPENDENT model: this reads the container by its documented layout
# alone (engine/src/hdart.h's comment), never sheetpack.c's writer. The
# expected payload is HDTILES, the same column-major bytes this file
# generated the source PNGs from -- so a transpose, an off-by-one stride or
# a wrong palette mapping anywhere between the PNG writer and the sidecar
# writer shows up as a byte difference here.
# ---------------------------------------------------------------------------
def verify_hdt(path, expected_artcrc):
    with open(path, "rb") as f:
        data = f.read()
    assert data[:4] == b"HDT1", "hdt: magic %r" % data[:4]
    version = rbe16(data, 4)
    reserved = rbe16(data, 6)
    count = rbe32(data, 8)
    payloadbytes = rbe32(data, 12)
    artcrc = rbe32(data, 16)
    assert version == 1, "hdt: version %d != 1" % version
    assert reserved == 0, "hdt: header reserved %d != 0" % reserved
    assert artcrc == expected_artcrc, \
        "hdt: artcrc %08x != expected %08x (a sidecar that does not match the " \
        "running ART must be refusable)" % (artcrc, expected_artcrc)

    # The sidecar's coverage IS the package's HD coverage (one acceptance
    # rule, decision D11): exactly the tiles --hd ingested.
    want = sorted(HDTILES.keys())
    assert count == len(want), "hdt: count %d != %d" % (count, len(want))

    idxoff = 20
    payoff = idxoff + count * 8
    assert len(data) == payoff + payloadbytes, \
        "hdt: file is %d bytes, header implies %d" % (len(data), payoff + payloadbytes)

    expect_off = 0
    lastpic = -1
    for i, picnum in enumerate(want):
        e = idxoff + i * 8
        gotpic = rbe16(data, e)
        gotres = rbe16(data, e + 2)
        gotoff = rbe32(data, e + 4)
        assert gotpic == picnum, "hdt: entry %d picnum %d != %d" % (i, gotpic, picnum)
        assert gotpic > lastpic, "hdt: index is not strictly ascending at entry %d" % i
        lastpic = gotpic
        assert gotres == 0, "hdt: entry %d reserved %d != 0" % (i, gotres)
        assert gotoff == expect_off, \
            "hdt: entry %d offset %d != %d (entries must be tightly packed in " \
            "index order)" % (i, gotoff, expect_off)

        # Dimensions are IMPLIED by ART -- 2*tilesizx by 2*tilesizy -- which
        # is what makes a geometry mismatch a whole-file error the runtime
        # can detect instead of a per-entry guess.
        aw, ah, _ = TILES[picnum]
        w2, h2, tile = HDTILES[picnum]
        assert (w2, h2) == (aw * 2, ah * 2), \
            "hdt fixture %d: HD source is %dx%d, ART is %dx%d" % (picnum, w2, h2, aw, ah)
        n = w2 * h2
        got = data[payoff + gotoff: payoff + gotoff + n]
        assert len(got) == n, "hdt: entry %d payload truncated" % picnum
        if got != tile:
            bad = next(k for k in range(n) if got[k] != tile[k])
            raise AssertionError(
                "hdt: picnum %d payload differs at byte %d (column %d, row %d): "
                "%d != %d -- column-major storage or the palette mapping is wrong"
                % (picnum, bad, bad // h2, bad % h2, got[bad], tile[bad]))
        expect_off += n

    assert expect_off == payloadbytes, \
        "hdt: payloadbytes %d, entries account for %d" % (payloadbytes, expect_off)
    print("  hdt: %d tiles, %d payload bytes, artcrc %08x, every 2x texel exact (OK)"
          % (count, payloadbytes, artcrc))


def main():
    workdir = sys.argv[1]
    mode = sys.argv[2] if len(sys.argv) > 2 else "dir"

    crc32_golden_checked()
    expected_a, expected_b = golden_self_test_checked()
    print("  golden self-test: CRC32 check value + cases (a)/(b)/(c) hand math OK")

    define_fixture()
    define_hd_fixture()
    expected_artcrc = compute_expected_artcrc()

    if mode == "hd":
        with open(os.path.join(workdir, "duke3d.msc"), "rb") as f:
            data = f.read()
        verify_msc(data, "hd-mode", expected_artcrc, hd=True)
    elif mode == "hdt":
        verify_hdt(os.path.join(workdir, "duke3d.hdt"), expected_artcrc)
    elif mode == "genfixture-hd":
        os.makedirs(workdir, exist_ok=True)
        for picnum, (w2, h2, tile) in sorted(HDTILES.items()):
            write_hd_png(os.path.join(workdir, "tile%04d.png" % picnum), w2, h2, tile,
                         HD_PNG_BITDEPTH[picnum],
                         picnum in HD_PNG_SPLIT_TRNS)
    elif mode == "genfixture-hdbig":
        # Opus review round 3, P2. hd_load_dir's 1024 ceiling is the SOLE
        # guard against a tile whose 2x sheet would need log2size 11:
        # build_chain has no assertion of its own, and msc_entry_ok then
        # rejects the entry outright at load, so the tile loses even its
        # 1x sheet while its dead payload still ships. Nothing in the main
        # fixture could fail if the ceiling were deleted -- every HD tile
        # there is tiny -- so this stands alone in its own tiny ART set
        # (a 1024-texel sheet's full mip chain is far too slow to push
        # through the Python model, and it does not need to be).
        TILES.clear()
        add_solid_tile(5, 640, 8, 20)          # 2x = 1280 > 1024
        os.makedirs(workdir, exist_ok=True)
        os.makedirs(os.path.join(workdir, "hd"), exist_ok=True)
        with open(os.path.join(workdir, "PALETTE.DAT"), "wb") as f:
            f.write(build_palette_dat())
        with open(os.path.join(workdir, "TILES000.ART"), "wb") as f:
            f.write(build_art_file())
        # A perfectly valid, exactly-2x PNG for it: the ONLY thing that
        # may reject this tile is the ceiling.
        write_hd_png(os.path.join(workdir, "hd", "tile0005.png"),
                     1280, 16, bytes([20]) * (1280 * 16), 8)
    elif mode == "verify-hdbig":
        with open(os.path.join(workdir, "duke3d.msc"), "rb") as f:
            data = f.read()
        # Index-only check: the package must still be v2 (no HD entry at
        # all) and picnum 5's masked entry must be the ordinary 1x one,
        # log2size 10 -- not the log2size 11 an un-capped 2x would need.
        assert data[0:4] == b"MSC2", "hdbig: bad magic"
        assert rbe16(data, 4) == 2, "hdbig: version %d, want 2 (no HD entry)" % rbe16(data, 4)
        count = rbe32(data, 8)
        ioff = rbe32(data, 12)
        seen = 0
        for i in range(count):
            e = data[ioff + i * 16:ioff + i * 16 + 16]
            if rbe16(e, 0) != 5:
                continue
            seen += 1
            assert e[14] == 0, "hdbig: picnum 5 got hdshift %d" % e[14]
            assert e[4] == 10, "hdbig: picnum 5 log2size %d, want 10" % e[4]
            assert (rbe16(e, 6), rbe16(e, 8)) == (640, 8), "hdbig: picnum 5 tw/th wrong"
        assert seen == 1, "hdbig: expected exactly 1 entry for picnum 5, got %d" % seen
        print("  --hd: a tile whose 2x sheet would exceed Maggie's 1024 ceiling "
              "stays 1x and the package stays v2 (OK)")
    elif mode == "genfixture-hdbad":
        # Opus review round 1, P2: the exact-2x dimension check in
        # hd_load_dir is memory-safety-critical -- push_entry sizes the
        # source from the ART tile, so a wrongly-sized hd_tile makes
        # repack_base over-read the heap -- and nothing could fail if it
        # were deleted, because every good fixture is exactly 2x. This
        # writes a tile whose PNG is a valid colormap image of the WRONG
        # size (picnum 100 is 8x8 ART, so 2x is 16x16; 16x20 is not).
        os.makedirs(workdir, exist_ok=True)
        w2, h2 = 16, 20
        tile = bytes([140] * (w2 * h2))
        write_hd_png(os.path.join(workdir, "tile0100.png"), w2, h2, tile, 8)
    elif mode == "dir":
        with open(os.path.join(workdir, "duke3d.msc"), "rb") as f:
            data = f.read()
        verify_msc(data, "directory-mode", expected_artcrc)
        corruption_tests(data, expected_artcrc)
    elif mode == "grp":
        with open(os.path.join(workdir, "duke3d.msc"), "rb") as f:
            data = f.read()
        verify_msc(data, "GRP-mode", expected_artcrc)
    elif mode == "genfixture-dir":
        os.makedirs(workdir, exist_ok=True)
        with open(os.path.join(workdir, "PALETTE.DAT"), "wb") as f:
            f.write(build_palette_dat())
        with open(os.path.join(workdir, "TILES000.ART"), "wb") as f:
            f.write(build_art_file())
    elif mode == "genfixture-grp":
        grpdata = build_grp([("PALETTE.DAT", build_palette_dat()),
                              ("TILES000.ART", build_art_file())])
        with open(workdir, "wb") as f:
            f.write(grpdata)
    elif mode == "genfixture-manifest":
        # D5 (opus review round 5): a GRP embedding one map that
        # references picnum 900, plus a LOOSE, DIFFERENT-CASE override
        # of that same map referencing picnum 901 instead -- proves the
        # loose file wins (override, not additive) and that the match is
        # case-INSENSITIVE (the round-5 bug: an exact-name fopen() probe
        # missed a same-name-different-case loose file on a case-
        # sensitive filesystem, so both the stale GRP copy and the loose
        # override got counted).
        os.makedirs(workdir, exist_ok=True)
        grpdata = build_grp([("PALETTE.DAT", build_palette_dat()),
                              ("TILES000.ART", build_art_file()),
                              ("OVERRIDE.MAP", build_map_v7(900, 900))])
        with open(os.path.join(workdir, "embed.grp"), "wb") as f:
            f.write(grpdata)
        with open(os.path.join(workdir, "override.map"), "wb") as f:
            f.write(build_map_v7(901, 901))
    elif mode == "verify-manifest":
        with open(os.path.join(workdir, "out.txt")) as f:
            text = f.read()
        assert "  901 x2" in text, \
            "manifest: loose override's picnum (901) missing or wrong count:\n%s" % text
        assert "  900" not in text, \
            "manifest: stale GRP copy's picnum (900) present -- override did not win:\n%s" % text
        assert "pal 0: 1 distinct picnums" in text, \
            "manifest: expected exactly 1 distinct picnum (override, not additive):\n%s" % text
        print("  manifest: GRP/loose override is case-insensitive and exclusive (not additive) (OK)")
    else:
        raise SystemExit("unknown mode: %s" % mode)

if __name__ == "__main__":
    main()
PYEOF

echo "== sheetpack host tests =="

# --- directory-mode fixture ---------------------------------------------
DIRFIX="$WORK/dirfix"
python3 "$PY" "$DIRFIX" genfixture-dir

./tools/sheetpack "$DIRFIX" -v
test -f "$DIRFIX/duke3d.msc" || { echo "FAIL: duke3d.msc not written (directory mode)"; exit 1; }

python3 "$PY" "$DIRFIX" dir

# --- GRP-mode fixture (same tiles, packed into a synthetic GRP) --------
GRPFIX="$WORK/grpfix.grp"
python3 "$PY" "$GRPFIX" genfixture-grp

mkdir -p "$WORK/grpfix"
./tools/sheetpack "$GRPFIX" -o "$WORK/grpfix/duke3d.msc" -v
test -f "$WORK/grpfix/duke3d.msc" || { echo "FAIL: duke3d.msc not written (GRP mode)"; exit 1; }

python3 "$PY" "$WORK/grpfix" grp

# --- --hd: 2x replacement art (hd-full D1/D4a) -------------------------
# Same ART fixture, packed a second time with synthetic 2x PNGs for four
# tiles: a pow2 tile whose 2x sheet still fits the 32-texel floor, a
# masked NON-pow2 (padded) tile that also stays inside that floor, a pow2
# tile whose sheet grows a step, and a masked non-pow2 tile whose sheet
# grows -- the padded class is what this delivery adds. The four PNGs are
# written at bit depth 4/1/8/2 respectively, the forms the real upscale
# pack actually uses. The other fixture tiles stay 1x in the same
# package, so the v3-iff-any-HD rule and a mixed index are covered too.
HDSRC="$WORK/hdsrc"
HDOUT="$WORK/hdfix"
python3 "$PY" "$HDSRC" genfixture-hd
mkdir -p "$HDOUT"

./tools/sheetpack "$DIRFIX" --hd "$HDSRC" -o "$HDOUT/duke3d.msc" -v > "$WORK/hd.log" 2>&1 || {
	cat "$WORK/hd.log"; echo "FAIL: sheetpack --hd failed"; exit 1; }
cat "$WORK/hd.log"
grep -q "HD source .* -- 4 tiles loaded, 0 skipped (not 2x), 0 unreadable" "$WORK/hd.log" || {
	echo "FAIL: expected 'HD source ... -- 4 tiles loaded, 0 skipped (not 2x), 0 unreadable'"; exit 1; }
test -f "$HDOUT/duke3d.msc" || { echo "FAIL: duke3d.msc not written (--hd mode)"; exit 1; }

python3 "$PY" "$HDOUT" hd

# --- --hdt: the CPU-side sidecar (hd-full D11) -------------------------
# Same run, same --hd directory, so the sidecar's coverage is the package's
# HD coverage by construction. Verified twice, by two models that share no
# code with the writer: a Python parse that also compares every 2x texel
# against the fixture bytes the source PNGs were generated from, and the C
# parse in tools/hdart_host.c, which recomputes each entry's payload size
# from the ART dimensions rather than reading it.
./tools/sheetpack "$DIRFIX" --hd "$HDSRC" --hdt "$HDOUT/duke3d.hdt" \
	-o "$HDOUT/duke3d2.msc" > "$WORK/hdt.log" 2>&1 || {
	cat "$WORK/hdt.log"; echo "FAIL: sheetpack --hdt failed"; exit 1; }
cat "$WORK/hdt.log"
test -f "$HDOUT/duke3d.hdt" || { echo "FAIL: duke3d.hdt not written"; exit 1; }
grep -q "hdt 4 tiles, 13856 payload bytes" "$WORK/hdt.log" || {
	cat "$WORK/hdt.log"
	echo "FAIL: expected 'hdt 4 tiles, 13856 payload bytes'"; exit 1; }

python3 "$PY" "$HDOUT" hdt

# --hdt with nothing to put in it must fail LOUDLY, at pack time. Writing a
# well-formed empty container instead would be refused by the runtime a boot
# later, as "implausible header counts" -- a true diagnosis of the wrong
# problem (Opus review round 2, P2).
if ./tools/sheetpack "$DIRFIX" --hdt "$WORK/empty.hdt" -o "$WORK/empty.msc" \
	> "$WORK/hdtempty.log" 2>&1; then
	cat "$WORK/hdtempty.log"
	echo "FAIL: --hdt without --hd wrote a sidecar instead of failing"; exit 1
fi
grep -q "no HD tiles were ingested" "$WORK/hdtempty.log" || {
	cat "$WORK/hdtempty.log"
	echo "FAIL: --hdt with no HD art failed for the wrong reason"; exit 1; }
test -f "$WORK/empty.hdt" && { echo "FAIL: an empty duke3d.hdt was written"; exit 1; }
echo "  --hdt: refuses to write an empty sidecar (OK)"

HDARTBIN="$WORK/hdart_host"
cc -std=gnu99 -Wall -Wextra -O2 -o "$HDARTBIN" tools/hdart_host.c
HDTCRC=$(python3 - "$HDOUT/duke3d.hdt" <<'PYCRC'
import sys
d = open(sys.argv[1], "rb").read()
print("%08x" % ((d[16] << 24) | (d[17] << 16) | (d[18] << 8) | d[19]))
PYCRC
)
"$HDARTBIN" --hdt-parse "$HDOUT/duke3d.hdt" "$HDTCRC" \
	100:8:8 250:10:12 400:32:32 500:47:48 || {
	echo "FAIL: independent C parse of duke3d.hdt failed"; exit 1; }
# One texel, addressed column-major from the file: tile 400's 2x art is four
# 32x32 quadrants of 150/151/152/153 (top-left, top-right, bottom-left,
# bottom-right of a 64x64), so (x=40, y=8) is the TOP-RIGHT quadrant = 151.
"$HDARTBIN" --hdt-texel "$HDOUT/duke3d.hdt" 400 32 32 40 8 151 || {
	echo "FAIL: duke3d.hdt texel is not where column-major says it is"; exit 1; }

# The sidecar and the package written by the SAME run must carry the SAME
# artcrc: that pairing is what lets the runtime refuse a sidecar left behind
# from an older GRP instead of drawing another game's art.
python3 - "$HDOUT/duke3d.hdt" "$HDOUT/duke3d2.msc" <<'PYCHK'
import sys
hdt = open(sys.argv[1], "rb").read()
msc = open(sys.argv[2], "rb").read()
a = (hdt[16] << 24) | (hdt[17] << 16) | (hdt[18] << 8) | hdt[19]
b = (msc[24] << 24) | (msc[25] << 16) | (msc[26] << 8) | msc[27]
assert a == b, "hdt artcrc %08x != msc artcrc %08x from the same run" % (a, b)
print("  hdt: artcrc matches the package written by the same run (%08x)" % a)
PYCHK

# Both rejection counters must be real, not always zero:
#  - a PNG of the WRONG SIZE must be rejected and counted. That check is
#    memory-safety-critical (push_entry sizes its source from the ART tile,
#    so a wrongly-sized hd_tile makes repack_base over-read the heap) and
#    every good fixture is exactly 2x, so without this case deleting the
#    check would pass the whole suite (Opus review round 1, P2).
#  - a truncated PNG must be reported as unreadable rather than silently
#    leaving that tile at 1x -- exactly the failure mode the real pack's
#    4-bit tiles were hitting.
BADSRC="$WORK/hdbad"
python3 "$PY" "$BADSRC" genfixture-hdbad			# tile0100.png: 16x20, want 16x16
head -c 40 "$HDSRC/tile0400.png" > "$BADSRC/tile0400.png"	# signature + IHDR only, no IDAT
./tools/sheetpack "$DIRFIX" --hd "$BADSRC" -o "$WORK/hdbad.msc" > "$WORK/hdbad.log" 2>&1 || {
	cat "$WORK/hdbad.log"; echo "FAIL: sheetpack --hd (bad png) failed"; exit 1; }
grep -q "HD source .* -- 0 tiles loaded, 1 skipped (not 2x), 1 unreadable" "$WORK/hdbad.log" || {
	cat "$WORK/hdbad.log"
	echo "FAIL: wrong-size and/or truncated PNG were not rejected and counted"; exit 1; }
grep -q "HD tile 100 is 16x20, expected 16x16 -- skipped" "$WORK/hdbad.log" || {
	cat "$WORK/hdbad.log"
	echo "FAIL: the wrong-size rejection did not name the tile and its dimensions"; exit 1; }
# ...and the resulting package must contain NO hd entry at all.
python3 - "$WORK/hdbad.msc" <<'PYCHK'
import sys
d = open(sys.argv[1], "rb").read()
ver = (d[4] << 8) | d[5]
count = (d[8] << 24) | (d[9] << 16) | (d[10] << 8) | d[11]
ioff = (d[12] << 24) | (d[13] << 16) | (d[14] << 8) | d[15]
nhd = sum(1 for i in range(count) if d[ioff + i * 16 + 14])
assert ver == 2, "rejected-only --hd run still stamped version %d" % ver
assert nhd == 0, "rejected-only --hd run still wrote %d hd entries" % nhd
PYCHK
echo "  --hd: wrong-size and unreadable PNGs are both rejected, counted and printed (OK)"

# ...and Maggie's 1024 ceiling, applied to the SCALED size. Its own tiny ART
# set: a 640x8 tile whose 2x sheet would need log2size 11, which msc_entry_ok
# rejects outright at load -- so an un-capped ingest costs the tile even its
# 1x sheet (Opus review round 3, P2).
BIGFIX="$WORK/hdbig"
python3 "$PY" "$BIGFIX" genfixture-hdbig
./tools/sheetpack "$BIGFIX" --hd "$BIGFIX/hd" -o "$BIGFIX/duke3d.msc" > "$WORK/hdbig.log" 2>&1 || {
	cat "$WORK/hdbig.log"
	echo "FAIL: sheetpack aborted on the oversize tile -- the 1024 ceiling"
	echo "      in hd_load_dir is what keeps it out of build_chain"; exit 1; }
grep -q "HD source .* -- 0 tiles loaded, 0 skipped (not 2x), 0 unreadable" "$WORK/hdbig.log" || {
	cat "$WORK/hdbig.log"
	echo "FAIL: an over-ceiling tile was ingested as HD"; exit 1; }
python3 "$PY" "$BIGFIX" verify-hdbig

# --- --manifest: GRP/loose override (opus review round 5) --------------
MANIFIX="$WORK/manifest_test"
python3 "$PY" "$MANIFIX" genfixture-manifest

./tools/sheetpack "$MANIFIX/embed.grp" --manifest "$MANIFIX/out.txt" -v
test -f "$MANIFIX/out.txt" || { echo "FAIL: manifest not written"; exit 1; }

python3 "$PY" "$MANIFIX" verify-manifest

echo
echo "ALL SHEETPACK HOST TESTS PASSED"
