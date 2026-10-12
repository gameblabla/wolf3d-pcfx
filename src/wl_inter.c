// WL_INTER.C

#include "wl_def.h"
#include "wolf_video.h"
#include "pcfx_weapon.h"    /* pcfx_weapon_hide: park the VDC weapon sprite */

LRstruct LevelRatios[LRpack];
int32_t lastBreathTime = 0;

/* ---------------------------------------------------------------------------
 * PC-FX BETWEEN-LEVELS LAYOUT (256x208 instead of DOS's 320x160).
 *
 * Every string on these screens is composed by Write() out of the 16x16
 * L_APIC..L_ZPIC / L_NUM0PIC.. lump pics (8x16 for ':' '!' '\''), so all the
 * coordinates below are in 8-PIXEL CELLS and a character advances TWO of them.
 * The DOS layout runs right out to x=312 (e.g. "treasure ratio    %" from cell
 * 1 is 19 chars = 304px, and the ratio numbers right-align to cell 37 = x296),
 * which this port's KING plane -- 256px wide, see id_vl.c's screenWidth --
 * simply doesn't have. VL_MemToScreenScaledCoord clips rather than asserting,
 * so the DOS layout didn't crash: it silently lost everything past x=256,
 * which is most of the numbers. Everything here targets a right edge of x=240,
 * i.e. a 16px margin on every line.
 *
 * The art stays at its ORIGINAL resolution, and that is what drives the rest:
 * a 104px-wide BJ portrait leaves only 136px beside it (cell 13 = x104..240),
 * and 136px is exactly what a label and its value need side by side with no
 * gap at all ("time" is 64px, mm:ss is 72px). So DOS's label-then-value rows
 * don't survive here, and two things move:
 *
 *   - The headline ("floor N" / "completed", 144px, or the secret floor's
 *     152px "completed!") doesn't fit beside the portrait at all. It is
 *     centred across the full width ABOVE the portrait, which in turn sits
 *     lower than DOS's y=16.
 *   - Every stat VALUE goes on its own row under its label rather than to the
 *     right of it. That also solves the bonus counter, where a six-digit total
 *     right-aligned to x=240 would have run back into the "bonus" label.
 *
 * Both are paid for out of vertical room DOS didn't have: 208 usable rows
 * above the 32-row VDC HUD strip, against DOS's 160.
 *
 * The ratio rows sit below the portrait and use foreign.h's SHORT
 * (Victory-style) STR_RAT* labels rather than the long STR_RAT2* "... ratio
 * ..." ones: "treasure ratio" alone is 14 chars = 224px, which leaves no room
 * for the number. Their start cells are staggered (12/8/4) exactly the way DOS
 * staggers its own, so the trailing '%' of all three lands in the same column
 * -- here cell 28 (x=224..240), with the number right-aligned against it.
 * ------------------------------------------------------------------------ */
#define IX_HEAD_C        7      /* "completed" (144px) centred across 256      */
#define IX_HEADFLOOR_C   9      /* "floor" + its number, centred as a pair     */
#define IX_LEVELNUM_C   20
#define IX_SECRET_C      4      /* "secret floor" (192px) centred              */
#define IX_SECRETDONE_C  6      /* "completed!" (152px) centred                */
#define IX_TEXT_C       13      /* stat labels, in the 136px beside the portrait */
#define IX_NUM_C        21      /* time / par-time digits: x168..240           */
#define IX_RIGHT_C      30      /* bonus numbers right-align here (x=240)      */
#define IX_RATIO_C      28      /* ratio numbers right-align here (x=224), '%' follows */
#define IX_RATKILL_C    12      /* start cells that put each STR_RAT*'s '%' in */
#define IX_RATSECRET_C   8      /* column IX_RATIO_C -- 9/11/13 chars long     */
#define IX_RATTREASURE_C 4

/* 2026-10 (c10): VERTICAL PLACEMENT. Both stat pages were laid out from the
 * very top line of the 240-line screen: this page's headline ("floor N" /
 * "completed", or "secret floor") on rows 0-15, Victory's portrait from row 8.
 * A TV's overscan hides the top lines, and so does Mednafen's default view, so
 * the headline was cut off. Neither page shows the HUD strip (the bottom 32
 * rows are as free as the rest), so each is moved down, as a whole, to sit
 * centred on the full 240 lines. Every y on the two pages goes through these:
 * IXWrite/VXWrite for the 16x16 letters (Write's rows, plus the offset in
 * pixels), and the offset added to the few pics drawn by pixel row. */
#define IX_TOP          20      /* LevelCompleted: rows 0..200 -> 20..220      */
#define VX_TOP          28      /* Victory: rows 8..176 -> 36..204             */

static void WriteY (int x, int ny, const char *string);  /* Write, pixel row */

/* 2026-10 (c10): CODE PLACEMENT. The placement above makes this file's code
 * 60 bytes longer (a pixel row needs a 4-byte immediate where a row number
 * fitted in 2, plus the Write wrapper). Everything linked after this file --
 * the game loop, actors, player, video, sound -- would move up 60 bytes onto
 * different instruction-cache lines (1 KB, direct mapped; see the HOT CODE
 * LAYOUT notes in platform/pcfx_hot.ld), and that alone cost 0.1% on the
 * turning bench. So this file's .text is kept at exactly c9's length: Write
 * and ClearSplitVWB (64 bytes; neither runs during play) go in .wolf_cold.*
 * sections, which the link script puts in a gap between the hot routines
 * (code that never runs takes no cache lines), and WriteY's section carries
 * the 4 bytes left over. Every function outside this file keeps its c9
 * address, and .text ends where it did. If this file changes size again
 * nothing breaks: the code after it just moves. */
#define WOLF_COLDFN(n) __attribute__((section(".wolf_cold." #n)))
__asm__ (".section .text.WriteY,\"ax\",@progbits\n\t.skip 4\n\t.previous");
#define IXWrite(x, y, s)  WriteY ((x), (y) * 8 + IX_TOP, (s))
#define VXWrite(x, y, s)  WriteY ((x), (y) * 8 + VX_TOP, (s))

/* The BJ portrait, at its full 104x88. It shares a vertical band with the stat
 * column beside it: below the headline (which ends at y32) and above the ratio
 * rows (which start at y152). 88 tall centred in that 120-tall band puts it at
 * y48, with an equal 16px above and below (all before IX_TOP is added).
 * VWB_DrawPic masks x to a multiple of 8, so IX_GUY_X must be one; y is not
 * masked. */
#define IX_GUY_X         0
#define IX_GUY_Y        (48 + IX_TOP)
#define IX_GUY_W       104
#define IX_GUY_H        88

#define IX_BJWINS_X      8      /* Victory's 88x88 L_BJWINSPIC */
#define IX_BJWINS_Y     (8 + VX_TOP)


//==========================================================================

/*
==================
=
= CLearSplitVWB
=
==================
*/

WOLF_COLDFN(ClearSplitVWB) void
ClearSplitVWB (void)
{
    WindowX = 0;
    WindowY = 0;
    WindowW = 320;
    WindowH = 160;
}


//==========================================================================

#ifdef SPEAR
#ifndef SPEARDEMO
////////////////////////////////////////////////////////
//
// End of Spear of Destiny
//
////////////////////////////////////////////////////////

