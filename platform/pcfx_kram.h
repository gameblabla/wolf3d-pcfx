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
 *      KRAM word  g_pcfx_fb_base + x*KFB_ROW_WORDS + (y>>1)
 *      byte       y even -> HIGH byte (bits 15:8), y odd -> LOW byte (7:0)
 * The byte order matches the BGMODE_256 rotate-mode CG fetch: even src_x
 * samples the high byte. The affine coefficients (regs 0x38-0x3b,
 * king_bg0_affine_apply() in wolf_video.c) are
 *      A=0, B=0x0100 (1.0), C=0x0100 (1.0), D=0
 * so src_x = dst_y (every byte sampled — no more 2:1 skip; that was only
 * ever needed because fat pixels wasted the odd bytes) and src_y = dst_x
 * (KRAM row = display column, 1:1). This is the exact transpose-undo matrix
 * example 034_king_rotate_bisect runs on real PC-FX hardware; its net
 * screen->image determinant is +1 (upright, unmirrored). It replaces the
 * emulator-derived C=-1 / reversed-row / cylinder scheme (commit 036430f),
 * whose "det -1 bands on hardware" premise 034 disproves -- the Hudson
 * HuC6272 manual is the authority over the pcfxemu sampler here. BG0's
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
#include "pcfx_present.h"   /* pcfx_present_await_backbuffer, for the cold plotters */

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
 * KING KRAM is 1 MB: two hardware pages of 0x40000 words (512 KB) each, and
 * within a page the two 16-bit DRAM banks are word address bit 17:
 * bank A = words 0x00000-0x1FFFF, bank B = words 0x20000-0x3FFFF.
 *
 * 2026-10 "bank-alternating double buffer". Until now the gameplay buffers
 * were three, ALL in bank A (page 0 words 0 and 0x10000, page 1 word 0x10000).
 * That puts the buffer the CPU is drawing into on the same KRAM bank the
 * display is reading from, and for a ROTATED 256-colour plane that bank has
 * no spare cycles at all during active display:
 *
 *  - C6272_2 3.6.7.4)(D): a rotated plane needs EIGHT CG accesses per 8-dot
 *    basic cycle (every slot of its bank), against FOUR for the same plane
 *    unrotated (3.6.7.4)(A), 256-colour mode).
 *  - C6272_3 appendix b) "KRAM BG image access basic formats" (the per-bank
 *    "KRAM access pattern (1 screen)" tables, where the square boxes are
 *    "free cycles on the K-BUS"): 256-colour normal = C.C.C.C. (four free),
 *    rotated = CCCCCCCC (none free).
 *  - C6272_2 3.6.7.1)/3): the two banks are accessed INDEPENDENTLY and
 *    simultaneously each dot cycle; a bank-A microprogram (slots 0-7) only
 *    ever touches bank A, a bank-B microprogram (slots 8-F) only bank B.
 *  - C6272_1 (CPU KRAM data register): the CPU "waits for an accessible
 *    K-BUS interval" -- there is no write FIFO worth the name; the port
 *    stalls the V810.
 *
 * libpcfx's own real-hardware benchmark (examples/024_king_mprog_bench,
 * numbers reproduced in pcfxemu king.c) measured exactly that cliff: a tight
 * KRAM write loop into bank A costs 12.2 V810 cycles/word with the
 * microprogram idle, 14.8 with four busy slots in the bank, and 37.1 with all
 * eight busy -- the CPU is shut out of the bank for the whole active-display
 * part of every raster (~68% of the field) and only gets through in blanking.
 * Eight busy slots in one bank is precisely this renderer's configuration, so
 * every pair word the game writes costs ~3x what pcfxemu's model (calibrated
 * on at most four busy slots per bank) charges.
 *
 * Fix: keep the two gameplay buffers in OPPOSITE banks and flip between them.
 * While BG0 reads buffer 0 (bank A) the renderer writes buffer 1 (bank B),
 * whose eight slots are all free, and vice versa. The rotation microprogram
 * moves with the displayed buffer (slots 0-7 for bank A, 8-F for bank B --
 * king_set_display_page() reloads it inside the vblank flip).
 *
 *   page 0 bank A  word 0x00000  buffer 0 (gameplay, also the title fade target)
 *   page 0 bank A  word 0x10000  title original (WV_TitleShow), else unused
 *   page 0 bank B  word 0x20000  CD->RAM DMA bounce window (pcfx_mappack.c)
 *   page 0 bank B  word 0x30000  buffer 1 (gameplay)
 *   page 1 bank A  word 0x00000  RAINBOW floor/ceiling stream
 *   page 1 bank B  word 0x21000  ADPCM sound bank (wolf_sound.c asserts it
 *                                stays in that half)
 *
 * Nothing of page 1 is a framebuffer any more, so the BG page bit (REG.0F
 * KPS_BG1) stays 0; the code that routes it is kept generic.
 *
 * The price of two buffers instead of three: the renderer cannot start
 * writing the next frame until the previous flip has actually executed (the
 * other buffer is on screen until then). ThreeDRefresh does its ray cast and
 * sprite bookkeeping first -- no KRAM writes -- and calls WV_AwaitBackBuffer()
 * right before the first post is drawn, so most of that wait is overlapped. */

/* Number of gameplay framebuffers: two, one per KRAM bank (see above). */
#define KFB_NUM_BUFS    2

/* Word address of buffer 1: page 0, bank B, clear of the DMA bounce window. */
#define KFB_BANKB_BUF_WORD  0x30000u

/* KRAM word address of logical pixel (0,0) in the current render (back) page. */
extern uint32_t g_pcfx_fb_base;

/* KRAM word address of pixel (0,0) for a given page (0..KFB_NUM_BUFS-1). */
static inline uint32_t pcfx_fb_page_base(int page)
{
    uint32_t page_base = page ? KFB_BANKB_BUF_WORD : 0u;
    return page_base + KFB_Y_ROWS * KFB_ROW_WORDS + KFB_X_WORDS;
}

/* Page index (0..KFB_NUM_BUFS-1) of the buffer `base` lies in. The two buffers
 * are told apart by the bank bit, which is what the layout above guarantees. */
static inline unsigned pcfx_fb_page_index(uint32_t base)
{
    return (base >> 17) & 1u;
}

/* KRAM base of the currently DISPLAYED buffer (the one on screen). The
 * presenter (wolf_video.c) tracks it explicitly. */
uint32_t pcfx_fb_display_base(void);

/* KRAM word offset of logical column x's row 0 (column x IS physical KRAM
 * row x under the column-major layout: the transpose-undo matrix maps display
 * column dst_x 1:1 to source row dst_x). */
#define FB_XOFFSET(x)   ((unsigned)(x) * KFB_ROW_WORDS)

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
    pcfx_present_await_backbuffer();   /* the back buffer may still be on screen */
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
