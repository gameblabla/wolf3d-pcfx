////////////////////////////////////////////////////////////////////
//
// WL_MENU.C
// by John Romero (C) 1992 Id Software, Inc.
//
////////////////////////////////////////////////////////////////////

#include <sys/stat.h>
#include <sys/types.h>
#ifdef _WIN32
    #include <io.h>
    #include <direct.h>
#else
    #include <unistd.h>
#endif

#include "wl_def.h"
#include "wolf_video.h"
#include "wolf_sound.h"   /* WSND_Ready: the intro screen's sound-detected row */
#include "wolf_save.h"    /* saved games live in the 32 KB backup RAM, not files */

//
// PRIVATE PROTOTYPES
//
int  CP_ReadThis (int);
void SetTextColor (CP_itemtype *items, int hlight);

#ifdef SPEAR
#define STARTITEM       newgame

#else
#ifdef GOODTIMES
#define STARTITEM       newgame

#else
#define STARTITEM       newgame
#endif
#endif

// ENDSTRx constants are defined in foreign.h
char endStrings[9][80] = {
    ENDSTR1,
    ENDSTR2,
    ENDSTR3,
    ENDSTR4,
    ENDSTR5,
    ENDSTR6,
    ENDSTR7,
    ENDSTR8,
    ENDSTR9
};

CP_itemtype MainMenu[] = {
#ifdef JAPAN
    {1, "", CP_NewGame},
    {1, "", CP_Sound},
    {1, "", CP_Control},
    {1, "", CP_LoadGame},
    {0, "", CP_SaveGame},
    {1, "", CP_ChangeView},
    {2, "", CP_ReadThis},
    {1, "", CP_ViewScores},
    {1, "", 0},
    {1, "", 0}
#else

    /* PC-FX: "Control" (input config) and "Read This!" (help) removed, same
     * as above; "Change View", "Back to Demo" and "Quit" removed too -- see
     * the enum menuitems comment in wl_menu.h. */
    {1, STR_NG, CP_NewGame},
    {1, STR_SD, CP_Sound},
    {1, STR_LG, CP_LoadGame},
    {0, STR_SG, CP_SaveGame},
    {1, STR_VS, CP_ViewScores}
#endif
};

#ifdef JAPAN
enum { CTL_MOUSEENABLE, CTL_JOYENABLE, CTL_JOY2BUTTONUNKNOWN, CTL_GAMEPADUNKONWN, CTL_MOUSESENS, CTL_CUSTOMIZE };
#else
enum { CTL_MOUSEENABLE, CTL_MOUSESENS, CTL_JOYENABLE, CTL_CUSTOMIZE };
#endif

CP_itemtype CtlMenu[] = {
#ifdef JAPAN
    {0, "", 0},
    {0, "", 0},
    {0, "", 0},
    {0, "", 0},
    {0, "", MouseSensitivity},
    {1, "", CustomControls}
#else
    {0, STR_MOUSEEN, 0},
    {0, STR_SENS, MouseSensitivity},
    {0, STR_JOYEN, 0},
    {1, STR_CUSTOM, CustomControls}
#endif
};

#ifndef SPEAR
CP_itemtype NewEmenu[] = {
#ifdef JAPAN
#ifdef JAPDEMO
    {1, "", 0},
    {0, "", 0},
    {0, "", 0},
    {0, "", 0},
    {0, "", 0},
    {0, "", 0},
    {0, "", 0},
    {0, "", 0},
    {0, "", 0},
    {0, "", 0},
    {0, "", 0},
    {0, "", 0},
#else
    {1, "", 0},
    {0, "", 0},
    {1, "", 0},
    {0, "", 0},
    {1, "", 0},
    {0, "", 0},
    {1, "", 0},
    {0, "", 0},
    {1, "", 0},
    {0, "", 0},
    {1, "", 0},
    {0, "", 0}
#endif
#else
#ifdef SPANISH
    {1, "Episodio 1\n" "Fuga desde Wolfenstein", 0},
    {0, "", 0},
    {3, "Episodio 2\n" "Operacion Eisenfaust", 0},
    {0, "", 0},
    {3, "Episodio 3\n" "Muere, Fuhrer, Muere!", 0},
    {0, "", 0},
    {3, "Episodio 4\n" "Un Negro Secreto", 0},
    {0, "", 0},
    {3, "Episodio 5\n" "Huellas del Loco", 0},
    {0, "", 0},
    {3, "Episodio 6\n" "Confrontacion", 0}
#else
    {1, "Episode 1\n" "Escape from Wolfenstein", 0},
    {0, "", 0},
    {3, "Episode 2\n" "Operation: Eisenfaust", 0},
    {0, "", 0},
    {3, "Episode 3\n" "Die, Fuhrer, Die!", 0},
    {0, "", 0},
    {3, "Episode 4\n" "A Dark Secret", 0},
    {0, "", 0},
    {3, "Episode 5\n" "Trail of the Madman", 0},
    {0, "", 0},
    {3, "Episode 6\n" "Confrontation", 0}
#endif
#endif
};
#endif


CP_itemtype NewMenu[] = {
#ifdef JAPAN
    {1, "", 0},
    {1, "", 0},
    {1, "", 0},
    {1, "", 0}
#else
    {1, STR_DADDY, 0},
    {1, STR_HURTME, 0},
    {1, STR_BRINGEM, 0},
    {1, STR_DEATH, 0}
#endif
};

/* One entry per save slot. PC-FX: three, not the DOS build's ten -- see
 * MaxSaveGames in id_us.h and WSV_NUM_SLOTS in platform/wolf_save.h. Every
 * loop and box below is sized off MaxSaveGames rather than a literal, so the
 * count is changed in one place. */
CP_itemtype LSMenu[MaxSaveGames] = {
    {1, "", 0},
    {1, "", 0},
    {1, "", 0}
};

CP_itemtype CusMenu[] = {
    {1, "", 0},
    {0, "", 0},
    {0, "", 0},
    {1, "", 0},
    {0, "", 0},
    {0, "", 0},
    {1, "", 0},
    {0, "", 0},
    {1, "", 0}
};

// CP_iteminfo struct format: short x, y, amount, curpos, indent;
CP_iteminfo MainItems = { MENU_X, MENU_Y, lengthof(MainMenu), STARTITEM, WL_SX(24) },
            LSItems   = { LSM_X, LSM_Y, lengthof(LSMenu), 0, WL_SX(24) },
            CtlItems  = { CTL_X, CTL_Y, lengthof(CtlMenu), -1, WL_SX(56) },
            CusItems  = { WL_SX(8), CST_Y + 13 * 2, lengthof(CusMenu), -1, 0},
#ifndef SPEAR
            NewEitems = { NE_X, NE_Y, lengthof(NewEmenu), 0, WL_SX(88) },
#endif
            NewItems  = { NM_X, NM_Y, lengthof(NewMenu), 2, WL_SX(24) };

int color_hlite[] = {
    DEACTIVE,
    HIGHLIGHT,
    READHCOLOR,
    0x67
};

int color_norml[] = {
    DEACTIVE,
    TEXTCOLOR,
    READCOLOR,
    0x6b
};

int EpisodeSelect[6] = { 1 };


static int StartGame;
static int SoundStatus = 1;
static int pickquick;

/* Slot directory. Mirrors platform/wolf_save.h's cache so the menu's drawing
 * code stays a plain array read (it repaints entries on every cursor move) and
 * so a name being edited in place is not visible until the save commits. */
static int SaveGamesAvail[MaxSaveGames];
static char SaveGameNames[MaxSaveGames][MaxGameName];


////////////////////////////////////////////////////////////////////
//
// INPUT MANAGER SCANCODE TABLES
//
////////////////////////////////////////////////////////////////////

static const char *ScanNames[] =
{
    "?","?","?","?","A","B","C","D",
    "E","F","G","H","I","J","K","L",
    "M","N","O","P","Q","R","S","T",
    "U","V","W","X","Y","Z","1","2",
    "3","4","5","6","7","8","9","0",
    "Return","Esc","BkSp","Tab","Space","-","=","[",
    "]","#","?",";","'","`",",",".",
    "/","CapsLk","F1","F2","F3","F4","F5","F6",
    "F7","F8","F9","F10","F11","F12","PrtSc",
    "ScrlLk","Pause","Ins","Home","PgUp","Delete","End","PgDn",
    "Right","Left","Down","Up","NumLk","KP /","KP *","KP -",
    "KP +","Enter","KP 1","KP 2","KP 3","KP 4","KP 5","KP 6",
    "KP 7","KP 8","KP 9","KP 0","KP .","\\","?","?",
    "?","F13","F14","F15","F16","F17","F18","F19",
    "F20","F21","F22","F23","F24","?","?","?",
    "?","?","?","?","?","?","?","?",
    "?","?","?","?","?","?","?","?",
    "?","?","?","?","?","?","?","?",
    "?","?","?","?","?","?","?","?",
    "?","?","?","?","?","?","?","Return",
    "?","?","?","?","?","?","?","?",
    "?","?","?","?","?","?","?","?",
    "?","?","?","?","?","?","?","?",
    "?","?","?","?","?","?","?","?",
    "?","?","?","?","?","?","?","?",
    "?","?","?","?","?","?","?","?",
    "?","?","?","?","?","?","?","?",
    "?","?","?","?","?","?","?","?",
    "?","Ctrl","Shift","Alt","?","RCtrl","RShft","RAlt",
    "?","?","?","?","?","?","?","?",
    "?","?","?","?","?","?","?","?",
    "?","?","?","?","?","?","?","?",
    "?","?","?","?","?","?","?","?",
    "?","?","?","?","?","?","?","?",
    "?","?","?","?","?","?","?","?",
    "?","?","?","?","?","?","?","?",
    "?","?","?","?","?","?","?","?",
    "?","?","?","?","?","?","?","?",
    "?","?","?","?","?","?","?","?",
    "?","?","?","?","?","?","?","?",
    "?","?","?","?","?","?","?","?",
    "?","?","?","?","?","?","?","?",
    "?","?","?","?","?","?","?","?",
    "?","?","?","?","?","?","?","?",
    "?","?","?","?","?","?","?","?",
    "?","?","?","?","?","?","?","?",
    "?","?","?","?","?","?","?","?",
    "?","?","?","?","?","?","?","?",
    "?","?","?","?","?","?","?","?",
    "?","?","?","?","?","?","?","?",
    "?","?","?","?","?","?","?","?",
    "?","?","?","?","?","?","?","?",
    "?","?","?","?","?","?","?","?",
    "?","?","?","?","?","?","?","?",
    "?","?","?","?","?","?","?","?",
    "?","?","?","?","?","?","?","?",
    "?","?","?","?","?","?","?","?",
    "?","?","?","?","?","?","?","?",
    "?","?","?","?","?","?","?","?",
    "?","?","?","?","?","?","?","?",
    "?","?","?","?","?","?","?","?",
    "?","?","?","?","?","?","?","?",
    "?","?","?","?","?","?","?","?",
    "?","?","?","?","?","?","?","?",
    "?",
};


////////////////////////////////////////////////////////////////////
//
// Wolfenstein Control Panel!  Ta Da!
//
////////////////////////////////////////////////////////////////////
void
US_ControlPanel (ScanCode scancode)
{
    int which;

#ifdef _arch_dreamcast
    DC_StatusClearLCD();
#endif
    if (ingame)
    {
        if (CP_CheckQuick (scancode))
            return;
        lastgamemusicoffset = StartCPMusic (MENUSONG);
    }
    else
        StartCPMusic (MENUSONG);
    SetupControlPanel ();

    //
    // F-KEYS FROM WITHIN GAME
    //
    switch (scancode)
    {
        case sc_F1:
#if defined(SPEAR) || defined(GOODTIMES)
            BossKey ();
#else
            HelpScreens ();
#endif
            goto finishup;

        case sc_F2:
            CP_SaveGame (0);
            goto finishup;

        case sc_F3:
            CP_LoadGame (0);
            goto finishup;

        case sc_F4:
            CP_Sound (0);
            goto finishup;

        case sc_F5:
            CP_ChangeView (0);
            goto finishup;

        /* PC-FX: F6 (input configuration) removed. */

        finishup:
            CleanupControlPanel ();
            return;
    }
    DrawMainMenu ();
    MenuFadeIn ();
    StartGame = 0;

    //
    // MAIN MENU LOOP
    //
    do
    {
        which = HandleMenu (&MainItems, &MainMenu[0], NULL);

#ifdef SPEAR
#ifndef SPEARDEMO
        IN_ProcessEvents();

        //
        // EASTER EGG FOR SPEAR OF DESTINY!
        //
        if (Keyboard[sc_I] && Keyboard[sc_D])
        {
            VW_FadeOut ();
            StartCPMusic (XJAZNAZI_MUS);
            ClearMemory ();


            VWB_DrawPic (0, 0, IDGUYS1PIC);
            VWB_DrawPic (0, 80, IDGUYS2PIC);

            VW_UpdateScreen ();

            SDL_Color pal[256];
            VL_ConvertPalette(grsegs[IDGUYSPALETTE], pal, 256);
            VL_FadeIn (0, 255, pal, 30);

            while (Keyboard[sc_I] || Keyboard[sc_D])
                IN_WaitAndProcessEvents();
            IN_ClearKeysDown ();
            IN_Ack ();

            VW_FadeOut ();

            DrawMainMenu ();
            StartCPMusic (MENUSONG);
            MenuFadeIn ();
        }
#endif
#endif

        switch (which)
        {
            case viewscores:
                if (MainMenu[viewscores].routine == NULL)
                {
                    if (CP_EndGame (0))
                        StartGame = 1;
                }
                else
                {
                    DrawMainMenu();
                    MenuFadeIn ();
                }
                break;

            /* PC-FX: Escape now does what "Back to Demo"/"Begin Game" used to
             * (resume gameplay/demo attract mode) instead of popping the
             * "Quit" confirm-and-exit dialog -- both those menu items are
             * gone (see the enum menuitems comment in wl_menu.h), and this is
             * the only path left to close the menu without picking an item. */
            case -1:
                StartGame = 1;
                if (!ingame)
                    StartCPMusic (INTROSONG);
                VL_FadeOut (0, 255, 0, 0, 0, 10);
                break;

            default:
                if (!StartGame)
                {
                    DrawMainMenu ();
                    MenuFadeIn ();
                }
        }

        //
        // "EXIT OPTIONS" OR "NEW GAME" EXITS
        //
    }
    while (!StartGame);

    //
    // DEALLOCATE EVERYTHING
    //
    CleanupControlPanel ();

    //
    // CHANGE MAINMENU ITEM
    //
    if (startgame || loadedgame)
        EnableEndGameMenuItem();
}