void
EndScreen (int palette, int screen)
{
    SDL_Color pal[256];
    VWB_DrawPic (0,0,screen);
    VW_UpdateScreen ();
    VL_ConvertPalette(grsegs[palette], pal, 256);
    VL_FadeIn (0, 255, pal, 30);
    IN_ClearKeysDown ();
    IN_Ack ();
    VW_FadeOut ();
}


void
EndSpear (void)
{
    SDL_Color pal[256];

    EndScreen (END1PALETTE, ENDSCREEN11PIC);

    VWB_DrawPic (0,0,ENDSCREEN3PIC);
    VW_UpdateScreen ();
    VL_ConvertPalette(grsegs[END3PALETTE], pal, 256);
    VL_FadeIn (0, 255, pal, 30);
    fontnumber = 0;
    fontcolor = 0xd0;
    WindowX = 0;
    WindowW = 320;
    PrintX = 0;
    PrintY = 180;
    US_CPrint (STR_ENDGAME1 "\n");
    US_CPrint (STR_ENDGAME2);
    VW_UpdateScreen ();
    IN_UserInput(700);

    PrintX = 0;
    PrintY = 180;
    VWB_Bar (0, 180, 320, 20, 0);
    US_CPrint (STR_ENDGAME3 "\n");
    US_CPrint (STR_ENDGAME4);
    VW_UpdateScreen ();
    IN_UserInput(700);

    VW_FadeOut ();

    EndScreen (END4PALETTE, ENDSCREEN4PIC);
    EndScreen (END5PALETTE, ENDSCREEN5PIC);
    EndScreen (END6PALETTE, ENDSCREEN6PIC);
    EndScreen (END7PALETTE, ENDSCREEN7PIC);
    EndScreen (END8PALETTE, ENDSCREEN8PIC);
    EndScreen (END9PALETTE, ENDSCREEN9PIC);

    EndScreen (END2PALETTE, ENDSCREEN12PIC);

    MainMenu[savegame].active = 0;
}
#endif
#endif

//==========================================================================

/*
==================
=
= Victory
=
==================
*/

void
Victory (void)
{
#ifndef SPEARDEMO
    int32_t sec;
    int i, min, kr, sr, tr, x;
    char tempstr[8];

/* PC-FX 256-wide layout, same reasoning as the IX_* block at the top of this
 * file: RATIOX 4 puts the ratio numbers' right edge (RATIOX+24) in the shared
 * IX_RATIO_C column, and the rows move below the 88x88 L_BJWINSPIC. Only 136px
 * are free beside that portrait, so STR_TOTALTIME's "total time" (160px) is
 * written as two lines rather than one. */
#define RATIOX  4
#define RATIOY  16
#define TIMEX   IX_NUM_C        /* the mm:ss digits: x168..240, same column as
                                 * LevelCompleted's */
#define TIMEY   9


#ifdef SPEAR
    StartCPMusic (XTHEEND_MUS);

    VWB_Bar (0, 0, 320, 200, VIEWCOLOR);
    VWB_DrawPic (124, 44, BJCOLLAPSE1PIC);
    VW_UpdateScreen ();
    VW_FadeIn ();
    VW_WaitVBL (2 * 70);
    VWB_DrawPic (124, 44, BJCOLLAPSE2PIC);
    VW_UpdateScreen ();
    VW_WaitVBL (105);
    VWB_DrawPic (124, 44, BJCOLLAPSE3PIC);
    VW_UpdateScreen ();
    VW_WaitVBL (105);
    VWB_DrawPic (124, 44, BJCOLLAPSE4PIC);
    VW_UpdateScreen ();
    VW_WaitVBL (3 * 70);

    VL_FadeOut (0, 255, 0, 17, 17, 5);
#endif

    StartCPMusic (URAHERO_MUS);
    ClearSplitVWB ();

    /* PC-FX: clear the whole plane and park the weapon sprite -- see the same
     * two calls in LevelCompleted for why. */
    VWB_Bar (0, 0, screenWidth, screenHeight, VIEWCOLOR);
    pcfx_weapon_hide ();
    if (bordercol != VIEWCOLOR)
        DrawStatusBorder (VIEWCOLOR);

#ifdef JAPAN
#ifndef JAPDEMO
    VWB_DrawPic (0, 0, C_ENDRATIOSPIC);
#endif
#else
    VXWrite (IX_TEXT_C, 2, STR_YOUWIN);

    VXWrite (IX_TEXT_C, TIMEY - 4, "total\ntime");

    VXWrite (8, RATIOY - 3, "averages");

#ifdef SPANISH
    VXWrite (RATIOX + 2, RATIOY, STR_RATKILL);
    VXWrite (RATIOX + 2, RATIOY + 2, STR_RATSECRET);
    VXWrite (RATIOX + 2, RATIOY + 4, STR_RATTREASURE);
#else
    VXWrite (RATIOX + 8, RATIOY, STR_RATKILL);
    VXWrite (RATIOX + 4, RATIOY + 2, STR_RATSECRET);
    VXWrite (RATIOX, RATIOY + 4, STR_RATTREASURE);
#endif

#endif

#ifndef JAPDEMO
    VWB_DrawPic (IX_BJWINS_X, IX_BJWINS_Y, L_BJWINSPIC);
#endif


    for (kr = sr = tr = sec = i = 0; i < LRpack; i++)
    {
        sec += LevelRatios[i].time;
        kr += LevelRatios[i].kill;
        sr += LevelRatios[i].secret;
        tr += LevelRatios[i].treasure;
    }

#ifndef SPEAR
    kr /= LRpack;
    sr /= LRpack;
    tr /= LRpack;
#else
    kr /= 14;
    sr /= 14;
    tr /= 14;
#endif

    min = sec / 60;
    sec %= 60;

    if (min > 99)
        min = sec = 99;

    i = TIMEX * 8;
    VWB_DrawPic (i, TIMEY * 8 + VX_TOP, L_NUM0PIC + (min / 10));
    i += 2 * 8;
    VWB_DrawPic (i, TIMEY * 8 + VX_TOP, L_NUM0PIC + (min % 10));
    i += 2 * 8;
    VXWrite (i / 8, TIMEY, ":");
    i += 1 * 8;
    VWB_DrawPic (i, TIMEY * 8 + VX_TOP, L_NUM0PIC + (sec / 10));
    i += 2 * 8;
    VWB_DrawPic (i, TIMEY * 8 + VX_TOP, L_NUM0PIC + (sec % 10));
    VW_UpdateScreen ();

    itoa (kr, tempstr, 10);
    x = RATIOX + 24 - (int) strlen(tempstr) * 2;
    VXWrite (x, RATIOY, tempstr);

    itoa (sr, tempstr, 10);
    x = RATIOX + 24 - (int) strlen(tempstr) * 2;
    VXWrite (x, RATIOY + 2, tempstr);

    itoa (tr, tempstr, 10);
    x = RATIOX + 24 - (int) strlen(tempstr) * 2;
    VXWrite (x, RATIOY + 4, tempstr);

#ifndef SPANISH
#ifndef UPLOAD
#ifndef SPEAR
    //
    // TOTAL TIME VERIFICATION CODE
    //
    /* PC-FX: dropped. This mail-in "time code" verification gimmick hangs off
     * C_TIMECODEPIC, which this port's boot pack doesn't bake, and its DOS
     * column (x=240) has no room left for the 3-letter code at 256 wide. */
    if (0 && gamestate.difficulty >= gd_medium)
    {
        VWB_DrawPic (30 * 8, TIMEY * 8 + VX_TOP, C_TIMECODEPIC);
        fontnumber = 0;
        fontcolor = READHCOLOR;
        PrintX = 30 * 8 - 3;
        PrintY = TIMEY * 8 + VX_TOP + 8;
        PrintX += 4;
        tempstr[0] = (((min / 10) ^ (min % 10)) ^ 0xa) + 'A';
        tempstr[1] = (int) ((((sec / 10) ^ (sec % 10)) ^ 0xa) + 'A');
        tempstr[2] = (tempstr[0] ^ tempstr[1]) + 'A';
        tempstr[3] = 0;
        US_Print (tempstr);
    }
#endif
#endif
#endif

    fontnumber = 1;

    VW_UpdateScreen ();
    VW_FadeIn ();

    IN_Ack ();

    VW_FadeOut ();
    if(screenHeight % 200 != 0)
        VL_ClearScreen(0);

    MainMenu[savegame].active = 0;  // ADDEDFIX 3 - Tricob

#ifndef SPEAR
    EndText ();
#else
    EndSpear ();
#endif

#endif // SPEARDEMO
}


