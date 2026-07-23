/* pcfx_kram.h — direct-to-KRAM framebuffer for the Wolf3D renderer.
 *
 * Adapted from doom-pcfx/platform/pcfx_kram.h (same engine: NO CPU-RAM
 * backbuffer, the renderer writes pixel words straight into hidden KING
 * KRAM through the KING data port; presenting is just a hardware page flip).
 *
 * 2026-07-21, second step ("sideways renderer" proper): TRANSPOSED *and
 * PACKED* layout. The first step (see the KRAM-transpose section in
 * bench/README.md) stored logical column x at KRAM row x so a raycast
 * column write walks consecutive KRAM addresses — but kept one whole
 * 16-bit word per pixel ("fat pixel", idx|idx<<8) with the BG0 affine
 * unit's B=2.0 coefficient skipping every other byte on display. That
 * transposed the writes but did NOT reduce their number, which is why it
 * measured flat: the dominant render cost is the OUT_H KRAM-port write
 * itself (~8.6 cyc each, ~19% of a field for the 53248-pixel view redraw
 * — bench/README.md's established numbers), and its count didn't change.
 *
 * This step finishes the design: BGMODE_256 KRAM holds TWO 8bpp pixels per
 * 16-bit word, and under the transposed layout two vertically-adjacent
 * view pixels (y, y+1 of the same column) are the two bytes of one word —
 * exactly the pairs a column renderer produces back-to-back. Packing them
 * halves the OUT_H count for every hot path (wall columns, their
 * floor/ceiling zero-fill, sprites).
 *
 * Layout: logical pixel (x,y) lives at
 *      KRAM word  g_pcfx_fb_base + ((254-x)&255)*KFB_ROW_WORDS + (y>>1)
 *      byte       y even -> HIGH byte (bits 15:8), y odd -> LOW byte (7:0)
 * The byte order comes from the emulator's exact BGMODE_256 rotate-mode
 * sampler (pcfxemu/mednafen/pcfx/king.c ~line 2814):
 *      ze_cg = cgptr[(new_x >> 1) & 0x3] >> (((new_x & 1) ^ 1) << 3);
 * i.e. even src_x samples the high byte. The affine coefficients (regs
 * 0x38-0x3b, king_bg0_affine_apply() in wolf_video.c) are
 *      A=0, B=0x0100 (1.0), C=0xff00 (-1.0), D=0
 * so src_x = dst_y (every byte sampled — no more 2:1 skip; that was only
 * ever needed because fat pixels wasted the odd bytes) and src_y = 254-dst_x
 * with center X=Y=127. Reversing the renderer's physical KRAM-row index
 * cancels that second-axis flip. Unlike the old B=C=+1 coordinate swap,
 * this matrix has a positive determinant and is representable by real KING
 * silicon. BG0 cylinder mode wraps dst_x=255's source row -1 to row 255.
 * BG0's
 * width(512)/height(256) size registers are still untouched: the row
 * stride stays KFB_ROW_WORDS (256) words, each column just uses words
 * 0..119 (240 rows / 2) of its row and leaves 120..255 as padding.
 *
 * The price: a single pixel can no longer be written blind — its partner
 * byte must be preserved. The HOT paths never pay it (they emit full
 * columns, so pairs are complete by construction; only run *boundaries*
 * at odd y need a read-merge-write, at most 2 per sprite segment — see
 * wl_scale.c). The COLD paths (menus/fonts/bars, src/id_vl.c src/id_vh.c)
 * use the RMW helpers below; they run at human/menu rate where the extra
 * KRAM read cost is irrelevant.
 *
 * KFB_X_WORDS/KFB_Y_ROWS are 0 (no centering margin).
 */
#ifndef PCFX_KRAM_H
#define PCFX_KRAM_H

#include <stdint.h>
#include "pcfx.h"

#define KFB_ROW_WORDS   256u          /* KRAM stride: one display COLUMN per row */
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
 * KING KRAM is 1 MB: two hardware pages of 0x40000 words (512 KB) each.
 *
 * Page 0 is the triple-buffered framebuffer: three 0x10000-word (128 KB) affine
 * buffers at words 0, 0x10000 and 0x20000 (KFB_PAGE_WORDS apart), 0x30000 words
 * total; pcfx_fb_page_base(0..2). Its tail from 3*KFB_PAGE_WORDS is the CD->RAM
 * DMA bounce window (platform/pcfx_mappack.c).
 *
 * Page 1 is the resident asset page: the RAINBOW floor/ceiling stream from word
 * 0 (platform/wolf_video.c), then the ADPCM sound bank from
 * WOLF_SFX_KRAM_BASE_WORD (platform/wolf_sound.c). Both must stay below word
 * 0x20000 — KING's KRAM auto-increment wraps within a 0x20000-word half — which
 * wolf_sound.c asserts at compile time. Which consumer reads which page is the
 * KING_PAGES_STEADY assignment in pcfx.h. */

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

