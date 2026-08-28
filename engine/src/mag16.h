/*
 * mag16 -- Maggie hardware span backend for DUKE16 mode (Fas 2).
 * See mag16.c. Called from a16.c (span dispatch) and amilayer.c (lifecycle).
 */

#ifndef MAG16_H
#define MAG16_H

#include <stdint.h>

extern int mag16_on;		/* library open, DUKEMAG != 0, duke16 active */
extern int mag16_types;		/* 1 = wall columns, 2 = flat spans, 4 = masked walls */

int  mag16_init(void);		/* after the 16-bit screen opens; 0 = unavailable */
void mag16_shutdown(void);

/*
 * MSC2 D3, opus-review fix: takes a private snapshot of tilesizx[]/
 * tilesizy[]/picanm[]/palette[] for the artcrc content-ID check, so that
 * check is immune to later in-session mutation of those SAME globals by
 * unrelated game code (src/game.c:7788 unconditionally zeroes
 * tilesizx/tilesizy[MIRROR] right after loadpics() on every single boot;
 * src/menues.c and engine/src/engine.c's allocatepermanenttile() also
 * rewrite specific slots later, mid-session, before a possible screen-
 * mode-change re-init). Must be called exactly once, after loadpics()
 * succeeds and before mag16_init() can first run -- src/game.c's
 * Startup() (the game) and engine/src/build.c's own startup sequence
 * (the level editor, which shares this same engine and reaches
 * mag16_init() too) are the two call sites, each a local-extern
 * declaration (mirrors src/premap.c:741's existing pattern, since
 * mag16.h is not on either file's include path). A missed/late call
 * fails closed: mag16_artcrc()
 * would then hash all-zero snapshot arrays, which cannot match a real
 * package's artcrc, so the cache is disabled rather than silently
 * trusted with wrong data.
 */
void mag16_snapshot_art(void);

/*****************************************************************************/
/* duke3d.hdt -- CPU-side 2x indexed art (plan hd-full D7/D8/D9)             */
/*****************************************************************************/

/*
 * hd_tileoff[picnum] is that tile's column-major 2x indexed art inside the
 * sidecar's single permanent arena, or NULL when the tile has none -- which
 * is the whole gate: with no duke3d.hdt present every entry is NULL and
 * every HD arm in a16.c is off, so output is byte-identical to hd-full PR 1
 * (decision D12).
 *
 * hd_w2/hd_h2 are the 2x dimensions the payload was VALIDATED at. They bound
 * every read (hd_texel, engine/src/hdart.h) instead of tilesizx[]*2, so a
 * mid-session change to the ART dimension globals can make a sampler decline
 * but can never make it read outside the arena.
 *
 * NOT brightness-gated, unlike the sheet cache: at curbrightness != 0
 * mag16_sheet() bypasses the cache entirely and every tile is served 1x by
 * the runtime builder, while these arms keep drawing HD.
 */
extern unsigned char *hd_tileoff[];
extern unsigned short hd_w2[], hd_h2[];
extern long hd_tiles_resident;	/* published entries; see the hdt report line */
/* Per-class service counters -- what each sampler actually DREW from HD art,
   as opposed to what the index offers. Reported on the "mag16 hdt:" line.
   hd_vline_mixed is a cost counter, not a coverage one: 4-wide vline calls
   that met the accelerated paths' entry condition (all lanes undone, all
   palettes live) and lost it because HD claimed some lanes but not all. */
extern long hd_slope_calls;		/* D9: slope calls that took the HD arm */
extern long hd_vline_cols, hd_vline_mixed;
extern long hd_flat_spans, hd_fspr_spans, hd_rotspr_spans;

/*
 * D9: can this tile's CPU HD art be addressed with Build's picsiz logs?
 * engine.c's grouscan routing and a16.c's w16_slopevlin arm MUST agree here
 * -- a slope routed away from the TEX8 fast arm to an arm that then declines
 * is strictly slower AND still 1x, with nothing in the log to say so (Opus
 * review round 1, P2). One definition, in a16.c beside the samplers.
 */