//==========================================================================

#ifndef JAPAN
/*
==================
=
= PG13
=
==================
*/

void
PG13 (void)
{
    /* PC-FX: this is the DOS-era "PG-13 rating" content-warning splash --
     * its background bar and PG13PIC draw position both assume the
     * original 320-wide screen (this port's screen is 128 logical px wide,
     * see the SignonScreen/IntroScreen/FinishSignon comments elsewhere for
     * the same class of bug), and PG13PIC isn't one of the pics the boot
     * pack bakes (tools/wolf_assets.py's ICON_PICS set), so grsegs[PG13PIC]
     * is NULL here too. Skip it outright -- nothing downstream depends on
     * this screen having been shown. */
    return;
    VW_FadeOut ();
    VWB_Bar (0, 0, 320, 200, 0x82);     // background

    VWB_DrawPic (216, 110, PG13PIC);
    VW_UpdateScreen ();

    VW_FadeIn ();
    IN_UserInput (TickBase * 7);

    VW_FadeOut ();
}
#endif


//==========================================================================

WOLF_COLDFN(Write) void
Write (int x, int y, const char *string)
{
    WriteY (x, y * 8, string);
}

/* Write with the row given in pixels (c10: the stat pages' placement, see
 * IX_TOP). Write itself is the original interface, rows of 8 pixels. */
static void
WriteY (int x, int ny, const char *string)
{
    static const int alpha[] = { L_NUM0PIC, L_NUM1PIC, L_NUM2PIC, L_NUM3PIC, L_NUM4PIC, L_NUM5PIC,
        L_NUM6PIC, L_NUM7PIC, L_NUM8PIC, L_NUM9PIC, L_COLONPIC, 0, 0, 0, 0, 0, 0, L_APIC, L_BPIC,
        L_CPIC, L_DPIC, L_EPIC, L_FPIC, L_GPIC, L_HPIC, L_IPIC, L_JPIC, L_KPIC,
        L_LPIC, L_MPIC, L_NPIC, L_OPIC, L_PPIC, L_QPIC, L_RPIC, L_SPIC, L_TPIC,
        L_UPIC, L_VPIC, L_WPIC, L_XPIC, L_YPIC, L_ZPIC
    };

    int i, ox, nx, len = (int) strlen(string);
    byte ch;

    ox = nx = x * 8;
    for (i = 0; i < len; i++)
    {
        if (string[i] == '\n')
        {
            nx = ox;
            ny += 16;
        }
        else
        {
            ch = (byte)string[i];

            if (!isupper(ch))
                ch = toupper(ch);

            ch -= '0';

            switch (string[i])
            {
                case '!':
                    VWB_DrawPic (nx, ny, L_EXPOINTPIC);
                    nx += 8;
                    continue;

#ifndef APOGEE_1_0
                case '\'':
                    VWB_DrawPic (nx, ny, L_APOSTROPHEPIC);
                    nx += 8;
                    continue;
#endif

                case ' ':
                    break;

                case ':':
                    VWB_DrawPic (nx, ny, L_COLONPIC);
                    nx += 8;
                    continue;

                case '%':
                    VWB_DrawPic (nx, ny, L_PERCENTPIC);
                    break;

                default:
                    VWB_DrawPic (nx, ny, alpha[ch]);
            }
            nx += 16;
        }
    }
}


//
// Breathe Mr. BJ!!!
//
void
BJ_Breathe (void)
{
    static int which = 0, max = 10;
    int pics[2] = { L_GUYPIC, L_GUY2PIC };

    SDL_Delay(5);

    if ((int32_t) GetTimeCount () - lastBreathTime > max)
    {
        which ^= 1;
        /* This is upstream's frame swap, unchanged, and on THIS data set it is
         * visually inert: L_GUYPIC (chunk 43) and L_GUY2PIC (chunk 84) are the
         * same image. Not merely equal after decoding -- VGAHEAD points both at
         * 5314-byte runs of VGAGRAPH.WL6 whose compressed bytes compare equal,
         * so id shipped the portrait twice and DOS's own BJ_Breathe (see
         * wolf3d/WOLFSRC/WL_INTER.C, identical logic) has nothing to show
         * either. Kept as-is rather than deleted, so a data set that does carry
         * two real frames still animates. */
        VWB_DrawPic (IX_GUY_X, IX_GUY_Y, pics[which]);
        VW_UpdateScreen ();
        lastBreathTime = GetTimeCount();
        max = 35;
    }
}



/*
==================
=
= LevelCompleted
=
= Entered with the screen faded out
= Still in split screen mode with the status bar
=
= Exit with the screen faded out
=
==================
*/

