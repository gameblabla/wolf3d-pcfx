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

(NOTE: between the FixedMul commit above and the 2026-07-21 pass below,
two more commits landed -- `b98c481` HUD redesign (health added, mirrored
ammo, DrawHUD skips recompositing when nothing changed) and `65dd831` a
real correctness fix (`mem_zero_words_fast`'s `add 32, r6` silently
wrapped to `add 0, r6` -- V810's short ADD's immediate field is a 5-bit
*signed* value, -16..15, so 32 wrapped to 0 and every "bulk" zero-fill
iteration re-cleared the same first 32 bytes forever; both callers,
spotvis and s_hud_strip, were only ever clearing 32 of their bytes). Ask
whoever ran that pass for numbers if needed -- this README was not
updated for either at the time, and is being caught up here in passing.
The `g_bench_present_count`/profile numbers used as the "before" baseline
for the 2026-07-21 section below are freshly re-measured against
`65dd831` (repo HEAD when that pass started), not against the last
number this file had previously printed (488/489), since two undocumented
commits sit in between.)

## 2026-07-21 pass: eliminating jal/jmp overhead on the two hottest per-field call sites

Starting point (HEAD = `65dd831`, freshly re-measured the same way as
every number above): static-run (no `--commands`, fields 0-3000)
`g_bench_present_count` = **493** (~9.85 fps equivalent); movement-run
(`bench/movement.cmds`, fields 1300-4350) = 457/3050 fields = **8.98 fps**.
V810 profile (static, 3000 fields): 120281 instructions/field, icache
miss-rate 7.701%, JAL count 4680388 (system-wide, whole run).

### tetsu_get_raster inlining

The hottest 32-byte code bucket NOT already accounted for by the
established OUT_H/ScalePost/SCSI-boot-load costs was `0x008c00`: 9305813
count / 37015653 cycles / **2125064 icache misses** over the 3000-field
run (12338 cyc/field, 3.4% of a field -- and 708 icache misses/field, or
~5.5% of *all* icache misses system-wide, concentrated in one 32-byte
bucket). `v810-nm` placed it inside libpcfx's `tetsu_get_raster()`
(src/tetsu.S: `in.h 0x300[r0]` / `shr 5` / `andi 0x1FF` -- 3 real
instructions). The caller is `pcfx_tetsu_raster_stable()`
(platform/pcfx.h), on the single hottest spin-wait path in the program:
`present_spin_to()`/`pcfx_present_poll()`/`pcfx_present_flush()`
(platform/wolf_video.c) busy-poll it every field waiting for the raster
to enter the present window, calling `tetsu_get_raster()` via `jal` up to
9 times per stable-read attempt (an initial read plus up to 8 retries).
Nearly every one of those calls missed the 1 KB icache, because the tiny
spin loop and the tiny callee sit in different cache lines and the loop
hammers it thousands of times per real frame.

Fix: a `static inline __attribute__((always_inline))`
`pcfx_tetsu_get_raster_fast()` in platform/pcfx.h, mirroring
`tetsu_get_raster()`'s exact 3 instructions inline, replacing both call
sites inside `pcfx_tetsu_raster_stable()`. No jal, no separate call
target for the spin loop to miss on.

Verified: `--screenshot` byte-identical (3D view AND HUD strip, no
diffs at all, not even the usual benign blink one) at fields
1400/2000/3000/3500. Static-run `g_bench_present_count`: 493 -> 515
(+4.5%). Same-run icache miss-rate: 7.701% -> 6.768%; JAL count
4680388 -> 2664184 (-43%, system-wide). The 0x008c00 bucket is gone
entirely from the post-change top-16 hot list. Movement-run present
count unchanged (457) -- noise floor for a change this size on that
signal (see the static-vs-movement caveat earlier in this file).

### pcfx_present_poll body inlining

Re-profiling after the fix above still showed `pcfx_present_flush()`'s
spin loop (platform/wolf_video.c) as the largest non-OUT_H cost: a few
32-byte buckets inside it totalling ~24000 cyc/field. `pcfx_present_flush`
calls `pcfx_present_poll()` once per spin iteration -- and it iterates
thousands of times per real frame while waiting for the raster window --
paying a full `jal` + 3-word stack-frame save/restore (r28/r29/lp) +
`jmp[lp]` every single time, just to run `pcfx_present_poll`'s
~15-instruction check-and-mostly-return body (the common case: raster
not yet in [208,258], return immediately).

