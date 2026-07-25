// WL_MAIN.C

#ifdef _WIN32
    #include <io.h>
#else
    #include <unistd.h>
#endif

#include <stddef.h>         /* offsetof: the actor record image stops at next/prev */

#include "wl_def.h"
#include "wl_atmos.h"
#include "wolf_video.h"
#include "wl_fixmath.h"
#include "wolf_save.h"      /* saved games live in backup RAM, not a FILE* */


/*
=============================================================================

                             WOLFENSTEIN 3-D

                        An Id Software production

                             by John Carmack

=============================================================================
*/

/* PC-FX: the DOS-era id Software `signon` pre-title splash bitmap (src/
 * signon.c) is not built or drawn -- boot goes straight to the Wolfenstein
 * title (see SignonScreen below). */

/*
=============================================================================

                             LOCAL CONSTANTS

=============================================================================
*/


#define FOCALLENGTH     (0x5700l)               // in global coordinates
#define VIEWGLOBAL      0x10000                 // globals visable flush to wall

#define VIEWWIDTH       256                     // size of view window
#define VIEWHEIGHT      144

/*
=============================================================================

                            GLOBAL VARIABLES

=============================================================================
*/

char    str[80];
int     dirangle[9] = {0,ANGLES/8,2*ANGLES/8,3*ANGLES/8,4*ANGLES/8,
                       5*ANGLES/8,6*ANGLES/8,7*ANGLES/8,ANGLES};

//
// proejection variables
//
fixed    focallength;
unsigned screenofs;
int      viewscreenx, viewscreeny;
int      viewwidth;
int      viewheight;
short    centerx,centery;
int      shootdelta;           // pixels away from centerx a target can be
fixed    scale;
int32_t  heightnumerator;


boolean startgame;
boolean loadedgame;
int     mouseadjustment;

char    configdir[256] = "";
char    configname[13] = "config.";

//
// Command line parameter variables
//
boolean param_debugmode = false;
boolean param_nowait = false;
int     param_difficulty = 1;           // default is "normal"
/* -1 is the Wolf4SDL default -- "don't auto-launch a level", fall through to
 * the DOS-era main menu (US_ControlPanel/DrawMainMenu) to pick one. Menu
 * layout (WL_SX/WL_SY in wl_menu.h) is rescaled for this port's screen, and
 * menu/title text now renders via a reconstructed fontstruct (id_ca.c's
 * CAL_SetupGrFile, from the boot pack's per-glyph FONTGLYPH lumps -- see
 * id_vh.c's VWB_DrawPropString), so the full boot -> title -> menu ->
 * difficulty -> gameplay flow is navigable and legible. */
#ifdef WOLF_PCFX_BENCH_MAP1
/* Dev/benchmark-only: skip title/menu entirely and boot straight into E1M1
 * gameplay (see DemoLoop()'s param_tedlevel!=-1 path below), so a headless
 * run can drive movement input against a reproducible frame 0 = "in
 * gameplay" instead of needing to script menu navigation first. Off unless
 * built with EXTRA=-DWOLF_PCFX_BENCH_MAP1 / BENCH=1 (see Makefile). */
int     param_tedlevel = 0;
#else
int     param_tedlevel = -1;
#endif
int     param_joystickindex = 0;
int     param_audiobuffer = DEFAULT_AUDIO_BUFFER_SIZE;

#if defined(_arch_dreamcast)
int     param_joystickhat = 0;
int     param_samplerate = 11025;       // higher samplerates result in "out of memory"
#elif defined(GP2X_940)
int     param_joystickhat = -1;
int     param_samplerate = 11025;       // higher samplerates result in "out of memory"
#else
int     param_joystickhat = -1;
int     param_samplerate = 44100;
#endif

int     param_mission = 0;
boolean param_goodtimes = false;
boolean param_ignorenumchunks = false;

/*
=============================================================================

                            LOCAL VARIABLES

=============================================================================
*/


/*
====================
=
= ReadConfig
=
====================
*/

void ReadConfig(void)
{
    /* PC-FX: the three device bytes the original stored here (SoundMode,
     * MusicMode, DigiMode) are gone -- there is one sound path and no device
     * to pick, see src/id_sd.h. The slots keep their place and their width in
     * the file so the layout after them does not shift; they now hold the two
     * volumes, with the third left as padding. */
    byte  sfxvol;
    byte  musvol;
    byte  unused;
    FILE *file;

    char configpath[300];

#ifdef _arch_dreamcast
    DC_LoadFromVMU(configname);
#endif

    if (configdir[0])
        snprintf (configpath, sizeof(configpath), "%s/%s", configdir, configname);
    else
        snprintf (configpath,sizeof(configpath),"%s",configname);

    file = fopen(configpath,"rb");

    if (file)
    {
        //
        // valid config file
        //
        word tmp;
        fread (&tmp,sizeof(tmp),1,file);

        if (tmp!=0xfefa)
        {
            fclose (file);
            goto noconfig;
        }

        fread (Scores,sizeof(Scores),1,file);

        fread (&sfxvol,sizeof(sfxvol),1,file);
        fread (&musvol,sizeof(musvol),1,file);
        fread (&unused,sizeof(unused),1,file);

        fread (&mouseenabled,sizeof(mouseenabled),1,file);
        fread (&joystickenabled,sizeof(joystickenabled),1,file);
        boolean dummyJoypadEnabled;
        fread (&dummyJoypadEnabled,sizeof(dummyJoypadEnabled),1,file);
        boolean dummyJoystickProgressive;
        fread (&dummyJoystickProgressive,sizeof(dummyJoystickProgressive),1,file);
        int dummyJoystickPort = 0;
        fread (&dummyJoystickPort,sizeof(dummyJoystickPort),1,file);

        fread (dirscan,sizeof(dirscan),1,file);
        fread (buttonscan,sizeof(buttonscan),1,file);
        fread (buttonmouse,sizeof(buttonmouse),1,file);
        fread (buttonjoy,sizeof(buttonjoy),1,file);

        fread (&viewsize,sizeof(viewsize),1,file);
        fread (&mouseadjustment,sizeof(mouseadjustment),1,file);

        fclose (file);

        // make sure values are correct

        if (sfxvol > SD_MAX_VOLUME) sfxvol = SD_MAX_VOLUME;
        if (musvol > SD_MAX_VOLUME) musvol = SD_MAX_VOLUME;

        if(mouseenabled) mouseenabled=true;
        if(joystickenabled) joystickenabled=true;

        if (!MousePresent)
            mouseenabled = false;
        if (!IN_JoyPresent())
            joystickenabled = false;

        if(mouseadjustment<0) mouseadjustment=0;
        else if(mouseadjustment>9) mouseadjustment=9;

        if(viewsize<4) viewsize=4;
        else if(viewsize>21) viewsize=21;

        MainItems.curpos=0;
    }
    else
    {
        //
        // no config file, so select by hardware
        //
noconfig:
        sfxvol = SD_MAX_VOLUME;
        musvol = SD_MAX_VOLUME;

        if (MousePresent)
            mouseenabled = true;

        if (IN_JoyPresent())
            joystickenabled = true;

        viewsize = 19;                          // start with a good size
        mouseadjustment=5;
    }

    SD_SetSfxVolume (sfxvol);
    SD_SetMusicVolume (musvol);
}

/*
====================
=
= WriteConfig
=
====================
*/

