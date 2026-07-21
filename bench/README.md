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

## mem_zero_words_fast: replacing memset(spotvis) (this pass)

A `--frames 1300` vs `--frames 4350` profile A/B (isolating the pre-gameplay
boot/load window from the movement window) showed most of the surprising
non-renderer hot code (`eris_scsi_command`/`eris_scsi_data_in`, CD-read
related) is IDENTICAL between the two runs -- i.e. entirely a one-time
boot/level-load cost, not a per-frame one, so not worth touching for fps.
`memset` was the exception: absent from the 1300-field top-16 entirely,
but 22,569,426 count / 50,812,218 cycles in the 4350-field run -- meaning
all of it accumulates during the 3050-field movement window. Traced to
`ThreeDRefresh()` (src/wl_draw.c): `memset(spotvis, 0, MAPAREA)`, once per
rendered frame, clearing the 4096-byte (MAPSIZE*MAPSIZE) sprite-visibility
grid before ray casting -- ~16660 cycles/field, ~4.65% of the whole field
budget, from v810-gcc 4.9.4's generic (byte-loop) libc memset.

`mem_zero_words_fast` (platform/wolf_memclear.S) replaces it with an
unrolled-8x ST.W loop, same shape as wolf_scalepost.S's KRAM zero-fills but
storing to a moving RAM pointer instead of the fixed KRAM port. `spotvis`
is now explicitly `__attribute__((aligned(4)))` (src/wl_play.c) so the
word-store loop is safe -- confirmed via `v810-nm` (0x4f7a8, a multiple of
4) it already landed word-aligned by default, but the attribute makes that
a guarantee rather than an accident.

Verified byte-identical `--screenshot` output (3D view) at fields
1400/2000/3000; field 3500's only diff is the same benign HUD blink-cycle
artifact documented above. Measured via `g_bench_present_count` over the
same static 0-3000-field run used for the ScalePost_Column A/B: 481 -> 488
presented frames (+1.5% on top of that change, +5.6% vs. the pass's
original 462 baseline). Field-normalized instructions/field also dropped
below the *pre-ScalePost_Column* baseline (121900 vs. 121942), i.e. this
fix's savings more than paid for the earlier merge's small icache-miss
uptick.

## Where this pass landed

Combined (ScalePost_Column + mem_zero_words_fast), static-run present count
over 3000 fields: 462 -> 488 (+5.6%). Movement-run present count (the
noisier signal, see above) moved from 8.53 fps to ~8.1-8.4 fps depending on
which intermediate build is compared -- within the noise band documented
above, i.e. not a reliable read on a change this small. Trust the static
number: a modest, verified, real improvement, not the 20 fps target. The
gap that's left is dominated by the OUT_H hardware floor (see the fps
section above) and by renderer/game-logic cost spread thinly enough across
the rest of the program that no other single function shows up as a
worthwhile hand-asm target the way ScalePost and this memset did -- closing
the remaining ~2.2x would need either a resolution/overdraw reduction (a
visible-quality tradeoff, not attempted here) or a much broader sweep
across the game-logic C code the profile shows is NOT concentrated in any
one hot spot.

## mem_zero_words_fast, part 2: DrawHUD's s_hud_strip clear (this pass)

Same pattern as spotvis, applied to the other per-frame full-buffer
memset found by inspection (grepping every memset/memcpy/memmove call
site for ones reachable from the per-frame render path): `DrawHUD()`
(src/wl_agent.c), called once per frame from ThreeDRefresh, cleared its
128x64 = 8192-byte `s_hud_strip` composition buffer with libc memset --
twice the byte count of the spotvis clear this same pass already fixed.
Replaced with the same `mem_zero_words_fast` (s_hud_strip is now also
`__attribute__((aligned(4)))`, confirmed word-aligned via v810-nm).

Verified via --screenshot: all pixel diffs against the pre-this-pass
baseline are 1-4 px, confined to HUD strip rows (208-239) at
1400/2000/3000, i.e. the same benign blink-cycle-phase artifact already
documented -- no diffs in the 3D view (rows 0-207) at any checked field.

Measured: instructions/field dropped further (121900 -> 121450 in the
same static 3000-field run) -- a real, verified reduction -- but the
`g_bench_present_count` reading over that same fixed 3000-field window
stayed at 488 (unchanged from the spotvis-only build). Present count is a
discrete/quantized signal (whole frames within a fixed field window); a
change this small doesn't reliably tip an extra frame boundary in any one
window, so treat this as a verified-correct, verified-cheaper change
whose fps effect is real but too small to resolve at this measurement
granularity, not a discrepancy to chase further.

## FixedMul: native MUL instead of libgcc's __muldi3 (this pass)

A fresh full movement-bench profile (post the two memset fixes above)
mapped one of its hot 32-byte buckets to `___muldi3` via `v810-nm`/
`v810-addr2line` -- NOT `sbrk` as a stale address lookup first suggested;
re-checking against `v810-nm`'s full sorted symbol table placed the exact
address inside `___muldi3`'s range, not sbrk's. `___muldi3` is libgcc's
generic signed 64-bit multiply, invoked by `FixedMul` (src/wl_utils.c,
called twice per column from WallRefresh's ray-cast setup):
`(fixed)(((int64_t)a * b + 0x8000) >> FRACBITS)`.

Confirmed via an isolated compiler probe (`long long f(int,int){return
(long long)a*b;}`) that v810-gcc 4.9.4 does NOT recognize this
widen-then-multiply idiom as V810's native 32x32->64 `MUL` instruction --
it sign-extends both operands to 64 bits and calls `___muldi3` (a jal, not
just extra ALU ops). A plain `a*b` (32x32->32) DOES compile to one native
`mul` instruction (confirmed the same way) -- gcc just doesn't extend that
recognition to the pattern FixedMul needs.

`FixedMul` (platform/wolf_fixedmul.S) replaces it: one `mul` (V810's
native reg1*reg2 -> reg2 low32 / r30 high32, confirmed via the V810 core
source in a sibling checkout, not guessed), a rounding add with
carry-propagation into the high half, then reassembling bits [16:47] of
the 64-bit rounded product with shr/shl/or. No jal, no software 64-bit
emulation. (Caught and fixed one real bug before verifying further: the
rounding bias +0x8000 is NOT representable as a 16-bit ADDI immediate --
0x8000 sign-extends to -32768 -- so it's built as 0x00010000 - 0x8000 via
movhi+addi instead, both of which ARE representable.)

Verified three ways: (1) `--screenshot` diffs at 1400/2000/3000/3500 match
the same benign HUD-blink-only pattern every prior fix in this pass has
shown -- no 3D-view differences; (2) an offline 200,000-case randomized
numeric model of the exact bit operations against the C reference,
0 mismatches; (3) `g_bench_present_count` static-run check: 488 -> 489 over
3000 fields. Instructions/field ticked up slightly in this specific build
(121450 -> 122134, noise-level), but icache miss-rate improved measurably
(7.34% -> 6.86%, better than this whole pass's original 6.92% baseline) --
removing the jal to a library routine living far from the hot renderer
code reduces icache pollution from that jump, independent of the
straight-line instruction count.
