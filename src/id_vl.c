// ID_VL.C
//
// PC-FX port: no SDL, no CPU-RAM backbuffer. Every pixel primitive below
// writes straight into KING KRAM through platform/pcfx_kram.h's packed
// pair-word API (FB_at/FB_put streaming down columns, FB_plot/FB_peek
// cold per-pixel merges -- see that header for the layout/hardware
// model). The one exception is the small debug/automap scratch buffer
// (screenBuffer, see id_vl.h) used only by wl_debug.c's non-hot-path
// automap/screenshot code.

#include "wl_def.h"
#include "pcfx_kram.h"
#include "wolf_video.h"
#include "wolf_palette.h"

// Uncomment the following line, if you get destination out of bounds
// assertion errors and want to ignore them during debugging
//#define IGNORE_BAD_DEST

#ifdef IGNORE_BAD_DEST
#undef assert
#define assert(x) if(!(x)) return
#define assert_ret(x) if(!(x)) return 0
#else
#define assert_ret(x) assert(x)
#endif

boolean  fullscreen = true;

// Fixed PC-FX plane geometry (see pcfx_kram.h): the KRAM BG0 plane is
// 256 words (256 display px, 1 word == 1 pixel after the affine 2:1 sample)
// x 240 rows (208 view + 32 HUD), no runtime resizing. scaleFactor stays 1:
// unlike Wolf4SDL's arbitrary-resolution SDL window, the KRAM word IS the
// logical pixel here (1:1 with the display, see pcfx_kram.h), so there's no
// software upscale step.
int16_t  screenWidth  = KFB_ROW_WORDS;      // 256
int16_t  screenHeight = WV_SCREEN_HEIGHT;   // 240
int      screenBits   = 8;

unsigned screenPitch;
unsigned bufferPitch = KFB_ROW_WORDS;

int      scaleFactor = 1;

boolean	 screenfaded;
unsigned bordercolor;

uint32_t *ylookup;

wolf_rgb_t palette1[256], palette2[256];
wolf_rgb_t curpal[256];

wolf_rgb_t gamepal[256];

// Debug/automap-only CPU scratch buffer (see id_vl.h). Sized to the whole
// plane so wl_debug.c's existing ylookup-based indexing needs no changes.
static byte g_vl_debug_buf[KFB_ROW_WORDS * WV_SCREEN_HEIGHT];
byte *screenBuffer = g_vl_debug_buf;

//===========================================================================

/*
=======================
=
= VL_BuildGamepalFromYUV
=
= Populate gamepal[] (plain RGB888, used by wl_play.c's damage/bonus flash
= interpolation and a few other .r/.g/.b readers) by inverting the baked
= Y8U4V4 hardware palette (src/generated/wolf_palette.h). This is the same
= YUV->RGB reconstruction tools/wolf_assets.py's rgb_to_yuv search targets
= when it picks a Y4U4V4 triple, so it's a faithful (if not bit-exact, due
= to integer rounding) recovery of the original VGA colour -- there's no
= separate baked RGB table since the hardware only ever wants YUV.
=
=======================
*/

static void VL_BuildGamepalFromYUV (void)
{
    int i;

    for (i = 0; i < 256; i++)
    {
        int yuv = wolf_palette_yuv[i];
        int y   = (yuv >> 8) & 0xff;
        int u4  = (yuv >> 4) & 0xf;
        int v4  = yuv & 0xf;
        int u   = (u4 << 4) - 128;
        int v   = (v4 << 4) - 128;
        int ro  = (1167 * v) / 1024;
        int go  = (-404 * u - 594 * v) / 1024;
        int bo  = (2081 * u - v) / 1024;
        int r   = y + ro;
        int g   = y + go;
        int b   = y + bo;

        if (r < 0) r = 0; else if (r > 255) r = 255;
        if (g < 0) g = 0; else if (g > 255) g = 255;
        if (b < 0) b = 0; else if (b > 255) b = 255;

        gamepal[i].r = (uint8_t)r;
        gamepal[i].g = (uint8_t)g;
        gamepal[i].b = (uint8_t)b;
        gamepal[i].a = 255;
    }
}

/*
=======================
=
= VL_Shutdown
=
=======================
*/

void VL_Shutdown (void)
{
    free (ylookup);
    free (pixelangle);
    free (wallheight);
#if defined(USE_FLOORCEILINGTEX) || defined(USE_CLOUDSKY)
    free (spanstart);

    spanstart = NULL;
#endif
    ylookup = NULL;
    pixelangle = NULL;
    wallheight = NULL;
}


