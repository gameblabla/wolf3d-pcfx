/* pcfx.h — low-level NEC PC-FX register access for the Wolfenstein 3D port.
 *
 * KING (the HuC6272 graphics chip) is programmed through an index/data port pair;
 * KRAM (its 512KB video RAM, addressed as 16-bit words) is reached only through
 * KING's data port, which auto-increments the write address after every store.
 *
 * Vendored near-verbatim from doom-pcfx/platform/pcfx.h (engine-agnostic register
 * glue — no Doom dependency). See that file for the full hardware-access-method
 * commentary; kept here unabridged since it documents real hardware quirks that
 * matter for this port too (the Tetsu raster double-read workaround in
 * particular is load-bearing for the triple-buffer presenter in wolf_video.c).
 *
 * ACCESS METHOD: under pcfx-headless (mednafen) the KING index/data registers and
 * the KRAM auto-increment respond to 16-bit *memory-mapped* stores in the
 * 0x80000000 I/O window (0x80000600 = index, 0x80000604 = data). The V810 out.h
 * I/O-port instruction does NOT drive KRAM here, so we use memory-mapped st.h. A
 * memory-mapped st.h is still a single instruction (the base 0x80000000 is held in
 * a register across a loop), so this is exactly the cheap streaming write we want.
 *
 * PERFORMANCE MODEL: a KRAM *seek* (loading the write-address register) is the
 * expensive step. KING only accepts 16-bit writes; a 32-bit register like KRAMWA
 * is written as two 16-bit bus cycles (a single st.w splits into those on the
 * 16-bit bus). Every hot loop must seek ONCE (king_kram_set_cursor) then stream
 * many write_kram() words, letting the hardware auto-increment walk the run. */
#ifndef PCFX_H
#define PCFX_H

#include <stdint.h>
#include <pcfx/tetsu.h>   /* tetsu_get_raster for pcfx_tetsu_raster_stable */

/* ---- KING (HuC6272) index/data ports, memory-mapped at 0x80000600/0604 ---- */
#define PCFX_IO_BASE        0x80000000u
#define KING_PORT_INDEX     (*(volatile uint16_t*)(PCFX_IO_BASE + 0x0600u))
#define KING_PORT_DATA16    (*(volatile uint16_t*)(PCFX_IO_BASE + 0x0604u))
#define KING_PORT_DATA32    (*(volatile uint32_t*)(PCFX_IO_BASE + 0x0604u))

/* KING register indices. */
#define KING_REG_KRAMRA     0x0Cu   /* 32-bit read address + auto-increment  */
#define KING_REG_KRAMWA     0x0Du   /* 32-bit write address + auto-increment */
#define KING_REG_KRAMWD     0x0Eu   /* KRAM data (auto-increments)           */

/* KRAMWA 32-bit format: bits[17:0]=word addr, bits[27:18]=signed 10-bit inc. */
#define KING_KRAM_ADDR_MASK 0x0003FFFFu
#define KING_KRAM_INC_SHIFT 18
#define KING_KRAM_INC_MASK  0x3FFu
#define KING_KRAM_INC1      (1u << KING_KRAM_INC_SHIFT)

/* ---- VCE / Tetsu display status; bit 0x20 = vblank ---- */
#define FXVCE_STATUS        (*(volatile uint16_t*)(PCFX_IO_BASE + 0x0400u))
#define FXVCE_VBLANK_BIT    0x0020u

/* Inline equivalent of libpcfx's tetsu_get_raster() (src/tetsu.S: in.h
 * 0x300[r0] / shr 5 / andi 0x1FF -- 3 instructions, mirrored verbatim here).
 * pcfx_tetsu_raster_stable() below is on the single hottest spin-wait path in
 * the whole program (pcfx_present_poll / pcfx_present_flush / wv_wait_vsync
 * busy-poll for vblank every field); profiling showed the plain jal-out to
 * tetsu_get_raster() cost far more than the 3 instructions it runs -- V810
 * profile (BENCH=1 headless) mapped ~12300 cyc/field (3.4% of a field) and
 * ~700 icache misses/field to that one tiny library function's 32-byte code
 * bucket, i.e. nearly every single call was missing the 1 KB icache because
 * the spin loop and the callee live in different cache lines and the loop
 * calls it back-to-back thousands of times while waiting for the raster
 * window. Inlining removes the jal+jmp[lp] pair AND folds the read directly
 * into the spinning loop's own cache footprint -- no separate call target to
 * miss on. */
