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

/* ---- frame sync (ported from doom-pcfx platform/pcfx_support.c) ------------
 * wolf_video.c grew its own ad-hoc raster spins with a standing TODO asking for
 * doom-pcfx's video_wait_vsync()/video_wait_present_vsync() to be vendored.
 * Here they are, with one correction: doom-pcfx's pair test "raster >= 240",
 * which is the BOTTOM OF ACTIVE DISPLAY, not blanking (see the C6261 EVB/SVB
 * derivation over pcfx_raster_in_vblank() in pcfx.h). These use the real
 * window, so anything a caller does on return -- a VCE palette burst, a KING
 * page flip -- starts at the LEADING EDGE of blanking with the whole 22-line
 * interval ahead of it, instead of somewhere in the middle of the picture.
 *
 * video_wait_vsync() is now the hardware-notes Tetsu raster-boundary wait in
 * asm (platform/pcfx_tetsu_wait.S): wait until the raster is the LAST line of
 * the frame, then wait until it wraps past it. Same leading-edge contract,
 * but it is the notes' exact double-read loop (the Tetsu raster read is buggy
 * and must be read twice until two reads agree), and it is unbounded by
 * design. video_wait_present_vsync() remains a bounded vblank-window spin, so
 * a wedged VCE can stall one present but never hang the frame loop. */

/* Block until the start of the NEXT vertical blank: waits out any blank already
 * in progress first, so back-to-back calls pace one real field each. */
void video_wait_vsync(void);

/* Block only until the raster is INSIDE vertical blanking. A blank already in
 * progress is good enough for work that just needs to be blanking-safe, so this
 * does not burn a whole field the way video_wait_vsync() deliberately does. */
void video_wait_present_vsync(void);

#endif