void WriteConfig(void)
{
    char configpath[300];
    FILE *file;

#ifdef _arch_dreamcast
    fs_unlink(configname);
#endif

    if (configdir[0])
        snprintf (configpath, sizeof(configpath), "%s/%s", configdir, configname);
    else
        snprintf (configpath,sizeof(configpath),"%s",configname);

    file = fopen(configpath,"wb");

    if (file)
    {
        word tmp=0xfefa;
        fwrite (&tmp,sizeof(tmp),1,file);
        fwrite (Scores,sizeof(Scores),1,file);

        byte sfxvol = (byte)SfxVolume, musvol = (byte)MusicVolume, unused = 0;
        fwrite (&sfxvol,sizeof(sfxvol),1,file);
        fwrite (&musvol,sizeof(musvol),1,file);
        fwrite (&unused,sizeof(unused),1,file);

        fwrite (&mouseenabled,sizeof(mouseenabled),1,file);
        fwrite (&joystickenabled,sizeof(joystickenabled),1,file);
        boolean dummyJoypadEnabled = false;
        fwrite (&dummyJoypadEnabled,sizeof(dummyJoypadEnabled),1,file);
        boolean dummyJoystickProgressive = false;
        fwrite (&dummyJoystickProgressive,sizeof(dummyJoystickProgressive),1,file);
        int dummyJoystickPort = 0;
        fwrite (&dummyJoystickPort,sizeof(dummyJoystickPort),1,file);

        fwrite (dirscan,sizeof(dirscan),1,file);
        fwrite (buttonscan,sizeof(buttonscan),1,file);
        fwrite (buttonmouse,sizeof(buttonmouse),1,file);
        fwrite (buttonjoy,sizeof(buttonjoy),1,file);

        fwrite (&viewsize,sizeof(viewsize),1,file);
        fwrite (&mouseadjustment,sizeof(mouseadjustment),1,file);

        fclose (file);
    }
#ifdef _arch_dreamcast
    DC_SaveToVMU(configname, NULL);
#endif
}


//===========================================================================

/*
=====================
=
= NewGame
=
= Set up new game to start from the beginning
=
=====================
*/

void NewGame (int difficulty,int episode)
{
    memset (&gamestate,0,sizeof(gamestate));
    gamestate.difficulty = difficulty;
    gamestate.weapon = gamestate.bestweapon
            = gamestate.chosenweapon = wp_pistol;
    gamestate.health = 100;
    gamestate.ammo = STARTAMMO;
    gamestate.lives = 3;
    gamestate.nextextra = EXTRAPOINTS;
    gamestate.episode=episode;

    startgame = true;
}

//===========================================================================

void DiskFlopAnim(int x,int y)
{
    static int8_t which=0;
    if (!x && !y)
        return;
    VWB_DrawPic(x,y,C_DISKLOADING1PIC+which);
    VW_UpdateScreen();
    which^=1;
}


int32_t DoChecksum (void *source, unsigned size, int32_t checksum)
{
    unsigned i;
    byte     *src;

    src = source;

    for (i = 0; i < size - 1; i++)
        checksum += src[i] ^ src[i + 1];

    return checksum;
}


/*
==================
=
= SaveTheGame / LoadTheGame
=
= Wolf4SDL wrote these straight to a FILE*, record by record. This port has no
= filesystem: a saved game lives in the PC-FX's 32 KB backup RAM, through the
= BIOS filesystem and this port's run coder (platform/wolf_save.h). Two things
= follow from that, and they are the only real differences from the original.
=
= 1. WSV_Put/WSV_Get replace fwrite/fread. They cannot fail individually --
=    the stream latches its fault and every later call no-ops -- so the checks
=    the original never made are still not made here; WSV_EndSave/WSV_EndLoad
=    report the fault once, to the caller in wl_menu.c.
=
= 2. The three record ARRAYS (actors, static objects, doors) go out COLUMN by
=    column instead of record by record. Same bytes, same count, reordered so
=    that the fields which repeat across records -- and in these structs most
=    of them do, including every byte of ABI padding -- land next to each
=    other where a byte run coder can see them. Measured on a synthetic actor
=    list with the real field mix (tools/test_wolf_save_rle.c): 9000 bytes of
=    actors compress to 4645 record-major and 1196 column-major. That 3.9x is
=    what makes three slots fit in the device.
=
= The actor list is also stored WITHOUT its next/prev links (OBJ_SAVE_BYTES
= below). The original wrote them and then took care not to load them back;
= not writing them saves 8 bytes per actor and removes the trap.
=
==================
*/

extern statetype s_grdstand;
extern statetype s_player;

/* Bytes of objtype that belong in a save: everything up to the list links,
 * which are rebuilt by InitActorList/GetNewActor on load. */
#define OBJ_SAVE_BYTES  ((unsigned)offsetof(objtype,next))

/* Actors are reached by link, not by index, so the column writer needs a
 * pointer per record. Static (not on the stack) -- this port's stack budget is
 * 6 KiB and MAXACTORS pointers is 600 bytes of it. */
static void *s_objptr[MAXACTORS];

/* Gather the live actor list into s_objptr, player first (it is the list
 * head). Returns the count, clamped to MAXACTORS -- the list cannot exceed it,
 * but a corrupt link would otherwise run off the end of the array. */
static unsigned CollectActors (void)
{
    objtype *ob;
    unsigned n = 0;

    for (ob = player; ob && n < MAXACTORS; ob = ob->next)
        s_objptr[n++] = ob;

    return n;
}