static inline __attribute__((always_inline)) unsigned pcfx_tetsu_get_raster_fast(void)
{
    unsigned v;
    __asm__ volatile (
        "in.h 0x300[r0], %0\n\t"
        "shr  5, %0\n\t"
        "andi 0x1FF, %0, %0"
        : "=r"(v) : : "cc");
    return v;
}

/* ---- Stable Tetsu raster read (HuC6261 hardware-bug workaround) ------------
 * The Tetsu raster counter (read from I/O port 0x300 by tetsu_get_raster)
 * has a documented hardware bug: a single read can latch a transitional/bogus
 * value, and mednafen only ever returns the raster from the first OR the last
 * cycle of the read.  The fix (pcfx_7up_notes.txt, "Reading the Tetsu raster
 * position and waiting for the next frame") is to read TWICE and require the two
 * reads to agree, retrying until they do.
 *
 * Every raster-based timing decision (vblank detection for the page flip and the
 * frame clock) MUST read through this helper.  A single bogus read makes vblank
 * detection fire at the wrong scanline; under load that mistimes the page flip
 * and the hardware-sprite SAT/pattern uploads relative to the VDC scanout, so
 * the weapon sprite tears or glitches. */
static inline unsigned pcfx_tetsu_raster_stable(void)
{
    unsigned a = pcfx_tetsu_get_raster_fast();
    /* Two consecutive reads that agree = a coherent value.  They differ only if
     * one caught a mid-transition read (or the raster genuinely stepped a line
     * between them); either way retry.  Bounded so a pathological emulator can
     * never wedge the frame loop — 8 tries is far more than convergence needs. */
    for (unsigned tries = 0; tries < 8u; tries++) {
        unsigned b = pcfx_tetsu_get_raster_fast();
        if (a == b)
            return a;
        a = b;
    }
    return a;
}

/* ---- Where vertical blanking actually is -----------------------------------
 * HuC6261 manual C6261, "Vertical timing": `EVB=22, SVB=262` -- End of Vertical
 * Blank is internal raster 22 and Start of Vertical Blank is 262. The same
 * section states "the active image begins around internal raster 22-24 and ends
 * around 259-261" and "the active region is 240 rasters x 256 dots". So in the
 * 262-line mode this port programs (TETSU_LINES_262):
 *
 *     VERTICAL BLANKING = raster 262 and 0..21   (22 lines)
 *     ACTIVE DISPLAY    = raster 22..261         (240 lines)
 *
 * and the counter's own display-period bit (port 0x300 d15, C6261 2.1.3: "0 =
 * blanking/non-display period") agrees -- it is clear exactly for raster < 22
 * (and 262), plus every hblank.
 *
 * This port -- and doom-pcfx, from which the presenter was vendored -- used to
 * treat "raster >= 240" as vblank and did the page flip, the KING BG0 page/CG/
 * affine reassert, the VCE palette burst and the VDC weapon/text uploads in a
 * [240..258] "window". That window is not blanking at all: rasters 240..258 are
 * ACTIVE DISPLAY lines, specifically screen rows 218..236 -- the bottom of the
 * picture, over the HUD strip and the lower edge of the weapon sprite. So every
 * one of those accesses was made mid-picture, which is precisely what the
 * hardware manuals forbid:
 *   - C6261 2.1.3 (5)/(6) and 6.x: "perform palette RAM reads and writes only
 *     during blanking; active-display access causes screen noise" -- the
 *     yellow/red pickup and damage flashes rewrite all 256 entries at once.
 *   - C6272_1 (23) REG.0F: the KRAM page assignment may only change in vertical
 *     blanking.
 *   - C6272_2 3.6.6: an immediate-effect register written during the display
 *     period disturbs THAT raster -- which covers BG0's CG base, priority
 *     REG.12 and the affine coefficients REG.38..3D, all reasserted per flip.
 * pcfxemu models none of this (it has no palette-noise model and applies KING
 * register writes instantly), which is exactly why the resulting glitch bands
 * showed up only on real hardware, and only on the frames that flash or fade.
 *
 * The Hudson documents are the authority here over the emulator, so the numbers
 * below come from them. Kept as one definition because every raster-timed site
 * in the port has to agree on it. */
