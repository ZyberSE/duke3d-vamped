// Amiga interface layer
// for the Build Engine
// by Szilard Biro (col.lawrence@gmail.com)
//


#include <devices/input.h>
#include <newmouse.h>
#include <libraries/lowlevel.h>
#include <intuition/intuition.h>
#include <intuition/intuitionbase.h>
#include <graphics/videocontrol.h>
#include <workbench/startup.h>
#include <clib/alib_protos.h>
#include <proto/intuition.h>
#include <exec/execbase.h>
#include <proto/exec.h>
#include <proto/keymap.h>
#include <proto/lowlevel.h>
#include <proto/dos.h>
#include <proto/timer.h>
#include <proto/graphics.h>
#include <proto/icon.h>

#include <cybergraphx/cybergraphics.h>
#include <proto/cybergraphics.h>

#include <devices/gameport.h>
#include <psxport.h>

#include <SDI_compiler.h>
#include <SDI_interrupt.h>
#undef UNUSED

#include <stdlib.h>
#include <math.h>
#include <sys/time.h>

#include "build.h"
#include "baselayer_priv.h"
//#include "amilayer.h"
#include "baselayer.h"
#include "cache1d.h"
#include "pragmas.h"
#include "a.h"
#include "osd.h"

int startwin_open(void) { return 0; }
int startwin_close(void) { return 0; }
int startwin_puts(const char *s) { (void)s; return 0; }
int startwin_idle(void *s) { (void)s; return 0; }
int startwin_settitle(const char *s) { (void)s; return 0; }

static char apptitle[256] = "Build Engine";
static char wintitle[256] = "";

// video
static struct Window *window = NULL;
static struct Screen *screen = NULL;
static unsigned char ppal[256 * 4];
static ULONG spal[1 + (256 * 3) + 1];
static int updatePalette = 0;
struct Library *CyberGfxBase = NULL;
/*
 * There is ONE display route: SAGA's own registers, 640x360 R5G6B5, with
 * FRAME169N buffers rotated by writing BPLHPTR. The cybergraphics ladder
 * that used to sit here -- ChangeScreenBuffer page flip, cached-base copies
 * with move16 or CopyMemQuick, LockBitMap+copy, WritePixelArray, and the AGA
 * c2p path -- is deleted, not disabled (2026-08-26).
 *
 * It was selectable with DUKEBLIT and the 169 route with DUKE169, and that is
 * exactly how it went wrong: DUKE169 was an opt-in, `ENV:` happened to be
 * empty, and the game quietly ran a whole evening on the cybergraphics route
 * at 25-32 fps instead of 30-36. A route nobody chooses on purpose is a route
 * that gets chosen by accident. Keeping a fallback "just in case" would keep
 * that failure mode alive, so the fallback is gone: this port runs 640x360 on
 * SAGA, or it does not run.
 */
static ULONG fsMonitorID = INVALID_ID;
static ULONG fsModeID = INVALID_ID;
static char wndPubScreen[32] = {"Workbench"};

/*
 * SAGA display registers (docs/apollo/saga-register-details.md).
 * GFXMODE = (resolution << 8) | pixelformat; $0B = 640x360, $02 = R5G6B5.
 * BPLHPTR is the 32-bit chunky plane pointer.
 *
 * Taking these over gives us the 16:9 mode the RTG driver does not offer.
 * They are write-only -- probed, they read back $0000 -- so the old mode
 * cannot be saved; closing our Intuition screen is what makes the RTG driver
 * reprogram the mode for whatever screen comes forward.
 */
#define SAGA_GFXMODE ((volatile unsigned short *)0xDFF1F4)
#define SAGA_BPLHPTR ((volatile unsigned long  *)0xDFF1EC)

/* GFXMODE = (resolution << 8) | pixelformat. $0B = 640x360, $02 = R5G6B5. */
#define SAGA_MODE_640x360  0x0B
#define SAGA_FMT_R5G6B5    0x02

static int saga_taken;
/*
 * DUKE169 page flip: N buffers, rotated, not two toggled.
 *
 * SAGA latches BPLHPTR to vblank internally (Gunnar, 2026-08-24) -- a write
 * takes effect at the NEXT vblank, but scanout of whatever was latched
 * BEFORE that keeps running until then. With only two buffers, a render
 * that outpaces vblank (plausible at the 30-70 fps this mode measures) can
 * come back around and start drawing into the buffer hardware is still
 * mid-scanout on. Three buffers fixed the visible weapon/world tearing
 * (2026-08-25 hardware, owner watching live).
 *
 * A separate residual bug then showed up: HUD digits flickering to stale
 * content, constant, correlating with fps. A runtime buffer-count knob
 * (DUKE169BUF) ruled the buffer count out as its cause -- four buffers made
 * it no better -- and the real cause turned out to be `numpages`, see that
 * assignment below. The knob is deleted with the rest of the runtime display
 * switches (2026-08-26): three is the count this rig ships and a second count
 * nobody measures is a second display route.
 */
#define FRAME169N 3
static struct ScreenBuffer *sbuf169[FRAME169N];
static unsigned char *frame169[FRAME169N];
static ULONG frame169pitch;
static int frame169idx;
/*
 * Every rotation buffer's base agrees modulo ALIGN169. See the allocation in
 * setvideomode() for why that, and not "aligned", is the property that
 * matters: SAGA ignores some low bits of BPLHPTR, so buffers whose bases
 * differ in those bits display at different horizontal offsets and the
 * picture jumps as the rotation cycles.
 */
#define ALIGN169 4096UL
static unsigned long frame169resid;
/*
 * Spare rows at the bottom of every buffer this code allocates. The driver
 * picks the address, so the only way to land a buffer in a chosen residue
 * class is to ask for more rows than are displayed and start inside them --
 * which needs at least ALIGN169 bytes of slack, i.e. ceil(4096/1280) = 4 rows
 * at this pitch. They are never rendered into; they exist so C4 (never render
 * past the allocation) is proven by arithmetic rather than by hope.
 */
#define SLACK169ROWS 4
static struct BitMap *ownbm169[FRAME169N];
/*
 * Frames between re-reads of the screen bitmap's base. The WIP this grew out
 * of re-locked every buffer every frame, because cybergraphics MOVES an
 * SB_COPY_BITMAP after setup. There are no copy bitmaps left -- the other
 * buffers are ours and cannot move -- and the screen's own bitmap is the one
 * kind that is documented not to move, because it IS the screen's. Locking it
 * is also the expensive kind of lock (the driver synchronises on the
 * displayed bitmap), so paying it every third frame for an event measured
 * zero times in 6500 frames is the per-frame cost this whole route exists to
 * avoid. Checking it a few times a minute keeps a state that can report
 * failure at a cost that rounds to nothing.
 */
#define RELOCK169N 128
static int relock169;
/*
 * D3 diagnostic (2026-08-26): print, for every buffer base this route ever
 * hands to BPLHPTR, the base itself, its low bits modulo 8/16/32/64/128/256,
 * and the driver's BYTESPERROW next to the row length SAGA actually scans.
 *
 * It exists to separate the two candidate explanations for the front end
 * being unusable (menu alternating with black, picture jittering a few pixels
 * horizontally) BEFORE a remedy is chosen:
 *   alignment -- SAGA's chunky plane pointer ignores some low address bits,
 *     so a base that is not aligned displays shifted; three buffers with
 *     three different alignments then jitter at flip rate;
 *   pitch     -- the driver pads rows, so BYTESPERROW != x*2, and a frame
 *     rendered at the driver's pitch is scanned at SAGA's, which shears.
 * The registers are write-only (never read them, lessons 2026-08-18), so the
 * numbers on the driver's side are the only ones obtainable at all.
 *
 * It reports FAILURE by printing a base whose low bits are non-zero, or a
 * BYTESPERROW that differs from the scanned row length. A run in which every
 * line shows zero moduli and a matching pitch REFUTES both hypotheses and
 * sends the investigation elsewhere -- that is the state that makes this
 * instrument disagree with the hypothesis it was built to test.
 *
 * Cheap enough to keep in the shipped build: one line per buffer at
 * setvideomode plus one per base change, capped so a driver that moves a
 * buffer every frame cannot flood the log (the cap itself is a finding).
 */
#define BUF169LOGMAX 64
static int buf169logged;

static void log169base(const char *what, int idx, const unsigned char *base,
	unsigned long bytesperrow, unsigned long scanrow)
{
	unsigned long a = (unsigned long)base;

	if (buf169logged >= BUF169LOGMAX) return;
	if (++buf169logged == BUF169LOGMAX) {
		buildprintf("169buf: log cap %d reached -- further base changes are "
			"not printed (a base that keeps moving is itself the finding)\n",
			BUF169LOGMAX);
		return;
	}
	buildprintf("169buf %s %d: base $%08lx mod8 %lu mod16 %lu mod32 %lu "
		"mod64 %lu mod128 %lu mod256 %lu bytesperrow %lu scanrow %lu\n",
		what, idx, a, a & 7UL, a & 15UL, a & 31UL, a & 63UL, a & 127UL,
		a & 255UL, bytesperrow, scanrow);
}
static int dukefps;			/* DUKEFPS=1: running fps line, see showframe */
/*
 * DUKESTATS=1 brings back the per-lap counter dumps (mag16 sheets, span IR,
 * barrier, drain, rotspr, slope16, the dukeprof phase table, the video mode
 * list). Default OFF: the owner's log has to be readable, and the number
 * everyone actually wants is fps. Nothing is deleted -- one flag away.
 */
int dukestats;
/* Frames and time since the last session report, for the average-fps line
   printed at every level change and at shutdown (duke_fps_session). */
static unsigned int fps_sframes, fps_st0;
/*
 * On-screen fps (src/game.c draws it): tenths of a frame per second, both the
 * momentary figure -- averaged over the last full second, because a per-frame
 * one from a 20-40 ms frame swings through a 10 fps range and cannot be read
 * on a moving display -- and the running session average, which is the same
 * accounting the "FPS session" log line prints.
 */
int dukeosd = 1;			/* DUKEOSD=0 hides it */
/*
 * Startup-animation pacing, ms per frame (DUKEANIMMS overrides).
 *
 * MEASURED, same package and binary, only this value differing:
 *   frozen animation   79463 ms load
 *   80 ms (12.5 fps)  124644 ms load
 * The animation is drawn from mag16's chunk hook and a 256 KB read takes
 * ~70 ms, so at 80 ms nearly every chunk drew a full-screen frame -- 45 s,
 * 36 % of the load, spent on ~1165 frames serialised with the disk read.
 * At 250 ms the same load pays ~12 s for a picture that still moves.
 */
/*
 * 80 ms, not the 250 ms this briefly carried: at 250 the animation ran at
 * 2-4 fps and the owner wanted it smooth. The load pays ~35 s for that, and
 * the real fix is to make the FRAME cheap (the 90-degree rotated, scaled
 * full-screen blit plus two palette installs per frame), not to draw fewer.
 */
int dukeanimms = 80;
/* Raised by src/game.c while a menu holds the screen: those frames are not
   gameplay and must not enter the fps accounting. */
int duke_fps_hold = 0;
/*
 * ---- warm-up detection -------------------------------------------------
 *
 * The first seconds after a level starts are not a frame rate. mag16 builds
 * sheets on demand as the player sees each new texture, at roughly 26 ms
 * apiece, so a frame that happens to need four of them takes five times what
 * the same view costs once it is warm. Averaging that in describes neither
 * the loading nor the playing.
 *
 * A fixed delay would only be a guess in a different costume, so this watches
 * the frames themselves: warm-up is over once the renderer has produced
 * WARM_CALM consecutive frames that are all within 2x the fastest frame seen
 * since the level started. A frame that stops to build sheets is far past 2x
 * a clean one, and it resets the run; the fastest-seen figure can only fall,
 * so a build burst late in the sequence re-arms the test by itself.
 *
 * WARM_MINFRAMES keeps a level whose first frames are uniformly slow from
 * declaring itself warm before a fast frame has had the chance to appear and
 * pull the reference down. WARM_CAP_MS is the backstop: whatever happens, the
 * display cannot sit at "WARMING UP" forever.
 *
 * Menu frames neither arm nor break the run -- they are not the workload.
 */
#define WARM_CALM       12u
#define WARM_MINFRAMES  24u
#define WARM_CAP_MS     5000u
int duke_fps_warming = 1;		/* read by src/game.c: the HUD and demobench */
static unsigned int warm_best, warm_calm, warm_frames, warm_t0, warm_prev;
static int warm_haveprev;

/* A level is starting: nothing measured so far describes it. */
void duke_fps_warmreset(void)
{
	duke_fps_warming = 1;
	warm_best = 0;
	warm_calm = 0;
	warm_frames = 0;
	warm_t0 = getticks();
	warm_haveprev = 0;
}

static void warm_frame(unsigned int now)
{
	unsigned int delta;

	if (!duke_fps_warming) return;
	if (!warm_haveprev) { warm_haveprev = 1; warm_prev = now; return; }

	delta = now - warm_prev;
	warm_prev = now;
	if (!delta) delta = 1;
	warm_frames++;

	if (!warm_best || delta < warm_best) warm_best = delta;

	if (delta <= warm_best * 2) warm_calm++;
	else warm_calm = 0;

	if ((warm_calm >= WARM_CALM && warm_frames >= WARM_MINFRAMES)
	 || (now - warm_t0) >= WARM_CAP_MS)
		duke_fps_warming = 0;
}
static unsigned int fps_w0, fps_wn, fps_cur10;

