//-------------------------------------------------------------------------
/*
Copyright (C) 1996, 2003 - 3D Realms Entertainment

This file is part of Duke Nukem 3D version 1.5 - Atomic Edition

Duke Nukem 3D is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.

See the GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.

Original Source: 1996 - Todd Replogle
Prepared for public release: 03/21/2003 - Charlie Wiederhold, 3D Realms
Modifications for JonoF's port by Jonathon Fowler (jf@jonof.id.au)
*/
//-------------------------------------------------------------------------

#include "duke3d.h"

#include "scriplib.h"
#include "mathutil.h"
#include "mouse.h"

#include "osd.h"
#include "osdcmds.h"
#include "grpscan.h"

#include "util_lib.h"


#define TIMERUPDATESIZ 32

int cameradist = 0, cameraclock = 0;
int sbarscale = 65536;
unsigned char playerswhenstarted;
char qe;

static int32 CommandSetup = 0;
static int32 CommandSoundToggleOff = 0;
static int32 CommandMusicToggleOff = 0;
static char const *CommandMap = NULL;
static char const *CommandName = NULL;
int32 CommandWeaponChoice = 0;
static struct strllist {
    struct strllist *next;
    char *str;
} *CommandPaths = NULL, *CommandGrps = NULL;
static int CommandFakeMulti = 0;

char duke3dgrp[BMAX_PATH+1] = "duke3d.grp";
char defaultconfilename[BMAX_PATH] = "game.con";
char const *confilename = defaultconfilename;

char boardfilename[BMAX_PATH] = {0};
unsigned char waterpal[768], slimepal[768], titlepal[768], drealms[768], endingpal[768];
char firstdemofile[80] = { '\0' };

static int netparam = 0;    // Index into argv of the first -net argument
static int endnetparam = 0; // Index into argv following the final -net parameter.
static int netsuccess = 0;  // Outcome of calling initmultiplayersparms().
#ifdef __AMIGA__
int CachePrintMode = 0;
#endif

//-------------------------------------------------------------------------
//
// dukeprof -- where does a frame actually go?
//
// The demo benchmark below measures a whole frame and splits it three ways
// (world / hud / present). That was enough to establish that the world phase
// is 15.6 ms of a 21.1 ms frame, and not enough to do anything about it:
// wall pixels are a measured 5.2 ms of that 15.6, floors and sprites an
// estimated 1.8, and the remaining ~8.6 ms had never been attributed to
// anything. This splits the frame far enough down to act on.
//
// THE INSTRUMENT. Phases here are read with the 68080's Clock Cycle Counter
// (control register $809, `movec ccc,Dn`) rather than getusecticks(), for one
// reason: cost. getusecticks() on this port is a GetSysTime() call into
// timer.device, which is far too expensive to put around a function called a
// few hundred times a frame -- instrumenting wallscan() with it would measure
// the instrument. A CCC read is a couple of cycles.
//
// Measured on this machine (cccprobe/, three runs, results in
// tasks/handover-duke-profile.md), because none of it is safe to assume:
//   - CCC is readable in user mode and does not trap.
//   - It advances 101,349,491 ticks per Delay(50), i.e. 1 tick = 1 CPU clock
//     at 101.35 MHz. Calibrated against Delay(), which runs off the vblank
//     timer -- an independent clock. Timing a clock with itself is circular.
//   - A full ENTER/LEAVE bracket costs 24.4 cycles, so ~500 regions a frame
//     costs 0.12 ms of 21.1 ms. The report prints this correction rather than
//     hiding it.
//   - IEP1 ($80A) + IEP3 ($00C) is a COMPLETE instruction count: against a
//     loop of exactly 6,000,000 instructions they returned 6,007,767.
//
// WHAT IS NOT AVAILABLE, which changes the plan. The obvious way to ask "is
// this phase cache-bound" is DCH/DCM ($80E/$80F), the data cache hit and miss
// counters. On this core they read a constant zero and do not move for a
// workload that misses on every access -- as do IEP2, BPC, BPW and the whole
// stall-counter block. Only CCC, IEP1 and IEP3 are live (cccprobe2). So a
// phase cannot be shown to be cache-bound directly. What replaces it is IPC:
// instructions retired per cycle, on a core that dual-issues. A phase running
// at IPC 0.3 is stalled on something; a phase at IPC 1.5 is not. That is
// weaker evidence than a miss count and is labelled as such in the report.
//
// EXCLUSIVE ACCOUNTING. The phases nest -- parascan() calls wallscan(),
// drawalls() calls both -- so each region subtracts the time its children
// claimed. Every figure printed is exclusive: the sum is the whole, with no
// double counting.
//
// PER-FRAME 32-BIT, TOTALS 64-BIT. A phase cannot exceed a frame, and a frame
// is ~2.1M cycles, so the hot accumulators are 32-bit adds. They are folded
// into 64-bit totals once per frame, where 32 bits would overflow after about
// 40 seconds of demo.
//
//-------------------------------------------------------------------------

// -DDUKEPROF_OFF builds an otherwise identical binary with the instrument
// compiled out. That is how the profiler's own cost is established: not from
// the arithmetic in the report, which can only account for brackets it knows
// about, but by running the same demo on both binaries and comparing fps.
#if defined(DUKEPROF_OFF)
#define DUKEPROF 0
#else
#define DUKEPROF 1      // this repo builds only for the Apollo Vampire 68080
#endif

#if DUKEPROF

// MOVEC Rc,Rn is 0x4E7A. The extension word is: bit 15 = 0 for a data
// register, bits 14-12 the register number, bits 11-0 the control register.
// gas does not know Apollo's control register names, so the words go in raw --
// which hardcodes d0, so the destination is pinned to d0 with a local register
// variable. Without the pin the allocator is free to read the counter into d0
// and then use whatever register it thinks the asm wrote to.
#define DUKEPROF_RDSPR(name, extword)                                   \
    static inline unsigned int name(void)                               \
    {                                                                   \
        register unsigned int _r __asm__("d0");                         \
        __asm__ __volatile__(".word 0x4e7a," #extword                   \
                             : "=d"(_r) : : "memory");                  \
        return _r;                                                      \
    }

DUKEPROF_RDSPR(dukeprof_ccc,  0x0809)   // Clock Cycle Counter
DUKEPROF_RDSPR(dukeprof_iep1, 0x080a)   // Instructions Executed Pipe 1
DUKEPROF_RDSPR(dukeprof_iep3, 0x000c)   // Instructions Executed Pipe 3

// Slot numbering is shared with engine/src/engine.c, which cannot see this
// header. DUKEPROF_VERSION is checked at report time so that adding a slot
// here without updating engine.c is reported rather than silently mixing two
// different phases into one column.
#define DUKEPROF_VERSION 3

enum {
    // --- inside the engine (engine/src/engine.c) ---
    PROF_SCANSECT = 0,  // scansector(): visibility, portal flood, sector traversal
    PROF_BUNCHSORT,     // drawrooms(): bunchfront() depth ordering of wall bunches
    PROF_WALLSETUP,     // wallmost()/owallmost()/prepwall(): per-wall setup
    PROF_WALLSPAN,      // wallscan(): solid wall pixels (vlineasm4)
    PROF_FLATSPAN,      // ceilscan()+florscan(): flat floor/ceiling pixels
    PROF_SLOPESPAN,     // grouscan(): sloped floor/ceiling pixels
    PROF_PARASPAN,      // parascan(): parallaxed sky
    PROF_MASKSPAN,      // maskwallscan()+transmaskwallscan(): masked/see-through walls
    PROF_DRAWALLS,      // drawalls() remainder: the per-wall clipping logic
    PROF_DRAWROOMS,     // drawrooms() remainder: setup, umost/dmost init
    PROF_SPRITEDRAW,    // drawmasks() remainder: sprite sort and rasterisation
    PROF_BLIT,          // showframe(): the frame buffer reaching the screen
    // --- in the game (this file) ---
    PROF_ANIMSPR,       // animatesprites(): per-sprite picnum/shade fixups
    PROF_WORLD,         // displayrooms() remainder: interpolation, camera, se40code
    PROF_HUD,           // displayrest(): status bar, weapon, tinting, menus overlay
    PROF_PRESENT,       // nextpage() minus the blit: permfifo overlays, OSD_Draw,
                        //   faketimerhandler, agecache
    PROF_MOVE,          // domovethings(): game logic, one or more per rendered frame
    PROF_DEMOREAD,      // kdfread(): pulling the demo sync buffer off disk
    PROF_EVENTS,        // handleevents()+getpackets()
    PROF_MENUS,         // menus()+operatefta()+nonsharedkeys()
    PROF_CALIB,         // scratch slot for the bracket-cost calibration only
    // S2 (plan D10): appended at the END, not inserted among the engine-side
    // slots above -- inserting would renumber everything after it and break
    // any log/tooling that assumes the old numbering.
    PROF_SPANIR,        // mag16_ir_drain(): the S2 span IR drain/emitter (engine/src/engine.c drawrooms, mag16.c barrier)
    PROF_N
};

// engine.c carries tentative definitions of the same arrays (it has to, or
// the map editor cannot link) and hardcodes their length as DUKEPROF_SLOTS.
// Two common symbols of different sizes merge silently to the larger one, so
// nothing would fail at link time; the engine would simply write past the end
// of what this file thinks it owns. Fail the build instead.
// -std=c99, so no _Static_assert.
typedef char dukeprof_slotcount_matches_engine[(PROF_N == 22) ? 1 : -1];

// Pixel counting is a separate build (-DDUKEPROF_PIXELS=1), not a runtime
// switch. Counting wall pixels means an extra pass over each span's columns,
// which lands inside the very phase being timed; ~0.1 ms of a 18.6 ms frame is
// small but it is not nothing, and a profile should not quietly include the
// cost of profiling. So: timings come from the normal build, pixel counts come
// from a build that is allowed to be slightly slower. The counts are a
// property of the demo, not of the build, so the two compose.
#ifndef DUKEPROF_PIXELS
#define DUKEPROF_PIXELS 0
#endif

// Per-frame, 32-bit, reset every frame. Non-static: engine.c writes these.
unsigned int dukeprof_cyc[PROF_N];
unsigned int dukeprof_px[PROF_N];
unsigned int dukeprof_w4[PROF_N];   // of those, drawn by the 4-wide path
unsigned int dukeprof_ins[PROF_N];
unsigned int dukeprof_cnt[PROF_N];
// Time and instructions claimed by regions nested inside the one now open.
unsigned int dukeprof_childcyc;
unsigned int dukeprof_childins;
// Set by engine.c to its own copy of DUKEPROF_VERSION, so a stale engine
// object -- or one built without the hooks at all -- is visible in the report
// instead of showing up as four phases that are mysteriously zero.
int dukeprof_engine_version = 0;

struct dukeprof_scope {
    unsigned int t0, i0, savec, savei;
    int id;
};

static inline void dukeprof_open(struct dukeprof_scope *s, int id)
{
    s->id = id;
    s->savec = dukeprof_childcyc;
    s->savei = dukeprof_childins;
    dukeprof_childcyc = 0;
    dukeprof_childins = 0;
    s->i0 = dukeprof_iep1() + dukeprof_iep3();
    s->t0 = dukeprof_ccc();
}

static inline void dukeprof_close(struct dukeprof_scope *s)
{
    unsigned int dc = dukeprof_ccc() - s->t0;
    unsigned int di = dukeprof_iep1() + dukeprof_iep3() - s->i0;

    // Exclusive: what this region spent that its children did not.
    dukeprof_cyc[s->id] += dc - dukeprof_childcyc;
    dukeprof_ins[s->id] += di - dukeprof_childins;
    dukeprof_cnt[s->id]++;

    // Hand the parent this region's gross cost to subtract in turn.
    dukeprof_childcyc = s->savec + dc;
    dukeprof_childins = s->savei + di;
}

// cleanup(): the region closes on every exit from the enclosing block,
// including early returns. Bracketing a function whose returns are spread
// over 700 lines (animatesprites) any other way is an invitation to miss one,
// and a missed close corrupts the parent's accounting rather than its own.
#define DUKEPROF_REGION(id)                                             \
    struct dukeprof_scope _dukeprof_s                                   \
        __attribute__((cleanup(dukeprof_close)));                       \
    dukeprof_open(&_dukeprof_s, (id))

#else
#define DUKEPROF_REGION(id) do {} while (0)
#endif

void setstatusbarscale(int sc)
{
    sbarscale = (sc << 16) / 8;
}

void statusbarsprite(int x, int y, int z, short a, short picnum, signed char dashade,
    unsigned char dapalnum, unsigned char dastat, int cx1, int cy1, int cx2, int cy2)
{
    int sx, sy, sc;

    if (ud.screen_size == 4) sx = x * sbarscale;
    else sx = (160l<<16) - (160l - x) * sbarscale;

    sy = (200l<<16) - (200l - y) * sbarscale;
    sc = mulscale16(z, sbarscale);

    rotatesprite(sx,sy,sc,a,picnum,dashade,dapalnum,dastat,cx1,cy1,cx2,cy2);
}

void fragbarsprite(int x, int y, int z, short a, short picnum, signed char dashade,
    unsigned char dapalnum, unsigned char dastat, int cx1, int cy1, int cx2, int cy2)
{
    int sx, sy, sc;

    sx = (160l<<16) - (160l - x) * sbarscale;
    sy = y * sbarscale;
    sc = mulscale16(z, sbarscale);

    rotatesprite(sx,sy,sc,a,picnum,dashade,dapalnum,dastat,cx1,cy1,cx2,cy2);
}

void patchstatusbar(int x1, int y1, int x2, int y2)
{
    int ty;
    int clx1,cly1,clx2,cly2,clofx,clofy;
    int barw;

    ty = tilesizy[BOTTOMSTATUSBAR];

    if (x1 == 0 && y1 == 0 && x2 == 320 && y2 == 200)
    {
        clofx = clofy = 0;
        clx1 = cly1 = 0;
        clx2 = xdim; cly2 = ydim;
    }
    else
    {
        barw = scale(320<<16, ydim * sbarscale, 200*pixelaspect);
        clofx = ((xdim<<16) - barw)>>1;
        clofy = (ydim<<16) - scale(200<<16, ydim * sbarscale, 200<<16) + 32768;
        clx1 = scale(x1<<16, ydim * sbarscale, 200*pixelaspect);
        cly1 = scale(y1<<16, ydim * sbarscale, 200<<16);
        clx2 = scale(x2<<16, ydim * sbarscale, 200*pixelaspect);
        cly2 = scale(y2<<16, ydim * sbarscale, 200<<16);
        clx1 = (clx1 + clofx)>>16;
        cly1 = (cly1 + clofy)>>16;
        clx2 = (clx2 + clofx)>>16;
        cly2 = (cly2 + clofy)>>16;
    }

    /*
     * Reverted to opaque (2026-08-22): at ud.screen_size >= 8 the 3D view
     * window's y2 is shrunk by exactly tilesizy[BOTTOMSTATUSBAR]
     * (premap.c:926) -- the world is never rendered under this bar at all,
     * so masked transparency here can only ever reveal an empty
     * framebuffer (black), not the game view. Back to opaque until the
     * view window itself is extended underneath the bar, a separate and
     * larger change.
     */
    statusbarsprite(0,200-ty,65536,0,BOTTOMSTATUSBAR,4,0,
                 10+16+64+128,clx1,cly1,clx2-1,cly2-1);
}

int recfilep,totalreccnt;
char debug_on = 0,actor_tog = 0,*rtsptr,memorycheckoveride=0;



extern int32 numlumps;

FILE *frecfilep = (FILE *)NULL;
void pitch_test( void );

unsigned char restorepalette,screencapt,nomorelogohack;
int sendmessagecommand = -1;
/*
 * One-shot handoff from the title to playback(). The front-end menu normally
 * lives on top of an initialized attract demo; this flag replaces the old
 * implicit "a character is still queued" signal without taking playback's
 * broken no-demo fallback.
 */
static int intro_menu_pending;

static char const *duke3ddef = "duke3d.def";

//task *TimerPtr=NULL;

extern int lastvisinc;

void setgamepalette(struct player_struct *player, unsigned char *pal, int set)
{
    if (player != &ps[screenpeek]) {
        // another head
        player->palette = pal;
        return;
    }

    if (!POLYMOST_RENDERMODE_POLYGL()) {
        // 8-bit mode
        setbrightness(ud.brightness>>2, pal, set);
        //pub = pus = NUMPAGES;
    }
    player->palette = pal;
}

int gametext(int x,int y,const char *t,signed char s,short dabits)
{
    short ac,newx;
    char centre;
    const char *oldt;

    centre = ( x == (320>>1) );

    /*
     * Centred lines are dialog lines -- the shareware notice, the Y/N prompts,
     * the credits, the save-game messages -- and none of them measures the
     * result. Route them through the intro's face (src/introui.c) so all of
     * those screens get the resolution's own type, while every call that DOES
     * measure glyph widths (the keys list, the save list, the column tables)
     * stays on the tile font untouched.
     */
    if (centre && intro_ready())
        return intro_dialog(y, t, s != 0);

    newx = 0;
    oldt = t;

    if(centre)
    {
        while(*t)
        {
            if(*t == 32) {newx+=5;t++;continue;}
            else ac = *t - '!' + STARTALPHANUM;

            if( ac < STARTALPHANUM || ac > ENDALPHANUM ) break;

            if(*t >= '0' && *t <= '9')
                newx += 8;
            else newx += tilesizx[ac];
            t++;
        }

        t = oldt;
        x = (320>>1)-(newx>>1);
    }

    while(*t)
    {
        if(*t == 32) {x+=5;t++;continue;}
        else ac = *t - '!' + STARTALPHANUM;

        if( ac < STARTALPHANUM || ac > ENDALPHANUM )
            break;

        rotatesprite(x<<16,y<<16,65536L,0,ac,s,0,dabits,0,0,xdim-1,ydim-1);

        if(*t >= '0' && *t <= '9')
            x += 8;
        else x += tilesizx[ac];

        t++;
    }

    return (x);
}

int gametextpal(int x,int y,const char *t,signed char s,unsigned char p)
{
    short ac,newx;
    char centre;
    const char *oldt;

    centre = ( x == (320>>1) );
    newx = 0;
    oldt = t;

    if(centre)
    {
        while(*t)
        {
            if(*t == 32) {newx+=5;t++;continue;}
            else ac = *t - '!' + STARTALPHANUM;

            if( ac < STARTALPHANUM || ac > ENDALPHANUM ) break;

            if(*t >= '0' && *t <= '9')
                newx += 8;
            else newx += tilesizx[ac];
            t++;
        }

        t = oldt;
        x = (320>>1)-(newx>>1);
    }

    while(*t)
    {
        if(*t == 32) {x+=5;t++;continue;}
        else ac = *t - '!' + STARTALPHANUM;

        if( ac < STARTALPHANUM || ac > ENDALPHANUM )
            break;

        rotatesprite(x<<16,y<<16,65536L,0,ac,s,p,2+8+16,0,0,xdim-1,ydim-1);
        if(*t >= '0' && *t <= '9')
            x += 8;
        else x += tilesizx[ac];

        t++;
    }

    return (x);
}

int gametextpart(int x,int y,const char *t,signed char s,short p)
{
    short ac,newx, cnt;
    char centre;
    const char *oldt;

    centre = ( x == (320>>1) );
    newx = 0;
    oldt = t;
    cnt = 0;

    if(centre)
    {
        while(*t)
        {
            if(cnt == p) break;

            if(*t == 32) {newx+=5;t++;continue;}
            else ac = *t - '!' + STARTALPHANUM;

            if( ac < STARTALPHANUM || ac > ENDALPHANUM ) break;

            newx += tilesizx[ac];
            t++;
            cnt++;

        }

        t = oldt;
        x = (320>>1)-(newx>>1);
    }

    cnt = 0;
    while(*t)
    {
        if(*t == 32) {x+=5;t++;continue;}
        else ac = *t - '!' + STARTALPHANUM;

        if( ac < STARTALPHANUM || ac > ENDALPHANUM ) break;

        if(cnt == p)
        {
            rotatesprite(x<<16,y<<16,65536L,0,ac,s,1,2+8+16,0,0,xdim-1,ydim-1);
            break;
        }
        else
            rotatesprite(x<<16,y<<16,65536L,0,ac,s,0,2+8+16,0,0,xdim-1,ydim-1);

        x += tilesizx[ac];

        t++;
        cnt++;
    }

    return (x);
}

#define MINITEXT_SBAR 0x0100
#define MINITEXT_FBAR 0x0200

int minitext(int x,int y,const char *t,unsigned char p,short sb)
{
    short ac,dastat;
    char ch;

    dastat = sb & 255;

    while(*t)
    {
        ch = Btoupper(*t);
        if(ch == 32) {x+=5;t++;continue;}
        else ac = ch - '!' + MINIFONT;

        if (sb & MINITEXT_SBAR) statusbarsprite(x,y,65536L,0,ac,0,p,dastat,0,0,xdim-1,ydim-1);
        else if (sb & MINITEXT_FBAR) fragbarsprite(x,y,65536L,0,ac,0,p,dastat,0,0,xdim-1,ydim-1);
        else rotatesprite(x<<16,y<<16,65536L,0,ac,0,p,dastat,0,0,xdim-1,ydim-1);
        x += 4; // tilesizx[ac]+1;

        t++;
    }
    return (x);
}

/* Pixel width minitext() will occupy, in its own 320-wide space. Same walk,
   same advances -- so a right-aligned caller cannot drift out of step with
   the drawing code. */
int minitextwidth(const char *t)
{
    int w = 0;

    while (*t) w += (*t++ == 32) ? 5 : 4;
    return w;
}

int minitextshade(int x,int y,const char *t,signed char s,unsigned char p,short sb)
{
    short ac,dastat;
    char ch;

    dastat = sb & 255;

    while(*t)
    {
        ch = Btoupper(*t);
        if(ch == 32) {x+=5;t++;continue;}
        else ac = ch - '!' + MINIFONT;

        if (sb & MINITEXT_SBAR) statusbarsprite(x,y,65536L,0,ac,s,p,dastat,0,0,xdim-1,ydim-1);
        else if (sb & MINITEXT_FBAR) fragbarsprite(x,y,65536L,0,ac,s,p,dastat,0,0,xdim-1,ydim-1);
        else rotatesprite(x<<16,y<<16,65536L,0,ac,s,p,dastat,0,0,xdim-1,ydim-1);
        x += 4; // tilesizx[ac]+1;

        t++;
    }
    return (x);
}

void gamenumber(int x,int y,int n,signed char s)
{
    char b[10];
    //ltoa(n,b,10);
    Bsnprintf(b,10,"%d",n);
    gametext(x,y,b,s,2+8+16);
}


char recbuf[80];
void allowtimetocorrecterrorswhenquitting(void)
{
    int i, j, oldtotalclock;

    ready2send = 0;

    for(j=0;j<8;j++)
    {
        oldtotalclock = totalclock;

        while (totalclock < oldtotalclock+TICSPERFRAME) {
            handleevents();
            getpackets();
        }

        if(KB_KeyPressed(sc_Escape)) return;

        packbuf[0] = 127;
        for(i=connecthead;i>=0;i=connectpoint2[i])
        {
            if (i != myconnectindex) sendpacket(i,packbuf,1);
            if ((!networkmode) && (myconnectindex != connecthead)) break; //slaves in M/S mode only send to master
        }
     }
}

#define MAXUSERQUOTES 4
int quotebot, quotebotgoal;
short user_quote_time[MAXUSERQUOTES];
char user_quote[MAXUSERQUOTES][128];
// char typebuflen,typebuf[41];

void adduserquote(char *daquote)
{
    int i;

    for(i=MAXUSERQUOTES-1;i>0;i--)
    {
        strcpy(user_quote[i],user_quote[i-1]);
        user_quote_time[i] = user_quote_time[i-1];
    }
    strcpy(user_quote[0],daquote);
#ifdef __AMIGA__
    OSD_Printf("%s\n", daquote);
#else
    buildprintf("%s\n", daquote);
#endif
    user_quote_time[0] = 180;
    pub = NUMPAGES;
}


void getpackets(void)
{
    int i, j, k, l;
    int other, packbufleng;
    input *osyn, *nsyn;

    sampletimer();

    // only dispatch commands here when not in a game
    if( !(ps[myconnectindex].gm&MODE_GAME) ) { OSD_DispatchQueued(); }

    if (numplayers < 2) return;
    while ((packbufleng = getpacket(&other,packbuf)) > 0)
    {
        switch(packbuf[0])
        {
            case 126:
                         //Slaves in M/S mode only send to master
                         //Master re-transmits message to all others
                     if ((!networkmode) && (myconnectindex == connecthead))
                         for(i=connectpoint2[connecthead];i>=0;i=connectpoint2[i])
                             if (i != other) sendpacket(i,packbuf,packbufleng);

                multiflag = 2;
                multiwhat = 0;
                multiwho = packbuf[2]; //other: need to send in m/s mode because of possible re-transmit
                multipos = packbuf[1];
                loadplayer( multipos );
                multiflag = 0;
                break;
            case 0:  //[0] (receive master sync buffer)
                j = 1;

                if ((movefifoend[other]&(TIMERUPDATESIZ-1)) == 0)
                    for(i=connectpoint2[connecthead];i>=0;i=connectpoint2[i])
                    {
                        if (playerquitflag[i] == 0) continue;
                        if (i == myconnectindex)
                            otherminlag = (int)((signed char)packbuf[j]);
                        j++;
                    }

                osyn = (input *)&inputfifo[(movefifoend[connecthead]-1)&(MOVEFIFOSIZ-1)][0];
                nsyn = (input *)&inputfifo[(movefifoend[connecthead])&(MOVEFIFOSIZ-1)][0];

                k = j;
                for(i=connecthead;i>=0;i=connectpoint2[i])
                    j += playerquitflag[i];
                for(i=connecthead;i>=0;i=connectpoint2[i])
                {
                    if (playerquitflag[i] == 0) continue;

                    l = packbuf[k++];
                    if (i == myconnectindex)
                        { j += ((l&1)<<1)+(l&2)+((l&4)>>2)+((l&8)>>3)+((l&16)>>4)+((l&32)>>5)+((l&64)>>6)+((l&128)>>7); continue; }

                    copybufbyte(&osyn[i],&nsyn[i],sizeof(input));
                    if (l&1)   nsyn[i].fvel = packbuf[j]+((short)packbuf[j+1]<<8), j += 2;
                    if (l&2)   nsyn[i].svel = packbuf[j]+((short)packbuf[j+1]<<8), j += 2;
                    if (l&4)   nsyn[i].avel = (signed char)packbuf[j++];
                    if (l&8)   nsyn[i].bits = ((nsyn[i].bits&0xffffff00)|((int)packbuf[j++]));
                    if (l&16)  nsyn[i].bits = ((nsyn[i].bits&0xffff00ff)|((int)packbuf[j++])<<8);
                    if (l&32)  nsyn[i].bits = ((nsyn[i].bits&0xff00ffff)|((int)packbuf[j++])<<16);
                    if (l&64)  nsyn[i].bits = ((nsyn[i].bits&0x00ffffff)|((int)packbuf[j++])<<24);
                    if (l&128) nsyn[i].horz = (signed char)packbuf[j++];

                    if (nsyn[i].bits&(1<<26)) playerquitflag[i] = 0;
                    movefifoend[i]++;
                }

                while (j != packbufleng)
                {
                    for(i=connecthead;i>=0;i=connectpoint2[i])
                        if(i != myconnectindex)
                    {
                        syncval[i][syncvalhead[i]&(MOVEFIFOSIZ-1)] = packbuf[j];
                        syncvalhead[i]++;
                    }
                    j++;
                }

                for(i=connecthead;i>=0;i=connectpoint2[i])
                    if (i != myconnectindex)
                        for(j=1;j<movesperpacket;j++)
                        {
                            copybufbyte(&nsyn[i],&inputfifo[movefifoend[i]&(MOVEFIFOSIZ-1)][i],sizeof(input));
                            movefifoend[i]++;
                        }

                 movefifosendplc += movesperpacket;

                break;
            case 1:  //[1] (receive slave sync buffer)
                j = 2; k = packbuf[1];

                osyn = (input *)&inputfifo[(movefifoend[other]-1)&(MOVEFIFOSIZ-1)][0];
                nsyn = (input *)&inputfifo[(movefifoend[other])&(MOVEFIFOSIZ-1)][0];

                copybufbyte(&osyn[other],&nsyn[other],sizeof(input));
                if (k&1)   nsyn[other].fvel = packbuf[j]+((short)packbuf[j+1]<<8), j += 2;
                if (k&2)   nsyn[other].svel = packbuf[j]+((short)packbuf[j+1]<<8), j += 2;
                if (k&4)   nsyn[other].avel = (signed char)packbuf[j++];
                if (k&8)   nsyn[other].bits = ((nsyn[other].bits&0xffffff00)|((int)packbuf[j++]));
                if (k&16)  nsyn[other].bits = ((nsyn[other].bits&0xffff00ff)|((int)packbuf[j++])<<8);
                if (k&32)  nsyn[other].bits = ((nsyn[other].bits&0xff00ffff)|((int)packbuf[j++])<<16);
                if (k&64)  nsyn[other].bits = ((nsyn[other].bits&0x00ffffff)|((int)packbuf[j++])<<24);
                if (k&128) nsyn[other].horz = (signed char)packbuf[j++];
                movefifoend[other]++;

                while (j != packbufleng)
                {
                    syncval[other][syncvalhead[other]&(MOVEFIFOSIZ-1)] = packbuf[j++];
                    syncvalhead[other]++;
                }

                for(i=1;i<movesperpacket;i++)
                {
                    copybufbyte(&nsyn[other],&inputfifo[movefifoend[other]&(MOVEFIFOSIZ-1)][other],sizeof(input));
                    movefifoend[other]++;
                }

                break;

            case 4:
                   //slaves in M/S mode only send to master
                if ((!networkmode) && (myconnectindex == connecthead))
                {
                   if (packbuf[1] == 255)
                   {
                         //Master re-transmits message to all others
                      for(i=connectpoint2[connecthead];i>=0;i=connectpoint2[i])
                         if (i != other)
                            sendpacket(i,packbuf,packbufleng);
                   }
                   else if (((int)packbuf[1]) != myconnectindex)
                   {
                         //Master re-transmits message not intended for master
                      sendpacket((int)packbuf[1],packbuf,packbufleng);
                      break;
                   }
                }

                i = sizeof(recbuf)-1;
                i = max(0, min(i, packbufleng-2));
                memcpy(recbuf, (char*)packbuf + 2, i);
                recbuf[i] = 0;

                adduserquote(recbuf);
                sound(EXITMENUSOUND);

                pus = NUMPAGES;
                pub = NUMPAGES;

                break;

            case 5:
                         //Slaves in M/S mode only send to master
                         //Master re-transmits message to all others
                     if ((!networkmode) && (myconnectindex == connecthead))
                         for(i=connectpoint2[connecthead];i>=0;i=connectpoint2[i])
                             if (i != other) sendpacket(i,packbuf,packbufleng);

                ud.m_level_number = ud.level_number = packbuf[1];
                ud.m_volume_number = ud.volume_number = packbuf[2];
                ud.m_player_skill = ud.player_skill = packbuf[3];
                ud.m_monsters_off = ud.monsters_off = packbuf[4];
                ud.m_respawn_monsters = ud.respawn_monsters = packbuf[5];
                ud.m_respawn_items = ud.respawn_items = packbuf[6];
                ud.m_respawn_inventory = ud.respawn_inventory = packbuf[7];
                ud.m_coop = packbuf[8];
                ud.m_marker = ud.marker = packbuf[9];
                ud.m_ffire = ud.ffire = packbuf[10];

                for(i=connecthead;i>=0;i=connectpoint2[i])
                {
                    resetweapons(i);
                    resetinventory(i);
                }

                newgame(ud.volume_number,ud.level_number,ud.player_skill);
                ud.coop = ud.m_coop;

                if (enterlevel(MODE_GAME)) backtomenu();

                break;
            case 6:
                    //slaves in M/S mode only send to master
                    //Master re-transmits message to all others
                if ((!networkmode) && (myconnectindex == connecthead))
                    for(i=connectpoint2[connecthead];i>=0;i=connectpoint2[i])
                        if (i != other) sendpacket(i,packbuf,packbufleng);


                if (other != packbuf[1])
                    debugprintf("getpackets: player %d announcement with mismatched index %d.\n",
                        other, packbuf[1]);

                if (packbuf[2] != BYTEVERSION)
                    gameexit("\nYou cannot play Duke with different versions.");

                for (i=3,j=0; packbuf[i] && i<packbufleng; i++)
                    if (j < (int)sizeof(ud.user_name[0])-1)
                        ud.user_name[other][j++] = packbuf[i];
                ud.user_name[other][j] = 0;
                i++;

                if (packbufleng-i < 10+3)
                {
                    debugprintf("getpackets: player %d announcement is too short.\n", other);
                    break;
                }

                //This used to be Duke packet #9... now concatenated with Duke packet #6
                for (j=0;j<10;j++,i++) ud.wchoice[other][j] = packbuf[i];

                ps[other].aim_mode = packbuf[i++];
                ps[other].auto_aim = packbuf[i++];
                ps[other].weaponswitch = packbuf[i++];

                break;
            case 7:
                         //slaves in M/S mode only send to master
                         //Master re-transmits message to all others
                     if ((!networkmode) && (myconnectindex == connecthead))
                         for(i=connectpoint2[connecthead];i>=0;i=connectpoint2[i])
                             if (i != other) sendpacket(i,packbuf,packbufleng);

                if(numlumps == 0) break;

                if (SoundToggle == 0 || ud.lockout == 1 || FXDevice < 0 )
                    break;
                rtsptr = (char *)RTS_GetSound(packbuf[1]-1);
                FX_PlayAuto3D(rtsptr,RTS_SoundLength(packbuf[1]-1),0,0,0,255,-packbuf[1]);
                rtsplaying = 7;
                break;
            case 8:
                         //Slaves in M/S mode only send to master
                         //Master re-transmits message to all others
                     if ((!networkmode) && (myconnectindex == connecthead))
                         for(i=connectpoint2[connecthead];i>=0;i=connectpoint2[i])
                             if (i != other) sendpacket(i,packbuf,packbufleng);

                ud.m_level_number = ud.level_number = packbuf[1];
                ud.m_volume_number = ud.volume_number = packbuf[2];
                ud.m_player_skill = ud.player_skill = packbuf[3];
                ud.m_monsters_off = ud.monsters_off = packbuf[4];
                ud.m_respawn_monsters = ud.respawn_monsters = packbuf[5];
                ud.m_respawn_items = ud.respawn_items = packbuf[6];
                ud.m_respawn_inventory = ud.respawn_inventory = packbuf[7];
                ud.m_coop = ud.coop = packbuf[8];
                ud.m_marker = ud.marker = packbuf[9];
                ud.m_ffire = ud.ffire = packbuf[10];

                l = sizeof(boardfilename)-1;
                l = min(l, packbufleng-11);
                copybufbyte(packbuf+10,boardfilename,l);
                boardfilename[l] = 0;

                for(i=connecthead;i>=0;i=connectpoint2[i])
                {
                    resetweapons(i);
                    resetinventory(i);
                }

                newgame(ud.volume_number,ud.level_number,ud.player_skill);
                if (enterlevel(MODE_GAME)) backtomenu();
                break;

            case 16:
                movefifoend[other] = movefifoplc = movefifosendplc = fakemovefifoplc = 0;
                syncvalhead[other] = syncvaltottail = 0L;
                // fall through
            case 17:
                j = 1;

                if ((movefifoend[other]&(TIMERUPDATESIZ-1)) == 0)
                    if (other == connecthead)
                        for(i=connectpoint2[connecthead];i>=0;i=connectpoint2[i])
                        {
                            if (i == myconnectindex)
                                otherminlag = (int)((signed char)packbuf[j]);
                            j++;
                        }

                osyn = (input *)&inputfifo[(movefifoend[other]-1)&(MOVEFIFOSIZ-1)][0];
                nsyn = (input *)&inputfifo[(movefifoend[other])&(MOVEFIFOSIZ-1)][0];

                copybufbyte(&osyn[other],&nsyn[other],sizeof(input));
                k = packbuf[j++];
                if (k&1)   nsyn[other].fvel = packbuf[j]+((short)packbuf[j+1]<<8), j += 2;
                if (k&2)   nsyn[other].svel = packbuf[j]+((short)packbuf[j+1]<<8), j += 2;
                if (k&4)   nsyn[other].avel = (signed char)packbuf[j++];
                if (k&8)   nsyn[other].bits = ((nsyn[other].bits&0xffffff00)|((int)packbuf[j++]));
                if (k&16)  nsyn[other].bits = ((nsyn[other].bits&0xffff00ff)|((int)packbuf[j++])<<8);
                if (k&32)  nsyn[other].bits = ((nsyn[other].bits&0xff00ffff)|((int)packbuf[j++])<<16);
                if (k&64)  nsyn[other].bits = ((nsyn[other].bits&0x00ffffff)|((int)packbuf[j++])<<24);
                if (k&128) nsyn[other].horz = (signed char)packbuf[j++];
                movefifoend[other]++;

                for(i=1;i<movesperpacket;i++)
                {
                    copybufbyte(&nsyn[other],&inputfifo[movefifoend[other]&(MOVEFIFOSIZ-1)][other],sizeof(input));
                    movefifoend[other]++;
                }

                if (j > packbufleng)
                    buildprintf("INVALID GAME PACKET!!! (%d too many bytes)\n",j-packbufleng);

                while (j != packbufleng)
                {
                    syncval[other][syncvalhead[other]&(MOVEFIFOSIZ-1)] = packbuf[j++];
                    syncvalhead[other]++;
                }

                break;
            case 127:
                break;

            case 250:
                playerreadyflag[other]++;
                break;
            case 255:
                gameexit(" ");
                break;
        }
    }
}

extern void computergetinput(int snum, input *syn);
#ifdef __AMIGA__
extern int dukestats;		/* amilayer.c, DUKESTATS=1: verbose counter dumps */
extern int dukeosd;		/* amilayer.c, DUKEOSD=0: hide the on-screen fps */
#else
#define dukestats 1
#endif

void faketimerhandler()
{
    int i, j, k;
//    short who;
    input *osyn, *nsyn;

    sampletimer();
    if ((totalclock < ototalclock+TICSPERFRAME) || (ready2send == 0)) return;
    ototalclock += TICSPERFRAME;

    getpackets(); if (getoutputcirclesize() >= 16) return;

    for(i=connecthead;i>=0;i=connectpoint2[i])
        if (i != myconnectindex)
            if (movefifoend[i] < movefifoend[myconnectindex]-200) return;

     getinput(myconnectindex);

     avgfvel += loc.fvel;
     avgsvel += loc.svel;
     avgavel += loc.avel;
     avghorz += loc.horz;
     avgbits |= loc.bits;
     if (movefifoend[myconnectindex]&(movesperpacket-1))
     {
          copybufbyte(&inputfifo[(movefifoend[myconnectindex]-1)&(MOVEFIFOSIZ-1)][myconnectindex],
                          &inputfifo[movefifoend[myconnectindex]&(MOVEFIFOSIZ-1)][myconnectindex],sizeof(input));
          movefifoend[myconnectindex]++;
          return;
     }
     nsyn = &inputfifo[movefifoend[myconnectindex]&(MOVEFIFOSIZ-1)][myconnectindex];
     nsyn[0].fvel = avgfvel/movesperpacket;
     nsyn[0].svel = avgsvel/movesperpacket;
     nsyn[0].avel = avgavel/movesperpacket;
     nsyn[0].horz = avghorz/movesperpacket;
     nsyn[0].bits = avgbits;
     avgfvel = avgsvel = avgavel = avghorz = avgbits = 0;
     movefifoend[myconnectindex]++;

     if (numplayers < 2)
     {
          if (ud.multimode > 1) for(i=connecthead;i>=0;i=connectpoint2[i])
              if(i != myconnectindex)
              {
                  //clearbufbyte(&inputfifo[movefifoend[i]&(MOVEFIFOSIZ-1)][i],sizeof(input),0L);
                  if(ud.playerai)
                      computergetinput(i,&inputfifo[movefifoend[i]&(MOVEFIFOSIZ-1)][i]);
                  movefifoend[i]++;
              }
          return;
     }

    for(i=connecthead;i>=0;i=connectpoint2[i])
        if (i != myconnectindex)
        {
            k = (movefifoend[myconnectindex]-1)-movefifoend[i];
            myminlag[i] = min(myminlag[i],k);
            mymaxlag = max(mymaxlag,k);
        }

    if (((movefifoend[myconnectindex]-1)&(TIMERUPDATESIZ-1)) == 0)
    {
        i = mymaxlag-bufferjitter; mymaxlag = 0;
        if (i > 0) bufferjitter += ((3+i)>>2);
        else if (i < 0) bufferjitter -= ((1-i)>>2);
    }

    if (networkmode == 1)
    {
        packbuf[0] = 17;
        if ((movefifoend[myconnectindex]-1) == 0) packbuf[0] = 16;
        j = 1;

            //Fix timers and buffer/jitter value
        if (((movefifoend[myconnectindex]-1)&(TIMERUPDATESIZ-1)) == 0)
        {
            if (myconnectindex != connecthead)
            {
                i = myminlag[connecthead]-otherminlag;
                if (klabs(i) > 8) i >>= 1;
                else if (klabs(i) > 2) i = ksgn(i);
                else i = 0;

                totalclock -= TICSPERFRAME*i;
                myminlag[connecthead] -= i; otherminlag += i;
            }

            if (myconnectindex == connecthead)
                for(i=connectpoint2[connecthead];i>=0;i=connectpoint2[i])
                    packbuf[j++] = min(max(myminlag[i],-128),127);

            for(i=connecthead;i>=0;i=connectpoint2[i])
                myminlag[i] = 0x7fffffff;
        }

        osyn = (input *)&inputfifo[(movefifoend[myconnectindex]-2)&(MOVEFIFOSIZ-1)][myconnectindex];
        nsyn = (input *)&inputfifo[(movefifoend[myconnectindex]-1)&(MOVEFIFOSIZ-1)][myconnectindex];

        k = j;
        packbuf[j++] = 0;

        if (nsyn[0].fvel != osyn[0].fvel)
        {
            packbuf[j++] = (unsigned char)nsyn[0].fvel;
            packbuf[j++] = (unsigned char)(nsyn[0].fvel>>8);
            packbuf[k] |= 1;
        }
        if (nsyn[0].svel != osyn[0].svel)
        {
            packbuf[j++] = (unsigned char)nsyn[0].svel;
            packbuf[j++] = (unsigned char)(nsyn[0].svel>>8);
            packbuf[k] |= 2;
        }
        if (nsyn[0].avel != osyn[0].avel)
        {
            packbuf[j++] = (unsigned char)nsyn[0].avel;
            packbuf[k] |= 4;
        }
        if ((nsyn[0].bits^osyn[0].bits)&0x000000ff) packbuf[j++] = (nsyn[0].bits&255), packbuf[k] |= 8;
        if ((nsyn[0].bits^osyn[0].bits)&0x0000ff00) packbuf[j++] = ((nsyn[0].bits>>8)&255), packbuf[k] |= 16;
        if ((nsyn[0].bits^osyn[0].bits)&0x00ff0000) packbuf[j++] = ((nsyn[0].bits>>16)&255), packbuf[k] |= 32;
        if ((nsyn[0].bits^osyn[0].bits)&0xff000000) packbuf[j++] = ((nsyn[0].bits>>24)&255), packbuf[k] |= 64;
        if (nsyn[0].horz != osyn[0].horz)
        {
            packbuf[j++] = (unsigned char)nsyn[0].horz;
            packbuf[k] |= 128;
        }

        while (syncvalhead[myconnectindex] != syncvaltail)
        {
            packbuf[j++] = syncval[myconnectindex][syncvaltail&(MOVEFIFOSIZ-1)];
            syncvaltail++;
        }

        for(i=connecthead;i>=0;i=connectpoint2[i])
            if (i != myconnectindex)
                sendpacket(i,packbuf,j);

        return;
    }
    if (myconnectindex != connecthead)   //Slave
    {
            //Fix timers and buffer/jitter value
        if (((movefifoend[myconnectindex]-1)&(TIMERUPDATESIZ-1)) == 0)
        {
            i = myminlag[connecthead]-otherminlag;
            if (klabs(i) > 8) i >>= 1;
            else if (klabs(i) > 2) i = ksgn(i);
            else i = 0;

            totalclock -= TICSPERFRAME*i;
            myminlag[connecthead] -= i; otherminlag += i;

            for(i=connecthead;i>=0;i=connectpoint2[i])
                myminlag[i] = 0x7fffffff;
        }

        packbuf[0] = 1; packbuf[1] = 0; j = 2;

        osyn = (input *)&inputfifo[(movefifoend[myconnectindex]-2)&(MOVEFIFOSIZ-1)][myconnectindex];
        nsyn = (input *)&inputfifo[(movefifoend[myconnectindex]-1)&(MOVEFIFOSIZ-1)][myconnectindex];

        if (nsyn[0].fvel != osyn[0].fvel)
        {
            packbuf[j++] = (unsigned char)nsyn[0].fvel;
            packbuf[j++] = (unsigned char)(nsyn[0].fvel>>8);
            packbuf[1] |= 1;
        }
        if (nsyn[0].svel != osyn[0].svel)
        {
            packbuf[j++] = (unsigned char)nsyn[0].svel;
            packbuf[j++] = (unsigned char)(nsyn[0].svel>>8);
            packbuf[1] |= 2;
        }
        if (nsyn[0].avel != osyn[0].avel)
        {
            packbuf[j++] = (unsigned char)nsyn[0].avel;
            packbuf[1] |= 4;
        }
        if ((nsyn[0].bits^osyn[0].bits)&0x000000ff) packbuf[j++] = (nsyn[0].bits&255), packbuf[1] |= 8;
        if ((nsyn[0].bits^osyn[0].bits)&0x0000ff00) packbuf[j++] = ((nsyn[0].bits>>8)&255), packbuf[1] |= 16;
        if ((nsyn[0].bits^osyn[0].bits)&0x00ff0000) packbuf[j++] = ((nsyn[0].bits>>16)&255), packbuf[1] |= 32;
        if ((nsyn[0].bits^osyn[0].bits)&0xff000000) packbuf[j++] = ((nsyn[0].bits>>24)&255), packbuf[1] |= 64;
        if (nsyn[0].horz != osyn[0].horz)
        {
            packbuf[j++] = (unsigned char)nsyn[0].horz;
            packbuf[1] |= 128;
        }

        while (syncvalhead[myconnectindex] != syncvaltail)
        {
            packbuf[j++] = syncval[myconnectindex][syncvaltail&(MOVEFIFOSIZ-1)];
            syncvaltail++;
        }

        sendpacket(connecthead,packbuf,j);
        return;
    }

          //This allows packet resends
    for(i=connecthead;i>=0;i=connectpoint2[i])
        if (movefifoend[i] <= movefifosendplc)
        {
            packbuf[0] = 127;
            for(i=connectpoint2[connecthead];i>=0;i=connectpoint2[i])
               sendpacket(i,packbuf,1);
            return;
        }

    while (1)  //Master
    {
        for(i=connecthead;i>=0;i=connectpoint2[i])
            if (playerquitflag[i] && (movefifoend[i] <= movefifosendplc)) return;

        osyn = (input *)&inputfifo[(movefifosendplc-1)&(MOVEFIFOSIZ-1)][0];
        nsyn = (input *)&inputfifo[(movefifosendplc  )&(MOVEFIFOSIZ-1)][0];

            //MASTER -> SLAVE packet
        packbuf[0] = 0; j = 1;

            //Fix timers and buffer/jitter value
        if ((movefifosendplc&(TIMERUPDATESIZ-1)) == 0)
        {
            for(i=connectpoint2[connecthead];i>=0;i=connectpoint2[i])
               if (playerquitflag[i])
                packbuf[j++] = min(max(myminlag[i],-128),127);

            for(i=connecthead;i>=0;i=connectpoint2[i])
                myminlag[i] = 0x7fffffff;
        }

        k = j;
        for(i=connecthead;i>=0;i=connectpoint2[i])
           j += playerquitflag[i];
        for(i=connecthead;i>=0;i=connectpoint2[i])
        {
            if (playerquitflag[i] == 0) continue;

            packbuf[k] = 0;
            if (nsyn[i].fvel != osyn[i].fvel)
            {
                packbuf[j++] = (unsigned char)nsyn[i].fvel;
                packbuf[j++] = (unsigned char)(nsyn[i].fvel>>8);
                packbuf[k] |= 1;
            }
            if (nsyn[i].svel != osyn[i].svel)
            {
                packbuf[j++] = (unsigned char)nsyn[i].svel;
                packbuf[j++] = (unsigned char)(nsyn[i].svel>>8);
                packbuf[k] |= 2;
            }
            if (nsyn[i].avel != osyn[i].avel)
            {
                packbuf[j++] = (unsigned char)nsyn[i].avel;
                packbuf[k] |= 4;
            }
            if ((nsyn[i].bits^osyn[i].bits)&0x000000ff) packbuf[j++] = (nsyn[i].bits&255), packbuf[k] |= 8;
            if ((nsyn[i].bits^osyn[i].bits)&0x0000ff00) packbuf[j++] = ((nsyn[i].bits>>8)&255), packbuf[k] |= 16;
            if ((nsyn[i].bits^osyn[i].bits)&0x00ff0000) packbuf[j++] = ((nsyn[i].bits>>16)&255), packbuf[k] |= 32;
            if ((nsyn[i].bits^osyn[i].bits)&0xff000000) packbuf[j++] = ((nsyn[i].bits>>24)&255), packbuf[k] |= 64;
            if (nsyn[i].horz != osyn[i].horz)
            {
                packbuf[j++] = (unsigned char)nsyn[i].horz;
                packbuf[k] |= 128;
            }
            k++;
        }

        while (syncvalhead[myconnectindex] != syncvaltail)
        {
            packbuf[j++] = syncval[myconnectindex][syncvaltail&(MOVEFIFOSIZ-1)];
            syncvaltail++;
        }

        for(i=connectpoint2[connecthead];i>=0;i=connectpoint2[i])
            if (playerquitflag[i])
            {
                 sendpacket(i,packbuf,j);
                 if (nsyn[i].bits&(1<<26))
                    playerquitflag[i] = 0;
            }

        movefifosendplc += movesperpacket;
    }
}

extern int cacnum;
typedef struct { void **hand; int leng; unsigned char *lock; } cactype;
extern cactype cac[];

void caches(void)
{
     short i,k;

     k = 0;
     for(i=0;i<cacnum;i++)
          if ((*cac[i].lock) >= 200)
          {
                sprintf(buf,"Locked- %d: Leng:%d, Lock:%d",i,cac[i].leng,*cac[i].lock);
                printext256(0L,k,31,-1,buf,1); k += 6;
          }

     k += 6;

     for(i=1;i<11;i++)
          if (lumplockbyte[i] >= 200)
          {
                sprintf(buf,"RTS Locked %d:",i);
                printext256(0L,k,31,-1,buf,1); k += 6;
          }


}
#ifdef __AMIGA__
void printfreecache(void)
{
    int i,k,j;

    j = k = 0;
    for(i=0;i<cacnum;i++)
    {
        if ((*cac[i].lock) < 1)
        {
            int leng = cac[i].leng;
            k += leng;
            if (leng > j)
                j = leng;
        }
    }

    buildprintf("free cache %dK largest %dK\n", k/1024, j/1024);
}
#endif



void checksync(void)
{
      int i;

      for(i=connecthead;i>=0;i=connectpoint2[i])
            if (syncvalhead[i] == syncvaltottail) break;
      if (i < 0)
      {
             syncstat = 0;
             do
             {
                     for(i=connectpoint2[connecthead];i>=0;i=connectpoint2[i])
                            if (syncval[i][syncvaltottail&(MOVEFIFOSIZ-1)] !=
                                syncval[connecthead][syncvaltottail&(MOVEFIFOSIZ-1)])
                                 syncstat = 1;
                     syncvaltottail++;
                     for(i=connecthead;i>=0;i=connectpoint2[i])
                            if (syncvalhead[i] == syncvaltottail) break;
             } while (i < 0);
      }
      if (connectpoint2[connecthead] < 0) syncstat = 0;

      if (syncstat)
      {
          printext256(4L,130L,31,0,"Out Of Sync - Please restart game",0);
          printext256(4L,138L,31,0,"RUN DN3DHELP.EXE for information.",0);
      }
      if (syncstate)
      {
          printext256(4L,160L,31,0,"Missed Network packet!",0);
          printext256(4L,138L,31,0,"RUN DN3DHELP.EXE for information.",0);
      }
}


void check_fta_sounds(short i)
{
    if(sprite[i].extra > 0) switch(PN)
    {
        case LIZTROOPONTOILET:
        case LIZTROOPJUSTSIT:
        case LIZTROOPSHOOT:
        case LIZTROOPJETPACK:
        case LIZTROOPDUCKING:
        case LIZTROOPRUNNING:
        case LIZTROOP:
            spritesound(PRED_RECOG,i);
            break;
        case LIZMAN:
        case LIZMANSPITTING:
        case LIZMANFEEDING:
        case LIZMANJUMP:
            spritesound(CAPT_RECOG,i);
            break;
        case PIGCOP:
        case PIGCOPDIVE:
            spritesound(PIG_RECOG,i);
            break;
        case RECON:
            spritesound(RECO_RECOG,i);
            break;
        case DRONE:
            spritesound(DRON_RECOG,i);
            break;
        case COMMANDER:
        case COMMANDERSTAYPUT:
            spritesound(COMM_RECOG,i);
            break;
        case ORGANTIC:
            spritesound(TURR_RECOG,i);
            break;
        case OCTABRAIN:
        case OCTABRAINSTAYPUT:
            spritesound(OCTA_RECOG,i);
            break;
        case BOSS1:
            sound(BOS1_RECOG);
            break;
        case BOSS2:
            if(sprite[i].pal == 1)
                sound(BOS2_RECOG);
            else sound(WHIPYOURASS);
            break;
        case BOSS3:
            if(sprite[i].pal == 1)
                sound(BOS3_RECOG);
            else sound(RIPHEADNECK);
            break;
        case BOSS4:
        case BOSS4STAYPUT:
            if(sprite[i].pal == 1)
                sound(BOS4_RECOG);
            sound(BOSS4_FIRSTSEE);
            break;
        case GREENSLIME:
            spritesound(SLIM_RECOG,i);
            break;
    }
}

short inventory(spritetype *s)
{
    switch(s->picnum)
    {
        case FIRSTAID:
        case STEROIDS:
        case HEATSENSOR:
        case BOOTS:
        case JETPACK:
        case HOLODUKE:
        case AIRTANK:
            return 1;
    }
    return 0;
}


short badguy(spritetype *s)
{

    switch(s->picnum)
    {
            case SHARK:
            case RECON:
            case DRONE:
            case LIZTROOPONTOILET:
            case LIZTROOPJUSTSIT:
            case LIZTROOPSTAYPUT:
            case LIZTROOPSHOOT:
            case LIZTROOPJETPACK:
            case LIZTROOPDUCKING:
            case LIZTROOPRUNNING:
            case LIZTROOP:
            case OCTABRAIN:
            case COMMANDER:
            case COMMANDERSTAYPUT:
            case PIGCOP:
            case EGG:
            case PIGCOPSTAYPUT:
            case PIGCOPDIVE:
            case LIZMAN:
            case LIZMANSPITTING:
            case LIZMANFEEDING:
            case LIZMANJUMP:
            case ORGANTIC:
            case BOSS1:
            case BOSS2:
            case BOSS3:
            case BOSS4:
            case GREENSLIME:
            case GREENSLIME+1:
            case GREENSLIME+2:
            case GREENSLIME+3:
            case GREENSLIME+4:
            case GREENSLIME+5:
            case GREENSLIME+6:
            case GREENSLIME+7:
            case RAT:
            case ROTATEGUN:
                return 1;
    }
    if( actortype[s->picnum] ) return 1;

    return 0;
}


short badguypic(short pn)
{

    switch(pn)
    {
            case SHARK:
            case RECON:
            case DRONE:
            case LIZTROOPONTOILET:
            case LIZTROOPJUSTSIT:
            case LIZTROOPSTAYPUT:
            case LIZTROOPSHOOT:
            case LIZTROOPJETPACK:
            case LIZTROOPDUCKING:
            case LIZTROOPRUNNING:
            case LIZTROOP:
            case OCTABRAIN:
            case COMMANDER:
            case COMMANDERSTAYPUT:
            case PIGCOP:
            case EGG:
            case PIGCOPSTAYPUT:
            case PIGCOPDIVE:
            case LIZMAN:
            case LIZMANSPITTING:
            case LIZMANFEEDING:
            case LIZMANJUMP:
            case ORGANTIC:
            case BOSS1:
            case BOSS2:
            case BOSS3:
            case BOSS4:
            case GREENSLIME:
            case GREENSLIME+1:
            case GREENSLIME+2:
            case GREENSLIME+3:
            case GREENSLIME+4:
            case GREENSLIME+5:
            case GREENSLIME+6:
            case GREENSLIME+7:
            case RAT:
            case ROTATEGUN:
                return 1;
    }

    if( actortype[pn] ) return 1;

    return 0;
}



void myos(int x, int y, short tilenum, signed char shade, char orientation)
{
    char p;
    short a;

    if(orientation&4)
        a = 1024;
    else a = 0;

    p = sector[ps[screenpeek].cursectnum].floorpal;
    rotatesprite(x<<16,y<<16,65536L,a,tilenum,shade,p,2|orientation,windowx1,windowy1,windowx2,windowy2);
}

void myospal(int x, int y, short tilenum, signed char shade, char orientation, char p)
{
    short a;

    if(orientation&4)
        a = 1024;
    else a = 0;

    rotatesprite(x<<16,y<<16,65536L,a,tilenum,shade,p,2|orientation,windowx1,windowy1,windowx2,windowy2);

}

void invennum(int x,int y,unsigned char num1,char ha,unsigned char sbits)
{
    char dabuf[80] = {0};
    sprintf(dabuf,"%d",num1);
    if(num1 > 99)
    {
        statusbarsprite(x-4,y,65536L,0,THREEBYFIVE+dabuf[0]-'0',ha,0,sbits,0,0,xdim-1,ydim-1);
        statusbarsprite(x,y,65536L,0,THREEBYFIVE+dabuf[1]-'0',ha,0,sbits,0,0,xdim-1,ydim-1);
        statusbarsprite(x+4,y,65536L,0,THREEBYFIVE+dabuf[2]-'0',ha,0,sbits,0,0,xdim-1,ydim-1);
    }
    else if(num1 > 9)
    {
        statusbarsprite(x,y,65536L,0,THREEBYFIVE+dabuf[0]-'0',ha,0,sbits,0,0,xdim-1,ydim-1);
        statusbarsprite(x+4,y,65536L,0,THREEBYFIVE+dabuf[1]-'0',ha,0,sbits,0,0,xdim-1,ydim-1);
    }
    else
        statusbarsprite(x+4,y,65536L,0,THREEBYFIVE+dabuf[0]-'0',ha,0,sbits,0,0,xdim-1,ydim-1);
}

void orderweaponnum(short ind,int x,int y,int num1, int num2,char ha)
{
    (void)num1; (void)num2;

    statusbarsprite(x-7,y,65536L,0,THREEBYFIVE+ind+1,ha-10,7,10+128,0,0,xdim-1,ydim-1);
    statusbarsprite(x-3,y,65536L,0,THREEBYFIVE+10,ha,0,10+128,0,0,xdim-1,ydim-1);

    minitextshade(x+1,y-4,"ORDER",26,6,2+8+16+128 + MINITEXT_SBAR);
}


void weaponnum(short ind,int x,int y,int num1, int num2,char ha)
{
    char dabuf[80] = {0};

    statusbarsprite(x-7,y,65536L,0,THREEBYFIVE+ind+1,ha-10,7,10+128,0,0,xdim-1,ydim-1);
    statusbarsprite(x-3,y,65536L,0,THREEBYFIVE+10,ha,0,10+128,0,0,xdim-1,ydim-1);
    statusbarsprite(x+9,y,65536L,0,THREEBYFIVE+11,ha,0,10+128,0,0,xdim-1,ydim-1);

    if(num1 > 99) num1 = 99;
    if(num2 > 99) num2 = 99;

    sprintf(dabuf,"%d",num1);
    if(num1 > 9)
    {
        statusbarsprite(x,y,65536L,0,THREEBYFIVE+dabuf[0]-'0',ha,0,10+128,0,0,xdim-1,ydim-1);
        statusbarsprite(x+4,y,65536L,0,THREEBYFIVE+dabuf[1]-'0',ha,0,10+128,0,0,xdim-1,ydim-1);
    }
    else statusbarsprite(x+4,y,65536L,0,THREEBYFIVE+dabuf[0]-'0',ha,0,10+128,0,0,xdim-1,ydim-1);

    sprintf(dabuf,"%d",num2);
    if(num2 > 9)
    {
        statusbarsprite(x+13,y,65536L,0,THREEBYFIVE+dabuf[0]-'0',ha,0,10+128,0,0,xdim-1,ydim-1);
        statusbarsprite(x+17,y,65536L,0,THREEBYFIVE+dabuf[1]-'0',ha,0,10+128,0,0,xdim-1,ydim-1);
    }
    else statusbarsprite(x+13,y,65536L,0,THREEBYFIVE+dabuf[0]-'0',ha,0,10+128,0,0,xdim-1,ydim-1);
}

void weaponnum999(char ind,int x,int y,int num1, int num2,char ha)
{
    char dabuf[80] = {0};

    statusbarsprite(x-7,y,65536L,0,THREEBYFIVE+ind+1,ha-10,7,10+128,0,0,xdim-1,ydim-1);
    statusbarsprite(x-4,y,65536L,0,THREEBYFIVE+10,ha,0,10+128,0,0,xdim-1,ydim-1);
    statusbarsprite(x+13,y,65536L,0,THREEBYFIVE+11,ha,0,10+128,0,0,xdim-1,ydim-1);

    sprintf(dabuf,"%d",num1);
    if(num1 > 99)
    {
        statusbarsprite(x,y,65536L,0,THREEBYFIVE+dabuf[0]-'0',ha,0,10+128,0,0,xdim-1,ydim-1);
        statusbarsprite(x+4,y,65536L,0,THREEBYFIVE+dabuf[1]-'0',ha,0,10+128,0,0,xdim-1,ydim-1);
        statusbarsprite(x+8,y,65536L,0,THREEBYFIVE+dabuf[2]-'0',ha,0,10+128,0,0,xdim-1,ydim-1);
    }
    else if(num1 > 9)
    {
        statusbarsprite(x+4,y,65536L,0,THREEBYFIVE+dabuf[0]-'0',ha,0,10+128,0,0,xdim-1,ydim-1);
        statusbarsprite(x+8,y,65536L,0,THREEBYFIVE+dabuf[1]-'0',ha,0,10+128,0,0,xdim-1,ydim-1);
    }
    else statusbarsprite(x+8,y,65536L,0,THREEBYFIVE+dabuf[0]-'0',ha,0,10+128,0,0,xdim-1,ydim-1);

    sprintf(dabuf,"%d",num2);
    if(num2 > 99)
    {
        statusbarsprite(x+17,y,65536L,0,THREEBYFIVE+dabuf[0]-'0',ha,0,10+128,0,0,xdim-1,ydim-1);
        statusbarsprite(x+21,y,65536L,0,THREEBYFIVE+dabuf[1]-'0',ha,0,10+128,0,0,xdim-1,ydim-1);
        statusbarsprite(x+25,y,65536L,0,THREEBYFIVE+dabuf[2]-'0',ha,0,10+128,0,0,xdim-1,ydim-1);
    }
    else if(num2 > 9)
    {
        statusbarsprite(x+17,y,65536L,0,THREEBYFIVE+dabuf[0]-'0',ha,0,10+128,0,0,xdim-1,ydim-1);
        statusbarsprite(x+21,y,65536L,0,THREEBYFIVE+dabuf[1]-'0',ha,0,10+128,0,0,xdim-1,ydim-1);
    }
    else statusbarsprite(x+25,y,65536L,0,THREEBYFIVE+dabuf[0]-'0',ha,0,10+128,0,0,xdim-1,ydim-1);
}

    //REPLACE FULLY
void weapon_amounts(struct player_struct *p,int x,int y,int u)
{
     int cw;

     cw = p->curr_weapon;

     if (u&4)
     {
          if (u != -1) patchstatusbar(88,178,88+37,178+6); //original code: (96,178,96+12,178+6);
          weaponnum999(PISTOL_WEAPON,x,y,
                          p->ammo_amount[PISTOL_WEAPON],max_ammo_amount[PISTOL_WEAPON],
                          12-20*(cw == PISTOL_WEAPON) );
     }
     if (u&8)
     {
          if (u != -1) patchstatusbar(88,184,88+37,184+6); //original code: (96,184,96+12,184+6);
          weaponnum999(SHOTGUN_WEAPON,x,y+6,
                          p->ammo_amount[SHOTGUN_WEAPON],max_ammo_amount[SHOTGUN_WEAPON],
                          (!p->gotweapon[SHOTGUN_WEAPON]*9)+12-18*
                          (cw == SHOTGUN_WEAPON) );
     }
     if (u&16)
     {
          if (u != -1) patchstatusbar(88,190,88+37,190+6); //original code: (96,190,96+12,190+6);
          weaponnum999(CHAINGUN_WEAPON,x,y+12,
                            p->ammo_amount[CHAINGUN_WEAPON],max_ammo_amount[CHAINGUN_WEAPON],
                            (!p->gotweapon[CHAINGUN_WEAPON]*9)+12-18*
                            (cw == CHAINGUN_WEAPON) );
     }
     if (u&32)
     {
          if (u != -1) patchstatusbar(127,178,127+29,178+6); //original code: (135,178,135+8,178+6);
          weaponnum(RPG_WEAPON,x+39,y,
                      p->ammo_amount[RPG_WEAPON],max_ammo_amount[RPG_WEAPON],
                      (!p->gotweapon[RPG_WEAPON]*9)+12-19*
                      (cw == RPG_WEAPON) );
     }
     if (u&64)
     {
          if (u != -1) patchstatusbar(127,184,127+29,184+6); //original code: (135,184,135+8,184+6);
          weaponnum(HANDBOMB_WEAPON,x+39,y+6,
                          p->ammo_amount[HANDBOMB_WEAPON],max_ammo_amount[HANDBOMB_WEAPON],
                          (((!p->ammo_amount[HANDBOMB_WEAPON])|(!p->gotweapon[HANDBOMB_WEAPON]))*9)+12-19*
                          ((cw == HANDBOMB_WEAPON) || (cw == HANDREMOTE_WEAPON)));
     }
     if (u&128)
     {
          if (u != -1) patchstatusbar(127,190,127+29,190+6); //original code: (135,190,135+8,190+6);

if (VOLUMEONE) {
            orderweaponnum(SHRINKER_WEAPON,x+39,y+12,
                            p->ammo_amount[SHRINKER_WEAPON],max_ammo_amount[SHRINKER_WEAPON],
                            (!p->gotweapon[SHRINKER_WEAPON]*9)+12-18*
                            (cw == SHRINKER_WEAPON) );
} else {
            if(p->subweapon&(1<<GROW_WEAPON))
                 weaponnum(SHRINKER_WEAPON,x+39,y+12,
                      p->ammo_amount[GROW_WEAPON],max_ammo_amount[GROW_WEAPON],
                      (!p->gotweapon[GROW_WEAPON]*9)+12-18*
                      (cw == GROW_WEAPON) );
            else
                 weaponnum(SHRINKER_WEAPON,x+39,y+12,
                      p->ammo_amount[SHRINKER_WEAPON],max_ammo_amount[SHRINKER_WEAPON],
                      (!p->gotweapon[SHRINKER_WEAPON]*9)+12-18*
                      (cw == SHRINKER_WEAPON) );
}
      }
      if (u&256)
      {
            if (u != -1) patchstatusbar(158,178,162+29,178+6); //original code: (166,178,166+8,178+6);

if (VOLUMEONE) {
          orderweaponnum(DEVISTATOR_WEAPON,x+70,y,
                            p->ammo_amount[DEVISTATOR_WEAPON],max_ammo_amount[DEVISTATOR_WEAPON],
                            (!p->gotweapon[DEVISTATOR_WEAPON]*9)+12-18*
                            (cw == DEVISTATOR_WEAPON) );
} else {
            weaponnum(DEVISTATOR_WEAPON,x+70,y,
                            p->ammo_amount[DEVISTATOR_WEAPON],max_ammo_amount[DEVISTATOR_WEAPON],
                            (!p->gotweapon[DEVISTATOR_WEAPON]*9)+12-18*
                            (cw == DEVISTATOR_WEAPON) );
}
      }
      if (u&512)
      {
            if (u != -1) patchstatusbar(158,184,162+29,184+6); //original code: (166,184,166+8,184+6);
if (VOLUMEONE) {
            orderweaponnum(TRIPBOMB_WEAPON,x+70,y+6,
                            p->ammo_amount[TRIPBOMB_WEAPON],max_ammo_amount[TRIPBOMB_WEAPON],
                            (!p->gotweapon[TRIPBOMB_WEAPON]*9)+12-18*
                            (cw == TRIPBOMB_WEAPON) );
} else {
            weaponnum(TRIPBOMB_WEAPON,x+70,y+6,
                            p->ammo_amount[TRIPBOMB_WEAPON],max_ammo_amount[TRIPBOMB_WEAPON],
                            (!p->gotweapon[TRIPBOMB_WEAPON]*9)+12-18*
                            (cw == TRIPBOMB_WEAPON) );
}
      }

      if (u&65536L)
      {
            if (u != -1) patchstatusbar(158,190,162+29,190+6); //original code: (166,190,166+8,190+6);
if (VOLUMEONE) {
          orderweaponnum(-1,x+70,y+12,
                            p->ammo_amount[FREEZE_WEAPON],max_ammo_amount[FREEZE_WEAPON],
                            (!p->gotweapon[FREEZE_WEAPON]*9)+12-18*
                            (cw == FREEZE_WEAPON) );
} else {
            weaponnum(-1,x+70,y+12,
                            p->ammo_amount[FREEZE_WEAPON],max_ammo_amount[FREEZE_WEAPON],
                            (!p->gotweapon[FREEZE_WEAPON]*9)+12-18*
                            (cw == FREEZE_WEAPON) );
}
      }
}


void digitalnumber(int x,int y,int n,char s,unsigned char cs)
{
    short i, j, k, p, c;
    char b[10];

    Bsnprintf(b,10,"%d",n);
    i = strlen(b);
    j = 0;

    for(k=0;k<i;k++)
    {
        p = DIGITALNUM+*(b+k)-'0';
        j += tilesizx[p]+1;
    }
    c = x-(j>>1);

    j = 0;
    for(k=0;k<i;k++)
    {
        p = DIGITALNUM+*(b+k)-'0';
        statusbarsprite(c+j,y,65536L,0,p,s,0,cs,0,0,xdim-1,ydim-1);
        j += tilesizx[p]+1;
    }
}

/*

void scratchmarks(int x,int y,int n,char s,char p)
{
    int i, ni;

    ni = n/5;
    for(i=ni;i >= 0;i--)
    {
        overwritesprite(x-2,y,SCRATCH+4,s,0,0);
        x += tilesizx[SCRATCH+4]-1;
    }

    ni = n%5;
    if(ni) overwritesprite(x,y,SCRATCH+ni-1,s,p,0);
}
  */
void displayinventory(struct player_struct *p)
{
    short n, j, xoff, y;

    j = xoff = 0;

    n = (p->jetpack_amount > 0)<<3; if(n&8) j++;
    n |= ( p->scuba_amount > 0 )<<5; if(n&32) j++;
    n |= (p->steroids_amount > 0)<<1; if(n&2) j++;
    n |= ( p->holoduke_amount > 0)<<2; if(n&4) j++;
    n |= (p->firstaid_amount > 0); if(n&1) j++;
    n |= (p->heat_amount > 0)<<4; if(n&16) j++;
    n |= (p->boot_amount > 0)<<6; if(n&64) j++;

    xoff = 160-(j*11);

    j = 0;

    if(ud.screen_size > 4)
        y = 154;
    else y = 172;

    if(ud.screen_size == 4)
    {
        if(ud.multimode > 1)
            xoff += 56;
        else xoff += 65;
    }

    while( j <= 9 )
    {
        if( n&(1<<j) )
        {
            switch( n&(1<<j) )
            {
                case   1:
                rotatesprite(xoff<<16,y<<16,65536L,0,FIRSTAID_ICON,0,0,2+16,windowx1,windowy1,windowx2,windowy2);break;
                case   2:
                rotatesprite((xoff+1)<<16,y<<16,65536L,0,STEROIDS_ICON,0,0,2+16,windowx1,windowy1,windowx2,windowy2);break;
                case   4:
                rotatesprite((xoff+2)<<16,y<<16,65536L,0,HOLODUKE_ICON,0,0,2+16,windowx1,windowy1,windowx2,windowy2);break;
                case   8:
                rotatesprite(xoff<<16,y<<16,65536L,0,JETPACK_ICON,0,0,2+16,windowx1,windowy1,windowx2,windowy2);break;
                case  16:
                rotatesprite(xoff<<16,y<<16,65536L,0,HEAT_ICON,0,0,2+16,windowx1,windowy1,windowx2,windowy2);break;
                case  32:
                rotatesprite(xoff<<16,y<<16,65536L,0,AIRTANK_ICON,0,0,2+16,windowx1,windowy1,windowx2,windowy2);break;
                case 64:
                rotatesprite(xoff<<16,(y-1)<<16,65536L,0,BOOT_ICON,0,0,2+16,windowx1,windowy1,windowx2,windowy2);break;
            }

            xoff += 22;

            if(p->inven_icon == j+1)
                rotatesprite((xoff-2)<<16,(y+19)<<16,65536L,1024,ARROW,-32,0,2+16,windowx1,windowy1,windowx2,windowy2);
        }

        j++;
    }
}



void displayfragbar(void)
{
    short i, j;

    j = 0;

    for(i=connecthead;i>=0;i=connectpoint2[i])
        if(i > j) j = i;

    fragbarsprite(0,0,65536L,0,FRAGBAR,0,0,2+8+16+64+128,0,0,xdim-1,ydim-1);
    if(j >= 4) fragbarsprite(0,tilesizy[FRAGBAR],65536L,0,FRAGBAR,0,0,2+8+16+64+128,0,0,xdim-1,ydim-1);
    if(j >= 8) fragbarsprite(0,tilesizy[FRAGBAR]*2,65536L,0,FRAGBAR,0,0,2+8+16+64+128,0,0,xdim-1,ydim-1);
    if(j >= 12) fragbarsprite(0,tilesizy[FRAGBAR]*3,65536L,0,FRAGBAR,0,0,2+8+16+64+128,0,0,xdim-1,ydim-1);

    for(i=connecthead;i>=0;i=connectpoint2[i])
    {
        minitext(21+(73*(i&3)),2+((i&28)<<1),&ud.user_name[i][0],sprite[ps[i].i].pal,2+8+16+128 + MINITEXT_FBAR);
        sprintf(buf,"%d",ps[i].frag-ps[i].fraggedself);
        minitext(17+50+(73*(i&3)),2+((i&28)<<1),buf,sprite[ps[i].i].pal,2+8+16+128 + MINITEXT_FBAR);
    }
}

void coolgaugetext(short snum)
{
     struct player_struct *p;
     int i, j, o, ss, u;
     short inv_percent = -1;

     p = &ps[snum];

     if (p->invdisptime > 0) displayinventory(p);


     if(ps[snum].gm&MODE_MENU)
          if( (current_menu >= 400  && current_menu <= 405) )
                return;

     ss = ud.screen_size; if (ss < 4) return;

     if ( ud.multimode > 1 && ud.coop != 1 )
     {
          if (pus)
                { displayfragbar(); }
          else
          {
                for(i=connecthead;i>=0;i=connectpoint2[i])
                     if (ps[i].frag != sbar.frag[i]) { displayfragbar(); break; }
          }
          for(i=connecthead;i>=0;i=connectpoint2[i])
                if (i != myconnectindex)
                     sbar.frag[i] = ps[i].frag;
     }

     if (ss == 4)   //DRAW MINI STATUS BAR:
     {
          statusbarsprite(5,200-28,65536L,0,HEALTHBOX,0,21,10+16,0,0,xdim-1,ydim-1);
          if (p->inven_icon)
                statusbarsprite(69,200-30,65536L,0,INVENTORYBOX,0,21,10+16,0,0,xdim-1,ydim-1);

          if(sprite[p->i].pal == 1 && p->last_extra < 2)
                digitalnumber(20,200-17,1,-16,10+16);
          else digitalnumber(20,200-17,p->last_extra,-16,10+16);

          statusbarsprite(37,200-28,65536L,0,AMMOBOX,0,21,10+16,0,0,xdim-1,ydim-1);

          if (p->curr_weapon == HANDREMOTE_WEAPON) i = HANDBOMB_WEAPON; else i = p->curr_weapon;
          digitalnumber(53,200-17,p->ammo_amount[i],-16,10+16);

          o = 158;
          if (p->inven_icon)
          {
                switch(p->inven_icon)
                {
                     case 1: i = FIRSTAID_ICON; break;
                     case 2: i = STEROIDS_ICON; break;
                     case 3: i = HOLODUKE_ICON; break;
                     case 4: i = JETPACK_ICON; break;
                     case 5: i = HEAT_ICON; break;
                     case 6: i = AIRTANK_ICON; break;
                     case 7: i = BOOT_ICON; break;
                     default: i = -1;
                }
                if (i >= 0) statusbarsprite(231-o,200-21,65536L,0,i,0,0,10+16,0,0,xdim-1,ydim-1);

                minitext(292-30-o,190,"%",6,10+16 + MINITEXT_SBAR);

                j = 0x80000000;
                switch(p->inven_icon)
                {
                     case 1: i = p->firstaid_amount; break;
                     case 2: i = ((p->steroids_amount+3)>>2); break;
                     case 3: i = ((p->holoduke_amount+15)/24); j = p->holoduke_on; break;
                     case 4: i = ((p->jetpack_amount+15)>>4); j = p->jetpack_on; break;
                     case 5: i = p->heat_amount/12; j = p->heat_on; break;
                     case 6: i = ((p->scuba_amount+63)>>6); break;
                     case 7: i = (p->boot_amount>>1); break;
                }
                invennum(284-30-o,200-6,(char)i,0,10);
                if (j > 0) minitext(288-30-o,180,"ON",0,10+16 + MINITEXT_SBAR);
                else if ((unsigned int)j != 0x80000000) minitext(284-30-o,180,"OFF",2,10+16 + MINITEXT_SBAR);
                if (p->inven_icon >= 6) minitext(284-35-o,180,"AUTO",2,10+16 + MINITEXT_SBAR);
          }
          pus = 0;
          return;
     }

          //DRAW/UPDATE FULL STATUS BAR:

     if (pus) { pus = 0; u = -1; } else u = 0;

     if (sbar.frag[myconnectindex] != p->frag) { sbar.frag[myconnectindex] = p->frag; u |= 32768; }
     if (sbar.got_access != p->got_access) { sbar.got_access = p->got_access; u |= 16384; }
     if (sbar.last_extra != p->last_extra) { sbar.last_extra = p->last_extra; u |= 1; }
     if (sbar.shield_amount != p->shield_amount) { sbar.shield_amount = p->shield_amount; u |= 2; }
     if (sbar.curr_weapon != p->curr_weapon) { sbar.curr_weapon = p->curr_weapon; u |= (4+8+16+32+64+128+256+512+1024+65536L); }
     for(i=1;i < 10;i++)
     {
          if (sbar.ammo_amount[i] != p->ammo_amount[i]) {
          sbar.ammo_amount[i] = p->ammo_amount[i]; if(i < 9) u |= ((2<<i)+1024); else u |= 65536L+1024; }
          if (sbar.gotweapon[i] != p->gotweapon[i]) { sbar.gotweapon[i] =
          p->gotweapon[i]; if(i < 9 ) u |= ((2<<i)+1024); else u |= 65536L+1024; }
     }
     if (sbar.inven_icon != p->inven_icon) { sbar.inven_icon = p->inven_icon; u |= (2048+4096+8192); }
     if (sbar.holoduke_on != p->holoduke_on) { sbar.holoduke_on = p->holoduke_on; u |= (4096+8192); }
     if (sbar.jetpack_on != p->jetpack_on) { sbar.jetpack_on = p->jetpack_on; u |= (4096+8192); }
     if (sbar.heat_on != p->heat_on) { sbar.heat_on = p->heat_on; u |= (4096+8192); }
     switch(p->inven_icon)
     {
          case 1: inv_percent = p->firstaid_amount; break;
          case 2: inv_percent = ((p->steroids_amount+3)>>2); break;
          case 3: inv_percent = ((p->holoduke_amount+15)/24); break;
          case 4: inv_percent = ((p->jetpack_amount+15)>>4); break;
          case 5: inv_percent = p->heat_amount/12; break;
          case 6: inv_percent = ((p->scuba_amount+63)>>6); break;
          case 7: inv_percent = (p->boot_amount>>1); break;
     }
     if (inv_percent >= 0 && sbar.inv_percent != inv_percent) { sbar.inv_percent = inv_percent; u |= 8192; }
     if (u == 0) return;

     //0 - update health
     //1 - update armor
     //2 - update PISTOL_WEAPON ammo
     //3 - update SHOTGUN_WEAPON ammo
     //4 - update CHAINGUN_WEAPON ammo
     //5 - update RPG_WEAPON ammo
     //6 - update HANDBOMB_WEAPON ammo
     //7 - update SHRINKER_WEAPON ammo
     //8 - update DEVISTATOR_WEAPON ammo
     //9 - update TRIPBOMB_WEAPON ammo
     //10 - update ammo display
     //11 - update inventory icon
     //12 - update inventory on/off
     //13 - update inventory %
     //14 - update keys
     //15 - update kills
     //16 - update FREEZE_WEAPON ammo
#define SBY (200-tilesizy[BOTTOMSTATUSBAR])
     if (numpages == 127)
     {
          // When the frame is non-persistent, redraw all elements so that all the permanent
          // sprites get cleanly evicted.
          u = -1;
     }
     if (u == -1)
     {
          patchstatusbar(0,0,320,200);
          if (ud.multimode > 1 && ud.coop != 1)
                statusbarsprite(277+1,SBY+7-1,65536L,0,KILLSICON,0,0,10+16+128,0,0,xdim-1,ydim-1);
     }
     if (ud.multimode > 1 && ud.coop != 1)
     {
          if (u&32768)
          {
                if (u != -1) patchstatusbar(276,SBY+17,299,SBY+17+10);
                digitalnumber(287,SBY+17,max(p->frag-p->fraggedself,0),-16,10+16+128);
          }
     }
     else
     {
          if (u&16384)
          {
                if (u != -1) patchstatusbar(275,SBY+18,299,SBY+18+12);
                if (p->got_access&4) statusbarsprite(275,SBY+16,65536L,0,ACCESS_ICON,0,23,10+16+128,0,0,xdim-1,ydim-1);
                if (p->got_access&2) statusbarsprite(288,SBY+16,65536L,0,ACCESS_ICON,0,21,10+16+128,0,0,xdim-1,ydim-1);
                if (p->got_access&1) statusbarsprite(281,SBY+23,65536L,0,ACCESS_ICON,0,0,10+16+128,0,0,xdim-1,ydim-1);
          }
     }
     if (u&(4+8+16+32+64+128+256+512+65536L)) weapon_amounts(p,96,SBY+16,u);

     if (u&1)
     {
          if (u != -1) patchstatusbar(20,SBY+17,43,SBY+17+11);
          if (sprite[p->i].pal == 1 && p->last_extra < 2)
                 digitalnumber(32,SBY+17,1,-16,10+16+128);
          else digitalnumber(32,SBY+17,p->last_extra,-16,10+16+128);
     }
     if (u&2)
     {
          if (u != -1) patchstatusbar(52,SBY+17,75,SBY+17+11);
          digitalnumber(64,SBY+17,p->shield_amount,-16,10+16+128);
     }

     if (u&1024)
     {
          if (u != -1) patchstatusbar(196,SBY+17,220,SBY+17+11);
          if (p->curr_weapon != KNEE_WEAPON)
          {
                if (p->curr_weapon == HANDREMOTE_WEAPON) i = HANDBOMB_WEAPON; else i = p->curr_weapon;
                digitalnumber(230-22,SBY+17,p->ammo_amount[i],-16,10+16+128);
          }
     }

     if (u&(2048+4096+8192))
     {
          if (u != -1)
          {
                if (u&(2048+4096)) { patchstatusbar(231,SBY+13,265,SBY+13+18); }
                                  else { patchstatusbar(250,SBY+24,261,SBY+24+6); }
          }
          if (p->inven_icon)
          {
                o = 0;

                if (u&(2048+4096))
                {
                     switch(p->inven_icon)
                     {
                          case 1: i = FIRSTAID_ICON; break;
                          case 2: i = STEROIDS_ICON; break;
                          case 3: i = HOLODUKE_ICON; break;
                          case 4: i = JETPACK_ICON; break;
                          case 5: i = HEAT_ICON; break;
                          case 6: i = AIRTANK_ICON; break;
                          case 7: i = BOOT_ICON; break;
                     }
                     statusbarsprite(231-o,SBY+13,65536L,0,i,0,0,10+16+128,0,0,xdim-1,ydim-1);
                     minitext(292-30-o,SBY+24,"%",6,10+16+128 + MINITEXT_SBAR);
                     if (p->inven_icon >= 6) minitext(284-35-o,SBY+14,"AUTO",2,10+16+128 + MINITEXT_SBAR);
                }
                if (u&(2048+4096))
                {
                     switch(p->inven_icon)
                     {
                          case 3: j = p->holoduke_on; break;
                          case 4: j = p->jetpack_on; break;
                          case 5: j = p->heat_on; break;
                          default: j = 0x80000000;
                     }
                     if (j > 0) minitext(288-30-o,SBY+14,"ON",0,10+16+128 + MINITEXT_SBAR);
                     else if ((unsigned int)j != 0x80000000) minitext(284-30-o,SBY+14,"OFF",2,10+16+128 + MINITEXT_SBAR);
                }
                if (u&8192)
                {
                     invennum(284-30-o,SBY+28,(char)inv_percent,0,10+128);
                }
          }
     }
}


#define AVERAGEFRAMES 16
static int frameval[AVERAGEFRAMES], framecnt = 0;

void tics(void)
{
    int i;
    char b[10];

    i = totalclock;
    if (i != frameval[framecnt])
    {
        sprintf(b,"%d",(TICRATE*AVERAGEFRAMES)/(i-frameval[framecnt]));
        printext256(windowx1,windowy1,31,-21,b,1);
        frameval[framecnt] = i;
    }

    framecnt = ((framecnt+1)&(AVERAGEFRAMES-1));
}

void coords(short snum)
{
    short y = 0;

    if(ud.coop != 1)
    {
        if(ud.multimode > 1 && ud.multimode < 5)
            y = 8;
        else if(ud.multimode > 4)
            y = 16;
    }

    sprintf(buf,"X= %d",ps[snum].posx);
    printext256(250L,y,31,-1,buf,1);
    sprintf(buf,"Y= %d",ps[snum].posy);
    printext256(250L,y+7L,31,-1,buf,1);
    sprintf(buf,"Z= %d",ps[snum].posz);
    printext256(250L,y+14L,31,-1,buf,1);
    sprintf(buf,"A= %d",ps[snum].ang);
    printext256(250L,y+21L,31,-1,buf,1);
    sprintf(buf,"ZV= %d",ps[snum].poszv);
    printext256(250L,y+28L,31,-1,buf,1);
    sprintf(buf,"OG= %d",ps[snum].on_ground);
    printext256(250L,y+35L,31,-1,buf,1);
    sprintf(buf,"AM= %d",ps[snum].ammo_amount[GROW_WEAPON]);
    printext256(250L,y+43L,31,-1,buf,1);
    sprintf(buf,"LFW= %d",ps[snum].last_full_weapon);
    printext256(250L,y+50L,31,-1,buf,1);
    sprintf(buf,"SECTL= %d",sector[ps[snum].cursectnum].lotag);
    printext256(250L,y+57L,31,-1,buf,1);
    sprintf(buf,"SEED= %d",randomseed);
    printext256(250L,y+64L,31,-1,buf,1);
    sprintf(buf,"THOLD= %d",ps[snum].transporter_hold);
    printext256(250L,y+64L+7,31,-1,buf,1);
}

void operatefta(void)
{
     int i, j, k;

     if(ud.screen_size > 0) j = 200-45; else j = 200-8;
     quotebot = min(quotebot,j);
     quotebotgoal = min(quotebotgoal,j);
     if(ps[myconnectindex].gm&MODE_TYPE) j -= 8;
     quotebotgoal = j; j = quotebot;
     for(i=0;i<MAXUSERQUOTES;i++)
     {
         k = user_quote_time[i]; if (k <= 0) break;

         if (k > 4)
              gametext(320>>1,j,user_quote[i],0,2+8+16);
         else if (k > 2) gametext(320>>1,j,user_quote[i],0,2+8+16+1);
             else gametext(320>>1,j,user_quote[i],0,2+8+16+1+32);
         j -= 8;
     }

     if (ps[screenpeek].fta <= 1) return;

     if (ud.coop != 1 && ud.screen_size > 0 && ud.multimode > 1)
     {
         j = 0; k = 8;
         for(i=connecthead;i>=0;i=connectpoint2[i])
             if (i > j) j = i;

         if (j >= 4 && j <= 8) k += 8;
         else if (j > 8 && j <= 12) k += 16;
         else if (j > 12) k += 24;
     }
     else k = 0;

     if (ps[screenpeek].ftq == 115 || ps[screenpeek].ftq == 116)
     {
         k = quotebot;
         for(i=0;i<MAXUSERQUOTES;i++)
         {
             if (user_quote_time[i] <= 0) break;
             k -= 8;
         }
         k -= 4;
     }

     j = ps[screenpeek].fta;
     if (j > 4)
          gametext(320>>1,k,fta_quotes[ps[screenpeek].ftq],0,2+8+16);
     else
         if (NAM && ps[screenpeek].ftq == 99) gametext(320>>1,k,"Matt Saettler.  matts@saettler.com",0,2+8+16+1);
     else
         if (j > 2) gametext(320>>1,k,fta_quotes[ps[screenpeek].ftq],0,2+8+16+1);
     else
         gametext(320>>1,k,fta_quotes[ps[screenpeek].ftq],0,2+8+16+1+32);
}

void FTA(short q,struct player_struct *p)
{
    if( ud.fta_on == 1)
    {
        if( p->fta > 0 && q != 115 && q != 116 )
            if( p->ftq == 115 || p->ftq == 116 ) return;

        p->fta = 100;

        if( p->ftq != q || q == 26 )
        // || q == 26 || q == 115 || q ==116 || q == 117 || q == 122 )
        {
            p->ftq = q;
            pub = NUMPAGES;
            pus = NUMPAGES;
#ifdef __AMIGA__
            if (p == &ps[screenpeek]) OSD_Printf("%s\n",fta_quotes[q]);
#else
            if (p == &ps[screenpeek]) buildprintf("%s\n",fta_quotes[q]);
#endif
        }
    }
}

void showtwoscreens(void)
{
    if (VOLUMEONE) {
        setview(0,0,xdim-1,ydim-1);
        flushperms();
        //ps[myconnectindex].palette = palette;
        setgamepalette(&ps[myconnectindex], palette, 1);

        fadepal(0,0,0, 0,64,7);
        clearallviews(0L);
        rotatesprite(0,0,65536L,0,3291,0,0,2+8+16+64, 0,0,xdim-1,ydim-1);
        IFISSOFTMODE fadepal(0,0,0, 63,0,-7); else nextpage();

        userack();

        fadepal(0,0,0, 0,64,7);
        rotatesprite(0,0,65536L,0,3290,0,0,2+8+16+64, 0,0,xdim-1,ydim-1);
        IFISSOFTMODE fadepal(0,0,0, 63,0,-7); else nextpage();

        userack();
    }
}

void gameexit(const char *t)
{
    if(*t != 0) ps[myconnectindex].palette = &palette[0];

    if(numplayers > 1)
    {
        allowtimetocorrecterrorswhenquitting();
        uninitmultiplayers();
    }

    if(ud.recstat == 1) closedemowrite();
    else if(ud.recstat == 2) { if (frecfilep) fclose(frecfilep); }  // JBF: fixes crash on demo playback

    if(qe)
        goto GOTOHERE;

    if(playerswhenstarted > 1 && ud.coop != 1 && *t == ' ')
    {
        dobonus(1);
        setgamemode(ScreenMode,ScreenWidth,ScreenHeight,ScreenBPP);
    }

    if( *t != 0 && *(t+1) != 'V' && *(t+1) != 'Y')
        showtwoscreens();

    GOTOHERE:

    // Fas C PR1b, D1b: session-cumulative frame-time line at shutdown.
    // Placed HERE, not as the function's first statement (Codex review
    // finding): the `dobonus(1)`/`showtwoscreens()` paths above both
    // present more frames via nextpage() AFTER this point, and the `qe`
    // goto above skips straight here without running either -- so this
    // is the latest point that is still guaranteed to run on every exit
    // path, capturing every frame this function itself presents.
    // db_sessionreport() is engine-side (engine/src/engine.c), declared
    // in build.h -- same call convention as rotspr_report().
    db_sessionreport();
#ifdef __AMIGA__
    { extern void duke_fps_session(const char *); duke_fps_session("session"); }
#endif

    Shutdown();

    if(*t != 0)
    {
        if (!(t[0] == ' ' && t[1] == 0)) {
            wm_msgbox("Duke3D Vamped", "%s", t);
        }
    }

    uninitgroupfile();

    exit(0);
}




short inputloc = 0;
short strget(short x,short y,char *t,short dalen,short c)
{
    short ch, sh, didinput = 0;

    while((ch = KB_Getch()) != 0)
    {
        if(ch == asc_BackSpace)
        {
            if( inputloc > 0 )
            {
                inputloc--;
                *(t+inputloc) = 0;
            }
        }
        else
        {
            if(ch == asc_Enter)
            {
                KB_ClearKeyDown(sc_Enter);
                KB_ClearKeyDown(sc_kpad_Enter);
                return (1);
            }
            else if(ch == asc_Escape)
            {
                KB_ClearKeyDown(sc_Escape);
                return (-1);
            }
            else if ( ch >= 32 && inputloc < dalen && ch < 127)
            {
                ch = Btoupper(ch);
                if (!(c & STRGET_NUMERIC) || (ch >= '0' && ch <= '9')) {
                    *(t+inputloc) = ch;
                    *(t+inputloc+1) = 0;
                    inputloc++;
                }
                didinput = 1;
            }
        }
    }

    if (!(c & STRGET_NOCONTROLLER) && !didinput)
    {
        extern UserInput uinfo;  // menues.c
        if (uinfo.button0) return (1);
        else if (uinfo.button1) return (-1);
    }

    sh = (signed char)(c & 255);
    if( c & STRGET_NOECHO ) return(0);
    if( c & STRGET_PASSWORD )
    {
        char b[41];
        int ii;
        for(ii=0;ii<inputloc;ii++)
            b[ii] = '*';
        b[ii] = 0;
        x = gametext(x,y,b,sh,2+8+16);
    }
    else x = gametext(x,y,t,sh,2+8+16);
    sh = 4-(sintable[(totalclock<<4)&2047]>>11);
    rotatesprite((x+8)<<16,(y+4)<<16,32768L,0,SPINNINGNUKEICON+((totalclock>>3)%7),sh,0,2+8,0,0,xdim-1,ydim-1);

    return (0);
}

void typemode(void)
{
     short ch, hitstate, i, j;

     if( ps[myconnectindex].gm&MODE_SENDTOWHOM )
     {
          if(sendmessagecommand != -1 || ud.multimode < 3 || movesperpacket == 4)
          {
                tempbuf[0] = 4;
                tempbuf[2] = 0;
                recbuf[0]  = 0;

                if(ud.multimode < 3)
                     sendmessagecommand = 2;

                snprintf(recbuf, sizeof(recbuf), "%s: %s", ud.user_name[myconnectindex], typebuf);
                j = strlen(recbuf);
                memcpy(tempbuf+2,recbuf,j+1);

                if(sendmessagecommand >= ud.multimode || movesperpacket == 4)
                {
                     tempbuf[1] = 255;
                     for(ch=connecthead;ch >= 0;ch=connectpoint2[ch])
                     {
                          if (ch != myconnectindex) sendpacket(ch,tempbuf,j+2);
                          if ((!networkmode) && (myconnectindex != connecthead)) break; //slaves in M/S mode only send to master
                     }
                     adduserquote(recbuf);
                     quotebot += 8;
                     quotebotgoal = quotebot;
                }
                else if(sendmessagecommand >= 0)
                {
                     tempbuf[1] = (char)sendmessagecommand;
                     if ((!networkmode) && (myconnectindex != connecthead))
                          sendmessagecommand = connecthead;
                     sendpacket(sendmessagecommand,(unsigned char *)tempbuf,j+2);
                }

                sendmessagecommand = -1;
                ps[myconnectindex].gm &= ~(MODE_TYPE|MODE_SENDTOWHOM);
          }
          else if(sendmessagecommand == -1)
          {
                j = 50;
                gametext(320>>1,j,"SEND MESSAGE TO...",0,2+8+16); j += 8;
                for(i=connecthead;i>=0;i=connectpoint2[i])
                {
                     if (i == myconnectindex)
                     {
                         minitextshade((320>>1)-40+1,j+1,"A/ENTER - ALL",26,0,2+8+16);
                         minitext((320>>1)-40,j,"A/ENTER - ALL",0,2+8+16); j += 7;
                     }
                     else
                     {
                         sprintf(buf,"      %d - %s",i+1,ud.user_name[i]);
                         minitextshade((320>>1)-40-6+1,j+1,buf,26,0,2+8+16);
                         minitext((320>>1)-40-6,j,buf,0,2+8+16); j += 7;
                     }
                }
                minitextshade((320>>1)-40-4+1,j+1,"    ESC - Abort",26,0,2+8+16);
                minitext((320>>1)-40-4,j,"    ESC - Abort",0,2+8+16); j += 7;

                if (ud.screen_size > 0) j = 200-45; else j = 200-8;
                gametext(320>>1,j,typebuf,0,2+8+16);

                if( KB_KeyWaiting() )
                {
                     i = KB_GetCh();

                     if(i == 'A' || i == 'a' || i == 13)
                          sendmessagecommand = ud.multimode;
                     else if(i >= '1' || i <= (ud.multimode + '1') )
                          sendmessagecommand = i - '1';
                     else
                     {
                        sendmessagecommand = ud.multimode;
                          if(i == 27)
                          {
                              ps[myconnectindex].gm &= ~(MODE_TYPE|MODE_SENDTOWHOM);
                              sendmessagecommand = -1;
                          }
                          else
                          typebuf[0] = 0;
                     }

                     KB_ClearKeyDown(sc_1);
                     KB_ClearKeyDown(sc_2);
                     KB_ClearKeyDown(sc_3);
                     KB_ClearKeyDown(sc_4);
                     KB_ClearKeyDown(sc_5);
                     KB_ClearKeyDown(sc_6);
                     KB_ClearKeyDown(sc_7);
                     KB_ClearKeyDown(sc_8);
                     KB_ClearKeyDown(sc_A);
                     KB_ClearKeyDown(sc_Escape);
                     KB_ClearKeyDown(sc_Enter);
                }
          }
     }
     else
     {
          if(ud.screen_size > 0) j = 200-45; else j = 200-8;
          hitstate = strget(320>>1,j,typebuf,30,STRGET_SHADE(1)|STRGET_NOCONTROLLER);

          if(hitstate == 1)
          {
                KB_ClearKeyDown(sc_Enter);
                ps[myconnectindex].gm |= MODE_SENDTOWHOM;
          }
          else if(hitstate == -1)
                ps[myconnectindex].gm &= ~(MODE_TYPE|MODE_SENDTOWHOM);
          else pub = NUMPAGES;
     }
}

void moveclouds(void)
{
    if( totalclock > cloudtotalclock || totalclock < (cloudtotalclock-7))
    {
        short i;

        cloudtotalclock = totalclock+6;

        for(i=0;i<numclouds;i++)
        {
            cloudx[i] += (sintable[(ps[screenpeek].ang+512)&2047]>>9);
            cloudy[i] += (sintable[ps[screenpeek].ang&2047]>>9);

            sector[clouds[i]].ceilingxpanning = cloudx[i]>>6;
            sector[clouds[i]].ceilingypanning = cloudy[i]>>6;
        }
    }
}

/*
 * Set for a front-end menu: the menu is drawn over the tiled wall instead of
 * over a live 3D scene. The demo behind the menu cost a full displayrooms()
 * plus the whole HUD every frame, for a picture nobody is watching, while the
 * menu is the thing the player is trying to use. Owner's call (2026-08-23):
 * "vi behöver inte visa demot som kör i bakgrunden, det är viktigare att
 * menyerna är snabba och snärtiga".
 *
 * Only when a DEMO would be behind it. The in-game pause menu keeps the
 * player's own scene, which is theirs to look at.
 */
int menu_staticbg = 0;

void displayrest(int smoothratio)
{
    int a, i, j;
    unsigned char fader=0,fadeg=0,fadeb=0,fadef=0,tintr=0,tintg=0,tintb=0,tintf=0,dotint=0;

    DUKEPROF_REGION(PROF_HUD);

    struct player_struct *pp;
    walltype *wal;
    int cposx,cposy,cang;

    pp = &ps[screenpeek];

    // this takes care of fullscreen tint for OpenGL
    if (POLYMOST_RENDERMODE_POLYGL()) {
        if (pp->palette == waterpal) tintr=0,tintg=0,tintb=63,tintf=8;
        else if (pp->palette == slimepal) tintr=0,tintg=63,tintb=0,tintf=8;
    }

    // this does pain tinting etc from the CON
    if( pp->pals_time >= 0 && pp->loogcnt == 0) // JBF 20040101: pals_time > 0 now >= 0
    {
        fader = pp->pals[0];
        fadeg = pp->pals[1];
        fadeb = pp->pals[2];
        fadef = pp->pals_time;
        restorepalette = 1;     // JBF 20040101
        dotint = 1;
    }
    // reset a normal palette
    else if( restorepalette )
    {
        //setbrightness(ud.brightness>>2,&pp->palette[0],0);
        setgamepalette(pp,pp->palette,0);
        restorepalette = 0;
    }
    // loogies courtesy of being snotted on
    else if(pp->loogcnt > 0) {
        //palto(0,64,0,(pp->loogcnt>>1)+128);
        fader = 0;
        fadeg = 64;
        fadeb = 0;
        fadef = pp->loogcnt>>1;
        dotint = 1;
    }
    if (fadef > tintf) {
        tintr = fader;
        tintg = fadeg;
        tintb = fadeb;
        tintf = fadef;
    }

    if(ud.show_help)
    {
        switch(ud.show_help)
        {
            case 1:
                rotatesprite(0,0,65536L,0,TEXTSTORY,0,0,10+16+64, 0,0,xdim-1,ydim-1);
                break;
            case 2:
                rotatesprite(0,0,65536L,0,F1HELP,0,0,10+16+64, 0,0,xdim-1,ydim-1);
                break;
        }
        if (tintf > 0 || dotint) palto(tintr,tintg,tintb,tintf|128);
        return;
    }

    i = pp->cursectnum;

    show2dsector[i>>3] |= (1<<(i&7));
    wal = &wall[sector[i].wallptr];
    for(j=sector[i].wallnum;j>0;j--,wal++)
    {
        i = wal->nextsector;
        if (i < 0) continue;
        if (wal->cstat&0x0071) continue;
        if (wall[wal->nextwall].cstat&0x0071) continue;
        if (sector[i].lotag == 32767) continue;
        if (sector[i].ceilingz >= sector[i].floorz) continue;
        show2dsector[i>>3] |= (1<<(i&7));
    }

    if(ud.camerasprite == -1 && !menu_staticbg)
    {
        if( ud.overhead_on != 2 )
        {
            if(pp->newowner >= 0)
                cameratext(pp->newowner);
            else
            {
                displayweapon(screenpeek);
                if(pp->over_shoulder_on == 0 )
                    displaymasks(screenpeek);
            }
            moveclouds();
        }

        if( ud.overhead_on > 0 )
        {
                smoothratio = min(max(smoothratio,0),65536);
                dointerpolations(smoothratio);
                if( ud.scrollmode == 0 )
                {
                     if(pp->newowner == -1)
                     {
                         if (screenpeek == myconnectindex && numplayers > 1)
                         {
                             cposx = omyx+mulscale16((int)(myx-omyx),smoothratio);
                             cposy = omyy+mulscale16((int)(myy-omyy),smoothratio);
                             cang = omyang+mulscale16((int)(((myang+1024-omyang)&2047)-1024),smoothratio);
                         }
                         else
                         {
                              cposx = pp->oposx+mulscale16((int)(pp->posx-pp->oposx),smoothratio);
                              cposy = pp->oposy+mulscale16((int)(pp->posy-pp->oposy),smoothratio);
                              cang = pp->oang+mulscale16((int)(((pp->ang+1024-pp->oang)&2047)-1024),smoothratio);
                         }
                    }
                    else
                    {
                        cposx = pp->oposx;
                        cposy = pp->oposy;
                        cang = pp->oang;
                    }
                }
                else
                {

                     ud.fola += ud.folavel>>3;
                     ud.folx += (ud.folfvel*sintable[(512+2048-ud.fola)&2047])>>14;
                     ud.foly += (ud.folfvel*sintable[(512+1024-512-ud.fola)&2047])>>14;

                     cposx = ud.folx;
                     cposy = ud.foly;
                     cang = ud.fola;
                }

                if(ud.overhead_on == 2)
                {
                    clearview(0L);
                    drawmapview(cposx,cposy,pp->zoom,cang);
                }
                drawoverheadmap( cposx,cposy,pp->zoom,cang);

                restoreinterpolations();

                if(ud.overhead_on == 2)
                {
                    if(ud.screen_size > 0)
                    {
                        a = 159;
                        a += tilesizy[BOTTOMSTATUSBAR] - mulscale16(tilesizy[BOTTOMSTATUSBAR], sbarscale);
                    }
                    else a = 194;

                    minitext(1,a-6,volume_names[ud.volume_number],0,2+8+16);
                    minitext(1,a,level_names[ud.volume_number*11 + ud.level_number],0,2+8+16);
                }
        }
    }

    if (!menu_staticbg) coolgaugetext(screenpeek);
#ifdef __AMIGA__
    /*
     * FPS on screen: momentary (this frame) and the running session average,
     * top right, minitext. DUKEOSD=0 turns it off.
     *
     * Cost: two minitext strings of ~9 characters. minitext goes through
     * rotatesprite's masked-vertical path -- the same one the whole HUD
     * already uses at ~390k columns per lap -- so this adds roughly 20
     * columns per frame against that. Measured against DUKEOSD=0 before
     * being left on by default.
     *
     * `momentary` is smoothed over 8 frames on purpose: a per-frame figure
     * from a 20-40 ms frame flickers through a 10 fps range and is unreadable
     * on a moving display.
     */
    /*
     * Hidden while a menu holds the screen, not merely frozen: with the
     * accounting skipped the pair sits at whatever it read on the way in,
     * and a stale "17 FPS / 1 AVG" over a menu is worse than no reading at
     * all. The owner's ask was not to count menu frames; not showing them a
     * number for frames nobody counted follows from it.
     */
    if (dukeosd && !menu_staticbg && !(ps[myconnectindex].gm & MODE_MENU)) {
        extern void duke_fps_now(unsigned int *cur, unsigned int *avg);
        unsigned int cur = 0, avg = 0;
        char fbuf[16];
        /* Right-aligned, with the same inset from the top edge as from the
           right edge. minitext advances 4 per glyph and 5 for a space, so
           the width is measured rather than guessed: "100.0 FPS" is four
           pixels wider than "30.8 FPS" and a fixed x would let the wider
           one drift off the edge. */
        const int margin = 2;

        /* Whole frames, rounded: both figures arrive in tenths, and a
           tenth that changes four times a second is noise on a display you
           are trying to read while moving. */
        /*
         * While the level is warming up there is no reading to show: the
         * counters are deliberately not running (engine/src/amilayer.c,
         * duke_fps_warming), because a frame that stops to build sheets is
         * not a frame rate. Say so rather than print the stale pair from the
         * previous level or a number nobody should trust.
         */
        {
            extern int duke_fps_warming;

            if (duke_fps_warming) {
                Bstrcpy(fbuf, "WARMING UP");
                minitext(320 - margin - minitextwidth(fbuf), margin, fbuf, 0,
                    2+8+16+128);
            } else {
                duke_fps_now(&cur, &avg);
                Bsnprintf(fbuf, sizeof(fbuf), "%u FPS", (cur + 5u) / 10u);
                minitext(320 - margin - minitextwidth(fbuf), margin, fbuf, 0,
                    2+8+16+128);
                Bsnprintf(fbuf, sizeof(fbuf), "%u AVG", (avg + 5u) / 10u);
                minitext(320 - margin - minitextwidth(fbuf), margin + 7, fbuf, 0,
                    2+8+16+128);
            }
        }
    }
#endif
    operatefta();

    if( (KB_KeyPressed(sc_Escape) || BUTTON(gamefunc_Show_Menu)) && ud.overhead_on == 0
        && ud.show_help == 0
        && ps[myconnectindex].newowner == -1)
    {
        if( (ps[myconnectindex].gm&MODE_MENU) == MODE_MENU && current_menu < 51)
        {
            KB_ClearKeyDown(sc_Escape);
            CONTROL_ClearButton(gamefunc_Show_Menu);
            ps[myconnectindex].gm &= ~MODE_MENU;
            if(ud.multimode < 2 && ud.recstat != 2)
            {
                ready2send = 1;
                totalclock = ototalclock;
                cameraclock = totalclock;
                cameradist = 65536L;
            }
            walock[TILE_SAVESHOT] = 199;
            vscrn();
        }
        else if( (ps[myconnectindex].gm&MODE_MENU) != MODE_MENU &&
            ps[myconnectindex].newowner == -1 &&
            (ps[myconnectindex].gm&MODE_TYPE) != MODE_TYPE)
        {
            KB_ClearKeyDown(sc_Escape);
            CONTROL_ClearButton(gamefunc_Show_Menu);
            FX_StopAllSounds();
            clearsoundlocks();

            intomenusounds();

            ps[myconnectindex].gm |= MODE_MENU;

            if(ud.multimode < 2 && ud.recstat != 2) ready2send = 0;

            if(ps[myconnectindex].gm&MODE_GAME) cmenu(50);
            else cmenu(0);
            screenpeek = myconnectindex;
        }
    }

    if(ps[myconnectindex].newowner == -1 && ud.overhead_on == 0 && ud.crosshair
       && ud.camerasprite == -1 && !menu_staticbg)
        rotatesprite((160-(ps[myconnectindex].look_ang>>1))<<16,100L<<16,65536L,0,CROSSHAIR,0,0,2+1,windowx1,windowy1,windowx2,windowy2);

    if(ps[myconnectindex].gm&MODE_TYPE)
        typemode();
    else
        menus();

    if( ud.pause_on==1 && (ps[myconnectindex].gm&MODE_MENU) == 0 )
        menutext(160,100,0,0,"GAME PAUSED");

    if(ud.coords)
        coords(screenpeek);
    /*
     * The stock top-left counter (tics(), printext256 at windowx1/windowy1)
     * is gone: the on-screen block below is the fps display now, and two of
     * them in different corners disagreeing by a frame is worse than one.
     * ud.tickrate keeps its cfg entry and its key toggle; it just has
     * nothing to draw. DUKEOSD=0 hides the new one.
     */

    // JBF 20040124: display level stats in screen corner
    if(ud.levelstats && (ps[myconnectindex].gm&MODE_MENU) == 0) {
        if (ud.screen_size > 0)
        {
            i = 159;
            i += tilesizy[BOTTOMSTATUSBAR] - mulscale16(tilesizy[BOTTOMSTATUSBAR], sbarscale);
        }
        else i = 194;
        if (ud.overhead_on == 2) i -= 6+6+4;

                    // minitext(1,a+6,volume_names[ud.volume_number],0,2+8+16);
                    // minitext(1,a+12,level_names[ud.volume_number*11 + ud.level_number],0,2+8+16);

        sprintf(buf,"Time: %d:%02d",
            (ps[myconnectindex].player_par/(26*60)),
            (ps[myconnectindex].player_par/26)%60);
        minitext(1,i-6-6,buf,0,2+8+16);

        if(ud.player_skill > 3 )
            sprintf(buf,"Kills: %d",ps[myconnectindex].actors_killed);
        else
            sprintf(buf,"Kills: %d/%d",ps[myconnectindex].actors_killed,
                ps[myconnectindex].max_actors_killed>ps[myconnectindex].actors_killed?
                ps[myconnectindex].max_actors_killed:ps[myconnectindex].actors_killed);
        minitext(1,i-6,buf,0,2+8+16);

        sprintf(buf,"Secrets: %d/%d", ps[myconnectindex].secret_rooms,ps[myconnectindex].max_secret_rooms);
        minitext(1,i,buf,0,2+8+16);
    }
    if (tintf > 0 || dotint) palto(tintr,tintg,tintb,tintf|128);
}


void view(struct player_struct *pp, int *vx, int *vy,int *vz,short *vsectnum, short ang, short horiz)
{
     spritetype *sp;
     int i, nx, ny, nz, hx, hy, hitx, hity, hitz;
     short bakcstat, hitsect, hitwall, hitsprite, daang;

     nx = (sintable[(ang+1536)&2047]>>4);
     ny = (sintable[(ang+1024)&2047]>>4);
     nz = (horiz-100)*128;

     sp = &sprite[pp->i];

     bakcstat = sp->cstat;
     sp->cstat &= (short)~0x101;

     updatesectorz(*vx,*vy,*vz,vsectnum);
     hitscan(*vx,*vy,*vz,*vsectnum,nx,ny,nz,&hitsect,&hitwall,&hitsprite,&hitx,&hity,&hitz,CLIPMASK1);

     if(*vsectnum < 0)
     {
        sp->cstat = bakcstat;
        return;
     }

     hx = hitx-(*vx); hy = hity-(*vy);
     if (klabs(nx)+klabs(ny) > klabs(hx)+klabs(hy))
     {
         *vsectnum = hitsect;
         if (hitwall >= 0)
         {
             daang = getangle(wall[wall[hitwall].point2].x-wall[hitwall].x,
                                    wall[wall[hitwall].point2].y-wall[hitwall].y);

             i = nx*sintable[daang]+ny*sintable[(daang+1536)&2047];
             if (klabs(nx) > klabs(ny)) hx -= mulscale28(nx,i);
                                          else hy -= mulscale28(ny,i);
         }
         else if (hitsprite < 0)
         {
             if (klabs(nx) > klabs(ny)) hx -= (nx>>5);
                                          else hy -= (ny>>5);
         }
         if (klabs(nx) > klabs(ny)) i = divscale16(hx,nx);
                                      else i = divscale16(hy,ny);
         if (i < cameradist) cameradist = i;
     }
     *vx = (*vx)+mulscale16(nx,cameradist);
     *vy = (*vy)+mulscale16(ny,cameradist);
     *vz = (*vz)+mulscale16(nz,cameradist);

     cameradist = min(cameradist+((totalclock-cameraclock)<<10),65536);
     cameraclock = totalclock;

     updatesectorz(*vx,*vy,*vz,vsectnum);

     sp->cstat = bakcstat;
}

    //REPLACE FULLY
/*
 * The tiled wall, unconditionally full-screen.
 *
 * drawbackground() cannot serve here: while a demo is playing (ud.recstat
 * == 2) it takes its WINDOWED branch and fills only the border around the
 * 3D view, because it assumes a game is being rendered underneath. This is
 * for the case where nothing is rendered underneath at all.
 */
void drawmenubackground(void)
{
    short dapicnum = BIGHOLE;
    int x, y;

    flushperms();

    if (tilesizx[dapicnum] == 0 || tilesizy[dapicnum] == 0) {
        pus = pub = NUMPAGES;
        clearallviews(0);
        return;
    }

    for (y = 0; y < ydim; y += tilesizy[dapicnum])
        for (x = 0; x < xdim; x += tilesizx[dapicnum])
            rotatesprite(x<<16, y<<16, 65536L, 0, dapicnum, 8, 0,
                8+16+64+128, 0, 0, xdim-1, ydim-1);
}

void drawbackground(void)
{
    short dapicnum;
    int x,y,x1,y1,x2,y2,rx;
#define ROUND16(f) (((f)>>16)+(((f)&0x8000)>>15))

    flushperms();

    switch(ud.m_volume_number)
    {
        default:dapicnum = BIGHOLE;break;
        case 1:dapicnum = BIGHOLE;break;
        case 2:dapicnum = BIGHOLE;break;
    }

    if (tilesizx[dapicnum] == 0 || tilesizy[dapicnum] == 0) {
        pus = pub = NUMPAGES;
        return;
    }

    y1 = 0; y2 = ydim;
    if( ready2send || (ps[myconnectindex].gm&MODE_GAME) || ud.recstat == 2 )
    {
        if(ud.coop != 1)
        {
            if (ud.multimode > 1) y1 += tilesizy[FRAGBAR];
            if (ud.multimode > 4) y1 += tilesizy[FRAGBAR];
            if (ud.multimode > 8) y1 += tilesizy[FRAGBAR];
            if (ud.multimode > 12) y1 += tilesizy[FRAGBAR];
        }
        y1 = scale(y1 * sbarscale, ydim, 200)>>16;
        if (ud.screen_size >= 8)
            y2 = ROUND16(scale(200<<16,ydim,200)-scale(tilesizy[BOTTOMSTATUSBAR] * sbarscale,ydim,200) + 32768);
    } else {
        // when not rendering a game, fullscreen wipe
        for(y=0;y<ydim;y+=tilesizy[dapicnum])
            for(x=0;x<xdim;x+=tilesizx[dapicnum])
                rotatesprite(x<<16,y<<16,65536L,0,dapicnum,8,0,8+16+64+128,0,0,xdim-1,ydim-1);
        return;
    }

    if(ud.screen_size > 8)
    {
        // across top
        for (y=y1-(y1%tilesizy[dapicnum]); y<windowy1; y+=tilesizy[dapicnum])
            for (x=0; x<xdim; x+=tilesizx[dapicnum])
                rotatesprite(x<<16,y<<16,65536L,0,dapicnum,8,0,8+16+64+128,0,y1,xdim-1,windowy1-1);

        // sides
        rx = windowx2-windowx2%tilesizx[dapicnum];
        for (y=windowy1-windowy1%tilesizy[dapicnum]; y<windowy2; y+=tilesizy[dapicnum])
            for (x=0; x<windowx1 || x+rx<xdim; x+=tilesizx[dapicnum]) {
                rotatesprite(x<<16,y<<16,65536L,0,dapicnum,8,0,8+16+64+128,0,windowy1,windowx1-1,windowy2);
                rotatesprite((x+rx)<<16,y<<16,65536L,0,dapicnum,8,0,8+16+64+128,windowx2+1,windowy1,xdim-1,windowy2);
            }

        // along bottom
        for (y=windowy2-(windowy2%tilesizy[dapicnum]); y<y2; y+=tilesizy[dapicnum])
            for (x=0; x<xdim; x+=tilesizx[dapicnum])
                rotatesprite(x<<16,y<<16,65536L,0,dapicnum,8,0,8+16+64+128,0,windowy2+1,xdim-1,y2-1);
    }

    // draw in the bits to the left and right of the status bar and fragbar
    if (ud.screen_size >= 8 || ud.multimode > 1) {
        int cl, cr, barw;
        barw = scale(320*sbarscale,ydim<<16,200*pixelaspect);
        cl = ((xdim<<16)-barw)>>17;
        cr = ((xdim<<16)+barw)>>17;

        for(y=0; y<y1; y+=tilesizy[dapicnum])
            for(x=0;x<=xdim-1; x+=tilesizx[dapicnum]) {
                if (x<cl)
                    rotatesprite(x<<16,y<<16,65536L,0,dapicnum,8,0,8+16+64+128,0,0,cl,y1);
                else if (x+tilesizx[dapicnum]>cr)
                    rotatesprite(x<<16,y<<16,65536L,0,dapicnum,8,0,8+16+64+128,cr,0,xdim-1,y1);
            }

        if (ud.screen_size >= 8)
            for(y=y2-y2%tilesizy[dapicnum]; y<ydim-1; y+=tilesizy[dapicnum])
                for(x=0;x<=xdim-1; x+=tilesizx[dapicnum]) {
                    if (x<cl)
                        rotatesprite(x<<16,y<<16,65536L,0,dapicnum,8,0,8+16+64+128,0,y2,cl,ydim-1);
                    else if (x+tilesizx[dapicnum]>cr)
                        rotatesprite(x<<16,y<<16,65536L,0,dapicnum,8,0,8+16+64+128,cr,y2,xdim-1,ydim-1);
                }
    }

     if(ud.screen_size > 8)
     {
          y = 0;
          if(ud.coop != 1)
          {
             if (ud.multimode > 1) y += 8;
             if (ud.multimode > 4) y += 8;
          }

          x1 = max(windowx1-4,0);
          y1 = max(windowy1-4,y);
          x2 = min(windowx2+4,xdim-1);
          y2 = min(windowy2+4,scale(ydim,200-mulscale16(tilesizy[BOTTOMSTATUSBAR], sbarscale),200)-1);

          for(y=y1+4;y<y2-4;y+=64)
          {
                rotatesprite(x1<<16,y<<16,65536L,0,VIEWBORDER,0,0,8+16+64+128,x1,y1,x2,y2);
                rotatesprite((x2+1)<<16,(y+64)<<16,65536L,1024,VIEWBORDER,0,0,8+16+64+128,x1,y1,x2,y2);
          }

          for(x=x1+4;x<x2-4;x+=64)
          {
                rotatesprite((x+64)<<16,y1<<16,65536L,512,VIEWBORDER,0,0,8+16+64+128,x1,y1,x2,y2);
                rotatesprite(x<<16,(y2+1)<<16,65536L,1536,VIEWBORDER,0,0,8+16+64+128,x1,y1,x2,y2);
          }

          rotatesprite(x1<<16,y1<<16,65536L,0,VIEWBORDER+1,0,0,8+16+64+128,x1,y1,x2,y2);
          rotatesprite((x2+1)<<16,y1<<16,65536L,512,VIEWBORDER+1,0,0,8+16+64+128,x1,y1,x2,y2);
          rotatesprite((x2+1)<<16,(y2+1)<<16,65536L,1024,VIEWBORDER+1,0,0,8+16+64+128,x1,y1,x2,y2);
          rotatesprite(x1<<16,(y2+1)<<16,65536L,1536,VIEWBORDER+1,0,0,8+16+64+128,x1,y1,x2,y2);
     }

     pus = pub = NUMPAGES;
}


// Floor Over Floor

// If standing in sector with SE42
// then draw viewing to SE41 and raise all =hi SE43 cielings.

// If standing in sector with SE43
// then draw viewing to SE40 and lower all =hi SE42 floors.

// If standing in sector with SE44
// then draw viewing to SE40.

// If standing in sector with SE45
// then draw viewing to SE41.

#ifdef __AMIGA__
#define se40code(x,y,z,a,h,smoothratio)
#else
#define FOFTILE 13
#define FOFTILEX 32
#define FOFTILEY 32
int tempsectorz[MAXSECTORS];
int tempsectorpicnum[MAXSECTORS];
//short tempcursectnum;

void SE40_Draw(int spnum,int x,int y,int z,short a,short h,int smoothratio)
{
 int i=0,j=0,k=0;
 int floor1=0,floor2=0,ok=0,fofmode=0;
 int offx,offy;

 if(sprite[spnum].ang!=512) return;

 i = FOFTILE;    //Effect TILE
 if (!(gotpic[i>>3]&(1<<(i&7)))) return;
 gotpic[i>>3] &= ~(1<<(i&7));

 floor1=spnum;

 if(sprite[spnum].lotag==42) fofmode=40;
 if(sprite[spnum].lotag==43) fofmode=41;
 if(sprite[spnum].lotag==44) fofmode=40;
 if(sprite[spnum].lotag==45) fofmode=41;

// fofmode=sprite[spnum].lotag-2;

// sectnum=sprite[j].sectnum;
// sectnum=cursectnum;
 ok++;

/*  recursive?
 for(j=0;j<MAXSPRITES;j++)
 {
  if(
     sprite[j].sectnum==sectnum &&
     sprite[j].picnum==1 &&
     sprite[j].lotag==110
    ) { DrawFloorOverFloor(j); break;}
 }
*/

// if(ok==0) { Message("no fof",RED); return; }

 for(j=0;j<MAXSPRITES;j++)
 {
  if(
     sprite[j].picnum==1 &&
     sprite[j].lotag==fofmode &&
     sprite[j].hitag==sprite[floor1].hitag
    ) { floor1=j; fofmode=sprite[j].lotag; ok++; break;}
 }
// if(ok==1) { Message("no floor1",RED); return; }

 if(fofmode==40) k=41; else k=40;

 for(j=0;j<MAXSPRITES;j++)
 {
  if(
     sprite[j].picnum==1 &&
     sprite[j].lotag==k &&
     sprite[j].hitag==sprite[floor1].hitag
    ) {floor2=j; ok++; break;}
 }

// if(ok==2) { Message("no floor2",RED); return; }

 for(j=0;j<MAXSPRITES;j++)  // raise ceiling or floor
 {
  if(sprite[j].picnum==1 &&
     sprite[j].lotag==k+2 &&
     sprite[j].hitag==sprite[floor1].hitag
    )
    {
     if(k==40)
     {tempsectorz[sprite[j].sectnum]=sector[sprite[j].sectnum].floorz;
      sector[sprite[j].sectnum].floorz+=(((z-sector[sprite[j].sectnum].floorz)/32768)+1)*32768;
      tempsectorpicnum[sprite[j].sectnum]=sector[sprite[j].sectnum].floorpicnum;
      sector[sprite[j].sectnum].floorpicnum=13;
     }
     if(k==41)
     {tempsectorz[sprite[j].sectnum]=sector[sprite[j].sectnum].ceilingz;
      sector[sprite[j].sectnum].ceilingz+=(((z-sector[sprite[j].sectnum].ceilingz)/32768)-1)*32768;
      tempsectorpicnum[sprite[j].sectnum]=sector[sprite[j].sectnum].ceilingpicnum;
      sector[sprite[j].sectnum].ceilingpicnum=13;
     }
    }
 }

 i=floor1;
 offx=x-sprite[i].x;
 offy=y-sprite[i].y;
 i=floor2;
 drawrooms(offx+sprite[i].x,offy+sprite[i].y,z,a,h,sprite[i].sectnum);
 animatesprites(x,y,a,smoothratio);
 drawmasks();

 for(j=0;j<MAXSPRITES;j++)  // restore ceiling or floor
 {
  if(sprite[j].picnum==1 &&
     sprite[j].lotag==k+2 &&
     sprite[j].hitag==sprite[floor1].hitag
    )
    {
     if(k==40)
     {sector[sprite[j].sectnum].floorz=tempsectorz[sprite[j].sectnum];
      sector[sprite[j].sectnum].floorpicnum=tempsectorpicnum[sprite[j].sectnum];
     }
     if(k==41)
     {sector[sprite[j].sectnum].ceilingz=tempsectorz[sprite[j].sectnum];
      sector[sprite[j].sectnum].ceilingpicnum=tempsectorpicnum[sprite[j].sectnum];
     }
    }// end if
 }// end for

} // end SE40




void se40code(int x,int y,int z,int a,int h, int smoothratio)
{
    int i;

    i = headspritestat[15];
    while(i >= 0)
    {
        switch(sprite[i].lotag)
        {
//            case 40:
//            case 41:
//                SE40_Draw(i,x,y,a,smoothratio);
//                break;
            case 42:
            case 43:
            case 44:
            case 45:
                if(ps[screenpeek].cursectnum == sprite[i].sectnum)
                    SE40_Draw(i,x,y,z,a,h,smoothratio);
                break;
        }
        i = nextspritestat[i];
    }
}
#endif

static int oyrepeat=-1;

void displayrooms(short snum,int smoothratio)
{
    int cposx,cposy,cposz,dst,j,fz,cz;
    short sect, cang, k, choriz;
    struct player_struct *p;
    int tposx,tposy,i;
    short tang;
    int tiltcx,tiltcy,tiltcs=0; // JBF 20030807

    // The whole 3D view. drawrooms(), animatesprites() and drawmasks() open
    // their own regions inside this one, so what is left here is the setup
    // this function does itself: interpolation, camera placement, se40code.
    DUKEPROF_REGION(PROF_WORLD);

    p = &ps[snum];

    if(pub > 0)
    {
        drawbackground();
        pub = 0;
    }

    if( ud.overhead_on == 2 || ud.show_help || p->cursectnum == -1)
        return;

    smoothratio = min(max(smoothratio,0),65536);

    visibility = p->visibility;

    if(ud.pause_on || ps[snum].on_crane > -1) smoothratio = 65536;

    sect = p->cursectnum;
    if(sect < 0 || sect >= MAXSECTORS) return;

    dointerpolations(smoothratio);

    animatecamsprite();

    if(ud.camerasprite >= 0)
    {
        spritetype *s;

        s = &sprite[ud.camerasprite];

        if(s->yvel < 0) s->yvel = -100;
        else if(s->yvel > 199) s->yvel = 300;

        cang = hittype[ud.camerasprite].tempang+mulscale16((int)(((s->ang+1024-hittype[ud.camerasprite].tempang)&2047)-1024),smoothratio);

        se40code(s->x,s->y,s->z,cang,s->yvel,smoothratio);

        drawrooms(s->x,s->y,s->z-(4<<8),cang,s->yvel,s->sectnum);
        animatesprites(s->x,s->y,cang,smoothratio);
        drawmasks();
    }
    else
    {
        i = divscale22(1,sprite[p->i].yrepeat+28);
        if (i != oyrepeat)
        {
            oyrepeat = i;
            setaspect(oyrepeat,yxaspect);
        }

        if(screencapt)
        {
            walock[TILE_SAVESHOT] = 199;
            if (waloff[TILE_SAVESHOT] == 0)
                allocache((void **)&waloff[TILE_SAVESHOT],200*320,&walock[TILE_SAVESHOT]);
            setviewtotile(TILE_SAVESHOT,200L,320L);
        }
        else if( POLYMOST_RENDERMODE_CLASSIC() && ( ( ud.screen_tilting && p->rotscrnang ) || ud.detail==0 ) )
        {
                if (ud.screen_tilting) tang = p->rotscrnang; else tang = 0;

        if (xres <= 320 && yres <= 240) {   // JBF 20030807: Increased tilted-screen quality
            tiltcs = 1;
            tiltcx = 320;
            tiltcy = 200;
        } else {
            tiltcs = 2;
            tiltcx = 640;
            tiltcy = 480;
        }

                walock[TILE_TILT] = 255;
                if (waloff[TILE_TILT] == 0)
                    allocache((void **)&waloff[TILE_TILT],tiltcx*tiltcx,&walock[TILE_TILT]);
                if ((tang&1023) == 0)
                    setviewtotile(TILE_TILT,tiltcy>>(1-ud.detail),tiltcx>>(1-ud.detail));
                else
                    setviewtotile(TILE_TILT,tiltcx>>(1-ud.detail),tiltcx>>(1-ud.detail));
                if ((tang&1023) == 512)
                {     //Block off unscreen section of 90¯ tilted screen
                    j = ((tiltcx-(60*tiltcs))>>(1-ud.detail));
                    for(i=((60*tiltcs)>>(1-ud.detail))-1;i>=0;i--)
                    {
                        startumost[i] = 1; startumost[i+j] = 1;
                        startdmost[i] = 0; startdmost[i+j] = 0;
                    }
                }

                i = (tang&511); if (i > 256) i = 512-i;
                i = sintable[i+512]*8 + sintable[i]*5L;
                setaspect(i>>1,yxaspect);
        }

          if ( (snum == myconnectindex) && (numplayers > 1) )
                  {
                                cposx = omyx+mulscale16((int)(myx-omyx),smoothratio);
                                cposy = omyy+mulscale16((int)(myy-omyy),smoothratio);
                                cposz = omyz+mulscale16((int)(myz-omyz),smoothratio);
                                cang = omyang+mulscale16((int)(((myang+1024-omyang)&2047)-1024),smoothratio);
                                choriz = omyhoriz+omyhorizoff+mulscale16((int)(myhoriz+myhorizoff-omyhoriz-omyhorizoff),smoothratio);
                                sect = mycursectnum;
                  }
                  else
                  {
                                cposx = p->oposx+mulscale16((int)(p->posx-p->oposx),smoothratio);
                                cposy = p->oposy+mulscale16((int)(p->posy-p->oposy),smoothratio);
                                cposz = p->oposz+mulscale16((int)(p->posz-p->oposz),smoothratio);
                                cang = p->oang+mulscale16((int)(((p->ang+1024-p->oang)&2047)-1024),smoothratio);
                                choriz = p->ohoriz+p->ohorizoff+mulscale16((int)(p->horiz+p->horizoff-p->ohoriz-p->ohorizoff),smoothratio);
                  }
                  cang += p->look_ang;

                  if (p->newowner >= 0)
                  {
                                cang = p->ang+p->look_ang;
                                choriz = p->horiz+p->horizoff;
                                cposx = p->posx;
                                cposy = p->posy;
                                cposz = p->posz;
                                sect = sprite[p->newowner].sectnum;
                                smoothratio = 65536L;
                  }

                  else if( p->over_shoulder_on == 0 )
                                cposz += p->opyoff+mulscale16((int)(p->pyoff-p->opyoff),smoothratio);
                  else view(p,&cposx,&cposy,&cposz,&sect,cang,choriz);

        cz = hittype[p->i].ceilingz;
        fz = hittype[p->i].floorz;

        if(earthquaketime > 0 && p->on_ground == 1)
        {
            cposz += 256-(((earthquaketime)&1)<<9);
            cang += (2-((earthquaketime)&2))<<2;
        }

        if(sprite[p->i].pal == 1) cposz -= (18<<8);

        if(p->newowner >= 0)
            choriz = 100+sprite[p->newowner].shade;
        else if(p->spritebridge == 0)
        {
            if( cposz < ( p->truecz + (4<<8) ) ) cposz = cz + (4<<8);
            else if( cposz > ( p->truefz - (4<<8) ) ) cposz = fz - (4<<8);
        }

        if (sect >= 0)
        {
            getzsofslope(sect,cposx,cposy,&cz,&fz);
            if (cposz < cz+(4<<8)) cposz = cz+(4<<8);
            if (cposz > fz-(4<<8)) cposz = fz-(4<<8);
        }

        if(choriz > 299) choriz = 299;
        else if(choriz < -99) choriz = -99;

        se40code(cposx,cposy,cposz,cang,choriz,smoothratio);

        if ((gotpic[MIRROR>>3]&(1<<(MIRROR&7))) > 0)
        {
            dst = 0x7fffffff; i = 0;
            for(k=0;k<mirrorcnt;k++)
            {
                j = klabs(wall[mirrorwall[k]].x-cposx);
                j += klabs(wall[mirrorwall[k]].y-cposy);
                if (j < dst) dst = j, i = k;
            }

            if( wall[mirrorwall[i]].overpicnum == MIRROR )
            {
                preparemirror(cposx,cposy,cposz,cang,choriz,mirrorwall[i],mirrorsector[i],&tposx,&tposy,&tang);

                j = visibility;
                visibility = (j>>1) + (j>>2);

                drawrooms(tposx,tposy,cposz,tang,choriz,mirrorsector[i]+MAXSECTORS);

                display_mirror = 1;
                animatesprites(tposx,tposy,tang,smoothratio);
                display_mirror = 0;

                drawmasks();
                completemirror();   //Reverse screen x-wise in this function
                visibility = j;
            }
            gotpic[MIRROR>>3] &= ~(1<<(MIRROR&7));
        }

        drawrooms(cposx,cposy,cposz,cang,choriz,sect);
        animatesprites(cposx,cposy,cang,smoothratio);
        drawmasks();

        if(screencapt == 1)
        {
            setviewback();
            screencapt = 0;
//            walock[TILE_SAVESHOT] = 1;
        }
        else if( POLYMOST_RENDERMODE_CLASSIC() && ( ( ud.screen_tilting && p->rotscrnang) || ud.detail==0 ) )
        {
            if (ud.screen_tilting) tang = p->rotscrnang; else tang = 0;

            setviewback();
            picanm[TILE_TILT] &= 0xff0000ff;
                i = (tang&511); if (i > 256) i = 512-i;
                i = sintable[i+512]*8 + sintable[i]*5L;
                if ((1-ud.detail) == 0) i >>= 1;
            i>>=(tiltcs-1); // JBF 20030807
                rotatesprite(160<<16,100<<16,i,tang+512,TILE_TILT,0,0,4+2+64,windowx1,windowy1,windowx2,windowy2);
            walock[TILE_TILT] = 199;
        }
    }

    restoreinterpolations();

    if (totalclock < lastvisinc)
    {
        if (klabs(p->visibility-ud.const_visibility) > 8)
            p->visibility += (ud.const_visibility-p->visibility)>>2;
    }
    else p->visibility = ud.const_visibility;
}





short LocateTheLocator(short n,short sn)
{
    short i;

    i = headspritestat[7];
    while(i >= 0)
    {
        if( (sn == -1 || sn == SECT) && n == SLT )
            return i;
        i = nextspritestat[i];
    }
    return -1;
}

short EGS(short whatsect,int s_x,int s_y,int s_z,short s_pn,signed char s_s,signed char s_xr,signed char s_yr,short s_a,short s_ve,int s_zv,short s_ow,signed char s_ss)
{
    short i;
    spritetype *s;

    i = insertsprite(whatsect,s_ss);

    if( i < 0 )
        gameexit(" Too many sprites spawned.");

    hittype[i].bposx = s_x;
    hittype[i].bposy = s_y;
    hittype[i].bposz = s_z;

    s = &sprite[i];

    s->x = s_x;
    s->y = s_y;
    s->z = s_z;
    s->cstat = 0;
    s->picnum = s_pn;
    s->shade = s_s;
    s->xrepeat = s_xr;
    s->yrepeat = s_yr;
    s->pal = 0;

    s->ang = s_a;
    s->xvel = s_ve;
    s->zvel = s_zv;
    s->owner = s_ow;
    s->xoffset = 0;
    s->yoffset = 0;
    s->yvel = 0;
    s->clipdist = 0;
    s->pal = 0;
    s->lotag = 0;

    hittype[i].picnum = sprite[s_ow].picnum;

    hittype[i].lastvx = 0;
    hittype[i].lastvy = 0;

    hittype[i].timetosleep = 0;
    hittype[i].actorstayput = -1;
    hittype[i].extra = -1;
    hittype[i].owner = s_ow;
    hittype[i].cgg = 0;
    hittype[i].movflag = 0;
    hittype[i].tempang = 0;
    hittype[i].dispicnum = 0;
    hittype[i].floorz = hittype[s_ow].floorz;
    hittype[i].ceilingz = hittype[s_ow].ceilingz;

    T1=T3=T4=T6=0;
    if( actorscrptr[s_pn] )
    {
        s->extra = *actorscrptr[s_pn];
        T5 = *(actorscrptr[s_pn]+1);
        T2 = *(actorscrptr[s_pn]+2);
        s->hitag = *(actorscrptr[s_pn]+3);
    }
    else
    {
        T2=T5=0;
        s->extra = 0;
        s->hitag = 0;
    }

    if (show2dsector[SECT>>3]&(1<<(SECT&7))) show2dsprite[i>>3] |= (1<<(i&7));
    else show2dsprite[i>>3] &= ~(1<<(i&7));

/*
    if(s->sectnum < 0)
    {
        s->xrepeat = s->yrepeat = 0;
        changespritestat(i,5);
    }
*/
    return(i);
}

char wallswitchcheck(short i)
{
    switch(PN)
    {
        case HANDPRINTSWITCH:
        case HANDPRINTSWITCH+1:
        case ALIENSWITCH:
        case ALIENSWITCH+1:
        case MULTISWITCH:
        case MULTISWITCH+1:
        case MULTISWITCH+2:
        case MULTISWITCH+3:
        case ACCESSSWITCH:
        case ACCESSSWITCH2:
        case PULLSWITCH:
        case PULLSWITCH+1:
        case HANDSWITCH:
        case HANDSWITCH+1:
        case SLOTDOOR:
        case SLOTDOOR+1:
        case LIGHTSWITCH:
        case LIGHTSWITCH+1:
        case SPACELIGHTSWITCH:
        case SPACELIGHTSWITCH+1:
        case SPACEDOORSWITCH:
        case SPACEDOORSWITCH+1:
        case FRANKENSTINESWITCH:
        case FRANKENSTINESWITCH+1:
        case LIGHTSWITCH2:
        case LIGHTSWITCH2+1:
        case POWERSWITCH1:
        case POWERSWITCH1+1:
        case LOCKSWITCH1:
        case LOCKSWITCH1+1:
        case POWERSWITCH2:
        case POWERSWITCH2+1:
        case DIPSWITCH:
        case DIPSWITCH+1:
        case DIPSWITCH2:
        case DIPSWITCH2+1:
        case TECHSWITCH:
        case TECHSWITCH+1:
        case DIPSWITCH3:
        case DIPSWITCH3+1:
            return 1;
    }
    return 0;
}


int tempwallptr;
short spawn( short j, short pn )
{
    short i, s, startwall, endwall, sect, clostest=0;
    int x, y, d;
    spritetype *sp;

    if(j >= 0)
    {
        i = EGS(sprite[j].sectnum,sprite[j].x,sprite[j].y,sprite[j].z
            ,pn,0,0,0,0,0,0,j,0);
        hittype[i].picnum = sprite[j].picnum;
    }
    else
    {
        i = pn;

        hittype[i].picnum = PN;
        hittype[i].timetosleep = 0;
        hittype[i].extra = -1;

        hittype[i].bposx = SX;
        hittype[i].bposy = SY;
        hittype[i].bposz = SZ;

        OW = hittype[i].owner = i;
        hittype[i].cgg = 0;
        hittype[i].movflag = 0;
        hittype[i].tempang = 0;
        hittype[i].dispicnum = 0;
        hittype[i].floorz = sector[SECT].floorz;
        hittype[i].ceilingz = sector[SECT].ceilingz;

        hittype[i].lastvx = 0;
        hittype[i].lastvy = 0;
        hittype[i].actorstayput = -1;

        T1 = T2 = T3 = T4 = T5 = T6 = 0;

        if( PN != SPEAKER && PN != LETTER && PN != DUCK && PN != TARGET && PN != TRIPBOMB && PN != VIEWSCREEN && PN != VIEWSCREEN2 && (CS&48) )
            if( !(PN >= CRACK1 && PN <= CRACK4) )
        {
            if(SS == 127) return i;
            if( wallswitchcheck(i) == 1 && (CS&16) )
            {
                if( PN != ACCESSSWITCH && PN != ACCESSSWITCH2 && sprite[i].pal)
                {
                    if( (ud.multimode < 2) || (ud.multimode > 1 && ud.coop==1) )
                    {
                        sprite[i].xrepeat = sprite[i].yrepeat = 0;
                        sprite[i].cstat = SLT = SHT = 0;
                        return i;
                    }
                }
                CS |= 257;
                if( sprite[i].pal && PN != ACCESSSWITCH && PN != ACCESSSWITCH2)
                    sprite[i].pal = 0;
                return i;
            }

            if( SHT )
            {
                changespritestat(i,12);
                CS |=  257;
                SH = impact_damage;
                return i;
            }
        }

        s = PN;

        if( CS&1 ) CS |= 256;

        if( actorscrptr[s] )
        {
            SH = *(actorscrptr[s]);
            T5 = *(actorscrptr[s]+1);
            T2 = *(actorscrptr[s]+2);
            if( *(actorscrptr[s]+3) && SHT == 0 )
                SHT = *(actorscrptr[s]+3);
        }
        else T2 = T5 = 0;
    }

    sp = &sprite[i];
    sect = sp->sectnum;

    switch(sp->picnum)
    {
            default:

                if( actorscrptr[sp->picnum] )
                {
                    if( j == -1 && sp->lotag > ud.player_skill )
                    {
                        sp->xrepeat=sp->yrepeat=0;
                        changespritestat(i,5);
                        break;
                    }

                        //  Init the size
                    if(sp->xrepeat == 0 || sp->yrepeat == 0)
                        sp->xrepeat = sp->yrepeat = 1;

                    if( actortype[sp->picnum] & 3)
                    {
                        if( ud.monsters_off == 1 )
                        {
                            sp->xrepeat=sp->yrepeat=0;
                            changespritestat(i,5);
                            break;
                        }

                        makeitfall(i);

                        if( actortype[sp->picnum] & 2)
                            hittype[i].actorstayput = sp->sectnum;

                        ps[myconnectindex].max_actors_killed++;
                        sp->clipdist = 80;
                        if(j >= 0)
                        {
                            if(sprite[j].picnum == RESPAWN)
                                hittype[i].tempang = sprite[i].pal = sprite[j].pal;
                            changespritestat(i,1);
                        }
                        else changespritestat(i,2);
                    }
                    else
                    {
                        sp->clipdist = 40;
                        sp->owner = i;
                        changespritestat(i,1);
                    }

                    hittype[i].timetosleep = 0;

                    if(j >= 0)
                        sp->ang = sprite[j].ang;
                }
                break;

            case FOF:
                sp->xrepeat = sp->yrepeat = 0;
                changespritestat(i,5);
                break;

            case WATERSPLASH2:
                if(j >= 0)
                {
                    setsprite(i,sprite[j].x,sprite[j].y,sprite[j].z);
                    sp->xrepeat = sp->yrepeat = 8+(TRAND&7);
                }
                else sp->xrepeat = sp->yrepeat = 16+(TRAND&15);

                sp->shade = -16;
                sp->cstat |= 128;
                if(j >= 0)
                {
                    if(sector[sprite[j].sectnum].lotag == 2)
                    {
                        sp->z = getceilzofslope(SECT,SX,SY)+(16<<8);
                        sp->cstat |= 8;
                    }
                    else if( sector[sprite[j].sectnum].lotag == 1)
                        sp->z = getflorzofslope(SECT,SX,SY);
                }

                if(sector[sect].floorpicnum == FLOORSLIME ||
                    sector[sect].ceilingpicnum == FLOORSLIME)
                        sp->pal = 7;
                // fall through
            case NEON1:
            case NEON2:
            case NEON3:
            case NEON4:
            case NEON5:
            case NEON6:
            case DOMELITE:
                if(sp->picnum != WATERSPLASH2)
                    sp->cstat |= 257;
                // fall through
            case NUKEBUTTON:
                if(sp->picnum == DOMELITE)
                    sp->cstat |= 257;
                // fall through
            case JIBS1:
            case JIBS2:
            case JIBS3:
            case JIBS4:
            case JIBS5:
            case JIBS6:
            case HEADJIB1:
            case ARMJIB1:
            case LEGJIB1:
            case LIZMANHEAD1:
            case LIZMANARM1:
            case LIZMANLEG1:
            case DUKETORSO:
            case DUKEGUN:
            case DUKELEG:
                changespritestat(i,5);
                break;

            case TONGUE:
                if(j >= 0)
                    sp->ang = sprite[j].ang;
                sp->z -= 38<<8;
                sp->zvel = 256-(TRAND&511);
                sp->xvel = 64-(TRAND&127);
                changespritestat(i,4);
                break;

            case NATURALLIGHTNING:
                sp->cstat &= ~257;
                sp->cstat |= 32768;
                break;

            case TRANSPORTERSTAR:
            case TRANSPORTERBEAM:
                if(j == -1) break;
                if(sp->picnum == TRANSPORTERBEAM)
                {
                    sp->xrepeat = 31;
                    sp->yrepeat = 1;
                    sp->z = sector[sprite[j].sectnum].floorz-(40<<8);
                }
                else
                {
                    if(sprite[j].statnum == 4)
                    {
                        sp->xrepeat = 8;
                        sp->yrepeat = 8;
                    }
                    else
                    {
                        sp->xrepeat = 48;
                        sp->yrepeat = 64;
                        if(sprite[j].statnum == 10 || badguy(&sprite[j]) )
                            sp->z -= (32<<8);
                    }
                }

                sp->shade = -127;
                sp->cstat = 128|2;
                sp->ang = sprite[j].ang;

                sp->xvel = 128;
                changespritestat(i,5);
                ssp(i,CLIPMASK0);
                setsprite(i,sp->x,sp->y,sp->z);
                break;

            case FRAMEEFFECT1_13:
                if (PLUTOPAK) break;
                // fall through
            case FRAMEEFFECT1:
                if(j >= 0)
                {
                    sp->xrepeat = sprite[j].xrepeat;
                    sp->yrepeat = sprite[j].yrepeat;
                    T2 = sprite[j].picnum;
                }
                else sp->xrepeat = sp->yrepeat = 0;

                changespritestat(i,5);

                break;

            case LASERLINE:
                sp->yrepeat = 6;
                sp->xrepeat = 32;

                if(lasermode == 1)
                    sp->cstat = 16 + 2;
                else if(lasermode == 0 || lasermode == 2)
                    sp->cstat = 16;
                else
                {
                    sp->xrepeat = 0;
                    sp->yrepeat = 0;
                }

                if(j >= 0) sp->ang = hittype[j].temp_data[5]+512;
                changespritestat(i,5);
                break;

            case FORCESPHERE:
                if(j == -1 )
                {
                    sp->cstat = (short) 32768;
                    changespritestat(i,2);
                }
                else
                {
                    sp->xrepeat = sp->yrepeat = 1;
                    changespritestat(i,5);
                }
                break;

            case BLOOD:
               sp->xrepeat = sp->yrepeat = 16;
               sp->z -= (26<<8);
               if( j >= 0 && sprite[j].pal == 6 )
                   sp->pal = 6;
               changespritestat(i,5);
               break;

            case BLOODPOOL:
            case PUKE:
                {
                    short s1;
                    s1 = sp->sectnum;

                    updatesector(sp->x+108,sp->y+108,&s1);
                    if(s1 >= 0 && sector[s1].floorz == sector[sp->sectnum].floorz)
                    {
                        updatesector(sp->x-108,sp->y-108,&s1);
                        if(s1 >= 0 && sector[s1].floorz == sector[sp->sectnum].floorz)
                        {
                            updatesector(sp->x+108,sp->y-108,&s1);
                            if(s1 >= 0 && sector[s1].floorz == sector[sp->sectnum].floorz)
                            {
                                updatesector(sp->x-108,sp->y+108,&s1);
                                if(s1 >= 0 && sector[s1].floorz != sector[sp->sectnum].floorz)
                                { sp->xrepeat = sp->yrepeat = 0;changespritestat(i,5);break;}
                            }
                            else { sp->xrepeat = sp->yrepeat = 0;changespritestat(i,5);break;}
                        }
                        else { sp->xrepeat = sp->yrepeat = 0;changespritestat(i,5);break;}
                    }
                    else { sp->xrepeat = sp->yrepeat = 0;changespritestat(i,5);break;}
                }

                if( sector[SECT].lotag == 1 )
                {
                    changespritestat(i,5);
                    break;
                }

                if(j >= 0 && sp->picnum != PUKE)
                {
                    if( sprite[j].pal == 1)
                        sp->pal = 1;
                    else if( sprite[j].pal != 6 && sprite[j].picnum != NUKEBARREL && sprite[j].picnum != TIRE )
                    {
                        if(sprite[j].picnum == FECES)
                            sp->pal = 7; // Brown
                        else sp->pal = 2; // Red
                    }
                    else sp->pal = 0;  // green

                    if(sprite[j].picnum == TIRE)
                        sp->shade = 127;
                }
                sp->cstat |= 32;
                // fall through
            case FECES:
                if( j >= 0)
                    sp->xrepeat = sp->yrepeat = 1;
                changespritestat(i,5);
                break;

            case BLOODSPLAT1:
            case BLOODSPLAT2:
            case BLOODSPLAT3:
            case BLOODSPLAT4:
                sp->cstat |= 16;
                sp->xrepeat = 7+(TRAND&7);
                sp->yrepeat = 7+(TRAND&7);
                sp->z -= (16<<8);
                if(j >= 0 && sprite[j].pal == 6)
                    sp->pal = 6;
                insertspriteq(i);
                changespritestat(i,5);
                break;

            case TRIPBOMB:
                if( sp->lotag > ud.player_skill )
                {
                    sp->xrepeat=sp->yrepeat=0;
                    changespritestat(i,5);
                    break;
                }

                sp->xrepeat=4;
                sp->yrepeat=5;

                sp->owner = i;
                sp->hitag = i;

                sp->xvel = 16;
                ssp(i,CLIPMASK0);
                hittype[i].temp_data[0] = 17;
                hittype[i].temp_data[2] = 0;
                hittype[i].temp_data[5] = sp->ang;
                // fall through
            case SPACEMARINE:
                if(sp->picnum == SPACEMARINE)
                {
                    sp->extra = 20;
                    sp->cstat |= 257;
                }
                changespritestat(i,2);
                break;

            case HYDRENT:
            case PANNEL1:
            case PANNEL2:
            case SATELITE:
            case FUELPOD:
            case SOLARPANNEL:
            case ANTENNA:
            case GRATE1:
            case CHAIR1:
            case CHAIR2:
            case CHAIR3:
            case BOTTLE1:
            case BOTTLE2:
            case BOTTLE3:
            case BOTTLE4:
            case BOTTLE5:
            case BOTTLE6:
            case BOTTLE7:
            case BOTTLE8:
            case BOTTLE10:
            case BOTTLE11:
            case BOTTLE12:
            case BOTTLE13:
            case BOTTLE14:
            case BOTTLE15:
            case BOTTLE16:
            case BOTTLE17:
            case BOTTLE18:
            case BOTTLE19:
            case OCEANSPRITE1:
            case OCEANSPRITE2:
            case OCEANSPRITE3:
            case OCEANSPRITE5:
            case MONK:
            case INDY:
            case LUKE:
            case JURYGUY:
            case SCALE:
            case VACUUM:
            case FANSPRITE:
            case CACTUS:
            case CACTUSBROKE:
            case HANGLIGHT:
            case FETUS:
            case FETUSBROKE:
            case CAMERALIGHT:
            case MOVIECAMERA:
            case IVUNIT:
            case POT1:
            case POT2:
            case POT3:
            case TRIPODCAMERA:
            case SUSHIPLATE1:
            case SUSHIPLATE2:
            case SUSHIPLATE3:
            case SUSHIPLATE4:
            case SUSHIPLATE5:
            case WAITTOBESEATED:
            case VASE:
            case PIPE1:
            case PIPE2:
            case PIPE3:
            case PIPE4:
            case PIPE5:
            case PIPE6:
                sp->clipdist = 32;
                sp->cstat |= 257;
                // fall through
            case OCEANSPRITE4:
                changespritestat(i,0);
                break;

            case FEMMAG1:
            case FEMMAG2:
                sp->cstat &= ~257;
                changespritestat(i,0);
                break;

            case DUKETAG:
            case SIGN1:
            case SIGN2:
                if(ud.multimode < 2 && sp->pal)
                {
                    sp->xrepeat = sp->yrepeat = 0;
                    changespritestat(i,5);
                }
                else sp->pal = 0;
                break;

            case MASKWALL1:
            case MASKWALL2:
            case MASKWALL3:
            case MASKWALL4:
            case MASKWALL5:
            case MASKWALL6:
            case MASKWALL7:
            case MASKWALL8:
            case MASKWALL9:
            case MASKWALL10:
            case MASKWALL11:
            case MASKWALL12:
            case MASKWALL13:
            case MASKWALL14:
            case MASKWALL15:
                j = sp->cstat&60;
                sp->cstat = j|1;
                changespritestat(i,0);
                break;

            case FOOTPRINTS:
            case FOOTPRINTS2:
            case FOOTPRINTS3:
            case FOOTPRINTS4:
                if(j >= 0)
                {
                    short s1;
                    s1 = sp->sectnum;

                    updatesector(sp->x+84,sp->y+84,&s1);
                    if(s1 >= 0 && sector[s1].floorz == sector[sp->sectnum].floorz)
                    {
                        updatesector(sp->x-84,sp->y-84,&s1);
                        if(s1 >= 0 && sector[s1].floorz == sector[sp->sectnum].floorz)
                        {
                            updatesector(sp->x+84,sp->y-84,&s1);
                            if(s1 >= 0 && sector[s1].floorz == sector[sp->sectnum].floorz)
                            {
                                updatesector(sp->x-84,sp->y+84,&s1);
                                if(s1 >= 0 && sector[s1].floorz != sector[sp->sectnum].floorz)
                                { sp->xrepeat = sp->yrepeat = 0;changespritestat(i,5);break;}
                            }
                            else { sp->xrepeat = sp->yrepeat = 0;break;}
                        }
                        else { sp->xrepeat = sp->yrepeat = 0;break;}
                    }
                    else { sp->xrepeat = sp->yrepeat = 0;break;}

                    sp->cstat = 32+((ps[sprite[j].yvel].footprintcount&1)<<2);
                    sp->ang = sprite[j].ang;
                }

                sp->z = sector[sect].floorz;
                if(sector[sect].lotag != 1 && sector[sect].lotag != 2)
                    sp->xrepeat = sp->yrepeat = 32;

                insertspriteq(i);
                changespritestat(i,5);
                break;

            case FEM1:
            case FEM2:
            case FEM3:
            case FEM4:
            case FEM5:
            case FEM6:
            case FEM7:
            case FEM8:
            case FEM9:
            case FEM10:
            case PODFEM1:
            case NAKED1:
            case STATUE:
            case TOUGHGAL:
                sp->yvel = sp->hitag;
                sp->hitag = -1;
                if(sp->picnum == PODFEM1) sp->extra <<= 1;
                // fall through
            case BLOODYPOLE:

            case QUEBALL:
            case STRIPEBALL:

                if(sp->picnum == QUEBALL || sp->picnum == STRIPEBALL)
                {
                    sp->cstat = 256;
                    sp->clipdist = 8;
                }
                else
                {
                    sp->cstat |= 257;
                    sp->clipdist = 32;
                }

                changespritestat(i,2);
                break;

            case DUKELYINGDEAD:
                if(j >= 0 && sprite[j].picnum == APLAYER)
                {
                    sp->xrepeat = sprite[j].xrepeat;
                    sp->yrepeat = sprite[j].yrepeat;
                    sp->shade = sprite[j].shade;
                    sp->pal = ps[sprite[j].yvel].palookup;
                }
                // fall through
            case DUKECAR:
            case HELECOPT:
//                if(sp->picnum == HELECOPT || sp->picnum == DUKECAR) sp->xvel = 1024;
                sp->cstat = 0;
                sp->extra = 1;
                sp->xvel = 292;
                sp->zvel = 360;
                // fall through
            case RESPAWNMARKERRED:
            case BLIMP:

                if(sp->picnum == RESPAWNMARKERRED)
                {
                    sp->xrepeat = sp->yrepeat = 24;
                    if(j >= 0) sp->z = hittype[j].floorz; // -(1<<4);
                }
                else
                {
                    sp->cstat |= 257;
                    sp->clipdist = 128;
                }
                // fall through
            case MIKE:
                if(sp->picnum == MIKE)
                    sp->yvel = sp->hitag;
                // fall through
            case WEATHERWARN:
                changespritestat(i,1);
                break;

            case SPOTLITE:
                T1 = sp->x;
                T2 = sp->y;
                break;

            case BULLETHOLE:
                sp->xrepeat = sp->yrepeat = 3;
                sp->cstat = 16+(krand()&12);
                insertspriteq(i);
                // fall through
            case MONEY:
            case MAIL:
            case PAPER:
                if( sp->picnum == MONEY || sp->picnum == MAIL || sp->picnum == PAPER )
                {
                    hittype[i].temp_data[0] = TRAND&2047;
                    sp->cstat = TRAND&12;
                    sp->xrepeat = sp->yrepeat = 8;
                    sp->ang = TRAND&2047;
                }
                changespritestat(i,5);
                break;

            case VIEWSCREEN:
            case VIEWSCREEN2:
                sp->owner = i;
                sp->lotag = 1;
                sp->extra = 1;
                changespritestat(i,6);
                break;

            case SHELL: //From the player
            case SHOTGUNSHELL:
                if( j >= 0 )
                {
                    short snum,a;

                    if(sprite[j].picnum == APLAYER)
                    {
                        snum = sprite[j].yvel;
                        a = ps[snum].ang-(TRAND&63)+8;  //Fine tune

                        T1 = TRAND&1;
                        if(sp->picnum == SHOTGUNSHELL)
                            sp->z = (6<<8)+ps[snum].pyoff+ps[snum].posz-((ps[snum].horizoff+ps[snum].horiz-100)<<4);
                        else sp->z = (3<<8)+ps[snum].pyoff+ps[snum].posz-((ps[snum].horizoff+ps[snum].horiz-100)<<4);
                        sp->zvel = -(TRAND&255);
                    }
                    else
                    {
                        a = sp->ang;
                        sp->z = sprite[j].z-PHEIGHT+(3<<8);
                    }

                    sp->x = sprite[j].x+(sintable[(a+512)&2047]>>7);
                    sp->y = sprite[j].y+(sintable[a&2047]>>7);

                    sp->shade = -8;

                    if (NAM) {
                        // to the right, with feeling
                        sp->ang = a+512;
                        sp->xvel = 30;
                    } else {
                        sp->ang = a-512;
                        sp->xvel = 20;
                    }

                    sp->xrepeat=sp->yrepeat=4;

                    changespritestat(i,5);
                }
                break;

            case RESPAWN:
                sp->extra = 66-13;
                // fall through
            case MUSICANDSFX:
                if( ud.multimode < 2 && sp->pal == 1)
                {
                    sp->xrepeat = sp->yrepeat = 0;
                    changespritestat(i,5);
                    break;
                }
                sp->cstat = (short)32768;
                changespritestat(i,11);
                break;

            case EXPLOSION2:
            case EXPLOSION2BOT:
            case BURNING:
            case BURNING2:
            case SMALLSMOKE:
            case SHRINKEREXPLOSION:
            case COOLEXPLOSION1:

                if(j >= 0)
                {
                    sp->ang = sprite[j].ang;
                    sp->shade = -64;
                    sp->cstat = 128|(TRAND&4);
                }

                if(sp->picnum == EXPLOSION2 || sp->picnum == EXPLOSION2BOT)
                {
                    sp->xrepeat = 48;
                    sp->yrepeat = 48;
                    sp->shade = -127;
                    sp->cstat |= 128;
                }
                else if(sp->picnum == SHRINKEREXPLOSION )
                {
                    sp->xrepeat = 32;
                    sp->yrepeat = 32;
                }
                else if( sp->picnum == SMALLSMOKE )
                {
                    // 64 "money"
                    sp->xrepeat = 24;
                    sp->yrepeat = 24;
                }
                else if(sp->picnum == BURNING || sp->picnum == BURNING2)
                {
                    sp->xrepeat = 4;
                    sp->yrepeat = 4;
                }

                if(j >= 0)
                {
                    x = getflorzofslope(sp->sectnum,sp->x,sp->y);
                    if(sp->z > x-(12<<8) )
                        sp->z = x-(12<<8);
                }

                changespritestat(i,5);

                break;

            case PLAYERONWATER:
                if(j >= 0)
                {
                    sp->xrepeat = sprite[j].xrepeat;
                    sp->yrepeat = sprite[j].yrepeat;
                    sp->zvel = 128;
                    if(sector[sp->sectnum].lotag != 2)
                        sp->cstat |= 32768;
                }
                changespritestat(i,13);
                break;

            case APLAYER:
                sp->xrepeat = sp->yrepeat = 0;
                j = ud.coop;
                if(j == 2) j = 0;

                if( ud.multimode < 2 || (ud.multimode > 1 && j != sp->lotag) )
                    changespritestat(i,5);
                else
                    changespritestat(i,10);
                break;

            case WATERBUBBLE:
                if(j >= 0 && sprite[j].picnum == APLAYER)
                    sp->z -= (16<<8);
                if( sp->picnum == WATERBUBBLE)
                {
                    if( j >= 0 )
                        sp->ang = sprite[j].ang;
                    sp->xrepeat = sp->yrepeat = 4;
                }
                else sp->xrepeat = sp->yrepeat = 32;

                changespritestat(i,5);
                break;

            case CRANE:

                sp->cstat |= 64|257;

                sp->picnum += 2;
                sp->z = sector[sect].ceilingz+(48<<8);
                T5 = tempwallptr;

                msx[tempwallptr] = sp->x;
                msy[tempwallptr] = sp->y;
                msx[tempwallptr+2] = sp->z;

                s = headspritestat[0];
                while(s >= 0)
                {
                    if( sprite[s].picnum == CRANEPOLE && SHT == (sprite[s].hitag) )
                    {
                        msy[tempwallptr+2] = s;

                        T2 = sprite[s].sectnum;

                        sprite[s].xrepeat = 48;
                        sprite[s].yrepeat = 128;

                        msx[tempwallptr+1] = sprite[s].x;
                        msy[tempwallptr+1] = sprite[s].y;

                        sprite[s].x = sp->x;
                        sprite[s].y = sp->y;
                        sprite[s].z = sp->z;
                        sprite[s].shade = sp->shade;

                        setsprite(s,sprite[s].x,sprite[s].y,sprite[s].z);
                        break;
                    }
                    s = nextspritestat[s];
                }

                tempwallptr += 3;
                sp->owner = -1;
                sp->extra = 8;
                changespritestat(i,6);
                break;

            case WATERDRIP:
                if(j >= 0 && (sprite[j].statnum == 10 || sprite[j].statnum == 1))
                {
                    sp->shade = 32;
                    if(sprite[j].pal != 1)
                    {
                        sp->pal = 2;
                        sp->z -= (18<<8);
                    }
                    else sp->z -= (13<<8);
                    sp->ang = getangle(ps[connecthead].posx-sp->x,ps[connecthead].posy-sp->y);
                    sp->xvel = 48-(TRAND&31);
                    ssp(i,CLIPMASK0);
                }
                else if(j == -1)
                {
                    sp->z += (4<<8);
                    T1 = sp->z;
                    T2 = TRAND&127;
                }
                // fall through
            case TRASH:

                if(sp->picnum != WATERDRIP)
                    sp->ang = TRAND&2047;
                // fall through
            case WATERDRIPSPLASH:

                sp->xrepeat = 24;
                sp->yrepeat = 24;


                changespritestat(i,6);
                break;

            case PLUG:
                sp->lotag = 9999;
                changespritestat(i,6);
                break;

            case TOUCHPLATE:
                T3 = sector[sect].floorz;
                if(sector[sect].lotag != 1 && sector[sect].lotag != 2)
                    sector[sect].floorz = sp->z;
                if(sp->pal && ud.multimode > 1)
                {
                    sp->xrepeat=sp->yrepeat=0;
                    changespritestat(i,5);
                    break;
                }
                // fall through
            case WATERBUBBLEMAKER:
                if (sp->hitag && sp->picnum == WATERBUBBLEMAKER) {  // JBF 20030913: Pisses off move(), eg. in bobsp2
                    buildprintf("WARNING: WATERBUBBLEMAKER %d @ %d,%d with hitag!=0. Applying fixup.\n",
                            i,sp->x,sp->y);
                    sp->hitag = 0;
                }
                sp->cstat |= 32768;
                changespritestat(i,6);
                break;

            case BOLT1:
            case BOLT1+1:
            case BOLT1+2:
            case BOLT1+3:
            case SIDEBOLT1:
            case SIDEBOLT1+1:
            case SIDEBOLT1+2:
            case SIDEBOLT1+3:
                T1 = sp->xrepeat;
                T2 = sp->yrepeat;
                // fall through
            case MASTERSWITCH:
                if(sp->picnum == MASTERSWITCH)
                    sp->cstat |= 32768;
                sp->yvel = 0;
                changespritestat(i,6);
                break;

            case TARGET:
            case DUCK:
            case LETTER:
                sp->extra = 1;
                sp->cstat |= 257;
                changespritestat(i,1);
                break;

            case OCTABRAINSTAYPUT:
            case LIZTROOPSTAYPUT:
            case PIGCOPSTAYPUT:
            case LIZMANSTAYPUT:
            case BOSS1STAYPUT:
            case PIGCOPDIVE:
            case COMMANDERSTAYPUT:
            case BOSS4STAYPUT:
                hittype[i].actorstayput = sp->sectnum;
                // fall through
            case BOSS1:
            case BOSS2:
            case BOSS3:
            case BOSS4:
            case ROTATEGUN:
            case GREENSLIME:
                if(sp->picnum == GREENSLIME)
                    sp->extra = 1;
                // fall through
            case DRONE:
            case LIZTROOPONTOILET:
            case LIZTROOPJUSTSIT:
            case LIZTROOPSHOOT:
            case LIZTROOPJETPACK:
            case LIZTROOPDUCKING:
            case LIZTROOPRUNNING:
            case LIZTROOP:
            case OCTABRAIN:
            case COMMANDER:
            case PIGCOP:
            case LIZMAN:
            case LIZMANSPITTING:
            case LIZMANFEEDING:
            case LIZMANJUMP:
            case ORGANTIC:
            case RAT:
            case SHARK:

                if(sp->pal == 0)
                {
                    switch(sp->picnum)
                    {
                        case LIZTROOPONTOILET:
                        case LIZTROOPSHOOT:
                        case LIZTROOPJETPACK:
                        case LIZTROOPDUCKING:
                        case LIZTROOPRUNNING:
                        case LIZTROOPSTAYPUT:
                        case LIZTROOPJUSTSIT:
                        case LIZTROOP:
                            sp->pal = 22;
                            break;
                    }
                }

                if( sp->picnum == BOSS4STAYPUT || sp->picnum == BOSS1 || sp->picnum == BOSS2 || sp->picnum == BOSS1STAYPUT || sp->picnum == BOSS3 || sp->picnum == BOSS4 )
                {
                    if(j >= 0 && sprite[j].picnum == RESPAWN)
                        sp->pal = sprite[j].pal;
                    if(sp->pal)
                    {
                        sp->clipdist = 80;
                        sp->xrepeat = 40;
                        sp->yrepeat = 40;
                    }
                    else
                    {
                        sp->xrepeat = 80;
                        sp->yrepeat = 80;
                        sp->clipdist = 164;
                    }
                }
                else
                {
                    if(sp->picnum != SHARK)
                    {
                        sp->xrepeat = 40;
                        sp->yrepeat = 40;
                        sp->clipdist = 80;
                    }
                    else
                    {
                        sp->xrepeat = 60;
                        sp->yrepeat = 60;
                        sp->clipdist = 40;
                    }
                }

                if(j >= 0) sp->lotag = 0;

                if( ( sp->lotag > ud.player_skill ) || ud.monsters_off == 1 )
                {
                    sp->xrepeat=sp->yrepeat=0;
                    changespritestat(i,5);
                    break;
                }
                else
                {
                    makeitfall(i);

                    if(sp->picnum == RAT)
                    {
                        sp->ang = TRAND&2047;
                        sp->xrepeat = sp->yrepeat = 48;
                        sp->cstat = 0;
                    }
                    else
                    {
                        sp->cstat |= 257;

                        if(sp->picnum != SHARK)
                            ps[myconnectindex].max_actors_killed++;
                    }

                    if(sp->picnum == ORGANTIC) sp->cstat |= 128;

                    if(j >= 0)
                    {
                        hittype[i].timetosleep = 0;
                        check_fta_sounds(i);
                        changespritestat(i,1);
                    }
                    else changespritestat(i,2);
                }

                if(sp->picnum == ROTATEGUN)
                    sp->zvel = 0;

                break;

            case LOCATORS:
                sp->cstat |= 32768;
                changespritestat(i,7);
                break;

            case ACTIVATORLOCKED:
            case ACTIVATOR:
                sp->cstat = (short) 32768;
                if(sp->picnum == ACTIVATORLOCKED)
                    sector[sp->sectnum].lotag |= 16384;
                changespritestat(i,8);
                break;

            case DOORSHOCK:
                sp->cstat |= 1+256;
                sp->shade = -12;
                changespritestat(i,6);
                break;

            case OOZ:
            case OOZ2:
                sp->shade = -12;

                if(j >= 0)
                {
                    if( sprite[j].picnum == NUKEBARREL )
                        sp->pal = 8;
                    insertspriteq(i);
                }

                changespritestat(i,1);

                getglobalz(i);

                j = (hittype[i].floorz-hittype[i].ceilingz)>>9;

                sp->yrepeat = j;
                sp->xrepeat = 25-(j>>1);
                sp->cstat |= (TRAND&4);

                break;

            case HEAVYHBOMB:
                if(j >= 0)
                    sp->owner = j;
                else sp->owner = i;
                sp->xrepeat = sp->yrepeat = 9;
                sp->yvel = 4;
                // fall through
            case REACTOR2:
            case REACTOR:
            case RECON:

                if(sp->picnum == RECON)
                {
                    if( sp->lotag > ud.player_skill )
                    {
                        sp->xrepeat = sp->yrepeat = 0;
                        changespritestat(i,5);
                        return i;
                    }
                    ps[myconnectindex].max_actors_killed++;
                    hittype[i].temp_data[5] = 0;
                    if(ud.monsters_off == 1)
                    {
                        sp->xrepeat = sp->yrepeat = 0;
                        changespritestat(i,5);
                        break;
                    }
                    sp->extra = 130;
                }

                if(sp->picnum == REACTOR || sp->picnum == REACTOR2)
                    sp->extra = impact_damage;

                CS |= 257; // Make it hitable

                if( ud.multimode < 2 && sp->pal != 0)
                {
                    sp->xrepeat = sp->yrepeat = 0;
                    changespritestat(i,5);
                    break;
                }
                sp->pal = 0;
                SS = -17;

                changespritestat(i,2);
                break;

            case ATOMICHEALTH:
            case STEROIDS:
            case HEATSENSOR:
            case SHIELD:
            case AIRTANK:
            case TRIPBOMBSPRITE:
            case JETPACK:
            case HOLODUKE:

            case FIRSTGUNSPRITE:
            case CHAINGUNSPRITE:
            case SHOTGUNSPRITE:
            case RPGSPRITE:
            case SHRINKERSPRITE:
            case FREEZESPRITE:
            case DEVISTATORSPRITE:

            case SHOTGUNAMMO:
            case FREEZEAMMO:
            case HBOMBAMMO:
            case CRYSTALAMMO:
            case GROWAMMO:
            case BATTERYAMMO:
            case DEVISTATORAMMO:
            case RPGAMMO:
            case BOOTS:
            case AMMO:
            case AMMOLOTS:
            case COLA:
            case FIRSTAID:
            case SIXPAK:
                if(j >= 0)
                {
                    sp->lotag = 0;
                    sp->z -= (32<<8);
                    sp->zvel = -1024;
                    ssp(i,CLIPMASK0);
                    sp->cstat = TRAND&4;
                }
                else
                {
                    sp->owner = i;
                    sp->cstat = 0;
                }

                if( ( ud.multimode < 2 && sp->pal != 0) || (sp->lotag > ud.player_skill) )
                {
                    sp->xrepeat = sp->yrepeat = 0;
                    changespritestat(i,5);
                    break;
                }

                sp->pal = 0;
                // fall through

            case ACCESSCARD:

                if(sp->picnum == ATOMICHEALTH)
                    sp->cstat |= 128;

                if(ud.multimode > 1 && ud.coop != 1 && sp->picnum == ACCESSCARD)
                {
                    sp->xrepeat = sp->yrepeat = 0;
                    changespritestat(i,5);
                    break;
                }
                else
                {
                    if(sp->picnum == AMMO)
                        sp->xrepeat = sp->yrepeat = 16;
                    else sp->xrepeat = sp->yrepeat = 32;
                }

                sp->shade = -17;

                if(j >= 0) changespritestat(i,1);
                else
                {
                    changespritestat(i,2);
                    makeitfall(i);
                }
                break;

            case WATERFOUNTAIN:
                SLT = 1;
                // fall through

            case TREE1:
            case TREE2:
            case TIRE:
            case CONE:
            case BOX:
                CS = 257; // Make it hitable
                sprite[i].extra = 1;
                changespritestat(i,6);
                break;

            case FLOORFLAME:
                sp->shade = -127;
                changespritestat(i,6);
                break;

            case BOUNCEMINE:
                sp->owner = i;
                sp->cstat |= 1+256; //Make it hitable
                sp->xrepeat = sp->yrepeat = 24;
                sp->shade = -127;
                sp->extra = impact_damage<<2;
                changespritestat(i,2);
                break;

            case CAMERA1:
            case CAMERA1+1:
            case CAMERA1+2:
            case CAMERA1+3:
            case CAMERA1+4:
            case CAMERAPOLE:
                sp->extra = 1;

                if(camerashitable) sp->cstat = 257;
                else sp->cstat = 0;
                // fall through

            case GENERICPOLE:

                if( ud.multimode < 2 && sp->pal != 0 )
                {
                    sp->xrepeat = sp->yrepeat = 0;
                    changespritestat(i,5);
                    break;
                }
                else sp->pal = 0;
                if(sp->picnum == CAMERAPOLE || sp->picnum == GENERICPOLE) break;
                sp->picnum = CAMERA1;
                changespritestat(i,1);
                break;

            case STEAM:
                if(j >= 0)
                {
                    sp->ang = sprite[j].ang;
                    sp->cstat = 16+128+2;
                    sp->xrepeat=sp->yrepeat=1;
                    sp->xvel = -8;
                    ssp(i,CLIPMASK0);
                }
                // fall through
            case CEILINGSTEAM:
                changespritestat(i,6);
                break;

            case SECTOREFFECTOR:
                sp->yvel = sector[sect].extra;
                sp->cstat |= 32768;
                sp->xrepeat = sp->yrepeat = 0;

                switch(sp->lotag)
                {
                    case 28:
                        T6 = 65;// Delay for lightning
                        break;
                    case 7: // Transporters!!!!
                    case 23:// XPTR END
                        if(sp->lotag != 23)
                        {
                            for(j=0;j<MAXSPRITES;j++)
                                if(sprite[j].statnum < MAXSTATUS && sprite[j].picnum == SECTOREFFECTOR && ( sprite[j].lotag == 7 || sprite[j].lotag == 23 ) && i != j && sprite[j].hitag == SHT)
                                {
                                    OW = j;
                                    break;
                                }
                        }
                        else OW = i;

                        T5 = sector[sect].floorz == SZ;
                        sp->cstat = 0;
                        changespritestat(i,9);
                        return i;
                    case 1:
                        sp->owner = -1;
                        T1 = 1;
                        break;
                    case 18:

                        if(sp->ang == 512)
                        {
                            T2 = sector[sect].ceilingz;
                            if(sp->pal)
                                sector[sect].ceilingz = sp->z;
                        }
                        else
                        {
                            T2 = sector[sect].floorz;
                            if(sp->pal)
                                sector[sect].floorz = sp->z;
                        }

                        sp->hitag <<= 2;
                        break;

                    case 19:
                        sp->owner = -1;
                        break;
                    case 25: // Pistons
                        T4 = sector[sect].ceilingz;
                        T5 = 1;
                        sector[sect].ceilingz = sp->z;
                        setinterpolation(&sector[sect].ceilingz);
                        break;
                    case 35:
                        sector[sect].ceilingz = sp->z;
                        break;
                    case 27:
                        if(ud.recstat == 1)
                        {
                            sp->xrepeat=sp->yrepeat=64;
                            sp->cstat &= 32767;
                        }
                        break;
                    case 12:

                        T2 = sector[sect].floorshade;
                        T3 = sector[sect].ceilingshade;
                        break;

                    case 13:

                        T1 = sector[sect].ceilingz;
                        T2 = sector[sect].floorz;

                        if( klabs(T1-sp->z) < klabs(T2-sp->z) )
                            sp->owner = 1;
                        else sp->owner = 0;

                        if(sp->ang == 512)
                        {
                            if(sp->owner)
                                sector[sect].ceilingz = sp->z;
                            else
                                sector[sect].floorz = sp->z;
                        }
                        else
                            sector[sect].ceilingz = sector[sect].floorz = sp->z;

                        if( sector[sect].ceilingstat&1 )
                        {
                            sector[sect].ceilingstat ^= 1;
                            T4 = 1;

                            if(!sp->owner && sp->ang==512)
                            {
                                sector[sect].ceilingstat ^= 1;
                                T4 = 0;
                            }

                            sector[sect].ceilingshade =
                                sector[sect].floorshade;

                            if(sp->ang==512)
                            {
                                startwall = sector[sect].wallptr;
                                endwall = startwall+sector[sect].wallnum;
                                for(j=startwall;j<endwall;j++)
                                {
                                    x = wall[j].nextsector;
                                    if(x >= 0)
                                        if( !(sector[x].ceilingstat&1) )
                                    {
                                        sector[sect].ceilingpicnum =
                                            sector[x].ceilingpicnum;
                                        sector[sect].ceilingshade =
                                            sector[x].ceilingshade;
                                        break; //Leave earily
                                    }
                                }
                            }
                        }

                        break;

                    case 17:

                        T3 = sector[sect].floorz; //Stopping loc

                        j = nextsectorneighborz(sect,sector[sect].floorz,-1,-1);
                        T4 = sector[j].ceilingz;

                        j = nextsectorneighborz(sect,sector[sect].ceilingz,1,1);
                        T5 = sector[j].floorz;

                        if(numplayers < 2)
                        {
                            setinterpolation(&sector[sect].floorz);
                            setinterpolation(&sector[sect].ceilingz);
                        }

                        break;

                    case 24:
                        sp->yvel <<= 1;
                    case 36:
                        break;

                    case 20:
                    {
                        int q;

                        startwall = sector[sect].wallptr;
                        endwall = startwall+sector[sect].wallnum;

                        //find the two most clostest wall x's and y's
                        q = 0x7fffffff;

                        for(s=startwall;s<endwall;s++)
                        {
                            x = wall[s].x;
                            y = wall[s].y;

                            d = FindDistance2D(sp->x-x,sp->y-y);
                            if( d < q )
                            {
                                q = d;
                                clostest = s;
                            }
                        }

                        T2 = clostest;

                        q = 0x7fffffff;

                        for(s=startwall;s<endwall;s++)
                        {
                            x = wall[s].x;
                            y = wall[s].y;

                            d = FindDistance2D(sp->x-x,sp->y-y);
                            if(d < q && s != T2)
                            {
                                q = d;
                                clostest = s;
                            }
                        }

                        T3 = clostest;
                    }

                    break;

                    case 3:

                        T4=sector[sect].floorshade;

                        sector[sect].floorshade = sp->shade;
                        sector[sect].ceilingshade = sp->shade;

                        sp->owner = sector[sect].ceilingpal<<8;
                        sp->owner |= sector[sect].floorpal;

                        //fix all the walls;

                        startwall = sector[sect].wallptr;
                        endwall = startwall+sector[sect].wallnum;

                        for(s=startwall;s<endwall;s++)
                        {
                            if(!(wall[s].hitag&1))
                                wall[s].shade=sp->shade;
                            if( (wall[s].cstat&2) && wall[s].nextwall >= 0)
                                wall[wall[s].nextwall].shade = sp->shade;
                        }
                        break;

                    case 31:
                        T2 = sector[sect].floorz;
                    //    T3 = sp->hitag;
                        if(sp->ang != 1536) sector[sect].floorz = sp->z;

                        startwall = sector[sect].wallptr;
                        endwall = startwall+sector[sect].wallnum;

                        for(s=startwall;s<endwall;s++)
                            if(wall[s].hitag == 0) wall[s].hitag = 9999;

                        setinterpolation(&sector[sect].floorz);

                        break;
                    case 32:
                        T2 = sector[sect].ceilingz;
                        T3 = sp->hitag;
                        if(sp->ang != 1536) sector[sect].ceilingz = sp->z;

                        startwall = sector[sect].wallptr;
                        endwall = startwall+sector[sect].wallnum;

                        for(s=startwall;s<endwall;s++)
                            if(wall[s].hitag == 0) wall[s].hitag = 9999;

                        setinterpolation(&sector[sect].ceilingz);

                        break;

                    case 4: //Flashing lights

                        T3 = sector[sect].floorshade;

                        startwall = sector[sect].wallptr;
                        endwall = startwall+sector[sect].wallnum;

                        sp->owner = sector[sect].ceilingpal<<8;
                        sp->owner |= sector[sect].floorpal;

                        for(s=startwall;s<endwall;s++)
                            if(wall[s].shade > T4)
                                T4 = wall[s].shade;

                        break;

                    case 9:
                        if( sector[sect].lotag &&
                            labs(sector[sect].ceilingz-sp->z) > 1024)
                                sector[sect].lotag |= 32768; //If its open
                        // fall through
                    case 8:
                        //First, get the ceiling-floor shade

                        T1 = sector[sect].floorshade;
                        T2 = sector[sect].ceilingshade;

                        startwall = sector[sect].wallptr;
                        endwall = startwall+sector[sect].wallnum;

                        for(s=startwall;s<endwall;s++)
                            if(wall[s].shade > T3)
                                T3 = wall[s].shade;

                        T4 = 1; //Take Out;

                        break;

                    case 11://Pivitor rotater
                        if(sp->ang>1024) T4 = 2;
                        else T4 = -2;
                        // fall through
                    case 0:
                    case 2://Earthquakemakers
                    case 5://Boss Creature
                    case 6://Subway
                    case 14://Caboos
                    case 15://Subwaytype sliding door
                    case 16://That rotating blocker reactor thing
                    case 26://ESCELATOR
                    case 30://No rotational subways

                        if(sp->lotag == 0)
                        {
                            if( sector[sect].lotag == 30 )
                            {
                                if(sp->pal) sprite[i].clipdist = 1;
                                else sprite[i].clipdist = 0;
                                T4 = sector[sect].floorz;
                                sector[sect].hitag = i;
                            }

                            for(j = 0;j < MAXSPRITES;j++)
                            {
                                if( sprite[j].statnum < MAXSTATUS )
                                if( sprite[j].picnum == SECTOREFFECTOR &&
                                    sprite[j].lotag == 1 &&
                                    sprite[j].hitag == sp->hitag)
                                {
                                    if( sp->ang == 512 )
                                    {
                                        sp->x = sprite[j].x;
                                        sp->y = sprite[j].y;
                                    }
                                    break;
                                }
                            }
                            if(j == MAXSPRITES)
                            {
                                buildprintf("Found lonely Sector Effector (lotag 0) at (%d,%d)\n",sp->x,sp->y);
                                deletesprite(i);
                                break;
                            }
                            sp->owner = j;
                        }

                        startwall = sector[sect].wallptr;
                        endwall = startwall+sector[sect].wallnum;

                        T2 = tempwallptr;
                        for(s=startwall;s<endwall;s++)
                        {
                            msx[tempwallptr] = wall[s].x-sp->x;
                            msy[tempwallptr] = wall[s].y-sp->y;
                            tempwallptr++;
                            if(tempwallptr > 2047)
                            {
                                sprintf(buf,"Too many moving sectors at (%d,%d).\n",wall[s].x,wall[s].y);
                                gameexit(buf);
                            }
                        }
                        if( sp->lotag == 30 || sp->lotag == 6 || sp->lotag == 14 || sp->lotag == 5 )
                        {

                            startwall = sector[sect].wallptr;
                            endwall = startwall+sector[sect].wallnum;

                            if(sector[sect].hitag == -1)
                                sp->extra = 0;
                            else sp->extra = 1;

                            sector[sect].hitag = i;

                            j = 0;

                            for(s=startwall;s<endwall;s++)
                            {
                                if( wall[ s ].nextsector >= 0 &&
                                    sector[ wall[ s ].nextsector].hitag == 0 &&
                                        sector[ wall[ s ].nextsector].lotag < 3 )
                                    {
                                        s = wall[s].nextsector;
                                        j = 1;
                                        break;
                                    }
                            }

                            if(j == 0)
                            {
                                sprintf(buf,"Subway found no zero'd sectors with locators\nat (%d,%d).\n",sp->x,sp->y);
                                gameexit(buf);
                            }

                            sp->owner = -1;
                            T1 = s;

                            if(sp->lotag != 30)
                                T4 = sp->hitag;
                        }

                        else if(sp->lotag == 16)
                            T4 = sector[sect].ceilingz;

                        else if( sp->lotag == 26 )
                        {
                            T4 = sp->x;
                            T5 = sp->y;
                            if(sp->shade==sector[sect].floorshade) //UP
                                sp->zvel = -256;
                            else
                                sp->zvel = 256;

                            sp->shade = 0;
                        }
                        else if( sp->lotag == 2)
                        {
                            T6 = sector[sp->sectnum].floorheinum;
                            sector[sp->sectnum].floorheinum = 0;
                        }
                }

                switch(sp->lotag)
                {
                    case 6:
                    case 14:
                        j = callsound(sect,i);
                        if(j == -1) j = SUBWAY;
                        hittype[i].lastvx = j;
                        // fall through
                    case 30:
                        if(numplayers > 1) break;
                        // fall through
                    case 0:
                    case 1:
                    case 5:
                    case 11:
                    case 15:
                    case 16:
                    case 26:
                        setsectinterpolate(i);
                        break;
                }

                switch(sprite[i].lotag)
                {
                    case 40:
                    case 41:
                    case 43:
                    case 44:
                    case 45:
                        changespritestat(i,15);
                        break;
                    default:
                        changespritestat(i,3);
                        break;
                }

                break;


            case SEENINE:
            case OOZFILTER:

                sp->shade = -16;
                if(sp->xrepeat <= 8)
                {
                    sp->cstat = (short)32768;
                    sp->xrepeat=sp->yrepeat=0;
                }
                else sp->cstat = 1+256;
                sp->extra = impact_damage<<2;
                sp->owner = i;

                changespritestat(i,6);
                break;

            case CRACK1:
            case CRACK2:
            case CRACK3:
            case CRACK4:
            case FIREEXT:
                if(sp->picnum == FIREEXT)
                {
                    sp->cstat = 257;
                    sp->extra = impact_damage<<2;
                }
                else
                {
                    sp->cstat |= (sp->cstat & 48) ? 1 : 17;
                    sp->extra = 1;
                }

                if( ud.multimode < 2 && sp->pal != 0)
                {
                    sp->xrepeat = sp->yrepeat = 0;
                    changespritestat(i,5);
                    break;
                }

                sp->pal = 0;
                sp->owner = i;
                changespritestat(i,6);
                sp->xvel = 8;
                ssp(i,CLIPMASK0);
                break;

            case TOILET:
            case STALL:
                sp->lotag = 1;
                sp->cstat |= 257;
                sp->clipdist = 8;
                sp->owner = i;
                break;

            case CANWITHSOMETHING:
            case CANWITHSOMETHING2:
            case CANWITHSOMETHING3:
            case CANWITHSOMETHING4:
            case RUBBERCAN:
                sp->extra = 0;
                // fall through
            case EXPLODINGBARREL:
            case HORSEONSIDE:
            case FIREBARREL:
            case NUKEBARREL:
            case FIREVASE:
            case NUKEBARRELDENTED:
            case NUKEBARRELLEAKED:
            case WOODENHORSE:

                if(j >= 0)
                    sp->xrepeat = sp->yrepeat = 32;
                sp->clipdist = 72;
                makeitfall(i);
                if(j >= 0)
                    sp->owner = j;
                else sp->owner = i;
                // fall through
            case EGG:
                if( ud.monsters_off == 1 && sp->picnum == EGG )
                {
                    sp->xrepeat = sp->yrepeat = 0;
                    changespritestat(i,5);
                }
                else
                {
                    if(sp->picnum == EGG)
                        sp->clipdist = 24;
                    sp->cstat = 257|(TRAND&4);
                    changespritestat(i,2);
                }
                break;
            case TOILETWATER:
                sp->shade = -16;
                changespritestat(i,6);
                break;
    }
    return i;
}


void animatesprites(int x,int y,short a,int smoothratio)
{
    short i, j, k, p, sect;
    int l, t1,t3,t4;
    spritetype *s,*t;

    DUKEPROF_REGION(PROF_ANIMSPR);

    for(j=0;j < spritesortcnt; j++)
    {
        t = &tsprite[j];
        i = t->owner;
        s = &sprite[t->owner];

        switch(t->picnum)
        {
            case BLOODPOOL:
            case PUKE:
            case FOOTPRINTS:
            case FOOTPRINTS2:
            case FOOTPRINTS3:
            case FOOTPRINTS4:
                if(t->shade == 127) continue;
                break;
            case RESPAWNMARKERRED:
            case RESPAWNMARKERYELLOW:
            case RESPAWNMARKERGREEN:
                if(ud.marker == 0)
                    t->xrepeat = t->yrepeat = 0;
                continue;
            case CHAIR3:
                k = (((t->ang+3072+128-a)&2047)>>8)&7;
                if(k>4)
                {
                    k = 8-k;
                    t->cstat |= 4;
                }
                else t->cstat &= ~4;
                t->picnum = s->picnum+k;
                break;
            case BLOODSPLAT1:
            case BLOODSPLAT2:
            case BLOODSPLAT3:
            case BLOODSPLAT4:
                if(ud.lockout) t->xrepeat = t->yrepeat = 0;
                else if(t->pal == 6)
                {
                    t->shade = -127;
                    continue;
                }
                // fall through
            case BULLETHOLE:
            case CRACK1:
            case CRACK2:
            case CRACK3:
            case CRACK4:
                t->shade = 16;
                continue;
            case NEON1:
            case NEON2:
            case NEON3:
            case NEON4:
            case NEON5:
            case NEON6:
                continue;
            case GREENSLIME:
            case GREENSLIME+1:
            case GREENSLIME+2:
            case GREENSLIME+3:
            case GREENSLIME+4:
            case GREENSLIME+5:
            case GREENSLIME+6:
            case GREENSLIME+7:
                break;
            default:
                if( ( (t->cstat&16) ) || ( badguy(t) && t->extra > 0) || t->statnum == 10)
                    continue;
        }

        if (sector[t->sectnum].ceilingstat&1)
            l = sector[t->sectnum].ceilingshade;
        else
            l = sector[t->sectnum].floorshade;

        if(l < -127) l = -127;
        if(l > 128) l =  127;
        t->shade = l;
    }


    for(j=0;j < spritesortcnt; j++ )  //Between drawrooms() and drawmasks()
    {                             //is the perfect time to animate sprites
        t = &tsprite[j];
        i = t->owner;
        s = &sprite[i];

        switch(s->picnum)
        {
            case SECTOREFFECTOR:
                if(t->lotag == 27 && ud.recstat == 1)
                {
                    t->picnum = 11+((totalclock>>3)&1);
                    t->cstat |= 128;
                }
                else
                    t->xrepeat = t->yrepeat = 0;
                break;
            case NATURALLIGHTNING:
               t->shade = -127;
               break;
            case FEM1:
            case FEM2:
            case FEM3:
            case FEM4:
            case FEM5:
            case FEM6:
            case FEM7:
            case FEM8:
            case FEM9:
            case FEM10:
            case MAN:
            case MAN2:
            case WOMAN:
            case NAKED1:
            case PODFEM1:
            case FEMMAG1:
            case FEMMAG2:
            case FEMPIC1:
            case FEMPIC2:
            case FEMPIC3:
            case FEMPIC4:
            case FEMPIC5:
            case FEMPIC6:
            case FEMPIC7:
            case BLOODYPOLE:
            case FEM6PAD:
            case STATUE:
            case STATUEFLASH:
            case OOZ:
            case OOZ2:
            case WALLBLOOD1:
            case WALLBLOOD2:
            case WALLBLOOD3:
            case WALLBLOOD4:
            case WALLBLOOD5:
            case WALLBLOOD7:
            case WALLBLOOD8:
            case SUSHIPLATE1:
            case SUSHIPLATE2:
            case SUSHIPLATE3:
            case SUSHIPLATE4:
            case FETUS:
            case FETUSJIB:
            case FETUSBROKE:
            case HOTMEAT:
            case FOODOBJECT16:
            case DOLPHIN1:
            case DOLPHIN2:
            case TOUGHGAL:
            case TAMPON:
            case XXXSTACY:
            case 4946:
            case 4947:
            case 693:
            case 2254:
            case 4560:
            case 4561:
            case 4562:
            case 4498:
            case 4957:
                if(ud.lockout)
                {
                    t->xrepeat = t->yrepeat = 0;
                    continue;
                }
        }

        if( t->statnum == 99 ) continue;
        if( s->statnum != 1 && s->picnum == APLAYER && ps[s->yvel].newowner == -1 && s->owner >= 0 )
        {
            t->x -= mulscale16(65536-smoothratio,ps[s->yvel].posx-ps[s->yvel].oposx);
            t->y -= mulscale16(65536-smoothratio,ps[s->yvel].posy-ps[s->yvel].oposy);
            t->z = ps[s->yvel].oposz + mulscale16(smoothratio,ps[s->yvel].posz-ps[s->yvel].oposz);
            t->z += (40<<8);
        }
        else if( ( s->statnum == 0 && s->picnum != CRANEPOLE) || s->statnum == 10 || s->statnum == 6 || s->statnum == 4 || s->statnum == 5 || s->statnum == 1 )
        {
            t->x -= mulscale16(65536-smoothratio,s->x-hittype[i].bposx);
            t->y -= mulscale16(65536-smoothratio,s->y-hittype[i].bposy);
            t->z -= mulscale16(65536-smoothratio,s->z-hittype[i].bposz);
        }

        sect = s->sectnum;
        t1 = T2;t3 = T4;t4 = T5;

        switch(s->picnum)
        {
            case DUKELYINGDEAD:
                t->z += (24<<8);
                break;
            case BLOODPOOL:
            case FOOTPRINTS:
            case FOOTPRINTS2:
            case FOOTPRINTS3:
            case FOOTPRINTS4:
                if(t->pal == 6)
                    t->shade = -127;
                // fall through
            case PUKE:
            case MONEY:
            case MONEY+1:
            case MAIL:
            case MAIL+1:
            case PAPER:
            case PAPER+1:
                if(ud.lockout && s->pal == 2)
                {
                    t->xrepeat = t->yrepeat = 0;
                    continue;
                }
                break;
            case TRIPBOMB:
                continue;
            case FORCESPHERE:
                if(t->statnum == 5)
                {
                    short sqa,sqb;

                    sqa =
                        getangle(
                            sprite[s->owner].x-ps[screenpeek].posx,
                            sprite[s->owner].y-ps[screenpeek].posy);
                    sqb =
                        getangle(
                            sprite[s->owner].x-t->x,
                            sprite[s->owner].y-t->y);

                    if( klabs(getincangle(sqa,sqb)) > 512 )
                        if( ldist(&sprite[s->owner],t) < ldist(&sprite[ps[screenpeek].i],&sprite[s->owner]) )
                            t->xrepeat = t->yrepeat = 0;
                }
                continue;
            case BURNING:
            case BURNING2:
                if( sprite[s->owner].statnum == 10 )
                {
                    if( display_mirror == 0 && sprite[s->owner].yvel == screenpeek && ps[sprite[s->owner].yvel].over_shoulder_on == 0 )
                        t->xrepeat = 0;
                    else
                    {
                        t->ang = getangle(x-t->x,y-t->y);
                        t->x = sprite[s->owner].x;
                        t->y = sprite[s->owner].y;
                        t->x += sintable[(t->ang+512)&2047]>>10;
                        t->y += sintable[t->ang&2047]>>10;
                    }
                }
                break;

            case ATOMICHEALTH:
                t->z -= (4<<8);
                break;
            case CRYSTALAMMO:
                t->shade = (sintable[(totalclock<<4)&2047]>>10);
                continue;
            case VIEWSCREEN:
            case VIEWSCREEN2:
                if(camsprite >= 0 && hittype[OW].temp_data[0] == 1)
                {
                    t->picnum = STATIC;
                    t->cstat |= (rand()&12);
                    t->xrepeat += 8;
                    t->yrepeat += 8;
                } else if (camsprite >= 0 && waloff[TILE_VIEWSCR] && walock[TILE_VIEWSCR] > 200) {
                    t->picnum = TILE_VIEWSCR;
                }
                break;

            case SHRINKSPARK:
                t->picnum = SHRINKSPARK+( (totalclock>>4)&3 );
                break;
            case GROWSPARK:
                t->picnum = GROWSPARK+( (totalclock>>4)&3 );
                break;
            case RPG:
                 k = getangle(s->x-x,s->y-y);
                 k = (((s->ang+3072+128-k)&2047)/170);
                 if(k > 6)
                 {
                    k = 12-k;
                    t->cstat |= 4;
                 }
                 else t->cstat &= ~4;
                 t->picnum = RPG+k;
                 break;

            case RECON:
                k = getangle(s->x-x,s->y-y);
                if( T1 < 4 )
                    k = (((s->ang+3072+128-k)&2047)/170);
                else k = (((s->ang+3072+128-k)&2047)/170);

                if(k>6)
                {
                    k = 12-k;
                    t->cstat |= 4;
                }
                else t->cstat &= ~4;

                if( klabs(t3) > 64 ) k += 7;
                t->picnum = RECON+k;

                break;

            case APLAYER:

                p = s->yvel;

                if(t->pal == 1) t->z -= (18<<8);

                if(ps[p].over_shoulder_on > 0 && ps[p].newowner < 0 )
                {
                    t->cstat |= 2;
                    if ( screenpeek == myconnectindex && numplayers >= 2 )
                    {
                        t->x = omyx+mulscale16((int)(myx-omyx),smoothratio);
                        t->y = omyy+mulscale16((int)(myy-omyy),smoothratio);
                        t->z = omyz+mulscale16((int)(myz-omyz),smoothratio)+(40<<8);
                        t->ang = omyang+mulscale16((int)(((myang+1024-omyang)&2047)-1024),smoothratio);
                        t->sectnum = mycursectnum;
                    }
                }

                if( ( display_mirror == 1 || screenpeek != p || s->owner == -1 ) && ud.multimode > 1 && ud.showweapons && sprite[ps[p].i].extra > 0 && ps[p].curr_weapon > 0 )
                {
                    memcpy((spritetype *)&tsprite[spritesortcnt],(spritetype *)t,sizeof(spritetype));

                    tsprite[spritesortcnt].statnum = 99;

                    tsprite[spritesortcnt].yrepeat = ( t->yrepeat>>3 );
                    if(t->yrepeat < 4) t->yrepeat = 4;

                    tsprite[spritesortcnt].shade = t->shade;
                    tsprite[spritesortcnt].cstat = 0;

                    switch(ps[p].curr_weapon)
                    {
                        case PISTOL_WEAPON:      tsprite[spritesortcnt].picnum = FIRSTGUNSPRITE;       break;
                        case SHOTGUN_WEAPON:     tsprite[spritesortcnt].picnum = SHOTGUNSPRITE;        break;
                        case CHAINGUN_WEAPON:    tsprite[spritesortcnt].picnum = CHAINGUNSPRITE;       break;
                        case RPG_WEAPON:         tsprite[spritesortcnt].picnum = RPGSPRITE;            break;
                        case HANDREMOTE_WEAPON:
                        case HANDBOMB_WEAPON:    tsprite[spritesortcnt].picnum = HEAVYHBOMB;           break;
                        case TRIPBOMB_WEAPON:    tsprite[spritesortcnt].picnum = TRIPBOMBSPRITE;       break;
                        case GROW_WEAPON:        tsprite[spritesortcnt].picnum = GROWSPRITEICON;       break;
                        case SHRINKER_WEAPON:    tsprite[spritesortcnt].picnum = SHRINKERSPRITE;       break;
                        case FREEZE_WEAPON:      tsprite[spritesortcnt].picnum = FREEZESPRITE;         break;
                        case DEVISTATOR_WEAPON:  tsprite[spritesortcnt].picnum = DEVISTATORSPRITE;     break;
                    }

                    if(s->owner >= 0)
                        tsprite[spritesortcnt].z = ps[p].posz-(12<<8);
                    else tsprite[spritesortcnt].z = s->z-(51<<8);
                    if(ps[p].curr_weapon == HANDBOMB_WEAPON)
                    {
                        tsprite[spritesortcnt].xrepeat = 10;
                        tsprite[spritesortcnt].yrepeat = 10;
                    }
                    else
                    {
                        tsprite[spritesortcnt].xrepeat = 16;
                        tsprite[spritesortcnt].yrepeat = 16;
                    }
                    tsprite[spritesortcnt].pal = 0;
                    spritesortcnt++;
                }

                if(s->owner == -1)
                {
                    {
                        k = (((s->ang+3072+128-a)&2047)>>8)&7;
                        if(k>4)
                        {
                            k = 8-k;
                            t->cstat |= 4;
                        }
                        else t->cstat &= ~4;
                    }

                    if(sector[t->sectnum].lotag == 2) k += 1795-1405;
                    else if( (hittype[i].floorz-s->z) > (64<<8) ) k += 60;

                    t->picnum += k;
                    t->pal = ps[p].palookup;

                    goto PALONLY;
                }

                if( ps[p].on_crane == -1 && (sector[s->sectnum].lotag&0x7ff) != 1 )
                {
                    l = s->z-hittype[ps[p].i].floorz+(3<<8);
                    if( l > 1024 && s->yrepeat > 32 && s->extra > 0 )
                        s->yoffset = (signed char)(l/(s->yrepeat<<2));
                    else s->yoffset=0;
                }

                if(ps[p].newowner > -1)
                {
                    t4 = *(actorscrptr[APLAYER]+1);
                    t3 = 0;
                    t1 = *(actorscrptr[APLAYER]+2);
                }

                if(ud.camerasprite == -1 && ps[p].newowner == -1)
                    if(s->owner >= 0 && display_mirror == 0 && ps[p].over_shoulder_on == 0 )
                        if( ud.multimode < 2 || ( ud.multimode > 1 && p == screenpeek ) )
                {
                    t->owner = -1;
                    t->xrepeat = t->yrepeat = 0;
                    continue;
                }

                PALONLY:

                if( sector[sect].floorpal )
                    t->pal = sector[sect].floorpal;

                if(s->owner == -1) continue;

                if( t->z > hittype[i].floorz && t->xrepeat < 32 )
                    t->z = hittype[i].floorz;

                break;

            case JIBS1:
            case JIBS2:
            case JIBS3:
            case JIBS4:
            case JIBS5:
            case JIBS6:
            case HEADJIB1:
            case LEGJIB1:
            case ARMJIB1:
            case LIZMANHEAD1:
            case LIZMANARM1:
            case LIZMANLEG1:
            case DUKELEG:
            case DUKEGUN:
            case DUKETORSO:
                if(ud.lockout)
                {
                    t->xrepeat = t->yrepeat = 0;
                    continue;
                }
                if(t->pal == 6) t->shade = -120;
                // fall through
            case SCRAP1:
            case SCRAP2:
            case SCRAP3:
            case SCRAP4:
            case SCRAP5:
            case SCRAP6:
            case SCRAP6+1:
            case SCRAP6+2:
            case SCRAP6+3:
            case SCRAP6+4:
            case SCRAP6+5:
            case SCRAP6+6:
            case SCRAP6+7:

                if(hittype[i].picnum == BLIMP && t->picnum == SCRAP1 && s->yvel >= 0)
                    t->picnum = s->yvel;
                else t->picnum += T1;
                t->shade -= 6;

                if( sector[sect].floorpal )
                    t->pal = sector[sect].floorpal;
                break;

            case WATERBUBBLE:
                if(sector[t->sectnum].floorpicnum == FLOORSLIME)
                {
                    t->pal = 7;
                    break;
                }
                // fall through
            default:

                if( sector[sect].floorpal )
                    t->pal = sector[sect].floorpal;
                break;
        }

        if( actorscrptr[s->picnum] )
        {
            if(t4)
            {
                l = *(decodescriptptr(t4)+2);

                switch( l ) {
                    case 2:
                        k = (((s->ang+3072+128-a)&2047)>>8)&1;
                        break;

                    case 3:
                    case 4:
                        k = (((s->ang+3072+128-a)&2047)>>7)&7;
                        if(k > 3)
                        {
                            t->cstat |= 4;
                            k = 7-k;
                        }
                        else t->cstat &= ~4;
                        break;

                    case 5:
                        k = getangle(s->x-x,s->y-y);
                        k = (((s->ang+3072+128-k)&2047)>>8)&7;
                        if(k>4)
                        {
                            k = 8-k;
                            t->cstat |= 4;
                        }
                        else t->cstat &= ~4;
                        break;
                    case 7:
                        k = getangle(s->x-x,s->y-y);
                        k = (((s->ang+3072+128-k)&2047)/170);
                        if(k>6)
                        {
                            k = 12-k;
                            t->cstat |= 4;
                        }
                        else t->cstat &= ~4;
                        break;
                    case 8:
                        k = (((s->ang+3072+128-a)&2047)>>8)&7;
                        t->cstat &= ~4;
                        break;
                    default:
                        k = 0;
                        break;
                }

                t->picnum += k + ( *decodescriptptr(t4) ) + l * t3;

                if(l > 0) while(tilesizx[t->picnum] == 0 && t->picnum > 0 )
                    t->picnum -= l;       //Hack, for actors

                if( hittype[i].dispicnum >= 0)
                    hittype[i].dispicnum = t->picnum;
            }
            else if(display_mirror == 1)
                t->cstat |= 4;
        }

        if( s->statnum == 13 || badguy(s) || (s->picnum == APLAYER && s->owner >= 0) )
            if(t->statnum != 99 && s->picnum != EXPLOSION2 && s->picnum != HANGLIGHT && s->picnum != DOMELITE)
                if(s->picnum != HOTMEAT)
        {
            if( hittype[i].dispicnum < 0 )
            {
                hittype[i].dispicnum++;
                continue;
            }
            else if( ud.shadows && spritesortcnt < (MAXSPRITESONSCREEN-2))
            {
                int daz,xrep,yrep;

                if( (sector[sect].lotag&0xff) > 2 || s->statnum == 4 || s->statnum == 5 || s->picnum == DRONE || s->picnum == COMMANDER )
                    daz = sector[sect].floorz;
                else
                    daz = hittype[i].floorz;

                if( (s->z-daz) < (8<<8) )
                    if( ps[screenpeek].posz < daz )
                {
                    memcpy((spritetype *)&tsprite[spritesortcnt],(spritetype *)t,sizeof(spritetype));

                    tsprite[spritesortcnt].statnum = 99;

                    tsprite[spritesortcnt].yrepeat = ( t->yrepeat>>3 );
                    if(t->yrepeat < 4) t->yrepeat = 4;

                    tsprite[spritesortcnt].shade = 127;
                    tsprite[spritesortcnt].cstat |= 2;

                    tsprite[spritesortcnt].z = daz;
                    xrep = tsprite[spritesortcnt].xrepeat;// - (klabs(daz-t->z)>>11);
                    tsprite[spritesortcnt].xrepeat = xrep;
                    tsprite[spritesortcnt].pal = 4;

                    yrep = tsprite[spritesortcnt].yrepeat;// - (klabs(daz-t->z)>>11);
                    tsprite[spritesortcnt].yrepeat = yrep;

                    spritesortcnt++;
                }
            }

            if( ps[screenpeek].heat_amount > 0 && ps[screenpeek].heat_on )
            {
                t->pal = 6;
                t->shade = 0;
            }
        }


        switch(s->picnum)
        {
            case LASERLINE:
                if(sector[t->sectnum].lotag == 2) t->pal = 8;
                t->z = sprite[s->owner].z-(3<<8);
                if(lasermode == 2 && ps[screenpeek].heat_on == 0 )
                    t->yrepeat = 0;
                // fall through
            case EXPLOSION2:
            case EXPLOSION2BOT:
            case FREEZEBLAST:
            case ATOMICHEALTH:
            case FIRELASER:
            case SHRINKSPARK:
            case GROWSPARK:
            case CHAINGUN:
            case SHRINKEREXPLOSION:
            case RPG:
            case FLOORFLAME:
                if(t->picnum == EXPLOSION2)
                {
                    ps[screenpeek].visibility = -127;
                    lastvisinc = totalclock+32;
                    //restorepalette = 1;   // JBF 20040101: why?
                }
                t->shade = -127;
                break;
            case FIRE:
            case FIRE2:
            case BURNING:
            case BURNING2:
                if( sprite[s->owner].picnum != TREE1 && sprite[s->owner].picnum != TREE2 )
                    t->z = sector[t->sectnum].floorz;
                t->shade = -127;
                break;
            case COOLEXPLOSION1:
                t->shade = -127;
                t->picnum += (s->shade>>1);
                break;
            case PLAYERONWATER:
                {
                    k = (((t->ang+3072+128-a)&2047)>>8)&7;
                    if(k>4)
                    {
                        k = 8-k;
                        t->cstat |= 4;
                    }
                    else t->cstat &= ~4;
                }

                t->picnum = s->picnum+k+((T1<4)*5);
                t->shade = sprite[s->owner].shade;

                break;

            case WATERSPLASH2:
                t->picnum = WATERSPLASH2+t1;
                break;
            case REACTOR2:
                t->picnum = s->picnum + T3;
                break;
            case SHELL:
                t->picnum = s->picnum+(T1&1);
                // fall through
            case SHOTGUNSHELL:
                t->cstat |= 12;
                if(T1 > 1) t->cstat &= ~4;
                if(T1 > 2) t->cstat &= ~12;
                break;
            case FRAMEEFFECT1_13:
                if (PLUTOPAK) break;
                // fall through
            case FRAMEEFFECT1:
                if(s->owner >= 0 && sprite[s->owner].statnum < MAXSTATUS)
                {
                    if(sprite[s->owner].picnum == APLAYER)
                        if(ud.camerasprite == -1)
                            if(screenpeek == sprite[s->owner].yvel && display_mirror == 0)
                    {
                        t->owner = -1;
                        break;
                    }
                    if( (sprite[s->owner].cstat&32768) == 0 )
                    {
                        t->picnum = hittype[s->owner].dispicnum;
                        t->pal = sprite[s->owner].pal;
                        t->shade = sprite[s->owner].shade;
                        t->ang = sprite[s->owner].ang;
                        t->cstat = 2|sprite[s->owner].cstat;
                    }
                }
                break;

            case CAMERA1:
            case RAT:
                k = (((t->ang+3072+128-a)&2047)>>8)&7;
                if(k>4)
                {
                    k = 8-k;
                    t->cstat |= 4;
                }
                else t->cstat &= ~4;
                t->picnum = s->picnum+k;
                break;
        }

        hittype[i].dispicnum = t->picnum;
        if(sector[t->sectnum].floorpicnum == MIRROR)
            t->xrepeat = t->yrepeat = 0;
    }
}
#define NUMCHEATCODES 26
char cheatquotes[NUMCHEATCODES][14] = {
    {"cornholio"},
    {"stuff"},
    {"scotty###"},
    {"coords"},
    {"view"},
    {"time"},
    {"unlock"},
    {"cashman"},
    {"items"},
    {"rate"},
    {"skill#"},
    {"beta"},
    {"hyper"},
    {"monsters"},
    {"<RESERVED>"},
    {"<RESERVED>"},
    {"todd"},
    {"showmap"},
    {"kroz"},
    {"allen"},
    {"clip"},
    {"weapons"},
    {"inventory"},
    {"keys"},
    {"debug"}
};


char cheatbuf[10];
unsigned char cheatbuflen;
void cheats(void)
{
    short ch, i, j, k=0, weapon;
    static char z=0;
    char consolecheat = 0;  // JBF 20030914

    if (osdcmd_cheatsinfo_stat.cheatnum != -1) {        // JBF 20030914
      k = osdcmd_cheatsinfo_stat.cheatnum;
      osdcmd_cheatsinfo_stat.cheatnum = -1;
      consolecheat = 1;
    }

    if( (ps[myconnectindex].gm&MODE_TYPE) || (ps[myconnectindex].gm&MODE_MENU))
        return;

    if (VOLUMEONE && !z) {
        strcpy(cheatquotes[2],"scotty##");
        strcpy(cheatquotes[6],"<RESERVED>");
        z=1;
    }

#ifdef BETA
    return;
#endif

    if (consolecheat && numplayers < 2 && ud.recstat == 0)
      goto FOUNDCHEAT;

    if ( ps[myconnectindex].cheat_phase == 1)
    {
       while (KB_KeyWaiting())
       {
          ch = Btolower(KB_Getch());

          if( !( (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ) )
          {
             ps[myconnectindex].cheat_phase = 0;
//             FTA(46,&ps[myconnectindex]);
             return;
          }

          cheatbuf[cheatbuflen++] = ch;
          cheatbuf[cheatbuflen] = 0;
          KB_ClearKeysDown();

          if(cheatbuflen > 11)
          {
              ps[myconnectindex].cheat_phase = 0;
              return;
          }

          for(k = 0;k < NUMCHEATCODES;k++)
          {
              for(j = 0;j<cheatbuflen;j++)
              {
                  if( cheatbuf[j] == cheatquotes[k][j] || (cheatquotes[k][j] == '#' && ch >= '0' && ch <= '9') )
                  {
                      if( cheatquotes[k][j+1] == 0 ) goto FOUNDCHEAT;
                      if(j == cheatbuflen-1) return;
                  }
                  else break;
              }
          }

          ps[myconnectindex].cheat_phase = 0;
          return;

          FOUNDCHEAT:
          {
                switch(k)
                {
                    case 21:
if (VOLUMEONE) {
                        j = 6;
} else {
                        j = 0;
}

                        for ( weapon = PISTOL_WEAPON;weapon < MAX_WEAPONS-j;weapon++ )
                        {
                            addammo( weapon, &ps[myconnectindex], max_ammo_amount[weapon] );
                            ps[myconnectindex].gotweapon[weapon]  = 1;
                        }

                        KB_FlushKeyBoardQueue();
                        ps[myconnectindex].cheat_phase = 0;
                        FTA(119,&ps[myconnectindex]);
                        return;
                    case 22:
                        KB_FlushKeyBoardQueue();
                        ps[myconnectindex].cheat_phase = 0;
                        ps[myconnectindex].steroids_amount =         400;
                        ps[myconnectindex].heat_amount     =        1200;
                        ps[myconnectindex].boot_amount          =    200;
                        ps[myconnectindex].shield_amount =           100;
                        ps[myconnectindex].scuba_amount =            6400;
                        ps[myconnectindex].holoduke_amount =         2400;
                        ps[myconnectindex].jetpack_amount =          1600;
                        ps[myconnectindex].firstaid_amount =         max_player_health;
                        FTA(120,&ps[myconnectindex]);
                        ps[myconnectindex].cheat_phase = 0;
                        return;
                    case 23:
                        ps[myconnectindex].got_access =              7;
                        KB_FlushKeyBoardQueue();
                        ps[myconnectindex].cheat_phase = 0;
                        FTA(121,&ps[myconnectindex]);
                        return;
                    case 24:
                        debug_on = 1-debug_on;
                        KB_FlushKeyBoardQueue();
                        ps[myconnectindex].cheat_phase = 0;
                        break;
                    case 20:
                        ud.clipping = 1-ud.clipping;
                        KB_FlushKeyBoardQueue();
                        ps[myconnectindex].cheat_phase = 0;
                        FTA(112+ud.clipping,&ps[myconnectindex]);
                        return;

                    case 15:
                        ps[myconnectindex].gm = MODE_EOL;
                        ps[myconnectindex].cheat_phase = 0;
                        KB_FlushKeyBoardQueue();
                        return;

                    case 19:
                        FTA(79,&ps[myconnectindex]);
                        ps[myconnectindex].cheat_phase = 0;
                        KB_ClearKeyDown(sc_N);
                        return;
                    case 0:
                    case 18:

                        ud.god = 1-ud.god;

                        if(ud.god)
                        {
                            pus = 1;
                            pub = 1;
                            sprite[ps[myconnectindex].i].cstat = 257;

                            hittype[ps[myconnectindex].i].temp_data[0] = 0;
                            hittype[ps[myconnectindex].i].temp_data[1] = 0;
                            hittype[ps[myconnectindex].i].temp_data[2] = 0;
                            hittype[ps[myconnectindex].i].temp_data[3] = 0;
                            hittype[ps[myconnectindex].i].temp_data[4] = 0;
                            hittype[ps[myconnectindex].i].temp_data[5] = 0;

                            sprite[ps[myconnectindex].i].hitag = 0;
                            sprite[ps[myconnectindex].i].lotag = 0;
                            sprite[ps[myconnectindex].i].pal =
                                ps[myconnectindex].palookup;

                            FTA(17,&ps[myconnectindex]);
                        }
                        else
                        {
                            ud.god = 0;
                            sprite[ps[myconnectindex].i].extra = max_player_health;
                            hittype[ps[myconnectindex].i].extra = -1;
                            ps[myconnectindex].last_extra = max_player_health;
                            FTA(18,&ps[myconnectindex]);
                        }

                        sprite[ps[myconnectindex].i].extra = max_player_health;
                        hittype[ps[myconnectindex].i].extra = 0;
                        ps[myconnectindex].cheat_phase = 0;
                        KB_FlushKeyBoardQueue();

                        return;

                    case 1:

if (VOLUMEONE) {
                        j = 6;
} else {
                        j = 0;
}
                        for ( weapon = PISTOL_WEAPON;weapon < MAX_WEAPONS-j;weapon++ )
                           ps[myconnectindex].gotweapon[weapon]  = 1;

                        for ( weapon = PISTOL_WEAPON;
                              weapon < (MAX_WEAPONS-j);
                              weapon++ )
                            addammo( weapon, &ps[myconnectindex], max_ammo_amount[weapon] );

                        ps[myconnectindex].ammo_amount[GROW_WEAPON] = 50;

                        ps[myconnectindex].steroids_amount =         400;
                        ps[myconnectindex].heat_amount     =        1200;
                        ps[myconnectindex].boot_amount          =    200;
                        ps[myconnectindex].shield_amount =           100;
                        ps[myconnectindex].scuba_amount =            6400;
                        ps[myconnectindex].holoduke_amount =         2400;
                        ps[myconnectindex].jetpack_amount =          1600;
                        ps[myconnectindex].firstaid_amount =         max_player_health;

                        ps[myconnectindex].got_access =              7;
                        FTA(5,&ps[myconnectindex]);
                        ps[myconnectindex].cheat_phase = 0;


//                        FTA(21,&ps[myconnectindex]);
                        ps[myconnectindex].cheat_phase = 0;
                        KB_FlushKeyBoardQueue();
                        ps[myconnectindex].inven_icon = 1;
                        return;

                    case 2:
                    case 10:

                        if(k == 2)
                        {
              if (!consolecheat) {      // JBF 20030914
                            short volnume,levnume;
                if (VOLUMEALL) {
                              volnume = cheatbuf[6] - '0';
                              levnume = (cheatbuf[7] - '0')*10+(cheatbuf[8]-'0');
                } else {
                              volnume =  cheatbuf[6] - '0';
                              levnume =  cheatbuf[7] - '0';
                }

                            volnume--;
                            levnume--;

                if( VOLUMEONE && volnume > 0 )
                            {
                                ps[myconnectindex].cheat_phase = 0;
                                KB_FlushKeyBoardQueue();
                                return;
                            }
                else
                            if(PLUTOPAK && volnume > 4)
                            {
                                ps[myconnectindex].cheat_phase = 0;
                                KB_FlushKeyBoardQueue();
                                return;
                            }
                            else
                            if(!PLUTOPAK && volnume > 3)
                            {
                                ps[myconnectindex].cheat_phase = 0;
                                KB_FlushKeyBoardQueue();
                                return;
                            }
                            else

                            if(volnume == 0)
                            {
                                if(levnume > 5)
                                {
                                    ps[myconnectindex].cheat_phase = 0;
                                    KB_FlushKeyBoardQueue();
                                    return;
                                }
                            }
                            else
                            {
                                if(levnume >= 11)
                                {
                                    ps[myconnectindex].cheat_phase = 0;
                                    KB_FlushKeyBoardQueue();
                                    return;
                                }
                            }

                ud.m_volume_number = ud.volume_number = volnume;
                            ud.m_level_number = ud.level_number = levnume;
              } else {  // JBF 20030914
                ud.m_volume_number = ud.volume_number = osdcmd_cheatsinfo_stat.volume;
                            ud.m_level_number = ud.level_number = osdcmd_cheatsinfo_stat.level;
              }

                        }
                        else ud.m_player_skill = ud.player_skill =
                            cheatbuf[5] - '1';

                        if(numplayers > 1 && myconnectindex == connecthead)
                        {
                            tempbuf[0] = 5;
                            tempbuf[1] = ud.m_level_number;
                            tempbuf[2] = ud.m_volume_number;
                            tempbuf[3] = ud.m_player_skill;
                            tempbuf[4] = ud.m_monsters_off;
                            tempbuf[5] = ud.m_respawn_monsters;
                            tempbuf[6] = ud.m_respawn_items;
                            tempbuf[7] = ud.m_respawn_inventory;
                            tempbuf[8] = ud.m_coop;
                            tempbuf[9] = ud.m_marker;
                            tempbuf[10] = ud.m_ffire;

                            for(i=connecthead;i>=0;i=connectpoint2[i])
                                sendpacket(i,(unsigned char *)tempbuf,11);
                        }
                        else ps[myconnectindex].gm |= MODE_RESTART;

                        ps[myconnectindex].cheat_phase = 0;
                        KB_FlushKeyBoardQueue();
                        return;

                    case 3:
                        ps[myconnectindex].cheat_phase = 0;
                        ud.coords = 1-ud.coords;
                        KB_FlushKeyBoardQueue();
                        return;

                    case 4:
                        if( ps[myconnectindex].over_shoulder_on )
                            ps[myconnectindex].over_shoulder_on = 0;
                        else
                        {
                            ps[myconnectindex].over_shoulder_on = 1;
                            cameradist = 0;
                            cameraclock = totalclock;
                        }
                        FTA(22,&ps[myconnectindex]);
                        ps[myconnectindex].cheat_phase = 0;
                        KB_FlushKeyBoardQueue();
                        return;
                    case 5:

                        FTA(21,&ps[myconnectindex]);
                        ps[myconnectindex].cheat_phase = 0;
                        KB_FlushKeyBoardQueue();
                        return;

                    case 6:
                if (VOLUMEONE) return;

                        for(i=numsectors-1;i>=0;i--) //Unlock
                        {
                            j = sector[i].lotag;
                            if(j == -1 || j == 32767) continue;
                            if( (j & 0x7fff) > 2 )
                            {
                                if( j&(0xffff-16384) )
                                    sector[i].lotag &= (0xffff-16384);
                                operatesectors(i,ps[myconnectindex].i);
                            }
                        }
                        operateforcefields(ps[myconnectindex].i,-1);

                        FTA(100,&ps[myconnectindex]);
                        ps[myconnectindex].cheat_phase = 0;
                        KB_FlushKeyBoardQueue();
                        return;

                    case 7:
                        ud.cashman = 1-ud.cashman;
                        KB_ClearKeyDown(sc_N);
                        ps[myconnectindex].cheat_phase = 0;
                        return;
                    case 8:

                        ps[myconnectindex].steroids_amount =         400;
                        ps[myconnectindex].heat_amount     =        1200;
                        ps[myconnectindex].boot_amount          =    200;
                        ps[myconnectindex].shield_amount =           100;
                        ps[myconnectindex].scuba_amount =            6400;
                        ps[myconnectindex].holoduke_amount =         2400;
                        ps[myconnectindex].jetpack_amount =          1600;

                        ps[myconnectindex].firstaid_amount =         max_player_health;
                        ps[myconnectindex].got_access =              7;
                        FTA(5,&ps[myconnectindex]);
                        ps[myconnectindex].cheat_phase = 0;
                        KB_FlushKeyBoardQueue();
                        return;
                    case 17: // SHOW ALL OF THE MAP TOGGLE;
                        ud.showallmap = 1-ud.showallmap;
                        if(ud.showallmap)
                        {
                            for(i=0;i<(MAXSECTORS>>3);i++)
                                show2dsector[i] = 255;
                            for(i=0;i<(MAXWALLS>>3);i++)
                                show2dwall[i] = 255;
                            FTA(111,&ps[myconnectindex]);
                        }
                        else
                        {
                            for(i=0;i<(MAXSECTORS>>3);i++)
                                show2dsector[i] = 0;
                            for(i=0;i<(MAXWALLS>>3);i++)
                                show2dwall[i] = 0;
                            FTA(1,&ps[myconnectindex]);
                        }
                        ps[myconnectindex].cheat_phase = 0;
                        KB_FlushKeyBoardQueue();
                        return;

                    case 16:
                        FTA(99,&ps[myconnectindex]);
                        ps[myconnectindex].cheat_phase = 0;
                        KB_FlushKeyBoardQueue();
                        return;
                    case 9:
                        ud.tickrate = !ud.tickrate;
                        ps[myconnectindex].cheat_phase = 0;
                        KB_FlushKeyBoardQueue();
                        return;
                    case 11:
                        FTA(105,&ps[myconnectindex]);
                        KB_ClearKeyDown(sc_H);
                        ps[myconnectindex].cheat_phase = 0;
                        KB_FlushKeyBoardQueue();
                        return;
                    case 12:
                        ps[myconnectindex].steroids_amount = 399;
                        ps[myconnectindex].heat_amount = 1200;
                        ps[myconnectindex].cheat_phase = 0;
                        FTA(37,&ps[myconnectindex]);
                        KB_FlushKeyBoardQueue();
                        return;
                    case 13:
                        if(actor_tog == 3) actor_tog = 0;
                        actor_tog++;
                        ps[screenpeek].cheat_phase = 0;
                        KB_FlushKeyBoardQueue();
                        return;
                    case 14:
                    case 25:
                        ud.eog = 1;
                        ps[myconnectindex].gm |= MODE_EOL;
                        KB_FlushKeyBoardQueue();
                        return;
                }
             }
          }
       }

    else
    {
        if( KB_KeyPressed(sc_D) )
        {
            if( ps[myconnectindex].cheat_phase >= 0 && numplayers < 2 && ud.recstat == 0)
                ps[myconnectindex].cheat_phase = -1;
        }

        if( KB_KeyPressed(sc_N) )
        {
            if( ps[myconnectindex].cheat_phase == -1 )
            {
                if(ud.player_skill == 4)
                {
                    FTA(22,&ps[myconnectindex]);
                    ps[myconnectindex].cheat_phase = 0;
                }
                else
                {
                    ps[myconnectindex].cheat_phase = 1;
//                    FTA(25,&ps[myconnectindex]);
                    cheatbuflen = 0;
                }
                KB_FlushKeyboardQueue();
            }
            else if(ps[myconnectindex].cheat_phase != 0)
            {
                ps[myconnectindex].cheat_phase = 0;
                KB_ClearKeyDown(sc_D);
                KB_ClearKeyDown(sc_N);
            }
        }
    }
}


int nonsharedtimer,screencaptured = 0;
void nonsharedkeys(void)
{
    short i,ch;
    int j;

    if(ud.recstat == 2)
    {
        ControlInfo noshareinfo;
        CONTROL_GetInput( &noshareinfo );
    }

    if (screencaptured)
    {
        FTA(103,&ps[myconnectindex]);
        screencaptured = 0;
    }
    if( KB_KeyPressed( sc_F12 ) )
    {
        char *tpl;
        if (NAM) tpl = "nam00000.pcx";
        else tpl = "duke0000.pcx";
        KB_ClearKeyDown( sc_F12 );
        screencapture(tpl,2);
        screencaptured = 1;
    }

    if( !ALT_IS_PRESSED && ud.overhead_on == 0)
        {
            if( BUTTON( gamefunc_Enlarge_Screen ) )
            {
                CONTROL_ClearButton( gamefunc_Enlarge_Screen );
                if(ud.screen_size > 0)
                    sound(THUD);
                ud.screen_size -= 4;
                vscrn();
            }
            if( BUTTON( gamefunc_Shrink_Screen ) )
            {
                CONTROL_ClearButton( gamefunc_Shrink_Screen );
                if(ud.screen_size < 64) sound(THUD);
                ud.screen_size += 4;
                vscrn();
            }
        }

    if( ps[myconnectindex].cheat_phase == 1 || (ps[myconnectindex].gm&(MODE_MENU|MODE_TYPE))) return;

    if( BUTTON(gamefunc_See_Coop_View) && ( ud.coop == 1 || ud.recstat == 2) )
    {
        CONTROL_ClearButton( gamefunc_See_Coop_View );
        screenpeek = connectpoint2[screenpeek];
        if(screenpeek == -1) screenpeek = connecthead;
        restorepalette = 1;
    }

    if( ud.multimode > 1 && BUTTON(gamefunc_Show_Opponents_Weapon) )
    {
        CONTROL_ClearButton(gamefunc_Show_Opponents_Weapon);
        ud.showweapons = 1-ud.showweapons;
        ShowOpponentWeapons = ud.showweapons;
        FTA(82-ud.showweapons,&ps[screenpeek]);
    }

    if( BUTTON(gamefunc_Toggle_Crosshair) )
    {
        CONTROL_ClearButton(gamefunc_Toggle_Crosshair);
        ud.crosshair = 1-ud.crosshair;
        FTA(21-ud.crosshair,&ps[screenpeek]);
    }

    if(ud.overhead_on && BUTTON(gamefunc_Map_Follow_Mode) )
    {
        CONTROL_ClearButton(gamefunc_Map_Follow_Mode);
        ud.scrollmode = 1-ud.scrollmode;
        if(ud.scrollmode)
        {
            ud.folx = ps[screenpeek].oposx;
            ud.foly = ps[screenpeek].oposy;
            ud.fola = ps[screenpeek].oang;
        }
        FTA(83+ud.scrollmode,&ps[myconnectindex]);
    }

    if( SHIFTS_IS_PRESSED || ALT_IS_PRESSED )
    {
        i = 0;
        if( KB_KeyPressed( sc_F1) ) { KB_ClearKeyDown(sc_F1);i = 1; }
        if( KB_KeyPressed( sc_F2) ) { KB_ClearKeyDown(sc_F2);i = 2; }
        if( KB_KeyPressed( sc_F3) ) { KB_ClearKeyDown(sc_F3);i = 3; }
        if( KB_KeyPressed( sc_F4) ) { KB_ClearKeyDown(sc_F4);i = 4; }
        if( KB_KeyPressed( sc_F5) ) { KB_ClearKeyDown(sc_F5);i = 5; }
        if( KB_KeyPressed( sc_F6) ) { KB_ClearKeyDown(sc_F6);i = 6; }
        if( KB_KeyPressed( sc_F7) ) { KB_ClearKeyDown(sc_F7);i = 7; }
        if( KB_KeyPressed( sc_F8) ) { KB_ClearKeyDown(sc_F8);i = 8; }
        if( KB_KeyPressed( sc_F9) ) { KB_ClearKeyDown(sc_F9);i = 9; }
        if( KB_KeyPressed( sc_F10) ) {KB_ClearKeyDown(sc_F10);i = 10; }

        if(i)
        {
            if(SHIFTS_IS_PRESSED)
            {
                if(i == 5 && ps[myconnectindex].fta > 0 && ps[myconnectindex].ftq == 26)
                {
                    music_select++;
if (VOLUMEALL) {
                    if(music_select == 44) music_select = 0;
} else {
                    if(music_select == 6) music_select = 0;
}
                    strcpy(buf,"PLAYING ");
                    strcat(buf,&music_fn[0][music_select][0]);
                    playmusic(&music_fn[0][music_select][0]);
                    strcpy(&fta_quotes[26][0],buf);
                    FTA(26,&ps[myconnectindex]);
                    return;
                }

                adduserquote(ud.ridecule[i-1]);

                ch = 0;

                tempbuf[ch] = 4;
                tempbuf[ch+1] = 255;
                tempbuf[ch+2] = 0;
                strcat((char*)tempbuf+2,ud.ridecule[i-1]);

                i = 2+strlen(ud.ridecule[i-1]);

                if(ud.multimode > 1)
                for(ch=connecthead;ch>=0;ch=connectpoint2[ch])
                {
                    if (ch != myconnectindex) sendpacket(ch,tempbuf,i);
                    if ((!networkmode) && (myconnectindex != connecthead)) break; //slaves in M/S mode only send to master
                }

                pus = NUMPAGES;
                pub = NUMPAGES;

                return;

            }

            if(ud.lockout == 0)
                if(SoundToggle && ALT_IS_PRESSED && ( RTS_NumSounds() > 0 ) && rtsplaying == 0 && VoiceToggle )
            {
                rtsptr = (char *)RTS_GetSound (i-1);
                FX_PlayAuto3D( rtsptr,RTS_SoundLength(i-1),0,0,0,255,-i);

                rtsplaying = 7;

                if(ud.multimode > 1)
                {
                    tempbuf[0] = 7;
                    tempbuf[1] = i;

                    for(ch=connecthead;ch>=0;ch=connectpoint2[ch])
                          {
                                if(ch != myconnectindex) sendpacket(ch,(unsigned char *)tempbuf,2);
                                if ((!networkmode) && (myconnectindex != connecthead)) break; //slaves in M/S mode only send to master
                          }
                }

                pus = NUMPAGES;
                pub = NUMPAGES;

                return;
            }
        }
    }

    if(!ALT_IS_PRESSED && !SHIFTS_IS_PRESSED)
    {

        if( ud.multimode > 1 && BUTTON(gamefunc_SendMessage) )
        {
            KB_FlushKeyboardQueue();
            CONTROL_ClearButton( gamefunc_SendMessage );
            ps[myconnectindex].gm |= MODE_TYPE;
            typebuf[0] = 0;
            inputloc = 0;
        }

        if( KB_KeyPressed(sc_F1) || ( ud.show_help && ( KB_KeyPressed(sc_Space) || KB_KeyPressed(sc_Enter) || KB_KeyPressed(sc_kpad_Enter) ) ) )
        {
            KB_ClearKeyDown(sc_F1);
            KB_ClearKeyDown(sc_Space);
            KB_ClearKeyDown(sc_kpad_Enter);
            KB_ClearKeyDown(sc_Enter);
            ud.show_help ++;

            if( ud.show_help > 2 )
            {
                ud.show_help = 0;
                if(ud.multimode < 2 && ud.recstat != 2) ready2send = 1;
                vscrn();
            }
            else
            {
                setview(0,0,xdim-1,ydim-1);
                if(ud.multimode < 2 && ud.recstat != 2)
                {
                    ready2send = 0;
                    totalclock = ototalclock;
                }
            }
        }

//        if(ud.multimode < 2)
        {
            if(ud.recstat != 2 && KB_KeyPressed( sc_F2 ) )
            {
                KB_ClearKeyDown( sc_F2 );

                if(movesperpacket == 4 && connecthead != myconnectindex)
                    return;

                FAKE_F2:
                if(sprite[ps[myconnectindex].i].extra <= 0)
                {
                    FTA(118,&ps[myconnectindex]);
                    return;
                }
                cmenu(350);
                screencapt = 1;
                displayrooms(myconnectindex,65536);
                screencapt = 0;
                FX_StopAllSounds();
                clearsoundlocks();

//                setview(0,0,xdim-1,ydim-1);
                ps[myconnectindex].gm |= MODE_MENU;

                if(ud.multimode < 2)
                {
                    ready2send = 0;
                    totalclock = ototalclock;
                    screenpeek = myconnectindex;
                }
            }

            if(KB_KeyPressed( sc_F3 ))
            {
                KB_ClearKeyDown( sc_F3 );

                if(movesperpacket == 4 && connecthead != myconnectindex)
                    return;

                cmenu(300);
                FX_StopAllSounds();
                clearsoundlocks();

//                setview(0,0,xdim-1,ydim-1);
                ps[myconnectindex].gm |= MODE_MENU;
                if(ud.multimode < 2 && ud.recstat != 2)
                {
                    ready2send = 0;
                    totalclock = ototalclock;
                }
                screenpeek = myconnectindex;
            }
        }

        if(KB_KeyPressed( sc_F4 ) && FXDevice >= 0 )
        {
            KB_ClearKeyDown( sc_F4 );
            FX_StopAllSounds();
            clearsoundlocks();

            ps[myconnectindex].gm |= MODE_MENU;
            if(ud.multimode < 2 && ud.recstat != 2)
            {
                ready2send = 0;
                totalclock = ototalclock;
            }
            cmenu(701);

        }

        if( KB_KeyPressed( sc_F6 ) && (ps[myconnectindex].gm&MODE_GAME))
        {
            KB_ClearKeyDown( sc_F6 );

            if(movesperpacket == 4 && connecthead != myconnectindex)
                return;

            if(lastsavedpos == -1) goto FAKE_F2;

            KB_FlushKeyboardQueue();

            if(sprite[ps[myconnectindex].i].extra <= 0)
            {
                FTA(118,&ps[myconnectindex]);
                return;
            }
            screencapt = 1;
            displayrooms(myconnectindex,65536);
            screencapt = 0;
            if( lastsavedpos >= 0 )
            {
                inputloc = strlen(&ud.savegame[lastsavedpos][0]);
                current_menu = 360+lastsavedpos;
                probey = lastsavedpos;
            }
            FX_StopAllSounds();
            clearsoundlocks();

            setview(0,0,xdim-1,ydim-1);
            ps[myconnectindex].gm |= MODE_MENU;
            if(ud.multimode < 2 && ud.recstat != 2)
            {
                ready2send = 0;
                totalclock = ototalclock;
            }
        }

        if(KB_KeyPressed( sc_F7 ) )
        {
            KB_ClearKeyDown(sc_F7);
            if( ps[myconnectindex].over_shoulder_on )
                ps[myconnectindex].over_shoulder_on = 0;
            else
            {
                ps[myconnectindex].over_shoulder_on = 1;
                cameradist = 0;
                cameraclock = totalclock;
            }
            FTA(109+ps[myconnectindex].over_shoulder_on,&ps[myconnectindex]);
        }

        if( KB_KeyPressed( sc_F5 ) && MusicDevice >= 0 )
        {
            KB_ClearKeyDown( sc_F5 );
            strcpy(buf,&music_fn[0][music_select][0]);
            strcat(buf,".  USE SHIFT-F5 TO CHANGE.");
            strcpy(&fta_quotes[26][0],buf);
            FTA(26,&ps[myconnectindex]);

        }

        if(KB_KeyPressed( sc_F8 ))
        {
            KB_ClearKeyDown( sc_F8 );
            ud.fta_on = !ud.fta_on;
            if(ud.fta_on) FTA(23,&ps[myconnectindex]);
            else
            {
                ud.fta_on = 1;
                FTA(24,&ps[myconnectindex]);
                ud.fta_on = 0;
            }
        }

        if(KB_KeyPressed( sc_F9 ) && (ps[myconnectindex].gm&MODE_GAME) )
        {
            KB_ClearKeyDown( sc_F9 );

            if(movesperpacket == 4 && myconnectindex != connecthead)
                return;

            if( lastsavedpos >= 0 ) cmenu(15001);
            else cmenu(25000);
            FX_StopAllSounds();
            clearsoundlocks();
            ps[myconnectindex].gm |= MODE_MENU;
            if(ud.multimode < 2 && ud.recstat != 2)
            {
                ready2send = 0;
                totalclock = ototalclock;
            }
        }

        if(KB_KeyPressed( sc_F10 ))
        {
            KB_ClearKeyDown( sc_F10 );
            cmenu(500);
            FX_StopAllSounds();
            clearsoundlocks();
            ps[myconnectindex].gm |= MODE_MENU;
            if(ud.multimode < 2 && ud.recstat != 2)
            {
                ready2send = 0;
                totalclock = ototalclock;
            }
        }


        if( ud.overhead_on != 0)
        {

            j = totalclock-nonsharedtimer; nonsharedtimer += j;
            if ( BUTTON( gamefunc_Enlarge_Screen ) )
                ps[myconnectindex].zoom += mulscale6(j,max(ps[myconnectindex].zoom,256));
            if ( BUTTON( gamefunc_Shrink_Screen ) )
                ps[myconnectindex].zoom -= mulscale6(j,max(ps[myconnectindex].zoom,256));

            if( (ps[myconnectindex].zoom > 2048) )
                ps[myconnectindex].zoom = 2048;
            if( (ps[myconnectindex].zoom < 48) )
                ps[myconnectindex].zoom = 48;

        }
    }

    if( KB_KeyPressed(sc_Escape) && ud.overhead_on && ps[myconnectindex].newowner == -1 )
    {
        KB_ClearKeyDown( sc_Escape );
        ud.last_overhead = ud.overhead_on;
        ud.overhead_on = 0;
        ud.scrollmode = 0;
        vscrn();
    }

    if( BUTTON(gamefunc_AutoRun) )
    {
        CONTROL_ClearButton(gamefunc_AutoRun);
        ud.auto_run = 1-ud.auto_run;
    RunMode = ud.auto_run;
        FTA(85+ud.auto_run,&ps[myconnectindex]);
    }

    if( BUTTON(gamefunc_Map) )
    {
        CONTROL_ClearButton( gamefunc_Map );
        if( ud.last_overhead != ud.overhead_on && ud.last_overhead)
        {
            ud.overhead_on = ud.last_overhead;
            ud.last_overhead = 0;
        }
        else
        {
            ud.overhead_on++;
            if(ud.overhead_on == 3 ) ud.overhead_on = 0;
            ud.last_overhead = ud.overhead_on;
        }
        restorepalette = 1;
        vscrn();
    }

    if(KB_KeyPressed( sc_F11 ))
    {
        KB_ClearKeyDown( sc_F11 );
        if(SHIFTS_IS_PRESSED) ud.brightness-=4;
        else ud.brightness+=4;

        if (ud.brightness > (7<<2) )
            ud.brightness = 0;
        else if(ud.brightness < 0)
            ud.brightness = (7<<2);

        setbrightness(ud.brightness>>2,&ps[myconnectindex].palette[0],0);
        if(ud.brightness < 20) FTA( 29 + (ud.brightness>>2) ,&ps[myconnectindex]);
        else if(ud.brightness < 40) FTA( 96 + (ud.brightness>>2) - 5,&ps[myconnectindex]);
    }
}



#define ARGCHAR "-"
void comlinehelp(void)
{
    char *s = "Command line help.\n"
        ARGCHAR "?\t\tThis help message\n"
        ARGCHAR "l##\t\tLevel (1-11)\n"
        ARGCHAR "v#\t\tVolume (1-4)\n"
        ARGCHAR "s#\t\tSkill (1-4)\n"
        ARGCHAR "r\t\tRecord demo\n"
        ARGCHAR "dFILE\t\tStart to play demo FILE\n"
        ARGCHAR "m\t\tNo monsters\n"
        ARGCHAR "ns\t\tNo sound\n"
        ARGCHAR "nm\t\tNo music\n"
        ARGCHAR "t#\t\tRespawn, 1 = Monsters, 2 = Items, 3 = Inventory, x = All\n"
        ARGCHAR "c#\t\tMP mode, 1 = DukeMatch(spawn), 2 = Coop, 3 = Dukematch(no spawn)\n"
        ARGCHAR "q#\t\tFake multiplayer (2-8 players)\n"
        ARGCHAR "a\t\tUse player AI (fake multiplayer only)\n"
        ARGCHAR "f#\t\tSend fewer packets (1, 2, 4) (multiplayer only)\n"
        ARGCHAR "gFILE\t\tUse multiple group files\n"
        ARGCHAR "jDIRECTORY\t\tAdd a directory to the file path stack\n"
        ARGCHAR "hFILE\t\tUse FILE instead of DUKE3D.DEF\n"
        ARGCHAR "xFILE\t\tCompile FILE (default GAME.CON)\n"
        ARGCHAR "u#########\tUser's favorite weapon order (default: 3425689071)\n"
        ARGCHAR "#\t\tLoad and run a game (slot 0-9)\n"
        ARGCHAR "map FILE\tUse a map FILE\n"
        ARGCHAR "name NAME\tFoward NAME\n"
        ARGCHAR "nam\t\tActivates NAM compatibility mode (sets CON to NAM.CON and GRP to NAM.GRP)\n"
        ARGCHAR "setup\t\tDisplays the configuration dialogue box\n"
        ARGCHAR "nosetup\t\tPrevents display of the configuration dialogue box\n"
        ARGCHAR "net\t\tNet mode game (see documentation)\n"
        ;
    wm_msgbox("Duke3D Vamped", "%s", s);
}

void checkcommandline(int argc, char const * const *argv)
{
    short i, j;
    char const *c;

    i = 1;

    ud.fta_on = 1;
    ud.god = 0;
    ud.m_respawn_items = 0;
    ud.m_respawn_monsters = 0;
    ud.m_respawn_inventory = 0;
    ud.warp_on = 0;
    ud.cashman = 0;
    ud.m_player_skill = ud.player_skill = 2;
    ud.wchoice[0][0] = 3;
    ud.wchoice[0][1] = 4;
    ud.wchoice[0][2] = 5;
    ud.wchoice[0][3] = 7;
    ud.wchoice[0][4] = 8;
    ud.wchoice[0][5] = 6;
    ud.wchoice[0][6] = 0;
    ud.wchoice[0][7] = 2;
    ud.wchoice[0][8] = 9;
    ud.wchoice[0][9] = 1;

    if(argc > 1)
    {
        while(i < argc)
        {
            c = argv[i];
            if (*c == '-')
            {
                c++;

                if (!Bstrcasecmp(c,"net")) {
                    netparam = ++i;
                    for (; i<argc; i++)
                        if (!strcmp(argv[i], "--")) break;
                    endnetparam = i;
                }
                else if (!Bstrcasecmp(c,"name")) {
                    if (argc > i+1) {
                        CommandName = argv[i+1];
                        i++;
                    }
                }
                else if (!Bstrcasecmp(c,"map")) {
                    if (argc > i+1) {
                        CommandMap = argv[i+1];
                        i++;
                    }
                }
                else if (!Bstrcasecmp(c,"setup")) {
                    CommandSetup = 1;
                }
                else if (!Bstrcasecmp(c,"nosetup")) {
                    CommandSetup = -1;
                }
                else if (!Bstrcasecmp(c,"nam")) {
                    strcpy(duke3dgrp, "nam.grp");
                }
#ifdef __AMIGA__
                else if (!Bstrcasecmp(c, "cacheprint")) {
                    CachePrintMode = 1;
                }
#endif
                else
                switch(*c)
                {
                    case '?':
                        comlinehelp();
                        exit(0);
                        break;
                    case 'a':
                    case 'A':
                        ud.playerai = 1;
                        buildprintf("Other player AI.\n");
                        break;
                    case 'c':
                    case 'C':
                        c++;
                        if(*c == '1' || *c == '2' || *c == '3' )
                            ud.m_coop = *c - '0' - 1;
                        else ud.m_coop = 0;

                        switch(ud.m_coop)
                        {
                            case 0:
                                buildprintf("Dukematch (spawn).\n");
                                break;
                            case 1:
                                buildprintf("Cooperative play.\n");
                                break;
                            case 2:
                                buildprintf("Dukematch (no spawn).\n");
                                break;
                        }

                        break;
                    case 'd':
                    case 'D':
                        c++;
                        strcpy(firstdemofile,c);
                        if( strchr(firstdemofile,'.') == 0)
                            strcat(firstdemofile,".dmo");
                        buildprintf("Play demo %s.\n",firstdemofile);
                        break;
                    case 'f':
                    case 'F':
                        c++;
                        if(*c == '1')
                            movesperpacket = 1;
                        if(*c == '2')
                            movesperpacket = 2;
                        if(*c == '4')
                        {
                            movesperpacket = 4;
                            setpackettimeout(0x3fffffff,0x3fffffff);
                        }
                        break;
                    case 'g':
                    case 'G':
                        c++;
                        if(!*c) break;
                        strcpy(buf,c);
                        if( strchr(buf,'.') == 0)
                            strcat(buf,".grp");

                        {
                            struct strllist *s;
                            s = (struct strllist *)calloc(1,sizeof(struct strllist));
                            s->str = strdup(buf);
                            if (CommandGrps) {
                                struct strllist *t;
                                for (t = CommandGrps; t->next; t=t->next) ;
                                t->next = s;
                            } else {
                                CommandGrps = s;
                            }
                        }
                        break;
                    case 'h':
                    case 'H':
                        c++;
                        if (*c) {
                            duke3ddef = c;
                            buildprintf("Using DEF file %s.\n",duke3ddef);
                        }
                        break;
                    case 'i':
                    case 'I':
                        c++;
                        buildprintf("Warning: legacy network mode argument ignored. Use \"-net -n%c\" instead.\n",
                            c[0]);
                        break;
                    case 'j':
                    case 'J':
                        c++;
                        if(!*c) break;
                        {
                            struct strllist *s;
                            s = (struct strllist *)calloc(1,sizeof(struct strllist));
                            s->str = strdup(c);
                            if (CommandPaths) {
                                struct strllist *t;
                                for (t = CommandPaths; t->next; t=t->next) ;
                                t->next = s;
                            } else {
                                CommandPaths = s;
                            }
                        }
                        break;
                    case 'l':
                    case 'L':
                        ud.warp_on = 1;
                        c++;
                        ud.m_level_number = ud.level_number = (atol(c)-1)%11;
                        break;
                    case 'm':
                    case 'M':
                        if( *(c+1) != 'a' && *(c+1) != 'A' )
                        {
                            ud.m_monsters_off = 1;
                            ud.m_player_skill = ud.player_skill = 0;
                            buildprintf("Monsters off.\n");
                        }
                        break;
                    case 'n':
                    case 'N':
                        c++;
                        if(*c == 's' || *c == 'S')
                        {
                            CommandSoundToggleOff = 2;
                            buildprintf("Sound off.\n");
                        }
                        else if(*c == 'm' || *c == 'M')
                        {
                            CommandMusicToggleOff = 1;
                            buildprintf("Music off.\n");
                        }
                        else
                        {
                            comlinehelp();
                            exit(-1);
                        }
                        break;
                    case 'q':
                    case 'Q':
                        buildprintf("Fake multiplayer mode.\n");
                        if( *(++c) == 0) CommandFakeMulti = 1;
                        else CommandFakeMulti = min(MAXPLAYERS, atoi(c));
                        ud.m_coop = ud.coop = 0;
                        ud.m_marker = ud.marker = 1;
                        ud.m_respawn_monsters = ud.respawn_monsters = 1;
                        ud.m_respawn_items = ud.respawn_items = 1;
                        ud.m_respawn_inventory = ud.respawn_inventory = 1;

                        break;
                    case 'r':
                    case 'R':
                        ud.m_recstat = 1;
                        buildprintf("Demo record mode on.\n");
                        break;
                    case 't':
                    case 'T':
                        c++;
                        if(*c == '1') ud.m_respawn_monsters = 1;
                        else if(*c == '2') ud.m_respawn_items = 1;
                        else if(*c == '3') ud.m_respawn_inventory = 1;
                        else
                        {
                            ud.m_respawn_monsters = 1;
                            ud.m_respawn_items = 1;
                            ud.m_respawn_inventory = 1;
                        }
                        buildprintf("Respawn on.\n");
                        break;
                    case 'w':
                    case 'W':
                        ud.coords = 1;
                        break;

                    case 's':
                    case 'S':
                        c++;
                        ud.m_player_skill = ud.player_skill = (atol(c)%5);
                        if(ud.m_player_skill == 4)
                            ud.m_respawn_monsters = ud.respawn_monsters = 1;
                        break;
                    case 'u':
                    case 'U':
                        CommandWeaponChoice = 1;
                        c++;
                        j = 0;
                        if(*c)
                        {
                            buildprintf("Using favorite weapon order(s).\n");
                            while(*c)
                            {
                                ud.wchoice[0][j] = *c-'0';
                                c++;
                                j++;
                            }
                            while(j < 10)
                            {
                                if(j == 9)
                                    ud.wchoice[0][9] = 1;
                                else
                                    ud.wchoice[0][j] = 2;

                                j++;
                            }
                        }
                        else
                        {
                            buildprintf("Using default weapon orders.\n");
                            ud.wchoice[0][0] = 3;
                            ud.wchoice[0][1] = 4;
                            ud.wchoice[0][2] = 5;
                            ud.wchoice[0][3] = 7;
                            ud.wchoice[0][4] = 8;
                            ud.wchoice[0][5] = 6;
                            ud.wchoice[0][6] = 0;
                            ud.wchoice[0][7] = 2;
                            ud.wchoice[0][8] = 9;
                            ud.wchoice[0][9] = 1;
                        }

                        break;
                    case 'v':
                    case 'V':
                        c++;
                        ud.warp_on = 1;
                        ud.m_volume_number = ud.volume_number = atoi(c)-1;
                        break;
                    case 'x':
                    case 'X':
                        c++;
                        if(*c)
                        {
                            confilename = c;
                            buildprintf("Using con file: '%s'\n",confilename);
                        }
                        break;
                    case '0':
                    case '1':
                    case '2':
                    case '3':
                    case '4':
                    case '5':
                    case '6':
                    case '7':
                    case '8':
                    case '9':
                        ud.warp_on = 2 + (*c) - '0';
                        break;
                    default: break;
                }
            }
            i++;
        }
    }
}


/*
void cacheicon(void)
{
    if(cachecount > 0)
    {
        if( (ps[myconnectindex].gm&MODE_MENU) == 0 )
            rotatesprite((320-7)<<16,(200-23)<<16,32768L,0,SPINNINGNUKEICON,0,0,2,windowx1,windowy1,windowx2,windowy2);
        cachecount = 0;
    }
}
       */

extern int duke16live;

void Logo(void)
{
    /* showdrealms removed with the 3D Realms screen (section 68) */
    UserInput uinfo;
    /*
     * How the title screen ended, and with it what happens next (owner,
     * 2026-08-28): a key press asks for the menu, letting the thirty seconds
     * run out hands over to the attract demo. Defaults to the menu so every
     * path that never reaches intro_title_run() -- no intro art, multiplayer
     * -- behaves as it always did.
     */
    int titlekeyed = 1;


    ready2send = 0;

    KB_FlushKeyboardQueue();
    KB_ClearKeysDown(); // JBF

    setview(0,0,xdim-1,ydim-1);
    clearallviews(0L);
    if (!duke16live) IFISSOFTMODE palto(0,0,0,63);

    flushperms();
    nextpage();

    stopmusic();
    FX_StopAllSounds(); // JBF 20031228
    clearsoundlocks();  // JBF 20031228

    /*
     * Section 68. Both openers are GONE, not gated: logo.anm (the 3D
     * Realms animation, ~5 s) and the 3D Realms still screen with its
     * 7-second wait loop. The game goes straight to the title.
     */

    /*
     * The title sequence is src/introui.c's, not the stock one. Gone with it:
     * the fiery still, the spinning DUKENUKEM/THREEDEE, the ATOMIC fly-in and
     * the palette swap they needed -- all 320x200 art stretched to 640x360.
     *
     * Dropping titlepal is worth naming: a non-stock base palette makes every
     * Maggie sheet stale (mag16.c's curpalisdefault gate), so the old title
     * ran the whole screen on the CPU. Compositing in true colour needs no
     * palette swap at all.
     */
    playmusic(&env_music_fn[0][0]);
    intro_init();
    if (intro_ready())
        titlekeyed = intro_title_run();
    else {
        /* No legacy LOADSCREEN fallback: leave a neutral frame. */
        clearallviews(0L);
        nextpage();
    }
    totalclock = 0;
    uinfo.dir = dir_None;
    uinfo.button0 = uinfo.button1 = FALSE;
    CONTROL_ClearUserInput(&uinfo);
    CONTROL_ClearUserInput(&uinfo);
    KB_ClearKeysDown(); // JBF

    if(ud.multimode > 1)
    {
        rotatesprite(0,0,65536L,0,BETASCREEN,0,0,2+8+16+64,0,0,xdim-1,ydim-1);

        rotatesprite(160<<16,(104)<<16,60<<10,0,DUKENUKEM,0,0,2+8,0,0,xdim-1,ydim-1);
        rotatesprite(160<<16,(129)<<16,30<<11,0,THREEDEE,0,0,2+8,0,0,xdim-1,ydim-1);
        if (PLUTOPAK)   // JBF 20030804
            rotatesprite(160<<16,(151)<<16,30<<11,0,PLUTOPAKSPRITE+1,0,0,2+8,0,0,xdim-1,ydim-1);

        gametext(160,190,"WAITING FOR PLAYERS",14,2);
        nextpage();
    }

    waitforeverybody();

    flushperms();
    clearallviews(0L);

    //ps[myconnectindex].palette = palette;
    setgamepalette(&ps[myconnectindex], palette, 0);    // JBF 20040308
    sound(NITEVISION_ONOFF);

    //palto(0,0,0,0);
    clearallviews(0L);
    /*
     * The one-shot handoff to playback(). Set only when the title screen was
     * dismissed by hand; a timeout leaves it clear so playback() opens the
     * demo instead. playback() still forces the menu up when no demo will
     * open, so this cannot strand anyone on an install without demos.
     */
    intro_menu_pending = titlekeyed;
}

void loadtmb(void)
{
}

/*
===================
=
= ShutDown
=
===================
*/

void Shutdown( void )
{
    MusicShutdown();
    SoundShutdown();
    uninittimer();
    uninitengine();
    CONTROL_Shutdown();
    CONFIG_WriteSetup();
    KB_Shutdown();
}

/*
===================
=
= Startup
=
===================
*/

void compilecons(void)
{
    label = calloc(MAXLABELS, MAXLABELLEN);
    labelcode = calloc(MAXLABELS, sizeof(int));
    labeltype = calloc(MAXLABELS, sizeof(char));

    loadefs(confilename);
    if( loadfromgrouponly )
    {
        buildprintf("  * Using default CONs.\n");
        loadefs(confilename);
    }

    // Shrink the labels and their values to the minimum amount needed
    // for the number of labels used. Dispose of the labeltype values.
    label = realloc(label, labelcnt * MAXLABELLEN);
    labelcode = realloc(labelcode, labelcnt * sizeof(int));
    free(labeltype);
    labeltype = NULL;
}

void Startup(void)
{
    int i;
    unsigned int __t_entry, __t_initengine;

    __t_entry = getticks();

    if (initengine()) {
       wm_msgbox("Build Engine Initialisation Error",
               "There was a problem initialising the Build engine: %s", engineerrstr);
       exit(1);
    }
    __t_initengine = getticks();
    if (dukestats) buildprintf("TIMING: initengine() took %u ms\n", __t_initengine - __t_entry);

#ifdef AUSTRALIA
    ud.lockout = 1;
#endif

    if (CommandSoundToggleOff) SoundToggle = 0;
    if (CommandMusicToggleOff) MusicToggle = 0;
    if (CommandName) strcpy(myname,CommandName);
    if (CommandMap) {
       if (VOLUMEONE) {
           buildprintf("The -map option is available in the registered version only!\n");
           boardfilename[0] = 0;
       } else {
           char *dot, *slash;

           Bstrcpy(boardfilename, CommandMap);

           dot = Bstrrchr(boardfilename,'.');
           slash = Bstrrchr(boardfilename,'/');
           if (!slash) slash = Bstrrchr(boardfilename,'\\');

           if ((!slash && !dot) || (slash && dot < slash))
               Bstrcat(boardfilename,".map");

           buildprintf("Using level: '%s'.\n",boardfilename);
       }
    }

    if (VOLUMEONE) {
       buildprintf("*** You have run Duke Nukem 3D %d times. ***\n\n",ud.executions);
       if(ud.executions >= 50) buildprintf("IT IS NOW TIME TO UPGRADE TO THE COMPLETE VERSION!!!\n");
    }

    if (CONTROL_Startup( 1, &GetTime, TICRATE )) {
        uninitengine();
        exit(1);
    }
    SetupGameButtons();
    CONFIG_SetupMouse();
    CONFIG_SetupJoystick();

    CONTROL_JoystickEnabled = (UseJoystick && CONTROL_JoyPresent);
    CONTROL_MouseEnabled = (UseMouse && CONTROL_MousePresent);

    inittimer(TICRATE, NULL);

    //buildprintf("* Hold Esc to Abort. *\n");
    buildprintf("Loading art header.\n");
    if (loadpics("tiles000.art",MAXCACHE1DSIZE) < 0)
        gameexit("Failed loading art.");
    if (dukestats) buildprintf("TIMING: loadpics() took %u ms\n", getticks() - __t_initengine);
#ifdef __AMIGA__
    /*
     * MSC2 D3 fix (Opus review round 1, P1): snapshot tilesizx[]/
     * tilesizy[]/picanm[]/palette[] for mag16's artcrc content-ID check
     * HERE -- right after loadpics() succeeds, before any of this
     * function's own later mutations (tilesizx[MIRROR]=... a few lines
     * below) or any other game code gets a chance to touch them.
     * Declared locally: mag16.h lives in the engine's private source
     * directory and is not on this file's include path (same reason
     * src/premap.c:741 re-declares mag16 prototypes locally).
     */
    {
        extern void mag16_snapshot_art(void);
        mag16_snapshot_art();
    }
#endif

    buildprintf("Loading palette/lookups.\n");
    genspriteremaps();

    readsavenames();

    tilesizx[MIRROR] = tilesizy[MIRROR] = 0;

    for(i=0;i<MAXPLAYERS;i++) playerreadyflag[i] = 0;

    if (netsuccess) {
        buildprintf("Waiting for players...\n");
        while (initmultiplayerscycle()) {
            handleevents();
            if (quitevent) {
                Shutdown();
                return;
            }
        }
    } else {
        initsingleplayers();
    }

    screenpeek = myconnectindex;
    ps[myconnectindex].palette = &palette[0];

    getnames();

    /*
     * Get a picture on screen before the one genuinely slow step left in
     * Startup() -- compilecons() alone measured 4212 ms with no screen open
     * at all (TIMING instrumentation, 2026-08-22), the dominant share of the
     * blank-grey-screen wait users saw at launch. Opening the game's own
     * screen here also hides the mouse pointer immediately (amilayer.c's
     * OpenWindowTags path parks a blank sprite the moment the window opens)
     * mirroring the "loading screen up before the expensive work" fix
     * already applied to the later sheet-cache preload in app_main.
     * setgamemode() is idempotent (engine.c:9626 returns 0 immediately if
     * already in this exact mode), so app_main's own later call is a cheap
     * no-op, not a second screen open.
     */
    if (setgamemode(ScreenMode,ScreenWidth,ScreenHeight,ScreenBPP) >= 0) {
        clearallviews(0L);
        setgamepalette(&ps[myconnectindex], palette, 0);
#ifdef __AMIGA__
        /*
         * WHY THE SCREEN STAYED GREY FOR THE WHOLE LOAD.
         *
         * This is the first thing drawn, and it went through the 2D span-IR
         * path -- opaque overlays reach it since the RS_OVL routing (commit
         * 05175b7) -- which asks mag16 for the tile's sheet, which triggers
         * the deferred sheet-cache load: 182 MB of msc arena plus 68 MB of
         * hdt, INSIDE the rotatesprite call, i.e. before this frame is ever
         * presented. The artwork therefore appeared only after the entire
         * wait it exists to cover, and the screen sat grey for it.
         *
         * So the first frame is drawn on the CPU instead, with the 2D IR
         * bypassed for exactly this one draw: one opaque 320x200 overlay
         * costs a few ms there, and it reaches the display BEFORE the load
         * rather than after it.
         */
        {
            extern int mag16_ir_2d_on, mag16_nolazy;
            extern void (*mag16_chunk_hook)(void);
            extern void mag16_load_cache(void);
            int save2d = mag16_ir_2d_on;
            unsigned int t0;
            int anim;

            /*
             * Both gates, because there are two ways to reach the sheet
             * layer from a draw: the 2D span-IR arm, and mag16_sheet()'s own
             * lazy-load safety net, which ANY 16-bit kernel can trip. Held
             * for the whole load, since every frame drawn during it is drawn
             * before a single sheet exists.
             */
            mag16_ir_2d_on = 0;
            mag16_nolazy = 1;

            /*
             * The composited loading screen (src/introui.c) rather than the
             * legacy ANM/still: it is drawn straight into the RGB565 frame, so it gets
             * true-colour gradients and anti-aliased type instead of a
             * 320x200 image stretched to 640x360. If composition is unavailable,
             * present a neutral frame rather than bringing the old nuclear
             * loading art back.
             */
            intro_init();
            anim = intro_ready();
            if (anim) {
                mag16_chunk_hook = intro_loading_step;
                intro_loading_step();		/* first frame up immediately */
            } else {
                clearallviews(0L);
                nextpage();
            }

            t0 = getticks();
            mag16_load_cache();
            mag16_chunk_hook = NULL;
            buildprintf("Loading game data: %u ms%s\n", getticks() - t0,
                anim ? " (behind the loading screen)" : "");
            mag16_nolazy = 0;
            mag16_ir_2d_on = save2d;
        }
#else
        rotatesprite(320<<15,200<<15,65536L,0,LOADSCREEN,0,0,2+8+64,0,0,xdim-1,ydim-1);
        nextpage();
#endif
    }

    compilecons();
}


void sendscore(char *s)
{
    if(numplayers > 1)
      genericmultifunction(-1,(unsigned char *)s,(int)strlen(s)+1,5);
}


void getnames(void)
{
     int i,l;

     for(i=0;myname[i] && i < (int)sizeof(ud.user_name[0])-1;i++)
          ud.user_name[myconnectindex][i] = Btoupper(myname[i]);
     ud.user_name[myconnectindex][i] = 0;

     if(numplayers > 1)
     {
          tempbuf[0] = 6;
          tempbuf[1] = myconnectindex;
          tempbuf[2] = BYTEVERSION;
          l = 3;

              //null terminated player name to send
          for(i=0;ud.user_name[myconnectindex][i];i++)
               tempbuf[l++] = ud.user_name[myconnectindex][i];
          tempbuf[l++] = 0;

          for(i=0;i<10;i++)
          {
                ud.wchoice[myconnectindex][i] = ud.wchoice[0][i];
                tempbuf[l++] = (char)ud.wchoice[0][i];
          }

          tempbuf[l++] = ps[myconnectindex].aim_mode = ud.mouseaiming;
          tempbuf[l++] = ps[myconnectindex].auto_aim = AutoAim;
          tempbuf[l++] = ps[myconnectindex].weaponswitch = ud.weaponswitch;

          for(i=connecthead;i>=0;i=connectpoint2[i])
          {
                if (i != myconnectindex) sendpacket(i,&tempbuf[0],l);
                if ((!networkmode) && (myconnectindex != connecthead)) break; //slaves in M/S mode only send to master
          }

        getpackets();

        waitforeverybody();
    }
}

void writestring(int a1,int a2,int a3,short a4,int vx,int vy,int vz)
{

    FILE *fp;

    fp = (FILE *)fopen("debug.txt","rt+");

    fprintf(fp,"%d %d %d %d %d %d %d\n",a1,a2,a3,a4,vx,vy,vz);

    fclose(fp);

}


void backtomenu(void)
{
    boardfilename[0] = 0;
    if (ud.recstat == 1) closedemowrite();
    ud.warp_on = 0;
    ps[myconnectindex].gm = MODE_MENU;
    cmenu(0);
    KB_FlushKeyboardQueue();
}

#include "osdfuncs.h"
#include "osdcmds.h"
#include "grpscan.h"

int gametype = GAMEGRP_GAME_DUKE;
const char *gameeditionname = "Unknown edition";

#ifdef __AMIGA__
#include <signal.h>
void app_crashhandler(int signum)
{
    Shutdown();
    uninitgroupfile();
    exit(0);
}
#endif

int app_main(int argc, char const * const argv[])
{
    int i, j;
    int configloaded;
    struct grpfile const *gamegrp = NULL;

    (void)configloaded;

    checkcommandline(argc,argv);

    {
        struct strllist *s;
        while (CommandPaths) {
            s = CommandPaths->next;
            addsearchpath(CommandPaths->str);

            free(CommandPaths->str);
            free(CommandPaths);
            CommandPaths = s;
        }
    }

    buildsetlogfile("duke3d.log");

    wm_setapptitle("Duke3D Vamped");
    /*
     * ONE banner, ONE version line, no leading blank line, and nobody named
     * twice: the engine's own banner (engine.c) used to repeat Jonathon
     * Fowler and the version right after this one. Attribution kept whole --
     * Silverman's BUILD, Fowler's JFDuke3D, 3D Realms' game -- and both
     * licence files named, which is what BUILDLIC.TXT and LICENSE ask for.
     */
    buildprintf("Duke3D Vamped\n\n"
        "Amiga 68080 improvements by Reine Delwall.\n"
        "Based on JFDuke3D by Jonathon Fowler and Duke Nukem 3D by 3D Realms.\n"
        "BUILD engine by Ken Silverman. See LICENSE and BUILDLIC.TXT.\n\n"
        "Version %s, built %s %s.\n", game_version, game_date, game_time);

    if (preinitengine()) {
       wm_msgbox("Build Engine Initialisation Error",
               "There was a problem initialising the Build engine: %s", engineerrstr);
       exit(1);
    }

#ifdef __AMIGA__
    signal(SIGABRT, (void (*)(int))app_crashhandler);
    signal(SIGINT, (void (*)(int))app_crashhandler);
#endif

    if (dukestats) buildprintf("TIMING: before CONFIG_ReadSetup(), tick %u\n", getticks());
    configloaded = CONFIG_ReadSetup();
    if (dukestats) buildprintf("TIMING: after CONFIG_ReadSetup(), tick %u\n", getticks());
    if (getenv("DUKE3DGRP")) {
        strncpy(duke3dgrp, getenv("DUKE3DGRP"), BMAX_PATH);
    }

    ScanGroups();
    gamegrp = IdentifyGroup(duke3dgrp);

    if (netparam) { // -net parameter on command line.
        netsuccess = initmultiplayersparms(endnetparam - netparam, &argv[netparam]);
    }

    if (gamegrp) {
        Bstrcpy(duke3dgrp, gamegrp->name);
        gametype = gamegrp->game;
        gameeditionname = gamegrp->ref->name;  // Points to static data, so won't be lost in FreeGroups().
    }
    if (gametype == GAMEGRP_GAME_NAM) {
        strcpy(defaultconfilename, "nam.con");
    }

    FreeGroups();

    buildprintf("GRP file: %s\n", duke3dgrp);
    initgroupfile(duke3dgrp);

    if (!gamegrp) {
        // Couldn't identify the game by checksum of known released
        // content, so guess at registered/shareware state by probing
        // for DOS end screens.
    i = kopen4load("DUKESW.BIN",1);
        if (i >= 0) {
            gametype = GAMEGRP_GAME_DUKESW;
        kclose(i);
    }
    }

    {
        struct strllist *s;
        while (CommandGrps) {
            s = CommandGrps->next;
            j = initgroupfile(CommandGrps->str);
            if( j == -1 ) buildprintf("Warning: could not find group file %s.\n",CommandGrps->str);
            else {
                groupfile = j;
                buildprintf("Using group file %s.\n",CommandGrps->str);
            }

            free(CommandGrps->str);
            free(CommandGrps);
            CommandGrps = s;
        }
    }

    RegisterShutdownFunction( Shutdown );

    OSD_SetFunctions(
        NULL, NULL, NULL, NULL, NULL,
        osdfunc_clearbackground, NULL, osdfunc_onshowosd
    );
    registerosdcommands();

    if (dukestats) buildprintf("TIMING: before Startup(), tick %u\n", getticks());
    Startup();
    if (quitevent) return 0;
    if (dukestats) buildprintf("TIMING: after Startup(), tick %u\n", getticks());

    buildputs("\n");
    if (NAM) {
        buildputs("NAM\n");
        buildputs("Copyright (c) 1998 GT Interactive. (c) 1996 3D Realms Entertainment\n");
        buildputs("NAM modifications by Matt Saettler\n");
    } else {
        if (VOLUMEALL && PLUTOPAK) {
            buildputs("Duke Nukem 3D (Atomic Edition)\n");
        } else if (VOLUMEALL) {
            buildputs("Duke Nukem 3D (Full Version)\n");
        } else if (VOLUMEONE) {
            buildputs("Duke Nukem 3D (Unregistered Shareware)\n");
        } else {
            buildputs("Duke Nukem 3D\n");
        }
        buildputs("Copyright (c) 1996 3D Realms Entertainment\n");
    }
    if (VOLUMEONE) {
        buildputs("\nDistribution of shareware Duke Nukem 3D is restricted in certain ways.\n");
        buildputs("Please read LICENSE.DOC for more details.\n");
    }
    buildputs("\n");

    ud.multimode = numplayers;
    if (!netsuccess && numplayers == 1 && CommandFakeMulti) {
        ud.multimode = CommandFakeMulti;
    }
    else if(numplayers >= 2)
    {
        sendlogon();
    }
    else if(boardfilename[0] != 0)
    {
        ud.m_level_number = 7;
        ud.m_volume_number = 0;
        ud.warp_on = 1;
    }

    if(ud.multimode > 1)
    {
        playerswhenstarted = ud.multimode;

        if(ud.warp_on == 0)
        {
            ud.m_monsters_off = 1;
            ud.m_player_skill = 0;
        }
    }

    ud.last_level = -1;

   RTS_Init(ud.rtsname);
   if(numlumps) buildprintf("Using .RTS file:%s\n",ud.rtsname);

    if (dukestats) buildprintf("TIMING: before setgamemode(), tick %u\n", getticks());
    if( setgamemode(ScreenMode,ScreenWidth,ScreenHeight,ScreenBPP) < 0 )
    {
        buildprintf("Failure setting video mode %dx%dx%d %s! Attempting safer mode...\n",
                ScreenWidth,ScreenHeight,ScreenBPP,ScreenMode?"fullscreen":"windowed");
#ifdef __AMIGA__
        ScreenMode = 1;
        ScreenWidth = 320;
        ScreenHeight = 200;
#else
        ScreenMode = 0;
        ScreenWidth = 640;
        ScreenHeight = 480;
#endif
        ScreenBPP = 8;
        setgamemode(ScreenMode,ScreenWidth,ScreenHeight,ScreenBPP);
    }

    /*
     * There is no renderer to switch to. setgamemode() leaves rendmode at 0
     * (classic per-column spans) for an 8-bpp mode, and the DUKEREND variable
     * that could move it to Polymost-in-software is deleted (2026-08-26) with
     * the display routes: a renderer nobody chooses on purpose is one that
     * gets chosen by accident, and this port has exactly one.
     */


    /*
     * Startup() already presented the modern loading plate and performed
     * this load. Keep the idempotent call as a safety net, but do not replace
     * that plate with the old LOADSCREEN for the normally zero-ms second call.
     */
    {
        extern void mag16_load_cache(void);
        unsigned int t0, t1;

        t0 = getticks();
        mag16_load_cache();
        t1 = getticks();
        buildprintf("startup: sheet cache load %u ms (behind the loading screen)\n",
            t1 - t0);
    }

    {
        // Send audiolib output into the BUILD console.
        extern void (*ASS_MessageOutputString)(const char *);
        ASS_MessageOutputString = buildputs;

        buildprintf("Checking sound inits.\n");
        SoundStartup();
        buildprintf("Checking music inits.\n");
        MusicStartup();
        loadtmb();
    }

if (VOLUMEONE) {
        if(numplayers > 4 || ud.multimode > 4)
            gameexit(" The full version of Duke Nukem 3D supports 5 or more players.");
}

    setbrightness(ud.brightness>>2,&ps[myconnectindex].palette[0],0);

    //ESCESCAPE;

    FX_StopAllSounds();
    clearsoundlocks();

    if(ud.warp_on > 1 && ud.multimode < 2)
    {
        intro_init();
        if (intro_ready())
            intro_level(NULL, "LOADING SAVED GAME");
        else {
            clearallviews(0L);
            setgamepalette(&ps[myconnectindex], palette, 0);
            menutext(160,105,0,0,"LOADING SAVED GAME...");
            nextpage();
        }

        j = loadplayer(ud.warp_on-2);
        if(j)
            ud.warp_on = 0;
    }

//    getpackets();

    MAIN_LOOP_RESTART:

    wm_setwindowtitle(gameeditionname);

    if(ud.warp_on == 0)
        Logo();
    else if(ud.warp_on == 1)
    {
        newgame(ud.m_volume_number,ud.m_level_number,ud.m_player_skill);
        if (enterlevel(MODE_GAME)) backtomenu();
    }
    else vscrn();

    if( ud.warp_on == 0 && playback() )
    {
        FX_StopAllSounds();
        clearsoundlocks();
        nomorelogohack = 1;
        goto MAIN_LOOP_RESTART;
    }

    ud.auto_run = RunMode;
    ud.showweapons = ShowOpponentWeapons;
    ps[myconnectindex].aim_mode = ud.mouseaiming;
    ps[myconnectindex].auto_aim = AutoAim;
    ps[myconnectindex].weaponswitch = ud.weaponswitch;

    ud.warp_on = 0;
    KB_KeyDown[sc_Pause] = 0;   // JBF: I hate the pause key

    while ( !(ps[myconnectindex].gm&MODE_END) ) //The whole loop!!!!!!!!!!!!!!!!!!
    {
        if (handleevents()) {   // JBF
            if (quitevent) {
                KB_KeyDown[sc_Escape] = 1;
                quitevent = 0;
            }
        }

        OSD_DispatchQueued();

        if( ud.recstat == 2 || ud.multimode > 1 || ( ud.show_help == 0 && (ps[myconnectindex].gm&MODE_MENU) != MODE_MENU ) )
            if( ps[myconnectindex].gm&MODE_GAME )
                if( moveloop() ) continue;

        if( ps[myconnectindex].gm&MODE_EOL || ps[myconnectindex].gm&MODE_RESTART )
        {
            if( ps[myconnectindex].gm&MODE_EOL )
            {
                closedemowrite();

                ready2send = 0;

                i = ud.screen_size;
                ud.screen_size = 0;
                vscrn();
                ud.screen_size = i;
                dobonus(0);

                if(ud.eog)
                {
                    ud.eog = 0;
                    if(ud.multimode < 2)
                    {
if (!VOLUMEALL) {
                        doorders();
}
                        ps[myconnectindex].gm = MODE_MENU;
                        cmenu(0);
                        probey = 0;
                        goto MAIN_LOOP_RESTART;
                    }
                    else
                    {
                        ud.m_level_number = 0;
                        ud.level_number = 0;
                    }
                }
            }

            ready2send = 0;
            if(numplayers > 1) ps[myconnectindex].gm = MODE_GAME;
            if (enterlevel(ps[myconnectindex].gm)) {
                backtomenu();
                goto MAIN_LOOP_RESTART;
            }
            continue;
        }

        cheats();
        nonsharedkeys();

        if( (ud.show_help == 0 && ud.multimode < 2 && !(ps[myconnectindex].gm&MODE_MENU) ) || ud.multimode > 1 || ud.recstat == 2)
            i = min(max((totalclock-ototalclock)*(65536L/TICSPERFRAME),0),65536);
        else
            i = 65536;

        /* See menu_staticbg's declaration: a front-end menu is drawn over
           the tiled wall, not over a demo nobody is watching. */
        {
            /* fps is a measure of the renderer, not of time spent in menus */
            extern int duke_fps_hold;
            duke_fps_hold = (ps[myconnectindex].gm & MODE_MENU) ? 1 : 0;
        }
        menu_staticbg = ((ps[myconnectindex].gm & MODE_MENU) && ud.recstat == 2);
        if (menu_staticbg) {
            /* the intro's steel plate rather than the tiled brick, so the
               front end looks like one designed thing */
            if (intro_ready()) mnu_ground();
            else drawmenubackground();
        }
        else {
            /*
             * An IN-GAME menu holds the game still, so the scene behind it
             * cannot change -- rendering it again every frame buys nothing.
             * Snapshot it on the frame the menu opens and blit the snapshot
             * after that: the player keeps their own room behind the menu,
             * at the price of a memory copy instead of a world render.
             */
            if (ps[myconnectindex].gm & MODE_MENU) {
                if (!menufreeze_blit()) {
                    displayrooms(screenpeek,i);
                    menufreeze_capture();
                }
            } else {
                menufreeze_drop();
                displayrooms(screenpeek,i);
            }
        }
        displayrest(i);

//        if( KB_KeyPressed(sc_F) )
//        {
//            KB_ClearKeyDown(sc_F);
//            addplayer();
//        }

        if(ps[myconnectindex].gm&MODE_DEMO)
            goto MAIN_LOOP_RESTART;

        if(debug_on) caches();

        checksync();

if (VOLUMEONE) {
        if(ud.show_help == 0 && show_shareware > 0 && (ps[myconnectindex].gm&MODE_MENU) == 0 )
            rotatesprite((320-50)<<16,9<<16,65536L,0,BETAVERSION,0,0,2+8+16+128,0,0,xdim-1,ydim-1);
}

        nextpage();

    while (!(ps[myconnectindex].gm&MODE_MENU) && ready2send && totalclock >= ototalclock+TICSPERFRAME)
        faketimerhandler();
    }

    gameexit(" ");

    return 0;
}

char opendemoread(char which_demo) // 0 = mine
{
    char d[13];
    unsigned char ver;
    short i;

    strcpy(d, "demo_.dmo");

    if(which_demo == 10)
        d[4] = 'x';
    else
        d[4] = '0' + which_demo;

    ud.reccnt = 0;

     if(which_demo == 1 && firstdemofile[0] != 0)
     {
       if ((recfilep = kopen4load(firstdemofile,loadfromgrouponly)) == -1) return(0);
     }
     else
       if ((recfilep = kopen4load(d,loadfromgrouponly)) == -1) return(0);

     if (kread(recfilep,&ud.reccnt,sizeof(int)) != sizeof(int)) goto corrupt;
     if (kread(recfilep,&ver,sizeof(char)) != sizeof(char)) goto corrupt;
     if( (ver != BYTEVERSION) ) // || (ud.reccnt < 512) )
     {
        // A mismatched demo is only worth a complaint if the user actually
        // put it there. The stock DUKE3D.GRP carries the original 1996-format
        // demos, which this engine can never play; kopen4load finds those
        // inside the archive even though no such file exists on disk, and
        // warning about them is pure noise. So: silent skip for archive
        // demos, one warning ever for a real on-disk file.
        static unsigned short versionwhined = 0;
        FILE *ondisk = Bfopen(d, "rb");
        if (ondisk)
        {
            Bfclose(ondisk);
            if (which_demo <= 10 && !(versionwhined & (1u << which_demo)))
            {
                versionwhined |= (unsigned short)(1u << which_demo);
                if      (ver == BYTEVERSION_JF)   buildprintf("Demo %s is for Regular edition, skipping it.\n", d);
                else if (ver == BYTEVERSION_JF+1) buildprintf("Demo %s is for Atomic edition, skipping it.\n", d);
                else if (ver == BYTEVERSION_JF+2) buildprintf("Demo %s is for Shareware version, skipping it.\n", d);
                else buildprintf("Demo %s is of an incompatible version (%d), skipping it.\n", d, ver);
            }
        }
        kclose(recfilep);
        ud.reccnt = 0;
        return 0;
     }

         if (kread(recfilep,(char *)&ud.volume_number,sizeof(char)) != sizeof(char)) goto corrupt;
         if (kread(recfilep,(char *)&ud.level_number,sizeof(char)) != sizeof(char)) goto corrupt;
         if (kread(recfilep,(char *)&ud.player_skill,sizeof(char)) != sizeof(char)) goto corrupt;
     if (kread(recfilep,(char *)&ud.m_coop,sizeof(char)) != sizeof(char)) goto corrupt;
     if (kread(recfilep,(char *)&ud.m_ffire,sizeof(char)) != sizeof(char)) goto corrupt;
     if (kread(recfilep,(short *)&ud.multimode,sizeof(short)) != sizeof(short)) goto corrupt;
     if (kread(recfilep,(short *)&ud.m_monsters_off,sizeof(short)) != sizeof(short)) goto corrupt;
     if (kread(recfilep,(int32 *)&ud.m_respawn_monsters,sizeof(int32)) != sizeof(int32)) goto corrupt;
     if (kread(recfilep,(int32 *)&ud.m_respawn_items,sizeof(int32)) != sizeof(int32)) goto corrupt;
     if (kread(recfilep,(int32 *)&ud.m_respawn_inventory,sizeof(int32)) != sizeof(int32)) goto corrupt;
     if (kread(recfilep,(int32 *)&ud.playerai,sizeof(int32)) != sizeof(int32)) goto corrupt;
     if (kread(recfilep,(char *)&ud.user_name[0][0],sizeof(ud.user_name)) != sizeof(ud.user_name)) goto corrupt;
     if (kread(recfilep,(int32 *)&ud.auto_run,sizeof(int32)) != sizeof(int32)) goto corrupt;
     if (kread(recfilep,(char *)boardfilename,sizeof(boardfilename)) != sizeof(boardfilename)) goto corrupt;
     if( boardfilename[0] != 0 )
     {
        ud.m_level_number = 7;
        ud.m_volume_number = 0;
     }

    for(i=0;i<ud.multimode;i++) {
       if (kread(recfilep,(int32 *)&ps[i].aim_mode,sizeof(int32)) != sizeof(int32)) goto corrupt;
       if (kread(recfilep,(int32 *)&ps[i].auto_aim,sizeof(int32)) != sizeof(int32)) goto corrupt;   // JBF 20031126
       if (kread(recfilep,(int32 *)&ps[i].weaponswitch,sizeof(int32)) != sizeof(int32)) goto corrupt;
    }

     ud.god = ud.cashman = ud.eog = ud.showallmap = 0;
     ud.clipping = ud.scrollmode = ud.overhead_on = 0;
     ud.showweapons =  ud.pause_on = ud.auto_run = 0;

         newgame(ud.volume_number,ud.level_number,ud.player_skill);
         return(1);
corrupt:
     buildprintf("Demo file %d is corrupt.\n",which_demo);
     ud.reccnt = 0;
     kclose(recfilep);
     return 0;
}


void opendemowrite(void)
{
    char *d = "demo1.dmo";
    int dummylong = 0;
    char ver;
    short i;

    if(ud.recstat == 2) kclose(recfilep);

    ver = BYTEVERSION;

    if ((frecfilep = fopen(d,"wb")) == NULL) return;
    fwrite(&dummylong,4,1,frecfilep);
    fwrite(&ver,sizeof(char),1,frecfilep);
    fwrite((char *)&ud.volume_number,sizeof(char),1,frecfilep);
    fwrite((char *)&ud.level_number,sizeof(char),1,frecfilep);
    fwrite((char *)&ud.player_skill,sizeof(char),1,frecfilep);
    fwrite((char *)&ud.m_coop,sizeof(char),1,frecfilep);
    fwrite((char *)&ud.m_ffire,sizeof(char),1,frecfilep);
    fwrite((short *)&ud.multimode,sizeof(short),1,frecfilep);
    fwrite((short *)&ud.m_monsters_off,sizeof(short),1,frecfilep);
    fwrite((int32 *)&ud.m_respawn_monsters,sizeof(int32),1,frecfilep);
    fwrite((int32 *)&ud.m_respawn_items,sizeof(int32),1,frecfilep);
    fwrite((int32 *)&ud.m_respawn_inventory,sizeof(int32),1,frecfilep);
    fwrite((int32 *)&ud.playerai,sizeof(int32),1,frecfilep);
    fwrite((char *)&ud.user_name[0][0],sizeof(ud.user_name),1,frecfilep);
    fwrite((int32 *)&ud.auto_run,sizeof(int32),1,frecfilep);
    fwrite((char *)boardfilename,sizeof(boardfilename),1,frecfilep);

    for(i=0;i<ud.multimode;i++) {
        fwrite((int32 *)&ps[i].aim_mode,sizeof(int32),1,frecfilep);
        fwrite((int32 *)&ps[i].auto_aim,sizeof(int32),1,frecfilep);     // JBF 20031126
        fwrite(&ps[i].weaponswitch,sizeof(int32),1,frecfilep);
    }

    totalreccnt = 0;
    ud.reccnt = 0;
}

void record(void)
{
    short i;

    for(i=connecthead;i>=0;i=connectpoint2[i])
         {
         copybufbyte(&sync[i],&recsync[ud.reccnt],sizeof(input));
                 ud.reccnt++;
                 totalreccnt++;
                 if (ud.reccnt >= RECSYNCBUFSIZ)
                 {
              dfwrite(recsync,sizeof(input)*ud.multimode,ud.reccnt/ud.multimode,frecfilep);
                          ud.reccnt = 0;
                 }
         }
}

void closedemowrite(void)
{
    if (ud.recstat == 1)
    {
        if (ud.reccnt > 0)
        {
            dfwrite(recsync,sizeof(input)*ud.multimode,ud.reccnt/ud.multimode,frecfilep);

            fseek(frecfilep,SEEK_SET,0L);
            fwrite(&totalreccnt,sizeof(int),1,frecfilep);
            ud.recstat = ud.m_recstat = 0;
        }
        fclose(frecfilep);
    }
}

char which_demo = 1;
char in_menu = 0;

// extern int syncs[];
//
// Average frame rate across one demo playback, written to the log.
//
// The on-screen counter in tics() averages over AVERAGEFRAMES and rounds to a
// whole number, which is too coarse to compare builds - a real 12% gain can
// hide inside it. This measures the whole demo and reports two decimals.
//
// Wall clock (getticks(), milliseconds) on purpose, never totalclock:
// totalclock advances at whatever rate the timer actually ticks, which is not
// necessarily TICRATE, and using it would scale every result by that error.
//
// Phase timing uses getusecticks() - at 15 fps a phase is tens of milliseconds,
// but at 320x200 it drops to a few, and millisecond resolution would quantise
// that into noise. Both clocks advance the same underlying counter, so the
// phase sum stays consistent with the total.
//
// These three coarse phases are kept even though dukeprof now measures the
// same ground far more finely, because they are measured with a DIFFERENT
// clock. getusecticks() is timer.device; dukeprof is the CPU's own cycle
// counter. Two independent clocks that agree are evidence the instrument
// works; if they ever disagree the report says so, which is worth more than
// the few bytes the duplication costs.
//
// 64-bit accumulators: at ~15 ms a frame the world phase overflows an unsigned
// 32-bit microsecond total after about 80 hours, but `elapsed * 1000` below
// overflows after 71 minutes, which a long unattended demo loop can reach.
// Both are 64-bit now.
static unsigned int demobench_frames = 0;
static unsigned int demobench_start = 0;
static int demobench_num = 0;
static int demobench_active = 0;
static uint64_t demobench_world = 0;      // displayrooms(): the 3D view
static uint64_t demobench_hud = 0;        // displayrest(): status bar, menus, HUD
static uint64_t demobench_present = 0;    // nextpage(): frame buffer to screen
/*
 * PR 2 (resolve-169-cgx-conflict), D13: the front-end menu frame's own
 * cost, previously discarded outright (see the menu_staticbg gate below).
 * demobench_world/_hud above are gameplay-only by construction -- a menu
 * frame never calls displayrooms() -- so it needs its own pair rather than
 * sharing theirs. demobench_present is NOT duplicated: it already
 * accumulates unconditionally (nextpage() runs the same way for both), so
 * one accumulator already covers both regimes correctly as long as a lap
 * is not itself a mix of the two (the measurement protocol keeps it so).
 * demobench_menuwidgets is new: menus()+operatefta(), the actual button/
 * text/logo drawing, which runs OUTSIDE the world/hud window entirely (see
 * playback()) and was invisible to any wall-clock instrument before this.
 */
static uint64_t demobench_menu_world = 0;   // menu frame: mnu_ground()/drawmenubackground()
static uint64_t demobench_menu_hud = 0;     // menu frame: displayrest()
static uint64_t demobench_menuwidgets = 0;  // menus()+operatefta(): button/text/logo draw
/*
 * What the benchmark is allowed to measure (2026-08-26, owner's ask).
 *
 * It used to divide every frame the playback loop drew by the wall clock
 * between demobenchstart() and the lap's end. Two kinds of frame in there are
 * not the thing being measured:
 *
 *   - MENU frames. The front-end menu draws a static composited background at
 *     ~12.8 fps and the demo keeps running underneath it; with the title now
 *     handing over to the menu on its own, a lap could contain 6-14 s of them.
 *     That is what made the same renderer report 29.9 fps in one run and 32.5
 *     in another, and it cost this session an hour of chasing a regression
 *     that was not there -- both builds' p50 frame time was 31 ms all along.
 *   - the WARM-UP after a level starts, where mag16 is still building sheets
 *     on demand. Real cost, but not a steady-state frame rate, and it moves
 *     with how warm the disk cache happens to be. When it is over is decided
 *     by watching the frames settle, not by a fixed delay -- see
 *     duke_fps_warming in engine/src/amilayer.c.
 *
 * Both are EXCLUDED from the average and both are REPORTED, in frames and in
 * milliseconds, on the report line. An exclusion nobody can see is how a
 * benchmark starts lying; an exclusion printed next to the number it changed
 * is just a stated method.
 */
static unsigned int demobench_ms = 0;       // demo time only: menus/warm-up out
static unsigned int demobench_prevtick = 0;
static int demobench_haveprev = 0;
static unsigned int demobench_menuframes = 0, demobench_menums = 0;
static unsigned int demobench_warmframes = 0, demobench_warmms = 0;

// Frame-time percentile histogram (Fas C PR1, D1). Shared struct +
// reset/record/percentile/over33 functions, one instance (db_ftlap): the
// per-lap set, unchanged behaviour and report-line format -- populated
// once per rendered DEMO frame, reset every lap, see db_ftreset()/
// db_ftrecord() below. Fas C PR1b, D1b adds a SECOND instance of this same
// struct + these same functions, but it lives in engine/src/engine.c, not
// here -- nextpage() (the universal frame-present point every presented
// frame funnels through, gameplay/menus/cutscenes/demo playback alike) is
// engine-side, and engine.c cannot call back into game.c: libengine.a is
// linked into the map editor build too, which does not link game.o
// (engine.c:95-102 explains this for the DUKEPROF counters, which hit the
// identical constraint and are duplicated rather than headerized for the
// same reason; Makefile:167 `all: duke3d build` confirms the editor is
// part of a normal build). db_fthist_record()/_percentile()/_over33()
// below are therefore duplicated into engine.c for the session set
// rather than shared through an extern call across that boundary -- the
// SAME algorithm (semantically identical, golden-checked once and copied,
// not re-derived), NOT a byte-for-byte copy: engine.c uses this project's
// tab indentation, this file 4-space, and a couple of comments were
// reworded to fit each file's surrounding style. Tick-source resolution
// verified: getticks()
// (engine/src/amilayer.c:1158-1178) reads lowlevel.library's
// ElapsedTime() on real hardware (TIMERINT path), whose documented tick
// unit is 1/65536 s -- sub-millisecond -- and getticks() truncates that to
// whole ms, so a 1 ms bucket is genuine resolution, not an artifact of a
// coarser clock. Deltas above 255 ms overflow into `over` instead of a
// bucket; `min`/`max` are never clamped, so "max" is always the true
// worst frame even when it overflowed. D1 (db_ftlap) is unconditional and
// per-lap: reset wherever demobench_frames is reset (demobenchstart,
// demobenchcancel, end of demobenchreport), never only at shutdown.
struct db_fthist {
    // unsigned int, not unsigned short: db_ftlap resets every lap so a
    // 16-bit bucket could never realistically overflow, but engine.c's
    // eng_ftsess (D1b) is the SAME struct and is NEVER reset -- a 16-bit
    // bucket there would silently wrap after 65536 frames landing in one
    // 1 ms bucket (well within a long session at a steady frame rate) and
    // corrupt every percentile past that point with no diagnostic (Opus
    // round 1 finding). Widened here too so both copies of this struct
    // stay byte-identical, per the "same algorithm" duplication.
    unsigned int hist[256];
    unsigned long over;
    unsigned int min;
    unsigned int max;
    unsigned long count;      // frames with a recorded delta
    unsigned int prev;        // getticks() at the previous frame
    int haveprev;              // false until a first frame has passed
};

// Initialised the same way as engine.c's eng_ftsess twin (Opus round 2
// finding): db_lapreset() already resets this before every first
// db_ftrecord() today (demobenchstart() calls it before demobench_active
// goes true), so this is defense in depth rather than a live bug -- but
// with it, a future call path that ever recorded before a reset would
// still see the correct 0xFFFFFFFFu "no data" sentinel in `min` instead of
// silently sticking at 0, matching the twin's initialization safety.
static struct db_fthist db_ftlap = { {0}, 0, 0xFFFFFFFFu, 0, 0, 0, 0 };    // D1: per-lap, reset with demobench state
// PR 2, D13: the menu frame's OWN frametime distribution. db_ftlap skips
// menu frames outright (db_ftskip(), below) so a lap's gameplay p50/p95
// never includes them; this is the same histogram algorithm recording the
// menu frames db_ftlap discards, so "menu frame time before/after" (D14) has
// a percentile to read instead of only an average.
static struct db_fthist db_menulap = { {0}, 0, 0xFFFFFFFFu, 0, 0, 0, 0 };

static void db_fthist_reset(struct db_fthist *h)
{
    memset(h->hist, 0, sizeof(h->hist));
    h->over = 0;
    h->min = 0xFFFFFFFFu;
    h->max = 0;
    h->count = 0;
    h->haveprev = 0;
}

// Record one frame's delta into the given set. `now` is the caller's own
// getticks() reading, taken once and passed in so a caller that feeds more
// than one set (there is none today, but this keeps the option cheap)
// never reads the clock twice for one frame.
/*
 * Re-anchor a histogram to `now` without recording anything. The caller has
 * decided this frame is not part of what is being measured (a menu frame, a
 * warm-up frame); the NEXT measured frame must diff against this one, not
 * against whatever was current before the gap.
 */
static void db_fthist_skip(struct db_fthist *h, unsigned int now)
{
    h->haveprev = 1;
    h->prev = now;
}

static void db_fthist_record(struct db_fthist *h, unsigned int now)
{
    unsigned int delta;

    if (!h->haveprev) {
        h->haveprev = 1;
        h->prev = now;
        return;   // no prior frame in this set to diff against yet
    }

    delta = now - h->prev;
    h->prev = now;

    // Sanity guard against a FABRICATED delta, not a real one (Codex
    // round 2 finding): getticks() (engine/src/amilayer.c) accumulates
    // raw ticks into a SIGNED int before converting to ms; on the Amiga
    // TIMERINT path that accumulator overflows after ~9.1 hours of
    // uptime and getticks() jumps from ~32M ms to ~4.26 BILLION ms in
    // one call -- a pre-existing bug in getticks() itself, not
    // introduced by this instrument, but D1b's session set is the first
    // caller that can ever run long enough to reach it (D1's own per-lap
    // set resets every few minutes and never could). Fixing getticks()
    // is out of scope here -- every other consumer in the tree
    // (demobench, DUKEPROF) would be affected by that change, and this
    // PR touches D1b/D3b only. A real gap between two presented frames,
    // even a slow level load, is seconds; discard anything past 5
    // minutes as a clock artifact so one corrupted reading cannot
    // permanently poison min/max/percentile for the rest of a session
    // that is specifically never reset. `h->prev` was already
    // resynchronised to `now` above, so the NEXT delta is computed
    // correctly regardless.
    if (delta > 300000u) return;

    if (delta < h->min) h->min = delta;
    if (delta > h->max) h->max = delta;
    if (delta > 255)
        h->over++;
    else
        h->hist[delta]++;
    h->count++;
}

// Nearest-rank percentile from the histogram: the bucket containing the
// ceil(p/100 * N)-th frame in ascending order (N = h->count). If that
// ordinal falls past the last bucket -- i.e. into the >255 ms overflow --
// report the true max instead of a clamped 255, since `max` is never
// clamped.
static unsigned int db_fthist_percentile(const struct db_fthist *h, unsigned int p)
{
    uint64_t target;
    unsigned long cum = 0;
    int i;

    if (!h->count) return 0;

    target = ((uint64_t)p * h->count + 99) / 100;
    if (target < 1) target = 1;

    for (i = 0; i < 256; i++) {
        cum += h->hist[i];
        if (cum >= target) return (unsigned int)i;
    }
    return h->max;
}

// Frames with delta >= 34 ms -- the first 1 ms bucket strictly above the
// 33.33 ms/frame (30 fps) target, since buckets are whole milliseconds.
// Shared by both report lines' "over 33ms" field (parser contract: this
// definition is part of the report-line format, not just documentation).
static unsigned long db_fthist_over33(const struct db_fthist *h)
{
    unsigned long over33 = h->over;
    int ovi;
    for (ovi = 34; ovi <= 255; ovi++) over33 += h->hist[ovi];
    return over33;
}

static void db_ftreset(void)
{
    db_fthist_reset(&db_ftlap);
    db_fthist_reset(&db_menulap);
}

// Record one D1 (per-lap) frame delta. Called at the fixed per-frame point
// in playback() right after nextpage(), the same point dukeprof_endframe()
// uses -- once per actually rendered demo frame.
static void db_ftrecord(void)
{
    db_fthist_record(&db_ftlap, getticks());
}

/*
 * Move the histogram's reference point forward WITHOUT recording a delta.
 * Skipping db_ftrecord() outright for an unmeasured frame would leave `prev`
 * behind, and the next measured frame would then record a delta spanning the
 * whole menu -- one 14-second "frame" landing in max and dragging p95 with it.
 */
static void db_ftskip(void)
{
    db_fthist_skip(&db_ftlap, getticks());
}

static unsigned int db_ftpercentile(unsigned int p)
{
    return db_fthist_percentile(&db_ftlap, p);
}

#if DUKEPROF
// Totals across the demo. Folded from the 32-bit per-frame counters once a
// frame; see the header comment on dukeprof.
static uint64_t dukeprof_tcyc[PROF_N];
static uint64_t dukeprof_tins[PROF_N];
static uint64_t dukeprof_tcnt[PROF_N];
static uint64_t dukeprof_tpx[PROF_N];
static uint64_t dukeprof_tw4[PROF_N];
static uint64_t dukeprof_framecyc = 0;    // true frame period, CCC to CCC
static unsigned int dukeprof_prevframe = 0;
static int dukeprof_haveprev = 0;
static unsigned int dukeprof_bracket_x100 = 0;  // measured cost of one region
// Wall-clock bracketing the SAME interval dukeprof_framecyc covers, so the
// tick rate can be derived from the two without either being assumed.
static unsigned int dukeprof_firstms = 0, dukeprof_lastms = 0;

static const char * const dukeprof_names[PROF_N] = {
    "visibility",   // PROF_SCANSECT
    "bunch sort",   // PROF_BUNCHSORT
    "wall setup",   // PROF_WALLSETUP
    "wall spans",   // PROF_WALLSPAN
    "flat spans",   // PROF_FLATSPAN
    "slope spans",  // PROF_SLOPESPAN
    "sky spans",    // PROF_PARASPAN
    "mask spans",   // PROF_MASKSPAN
    "wall clip",    // PROF_DRAWALLS
    "rooms setup",  // PROF_DRAWROOMS
    "sprite draw",  // PROF_SPRITEDRAW
    "blit",         // PROF_BLIT
    "sprite prep",  // PROF_ANIMSPR
    "view setup",   // PROF_WORLD
    "hud",          // PROF_HUD
    "present",      // PROF_PRESENT
    "game logic",   // PROF_MOVE
    "demo read",    // PROF_DEMOREAD
    "events",       // PROF_EVENTS
    "menus",        // PROF_MENUS
    "calib",        // PROF_CALIB - never reported
    "span ir",      // PROF_SPANIR
};

// CCC ticks per second, derived at report time from the cycles and the
// milliseconds measured over exactly the same interval. Not assumed to be
// 101349491: the clock is what the machine says it is on the day, and a wrong
// constant here scales every millisecond figure in the report by the same
// wrong factor while leaving the percentages looking perfectly healthy.
static unsigned int dukeprof_cps = 0;

// Cycles -> hundredths of a millisecond per frame. One place, because this is
// the conversion every row depends on and four hand-rolled copies of it is
// how a report ends up internally inconsistent.
static unsigned int dukeprof_ms100(uint64_t cyc, unsigned int frames)
{
    if (!dukeprof_cps || !frames) return 0;
    return (unsigned int)((cyc * 100000ULL) / ((uint64_t)dukeprof_cps * frames));
}

// What one ENTER/LEAVE bracket costs, measured in situ rather than taken from
// the standalone probe, so the correction reflects this binary's code
// generation. Returns hundredths of a cycle.
static unsigned int dukeprof_measure_bracket(void)
{
    enum { N = 20000 };
    unsigned int i, t0, empty, full;
    unsigned int savec, savei;

    // The calibration must not land in the phase counters themselves.
    savec = dukeprof_childcyc; savei = dukeprof_childins;

    t0 = dukeprof_ccc();
    for (i = 0; i < N; i++) { __asm__ __volatile__("" ::: "memory"); }
    empty = dukeprof_ccc() - t0;

    t0 = dukeprof_ccc();
    for (i = 0; i < N; i++) {
        struct dukeprof_scope s;
        dukeprof_open(&s, PROF_CALIB);
        __asm__ __volatile__("" ::: "memory");
        dukeprof_close(&s);
    }
    full = dukeprof_ccc() - t0;

    // PROF_CALIB exists so this loop has somewhere to land that is not a real
    // phase; clear it anyway and restore the nesting state it disturbed.
    dukeprof_cyc[PROF_CALIB] = 0;
    dukeprof_ins[PROF_CALIB] = 0;
    dukeprof_cnt[PROF_CALIB] = 0;
    dukeprof_childcyc = savec; dukeprof_childins = savei;

    if (full <= empty) return 0;
    return (unsigned int)(((uint64_t)(full - empty) * 100) / N);
}

// Called once per rendered frame: fold the 32-bit per-frame counters into the
// 64-bit totals and zero them for the next frame.
static void dukeprof_endframe(void)
{
    unsigned int now = dukeprof_ccc();
    int k;

    for (k = 0; k < PROF_N; k++) {
        dukeprof_tcyc[k] += dukeprof_cyc[k];
        dukeprof_tins[k] += dukeprof_ins[k];
        dukeprof_tcnt[k] += dukeprof_cnt[k];
        dukeprof_tpx[k]  += dukeprof_px[k];
        dukeprof_tw4[k]  += dukeprof_w4[k];
        dukeprof_cyc[k] = dukeprof_ins[k] = dukeprof_cnt[k] = 0;
        dukeprof_px[k] = dukeprof_w4[k] = 0;
    }

    // The frame period, measured at one fixed point in the loop. Summed frame
    // by frame rather than taken as one long start-to-end delta because CCC is
    // 32-bit and wraps every 42 seconds - far shorter than a demo, but far
    // longer than a frame, so per-frame unsigned subtraction is exact.
    if (dukeprof_haveprev) {
        dukeprof_framecyc += (uint64_t)(now - dukeprof_prevframe);
        dukeprof_lastms = getticks();
    } else {
        dukeprof_firstms = getticks();
    }
    dukeprof_prevframe = now;
    dukeprof_haveprev = 1;

    // No region is open at this point, so the nesting accumulator should be
    // back at rest. Top-level regions have no parent to consume what they
    // hand back, so it otherwise grows all demo; zeroing here also stops an
    // unbalanced bracket in one frame from corrupting the next.
    dukeprof_childcyc = dukeprof_childins = 0;
}

static void dukeprof_reset(void)
{
    int k;
    for (k = 0; k < PROF_N; k++) {
        dukeprof_tcyc[k] = dukeprof_tins[k] = dukeprof_tcnt[k] = 0;
        dukeprof_tpx[k] = dukeprof_tw4[k] = 0;
        dukeprof_cyc[k] = dukeprof_ins[k] = dukeprof_cnt[k] = 0;
        dukeprof_px[k] = dukeprof_w4[k] = 0;
    }
    dukeprof_childcyc = dukeprof_childins = 0;
    dukeprof_framecyc = 0;
    dukeprof_haveprev = 0;
    dukeprof_firstms = dukeprof_lastms = 0;
    dukeprof_cps = 0;
}
#endif  // DUKEPROF

// Fas C PR1 D2-D4 counters (rotspr_calls/spans/pixels/lenhist,
// slopestat_*, mag16's bar_lap_*) are always-on (D5) -- unlike
// db_ftrecord(), their increment sites are NOT gated on demobench_active,
// so rendering before this point (level-load rotatesprite calls inside
// enterlevel(), called just above every demobenchstart()) or from a lap
// that demobenchcancel() throws away would otherwise sit in these statics
// and get folded into the NEXT lap's report (Codex review finding).
// Discard it here, the same way db_ftreset() discards D1's state.
static void db_lapreset(void)
{
    db_ftreset();
    rotspr_reset();
#ifdef __AMIGA__
    { extern void mag16_barrier_statreset(void); mag16_barrier_statreset(); }
#endif
}

static void demobenchstart(int demonum)
{
    demobench_frames = 0;
    demobench_ms = 0;
    demobench_haveprev = 0;
    demobench_menuframes = demobench_menums = 0;
    demobench_warmframes = demobench_warmms = 0;
    demobench_world = demobench_hud = demobench_present = 0;
    demobench_menu_world = demobench_menu_hud = demobench_menuwidgets = 0;
    demobench_num = demonum;
    db_lapreset();
#if DUKEPROF
    dukeprof_reset();
    dukeprof_bracket_x100 = dukeprof_measure_bracket();
#endif
    demobench_start = getticks();
    demobench_active = 1;
}

// A demo that turned out to be corrupt has to CANCEL the benchmark, not end
// it. The loop carries on running -- as a menu background -- with the same
// wall clock still ticking, so a report produced afterwards divides the frames
// drawn before the corruption by however long someone then sat in the menu.
// That is not a slow frame rate, it is a meaningless one, and it looks exactly
// like a regression.
static void demobenchcancel(void)
{
    if (demobench_active)
        buildprintf("Demo benchmark cancelled: demo did not run to completion.\n");
    demobench_frames = 0;
    demobench_ms = 0;
    demobench_haveprev = 0;
    demobench_menuframes = demobench_menums = 0;
    demobench_warmframes = demobench_warmms = 0;
    db_lapreset();
    demobench_active = 0;
}

// Percentage of the frame, and milliseconds per frame with two decimals, for
// one phase. Split out because getting the overflow right four times over is
// how you end up with a plausible wrong number.
static void demobenchphase(const char *name, uint64_t part,
                           uint64_t total_us, unsigned int frames)
{
    int pct  = total_us ? (int)((part * 100) / total_us) : 0;
    int ms100 = frames ? (int)(part / ((uint64_t)frames * 10)) : 0;

    buildprintf("  %-8s %3d%%  %d.%02d ms/frame\n",
        name, pct, ms100 / 100, ms100 % 100);
}

#if DUKEPROF
// One row of the per-phase table: exclusive cost of a phase, in ms per frame,
// as a percentage of the measured frame, how many times it ran, and its IPC.
static void dukeprof_row(const char *name, uint64_t cyc, uint64_t ins,
                         uint64_t cnt, uint64_t framecyc, unsigned int frames,
                         uint64_t px, uint64_t w4)
{
    unsigned int ms100 = dukeprof_ms100(cyc, frames);
    unsigned int pct10 = framecyc ? (unsigned int)((cyc * 1000ULL) / framecyc) : 0;
    unsigned int cx10  = frames   ? (unsigned int)((cnt * 10ULL) / frames) : 0;
    unsigned int ipc100 = cyc     ? (unsigned int)((ins * 100ULL) / cyc) : 0;

    buildprintf("  %-13s %4u.%02u  %3u.%01u%%  %6u.%01u  %u.%02u",
        name,
        ms100 / 100u, ms100 % 100u,
        pct10 / 10u, pct10 % 10u,
        cx10 / 10u, cx10 % 10u,
        ipc100 / 100u, ipc100 % 100u);

    // Pixels per frame and, the number this whole exercise exists for,
    // cycles per pixel: the only figure that lets two span routines drawing
    // different amounts of screen be compared against each other.
    if (px) {
        unsigned int pxf   = frames ? (unsigned int)(px / frames) : 0;
        unsigned int cpp100 = px ? (unsigned int)((cyc * 100ULL) / px) : 0;
        buildprintf("  %7u %5u.%02u", pxf, cpp100 / 100u, cpp100 % 100u);
        // Share of those pixels that went through the four-columns-at-a-time
        // inner loop rather than the one-column fallback.
        if (w4) buildprintf(" %4u%%", (unsigned int)((w4 * 100ULL) / px));
    }
    buildprintf("\n");
}

static void dukeprof_report(unsigned int frames, unsigned int elapsed_ms)
{
    uint64_t sumcyc = 0, suminsn = 0, sumcnt = 0, sumpx = 0;
    uint64_t framecyc = dukeprof_framecyc;
    unsigned int span_ms = dukeprof_lastms - dukeprof_firstms;
    unsigned int fp100, gt100, overhead_ms100;
    int k;

    if (!frames || !framecyc || !span_ms) return;

    // Derive the tick rate from this run rather than trusting a constant.
    // Both quantities cover exactly the interval between the first and last
    // frame marker, so nothing has to be assumed about what happened around
    // the edges of the demo.
    dukeprof_cps = (unsigned int)((framecyc * 1000ULL) / span_ms);
    if (dukeprof_cps < 50000000u || dukeprof_cps > 200000000u) {
        buildprintf("\n-- dukeprof: NO REPORT. Derived clock %u ticks/s is not a\n",
            dukeprof_cps);
        buildprintf("   plausible rate for this core, so every ms figure would be\n");
        buildprintf("   wrong by the same factor. %llu cycles over %u ms.\n",
            (unsigned long long)framecyc, span_ms);
        return;
    }

    for (k = 0; k < PROF_N; k++) {
        if (k == PROF_CALIB) continue;
        sumcyc  += dukeprof_tcyc[k];
        suminsn += dukeprof_tins[k];
        sumcnt  += dukeprof_tcnt[k];
        sumpx   += dukeprof_tpx[k];
    }

    buildprintf("\n-- dukeprof: per-phase breakdown, 68080 cycle counter --\n");
    buildprintf("  clock %u ticks/s, derived from %llu cycles over %u ms\n",
        dukeprof_cps, (unsigned long long)framecyc, span_ms);

    if (dukeprof_engine_version != DUKEPROF_VERSION) {
        buildprintf("  *** ENGINE HOOKS %s (engine v%d, game v%d).\n",
            dukeprof_engine_version == 0 ? "ABSENT" : "VERSION MISMATCH",
            dukeprof_engine_version, DUKEPROF_VERSION);
        buildprintf("  *** Engine-internal phases are NOT MEASURED; their cost sits\n");
        buildprintf("  *** in 'view setup'. Do not read those rows.\n");
    }

    // The two clocks, side by side. getticks() is timer.device, CCC is the
    // CPU. They measure slightly different intervals (getticks spans the whole
    // benchmark, CCC only first-frame to last-frame), so they are not expected
    // to be identical - but a large gap means one of them is lying.
    fp100 = dukeprof_ms100(framecyc, frames);
    gt100 = (elapsed_ms * 100u) / frames;
    buildprintf("  frame %u.%02u ms by CCC, %u.%02u ms by getticks, over %u frames\n",
        fp100 / 100u, fp100 % 100u, gt100 / 100u, gt100 % 100u, frames);

    buildprintf("  phase         ms/frame      %%   calls/f   IPC   px/frame  cyc/px  4wide\n");
    buildprintf("  ------------------------------------------------\n");
    for (k = 0; k < PROF_N; k++) {
        if (k == PROF_CALIB) continue;
        if (dukeprof_tcnt[k] == 0) continue;   // never ran; do not pad the table
        dukeprof_row(dukeprof_names[k], dukeprof_tcyc[k], dukeprof_tins[k],
                     dukeprof_tcnt[k], framecyc, frames, dukeprof_tpx[k],
                     dukeprof_tw4[k]);
    }
    buildprintf("  ------------------------------------------------\n");
    dukeprof_row("MEASURED", sumcyc, suminsn, sumcnt, framecyc, frames, sumpx, 0);
    if (framecyc > sumcyc)
        dukeprof_row("unattributed", framecyc - sumcyc, 0, 0, framecyc, frames, 0, 0);
    else
        buildprintf("  phases sum to MORE than the frame - accounting is wrong\n");

    // The instrument's own cost, stated rather than quietly left inside the
    // phases that paid it.
    overhead_ms100 = dukeprof_ms100((sumcnt * dukeprof_bracket_x100) / 100u, frames);
    buildprintf("  profiler cost %4u.%02u ms/frame over %u.%01u regions/frame"
                " at %u.%02u cyc each\n",
        overhead_ms100 / 100u, overhead_ms100 % 100u,
        (unsigned int)(sumcnt * 10ULL / frames) / 10u,
        (unsigned int)(sumcnt * 10ULL / frames) % 10u,
        dukeprof_bracket_x100 / 100u, dukeprof_bracket_x100 % 100u);
    buildprintf("  IPC = instructions retired per cycle (IEP1+IEP3 / CCC). DCH and\n");
    buildprintf("  DCM read zero on this core, so a low IPC is the only available\n");
    buildprintf("  evidence that a phase is stalled on memory.\n");
}
#endif  // DUKEPROF

/*
 * PR 2 (resolve-169-cgx-conflict), D13: the front-end menu's own frame cost,
 * previously invisible to demobenchreport() -- a menu-only lap has
 * demobench_frames == 0 by construction (menu frames are counted
 * separately, see the inmenu branch above), which used to make
 * demobenchreport() treat the whole lap as "nothing rendered" and print
 * nothing at all.
 *
 * Shares the exact machinery a gameplay lap's report uses (demobenchphase(),
 * dukeprof_report()) so the two read the same way; only the counters and the
 * frame count feeding them differ. Purely a reader of already-accumulated
 * state -- no resets -- so it is safe to call both as a running snapshot
 * mid-lap (see playback()) and once at a lap's actual close
 * (demobenchreport() below).
 */
static void demobench_menureport(const char *label)
{
    int fps100;

    if (!demobench_menums) return;   // no menu frame has completed a delta yet

    fps100 = (int)(((uint64_t)demobench_menuframes * 100000) / demobench_menums);
    buildprintf("%s: %u frames in %u ms, average %d.%02d fps\n",
        label, demobench_menuframes, demobench_menums, fps100 / 100, fps100 % 100);
    buildprintf("%s frametime: min %d p50 %d p95 %d p99 %d max %d ms | over 33ms %ld of %ld\n",
        label,
        db_menulap.count ? (int)db_menulap.min : 0,
        (int)db_fthist_percentile(&db_menulap, 50),
        (int)db_fthist_percentile(&db_menulap, 95),
        (int)db_fthist_percentile(&db_menulap, 99),
        db_menulap.count ? (int)db_menulap.max : 0,
        db_fthist_over33(&db_menulap), db_menulap.count);

    if (dukestats) {
        uint64_t total_us = (uint64_t)demobench_menums * 1000;
        uint64_t measured = demobench_menu_world + demobench_menu_hud +
                             demobench_present + demobench_menuwidgets;
        uint64_t other = (measured < total_us) ? total_us - measured : 0;

        demobenchphase("m-world", demobench_menu_world,  total_us, demobench_menuframes);
        demobenchphase("m-hud",   demobench_menu_hud,    total_us, demobench_menuframes);
        demobenchphase("present", demobench_present,     total_us, demobench_menuframes);
        demobenchphase("menus",   demobench_menuwidgets, total_us, demobench_menuframes);
        demobenchphase("other",   other,                 total_us, demobench_menuframes);
#if DUKEPROF
        dukeprof_report(demobench_menuframes, demobench_menums);
#endif
    }
}

static void demobenchreport(void)
{
    { extern void dukemask_report(void); dukemask_report(); }
    unsigned int elapsed;
    uint64_t total_us, measured, other;
    int fps100;

    if (demobench_frames == 0 && demobench_menuframes == 0) {
        demobench_active = 0;
        return;   // nothing rendered at all, or already reported
    }

    /*
     * PR 2, D13: a lap that spent its whole existence in the front-end menu
     * has demobench_frames == 0 by construction (menu frames are counted
     * separately, never as demobench_frames) -- that used to hit the "no
     * gameplay frame" case above and get silently thrown away as if nothing
     * had happened. Report what DID happen instead: same machinery, the
     * menu's own counters and frame count.
     */
    if (demobench_frames == 0) {
        demobench_menureport("Menu");
        /*
         * Opus review, D14 fix-up: the guard above (line ~9518) treats
         * demobench_frames == 0 && demobench_menuframes == 0 as "already
         * reported, nothing to do". Without resetting the menu counters
         * here too, demobench_menuframes/_menums/_menu_world/_menu_hud/
         * _menuwidgets are left holding this lap's final values -- so if
         * demobenchreport() is ever called again before the next
         * demobenchstart() (which only runs when foundemo != 0, so a
         * RECHECK cycle that lands back on foundemo == 0 skips it), the
         * guard sees menuframes != 0, falls through, and reprints this
         * same lap's numbers a second time. Reset the full set
         * demobenchstart() itself resets, so the guard is honest again.
         */
        demobench_frames = 0;
        demobench_menuframes = demobench_menums = 0;
        demobench_menu_world = demobench_menu_hud = demobench_menuwidgets = 0;
        db_ftreset();
        demobench_active = 0;
        return;
    }

    /*
     * The lap's own clock, not the wall clock: menu and warm-up frames added
     * time to both sides of this division until 2026-08-26 and made two runs
     * of the SAME binary report 29.9 and 32.5 fps.
     */
    elapsed = demobench_ms;
    if (elapsed > 0) {
        // 64-bit so a long demo cannot overflow the *100000
        fps100 = (int)(((uint64_t)demobench_frames * 100000) / elapsed);
        buildprintf("Demo %d: %u frames in %u ms, average %d.%02d fps\n",
            demobench_num, demobench_frames, elapsed, fps100 / 100, fps100 % 100);
        /*
         * Printed every lap, whether anything was excluded or not: a zero here
         * is itself the evidence that nothing was, and a reader who never sees
         * the line cannot tell the difference between "no menu frames" and
         * "this build does not report them".
         */
        buildprintf("demobench excluded: %u menu frames (%u ms), "
            "%u warm-up frames (%u ms), wall clock %u ms\n",
            demobench_menuframes, demobench_menums,
            demobench_warmframes, demobench_warmms,
            getticks() - demobench_start);

        // Fas C PR1, D1: frame-time percentiles. "over 33ms" counts frames
        // with delta >= 34 ms -- the first 1 ms bucket strictly above the
        // 33.33 ms/frame (30 fps) target, since buckets are whole
        // milliseconds. Parser contract: this definition is part of the
        // report-line format, not just documentation.
        buildprintf("demobench frametime: min %d p50 %d p95 %d p99 %d max %d ms | over 33ms %ld of %ld\n",
            db_ftlap.count ? (int)db_ftlap.min : 0,
            (int)db_ftpercentile(50), (int)db_ftpercentile(95), (int)db_ftpercentile(99),
            db_ftlap.count ? (int)db_ftlap.max : 0,
            db_fthist_over33(&db_ftlap), db_ftlap.count);

        // Fas C PR1b, D1b: session-cumulative frame-time line, printed
        // right after the per-lap D1 line above (also printed at every
        // level change and at shutdown). db_sessionreport() is engine-side
        // (engine/src/engine.c, next to the session histogram it prints --
        // see that file for why), declared in build.h and called the same
        // way rotspr_report()/mag16_ir_report() already are.
        db_sessionreport();
#ifdef __AMIGA__
    { extern void duke_fps_session(const char *); duke_fps_session("session"); }
#endif

        // Fas C PR1, D2+D4: rotatesprite per-semantic stats + slope stats.
        // Declared in engine/include/build.h, defined in engine.c beside
        // dorotatesprite()/grouscan(). Two independently gated lines: the
        // two rotspr lines print/reset only when rotatesprite was called
        // this lap, the slope line prints/reset only when grouscan() was
        // -- so "slope stat:" can appear without a preceding "rotspr:".
        // DUKESTATS=1 brings the counter dumps back; default off so the log
        // stays readable and the fps lines are findable. Nothing is deleted.
        if (dukestats) {
            rotspr_report();
#ifdef __AMIGA__
            { extern void slope16_report(void); slope16_report(); }
#endif
        }

        total_us = (uint64_t)elapsed * 1000;
        measured = demobench_world + demobench_hud + demobench_present;
        // Everything the loop does besides drawing: input, domovethings(),
        // demo record reads, sound. Clamped because the phase clock and the
        // total clock are read at slightly different moments.
        other = (measured < total_us) ? total_us - measured : 0;

        if (dukestats) {
            demobenchphase("world",   demobench_world,   total_us, demobench_frames);
            demobenchphase("hud",     demobench_hud,     total_us, demobench_frames);
            demobenchphase("present", demobench_present, total_us, demobench_frames);
            demobenchphase("other",   other,             total_us, demobench_frames);
#if DUKEPROF
            dukeprof_report(demobench_frames, elapsed);
#endif
        }
        /*
         * DUKEPOLYPROBE also reports from mag16_shutdown, but that only runs on
         * a clean exit and the exit path has hung on us. Report it here too, at
         * the end of every demo pass, so the number survives a Break.
         */
        if (dukestats) {
            extern void polyprobe_report(void);
            polyprobe_report();
#ifdef __AMIGA__
            {
                extern void magwall_report(void);
                extern void dukeov_report(void);
                extern void mag16_ir_report(void);
                magwall_report();
                mag16_ir_report();
                dukeov_report();
            }
#endif
        }
    }
    demobench_frames = 0;
    /*
     * Second Opus review round, P2: this gameplay-report tail resets
     * demobench_frames but, before this fix, left demobench_menuframes/
     * _menums/_menu_world/_menu_hud/_menuwidgets holding whatever a menu
     * stretch earlier in THIS SAME lap (Esc into the menu, then back out,
     * then MODE_EOL) had accumulated. The "already reported" guard at the
     * top of this function (demobench_frames == 0 && demobench_menuframes
     * == 0) now depends on both being zero -- a later demobenchreport()
     * call reached with foundemo == 0 (no demobenchstart() reset in
     * between) would otherwise fall through into the menu branch and print
     * a spurious "Menu:" report for a lap already fully reported here, with
     * a freshly-reset (zeroed) db_menulap beside a stale nonzero frame
     * count. Same five counters demobenchstart() resets.
     */
    demobench_menuframes = demobench_menums = 0;
    demobench_menu_world = demobench_menu_hud = demobench_menuwidgets = 0;
    db_ftreset();
    demobench_active = 0;
}

int playback(void)
{
    int i,j,l;
    char foundemo;
    // The demo actually being played. which_demo is a CURSOR, not a label: it
    // is advanced past the demo just opened, and wraps 10 -> 1, so by the time
    // anything wants to name the demo it is running, which_demo-1 is 0 for
    // DEMO9. Captured here instead, once, before the cursor moves.
    int playingdemo = 0;
    // Set when this pass is the front-end menu with no demo under it; see the
    // gate at RECHECK. Deliberately not `foundemo == 0`, which also covers the
    // "this install has no playable demos" fallback below -- that one still
    // wants its fade and its tiled background.
    int menuonly;
    /* Attract-from-the-menu clock; see the idle check in the loop below. */
    unsigned int menuidle = 0, menuact = 0;
    /*
     * Set the first time a real attempt to open a demo comes up empty. Every
     * attract path is gated on it afterwards: without it, an install with no
     * playable demos (the stock GRP's are all the wrong BYTEVERSION) would
     * run the idle timer below, fall into the no-demo fallback's fade pair,
     * come straight back to the menu, and do it again a minute later.
     */
    static int demos_absent = 0;

    if( ready2send ) return 0;

    foundemo = 0;

    RECHECK:

    in_menu = ps[myconnectindex].gm&MODE_MENU;

    /*
     * No attract demo underneath the front-end menu (owner, 2026-08-28: the
     * main menu blinks about once every 1 min 17 s).
     *
     * That period is demo1.dmo itself: 2291 recorded tics at TICSPERFRAME
     * against a 120 Hz totalclock is 76.4 s, and the memory note on the
     * hardware run loop already records demo 1 as time-locked at ~76.3 s.
     * What happened at the end of each lap was `goto RECHECK` -> reopen ->
     * enterlevel(MODE_DEMO), i.e. a full level reload -- clearallviews(),
     * setgamepalette(), restorepalette, and a loadboard()/cacheit() stall --
     * behind a menu that is drawing over all of it. That is the blink.
     *
     * The demo had already stopped being *visible* when the native menu
     * landed: menu_staticbg makes every front-end frame mnu_ground(), so the
     * scene underneath is covered edge to edge. It was not free, though --
     * domovethings() ran the whole simulation at 30 tics/s behind a menu
     * presenting at ~13 fps.
     *
     * So the front end runs no demo at all now. Attract mode is not lost:
     * leaving the menu falls into the restart in the loop below, which comes
     * back through here with the menu down and starts the demo at its first
     * tic. That is a better benchmark lap than before, too -- a lap used to
     * begin while the menu was still up and carried 6-35 s of menu frames
     * that demobench then had to exclude from both halves of its average.
     */
    menuonly = (in_menu || intro_menu_pending) ? 1 : 0;

    pub = NUMPAGES;
    pus = NUMPAGES;

    flushperms();

    if(menuonly) foundemo = 0;
    else if(numplayers < 2) foundemo = opendemoread(which_demo);

    if(foundemo == 0)
    {
        if(!menuonly && which_demo > 1)
        {
            which_demo = 1;
            goto RECHECK;
        }
        /*
         * The fade is this fallback announcing that there is nothing to play.
         * A deliberate menu-only pass has nothing to announce, and fading the
         * title art out and back in would be its own blink.
         */
        if(!menuonly)
        {
            demos_absent = 1;
            fadepal(0,0,0, 0,63,7);
            setgamepalette(&ps[myconnectindex], palette, 1);    // JBF 20040308
            drawbackground();
            menus();
            //ps[myconnectindex].palette = palette;
            nextpage();
            fadepal(0,0,0, 63,0,-7);
        }
        ud.reccnt = 0;
    }
    else
    {
        ud.recstat = 2;
        playingdemo = which_demo;
        which_demo++;
        if(which_demo == 10) which_demo = 1;
        if (enterlevel(MODE_DEMO)) return 1;
    }

    if(foundemo == 0 || in_menu || intro_menu_pending || KB_KeyWaiting() || numplayers > 1)
    {
        FX_StopAllSounds();
        clearsoundlocks();
        ps[myconnectindex].gm |= MODE_MENU;
        /*
         * At its top whenever it was not already showing. `in_menu` means a
         * menu is up and mid-navigation -- a demo that ended underneath the
         * Options screen must not throw the player back to the main menu.
         * Anything else is a fresh open: the boot handoff, and (new with the
         * attract flow) a title screen that timed out onto an install with
         * no demo to play.
         */
        if (intro_menu_pending || !in_menu) cmenu(0);
        intro_menu_pending = 0;
    }

    ready2send = 0;
    i = 0;

    KB_FlushKeyboardQueue();

    menuidle = getticks();
    menuact = mnu_activity;

    if (foundemo) demobenchstart(playingdemo);

    while (ud.reccnt > 0 || foundemo == 0)
    {
        if(foundemo) while ( totalclock >= (lockclock+TICSPERFRAME) )
        {
            if ((i == 0) || (i >= RECSYNCBUFSIZ))
            {
                unsigned int got;
                i = 0;
                l = min(ud.reccnt,RECSYNCBUFSIZ);
                {
                    DUKEPROF_REGION(PROF_DEMOREAD);
                    got = kdfread(recsync,sizeof(input)*ud.multimode,l/ud.multimode,recfilep);
                }
                if (got != (unsigned)(l/ud.multimode)) {
                    buildprintf("Demo %d is corrupt.\n", playingdemo);
                    // The benchmark has to be cancelled, not merely stopped:
                    // this loop keeps running as a menu background afterwards,
                    // and demobench_active left set would keep charging menu
                    // residence time to the demo.
                    demobenchcancel();
                    foundemo = 0;
                    ud.reccnt = 0;
                    kclose(recfilep);
                    ps[myconnectindex].gm |= MODE_MENU;
                    break;
                }
            }

            for(j=connecthead;j>=0;j=connectpoint2[j])
            {
               copybufbyte(&recsync[i],&inputfifo[movefifoend[j]&(MOVEFIFOSIZ-1)][j],sizeof(input));
               movefifoend[j]++;
               i++;
               ud.reccnt--;
            }
            {
                DUKEPROF_REGION(PROF_MOVE);
                domovethings();
            }
        }

        if(foundemo == 0)
        {
            ready2send = 0;
            /*
             * The menu-only pass draws exactly what the demo branch draws for
             * a front-end menu -- see the menu_staticbg block below, which
             * this mirrors. Without it the menu would sit on
             * drawbackground()'s tiled brick instead of the title art.
             */
            {
                /* fps is a measure of the renderer, not of time in menus */
                extern int duke_fps_hold;
                duke_fps_hold = (ps[myconnectindex].gm & MODE_MENU) ? 1 : 0;
            }
            menu_staticbg = ((ps[myconnectindex].gm & MODE_MENU) != 0);
            if (menu_staticbg)
            {
                if (intro_ready()) mnu_ground();
                else drawmenubackground();
            }
            else drawbackground();
        }
        else
        {
            {
                DUKEPROF_REGION(PROF_MENUS);
                nonsharedkeys();
            }

            j = min(max((totalclock-lockclock)*(65536/TICSPERFRAME),0),65536);
            {
                unsigned int t0 = getusecticks(), t1, t2;
                /*
                 * See menu_staticbg. THIS is the loop that matters for the
                 * front-end menu: demo playback runs here, not in the main
                 * game loop, so gating only there left the menu sitting on
                 * a live 3D scene exactly as before. No recstat test needed
                 * -- being in this loop with a menu up IS the front-end case.
                 */
                {
                    extern int duke_fps_hold;
                    duke_fps_hold = (ps[myconnectindex].gm & MODE_MENU) ? 1 : 0;
                }
                menu_staticbg = ((ps[myconnectindex].gm & MODE_MENU) != 0);
                if (menu_staticbg) {
                    if (intro_ready()) mnu_ground();
                    else drawmenubackground();
                }
                else displayrooms(screenpeek,j);
                t1 = getusecticks();
                displayrest(j);
                t2 = getusecticks();
                /*
                 * Phase totals follow the same gate as the frame count below:
                 * a menu frame draws mnu_ground() instead of the world, so
                 * folding its time into "world" and "hud" would describe a
                 * renderer that never ran. Its own cost goes into a SEPARATE
                 * pair of counters instead of being discarded (PR 2, D13):
                 * see demobench_menu_world/_menu_hud and
                 * demobench_menureport() -- the menu frame's 80 ms was
                 * previously unattributed here.
                 */
                if (!menu_staticbg) {
                    demobench_world += t1 - t0;
                    demobench_hud   += t2 - t1;
                } else {
                    demobench_menu_world += t1 - t0;
                    demobench_menu_hud   += t2 - t1;
                }
            }

            if(ud.multimode > 1 && ps[myconnectindex].gm )
                getpackets();
        }

        if( (ps[myconnectindex].gm&MODE_MENU) && (ps[myconnectindex].gm&MODE_EOL) )
        {
            demobenchreport();   // demo ran to end-of-level; this path skips the kclose below
            goto RECHECK;
        }

        /*
         * ANY key leaves the demo, not just Escape (owner, 2026-08-28) -- the
         * title screen this follows says "PRESS ANY KEY", and a demo running
         * as attract mode should honour the same promise. intro_any_key()
         * reads both queues, so arrows and function keys count too.
         *
         * The queues are flushed on the way out because intro_any_key()'s
         * character half stays hot until something drains it, and the menu
         * must not open on this keystroke and then act on it as well.
         */
        if (!(ps[myconnectindex].gm&MODE_MENU) && (intro_any_key() || BUTTON(gamefunc_Show_Menu)))
        {
            /*
             * The interrupting keystroke must not ALSO be read as the first
             * command to the menu it opens. Hardware, 2026-08-28: Space left
             * the demo and, on the same press, picked NEW GAME off the main
             * menu -- because menus() re-polls the held key through
             * CONTROL_GetUserInput() (Space is BUTTON0_SCAN) on the very next
             * frame. Clearing KB_KeyDown alone is not enough: the key is still
             * physically down and the handler sets it again. So latch it in
             * CONTROL_UserInputCleared[], which suppresses it until it is
             * released -- the same thing Logo() does on the way out of the
             * title screen, and for the same reason.
             */
            {
                UserInput held;
                CONTROL_GetUserInput(&held);
                CONTROL_ClearUserInput(&held);
            }
            KB_FlushKeyboardQueue();
            KB_ClearLastScanCode();
            KB_ClearKeysDown();
            CONTROL_ClearButton(gamefunc_Show_Menu);
            FX_StopAllSounds();
            clearsoundlocks();
            ps[myconnectindex].gm |= MODE_MENU;
            cmenu(0);
            intomenusounds();
        }

        if(ps[myconnectindex].gm&MODE_TYPE)
        {
            typemode();
            if((ps[myconnectindex].gm&MODE_TYPE) != MODE_TYPE)
                ps[myconnectindex].gm = MODE_MENU;
        }
        else
        {
            /*
             * D13's profile (tasks/menu-frame-profile.md) found the menu
             * frame's 80 ms split roughly 43% "hud" (displayrest(), called
             * above -- but ONLY on the foundemo != 0 branch, see below) and
             * 43% "menus" -- this call. D14: that second 43% is pure
             * duplication ON THAT BRANCH. displayrest() (src/game.c, ~line
             * 2888) ends with the EXACT same
             * `if (MODE_TYPE) typemode(); else menus();` and runs it every
             * frame EXCEPT when ud.show_help is set, where it returns
             * early (line 2679) before reaching its own copy.
             *
             * CORRECTNESS-CRITICAL: displayrest() is called only from the
             * `else` half of `if (foundemo == 0) drawbackground(); else {
             * ... displayrest(j); }` a little above (~line 9747). When
             * foundemo == 0 (numplayers >= 2, every DEMOx.DMO unopenable,
             * or a demo went corrupt mid-loop and reset foundemo to 0 --
             * see the `demobenchcancel()` site above), displayrest() is
             * NEVER called, so its internal menus() copy never runs either
             * -- THIS call is then the only one left, and gating it on
             * `ud.show_help` alone (an earlier version of this fix did
             * exactly that) permanently freezes the front-end menu on that
             * branch: nothing left in the loop can ever clear MODE_MENU or
             * start a game. Caught by Opus review before shipping, not by
             * hardware -- demo1 always resolves foundemo != 0, so no
             * hardware run on this branch would ever have shown it. Gate is
             * therefore `ud.show_help || !foundemo`: skip only when we are
             * CERTAIN displayrest() already ran its own copy this frame
             * (foundemo != 0 AND !ud.show_help); run otherwise.
             *
             * On the branch where displayrest() DID run first: calling
             * menus() twice already drew the identical frame twice for free
             * (verified: menus() re-reads current_menu/uinfo fresh each
             * call, so the SECOND call, if it ran, would just redraw
             * whatever the first call left behind) -- and it is not merely
             * wasted drawing, because menus() also processes input via
             * CONTROL_GetUserInput()/CONTROL_ClearUserInput()
             * (mact/control.c). Read in full: CONTROL_UserInputCleared[]
             * is a held-until-released latch, not a per-frame flag --
             * ClearUserInput() sets it the instant a button/direction is
             * seen, and GetUserInput() then suppresses that same
             * button/direction on every subsequent call (this one included)
             * until it is physically released (button0/button1 latches) or
             * CONTROL_UserInputDelay's repeat window has passed (dir
             * latch). So the second call's input was already fully
             * suppressed even before this fix -- removing the call changes
             * NOTHING about navigation, only stops a second, input-free
             * redraw of the same screen. Confirmed nothing else clears that
             * latch in between (only CONTROL_Startup's memset does, at
             * init).
             *
             * demobench_menuwidgets keeps measuring what actually runs: on
             * the ordinary front-end-menu case (foundemo != 0, show_help
             * == 0) that is now nothing, so it reads ~0 instead of
             * ~34 ms/frame.
             */
            if (ud.show_help || !foundemo)
            {
                unsigned int tm0 = getusecticks();
                {
                    DUKEPROF_REGION(PROF_MENUS);
                    menus();
                }
                if (demobench_active) demobench_menuwidgets += getusecticks() - tm0;
            }
            if( ud.multimode > 1 )
            {
                ControlInfo noshareinfo;
                CONTROL_GetInput( &noshareinfo );
                if( BUTTON(gamefunc_SendMessage) )
                {
                    KB_FlushKeyboardQueue();
                    CONTROL_ClearButton( gamefunc_SendMessage );
                    ps[myconnectindex].gm = MODE_TYPE;
                    typebuf[0] = 0;
                    inputloc = 0;
                }
            }
        }

        /*
         * Same duplication, same fix, for operatefta() -- displayrest()
         * (src/game.c, ~line 2839) already called it once this frame unless
         * ud.show_help skipped displayrest()'s body entirely, OR foundemo
         * == 0 meant displayrest() was never reached at all this iteration
         * (see the long comment on the menus() gate just above -- the same
         * `ud.show_help || !foundemo` condition applies here for the same
         * reason). operatefta() has no input side effects at all (it only
         * reads user_quote_time[]/ps[].fta and draws gametext()), so
         * calling it twice was ALWAYS pure duplicate drawing on the branch
         * where displayrest() did run -- the safest half of this fix.
         */
        if (ud.show_help || !foundemo)
        {
            unsigned int tm0 = getusecticks();
            {
                DUKEPROF_REGION(PROF_MENUS);
                operatefta();
            }
            if (demobench_active) demobench_menuwidgets += getusecticks() - tm0;
        }

        /*
         * A front-end menu nobody has touched for a minute hands back to the
         * demo (owner, 2026-08-28), completing the attract cycle: title ->
         * demo -> title, with the menu as the only place it rests.
         *
         * Idleness is mnu_activity, which menus() bumps on every navigation
         * or hotkey it acts on -- not a keyboard poll, which cannot tell a
         * key the menu consumed from one still sitting in a queue nothing
         * drains. Timed on getticks() because enterlevel() resets totalclock.
         * cmenu(0) on the way out so the menu comes back at its top rather
         * than wherever it was abandoned.
         */
        if ((ps[myconnectindex].gm & MODE_MENU) && numplayers < 2 && !demos_absent)
        {
            if (mnu_activity != menuact)
            {
                menuact = mnu_activity;
                menuidle = getticks();
            }
            else if (getticks() - menuidle > 60000u)
            {
                /* Nothing stale left behind to re-open the menu with on the
                   next frame -- see the any-key check above. */
                KB_FlushKeyboardQueue();
                KB_ClearLastScanCode();
                ps[myconnectindex].gm &= ~MODE_MENU;
                cmenu(0);
            }
        }
        else menuidle = getticks();

        /*
         * Attract mode starts here now. The menu-only pass (see the RECHECK
         * gate) never opened a demo, so the moment the player leaves the menu
         * there is nothing running to look at -- go back and open one, which
         * gives a demo lap that begins on its own first tic.
         *
         * MODE_DEMO may still be set from a demo that ended while the menu was
         * up, so this tests only the modes that mean "do not go back": the
         * menu itself, and the two the loop's own exit below is waiting for.
         * numplayers guards the network waiting screen, which reaches this
         * loop with foundemo == 0 as well.
         */
        if (!foundemo && numplayers < 2
            && !(ps[myconnectindex].gm & (MODE_MENU|MODE_GAME|MODE_END|MODE_TYPE)))
        {
            /*
             * RECHECK reopens the menu on KB_KeyWaiting(), and the Escape that
             * just closed it is still sitting in the character queue --
             * probe_() clears the key-DOWN flag, not the queue. Without this
             * flush, leaving the menu would put it straight back up.
             */
            KB_FlushKeyboardQueue();
            goto RECHECK;
        }

        if(ud.last_camsprite != ud.camerasprite)
        {
            ud.last_camsprite = ud.camerasprite;
            ud.camera_time = totalclock+(TICRATE*2);
        }

        if (VOLUMEONE)
            if( ud.show_help == 0 && (ps[myconnectindex].gm&MODE_MENU) == 0 )
                rotatesprite((320-50)<<16,9<<16,65536L,0,BETAVERSION,0,0,2+8+16+128,0,0,xdim-1,ydim-1);

        {
            DUKEPROF_REGION(PROF_EVENTS);
            handleevents();
            getpackets();
        }
        {
            // nextpage() also runs on non-demo iterations (menu background),
            // so only accumulate while a demo is actually being measured.
            unsigned int t = getusecticks();
            {
                DUKEPROF_REGION(PROF_PRESENT);
                nextpage();
            }
            if (demobench_active) demobench_present += getusecticks() - t;
        }

        /*
         * Fas C PR1, D1: one frame-time delta per actually rendered demo
         * frame, at the same fixed point dukeprof_endframe() uses below --
         * right after nextpage() -- so the interval covers everything the
         * loop does, not just the phases DUKEPROF instruments. Unlike
         * dukeprof_endframe() this runs unconditionally (outside DUKEPROF).
         *
         * This is also where the lap's own clock advances: `demobench_ms`
         * accumulates the frames that count, so a menu the player leaves open
         * for a minute adds a minute to neither the numerator nor the
         * denominator. See duke_fps_warming.
         */
        if (demobench_active && foundemo) {
            unsigned int now = getticks();
            unsigned int delta = demobench_haveprev ? now - demobench_prevtick : 0;
            int inmenu = (ps[myconnectindex].gm & MODE_MENU) != 0;
            /*
             * The same detector the on-screen reading uses, so the number in
             * the log and the number on the screen agree about when the level
             * became measurable (engine/src/amilayer.c).
             */
            extern int duke_fps_warming;
            int warming = duke_fps_warming;

            demobench_prevtick = now;
            demobench_haveprev = 1;

            if (inmenu) {
                demobench_menuframes++;
                demobench_menums += delta;
                db_ftskip();
                // PR 2, D13: db_ftlap discards the menu frame's own delta
                // (db_ftskip() above); db_menulap is the histogram that
                // records it instead, so "menu frame time" has a p50/p95,
                // not just an average.
                db_fthist_record(&db_menulap, now);
            } else if (warming) {
                demobench_warmframes++;
                demobench_warmms += delta;
                db_ftskip();
                // Second Opus review round, P2: db_menulap needs the same
                // re-anchoring db_ftlap gets on this branch (db_ftskip()
                // above) -- otherwise the FIRST menu frame after a
                // menu->gameplay->menu gap (Esc out, play for a while, Esc
                // back in) diffs against db_menulap's stale `prev` from
                // before the gap and records that whole gap as one frame's
                // delta, poisoning menu p95/max with a multi-second outlier.
                db_fthist_skip(&db_menulap, now);
            } else {
                demobench_frames++;
                demobench_ms += delta;
                db_ftrecord();
                // Same re-anchoring, same reason, for ordinary gameplay
                // frames between two menu visits.
                db_fthist_skip(&db_menulap, now);
            }
        }

#if DUKEPROF
        // One fold per frame, at a fixed point in the loop, so the frame
        // period the phases are measured against is the real one - including
        // everything this loop does that is not instrumented.
        if (demobench_active && foundemo) dukeprof_endframe();
#endif

        /*
         * PR 2, D13: a menu-only lap almost never reaches MODE_EOL inside one
         * hardware run -- at ~12 fps, replaying demo1's whole recorded tic
         * count would take minutes, several times longer than a gameplay
         * lap -- so demobenchreport() (which only fires at MODE_EOL or level
         * end) may never be called while sitting at the menu. Print the same
         * breakdown as a running snapshot every 128 menu frames (~10 s at
         * 12.4 fps, matching DUKEFPS's own report cadence) instead of
         * gambling on the lap ever closing. Read-only: does not reset
         * anything, so the real demobenchreport() still produces a normal
         * close-out if the lap DOES eventually end.
         */
        if (dukestats && demobench_active && foundemo &&
            (ps[myconnectindex].gm & MODE_MENU) &&
            demobench_menuframes && !(demobench_menuframes & 127))
            demobench_menureport("Menu (running)");

        if( ps[myconnectindex].gm==MODE_END || ps[myconnectindex].gm==MODE_GAME )
        {
            if(foundemo)
                kclose(recfilep);
            demobenchreport();
            return 0;
        }
    }
    kclose(recfilep);
    demobenchreport();

    if(ps[myconnectindex].gm&MODE_MENU) goto RECHECK;
    return 1;
}

char moveloop()
{
    int i;

    if (numplayers > 1)
        while (fakemovefifoplc < movefifoend[myconnectindex]) fakedomovethings();

    getpackets();

    if (numplayers < 2) bufferjitter = 0;
    while (movefifoend[myconnectindex]-movefifoplc > bufferjitter)
    {
        for(i=connecthead;i>=0;i=connectpoint2[i])
            if (movefifoplc == movefifoend[i]) break;
        if (i >= 0) break;
        if( domovethings() ) return 1;
    }
    return 0;
}

void fakedomovethingscorrect(void)
{
     int i;
     struct player_struct *p;

     if (numplayers < 2) return;

     i = ((movefifoplc-1)&(MOVEFIFOSIZ-1));
     p = &ps[myconnectindex];

     if (p->posx == myxbak[i] && p->posy == myybak[i] && p->posz == myzbak[i]
          && p->horiz == myhorizbak[i] && p->ang == myangbak[i]) return;

     myx = p->posx; omyx = p->oposx; myxvel = p->posxv;
     myy = p->posy; omyy = p->oposy; myyvel = p->posyv;
     myz = p->posz; omyz = p->oposz; myzvel = p->poszv;
     myang = p->ang; omyang = p->oang;
     mycursectnum = p->cursectnum;
     myhoriz = p->horiz; omyhoriz = p->ohoriz;
     myhorizoff = p->horizoff; omyhorizoff = p->ohorizoff;
     myjumpingcounter = p->jumping_counter;
     myjumpingtoggle = p->jumping_toggle;
     myonground = p->on_ground;
     myhardlanding = p->hard_landing;
     myreturntocenter = p->return_to_center;

     fakemovefifoplc = movefifoplc;
     while (fakemovefifoplc < movefifoend[myconnectindex])
          fakedomovethings();

}

void fakedomovethings(void)
{
        input *syn;
        struct player_struct *p;
        int i, j, k, doubvel, fz, cz, hz, lz, x, y;
        unsigned int sb_snum;
        short psect, psectlotag, tempsect, backcstat;
        char shrunk, spritebridge;

        syn = (input *)&inputfifo[fakemovefifoplc&(MOVEFIFOSIZ-1)][myconnectindex];

        p = &ps[myconnectindex];

        backcstat = sprite[p->i].cstat;
        sprite[p->i].cstat &= ~257;

        sb_snum = syn->bits;

        psect = mycursectnum;
        psectlotag = sector[psect].lotag;
        spritebridge = 0;

        shrunk = (sprite[p->i].yrepeat < 32);

        if( ud.clipping == 0 && ( sector[psect].floorpicnum == MIRROR || psect < 0 || psect >= MAXSECTORS) )
        {
            myx = omyx;
            myy = omyy;
        }
        else
        {
            omyx = myx;
            omyy = myy;
        }

        omyhoriz = myhoriz;
        omyhorizoff = myhorizoff;
        omyz = myz;
        omyang = myang;

        getzrange(myx,myy,myz,psect,&cz,&hz,&fz,&lz,163L,CLIPMASK0);

        j = getflorzofslope(psect,myx,myy);

        if( (lz&49152) == 16384 && psectlotag == 1 && klabs(myz-j) > PHEIGHT+(16<<8) )
            psectlotag = 0;

        if( p->aim_mode == 0 && myonground && psectlotag != 2 && (sector[psect].floorstat&2) )
        {
                x = myx+(sintable[(myang+512)&2047]>>5);
                y = myy+(sintable[myang&2047]>>5);
                tempsect = psect;
                updatesector(x,y,&tempsect);
                if (tempsect >= 0)
                {
                     k = getflorzofslope(psect,x,y);
                     if (psect == tempsect)
                          myhorizoff += mulscale16(j-k,160);
                     else if (klabs(getflorzofslope(tempsect,x,y)-k) <= (4<<8))
                          myhorizoff += mulscale16(j-k,160);
                }
        }
        if (myhorizoff > 0) myhorizoff -= ((myhorizoff>>3)+1);
        else if (myhorizoff < 0) myhorizoff += (((-myhorizoff)>>3)+1);

        if(hz >= 0 && (hz&49152) == 49152)
        {
                hz &= (MAXSPRITES-1);
                if (sprite[hz].statnum == 1 && sprite[hz].extra >= 0)
                {
                    hz = 0;
                    cz = getceilzofslope(psect,myx,myy);
                }
        }

        if(lz >= 0 && (lz&49152) == 49152)
        {
                 j = lz&(MAXSPRITES-1);
                 if ((sprite[j].cstat&33) == 33)
                 {
                        psectlotag = 0;
                        spritebridge = 1;
                 }
                 if(badguy(&sprite[j]) && sprite[j].xrepeat > 24 && klabs(sprite[p->i].z-sprite[j].z) < (84<<8) )
                 {
                    j = getangle( sprite[j].x-myx,sprite[j].y-myy);
                    myxvel -= sintable[(j+512)&2047]<<4;
                    myyvel -= sintable[j&2047]<<4;
                }
        }

        if( sprite[p->i].extra <= 0 )
        {
                 if( psectlotag == 2 )
                 {
                            if(p->on_warping_sector == 0)
                            {
                                     if( klabs(myz-fz) > (PHEIGHT>>1))
                                             myz += 348;
                            }
                            clipmove(&myx,&myy,&myz,&mycursectnum,0,0,164L,(4L<<8),(4L<<8),CLIPMASK0);
                 }

                 updatesector(myx,myy,&mycursectnum);
                 pushmove(&myx,&myy,&myz,&mycursectnum,128L,(4L<<8),(20L<<8),CLIPMASK0);

                myhoriz = 100;
                myhorizoff = 0;

                 goto ENDFAKEPROCESSINPUT;
        }

        doubvel = TICSPERFRAME;

        if(p->on_crane >= 0) goto FAKEHORIZONLY;

        if(p->one_eighty_count < 0) myang += 128;

        i = 40;

        if( psectlotag == 2)
        {
                 myjumpingcounter = 0;

                 if ( sb_snum&1 )
                 {
                            if(myzvel > 0) myzvel = 0;
                            myzvel -= 348;
                            if(myzvel < -(256*6)) myzvel = -(256*6);
                 }
                 else if (sb_snum&(1<<1))
                 {
                            if(myzvel < 0) myzvel = 0;
                            myzvel += 348;
                            if(myzvel > (256*6)) myzvel = (256*6);
                 }
                 else
                 {
                    if(myzvel < 0)
                    {
                        myzvel += 256;
                        if(myzvel > 0)
                            myzvel = 0;
                    }
                    if(myzvel > 0)
                    {
                        myzvel -= 256;
                        if(myzvel < 0)
                            myzvel = 0;
                    }
                }

                if(myzvel > 2048) myzvel >>= 1;

                 myz += myzvel;

                 if(myz > (fz-(15<<8)) )
                            myz += ((fz-(15<<8))-myz)>>1;

                 if(myz < (cz+(4<<8)) )
                 {
                            myz = cz+(4<<8);
                            myzvel = 0;
                 }
        }

        else if(p->jetpack_on)
        {
                 myonground = 0;
                 myjumpingcounter = 0;
                 myhardlanding = 0;

                 if(p->jetpack_on < 11)
                            myz -= (p->jetpack_on<<7); //Goin up

                 if(shrunk) j = 512;
                 else j = 2048;

                 if (sb_snum&1)                            //A
                            myz -= j;
                 if (sb_snum&(1<<1))                       //Z
                            myz += j;

                 if(shrunk == 0 && ( psectlotag == 0 || psectlotag == 2 ) ) k = 32;
                 else k = 16;

                 if(myz > (fz-(k<<8)) )
                            myz += ((fz-(k<<8))-myz)>>1;
                 if(myz < (cz+(18<<8)) )
                            myz = cz+(18<<8);
        }
        else if( psectlotag != 2 )
        {
            if (psectlotag == 1 && p->spritebridge == 0)
            {
                 if(shrunk == 0) i = 34;
                 else i = 12;
            }
                 if(myz < (fz-(i<<8)) && (floorspace(psect)|ceilingspace(psect)) == 0 ) //falling
                 {
                            if( (sb_snum&3) == 0 && myonground && (sector[psect].floorstat&2) && myz >= (fz-(i<<8)-(16<<8) ) )
                                     myz = fz-(i<<8);
                            else
                            {
                                     myonground = 0;

                                     myzvel += (gc+80);

                                     if(myzvel >= (4096+2048)) myzvel = (4096+2048);
                            }
                 }

                 else
                 {
                            if(psectlotag != 1 && psectlotag != 2 && myonground == 0 && myzvel > (6144>>1))
                                 myhardlanding = myzvel>>10;
                            myonground = 1;

                            if(i==40)
                            {
                                     //Smooth on the ground

                                     k = ((fz-(i<<8))-myz)>>1;
                                     if( klabs(k) < 256 ) k = 0;
                                     myz += k; // ((fz-(i<<8))-myz)>>1;
                                     myzvel -= 768; // 412;
                                     if(myzvel < 0) myzvel = 0;
                            }
                            else if(myjumpingcounter == 0)
                            {
                                myz += ((fz-(i<<7))-myz)>>1; //Smooth on the water
                                if(p->on_warping_sector == 0 && myz > fz-(16<<8))
                                {
                                    myz = fz-(16<<8);
                                    myzvel >>= 1;
                                }
                            }

                            if( sb_snum&2 )
                                     myz += (2048+768);

                            if( (sb_snum&1) == 0 && myjumpingtoggle == 1)
                                     myjumpingtoggle = 0;

                            else if( (sb_snum&1) && myjumpingtoggle == 0 )
                            {
                                     if( myjumpingcounter == 0 )
                                             if( (fz-cz) > (56<<8) )
                                             {
                                                myjumpingcounter = 1;
                                                myjumpingtoggle = 1;
                                             }
                            }
                            if( myjumpingcounter && (sb_snum&1) == 0 )
                                myjumpingcounter = 0;
                 }

                 if(myjumpingcounter)
                 {
                            if( (sb_snum&1) == 0 && myjumpingtoggle == 1)
                                     myjumpingtoggle = 0;

                            if( myjumpingcounter < (1024+256) )
                            {
                                     if(psectlotag == 1 && myjumpingcounter > 768)
                                     {
                                             myjumpingcounter = 0;
                                             myzvel = -512;
                                     }
                                     else
                                     {
                                             myzvel -= (sintable[(2048-128+myjumpingcounter)&2047])/12;
                                             myjumpingcounter += 180;

                                             myonground = 0;
                                     }
                            }
                            else
                            {
                                     myjumpingcounter = 0;
                                     myzvel = 0;
                            }
                 }

                 myz += myzvel;

                 if(myz < (cz+(4<<8)) )
                 {
                            myjumpingcounter = 0;
                            if(myzvel < 0) myxvel = myyvel = 0;
                            myzvel = 128;
                            myz = cz+(4<<8);
                 }

        }

        if ( p->fist_incs ||
                     p->transporter_hold > 2 ||
                     myhardlanding ||
                     p->access_incs > 0 ||
                     p->knee_incs > 0 ||
                     (p->curr_weapon == TRIPBOMB_WEAPON &&
                      p->kickback_pic > 1 &&
                      p->kickback_pic < 4 ) )
        {
                 doubvel = 0;
                 myxvel = 0;
                 myyvel = 0;
        }
        else if ( syn->avel )          //p->ang += syncangvel * constant
        {                         //ENGINE calculates angvel for you
            int tempang;

            tempang = syn->avel<<1;

            if(psectlotag == 2)
                myang += (tempang-(tempang>>3))*ksgn(doubvel);
            else myang += (tempang)*ksgn(doubvel);
            myang &= 2047;
        }

        if ( myxvel || myyvel || syn->fvel || syn->svel )
        {
                 if(p->steroids_amount > 0 && p->steroids_amount < 400)
                     doubvel <<= 1;

                 myxvel += ((syn->fvel*doubvel)<<6);
                 myyvel += ((syn->svel*doubvel)<<6);

                 if( ( p->curr_weapon == KNEE_WEAPON && p->kickback_pic > 10 && myonground ) || ( myonground && (sb_snum&2) ) )
                 {
                            myxvel = mulscale16(myxvel,dukefriction-0x2000);
                            myyvel = mulscale16(myyvel,dukefriction-0x2000);
                 }
                 else
                 {
                    if(psectlotag == 2)
                    {
                        myxvel = mulscale16(myxvel,dukefriction-0x1400);
                        myyvel = mulscale16(myyvel,dukefriction-0x1400);
                    }
                    else
                    {
                        myxvel = mulscale16(myxvel,dukefriction);
                        myyvel = mulscale16(myyvel,dukefriction);
                    }
                 }

                 if( abs(myxvel) < 2048 && abs(myyvel) < 2048 )
                     myxvel = myyvel = 0;

                 if( shrunk )
                 {
                     myxvel =
                         mulscale16(myxvel,(dukefriction)-(dukefriction>>1)+(dukefriction>>2));
                     myyvel =
                         mulscale16(myyvel,(dukefriction)-(dukefriction>>1)+(dukefriction>>2));
                 }
        }

FAKEHORIZONLY:
        if(psectlotag == 1 || spritebridge == 1) i = (4L<<8); else i = (20L<<8);

        clipmove(&myx,&myy,&myz,&mycursectnum,myxvel,myyvel,164L,4L<<8,i,CLIPMASK0);
        pushmove(&myx,&myy,&myz,&mycursectnum,164L,4L<<8,4L<<8,CLIPMASK0);

        if( p->jetpack_on == 0 && psectlotag != 1 && psectlotag != 2 && shrunk)
            myz += 30<<8;

        if ((sb_snum&(1<<18)) || myhardlanding)
            myreturntocenter = 9;

        if (sb_snum&(1<<13))
        {
                myreturntocenter = 9;
                if (sb_snum&(1<<5)) myhoriz += 6;
                myhoriz += 6;
        }
        else if (sb_snum&(1<<14))
        {
                myreturntocenter = 9;
                if (sb_snum&(1<<5)) myhoriz -= 6;
                myhoriz -= 6;
        }
        else if (sb_snum&(1<<3))
        {
                if (sb_snum&(1<<5)) myhoriz += 6;
                myhoriz += 6;
        }
        else if (sb_snum&(1<<4))
        {
                if (sb_snum&(1<<5)) myhoriz -= 6;
                myhoriz -= 6;
        }

        if (myreturntocenter > 0)
            if ((sb_snum&(1<<13)) == 0 && (sb_snum&(1<<14)) == 0)
        {
             myreturntocenter--;
             myhoriz += 33-(myhoriz/3);
        }

        if(p->aim_mode)
            myhoriz += syn->horz/2;//>>1;
        else
        {
            if( myhoriz > 95 && myhoriz < 105) myhoriz = 100;
            if( myhorizoff > -5 && myhorizoff < 5) myhorizoff = 0;
        }

        if (myhardlanding > 0)
        {
            myhardlanding--;
            myhoriz -= (myhardlanding<<4);
        }

        if (myhoriz > 299) myhoriz = 299;
        else if (myhoriz < -99) myhoriz = -99;

        if(p->knee_incs > 0)
        {
            myhoriz -= 48;
            myreturntocenter = 9;
        }


ENDFAKEPROCESSINPUT:

        myxbak[fakemovefifoplc&(MOVEFIFOSIZ-1)] = myx;
        myybak[fakemovefifoplc&(MOVEFIFOSIZ-1)] = myy;
        myzbak[fakemovefifoplc&(MOVEFIFOSIZ-1)] = myz;
        myangbak[fakemovefifoplc&(MOVEFIFOSIZ-1)] = myang;
        myhorizbak[fakemovefifoplc&(MOVEFIFOSIZ-1)] = myhoriz;
        fakemovefifoplc++;

        sprite[p->i].cstat = backcstat;
}


char domovethings(void)
{
    short i, j;
    unsigned char ch;

    for(i=connecthead;i>=0;i=connectpoint2[i])
        if( sync[i].bits&(1<<17) )
    {
        multiflag = 2;
        multiwhat = (sync[i].bits>>18)&1;
        multipos = (unsigned) (sync[i].bits>>19)&15;
        multiwho = i;

        if( multiwhat )
        {
            saveplayer( multipos );
            multiflag = 0;

            if(multiwho != myconnectindex)
            {
                strcpy(fta_quotes[122],&ud.user_name[multiwho][0]);
                strcat(fta_quotes[122]," SAVED A MULTIPLAYER GAME");
                FTA(122,&ps[myconnectindex]);
            }
            else
            {
                strcpy(fta_quotes[122],"MULTIPLAYER GAME SAVED");
                FTA(122,&ps[myconnectindex]);
            }
            break;
        }
        else
        {
//            waitforeverybody();

            j = loadplayer( multipos );

            multiflag = 0;

            if(j == 0)
            {
                if(multiwho != myconnectindex)
                {
                    strcpy(fta_quotes[122],&ud.user_name[multiwho][0]);
                    strcat(fta_quotes[122]," LOADED A MULTIPLAYER GAME");
                    FTA(122,&ps[myconnectindex]);
                }
                else
                {
                    strcpy(fta_quotes[122],"MULTIPLAYER GAME LOADED");
                    FTA(122,&ps[myconnectindex]);
                }
                return 1;
            }
        }
    }

    ud.camerasprite = -1;
    lockclock += TICSPERFRAME;

    if(earthquaketime > 0) earthquaketime--;
    if(rtsplaying > 0) rtsplaying--;

    for(i=0;i<MAXUSERQUOTES;i++)
         if (user_quote_time[i])
         {
             user_quote_time[i]--;
             if (!user_quote_time[i]) pub = NUMPAGES;
         }
     if ((klabs(quotebotgoal-quotebot) <= 16) && (ud.screen_size <= 8))
         quotebot += ksgn(quotebotgoal-quotebot);
     else
         quotebot = quotebotgoal;

    if( show_shareware > 0 )
    {
        show_shareware--;
        if(show_shareware == 0)
        {
            pus = NUMPAGES;
            pub = NUMPAGES;
        }
    }

    everyothertime++;

    for(i=connecthead;i>=0;i=connectpoint2[i])
        copybufbyte(&inputfifo[movefifoplc&(MOVEFIFOSIZ-1)][i],&sync[i],sizeof(input));
    movefifoplc++;

    updateinterpolations();

    j = -1;
    for(i=connecthead;i>=0;i=connectpoint2[i])
     {
          if ((sync[i].bits&(1<<26)) == 0) { j = i; continue; }

          closedemowrite();

          if (i == myconnectindex) gameexit(" ");
          if (screenpeek == i)
          {
                screenpeek = connectpoint2[i];
                if (screenpeek < 0) screenpeek = connecthead;
          }

          if (i == connecthead) connecthead = connectpoint2[connecthead];
          else connectpoint2[j] = connectpoint2[i];

          numplayers--;
          ud.multimode--;

          if (numplayers < 2)
              sound(GENERIC_AMBIENCE17);

          pub = NUMPAGES;
          pus = NUMPAGES;
          vscrn();

          sprintf(buf,"%s is history!",ud.user_name[i]);

          quickkill(&ps[i]);
          deletesprite(ps[i].i);

          adduserquote(buf);

          if(j < 0 && networkmode == 0 )
              gameexit( " \nThe 'MASTER/First player' just quit the game.  All\nplayers are returned from the game. This only happens in 5-8\nplayer mode as a different network scheme is used.");
      }

      if ((numplayers >= 2) && ((movefifoplc&7) == 7))
      {
            ch = (unsigned char)(randomseed&255);
            for(i=connecthead;i>=0;i=connectpoint2[i])
                 ch += ((ps[i].posx+ps[i].posy+ps[i].posz+ps[i].ang+ps[i].horiz)&255);
            syncval[myconnectindex][syncvalhead[myconnectindex]&(MOVEFIFOSIZ-1)] = ch;
            syncvalhead[myconnectindex]++;
      }

    if(ud.recstat == 1) record();

    if( ud.pause_on == 0 )
    {
        global_random = TRAND;
        movedummyplayers();//ST 13
    }

    for(i=connecthead;i>=0;i=connectpoint2[i])
    {
        cheatkeys(i);

        if( ud.pause_on == 0 )
        {
            processinput(i);
            checksectors(i);
        }
    }

    if( ud.pause_on == 0 )
    {
        movefta();//ST 2
        moveweapons();          //ST 5 (must be last)
        movetransports();       //ST 9

        moveplayers();          //ST 10
        movefallers();          //ST 12
        moveexplosions();       //ST 4

        moveactors();           //ST 1
        moveeffectors();        //ST 3

        movestandables();       //ST 6
        doanimations();
        movefx();               //ST 11
    }

    fakedomovethingscorrect();

    if( (everyothertime&1) == 0)
    {
        animatewalls();
        movecyclers();
        pan3dsound();
    }


    return 0;
}


void doorders(void)
{
    setview(0,0,xdim-1,ydim-1);

    fadepal(0,0,0, 0,63,7);
    //ps[myconnectindex].palette = palette;
    setgamepalette(&ps[myconnectindex], palette, 1);    // JBF 20040308

    rotatesprite(0,0,65536L,0,ORDERING,0,0,2+8+16+64, 0,0,xdim-1,ydim-1);
    fadepal(0,0,0, 63,0,-7);

    userack();

    fadepal(0,0,0, 0,63,7);
    rotatesprite(0,0,65536L,0,ORDERING+1,0,0,2+8+16+64, 0,0,xdim-1,ydim-1);
    fadepal(0,0,0, 63,0,-7);

    userack();

    fadepal(0,0,0, 0,63,7);
    rotatesprite(0,0,65536L,0,ORDERING+2,0,0,2+8+16+64, 0,0,xdim-1,ydim-1);
    fadepal(0,0,0, 63,0,-7);

    userack();

    fadepal(0,0,0, 0,63,7);
    rotatesprite(0,0,65536L,0,ORDERING+3,0,0,2+8+16+64, 0,0,xdim-1,ydim-1);
    fadepal(0,0,0, 63,0,-7);

    userack();
}

void dobonus(char bonusonly)
{
    short t,gfx_offset;
    int i, y,xfragtotal,yfragtotal;
    short bonuscnt;
    char clockpad;
    char *lastmapname;
    int32 playerbest = -1;
    const int MAXTIME = 999*60*26 + 59*26;  // ~16.6 hours.
    char *yourtime = "Your Time:", *besttime = "Your Best Time:";
    UserInput uinfo;

    struct {
        int tmin, tmax;
        int pic;
        int x, y;
    }
    breathe[] = {
        {  0,  30,VICTORY1+1,176,59 },
        { 30,  60,VICTORY1+2,176,59 },
        { 60,  90,VICTORY1+1,176,59 },
        { 90, 120,0         ,176,59 }
    },
    bossmove[] = {
        {   0, 120,VICTORY1+3,86,59 },
        { 220, 260,VICTORY1+4,86,59 },
        { 260, 290,VICTORY1+5,86,59 },
        { 290, 320,VICTORY1+6,86,59 },
        { 320, 350,VICTORY1+7,86,59 },
        { 350, 380,VICTORY1+8,86,59 }
    };
    #define NUM_BONUS_MOVES(set) (int)(sizeof(set)/sizeof(set[0]))

    if (ud.volume_number == 0 && ud.last_level == 8 && boardfilename[0]) {
        lastmapname = Bstrrchr(boardfilename,'\\');
        if (!lastmapname) lastmapname = Bstrrchr(boardfilename,'/');
        if (!lastmapname) lastmapname = boardfilename;
    } else lastmapname = level_names[(ud.volume_number*11)+ud.last_level-1];

    bonuscnt = 0;

    fadepal(0,0,0, 0,64,7);
    setview(0,0,xdim-1,ydim-1);
    clearallviews(0L);
    nextpage();
    flushperms();

    FX_StopAllSounds();
    clearsoundlocks();
    FX_SetReverb(0L);

    if(bonusonly) goto FRAGBONUS;

    if(numplayers < 2 && ud.eog && ud.from_bonus == 0)
        switch(ud.volume_number)
    {
        case 0:
            if(ud.lockout == 0)
            {
                setgamepalette(&ps[myconnectindex], endingpal, 3);
                clearallviews(0L);
                rotatesprite(0,50<<16,65536L,0,VICTORY1,0,0,2+8+16+64,0,0,xdim-1,ydim-1);
                nextpage();
                //ps[myconnectindex].palette = endingpal;
                fadepal(0,0,0, 63,0,-1);

                uinfo.dir = dir_None;
                uinfo.button0 = uinfo.button1 = FALSE;
                KB_FlushKeyboardQueue();
                totalclock = 0;
                while( 1 )
                {
                    clearallviews(0L);
                    rotatesprite(0,50<<16,65536L,0,VICTORY1,0,0,2+8+16+64,0,0,xdim-1,ydim-1);

                    // boss
                    if( totalclock > 390 && totalclock < 780 )
                        for(t=0;t<NUM_BONUS_MOVES(bossmove);t++)
                            if( bossmove[t].pic && (totalclock%390) > bossmove[t].tmin && (totalclock%390) <= bossmove[t].tmax )
                    {
                        if(t==2 && bonuscnt == 1) { sound(SHOTGUN_FIRE);sound(SQUISHED); bonuscnt++; }
                        rotatesprite(bossmove[t].x<<16,bossmove[t].y<<16,65536L,0,bossmove[t].pic,0,0,2+8+16+64,0,0,xdim-1,ydim-1);
                    }

                    // Breathe
                    if( totalclock < 450 || totalclock >= 750 )
                    {
                        if(totalclock >= 750)
                        {
                            rotatesprite(86<<16,59<<16,65536L,0,VICTORY1+8,0,0,2+8+16+64,0,0,xdim-1,ydim-1);
                            if(totalclock >= 750 && bonuscnt == 2) { sound(DUKETALKTOBOSS); bonuscnt++; }
                        }
                        for(t=0;t<NUM_BONUS_MOVES(breathe);t++)
                            if( breathe[t].pic && (totalclock%120) > breathe[t].tmin && (totalclock%120) <= breathe[t].tmax )
                        {
                                if(t==1 && bonuscnt == 0)
                                {
                                    sound(BOSSTALKTODUKE);
                                    bonuscnt++;
                                }
                                rotatesprite(breathe[t].x<<16,breathe[t].y<<16,65536L,0,breathe[t].pic,0,0,2+8+16+64,0,0,xdim-1,ydim-1);
                        }
                    }

                    nextpage();
                    handleevents();
                    getpackets();
                    CONTROL_GetUserInput(&uinfo);
                    if( KB_KeyWaiting() || uinfo.button0 || uinfo.button1 ) {
                        CONTROL_ClearUserInput(&uinfo);
                        break;
                    }
                }
            }

            fadepal(0,0,0, 0,64,1);

            //ps[myconnectindex].palette = palette;
            setgamepalette(&ps[myconnectindex], palette, 3);

            rotatesprite(0,0,65536L,0,3292,0,0,2+8+16+64, 0,0,xdim-1,ydim-1);
            IFISSOFTMODE {
                fadepal(0,0,0, 63,0,-1);
            } else {
                nextpage();
            }

            userack();

            fadepal(0,0,0, 0,64,1);
            stopmusic();
            FX_StopAllSounds();
            clearsoundlocks();
            break;
        case 1:
            stopmusic();
            clearallviews(0L);
            nextpage();

            if(ud.lockout == 0)
            {
                playanm("cineov2.anm",1);
                KB_FlushKeyBoardQueue();
                clearallviews(0L);
                nextpage();
            }

            sound(PIPEBOMB_EXPLODE);

            fadepal(0,0,0, 0,64,1);
            setview(0,0,xdim-1,ydim-1);
            //ps[myconnectindex].palette = palette;
            setgamepalette(&ps[myconnectindex], palette, 3);    // JBF 20040308
            rotatesprite(0,0,65536L,0,3293,0,0,2+8+16+64, 0,0,xdim-1,ydim-1);
            IFISSOFTMODE {
                fadepal(0,0,0, 63,0,-1);
            } else {
                nextpage();
            }

            userack();

            IFISSOFTMODE {
                fadepal(0,0,0, 0,64,1);
            }

            break;

        case 3:

            setview(0,0,xdim-1,ydim-1);

            stopmusic();
            clearallviews(0L);
            nextpage();

            if(ud.lockout == 0)
            {
                KB_FlushKeyboardQueue();
                playanm("vol4e1.anm",8);
                clearallviews(0L);
                nextpage();
                playanm("vol4e2.anm",10);
                clearallviews(0L);
                nextpage();
                playanm("vol4e3.anm",11);
                clearallviews(0L);
                nextpage();
            }

            FX_StopAllSounds();
            clearsoundlocks();
            sound(ENDSEQVOL3SND4);
            KB_FlushKeyBoardQueue();

            //ps[myconnectindex].palette = palette;
            setgamepalette(&ps[myconnectindex], palette, 3);    // JBF 20040308
            if (!duke16live) IFISSOFTMODE palto(0,0,0,63);
            clearallviews(0L);
            menutext(160,60,0,0,"THANKS TO ALL OUR");
            menutext(160,60+16,0,0,"FANS FOR GIVING");
            menutext(160,60+16+16,0,0,"US BIG HEADS.");
            menutext(160,70+16+16+16,0,0,"LOOK FOR A DUKE NUKEM 3D");
            menutext(160,70+16+16+16+16,0,0,"SEQUEL SOON.");
            nextpage();

            fadepal(0,0,0, 63,0,-3);

            userack();

            fadepal(0,0,0, 0,64,3);

            clearallviews(0L);
            nextpage();

            playanm("DUKETEAM.ANM",4);

            userack();

            clearallviews(0L);
            nextpage();
            if (!duke16live) IFISSOFTMODE palto(0,0,0,63);

            FX_StopAllSounds();
            clearsoundlocks();
            KB_FlushKeyBoardQueue();

            break;

        case 2:

            stopmusic();
            clearallviews(0L);
            nextpage();
            if(ud.lockout == 0)
            {
                fadepal(0,0,0, 63,0,-1);
                playanm("cineov3.anm",2);
                KB_FlushKeyBoardQueue();
                ototalclock = totalclock+200;
                while(totalclock < ototalclock) { handleevents(); getpackets(); }
                clearallviews(0L);
                nextpage();

                FX_StopAllSounds();
                clearsoundlocks();
            }

            playanm("RADLOGO.ANM",3);

            if( ud.lockout == 0 && !KB_KeyWaiting() )
            {
                sound(ENDSEQVOL3SND5);
                while(issoundplaying(ENDSEQVOL3SND5, 0)) { handleevents(); getpackets(); }
                if(KB_KeyWaiting()) goto ENDANM;
                sound(ENDSEQVOL3SND6);
                while(issoundplaying(ENDSEQVOL3SND6, 0)) { handleevents(); getpackets(); }
                if(KB_KeyWaiting()) goto ENDANM;
                sound(ENDSEQVOL3SND7);
                while(issoundplaying(ENDSEQVOL3SND7, 0)) { handleevents(); getpackets(); }
                if(KB_KeyWaiting()) goto ENDANM;
                sound(ENDSEQVOL3SND8);
                while(issoundplaying(ENDSEQVOL3SND8, 0)) { handleevents(); getpackets(); }
                if(KB_KeyWaiting()) goto ENDANM;
                sound(ENDSEQVOL3SND9);
                while(issoundplaying(ENDSEQVOL3SND9, 0)) { handleevents(); getpackets(); }
            }

            KB_FlushKeyBoardQueue();
            uinfo.dir = dir_None;
            uinfo.button0 = uinfo.button1 = FALSE;
            totalclock = 0;
            do {
                handleevents();
                getpackets();
                CONTROL_GetUserInput(&uinfo);
                if (PLUTOPAK && totalclock >= 120) break;
            } while (!KB_KeyWaiting() && !uinfo.button0 && !uinfo.button1);
            CONTROL_ClearUserInput(&uinfo);

            ENDANM:

            if (!PLUTOPAK) {
                FX_StopAllSounds();
                clearsoundlocks();
                sound(ENDSEQVOL3SND4);

                clearallviews(0l);
                nextpage();

                playanm("DUKETEAM.ANM",4);

                userack();
            }

            FX_StopAllSounds();
            clearsoundlocks();

            KB_FlushKeyBoardQueue();

            clearallviews(0L);

            break;
    }

    FRAGBONUS:

    //ps[myconnectindex].palette = palette;
    setgamepalette(&ps[myconnectindex], palette, 3);    // JBF 20040308
    if (!duke16live) IFISSOFTMODE palto(0,0,0,63);   // JBF 20031228
    KB_FlushKeyboardQueue();
    uinfo.dir = dir_None;
    uinfo.button0 = uinfo.button1 = FALSE;
    totalclock = 0;
    bonuscnt = 0;

    stopmusic();
    FX_StopAllSounds();
    clearsoundlocks();

    if(playerswhenstarted > 1 && ud.coop != 1 )
    {
        if(!(MusicToggle == 0 || MusicDevice < 0))
            sound(BONUSMUSIC);

        rotatesprite(0,0,65536L,0,MENUSCREEN,16,0,2+8+16+64,0,0,xdim-1,ydim-1);
        rotatesprite(160<<16,34<<16,65536L,0,INGAMEDUKETHREEDEE,0,0,10,0,0,xdim-1,ydim-1);
        if (PLUTOPAK)   // JBF 20030804
            rotatesprite((260)<<16,36<<16,65536L,0,PLUTOPAKSPRITE+2,0,0,2+8,0,0,xdim-1,ydim-1);
        gametext(160,58+2,"MULTIPLAYER TOTALS",0,2+8+16);
        gametext(160,58+10,level_names[(ud.volume_number*11)+ud.last_level-1],0,2+8+16);

        gametext(160,165,"PRESS ANY KEY TO CONTINUE",0,2+8+16);


        t = 0;
        minitext(23,80,"   NAME                                           KILLS",8,2+8+16);
        for(i=0;i<playerswhenstarted;i++)
        {
            sprintf(buf,"%-4d",i+1);
            minitext(92+(i*23),80,buf,3,2+8+16);
        }

        for(i=0;i<playerswhenstarted;i++)
        {
            xfragtotal = 0;
            sprintf(buf,"%d",i+1);

            minitext(30,90+t,buf,0,2+8+16);
            minitext(38,90+t,ud.user_name[i],ps[i].palookup,2+8+16);

            for(y=0;y<playerswhenstarted;y++)
            {
                if(i == y)
                {
                    sprintf(buf,"%-4d",ps[y].fraggedself);
                    minitext(92+(y*23),90+t,buf,2,2+8+16);
                    xfragtotal -= ps[y].fraggedself;
                }
                else
                {
                    sprintf(buf,"%-4d",frags[i][y]);
                    minitext(92+(y*23),90+t,buf,0,2+8+16);
                    xfragtotal += frags[i][y];
                }

                if(myconnectindex == connecthead)
                {
                    sprintf(buf,"stats %d killed %d %d\n",i+1,y+1,frags[i][y]);
                    sendscore(buf);
                }
            }

            sprintf(buf,"%-4d",xfragtotal);
            minitext(101+(8*23),90+t,buf,2,2+8+16);

            t += 7;
        }

        for(y=0;y<playerswhenstarted;y++)
        {
            yfragtotal = 0;
            for(i=0;i<playerswhenstarted;i++)
            {
                if(i == y)
                    yfragtotal += ps[i].fraggedself;
                yfragtotal += frags[i][y];
            }
            sprintf(buf,"%-4d",yfragtotal);
            minitext(92+(y*23),96+(8*7),buf,2,2+8+16);
        }

        minitext(45,96+(8*7),"DEATHS",8,2+8+16);
        nextpage();

        fadepal(0,0,0, 63,0,-7);

        userack();

        if( KB_KeyPressed( sc_F12 ) )
        {
            char *tpl;
            if (NAM) tpl = "nam00000.tga";
            else tpl = "duke0000.tga";
            KB_ClearKeyDown( sc_F12 );
            screencapture(tpl,0);
        }

        if(bonusonly || ud.multimode > 1) return;

        fadepal(0,0,0, 0,64,7);
    }

    if(bonusonly || ud.multimode > 1) return;

    switch(ud.volume_number)
    {
        case 1:
            gfx_offset = 5;
            break;
        default:
            gfx_offset = 0;
            break;
    }

    clearallviews(0);
    rotatesprite(0,0,65536L,0,BONUSSCREEN+gfx_offset,0,0,2+8+16+64,0,0,xdim-1,ydim-1);

    menutext(160,20-6,0,0,lastmapname);
    menutext(160,36-6,0,0,"COMPLETED");

    gametext(160,192,"PRESS ANY KEY TO CONTINUE",16,2+8+16);

    if(!(MusicToggle == 0 || MusicDevice < 0))
        sound(BONUSMUSIC);

    nextpage();
    fadepal(0,0,0, 63,0,-1);
    bonuscnt = 0;
    totalclock = 0;

    playerbest = CONFIG_GetMapBestTime(level_file_names[ud.volume_number*11+ud.last_level-1]);
    if (ps[myconnectindex].player_par < playerbest || playerbest < 0) {
        CONFIG_SetMapBestTime(level_file_names[ud.volume_number*11+ud.last_level-1], ps[myconnectindex].player_par);
        if (playerbest >= 0) {
            yourtime = "New Best Time:";
            besttime = "Previous Best:";
        }
    }

    {
        int longesttime;

        longesttime = max(ps[myconnectindex].player_par, playerbest);
        longesttime = max(partime[ud.volume_number*11+ud.last_level-1], longesttime);
        longesttime = max(designertime[ud.volume_number*11+ud.last_level-1], longesttime);
        longesttime = min(MAXTIME, longesttime);

        for (clockpad=1, longesttime/=26*60; longesttime>9; longesttime/=10) clockpad++;
        clockpad = max(2, clockpad);
    }

    uinfo.dir = dir_None;
    uinfo.button0 = uinfo.button1 = FALSE;
    KB_FlushKeyboardQueue();
    while( 1 )
    {
        int yy = 0, zz;

        handleevents();
        CONTROL_GetUserInput(&uinfo);

        if(ps[myconnectindex].gm&MODE_EOL)
        {
            clearallviews(0);
            rotatesprite(0,0,65536L,0,BONUSSCREEN+gfx_offset,0,0,2+8+16+64,0,0,xdim-1,ydim-1);

            if( totalclock > (1000000000L) && totalclock < (1000000320L) )
            {
                switch( (totalclock>>4)%15 )
                {
                    case 0:
                        if(bonuscnt == 6)
                        {
                            bonuscnt++;
                            sound(SHOTGUN_COCK);
                            switch(rand()&3)
                            {
                                case 0:
                                    sound(BONUS_SPEECH1);
                                    break;
                                case 1:
                                    sound(BONUS_SPEECH2);
                                    break;
                                case 2:
                                    sound(BONUS_SPEECH3);
                                    break;
                                case 3:
                                    sound(BONUS_SPEECH4);
                                    break;
                            }
                        }
                        // fall through
                    case 1:
                    case 4:
                    case 5:
                        rotatesprite(199<<16,31<<16,65536L,0,BONUSSCREEN+3+gfx_offset,0,0,2+8+16+64,0,0,xdim-1,ydim-1);
                        break;
                    case 2:
                    case 3:
                       rotatesprite(199<<16,31<<16,65536L,0,BONUSSCREEN+4+gfx_offset,0,0,2+8+16+64,0,0,xdim-1,ydim-1);
                       break;
                }
            }
            else if( totalclock > (10240+120L) ) break;
            else
            {
                switch( (totalclock>>5)&3 )
                {
                    case 1:
                    case 3:
                        rotatesprite(199<<16,31<<16,65536L,0,BONUSSCREEN+1+gfx_offset,0,0,2+8+16+64,0,0,xdim-1,ydim-1);
                        break;
                    case 2:
                        rotatesprite(199<<16,31<<16,65536L,0,BONUSSCREEN+2+gfx_offset,0,0,2+8+16+64,0,0,xdim-1,ydim-1);
                        break;
                }
            }

            menutext(160,20-6,0,0,lastmapname);
            menutext(160,36-6,0,0,"COMPLETED");

            gametext(160,192,"PRESS ANY KEY TO CONTINUE",16,2+8+16);

            if( totalclock > (60*3) )
            {
                int ttime;

                yy = zz = 59;
                gametext(10,yy+9,yourtime,0,2+8+16); yy+=10;
                gametext(10,yy+9,"Par Time:",0,2+8+16); yy+=10;
                if (!NAM) { gametext(10,yy+9,"3D Realms' Time:",0,2+8+16); yy+=10; }
                gametext(10,yy+9,besttime,0,2+8+16); yy += 10;

                if(bonuscnt == 0)
                    bonuscnt++;

                yy = zz;
                if( totalclock > (60*4) )
                {
                    if(bonuscnt == 1)
                    {
                        bonuscnt++;
                        sound(PIPEBOMB_EXPLODE);
                    }

                    ttime = min(MAXTIME, ps[myconnectindex].player_par);
                    sprintf(buf,"%0*d:%02d",clockpad, ttime/(26*60), (ttime/26)%60);
                    gametext((320>>2)+71,yy+9,buf,0,2+8+16); yy+=10;

                    ttime = min(MAXTIME, partime[ud.volume_number*11+ud.last_level-1]);
                    sprintf(buf,"%0*d:%02d",clockpad, ttime/(26*60), (ttime/26)%60);
                    gametext((320>>2)+71,yy+9,buf,0,2+8+16); yy+=10;

                    if (!NAM) {
                        ttime = min(MAXTIME, designertime[ud.volume_number*11+ud.last_level-1]);
                        sprintf(buf,"%0*d:%02d",clockpad, ttime/(26*60), (ttime/26)%60);
                        gametext((320>>2)+71,yy+9,buf,0,2+8+16); yy+=10;
                    }

                    if (playerbest > 0) {
                        ttime = min(MAXTIME, playerbest);
                        sprintf(buf,"%0*d:%02d",clockpad, ttime/(26*60), (ttime/26)%60);
                    } else {
                        strcpy(buf,"None");
                    }
                    gametext((320>>2)+71,yy+9,buf,0,2+8+16); yy+=10;

                }
            }

            zz = yy += 5;
            if( totalclock > (60*6) )
            {
                gametext(10,yy+9,"Enemies Killed:",0,2+8+16); yy += 10;
                gametext(10,yy+9,"Enemies Left:",0,2+8+16); yy += 10;

                if(bonuscnt == 2)
                {
                    bonuscnt++;
                    sound(FLY_BY);
                }

                yy = zz;
                if( totalclock > (60*7) )
                {
                    if(bonuscnt == 3)
                    {
                        bonuscnt++;
                        sound(PIPEBOMB_EXPLODE);
                    }
                    sprintf(buf,"%-3d",ps[myconnectindex].actors_killed);
                    gametext((320>>2)+70,yy+9,buf,0,2+8+16); yy += 10;
                    if(ud.player_skill > 3 )
                    {
                        sprintf(buf,"N/A");
                        gametext((320>>2)+70,yy+9,buf,0,2+8+16); yy += 10;
                    }
                    else
                    {
                        if( (ps[myconnectindex].max_actors_killed-ps[myconnectindex].actors_killed) < 0 )
                            sprintf(buf,"%-3d",0);
                        else sprintf(buf,"%-3d",ps[myconnectindex].max_actors_killed-ps[myconnectindex].actors_killed);
                        gametext((320>>2)+70,yy+9,buf,0,2+8+16); yy += 10;
                    }
                }
            }

            zz = yy += 5;
            if( totalclock > (60*9) )
            {
                gametext(10,yy+9,"Secrets Found:",0,2+8+16); yy += 10;
                gametext(10,yy+9,"Secrets Missed:",0,2+8+16); yy += 10;
                if(bonuscnt == 4) bonuscnt++;

                yy = zz;
                if( totalclock > (60*10) )
                {
                    if(bonuscnt == 5)
                    {
                        bonuscnt++;
                        sound(PIPEBOMB_EXPLODE);
                    }
                    sprintf(buf,"%-3d",ps[myconnectindex].secret_rooms);
                    gametext((320>>2)+70,yy+9,buf,0,2+8+16); yy += 10;
                    if( ps[myconnectindex].secret_rooms > 0 )
                        sprintf(buf,"%-3d%%",(100*ps[myconnectindex].secret_rooms/ps[myconnectindex].max_secret_rooms));
                    sprintf(buf,"%-3d",ps[myconnectindex].max_secret_rooms-ps[myconnectindex].secret_rooms);
                    gametext((320>>2)+70,yy+9,buf,0,2+8+16); yy += 10;
                }
            }

            if(totalclock > 10240 && totalclock < 10240+10240)
                totalclock = 1024;

            if( ( KB_KeyWaiting() || uinfo.button0 || uinfo.button1 ) && totalclock > (60*2) )  // JBF 20030809
            {
                if( KB_KeyPressed( sc_F12 ) )
                {
                    char *tpl;
                    if (NAM) tpl = "nam00000.tga";
                    else tpl = "duke0000.tga";
                    KB_ClearKeyDown( sc_F12 );
                    screencapture(tpl,0);
                }

                if( totalclock < (60*13) )
                {
                    KB_FlushKeyboardQueue();
                    totalclock = (60*13);
                }
                else if( totalclock < (1000000000L))
                   totalclock = (1000000000L);
            }
        }
        else break;

        CONTROL_ClearUserInput(&uinfo);

        nextpage();
    }
}


void cameratext(short i)
{
    char flipbits;
    int x , y;

    if(!T1)
    {
        rotatesprite(24<<16,33<<16,65536L,0,CAMCORNER,0,0,2,windowx1,windowy1,windowx2,windowy2);
        rotatesprite((320-26)<<16,34<<16,65536L,0,CAMCORNER+1,0,0,2,windowx1,windowy1,windowx2,windowy2);
        rotatesprite(22<<16,163<<16,65536L,512,CAMCORNER+1,0,0,2+4,windowx1,windowy1,windowx2,windowy2);
        rotatesprite((310-10)<<16,163<<16,65536L,512,CAMCORNER+1,0,0,2,windowx1,windowy1,windowx2,windowy2);
        if(totalclock&16)
            rotatesprite(46<<16,32<<16,65536L,0,CAMLIGHT,0,0,2,windowx1,windowy1,windowx2,windowy2);
    }
    else
    {
        flipbits = (totalclock<<1)&48;
        for(x=0;x<394;x+=64)
            for(y=0;y<200;y+=64)
                rotatesprite(x<<16,y<<16,65536L,0,STATIC,0,0,2+flipbits,windowx1,windowy1,windowx2,windowy2);
    }
}

void vglass(int x,int y,short a,short wn,short n)
{
    int z, zincs;
    short sect;

    sect = wall[wn].nextsector;
    if(sect == -1) return;
    zincs = ( sector[sect].floorz-sector[sect].ceilingz ) / n;

    for(z = sector[sect].ceilingz;z < sector[sect].floorz; z += zincs )
        EGS(sect,x,y,z-(TRAND&8191),GLASSPIECES+(z&(TRAND%3)),-32,36,36,a+128-(TRAND&255),16+(TRAND&31),0,-1,5);
}

void lotsofglass(short i,short wallnum,short n)
{
     int j, xv, yv, z, x1, y1;
     short sect, a;

     sect = -1;

     if(wallnum < 0)
     {
        for(j=n-1; j >= 0 ;j--)
        {
            a = SA-256+(TRAND&511)+1024;
            EGS(SECT,SX,SY,SZ,GLASSPIECES+(j%3),-32,36,36,a,32+(TRAND&63),1024-(TRAND&1023),i,5);
        }
        return;
     }

     j = n+1;

     x1 = wall[wallnum].x;
     y1 = wall[wallnum].y;

     xv = wall[wall[wallnum].point2].x-x1;
     yv = wall[wall[wallnum].point2].y-y1;

     x1 -= ksgn(yv);
     y1 += ksgn(xv);

     xv /= j;
     yv /= j;

     for(j=n;j>0;j--)
         {
                  x1 += xv;
                  y1 += yv;

          updatesector(x1,y1,&sect);
          if(sect >= 0)
          {
              z = sector[sect].floorz-(TRAND&(klabs(sector[sect].ceilingz-sector[sect].floorz)));
              if( z < -(32<<8) || z > (32<<8) )
                  z = SZ-(32<<8)+(TRAND&((64<<8)-1));
              a = SA-1024;
              EGS(SECT,x1,y1,z,GLASSPIECES+(j%3),-32,36,36,a,32+(TRAND&63),-(TRAND&1023),i,5);
          }
         }
}

void spriteglass(short i,short n)
{
    int j, k, a, z;

    for(j=n;j>0;j--)
    {
        a = TRAND&2047;
        z = SZ-((TRAND&16)<<8);
        k = EGS(SECT,SX,SY,z,GLASSPIECES+(j%3),TRAND&15,36,36,a,32+(TRAND&63),-512-(TRAND&2047),i,5);
        sprite[k].pal = sprite[i].pal;
    }
}

void ceilingglass(short i,short sectnum,short n)
{
     int j, xv, yv, z, x1, y1;
     short a,s, startwall,endwall;

     startwall = sector[sectnum].wallptr;
     endwall = startwall+sector[sectnum].wallnum;

     for(s=startwall;s<(endwall-1);s++)
     {
         x1 = wall[s].x;
         y1 = wall[s].y;

         xv = (wall[s+1].x-x1)/(n+1);
         yv = (wall[s+1].y-y1)/(n+1);

         for(j=n;j>0;j--)
         {
              x1 += xv;
              y1 += yv;
              a = TRAND&2047;
              z = sector[sectnum].ceilingz+((TRAND&15)<<8);
              EGS(sectnum,x1,y1,z,GLASSPIECES+(j%3),-32,36,36,a,(TRAND&31),0,i,5);
          }
     }
}



void lotsofcolourglass(short i,short wallnum,short n)
{
     int j, xv, yv, z, x1, y1;
     short sect = -1, a, k;

     if(wallnum < 0)
     {
        for(j=n-1; j >= 0 ;j--)
        {
            a = TRAND&2047;
            k = EGS(SECT,SX,SY,SZ-(TRAND&(63<<8)),GLASSPIECES+(j%3),-32,36,36,a,32+(TRAND&63),1024-(TRAND&2047),i,5);
            sprite[k].pal = TRAND&15;
        }
        return;
     }

     j = n+1;
     x1 = wall[wallnum].x;
     y1 = wall[wallnum].y;

     xv = (wall[wall[wallnum].point2].x-wall[wallnum].x)/j;
     yv = (wall[wall[wallnum].point2].y-wall[wallnum].y)/j;

     for(j=n;j>0;j--)
         {
                  x1 += xv;
                  y1 += yv;

          updatesector(x1,y1,&sect);
          z = sector[sect].floorz-(TRAND&(klabs(sector[sect].ceilingz-sector[sect].floorz)));
          if( z < -(32<<8) || z > (32<<8) )
              z = SZ-(32<<8)+(TRAND&((64<<8)-1));
          a = SA-1024;
          k = EGS(SECT,x1,y1,z,GLASSPIECES+(j%3),-32,36,36,a,32+(TRAND&63),-(TRAND&2047),i,5);
          sprite[k].pal = TRAND&7;
         }
}

void userack(void)
{
    UserInput uinfo = { FALSE, FALSE, dir_None };

    KB_FlushKeyboardQueue();
    do {
        handleevents();
        getpackets();
        CONTROL_GetUserInput(&uinfo);
    } while ( !KB_KeyWaiting() && !uinfo.button0 && !uinfo.button1 );
    CONTROL_ClearUserInput(&uinfo);
}

void SetupGameButtons( void )
{
   CONTROL_DefineFlag(gamefunc_Move_Forward,false);
   CONTROL_DefineFlag(gamefunc_Move_Backward,false);
   CONTROL_DefineFlag(gamefunc_Turn_Left,false);
   CONTROL_DefineFlag(gamefunc_Turn_Right,false);
   CONTROL_DefineFlag(gamefunc_Strafe,false);
   CONTROL_DefineFlag(gamefunc_Fire,false);
   CONTROL_DefineFlag(gamefunc_Open,false);
   CONTROL_DefineFlag(gamefunc_Run,false);
   CONTROL_DefineFlag(gamefunc_AutoRun,false);
   CONTROL_DefineFlag(gamefunc_Jump,false);
   CONTROL_DefineFlag(gamefunc_Crouch,false);
   CONTROL_DefineFlag(gamefunc_Look_Up,false);
   CONTROL_DefineFlag(gamefunc_Look_Down,false);
   CONTROL_DefineFlag(gamefunc_Look_Left,false);
   CONTROL_DefineFlag(gamefunc_Look_Right,false);
   CONTROL_DefineFlag(gamefunc_Strafe_Left,false);
   CONTROL_DefineFlag(gamefunc_Strafe_Right,false);
   CONTROL_DefineFlag(gamefunc_Aim_Up,false);
   CONTROL_DefineFlag(gamefunc_Aim_Down,false);
   CONTROL_DefineFlag(gamefunc_Weapon_1,false);
   CONTROL_DefineFlag(gamefunc_Weapon_2,false);
   CONTROL_DefineFlag(gamefunc_Weapon_3,false);
   CONTROL_DefineFlag(gamefunc_Weapon_4,false);
   CONTROL_DefineFlag(gamefunc_Weapon_5,false);
   CONTROL_DefineFlag(gamefunc_Weapon_6,false);
   CONTROL_DefineFlag(gamefunc_Weapon_7,false);
   CONTROL_DefineFlag(gamefunc_Weapon_8,false);
   CONTROL_DefineFlag(gamefunc_Weapon_9,false);
   CONTROL_DefineFlag(gamefunc_Weapon_10,false);
   CONTROL_DefineFlag(gamefunc_Inventory,false);
   CONTROL_DefineFlag(gamefunc_Inventory_Left,false);
   CONTROL_DefineFlag(gamefunc_Inventory_Right,false);
   CONTROL_DefineFlag(gamefunc_Holo_Duke,false);
   CONTROL_DefineFlag(gamefunc_Jetpack,false);
   CONTROL_DefineFlag(gamefunc_NightVision,false);
   CONTROL_DefineFlag(gamefunc_MedKit,false);
   CONTROL_DefineFlag(gamefunc_TurnAround,false);
   CONTROL_DefineFlag(gamefunc_SendMessage,false);
   CONTROL_DefineFlag(gamefunc_Map,false);
   CONTROL_DefineFlag(gamefunc_Shrink_Screen,false);
   CONTROL_DefineFlag(gamefunc_Enlarge_Screen,false);
   CONTROL_DefineFlag(gamefunc_Center_View,false);
   CONTROL_DefineFlag(gamefunc_Holster_Weapon,false);
   CONTROL_DefineFlag(gamefunc_Show_Opponents_Weapon,false);
   CONTROL_DefineFlag(gamefunc_Map_Follow_Mode,false);
   CONTROL_DefineFlag(gamefunc_See_Coop_View,false);
   CONTROL_DefineFlag(gamefunc_Mouse_Aiming,false);
   CONTROL_DefineFlag(gamefunc_Toggle_Crosshair,false);
   CONTROL_DefineFlag(gamefunc_Steroids,false);
   CONTROL_DefineFlag(gamefunc_Quick_Kick,false);
   CONTROL_DefineFlag(gamefunc_Next_Weapon,false);
   CONTROL_DefineFlag(gamefunc_Previous_Weapon,false);
}

/*
===================
=
= GetTime
=
===================
*/

int GetTime(void)
   {
   return totalclock;
   }


/*
===================
=
= CenterCenter
=
===================
*/

void CenterCenter(void)
   {
   buildprintf("Center the joystick and press a button\n");
   }

/*
===================
=
= UpperLeft
=
===================
*/

void UpperLeft(void)
   {
   buildprintf("Move joystick to upper-left corner and press a button\n");
   }

/*
===================
=
= LowerRight
=
===================
*/

void LowerRight(void)
   {
   buildprintf("Move joystick to lower-right corner and press a button\n");
   }

/*
===================
=
= CenterThrottle
=
===================
*/

void CenterThrottle(void)
   {
   buildprintf("Center the throttle control and press a button\n");
   }

/*
===================
=
= CenterRudder
=
===================
*/

void CenterRudder(void)
{
   buildprintf("Center the rudder control and press a button\n");
}

// Rare Multiplayer, when dead, total screen screwup back again!
// E3l1 (Coop /w monsters) sprite list corrupt 50%
// Univbe exit, instead, default to screen buffer.
// Check all caches bounds and memory usages
// Fix enlarger weapon selections to perfection
// Need sounds.c
// Spawning a couple of sounds at the same time
// Check Weapon Switching
// FIRE and FIRE2
// Where should I flash the screen white???
// Jittery on subs in mp?
// Check accurate memory amounts!
// Why squish sound at hit space when dead?
// Falling Counter Not reset in mp
// Wierd small freezer
// Double freeze on player?, still firing
// Do Mouse Flip option
// Save mouse aiming
// Laser bounce off mirrors
// GEORGE:   Ten in text screen.
// Alien:
// Freeze: change
// Press space holding player
// Press space
// tank broke
// 2d mode fucked in fake mp mode
// 207
// Mail not rolling up on conveyers
// Fix all alien animations
// Do episode names in .CONS
// do syntak check for "{?????"
// Make commline parms set approiate multiplayer flags

// Check all breakables to see if they are exploding properly
// Fix freezing palette on Alien

// Do a demo make run overnite
// Fix Super Duck
// Slime Guies, use quickkick.

// Make Lasers from trip bombs reflect off mirrors
// Remember for lockout of sound swears
// Pass sender in packed, NOT
// Fatal sync give no message for TEN
// Hitting TEN BUTTON(OPTION) no TEN SCreen
// Check multioperateswitches for se 31,32
// Fix pal for ceilings (SE#18)
// case 31: sprites up one high
// E1l1 No Kill All troops in room, sleep time

// Fifo for message list

// Bloodsplat on conveyers

// Meclanical
// Increase sound
// Mouse Delay at death
// Wierd slowdown

// Footprints on stuff floating

// Ken, The inside function is called a lot in -1 sectors
// No loading Univbe message rewrite
// Expander must cycle with rest of weapons
// Duck SHOOT PIPEBOMB, red wall

// Get commit source from mark

/*
1. fix pipebomb bug
2. check george maps
4. Save/Restore check (MP and SP)
5. Check TEN
6. Get Commit fixed
8. Is mail slow?
9. Cacheing
10. Blue out "PLAY ON TEN" in MULTIPLAYER
11. Eight Player test
12. Postal.voc not found.
13. All Monsters explode in arcade,
    check SEENINE STRENGTH,
    Change 28<<8 back to 16<<8 in hitradius
    Compare 1.3d to 1.4
14. Check sounds/gfx for for parr lock
15. Player # Loaded a game
16. Replace Crane code 1.3d to 1.4
17. Fix Greenslime
18. Small Freeze sprite,below floor
19. Vesa message auto abort in mp?
20. Fucked Palette in my skip ahead in MP
21. Load in main menu
22. Rotated frag screen no game screen
23. Jibs sounds when killed other dukes
24. Ten code and /f4 mode
25. Fix All MP Glitches!!
26. Unrem Menues anim tenbn
27. buy groc,clothes,scanner
28. Why Double Defs in global and game, is so at work
29. Check that all .objs are erased
30. Check why 1.3ds gotweapon gamedef coop code no workie
31. Heavy mods to net code
32. Make sure all commline stuff works,
33. killed all waitfor???
34. 90k stack
35. double door probs
36: copy protection
* when you start a game the duke saying that is played when you choose a skill the sound is cut off.
* NEWBEASTJUMPING is not deleted at premap in multi-play
if(*c == '4') no work need objs ask ken, commit
{
movesperpacket = 4;
setpackettimeout(0x3fffffff,0x3fffffff);
}
remember, netcode load
*/
//  Ai Problem in god mode.
// Checkplayerhurtwall for forcefields bigforce
// Nuddie, posters. IMF
// Release commit.c to public?
// Document Save bug with mp
// Check moves per packet /f4 waitforeverybody over net?
// Kill IDF OBJ
// No shotguns under water @ tanker
// Unrem copyprotect
// Look for printf and puts
// Check con rewrites
// erase mmulti.c, or get newest objs
// Why nomonsters screwy in load menu in mp
// load last > 'y' == NOT
// Check xptr oos when dead rising to surface.
//    diaginal warping with shotguns
// Test white room.  Lasertripbomb arming crash
// The Bog
// Run Duke Out of windows
// Put Version number in con files
// Test diff. version playing together
// Reorganize dukecd
// Put out patch w/ two weeks testing
// Print draw3d
// Double Klick

/*
Duke Nukem V

Layout:

      Settings:
        Suburbs
          Duke inflitrating neighborhoods inf. by aliens
        Death Valley:
          Sorta like a western.  Bull-skulls half buried in the sand
          Military compound:  Aliens take over nuke-missle silo, duke
            must destroy.
          Abondend Aircraft field
        Vegas:
          Blast anything bright!  Alien lights camoflauged.
          Alien Drug factory. The Blue Liquid
        Mountainal Cave:
          Interior cave battles.
        Jungle:
          Trees, canopee, animals, a mysterious hole in the earth with
          gas seaping thru.
        Penetencury:
          Good use of spotlights:
        Mental ward:
          People whom have claimed to be slowly changing into an
          alien species

      Inventory:
        Wood,
        Metal,
        Torch,
        Rope,
        Plastique,
        Cloth,
        Wiring,
        Glue,
        Cigars,
        Food,
        Duck Tape,
        Nails,
        Piping,
        Petrol,
        Uranium,
        Gold,
        Prism,
        Power Cell,

        Hand spikes (Limited usage, they become dull)
        Oxygent     (Oxygen mixed with stimulant)


      Player Skills:
        R-Left,R-Right,Foward,Back
        Strafe, Jump, Double Flip Jump for distance
        Help, Escape
        Fire/Use
        Use Menu

    After a brief resbit, Duke decides to get back to work.

Cmdr:   "Duke, we've got a lot of scared people down there.
         Some reports even claim that people are already
         slowly changing into aliens."
Duke:   "No problem, my speciality is in croud control."
Cmdr:   "Croud control, my ass!  Remember that incident
         during the war?  You created nuthin' but death and
         destruction."
Duke:   "Not destruction, justice."
Cmdr:   "I'll take no responsibility for your actions.  Your on
         your own!  Behave your self, damnit!  You got that,
         soldger?"
Duke:   "I've always been on my own...   Face it, it's ass kickin' time,
         SIR!"
Cmdr:   "Get outta here...!"
        (Duke gives the Cmdr a hard stair, then cocks his weapon and
         walks out of the room)
Cmdr:   In a wisper: "Good luck, my friend."

        (Cut to a scene where aliens are injecting genetic material
         into an unconcious subject)

Programming:   ( the functions I need )
     Images: Polys
     Actors:
       Multi-Object sections for change (head,arms,legs,torsoe,all change)
       Facial expressions.  Pal lookup per poly?

     struct imagetype
        {
            int *itable; // AngX,AngY,AngZ,Xoff,Yoff,Zoff;
            int *idata;
            struct imagetype *prev, *next;
        }

*/


// Test frag screen name fuckup
// Test all xptrs
// Make Jibs stick to ceiling
// Save Game menu crash
// Cache len sum err
// Loading in main (MP), reset totalclock?
// White Room
// Sound hitch with repeat bits
// Rewrite saved menues so no crash
// Put a getpackets after loadplayer in menus
// Put "loading..." before waitfor in loadpla
// No ready2send = 0 for loading
// Test Joystick
// Ten
// Bog
// Test Blimp respawn
// move 1 in player???

/*
 * vim:ts=4:sw=4:
 */