void EnableEndGameMenuItem()
{
    MainMenu[viewscores].routine = NULL;
#ifndef JAPAN
    snprintf (MainMenu[viewscores].string,sizeof(MainMenu[viewscores].string),STR_EG);
#endif
}

////////////////////////
//
// PC-FX: draw a simple horizontally-centered screen title in the bold menu
// font near the top of the 256x240 plane (the DOS banner PICs -- C_OPTIONSPIC,
// S_EPISODEPIC, ... -- aren't in this port's boot pack, so text stands in).
//
void
DrawCenteredTitle (const char *s, int y)
{
    word w, h;
    int oldfont = fontnumber;

    fontnumber = 1;
    SETFONTCOLOR (READHCOLOR, BKGDCOLOR);
    VW_MeasurePropString (s, &w, &h);
    PrintX = ((int)screenWidth - (int)w) / 2;
    if (PrintX < 0)
        PrintX = 0;
    PrintY = y;
    US_Print (s);
    SETFONTCOLOR (TEXTCOLOR, BKGDCOLOR);
    fontnumber = oldfont;
}

////////////////////////
//
// DRAW MAIN MENU SCREEN
//
void
DrawMainMenu (void)
{
#ifdef JAPAN
    VWB_DrawPic (0,0,S_OPTIONSPIC);
#else
    ClearMScreen ();
    DrawStripes (WL_SY(10));
    DrawCenteredTitle ("Options", 14);
#endif

    /* PC-FX: no more "Back to Demo"/"Begin Game" menu item to relabel here
     * (see the enum menuitems comment in wl_menu.h) -- Escape closes the
     * menu directly now. */

    DrawMenu (&MainItems, &MainMenu[0]);
    VW_UpdateScreen ();
}

#ifndef GOODTIMES
#ifndef SPEAR
////////////////////////////////////////////////////////////////////
//
// READ THIS!
//
////////////////////////////////////////////////////////////////////
int
CP_ReadThis (int blank)
{
    StartCPMusic (CORNER_MUS);
    HelpScreens ();
    StartCPMusic (MENUSONG);
    return true;
}
#endif
#endif


#if defined(SPEAR) || defined(GOODTIMES)
////////////////////////////////////////////////////////////////////
//
// BOSS KEY
//
////////////////////////////////////////////////////////////////////
void BossKey (void)
{
    int i,lastBlinkTime;

    SD_MusicOff ();

    VL_ClearScreen (BLACK);
    VL_FadeIn (0,255,gamepal,0);

    SETFONTCOLOR (7,BLACK);
    fontnumber = 0;
    PrintX = 0;
    PrintY = 1;

    US_Print ("C>");
    VW_UpdateScreen();

    i = 0;
    lastBlinkTime = GetTimeCount();

    do
    {
        IN_ProcessEvents ();

        if (GetTimeCount() - lastBlinkTime > 7)
        {
            if (!i)
            {
                SETFONTCOLOR (7,BLACK);
            }
            else
            {
                SETFONTCOLOR (BLACK,BLACK);
            }

            PrintX = 14;
            US_Print ("_");
            VW_UpdateScreen ();

            i ^= 1;
            lastBlinkTime = GetTimeCount();
        }
        else
            SDL_Delay (5);

    } while (LastScan != sc_Escape);

    VL_ClearScreen (BLACK);
}
#endif


////////////////////////////////////////////////////////////////////
//
// CHECK QUICK-KEYS & QUIT (WHILE IN A GAME)
//
////////////////////////////////////////////////////////////////////
int
CP_CheckQuick (ScanCode scancode)
{
    switch (scancode)
    {
        //
        // END GAME
        //
        case sc_F7:
            WindowH = WL_SY(160);
#ifdef JAPAN
            if (GetYorN (7, 8, C_JAPQUITPIC))
#else
            if (Confirm (ENDGAMESTR))
#endif
            {
                playstate = ex_died;
                LastAttacker = NULL;
                pickquick = gamestate.lives = 0;
            }

            WindowH = screenHeight;
            fontnumber = 0;
            MainMenu[savegame].active = 0;
            return 1;

        //
        // QUICKSAVE
        //
        case sc_F8:
            if (SaveGamesAvail[LSItems.curpos] && pickquick)
            {
                fontnumber = 1;
                Message (STR_SAVING "...");
                CP_SaveGame (1);
                fontnumber = 0;
            }
            else
            {
                VW_FadeOut ();
                if(screenHeight % 200 != 0)
                    VL_ClearScreen(0);

                lastgamemusicoffset = StartCPMusic (MENUSONG);
                pickquick = CP_SaveGame (0);

                SETFONTCOLOR (0, 15);
                IN_ClearKeysDown ();
                VW_FadeOut();
                if(viewsize != 21)
                    DrawPlayScreen ();

                if (!startgame && !loadedgame)
                    ContinueMusic (lastgamemusicoffset);

                if (loadedgame)
                    playstate = ex_abort;
                lasttimecount = GetTimeCount ();

                IN_CenterMouse ();
            }
            return 1;

        //
        // QUICKLOAD
        //
        case sc_F9:
            if (SaveGamesAvail[LSItems.curpos] && pickquick)
            {
                char string[100] = STR_LGC;

                fontnumber = 1;

                snprintf (str,sizeof(str),STR_LGC "%s\"?",SaveGameNames[LSItems.curpos]);

                if (Confirm (string))
                    CP_LoadGame (1);

                fontnumber = 0;
            }
            else
            {
                VW_FadeOut ();
                if(screenHeight % 200 != 0)
                    VL_ClearScreen(0);

                lastgamemusicoffset = StartCPMusic (MENUSONG);
                pickquick = CP_LoadGame (0);    // loads lastgamemusicoffs

                SETFONTCOLOR (0, 15);
                IN_ClearKeysDown ();
                VW_FadeOut();
                if(viewsize != 21)
                    DrawPlayScreen ();

                if (!startgame && !loadedgame)
                    ContinueMusic (lastgamemusicoffset);

                if (loadedgame)
                    playstate = ex_abort;

                lasttimecount = GetTimeCount ();

                IN_CenterMouse ();
            }
            return 1;

        //
        // QUIT
        //
        case sc_F10:
            WindowX = WindowY = 0;
            WindowW = screenWidth;
            WindowH = WL_SY(160);
#ifdef JAPAN
            if (GetYorN (7, 8, C_QUITMSGPIC))
#else
#ifdef SPANISH
            if (Confirm (ENDGAMESTR))
#else
            if (Confirm (endStrings[(US_RndT() & 0x7) + (US_RndT () & 1)]))
#endif
#endif
            {
                VW_UpdateScreen ();
                SD_MusicOff ();
                SD_StopSound ();
                MenuFadeOut ();

                Quit (NULL);
            }

            DrawPlayBorder ();
            WindowH = screenHeight;
            fontnumber = 0;
            return 1;
    }

    return 0;
}


////////////////////////////////////////////////////////////////////
//
// END THE CURRENT GAME
//
////////////////////////////////////////////////////////////////////
int
CP_EndGame (int blank)
{
    int res;
#ifdef JAPAN
    res = GetYorN (7, 8, C_JAPQUITPIC);
#else
    res = Confirm (ENDGAMESTR);
#endif
    DrawMainMenu();
    if(!res) return 0;

    pickquick = gamestate.lives = 0;
    playstate = ex_died;
    LastAttacker = NULL;

    MainMenu[savegame].active = 0;
    MainMenu[viewscores].routine = CP_ViewScores;
#ifndef JAPAN
    snprintf (MainMenu[viewscores].string,sizeof(MainMenu[viewscores].string),STR_VS);
#endif

    return 1;
}


////////////////////////////////////////////////////////////////////
//
// VIEW THE HIGH SCORES
//
////////////////////////////////////////////////////////////////////
int
CP_ViewScores (int blank)
{
    fontnumber = 0;

#ifdef SPEAR
    StartCPMusic (XAWARD_MUS);
#else
    StartCPMusic (ROSTER_MUS);
#endif

    DrawHighScores ();
    VW_UpdateScreen ();
    MenuFadeIn ();
    fontnumber = 1;

    IN_Ack ();

    StartCPMusic (MENUSONG);
    MenuFadeOut ();

    return 0;
}


////////////////////////////////////////////////////////////////////
//
// START A NEW GAME
//
////////////////////////////////////////////////////////////////////
int
CP_NewGame (int blank)
{
    int which, episode;

#ifndef SPEAR
  firstpart:

    DrawNewEpisode ();
    do
    {
        which = HandleMenu (&NewEitems, &NewEmenu[0], NULL);
        switch (which)
        {
            case -1:
                MenuFadeOut ();
                return 0;

            default:
                if (!EpisodeSelect[which / 2])
                {
                    SD_PlaySound (NOWAYSND);
                    Message ("Please select \"Read This!\"\n"
                             "from the Options menu to\n"
                             "find out how to order this\n" "episode from Apogee.");
                    IN_ClearKeysDown ();
                    IN_Ack ();
                    DrawNewEpisode ();
                    which = 0;
                }
                else
                {
                    episode = which / 2;
                    which = 1;
                }
                break;
        }

    }
    while (!which);

    ShootSnd ();

    //
    // ALREADY IN A GAME?
    //
    if (ingame)
#ifdef JAPAN
        if (!GetYorN (7, 8, C_JAPNEWGAMEPIC))
#else
        if (!Confirm (CURGAME))
#endif
        {
            MenuFadeOut ();
            return 0;
        }

    MenuFadeOut ();

#else
    episode = 0;

    //
    // ALREADY IN A GAME?
    //
    DrawNewGame ();
    if (ingame)
        if (!Confirm (CURGAME))
        {
            MenuFadeOut ();

            return 0;
        }

#endif

    DrawNewGame ();
    which = HandleMenu (&NewItems, &NewMenu[0], DrawNewGameDiff);
    if (which < 0)
    {
        MenuFadeOut ();
#ifndef SPEAR
        goto firstpart;
#else
        return 0;
#endif
    }

    ShootSnd ();
    NewGame (which, episode);
    StartGame = 1;
    MenuFadeOut ();

    /* PC-FX: "Read This!" menu item removed. */

    pickquick = 0;

    return 0;
}


#ifndef SPEAR
/////////////////////
//
// DRAW NEW EPISODE MENU
//
void
DrawNewEpisode (void)
{
#ifdef JAPAN
    VWB_DrawPic (0,0,S_EPISODEPIC);
#else
    ClearMScreen ();
    DrawStripes (WL_SY(10));
#ifdef SPANISH
    DrawCenteredTitle ("Cual episodio jugar?", 14);
#else
    DrawCenteredTitle ("Which episode?", 14);
#endif
#endif

    SETFONTCOLOR (TEXTCOLOR, BKGDCOLOR);
    DrawMenu (&NewEitems, &NewEmenu[0]);

    VW_UpdateScreen ();
    MenuFadeIn ();
    WaitKeyUp ();
}
#endif

/////////////////////
//
// DRAW NEW GAME MENU
//
void
DrawNewGame (void)
{
#ifdef JAPAN
    VWB_DrawPic (0,0,S_SKILLPIC);
#else
    ClearMScreen ();
    DrawStripes (WL_SY(10));
#ifdef SPANISH
    DrawCenteredTitle ("Eres macho?", 14);
#else
    DrawCenteredTitle ("How tough are you?", 14);
#endif
#endif

    DrawMenu (&NewItems, &NewMenu[0]);
    DrawNewGameDiff (NewItems.curpos);
    VW_UpdateScreen ();
    MenuFadeIn ();
    WaitKeyUp ();
}


////////////////////////
//
// DRAW NEW GAME GRAPHIC
//
void
DrawNewGameDiff (int w)
{
    VWB_DrawPic (NM_X + 185, NM_Y + 7, w + C_BABYMODEPIC);
}


////////////////////////////////////////////////////////////////////
//
// SOUND MENU -- two volume sliders
//
// The original screen was three radio groups picking a sound DEVICE for
// effects, digitized sound and music. None of those choices exist on this
// machine (see src/id_sd.h), so the screen is now what the choice was really
// standing in for: how loud each of the two things is. "None" is volume 0.
//
// Driven directly rather than through HandleMenu, which only understands
// north/south item selection -- a slider needs west/east too. The interaction
// is the one MouseSensitivity already established on this port, so it reads
// the same to a pad: UP/DOWN picks the row, LEFT/RIGHT moves the bar, FIRE or
// RUN leaves.
//
////////////////////////////////////////////////////////////////////

#define SND_ROWS        2
#define SND_ROW_SFX     0
#define SND_ROW_MUSIC   1

#define SND_BAR_X       WL_SX(60)
#define SND_BAR_W       WL_SX(200)
#define SND_BAR_H       WL_SY(10)

static const char *SndRowLabel[SND_ROWS] = { STR_SNDVOL, STR_MUSVOL };

static int SndRowY (int row)
{
    return WL_SY(64) + row * WL_SY(52);
}

//
// One row: its title, the None/Max end labels and the slider itself.
//
// The bar is a trough with the filled part drawn over it, rather than the
// single marked cell the mouse-sensitivity slider uses -- a volume reads as an
// amount, and a fill shows 0 unambiguously as an empty trough where a marker
// would just sit at the far left looking like any other value. The fill is
// scaled so SD_MAX_VOLUME exactly fills the trough; dividing by the number of
// STEPS rather than the maximum would leave a permanent gap at the top of the
// range and make full volume look like not-quite-full.
//
// `selected` drives the title colour, which is how the rest of the menus mark
// the active line (SetTextColor). Marking it on the bar's outline instead was
// tried and is invisible: the outline is one pixel against a bar that is
// already bordered.
//
static void DrawSndRow (int row, int value, boolean selected)
{
    int y = SndRowY (row);
    int fill = (value * SND_BAR_W) / SD_MAX_VOLUME;

    SETFONTCOLOR (selected ? READHCOLOR : READCOLOR, BKGDCOLOR);
    WindowX = 0;
    WindowW = screenWidth;
    PrintY = y - WL_SY(15);
    US_CPrint (SndRowLabel[row]);

    SETFONTCOLOR (TEXTCOLOR, BKGDCOLOR);
    PrintX = WL_SX(14);
    PrintY = y;
    US_Print (STR_NONE);
    PrintX = WL_SX(266);
    PrintY = y;
    US_Print (STR_MAX);

    VWB_Bar (SND_BAR_X, y, SND_BAR_W, SND_BAR_H, TEXTCOLOR);
    if (fill > 1)
        VWB_Bar (SND_BAR_X + 1, y + 1, fill - 2, SND_BAR_H - 2, READHCOLOR);
    DrawOutline (SND_BAR_X, y, SND_BAR_W, SND_BAR_H, 0, HIGHLIGHT);
}

