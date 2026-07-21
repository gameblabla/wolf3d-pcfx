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

## Important caveat for A/B comparisons

Player movement speed is `tics`-based (`CalcTics()`/`GetTimeCount()`, tied to
`PCFX_TicsCounter`, bumped once per *presented* frame -- see wl_main.c). A
genuinely faster renderer completes more presented frames within the same
fixed `--frames N` field count, so a faster build reaches a measurably
*different* (further-along) gameplay state by the same field number than a
slower build given the identical input script. This is expected and correct
(the same reason two real Wolf3D sessions at different framerates end up in
different spots for the same button-press timeline) -- it is NOT a rendering
bug, but it does mean comparing `--commands`-driven screenshots between
before/after builds at a fixed frame count is comparing two different scenes,
not a valid regression check.

The valid regression check is a **static** run (no `--commands`, or a run
that never presses a button): both builds render the exact same fixed
geometry every field, so `--screenshot` output must be pixel-identical.
That's what was actually used to verify each optimization below (confirmed
identical at fields 1400/2000/3000/3500 for the 3D view; the only observed
difference anywhere was the player-face HUD portrait's blink-cycle position
at later fields, again a consequence of more presented frames/tics
happening in the same field count, not a rendering defect -- see the git
log for this pass for the actual before/after screenshots checked).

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
