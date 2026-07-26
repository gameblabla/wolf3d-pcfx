/* pcfx_present.h — vblank-safe presentation and per-field service hooks.
 *
 * Vendored from doom-pcfx/platform/pcfx_present.h verbatim (engine-agnostic
 * contract; implementation lives in wolf_video.c here instead of
 * i_system_pcfx.c). WV_PresentFrame records the finished frame as PENDING;
 * gameplay can advance CPU-only logic while pcfx_present_poll() waits to flip
 * it and publish the VDC weapon/text uploads inside the Tetsu raster's safe
 * window. WV_BeginFrame waits before the old display page is reused. The
 * cheap poll sites also keep field-rate RAINBOW work serviced.
 *
 * THREADING/HARDWARE CONTRACT: everything here runs on the main thread. Poll
 * sites must only be placed where no KING KRAM cursor run is open (the poll
 * changes the KING register latch, so a write_kram() stream interrupted by it
 * would land in the wrong register) and where no VDC VRAM stream is open.
 * Every drawer seeks its own cursor before streaming, so any point BETWEEN
 * drawn columns/spans/sprites qualifies.
 */
#ifndef PCFX_PRESENT_H
#define PCFX_PRESENT_H

/* Nonzero while a flip is outstanding. Read by the inline gate below;
 * written only by platform/wolf_video.c. */
extern int g_pcfx_present_pend;

/* Nonzero while the RAINBOW floor/ceiling layer wants its per-FIELD re-arm.
 *
 * The re-arm used to live behind g_pcfx_present_pend, inside the flip. That
 * gate is a frame-rate gate, not a field-rate one: Wolf presents well under 60
 * frames a second, so the HuC6271 was being re-armed only on the fields a flip
 * happened to land in and left un-armed on all the others. It needs one arm per
 * field (see rainbow_rearm() in wolf_video.c). So the poll now runs the
 * field-rate work first and unconditionally, and this flag -- not the flip's --
 * is what keeps the gate below cheap when there is nothing to do at all.
 * doom-pcfx made the same split for its sky. */
extern int g_pcfx_rainbow_pend;

/* Execute any outstanding presentation step if the raster is in its window.
 * Cheap no-op when the raster is elsewhere. */
void pcfx_present_poll(void);

/* Block (bounded) until nothing is pending. Called before anything that must
 * not run while a present is outstanding: staging the next frame's weapon SAT,
 * or reusing the buffer about to be overwritten. */
void pcfx_present_flush(void);

/* The per-site gate: one load + branch when nothing is pending. */
static inline void pcfx_present_tick(void)
{
    if (g_pcfx_present_pend | g_pcfx_rainbow_pend)
        pcfx_present_poll();
}

#endif /* PCFX_PRESENT_H */