void
DrawSoundMenu (void)
{
    int row;

    ClearMScreen ();

    for (row = 0; row < SND_ROWS; row++)
        DrawWindow (WL_SX(8), SndRowY (row) - WL_SY(19), WL_SX(304),
                    WL_SY(32), BKGDCOLOR);
}

int
CP_Sound (int blank)
{
    ControlInfo ci;
    int row = SND_ROW_SFX, exit = 0;

    (void)blank;

    DrawSoundMenu ();
    DrawSndRow (SND_ROW_SFX,   SfxVolume,   row == SND_ROW_SFX);
    DrawSndRow (SND_ROW_MUSIC, MusicVolume, row == SND_ROW_MUSIC);
    VW_UpdateScreen ();
    MenuFadeIn ();
    WaitKeyUp ();

    do
    {
        int oldrow = row, delta = 0;

        SDL_Delay(5);
        ReadAnyControl (&ci);

        switch (ci.dir)
        {
            case dir_North: if (row > 0) row--;             break;
            case dir_South: if (row < SND_ROWS - 1) row++;  break;
            case dir_West:  delta = -1;                     break;
            case dir_East:  delta = +1;                     break;
            default: break;
        }

        if (delta)
        {
            int v = (row == SND_ROW_SFX ? SfxVolume : MusicVolume) + delta;

            if (v >= 0 && v <= SD_MAX_VOLUME)
            {
                if (row == SND_ROW_SFX)
                    SD_SetSfxVolume (v);
                else
                    SD_SetMusicVolume (v);

                DrawSndRow (row, v, true);
                VW_UpdateScreen ();
                /* After SD_SetSfxVolume, so the blip is at the new level and
                 * the slider is audible while you drag it. */
                SD_PlaySound (MOVEGUN1SND);
            }
            TicDelay (20);
        }
        else if (row != oldrow)
        {
            DrawSndRow (oldrow, oldrow == SND_ROW_SFX ? SfxVolume : MusicVolume, false);
            DrawSndRow (row,    row    == SND_ROW_SFX ? SfxVolume : MusicVolume, true);
            VW_UpdateScreen ();
            SD_PlaySound (MOVEGUN1SND);
            TicDelay (20);
        }

        if (ci.button0 || ci.start || Keyboard[sc_Space] || Keyboard[sc_Enter])
            exit = 1;
        else if (ci.button1 || Keyboard[sc_Escape])
            exit = 2;
    }
    while (!exit);

    SD_PlaySound (exit == 2 ? ESCPRESSEDSND : SHOOTSND);

    WaitKeyUp ();
    MenuFadeOut ();

    return 0;
}




//
// DRAW LOAD/SAVE IN PROGRESS
//
// The box was authored at a fixed (96,80) on the DOS build's 320x200 canvas.
// This port draws on 256x240 (see WL_SX/WL_SY in wl_menu.h), where that
// literal puts a 130-wide box 96 pixels in: 30 pixels of margin on the left,
// none at all on the right, with the box running off the plane edge. Centre
// it on the real canvas instead -- it is a modal "SAVING..." panel over a
// dimmed screen, so centred is what it wanted to be in the first place.
//
#define LSA_W   130
#define LSA_H   42
/* DrawWindow fills w x h and DrawOutline then draws its right and bottom edges
 * at x+w / y+h, so a box occupies w+1 by h+1 pixels. Centre on THAT, or the
 * result sits a pixel left of centre. */
#define LSA_X   (((int)screenWidth  - (LSA_W + 1)) / 2)
#define LSA_Y   (((int)screenHeight - (LSA_H + 1)) / 2)

/* Where DiskFlopAnim should draw its spinning-disk frames, set by
 * DrawLSAction to match the layout it just chose. Stays (0,0) when the icon is
 * not baked, which DiskFlopAnim (wl_main.c) reads as "no animation" -- and
 * that also drops a full page flip per serialized field, since the anim called
 * VW_UpdateScreen() every time to present a pic that was never drawn. */
int LSA_IconX, LSA_IconY;

void
DrawLSAction (int which)
{
    const char *caption = which ? STR_SAVING "..." : STR_LOADING "...";
    int  iconw = (int)pictable[C_DISKLOADING1PIC - STARTPICS].width;
    int  iconh = (int)pictable[C_DISKLOADING1PIC - STARTPICS].height;
    int  gap   = iconw ? 8 : 0;
    word tw, th;
    int  group, x;

    DrawWindow (LSA_X, LSA_Y, LSA_W, LSA_H, TEXTCOLOR);
    DrawOutline (LSA_X, LSA_Y, LSA_W, LSA_H, 0, HIGHLIGHT);

    fontnumber = 1;
    SETFONTCOLOR (0, TEXTCOLOR);
    VW_MeasurePropString (caption, &tw, &th);

    /* Centre the icon and the caption AS A GROUP.
     *
     * The DOS layout was absolute: icon at +8, text at +46, sized so the pair
     * filled a 130-wide box. This port bakes none of the control-panel pics,
     * so C_DISKLOADING1PIC has width 0 and draws nothing -- leaving the 46
     * pixels it would have occupied as empty space, with the caption sitting
     * against the right half of an otherwise blank panel. Measured on the
     * reported screen: 45 pixels of gap left of "Loading...", 27 to its right.
     *
     * Measuring the group instead centres the caption when there is no icon
     * and keeps the icon+text pair centred if one is ever baked. */
    group = iconw + gap + (int)tw;
    x = LSA_X + (LSA_W - group) / 2;
    if (x < LSA_X + 2)
        x = LSA_X + 2;

    LSA_IconX = LSA_IconY = 0;
    if (iconw)
    {
        LSA_IconX = x;
        LSA_IconY = LSA_Y + (LSA_H - iconh) / 2;
        VWB_DrawPic (LSA_IconX, LSA_IconY, C_DISKLOADING1PIC);
        x += iconw + gap;
    }

    PrintX = x;
    PrintY = LSA_Y + (LSA_H - (int)th) / 2;
    US_Print (caption);

    VW_UpdateScreen ();
}


///////////////////////////////////////////
//
// REPORT A BACKUP-RAM FAILURE
//
// Saving to backup RAM can fail for reasons a file write never did: no card,
// an unformatted device, a full one, or a level whose save does not fit a
// slot. Any of those used to be a silent no-op (the original ignored fopen's
// result entirely), which reads to a player as "the game just didn't save".
// Say so instead, with the storage layer's own reason.
//
static void SaveError (const char *what, int rc)
{
    char msg[80];

    /* Message() centres itself vertically in WindowH, and the quick-save path
     * can reach here straight out of gameplay, where WindowH is still the 3D
     * viewport's height (SetupControlPanel is what normally widens it). Say
     * whole screen explicitly so the panel lands in the middle of the plane
     * either way. */
    WindowH = screenHeight;
    snprintf (msg, sizeof(msg), "%s\n%s", what, WSV_Strerror(rc));
    Message (msg);
    IN_ClearKeysDown ();
    IN_Ack ();
}


////////////////////////////////////////////////////////////////////
//
// LOAD SAVED GAMES
//
////////////////////////////////////////////////////////////////////
int
CP_LoadGame (int quick)
{
    int which, exit = 0, rc;

    //
    // QUICKLOAD?
    //
    if (quick)
    {
        which = LSItems.curpos;

        if (SaveGamesAvail[which])
        {
            rc = WSV_BeginLoad (which);
            if (rc < 0)
            {
                SaveError (STR_LG, rc);
                return 0;
            }

            loadedgame = true;
            LoadTheGame (0, 0);
            loadedgame = false;

            if ((rc = WSV_EndLoad ()) < 0)
            {
                SaveError (STR_LG, rc);
                return 0;
            }

            DrawFace ();
            DrawHealth ();
            DrawLives ();
            DrawLevel ();
            DrawAmmo ();
            DrawKeys ();
            DrawWeapon ();
            DrawScore ();
            ContinueMusic (lastgamemusicoffset);
            return 1;
        }
    }

    DrawLoadSaveScreen (0);

    do
    {
        which = HandleMenu (&LSItems, &LSMenu[0], TrackWhichGame);
        if (which >= 0 && SaveGamesAvail[which])
        {
            ShootSnd ();

            rc = WSV_BeginLoad (which);
            if (rc < 0)
            {
                SaveError (STR_LG, rc);
                DrawLoadSaveScreen (0);
                continue;
            }

            DrawLSAction (0);
            loadedgame = true;

            LoadTheGame (LSA_IconX, LSA_IconY);

            if ((rc = WSV_EndLoad ()) < 0)
            {
                //
                // The stream faulted partway through. The level is already
                // half-rebuilt from it, so there is nothing safe to return
                // to -- report it and drop back to the menu, which starts a
                // new game rather than resuming a corrupt one.
                //
                loadedgame = false;
                SaveError (STR_LG, rc);
                DrawLoadSaveScreen (0);
                continue;
            }

            StartGame = 1;
            ShootSnd ();
            /* PC-FX: "Read This!" menu item removed. */

            exit = 1;
            break;
        }

    }
    while (which >= 0);

    MenuFadeOut ();

    return exit;
}


///////////////////////////////////
//
// HIGHLIGHT CURRENT SELECTED ENTRY
//
void
TrackWhichGame (int w)
{
    static int lastgameon = 0;

    PrintLSEntry (lastgameon, TEXTCOLOR);
    PrintLSEntry (w, HIGHLIGHT);

    lastgameon = w;
}


////////////////////////////
//
// DRAW THE LOAD/SAVE SCREEN
//
void
DrawLoadSaveScreen (int loadsave)
{
    int i;

    ClearMScreen ();
    fontnumber = 1;
    DrawMouseBack ();
    DrawWindow (LSM_WIN_X, LSM_WIN_Y, LSM_W, LSM_H, BKGDCOLOR);
    DrawStripes (10);

    //
    // Title. The DOS build hardcoded VWB_DrawPic(60, 0, ...), which centres a
    // 200-wide banner on a 320-wide screen and runs off a 256-wide one -- and
    // in this port draws nothing at all, because the banner is not among the
    // pics the boot pack bakes. DrawMenuTitle centres whichever it has.
    //
    DrawMenuTitle (loadsave ? C_SAVEGAMEPIC : C_LOADGAMEPIC,
                   loadsave ? STR_SG : STR_LG);

    //
    // This screen lays itself out; DrawMenu must NOT be called on it.
    //
    // DrawMenu is this port's replacement for the DOS item renderer and it is
    // a LAYOUT pass as well as a paint: it measures the widest item string,
    // overwrites item_i->x/y/indent to centre the block, and paints its own
    // BKGDCOLOR panel and outline behind it. That is right for the menus whose
    // items are strings, and wrong here, because the load/save "items" carry
    // no strings at all -- the slot boxes are drawn by PrintLSEntry, at the
    // LSM_* coordinates. Calling it produced both faults on this screen:
    //
    //   - maxw came out 0 for three empty items, so it painted a 20x49 panel
    //     centred at (118,106) -- the empty box that appeared to float below
    //     the window, unrelated to anything;
    //   - it set LSItems.indent = 0, so every PrintLSEntry after it drew 19
    //     pixels left of the ones DrawLoadSaveScreen had already drawn.
    //
    // So set the layout the cursor code needs directly. HandleMenu positions
    // the cursor from item_i->x/y (basey = y - 2), which is what LSM_X/LSM_Y
    // mean here; indent is restored for any other reader of the struct.
    //
    LSItems.x      = LSM_X;
    LSItems.y      = LSM_Y;
    LSItems.indent = LSM_INDENT;

    /* DrawMenu also used to leave these set; the sibling screens that lay
     * themselves out (DrawCtlScreen, DrawCustomScreen) set them by hand for
     * the same reason -- US_CPrintLine centres on WindowX/WindowW. */
    WindowX = 0;
    WindowY = 0;
    WindowW = screenWidth;
    WindowH = screenHeight;

    for (i = 0; i < MaxSaveGames; i++)
        PrintLSEntry (i, TEXTCOLOR);

    VW_UpdateScreen ();
    MenuFadeIn ();
    WaitKeyUp ();
}


///////////////////////////////////////////
//
// PRINT LOAD/SAVE GAME ENTRY W/BOX OUTLINE
//
void
PrintLSEntry (int w, int color)
{
    SETFONTCOLOR (color, BKGDCOLOR);

    /* Wipe the box interior first. The DOS renderer painted each glyph cell
     * with the font's BACK colour as it went, so redrawing an entry replaced
     * whatever was under it; this port's VWB_DrawPropString (id_vh.c) plots
     * only the set pixels and leaves the rest alone, so without this every
     * repaint -- and TrackWhichGame repaints two entries on every cursor move
     * -- welds the new text on top of the old. That is what turned "- empty -"
     * into "- empbmpty -": one copy in TEXTCOLOR and one in HIGHLIGHT, still
     * both on screen. It also matters for a slot whose name gets shorter. */
    VWB_Bar (LSM_ENTRY_X + 1, LSM_ENTRY_Y(w) + 1, LSM_ENTRY_W - 1, LSM_ENTRY_H - 1, BKGDCOLOR);

    DrawOutline (LSM_ENTRY_X, LSM_ENTRY_Y(w), LSM_ENTRY_W, LSM_ENTRY_H, color, color);

    PrintX = LSM_TEXT_X;
    PrintY = LSM_ENTRY_Y(w) + 1;
    fontnumber = 0;

    if (SaveGamesAvail[w])
        US_Print (SaveGameNames[w]);
    else
        US_Print ("      - " STR_EMPTY " -");

    fontnumber = 1;
}


