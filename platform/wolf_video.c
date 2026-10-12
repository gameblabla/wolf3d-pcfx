/* wolf_video.c -- Wolf3D platform video/input backend for the NEC PC-FX.
 *
 * Adapted from doom-pcfx/platform/i_system_pcfx.c: same KING BG0 8bpp direct-
 * KRAM-write architecture and deferred presenter (two buffers in opposite
 * KRAM banks since 2026-10, see pcfx_kram.h). doom's sky
 * layer became a flat two-colour floor/ceiling here (the rainbow_* section
 * below), and sound lives in its own file -- platform/wolf_sound.c owns the
 * ADPCM voices; this file only owns the KRAM page assignment they share.
 *
 * Screen geometry: the KING BG0 plane is 256x240 (128 KRAM-word columns x 240
 * rows), and Wolf3D's view (WV_VIEW_HEIGHT=208) + VDC HUD strip
 * (WV_HUD_HEIGHT=32) fill it EXACTLY -- unlike doom-pcfx's 240x160 image
 * letterboxed inside the plane, there is no centering margin here, so
 * KFB_X_WORDS/KFB_Y_ROWS are both 0 (see pcfx_kram.h).
 */

#include <stdint.h>

#include <pcfx/king.h>
#include <pcfx/tetsu.h>
#include <pcfx/vdc.h>       /* VDC_REG_CR / VDC_CR_SB / VDC_CR_BB: WV_VdcBlank */
#include <pcfx/contrlr.h>
#include <eris/cd.h>
#include <eris/cdda.h>

#include "pcfx.h"
#include "pcfx_kram.h"
#include "pcfx_mappack.h"   /* wolf_cd_read_kram: this port's CD -> KRAM primitive */
#include "pcfx_present.h"
#include "pcfx_weapon.h"
#include "pcfx_text.h"
#include "wolf_video.h"
#include "wolf_rainbow_floor.h"
#include "wolf_sound.h"     /* WSND_MusicPump: keep CD-DA servicing during the title's blocking fade */
#include "pcfx_time.h"

extern void WallCacheInvalidate(void);

/* Placeholder LBA before the first CD-link pass (see platform/pcfx_mappack.c's
 * comment for why: `cd`'s two-pass build recompiles with -DHAVE_GENERATED_LBAS
 * once the real value exists). */
#ifdef HAVE_GENERATED_LBAS
#include "lbas.h"
#endif
#ifndef BINARY_LBA_SRC_GENERATED_WOLF_RAINBOW_FLOOR_BIN
#define BINARY_LBA_SRC_GENERATED_WOLF_RAINBOW_FLOOR_BIN  1600u
#endif
#ifndef BINARY_LBA_SRC_GENERATED_WOLF_TITLE_BIN
#define BINARY_LBA_SRC_GENERATED_WOLF_TITLE_BIN  1650u
#endif

/* TODO(asset-pipeline): src/generated/wolf_palette.h doesn't exist yet --
 * see wolf_video.h for the assumed contract (WOLF_PALETTE_COUNT,
 * wolf_palette_yuv[]). Included here so this file is otherwise build-ready. */
#include "wolf_palette.h"
#include "wolf_title.h"     /* generated: WOLF_TITLE_WIDTH/HEIGHT/WORDS/BYTES */

/* -------------------------------------------------------------- KING layout */
#define KRAM_CG_UNIT     1024u               /* CG base granularity, in words   */

uint32_t g_pcfx_fb_base;         /* KRAM word address of the current back-buffer's (0,0), see pcfx_kram.h */
uint32_t g_pcfx_bg_page_bit;     /* KPS_BG1 while a page-1 buffer is displayed (none since 2026-10) */

static int s_back_page    = 1;   /* buffer being drawn this frame (0..KFB_NUM_BUFS-1) */
static int s_display_buf  = 0;   /* buffer currently latched for display            */
static int s_pend_buf     = -1;  /* buffer awaiting its flip (deferred present)      */
static int s_mprog_bank   = -1;  /* KRAM bank the resident BG0 microprogram reads   */

/* ------------------------------------------------- VCE palette staging -----
 * C6261 2.1.3 (5), the colour-palette DATA WRITE register (CPW, R02):
 * "writing data to the colour palette RAM DURING DISPLAY shows NOISE ON THE
 * SCREEN". (6), the read register, carries the identical warning. That is the
 * manual's own statement, not an inference.
 *
 * Every palette upload here went straight to the VCE from the game loop, i.e.
 * across live rasters. upload_palette() writes all 256 entries and is called
 * per damage/bonus flash frame (WV_SetPaletteRGB/WV_RestorePalette from
 * UpdatePaletteShifts) and once per step of every fade -- and WV_FadeTo's
 * wv_wait_vsync() deliberately waits the vblank OUT before uploading, so each
 * of those 256-entry bursts landed at the very TOP of active display, the
 * worst possible phase. That is the brief-glitch-lines class seen on console
 * and never in pcfxemu, whose VCE just stores palette writes into an array
 * with no noise model.
 *
 * So stage entries and flush the dirty span inside the vblank window instead:
 * from pcfx_present_poll_body() (the presenter's existing [240..258] window)
 * and from wv_wait_vsync() (the blocking fade path). Redundant entries are
 * dropped, so a steady palette costs nothing. 512 entries covers both the
 * 0..255 game palette and RAINBOW's private window at offset 256; the whole
 * lot is roughly one scanline of out.h writes, against an 18-line window. */
#define WV_VCE_PAL_ENTRIES 512

static uint16_t s_vce_pal[WV_VCE_PAL_ENTRIES];
static uint32_t s_vce_pal_known[WV_VCE_PAL_ENTRIES / 32];
/* lo/hi are global (c11) only so that platform/wolf_poll.S can read them. */
int s_vce_pal_lo = WV_VCE_PAL_ENTRIES;
int s_vce_pal_hi = -1;

/* Replaces every direct tetsu_set_palette() call in this file. */
static inline __attribute__((always_inline)) void wv_set_palette(uint16_t entry, uint16_t yuv)
{
    unsigned i = (unsigned)entry;
    if (i >= WV_VCE_PAL_ENTRIES)
        return;
    if ((s_vce_pal_known[i >> 5] & (1u << (i & 31))) != 0 && s_vce_pal[i] == yuv)
        return;
    s_vce_pal[i] = yuv;
    s_vce_pal_known[i >> 5] |= 1u << (i & 31);
    if ((int)i < s_vce_pal_lo) s_vce_pal_lo = (int)i;
    if ((int)i > s_vce_pal_hi) s_vce_pal_hi = (int)i;
}

/* Push the staged span. ONLY call from inside blanking. CPA (R01)
 * auto-increments on every CPW (R02) access (C6261 2.1.3 (4)), so the address
 * goes out once per RUN and the data streams -- one register select per run
 * instead of tetsu_set_palette's select-pair per entry.
 *
 * Runs, not one span: entries this port has never staged must be SKIPPED, not
 * streamed over. The dirty span routinely straddles the gap between the 0..255
 * game palette and RAINBOW's private entries at 256+ (upload_rainbow_palette
 * touches two of them), and blanket-writing the gap pushed the shadow's initial
 * 0x0000 into VCE entries nobody owns here -- Y=0,U=0,V=0 is a saturated green,
 * which flooded RAINBOW's 128-entry window and washed the menu green. Caught in
 * pcfx-headless; the fix is to break the run at every unknown entry.
 *
 * Interrupt-atomic like every other select/data pair in this port (pcfx.h). */
static __attribute__((noinline)) void wv_palette_flush(void)
{
    int lo = s_vce_pal_lo;
    int hi = s_vce_pal_hi;
    uint32_t psw;
    int i;

    if (hi < lo)
        return;
    s_vce_pal_lo = WV_VCE_PAL_ENTRIES;
    s_vce_pal_hi = -1;

    psw = pcfx_irq_save();
    i = lo;
    while (i <= hi) {
        if ((s_vce_pal_known[i >> 5] & (1u << (i & 31))) == 0) {
            i++;
            continue;
        }
        /* Select CPA once for this run of consecutive known entries. */
        __asm__ volatile (
            "movea 1,r0,r10\n\t"
            "out.h r10,0x300[r0]\n\t"
            "out.h %0,0x304[r0]\n\t"
            "movea 2,r0,r10\n\t"
            "out.h r10,0x300[r0]"
            : : "r"((uint32_t)i) : "r10", "memory");
        do {
            uint32_t c = s_vce_pal[i];
            __asm__ volatile ("out.h %0,0x304[r0]" : : "r"(c) : "memory");
            i++;
        } while (i <= hi && (s_vce_pal_known[i >> 5] & (1u << (i & 31))) != 0);
    }
    pcfx_irq_restore(psw);
}

/* Blocking flush for paths that stage a palette and then do not reach a
 * presenter poll (WV_Init's boot blackout, the tail of a blocking fade ramp).
 *
 * video_wait_vsync(), not "spin until the raster passes some number": the old
 * form returned the instant the raster was already past its threshold, so a
 * call made near the end of the interval pushed a 256-entry burst straight
 * across the following rasters -- the very thing C6261 2.1.3 (5) says puts
 * noise on screen. Waiting for the LEADING edge gives the burst the whole
 * blanking interval (see pcfx_time.h). */
static void wv_palette_flush_in_blank(void)
{
    video_wait_vsync();
    wv_palette_flush();
}

/* ------------------------------------------- KING reconfiguration window ---
 * C6272_1 (24) REG.10 (BG format): immediate-effect, and "change this register
 * while the microprogram is stopped". (31) REG.2C (BG size) is immediate-effect
 * too. (23) REG.0F: the BG page bit may only move in vertical blanking or with
 * MPSW stopped. C6272_2 3.6.6: an immediate-effect register written during the
 * display period disturbs THAT RASTER, and "the image is disturbed while MPSW
 * is 0".
 *
 * WV_TitleShow/WV_TitleHide switch BG0 between 64K and 256-colour at runtime,
 * mid-active-display and with the microprogram running. Route those (and the
 * microprogram downloads) through this window. Counted, because
 * king_bg0_rotate_mprog() is called both standalone and from inside a larger
 * reconfiguration. The blanking wait is deliberately OUTSIDE the IRQ-off
 * region -- spinning up to a field with interrupts masked would stall the tic
 * clock and CD servicing. */
static int s_king_reconfig_depth;

static void king_reconfig_begin(void)
{
    if (s_king_reconfig_depth++ == 0) {
        uint32_t psw;
        /* Leading edge, not "already past a threshold": 3.6.6's "the image is
         * disturbed while MPSW is 0" is only harmless if the whole stopped
         * interval fits inside blanking. */
        video_wait_vsync();
        psw = pcfx_irq_save();
        king_disable_microprogram();
        pcfx_irq_restore(psw);
    }
}

static void king_reconfig_end(void)
{
    if (s_king_reconfig_depth > 0 && --s_king_reconfig_depth == 0) {
        uint32_t psw = pcfx_irq_save();
        king_enable_microprogram();
        pcfx_irq_restore(psw);
    }
}

/* Static-screen (non-gameplay) presentation.
 *
 * The 3D renderer marks each gameplay frame by calling WV_BeginFrame(); every
 * other presenter (title/menu/loading/intermission/text -- all of which just
 * draw once and then spin in an input/blink wait-loop calling VW_UpdateScreen
 * repeatedly WITHOUT redrawing) never does. Rotating the display among three
 * KRAM buffers on those idle presents flips to buffers that don't hold the
 * static image -> visible flicker. Fix: while NOT in a gameplay frame, PIN to
 * a single buffer (no rotation) so the drawn image is always the one shown and
 * the same page is drawn into on the next partial redraw. s_gameplay_frame is
 * armed by WV_BeginFrame and consumed by WV_PresentFrame. */
static int s_gameplay_frame = 0; /* set by WV_BeginFrame for the current frame  */
static int s_static_active  = 0; /* currently pinned to one buffer (see above)  */
static int s_game_pacer_active;
static uint32_t s_game_pacer_deadline;
static unsigned s_game_pacer_remainder;