void duke_fps_now(unsigned int *cur, unsigned int *avg)
{
	unsigned int ms = getticks() - fps_st0;

	if (cur) *cur = fps_cur10;
	if (avg) *avg = (fps_sframes > 1 && ms > 0)
		? (fps_sframes * 10000u) / ms : 0;
}
static UWORD *blankpointer = NULL;

// Screen bitmap base and pitch, captured once at setvideomode for routes 6/7.

// 16-byte-aligned view of `frame`, or NULL if it could not be aligned.
static unsigned char *frame16 = NULL;
extern int duke16, duke16live, a16_palette_version;	/* a16.c */
#include "mag16.h"
#include "magpoly.h"
static int d16pitch;			/* real bytes per row when duke16 */


static unsigned char *frame;
static unsigned char *framealloc;   // real AllocVec pointer behind `frame`
extern int gammabrightness;
extern float curgamma;

// input
static struct MsgPort *inputPort;
static struct IOStdReq *inputReq;
static UWORD *pointermem;
static struct MsgPort *gameport_mp = NULL;
static struct IOStdReq *gameport_io = NULL;
static BOOL gameport_is_open = FALSE;
static struct InputEvent gameport_ie;
static BOOL analog_centered = FALSE;
static int analog_clx;
static int analog_cly;
static int analog_crx;
static int analog_cry;
struct GamePortTrigger gameport_gpt = {
	GPTF_UPKEYS | GPTF_DOWNKEYS,	/* gpt_Keys */
	0,				/* gpt_Timeout */
	1,				/* gpt_XDelta */
	1				/* gpt_YDelta */
};
static char mouseacquired=0,moustat=0;

static ULONG oldFPCR = -1;
#define TIMERINT
#ifdef TIMERINT
static struct EClockVal timeval;
static int timecount = -1;
#endif

static void shutdownvideo(void);
static void constrainmouse(int a);

int wm_msgbox(const char *value, const char *fmt, ...)
{
	char buf[512];
	va_list va;

	if (!value) {
		value = apptitle;
	}

	va_start(va,fmt);
	vsprintf(buf,fmt,va);
	va_end(va);

	if (IntuitionBase) {
		struct EasyStruct es;
		es.es_StructSize = sizeof(es);
		es.es_Flags = 0;
		es.es_Title = (STRPTR)value;
		es.es_TextFormat = (STRPTR)buf;
		es.es_GadgetFormat = (STRPTR)"OK";
		int wasacquired = mouseacquired;
		constrainmouse(0);
		EasyRequestArgs(/*window*/NULL, &es, NULL, NULL);
		constrainmouse(wasacquired);
	} else {
		puts(buf);
	}

	return 0;
}

int wm_ynbox(const char *value, const char *fmt, ...)
{
	char buf[512];
	int rv;
	va_list va;

	if (!value) {
		value = apptitle;
	}

	va_start(va,fmt);
	vsprintf(buf,fmt,va);
	va_end(va);

	if (IntuitionBase) {
		struct EasyStruct es;
		es.es_StructSize = sizeof(es);
		es.es_Flags = 0;
		es.es_Title = (STRPTR)value;
		es.es_TextFormat = (STRPTR)buf;
		es.es_GadgetFormat = (STRPTR)"Yes|No";
		int wasacquired = mouseacquired;
		constrainmouse(0);
		rv = EasyRequestArgs(/*window*/NULL, &es, NULL, NULL);
		constrainmouse(wasacquired);
	} else {
		puts(buf);
		puts("   (assuming 'No')");
		rv = 0;
	}

	return rv;
}

int wm_filechooser(const char *initialdir, const char *initialfile, const char *type, int foropen, char **choice)
{
	return -1;
}

void wm_setapptitle(const char *value)
{
	if (value) {
		Bstrncpy(apptitle, value, sizeof(apptitle)-1);
		apptitle[ sizeof(apptitle)-1 ] = 0;
	}
	//SetWindowTitles(window, (STRPTR)apptitle, (STRPTR)-1);
}

void wm_setwindowtitle(const char *value)
{
	if (value) {
		Bstrncpy(wintitle, value, sizeof(wintitle)-1);
		wintitle[ sizeof(wintitle)-1 ] = 0;
	}
	// TODO wm_setapptitle?
}


//
//
// ---------------------------------------
//
// System
//
// ---------------------------------------
//
//

/*
 * Workbench PNG icons carry no stack size, and the game needs far more than
 * the WB default. Swap to a private 256 KB stack when launched with less;
 * args are parked in statics because locals live on the old stack.
 */
static int real_main(void);
static int sw_argc;
static char **sw_argv;

int main(int argc, char *argv[])
{
	struct Task *tc = FindTask(NULL);
	ULONG have = (ULONG)tc->tc_SPUpper - (ULONG)tc->tc_SPLower;

	sw_argc = argc;
	sw_argv = argv;

	if (have < 307200) {
		static struct StackSwapStruct sss;
		UBYTE *stk = (UBYTE *)AllocMem(307200, MEMF_ANY);
		if (stk) {
			int r;
			sss.stk_Lower = stk;
			sss.stk_Upper = (ULONG)stk + 307200;
			sss.stk_Pointer = (APTR)(sss.stk_Upper - 16);
			StackSwap(&sss);
			r = real_main();
			StackSwap(&sss);
			FreeMem(stk, 307200);
			return r;
		}
	}
	return real_main();
}

static int real_main(void)
{
	int argc = sw_argc;
	char **argv = sw_argv;
	int r = 0;
	char *exename;
	struct DiskObject *appicon;
	//BPTR progdir;

	_buildargc = argc;
	_buildargv = (const char **)argv;

	if (argc == 0) {
		struct WBStartup *startup = (struct WBStartup *)argv;
		exename = (char *)startup->sm_ArgList->wa_Name;
		//progdir = startup->sm_ArgList->wa_Lock;
	} else {
		exename = argv[0];
		//progdir = GetProgramDir();
	}

	if ((appicon = GetDiskObject((STRPTR)exename))) {
		char *value;

		if ((value = (char *)FindToolType((CONST_STRPTR *)appicon->do_ToolTypes, (CONST_STRPTR)"FORCEMODE"))) {
			if (!strcmp(value, "NTSC"))
				fsMonitorID = NTSC_MONITOR_ID;
			else if (!strcmp(value, "PAL"))
				fsMonitorID = PAL_MONITOR_ID;
			else if (!strcmp(value, "MULTISCAN"))
				fsMonitorID = VGA_MONITOR_ID;
			else if (!strcmp(value, "EURO72"))
				fsMonitorID = EURO72_MONITOR_ID;
			else if (!strcmp(value, "EURO36"))
				fsMonitorID = EURO36_MONITOR_ID;
			else if (!strcmp(value, "SUPER72"))
				fsMonitorID = SUPER72_MONITOR_ID;
			else if (!strcmp(value, "DBLNTSC"))
				fsMonitorID = DBLNTSC_MONITOR_ID;
			else if (!strcmp(value, "DBLPAL"))
				fsMonitorID = DBLPAL_MONITOR_ID;
		}

		if ((value = (char *)FindToolType((CONST_STRPTR *)appicon->do_ToolTypes, (CONST_STRPTR)"FORCEID"))) {
			int id;
			if (sscanf(value, "%x", &id) == 1) {
				fsModeID = id;
				fsMonitorID = INVALID_ID;
			}
		}

		if ((value = (char *)FindToolType((CONST_STRPTR *)appicon->do_ToolTypes, (CONST_STRPTR)"PUBSCREEN"))) {
			strncpy(wndPubScreen, value, sizeof(wndPubScreen));
		}

		FreeDiskObject(appicon);
	}

	startwin_open();
	baselayer_init();

	r = app_main(_buildargc, (char const * const*)_buildargv);

	startwin_close();

	return r;
}


//
// initsystem() -- init Amiga systems
//
int initsystem(void)
{
	atexit(uninitsystem);

	CyberGfxBase = OpenLibrary((STRPTR)"cybergraphics.library", 41);

	oldFPCR = getfpcr();
	setfpcr(0x00000020); // round toward minus infinity (RM)
#ifdef TIMERINT
	ElapsedTime(&timeval);
	timecount = 0;
#endif
	SetSignal(0, SIGBREAKF_CTRL_C);

	return 0;
}


//
// uninitsystem() -- uninit Amiga systems
//
void uninitsystem(void)
{
	uninitinput();
	uninitmouse();
	uninittimer();

	shutdownvideo();

	if (CyberGfxBase) {
		CloseLibrary(CyberGfxBase);
		CyberGfxBase = NULL;
	}
	if (oldFPCR != (ULONG)-1)
	{
		setfpcr(oldFPCR);
		oldFPCR = (ULONG)-1;
	}

}


//
// initputs() -- prints a string to the intitialization window
//
void initputs(const char *str)
{
	startwin_puts(str);
}


//
// debugprintf() -- prints a debug string to stderr
//
void debugprintf(const char *f, ...)
{
#ifdef DEBUGGINGAIDS
	va_list va;

	va_start(va,f);
	Bvfprintf(stderr, f, va);
	va_end(va);
#endif
}


//
//
// ---------------------------------------
//
// All things Input
//
// ---------------------------------------
//
//

static /*const*/ char keyascii[] =
{
	'`', '1', '2', '3', '4', '5', '6', '7', '8', '9', '0',							/*  10 */
	'-', '=', '\\', 0, 0, 'q', 'w', 'e', 'r', 't',							/*  20 */
	'y', 'u', 'i', 'o', 'p', '[', ']', 0, 0, '2',						/*  30 */
	0, 'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l',							/*  40 */
	';', '\'', '#', 0, '4', '5', '6', '<', 'z', 'x',				/*  50 */
	'c', 'v', 'b', 'n', 'm', ',', '.', '/', 0, '.',							/*  60 */
	0, '8', 0, 0x20, '\b', '\t', '\r', '\r', 0, 0,	/*  70 */
	0, 0, 0, '-', 0, 0, 0, 0, 0, 0,	/*  80 */
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0,						/*  90 */
	0, '/', '*', '+', 0, 0, 0, 0, 0, 0,					/* 100 */
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0,									/* 110 */
};

static /*const*/ char keyascii_shift[] =
{
	'~', '!', '\"', 0xA3/*Pound*/, '$', '%', '^', '&', '*', '(', ')',							/*  10 */
	'_', '+', '|', 0, 0, 'Q', 'W', 'E', 'R', 'T',							/*  20 */
	'Y', 'U', 'I', 'O', 'P', '{', '}', 0, 0, '2',						/*  30 */
	0, 'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L',							/*  40 */
	':', '\'', '@', 0, '4', '5', '6', '>', 'Z', 'X',				/*  50 */
	'C', 'V', 'B', 'N', 'M', '<', '>', '?', 0, '.',							/*  60 */
	0, '8', 0, 0x20, '\b', '\t', '\r', '\r', 0, 0,	/*  70 */
	0, 0, 0, '-', 0, 0, 0, 0, 0, 0,	/*  80 */
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0,						/*  90 */
	0, '/', '*', '+', 0, 0, 0, 0, 0, 0,					/* 100 */
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0,									/* 110 */
};

static const char *keynames[] =
{
	"`", "1", "2", "3", "4", "5", "6", "7", "8", "9", "0",							/*  10 */
	"-", "=", "\\", 0, "Insert", "q", "w", "e", "r", "t",							/*  20 */
	"y", "u", "i", "o", "p", "[", "]", 0, "End", "Keypad 2",						/*  30 */
	"Page Down", "a", "s", "d", "f", "g", "h", "j", "k", "l",							/*  40 */
	";", "\'", "#", 0, "Keypad 4", "Keypad 5", "Keypad 6", "<", "z", "x",				/*  50 */
	"c", "v", "b", "n", "m", ",", ".", "/", 0, "Delete",							/*  60 */
	"Home", "Keypad 8", "Page Up", "Space", "Backspace", "Tab", "Keypad Enter", "Enter", "Escape", "Delete",	/*  70 */
	0, 0, 0, "Keypad -", 0, "Up", "Down", "Right", "Left", "F1",	/*  80 */
	"F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "F10", "Num Lock",						/*  90 */
	"Scroll Lock", "Keypad /", "Keypad *", "Keypad +", "Help", "Left Shift", "Right Shift", "Caps Lock", "Ctrl", "Left Alt",					/* 100 */
	"Right Alt", 0, 0, 0, 0, 0, 0, 0, 0, 0,									/* 110 */
};

static const unsigned char keyconv[] =
{
	0x29, 0x2, 0x3, 0x4, 0x5, 0x6, 0x7, 0x8, 0x9, 0xa, 0xb,							/*  10 */
	0xc, 0xd, 0x2b, 0/*U*/, 0xd2, 0x10, 0x11, 0x12, 0x13, 0x14,							/*  20 */
	0x15, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x1b, 0/*U*/, 0xcf , 0x50,						/*  30 */
	0xd1, 0x1e, 0x1f, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26,							/*  40 */
	0x27, 0x28, 0/*#*/, 0/*U*/, 0x4b, 0x4c, 0x4d, 0/*<*/, 0x2c, 0x2d,				/*  50 */
	0x2e, 0x2f, 0x30, 0x31, 0x32, 0x33, 0x34, 0x35, 0/*U*/, 0xd3,							/*  60 */
	0xc7, 0x48, 0xc9, 0x39, 0xe, 0xf, 0x9c, 0x1c, 0x1, 0xd3,	/*  70 */
	0/*U*/, 0/*U*/, 0/*U*/, 0x4a, 0/*U*/, 0xc8, 0xd0, 0xcd, 0xcb, 0x3b,	/*  80 */
	0x3c, 0x3d, 0x3e, 0x3f, 0x40, 0x41, 0x42, 0x43, 0x44, 0x45/*(*/,						/*  90 */
	0x46/*)*/, 0xb5, 0x37, 0x4e, 0xc5, 0x2a, 0x36, 0x3a, 0x1d, 0x38,					/* 100 */
	0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0,									/* 110 */
};
#define MAX_KEYCONV (sizeof keyconv / sizeof keyconv[0])