////////////////////////////////////////////////////////////////////
//
// SAVE CURRENT GAME
//
////////////////////////////////////////////////////////////////////
int
CP_SaveGame (int quick)
{
    int which, exit = 0, rc;
    char input[MaxGameName];

    //
    // QUICKSAVE?
    //
    if (quick)
    {
        which = LSItems.curpos;

        if (SaveGamesAvail[which])
        {
            snprintf (input,sizeof(input),"%s",SaveGameNames[which]);

            WSV_BeginSave ();
            SaveTheGame (0, 0);
            rc = WSV_EndSave (which, input);
            if (rc < 0)
            {
                SaveError (STR_SG, rc);
                return 0;
            }

            return 1;
        }
    }

    DrawLoadSaveScreen (1);

    do
    {
        which = HandleMenu (&LSItems, &LSMenu[0], TrackWhichGame);
        if (which >= 0)
        {
            //
            // OVERWRITE EXISTING SAVEGAME?
            //
            if (SaveGamesAvail[which])
            {
#ifdef JAPAN
                if (!GetYorN (7, 8, C_JAPSAVEOVERPIC))
#else
                if (!Confirm (GAMESVD))
#endif
                {
                    DrawLoadSaveScreen (1);
                    continue;
                }
                else
                {
                    DrawLoadSaveScreen (1);
                    PrintLSEntry (which, HIGHLIGHT);
                    VW_UpdateScreen ();
                }
            }

            ShootSnd ();

            snprintf (input,sizeof(input),"%s",SaveGameNames[which]);

            fontnumber = 0;
            if (!SaveGamesAvail[which])
                VWB_Bar (LSM_ENTRY_X + 1, LSM_ENTRY_Y(which) + 1,
                         LSM_ENTRY_W - 1, LSM_ENTRY_H - 1, BKGDCOLOR);
            VW_UpdateScreen ();

            if (US_LineInput
                (LSM_TEXT_X, LSM_ENTRY_Y(which) + 1, input, input, true,
                 MaxGameName - 1, LSM_TEXT_W))
            {
                DrawLSAction (1);

                WSV_BeginSave ();
                SaveTheGame (LSA_IconX, LSA_IconY);
                rc = WSV_EndSave (which, input);

                if (rc < 0)
                {
                    //
                    // Nothing was written -- the slot still holds whatever it
                    // held before, so the directory must NOT be updated.
                    //
                    SaveError (STR_SG, rc);
                    DrawLoadSaveScreen (1);
                    continue;
                }

                SaveGamesAvail[which] = 1;
                snprintf (SaveGameNames[which],sizeof(SaveGameNames[which]),"%s",input);

                ShootSnd ();
                exit = 1;
            }
            else
            {
                VWB_Bar (LSM_ENTRY_X + 1, LSM_ENTRY_Y(which) + 1,
                         LSM_ENTRY_W - 1, LSM_ENTRY_H - 1, BKGDCOLOR);
                PrintLSEntry (which, HIGHLIGHT);
                VW_UpdateScreen ();
                SD_PlaySound (ESCPRESSEDSND);
                continue;
            }

            fontnumber = 1;
            break;
        }

    }
    while (which >= 0);

    MenuFadeOut ();

    return exit;
}

////////////////////////////////////////////////////////////////////
//
// DEFINE CONTROLS
//
////////////////////////////////////////////////////////////////////
int
CP_Control (int blank)
{
    int which;

    DrawCtlScreen ();
    MenuFadeIn ();
    WaitKeyUp ();

    do
    {
        which = HandleMenu (&CtlItems, CtlMenu, NULL);
        switch (which)
        {
            case CTL_MOUSEENABLE:
                mouseenabled ^= 1;
                IN_CenterMouse ();
                DrawCtlScreen ();
                CusItems.curpos = -1;
                ShootSnd ();
                break;

            case CTL_JOYENABLE:
                joystickenabled ^= 1;
                DrawCtlScreen ();
                CusItems.curpos = -1;
                ShootSnd ();
                break;

            case CTL_MOUSESENS:
            case CTL_CUSTOMIZE:
                DrawCtlScreen ();
                MenuFadeIn ();
                WaitKeyUp ();
                break;
        }
    }
    while (which >= 0);

    MenuFadeOut ();

    return 0;
}


////////////////////////////////
//
// DRAW MOUSE SENSITIVITY SCREEN
//
void
DrawMouseSens (void)
{
#ifdef JAPAN
    VWB_DrawPic (0,0,S_MOUSESENSPIC);
#else
    ClearMScreen ();
    DrawMouseBack ();
#ifdef SPANISH
    DrawWindow (WL_SX(10), WL_SY(80), WL_SX(300), WL_SY(43), BKGDCOLOR);
#else
    DrawWindow (WL_SX(10), WL_SY(80), WL_SX(300), WL_SY(30), BKGDCOLOR);
#endif

    WindowX = 0;
    WindowW = screenWidth;
    PrintY = WL_SY(82);
    SETFONTCOLOR (READCOLOR, BKGDCOLOR);
    US_CPrint (STR_MOUSEADJ);

    SETFONTCOLOR (TEXTCOLOR, BKGDCOLOR);
#ifdef SPANISH
    PrintX = WL_SX(14);
    PrintY = WL_SY(95 + 13);
    US_Print (STR_SLOW);
    PrintX = WL_SX(252);
    US_Print (STR_FAST);
#else
    PrintX = WL_SX(14);
    PrintY = WL_SY(95);
    US_Print (STR_SLOW);
    PrintX = WL_SX(269);
    US_Print (STR_FAST);
#endif
#endif

    VWB_Bar (WL_SX(60), WL_SY(97), WL_SX(200), WL_SY(10), TEXTCOLOR);
    DrawOutline (WL_SX(60), WL_SY(97), WL_SX(200), WL_SY(10), 0, HIGHLIGHT);
    DrawOutline (WL_SX(60) + WL_SX(20) * mouseadjustment, WL_SY(97), WL_SX(20), WL_SY(10), 0, READCOLOR);
    VWB_Bar (WL_SX(61) + WL_SX(20) * mouseadjustment, WL_SY(98), WL_SX(19), WL_SY(9), READHCOLOR);

    VW_UpdateScreen ();
    MenuFadeIn ();
}


///////////////////////////
//
// ADJUST MOUSE SENSITIVITY
//
int
MouseSensitivity (int blank)
{
    ControlInfo ci;
    int exit = 0, oldMA;


    oldMA = mouseadjustment;
    DrawMouseSens ();
    do
    {
        SDL_Delay(5);
        ReadAnyControl (&ci);
        switch (ci.dir)
        {
            case dir_North:
            case dir_West:
                if (mouseadjustment)
                {
                    mouseadjustment--;
                    VWB_Bar (WL_SX(60), WL_SY(97), WL_SX(200), WL_SY(10), TEXTCOLOR);
                    DrawOutline (WL_SX(60), WL_SY(97), WL_SX(200), WL_SY(10), 0, HIGHLIGHT);
                    DrawOutline (WL_SX(60) + WL_SX(20) * mouseadjustment, WL_SY(97), WL_SX(20), WL_SY(10), 0, READCOLOR);
                    VWB_Bar (WL_SX(61) + WL_SX(20) * mouseadjustment, WL_SY(98), WL_SX(19), WL_SY(9), READHCOLOR);
                    VW_UpdateScreen ();
                    SD_PlaySound (MOVEGUN1SND);
                    TicDelay(20);
                }
                break;

            case dir_South:
            case dir_East:
                if (mouseadjustment < 9)
                {
                    mouseadjustment++;
                    VWB_Bar (WL_SX(60), WL_SY(97), WL_SX(200), WL_SY(10), TEXTCOLOR);
                    DrawOutline (WL_SX(60), WL_SY(97), WL_SX(200), WL_SY(10), 0, HIGHLIGHT);
                    DrawOutline (WL_SX(60) + WL_SX(20) * mouseadjustment, WL_SY(97), WL_SX(20), WL_SY(10), 0, READCOLOR);
                    VWB_Bar (WL_SX(61) + WL_SX(20) * mouseadjustment, WL_SY(98), WL_SX(19), WL_SY(9), READHCOLOR);
                    VW_UpdateScreen ();
                    SD_PlaySound (MOVEGUN1SND);
                    TicDelay(20);
                }
                break;
        }

        if (ci.button0 || Keyboard[sc_Space] || Keyboard[sc_Enter])
            exit = 1;
        else if (ci.button1 || Keyboard[sc_Escape])
            exit = 2;

    }
    while (!exit);

    if (exit == 2)
    {
        mouseadjustment = oldMA;
        SD_PlaySound (ESCPRESSEDSND);
    }
    else
        SD_PlaySound (SHOOTSND);

    WaitKeyUp ();
    MenuFadeOut ();

    return 0;
}


///////////////////////////
//
// DRAW CONTROL MENU SCREEN
//
void
DrawCtlScreen (void)
{
    int i, x, y;

#ifdef JAPAN
    VWB_DrawPic (0,0,S_CONTROLPIC);
#else
    ClearMScreen ();
    DrawStripes (10);
    VWB_DrawPic (80, 0, C_CONTROLPIC);
    DrawMouseBack ();
    DrawWindow (CTL_X - 8, CTL_Y - 5, CTL_W, CTL_H, BKGDCOLOR);
#endif
    WindowX = 0;
    WindowW = screenWidth;
    SETFONTCOLOR (TEXTCOLOR, BKGDCOLOR);

    if (IN_JoyPresent())
        CtlMenu[CTL_JOYENABLE].active = 1;

    if (MousePresent)
    {
        CtlMenu[CTL_MOUSESENS].active = CtlMenu[CTL_MOUSEENABLE].active = 1;
    }

    CtlMenu[CTL_MOUSESENS].active = mouseenabled;


    DrawMenu (&CtlItems, CtlMenu);


    x = CTL_X + CtlItems.indent - 24;
    y = CTL_Y + 3;
    if (mouseenabled)
        VWB_DrawPic (x, y, C_SELECTEDPIC);
    else
        VWB_DrawPic (x, y, C_NOTSELECTEDPIC);

    y = CTL_Y + 29;
    if (joystickenabled)
        VWB_DrawPic (x, y, C_SELECTEDPIC);
    else
        VWB_DrawPic (x, y, C_NOTSELECTEDPIC);

    //
    // PICK FIRST AVAILABLE SPOT
    //
    if (CtlItems.curpos < 0 || !CtlMenu[CtlItems.curpos].active)
    {
        for (i = 0; i < CtlItems.amount; i++)
        {
            if (CtlMenu[i].active)
            {
                CtlItems.curpos = i;
                break;
            }
        }
    }

    DrawMenuGun (&CtlItems);
    VW_UpdateScreen ();
}


////////////////////////////////////////////////////////////////////
//
// CUSTOMIZE CONTROLS
//
////////////////////////////////////////////////////////////////////
enum
{ FIRE, STRAFE, RUN, OPEN };
char mbarray[4][3] = { "b0", "b1", "b2", "b3" };
int8_t order[4] = { RUN, OPEN, FIRE, STRAFE };


int
CustomControls (int blank)
{
    int which;

    DrawCustomScreen ();
    do
    {
        which = HandleMenu (&CusItems, &CusMenu[0], FixupCustom);
        switch (which)
        {
            case 0:
                DefineMouseBtns ();
                DrawCustMouse (1);
                break;
            case 3:
                DefineJoyBtns ();
                DrawCustJoy (0);
                break;
            case 6:
                DefineKeyBtns ();
                DrawCustKeybd (0);
                break;
            case 8:
                DefineKeyMove ();
                DrawCustKeys (0);
        }
    }
    while (which >= 0);

    MenuFadeOut ();

    return 0;
}


////////////////////////
//
// DEFINE THE MOUSE BUTTONS
//
void
DefineMouseBtns (void)
{
    CustomCtrls mouseallowed = { 0, 1, 1, 1 };
    EnterCtrlData (2, &mouseallowed, DrawCustMouse, PrintCustMouse, MOUSE);
}


////////////////////////
//
// DEFINE THE JOYSTICK BUTTONS
//
void
DefineJoyBtns (void)
{
    CustomCtrls joyallowed = { 1, 1, 1, 1 };
    EnterCtrlData (5, &joyallowed, DrawCustJoy, PrintCustJoy, JOYSTICK);
}


////////////////////////
//
// DEFINE THE KEYBOARD BUTTONS
//
void
DefineKeyBtns (void)
{
    CustomCtrls keyallowed = { 1, 1, 1, 1 };
    EnterCtrlData (8, &keyallowed, DrawCustKeybd, PrintCustKeybd, KEYBOARDBTNS);
}


////////////////////////
//
// DEFINE THE KEYBOARD BUTTONS
//
void
DefineKeyMove (void)
{
    CustomCtrls keyallowed = { 1, 1, 1, 1 };
    EnterCtrlData (10, &keyallowed, DrawCustKeys, PrintCustKeys, KEYBOARDMOVE);
}


////////////////////////
//
// ENTER CONTROL DATA FOR ANY TYPE OF CONTROL
//
enum
{ FWRD, RIGHT, BKWD, LEFT };
int moveorder[4] = { LEFT, RIGHT, FWRD, BKWD };

