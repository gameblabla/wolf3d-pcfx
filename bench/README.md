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
total. **This only holds once a frame's real work fits in a single field.**
Right now it doesn't (see below) -- the game is well below the field-rate
ceiling, so this pass measures real fps directly instead (see next
section).

## Measuring real fps: `g_bench_present_count`

The V810 profile's per-field cycle totals can't tell "one frame every
field" apart from "one frame every 7 fields" -- both spend ~357840
cycles/field, because that number is just the field's real-time length,
not a measure of how much of it was useful work vs. spin-wait. To measure
actual presented-frames-per-elapsed-field (i.e. real fps), platform/
wolf_video.c's `WV_PresentFrame()` increments a `WOLF_PCFX_BENCH_MAP1`-only
global, `g_bench_present_count`, once per presented frame. Read it back
post-run with `--dump ram FILE`, look up its address with `v810-nm
build/wolf_pcfx.elf | grep g_bench_present_count` (the address moves
between builds -- re-check it every time), then read the little-endian
uint32 at that byte offset into the dumped 2 MB RAM image.

Diffing two `--dump ram` runs at different `--frames N` (e.g. 1300 and
4350) and dividing by the elapsed field count gives presented-frames per
field for that window; multiply by the field rate (59.94 Hz NTSC) for fps.
A **static** run (no `--commands`) is the lower-noise A/B signal for this
too, same as for screenshots -- deterministic scene every run, so the
present-count delta isn't muddied by CD-access/SCSI-poll timing jitter
that a `--commands` movement run can pick up near a present's raster-window
boundary (observed: a `--commands` run showed a same-ballpark-but-noisier
delta than the matched static run for the same code change).

Measured baseline (pre this pass, movement run, fields 1300-4350):
**434 presented frames / 3050 fields = 8.53 fps** (~7.03 fields/frame).
Target is 20 fps (~3 fields/frame at 59.94 Hz) -- roughly a 2.3x cycle
reduction from here, well beyond what call-overhead/icache-locality
cleanup alone can close; the OUT_H (KRAM pixel-store) cost alone is a
largely fixed ~8.3 cyc/write hardware floor for the ~53248 pixels
(256x208) redrawn every single frame (no dirty-rect tracking), which by
itself is already ~1.23 fields/frame at CPI=8.29 -- so pixel count, not
instruction-level polish, dominates the remaining gap to 20 fps.

## ScalePost_Column: merging ScalePost's 3 calls into 1 (this pass)

`ScalePost()`'s three separate calls per column (bottom zero-fill, wall-
texel stepper, top zero-fill -- see git history / previous versions of
platform/wolf_scalepost.S) cost 3 jal + 3 jmp[r31] every column (up to 256
columns/frame), for what's one logical "paint this column" operation. Per
this pass's directive (avoid jmp/ret overhead, leverage the icache),
`ScalePost_Column` merges all three into one leaf function: 1 jal in from C,
1 jmp[r31] out, and the two zero-fill runs share ONE copy of the unrolled
8x loop body (reached by a plain `br`/`bne`, not a call, via a 1-word phase
flag) instead of being duplicated inline -- an earlier draft of this merge
*did* duplicate the fill body inline at both call sites and measurably
regressed icache miss-rate (a static-scene profile A/B: 6.92% -> 7.35%,
121942 -> 122414 instructions/field), the exact hazard the pre-merge
`kram_fill_zero_fast` comment already called out for its own call sites.
The shared-loop version does not regress instructions/field or icache
miss-rate versus the pre-merge baseline in that same static A/B.

Verified via byte-identical `--screenshot` output (3D view, rows 0-207) at
fields 1400/2000/3000/3500 against the pre-merge build; the only diff seen
anywhere (223 px, field 3000 only, rows 217-239) is inside the HUD strip's
animated face portrait, the same benign blink-cycle-phase artifact the
static-run caveat above already documents, not a rendering regression.

Measured via `g_bench_present_count` over a static (no-`--commands`) run,
0-3000 fields: **462 -> 481 presented frames (~+4.1%)**. The same code
change measured over the `--commands` movement run (1300-4350 fields) came
back slightly negative (434 -> 429, ~-1.2%) -- noisier and not the number
to trust here (see the static-vs-movement note above); the opcode-level
profile diff for the same A/B shows JAL count down ~20% system-wide (call
overhead genuinely reduced) with a small OUT_H/icache-miss uptick that
partially offsets it, consistent with a small net win, not the 20 fps
target -- there is no single hot loop left whose micro-optimization gets
there from here (see the fps section above).