int hd_logs_usable(int picnum, int logx, int logy);

/*
 * slope16 (a16.c): the sloped-plane ROW kernel and its per-plane setup.
 * engine.c's slope16_scan is the only caller. Declared HERE, in the one
 * header both files include, so the two cannot disagree about the calling
 * convention -- they did once, and a register-args definition against a
 * stack-args declaration cost a hardware session (see w16_sloperow).
 */
int w16_setupsloperow(const void *tile, const void *paladdr, int picnum,
	int logx, int logy, int gx1, int gy1, int gxinc, int gyinc, int gzinc,
	int vis, int shade, int npal);
void w16_sloperow(void *p, int len, int gx2, int gy2, int gzx, int ybase);
extern long sr16_exact_segs;	/* horizon-crossing segments drawn exactly */
extern long sr16_hd_planes;	/* planes drawn from 2x art */
extern int sr16_probe;		/* DUKESLOPEROWPROBE=1: the four-mode cycle probe */
extern int sr16_armcyc_on;	/* DUKESLOPECYC=1: arm the per-arm cyc/px report */
void sr16_arm_plane(void);	/* per-plane tick for the cyc/px report */
void sr16_arm_report(void);
void sr16_probe_plane(void);
void sr16_probe_report(void);

/*
 * D8: dorotatesprite's rotated arms. Defined in engine/src/a16.c, called
 * from engine.c's dorotatesprite beside the setuprhlineasm4 /
 * setuprmhlineasm4 / tsetupspritevline it already makes -- those kernels
 * receive a tile POINTER and two fraction words, never a picnum or a step,
 * so the HD arms cannot derive what they need without this.
 *
 * uinc/vinc are the per-pixel step in 16.16 with the CALLER's sign
 * convention: the row arms draw leftward and are given xv2/yv2, the
 * translucent column arm draws downward and is given xv/yv. A call that
 * declines (no HD art, or a geometry disagreement) simply turns the HD arms
 * off until the next setup.
 */
void hd_rotspr_setup(int picnum, int uinc, int vinc, int ysiz,
	const unsigned char *tilebase);

/* A cached DXT1 sheet for a tile, or NULL if the tile cannot be sheeted. */
typedef struct mag16sheet {
	int picnum;
	unsigned char *dxt1;	/* 2048-aligned */
	int log2size;			/* sheet is S x S, S = 1 << log2size */
	int logw, logh;			/* tile log2 sizes, or -1 when not pow2 */
	int tw, th;				/* real tile size; th may be non-pow2 (sky) */
	/*
	 * Section 69: a PADDED sheet. Masked tiles (sprites) have arbitrary
	 * width, which the square-power-of-two rule forbids -- but a sprite
	 * NEVER WRAPS: it is drawn once across its own width and stops. So the
	 * tile is copied into the top-left of the next power-of-two square and
	 * everything outside it is set to the transparent index, which DXT1's
	 * 3-colour mode leaves unwritten. Any coordinate that rounds past the
	 * tile lands on transparent padding instead of wrapping onto the
	 * opposite edge. tw/th stay the REAL tile size (a16.c derives a column
	 * from them); the raw path wraps against the SHEET instead.
	 */
	int padded;
	int masked;				/* built with index 255 on DXT1's transparent slot */
	/*
	 * S1 sheetpack cache: 0 for a runtime-built sheet (base level only,
	 * today's behaviour). >0 for a cache-loaded sheet: the number of
	 * DXT1 levels contiguous after dxt1, largest (this sheet) first,
	 * down to 32x32 (tasks/plan-s1-sheetpack.md decision 3). The
	 * renderer does not consume this yet (decision 8) -- texSize stays
	 * plain log2size everywhere.
	 */
	unsigned char mips;
	/* Sheet scale step vs the ART tile: 0 = 1x, 1 = 2x (HD). tw/th stay
	   the ART dimensions; this says how much bigger the packed sheet is.
	   Consumed by the `up = 24 - log2size + hdshift` UV shift. */
	unsigned char hdshift;
	/*
	 * S5a: explicit slot-state marker for the direct-index table (same
	 * idiom magpoly.c's mptab already uses, mptab[h].used = 1). A slot is
	 * either untouched (used=0, zero-init at startup), a negative entry
	 * (used=1, dxt1=NULL -- "this tile cannot be sheeted"), or a live
	 * sheet (used=1, dxt1!=NULL).
	 */
	unsigned char used;
	/*
	 * S5a Task 4: the curbrightness a build/load sampled (Brightness
	 * slider / F11 rebuilds curpalettefaded via a real per-row gamma
	 * curve away from brightness 0). A lookup hit whose stamp disagrees
	 * with the CURRENT curbrightness evicts and rebuilds -- see
	 * mag16_sheet()'s brightness check.
	 */
	unsigned char brightness;
	/*
	 * MSC2 Task 4 (D10): 1 when dxt1 points INTO the permanent preload
	 * arena (msc_arena + entry offset) rather than its own individually
	 * AllocMem'd block. Such a slot must never be FreeMem'd or charged
	 * against m16bytes -- the whole arena is one allocation, freed once
	 * at shutdown. Default 0 (runtime-built and lazily-loaded sheets).
	 */
	unsigned char resident;
} mag16sheet;