/* KRAM word offset of logical column x's row 0. The reverse physical-row
 * order cancels the -90-degree KING matrix's column-axis flip. The mask maps
 * logical column 255 to padding row 255 for BG0 cylinder-mode wrapping. */
#define FB_XOFFSET(x)   (((254u - (unsigned)(x)) & 255u) * KFB_ROW_WORDS)

/* KRAM word address of the PAIR word holding logical pixel (x,y). */
#define FB_PAIR_ADDR(x, y) (g_pcfx_fb_base + FB_XOFFSET(x) + ((unsigned)(y) >> 1))

/* Pack two vertically-adjacent pixels into one KRAM word: ye = pixel at the
 * even row (high byte), yo = pixel at the odd row ye+1 (low byte). */
#define FB_PACK(ye_idx, yo_idx) ((uint16_t)(((unsigned)(ye_idx) << 8) | (unsigned)(yo_idx)))

/* Begin an arbitrary word run at KRAM word `addr` with signed increment `inc`. */
static inline __attribute__((always_inline)) void FB_at(uint32_t addr, int inc) { king_kram_set_cursor(addr, inc); }

/* Write one already-packed pixel-pair word to the cursor (auto-increments). */
static inline __attribute__((always_inline)) void FB_put(unsigned short w) { write_kram(w); }

/* ---- HOT-path primitive (in-game renderer) --------------------------------
 * Raw-address pair read for the renderer's run-boundary merges (sprite
 * segment edges in wl_scale.c): always_inline, no coordinate math (hot
 * callers carry a precomputed column base), and -- critically -- it only
 * touches the READ cursor, which is a separate hardware register from the
 * write cursor (KRAMRA 0x0C vs KRAMWA 0x0D, see pcfx.h). An open streaming
 * write run therefore stays open across this call: the caller merges the
 * partner byte CPU-side and keeps writing through the already-seeked write
 * cursor with FB_put, paying only the read (~2 IO transfers) instead of a
 * full read + write-reseek + write RMW cycle. */
static inline __attribute__((always_inline)) uint16_t FB_read_pair_at(uint32_t wa)
{
    king_kram_set_read(wa, 1);
    return read_kram();
}

/* ---- COLD-path primitives (menus / fonts / single-pixel plots) ------------
 * Self-contained per-pixel helpers for the id_vl.c/id_vh.c VGA-compat layer.
 * These pay the full seek cost every call (FB_plot: read seek + read + write
 * seek + write, ~4 IO transfers) and must NEVER appear on a per-frame render
 * path -- the in-game renderer uses streamed pair words plus FB_read_pair_at
 * boundary merges instead (see above). Menu/font code runs at human/blink
 * rate, where this cost is irrelevant. */

/* Read the KRAM word holding pixel (x,y) of the current back buffer. */
static inline uint16_t FB_read_pair(unsigned x, unsigned y)
{
    return FB_read_pair_at(FB_PAIR_ADDR(x, y));
}

/* Read-modify-write ONE pixel, preserving its partner byte. */
static inline void FB_plot(unsigned x, unsigned y, unsigned idx)
{
    uint32_t wa = FB_PAIR_ADDR(x, y);
    uint16_t old;
    king_kram_set_read(wa, 1);
    old = read_kram();
    king_kram_set_cursor(wa, 1);
    if (y & 1u)
        write_kram((uint16_t)((old & 0xFF00u) | (idx & 0xFFu)));
    else
        write_kram((uint16_t)((old & 0x00FFu) | ((idx & 0xFFu) << 8)));
}

/* Read back ONE pixel. */
static inline unsigned FB_peek(unsigned x, unsigned y)
{
    uint16_t w = FB_read_pair(x, y);
    return (y & 1u) ? (w & 0xFFu) : (w >> 8);
}

#endif /* PCFX_KRAM_H */