#define SetKey(key,state) { \
	keystatus[key] = state; \
		if (state) { \
	keyfifo[keyfifoend] = key; \
	keyfifo[(keyfifoend+1)&(KEYFIFOSIZ-1)] = state; \
	keyfifoend = ((keyfifoend+2)&(KEYFIFOSIZ-1)); \
		} \
}


HANDLERPROTO(InputHandlerFunc, struct InputEvent *, struct InputEvent *input_event, APTR data)
{
	struct InputEvent *ie;
	int code, press;

	// used for lag-free mouse input
	if (!mouseacquired)
		return input_event;

	if (!window || !(window->Flags & WFLG_WINDOWACTIVE) || (window->WScreen && window->WScreen != IntuitionBase->FirstScreen))
		return input_event;

	for (ie = input_event; ie; ie = ie->ie_NextEvent)
	{
		press = (ie->ie_Code & IECODE_UP_PREFIX) == 0;
		code = ie->ie_Code & ~IECODE_UP_PREFIX;

		if (ie->ie_Class == IECLASS_RAWMOUSE)
		{
			// mouse buttons
			if (code != IECODE_NOBUTTON)
			{
				int j = code - IECODE_LBUTTON;

				if (j >= 0)
				{
					if (press)
						mouseb |= (1<<j);
					else
						mouseb &= ~(1<<j);
				}

				ie->ie_Code = IECODE_NOBUTTON;
			}

			// mouse movement
			mousex += ie->ie_position.ie_xy.ie_x;
			mousey += ie->ie_position.ie_xy.ie_y;
			ie->ie_position.ie_xy.ie_x = 0;
			ie->ie_position.ie_xy.ie_y = 0;

		}
		//else if (ie->ie_Class == IECLASS_NEWMOUSE)
		else if (ie->ie_Class == IECLASS_RAWKEY && code >= NM_WHEEL_UP && code <= NM_BUTTON_FOURTH)
		{
			// mouse button 4, mouse wheel
			// up, down, left, right, fourth
			const int newmousebtn[] = {5, 4, -1, -1, 3};
			int j = newmousebtn[code - NM_WHEEL_UP];

			if (j >= 0)
			{
				if (press)
					mouseb |= (1<<j);
				else
					mouseb &= ~(1<<j);
			}

			ie->ie_Code = IECODE_NOBUTTON;
		}
	}

	return input_event;
}
MakeInterruptPri(inputHandler, InputHandlerFunc, "Build input handler", NULL, 100);

static void RemoveInputHandler(void)
{
	if (inputReq) {
		inputReq->io_Data = &inputHandler;
		inputReq->io_Command = IND_REMHANDLER;
		DoIO((struct IORequest *)inputReq);
		CloseDevice((struct IORequest *)inputReq);
		DeleteIORequest((struct IORequest *)inputReq);
		inputReq = NULL;
	}

	if (inputPort) {
		DeleteMsgPort(inputPort);
		inputPort = NULL;
	}
}

static int AddInputHandler(void)
{
	if ((inputPort = CreateMsgPort())) {
		if ((inputReq = (struct IOStdReq *)CreateIORequest(inputPort, sizeof(*inputReq)))) {
			if (!OpenDevice((STRPTR)"input.device", 0, (struct IORequest *)inputReq, 0)) {
				inputReq->io_Data = &inputHandler;
				inputReq->io_Command = IND_ADDHANDLER;
				if (!DoIO((struct IORequest *)inputReq))
				{
					return 0;
				}
			}
		}
	}

	RemoveInputHandler();

	return 1;
}


//
// initinput() -- init input system
//
int initinput(void)
{
	pointermem = (UWORD *)AllocVec(2 * 6, MEMF_CHIP | MEMF_CLEAR);
	inputdevices = 1|2; // keyboard (1) and mouse (2)
	mouseacquired = 0;
	/*
	 * DUKEJOY=1 to claim a joystick. It used to be claimed whenever
	 * lowlevel.library opened -- i.e. always -- so the log said "Joystick
	 * Present" on a machine with an empty port, which is what the owner
	 * caught. Probing does not fix it either: an unconnected Amiga
	 * joystick port floats and ReadJoyPort() answered with a type rather
	 * than JP_TYPE_NOTAVAIL when this was tried on the hardware. Since the
	 * port cannot be trusted, ASK instead of guessing -- and default to the
	 * truth on this machine, which is that there is no joystick.
	 * CONTROL_StartJoy() (mact/control.c) returns (inputdevices & 4), so
	 * this one bit is the whole claim.
	 */
	if (LowLevelBase) {
		char jv[8];

		if (GetVar((STRPTR)"DUKEJOY", jv, sizeof(jv), 0) > 0 && jv[0] != '0') {
			inputdevices |= 4; // joystick
			joynumbuttons = 15;
			joynumaxes = 0;
			buildputs("DUKEJOY=1: joystick input enabled\n");
		}
	}
	buildputs("Initialising game controllers\n");
	if ((gameport_mp = CreateMsgPort())) {
		if ((gameport_io = (struct IOStdReq *)CreateIORequest(gameport_mp, sizeof(struct IOStdReq)))) {
			int ix;
			BYTE gameport_ct;
			for (ix=0; ix<4; ix++) {
				if (!OpenDevice((STRPTR)"psxport.device", ix, (struct IORequest *)gameport_io, 0)) {
					buildprintf("psxport.device unit %d opened.\n", ix);
					Forbid();
					gameport_io->io_Command = GPD_ASKCTYPE;
					gameport_io->io_Length = 1;
					gameport_io->io_Data = &gameport_ct;
					DoIO((struct IORequest *)gameport_io);
					if (gameport_ct == GPCT_NOCONTROLLER) {
						gameport_ct = GPCT_ALLOCATED;
						gameport_io->io_Command = GPD_SETCTYPE;
						gameport_io->io_Length = 1;
						gameport_io->io_Data = &gameport_ct;
						DoIO((struct IORequest *)gameport_io);

						Permit();

						gameport_io->io_Command = GPD_SETTRIGGER;
						gameport_io->io_Length = sizeof(struct GamePortTrigger);
						gameport_io->io_Data = &gameport_gpt;
						DoIO((struct IORequest *)gameport_io);

						gameport_io->io_Command = GPD_READEVENT;
						gameport_io->io_Length = sizeof(struct InputEvent);
						gameport_io->io_Data = &gameport_ie;
						SendIO((struct IORequest *)gameport_io);
						gameport_is_open = TRUE;

						inputdevices |= 4;
						joynumbuttons = 15;
						joynumaxes = 6;

						break;
					} else {
						Permit();
						if (dukestats) buildprintf("psxport.device unit %d in use.\n", ix);
						CloseDevice((struct IORequest *)gameport_io);
					}
				} else {
					if (dukestats) buildprintf("psxport.device unit %d won't open.\n", ix);
				}
			}
		}
	}
	if (LowLevelBase && !gameport_is_open && (inputdevices & 4)) {
		buildputs("Using lowlevel.library for joystick input\n");
	}
	for (int i = 0; i < (int)MAX_KEYCONV; i++)
	{
		struct InputEvent ie;
		UBYTE bufascii;

		// skip the navigation and editing keys
		if (i >= 0x41 && i <= 0x49)
			continue;

		// keypad numbers
		if ((i == 0x0F) || (i >= 0x1D && i <= 0x1F) || (i >= 0x2D && i <= 0x2F) || (i >= 0x3D && i <= 0x3F))
			continue;

		ie.ie_Class = IECLASS_RAWKEY;
		ie.ie_SubClass = 0;
		ie.ie_Code = i;
		ie.ie_Qualifier = 0;
		ie.ie_EventAddress = NULL;

		if (MapRawKey(&ie, (STRPTR)&bufascii, sizeof(bufascii), NULL) > 0)
		{
			keyascii[i] = bufascii;
			//printf("%s rawkey %x name %c\n", __FUNCTION__, i, bufascii);
		}
		else
		{
			keyascii[i] = 0;
		}

		ie.ie_Qualifier = IEQUALIFIER_LSHIFT;
		if (MapRawKey(&ie, (STRPTR)&bufascii, sizeof(bufascii), NULL) > 0)
		{
			keyascii_shift[i] = bufascii;
			//printf("%s rawkey %x shifted name %c\n", __FUNCTION__, i, bufascii);
		}
		else
		{
			keyascii_shift[i] = 0;
		}
	}

	return 0;
}

//
// uninitinput() -- uninit input system
//
void uninitinput(void)
{
	uninitmouse();

	if (gameport_is_open) {
		AbortIO((struct IORequest *)gameport_io);
		WaitIO((struct IORequest *)gameport_io);
		BYTE gameport_ct = GPCT_NOCONTROLLER;
		gameport_io->io_Command = GPD_SETCTYPE;
		gameport_io->io_Length = 1;
		gameport_io->io_Data = &gameport_ct;
		DoIO((struct IORequest *)gameport_io);
		CloseDevice((struct IORequest *)gameport_io);
		gameport_is_open = FALSE;
	}
	if (gameport_io != NULL) {
		DeleteIORequest((struct IORequest *)gameport_io);
		gameport_io = NULL;
	}
	if (gameport_mp != NULL) {
		DeleteMsgPort(gameport_mp);
		gameport_mp = NULL;
	}
	if (pointermem) {
		FreeVec(pointermem);
		pointermem = NULL;
	}
}

const char *getkeyname(int num)
{
	int i, scan;
	// linear search is not the fastest, but this is only used for the key binding menu
	for (i=0; i < (int)MAX_KEYCONV; i++) {
		scan = keyconv[i];
		if (scan != 0 && scan == num) {
			return keynames[i];
		}
	}
	return NULL;
}

static const char *llbuttonnames[15] = {
	"Dbl Red",
	"Dbl Blue",
	"Dbl Green",
	"Dbl Yellow",
	"N/A\0N/A",
	"N/A\0N/A",
	"Dbl Play",
	"N/A\0N/A",
	"N/A\0N/A",
	"Dbl Reverse",
	"Dbl Forward",
	"Dbl DPad Up",
	"Dbl DPad Down",
	"Dbl DPad Left",
	"Dbl DPad Right"
};

static const char *psxbuttonnames[15] = {
	"Dbl Cross",
	"Dbl Circle",
	"Dbl Square",
	"Dbl Triangle",
	"Dbl Select",
	"N/A\0N/A",
	"Dbl Start",
	"Dbl L3",
	"Dbl R3",
	"Dbl L1",
	"Dbl R1",
	"Dbl DPad Up",
	"Dbl DPad Down",
	"Dbl DPad Left",
	"Dbl DPad Right"
};

static const char *psxaxisnames[6] = {
	"Left Stick X",
	"Left Stick Y",
	"Right Stick X",
	"Right Stick Y",
	"L2",
	"R2",
};

const char *getjoyname(int what, int num)
{
	int button, notclicked;
	switch (what) {
		case 0: // axis
			return psxaxisnames[num];
		case 1: // button
			notclicked = !(num & 128);
			button = num & 127;
			if (button > 15) return NULL;
			return (gameport_is_open ? psxbuttonnames[button] : llbuttonnames[button]) + notclicked * 4;
		default:
			return NULL;
	}
}


//
// initmouse() -- init mouse input
//
int initmouse(void)
{
	moustat=1;
	grabmouse(1);
	return 0;
}

//
// uninitmouse() -- uninit mouse input
//
void uninitmouse(void)
{
	grabmouse(0);
	moustat=0;
}

static void constrainmouse(int a)
{
	if (!window) return;
	if (a) {
		if (pointermem && window->Pointer != pointermem) {
			SetPointer(window, pointermem, 1, 1, 0, 0);
		}
	} else {
		if (window->Pointer == pointermem) {
			ClearPointer(window);
		}
	}
}

//
// grabmouse() -- show/hide mouse cursor
//
void grabmouse(int a)
{
	if (appactive && moustat) {
		if (a != mouseacquired) {
			constrainmouse(a); // this can be called from the input handler
		}
	}
	mouseacquired = a;

	mousex = mousey = 0;
}


//
// readmousexy() -- return mouse motion information
//
void readmousexy(int *x, int *y)
{
	if (!mouseacquired || !appactive || !moustat) { *x = *y = 0; return; }
	*x = mousex;
	*y = mousey;
	mousex = mousey = 0;
}

//
// readmousebstatus() -- return mouse button information
//
void readmousebstatus(int *b)
{
	if (!mouseacquired || !appactive || !moustat) *b = 0;
	else *b = mouseb;
	// clear mousewheel events - the game has them now (in *b)
	// the other mousebuttons are cleared when there's a "button released"
	// event, but for the mousewheel that doesn't work, as it's released immediately
	mouseb &= ~(1<<4 | 1<<5);
}

//
// releaseallbuttons()
//
void releaseallbuttons(void)
{
	joyb = 0;
}


//
//
// ---------------------------------------
//
// All things Timer
// Ken did this
//
// ---------------------------------------
//
//

