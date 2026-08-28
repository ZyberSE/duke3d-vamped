/*
 * mag16.c -- Maggie hardware span backend for DUKE16 (Fas 2).
 *
 * Everything here rests on the Fas 0 battery (tasks/handover-tex16-fas0.md):
 * raw register spans at ~32 Mpix/s with the register model proven by
 * maggiebench; DXT1 transparent-index colour keying; light linear with
 * unity $FF00; and two hard-won operational rules:
 *
 *   - Completion is OwnBlitter() / WaitBlit() / DisownBlitter(), the sequence
 *     the author of Maggie 3D gives (docs/apollo/maggie3d-registers.md §3).
 *     The block is write only, so there is nothing to poll, and a CPU poll of
 *     Maggie-written memory cannot work on this core anyway.
 *   - Burst issue can outrun the span FIFO on some boot configurations
 *     (open question with the Apollo developers), so issue is paced by a
 *     calibrated spin proportional to the pixels queued. DUKEMAGPACE
 *     tunes it; 0 disables.
 *
 * The dispatch happens in a16.c: its vline/hline twins hand eligible spans
 * here (pal 0, power-of-two tile, sheet built) and fall back to their own
 * CPU loops otherwise. Sequencing contract: Maggie only ever draws spans
 *  the solid renderer guarantees non-overlapping; any CPU write that could
 * touch Maggie output goes through mag16_barrier() first.
 */

#include <stdint.h>
#include <string.h>

#include "compat.h"
#include "build.h"
#include "baselayer.h"
#include "dxt1pack.h"
#include "mag16.h"

#ifdef __AMIGA__

/* MSC2 decisions D2/D6's fail-closed index-entry predicates, shared
   verbatim with tools/msc_validate_host.c (opus review round 3, P2). */
#include "msc_validate.h"
/* Included here rather than at the S2 span-IR section below (its
   original home): mag16_flatspan, well above that point, uses
   spanir_flat_shift. Header-only, <stdint.h> only, no dependency on
   anything in this file, so the position is free. */
#include "spanir_math.h"
/* D7: the duke3d.hdt container layout, shared verbatim with the packer. */
#include "hdart.h"

#include <exec/types.h>
#include <exec/memory.h>
#include <exec/libraries.h>
#include <proto/exec.h>
#include <proto/graphics.h>
#include <proto/dos.h>
#include <stddef.h>

/*****************************************************************************/
/* Register bank (offsets proven by maggiebench's static asserts)            */
/*****************************************************************************/

typedef struct
{
	APTR	texture;		/*  0 */
	APTR	pixDest;		/*  4 */
	APTR	depthDest;		/*  8 */
	UWORD	unused0;		/* 12 */
	UWORD	startLength;	/* 14 | fires the span */
	UWORD	texSize;		/* 16 */
	UWORD	mode;			/* 18 */
	UWORD	unused1;		/* 20 */
	UWORD	modulo;			/* 22 */
	ULONG	uDeltaDelta;	/* 24 */
	ULONG	vDeltaDelta;	/* 28 */
	ULONG	uCoord;			/* 32 | 8:24, 1<<24 per sheet wrap */
	ULONG	vCoord;			/* 36 */
	LONG	uDelta;			/* 40 */
	LONG	vDelta;			/* 44 */
	UWORD	light;			/* 48 | unity $FF00 (Fas 0 E4) */
	WORD	lightDelta;		/* 50 */
	ULONG	lightRGBA;		/* 52 */
	ULONG	depthStart;		/* 56 */
	LONG	depthDelta;		/* 60 */
} __attribute__((packed)) MaggieRegs;

