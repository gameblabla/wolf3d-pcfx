/* pcfx_time.c — IRQ-driven Wolf tic clock (70 Hz).
 *
 * Ported from doom-pcfx/platform/pcfx_support.c. Wolf's engine previously
 * derived its tic counter (wl_main.c PCFX_TicsCounter) from a plain ++ in
 * VH_UpdateScreen(), i.e. one tic per presented frame. That ties game speed
 * directly to render frame rate: any time a frame takes longer than a field
 * to draw, the game doesn't fall behind in tics the way it should -- it just
 * runs in slow motion, since "elapsed time" was actually "frames presented".
 * doom-pcfx hit the exact same bug (see its pcfx_support.c comment) and
 * fixed it with a free-running hardware interval-timer IRQ that can't miss
 * ticks regardless of frame rate. This is the same fix for Wolf.
 *
 * 2026-07-22, IRQ-RATE CUT (measured, big): this clock used to fire at
 * ~1 kHz and count MILLISECONDS, with pcfx_get_tics() converting ms->tics as
 * (ms*7)/100. Nothing in this port ever wanted sub-tic resolution -- Wolf's
 * whole engine clock, including the SDL_GetTicks()/GetTicks() compat macros
 * in src/wl_def.h, is in 70 Hz tics -- but every one of those ~1000 IRQs/s
 * was dispatched through the PC-FX BIOS's interrupt vector table, which is
 * FAT: a V810 headless profile of the movement benchmark attributed
 * 241,610,892 cycles (15.5% of ALL cycles in the run, 79.4M instructions =
 * ~1100 instructions per IRQ) to non-RAM PCs, i.e. BIOS ROM, and that figure
 * was identical across builds whose renderers differed wildly -- a constant
 * background cost proportional only to the IRQ rate. 18k instructions/field
 * / 16.7 IRQs-per-field = the BIOS dispatch, not our handler (which is three
 * instructions).
 *
 * So the timer now runs at exactly the tic rate: one IRQ per Wolf tic, 70 Hz
 * instead of 1000 Hz, and the handler increments the tic counter directly
 * (no ms->tic division, and no risk of the (ms*7)/100 conversion's jitter).
 * That deletes ~93% of the BIOS interrupt traffic. Timing semantics are
 * unchanged at the only resolution the engine ever observes: pcfx_get_tics()
 * still returns a monotonic, frame-rate-independent 70 Hz tic count.
 *
 * Only the interval Timer (V810 IRQ level 9 / mask bit d6) is unmasked here.
 */
#include <stdint.h>

#include "pcfx.h"          /* pcfx_in_vblank (C6261 EVB/SVB window) */
#include "pcfx_time.h"

#include <pcfx/v810.h>
#include <pcfx/timer.h>

/* platform/pcfx_tetsu_wait.S -- raster-boundary frame wait (see above). */
extern void pcfx_tetsu_wait_frame(void);

/* The interval timer counts at CPUclk/15 = 21477270/15 = 1431818 Hz, and its
 * period register is 16-bit (1..65535, see libpcfx pcfx/timer.h). One Wolf
 * tic is 1/70 s: 1431818/70 = 20454.5 -> 20455 (70.0 Hz to within 0.003%). */
#define PCFX_TIMER_PERIOD 20455

volatile uint32_t g_tic_irq = 0;        /* Wolf tics (70 Hz) since pcfx_time_init */

__attribute__((noinline)) static void tick_tic(void) { g_tic_irq++; }

__attribute__((interrupt)) void pcfx_timer_irq(void)
{
    timer_ack_irq();
    tick_tic();
}

void pcfx_time_init(void)
{
    g_tic_irq = 0;
    irq_set_mask(0x7F);                          /* mask every maskable source  */
    irq_set_raw_handler(0x9, pcfx_timer_irq);    /* level 9 = interval Timer     */
    timer_init();
    timer_set_period(PCFX_TIMER_PERIOD);
    timer_start(1);                          /* 1 = raise an IRQ on expiry   */
    irq_set_mask(0x3F);                          /* enable Timer only (d6=0)      */
    irq_set_level(8);                            /* accept maskable levels >= 8   */
    irq_enable();
}

uint32_t pcfx_get_clock_ticks(void)
{
    uint32_t before, after;
    unsigned counter;

    do
    {
        before = g_tic_irq;
        counter = (unsigned)timer_read_counter();
        after = g_tic_irq;
    }
    while (before != after);

    return before * PCFX_TIMER_PERIOD
         + (PCFX_TIMER_PERIOD - counter);
}

/* ---- frame sync ------------------------------------------------------------
 * video_wait_vsync() is the hardware-notes raster-boundary wait
 * (platform/pcfx_tetsu_wait.S: pcfxTetsuWaitFrame, adapted from the 7up notes
 * "Reading the Tetsu raster position and waiting for the next frame"). It
 * waits for the counter to be on the LAST raster of the frame and then for it
 * to leave that raster -- i.e. the wrap into the next frame -- so back-to-back
 * calls pace one real field each and return on the LEADING edge of blanking.
 * Note it is deliberately NOT bounded: it is the notes' exact loop, and the
 * raster always advances while the VCE runs. video_wait_present_vsync() below
 * keeps a bound (it only needs "somewhere in blanking", and a wedged VCE
 * should stall it one frame, not wedge the game).
 *
 * Interrupts stay enabled -- these can wait up to a whole field and the 70 Hz
 * tic clock above must keep running across that. */
#define PCFX_VSYNC_SPIN_LIMIT 2000000u

void video_wait_vsync(void)
{
    pcfx_tetsu_wait_frame();
}

void video_wait_present_vsync(void)
{
    uint32_t spin = 0;
    if (pcfx_in_vblank())
        return;
    while (!pcfx_in_vblank() && spin++ < PCFX_VSYNC_SPIN_LIMIT) { }
}