boolean SaveTheGame (int x, int y)
{
    int       i,j;
    int       checksum;
    word      actnum,laststatobjnum,count;
    objtype   *ob;
    statobj_t *statobj;

    checksum = 0;

    DiskFlopAnim (x,y);
    WSV_Put (&gamestate,sizeof(gamestate));
    checksum = DoChecksum(&gamestate,sizeof(gamestate),checksum);

    DiskFlopAnim (x,y);
    WSV_Put (LevelRatios,sizeof(LevelRatios));
    checksum = DoChecksum(LevelRatios,sizeof(LevelRatios),checksum);

    DiskFlopAnim (x,y);
    WSV_Put (tilemap,sizeof(tilemap));
    checksum = DoChecksum(tilemap,sizeof(tilemap),checksum);
#ifdef REVEALMAP
    DiskFlopAnim (x,y);
    WSV_Put (mapseen,sizeof(mapseen));
    checksum = DoChecksum(mapseen,sizeof(mapseen),checksum);
#endif
    DiskFlopAnim (x,y);

    //
    // The actor-at grid, stored as its DIFFERENCE from the tile map.
    //
    // SetupGameLevel builds both from the same map plane and they agree
    // exactly: for a solid wall, tilemap[x][y] and actorat[x][y] are both the
    // tile value; for area floor both are 0 (wl_game.c ScanInfoPlane). Only
    // the cells that something has since moved into -- an actor, a door, a
    // pushed wall -- differ. Written raw, the grid is 8 KB of a 28 KB save and
    // most of it is a second copy of the tile map that was just written; XORed
    // against it, all but a couple of hundred cells are zero and the run coder
    // takes the whole thing down to a few hundred bytes.
    //
    // Exactly reversible whatever the values, because the reader XORs against
    // the same tile map -- it has already read it back, a few lines above.
    // The checksum still covers the true actnum, not the difference, so it
    // means the same thing it did before.
    //
    for (i = 0; i < mapwidth; i++)
    {
        for (j = 0; j < mapheight; j++)
        {
            word diff;

            ob = actorat[i][j];

            if (ISPOINTER(ob))
                actnum = 0x8000 | (word)(ob - objlist);
            else
                actnum = (word)(uintptr_t)ob;

            diff = (word)(actnum ^ (word)tilemap[i][j]);
            WSV_Put (&diff,sizeof(diff));
            checksum = DoChecksum(&actnum,sizeof(actnum),checksum);
        }
    }

    WSV_Put (areaconnect,sizeof(areaconnect));
    WSV_Put (areabyplayer,sizeof(areabyplayer));

    //
    // actors: a count, then the obclass column on its own, then the whole
    // record image column by column. obclass comes first (redundantly -- it is
    // a handful of bytes after coding) because the loader has to know which
    // record is the player BEFORE it can create the objects to read the rest
    // of the columns into, and the stream only runs forwards.
    //
    DiskFlopAnim (x,y);
    count = (word)CollectActors ();
    WSV_Put (&count,sizeof(count));
    for (i = 0; i < (int)count; i++)
    {
        byte obclass = ((objtype *)s_objptr[i])->obclass;
        WSV_Put (&obclass,sizeof(obclass));
    }

    //
    // the player object needs special treatment as it's in WL_AGENT.C and not
    // in WL_ACT2.C, which could cause problems for the relative addressing --
    // so state pointers go out as offsets and are rebased on load. Done in
    // place and undone straight after, so the column writer sees the same
    // objects the game is still running on.
    //
    for (i = 0; i < (int)count; i++)
    {
        ob = (objtype *)s_objptr[i];
        ob->state = (statetype *)((uintptr_t)ob->state -
                                  (uintptr_t)(ob == player ? &s_player : &s_grdstand));
    }

    WSV_PutColumnsPtr (s_objptr,count,OBJ_SAVE_BYTES);

    for (i = 0; i < (int)count; i++)
    {
        ob = (objtype *)s_objptr[i];
        ob->state = (statetype *)((uintptr_t)ob->state +
                                  (uintptr_t)(ob == player ? &s_player : &s_grdstand));
    }

    DiskFlopAnim (x,y);
    laststatobjnum = (word)(laststatobj - statobjlist);
    WSV_Put (&laststatobjnum,sizeof(laststatobjnum));
    checksum = DoChecksum(&laststatobjnum,sizeof(laststatobjnum),checksum);

    DiskFlopAnim (x,y);
    WSV_PutColumns (statobjlist,laststatobjnum,sizeof(*statobjlist),sizeof(*statobjlist));
    for (statobj = &statobjlist[0]; statobj < laststatobj; statobj++)
        checksum = DoChecksum(statobj,sizeof(*statobj),checksum);

    DiskFlopAnim (x,y);
    {
        word ndoors = (word)(lastdoorobj - doorobjlist);
        doorobj_t *door;
        WSV_Put (&ndoors,sizeof(ndoors));
        WSV_PutColumns (doorobjlist,ndoors,sizeof(*doorobjlist),sizeof(*doorobjlist));
        for (door = &doorobjlist[0]; door < lastdoorobj; door++)
            checksum = DoChecksum(door,sizeof(*door),checksum);
    }

    DiskFlopAnim (x,y);
    WSV_Put (&pwallstate,sizeof(pwallstate));
    checksum = DoChecksum(&pwallstate,sizeof(pwallstate),checksum);
    WSV_Put (&pwalltile,sizeof(pwalltile));
    checksum = DoChecksum(&pwalltile,sizeof(pwalltile),checksum);
    WSV_Put (&pwallx,sizeof(pwallx));
    checksum = DoChecksum(&pwallx,sizeof(pwallx),checksum);
    WSV_Put (&pwally,sizeof(pwally));
    checksum = DoChecksum(&pwally,sizeof(pwally),checksum);
    WSV_Put (&pwalldir,sizeof(pwalldir));
    checksum = DoChecksum(&pwalldir,sizeof(pwalldir),checksum);
    WSV_Put (&pwallpos,sizeof(pwallpos));
    checksum = DoChecksum(&pwallpos,sizeof(pwallpos),checksum);

    //
    // write out checksum
    //
    WSV_Put (&checksum,sizeof(checksum));

    WSV_Put (&lastgamemusicoffset,sizeof(lastgamemusicoffset));

    return true;
}

//===========================================================================

/*
==================
=
= LoadTheGame
=
= Mirror of SaveTheGame above -- see its comment for the stream and the
= column-major record layout.
=
==================
*/

boolean LoadTheGame (int x, int y)
{
    int       i,j;
    int       actnum = 0;
    word      laststatobjnum,count,ndoors;
    word      *map,tile;
    int32_t   checksum,oldchecksum;
    statobj_t *statobj;
    doorobj_t *door;

    checksum = 0;

    DiskFlopAnim (x,y);
    WSV_Get (&gamestate,sizeof(gamestate));
    checksum = DoChecksum(&gamestate,sizeof(gamestate),checksum);

    DiskFlopAnim (x,y);
    WSV_Get (LevelRatios,sizeof(LevelRatios));
    checksum = DoChecksum(LevelRatios,sizeof(LevelRatios),checksum);

    DiskFlopAnim (x,y);
    SetupGameLevel ();

    DiskFlopAnim (x,y);
    WSV_Get (tilemap,sizeof(tilemap));
    checksum = DoChecksum(tilemap,sizeof(tilemap),checksum);
#ifdef REVEALMAP
    DiskFlopAnim (x,y);
    WSV_Get (mapseen,sizeof(mapseen));
    checksum = DoChecksum(mapseen,sizeof(mapseen),checksum);
#endif
    DiskFlopAnim (x,y);

    //
    // Actor-at grid: the stored value is the grid XOR the tile map (see
    // SaveTheGame). tilemap has just been read back, so undoing it is one XOR.
    //
    for (i = 0; i < mapwidth; i++)
    {
        for (j = 0; j < mapheight; j++)
        {
            word diff = 0, w;

            WSV_Get (&diff,sizeof(diff));
            w = (word)(diff ^ (word)tilemap[i][j]);
            actnum = (int)w;
            checksum = DoChecksum(&w,sizeof(w),checksum);

            if (actnum & 0x8000)
                actorat[i][j] = &objlist[actnum & 0x7fff];
            else
                actorat[i][j] = (objtype *)(uintptr_t)actnum;
        }
    }

    WSV_Get (areaconnect,sizeof(areaconnect));
    WSV_Get (areabyplayer,sizeof(areabyplayer));

    DiskFlopAnim (x,y);
    InitActorList ();

    //
    // actors. The obclass column was written ahead of the record image
    // precisely so this pass can exist: every object has to be CREATED (and
    // so its slot in objlist fixed) before any column can be read into it,
    // and the only thing that decides player-vs-actor is obclass.
    //
    count = 0;
    WSV_Get (&count,sizeof(count));
    if (count > MAXACTORS)
        count = MAXACTORS;              // corrupt payload; EndLoad will reject it

    for (i = 0; i < (int)count; i++)
    {
        byte obclass = 0;
        WSV_Get (&obclass,sizeof(obclass));
        s_objptr[i] = (obclass == playerobj) ? (void *)player : (void *)GetNewActor();
    }

    WSV_GetColumnsPtr (s_objptr,count,OBJ_SAVE_BYTES);

    //
    // rebase the state pointers the writer stored as offsets
    //
    for (i = 0; i < (int)count; i++)
    {
        objtype *ob = (objtype *)s_objptr[i];
        ob->state = (statetype *)((uintptr_t)ob->state +
                                  (uintptr_t)(ob == player ? &s_player : &s_grdstand));
    }

    DiskFlopAnim (x,y);
    WSV_Get (&laststatobjnum,sizeof(laststatobjnum));
    if (laststatobjnum > MAXSTATS)
        laststatobjnum = MAXSTATS;      // corrupt payload; EndLoad will reject it
    laststatobj = &statobjlist[laststatobjnum];
    checksum = DoChecksum(&laststatobjnum,sizeof(laststatobjnum),checksum);

    DiskFlopAnim (x,y);
    WSV_GetColumns (statobjlist,laststatobjnum,sizeof(*statobjlist),sizeof(*statobjlist));
    for (statobj = &statobjlist[0]; statobj < laststatobj; statobj++)
        checksum = DoChecksum(statobj,sizeof(*statobj),checksum);

    DiskFlopAnim (x,y);
    //
    // doors. The original read exactly (lastdoorobj - doorobjlist) of them and
    // relied on SetupGameLevel having already rebuilt that pointer to the same
    // value the save was written with. It always had -- but the count costs two
    // bytes and turns a silent desync into an impossible one.
    //
    WSV_Get (&ndoors,sizeof(ndoors));
    if (ndoors > MAXDOORS)
        ndoors = MAXDOORS;              // corrupt payload; EndLoad will reject it
    lastdoorobj = &doorobjlist[ndoors];
    WSV_GetColumns (doorobjlist,ndoors,sizeof(*doorobjlist),sizeof(*doorobjlist));
    for (door = &doorobjlist[0]; door < lastdoorobj; door++)
        checksum = DoChecksum(door,sizeof(*door),checksum);

    DiskFlopAnim(x,y);
    WSV_Get (&pwallstate,sizeof(pwallstate));
    checksum = DoChecksum(&pwallstate,sizeof(pwallstate),checksum);
    WSV_Get (&pwalltile,sizeof(pwalltile));
    checksum = DoChecksum(&pwalltile,sizeof(pwalltile),checksum);
    WSV_Get (&pwallx,sizeof(pwallx));
    checksum = DoChecksum(&pwallx,sizeof(pwallx),checksum);
    WSV_Get (&pwally,sizeof(pwally));
    checksum = DoChecksum(&pwally,sizeof(pwally),checksum);
    WSV_Get (&pwalldir,sizeof(pwalldir));
    checksum = DoChecksum(&pwalldir,sizeof(pwalldir),checksum);
    WSV_Get (&pwallpos,sizeof(pwallpos));
    checksum = DoChecksum(&pwallpos,sizeof(pwallpos),checksum);

    if (gamestate.secretcount)
    {
        //
        // assign valid floorcodes under moved pushwalls
        //
        map = mapsegs[0];

        for (y = 0; y < mapheight; y++)
        {
            for (x = 0; x < mapwidth; x++)
            {
                tile = *map;

                if (MAPSPOT(x,y,1) == PUSHABLETILE && !tilemap[x][y] && !VALIDAREA(tile))
                {
                    if (VALIDAREA(*(map + 1)))
                        tile = *(map + 1);
                    if (VALIDAREA(*(map - mapwidth)))
                        tile = *(map - mapwidth);
                    if (VALIDAREA(*(map + mapwidth)))
                        tile = *(map + mapwidth);
                    if (VALIDAREA(*(map - 1)))
                        tile = *(map - 1);

                    *map = tile;
                    MAPSPOT(x,y,1) = 0;
                }

                map++;
            }
        }
    }

    Thrust (0,0);    // set player->areanumber to the floortile you're standing on

    WSV_Get (&oldchecksum,sizeof(oldchecksum));

    WSV_Get (&lastgamemusicoffset,sizeof(lastgamemusicoffset));

    if (lastgamemusicoffset < 0)
        lastgamemusicoffset = 0;

    if (oldchecksum != checksum)
    {
        Message(STR_SAVECHT1"\n"
                STR_SAVECHT2"\n"
                STR_SAVECHT3"\n"
                STR_SAVECHT4);

        IN_ClearKeysDown ();
        IN_Ack ();

        gamestate.oldscore = gamestate.score = 0;
        gamestate.lives = 1;
        gamestate.weapon =
        gamestate.chosenweapon =
        gamestate.bestweapon = wp_pistol;
        gamestate.ammo = 8;
    }

    return true;
}

