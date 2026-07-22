//
//	ID Engine
//	ID_IN.h - Header file for Input Manager
//	v1.0d1
//	By Jason Blochowiak
//

#ifndef	__ID_IN_H_
#define	__ID_IN_H_

/* PC-FX: no SDL scancodes -- there's no keyboard, just the FX-Pad (see
 * platform/wolf_video.h WV_PAD_*). The engine still keeps a virtual
 * Keyboard[sc_Last] array (menu/debug code reads it pervasively, e.g.
 * Keyboard[sc_Tab] in wl_draw.c, US_ menu navigation, wl_debug.c cheat
 * codes) so rather than rip that pattern out, id_in.c's IN_ReadControl /
 * IN_ProcessEvents (see that file) synthesize a handful of these virtual
 * scancodes from WV_PollPad() bits; codes with no pad equivalent are simply
 * always false. This enum just needs stable small indices -- the exact
 * numeric values never leave this port. */
#define TEXTINPUTSIZE   32

enum
{
    sc_None = 0,
    sc_Return,
    sc_Escape,
    sc_Space,
    sc_BackSpace,
    sc_Tab,
    sc_RAlt, sc_LAlt,
    sc_RControl, sc_LControl,
    sc_CapsLock,
    sc_LShift, sc_RShift,
    sc_UpArrow, sc_DownArrow, sc_LeftArrow, sc_RightArrow,
    sc_Insert, sc_Delete, sc_Home, sc_End, sc_PgUp, sc_PgDn,
    sc_KeyPad2, sc_KeyPad4, sc_KeyPad5, sc_KeyPad6, sc_KeyPad8, sc_KeyPadEnter,
    sc_F1, sc_F2, sc_F3, sc_F4, sc_F5, sc_F6,
    sc_F7, sc_F8, sc_F9, sc_F10, sc_F11, sc_F12,
    sc_ScrollLock, sc_PrintScreen, sc_Pause,
    sc_1, sc_2, sc_3, sc_4, sc_5, sc_6, sc_7, sc_8, sc_9, sc_0,
    sc_Equal, sc_Minus, sc_Question,
    sc_A, sc_B, sc_C, sc_D, sc_E, sc_F, sc_G, sc_H, sc_I, sc_J,
    sc_K, sc_L, sc_M, sc_N, sc_O, sc_P, sc_Q, sc_R, sc_S, sc_T,
    sc_U, sc_V, sc_W, sc_X, sc_Y, sc_Z,

    sc_Last              // keep last: used as the Keyboard[] array bound
};

#define sc_Bad          0x7fffffff

#define sc_Alt          sc_LAlt
#define sc_Control      sc_LControl
#define	sc_Enter        sc_Return
#define	key_None        sc_None

typedef	int32_t		ScanCode;

enum Direction
{
    dir_North,dir_NorthEast,
    dir_East,dir_SouthEast,
    dir_South,dir_SouthWest,
    dir_West,dir_NorthWest,
    dir_None
};

typedef	struct
{
    boolean     button0,button1,button2,button3;
    /* PC-FX addition: the FX-Pad's RUN button, which has no ControlInfo
     * equivalent in the original (there it is only ever synthesised as
     * Escape, see IN_UpdateVirtualKeyboard). Surfaced separately so a screen
     * can use RUN as a positive "commit" without inheriting Escape's
     * cancel-and-discard meaning -- US_LineInput's name entry is the one
     * caller that needs the distinction. */
    boolean     start;
    int16_t     x,y;
    int16_t     xaxis,yaxis;
    byte        dir;
} ControlInfo;


// Global variables
extern  bool       Keyboard[sc_Last];
extern  char       textinput[TEXTINPUTSIZE];
extern  boolean    MousePresent;
extern  boolean    Paused;
extern  ScanCode   LastScan;
extern  int        JoyNumButtons;
extern  boolean    forcegrabmouse;
extern  bool       GrabInput;

// Function prototypes
#define	IN_ClearKey(code)	{Keyboard[code] = false;\
							if (code == LastScan) LastScan = sc_None;}

void		IN_Startup (void);
void        IN_Shutdown (void);
void		IN_ClearKeysDown (void);
void        IN_ClearTextInput (void);
void		IN_ReadControl (ControlInfo *info);
void		IN_GetJoyAbs (word joy, word *xp, word *yp);
void		IN_SetupJoy (word joy, word minx, word maxx, word miny, word maxy);
void		IN_Ack (void);
boolean		IN_UserInput (longword delay);
ScanCode	IN_WaitForKey (void);
word		IN_GetJoyButtonsDB (word joy);
const char *IN_GetScanName (ScanCode);


void    IN_WaitAndProcessEvents (void);
void    IN_ProcessEvents (void);

int     IN_MouseButtons (void);

boolean IN_JoyPresent (void);
void    IN_SetJoyCurrent (int joyIndex);
int     IN_JoyButtons (void);
void    IN_GetJoyDelta (int *dx, int *dy);
void    IN_GetJoyFineDelta (int *dx, int *dy);

void    IN_StartAck (void);
boolean IN_CheckAck (void);
bool    IN_IsInputGrabbed (void);
void    IN_CenterMouse (void);

#endif