/* 70 timer periods/second, paced to 30 frames/second:
 *   (20455 * 70) / 30 = 47728 + 1/3 timer ticks per frame.
 * The remainder accumulator makes every three deadlines exact. Rendering may
 * finish early, but presentation calls cannot advance faster than this fixed
 * cadence; the existing vblank presenter quantizes the actual page flip to
 * the next tear-safe field window. */
static void gameplay_pace_30hz(void)
{
    uint32_t now;

#ifdef WOLF_PCFX_UNCAPPED
    /* Dev/benchmark builds (EXTRA=-DWOLF_PCFX_UNCAPPED): let the renderer run
     * as fast as it can so bench/measure.sh reports raw throughput. */
    s_game_pacer_active = 0;
    return;
#endif

    now = pcfx_get_clock_ticks();

    if (!s_game_pacer_active)
    {
        s_game_pacer_active = 1;
        s_game_pacer_remainder = 0;
        s_game_pacer_deadline = now;
    }

    s_game_pacer_deadline += 47728u;
    if (++s_game_pacer_remainder == 3u)
    {
        s_game_pacer_deadline++;
        s_game_pacer_remainder = 0;
    }

    while ((int32_t)(now - s_game_pacer_deadline) < 0)
    {
        pcfx_present_tick();
        now = pcfx_get_clock_ticks();
    }
}

/* 2026-10 (c9, retuned c11): FX-PAD MODE 2 switch = locked frame rate, 30 fps
 * where the scene allows it, a steady 20 where it does not (c7/c8: always 20).
 *
 * Off (default): frames are shown as soon as they are finished, as in c6 --
 * the fastest picture, but a frame may stay up for one, two or three fields
 * depending on the scene. On: every gameplay frame stays up for the same
 * number of fields, two (59.94 / 2 = 30 fps) or three (20 fps), so the
 * motion is even. A lock can only hold a frame back, never make it faster:
 * a frame that takes longer than its slot is shown at the next field, as
 * without the lock.
 *
 * Which cadence: a plain 30 lock in a scene that renders in a bit over two
 * fields alternates two- and three-field frames, which looks worse than a
 * steady 20. So the lock adapts, with hysteresis:
 *   at 30: a frame that missed its two-field slot is a miss; three misses
 *          among the last eight frames drop the lock to 20. One or two slow
 *          frames (a door opening, a burst of gunfire) stay single hitches.
 *          (c9: two misses.)
 *   at 20: when 10 frames in a row (half a second) were ready within 1.75
 *          fields of the previous flip -- a quarter field to spare in a 30
 *          fps slot -- the lock goes back to 30. (c9: 30 frames within 1.5.)
 *   back-off: a drop to 20 within 16 frames of going back to 30 means the
 *          scene is on the edge, and going straight back up would make the
 *          lock itself alternate between 30 and 20. Each such drop doubles
 *          the run needed to go back up (10, 20, 40, then 80 frames); 64
 *          frames held at 30 clear it.
 * MODE 2 switched on, or back to gameplay from a menu or other static
 * screen, starts at 30 with no back-off.
 *
 * Locked to the display, not to the clock: the frame is queued no earlier
 * than N - 0.5 fields after the previous flip (N = 2 or 3) and then flushed,
 * so the flip lands in the vblank of the Nth field. The half-field margin
 * either way absorbs the clock-to-field rate difference and the flip's
 * position inside its vblank window, so the cadence cannot drift.
 *
 * The switch is read wherever the game reads the pad (WV_PollPad, every
 * gameplay frame). DIAG measurement builds keep MODE 2 for their probes. */
#define LOCK_FIELD_TICKS   23908u    /* one field of the 1431818 Hz clock    */
#define LOCK_UP_READY      (LOCK_FIELD_TICKS * 7u / 4u)  /* 1.75 fields       */
#define LOCK_UP_FRAMES     10u       /* in a row, before going back to 30,
                                        doubled per back-off step           */
#define LOCK_DOWN_MISSES   3u        /* misses among the last 8 frames at 30 */
#define LOCK_SHORT_HOLD    16u       /* a drop within this many frames of a
                                        return to 30 backs off              */
#define LOCK_LONG_HOLD     64u       /* frames held at 30 that clear it      */
#define LOCK_BACK_MAX      3u        /* 10 << 3 = 80 frames (4 s at 20)      */

/* Lock state, packed into one word: this build has no BSS to spare (one more
 * word moves the end of RAM -- see src/wl_draw.c's scratch-plane notes). */
#define LOCK_VALID   0x1u            /* s_lock_flip holds a real flip time      */
#define LOCK_SLOW    0x2u            /* cadence: 0 = 2 fields (30), 1 = 3 (20)   */
#define LOCK_BACK_SH 2               /* back-off step, 0..LOCK_BACK_MAX          */
#define LOCK_BACK_M  (3u << LOCK_BACK_SH)
#define LOCK_MISS_SH 8               /* at 30: last 8 frames, bit set = missed  */
#define LOCK_CNT_SH  16              /* at 30: frames held there (to 255);
                                        at 20: frames in a row ready for 30    */
/* Entering the lock: 30, no back-off, and counted as held long enough that
 * a first drop to 20 is not taken for an edge (it isn't a return). */
#define LOCK_ENTRY   (LOCK_SHORT_HOLD << LOCK_CNT_SH)

static int      s_mode2_on;          /* MODE 2 switch, as last read            */
static unsigned s_lock;              /* LOCK_* above                           */
static uint32_t s_lock_flip;         /* clock at the last locked flip          */

/* Holds the frame until its slot; returns how long after the previous flip
 * it was ready (0 when the lock is just starting). */
static uint32_t gameplay_pace_lock(void)
{
    uint32_t t, gap;

    if (!(s_lock & LOCK_VALID))
    {
        s_lock = LOCK_ENTRY;             /* (re)entering the lock: try 30 */
        return 0;
    }
    gap = ((s_lock & LOCK_SLOW) ? 5u : 3u) * LOCK_FIELD_TICKS / 2u;   /* N - 0.5 */
#ifdef WOLF_TEST_LOCKPATTERN
    /* TEST BUILDS ONLY: stand in for a slower renderer -- hold the frame
     * until a scripted time after the previous flip, in 150-frame phases:
     *   0 fast
     *   1 2.3 fields (misses 30)
     *   2 1.85 fields (fits 30, not "ready for 30" by the 1.75-field rule)
     *   3 fast with one 2.3-field frame in 20 (a hitch 30 tolerates)
     *   4 bursts: 12 fast frames, then 4 at 2.3 fields (the edge the
     *     back-off is for)
     *   5 fast (back to 30 after the backed-off run; 64 frames clear it) */
    {
        static unsigned n;
        const unsigned ph = (n / 150u) % 6u;
        uint32_t want = 0;

        if (ph == 1u || (ph == 3u && n % 20u == 0u) || (ph == 4u && n % 16u >= 12u))
            want = LOCK_FIELD_TICKS * 23u / 10u;
        else if (ph == 2u)
            want = LOCK_FIELD_TICKS * 37u / 20u;
        n++;
        while (pcfx_get_clock_ticks() - s_lock_flip < want)
            pcfx_present_tick();
    }
#endif
    const uint32_t ready = pcfx_get_clock_ticks() - s_lock_flip;
    t = ready;
    while (t < gap)
    {
        pcfx_present_tick();
        t = pcfx_get_clock_ticks() - s_lock_flip;
    }
    return ready;
}

/* After the flush: `now` is the clock just after this frame's flip, `ready`
 * what gameplay_pace_lock returned. Picks the next frame's cadence. */
#ifdef WOLF_TEST_LOCKSTATS
/* TEST BUILDS ONLY: [0..4] frames by flip interval in fields (4 = 4+),
 * [5] drops to 20, [6] returns to 30, [7] back-off steps taken,
 * [8..23] at 20: frames by ready time in quarter fields (23 = 3.75+).
 * Read back from a RAM dump. */
volatile uint32_t g_lock_stats[24];
#endif

static void gameplay_lock_adapt(uint32_t now, uint32_t ready)
{
    const uint32_t fields = (now - s_lock_flip + LOCK_FIELD_TICKS / 2u) / LOCK_FIELD_TICKS;
    unsigned st = s_lock;
    unsigned back = (st & LOCK_BACK_M) >> LOCK_BACK_SH;
    unsigned cnt = (st >> LOCK_CNT_SH) & 0xFFu;
#ifdef WOLF_TEST_LOCKSTATS
    const unsigned st0 = st;
    g_lock_stats[fields < 4u ? fields : 4u]++;
    if (st & LOCK_SLOW)
    {
        uint32_t q = ready / (LOCK_FIELD_TICKS / 4u);
        g_lock_stats[8u + (q < 15u ? q : 15u)]++;
    }
#endif

    if (!(st & LOCK_SLOW))
    {
        unsigned miss = ((st >> LOCK_MISS_SH) << 1 | (fields > 2u)) & 0xFFu;
        unsigned x, n = 0;

        for (x = miss; x; x &= x - 1u)
            n++;
        if (n >= LOCK_DOWN_MISSES)                                 /* to 20 */
        {
            if (cnt < LOCK_SHORT_HOLD && back < LOCK_BACK_MAX)
                back++;
            st = (st & LOCK_VALID) | LOCK_SLOW | (back << LOCK_BACK_SH);
        }
        else
        {
            if (cnt < 255u)
                cnt++;
            if (cnt >= LOCK_LONG_HOLD)
                back = 0;
            st = (st & LOCK_VALID) | (back << LOCK_BACK_SH)
               | (miss << LOCK_MISS_SH) | (cnt << LOCK_CNT_SH);
        }
    }
    else if (ready <= LOCK_UP_READY)
    {
        cnt++;
        st = (cnt >= (LOCK_UP_FRAMES << back))
           ? (st & (LOCK_VALID | LOCK_BACK_M))                            /* to 30 */
           : (st & (LOCK_VALID | LOCK_BACK_M)) | LOCK_SLOW | (cnt << LOCK_CNT_SH);
    }
    else
        st = (st & (LOCK_VALID | LOCK_BACK_M)) | LOCK_SLOW;
#ifdef WOLF_TEST_LOCKSTATS
    if ((st & LOCK_SLOW) && !(st0 & LOCK_SLOW)) g_lock_stats[5]++;
    if (!(st & LOCK_SLOW) && (st0 & LOCK_SLOW)) g_lock_stats[6]++;
    if ((st & LOCK_BACK_M) > (st0 & LOCK_BACK_M)) g_lock_stats[7]++;
#endif
    s_lock = st;
}

/* Nonzero while a flip is outstanding (pcfx_present.h contract). */
int g_pcfx_present_pend;

/* BG0 affine setup (priority/rotate-enable + the A/B/C/D/center coefficients,
 * regs 0x38-0x3d). On real PC-FX hardware the KING affine unit does NOT keep
 * this state reliably across frames the way pcfxemu does: the reference
 * maka_apple_pcfx_project's tank3d renderer confirmed (2026-07-21, real
 * PC-FXGA silicon, see hardware_bringup/PCFXEMU_ACCURACY_FIXES.md and
 * memory/pcfx-hardware-vs-emulator-divergences.md) that BG0's affine
 * coefficients must be valid EVERY time the plane is presented, and dumping
 * the commercial title Miraculum showed it rewriting priority reg 0x12
 * (0x1004 affine-enable <-> 0x0000) every vblank rather than once at boot.
 * So this must run once per displayed frame, not just at init -- called from
 * king_set_display_page() below, which executes on every flip. A one-shot
 * init-only write is what looked correct under pcfxemu but left BG0 zoomed/
 * scrambled on hardware.
 *
 * The caller (king_set_display_page) holds interrupts off across this whole
 * sequence. 034 can leave it unguarded because it runs with no interrupt
 * source at all; here it is eight KING select/data pairs executing 60 times a
 * second with the tic IRQ live, over precisely the registers that decide
 * whether BG0 is composited (REG.12) and how it is sampled (0x38-0x3d) --
 * the same exposure pcfx.h documents for the page-routing and RAINBOW-arm
 * sequences. */