#define PCFX_VBLANK_SVB     262u   /* C6261 SVB: first blanked raster          */
#define PCFX_VBLANK_EVB      22u   /* C6261 EVB: first displayed raster        */

/* True while the raster is in VERTICAL blanking. The counter wraps mod 262 in
 * the 262-line mode (so 262 itself is not observed) and mod 263 in the 263-line
 * mode; testing both ends keeps this correct either way. */
static inline int pcfx_raster_in_vblank(unsigned r)
{
    return r >= PCFX_VBLANK_SVB || r < PCFX_VBLANK_EVB;
}

static inline int pcfx_in_vblank(void)
{
    return pcfx_raster_in_vblank(pcfx_tetsu_raster_stable());
}

/* ---- interrupt-atomic KING access -----------------------------------------
 * Silicon-verified (maka/tank3d hardware bring-up, fix2_irq_atomic_king +
 * libpcfx probes 027-029, on the same real hardware this port targets): a
 * firing interval-timer IRQ that lands INSIDE a KING 0x600/0x604
 * register-select/data sequence corrupts the access. pcfxemu performs KING
 * accesses atomically, so the corruption exists only on silicon -- in
 * doom-pcfx it is what garbled the boot-panel text (seek + 3-word bursts,
 * many IRQ hits) while the solid load bar looked fine (corruption inside a
 * run of identical words is invisible). Any multi-write KING sequence that
 * can run with this port's ~70 Hz tic IRQ live must sit between
 * pcfx_irq_save() and pcfx_irq_restore().
 *
 * Full PSW save/restore (not the libpcfx irq_disable helper, which rebuilds
 * PSW from just the ID bit and drops the interrupt-level field).
 *
 * NOT for the per-column renderer inner loops: those are one open write run
 * on a cursor that a stray IRQ cannot re-select, and masking interrupts for
 * a whole frame's worth of them would drop tics. It is for the SHORT
 * multi-register sequences -- page routing, RAINBOW arming, ADPCM voice
 * setup, boot-time bulk fills -- where a single corrupted word changes what
 * the hardware does rather than what one pixel looks like. */
static inline uint32_t pcfx_irq_save(void)
{
    uint32_t psw;
    __asm__ volatile ("stsr psw, %0" : "=r"(psw));
    __asm__ volatile ("ldsr %0, psw" : : "r"(psw | 0x1000u) : "memory");
    return psw;
}
static inline void pcfx_irq_restore(uint32_t psw)
{
    __asm__ volatile ("ldsr %0, psw" : : "r"(psw) : "memory");
}

/* Select a KING register for a subsequent data read/write (out.h to 0x600). */
static inline __attribute__((always_inline)) void king_out_idx(uint16_t reg)
{ __asm__ volatile ("out.h %0, 0x600[r0]" : : "r"(reg)); }
static inline void king_reg_select(uint8_t reg) { king_out_idx(reg); }

/* Stream one 16-bit word to the current KRAM cursor (auto-increments). One out.h
 * — the primitive every drawing inner loop uses. */
static inline __attribute__((always_inline)) void write_kram(uint16_t v)
{ __asm__ volatile ("out.h %0, 0x604[r0]" : : "r"(v)); }

/* Set the KRAM write cursor to `word_addr` with signed word auto-increment `inc`,
 * then select the data register (0xE) so write_kram() streams from there. This
 * mirrors liberis eris_king_set_kram_write: select KRAMWA (0xD), load the 32-bit
 * (addr | incr<<18) with one out.w, then select KRAMWD (0xE). inc=1 for horizontal
 * spans, inc=row-stride for vertical columns. The seek is the ONLY expensive step;
 * do it once per column/span, never per pixel. */
