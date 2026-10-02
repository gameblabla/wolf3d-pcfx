//
//	ID Engine
//	ID_IN.c - Input Manager
//	v1.0d1
//	By Jason Blochowiak
//
// PC-FX: no SDL keyboard/mouse/joystick -- the only input device is the
// FX-Pad, polled through platform/wolf_video.h's WV_PollPad() (see
// WV_PAD_* bit values there). This file keeps the Wolf4SDL API surface
// (Keyboard[]/ControlInfo/IN_ReadControl/IN_Ack/IN_UserInput/etc, all the
// names menu/game code elsewhere calls) but every body is rebuilt on top of
// WV_PollPad() instead of SDL_PollEvent(). A handful of virtual scancodes
// (see id_in.h) are synthesized from held pad buttons so that the many
// `Keyboard[sc_X]` reads sprinkled through wl_menu.c/wl_debug.c/id_us.c
// keep working without needing to change at every call site; codes with no
// pad equivalent are simply always false.

#include "wl_def.h"
#include "wolf_video.h"
#include "pcfx_present.h"

/*
=============================================================================

					GLOBAL VARIABLES

=============================================================================
*/


//
// configuration variables
//
boolean MousePresent;
boolean forcegrabmouse;


// 	Global variables
bool        Keyboard[sc_Last];
char        textinput[TEXTINPUTSIZE];
boolean	    Paused;
ScanCode	LastScan;

int JoyNumButtons;

bool GrabInput = false;

/*
=============================================================================

					LOCAL VARIABLES

=============================================================================
*/

static	boolean		IN_Started;

static	byte    DirTable[] =        // Quick lookup for total direction
{
    dir_NorthWest,	dir_North,	dir_NorthEast,
    dir_West,		dir_None,	dir_East,
    dir_SouthWest,	dir_South,	dir_SouthEast
};

//
// PC-FX has no joystick separate from the FX-Pad; these all report "no
// joystick" so callers fall back to their non-joystick path (see original
// Wolf4SDL callers -- kept so the API surface doesn't need to change).
//
void IN_GetJoyDelta (int *dx, int *dy)
{
    *dx = *dy = 0;
}

void IN_GetJoyFineDelta (int *dx, int *dy)
{
    *dx = *dy = 0;
}

int IN_JoyButtons (void)
{
    return 0;
}

boolean IN_JoyPresent (void)
{
    return false;
}

void IN_SetJoyCurrent (int joyIndex)
{
    (void)joyIndex;
}

word IN_GetJoyButtonsDB (word joy)
{
    (void)joy;
    return 0;
}


/*
===================
=
= Clear accumulated mouse movement -- no mouse on PC-FX.
=
===================
*/

void IN_CenterMouse (void)
{
}

bool IN_IsInputGrabbed (void)
{
    return GrabInput;
}


/*
=============================================================================

                     FX-PAD -> VIRTUAL SCANCODE MAPPING

=============================================================================
*/

/* Synthesize the handful of virtual Keyboard[] scancodes menu/debug code
 * actually reads from the currently-held WV_PollPad() mask. Pad d-pad maps
 * to arrow keys, START to Return/Escape-ish confirm, FIRE to Return (menu
 * "select"), MENU to Escape (menu "back"). Everything else in the
 * Keyboard[] array stays false -- there's no PC-FX equivalent, and nothing
 * critical (gameplay input goes through IN_ReadControl below, not
 * Keyboard[]). */
/* GAMEPLAY buttons read buttonstate[bt_*] = Keyboard[buttonscan[bt_*]] each
 * frame (wl_play.c PollKeyboardButtons; the joystick/mouse paths are disabled
 * on this port), so the pad's action buttons only work if we drive the SAME
 * scancodes buttonscan[] maps to. buttonscan defaults (wl_play.c) are
 *   bt_attack=sc_Control  bt_strafe=sc_Alt  bt_run=sc_LShift  bt_use=sc_Space
 *   bt_ready{knife,pistol,machinegun,chaingun}=sc_1..sc_4
 * and IN_Startup below wires the two cycle + two strafe scancodes we add here.
 * Earlier this only set the menu scancodes (Return/Escape/arrows/Space), so
 * FIRE/STRAFE/RUN/weapon-switch never registered in gameplay -- that's the
 * "can't fire / can't strafe" bug this fixes. */
