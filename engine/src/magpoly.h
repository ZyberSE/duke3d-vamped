/*
 * magpoly -- Maggie 3D polygon backend. See magpoly.c.
 *
 * Two independent front ends feed it:
 *   DUKEMAGPOLY=1  Polymost hands it whole polygons (magpoly_drawpoly).
 *   DUKEWALLPOLY=1 the CLASSIC renderer's wallscan() hands it walls as a
 *                  handful of quads instead of one span per column
 *                  (magwall_scan). This is the fast path -- Build's classic
 *                  visibility is 8x cheaper than Polymost's front end and
 *                  produces the same pixels at 1.00x overdraw.
 */

#ifndef MAGPOLY_H
#define MAGPOLY_H

extern int magpoly_on;		/* Polymost -> Maggie polygons */
extern int magwall_on;		/* classic wallscan -> Maggie quads */
extern int magwall_sky;		/* DUKESKYRAW: raw path also takes parascan's sky */

int  magpoly_init(void *screen16, int xres, int yres);
void magpoly_shutdown(void);
void magpoly_beginframe(void);
void magpoly_endframe(void);
void magSetWorldMatrixWrap(float *m);

/* 1 = drawn by Maggie, 0 = caller must fall back to the software raster. */
int magpoly_drawpoly(const double *px, const double *py, const double *dd,
	const double *uu, const double *vv, int n, int picnum, int pal, int shade);

/*
 * Everything wallscan() knows about one wall, in the engine's own units.
 * Passed as a struct so the engine's statics (globalzd, globalyscale, ...)
 * do not have to become globals just to be read once.
 *
 * uwal/dwal/swal/lwal and umost/dmost are indexed by WINDOW column; y values
 * are WINDOW rows. winx/winy are windowx1/windowy1, i.e. the offset to screen
 * coordinates, which is what Maggie rasterises in.
 */
typedef struct magwallreq {
	int x1, x2;
	const short *uwal, *dwal;
	const int   *swal, *lwal;
	/*
	 * hd-recovery D4: the sub-texel offset of lwal[], 0..255 in 1/256 ART
	 * texel (engine.c lwallf[]). NULL when the caller has none -- parascan,
	 * whose sky path keeps its own u generator (plan D6) -- and the wall
	 * builders then fall back to the ART texel centre, which is what they
	 * emitted before this feature.
	 */
	const int   *lwalf;
	const short *umost, *dmost;
	int picnum, pal, shade, vis;	/* vis = globvis */
	int xpanning;					/* globalxpanning */
	int zd, yscale, shiftval, horiz;
	int winx, winy;					/* windowx1, windowy1 */
	int winx2, winy2;				/* windowx2, windowy2, inclusive */
	int xdim, ydim;
	void *frame;					/* frameplace: byte address of the RGB565 frame */
	intptr_t frameoffset;			/* engine's frameoffset, in PIXELS (raw path) */
	int issky;						/* wallscan reached from parascan */
	/*
	 * Section 69: the masked path. maskwallscan clips against
	 * startumost/startdmost in WINDOW coordinates, not umost/dmost in screen
	 * ones, so the caller passes those arrays already offset by windowx1 and
	 * sets clipyoff = windowy1 for the subtraction a pointer cannot express.
	 * masked = 1 also selects the 3-colour DXT1 sheet, where index 3 is
	 * hardware-transparent and never written (registers doc section 2.2, and
	 * measured in section 5.2: 1245 transparent texels, 0 written).
	 */
	int masked;						/* draw through a masked sheet */
	int clipyoff;					/* subtracted from umost/dmost */
} magwallreq;

/* 1 = the whole [x1,x2] range was drawn, 0 = caller must draw spans. */
int  magwall_scan(const magwallreq *r);
void magwall_report(void);

/* DUKESLOPERAW (section 33): sloped planes as raw horizontal spans. All the
   globals grouscan prepared, frozen at the hook point (dax1 column). */
typedef struct magslopereq {
	int dax1, dax2, dastat;
	const short *umost, *dmost, *uplc, *dplc;
	int picnum, pal, shade, vis;		/* vis = globvis after slope scaling */
	int gx1, gy1;						/* globalx1/globaly1 (panning etc.) */
	int gx, gy;							/* per-column steps globalx/globaly */
	int gx2, gy2;						/* globalx2/globaly2 AT dax1 */
	int gzd, gzx;						/* depth terms: gzx advances per COLUMN */
	int gz;								/* globalz: the per-column advance of gzx */
	int logx, logy;						/* picsiz tile logs */
	int anim;							/* tile is animated (see wr15) */
	void *frame;
	intptr_t frameoffset;				/* pixels */
} magslopereq;
int  magslope_scan(const magslopereq *r);
extern int magslope_on;

#endif