/*
 * masked = 0 builds an all-opaque sheet (4-colour blocks, every texel
 * written). masked = 1 puts Build's index 255 on DXT1 index 3 in a 3-colour
 * block, which IS the hardware's transparency -- confirmed by Gunnar: there
 * is no colour key, the endpoint order selects the mode.
 */
mag16sheet *mag16_sheet(int picnum, int masked);

/*
 * Current palette-fade multipliers, 0..255 per channel (255 = no fade).
 * The single evaluation point of the multiplicative fade model: Maggie
 * feeds it to lightRGBA, a16 applies it to its 565 base table, so both
 * paths fade identically. See mag16_fade_mul() for why that matters.
 */
void mag16_fade_mul(unsigned int *mr, unsigned int *mg, unsigned int *mb);

/*
 * One wall column: h pixels down from dst (a real byte address in the
 * RGB565 frame), u = tile column utexel plus the sub-texel offset ufrac
 * (0..255 in 1/256 ART texel, hd-recovery D3 -- 128 is the texel centre and
 * reproduces the pre-recovery behaviour), v walking vplc16/vinc16 in 8.16
 * TILE texels. shade indexes the calibrated light curve.
 */
void mag16_wallspan(void *dst, mag16sheet *sh, int utexel, int ufrac,
	unsigned int vplc16, int vinc16, int h, int shade);

/*
 * One flat span: len pixels rightward from dst; coords/steps in the packed
 * hline format (u in the top logw bits, v in the top logh bits).
 */
void mag16_flatspan(void *dst, mag16sheet *sh, unsigned int bx, unsigned int by,
	int bxinc, int byinc, int len, int shade);

/* Slim-path (wr9): open batch + bind sheet + modulo 2 once per run; pace once
   per row with the row's pixel total. The emitter writes the span registers
   inline between them. */
void mag16_rawbatch(mag16sheet *sh);
void mag16_pace(long px);
long mag16_pace_get(void);
int  mag16_boundpic(void);

/*
 * Completion barrier: wait until every issued span has landed. Called by
 * a16.c before any CPU write that could overlap Maggie output, and by
 * showframe() before the frame is copied out. Cheap when nothing is pending.
 */
void mag16_barrier(void);

/* Map an 8-bit palookup pointer to (palnum, shade); -1 if unknown. */
int mag16_decode_pal(const void *tab8, int *shade);

/*
 * The calibrated shade -> TEXLight curve (unity $FF00), shared with the
 * polygon path so hardware-lit walls match hardware-lit flats. Builds itself
 * on first use and after a palette change, so it is safe with DUKEMAG=0.
 */
