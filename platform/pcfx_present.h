/* pcfx_present.h — deferred (poll-serviced) presentation for gameplay frames.
 *
 * Vendored from doom-pcfx/platform/pcfx_present.h verbatim (engine-agnostic
 * contract; implementation lives in wolf_video.c here instead of
 * i_system_pcfx.c). With the deferred presenter, WV_PresentFrame does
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

/* Back-buffer gate (2026-10, two buffers in opposite KRAM banks -- see
 * pcfx_kram.h). After a present, the new back buffer is the one still on
 * screen until that flip executes, so nothing may write it before then. One
 * load + branch when no flip is pending; otherwise waits for the flip. Must
 * only be called where no KRAM cursor run / VDC VRAM stream is open (same rule
 * as every other poll site). */
static inline void pcfx_present_await_backbuffer(void)
{
    if (g_pcfx_present_pend)
        pcfx_present_flush();
}

/* Renderer-column poll, sampled every eight columns.
 *
 * The RAINBOW re-arm window is 14 rasters and the page-flip window is 19
 * ([240..258], see wolf_video.c), while eight ray-cast columns take well under
 * either -- around six rasters at 40 fps and fewer as the renderer gets
 * faster -- so both windows are still caught with margin.
 *
 * The flip used to be checked at EVERY column. That made the raster read the
 * program's single most-executed I/O access: a flip is outstanding from
 * WV_PresentFrame until the next vblank, i.e. across most of the frame's
 * columns, so nearly every column paid a stable (double) `in.h 0x300` plus the
 * call merely to learn the raster was still in the visible area. Sampling both
 * services on the same eighth-column phase collapses that to one poll per eight
 * columns without widening the worst-case latency past either window. */
static inline void pcfx_present_tick_column(unsigned x)
{
    if ((x & 7u) == 0 && (g_pcfx_present_pend | g_pcfx_rainbow_pend))
        pcfx_present_poll();
}

#endif /* PCFX_PRESENT_H */