//===========================================================================

/*
==========================
=
= ShutdownId
=
= Shuts down all ID_?? managers
=
==========================
*/

void ShutdownId (void)
{
    US_Shutdown ();         // This line is completely useless...
    SD_Shutdown ();
    PM_Shutdown ();
    IN_Shutdown ();
    VW_Shutdown ();
    CA_Shutdown ();
#if defined(GP2X_940)
    GP2X_Shutdown();
#endif
}


//===========================================================================

/*
==================
=
= BuildTables
=
= Calculates:
=
= scale                 projection constant
= sintable/costable     overlapping fractional tables
=
==================
*/

const float radtoint = (float)(FINEANGLES/2/PI);

void BuildTables (void)
{
    //
    // calculate fine tangents
    //
    // PC-FX: v810-gcc has no double soft-float routines (libgcc lacks
    // __adddf3/__muldf3/etc, and libm's tan()/sin() need them), so this
    // no longer calls tan()/sin() -- it builds the same tables from a
    // fixed-point (Q16.16, GLOBAL1-scaled) sine approximation instead.
    // See wl_fixmath.h.
    //

    int i;
    for(i=0;i<FINEANGLES/8;i++)
    {
        // angle = (i+0.5)/10 degrees; H = angle*100 (hundredths of a degree)
        int32_t H = 10*i + 5;
        int32_t sinv = FXM_SinHDeg_GLOBAL1(H);
        int32_t cosv = FXM_CosHDeg_GLOBAL1(H);
        finetangent[i]=(int32_t)(((int64_t)sinv*GLOBAL1)/cosv);
        finetangent[FINEANGLES/4-1-i]=(int32_t)(((int64_t)cosv*GLOBAL1)/sinv);
    }

    //
    // costable overlays sintable with a quarter phase shift
    // ANGLES is assumed to be divisable by four
    //

    for(i=0; i<ANGLEQUAD; i++)
    {
        fixed value=FXM_SinHDeg_GLOBAL1(i*100); // i degrees, H=i*100
        sintable[i]=sintable[i+ANGLES]=sintable[ANGLES/2-i]=value;
        sintable[ANGLES-i]=sintable[ANGLES/2+i]=-value;
    }
    sintable[ANGLEQUAD] = 65536;
    sintable[3*ANGLEQUAD] = -65536;

#if defined(USE_STARSKY) || defined(USE_RAIN) || defined(USE_SNOW)
    Init3DPoints();
#endif
}

//===========================================================================


/*
====================
=
= CalcProjection
=
= Uses focallength
=
====================
*/

void CalcProjection (int32_t focal)
{
    int     i;
    int    intang;
    int     halfview;
    int32_t facedist;

    // PC-FX: no double soft-float on this toolchain (see BuildTables); the
    // atan()-based per-pixel ray angle is now a fixed-point (Q16.16) atan
    // approximation (wl_fixmath.h) instead. facedist/tang no longer need to
    // be `double` -- they were only double here for atan()'s benefit, the
    // underlying values are all plain integers/fixed-point already.

    focallength = focal;
    facedist = focal+MINDIST;
    halfview = viewwidth/2;                                 // half view in pixels

    //
    // calculate scale value for vertical height calculations
    // and sprite x calculations
    //
    scale = (fixed) (halfview*facedist/(VIEWGLOBAL/2));

    //
    // divide heightnumerator by a posts distance to get the posts height for
    // the heightbuffer.  The pixel height is height>>2
    //
    heightnumerator = (TILEGLOBAL*scale)>>6;

    //
    // calculate the angle offset from view angle of each pixel's ray
    //

    for (i=0;i<halfview;i++)
    {
        // start 1/2 pixel over, so viewangle bisects two middle pixels
        // tang = i*VIEWGLOBAL/viewwidth/facedist, in Q16.16 (always in
        // [0,1] for Wolf3D's FOV range, so the 0..1 atan approx applies
        // directly without needing range reduction)
        int32_t tang_q16 = (int32_t)(((int64_t)i*VIEWGLOBAL << FXM_Q16) /
                                      ((int64_t)viewwidth*facedist));
        if (tang_q16 > FXM_ONE) tang_q16 = FXM_ONE;
        int32_t deg_q16 = FXM_AtanDeg_0to1(tang_q16);
        intang = (int)(((int64_t)deg_q16*10) >> FXM_Q16); // degrees -> FINEANGLES (0.1 deg units)
        pixelangle[halfview-1-i] = intang;
        pixelangle[halfview+i] = -intang;
    }
}