static void IN_UpdateVirtualKeyboard (unsigned pad)
{
    memset (Keyboard, 0, sizeof(Keyboard));

    /* d-pad -> movement (PollKeyboardMove reads dirscan[] = the arrow keys). */
    Keyboard[sc_UpArrow]    = (pad & WV_PAD_UP)    != 0;
    Keyboard[sc_DownArrow]  = (pad & WV_PAD_DOWN)  != 0;
    Keyboard[sc_LeftArrow]  = (pad & WV_PAD_LEFT)  != 0;
    Keyboard[sc_RightArrow] = (pad & WV_PAD_RIGHT) != 0;

    /* gameplay action buttons (buttonscan[] scancodes).
     * 2026-10 layout, by physical FX-PAD button (the WV_PAD_* names are the
     * old functions, see wolf_video.h). The pad is
     *      top row     IV   V   VI
     *      bottom row  III  II  I
     *      I   fire                 IV  previous weapon
     *      II  use / open door      V   strafe left
     *      III next weapon          VI  strafe right
     *      SELECT run (hold), RUN menu, MODE 1 switch = autofire.
     * The menus are unchanged: I confirms (sc_Space), II backs out
     * (ci.button0 from IN_ReadControl). */
    {
        int fire = (pad & WV_PAD_USE) != 0;                       /* I  */
        if (fire && (pad & WV_PAD_MODE1))
        {
            /* Autofire: with MODE 1 on, a held fire button is presented to
             * the game as pressed for two tics and released for two, so
             * single-shot weapons retrigger as fast as their animation
             * allows. Keyed to the tic clock, not to this call, because
             * IN_ProcessEvents can run more than once per frame. */
            fire = ((pcfx_get_tics() >> 1) & 1) != 0;
        }
        Keyboard[sc_Control] = fire;                              /* bt_attack      */
    }
    Keyboard[sc_F]          = (pad & WV_PAD_FIRE)         != 0;  /* II  bt_use (buttonscan set in IN_Startup) */
    Keyboard[sc_Space]      = (pad & WV_PAD_USE)          != 0;  /* I   menu confirm, as before */
    Keyboard[sc_LShift]     = (pad & WV_PAD_RUN)          != 0;  /* SELECT bt_run  */
    Keyboard[sc_E]          = (pad & WV_PAD_WEAPON_NEXT)  != 0;  /* III bt_nextweapon  */
    Keyboard[sc_Q]          = (pad & WV_PAD_STRAFE_LEFT)  != 0;  /* IV  bt_prevweapon  */
    Keyboard[sc_Z]          = (pad & WV_PAD_STRAFE_RIGHT) != 0;  /* V   bt_strafeleft  */
    Keyboard[sc_X]          = (pad & WV_PAD_WEAPON_PREV)  != 0;  /* VI  bt_straferight */

    /* menu/UI: FIRE (Button II) also confirms, MENU (pad RUN) opens/backs out.
     * The menu layer itself overrides FIRE to back (ci.button0 in the back check
     * of HandleMenu etc.) while USE (Button I = sc_Space) stays as confirm. */
    Keyboard[sc_Return]     = (pad & WV_PAD_FIRE) != 0;
    Keyboard[sc_Escape]     = (pad & WV_PAD_MENU) != 0;

    if (Keyboard[sc_Return])
        LastScan = sc_Return;
    else if (Keyboard[sc_Escape])
        LastScan = sc_Escape;
}


void IN_ProcessEvents (void)
{
    IN_UpdateVirtualKeyboard (WV_PollPad());
}