unsigned short mag16_shadelight(int shade);

/*
 * The polygon path drives the SAME register block through maggie.library.
 * Bracket a burst of library draws with these:
 *   enter -- opens mag16's batch, so mag16_barrier() knows work is in flight
 *            and OwnBlitter() is held for the completion handshake;
 *   leave -- forgets the cached texture/modulo, which the library has just
 *            overwritten behind mag16's back.
 * Without the pair, a frame whose only Maggie work came from polygons would
 * never be waited for, and the next span would skip a register write it needs.
 */
void mag16_poly_enter(void);
void mag16_poly_leave(void);

/*****************************************************************************/
/* S2: per-frame span IR + batched emitter for opaque flats and             */
/* parallaxtype-0 sky (tasks/plan-s2-span-ir.md).                           */
/*****************************************************************************/

/*
 * Kill-switch for a16.c's OLD flat divert (a16.c w16_hlineasm4): 1 when
 * DUKEFLATIR is active, so the divert must not also draw the same pixels.
 * Single owner per surface -- never both.
 */
extern int mag16_ir_flats_on;

/* Raw DUKESKYIR flag: magpoly.c's mw_skyir combines this with its own
 * magwall_on (sky IR inherits the raw path's init dependency, exactly as
 * DUKESKYRAW does today). Raw DUKEIRCHECK flag: read by both mag16.c
 * (flat judge, drain-vs-emit choice) and magpoly.c (sky judges at
 * append time). */
extern int mag16_ir_skyir_on;
extern int mag16_ir_checkmode;

/*
 * Flat plane hook (D6), called once per ceiling/floor plane:
 *   1. mag16_ir_flatopen(picnum, pal) from ceilscan()/florscan(), right
 *      after sethlinesizes() -- evaluates the frame-invariant gates once
 *      (flag on, pal==0, sheet exists, logw/logh match) and caches the
 *      result.
 *   2. mag16_ir_flatspan(...) from hline(), once per row of that plane.
 *      Returns 1 when the IR owns the draw (classic must not draw this
 *      span); returns 0 when the plane was declined, the row fell
 *      out of frame bounds, or DUKEIRCHECK is on (record appended,
 *      classic must still draw it as the visible/reference path). yp is
 *      used only for the DUKEIRCHECK placement judge (an independent
 *      lastx[yp]-based recomputation of dest/len); harmless to pass when
 *      the flag is off.
 */
void mag16_ir_flatopen(int picnum, int pal);
int  mag16_ir_flatspan(void *p, unsigned int bx, unsigned int by,
	int bxinc, int byinc, int cnt, int shade, int yp);

/*
 * Sky append (D7), called from magpoly.c's mw_skyir once per emitted
 * row-piece. u824/v824/du824 are already in 8:24 sheet units (dv824 is
 * implicitly 0 -- sky rows never step v); light is the calibrated curve
 * value for the run. Opens a new IR run when the sheet changes from the
 * currently open one (no caller-visible run handle needed).
 */
void mag16_ir_sky_span(mag16sheet *sh, void *dest, unsigned int len,
	unsigned int u824, unsigned int v824, int du824, unsigned short light);

/*
 * Mark the current append position; rollback undoes every append made
 * since (same run only). Lets mw_skyir stay all-or-nothing per run even
 * though it appends rows incrementally: mark before the row loop,
 * rollback on a mid-run decline (D7's "all or nothing" was written for
 * the pre-append-loop pass-A world; this preserves that property in an
 * append-as-you-go builder). A pool-overflow drain between mark and
 * rollback makes rollback a no-op (see mag16.c) -- accepted, not hidden.
 *
 * Fas C PR2 (plan D6, revised per Opus review round 1 -- see the
 * handover): mag16_ir_rollback() now returns nonzero when the mark was
 * lost to a pool-overflow drain since mag16_ir_mark() -- the spans it
 * would have restored to are already emitted to hardware and cannot be
 * undone. magslope_scan reads the return value only as an observability
 * signal (counted in magslope_ir_partial) -- it still declines the whole
 * plane to classic either way, because a drain-loss here does NOT mean
 * "everything up to this point is safely on hardware, decline nothing
 * further": rows after the last auto-drain may never have been appended
 * at all (see magslope_scan's own comment at its evof handling).
 * mw_rawscan's existing call site ignores the return value entirely and
 * keeps declining the whole request unconditionally, unchanged. Returns
 * 0 on an ordinary clean rollback to the mark.
 */