static inline __attribute__((always_inline)) void king_kram_set_cursor(uint32_t word_addr, int inc)
{
    uint32_t v = (word_addr & KING_KRAM_ADDR_MASK)
               | (((uint32_t)inc & KING_KRAM_INC_MASK) << KING_KRAM_INC_SHIFT)
               | (word_addr & 0x80000000u);
    king_out_idx(KING_REG_KRAMWA);
    __asm__ volatile ("out.w %0, 0x604[r0]" : : "r"(v));
    king_out_idx(KING_REG_KRAMWD);
}

/* Point the KRAM write cursor at `word_addr` with +1-word auto-increment. */
static inline void king_kram_write_addr(uint32_t word_addr)
{ king_kram_set_cursor(word_addr, 1); }

/* KRAM write cursor with an explicit hardware page (bit 31). The third
 * framebuffer shares page 1 with RAINBOW and ADPCM; see pcfx_kram.h. */
static inline void king_kram_set_cursor_page(uint32_t word_addr, int inc, int page)
{
    uint32_t v = (word_addr & KING_KRAM_ADDR_MASK)
               | (((uint32_t)inc & KING_KRAM_INC_MASK) << KING_KRAM_INC_SHIFT)
               | (page ? 0x80000000u : 0u);
    king_out_idx(KING_REG_KRAMWA);
    __asm__ volatile ("out.w %0, 0x604[r0]" : : "r"(v));
    king_out_idx(KING_REG_KRAMWD);
}

/* Point the KRAM READ cursor at `word_addr` with signed word auto-increment `inc`
 * (KRAMRA, reg 0x0C) — the read counterpart of king_kram_set_cursor. read_kram()
 * then streams words from it. Read and write cursors are independent, so a
 * read-modify-write can seek the read cursor, read a run, seek the write cursor,
 * and write the run back. */
static inline void king_kram_set_read(uint32_t word_addr, int inc)
{
    uint32_t v = (word_addr & KING_KRAM_ADDR_MASK)
               | (((uint32_t)inc & KING_KRAM_INC_MASK) << KING_KRAM_INC_SHIFT)
               | (word_addr & 0x80000000u);
    king_out_idx(KING_REG_KRAMRA);
    __asm__ volatile ("out.w %0, 0x604[r0]" : : "r"(v));
}

/* Read one 16-bit word from the current KRAM read cursor (auto-increments). The
 * data port (0x0E) is shared with writes; an `in` reads KRAMRA, an `out` writes
 * KRAMWA (mirrors liberis eris_king_kram_read). */
static inline uint16_t read_kram(void)
{
    uint16_t r;
    king_out_idx(KING_REG_KRAMWD);
    __asm__ volatile ("in.h 0x604[r0], %0" : "=r"(r));
    return r;
}

/* General KING register writes: select `reg` (port 0x600), then data (0x604). */
static inline void king_reg16(uint16_t reg, uint16_t val)
{ king_out_idx(reg); __asm__ volatile ("out.h %0, 0x604[r0]" : : "r"(val)); }
static inline void king_reg32(uint16_t reg, uint32_t val)
{ king_out_idx(reg); __asm__ volatile ("out.w %0, 0x604[r0]" : : "r"(val)); }

/* ---- KRAM page assignment (KING register 0x0F) ----------------------------
 * KRAM is two hardware pages of 0x40000 words; this register says, per KING
 * consumer, which page it addresses. Framebuffers 0/1 are on page 0 and
 * framebuffer 2, RAINBOW, and ADPCM occupy disjoint regions of page 1
 * (platform/pcfx_kram.h).
 *
 * Written as a raw 32-bit register store. This is the HuC6272-manual NIBBLE
 * layout: D0 = SCP (SCSI), D4 = BGP (BG), D8 = SOP (ADPCM), D12 = RAP
 * (RAINBOW). libpcfx's king_set_kram_pages() now packs its four arguments the
 * same way -- it used to use a wrong BYTE layout that routed RAINBOW and
 * ADPCM onto the wrong page, which is the reason this raw form exists. The
 * raw form is kept anyway: it is one store of a precomputed constant on a
 * boot-critical path, and the sound-bank loader has to flip only the SCSI
 * nibble around its own CD->KRAM DMA while leaving the rest alone. */