Fix: split the body into `static inline __attribute__((always_inline))
pcfx_present_poll_body()`; `pcfx_present_poll()` is now a thin wrapper
around it (kept for its one other, cold, call site --
`pcfx_present_tick()` in pcfx_present.h, called once per presented frame,
not worth duplicating this body's code size at), and
`pcfx_present_flush()`'s spin loop calls the inlined body directly --
zero call overhead on the hot path.

Verified: `--screenshot` byte-identical at 1400/2000/3000/3500 vs the
tetsu-inlined build. Static `g_bench_present_count`: 515 -> **548**
(+6.4%). JAL dropped out of the top-24 opcodes-by-cycles table entirely
(previously 2664184 count / 11024934 cycles, ~1% of a field);
ST_W/LD_W counts also dropped (stack-frame save/restore gone). icache
miss-rate held steady (6.768% -> 6.797%, noise-level -- the win here is
call-overhead elimination, not cache locality).

### CalcHeight leafification

`CalcHeight()` (src/wl_draw.c) runs once per rendered column (up to
256/frame). `v810-objdump` showed gcc compiles it as a non-leaf function
purely to survive two `jal FixedMul` calls -- a 3-word stack frame
(r28/r29/lp) saved on entry, restored on both return paths, bracketing
~14 instructions of real work (two fixed-point multiplies, a subtract, a
MINDIST clamp, one native `div`).

`platform/wolf_calcheight.S` replaces it with a true leaf: both FixedMul
calls inlined directly (same MUL + rounding-carry + shr/shl/or
reassembly as platform/wolf_fixedmul.S, no jal at all), so there's no
frame to save either. Matches gcc's own constant-folding of the
`nx<MINDIST` clamp (`MINDIST>>8 == 88`, sidestepping a runtime shift of a
compile-time-known value) and its choice not to mask/sign-extend the
`div` result before returning (the `(int16_t)` cast happens at the
caller's 16-bit store into `wallheight[]`) -- confirmed identical via an
objdump diff against the pre-change codegen. `BANDEDHOLOWALLS` is not
defined in this port (src/version.h) so only the `#else` branch of the
original C ever needed matching.

Verified: `--screenshot` byte-identical at 1400/2000/3000/3500 (3D view
and HUD strip, no diffs at all). Profile: icache miss-rate 6.797% ->
6.436%, mean CPI 2.912 -> 2.895 cyc/instr. Raw `g_bench_present_count`
at the fixed 3000-field window went 548 -> 529 -- looks like a
regression, but isn't: present count was also checked at 1500/2000/2500/
3500/4000 fields, and the gap vs. the pre-change build is a *constant*
-19 at every single one of those (not growing), meaning it's a one-time
cost paid once during CD boot load (a code-layout/size-driven timing
shift, same category as the SCSI/memset boot-only costs documented
above), not a per-frame regression. The post-load delta across an
identical 2500-field window entirely past loading (1500->4000) is
bit-for-bit the same for both builds: **416 presented frames either
way**. Kept per this pass's own precedent (the pre-existing DrawHUD
memclear-part-2 entry above): verified-correct, verified-cheaper at the
instruction/icache level, gameplay fps unchanged (masked by boot noise
here rather than by present-count's discreteness, but the same
"don't discard a real, measured win just because present-count didn't
move" logic applies).

### DIV/MUL and other spin-loop patterns investigated, not changed

Checked whether any other per-column/per-sprite code divides by a
non-constant at meaningful frequency (`Scale3DShape` in src/wl_scale.c
divides per sprite-texture-column, `FixedDiv` in src/wl_utils.c still
uses a real int64 divide for the `TEXTURESIZE/2` fracstep setup) --
both are real divisions of runtime values with no shift-replaceable
constant divisor, already using the native V810 `div`/`FixedDiv`'s int64
path is only reached a handful of times per sprite (not per column), and
DIV/DIVU together are only ~0.35% of a field in the latest profile.
Not a worthwhile target. `pcfx_get_tics()` (platform/pcfx_time.c) has one
constant-divisor `divu` (`ms*7/100`) that's already a single native
instruction post-multiply -- nothing to remove. No other tight
call-in-a-spin-loop pattern like the two fixed above was found in
platform/pcfx_weapon.c or platform/pcfx_text.c.

### Where this pass landed

Static-run `g_bench_present_count` (0-3000 fields): 493 -> 548 sustained
post-load rate (+11.2%), 529 raw-at-3000 including the one-time
CalcHeight-commit boot blip explained above. Movement-run present count
stayed flat at 457 (8.98 fps) through the first two commits and ticked
up to 478 (9.39 fps) after the third -- within this signal's documented
noise band, not to be over-read either way.

**20 fps is very unlikely to be reachable without touching the OUT_H
hardware floor.** OUT_H alone is still 18.8% of a field at CPI 8.19 (see
the fps-measurement section above: ~1.23 fields/frame just for the
53248-pixel KRAM redraw, no dirty-rect tracking) -- untouched by
anything in this pass, by design (the directive and every prior pass
have both explicitly ruled out reducing resolution/overdraw). This
pass's two real wins (tetsu inline, present-poll inline) closed real,
verified call-overhead waste on the hottest non-rendering spin path, but
that path was never more than ~6% of a field even before the fix; there
is no comparably large *removable* call-overhead cost left that the
profile's top-16 hot-code list surfaces -- the remaining non-OUT_H
budget is either boot-only (SCSI/CD, confirmed via the 1300-vs-4350-field
isolation technique established earlier in this file), already-optimal
native instructions (MUL/DIV), or game logic spread thinly enough across
many small functions that no single one is worth a hand-asm rewrite the
way ScalePost/CalcHeight were. Closing the remaining ~1.8x gap to 20 fps
would need either a resolution/overdraw reduction (a visible-quality
tradeoff, explicitly out of scope) or reducing OUT_H's own per-write CPI
(a hardware property of KRAM writes under pcfx-headless/real hardware,
not something instruction scheduling can change).

## 2026-07-21 pass: investigating a tank3d-style shadow-buffer KRAM write-elision scheme (measured, NOT adopted)

A sibling PC-FX project in this environment (`maka_apple_pcfx_project_accuratefps_cd`,
"tank3d") measured a real 31->131 fps (4x) win from a technique documented in
its `PERFORMANCE_NOTES.md`: keep a per-display-page shadow of what's
currently in KRAM, skip the `out.h`/KING write for any word whose new value
equals the shadow (the hardware just keeps showing the old pixel, which is
correct since nothing changed), and only reseek the KRAM write cursor when
starting a new run of changed words (small unchanged gaps inside an
otherwise-changed run are bridged -- written through anyway -- because a
reseek costs ~5 IO transfers vs. 1 for streaming through, per that
project's own comments in `tank_buf_write_row_delta`). The question this
pass answers: does the same trick pay off for this port's renderer, where
(unlike tank3d's small moving sprite over a large static background) the
whole 256x208 view is raycast and CPU-written fresh every single frame
(floor/ceiling overdraw was already eliminated in an earlier pass -- see
above -- so only wall/sprite columns are written, but *all* of every one of
those columns, every frame, no dirty-rect tracking)?

**Measurement approach.** KRAM itself isn't part of the 2 MB CPU RAM a
`--dump ram` captures (it's KING's private port-mapped memory, written only
via `out.h` streaming through a fixed I/O address, not a readable
CPU-addressable array), so redundancy can't be measured by diffing two RAM
dumps directly. Instead, a throwaway (never committed) shadow-compare probe
was added alongside the real renderer: a `_ScalePost_Column_Probe` twin of
`platform/wolf_scalepost.S`'s `_ScalePost_Column` that keeps the exact same
fill/texture-stepper structure and real `out.h` writes, but also does an
`ld.b`/`cmp`/`st.b` shadow-buffer compare around every pixel, plus a global
running total/match counter (flushed to memory once per call, not per
pixel, mirroring the batching gcc itself does for simple accumulator
loops). Global counters were read back post-run the same way
`g_bench_present_count` is (`--dump ram` + `v810-nm` address lookup).

The first attempt at this probe instead replaced the whole column with a
plain (non-hand-scheduled) C reimplementation of the pre-asm ScalePost
algorithm, calling `write_kram`/`FB_puti` directly with an inline shadow
compare. That build was so much slower per column that the CD-load
("NOW LOADING") screen never finished within a 3000-field run at all
(confirmed via `--screenshot`: still on the loading screen at both field
1400 and field 3000, vs. the real build's gameplay being on-screen by
field ~1400) -- worthless for measuring gameplay redundancy, since gameplay
never started. The asm-twin version above, which keeps the real fast
structure and only adds the compare, reaches gameplay on the same schedule
as the unmodified build (confirmed via matching `--screenshot` at field
1400).

**RAM budget forced an approximation, bounded and accounted for.** A
fully page-correct shadow (one shadow per `KFB_NUM_BUFS` = 3 physical
KRAM pages, since the presenter triple-buffers -- see `pcfx_kram.h`) would
need 3 x 256 x 208 = 159,744 bytes. This build's `BENCH=1` baseline is
already at `dec=1980986` of the ~2,097,152-byte RAM budget (the link-time
`ASSERT` in `platform/pcfx_hot.ld` requires 6 KiB spare below the stack),
leaving only ~113 KB of slack -- not enough for 3 shadows (confirmed: a
first attempt at 3 x 52 KB failed the link with "PC-FX RAM overflow: less
than 6 KiB remains below the stack"). Two single-shadow (52 KB) variants
were measured instead:

- **Distance-1** (compare against the immediately-previous rendered
  frame's value, regardless of which of the 3 physical pages it lands on
  this time): an over-estimate of the real triple-buffer-correct
  redundancy, since consecutive rendered frames differ less than frames 3
  apart during continuous movement.
- **Distance-3** (mathematically equivalent to a true page-correct shadow
  under this engine's fixed 3-buffer rotation: only compare/update the one
  shadow buffer on every 3rd rendered frame -- gated by a per-frame counter
  bumped when `postx==0` -- using the real fast asm path on the other 2 of
  every 3 frames so per-field timing/gameplay pacing stays close to
  normal). This is the number that actually matters for a real
  triple-buffered write-elision scheme.

**Results** (movement run: `bench/movement.cmds`, fields 1300-4350;
static run: fields 0-3000, matching this file's established methodology).

(Sanity check caught one bad measurement before trusting any number: the
very first probe run -- the naive-C-reimplementation version that never
actually reached gameplay, see above -- showed a suspiciously identical
16577/23136 = 71.65% match rate for both a 4350-field movement run and a
3000-field static run, which was the tell that both runs were frozen on
the same "NOW LOADING" state rather than measuring real gameplay. The
numbers below are from the corrected asm-twin probe, which verified
byte-identical `--screenshot` output at field 1400 against the unmodified
build, i.e. actually reaches and measures real gameplay.)

| run | distance-1 (total / match / %) | distance-3 (total / match / %) |
|---|---|---|
| movement (1300-4350) | 20,928,548 / 6,729,882 / **32.16%** | 8,563,476 / 2,798,210 / **32.68%** |
| static (0-3000) | 12,686,240 / 9,538,395 / **75.19%** | 5,429,248 / 4,081,918 / **75.18%** |

Distance-1 and distance-3 come back almost identical for both runs -- the
redundancy here is dominated by the constant floor/ceiling zero-fill rows
(which trivially match frame-to-frame regardless of exact recency, since
they're 0 whenever that part of the column isn't covered by the wall,
independent of camera motion), not by the textured wall band itself being
stable across time. The static run's 75% (not ~100%, despite an
unmoving camera) is consistent with this engine's animated wall textures
(flickering/animated tiles) causing genuine per-pixel churn even with a
frozen viewpoint -- expected, not a measurement bug.

**Verdict: not adopted.** The movement number that matters (the realistic
gameplay load) is **~32-33%**, right at or below the break-even point once
the real cost model is applied, for two compounding reasons this port's
directive called out in advance:

1. *Compare overhead vs. OUT_H cost*: OUT_H itself is ~8.6 cyc/write
   (bench/README's own established number, see the fps section above); a
   cheap `ld.b`+`cmp`+`st.b`/branch compare is itself ~3-4 cyc, paid on
   *every* pixel (matched or not). Break-even needs match-rate >
   ~35-45% just to net a cycle win before accounting for anything else --
   this measurement's ~32-33% is below that line on its own.
2. *This engine can't skip a word for free, unlike tank3d.* Tank3d
   addresses KRAM words directly (`king_seek_write_word`), so a skipped
   word costs nothing and only a *run boundary* costs a reseek. This
   port's KRAM writes go through an auto-incrementing hardware cursor
   (`king_kram_set_cursor` + `write_kram`/`out.h` to a fixed port, see
   `platform/pcfx.h`/`pcfx_kram.h`) -- the cursor only advances as a side
   effect of an actual write. Skipping a mismatched-free word without
   writing it requires a real reseek (~5 IO transfers, same hardware cost
   tank3d's own comments describe) unless it's bridged (written anyway).
   Since ScalePost's compare runs down a *vertical* column where
   consecutive rows' values depend on continuously-varying texture-scale
   math (not a horizontal run over a large static background, tank3d's
   case), matches are expected to be scattered rather than in long
   contiguous runs -- exactly the pattern where bridging (still paying
   OUT_H) rather than reseeking is the only viable choice, which forfeits
   the write-elision savings this scheme depends on. This wasn't measured
   run-length-by-run-length (not worth the extra probe complexity once
   the raw match-rate was already at/below break-even), but it can only
   push the real number further from a win, never closer.

Combined, this is the same category of outcome as tank3d's own discarded
"16-bit packed dirty-buffer experiment" (measured/tried, didn't pay off,
not kept) -- a real, quantified negative result, not a missed opportunity.
No renderer code was changed by this pass: the probe (`wl_draw.c`,
`wolf_scalepost.S` additions) was throwaway, verified, measured, and then
reverted (`git checkout`) rather than committed, per the investigation's
own instructions. Baseline numbers are unchanged from the last pass:
static-run `g_bench_present_count` (0-3000 fields) = 529 raw / 548
post-load-window (see the CalcHeight entry above for why those differ);
movement-run (1300-4350 fields) = 478/3050 fields = **9.39 fps** -- both
independently reconfirmed against a clean rebuild of this file's HEAD
during this investigation. The OUT_H hardware floor conclusion from the
prior pass stands: still no verified path to 20 fps without a
resolution/overdraw cut.

## 2026-07-21 pass, later: transposing KRAM column writes via the BG0 affine unit (landed, but did NOT deliver the hoped-for win)

The project owner's hypothesis (independent of the shadow-buffer investigation
above, tested separately): `FB_col()` (platform/pcfx_kram.h) sets the KRAM
auto-increment cursor with `inc=KFB_ROW_WORDS` (256) for every column write in
`WallRefresh`/`ScalePost` (src/wl_draw.c) and `Scale3DShape`/`ScaleLine`
(src/wl_scale.c) -- a stride-256 word jump on every single pixel write, which
this file's own "2 KiB DRAM page penalties" profile section has always shown a
large "after-DATA=... (ping-pong, unfixable)" cost against. Since KING's BG0
already runs an affine/rotation microprogram (`king_bg0_affine_apply()`,
`platform/wolf_video.c`) that's only ever been configured for a pure 2:1
horizontal scale (A=2.0, D=1.0, B=C=0), the idea was: lay the KRAM buffer out
TRANSPOSED (store column x of the display at KRAM row x, so a column write
becomes a contiguous stride +-1 run) and repurpose the SAME affine unit to
swap the axes back for display, eliminating the stride-256 pattern at its
source instead of working around it.

**Research (before writing any code).** Read `pcfxemu/mednafen/pcfx/king.c`'s
exact affine-sampling formula (the `ROTCODE_PRE`/`ROTCODE_LOOP_PRE`/
`ROTCODE_LOOP_POST` macros, ~line 2715, exercised whenever BG0's rotate-enable
bit is set -- which this port's `A=2.0,D=1.0,B=C=0` setup already does, so
this is the SAME code path already proven correct by the existing pure-scale
config, not new/unproven emulator behavior):

    src_x = (A*dst_x + B*dst_y) / 256   (8.8 fixed point; 2 samples/KRAM word)
    src_y = (C*dst_x + D*dst_y) / 256

B and C are genuinely implemented (real multiply-accumulate code, not
stubbed) -- confirmed by reading the arithmetic directly, not inferred from
register names. No rotation-specific hardware caveat beyond the
already-known, already-handled one (affine coefficients must be reasserted
every displayed frame on real hardware, `king_bg0_affine_apply()`'s existing
comment/call site, confirmed against real PC-FXGA silicon by the tank3d
project) was found anywhere in `pcfxemu/docs/*.md` or the HuC6272 hardware
doc. `/home/anonymous/Documents/DEV/DoomPCFX/libpcfx` (the canonical SDK) has
**no** helper API for the A/B/C/D/center registers at all -- raw
`king_reg16(0x38..0x3d)` (already this file's existing approach) is the only
way to drive them on real hardware too, so there was nothing to cross-check
the derived coefficients against beyond the emulator's own formula.

**The non-obvious part: byte/word granularity, not a signed rotation
matrix.** BGMODE_256 (8bpp direct) addresses the horizontal (`new_x`) axis at
BYTE granularity (2 samples per 16-bit KRAM word) and the vertical (`new_y`)
axis at WORD-ROW granularity (`king.c` ~line 2812:
`cg_offset + bat_x*4 + (new_y&wmask)*wmul/2`, `cgptr[(new_x>>1)&3]`-style byte
select). Because `write_kram`/`FB_puti` only ever stores a full 16-bit word
(both bytes forced equal -- see this file's comment on `FB_puti`), whichever
axis a CPU word-write spans must be the one a 2:1 coefficient causes the
display to SKIP every other raw sample of (exactly what the OLD A=2.0 did for
the old fast axis), or two adjacent display pixels get forced identical,
silently halving detail on that axis. Working through the derivation twice
(once to reproduce today's KNOWN-correct A=2.0/D=1.0 config as a sanity check
on the method, once for the transposed case) gives: **A=0, B=0x0200 (2.0),
C=0x0100 (1.0), D=0** -- NOT a symmetric 1:1 axis swap (B=C=0x0100), which
looks like the obvious "just transpose" answer but is wrong for exactly the
reason above (it would force every pair of adjacent display ROWS identical).
BG0's width(512)/height(256) size registers (`king_set_bg_size` in
`king_video_init()`) turn out to need **no change at all** -- the same
512x256 geometry already in use covers the transposed addressing too, since
the byte/word-granularity roles just swap which coefficient carries the "2.0"
factor, not the total addressable range.

**Scope check (id_vl.c/id_vh.c).** `FB_col`/`FB_span` (pcfx_kram.h) are used
far beyond the raycaster -- `src/id_vl.c`/`src/id_vh.c`'s whole VGA-compat
layer (menus, "NOW LOADING", the Paused overlay drawn directly onto the
live gameplay buffer via `VWB_DrawPic`) all go through the same two macros.
Initially this looked like it would force a per-buffer NORMAL-vs-ROTATED
orientation-tracking scheme (tag each of the 3 KRAM buffers, reprogram the
affine coefficients per flip to match whichever mode last wrote that
buffer). That turned out to be unnecessary: `FB_col`/`FB_span`'s PUBLIC
(x,y) contract doesn't change, only their internal address formula and which
one is the cheap vs. expensive direction -- every caller that only goes
through those two macros (which is all of id_vl.c/id_vh.c, and
wl_scale.c's sprite writer) is automatically correct under a single, ALWAYS
applied, uniform transposed layout + matching affine coefficients, with zero
caller-side changes. Only 4 call sites that bypass `FB_col`/`FB_span` with
hand-rolled `FB_YOFFSET(row)+postx`-style address math needed a direct fix:
`ScalePost`/`ScaleSkyPost`/`KingClear` (src/wl_draw.c) and `VL_GetPixel`
(src/id_vl.c) -- `FB_YOFFSET(y)` renamed `FB_XOFFSET(x)` (it's x, not y, that
now carries the stride multiply). `KingClear` additionally needed to clear
the WHOLE KRAM page (not just the old `WV_VIEW_HEIGHT*KFB_ROW_WORDS` prefix)
since the 208 valid rows-per-column are no longer a contiguous prefix of the
buffer under the transposed layout (every column has its own unused tail);
this is a one-time per-buffer cost, not per-frame, so the extra ~12K words
is negligible.

**Verification.** Built (`make BENCH=1 cd`), then `--screenshot` at fields
1400/2000/3000/3500 against a clean pre-change rebuild: **byte-identical**
(3D view, rows 0-207) at all four; the only diff anywhere was 223px at field
3500, rows 217-239 (HUD strip), the same benign blink-cycle-phase artifact
every prior pass in this file has already documented -- not a regression.
Zero diffs at all at 1400/2000/3000, including the HUD strip.

**Measured result: the target metric barely moved.**

| metric | before (HEAD `6059eb3`) | after (this change) |
|---|---|---|
| 2 KiB DRAM page penalty, cyc/field | 24619 (6.88%) | 24784 (6.92%) |
| ...of which "data" sub-component | 13583 | 13654 |
| instructions/field (static, 3000 fields) | 123648 | 123500 |
| icache miss-rate | 6.436% | 6.448% |
| `g_bench_present_count`, static 0-3000 | 529 | 529 |
| `g_bench_present_count`, movement 1300-4350 | 478 (9.40 fps) | 486 (9.55 fps) |

The DRAM-page-penalty metric this whole change targeted did not improve --
if anything it's a hair worse, within noise. Instructions/field and present
count are flat too (the movement-run present-count delta is within this
signal's own documented noise band, same as every other small change in this
file). **Likely reason** (inferred from the profiler's own model, not
independently confirmed against real silicon -- flagged per this pass's own
instructions as a case where the emulator's cost model, not hardware
behavior, is the open question): the "2 KiB DRAM page" penalty this profiler
tracks is a V810 CPU-BUS phenomenon -- it's about the CPU's own main-RAM
access pattern (code fetch vs. regular data loads/stores to CPU RAM: stack,
globals, texture-byte reads) opening/closing DRAM row buffers, not about
KRAM. `out.h`/`write_kram` targets a single FIXED I/O port address
(`0x604`); the auto-incrementing cursor that actually walks KRAM lives
entirely inside the KING chip, invisible to the V810 bus's own page-open
state. Changing the KRAM-side cursor stride was never going to touch a
penalty that's modeled against the CPU's own RAM bus addresses, which this
change doesn't touch at all -- the original `bench/opt_final_static_profile.txt`
line that named this "ping-pong, unfixable" most likely already meant
exactly that (code/data fetch interleaving inherent to the tight loop shape,
independent of the pixel-store's target address), not the KRAM cursor stride
specifically; this pass's measurement is consistent with that reading, not
with the alternate hypothesis this pass set out to test.

**Kept anyway, not reverted:** unlike the shadow-buffer investigation above,
this change is not a throwaway probe -- it's a real, `--screenshot`-verified,
pixel-exact simplification (every column write is now a straight-line
sequential run, which is easier to reason about and is also now the
established precondition, per this file's own shadow-buffer section, for a
future delta-write scheme to even be worth reconsidering) with no measured
regression on any metric. It just isn't the fps win it was expected to be.
**A shadow-buffer/delta-write scheme on top of this transpose was NOT
attempted** -- the earlier investigation's verdict (real match-rate ~32-33%,
below break-even against OUT_H's ~8.6 cyc/write) doesn't change just because
writes are now sequential; sequential writes were only ever the
*precondition* for reseeks being cheap enough to consider, not a fix for the
match-rate itself being below break-even, so revisiting that scheme still
has no basis to expect a different verdict.

**Still no verified path to 20 fps without a resolution/overdraw cut.** The
OUT_H hardware floor conclusion from every prior pass in this file stands
unchanged.

## 2026-07-21 pass, final: the sideways renderer proper -- PACKED pair-word KRAM writes (landed, real fps win)

The KRAM-transpose pass above moved the column writes to stride +-1 but
kept one whole 16-bit KRAM word per pixel ("fat pixel", `idx|idx<<8`, the
affine B=2.0 skipping every other byte on display) -- so it transposed the
writes without reducing their NUMBER, and the OUT_H cost it was chasing
never moved. This pass finishes the design the transpose was always the
precondition for: BGMODE_256 KRAM holds TWO 8bpp pixels per word, and
under the transposed layout the two bytes of a word are two vertically-
adjacent rows of the SAME column -- exactly the pairs the raycaster
produces back-to-back. Packing them halves the OUT_H count of the wall
loop, its floor/ceiling zero-fill, and the sprite writer in one move.

**Layout/affine** (full derivation in platform/pcfx_kram.h): pixel (x,y)
lives in KRAM word `base + x*256 + (y>>1)`; y even = HIGH byte, y odd =
LOW byte -- byte order read directly from the emulator's BGMODE_256
rotate-mode sampler (pcfxemu/mednafen/pcfx/king.c ~line 2814:
`cgptr[(new_x>>1)&3] >> (((new_x&1)^1)<<3)`, even src_x = high byte).
Affine coefficients (king_bg0_affine_apply, platform/wolf_video.c) become
A=0, **B=0x0100**, C=0x0100, D=0: src_x = dst_y samples EVERY byte -- the
old 2.0 factor existed only to skip fat-pixel duplicate bytes. BG0 size
registers, page layout, CG bases, microprogram: all untouched.

**What changed where:**
- `platform/wolf_scalepost.S`: rewritten as a packed byte-emitter over the
  same three phases (bottom zero-fill / texel stepper / top zero-fill),
  with the texel loop unrolled 2x BY ROW PARITY (odd row stashes the low
  byte in a register, even row packs and writes) so there's no per-row
  parity test. One out.h per TWO rows everywhere, exactly viewheight/2
  words per column. Visible-pixel-exact vs. the old semantics including
  the texture-exhausted-break quirk (the old version's single invisible
  padding write at word offset -1 is not reproduced -- see the file
  header).
- `src/wl_scale.c` ScaleLine: streams a whole sprite segment as one
  cursor run of pair words (one seek per SEGMENT, was one per texel
  sub-run), with at most 2 partner-byte merges per segment at odd edges
  via the new hot `FB_read_pair_at` -- a READ-cursor-only primitive, so
  the open write run is undisturbed and a boundary merge costs ~2 IO
  transfers, not a full RMW reseek.
- Cold VGA-compat layer (src/id_vl.c, src/id_vh.c): all rectangular
  primitives now iterate per COLUMN (the contiguous packed direction)
  streaming pair words (VL_FillCol / VL_ColFromMem); single pixels
  (VL_Plot, font glyphs, VL_Hlin's per-pixel worst case) use the cold
  self-contained FB_plot read-merge-write. Per the hot/cold split now
  documented in pcfx_kram.h, FB_plot is banned from per-frame paths.
- KingClear is unchanged (whole-page zero fill; zero words are zero
  pixel-pairs).

**Verification.**
- BENCH=1 static screenshots at fields 1400/2000/3000 vs. a freshly
  rebuilt HEAD baseline: 3D view (rows 0-207) **byte-identical at all
  three**; only diffs are 158-223 px inside the HUD face portrait (rows
  217-239), the documented benign blink-cycle-phase artifact of a faster
  build.
- NORMAL-build title/menu flow (the packed cold paths BENCH never
  exercises): title screen at fields 1100/1400/2300 and a
  START-opened-menu run at field 1900, vs. a clean-worktree HEAD build:
  **byte-identical, 0 diff pixels, all four screens**.
- Build-hygiene pitfall hit and worth recording: `make cd` after `make
  BENCH=1 cd` silently reuses the BENCH-compiled objects (CFLAGS aren't
  in the dependency graph), producing a "normal" image that still boots
  straight into E1M1. The first menu-flow A/B compared a stale-object
  BENCH build against a real normal build and looked catastrophically
  divergent until that was spotted. `rm -rf build` before switching
  BENCH= values.

**Measured** (same methodology as every entry above; baseline = HEAD
`5c363d8` re-measured fresh):

| metric | before | after |
|---|---|---|
| `g_bench_present_count`, static 0-3000 fields | 529 | **579 (+9.5%)** |
| movement run 1300-4350 (3050 fields) | 486 = 9.55 fps | **524 = 10.30 fps (+7.9%)** |
| OUT_H, % of attributed cycles (static 3000-field profile) | 21.7% (8.62 CPI) | **12.0% (7.65 CPI)** |
| OUT_H count over that run | 39,185,424 | 16,881,597 |

(The OUT_H count more than halves per presented frame: the after-run
presents ~9.5% MORE frames yet issues 57% fewer OUT_H total.) IN_H rose
slightly (sprite boundary merges + cold-path reads) -- included in the
net numbers above.

**Where this leaves the 20 fps goal:** 10.30 fps movement, from 8.53 at
this whole effort's start (+21% cumulative). The OUT_H floor argument
from earlier entries is now half its former size (~0.6 fields/frame of
pure pixel-store cost). The remaining gap is no longer dominated by one
hardware-fixed cost; the next candidates by profile share are BE (branch
stalls, 16%), LD_H/LD_W data traffic, and the renderer's C-level column
setup -- diffuse costs, no single 2x lever visible.

## 2026-07-21 pass: CD DMA migration + in-render present polling (landed, real fps win)

Two independent changes, measured separately against a fresh HEAD baseline
(static 579 presents / 3000 fields, movement 524 presents / 3050 fields =
10.30 fps -- reproduces the packed-pass entry above exactly).

**1. CD reads migrated off the removed PIO path** (platform/pcfx_mappack.c):
libpcfx dropped `eris_cd_read()` (CPU-PIO byte pump) entirely; the two
mappack/bootpack read sites now call `eris_cd_read_dma()` directly -- real
KING SCSI-to-KRAM DMA bounced through a 1024-word (one sector) scratch
window in KRAM page 0's unclaimed tail (word 3*KFB_PAGE_WORDS; SCSI-DMA is
already routed to page 0 by WV_Init() before any pack load runs). This is
not just a build fix: gameplay demand-loads sprite pages from CD, so the
PIO byte pump was burning CPU *during the movement run*. DMA migration
alone: movement 524 -> 577 presents = **11.34 fps (+10.1%)**, static 579 ->
592.

**2. In-render present polling** (platform/wolf_video.c, src/wl_draw.c,
src/wl_scale.c): the deferred presenter had exactly ONE runtime poll site
(WV_BeginFrame), so a finished frame's pending flip was almost never
serviced during the ~5-field render of the next frame -- it was paid as a
blind raster spin inside the next WV_PresentFrame's pcfx_present_flush()
(a fresh V810 profile attributed ~8% of all cycles to that spin+raster-read
loop). Now `pcfx_present_tick()` (one load + branch when idle) runs at the
top of every WallRefresh column and every ScaleShape sprite column -- both
contract-safe sites (no KING cursor / VDC VRAM stream open between columns)
-- and the poll body's action window narrowed [208..258] -> [240..258]
(pure vblank, past the VDCs' SATB latch), which also deletes the in-body
`present_spin_to(240)`: flip + weapon/text publish now happen together with
zero spinning. On top of the DMA fix: static 592 -> **642 (+8.4%)**,
movement 577 -> 597 presents = **11.73 fps (+3.4%)**.

**Verification** (same methodology as every entry above): BENCH static
screenshots at fields 1400/3000 vs the pre-pass baseline -- 3D view rows
0-207 byte-identical; the only diffs are the documented benign HUD
face-blink bbox (x 8-29, y 217-239) at field 3000, expected since flips now
land earlier. Normal-build title + START-menu screens verified booting
clean (byte-compare vs old baseline is not meaningful here: the DMA load
path legitimately shifts what field the title appears on).

**Net for the 20 fps goal: 10.30 -> 11.73 fps movement (+13.9% this pass,
+37% cumulative from 8.53).** The present-spin share of the profile is
reclaimed; next known candidates: the ScalePost_Column icache aliasing
(its sets 0x26c-0x360 mod 0x400 collide with HitHorizWall's 0x234-0x368,
~250 misses/field concentrated in the hottest loop) and the diffuse
LD_H/LD_W + flag-stall tail.

## 2026-07-21 investigation: ScalePost_Column icache placement (measured, NOT adopted)

The natural follow-up to the entry above: ScalePost_Column (sets 0x26c-0x360
of the 1KB direct-mapped icache) aliases HitHorizWall (0x234-0x366), and one
of HitVertWall/HitHorizWall runs every column right before it -- ~250
misses/field concentrated in the hottest loop. Four placement attempts via a
real `.pcfx_hot` section in platform/pcfx_hot.ld (contiguous 5-function hot
cluster; CalcHeight+ScalePost_Column alone; twice with address-ripple
control, the last verified zero-ripple via readelf) all failed to produce a
reproducible win: best static +4 presents with movement WORSE (597 -> 583);
the cleanest isolation was a net regression (miss-rate 9.945% -> 10.074%,
movement 597 -> 586).

**Why it can't work by rearrangement alone:** the per-column C cluster
{ScalePost, HitVertWall, HitHorizWall} spans 846 of 1024 cache sets, so only
~178 bytes of sets are free -- CalcHeight+ScalePost_Column (376 B) cannot
fit outside the cluster, and the spill always lands on a same-column-hot
neighbor (attempt 4's profile grew a new maximal-miss bucket exactly where
ScalePost_Column's wrapped tail met ScalePost, its own immediate caller).
Shrinking the cluster itself (HitVertWall/HitHorizWall are ~300 B each of
gcc 4.9.4 output) would have to come first; until then this is a dead end --
don't re-derive it.

Toolchain note for whoever tries next: `--gc-sections` silently discards an
unreferenced `.skip` filler block left in .text (readelf-verified), so
padding-based address freezing needs an explicit reachability edge (e.g. a
dead `jr` from a kept section) to survive the link.

## 2026-07-22 pass: DOS post coalescing + icache/stepper work (11.73 -> 20.36 fps)

The 20 fps target, reached. Baseline for every number below is a fresh build of
`81fadc3` re-measured with `bench/measure.sh` (added this pass): static(3000)
642 presents, movement 597 presents over 3050 fields = **11.73 fps**.

| step | static(3000) | movement fps |
|---|---|---|
| baseline `81fadc3` | 642 | 11.73 |
| 70 Hz timer IRQ (was ~1 kHz ms clock) | 685 | 11.99 |
| pushwall paths outlined out of WallRefresh | 703 | 12.05 |
| HUD tile-CG upload gated on a content generation | 703 | 12.05 |
| **ScalePost_Column r20 clobber fixed** | 721 | **12.68** |
| **DOS post coalescing (build once, blast N)** | 654 | **18.38** |
| door traces outlined + closed-form bottom clip | 659 | 18.67 |
| stepper row counter biased (drops 2 CMPs/word) | 663 | 19.10 |
| Hit*Wall merge fast path split out | 665 | 19.36 |
| inline wall-page lookup, 8-deep blast unroll | 673 | **20.36** |

**The lever that mattered: post coalescing.** The original DOS renderer
(`wolf3d/WOLFSRC/WL_DRAW.C`) merges adjacent screen columns whose rays land on
the same texture column of the same wall into ONE scaled post `postwidth`
columns wide. Wolf4SDL dropped it; this port inherited that. A run-length
histogram of the movement benchmark, weighted by wall height (i.e. by emitted
words, which is what costs), showed where the work actually is:

    run length :  % columns   % word-work
        1      :    15.9%         8.1%
        2      :    26.3%        21.6%
        3      :    27.1%        27.7%
        4      :    26.6%        36.8%
        5      :     3.9%         5.5%

Only 8% of the work is in runs of one -- the expensive columns are the tall
NEAR walls, and a near wall's 64 texture columns spread across hundreds of
screen columns. `ScalePost_Column` was 58% of all RAM-code cycles before this.
`ScalePost_Build` now runs the stepper once, writing each word both to KRAM
(out.h, ~8.3 cyc -- the post's first column) and to a RAM buffer (st.h, ~3
cyc); `ScalePost_Blast` replays that buffer into the remaining columns. Writing
the first column directly instead of blasting all N was worth 17.18 -> 18.38
fps by itself.

As in DOS, a merged column takes the run's first column's height, so a wide
post is a flat strip rather than per-column perspective. That is the original
game's look; Wolf4SDL's per-column heights were the deviation.

**The bug this pass found: `ScalePost_Column` clobbered r20.** Its header
claimed "r6-r20 are caller-saved". Only r6..r19 are; r20..r29 are CALLEE-saved
-- confirm on any build with

    v810-objdump -d build/wolf_pcfx.elf | grep -oE "st\.w[[:space:]]+r[0-9]+, *-?[0-9]+\[sp\]" \
      | grep -oE "^st\.w[[:space:]]+r[0-9]+" | grep -oE "r[0-9]+" | sort | uniq -c

which shows prologue spills clustering on r20..r29 (r29 in 297 functions, ...
r20 in 39) and never r6..r19 except as around-call live-range spills. Reached
from the ray-cast's innermost loop, it destroyed one of WallRefresh's live
variables every column; which one, and whether it mattered, depended on
register allocation, so the symptom moved with any unrelated edit. Visible as
sliding pushwalls mostly not being drawn. Diagnostic tell: **if adding
instrumentation makes a rendering bug disappear, suspect register clobbering in
hand-written asm**, not engine logic (WallRefresh/MovePWalls/PushWall were
verified line-for-line against upstream Wolf4SDL first).

**Toolchain trap, hit twice:** `add 16, rN` silently assembles as
`add -16, rN`. V810's ADD immediate form is a 5-bit SIGNED field (-16..+15) and
the assembler neither errors nor warns. Both instances were pointer bumps in
wolf_scalepost.S and both produced blank/garbled walls. Use `addi 16, rN, rN`.
Audit with:

    for f in platform/*.S; do awk -v F="$f" '/^[[:space:]]*add[[:space:]]+-?[0-9]+,/ {
      match($0,/add[[:space:]]+(-?[0-9]+)/,m); v=m[1]+0
      if (v>15 || v<-16) print F": "NR": "$0 }' "$f"; done

**Measured, not adopted:** `-Os` globally (620 static / 11.26 fps -- a clear
regression despite the icache pressure); `-msda` small-data addressing (would
cut a `movhi`+`ld.w` pair to one instruction for every global access, but
needs linker-script work: `-fdata-sections` puts small globals in `.bss.<name>`
rather than `.sbss`, and the prebuilt libc's `.data` is outside `__gp`'s
+/-32 KB reach, so `__ctype_ptr__` relocations truncate).

**What the profile looks like now** (movement run, per-symbol via
`bench/prof_symbols.py`, added this pass): ScalePost_Build + ScalePost_Blast
~53%, WallRefresh ~12.5%, Hit*Wall ~8.6%, ScalePost ~4%, CalcHeight ~2.3%.
The floor is the KRAM port itself: 30720 out.h per frame at ~8.3 cycles is
~21% of all cycles and cannot be reduced without changing resolution or the
240-row column height. Remaining leads are the icache (7.7% miss rate, and
WallRefresh is still ~2/3 icache stall at 1500 bytes against a 1 KB
direct-mapped cache) and hoisting WallRefresh's per-column quadrant branch,
since pixelangle[] is monotonic so the column sweep crosses at most two
quadrant boundaries.

**Verification for every step in the table:** BENCH static screenshots at
fields 1400/2000/3000, 3D view rows 0-207 byte-compared against the previous
step -- byte-identical at all three for every change except post coalescing
itself (which intentionally changes merged columns' heights, per DOS) and the
r20 fix (which changes nothing in that scene, since the corrupted register held
nothing live there). Normal (non-BENCH) build verified booting to title and
START-menu. Sliding pushwalls re-verified rendering correctly on the final
build with a scripted E1M1 harness.

## 2026-07-22 pass: HitHorizDoor/HitVertDoor consolidation (measured, NOT adopted)

Following the 20 fps pass above (HEAD `7a49766`, static(3000)=503, movement
1032/3050 fields = **20.28 fps**, reconfirmed fresh at session start), the
next profile (movement run, `bench/prof_symbols.py`) put `WallRefresh` far
ahead of every other symbol on icache misses alone: 16,412,566 misses over
the run (~40% of ALL RAM-code icache misses system-wide), despite being only
12.67% of RAM-code cycles -- consistent with the per-column hot cluster
{WallRefresh, ScalePost, Hit*Wall, Hit*Door, StartVertPost, StartHorizPost,
CalcHeight} spanning most of the 1 KB direct-mapped icache (already
documented in the "ScalePost_Column icache placement" investigation above).

`HitHorizDoor`/`HitVertDoor` (src/wl_draw.c) are near-identical 454-byte
duplicates differing only in which axis they step. Consolidating them into a
shared `StartDoorPost()` helper cut 238 bytes (908 -> 670) of duplication out
of the hot cluster, confirmed via `v810-nm` size diff.

**Result: reproducible regression, not adopted.** Measured twice (the
emulator is deterministic, so a repeat run reproduces exactly): movement
1032 -> 977 presents = **19.20 fps (-5.3%)**. Reverted (`git stash drop` after
confirming a clean rebuild reproduces 20.28 fps exactly). Likely cause: the
new call site adds a guaranteed icache miss on entry, and shrinking + relinking
shifts every subsequent function's link address, which can move something
into a worse alias collision on this direct-mapped cache -- the same failure
mode the "ScalePost_Column icache placement" investigation already
documented for a different function set. **This reconfirms that standing
conclusion: on this 1 KB direct-mapped icache, code-size reduction alone
(without controlling the resulting link addresses) is not safely assumed to
be a win** -- a second, independent data point for it, not a coincidence.

No code changes landed. This entry documents the negative result per this
file's convention.

## 2026-07-22 pass: WallRefresh binary-search quadrant dispatch (landed, small real win)

Follow-up to the entry above, investigating the same WallRefresh icache-miss
concentration from a different angle -- literally: WallRefresh's per-column
angle-quadrant setup (deciding `xtilestep`/`ytilestep`/`xstep`/`ystep`/
`xpartial`/`ypartial` from which 90-degree arc `angle` falls in) was
originally a 4-way `if/else if` chain tested in fixed order (0-89, then
90-179, then 180-269, then 270-359), so a column whose angle lands in the
last arc pays 3 sequential failed compares before reaching it, every single
column (up to 256/frame).

**Monotonicity check (done before writing any code, per this pass's own
directive not to take it on faith).** `pixelangle[]` is built once in
`BuildTables()` (src/wl_main.c:799-812): for `i` in `[0,halfview)`,
`pixelangle[halfview-1-i] = intang` and `pixelangle[halfview+i] = -intang`,
where `intang` is monotonically increasing in `i` (it's an atan-derived
degree measure of a monotonically increasing tangent argument). Walking
array index low-to-high is therefore walking `i` high-to-low on the first
half (intang decreasing) then `i` low-to-high on the second half with a sign
flip (also decreasing) -- `pixelangle[]` is provably monotonically
non-increasing across its whole domain, positive-max at index 0 down to
~0 at the center down to its negative minimum at the last index. Since
`angle = midangle + pixelangle[pixx]`, the raw (pre-wrap) angle is therefore
also monotonically decreasing as `pixx` sweeps a whole frame's columns. The
`angle<0`/`angle>=ANG360` wrap correction can each only fire once per sweep
(the Wolf3D FOV span is far under 360 degrees), so the wrapped angle forms at
most 2 monotonically-decreasing runs per frame (one before, one after a
single +ANG360 wrap jump), each spanning well under 90 degrees -- so each run
crosses at most 1 of the 3 internal quadrant boundaries, at most 2 crossings
total per frame. Confirmed directly against the code, not assumed.

**Design choice: binary search, not cross-column quadrant caching.** The
obvious next step per the monotonicity result would be a state machine
caching the current quadrant across columns (at most ~2 recomputes/frame
instead of up to 256). Not attempted: it needs new persistent state, careful
handling of the wrap-jump discontinuity (the one place a monotonic assumption
briefly breaks), and -- per the entry immediately above -- ANY code-size or
control-flow change in this exact cluster has now twice shown it can regress
fps via icache-alias shift, so a bigger, riskier rewrite for a saving that's
inherently capped low (this chain was already only 1-3 sequential compares,
not a full recompute -- the 2 `FixedMul` calls that follow run unconditionally
every column regardless of quadrant, contrary to this investigation's
starting hypothesis) wasn't a good risk/reward trade. Instead: reorder the
same 4 branches as a binary search (`angle<ANG180` first, then `angle<ANG90`
or `angle<ANG270`), which bounds every arc to at most 2 compares instead of
up to 3, carries no cross-column state (so no wrap-edge risk), and is checked
directly against the measured-fragile pattern by just building and measuring
rather than assuming safety.

**Measured** (fresh baseline reconfirmed same as the entry above: static=503,
movement=1032/3050=20.28 fps):

| metric | before | after |
|---|---|---|
| `g_bench_present_count`, static 0-3000 | 503 | 507 |
| movement run 1300-4350 (3050 fields) | 1032 = 20.28 fps | **1045 = 20.54 fps (+1.3%)** |
| instructions/field (movement profile) | 127409 | 128164 |
| icache miss-rate (movement profile) | 6.714% | 6.531% |
| WallRefresh cycles (movement profile) | 166,153,870 | 158,335,753 (-4.7%) |
| WallRefresh icache misses (movement profile) | 16,412,566 | 15,584,424 |

Both the static and movement present-count signals moved the same direction
(unlike the door-consolidation entry above, where both dropped together) --
a real, reproducible, same-direction win, not noise. Instructions/field went
up slightly (more branch-chain instructions emitted for the nested form) but
icache miss-rate improved anyway, and WallRefresh's own attributed cost
dropped -- consistent with fewer total taken/not-taken branches executed
across the column sweep outweighing the small code-size cost.

**Verification.** `--screenshot` byte-compare at fields 1400/2000/3000/3500
(movement run) against a freshly rebuilt pre-change baseline: **0 diff
pixels at all four fields, including the HUD strip** (not even the usual
benign blink-cycle artifact -- this change touches no rendering-visible state
differently at all, only branch order). Normal (non-BENCH) build verified via
matched git worktrees (`WL6_DIR`/`LIBPCFX` absolute paths, `CDDA_DIR` pointed
at a symlinked `../Music`, see the bench-methodology memory) at title-screen
fields 1100/1400/2300: **0 diff pixels**, confirming no behavior change
outside WallRefresh's own call path.

**Where this leaves the WallRefresh icache-miss lever:** the safe, low-risk
half of it (branch-count reduction with zero new state) is landed. The
bigger remaining piece -- cross-column quadrant caching, or shrinking the
{WallRefresh, ScalePost, Hit*Wall, Hit*Door, StartVertPost, StartHorizPost,
CalcHeight} cluster's total footprint below the 1 KB icache the way the dead
`.pcfx_hot` placement attempt tried and failed to do (see the icache-placement
investigation above: the cluster spans 846 of 1024 sets, leaving no room to
relocate anything out of it) -- both remain open, both need either real
address control (not yet available with this toolchain/linker setup) or a
larger, carefully-staged rewrite to attempt safely. Movement fps: 20.28 ->
**20.54** this pass (+1.3%), continuing the incremental climb toward the
30 fps target from this session's directive.

## 2026-07-22 pass: HitHorizDoor/HitVertDoor consolidation (measured, NOT adopted)

Fresh baseline at HEAD `274d5c1` (re-measured, matches the last table entry's
20.36 fps within noise): static(3000)=503, movement(1300-4350)=1032/3050
fields = **20.28 fps**. A movement-run symbol profile (`bench/prof_symbols.py`)
showed WallRefresh has by far the largest icache-miss count of any single
symbol (16.4M over the run, ~40% of all RAM-code icache misses), consistent
with the per-column hot cluster {WallRefresh, ScalePost, Hit*Wall, Hit*Door,
Start*Post, CalcHeight} spanning far more than the 1 KB direct-mapped icache
(WallRefresh alone is 1500 bytes). The "ScalePost_Column icache placement"
investigation above already ruled out fixing this by *rearranging* the
cluster; this pass asked whether *shrinking* it (the precondition that
investigation's own writeup names) helps.

`HitHorizDoor`/`HitVertDoor` (src/wl_draw.c) were near-byte-identical
duplicates (454 bytes each): same `lastside==2` merge check shape, same
`lastside=2`/`lasttilehit`/`lasttexture` assignment, same `CalcHeight()` call,
same `postx`/`postwidth` setup, same three-way lock-state switch -- differing
only in which intercept feeds `texture` (caller-side, unavoidable) and a
compile-time-constant page-offset base (0 vs 1, 6 vs 7, 4 vs 5). Extracted the
common tail into a shared `static __attribute__((noinline)) StartDoorPost(int
texture, int doorpage_base)`, parameterized on the page-offset base (the lock
switch's other two arms become `doorpage_base+6`/`doorpage_base+4`, verified
by hand against both original tables). `v810-nm` confirmed the size win:
454+454 -> 206+206+258(shared) = 908 -> 670 bytes, -238 bytes (-26%) of this
duplication removed from the cluster.

**Result: reproducible regression, not a wash.** `bash bench/measure.sh` (run
twice, identical both times -- the headless emulator is deterministic given
the same inputs, so this isn't measurement noise): static(3000) 503 -> 501,
movement 1032 -> 977/3050 fields = **19.20 fps** (-5.3% vs. the 20.28 fps
baseline). Reverted (`git stash drop` after confirming a clean re-checkout
reproduces 20.28 fps exactly) rather than committed.

**Why a smaller cluster made things worse, not better, on THIS direct-mapped
icache:** two plausible costs, neither measured in isolation this pass (not
worth the extra probe complexity once the raw number was already a clear
regression), both consistent with the "ScalePost_Column icache placement"
entry's own conclusion that rearrangement/consolidation on this 1 KB
direct-mapped cache is unpredictable without controlling the *exact*
resulting addresses: (1) `StartDoorPost` is a new call target neither
`HitHorizDoor` nor `HitVertDoor` previously needed -- every door hit that
isn't a same-post merge now pays one extra `jal`/`jmp[lp]` pair plus a
guaranteed first-fetch icache miss on a *third* function instead of the
work being straight-line inside the two-instruction-cheaper originals; (2)
shrinking+relinking shifts the address of every function after it in the
link order, which can move an unrelated hot function into a WORSE alias
collision than before, exactly the "attempt 4... a new maximal-miss bucket"
failure mode the placement investigation above already hit. Net: this
project's icache is sensitive enough to exact layout that even a
*strictly smaller, strictly less duplicated* cluster is not safe to assume
is a win -- it has to be measured, and here it wasn't one.

**Not a good next lever without a way to pin addresses.** Confirms (rather
than contradicts) the placement investigation's standing conclusion: the
combination of code-size reduction AND full address control (not just one)
is what would be needed to make cluster-shrinking pay off, and this repo
doesn't have a working recipe for the latter yet (the `--gc-sections`
filler-discard trap from that investigation is still the closest lead).
Baseline is unchanged from this pass's start: 20.28 fps movement, 503 static.
The next candidate worth trying is WallRefresh's own per-column angle-quadrant
setup (4-way if/else + 2 FixedMul calls) -- pixelangle[] is provably
monotonic (src/wl_main.c's BuildTables, `pixelangle[halfview-1-i]=intang`
/ `pixelangle[halfview+i]=-intang`), so the wrapped `angle` the loop computes
crosses at most 2 of the 4 quadrant boundaries in a whole frame's column
sweep -- tracking quadrant state across columns instead of recomputing which
one it's in (already flagged as a lead in the "What the profile looks like
now" section above) would cut *executed* branches without touching any
function's size or address, sidestepping this pass's whole failure mode. Not
attempted this pass (ran out of budget after the negative result above).

(Editor's note: the WallRefresh binary-search idea above was landed in the
very next pass -- see "WallRefresh binary-search quadrant dispatch" earlier
in this file, +1.3% -- before the DRAM-data-penalty pass below started.)

## 2026-07-22 pass: WOLF_COLHOT -- co-locating WallRefresh's per-column scalar/pointer block (landed, small real win)

Every prior pass in this file chased the **code** half of the "2 KiB DRAM
page penalties" section (`code-refill=13841 cyc/field`, the icache-miss-rate
number) -- the **data** half (`data=26417 cyc/field`, ~7.4% of a field, always
the LARGER of the two) had never been investigated. Read the emulator's own
model first (`pcfxemu/mednafen/hw_cpu/v810/v810_cpu.c`'s `V810_RDCACHE` for
when `v810p_ram_ifetch` is set -- only on an actual icache-miss RAM refill,
never on a hit -- and `pcfxemu/mednafen/pcfx/mem-handler.inc`'s `RAMLPCHECK`,
invoked from every `mem_rbyte`/`mem_rhword`/`mem_rword`/write for addresses
<= 0x1FFFFF) to confirm exactly what the counter means before touching any
code: `shell/emu/core.cpp` keeps **one single global "last DRAM page"
tracker** (`RAM_LPA`, reset once at boot) shared across ALL main-RAM traffic
-- code-fetch refills AND every ordinary data load/store alike. Any two
back-to-back RAM accesses whose 2 KiB-aligned page differs cost +3 cycles,
tagged "code" if the access that paid it was an icache refill, "data"
otherwise. Since icache hits never touch `RAM_LPA` at all, in a tight
per-column loop the "data" counter is overwhelmingly driven by how far apart
the C code's own global/heap accesses are laid out in memory, not by
anything algorithmic.

**What the hot column touches, and where it actually lives.** `v810-nm`
against a fresh build showed `wallheight`/`pixelangle` (both heap pointers,
the real data SafeMalloc'd once at startup), `postsource`, `viewangle`,
`midangle` (all tiny scalars/pointers, <=4 bytes each) sitting only ~440
bytes apart in the link -- already accidentally fine -- but `finetangent[]`
(3600 bytes, read every column for the ray-angle lookup) landed **5408
bytes away** from that cluster, and `actorat`/`spotvis`/`tilemap` (large
per-tile tables, 4-16 KB each, also touched every column via Hit*Wall) were
scattered further still. All of these are plain (non-`static`) globals
without initializers, i.e. **tentative definitions** -- with
`-fdata-sections` on, GCC still folds these into the linker's default
COMMON-symbol merging (a single generic 65 KB `.bss` blob, confirmed via
`readelf -S`), bypassing the individual `.bss.<name>` sections
`-fdata-sections` would otherwise give real definitions. That's *why* they
were scattered: nothing in the source asked for adjacency, and the default
mechanism that would normally let per-symbol sections be reordered doesn't
apply to COMMON symbols at all.

**Fix, scoped narrow.** `actorat`/`spotvis`/`tilemap` are each larger than
one 2 KiB page on their own, so no reordering makes them stop straddling
page boundaries -- out of scope for a quick, low-risk pass. The small
scalar/pointer cluster plus `finetangent[]` (total 3620 bytes, spans at most
2 pages) was in scope: `#define WOLF_COLHOT
__attribute__((section(".wolf_col_hot")))` (src/wl_draw.c) on `wallheight`,
`pixelangle`, `postsource`, `viewangle`, `midangle`, `finetangent[]` --
an explicit `section` attribute forces a real, individually-placeable
section even for a tentative definition, with zero blast radius outside
these 6 symbols (no `-fno-common` project-wide, no touching anything else's
layout). `platform/pcfx_hot.ld` places `.wolf_col_hot` `ALIGN(2048)`,
`INSERT BEFORE .bss`. `v810-nm`/`readelf -S` confirmed the result: all 6
symbols now packed into 0x47800-0x4861e (0xe24 = 3620 bytes), a single
2 KiB-aligned PROGBITS section, replacing what was previously scattered
across the whole 65 KB generic blob.

This is a fundamentally lower-risk category of change than every prior
code-placement attempt in this file: DRAM pages don't have a "collision"/
aliasing concept the way a direct-mapped icache's sets do (see the
`.pcfx_hot` and door-consolidation investigations above) -- two accesses
either share a page or they don't, and there is no way moving one small,
purely-additive block closer together can make some *other* pair of
accesses newly collide the way icache-set rearrangement provably did in
both those prior attempts.

**Verification.** BENCH static-run `--screenshot` (no `--commands`, the
project's established low-noise regression check): **byte-identical at
fields 1400/2000/3000/3500, 3D view AND HUD strip, 0 diff pixels anywhere**
-- stronger than the usual "benign blink artifact" result, consistent with
this change altering no value the game ever computes, only where it lives.
A `--commands bench/movement.cmds`-driven screenshot compare at the same
four fields showed 1400/2000 identical but 3000/3500 diverging across most
of the frame -- investigated and NOT a correctness bug: the program image
grew by exactly 4096 bytes (37908480 -> 37912576, the `ALIGN(2048)`
padding), which shifts the CD boot-load's field-count by a small, one-time
amount (the same category of artifact the "CalcHeight leafification" entry
above already documented, present-count shifting by a constant boot-load
offset, not a per-frame regression); since `bench/movement.cmds` drives real
gameplay (monsters, not just camera), a shifted start-of-gameplay field
compounds into a materially different dynamic scene by field 3000 even
though the *static*, camera-only regression check (which isolates exactly
this confound, per this file's own established methodology) is perfectly
clean. Normal (non-BENCH) build verified byte-identical at title-screen
fields 1100/1400/2300 via matched builds (a plain re-checkout comparison,
`pcfxemu/` is gitignored so a `git worktree` checkout needs the emulator
binary run from outside the worktree against the worktree's own `.cue`).

**Measured:** `bash bench/measure.sh` static(3000) 507 -> 508, movement
1045 -> 1050 presents/3050 fields, **20.54 -> 20.64 fps (+0.5%)**. Small,
but the DRAM-page-penalty profile line moved in the expected direction and
by a materially larger margin than the fps signal's own quantization noise:
data penalty **26417 -> 25219 cyc/field (-4.5%)**, plus icache miss-rate
also improved (6.714% -> 6.529%) as a side effect of the smaller, more
compact `.bss` layout pulling some hot pointers' code (which loads their
addresses via `movhi`/`movea` pairs referencing nearby constants) into
fewer distinct cache lines. Real, verified, same-direction across every
signal measured -- just a small one, since only ~3.6 KB of the whole
per-column working set was actually in scope to move.

**Committed:** `7ccd072` -- `Wolf3D PC-FX: co-locate WallRefresh's hot
scalar/pointer block (WOLF_COLHOT)` (src/wl_draw.c, platform/pcfx_hot.ld).
Milestone: `wolf-pcfx-milestones/2026-07-22_7ccd072_wolf-colhot-20.64fps/`.

**Best next lever:** the same `__attribute__((section(...)))` mechanism
generalizes -- `spotvis`/`tilemap` (4 KB each) and `actorat` (16 KB) are
each too big to fit one page alone, but placing spotvis+tilemap adjacently
(8 KB, still touched together on nearly every Hit*Wall call) at least
bounds their mutual crossing to a fixed, page-aligned 4-page run instead of
wherever COMMON-merging happens to put them relative to each other and
everything else in the 65 KB blob -- untried this pass, and unlike the
scalar cluster here, worth a dedicated profile-verified pass of its own
given the larger size. `finetangent[]`'s own read pattern (single index per
column, monotonic like `pixelangle[]`) was not specifically profiled in
isolation -- a per-symbol breakdown of which BSS blob transitions the
`data` counter actually clears most often (not currently exposed by the
profiler; would need a small patch to `v810_profile.c` to bucket page
penalties by source PC, mirroring the existing icache-miss PC buckets)
would turn the rest of this investigation from informed-guess into
measured, the same way the icache side of this file already is.

## 2026-07-22 pass: PC-bucketed DRAM data-penalty profiling, and what it found (tooling landed locally; no wolf_pcfx code change this pass)

Starting point: HEAD `d0acb9e`, **20.64 fps** (movement 1050/3050 fields,
static 508/3000). Following up on the previous pass's own "best next
lever" note above -- it explicitly flagged that the DRAM `data` page
penalty (25219 cyc/field, ~7.4% of a field) had no per-PC breakdown, so
every prior investigation of it (including the WOLF_COLHOT pass) had to
guess targets via `v810-nm` address proximity rather than measure them
directly.

**Tooling added (`pcfxemu/`, NOT part of this git repo -- see caveat
below): PC-bucketed attribution for the DRAM data-page penalty**, mirroring
the existing icache-miss histogram. `mednafen/hw_cpu/v810/v810_profile.{c,h}`
gained a second 32-byte-bucket histogram (`v810p_pc_datapen[]`) alongside
the existing cycle/icache-miss ones, populated from `shell/emu/core.c`'s
`RAMLPCHECK`/`RAMLP_PROFILE_PEN` macro (the exact mechanism traced by the
prior pass: a single global `RAM_LPA` last-touched-page tracker, shared
between icache-refill reads and ordinary data loads/stores, charging +3 cyc
on any page change). New env var `V810_PROF_DRAM_OUT` writes this
histogram to CSV, independent of the existing `V810_PROF_OUT`.

**The non-obvious finding that came out of building this: the "data"
counter itself is contaminated by icache activity, and the tool had to be
extended a second time to separate the two.** Because `RAM_LPA` is one
shared tracker, a data access immediately following an icache-miss refill
registers as a "data" page-change even though the actual cause was the
*code* fetch, not the data access pattern -- exactly mirroring the already
-documented "code-refill after-DATA (ping-pong, unfixable)" case, just
with the roles reversed. Added the mirror-image split (`v810p_dram_data_
after_code` / `_after_data`, plus a second per-PC histogram column
`datapen_after_data` isolating only the genuinely data-triggered subset)
to quantify this before trusting the raw number. Result, movement run
(1300-4350 fields... actually the full 0-4350 run, matching the existing
profile methodology): of 36,452,997 total "data" page-change events,
**48.6% (17.7M) are icache-refill-induced (not fixable by data layout at
all)**, and only **51.3% (18.7M) are genuine data-to-data thrash** -- i.e.
the addressable ceiling for any data-placement fix is at most half of the
raw 25219 cyc/field the summary line reports, not the whole thing.

**Per-symbol breakdown of the genuine (after-DATA) subset** (top of 20):

    _ScalePost_Build   11,079,797 events  59.20% of all genuine data-thrash
    _WallRefresh        3,585,772 events  19.16%
    _HitVertWall         1,108,314 events   5.92%
    _lz4_depack            853,726 events   4.56%  (boot-only, not per-frame)
    _DrawScaleds            611,281 events   3.27%
    _HitHorizWall           293,974 events   1.57%

**`ScalePost_Build` alone is 59% of ALL genuinely-fixable data-page-thrash
in the whole movement run** -- a single, precisely measured target, not a
guess. Root cause (read from `platform/wolf_scalepost.S`, not yet changed):
the texel stepper alternates `ld.b [texptr]` (walking a 64-byte VSWAP
texture column, effectively unrelated address per call) with `st.h [dst]`
(the caller's small, page-local RAM word buffer) on almost every step for
steep/near walls -- a genuine read-page/write-page ping-pong, once per
texel transition, for the whole column. Theoretical ceiling if fully
eliminated: 11,079,797 events x 3 cyc / 4350 frames = **7643 cyc/field
(2.14% of a field)** -- real, but not eliminable by placement tricks (the
two pages involved are fundamentally different every call); would need a
prefetch-the-whole-column-into-a-local-buffer restructure of
`ScalePost_Build` (up to 64 bytes, TEXTURESIZE, fits easily in one page or
even the existing `dst` buffer's own page) so the row loop reads only from
already-page-local memory after one priming burst read, replacing N
scattered read/write alternations with 1 sequential read + N page-local
writes.

**Not attempted this pass** -- this is a real rewrite of the same hand-
scheduled hot loop `ScalePost_Build`/`ScalePost_Blast` already occupy
(58% of RAM-code cycles per the 2026-07-22 post-coalescing pass above),
with the same category of correctness risk (texture-exhaustion edge
cases, parity bookkeeping, r20+ register-safety) that pass's own header
comment warns about, and deserves its own dedicated profile-verified pass
with the full screenshot methodology, not a rushed addition at the end of
a tooling pass.

**Caveat: the profiler patch is NOT part of this git repository.**
`pcfxemu/` is untracked here (confirmed via `git status`/`git log --
pcfxemu`, empty) -- it is a working copy of the sibling
`/home/anonymous/Documents/DEV/DoomPCFX/pcfxemu` checkout, not vendored
into wolf-pcfx. The three edited files are `mednafen/hw_cpu/v810/
v810_profile.h`, `mednafen/hw_cpu/v810/v810_profile.c`, and `shell/emu/
core.c` (only the `RAMLP_PROFILE_PEN` macro and its externs) -- a future
pass reusing this tool needs to re-apply those edits (or persist them in
whatever repo actually owns `pcfxemu/`) before `V810_PROF_DRAM_OUT` will
exist; `PROFILE=1` builds without the patch still work exactly as before
(the addition is purely additive, gated the same way the existing
histogram is).

**Where this leaves the 30 fps goal:** still 20.64 fps (unchanged --
no wolf_pcfx code touched this pass). But the DRAM-data-penalty
investigation the previous two passes both flagged as needing better
tooling now has one, and it turned a genuine "spend a pass moving
spotvis/tilemap around and hope" plan into a precisely quantified, ranked
target list: `ScalePost_Build`'s texptr/dst ping-pong first (2.14% of a
field ceiling, single-symbol, root cause understood), then `WallRefresh`
(19% of the genuine total, likely `tilemap`/`spotvis`/`actorat` per the
prior pass's hypothesis, not yet individually confirmed), well ahead of
anything else on the list.

## 2026-07-22 pass: ScalePost_Build texture-column prefetch (measured, NOT adopted)

The natural next step from the PC-bucketed DRAM data-penalty pass above:
`ScalePost_Build`'s texel stepper reads `texptr` (walking backward through a
VSWAP wall-texture column, up to `TEXTURESIZE`=64 bytes) interleaved with
`st.h` writes to `dst` (the RAM post buffer) and `out.h` to the fixed KRAM
port -- exactly the page-ping-pong the prior pass's profiling pinned as 59.2%
of all genuine (non-icache-induced) DRAM data-page-penalty cycles, ~7643
cyc/field (~2.14% of a field) of theoretical ceiling if eliminated.

**Implemented** (platform/wolf_scalepost.S, src/wl_draw.c): a new
`.Ltex_entry` prologue copies exactly `remaining` bytes --
`texptr[-(remaining-1)..0]`, i.e. `postsource[0..yw]` -- into a small fixed
64-byte scratch buffer (`g_scalepost_texscratch`) in ONE tight sequential
read/write burst, then re-points `r11` at the copy's last byte (mirroring
texptr's original highest-index position) so the stepper below is completely
unmodified: same backward walk, same `remaining` (r12) countdown, same
exhaustion logic, just against the scratch copy instead of VSWAP. Uses only
already-caller-saved r13/r14/r15/r18 as scratch (r18 restored to 0
immediately after, matching the existing unconditional `pending=0` init).

**Correctness: verified pixel-exact.** `--screenshot` byte-compare (static,
3000 fields) against a freshly rebuilt pre-change baseline: 158 diff pixels,
ALL confined to rows 217-236 (inside the documented benign HUD blink-cycle
strip, rows 217-239) -- the 3D view (rows 0-207) is bit-for-bit identical.
`v810-objdump` confirmed the generated code matches the intended register
plan exactly (do-while copy loop, no register outside r6..r19 touched,
`remaining` itself never modified before the stepper starts).

**Result: real, substantial regression -- reverted.** `bash bench/measure.sh`:
movement 1050->881 presents/3050 fields, **20.64 -> 17.31 fps (-16.1%)**.
Static 508->435. A follow-up profile explains why: `ScalePost_Build`'s own
share of RAM-code cycles rose from 35.21% to **43.23%** (CPI 1.84->2.07,
icache misses 3.7M->4.77M from the routine's larger body). The fix's own
fixed cost dominates: the copy loop is ~6 instructions (ld.b/st.b/three
add/bgt) per byte, paid on EVERY `ScalePost_Build` call (once per coalesced
post, not once per column) for up to 64 bytes -- at a typical `remaining` in
the tens, that is easily hundreds of extra cycles per post, dwarfing the
theoretical ~2%-of-a-field ceiling the interleaved-access penalty it targets
could ever have saved. The prior pass's 7643 cyc/field figure was a ceiling
on the COST BEING ELIMINATED (occasional +3cyc page-crossing penalties), not
a budget available to spend on eliminating it -- this pass conflated the two.
Confirmed the regression is real and reproducible (not measurement noise) by
rebuilding a clean revert and re-measuring: **508/1050 (20.64 fps) exactly
reproduced**, matching the pre-pass baseline bit for bit.

**Lesson for future DRAM-data-penalty work:** any fix must cost less, per
execution, than the page-crossing penalty it removes (`+3 cyc`, paid only
at an actual page boundary, not per byte). A per-byte copy/relocation scheme
can only pay off if the copy is either (a) done far less often than the
scattered accesses it replaces (not the case here -- one copy per post,
same call frequency as the stepper it feeds), or (b) cheaper per byte than
the stepper's own per-byte cost, which a 6-instruction copy is not against
a 2-3 cyc/byte-amortized `+3` occasional penalty. This is the same shape of
lesson as the door-consolidation and ScalePost_Column-placement negative
results above: a plausible, profiler-identified cost is not automatically a
safely fixable one without modeling the fix's own overhead against it first.

**No milestone folder created** (nothing shipped this pass -- HEAD is
unchanged from the PC-bucketed-profiling commit above). `WallRefresh`'s 19%
share of the genuine DRAM data-penalty total (the prior pass's other named
target, via `tilemap`/`spotvis`/`actorat`, not yet individually confirmed)
remains the best next lever in this category -- but any implementation
there should budget for the same fixed-cost-vs-penalty-saved check this
pass skipped, ideally BEFORE writing the asm, not after measuring a
regression.

## 2026-07-22 pass: searching for the next zero-marginal-cost win (measured, NOT adopted)

Starting point: HEAD `3412068`, static(3000)=508, movement 1050/3050 fields =
**20.64 fps** (unchanged since the WOLF_COLHOT pass). This pass's brief,
per the project owner's observed pattern across the last several passes:
cheap, near-zero-marginal-cost changes (branch reordering, data/code
placement -- no new instructions on the hot path) have landed real wins;
expensive changes (added copy loops, code that shrinks-then-relinks) have
regressed, sometimes badly. This pass specifically hunted for the next item
in the cheap category, using the PC-bucketed DRAM data-penalty tool added
last pass (local-only, `pcfxemu/` is untracked in this repo -- rebuild with
`cd pcfxemu && make -f Makefile.headless PROFILE=1 PRGNAME=pcfx-headless-prof`,
env vars `V810_PROF_OUT`/`V810_PROF_DRAM_OUT`).

**Lead 1: extend WOLF_COLHOT to WallRefresh's second scalar cluster --
tried, real (small) regression, reverted.** A fresh symbol-level breakdown of
the genuine (after-DATA, layout-addressable) DRAM data-penalty confirmed the
prior pass's numbers: `ScalePost_Build` 59.2%, `WallRefresh` 19.2%,
`HitVertWall` 5.9% of the 18.7M genuine events. Inspecting `v810-nm`'s symbol
table showed WallRefresh's OTHER per-column scalars -- `xtile`/`ytile`/
`xtilestep`/`ytilestep`/`xinttile`/`yinttile`/`xintercept`/`yintercept`/
`focaltx`/`focalty`/`xpartialup`/`xpartialdown`/`ypartialup`/`ypartialdown`/
`viewx`/`viewy`/`texdelta`/`lastside`/`pixx` -- were NOT covered by the
first WOLF_COLHOT batch (that one only covers `wallheight`/`pixelangle`/
`finetangent`/`viewangle`/`postsource`/`midangle`) and were scattered up to
~30 KB apart from each other and from the first batch, purely an artifact of
gcc's default COMMON-symbol ordering, despite all being touched together on
every WallRefresh column. All of these are defined directly in src/wl_draw.c
(no extern-elsewhere complication), so tagging them `WOLF_COLHOT` looked like
exactly the same zero-instruction-cost mechanism that landed the first batch's
real win.

Implemented: added `WOLF_COLHOT` to all 19 symbols above (`.wolf_col_hot`
section grew 3620 -> 3684 bytes, still spanning the same two 2 KiB pages,
`0xe24` -> `0xe64` per `v810-objdump -h`). Zero new instructions anywhere --
purely a linker-placement change, same as the original WOLF_COLHOT commit.

Measured (`bash bench/measure.sh`), and reconfirmed the direction twice by
rebuilding both the unmodified baseline and the change back-to-back in the
same session (this emulator is deterministic, so an exact-repeat check rules
out run-to-run noise): baseline **508/1050 (20.64 fps)** both times;
with the extended WOLF_COLHOT, **508/1042 (20.48 fps, -0.8%)** both times.
Static count held flat (508 both ways) -- the loss is entirely in the
movement run. Not investigated further given this pass's budget (would need
per-PC data-penalty attribution before and after to isolate which of the 19
newly-moved symbols is responsible, versus which pre-existing symbol got
pushed further away as a side effect of the section growing by 64 bytes) --
reverted (`git checkout -- src/wl_draw.c`), HEAD unchanged.

**Lesson:** even a genuinely zero-added-instruction placement change is not
automatically safe to assume a win -- grouping "these variables are read
together in one function" is necessary but not sufficient; moving them can
still worsen SOME OTHER access pattern (a different function's proximity to
one of the same symbols, or a knock-on shift of whatever used to sit at that
address) that a naive per-function view doesn't see. The first WOLF_COLHOT
batch happening to land as a clean win doesn't generalize to "more of the
same trick is more of the same win" without re-measuring each time, exactly
like every code-size trick already documented in this file.

**Lead 2: reorder HitVertWall/HitHorizWall's merge-check short-circuit chain
-- checked, no case for a change found.** Both functions already check the
cheapest field first (`lastside == N`, a single compare) before the more
expensive `lastintercept`/`lasttilehit`/`lasttexture` comparisons, and the
prior "Hit*Wall merge fast path split out" pass (see the 2026-07-22 DOS
post-coalescing section above) already isolated this exact fast path into
its own hot leaf. Given the post-coalescing scheme's own histogram (92% of
wall-drawing WORD-work in runs of 2-5), most WallRefresh columns are
non-first columns of a run and DO take the merge path, but the chain is
already ordered to fail fast on the (less common but still frequent, one per
run) miss case too -- no reordering candidate found that isn't already
applied.

**Lead 3: gcc-generated flag-stall pattern in the hot cluster -- not
pursued.** The flag-use-stall profile section (still ~6.7% of a field) is
dominated by the project's own hand-written .S files, which already apply
the flag-neutral-filler trick deliberately. Finding a *specific, recurring*
gcc-generated instance in C code worth a source-level reorder would need a
disassembly-level sweep of the whole hot cluster's compiler output, which
this pass's remaining budget didn't cover -- flagged as unstarted, not ruled
out.

**No milestone folder created** (nothing shipped, HEAD unchanged from
`3412068`). **Best next lever:** the DRAM-data-penalty category has now had
two placement attempts (one win, one small loss) and one costly-rewrite
attempt (one big loss) -- diminishing returns on this specific angle without
per-PC before/after attribution to actually see WHY a placement change wins
or loses, rather than reasoning about it from the function-level view alone.
`ScalePost_Build`'s 59.2% remains the largest single genuine-penalty source
but is now known to need something smarter than either a placement tweak
(texptr walks 64 bytes, doesn't fit in one page-adjacent group) or a copy
loop (already shown to cost more than it saves) -- e.g. restructuring the
stepper to consume texture bytes in one forward burst per post instead of a
backward walk interleaved with dst writes, which is a genuine algorithm
change to this project's highest-risk hot asm and deserves its own
dedicated, carefully-scoped pass rather than a quick follow-on here.

## 2026-07-22 pass: ScalePost_Build forward-burst reorder (ruled out, no new information) + flag-stall/branch-cycle investigation (measured, NOT adopted)

Two follow-ups from the pass above, HEAD `64b2e6b` throughout, **20.64 fps
unchanged** (movement 1050/3050 fields, static(3000)=508).

**Forward-burst re-check.** Read `ScalePost_Build`'s stepper
(`platform/wolf_scalepost.S`) and `ScalePost()`'s call site (src/wl_draw.c)
in full to check whether the "forward burst" idea flagged above is actually
distinct from the already-reverted prefetch-copy pass. It is not: `yd`
(`wallheight[postx]>>3`, the per-row texture step) makes the stepper's
texel-consumption either repeat a texel (`ywcount>0`, near-wall
magnification, zero bytes read) or step forward by one-or-more bytes via the
do-while at `.Lt_odd_rf`/`.Lt_even_rf` (`ywcount<=0`, far-wall
minification) -- but every `ld.b` that DOES fire strictly decrements
`texptr` by exactly 1 from the last one. The byte-consumption order is
*already* a plain monotonic sequential scan; there is no re-read or
backtrack to eliminate. The only way to decouple those reads from the
interleaved `st.h`/`out.h` writes (and thus cut the DRAM-page ping-pong) is
to buffer the reads ahead of the writes -- exactly what the reverted
prefetch-copy pass already implemented and measured at -16% (the buffer
loop's own per-byte cost exceeded the occasional +3cyc penalty it
targeted). Nothing implemented; this is a corollary of the already-documented
finding, not new information.

**Flag-stall sweep in gcc-generated code.** Fresh profile (movement run):
flag-readers/field=23730, stalled 51.0%, stall cost 24195 cyc/field (6.76%
of a field) -- consistent with every prior measurement in this file. Wrote a
small script cross-referencing `v810-objdump -d` output for the whole
per-column hot cluster (WallRefresh, ScalePost, HitVertWall, HitHorizWall,
CalcHeight, StartVertPost, StartHorizPost -- NOT ScalePost_Build/Blast,
already hand-scheduled) against the profiler's own stall model (a
flag-writing op -- CMP/ADD/SUB/AND/OR/XOR/SHL/SHR/SAR and immediate forms --
immediately followed by a Bcc, no filler in between). Result: **65 such
sites** across those 7 functions (35 in WallRefresh alone), i.e. this is not
a handful of missed spots -- it is v810-gcc 4.9.4's *default* codegen for
essentially every `if`/comparison in this hot cluster. The port's scheduling
description has no model of this V810-specific 2-cycle flag-forwarding
hazard (confirmed by its universality: every hand-written `.S` file in this
project has to apply the filler trick manually for exactly this reason).

Read `WallRefresh`'s C source (src/wl_draw.c:1727 on) against its
disassembly to check whether any of the 35 sites there were a cheap,
verifiable, single-instance fix (the pattern that worked for the earlier
quadrant-dispatch change). The two cheapest-looking candidates -- the
`angle<0`/`angle>=ANG360` wrap-correction ifs at the top of the per-column
loop -- turned out NOT to correspond to the first two disassembly hits
(`1db2e`/`1db74`/`1db80`): those addresses are the outer `pixx<viewwidth`
loop trip-count check and the pushwall back-tile bit test, not the angle
wraps, and the loop trip-count check's "taken" (continue looping) path is
already the overwhelmingly common case, so a polarity swap there would be a
regression, not a win, if done blindly. The remaining sites sit inside
`CORE LOOP!` -- the vertical/horizontal wall intersection tracer, which
branches on ray-cast geometry that varies with map layout, angle, and
player position; the profiler does not record per-branch taken/not-taken
counts (only aggregate MOV/CMP/Bcc opcode totals and per-symbol/per-PC-bucket
cycle attribution), so which specific arm of any one of these 65 branches is
"the common case" cannot currently be answered from real data, only guessed
from reading the C code -- exactly the kind of guess that already produced
one reproducible regression this session (the WOLF_COLHOT extension) on a
change that looked equally safe by inspection.

**Branch-cycle (BE) share.** 9.6% of all cycles, the largest single opcode
line item after OUT_H (floored) and LD_W. Same problem as above: the 31.2M
BE (taken-branch) executions/run are distributed across the same
geometry-dependent branches as the flag-stall sites, with no per-site
frequency data available to find a concentration worth targeting.

**Nothing implemented, no commit for either sub-investigation's code** (this
section is the only artifact). HEAD unchanged from `64b2e6b`, fps unchanged
at 20.64.

**Honest assessment for a future pass:** three consecutive passes (the
prefetch-copy revert, the WOLF_COLHOT-extension revert, and this one) have
now independently hit the same wall -- every remaining lever this file's
profile surfaces (DRAM data-penalty, flag-stalls, branch-cycle share) is
diffuse across many small, game-geometry-dependent sites rather than
concentrated in one fixable spot, and this project's own profiler doesn't
yet record the per-branch execution statistics needed to tell a genuinely
hot, genuinely mispredicted-polarity branch apart from a cold or
already-correct one. **Continuing to hand-pick micro-optimizations from the
current tooling looks unlikely to close much more of the gap to 30 fps** (20
fps -> 20.64 fps took 4 real wins out of 9 attempts this session, all sub-1%
each). Two more promising directions for whoever picks this up next: (1) a
tooling investment analogous to the DRAM-penalty PC-bucketing pass -- add
per-branch-site taken/not-taken counters to the profiler so flag-stall/BE
candidates can be ranked by real frequency instead of guessed at from
reading C; or (2) accept that closing a further ~45% gap needs a
larger-scope idea outside pure instruction-level polish -- this file has
said as much before (see the "packed pair-word KRAM writes" pass, the one
change in this whole project's history that was worth double digits of fps
in one move) and the remaining OUT_H floor (still ~20% of a field even
post-packing) plus the {WallRefresh, ScalePost, Hit*Wall} icache-cluster
footprint (846/1024 sets, no room to relocate anything, confirmed dead end)
are the two structural costs left that no amount of per-branch polish
touches.

## 2026-07-22 pass: auditing game-logic code outside the renderer (measured, no target found)

Per the project owner's explicit direction after the plateau documented
above (renderer-internals cost centers exhausted across 3 consecutive
passes): pivot away from the renderer cluster and audit whether game-logic
C code -- actor AI/state (src/wl_act1.c, wl_act2.c, wl_state.c), the main
per-frame loop and actor dispatch (src/wl_play.c), player movement/collision
(src/wl_agent.c), sound mixing (platform/wolf_sound.c), and page-manager
asset paging (src/id_pm.c) -- holds any meaningfully-sized, un-investigated
target this session's 9 prior passes never looked at.

Fresh HEAD reconfirm (`8eff3ea`, before touching anything): static(3000)=508,
movement=1050/3050 fields = **20.64 fps**, matching the number carried since
the WOLF_COLHOT pass.

A fresh movement-run profile (`bench/prof_symbols.py`, top 40 by cycles) was
checked end to end. **Verdict: game-logic code is not a meaningfully-sized
target.** The actor/movement/AI functions that DO appear are all far down
the list and collectively tiny:

    _DoActor       0.27%   (862251 count, 3517644 cycles)
    _TryMove       0.14%   (509291 count, 1782382 cycles)
    _PM_GetPage    0.13%   (339409 count, 1699600 cycles)
    _MoveObj       0.12%   (331196 count, 1563901 cycles)
    -- sum: 0.66% of total RAM-code cycles

Sound-related functions (checked separately, filtered from the full
symbol table by name) are even smaller:

    _UpdateSoundLoc   0.07%   _SD_ReapVoices   0.06%   _SD_PlaySound   0.02%
    _SD_SoundPlaying  0.01%   _SD_MusicPlaying 0.01%   (+ 3 more <0.005% each)
    -- sum: ~0.16% of total RAM-code cycles

This is expected once traced to WHY: ADPCM decode and CD-DA playback both
run on KING hardware, not the V810 CPU (see the "3DO sound effects and CD-DA
soundtrack" work earlier in this project's history) -- the CPU-side sound
code checked here is just voice-slot bookkeeping and playback-trigger calls,
not actual mixing. And per-frame game logic in a Wolf3D-derived engine is
inherently cheap relative to a raycast renderer redrawing the full view
every frame with no dirty-rect tracking (already this file's oldest,
still-standing conclusion): there's no O(N^2) actor sweep or unhandled libc
call anywhere near the top of the profile to find -- `DoActor` already only
walks the live/active object list (not a fixed-size table scan), and no
memcpy/memset/division shows up attributed to any game-logic symbol in the
top 200 entries.

**Nothing implemented, no fps change, no code touched.** This is a genuine
negative result, not a missed opportunity: even fully eliminating 100% of
every game-logic and sound function's cost (which is not realistic; some of
this is inherent bookkeeping) would move total cycles by under 1%, well
below what any of this session's real wins have measured (0.5-1.5% each) and
likely unmeasurable at `g_bench_present_count`'s discrete-frame granularity.

**Where this leaves the 30 fps goal.** With this pass, the un-investigated
territory outside the renderer cluster is now also ruled out. Every
cost-share bucket in the profile above ~1% has been examined at least once
this session: OUT_H (floored, hardware), the WallRefresh/ScalePost/Hit*Wall
icache cluster (footprint-bound, no relocation room), the DRAM data-page
penalty around ScalePost_Build (three approaches tried, all failed/reverted
or found no cheaper alternative), flag-stalls and branch-cycles (diffuse,
no per-branch frequency data to target with), SCSI/CD boot-load cost
(one-time, not per-frame, already excluded from every present-count
measurement in this file), and now game-logic/sound (collectively under 1%,
confirmed here). **The renderer-internals micro-optimization category this
whole session has drawn from looks exhausted with current tooling.** The
two directions flagged in the section immediately above this one (per-branch
profiler instrumentation, or a larger-scope structural idea) remain the
live options for whoever continues this effort.

## 2026-07-22 pass: per-branch taken/not-taken profiler tooling, and one data-backed polarity fix (measured, NOT adopted)

Per the project owner's explicit direction after the plateau documented
above: invest in real per-branch execution-frequency profiling, since two
prior passes both concluded the diffuse flag-stall/branch-cycle remainder
couldn't be safely targeted without it (only aggregate BE/Bcc totals existed,
not per-site taken/not-taken counts). HEAD was `64008a7`, 20.64 fps
(movement 1050/3050 fields, static(3000)=508) throughout this pass.

**Tooling (pcfxemu/, untracked in this git repo -- local-only, not
committed here, exactly like the prior DRAM-penalty-histogram tooling pass;
re-apply on any fresh `pcfxemu/` checkout).** Added per-EXACT-PC (not
32-byte-bucket) taken/not-taken counters:

- `v810p_pc_br_taken[]` / `v810p_pc_br_nottaken[]` (`mednafen/hw_cpu/v810/
  v810_profile.h`/`.c`), indexed by `pc>>1` (V810 instructions are 2-byte
  aligned) across the whole 2 MB RAM window -- 8 MB of storage, fine for a
  debug-only build. A 32-byte PC bucket (the existing icache-miss/DRAM-
  penalty histograms' granularity) can hold several distinct branches with
  very different real-world polarity, which those existing histograms can't
  tell apart; this is finer-grained specifically to fix that.
- `v810_prof_branch_at(pc, taken)`, a new inline hook parallel to the
  existing `v810_prof_branch(taken)` (kept, now unused). Wired into
  `mednafen/hw_cpu/v810/v810_oploop.inc`'s `V810_PROF_BRANCH(t)` macro as
  `v810_prof_branch_at(RB_GETPC(), t)` -- `RB_GETPC()` at each of the three
  call sites (`COND_BRANCH`'s taken/not-taken arms, and the unconditional
  `BR` opcode) still returns the branch instruction's OWN address at that
  point in the op handler, since none of the PC-advancing macros
  (`RB_PCRELCHANGE`/`RB_INCPCBY2`) have run yet -- confirmed by reading the
  fetch/dispatch loop above `COND_BRANCH`'s definition, not assumed. (The
  file's other candidate, `old_PC`, turned out to be dead code -- gated by
  an always-undefined `RB_DEBUGMODE` -- so it wasn't usable without adding a
  new variable; `RB_GETPC()` needed no such addition.)
- New env var `V810_PROF_BRANCH_OUT` dumps a CSV (`addr,taken,nottaken`) at
  report time, mirroring the existing `V810_PROF_OUT`/`V810_PROF_DRAM_OUT`
  pattern exactly.
- `bench/branch_polarity.py` (new, committed to this repo -- pure analysis,
  no emulator dependency beyond `v810-nm`): maps each address to its symbol,
  computes `savings = 2*(taken-nottaken)` cycles over the whole run (V810
  Bcc: 3 cyc taken, 1 cyc not-taken -- inverting a branch's condition swaps
  which count pays which cost, so a branch taken MORE often than not is
  currently paying the expensive path on its own common case), and ranks by
  `|savings|` above a minimum execution-count floor to filter out cold
  branches.

Rebuild: `cd pcfxemu && make -f Makefile.headless PROFILE=1
PRGNAME=pcfx-headless-prof`. Run: `V810_PROF_BRANCH_OUT=/tmp/branch.csv
./pcfx-headless-prof --bios-dir ~/.pcfxemu --auto-run --frames 4350
--commands ../bench/movement.cmds ../wolf_pcfx.cue`. Analyze:
`python3 bench/branch_polarity.py /tmp/branch.csv build/wolf_pcfx.elf 30
1000` (last arg = minimum total taken+nottaken to be listed).

**What the data showed.** 1167 distinct branch sites were exercised over
the movement run. Sorted by `|savings|`, the top of the list is dominated by
three categories that are NOT real optimization targets: (1) unconditional
jumps (`BR`, or `Bcc`s that are provably always-one-way, e.g. loop-entry
guards) showing 100/0 or 0/100 splits -- there is no "other side" to swap
to; (2) `ScalePost_Build`/`ScalePost_Blast`'s own unrolled-loop trip-count
tests -- already investigated exhaustively across 3 prior passes (this pass
did not re-touch that file, per this session's established rule); (3)
one-time boot/CD-load cost (`eris_scsi_*`, `eris_cd_read_dma`,
`lz4_depack`, `king_init`) -- not per-frame, excluded from every fps
measurement in this file already.

Filtering those out, the largest remaining candidates (all genuinely
per-frame, non-renderer-asm C code) topped out small: `_pcfx_weapon_present`
family (~127 cyc/field across 3 sites), `_HitVertWall` (~87 cyc/field, one
site), `wait_for_input_ready` (~84 cyc/field, likely still boot/CD-adjacent),
`_memset` (~68 cyc/field, one remaining unreplaced call site), `_hud_strip_
blit` (~49 cyc/field). Cross-checking `_WallRefresh`'s own two candidate
sites against the disassembly confirmed the FIRST pass's finding (the "next
zero-marginal-cost win" section above) was correct: those are the outer
`pixx<viewwidth` loop trip-count check and a pushwall bit-test, both already
polarized correctly -- not new information, just independent reconfirmation
via real data instead of by-inspection reasoning this time.

**One candidate implemented and measured: HitVertWall's merge-check
polarity.** `HitVertWall`'s and `HitHorizWall`'s merge conditions (src/
wl_draw.c, `if (lastside==1 && ...)` / `if (lastside==0 && ...)`) are
structurally identical, and the post-coalescing histogram (see the
DOS-post-coalescing section above) establishes the merge case is the common
one (~99% by this pass's own per-branch data). Disassembly showed v810-gcc
4.9.4 compiled these TWO STRUCTURALLY IDENTICAL checks with OPPOSITE
layouts: `HitHorizWall`'s already falls through on the common case (1 cyc);
`HitVertWall`'s branches (3 cyc) on the common case -- a real, mechanically
confirmed asymmetry, not a guess. Added `__builtin_expect(cond, 1)` around
`HitVertWall`'s condition only. Confirmed via `v810-objdump` that the hint
worked exactly as intended: the compiled branch polarity flipped to match
`HitHorizWall`'s pattern (`bne` on the now-rare `lastside!=1` case, common
case falls through).

**Result: measured, real regression -- reverted.** `bash bench/measure.sh`:
movement 1050->1041 presents/3050 fields, **20.64 -> 20.46 fps (-0.9%)**;
static 508->507. Reproduced identically on a second measurement before
reverting (deterministic emulator, ruling out run noise), and a clean
revert re-measured at exactly 508/1050 (20.64 fps), matching every prior
baseline in this file bit for bit.

**This is the fourth change this session in this general category
(placement/polarity, not added work) to regress despite locally sound
reasoning backed by real profiler data** -- following the door
consolidation, the WOLF_COLHOT extension, and now this. All four passed
every check available before measurement (small/no code-size growth,
confirmed-correct disassembly, real profiled justification) and still lost.
The consistent, now four-times-repeated pattern strongly suggests the
regression source each time is the same: any change to this hot cluster's
code layout can shift which OTHER, unrelated hot address lands in a
colliding icache set or DRAM page, and that knock-on effect is currently
invisible to any tool this project has (including the new one built this
pass) until measured after the fact. The branch-polarity tool did exactly
what it was built to do -- replaced a guess with real data -- and the
prediction it enabled was still wrong on real hardware-model measurement.

**No milestone folder created** (nothing shipped to wolf_pcfx; HEAD
unchanged from `64008a7`). The tooling itself (bench/branch_polarity.py) IS
committed, as real standalone value independent of this pass's specific
fps result.

**Honest updated assessment.** With this pass, per-branch instrumentation
-- the one tooling gap the previous plateau's two live options named --
has been built, used, and has now also hit the wall. Four consecutive
categories of well-reasoned, data-backed micro-optimization (icache
placement, DRAM data-layout, flag-stall/branch-cycle guessing, and now
branch-cycle WITH real per-branch data) have each independently converged
on the same result: **this specific instruction-level polish category
looks exhausted, not under-tooled.** 20.28 -> 20.64 fps (+1.8%) is what 4
real wins out of 11 attempts this session produced; every further attempt
in the same style has cost effort without payoff. The two structural costs
already named in this file (`OUT_H`'s hardware floor, still ~12-20% of a
field depending on measurement; and the {WallRefresh, ScalePost, Hit*Wall}
icache-cluster's 846/1024-set footprint, confirmed with no room to
relocate anything) remain the only known levers with real headroom, and
neither is reachable without a larger-scope change than this session's
style of pass -- reducing resolution/overdraw (explicitly out of scope per
the project directive) or a genuine restructuring of the hot cluster's
code organization (not just its address, its actual size/shape), which
would need to be planned and verified as its own dedicated effort, not
another quick pass drawing from the current profile.

## 2026-07-22 pass: hot-cluster icache footprint -- proved it's a capacity problem, not a placement problem (investigation only, no code change)

Per the project owner's explicit authorization after the plateau above:
attempt a larger-scope, address-controlled restructuring to genuinely
shrink the per-column hot cluster's icache footprint below the point where
it thrashes the 1 KB direct-mapped cache, going beyond the quick
reorder-and-hope passes that had exhausted themselves. HEAD was `c5361b2`,
20.64 fps (movement 1050/3050 fields, static(3000)=508) throughout.

**Step 1: pin down the exact hardware cache model from source, not
description.** Prior entries in this file describe the icache informally
("1 KB direct-mapped", "846 of 1024 sets"). The actual model is in
`pcfxemu/mednafen/hw_cpu/v810/v810_cpu.c`'s `V810_RDCACHE()` (this is the
real V810 CPU's instruction-fetch path used for every build, not a
profiler-only shadow model): `CI = (addr>>3)&0x7F` (128 lines), `SBI =
(addr&4)>>2` (2 four-byte sub-blocks per line -> 8-byte lines, 128*8=1024
bytes total, confirming the 1 KB direct-mapped description is exact), tag
compare is `addr>>10` -- i.e. any two addresses whose low 10 bits match
alias to the exact same line regardless of arrangement elsewhere. This
confirms the earlier "1024" language was describing byte-granularity
address-mod-1024 aliasing correctly, just informally.

**Step 2: measure the REAL total footprint of the fully-hot (executed
essentially every rendered column) subset, exactly, via `v810-nm`.**

| function | bytes | mod-1024 range |
|---|---|---|
| WallRefresh | 1446 | [740..137] (wraps) |
| ScalePost | 416 | [1016..407] (wraps) |
| ScalePost_Build | 320 | [640..959] |
| StartVertPost | 314 | [788..77] (wraps) |
| StartHorizPost | 310 | [80..389] |
| HitVertWall | 222 | [408..629] |
| HitHorizWall | 222 | [632..853] |
| CalcHeight | 132 | [400..531] |
| FixedMul | 108 | [532..639] |
| ScalePost_Blast | 96 | [960..31] (wraps) |
| **total** | **3586** | |

A byte-level occupancy simulation (each function's mod-1024 byte range
marked, then counted) shows **all 1024 of 1024 cache-byte positions are
covered by 2 or more of these ten functions simultaneously** -- there is
no gap anywhere for a non-colliding placement, and this holds for ANY
permutation of where each function is linked, since it's a pigeonhole
result: 3586 bytes of code cannot occupy less than 3586 distinct
mod-1024 slots' worth of *demand*, against only 1024 *available* slots.
**`WallRefresh` alone (1446 bytes) already exceeds the entire cache's
capacity (1024 bytes)** -- even in total isolation, with every other
function in the program removed from the cache entirely, a single call to
WallRefresh cannot fully reside in the icache; it necessarily begins
evicting its own earlier instructions before it finishes executing once
(let alone across the 256 calls/frame that also interleave calls to the
other nine functions above).

**Conclusion: this is a genuine capacity problem, not a placement
problem, and no amount of deliberate linker-script address control (the
approach authorized this pass) can fix it.** The earlier "2026-07-21
investigation: ScalePost_Column icache placement" entry's finding --
"shrinking the cluster itself... would have to come first" -- is now
precisely quantified: the required cut is not a trim, it's a **~71%
reduction (3586 -> ~1024 bytes or less) in the combined instruction count
of these ten functions** to have any chance of full residency, and even a
partial cut only produces a proportionally partial reduction in the
guaranteed-miss floor, not a qualitative fix. That is not a linker-script
task; it is a from-scratch reduction in the actual ray-cast/scale
algorithm's instruction count, on code this project's own history already
flags as its highest-bug-risk surface (2 prior real shipped bugs: the r20
clobber, the add-immediate silent wrap).

**Why no implementation was attempted this pass.** Given (a) the
mathematical result above -- there is no safe, incremental, verifiable
step that meaningfully closes a 71%-of-cache-capacity gap without a
substantial rewrite of WallRefresh/ScalePost's core logic, which is far
outside a single pass's safe scope on this file; and (b) this session's
own direct experience -- FOUR independent, well-reasoned, individually
plausible size/placement changes in this exact cluster (HitHorizDoor/
HitVertDoor consolidation, WOLF_COLHOT extension, the branch-polarity
fix, and by extension this investigation's own originally-envisioned
"shrink + pin" plan) have each regressed on measurement despite passing
every available pre-check -- attempting a partial, necessarily
under-verified cut here would very likely repeat that pattern while
carrying materially higher correctness risk than any of those four, since
it requires touching WallRefresh's/ScalePost's actual ray-cast logic, not
just reordering or relocating already-correct code. Per this pass's own
explicit instructions, a clear, accurately-quantified negative result is
the right outcome here, not a forced, low-confidence change to
high-bug-risk code.

**No wolf_pcfx source or build artifacts were touched this pass; HEAD is
unchanged (`c5361b2`), fps unchanged (20.64), no milestone folder
created.** This commit is documentation-only.

**Where this leaves the goal.** The icache-cluster lever is now not just
"deprioritized" but **quantitatively closed off** for anything short of a
dedicated multi-pass rewrite effort that would need to cut roughly 2500+
bytes of instructions from WallRefresh/ScalePost/Hit*Wall/StartVertPost/
StartHorizPost/CalcHeight combined while re-verifying ray-cast correctness
from scratch -- a different scale of project than any pass run this
session, and one that should be scoped and approved as such before
attempting, not backed into via another "focused pass." Combined with the
`OUT_H` hardware floor (the other named structural cost, ~12-20% of a
field, unreachable without a resolution/overdraw change this project's
directive rules out) and the now-exhausted instruction-level-polish
category (11 of the prior 12 passes), **20.64 fps looks like a genuine
local optimum for this renderer's current algorithmic shape** -- closing
the remaining gap to 30 fps needs either the icache rewrite described
above, or revisiting one of the two constraints the original directive
fixed in place (resolution/overdraw, or accepting a different
image-quality tradeoff), not further micro-passes in the style already
tried.

## 2026-07-22 pass: cast-then-draw split via a deferred post list (measured, NOT adopted)

**The claim this pass set out to test.** The preceding entry concluded the hot
cluster is a *capacity* problem: ~3586 bytes of simultaneously-hot code against
a 1 KB direct-mapped icache, therefore no placement can avoid aliasing, and only
a from-scratch ray-cast rewrite remains. That arithmetic is right but assumes
all of that code has to be resident *at the same time*, and it only is because
of how the frame is orchestrated: `HitVertWall`/`HitHorizWall`/`Hit*Door` called
`ScalePost()` inline the moment a merged run ended (wl_draw.c:693, :762), so
across 256 columns the trace loop and the whole scale/blast pipeline evicted
each other continuously. The entire `ScalePost` pipeline is only 832 bytes --
it *fits* -- so the fix on paper is to stop running the two phases at once.

**What was built.** Three milestones, all implemented; the full patch is kept in
`bench/deferred-post-list.patch` (373 lines, wl_draw.c only -- no asm touched).

- **M1, deferred post list.** The `Hit*` handlers no longer draw. They append
  `{x, width, source}` to a per-frame `s_postlist[]` (8 bytes/entry, <=256
  entries) -- `Start*Post` writes the record, the 84%-of-columns merge path just
  bumps `s_curpost->width`. After `WallRefresh` casts all 256 columns, a new
  `DrawPosts()` walks the list, republishes each record into
  `postx`/`postwidth`/`postsource` and calls the **unchanged** `ScalePost()`.
  `wallheight[]` is already a persistent per-column global, so heights need no
  copying. `postsource` lifetime is safe: `PM_GetWallPage`/`PM_GetPage` have no
  demand paging behind them in this port (see id_pm.h), pages stay resident for
  the whole level.
- **M2, bucket the batch by texture page.** Once posts are a list their draw
  order is free (posts cover disjoint column ranges, so any permutation gives
  the identical frame). A stable counting sort over the VSWAP page index --
  dense in [0,106), O(posts) plus a fixed 128-entry sweep -- groups all posts of
  one page together so `ScalePost_Build`'s texel loads stay on one DRAM page.
- **M3, keep the cast phase small.** Partly free: with `ScalePost` gone from the
  per-column path `WallRefresh` shrank 1978 -> 1442 bytes.

**One implementation trap worth recording.** `DrawPosts` is `static` with a
single caller, so gcc inlined it straight back into `WallRefresh` (1446 -> 1978
bytes) -- putting the draw loop back inside the cast function and defeating the
entire point, while still measuring "better than baseline" and thus looking
like a success. `__attribute__((noinline))` is *load-bearing* here, not a hint:
with it, `_ScalePost` (0x1a0) and `_DrawPosts` (0x100) link back-to-back at
0x1c0c8/0x1c268, i.e. the intended contiguous 672-byte draw cluster, and
`WallRefresh` returns to its baseline 1442 bytes. Static presents went 512 ->
519 from that one attribute alone.

**The mechanism works exactly as predicted.** Static run (3000 fields, frozen
geometry -- the same-workload comparison), baseline `21a0f92` vs M1+M2:

| | baseline | deferred | |
|---|---|---|---|
| icache miss-rate | 8.525% | 6.463% | |
| icache misses/field | 14766 | 11880 | **-19.5%** |
| code-refill penalty | 17520 cyc/field | 13864 | **-20.9%** |
| DRAM data penalty | 26411 cyc/field | 25518 | -3.4% |
| total bus penalty | 43931 (12.27% of a field) | 39382 (11.00%) | -10.4% |
| CPI (mean) | 2.821 | 2.669 | -5.4% |
| instructions/field | 126882 | 134095 | **+5.7%** |

So the "capacity ceiling" reading is refuted on its own terms: de-interleaving
the two phases removes a fifth of the renderer's icache misses without touching
a byte of `wolf_scalepost.S`. That question is now settled.

**But it does not convert, and on the real workload it goes backwards.**

| build | static(3000) | movement fps |
|---|---|---|
| baseline `21a0f92` | 508 | **20.64** |
| M1 only | 519 (+2.2%) | 19.55 (-5.3%) |
| M1 + M2 | 519 (+2.2%) | 19.18 (-7.1%) |

M2 adds nothing over M1 on the static signal and costs 0.4 fps on movement --
the counting sort's fixed sweep is not repaid, so bucketing is dead on its own
account regardless of M1's fate.

**Ruling out the movement run's known confound.** A build that changes fps walks
a *different trajectory* (movement integrates per rendered frame, so a different
frame count means different rounding), and screenshot diffing confirmed it:
63% of pixels differ at movement field 3000. That makes the headline movement
number partly a different-workload comparison, so it was checked against an
early window, before divergence can accumulate:

| field window | baseline | M1 | |
|---|---|---|---|
| 1300 -> 1500 | 51 | 52 | +2.0% |
| 1500 -> 1700 | 65 | 63 | -3.1% |
| 1700 -> 1900 | 69 | 66 | -4.3% |
| 1900 -> 2300 | 134 | 131 | -2.2% |
| 2300 -> 2700 | 130 | 127 | -2.3% |

The first window (still near-static) reproduces the +2% static win; the loss
appears as soon as the view starts turning and never recovers. So the
regression is **real, not a trajectory artifact**.

**Why the icache win doesn't pay.** The trade is +5.7% instructions for -19.5%
icache misses. The misses were worth ~4550 cyc/field (1.27% of a field); the
extra bookkeeping -- appending a record per post, republishing three globals per
post in `DrawPosts`, the pointer chase on the merge path -- costs more than
that. And the balance gets *worse* exactly when it needs to be better: turning
raises the post count and lowers the 84% merge rate, so per-post overhead is
paid more often while the cast phase's icache benefit shrinks. The static scene
is the one case where post count is low enough for the trade to net out.

(Two variants of the merge path were measured, since it runs on 84% of columns.
Keeping `postwidth` as the hot scalar and stamping it into the record once per
post from the cold open path was *worse* than the pointer chase -- static
534 -> 524, movement 20.05 -> 19.83 on the then-current builds -- so the extra
cold-path branch and store outweighs what the indirection costs.)

**Correctness gate (passed).** The 3D view is pixel-exact: 0 differing pixels in
rows 0-199 at static fields 1400/2000/3000 against a matched baseline build.
The only delta is a 22x23 box at x8-29,y217-239, inside the STATUSLINES=40
status bar -- the on-screen counter, which necessarily differs when fps does.
Reordering KRAM writes within the frame is therefore confirmed safe, and M2's
free-reordering argument (disjoint column ranges) holds in practice.

**A bug this pass nearly shipped, as a methodology note.** The first cut left
`HitVertDoor` still assigning the `postsource` global instead of the record,
so vertical doors drew from a NULL `source` (the list is static, hence
zero-initialized -- garbage pixels, no crash). It measured *better* than the
truth on both signals (static 534, movement 20.05) because it was skipping real
texture fetches. It was caught only when adding M2's page field forced an audit
of every `postsource` assignment site, not by any benchmark. When a refactor
moves a global into a record, grep for every write to the old global before
trusting a single number.

**Not adopted.** Reverted to `21a0f92`; the patch is preserved in
`bench/deferred-post-list.patch` should the balance ever shift (it would need
the per-post republish and append to get much cheaper, e.g. `ScalePost` taking
the record pointer directly instead of round-tripping through three globals).
The one durable result is the refutation above: the hot cluster is *not* an
unfixable capacity ceiling -- the interleaving really was worth 19.5% of the
renderer's icache misses -- but on this machine that headroom is smaller than
the bookkeeping needed to claim it, which keeps the honest remaining levers
where the previous entry put them: workload-side (overdraw/resolution).

## Cast-then-draw split, round 2: ADOPTED (record-pointer ScalePost + pinned hot sections)

The previous entry measured the deferred-post-list split and rejected it
(static +2.2%, movement -5.3%). Re-adjudicating that verdict found three
flaws, each of which changed the conclusion, so the experiment was re-run
with the fixes below and the split is now **adopted**: **static 508 -> 546
(+7.5%), pure-rotation 521 -> 555 (+6.5%)**, and the draw phase now runs
essentially icache-miss-free (ScalePost_Build 4.68M -> 0.04M misses on the
static run, 3.97M -> 0.09M on movement).

**Corrections to the previous entry's record, in order of consequence.**

1. *Its central cost argument used a spin-contaminated metric.* The "+5.7%
   instructions/field to buy the misses" claim counts the vsync busy-spin
   (see "Cycles attributed" note above: freed cycles show up as MORE spin
   iterations, so a faster build inflates instructions/field). The
   legitimate accounting -- per-symbol cycles via `prof_symbols.py`, which
   existed and was not used -- shows the bookkeeping never came close to
   outweighing the miss savings. Per-frame draw-layer cost went DOWN ~50%.
2. *"Implemented all three milestones" was false.* M3 (cast-phase icache
   work) was never done; the claimed "WallRefresh 1978 -> 1442" was just
   un-inlining DrawPosts back to its baseline size. The split was benched
   with the cast phase's layout left to luck -- see the placement hazard
   below, which turned out to be most of the movement regression.
3. *The merge-path A/B enshrined in the patch comment (pointer-chase beats
   ClosePost, "534 -> 524 / 20.05 -> 19.83") ran with the NULL-door-source
   bug present in BOTH builds* -- a corrupted workload; that comparison is
   void. (The adopted code widens through `s_postend[-1]`, chosen for
   simplicity, not on the strength of that measurement.)

**What the adopted implementation does differently from the measured patch.**

- `ScalePost()` takes `const postrec_t *` directly (the suggestion the
  previous pass recorded but never tried). The `postx`/`postwidth`/
  `postsource` globals are deleted outright; `DrawPosts()` passes each
  record, and the one debug caller (wl_debug.c ShapeTest) builds a local
  record. No 3-global republish per post, no global reloads after the
  `ScalePost_Build` call inside ScalePost.
- Post bookkeeping is a single cursor: open = `p = s_postend++`, merge =
  `s_postend[-1].width++`, count falls out as `s_postend - s_postlist`.
- M2 (texture-page bucketing) is dropped, not compiled out -- measured dead
  on its own account last pass; code preserved in
  `bench/deferred-post-list.patch`.
- **`.wolf_draw_hot`**: DrawPosts + ScalePost + ScalePost_Build/Blast are
  pinned into a 1 KB-ALIGNED section (platform/pcfx_hot.ld) totalling 1002
  bytes, with a link-time ASSERT <= 1024. A contiguous <= 1 KB cluster on a
  1 KB boundary cannot conflict with itself in the 1 KB direct-mapped
  icache, so the draw phase is miss-free BY CONSTRUCTION -- the previous
  attempt never verified where the asm halves landed relative to the C loop.
- **`.wolf_cast_hot`**: WallRefresh + Hit*/Start* handlers + CalcHeight
  pinned contiguously at a 1 KB boundary (~3.7 KB, so it still self-aliases
  -- no ASSERT -- but the conflict pattern is now a deliberate constant).

**The placement hazard, measured.** Moving ScalePost out of .text shifted
every downstream function's cache alignment; with the cast chain unpinned,
WallRefresh's movement-run icache misses went +28% (15.6M -> 20.1M) from
layout luck alone while the static scene's went DOWN -- that dice-roll, not
per-post bookkeeping, was the bulk of the movement regression both times.
Pinning the cast chain recovered it: movement 19.65 -> 20.26 fps, static
536 -> 546. Any future section/layout change should re-check per-symbol
misses on BOTH workloads.

**Results (deterministic emulator, matched clean builds).**

| signal | baseline 21a0f92 | adopted | |
|---|---|---|---|
| static(3000) presents | 508 | 546 | **+7.5%** |
| pure rotation (bench/turn.cmds, 2000 fields) | 521 | 555 | **+6.5%** |
| movement fps (1300-4350) | 20.64 | 20.26 | -1.8% |
| movement presents, windows 1300->2700 | 449 | 457 | +1.8% |

The pure-rotation run is new (`bench/turn.cmds`): turning maximizes post
count / minimizes the merge rate, i.e. it is the exact case the previous
entry blamed for the movement loss -- and the adopted split WINS it by 6.5%.

**On the one negative number.** The full movement run's deficit lives
entirely in the 2700->4350 tail: through field 2700 the adopted build is
+1.8% ahead window-by-window. By the tail, game state has diverged (AI
decisions and load events track rendered frames, not just position --
lz4_depack executes 48% MORE instructions in the adopted run's tail:
different loads, i.e. different WORK, not renderer cost). Static, rotation,
and pre-divergence windows all agree on the sign; the tail is the one
signal contaminated by state divergence, and it is the only negative one.

**Correctness gate (passed).** 3D view rows 0-207 byte-identical vs baseline
at static fields 1400/2000/3000; only the status-bar counter box differs
(faster build, documented benign artifact).

**Still on the table.** The cast phase self-aliases (~3.7 KB resident chain,
WallRefresh alone is 1452 bytes and wraps the whole cache): WallRefresh
still eats ~20M misses on the movement run -- roughly half of ALL remaining
icache misses. Real M3 -- outlining WallRefresh's per-frame setup and
cold branches so the per-column trace loop + merge-path handler heads fit
inside one non-conflicting 1 KB window -- is the designed next step, now
with the section machinery already in place. `pcfx_present_poll` (~18M
cycles, 2M self-misses on movement) inevitably collides with the full-cache
draw cluster when polled mid-batch and is worth a look after M3.

## 2026-07-22 pass: M3 -- TraceRay extraction + ranked cast subsections (measured, NOT adopted)

Implements bench/wallrefresh-m3-plan.md, the designed follow-up to the
adopted cast-then-draw split: shrink WallRefresh's resident icache footprint
so the per-column merge path fits one conflict-free 1 KB window. Executed
per the plan -- bucket map first, then the split, then ranked placement,
then the full measurement battery. The result failed every acceptance gate
and is REVERTED; the complete implementation is preserved in
bench/wallrefresh-m3-split.patch. What follows is what was learned, because
the negative result is more informative than the plan was.

**Step 1 finding (bucket map, before any code change).** The 32-byte-bucket
PC histogram over the baseline `c2ff69f` build corrected two assumptions:

- WallRefresh's per-frame setup is only ~154 bytes (buckets with
  count == frame count); the plan's "outline the per-frame setup" step had
  essentially nothing to win. The function is per-column code almost
  wall-to-wall: angle setup + quadrant arms ~520 B, the two DDA loops +
  dispatch ~510 B, glue/epilogue the rest.
- The dominant baseline misses were cross-function aliases, all landing on
  the DDA core's cache sets (0x200-0x360): CalcHeight (~936K misses/bucket
  static), HitVertWall (~460K/bucket), HitVertDoor, and FixedMul -- whose
  plain-.text address (set 0x190) aliased its own WallRefresh call sites,
  740K movement misses for a 13-instruction leaf.

**What was built.** The DDA trace loop was extracted verbatim into a
noinline `TraceRay(xstep, ystep)` (724 B compiled); `.wolf_cast_hot` became
ranked subsections placed explicitly by pcfx_hot.ld: a core of
[HitVertWall][TraceRay][HitHorizWall] with two link-time ASSERTs (TraceRay
may not cross the 1 KB window; HitHorizWall's wrapped tail must stay inside
HitVertWall's sets -- legal because a column hits one wall side, never
both, so the Hit pair aliasing each other costs a side CHANGE, not a
column), then FixedMul on HitVertWall's post-open tail, then
WallRefresh (driver + angle setup, 900 B, cold prologue absorbing the wrap
onto TraceRay's entry), then CalcHeight, Start*Post, Hit*Door.

**Measured (deterministic emulator, matched clean builds, baseline
re-verified 546 before and after):**

| signal | baseline c2ff69f | M3 split | |
|---|---|---|---|
| static(3000) presents | 546 | 520 | **-4.8%** |
| pure rotation (turn.cmds, 1350->3350) | 555 | 530 | **-4.5%** |
| movement presents, windows 1300->2700 | 457 | 440 | **-3.7%** |
| movement presents, 1300->4350 | ~1031 | 1015 | -1.6% |
| static cast-cluster icache misses | 25.58M | 31.58M | **+23%** |
| movement cast instructions (WR+Trace+Hit*) | 60.8M | 76.1M | **+25%** |

Worse on every gate; the plan's own adoption criterion (static AND rotation
must improve) says NOT adopted.

**Why it lost -- two compounding causes, both now measured:**

1. *Extraction overhead.* TraceRay compiled to a 12-register save/restore
   prologue/epilogue plus per-call re-materialization of the global-pointer
   set gcc had been caching once per frame inside WallRefresh -- ~50
   instructions per column, ~15M extra instructions over the movement run,
   ~5% of a field at cast CPI. That alone cancels a several-million-miss
   improvement, and there wasn't one:
2. *The capacity bound is real and ordering cannot beat it.* The plan's "84%
   merge path" premise is movement-specific. The bucket map of the static
   and rotation scenes shows a 40-70% post-OPEN rate (StartVertPost alone
   executes ~100x/frame static), so Start*Post + CalcHeight are per-column
   hot exactly when the benchmark gates look. The distinct per-column
   working set is then setup ~500 + TraceRay 724 + one Hit* 236 +
   one Start* 358 + CalcHeight 132 + FixedMul 28 ~= 1978 B against a
   1024-set cache -- ~950 B must self-alias even with perfect
   mutual-exclusion pairing (HitVert<->HitHoriz, StartVert<->StartHoriz,
   padding-forced 1024-distance placement included). This is the same
   pigeonhole the "capacity problem, not a placement one" investigation
   proved for the pre-split cluster, now re-confirmed at function
   granularity with the split actually built: the designed layout measured
   WORSE (31.6M) than the baseline's accidental one (25.6M), because the
   baseline's luck happened to pair the high-open-rate scenes' hot set
   slightly better than a layout optimized for the merge-path assumption.

**What survives this pass:**

- The bucket-level map itself (methodology now proven: per-symbol numbers
  hid all of the above; the 32-byte buckets exposed it in one run).
- FixedMul's location is a real, isolated defect (740K movement misses +
  collateral eviction of its call-site buckets), but relocating it is only
  worth doing as part of a layout that has somewhere cheap to put it; in
  the saturated baseline layout every candidate set already has 2-3 hot
  tenants.
- **The structurally sound next step is a TWO-PASS CAST** -- the same
  time-slicing that made the draw split win: pass 1 runs setup + DDA trace
  for all 256 columns, recording the hit per column (~7 words: side tag,
  intercepts, tile/step state, tilehit, texdelta -- ~7 KB, fits the RAM
  budget); pass 2 walks the records through the Hit*/Start*/door chain to
  build the post list. Per-pass per-column touched code drops to ~1.1 KB
  (pass 1) and ~830 B (pass 2) -- the second genuinely fits a window, the
  first nearly does. The bookkeeping cost (~20 memory ops/column) is the
  same order as the 50 instructions/column that sank THIS attempt, so it
  is strictly a measure-first proposition, per this file's standing rule.

No renderer code was changed by this pass' final state: revert verified by
static present count 546 == baseline exactly.

## 2026-07-23 pass: KRAM direct-write window (real win) + zero-fill elision (ADOPTED, then REVERTED on a user-visible glitch)

Committed as `d427aa6`, reverted in `fcb4017` after the project owner
reported graphical glitches on E1M1 when simply **moving forward and
backward** -- a case none of this file's gates covered. Reverted tree
re-verified: static(3000)=546, movement 20.26 fps, reproducing `c2ff69f`
exactly. Both halves are described below because one of them is a real,
independently-verified win worth re-landing, and because the way the other
one passed every gate and still shipped a defect is the most useful thing
this pass produced.

### The part that worked: the 0xBC000000 KRAM direct-write window (+5.7%)

The PC-FX maps four **write-only burst windows** into upper memory --
`0xB0`=VCE data, `0xB4`=VDC-A, `0xB8`=VDC-B, **`0xBC`=KING KRAM_DATA (reg
0x0e)** (pcfxemu `mem-handler.inc:227`). A store to any address in
`0xBC000000-0xBFFFFFFF` pushes a halfword through the *same*
auto-incrementing KRAM write cursor `out.h ..., 0x604[r0]` uses; the address
bits are ignored, so it is a data-port mirror and `FB_at()` seeking and the
KRAM mapping are unchanged. The window is on the 16-bit bus, so the V810
splits a 32-bit `ST.W` into two halfword bus cycles -- **one instruction,
two KRAM words, low half first**, exactly the order the old
`out.h`/`shr 16`/`out.h` triplet produced. `ScalePost_Blast` went 19
instructions per 8 words -> 11. Movement **20.26 -> 21.42 fps**, static
unchanged at 546, 3D view byte-identical at static fields 1400/2000/3000.

This half is independent of the elision, was measured and verified on its
own, and is the recommended thing to re-land first (with the new gate below
applied).

**Do NOT apply it to `ScalePost_Build`** -- measured *worse*, static
546 -> 530 / movement 21.42 -> **20.85**. The V810 charges +1 when a store
immediately follows a store (`v810_oploop.inc`, `lastop == LASTOP_ST`;
likewise +1/+3 for back-to-back OUT.H/OUT.W), and only against the
IMMEDIATELY preceding op -- any ALU op in between resets the interlock.
Build's loops interleave a RAM-buffer `st.h` with the KRAM write, so the
existing `st.h`/`out.h` alternation pays nothing, while a buffer-store +
window-store pair pays on every word. An `out.w`-paired fill was a wash
(21.40). Blast wins only because its `ld.w`/`st.w` alternation never puts
two stores adjacent.

### The part that broke: zero-fill elision

Premise (still believed correct): floor and ceiling are the RAINBOW layer
showing through BG0's index-0 colour key, not pixels in the plane, so the
per-column zero-fill -- **~20% of every KRAM word the renderer writes** --
only ever ERASED the previous frame's wall out of that page. Implementation
tracked, per page and column, the pair-word range currently non-zero;
`ScalePost_Build` emitted only the wall band, a `ViewClearDeltas()` phase
zeroed old-range minus new-range, sprites widened the range afterwards.

Measured static 546 -> 621 (+13.7%), rotation 559 -> 642 (+14.8%), movement
windows 1300->2700 level (478 vs 478), movement fps 21.42 -> 20.99.

**It is buggy during forward/backward translation and the cause was not
localised.** Post-revert investigation could not reproduce it headlessly:
frames sampled from `bench/fwdback.cmds` (added this pass) show no stranded
pixels above or below the drawn band, and blank-column counts occur in the
BASELINE too. Two ruled out: `ScalePost` has no early return in the compiled
path (both `return`s are inside `USE_SKYWALLPARALLAX`/`USE_SHADING`, neither
defined), and the weapon/HUD are VDC layers that never touch the plane.

### The methodology hole -- the actually valuable result

Every gate this file uses passed, and the change still shipped a defect:

- **static run**: 3D view byte-identical at three fields. Frozen camera, so
  the bands never move -- it cannot exercise a delta clear at all.
- **rotation run**: byte-identical at field 3000 mid-rotation. In-place
  turning changes *which* wall a column sees but keeps the height
  distribution roughly stationary.
- **a structural "stranded pixel" check** over five rotation frames: zero
  hits. It skips columns with no drawn pixels, so a blanked column -- one
  plausible failure shape -- was invisible to it by construction.

None of the three covers **translation**, where wall heights change fast in
both directions in every column. `bench/movement.cmds` does contain forward
segments, but this file only ever reads *present counts* off it, never
pixels, because differing fps makes cross-build screenshots diverge.

**That divergence is the trap.** It makes cross-build screenshot comparison
invalid for any change that alters fps, which silently removes the only
pixel gate from exactly the workload most likely to break a
frame-to-frame-state optimisation. Two conclusions for whoever picks this up:

1. `bench/fwdback.cmds` (new) is the missing stress case: pure forward/back
   translation, no turning, on E1M1.
2. For any optimisation that carries state BETWEEN frames, cross-build
   screenshot diffing is the wrong tool. The right one is a **self-checking
   debug build**: after `ViewClearDeltas()`, read KRAM back through
   `FB_read_pair_at` and assert that every word outside the tracked range is
   zero. That validates the invariant directly inside one build, with no
   trajectory confound, and would have caught this on the first run. Do that
   BEFORE re-attempting the elision.

The elision implementation is preserved in the reverted commit `d427aa6`
(`git show d427aa6`) should it be retried under the gate above.

## 2026-07-23, part 2: window re-landed under the fwdback gate; elision still out (three probes clean, not reproduced)

Following the revert (`fcb4017`), the two halves of `d427aa6` were re-tested
separately against the new `bench/fwdback.cmds` gate. **HEAD is `0cab1c6`:
static(3000)=546, movement 21.42 fps, fwdback 406 presents (16.22 fps).**

### Landed: the KRAM direct-write window (`0cab1c6`)

| signal | before | after | |
|---|---|---|---|
| static(3000) | 546 | 546 | pixel-exact |
| movement fps | 20.26 | 21.42 | **+5.7%** |
| fwdback presents 1350->2850 | 403 | 406 | +0.7% |

**Why a frozen-camera gate is sufficient for THIS change but was not for the
elision.** `ScalePost_Blast` holds no state between frames -- its output is a
function of `(src, nwords)` and the cursor alone -- and in this build `nwords`
is always `viewheight/2 = 104`. The static run therefore exercises the only
input the routine ever receives, so byte-exactness there is *complete*
coverage, not a sample. The elision's correctness depended on frame history,
which is precisely the property a frozen-camera run cannot probe. Classify a
change as stateless or stateful BEFORE choosing its gate.

### Not landed: zero-fill elision. Three probes, all clean, bug not reproduced

The elision glitches on real playback (project owner, E1M1, moving forward and
backward). It could not be reproduced headlessly. Three independent probes,
all run on `bench/fwdback.cmds`:

1. **Stale-pixel invariant** (the gate specified in the previous entry): after
   the frame is drawn, read KRAM back via `FB_read_pair_at` and assert every
   pair word outside `s_prev[page][x]` is zero. **0 violations / 227 frames.**
   Placed after the sprite pass, so it also validates the sprite dirty
   widening.
2. **Band-coverage invariant**: with no texture exhaustion the band must span
   exactly rows `[toprow, botrow]`, i.e. `nband == (botrow>>1)-(toprow>>1)+1`.
   This catches the failure the first invariant structurally cannot -- a SHORT
   band leaves a hole showing the colour key, and "nothing outside the range"
   still holds. **0 mismatches / 45389 posts.**
3. **Displayed-frame anomaly scan** across the forward/back direction
   reversal (fields 1596-1636, every 2nd field): stranded-pixel counts stay in
   the same band as the baseline's.

Also ruled out: `ScalePost` has no early return in the compiled path (both
`return`s are inside `USE_SKYWALLPARALLAX`/`USE_SHADING`, neither defined);
the weapon and HUD are VDC layers that never touch the plane;
`g_pcfx_fb_base` is only written by `WV_BeginFrame`/`WV_PresentFrame`, so the
render page cannot change under the mid-frame `pcfx_present_tick()` polls.

**Leading unverified hypothesis for whoever retries.** Every probe above
inspects the frame at a *quiescent* point -- end of frame, or the displayed
buffer. The elision changed the frame's *construction order*: a column used to
be painted completely (wall + fill) in one pass, and is now painted in two
phases separated by the whole of `DrawPosts` (bands first, then
`ViewClearDeltas`). Between those phases the page legitimately holds new walls
mixed with three-frame-old residue. Nothing observed proves that intermediate
state is ever visible -- the presenter draws into a page that is neither shown
nor pending -- but it is the one difference no probe here can see, and it
would present as movement-dependent flicker. Testing it needs a
raster-position-aware probe, not an end-of-frame one.

The implementation remains in `d427aa6`. Do not re-land it on the strength of
the two invariants above: they are necessary, demonstrably not sufficient.

## 2026-07-26 pass: double-buffer shadow-map retry (measured, NOT adopted) + deferred gameplay flip (adopted)

The switch from three KRAM framebuffers to two (`3f7f2ca`) made the earlier
tank3d/maka-style shadow design worth measuring again. The exact constraint is
CPU RAM, not KRAM: the current 256x240 packed view contains 30720 words, so a
literal `uint16_t` shadow for both physical pages needs 122880 bytes. The clean
BENCH link ends at `0x1f6770` with a 6 KiB stack guard below `0x200000`, leaving
about 32 KiB usable; the full shadow still cannot fit.

A compact, conservative variant was implemented and measured instead. Each
page/column kept one byte per eight KRAM words (15 blocks per 240-row column,
7680 bytes total). Hand-written V810 `ScalePost_Blast` assembly OR-reduced each
8-word block and skipped it only when both the new block and that physical
page's shadow said "all zero"; sprites invalidated every block they touched.
Unknown/nonzero blocks always took the real KRAM write path, so stale data could
only cause a redundant write. The 512x256 KING BG0 geometry and packed affine
layout were unchanged.

The implementation was visually correct but slower, and is reverted:

| clean static profile / movement bench | double-buffer HEAD | compact shadow |
|---|---:|---:|
| movement, 1300..4350 | 846 = **16.63 fps** | 740 = **14.54 fps** |
| instructions/field | 129074 | 132443 |
| icache miss-rate | 6.726% | 7.179% |
| 2 KiB DRAM penalty cycles/field | 39650 | 43311 |
| KING CPU writes/field | 3956 | 1586 |

The static screenshots are pixel-identical (0 differing pixels). The shadow
does eliminate about 60% of KRAM writes, but the comparison loop and fragmented
direct-window runs raise ST.W CPI from 4.83 to 8.21 and worsen both cache
surfaces. This is a useful negative result: KRAM write count alone is not a
performance proxy once each retained run needs a KING reseek and loses the
load/store alternation of the contiguous blast.

The adopted change uses the double-buffer contract more profitably without a
shadow. `WV_PresentFrame` now leaves a completed gameplay flip pending instead
of spinning immediately. Input, actors, and other CPU-only game logic run while
the raster approaches vblank; `WV_BeginFrame` flushes the flip before the old
display page can be reused. Static screens still flush immediately, and the
finished gameplay page remains the drawing target until the next BeginFrame so
an unfaded gameplay-to-static transition composes off-screen rather than into
the still-visible old page.

Two deterministic clean A/B runs produced the same result both times:

| signal | blocking double buffer | deferred gameplay flip |
|---|---:|---:|
| static(3000) | 537 | 536 |
| movement, 1300..4350 | 846 = **16.63 fps** | 856 = **16.82 fps (+1.1%)** |
| instructions/field | 129074 | 129075 |
| icache miss-rate | 6.726% | 6.725% |
| 2 KiB DRAM penalty cycles/field | 39650 | 39631 |
| KING CPU writes/field | 3956 | 3955 |

The static 256x240 screenshot is pixel-identical (0 differing pixels). As
expected for latency overlap rather than renderer instruction removal, the
profile is essentially flat; the gain is ten additional completed gameplay
frames in the fixed 3050-field movement window, with no icache, DRAM, KRAM
traffic, resolution, or visual-quality tradeoff.

## 2026-07-26 pass: full-resolution cross-page triple buffer + bounded RAINBOW polling (16.82 -> 20.12 fps)

The bottleneck was the presenter, not Wolf's ray caster. A clean reproduction
of `8f0cc6d` measured static(3000)=536 and movement=856/3050 fields =
**16.82 fps**. The double-buffer contract had to wait before reusing the old
display page, leaving renderer throughput on the table even after the deferred
flip overlapped some CPU-only game logic.

Restoring three 0x10000-word buffers first reached only **18.16 fps**. The
hardware-correct rotation program added after the old 21.42 fps measurement
made that layout expensive: the third buffer was in KRAM bank B, so two out of
every three flips stopped KING and rewrote all 16 microprogram slots to move
the legal eight-access rotation schedule between banks.

The adopted layout keeps KING BG0 at **512x256** and keeps all three buffers at
their full 0x10000-word size:

- framebuffer 0: KRAM page 0, bank A, word 0x00000
- framebuffer 1: KRAM page 0, bank A, word 0x10000
- framebuffer 2: KRAM page 1, bank A, word 0x10000
- RAINBOW: KRAM page 1, bank A, near word 0
- ADPCM bank: KRAM page 1, bank B, from word 0x21000

The third framebuffer uses the cursor's hardware-page bit and the presenter
switches REG.0F's BG page nibble on its flip. The rotation program remains the
one hardware-legal bank-A schedule for every buffer. CD/SCSI page changes now
preserve that dynamic BG page bit. The generated ADPCM base and its compile-time
half-bank bound moved together. This step measured static=550 and movement
**18.93 fps**.

The remaining profiler hotspot was `pcfx_present_poll`: the always-armed
RAINBOW flag made all three renderer phases call it at every column, even when
no page flip was pending and the raster was nowhere near the once-per-field
re-arm window. A pending flip is still checked at every safe site. RAINBOW-only
polls are sampled every eight columns, comfortably inside its 14-raster
restart window at the target rate. Four-column sampling measured 19.89 fps;
eight-column sampling reached the target:

| signal | double-buffer baseline | final |
|---|---:|---:|
| static(3000) | 536 | **594** |
| movement, 1300..4350 | 856 = 16.82 fps | **1024 = 20.12 fps** |
| repeated clean movement run | — | **1024 = 20.12 fps** |
| `pcfx_present_poll` static profile share | 5.12% (cross-page pre-throttle) | **1.33%** |
| static icache miss rate | 7.441% (cross-page pre-throttle) | **5.777%** |

Correctness gates:

- The 512x256 KING BG0 size registers are unchanged.
- Static field 2000's complete 3D view (rows 0..207) is pixel-identical to the
  unthrottled full-resolution cross-page build: **0 differing pixels**.
- `bench/fwdback.cmds` reaches gameplay and shows a clean translated view with
  no stranded wall/floor pixels.
- The final 3000-field KING profile reports **zero exact same-field KRAM
  collisions** for CPU writes versus ADPCM/RAINBOW reads.
- A clean normal (non-BENCH) CD build succeeds and the full-colour title is
  intact.

## 2026-07-26 pass: prestepped-column investigation + exact page cache (20.12 -> sustained 30 fps)

The fresh starting point was `8ebc5ec`: static(3000)=594 and movement
1024/3050 fields = **20.12 fps**. A movement profile still put
`ScalePost_Build` at 32.49%, `ScalePost_Blast` at 17.38%, and `WallRefresh` at
12.35%, so the next work stayed on wall-column generation and KRAM traffic.
KING BG0 remains **512x256** throughout this pass and the engine continues to
render the full **256x240** internal image (256x208 3D view plus the 32-row
HUD); none of the results below comes from reducing resolution.

The requested prestepping direction was tested first. Packing a projected
column as precomputed colour runs was pixel-correct, but expanding those runs
back into the packed framebuffer made Build grow to 50.21% of the profile and
reduced movement to **16.90 fps**, so it was reverted. A full rendered-column
CPU cache also failed: 64 entries exceeded the runtime heap, while viable
8- and 32-entry versions managed only 17.94 and 18.47 fps. The key lesson is
that copying/decoding a cached representation is not free enough on the V810;
reuse must avoid the KRAM write as well as the texture stepper.

One stepper change was retained. `ScalePost_Build` now handles two wall rows
per top-bound test, including explicit first/last-row and texture-exhaustion
paths. It preserves the exact packed output, keeps Blast at hot-section offset
0x180, and moves cold `DrawPosts` out of the constrained hot section. Against
the same unpaced workload it improved movement from 20.12 to **20.62 fps**;
the static 3D view had zero differing pixels.

The large win is an exact semantic cache for each physical KRAM page and
screen column:

- key: immutable texture-column pointer plus projected wall height;
- hit: the complete 208-pixel wall/floor/ceiling column already on that page
  is left untouched, with no Build, Blast, or KING cursor setup;
- miss: Build runs once for the first changed column in a coalesced post and
  Blast supplies only its other changed columns;
- sprites conservatively dirty every column they composite, forcing the next
  wall pass on that page to erase stale sprite pixels;
- clears and static-screen transitions invalidate all keys.

The unpaced result was static=707 and movement=1910/3050 =
**37.54 fps**, enough headroom to cap gameplay at 30 fps. `WALLCACHE_VERIFY`
independently reconstructed every skipped packed column and read it back from
KRAM; both the complete 2850-field forward/back run and a 4350-field movement
run reported **zero word mismatches**. The final static screenshot differs
from the pre-cache reference in zero pixels across rows 0..207 (158 pixels in
the whole image are only the independently timed HUD face animation).

Several plausible refinements were measured and rejected:

| experiment | movement result |
|---|---:|
| scan other x positions and read an exact old column KRAM->RAM | 22.34 fps |
| blocking two-page reuse (shorter cache history, but waits for every flip) | 25.84 fps |
| RAM-only Build followed by direct-window Blast for the first column | 25.29 fps |

The last experiment also established that the direct-write mirror needs a
normal KRAM data-port write to prime it; without that write the first gameplay
render stalls. Even after priming, replaying RAM costs more than Build's
existing interleaved `st.h`/`out.h` stream.

Gameplay presentation is finally limited by the free-running hardware timer,
not by the 60 Hz field counter. The exact 70 Hz timer-period ratio is
47728 + 1/3 timer ticks per 30 Hz frame; a remainder accumulator preserves the
fraction and the existing vblank presenter performs tear-safe flips. The
standard movement window now records 1534/3050 = **30.15 fps**, and the stricter
steady-state fields 2000..4000 record 999 presentations in 2000 NTSC fields =
**29.94 fps**. This is the expected measured representation of a constant
30 Hz cadence at the 59.94 Hz field rate.

## 2026-07-26 pass: 37.56 -> 45.30 fps uncapped (poll throttle, cache record, inlined FixedMul, SAT skip, one cast-state block)

Goal for this pass: reach **45 fps uncapped while moving**, with no visual
regression, no internal-resolution change and no change to KING BG0's 512x256
size. Starting point was `37e1e73`: uncapped movement 1911/3050 fields =
**37.56 fps**, static(3000)=707. The shipping build stays paced at 30 Hz; what
this pass buys it is headroom, not a new cadence.

Measurement note first, because it invalidated the pass's own opening numbers:
`BENCH=1` and `EXTRA=...` change `CFLAGS` without touching any source
timestamp, so plain `make` happily relinked objects built with the *other*
flags. The first "uncapped baseline" measured here was really a non-BENCH
image sitting in the main menu (static(3000)=3441, movement 8.88 fps). The
Makefile now writes a `build/.cflags` stamp that every object depends on.
`bench/measure.sh` also now resolves its output directory absolutely, and
`EXTRA=-DWOLF_PCFX_UNCAPPED` skips `gameplay_pace_30hz` so raw throughput can
be measured at all.

### What landed, in measured order

| step | movement | static(3000) |
|---|---:|---:|
| baseline `37e1e73` | 1911 = 37.56 fps | 707 |
| packed wall-cache record | 1951 = 38.34 | 647 |
| eighth-column present poll | 2192 = **43.08** | 685 |
| inlined FixedMul in WallRefresh | 2210 = 43.43 | 695 |
| weapon SAT publish skip | 2223 = 43.69 | 697 |
| single cast-state block | 2270 = 44.61 | 733 |
| hoisted loop-invariant globals | 2305 = **45.30** | 731 |

**The eighth-column present poll is most of the pass (+12.4% alone).**
`pcfx_present_tick_column` checked the pending page flip at *every* cast and
draw column, and a flip is outstanding from `WV_PresentFrame` until the next
vblank -- i.e. across most of a frame's columns. Nearly every column therefore
paid a stable (double) `in.h 0x300` raster read plus the call, only to learn
the raster was still in the visible area. `IN_H` was 4.5% of all cycles at
2382 executions per field. Both services now sample on the same eighth-column
phase; eight columns is about six rasters at this frame rate, comfortably
inside both the 19-raster flip window ([240..258]) and the 14-raster RAINBOW
re-arm window.

**One cast-state block was the second largest (+2.1%).** The nineteen
file-scope ray-cast variables (`xintercept`, `xtile`, `tilehit`, `pixx`,
`xpartial*`, the `last*` post-merge state, ...) each cost a `movhi` (often plus
a `movea`) to rebuild a 32-bit address before every single read or write:
**101 address-materialization instructions inside WallRefresh alone**, ~400 of
its 1550 bytes, in the function that misses the 1 KB direct-mapped icache more
than anything else in the program. Gathered into one `g_cast` struct in
`.wolf_col_hot`, gcc materializes the base once per function and every access
becomes a single `ld/st disp[base]`: WallRefresh drops to 1366 bytes and 60
such instructions. `wolf_calcheight.S` reads `xintercept`/`yintercept` through
the same base via `src/wl_cast_offs.h`, static-asserted against
`__builtin_offsetof`. `viewx/viewy/viewsin/viewcos` deliberately stay out --
they are engine-wide, and `viewx` is also an `objtype` member.

Hoisting `viewwidth`, `finetangent` and `midangle` into locals then added
another +1.5%: they are loop-invariant, but file-scope, so gcc had to assume
the outlined hit/post-open/pushwall handlers could write them and reloaded all
three every column.

The other two: `_FixedMul` sits in plain .text tens of KB from the cast
cluster, so WallRefresh's two calls a column were two guaranteed icache misses
each plus the eviction of whatever cast lines shared their sets -- the leaf and
its return bucket were charged ~4.3% of all cycles for ~390 calls a frame.
Inlining it there (the out-of-line copy stays for the cold callers) removes the
tenant rather than relocating it. And `pcfx_weapon_present` re-pushed all 768
SAT halfwords to both VDCs every presented frame although Wolf3D does not bob
the weapon; 128 word compares now replace the upload.

The wall-cache record change also carries a codegen trap worth remembering:
**v810-gcc gives structs byte alignment by default** and open-codes every
member access as four `ld.b`/`st.b` plus shifts. The first version of the
packed record measured *slower* than the four separate arrays for exactly that
reason; `__attribute__((aligned(4)))` on the struct type is what turns them
into single `ld.w`/`st.w`.

### Measured and rejected

- **Small data area (`-msda=8`).** Structurally the right fix for the same
  `movhi` problem, program-wide. It cannot be used here: with
  `-fdata-sections` gcc emits `.bss.NAME`/`.data.NAME` rather than
  `.sbss`/`.sdata` for SDA-eligible objects, so the default script never
  collects them into gp's 64 KB window and the link fails with "relocation
  truncated to fit: R_V810_SDA_16_16_OFFSET". Dropping `-fdata-sections` does
  link (WallRefresh 1550 -> 1346 bytes, static 697 -> 798) but movement
  *regressed* to 38.48 fps, and the same build at `-msda=0` did not boot at
  all -- losing data `--gc-sections` moves too much else. The `g_cast` block
  above gets the same win for the code that matters without disturbing global
  data layout.
- **Zero-fill elision.** The exact wall cache makes this provably safe now (a
  valid entry describes the page's complete 208 rows, so every row outside the
  union of the old and new wall spans is already 0), which is what the
  2026-07-23 attempt lacked. But an instrumented movement run put the union
  span at **90.1%** of the full column -- during movement the page's
  three-frames-ago wall height differs enough that almost nothing is elided.
  Not worth the stepper surgery. (Probe removed; it lived in
  `ScalePost_DrawCached`.)

### Correctness gates

- Static field 2000 and movement field 1700: **0 differing pixels** against the
  pre-pass build, across the whole 256x240 image.
- `WALLCACHE_VERIFY`: **0** mismatches on both the 2850-field fwdback run and
  the 4350-field movement run (`bench/verify.sh`).
- RAINBOW floor decoded on **every one of 531 sampled fields** (y4m capture,
  floor luminance constant) -- the check the eighth-column throttle needed.
- Normal (non-BENCH) build: full-colour title intact; title -> episode ->
  difficulty -> gameplay all reached. Difficulty screen pixel-identical to the
  pre-pass build; in-game frame's 3D view pixel-identical, 165 whole-image
  pixels differing = the independently timed HUD face animation.
- Later movement fields differ between builds and always will: game speed is
  driven by the free-running hardware timer, so a build with different frame
  timing samples `CalcTics` at different instants and diverges in camera phase.
  Both images are clean, correctly rendered scenes. The static shot is the
  strict pixel gate; see `bench/shotcmp.py`'s header.

### Where this leaves things

Uncapped **45.30 fps** (reproduced twice, identical counts); the shipping
30 Hz-paced build still measures 30.09 fps with far more margin than before.
The remaining profile is still icache-dominated -- WallRefresh alone holds
~40% of all instruction-cache misses -- so the next structural lever is
unchanged from the 2026-07-22 analysis: a two-pass cast that splits the
per-column code into two footprints that individually approach 1 KB.

## 2026-07-26 pass: measuring past the vblank plateau (`WOLF_PCFX_BENCH_FREERUN`)

Everything below the 45.30 fps entry ran into a measurement problem worth
recording before the results that used it. The uncapped movement number stopped
responding to real work reductions: three consecutive changes that cut icache
misses by 25%, 11% and 10% moved it 45.08 -> 45.18 -> 45.91 -> 45.22, i.e.
nothing outside noise, while the static run moved 731 -> 870 -> 923 -> 940.

The cause is the presenter, not the renderer. A finished frame can only be
shown inside the ~19-raster vblank window, once per field, so frame time is
quantised to whole fields: at 45 fps roughly 70% of frames take one field and
30% take two, and the freed cycles show up as `pcfx_present_flush` spin
(61.8M -> 145.4M over the same window) rather than as frames. Uncapped movement
fps is a step function of render cost here, useless for A/B until the step is
crossed.

`make BENCH=1 EXTRA="-DWOLF_PCFX_UNCAPPED -DWOLF_PCFX_BENCH_FREERUN"` builds a
measurement-only image whose `WV_PresentFrame` flips immediately instead of
pending on vblank (platform/wolf_video.c). It tears, and it is never shipped;
what it buys is that presented frames per elapsed field become LINEAR in
renderer cost again, so a 5% saving reads as 5%. Use it for A/B; use the normal
uncapped build to answer "does it hit 60 fps yet", since only that one carries
the real presentation constraint.

## 2026-07-26 pass: deferred post opening and an in-window present (60 fps uncapped)

The cast phase is now two passes. The per-column trace records a post's wall
hit, texture column, and projected height; `OpenPosts()` resolves wall pages
and fills the `wallheight[]` span after all rays have completed. The resolution
pass and `CalcHeight` occupy their own 1 KiB-aligned section, while the trace
loop keeps its DDA state in registers and publishes it only when opening a new
post. This keeps the common coalesced-post hit path out of the page lookup and
state-store traffic.

The freerun diagnostic measured **3212/3050 = 63.08 fps**. More importantly,
the normal tear-safe presenter now polls once immediately after queuing a
completed page: if rendering ends inside the already legal vblank window, it
flips in that same field instead of unconditionally missing it. The normal
uncapped movement run measured **3107/3050 = 61.06 fps**, exceeding the 60 fps
goal without changing the 256x240 internal frame or KING's 512x256 BG0.

Correctness: the static field-2000 screenshot is pixel-identical (0 differing
pixels) to the pre-change deferred-present reference. The triple-buffer
rotation handles both a queued page and an immediately displayed page, so the
next render target is always a valid non-display page.

## 2026-07-27 follow-up: active translation benchmark

The 3050-field mixed `movement.cmds` result was not a sufficient proxy for
continuous aggressive motion: its late run can become nearly static after the
player meets level geometry. `fwdback.cmds` provides the relevant 1350..2850
window, where the view translates continuously in both directions. It exposed
the real workload at 39.80 fps (39.76 fps with the tearing-only freerun
presenter), proving that this is ray-cast cost rather than vblank quantisation.

The compact branchless quadrant fold reduced the cast function's static size,
but its mask/swap arithmetic is paid on all 256 rays. Restoring the direct
four-quadrant assignments increases active forward/back throughput to
**1022/1500 = 40.84 fps** with the normal tear-safe presenter (**41.12 fps**
freerun), a 2.6% real improvement. The 3D view (rows 0..207) at static field
2000 remains pixel-identical; the 158 whole-image differences are confined to
the independently timed HUD face at rows 217..239.

## 2026-07-27: the "vblank window" was never in vblank

Reported from real hardware: on pickup/damage flashes and on fade-ins, glitch
bands appear near the bottom of the picture, "around the same scanlines as
sprites". None of it reproduces in pcfxemu.

The cause is the presenter's action window, `[240..258]`, described both here
and in doom-pcfx (where it was vendored from) as "pure vblank". It is not.
HuC6261 manual C6261 gives the vertical timing directly -- `EVB=22, SVB=262`,
"the active image begins around internal raster 22-24 and ends around 259-261",
"the active region is 240 rasters x 256 dots" -- so in the 262-line mode this
port programs:

    VERTICAL BLANKING = raster 262 and 0..21   (22 lines)
    ACTIVE DISPLAY    = raster 22..261         (240 lines)

Rasters 240..258 are screen rows 218..236: the HUD strip and the bottom of the
weapon sprite, which is exactly where the reported bands are. Everything the
presenter does in that window was therefore being issued mid-picture, against
three separate manual prohibitions -- C6261 2.1.3 (5) (palette RAM writes during
display put noise on screen; a flash restages all 256 entries at once),
C6272_1 (23) (REG.0F KRAM page assignment is vblank-only), and C6272_2 3.6.6
(an immediate-effect register written during display disturbs that raster --
BG0's CG base, priority REG.12 and affine REG.38..3D are all reasserted per
flip). pcfxemu has no palette-noise model and applies KING register writes
instantly, so it shows none of it. The same reasoning applies to
`wv_wait_vsync()`, `wv_palette_flush_in_blank()` and `king_reconfig_begin()`,
which additionally used a *threshold* test (`raster >= 240`) that returns
immediately when the raster is already past it -- so a burst could start
anywhere, not at the leading edge of an interval with room for it.

Fixed by putting the real window in one place (`pcfx_raster_in_vblank()`,
platform/pcfx.h), vendoring doom-pcfx's `video_wait_vsync()` /
`video_wait_present_vsync()` into platform/pcfx_time.c against that window (the
standing TODO in `wv_wait_vsync()`), and reordering `pcfx_present_poll_body()`
shortest-deadline-first -- flip, then palette, then the VDC publish -- with the
raster RE-READ between steps instead of one stale sample carried across all of
them.

Also in that poll: the RAINBOW per-field arm now detects a new field from the
raster counter wrapping rather than from observing it below
`RAINBOW_RESTART_RASTER`, which with sparse polling is not guaranteed to happen.
Its `[248..261]` window is *not* widenable, which looks wrong from C6272_1
(27)-(29) alone: the HuC6271 decodes the stream progressively down the field
rather than in one burst at its start raster (6), and `rainbow_rearm()` opens
with `REG.40 = 0`, so an earlier arm aborts the decode in progress. Measured --
moving the bound to 60 blacked out the ceiling band and the far floor at static
field 2000.

No throughput change, which is the expected result: `fwdback.cmds` 1350..2850
measures **751/1500 = 30.01 fps** capped (30.05 before) and **1024/1500 =
40.92 fps** uncapped (40.84 before), both inside noise. Screenshots are
byte-identical -- 0 differing pixels, whole image -- at static field 2000 and
fwdback field 2000 in the BENCH build, and at fields 1500/1800/2200/3000 of the
normal build (title, fade, attract-mode high scores), i.e. across the fade and
`king_reconfig_begin()` paths this touches. This is a hardware-correctness
change; the emulator was never going to score it.

### On the reported real-hardware frame rate

Not reproduced here, and not addressed by the above. The shipped build sustains
the 30 Hz presenter cap through continuous forward/back translation in
pcfx-headless (751/1500 fields), with the renderer itself measuring 40.9 fps
uncapped, so the emulator sees no movement-vs-static collapse at all. The KING
profile says the same: `fwdback` charges 2186 CPU-written KRAM words/field
against 2540 for the static run -- moving writes *fewer* KRAM words than
standing, and BG-read (28173/field) dwarfs both, so CPU/KING KRAM bandwidth is
not the limit under this model. Whatever costs the missing ~6x on silicon is
something pcfxemu does not charge for; candidates not yet separated are the
1 KB icache refill cost (9044 misses/field, modelled here at a flat +2 cyc with
"DRAM refill extra" unmodelled) and the real per-access cost of the CPU->KING
and CPU->VCE I/O ports. Measuring that needs the hardware, not this harness.
