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
#include "mouse.h"
#include "animlib.h"
#include "osd.h"
#include <sys/stat.h>
#include <assert.h>


struct savehead {
    char name[19];
    int32 numplr,volnum,levnum,plrskl;
    char boardfn[BMAX_PATH];
};

extern short inputloc;
extern int recfilep;
//extern char vgacompatible;
short probey=0,lastprobey=0,last_menu,globalskillsound=-1;
short sh,onbar,deletespot;
short last_zero,last_fifty,last_threehundred = 0;
UserInput uinfo;

static char fileselect = 1, menunamecnt, menuname[256][64];

static CACHE1D_FIND_REC *finddirs=NULL, *findfiles=NULL, *finddirshigh=NULL, *findfileshigh=NULL;
static int numdirs=0, numfiles=0;
static int currentlist=0;

static int function, whichkey;
static int changesmade, newvidmode, curvidmode;
#define MAXVIDSETS 16
static struct vidset {
    unsigned char bpp;
    unsigned char fs;
} vidsets[MAXVIDSETS];
static int curvidset, newvidset, numvidsets;

static const char *mousebuttonnames[] = { "Left", "Right", "Middle", "Thumb", "Wheel Down", "Wheel Up" };


/* See funct.h: bumped whenever the menus act on input, read by playback(). */
unsigned int mnu_activity;

void cmenu(short cm)
{
    current_menu = cm;

    if( (cm >= 1000 && cm <= 1009) )
        return;

    if( cm == 0 )
        probey = last_zero;
    else if(cm == 50)
        probey = last_fifty;
    else if(cm >= 300 && cm < 400)
        probey = last_threehundred;
    else if(cm == 110)
        probey = 1;
    else probey = 0;
    lastprobey = -1;

    uinfo.dir = dir_None;
    uinfo.button0 = uinfo.button1 = FALSE;
}

void getangplayers(short snum)
{
    short i,a;

    for(i=connecthead;i>=0;i=connectpoint2[i])
    {
        if(i != snum)
        {
            a = ps[snum].ang+getangle(ps[i].posx-ps[snum].posx,ps[i].posy-ps[snum].posy);
            a = a-1024;
            rotatesprite(
                (320<<15) + (((sintable[(a+512)&2047])>>7)<<15),
                (320<<15) - (((sintable[a&2047])>>8)<<15),
                klabs(sintable[((a>>1)+768)&2047]<<2),0,APLAYER,0,ps[i].palookup,0,0,0,xdim-1,ydim-1);
        }
    }
}

void readsavenames(void)
{
    int bv, dummy;
    short i;
    char fn[13];
    int fil;

    strcpy(fn,"game_.sav");

    for (i=0;i<10;i++)
    {
        fn[4] = i+'0';
        ud.savegame[i][0] = 0;
        if ((fil = kopen4load(fn,0)) == -1) continue;
        do
        {
            if (kdfread(&bv,sizeof(int),1,fil) != 1) break;
            if (bv != BYTEVERSION) break;
            if (kdfread(&dummy,sizeof(int),1,fil) != 1) break;
            if (kdfread(&ud.savegame[i][0],19,1,fil) != 1) ud.savegame[i][0] = 0;
        } while(0);
        kclose(fil);
    }
}

int loadpheader(char spot,struct savehead *saveh)
{
    char fn[13];
    int fil;
    int bv;

    strcpy(fn, "game0.sav");
    fn[4] = spot+'0';

    if ((fil = kopen4load(fn,0)) == -1) return(-1);

    walock[TILE_LOADSHOT] = 255;

    if (kdfread(&bv,4,1,fil) != 1) goto corrupt;
    if(bv != BYTEVERSION) {
        FTA(114,&ps[myconnectindex]);
        kclose(fil);
        return 1;
    }

    if (kdfread(&saveh->numplr,sizeof(int32),1,fil) != 1) goto corrupt;

    if (kdfread(saveh->name,19,1,fil) != 1) goto corrupt;
    if (kdfread(&saveh->volnum,sizeof(int32),1,fil) != 1) goto corrupt;
    if (kdfread(&saveh->levnum,sizeof(int32),1,fil) != 1) goto corrupt;
    if (kdfread(&saveh->plrskl,sizeof(int32),1,fil) != 1) goto corrupt;
    if (kdfread(saveh->boardfn,BMAX_PATH,1,fil) != 1) goto corrupt;

    if (waloff[TILE_LOADSHOT] == 0) allocache((void **)&waloff[TILE_LOADSHOT],320*200,&walock[TILE_LOADSHOT]);
    tilesizx[TILE_LOADSHOT] = 200; tilesizy[TILE_LOADSHOT] = 320;
    if (kdfread((char *)waloff[TILE_LOADSHOT],320,200,fil) != 200) goto corrupt;
    kclose(fil);

    return(0);
corrupt:
    kclose(fil);
    return 1;
}


#ifdef __AMIGA__
#define OLDMAXTILES 9216
static int ptrbuf[OLDMAXTILES];
#endif
int loadplayer(signed char spot)
{
    short k;
    char fn[13];
    char mpfn[13];
    char *fnptr;
    int fil, bv, i, x;
    int32 nump;
#ifndef __AMIGA__
    int ptrbuf[MAXTILES];
#endif
    
    assert(MAXTILES > MAXANIMATES);
    
    strcpy(fn, "game0.sav");
    strcpy(mpfn, "gameA_00.sav");

    if(spot < 0)
    {
        multiflag = 1;
        multiwhat = 0;
        multipos = -spot-1;
        return -1;
    }

    if( multiflag == 2 && multiwho != myconnectindex )
    {
        fnptr = mpfn;
        mpfn[4] = spot + 'A';

        if(ud.multimode > 9)
        {
            mpfn[6] = (multiwho/10) + '0';
            mpfn[7] = (multiwho%10) + '0';
        }
        else mpfn[7] = multiwho + '0';
    }
    else
    {
        fnptr = fn;
        fn[4] = spot + '0';
    }

    if ((fil = kopen4load(fnptr,0)) == -1) return(-1);

    ready2send = 0;

    if (kdfread(&bv,4,1,fil) != 1) return -1;
    if(bv != BYTEVERSION)
    {
        FTA(114,&ps[myconnectindex]);
        kclose(fil);
        ototalclock = totalclock;
        ready2send = 1;
        return 1;
    }

    if (kdfread(&nump,sizeof(nump),1,fil) != 1) return -1;
    if(nump != numplayers)
    {
        kclose(fil);
        ototalclock = totalclock;
        ready2send = 1;
        FTA(124,&ps[myconnectindex]);
        return 1;
    }

    if(numplayers > 1)
    {
        pub = NUMPAGES;
        pus = NUMPAGES;
        vscrn();
        drawbackground();
        mnu_title("LOADING...");
        nextpage();
    }

    waitforeverybody();

    FX_StopAllSounds();
    clearsoundlocks();
    stopmusic();

    if(numplayers > 1) {
        if (kdfread(&buf,19,1,fil) != 1) goto corrupt;
    } else {
        if (kdfread(&ud.savegame[spot][0],19,1,fil) != 1) goto corrupt;
    }

    //     music_changed = (music_select != (ud.volume_number*11) + ud.level_number);

    if (kdfread(&ud.volume_number,sizeof(ud.volume_number),1,fil) != 1) goto corrupt;
    if (kdfread(&ud.level_number,sizeof(ud.level_number),1,fil) != 1) goto corrupt;
    if (kdfread(&ud.player_skill,sizeof(ud.player_skill),1,fil) != 1) goto corrupt;
    if (kdfread(&boardfilename[0],BMAX_PATH,1,fil) != 1) goto corrupt;

    ud.m_level_number = ud.level_number;
    ud.m_volume_number = ud.volume_number;
    ud.m_player_skill = ud.player_skill;

    //Fake read because lseek won't work with compression
    walock[TILE_LOADSHOT] = 1;
    if (waloff[TILE_LOADSHOT] == 0) allocache((void **)&waloff[TILE_LOADSHOT],320*200,&walock[TILE_LOADSHOT]);
    tilesizx[TILE_LOADSHOT] = 200; tilesizy[TILE_LOADSHOT] = 320;
    if (kdfread((char *)waloff[TILE_LOADSHOT],320,200,fil) != 200) goto corrupt;
    if (kdfread(&numwalls,2,1,fil) != 1) goto corrupt;
    if (kdfread(&wall[0],sizeof(walltype),MAXWALLS,fil) != MAXWALLS) goto corrupt;
    if (kdfread(&numsectors,2,1,fil) != 1) goto corrupt;
    if (kdfread(&sector[0],sizeof(sectortype),MAXSECTORS,fil) != MAXSECTORS) goto corrupt;
    if (kdfread(&sprite[0],sizeof(spritetype),MAXSPRITES,fil) != MAXSPRITES) goto corrupt;
#ifndef __AMIGA__
    if (kdfread(&spriteext[0],sizeof(spriteexttype),MAXSPRITES,fil) != MAXSPRITES) goto corrupt;
#endif
    if (kdfread(&headspritesect[0],2,MAXSECTORS+1,fil) != MAXSECTORS+1) goto corrupt;
    if (kdfread(&prevspritesect[0],2,MAXSPRITES,fil) != MAXSPRITES) goto corrupt;
    if (kdfread(&nextspritesect[0],2,MAXSPRITES,fil) != MAXSPRITES) goto corrupt;
    if (kdfread(&headspritestat[0],2,MAXSTATUS+1,fil) != MAXSTATUS+1) goto corrupt;
    if (kdfread(&prevspritestat[0],2,MAXSPRITES,fil) != MAXSPRITES) goto corrupt;
    if (kdfread(&nextspritestat[0],2,MAXSPRITES,fil) != MAXSPRITES) goto corrupt;
    if (kdfread(&numcyclers,sizeof(numcyclers),1,fil) != 1) goto corrupt;
    if (kdfread(&cyclers[0][0],12,MAXCYCLERS,fil) != MAXCYCLERS) goto corrupt;
    if (kdfread(ps,sizeof(ps),1,fil) != 1) goto corrupt;
    if (kdfread(po,sizeof(po),1,fil) != 1) goto corrupt;
    if (kdfread(&numanimwalls,sizeof(numanimwalls),1,fil) != 1) goto corrupt;
    if (kdfread(&animwall,sizeof(animwall),1,fil) != 1) goto corrupt;
    if (kdfread(&msx[0],sizeof(int),sizeof(msx)/sizeof(int),fil) != sizeof(msx)/sizeof(int)) goto corrupt;
    if (kdfread(&msy[0],sizeof(int),sizeof(msy)/sizeof(int),fil) != sizeof(msy)/sizeof(int)) goto corrupt;
    if (kdfread((short *)&spriteqloc,sizeof(short),1,fil) != 1) goto corrupt;
    if (kdfread((short *)&spriteqamount,sizeof(short),1,fil) != 1) goto corrupt;
    if (kdfread((short *)&spriteq[0],sizeof(short),spriteqamount,fil) != (unsigned)spriteqamount) goto corrupt;
    if (kdfread(&mirrorcnt,sizeof(short),1,fil) != 1) goto corrupt;
    if (kdfread(&mirrorwall[0],sizeof(short),64,fil) != 64) goto corrupt;
    if (kdfread(&mirrorsector[0],sizeof(short),64,fil) != 64) goto corrupt;
    if (kdfread(&show2dsector[0],sizeof(char),MAXSECTORS>>3,fil) != (MAXSECTORS>>3)) goto corrupt;
#ifdef __AMIGA__
    // save-game compatibility
    if (kdfread(&ptrbuf[0],sizeof(char),OLDMAXTILES,fil) != OLDMAXTILES) goto corrupt;
    memcpy(&actortype[0],&ptrbuf[0],MAXTILES);
#else
    if (kdfread(&actortype[0],sizeof(char),MAXTILES,fil) != MAXTILES) goto corrupt;
#endif

    if (kdfread(&numclouds,sizeof(numclouds),1,fil) != 1) goto corrupt;
    if (kdfread(&clouds[0],sizeof(short)<<7,1,fil) != 1) goto corrupt;
    if (kdfread(&cloudx[0],sizeof(short)<<7,1,fil) != 1) goto corrupt;
    if (kdfread(&cloudy[0],sizeof(short)<<7,1,fil) != 1) goto corrupt;

    if (kdfread(&script[0],4,MAXSCRIPTSIZE,fil) != MAXSCRIPTSIZE) goto corrupt;

#ifdef __AMIGA__
    // save-game compatibility
    if (kdfread(&ptrbuf[0],4,OLDMAXTILES,fil) != OLDMAXTILES) goto corrupt;
#else
    if (kdfread(&ptrbuf[0],4,MAXTILES,fil) != MAXTILES) goto corrupt;
#endif
    for(i=0;i<MAXTILES;i++)
        if(ptrbuf[i])
        {
            actorscrptr[i] = (int *)((intptr_t)&script[0] + ptrbuf[i]);
        }

    if (kdfread(&hittype[0],sizeof(struct weaponhit),MAXSPRITES,fil) != MAXSPRITES) goto corrupt;

    if (kdfread(&lockclock,sizeof(lockclock),1,fil) != 1) goto corrupt;
    if (kdfread(&pskybits,sizeof(pskybits),1,fil) != 1) goto corrupt;
    if (kdfread(&pskyoff[0],sizeof(pskyoff[0]),MAXPSKYTILES,fil) != MAXPSKYTILES) goto corrupt;

    if (kdfread(&animatecnt,sizeof(animatecnt),1,fil) != 1) goto corrupt;
    if (kdfread(&animatesect[0],2,MAXANIMATES,fil) != MAXANIMATES) goto corrupt;
    if (kdfread(&ptrbuf[0],4,MAXANIMATES,fil) != MAXANIMATES) goto corrupt;
    for(i = animatecnt-1;i>=0;i--) animateptr[i] = (int *)((intptr_t)&sector[0] + ptrbuf[i]);
    if (kdfread(&animategoal[0],4,MAXANIMATES,fil) != MAXANIMATES) goto corrupt;
    if (kdfread(&animatevel[0],4,MAXANIMATES,fil) != MAXANIMATES) goto corrupt;

    if (kdfread(&earthquaketime,sizeof(earthquaketime),1,fil) != 1) goto corrupt;
    if (kdfread(&ud.from_bonus,sizeof(ud.from_bonus),1,fil) != 1) goto corrupt;
    if (kdfread(&ud.secretlevel,sizeof(ud.secretlevel),1,fil) != 1) goto corrupt;
    if (kdfread(&ud.respawn_monsters,sizeof(ud.respawn_monsters),1,fil) != 1) goto corrupt;
    ud.m_respawn_monsters = ud.respawn_monsters;
    if (kdfread(&ud.respawn_items,sizeof(ud.respawn_items),1,fil) != 1) goto corrupt;
    ud.m_respawn_items = ud.respawn_items;
    if (kdfread(&ud.respawn_inventory,sizeof(ud.respawn_inventory),1,fil) != 1) goto corrupt;
    ud.m_respawn_inventory = ud.respawn_inventory;

    if (kdfread(&ud.god,sizeof(ud.god),1,fil) != 1) goto corrupt;
    if (kdfread(&ud.auto_run,sizeof(ud.auto_run),1,fil) != 1) goto corrupt;
    if (kdfread(&ud.crosshair,sizeof(ud.crosshair),1,fil) != 1) goto corrupt;
    if (kdfread(&ud.monsters_off,sizeof(ud.monsters_off),1,fil) != 1) goto corrupt;
    ud.m_monsters_off = ud.monsters_off;
    if (kdfread(&ud.last_level,sizeof(ud.last_level),1,fil) != 1) goto corrupt;
    if (kdfread(&ud.eog,sizeof(ud.eog),1,fil) != 1) goto corrupt;

    if (kdfread(&ud.coop,sizeof(ud.coop),1,fil) != 1) goto corrupt;
    ud.m_coop = ud.coop;
    if (kdfread(&ud.marker,sizeof(ud.marker),1,fil) != 1) goto corrupt;
    ud.m_marker = ud.marker;
    if (kdfread(&ud.ffire,sizeof(ud.ffire),1,fil) != 1) goto corrupt;
    ud.m_ffire = ud.ffire;

    if (kdfread(&camsprite,sizeof(camsprite),1,fil) != 1) goto corrupt;
    if (kdfread(&connecthead,sizeof(connecthead),1,fil) != 1) goto corrupt;
    if (kdfread(connectpoint2,sizeof(connectpoint2),1,fil) != 1) goto corrupt;
    if (kdfread(&numplayersprites,sizeof(numplayersprites),1,fil) != 1) goto corrupt;
    if (kdfread((short *)&frags[0][0],sizeof(frags),1,fil) != 1) goto corrupt;

    if (kdfread(&randomseed,sizeof(randomseed),1,fil) != 1) goto corrupt;
    if (kdfread(&global_random,sizeof(global_random),1,fil) != 1) goto corrupt;
    if (kdfread(&parallaxyscale,sizeof(parallaxyscale),1,fil) != 1) goto corrupt;

     kclose(fil);

     if(ps[myconnectindex].over_shoulder_on != 0)
     {
         cameradist = 0;
         cameraclock = 0;
         ps[myconnectindex].over_shoulder_on = 1;
     }

     screenpeek = myconnectindex;

     clearbufbyte(gotpic,sizeof(gotpic),0L);
     clearsoundlocks();
         cacheit();

     music_select = (ud.volume_number*11) + ud.level_number;
     playmusic(&music_fn[0][music_select][0]);

     ps[myconnectindex].gm = MODE_GAME;
         ud.recstat = 0;

     if(ps[myconnectindex].jetpack_on)
         spritesound(DUKE_JETPACK_IDLE,ps[myconnectindex].i);

     restorepalette = 1;
     setpal(&ps[myconnectindex]);
     vscrn();

     FX_SetReverb(0);

     if(ud.lockout == 0)
     {
         for(x=0;x<numanimwalls;x++)
             if( wall[animwall[x].wallnum].extra >= 0 )
                 wall[animwall[x].wallnum].picnum = wall[animwall[x].wallnum].extra;
     }
     else
     {
         for(x=0;x<numanimwalls;x++)
             switch(wall[animwall[x].wallnum].picnum)
         {
             case FEMPIC1:
                 wall[animwall[x].wallnum].picnum = BLANKSCREEN;
                 break;
             case FEMPIC2:
             case FEMPIC3:
                 wall[animwall[x].wallnum].picnum = SCREENBREAK6;
                 break;
         }
     }

     numinterpolations = 0;
     startofdynamicinterpolations = 0;

     k = headspritestat[3];
     while(k >= 0)
     {
        switch(sprite[k].lotag)
        {
            case 31:
                setinterpolation(&sector[sprite[k].sectnum].floorz);
                break;
            case 32:
                setinterpolation(&sector[sprite[k].sectnum].ceilingz);
                break;
            case 25:
                setinterpolation(&sector[sprite[k].sectnum].floorz);
                setinterpolation(&sector[sprite[k].sectnum].ceilingz);
                break;
            case 17:
                setinterpolation(&sector[sprite[k].sectnum].floorz);
                setinterpolation(&sector[sprite[k].sectnum].ceilingz);
                break;
            case 0:
            case 5:
            case 6:
            case 11:
            case 14:
            case 15:
            case 16:
            case 26:
            case 30:
                setsectinterpolate(k);
                break;
        }

        k = nextspritestat[k];
     }

     for(i=numinterpolations-1;i>=0;i--) bakipos[i] = *curipos[i];
     for(i = animatecnt-1;i>=0;i--)
         setinterpolation(animateptr[i]);

     show_shareware = 0;
     everyothertime = 0;

     clearbufbyte(playerquitflag,MAXPLAYERS,0x01010101);

     resetmys();

     ready2send = 1;

     flushpackets();
     clearfifo();
     waitforeverybody();

     resettimevars();

     return(0);
corrupt:
     Bsprintf(buf,"Save game file \"%s\" is corrupt.",fnptr);
     gameexit(buf);
     return -1;
}