/*
=======================
=
= VL_SetVGAPlaneMode
=
= PC-FX: brings up the KING/VCE video hardware (WV_Init), builds gamepal
= from the baked hardware palette, and allocates the small CPU-side tables
= the renderer still needs (ylookup for the debug buffer, pixelangle,
= wallheight). There is no window/renderer/texture to create.
=
=======================
*/

void VL_SetVGAPlaneMode (void)
{
    int i;

    WV_Init ();

    VL_BuildGamepalFromYUV ();
    memcpy (curpal, gamepal, sizeof(wolf_rgb_t) * 256);

    ylookup = SafeMalloc(screenHeight * sizeof(*ylookup));
    pixelangle = SafeMalloc(screenWidth * sizeof(*pixelangle));
    wallheight = SafeMalloc(screenWidth * sizeof(*wallheight));
#if defined(USE_FLOORCEILINGTEX) || defined(USE_CLOUDSKY)
    spanstart = SafeMalloc((screenHeight / 2) * sizeof(*spanstart));
#endif

    for (i = 0; i < screenHeight; i++)
        ylookup[i] = i * bufferPitch;
}

void VL_SetTextMode (void)
{
    /* No separate text mode on PC-FX; the VDC BG-tile text layer
     * (platform/pcfx_text.h) is always available alongside KING BG0. */
}

/*
=============================================================================

						PALETTE OPS

		To avoid snow, do a WaitVBL BEFORE calling these

=============================================================================
*/

/*
=================
=
= VL_ConvertPalette
=
= Converts a 6-bit-per-channel VGA palette chunk (as embedded in the WL6
= graphics, e.g. TITLEPALETTE) to 8-bit RGB. Used only for reading a value
= out of `.r/.g/.b` (title screen etc.) -- NOT for hardware palette upload,
= which always goes through wolf_palette_yuv (see VL_SetPalette below).
=
=================
*/

void VL_ConvertPalette(byte *srcpal, wolf_rgb_t *destpal, int numColors)
{
    int i;

    for(i=0; i<numColors; i++)
    {
        destpal[i].r = *srcpal++ * 255 / 63;
        destpal[i].g = *srcpal++ * 255 / 63;
        destpal[i].b = *srcpal++ * 255 / 63;
        destpal[i].a = 255;
    }
}

/*
=================
=
= VL_FillPalette
=
=================
*/

void VL_FillPalette (int red, int green, int blue)
{
    int i;
    wolf_rgb_t pal[256];

    for(i=0; i<256; i++)
    {
        pal[i].r = red;
        pal[i].g = green;
        pal[i].b = blue;
        pal[i].a = 255;
    }

    VL_SetPalette(pal, true);
}

//===========================================================================

/*
=================
=
= VL_GetColor
=
=================
*/

void VL_GetColor	(int color, int *red, int *green, int *blue)
{
    wolf_rgb_t *col = &curpal[color];
    *red = col->r;
    *green = col->g;
    *blue = col->b;
}

//===========================================================================

/*
=================
=
= VL_SetPalette
=
= PC-FX: uploads `palette` to the VCE as the colours every subsequent fade
= level is derived from (WV_SetPaletteRGB), so whole-palette effects land
= faithfully instead of being flattened into a brightness change.
=
= This used to approximate any palette set as a fade level, by comparing the
= incoming palette's total r+g+b against gamepal's. That cannot represent the
= two effects the engine actually uses VL_SetPalette for: wl_play.c's damage
= red-shift and bonus white-shift push colour toward red/yellow at roughly
= CONSTANT total brightness, so the heuristic computed a fade of ~1.0 and the
= flashes were invisible -- and where they did move the sum, the screen dimmed
= rather than tinted. Converting the palette for real is both correct and, at
= 256 analytic RGB->YUV conversions on a transition frame, cheap enough.
=
= `forceupdate` is NOT honoured as an upload gate. In Wolf4SDL it only decides
= whether to also push the framebuffer (VH_UpdateScreen); the palette itself
= always reaches hardware. Gating on it here is what kept UpdatePaletteShifts
= -- which passes false on every one of its three paths -- from ever showing a
= flash at all.
=
=================
*/