static void king_bg0_affine_apply(void)
{
    king_set_bg_prio(KING_BGPRIO_0, KING_BGPRIO_HIDE, KING_BGPRIO_HIDE,
                          KING_BGPRIO_HIDE, 1);

    /* Transpose-undo coefficients for the column-major PACKED KRAM layout
     * (see pcfx_kram.h's top comment for the full derivation). This is the
     * exact recipe libpcfx example 034_king_rotate_bisect uses, which is
     * CONFIRMED on real PC-FX hardware. It supersedes the earlier
     * emulator-derived C=-1 / cylinder / reversed-row scheme (commit
     * 036430f), whose premise -- that the B=C=+1 matrix "bands on real
     * hardware" because it is a reflection -- 034 disproves in practice.
     * The Hudson HuC6272 manual (docs/C6272_English_Markdown) is the
     * authority here over the pcfxemu sampler model.
     *
     * KING's rotated CG fetch addresses the source row-major
     * (addr = srcy*stride + srcx). Our framebuffer (and the title asset)
     * is written column-major (word[x*stride + y>>1] = pixel(x,y)), so the
     * raw fetch already transposes it: display (dst_x,dst_y) reads source
     * pixel (col=srcy, row=srcx). A=0, B=+1, C=+1, D=0 gives srcx=dst_y and
     * srcy=dst_x, i.e. col=dst_x, row=dst_y -- the transpose is undone
     * exactly and the image is upright and unmirrored. The net screen->image
     * map is [[C,D],[A,B]]; its determinant C*B - D*A = +1 (a -1 determinant
     * is a reflection -- the mirrored/seam bug 034's README documents).
     *
     * B=0x0100 (1.0): src_x = dst_y exactly, so EVERY byte of a KRAM word is
     * sampled -- the word's high byte is display row 2k, its low byte row
     * 2k+1 (byte parity: even src_x = high byte). C=0x0100 (1.0): src_y =
     * dst_x, so KRAM row = display column, 1:1. A=D=0 (pure coordinate swap).
     * Center X=Y=127 matches 034; with A=D=0 and X0=Y0 the center is a no-op
     * for this matrix, so it pivots the same as center 0. REG.16=0 selects
     * transparent-paste out-of-area mode (034 + manual); no cylinder wrap is
     * needed because col=dst_x maps all 256 columns 1:1. BG0's
     * width(512)/height(256) size registers (king_set_bg_size below) are
     * UNCHANGED. */
    king_reg16(0x16, 0x0000);   /* transparent-paste outside the main screen */
    king_reg16(0x38, 0x0000);   /* A */
    king_reg16(0x39, 0x0100);   /* B */
    king_reg16(0x3a, 0x0100);   /* C */
    king_reg16(0x3b, 0x0000);   /* D */
    king_reg16(0x3c, 0x007f);   /* center X */
    king_reg16(0x3d, 0x007f);   /* center Y */
}

/* ---- BG0 rotation microprogram --------------------------------------------
 * The 16 microprogram words are NOT two alternative programs. C6272_2 3.6.7.3:
 * "Load the Bank A access microprogram into storage locations 0-7, and the Bank
 * B access microprogram into storage locations 8-F... the BG plane processing
 * section of HuC6272 independently accesses BOTH KRAM banks SIMULTANEOUSLY
 * within one dot cycle", and "a Bank A microprogram directs access to Bank A
 * KRAM, and a Bank B microprogram directs access to Bank B KRAM. The
 * microprogram load location (Bank A/B) also defines the KRAM bank location
 * (A/B) of the CG data for the BG plane whose access is directed by that
 * microprogram data." Slot i is cycle i on bank A; slot 8+i is cycle i on
 * bank B, and both run in the same cycle.
 *
 * For a rotated plane the schedule is fixed. C6272_2 3.6.7.4)(D): "Because the
 * source-image coordinates are recalculated for every dot, EIGHT CG-data
 * accesses must be described (all with offset 0)" -- eight, one per dot of the
 * 8-dot basic cycle -- and Example 35 (3.6.8.4), which the manual calls "the
 * only possible microprogram description for internal dot-sequential format",
 * is eight BG0/ROT/direct/CG0 in ONE bank with NOP in the other. 3.6.8 adds
 * "In all examples, the Bank A and Bank B descriptions can be interchanged":
 * you pick the bank your CG data is in, you do not describe both.
 *
 * Filling all 16 slots with KING_CODE_ROTATE therefore describes SIXTEEN CG
 * accesses for one rotated plane, two per dot, against both banks at once. That
 * is not an expensive-but-valid schedule, it is a malformed one, and 3.6.7.4)(D)
 * says the display will be incorrect when a rotated plane's microprogram
 * conflicts. pcfxemu never sees it: king.c decodes only the 8 slots of the bank
 * its CG base selects and otherwise uses the opcodes for a bus-contention
 * model, so a 16-slot fill renders identically there.
 *
 * 2026-10: the two gameplay buffers now live in OPPOSITE banks (pcfx_kram.h,
 * "bank-alternating double buffer"), precisely so that the eight rotate
 * fetches saturate the bank being DISPLAYED and leave every slot of the bank
 * being DRAWN free for the CPU. So the schedule follows the displayed buffer:
 * eight ROTATE in slots 0-7 (bank A) or in slots 8-F (bank B), NOP in the
 * other eight. king_set_display_page() reloads it whenever the bank changes.
 *
 * Download rules (3.6.7.3 steps 1-5, 3.6.6): REG.13/REG.14 may only be
 * written with MPSW clear, and the picture is disturbed while MPSW is 0. The
 * flip that calls this runs inside vblank (pcfx_present_poll_body), where a
 * stopped microprogram disturbs nothing; the 16 data writes plus the two
 * control writes are far shorter than the [240..258] window. When called from
 * inside an open king_reconfig_begin() window MPSW is already clear and is
 * re-enabled by king_reconfig_end(), so only the data is written then. */
static void king_bg0_rotate_mprog_bank(int bank)
{
    uint16_t prog[16];

    if (bank == s_mprog_bank)
        return;

    for (int i = 0; i < 16; i++) prog[i] = KING_CODE_NOP;
    for (int i = 0; i < 8; i++)  prog[(bank ? 8 : 0) + i] = KING_CODE_ROTATE;

    if (s_king_reconfig_depth == 0)
        king_disable_microprogram();
    king_write_microprogram(prog, 0, 16);
    if (s_king_reconfig_depth == 0)
        king_enable_microprogram();

    s_mprog_bank = bank;
}

/* Boot-time load of the rotation schedule for buffer 0 (bank A), through the
 * shared reconfiguration window so the download lands in blanking. */
static void king_bg0_rotate_mprog(void)
{
    king_reconfig_begin();
    s_mprog_bank = -1;             /* force the download */
    king_bg0_rotate_mprog_bank(0);
    king_reconfig_end();
}

/* Point BG0 (and its sub layer) at the pixel data for framebuffer `page`
 * (0..KFB_NUM_BUFS-1) and give it the matching bank's microprogram. CG base is
 * in 1024-word units (REG.20-REG.2B hold A10 and up; A0..A9 are implicitly
 * zero -- C6272_1 3.3): 0 for buffer 0, 0xC0 for buffer 1 (word 0x30000).
 * A buffer with bit 31 set would select KRAM hardware page 1 through REG.0F;
 * no gameplay buffer does any more, the routing is kept for generality.
 *
 * Callers run this in vblank (the flip) or inside a king_reconfig window
 * (title mode switches); see king_bg0_rotate_mprog_bank() for why. */
static void king_set_display_page(int page)
{
    uint32_t base = pcfx_fb_page_base(page);
    uint32_t cg   = (base & KING_KRAM_ADDR_MASK) / KRAM_CG_UNIT;
    int hwpage = (base >> 31) & 1;
    int bank   = (int)pcfx_fb_page_index(base);
    uint32_t psw;

    psw = pcfx_irq_save();
    g_pcfx_bg_page_bit = hwpage ? KPS_BG1 : 0u;
    king_reg32(0x0Fu, KING_PAGES_CURRENT);
    king_set_bat_cg_addr(KING_BG0, 0, cg);
    king_set_bat_cg_addr(KING_BG0SUB, 0, cg);
    king_bg0_rotate_mprog_bank(bank);
    /* Reassert every flip -- see king_bg0_affine_apply()'s comment above. */
    king_bg0_affine_apply();
    pcfx_irq_restore(psw);
    s_display_buf = page;
}

/* KRAM word base of the buffer currently on screen (see pcfx_kram.h). */
uint32_t pcfx_fb_display_base(void)
{
    return pcfx_fb_page_base(s_display_buf);
}

/* ---------------------------------------------------- RAINBOW floor/ceiling
 * The 3D renderer used to paint floor/ceiling as flat KRAM color writes every
 * column -- every KRAM pixel is a KING register OUT (no CPU framebuffer, see
 * pcfx_kram.h), the V810 profiler's single biggest render-loop cost. Instead,
 * the HuC6271 RAINBOW decoder holds a tiny static palettized-RLE image
 * (src/generated/wolf_rainbow_floor.bin, see tools/gen_rainbow_floor.py) and
 * is composited BEHIND KING BG0: wherever the wall renderer leaves a KRAM
 * pixel at palette index 0 (see KingClear() in src/wl_draw.c), the RAINBOW
 * layer shows through, at effectively zero per-frame CPU cost -- only KING
 * register pokes, not per-pixel writes.
 *
 * The HuC6271 only decodes KRAM data delivered by the KING SCSI/CD-DMA
 * engine -- the CPU KRAM write port (write_kram) does NOT feed it (confirmed
 * the hard way porting doom-pcfx's RAINBOW sky, see its platform/
 * i_system_pcfx.c rainbow_load_cd() comment). So the stream lives on the CD
 * and is DMA'd into KRAM page 1 once at boot; RAINBOW then re-decodes those
 * same resident bytes every field (rainbow_rearm(), a handful of register
 * writes) rather than being re-fed. Only the two palette entries it uses
 * (RAINBOW's own VCE palette bank, offset 256 so it never collides with
 * BG0/VDC's 0..255 palette) are rewritten when the level's ceiling color
 * changes -- see WV_RainbowSetCeiling(). */

/* The KRAM page-assignment bits (KPS_SCSI1 and friends, KING_PAGES_STEADY) and
 * the raw register writer live in pcfx.h -- platform/wolf_sound.c needs them
 * too, to flip the SCSI destination page around its own CD->KRAM bank load.
 *
 * RAINBOW's own VCE palette window: tetsu_set_rainbow_palette(n) points its
 * 128-entry (7-bit index) window at palette_table_cache[n*2 .. n*2+255]; the
 * rest of the game only ever programs entries 0..255 via tetsu_set_palette,
 * so offset 256 is a private range nothing else touches. */
#define RB_PALETTE_OFFSET 256u
#define RB_PAL(i) (uint16_t)(RB_PALETTE_OFFSET + (i))

/* Target colors (indices into the normal 0..255 game palette) most recently
 * given to WV_RainbowSetCeiling, and the RAINBOW-only fade level applied on
 * top of them (see WV_RainbowHide/WV_RainbowFadeIn) -- separate from
 * s_palette_fade/upload_palette below, since RAINBOW's two VCE entries live
 * outside the normal 0..255 palette range and free-run across screens
 * regardless of what the main palette is doing. Starts at fade 0 (hidden)
 * so nothing flashes before the first explicit show. */
static int s_rainbow_ceil_idx  = 0;
static int s_rainbow_floor_idx = 0;
static int s_rainbow_fade      = 0;

/* Non-blocking ramp state for WV_RainbowFadeIn/WV_RainbowFrameTick: advances
 * s_rainbow_fade by one step per ACTUAL DRAWN GAMEPLAY FRAME (WV_RainbowFrameTick
 * is called from CeilFloorPrepareFrame, itself called once per ThreeDRefresh),
 * not per vsync -- a blocking vsync spin here would visibly run over whatever
 * KRAM buffer is currently on screen, which right after PreloadGraphics is
 * still the "NOW LOADING" static buffer (that screen's own fade-out only dims
 * the MAIN 0..255 palette, not RAINBOW's separate VCE range), showing the sky
 * fading in UNDER the stale loading text instead of over real level graphics.
 * Tying the ramp to real render calls instead guarantees it only progresses
 * once gameplay is actually drawing frames. */
