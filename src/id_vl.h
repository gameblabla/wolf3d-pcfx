// ID_VL.H

#ifndef __ID_VL_H_
#define __ID_VL_H_

// wolf compatability

//===========================================================================

#define CHARWIDTH		2
#define TILEWIDTH		4

//===========================================================================
// PC-FX: no SDL, no CPU-RAM backbuffer -- the renderer/UI primitives below
// write straight into KING KRAM through platform/pcfx_kram.h's packed
// pair-word API (FB_at/FB_put + FB_plot). screenWidth/screenHeight/bufferPitch
// are retargeted from Wolf4SDL's runtime-resizable 320x200-ish window to the
// fixed PC-FX plane geometry (see pcfx_kram.h / wolf_video.h):
//   screenWidth  = 128 (KRAM-word columns == logical pixel columns)
//   screenHeight = 240 (whole KING BG0 plane: 208 view rows + 32 HUD rows)
//   bufferPitch  = 128 (== KFB_ROW_WORDS, the KRAM row stride)
// There is no separate windowed view any more (view+HUD fill the plane
// exactly, see pcfx_kram.h), so SetViewSize()/NewViewSize() in wl_main.c
// are pinned to this fixed geometry rather than the original's variable
// view-size slider math.

extern  boolean  fullscreen;
extern  int16_t  screenWidth, screenHeight;
extern  unsigned screenPitch, bufferPitch;
extern  int      screenBits;
extern  int      scaleFactor;

extern	boolean  screenfaded;
extern	unsigned bordercolor;

// PC-FX: gamepal is plain RGB888 (used by menu/agent code for UI color
// picks, e.g. reading .r/.g/.b style channel values) -- NOT what's uploaded
// to hardware. The hardware palette is src/generated/wolf_palette.h's
// wolf_palette_yuv[] (Y8U4V4), uploaded once at boot by WV_Init(); this port
// has one static VGA palette (no runtime palette rebuilds), so gamepal here
// only serves callers doing incidental 8-bit-color math, not VL_SetPalette.
typedef struct { uint8_t r, g, b, a; } wolf_rgb_t;
extern wolf_rgb_t gamepal[256];

/* PC-FX debug/automap CPU scratch buffer (see wl_debug.c). NOT the main 3D
 * view -- that path (wl_draw.c/wl_scale.c) writes straight to KRAM and never
 * touches this. VL_LockSurface/VL_UnlockSurface always hand back this same
 * buffer regardless of the `surface` token passed in (there's only ever one
 * on this hardware); kept so wl_debug.c's automap/screenshot code -- which
 * pokes pixels at arbitrary (x,y) offsets, not a simple top-to-bottom scan
 * the KRAM cursor API likes -- didn't need restructuring for a compile-only
 * debug view. */
extern byte *screenBuffer;
byte *VL_LockSurface (void *surface);
void  VL_UnlockSurface (void *surface);
void  VL_ConvertPalette (byte *srcpal, wolf_rgb_t *destpal, int numColors);

//===========================================================================

//
// VGA hardware routines
//

// PC-FX is vsync-locked; there's no meaningful "wait N vbls" primitive to
// spin on beyond what WV_PresentFrame() already does once/field, so this is
// a no-op (kept as a macro so callers don't need to change).
#define VL_WaitVBL(a)        ((void)0)
void VL_ClearScreen (int color);

void VL_DePlaneVGA (byte *source, int width, int height);
void VL_SetVGAPlaneMode (void);
void VL_SetTextMode (void);
void VL_Shutdown (void);

void VL_FillPalette (int red, int green, int blue);
void VL_GetColor    (int color, int *red, int *green, int *blue);
void VL_SetPalette  (wolf_rgb_t *palette, bool forceupdate);
void VL_GetPalette  (wolf_rgb_t *palette);
void VL_FadeOut     (int start, int end, int red, int green, int blue, int steps);
void VL_FadeIn      (int start, int end, wolf_rgb_t *palette, int steps);

byte VL_GetPixel        (int x, int y);
void VL_Plot            (int x, int y, int color);
void VL_Hlin            (int x, int y, int width, int color);
void VL_Vlin            (int x, int y, int height, int color);
void VL_BarScaledCoord  (int scx, int scy, int scwidth, int scheight, int color);
void VL_Bar             (int x, int y, int width, int height, int color);

void VL_DrawPicBare             (int x, int y, byte *pic, int width, int height);
void VL_MemToScreenScaledCoord  (byte *source, int width, int height, int scx, int scy);
void VL_MemToScreenScaledCoord2  (byte *source, int origwidth, int srcx, int srcy,
                                    int destx, int desty, int width, int height);

void VL_MemToScreen (byte *source, int width, int height, int x, int y);

#endif