void mag16_ir_mark(void);
int  mag16_ir_rollback(void);

/*
 * Sky decline + judge counters, owned by mag16_ir_report()'s reset but
 * INCREMENTED by magpoly.c's mw_skyir (which does the sky-specific gating
 * and the append-time judge -- D9 lets the judge run wherever is
 * convenient, only the comparison itself is locked). Not static so both
 * files agree on one definition.
 */
extern long m16ir_sky_decl_partype, m16ir_sky_decl_pal, m16ir_sky_decl_k,
	m16ir_sky_decl_swal, m16ir_sky_decl_selfcheck, m16ir_sky_decl_pow2,
	m16ir_sky_decl_evof;
extern long m16ir_sky_chk_px, m16ir_sky_chk_u1, m16ir_sky_chk_uh,
	m16ir_sky_chk_v1, m16ir_sky_chk_vh, m16ir_sky_chk_l;
/*
 * D13/D14 (deletion commit): request-scope all-or-nothing. mw_rawscan
 * (magpoly.c) marks once before its whole per-run loop; any run's decline
 * outside check mode rolls the WHOLE request back to that mark and hands
 * it to classic instead of the (now-deleted) mw_rawrun per-run fallback.
 * Named for D13's sky case (the common one -- mw_wallir "never declines a
 * column once eligible" per D6, so its own contribution here is the rare
 * defensive len>2047 guard).
 */
extern long m16ir_sky_reqfall;
/*
 * S5a Task 5: split from m16ir_sky_reqfall (same request-scope rollback
 * site, mw_rawscan) so a wall/masked request-fall is attributable
 * separately from a sky one on a standard hardware log -- the name was
 * sky-specific (D13's common case) but the counter was silently lumping
 * in wall/masked request-scope declines too.
 */
extern long m16ir_wall_reqfall;

/*
 * Drain every pending IR run through the certified raw-span emitter
 * (mag16_rawbatch + 7 pokes/span) in submission order, then reset the
 * pool. Called from the end of drawrooms() (the primary site), the
 * prologue of mag16_barrier() (safety: any in-frame barrier flushes
 * pending IR first), and internally on pool overflow. Idempotent when
 * nothing is pending. Under DUKEIRCHECK, judges the pending flat records
 * instead of emitting (sky judges at append time) and never touches a
 * register.
 */
void mag16_ir_drain(void);

/* Per-lap counters + judge report; called from demobenchreport() right
 * after magwall_report(). Resets its counters after printing. */
void mag16_ir_report(void);

/*****************************************************************************/
/* S3: walls, masked walls and wall/face sprites on vertical spans          */
/* (tasks/plan-s3-wall-ir.md).                                              */
/*****************************************************************************/

/*
 * DUKEWALLIR (opaque solid walls) and DUKEMASKIR (masked walls, wall
 * sprites, face sprites) -- both default ON (opt-out), value-tested per
 * mag16_init's existing idiom. mag16_ir_walls_on additionally requires
 * mag16_types&1 (D5, mirrors the S2 flat flag's DUKEMAG-bit tie);
 * mag16_ir_masked_on is deliberately NOT tied to mag16_types&4 -- that bit
 * keeps gating only the old per-column masked fallback (a16.c
 * m16_try_wall_x), which stays off by default.
 */
extern int mag16_ir_walls_on;
extern int mag16_ir_masked_on;

