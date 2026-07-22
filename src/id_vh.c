#include "wl_def.h"
#include "pcfx_kram.h"
#include "wolf_video.h"
#include "wolf_sound.h"


pictabletype	*pictable;

int	    px,py;
byte	fontcolor,backcolor;
int	    fontnumber;

//==========================================================================

/* PC-FX: writes straight into KRAM -- no CPU framebuffer to point a dest
 * pointer at (see id_vl.c). The glyph test math (source[i*step]) is
 * unchanged from Wolf4SDL; only the pixel-store sink changed: under the
 * PACKED pair-word layout (pcfx_kram.h) a glyph's set pixels are sparse
 * (background must show through the unset ones), so each set pixel is a
 * cold FB_plot read-merge-write. Menu/text screens only -- never a
 * per-frame path, so the per-pixel merge cost is irrelevant here.
 * scaleFactor is always 1 on this fixed-geometry target (see id_vl.c), so
 * the original's nested sy/sx upscale loops collapse away. */
void VWB_DrawPropString(const char* string)
{
    /* Zero-fill elision: this is a cold VGA-compat write into the KING
     * plane, outside the wall/sprite bookkeeping. Mark the whole view
     * dirty so the next gameplay frames clear whatever it leaves.
     * See WolfViewDirtyAll() in src/wl_draw.c. */
    WolfViewDirtyAll ();
	fontstruct  *font;
	int		    width, step, height;
	byte	    *source;
	byte	    ch;
	int         i;
	int         x = px;

	font = (fontstruct *) grsegs[STARTFONT+fontnumber];

	/* PC-FX: grsegs[STARTFONT+fontnumber] is a reconstructed fontstruct
	 * (id_ca.c's CAL_SetupGrFile assembles it at boot from the boot pack's
	 * per-glyph FONTGLYPH lumps -- see that function's comment) laid out
	 * exactly like Wolf4SDL's original single-blob font chunk, so the glyph
	 * walk below is unchanged from the original DOS renderer. */
	if (!font)
		return;

	height = font->height;

	while ((ch = (byte)*string++)!=0)
	{
		width = step = font->width[ch];
		source = ((byte *)font)+font->location[ch];
		while (width--)
		{
			for(i=0; i<height; i++)
			{
				if(source[i*step])
					FB_plot(x, py+i, fontcolor); /* cold: see WolfViewDirtyAll below */
			}

			source++;
			x++;
		}
	}

	px = x;
}


void VWL_MeasureString (const char *string, word *width, word *height, fontstruct *font)
{
	/* PC-FX: see VWB_DrawPropString's comment -- font is a reconstructed
	 * fontstruct from CAL_SetupGrFile. Fall back to a nominal 6x7 cell per
	 * character only if a font number outside the two baked fonts is ever
	 * requested (defensive; not expected in practice). */
	if (!font)
	{
		word len = 0;
		const char *s = string;
		while (*s++) len++;
		*width = (word)(len * 6);
		*height = 7;
		return;
	}

	*height = font->height;
	for (*width = 0;*string;string++)
		*width += font->width[*((byte *)string)];	// proportional width
}

void VW_MeasurePropString (const char *string, word *width, word *height)
{
	VWL_MeasureString(string,width,height,(fontstruct *)grsegs[STARTFONT+fontnumber]);
}

/*
=============================================================================

				Double buffer management routines

=============================================================================
*/

/* PC-FX: pixels are already live in KRAM (every VL_ and VWB_ primitive
 * writes straight through the pcfx_kram.h pair-word API), so "updating the screen" is just
 * handing the finished frame to the presenter for the vsync page flip.
 * GetTicks() no longer advances here -- it reads a free-running hardware
 * clock (platform/pcfx_time.c) so game time stays real even when a frame
 * takes longer than a field to render. */
void VH_UpdateScreen (void)
{
    WV_PresentFrame();
    WSND_MusicPump();   /* re-issues CD-DA once any settled data read let go of the drive */
}

void VWB_DrawTile8 (int x, int y, int tile)
{
	VL_MemToScreen (grsegs[STARTTILE8]+tile*64,8,8,x,y);
}

void VWB_DrawPic (int x, int y, int chunknum)
{
	int	picnum = chunknum - STARTPICS;
	unsigned width,height;

	x &= ~7;

	width = pictable[picnum].width;
	height = pictable[picnum].height;

	VL_MemToScreen (grsegs[chunknum],width,height,x,y);
}

void VWB_DrawPicScaledCoord (int scx, int scy, int chunknum)
{
	int	picnum = chunknum - STARTPICS;
	unsigned width,height;

	width = pictable[picnum].width;
	height = pictable[picnum].height;

    VL_MemToScreenScaledCoord (grsegs[chunknum],width,height,scx,scy);
}


void VWB_Bar (int x, int y, int width, int height, int color)
{
	VW_Bar (x,y,width,height,color);
}

void VWB_Plot (int x, int y, int color)
{
    VW_Plot(x,y,color);
}

void VWB_Hlin (int x1, int x2, int y, int color)
{
    VW_Hlin(x1,x2,y,color);
}

void VWB_Vlin (int y1, int y2, int x, int color)
{
    VW_Vlin(y1,y2,x,color);
}


/*
=============================================================================

						WOLFENSTEIN STUFF

=============================================================================
*/


/*
===================
=
= FizzleFade
=
= returns true if aborted
=
= PC-FX: the original pixel-dissolve (LFSR-scrambled per-pixel copy from a
= pre-rendered source surface into the live front buffer) doesn't map onto
= this hardware -- there IS no separate source surface to read back from and
= dissolve pixel-by-pixel (no CPU framebuffer, see id_vl.c); the target frame
= is already fully drawn into KRAM by the time FizzleFade is called (same as
= the original: the caller renders into screenBuffer/KRAM BEFORE calling
= this). We approximate the same visual beat -- a `frames`-long transition
= ending fully visible -- with a palette brightness fade instead of a pixel
= dissolve. Call-site shape (x1/y1/width/height/frames/abortable) is kept
= identical so callers don't need to change.
=
===================
*/

boolean FizzleFade (void *source, int x1, int y1,
    unsigned width, unsigned height, unsigned frames, boolean abortable)
{
    (void)source; (void)x1; (void)y1; (void)width; (void)height;

    IN_StartAck ();

    if (abortable && IN_CheckAck ())
        return true;

    WV_FadeTo (WV_PALETTE_FADE_FULL, frames ? frames : 1);

    return false;
}

void VH_Startup (void)
{
    /* No-op on PC-FX: FizzleFade no longer needs an LFSR pixel-scramble
     * table (see above). Kept as a callable stub so wl_main.c's startup
     * sequence doesn't need to change. */
}