#define KPS_SCSI1    0x0001u   /* SCSI/CD DMA destination page   */
#define KPS_BG1      0x0010u   /* BG planes page                 */
#define KPS_ADPCM1   0x0100u   /* ADPCM playback fetch page      */
#define KPS_RAINBOW1 0x1000u   /* RAINBOW decoder source page    */

/* The steady-state assignment this port runs in: framebuffer/BG and the SCSI
 * DMA on page 0, RAINBOW and ADPCM on page 1. Anything that temporarily
 * re-routes the SCSI engine (a CD->KRAM page 1 load) must restore exactly
 * this, or the next mappack read would land in the sound bank. */
#define KING_PAGES_STEADY (KPS_RAINBOW1 | KPS_ADPCM1)

/* BG normally reads page 0, but the third full-size framebuffer lives on
 * hardware page 1. CD/SCSI helpers must preserve the currently displayed
 * page when they temporarily rewrite REG.0F. */
extern uint32_t g_pcfx_bg_page_bit;
#define KING_PAGES_CURRENT (KING_PAGES_STEADY | g_pcfx_bg_page_bit)

/* Interrupt-atomic: a tic IRQ landing between the 0x600 select and the 0x604
 * data write corrupts the routing on real hardware, and a corrupted REG.0F
 * points the SCSI engine, the RAINBOW decoder or the ADPCM fetch at the wrong
 * KRAM page for as long as it goes unnoticed. */
static inline void king_set_page_setting_raw(uint32_t ps)
{
    uint32_t psw = pcfx_irq_save();
    king_reg32(0x0Fu, ps);
    pcfx_irq_restore(psw);
}

/* ---- KRAM bank geometry ----------------------------------------------------
 * D17 of a KING KRAM address is the A/B BANK select and D16..D0 are KA16..KA0
 * -- there is no A17. KING's auto-increment therefore wraps within a
 * 0x20000-word bank instead of carrying into the next one, so C6272_1 1.3
 * requires that a single CPU or DMA transfer never CROSS word 0x20000. A run
 * that tries to silently wraps back over the start of its own bank rather
 * than failing. Callers that fill or stream a region spanning the boundary
 * must split it at a bank edge (see king_video_init's framebuffer clear). */
#define KRAM_BANK_WORDS   0x20000u
#define KRAM_BANK_MASK    (KRAM_BANK_WORDS - 1u)

/* Words left in `addr`'s bank -- the largest run that may start there. */
static inline uint32_t kram_bank_room(uint32_t addr)
{ return KRAM_BANK_WORDS - (addr & KRAM_BANK_MASK); }

/* Bulk helpers (cursor must already be set). */
static inline void king_kram_stream(const uint16_t *src, int n)
{ for (int i = 0; i < n; i++) write_kram(src[i]); }

static inline void king_kram_fill(uint16_t value, int n)
{ for (int i = 0; i < n; i++) write_kram(value); }

/* Fill `n` words from `addr`, splitting at every 0x20000-word bank edge so the
 * auto-increment never has to carry across one, and holding interrupts off for
 * each run (the seek is a select/data pair; the run itself is one open cursor).
 * Boot/level-transition use only -- a whole-framebuffer fill is ~0x10000 words
 * and the tic clock loses a few counts. */
static inline void king_kram_fill_at(uint32_t addr, uint16_t value, uint32_t n)
{
    while (n) {
        uint32_t run = kram_bank_room(addr);
        uint32_t psw;
        if (run > n) run = n;
        psw = pcfx_irq_save();
        king_kram_set_cursor(addr, 1);
        for (uint32_t i = 0; i < run; i++) write_kram(value);
        pcfx_irq_restore(psw);
        addr += run;
        n    -= run;
    }
}

#endif /* PCFX_H */