void VL_SetPalette (wolf_rgb_t *palette, bool forceupdate)
{
    (void)forceupdate;

    /* UpdatePaletteShifts re-sets the same palette every frame for the
     * duration of a flash (the shift INDEX only changes every few tics), and
     * re-sets gamepal every frame once one has decayed. Skip the conversion
     * and the 256-entry VCE upload when nothing actually changed. */
    if (!memcmp (curpal, palette, sizeof(wolf_rgb_t) * 256))
        return;

    memcpy (curpal, palette, sizeof(wolf_rgb_t) * 256);

    if (palette == gamepal)
        WV_RestorePalette ();      /* exact baked colours, no round-trip loss */
    else
        WV_SetPaletteRGB ((const unsigned char *)palette, sizeof(wolf_rgb_t));
}


//===========================================================================

/*
=================
=
= VL_GetPalette
=
=================
*/

void VL_GetPalette (wolf_rgb_t *palette)
{
    memcpy(palette, curpal, sizeof(wolf_rgb_t) * 256);
}


//===========================================================================

/*
=================
=
= VL_FadeOut
=
= Fades the current palette to the given color in the given number of steps
=
= PC-FX: the target colour is ignored (every caller but two fades to black,
= and WV_FadeTo only ramps brightness), but the fade is made to actually
= REACH black. Two things otherwise survive it:
=
=  - Any active flash tint. A fade-out that starts while a damage red-shift
=    is up would ramp the RED palette down and land on a dark red, not black.
=    Dropping the tint first puts the ramp back on the real colours.
=  - The two HuC6270 VDC layers (weapon sprites, font/HUD tiles). They
=    composite from their own VCE palette banks, which no amount of KING
=    fading touches, so the weapon and status bar stayed at full brightness
=    over the blacked-out scene -- most visible fading off a level exit.
=    Blanked at the BOTTOM of the ramp rather than the top, so they dim with
=    the scene for the whole fade and only wink out once everything else is
=    already black; VL_FadeIn (or WV_SceneFrameTick, for the gameplay ramp)
=    brings them back.
=
=================
*/

void VL_FadeOut (int start, int end, int red, int green, int blue, int steps)
{
    (void)start; (void)end; (void)red; (void)green; (void)blue;

    VL_SetPalette (gamepal, false);   /* drop any flash tint; ramp real colours */

    WV_FadeTo (0, steps);
    WV_VdcBlank (1);
    screenfaded = true;
}


/*
=================
=
= VL_FadeIn
=
=================
*/

void VL_FadeIn (int start, int end, wolf_rgb_t *palette, int steps)
{
    (void)start; (void)end; (void)palette;

    /* Deliberately does NOT unblank the VDC layers. Static screens (menus,
     * intermission, the end screens) draw entirely into KING BG0 and never
     * use them, so bringing them back here would only let a stale weapon SAT
     * or HUD tilemap from the level we just left pop up over the new screen.
     * Gameplay re-shows them itself, on its next drawn frame -- see
     * WV_BeginFrame. */
    WV_FadeTo (WV_PALETTE_FADE_FULL, steps);
    screenfaded = false;
}

/*
=============================================================================

							PIXEL OPS

=============================================================================
*/

/* Debug/automap-only "surface lock". See id_vl.h. */
byte *VL_LockSurface(void *surface)
{
    (void)surface;
    return screenBuffer;
}

void VL_UnlockSurface(void *surface)
{
    (void)surface;
}

/* ---- packed-column helpers (see pcfx_kram.h's layout comment) -------------
 * Under the packed transposed layout the cheap KRAM direction is the
 * VERTICAL one (a column's rows are consecutive bytes, two to a word), so
 * every rectangular primitive below iterates per COLUMN and streams pair
 * words, paying a partner-byte merge only at an odd top edge / odd bottom
 * edge (via the cold FB_plot-style read-merge-write). These are the
 * menu/static-screen paths -- never per-frame hot. */