//===========================================================================

/*
===================
=
= SetupWalls
=
= Map tile values to scaled pics
=
===================
*/

void SetupWalls (void)
{
    int     i;

    horizwall[0]=0;
    vertwall[0]=0;

    for (i=1;i<MAXWALLTILES;i++)
    {
        horizwall[i]=(i-1)*2;
        vertwall[i]=(i-1)*2+1;
    }
}

//===========================================================================

/*
==========================
=
= SignonScreen
=
==========================
*/

void SignonScreen (void)                        // VGA version
{
    /* PC-FX: brings up the video hardware only. The DOS-era id Software
     * `signon` splash (a pre-title "Available Memory" diagnostic bitmap) is
     * intentionally NOT drawn -- boot goes straight to the Wolfenstein
     * title. VL_SetVGAPlaneMode() clears all framebuffers to black, so the
     * screen simply stays black until the title art loads. */
    VL_SetVGAPlaneMode ();
}


/*
==========================
=
= FinishSignon
=
==========================
*/

void FinishSignon (void)
{
    /* PC-FX: this DOS-era "press a key" / "Working..." prompt over the
     * signon splash (a) draws a 300px-wide bar, which overruns this port's
     * 128-logical-pixel-wide screen (see the SignonScreen/IntroScreen
     * comments elsewhere in this file for the same class of bug) and trips
     * VW_Bar's bounds assert, and (b) blocks on IN_Ack() waiting for a
     * keypress that never arrives during an unattended/headless boot --
     * there is no reason for a console port to pause here at all, so skip
     * it outright rather than patch the bar width and keep the input wait.
     * BUT: the original DOS code's `WindowW = 320;` here is a load-bearing
     * side effect, not just local state for the bar/text this skips --
     * WindowW is never otherwise (re)initialized before later menu screens
     * (e.g. wl_menu.c's DrawNewEpisode sets WindowX but not WindowW, relying
     * on this call having already widened it) use it to bounds-check
     * US_CPrintLine's centered text. Dropping the whole function left
     * WindowW at its zero-initialized default, so the very first such
     * US_CPrintLine ("Which episode to play?") always measured wider than
     * WindowW(0) and hit its `Quit("...exceeds width")` path -- invisible
     * until the font-glyph fix made menu text (and thus reaching this
     * screen) possible to actually exercise. Keep the assignment, an
     * equivalent-intent value for this port's rescaled screen. */
    WindowX = 0;
    WindowW = screenWidth;
    return;
#ifndef SPEAR
    VW_Bar (0,189,300,11,VL_GetPixel(0,0));
    WindowX = 0;
    WindowW = 320;
    PrintY = 190;

    #ifndef JAPAN
    SETFONTCOLOR(14,4);

    #ifdef SPANISH
    US_CPrint ("Oprima una tecla");
    #else
    US_CPrint ("Press a key");
    #endif

    #endif

    VW_UpdateScreen();

    if (!param_nowait)
        IN_Ack ();

    #ifndef JAPAN
    VW_Bar (0,189,300,11,VL_GetPixel(0,0));

    PrintY = 190;
    SETFONTCOLOR(10,4);

    #ifdef SPANISH
    US_CPrint ("pensando...");
    #else
    US_CPrint ("Working...");
    #endif

    VW_UpdateScreen();
    #endif

    SETFONTCOLOR(0,15);
#else
    VW_UpdateScreen();

    if (!param_nowait)
        VW_WaitVBL(3*70);
#endif
}

//===========================================================================

/*
=====================
=
= InitDigiMap
=
=====================
*/

// channel mapping:
//  -1: any non reserved channel
//   0: player weapons
//   1: boss weapons

static int wolfdigimap[] =
    {
        // These first sounds are in the upload version
#ifndef SPEAR
        HALTSND,                0,  -1,
        DOGBARKSND,             1,  -1,
        CLOSEDOORSND,           2,  -1,
        OPENDOORSND,            3,  -1,
        ATKMACHINEGUNSND,       4,   0,
        ATKPISTOLSND,           5,   0,
        ATKGATLINGSND,          6,   0,
        SCHUTZADSND,            7,  -1,
        GUTENTAGSND,            8,  -1,
        MUTTISND,               9,  -1,
        BOSSFIRESND,            10,  1,
        SSFIRESND,              11, -1,
        DEATHSCREAM1SND,        12, -1,
        DEATHSCREAM2SND,        13, -1,
        DEATHSCREAM3SND,        13, -1,
        TAKEDAMAGESND,          14, -1,
        PUSHWALLSND,            15, -1,

        LEBENSND,               20, -1,
        NAZIFIRESND,            21, -1,
        SLURPIESND,             22, -1,

        YEAHSND,                32, -1,

#ifndef UPLOAD
        // These are in all other episodes
        DOGDEATHSND,            16, -1,
        AHHHGSND,               17, -1,
        DIESND,                 18, -1,
        EVASND,                 19, -1,

        TOT_HUNDSND,            23, -1,
        MEINGOTTSND,            24, -1,
        SCHABBSHASND,           25, -1,
        HITLERHASND,            26, -1,
        SPIONSND,               27, -1,
        NEINSOVASSND,           28, -1,
        DOGATTACKSND,           29, -1,
        LEVELDONESND,           30, -1,
        MECHSTEPSND,            31, -1,

        SCHEISTSND,             33, -1,
        DEATHSCREAM4SND,        34, -1,         // AIIEEE
        DEATHSCREAM5SND,        35, -1,         // DEE-DEE
        DONNERSND,              36, -1,         // EPISODE 4 BOSS DIE
        EINESND,                37, -1,         // EPISODE 4 BOSS SIGHTING
        ERLAUBENSND,            38, -1,         // EPISODE 6 BOSS SIGHTING
        DEATHSCREAM6SND,        39, -1,         // FART
        DEATHSCREAM7SND,        40, -1,         // GASP
        DEATHSCREAM8SND,        41, -1,         // GUH-BOY!
        DEATHSCREAM9SND,        42, -1,         // AH GEEZ!
        KEINSND,                43, -1,         // EPISODE 5 BOSS SIGHTING
        MEINSND,                44, -1,         // EPISODE 6 BOSS DIE
        ROSESND,                45, -1,         // EPISODE 5 BOSS DIE

        // PC-FX: sounds with no DOS digi sample at all (no entry existed
        // here, so DigiMap[] stayed -1 and every SD_PlaySound call for them
        // was always silent); the 3DO release digitized all of them, so
        // tools/gen_wolf_sfx.py appends them to the ADPCM bank past the 46
        // VSWAP-native indices (see its EXTRA_DIGI_3DO list, same order as
        // here -- keep both in sync by hand, there is no shared source of
        // truth between the two files).
        GETKEYSND,              46, -1,
        GETAMMOSND,             47, -1,
        GETMACHINESND,          48, -1,
        GETGATLINGSND,          49, -1,
        HEALTH1SND,             50, -1,
        HEALTH2SND,             51, -1,
        BONUS1SND,              52, -1,
        BONUS2SND,              53, -1,
        BONUS3SND,              54, -1,
        BONUS4SND,              55, -1,
        BONUS1UPSND,            56, -1,
        ATKKNIFESND,            57,  0,        // player weapon, like the other ATKxxx
        FLAMETHROWERSND,        58, -1,
        MISSILEFIRESND,         59, -1,
        MISSILEHITSND,          60, -1,
        PLAYERDEATHSND,         61, -1,
        // HITWALLSND deliberately NOT mapped: ClipMove() (wl_agent.c) calls
        // it every tic the player is pressed against a wall, so wiring it up
        // turned silence into a continuous looping "oof" -- see the comment
        // on gen_wolf_sfx.py's EXTRA_DIGI_3DO.
        NOWAYSND,               62, -1,

#endif
#else
//
// SPEAR OF DESTINY DIGISOUNDS
//
        HALTSND,                0,  -1,
        CLOSEDOORSND,           2,  -1,
        OPENDOORSND,            3,  -1,
        ATKMACHINEGUNSND,       4,   0,
        ATKPISTOLSND,           5,   0,
        ATKGATLINGSND,          6,   0,
        SCHUTZADSND,            7,  -1,
        BOSSFIRESND,            8,   1,
        SSFIRESND,              9,  -1,
        DEATHSCREAM1SND,        10, -1,
        DEATHSCREAM2SND,        11, -1,
        TAKEDAMAGESND,          12, -1,
        PUSHWALLSND,            13, -1,
        AHHHGSND,               15, -1,
        LEBENSND,               16, -1,
        NAZIFIRESND,            17, -1,
        SLURPIESND,             18, -1,
        LEVELDONESND,           22, -1,
        DEATHSCREAM4SND,        23, -1,         // AIIEEE
        DEATHSCREAM3SND,        23, -1,         // DOUBLY-MAPPED!!!
        DEATHSCREAM5SND,        24, -1,         // DEE-DEE
        DEATHSCREAM6SND,        25, -1,         // FART
        DEATHSCREAM7SND,        26, -1,         // GASP
        DEATHSCREAM8SND,        27, -1,         // GUH-BOY!
        DEATHSCREAM9SND,        28, -1,         // AH GEEZ!
        GETGATLINGSND,          38, -1,         // Got Gat replacement

#ifndef SPEARDEMO
        DOGBARKSND,             1,  -1,
        DOGDEATHSND,            14, -1,
        SPIONSND,               19, -1,
        NEINSOVASSND,           20, -1,
        DOGATTACKSND,           21, -1,
        TRANSSIGHTSND,          29, -1,         // Trans Sight
        TRANSDEATHSND,          30, -1,         // Trans Death
        WILHELMSIGHTSND,        31, -1,         // Wilhelm Sight
        WILHELMDEATHSND,        32, -1,         // Wilhelm Death
        UBERDEATHSND,           33, -1,         // Uber Death
        KNIGHTSIGHTSND,         34, -1,         // Death Knight Sight
        KNIGHTDEATHSND,         35, -1,         // Death Knight Death
        ANGELSIGHTSND,          36, -1,         // Angel Sight
        ANGELDEATHSND,          37, -1,         // Angel Death
        GETSPEARSND,            39, -1,         // Got Spear replacement
#endif
#endif
        LASTSOUND
    };