void
LevelCompleted (void)
{
#define VBLWAIT 30
#define PAR_AMOUNT      500
#define PERCENT100AMT   10000
    typedef struct
    {
        float time;
        char timestr[6];
    } times;

    int x, i, min, sec, ratio, kr, sr, tr;
    char tempstr[10];
    int32_t bonus, timeleft = 0;
    times parTimes[] = {
#ifndef SPEAR
        //
        // Episode One Par Times
        //
        {1.5, "01:30"},
        {2, "02:00"},
        {2, "02:00"},
        {3.5, "03:30"},
        {3, "03:00"},
        {3, "03:00"},
        {2.5, "02:30"},
        {2.5, "02:30"},
        {0, "??:??"},           // Boss level
        {0, "??:??"},           // Secret level

        //
        // Episode Two Par Times
        //
        {1.5, "01:30"},
        {3.5, "03:30"},
        {3, "03:00"},
        {2, "02:00"},
        {4, "04:00"},
        {6, "06:00"},
        {1, "01:00"},
        {3, "03:00"},
        {0, "??:??"},
        {0, "??:??"},

        //
        // Episode Three Par Times
        //
        {1.5, "01:30"},
        {1.5, "01:30"},
        {2.5, "02:30"},
        {2.5, "02:30"},
        {3.5, "03:30"},
        {2.5, "02:30"},
        {2, "02:00"},
        {6, "06:00"},
        {0, "??:??"},
        {0, "??:??"},

        //
        // Episode Four Par Times
        //
        {2, "02:00"},
        {2, "02:00"},
        {1.5, "01:30"},
        {1, "01:00"},
        {4.5, "04:30"},
        {3.5, "03:30"},
        {2, "02:00"},
        {4.5, "04:30"},
        {0, "??:??"},
        {0, "??:??"},

        //
        // Episode Five Par Times
        //
        {2.5, "02:30"},
        {1.5, "01:30"},
        {2.5, "02:30"},
        {2.5, "02:30"},
        {4, "04:00"},
        {3, "03:00"},
        {4.5, "04:30"},
        {3.5, "03:30"},
        {0, "??:??"},
        {0, "??:??"},

        //
        // Episode Six Par Times
        //
        {6.5, "06:30"},
        {4, "04:00"},
        {4.5, "04:30"},
        {6, "06:00"},
        {5, "05:00"},
        {5.5, "05:30"},
        {5.5, "05:30"},
        {8.5, "08:30"},
        {0, "??:??"},
        {0, "??:??"}
#else
        //
        // SPEAR OF DESTINY TIMES
        //
        {1.5, "01:30"},
        {3.5, "03:30"},
        {2.75, "02:45"},
        {3.5, "03:30"},
        {0, "??:??"},           // Boss 1
        {4.5, "04:30"},
        {3.25, "03:15"},
        {2.75, "02:45"},
        {4.75, "04:45"},
        {0, "??:??"},           // Boss 2
        {6.5, "06:30"},
        {4.5, "04:30"},
        {2.75, "02:45"},
        {4.5, "04:30"},
        {6, "06:00"},
        {0, "??:??"},           // Boss 3
        {6, "06:00"},
        {0, "??:??"},           // Boss 4
        {0, "??:??"},           // Secret level 1
        {0, "??:??"},           // Secret level 2
#endif
    };

    ClearSplitVWB ();           // set up for double buffering in split screen

    /* PC-FX: force BOTH layers black before composing the intermission.
     *
     * The caller already faded out (GameLoop's ex_completed case), so the
     * KING palette is at zero -- but that is an invariant held at a distance,
     * across two functions and ~30 other VW_FadeOut call sites, and it does
     * not cover RAINBOW unconditionally (WV_FadeTo only drags the sky down
     * when it is brighter than the target). Everything below draws straight
     * into KRAM, and the presenter pins the draw page to the DISPLAYED page
     * on static screens (see WV_PresentFrame's s_static_active branch), so
     * any brightness left on either layer here means the plane is composed in
     * full view of the player -- the level's walls showing through until the
     * bar and the pics finish overwriting them.
     *
     * Stating it locally makes the screen's own precondition explicit and
     * cheap to hold: WV_SceneFadeHide is idempotent, and VW_FadeIn below is
     * what brings the finished screen up. Same pattern PreloadGraphics uses
     * before its "NOW LOADING" screen. */
    WV_SceneFadeHide ();

    /* PC-FX: clear the WHOLE plane, not DOS's "screen minus STATUSLINES".
     * STATUSLINES (40) is a DOS-era constant that doesn't describe this port's
     * geometry (the HUD is a separate 32-row VDC tile strip, see
     * platform/pcfx_text.c), so the DOS bar left the bottom ~39 rows holding
     * whatever the 3D renderer last drew there -- a strip of gameplay floor
     * under the intermission. */
    VWB_Bar (0, 0, screenWidth, screenHeight, VIEWCOLOR);

    /* PC-FX: the weapon is a VDC hardware sprite, not part of the KING plane
     * the bar above just cleared, so it stays parked wherever ThreeDRefresh
     * last placed it and floats over the intermission. Park it offscreen. */
    pcfx_weapon_hide ();

    if (bordercol != VIEWCOLOR)
        DrawStatusBorder (VIEWCOLOR);

    StartCPMusic (ENDLEVEL_MUS);

//
// do the intermission
//
    IN_ClearKeysDown ();
    IN_StartAck ();

#ifdef JAPAN
    VWB_DrawPic (0, 0, C_INTERMISSIONPIC);
#endif
    VWB_DrawPic (IX_GUY_X, IX_GUY_Y, L_GUYPIC);

#ifndef SPEAR
    if (gamestate.mapon < 8)
#else
    if (gamestate.mapon != 4 && gamestate.mapon != 9 && gamestate.mapon != 15 && gamestate.mapon < 17)
#endif
    {
#ifndef JAPAN
        /* PC-FX layout -- see the IX_* block at the top of this file. */
        IXWrite (IX_HEADFLOOR_C, 0, "floor");
        IXWrite (IX_LEVELNUM_C,  0, itoa (gamestate.mapon + 1, tempstr, 10));
        IXWrite (IX_HEAD_C,      2, "completed");

        IXWrite (IX_TEXT_C, 4, STR_BONUS);
        IXWrite (IX_RIGHT_C - 2, 6, "0");
        IXWrite (IX_TEXT_C, 9, STR_TIME);
        IXWrite (IX_TEXT_C, 14, STR_PAR);

        IXWrite (IX_RATKILL_C,     19, STR_RATKILL);
        IXWrite (IX_RATSECRET_C,   21, STR_RATSECRET);
        IXWrite (IX_RATTREASURE_C, 23, STR_RATTREASURE);
#endif

        IXWrite (IX_NUM_C, 16, parTimes[gamestate.episode * 10 + gamestate.mapon].timestr);

        //
        // PRINT TIME
        //
        sec = gamestate.TimeCount / 70;

        if (sec > 99 * 60)      // 99 minutes max
            sec = 99 * 60;

        if (gamestate.TimeCount < parTimes[gamestate.episode * 10 + gamestate.mapon].time * 4200)
            timeleft = (int32_t) ((parTimes[gamestate.episode * 10 + gamestate.mapon].time * 4200) / 70 - sec);

        min = sec / 60;
        sec %= 60;

        i = IX_NUM_C * 8;
        VWB_DrawPic (i, 11 * 8 + IX_TOP, L_NUM0PIC + (min / 10));
        i += 2 * 8;
        VWB_DrawPic (i, 11 * 8 + IX_TOP, L_NUM0PIC + (min % 10));
        i += 2 * 8;
        IXWrite (i / 8, 11, ":");
        i += 1 * 8;
        VWB_DrawPic (i, 11 * 8 + IX_TOP, L_NUM0PIC + (sec / 10));
        i += 2 * 8;
        VWB_DrawPic (i, 11 * 8 + IX_TOP, L_NUM0PIC + (sec % 10));

        VW_UpdateScreen ();
        VW_FadeIn ();


        //
        // FIGURE RATIOS OUT BEFOREHAND
        //
        kr = sr = tr = 0;
        if (gamestate.killtotal)
            kr = (gamestate.killcount * 100) / gamestate.killtotal;
        if (gamestate.secrettotal)
            sr = (gamestate.secretcount * 100) / gamestate.secrettotal;
        if (gamestate.treasuretotal)
            tr = (gamestate.treasurecount * 100) / gamestate.treasuretotal;


        //
        // PRINT TIME BONUS
        //
        bonus = timeleft * PAR_AMOUNT;
        if (bonus)
        {
            for (i = 0; i <= timeleft; i++)
            {
                ltoa ((int32_t) i * PAR_AMOUNT, tempstr, 10);
                x = IX_RIGHT_C - (int) strlen(tempstr) * 2;
                IXWrite (x, 6, tempstr);
                if (!(i % (PAR_AMOUNT / 10)))
                    SD_PlaySound (ENDBONUS1SND);
                VW_UpdateScreen ();
                while(SD_SoundPlaying ())
                    BJ_Breathe ();
                if (IN_CheckAck ())
                    goto done;
            }

            VW_UpdateScreen ();

            SD_PlaySound (ENDBONUS2SND);
            while (SD_SoundPlaying ())
                BJ_Breathe ();
        }


#define RATIOXX                IX_RATIO_C
        //
        // KILL RATIO
        //
        ratio = kr;
        for (i = 0; i <= ratio; i++)
        {
            itoa (i, tempstr, 10);
            x = RATIOXX - (int) strlen(tempstr) * 2;
            IXWrite (x, 19, tempstr);
            if (!(i % 10))
                SD_PlaySound (ENDBONUS1SND);
            VW_UpdateScreen ();
            while (SD_SoundPlaying ())
                BJ_Breathe ();

            if (IN_CheckAck ())
                goto done;
        }
        if (ratio >= 100)
        {
            VW_WaitVBL (VBLWAIT);
            SD_StopSound ();
            bonus += PERCENT100AMT;
            ltoa (bonus, tempstr, 10);
            x = IX_RIGHT_C - (int) strlen(tempstr) * 2;
            IXWrite (x, 6, tempstr);
            VW_UpdateScreen ();
            SD_PlaySound (PERCENT100SND);
        }
        else if (!ratio)
        {
            VW_WaitVBL (VBLWAIT);
            SD_StopSound ();
            SD_PlaySound (NOBONUSSND);
        }
        else
            SD_PlaySound (ENDBONUS2SND);

        VW_UpdateScreen ();
        while (SD_SoundPlaying ())
            BJ_Breathe ();

        //
        // SECRET RATIO
        //
        ratio = sr;
        for (i = 0; i <= ratio; i++)
        {
            itoa (i, tempstr, 10);
            x = RATIOXX - (int) strlen(tempstr) * 2;
            IXWrite (x, 21, tempstr);
            if (!(i % 10))
                SD_PlaySound (ENDBONUS1SND);
            VW_UpdateScreen ();
            while (SD_SoundPlaying ())
                BJ_Breathe ();

            if (IN_CheckAck ())
                goto done;
        }
        if (ratio >= 100)
        {
            VW_WaitVBL (VBLWAIT);
            SD_StopSound ();
            bonus += PERCENT100AMT;
            ltoa (bonus, tempstr, 10);
            x = IX_RIGHT_C - (int) strlen(tempstr) * 2;
            IXWrite (x, 6, tempstr);
            VW_UpdateScreen ();
            SD_PlaySound (PERCENT100SND);
        }
        else if (!ratio)
        {
            VW_WaitVBL (VBLWAIT);
            SD_StopSound ();
            SD_PlaySound (NOBONUSSND);
        }
        else
            SD_PlaySound (ENDBONUS2SND);
        VW_UpdateScreen ();
        while (SD_SoundPlaying ())
            BJ_Breathe ();

        //
        // TREASURE RATIO
        //
        ratio = tr;
        for (i = 0; i <= ratio; i++)
        {
            itoa (i, tempstr, 10);
            x = RATIOXX - (int) strlen(tempstr) * 2;
            IXWrite (x, 23, tempstr);
            if (!(i % 10))
                SD_PlaySound (ENDBONUS1SND);
            VW_UpdateScreen ();
            while (SD_SoundPlaying ())
                BJ_Breathe ();
            if (IN_CheckAck ())
                goto done;
        }
        if (ratio >= 100)
        {
            VW_WaitVBL (VBLWAIT);
            SD_StopSound ();
            bonus += PERCENT100AMT;
            ltoa (bonus, tempstr, 10);
            x = IX_RIGHT_C - (int) strlen(tempstr) * 2;
            IXWrite (x, 6, tempstr);
            VW_UpdateScreen ();
            SD_PlaySound (PERCENT100SND);
        }
        else if (!ratio)
        {
            VW_WaitVBL (VBLWAIT);
            SD_StopSound ();
            SD_PlaySound (NOBONUSSND);
        }
        else
            SD_PlaySound (ENDBONUS2SND);
        VW_UpdateScreen ();
        while (SD_SoundPlaying ())
            BJ_Breathe ();


        //
        // JUMP STRAIGHT HERE IF KEY PRESSED
        //
done:   itoa (kr, tempstr, 10);
        x = RATIOXX - (int) strlen(tempstr) * 2;
        IXWrite (x, 19, tempstr);

        itoa (sr, tempstr, 10);
        x = RATIOXX - (int) strlen(tempstr) * 2;
        IXWrite (x, 21, tempstr);

        itoa (tr, tempstr, 10);
        x = RATIOXX - (int) strlen(tempstr) * 2;
        IXWrite (x, 23, tempstr);

        bonus = (int32_t) timeleft *PAR_AMOUNT +
            (PERCENT100AMT * (kr >= 100)) +
            (PERCENT100AMT * (sr >= 100)) + (PERCENT100AMT * (tr >= 100));

        GivePoints (bonus);
        ltoa (bonus, tempstr, 10);
        x = IX_RIGHT_C - (int) strlen(tempstr) * 2;
        IXWrite (x, 6, tempstr);

        //
        // SAVE RATIO INFORMATION FOR ENDGAME
        //
        LevelRatios[gamestate.mapon].kill = kr;
        LevelRatios[gamestate.mapon].secret = sr;
        LevelRatios[gamestate.mapon].treasure = tr;
        LevelRatios[gamestate.mapon].time = min * 60 + sec;
    }
    else
    {
#ifdef SPEAR
#ifndef SPEARDEMO
        switch (gamestate.mapon)
        {
            case 4:
                IXWrite (14, 4, " trans\n" " grosse\n" STR_DEFEATED);
                break;
            case 9:
                IXWrite (14, 4, "barnacle\n" "wilhelm\n" STR_DEFEATED);
                break;
            case 15:
                IXWrite (14, 4, "ubermutant\n" STR_DEFEATED);
                break;
            case 17:
                IXWrite (14, 4, " death\n" " knight\n" STR_DEFEATED);
                break;
            case 18:
                IXWrite (13, 4, "secret tunnel\n" "    area\n" "  completed!");
                break;
            case 19:
                IXWrite (13, 4, "secret castle\n" "    area\n" "  completed!");
                break;
        }
#endif
#else
        /* PC-FX: centred across the full width above the portrait, same as
         * the normal floor's headline. */
        IXWrite (IX_SECRET_C,     0, "secret floor");
        IXWrite (IX_SECRETDONE_C, 2, "completed!");
#endif

        /* Row 19 = the same row the normal floor's first ratio line uses, i.e.
         * the first one clear of the portrait (which now ends at y136). */
        IXWrite (IX_SECRET_C, 19, "15000 bonus!");

        VW_UpdateScreen ();
        VW_FadeIn ();

        GivePoints (15000);
    }


    DrawScore ();
    VW_UpdateScreen ();

    lastBreathTime = GetTimeCount();
    IN_StartAck ();
    while (!IN_CheckAck ())
        BJ_Breathe ();

//
// done
//
#ifdef SPEARDEMO
    if (gamestate.mapon == 1)
    {
        SD_PlaySound (BONUS1UPSND);

        Message ("This concludes your demo\n"
                 "of Spear of Destiny! Now,\n" "go to your local software\n" "store and buy it!");

        IN_ClearKeysDown ();
        IN_Ack ();
    }
#endif

#ifdef JAPDEMO
    if (gamestate.mapon == 3)
    {
        SD_PlaySound (BONUS1UPSND);

        Message ("This concludes your demo\n"
                 "of Wolfenstein 3-D! Now,\n" "go to your local software\n" "store and buy it!");

        IN_ClearKeysDown ();
        IN_Ack ();
    }
#endif

    VW_FadeOut ();
    DrawPlayBorder();
}