/*
 * Vertical span append (D4/D6), called from magpoly.c's mw_wallir once per
 * column. u824/v824/dv824 are the certified wall-branch conversion
 * (spanir_wall_v824/dv824, mag16.h's spanir_math.h); du is implicitly 0 (u
 * is constant down a wall column). masked selects the M16IR_VM run class
 * (bilinear forced off at drain, P6) instead of M16IR_V.
 */
void mag16_ir_vspan(mag16sheet *sh, void *dest, unsigned int len,
	unsigned int u824, unsigned int v824, int dv824, unsigned short light,
	int masked);

/*
 * Wall/masked judge counters (D9), judged at APPEND time inside
 * mw_wallir (r is live there; sky precedent) -- so these are extern like
 * the sky counters, incremented by magpoly.c, owned/reset by
 * mag16_ir_report(). Wall (opaque) and masked counters are SEPARATE sets
 * so an R4/R5-style independent-toggle hardware run can isolate either.
 */
extern long m16ir_wchk_px, m16ir_wchk_u1, m16ir_wchk_uh, m16ir_wchk_v1,
	m16ir_wchk_vh, m16ir_wchk_l, m16ir_wchk_place, m16ir_wchk_logged;
extern long m16ir_mchk_px, m16ir_mchk_u1, m16ir_mchk_uh, m16ir_mchk_v1,
	m16ir_mchk_vh, m16ir_mchk_l, m16ir_mchk_place, m16ir_mchk_logged;

/*****************************************************************************/
/* S4: opaque floor sprites on horizontal masked spans                      */
/* (tasks/plan-s4-floor-sprites.md).                                        */
/*****************************************************************************/

/*
 * DUKEFLOORIR (opaque floor sprites, (cstat&48)==32 && (cstat&2)==0)
 * default ON (opt-out), same value-tested idiom as the other DUKE*IR flags.
 * NOT tied to mag16_types (D5, the masked-flag precedent) -- exported after
 * mag16_on=1 like mag16_ir_masked_on.
 */
extern int mag16_ir_floor_on;

/*
 * Floor-sprite plane hook (D6/D7), called once per sprite then once per row:
 *   1. mag16_ir_fsopen(picnum, pal, glogx, glogy, vis, shade) from the
 *      drawsprite() floor branch's opaque arm, right where msethlineshift
 *      is called -- evaluates the frame-invariant sprite-level gates (flag
 *      on, duke16live, pal==0, glogy pow2 (D6's ypow2 gate -- the classic
 *      path has no y-axis pow2 correction), sheet exists and is consistent)
 *      and caches the result. glogx/glogy are the CORRECTED picsiz logs
 *      (engine.c's own xspan fix for non-pow2 width), never the sheet's
 *      own logw/logh (padded sheets carry -1 there).
 *   2. mag16_ir_fsspan(...) from ceilspritehline(), once per row. Returns 1
 *      when the IR owns the draw (classic mhline must not draw this row);
 *      returns 0 when the sprite was declined, the row fell out of bounds,
 *      or DUKEIRCHECK is on (record appended, classic still draws it as the
 *      visible/reference path). v/x2/yp are judge-only inputs (D8),
 *      harmless to pass when the flag is off. len = cnt exactly (a floor
 *      row draws x2-x1 pixels, a16.c w16_mhline -- NOT cnt+1 like flats).
 */
void mag16_ir_fsopen(int picnum, int pal, int glogx, int glogy, int vis,
	int shade);
int  mag16_ir_fsspan(void *p, unsigned int bx, unsigned int by, int bxinc,
	int byinc, int cnt, int shadeidx, int v, int x2, int yp);

/*
 * Floor judge counters (D8), owned by mag16_ir_report()'s reset, incremented
 * by mag16_ir_fsspan (judged at append time, like the sky/wall/masked
 * judges). Separate set from flat/sky/wall/masked -- an R4-style isolated
 * hardware run can attribute a hard mismatch to floor sprites specifically.
 */