static unsigned int timerfreq=0;
#ifndef TIMERINT
static unsigned int timerlastsample=0;
#endif
static unsigned int timerticspersec=0;
static void (*usertimercallback)(void) = NULL;
#ifdef TIMERINT
static APTR g_timerIntHandle = NULL;
#else
static struct timerequest *timerio;
static struct MsgPort *timerport;
struct Device *TimerBase;
#endif

#ifdef TIMERINT
static SAVEDS ASM void BEL_ST_TimerInterrupt(REG(a1, APTR intData))
{
	totalclock++;
	if (usertimercallback)
		usertimercallback();
}
#endif

//
// inittimer() -- initialise timer
//
int inittimer(int tickspersecond, void(*callback)(void))
{
	if (timerfreq) return 0;    // already installed

	buildputs("Initialising timer\n");

#ifdef TIMERINT
	if ((g_timerIntHandle = AddTimerInt((APTR)BEL_ST_TimerInterrupt, NULL)))
	{
		ULONG timerDelay = (1000 * 1000) / tickspersecond;
		timerfreq = timerticspersec = tickspersecond;
		StartTimerInt(g_timerIntHandle, timerDelay, TRUE);
	}
#else
	if ((timerport = CreateMsgPort()))
	{
		if ((timerio = (struct timerequest *)CreateIORequest(timerport, sizeof(struct timerequest))))
		{
			if (!OpenDevice((STRPTR)TIMERNAME, UNIT_MICROHZ, (struct IORequest *)timerio, 0))
			{
				TimerBase = timerio->tr_node.io_Device;
				timerfreq = 1000000; // usec
				timerticspersec = tickspersecond;
				timerlastsample = (getusecticks() * timerticspersec / timerfreq);
			}
			else
			{
				DeleteIORequest((struct IORequest *)timerio);
				DeleteMsgPort(timerport);
			}
		}
		else
		{
			DeleteMsgPort(timerport);
		}
	}
#endif

	usertimercallback = callback;

	return 0;
}

//
// uninittimer() -- shut down timer
//
void uninittimer(void)
{
	if (!timerfreq) return;

#ifdef TIMERINT
	if (g_timerIntHandle)
	{
		StopTimerInt(g_timerIntHandle);
		RemTimerInt(g_timerIntHandle);
		g_timerIntHandle = NULL;
	}
#else
	if (!CheckIO((struct IORequest *)timerio))
	{
		AbortIO((struct IORequest *)timerio);
		WaitIO((struct IORequest *)timerio);
	}
	CloseDevice((struct IORequest *)timerio);
	DeleteIORequest((struct IORequest *)timerio);
	DeleteMsgPort(timerport);
	TimerBase = NULL;
#endif

	timerfreq=0;
}

//
// sampletimer() -- update totalclock
//
void sampletimer(void)
{
#ifndef TIMERINT
	int n;

	if (!timerfreq) return;

	n = (int)((double)getusecticks() * (double)timerticspersec / (double)timerfreq) - timerlastsample;
	if (n>0) {
		totalclock += n;
		timerlastsample += n;
	}

	if (usertimercallback) for (; n>0; n--) usertimercallback();
#endif
}

//
// getticks() -- returns a millisecond ticks count
//
unsigned int getticks(void)
{
	// this it can be called before inittimer
#ifdef TIMERINT
	timecount += ElapsedTime(&timeval);
	return (int)((double)timecount*1000.0/65536.0); // fixed to msec
#else
#if __GNUC__ <= 3
	struct DateStamp date;
	DateStamp(&date);
	ULONG sec = (date.ds_Days * 60 * 60 * 24) + (date.ds_Minute * 60);
	ULONG msec = date.ds_Tick * (1000 / 50);
#else
	struct timeval tv;
	gettimeofday(&tv, NULL);
	ULONG sec = tv.tv_secs;
	ULONG msec = tv.tv_micro / 1000;
#endif
	return sec * 1000 + msec;
#endif
}

//
// getusecticks() -- returns a microsecond ticks count
//
unsigned int getusecticks(void)
{
#ifdef TIMERINT
	timecount += ElapsedTime(&timeval);
	return (int)((double)timecount*1000000.0/65536.0); // fixed to usec
#else
	struct timeval tv;
	GetSysTime(&tv);
	return (unsigned int)(tv.tv_secs * 1000000 + tv.tv_micro);
#endif
}


//
// gettimerfreq() -- returns the number of ticks per second the timer is configured to generate
//
int gettimerfreq(void)
{
	return timerticspersec;
}




//
//
// ---------------------------------------
//
// All things Video
//
// ---------------------------------------
//
//


//
// getvalidmodes() -- figure out what video modes are available
//
static char modeschecked=0;
/*
 * Average fps for the play session that just ended -- at every level change
 * and at exit, not only after a completed demo lap. The lap line ("Demo 1: N
 * frames ... average X fps") exists only for demo passes, which is why
 * playing the game produced no fps number at all before this.
 */
void duke_fps_session(const char *what)
{
	unsigned int ms = getticks() - fps_st0;

	if (fps_sframes > 1 && ms > 0) {
		/*
		 * Same formula duke_fps_now() uses for the HUD's "AVG" line, rounded
		 * the same way (game.c: `(avg + 5u) / 10u`) -- this is the exact
		 * whole-number the screen was last showing, not a recomputation
		 * that could drift from it. Printed so the log states outright
		 * "this is what was on screen" instead of leaving the reader to
		 * eyeball whether 32.28 here matches a remembered "32 AVG" there.
		 */
		unsigned int avg10 = (fps_sframes * 10000u) / ms;

		buildprintf("FPS %s: %u.%02u average (%u frames in %u.%u s) "
			"[HUD showed %u AVG]\n",
			what ? what : "session",
			(fps_sframes * 1000u) / ms,
			((fps_sframes * 100000u) / ms) % 100u,
			fps_sframes, ms / 1000u, (ms % 1000u) / 100u,
			(avg10 + 5u) / 10u);
	}
	fps_sframes = 0;
	fps_st0 = getticks();
}

/*
 * ONE mode. The port renders 640x360 R5G6B5 through SAGA's own registers and
 * has no second display route to fall back on, so advertising the display
 * database's other hundred modes would only offer the player a resolution the
 * engine cannot present -- and the video-mode menu is exactly the kind of
 * switch that put the game on the slow route for a whole evening (2026-08-26).
 * checkvideomode() snaps any request to the nearest advertised mode, so a
 * stale duke3d.cfg asking for 640x480 lands here instead of failing.
 */
void getvalidmodes(void)
{
	if (modeschecked) return;

	validmodecnt = 0;
	validmode[0].xdim = 640;
	validmode[0].ydim = 360;
	validmode[0].bpp  = 8;
	validmode[0].fs   = 1;
	validmodecnt = 1;

	buildprintf("Video mode: 640x360 fullscreen (the only one)\n");
	modeschecked = 1;
}



/*
 * Give the rotation buffers back, in the order the screen expects: the copy
 * buffers first, the screen's own bitmap last -- that is the one BPLHPTR is
 * parked on while this runs. All of it happens before CloseScreen, or
 * FreeScreenBuffer has no screen to give them to.
 *
 * A bitmap this code allocated is freed after its screen buffer, and by this
 * code: FreeScreenBuffer does not own a bitmap it was merely handed. Safe to
 * call on a half-built set, which is what the failure paths in setvideomode()
 * use it for -- those return before shutdownvideo() would ever run.
 */
static void free169buffers(void)
{
	int bi;

	for (bi = FRAME169N - 1; bi >= 0; bi--) {
		if (sbuf169[bi] && screen) FreeScreenBuffer(screen, sbuf169[bi]);
		sbuf169[bi] = NULL;
		if (ownbm169[bi]) FreeBitMap(ownbm169[bi]);
		ownbm169[bi] = NULL;
		frame169[bi] = NULL;
	}
}

static void shutdownvideo(void)
{
	mag16_shutdown();
	RemoveInputHandler();

	/*
	 * Get the scanout off the memory that is about to be freed, first. The
	 * display is still ours here -- RethinkDisplay only happens at the bottom
	 * of this function, after the screen is closed -- so whichever buffer
	 * BPLHPTR was left pointing at keeps being read by the hardware until
	 * then. Two of the three are bitmaps this code allocated and is about to
	 * give back; the screen's own bitmap survives until CloseScreen. So point
	 * at that one and free the rest.
	 *
	 * The wait is the whole point of the write. SAGA latches BPLHPTR at the
	 * next vblank (Gunnar, 2026-08-24) and keeps scanning the previously
	 * latched buffer until then, so freeing without waiting would put exec's
	 * free-list nodes -- and then whatever CloseWindow and CloseScreen
	 * allocate out of the same pool -- on screen for up to one field. Delay()
	 * and not WaitTOF(): the DOS timer fires whatever the display is doing,
	 * and this code has just spent a session proving how little it knows
	 * about who owns the display timing. Two ticks is 40 ms against a field
	 * of at most 20, and it is paid once per mode change.
	 */
	if (saga_taken && frame169[0]) {
		*SAGA_BPLHPTR = (unsigned long)frame169[0];
		Delay(2);
	}
	if (framealloc) {
		FreeVec(framealloc);
		framealloc = NULL;
	}
	free169buffers();
	frame = NULL;
	frame16 = NULL;
	if (window) {
		if (blankpointer)
			ClearPointer(window);
		CloseWindow(window);
		window = NULL;
	}
	if (blankpointer) {
		FreeVec(blankpointer);
		blankpointer = NULL;
	}
	magpoly_shutdown();

	/*
	 * Nothing to settle any more: the display is a register write, not a
	 * buffered protocol, so there is no outstanding ChangeScreenBuffer whose
	 * messages have to be in hand before a DBufInfo can be freed. Closing the
	 * screen below is what hands the mode back to the RTG driver.
	 */

	if (screen) {
		CloseScreen(screen);
		screen = NULL;
	}

	/*
	 * Hand the display back (2026-08-26).
	 *
	 * We program SAGA's GFXMODE and BPLHPTR ourselves and the RTG driver never
	 * learns about it, so closing our screen was only ever a BET that the
	 * driver would reprogram the hardware for whatever screen came forward --
	 * the comment above the takeover said as much. The bet loses: the owner's
	 * machine sat in full-screen colour noise after the game exited, with no
	 * duke3d process left running, because the registers still pointed at a
	 * framebuffer that had been freed and reused (212 MB of DXT1 texture
	 * arena scanned out as RGB565 looks exactly like that).
	 *
	 * The registers are write-only, so the old mode cannot be saved and
	 * restored. RethinkDisplay() is the way to ask Intuition and the driver to
	 * rebuild the display from what they believe is on screen, which
	 * reprograms the hardware for the Workbench screen and takes our values
	 * off it.
	 */
	if (saga_taken) {
		RethinkDisplay();
		saga_taken = 0;
	}
}

static const char *getmonitorname(ULONG modeID)
{
	ULONG monitorid = (modeID & MONITOR_ID_MASK);

	switch (monitorid) {
		case PAL_MONITOR_ID:
			return "PAL";
		case NTSC_MONITOR_ID:
			return "NTSC";
		case DBLPAL_MONITOR_ID:
			return "DBLPAL";
		case DBLNTSC_MONITOR_ID:
			return "DBLNTSC";
		case EURO36_MONITOR_ID:
			return "EURO36";
		case EURO72_MONITOR_ID:
			return "EURO72";
		case SUPER72_MONITOR_ID:
			return "SUPER72";
		case VGA_MONITOR_ID:
			return "MULTISCAN";
	}

	if (CyberGfxBase && IsCyberModeID(modeID))
		return "RTG";

	return "UNKNOWN";
}