//==========================================================================


/*
=================
=
= PreloadGraphics
=
= Fill the cache up
=
=================
*/

boolean
PreloadUpdate (unsigned current, unsigned total)
{
    unsigned w = WindowW - scaleFactor * 10;

    VWB_BarScaledCoord (WindowX + scaleFactor * 5, WindowY + WindowH - scaleFactor * 3,
        w, scaleFactor * 2, BLACK);
    w = ((int32_t) w * current) / total;
    if (w)
    {
        VWB_BarScaledCoord (WindowX + scaleFactor * 5, WindowY + WindowH - scaleFactor * 3,
            w, scaleFactor * 2, 0x37);       //SECONDCOLOR);
        VWB_BarScaledCoord (WindowX + scaleFactor * 5, WindowY + WindowH - scaleFactor * 3,
            w - scaleFactor * 1, scaleFactor * 1, 0x32);

    }
    VW_UpdateScreen ();
//      if (LastScan == sc_Escape)
//      {
//              IN_ClearKeysDown();
//              return(true);
//      }
//      else
    return (false);
}

void
PreloadGraphics (void)
{
    word w, h;

    /* PC-FX: the original "Get Psyched!" screen (GETPSYCHEDPIC + a progress
     * bar drawn on the border colour) isn't part of this port's boot pack, so
     * it rendered as a bare green field. Simplify it to a plain "NOW LOADING"
     * message centred on a black background. Keeps the same fade contract the
     * caller (GameLoop) relies on: FadeIn -> brief hold -> FadeOut -> border. */
    ClearSplitVWB ();           // set up for double buffering in split screen

    /* BLACK below is palette index 0 -- KING BG0's RAINBOW color-key. RAINBOW
     * free-runs behind every screen (rainbow_rearm() every field regardless
     * of game state) still holding whatever level's ceiling/floor color was
     * last programmed, so without this the "black" background here would
     * show that stale sky/floor color instead of black. GameLoop fades both
     * RAINBOW and the main KING palette back in together once real level
     * graphics are up (see WV_SceneFadeIn there) -- see platform/wolf_video.h. */
    WV_SceneFadeHide ();

    VWB_Bar (0, 0, screenWidth, screenHeight, BLACK);

    fontnumber = 1;
    /* WHITE (palette index 15) is pure bright white in the Wolf palette; the
     * menu's HIGHLIGHT (0x13) is a mid-gray ramp entry that only reads as white
     * against the red menu panel, and looks dim on this black background. */
    SETFONTCOLOR (WHITE, BLACK);
    VW_MeasurePropString ("NOW LOADING", &w, &h);
    WindowX = PrintX = ((int)screenWidth - w) / 2;
    WindowY = PrintY = ((int)screenHeight - h) / 2;
    WindowW = screenWidth;
    WindowH = screenHeight;
    US_Print ("NOW LOADING");

    VW_UpdateScreen ();
    VW_FadeIn ();

    IN_UserInput (70);
    VW_FadeOut ();

    DrawPlayBorder ();
    VW_UpdateScreen ();
}


