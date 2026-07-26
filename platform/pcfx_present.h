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

/* Renderer-column poll. A pending flip still gets checked at every safe site;
 * RAINBOW-only service is sampled every eight columns. At 512x256, eight
 * ray-cast columns consume less than the 14-raster RAINBOW re-arm window even
 * at the 20 fps target, while avoiding hundreds of raster reads and calls per
 * frame merely to discover that the field has not changed. */
static inline void pcfx_present_tick_column(unsigned x)
{
    if (g_pcfx_present_pend ||
        (g_pcfx_rainbow_pend && (x & 7u) == 0))
        pcfx_present_poll();
}

#endif /* PCFX_PRESENT_H */