static int s_rainbow_ramp_steps = 0;   /* frames left in the active ramp, 0 = none */
static int s_rainbow_ramp_total = 1;   /* total steps of the active ramp          */

/* Both defined below, in the palette-fade section. s_base_yuv is the (possibly
 * flash-tinted) colour table every palette upload reads -- RAINBOW included,
 * so a damage red-shift washes the sky and floor along with everything else. */
static uint16_t fade_yuv(uint16_t c, int level);
static uint16_t s_base_yuv[WOLF_PALETTE_COUNT];
static int      s_palette_fade = WV_PALETTE_FADE_FULL;

static void upload_rainbow_palette(void)
{
    wv_set_palette(RB_PAL(WOLF_RAINBOW_FLOOR_CEIL_INDEX),
                       fade_yuv(s_base_yuv[s_rainbow_ceil_idx], s_rainbow_fade));
    wv_set_palette(RB_PAL(WOLF_RAINBOW_FLOOR_FLOOR_INDEX),
                       fade_yuv(s_base_yuv[s_rainbow_floor_idx], s_rainbow_fade));
}

/* HuC6271 RAINBOW decoder control ports 0x200..0x214 (direct out.b/out.h,
 * NOT the KING register file) -- verbatim from doom-pcfx's rainbow_setup():
 * control=3 is decoder-enable (bit0) + endless horizontal scroll (bit1); we
 * don't scroll (hscroll stays 0) but endless mode is harmless static. */
static void rainbow_hw_setup(void)
{
    uint16_t zero = 0, control = 3;
    __asm__ volatile (
        "out.b %[z],0x200[r0]\n"
        "out.b %[z],0x202[r0]\n"
        "movea -128,r0,r10\n"
        "out.h r10,0x208[r0]\n"
        "out.h %[z],0x20c[r0]\n"
        "out.h %[z],0x210[r0]\n"
        "out.h %[z],0x214[r0]\n"
        "out.h %[c],0x204[r0]\n"
        : : [z] "r" (zero), [c] "r" (control) : "r10", "memory");
}

/* DMA the static floor/ceiling RLE stream from the CD into KRAM page 1, once
 * at boot -- mirrors doom-pcfx's rainbow_load_cd(). */
static void rainbow_load_floor_cd(void)
{
    unsigned bytes = (WOLF_RAINBOW_FLOOR_BYTES + 2047u) & ~2047u;  /* whole CD sectors */
    /* KING SCSI DMA into KRAM page 1; wolf_cd_read_kram() owns the page
     * routing, the D31 verification page bit and the CD-DA notify. */
    wolf_cd_read_kram(BINARY_LBA_SRC_GENERATED_WOLF_RAINBOW_FLOOR_BIN,
                      WOLF_RAINBOW_FLOOR_KRAM_WORD, bytes, 1);
}

/* Arm the RAINBOW decode for one field (KING regs 0x40..0x44). Must be
 * called every field or the transfer state can drift (mirrors doom-pcfx's
 * rainbow_rearm() / "start_rainbow_frame"); cheap -- six register writes,
 * not per-pixel.
 *
 * Interrupt-atomic. Six unguarded select/data pairs run 60 times a second
 * with the tic IRQ live is a standing ~1 ms window over exactly the registers
 * that decide how much of the floor appears: 0x43 is the 5-bit BLOCK COUNT (a
 * corrupted value decodes fewer strips, so the image stops partway), 0x42 the
 * start raster, 0x41 the source address. doom-pcfx's sky hit precisely this;
 * none of it reproduces on pcfxemu, which performs KING accesses atomically. */
static void rainbow_rearm(void)
{
    uint32_t psw = pcfx_irq_save();
    king_reg16(0x40, 0x0000);
    king_reg32(0x41, (uint32_t)WOLF_RAINBOW_FLOOR_KRAM_WORD);
    king_reg16(0x42, (uint16_t)WOLF_RAINBOW_FLOOR_TRANSFER_START);
    king_reg16(0x43, (uint16_t)WOLF_RAINBOW_FLOOR_BLOCK_COUNT);
    king_reg16(0x44, 0x0000);
    king_reg16(0x40, 0x0001);
    pcfx_irq_restore(psw);
}

/* Per-field re-arm gate (pcfx_present.h contract). The floor/ceiling layer is
 * always composited in this port, so this is armed once at init and stays set.
 * See pcfx_present.h for why it exists separately from g_pcfx_present_pend. */
int g_pcfx_rainbow_pend;

/* The window in which an arm is both safe and effective: from the raster at
 * which this field's transfer has finished, to the end of the field. Both
 * bounds are doom-pcfx's, settled on the same silicon.
 *
 * These are NOT widenable, which is worth recording because it looks like they
 * should be. The floor's transfer start raster is 6, so an arm anywhere in the
 * back of the field reads as legal from C6272_1 (27)-(29) alone -- but the
 * HuC6271 does not decode the stream in one burst at raster 6, it decodes it
 * progressively down the field to feed the layer line by line. rainbow_rearm()
 * opens with REG.40 = 0, so arming while that decode is still running aborts
 * it, and the rest of the field loses its floor and ceiling. Measured: moving
 * RAINBOW_RESTART_RASTER to 60 blacked out the ceiling band and the far floor
 * in a static field-2000 capture. 248 is where the decode is reliably done. */
#define RAINBOW_RESTART_RASTER    248u
#define RAINBOW_REARM_LAST_RASTER 261u

/* Exactly one arm per field: none leaves the layer undecoded for that field,
 * two costs KRAM bandwidth for nothing. "A new field has begun" is detected
 * from the raster counter WRAPPING (a lower value than the last one seen)
 * rather than from observing it below RAINBOW_RESTART_RASTER. This is polled,
 * not interrupt-driven, and when a frame spans several fields only a couple of
 * polls land in any one field, so requiring a poll inside a particular
 * sub-range to clear the flag is a race the wrap test does not have: any two
 * polls that straddle a field boundary see it. Never spins -- it is called from
 * the render-phase poll sites, where blocking would cost frame time; a field
 * whose window is missed simply goes un-armed. */
int s_rb_armed_field = 0;          /* global (c11) for platform/wolf_poll.S */
unsigned s_rb_last_raster = 0;

/* pcfx_present_flush()'s copy of this check. pcfx_present_poll() itself is
 * platform/wolf_poll.S (c11), which does the same steps. */
static void rainbow_poll_rearm(unsigned raster)
{
    if (raster < s_rb_last_raster)
        s_rb_armed_field = 0;         /* counter wrapped: a new field began */
    s_rb_last_raster = raster;

    if (s_rb_armed_field ||
        raster < RAINBOW_RESTART_RASTER || raster > RAINBOW_REARM_LAST_RASTER)
        return;
    rainbow_rearm();
    s_rb_armed_field = 1;
}

/* Program RAINBOW's ceiling/floor colors for the current level. Cheap (two
 * VCE palette writes) -- call whenever the ceiling color changes, not
 * per-frame. `ceil_idx`/`floor_idx` are indices into the normal 0..255 game
 * palette (wolf_palette_yuv[]), same as the old flat-fill colors. Re-applies
 * through the current RAINBOW fade level (WV_SceneFadeHide/WV_SceneFadeIn),
 * so this is safe to call while hidden or mid-fade -- it just updates what
 * the layer fades TOWARD, not the fade level itself. */
void WV_RainbowSetCeiling(int ceil_idx, int floor_idx)
{
    if (ceil_idx == s_rainbow_ceil_idx && floor_idx == s_rainbow_floor_idx)
        return;
    s_rainbow_ceil_idx = ceil_idx;
    s_rainbow_floor_idx = floor_idx;
    upload_rainbow_palette();
}

/* See wolf_video.h. Force-reupload the RAINBOW palette and clear the
 * per-field re-arm gate so the next safe poll (inside [248,261], from
 * pcfx_present_poll_body) re-arms the hardware decoder.  Used after
 * resuming from a blocking wait (e.g. the in-game pause handler's
 * IN_Ack()) that skipped per-field re-arm polls.
 *
 * NOT calling rainbow_rearm() directly here: the decoder may be mid-
 * decode at an arbitrary raster position, and stopping it outside the
 * [248,261] window corrupts its internal block/busy state, leaving the
 * layer blank or garbage for several fields (confirmed on pcfxemu). */
void WV_RainbowRefresh(void)
{
    upload_rainbow_palette();
    s_rb_armed_field = 0;
}

/* See wolf_video.h. Blacks out RAINBOW *and* the main 0..255 KING palette
 * together, so a "hidden scene" reads as flat black on both layers, not just
 * RAINBOW -- otherwise BG0 content that's already on screen (or drawn before
 * the next real frame) would still show through at full brightness while
 * only the sky was suppressed. RAINBOW free-runs (rainbow_rearm() every
 * field, unconditionally) regardless of what's on screen, so its last-
 * programmed colors otherwise persist right through static (non-gameplay)
 * screens -- this is what let the previous level's sky bleed through
 * PreloadGraphics' "NOW LOADING" black (BLACK is palette index 0, KING BG0's
 * RAINBOW color-key). Forcing the fade level to 0 makes fade_yuv return flat
 * black regardless of the colors actually programmed, with no need to know
 * or touch them. Also cancels any ramp in progress (see WV_SceneFadeIn) so a
 * hide always wins. WV_SetPaletteFade (below) already does the KING half of
 * this -- reused here rather than duplicated. */
void WV_SceneFadeHide(void)
{
    s_rainbow_ramp_steps = 0;
    if (s_rainbow_fade != 0) {
        s_rainbow_fade = 0;
        upload_rainbow_palette();
    }
    WV_SetPaletteFade(0);
}

/* See wolf_video.h. Arms a ramp from the CURRENT fade level to fully visible,
 * across BOTH RAINBOW and the main KING palette together, over `steps` calls
 * to WV_SceneFrameTick() -- does not itself block or write anything, so it's
 * safe to call before the first real gameplay frame is drawn (the ramp only
 * actually progresses once ThreeDRefresh starts running, via
 * CeilFloorPrepareFrame -> WV_SceneFrameTick each frame). */
void WV_SceneFadeIn(int steps)
{
    if (steps < 1) steps = 1;
    if (s_rainbow_fade >= WV_PALETTE_FADE_FULL) {
        s_rainbow_ramp_steps = 0;
        return;
    }
    s_rainbow_ramp_total = steps;
    s_rainbow_ramp_steps = steps;
}

/* See wolf_video.h. Advances one step of a WV_SceneFadeIn ramp, if one is
 * active; a cheap no-op otherwise (one integer compare). Must be called from
 * somewhere that only runs on actual drawn gameplay frames -- see
 * CeilFloorPrepareFrame() in src/wl_draw.c, the only caller. Drives RAINBOW's
 * two VCE entries and the main 0..255 KING palette from the SAME computed
 * level each step, so both fade in perfectly together rather than the sky
 * lagging (or leading) the walls/HUD. */
void WV_SceneFrameTick(void)
{
    if (s_rainbow_ramp_steps <= 0)
        return;
    {
        int done = s_rainbow_ramp_total - s_rainbow_ramp_steps + 1;
        int level = (WV_PALETTE_FADE_FULL * done) / s_rainbow_ramp_total;
        s_rainbow_fade = level;
        upload_rainbow_palette();
        WV_SetPaletteFade(level);
    }
    s_rainbow_ramp_steps--;
    /* The unblank is left to the next tick's fully-lit check above, so every
     * path back into gameplay goes through the same one rule. */
}

static void rainbow_init(void)
{
    g_pcfx_bg_page_bit = 0;
    king_set_page_setting_raw(KING_PAGES_CURRENT);  /* RAINBOW + ADPCM -> KRAM page 1 up front */
    rainbow_hw_setup();
    rainbow_load_floor_cd();
    tetsu_set_rainbow_palette((uint16_t)RB_PALETTE_OFFSET);
    wv_set_palette(RB_PAL(0), 0x0088);   /* index 0 = RAINBOW's own transparent key; neutral */
    upload_rainbow_palette();   /* s_rainbow_fade starts at 0 -- programs both entries black */
    rainbow_rearm();   /* arm the first field; pcfx_present_poll() re-arms every field after */
    s_rb_armed_field = 1;
    g_pcfx_rainbow_pend = 1;   /* open the per-field re-arm gate (pcfx_present.h) */
}