//
// setvideomode() -- set Amiga video mode
//
int setvideomode(int x, int y, int c, int fs)
{
	ULONG flags, idcmp;

	{
		/*
		 * The frame is RGB565, always. SAGA is programmed R5G6B5 by the only
		 * display route there is, so an 8-bit frame would be scanned out as
		 * garbage -- DUKE16=0 was a way to break the picture, not a mode.
		 * The variable stays because mag16, a16 and engine.c read it; the
		 * switch is gone (2026-08-26). TEX8's 8-bit flat path has no 16-bit
		 * twin, so it stands down here.
		 */
		extern int dukeprof_tex8;
		duke16 = 1;
		dukeprof_tex8 = 0;
	}

	/*
	 * There is no windowed route left: the frame reaches the display by
	 * programming SAGA's registers, which needs the screen. A cfg that still
	 * says ScreenMode=0 would otherwise fail checkvideomode() outright.
	 */
	fs = 1;

	if ((fs == fullscreen) && (x == xres) && (y == yres) && (c == bpp) &&
		!videomodereset) {
		OSD_ResizeDisplay(xres,yres);
		return 0;
	}

	if (checkvideomode(&x,&y,c,fs,0) < 0) return -1;	// Will return if GL mode not available.

	if (baselayer_videomodewillchange) baselayer_videomodewillchange();
	shutdownvideo();

	buildprintf("Setting video mode %dx%d (%d-bpp %s)\n", x,y,c,
		(fs & 1) ? "fullscreen" : "windowed");

	if (fs) {
		ULONG modeID = INVALID_ID;

		if (fsModeID != (ULONG)INVALID_ID) {
			modeID = fsModeID;
			buildprintf("Using forced mode id: %08x\n", (int)fsModeID);
		} else if (fsMonitorID != (ULONG)INVALID_ID) {
			buildprintf("Using forced monitor: %s\n", getmonitorname(fsMonitorID));
		} else if (CyberGfxBase /*&& fsMonitorID == (ULONG)INVALID_ID*/ && !(x / y >= 2)) {
			modeID = BestCModeIDTags(
				CYBRBIDTG_Depth, duke16 ? 16 : 8,
				CYBRBIDTG_NominalWidth, x,
				CYBRBIDTG_NominalHeight, y,
				TAG_DONE);
		}

		if (modeID == (ULONG)INVALID_ID) {
			modeID = BestModeID(
				BIDTAG_NominalWidth, x,
				BIDTAG_NominalHeight, y,
				BIDTAG_Depth, 8,
				//BIDTAG_DIPFMustNotHave, SPECIAL_FLAGS|DIPF_IS_LACE,
				(fsMonitorID == (ULONG)INVALID_ID) ? TAG_IGNORE : BIDTAG_MonitorID, fsMonitorID,
				TAG_DONE);
		}

		// taken from build.c
		int whitecol = 0, blackcol = 0;
		int i, j, dark, light;
		dark = INT_MAX;
		light = 0;
		for(i=0;i<256;i++)
		{
			j = ((int)palette[i*3])+((int)palette[i*3+1])+((int)palette[i*3+2]);
			if (j > light) { light = j; whitecol = i; }
			if (j < dark) { dark = j; blackcol = i; }
		}
		//buildprintf("dark %d light %d whitecol %d blackcol %d\n", dark, light, whitecol, blackcol);

		struct TagItem vctl[] =
		{
			//{VTAG_SPEVEN_BASE_SET, 10*16},
			{VTAG_SPEVEN_BASE_SET, 0},
			{VTAG_BORDERBLANK_SET, TRUE},
			{VC_IntermediateCLUpdate, FALSE},
			{VTAG_END_CM, 0}
		};

		/* The vctl tags are native copper controls (sprite base, border
		   blank, intermediate CL updates). On an RTG viewport they are at
		   best meaningless; keep them off CGX modes while we chase the
		   synced-but-black scanout. */
		int rtgmode = CyberGfxBase && modeID != (ULONG)INVALID_ID
			&& IsCyberModeID(modeID);

		screen = OpenScreenTags(0,
			modeID != (ULONG)INVALID_ID ? SA_DisplayID : TAG_IGNORE, modeID,
			SA_Width, x,
			SA_Height, y,
			SA_Depth, duke16 ? 16 : 8,
			SA_ShowTitle, FALSE,
			SA_Quiet, TRUE,
			SA_Draggable, FALSE,
			SA_Type, CUSTOMSCREEN,
			rtgmode ? TAG_IGNORE : SA_VideoControl, (IPTR)vctl,
			SA_DetailPen, blackcol,
			SA_BlockPen, whitecol,
			//SA_Interleaved, TRUE,
			//SA_Exclusive, TRUE,
			//SA_Overscan, OSCAN_STANDARD,
			TAG_DONE);
		
		/*VideoControl(screen->ViewPort.ColorMap, vctl);
		MakeScreen(screen);
		RethinkDisplay();*/

		SetRast(&screen->RastPort, blackcol);

		modeID = GetVPModeID(&screen->ViewPort);
		struct NameInfo nameinfo;
		if (GetDisplayInfoData(NULL, (UBYTE *)&nameinfo, sizeof(nameinfo), DTAG_NAME, modeID))
			buildprintf("Opened screen: 0x%08x %s\n", (int)modeID, nameinfo.Name);
		else
			buildprintf("Opened screen: 0x%08x %s\n", (int)modeID, getmonitorname(modeID));

		/* DUKESCRHOLD=1: freeze right here with a loud pen pattern, before
		   ANY other game machinery touches anything. If the human sees the
		   pattern for these 10 s, the screen open itself is fine and the
		   scanout killer runs later; if not, it is in the open or earlier. */
		{
			char hv[8];
			if (GetVar((STRPTR)"DUKESCRHOLD", hv, sizeof(hv), 0) > 0 && hv[0] != '0') {
				struct RastPort *hrp = &screen->RastPort;
				SetAPen(hrp, 2);
				RectFill(hrp, 40, 40, x - 41, y - 41);
				SetAPen(hrp, 3);
				RectFill(hrp, x / 2 - 40, y / 2 - 40, x / 2 + 40, y / 2 + 40);
				buildprintf("DUKESCRHOLD: pattern up, holding 10 s\n");
				Delay(500);
			}
		}


		// TEX8 flats path, on by default (verified by textest/tex8probe on
		// this machine). DUKET8=0 turns it off.
		{
			extern int dukeprof_tex8;
			char t8v[8];
			if (GetVar("DUKET8", t8v, sizeof(t8v), 0) > 0)
				dukeprof_tex8 = atoi(t8v) ? 1 : 0;
			buildprintf("TEX8 flats: %s\n", dukeprof_tex8 ? "on" : "off");
			// DUKESLOPEROW=0: sloped planes back to the per-column kernel.
			// Default ON -- rows are the point of the change; =0 is the
			// control arm for its own A/B, in the same binary.
			{
				extern int dukeslope_row;
				if (GetVar("DUKESLOPEROW", t8v, sizeof(t8v), 0) > 0)
					dukeslope_row = atoi(t8v) ? 1 : 0;
				buildprintf("slope16 rows: %s\n",
					dukeslope_row ? "on" : "off");
				{
					extern int sr16_armcyc_on, dukeslope_slowlog;
					if (GetVar("DUKESLOPECYC", t8v, sizeof(t8v), 0) > 0
					    && t8v[0] != '0') {
						sr16_armcyc_on = 1;
						buildprintf("slope16 cyc/px report: on\n");
					}
					if (GetVar("DUKESLOPESLOW", t8v, sizeof(t8v), 0) > 0
					    && t8v[0] != '0') {
						dukeslope_slowlog = 1;
						buildprintf("slope16 per-plane ms log: on\n");
					}
				}
				if (GetVar("DUKESLOPEROWAB", t8v, sizeof(t8v), 0) > 0
				    && t8v[0] != '0') {
					extern int dukeslope_ab;
					dukeslope_ab = 1;
					buildprintf("slope16 A/B: alternating arms per "
						"plane (both draw correctly)\n");
				}
				if (GetVar("DUKEOSD", t8v, sizeof(t8v), 0) > 0
				    && t8v[0] == '0')
					dukeosd = 0;
				if (GetVar("DUKESTATS", t8v, sizeof(t8v), 0) > 0
				    && t8v[0] != '0') {
					dukestats = 1;
					buildprintf("verbose stats: on\n");
				}
				if (GetVar("DUKEFPS", t8v, sizeof(t8v), 0) > 0
				    && t8v[0] != '0') {
					dukefps = 1;
					buildprintf("fps line: on (every 128 frames)\n");
				}
				/*
				 * DUKEANIMMS: milliseconds between startup-animation
				 * frames. The loading animation is drawn from mag16's
				 * chunk hook, once per 256 KB, and a 256 KB read takes
				 * longer than the 80 ms pacing -- so EVERY chunk draws a
				 * full-screen frame, serialised with the read. This knob
				 * exists to measure what that costs: set it far above the
				 * load time and the animation stands still, leaving the
				 * read alone.
				 */
				if (GetVar("DUKEANIMMS", t8v, sizeof(t8v), 0) > 0) {
					dukeanimms = atoi(t8v);
					if (dukeanimms < 0) dukeanimms = 0;
					buildprintf("startup animation: %d ms per frame\n",
						dukeanimms);
				}
							}
			buildprintf("RGB565 frame: on (the only one)\n");
		}

	}

	flags = WFLG_ACTIVATE | WFLG_RMBTRAP;
	idcmp = IDCMP_CLOSEWINDOW | IDCMP_ACTIVEWINDOW | IDCMP_INACTIVEWINDOW | IDCMP_RAWKEY;
	if (screen) {
		flags |= WFLG_BACKDROP | WFLG_BORDERLESS;
	} else {
		flags |=  WFLG_DRAGBAR | WFLG_DEPTHGADGET | WFLG_CLOSEGADGET;
	}

	if (!screen && strcasecmp(wndPubScreen, "Workbench")) {
		buildprintf("Using forced public screen: %s\n", wndPubScreen);
	}

	window = OpenWindowTags(0,
		WA_InnerWidth, x,
		WA_InnerHeight, y,
		screen ? TAG_IGNORE : WA_Title, (IPTR)apptitle,
		WA_Flags, flags,
		screen ? WA_CustomScreen : TAG_IGNORE, (IPTR)screen,
		!screen ? WA_PubScreenName : TAG_IGNORE, (IPTR)wndPubScreen,
		WA_IDCMP, idcmp,
		TAG_DONE);

	if (window == NULL /*|| AddInputHandler()*/) {
		shutdownvideo();
		buildputs("Could not open the window");
		return -1;
	}

	if (!screen) {
		buildprintf("Opened window on public screen: %s\n", window->WScreen->Title);
	}
	
	AddInputHandler();

	/* Hide the mouse sprite on the game screen: a fully transparent pointer
	   image. Sprite data must live in chip RAM on classic chipsets; SAGA does
	   not care, but MEMF_CHIP is correct on both. Restored by ClearPointer in
	   shutdownvideo. */
	if (screen && window) {
		if (!blankpointer)
			blankpointer = (UWORD *)AllocVec(12 * sizeof(UWORD), MEMF_CHIP | MEMF_CLEAR);
		if (blankpointer)
			SetPointer(window, blankpointer, 1, 16, 0, 0);
	}

	/* The driver ignores the blank SetPointer image, so park the hardware
	   sprite off-screen the SAGA way: position -1. Write-only register, and
	   writes are safe -- it was the READS that killed the scanout (§21). */
	if (screen)
		*(volatile UWORD *)0xDFF1D0 = 0xFFFF;

	if (c == 8) {
		int i, j, pitch;
		ULONG sagarow;
		/*
		 * 640x360 on SAGA's own registers. Not a mode among modes: it is the
		 * only one this port has, and checkvideomode() above has already
		 * pinned x and y to it, so there is nothing left to decide here.
		 */
		buildprintf("DUKE169: rendering 640x360, %d buffers\n", FRAME169N);

		// Round up to a multiple of 4.
		//pitch = (((x|1) + 4) & ~3);
		// this would round 320 up to 324, just use the original
		pitch = x;
		if (duke16) pitch = x * 2;	/* RGB565: real bytes per row */

		/*
		 * N frames and no copy at all: the engine draws straight into a
		 * buffer that is not on display and showframe() flips by writing
		 * BPLHPTR -- one register write, no vblank wait, and the frame copy
		 * that cost 4.15 ms at 640x480 does not exist.
		 *
		 * The buffers are the SCREEN'S OWN (2026-08-26). They used to be
		 * private AllocVec memory the display driver knew nothing about, and
		 * that is what made the front end unusable: anything that made the
		 * driver reprogram the display pointed BPLHPTR at the screen's bitmap,
		 * which the game never drew into, and the picture went black. The
		 * owner saw the menu alternating with black every few seconds while
		 * the pixel census proved all three buffers held a fully drawn menu
		 * the whole time.
		 *
		 * Drawing into buffers the driver allocated fixes that at the root:
		 * whatever the driver points at, it is memory this engine renders
		 * into, so the worst case degrades from a black screen to one stale
		 * frame. Buffer 0 IS the screen's bitmap, which is exactly what the
		 * driver falls back to.
		 */
		framealloc = NULL;
		buf169logged = 0;
		sagarow = (ULONG)pitch;		/* what SAGA scans per row, x*2 */
		{
			APTR h;
			UBYTE *base = NULL;
			ULONG mod = 0;
			int ownfail = 0;

			/*
			 * Buffer 0 is the screen's own bitmap, and that is the whole
			 * point: it is the ONLY buffer the display driver can ever point
			 * BPLHPTR at on its own, so it has to be one the engine draws
			 * into. An SB_COPY_BITMAP is never pointed at unless
			 * ChangeScreenBuffer is called, which this route does not do.
			 */
			sbuf169[0] = AllocScreenBuffer(screen, NULL, SB_SCREEN_BITMAP);
			if (!sbuf169[0]) {
				buildputs("Unable to allocate the screen buffer\n");
				free169buffers();
				return -1;
			}
			h = LockBitMapTags(sbuf169[0]->sb_BitMap,
				LBMI_BASEADDRESS, (IPTR)&base,
				LBMI_BYTESPERROW, (IPTR)&mod,
				TAG_DONE);
			if (h) UnLockBitMap(h);
			log169base("setup", 0, base, (unsigned long)mod,
				(unsigned long)sagarow);
			/*
			 * The pitch is not negotiable, it is dictated by the hardware:
			 * SAGA scans x*2 bytes per row in this mode and knows nothing
			 * about row padding the driver might do. Adopting the driver's
			 * BYTESPERROW instead would shear the picture, and it would also
			 * split the engine in two -- ylookup[] and bytesperline are built
			 * from x, d16pitch from the pitch, and the front-end UI writes
			 * through ylookup while the span kernels use d16pitch. So a
			 * bitmap whose rows are not exactly what SAGA scans is refused,
			 * loudly, rather than rendered into.
			 *
			 * Measured 2026-08-26 on the Apollo: bytesperrow 1280, scanrow
			 * 1280, for all three buffers. This branch has never been taken.
			 */
			if (!base || (ULONG)mod != sagarow) {
				buildprintf("screen bitmap refused: base %p, bytesperrow %ld, "
					"SAGA scans %ld\n", (void *)base, (long)mod,
					(long)sagarow);
				free169buffers();
				return -1;
			}
			/*
			 * And 32-byte alignment is not advice either: Maggie's busmaster
			 * writes this buffer and the register documentation says the
			 * screen must be in a block allocated 32-aligned
			 * (amiga-refs/apollo/maggie3d-registers.md 2.4). Every other
			 * buffer inherits this one's residue class, so an unaligned
			 * screen bitmap would make all three unaligned. Refuse rather
			 * than render wrong pixels quietly. Measured: $07cded20, 32-byte
			 * aligned, so this branch has never been taken either.
			 */
			if ((unsigned long)base & 31UL) {
				buildprintf("screen bitmap refused: base $%08lx is not 32-byte "
					"aligned and Maggie's busmaster writes it\n",
					(unsigned long)base);
				free169buffers();
				return -1;
			}
			frame169[0] = base;
			frame169pitch = mod;
			frame169resid = (unsigned long)base & (ALIGN169 - 1);

			/*
			 * The other buffers are ours, and their bases are chosen to sit
			 * in the SAME residue class modulo ALIGN169 as the screen's
			 * bitmap (2026-08-26, and this is the fix).
			 *
			 * Why: SAGA's chunky plane pointer does not honour every low
			 * address bit. It cannot be read back and the granularity is not
			 * documented, but the hardware measured it for us. The buffers
			 * this route used to take from the driver came out at
			 *   0: $07cded20  (32-byte aligned)
			 *   1: $078020f4  (4-byte aligned, 4 mod 8)
			 *   2: $078728fc  (4-byte aligned, 12 mod 16)
			 * -- three different low-bit patterns, rotated at frame rate,
			 * and the owner saw the picture jump left and right by a few
			 * pixels. The private buffers this route used before that were
			 * all page-aligned, i.e. one residue class, and the picture
			 * stood still. BYTESPERROW was 1280 on every buffer, exactly
			 * what SAGA scans, so row padding is not the fault; the low bits
			 * are.
			 *
			 * Making every base congruent modulo 4096 means SAGA treats them
			 * identically whatever its granularity turns out to be, up to
			 * 4096 -- so the picture cannot jump BETWEEN buffers, which is
			 * the defect. It also keeps every base 32-byte aligned, because
			 * the screen bitmap's is (refused otherwise, just above): that is
			 * what Maggie's busmaster requires of anything it writes.
			 *
			 * The driver picks the address, so a buffer cannot be ASKED for
			 * in a residue class. It can be asked for with spare rows: a
			 * bitmap SLACK169ROWS taller than the display leaves at least
			 * ALIGN169 bytes to start inside, and rendering begins at the
			 * first address in the class. Done that way the buffers stay the
			 * driver's -- real displayable bitmaps in its own pool, handed
			 * back to it as screen buffers -- and the extent is read out of
			 * the bitmap (LBMI_HEIGHT) rather than assumed from what was
			 * asked for, so C4 is arithmetic and not hope.
			 *
			 * That is the form this code tries first and it is NOT what this
			 * machine does. Measured 2026-08-26: with the two rotation
			 * buffers allocated as over-tall displayable bitmaps and given to
			 * AllocScreenBuffer, setvideomode failed and the game came up in
			 * a Software Failure requester. The log line below says which
			 * step refused, and it is printed every run, so this is a state
			 * the log reports rather than a thing to remember.
			 *
			 * The fallback is the same placement in memory we allocate
			 * ourselves. It costs nothing in cooperation: an SB_COPY_BITMAP
			 * is never pointed at by the driver either -- only
			 * ChangeScreenBuffer installs one, and this route never calls it
			 * -- so a registered copy buffer and a private one are the same
			 * thing as far as the driver's own display programming goes. The
			 * buffer that DOES matter, the one the driver falls back to, is
			 * the screen's own bitmap, and that is buffer 0.
			 */
			for (i = 1; i < FRAME169N; i++) {
				UBYTE *bb = NULL;
				ULONG bmrow = 0, bmh = 0;
				unsigned long off, extent;

				ownbm169[i] = AllocBitMap((ULONG)x,
					(ULONG)(y + SLACK169ROWS),
					(ULONG)GetBitMapAttr(screen->RastPort.BitMap, BMA_DEPTH),
					BMF_DISPLAYABLE | BMF_MINPLANES,
					screen->RastPort.BitMap);
				if (ownbm169[i])
					sbuf169[i] = AllocScreenBuffer(screen, ownbm169[i], 0);
				if (sbuf169[i]) {
					h = LockBitMapTags(sbuf169[i]->sb_BitMap,
						LBMI_BASEADDRESS, (IPTR)&bb,
						LBMI_BYTESPERROW, (IPTR)&bmrow,
						LBMI_HEIGHT, (IPTR)&bmh,
						TAG_DONE);
					if (h) UnLockBitMap(h);
				}
				off = bb ? ((frame169resid - (unsigned long)bb)
					& (ALIGN169 - 1)) : 0;
				extent = (unsigned long)bmrow * (unsigned long)bmh;
				if (!bb || bmrow != sagarow
					|| off + (unsigned long)pitch * (unsigned long)y > extent) {
					/* Give this one back and take the fallback for all of
					   them, so the buffers cannot end up half from one source
					   and half from the other. */
					buildprintf("169buf: buffer %d not usable as a driver "
						"bitmap (bitmap %p, screen buffer %p, base %p, "
						"bytesperrow %ld vs %ld, %lu bytes for %lu at offset "
						"%lu) -- placing the rotation buffers here instead\n",
						i, (void *)ownbm169[i], (void *)sbuf169[i],
						(void *)bb, (long)bmrow, (long)sagarow, extent,
						(unsigned long)pitch * (unsigned long)y, off);
					ownfail = 1;
					break;
				}
				frame169[i] = bb + off;
				log169base("driver", i, bb, (unsigned long)bmrow,
					(unsigned long)sagarow);
				log169base("setup", i, frame169[i], (unsigned long)bmrow,
					(unsigned long)sagarow);
			}

			if (ownfail) {
				unsigned long stride, need, first;
				int bi;

				/* Only the copy buffers; buffer 0 stays the screen's. */
				for (bi = FRAME169N - 1; bi >= 1; bi--) {
					if (sbuf169[bi] && screen)
						FreeScreenBuffer(screen, sbuf169[bi]);
					sbuf169[bi] = NULL;
					if (ownbm169[bi]) FreeBitMap(ownbm169[bi]);
					ownbm169[bi] = NULL;
					frame169[bi] = NULL;
				}
				stride = ((unsigned long)pitch * (unsigned long)y
					+ ALIGN169 - 1) & ~(unsigned long)(ALIGN169 - 1);
				need = stride * (unsigned long)(FRAME169N - 1)
					+ 2UL * ALIGN169;
				framealloc = (unsigned char *) AllocVec(need, MEMF_FAST);
				if (!framealloc) {
					buildputs("Unable to allocate framebuffer\n");
					free169buffers();
					return -1;
				}
				first = (((unsigned long)framealloc + ALIGN169 - 1)
					& ~(unsigned long)(ALIGN169 - 1)) + frame169resid;
				for (i = 1; i < FRAME169N; i++) {
					frame169[i] = (unsigned char *)(first
						+ (unsigned long)(i - 1) * stride);
					log169base("setup", i, frame169[i],
						(unsigned long)frame169pitch,
						(unsigned long)sagarow);
				}
				/* C4: every byte the engine will write is inside the block.
				   The worst case is 4095 bytes of align-up plus 4095 of
				   residue against 2*ALIGN169 of slack, so this cannot fire --
				   which is the point of checking it rather than saying so. */
				if ((unsigned long)frame169[FRAME169N - 1]
						+ (unsigned long)pitch * (unsigned long)y
					> (unsigned long)framealloc + need) {
					buildprintf("169buf: rotation buffers overrun their %lu-"
						"byte allocation\n", need);
					FreeVec(framealloc);
					framealloc = NULL;
					free169buffers();
					return -1;
				}
			}
		}
		frame169idx = 0;
		relock169 = 0;
		frame = frame169[0];
		frame16 = frame;

		/* The GFXMODE/BPLHPTR read-back diagnostic that stood here is gone:
		   the registers are documented write-only, and reading them from the
		   CPU was the one thing every blank-screen game run did that every
		   visible test program did not. */

		/* Maggie's polygon backend needs a 16-bit target, which is exactly
		   what DUKE16 gives it. Declines quietly unless DUKEMAGPOLY is set. */
		{
			extern int polyprobe_on;
			char pv[8];
			if (GetVar("DUKEPOLYPROBE", pv, sizeof(pv), 0) > 0 && pv[0] != '0')
				polyprobe_on = 1;
		}
		{
			/* DUKEOVERDRAW=1: front-end area vs visible area, headless
			   (handover section 41). Changes no drawing. */
			extern int dukeov_on;
			char ov[8];
			if (GetVar("DUKEOVERDRAW", ov, sizeof(ov), 0) > 0 && ov[0] != '0')
				dukeov_on = 1;
		}

		/*
		 * Take the display. SAGA has the 16:9 mode the RTG driver does not
		 * expose (GFXMODE $0B = 640x360); the registers are write-only, so
		 * the old mode cannot be saved and closing our Intuition screen is
		 * what makes the driver reprogram it for whatever comes forward.
		 */
		*SAGA_BPLHPTR = (unsigned long)frame;
		*SAGA_GFXMODE = (unsigned short)((SAGA_MODE_640x360 << 8) | SAGA_FMT_R5G6B5);
		saga_taken = 1;
		buildprintf("saga: took the display, 640x360 R5G6B5 at $%08lx\n",
			(unsigned long)frame);

		if (duke16 && magpoly_init(frame, x, y)) {
			/*
			 * magpoly_init hands the library ONE screen address
			 * (magSetScreenMemory, magpoly.c:764) and the polygon backend never
			 * revisits it. The classic wall and slope paths re-point the library
			 * themselves from r->frame on every request (magpoly.c:3328), and
			 * r->frame is frameplace, which the rotation moves -- they are
			 * correct as they stand.
			 */
			magpoly_beginframe();
		}

		frameplace = (intptr_t) frame;
		bytesperline = pitch;
		imageSize = bytesperline * y;
		if (duke16) {
			// The engine-facing lie that keeps all its pixel-index
			// arithmetic intact: bytesperline stays in PIXELS and the
			// a16.c primitives scale to words. d16pitch is the truth.
			d16pitch = pitch;
			bytesperline = x;
			imageSize = x * y;
			duke16live = 1;
		}
		buildprintf("Display update: SAGA BPLHPTR rotation, %d buffers, "
			"pitch %d bytes\n", FRAME169N, pitch);

		/*
		 * Build's runtime page count, and the thing that keeps the HUD correct
		 * across N buffers: with numpages >= 2, rotatesprite queues a perm
		 * sprite instead of drawing it once, and nextpage() replays it into
		 * numpages consecutive frames -- i.e. into every buffer -- before each
		 * showframe (engine.c:9925, :12142).
		 *
		 * It was hardcoded to 1 here until 2026-08-25, which forced
		 * rotatesprite()'s immediate-draw branch and left the status bar in
		 * whichever single buffer drew it: the owner saw HUD digits flickering
		 * to stale content, constantly. Four buffers instead of three made no
		 * difference, which ruled out a scanout race; routing the rotation
		 * through the same permfifo mechanism closed it ("Inget blinkande").
		 *
		 * It costs NOTHING measurable, which took a while to establish. A
		 * first pass on 2026-08-26 put it at 5.6% -- 32.52 fps before against
		 * ~30.7 after -- and that was an artefact of the instrument, not the
		 * renderer: the "after" laps had the front-end menu inside them at
		 * 12.8 fps and demobench counted those frames. Both builds' p50 frame
		 * time was 31 ms all along, and once the benchmark stopped counting
		 * menu frames the current build measured 32.86 against the
		 * pre-permfifo 32.46. See the demobench gate in src/game.c.
		 *
		 * Two cheaper replacements were built and measured before that was
		 * understood, and both were genuinely WORSE (23.7 fps each) because
		 * they re-run the game's own status-bar element code instead of
		 * replaying recorded rotatesprite calls. Whatever else this is, it is
		 * the cheapest correct mechanism found so far.
		 */
		numpages = FRAME169N;
		buildprintf("Build page count: numpages %d\n", numpages);

		setvlinebpl(bytesperline);
		for (i = j = 0; i <= y; i++) {
			ylookup[i] = j;
			j += bytesperline;
		}

		if (duke16)
			mag16_init();

	} else {
		shutdownvideo();
		return -1;
	}

	xres = x;
	yres = y;
	bpp = c;
	fullscreen = fs;
	modechange = 1;
	videomodereset = 0;
	if (baselayer_videomodedidchange) baselayer_videomodedidchange();
	OSD_ResizeDisplay(xres,yres);

	// setpalettefade will set the palette according to whether gamma worked
	setpalettefade(palfadergb.r, palfadergb.g, palfadergb.b, palfadedelta);

	if (mouseacquired) constrainmouse(1);

	startwin_close();

	return 0;
}