void
EnterCtrlData (int index, CustomCtrls * cust, void (*DrawRtn) (int), void (*PrintRtn) (int),
               int type)
{
    int j,z, exit, tick, redraw, which, x, picked, lastFlashTime;
    ControlInfo ci;


    ShootSnd ();
    PrintY = CST_Y + 13 * index;
    IN_ClearKeysDown ();
    exit = 0;
    redraw = 1;
    //
    // FIND FIRST SPOT IN ALLOWED ARRAY
    //
    for (j = 0; j < 4; j++)
        if (cust->allowed[j])
        {
            which = j;
            break;
        }

    do
    {
        if (redraw)
        {
            x = CST_START + CST_SPC * which;
            DrawWindow (5, PrintY - 1, 310, 13, BKGDCOLOR);

            DrawRtn (1);
            DrawWindow (x - 2, PrintY, CST_SPC, 11, TEXTCOLOR);
            DrawOutline (x - 2, PrintY, CST_SPC, 11, 0, HIGHLIGHT);
            SETFONTCOLOR (0, TEXTCOLOR);
            PrintRtn (which);
            PrintX = x;
            SETFONTCOLOR (TEXTCOLOR, BKGDCOLOR);
            VW_UpdateScreen ();
            WaitKeyUp ();
            redraw = 0;
        }

        SDL_Delay(5);
        ReadAnyControl (&ci);

        if (type == MOUSE || type == JOYSTICK)
            if (Keyboard[sc_Enter] || Keyboard[sc_Control] || Keyboard[sc_Alt])
            {
                IN_ClearKeysDown ();
                ci.button0 = ci.button1 = false;
            }

        //
        // CHANGE BUTTON VALUE?
        //
        if ((type != KEYBOARDBTNS && type != KEYBOARDMOVE) && (ci.button0 | ci.button1 | ci.button2 | ci.button3) ||
            ((type == KEYBOARDBTNS || type == KEYBOARDMOVE) && LastScan == sc_Enter))
        {
            lastFlashTime = GetTimeCount();
            tick = picked = 0;
            SETFONTCOLOR (0, TEXTCOLOR);

            if (type == KEYBOARDBTNS || type == KEYBOARDMOVE)
                IN_ClearKeysDown ();

            while(1)
            {
                int button, result = 0;

                //
                // FLASH CURSOR
                //
                if (GetTimeCount() - lastFlashTime > 10)
                {
                    switch (tick)
                    {
                        case 0:
                            VWB_Bar (x, PrintY + 1, CST_SPC - 2, 10, TEXTCOLOR);
                            break;
                        case 1:
                            PrintX = x;
                            US_Print ("?");
                            SD_PlaySound (HITWALLSND);
                    }
                    tick ^= 1;
                    lastFlashTime = GetTimeCount();
                    VW_UpdateScreen ();
                }
                else SDL_Delay(5);

                //
                // WHICH TYPE OF INPUT DO WE PROCESS?
                //
                switch (type)
                {
                    case MOUSE:
                        button = IN_MouseButtons();
                        switch (button)
                        {
                            case 1:
                                result = 1;
                                break;
                            case 2:
                                result = 2;
                                break;
                            case 4:
                                result = 3;
                                break;
                        }

                        if (result)
                        {
                            for (z = 0; z < 4; z++)
                                if (order[which] == buttonmouse[z])
                                {
                                    buttonmouse[z] = bt_nobutton;
                                    break;
                                }

                            buttonmouse[result - 1] = order[which];
                            picked = 1;
                            SD_PlaySound (SHOOTDOORSND);
                        }
                        break;

                    case JOYSTICK:
                        if (ci.button0)
                            result = 1;
                        else if (ci.button1)
                            result = 2;
                        else if (ci.button2)
                            result = 3;
                        else if (ci.button3)
                            result = 4;

                        if (result)
                        {
                            for (z = 0; z < 4; z++)
                            {
                                if (order[which] == buttonjoy[z])
                                {
                                    buttonjoy[z] = bt_nobutton;
                                    break;
                                }
                            }

                            buttonjoy[result - 1] = order[which];
                            picked = 1;
                            SD_PlaySound (SHOOTDOORSND);
                        }
                        break;

                    case KEYBOARDBTNS:
                        if (LastScan && LastScan != sc_Escape)
                        {
                            buttonscan[order[which]] = LastScan;
                            picked = 1;
                            ShootSnd ();
                            IN_ClearKeysDown ();
                        }
                        break;

                    case KEYBOARDMOVE:
                        if (LastScan && LastScan != sc_Escape)
                        {
                            dirscan[moveorder[which]] = LastScan;
                            picked = 1;
                            ShootSnd ();
                            IN_ClearKeysDown ();
                        }
                        break;
                }

                //
                // EXIT INPUT?
                //
                if (Keyboard[sc_Escape] || type != JOYSTICK && ci.button1)
                {
                    picked = 1;
                    SD_PlaySound (ESCPRESSEDSND);
                }

                if(picked) break;

                ReadAnyControl (&ci);
            }

            SETFONTCOLOR (TEXTCOLOR, BKGDCOLOR);
            redraw = 1;
            WaitKeyUp ();
            continue;
        }

        if (ci.button1 || Keyboard[sc_Escape])
            exit = 1;

        //
        // MOVE TO ANOTHER SPOT?
        //
        switch (ci.dir)
        {
            case dir_West:
                do
                {
                    which--;
                    if (which < 0)
                        which = 3;
                }
                while (!cust->allowed[which]);
                redraw = 1;
                SD_PlaySound (MOVEGUN1SND);
                while (ReadAnyControl (&ci), ci.dir != dir_None) SDL_Delay(5);
                IN_ClearKeysDown ();
                break;

            case dir_East:
                do
                {
                    which++;
                    if (which > 3)
                        which = 0;
                }
                while (!cust->allowed[which]);
                redraw = 1;
                SD_PlaySound (MOVEGUN1SND);
                while (ReadAnyControl (&ci), ci.dir != dir_None) SDL_Delay(5);
                IN_ClearKeysDown ();
                break;
            case dir_North:
            case dir_South:
                exit = 1;
        }
    }
    while (!exit);

    SD_PlaySound (ESCPRESSEDSND);
    WaitKeyUp ();
    DrawWindow (5, PrintY - 1, 310, 13, BKGDCOLOR);
}


////////////////////////
//
// FIXUP GUN CURSOR OVERDRAW SHIT
//
void
FixupCustom (int w)
{
    static int lastwhich = -1;
    int y = CST_Y + 26 + w * 13;


    VWB_Hlin (7, 32, y - 1, DEACTIVE);
    VWB_Hlin (7, 32, y + 12, BORD2COLOR);
#ifndef SPEAR
    VWB_Hlin (7, 32, y - 2, BORDCOLOR);
    VWB_Hlin (7, 32, y + 13, BORDCOLOR);
#else
    VWB_Hlin (7, 32, y - 2, BORD2COLOR);
    VWB_Hlin (7, 32, y + 13, BORD2COLOR);
#endif

    switch (w)
    {
        case 0:
            DrawCustMouse (1);
            break;
        case 3:
            DrawCustJoy (1);
            break;
        case 6:
            DrawCustKeybd (1);
            break;
        case 8:
            DrawCustKeys (1);
    }


    if (lastwhich >= 0)
    {
        y = CST_Y + 26 + lastwhich * 13;
        VWB_Hlin (7, 32, y - 1, DEACTIVE);
        VWB_Hlin (7, 32, y + 12, BORD2COLOR);
#ifndef SPEAR
        VWB_Hlin (7, 32, y - 2, BORDCOLOR);
        VWB_Hlin (7, 32, y + 13, BORDCOLOR);
#else
        VWB_Hlin (7, 32, y - 2, BORD2COLOR);
        VWB_Hlin (7, 32, y + 13, BORD2COLOR);
#endif

        if (lastwhich != w)
            switch (lastwhich)
            {
                case 0:
                    DrawCustMouse (0);
                    break;
                case 3:
                    DrawCustJoy (0);
                    break;
                case 6:
                    DrawCustKeybd (0);
                    break;
                case 8:
                    DrawCustKeys (0);
            }
    }

    lastwhich = w;
}


////////////////////////
//
// DRAW CUSTOMIZE SCREEN
//
void
DrawCustomScreen (void)
{
    int i;


#ifdef JAPAN
    VWB_DrawPic (0,0,S_CUSTOMPIC);
    fontnumber = 1;

    PrintX = CST_START;
    PrintY = CST_Y + 26;
    DrawCustMouse (0);

    PrintX = CST_START;
    US_Print ("\n\n\n");
    DrawCustJoy (0);

    PrintX = CST_START;
    US_Print ("\n\n\n");
    DrawCustKeybd (0);

    PrintX = CST_START;
    US_Print ("\n\n\n");
    DrawCustKeys (0);
#else
    ClearMScreen ();
    WindowX = 0;
    WindowW = screenWidth;
    DrawMouseBack ();
    DrawStripes (10);
    VWB_DrawPic (80, 0, C_CUSTOMIZEPIC);

    //
    // MOUSE
    //
    SETFONTCOLOR (READCOLOR, BKGDCOLOR);
    WindowX = 0;
    WindowW = screenWidth;

#ifndef SPEAR
    PrintY = CST_Y;
    US_CPrint ("Mouse\n");
#else
    PrintY = CST_Y + 13;
    VWB_DrawPic (128, 48, C_MOUSEPIC);
#endif

    SETFONTCOLOR (TEXTCOLOR, BKGDCOLOR);
#ifdef SPANISH
    PrintX = CST_START - 16;
    US_Print (STR_CRUN);
    PrintX = CST_START - 16 + CST_SPC * 1;
    US_Print (STR_COPEN);
    PrintX = CST_START - 16 + CST_SPC * 2;
    US_Print (STR_CFIRE);
    PrintX = CST_START - 16 + CST_SPC * 3;
    US_Print (STR_CSTRAFE "\n");
#else
    PrintX = CST_START;
    US_Print (STR_CRUN);
    PrintX = CST_START + CST_SPC * 1;
    US_Print (STR_COPEN);
    PrintX = CST_START + CST_SPC * 2;
    US_Print (STR_CFIRE);
    PrintX = CST_START + CST_SPC * 3;
    US_Print (STR_CSTRAFE "\n");
#endif

    DrawWindow (5, PrintY - 1, 310, 13, BKGDCOLOR);
    DrawCustMouse (0);
    US_Print ("\n");


    //
    // JOYSTICK/PAD
    //
#ifndef SPEAR
    SETFONTCOLOR (READCOLOR, BKGDCOLOR);
    US_CPrint ("Joystick/Gravis GamePad\n");
#else
    PrintY += 13;
    VWB_DrawPic (40, 88, C_JOYSTICKPIC);
#endif

#ifdef SPEAR
    VWB_DrawPic (112, 120, C_KEYBOARDPIC);
#endif

    SETFONTCOLOR (TEXTCOLOR, BKGDCOLOR);
#ifdef SPANISH
    PrintX = CST_START - 16;
    US_Print (STR_CRUN);
    PrintX = CST_START - 16 + CST_SPC * 1;
    US_Print (STR_COPEN);
    PrintX = CST_START - 16 + CST_SPC * 2;
    US_Print (STR_CFIRE);
    PrintX = CST_START - 16 + CST_SPC * 3;
    US_Print (STR_CSTRAFE "\n");
#else
    PrintX = CST_START;
    US_Print (STR_CRUN);
    PrintX = CST_START + CST_SPC * 1;
    US_Print (STR_COPEN);
    PrintX = CST_START + CST_SPC * 2;
    US_Print (STR_CFIRE);
    PrintX = CST_START + CST_SPC * 3;
    US_Print (STR_CSTRAFE "\n");
#endif
    DrawWindow (5, PrintY - 1, 310, 13, BKGDCOLOR);
    DrawCustJoy (0);
    US_Print ("\n");


    //
    // KEYBOARD
    //
#ifndef SPEAR
    SETFONTCOLOR (READCOLOR, BKGDCOLOR);
    US_CPrint ("Keyboard\n");
#else
    PrintY += 13;
#endif
    SETFONTCOLOR (TEXTCOLOR, BKGDCOLOR);
#ifdef SPANISH
    PrintX = CST_START - 16;
    US_Print (STR_CRUN);
    PrintX = CST_START - 16 + CST_SPC * 1;
    US_Print (STR_COPEN);
    PrintX = CST_START - 16 + CST_SPC * 2;
    US_Print (STR_CFIRE);
    PrintX = CST_START - 16 + CST_SPC * 3;
    US_Print (STR_CSTRAFE "\n");
#else
    PrintX = CST_START;
    US_Print (STR_CRUN);
    PrintX = CST_START + CST_SPC * 1;
    US_Print (STR_COPEN);
    PrintX = CST_START + CST_SPC * 2;
    US_Print (STR_CFIRE);
    PrintX = CST_START + CST_SPC * 3;
    US_Print (STR_CSTRAFE "\n");
#endif
    DrawWindow (5, PrintY - 1, 310, 13, BKGDCOLOR);
    DrawCustKeybd (0);
    US_Print ("\n");


    //
    // KEYBOARD MOVE KEYS
    //
    SETFONTCOLOR (TEXTCOLOR, BKGDCOLOR);
#ifdef SPANISH
    PrintX = 4;
    US_Print (STR_LEFT);
    US_Print ("/");
    US_Print (STR_RIGHT);
    US_Print ("/");
    US_Print (STR_FRWD);
    US_Print ("/");
    US_Print (STR_BKWD "\n");
#else
    PrintX = CST_START;
    US_Print (STR_LEFT);
    PrintX = CST_START + CST_SPC * 1;
    US_Print (STR_RIGHT);
    PrintX = CST_START + CST_SPC * 2;
    US_Print (STR_FRWD);
    PrintX = CST_START + CST_SPC * 3;
    US_Print (STR_BKWD "\n");
#endif
    DrawWindow (5, PrintY - 1, 310, 13, BKGDCOLOR);
    DrawCustKeys (0);
#endif
    //
    // PICK STARTING POINT IN MENU
    //
    if (CusItems.curpos < 0)
        for (i = 0; i < CusItems.amount; i++)
            if (CusMenu[i].active)
            {
                CusItems.curpos = i;
                break;
            }


    VW_UpdateScreen ();
    MenuFadeIn ();
}


void
PrintCustMouse (int i)
{
    int j;

    for (j = 0; j < 4; j++)
        if (order[i] == buttonmouse[j])
        {
            PrintX = CST_START + CST_SPC * i;
            US_Print (mbarray[j]);
            break;
        }
}

void
DrawCustMouse (int hilight)
{
    int i, color;


    color = TEXTCOLOR;
    if (hilight)
        color = HIGHLIGHT;
    SETFONTCOLOR (color, BKGDCOLOR);

    if (!mouseenabled)
    {
        SETFONTCOLOR (DEACTIVE, BKGDCOLOR);
        CusMenu[0].active = 0;
    }
    else
        CusMenu[0].active = 1;

    PrintY = CST_Y + 13 * 2;
    for (i = 0; i < 4; i++)
        PrintCustMouse (i);
}

void
PrintCustJoy (int i)
{
    int j;

    for (j = 0; j < 4; j++)
    {
        if (order[i] == buttonjoy[j])
        {
            PrintX = CST_START + CST_SPC * i;
            US_Print (mbarray[j]);
            break;
        }
    }
}

void
DrawCustJoy (int hilight)
{
    int i, color;

    color = TEXTCOLOR;
    if (hilight)
        color = HIGHLIGHT;
    SETFONTCOLOR (color, BKGDCOLOR);

    if (!joystickenabled)
    {
        SETFONTCOLOR (DEACTIVE, BKGDCOLOR);
        CusMenu[3].active = 0;
    }
    else
        CusMenu[3].active = 1;

    PrintY = CST_Y + 13 * 5;
    for (i = 0; i < 4; i++)
        PrintCustJoy (i);
}