/* ------------------------------------------------- deferred presentation --
 * (call contract in platform/pcfx_present.h; ported from doom-pcfx's
 * i_system_pcfx.c minus the RAINBOW re-arm branch -- there is no sky here.
 * The action window used to be [240..258], described here and in doom-pcfx as
 * "pure vblank". It is not: per C6261's own EVB=22/SVB=262 vertical timing,
 * rasters 240..258 are ACTIVE DISPLAY -- screen rows 218..236, the HUD strip
 * and the bottom of the weapon sprite. Everything below (the KING page/CG/
 * affine reassert, the VCE palette burst, the VDC pattern/SAT publish) was
 * therefore being issued mid-picture, against three separate manual
 * prohibitions; see pcfx_raster_in_vblank() in pcfx.h for the full derivation
 * and for why pcfxemu shows none of the resulting glitch bands. The window is
 * now the real one: raster 262 and 0..21.
 *
 * Two consequences for the code below. First, blanking is 22 lines rather than
 * the 19 the old window happened to have, but it is now genuinely all usable,
 * so the work is ORDERED shortest-deadline-first and the raster is RE-READ
 * between steps. Second, the RAINBOW arm deliberately does NOT move: REG.40-44
 * are transfer-control registers, not display registers, nothing in C6272_1
 * (26)-(29) restricts them to blanking, and the floor's transfer start raster
 * is 6 -- arming inside blanking would race the very transfer being armed. It
 * keeps its own [248..261] window, which is late enough that the field's
 * transfer is long finished and early enough to beat raster 6 of the next.
 *
 * Frames where no poll site catches the raster in the window still fall
 * through to pcfx_present_flush()'s bounded busy-wait, same as before. */
/* The vblank half of pcfx_present_poll_body(), out of line (c11). The
 * renderer polls every eighth column, about sixty times a frame, and nearly
 * every one of those polls ends at the raster test: the raster is in the
 * picture. pcfx_present_poll() is that first half, in assembly in the hot code
 * layout (platform/wolf_poll.S), so it neither misses in the instruction cache
 * nor evicts the renderer's code each time, as it did from .text. It jumps
 * here, and to pcfx_present_poll_arm() below, for the rest. This half runs
 * about once a frame and stays in .text. pcfx_present_flush() keeps the whole
 * body inline (pcfx_present_poll_body), calling this. Same steps, same order. */
void __attribute__((noinline)) pcfx_present_poll_vblank(void)
{
    /* The page flip goes first. It is short (a dozen KING select/data pairs)
     * and it is the one step with a hard deadline inside the interval: REG.0F
     * is vblank-only (C6272_1 (23)) and the CG base / affine reassert are
     * immediate-effect registers that visibly disturb whatever raster they land
     * on (C6272_2 3.6.6). Doing it before the variable-length palette and VDC
     * work means a long burst can never push it back out into the picture,
     * which is what the old ordering did. */
    if (g_pcfx_present_pend) {
        king_set_display_page(s_pend_buf);
        s_pend_buf = -1;
        g_pcfx_present_pend = 0;
    }

    /* Then the staged VCE palette. C6261 2.1.3 (5): palette RAM writes during
     * display put noise on screen, so this has to be inside the interval too --
     * and it is the burst that actually threatens to outlast it (a pickup or
     * damage flash restages all 256 entries at once, RAINBOW's two on top).
     *
     * RE-READ the raster instead of reusing `r`. `r` was sampled before the
     * flip, and on hardware every KING access costs real time; carrying a stale
     * raster across a variable-length step is how the old body could believe it
     * was still in its window when the beam had already left it. */
    if (s_vce_pal_hi >= s_vce_pal_lo) {
        if (!pcfx_raster_in_vblank(pcfx_tetsu_raster_stable()))
            return;
        wv_palette_flush();
    }

    /* Finally the VDC pattern/SAT publish. Last because it is by far the
     * longest (a changed weapon frame streams thousands of halfwords) and the
     * only step designed to survive overrunning: pcfx_weapon_present() uploads
     * into the INACTIVE pattern bank and publishes the SAT naming it only once
     * both planes are complete, so a missed SATB latch just repeats the
     * previous coherent pair for one field. */
    if (!pcfx_raster_in_vblank(pcfx_tetsu_raster_stable()))
        return;

    pcfx_weapon_present();
    pcfx_text_flush();
}

/* Body of pcfx_present_poll(), forced inline. pcfx_present_flush()'s spin
 * loop below is the hottest call site of this logic in the program -- a
 * BENCH=1 headless profile (see the tetsu_get_raster inlining commit on this
 * same pass) showed pcfx_present_flush() iterating thousands of times per
 * real frame while waiting for the raster to enter the present window, each
 * iteration previously paying a full jal + 3-word stack-frame save/restore +
 * jmp[lp] just to run this ~15-instruction check-and-mostly-return body.
 * Inlining it directly into the flush loop removes that call overhead from
 * the hot path entirely; pcfx_present_poll() itself stays a real function
 * (thin wrapper) for the other call sites (pcfx_present_tick() in
 * pcfx_present.h, and the renderer's every-eighth-column polls), not worth
 * inlining everywhere and duplicating this body's code size at. */
static inline __attribute__((always_inline)) void pcfx_present_poll_body(void)
{
    unsigned r;

    if (!(g_pcfx_present_pend | g_pcfx_rainbow_pend) && s_vce_pal_hi < s_vce_pal_lo)
        return;

    r = pcfx_tetsu_raster_stable();

    /* Field-rate work first and independently of the flip: the RAINBOW decode
     * must be armed once per field (see rainbow_rearm), and hanging it off the
     * flip armed it only once per PRESENTED FRAME. Wolf runs well below 60 fps,
     * so most fields went un-armed. Its window is the tail of active display,
     * which is legal for these registers -- see the block comment above. */
    if (g_pcfx_rainbow_pend)
        rainbow_poll_rearm(r);

    if (!pcfx_raster_in_vblank(r))
        return;

    pcfx_present_poll_vblank();
}

/* The RAINBOW arm, from platform/wolf_poll.S when this field's arm is due
 * (once a field): rainbow_poll_rearm()'s last two steps, then the rest of the
 * body, as pcfx_present_poll_body() goes on after it. */
void __attribute__((noinline)) pcfx_present_poll_arm(unsigned r)
{
    rainbow_rearm();
    s_rb_armed_field = 1;
    if (!pcfx_raster_in_vblank(r))
        return;
    pcfx_present_poll_vblank();
}

#ifdef WOLF_PRESENTPOLL_C
/* The C pcfx_present_poll that platform/wolf_poll.S replaces (c11), for
 * reference and testing: build with -DWOLF_PRESENTPOLL_C to use it instead.
 * pcfx_present_poll_col is the entry for callers that have already found
 * g_pcfx_present_pend | g_pcfx_rainbow_pend nonzero; here it is the same
 * function. */
void pcfx_present_poll(void)
{
    pcfx_present_poll_body();
}
void pcfx_present_poll_col(void) __attribute__((alias("pcfx_present_poll")));
#endif

void pcfx_present_flush(void)
{
    uint32_t spin = 0;
    while (g_pcfx_present_pend && spin++ < 4000000u)
        pcfx_present_poll_body();
}

/* -------------------------------------------------------------- palette ---- */
#define PAL_COUNT WOLF_PALETTE_COUNT

/* s_palette_fade and s_base_yuv are both declared further up, next to
 * upload_rainbow_palette(), their other reader.
 *
 * s_base_yuv is the colours every upload fades FROM. Normally a verbatim copy of the baked
 * wolf_palette_yuv[] table, but WV_SetPaletteRGB() can retint it in place for
 * the engine's full-palette effects (wl_play.c's damage red-shift and bonus
 * white-shift, which rebuild all 256 entries rather than dimming them). Kept
 * separate from s_palette_fade so a flash and a fade compose correctly: the
 * flash decides the colours, the fade decides how bright they are, and
 * upload_palette() below always applies both. Also feeds the RAINBOW
 * floor/ceiling entries (upload_rainbow_palette), so the sky and floor take
 * the same tint as the walls instead of staying stubbornly unflashed.
 * (Declared up with upload_rainbow_palette, its other reader.) */
static int s_base_tinted = 0;   /* 0 = s_base_yuv is the baked table verbatim */

/* Linear per-channel fade of a Y8U4V4 word toward neutral black (0x0088),
 * same shape as doom-pcfx's fade_yuv -- generic Y/U/V interpolation, no
 * per-title reconversion needed since the source table is already baked. */
static uint16_t fade_yuv(uint16_t c, int level)
{
    if (level <= 0)
        return 0x0088;
    if (level >= WV_PALETTE_FADE_FULL)
        return c;

    int y = ((c >> 8) * level + 128) >> 8;
    int u = 8 + (((int)((c >> 4) & 15) - 8) * level) / WV_PALETTE_FADE_FULL;
    int v = 8 + (((int)(c & 15) - 8) * level) / WV_PALETTE_FADE_FULL;
    if (y < 1) y = 1;
    return (uint16_t)((y << 8) | (u << 4) | v);
}

static void upload_palette(void)
{
    for (int i = 0; i < PAL_COUNT; i++)
        wv_set_palette((uint16_t)i, fade_yuv(s_base_yuv[i], s_palette_fade));
}

void WV_SetPaletteFade(int fade)
{
    if (fade < 0) fade = 0;
    if (fade > WV_PALETTE_FADE_FULL) fade = WV_PALETTE_FADE_FULL;
    s_palette_fade = fade;
    upload_palette();
}

/* Analytic RGB888 -> Y8U4V4, the seed step of tools/wolf_assets.py's
 * rgb_to_yuv() with its +/-3 refinement search dropped. The search buys a
 * closer match to the original VGA colour, which is worth doing offline for
 * the one palette the game spends all its time in; it is not worth 49
 * candidate evaluations x 256 entries at runtime for a flash that is on
 * screen for a few frames and is overwhelmingly one hue anyway. The seed
 * alone lands within a step or two of the searched answer, which is
 * imperceptible under a saturated red/white wash. */
static uint16_t rgb_to_yuv_fast(int r, int g, int b)
{
    int y = (77 * r + 150 * g + 29 * b) >> 8;
    int u4 = 8 + (b - y) / 32;
    int v4 = 8 + (r - y) / 18;

    if (u4 < 0) u4 = 0; else if (u4 > 15) u4 = 15;
    if (v4 < 0) v4 = 0; else if (v4 > 15) v4 = 15;
    if (y < 1) y = 1; else if (y > 255) y = 255;

    return (uint16_t)((y << 8) | (u4 << 4) | v4);
}

/* See wolf_video.h. Retints the base palette from an engine-side RGB table,
 * then re-uploads through the current fade level. */
void WV_SetPaletteRGB(const unsigned char *rgb, int stride)
{
    for (int i = 0; i < PAL_COUNT; i++, rgb += stride)
        s_base_yuv[i] = rgb_to_yuv_fast(rgb[0], rgb[1], rgb[2]);
    s_base_tinted = 1;
    upload_palette();
    upload_rainbow_palette();   /* keep the sky/floor in step with the wash */
}

/* See wolf_video.h. Drops any tint and goes back to the baked table, which is
 * a better reproduction of the VGA palette than round-tripping gamepal[]
 * through rgb_to_yuv_fast() would be. Cheap no-op when no tint is active --
 * UpdatePaletteShifts calls the "back to normal" path every frame once a
 * flash has decayed. */
void WV_RestorePalette(void)
{
    if (!s_base_tinted)
        return;
    for (int i = 0; i < PAL_COUNT; i++)
        s_base_yuv[i] = wolf_palette_yuv[i];
    s_base_tinted = 0;
    upload_palette();
    upload_rainbow_palette();
}

/* Blocking step fade, one vsync per step (mirrors doom-pcfx's I_FadePalette_e32).
 * video_wait_vsync() is now vendored from doom-pcfx (platform/pcfx_time.c), so
 * the old hand-rolled "spin until raster >= 240" pair is gone -- along with its
 * two defects: 240 is not blanking (pcfx.h), and a threshold test returns
 * immediately when the raster is already past it, which put a fade step's
 * 256-entry palette burst at an arbitrary point in the picture rather than at
 * the start of an interval with room for it. */
