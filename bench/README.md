# Benchmark harness (WOLF_PCFX_BENCH_MAP1 / BENCH=1)

`make BENCH=1 cd` builds a CD image that boots straight into E1M1 gameplay
(no menu navigation) via `WOLF_PCFX_BENCH_MAP1` (see src/wl_main.c). Off by
default; normal `make cd` is unaffected.

`movement.cmds` is a pcfxemu headless `--commands` script: forward movement,
both strafe directions, and turning across fields 1350-4350 (gameplay is
on-screen by ~field 1300 with `--auto-run`).

Baseline profiling run (before either optimization in this pass):

    cd pcfxemu && make -f Makefile.headless PROFILE=1 PRGNAME=pcfx-headless-prof
    ./pcfx-headless-prof --bios-dir ~/.pcfxemu --auto-run --frames 4350 \
        --commands ../bench/movement.cmds ../bench/wolf_pcfx_bench.cue

See baseline_profile.txt for the full report.

## Historical caveat for A/B comparisons (fixed -- see below)

Player movement speed is `tics`-based (`CalcTics()`/`GetTimeCount()`). Prior
to the frame-rate-independence fix, `GetTicks()` read `PCFX_TicsCounter`,
which was bumped once per *presented* frame (see wl_main.c) rather than by
real elapsed time. That tied game speed directly to render speed: a
genuinely faster renderer completed more presented frames within the same
fixed `--frames N` field count, so a faster build reached a measurably
*different* (further-along) gameplay state by the same field number than a
slower build given the identical input script. Comparing `--commands`-driven
screenshots between before/after builds at a fixed frame count was therefore
comparing two different scenes, not a valid regression check.

`GetTicks()` now reads a free-running hardware interval-timer clock
(`platform/pcfx_time.c`, `pcfx_get_tics()`) that advances by real elapsed
time regardless of render speed -- the same fix doom-pcfx already had. A
fixed `--frames N` field count now corresponds to the same fixed amount of
game time on every build, so `--commands`-driven runs are now directly
comparable across builds; the static-run caveat below is no longer the only
valid regression check, though it's still useful for a pixel-exact geometry
diff since it removes tic-count drift entirely.

The valid regression check is a **static** run (no `--commands`, or a run
that never presses a button): both builds render the exact same fixed
geometry every field, so `--screenshot` output must be pixel-identical.
That's what was actually used to verify each optimization below (confirmed
identical at fields 1400/2000/3000/3500 for the 3D view; the only observed
difference anywhere was the player-face HUD portrait's blink-cycle position
at later fields, again a consequence of more presented frames/tics
happening in the same field count under the old counter, not a rendering
defect -- see the git log for this pass for the actual before/after
screenshots checked).

Also note: `Cycles attributed` in the V810 profile is ~357840/field
(~99.97% of a field) in *every* run regardless of code changes. The engine
busy-spins until vsync (`present_spin_to()` / raster-polling loops in
platform/wolf_video.c) to stay field-rate locked, so total elapsed cycles
per field is a hardware-clock constant, not a measure of rendering
efficiency here. The renderer-specific hot-loop cost (V810 profile's
per-32-byte-bucket cycle breakdown, mapped to symbols via `v810-nm`/
`v810-objdump`) is the metric that actually reflects an optimization's
effect; freed cycles show up as more spin-wait, not a smaller field-cycle
total.