#define M16_OFFS(field, want) \
	_Static_assert(offsetof(MaggieRegs, field) == (want), "MaggieRegs." #field)
M16_OFFS(startLength, 14);
M16_OFFS(modulo,      22);
M16_OFFS(uCoord,      32);
M16_OFFS(light,       48);
/* Fas D PR2 (plan D5/F2): the wide-store variants bake these offsets into
   instruction words / a single .l store, so the ones they depend on are
   machine-checked here instead of trusted -- uCoord..vDelta must stay 16
   contiguous bytes at +32 and light/lightDelta an adjacent .w pair at +48. */
M16_OFFS(vCoord,      36);
M16_OFFS(uDelta,      40);
M16_OFFS(vDelta,      44);
M16_OFFS(lightDelta,  50);
_Static_assert(sizeof(MaggieRegs) == 64, "MaggieRegs size");

static volatile MaggieRegs * const MAGGIE = (volatile MaggieRegs *)0xDFF250UL;

#define LVO_magBeginScene (-192)
#define LVO_magEndScene   (-198)

/*****************************************************************************/
/* State                                                                     */
/*****************************************************************************/

extern int dukestats;		/* DUKESTATS=1: the verbose counter dumps */

int mag16_on = 0;
int mag16_types = 3;

/* S2 span IR flags (plan D5); see mag16_init() and mag16.h. */
int mag16_ir_flats_on = 0;
int mag16_ir_skyir_on = 0;
int mag16_ir_checkmode = 0;
static int m16ir_flatir_on = 1;	/* raw DUKEFLATIR; combined with mag16_types
					   into mag16_ir_flats_on at init */

/* S3 span IR flags (plan D5); see mag16_init() and mag16.h. */
int mag16_ir_walls_on = 0;
int mag16_ir_masked_on = 0;
static int m16ir_wallir_on = 1;	/* raw DUKEWALLIR; combined with mag16_types
					   into mag16_ir_walls_on at init */
static int m16ir_maskir_on = 1;	/* raw DUKEMASKIR; combined with mag16_on
					   (NOT mag16_types&4) into mag16_ir_masked_on */

/* S4 span IR flag (plan D5); see mag16_init() and mag16.h. */
int mag16_ir_floor_on = 0;
static int m16ir_floorir_on = 1;	/* raw DUKEFLOORIR; combined with mag16_on
					   (NOT mag16_types) into mag16_ir_floor_on,
					   same masked-flag precedent as maskir */

/* Fas C PR2 span IR flag (plan D7); see mag16_init() and mag16.h. */
int mag16_ir_slope_on = 0;
static int m16ir_slopeir_on = 1;	/* raw DUKESLOPEIR; combined with mag16_on
					   (NOT mag16_types) into mag16_ir_slope_on,
					   same masked/floor-flag precedent */

/* Fas C PR3 span IR flag (plan D4); see mag16_init() and mag16.h. */
int mag16_ir_2d_on = 0;
static int m16ir_2dir_on = 1;	/* raw DUKE2DIR; combined with mag16_on
					   (NOT mag16_types) into mag16_ir_2d_on,
					   same masked/floor/slope-flag precedent */

static struct Library *Mag16Base;
static int scene_open;

static int batch_active;			/* OwnBlitter held, spans possibly in flight */
static ULONG cur_modulo = 0;
static const void *cur_tex = NULL;
static int cur_texsize = -1;

static long pace_num = 0;			/* core 12398 backpressures itself; DUKEMAGPACE overrides */
static int fade_on = 1;				/* DUKEMAGFADE=0 disables (section 30/wr13) */
static int mipmap_on = 1;			/* DUKEMAGMIP=0 disables; see set_tex() */
static int drain_on = 0;			/* DUKEMAGDRAIN=1: sacrificial span in the
									   barrier (handover section 48) */
static int cur_pic = -1;			/* picnum of the bound sheet (wr15 instrument) */
static long spins_per_us = 32;		/* measured 68080 spin rate (Fas 0) */
static long wait_us = 0;			/* extra spin after WaitBlit; DUKEMAGWAIT */
static int  bilinear = 0;			/* DUKEMAGBILIN: mode bit 0 */
/*
 * Fas D PR2 (plan D1): DUKEMAGPOKE selects the span-IR drain's poke variant.
 * 0 = production (unchanged store sequence, -S-proven identical), 1 = V/VM
 * uDelta hoisted to run-open, 2 = AMMX 64-bit pair stores, 3 = move16.
 * Value-tested + clamped to 0..3 in mag16_init(); 1-3 are hardware-gated
 * experiments whose pixel correctness is decided on the machine (plan D9),
 * not claimed here.
 */
static long poke_variant = 0;
/*
 * Fas E (plan D2): DUKEMAGSTALL (chain steps/span, clamp 0..64, default 0
 * = probe off) + DUKEMAGSTALLMODE (0 concentrated / 1 spread / 2 cache-hit
 * loads, clamp 0..2, default 0). Value-tested + clamped in mag16_init()
 * beside poke_variant above. Wired into the drain dispatch (D3) only when
 * stall_n > 0 AND poke_variant == 0 -- the probe is defined only against
 * the production 7-poke sequence, never a poke-reduction variant.
 */
static long stall_n = 0;
static long stall_mode = 0;
/*
 * D4: 256-entry (1 KB, DCache-resident per F5) full-cycle pointer-chase
 * ring for the mode-2 load chain. ring[i] = &ring[(i*97+1) & 255]; 97 is
 * odd so gcd(97,256)==1 and the chase visits all 256 entries before
 * repeating -- no short sub-cycle, no address ever escapes the array.
 * Built once per mag16_init() call in a plain loop (deterministic, so a
 * later re-init -- mode changes shut mag16 down and re-init it -- just
 * rebuilds the identical ring, harmlessly).
 */
static ULONG m16stall_ring[256];
static volatile long spin_sink;

/* Z is off, but depthDest must still point somewhere; 32-byte aligned (§2.4). */
static UBYTE *scratch_alloc;
static UWORD *scratch;

/* Shade -> TEXLight, calibrated from palookup[0]'s real light curve. */
static UWORD shade_light[256];
static int shade_light_ver = -1;
extern int a16_palette_version;
extern int curbrightness;	/* engine.c; britable[0] is the only identity
				   entry (engine_priv.h has the real decl) */

/*
 * DXT1 sheet cache. S4's hardware session found floor-sheet declines
 * ("mag16 ir declined: ... sheet 315") and the byte budget was cleared
 * as the cause (probe branch: picnum 342, w=64 h=64, waloff nonzero,
 * m16full 0; 4x M16BYTES_MAX had zero effect). The real cause was
 * hash-probe exhaustion: the old table hashed (picnum, masked) and gave
 * up after 32 linear probes. Per the Codex max-FPS report's P1
 * recommendation, the table is now a direct full-key index -- one slot
 * per (picnum, masked) pair, no hash, no probe limit -- so probe
 * exhaustion is structurally impossible.
 */
#define M16SLOTS (MAXTILES*2)
static mag16sheet m16tab[M16SLOTS];
static unsigned int m16bytes = 0;
/* S5a Task 3: DUKESHEETBYTES (MB) overrides the 64 MB default -- read in
   mag16_init() with the existing value-tested GetVar+atoi idiom
   (DUKEMAGPACE precedent); a non-positive parse keeps the default. */
static unsigned int m16bytes_max = 64u*1024u*1024u;
static int m16full = 0;
static unsigned int m16bytes_peak = 0;	/* S5a: high-water mark (Codex P1) */

/*
 * S5a decline attribution: one counter per mag16_sheet() `return NULL`
 * site (the mapping is listed in the S5a Task 2 commit message), so a
 * hardware log line can tell a structural miss (ineligible tile: out of
 * range or fails the pow2/size/waloff checks) from a remembered miss
 * (negative entry: already ruled out this session) from budget/alloc
 * pressure (full: byte budget or -- Task 3 -- a sticky alloc wall;
 * allocfail: a transient AllocMem/build failure) from a palette-fade
 * skip (fade: wired in Task 4). Session-cumulative -- mag16_sheetreport()
 * never resets these, unlike the per-lap IR counters.
 */
static long m16_decl_full, m16_decl_negative, m16_decl_ineligible,
	m16_decl_allocfail, m16_decl_fade, m16_decl_basepal;

/*
 * Sheetpack cache (tasks/plan-s1-sheetpack.md decisions 7-11, superseded
 * container format by tasks/plan-msc2.md D1-D3): an MSC2 file written
 * offline by tools/sheetpack, consulted on every m16tab miss before
 * falling back to the runtime builder below. `offset` is payload-
 * relative (D2), not an absolute file offset -- msc_payloadoffset below
 * is added at Seek time (lazy path) or was already baked into the arena
 * base pointer (Task 4's resident path).
 */
typedef struct {
	unsigned short picnum;
	unsigned char pal, flags, log2size, mips;
	unsigned char hdshift;		/* 0 = 1x, 1 = 2x (HD); entry byte 14 */
	unsigned short tw, th;
	unsigned long offset;
} msc_entry;
/* MSC_MASKED/MSC_PADDED come from msc_validate.h (D2/D6). */

static BPTR msc_fh;
static msc_entry *msc_index;
static long msc_count;
static int msc_ok;
static ULONG msc_payloadoffset, msc_payloadbytes;
/*
 * hd-full D3: HD visibility. msc_hd_seen counts every index record whose
 * hdshift byte is non-zero, msc_hd_kept the subset that survived
 * msc_entry_ok() -- both filled by mag16_cache_init()'s two parse passes.
 * seen > kept in a hardware log means HD entries were dropped and those
 * tiles are silently being served 1x, which is the degrade this feature
 * exists to make visible.
 */
static long msc_hd_seen, msc_hd_kept;
/* D7: direct descriptor table, one slot per (picnum, masked) pair,
   pal==0 entries only -- see mag16_cache_init()/mag16_cache_find(). */
static msc_entry *msc_desc[M16SLOTS];
/*
 * D8/D9: the permanent preload arena. NULL means preload was disabled,
 * failed, or never attempted (msc_ok==0) -- mag16_sheet() then falls back
 * to today's per-sheet lazy Seek+Read via msc_fh, unchanged. When non-
 * NULL, msc_arena is the 2048-aligned base of one AllocMem'd block
 * covering the whole payload (msc_payloadbytes long), stashed with the
 * same base/size-longwords-before-the-pointer idiom every per-sheet
 * allocation in this file already uses (F13/F21) -- see mag16_shutdown().
 */
static UBYTE *msc_arena;
/* D11: session-cumulative, never reset -- same precedent as the S5a
   decline counters. Incremented once per served MSC hit, by path. */
static long m16_msc_resident, m16_msc_lazy;
/*
 * D7: the duke3d.hdt sidecar -- CPU-side 2x indexed art. hd_tileoff[p] is
 * the tile's column-major 2x payload inside ONE permanent arena, or NULL.
 * hd_w2/hd_h2 are the 2x dimensions the payload was VALIDATED at, kept
 * beside it rather than recomputed from tilesizx[]/tilesizy[] at sample
 * time: they are what bounds every read, so a mid-session mutation of those
 * globals (src/menues.c, allocatepermanenttile) can make a sampler decline
 * but can never make it read outside the arena.
 *
 * Non-static: engine/src/a16.c's samplers and engine.c's slope routing read
 * them directly, the same way they already read mag16_on/mag16_types.
 */
unsigned char *hd_tileoff[MAXTILES];
unsigned short hd_w2[MAXTILES], hd_h2[MAXTILES];
long hd_tiles_resident;			/* D7 report line */
/*
 * Per-class HD service counters (Opus review round 1, P2: quality obligation
 * 4 -- no silent degrade). hd_tiles_resident says what the INDEX offers;
 * these say what each sampler class actually drew, so a log can attribute a
 * tile that stayed 1x to the class that declined it. hd_vline_mixed is the
 * one cost counter: a 4-wide call in which some lanes took HD and some did
 * not loses the hoisted fast path and falls to the interleaved slow path.
 * Session-cumulative (reset only by mag16_hdt_init), like the S5a decline
 * counters.
 */
long hd_slope_calls;			/* D9: slope calls that took the HD arm */
long hd_vline_cols;				/* vline family columns drawn from HD art */
long hd_vline_mixed;			/* 4-wide calls left mixed HD/1x */
long hd_flat_spans;				/* w16_hlineasm4 HD spans */
long hd_fspr_spans;				/* w16_mhline/w16_thline HD spans */
long hd_rotspr_spans;			/* dorotatesprite rotated-arm HD spans */
static UBYTE *hd_arena;			/* stash idiom, freed in mag16_shutdown */
/*
 * The sidecar is CPU-side art and has NO maggie.library dependency, so its
 * load must not sit behind mag16_init()'s early returns -- mag16_types == 0
 * (DUKEMAG=0) and "maggie.library not available" both return before the tail,
 * and gating the load there left the CPU HD arms dead in exactly the
 * configuration where they are the only way to get HD at all.
 *
 * The FIRST init defers, so the 63 MB read happens behind src/game.c's
 * loading screen (mag16_load_cache(), which runs unconditionally). Every
 * LATER init -- a video-mode change, which shuts mag16 down and frees the
 * arena -- loads inline at the very top of mag16_init(), ahead of every
 * early return: mag16_load_cache() is a one-shot at startup and would never
 * come back for it (Opus review round 3, P2).
 */
static int hdt_pending = 1;
static int hdt_defer_first = 1;
static void mag16_hdt_init(void);

static void mag16_hdt_load_if_pending(void)
{
	extern int duke16;		/* engine/src/a16.c, DUKE16=0 turns it off */

	if (!hdt_pending) return;
	hdt_pending = 0;
	/*
	 * DUKE16=0 is the one configuration where the sidecar is pure waste:
	 * a_68k.s's trampolines test `duke16live` and jump over EVERY w16_*
	 * kernel, so not one byte of the payload can ever be read, while the
	 * arena would still be a permanent ~63 MB AllocMem (Opus review round
	 * 5, P2). Gated on `duke16`, the MODE flag amilayer.c reads from the
	 * environment once, NOT on `duke16live`, which also drops to 0
	 * transiently whenever the engine renders into an 8-bit tile.
	 *
	 * The DUKEMAG=0 / no-maggie.library cases are the opposite and are why
	 * this load exists at all: duke16live is 1 there, so the CPU kernels --
	 * and their HD arms -- are exactly what draws the frame.
	 */
	if (!duke16) return;
	mag16_hdt_init();
}

static void mag16_cache_init(void);
/* First mag16_init() defers the big MSC read; see mag16_load_cache(). */
static int cache_defer_first = 1;
static int cache_pending = 0;
/* Set around the loading-screen frame; see the safety net in mag16_sheet(). */
int mag16_nolazy = 0;
/*
 * Called between the 256 KB chunks of both big payload reads (the msc arena
 * and the hdt sidecar, ~250 MB together). src/game.c hangs the startup
 * animation off this: the reads are where the startup wait lives, so the
 * animation advances in the gaps between them rather than after them. NULL
 * by default, so nothing changes for any other caller.
 */
void (*mag16_chunk_hook)(void) = NULL;
/*
 * How far the current payload read has got, for the caller's progress text.
 * Bytes, not a percentage, so the caller decides how to phrase it; `what`
 * names the phase in the game's own voice.
 */
unsigned long mag16_load_total = 0, mag16_load_done = 0;
const char *mag16_load_what = 0;

/*
 * Byte length of the HD sidecar, needed BEFORE the first payload read so the
 * progress total covers both of them. Without it the bar filled once for the
 * texture cache and then a second time for the HD art -- it looked like it
 * had looped, which is exactly what the owner saw. Cheap: open, seek to the
 * end, close.
 */
static unsigned long mag16_hdt_filebytes(void)
{
	BPTR fh;
	LONG len = 0;

	fh = Open((STRPTR)"PROGDIR:duke3d.hdt", MODE_OLDFILE);
	if (!fh) fh = Open((STRPTR)"duke3d.hdt", MODE_OLDFILE);
	if (!fh) return 0;
	if (Seek(fh, 0, OFFSET_END) >= 0) len = Seek(fh, 0, OFFSET_BEGINNING);
	Close(fh);
	return (len > 0) ? (unsigned long)len : 0ul;
}
void mag16_sheetreport(void);

/*****************************************************************************/

static void mag_begin_scene(void)
{
	register struct Library *a6 __asm("a6") = Mag16Base;
	__asm __volatile ("jsr %c1(%%a6)"
		: : "r"(a6), "i"(LVO_magBeginScene)
		: "d0", "d1", "a0", "a1", "cc", "memory");
}

static void mag_end_scene(void)
{
	register struct Library *a6 __asm("a6") = Mag16Base;
	__asm __volatile ("jsr %c1(%%a6)"
		: : "r"(a6), "i"(LVO_magEndScene)
		: "d0", "d1", "a0", "a1", "cc", "memory");
}

static void spin(long n)
{
	long i;
	for (i = 0; i < n; i++)
		spin_sink = i;
}

/*****************************************************************************/
/* Lifecycle                                                                 */
/*****************************************************************************/

int mag16_init(void)
{
	char v[8];

	hdt_pending = 1;
	if (hdt_defer_first)
		hdt_defer_first = 0;		/* mag16_load_cache() will do it */
	else
		mag16_hdt_load_if_pending();	/* re-init: before any early return */
	mag16_on = 0;
	mag16_ir_flats_on = 0;
	mag16_ir_walls_on = 0;
	mag16_ir_masked_on = 0;
	mag16_ir_floor_on = 0;
	mag16_ir_slope_on = 0;
	mag16_ir_2d_on = 0;
	/* Production default: walls+flats on Maggie. (The bring-up-era "off
	   unless asked" is over -- the config is differential-certified.) */
	if (GetVar((STRPTR)"DUKEMAG", v, sizeof(v), 0) > 0)
		mag16_types = atoi(v);
	else
		mag16_types = 3;
	if (GetVar((STRPTR)"DUKEMAGFADE", v, sizeof(v), 0) > 0 && v[0] == '0')
		fade_on = 0;
	if (GetVar((STRPTR)"DUKEMAGMIP", v, sizeof(v), 0) > 0 && v[0] == '0')
		mipmap_on = 0;
	if (GetVar((STRPTR)"DUKEMAGDRAIN", v, sizeof(v), 0) > 0 && v[0] != '0')
		drain_on = 1;
	if (GetVar((STRPTR)"DUKEMAGPACE", v, sizeof(v), 0) > 0)
		pace_num = atoi(v);
	/*
	 * Fas D PR2 (plan D1): DUKEMAGPOKE, same value-tested GetVar+atoi idiom
	 * as DUKEMAGPACE above -- an existence test would arm an experimental
	 * store path from a variable set to "0" (DUKE169 lesson). Anything
	 * outside 0..3 falls back to the production variant rather than
	 * indexing a variant that does not exist.
	 */
	if (GetVar((STRPTR)"DUKEMAGPOKE", v, sizeof(v), 0) > 0) {
		poke_variant = atoi(v);
		if (poke_variant < 0 || poke_variant > 3)
			poke_variant = 0;
	}
	/*
	 * Fas E (plan D2): DUKEMAGSTALL / DUKEMAGSTALLMODE, stall-window probe
	 * flags -- same value-tested GetVar+atoi idiom as DUKEMAGPOKE above.
	 * An existence test would arm the probe from a variable set to "0"
	 * (DUKE169 lesson). Out-of-range clamps to the probe-off default
	 * rather than indexing a mode/step count that does not exist.
	 */
	if (GetVar((STRPTR)"DUKEMAGSTALL", v, sizeof(v), 0) > 0) {
		stall_n = atoi(v);
		if (stall_n < 0 || stall_n > 64)
			stall_n = 0;
	}
	if (GetVar((STRPTR)"DUKEMAGSTALLMODE", v, sizeof(v), 0) > 0) {
		stall_mode = atoi(v);
		if (stall_mode < 0 || stall_mode > 2)
			stall_mode = 0;
	}
	{
		int m16stall_i;
		for (m16stall_i = 0; m16stall_i < 256; m16stall_i++)
			m16stall_ring[m16stall_i] =
				(ULONG)&m16stall_ring[(m16stall_i * 97 + 1) & 255];
	}
	/* S5a Task 3 (Codex P1): DUKESHEETBYTES overrides the 64 MB sheet
	   cache budget, in MB. Value-tested like every other DUKEMAG* flag --
	   a non-positive parse (missing, "0", garbage) keeps the default
	   rather than zeroing the budget out from under the cache. */
	if (GetVar((STRPTR)"DUKESHEETBYTES", v, sizeof(v), 0) > 0) {
		int mb = atoi(v);
		if (mb > 0) m16bytes_max = (unsigned int)mb * 1024u * 1024u;
	}
	if (GetVar((STRPTR)"DUKEMAGWAIT", v, sizeof(v), 0) > 0)
		wait_us = atoi(v);
	if (GetVar((STRPTR)"DUKEMAGBILIN", v, sizeof(v), 0) > 0 && v[0] != '0')
		bilinear = 1;
	/*
	 * S2 (plan D5): DUKEFLATIR/DUKESKYIR default ON (opt-out idiom -- a
	 * present-but-existence-only env var must NOT arm anything, lesson
	 * "en avstängd flagga blir en aktiv bomb"), DUKEIRCHECK default OFF
	 * (opt-in idiom). Read regardless of what happens below, so
	 * mag16_ir_flats_on is always a correct reflection of the flag even
	 * on an early-return path (it stays 0 there, set below only on
	 * success).
	 */
	m16ir_flatir_on = 1;
	if (GetVar((STRPTR)"DUKEFLATIR", v, sizeof(v), 0) > 0 && v[0] == '0')
		m16ir_flatir_on = 0;
	mag16_ir_skyir_on = 1;
	if (GetVar((STRPTR)"DUKESKYIR", v, sizeof(v), 0) > 0 && v[0] == '0')
		mag16_ir_skyir_on = 0;
	mag16_ir_checkmode = 0;
	if (GetVar((STRPTR)"DUKEIRCHECK", v, sizeof(v), 0) > 0 && v[0] != '0')
		mag16_ir_checkmode = 1;
	/*
	 * S3 (plan D5): DUKEWALLIR/DUKEMASKIR default ON (opt-out), same
	 * value-tested idiom as DUKEFLATIR/DUKESKYIR above. DUKEIRCHECK
	 * (already read above) also arms the wall/masked judge -- one flag,
	 * read once.
	 */
	m16ir_wallir_on = 1;
	if (GetVar((STRPTR)"DUKEWALLIR", v, sizeof(v), 0) > 0 && v[0] == '0')
		m16ir_wallir_on = 0;
	m16ir_maskir_on = 1;
	if (GetVar((STRPTR)"DUKEMASKIR", v, sizeof(v), 0) > 0 && v[0] == '0')
		m16ir_maskir_on = 0;
	/*
	 * S4 (plan D5): DUKEFLOORIR default ON (opt-out), same value-tested
	 * idiom. DUKEIRCHECK (already read above) also arms the floor judge.
	 */
	m16ir_floorir_on = 1;
	if (GetVar((STRPTR)"DUKEFLOORIR", v, sizeof(v), 0) > 0 && v[0] == '0')
		m16ir_floorir_on = 0;
	/*
	 * Fas C PR2 hardware verdict (2026-08-21, tasks/fasc-pr2-verdict.md):
	 * DUKESLOPEIR is now default OFF (opt-in). The slope-IR path is
	 * pixel-correct (DUKEIRCHECK: 0 hard errors) but the row builder's
	 * per-pixel verification cost makes it SLOWER than the classic
	 * kernel (5.5-6.2 ms vs 3.85 ms at every DUKESLOPEIRLEN cap), so
	 * per P4/Fas C item 1 the candidate is aborted until the emit side
	 * is rebuilt. Precedence with DUKESLOPERAW (magpoly.c's magslope_on,
	 * also opt-in default OFF) is magslope_scan's: raw wins when set.
	 */
	m16ir_slopeir_on = 0;
	if (GetVar((STRPTR)"DUKESLOPEIR", v, sizeof(v), 0) > 0 && v[0] != '0')
		m16ir_slopeir_on = 1;
	/*
	 * Fas C PR3 (plan D4): DUKE2DIR default ON (opt-out), same value-tested
	 * idiom as DUKEFLOORIR/DUKESLOPEIR above. Kill switch = owner's visual
	 * veto (plan D6/F12 -- DXT1+scalar-shade HUD art is a coarser
	 * approximation than the CPU's exact 8-bit palette lookup).
	 */
	m16ir_2dir_on = 1;
	if (GetVar((STRPTR)"DUKE2DIR", v, sizeof(v), 0) > 0 && v[0] == '0')
		m16ir_2dir_on = 0;
	if (mag16_types == 0)
		return 0;

	Mag16Base = OpenLibrary((STRPTR)"maggie.library", 0);
	if (!Mag16Base) {
		buildprintf("mag16: maggie.library not available; CPU spans only\n");
		return 0;
	}

	scratch_alloc = (UBYTE *)AllocMem(32 + 4096, MEMF_ANY | MEMF_CLEAR);
	if (!scratch_alloc) {
		mag16_shutdown();
		return 0;
	}
	scratch = (UWORD *)((((ULONG)scratch_alloc) + 4095) & ~4095UL);

	mag_begin_scene();
	scene_open = 1;
	mag16_on = 1;
	mag16_ir_flats_on = (mag16_types & 2) && m16ir_flatir_on;
	/* D5: walls tied to mag16_types&1 (the OLD wall-column bit, mag16.h's
	   "1 = wall columns" -- the new IR takes over that bit's meaning);
	   masked deliberately NOT tied to mag16_types&4 (that bit stays the
	   old per-column masked fallback's own gate, off by default). */
	mag16_ir_walls_on = (mag16_types & 1) && m16ir_wallir_on;
	mag16_ir_masked_on = m16ir_maskir_on;
	mag16_ir_floor_on = m16ir_floorir_on;
	mag16_ir_slope_on = m16ir_slopeir_on;
	mag16_ir_2d_on = m16ir_2dir_on;
	buildprintf("mag16: Maggie spans on (types %d, pace %ld, wait %ld us)\n",
		mag16_types, pace_num, wait_us);
	if (dukestats) buildprintf("mag16: span IR flats %s skyir %s checkmode %s\n",
		mag16_ir_flats_on ? "on" : "off",
		mag16_ir_skyir_on ? "on" : "off",
		mag16_ir_checkmode ? "on" : "off");
	if (dukestats) buildprintf("mag16: span IR wallir %s maskir %s floorir %s\n",
		mag16_ir_walls_on ? "on" : "off",
		mag16_ir_masked_on ? "on" : "off",
		mag16_ir_floor_on ? "on" : "off");
	if (dukestats) buildprintf("mag16: span IR slopeir %s\n",
		mag16_ir_slope_on ? "on" : "off");
	if (dukestats) buildprintf("mag16: span IR 2dir %s\n",
		mag16_ir_2d_on ? "on" : "off");
	buildprintf("mag16: span IR poke variant %ld\n", poke_variant);
	buildprintf("mag16: stall probe mode %ld n %ld\n", stall_mode, stall_n);
	if (dukestats) buildprintf("mag16: auto-mip %s\n", mipmap_on ? "on" : "off");
	/*
	 * The MSC package is ~50 MB and mag16_init() runs from inside
	 * setvideomode(), i.e. after the screen is open but before anything
	 * has been drawn -- so that read used to sit under a blank/grey
	 * screen for its whole duration. Defer it on the FIRST init only;
	 * app_main puts the loading screen up and then calls
	 * mag16_load_cache(). Later inits (mode changes, which shut mag16
	 * down and re-init it) keep loading inline exactly as before.
	 */
	if (cache_defer_first) {
		cache_defer_first = 0;
		cache_pending = 1;
		buildprintf("mag16: sheet cache load deferred to the loading screen\n");
	} else {
		mag16_cache_init();
	}
	return 1;
}

/*
 * Perform the deferred first-time sheet-cache load. Idempotent, and a
 * no-op once the load has happened. mag16_sheet() also calls this if it
 * is ever reached with the load still pending, so a caller that forgets
 * degrades to a late load rather than to no cache at all -- without one,
 * every tile falls to the ~26 ms/tile runtime DXT1 builder.
 */
void mag16_load_cache(void)
{
	if (cache_pending) {
		cache_pending = 0;
		mag16_cache_init();
	}
	/* Unconditional: reached even when mag16_init() declined, which is the
	   whole point -- see hdt_pending. Both executables that link this
	   library call it after setgamemode(): src/game.c behind the loading
	   screen, engine/src/build.c right after setbrightness(). */
	mag16_hdt_load_if_pending();
}

/* Barrier statistics: how often it is asked, and how often it really syncs. */
static long stat_calls, stat_runs;

/*
 * D3 (Fas C PR1): per-lap barrier stats, reported and reset every demo lap
 * by mag16_ir_report(). Independent of stat_calls/stat_runs above, which
 * are session-cumulative and feed the shutdown-only line in
 * mag16_shutdown() -- that existing line must not change, so these do not
 * reuse or reset those counters.
 */
static long bar_lap_calls, bar_lap_expensive, bar_lap_irdrain;

/*
 * D3b (Fas C PR1b, owner request): accumulated CCC cycles spent inside the
 * expensive tail (sacrificial span + WaitBlit + optional spin, bracketed
 * below in mag16_barrier()) of every expensive barrier call this lap.
 * uint64_t, not long: at 101.35M ticks/s a handful of seconds of
 * accumulated wait over a lap already exceeds a 32-bit cycle count (same
 * overflow reasoning as game.c's 64-bit demobench accumulators). Per-lap,
 * reset alongside bar_lap_calls/expensive/irdrain -- NOT the same quantity
 * as the pre-existing `wait_us` above, which is a fixed DUKEMAGWAIT spin
 * configuration value, not a measurement.
 */
static uint64_t bar_lap_waitcyc;

/*
 * Discard-only counterpart to the bar_lap_* report in mag16_ir_report()
 * (Codex review finding on the Fas C PR1 diff): mag16_barrier() is called
 * unconditionally by a16.c/amilayer.c regardless of whether a demo
 * benchmark is active, so calls made before demobenchstart() (level-load
 * rendering) or during a demo later discarded via demobenchcancel() would
 * otherwise sit here and get folded into the NEXT lap's "mag16 barrier"
 * line. Called from game.c at the same points as db_ftreset()/
 * rotspr_reset().
 */
void mag16_barrier_statreset(void)
{
	bar_lap_calls = bar_lap_expensive = bar_lap_irdrain = 0;
	bar_lap_waitcyc = 0;
}

void mag16_shutdown(void)
{
	int i;

	/*
	 * S2 review round 2, P2-2: mag16_barrier()'s prologue drains the IR
	 * pool, but that call below is itself guarded on `batch_active`,
	 * which is normally false at shutdown -- meaning a pending IR run
	 * could otherwise survive `mag16_shutdown()` with its sheet about
	 * to be freed below and its `dest` about to point into a
	 * framebuffer that may already be gone. Drain unconditionally
	 * first, and disarm the kill-switch so nothing re-arms mid-teardown.
	 */
	mag16_ir_drain();
	mag16_ir_flats_on = 0;
	mag16_ir_walls_on = 0;
	mag16_ir_masked_on = 0;
	mag16_ir_floor_on = 0;
	mag16_ir_slope_on = 0;
	mag16_ir_2d_on = 0;

	if (batch_active)
		mag16_barrier();
	if (dukestats) buildprintf("mag16: barrier calls %ld, syncs %ld, wait %ld us\n",
		stat_calls, stat_runs, wait_us);
	{
		extern long t16_pairs_taken, t16_wrap_reject, t16_other_reject;
		extern long t16_mask_taken, t16_mask_wrap, t16_mask_other, t16_mask_nopic;
		extern long t16_mask_total, t16_mask_opq;
		extern int t16_maskdry, t16_maskopq;
		if (dukestats) buildprintf("tex16: pairs taken %ld, wrap-rejected %ld, other %ld\n",
			t16_pairs_taken, t16_wrap_reject, t16_other_reject);
		{
			extern void polyprobe_report(void);
			polyprobe_report();
		}
		/*
		 * wr18: this line printed four zeros in every log for months
		 * because nothing ever incremented the counters (section 39).
		 * It now states plainly when no measurement was taken.
		 */
		if (t16_maskdry > 0)
			if (dukestats) buildprintf("tex16 mask dry-run: pairs %ld | eligible %ld "
				"(opaque %ld) | wrap %ld other %ld nopic %ld | opq-route %s\n",
				t16_mask_total, t16_mask_taken, t16_mask_opq,
				t16_mask_wrap, t16_mask_other, t16_mask_nopic,
				t16_maskopq > 0 ? "ON" : "off");
		else
			if (dukestats) buildprintf("tex16 mask dry-run: NOT MEASURED "
				"(set DUKET16MASKDRY=1)\n");
	}
	/*
	 * premap.c's precache-time call is gated by magwall_on -- a flag for
	 * the unrelated library-based quad path (magpoly.c), not for whether
	 * the sheet cache was used. In a "RAW wall path, no maggie.library"
	 * configuration magwall_on never goes true, so that call never
	 * fires and the DUKESHEETDIFF verdict is silently lost even though
	 * the judge ran throughout the session. Report here too, once,
	 * before m16tab is torn down below -- mag16_sheetreport() already
	 * self-gates its diff section on sdiff_on, so this is a no-op extra
	 * line when DUKESHEETDIFF was never set.
	 */
	mag16_sheetreport();
	if (scene_open) {
		mag_end_scene();
		scene_open = 0;
	}
	if (Mag16Base) { CloseLibrary(Mag16Base); Mag16Base = NULL; }
	if (scratch_alloc) { FreeMem(scratch_alloc, 32 + 4096); scratch_alloc = NULL; }
	for (i = 0; i < M16SLOTS; i++) {
		/* D10: a RESIDENT slot's dxt1 points into the shared preload
		   arena (freed once, below) -- not its own AllocMem'd block. */
		if (m16tab[i].dxt1 && !m16tab[i].resident) {
			/* dxt1 points into an alloc with a stored base longword */
			ULONG *base = ((ULONG *)m16tab[i].dxt1) - 1;
			FreeMem((void *)base[0], (ULONG)base[-1]);
		}
		m16tab[i].picnum = 0;
		m16tab[i].dxt1 = NULL;
		m16tab[i].used = 0;
		m16tab[i].resident = 0;
	}
	m16bytes = 0; m16full = 0;
	/* D10: the preload arena is ONE allocation (the stash idiom stores
	   its own base/size, same as every per-sheet alloc above), freed once
	   here -- before the index, so "arena, then index" is the one
	   documented teardown order (msc_desc's pointers live inside
	   msc_index, not the arena, so there is no ordering DEPENDENCY
	   between the two frees, only this stated convention). */
	if (msc_arena) {
		ULONG *base = ((ULONG *)msc_arena) - 1;
		FreeMem((void *)base[0], (ULONG)base[-1]);
		msc_arena = NULL;
	}
	/* D7: the HD sidecar's arena, same one-allocation stash idiom. The
	   table is cleared FIRST so no sampler can hold a pointer into freed
	   memory even for the length of this function. */
	{
		int hp;
		for (hp = 0; hp < MAXTILES; hp++) {
			hd_tileoff[hp] = NULL;
			hd_w2[hp] = hd_h2[hp] = 0;
		}
		hd_tiles_resident = 0;
	}
	if (hd_arena) {
		ULONG *base = ((ULONG *)hd_arena) - 1;
		FreeMem((void *)base[0], (ULONG)base[-1]);
		hd_arena = NULL;
	}
	memset(msc_desc, 0, sizeof(msc_desc));
	if (msc_index) { FreeMem(msc_index, (ULONG)msc_count * sizeof(msc_entry)); msc_index = NULL; }
	if (msc_fh) { Close(msc_fh); msc_fh = 0; }
	msc_count = 0; msc_ok = 0;
	mag16_on = 0;
}

/*****************************************************************************/
/* Sheet cache                                                               */
/*****************************************************************************/

static int m16_ilog2(int v)
{
	int l = 0;
	while ((1 << l) < v) l++;
	return l;
}

/* msc_chainbytes/msc_geometry_ok/msc_entry_ok (D2/D6's fail-closed
   predicates) now come from msc_validate.h, included above -- shared
   verbatim with tools/msc_validate_host.c's host test. */

/*
 * The base-level repack + DXT1 encode: byte-identical to tools/sheetpack's
 * own base level (tasks/plan-s1-sheetpack.md decision 5) because it is the
 * SAME code the runtime builder always used, just factored out so the
 * DUKESHEETDIFF judge below can rebuild a sheet for comparison without
 * disturbing m16tab. dxt1 must point at a (s/4)^2*8-byte buffer. Returns
 * -1 on allocation failure (caller decides what that means).
 */
static int mag16_build_base(int picnum, int masked, int w, int hgt, int s,
	int padded, unsigned char *dxt1)
{
	unsigned char *img;
	const unsigned char *tile;
	int x, y;

	img = (unsigned char *)Bmalloc((ULONG)s * s);
	if (!img) return -1;

	/* Tile is column-major; replicate to the square sheet, row-major. */
	tile = (const unsigned char *)waloff[picnum];
	if (padded) {
		/* Copy once into the corner, transparent everywhere else. Nothing
		   addresses the padding unless a coordinate rounds past the tile,
		   and then transparent is exactly the right answer. */
		for (y = 0; y < s; y++) {
			unsigned char *row = img + (ULONG)y * s;
			if (y >= hgt) {
				memset(row, 255, (size_t)s);
				continue;
			}
			for (x = 0; x < w; x++)
				row[x] = tile[(ULONG)x * hgt + y];
			if (s > w) memset(row + w, 255, (size_t)(s - w));
		}
	} else {
		for (y = 0; y < s; y++) {
			unsigned char *row = img + (ULONG)y * s;
			int ty = ((hgt & (hgt - 1)) == 0) ? (y & (hgt - 1)) : (y % hgt);
			for (x = 0; x < s; x++)
				row[x] = tile[(ULONG)(x & (w - 1)) * hgt + ty];
		}
	}

	/*
	 * dxt1_encode wants tight RGB triplets; curpalettefaded is {r,g,b,f}.
	 * Maggie has no RGB colour key (confirmed by Gunnar -- see
	 * dxt1pack.h): mode 00 just draws the texture's decoded colour,
	 * black included. An unmasked (opaque) sheet passes transparent=-1
	 * so every texel is written; a masked sheet passes transparent=255
	 * so DXT1's OWN 3-colour mode (c0<=c1, index 3 unwritten) carries
	 * the transparency instead -- that is the real mechanism, not a
	 * colour key on RGB 0.
	 */
	{
		static uint8_t pal[768];
		int i;
		for (i = 0; i < 256; i++) {
			pal[i*3+0] = curpalettefaded[i].r;
			pal[i*3+1] = curpalettefaded[i].g;
			pal[i*3+2] = curpalettefaded[i].b;
		}
		dxt1_encode(dxt1, img, s, pal, masked ? 255 : -1);
	}
	Bfree(img);
	return 0;
}

/* DUKESHEETDIFF=1 (decision 10): on every cache hit, also run the runtime
   builder and memcmp the base level. Never fatal -- a failed comparison
   just isn't counted. */
static int sdiff_on = 0;
static long sdiff_compared, sdiff_mismatched;
static long sdiff_skipped_fade;	/* S5a Task 4: see the palfadedelta check below */
static long sdiff_skipped_hd;	/* hd-full D2: see the hdshift check below */
static int sdiff_nfirst;
static int sdiff_firstpic[5];
static long sdiff_firstoff[5];

static void mag16_sheetdiff_judge(int picnum, int masked, mag16sheet *sh)
{
	int s, w, hgt;
	ULONG dxtbytes;
	unsigned char *judgebuf;	/* NOT `scratch` -- that name is the global
					   depthDest slot (mag16.c:112); shadowing it
					   here is harmless today but a landmine. */

	if (!sdiff_on) return;
	/*
	 * hd-full D2: an HD entry's sheet was packed from 2x source art this
	 * runtime does not have -- mag16_build_base() can only ever rebuild the
	 * 1x ART tile, and it would do so at the HD sheet's (larger) size, so
	 * the memcmp below is guaranteed to "mismatch" on every HD entry. That
	 * is a property of the judge, not a divergence in the data. Skip and
	 * count, exactly like the fade window above.
	 */
	if (sh->hdshift != 0) { sdiff_skipped_hd++; return; }
	/*
	 * S5a Task 4: this judge rebuilds a fresh base level and memcmp's it
	 * against the cache-loaded sheet, which was baked from PALETTE.DAT's
	 * raw values -- identical to an unfaded palette, but NOT to
	 * curpalettefaded mid-fade. Comparing during a fade would report a
	 * tinted rebuild as a "mismatch" against the untinted cached sheet,
	 * which is a fade-window artifact, not a real divergence (this is
	 * exactly S1's unexplained 180/88 sheetdiff result). Skip and count
	 * instead of judging garbage.
	 */
	if (palfadedelta != 0) { sdiff_skipped_fade++; return; }
	if (!waloff[picnum]) return;	/* nothing loaded to compare against */

	w = tilesizx[picnum]; hgt = tilesizy[picnum];
	s = 1 << sh->log2size;
	dxtbytes = (ULONG)(s / 4) * (s / 4) * 8;

	judgebuf = (unsigned char *)AllocMem(dxtbytes, MEMF_ANY);
	if (!judgebuf) return;
	if (mag16_build_base(picnum, masked, w, hgt, s, sh->padded, judgebuf) != 0) {
		FreeMem(judgebuf, dxtbytes);
		return;
	}

	sdiff_compared++;
	if (memcmp(judgebuf, sh->dxt1, dxtbytes) != 0) {
		ULONG i;
		sdiff_mismatched++;
		for (i = 0; i < dxtbytes && sdiff_nfirst < 5; i++) {
			if (judgebuf[i] != sh->dxt1[i]) {
				sdiff_firstpic[sdiff_nfirst] = picnum;
				sdiff_firstoff[sdiff_nfirst] = (long)i;
				sdiff_nfirst++;
				break;
			}
		}
	}
	FreeMem(judgebuf, dxtbytes);
}

/* One 16-byte MSC2 index entry, big-endian on disk (decision D2). Layout
   unchanged from MSC1 except *offset is now payload-relative. */
static void msc_parse_entry(const UBYTE *e, unsigned short *picnum,
	unsigned char *pal, unsigned char *flags, unsigned char *log2size,
	unsigned char *mips, unsigned short *tw, unsigned short *th, ULONG *offset,
	unsigned char *hdshift)
{
	*picnum = (unsigned short)((e[0] << 8) | e[1]);
	*pal = e[2]; *flags = e[3]; *log2size = e[4]; *mips = e[5];
	/* byte 14 was "reserved" in MSC2; HD entries put the sheet's scale
	   step there. Old packages have 0, which reads as 1x. */
	*hdshift = e[14];
	*tw = (unsigned short)((e[6] << 8) | e[7]);
	*th = (unsigned short)((e[8] << 8) | e[9]);
	*offset = ((ULONG)e[10] << 24) | ((ULONG)e[11] << 16) | ((ULONG)e[12] << 8) | e[13];
}

/*
 * decision D3's artcrc engine + per-tile serialization: shared VERBATIM
 * with tools/sheetpack.c via msc_crc.h (Opus review round 2, P2 -- two
 * independently hand-typed copies of this logic could silently drift
 * apart; one included header cannot).
 */
#include "msc_crc.h"

/* Opus review round 3, P2: MSC_CRC_TILES (msc_crc.h) and MAXTILES
   (build.h) both bound the artcrc loop and MUST agree, or the runtime
   recomputes the CRC over a different tile range than the tool packed --
   every real package then fails the D3 check and the cache silently
   disables on all hardware. Caught at compile time instead of only by a
   hardware boot log. */
#if MAXTILES != MSC_CRC_TILES
#error "MAXTILES (build.h) and MSC_CRC_TILES (msc_crc.h) disagree -- see engine/src/msc_crc.h"
#endif

/*
 * D3 fix (Opus review round 1, P1): tilesizx[]/tilesizy[]/picanm[]/
 * palette[] are NOT stable for the life of the session -- src/game.c:7788
 * unconditionally zeroes tilesizx/tilesizy[MIRROR] right after loadpics()
 * on EVERY boot (a mirror tile's dimensions are irrelevant to its own
 * rendering, so the game clears them there), src/menues.c rewrites the
 * savegame-preview tile's size when a screenshot is captured, and
 * engine/src/engine.c's allocatepermanenttile() rewrites whichever tile
 * src/sector.c's view-screen code claims mid-level; src/premap.c:1777
 * zeroes palette[765..767] on the first level load. mag16_cache_init()
 * can run more than once per session (any screen-mode change calls
 * mag16_shutdown() then mag16_init() again) -- computing the artcrc from
 * the LIVE arrays at that later point would hash whatever mutations have
 * accumulated by then, not what tools/sheetpack.c actually packed from
 * the untouched ART/PALETTE.DAT files. mag16_snapshot_art() is called
 * exactly once, from src/game.c right after loadpics() succeeds and
 * before ANY of those mutations can occur, so the CRC input the runtime
 * sees is fixed for the whole session and matches the tool's exactly.
 */
static short snap_tilesizx[MAXTILES];
static short snap_tilesizy[MAXTILES];
static int   snap_picanm[MAXTILES];
static unsigned char snap_palette[768];
static int snap_taken;

void mag16_snapshot_art(void)
{
	int i;
	for (i = 0; i < MAXTILES; i++) {
		snap_tilesizx[i] = tilesizx[i];
		snap_tilesizy[i] = tilesizy[i];
		snap_picanm[i] = picanm[i];
	}
	memcpy(snap_palette, palette, 768);
	snap_taken = 1;
}

/*
 * D3: artcrc content ID, recomputed from the mag16_snapshot_art() snapshot
 * of tilesizx/tilesizy/picanm (build.h, MAXTILES==6144 on Amiga -- matching
 * tools/sheetpack.c's MSC_CRC_TILES exactly) and the raw (pre-<<2)
 * palette[768] bytes (build.h; populated by engine.c's loadpalette(),
 * kread(fil,palette,768) before any shift is applied), NOT the live
 * arrays -- see mag16_snapshot_art()'s comment. Same per-tile u16be/
 * u16be/u32be serialization as the tool, same trailing 768 bytes. If the
 * snapshot was somehow never taken, snap_* stays all-zero (BSS default),
 * which cannot match a real package's artcrc -- fails closed, not open.
 */
static ULONG mag16_artcrc(void)
{
	unsigned long crc = 0xFFFFFFFFUL;
	int i;
	msc_crc32_build_table();
	for (i = 0; i < MAXTILES; i++) {
		unsigned char tmp[8];
		msc_artcrc_tile_bytes(tmp, (unsigned int)snap_tilesizx[i],
			(unsigned int)snap_tilesizy[i], (unsigned long)snap_picanm[i]);
		crc = msc_crc32_update(crc, tmp, 8);
	}
	crc = msc_crc32_update(crc, snap_palette, 768);
	return (ULONG)(crc ^ 0xFFFFFFFFUL);
}

/*
 * Open PROGDIR:duke3d.msc (falling back to the current dir), validate the
 * 32-byte MSC2 header (decision D6) -- INCLUDING the artcrc content ID
 * (D3) -- and load a fail-closed-filtered index into memory, then fill
 * the direct descriptor table (D7). Missing or corrupt -> one buildprintf
 * line, msc_ok stays 0, mag16_sheet() falls back to the runtime builder
 * exactly as it does today. The file handle is kept open for the session
 * so mag16_sheet() can Seek+Read chains lazily, on demand.
 *
 * D3 timing: this runs strictly after tilesizx[]/tilesizy[]/picanm[] and
 * palette[] are fully populated. src/game.c's Startup() (which runs
 * loadpics() at src/game.c:7780 and, via initengine(), loadpalette() at
 * engine/src/engine.c:6994) completes and returns at src/game.c:8149,
 * strictly before setgamemode() at src/game.c:8210 opens the screen and
 * reaches mag16_init() -> mag16_cache_init() via
 * engine/src/amilayer.c:1899. So the eager (non-lazy) check below is
 * correct -- no first-mag16_sheet()-call fallback variant is needed.
 */
static void mag16_cache_init(void)
{
	char v[8];
	UBYTE hdr[32];
	BPTR fh;
	LONG flen;
	ULONG count, indexoff, payloadoff, payloadbytes, artcrc, i, kept;
	UBYTE *raw;
	msc_entry *idx;

	/* D3: a video-mode change shuts mag16 down and re-inits it, so this
	   function can run more than once per session. Reset the HD counters
	   here or the second run's line would report the sum of both loads. */
	msc_hd_seen = msc_hd_kept = 0;

	/*
	 * Read here, not lazily inside the judge, so DUKESHEETDIFF=1 with a
	 * missing/rejected cache file still shows up in mag16_sheetreport()
	 * as "0 compared" instead of printing nothing at all -- the judge
	 * can only ever run on a cache hit, but the report line should say
	 * whether it was ASKED to, not just whether it got the chance.
	 */
	if (GetVar((STRPTR)"DUKESHEETDIFF", v, sizeof(v), 0) > 0 && v[0] != '0')
		sdiff_on = 1;

	if (GetVar((STRPTR)"DUKESHEETCACHE", v, sizeof(v), 0) > 0 && v[0] == '0') {
		buildprintf("mag16: sheet cache disabled (DUKESHEETCACHE=0)\n");
		return;
	}

	fh = Open((STRPTR)"PROGDIR:duke3d.msc", MODE_OLDFILE);
	if (!fh) fh = Open((STRPTR)"duke3d.msc", MODE_OLDFILE);
	if (!fh) return;	/* no cache file: silent, today's behaviour */

	{
		/* D6: a v1 file gets its own specific message (the format changed
		   incompatibly, not just corrupted) before the generic bad-header
		   path below ever sees it -- checked on whatever was actually
		   read (>=4 bytes), so even a degenerate 16-byte, zero-entry MSC1
		   file (shorter than the 32-byte MSC2 header) still gets the v1
		   message rather than falling through to the generic one below. */
		LONG got = Read(fh, hdr, 32);
		if (got < 4) {
			buildprintf("mag16: duke3d.msc bad header, ignoring\n");
			Close(fh);
			return;
		}
		if (memcmp(hdr, "MSC1", 4) == 0) {
			buildprintf("mag16: duke3d.msc is v1, regenerate with sheetpack; "
				"sheet cache disabled\n");
			Close(fh);
			return;
		}
		if (got != 32 || memcmp(hdr, "MSC2", 4) != 0
		 || (((unsigned)hdr[4] << 8) | hdr[5]) < 2
		 || (((unsigned)hdr[4] << 8) | hdr[5]) > 3) {
		/* v2 = every entry is 1x. v3 = the package MAY carry HD entries
		   (hdshift in entry byte 14, which v2 left reserved). The packer
		   only stamps v3 when it actually wrote one, so a binary without
		   HD support still reads every v2 package and REFUSES a v3 one
		   rather than silently drawing HD sheets at 1x -- fails closed. */
			buildprintf("mag16: duke3d.msc bad header, ignoring\n");
			Close(fh);
			return;
		}
	}
	count        = ((ULONG)hdr[8]<<24) |((ULONG)hdr[9]<<16) |((ULONG)hdr[10]<<8) |hdr[11];
	indexoff     = ((ULONG)hdr[12]<<24)|((ULONG)hdr[13]<<16)|((ULONG)hdr[14]<<8)|hdr[15];
	payloadoff   = ((ULONG)hdr[16]<<24)|((ULONG)hdr[17]<<16)|((ULONG)hdr[18]<<8)|hdr[19];
	payloadbytes = ((ULONG)hdr[20]<<24)|((ULONG)hdr[21]<<16)|((ULONG)hdr[22]<<8)|hdr[23];
	artcrc       = ((ULONG)hdr[24]<<24)|((ULONG)hdr[25]<<16)|((ULONG)hdr[26]<<8)|hdr[27];

	Seek(fh, 0, OFFSET_END);
	flen = Seek(fh, 0, OFFSET_CURRENT);	/* old pos == the END we just seeked to */
	/* count is untrusted (file-supplied): check the division BEFORE
	   count*16, not after -- count*16 can wrap ULONG and defeat a
	   post-multiply bound check entirely (a corrupt/hostile count near
	   2^28 wraps to a tiny, easily-satisfied byte count). Line text
	   unchanged from the MSC1-era check this replaces (opus review round
	   1, P2: report lines are a hardware-log parser contract, plan
	   section 7 -- append, never reshape). */
	if (flen < 0 || (ULONG)flen < indexoff || count > ((ULONG)flen - indexoff) / 16) {
		buildprintf("mag16: duke3d.msc truncated index, ignoring\n");
		Close(fh);
		return;
	}
	/* D6: payloadoffset must be 2048-aligned and the payload region must
	   fit inside the file -- new checks for MSC2, so a new/distinct line
	   rather than folding into the index-truncation message above. */
	if (payloadoff % 2048 != 0
	 || (ULONG)flen < payloadoff || payloadbytes > (ULONG)flen - payloadoff) {
		buildprintf("mag16: duke3d.msc invalid payload region, ignoring\n");
		Close(fh);
		return;
	}

	/* D3: content ID check, full fail-closed on mismatch -- a stale
	   package (different ART/palette than what's loaded now) is not
	   trusted for a single entry, not just the ones that happen to look
	   wrong; there is no way to tell WHICH entries would be affected. */
	if (mag16_artcrc() != artcrc) {
		buildprintf("mag16: duke3d.msc artcrc mismatch (stale package for "
			"this ART/palette), sheet cache disabled\n");
		Close(fh);
		return;
	}

	if (Seek(fh, (LONG)indexoff, OFFSET_BEGINNING) < 0) {
		buildprintf("mag16: duke3d.msc seek to index failed, ignoring\n");
		Close(fh);
		return;
	}

	raw = (count > 0) ? (UBYTE *)AllocMem(count * 16, MEMF_ANY) : NULL;
	if (count > 0 && (!raw || Read(fh, raw, (LONG)(count * 16)) != (LONG)(count * 16))) {
		buildprintf("mag16: duke3d.msc index read failed, ignoring\n");
		if (raw) FreeMem(raw, count * 16);
		Close(fh);
		return;
	}

	/* Fail-closed (D6): count survivors first, so the kept array is
	   allocated at its own exact size (freed at that size). */
	kept = 0;
	for (i = 0; i < count; i++) {
		unsigned short picnum, tw, th;
		unsigned char pal, flags, log2size, mips, hdshift;
		ULONG offset;
		/* unsigned long, not ULONG: msc_validate.h's msc_entry_ok() takes
		   unsigned long* (portable, host-shared type) -- ULONG is Amiga's
		   exec/types.h typedef, a DISTINCT type from unsigned long on
		   this cross compiler despite being the same 32-bit width, which
		   -Wincompatible-pointer-types correctly flags for &chainbytes. */
		unsigned long chainbytes;
		msc_parse_entry(raw + i * 16, &picnum, &pal, &flags, &log2size, &mips, &tw, &th, &offset, &hdshift);
		if (hdshift) msc_hd_seen++;			/* D3 */
		if (msc_entry_ok(log2size, mips, tw, th, flags, hdshift, offset, payloadbytes, &chainbytes))
			kept++;
	}

	idx = (kept > 0) ? (msc_entry *)AllocMem(kept * sizeof(msc_entry), MEMF_ANY) : NULL;
	if (kept > 0 && !idx) {
		if (raw) FreeMem(raw, count * 16);
		Close(fh);
		return;
	}

	{
	ULONG counted = kept;
	kept = 0;
	for (i = 0; i < count && kept < counted; i++) {
		unsigned short picnum, tw, th;
		unsigned char pal, flags, log2size, mips, hdshift;
		ULONG offset;
		/* unsigned long, not ULONG: msc_validate.h's msc_entry_ok() takes
		   unsigned long* (portable, host-shared type) -- ULONG is Amiga's
		   exec/types.h typedef, a DISTINCT type from unsigned long on
		   this cross compiler despite being the same 32-bit width, which
		   -Wincompatible-pointer-types correctly flags for &chainbytes. */
		unsigned long chainbytes;
		msc_parse_entry(raw + i * 16, &picnum, &pal, &flags, &log2size, &mips, &tw, &th, &offset, &hdshift);
		if (!msc_entry_ok(log2size, mips, tw, th, flags, hdshift, offset, payloadbytes, &chainbytes)) continue;
		if (hdshift) msc_hd_kept++;			/* D3 */
		idx[kept].picnum = picnum; idx[kept].pal = pal; idx[kept].flags = flags;
		idx[kept].log2size = log2size; idx[kept].mips = mips;
		idx[kept].hdshift = hdshift;
		idx[kept].tw = tw; idx[kept].th = th; idx[kept].offset = offset;
		kept++;
	}
	}
	if (raw) FreeMem(raw, count * 16);

	msc_fh = fh;
	msc_index = idx;
	msc_count = (long)kept;
	msc_payloadoffset = payloadoff;
	msc_payloadbytes = payloadbytes;
	msc_ok = 1;
	buildprintf("mag16: sheet cache: %ld entries loaded from duke3d.msc (%lu dropped)\n",
		msc_count, (unsigned long)(count - kept));

	/*
	 * D7: direct descriptor table, one slot per (picnum, masked), pal==0
	 * only -- filled once here so mag16_cache_find() becomes an O(1)
	 * bounds-checked read instead of a binary search. Entries whose
	 * picnum is >= MAXTILES can never be looked up (mag16_sheet's own
	 * range check gates every call before mag16_cache_find is ever
	 * reached) and are skipped here so they can never be written out of
	 * msc_desc's bounds either.
	 */
	for (i = 0; i < (ULONG)kept; i++) {
		if (idx[i].pal != 0) continue;
		if ((unsigned)idx[i].picnum >= (unsigned)MAXTILES) continue;
		msc_desc[(unsigned)idx[i].picnum * 2 + ((idx[i].flags & MSC_MASKED) ? 1 : 0)] = &idx[i];
	}

	/*
	 * D8: whole-package preload into one permanent arena. DUKESHEETPRELOAD
	 * is the opt-out idiom (GetVar>0 && v[0]=='0' disables; anything else,
	 * including unset, leaves it on). ANY failure here (alloc, seek,
	 * short read) frees the arena and leaves msc_arena NULL -- today's
	 * lazy per-sheet mode via msc_fh is the fallback and stays fully
	 * functional either way (msc_fh is never closed by this block).
	 */
	if (GetVar((STRPTR)"DUKESHEETPRELOAD", v, sizeof(v), 0) > 0 && v[0] == '0') {
		buildprintf("mag16 msc2 preload: disabled (DUKESHEETPRELOAD=0)\n");
	} else {
		ULONG arenabytes = msc_payloadbytes + 2048 + 8;
		UBYTE *allocbase = (UBYTE *)AllocMem(arenabytes, MEMF_ANY);
		int ok = (allocbase != NULL);
		UBYTE *arena = NULL;

		if (ok) {
			arena = (UBYTE *)((((ULONG)allocbase + 8) + 2047) & ~2047UL);
			((ULONG *)arena)[-1] = (ULONG)allocbase;
			((ULONG *)arena)[-2] = arenabytes;
			ok = (Seek(msc_fh, (LONG)msc_payloadoffset, OFFSET_BEGINNING) >= 0);
		}
		if (ok) {
			UBYTE *dst = arena;
			ULONG remaining = msc_payloadbytes;

			mag16_load_what = "TEXTURE CACHE";
			mag16_load_total = (unsigned long)msc_payloadbytes
				+ mag16_hdt_filebytes();
			mag16_load_done = 0;
			while (remaining > 0 && ok) {
				LONG want = (remaining > 256U * 1024U) ? (LONG)(256U * 1024U) : (LONG)remaining;
				LONG got = Read(msc_fh, dst, want);
				if (got != want) { ok = 0; break; }
				dst += got;
				remaining -= (ULONG)got;
				mag16_load_done += (unsigned long)got;
				if (mag16_chunk_hook) mag16_chunk_hook();
			}
		}
		if (ok) {
			UBYTE *p = arena;
			ULONG left = msc_payloadbytes;
			while (left > 0) {
				ULONG len = left;
				CachePreDMA((APTR)p, &len, DMA_ReadFromRAM);
				if (len == 0 || len > left) break;	/* defensive: never spin forever */
				p += len;
				left -= len;
			}
			/*
			 * Codex review: a broken-out-of sweep (len==0/len>left) used
			 * to fall through to success regardless, publishing an arena
			 * with an UNFLUSHED tail -- Maggie's DMA reads of that region
			 * could then see stale CPU-cache-line contents rather than
			 * what was just Read() into it (the exact class of bug this
			 * project's cache-coherency history warns about repeatedly).
			 * `left != 0` here means the sweep did not cover the whole
			 * arena; treat that as a preload failure like any other.
			 */
			if (left == 0) {
				msc_arena = arena;
				buildprintf("mag16 msc2 preload: %u KB arena\n",
					(unsigned)(msc_payloadbytes >> 10));
			} else {
				ok = 0;
			}
		}
		if (!ok && allocbase) {
			FreeMem(allocbase, arenabytes);
		}
	}

	/*
	 * hd-full D3: one line, once, right after preload -- the "never
	 * silently fall back" instrument. kept/seen: any shortfall means index
	 * records that claimed HD art were rejected by msc_entry_ok() and those
	 * tiles will be served 1x by the runtime builder instead. A package
	 * with no HD art at all prints 0/0, which is itself the evidence that
	 * the 1x arm of an A/B really was the 1x package.
	 */
	buildprintf("mag16 hd: %ld/%ld hd entries resident\n", msc_hd_kept, msc_hd_seen);
}

/*****************************************************************************/
/* duke3d.hdt -- CPU-side 2x indexed art (plan hd-full D7)                   */
/*****************************************************************************/

/*
 * The sidecar to duke3d.msc: the same 2x art the packer put into the DXT1
 * sheets, kept in the index domain so the CPU samplers that Maggie never
 * reaches (translucent walls and sprites, floor sprites on the CPU arm,
 * slopes, the whole dorotatesprite family) can draw it too -- with palookup
 * shading and the pal != 0 index remaps applying unchanged, which is what no
 * DXT1 path can offer a palette-variant enemy.
 *
 * FAIL-CLOSED WHOLE-FILE. Container layout is engine/src/hdart.h's, shared
 * verbatim with tools/sheetpack.c. Anything wrong -- magic, version, a
 * reserved field, the artcrc, the file length, an out-of-range or
 * out-of-order picnum, an offset or size that does not match the ART tile,
 * a short read -- refuses the ENTIRE file with one line and leaves every
 * hd_tileoff[] NULL. There is no partial trust: a sidecar whose geometry
 * disagrees with the running ART is a sidecar built for a different GRP, and
 * the per-entry dimensions are IMPLIED rather than stored precisely so that
 * disagreement is detectable instead of guessable.
 *
 * A missing file is silent and changes nothing (D12: with no duke3d.hdt
 * present, every HD arm in a16.c is data-gated off and output is
 * byte-identical to hd-full PR 1).
 *
 * Geometry is validated against the SNAPSHOT arrays, the same ones
 * mag16_artcrc() hashes, so a matching artcrc already proves the snapshot is
 * the ART the packer saw. The live tilesizx[]/tilesizy[] are then required
 * to agree with the snapshot before an entry is published, and hd_w2/hd_h2
 * record what was validated -- see their declaration.
 *
 * The payload is ONE permanent AllocMem arena with the base/size stash
 * before it (F15/corrected F16: never waloff, never cache1d).
 */
static void hdt_refuse(BPTR fh, UBYTE *idx, ULONG idxbytes, int reason)
{
	int i;
	for (i = 0; i < MAXTILES; i++) {
		hd_tileoff[i] = NULL;
		hd_w2[i] = hd_h2[i] = 0;
	}
	hd_tiles_resident = 0;
	if (idx) FreeMem(idx, idxbytes);
	if (fh) Close(fh);
	if (hd_arena) {
		ULONG *base = ((ULONG *)hd_arena) - 1;
		FreeMem((void *)base[0], (ULONG)base[-1]);
		hd_arena = NULL;
	}
	buildprintf("mag16 hdt: duke3d.hdt refused (%s), CPU HD off\n",
		hdt_reason(reason));
}

static void mag16_hdt_init(void)
{
	UBYTE hdr[HDT_HDRBYTES];
	UBYTE *idx = NULL;
	ULONG idxbytes = 0;
	BPTR fh;
	LONG flen;
	/* unsigned long, not ULONG: hdt_header_ok/hdt_entry_ok take
	   `unsigned long *`, and on this target ULONG is `unsigned int` -- the
	   same width but a different type, which is a warning the tree does not
	   otherwise have. */
	unsigned long count = 0, payloadbytes = 0, expect = 0, i;
	long lastpic = -1;
	UBYTE *allocbase, *arena;
	ULONG arenabytes;
	int reason;
	char v[8];

	/* A video-mode change shuts mag16 down and re-inits it, so this can run
	   more than once per session -- start from a clean table every time
	   (the same reason mag16_cache_init() resets its HD counters). */
	for (i = 0; i < (unsigned long)MAXTILES; i++) {
		hd_tileoff[i] = NULL;
		hd_w2[i] = hd_h2[i] = 0;
	}
	hd_tiles_resident = 0;
	hd_slope_calls = hd_vline_cols = hd_flat_spans = 0;
	hd_fspr_spans = hd_rotspr_spans = hd_vline_mixed = 0;
	if (hd_arena) {
		ULONG *base = ((ULONG *)hd_arena) - 1;
		FreeMem((void *)base[0], (ULONG)base[-1]);
		hd_arena = NULL;
	}

	/* Value-tested, not existence-tested (lessons 2026-08-18): DUKEHDT=0
	   is the kill switch, anything else -- including unset -- leaves it on. */
	if (GetVar((STRPTR)"DUKEHDT", v, sizeof(v), 0) > 0 && v[0] == '0') {
		buildprintf("mag16 hdt: disabled (DUKEHDT=0)\n");
		return;
	}

	fh = Open((STRPTR)"PROGDIR:duke3d.hdt", MODE_OLDFILE);
	if (!fh) fh = Open((STRPTR)"duke3d.hdt", MODE_OLDFILE);
	if (!fh) return;		/* absent: silent, zero behaviour change */

	if (Read(fh, hdr, HDT_HDRBYTES) != HDT_HDRBYTES) {
		hdt_refuse(fh, NULL, 0, HDT_BAD_LENGTH); return;
	}
	Seek(fh, 0, OFFSET_END);
	flen = Seek(fh, 0, OFFSET_CURRENT);	/* old pos == the END we just seeked to */
	if (flen < 0) { hdt_refuse(fh, NULL, 0, HDT_BAD_LENGTH); return; }

	reason = hdt_header_ok(hdr, (unsigned long)flen,
		(unsigned long)mag16_artcrc(), (unsigned long)MAXTILES,
		&count, &payloadbytes);
	if (reason != HDT_OK) { hdt_refuse(fh, NULL, 0, reason); return; }

	idxbytes = (ULONG)(count * (unsigned long)HDT_ENTBYTES);
	idx = (UBYTE *)AllocMem(idxbytes, MEMF_ANY);
	if (!idx) {
		buildprintf("mag16 hdt: out of memory (index), CPU HD off\n");
		Close(fh);
		return;
	}
	if (Seek(fh, HDT_HDRBYTES, OFFSET_BEGINNING) < 0
	 || Read(fh, idx, (LONG)idxbytes) != (LONG)idxbytes) {
		hdt_refuse(fh, idx, idxbytes, HDT_BAD_LENGTH); return;
	}

	/*
	 * Pass 1: validate the WHOLE index before a byte of payload is read.
	 * Geometry is checked against the SNAPSHOT arrays, the same ones
	 * mag16_artcrc() hashes, so a matching artcrc already proves the
	 * snapshot is the ART the packer saw.
	 */
	for (i = 0; i < count; i++) {
		const UBYTE *e = idx + i * HDT_ENTBYTES;
		unsigned long picnum = hdt_be16(e);
		int aw = 0, ah = 0;

		if (picnum < (unsigned long)MAXTILES) {
			aw = snap_tilesizx[picnum];
			ah = snap_tilesizy[picnum];
		}
		reason = hdt_entry_ok(e, lastpic, expect, payloadbytes, aw, ah,
			(unsigned long)MAXTILES, &expect, &lastpic);
		if (reason != HDT_OK) { hdt_refuse(fh, idx, idxbytes, reason); return; }
	}
	if (expect != payloadbytes) {
		hdt_refuse(fh, idx, idxbytes, HDT_BAD_GEOMETRY); return;
	}

	/* One permanent arena, stash idiom (mag16_shutdown frees it). */
	arenabytes = (ULONG)(payloadbytes + 8);
	allocbase = (UBYTE *)AllocMem(arenabytes, MEMF_ANY);
	if (!allocbase) {
		buildprintf("mag16 hdt: out of memory (%lu KB arena), CPU HD off\n",
			(unsigned long)(payloadbytes >> 10));
		FreeMem(idx, idxbytes);
		Close(fh);
		return;
	}
	arena = allocbase + 8;
	((ULONG *)arena)[-1] = (ULONG)allocbase;
	((ULONG *)arena)[-2] = arenabytes;
	hd_arena = arena;

	{
		UBYTE *dst = arena;
		ULONG remaining = (ULONG)payloadbytes;

		/*
		 * Only the LABEL changes here. The totals are deliberately left
		 * alone: they already cover this payload (the msc phase added this
		 * file's length), and resetting them is what made the bar start
		 * over halfway through the startup.
		 */
		mag16_load_what = "HIGH DETAIL ART";
		if (mag16_load_total < (unsigned long)payloadbytes) {
			/* No msc phase ran (no cache file): this read is all there is. */
			mag16_load_total = (unsigned long)payloadbytes;
			mag16_load_done = 0;
		} else {
			/*
			 * The total the msc phase set counts this sidecar's whole FILE
			 * (mag16_hdt_filebytes() -- a Seek to the end), and
			 * hdt_header_ok() enforces
			 *   filelen == HDT_HDRBYTES + count*HDT_ENTBYTES + payloadbytes.
			 * The loop below only counts the PAYLOAD, so `done` finished
			 * short by exactly the header plus the index -- 20 + 8*count
			 * bytes, 28308 for the 3536-tile sidecar. Against a ~250 MB
			 * total that is 0.01%, invisible on the bar but fatal to the
			 * percentage: it is a truncating divide, so any shortfall at
			 * all, however small, reads as 99% and 100% could never appear.
			 * Those bytes ARE read from the file (the header read above and
			 * the index read after it), so count them.
			 */
			mag16_load_done += (unsigned long)HDT_HDRBYTES + (unsigned long)idxbytes;
		}
		while (remaining > 0) {
			LONG want = (remaining > 256U * 1024U) ? (LONG)(256U * 1024U) : (LONG)remaining;
			LONG got = Read(fh, dst, want);
			if (got != want) {
				hdt_refuse(fh, idx, idxbytes, HDT_BAD_LENGTH); return;
			}
			dst += got;
			remaining -= (ULONG)got;
			mag16_load_done += (unsigned long)got;
			if (mag16_chunk_hook) mag16_chunk_hook();
		}
	}

	/*
	 * Pass 2: publish. An entry whose LIVE tile dimensions have moved away
	 * from the snapshot the payload was built for is skipped rather than
	 * refusing the file -- src/game.c zeroes tilesizx/tilesizy[MIRROR] on
	 * every boot, which is a legitimate single-tile difference and not a
	 * reason to lose HD art for the other few thousand.
	 */
	for (i = 0; i < count; i++) {
		const UBYTE *e = idx + i * HDT_ENTBYTES;
		unsigned long picnum = hdt_be16(e);
		unsigned long offset = hdt_be32(e + 4);
		int aw = snap_tilesizx[picnum], ah = snap_tilesizy[picnum];

		if (tilesizx[picnum] != (short)aw || tilesizy[picnum] != (short)ah)
			continue;
		hd_tileoff[picnum] = arena + offset;
		hd_w2[picnum] = (unsigned short)hdt_dim2(aw);
		hd_h2[picnum] = (unsigned short)hdt_dim2(ah);
		hd_tiles_resident++;
	}

	FreeMem(idx, idxbytes);
	Close(fh);

	/*
	 * D7's report line. `resident` is what the samplers can actually reach,
	 * `indexed` what the file offered -- a shortfall means a tile whose ART
	 * moved since the sidecar was packed. Unlike `mag16 hd: kept/seen`,
	 * which describes the sheet INDEX, this describes what is SERVED: the
	 * CPU arms are not brightness-gated, so they keep drawing HD at
	 * curbrightness != 0 where the sheet cache is bypassed entirely.
	 */
	buildprintf("mag16 hdt: %ld/%lu tiles resident, %lu KB arena\n",
		hd_tiles_resident, (unsigned long)count,
		(unsigned long)(payloadbytes >> 10));
}

/* D7: direct full-key index into the descriptor table filled by
   mag16_cache_init(), one slot per (picnum, masked); bounds-checked so a
   bad picnum (defensive -- mag16_sheet's own range check already gates
   every real call site) cannot read outside msc_desc. */
static msc_entry *mag16_cache_find(int picnum, int masked)
{
	if (!msc_ok) return NULL;
	if ((unsigned)picnum >= (unsigned)MAXTILES) return NULL;
	return msc_desc[(unsigned)picnum * 2 + (masked ? 1 : 0)];
}

mag16sheet *mag16_sheet(int picnum, int masked)
{
	unsigned int h;
	int w, hgt, logw, logh, s, log2s, padded;
	unsigned char *dxt1;
	ULONG allocbytes, dxtbytes;
	UBYTE *alloc;

	/* Direct full-key index: one slot per (picnum, masked), no hash, no
	   probe limit. An out-of-range picnum cannot be indexed. */
	if ((unsigned)picnum >= MAXTILES) { m16_decl_ineligible++; return NULL; }

	/*
	 * Safety net: never build tiles by hand because the deferred cache
	 * load was skipped. See mag16_load_cache().
	 *
	 * mag16_nolazy suspends it for ONE frame -- the loading screen that
	 * game.c puts up before pulling the load deliberately. Without this
	 * escape the first draw of that very frame trips this net and performs
	 * the whole 182 MB + 68 MB load inside rotatesprite, so the artwork
	 * reaches the display only after the wait it exists to cover; the
	 * screen sat grey (with the mouse pointer still on it, because no flip
	 * had happened yet) for the entire load. Declining here sends that one
	 * draw down the CPU path, which is what a single opaque 320x200 overlay
	 * wants anyway.
	 */
	if (cache_pending) {
		if (mag16_nolazy) { m16_decl_ineligible++; return NULL; }
		mag16_load_cache();
	}

	/*
	 * A non-stock base palette (titlepal on the logo screen,
	 * waterpal/slimepal underwater, endingpal) invalidates every sheet:
	 * sheet pixels are RGB565 baked from curpalettefaded at build time,
	 * so they keep stock-palette colours while the rest of the frame is
	 * drawn in the new one. That is what miscoloured the "Duke Nukem 3D"
	 * logo text once Fas C PR3 routed masked 2D sprites through sheets
	 * (846ed26 added the gate, 3705c13 defaulted it on).
	 *
	 * Decline while such a palette is installed and let the CPU kernels
	 * draw instead -- a16 rebuilds its LUTs off a16_palette_version
	 * (a16.c:147) and so tracks the swap exactly.
	 *
	 * Deliberately AHEAD of the cached-slot return and the MSC-cache
	 * serve below: an already-resident sheet is just as stale as a new
	 * one, and the MSC path returns before the palfadedelta guard.
	 *
	 * Decline rather than evict-and-rebuild (the idiom used just below
	 * for a brightness change): a base-palette swap is gameplay
	 * frequent, and a player bobbing at a water surface would otherwise
	 * rebuild every drawn sheet twice a second. Writing no slot means
	 * the first frame back on the stock palette just builds normally.
	 */
	if (!curpalisdefault) { m16_decl_basepal++; return NULL; }
	h = (unsigned int)picnum * 2 + (masked ? 1 : 0);
	if (m16tab[h].used) {
		if (m16tab[h].dxt1) {
			if (m16tab[h].brightness == (unsigned char)curbrightness)
				return &m16tab[h];
			/*
			 * S5a Task 4: brightness eviction -- a rebuild through the
			 * normal cache-then-build path below, NOT a decline (judge-
			 * independence: no m16_decl_* counter here). Free the stale
			 * sheet via the same scheme mag16_shutdown() uses, account
			 * the bytes back out with mag16_sheetreport()'s own formula,
			 * clear the slot, and fall through to rebuild it correctly
			 * for the current brightness.
			 *
			 * MSC2 Task 4 (D10): a RESIDENT slot's dxt1 points into the
			 * shared preload arena, not its own AllocMem'd block -- there
			 * is nothing to FreeMem and nothing was ever charged against
			 * m16bytes for it (D9). Just clear the slot in that case.
			 */
			if (m16tab[h].resident) {
				m16tab[h].used = 0;
				m16tab[h].dxt1 = NULL;
				m16tab[h].resident = 0;
			} else {
				ULONG *base = ((ULONG *)m16tab[h].dxt1) - 1;
				ULONG freedbytes = (m16tab[h].mips > 0)
					? msc_chainbytes(m16tab[h].log2size, m16tab[h].mips)
					: (ULONG)(1 << m16tab[h].log2size)
					  * (ULONG)(1 << m16tab[h].log2size) / 2;
				FreeMem((void *)base[0], (ULONG)base[-1]);
				m16bytes -= freedbytes;
				m16tab[h].used = 0;
				m16tab[h].dxt1 = NULL;
			}
		} else {
			m16_decl_negative++;	/* remembered "cannot be sheeted" */
			return NULL;
		}
	}
	/*
	 * S1 sheetpack cache (decision D7 lookup): consult the offline-packed
	 * index on every m16tab miss, before either the budget wall or the
	 * runtime builder below. MSC2 Task 4 (D9): this lookup, AND the
	 * resident-arena serve it can satisfy, are placed BEFORE the m16full
	 * check -- extending the S5a Task 3 contract ("budget never blocks
	 * lookup of resident data") to the permanent preload arena. The
	 * budget wall still gates the two allocating paths below it: the lazy
	 * per-sheet MSC load and the runtime builder.
	 */
	{
		/*
		 * The cache's palette is baked at PALETTE.DAT's raw values
		 * (decision 5) -- identical to curpalette, and to
		 * curpalettefaded ONLY at curbrightness==0 (britable[0] is the
		 * lone identity row; every other row is a real gamma curve,
		 * engine.c:6219-6229). Away from brightness 0 a cache hit's
		 * baked colours would visibly diverge from a runtime-built
		 * sheet's on the very same frame, on a normal, menu-exposed
		 * setting (Brightness slider / F11). Treat any other
		 * brightness as a miss: the runtime builder below already
		 * reads curpalettefaded and is correct at every brightness, so
		 * this only costs the ~26ms/tile build the cache exists to
		 * avoid, once per tile, at non-default brightness.
		 */
		msc_entry *ce = (curbrightness == 0) ? mag16_cache_find(picnum, masked) : NULL;
		/*
		 * The cache was packed against SOME copy of the ART data; the
		 * one loaded now might not match (a different addon/mod, or a
		 * stale .msc left over from a previous install). tw/th are the
		 * cheap, sufficient proof they agree -- everything else in the
		 * entry (log2size, padded, the chain itself) was derived from
		 * tw/th by the same formula on both sides, so if those match,
		 * the rest is consistent by construction. Skipping this check
		 * let a size-mismatched entry overrun mag16_build_base's repack
		 * (in the DUKESHEETDIFF judge) and desync logw/logh from the
		 * live tile, corrupting the flat-path renderer.
		 */
		if (ce && (ce->tw != tilesizx[picnum] || ce->th != tilesizy[picnum]))
			ce = NULL;

		if (ce && msc_arena) {
			/*
			 * D9: resident-arena serve. dxt1 points straight into the
			 * preloaded payload -- no AllocMem, no Seek/Read (the whole
			 * arena was already read once at preload time), no
			 * CachePreDMA (ditto), no m16bytes charge, no budget check.
			 */
			m16tab[h].used = 1;
			m16tab[h].brightness = (unsigned char)curbrightness;
			m16tab[h].picnum = picnum;
			m16tab[h].masked = masked;
			m16tab[h].dxt1 = msc_arena + ce->offset;
			m16tab[h].log2size = ce->log2size;
			m16tab[h].padded = (ce->flags & MSC_PADDED) ? 1 : 0;
			m16tab[h].tw = ce->tw;
			m16tab[h].th = ce->th;
			m16tab[h].mips = ce->mips;
			m16tab[h].hdshift = ce->hdshift;
			m16tab[h].resident = 1;
			if (m16tab[h].padded) {
				m16tab[h].logw = m16tab[h].logh = -1;
			} else {
				m16tab[h].logw = m16_ilog2(ce->tw);
				m16tab[h].logh = ((ce->th) & (ce->th - 1)) ? -1 : m16_ilog2(ce->th);
			}
			m16_msc_resident++;
			mag16_sheetdiff_judge(picnum, masked, &m16tab[h]);
			return &m16tab[h];
		}

		/*
		 * S5a Task 3 (Codex P1): the budget wall blocks NEW allocations,
		 * never a lookup of data already resident -- placed here, after
		 * the slot lookup at the top of this function AND the resident-
		 * arena serve just above, so a hit on an already-built slot, a
		 * negative slot, or resident MSC data always returns regardless
		 * of m16full. Only the lazy MSC cache-load path and the runtime
		 * builder below can still trip it.
		 */
		if (m16full) { m16_decl_full++; return NULL; }

		if (ce) {
			/* msc_arena == NULL (preload off/failed, or this is an
			   entry the preload never covered): lazy per-sheet load,
			   exactly as MSC1/S1 always did -- one AllocMem'd block,
			   Seek+Read, CachePreDMA, charged against m16bytes/the
			   budget. */
			ULONG chainbytes = msc_chainbytes(ce->log2size, ce->mips);
			ULONG cballoc = chainbytes + 2048 + 8;
			UBYTE *calloc_;
			if (m16bytes + chainbytes > m16bytes_max) {
				m16full = 1; m16_decl_full++; return NULL;
			}
			calloc_ = (UBYTE *)AllocMem(cballoc, MEMF_ANY);
			/* Transient (Task 3): a dropped AllocMem must not wall off
			   the sheet path for the rest of the session. */
			if (!calloc_) { m16_decl_allocfail++; return NULL; }
			{
				unsigned char *cdxt1 = (unsigned char *)((((ULONG)calloc_ + 8) + 2047) & ~2047UL);
				((ULONG *)cdxt1)[-1] = (ULONG)calloc_;
				((ULONG *)cdxt1)[-2] = cballoc;

				/* D2: ce->offset is payload-relative; the absolute file
				   position is msc_payloadoffset + ce->offset (D9's lazy-
				   mode note -- this Seek target changed the moment the
				   on-disk offset semantics did, independent of whether
				   an arena exists). */
				if (Seek(msc_fh, (LONG)(msc_payloadoffset + ce->offset), OFFSET_BEGINNING) < 0
				 || Read(msc_fh, cdxt1, (LONG)chainbytes) != (LONG)chainbytes) {
					FreeMem(calloc_, cballoc);
					buildprintf("mag16: sheet cache read failed for picnum %d, "
						"falling back to runtime build\n", picnum);
					/* fall through to the runtime builder below */
				} else {
					ULONG flushlen = chainbytes;
					CachePreDMA((APTR)cdxt1, &flushlen, DMA_ReadFromRAM);

					m16bytes += chainbytes;
					if (m16bytes > m16bytes_peak) m16bytes_peak = m16bytes;
					m16tab[h].used = 1;
					m16tab[h].brightness = (unsigned char)curbrightness;
					m16tab[h].picnum = picnum;
					m16tab[h].masked = masked;
					m16tab[h].dxt1 = cdxt1;
					m16tab[h].log2size = ce->log2size;
					m16tab[h].padded = (ce->flags & MSC_PADDED) ? 1 : 0;
					m16tab[h].tw = ce->tw;
					m16tab[h].th = ce->th;
					m16tab[h].mips = ce->mips;
					m16tab[h].hdshift = ce->hdshift;
					m16tab[h].resident = 0;
					if (m16tab[h].padded) {
						m16tab[h].logw = m16tab[h].logh = -1;
					} else {
						m16tab[h].logw = m16_ilog2(ce->tw);
						m16tab[h].logh = ((ce->th) & (ce->th - 1)) ? -1 : m16_ilog2(ce->th);
					}

					m16_msc_lazy++;
					mag16_sheetdiff_judge(picnum, masked, &m16tab[h]);
					return &m16tab[h];
				}
			}
		}
	}

	/*
	 * Width must stay a power of two (u wraps on the sheet), but the height
	 * need not: Duke's parallax sky is 128x300, and rejecting it kept the
	 * single most expensive phase at 640 on the CPU. A non-pow2 tile is
	 * replicated modulo its real height, so the sheet is correct until v
	 * walks past the sheet edge -- beyond a tile repeat, which sky never
	 * reaches. logw/logh go to -1 so the flat path (which needs true log2
	 * sizes, and only ever sees pow2 tiles) can never pick such a sheet up.
	 */
	w = tilesizx[picnum]; hgt = tilesizy[picnum];
	/*
	 * Section 69. A MASKED tile may have any width: it is a sprite, it is
	 * drawn once across its own width, and it never wraps -- so the
	 * power-of-two rule, which exists only so that u can wrap on the sheet
	 * (see the note above), does not apply to it. Such a tile is PADDED
	 * into the next power-of-two square with transparent texels around it.
	 */
	padded = masked && ((w & (w-1)) || (hgt & (hgt-1)));
	if (w < 1 || hgt < 1 || w > 1024 || hgt > 1024
	 || (!padded && (w & (w-1))) || waloff[picnum] == 0) {
		m16tab[h].used = 1;
		m16tab[h].picnum = picnum; m16tab[h].masked = masked;
		m16tab[h].dxt1 = NULL;
		m16_decl_ineligible++;
		return NULL;
	}

	/*
	 * S5a Task 4: palette-staleness guard. setpalettefade() writes tints
	 * into curpalettefaded (engine.c), and mag16_build_base bakes
	 * curpalettefaded -- a sheet built while a damage-flash/pickup/water
	 * fade is in progress is permanently tinted (no version stamp on the
	 * sheet to catch it later; S1's 180/88 sheetdiff mismatches were
	 * hardware evidence builds DO sample tinted palettes). Decline
	 * without writing a slot (no negative entry) so the very next
	 * un-faded frame just tries again and builds normally.
	 */
	if (palfadedelta != 0) { m16_decl_fade++; return NULL; }

	s = 32;
	while (s < w || s < hgt) s <<= 1;
	log2s = 0; while ((1 << log2s) < s) log2s++;
	if (padded) {
		/* Not pow2 tile sizes: keep the flat path, which needs true logs,
		   from ever picking this sheet up. */
		logw = logh = -1;
	} else {
	logw = 0; while ((1 << logw) < w) logw++;
	if (hgt & (hgt-1)) {
		logh = -1;
	} else {
		logh = 0; while ((1 << logh) < hgt) logh++;
	}
	}

	dxtbytes = (ULONG)(s / 4) * (s / 4) * 8;
	if (m16bytes + dxtbytes > m16bytes_max) {
		m16full = 1; m16_decl_full++; return NULL;
	}

	/* 2048-aligned DXT1 block, with the raw base + size stashed before it. */
	allocbytes = dxtbytes + 2048 + 8;
	alloc = (UBYTE *)AllocMem(allocbytes, MEMF_ANY);
	/* Transient (Task 3): a dropped AllocMem/build must not wall off the
	   sheet path for the rest of the session -- only the byte budget
	   (above) is a sticky, structural wall. */
	if (!alloc) { m16_decl_allocfail++; return NULL; }
	dxt1 = (unsigned char *)((((ULONG)alloc + 8) + 2047) & ~2047UL);
	((ULONG *)dxt1)[-1] = (ULONG)alloc;
	((ULONG *)dxt1)[-2] = allocbytes;

	if (mag16_build_base(picnum, masked, w, hgt, s, padded, dxt1) != 0) {
		FreeMem(alloc, allocbytes);
		m16_decl_allocfail++; return NULL;
	}

	{
		ULONG flushlen = dxtbytes;
		CachePreDMA((APTR)dxt1, &flushlen, DMA_ReadFromRAM);
	}

	m16bytes += dxtbytes;
	if (m16bytes > m16bytes_peak) m16bytes_peak = m16bytes;
	m16tab[h].used = 1;
	m16tab[h].brightness = (unsigned char)curbrightness;
	m16tab[h].picnum = picnum;
	m16tab[h].masked = masked;
	m16tab[h].dxt1 = dxt1;
	m16tab[h].log2size = log2s;
	m16tab[h].logw = logw;
	m16tab[h].logh = logh;
	m16tab[h].padded = padded;
	m16tab[h].tw = w;
	m16tab[h].th = hgt;
	m16tab[h].mips = 0;		/* runtime build: base level only (decision 7) */
	m16tab[h].hdshift = 0;	/* runtime build is always 1x */
	return &m16tab[h];
}

/*
 * What sizes do we actually hand Maggie? The rules above are one thing; the
 * distribution a real map produces is another, and only the second tells you
 * whether a size limit is worth widening. Called from premap.c once the
 * precache loop has built every sheet the level needs.
 */
/*
 * DUKEDUMPTILE=1: write the first few NON-power-of-two-width tiles the level
 * loads as 32-bit TGA with alpha, so a sprite can be looked at outside the
 * game. Index 255 is Build's transparent index and becomes alpha 0.
 * Build stores tiles COLUMN-major (tile[x*h + y]); the TGA is row-major.
 */
void mag16_dumptile(int picnum, const char *name)
{
	const unsigned char *tile = (const unsigned char *)waloff[picnum];
	int w = tilesizx[picnum], h = tilesizy[picnum];
	unsigned char hdr[18], *row;
	BPTR fh;
	int x, y;

	if (!tile || w < 1 || h < 1) return;
	row = (unsigned char *)AllocVec((ULONG)w * 4, MEMF_ANY);
	if (!row) return;
	fh = Open((STRPTR)name, MODE_NEWFILE);
	if (!fh) { FreeVec(row); return; }

	for (x = 0; x < 18; x++) hdr[x] = 0;
	hdr[2]  = 2;					/* uncompressed truecolour */
	hdr[12] = (unsigned char)(w & 255);
	hdr[13] = (unsigned char)((w >> 8) & 255);
	hdr[14] = (unsigned char)(h & 255);
	hdr[15] = (unsigned char)((h >> 8) & 255);
	hdr[16] = 32;
	hdr[17] = 8;					/* 8 alpha bits */
	Write(fh, hdr, 18);

	for (y = h - 1; y >= 0; y--) {		/* TGA is bottom-to-top */
		unsigned char *d = row;
		for (x = 0; x < w; x++) {
			unsigned int i = tile[(ULONG)x * h + y];
			if (i == 255) {
				*d++ = 0; *d++ = 0; *d++ = 0; *d++ = 0;
			} else {
				*d++ = curpalettefaded[i].b;
				*d++ = curpalettefaded[i].g;
				*d++ = curpalettefaded[i].r;
				*d++ = 255;
			}
		}
		Write(fh, row, (LONG)w * 4);
	}
	Close(fh);
	FreeVec(row);
	buildprintf("dumptile: %s = tile %d, %dx%d\n", name, picnum, w, h);
}

void mag16_sheetreport(void)
{
	int i, k, nsheets = 0, ncached = 0;
	int bysize[11];			/* log2 32..1024 -> index 5..10 */
	int bytile[11];			/* log2 of the SOURCE tile's larger side */
	int npow2h = 0;
	unsigned int bytes = 0;

	for (k = 0; k < 11; k++) bysize[k] = bytile[k] = 0;

	for (i = 0; i < M16SLOTS; i++) {
		int big;
		if (!m16tab[i].dxt1) continue;
		nsheets++;
		if (m16tab[i].mips > 0) ncached++;
		k = m16tab[i].log2size;
		if (k >= 0 && k <= 10) bysize[k]++;
		big = (m16tab[i].tw > m16tab[i].th) ? m16tab[i].tw : m16tab[i].th;
		for (k = 0; k <= 10; k++) if ((1 << k) >= big) break;
		if (k <= 10) bytile[k]++;
		if (m16tab[i].logh < 0) npow2h++;
		/* Cache-loaded sheets carry the full mip chain (~33% more than
		   the base level alone); count what is actually allocated. `k`
		   was just repurposed by the bytile loop above -- use the
		   sheet's own log2size, not the clobbered loop variable.
		   MSC2 Task 4 fix (opus review round 1, P2): a resident slot's
		   bytes live in the shared preload arena, not an individual
		   AllocMem -- counting them here made this line balloon to
		   roughly the whole arena size while the "bytes peak" line right
		   below it (m16bytes_peak, which D9 deliberately never charges
		   for resident hits) stayed near zero, an apparent contradiction
		   with the same root cause D11's semantic note already flags for
		   m16bytes/DUKESHEETBYTES/bytes peak. Excluded here too, so both
		   lines describe the same thing: memory actually charged against
		   the runtime-build/lazy-load budget. */
		if (!m16tab[i].resident)
			bytes += (m16tab[i].mips > 0)
				? msc_chainbytes(m16tab[i].log2size, m16tab[i].mips)
				: (unsigned int)(1 << m16tab[i].log2size)
				  * (unsigned int)(1 << m16tab[i].log2size) / 2;
	}

	if (dukestats) buildprintf("mag16 sheets: %d built, %u KB DXT1, %d with non-pow2 height, "
		"%d from sheet cache\n", nsheets, bytes >> 10, npow2h, ncached);
	if (dukestats) buildprintf("mag16 sheet size (square, DXT1): "
		"32:%d 64:%d 128:%d 256:%d 512:%d 1024:%d\n",
		bysize[5], bysize[6], bysize[7], bysize[8], bysize[9], bysize[10]);
	if (dukestats) buildprintf("mag16 source tile (larger side): "
		"<=32:%d 64:%d 128:%d 256:%d 512:%d 1024:%d\n",
		bytile[0]+bytile[1]+bytile[2]+bytile[3]+bytile[4]+bytile[5],
		bytile[6], bytile[7], bytile[8], bytile[9], bytile[10]);

	/*
	 * S5a: decline attribution (session-cumulative, never reset -- see
	 * the counters' declaration comment). Hardware-log parser contract:
	 * "mag16 sheet declines: full %ld neg %ld inelig %ld alloc %ld
	 * fade %ld basepal %ld | bytes peak %u KB". m16_decl_fade is wired
	 * in Task 4; basepal was appended by the 2026-08-21 logo-palette fix
	 * (a non-stock base palette declines every sheet).
	 */
	if (dukestats) buildprintf("mag16 sheet declines: full %ld neg %ld inelig %ld alloc %ld "
		"fade %ld basepal %ld | bytes peak %u KB\n",
		m16_decl_full, m16_decl_negative, m16_decl_ineligible,
		m16_decl_allocfail, m16_decl_fade, m16_decl_basepal,
		m16bytes_peak >> 10);

	/*
	 * MSC2 Task 4 (D11): arena/resident-vs-lazy observability. "arena KB"
	 * is the header's declared payload size (0 when no MSC2 cache ever
	 * loaded), independent of whether the preload itself succeeded --
	 * "preload on/off" is what tells you that: "on" iff msc_arena is
	 * actually non-NULL right now, not just whether DUKESHEETPRELOAD
	 * asked for it. m16bytes/DUKESHEETBYTES/bytes peak above now govern
	 * runtime-built sheets only -- resident hits are never charged there
	 * (see the handover for this semantic note).
	 */
	if (dukestats) buildprintf("mag16 msc2: arena %u KB, resident %ld, lazy %ld, preload %s\n",
		msc_ok ? (unsigned)(msc_payloadbytes >> 10) : 0u,
		m16_msc_resident, m16_msc_lazy, msc_arena ? "on" : "off");

	/* DUKESHEETDIFF=1 judge (decision 10): cache hits vs a fresh runtime
	   build, base level only. Pass criterion for the hardware session is
	   0 mismatches at brightness 0 (tasks/plan-s1-sheetpack.md section 6). */
	if (sdiff_on > 0) {
		buildprintf("mag16 sheet cache diff: %ld compared, %ld mismatched, "
			"%ld skipped (fade), %ld skipped (hd)\n",
			sdiff_compared, sdiff_mismatched, sdiff_skipped_fade,
			sdiff_skipped_hd);
		for (i = 0; i < sdiff_nfirst; i++)
			buildprintf("  mismatch: picnum %d, first byte offset %ld\n",
				sdiff_firstpic[i], sdiff_firstoff[i]);
	}
}

/*****************************************************************************/
/* Light                                                                     */
/*****************************************************************************/

static void build_shade_light(void)
{
	int s, i;
	long base = 0;

	for (i = 0; i < 256; i++)
		base += 299L*curpalettefaded[i].r + 587L*curpalettefaded[i].g
		      + 114L*curpalettefaded[i].b;
	if (base == 0) base = 1;

	for (s = 0; s < numpalookups && s < 256; s++) {
		const unsigned char *row = palookup[0] + s * 256;
		long lum = 0;
		ULONG l;
		for (i = 0; i < 256; i++) {
			int c = row[i];
			lum += 299L*curpalettefaded[c].r + 587L*curpalettefaded[c].g
			     + 114L*curpalettefaded[c].b;
		}
		l = (ULONG)((long long)lum * 0xFF00 / base);
		if (l > 0xFF00) l = 0xFF00;
		shade_light[s] = (UWORD)l;
	}
	for (; s < 256; s++) shade_light[s] = 0;
	shade_light_ver = a16_palette_version;
}

UWORD mag16_shadelight(int shade)
{
	if (shade_light_ver != a16_palette_version)
		build_shade_light();
	return shade_light[shade & 255];
}

int mag16_decode_pal(const void *tab8, int *shade)
{
	static int lastpal = 0;
	const unsigned char *p = (const unsigned char *)tab8;
	ptrdiff_t off;
	int i;

	i = lastpal;
	if (palookup[i]) {
		off = p - palookup[i];
		if (off >= 0 && off < numpalookups * 256) {
			*shade = (int)(off >> 8);
			return i;
		}
	}
	for (i = 0; i < MAXPALOOKUPS; i++) {
		if (!palookup[i]) continue;
		off = p - palookup[i];
		if (off >= 0 && off < numpalookups * 256) {
			lastpal = i;
			*shade = (int)(off >> 8);
			return i;
		}
	}
	return -1;
}

/*****************************************************************************/
/* Batch + barrier                                                           */
/*****************************************************************************/

/*
 * The whole span-mode register block. batch_open() writes it when the batch
 * starts, and poly_leave() must write it AGAIN: maggie.library's SetupHW
 * rewrites mode/modulo/texture per draw call, so after a polygon the block
 * holds the library's triangle state, and a span issued into that mode is
 * exactly the "broken sequence" the register doc calls guru-bait.
 */
/*
 * DUKEMAGFADE (section 30 backlog, wr13): the palette fade (damage flash,
 * item pickup) never reaches Maggie surfaces -- their colour goes through
 * DXT1 sheets + lightRGBA, not the palette. Approximate the engine's blend
 * p' = p + ((fade-p)*delta)>>8 multiplicatively:
 *
 *     L_c = 255 - (delta*(255-fade_c))>>8
 *
 * Exact for texel value 255, undershoots the additive term for darker
 * texels. A red damage flash (fade=R) darkens G/B toward red -- visually
 * right. LIMIT: a fade toward white gives L=255 = no visible flash, since a
 * multiplier cannot exceed 1.0; that case stays CPU-only. Documented, not
 * hidden. DUKEMAGFADE=0 restores the fixed white light.
 */
static ULONG fade_rgba = 0x00FFFFFFUL;

/*
 * The ONE place the multiplicative fade model is evaluated. fade_update()
 * turns it into Maggie's lightRGBA; a16_build_base() applies the identical
 * multipliers to its 565 base table so CPU-drawn surfaces fade the same way
 * Maggie ones do.
 *
 * Before this was shared, the two paths used different models: a16 consumed
 * the engine's EXACT additive blend out of curpalettefaded while Maggie used
 * this approximation. With DUKESLOPEIR default off (ad440dd) sloped
 * floors/ceilings were the only 3D surface left on the CPU kernel, so a
 * damage flash turned the sloped ceiling properly red while every other
 * surface merely dimmed -- the "damage red blink makes sloped ceilings red"
 * report. Returns 255,255,255 when there is no fade, or when DUKEMAGFADE=0
 * has parked Maggie on fixed white light (so the two stay consistent in
 * that configuration too).
 */
void mag16_fade_mul(unsigned int *mr, unsigned int *mg, unsigned int *mb)
{
	extern palette_t palfadergb;
	extern unsigned char palfadedelta;
	unsigned int d = palfadedelta;

	if (!fade_on || d == 0) {
		*mr = *mg = *mb = 255;
		return;
	}
	*mr = 255 - ((d * (255 - (unsigned int)palfadergb.r)) >> 8);
	*mg = 255 - ((d * (255 - (unsigned int)palfadergb.g)) >> 8);
	*mb = 255 - ((d * (255 - (unsigned int)palfadergb.b)) >> 8);
}

static void fade_update(void)
{
	unsigned int r2, g2, b2;

	mag16_fade_mul(&r2, &g2, &b2);
	fade_rgba = (r2 << 16) | (g2 << 8) | b2;
}

/*
 * Flip the filtering at runtime. Both places that write MAGGIE->mode read
 * `bilinear` live, so setting it here is enough -- the next batch_open (or
 * mag16_rawbatch) picks it up. Used by the DUKESHOT A/B in amilayer.c so
 * both images come out of ONE process on ONE frame: two runs could differ in
 * more than the filter, and then the pair proves nothing.
 */
/* The 4 KB dump the Z writes go into when Z is off. See mag16.c:110 and
   magpoly_beginframe -- the library never points depthDest anywhere. */
void *mag16_scratch(void)
{
	return (void *)scratch;
}

void mag16_setbilinear(int on)
{
	bilinear = on ? 1 : 0;
}

int mag16_getbilinear(void)
{
	return bilinear;
}

static void span_state_pgm(void)
{
	cur_tex = NULL;
	cur_texsize = -1;
	cur_modulo = 0;
	fade_update();
	MAGGIE->depthDest   = (APTR)scratch;	/* z off; never dangling */
	MAGGIE->uDeltaDelta = 0;
	MAGGIE->vDeltaDelta = 0;
	MAGGIE->depthStart  = 0;
	MAGGIE->depthDelta  = 0;
	MAGGIE->lightRGBA   = fade_rgba;
	/* bit 2 = 16-bit output; bit 0 = bilinear filtering (Gunnar, 2026-08-18:
	   "You use MODE = bit2 only (16bit), how about enable Bilinear? bit 0,
	   total 4+1 = 5"). DUKEMAGBILIN=1 turns it on; default off until it is
	   measured and seen. */
	MAGGIE->mode        = (UWORD)(0x0004 | (bilinear ? 0x0001 : 0));
}

static void batch_open(void)
{
	if (batch_active) return;
	OwnBlitter();
	span_state_pgm();
	cur_pic = -1;
	batch_active = 1;
}

/*
 * TEXMIP bit 4 is AutoMipMapMode: the hardware picks a mip level from the
 * du magnitude instead of always streaming the base level, with bits 3-0
 * still naming the base size (maggie3d-registers.md:36-37). The S0 probes
 * measured it working and worth +31-54% fill on large sheets
 * (tasks/s0-probe-results.md:12), and the chains have been packed all
 * along -- nothing ever set the bit.
 *
 * Decided PER SHEET, never globally, because only MSC-cache sheets carry
 * a chain. sheetpack builds mips = log2size - 4, i.e. base down to 32x32,
 * which is exactly the hardware's smallest legal texture. The runtime
 * builder sets mips = 0 (base level only, mag16.c decision 7), and asking
 * the hardware to descend on one of those would make it fetch whatever
 * happens to follow the base level in the arena. mips == 1 is a 32x32
 * sheet already at the floor, so there is nothing to select there either.
 *
 * cur_texsize caches the combined word, which is what the register holds.
 */
static void set_tex(const void *tex, int texsize, int mips)
{
	int ts = texsize;

	if (mipmap_on && mips > 1) ts |= 0x0010;
	if (tex != cur_tex)  { MAGGIE->texture = (APTR)tex; cur_tex = tex; }
	if (ts != cur_texsize) { MAGGIE->texSize = (UWORD)ts; cur_texsize = ts; }
}

static void set_modulo(ULONG m)
{
	if (m != cur_modulo) { MAGGIE->modulo = (UWORD)m; cur_modulo = m; }
}

/*
 * Forward decl (Fas C PR1, D3): mag16_barrier() below needs to test the IR
 * pool for pending runs before it drains them, but the pool's own state
 * (m16ir_nruns) isn't declared until the S2 span-IR section further down
 * this file -- same "declared early, defined near its state" precedent as
 * mag16_cache_init() above.
 */
static int mag16_ir_pending(void);

/*
 * D3b (Fas C PR1b, owner request): a private copy of DUKEPROF's CCC read
 * (src/game.c:148-159, engine/src/engine.c:126-135), UNCONDITIONAL -- not
 * inside `#if DUKEPROF` -- so the .080n production build, which compiles
 * DUKEPROF out entirely (src/game.c:132-138: `-DDUKEPROF_OFF` sets
 * DUKEPROF 0), still gets a barrier wait-time measurement. Duplicated
 * rather than shared through a header, same "each TU keeps its own copy"
 * precedent engine.c documents for its own DUKEPROF slot numbers
 * (engine.c:58-59) -- mag16.c stays self-sufficient.
 *
 * Safety/availability, verified rather than assumed: every build this tree
 * produces (.080p/.080n via build_prof.sh, .080s via build_static.sh) goes
 * through build.sh, whose CPU is hardcoded to `-m68080` (build.sh:39) --
 * there is no override, this repo builds for the Apollo Vampire 68080 only.
 * DUKEPROF_OFF only removes the ENTER/LEAVE profiling machinery via the
 * preprocessor, it does not change the compile target. So this is the same
 * physical instruction on the same core src/game.c:87-102 measured directly:
 * "CCC is readable in user mode and does not trap" (movec ccc,Dn, control
 * register $809). 101349491 ticks/s (101.35 MHz) is that same measurement's
 * result, matching the hardcoded `ccc_per_sec` in tools/s0d.c:76 and
 * tools/s0bench.c:82.
 *
 * Used here as a FIXED constant, per the plan (tasks/plan-fasc.md, D3b:
 * "converted from cycles at the measured 101.35 MHz clock") -- unlike
 * DUKEPROF's dukeprof_cps, which re-derives the clock every run from two
 * getticks() readings bracketing the whole demo (src/game.c, the comment
 * on `dukeprof_cps` itself explains why -- not cited by line number here,
 * since that citation has already gone stale once this same session as
 * surrounding code shifted: "a wrong constant ... scales every
 * millisecond figure ... while leaving the percentages looking perfectly
 * healthy").
 * mag16_ir_report() IS per-lap and a lap DOES have its own getticks()
 * span (Opus round 2 finding: the "no independent span" framing this
 * comment used to give was wrong) -- re-deriving per-lap was simply not
 * what the plan asked for, not something this instruction stream lacks
 * the data to do. The resulting caveat -- `wait` is only correct if the
 * core is actually clocked at 101.35 MHz -- is recorded in the parser
 * contract addendum in tasks/handover-fasc-pr1.md, not hidden here.
 *
 * This is unconditional, not gated on __mc68080__: this repo has exactly
 * one CPU target (build.sh:39 hardcodes `-m68080`, no override exists), so
 * `movec ccc` is always the instruction the running core supports --
 * src/game.c:137 states the invariant this tree relies on elsewhere:
 * "movec ccc is 68080-only; it traps on a real 68040".
 */
#define MAG16_CCC_HZ 101349491UL

static inline unsigned int mag16_barrier_ccc(void)
{
	register unsigned int _r __asm__("d0");
	__asm__ __volatile__(".word 0x4e7a,0x0809" : "=d"(_r) : : "memory");
	return _r;
}

/*
 * The completion handshake is the documented one, from the author of Maggie 3D
 * (docs/apollo/maggie3d-registers.md §2.5 and §3): the DFF250 block is write
 * only, there is no status register, and the sequence is OwnBlitter() before
 * the drawing, WaitBlit() + DisownBlitter() after it.
 *
 * What stood here instead was a sentinel span into a scratch slot, polled from
 * the CPU until the colour appeared. That can never work on this core: nothing
 * invalidates a line the CPU has already read (Fas 0 §3, and the ac68080
 * cache notes), and sixteen rotating slots all go hot within sixteen barriers.
 * Measured on the machine 2026-08-17: 334 of 334 sentinel runs burned the full
 * 20000-poll guard, ~197 ms per frame, 4.01 fps. It was also self-defeating --
 * the premise it was built on, "WaitBlit does not wait for Maggie", came from
 * the same CPU-read instrument that same section proves is broken.
 *
 * DUKEMAGWAIT sets an extra post-WaitBlit spin in microseconds (default 0) so
 * a residual timing margin can be probed without a rebuild.
 */
void mag16_barrier(void)
{
	/*
	 * S2 (plan D8): flush pending IR runs FIRST, before the batch_active
	 * check below -- a drain that emits spans opens its own batch (via
	 * mag16_rawbatch), so this also makes the WaitBlit below actually
	 * wait for what was just drained, preserving today's
	 * write-before-CPU-read ordering by construction (plan assumption 3).
	 */
	if (mag16_ir_pending())
		bar_lap_irdrain++;
	mag16_ir_drain();

	stat_calls++;
	bar_lap_calls++;
	if (batch_active)
		bar_lap_expensive++;
	if (!batch_active)
		return;
	stat_runs++;

	/*
	 * DUKEMAGDRAIN=1 (handover section 48). Quake2 measured on this same
	 * machine that WaitBlit does NOT flush the write path: a read-back sees
	 * len-1 pixels (exactly, for len 5..16) and short spans can look like
	 * they drew nothing. maggiebench's settle() always pushed a sacrificial
	 * span first for exactly that reason; mag16 dropped it when the sentinel
	 * barrier was replaced, and has relied on a bare WaitBlit ever since.
	 *
	 * That is a REAL race here, not a theoretical one: everything the CPU
	 * draws after a barrier -- masks, sprites, the HUD -- writes the very
	 * pixels Maggie has just filled, so one straggling pixel landing after
	 * the CPU's write silently wins.
	 *
	 * The sacrificial span goes to scratch (never displayed) and only when a
	 * texture is actually bound: with cur_tex NULL the texture register may
	 * hold anything, and issuing a span would make the hardware read from a
	 * wild address.
	 */
	{
		/*
		 * D3b: bracket exactly the expensive tail -- sacrificial span,
		 * WaitBlit, optional spin -- with two CCC reads. Scope: this
		 * wraps ONLY the tail below, not mag16_ir_drain()/the IR test
		 * above, not DisownBlitter()/the bookkeeping after. Self-cost:
		 * two register reads per expensive barrier call (a handful a
		 * frame at most), negligible next to what it measures.
		 */
		unsigned int bar_t0 = mag16_barrier_ccc();

		if (drain_on && cur_tex) {
			MAGGIE->pixDest     = (APTR)scratch;
			MAGGIE->uCoord      = 0;
			MAGGIE->vCoord      = 0;
			MAGGIE->uDelta      = 0;
			MAGGIE->vDelta      = 0;
			MAGGIE->light       = 0;
			MAGGIE->lightDelta  = 0;
			MAGGIE->startLength = 1;
		}

		WaitBlit();
		if (wait_us)
			spin(wait_us * spins_per_us);

		bar_lap_waitcyc += mag16_barrier_ccc() - bar_t0;
	}

	DisownBlitter();
	batch_active = 0;
	cur_tex = NULL;
	cur_texsize = -1;
}

/*
 * maggie.library drives the very same $DFF250 block (maggie_stabs.c pins
 * maggieRegs there), so a library draw is just another producer on this
 * queue -- but it is one mag16 cannot see. Two things follow.
 *
 * enter(): open the batch. That takes OwnBlitter() and makes batch_active
 * true, which is what mag16_barrier() keys off; without it a frame whose only
 * Maggie work came from polygons would sail past every barrier and race the
 * CPU-drawn sprites and HUD.
 *
 * leave(): drop the cached texture/texSize/modulo. SetupHW() in the library
 * rewrites all three per draw call, so mag16's "already set" shortcuts are
 * stale afterwards and the next span would inherit the library's modulo of 2
 * where it needs xdim*2.
 */
void mag16_poly_enter(void)
{
	/*
	 * Deliberately inert when mag16 is off. DUKEMAG=0 then means "no
	 * OwnBlitter, no WaitBlit anywhere in the frame", which is the only way to
	 * ask whether a hang lives in the completion handshake or in the drawing.
	 */
	if (!mag16_on)
		return;
	if (!batch_active) {
		batch_open();
	} else {
		/*
		 * Spans may still be in flight; the library is about to rewrite
		 * texture/modulo/mode under them. The documented handshake (the
		 * same one mag16_barrier trusts) is the only fence there is.
		 * DUKEMAGWAIT adds a calibrated spin here too: if THAT cures the
		 * MAG=3+polygon hang, WaitBlit is not a Maggie drain.
		 */
		WaitBlit();
		if (wait_us)
			spin(wait_us * spins_per_us);
		cur_tex = NULL;
		cur_texsize = -1;
		cur_modulo = 0;
	}
}

void mag16_poly_leave(void)
{
	if (!mag16_on || !batch_active) {
		cur_tex = NULL;
		cur_texsize = -1;
		cur_modulo = 0;
		return;
	}
	/* Drain the library's lines, then put the span state back -- ALL of it,
	   not just the caches; see span_state_pgm(). (§20 disproved the
	   register-residue theory, but the restore is still correct and free.) */
	WaitBlit();
	if (wait_us)
		spin(wait_us * spins_per_us);
	span_state_pgm();
}

/*****************************************************************************/
/* Spans                                                                     */
/*****************************************************************************/

void mag16_wallspan(void *dst, mag16sheet *sh, int utexel, int ufrac,
	unsigned int vplc16, int vinc16, int h, int shade)
{
	/* +hdshift cancels the larger sheet: an HD tile occupies 2^hdshift
	   times as many texels in a sheet that is 2^hdshift times bigger, so
	   the content/sheet ratio -- and therefore the shift -- is unchanged. */
	int up = spanir_up(sh->log2size, sh->hdshift);
	ULONG u, v;
	LONG dv;

	if (shade_light_ver != a16_palette_version)
		build_shade_light();

	batch_open();
	set_tex(sh->dxt1, sh->log2size, sh->mips);
	cur_pic = sh->picnum;
	set_modulo((ULONG)xdim * 2);

	/*
	 * u fixed for the column, at the sheet SUB-column engine.c's lwallf[]
	 * names (hd-recovery D3); v converts 8.16 tile texels -> 8.24. At
	 * hdshift 0 spanir_wall_u824_hd() is the old `(utexel<<up) +
	 * (1<<(up-1))` bit for bit, and ufrac is not read. At hdshift > 0 with
	 * ufrac == 128 (the side channel's resting value) it selects the same
	 * sub-column the old expression did -- the two differ by half a SHEET
	 * texel, below anything the sampler resolves.
	 */
	u = (ULONG)spanir_wall_u824_hd(utexel, ufrac, 0, up, sh->hdshift);
	if (up >= 16) {
		v  = vplc16 << (up - 16);
		dv = (LONG)vinc16 << (up - 16);
	} else {
		v  = vplc16 >> (16 - up);
		dv = (LONG)vinc16 >> (16 - up);
	}

	MAGGIE->pixDest     = (APTR)dst;
	MAGGIE->uCoord      = u;
	MAGGIE->vCoord      = v;
	MAGGIE->uDelta      = 0;
	MAGGIE->vDelta      = dv;
	MAGGIE->light       = shade_light[shade & 255];
	MAGGIE->lightDelta  = 0;
	MAGGIE->startLength = (UWORD)h;

	if (pace_num)
		spin((long)h * pace_num * spins_per_us / 1000);
}

void mag16_flatspan(void *dst, mag16sheet *sh, unsigned int bx, unsigned int by,
	int bxinc, int byinc, int len, int shade)
{
	/* packed hline coords: u in top logw bits -> 8.24 sheet units.
	   spanir_flat_shift, not a hand-copy of its expression (Opus review
	   round 2, P2): this conversion cancels log2size out of the sheet-texel
	   expression, so unlike the wall path it does NOT inherit the HD
	   compensation from `up`; see spanir_flat_regs (spanir_math.h). */
	int ushift = spanir_flat_shift(sh->log2size, sh->logw, sh->hdshift);
	int vshift = spanir_flat_shift(sh->log2size, sh->logh, sh->hdshift);
	ULONG u, v;
	LONG du, dvv;

	if (shade_light_ver != a16_palette_version)
		build_shade_light();

	batch_open();
	set_tex(sh->dxt1, sh->log2size, sh->mips);
	cur_pic = sh->picnum;
	set_modulo(2);

	u = bx >> ushift;
	v = by >> vshift;
	du = bxinc >> ushift;
	dvv = byinc >> vshift;

	MAGGIE->pixDest     = (APTR)dst;
	MAGGIE->uCoord      = u;
	MAGGIE->vCoord      = v;
	MAGGIE->uDelta      = du;
	MAGGIE->vDelta      = dvv;
	MAGGIE->light       = shade_light[shade & 255];
	MAGGIE->lightDelta  = 0;
	MAGGIE->startLength = (UWORD)len;

	if (pace_num)
		spin((long)len * pace_num * spins_per_us / 1000);
}

/*
 * D14 (deletion commit): mag16_rawspan removed -- documented zero callers
 * even before S3 (handover section 51: "the wall emitter writes the
 * registers inline since wr12"), and the register-interface it existed
 * for (a wall path drawing one span at a time through a call) is what
 * mw_rawrun's deletion finally removes the last trace of.
 */

/*
 * Slim-path primitives (handover section 28a). The wr8 emitter paid a call +
 * batch/tex/modulo guards + a pace test PER SEGMENT; the wr9 emitter writes
 * the registers inline and instead calls these once per run (rawbatch) and
 * once per row (pace, pixel count amortised). Additive: nothing existing
 * changes.
 */
/*
 * S3 (plan D8): modulo/mode parameterized so the IR drain can pick
 * per-run values from the run's class (M16IR_H -> modulo 2; M16IR_V ->
 * modulo xdim*2; M16IR_VM -> modulo xdim*2, mode with bilinear forced off,
 * P6). mag16_rawbatch() is the unchanged-behaviour wrapper every existing
 * caller (mw_rawrun, pre-deletion) keeps using.
 */
static void mag16_rawbatch_x(mag16sheet *sh, ULONG modulo, UWORD mode)
{
	if (!mag16_on)
		return;
	batch_open();
	/* The library writes mode in SetupHW once per DRAW CALL, i.e. between
	   jobs; we wrote it only at batch open, with up to 32 jobs queued in
	   the 256-poke FIFO behind it. Bilinear (bit 0) hard-locked that way
	   while the library's own samples run it fine, so mirror the library:
	   re-state mode per run. One poke per run, ~30-100 per frame. */
	MAGGIE->mode = mode;
	set_tex(sh->dxt1, sh->log2size, sh->mips);
	cur_pic = sh->picnum;
	set_modulo(modulo);
}

void mag16_rawbatch(mag16sheet *sh)
{
	mag16_rawbatch_x(sh, 2, (UWORD)(0x0004 | (bilinear ? 0x0001 : 0)));
}

/* The picnum whose sheet is currently bound, or -1. wr15 instrument: the
   differential judges u/v/light but is BLIND to which texture is bound at
   submit time -- this closes that hole. */
int mag16_boundpic(void)
{
	return cur_pic;
}

void mag16_pace(long px)
{
	if (pace_num && px > 0)
		spin(px * pace_num * spins_per_us / 1000);
}

/* Lets the emitter skip the pace call (and its profiling bracket) entirely
   when DUKEMAGPACE=0 -- rawprof part D then reads identically zero. */
long mag16_pace_get(void)
{
	return pace_num;
}

/*****************************************************************************/
/* S2: per-frame span IR + batched emitter (tasks/plan-s2-span-ir.md)       */
/*****************************************************************************/

/* spanir_math.h is now included at the top of this file, see there. */

extern intptr_t frameplace, frameoffset;
extern int lastx[MAXYDIM];
extern unsigned char picsiz[MAXTILES];

typedef struct {			/* one hardware span, register-ready (D4) */
	ULONG dest;
	UWORD len;
	UWORD light;
	ULONG u, v;
	LONG  du, dv;
	LONG  dl;			/* Fas C PR2 D1: per-pixel lightDelta, HS only;
					   every non-HS append passes 0 */
} m16irspan;

/*
 * Fas D PR2 (plan D5/D6/F5): the poke-reduction variants read u..dv as ONE
 * 16-byte block with the source displacements (8 and 16) baked into
 * instruction words, so this layout is machine-checked rather than trusted.
 * Stride 28 leaves &rec->u only 4-byte aligned on odd records -- legal, the
 * 68080 lifts the 68040's move16 alignment restriction (68080-prm.md p27,
 * "move16 does NOT have to be aligned on the 68080") and AMMX load.q reads
 * unaligned.
 */
#define M16IR_OFFS(field, want) \
	_Static_assert(offsetof(m16irspan, field) == (want), "m16irspan." #field)
M16IR_OFFS(dest,  0);
M16IR_OFFS(len,   4);
M16IR_OFFS(light, 6);
M16IR_OFFS(u,     8);
M16IR_OFFS(v,    12);
M16IR_OFFS(du,   16);
M16IR_OFFS(dv,   20);
M16IR_OFFS(dl,   24);
_Static_assert(sizeof(m16irspan) == 28, "m16irspan size");

/*
 * Wide-store primitives for the DUKEMAGPOKE variants (plan D5/D6). Both write
 * ONLY into the Maggie register block and never read a hardware register
 * (standing constraint: $DFF250-$DFF28C is write-only).
 *
 * GCC-6.50's gas has no AMMX mnemonics -- verified, not assumed: it rejects
 * `load.q (8,a0),e0` with "Unknown operator ... ignored". So variant 2 uses
 * .word-encoded instructions whose words were taken from vasm's assembly of
 * the identical mnemonics (`vasmm68k_mot -Fhunk -quiet -phxass -m68080`),
 * never hand-derived from the PRM bit diagrams:
 *
 *   load.q (8,a0),e0     FE28 0801 0008
 *   store  e0,$dff270    FE39 8004 00DF F270
 *   load.q (16,a0),e1    FE28 0901 0010
 *   store  e1,$dff278    FE39 9004 00DF F278
 *
 * The source address register is part of the encoded word, so the record
 * pointer is pinned to a0 with a local register variable. E0/E1 are invisible
 * to GCC and unused by the rest of this tree.
 *
 * CAVEAT for the hardware session (plan D9): a task switch between the load
 * and the store loses the E register unless SR bit 11 is set -- "ApolloOS
 * always saves the new registers on task switching. A program that sets SR
 * bit 11 keeps e-registers intact when switching task on an rom patched OS
 * like amiga or coffin" (68080-prm.md p8). This PR does NOT set that bit
 * (global CPU state, out of scope), so rare u/v corruption under variant 2 is
 * a known suspect if the screen shows it.
 *
 * move16 (variant 3) IS a plain gas mnemonic here, so it is written as one --
 * verified to emit F610 00DF F270 for `move16 (a0),0xdff270`, byte-identical
 * to vasm's `move16 (a0),$dff270`. Using the mnemonic lets GCC pick the
 * address register itself instead of forcing a0.
 *
 * Both primitives relied on __mc68080__ ALONE, move16 included, because MOVE16
 * exists on a 68040 too but forces its addresses to a 16-byte boundary by
 * ignoring A3-A0, while the 68080 lifts that restriction (68080-prm.md p27,
 * "move16 does NOT have to be aligned on the 68080"). m16ir_span records are
 * 28 bytes apart, so on a real 68040 three of every four spans would read the
 * WRONG 16 bytes -- silent texture garbage rather than a build error. That
 * 68040 target no longer exists in this repo (build.sh:39 hardcodes
 * `-m68080`, no override), so the guard and the C fallback it protected
 * against are gone; these are unconditional now.
 */
static inline void m16_poke_uv64(const m16irspan *rec)
{
	register const m16irspan *_p __asm__("a0") = rec;
	__asm__ __volatile__(
		".word 0xfe28,0x0801,0x0008\n\t"	/* load.q (8,a0),e0   */
		".word 0xfe39,0x8004,0x00df,0xf270"	/* store  e0,$dff270  */
		: : "a"(_p) : "memory");
}

static inline void m16_poke_dudv64(const m16irspan *rec)
{
	register const m16irspan *_p __asm__("a0") = rec;
	__asm__ __volatile__(
		".word 0xfe28,0x0901,0x0010\n\t"	/* load.q (16,a0),e1  */
		".word 0xfe39,0x9004,0x00df,0xf278"	/* store  e1,$dff278  */
		: : "a"(_p) : "memory");
}

static inline void m16_poke_uvdudv16(const m16irspan *rec)
{
	__asm__ __volatile__("move16 (%0),0xdff270"
		: : "a"(&rec->u) : "memory");
}

/*
 * Fas E (plan D4): stall-window probe chain primitives. Each fixed-size
 * block below is ONE __asm__ __volatile__ statement containing exactly k
 * repetitions of a single dependent instruction on a D/A register scratch
 * (no E/B registers, per F5's broken-E-arithmetic warning), no memory
 * operand in the ALU (ror.l) blocks, and no clobber needed for ordering
 * against MAGGIE: MAGGIE is declared `volatile` (line 92), so these
 * volatile asm statements are already ordered against the volatile
 * MAGGIE-> stores by the compiler without one -- D4's fallback (adding a
 * "memory" clobber if MAGGIE were NOT volatile) does not apply here. The
 * load block DOES carry a "memory" clobber of its own (Opus review P2,
 * at its definition below) for an unrelated reason: it dereferences
 * m16stall_ring through its pointer operand, which Extended Asm's
 * ordinary contract requires declaring regardless of MAGGIE. Sizes are
 * powers of two 1..64;
 * M16_STALL_ALU/M16_STALL_LOAD build any clamped N (0..64, D2) from at
 * most 7 of these via a per-run-constant bitmask ("repeating fixed-size
 * blocks", D4), so the executed step count is exactly k for any k in
 * 0..64. Macros, not functions: a real CALL/RET would inject cycles the
 * N budget does not account for, confounding the D6 analysis.
 */
#define M16_ROR_1	"ror.l #1,%0\n\t"
#define M16_ROR_2	M16_ROR_1 M16_ROR_1
#define M16_ROR_4	M16_ROR_2 M16_ROR_2
#define M16_ROR_8	M16_ROR_4 M16_ROR_4
#define M16_ROR_16	M16_ROR_8 M16_ROR_8
#define M16_ROR_32	M16_ROR_16 M16_ROR_16
#define M16_ROR_64	M16_ROR_32 M16_ROR_32

#define M16_LD_1	"move.l (%0),%0\n\t"
#define M16_LD_2	M16_LD_1 M16_LD_1
#define M16_LD_4	M16_LD_2 M16_LD_2
#define M16_LD_8	M16_LD_4 M16_LD_4
#define M16_LD_16	M16_LD_8 M16_LD_8
#define M16_LD_32	M16_LD_16 M16_LD_16
#define M16_LD_64	M16_LD_32 M16_LD_32

/* v: "+d"-constrained ULONG scratch local (dependent ror.l chain, 1 cyc/op
   per F5). k must be a per-run-constant int, 0 <= k <= 64. */
#define M16_STALL_ALU(v, k) \
	do { \
		int m16_k_ = (k); \
		if (m16_k_ & 64) __asm__ __volatile__(M16_ROR_64 : "+d"(v)); \
		if (m16_k_ & 32) __asm__ __volatile__(M16_ROR_32 : "+d"(v)); \
		if (m16_k_ & 16) __asm__ __volatile__(M16_ROR_16 : "+d"(v)); \
		if (m16_k_ & 8)  __asm__ __volatile__(M16_ROR_8  : "+d"(v)); \
		if (m16_k_ & 4)  __asm__ __volatile__(M16_ROR_4  : "+d"(v)); \
		if (m16_k_ & 2)  __asm__ __volatile__(M16_ROR_2  : "+d"(v)); \
		if (m16_k_ & 1)  __asm__ __volatile__(M16_ROR_1  : "+d"(v)); \
	} while (0)

/* p: "+a"-constrained ULONG* scratch local, seeded &m16stall_ring[0] at
   run start (D4) and walked across the whole run -- the ring's full
   256-entry cycle means it never repeats a short sub-path within one run,
   staying DCache-resident (1 KB, F5) throughout. */
/*
 * Opus review round (P2): unlike M16_STALL_ALU, this block dereferences
 * memory (m16stall_ring) through the "+a" pointer -- the pointer register
 * itself doesn't tell GCC that, so a "memory" clobber is added here (only
 * here; M16_STALL_ALU touches no memory and stays clobber-free per D4).
 * This is unrelated to the MAGGIE-ordering question D4 raises (MAGGIE is
 * volatile, so that ordering needs no clobber) -- it is Extended Asm's
 * ordinary contract for a block that reads through a pointer operand.
 */
#define M16_STALL_LOAD(p, k) \
	do { \
		int m16_k_ = (k); \
		if (m16_k_ & 64) __asm__ __volatile__(M16_LD_64 : "+a"(p) : : "memory"); \
		if (m16_k_ & 32) __asm__ __volatile__(M16_LD_32 : "+a"(p) : : "memory"); \
		if (m16_k_ & 16) __asm__ __volatile__(M16_LD_16 : "+a"(p) : : "memory"); \
		if (m16_k_ & 8)  __asm__ __volatile__(M16_LD_8  : "+a"(p) : : "memory"); \
		if (m16_k_ & 4)  __asm__ __volatile__(M16_LD_4  : "+a"(p) : : "memory"); \
		if (m16_k_ & 2)  __asm__ __volatile__(M16_LD_2  : "+a"(p) : : "memory"); \
		if (m16_k_ & 1)  __asm__ __volatile__(M16_LD_1  : "+a"(p) : : "memory"); \
	} while (0)

/*
 * D5: light (+48, .w) and lightDelta (+50, .w) are an adjacent, 4-byte
 * aligned pair, so ONE .l store to $DFF280 covers both -- big-endian puts
 * light in the high word (the classic COP1LCH/COP1LCL pair-write idiom).
 * Only the HS class needs it; every other class zeroes lightDelta once at
 * run-open and pokes light alone.
 */
#define M16_LIGHTPAIR \
	(*(volatile ULONG *)((ULONG)MAGGIE + offsetof(MaggieRegs, light)))
#define M16_LIGHTPAIR_VAL(rec) \
	(((ULONG)(rec)->light << 16) | (ULONG)(UWORD)(rec)->dl)

/*
 * S3 (plan D4): a run's class decides its drain-time modulo/mode.
 * M16IR_H (S2 runs, flats/sky): modulo 2, mode as today. M16IR_V (opaque
 * vertical walls): modulo xdim*2. M16IR_VM (vertical masked -- walls,
 * wall sprites, face sprites): modulo xdim*2, bilinear forced OFF at
 * drain (P6: a padded transparent edge halos under the filter).
 * S4 (plan D4): M16IR_HM (horizontal masked -- opaque floor sprites):
 * modulo 2 (a floor row is horizontal, same stride shape as M16IR_H),
 * bilinear forced off (mode 0x0004, same padded-edge-halo reasoning as VM).
 * Fas C PR2 (plan D2): M16IR_HS (horizontal slope): drain settings
 * identical to M16IR_H (modulo 2, mode 0x0004|bilinear -- what the raw
 * slope path gets today), PLUS a per-span lightDelta poke (8 pokes/span)
 * that no other class needs -- a distinct class isolates that extra poke,
 * its counters and its append-time judge from flats/sky.
 */
enum { M16IR_H = 0, M16IR_V = 1, M16IR_VM = 2, M16IR_HM = 3, M16IR_HS = 4 };

typedef struct { mag16sheet *sh; unsigned char cls; int first, count; } m16irrun;

#define M16IR_MAXSPANS 16384
#define M16IR_MAXRUNS  512

static m16irspan m16ir_span[M16IR_MAXSPANS];
static int m16ir_nspans;
static m16irrun m16ir_run[M16IR_MAXRUNS];
static int m16ir_nruns;
static int m16ir_cur_run = -1;

/* Definition of the forward-declared D3 helper above: true when the IR
   pool holds runs a drain would actually flush. */
static int mag16_ir_pending(void)
{
	return m16ir_nruns != 0;
}

/*
 * DUKEIRCHECK-only reference data for flat records, dense-indexed (NOT
 * m16ir_span[]'s own index -- sky appends never touch this array, so a
 * shared index would need a separate "is this a flat record" flag to
 * avoid stale reuse; a dense parallel list sidesteps that entirely).
 */
typedef struct {
	int span_idx;			/* index into m16ir_span[] this refers to */
	ULONG bx_right, by_right;	/* RIGHT-anchored (pre-subtraction); see
					   mag16_ir_flatspan's check-mode comment */
	LONG bxinc, byinc;
	int cnt;
	int logw, logh, up;
	int shade;
} m16ir_flatref_t;
static m16ir_flatref_t m16ir_flatref[M16IR_MAXSPANS];
static int m16ir_flatref_n;

/* Flat plane state, cached once per ceilscan()/florscan() call (D6.1). */
static int m16ir_flat_open;
static mag16sheet *m16ir_flat_sh;
static int m16ir_flat_log2size, m16ir_flat_logw, m16ir_flat_logh, m16ir_flat_up;
static int m16ir_flat_hdshift;

/*
 * Fas D PR1 (plan D1): sampled per-RUN micro-brackets around the
 * production drain's run-open (bracket O: mag16_rawbatch_x + the
 * non-HS lightDelta zero) and its span loop (bracket L), gated to
 * every 8th nonempty run via m16ir_emit_runs -- both amortises the
 * CCC read's own self-cost (see mag16_barrier_ccc()'s bracket comment,
 * :1800-1807: two reads have real cost) and keeps the instrument from
 * perturbing the very thing it measures (a per-span bracket would not
 * amortise). uint64_t cycle accumulators for the same reason as
 * bar_lap_waitcyc (:420-427): at 101.35M ticks/s ANY full-lap cycle
 * accumulator is one 32-bit multiply away from overflow, so the
 * accumulator itself is always uint64_t on principle, matching that
 * precedent -- this does NOT mean the small sampled fraction these two
 * hold typically reaches that range (Opus review round 1: at F6's
 * ~23 runs/frame and default pace_num==0 the report-time cast below
 * has roughly 10x headroom over a production lap; see that cast's own
 * comment for the one config, DUKEMAGPACE, where the margin shrinks).
 * Scope: cyc_open
 * covers ONLY mag16_rawbatch_x()+the lightDelta zero of sampled runs;
 * cyc_loop covers ONLY those runs' span loops -- nothing outside D1's
 * brackets O/L. Self-cost: 4 CCC reads per sampled run, 1-in-8
 * nonempty runs (~3-5 sampled/frame at F6's ~23 runs/frame), so under
 * 1 CCC read amortised per nonempty run -- negligible next to the
 * ~325 cycles/span the plan's F1 already measured this loop costing.
 * Per-lap reset alongside the other m16ir_* counters (mag16_ir_report()
 * reset block), NOT in mag16_barrier_statreset() -- these track
 * drain-internal sampling, not the barrier's own discardable
 * before-demobenchstart() laps.
 */
static long m16ir_drain_sampled_runs, m16ir_drain_sampled_spans;
static uint64_t m16ir_drain_cyc_open, m16ir_drain_cyc_loop;

/* Opus review round 1 (P2): saturating uint64_t->long, used only when
   formatting the drain report's cyc_open/cyc_loop fields for %ld below
   -- the accumulators themselves stay full-width uint64_t and are
   never truncated by this. A bare (long) cast would wrap silently and
   print a negative cycle count if a lap's accumulated cycles ever
   exceeded LONG_MAX (see the accumulators' own comment above for why
   that is not expected at the production default but is not provably
   impossible under DUKEMAGPACE). */
static long mag16_cyc_saturate(uint64_t c)
{
	return (c > (uint64_t)0x7fffffffL) ? 0x7fffffffL : (long)c;
}

/* Counters, reported per demo lap (D10), reset after each report. */
static long m16ir_drains, m16ir_overflows, m16ir_emit_runs, m16ir_emit_spans;
static long m16ir_flat_spans, m16ir_sky_spans;
static long m16ir_flat_decl_pal, m16ir_flat_decl_sheet, m16ir_flat_decl_log,
	m16ir_flat_decl_bounds;
long m16ir_sky_decl_partype, m16ir_sky_decl_pal, m16ir_sky_decl_k,
	m16ir_sky_decl_swal, m16ir_sky_decl_selfcheck, m16ir_sky_decl_pow2,
	m16ir_sky_decl_evof;
long m16ir_sky_reqfall;	/* D13/D14: request-scope decline count */
long m16ir_wall_reqfall;	/* S5a Task 5: split from m16ir_sky_reqfall,
				   wall/masked side of the same mw_rawscan site */

/*
 * Fas C PR3 (plan D1/D5): dorotatesprite's masked-vertical HUD columns.
 * calls/cols/px are D5 observability (accepted calls, columns emitted,
 * pixels emitted); decl_pal/decl_sheet/decl_flags are D1's per-call
 * decline counters by cause. Not static -- engine.c's dorotatesprite
 * increments these directly, same precedent as m16ir_sky_reqfall/
 * m16ir_wall_reqfall above (magpoly.c writes those; engine.c writes these).
 */
long m16ir_2d_calls, m16ir_2d_cols, m16ir_2d_px;
long m16ir_2d_decl_pal, m16ir_2d_decl_sheet, m16ir_2d_decl_flags;

/*
 * D3 ordering closure: set only by mag16_ir_2dspan (below), cleared only
 * by mag16_ir_drain(). Reviewer-driven deviation from the plan's literal
 * "file-scoped" text (Opus review round 1 P2 + independent Codex review,
 * both on this exact mechanism): a plain cross-TU mag16_ir_2d_flush() call
 * at every D3 site -- including the two world-phase-reachable ones,
 * w16_vlineasm1/w16_vlineasm4 -- costs a real `jsr` (this build has no LTO)
 * on every wall column, not the single predicted-false branch the "zero
 * cost to world phase" contract promises. mag16_ir_2d_pending is now
 * extern (not static) so mag16.h's mag16_ir_2d_flush() can inline the flag
 * test at the call site; only the actual barrier -- the genuinely rare
 * path -- stays an out-of-line call (mag16_ir_2d_flush_slow(), below).
 * Callers still only ever see the one-liner mag16_ir_2d_flush(); nothing
 * outside this file sets the flag directly. m16ir_2d_flushes is D5's
 * `flush` field: how many slow-path calls actually paid for a real
 * mag16_barrier().
 */
int mag16_ir_2d_pending;
static long m16ir_2d_flushes;
static long m16ir_chk_px, m16ir_chk_u1, m16ir_chk_uh, m16ir_chk_v1, m16ir_chk_vh,
	m16ir_chk_l, m16ir_chk_place, m16ir_chk_logged;
long m16ir_sky_chk_px, m16ir_sky_chk_u1, m16ir_sky_chk_uh, m16ir_sky_chk_v1,
	m16ir_sky_chk_vh, m16ir_sky_chk_l;

/* S3: wall/masked span counts and their judge counters (D9, D10). The
   judge counters are extern (mag16.h) -- magpoly.c's mw_wallir increments
   them at append time, mag16_ir_report() (below) owns print + reset. */
static long m16ir_wall_spans, m16ir_masked_spans;
static long m16ir_runs_h, m16ir_runs_v, m16ir_runs_vm, m16ir_runs_hm;
static long m16ir_class_integrity_fail;
long m16ir_wchk_px, m16ir_wchk_u1, m16ir_wchk_uh, m16ir_wchk_v1, m16ir_wchk_vh,
	m16ir_wchk_l, m16ir_wchk_place, m16ir_wchk_logged;
long m16ir_mchk_px, m16ir_mchk_u1, m16ir_mchk_uh, m16ir_mchk_v1, m16ir_mchk_vh,
	m16ir_mchk_l, m16ir_mchk_place, m16ir_mchk_logged;
/* hd-recovery D4: the sheet sub-column judge (the horizontal axis the ART
   texel judge cannot see -- see mw_wallir). Reported on their own line. */
long m16ir_wchk_s1, m16ir_wchk_sh, m16ir_mchk_s1, m16ir_mchk_sh;

/* S4: floor-sprite span count and its judge counters (D8, D9), owned by
   mag16_ir_report()'s reset, incremented by mag16_ir_fsspan below. */
static long m16ir_floor_spans;
static long m16ir_fs_decl_pal, m16ir_fs_decl_ypow2, m16ir_fs_decl_sheet,
	m16ir_fs_decl_log, m16ir_fs_decl_bounds;
long m16ir_fschk_px, m16ir_fschk_u1, m16ir_fschk_uh, m16ir_fschk_v1,
	m16ir_fschk_vh, m16ir_fschk_l, m16ir_fschk_place, m16ir_fschk_oob,
	m16ir_fschk_logged;

/*
 * Slope span count (D4), owned by mag16_ir_report()'s reset, incremented
 * by mag16_ir_slope_span below. Not static (Codex review round 1):
 * magslope_scan needs to read/restore these across its own mark/rollback
 * window so a clean evof rollback (nothing appended since the mark ever
 * reached hardware) does not leave discarded pieces counted as emitted
 * work in the D10 economics line.
 */
long m16ir_slope_pieces, m16ir_slope_px;
/* Slope decline/outcome + judge counters (D6/D9/D10), incremented by
   magpoly.c's magslope_scan/ms_do, owned/reset by mag16_ir_report(). */
long m16ir_slope_planes;
long m16ir_slope_decl_anim, m16ir_slope_decl_sheet;
long magslope_rej_evof, magslope_ir_partial;
long m16ir_slope_chk_px, m16ir_slope_chk_u1, m16ir_slope_chk_uh,
	m16ir_slope_chk_v1, m16ir_slope_chk_vh;

static void m16ir_open_run(mag16sheet *sh, unsigned char cls)
{
	if (m16ir_nruns >= M16IR_MAXRUNS) {
		mag16_ir_drain();
		m16ir_overflows++;
	}
	m16ir_cur_run = m16ir_nruns++;
	m16ir_run[m16ir_cur_run].sh = sh;
	m16ir_run[m16ir_cur_run].cls = cls;
	m16ir_run[m16ir_cur_run].first = m16ir_nspans;
	m16ir_run[m16ir_cur_run].count = 0;
}

/*
 * The one append choke point every appender (flat hook, sky builder, S3
 * wall builder) uses. A run breaks on sheet OR class change (D4) -- class
 * is internal only, the public S2 append entries below still pass M16IR_H
 * and their signatures are unchanged. Returns the span's index in
 * m16ir_span[].
 *
 * Fas C PR2 (plan D1): trailing `dl` is the per-pixel lightDelta the HS
 * (slope) class stages; every existing caller below passes 0, which is
 * exactly the constant the drain used to poke once per run before D1.
 */
static int m16ir_append(mag16sheet *sh, unsigned char cls, ULONG dest, UWORD len,
	ULONG u, ULONG v, LONG du, LONG dv, UWORD light, LONG dl)
{
	int idx;

	if (m16ir_nspans >= M16IR_MAXSPANS) {
		mag16_ir_drain();
		m16ir_overflows++;
	}
	if (m16ir_cur_run < 0 || m16ir_run[m16ir_cur_run].sh != sh
	    || m16ir_run[m16ir_cur_run].cls != cls)
		m16ir_open_run(sh, cls);

	idx = m16ir_nspans++;
	m16ir_span[idx].dest = dest;
	m16ir_span[idx].len  = len;
	m16ir_span[idx].light = light;
	m16ir_span[idx].u = u; m16ir_span[idx].v = v;
	m16ir_span[idx].du = du; m16ir_span[idx].dv = dv;
	m16ir_span[idx].dl = dl;
	m16ir_run[m16ir_cur_run].count++;
	return idx;
}

/*****************************************************************************/
/* Flats (D6)                                                               */
/*****************************************************************************/

void mag16_ir_flatopen(int picnum, int pal)
{
	/* Round-4 review P1: the same duke16live gap round 3 closed for
	   walls/masked (engine.c's diverts) also applies to flats -- one
	   choke point here covers every mag16_ir_flatopen call site
	   (ceilscan/florscan) instead of guarding each of them individually.
	   setviewtotile() repoints frameplace at an 8-bit tile buffer and
	   clears duke16live for exactly this reason; without this guard a
	   quicksave/security-camera/tilt-buffer offscreen render would have
	   Maggie DMA 2 bytes/pixel at the SCREEN's width into a small 8-bit
	   allocache block, well past its end. */
	extern int duke16live;
	mag16sheet *sh;

	m16ir_flat_open = 0;
	if (!mag16_ir_flats_on || !duke16live)
		return;
	if (pal != 0) { m16ir_flat_decl_pal++; return; }
	sh = mag16_sheet(picnum, 0);
	if (!sh) { m16ir_flat_decl_sheet++; return; }
	if (sh->logw != (picsiz[picnum] & 15) || sh->logh != (picsiz[picnum] >> 4)) {
		m16ir_flat_decl_log++;
		return;
	}
	m16ir_flat_sh = sh;
	m16ir_flat_log2size = sh->log2size;
	m16ir_flat_logw = sh->logw;
	m16ir_flat_logh = sh->logh;
	m16ir_flat_up = spanir_up(sh->log2size, sh->hdshift);
	m16ir_flat_hdshift = sh->hdshift;
	m16ir_flat_open = 1;
}

int mag16_ir_flatspan(void *p, unsigned int bx, unsigned int by,
	int bxinc, int byinc, int cnt, int shade, int yp)
{
	intptr_t idx;
	ULONG dest;
	UWORD light;
	int span_idx;
	uint32_t u824, v824;
	int32_t du824, dv824;
	unsigned int bx_right = bx, by_right = by;	/* pre-anchor, for the judge */

	if (!m16ir_flat_open)
		return 0;

	idx = ((intptr_t)p - frameplace) - cnt;
	if (idx < 0 || idx + cnt >= (intptr_t)xdim * ydim) {
		m16ir_flat_decl_bounds++;
		return 0;
	}

	bx -= (unsigned int)cnt * (unsigned int)bxinc;
	by -= (unsigned int)cnt * (unsigned int)byinc;

	if (shade_light_ver != a16_palette_version)
		build_shade_light();
	light = shade_light[shade & 255];

	spanir_flat_regs((uint32_t)bx, (uint32_t)by, (int32_t)bxinc, (int32_t)byinc,
		m16ir_flat_log2size, m16ir_flat_logw, m16ir_flat_logh,
		m16ir_flat_hdshift, &u824, &v824, &du824, &dv824);

	dest = (ULONG)frameplace + (ULONG)idx * 2;
	span_idx = m16ir_append(m16ir_flat_sh, M16IR_H, dest, (UWORD)(cnt + 1),
		(ULONG)u824, (ULONG)v824, (LONG)du824, (LONG)dv824, light, 0);
	m16ir_flat_spans++;

	if (mag16_ir_checkmode) {
		/*
		 * Placement judge (the ms_do lesson). dest/len are recomputed
		 * from lastx[yp] and a FRESH xr derived from p alone (not from
		 * cnt, which dest's own idx already used) -- xr = the pixel
		 * index p itself encodes, independent of what cnt claims the
		 * span's width is. This catches a wrong cnt at the call site,
		 * not just a wrong idx arithmetic here.
		 */
		intptr_t xr = ((intptr_t)p - frameoffset) - ylookup[yp];
		intptr_t expect_idx = (ylookup[yp] + lastx[yp] + frameoffset) - frameplace;
		ULONG expect_dest = (ULONG)frameplace + (ULONG)expect_idx * 2;
		int expect_len = (int)(xr - lastx[yp] + 1);
		if (expect_dest != dest || expect_len != cnt + 1)
			m16ir_chk_place++;

		if (m16ir_flatref_n < M16IR_MAXSPANS) {
			m16ir_flatref_t *ref = &m16ir_flatref[m16ir_flatref_n++];
			ref->span_idx = span_idx;
			/*
			 * The RIGHT-anchored (pre-subtraction) bx/by and cnt, not
			 * the already-anchored bx/by mag16_ir_flatspan's own u824
			 * was built from -- a bug in the "bx -= cnt*bxinc" step
			 * above would otherwise shift BOTH the emitted record and
			 * this reference identically and the judge would never
			 * see it (wr54's lesson: a judge sharing its subject's
			 * premise proves nothing). m16ir_judge_flat walks the
			 * classic reference from bx_right RIGHT TO LEFT, exactly
			 * as the CPU fallback loop (a16.c) actually does.
			 */
			ref->bx_right = bx_right; ref->by_right = by_right;
			ref->bxinc = bxinc; ref->byinc = byinc;
			ref->cnt = cnt;
			ref->logw = m16ir_flat_logw; ref->logh = m16ir_flat_logh;
			ref->up = m16ir_flat_up;
			ref->shade = shade;
		}
		return 0;	/* classic draws too: it is the visible/reference path */
	}

	return 1;	/* IR owns this pixel row; classic must not draw it */
}

/*****************************************************************************/
/* Floor sprites (S4, tasks/plan-s4-floor-sprites.md D6/D7/D8)              */
/*****************************************************************************/

/* Sprite-level state, cached once per drawsprite() floor branch (D6). */
static int m16ir_fs_open;
static mag16sheet *m16ir_fs_sh;
static int m16ir_fs_glogx, m16ir_fs_glogy, m16ir_fs_log2size, m16ir_fs_up;
static int m16ir_fs_hdshift;
static int m16ir_fs_vis, m16ir_fs_shade;

void mag16_ir_fsopen(int picnum, int pal, int glogx, int glogy, int vis,
	int shade)
{
	/* Same duke16live choke point as mag16_ir_flatopen (S3 round-4): an
	   offscreen 8-bit tile render must never have Maggie DMA 2-byte spans
	   into it. */
	extern int duke16live;
	extern int pow2long[32];
	mag16sheet *sh;

	m16ir_fs_open = 0;
	if (!mag16_ir_floor_on || !duke16live)
		return;
	if (pal != 0) { m16ir_fs_decl_pal++; return; }
	/*
	 * D6's ypow2 gate: the classic floor-sprite path corrects the WIDTH
	 * log for non-pow2 tiles (engine.c ~5064-5070, glogx passed here
	 * already reflects that correction) but has no equivalent correction
	 * for HEIGHT (section 2 of the plan) -- a non-pow2-height tile wraps
	 * v inside the sprite body on the classic path, which has no exact
	 * hardware span. Declined to CPU forever, frame-invariant.
	 */
	if (pow2long[glogy] != tilesizy[picnum]) { m16ir_fs_decl_ypow2++; return; }
	sh = mag16_sheet(picnum, 1);
	if (!sh) { m16ir_fs_decl_sheet++; return; }
	if (!sh->padded) {
		if (sh->logw != glogx || sh->logh != glogy) {
			m16ir_fs_decl_log++;
			return;
		}
	} else {
		/*
		 * Opus round-4: sh->tw/sh->th are SET FROM tilesizx/y (mag16.c's
		 * sheet builder), so the two equality terms below are always
		 * true by construction on a live sheet -- they cannot catch a
		 * wrong glogx. glogy is independently pinned by the ypow2 gate
		 * above; glogx had NOTHING pinning it to the tile on the padded
		 * arm, and the judge's own hw-vs-classic comparison can't catch
		 * it either (ushift+up == 32-glogx algebraically, so both sides
		 * reduce to the SAME shift of the SAME glogx -- a wrong glogx
		 * moves both sides identically). Pin glogx here exactly as
		 * engine.c's own correction produces it (picsiz's floor log,
		 * bumped by one iff not exact): pow2long[glogx] must cover tw,
		 * and pow2long[glogx-1] (if it exists) must NOT -- i.e. glogx is
		 * the smallest log2 whose power of two is >= tw.
		 */
		if (sh->tw != tilesizx[picnum] || sh->th != tilesizy[picnum]
		    || glogx > sh->log2size || glogy > sh->log2size
		    || pow2long[glogx] < sh->tw
		    || (glogx > 0 && pow2long[glogx - 1] >= sh->tw)) {
			m16ir_fs_decl_log++;
			return;
		}
	}
	m16ir_fs_sh = sh;
	m16ir_fs_glogx = glogx;
	m16ir_fs_glogy = glogy;
	m16ir_fs_log2size = sh->log2size;
	m16ir_fs_up = spanir_up(sh->log2size, sh->hdshift);
	m16ir_fs_hdshift = sh->hdshift;
	m16ir_fs_vis = vis;
	m16ir_fs_shade = shade;
	m16ir_fs_open = 1;
}

int mag16_ir_fsspan(void *p, unsigned int bx, unsigned int by, int bxinc,
	int byinc, int cnt, int shadeidx, int v, int x2, int yp)
{
	intptr_t idx;
	ULONG dest;
	UWORD light;
	uint32_t u824, v824;
	int32_t du824, dv824;
	int span_idx;

	if (!m16ir_fs_open)
		return 0;
	if (cnt <= 0)
		return 0;	/* classic draws nothing for cnt 0, a16.c w16_mhline */

	idx = (intptr_t)p - frameplace;
	if (idx < 0 || idx + cnt > (intptr_t)xdim * ydim) {
		m16ir_fs_decl_bounds++;
		return 0;
	}

	if (shade_light_ver != a16_palette_version)
		build_shade_light();
	light = shade_light[shadeidx & 255];

	spanir_flat_regs(bx, by, (int32_t)bxinc, (int32_t)byinc,
		m16ir_fs_log2size, m16ir_fs_glogx, m16ir_fs_glogy,
		m16ir_fs_hdshift, &u824, &v824, &du824, &dv824);

	dest = (ULONG)frameplace + (ULONG)idx * 2;
	/* len = cnt, NOT cnt+1: a floor row draws exactly x2-x1 pixels
	   (a16.c w16_mhline's "cntup16 >>= 16; cntup16 > 0" loop), unlike a
	   flat row's cnt+1 -- the off-by-one law of this stage (D8/quality
	   obligation 10). span_idx is kept (not discarded) so the placement
	   judge below can compare against what actually landed in the pool,
	   not just re-derive the same value cnt itself was built from
	   (Opus round-2: expect_len = x2-lastx[yp] and cnt = x2-x1 are the
	   SAME value by construction at the ceilspritehline call site, so
	   without reading the record back, that half of the check is a
	   tautology that can never fire). */
	span_idx = m16ir_append(m16ir_fs_sh, M16IR_HM, dest, (UWORD)cnt,
		(ULONG)u824, (ULONG)v824, (LONG)du824, (LONG)dv824, light, 0);
	m16ir_floor_spans++;

	if (mag16_ir_checkmode) {
		/*
		 * D8: judged here at append time (the sky/wall/masked
		 * precedent), every reference a FRESH expression from this
		 * call's own arguments -- never the record just appended,
		 * never m16ir_fs_open's cached derived values (quality
		 * obligation 3).
		 */
		/*
		 * The padded arm's hardware mask is the SHEET's wrap, but it is
		 * applied to a value spanir_wrap_texel produced at m16ir_fs_up,
		 * i.e. in ART texels -- so it has to be the sheet size expressed
		 * in ART texels, not in sheet texels (Opus review round 3, P2).
		 * At hdshift 0 the two are the same and this is the identical
		 * mask it always was. At hdshift 1 the raw sheet mask is twice
		 * too wide, which makes hu exceed the classic value's ring and
		 * turns spanir_wrapdiff's unsigned `mask + 1 - d` into an
		 * underflow -- a false hard mismatch, in the one instrument this
		 * delivery relies on to certify HD.
		 */
		unsigned masku = (unsigned)((1u << m16ir_fs_glogx) - 1u);
		unsigned maskv = (unsigned)((1u << m16ir_fs_glogy) - 1u);
		unsigned sheetmask = (unsigned)
			((1u << (m16ir_fs_log2size - m16ir_fs_hdshift)) - 1u);
		unsigned hwmasku = m16ir_fs_sh->padded ? sheetmask : masku;
		unsigned hwmaskv = m16ir_fs_sh->padded ? sheetmask : maskv;
		intptr_t expect_idx = (ylookup[yp] + lastx[yp] + frameoffset) - frameplace;
		ULONG expect_dest = (ULONG)frameplace + (ULONG)expect_idx * 2;
		int expect_len = x2 - lastx[yp];
		/*
		 * Opus round-2: expect_len (from x2/lastx[yp]) and cnt are the
		 * SAME value by construction at ceilspritehline's call site
		 * (x1 = lastx[y], cnt = x2-x1) -- comparing expect_len to cnt
		 * alone is a tautology that can never fire. Comparing against
		 * the RECORD's own len (what actually landed in the pool,
		 * m16ir_span[span_idx].len) is the independent check: it is the
		 * only thing here that would catch a wrong len at the append
		 * call itself (e.g. a flats-style cnt+1 regression).
		 */
		int place_bad = (expect_dest != dest || expect_len != cnt
			|| m16ir_span[span_idx].len != (UWORD)expect_len);
		int idx_j = spanir_fspr_classic_shade(v, m16ir_fs_vis, m16ir_fs_shade,
			numpalookups);
		int dl = (int)light - (int)shade_light[idx_j & 255];
		int oob_any = 0;
		int i;

		if (dl < 0) dl = -dl;

		if (place_bad) m16ir_fschk_place++;
		if (dl > 256) m16ir_fschk_l++;

		for (i = 0; i < cnt; i++) {
			unsigned hu = spanir_wrap_texel(u824, du824, i, m16ir_fs_up, hwmasku);
			unsigned hv = spanir_wrap_texel(v824, dv824, i, m16ir_fs_up, hwmaskv);
			unsigned cu = spanir_flat_classic_texel(bx, (int32_t)bxinc, i,
				m16ir_fs_glogx);
			unsigned cv = spanir_flat_classic_texel(by, (int32_t)byinc, i,
				m16ir_fs_glogy);
			unsigned du = spanir_wrapdiff(hu, cu, masku);
			unsigned dv = spanir_wrapdiff(hv, cv, maskv);
			int oob = m16ir_fs_sh->padded
				&& (hu >= (unsigned)(1 << m16ir_fs_glogx)
				    || hv >= (unsigned)(1 << m16ir_fs_glogy));

			m16ir_fschk_px++;
			if (du == 1) m16ir_fschk_u1++; else if (du > 1) m16ir_fschk_uh++;
			if (dv == 1) m16ir_fschk_v1++; else if (dv > 1) m16ir_fschk_vh++;
			if (oob) { m16ir_fschk_oob++; oob_any = 1; }

			if ((du > 1 || dv > 1 || oob
			     || ((du || dv) && m16ir_fschk_logged < 20))
			    && m16ir_fschk_logged < 50) {
				m16ir_fschk_logged++;
				buildprintf("irchk: floor pic %d i %d y %d | "
					"u %u/%u | v %u/%u | oob %d\n",
					m16ir_fs_sh->picnum, i, yp, hu, cu, hv, cv, oob);
			}
		}
		if ((place_bad || dl > 256 || oob_any) && m16ir_fschk_logged < 50) {
			m16ir_fschk_logged++;
			/*
			 * Opus round-3: dest/expect_dest and cnt/expect_len are
			 * equal by construction (round-2's note) -- printing them
			 * as the "got" pair actively misdirects for the one defect
			 * this check can actually catch. m16ir_span[span_idx].len
			 * is the record's own len, the quantity place_bad's live
			 * term compares against expect_len.
			 */
			buildprintf("irchk: floor pic %d y %d | l %d | "
				"place %u/%u len %d/%d\n",
				m16ir_fs_sh->picnum, yp, dl,
				(unsigned)dest, (unsigned)expect_dest,
				(int)m16ir_span[span_idx].len, expect_len);
		}

		return 0;	/* classic draws too: it is the visible/reference path */
	}

	return 1;	/* IR owns this row; classic must not draw it */
}

/*****************************************************************************/
/* Sky (D7's append side; the generator itself lives in magpoly.c)          */
/*****************************************************************************/

void mag16_ir_sky_span(mag16sheet *sh, void *dest, unsigned int len,
	unsigned int u824, unsigned int v824, int du824, unsigned short light)
{
	m16ir_append(sh, M16IR_H, (ULONG)dest, (UWORD)len, (ULONG)u824, (ULONG)v824,
		(LONG)du824, 0, light, 0);
	m16ir_sky_spans++;
}

/*****************************************************************************/
/* Slope (Fas C PR2 D4; the generator -- ms_do's IR target mode -- lives    */
/* in magpoly.c)                                                            */
/*****************************************************************************/

void mag16_ir_slope_span(mag16sheet *sh, void *dest, unsigned int len,
	unsigned int u824, unsigned int v824, int du824, int dv824,
	unsigned short light, long dl824)
{
	extern int duke16live;

	/* Same duke16live choke point as mag16_ir_flatopen/mag16_ir_fsopen:
	   grouscan reaches a sloped ceiling/floor through the identical
	   offscreen-render-capable code paths flats/floor sprites do, so a
	   quicksave/security-camera/tilt-buffer render must not have Maggie
	   DMA into a small 8-bit allocache block here either. */
	if (!mag16_ir_slope_on || !duke16live)
		return;
	m16ir_append(sh, M16IR_HS, (ULONG)dest, (UWORD)len, (ULONG)u824,
		(ULONG)v824, (LONG)du824, (LONG)dv824, light, dl824);
	m16ir_slope_pieces++;
	m16ir_slope_px += len;
}

/*****************************************************************************/
/* Walls, masked walls, wall/face sprites (S3, D4/D6)                       */
/*****************************************************************************/

void mag16_ir_vspan(mag16sheet *sh, void *dest, unsigned int len,
	unsigned int u824, unsigned int v824, int dv824, unsigned short light,
	int masked)
{
	m16ir_append(sh, masked ? M16IR_VM : M16IR_V, (ULONG)dest, (UWORD)len,
		(ULONG)u824, (ULONG)v824, 0, (LONG)dv824, light, 0);
	if (masked) m16ir_masked_spans++; else m16ir_wall_spans++;
}

/*****************************************************************************/
/* Fas C PR3: dorotatesprite's masked-vertical HUD columns (D2)             */
/*****************************************************************************/

/*
 * Thin entry: appends exactly as mag16_ir_vspan does with masked=1 (class
 * M16IR_VM, du implicitly 0 -- u is constant down a column, same structural
 * invariant mag16_ir_drain's check-mode integrity test enforces for every
 * V/VM run), then marks the D3 ordering-closure flag pending. dorotatesprite
 * calls this once per column of an eligible call; the caller has already
 * resolved sh (mag16_sheet(picnum,1)) and built u824/v824/dv824/light from
 * exactly the values the CPU column loop consumes (D1's per-call
 * eligibility test, self-reviewed line by line against bufplce/vplce/
 * vince/y1ve/y2ve/palookupoffs).
 */
void mag16_ir_2dspan(mag16sheet *sh, void *dest, unsigned int len,
	unsigned int u824, unsigned int v824, int dv824, unsigned short light)
{
	m16ir_append(sh, M16IR_VM, (ULONG)dest, (UWORD)len, u824, v824, 0,
		(LONG)dv824, light, 0);
	mag16_ir_2d_pending = 1;
}

/*
 * D3 ordering closure, slow path: the actual mag16_barrier() call, reached
 * only through mag16.h's inline mag16_ir_2d_flush() once it has already
 * seen mag16_ir_2d_pending true. Re-checks defensively (cheap on this
 * rarely-taken path) so a hypothetical direct call stays safe. Everywhere
 * mag16_ir_2d_flush() is actually called with the flag false -- in
 * particular every world-phase call -- costs one inlined load+branch, no
 * jsr (Opus review round 1 P2 + Codex review: the previous plain-function
 * version cost a real cross-TU call on every wall column).
 */
void mag16_ir_2d_flush_slow(void)
{
	if (mag16_ir_2d_pending) {
		m16ir_2d_flushes++;
		mag16_barrier();
	}
}

/*****************************************************************************/
/* Judge (flats, at drain time; D9)                                         */
/*****************************************************************************/

static void m16ir_judge_flat(void)
{
	int fi;

	for (fi = 0; fi < m16ir_flatref_n; fi++) {
		m16ir_flatref_t *ref = &m16ir_flatref[fi];
		m16irspan *rec = &m16ir_span[ref->span_idx];
		unsigned masku = (1u << ref->logw) - 1u, maskv = (1u << ref->logh) - 1u;
		UWORD classic_light;
		int dl, i;

		for (i = 0; i < (int)rec->len; i++) {
			unsigned hu = spanir_hw_texel(rec->u, rec->du, i, ref->up, ref->logw);
			unsigned hv = spanir_hw_texel(rec->v, rec->dv, i, ref->up, ref->logh);
			/* Walk the RIGHT-anchored reference from bx_right/by_right,
			 * i - cnt steps (<= 0), exactly as the CPU fallback loop
			 * (a16.c) walks right to left -- independent of the
			 * left-anchor subtraction mag16_ir_flatspan performed to
			 * build rec->u/rec->v, so a bug in THAT subtraction is
			 * visible here instead of cancelling out. */
			unsigned cu = spanir_flat_classic_texel(ref->bx_right, ref->bxinc,
				i - ref->cnt, ref->logw);
			unsigned cv = spanir_flat_classic_texel(ref->by_right, ref->byinc,
				i - ref->cnt, ref->logh);
			unsigned du = spanir_wrapdiff(hu, cu, masku);
			unsigned dv = spanir_wrapdiff(hv, cv, maskv);

			m16ir_chk_px++;
			if (du == 1) m16ir_chk_u1++; else if (du > 1) m16ir_chk_uh++;
			if (dv == 1) m16ir_chk_v1++; else if (dv > 1) m16ir_chk_vh++;
			if ((du > 1 || dv > 1 || ((du || dv) && m16ir_chk_logged < 20))
			    && m16ir_chk_logged < 50) {
				m16ir_chk_logged++;
				buildprintf("irchk: flat i %d | u %u/%u | v %u/%u\n",
					i, hu, cu, hv, cv);
			}
		}

		if (shade_light_ver != a16_palette_version)
			build_shade_light();
		classic_light = shade_light[ref->shade & 255];
		dl = (int)rec->light - (int)classic_light;
		if (dl < 0) dl = -dl;
		if (dl > 256) m16ir_chk_l++;
	}
	m16ir_flatref_n = 0;
}

/*****************************************************************************/
/* Mark/rollback: lets a per-run builder (mw_skyir) undo appends made       */
/* since the mark if it has to decline PARTWAY through a run, so a decline  */
/* is still all-or-nothing for that run and mw_rawrun's fallback draw does  */
/* not double-draw rows the IR already appended (review round 1 finding).  */
/*****************************************************************************/

static int m16ir_mark_nspans, m16ir_mark_nruns, m16ir_mark_run, m16ir_mark_count;
static long m16ir_mark_drains;

void mag16_ir_mark(void)
{
	m16ir_mark_nspans = m16ir_nspans;
	m16ir_mark_nruns = m16ir_nruns;
	m16ir_mark_run = m16ir_cur_run;
	m16ir_mark_count = (m16ir_cur_run >= 0) ? m16ir_run[m16ir_cur_run].count : 0;
	m16ir_mark_drains = m16ir_drains;
}

int mag16_ir_rollback(void)
{
	if (m16ir_drains != m16ir_mark_drains) {
		/*
		 * A pool-overflow drain fired since the mark: the marked
		 * state was already emitted, so there is nothing to restore
		 * TO -- but appends made AFTER that drain are still sitting
		 * unemitted and would otherwise survive this decline. For
		 * sky (mw_skyir), that means drawing a THIRD copy of rows
		 * mw_rawrun is about to redraw (review round 2, P2-1). For
		 * S3's wall/masked builder (mw_wallir, which never draws
		 * directly -- it only appends), it means the appended IR
		 * records would get EMITTED at the next drain on top of
		 * mw_rawrun's own draw for the same run -- a double-draw by
		 * a different mechanism, same underlying hazard: an append
		 * that outlives the decline that was supposed to cancel it.
		 * Both callers only ever append inside their own marked
		 * window (never anything else's spans), so discarding
		 * everything appended since the mark is safe either way:
		 * nothing else references m16ir_span[]/m16ir_run[] by index
		 * across this call.
		 *
		 * Fas C PR2 (plan D6, revised per Opus review rounds 2 and 3 --
		 * this comment itself was the finding both times: round 2
		 * caught it describing a partial-accept design round 1 already
		 * removed; round 3 caught the FIX for that still misstating
		 * which rows are lost, corrected below). Return 1 here purely
		 * as an OBSERVABILITY signal: a caller that still holds a
		 * reference to what was emitted (magslope_scan) can tell "lost
		 * to a drain" apart from an ordinary clean rollback and count
		 * it separately (magslope_ir_partial), but it declines to
		 * classic EITHER WAY -- rows from the evof row onward were
		 * never even appended at all (mwe overflow breaks the row loop
		 * before the next append), AND whatever WAS appended after the
		 * last auto-drain but before the evof row is exactly what
		 * `m16ir_nspans = 0` below discards, so "lost to a drain" does
		 * NOT mean "everything through this point is safely on
		 * hardware" -- only the prefix up to the auto-drain itself is.
		 * Existing callers (mw_rawscan) ignore the return value and
		 * keep declining unconditionally, unchanged.
		 */
		m16ir_nspans = 0;
		m16ir_nruns = 0;
		m16ir_cur_run = -1;
		return 1;
	}
	m16ir_nspans = m16ir_mark_nspans;
	m16ir_nruns = m16ir_mark_nruns;
	m16ir_cur_run = m16ir_mark_run;
	if (m16ir_cur_run >= 0)
		m16ir_run[m16ir_cur_run].count = m16ir_mark_count;
	return 0;
}

/*****************************************************************************/
/* Drain (D8)                                                               */
/*****************************************************************************/

void mag16_ir_drain(void)
{
	int ri;

	/*
	 * Fas C PR3 (plan D3): cleared unconditionally, ahead of the nruns==0
	 * early-out below -- a 2D append always opens a run (m16ir_append), so
	 * mag16_ir_2d_pending can only be set when m16ir_nruns != 0; this keeps
	 * both exit paths of this function consistent with "this drain has now
	 * flushed (or confirmed nothing to flush of) whatever was pending".
	 */
	mag16_ir_2d_pending = 0;

	if (m16ir_nruns == 0) {
		m16ir_flatref_n = 0;
		return;
	}

	if (mag16_ir_checkmode) {
		m16ir_judge_flat();
		/*
		 * D9's class<->modulo integrity counter. The append choke point
		 * (m16ir_append) already guarantees every span in a run shares
		 * that run's class by construction (a run breaks on class
		 * change), so there is nothing further to check about RUN
		 * membership -- what this verifies instead is the structural
		 * invariant a V/VM run's own class implies: walking DOWN a
		 * column, u is constant (du==0), unlike an H run (a flat/sky
		 * row), which steps u across columns. A nonzero du inside a
		 * V/VM run would mean some caller appended a horizontal-shaped
		 * record into a vertical run, which the modulo picked for that
		 * run (xdim*2) would then draw as a WRONG stride.
		 */
		for (ri = 0; ri < m16ir_nruns; ri++) {
			m16irrun *run = &m16ir_run[ri];
			int i;
			if (run->cls == M16IR_H) m16ir_runs_h++;
			else if (run->cls == M16IR_V) m16ir_runs_v++;
			else if (run->cls == M16IR_VM) m16ir_runs_vm++;
			else if (run->cls == M16IR_HM) m16ir_runs_hm++;
			/* Fas C PR2 (plan D2): M16IR_HS is counted by
			   mag16_ir_slope_span's own m16ir_slope_pieces, not by this
			   frozen h/v/vm/hm line -- deliberately excluded from the
			   else chain above so it can never fall into m16ir_runs_hm. */
			/* HM (S4) legitimately has du!=0 AND dv!=0 -- a floor row
			   steps u across columns exactly like an H row, so it is
			   exempted from the du==0 structural check exactly as H is.
			   Fas C PR2 (plan D3): HS is exempted the same way -- a slope
			   row also steps u across columns, and its judge is
			   append-time (D9), not this drain-time structural check. */
			if (run->cls == M16IR_H || run->cls == M16IR_HM
			 || run->cls == M16IR_HS) continue;
			for (i = 0; i < run->count; i++) {
				m16irspan *rec = &m16ir_span[run->first + i];
				if (rec->du != 0) m16ir_class_integrity_fail++;
			}
		}
	} else {
		for (ri = 0; ri < m16ir_nruns; ri++) {
			m16irrun *run = &m16ir_run[ri];
			ULONG modulo;
			UWORD mode;
			int sampled;
			unsigned int cyc_t0 = 0, cyc_t1;

			if (run->cls == M16IR_H) m16ir_runs_h++;
			else if (run->cls == M16IR_V) m16ir_runs_v++;
			else if (run->cls == M16IR_VM) m16ir_runs_vm++;
			else if (run->cls == M16IR_HM) m16ir_runs_hm++;
			/* Fas C PR2 (plan D2): HS excluded from the else chain, same
			   reasoning as the check-mode classify loop above. */
			if (run->count == 0) continue;
			/*
			 * D1: sample every 8th nonempty run. m16ir_emit_runs is the
			 * running count of nonempty runs already drained THIS lap
			 * (incremented once at the bottom of this iteration, after
			 * count==0 has already continued past) -- reading it here,
			 * before that increment, makes run 0, 8, 16, ... the sampled
			 * ones.
			 */
			sampled = (m16ir_emit_runs & 7) == 0;
			switch (run->cls) {
			case M16IR_V:
				modulo = (ULONG)xdim * 2;
				mode = (UWORD)(0x0004 | (bilinear ? 0x0001 : 0));
				break;
			case M16IR_VM:
				modulo = (ULONG)xdim * 2;
				mode = 0x0004;	/* P6: bilinear forced off for masked runs */
				break;
			case M16IR_HM:
				modulo = 2;
				mode = 0x0004;	/* same padded-edge-halo reasoning as VM */
				break;
			default:
				/* M16IR_H and M16IR_HS (D2): modulo 2, mode
				   0x0004|bilinear -- what the raw slope path gets today. */
				modulo = 2;
				mode = (UWORD)(0x0004 | (bilinear ? 0x0001 : 0));
				break;
			}
			/* D1 bracket O: run-open only -- mag16_rawbatch_x() (batch_open
			   + mode poke + conditional set_tex/set_modulo, F1) and the
			   non-HS lightDelta zero right below. Nothing else. */
			if (sampled)
				cyc_t0 = mag16_barrier_ccc();
			mag16_rawbatch_x(run->sh, modulo, mode);
			/*
			 * D2 anchor: non-HS runs zero lightDelta ONCE here, before the
			 * poke loop -- this is also what RE-ZEROES it for a non-HS run
			 * that follows an HS run (every non-HS run reaches this same
			 * statement on its own turn through the ri loop, regardless of
			 * what the previous run's class left in the register). HS runs
			 * skip this and poke lightDelta per span instead (below), so
			 * it is never left stale from a PRIOR HS run either.
			 */
			if (run->cls != M16IR_HS)
				MAGGIE->lightDelta = 0;
			/*
			 * Fas D PR2 (plan D4): variant 1 hoists the V/VM uDelta poke
			 * out of the span loop to here, exactly like the lightDelta
			 * zero above and for the same reason -- every V/VM run
			 * reaches this statement on its own turn through the ri loop,
			 * so a preceding H/HM/HS run's per-span du can never leak
			 * into it. Sound because V and VM records carry du == 0
			 * literally (mag16_ir_vspan / mag16_ir_2dspan) and check mode
			 * machine-checks that for every V/VM span. Note for the
			 * hardware read: this poke lands inside bracket O, so under
			 * DUKEMAGPOKE=1 the `open` figure grows by one poke per V/VM
			 * run while `loop` loses one poke per V/VM span.
			 */
			if (poke_variant == 1
			 && (run->cls == M16IR_V || run->cls == M16IR_VM))
				MAGGIE->uDelta = 0;
			if (sampled) {
				cyc_t1 = mag16_barrier_ccc();
				m16ir_drain_cyc_open += cyc_t1 - cyc_t0;
			}
			/* D1 bracket L: the whole span loop of THIS run only, when
			   sampled -- the poke-vs-overhead split inside it is read from
			   the -S evidence (D3) and Task 2's transform A/B, not from a
			   second bracket (D1: "a second pass is NOT possible -- stores
			   are live"). */
			if (sampled)
				cyc_t0 = mag16_barrier_ccc();
			/*
			 * Fas D PR1 Task 2 (plan D2): pointer-increment walk -- `rec`
			 * starts at run->first and is incremented per span, killing
			 * the indexed multiply (&m16ir_span[run->first + i]) and the
			 * repeated run->first re-read the old loop did every
			 * iteration. `cnt` hoists run->count into a local the loop
			 * counts down on. The class test that used to be
			 * re-evaluated on every span (`if (run->cls == M16IR_HS)`)
			 * is now decided ONCE per run, by which of these two loops
			 * runs -- the HS loop keeps the 8th poke unconditionally (it
			 * is the only class that reaches it), the non-HS loop never
			 * tests cls at all. `pace` hoists pace_num the same way;
			 * the `if (pace)` test itself stays (D2: removing it would
			 * change DUKEMAGPACE semantics, not worth it for one
			 * register test). Six data pokes + startLength: same order,
			 * same widths, both loops -- unchanged from the original.
			 */
			/*
			 * Fas D PR2 (plan D2): DUKEMAGPOKE variant dispatch. Decided
			 * ONCE per run, here, outside every span loop -- no variant
			 * test is ever evaluated per span. Variant 0 is the two loops
			 * above's text unchanged (plan D3: -S-proven byte-identical
			 * store sequence); 1-3 are the poke-reduction experiments the
			 * hardware session (plan D9) measures. Bracket L still wraps
			 * exactly this block, so every variant is measured by the
			 * instrument PR 1 already shipped.
			 *
			 * Order rules binding EVERY arm (plan D7): startLength is the
			 * job trigger and is written LAST; light (and, for HS, its
			 * lightDelta) before it; ascending order inside a wide store
			 * reproduces today's poke order by construction; no store to
			 * any address outside $DFF254, $DFF25E and $DFF270-$DFF282;
			 * no hardware register is ever read.
			 */
			{
				const m16irspan *rec = &m16ir_span[run->first];
				int cnt = run->count;
				long pace = pace_num;
				long variant = poke_variant;

				/* D4: variant 1 changes V/VM runs only -- every other
				   class needs its per-span uDelta and runs variant 0. */
				if (variant == 1 && run->cls != M16IR_V
				 && run->cls != M16IR_VM)
					variant = 0;

				/*
				 * Fas E (plan D3): stall-window probe arms. Active ONLY when
				 * DUKEMAGSTALL > 0 AND DUKEMAGPOKE itself is 0 -- checked
				 * against poke_variant (the flag), not the per-run `variant`
				 * local just above, so a run that `variant` already demoted to
				 * 0 (poke_variant==1, class isn't V/VM) still takes the
				 * untouched switch(variant) arm below, not a stall arm (D3:
				 * "in every other case (including DUKEMAGPOKE != 0) the
				 * existing arms run untouched"). With stall_n == 0 (the
				 * default) this branch is never taken and the switch below is
				 * byte-identical to before the probe existed (D7).
				 *
				 * Every arm reproduces variant 0's exact store sequence and
				 * order (see the order-rules comment above): pixDest, uCoord,
				 * vCoord, uDelta, vDelta, light, [lightDelta, HS only],
				 * startLength LAST, then the retained `if (pace) spin(...)`.
				 * Chain blocks are inserted only at the D3 mode-selected
				 * points; no MAGGIE-> store is reordered, added, or removed.
				 */
				if (stall_n > 0 && poke_variant == 0) {
					ULONG m16stall_v = 1;
					ULONG *m16stall_p = &m16stall_ring[0];
					long n = stall_n;
					/* D3 mode 1: a = b = ceil(n/3), c = remainder. n == 1
					   is the one clamp value (1..64) where 2*ceil(n/3) > n
					   (ceil(1/3) = 1, 2*1 = 2 > 1), so the plan's formula
					   alone would leave c negative -- M16_STALL_ALU/LOAD
					   take an int k, so a negative c would set every high
					   bit and run 127 chain steps instead of the intended
					   1 (Opus review round: caught by hand-tracing N=1,
					   the lowest, most diagnostic point on the D5 curve).
					   Fall back to a single N-step block for that one
					   value; every other N in the clamp keeps a == b. */
					long a = (n + 2) / 3;
					long b = a;
					long c = n - a - b;
					if (c < 0) {
						a = n;
						b = 0;
						c = 0;
					}

					if (run->cls == M16IR_HS) {
						switch (stall_mode) {
						case 1:
							for (; cnt; cnt--, rec++) {
								MAGGIE->pixDest     = (APTR)rec->dest;
								MAGGIE->uCoord      = rec->u;
								M16_STALL_ALU(m16stall_v, (int)a);
								MAGGIE->vCoord      = rec->v;
								MAGGIE->uDelta      = rec->du;
								MAGGIE->vDelta      = rec->dv;
								M16_STALL_ALU(m16stall_v, (int)b);
								MAGGIE->light       = rec->light;
								MAGGIE->lightDelta  = rec->dl;
								MAGGIE->startLength = rec->len;
								M16_STALL_ALU(m16stall_v, (int)c);
								if (pace)
									spin((long)rec->len * pace * spins_per_us / 1000);
							}
							break;
						case 2:
							for (; cnt; cnt--, rec++) {
								MAGGIE->pixDest     = (APTR)rec->dest;
								MAGGIE->uCoord      = rec->u;
								MAGGIE->vCoord      = rec->v;
								MAGGIE->uDelta      = rec->du;
								MAGGIE->vDelta      = rec->dv;
								MAGGIE->light       = rec->light;
								MAGGIE->lightDelta  = rec->dl;
								MAGGIE->startLength = rec->len;
								M16_STALL_LOAD(m16stall_p, (int)n);
								if (pace)
									spin((long)rec->len * pace * spins_per_us / 1000);
							}
							break;
						case 0:
						default:
							for (; cnt; cnt--, rec++) {
								MAGGIE->pixDest     = (APTR)rec->dest;
								MAGGIE->uCoord      = rec->u;
								MAGGIE->vCoord      = rec->v;
								MAGGIE->uDelta      = rec->du;
								MAGGIE->vDelta      = rec->dv;
								MAGGIE->light       = rec->light;
								MAGGIE->lightDelta  = rec->dl;
								MAGGIE->startLength = rec->len;
								M16_STALL_ALU(m16stall_v, (int)n);
								if (pace)
									spin((long)rec->len * pace * spins_per_us / 1000);
							}
							break;
						}
					} else {
						switch (stall_mode) {
						case 1:
							for (; cnt; cnt--, rec++) {
								MAGGIE->pixDest     = (APTR)rec->dest;
								MAGGIE->uCoord      = rec->u;
								M16_STALL_ALU(m16stall_v, (int)a);
								MAGGIE->vCoord      = rec->v;
								MAGGIE->uDelta      = rec->du;
								MAGGIE->vDelta      = rec->dv;
								M16_STALL_ALU(m16stall_v, (int)b);
								MAGGIE->light       = rec->light;
								MAGGIE->startLength = rec->len;
								M16_STALL_ALU(m16stall_v, (int)c);
								if (pace)
									spin((long)rec->len * pace * spins_per_us / 1000);
							}
							break;
						case 2:
							for (; cnt; cnt--, rec++) {
								MAGGIE->pixDest     = (APTR)rec->dest;
								MAGGIE->uCoord      = rec->u;
								MAGGIE->vCoord      = rec->v;
								MAGGIE->uDelta      = rec->du;
								MAGGIE->vDelta      = rec->dv;
								MAGGIE->light       = rec->light;
								MAGGIE->startLength = rec->len;
								M16_STALL_LOAD(m16stall_p, (int)n);
								if (pace)
									spin((long)rec->len * pace * spins_per_us / 1000);
							}
							break;
						case 0:
						default:
							for (; cnt; cnt--, rec++) {
								MAGGIE->pixDest     = (APTR)rec->dest;
								MAGGIE->uCoord      = rec->u;
								MAGGIE->vCoord      = rec->v;
								MAGGIE->uDelta      = rec->du;
								MAGGIE->vDelta      = rec->dv;
								MAGGIE->light       = rec->light;
								MAGGIE->startLength = rec->len;
								M16_STALL_ALU(m16stall_v, (int)n);
								if (pace)
									spin((long)rec->len * pace * spins_per_us / 1000);
							}
							break;
						}
					}
				} else {
				switch (variant) {
				case 1:
					/* 6 pokes: uDelta was written once at run-open
					   above. Relative order of the survivors unchanged. */
					for (; cnt; cnt--, rec++) {
						MAGGIE->pixDest     = (APTR)rec->dest;
						MAGGIE->uCoord      = rec->u;
						MAGGIE->vCoord      = rec->v;
						MAGGIE->vDelta      = rec->dv;
						MAGGIE->light       = rec->light;
						MAGGIE->startLength = rec->len;
						if (pace)
							spin((long)rec->len * pace * spins_per_us / 1000);
					}
					break;
				case 2:
					/* AMMX 64-bit pair stores: {u,v} -> $DFF270 and
					   {du,dv} -> $DFF278. 5 stores/span instead of 7;
					   HS folds light+lightDelta into one .l, so it is
					   5 instead of 8. */
					if (run->cls == M16IR_HS) {
						for (; cnt; cnt--, rec++) {
							MAGGIE->pixDest     = (APTR)rec->dest;
							m16_poke_uv64(rec);
							m16_poke_dudv64(rec);
							M16_LIGHTPAIR       = M16_LIGHTPAIR_VAL(rec);
							MAGGIE->startLength = rec->len;
							if (pace)
								spin((long)rec->len * pace * spins_per_us / 1000);
						}
					} else {
						for (; cnt; cnt--, rec++) {
							MAGGIE->pixDest     = (APTR)rec->dest;
							m16_poke_uv64(rec);
							m16_poke_dudv64(rec);
							MAGGIE->light       = rec->light;
							MAGGIE->startLength = rec->len;
							if (pace)
								spin((long)rec->len * pace * spins_per_us / 1000);
						}
					}
					break;
				case 3:
					/* move16: the 16 bytes at &rec->u (u,v,du,dv) land on
					   $DFF270-$DFF27F in one instruction. 4 stores/span
					   instead of 7 (HS: 4 instead of 8). */
					if (run->cls == M16IR_HS) {
						for (; cnt; cnt--, rec++) {
							MAGGIE->pixDest     = (APTR)rec->dest;
							m16_poke_uvdudv16(rec);
							M16_LIGHTPAIR       = M16_LIGHTPAIR_VAL(rec);
							MAGGIE->startLength = rec->len;
							if (pace)
								spin((long)rec->len * pace * spins_per_us / 1000);
						}
					} else {
						for (; cnt; cnt--, rec++) {
							MAGGIE->pixDest     = (APTR)rec->dest;
							m16_poke_uvdudv16(rec);
							MAGGIE->light       = rec->light;
							MAGGIE->startLength = rec->len;
							if (pace)
								spin((long)rec->len * pace * spins_per_us / 1000);
						}
					}
					break;
				case 0:
				default:
					if (run->cls == M16IR_HS) {
						for (; cnt; cnt--, rec++) {
							MAGGIE->pixDest     = (APTR)rec->dest;
							MAGGIE->uCoord      = rec->u;
							MAGGIE->vCoord      = rec->v;
							MAGGIE->uDelta      = rec->du;
							MAGGIE->vDelta      = rec->dv;
							MAGGIE->light       = rec->light;
							/* D2: 8th poke, HS only, BEFORE startLength --
							   startLength is the trigger write and must stay
							   last, exactly as ms_do stages it (magpoly.c
							   st.lightDelta before st.startLength). */
							MAGGIE->lightDelta  = rec->dl;
							MAGGIE->startLength = rec->len;
							if (pace)
								spin((long)rec->len * pace * spins_per_us / 1000);
						}
					} else {
						for (; cnt; cnt--, rec++) {
							MAGGIE->pixDest     = (APTR)rec->dest;
							MAGGIE->uCoord      = rec->u;
							MAGGIE->vCoord      = rec->v;
							MAGGIE->uDelta      = rec->du;
							MAGGIE->vDelta      = rec->dv;
							MAGGIE->light       = rec->light;
							MAGGIE->startLength = rec->len;
							if (pace)
								spin((long)rec->len * pace * spins_per_us / 1000);
						}
					}
					break;
				}
				}
			}
			if (sampled) {
				cyc_t1 = mag16_barrier_ccc();
				m16ir_drain_cyc_loop += cyc_t1 - cyc_t0;
				m16ir_drain_sampled_runs++;
				m16ir_drain_sampled_spans += run->count;
			}
			m16ir_emit_runs++;
			m16ir_emit_spans += run->count;
		}
	}

	m16ir_drains++;
	m16ir_nruns = 0;
	m16ir_nspans = 0;
	m16ir_cur_run = -1;
	m16ir_flatref_n = 0;
}

/*****************************************************************************/
/* Report (D10)                                                             */
/*****************************************************************************/

void mag16_ir_report(void)
{
	/*
	 * hd-full D7/D8/D9, printed BEFORE the mag16_on guard below: the CPU HD
	 * arms are not Maggie state and keep working with DUKEMAG=0 or no
	 * maggie.library at all, which is precisely the configuration whose
	 * coverage most needs reporting.
	 *
	 * A NEW line (D14 -- existing lines keep their format). `resident` is
	 * how many tiles the sidecar published, i.e. what the CPU HD arms can
	 * reach at all, so a log with 0 there is a log where none of this
	 * delivery ran. The rest is per class: how many spans or columns each
	 * sampler actually drew from HD art, which is what makes a class that
	 * silently stayed 1x attributable (quality obligation 4). `mixed` is
	 * the one COST counter -- 4-wide vline calls that met the accelerated
	 * paths' own entry condition (all four lanes undone, all four palettes
	 * live) and lost it because HD claimed some lanes but not all. A call
	 * that failed that condition anyway is not counted. All
	 * session-cumulative, not per lap: these are rare enough that a per-lap
	 * number is usually 0 and says nothing.
	 */
	buildprintf("mag16 hdt: resident %ld | cols %ld mixed %ld | flat %ld "
		"slope %ld fspr %ld rotspr %ld\n",
		hd_tiles_resident, hd_vline_cols, hd_vline_mixed, hd_flat_spans,
		hd_slope_calls, hd_fspr_spans, hd_rotspr_spans);

	if (!mag16_on)
		return;

	buildprintf("mag16 ir: drains %ld (emit runs %ld spans %ld, overflow %ld) | "
		"flat spans %ld sky spans %ld wall spans %ld masked spans %ld "
		"floor spans %ld\n",
		m16ir_drains, m16ir_emit_runs, m16ir_emit_spans, m16ir_overflows,
		m16ir_flat_spans, m16ir_sky_spans, m16ir_wall_spans, m16ir_masked_spans,
		m16ir_floor_spans);
	buildprintf("mag16 ir runs: h %ld v %ld vm %ld hm %ld | flags wallir %s "
		"maskir %s floorir %s\n",
		m16ir_runs_h, m16ir_runs_v, m16ir_runs_vm, m16ir_runs_hm,
		mag16_ir_walls_on ? "on" : "off", mag16_ir_masked_on ? "on" : "off",
		mag16_ir_floor_on ? "on" : "off");
	buildprintf("mag16 ir declined: flat pal %ld sheet %ld log %ld bounds %ld | "
		"sky partype %ld pal %ld k %ld swal %ld selfcheck %ld pow2 %ld evof %ld "
		"| reqfall sky %ld wall %ld | floor pal %ld ypow2 %ld sheet %ld log %ld "
		"bounds %ld\n",
		m16ir_flat_decl_pal, m16ir_flat_decl_sheet, m16ir_flat_decl_log,
		m16ir_flat_decl_bounds, m16ir_sky_decl_partype, m16ir_sky_decl_pal,
		m16ir_sky_decl_k, m16ir_sky_decl_swal, m16ir_sky_decl_selfcheck,
		m16ir_sky_decl_pow2, m16ir_sky_decl_evof, m16ir_sky_reqfall,
		m16ir_wall_reqfall, m16ir_fs_decl_pal, m16ir_fs_decl_ypow2,
		m16ir_fs_decl_sheet, m16ir_fs_decl_log, m16ir_fs_decl_bounds);
	/* Fas C PR2 (plan D10): new line, slope-via-IR. `pieces` is the
	   emitted-span count that verifies the plan section 0 economics
	   calc; `planes` counts every plane this lap the IR pipeline
	   actually owned (occluded or fully drawn -- NOT an evof decline,
	   which always falls through to classic, revised per Opus review
	   round 1); the declined counters are the IR-mode-only subset of
	   magslope_rej_anim/sheet just above (that pair stays raw+IR
	   combined, unchanged, per the existing "magslope:" line's own
	   frozen contract in magpoly.c); `partial` counts declines that
	   ALSO lost an already-appended batch to a pool-overflow drain
	   along the way (magpoly.c's evof handling). */
	buildprintf("mag16 ir slope: planes %ld pieces %ld px %ld | declined "
		"anim %ld sheet %ld evof %ld partial %ld\n",
		m16ir_slope_planes, m16ir_slope_pieces, m16ir_slope_px,
		m16ir_slope_decl_anim, m16ir_slope_decl_sheet, magslope_rej_evof,
		magslope_ir_partial);
	/* Fas C PR3 (plan D5): new line, dorotatesprite masked-vertical HUD
	   columns via IR. `flush` counts D3's conditional barriers actually
	   taken (mag16_ir_2d_flush() found the flag set), not how often the
	   accessor was called. */
	buildprintf("mag16 ir 2d: calls %ld cols %ld px %ld flush %ld | "
		"declined pal %ld sheet %ld flags %ld\n",
		m16ir_2d_calls, m16ir_2d_cols, m16ir_2d_px, m16ir_2d_flushes,
		m16ir_2d_decl_pal, m16ir_2d_decl_sheet, m16ir_2d_decl_flags);
	if (mag16_ir_checkmode) {
		buildprintf("irchk: flat px %ld | u +-1 %ld hard %ld | v +-1 %ld hard %ld "
			"| light %ld | place %ld\n",
			m16ir_chk_px, m16ir_chk_u1, m16ir_chk_uh, m16ir_chk_v1,
			m16ir_chk_vh, m16ir_chk_l, m16ir_chk_place);
		buildprintf("irchk: sky px %ld | u +-1 %ld hard %ld | v +-1 %ld hard %ld "
			"| light %ld\n",
			m16ir_sky_chk_px, m16ir_sky_chk_u1, m16ir_sky_chk_uh,
			m16ir_sky_chk_v1, m16ir_sky_chk_vh, m16ir_sky_chk_l);
		buildprintf("irchk: wall px %ld | u +-1 %ld hard %ld | v +-1 %ld hard %ld "
			"| light %ld | place %ld\n",
			m16ir_wchk_px, m16ir_wchk_u1, m16ir_wchk_uh, m16ir_wchk_v1,
			m16ir_wchk_vh, m16ir_wchk_l, m16ir_wchk_place);
		buildprintf("irchk: masked px %ld | u +-1 %ld hard %ld | v +-1 %ld hard %ld "
			"| light %ld | place %ld | class %ld\n",
			m16ir_mchk_px, m16ir_mchk_u1, m16ir_mchk_uh, m16ir_mchk_v1,
			m16ir_mchk_vh, m16ir_mchk_l, m16ir_mchk_place,
			m16ir_class_integrity_fail);
		/* hd-recovery D4/D11: a NEW line -- every existing one above keeps
		   its exact format. The sub-column is the horizontal HD axis; on a
		   1x (hdshift 0) package it is the ART texel and these must be 0
		   for the same reason the u fields are. */
		buildprintf("irchk: hd sub | wall +-1 %ld hard %ld | masked +-1 %ld "
			"hard %ld\n", m16ir_wchk_s1, m16ir_wchk_sh,
			m16ir_mchk_s1, m16ir_mchk_sh);
		buildprintf("irchk: floor px %ld | u +-1 %ld hard %ld | v +-1 %ld hard %ld "
			"| light %ld | place %ld | oob %ld\n",
			m16ir_fschk_px, m16ir_fschk_u1, m16ir_fschk_uh, m16ir_fschk_v1,
			m16ir_fschk_vh, m16ir_fschk_l, m16ir_fschk_place, m16ir_fschk_oob);
		/* Fas C PR2 (plan D9/D10): no light or place field -- the slope
		   judge deliberately narrows its scope to u/v, matching the raw
		   judge's own scope (F14). */
		buildprintf("irchk: slope px %ld | u +-1 %ld hard %ld | v +-1 %ld "
			"hard %ld\n",
			m16ir_slope_chk_px, m16ir_slope_chk_u1, m16ir_slope_chk_uh,
			m16ir_slope_chk_v1, m16ir_slope_chk_vh);
	}

	/* D3 (Fas C PR1) + D3b (Fas C PR1b): mag16_barrier() per-lap stats --
	   how often it is asked, how often that was the expensive
	   (batch_active) tail, how many of the drains it forced actually
	   found a non-empty IR, and how many microseconds were spent inside
	   that expensive tail (sacrificial span + WaitBlit + optional spin
	   ONLY -- see the mag16_barrier_ccc() bracket comment for scope),
	   converted from accumulated CCC cycles at the measured 101.35 MHz
	   clock (MAG16_CCC_HZ). This line is new in the same unshipped PR as
	   D3, so extending its format (not just appending a new line) is
	   allowed -- no shipped parser depends on it yet. */
	buildprintf("mag16 barrier: calls %ld expensive %ld irdrain %ld wait %ld us\n",
		bar_lap_calls, bar_lap_expensive, bar_lap_irdrain,
		(long)((bar_lap_waitcyc * 1000000ULL) / MAG16_CCC_HZ));
	bar_lap_calls = bar_lap_expensive = bar_lap_irdrain = 0;
	bar_lap_waitcyc = 0;

	/* Fas D PR1 (plan D1): sampled drain micro-brackets. `runs`/`spans`
	   are this lap's full drain totals (m16ir_emit_runs/spans, read here
	   BEFORE the reset two lines below); `sampled runs`/`spans` are the
	   subset of those that were bracketed (every 8th nonempty run);
	   `open`/`loop` are raw accumulated CCC cycles (not microseconds --
	   unlike the barrier line above, this is a small fraction of a lap's
	   total drain work at the production default) over ONLY bracket O /
	   bracket L of the sampled runs -- see the static accumulators'
	   comment for exact scope and self-cost. `open` is bracket O only
	   (mag16_rawbatch_x + the lightDelta zero), NOT the modulo/mode
	   switch just above it -- "run-open" in the plan's D1 text, not the
	   whole per-run setup. `loop` is bracket L's whole span loop, which
	   under DUKEMAGPACE!=0 also includes that pace's own spin() -- at
	   the default pace_num==0 this is one register test per span and
	   negligible, but a nonzero pace makes `loop` a poke-plus-deliberate-
	   stall figure, not a poke-only one (Opus review round 1). Cast via
	   mag16_cyc_saturate() rather than a bare (long): with a large
	   DUKEMAGPACE and a long lap, cyc_loop above can in principle exceed
	   LONG_MAX before this report runs -- clamping keeps the field from
	   going negative instead of silently misreporting it (the underlying
	   accumulator itself is untouched, so this changes only how an
	   already-measured value is displayed, never what is measured). */
	buildprintf("mag16 drain: runs %ld spans %ld | sampled %ld runs %ld spans "
		"open %ld cyc loop %ld cyc\n",
		m16ir_emit_runs, m16ir_emit_spans, m16ir_drain_sampled_runs,
		m16ir_drain_sampled_spans, mag16_cyc_saturate(m16ir_drain_cyc_open),
		mag16_cyc_saturate(m16ir_drain_cyc_loop));
	m16ir_drain_sampled_runs = m16ir_drain_sampled_spans = 0;
	m16ir_drain_cyc_open = m16ir_drain_cyc_loop = 0;

	m16ir_drains = m16ir_overflows = m16ir_emit_runs = m16ir_emit_spans = 0;
	m16ir_flat_spans = m16ir_sky_spans = m16ir_wall_spans = m16ir_masked_spans = 0;
	m16ir_floor_spans = 0;
	m16ir_runs_h = m16ir_runs_v = m16ir_runs_vm = m16ir_runs_hm = 0;
	m16ir_flat_decl_pal = m16ir_flat_decl_sheet = m16ir_flat_decl_log = 0;
	m16ir_flat_decl_bounds = 0;
	m16ir_sky_decl_partype = m16ir_sky_decl_pal = m16ir_sky_decl_k = 0;
	m16ir_sky_decl_swal = m16ir_sky_decl_selfcheck = m16ir_sky_decl_pow2 = 0;
	m16ir_sky_decl_evof = 0;
	m16ir_sky_reqfall = 0;
	m16ir_wall_reqfall = 0;
	m16ir_fs_decl_pal = m16ir_fs_decl_ypow2 = m16ir_fs_decl_sheet = 0;
	m16ir_fs_decl_log = m16ir_fs_decl_bounds = 0;
	m16ir_chk_px = m16ir_chk_u1 = m16ir_chk_uh = m16ir_chk_v1 = m16ir_chk_vh = 0;
	m16ir_chk_l = m16ir_chk_place = m16ir_chk_logged = 0;
	m16ir_sky_chk_px = m16ir_sky_chk_u1 = m16ir_sky_chk_uh = 0;
	m16ir_sky_chk_v1 = m16ir_sky_chk_vh = m16ir_sky_chk_l = 0;
	m16ir_wchk_px = m16ir_wchk_u1 = m16ir_wchk_uh = m16ir_wchk_v1 = m16ir_wchk_vh = 0;
	m16ir_wchk_l = m16ir_wchk_place = m16ir_wchk_logged = 0;
	m16ir_mchk_px = m16ir_mchk_u1 = m16ir_mchk_uh = m16ir_mchk_v1 = m16ir_mchk_vh = 0;
	m16ir_mchk_l = m16ir_mchk_place = m16ir_mchk_logged = 0;
	m16ir_wchk_s1 = m16ir_wchk_sh = m16ir_mchk_s1 = m16ir_mchk_sh = 0;
	m16ir_class_integrity_fail = 0;
	m16ir_fschk_px = m16ir_fschk_u1 = m16ir_fschk_uh = m16ir_fschk_v1 = m16ir_fschk_vh = 0;
	m16ir_fschk_l = m16ir_fschk_place = m16ir_fschk_oob = m16ir_fschk_logged = 0;
	m16ir_slope_planes = m16ir_slope_pieces = m16ir_slope_px = 0;
	m16ir_slope_decl_anim = m16ir_slope_decl_sheet = 0;
	magslope_rej_evof = magslope_ir_partial = 0;
	m16ir_slope_chk_px = m16ir_slope_chk_u1 = m16ir_slope_chk_uh = 0;
	m16ir_slope_chk_v1 = m16ir_slope_chk_vh = 0;
	m16ir_2d_calls = m16ir_2d_cols = m16ir_2d_px = m16ir_2d_flushes = 0;
	m16ir_2d_decl_pal = m16ir_2d_decl_sheet = m16ir_2d_decl_flags = 0;
}

#endif /* __AMIGA__ */
