/* pcfx_time.h — IRQ-driven millisecond clock.
 *
 * Ported from doom-pcfx/platform/pcfx_time.h: an interval-timer IRQ bumps a
 * millisecond counter every ~1 ms, independent of how long rendering takes.
 * Wolf's engine wants tics at 70 Hz (see PollControls' `(ms * 7) / 100`
 * demo-timing conversion in src/wl_play.c), so this header also exposes
 * pcfx_get_tics() which derives 70 Hz tics from that real clock.
 */
#ifndef PCFX_TIME_H
#define PCFX_TIME_H

#include <stdint.h>

/* Milliseconds since pcfx_time_init, incremented by the ~1 ms interval-timer
 * IRQ (pcfx_time.c). Real-time regardless of frame rate. */
extern volatile uint32_t g_ms_irq;

/* Install the interval-timer IRQ and start the ms clock. Call once at
 * startup, before anything reads GetTicks(). */
void pcfx_time_init(void);

/* Wolf tic clock: 70 Hz, derived from the real ms IRQ clock (ms*7/100).
 * Monotonic and frame-rate independent -- this is what GetTicks() reads. */
uint32_t pcfx_get_tics(void);

#endif