void InitDigiMap (void)
{
    int *map;

    for (map = wolfdigimap; *map != LASTSOUND; map += 3)
    {
        DigiMap[map[0]] = map[1];
        DigiChannel[map[1]] = map[2];
        SD_PrepareSound(map[1]);
    }
}

#ifndef SPEAR
CP_iteminfo MusicItems={CTL_X,CTL_Y,6,0,32};
CP_itemtype MusicMenu[]=
    {
        {1,"Get Them!",0},
        {1,"Searching",0},
        {1,"P.O.W.",0},
        {1,"Suspense",0},
        {1,"War March",0},
        {1,"Around The Corner!",0},

        {1,"Nazi Anthem",0},
        {1,"Lurking...",0},
        {1,"Going After Hitler",0},
        {1,"Pounding Headache",0},
        {1,"Into the Dungeons",0},
        {1,"Ultimate Conquest",0},

        {1,"Kill the S.O.B.",0},
        {1,"The Nazi Rap",0},
        {1,"Twelfth Hour",0},
        {1,"Zero Hour",0},
        {1,"Ultimate Conquest",0},
        {1,"Wolfpack",0}
    };
#else
CP_iteminfo MusicItems={CTL_X,CTL_Y-20,9,0,32};
CP_itemtype MusicMenu[]=
    {
        {1,"Funky Colonel Bill",0},
        {1,"Death To The Nazis",0},
        {1,"Tiptoeing Around",0},
        {1,"Is This THE END?",0},
        {1,"Evil Incarnate",0},
        {1,"Jazzin' Them Nazis",0},
        {1,"Puttin' It To The Enemy",0},
        {1,"The SS Gonna Get You",0},
        {1,"Towering Above",0}
    };
#endif

#ifndef SPEARDEMO
void DoJukebox(void)
{
    int which,lastsong=-1;
    unsigned start;
    unsigned songs[]=
        {
#ifndef SPEAR
            GETTHEM_MUS,
            SEARCHN_MUS,
            POW_MUS,
            SUSPENSE_MUS,
            WARMARCH_MUS,
            CORNER_MUS,

            NAZI_OMI_MUS,
            PREGNANT_MUS,
            GOINGAFT_MUS,
            HEADACHE_MUS,
            DUNGEON_MUS,
            ULTIMATE_MUS,

            INTROCW3_MUS,
            NAZI_RAP_MUS,
            TWELFTH_MUS,
            ZEROHOUR_MUS,
            ULTIMATE_MUS,
            PACMAN_MUS
#else
            XFUNKIE_MUS,             // 0
            XDEATH_MUS,              // 2
            XTIPTOE_MUS,             // 4
            XTHEEND_MUS,             // 7
            XEVIL_MUS,               // 17
            XJAZNAZI_MUS,            // 18
            XPUTIT_MUS,              // 21
            XGETYOU_MUS,             // 22
            XTOWER2_MUS              // 23
#endif
        };

    IN_ClearKeysDown();

    MenuFadeOut();

#ifndef SPEAR
#ifndef UPLOAD
    start = ((SDL_GetTicks()/10)%3)*6;
#else
    start = 0;
#endif
#else
    start = 0;
#endif

    fontnumber=1;
    ClearMScreen ();
    VWB_DrawPic(112,184,C_MOUSELBACKPIC);
    DrawStripes (10);
    SETFONTCOLOR (TEXTCOLOR,BKGDCOLOR);

#ifndef SPEAR
    DrawWindow (CTL_X-2,CTL_Y-6,280,13*7,BKGDCOLOR);
#else
    DrawWindow (CTL_X-2,CTL_Y-26,280,13*10,BKGDCOLOR);
#endif

    DrawMenu (&MusicItems,&MusicMenu[start]);

    SETFONTCOLOR (READHCOLOR,BKGDCOLOR);
    PrintY=15;
    WindowX = 0;
    WindowY = 320;
    US_CPrint ("Robert's Jukebox");

    SETFONTCOLOR (TEXTCOLOR,BKGDCOLOR);
    VW_UpdateScreen();
    MenuFadeIn();

    do
    {
        which = HandleMenu(&MusicItems,&MusicMenu[start],NULL);
        if (which>=0)
        {
            if (lastsong >= 0)
                MusicMenu[start+lastsong].active = 1;

            StartCPMusic(songs[start + which]);
            MusicMenu[start+which].active = 2;
            DrawMenu (&MusicItems,&MusicMenu[start]);
            VW_UpdateScreen();
            lastsong = which;
        }
    } while(which>=0);

    MenuFadeOut();
    IN_ClearKeysDown();
}
#endif

/*
==========================
=
= InitGame
=
= Load a few things right away
=
==========================
*/