//==========================================================================

/*
==================
=
= DrawHighScores
=
==================
*/

void
DrawHighScores (void)
{
    char buffer[16];
#ifndef SPEAR
    char *str;
#ifndef UPLOAD
    char buffer1[5];
#endif
#endif
    word i, w, h;
    HighScore *s;

#ifndef SPEAR
    ClearMScreen ();
    DrawStripes (10);

    VWB_DrawPic (48, 0, HIGHSCORESPIC);

#ifndef APOGEE_1_0
    VWB_DrawPic (2 * 8, 68, C_NAMEPIC);
    VWB_DrawPic (18 * 8, 68, C_LEVELPIC);
    VWB_DrawPic (26 * 8, 68, C_SCOREPIC);
#else
    VWB_DrawPic(35*8,68,C_CODEPIC);
#endif
    fontnumber = 0;

#else
    ClearMScreen ();
    DrawStripes (10);

    VWB_DrawPic (0, 0, HIGHSCORESPIC);

    fontnumber = 1;
#endif


#ifndef SPEAR
    SETFONTCOLOR (15, 0x29);
#else
    SETFONTCOLOR (HIGHLIGHT, 0x29);
#endif

    for (i = 0, s = Scores; i < MaxScores; i++, s++)
    {
        PrintY = 76 + (16 * i);

        //
        // name
        //
#ifndef SPEAR
        PrintX = 2 * 8;
#else
        PrintX = 16;
#endif
        US_Print (s->name);

        //
        // level
        //
        itoa (s->completed, buffer, 10);
#ifndef SPEAR
        for (str = buffer; *str; str++)
            *str = *str + (129 - '0');  // Used fixed-width numbers (129...)
        USL_MeasureString (buffer, &w, &h);
        PrintX = (20 * 8) - w;
#else
        USL_MeasureString (buffer, &w, &h);
        PrintX = 194 - w;
#endif

#ifndef UPLOAD
#ifndef SPEAR
        PrintX -= 6;
        itoa (s->episode + 1, buffer1, 10);
        US_Print ("E");
        US_Print (buffer1);
        US_Print ("/L");
#endif
#endif

#ifdef SPEAR
        if (s->completed == 21)
            VWB_DrawPic (PrintX + 8, PrintY - 1, C_WONSPEARPIC);
        else
#endif
            US_Print (buffer);

        //
        // score
        //
        itoa (s->score, buffer, 10);
#ifndef SPEAR
        for (str = buffer; *str; str++)
            *str = *str + (129 - '0');  // Used fixed-width numbers (129...)
        USL_MeasureString (buffer, &w, &h);
        PrintX = (31 * 8) - w;
#else
        USL_MeasureString (buffer, &w, &h);
        PrintX = 292 - w;
#endif
        US_Print (buffer);

#ifdef APOGEE_1_0
//#ifndef UPLOAD
#ifndef SPEAR
        //
        // verification #
        //
        if (!i)
        {
            char temp = (((s->score >> 28) & 0xf) ^ ((s->score >> 24) & 0xf)) + 'A';
            char temp1 = (((s->score >> 20) & 0xf) ^ ((s->score >> 16) & 0xf)) + 'A';
            char temp2 = (((s->score >> 12) & 0xf) ^ ((s->score >> 8) & 0xf)) + 'A';
            char temp3 = (((s->score >> 4) & 0xf) ^ ((s->score >> 0) & 0xf)) + 'A';

            SETFONTCOLOR (0x49, 0x29);
            PrintX = 35 * 8;
            buffer[0] = temp;
            buffer[1] = temp1;
            buffer[2] = temp2;
            buffer[3] = temp3;
            buffer[4] = 0;
            US_Print (buffer);
            SETFONTCOLOR (15, 0x29);
        }
#endif
//#endif
#endif
    }

    VW_UpdateScreen ();

#ifdef SPEAR
    fontnumber = 0;
#endif
}