int saveplayer(signed char spot)
{
    int i;
    char fn[13];
    char mpfn[13];
    char *fnptr;
    FILE *fil;
    int bv = BYTEVERSION;
#ifndef __AMIGA__
    int ptrbuf[MAXTILES];
#endif

    assert(MAXTILES > MAXANIMATES);
    
    strcpy(fn, "game0.sav");
    strcpy(mpfn, "gameA_00.sav");

    if(spot < 0)
    {
        multiflag = 1;
        multiwhat = 1;
        multipos = -spot-1;
        return -1;
    }

    waitforeverybody();

    if( multiflag == 2 && multiwho != myconnectindex )
    {
        fnptr = mpfn;
        mpfn[4] = spot + 'A';

        if(ud.multimode > 9)
        {
            mpfn[6] = (multiwho/10) + '0';
            mpfn[7] = multiwho + '0';
        }
        else mpfn[7] = multiwho + '0';
    }
    else
    {
        fnptr = fn;
        fn[4] = spot + '0';
    }

    if ((fil = fopen(fnptr,"wb")) == 0) return(-1);

    ready2send = 0;

    dfwrite(&bv,4,1,fil);
    dfwrite(&ud.multimode,sizeof(ud.multimode),1,fil);

    dfwrite(&ud.savegame[spot][0],19,1,fil);
    dfwrite(&ud.volume_number,sizeof(ud.volume_number),1,fil);
    dfwrite(&ud.level_number,sizeof(ud.level_number),1,fil);
    dfwrite(&ud.player_skill,sizeof(ud.player_skill),1,fil);
    dfwrite(&boardfilename[0],BMAX_PATH,1,fil);

    if (!waloff[TILE_SAVESHOT]) {
        walock[TILE_SAVESHOT] = 254;
        allocache((void **)&waloff[TILE_SAVESHOT],200*320,&walock[TILE_SAVESHOT]);
        clearbuf((void*)waloff[TILE_SAVESHOT],(200*320)/4,0);
        walock[TILE_SAVESHOT] = 1;
    }
    dfwrite((char *)waloff[TILE_SAVESHOT],320,200,fil);

    dfwrite(&numwalls,2,1,fil);
    dfwrite(&wall[0],sizeof(walltype),MAXWALLS,fil);
    dfwrite(&numsectors,2,1,fil);
    dfwrite(&sector[0],sizeof(sectortype),MAXSECTORS,fil);
    dfwrite(&sprite[0],sizeof(spritetype),MAXSPRITES,fil);
#ifndef __AMIGA__
    dfwrite(&spriteext[0],sizeof(spriteexttype),MAXSPRITES,fil);
#endif
    dfwrite(&headspritesect[0],2,MAXSECTORS+1,fil);
    dfwrite(&prevspritesect[0],2,MAXSPRITES,fil);
    dfwrite(&nextspritesect[0],2,MAXSPRITES,fil);
    dfwrite(&headspritestat[0],2,MAXSTATUS+1,fil);
    dfwrite(&prevspritestat[0],2,MAXSPRITES,fil);
    dfwrite(&nextspritestat[0],2,MAXSPRITES,fil);
    dfwrite(&numcyclers,sizeof(numcyclers),1,fil);
    dfwrite(&cyclers[0][0],12,MAXCYCLERS,fil);
    dfwrite(ps,sizeof(ps),1,fil);
    dfwrite(po,sizeof(po),1,fil);
    dfwrite(&numanimwalls,sizeof(numanimwalls),1,fil);
    dfwrite(&animwall,sizeof(animwall),1,fil);
    dfwrite(&msx[0],sizeof(int),sizeof(msx)/sizeof(int),fil);
    dfwrite(&msy[0],sizeof(int),sizeof(msy)/sizeof(int),fil);
    dfwrite(&spriteqloc,sizeof(short),1,fil);
    dfwrite(&spriteqamount,sizeof(short),1,fil);
    dfwrite(&spriteq[0],sizeof(short),spriteqamount,fil);
    dfwrite(&mirrorcnt,sizeof(short),1,fil);
    dfwrite(&mirrorwall[0],sizeof(short),64,fil);
    dfwrite(&mirrorsector[0],sizeof(short),64,fil);
    dfwrite(&show2dsector[0],sizeof(char),MAXSECTORS>>3,fil);
#ifdef __AMIGA__
    // save-game compatibility
    memset(&ptrbuf[0],0,sizeof(ptrbuf));
    memcpy(&ptrbuf[0],&actortype[0],MAXTILES);
    dfwrite(&ptrbuf[0],sizeof(char),OLDMAXTILES,fil);
#else
    dfwrite(&actortype[0],sizeof(char),MAXTILES,fil);
#endif

    dfwrite(&numclouds,sizeof(numclouds),1,fil);
    dfwrite(&clouds[0],sizeof(short)<<7,1,fil);
    dfwrite(&cloudx[0],sizeof(short)<<7,1,fil);
    dfwrite(&cloudy[0],sizeof(short)<<7,1,fil);

    dfwrite(&script[0],4,MAXSCRIPTSIZE,fil);

    memset(ptrbuf, 0, sizeof(ptrbuf));
    for(i=0;i<MAXTILES;i++)
        if(actorscrptr[i])
        {
            ptrbuf[i] = (int)((intptr_t)actorscrptr[i] - (intptr_t)&script[0]);
        }
#ifdef __AMIGA__
    // save-game compatibility
    dfwrite(&ptrbuf[0],4,OLDMAXTILES,fil);
#else
    dfwrite(&ptrbuf[0],4,MAXTILES,fil);
#endif

    dfwrite(&hittype[0],sizeof(struct weaponhit),MAXSPRITES,fil);

    dfwrite(&lockclock,sizeof(lockclock),1,fil);
    dfwrite(&pskybits,sizeof(pskybits),1,fil);
    dfwrite(&pskyoff[0],sizeof(pskyoff[0]),MAXPSKYTILES,fil);
    dfwrite(&animatecnt,sizeof(animatecnt),1,fil);
    dfwrite(&animatesect[0],2,MAXANIMATES,fil);
    for(i = animatecnt-1;i>=0;i--) ptrbuf[i] = (int)((intptr_t)animateptr[i] - (intptr_t)&sector[0]);
    dfwrite(&ptrbuf[0],4,MAXANIMATES,fil);
    dfwrite(&animategoal[0],4,MAXANIMATES,fil);
    dfwrite(&animatevel[0],4,MAXANIMATES,fil);

    dfwrite(&earthquaketime,sizeof(earthquaketime),1,fil);
    dfwrite(&ud.from_bonus,sizeof(ud.from_bonus),1,fil);
    dfwrite(&ud.secretlevel,sizeof(ud.secretlevel),1,fil);
    dfwrite(&ud.respawn_monsters,sizeof(ud.respawn_monsters),1,fil);
    dfwrite(&ud.respawn_items,sizeof(ud.respawn_items),1,fil);
    dfwrite(&ud.respawn_inventory,sizeof(ud.respawn_inventory),1,fil);
    dfwrite(&ud.god,sizeof(ud.god),1,fil);
    dfwrite(&ud.auto_run,sizeof(ud.auto_run),1,fil);
    dfwrite(&ud.crosshair,sizeof(ud.crosshair),1,fil);
    dfwrite(&ud.monsters_off,sizeof(ud.monsters_off),1,fil);
    dfwrite(&ud.last_level,sizeof(ud.last_level),1,fil);
    dfwrite(&ud.eog,sizeof(ud.eog),1,fil);
    dfwrite(&ud.coop,sizeof(ud.coop),1,fil);
    dfwrite(&ud.marker,sizeof(ud.marker),1,fil);
    dfwrite(&ud.ffire,sizeof(ud.ffire),1,fil);
    dfwrite(&camsprite,sizeof(camsprite),1,fil);
    dfwrite(&connecthead,sizeof(connecthead),1,fil);
    dfwrite(connectpoint2,sizeof(connectpoint2),1,fil);
    dfwrite(&numplayersprites,sizeof(numplayersprites),1,fil);
    dfwrite((short *)&frags[0][0],sizeof(frags),1,fil);

    dfwrite(&randomseed,sizeof(randomseed),1,fil);
    dfwrite(&global_random,sizeof(global_random),1,fil);
    dfwrite(&parallaxyscale,sizeof(parallaxyscale),1,fil);

    fclose(fil);

    if(ud.multimode < 2)
    {
    strcpy(fta_quotes[122],"GAME SAVED");
    FTA(122,&ps[myconnectindex]);
    }

    ready2send = 1;

    waitforeverybody();

    ototalclock = totalclock;

    return(0);
}

void onvideomodechange(void)
{
    unsigned char *pal;

    if (ScreenBPP > 8) {
        if (ps[screenpeek].palette == palette ||
            ps[screenpeek].palette == waterpal ||
            ps[screenpeek].palette == slimepal)
            pal = palette;
        else
            pal = ps[screenpeek].palette;
    } else {
        pal = ps[screenpeek].palette;
    }

    setbrightness(ud.brightness>>2, pal, 0);
    restorepalette = 1;

    vscrn();
}

static int probe_(int type,int x,int y,int i,int n,const int *keys)
{
    short centre;

    if( x == (320>>1) )
        centre = 320>>2;
    else centre = 0;

    if (uinfo.dir == dir_North)
    {
        sound(KICK_HIT);
        probey--;
        if(probey < 0) probey = n-1;
    }
    else if (uinfo.dir == dir_South)
    {
        sound(KICK_HIT);
        probey++;
    }

    if(probey >= n)
        probey = 0;

    if (x|y) {
        if(centre)
        {
            rotatesprite(((320>>1)+(centre>>1)+70)<<16,(y+(probey*i)-4)<<16,65536L>>type,0,SPINNINGNUKEICON+6-((6+(totalclock>>3))%7),sh,0,10,0,0,xdim-1,ydim-1);
            rotatesprite(((320>>1)-(centre>>1)-70)<<16,(y+(probey*i)-4)<<16,65536L>>type,0,SPINNINGNUKEICON+((totalclock>>3)%7),sh,0,10,0,0,xdim-1,ydim-1);
        }
        else
            rotatesprite((x<<16)-((tilesizx[BIGFNTCURSOR]-4)<<(16-type)),(y+(probey*i)-(4>>type))<<16,65536L>>type,0,SPINNINGNUKEICON+(((totalclock>>3))%7),sh,0,10,0,0,xdim-1,ydim-1);
    }

    if (uinfo.button0)
    {
        if(current_menu != 110)
            sound(PISTOL_BODYHIT);
        KB_ClearKeyDown(sc_Space);
        KB_ClearKeyDown(sc_Enter);
        KB_ClearKeyDown(sc_kpad_Enter);
        return(probey);
    }
    else if(uinfo.button1)
    {
        onbar = 0;
        sound(EXITMENUSOUND);
        KB_ClearKeyDown(sc_Escape);
        return(-1);
    }
    else
    {
        if (onbar && uinfo.dir == dir_West)
            return(probey);
        else if (onbar && uinfo.dir == dir_East)
            return(probey);
        else
        {
            if (keys)
            {
                // 'keys' points to a 0-terminated list of scan codes in sequence
                // to be mapped to probey values.
                for (int k = 0; keys[k]; k++)
                {
                    if (KB_KeyPressed(keys[k])) {
                        KB_ClearKeyDown(keys[k]);
                        probey = k;
                        mnu_activity++;	/* see menus() */
                        sound(PISTOL_BODYHIT);
                        break;
                    }
                }
            }
            return(-probey-2);
        }
    }
}
int probe(int x,int y,int i,int n) { return probe_(0,x,y,i,n,NULL); }
int probekeys(int x,int y,int i,int n,const int *keys) { return probe_(0,x,y,i,n,keys); }
int probesm(int x,int y,int i,int n) { return probe_(1,x,y,i,n,NULL); }

int menutext(int x,int y,short s,short p,const char *t)
{
    short i, ac, centre;

    y -= 12;

    i = centre = 0;

    if( x == (320>>1) )
    {
        while( *(t+i) )
        {
            if(*(t+i) == ' ')
            {
                centre += 5;
                i++;
                continue;
            }
            ac = 0;
            if(*(t+i) >= '0' && *(t+i) <= '9')
                ac = *(t+i) - '0' + BIGALPHANUM-10;
            else if(*(t+i) >= 'a' && *(t+i) <= 'z')
                ac = toupper(*(t+i)) - 'A' + BIGALPHANUM;
            else if(*(t+i) >= 'A' && *(t+i) <= 'Z')
                ac = *(t+i) - 'A' + BIGALPHANUM;
            else switch(*(t+i))
            {
                case '-':
                    ac = BIGALPHANUM-11;
                    break;
                case '.':
                    ac = BIGPERIOD;
                    break;
                case '\'':
                    ac = BIGAPPOS;
                    break;
                case ',':
                    ac = BIGCOMMA;
                    break;
                case '!':
                    ac = BIGX;
                    break;
                case '?':
                    ac = BIGQ;
                    break;
                case ';':
                    ac = BIGSEMI;
                    break;
                case ':':
                    ac = BIGSEMI;
                    break;
                default:
                    centre += 5;
                    i++;
                    continue;
            }

            centre += tilesizx[ac]-1;
            i++;
        }
    }

    if(centre)
        x = (320-centre-10)>>1;

    while(*t)
    {
        if(*t == ' ') {x+=5;t++;continue;}
        ac = 0;
        if(*t >= '0' && *t <= '9')
            ac = *t - '0' + BIGALPHANUM-10;
        else if(*t >= 'a' && *t <= 'z')
            ac = toupper(*t) - 'A' + BIGALPHANUM;
        else if(*t >= 'A' && *t <= 'Z')
            ac = *t - 'A' + BIGALPHANUM;
        else switch(*t)
        {
            case '-':
                ac = BIGALPHANUM-11;
                break;
            case '.':
                ac = BIGPERIOD;
                break;
            case ',':
                ac = BIGCOMMA;
                break;
            case '!':
                ac = BIGX;
                break;
            case '\'':
                ac = BIGAPPOS;
                break;
            case '?':
                ac = BIGQ;
                break;
            case ';':
                ac = BIGSEMI;
                break;
            case ':':
                ac = BIGCOLIN;
                break;
            default:
                x += 5;
                t++;
                continue;
        }

        rotatesprite(x<<16,y<<16,65536L,0,ac,s,p,10+16,0,0,xdim-1,ydim-1);

        x += tilesizx[ac];
        t++;
    }
    return (x);
}

int menutextc(int x,int y,short s,short p,const char *t)
{
    short i, ac, centre;

    s += 8;
    y -= 12;

    i = centre = 0;

//    if( x == (320>>1) )
    {
        while( *(t+i) )
        {
            if(*(t+i) == ' ')
            {
                centre += 5;
                i++;
                continue;
            }
            ac = 0;
            if(*(t+i) >= '0' && *(t+i) <= '9')
                ac = *(t+i) - '0' + BIGALPHANUM+26+26;
            if(*(t+i) >= 'a' && *(t+i) <= 'z')
                ac = *(t+i) - 'a' + BIGALPHANUM+26;
            if(*(t+i) >= 'A' && *(t+i) <= 'Z')
                ac = *(t+i) - 'A' + BIGALPHANUM;

            else switch(*t)
            {
                case '-':
                    ac = BIGALPHANUM-11;
                    break;
                case '.':
                    ac = BIGPERIOD;
                    break;
                case ',':
                    ac = BIGCOMMA;
                    break;
                case '!':
                    ac = BIGX;
                    break;
                case '?':
                    ac = BIGQ;
                    break;
                case ';':
                    ac = BIGSEMI;
                    break;
                case ':':
                    ac = BIGCOLIN;
                    break;
            }

            centre += tilesizx[ac]-1;
            i++;
        }
    }

    x -= centre>>1;

    while(*t)
    {
        if(*t == ' ') {x+=5;t++;continue;}
        ac = 0;
        if(*t >= '0' && *t <= '9')
            ac = *t - '0' + BIGALPHANUM+26+26;
        if(*t >= 'a' && *t <= 'z')
            ac = *t - 'a' + BIGALPHANUM+26;
        if(*t >= 'A' && *t <= 'Z')
            ac = *t - 'A' + BIGALPHANUM;
        switch(*t)
        {
            case '-':
                ac = BIGALPHANUM-11;
                break;
            case '.':
                ac = BIGPERIOD;
                break;
            case ',':
                ac = BIGCOMMA;
                break;
            case '!':
                ac = BIGX;
                break;
            case '?':
                ac = BIGQ;
                break;
            case ';':
                ac = BIGSEMI;
                break;
            case ':':
                ac = BIGCOLIN;
                break;
        }

        rotatesprite(x<<16,y<<16,65536L,0,ac,s,p,10+16,0,0,xdim-1,ydim-1);

        x += tilesizx[ac];
        t++;
    }
    return (x);
}


static char bar_nodraw;		/* see the note further down in bar_() */

/*
 * GAME OPTIONS is table-driven: each case does its action and then draws its
 * VALUE, and the label is drawn after the switch. To re-lay it out without
 * rewriting sixteen cases, the value call records instead of drawing when the
 * new layer is live, and the label call emits the whole row.
 */
static const char *mnu_v;
static int mnu_vdim, mnu_vslider, mnu_vval, mnu_vmax;

static void mnu_val(int d, int yy, const char *t, int shade, int pal)
{
	(void)d; (void)yy; (void)pal;
	mnu_v = t; mnu_vdim = (shade != 0);
}

static void bar_(int type, int x,int y,short *p,short dainc,char damodify,short s, short pa)
{
    short xloc;
    char rev;

    if(dainc < 0) { dainc = -dainc; rev = 1; }
    else rev = 0;
    y-=2;

    if(damodify)
    {
        if(rev == 0)
        {
            if (uinfo.dir == dir_West)
            {
                *p -= dainc;
                if(*p < 0)
                    *p = 0;
                sound(KICK_HIT);
            }
            else if (uinfo.dir == dir_East)
            {
                *p += dainc;
                if(*p > 63)
                    *p = 63;
                sound(KICK_HIT);
            }
        }
        else
        {
            if (uinfo.dir == dir_West)
            {
                *p += dainc;
                if(*p > 64)
                    *p = 64;
                sound(KICK_HIT);
            }
            else if (uinfo.dir == dir_East)
            {
                *p -= dainc;
                if(*p < 0)
                    *p = 0;
                sound(KICK_HIT);
            }
        }
    }

    xloc = *p;

    /* The new menu layer draws the slider itself (mnu_slider); bar_ is kept
       purely for the input semantics above, which are subtle enough -- the
       reverse flag, the clamp, the click -- that reimplementing them would be
       the wrong kind of thrift. */
    if (bar_nodraw) return;

    rotatesprite( (x<<16)+(22<<(16-type)),(y<<16)-(3<<(16-type)),65536L>>type,0,SLIDEBAR,s,pa,10,0,0,xdim-1,ydim-1);
    if(rev == 0)
        rotatesprite( (x<<16)+((xloc+1)<<(16-type)),(y<<16)+(1<<(16-type)),65536L>>type,0,SLIDEBAR+1,s,pa,10,0,0,xdim-1,ydim-1);
    else
        rotatesprite( (x<<16)+((65-xloc)<<(16-type)),(y<<16)+(1<<(16-type)),65536L>>type,0,SLIDEBAR+1,s,pa,10,0,0,xdim-1,ydim-1);
}

void bar(int x,int y,short *p,short dainc,char damodify,short s, short pa) { bar_(0,x,y,p,dainc,damodify,s,pa); }
void barsm(int x,int y,short *p,short dainc,char damodify,short s, short pa) { bar_(1,x,y,p,dainc,damodify,s,pa); }

#define SHX(X) 0
// ((x==X)*(-sh))
#define PHX(X) 0
// ((x==X)?1:2)
#define MWIN(X) rotatesprite( 320<<15,200<<15,X,0,MENUSCREEN,-16,0,10+64,0,0,xdim-1,ydim-1)
#define MWINXY(X,OX,OY) rotatesprite( ( 320+(OX) )<<15, ( 200+(OY) )<<15,X,0,MENUSCREEN,-16,0,10+64,0,0,xdim-1,ydim-1)


static struct savehead savehead;
//static int32 volnum,levnum,plrskl,numplr;
//static char brdfn[BMAX_PATH];
short lastsavedpos = -1;

void clearfilenames(void)
{
    klistfree(finddirs);
    klistfree(findfiles);
    finddirs = findfiles = NULL;
    numfiles = numdirs = 0;
}

int getfilenames(char *path, char kind[])
{
    CACHE1D_FIND_REC *r;
    
    clearfilenames();
    finddirs = klistpath(path,"*",CACHE1D_FIND_DIR);
    findfiles = klistpath(path,kind,CACHE1D_FIND_FILE);
    for (r = finddirs; r; r=r->next) numdirs++;
    for (r = findfiles; r; r=r->next) numfiles++;
    
    finddirshigh = finddirs;
    findfileshigh = findfiles;
    currentlist = 0;
    if (findfileshigh) currentlist = 1;
    
    return(0);
}

int quittimer = 0;