static void InitGame()
{
#ifndef SPEARDEMO
    boolean didjukebox=false;
#endif

    // PC-FX: no SDL/host-OS subsystem init and no joystick enumeration --
    // the FX-Pad is always device 0 (see id_in.c). Video/VCE bring-up
    // happens inside SignonScreen()'s VL_SetVGAPlaneMode() call below
    // (which calls WV_Init()), same as the original ordering.

#if defined(GP2X_940)
    GP2X_MemoryInit();
#endif

    SignonScreen ();

	VW_UpdateScreen();

    VH_Startup ();
    IN_Startup ();
    PM_Startup ();
    SD_Startup ();
    CA_Startup ();
    US_Startup ();

    // TODO: Will any memory checking be needed someday??
#ifdef NOTYET
#ifndef SPEAR
    if (mminfo.mainmem < 235000L)
#else
    if (mminfo.mainmem < 257000L && !MS_CheckParm("debugmode"))
#endif
    {
        byte *screen;

        screen = grsegs[ERRORSCREEN];
        ShutdownId();
/*        memcpy((byte *)0xb8000,screen+7+7*160,17*160);
        gotoxy (1,23);*/
        exit(1);
    }
#endif


//
// build some tables
//
    InitDigiMap ();

    ReadConfig ();

    SetupSaveGames();

//
// HOLDING DOWN 'M' KEY?
//
	IN_ProcessEvents();

#ifndef SPEARDEMO
    if (Keyboard[sc_M])
    {
        DoJukebox();
        didjukebox=true;
    }
    else
#endif

//
// draw intro screen stuff
//
    IntroScreen ();

#ifdef _arch_dreamcast
    //TODO: VMU Selection Screen
#endif


//
// load in and lock down some basic chunks
//
    BuildTables ();          // trig tables
    SetupWalls ();

    NewViewSize (viewsize);

//
// initialize variables
//
    InitRedShifts ();
#ifndef SPEARDEMO
    if(!didjukebox)
#endif
        FinishSignon();

#ifdef NOTYET
    vdisp = (byte *) (0xa0000+PAGE1START);
    vbuf = (byte *) (0xa0000+PAGE2START);
#endif
}

//===========================================================================

/*
==========================
=
= SetViewSize
=
==========================
*/

/* PC-FX: the view is a fixed 128x208 (screenWidth x WV_VIEW_HEIGHT) --
 * see platform/pcfx_kram.h: the KRAM plane is exactly view+HUD with no
 * border margin, unlike Wolf4SDL's runtime-resizable windowed view. width/
 * height are accepted (so callers/the viewsize menu don't need to change)
 * but ignored; this always pins to the fixed geometry. */
boolean SetViewSize (unsigned width, unsigned height)
{
    (void)width; (void)height;

    /* Full-screen 3D view: the graphical status bar is gone (replaced by a
     * native-size VDC-weapon sprite + a bottom-left face/ammo overlay, see
     * DrawHUD), so the raycaster fills the whole 256x240 KING plane. */
    viewwidth = screenWidth;
    viewheight = WV_SCREEN_HEIGHT;
    centerx = viewwidth/2-1;
    centery = viewheight / 2;
    shootdelta = viewwidth/10;
    viewscreenx = viewscreeny = screenofs = 0;

//
// calculate trace angles and projection constants
//
    CalcProjection (FOCALLENGTH);

    return true;
}


void ShowViewSize (int width)
{
    int oldwidth,oldheight;

    oldwidth = viewwidth;
    oldheight = viewheight;

    if(width == 21)
    {
        viewwidth = screenWidth;
        viewheight = screenHeight;
        VWB_BarScaledCoord (0, 0, screenWidth, screenHeight, 0);
    }
    else if(width == 20)
    {
        viewwidth = screenWidth;
        viewheight = screenHeight - scaleFactor*STATUSLINES;
        DrawPlayBorder ();
    }
    else
    {
        // PC-FX: HEIGHTRATIO (wl_def.h) is a `0.50` double literal; this
        // branch's result is unconditionally overwritten by the
        // oldwidth/oldheight restore right below (dead computation kept
        // only for its side effect further up in the original), so an
        // exact integer replacement of HEIGHTRATIO=0.5 (i.e. /2) is fine.
        viewwidth = width*16*screenWidth/320;
        viewheight = (width*16*screenHeight)/(2*200);
        DrawPlayBorder ();
    }

    viewwidth = oldwidth;
    viewheight = oldheight;
}


void NewViewSize (int width)
{
    /* PC-FX: fixed geometry -- see SetViewSize. */
    viewsize = width;
    SetViewSize(screenWidth, WV_VIEW_HEIGHT);
}



//===========================================================================

/*
==========================
=
= Quit
=
==========================
*/

void Quit (const char *errorStr, ...)
{
    int  ret;
    char error[256];

    if (errorStr != NULL)
    {
        va_list vlist;
        va_start(vlist, errorStr);
        vsnprintf(error,sizeof(error), errorStr, vlist);
        va_end(vlist);
    }
    else
        error[0] = '\0';

    ret = *error != '\0';

    if (!ret)
        WriteConfig ();

    ShutdownId ();

    if (ret)
        Error (error);

    exit(ret);
}

//===========================================================================



/*
=====================
=
= DemoLoop
=
=====================
*/


static void DemoLoop()
{
    int LastDemo = 0;

//
// check for launch from ted
//
    if (param_tedlevel != -1)
    {
        param_nowait = true;
        EnableEndGameMenuItem();
        NewGame(param_difficulty,0);

#ifndef SPEAR
        gamestate.episode = param_tedlevel/10;
        gamestate.mapon = param_tedlevel%10;
#else
        gamestate.episode = 0;
        gamestate.mapon = param_tedlevel;
#endif
        GameLoop();
        Quit (NULL);
    }


//
// main game cycle
//

#ifndef DEMOTEST

    #ifndef UPLOAD

        #ifndef GOODTIMES
        #ifndef SPEAR
        #ifndef JAPAN
        /* PC-FX: pre-title NonShareware notice removed -- boot goes straight
         * to the Wolfenstein title. */
        #endif
        #else
            #ifndef GOODTIMES
            #ifndef SPEARDEMO
            extern void CopyProtection(void);
            if(!param_goodtimes)
                CopyProtection();
            #endif
            #endif
        #endif
        #endif
    #endif

    StartCPMusic(INTROSONG);

#ifndef JAPAN
    /* PC-FX: pre-title PG-13 rating splash removed -- straight to title. */
#endif

#endif

    while (1)
    {
        while (!param_nowait)
        {
//
// title page
//
#ifndef DEMOTEST

#ifdef SPEAR
            SDL_Color pal[256];
            VL_ConvertPalette(grsegs[TITLEPALETTE], pal, 256);

            VWB_DrawPic (0,0,TITLE1PIC);
            VWB_DrawPic (0,80,TITLE2PIC);

            VW_UpdateScreen ();
            VL_FadeIn(0,255,pal,30);

            if (IN_UserInput(TickBase*15))
            {
                break;
            }
            VW_FadeOut();
#else
            /* PC-FX: the title screen alone shows assets/other/title.png at
             * full RGB depth via a temporary KING BG0 64K-colour mode switch
             * (platform/wolf_video.c) instead of this port's usual 256-colour
             * palette -- see WV_TitleShow's comment. Every other screen
             * (credits, high scores, demo, menu) stays 8bpp, so BG0 must be
             * back in that mode before any of them draw; WV_TitleHide does
             * that whichever way this loop leaves (start pressed, or falling
             * through to the credits page below). Falls back to the ordinary
             * TITLEPIC/VW_FadeIn path if the CD asset failed to load.
             *
             * 10 steps, not the 30 a palette fade uses (VW_FadeIn's default):
             * this fade re-touches all 65536 title pixels in KRAM per step,
             * not 256 palette entries, so it costs meaningfully more per
             * step -- 30 of them made the whole sequence noticeably sluggish
             * to become interactive. WV_TitleShow also bails to full
             * brightness the instant a button is pressed rather than always
             * running the ramp, so this mostly bounds the ambient (no input)
             * case; 10 keeps the fade still visibly a fade, not a cut. */
            boolean titleIsYUV = WV_TitleShow(10);
            if (!titleIsYUV)
            {
                VWB_DrawPic (0,0,TITLEPIC);
                VW_UpdateScreen ();
                VW_FadeIn();
            }

            if (IN_UserInput(TickBase*15))
            {
                if (titleIsYUV) WV_TitleHide(10); else VW_FadeOut();
                break;
            }
            if (titleIsYUV) WV_TitleHide(10); else VW_FadeOut();
#endif
//
// credits page
//
            VWB_DrawPic (0,0,CREDITSPIC);
            VW_UpdateScreen();
            VW_FadeIn ();
            if (IN_UserInput(TickBase*10))
                break;
            VW_FadeOut ();
//
// high scores
//
            DrawHighScores ();
            VW_UpdateScreen ();
            VW_FadeIn ();

            if (IN_UserInput(TickBase*10))
                break;
#endif
//
// demo
//

            #ifndef SPEARDEMO
            PlayDemo (LastDemo++%4);
            #else
            PlayDemo (0);
            #endif

            if (playstate == ex_abort)
                break;
            VW_FadeOut();
            if(screenHeight % 200 != 0)
                VL_ClearScreen(0);
            StartCPMusic(INTROSONG);
        }

        VW_FadeOut ();

#ifdef DEBUGKEYS
        if (Keyboard[sc_Tab] && param_debugmode)
            RecordDemo ();
        else
            US_ControlPanel (0);
#else
        US_ControlPanel (0);
#endif

        if (startgame || loadedgame)
        {
            GameLoop ();
            if(!param_nowait)
            {
                VW_FadeOut();
                StartCPMusic(INTROSONG);
            }
        }
    }
}