//===========================================================================


/*
=======================
=
= CheckHighScore
=
=======================
*/

void
CheckHighScore (int32_t score, word other)
{
    word i, j;
    int n;
    HighScore myscore;

    myscore.name[0] = '\0';
    myscore.score = score;
    myscore.episode = gamestate.episode;
    myscore.completed = other;

    for (i = 0, n = -1; i < MaxScores; i++)
    {
        if ((myscore.score > Scores[i].score)
            || ((myscore.score == Scores[i].score) && (myscore.completed > Scores[i].completed)))
        {
            for (j = MaxScores; --j > i;)
                Scores[j] = Scores[j - 1];
            Scores[i] = myscore;
            n = i;
            break;
        }
    }

#ifdef SPEAR
    StartCPMusic (XAWARD_MUS);
#else
    StartCPMusic (ROSTER_MUS);
#endif
    DrawHighScores ();

    VW_FadeIn ();

    if (n != -1)
    {
        //
        // got a high score
        //
        PrintY = 76 + (16 * n);
#ifndef SPEAR
        PrintX = 4 * 8;
        backcolor = BORDCOLOR;
        fontcolor = 15;
        US_LineInput (PrintX, PrintY, Scores[n].name, 0, true, MaxHighName, 100);
#else
        PrintX = 16;
        fontnumber = 1;
        VWB_Bar (PrintX - 2, PrintY - 2, 145, 15, 0x9c);
        VW_UpdateScreen ();
        backcolor = 0x9c;
        fontcolor = 15;
        US_LineInput (PrintX, PrintY, Scores[n].name, 0, true, MaxHighName, 130);
#endif
    }
    else
    {
        IN_ClearKeysDown ();
        IN_UserInput (500);
    }

}


#ifndef UPLOAD
#ifndef SPEAR
#ifndef JAPAN
////////////////////////////////////////////////////////
//
// NON-SHAREWARE NOTICE
//
////////////////////////////////////////////////////////
void
NonShareware (void)
{
    VW_FadeOut ();

    ClearMScreen ();
    DrawStripes (10);

    fontnumber = 1;

    SETFONTCOLOR (READHCOLOR, BKGDCOLOR);
    PrintX = WL_SX(110);
    PrintY = WL_SY(15);

#ifdef SPANISH
    US_Print ("Atencion");
#else
    US_Print ("Attention");
#endif

    SETFONTCOLOR (HIGHLIGHT, BKGDCOLOR);
    WindowX = PrintX = WL_SX(40);
    PrintY = WL_SY(60);
#ifdef SPANISH
    US_Print ("Este juego NO es gratis y\n");
    US_Print ("NO es Shareware; favor de\n");
    US_Print ("no distribuirlo.\n\n");
#else
    US_Print ("This game is NOT shareware.\n");
    US_Print ("Please do not distribute it.\n");
    US_Print ("Thanks.\n\n");
#endif
    US_Print ("        Id Software\n");

    VW_UpdateScreen ();
    VW_FadeIn ();
    IN_Ack ();
}
#endif
#endif
#endif

#ifdef SPEAR
#ifndef GOODTIMES
#ifndef SPEARDEMO
////////////////////////////////////////////////////////
//
// COPY PROTECTION FOR FormGen
//
////////////////////////////////////////////////////////
char CopyProFailedStrs[][100] = {
    STR_COPY1,
    STR_COPY2,

    STR_COPY3,
    STR_COPY4,

    STR_COPY5,
    STR_COPY6,

    STR_COPY7,
    STR_COPY8,

    STR_COPY9,
    "",

    STR_COPY10,
    STR_COPY11,

    STR_COPY12,
    "",

    STR_COPY13,
    "",

    STR_COPY14,
    ""
};

char BackDoorStrs[5][16] = {
    "a spoon?",
    "bite me!",
    "joshua",
    "pelt",
    "snoops"
};

char GoodBoyStrs[10][40] = {
    "...is the CORRECT ANSWER!",
    "",

    "Consider yourself bitten, sir.",
    "",

    "Greetings Professor Falken, would you",
    "like to play Spear of Destiny?",

    "Do you have any gold spray paint?",
    "",

    "I wish I had a 21\" monitor...",
    ""
};

char bossstrs[4][24] = {
    "DEATH KNIGHT",
    "BARNACLE WILHELM",
    "UBERMUTANTUBER MUTANT",
    "TRANS GROSSE"
};

char WordStr[5][20] = {
    "New Game",
    "Sound...F4",
    "Control...F6",
    "Change View...F5",
    "Quit...F10"
};

char WordCorrect[5][2] = { "3", "4", "4", "5", "5" };

char MemberStr[10][40] = {
    STR_COPY15,
    "",

    STR_COPY16,
    "",

    STR_COPY17,
    STR_COPY18,

    STR_COPY19,
    STR_COPY20,

    STR_COPY21,
    STR_COPY22
};

char MemberCorrect[5][24] = {
    "adrian carmack",
    "john carmackjohn romero",
    "tom hall",
    "jay wilbur",
    "kevin cloud"
};

char DosMessages[9][80] = {
    STR_NOPE1,
    STR_NOPE2,
    STR_NOPE3,
    STR_NOPE4,
    STR_NOPE5,
    STR_NOPE6,
    STR_NOPE7,
    STR_NOPE8,
    STR_NOPE9
};

char MiscTitle[4][20] = {
    "BLOOD TEST",
    "STRAIGHT-LACED",
    "QUITE SHAPELY",
    "I AM WHAT I AMMO"
};

char MiscStr[12][40] = {
    STR_MISC1,
    STR_MISC2,
    "",

    STR_MISC3,
    STR_MISC4,
    "",

    STR_MISC5,
    STR_MISC6,
    "",

    STR_MISC7,
    STR_MISC8,
    STR_MISC9
};

char MiscCorrect[4][5] = { "ss", "8", STR_STAR, "45" };


int
BackDoor (char *s)
{
    int i;

    for (i = 0; i < 5; i++)
    {
        if (!strcasecmp (s, BackDoorStrs[i]))
        {
            SETFONTCOLOR (14, 15);
            fontnumber = 0;
            PrintY = 175;
            VWB_DrawPic (0, 20 * 8, COPYPROTBOXPIC);
            US_CPrint (GoodBoyStrs[i * 2]);
            US_CPrint (GoodBoyStrs[i * 2 + 1]);
            VW_UpdateScreen ();
            return 1;
        }
    }

    return 0;
}


