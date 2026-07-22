# M3 plan: shrink WallRefresh's resident icache footprint

Status: **IMPLEMENTED 2026-07-22, measured, NOT adopted.** All five steps
below were executed; the split+ranked-layout build lost every acceptance
gate (static 546 -> 520, rotation 555 -> 530, movement windows 457 -> 440)
and the code was reverted. Full numbers, the two root causes (per-column
call overhead + a re-confirmed capacity bound that ordering cannot beat),
and the surviving next step (two-pass cast) are in bench/README.md's M3
entry; the reverted implementation is preserved in
bench/wallrefresh-m3-split.patch. Follow-up to the adopted cast-then-draw
split (`c2ff69f`, bench/README.md "round 2" entry). Written 2026-07-22.

## Why (measured motivation)

After the split, the draw phase is miss-free by construction, but the cast
phase still self-aliases:

- `_WallRefresh` alone is **1452 bytes** — it wraps the entire 1 KB
  direct-mapped icache, so its tail (~428 bytes) always evicts its own head.
- On the movement run it still takes **~20.1M icache misses ≈ half of ALL
  remaining misses** (`prof_symbols.py`, m1cast movement profile).
- The whole `.wolf_cast_hot` chain is ~3.7 KB: WallRefresh 1452 +
  StartVertPost 360 + StartHorizPost 356 + HitVertWall 236 + HitHorizWall 236
  + HitHorizDoor 472 + HitVertDoor 472 + CalcHeight ~240.

Goal: the **per-column merge path** (84% of columns: trace loop + the Hit\*Wall
merge-check heads) plus CalcHeight fits in one contiguous, non-conflicting
≤ 1 KB window, same trick as `.wolf_draw_hot`. Open/door paths may still miss;
the merge path must not.

## Steps

1. **Bucket-level map first.** The PC histogram is 32-byte buckets — map the
   hot buckets *inside* WallRefresh (`V810_PROF_OUT` CSV + `v810-objdump -d`)
   to find where the trace loop actually starts/ends and which bytes of the
   1452 are per-frame setup vs per-column loop vs the passvert/passhoriz
   tails. Do this before touching code; it decides what to outline.
2. **Outline the cold parts of WallRefresh** (same trick already used for the
   pushwall branch, see `wl_draw.c` around the WallRefresh loop):
   - per-frame setup before the `for (pixx …)` loop → `noinline` helper;
   - rare in-loop branches (door-adjacent handling, pushwall) if the map
     shows they sit inside the loop's byte range.
   `__attribute__((noinline))` is **load-bearing** (measured, see README) —
   gcc will inline single-caller statics straight back in. Verify with `nm -S`
   after every build.
3. **Order the cluster deliberately.** Split `.wolf_cast_hot` into ranked
   subsections placed in this order from the ALIGN(1024) base, hottest first:
   `trace loop core` → `HitVertWall` → `HitHorizWall` → `CalcHeight` →
   Start\*Post → Hit\*Door → outlined setup/cold helpers. Add a link-time
   ASSERT that (loop core + Hit\*Wall + CalcHeight) ≤ 1024 so the merge path's
   conflict-freedom is enforced, not lucky. Use distinct section names
   (`.wolf_cast_hot.0`, `.1`, …) listed explicitly in `platform/pcfx_hot.ld`.
4. **Re-measure per the updated methodology** (bench/README.md + memory):
   - `rm -rf build` before every config switch;
   - present counts: static(3000), `turn.cmds` rotation, movement windows —
     never the movement full-run tail alone, never instructions/field;
   - per-symbol `imiss` on **both** static and movement (placement changes
     re-roll every downstream function's alignment — check for collateral
     damage, e.g. `lz4_depack`, `pcfx_present_poll`);
   - pixel gate: 3D view rows 0–207 byte-identical at static fields
     1400/2000/3000.
5. **Commit convention:** unsigned, numbers in the message, README section;
   adopt only if static AND rotation improve with movement windows not worse.

## Success criteria / expectations

- WallRefresh movement-run imiss should drop well below the current ~20M
  (fixed refill cost today ≈ 5–6% of a field; even half is ~1 fps-scale).
- Baseline to beat: static 546, rotation 555, movement windows 457
  (1300→2700).

## Known traps (all hit before, all documented)

- gcc re-inlining outlined helpers (`nm -S` check).
- Comment text containing `*/` inside block comments (`Hit*/Start*` broke a
  build this session).
- Any asm touched must stay within caller-saved r6..r19 (r20+ silently
  corrupts the caller — broke pushwalls once).
- The `.wolf_draw_hot` ASSERT is exactly at 1002/1024 bytes — code growth in
  ScalePost/DrawPosts will fail the link; that's the assert working, not a
  build system bug.
- After M3, `pcfx_present_poll` (~18M cycles, 2M self-misses on movement) is
  the next candidate: it inevitably collides with the full-cache draw cluster
  when polled mid-batch; consider pinning a minimal poll fast-path or
  reducing its footprint.