//
// resetvideomode() -- resets the video system
//
void resetvideomode(void)
{
	videomodereset = 1;
	modeschecked = 0;
}


//
// showframe() -- update the display
//
/*
 * DUKESHOT=<n>: write the RGB565 frame to shot.tga after n rendered frames.
 *
 * Three other ways to get this picture were tried first and all three fail:
 *
 *  - The engine's own screencapture() assumes an 8-bit indexed frame plus a
 *    palette (engine.c:12169). In DUKE16 the frame is finished RGB565, so it
 *    writes garbage.
 *  - The agent's screen grab cannot read a fullscreen SAGA screen; it
 *    silently captures Workbench instead. And we do NOT go looking for a
 *    register to read to fix that -- reading write-only SAGA registers is
 *    what killed the scanout in section 19.
 *  - Windowed mode does not carry the 16-bit frame at all (the blit path
 *    below still goes through the 8-bit WritePixelArray), so the window
 *    shows a byte-interleaved mess. See section 60.
 *
 * So the capture reads the framebuffer itself, from immediately after
 * mag16_barrier() -- the same bytes, at the same moment, that the blit
 * further down copies to the screen. No hardware register is touched.
 */
extern void mag16_setbilinear(int on);
extern int mag16_getbilinear(void);

static int shot_at = -2;		/* -2 = env not read yet, -1 = off */
static int shot_frames = 0;
static int shot3_at = -2;		/* DUKESHOT3: -2 = env not read yet, -1 = off */
static long shot3_frames = 0;
static int shot3_n = 0;			/* how many of the three are written */
static int shot_done = 0;
static int shot_bilin0 = 0;
/* DUKESHOTAB used to select what the A/B flips (1 = bilinear, 2 = the
   pass-A DUKEWALLRAWMINSEG floor). D14's deletion commit removed
   mw_setminseg/mw_getminseg along with pass A, their only reason to
   exist, leaving bilinear the only thing left to flip -- so the
   selector itself is gone too, not just its "2" branch. */

