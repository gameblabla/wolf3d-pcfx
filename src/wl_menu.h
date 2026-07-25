//
// WL_MENU.H
//
#ifndef __WL_MENU_H_
#define __WL_MENU_H_

#ifdef SPEAR

#define BORDCOLOR       0x99
#define BORD2COLOR      0x93
#define DEACTIVE        0x9b
#define BKGDCOLOR       0x9d
//#define STRIPE                0x9c

#define MenuFadeOut()   VL_FadeOut(0,255,0,0,51,10)

#else

#define BORDCOLOR       0x29
#define BORD2COLOR      0x23
#define DEACTIVE        0x2b
#define BKGDCOLOR       0x2d
#define STRIPE          0x2c

#define MenuFadeOut()   VL_FadeOut(0,255,43,0,0,10)

#endif

#define READCOLOR       0x4a
#define READHCOLOR      0x47
#define VIEWCOLOR       0x7f
#define TEXTCOLOR       0x17
#define HIGHLIGHT       0x13
#define MenuFadeIn()    VL_FadeIn(0,255,gamepal,10)


#define MENUSONG        WONDERIN_MUS

#ifndef SPEAR
#define INTROSONG       NAZI_NOR_MUS
#else
#define INTROSONG       XTOWER2_MUS
#endif

#define SENSITIVE       60
#define CENTERX         ((int) screenWidth / 2)
#define CENTERY         ((int) screenHeight / 2)

/* PC-FX: every box/anchor literal below was authored for Wolf4SDL's
 * original fixed 320x200 DOS canvas. This port's logical drawing canvas
 * (screenWidth/screenHeight, see id_vl.c) is 256x240 (1 KRAM word == 1
 * display pixel, no fat-pixel doubling any more) -- uniformly rescaling
 * each DOS-era literal by the same X/Y ratio preserves the ORIGINAL
 * proportional layout (centering, margins) instead of just clipping it,
 * which is what VL_BarScaledCoord/VL_MemToScreenScaledCoord[2] did before
 * (see their comments in id_vl.c). Row-pitch constants (the literal 13s
 * used as per-item line height) are deliberately left unscaled -- they're
 * tied to the baked font's glyph height, not the DOS screen size, and this
 * port has extra vertical headroom (240 vs 200) to spare anyway. */
#define WL_DOS_W        320
#define WL_DOS_H        200
/* Compile-time 256/240, NOT the runtime screenWidth/screenHeight globals --
 * several of the macros below (MENU_X, NM_X, ...) feed static CP_iteminfo
 * initializers at file scope, which C requires to be constant expressions.
 * This port's plane geometry never changes at runtime (see id_vl.c), so
 * the literal is exact. WL_SX(320)==256 (full width) so nothing clips. */
#define WL_SX(v)        (((int)(v) * 256) / WL_DOS_W)
#define WL_SY(v)        (((int)(v) * 240) / WL_DOS_H)

#define MENU_X  WL_SX(76)
#define MENU_Y  WL_SY(55)
#define MENU_W  WL_SX(178)
#ifndef SPEAR
#ifndef GOODTIMES
#define MENU_H  13*10+6
#else
#define MENU_H  13*9+6
#endif
#else
#define MENU_H  13*9+6
#endif

#define SM_X    WL_SX(48)
#define SM_W    WL_SX(250)

#define SM_Y1   WL_SY(20)
#define SM_H1   4*13-7
#define SM_Y2   SM_Y1+5*13
#define SM_H2   4*13-7
#define SM_Y3   SM_Y2+5*13
#define SM_H3   3*13-7

#define CTL_X   WL_SX(24)
#ifdef JAPAN
#define CTL_Y   WL_SY(70)
#else
#define CTL_Y   WL_SY(86)
#endif
#define CTL_W   WL_SX(284)
#define CTL_H   WL_SY(60)

#define LSM_X   WL_SX(85)
#define LSM_Y   WL_SY(55)
#define LSM_W   WL_SX(175)
/* Gutter between the window's left edge and the slot boxes -- the DOS build's
 * gun-cursor column. Kept as a constant of its own because PrintLSEntry used
 * to read it out of LSItems.indent, which DrawMenu overwrites (see
 * DrawLoadSaveScreen): the first paint of an entry landed 19 pixels right of
 * every later one, and since this port's glyph renderer does not paint a
 * background the two copies stayed on screen on top of each other. */
#define LSM_INDENT      WL_SX(24)
#define LSM_ENTRY_X     (LSM_X + LSM_INDENT)          /* slot box left edge  */
#define LSM_ENTRY_W     (LSM_W - LSM_INDENT - 15)     /* slot box width      */
#define LSM_ENTRY_Y(w)  (LSM_Y + (w) * 13)            /* slot box top        */
#define LSM_ENTRY_H     11
/* Sized from the slot count, not the DOS build's literal ten. With three
 * slots the old 10*13+10 drew a window 91 pixels taller than its contents --
 * an empty box hanging down over the mouse-back graphic at the bottom of the
 * screen. */
#define LSM_H   (MaxSaveGames*13+10)

#define NM_X    WL_SX(50)
#define NM_Y    WL_SY(100)
#define NM_W    WL_SX(225)
#define NM_H    13*4+15