void
PrintCustKeybd (int i)
{
    PrintX = CST_START + CST_SPC * i;
    US_Print ((const char *) IN_GetScanName (buttonscan[order[i]]));
}

void
DrawCustKeybd (int hilight)
{
    int i, color;


    color = TEXTCOLOR;
    if (hilight)
        color = HIGHLIGHT;
    SETFONTCOLOR (color, BKGDCOLOR);

    PrintY = CST_Y + 13 * 8;
    for (i = 0; i < 4; i++)
        PrintCustKeybd (i);
}

void
PrintCustKeys (int i)
{
    PrintX = CST_START + CST_SPC * i;
    US_Print ((const char *) IN_GetScanName (dirscan[moveorder[i]]));
}

void
DrawCustKeys (int hilight)
{
    int i, color;


    color = TEXTCOLOR;
    if (hilight)
        color = HIGHLIGHT;
    SETFONTCOLOR (color, BKGDCOLOR);

    PrintY = CST_Y + 13 * 10;
    for (i = 0; i < 4; i++)
        PrintCustKeys (i);
}


////////////////////////////////////////////////////////////////////
//
// CHANGE SCREEN VIEWING SIZE
//
////////////////////////////////////////////////////////////////////
int
CP_ChangeView (int blank)
{
    int exit = 0, oldview, newview;
    ControlInfo ci;

    WindowX = WindowY = 0;
    WindowW = screenWidth;
    WindowH = screenHeight;
    newview = oldview = viewsize;
    DrawChangeView (oldview);
    MenuFadeIn ();

    do
    {
        CheckPause ();
        SDL_Delay(5);
        ReadAnyControl (&ci);
        switch (ci.dir)
        {
            case dir_South:
            case dir_West:
                newview--;
                if (newview < 4)
                    newview = 4;
                if(newview >= 19) DrawChangeView(newview);
                else ShowViewSize (newview);
                VW_UpdateScreen ();
                SD_PlaySound (HITWALLSND);
                TicDelay (10);
                break;

            case dir_North:
            case dir_East:
                newview++;
                if (newview >= 21)
                {
                    newview = 21;
                    DrawChangeView(newview);
                }
                else ShowViewSize (newview);
                VW_UpdateScreen ();
                SD_PlaySound (HITWALLSND);
                TicDelay (10);
                break;
        }

        if (ci.button0 || Keyboard[sc_Enter])
            exit = 1;
        else if (ci.button1 || Keyboard[sc_Escape])
        {
            SD_PlaySound (ESCPRESSEDSND);
            MenuFadeOut ();
            if(screenHeight % 200 != 0)
                VL_ClearScreen(0);
            return 0;
        }
    }
    while (!exit);

    if (oldview != newview)
    {
        SD_PlaySound (SHOOTSND);
        Message (STR_THINK "...");
        NewViewSize (newview);
    }

    ShootSnd ();
    MenuFadeOut ();
    if(screenHeight % 200 != 0)
        VL_ClearScreen(0);

    return 0;
}


/////////////////////////////
//
// DRAW THE CHANGEVIEW SCREEN
//
void
DrawChangeView (int view)
{
    int rescaledHeight = screenHeight / scaleFactor;
    if(view != 21) VWB_Bar (0, rescaledHeight - 40, screenWidth, WL_SY(40), bordercol);

#ifdef JAPAN
    VWB_DrawPic (0,0,S_CHANGEPIC);

    ShowViewSize (view);
#else
    ShowViewSize (view);

    PrintY = (screenHeight / scaleFactor) - 39;
    WindowX = 0;
    WindowY = 320;                                  // TODO: Check this!
    SETFONTCOLOR (HIGHLIGHT, BKGDCOLOR);

    US_CPrint (STR_SIZE1 "\n");
    US_CPrint (STR_SIZE2 "\n");
    US_CPrint (STR_SIZE3);
#endif
    VW_UpdateScreen ();
}


////////////////////////////////////////////////////////////////////
//
// QUIT THIS INFERNAL GAME!
//
////////////////////////////////////////////////////////////////////
int
CP_Quit (int blank)
{
#ifdef JAPAN
    if (GetYorN (7, 11, C_QUITMSGPIC))
#else

#ifdef SPANISH
    if (Confirm (ENDGAMESTR))
#else
    if (Confirm (endStrings[US_RndT () & 0x7 + (US_RndT () & 1)]))
#endif

#endif
    {
        VW_UpdateScreen ();
        SD_MusicOff ();
        SD_StopSound ();
        MenuFadeOut ();
        Quit (NULL);
    }

    DrawMainMenu ();
    return 0;
}


////////////////////////////////////////////////////////////////////
//
// HANDLE INTRO SCREEN (SYSTEM CONFIG)
//
////////////////////////////////////////////////////////////////////
void
IntroScreen (void)
{
    /* PC-FX: this is a pure DOS-era system-config diagnostic (draws main/EMS/
     * XMS memory bars and mouse/joystick/AdLib/SoundBlaster presence
     * indicators) -- meaningless on this hardware, and its unguarded bar
     * coordinates assume the original 320-wide screen (e.g. the XMS-bar loop
     * below draws at x=129..135, past this port's 128-logical-pixel-wide
     * screen -- see platform/wolf_video.c/pcfx_kram.h's "fat pixel" 2px/word
     * packing), which trips VW_Bar's bounds assert and hangs boot (found
     * while verifying the CD asset wiring; same class of bug as the
     * SignonScreen 320-vs-256 crop fix elsewhere in this file/wl_main.c).
     * Nothing downstream depends on this screen having been drawn. */
    return;
#ifdef SPEAR

#define MAINCOLOR       0x4f
#define EMSCOLOR        0x4f
#define XMSCOLOR        0x4f

#else

#define MAINCOLOR       0x6c
#define EMSCOLOR        0x6c    // 0x4f
#define XMSCOLOR        0x6c    // 0x7f

#endif
#define FILLCOLOR       14

//      long memory;
//      long emshere,xmshere;
    int i;
/*      int ems[10]={100,200,300,400,500,600,700,800,900,1000},
                xms[10]={100,200,300,400,500,600,700,800,900,1000};
        int main[10]={32,64,96,128,160,192,224,256,288,320};*/


    //
    // DRAW MAIN MEMORY
    //
#ifdef ABCAUS
    memory = (1023l + mminfo.nearheap + mminfo.farheap) / 1024l;
    for (i = 0; i < 10; i++)
        if (memory >= main[i])
            VWB_Bar (49, 163 - 8 * i, 6, 5, MAINCOLOR - i);

    //
    // DRAW EMS MEMORY
    //
    if (EMSPresent)
    {
        emshere = 4l * EMSPagesAvail;
        for (i = 0; i < 10; i++)
            if (emshere >= ems[i])
                VWB_Bar (89, 163 - 8 * i, 6, 5, EMSCOLOR - i);
    }

    //
    // DRAW XMS MEMORY
    //
    if (XMSPresent)
    {
        xmshere = 4l * XMSPagesAvail;
        for (i = 0; i < 10; i++)
            if (xmshere >= xms[i])
                VWB_Bar (129, 163 - 8 * i, 6, 5, XMSCOLOR - i);
    }
#else
    for (i = 0; i < 10; i++)
        VWB_Bar (49, 163 - 8 * i, 6, 5, MAINCOLOR - i);
    for (i = 0; i < 10; i++)
        VWB_Bar (89, 163 - 8 * i, 6, 5, EMSCOLOR - i);
    for (i = 0; i < 10; i++)
        VWB_Bar (129, 163 - 8 * i, 6, 5, XMSCOLOR - i);
#endif


    //
    // FILL BOXES
    //
    if (MousePresent)
        VWB_Bar (164, 82, 12, 2, FILLCOLOR);

    if (IN_JoyPresent())
        VWB_Bar (164, 105, 12, 2, FILLCOLOR);

    /* The original ticked an AdLib row and a SoundBlaster row separately. This
     * machine has one sound device, so only the digitized (SoundBlaster) row is
     * ticked, and only if the ADPCM bank actually loaded off the CD -- which
     * makes this screen a real report of whether the game will have sound. */
    if (WSND_Ready ())
        VWB_Bar (164, 151, 12, 2, FILLCOLOR);
}


////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////
//
// SUPPORT ROUTINES
//
////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////

////////////////////////////////////////////////////////////////////
//
// Clear Menu screens to dark red
//
////////////////////////////////////////////////////////////////////
void
ClearMScreen (void)
{
#ifndef SPEAR
    /* PC-FX: was a hardcoded 320x200 (the original DOS screen size) -- this
     * port's screen is screenWidth(128 logical, "fat pixel") x screenHeight
     * (240), so a literal 320 tripped VW_Bar's bounds assert (same class of
     * bug as the SignonScreen/IntroScreen/FinishSignon/PG13 fixes elsewhere;
     * found while verifying the CD asset wiring -- this one hangs boot the
     * moment any menu screen is reached, e.g. after the title screen). */
    VWB_Bar (0, 0, screenWidth, screenHeight, BORDCOLOR);
#else
    VWB_DrawPic (0, 0, C_BACKDROPPIC);
#endif
}


////////////////////////////////////////////////////////////////////
//
// Draw a window for a menu
//
////////////////////////////////////////////////////////////////////
void
DrawPicCentered (int y, int chunknum)
{
    /* VWB_DrawPic masks x down to a byte boundary (x &= ~7) because the DOS
     * blitter needed one, so round to the same grid here rather than letting
     * it silently shift the pic left by up to 7 pixels off our centre. */
    int w = (int)pictable[chunknum - STARTPICS].width;
    int x = (((int)screenWidth - w) / 2) & ~7;

    if (x < 0)
        x = 0;
    VWB_DrawPic (x, y, chunknum);
}


/* A menu screen's title banner, with a text fallback.
 *
 * None of the control-panel pics (gfxv_wl6.h chunks 3..42 -- the banners, the
 * gun cursor, the mouse-back strip) are in this port's boot pack: it bakes
 * L_GUYPIC..L_BJWINSPIC and the HUD icons and nothing else (tools/
 * wolf_assets.py LUMP_PICS/ICON_PICS), because the resident arenas are within
 * ~15 KB of full. So VWB_DrawPic on any of them reads width 0 out of pictable
 * and silently draws nothing, and the load/save screen came up with an empty
 * black stripe where its heading should be.
 *
 * Rather than grow the asset budget for two banners, draw the heading with the
 * font that IS baked, centred in the stripe DrawStripes(10) just painted. If
 * the pics are ever added this picks them up again with no further change. */
void
DrawMenuTitle (int chunknum, const char *caption)
{
    word w, h;

    if (pictable[chunknum - STARTPICS].width)
    {
        DrawPicCentered (0, chunknum);
        return;
    }

    fontnumber = 1;
    SETFONTCOLOR (READHCOLOR, 0);
    VW_MeasurePropString (caption, &w, &h);
    PrintX = ((int)screenWidth - (int)w) / 2;
    if (PrintX < 0)
        PrintX = 0;
    /* Centred in the stripe's upper band -- DrawStripes puts a STRIPE-coloured
     * rule at y + WL_SY(22), so stay above that. */
    PrintY = 10 + (WL_SY(22) - (int)h) / 2;
    if (PrintY < 10)
        PrintY = 10;
    US_Print (caption);
    SETFONTCOLOR (TEXTCOLOR, BKGDCOLOR);
}


void
DrawMouseBack (void)
{
    DrawPicCentered ((int)screenHeight - (int)pictable[C_MOUSELBACKPIC - STARTPICS].height,
                     C_MOUSELBACKPIC);
}


void
DrawWindow (int x, int y, int w, int h, int wcolor)
{
    VWB_Bar (x, y, w, h, wcolor);
    DrawOutline (x, y, w, h, BORD2COLOR, DEACTIVE);
}


void
DrawOutline (int x, int y, int w, int h, int color1, int color2)
{
    VWB_Hlin (x, x + w, y, color2);
    VWB_Vlin (y, y + h, x, color2);
    VWB_Hlin (x, x + w, y + h, color1);
    VWB_Vlin (y, y + h, x + w, color1);
}


////////////////////////////////////////////////////////////////////
//
// Setup Control Panel stuff - graphics, etc.
//
////////////////////////////////////////////////////////////////////
void
SetupControlPanel (void)
{
    //
    // CACHE SOUNDS
    //
    SETFONTCOLOR (TEXTCOLOR, BKGDCOLOR);
    fontnumber = 1;
    WindowH = screenHeight;
    if(screenHeight % 200 != 0)
        VL_ClearScreen(0);

    if (ingame)
        MainMenu[savegame].active = 1;

    IN_CenterMouse ();
}

////////////////////////////////////////////////////////////////////
//
// SEE WHICH SAVE GAME FILES ARE AVAILABLE & READ STRING IN
//
////////////////////////////////////////////////////////////////////
void SetupSaveGames()
{
    int i;

    /* Bring up the BIOS backup-memory device and read the three slot headers.
     * A device that is absent, unformatted or full is not an error here: every
     * slot simply reads as empty and the Save entry reports the real reason
     * when the player tries to use it (see SaveError). */
    WSV_Refresh ();

    for (i = 0; i < MaxSaveGames; i++)
    {
        SaveGamesAvail[i] = WSV_SlotUsed (i);
        snprintf (SaveGameNames[i], sizeof(SaveGameNames[i]), "%s", WSV_SlotName (i));
    }
}

////////////////////////////////////////////////////////////////////
//
// Clean up all the Control Panel stuff
//
////////////////////////////////////////////////////////////////////
void
CleanupControlPanel (void)
{
    fontnumber = 0;
}


