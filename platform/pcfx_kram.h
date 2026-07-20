/* pcfx_kram.h — direct-to-KRAM framebuffer for the Wolf3D renderer.
 *
 * Adapted from doom-pcfx/platform/pcfx_kram.h (same engine: NO CPU-RAM
 * backbuffer, the renderer writes fat-pixel words straight into hidden KING
 * KRAM through the KING data port; presenting is just a hardware page flip).
 *
 * Geometry: Wolf3D's internal render target is a 512px-wide (256 KRAM-word) x
 * 256-row KING BG0 source that the KING affine unit horizontally scales 2:1
 * down to the 256px display (A=2.0 samples the even source column only — see
 * king_video_init() in wolf_video.c and the maka_apple affine reference). The
 * net effect is ONE logical/display pixel per KRAM word: logical column x lives
 * in word x (its even byte is what the display samples), so a full 256-wide,
 * 1:1-pixel render surface with no fat-pixel doubling — which fixes the aspect
 * squish the old 128-wide fat-pixel plane produced. The 3D view uses the top
 * WV_VIEW_HEIGHT rows; the animated-face/ammo overlay is drawn as VDC sprites,
 * not into this plane. KFB_X_WORDS/KFB_Y_ROWS are 0 (no centering margin).
 *
 * Writes stay word-aligned (no read-modify-write): FB_puti still stores
 * idx | idx<<8 so the sampled even byte carries the palette index regardless.
 */
#ifndef PCFX_KRAM_H
#define PCFX_KRAM_H

#include <stdint.h>
#include "pcfx.h"

#define KFB_ROW_WORDS   256u          /* KRAM stride: 512px affine source, 1 word/px */
#define KFB_PAGE_WORDS  (KFB_ROW_WORDS * 256u) /* 512x256 8bpp page = 0x10000 words   */
#define KFB_X_WORDS     0u            /* view + HUD fill the plane; no margin    */
#define KFB_Y_ROWS      0u

/* View/HUD split (see wolf_video.h for the public geometry constants used by
 * the renderer). Kept here too since pcfx_kram.h consumers may want the row
 * count without pulling in wolf_video.h. */
#define WV_VIEW_HEIGHT   208u          /* 3D view rows, at the top of the plane  */
#define WV_HUD_HEIGHT    32u           /* VDC-tile HUD strip, bottom of the plane*/
#define WV_SCREEN_HEIGHT (WV_VIEW_HEIGHT + WV_HUD_HEIGHT)  /* = 240, whole plane */

/* ---- KRAM memory map -------------------------------------------------------
 * KING KRAM is 1 MB: two hardware pages of 0x40000 words (512 KB) each. This
 * port uses only page 0, for the triple-buffered framebuffer (no RAINBOW sky,
 * no ADPCM bank — this is a silent, KING-BG0-only port). The three 0x10000-word
 * (128 KB) affine buffers live at words 0, 0x10000 and 0x20000 (KFB_PAGE_WORDS
 * apart), 0x30000 words total, all within page 0's 0x40000-word span;
 * pcfx_fb_page_base(0..2). Page 1 is left unused/unrouted. */

/* Number of gameplay framebuffers. Buffer 2 exists so the presenter can defer
 * the vsync page flip: frame N+1 renders into the third buffer while frame N
 * waits (pending) for the raster to reach the tear-safe window, instead of the
 * CPU spinning up to a whole field for it. See platform/pcfx_present.h. */
#define KFB_NUM_BUFS    3

/* KRAM word address of logical pixel (0,0) in the current render (back) page. */
extern uint32_t g_pcfx_fb_base;

/* KRAM word address of pixel (0,0) for a given page (0..KFB_NUM_BUFS-1). */
static inline uint32_t pcfx_fb_page_base(int page)
{
    return (uint32_t)page * KFB_PAGE_WORDS + KFB_Y_ROWS * KFB_ROW_WORDS + KFB_X_WORDS;
}

/* KRAM base of the currently DISPLAYED buffer (the one on screen). With three
 * gameplay buffers this can't be inferred from g_pcfx_fb_base; the presenter
 * (wolf_video.c) tracks it explicitly. */
uint32_t pcfx_fb_display_base(void);

/* Row offset (in KRAM words) for logical row y. */
#define FB_YOFFSET(y)   ((unsigned)(y) * KFB_ROW_WORDS)

/* Begin a vertical run (column) at logical (x,y): cursor advances one row/write.
 * always_inline: GCC 4.9.4 otherwise emits an out-of-line _FB_col and calls it
 * once per drawn column (hot). */
static inline __attribute__((always_inline)) void FB_col(unsigned x, unsigned y)
{
    king_kram_set_cursor(g_pcfx_fb_base + FB_YOFFSET(y) + x, (int)KFB_ROW_WORDS);
}

/* Begin a horizontal run (span) at logical (x,y): cursor advances one word/write. */
static inline __attribute__((always_inline)) void FB_span(unsigned x, unsigned y)
{
    king_kram_set_cursor(g_pcfx_fb_base + FB_YOFFSET(y) + x, 1);
}

/* Begin an arbitrary run at KRAM word `addr` with signed increment `inc`. */
static inline __attribute__((always_inline)) void FB_at(uint32_t addr, int inc) { king_kram_set_cursor(addr, inc); }

/* Write one already-doubled fat pixel word to the cursor (auto-increments). */
static inline __attribute__((always_inline)) void FB_put(unsigned short w) { write_kram(w); }

/* Write one 8bpp palette index as a fat pixel. */
static inline void FB_puti(unsigned idx) { write_kram((unsigned short)(idx | (idx << 8))); }

#endif /* PCFX_KRAM_H */