static void shot_write(const char *name)
{
	unsigned char hdr[18], *row;
	BPTR fh;
	int y, x;

	if (!frame16 || !duke16 || xres <= 0 || yres <= 0) {
		buildprintf("dukeshot: no RGB565 frame to capture "
			"(duke16 %d, frame16 %p, %dx%d)\n",
			duke16, (void *)frame16, xres, yres);
		return;
	}
	row = (unsigned char *)AllocVec((ULONG)xres * 3, MEMF_ANY);
	if (!row) { buildprintf("dukeshot: out of memory\n"); return; }

	fh = Open((STRPTR)name, MODE_NEWFILE);
	if (!fh) { FreeVec(row); buildprintf("dukeshot: cannot open %s\n", name); return; }

	/* Uncompressed 24-bit truecolour, bottom-to-top (descriptor 0), BGR. */
	for (x = 0; x < 18; x++) hdr[x] = 0;
	hdr[2]  = 2;
	hdr[12] = (unsigned char)(xres & 255);
	hdr[13] = (unsigned char)((xres >> 8) & 255);
	hdr[14] = (unsigned char)(yres & 255);
	hdr[15] = (unsigned char)((yres >> 8) & 255);
	hdr[16] = 24;
	Write(fh, hdr, 18);

	for (y = yres - 1; y >= 0; y--) {
		const UWORD *src = (const UWORD *)(frame16 + (unsigned long)y * d16pitch);
		unsigned char *d = row;
		for (x = 0; x < xres; x++) {
			unsigned int p = src[x];
			unsigned int r = (p >> 11) & 31, g = (p >> 5) & 63, b = p & 31;
			*d++ = (unsigned char)((b << 3) | (b >> 2));	/* TGA is BGR */
			*d++ = (unsigned char)((g << 2) | (g >> 4));
			*d++ = (unsigned char)((r << 3) | (r >> 2));
		}
		Write(fh, row, (LONG)xres * 3);
	}
	Close(fh);
	FreeVec(row);
	buildprintf("dukeshot: wrote %s, %dx%d RGB565->24bit, frame %d, bilinear %d\n",
		name, xres, yres, shot_frames, mag16_getbilinear());
}

void showframe(void)
{
	{ extern int dukeov_on; extern long dukeov_frames;
	  if (dukeov_on) dukeov_frames++; }
	/*
	 * DUKEFPS=1: a running fps line every 128 presented frames. The lap
	 * report's "average X fps" only prints when a demo lap COMPLETES, and
	 * demo playback is frame-locked (one record per rendered frame), so a
	 * slow experimental renderer never produces an fps number at all -- the
	 * one number every measurement wants. This one costs two getticks() per
	 * 128 frames and prints regardless of laps, menus or gameplay.
	 */
	/*
	 * A menu frame is not a gameplay frame. Counting them dragged the
	 * session average down for time the player spent in a menu, which says
	 * nothing about how the game runs -- the number is there to measure the
	 * renderer, not the pauses. src/game.c raises this while a menu holds
	 * the screen; the whole accounting below is skipped, so neither the
	 * momentary figure nor the average sees those frames.
	 */
	if (!duke_fps_hold) warm_frame(getticks());

	if (!duke_fps_hold && !duke_fps_warming) {
	if (!fps_sframes++) fps_st0 = getticks();
	/*
	 * Momentary figure over a QUARTER-SECOND window, not a frame count: a
	 * fixed number of frames makes the window itself shrink as fps rises,
	 * so the reading gets jumpier exactly where it should settle. The
	 * window length is the owner's call -- one second, then half, now a
	 * quarter, which is ~7 frames at this frame rate: responsive enough to
	 * follow the scene, and the displayed value is rounded to a whole
	 * frame anyway so the last digit cannot flicker. Costs one getticks()
	 * per presented frame, the same call the session accounting makes.
	 */
	fps_wn++;
	{
		unsigned int now = getticks(), d = now - fps_w0;

		if (!fps_w0) fps_w0 = now;
		else if (d >= 250u) {
			fps_cur10 = (fps_wn * 10000u) / d;
			fps_w0 = now;
			fps_wn = 0;
		}
	}
	}				/* !duke_fps_hold && !duke_fps_warming */
	/*
	 * OUTSIDE the hold: the session average must not count menu frames (the
	 * owner's ask), but this opt-in diagnostic line has to be able to, or
	 * there is no way to measure how fast a menu actually draws. It never
	 * reaches the screen.
	 */
	if (dukefps) {
		static unsigned int fps_t0, fps_n;
		if (++fps_n >= 128) {
			unsigned int now = getticks(), ms = now - fps_t0;
			if (fps_t0 && ms) {
				/*
				 * A held frame still gets its number -- the point of this
				 * diagnostic line is that a menu's own draw rate can be
				 * measured -- and the tag says which kind of frame it was.
				 * "warming up" is only for frames the instruments are
				 * deliberately not counting yet.
				 */
				if (duke_fps_hold)
					buildprintf("fps: %u.%02u (128 frames in %u ms) [held]\n",
						128000u / ms, (128000u * 100u / ms) % 100u, ms);
				else if (duke_fps_warming)
					buildprintf("fps: warming up (128 frames in %u ms)\n", ms);
				else
					buildprintf("fps: %u.%02u (128 frames in %u ms)\n",
						128000u / ms, (128000u * 100u / ms) % 100u, ms);
			}
			fps_t0 = now;
			fps_n = 0;
		}
	}
	/*
	 * Park the pointer sprite EVERY frame, not once at startup.
	 *
	 * setgamemode() writes this register when the window opens, but Intuition
	 * owns the pointer sprite and rewrites its position whenever the mouse
	 * moves -- so a one-time write cannot hold, and what the owner saw was
	 * fragments of the sprite flickering in almost continuously. One UWORD
	 * write per presented frame beats the driver to it and costs nothing.
	 * Write-only register: it was the READS that killed the scanout (S21).
	 */
	if (screen)
		*(volatile UWORD *)0xDFF1D0 = 0xFFFF;

	magpoly_endframe();	/* flush the polygon scene before the frame leaves */
	mag16_barrier();	/* all Maggie spans land before the frame leaves */

	/* Strictly after the barrier: before it, Maggie's spans have not
	   necessarily landed and the capture would be a torn frame. */
	if (shot_at == -2) {
		char v[16];
		shot_at = -1;
		if (GetVar((STRPTR)"DUKESHOT", v, sizeof(v), 0) > 0 && v[0] != '0')
			shot_at = atoi(v);
		{
			extern int dukemask_stat;
			if (GetVar((STRPTR)"DUKEMASKSTAT", v, sizeof(v), 0) > 0 && v[0] != '0')
				dukemask_stat = 1;
		}
	}
	/*
	 * D11. DUKESHOT3=<n>: shot0/1/2.tga from three CONSECUTIVE frames
	 * starting at frame n, with the flip proceeding completely normally
	 * between them -- that is the point. Three consecutive frames land on
	 * three DIFFERENT buffers, so the three files together are the proof
	 * that every buffer carries a complete frame, status bar included.
	 *
	 * The existing DUKESHOT A/B pair cannot answer that question at three
	 * buffers: its two shots are 30 frames apart and 30 mod 3 == 0, so they
	 * land on the SAME buffer index. And unlike that instrument, nothing is
	 * toggled here between the captures; the only variable is which buffer
	 * the frame was drawn into.
	 *
	 * Value-tested, not existence-tested (tasks/lessons.md, the DUKE169
	 * bomb: a block gated on "the variable exists" fires when it is set
	 * to "0").
	 */
	if (shot3_at == -2) {
		char v[16];
		shot3_at = -1;
		if (GetVar((STRPTR)"DUKESHOT3", v, sizeof(v), 0) > 0 && v[0] != '0')
			shot3_at = atoi(v);
	}
	if (shot3_at > 0 && shot3_n < 3) {
		shot3_frames++;
		if (shot3_frames >= shot3_at) {
			static const char *shot3name[3] = {
				"shot0.tga", "shot1.tga", "shot2.tga"
			};
			shot_write(shot3name[shot3_n]);
			/* frame169idx still names the buffer this frame was drawn
			   into: the capture sits before the rotation. */
			buildprintf("dukeshot3: %s frame %ld buffer %d of %d\n",
				shot3name[shot3_n], shot3_frames, frame169idx, FRAME169N);
			shot3_n++;
		}
	}

	if (shot_at > 0 && shot_done < 2) {
		shot_frames++;
		if (shot_done == 0 && shot_frames >= shot_at) {
			/* Image A: the configuration as launched. */
			shot_write("shotA.tga");
			shot_bilin0 = mag16_getbilinear();
			mag16_setbilinear(!shot_bilin0);
			shot_done = 1;
		} else if (shot_done == 1 && shot_frames >= shot_at + 30) {
			/* Image B: identical view, one thing flipped. */
			shot_write("shotB.tga");
			mag16_setbilinear(shot_bilin0);
			shot_done = 2;
		}
	}

	/*
	 * Present. Show what we just drew and hand the engine the buffer least
	 * recently shown -- FRAME169N-1 BPLHPTR writes behind this one, never the
	 * buffer still being scanned out (SAGA latches BPLHPTR at vblank, so with
	 * two buffers a render that outpaces vblank could come back around into
	 * the live one; that was the weapon/world tearing).
	 *
	 * This is the only presentation path there is. The cybergraphics ladder
	 * that used to branch here -- page flip, cached-base copies, LockBitMap,
	 * WritePixelArray, c2p -- is deleted (2026-08-26); see the note at the top
	 * of the file for why a fallback route was worse than none.
	 */
	/* Keep the hardware sprite parked off-screen (see setvideomode). */
	*(volatile UWORD *)0xDFF1D0 = 0xFFFF;
	/*
	 * Re-arm the MODE register too, not just the pointer (2026-08-26).
	 *
	 * We program GFXMODE behind the RTG driver's back and it has no idea the
	 * display is ours. Anything that makes the driver reprogram the mode --
	 * and it does not have to be a screen switch; it happens under ordinary
	 * system activity -- leaves us writing a correct buffer pointer into a
	 * display that is no longer scanning R5G6B5 at 640x360. The picture goes
	 * black and stays black, because setvideomode() wrote GFXMODE ONCE and
	 * nothing writes it again.
	 *
	 * The symptom the owner saw: black for several seconds after a menu
	 * keypress, black by itself after a while, and black for good on the way
	 * into a level. Every measurement run this session missed it because they
	 * all watched the attract demo and never entered a level or worked the
	 * menu -- the 169 route had in fact never been PLAYED before it became
	 * the default today.
	 *
	 * One write-only 16-bit store per presented frame. The register is not
	 * readable, so there is nothing to compare against and no cheaper way to
	 * hold the mode than to keep asserting it.
	 */
	*SAGA_GFXMODE = (unsigned short)((SAGA_MODE_640x360 << 8) | SAGA_FMT_R5G6B5);
	*SAGA_BPLHPTR = (unsigned long)frame169[frame169idx];
	frame169idx = (frame169idx + 1) % FRAME169N;

	/*
	 * Confirm, a few times a minute, that the screen's bitmap is still where
	 * it was. Cybergraphics can move a bitmap under its owner, and if the
	 * screen's moved without us noticing, every third frame would be drawn
	 * into abandoned memory while the driver scanned the new address -- one
	 * live frame and two frozen ones, which is what that failure looks like.
	 * The buffers this code allocated itself cannot move, so only index 0 is
	 * ever asked, and only when the rotation has just come round to it (the
	 * lock has to be paid before the engine draws into it, not after).
	 *
	 * Zero base changes were observed in a 6500-frame run on 2026-08-26 with
	 * this asked every frame, which is why it is no longer asked every frame.
	 */
	/*
	 * duke_fps_hold marks a menu or intro/title frame, not gameplay -- the
	 * one place the expensive lock above is free, because both screens
	 * already throttle themselves (the menu to ~13 fps, the title to a
	 * four-second run). It is also exactly where the owner saw this: title
	 * text flashing and the menu's top blinking, both traced to buffer 0
	 * sitting stale for up to RELOCK169N frames after cybergraphics moves it
	 * -- a gap the 6500-frame gameplay measurement above never has to pay
	 * because nothing there is base-drift-triggering (see the load-bearing
	 * lesson in tasks/handover-resolve-169-cgx-conflict-pr1.md: the exact
	 * same class of bug went unmeasured before because every run watched the
	 * attract demo and never touched the menu). Checking every buffer-0 turn
	 * instead of one in RELOCK169N closes that gap where it is free and
	 * changes nothing where it is not.
	 */
	if (++relock169 >= (duke_fps_hold ? FRAME169N : RELOCK169N)
	 && frame169idx == 0 && sbuf169[0]) {
		UBYTE *nb = NULL;
		ULONG nm = 0;
		APTR h;

		relock169 = 0;
		h = LockBitMapTags(sbuf169[0]->sb_BitMap,
			LBMI_BASEADDRESS, (IPTR)&nb,
			LBMI_BYTESPERROW, (IPTR)&nm,
			TAG_DONE);
		if (h) UnLockBitMap(h);
		if (nb && nm == frame169pitch) {
			if (nb != frame169[0]) {
				frame169[0] = nb;
				/* D3: a base change is a state change, so it gets a line. */
				log169base("relock", 0, nb, (unsigned long)nm,
					(unsigned long)frame169pitch);
				if (((unsigned long)nb & (ALIGN169 - 1)) != frame169resid)
					buildprintf("169buf: screen bitmap moved out of the "
						"rotation's residue class ($%03lx, was $%03lx) -- "
						"the picture can jump again\n",
						(unsigned long)nb & (ALIGN169 - 1), frame169resid);
				/* freshly moved memory holds nothing we drew */
				memset(nb, 0, (size_t)nm * (size_t)yres);
			}
		} else {
			static int badlock;
			if (!badlock) {
				badlock = 1;
				buildprintf("flip: screen bitmap relock refused (base %p, "
					"pitch %ld vs %ld) -- keeping %p\n", (void *)nb,
					(long)nm, (long)frame169pitch, (void *)frame169[0]);
			}
		}
	}

	frame = frame169[frame169idx];
	frame16 = frame;
	frameplace = (intptr_t)frame;
	updatePalette = 0;

	magpoly_beginframe();	/* open the next scene (self-guarding) */
}


