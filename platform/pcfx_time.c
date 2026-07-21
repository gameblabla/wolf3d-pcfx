/* pcfx_time.c — IRQ-driven millisecond clock.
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
 * Only the interval Timer (V810 IRQ level 9 / mask bit d6) is unmasked here.
 */
#include <stdint.h>

#include "pcfx_time.h"

#include <pcfx/v810.h>
#include <pcfx/timer.h>

#define PCFX_TIMER_PERIOD 1432          /* 1432 / 1.4318 MHz ~= 1.0001 ms */

volatile uint32_t g_ms_irq = 0;         /* milliseconds since pcfx_time_init */

__attribute__((noinline)) static void tick_ms(void) { g_ms_irq++; }

__attribute__((interrupt)) void pcfx_timer_irq(void)
{
    timer_ack_irq();
    tick_ms();
}

void pcfx_time_init(void)
{
    g_ms_irq = 0;
    irq_set_mask(0x7F);                          /* mask every maskable source  */
    irq_set_raw_handler(0x9, pcfx_timer_irq);    /* level 9 = interval Timer     */
    timer_init();
    timer_set_period(PCFX_TIMER_PERIOD);
    timer_start(1);                          /* 1 = raise an IRQ on expiry   */
    irq_set_mask(0x3F);                          /* enable Timer only (d6=0)      */
    irq_set_level(8);                            /* accept maskable levels >= 8   */
    irq_enable();
}

/* Monotonic 70 Hz Wolf tic from the ms clock: ms*7/100 (exact; 32-bit, no
 * libcall; ms*7 wraps only past ~7 days). */
uint32_t pcfx_get_tics(void)
{
    return (g_ms_irq * 7u) / 100u;
}