extern long m16ir_fschk_px, m16ir_fschk_u1, m16ir_fschk_uh, m16ir_fschk_v1,
	m16ir_fschk_vh, m16ir_fschk_l, m16ir_fschk_place, m16ir_fschk_oob,
	m16ir_fschk_logged;

/*****************************************************************************/
/* Fas C PR2: sloped planes as horizontal affine spans through the span-IR  */
/* (tasks/plan-fasc-pr2.md). Not a masked class (M16IR_HS is unrelated to   */
/* M16IR_HM/VM's bilinear-off masked-sheet handling).                       */
/*****************************************************************************/

/*
 * DUKESLOPEIR (opt-out, default ON) wired up in mag16_init() (plan D7);
 * declared here so magpoly.c's magslope_scan can read it. Precedence with
 * the raw diagnostic path (DUKESLOPERAW / magslope_on, magpoly.h) is
 * magslope_scan's: raw wins when magslope_on is set, IR otherwise.
 */
extern int mag16_ir_slope_on;

/*
 * Slope append (D4), called from magpoly.c's ms_do once per emitted row
 * piece, in IR target mode. u824/v824/du824/dv824/light/dl824 are exactly
 * what ms_do stages into its `st` register image for the raw path (same
 * chunking, same fine-halving, same ms_exact endpoints, same
 * DUKESLOPESWAP handling, same 8.24 conversion) -- this call site differs
 * from the raw MWMAG pokes only in destination (an appended IR record
 * instead of a direct register write). Guards on mag16_ir_slope_on and
 * duke16live itself (flats/floor-sprite precedent: grouscan reaches sloped
 * planes through the same offscreen-render-capable ceiling/floor code
 * paths flats do, unlike sky/wall). `long` here, not the AmigaOS LONG
 * typedef (plan D4's literal type) -- this header is included by files
 * (engine.c) that reach it before any exec/types.h, and plain `long` is
 * the identical 32-bit type on this target without that dependency.
 */
void mag16_ir_slope_span(mag16sheet *sh, void *dest, unsigned int len,
	unsigned int u824, unsigned int v824, int du824, int dv824,
	unsigned short light, long dl824);

/*
 * Slope decline/outcome counters (D6/D10), incremented by magpoly.c's
 * magslope_scan, owned/reset by mag16_ir_report(). magslope_rej_evof /
 * magslope_ir_partial keep the plan's exact names even though they are
 * defined here (D6's all-or-nothing mwe event-chain overflow handling,
 * IR mode only -- raw mode keeps its own unrelated magwall_raw_evof
 * fallback-and-keep-drawing behavior, untouched). Both count a DECLINE
 * (magslope_scan always returns 0 on evof, revised per Opus review round
 * 1); magslope_ir_partial narrows to the sub-case where the decline also
 * lost an already-appended batch to a pool-overflow drain along the way.
 */
extern long m16ir_slope_planes;
extern long m16ir_slope_decl_anim, m16ir_slope_decl_sheet;
extern long magslope_rej_evof, magslope_ir_partial;
/*
 * Slope emitted-piece/pixel counters (D4/D10), incremented by
 * mag16_ir_slope_span, owned/reset by mag16_ir_report(). Exposed (not
 * static) so magslope_scan can snapshot/restore them across its own
 * mark/rollback window on a clean evof rollback -- see magslope_scan.
 */
extern long m16ir_slope_pieces, m16ir_slope_px;

/*
 * Slope append-time judge counters (D9), incremented by magpoly.c's ms_do
 * under DUKEIRCHECK, owned/reset by mag16_ir_report(). Light is
 * deliberately not judged here, matching the raw path's own judge scope.
 */
extern long m16ir_slope_chk_px, m16ir_slope_chk_u1, m16ir_slope_chk_uh,
	m16ir_slope_chk_v1, m16ir_slope_chk_vh;