////////////////////////////////////////////////////////////////////
//
// Handle moving gun around a menu
//
////////////////////////////////////////////////////////////////////
int
HandleMenu (CP_iteminfo * item_i, CP_itemtype * items, void (*routine) (int w))
{
    char key;
    static int redrawitem = 1, lastitem = -1;
    int i, x, y, basey, exit, which, shape;
    int32_t lastBlinkTime, timer;
    ControlInfo ci;


    which = item_i->curpos;
    x = item_i->x & -8;
    basey = item_i->y - 2;
    y = basey + which * 13;

    VWB_DrawPic (x, y, C_CURSOR1PIC);
    SetTextColor (items + which, 1);
    if (redrawitem)
    {
        PrintX = item_i->x + item_i->indent;
        PrintY = item_i->y + which * 13;
        US_Print ((items + which)->string);
    }
    //
    // CALL CUSTOM ROUTINE IF IT IS NEEDED
    //
    if (routine)
        routine (which);
    VW_UpdateScreen ();

    shape = C_CURSOR1PIC;
    timer = 8;
    exit = 0;
    lastBlinkTime = GetTimeCount ();
    IN_ClearKeysDown ();
    IN_ClearTextInput ();

    do
    {
        //
        // CHANGE GUN SHAPE
        //
        if ((int32_t)GetTimeCount () - lastBlinkTime > timer)
        {
            lastBlinkTime = GetTimeCount ();
            if (shape == C_CURSOR1PIC)
            {
                shape = C_CURSOR2PIC;
                timer = 8;
            }
            else
            {
                shape = C_CURSOR1PIC;
                timer = 70;
            }
            VWB_DrawPic (x, y, shape);
            if (routine)
                routine (which);
            VW_UpdateScreen ();
        }
        else SDL_Delay(5);

        CheckPause ();

        //
        // SEE IF ANY KEYS ARE PRESSED FOR INITIAL CHAR FINDING
        //
        key = *textinput;

        IN_ClearTextInput ();

        if (key)
        {
            int ok = 0;

            if (key >= 'a')
                key -= 'a' - 'A';

            for (i = which + 1; i < item_i->amount; i++)
                if ((items + i)->active && (items + i)->string[0] == key)
                {
                    EraseGun (item_i, items, x, y, which);
                    which = i;
                    DrawGun (item_i, items, x, &y, which, basey, routine);
                    ok = 1;
                    IN_ClearKeysDown ();
                    break;
                }

            //
            // DIDN'T FIND A MATCH FIRST TIME THRU. CHECK AGAIN.
            //
            if (!ok)
            {
                for (i = 0; i < which; i++)
                    if ((items + i)->active && (items + i)->string[0] == key)
                    {
                        EraseGun (item_i, items, x, y, which);
                        which = i;
                        DrawGun (item_i, items, x, &y, which, basey, routine);
                        IN_ClearKeysDown ();
                        break;
                    }
            }
        }

        //
        // GET INPUT
        //
        ReadAnyControl (&ci);
        switch (ci.dir)
        {
                ////////////////////////////////////////////////
                //
                // MOVE UP
                //
            case dir_North:

                EraseGun (item_i, items, x, y, which);

                //
                // ANIMATE HALF-STEP
                //
                if (which && (items + which - 1)->active)
                {
                    y -= 6;
                    DrawHalfStep (x, y);
                }

                //
                // MOVE TO NEXT AVAILABLE SPOT
                //
                do
                {
                    if (!which)
                        which = item_i->amount - 1;
                    else
                        which--;
                }
                while (!(items + which)->active);

                DrawGun (item_i, items, x, &y, which, basey, routine);
                //
                // WAIT FOR BUTTON-UP OR DELAY NEXT MOVE
                //
                TicDelay (20);
                break;

                ////////////////////////////////////////////////
                //
                // MOVE DOWN
                //
            case dir_South:

                EraseGun (item_i, items, x, y, which);
                //
                // ANIMATE HALF-STEP
                //
                if (which != item_i->amount - 1 && (items + which + 1)->active)
                {
                    y += 6;
                    DrawHalfStep (x, y);
                }

                do
                {
                    if (which == item_i->amount - 1)
                        which = 0;
                    else
                        which++;
                }
                while (!(items + which)->active);

                DrawGun (item_i, items, x, &y, which, basey, routine);

                //
                // WAIT FOR BUTTON-UP OR DELAY NEXT MOVE
                //
                TicDelay (20);
                break;
        }

        if (ci.button0 || Keyboard[sc_Space] || Keyboard[sc_Enter])
            exit = 1;

        if (ci.button1 && !Keyboard[sc_Alt] || Keyboard[sc_Escape])
            exit = 2;

    }
    while (!exit);


    IN_ClearKeysDown ();

    //
    // ERASE EVERYTHING
    //
    if (lastitem != which)
    {
        VWB_Bar (x - 1, y, 25, 16, BKGDCOLOR);
        PrintX = item_i->x + item_i->indent;
        PrintY = item_i->y + which * 13;
        US_Print ((items + which)->string);
        redrawitem = 1;
    }
    else
        redrawitem = 0;

    if (routine)
        routine (which);
    VW_UpdateScreen ();

    item_i->curpos = which;

    lastitem = which;
    switch (exit)
    {
        case 1:
            //
            // CALL THE ROUTINE
            //
            if ((items + which)->routine != NULL)
            {
                ShootSnd ();
                MenuFadeOut ();
                (items + which)->routine (0);
            }
            return which;

        case 2:
            SD_PlaySound (ESCPRESSEDSND);
            return -1;
    }

    return 0;                   // JUST TO SHUT UP THE ERROR MESSAGES!
}


//
// ERASE GUN & DE-HIGHLIGHT STRING
//
void
EraseGun (CP_iteminfo * item_i, CP_itemtype * items, int x, int y, int which)
{
    if (pictable[C_CURSOR1PIC - STARTPICS].width)   /* see DrawGun */
        VWB_Bar (x - 1, y, 25, 16, BKGDCOLOR);
    SetTextColor (items + which, 0);

    PrintX = item_i->x + item_i->indent;
    PrintY = item_i->y + which * 13;
    US_Print ((items + which)->string);
    VW_UpdateScreen ();
}


//
// DRAW HALF STEP OF GUN TO NEXT POSITION
//
void
DrawHalfStep (int x, int y)
{
    VWB_DrawPic (x, y, C_CURSOR1PIC);
    VW_UpdateScreen ();
    SD_PlaySound (MOVEGUN1SND);
    SDL_Delay (8 * 100 / 7);
}


//
// DRAW GUN AT NEW POSITION
//
void
DrawGun (CP_iteminfo * item_i, CP_itemtype * items, int x, int *y, int which, int basey,
         void (*routine) (int w))
{
    /* PC-FX: this port has no gun-cursor pic and text starts at item_i->x
     * (indent 0), so the old code's `VWB_Bar(x-1, *y, ...)` cleared the FIRST
     * ~25px of the item at the OLD y and then reprinted only the NEW item at
     * the new y -- leaving the just-de-highlighted item truncated ("New Game"
     * -> "~w Game"). EraseGun has already repainted the outgoing item, so here
     * we only clear the INCOMING slot's gutter before printing it. */
    *y = basey + which * 13;
    /* Only clear the gutter if there is actually a cursor pic to put in it.
     * This port bakes none of the control-panel pics, so the bar was erasing a
     * 25x16 strip to draw nothing into -- harmless while the load/save slot
     * boxes started 29 pixels in, but they are full width now and the strip
     * lands inside one. EraseGun presents before the entry is repainted, so it
     * would show as a hole flashing across the box on every cursor move. */
    if (pictable[C_CURSOR1PIC - STARTPICS].width)
    {
        VWB_Bar (x - 1, *y, 25, 16, BKGDCOLOR);
        VWB_DrawPic (x, *y, C_CURSOR1PIC);
    }
    SetTextColor (items + which, 1);

    PrintX = item_i->x + item_i->indent;
    PrintY = item_i->y + which * 13;
    US_Print ((items + which)->string);

    //
    // CALL CUSTOM ROUTINE IF IT IS NEEDED
    //
    if (routine)
        routine (which);
    VW_UpdateScreen ();
    SD_PlaySound (MOVEGUN2SND);
}

////////////////////////////////////////////////////////////////////
//
// DELAY FOR AN AMOUNT OF TICS OR UNTIL CONTROLS ARE INACTIVE
//
////////////////////////////////////////////////////////////////////
void
TicDelay (int count)
{
    ControlInfo ci;

    int32_t startTime = GetTimeCount ();
    do
    {
        SDL_Delay(5);
        ReadAnyControl (&ci);
    }
    while ((int32_t) GetTimeCount () - startTime < count && ci.dir != dir_None);
}


////////////////////////////////////////////////////////////////////
//
// Draw a menu
//
////////////////////////////////////////////////////////////////////
void
DrawMenu (CP_iteminfo * item_i, CP_itemtype * items)
{
    int i, which = item_i->curpos;
    word w, h = 0;
    int maxw = 0, blockh, panelh, maxlines = 1;

    /* PC-FX: simple centered menu. Measure the widest item at the bold menu
     * font and center the whole item block horizontally & (vertically-biased-
     * low) on the 256x240 plane, then left-align every item at that common x
     * so the per-item redraws in HandleMenu/DrawGun/EraseGun (which all use
     * item_i->x + item_i->indent) stay consistent. indent is zeroed since the
     * gun-cursor pics aren't part of this port's boot pack -- selection is
     * shown by highlight colour (SetTextColor) instead. */
    fontnumber = 1;
    for (i = 0; i < item_i->amount; i++)
    {
        /* Measure the widest single line (item strings such as the episode
         * names embed '\n'); a whole-string measure would sum both lines. */
        const char *s = (items + i)->string;
        char line[64];
        int lines = 0;
        for (;;)
        {
            int n = 0;
            while (s[n] && s[n] != '\n' && n < (int)sizeof(line) - 1)
            {
                line[n] = s[n];
                n++;
            }
            line[n] = '\0';
            VW_MeasurePropString (line, &w, &h);
            if ((int)w > maxw)
                maxw = w;
            lines++;
            s += n;
            if (*s == '\n')
                s++;
            if (!*s)
                break;
        }
        if (lines > maxlines)
            maxlines = lines;
    }
    blockh = item_i->amount * 13;

    /* PC-FX: items are spaced 13px apart, but multi-line items (the episode
     * names embed '\n', e.g. "Episode 6\nConfrontation") print a second line
     * below their base position via US_Print. blockh already reserves one line
     * for the last item, so add one font-height per EXTRA line so the last
     * item's continuation fits inside the panel instead of being clipped
     * (Episode 6 "Confrontation" was cut off at the bottom border). */
    panelh = blockh + (maxlines - 1) * (int)h;

    item_i->indent = 0;
    item_i->x = ((int)screenWidth - maxw) / 2;
    if (item_i->x < 0)
        item_i->x = 0;
    item_i->y = ((int)screenHeight - panelh) / 2 + 12;   /* a touch below centre, leaves room for a title */
    if (item_i->y < 20)
        item_i->y = 20;

    /* Panel behind the items (BKGDCOLOR) so the gun-erase bars and any font
     * backdrop match, and the block reads as one centered group. */
    VWB_Bar (item_i->x - 10, item_i->y - 6, maxw + 20, panelh + 10, BKGDCOLOR);
    DrawOutline (item_i->x - 10, item_i->y - 6, maxw + 20, panelh + 10, BORD2COLOR, DEACTIVE);

    WindowX = PrintX = item_i->x + item_i->indent;
    WindowY = PrintY = item_i->y;
    WindowW = screenWidth;
    WindowH = screenHeight;

    for (i = 0; i < item_i->amount; i++)
    {
        SetTextColor (items + i, which == i);

        PrintX = item_i->x + item_i->indent;
        PrintY = item_i->y + i * 13;
        if ((items + i)->active)
            US_Print ((items + i)->string);
        else
        {
            SETFONTCOLOR (DEACTIVE, BKGDCOLOR);
            US_Print ((items + i)->string);
            SETFONTCOLOR (TEXTCOLOR, BKGDCOLOR);
        }
    }
}


////////////////////////////////////////////////////////////////////
//
// SET TEXT COLOR (HIGHLIGHT OR NO)
//
////////////////////////////////////////////////////////////////////
void
SetTextColor (CP_itemtype * items, int hlight)
{
    if (hlight)
    {
        SETFONTCOLOR (color_hlite[items->active], BKGDCOLOR);
    }
    else
    {
        SETFONTCOLOR (color_norml[items->active], BKGDCOLOR);
    }
}


////////////////////////////////////////////////////////////////////
//
// WAIT FOR CTRLKEY-UP OR BUTTON-UP
//
////////////////////////////////////////////////////////////////////
void
WaitKeyUp (void)
{
    ControlInfo ci;
    while (ReadAnyControl (&ci), ci.button0 |
           ci.button1 |
           ci.button2 | ci.button3 | Keyboard[sc_Space] | Keyboard[sc_Enter] | Keyboard[sc_Escape])
    {
        IN_WaitAndProcessEvents();
    }
}


////////////////////////////////////////////////////////////////////
//
// READ KEYBOARD, JOYSTICK AND MOUSE FOR INPUT
//
////////////////////////////////////////////////////////////////////
static int totalMousex = 0, totalMousey = 0;
void
ReadAnyControl (ControlInfo * ci)
{
    int mouseactive = 0;

    IN_ReadControl (ci);

    if (mouseenabled && GrabInput)
    {
        int mousex, mousey, buttons;

        buttons = SDL_GetRelativeMouseState(&mousex, &mousey);

        int middlePressed = buttons & SDL_BUTTON(SDL_BUTTON_MIDDLE);
        int rightPressed = buttons & SDL_BUTTON(SDL_BUTTON_RIGHT);
        buttons &= ~(SDL_BUTTON(SDL_BUTTON_MIDDLE) | SDL_BUTTON(SDL_BUTTON_RIGHT));
        if(middlePressed) buttons |= 1 << 2;
        if(rightPressed) buttons |= 1 << 1;

        totalMousex += mousex;
        totalMousey += mousey;

        if(totalMousey < -SENSITIVE)
        {
            ci->dir = dir_North;
            mouseactive = 1;
        }
        else if(totalMousey > SENSITIVE)
        {
            ci->dir = dir_South;
            mouseactive = 1;
        }

        if(totalMousex  < -SENSITIVE)
        {
            ci->dir = dir_West;
            mouseactive = 1;
        }
        else if(totalMousex  > SENSITIVE)
        {
            ci->dir = dir_East;
            mouseactive = 1;
        }

        if(mouseactive) {
            totalMousex = 0;
            totalMousey = 0;
        }

        if (buttons)
        {
            ci->button0 = buttons & 1;
            ci->button1 = buttons & 2;
            ci->button2 = buttons & 4;
            ci->button3 = false;
            mouseactive = 1;
        }
    }

    if (joystickenabled && !mouseactive)
    {
        int jx, jy, jb;

        IN_GetJoyDelta (&jx, &jy);
        if (jy < -SENSITIVE)
            ci->dir = dir_North;
        else if (jy > SENSITIVE)
            ci->dir = dir_South;

        if (jx < -SENSITIVE)
            ci->dir = dir_West;
        else if (jx > SENSITIVE)
            ci->dir = dir_East;

        jb = IN_JoyButtons ();
        if (jb)
        {
            ci->button0 = jb & 1;
            ci->button1 = jb & 2;
            ci->button2 = jb & 4;
            ci->button3 = jb & 8;
        }
    }
}