static void wv_wait_vsync(void)
{
    /* Leading edge of the next blank, so this counts as one real field even
     * when called back-to-back, and so everything below has the full interval. */
    video_wait_vsync();

    /* PC-FX: service any page flip still PENDING from before this fade started.
     * WV_PresentFrame only records a finished frame as pending and returns --
     * the actual king_set_display_page() (and s_display_buf update) happens
     * later, from pcfx_present_tick()/pcfx_present_poll() at a cheap call
     * site, whenever the raster is caught inside this exact vblank window.
     * VL_FadeOut's 30-step ramp below has no such call site of its own: it
     * only spins on the raster and writes palette registers, never touching
     * the present queue. A caller that enters a fade with a flip still
     * outstanding (routine -- WV_PresentFrame's own bounded
     * pcfx_present_flush() doesn't guarantee one lands before returning)
     * would have that flip sit unserviced for the whole ~0.5s ramp: the
     * palette dims whatever is ACTUALLY on screen (correctly), but
     * s_display_buf/s_back_page stay stale, so the next static screen's own
     * draws (e.g. LevelCompleted's post-fade clear) land on a page distinct
     * from the one still queued to be shown -- the still-pending OLDER
     * gameplay frame displays first, fading back in under the new screen's
     * own ramp, before the freshly composed page ever gets its turn. Safe to
     * call here: this window is the same one WV_BeginFrame's own
     * opportunistic poll uses, and no KRAM/VDC cursor is open across a pure
     * palette write. */
    pcfx_present_tick();

    /* Blocking ramps (WV_FadeTo, title_fade_step) stage their palette right
     * after this call returns, i.e. at the top of active display -- so push
     * the PREVIOUS step's staged entries out here, inside blanking, where
     * C6261 2.1.3 (5) allows them. The final step of a ramp is flushed by its
     * caller's wv_palette_flush_in_blank(). */
    wv_palette_flush();

    /* No trailing "wait for the interval to end" any more: video_wait_vsync()
     * waits out an in-progress blank itself, so the one-field-per-step cadence
     * a ramp needs is already guaranteed by the next call. */
}

void WV_FadeTo(int target_fade, int steps)
{
    if (steps < 1) steps = 1;
    if (target_fade < 0) target_fade = 0;
    if (target_fade > WV_PALETTE_FADE_FULL) target_fade = WV_PALETTE_FADE_FULL;

    const int start = s_palette_fade;
    if (start == target_fade)
        return;

    /* A fade that DARKENS takes RAINBOW down with it; a fade that brightens
     * leaves RAINBOW alone. Both halves matter.
     *
     * Darkening: this is the fade off a gameplay frame (level exit ->
     * LevelCompleted/Victory, death, menu). The ceiling and floor of that
     * frame are not in the KING plane at all -- they're the free-running
     * RAINBOW layer showing through BG0's index-0 colour key (see
     * rainbow_rearm/KingClear). Ramping only the KING palette faded the walls,
     * sprites and HUD to black while the sky and floor stayed at FULL
     * brightness until the next screen overwrote them.
     *
     * Brightening: static screens deliberately paint index-0 BLACK and rely on
     * RAINBOW being dark behind it (PreloadGraphics' "NOW LOADING", the menu
     * VL_ClearScreen(0) calls). Letting VW_FadeIn light RAINBOW back up would
     * show the previous level's stale sky colour through every one of them.
     * Fading INTO gameplay is not this path anyway -- GameLoop arms
     * WV_SceneFadeIn, which ramps both layers together per drawn frame.
     *
     * So the invariant is: RAINBOW is never brighter than the scene, and only
     * WV_SceneFadeIn ever brightens it. Any ramp in flight is cancelled when
     * we pull RAINBOW down, so a stale one can't resurrect it mid-fade. */
    if (target_fade < s_rainbow_fade)
        s_rainbow_ramp_steps = 0;

    for (int step = 1; step <= steps; step++) {
        wv_wait_vsync();
        s_palette_fade = start + ((target_fade - start) * step) / steps;
        upload_palette();
        if (s_palette_fade < s_rainbow_fade) {
            s_rainbow_fade = s_palette_fade;
            upload_rainbow_palette();
        }
    }
    /* The last step has no following wv_wait_vsync() to flush it. */
    wv_palette_flush_in_blank();
}

/* -------------------------------------------------------------- init ------- */
static void king_video_init(void)
{
    /* KRAM MODE (KING REG.61) -- must be programmed after reset and BEFORE any
     * KRAM access, so this precedes king_init() (which is itself a KRAM
     * access). C6272_1 2.1 step 3; REG.61 is a single 16-bit cell, D15..D1
     * unused, D0 = MOD (0 = 1-Mbit, 1 = 4-Mbit).
     *
     * Nothing in this port ever wrote it, so the console kept whatever the
     * retail BIOS left -- and the doom-pcfx 2026-07-24 hardware burns showed
     * that is 1-MBIT mode. In 1-Mbit mode (Hudson map figure c260c7b9 in
     * libpcfx docs/KING_REGS.md) only words 0x00000..0x0FFFF of each bank are
     * SOLID; 0x10000..0x1FFFF is the DOTTED optional-expansion half and reads
     * back as open bus 0x5555, and 1.3 requires every REG.0F page selector to
     * be zero, so page routing silently does nothing.
     *
     * This port's KRAM map does not survive that. Framebuffer 1 sits at word
     * 0x30000 -- entirely inside bank B's dead half (and the title original
     * at 0x10000 in bank A's). And the RAINBOW
     * floor stream and the ADPCM sound bank both live on page 1, which in
     * 1-Mbit mode is not a place: their writes land back in page 0, i.e. on
     * top of the framebuffers. None of it reports an error.
     *
     * 4-Mbit mode (figure 61476210) makes all of it real: 2 pages x 262144
     * words = 1 MB, per page bank A = 0x00000..0x1FFFF and bank B =
     * 0x20000..0x3FFFF, every 64K block solid, page selectors live. It is not
     * a speed trade -- libpcfx example 024 swept REG.61 on real hardware
     * against a fixed BG schedule and timed 30720 CPU->KRAM halfwords at
     * 26038/26035/26033/26032 ticks for $61 = 0/1/2/3, a 0.023% spread with no
     * bit-0 structure, on a bench that separates microprogram variants by 10%.
     * It is a capacity knob, and the capacity is what buys the speed here:
     * every resident KRAM asset replaces a CD read costing tens of ms.
     *
     * Interrupt-atomic like every other KING select/data pair (pcfx.h). */
    {
        uint32_t psw = pcfx_irq_save();
        king_set_kram_mode(1);          /* 1 = 4-Mbit: 2 pages x 262144 words */
        pcfx_irq_restore(psw);
    }

    king_init();        /* clears all 4 half-pages -- only reaches them in 4-Mbit */
    tetsu_init();

    king_set_bg_mode(KING_BGMODE_256_PAL, 0, 0, 0); /* 8bpp BG0 */
    /* BG0 plane is 512 px wide x 256 tall -- 256 KRAM words per plane row,
     * which is KFB_ROW_WORDS (see pcfx_kram.h). Argument order is
     * (bg, h, w, sub_h, sub_w). The transpose-undo matrix below only ever
     * addresses source column dst_y (<= 239) and source row dst_x (<= 255),
     * so the plane is comfortably larger than the sampled region; this is the
     * geometry maka_apple_pcfx_project runs on real hardware. */
    king_set_bg_size(KING_BG0, KING_BGSIZE_256, KING_BGSIZE_512,
                          KING_BGSIZE_256, KING_BGSIZE_512);
    king_set_scroll(KING_BG0, 0, 0);
    king_set_scroll(KING_BG0SUB, 0, 0);

    /* Page routing: framebuffer on page 0. RAINBOW is routed to page 1 by
     * rainbow_init() (called from WV_Init(), after this) -- no ADPCM. */
    king_set_kram_pages(0, 0, 0, 0);

    /* Microprogram: eight ROTATE ("process rotation", direct CG, offset 0)
     * opcodes in the bank holding the displayed buffer, NOP everywhere else --
     * C6272_2 Example 35, which the manual calls the ONLY possible description
     * for an internal-dot rotated plane. king_bg0_rotate_mprog() above owns the
     * program and its full derivation, including why the previous all-16-slot
     * KING_CODE_ROTATE fill is malformed rather than merely expensive. Loaded
     * here for bank A; all three framebuffer locations use that bank.
     *
     * Note this is also NOT `ROTATE | BG0_CG_offset` (an even older form in
     * this file: 0x20,0x21,0x22,0x23). 3.6.7.2 requires offset 0 on a rotated
     * plane, and that OR'd form only "worked" under pcfxemu, which keys affine
     * purely off the priority-reg rotate bit; real silicon's KING fetch engine
     * needs the exact rotation program or BG0 comes out zoomed/scrambled
     * (confirmed on real PC-FXGA hardware by the maka_apple_pcfx_project tank3d
     * renderer -- see hardware_bringup/PCFXEMU_ACCURACY_FIXES.md item 2 there). */
    king_bg0_rotate_mprog();

    /* BG0 priority/rotate-enable + the A/B/C/D/center affine coefficients
     * (regs 0x38-0x3d). This must also be reasserted every displayed frame,
     * not just here at init -- see king_bg0_affine_apply()'s comment; init
     * still calls it so the very first frame (before any flip) is correct. */
    king_bg0_affine_apply();

    /* KING BG palette bank 0. */
    tetsu_set_king_palette(0, 0, 0, 0);

    /* 262 lines, 5 MHz dot clock (256px wide), 256-color BG0 shown. */
    tetsu_set_video_mode(TETSU_LINES_262, 0, TETSU_DOTCLOCK_5MHz,
                              TETSU_COLORS_256, TETSU_COLORS_16,
                              1, 0, 1, 0, 0, 0, 0);

    /* Clear the two page-0 buffers and the page-1 buffer independently. */
    king_kram_fill_at(0, 0, 2u * KFB_PAGE_WORDS);
    {
        uint32_t psw = pcfx_irq_save();
        king_kram_set_cursor_page(KFB_PAGE_WORDS, 1, 1);
        king_kram_fill(0, KFB_PAGE_WORDS);
        pcfx_irq_restore(psw);
    }

    /* Neutral-black VCE palette until the first real palette upload, so an
     * undefined power-up palette can't flash on real hardware. */
    for (int i = 0; i < 256; i++) wv_set_palette((uint16_t)i, 0x0088);
    /* Nothing presents between here and the first real screen, so push the
     * blackout out now -- inside blanking, per C6261 2.1.3 (5). */
    wv_palette_flush_in_blank();

    king_set_display_page(0);
    s_back_page = 1;
    g_pcfx_fb_base = pcfx_fb_page_base(s_back_page);
}

