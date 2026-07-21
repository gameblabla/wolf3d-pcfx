/* pcfx_kram.h — direct-to-KRAM framebuffer for the Wolf3D renderer.
 *
 * Adapted from doom-pcfx/platform/pcfx_kram.h (same engine: NO CPU-RAM
 * backbuffer, the renderer writes fat-pixel words straight into hidden KING
 * KRAM through the KING data port; presenting is just a hardware page flip).
 *
 * 2026-07-21: TRANSPOSED layout (see bench/README.md's "KRAM write-stride
 * transpose" section for the full derivation/measurement). The raycaster
 * writes one vertical screen COLUMN at a time; under the old layout that
 * meant every pixel write jumped KFB_ROW_WORDS (256) words in KRAM -- a
 * stride guaranteed to ping-pong across 2 KiB DRAM pages (bench/
 * opt_final_static_profile.txt's "after-DATA=19004417 (ping-pong,
 * unfixable)" line). Storing logical column x at KRAM ROW x instead (i.e.
 * physically transposing the buffer: word address = x*KFB_ROW_WORDS + y)
 * makes a column write walk CONSECUTIVE addresses (stride +-1), eliminating
 * that penalty -- and the KING BG0 affine unit (already in use for the old
 * horizontal 2:1 scale-only setup) is repurposed to swap the axes back for
 * display: A=0, D=0, B=0x0200, C=0x0100 (regs 0x38-0x3b, see
 * king_bg0_affine_apply() in wolf_video.c) instead of the old A=0x0200,
 * D=0x0100, B=C=0. Confirmed against the emulator's exact sampling formula
 * (pcfxemu/mednafen/pcfx/king.c ROTCODE_PRE/ROTCODE_LOOP_*, ~line 2715):
 *   src_x = (A*dst_x + B*dst_y)/256   (8.8 fixed; this is the BYTE-granularity
 *                                       axis -- 2 samples/KRAM word)
 *   src_y = (C*dst_x + D*dst_y)/256   (this is the WORD-ROW-granularity axis)
 * B=0x0200 (2.0) mirrors the OLD A=0x0200 trick: dst_y (now the axis that
 * varies fastest per KRAM word CPU-side) must step the byte-granularity
 * source address by 2 per unit so it always lands on a fixed byte parity of
 * a fat-pixel-doubled word (see FB_puti below) -- same reasoning as the old
 * A=2.0, just moved to the other coefficient. C=0x0100 (1.0) mirrors the old
 * D=1.0: dst_x (now the "row select" axis) advances the row index 1:1. Net
 * result: BG0's width(512)/height(256) size registers (king_set_bg_size in
 * wolf_video.c) are UNCHANGED -- only the four coefficient values move
 * between registers, not the geometry itself.
 *
 * Every caller that only goes through FB_col/FB_span/FB_puti (the whole
 * renderer except the 3 raw-address sites in src/wl_draw.c and one in
 * src/id_vl.c, all updated alongside this file) is unaffected: those macros'
 * public (x,y) contract is unchanged, only the internal address formula and
 * which of FB_col/FB_span is now the cheap (stride +-1) vs. expensive
 * (stride +-KFB_ROW_WORDS) direction swapped. KFB_ROW_WORDS/KFB_PAGE_WORDS
 * keep their old numeric values (256 / 0x10000 words) -- only their role
 * (column stride instead of row stride) changed, so no buffer-size or
 * BG-size-register change was needed.
 *
 * KFB_X_WORDS/KFB_Y_ROWS are 0 (no centering margin). Writes stay
 * word-aligned (no read-modify-write): FB_puti still stores idx | idx<<8 so
 * the sampled byte carries the palette index regardless of which byte of
 * the word the hardware's byte-granularity axis picks.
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

/* KRAM word offset of logical pixel (x,y) in the TRANSPOSED layout: column x
 * is KRAM row x (see this file's top comment). Named FB_XOFFSET now (was
 * FB_YOFFSET pre-transpose) since it's x, not y, that's multiplied by the
 * stride -- src/wl_draw.c's and src/id_vl.c's raw-address call sites use
 * this directly instead of FB_col/FB_span when they need to seek with a
 * custom (non +-1/+-KFB_ROW_WORDS) increment. */
#define FB_XOFFSET(x)   ((unsigned)(x) * KFB_ROW_WORDS)

/* Begin a vertical run (column) at logical (x,y): cursor advances one
 * word/write (+1) -- this is now the CHEAP, contiguous direction (was
 * +KFB_ROW_WORDS pre-transpose): logical column x is physical KRAM row x, so
 * walking down a column walks consecutive KRAM addresses. always_inline:
 * GCC 4.9.4 otherwise emits an out-of-line _FB_col and calls it once per
 * drawn column (hot). */
static inline __attribute__((always_inline)) void FB_col(unsigned x, unsigned y)
{
    king_kram_set_cursor(g_pcfx_fb_base + FB_XOFFSET(x) + y, 1);
}

/* Begin a horizontal run (span) at logical (x,y): cursor advances one
 * KFB_ROW_WORDS/write -- this is now the EXPENSIVE, strided direction (was
 * +1 pre-transpose): walking across a display row means jumping to a
 * different physical KRAM row (x+1) each step. Not used by any per-frame
 * hot path (see this file's top comment); only menus/text/status-widget
 * code (src/id_vl.c, src/id_vh.c), which run far below field-rate cost. */
static inline __attribute__((always_inline)) void FB_span(unsigned x, unsigned y)
{
    king_kram_set_cursor(g_pcfx_fb_base + FB_XOFFSET(x) + y, (int)KFB_ROW_WORDS);
}

/* Begin an arbitrary run at KRAM word `addr` with signed increment `inc`. */
static inline __attribute__((always_inline)) void FB_at(uint32_t addr, int inc) { king_kram_set_cursor(addr, inc); }

/* Write one already-doubled fat pixel word to the cursor (auto-increments). */
static inline __attribute__((always_inline)) void FB_put(unsigned short w) { write_kram(w); }

/* Write one 8bpp palette index as a fat pixel. */
static inline void FB_puti(unsigned idx) { write_kram((unsigned short)(idx | (idx << 8))); }

#endif /* PCFX_KRAM_H */