#define NE_X    WL_SX(10)
#define NE_Y    WL_SY(23)
#define NE_W    ((int)screenWidth-NE_X*2)
#define NE_H    ((int)screenHeight-NE_Y*2)

#define CST_X           WL_SX(20)
#define CST_Y           WL_SY(48)
#define CST_START       WL_SX(60)
#define CST_SPC WL_SX(60)


//
// TYPEDEFS
//
typedef struct {
                short x,y,amount,curpos,indent;
                } CP_iteminfo;

typedef struct {
                short active;
                char string[36];
                int (* routine)(int temp1);
                } CP_itemtype;

typedef struct {
                short allowed[4];
                } CustomCtrls;

extern CP_itemtype MainMenu[];
extern CP_iteminfo MainItems;

//
// FUNCTION PROTOTYPES
//

void US_ControlPanel(ScanCode);

void EnableEndGameMenuItem();

void SetupControlPanel(void);
void SetupSaveGames();
void CleanupControlPanel(void);

void DrawMenu(CP_iteminfo *item_i,CP_itemtype *items);
int  HandleMenu(CP_iteminfo *item_i,
                CP_itemtype *items,
                void (*routine)(int w));
void ClearMScreen(void);
/* Draw pic `chunknum` horizontally centred on the plane at row `y`, from the
 * pic's own width. The DOS build hardcoded an x per call site, each of them a
 * value that centred that art on a 320-wide screen; on this port's 256-wide
 * plane those literals are all ~30 pixels too far right, and the wider banners
 * run off the edge. */
void DrawPicCentered(int y,int chunknum);
/* The "press a key / mouse button" strip along the bottom. Was a hardcoded
 * (112,184) at three call sites -- DOS coordinates, so on a 240-high plane it
 * floated 56 pixels short of the bottom, and once the load/save window shrank
 * to three slots it stopped being hidden behind it. */
void DrawMouseBack(void);
/* Menu heading: the banner pic if the boot pack has it, otherwise `caption`
 * drawn with the baked font. See the definition -- this port bakes none of the
 * control-panel pics, so in practice it is always the caption. */
void DrawMenuTitle(int chunknum,const char *caption);
void DrawWindow(int x,int y,int w,int h,int wcolor);
void DrawOutline(int x,int y,int w,int h,int color1,int color2);
void WaitKeyUp(void);
void ReadAnyControl(ControlInfo *ci);
void TicDelay(int count);
int StartCPMusic(int song);
int  Confirm(const char *string);
void Message(const char *string);
void CheckPause(void);
void ShootSnd(void);
void CheckSecretMissions(void);
void BossKey(void);

void DrawGun(CP_iteminfo *item_i,CP_itemtype *items,int x,int *y,int which,int basey,void (*routine)(int w));
void DrawHalfStep(int x,int y);
void EraseGun(CP_iteminfo *item_i,CP_itemtype *items,int x,int y,int which);
void DrawMenuGun(CP_iteminfo *iteminfo);
void DrawStripes(int y);

void DefineMouseBtns(void);
void DefineJoyBtns(void);
void DefineKeyBtns(void);
void DefineKeyMove(void);
void EnterCtrlData(int index,CustomCtrls *cust,void (*DrawRtn)(int),void (*PrintRtn)(int),int type);

void DrawMainMenu(void);
void DrawSoundMenu(void);
void DrawLoadSaveScreen(int loadsave);
void DrawNewEpisode(void);
void DrawNewGame(void);
void DrawChangeView(int view);
void DrawMouseSens(void);
void DrawCtlScreen(void);
void DrawCustomScreen(void);
void DrawLSAction(int which);
void DrawCustMouse(int hilight);
void DrawCustJoy(int hilight);
void DrawCustKeybd(int hilight);
void DrawCustKeys(int hilight);
void PrintCustMouse(int i);
void PrintCustJoy(int i);
void PrintCustKeybd(int i);
void PrintCustKeys(int i);

void PrintLSEntry(int w,int color);
void TrackWhichGame(int w);
void DrawNewGameDiff(int w);
void FixupCustom(int w);

int CP_NewGame(int);
int CP_Sound(int);
int  CP_LoadGame(int quick);
int  CP_SaveGame(int quick);
int CP_Control(int);
int CP_ChangeView(int);
int CP_ExitOptions(int);
int CP_Quit(int);
int CP_ViewScores(int);
int  CP_EndGame(int);
int  CP_CheckQuick(ScanCode scancode);
int CustomControls(int);
int MouseSensitivity(int);

void CheckForEpisodes(void);

void FreeMusic(void);


enum {MOUSE,JOYSTICK,KEYBOARDBTNS,KEYBOARDMOVE};        // FOR INPUT TYPES

/* PC-FX: the input-configuration ("Control") and help ("Read This!") menu
 * items are removed from this port -- their enum slots are gone and MainMenu[]
 * below no longer lists them. "Change View", "Back to Demo" and "Quit" are
 * also removed (DOS-era items with no console equivalent / a redundant
 * console-inappropriate confirm-and-exit) -- see CP_ControlPanel's -1
 * (Escape) case in wl_menu.c, which now does what "Back to Demo"/"Begin
 * Game" used to. */
enum menuitems
{
        newgame,
        soundmenu,
        loadgame,
        savegame,
        viewscores
};

#endif
