/* pcfx_time.h — IRQ-driven Wolf tic clock.
 *
 * Ported from doom-pcfx/platform/pcfx_time.h: an interval-timer IRQ bumps a
 * counter at a fixed real-time rate, independent of how long rendering takes.
 * Wolf's engine wants tics at 70 Hz (see PollControls' demo timing in
 * src/wl_play.c), so the timer is programmed to fire at exactly that rate and
 * the IRQ counts tics directly -- see pcfx_time.c for why the old ~1 kHz
 * millisecond clock was a measurable (15% of all cycles) BIOS-dispatch cost.
 */
#ifndef PCFX_TIME_H
#define PCFX_TIME_H

#include <stdint.h>

/* Wolf tics (70 Hz) since pcfx_time_init, incremented by the interval-timer
 * IRQ (pcfx_time.c). Real-time regardless of frame rate. */
extern volatile uint32_t g_tic_irq;

/* Install the interval-timer IRQ and start the tic clock. Call once at
 * startup, before anything reads GetTicks(). */
void pcfx_time_init(void);

/* Wolf tic clock: 70 Hz, monotonic and frame-rate independent -- this is what
 * GetTicks() reads. */
static inline uint32_t pcfx_get_tics(void) { return g_tic_irq; }

/* Monotonic timer ticks at CPUclk/15 (~1.431818 MHz), combining the 70 Hz
 * overflow count with the timer's current down-counter. */
uint32_t pcfx_get_clock_ticks(void);

#endif