/* Fill rows [y, y+h) of column x with a solid color. */
static void VL_FillCol (int x, int y, int h, int color)
{
    /* Zero-fill elision: this is a cold VGA-compat write into the KING
     * plane, outside the wall/sprite bookkeeping. Mark the whole view
     * dirty so the next gameplay frames clear whatever it leaves.
     * See WolfViewDirtyAll() in src/wl_draw.c. */
    WolfViewDirtyAll ();
    uint32_t base = g_pcfx_fb_base + FB_XOFFSET(x);
    int y1 = y + h;

    if (h <= 0)
        return;

    if (y & 1)                     /* odd top edge: single-pixel merge */
    {
        FB_plot(x, y, color);
        if (++y >= y1)
            return;
    }

    if (y + 1 < y1)                /* whole pairs: rows y..(y1 rounded down) */
    {
        uint16_t cc = FB_PACK(color, color);
        int n = (y1 - y) >> 1;
        FB_at(base + ((unsigned)y >> 1), 1);
        y += n * 2;
        while (n--)
            FB_put(cc);
    }

    if (y < y1)                    /* odd height left a trailing even single */
        FB_plot(x, y, color);
}

/* Copy h rows starting at row y of column x from a CPU byte source that
 * advances `srcstep` bytes per row. */
static void VL_ColFromMem (int x, int y, int h, const byte *src, int srcstep)
{
    /* Zero-fill elision: this is a cold VGA-compat write into the KING
     * plane, outside the wall/sprite bookkeeping. Mark the whole view
     * dirty so the next gameplay frames clear whatever it leaves.
     * See WolfViewDirtyAll() in src/wl_draw.c. */
    WolfViewDirtyAll ();
    uint32_t base = g_pcfx_fb_base + FB_XOFFSET(x);
    int y1 = y + h;

    if (h <= 0)
        return;

    if (y & 1)
    {
        FB_plot(x, y, src[0]);
        src += srcstep;
        if (++y >= y1)
            return;
    }

    if (y + 1 < y1)                /* at least one whole pair */
    {
        FB_at(base + ((unsigned)y >> 1), 1);
        do
        {
            FB_put(FB_PACK(src[0], src[srcstep]));
            src += 2 * srcstep;
            y += 2;
        } while (y + 1 < y1);
    }

    if (y < y1)                    /* trailing even single */
        FB_plot(x, y, src[0]);
}

/*
=================
=
= VL_Plot
=
=================
*/

void VL_Plot (int x, int y, int color)
{
    /* Zero-fill elision: this is a cold VGA-compat write into the KING
     * plane, outside the wall/sprite bookkeeping. Mark the whole view
     * dirty so the next gameplay frames clear whatever it leaves.
     * See WolfViewDirtyAll() in src/wl_draw.c. */
    WolfViewDirtyAll ();
    assert(x >= 0 && x < screenWidth
            && y >= 0 && y < screenHeight
            && "VL_Plot: Pixel out of bounds!");

    FB_plot(x, y, color);   /* cold read-merge-write, see pcfx_kram.h */
}

/*
=================
=
= VL_GetPixel
=
=================
*/

byte VL_GetPixel (int x, int y)
{
    assert_ret(x >= 0 && x < screenWidth
            && y >= 0 && y < screenHeight
            && "VL_GetPixel: Pixel out of bounds!");

    return (byte)FB_peek(x, y);   /* parity-aware packed read, see pcfx_kram.h */
}


/*
=================
=
= VL_Hlin
=
=================
*/

void VL_Hlin (int x, int y, int width, int color)
{
    /* Zero-fill elision: this is a cold VGA-compat write into the KING
     * plane, outside the wall/sprite bookkeeping. Mark the whole view
     * dirty so the next gameplay frames clear whatever it leaves.
     * See WolfViewDirtyAll() in src/wl_draw.c. */
    WolfViewDirtyAll ();
    int i;

    /* PC-FX: several DOS-era 320-wide draw calls (e.g. wl_menu.c's
     * DrawStripes: VWB_Hlin(0,319,y,...)) reach here unmodified -- clip
     * instead of assert, same rationale/pattern as VL_BarScaledCoord above
     * (found while wiring up the boot->title->menu flow: DrawStripes hung
     * boot the moment NonShareware()/DrawHighScores() first drew, i.e. the
     * very first time this port ever reached those DOS-era screens). */
    if (y < 0 || y >= screenHeight)
        return;
    if (x < 0) { width += x; x = 0; }
    if (x + width > screenWidth)
        width = screenWidth - x;
    if (width <= 0)
        return;

    /* PACKED layout: a display row crosses a different KRAM word (a
     * different physical row, even) at every x, and each pixel is half a
     * word -- so a horizontal line is the worst-case direction: one cold
     * merge per pixel. Menu/border chrome only; runs at human rate. */
    for (i = 0; i < width; i++)
        FB_plot(x + i, y, color);
}