void IN_WaitEvent (void)
{
    /* PC-FX presentation is vsync-locked; there's nothing to block on
     * beyond the next poll, so this is mostly an alias for ProcessEvents.
     *
     * The one thing that DOES need servicing here: pcfx_present_tick()'s
     * per-field RAINBOW re-arm (see pcfx_present.h). IN_Ack() (the pause
     * menu, message boxes, ...) blocks in a tight IN_WaitAndProcessEvents
     * loop with no redraw, so without a poll here the HuC6271 floor/ceiling
     * decoder goes un-armed for every field the wait lasts -- from a single
     * held button press to however long the player leaves the game paused.
     * Static screens (title/menu/loading) don't have this problem because
     * their own idle loops call VW_UpdateScreen every iteration, which polls
     * as a side effect; IN_Ack's loop never redraws, so it needs the poll
     * explicit here instead. Cheap: one flag load when nothing is pending. */
    pcfx_present_tick ();
    IN_ProcessEvents ();
}


void IN_WaitAndProcessEvents (void)
{
    IN_WaitEvent ();
    IN_ProcessEvents ();
}


///////////////////////////////////////////////////////////////////////////
//
//	IN_Startup() - Starts up the Input Mgr
//
///////////////////////////////////////////////////////////////////////////
void IN_Startup(void)
{
	if (IN_Started)
		return;

    IN_ClearKeysDown();

    JoyNumButtons = 0;
    MousePresent = false;

    /* buttonscan[] ships mappings only for attack/strafe-mod/run/use and the
     * four ready-weapon slots (wl_play.c). Wire the scancodes our FX-Pad synth
     * (IN_UpdateVirtualKeyboard) drives for the weapon-cycle and dedicated
     * strafe buttons so they reach buttonstate[] via PollKeyboardButtons. */
    buttonscan[bt_nextweapon] = sc_E;
    buttonscan[bt_prevweapon] = sc_Q;
    buttonscan[bt_strafeleft]  = sc_Z;
    buttonscan[bt_straferight] = sc_X;
    /* 2026-10: gameplay "use" moved off sc_Space so that button II can open
     * doors while sc_Space (button I) stays the menus' confirm key. */
    buttonscan[bt_use]         = sc_F;

    IN_Started = true;
}

///////////////////////////////////////////////////////////////////////////
//
//	IN_Shutdown() - Shuts down the Input Mgr
//
///////////////////////////////////////////////////////////////////////////
void IN_Shutdown(void)
{
	if (!IN_Started)
		return;

	IN_Started = false;
}

///////////////////////////////////////////////////////////////////////////
//
//	IN_ClearKeysDown() - Clears the keyboard array
//
///////////////////////////////////////////////////////////////////////////
void IN_ClearKeysDown(void)
{
	LastScan = sc_None;

	memset (Keyboard,0,sizeof(Keyboard));
}


void IN_ClearTextInput (void)
{
    memset (textinput,0,sizeof(textinput));
}


///////////////////////////////////////////////////////////////////////////
//
//	IN_ReadControl() - Reads the device associated with the specified
//		player and fills in the control info struct, straight off the
//      FX-Pad (see WV_PollPad).
//
///////////////////////////////////////////////////////////////////////////
void IN_ReadControl (ControlInfo *info)
{
	word buttons;
	int  dx,dy;
	int  mx,my;
    unsigned pad;

	dx = dy = 0;
	mx = my = 0;
	buttons = 0;

	IN_ProcessEvents();

    pad = WV_PollPad();

    if (pad & WV_PAD_UP)
        my = -1;
    else if (pad & WV_PAD_DOWN)
        my = 1;

    if (pad & WV_PAD_LEFT)
        mx = -1;
    else if (pad & WV_PAD_RIGHT)
        mx = 1;

    if (pad & WV_PAD_FIRE)
        buttons |= 1 << 0;         // bt_attack
    if (pad & (WV_PAD_STRAFE_LEFT | WV_PAD_STRAFE_RIGHT))
        buttons |= 1 << 1;         // bt_strafe (legacy ControlInfo path)
    if (pad & WV_PAD_RUN)
        buttons |= 1 << 2;         // bt_run
    if (pad & WV_PAD_USE)
        buttons |= 1 << 3;         // bt_use

	dx = mx * 127;
	dy = my * 127;

	info->x = dx;
	info->xaxis = mx;
	info->y = dy;
	info->yaxis = my;
	info->button0 = (buttons & 1) != 0;
	info->button1 = (buttons & (1 << 1)) != 0;
	info->button2 = (buttons & (1 << 2)) != 0;
	info->button3 = (buttons & (1 << 3)) != 0;
	info->start   = (pad & WV_PAD_MENU) != 0;
	info->dir = DirTable[((my + 1) * 3) + (mx + 1)];
}