void menus(void)
{
    CACHE1D_FIND_REC *dir;
    short c,x,i,s;
    int l,m;

    getpackets();

    if( (ps[myconnectindex].gm&MODE_MENU) == 0 )
    {
        walock[TILE_LOADSHOT] = 1;
        return;
    }

    CONTROL_GetUserInput(&uinfo);
    CONTROL_ClearUserInput(&uinfo);

    /*
     * The one place every menu's navigation passes through: playback() reads
     * this counter to decide whether the front-end menu is idle enough to
     * hand back to the attract demo. Counted here rather than polled from
     * outside because CONTROL_ClearUserInput() has already consumed the input
     * by the time anyone else could look, and the raw keyboard queues say
     * nothing about whether the menu acted on a key. probe_()'s hotkey path
     * bumps it too -- see there.
     */
    if (uinfo.dir != dir_None || uinfo.button0 || uinfo.button1) mnu_activity++;

    ps[myconnectindex].gm &= (0xff-MODE_TYPE);
    ps[myconnectindex].fta = 0;

    // DUKEMENUJUMP=<case>: one-shot warp straight to a menu screen for
    // hardware verification, skipping manual navigation. Applied once per
    // process run so normal input still works afterward.
    {
        extern long GetVar(const char *, char *, long, long);
        static int jumped = 0;
        if (!jumped)
        {
            char jv[16];
            jumped = 1;
            if (GetVar("DUKEMENUJUMP", jv, sizeof(jv), 0) > 0 && jv[0])
                current_menu = atoi(jv);
        }
    }

    x = 0;

    sh = 4-(sintable[(totalclock<<4)&2047]>>11);

    if(!(current_menu >= 1000 && current_menu <= 2999 && current_menu >= 300 && current_menu <= 369))
        vscrn();

    switch(current_menu)
    {
        case 25000:
            {
                static const char *const msg[] = {
                    "SELECT A SAVE SPOT BEFORE", "YOU QUICK RESTORE."
                };
                mnu_confirm(msg, 2);
            }

            x = probe(0, 0, 0, 0);
            if(x >= -1)
            {
                if(ud.multimode < 2 && ud.recstat != 2)
                {
                    ready2send = 1;
                    totalclock = ototalclock;
                }
                ps[myconnectindex].gm &= ~MODE_MENU;
            }
            break;

        case 20000:
            x = probe(0, 0, 0, 0);
            gametext(160,50-8,"YOU ARE PLAYING THE SHAREWARE",0,2+8+16);
            gametext(160,59-8,"VERSION OF DUKE NUKEM 3D.  WHILE",0,2+8+16);
            gametext(160,68-8,"THIS VERSION IS REALLY COOL, YOU",0,2+8+16);
            gametext(160,77-8,"ARE MISSING OVER 75%% OF THE TOTAL",0,2+8+16);
            gametext(160,86-8,"GAME, ALONG WITH OTHER GREAT EXTRAS",0,2+8+16);
            gametext(160,95-8,"AND GAMES, WHICH YOU'LL GET WHEN",0,2+8+16);
            gametext(160,104-8,"YOU ORDER THE COMPLETE VERSION AND",0,2+8+16);
            gametext(160,113-8,"GET THE FINAL TWO EPISODES.",0,2+8+16);

            gametext(160,113+8,"PLEASE READ THE 'HOW TO ORDER' ITEM",0,2+8+16);
            gametext(160,122+8,"ON THE MAIN MENU IF YOU WISH TO",0,2+8+16);
            gametext(160,131+8,"UPGRADE TO THE FULL REGISTERED",0,2+8+16);
            gametext(160,140+8,"VERSION OF DUKE NUKEM 3D.",0,2+8+16);
            gametext(160,149+16,"PRESS ANY KEY...",0,2+8+16);

            if( x >= -1 ) cmenu(100);
            break;

        case 15001:
        case 15000:

            sprintf(buf,"\"%s\"",ud.savegame[lastsavedpos]);
            {
                const char *msg[3];
                msg[0] = "LOAD LAST GAME:"; msg[1] = buf; msg[2] = "(Y/N)";
                mnu_confirm(msg, 3);
            }

            if (uinfo.button1 || KB_KeyPressed(sc_N))
            {
                KB_ClearKeyDown(sc_N);

                if(sprite[ps[myconnectindex].i].extra <= 0)
                {
                    if (enterlevel(MODE_GAME)) backtomenu();
                    return;
                }

                ps[myconnectindex].gm &= ~MODE_MENU;
                if(ud.multimode < 2 && ud.recstat != 2)
                {
                    ready2send = 1;
                    totalclock = ototalclock;
                }
            }

            if (uinfo.button0 || KB_KeyPressed(sc_Y))
            {
                KB_FlushKeyboardQueue();
                KB_ClearKeysDown();
                FX_StopAllSounds();

                if(ud.multimode > 1)
                {
                    loadplayer(-1-lastsavedpos);
                    ps[myconnectindex].gm = MODE_GAME;
                }
                else
                {
                    c = loadplayer(lastsavedpos);
                    if(c == 0)
                        ps[myconnectindex].gm = MODE_GAME;
                }
            }

            probe(0, 0, 0, 0);

            break;

        case 1000:
        case 1001:
        case 1002:
        case 1003:
        case 1004:
        case 1005:
        case 1006:
        case 1007:
        case 1008:
        case 1009:

            mnu_title("LOAD GAME");
            rotatesprite(101<<16,97<<16,65536>>1,512,TILE_LOADSHOT,-32,0,4+10+64,0,0,xdim-1,ydim-1);

            mnu_slotlist(340, 100, 15, current_menu-1000, ud.savegame, 10);

            sprintf(buf,"PLAYERS: %-2d                      ",savehead.numplr);
            sprintf((char*)tempbuf,"EPISODE: %-2d / LEVEL: %-2d / SKILL: %-2d",1+savehead.volnum,1+savehead.levnum,savehead.plrskl);
            mnu_text_c(160, 156, buf, 208,196,172);
            mnu_text_c(160, 168, (char*)tempbuf, 208,196,172);
            if (savehead.volnum == 0 && savehead.levnum == 7)
                mnu_text_c(160, 180, savehead.boardfn, 208,196,172);

            sprintf(buf,"\"%s\"",ud.savegame[current_menu-1000]);
            {
                const char *msg[3];
                msg[0] = "LOAD GAME:"; msg[1] = buf; msg[2] = "(Y/N)";
                mnu_confirm_at(90, msg, 3);
            }

            if (uinfo.button0 || KB_KeyPressed(sc_Y))
            {
                lastsavedpos = current_menu-1000;

                KB_FlushKeyboardQueue();
                KB_ClearKeysDown();
                if(ud.multimode < 2 && ud.recstat != 2)
                {
                    ready2send = 1;
                    totalclock = ototalclock;
                }

                if(ud.multimode > 1)
                {
                    if( ps[myconnectindex].gm&MODE_GAME )
                    {
                        loadplayer(-1-lastsavedpos);
                        ps[myconnectindex].gm = MODE_GAME;
                    }
                    else
                    {
                        tempbuf[0] = 126;
                        tempbuf[1] = lastsavedpos;
                        tempbuf[2] = myconnectindex;
                        for(x=connecthead;x>=0;x=connectpoint2[x])
                        {
                             if (x != myconnectindex) sendpacket(x,tempbuf,3);
                             if ((!networkmode) && (myconnectindex != connecthead)) break; //slaves in M/S mode only send to master
                        }
                        getpackets();

                        loadplayer(lastsavedpos);

                        multiflag = 0;
                    }
                }
                else
                {
                    c = loadplayer(lastsavedpos);
                    if(c == 0)
                        ps[myconnectindex].gm = MODE_GAME;
                }

                break;
            }
            if (uinfo.button1 || KB_KeyPressed(sc_N))
            {
                KB_ClearKeyDown(sc_N);
                cmenu(300);
                break;
            }

            probe(0, 0, 0, 0);

            break;

        case 1500:

            if (uinfo.button0 || KB_KeyPressed(sc_Y))
            {
                KB_FlushKeyboardQueue();
                cmenu(100);
            }
            if (uinfo.button1 || KB_KeyPressed(sc_N))
            {
                KB_ClearKeyDown(sc_N);
                if(ud.multimode < 2 && ud.recstat != 2)
                {
                    ready2send = 1;
                    totalclock = ototalclock;
                }
                ps[myconnectindex].gm &= ~MODE_MENU;
                sound(EXITMENUSOUND);
                break;
            }
            probe(0, 0, 0, 0);
            {
                static const char *const msg[] = { "ABORT THIS GAME?", "(Y/N)" };
                mnu_confirm(msg, 2);
            }

            break;

        case 2000:
        case 2001:
        case 2002:
        case 2003:
        case 2004:
        case 2005:
        case 2006:
        case 2007:
        case 2008:
        case 2009:

            mnu_title("SAVE GAME");

            rotatesprite(101<<16,97<<16,65536L>>1,512,TILE_LOADSHOT,-32,0,4+10+64,0,0,xdim-1,ydim-1);
            sprintf(buf,"PLAYERS: %-2d                      ",ud.multimode);
            sprintf((char*)tempbuf,"EPISODE: %-2d / LEVEL: %-2d / SKILL: %-2d",1+ud.volume_number,1+ud.level_number,ud.player_skill);
            mnu_text_c(160, 156, buf, 208,196,172);
            mnu_text_c(160, 168, (char*)tempbuf, 208,196,172);
            if (ud.volume_number == 0 && ud.level_number == 7)
                mnu_text_c(160, 180, boardfilename, 208,196,172);

            mnu_slotlist(340, 100, 15, current_menu-2000, ud.savegame, 10);

            {
                static const char *const msg[] = { "OVERWRITE PREVIOUS SAVED GAME?", "(Y/N)" };
                mnu_confirm_at(90, msg, 2);
            }

            if(uinfo.button0 || KB_KeyPressed(sc_Y))
            {
                inputloc = strlen(&ud.savegame[current_menu-2000][0]);

                cmenu(current_menu-2000+360);

                KB_FlushKeyboardQueue();
                break;
            }
            if(uinfo.button1 || KB_KeyPressed(sc_N))
            {
                KB_ClearKeyDown(sc_N);
                cmenu(351);
                sound(EXITMENUSOUND);
                break;
            }

            probe(0, 0, 0, 0);

            break;

        case 990:
        case 991:
        case 992:
        case 993:
            l = 3;

            probe(0, 0, 0, 0);

            if(uinfo.button1)
            {
                cmenu(0);
                break;
            }

            if(uinfo.dir == dir_West || uinfo.dir == dir_North || KB_KeyPressed( sc_PgUp ))
            {
                KB_ClearKeyDown(sc_PgUp);

                sound(KICK_HIT);
                current_menu--;
                if(current_menu < 990) current_menu = 990+l;
            }
            else if(uinfo.dir == dir_East || uinfo.dir == dir_South || KB_KeyPressed( sc_PgDn ))
            {
                KB_ClearKeyDown(sc_PgDn);

                sound(KICK_HIT);
                current_menu++;
                if(current_menu > 990+l) current_menu = 990;
            }

            // Plutonium pak menus
            switch(current_menu)
            {
                case 990:
                case 991:
                case 992:
                   rotatesprite(160<<16,200<<15,65536L,0,2504+current_menu-990,0,0,10+64,0,0,xdim-1,ydim-1);
                   break;
                case 993:   // JBF 20031220
                   rotatesprite(160<<16,200<<15,65536L,0,MENUSCREEN,0,0,10+64,0,0,xdim-1,ydim-1);
                   if (intro_ready()) mnu_title("PORT CREDITS");
                   else menutext((320>>1),28,0,0,"PORT CREDITS");

                   l = 0;
                   gametext(160,40-l,"GAME AND ENGINE PORT",0,2+8+16);
                   const char credit1[] = "Jonathon \"JonoF\" Fowler";
                   minitext(160-(sizeof credit1)*2, 40+10-l, credit1, 12, 10+16+128);
                   
                   gametext(160,60-l,"\"POLYMOST\" 3D RENDERER",0,2+8+16);
                   gametext(160,60+8-l,"NETWORKING, OTHER CODE",0,2+8+16);
                   const char credit2[] = "Ken \"Awesoken\" Silverman";
                   minitext(160-(sizeof credit2)*2, 60+8+10-l, credit2, 12, 10+16+128);

                   const char credit3[] = "Icon and startup graphics by Lachlan \"NetNessie\" McDonald";
                   minitext(160-(sizeof credit3)*2, 92-l, credit3, 12, 10+16+128);

                   {
                        const char *scroller[] = {
                            "This program is free software; you can redistribute it",
                            "and/or modify it under the terms of the GNU General",
                            "Public License as published by the Free Software",
                            "Foundation; either version 2 of the License, or (at your",
                            "option) any later version.",
                            "",
                            "This program is distributed in the hope that it will be",
                            "useful but WITHOUT ANY WARRANTY; without even the implied",
                            "warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR",
                            "PURPOSE. See the GNU General Public License (LICENSE) for",
                            "more details.",
                            "",
                            "",
                            "",
                            "",
                            "Thanks to these people for their input and contributions:",
                            "",
                            "Michael Burgwin",
                            "Richard \"TerminX\" Gobeille, ",
                            "Par \"Parkar\" Karlsson", // "Pär \"Parkar\" Karlsson",
                            "Matthieu Klein",
                            "Ben \"ProAsm\" Smit,",
                            "",
                            "and all those who submitted bug reports and ",
                            "supported the project financially!",
                            "",
                            "",
                            "--x--",
                            "",
                            "",
                            "",
                            ""
                        };
                        const int numlines = sizeof(scroller)/sizeof(scroller[0]);
                        for (m=0,i=(totalclock/104)%numlines; m<4; m++,i++) {
                            if (i==numlines) i=0;
                            minitext(160-(int)Bstrlen(scroller[i])*2, 100+10+(m*7)-l, scroller[i], 8, 10+16+128);
                        }
                   }

                   const char credit4[] = "Visit http://www.jonof.id.au/jfduke3d for";
                   const char credit5[] = "the source code, latest news, and updates of this port.";
                   minitext(160-(sizeof credit4)*2, 135+10+(0*7)-l, credit4, 8, 10+16+128);
                   minitext(160-(sizeof credit5)*2, 135+10+(1*7)-l, credit5, 8, 10+16+128);
                   break;
            }
            break;

        case 0:
            /* x=y=0 keeps probe_ off cursor duty; the new layer draws it */
            x = probekeys(0,0,0,6, (int[]){ sc_N, sc_O, sc_L, sc_H, sc_C, sc_Q, 0 });
            if(x >= 0)
            {
                if( ud.multimode > 1 && x == 0 && ud.recstat != 2)
                {
                    if( movesperpacket == 4 && myconnectindex != connecthead )
                        break;

                    last_zero = 0;
                    cmenu( 600 );
                }
                else
                {
                    last_zero = x;
                    switch(x)
                    {
                        case 0:
                            cmenu(100);
                            break;

                        case 1: cmenu(200);break;
                        case 2:
                            if(movesperpacket == 4 && connecthead != myconnectindex)
                                break;
                            cmenu(300);
                            break;
                        case 3: KB_FlushKeyboardQueue();cmenu(400);break;
                        case 4: cmenu(990);break;
                        case 5: cmenu(500);break;
                    }
                }
            }

            if(x == -1)
            {
                ps[myconnectindex].gm &= ~MODE_MENU;
                if(ud.multimode < 2 && ud.recstat != 2)
                {
                    ready2send = 1;
                    totalclock = ototalclock;
                }
            }

            {
                /*
                 * Drawn by the intro's menu layer: native 640x360 type, and
                 * the selection carried by colour, a plate and a caret rather
                 * than by the spinning icon alone. probe_() above was passed
                 * x=y=0, so it handled the keys and drew no cursor.
                 */
                static const char *const IT[6] = {
                    "NEW GAME", "OPTIONS", "LOAD GAME", NULL, "CREDITS", "QUIT"
                };
                enum { MNU_N = 6, MNU_ROWH = 30 };
                /*
                 * Vertically centred (owner, 2026-08-28) now that the top
                 * logo/rule are gone and nothing else claims the screen: the
                 * -6 accounts for the row's own plate/text sitting a few px
                 * below its y, not just above it (mnu_item_center()'s plate
                 * spans y-5..y+16), so the BLOCK centres, not just its y's.
                 */
                int r, y0 = ydim / 2 - ((MNU_N - 1) * MNU_ROWH) / 2 - 6;
                int nogame = (movesperpacket == 4 && connecthead != myconnectindex);

                for (r = 0; r < MNU_N; r++) {
                    const char *lab = IT[r] ? IT[r]
                        : (VOLUMEALL ? "HELP" : "HOW TO ORDER");
                    int dim = (r == 0 && movesperpacket == 4
                                     && myconnectindex != connecthead)
                           || (r == 2 && nogame);
                    mnu_item_center(y0 + r * MNU_ROWH, lab, probey == r, dim);
                }
            }
            break;

        case 50:
            x = probekeys(0,0,0,7, (int[]){sc_N, sc_S, sc_L, sc_O, sc_H, sc_U, sc_Q, 0});
            switch(x)
            {
                case 0:
                    if(movesperpacket == 4 && myconnectindex != connecthead)
                        break;
                    if(ud.multimode < 2 || ud.recstat == 2)
                        cmenu(1500);
                    else
                    {
                        cmenu(600);
                        last_fifty = 0;
                    }
                    break;
                case 1:
                    if(movesperpacket == 4 && connecthead != myconnectindex)
                        break;
                    if(ud.recstat != 2)
                    {
                        last_fifty = 1;
                        cmenu(350);
                        setview(0,0,xdim-1,ydim-1);
                    }
                    break;
                case 2:
                    if(movesperpacket == 4 && connecthead != myconnectindex)
                        break;
                    last_fifty = 2;
                    cmenu(300);
                    break;
                case 3:
                    last_fifty = 3;
                    cmenu(200);
                    break;
                case 4:
                    last_fifty = 4;
                    KB_FlushKeyboardQueue();
                    cmenu(400);
                    break;
                case 5:
                    if(numplayers < 2)
                    {
                        last_fifty = 5;
                        cmenu(501);
                    }
                    break;
                case 6:
                    last_fifty = 6;
                    cmenu(500);
                    break;
                case -1:
                    ps[myconnectindex].gm &= ~MODE_MENU;
                    if(ud.multimode < 2 && ud.recstat != 2)
                    {
                        ready2send = 1;
                        totalclock = ototalclock;
                    }
                    break;
            }

            {
                static const char *const IT[7] = {
                    "NEW GAME", "SAVE GAME", "LOAD GAME", "OPTIONS", NULL,
                    "QUIT TO TITLE", "QUIT GAME"
                };
                int r, locked = (movesperpacket == 4 && connecthead != myconnectindex);

                /* Over the frozen room, which can be any brightness, so the
                   block gets a floor of its own before anything is drawn. */
                mnu_scrim(28, 120 + 7 * 26 + 6);
                mnu_title("PAUSED");
                for (r = 0; r < 7; r++) {
                    const char *lab = IT[r] ? IT[r]
                        : (VOLUMEALL ? "HELP" : "HOW TO ORDER");
                    int dim = (r < 3 && locked) || (r == 5 && numplayers > 1);
                    mnu_item(120 + r * 26, lab, NULL, probey == r, dim);
                }
            }
            break;

        case 100:
            if (VOLUMEONE && PLUTOPAK)
                x = probekeys(0,0,0,4,(int[]){sc_1, sc_2, sc_3, sc_4, 0});
            else if (VOLUMEONE)
                x = probekeys(0,0,0,3,(int[]){sc_1, sc_2, sc_3, 0});
            else if (PLUTOPAK)
                x = probekeys(0,0,0,5,(int[]){sc_1, sc_2, sc_3, sc_4, sc_U, 0});
            else
                x = probekeys(0,0,0,4,(int[]){sc_1, sc_2, sc_3, sc_U, 0});
            if(x >= 0)
            {
                if (VOLUMEONE)
                {
                    if(x > 0)
                        cmenu(20000);
                    else
                    {
                        ud.m_volume_number = x;
                        ud.m_level_number = 0;
                        cmenu(110);
                    }
                }
                else if ((!PLUTOPAK && x == 3) || (PLUTOPAK && x == 4))
                {
                    // User map menu.
                    currentlist = 1;
                    cmenu(101);
                }
                else
                {
                    ud.m_volume_number = x;
                    ud.m_level_number = 0;
                    cmenu(110);
                }
            }
            else if(x == -1)
            {
                if(ps[myconnectindex].gm&MODE_GAME) cmenu(50);
                else cmenu(0);
            }

            {
                int nvol = VOLUMEONE ? 1 : (PLUTOPAK ? 5 : 4);
                int r;

                mnu_title("SELECT AN EPISODE");
                for (r = 0; r < nvol; r++) {
                    const char *lab = (r < 4) ? volume_names[r] : "USER MAP";
                    /* in the shareware build only the first is playable */
                    mnu_item(120 + r * 30, lab, NULL, probey == r,
                        VOLUMEONE && r > 0);
                }
            }
            break;

    case 101:
        if (boardfilename[0] == 0) strcpy(boardfilename, "./");
        Bcorrectfilename(boardfilename,1);
        getfilenames(boardfilename,"*.map");
        cmenu(102);
        KB_FlushKeyboardQueue();
        // fall through
    case 102:
            mnu_title("SELECT A USER MAP");

        // black translucent background underneath file lists
        rotatesprite(0<<16, 0<<16, 65536l<<5, 0, BLANK, 0, 0, 10+16+1+32,
                scale(40-4,xdim,320),scale(12+32-2,ydim,200),
                scale(320-40+4,xdim,320)-1,scale(12+32+112+4,ydim,200)-1);

        // path
        minitext(52,32,boardfilename,0,26);

        {   // JBF 20040208: seek to first name matching pressed character
            CACHE1D_FIND_REC *seeker = currentlist ? findfiles : finddirs;
            char ch2, ch;
            ch = KB_Getch();
            if (ch > 0 && ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9'))) {
                if (ch >= 'a') ch -= ('a'-'A');
                while (seeker) {
                    ch2 = seeker->name[0];
                    if (ch2 >= 'a' && ch2 <= 'z') ch2 -= ('a'-'A');
                    if (ch2 == ch) break;
                    seeker = seeker->next;
                }
                if (seeker) {
                    if (currentlist) findfileshigh = seeker;
                    else finddirshigh = seeker;
                    sound(KICK_HIT);
                }
            }
        }
        
        gametext(40+4,12+32,"DIRECTORIES",0,2+8+16);
        
        if (finddirshigh) {
            dir = finddirshigh;
            for(i=0; i<2; i++) if (!dir->prev) break; else dir=dir->prev;
            for(i=2; i>-2 && dir; i--, dir=dir->next) {
                if (dir == finddirshigh) c=0; else c=16;
                minitextshade(40,1+12+32+8*(3-i),dir->name,c,0,26);
            }
        }

        gametext(40+4,8+32+40+8-1,"MAP FILES",0,2+8+16);

        if (findfileshigh) {
            dir = findfileshigh;
            for(i=0; i<4; i++) if (!dir->prev) break; else dir=dir->prev;
            for(i=4; i>-4 && dir; i--, dir=dir->next) {
                if (dir == findfileshigh) c=0; else c=16;
                minitextshade(40,(8+32+8*5)+8*(6-i),dir->name,c,2,26);
            }
        }

        if (uinfo.dir == dir_West || uinfo.dir == dir_East || KB_KeyPressed(sc_Tab))
        {
            KB_ClearKeyDown( sc_Tab );
            currentlist = 1-currentlist;
            sound(KICK_HIT);
        }
        
        onbar = 0;
        probey = 2;
        if (currentlist == 0) x = probe(50,12+32+16+4,0,3);
        else x = probe(50,8+32+40+40+4,0,3);

        if (probey == 1) {
            if (currentlist == 0) {
                if (finddirshigh)
                    if (finddirshigh->prev) finddirshigh = finddirshigh->prev;
            } else {
                if (findfileshigh)
                    if (findfileshigh->prev) findfileshigh = findfileshigh->prev;
            }
        } else if (probey == 0) {
            if (currentlist == 0) {
                if (finddirshigh)
                    if (finddirshigh->next) finddirshigh = finddirshigh->next;
            } else {
                if (findfileshigh)
                    if (findfileshigh->next) findfileshigh = findfileshigh->next;
            }
        }

        if(x == -1) {
            cmenu(100);
            clearfilenames();
            boardfilename[0] = 0;
        }
        else if(x >= 0)
        {
            if (currentlist == 0) {
                if (!finddirshigh) break;
                strcat(boardfilename, finddirshigh->name);
                strcat(boardfilename, "/");
                Bcorrectfilename(boardfilename, 1);
                cmenu(101);
                KB_FlushKeyboardQueue();
            } else {
                if (!findfileshigh) break;
                strcat(boardfilename, findfileshigh->name);
                ud.m_volume_number = 0;
                ud.m_level_number = 7;
                cmenu(110);
            }
            clearfilenames();
        }
        break;
        
        case 103:
            {
                char *path;
                if(boardfilename[0] != 0 && ud.m_level_number == 7 && ud.m_volume_number == 0 )
                    path = boardfilename;
                else
                    path = level_file_names[ (ud.volume_number*11)+ud.level_number];

                mnu_title("MAP ERROR");

                gametext(160,90,path,0,2+8+16);
                gametext(160,90+9,"IS NOT COMPATIBLE",0,2+8+16);

                x = probe(0, 0, 0, 0);
                if(x >= -1)
                {
                    backtomenu();
                    ps[myconnectindex].gm |= MODE_DEMO;
                }
            }
            break;

        case 110:
            mnu_title("SELECT SKILL");
            x = probekeys(0,0,0,4,(int[]){sc_1, sc_2, sc_3, sc_4, 0});
            if(x >= 0)
            {
                switch(x)
                {
                    case 0: globalskillsound = JIBBED_ACTOR6;break;
                    case 1: globalskillsound = BONUS_SPEECH1;break;
                    case 2: globalskillsound = DUKE_GETWEAPON2;break;
                    case 3: globalskillsound = JIBBED_ACTOR5;break;
                }

                sound(globalskillsound);

                ud.m_player_skill = x+1;
                if(x == 3) ud.m_respawn_monsters = 1;
                else ud.m_respawn_monsters = 0;

                ud.m_monsters_off = ud.monsters_off = 0;

                ud.m_respawn_items = 0;
                ud.m_respawn_inventory = 0;

                ud.multimode = 1;

                if(ud.m_volume_number == 3)
                {
                    flushperms();
                    setview(0,0,xdim-1,ydim-1);
                    clearallviews(0L);
                    nextpage();
                }

                newgame(ud.m_volume_number,ud.m_level_number,ud.m_player_skill);
                switch (enterlevel(MODE_GAME)) {
                    case 0: break;
                    case 2:
                        ps[myconnectindex].gm |= MODE_MENU;
                        cmenu(103);
                        break;
                    default:
                        backtomenu();
                }
            }
            else if(x == -1)
            {
                cmenu(100);
                KB_FlushKeyboardQueue();
            }

            {
                int r;
                for (r = 0; r < 4; r++)
                    mnu_item(126 + r * 32, skill_names[r], NULL, probey == r, 0);
            }
            break;

        case 201:   // Game options.
            if (ps[myconnectindex].gm & MODE_GAME) mnu_scrim(20, ydim - 40);
            mnu_title("GAME");
            mnu_set_compact(1);	/* sixteen rows: the small list */

            c = (320>>1)-120;

        {
            int ny = 96;	/* row y in the new layout: below mnu_title()'s rule at 88 */
            int io, ii, yy, d=c+160+40, enabled;
            static const char *opts[] = {
                "Crosshair",
                "Level stats",
                "Status bar size",
                "-",
                "Mouse aiming",
                "Invert mouse aim",
                "Mouse aiming type",
                "Auto-aiming",
                "Run key style",
                "Auto weapon switch",
                "-",
                "Screen size",
                "Detail",
                "Shadows",
                "Screen tilting",
                "Frame rate",
                "-",
                "Record demo",
                "Show startup window",
                NULL
            };

            yy = 31;
            for (ii=io=0; opts[ii]; ii++) {
                if (opts[ii][0] == '-' && !opts[ii][1]) {
                    if (io <= probey) yy += 4;
                    continue;
                }
                if (io < probey) yy += 8;
                io++;
            }

            onbar = (probey == 2 || probey == 9);
            x = probesm(0,0,0,io);

            if (x == -1) { mnu_set_compact(0); cmenu(200); break; }
#define OFFSHADE 16
            yy = 31;
            for (ii=io=0; opts[ii]; ii++) {
                if (opts[ii][0] == '-' && !opts[ii][1]) {
                    yy += 4;
                    ny += 6;
                    continue;
                }
                enabled = 1;
                switch (io) {
                    case 0:  if (x==io) ud.crosshair = 1-ud.crosshair;
                             mnu_val(d,yy, ud.crosshair ? "On" : "Off", 0, 0); break;
                    case 1:  if (x==io) ud.levelstats = 1-ud.levelstats;
                             mnu_val(d,yy, ud.levelstats ? "Shown" : "Hidden", 0, 0); break;
                    case 2:
                        {
                            short sbs, sbsl;
                            sbs = sbsl = scale(min(7,max(0,ud.statusbarscale-1)),63,7);
                            bar_nodraw = 1;
                            barsm(d+8,yy+7, &sbs,9,x==io,SHX(-5),PHX(-5));
                            bar_nodraw = 0;
                            mnu_vslider = 1; mnu_vval = sbs; mnu_vmax = 63;
                            if (x == io && sbs != sbsl) {
                                sbs = 1+sbs/9;
                                ud.statusbarscale = sbs;
                                setstatusbarscale(sbs);
                                vscrn();
                            }
                        }
                        break;
                    case 3:  enabled = !ud.mouseaiming;
                         if (enabled && x==io) myaimmode = 1-myaimmode;
                         mnu_val(d,yy, myaimmode ? "On" : "Off", enabled?0:OFFSHADE, 0); break;
                    case 4:  if (x==io) ud.mouseflip = 1-ud.mouseflip;
                         mnu_val(d,yy, ud.mouseflip ? "On" : "Off", 0, 0); break;
                    case 5:  if (ps[myconnectindex].gm&MODE_GAME || numplayers > 1) enabled = 0;
                         if (enabled && x==io) ud.mouseaiming = 1-ud.mouseaiming;
                                // don't change when in a multiplayer game
                                // because the state is sent during getnames()
                            // however, this will be fixed later
                         mnu_val(d,yy, ud.mouseaiming ? "Held" : "Toggle", enabled?0:OFFSHADE, 0); break;
                    case 6:  if (ps[myconnectindex].gm&MODE_GAME || numplayers > 1) enabled = 0;
                         if (enabled && x==io) AutoAim = 1-AutoAim;
                         mnu_val(d,yy, AutoAim ? "On" : "Off", enabled?0:OFFSHADE, 0); break;
                    case 7:  if (x==io) ud.runkey_mode = 1-ud.runkey_mode;
                         mnu_val(d,yy, ud.runkey_mode ? "Classic" : "Modern", 0, 0); break;
                    case 8:  if (ps[myconnectindex].gm&MODE_GAME || numplayers > 1) enabled = 0;
                         if (enabled && x==io) { ud.weaponswitch = (ud.weaponswitch == 3) ? 0 : ud.weaponswitch+1; }
                             { static const char *s[] = { "Off", "New", "Empty", "New+Empty" };
                                 mnu_val(d,yy, s[ud.weaponswitch], enabled?0:OFFSHADE, 0); break; }
                         break;
                    case 9:
                        {
                            s = ud.screen_size;
                            bar_nodraw = 1;
                            barsm(d+8,yy+7, &s,-4,x==io,SHX(-5),PHX(-5));
                            bar_nodraw = 0;
                            mnu_vslider = 1; mnu_vval = s; mnu_vmax = 63;
                            ud.screen_size = s;
                        }
                        break;
                    case 10: if (x==io) ud.detail = 1-ud.detail;
                         mnu_val(d,yy, ud.detail ? "High" : "Low", 0, 0); break;
                    case 11: if (x==io) ud.shadows = 1-ud.shadows;
                         mnu_val(d,yy, ud.shadows ? "On" : "Off", 0, 0); break;
                    case 12: if (x==io) ud.screen_tilting = 1-ud.screen_tilting;
                         mnu_val(d,yy, ud.screen_tilting ? "On" : "Off", 0, 0); break;  // original had a 'full' option
                    case 13: if (x==io) ud.tickrate = 1-ud.tickrate;
                         mnu_val(d,yy, ud.tickrate ? "Shown" : "Hidden", 0, 0); break;
                    case 14: if (x==io) {
                                if( (ps[myconnectindex].gm&MODE_GAME) ) closedemowrite();
                                else ud.m_recstat = !ud.m_recstat;
                         }
                             if( (ps[myconnectindex].gm&MODE_GAME) && ud.m_recstat != 1 )
                             enabled = 0;
                         mnu_val(d,yy, ud.m_recstat==1 ? "On" : "Off", enabled?0:OFFSHADE, 0); break;
                    case 15: if (x==io) ForceSetup = 1-ForceSetup;
                         mnu_val(d,yy, ForceSetup ? "Yes" : "No", 0, 0); break;
                    default: break;
                }
                if (mnu_vslider)
                    mnu_slider(ny, opts[ii], mnu_vval, mnu_vmax,
                        probey == io, !enabled);
                else
                    mnu_item(ny, opts[ii], mnu_v, probey == io, !enabled);
                ny += 13;
                mnu_v = NULL; mnu_vslider = 0;
                io++;
                yy += 8;
            }
            mnu_set_compact(0);
        }
        break;
            
    case 200:   // Options menu.
        if (ps[myconnectindex].gm & MODE_MENU
         && !(ps[myconnectindex].gm & MODE_GAME)) { /* front end: plate is up */ }
        else mnu_scrim(28, 132 + 5 * 28 + 6);
        mnu_title("OPTIONS");


        onbar = 0;
        x = probekeys(0,0,0,4, (int[]){sc_G, sc_S, sc_V, sc_I, 0});

        switch (x) {
        case -1:
            if(ps[myconnectindex].gm&MODE_GAME) cmenu(50);else cmenu(0);
            break;

        case 0:
            cmenu(201);
            break;

        case 1:
            cmenu(700);
            break;

        case 2:
            {
                int dax = xdim, day = ydim, vm, vs;

                curvidmode = newvidmode = checkvideomode(&dax,&day,bpp,fullscreen,0);
                curvidset = newvidset = -1;
                changesmade = 0;

                // Work out each available combination of colour depth and fullscreen.
                numvidsets = 0;
                for (vm = 0; vm < validmodecnt && numvidsets < MAXVIDSETS; vm++) {
                    for (vs = 0; vs < numvidsets; vs++)
                        if (validmode[vm].bpp == vidsets[vs].bpp && (validmode[vm].fs&1) == vidsets[vs].fs)
                            break;
                    if (vs == numvidsets) {
                        vidsets[vs].bpp = validmode[vm].bpp;
                        vidsets[vs].fs = (validmode[vm].fs&1);
                        numvidsets++;
                    }
                    if (newvidset < 0 && vidsets[vs].bpp == bpp && vidsets[vs].fs == fullscreen) {
                        newvidset = vs;
                        if (newvidmode == 0x7fffffffl) newvidmode = vm;
                    }
                }
                if (newvidset < 0) newvidset = numvidsets - 1;
                curvidset = newvidset;

                cmenu(203);
            }
            break;
            
        case 3:
            cmenu(202);
            changesmade = -1;
            break;
        }

        {
            static const char *const IT[4] = {
                "GAME OPTIONS", "SOUND OPTIONS", "VIDEO SETTINGS",
                "INPUT SETTINGS"
            };
            int r;

            for (r = 0; r < 4; r++)
                mnu_item(132 + r * 28, IT[r], NULL, probey == r, 0);
        }
        break;

    case 202:   // Input settings.
        if (ps[myconnectindex].gm & MODE_GAME) mnu_scrim(28, 132 + 5 * 28 + 16);
        mnu_title("INPUT");


        onbar = 0;
        const int keys[] = {sc_K, sc_M, sc_C, sc_U, sc_S, 0};
        x = probekeys(0,0,0,5,keys);

        switch (x) {
        case -1:
            cmenu(200);
            probey = 3;
            break;

        case 0:
            currentlist = 0;
            // fall through
        case 1:
        case 2:
            if (x==2 && !CONTROL_JoyPresent) break;
            cmenu(204+x);
            break;

        case 3:
            CONFIG_SetDefaultKeyDefinitions(CONFIG_DEFAULTS_MODERN);
            CONFIG_SetMouseDefaults(CONFIG_DEFAULTS_MODERN);
            CONFIG_SetJoystickDefaults(CONFIG_DEFAULTS_MODERN);
            changesmade = CONFIG_DEFAULTS_MODERN;
            break;
        case 4:
            CONFIG_SetDefaultKeyDefinitions(CONFIG_DEFAULTS_CLASSIC);
            CONFIG_SetMouseDefaults(CONFIG_DEFAULTS_CLASSIC);
            CONFIG_SetJoystickDefaults(CONFIG_DEFAULTS_CLASSIC);
            changesmade = CONFIG_DEFAULTS_CLASSIC;
            break;
        }

        {
            static const char *const IT[5] = {
                "KEYS SETUP", "MOUSE SETUP", "CONTROLLER SETUP",
                "USE MODERN DEFAULTS", "USE CLASSIC DEFAULTS"
            };
            int r;
            for (r = 0; r < 5; r++)
                mnu_item(132 + r * 28 + (r >= 3 ? 10 : 0), IT[r], NULL,
                    probey == r, r == 2 && CONTROL_JoyPresent == 0);
        }
        if (changesmade == CONFIG_DEFAULTS_MODERN)
            gametext(160,158,"Modern defaults applied",0,2+8+16);
        else if (changesmade == CONFIG_DEFAULTS_CLASSIC)
            gametext(160,158,"Classic defaults applied",0,2+8+16);
        break;

    case 203:   // Video settings.
        if (ps[myconnectindex].gm & MODE_GAME) mnu_scrim(28, 132 + 5 * 28 + 6);
        mnu_title("VIDEO SETTINGS");

        {
            int vs, vm;

            changesmade = 0;

            c = (320>>1)-120;
            i = 5;
            const int keys[] = {sc_R, sc_V, sc_F, sc_A, sc_B, 0};
            onbar = (probey == 4);
            x = probekeys(0,0,0,i,keys);

            if ((probey >= 0 && probey <= 2) && (uinfo.dir == dir_West || uinfo.dir == dir_East)) {
                sound(PISTOL_BODYHIT);
                x = probey;
            }

            switch (x) {
                case -1:
                    cmenu(200);
                    probey = 2;
                    break;

                case 0: // Resolution.
                    if (uinfo.dir == dir_West) changesmade = -1;
                    else changesmade = 1;
                    break;

                case 1: // Colour mode.
                case 2: // Fullscreen.
                    for (vs = (newvidset + 1) % numvidsets; vs != newvidset; vs = (vs + 1) % numvidsets) {
                        if (x == 1 && vidsets[vs].fs != vidsets[newvidset].fs) continue;
                        if (x == 2 && vidsets[vs].bpp != vidsets[newvidset].bpp) continue;
                        changesmade = 1;
                        break;
                    }
                    newvidset = vs;
                    break;

                case 3: // Apply changes.
                    if (newvidmode != curvidmode) {
                        int pxdim, pydim, pfs, pbpp;
                        int nxdim, nydim, nfs, nbpp;

                        pxdim = xdim; pydim = ydim; pbpp = bpp; pfs = fullscreen;
                        nxdim = validmode[newvidmode].xdim;
                        nydim = validmode[newvidmode].ydim;
                        nfs   = validmode[newvidmode].fs;
                        nbpp  = validmode[newvidmode].bpp;

                        if (setgamemode(nfs, nxdim, nydim, nbpp) < 0) {
                            if (setgamemode(pfs, pxdim, pydim, pbpp) < 0) {
                                gameexit("Failed restoring old video mode.");
                            }
                        }

                        curvidmode = newvidmode; curvidset = newvidset;

                        ScreenMode = fullscreen;
                        ScreenWidth = xdim;
                        ScreenHeight = ydim;
                        ScreenBPP = bpp;

                        onvideomodechange();
                    }
                    break;

                case 4: // Brightness.
                    break;

            }
            if (changesmade) {
                // Find the next/prev video mode matching the new vidset.
                int bestvm = newvidmode, besterr = INT_MAX, vmerr;
#ifdef __AMIGA__
                vm = newvidmode;
                while (1) {
                   vm += changesmade;
                   if (vm < 0)
                       vm = validmodecnt - 1;
                   else if (vm >= validmodecnt)
                       vm = 0;
                   if (vm == newvidmode)
                       break;
#else
                for (vm = (newvidmode + changesmade) % validmodecnt; vm != newvidmode;
                        vm = (vm + changesmade) % validmodecnt) {
#endif
                    if ((validmode[vm].fs&1) != vidsets[newvidset].fs) continue;
                    if (validmode[vm].bpp != vidsets[newvidset].bpp) continue;
                    if (x == 0) {   // Resolution change.
                        bestvm = vm;
                        break;
                    }
                    if (validmode[vm].xdim == validmode[newvidmode].xdim &&
                            validmode[vm].ydim == validmode[newvidmode].ydim) {
                        bestvm = vm;
                        break;
                    }
                    vmerr = klabs((validmode[vm].xdim * validmode[vm].ydim) -
                        (validmode[newvidmode].xdim * validmode[newvidmode].ydim));
                    if (vmerr < besterr) {
                        bestvm = vm;
                        besterr = vmerr;
                    }
                }
                newvidmode = bestvm;
                changesmade = 0;
            }
        }

        sprintf(buf,"%d x %d", validmode[newvidmode].xdim, validmode[newvidmode].ydim);
        sprintf((char*)tempbuf, "%dbit %s", validmode[newvidmode].bpp,
            validmode[newvidmode].bpp > 8 ? "Polymost" : "Classic");
        mnu_item(132+0*28, "RESOLUTION", buf, probey==0, 0);
        mnu_item(132+1*28, "VIDEO MODE", (char*)tempbuf, probey==1, numvidsets<=1);
        mnu_item(132+2*28, "FULLSCREEN", (validmode[newvidmode].fs&1)?"YES":"NO", probey==2, 0);
        mnu_item(132+3*28, "APPLY CHANGES", NULL, probey==3, newvidmode==curvidmode);
        {
            short ss = ud.brightness;
            bar_nodraw = 1;
            bar(0,0,&ss,8,x==4,0,0);
            bar_nodraw = 0;
            if (x==4) {
                ud.brightness = ss;
                setbrightness(ud.brightness>>2,&ps[myconnectindex].palette[0],0);
            }
            mnu_slider(132+4*28, "BRIGHTNESS", ss, 28, probey==4, 0);
        }

        break;

    case 204:
            mnu_title("KEYS SETUP");

        c = (320>>1)-120;

        onbar = 0;
        x = probe(0,0,0,NUMGAMEFUNCTIONS);

        if (x==-1) {
            cmenu(202);
            probey = 0;
        } else if (x>=0) {
            function = probey;
            whichkey = currentlist;
            cmenu(210);
            KB_FlushKeyboardQueue();
            KB_ClearLastScanCode();
            break;
        }

        // the top of our list
        m = probey - 6;
        if (m < 0) m = 0;
        else if (m + 13 >= NUMGAMEFUNCTIONS) m = NUMGAMEFUNCTIONS-13;
        
        if (probey == gamefunc_Show_Console) currentlist = 0;
        else if (uinfo.dir == dir_West || uinfo.dir == dir_East || KB_KeyPressed( sc_Tab )) {
            currentlist ^= 1;
            KB_ClearKeyDown( sc_Tab );
            sound(KICK_HIT);
        } else if (KB_KeyPressed( sc_Delete )) {
            KeyboardKeys[probey][currentlist] = 0;
            CONTROL_MapKey( probey, KeyboardKeys[probey][0], KeyboardKeys[probey][1] );
            sound(KICK_HIT);
            KB_ClearKeyDown( sc_Delete );
        }
        
        for (l=0; l < min(13,NUMGAMEFUNCTIONS); l++) {
            const char *p = CONFIG_FunctionNumToName(m+l);
            if (!p) continue;

            strcpy(buf, p);
            for (i=0;buf[i];i++) if (buf[i]=='_') buf[i] = ' ';
            {
                char k1[32], k2[32];
                strcpy(k1, getkeyname(KeyboardKeys[m+l][0]));
                if (!k1[0]) strcpy(k1, "-");
                strcpy(k2, getkeyname(KeyboardKeys[m+l][1]));
                if (!k2[0]) strcpy(k2, "-");
                mnu_row2(96 + l * mnu_row_pitch(), buf, k1, k2,
                    m + l == probey, 0);
            }
        }

        mnu_text_c(320, 296, "UP/DOWN = SELECT ACTION", 208,196,172);
        mnu_text_c(320, 308, "LEFT/RIGHT = SELECT LIST", 208,196,172);
        mnu_text_c(320, 320, "ENTER = MODIFY   DELETE = CLEAR", 208,196,172);

        break;

    case 210: {
        int32 sc;

        mnu_title("KEYS SETUP");

        sprintf(buf,"%s FOR \"%s\"", whichkey?"SECONDARY":"PRIMARY", CONFIG_FunctionNumToName(function));
        {
            const char *msg[3];
            msg[0] = "PRESS THE KEY TO ASSIGN AS";
            msg[1] = buf;
            msg[2] = "PRESS \"ESCAPE\" TO CANCEL";
            mnu_confirm(msg, 3);
        }

        sc = KB_GetLastScanCode();
        if ( sc != sc_None ) {
            if ( sc == sc_Escape ) {
                sound(EXITMENUSOUND);
            } else {
                sound(PISTOL_BODYHIT);

                KeyboardKeys[function][whichkey] = sc;
                if (function == gamefunc_Show_Console)
                    OSD_CaptureKey(sc);
                else
                    CONTROL_MapKey( function, KeyboardKeys[function][0], KeyboardKeys[function][1] );
            }
        
            cmenu(204);

            currentlist = whichkey;
            probey = function;

            KB_ClearKeyDown(sc);
        }

        break;
    }

    case 205:
            mnu_title("MOUSE SETUP");

        c = 60-4;

        onbar = (probey == (MAXMOUSEBUTTONS-2)*2+2);
        if (probey < (MAXMOUSEBUTTONS-2)*2+2)
            x = probe(0,0,0,(MAXMOUSEBUTTONS-2)*2+2+2);
        else
            x = probe(c+6,125-((MAXMOUSEBUTTONS-2)*2+2)*16,16,(MAXMOUSEBUTTONS-2)*2+2+2);

        if (x==-1) {
            cmenu(202);
            probey = 1;
            break;
        } else if (x == (MAXMOUSEBUTTONS-2)*2+2) {
            // sensitivity
        } else if (x == (MAXMOUSEBUTTONS-2)*2+2+1) {
            //advanced
            cmenu(212);
            break;
        } else if (x >= 0) {
            //set an option
            cmenu(211);
            function = 0;
            whichkey = x;
            if (x < (MAXMOUSEBUTTONS-2)*2)
                probey = MouseFunctions[x>>1][x&1];
            else
                probey = MouseFunctions[x-4][0];
            if (probey < 0) probey = NUMGAMEFUNCTIONS-1;
            break;
        }

        for (l=0; l < (MAXMOUSEBUTTONS-2)*2+2; l++) {
            buf[0] = 0;
            if (l < (MAXMOUSEBUTTONS-2)*2) {
                if (l&1) {
                    Bstrcpy(buf, "Double ");
                    m = MouseFunctions[l>>1][1];
                } else
                    m = MouseFunctions[l>>1][0];
                Bstrcat(buf, mousebuttonnames[l>>1]);
            } else {
                Bstrcpy(buf, mousebuttonnames[l-(MAXMOUSEBUTTONS-2)]);
                m = MouseFunctions[l-(MAXMOUSEBUTTONS-2)][0];
            }

            {
                char rv[40];
                int fn = MouseFunctions[l>>1][l&1];
                if (fn == -1) strcpy(rv, "-");
                else {
                    int q;
                    strcpy(rv, CONFIG_FunctionNumToName(fn));
                    for (q=0;rv[q];q++) if (rv[q]=='_') rv[q] = ' ';
                }
                mnu_row2(96 + l * mnu_row_pitch(), buf, rv, NULL,
                    l == probey, 0);
            }

            if (m != -1) {
                strcpy(buf, CONFIG_FunctionNumToName(m));
                for (i=0;buf[i];i++) if (buf[i]=='_') buf[i] = ' ';
            }
        }

            {
                short sense;
                int onsense = (x==(MAXMOUSEBUTTONS-2)*2+2);
                sense = CONTROL_GetMouseSensitivity()>>10;

                bar_nodraw = 1;
                bar(0,0,&sense,4,onsense,0,0);
                bar_nodraw = 0;
                mnu_set_compact(1);
                mnu_slider(96 + ((MAXMOUSEBUTTONS-2)*2+2) * mnu_row_pitch(),
                    "SENSITIVITY", sense, 56, onsense, 0);
                mnu_set_compact(0);
                CONTROL_SetMouseSensitivity( sense<<10 );
            }

        mnu_item(96 + ((MAXMOUSEBUTTONS-2)*2+3) * mnu_row_pitch(),
            "ADVANCED...", NULL, x==(MAXMOUSEBUTTONS-2)*2+2+1, 0);

        if (probey < (MAXMOUSEBUTTONS-2)*2+2) {
            mnu_text_c(320, 320, "UP/DOWN = SELECT BUTTON", 208,196,172);
            mnu_text_c(320, 332, "ENTER = MODIFY", 208,196,172);
        }
        break;

    case 211:
        {
            static const char *const FT[4] = {
                "MOUSE SETUP", "ADVANCED MOUSE", "CONTROLLER BUTTONS", "CONTROLLER AXES"
            };
            mnu_title(FT[function]);
        }

        x = probe(0,0,0,NUMGAMEFUNCTIONS);

        if (x==-1) {
            if (function == 0) {    // mouse button
                cmenu(205);
                probey = whichkey;
            } else if (function == 1) { // mouse digital axis
                cmenu(212);
                probey = 2+(whichkey^2);
            } else if (function == 2) { // joystick button/hat
                cmenu(213);
                probey = whichkey;
            } else if (function == 3) { // joystick digital axis (max 12)
                cmenu((whichkey>>2)+214);
                probey = 1+((whichkey>>1)&1)*4+(whichkey&1);
            }
            break;
        } else if (x >= 0) {
            if (x == NUMGAMEFUNCTIONS-1) x = -1;
    
            if (function == 0) {
                if (whichkey < (MAXMOUSEBUTTONS-2)*2) {
                    MouseFunctions[whichkey>>1][whichkey&1] = x;
                    CONTROL_MapButton( x, whichkey>>1, whichkey&1, controldevice_mouse);
                } else {
                    MouseFunctions[whichkey-(MAXMOUSEBUTTONS-2)][0] = x;
                    CONTROL_MapButton( x, whichkey-(MAXMOUSEBUTTONS-2), 0, controldevice_mouse);
                }
                cmenu(205);
                probey = whichkey;
            } else if (function == 1) {
                MouseDigitalFunctions[whichkey>>1][whichkey&1] = x;
                CONTROL_MapDigitalAxis(whichkey>>1, x, whichkey&1, controldevice_mouse);
                cmenu(212);
                probey = 2+(whichkey^2);
            } else if (function == 2) {
				JoystickFunctions[whichkey>>1][whichkey&1] = x;
				CONTROL_MapButton( x, whichkey>>1, whichkey&1, controldevice_joystick);
                cmenu(213);
                probey = whichkey;
            } else if (function == 3) {
                JoystickDigitalFunctions[whichkey>>1][whichkey&1] = x;
                CONTROL_MapDigitalAxis(whichkey>>1, x, whichkey&1, controldevice_joystick);
				cmenu(214+(whichkey>>2));
                probey = 1+((whichkey>>1)&1)*4+(whichkey&1);
            }
            break;
        }

        if (function == 0) {
            if (whichkey < (MAXMOUSEBUTTONS-2)*2)
                sprintf(buf,"TO %s%s", (whichkey&1)?"DOUBLE-CLICKED ":"", mousebuttonnames[whichkey>>1]);
            else
                Bstrcpy(buf, mousebuttonnames[whichkey-(MAXMOUSEBUTTONS-2)]);
        } else if (function == 1) {
            Bstrcpy(buf,"TO DIGITAL ");
            switch (whichkey) {
                case 0: Bstrcat(buf, "LEFT"); break;
                case 1: Bstrcat(buf, "RIGHT"); break;
                case 2: Bstrcat(buf, "UP"); break;
                case 3: Bstrcat(buf, "DOWN"); break;
            }
        } else if (function == 2) {
			Bsprintf(buf,"TO %s%s", (whichkey&1)?"DOUBLE-CLICKED ":"", getjoyname(1,whichkey>>1));
        } else if (function == 3) {
            Bsprintf(buf,"TO DIGITAL %s %s",getjoyname(0,whichkey>>1),(whichkey&1)?"POSITIVE":"NEGATIVE");
        }

        mnu_text_c(320, 94, "SELECT A FUNCTION TO ASSIGN", 208,196,172);
        mnu_text_c(320, 106, buf, 208,196,172);

        if (KB_KeyPressed( sc_End )) { KB_ClearKeyDown(sc_End); probey = NUMGAMEFUNCTIONS-1; sound(KICK_HIT); }
        else if (KB_KeyPressed( sc_Home )) { KB_ClearKeyDown(sc_Home); probey = 0; sound(KICK_HIT); }
        
        m = probey - 6;
        if (m < 0) m = 0;
        else if (m + 13 >= NUMGAMEFUNCTIONS) m = NUMGAMEFUNCTIONS-13;

        for (l=0; l < min(13,NUMGAMEFUNCTIONS); l++) {
            if (l+m == NUMGAMEFUNCTIONS-1)
                strcpy(buf, "  -NONE-");
            else
                strcpy(buf, CONFIG_FunctionNumToName(m+l));

            for (i=0;buf[i];i++) if (buf[i]=='_') buf[i] = ' ';
            mnu_row2(120 + l * mnu_row_pitch(), buf, NULL, NULL,
                m + l == probey, 0);
        }

        gametext(320>>1,154,"PRESS \"ESCAPE\" TO CANCEL",0,2+8+16);

        break;

    case 212:
            mnu_title("ADVANCED MOUSE");

        c = (320>>1)-120;

        onbar = (probey == 0 || probey == 1);
        if (probey < 2)
            x = probe(0,0,0,6);
        else if (probey < 6) {
            m=50;
            x = probe(0,0,0,6);
        } else {
            x = probe(0,0,0,6);
        }

        switch (x) {
            case -1:
                cmenu(205);
                probey = (MAXMOUSEBUTTONS-2)*2+2+1;
                break;

            case 0:
                // x-axis scale
            case 1:
                // y-axis scale
                break;

            case 2:
                // digital up
            case 3:
                // digital down
            case 4:
                // digital left
            case 5:
                // digital right
                function = 1;
                whichkey = (x-2)^2; // flip the actual axis number
                cmenu(211);
                probey = MouseDigitalFunctions[whichkey>>1][whichkey&1];
                if (probey < 0) probey = NUMGAMEFUNCTIONS-1;
                break;

            case 6:
                // analogue x
            case 7:
                // analogue y
                l = MouseAnalogueAxes[x-6];
                if (l == analog_turning) l = analog_strafing;
                else if (l == analog_strafing) l = analog_lookingupanddown;
                else if (l == analog_lookingupanddown) l = analog_moving;
                else if (l == analog_moving) l = -1;
                else l = analog_turning;
                MouseAnalogueAxes[x-6] = l;
                CONTROL_MapAnalogAxis(x-6,l,controldevice_mouse);
                {
                    extern int32 mouseyaxismode;    // player.c
                    mouseyaxismode = -1;
                }
                break;

        }

        {
            char xbuf[16], ybuf[16];

            bar_nodraw = 1;
            s = (MouseAnalogueScale[0]+262144) >> 13;
            bar(0,0,&s,1,x==0,0,0);
            l = ((int)s<<13)-262144;
            if (l != MouseAnalogueScale[0]) {
                CONTROL_SetAnalogAxisScale( 0, l, controldevice_mouse );
                MouseAnalogueScale[0] = l;
            }
            Bsprintf(xbuf,"%s%.2f",l>=0?" ":"",(float)l/65536.0);
            mnu_item(132+0*28, "X-AXIS SCALE", xbuf, probey==0, 0);

            s = (MouseAnalogueScale[1]+262144) >> 13;
            bar(0,0,&s,1,x==1,0,0);
            bar_nodraw = 0;
            l = ((int)s<<13)-262144;
            if (l != MouseAnalogueScale[1]) {
                CONTROL_SetAnalogAxisScale( 1, l, controldevice_mouse );
                MouseAnalogueScale[1] = l;
            }
            Bsprintf(ybuf,"%s%.2f",l>=0?" ":"",(float)l/65536.0);
            mnu_item(132+1*28, "Y-AXIS SCALE", ybuf, probey==1, 0);

            mnu_text_c(320, 190, "DIGITAL AXES ACTIONS", 208,196,172);

            strcpy(buf, MouseDigitalFunctions[1][0] < 0 ? "-NONE-" : CONFIG_FunctionNumToName(MouseDigitalFunctions[1][0]));
            for (i=0;buf[i];i++) if (buf[i]=='_') buf[i] = ' ';
            mnu_row2(206 + 0 * mnu_row_pitch(), "UP", buf, NULL, probey==2, 0);

            strcpy(buf, MouseDigitalFunctions[1][1] < 0 ? "-NONE-" : CONFIG_FunctionNumToName(MouseDigitalFunctions[1][1]));
            for (i=0;buf[i];i++) if (buf[i]=='_') buf[i] = ' ';
            mnu_row2(206 + 1 * mnu_row_pitch(), "DOWN", buf, NULL, probey==3, 0);

            strcpy(buf, MouseDigitalFunctions[0][0] < 0 ? "-NONE-" : CONFIG_FunctionNumToName(MouseDigitalFunctions[0][0]));
            for (i=0;buf[i];i++) if (buf[i]=='_') buf[i] = ' ';
            mnu_row2(206 + 2 * mnu_row_pitch(), "LEFT", buf, NULL, probey==4, 0);

            strcpy(buf, MouseDigitalFunctions[0][1] < 0 ? "-NONE-" : CONFIG_FunctionNumToName(MouseDigitalFunctions[0][1]));
            for (i=0;buf[i];i++) if (buf[i]=='_') buf[i] = ' ';
            mnu_row2(206 + 3 * mnu_row_pitch(), "RIGHT", buf, NULL, probey==5, 0);
        }

/* JBF 20040107: It would appear giving these options confuses some tinkerers, so they've
 * been moved to the bottom, and hidden in case I dare to reenable them again.
        menutext(c,116+16+8,0,0,"ANALOG X");
        if (CONFIG_AnalogNumToName( MouseAnalogueAxes[0] )) {
            p = CONFIG_AnalogNumToName( MouseAnalogueAxes[0] );
            if (p) {
                gametext(c+148+4,118+16, strchr(p,'_')+1, 0, 2+8+16 );
            }
        }
        if (probey == 6) gametext(160,158,"Default is \"turning\"",8,2+8+16);
        
        menutext(c,116+16+16+8,0,0,"ANALOG Y");
        if (CONFIG_AnalogNumToName( MouseAnalogueAxes[1] )) {
            p = CONFIG_AnalogNumToName( MouseAnalogueAxes[1] );
            if (p) {
                gametext(c+148+4,118+16+16, strchr(p,'_')+1, 0, 2+8+16 );
            }
        }
        if (probey == 7) gametext(160,158,"Default is \"moving\"",8,2+8+16);
*/
        break;

    case 206:
        mnu_title("CONTROLLER");

        x = probe(0,0,0,3);

        switch (x) {
            case -1:
                cmenu(202);
                probey = 2;
                break;
            case 0:
            case 1:
#ifdef __AMIGA__
                if (x > 0 && joynumaxes == 0) break;
#endif
                cmenu(213+x);
                break;
            case 2:
#ifdef __AMIGA__
                if (joynumaxes == 0) break;
#endif
                cmenu(220);
                break;
        }

        {
            static const char *const IT[3] = { "EDIT BUTTONS", "EDIT AXES", "DEAD ZONES" };
            int r;
            for (r = 0; r < 3; r++)
                mnu_item(132 + r * 28, IT[r], NULL, probey == r,
                    r > 0 && joynumaxes == 0);
        }
        break;

    case 213:
            mnu_title("CONTROLLER BUTTONS");

        c = 2*joynumbuttons;

        x = probe(0,0,0,c);
            
        if (x == -1) {
            cmenu(206);
            probey = 0;
            break;
        } else if (x >= 0) {
            function = 2;
            whichkey = x;
            cmenu(211);
			probey = JoystickFunctions[x>>1][x&1];
            if (probey < 0) probey = NUMGAMEFUNCTIONS-1;
            break;
        }

        // the top of our list
        if (c < 13) m = 0;
        else {
            m = probey - 6;
            if (m < 0) m = 0;
            else if (m + 13 >= c) m = c-13;
        }
        
        for (l=0; l<min(13,c); l++) {
			sprintf(buf, "%s%s", ((l+m)&1)?"Double ":"", getjoyname(1,(l+m)>>1));
			x = JoystickFunctions[(l+m)>>1][(l+m)&1];
            {
                char rv[40];
                if (x == -1) strcpy(rv, "-");
                else {
                    strcpy(rv, CONFIG_FunctionNumToName(x));
                    for (i=0;rv[i];i++) if (rv[i]=='_') rv[i] = ' ';
                }
                mnu_row2(96 + l * mnu_row_pitch(), buf, rv, NULL,
                    m + l == probey, 0);
            }
        }

        mnu_text_c(320, 320, "UP/DOWN = SELECT BUTTON", 208,196,172);
        mnu_text_c(320, 332, "ENTER = MODIFY", 208,196,172);
        break;

    case 214:
    case 215:
    case 216:
    case 217:
    case 218:
    case 219: { // Two per page, 12 axes maximum.
        int thispage, twothispage;
            mnu_title("CONTROLLER AXES");

        thispage = current_menu-214;
        twothispage = (thispage*2+1 < joynumaxes);
        
        onbar = 0;
        switch (probey) {
            case 0:
            case 4: onbar = 1; x = probe(0,0,0,1+(4<<twothispage)); break;
            case 1:
            case 2:
            case 5:
            case 6: x = probe(0,0,0,1+(4<<twothispage)); break;
            case 3:
            case 7: x = probe(0,0,0,1+(4<<twothispage)); break;
            default: x = probe(0,0,0,1+(4<<twothispage)); break;
        }

        switch (x) {
            case -1:
                cmenu(206);
                probey = 1;
                break;
            case 8:
                if (joynumaxes > 2) {
                    if (thispage == ((joynumaxes+1)/2)-1) cmenu(214);
                    else {
                        cmenu( current_menu+1 );
                    }
                }
                break;

            case 4: // bar
                if (!twothispage && joynumaxes > 2)
                    cmenu(214);
            case 0: break;

            case 1: // digitals
            case 2:
            case 5:
            case 6:
                function = 3;
                whichkey = ((thispage*2+(x==5||x==6)) << 1) + (x==2||x==6);
                cmenu(211);
                probey = JoystickDigitalFunctions[whichkey>>1][whichkey&1];
                if (probey < 0) probey = NUMGAMEFUNCTIONS-1;
                break;

            case 3: // analogues
            case 7:
                l = JoystickAnalogueAxes[thispage*2+(x==7)];
                if (l == analog_turning) l = analog_strafing;
                else if (l == analog_strafing) l = analog_lookingupanddown;
                else if (l == analog_lookingupanddown) l = analog_moving;
                else if (l == analog_moving) l = -1;
                else l = analog_turning;
                JoystickAnalogueAxes[thispage*2+(x==7)] = l;
                CONTROL_MapAnalogAxis(thispage*2+(x==7),l,controldevice_joystick);
                break;
            default:break;
        }

        {
            int ax;
            for (ax = 0; ax <= twothispage; ax++) {
                int axis = thispage*2+ax, y0 = 108 + ax*104;
                char scalebuf[16], dminus[24], dplus[24], analogbuf[24];
                const char *p;

                mnu_text_c(320, y0, getjoyname(0,axis), 236,214,176);

                s = (JoystickAnalogueScale[axis]+262144) >> 13;
                bar_nodraw = 1;
                bar(0,0,&s,1,x==(ax?4:0),0,0);
                bar_nodraw = 0;
                l = ((int)s<<13)-262144;
                if (l != JoystickAnalogueScale[axis]) {
                    CONTROL_SetAnalogAxisScale( axis, l, controldevice_joystick );
                    JoystickAnalogueScale[axis] = l;
                }
                Bsprintf(scalebuf,"%s%.2f",l>=0?" ":"",(float)l/65536.0);
                mnu_item(y0+18, "SCALE", scalebuf, probey==ax*4+0, 0);

                strcpy(dminus, JoystickDigitalFunctions[axis][0] < 0 ? "-NONE-" : CONFIG_FunctionNumToName(JoystickDigitalFunctions[axis][0]));
                for (i=0;dminus[i];i++) if (dminus[i]=='_') dminus[i] = ' ';
                mnu_item(y0+18+22, "DIGITAL -", dminus, probey==ax*4+1, 0);

                strcpy(dplus, JoystickDigitalFunctions[axis][1] < 0 ? "-NONE-" : CONFIG_FunctionNumToName(JoystickDigitalFunctions[axis][1]));
                for (i=0;dplus[i];i++) if (dplus[i]=='_') dplus[i] = ' ';
                mnu_item(y0+18+44, "DIGITAL +", dplus, probey==ax*4+2, 0);

                p = CONFIG_AnalogNumToName(JoystickAnalogueAxes[axis]);
                strcpy(analogbuf, p ? strchr(p,'_')+1 : "-");
                mnu_item(y0+18+66, "ANALOG", analogbuf, probey==ax*4+3, 0);
            }

            if (joynumaxes > 2) {
                mnu_item_center(322, "NEXT...", probey==8, joynumaxes<=2);
                sprintf(buf,"PAGE %d OF %d",thispage+1,(joynumaxes+1)/2);
                mnu_text_c(320, 340, buf, 208,196,172);
            }
        }
        break;
    }

    case 220:
    case 221:
    case 222: { // Four per page, 12 axes maximum.
        int first, last, haspages;
        unsigned short odx,dx,ody,dy;

        mnu_title("CTLR. DEAD ZONES");

        first = 4*(current_menu-220);
        last  = min(4*(current_menu-220)+3, joynumaxes-1);
        haspages = joynumaxes>4;

        onbar = 1;
        x = probe(0,0,0,2*(last-first+1)+haspages);
        if (x==-1) {
            cmenu(206);
            probey = 2;
            break;
        } else if (x==2*(last-first+1)+1 - 1) {    // +1 is 'next page' entry, -1 because 0-based.
            cmenu( last == joynumaxes-1 ? 220 : (current_menu+1) );
            probey = 0;
            break;
        }

        {
            int y0 = 100, row;
            char lbuf[24];

            bar_nodraw = 1;
            for (m=first;m<=last;m++) {
                row = m-first;
                dx = odx = min(64,64l*JoystickAnalogueDead[m]/32767l);
                dy = ody = min(64,64l*JoystickAnalogueSaturate[m]/32767l);

                bar(0,0,(short*)&dx,4,x==(row*2),0,0);
                bar(0,0,(short*)&dy,4,x==(row*2+1),0,0);

                if (dx != odx) JoystickAnalogueDead[m]     = 32767l*dx/64l;
                if (dy != ody) JoystickAnalogueSaturate[m] = 32767l*dy/64l;
                if (dx != odx || dy != ody) {
                    CONTROL_SetJoyAxisDead(m, JoystickAnalogueDead[m]);
                    CONTROL_SetJoyAxisSaturate(m, JoystickAnalogueSaturate[m]);
                }

                mnu_text_c(320, y0 + row*40, getjoyname(0,m), 236,214,176);
                sprintf(lbuf, "DEAD ZONE %d%%", 100*dx/64);
                mnu_slider(y0+18 + row*40, lbuf, dx, 64, x==row*2, 0);
                sprintf(lbuf, "SATURATION %d%%", 100*dy/64);
                mnu_slider(y0+18+18 + row*40, lbuf, dy, 64, x==row*2+1, 0);
            }
            bar_nodraw = 0;

            if (haspages) {
                mnu_item_center(y0 + (last-first+1)*40 + 8, "NEXT...",
                    probey==2*(last-first+1), 0);
                sprintf(buf,"PAGE %d OF %d", 1+(current_menu-220), (joynumaxes+3)/4);
                mnu_text_c(320, y0 + (last-first+1)*40 + 26, buf, 208,196,172);
            }
        }
        break;
    }
        
        case 700:
            bar_nodraw = 1;			/* mnu_slider draws them */
            if (!(ps[myconnectindex].gm & MODE_GAME))
                { /* front end: the plate is already up */ }
            else mnu_scrim(28, 132 + 7 * 26 + 6);
            mnu_title("SOUND");
            onbar = ( probey == 2 || probey == 3 );

            x = probekeys(0,0,0,7,(int[]){sc_S, sc_M, sc_O, sc_U, sc_D, sc_A, sc_F, 0});
            switch(x)
            {
                case -1:
                    cmenu(200);
                    probey = 1;
                    break;
                case 0:
                    if (FXDevice >= 0)
                    {
                        SoundToggle = 1-SoundToggle;
                        if( SoundToggle == 0 )
                        {
                            FX_StopAllSounds();
                            clearsoundlocks();
                        }
                        onbar = 0;
                    }
                    break;
                case 1:

                    if(numplayers < 2)
                        if(MusicDevice >= 0)
                    {
                        MusicToggle = 1-MusicToggle;
                        if( MusicToggle == 0 ) MusicPause(1);
                        else
                        {
                            if(ud.recstat != 2 && ps[myconnectindex].gm&MODE_GAME)
                                playmusic(&music_fn[0][music_select][0]);
                            else playmusic(&env_music_fn[0][0]);

                            MusicPause(0);
                        }
                    }
                    onbar = 0;

                    break;
                case 4:
                    if(SoundToggle && (FXDevice >= 0)) VoiceToggle = 1-VoiceToggle;
                    onbar = 0;
                    break;
                case 5:
                    if(SoundToggle && (FXDevice >= 0)) AmbienceToggle = 1-AmbienceToggle;
                    onbar = 0;
                    break;
                case 6:
                    if(SoundToggle && (FXDevice >= 0))
                    {
                        ReverseStereo = 1-ReverseStereo;
                        FX_SetReverseStereo(ReverseStereo);
                    }
                    onbar = 0;
                    break;
                default:
                    onbar = 1;
                    break;
            }

            {
                int nofx = (FXDevice < 0), nomus = (MusicDevice < 0);
                int fxoff = nofx || SoundToggle == 0;
                short sv;
                int l2;

                mnu_item(132 + 0 * 26, "SOUND",
                    (SoundToggle && !nofx) ? "ON" : "OFF", probey == 0, nofx);
                mnu_item(132 + 1 * 26, "MUSIC",
                    (MusicToggle && !nomus && numplayers < 2) ? "ON" : "OFF",
                    probey == 1, nomus);

                sv = FXVolume >> 2;
                l2 = sv;
                bar(0, 0, &sv, 4, (!nofx) && x == 2, 0, fxoff);
                FXVolume = sv << 2;
                if (l2 != sv) FX_SetVolume((short)FXVolume);
                mnu_slider(132 + 2 * 26, "SOUND VOLUME", sv, 63, probey == 2, fxoff);

                sv = MusicVolume >> 2;
                l2 = sv;
                bar(0, 0, &sv, 4, (!nomus) && x == 3, 0, MusicToggle == 0 || nomus);
                MusicVolume = sv << 2;
                if (l2 != sv) MusicSetVolume((short)MusicVolume);
                mnu_slider(132 + 3 * 26, "MUSIC VOLUME", sv, 63, probey == 3,
                    MusicToggle == 0 || nomus);

                mnu_item(132 + 4 * 26, "DUKE TALK", VoiceToggle ? "ON" : "OFF",
                    probey == 4, fxoff);
                mnu_item(132 + 5 * 26, "AMBIENCE", AmbienceToggle ? "ON" : "OFF",
                    probey == 5, fxoff);
                mnu_item(132 + 6 * 26, "FLIP STEREO", ReverseStereo ? "ON" : "OFF",
                    probey == 6, fxoff);
                bar_nodraw = 0;
            }
            break;

        case 350:
            cmenu(351);
            screencapt = 1;
            displayrooms(myconnectindex,65536);
            screencapt = 0;
            break;

        case 360:
        case 361:
        case 362:
        case 363:
        case 364:
        case 365:
        case 366:
        case 367:
        case 368:
        case 369:
        case 351:
        case 300:

            c = 320>>1;
            mnu_title(current_menu == 300 ? "LOAD GAME" : "SAVE GAME");

            if(current_menu >= 360 && current_menu <= 369 )
            {
                sprintf(buf,"PLAYERS: %-2d                      ",ud.multimode);
                sprintf((char*)tempbuf,"EPISODE: %-2d / LEVEL: %-2d / SKILL: %-2d",1+ud.volume_number,1+ud.level_number,ud.player_skill);
                mnu_text_c(160, 156, buf, 208,196,172);
                mnu_text_c(160, 168, (char*)tempbuf, 208,196,172);
                if (ud.volume_number == 0 && ud.level_number == 7)
                    mnu_text_c(160, 180, boardfilename, 208,196,172);

                x = strget((320>>1),184,&ud.savegame[current_menu-360][0],19, STRGET_NOECHO );

                if(x == -1)
                {
            //        readsavenames();
                    memcpy(ud.savegame[current_menu-360], ud.baksavegame, sizeof(ud.baksavegame));
                    ps[myconnectindex].gm = MODE_GAME;
                    if(ud.multimode < 2  && ud.recstat != 2)
                    {
                        ready2send = 1;
                        totalclock = ototalclock;
                    }
                    goto DISPLAYNAMES;
                }

                if( x == 1 )
                {
                    if( ud.savegame[current_menu-360][0] == 0 )
                    {
                        KB_FlushKeyboardQueue();
                        cmenu(351);
                    }
                    else
                    {
                        if(ud.multimode > 1)
                            saveplayer(-1-(current_menu-360));
                        else saveplayer(current_menu-360);
                        lastsavedpos = current_menu-360;
                        ps[myconnectindex].gm = MODE_GAME;

                        if(ud.multimode < 2  && ud.recstat != 2)
                        {
                            ready2send = 1;
                            totalclock = ototalclock;
                        }
                        KB_ClearKeyDown(sc_Escape);
                        sound(EXITMENUSOUND);
                    }
                }

                rotatesprite(101<<16,97<<16,65536>>1,512,TILE_SAVESHOT,-32,0,2+4+8+64,0,0,xdim-1,ydim-1);
                mnu_slotlist(340, 100, 15, current_menu-360, ud.savegame, 10);
                rotatesprite((c+67+(int)strlen(&ud.savegame[current_menu-360][0])*4)<<16,(50+12*probey)<<16,32768L-10240,0,SPINNINGNUKEICON+(((totalclock)>>3)%7),0,0,10,0,0,xdim-1,ydim-1);
                break;
            }

           last_threehundred = probey;

          x = probekeys(0,0,0,10,(int[]){sc_1, sc_2, sc_3, sc_4, sc_5, sc_6, sc_7, sc_8, sc_9, sc_0, 0});

          if(current_menu == 300)
          {
              if( ud.savegame[probey][0] )
              {
                  if( lastprobey != probey )
                  {
                     loadpheader(probey,&savehead);
                     lastprobey = probey;
                  }

                  rotatesprite(101<<16,97<<16,65536L>>1,512,TILE_LOADSHOT,-32,0,4+10+64,0,0,xdim-1,ydim-1);
                  sprintf(buf,"PLAYERS: %-2d                      ",savehead.numplr);
                  sprintf((char*)tempbuf,"EPISODE: %-2d / LEVEL: %-2d / SKILL: %-2d",1+savehead.volnum,1+savehead.levnum,savehead.plrskl);
                  mnu_text_c(160, 156, buf, 208,196,172);
                  mnu_text_c(160, 168, (char*)tempbuf, 208,196,172);
                  if (savehead.volnum == 0 && savehead.levnum == 7)
                      mnu_text_c(160, 180, savehead.boardfn, 208,196,172);
              }
              else mnu_text_c(138, 126, "EMPTY", 208,196,172);
          }
          else
          {
              if( ud.savegame[probey][0] )
              {
                  if(lastprobey != probey)
                      loadpheader(probey,&savehead);
                  lastprobey = probey;
                  rotatesprite(101<<16,97<<16,65536L>>1,512,TILE_LOADSHOT,-32,0,4+10+64,0,0,xdim-1,ydim-1);
              }
              else mnu_text_c(138, 126, "EMPTY", 208,196,172);
              sprintf(buf,"PLAYERS: %-2d                      ",ud.multimode);
              sprintf((char*)tempbuf,"EPISODE: %-2d / LEVEL: %-2d / SKILL: %-2d",1+ud.volume_number,1+ud.level_number,ud.player_skill);
              mnu_text_c(160, 156, buf, 208,196,172);
              mnu_text_c(160, 168, (char*)tempbuf, 208,196,172);
              if (ud.volume_number == 0 && ud.level_number == 7)
                  mnu_text_c(160, 180, boardfilename, 208,196,172);
          }

            switch( x )
            {
                case -1:
                    if(current_menu == 300)
                    {
                        if( (ps[myconnectindex].gm&MODE_GAME) != MODE_GAME)
                        {
                            cmenu(0);
                            break;
                        }
                        else
                            ps[myconnectindex].gm &= ~MODE_MENU;
                    }
                    else
                        ps[myconnectindex].gm = MODE_GAME;

                    if(ud.multimode < 2 && ud.recstat != 2)
                    {
                        ready2send = 1;
                        totalclock = ototalclock;
                    }

                    break;
                case 0:
                case 1:
                case 2:
                case 3:
                case 4:
                case 5:
                case 6:
                case 7:
                case 8:
                case 9:
                    if( current_menu == 300)
                    {
                        if( ud.savegame[x][0] )
                            current_menu = (1000+x);
                    }
                    else
                    {
                        memcpy(ud.baksavegame, ud.savegame[x], sizeof(ud.baksavegame));
                        if( ud.savegame[x][0] != 0)
                            current_menu = 2000+x;
                        else
                        {
                            KB_FlushKeyboardQueue();
                            current_menu = (360+x);
                            sprintf(ud.savegame[x], "GAME %d", x + 1);
                            inputloc = strlen(ud.savegame[x]);
                        }
                    }
                    break;
            }

            DISPLAYNAMES:
            mnu_slotlist(340, 100, 15, probey, ud.savegame, 10);
            break;

        case 400:
        case 401:
            if (VOLUMEALL) goto VOLUME_ALL_40x;
            // fall through
        case 402:
        case 403:


            probe(0, 0, 0, 0);

            if(uinfo.dir == dir_West || uinfo.dir == dir_North || KB_KeyPressed( sc_PgUp ))
            {
                KB_ClearKeyDown(sc_PgUp);

                sound(KICK_HIT);
                current_menu--;
                if(current_menu < 400) current_menu = 403;
            }
            else if(uinfo.dir == dir_East || uinfo.dir == dir_South || KB_KeyPressed( sc_PgDn ))
            {
                KB_ClearKeyDown(sc_PgDn);
                sound(KICK_HIT);
                current_menu++;
                if(current_menu > 403) current_menu = 400;
            }

            if(uinfo.button1)
            {
                if(ps[myconnectindex].gm&MODE_GAME)
                    cmenu(50);
                else cmenu(0);
                return;
            }

            flushperms();
            rotatesprite(0,0,65536L,0,ORDERING+current_menu-400,0,0,10+16+64,0,0,xdim-1,ydim-1);

        break;
VOLUME_ALL_40x:


            probe(0, 0, 0, 0);

            if(uinfo.dir == dir_West || uinfo.dir == dir_North || KB_KeyPressed( sc_PgUp ))
            {
                KB_ClearKeyDown(sc_PgUp);

                sound(KICK_HIT);
                current_menu--;
                if(current_menu < 400) current_menu = 401;
            }
            else if(uinfo.dir == dir_East || uinfo.dir == dir_South || KB_KeyPressed( sc_PgDn ))
            {
                KB_ClearKeyDown(sc_PgDn);

                sound(KICK_HIT);
                current_menu++;
                if(current_menu > 401) current_menu = 400;
            }

            if(uinfo.button1)
            {
                if(ps[myconnectindex].gm&MODE_GAME)
                    cmenu(50);
                else cmenu(0);
                return;
            }

            flushperms();
            switch(current_menu)
            {
                case 400:
                    rotatesprite(0,0,65536L,0,TEXTSTORY,0,0,10+16+64, 0,0,xdim-1,ydim-1);
                    break;
                case 401:
                    rotatesprite(0,0,65536L,0,F1HELP,0,0,10+16+64, 0,0,xdim-1,ydim-1);
                    break;
            }

            break;

        case 500:

            {
                static const char *const msg[] = { "ARE YOU SURE YOU WANT TO QUIT?", "(Y/N)" };
                mnu_confirm(msg, 2);
            }

            if(uinfo.button0 || KB_KeyPressed(sc_Y))
            {
                KB_FlushKeyboardQueue();

                if( gamequit == 0 && ( numplayers > 1 ) )
                {
                    if(ps[myconnectindex].gm&MODE_GAME)
                    {
                        gamequit = 1;
                        quittimer = totalclock+120;
                    }
                    else
                    {
                        sendlogoff();
                        gameexit(" ");
                    }
                }
                else if( numplayers < 2 )
                    gameexit(" ");

                if( ( totalclock > quittimer ) && ( gamequit == 1) )
                    gameexit("Timed out.");
            }

            x = probe(0, 0, 0, 0);
            if(x == -1 || KB_KeyPressed(sc_N))
            {
                KB_ClearKeyDown(sc_N);
                quittimer = 0;
                if( ps[myconnectindex].gm&MODE_DEMO )
                    ps[myconnectindex].gm = MODE_DEMO;
                else
                {
                    ps[myconnectindex].gm &= ~MODE_MENU;
                    if(ud.multimode < 2  && ud.recstat != 2)
                    {
                        ready2send = 1;
                        totalclock = ototalclock;
                    }
                }
            }

            break;
        case 501:
            {
                static const char *const msg[] = { "QUIT TO TITLE?", "(Y/N)" };
                mnu_confirm(msg, 2);
            }

            if(uinfo.button0 || KB_KeyPressed(sc_Y))
            {
                KB_FlushKeyboardQueue();
                ps[myconnectindex].gm = MODE_DEMO;
                if(ud.recstat == 1)
                    closedemowrite();
                cmenu(0);
            }

            x = probe(0, 0, 0, 0);

            if(x == -1 || KB_KeyPressed(sc_N))
            {
                ps[myconnectindex].gm &= ~MODE_MENU;
                if(ud.multimode < 2  && ud.recstat != 2)
                {
                    ready2send = 1;
                    totalclock = ototalclock;
                }
            }

            break;

        case 601:
            displayfragbar();
            mnu_title(&ud.user_name[myconnectindex][0]);

            mnu_text_c(320, 100, "WAITING FOR MASTER", 208,196,172);
            mnu_text_c(320, 112, "TO SELECT LEVEL", 208,196,172);

            if(uinfo.button1)
            {
                sound(EXITMENUSOUND);
                cmenu(0);
            }
            break;

        case 602:
            if(menunamecnt == 0)
            {
        //        getfilenames("SUBD");
                getfilenames(".","*.MAP");
                if (menunamecnt == 0)
                    cmenu(600);
            }
            // fall through
        case 603:
            c = (320>>1) - 120;
            displayfragbar();
            mnu_title("USER MAPS");
            for(x=0;x<menunamecnt;x++)
            {
                if(x == fileselect)
                    minitext(15 + (x/15)*54,32 + (x%15)*8,menuname[x],0,26);
                else minitext(15 + (x/15)*54,32 + (x%15)*8,menuname[x],16,26);
            }

            fileselect = probey;
            if (uinfo.dir == dir_West) {
                probey -= 15;
                if(probey < 0) probey += 15;
                else sound(KICK_HIT);
            } else if (uinfo.dir == dir_East) {
                probey += 15;
                if(probey >= menunamecnt)
                    probey -= 15;
                else sound(KICK_HIT);
            }

            onbar = 0;
            x = probe(0,0,0,menunamecnt);

            if(x == -1) cmenu(600);
            else if(x >= 0)
            {
                tempbuf[0] = 8;
                tempbuf[1] = ud.m_level_number = 6;
                tempbuf[2] = ud.m_volume_number = 0;
                tempbuf[3] = ud.m_player_skill+1;

                if(ud.player_skill == 3)
                    ud.m_respawn_monsters = 1;
                else ud.m_respawn_monsters = 0;

                if(ud.m_coop == 0) ud.m_respawn_items = 1;
                else ud.m_respawn_items = 0;

                ud.m_respawn_inventory = 1;

                tempbuf[4] = ud.m_monsters_off;
                tempbuf[5] = ud.m_respawn_monsters;
                tempbuf[6] = ud.m_respawn_items;
                tempbuf[7] = ud.m_respawn_inventory;
                tempbuf[8] = ud.m_coop;
                tempbuf[9] = ud.m_marker;

                x = strlen(menuname[probey]);

                copybufbyte(menuname[probey],tempbuf+10,x);
                copybufbyte(menuname[probey],boardfilename,x+1);

                for(c=connecthead;c>=0;c=connectpoint2[c])
                {
                    if (c != myconnectindex) sendpacket(c,tempbuf,x+10);
                    if ((!networkmode) && (myconnectindex != connecthead)) break; //slaves in M/S mode only send to master
                }

                newgame(ud.m_volume_number,ud.m_level_number,ud.m_player_skill+1);
                if (enterlevel(MODE_GAME)) backtomenu();
            }
            break;

        case 600:
            c = (320>>1) - 120;
            if((ps[myconnectindex].gm&MODE_GAME) != MODE_GAME)
                displayfragbar();
            mnu_title(&ud.user_name[myconnectindex][0]);

            x = probe(c,57-8,16,8);

            switch(x)
            {
                case -1:
                    ud.m_recstat = 0;
                    if(ps[myconnectindex].gm&MODE_GAME) cmenu(50);
                    else cmenu(0);
                    break;
                case 0:
                    ud.m_coop++;
                    if(ud.m_coop == 3) ud.m_coop = 0;
                    break;
                case 1:
if (!VOLUMEONE) {
                    ud.m_volume_number++;
if (PLUTOPAK) {
                    if(ud.m_volume_number > 3) ud.m_volume_number = 0;
} else {
                    if(ud.m_volume_number > 2) ud.m_volume_number = 0;
}
                    if(ud.m_volume_number == 0 && ud.m_level_number > 6)
                        ud.m_level_number = 0;
                    if(ud.m_level_number > 10) ud.m_level_number = 0;
}
                    break;
                case 2:
                    ud.m_level_number++;
if (!VOLUMEONE) {
                    if(ud.m_volume_number == 0 && ud.m_level_number > 6)
                        ud.m_level_number = 0;
} else {
                    if(ud.m_volume_number == 0 && ud.m_level_number > 5)
                        ud.m_level_number = 0;
}
                    if(ud.m_level_number > 10) ud.m_level_number = 0;
                    break;
                case 3:
                    if(ud.m_monsters_off == 1 && ud.m_player_skill > 0)
                        ud.m_monsters_off = 0;

                    if(ud.m_monsters_off == 0)
                    {
                        ud.m_player_skill++;
                        if(ud.m_player_skill > 3)
                        {
                            ud.m_player_skill = 0;
                            ud.m_monsters_off = 1;
                        }
                    }
                    else ud.m_monsters_off = 0;

                    break;

                case 4:
                    if(ud.m_coop == 0)
                        ud.m_marker = !ud.m_marker;
                    break;

                case 5:
                    if(ud.m_coop == 1)
                        ud.m_ffire = !ud.m_ffire;
                    break;

                case 6:
                if (VOLUMEALL) {
                    if(boardfilename[0] == 0) break;

                    tempbuf[0] = 5;
                    tempbuf[1] = ud.m_level_number = 7;
                    tempbuf[2] = ud.m_volume_number = 0;
                    tempbuf[3] = ud.m_player_skill+1;

                    ud.level_number = ud.m_level_number;
                    ud.volume_number = ud.m_volume_number;

                    if( ud.m_player_skill == 3 ) ud.m_respawn_monsters = 1;
                    else ud.m_respawn_monsters = 0;

                    if(ud.m_coop == 0) ud.m_respawn_items = 1;
                    else ud.m_respawn_items = 0;

                    ud.m_respawn_inventory = 1;

                    tempbuf[4] = ud.m_monsters_off;
                    tempbuf[5] = ud.m_respawn_monsters;
                    tempbuf[6] = ud.m_respawn_items;
                    tempbuf[7] = ud.m_respawn_inventory;
                    tempbuf[8] = ud.m_coop;
                    tempbuf[9] = ud.m_marker;
                    tempbuf[10] = ud.m_ffire;

                    for(c=connecthead;c>=0;c=connectpoint2[c])
                    {
                        resetweapons(c);
                        resetinventory(c);
                    }
                    for(c=connecthead;c>=0;c=connectpoint2[c])
                    {
                        if (c != myconnectindex) sendpacket(c,tempbuf,11);
                        if ((!networkmode) && (myconnectindex != connecthead)) break; //slaves in M/S mode only send to master
                    }

                    newgame(ud.m_volume_number,ud.m_level_number,ud.m_player_skill+1);
                    if (enterlevel(MODE_GAME)) backtomenu();

                    return;
                }
                // fall through
                case 7:

                    tempbuf[0] = 5;
                    tempbuf[1] = ud.m_level_number;
                    tempbuf[2] = ud.m_volume_number;
                    tempbuf[3] = ud.m_player_skill+1;

                    if( ud.m_player_skill == 3 ) ud.m_respawn_monsters = 1;
                    else ud.m_respawn_monsters = 0;

                    if(ud.m_coop == 0) ud.m_respawn_items = 1;
                    else ud.m_respawn_items = 0;

                    ud.m_respawn_inventory = 1;

                    tempbuf[4] = ud.m_monsters_off;
                    tempbuf[5] = ud.m_respawn_monsters;
                    tempbuf[6] = ud.m_respawn_items;
                    tempbuf[7] = ud.m_respawn_inventory;
                    tempbuf[8] = ud.m_coop;
                    tempbuf[9] = ud.m_marker;
                    tempbuf[10] = ud.m_ffire;

                    for(c=connecthead;c>=0;c=connectpoint2[c])
                    {
                        resetweapons(c);
                        resetinventory(c);
                    }
                    for(c=connecthead;c>=0;c=connectpoint2[c])
                    {
                        if(c != myconnectindex) sendpacket(c,tempbuf,11);
                        if ((!networkmode) && (myconnectindex != connecthead)) break; //slaves in M/S mode only send to master
                    }

                    newgame(ud.m_volume_number,ud.m_level_number,ud.m_player_skill+1);
                    if (enterlevel(MODE_GAME)) backtomenu();

                    return;

            }

            c += 40;

            if(ud.m_coop==1) gametext(c+70,57-7-9,"COOPERATIVE PLAY",0,2+8+16);
            else if(ud.m_coop==2) gametext(c+70,57-7-9,NAM?"GRUNTMATCH (NO SPAWN)":"DUKEMATCH (NO SPAWN)",0,2+8+16);
            else gametext(c+70,57-7-9,NAM?"GRUNTMATCH (SPAWN)":"DUKEMATCH (SPAWN)",0,2+8+16);

if (VOLUMEONE) {
            gametext(c+70,57+16-7-9,volume_names[ud.m_volume_number],0,2+8+16);
} else {
            gametext(c+70,57+16-7-9,volume_names[ud.m_volume_number],0,2+8+16);
}

            gametext(c+70,57+16+16-7-9,&level_names[11*ud.m_volume_number+ud.m_level_number][0],0,2+8+16);

            if(ud.m_monsters_off == 0 || ud.m_player_skill > 0)
                gametext(c+70,57+16+16+16-7-9,skill_names[ud.m_player_skill],0,2+8+16);
            else gametext(c+70,57+16+16+16-7-9,"NONE",0,2+8+16);

            if(ud.m_coop == 0)
            {
                if(ud.m_marker)
                    gametext(c+70,57+16+16+16+16-7-9,"ON",0,2+8+16);
                else gametext(c+70,57+16+16+16+16-7-9,"OFF",0,2+8+16);
            }

            if(ud.m_coop == 1)
            {
                if(ud.m_ffire)
                    gametext(c+70,57+16+16+16+16+16-7-9,"ON",0,2+8+16);
                else gametext(c+70,57+16+16+16+16+16-7-9,"OFF",0,2+8+16);
            }

            c -= 44;

            menutext(c,57-9,SHX(-2),PHX(-2),"GAME TYPE");

if (VOLUMEONE) {
            sprintf(buf,"EPISODE %d",ud.m_volume_number+1);
            menutext(c,57+16-9,SHX(-3),1,buf);
} else {
            sprintf(buf,"EPISODE %d",ud.m_volume_number+1);
            menutext(c,57+16-9,SHX(-3),PHX(-3),buf);
}

            sprintf(buf,"LEVEL %d",ud.m_level_number+1);
            menutext(c,57+16+16-9,SHX(-4),PHX(-4),buf);
            menutext(c,57+16+16+16-9,SHX(-5),PHX(-5),"MONSTERS");

            if(ud.m_coop == 0)
                menutext(c,57+16+16+16+16-9,SHX(-6),PHX(-6),"MARKERS");
            else
                menutext(c,57+16+16+16+16-9,SHX(-6),1,"MARKERS");

            if(ud.m_coop == 1)
                menutext(c,57+16+16+16+16+16-9,SHX(-6),PHX(-6),"FR. FIRE");
            else menutext(c,57+16+16+16+16+16-9,SHX(-6),1,"FR. FIRE");

if (VOLUMEALL) {
            menutext(c,57+16+16+16+16+16+16-9,SHX(-7),boardfilename[0] == 0,"USER MAP");
            if( boardfilename[0] != 0 )
                gametext(c+70+44,57+16+16+16+16+16,boardfilename,0,2+8+16);
} else {
            menutext(c,57+16+16+16+16+16+16-9,SHX(-7),1,"USER MAP");
}

            menutext(c,57+16+16+16+16+16+16+16-9,SHX(-8),PHX(-8),"START GAME");

            break;
    }

    if( (ps[myconnectindex].gm&MODE_MENU) != MODE_MENU)
    {
        vscrn();
        cameraclock = totalclock;
        cameradist = 65536L;
    }
}

void palto(unsigned char r, unsigned char g, unsigned char b,int e)
{
    int tc;

    setpalettefade(r,g,b,e&127);
    if ((e&128) == 0) {
        nextpage();
        for (tc = totalclock; totalclock < tc + 4; handleevents(), getpackets() );
    }
}


void drawoverheadmap(int cposx, int cposy, int czoom, short cang)
{
        int i, j, k, l, x1, y1, x2=0, y2=0, x3, y3, x4, y4, ox, oy, xoff, yoff;
        int dax, day, cosang, sinang, xspan, yspan, sprx, spry;
        int xrepeat, yrepeat, z1, z2, startwall, endwall, tilenum, daang;
        int xvect, yvect, xvect2, yvect2;
        short p;
        unsigned char col;
        walltype *wal, *wal2;
        spritetype *spr;

        xvect = sintable[(-cang)&2047] * czoom;
        yvect = sintable[(1536-cang)&2047] * czoom;
        xvect2 = mulscale16(xvect,yxaspect);
        yvect2 = mulscale16(yvect,yxaspect);

                //Draw red lines
        for(i=0;i<numsectors;i++)
        {
                if (!(show2dsector[i>>3]&(1<<(i&7)))) continue;

                startwall = sector[i].wallptr;
                endwall = sector[i].wallptr + sector[i].wallnum;

                z1 = sector[i].ceilingz; z2 = sector[i].floorz;

                for(j=startwall,wal=&wall[startwall];j<endwall;j++,wal++)
                {
                        k = wal->nextwall; if (k < 0) continue;

                        //if ((show2dwall[j>>3]&(1<<(j&7))) == 0) continue;
                        //if ((k > j) && ((show2dwall[k>>3]&(1<<(k&7))) > 0)) continue;

                        if (sector[wal->nextsector].ceilingz == z1)
                                if (sector[wal->nextsector].floorz == z2)
                                        if (((wal->cstat|wall[wal->nextwall].cstat)&(16+32)) == 0) continue;

                        col = 139; //red
                        if ((wal->cstat|wall[wal->nextwall].cstat)&1) col = 234; //magenta

                        if (!(show2dsector[wal->nextsector>>3]&(1<<(wal->nextsector&7))))
                                col = 24;
            else continue;

                        ox = wal->x-cposx; oy = wal->y-cposy;
                        x1 = dmulscale16(ox,xvect,-oy,yvect)+(xdim<<11);
                        y1 = dmulscale16(oy,xvect2,ox,yvect2)+(ydim<<11);

                        wal2 = &wall[wal->point2];
                        ox = wal2->x-cposx; oy = wal2->y-cposy;
                        x2 = dmulscale16(ox,xvect,-oy,yvect)+(xdim<<11);
                        y2 = dmulscale16(oy,xvect2,ox,yvect2)+(ydim<<11);

                        drawline256(x1,y1,x2,y2,col);
                }
        }

                //Draw sprites
        k = ps[screenpeek].i;
        for(i=0;i<numsectors;i++)
        {
                if (!(show2dsector[i>>3]&(1<<(i&7)))) continue;
                for(j=headspritesect[i];j>=0;j=nextspritesect[j])
                        //if ((show2dsprite[j>>3]&(1<<(j&7))) > 0)
                        {
                spr = &sprite[j];

                if (j == k || (spr->cstat&0x8000) || spr->cstat == 257 || spr->xrepeat == 0) continue;

                                col = 71; //cyan
                                if (spr->cstat&1) col = 234; //magenta

                                sprx = spr->x;
                                spry = spr->y;

                if( (spr->cstat&257) != 0) switch (spr->cstat&48)
                                {
                    case 0: break;

                                                ox = sprx-cposx; oy = spry-cposy;
                                                x1 = dmulscale16(ox,xvect,-oy,yvect);
                                                y1 = dmulscale16(oy,xvect2,ox,yvect2);

                                                ox = (sintable[(spr->ang+512)&2047]>>7);
                                                oy = (sintable[(spr->ang)&2047]>>7);
                                                x2 = dmulscale16(ox,xvect,-oy,yvect);
                                                y2 = dmulscale16(oy,xvect,ox,yvect);

                                                x3 = mulscale16(x2,yxaspect);
                                                y3 = mulscale16(y2,yxaspect);

                                                drawline256(x1-x2+(xdim<<11),y1-y3+(ydim<<11),
                                                                                x1+x2+(xdim<<11),y1+y3+(ydim<<11),col);
                                                drawline256(x1-y2+(xdim<<11),y1+x3+(ydim<<11),
                                                                                x1+x2+(xdim<<11),y1+y3+(ydim<<11),col);
                                                drawline256(x1+y2+(xdim<<11),y1-x3+(ydim<<11),
                                                                                x1+x2+(xdim<<11),y1+y3+(ydim<<11),col);
                        break;

                                        case 16:
                        if( spr->picnum == LASERLINE )
                        {
                            x1 = sprx; y1 = spry;
                            tilenum = spr->picnum;
                            xoff = (int)((signed char)((picanm[tilenum]>>8)&255))+((int)spr->xoffset);
                            if ((spr->cstat&4) > 0) xoff = -xoff;
                            k = spr->ang; l = spr->xrepeat;
                            dax = sintable[k&2047]*l; day = sintable[(k+1536)&2047]*l;
                            l = tilesizx[tilenum]; k = (l>>1)+xoff;
                            x1 -= mulscale16(dax,k); x2 = x1+mulscale16(dax,l);
                            y1 -= mulscale16(day,k); y2 = y1+mulscale16(day,l);

                            ox = x1-cposx; oy = y1-cposy;
                            x1 = dmulscale16(ox,xvect,-oy,yvect);
                            y1 = dmulscale16(oy,xvect2,ox,yvect2);

                            ox = x2-cposx; oy = y2-cposy;
                            x2 = dmulscale16(ox,xvect,-oy,yvect);
                            y2 = dmulscale16(oy,xvect2,ox,yvect2);

                            drawline256(x1+(xdim<<11),y1+(ydim<<11),
                                                                                x2+(xdim<<11),y2+(ydim<<11),col);
                        }

                        break;

                    case 32:

                                                tilenum = spr->picnum;
                                                xoff = (int)((signed char)((picanm[tilenum]>>8)&255))+((int)spr->xoffset);
                                                yoff = (int)((signed char)((picanm[tilenum]>>16)&255))+((int)spr->yoffset);
                                                if ((spr->cstat&4) > 0) xoff = -xoff;
                                                if ((spr->cstat&8) > 0) yoff = -yoff;

                                                k = spr->ang;
                                                cosang = sintable[(k+512)&2047]; sinang = sintable[k];
                                                xspan = tilesizx[tilenum]; xrepeat = spr->xrepeat;
                                                yspan = tilesizy[tilenum]; yrepeat = spr->yrepeat;

                                                dax = ((xspan>>1)+xoff)*xrepeat; day = ((yspan>>1)+yoff)*yrepeat;
                                                x1 = sprx + dmulscale16(sinang,dax,cosang,day);
                                                y1 = spry + dmulscale16(sinang,day,-cosang,dax);
                                                l = xspan*xrepeat;
                                                x2 = x1 - mulscale16(sinang,l);
                                                y2 = y1 + mulscale16(cosang,l);
                                                l = yspan*yrepeat;
                                                k = -mulscale16(cosang,l); x3 = x2+k; x4 = x1+k;
                                                k = -mulscale16(sinang,l); y3 = y2+k; y4 = y1+k;

                                                ox = x1-cposx; oy = y1-cposy;
                                                x1 = dmulscale16(ox,xvect,-oy,yvect);
                                                y1 = dmulscale16(oy,xvect2,ox,yvect2);

                                                ox = x2-cposx; oy = y2-cposy;
                                                x2 = dmulscale16(ox,xvect,-oy,yvect);
                                                y2 = dmulscale16(oy,xvect2,ox,yvect2);

                                                ox = x3-cposx; oy = y3-cposy;
                                                x3 = dmulscale16(ox,xvect,-oy,yvect);
                                                y3 = dmulscale16(oy,xvect2,ox,yvect2);

                                                ox = x4-cposx; oy = y4-cposy;
                                                x4 = dmulscale16(ox,xvect,-oy,yvect);
                                                y4 = dmulscale16(oy,xvect2,ox,yvect2);

                                                drawline256(x1+(xdim<<11),y1+(ydim<<11),
                                                                                x2+(xdim<<11),y2+(ydim<<11),col);

                                                drawline256(x2+(xdim<<11),y2+(ydim<<11),
                                                                                x3+(xdim<<11),y3+(ydim<<11),col);

                                                drawline256(x3+(xdim<<11),y3+(ydim<<11),
                                                                                x4+(xdim<<11),y4+(ydim<<11),col);

                                                drawline256(x4+(xdim<<11),y4+(ydim<<11),
                                                                                x1+(xdim<<11),y1+(ydim<<11),col);

                                                break;
                                }
                        }
        }

                //Draw white lines
        for(i=0;i<numsectors;i++)
        {
                if (!(show2dsector[i>>3]&(1<<(i&7)))) continue;

                startwall = sector[i].wallptr;
                endwall = sector[i].wallptr + sector[i].wallnum;

                k = -1;
                for(j=startwall,wal=&wall[startwall];j<endwall;j++,wal++)
                {
                        if (wal->nextwall >= 0) continue;

                        //if ((show2dwall[j>>3]&(1<<(j&7))) == 0) continue;

                        if (tilesizx[wal->picnum] == 0) continue;
                        if (tilesizy[wal->picnum] == 0) continue;

                        if (j == k)
                                { x1 = x2; y1 = y2; }
                        else
                        {
                                ox = wal->x-cposx; oy = wal->y-cposy;
                                x1 = dmulscale16(ox,xvect,-oy,yvect)+(xdim<<11);
                                y1 = dmulscale16(oy,xvect2,ox,yvect2)+(ydim<<11);
                        }

                        k = wal->point2; wal2 = &wall[k];
                        ox = wal2->x-cposx; oy = wal2->y-cposy;
                        x2 = dmulscale16(ox,xvect,-oy,yvect)+(xdim<<11);
                        y2 = dmulscale16(oy,xvect2,ox,yvect2)+(ydim<<11);

                        drawline256(x1,y1,x2,y2,24);
                }
        }

         for(p=connecthead;p >= 0;p=connectpoint2[p])
         {
          if(ud.scrollmode && p == screenpeek) continue;

          ox = sprite[ps[p].i].x-cposx; oy = sprite[ps[p].i].y-cposy;
                  daang = (sprite[ps[p].i].ang-cang)&2047;
                  if (p == screenpeek) { ox = 0; oy = 0; daang = 0; }
                  x1 = mulscale16(ox,xvect) - mulscale16(oy,yvect);
                  y1 = mulscale16(oy,xvect2) + mulscale16(ox,yvect2);

          if(p == screenpeek || ud.coop == 1 )
          {
                if(sprite[ps[p].i].xvel > 16 && ps[p].on_ground)
                    i = APLAYERTOP+((totalclock>>4)&3);
                else
                    i = APLAYERTOP;

                j = klabs(ps[p].truefz-ps[p].posz)>>8;
                j = mulscale16(czoom*(sprite[ps[p].i].yrepeat+j),yxaspect);

                if(j < 22000) j = 22000;
                else if(j > (65536<<1)) j = (65536<<1);

                rotatesprite((x1<<4)+(xdim<<15),(y1<<4)+(ydim<<15),j,
                    daang,i,sprite[ps[p].i].shade,sprite[ps[p].i].pal,
                    (sprite[ps[p].i].cstat&2)>>1,windowx1,windowy1,windowx2,windowy2);
          }
         }
}



void endanimsounds(int fr)
{
    switch(ud.volume_number)
    {
        case 0:break;
        case 1:
            switch(fr)
            {
                case 1:
                    sound(WIND_AMBIENCE);
                    break;
                case 26:
                    sound(ENDSEQVOL2SND1);
                    break;
                case 36:
                    sound(ENDSEQVOL2SND2);
                    break;
                case 54:
                    sound(THUD);
                    break;
                case 62:
                    sound(ENDSEQVOL2SND3);
                    break;
                case 75:
                    sound(ENDSEQVOL2SND4);
                    break;
                case 81:
                    sound(ENDSEQVOL2SND5);
                    break;
                case 115:
                    sound(ENDSEQVOL2SND6);
                    break;
                case 124:
                    sound(ENDSEQVOL2SND7);
                    break;
            }
            break;
        case 2:
            switch(fr)
            {
                case 1:
                    sound(WIND_REPEAT);
                    break;
                case 98:
                    sound(DUKE_GRUNT);
                    break;
                case 82+20:
                    sound(THUD);
                    sound(SQUISHED);
                    break;
                case 104+20:
                    sound(ENDSEQVOL3SND3);
                    break;
                case 114+20:
                    sound(ENDSEQVOL3SND2);
                    break;
                case 158:
                    sound(PIPEBOMB_EXPLODE);
                    break;
            }
            break;
    }
}

void logoanimsounds(int fr)
{
    switch(fr)
    {
        case 1:
            sound(FLY_BY);
            break;
        case 19:
            sound(PIPEBOMB_EXPLODE);
            break;
    }
}

void intro4animsounds(int fr)
{
    switch(fr)
    {
        case 1:
            sound(INTRO4_B);
            break;
        case 12:
        case 34:
            sound(SHORT_CIRCUIT);
            break;
        case 18:
            sound(INTRO4_5);
            break;
    }
}

void first4animsounds(int fr)
{
    switch(fr)
    {
        case 1:
            sound(INTRO4_1);
            break;
        case 12:
            sound(INTRO4_2);
            break;
        case 7:
            sound(INTRO4_3);
            break;
        case 26:
            sound(INTRO4_4);
            break;
    }
}

void intro42animsounds(int fr)
{
    switch(fr)
    {
        case 10:
            sound(INTRO4_6);
            break;
    }
}




void endanimvol41(int fr)
{
    switch(fr)
    {
        case 3:
            sound(DUKE_UNDERWATER);
            break;
        case 35:
            sound(VOL4ENDSND1);
            break;
    }
}

void endanimvol42(int fr)
{
    switch(fr)
    {
        case 11:
            sound(DUKE_UNDERWATER);
            break;
        case 20:
            sound(VOL4ENDSND1);
            break;
        case 39:
            sound(VOL4ENDSND2);
            break;
        case 50:
            FX_StopAllSounds();
            break;
    }
}

void endanimvol43(int fr)
{
    switch(fr)
    {
        case 1:
            sound(BOSS4_DEADSPEECH);
            break;
        case 40:
            sound(VOL4ENDSND1);
            sound(DUKE_UNDERWATER);
            break;
        case 50:
            sound(BIGBANG);
            break;
    }
}


/*
 * BACKGROUND ANIMATION for the startup wait.
 *
 * playanm() above owns the frame timing itself and blocks; that is right for
 * a cutscene and useless for a load, because the load is what holds the CPU.
 * So this is the same ANM machinery inverted: whoever is doing the slow work
 * calls anmbg_step() as often as it can (mag16's chunk hook, once per 256 KB
 * of the ~250 MB payload read), and a frame is drawn when one is due.
 *
 * Paced on getticks(), NOT totalclock: totalclock only advances inside
 * sampletimer(), which nothing calls during a blocking Read(), so a
 * totalclock-paced loop would stand still for the whole load -- exactly the
 * thing being fixed.
 *
 * The animation LOOPS while the work lasts. Silent by design: the sound
 * system is not up this early in Startup().
 */
static int anmbg_active, anmbg_frame, anmbg_frames;
static unsigned int anmbg_last, anmbg_ms;
static unsigned char *anmbg_buf;
static unsigned char *anmbg_tile;	/* the frame, transposed to column-major */
static unsigned char anmbg_pal[768];	/* the ANM's own palette, kept for the
					   per-frame swap around the text */

/*
 * The big font at an arbitrary scale, centred, one line. menutext() draws it
 * at 1:1 only, and "WARMING UP TEXTURE CACHE 47%" at 1:1 is wider than the
 * 320-unit screen, so it wrapped. Same glyph mapping as menutext(), one zoom
 * factor, and the width is measured first so the line can be centred and
 * fitted to a target width.
 */
/*
 * BIGALPHANUM has no '%'. Spelling it "PERCENT" was worse, so that one glyph
 * comes from the SMALL font (STARTALPHANUM covers ASCII from '!' up, so '%'
 * is simply in range) drawn at twice the zoom, which puts it within a pixel
 * of the big font's cap height. `small` tells the drawer which it got.
 */
static int anmbg_glyph(char c, int *small)
{
    if (small) *small = 0;
    if (c >= '0' && c <= '9') return c - '0' + BIGALPHANUM - 10;
    if (c >= 'a' && c <= 'z') return toupper(c) - 'A' + BIGALPHANUM;
    if (c >= 'A' && c <= 'Z') return c - 'A' + BIGALPHANUM;
    switch (c) {
        case '-': return BIGALPHANUM - 11;
        case '.': return BIGPERIOD;
        case ',': return BIGCOMMA;
        case '!': return BIGX;
        case '\'': return BIGAPPOS;
        case '?': return BIGQ;
        case ';': return BIGSEMI;
        case ':': return BIGCOLIN;
        case '%':
            if (small) *small = 1;
            return '%' - '!' + STARTALPHANUM;
        default: return -1;
    }
}

#define ANMBG_SMALLZOOM 2	/* the small font at 2x matches the big one */

/* Line width in the font's own units, at 1:1. */
static int anmbg_textw(const char *t)
{
    int w = 0, ac, sm;

    for (; *t; t++) {
        ac = anmbg_glyph(*t, &sm);
        if (ac < 0) w += 5;
        else w += sm ? tilesizx[ac] * ANMBG_SMALLZOOM : tilesizx[ac];
    }
    return w;
}

/*
 * One centred line at a FIXED zoom. The zoom comes from `refw` -- the width of
 * the longest string this line will ever hold -- and not from the current
 * text: measuring the current text made the whole line rescale every time a
 * digit was added, so it visibly breathed wider and narrower while loading.
 */
static void anmbg_bigtext(int y, int targetw, int refw, const char *t)
{
    const char *p;
    int x, zoom, ac, sm, z;

    if (refw < 1) return;
    zoom = (targetw << 16) / refw;
    if (zoom > 65536) zoom = 65536;
    x = (320 - ((anmbg_textw(t) * zoom) >> 16)) >> 1;

    for (p = t; *p; p++) {
        ac = anmbg_glyph(*p, &sm);
        if (ac < 0) { x += (5 * zoom) >> 16; continue; }
        z = sm ? zoom * ANMBG_SMALLZOOM : zoom;
        rotatesprite(x<<16, y<<16, z, 0, ac, 0, 0, 10+16,
            0, 0, xdim-1, ydim-1);
        x += (tilesizx[ac] * z) >> 16;
    }
}

int anmbg_begin(const char *fn, int frame_ms)
{
    int32 handle;
    int length, i, j;
    unsigned char *palptr, palbuf[768];

    anmbg_active = 0;
    handle = kopen4load((char *)fn, 0);
    if (handle == -1) return 0;
    length = kfilelength(handle);

    walock[TILE_ANIM] = 219 + 5;
    allocache((void **)&anmbg_buf, length, &walock[TILE_ANIM]);
    /*
     * 320x200, the ANM's real shape, drawn UNROTATED.
     *
     * This used to declare the tile 200x320 and draw it at angle 512, using
     * a 90-degree rotation to compensate for ART tiles being column-major
     * while the ANM frame buffer is row-major -- zero copy, but it put
     * rotatesprite on its general transform path: per-pixel fixed-point
     * mapping over 230400 screen pixels. Measured at ~39 ms a frame, which
     * is a whole game frame's worth of work, and the animation is drawn once
     * per 256 KB of the payload read -- 45 s of the 125 s load (measured:
     * 124644 ms against 79463 ms with the animation frozen).
     *
     * Transposing into a properly shaped tile costs one pass over 64000
     * bytes and lets the blit go down the unrotated path instead.
     */
    tilesizx[TILE_ANIM] = 320;
    tilesizy[TILE_ANIM] = 200;
    anmbg_tile = (unsigned char *)Bmalloc(320 * 200);
    if (!anmbg_tile) { kclose(handle); walock[TILE_ANIM] = 1; return 0; }
    kread(handle, anmbg_buf, length);
    kclose(handle);

    ANIM_LoadAnim(anmbg_buf);
    anmbg_frames = ANIM_NumFrames();
    if (anmbg_frames < 2) { ANIM_FreeAnim(); walock[TILE_ANIM] = 1; return 0; }

    palptr = ANIM_GetPalette();
    for (i = 0; i < 256; i++) {
        j = i * 3;
        palbuf[j+0] = (palptr[j+0]>>2);
        palbuf[j+1] = (palptr[j+1]>>2);
        palbuf[j+2] = (palptr[j+2]>>2);
    }
    Bmemcpy(anmbg_pal, palbuf, sizeof(anmbg_pal));
    /*
     * anmbg_pal, NOT palbuf: setgamepalette() STORES the pointer it is given
     * (player->palette = pal), so handing it a local left ps[].palette
     * pointing into dead stack for the rest of the session -- and
     * displayrest()'s restorepalette path does setgamepalette(pp,
     * pp->palette, 0), which then installs 768 bytes of whatever is on the
     * stack by then. anmbg_pal is static and outlives the call.
     */
    setgamepalette(&ps[myconnectindex], anmbg_pal, 2);

    anmbg_frame = 1;
    anmbg_ms = (frame_ms > 0) ? (unsigned int)frame_ms : 80u;
    anmbg_last = 0;
    anmbg_active = 1;
    return 1;
}

void anmbg_step(void)
{
    unsigned int now;

    if (!anmbg_active) return;
    now = getticks();
    if (anmbg_last && now - anmbg_last < anmbg_ms) return;
    anmbg_last = now;

    if (anmbg_frame >= anmbg_frames) anmbg_frame = 1;   /* loop while loading */
    {
        /*
         * Transpose the row-major ANM frame into the column-major order ART
         * tiles use, so the blit below needs no rotation. Walk the SOURCE
         * linearly -- it is the 64000-byte side, and reading it in order
         * keeps the strided access on the write side only.
         */
        const unsigned char *src = (const unsigned char *)ANIM_DrawFrame(anmbg_frame);
        unsigned char *dst = anmbg_tile;
        int x, y;

        for (y = 0; y < 200; y++) {
            unsigned char *d = dst + y;
            for (x = 0; x < 320; x++) { *d = *src++; d += 200; }
        }
        waloff[TILE_ANIM] = (intptr_t)anmbg_tile;
    }
    clearallviews(0);
    rotatesprite(0<<16,0<<16,65536L,0,TILE_ANIM,0,0,2+8+16+64,
        0,0,xdim-1,ydim-1);
    /*
     * Say what the wait is FOR, in the game's own big font: the phase mag16
     * is in and how far through the payload it is. The percentage is real --
     * it comes from the byte counters the chunked reads keep, not a timer.
     * Safe to draw here because the caller holds mag16_nolazy and has the
     * 2D span-IR off, so this goes down the CPU path and cannot build a font
     * sheet against the animation's palette.
     */
    {
        extern unsigned long mag16_load_total, mag16_load_done;
        extern const char *mag16_load_what;
#define ANMBG_CELLS 20
        char t[64], bar[ANMBG_CELLS + 1];
        int i, fill = 0;
        /* All cells are 'I' or '.', which differ in width, so the reference
           is an all-'I' line: the widest the bar can ever be. */
        static int anmbg_barrefw;

        if (!anmbg_barrefw) {
            char ref[ANMBG_CELLS + 1];
            for (i = 0; i < ANMBG_CELLS; i++) ref[i] = 'I';
            ref[ANMBG_CELLS] = 0;
            anmbg_barrefw = anmbg_textw(ref);
        }

        if (mag16_load_what && mag16_load_total) {
            /*
             * Divide FIRST. `done * 100` overflows 32 bits at 42 MB and the
             * payloads here are 182 MB and 68 MB, so the multiply-then-divide
             * form wrapped and the percentage jumped about -- which is what
             * the owner saw. total/100 is ~1.8 MB, nowhere near the limit.
             */
            /*
             * Cells straight from bytes, one divide, no percentage in
             * between: going via a truncated percentage left the bar one
             * cell short at the end. Divide FIRST -- done * CELLS overflows
             * 32 bits well before these payload sizes.
             */
            unsigned long unit = mag16_load_total / ANMBG_CELLS;

            fill = unit ? (int)(mag16_load_done / unit) : ANMBG_CELLS;
            if (fill > ANMBG_CELLS) fill = ANMBG_CELLS;
            Bsnprintf(t, sizeof(t), "WARMING UP %s", mag16_load_what);
        } else
            Bstrcpy(t, "WARMING UP THE CACHE");

        /*
         * A bar of FIXED cell count, so it cannot resize as it fills, built
         * from glyphs BIGALPHANUM actually HAS: 'I' filled, '.' empty.
         * '[', ']', '#' and '%' have no big-font glyph at all -- borrowing
         * them from the small font at double zoom was tried and left the
         * screen grey, so this stays on the one path already proven on the
         * hardware.
         */
        for (i = 0; i < ANMBG_CELLS; i++) bar[i] = (i < fill) ? 'I' : '.';
        bar[ANMBG_CELLS] = 0;

        /*
         * THE PALETTE HAS TO CHANGE FOR THE TEXT. The animation installs its
         * own palette, and the big font's pixels are indices -- under the
         * ANM's palette they came out as unreadable mud. In RGB565 the
         * palette is only a conversion table AT DRAW TIME: the animation's
         * pixels are already real colours in the frame, so swapping to the
         * game palette here recolours nothing that is already drawn and
         * gives the font the colours it was authored for. Swapped back
         * before the next frame's ANM blit.
         */
        setgamepalette(&ps[myconnectindex], palette, 0);
        /* Reference widths: the longest string each line can hold, so the
           zoom is constant for the whole load and neither line breathes as
           the text or the fill changes. */
        anmbg_bigtext(160, 230,
            anmbg_textw("WARMING UP HIGH DETAIL ART"), t);
        anmbg_bigtext(184, 210, anmbg_barrefw, bar);
        setgamepalette(&ps[myconnectindex], anmbg_pal, 2);
    }
    nextpage();
    anmbg_frame++;
}

void anmbg_end(void)
{
    if (!anmbg_active) return;
    anmbg_active = 0;
    ANIM_FreeAnim();
    walock[TILE_ANIM] = 1;
    if (anmbg_tile) { Bfree(anmbg_tile); anmbg_tile = NULL; }
    /* The ANM installed its own palette; hand the game's back. */
    setgamepalette(&ps[myconnectindex], palette, 0);
}

void playanm(const char *fn,char t)
{
    unsigned char *animbuf, *palptr, palbuf[768];
    int i, j, length=0, numframes=0;
    int32 handle=-1;
    UserInput uinfo;

//    return;

    if(t != 7 && t != 9 && t != 10 && t != 11)
        KB_FlushKeyboardQueue();

    uinfo.dir = dir_None;
    uinfo.button0 = uinfo.button1 = FALSE;
    
    handle = kopen4load(fn,0);
    if(handle == -1) return;
    length = kfilelength(handle);

    walock[TILE_ANIM] = 219+t;

    allocache((void **)&animbuf,length,&walock[TILE_ANIM]);

    tilesizx[TILE_ANIM] = 200;
    tilesizy[TILE_ANIM] = 320;

    kread(handle,animbuf,length);
    kclose(handle);

    ANIM_LoadAnim (animbuf);
    numframes = ANIM_NumFrames();

    palptr = ANIM_GetPalette();
    for(i=0;i<256;i++)
    {
        j = i*3;
        palbuf[j+0] = (palptr[j+0]>>2);
        palbuf[j+1] = (palptr[j+1]>>2);
        palbuf[j+2] = (palptr[j+2]>>2);
    }

    setgamepalette(&ps[myconnectindex],palbuf,2);

    ototalclock = totalclock + 10;

    for(i=1;i<numframes;i++)
    {
        while(totalclock < ototalclock)
        {
            handleevents();
            getpackets();
            CONTROL_GetUserInput(&uinfo);
            if( KB_KeyWaiting() || uinfo.button0 || uinfo.button1 )
                goto ENDOFANIMLOOP;
        }

        if(t == 10) ototalclock += 14;
        else if(t == 9) ototalclock += 10;
        else if(t == 7) ototalclock += 18;
        else if(t == 6) ototalclock += 14;
        else if(t == 5) ototalclock += 9;
        else if(ud.volume_number == 3) ototalclock += 10;
        else if(ud.volume_number == 2) ototalclock += 10;
        else if(ud.volume_number == 1) ototalclock += 18;
        else                           ototalclock += 10;

        waloff[TILE_ANIM] = (intptr_t)(ANIM_DrawFrame(i));
        clearallviews(0);
        rotatesprite(0<<16,0<<16,65536L,512,TILE_ANIM,0,0,2+4+8+16+64, 0,0,xdim-1,ydim-1);
        nextpage();

        if(t == 8) endanimvol41(i);
        else if(t == 10) endanimvol42(i);
        else if(t == 11) endanimvol43(i);
        else if(t == 9) intro42animsounds(i);
        else if(t == 7) intro4animsounds(i);
        else if(t == 6) first4animsounds(i);
        else if(t == 5) logoanimsounds(i);
        else if(t < 4) endanimsounds(i);
    }

    ENDOFANIMLOOP:

    CONTROL_ClearUserInput(&uinfo);
    ANIM_FreeAnim ();
    walock[TILE_ANIM] = 1;
}

/*
 * vim:ts=4:sw=4:tw=8:enc=utf-8:
 */