////////////////////////////////////////////////////////////////////
//
// DRAW DIALOG AND CONFIRM YES OR NO TO QUESTION
//
////////////////////////////////////////////////////////////////////
int
Confirm (const char *string)
{
    int xit = 0, x, y, tick = 0, lastBlinkTime;
    int whichsnd[2] = { ESCPRESSEDSND, SHOOTSND };
    ControlInfo ci;

    Message (string);
    IN_ClearKeysDown ();
    WaitKeyUp ();

    //
    // BLINK CURSOR
    //
    x = PrintX;
    y = PrintY;
    lastBlinkTime = GetTimeCount();

    do
    {
        ReadAnyControl(&ci);

        if (GetTimeCount() - lastBlinkTime >= 10)
        {
            switch (tick)
            {
                case 0:
                    VWB_Bar (x, y, 8, 13, TEXTCOLOR);
                    break;
                case 1:
                    PrintX = x;
                    PrintY = y;
                    US_Print ("_");
            }
            VW_UpdateScreen ();
            tick ^= 1;
            lastBlinkTime = GetTimeCount();
        }
        else SDL_Delay(5);

#ifdef SPANISH
    }
    while (!Keyboard[sc_S] && !Keyboard[sc_N] && !Keyboard[sc_Escape]);
#else
    }
    while (!Keyboard[sc_Y] && !Keyboard[sc_N] && !Keyboard[sc_Escape] && !ci.button0 && !ci.button1);
#endif

#ifdef SPANISH
    if (Keyboard[sc_S] || ci.button0)
    {
        xit = 1;
        ShootSnd ();
    }
#else
    if (Keyboard[sc_Y] || ci.button0)
    {
        xit = 1;
        ShootSnd ();
    }
#endif

    IN_ClearKeysDown ();
    WaitKeyUp ();

    SD_PlaySound (whichsnd[xit]);

    return xit;
}

#ifdef JAPAN
////////////////////////////////////////////////////////////////////
//
// DRAW MESSAGE & GET Y OR N
//
////////////////////////////////////////////////////////////////////
int
GetYorN (int x, int y, int pic)
{
    int xit = 0;
    soundnames whichsnd[2] = { ESCPRESSEDSND, SHOOTSND };

    VWB_DrawPic (x * 8, y * 8, pic);
    VW_UpdateScreen ();
    IN_ClearKeysDown ();

    do
    {
        IN_WaitAndProcessEvents();
    }
#ifdef SPANISH
    while (!Keyboard[sc_S] && !Keyboard[sc_N] && !Keyboard[sc_Escape]);
#else
    while (!Keyboard[sc_Y] && !Keyboard[sc_N] && !Keyboard[sc_Escape]);
#endif

#ifdef SPANISH
    if (Keyboard[sc_S])
    {
        xit = 1;
        ShootSnd ();
    }

    while (Keyboard[sc_S] || Keyboard[sc_N] || Keyboard[sc_Escape])
        IN_WaitAndProcessEvents();

#else

    if (Keyboard[sc_Y])
    {
        xit = 1;
        ShootSnd ();
    }

    while (Keyboard[sc_Y] || Keyboard[sc_N] || Keyboard[sc_Escape])
        IN_WaitAndProcessEvents();
#endif

    IN_ClearKeysDown ();
    SD_PlaySound (whichsnd[xit]);
    return xit;
}
#endif


////////////////////////////////////////////////////////////////////
//
// PRINT A MESSAGE IN A WINDOW
//
////////////////////////////////////////////////////////////////////
void
Message (const char *string)
{
    int h = 0, w = 0, mw = 0, i, len = (int) strlen(string);
    fontstruct *font;

    fontnumber = 1;
    font = (fontstruct *) grsegs[STARTFONT + fontnumber];
    h = font->height;
    for (i = 0; i < len; i++)
    {
        if (string[i] == '\n')
        {
            if (w > mw)
                mw = w;
            w = 0;
            h += font->height;
        }
        else
            w += font->width[(byte)string[i]];
    }

    if (w + 10 > mw)
        mw = w + 10;

    PrintY = (WindowH / 2) - h / 2;
    PrintX = WindowX = ((int)screenWidth - mw) / 2;   /* PC-FX: center on 256-wide plane, not DOS 160 */

    DrawWindow (WindowX - 5, PrintY - 5, mw + 10, h + 10, TEXTCOLOR);
    DrawOutline (WindowX - 5, PrintY - 5, mw + 10, h + 10, 0, HIGHLIGHT);
    SETFONTCOLOR (0, TEXTCOLOR);
    US_Print (string);
    VW_UpdateScreen ();
}

////////////////////////////////////////////////////////////////////
//
// THIS MAY BE FIXED A LITTLE LATER...
//
////////////////////////////////////////////////////////////////////
static int lastmusic;

int
StartCPMusic (int song)
{
    int lastoffs;

    lastmusic = song;

    /* PC-FX: don't stop-and-restart the CD-DA track if `song` already
     * resolves to the one currently playing -- SD_MusicOff() issues a
     * real, audible stop command regardless of whether SD_StartMusic would
     * just reselect the same track right after (several musicnames chunks
     * share a track, e.g. MENUSONG/INTROSONG both resolve to the title
     * track, so title -> menu used to cut and restart it for no reason).
     * SD_MusicOff()'s return value (an AudioT resume offset on DOS) has no
     * CD-DA equivalent -- id_sd.c's SD_ContinueMusic ignores it -- so 0 is
     * as good a "didn't stop anything" answer as any. */
    if (SD_MusicPlaying () &&
        SD_MusicChunkTrack (STARTMUSIC + song) == SD_MusicCurrentTrack ())
        return 0;

    lastoffs = SD_MusicOff ();

    SD_StartMusic(STARTMUSIC + song);
    return lastoffs;
}

void
FreeMusic (void)
{
    /* Music chunks were AUDIOT lumps cached in main RAM; nothing is cached
     * now (see src/id_sd.c), so there is nothing to release. */
}


///////////////////////////////////////////////////////////////////////////
//
//      IN_GetScanName() - Returns a string containing the name of the
//              specified scan code
//
///////////////////////////////////////////////////////////////////////////
const char *
IN_GetScanName (ScanCode scan)
{
    return ScanNames[scan];
}


///////////////////////////////////////////////////////////////////////////
//
// CHECK FOR PAUSE KEY (FOR MUSIC ONLY)
//
///////////////////////////////////////////////////////////////////////////
void
CheckPause (void)
{
    if (Paused)
    {
        switch (SoundStatus)
        {
            case 0:
                SD_MusicOn ();
                break;
            case 1:
                SD_MusicOff ();
                break;
        }

        SoundStatus ^= 1;
        VW_WaitVBL (3);
        IN_ClearKeysDown ();
        Paused = false;
    }
}


///////////////////////////////////////////////////////////////////////////
//
// DRAW GUN CURSOR AT CORRECT POSITION IN MENU
//
///////////////////////////////////////////////////////////////////////////
void
DrawMenuGun (CP_iteminfo * iteminfo)
{
    int x, y;


    x = iteminfo->x;
    y = iteminfo->y + iteminfo->curpos * 13 - 2;
    VWB_DrawPic (x, y, C_CURSOR1PIC);
}


///////////////////////////////////////////////////////////////////////////
//
// DRAW SCREEN TITLE STRIPES
//
///////////////////////////////////////////////////////////////////////////
void
DrawStripes (int y)
{
#ifndef SPEAR
    VWB_Bar (0, y, screenWidth, WL_SY(24), 0);
    VWB_Hlin (0, screenWidth - 1, y + WL_SY(22), STRIPE);
#else
    VWB_Bar (0, y, screenWidth, WL_SY(22), 0);
    VWB_Hlin (0, screenWidth - 1, y + WL_SY(23), 0);
#endif
}

void
ShootSnd (void)
{
    SD_PlaySound (SHOOTSND);
}


///////////////////////////////////////////////////////////////////////////
//
// CHECK FOR EPISODES
//
///////////////////////////////////////////////////////////////////////////
void
CheckForEpisodes (void)
{
    struct stat statbuf;
    (void)statbuf;

    /* PC-FX: no $HOME/filesystem to default a save-config directory into or
     * mkdir -- found while verifying the CD asset wiring below: getenv("HOME")
     * returns NULL here (no environment), which made the ORIGINAL DOS-era
     * "$HOME/.wolf4sdl" block below call Quit() unconditionally on every
     * single boot, before InitGame()/SignonScreen() ever ran (so nothing was
     * ever drawn -- looked identical to a hang, "audio_frames" kept climbing
     * because Quit()->exit() jumps back to the crt0 entry point and reboots
     * the whole program in a tight loop, not because the CPU was stuck).
     * configdir[0] just stays "" (its BSS-zeroed default); every other use
     * site already treats an empty configdir as "no save directory" safely,
     * so this is a clean no-op here, not a partial feature. */
#if 0
    // On Linux like systems, the configdir defaults to $HOME/.wolf4sdl
#if !defined(_WIN32) && !defined(_arch_dreamcast)
    if(configdir[0] == 0)
    {
        // Set config location to home directory for multi-user support
        char *homedir = getenv("HOME");
        if(homedir == NULL)
        {
            Quit("Your $HOME directory is not defined. You must set this before playing.");
        }
        #define WOLFDIR "/.wolf4sdl"
        if(strlen(homedir) + sizeof(WOLFDIR) > sizeof(configdir))
        {
            Quit("Your $HOME directory path is too long. It cannot be used for saving games.");
        }
        snprintf(configdir, sizeof(configdir), "%s" WOLFDIR, homedir);
    }
#endif

    if(configdir[0] != 0)
    {
        // Ensure config directory exists and create if necessary
        if(stat(configdir, &statbuf) != 0)
        {
#ifdef _WIN32
            if(_mkdir(configdir) != 0)
#else
            if(mkdir(configdir, 0755) != 0)
#endif
            {
                Quit("The configuration directory \"%s\" could not be created.", configdir);
            }
        }
    }
#endif

//
// JAPANESE VERSION
//
#ifdef JAPAN
#ifdef JAPDEMO
    if(!stat("vswap.wj1", &statbuf))
    {
        snprintf (extension,sizeof(extension),"wj1");
#else
    if(!stat("vswap.wj6", &statbuf))
    {
        snprintf (extension,sizeof(extension),"wj6");
#endif
        EpisodeSelect[1] =
        EpisodeSelect[2] =
        EpisodeSelect[3] =
        EpisodeSelect[4] =
        EpisodeSelect[5] = 1;
    }
    else
        Quit ("NO JAPANESE WOLFENSTEIN 3-D DATA FILES to be found!");
#else

//
// ENGLISH
//
#ifdef UPLOAD
    if(!stat("vswap.wl1", &statbuf))
        snprintf (extension,sizeof(extension),"wl1");
    else
        Quit ("NO WOLFENSTEIN 3-D DATA FILES to be found!");
#else
#ifndef SPEAR
    /* PC-FX: no VSWAP.WL6/WL3/WL1 to stat() -- there's no filesystem, only
     * the CD map-pack (platform/pcfx_mappack.h, wired up in id_ca.c/id_pm.c).
     * This build's asset pipeline (tools/wolf_assets.py) always bakes the
     * full 6-episode WL6 registered-style level set (wolf_mappacks.bin has
     * E1..E6, confirmed at build time), so hardcode exactly the branch the
     * original stat("vswap.wl6",...) success case took -- every stat() call
     * here would otherwise unconditionally fail and fall through to the
     * "NO WOLFENSTEIN 3-D DATA FILES" Quit(), before InitGame() ever runs
     * (found while verifying the CD asset wiring; see the CheckForEpisodes
     * comment above for how that manifested as an apparent black-screen hang). */
    snprintf (extension,sizeof(extension),"wl6");
    NewEmenu[2].active =
    NewEmenu[4].active =
    NewEmenu[6].active =
    NewEmenu[8].active =
    NewEmenu[10].active =
    EpisodeSelect[1] =
    EpisodeSelect[2] =
    EpisodeSelect[3] =
    EpisodeSelect[4] =
    EpisodeSelect[5] = 1;
#endif
#endif


#ifdef SPEAR
#ifndef SPEARDEMO
    if(param_mission == 0)
    {
        if(!stat("vswap.sod", &statbuf))
            snprintf (extension,sizeof(extension),"sod");
        else
            Quit ("NO SPEAR OF DESTINY DATA FILES TO BE FOUND!");
    }
    else if(param_mission == 1)
    {
        if(!stat("vswap.sd1", &statbuf))
            snprintf (extension,sizeof(extension),"sd1");
        else
            Quit ("NO SPEAR OF DESTINY DATA FILES TO BE FOUND!");
    }
    else if(param_mission == 2)
    {
        if(!stat("vswap.sd2", &statbuf))
            snprintf (extension,sizeof(extension),"sd2");
        else
            Quit ("NO SPEAR OF DESTINY DATA FILES TO BE FOUND!");
    }
    else if(param_mission == 3)
    {
        if(!stat("vswap.sd3", &statbuf))
            snprintf (extension,sizeof(extension),"sd3");
        else
            Quit ("NO SPEAR OF DESTINY DATA FILES TO BE FOUND!");
    }
    else
        Quit ("UNSUPPORTED MISSION!");
#else
    if(!stat("vswap.sdm", &statbuf))
    {
        snprintf (extension,sizeof(extension),"sdm");
    }
    else
        Quit ("NO SPEAR OF DESTINY DEMO DATA FILES TO BE FOUND!");
#endif
#endif

#ifndef SPEAR
#ifndef GOODTIMES
    strncat (helpfilename,extension,sizeof(helpfilename) - strlen(helpfilename) - 1);
#endif
    strncat (endfilename,extension,sizeof(endfilename) - strlen(endfilename) - 1);
#endif
#endif
    strncat (configname,extension,sizeof(configname) - strlen(configname) - 1);
    strncat (demoname,extension,sizeof(demoname) - strlen(demoname) - 1);
}