//===========================================================================

#define IFARG(str) if(!strcmp(arg, (str)))

void CheckParameters(int argc, char *argv[])
{
    const char *header =
    {
        "Wolf4SDL v2.0\n"
        "Ported by Chaos-Software, additions by the community\n"
        "Original Wolfenstein 3D by id Software\n"
        "Usage: Wolf4SDL [options]\n"
        "See Options.txt for help\n\n"
    };

    int    i;
    size_t len;
    char   error[256],*helpstr;

    error[0] = '\0';

    for(i = 1; i < argc; i++)
    {
        char *arg = argv[i];
#ifndef SPEAR
        IFARG("--goobers")
#else
        IFARG("--debugmode")
#endif
            param_debugmode = true;
        else IFARG("--baby")
            param_difficulty = 0;
        else IFARG("--easy")
            param_difficulty = 1;
        else IFARG("--normal")
            param_difficulty = 2;
        else IFARG("--hard")
            param_difficulty = 3;
        else IFARG("--nowait")
            param_nowait = true;
        else IFARG("--tedlevel")
        {
            if (++i >= argc)
                snprintf (error,sizeof(error),"The tedlevel option is missing the level argument!");
            else
                param_tedlevel = atoi(argv[i]);
        }
        else IFARG("--windowed")
            fullscreen = false;
        else IFARG("--windowed-mouse")
        {
            fullscreen = false;
            forcegrabmouse = true;
        }
        else IFARG("--res")
        {
            if (i + 2 >= argc)
                snprintf (error,sizeof(error),"The res option needs the width and/or the height argument!");
            else
            {
                screenWidth = atoi(argv[++i]);
                screenHeight = atoi(argv[++i]);
                int factor = screenWidth / 320;
                if ((screenWidth % 320) || (screenHeight != 200 * factor && screenHeight != 240 * factor))
                    snprintf (error,sizeof(error),"Screen size must be a multiple of 320x200 or 320x240!");
            }
        }
        else IFARG("--resf")
        {
            if (i + 2 >= argc)
                snprintf (error,sizeof(error),"The resf option needs the width and/or the height argument!");
            else
            {
                screenWidth = atoi(argv[++i]);
                screenHeight = atoi(argv[++i]);
                if (screenWidth < 320)
                    snprintf (error,sizeof(error),"Screen width must be at least 320!");
                if (screenHeight < 200)
                    snprintf (error,sizeof(error),"Screen height must be at least 200!");
            }
        }
        else IFARG("--bits")
        {
            if (++i >= argc)
                snprintf (error,sizeof(error),"The bits option is missing the color depth argument!");
            else
            {
                screenBits = atoi(argv[i]);

                if (screenBits > 32 || (screenBits & 7))
                    snprintf (error,sizeof(error),"Screen color depth must be 8, 16, 24, or 32!");
            }
        }
        else IFARG("--extravbls")
        {
            if (++i >= argc)
                snprintf (error,sizeof(error),"The extravbls option is missing the vbls argument!");
            else
            {
                extravbls = atoi(argv[i]);
                if(extravbls < 0)
                    snprintf (error,sizeof(error),"Extravbls must be positive!");
            }
        }
        else IFARG("--joystick")
        {
            if (++i >= argc)
                snprintf (error,sizeof(error),"The joystick option is missing the index argument!");
            else
                param_joystickindex = atoi(argv[i]);   // index is checked in InitGame
        }
        else IFARG("--joystickhat")
        {
            if (++i >= argc)
                snprintf (error,sizeof(error),"The joystickhat option is missing the index argument!");
            else
                param_joystickhat = atoi(argv[i]);
        }
        else IFARG("--samplerate")
        {
            if (++i >= argc)
                snprintf (error,sizeof(error),"The samplerate option is missing the rate argument!");
            else
            {
                param_samplerate = atoi(argv[i]);

                if (param_samplerate < 7042 || param_samplerate > 44100)
                    snprintf (error,sizeof(error),"The samplerate must be between 7042 and 44100!");
            }
        }
        else IFARG("--audiobuffer")
        {
            if (++i >= argc)
                snprintf (error,sizeof(error),"The audiobuffer option is missing the size argument!");
            else
                param_audiobuffer = atoi(argv[i]);
        }
        else IFARG("--mission")
        {
            if (++i >= argc)
                snprintf (error,sizeof(error),"The mission option is missing the mission argument!");
            else
            {
                param_mission = atoi(argv[i]);

                if (param_mission < 0 || param_mission > 3)
                    snprintf (error,sizeof(error),"The mission option must be between 0 and 3!");
            }
        }
        else IFARG("--configdir")
        {
            if (++i >= argc)
                snprintf (error,sizeof(error),"The configdir option is missing the dir argument!");
            else
            {
                len = strlen(argv[i]);

                if (len + 2 > sizeof(configdir))
                    snprintf (error,sizeof(error),"The config directory is too long!");
                else
                {
                    if (argv[i][len] != '/' && argv[i][len] != '\\')
                        snprintf (configdir,sizeof(configdir),"%s/",argv[i]);
                    else
                        snprintf (configdir,sizeof(configdir),"%s",argv[i]);
                }
            }
        }
        else IFARG("--goodtimes")
            param_goodtimes = true;
        else IFARG("--ignorenumchunks")
            param_ignorenumchunks = true;
        else
            snprintf (error,sizeof(error),"Invalid parameter(s)!");
    }

    if (*error)
    {
        len = strlen(header) + strlen(error) + 1;
        helpstr = SafeMalloc(len);

        snprintf (helpstr,len,"%s%s",header,error);

        Error (helpstr);

        free (helpstr);

        exit(1);
    }
}

/*
==========================
=
= main
=
==========================
*/

int main (int argc, char *argv[])
{
#if defined(_arch_dreamcast)
    DC_Init();
#else
    CheckParameters(argc, argv);
#endif

    CheckForEpisodes();

    InitGame();

    DemoLoop();

    Quit("Demo loop exited???");
    return 1;
}