void WV_Init(void)
{
    /* Frame-rate-independent Wolf tic clock (GetTicks(), see wl_def.h):
     * free-running hardware timer IRQ, not tied to presentation. Started
     * first so nothing (menu polling, IN_UserInput waits) can read a tic
     * count before the clock exists. */
    pcfx_time_init();

    contrlr_pad_init(0);
    contrlr_pad_init(1);   /* port 2: PC-FX mouse, when a combo pack is plugged in */

    king_video_init();

    /* VDC weapon-sprite hardware MUST be initialised BEFORE the final tetsu
     * video-mode set below: vdc_init_5MHz zeroes the VDC display-timing
     * registers, and tetsu must be (re)programmed after that or the
     * composite output blanks (mirrors doom-pcfx's init order). */
    pcfx_weapon_init();    /* two-VDC 256-colour weapon sprites (over the scene) */
    pcfx_text_init();      /* two-VDC 256-colour BG font/HUD tiles (over the scene) */

    /* Layer order (high wins): VDC BG font+HUD tiles(7) > VDC weapon sprites(6)
     * > KING scene BG0(5) > unused KING BG1/2/3(4/3/2) > RAINBOW
     * floor/ceiling(1). BG0's palette index 0 is the color-key: wherever the
     * wall renderer leaves a column's floor/ceiling rows untouched (see
     * KingClear() in src/wl_draw.c), RAINBOW shows through instead of costing a
     * KRAM write. bg_depth = spr_depth = 256 puts picture_mode in both-combine
     * mode: both VDCs combine into 8bpp BG font/HUD tiles (pcfx_text.c) AND
     * 8bpp weapon sprites (pcfx_weapon.c).
     *
     * Every plane gets a DISTINCT priority. This used to be
     * (7,6,5,0,0,0,4) -- BG1, BG2 and BG3 all sharing 0 -- which C6261 R08-R09
     * explicitly forbids ("Assign each plane a unique 3-bit priority from 0
     * through 7... Do not assign the same value to multiple planes"). Priority
     * 0 is not "off" either, it is merely the bottom of the stack; the
     * documented per-plane hide is the CR plane-enable bit, which
     * tetsu_set_video_mode below already clears for BG1/BG2/BG3. doom-pcfx
     * traced a real-hardware compositing artefact to exactly this call shape
     * (its commit be2e9fc) and settled on the same 7/6/5/4/3/2/1 ladder. */
    tetsu_set_priorities(7, 6, 5, 4, 3, 2, 1);
    tetsu_set_video_mode(TETSU_LINES_262, 0, TETSU_DOTCLOCK_5MHz,
                              TETSU_COLORS_256, TETSU_COLORS_256,
                              1, 1, 1, 0, 0, 0, 1);  /* bg7up + spr7up + rainbow on */

    rainbow_init();

    /* Seed the (untinted) base colour table before the first upload -- every
     * palette write from here on goes through s_base_yuv, not the baked table
     * directly, so that WV_SetPaletteRGB can retint it later. */
    for (int i = 0; i < PAL_COUNT; i++)
        s_base_yuv[i] = wolf_palette_yuv[i];
    s_base_tinted = 0;

    WV_SetPaletteFade(0);  /* start black; caller fades in explicitly via WV_FadeTo */
}

/* ------------------------------------------------------------ title screen -
 * The title screen alone shows a full-RGB image (assets/other/title.png,
 * baked by tools/gen_wolf_title.py) via KING_BGMODE_64K -- direct Y8U4V4
 * pixels, no palette lookup -- instead of the 256-colour KING_BGMODE_256_PAL
 * every other screen (menu included) uses. That means the usual
 * palette-index fade (WV_FadeTo/fade_yuv applied to 256 palette entries)
 * can't fade THIS image in/out: there is no palette to fade, the pixels
 * themselves are the colour. So the fade here is fade_yuv() applied to
 * every one of the image's 61440 pixels, per step, streamed straight
 * KRAM-to-KRAM -- the same per-pixel arithmetic the palette fade already
 * uses, just against 61440 words instead of 256.
 *
 * No RAM copy of the source pixels: at 122880 bytes it doesn't fit the
 * link's RAM budget (confirmed -- "PC-FX RAM overflow" with a static
 * buffer that size). Instead the untouched original is DMA'd once into
 * KRAM words 0x10000..0x1FFFF (page 0 bank A's upper half; since 2026-10
 * no framebuffer lives there -- see pcfx_kram.h -- so it is simply free),
 * and every fade step re-reads it from there: KING's read cursor
 * (KRAMRA) and write cursor (KRAMWA) are independent hardware registers
 * (see pcfx_kram.h / king_kram_set_read's comment), so one pass can seek
 * the read cursor to the original and the write cursor to buffer 0 and stream
 * read-transform-write, no reselect between them.
 *
 * This is still far more KRAM traffic per step than a palette fade (65536
 * pixels vs. 256 entries), and it measurably added up: an earlier version
 * that also ran the transform as a separate pass (three loops over the
 * chunk instead of two) made the whole title sequence noticeably sluggish
 * to appear and unresponsive to input, and -- because nothing here pumped
 * CD-DA's deferred play queue (see title_fade_step) -- left the title/intro
 * music sitting queued but silent for the ENTIRE fade instead of starting
 * promptly. Fused to two passes now (read; transform+write together), and
 * WV_TitleShow bails to full brightness the instant a button is pressed
 * instead of always running the whole ramp. */
#define TITLE_ORIGINAL_WORD (1u * KFB_PAGE_WORDS)   /* page 0 bank A, upper half (free) */

/* Chunk size for title_kram_step's read-then-write batches. King's read
 * cursor (KRAMRA) and write cursor (KRAMWA) are independent registers, but
 * both stream through the SAME data port (0x0E) -- king_kram_set_read()
 * and king_kram_write_addr() each reselect it (see king_kram_set_cursor's
 * trailing king_out_idx and read_kram's leading one). The documented-safe
 * shape is "seek the read cursor, read A RUN, seek the write cursor, write
 * the run back" (king_kram_set_read's own comment) -- a per-word
 * read/write/read/write interleave reselects the port every single word
 * instead of once per run, which is untested and not what the primitives
 * were designed for. A small on-stack buffer keeps this a true batch
 * without needing all 61440 words resident at once. The transform is fused
 * into the write pass (not a separate third pass over the chunk) -- one
 * fewer loop's worth of overhead per chunk, which is most of the cost at
 * this size (65536 pixels/step): a plain per-word write alone is only
 * ~8.6 cycles (see pcfx_kram.h), but the surrounding C loop/call overhead
 * dominates when it runs three times instead of two. */
#define TITLE_CHUNK_WORDS 1024u

static int s_title_ready;

/* Stream one fade step: read the untouched original from buffer 1, write
 * fade_yuv(pixel, level) to buffer 0 (BG0's CG base while in title mode),
 * TITLE_CHUNK_WORDS at a time. */
static void title_kram_step(int level)
{
    static uint16_t chunk[TITLE_CHUNK_WORDS];

    for (unsigned base = 0; base < WOLF_TITLE_WORDS; base += TITLE_CHUNK_WORDS)
    {
        unsigned n = WOLF_TITLE_WORDS - base;
        if (n > TITLE_CHUNK_WORDS) n = TITLE_CHUNK_WORDS;

        king_kram_set_read(TITLE_ORIGINAL_WORD + base, 1);
        for (unsigned i = 0; i < n; i++)
            chunk[i] = read_kram();

        king_kram_write_addr(base);
        for (unsigned i = 0; i < n; i++)
            write_kram(fade_yuv(chunk[i], level));
    }
}

/* One fade step: wait a field, keep CD-DA serviced (see the WSND_MusicPump
 * call's comment below), then push the step's KRAM pass. */
static void title_fade_step(int level)
{
    wv_wait_vsync();

    /* PC-FX: WSND_MusicPump() (CD-DA's deferred play/restart queue) is
     * normally pumped once per presented frame from VH_UpdateScreen --
     * title_kram_step()'s ~65536-word KRAM pass never goes through that,
     * so without this, CD-DA music requested before WV_TitleShow (the
     * title/intro tune) sits queued but unplayed for the ENTIRE fade: the
     * screen (and, worse, the audio) both look/sound stuck until control
     * finally returns to a normal VW_UpdateScreen call. Cheap when nothing
     * is queued (one pending-flag check). */
    WSND_MusicPump();

    title_kram_step(level);
}

/* Load title.png's baked YUV data and fade BG0 into it over `steps` steps,
 * switching BG0 to KING_BGMODE_64K (direct 65536-colour) for the duration.
 * Returns 0 (screen left as it was, nothing changed) if the CD read fails --
 * mirrors WSND_Init's policy of a missing/failed asset never blocking boot;
 * the caller falls back to the ordinary 8bpp TITLEPIC path.
 *
 * Bails out to full brightness as soon as any pad button is held, rather
 * than always running the whole ramp -- a player who presses something
 * during the fade-in wants the title NOW, not once a fixed animation
 * finishes; see WV_PollPad's use below. */
int WV_TitleShow(int steps)
{
    if (steps < 1) steps = 1;

    if (!s_title_ready)
    {
        /* Whole CD sectors: the CD->KRAM read does not bound the transfer
         * (see platform/wolf_sound.c's SFX bank load for the same note).
         * Destination is page 0 bank A's upper half (TITLE_ORIGINAL_WORD),
         * so page1 = 0 --
         * 0x10000 words in, 0x10000 words long, i.e. it fills bank A's upper
         * half exactly and never crosses the 0x20000 bank edge. */
        unsigned bytes = (WOLF_TITLE_BYTES + 2047u) & ~2047u;
        if (!wolf_cd_read_kram(BINARY_LBA_SRC_GENERATED_WOLF_TITLE_BIN,
                               TITLE_ORIGINAL_WORD, bytes, 0))
            return 0;
        s_title_ready = 1;
    }

    /* Force display to (and draw into) buffer 0's KRAM words -- unused by
     * anything else this early (before any gameplay/menu frame has run). */
    /* A flip queued by the last static present (to buffer 1) may still be
     * outstanding; the fade's wv_wait_vsync() would execute it mid-title and
     * switch the display to the other bank's buffer (black). Settle it first.
     * Harmless when both buffers held the title, as they did when buffer 1
     * also sat in bank A, so this only became visible with the two-bank map. */
    pcfx_present_flush();
    /* REG.10 (BG format) and REG.2C (BG size) are immediate-effect registers,
     * and REG.10 additionally requires MPSW stopped -- so this whole runtime
     * 8bpp -> 64K switch goes inside one blanking window with the microprogram
     * halted, rather than mid-raster with it running. */
    king_reconfig_begin();
    king_set_display_page(0);

    king_set_bg_mode(KING_BGMODE_64K, 0, 0, 0);
    king_set_bg_size(KING_BG0, KING_BGSIZE_256, KING_BGSIZE_256,
                          KING_BGSIZE_256, KING_BGSIZE_256);
    king_set_bat_cg_addr(KING_BG0, 0, 0);
    king_set_scroll(KING_BG0, 0, 0);

    /* The title generator bakes columns in the same plain column-major order
     * as the gameplay framebuffer, so use the same transpose-undo matrix --
     * the exact setup example 034 runs on real hardware. */
    king_bg0_affine_apply();
    king_reconfig_end();

    /* Pin the static presenter to buffer 0 as well. The caller's wait loop
     * (IN_UserInput) re-presents the static back buffer every iteration to
     * advance the tic clock; with the back buffer still pointing at buffer 1
     * those repeat flips would move the display to the other bank's buffer
     * and the title would vanish. (Unnoticed before the two-bank map, where
     * buffer 1 was the title original at 0x10000 and the flip showed that.) */
    s_back_page = 0;
    g_pcfx_fb_base = pcfx_fb_page_base(0);
    s_static_active = 1;

    for (int step = 1; step <= steps; step++)
    {
        if (WV_PollPad() & WV_PAD_BUTTONS)
        {
            title_fade_step(WV_PALETTE_FADE_FULL);   /* snap straight to full */
            return 1;
        }
        title_fade_step((step * WV_PALETTE_FADE_FULL) / steps);
    }
    return 1;
}

/* Cut the title image to black and restore BG0 to the ordinary packed 8bpp
 * framebuffer mode king_video_init() set up. Safe to call even if
 * WV_TitleShow() returned 0 (no-op: nothing to cut, and the restore below
 * is idempotent with the mode already in place).
 *
 * No fade-out ramp: this used to run the same per-step KRAM pass
 * WV_TitleShow's fade-in does, `steps` times, and even at a reduced step
 * count that made "press a button, get to the menu" feel sluggish rather
 * than the near-instant transition it should be. There's nothing left to
 * bail out of early the way WV_TitleShow bails into the fade-in -- by the
 * time WV_TitleHide runs, the caller has already decided to leave (input
 * seen, or the ambient wait timed out), so there's no reason to spend any
 * more time animating on the way out. king_kram_fill is a hardware
 * constant-fill burst (no per-word read or fade_yuv call, unlike a fade
 * step), so this is close to the cheapest way to blank the two buffers. */