void
CopyProtection (void)
{
#define TYPEBOX_Y       177
#define TYPEBOX_BKGD    0x9c
#define PRINTCOLOR      HIGHLIGHT

    unsigned i;
    int match, whichboss, bossnum, attempt, whichline;
    int enemypicked[4] = { 0, 0, 0, 0 };
    int bosses[4] = { BOSSPIC1PIC, BOSSPIC2PIC, BOSSPIC3PIC, BOSSPIC4PIC };
    int whichpicked[4] = { 0, 0, 0, 0 };
    int whichone, quiztype, whichmem, whichword;
    int memberpicked[5] = { 0, 0, 0, 0, 0 };
    int wordpicked[5] = { 0, 0, 0, 0, 0 };

    char inputbuffer[20];
    char message[80];

    enum
    {
        debriefing,
        checkmanual,
        staffquiz,
        miscquiz,

        totaltypes
    };



    attempt = 0;
    VW_FadeOut ();
    StartCPMusic (COPYPRO_MUS);
    US_InitRndT (true);

    while (attempt < 3)
    {
        fontnumber = 1;
        SETFONTCOLOR (PRINTCOLOR - 2, 15);
        VWB_DrawPic (0, 0, C_BACKDROPPIC);
        VWB_DrawPic (0, 0, COPYPROTTOPPIC);
        VWB_DrawPic (0, 20 * 8, COPYPROTBOXPIC);
        WindowX = WindowY = 0;
        WindowW = 320;
        WindowH = 200;
        PrintY = 65;

        quiztype = US_RndT () % totaltypes;
        switch (quiztype)
        {
            //
            // BOSSES QUIZ
            //
            case debriefing:
            {
                PrintX = 0;
                US_Print (STR_DEBRIEF);
                SETFONTCOLOR (PRINTCOLOR, 15);

                while (enemypicked[whichboss = US_RndT () & 3]);
                enemypicked[whichboss] = 1;
                bossnum = bosses[whichboss];
                VWB_DrawPic (128, 60, bossnum);
                fontnumber = 0;
                PrintY = 130;
                US_CPrint (STR_ENEMY1 "\n");
                US_CPrint (STR_ENEMY2 "\n\n");

                VW_UpdateScreen ();
                VW_FadeIn ();

                PrintX = 100;
                fontcolor = 15;
                backcolor = TYPEBOX_BKGD;
                inputbuffer[0] = 0;
                PrintY = TYPEBOX_Y;
                fontnumber = 1;
                US_LineInput (PrintX, PrintY, inputbuffer, 0, true, 20, 100);

                match = 0;
                size_t inputlen = strlen(inputbuffer);
                if(inputlen > 3)
                {
                    size_t bosslen = strlen(bossstrs[whichboss]);
                    for (i = 0; i < bosslen; i++)
                    {
                        if (!strncasecmp (inputbuffer, bossstrs[whichboss] + i, inputlen))
                        {
                            match = 1;
                            break;
                        }
                    }
                }

                match += BackDoor (inputbuffer);
                break;
            }

            //
            // MANUAL CHECK
            //
            case checkmanual:
            {
                while (wordpicked[whichword = US_RndT () % 5]);
                wordpicked[whichword] = 1;
                US_CPrint (STR_CHECKMAN);
                SETFONTCOLOR (PRINTCOLOR, 15);
                PrintY += 25;
                US_CPrint (STR_MAN1);
                US_CPrint (STR_MAN2);
                snprintf(message,sizeof(message), STR_MAN3 " \"%s\" " STR_MAN4, WordStr[whichword]);
                US_CPrint (message);
                VW_UpdateScreen ();
                VW_FadeIn ();

                PrintX = 146;
                fontcolor = 15;
                backcolor = TYPEBOX_BKGD;
                inputbuffer[0] = 0;
                PrintY = TYPEBOX_Y;
                US_LineInput (PrintX, PrintY, inputbuffer, 0, true, 6, 100);

                match = 1 - (strcasecmp (inputbuffer, WordCorrect[whichword]) != 0);
                match += BackDoor (inputbuffer);
                break;
            }

            //
            // STAFF QUIZ
            //
            case staffquiz:
            {
                while (memberpicked[whichmem = US_RndT () % 5]);
                memberpicked[whichmem] = 1;
                US_CPrint (STR_ID1);
                SETFONTCOLOR (PRINTCOLOR, 15);
                PrintY += 25;
                US_CPrint (MemberStr[whichmem * 2]);
                US_CPrint (MemberStr[whichmem * 2 + 1]);
                VW_UpdateScreen ();
                VW_FadeIn ();

                PrintX = 100;
                fontcolor = 15;
                backcolor = TYPEBOX_BKGD;
                inputbuffer[0] = 0;
                PrintY = TYPEBOX_Y;
                US_LineInput (PrintX, PrintY, inputbuffer, 0, true, 20, 120);

                match = 0;
                size_t inputlen = strlen(inputbuffer);
                if(inputlen > 2)
                {
                    size_t memberlen = strlen(MemberCorrect[whichmem]);
                    for (i = 0; i < memberlen; i++)
                    {
                        if (!strncasecmp (inputbuffer, MemberCorrect[whichmem] + i, inputlen))
                        {
                            match = 1;
                            break;
                        }
                    }
                }

                match += BackDoor (inputbuffer);
                break;
            }

            //
            // MISCELLANEOUS QUESTIONS
            //
            case miscquiz:
            {
                while (whichpicked[whichone = US_RndT () & 3]);
                whichpicked[whichone] = 1;
                US_CPrint (MiscTitle[whichone]);
                SETFONTCOLOR (PRINTCOLOR, 15);
                PrintY += 25;
                US_CPrint (MiscStr[whichone * 3]);
                US_CPrint (MiscStr[whichone * 3 + 1]);
                US_CPrint (MiscStr[whichone * 3 + 2]);
                VW_UpdateScreen ();
                VW_FadeIn ();

                PrintX = 146;
                fontcolor = 15;
                backcolor = TYPEBOX_BKGD;
                inputbuffer[0] = 0;
                PrintY = TYPEBOX_Y;
                US_LineInput (PrintX, PrintY, inputbuffer, 0, true, 6, 100);

                match = 1 - (strcasecmp (inputbuffer, MiscCorrect[whichone]) != 0);
                match += BackDoor (inputbuffer);
                break;
            }
        }

        //
        // IF NO MATCH, WE'VE GOT A (MINOR) PROBLEM!
        //

        if (!match)
        {
            whichline = 2 * (US_RndT () % 9);
            SETFONTCOLOR (14, 15);
            fontnumber = 0;
            PrintY = 175;
            VWB_DrawPic (0, 20 * 8, COPYPROTBOXPIC);
            US_CPrint (CopyProFailedStrs[whichline]);
            US_CPrint (CopyProFailedStrs[whichline + 1]);

            VW_UpdateScreen ();
            SD_PlaySound (NOWAYSND);
            IN_UserInput (TickBase * 6);
            VW_FadeOut ();
            attempt++;
        }
        else
        {
            SD_PlaySound (BONUS1UPSND);
            SD_WaitSoundDone ();
            return;
        }
    }

    ClearMemory ();
    ShutdownId ();

    printf ("%s\n", DosMessages[US_RndT () % 9]);
    exit (1);
}

#endif // SPEARDEMO
#endif // GOODTIMES
#endif // SPEAR
//===========================================================================