//
// setpalette() -- set palette values
//
int setpalette(int start, int num, unsigned char *dapal)
{
	int i;

	(void)start; (void)num; (void)dapal;

	a16_palette_version++;		/* DUKE16: regenerate the RGB565 LUTs lazily */

	if (screen) {
		//static ULONG spal[1 + (256 * 3) + 1];
		ULONG *sp = spal;

		*sp++ = 256 << 16;
		for (i = 0; i < 256; i++) {
#if B_BIG_ENDIAN != 0
			*sp++ = *((ULONG *)&curpalettefaded[i].r);
			*sp++ = *((ULONG *)&curpalettefaded[i].g);
			*sp++ = *((ULONG *)&curpalettefaded[i].b);
#else
			*sp++ = ((ULONG)curpalettefaded[i].r) << 24;
			*sp++ = ((ULONG)curpalettefaded[i].g) << 24;
			*sp++ = ((ULONG)curpalettefaded[i].b) << 24;
#endif
		}
		*sp = 0;

		//LoadRGB32(&screen->ViewPort, spal);
		updatePalette = 1;
	} else {
		unsigned char *pp = ppal;

		for (i = 0; i < 256; i++)
		{
#if B_BIG_ENDIAN != 0
			*pp++ = 0;
			*pp++ = curpalettefaded[i].r;
			*pp++ = curpalettefaded[i].g;
			*pp++ = curpalettefaded[i].b;
#else
			*pp++ = curpalettefaded[i].b;
			*pp++ = curpalettefaded[i].g;
			*pp++ = curpalettefaded[i].r;
			*pp++ = 0;
#endif
		}
	}

	return 0;
}

//
// setgamma
//
int setgamma(float gamma)
{
	(void)gamma;
	return -1;
}


//
//
// ---------------------------------------
//
// Miscellany
//
// ---------------------------------------
//
//


static void updatejoystick(void)
{
	// We use SDL's game controller button order for BUILD:
	//   A, B, X, Y, Back, (Guide), Start, LThumb, RThumb,
	//   LShoulder, RShoulder, DPUp, DPDown, DPLeft, DPRight
	// So we must shuffle the buttons around.
	if (gameport_is_open) {
		// PSX joypad
		if (GetMsg(gameport_mp) != NULL) {
			if ((PSX_CLASS(gameport_ie) == PSX_CLASS_JOYPAD) || (PSX_CLASS(gameport_ie) == PSX_CLASS_WHEEL))
				analog_centered = FALSE;

			if (PSX_CLASS(gameport_ie) != PSX_CLASS_MOUSE) {
				ULONG gameport_curr = ~PSX_BUTTONS(gameport_ie);
				// buttons
				joyb = ((gameport_curr & PSX_CROSS) >> 6) | // A
					   ((gameport_curr & PSX_CIRCLE) >> 4) | // B
					   ((gameport_curr & PSX_SQUARE) >> 5) | // X
					   ((gameport_curr & PSX_TRIANGLE) >> 1) | // Y
					   ((gameport_curr & PSX_SELECT) >> 4) | // Back
					   ((gameport_curr & PSX_START) >> 5) | // Start
					   ((gameport_curr & PSX_L3) >> 2) | // LThumb
					   ((gameport_curr & PSX_R3) >> 2) | // RThumb
					   ((gameport_curr & PSX_L1) << 7) | // LShoulder
					   ((gameport_curr & PSX_R1) << 7) | // RShoulder
					   ((gameport_curr & PSX_UP) >> 1) | // DPUp
					   ((gameport_curr & PSX_DOWN) >> 2) | // DPDown
					   ((gameport_curr & PSX_LEFT) >> 2) | // DPLeft
					   ((gameport_curr & PSX_RIGHT) << 1); // DPRight
				// secondary trigger buttons as axes
				joyaxis[4] = (gameport_curr & PSX_L2) ? 32767 : 0;
				joyaxis[5] = (gameport_curr & PSX_R2) ? 32767 : 0;
			}

			if ((PSX_CLASS(gameport_ie) == PSX_CLASS_ANALOG) || (PSX_CLASS(gameport_ie) == PSX_CLASS_ANALOG2) || (PSX_CLASS(gameport_ie) == PSX_CLASS_ANALOG_MODE2)) {
				int analog_lx = PSX_LEFTX(gameport_ie);
				int analog_ly = PSX_LEFTY(gameport_ie);
				int analog_rx = PSX_RIGHTX(gameport_ie);
				int analog_ry = PSX_RIGHTY(gameport_ie);

				if (!analog_centered) {
					analog_clx = analog_lx;
					analog_cly = analog_ly;
					analog_crx = analog_rx;
					analog_cry = analog_ry;
					analog_centered = TRUE;
				}

				// left analog stick
				joyaxis[0] = (analog_lx - analog_clx) << 8;
				joyaxis[1] = (analog_ly - analog_cly) << 8;
				// right analog stick
				joyaxis[2] = (analog_rx - analog_crx) << 8;
				joyaxis[3] = (analog_ry - analog_cry) << 8;
			}

			gameport_io->io_Command = GPD_READEVENT;
			gameport_io->io_Length = sizeof(struct InputEvent);
			gameport_io->io_Data = &gameport_ie;
			SendIO((struct IORequest *)gameport_io);
		}
	} else if (LowLevelBase) {
		// CD32 gamepad
		ULONG portState;
		portState = ReadJoyPort(1);
		joyb = ((portState & JPF_BUTTON_RED) >> JPB_BUTTON_RED) | // Red - A
			   (((portState & JPF_BUTTON_BLUE) >> JPB_BUTTON_BLUE) << 1) | // Blue - B
			   (((portState & JPF_BUTTON_GREEN) >> JPB_BUTTON_GREEN) << 2) | // Green - X
			   (((portState & JPF_BUTTON_YELLOW) >> JPB_BUTTON_YELLOW) << 3) | // Yellow - Y
			   (((portState & JPF_BUTTON_PLAY) >> JPB_BUTTON_PLAY) << 6) | // Play -> Start
			   (((portState & (JPF_BUTTON_FORWARD|JPF_BUTTON_REVERSE)) >> JPB_BUTTON_REVERSE) << 9) | // Reverse,Forward -> LShoulder,RShoulder
			   (((portState & JPF_JOY_UP) >> JPB_JOY_UP) << 11) | // Up
			   (((portState & JPF_JOY_DOWN) >> JPB_JOY_DOWN) << 12) | // Down
			   (((portState & JPF_JOY_LEFT) >> JPB_JOY_LEFT) << 13) | // Left
			   (((portState & JPF_JOY_RIGHT) >> JPB_JOY_RIGHT) << 14); // Right
	}
}

//
// handleevents() -- process the Amiga IDCMP message queue
//   returns !0 if there was an important event worth checking (like quitting)
//
static int capswaspressed = 0;
int handleevents(void)
{
	int rv=0;
	struct IntuiMessage *imsg;

	//if (!window) return rv;
	if (!window) {
		// probably in multiplayer mode, check for CTRL-C
		void __chkabort(void);
		__chkabort();
		return rv;
	}
	/*
	if (!window) {
		if (SetSignal(0, 0) & SIGBREAKF_CTRL_C) {
			printf("%s CTRL-C\n", __FUNCTION__);
			quitevent = 1;
			return -1;
		} else {
			return 0;
		}
	}
	*/

	if (capswaspressed > 0) {
		capswaspressed--;
		if (capswaspressed <= 0) {
			capswaspressed = 0;
			SetKey(0x3a, 0);
			//buildprintf("%s caps lock release event\n", __FUNCTION__);
		}
	}

	while ((imsg = (struct IntuiMessage *)GetMsg(window->UserPort)))
	{
		switch (imsg->Class)
		{
		case IDCMP_RAWKEY:
			{
				UWORD press = (imsg->Code & IECODE_UP_PREFIX) == 0;
				UWORD code = imsg->Code & ~IECODE_UP_PREFIX;
				UWORD qualifier;
				unsigned char scan;
				int eatosdinput;

				if (code > (int)MAX_KEYCONV)
					break;

				qualifier = imsg->Qualifier;
				scan = keyconv[code];
				eatosdinput = 0;

				// the Caps Lock key only generates one of the key up/down events when pressed
				if (scan == 0x3a) {
					press = 1;
					capswaspressed = 5;
				}

				//OSD_Printf("rawkey %02x qual %04x code %02x press %d scan %x\n", imsg->Code, imsg->Qualifier, code, press, scan);
				// hook in the osd
				if (scan == 0) {
					// Not a key we want, so give it to the OS to handle.
					//continue;
				} else if (scan == OSD_CaptureKey(-1)) {
					if (press) {
						// The character produced by the OSD toggle key needs to be ignored.
						eatosdinput = 1;
						if ((qualifier & IEQUALIFIER_REPEAT) == 0) OSD_ShowDisplay(-1);
					}
					//continue;
				} else if (OSD_HandleKey(scan, press) != 0 && (qualifier & IEQUALIFIER_REPEAT) == 0) {
					SetKey(scan, press);
				}

				if (eatosdinput) {
					eatosdinput = 0;
				} else if (press) {
					int ch = 0;
					if ((qualifier & (IEQUALIFIER_LSHIFT | IEQUALIFIER_RSHIFT /*| IEQUALIFIER_CAPSLOCK*/)) != 0) {
						ch = keyascii_shift[code];
					} else {
						ch = keyascii[code];
					}
					if ((qualifier & IEQUALIFIER_CAPSLOCK) != 0 /*&& isalpha(ch)*/)
					{
						/*
						if (isupper(ch))
							ch = tolower(ch);
						else
							ch = toupper(ch);
						*/
						if (ch >= 'A' && ch <= 'Z')
						{
							// to lowercase
							ch += ('a'-'A');
						}
						else if (ch >= 'a' && ch <= 'z')
						{
							// to uppercase
							ch -= ('a'-'A');
						}
					}
					if (ch && OSD_HandleChar(ch)) {
						if (((keyasciififoend+1)&(KEYFIFOSIZ-1)) != keyasciififoplc) {
							keyasciififo[keyasciififoend] = ch;
							keyasciififoend = ((keyasciififoend+1)&(KEYFIFOSIZ-1));
						}
					}
				}
			}
			break;
		case IDCMP_ACTIVEWINDOW:
			appactive = 1;
			rv=-1;
			break;
		case IDCMP_INACTIVEWINDOW:
			appactive = 0;
			rv=-1;
			break;
		case IDCMP_CLOSEWINDOW:
			quitevent = 1;
			rv=-1;
			break;
		}

		ReplyMsg((struct Message *)imsg);
	}

	updatejoystick();

	sampletimer();
	startwin_idle(NULL);

	//firstcall = 0;

	return rv;
}

#ifdef __libnix__
#if __GNUC__ <= 3
// don't touch ENV:
char *getenv(const char *value) { return NULL; }
// NOTES-3.4.0
int (putchar)(int c) { return fputc(c,stdout); }
// disable the default CTRL-C handler
//void __chkabort(void) {}
// replacement for the bugged ldiv
ldiv_t ldiv(long num, long denom)
{
	ldiv_t r;
	r.quot = num / denom;
	r.rem = num % denom;
	if (num >= 0 && r.rem < 0)
	{
		r.quot++;
		r.rem -= denom;
	}
	return r;
}
#endif
// minimum stack
extern void __stkinit(void);
void * __x = __stkinit;
unsigned long __stack = (100*1024);
#endif