void WV_TitleHide(int steps)
{
    s_title_ready = 0;
    (void)steps;   /* kept for API stability; no longer used for a ramp */

    /* Buffers 0 and 1 just held 16bpp title pixels (display copy and
     * untouched original, if WV_TitleShow ever actually loaded them);
     * zero both back to index 0 before the packed 8bpp interpretation of
     * those same bytes can be read as stray garbage by anything. Safe to
     * do even when !s_title_ready -- both buffers are the boot-time
     * all-zero state already, so this is a harmless no-op fill then.
     * king_kram_fill_at, not the bare king_kram_fill: 2 x KFB_PAGE_WORDS is
     * exactly bank A, and the write cursor's auto-increment must never be
     * asked to carry past word 0x20000 (pcfx.h). */
    king_kram_fill_at(0, 0, 2u * KFB_PAGE_WORDS);

    /* Same immediate-effect / MPSW rules as WV_TitleShow's switch above. */
    king_reconfig_begin();
    king_set_bg_mode(KING_BGMODE_256_PAL, 0, 0, 0);
    king_set_bg_size(KING_BG0, KING_BGSIZE_256, KING_BGSIZE_512,
                          KING_BGSIZE_256, KING_BGSIZE_512);
    king_set_bat_cg_addr(KING_BG0, 0, 0);
    king_set_bat_cg_addr(KING_BG0SUB, 0, 0);
    king_set_scroll(KING_BG0, 0, 0);
    king_set_scroll(KING_BG0SUB, 0, 0);
    king_bg0_affine_apply();   /* restores the packed-transpose coefficients */
    king_reconfig_end();
}

/* -------------------------------------------------------------- VDC blank --
 * The weapon sprites (pcfx_weapon.c) and the font/HUD BG tiles (pcfx_text.c)
 * are composited by the two HuC6270 VDCs from VCE palette banks of their own,
 * NOT from the 0..255 KING palette every fade here drives. So a "fade to
 * black" that only ramps s_palette_fade takes the walls, sprites and floor
 * down to nothing and leaves the weapon and the status bar sitting at full
 * brightness on an otherwise black screen -- which is exactly what a fade off
 * a gameplay frame must not look like.
 *
 * Rather than duplicate the fade ramp across three different palette banks,
 * blank the VDC layers outright for the duration: CR bits 6/7 (sprite-blank /
 * background-blank) gate both chips' output in hardware, cost two register
 * writes, and restore instantly. Callers bracket a fade with blank(1) at the
 * bottom of the fade-out and blank(0) once the next screen has faded back in;
 * see VL_FadeOut/VL_FadeIn in src/id_vl.c and WV_SceneFrameTick above for the
 * gameplay-side re-show. Idempotent, so call sites don't have to track state.
 *
 * CR is written directly rather than through a read-modify-write: it is
 * partly write-only, which is the same reason pcfx_weapon_init/pcfx_text_init
 * set it with a bare vdc_setreg. 0xC0 (SB|BB) is the value both of those
 * settle on, so restoring it here matches boot state exactly. */
static int s_vdc_blanked = 0;

void WV_VdcBlank(int blank)
{
    blank = blank ? 1 : 0;
    if (blank == s_vdc_blanked)
        return;
    s_vdc_blanked = blank;

    for (int chip = 0; chip < 2; chip++)
        vdc_setreg(chip, VDC_REG_CR, blank ? 0 : (VDC_CR_SB | VDC_CR_BB));
}

/* -------------------------------------------------------------- present ---- */
void WV_BeginFrame(void)
{
    /* Leaving a pinned static screen (menu/title/loading) for gameplay: move
     * the back page off-screen before the 3D renderer draws into it, so the
     * first gameplay frame isn't drawn straight onto the visible buffer. */
    if (s_static_active)
    {
        /* With two buffers "the other one" is only free once any pending
         * flip has landed, so settle that first (menu rate: cheap). */
        pcfx_present_flush();
        s_static_active = 0;
        s_back_page = (s_display_buf + 1) % KFB_NUM_BUFS;
        g_pcfx_fb_base = pcfx_fb_page_base(s_back_page);
        KingClear();
    }
    s_gameplay_frame = 1;

    /* Gameplay is drawing, so whatever a fade-out blanked is wanted again --
     * the weapon and the status bar belong to the level, not to the static
     * screen we just came back from. This is deliberately keyed to "a
     * gameplay frame is starting" rather than to any particular fade call:
     * VW_FadeOut has ~30 call sites and there is more than one way back into
     * a level (the scene ramp at level start, PlayLoop's own blocking
     * VW_FadeIn when returning from the menu, the `died` respawn path that
     * fades nothing at all). Pairing the unblank with the one function every
     * one of those must go through makes "blanked forever" unreachable
     * instead of merely unlikely. Costs one compare per frame -- WV_VdcBlank
     * early-outs when the state already matches. */
    WV_VdcBlank(0);

    /* Cheap opportunistic poll: if the previous frame's flip is still pending
     * and the raster happens to already be in its window, service it now
     * instead of waiting for WV_PresentFrame to force it. Safe to call here
     * because nothing has opened a KRAM/VDC VRAM cursor run yet this frame. */
    pcfx_present_tick();
}

#ifdef WOLF_PCFX_BENCH_MAP1
/* Dev/benchmark-only presented-frame counter, read back post-run via
 * `--dump ram` + its known symbol address (v810-nm) to compute the actual
 * presented-frames/elapsed-field ratio for a --frames N headless run --
 * the V810 profile's per-field cycle counts can't distinguish "one frame
 * every field" from "one frame every 3 fields" (see bench/README.md). */
volatile uint32_t g_bench_present_count = 0;
#endif

void WV_PresentFrame(void)
{
    const int page = s_back_page;      /* the page the renderer just drew into */
#ifdef WOLF_PCFX_DIAG
    const int lock = 0;
#else
    const int lock = s_gameplay_frame && s_mode2_on;
#endif
    uint32_t lock_ready = 0;

    if (lock)
    {
        s_game_pacer_active = 0;
        lock_ready = gameplay_pace_lock();
    }
    else
    {
        s_lock &= ~LOCK_VALID;
        if (s_gameplay_frame)
            gameplay_pace_30hz();
        else
            s_game_pacer_active = 0;
    }

#ifdef WOLF_PCFX_BENCH_MAP1
    g_bench_present_count++;
#endif

    /* Ensure the PREVIOUS flip already completed before reusing/naming a new
     * pending buffer -- bounded spin, costs nothing if it's long done. */
#ifndef WOLF_PCFX_BENCH_FREERUN
    pcfx_present_flush();
#endif

    /* Rebuild the VDC HUD/text tilemap for this frame: begin() clears it, then
     * pcfx_hud_frame() (re)places the in-game HUD strip if DrawHUD submitted one
     * this frame -- otherwise the HUD rows blank out, so the bar shows only
     * during gameplay. Done here (every present path, gameplay + menus) so it
     * runs after DrawHUD's submit and before the snapshot below. */
    pcfx_text_begin();
    pcfx_hud_frame();
    pcfx_text_stage();                 /* snapshot the finished VDC text tilemap */
#ifdef WOLF_PCFX_BENCH_FREERUN
    /* MEASUREMENT BUILD ONLY (bench/README.md): flip the moment the frame is
     * finished, without waiting for vblank. The shipping presenter can only
     * flip inside a ~19-raster window once per field, which quantises frame
     * time to whole fields and makes the movement-bench fps a step function --
     * a real 10% cut in render work can leave it unchanged. Flipping freely
     * (and tearing, which is why this is never shipped) makes presented frames
     * per elapsed field a LINEAR measure of renderer cost again. */
    king_set_display_page(page);
    s_pend_buf = -1;
    g_pcfx_present_pend = 0;
    pcfx_weapon_present();
    pcfx_text_flush();
#else
    s_pend_buf = page;
    g_pcfx_present_pend = 1;

    /* The renderer can finish inside the legal [240..258] flip window.  It
     * used to leave that freshly queued page for the next frame's BeginFrame
     * or column poll, guaranteeing that this window was missed even though the
     * completed image and its VDC HUD snapshot are already safe to show.  One
     * opportunistic poll here costs nothing outside that narrow case and lets
     * a sub-field renderer actually sustain one tear-free present per field. */
    pcfx_present_tick();

    /* MODE 2 lock: see the flip through now, note when it happened, and
     * pick the next frame's cadence. */
    if (lock)
    {
        uint32_t now;

        pcfx_present_flush();
        now = pcfx_get_clock_ticks();
        if (s_lock & LOCK_VALID)
            gameplay_lock_adapt(now, lock_ready);
        s_lock_flip = now;
        if (g_pcfx_present_pend)                  /* the flush is bounded */
            s_lock &= ~LOCK_VALID;
        else
            s_lock |= LOCK_VALID;
    }
#endif

    if (s_gameplay_frame)
    {
        /* Two buffers in opposite KRAM banks (pcfx_kram.h): the next frame
         * goes into the other one. Until the flip queued above has executed
         * that buffer is still the one on screen, which is why the renderer
         * must call WV_AwaitBackBuffer() before its first KRAM write of the
         * next frame (it does, after the ray cast). */
        s_back_page = (page + 1) % KFB_NUM_BUFS;
        s_static_active = 0;
    }
    else
    {
        /* Static screen: pin -- keep drawing into the very page we're about to
         * show, so idle re-presents (no redraw) never flip to a stale buffer. */
        WallCacheInvalidate();
        s_back_page = page;
        s_static_active = 1;
    }
    g_pcfx_fb_base = pcfx_fb_page_base(s_back_page);
    s_gameplay_frame = 0;
}

/* Wait until the back buffer may be written: with two buffers the back buffer
 * of frame N+1 is the buffer frame N replaced on screen, and it stays on
 * screen until the flip queued by WV_PresentFrame executes in vblank. The
 * renderer calls this once per frame, after the ray cast and sprite
 * bookkeeping (CPU-only work that overlaps most of the wait) and before the
 * first post is drawn. Bounded spin; a no-op when the flip has already run. */
#ifdef WOLF_AWAIT_STATS
/* Measurement builds (EXTRA=-DWOLF_AWAIT_STATS): how long the renderer
 * actually waits here, in timer ticks (15 V810 cycles each), read back from
 * RAM after a headless run. g_await_calls counts calls, g_await_hits the ones
 * that found a flip still pending. */
volatile uint32_t g_await_ticks, g_await_calls, g_await_hits;
#endif

void WV_AwaitBackBuffer(void)
{
#ifdef WOLF_AWAIT_STATS
    uint32_t t0 = pcfx_get_clock_ticks();
    g_await_calls++;
    if (g_pcfx_present_pend) g_await_hits++;
    pcfx_present_flush();
    g_await_ticks += pcfx_get_clock_ticks() - t0;
#else
    pcfx_present_flush();
#endif
}

/* -------------------------------------------------------------- input ------ */
unsigned WV_PollPad(void)
{
    uint32_t raw = contrlr_pad_read(0);
    unsigned m = 0;
    if (raw & JOY_UP)     m |= WV_PAD_UP;
    if (raw & JOY_DOWN)   m |= WV_PAD_DOWN;
    if (raw & JOY_LEFT)   m |= WV_PAD_LEFT;
    if (raw & JOY_RIGHT)  m |= WV_PAD_RIGHT;
    if (raw & JOY_II)     m |= WV_PAD_FIRE;         /* B */
    if (raw & JOY_I)      m |= WV_PAD_USE;          /* A */
    if (raw & JOY_IV)     m |= WV_PAD_STRAFE_LEFT;  /* X */
    if (raw & JOY_V)      m |= WV_PAD_STRAFE_RIGHT; /* Y */
    if (raw & JOY_III)    m |= WV_PAD_WEAPON_NEXT;  /* C */
    if (raw & JOY_VI)     m |= WV_PAD_WEAPON_PREV;  /* Z */
    if (raw & JOY_SELECT) m |= WV_PAD_RUN;
    if (raw & JOY_RUN)    m |= WV_PAD_MENU;
    if (raw & JOY_MODE1)  m |= WV_PAD_MODE1;
    if (raw & JOY_MODE2)  m |= WV_PAD_MODE2;
    s_mode2_on = (raw & JOY_MODE2) != 0;   /* 30/20 fps lock, see WV_PresentFrame */
#ifdef WOLF_TEST_MODE2_ON
    s_mode2_on = 1;                        /* TEST BUILDS ONLY: lock always on   */
#endif
    return m;
}