///////////////////////////////////////////////////////////////////////////
//
//	IN_WaitForKey() - Waits for a scan code, then clears LastScan and
//		returns the scan code
//
///////////////////////////////////////////////////////////////////////////
ScanCode IN_WaitForKey (void)
{
	ScanCode result;

	for (result = LastScan; !result; result = LastScan)
		IN_WaitAndProcessEvents();

	LastScan = 0;

	return result;
}


///////////////////////////////////////////////////////////////////////////
//
//	IN_Ack() - waits for a button or key press.  If a button is down, upon
// calling, it must be released for it to be recognized
//
///////////////////////////////////////////////////////////////////////////

boolean	btnstate[NUMBUTTONS];

void IN_StartAck (void)
{
    int i;

    IN_ProcessEvents();
//
// get initial state of everything
//
	IN_ClearKeysDown();
	memset (btnstate,0,sizeof(btnstate));

	int buttons = IN_JoyButtons() << 4;

	if (MousePresent)
		buttons |= IN_MouseButtons();

	for (i = 0; i < NUMBUTTONS; i++, buttons >>= 1)
    {
		if (buttons & 1)
			btnstate[i] = true;
    }
}


boolean IN_CheckAck (void)
{
    unsigned pad;

    IN_ProcessEvents();
//
// see if something has been pressed
//
	if (LastScan)
		return true;

    pad = WV_PollPad() & WV_PAD_BUTTONS;   /* switches are not presses */

    return pad != 0;
}


void IN_Ack (void)
{
	IN_StartAck ();

    do
    {
        IN_WaitAndProcessEvents ();

    } while (!IN_CheckAck());
}


///////////////////////////////////////////////////////////////////////////
//
//	IN_UserInput() - Waits for the specified delay time (in ticks) or the
//		user pressing a key or a mouse button.
//
///////////////////////////////////////////////////////////////////////////
boolean IN_UserInput (longword delay)
{
	longword	lasttime;

	lasttime = GetTimeCount();
	IN_StartAck ();

	do
	{
        IN_ProcessEvents();

		if (IN_CheckAck())
			return true;

        /* PC-FX: GetTimeCount()/PCFX_TicsCounter only advances inside
         * VH_UpdateScreen() (this presentation is vsync-locked, not driven
         * by a free-running real-time clock -- see wl_def.h's GetTicks()
         * comment). Without a present call somewhere in this wait loop,
         * "GetTimeCount() - lasttime" never changes and this spins forever
         * regardless of `delay` (found while verifying the CD asset wiring:
         * every screen that calls IN_UserInput -- title/credits/highscores
         * -- hung here). Re-presenting the already-drawn back buffer each
         * iteration is a harmless repeat flip; it's what actually advances
         * time here. */
        VH_UpdateScreen ();

	} while (GetTimeCount() - lasttime < delay);

	return false;
}

//===========================================================================

/*
===================
=
= IN_MouseButtons -- no mouse on PC-FX.
=
===================
*/
int IN_MouseButtons (void)
{
	return 0;
}