/*
=================
=
= VL_Vlin
=
=================
*/

void VL_Vlin (int x, int y, int height, int color)
{
	/* PC-FX: see VL_Hlin's comment just above -- clip instead of assert. */
	if (x < 0 || x >= screenWidth)
		return;
	if (y < 0) { height += y; y = 0; }
	if (y + height > screenHeight)
		height = screenHeight - y;
	if (height <= 0)
		return;

	VL_FillCol(x, y, height, color);   /* the cheap packed direction */
}


/*
=================
=
= VL_Bar
=
=================
*/

void VL_Bar (int x, int y, int width, int height, int color)
{
    VL_BarScaledCoord(x, y, width, height, color);
}

void VL_BarScaledCoord (int scx, int scy, int scwidth, int scheight, int color)
{
    int col;

    /* PC-FX: several DOS-era border/status-bar layout calculations (e.g.
     * DrawStatusBorder's "(screenWidth-scaleFactor*320)/2") assume this
     * port's screen is at least as wide as the original 320 -- on this
     * port's narrower (screenWidth=128 logical) screen those come out
     * negative, meaning "no border needed" (the design has no room for
     * one), not a real out-of-bounds draw. Skip rather than assert (found
     * while verifying the CD asset wiring -- this crashed on the very
     * first in-game HUD border draw, DrawPlayBorder/DrawPlayBorderSides). */
    if (scwidth <= 0 || scheight <= 0)
        return;

    /* PC-FX: same DOS-era-320x200-vs-this-port's-actual-geometry mismatch
     * (see the comment above) also produces small negative positions, not
     * just negative sizes -- e.g. DrawPlayBorder's view-border yl comes out
     * -4 because STATUSLINES (40, a DOS-era constant used throughout
     * wl_game.c/wl_agent.c) doesn't match this port's real 32-line VDC-tile
     * HUD strip (WV_HUD_HEIGHT, pcfx_kram.h) that's drawn by an entirely
     * separate subsystem (platform/pcfx_text.c) anyway -- this legacy bar-
     * border decoration is vestigial once that HUD overlays it. Clamp
     * rather than assert so a few off-by-a-handful-of-pixels legacy border
     * lines degrade gracefully instead of crashing boot. */
    if (scx < 0) { scwidth += scx; scx = 0; }
    if (scy < 0) { scheight += scy; scy = 0; }
    if (scx + scwidth > screenWidth)
        scwidth = screenWidth - scx;
    if (scy + scheight > screenHeight)
        scheight = screenHeight - scy;
    if (scwidth <= 0 || scheight <= 0)
        return;

	assert(scx >= 0 && scx + scwidth <= screenWidth
			&& scy >= 0 && scy + scheight <= screenHeight
			&& "VL_BarScaledCoord: Destination rectangle out of bounds!");

	/* PACKED layout: iterate per column (the contiguous KRAM direction);
	 * at most two partner-byte merges per column at odd top/bottom edges. */
	for (col = 0; col < scwidth; col++)
	    VL_FillCol(scx + col, scy, scheight, color);
}

/*
============================================================================

							MEMORY OPS

============================================================================
*/


/*
===================
=
= VL_DePlaneVGA
=
= Unweave a VGA graphic to simplify drawing
=
===================
*/

void VL_DePlaneVGA (byte *source, int width, int height)
{
    int  x,y,plane;
    word size,pwidth;
    byte *temp,*dest,*srcline;

    size = width * height;

    if (width & 3)
        Quit ("DePlaneVGA: width not divisible by 4!");

    temp = SafeMalloc(size);

//
// munge pic into the temp buffer
//
    srcline = source;
    pwidth = width >> 2;

    for (plane = 0; plane < 4; plane++)
    {
        dest = temp;

        for (y = 0; y < height; y++)
        {
            for (x = 0; x < pwidth; x++)
                *(dest + (x << 2) + plane) = *srcline++;

            dest += width;
        }
    }

//
// copy the temp buffer back into the original source
//
    memcpy (source,temp,size);

    free (temp);
}


/*
=================
=
= VL_MemToScreenScaledCoord
=
= Draws a block of data to the screen (1:1, scaleFactor is always 1 on this
= fixed-geometry target -- see top of file).
=
=================
*/

void VL_MemToScreen (byte *source, int width, int height, int x, int y)
{
    VL_MemToScreenScaledCoord(source, width, height, x, y);
}