/*****************************************************************************/
/* Fas C PR3: dorotatesprite's masked-vertical HUD columns as M16IR_VM      */
/* spans (tasks/plan-fasc-pr3.md). Opaque/horizontal/translucent 2D stays   */
/* on the CPU -- only the masked-vertical branch (weapon sprites, HUD       */
/* digits/icons at a==0/1024) is in scope.                                  */
/*****************************************************************************/

/*
 * DUKE2DIR (opt-out, default ON), value-tested per mag16_init's existing
 * idiom. NOT tied to mag16_types (D4, the masked/floor/slope precedent) --
 * exported after mag16_on=1. dorotatesprite reads this directly alongside
 * mag16_on && duke16live (D1's per-call eligibility test).
 */
extern int mag16_ir_2d_on;

/*
 * 2D masked-vertical column append (D2), called from dorotatesprite once
 * per column of an eligible call. Appends via the same M16IR_VM machinery
 * mag16_ir_vspan uses (masked=1, du implicitly 0, class M16IR_VM) and marks
 * the D3 ordering-closure flag pending -- see mag16_ir_2d_flush() below.
 * u824/v824/dv824 are the certified wall-branch conversion helpers
 * (spanir_wall_v824/dv824, spanir_math.h), same as mag16_ir_vspan's caller.
 */
void mag16_ir_2dspan(mag16sheet *sh, void *dest, unsigned int len,
	unsigned int u824, unsigned int v824, int dv824, unsigned short light);

/*
 * D1 per-call decline counters (pal/sheet/flags) and observability counters
 * (calls/cols/px), owned/reset by mag16_ir_report()'s D5 line, incremented
 * directly by dorotatesprite's per-call eligibility test and emission loop
 * -- same non-static extern-counter precedent as m16ir_sky_reqfall/
 * m16ir_wall_reqfall (magpoly.c increments those; engine.c increments
 * these).
 */
extern long m16ir_2d_calls, m16ir_2d_cols, m16ir_2d_px;
extern long m16ir_2d_decl_pal, m16ir_2d_decl_sheet, m16ir_2d_decl_flags;

/*
 * D3 ordering closure: dorotatesprite's masked-vertical IR emission can
 * leave a run appended but not yet on hardware (mag16_ir_drain only runs
 * from drawrooms()'s end-of-world-phase call, mag16_barrier()'s own
 * prologue, or on pool overflow) at the moment 2D/HUD code goes on to poke
 * Maggie or the CPU-visible frame through a DIFFERENT path that does not
 * itself drain first (F7: w16_vlineasm1/w16_vlineasm4 call m16_try_wall
 * FIRST, which pokes hardware immediately; clearview/clearallviews/
 * printext256/drawline256/screencapture write frameplace directly with no
 * barrier at all). mag16_ir_2d_flush() below is the one-liner call site for
 * all of them: it barriers ONLY when a 2D append is actually pending, so it
 * is zero cost everywhere else -- in particular, zero cost to the world
 * phase, whose spans never set mag16_ir_2d_pending.
 *
 * Inlined here (Opus review round 1 P2 + independent Codex review, both on
 * this exact mechanism): w16_vlineasm1/w16_vlineasm4 are reachable from the
 * WORLD phase too (opaque solid walls), not just 2D/HUD -- a plain
 * cross-TU mag16_ir_2d_flush() call there costs a real `jsr` (this build
 * has no LTO) on every wall column, undermining the "zero cost" contract
 * in the one place it matters most. mag16_ir_2d_pending is therefore
 * extern, not file-scoped as the plan's literal D3 text has it -- callers
 * still only ever touch it through this one-liner, never directly; only
 * mag16_ir_2dspan (sets it) and mag16_ir_drain (clears it), both in
 * mag16.c, write it. The actual mag16_barrier() call stays out-of-line
 * (mag16_ir_2d_flush_slow(), mag16.c) since it is the genuinely rare path.
 */
extern int mag16_ir_2d_pending;
void mag16_ir_2d_flush_slow(void);
static inline void mag16_ir_2d_flush(void)
{
	if (mag16_ir_2d_pending)
		mag16_ir_2d_flush_slow();
}

#endif
