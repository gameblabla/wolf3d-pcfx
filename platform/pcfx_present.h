/* pcfx_present.h — deferred (poll-serviced) presentation for gameplay frames.
 *
 * Vendored from doom-pcfx/platform/pcfx_present.h verbatim (engine-agnostic
 * contract; implementation lives in wolf_video.c here instead of
 * i_system_pcfx.c). With the triple-buffered presenter, WV_PresentFrame does
 * not spin for the raster: it records the finished frame as PENDING and
 * returns, and the flip + VDC weapon/text uploads are executed by
 * pcfx_present_poll() from cheap call sites (main loop, tic wait) whenever the
 * Tetsu raster happens to be inside the safe window.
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

/* Nonzero while a flip (+re-arm) is outstanding. Read by the inline gate below;
 * written only by platform/wolf_video.c. */
extern int g_pcfx_present_pend;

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
    if (g_pcfx_present_pend)
        pcfx_present_poll();
}

#endif /* PCFX_PRESENT_H */