void VL_MemToScreenScaledCoord (byte *source, int width, int height, int destx, int desty)
{
    int i;
    int stride = width;      /* source row stride never changes -- only the visible column range does */
    int startcol = 0;        /* first source column actually drawn (>0 when clipped off the left edge) */
    int drawwidth = width;

    /* PC-FX: a chunk this port's boot pack didn't bake (most menu chrome/
     * HUD pics -- see CAL_SetupGrFile's best-effort partial fill) has
     * grsegs[]==NULL and pictable[].width/height==0 (memset default), which
     * is a legitimate "nothing to draw" state -- but its DOS-era caller's
     * (screenWidth-320)/2-style centering math still computes a real,
     * often negative/out-of-range, destx/desty for it (this port's screen
     * is much narrower than the original 320). Skip before the bounds
     * assert rather than let a phantom zero-size draw trip it (found while
     * verifying the CD asset wiring -- this crashed on the very first
     * gameplay HUD draw, DrawPlayScreen's un-baked STATUSBARPIC). A real,
     * non-empty out-of-bounds draw (actual pixel data) still asserts. */
    if (width <= 0 || height <= 0)
        return;

    /* PC-FX: DOS-era HUD-icon layout math (StatusDrawPic's
     * "(screenWidth-320)/16"-style centering) can also land a REAL,
     * non-empty baked pic (e.g. the HUD digit/key/weapon icons, which the
     * boot pack does bake) partly or fully off the left edge of this port's
     * narrower screen. Clip rather than assert: drop the off-screen source
     * columns and shrink the drawn rect to match, WITHOUT touching the
     * source row stride (`stride`/`width` above) -- source rows are still
     * `width` bytes apart regardless of how many columns are visible
     * (found while verifying the CD asset wiring -- this crashed drawing
     * the level-number HUD digit, DrawLevel->LatchNumber->StatusDrawPic). */
    if (destx < 0) { startcol = -destx; drawwidth -= startcol; destx = 0; }
    if (destx + drawwidth > screenWidth)
        drawwidth = screenWidth - destx;
    if (drawwidth <= 0)
        return;

    assert(destx >= 0 && destx + drawwidth <= screenWidth
            && desty >= 0 && desty + height <= screenHeight
            && "VL_MemToScreenScaledCoord: Destination rectangle out of bounds!");

    /* PACKED layout: per destination COLUMN, stream the source's column
     * (stride bytes apart per row) as pair words -- see VL_ColFromMem. */
    for (i = 0; i < drawwidth; i++)
        VL_ColFromMem(destx + i, desty, height, source + startcol + i, stride);
}

/*
=================
=
= VL_MemToScreenScaledCoord2
=
= Draws a part of a block of data to the screen.
= The block has the size origwidth*origheight.
= The part at (srcx, srcy) has the size width*height
= and will be painted to (destx, desty).
=
=================
*/

void VL_MemToScreenScaledCoord2 (byte *source, int origwidth, int srcx, int srcy,
                                int destx, int desty, int width, int height)
{
    int i;

    /* PC-FX: see the same-named guards in VL_MemToScreenScaledCoord just
     * above -- an un-baked chunk's phantom 0-size draw shouldn't trip the
     * bounds assert, and a real one clipped off the left edge should clip,
     * not assert. origwidth is the source row stride and is untouched. */
    if (width <= 0 || height <= 0)
        return;
    if (destx < 0) { int cut = -destx; srcx += cut; width -= cut; destx = 0; }
    if (destx + width > screenWidth)
        width = screenWidth - destx;
    if (width <= 0)
        return;

    assert(destx >= 0 && destx + width <= screenWidth
            && desty >= 0 && desty + height <= screenHeight
            && "VL_MemToScreenScaledCoord2: Destination rectangle out of bounds!");

    /* PACKED layout: per destination column, same as VL_MemToScreenScaledCoord. */
    for (i = 0; i < width; i++)
        VL_ColFromMem(destx + i, desty, height,
                      source + (srcy * origwidth) + srcx + i, origwidth);
}

/*
=================
=
= VL_DrawPicBare
=
=================
*/

void VL_DrawPicBare (int x, int y, byte *pic, int width, int height)
{
    VL_MemToScreenScaledCoord (pic, width, height, x, y);
}

//==========================================================================

void VL_ClearScreen (int color)
{
    VL_BarScaledCoord (0, 0, screenWidth, screenHeight, color);
}
