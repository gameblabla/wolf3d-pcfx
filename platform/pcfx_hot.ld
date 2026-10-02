/* Link script for wolf_pcfx. Starts as a plain pass-through of the toolchain's
 * default v810.x layout (load 0x8000, heap up to 2 MB) with just an image-size
 * guard. Cache-shaped hot sections (like doom-pcfx's .pcfx_renderseg) can be
 * added here later once the renderer is profiled and needs it.
 *
 * A SECTIONS/INSERT AFTER block is required here even before any hot section
 * exists: without an INSERT-mode SECTIONS command, -T treats this file as a
 * FULL replacement of the toolchain's default v810.x script, losing __end and
 * every other symbol/layout rule that script defines (v810-ld then fails the
 * ASSERT below with "undefined symbol __end"). INSERT AFTER instead merges
 * this file with the default script.
 *
 * IMPORTANT: the block must NOT be empty. An empty `SECTIONS { }
 * INSERT AFTER .text;` was found to make this toolchain's v810-ld silently
 * drop the default script's `PROVIDE(__load = 0x8000); . = __load;` preamble
 * that precedes .text -- every section then links at VMA 0 instead of 0x8000
 * (confirmed via readelf -l: Entry point 0x0, vs 0x8000 with either no -T at
 * all, or a -T with a real, even harmless, output section below). The CD boot
 * loader still loads the program to RAM at 0x8000 regardless, so a VMA-0 link
 * runs with every absolute code/data reference off by 0x8000 -- silent
 * failure, not a link error (the black-screen bug this comment is next to).
 * A placeholder output section (empty at runtime; matches no real input
 * sections) is enough to keep v810-ld processing the block as non-empty and
 * preserve the default preamble. */
SECTIONS
{
  .pcfx_hot_placeholder ALIGN(4) :
  {
    *(.pcfx_hot_placeholder)
  }
} INSERT AFTER .text;

/* .wolf_draw_hot: the renderer's draw phase -- DrawPosts + ScalePost
 * (src/wl_draw.c) + ScalePost_Build/Blast (platform/wolf_scalepost.S).
 * ALIGN(1024) starts the cluster on a V810 icache-index-0 boundary; the
 * ASSERT keeps it <= 1 KB total. A contiguous <= 1 KB stretch starting on a
 * 1 KB boundary maps to distinct lines of the 1 KB direct-mapped icache, so
 * the draw phase can never evict itself -- see src/wl_draw.c's
 * deferred-post-list comment. */
SECTIONS
{
  .wolf_draw_hot ALIGN(1024) :
  {
    __wolf_draw_hot_start = .;
    *wolf_scalepost.o(.wolf_draw_hot)
    __wolf_draw_hot_stepper_end = .;
    *(.wolf_draw_hot)
    __wolf_draw_hot_end = .;
  }
} INSERT AFTER .text;

/* ORDER IS DELIBERATE, and so is the >1 KB bound.
 *
 * The phase is DrawPosts (list walk + ScalePost's per-post setup + the
 * wall-cache per-column loop, all inlined into one function) plus the asm
 * stepper pair ScalePost_Build/ScalePost_Blast. Together they no longer fit
 * 1 KB, so SOMETHING in here must alias something else. What aliases what is
 * chosen rather than left to link order: the stepper goes first, so the bytes
 * past 1 KB are DrawPosts' TAIL, and gcc puts exactly the rare paths there --
 * the present-poll call (one post in eight), the tall-post clip call, the
 * yd<=0 / toprow<0 fixups, and the once-per-frame epilogue. Those evict the
 * stepper's head only on the frames/posts that actually run them, instead of
 * the hot per-post code trading places with it on every single post (which is
 * what the pre-merge layout did: DrawPosts and the cache loop sat in plain
 * .text at addresses that aliased the pinned cluster's low sets, 6663 icache
 * misses a frame between them).
 *
 * If this ever grows past ~1216, re-check with `v810-objdump -d` that the
 * bytes beyond 1024 are still cold blocks -- the bound is not the invariant,
 * the cold-tail overlap is. */
/* 2026-10: the stepper gained the BuildSpan entry and a general Blast tail
 * (span clearing) and DrawPosts' per-column loop gained the ClearOld call,
 * the span stamp and the kept-sprite-column test: 1400 bytes total with the
 * stepper padded to 512 by Blast's 32-byte alignment. Measured with the
 * headless profiler on the movement bench after span clearing alone (1328):
 * draw-phase icache misses +~700 per frame, well under 1% of a field. The
 * old 1216 bound is kept in the comment above as a thing to re-check, not
 * an invariant; ClearOld/ZeroPairs are deliberately outside the section. */
ASSERT(__wolf_draw_hot_end - __wolf_draw_hot_start <= 1408,
       ".wolf_draw_hot's cold-tail overlap budget exceeded -- see pcfx_hot.ld")

/* .wolf_cast_hot: the cast phase's per-column chain -- WallRefresh + the
 * Hit/Start handlers (src/wl_draw.c) + CalcHeight (platform/
 * wolf_calcheight.S). At ~3.7 KB it cannot fit the 1 KB icache, so no <= 1 KB
 * ASSERT here; the win is that the cluster is contiguous at a FIXED 1 KB
 * boundary, making its intra-phase conflict pattern a deliberate constant
 * instead of a re-roll every time unrelated code shifts link addresses (see
 * src/wl_draw.c's WOLF_CASTHOT comment for the measured motivation). */
/* .wolf_open_hot: the cast phase's SECOND pass -- OpenPosts (src/wl_draw.c)
 * plus CalcHeight (platform/wolf_calcheight.S). It runs once per frame, after
 * the trace loop has finished, so it is a phase of its own: a 1 KB-aligned
 * cluster under 1 KB cannot evict itself, exactly like .wolf_draw_hot's
 * stepper. It shares cache sets with the other phases on purpose -- they never
 * run at the same time, so the cost is one refill of ~600 bytes per frame. */
SECTIONS
{
  .wolf_open_hot ALIGN(1024) :
  {
    __wolf_open_hot_start = .;
    *(.wolf_open_hot)
    __wolf_open_hot_end = .;
  }
} INSERT AFTER .text;

ASSERT(__wolf_open_hot_end - __wolf_open_hot_start <= 1024,
       ".wolf_open_hot exceeds the 1 KB icache -- post-open pass would self-evict")

SECTIONS
{
  .wolf_cast_hot ALIGN(1024) :
  {
    /* WallRefresh first: it must begin exactly on the 1 KB boundary -- see
     * WOLF_TRACEHOT in src/wl_draw.c. */
    *(.wolf_cast_hot.trace)
    *(.wolf_cast_hot)
  }
} INSERT AFTER .text;

/* .wolf_col_hot: WallRefresh's per-column hot scalar/pointer control block
 * (wallheight/pixelangle pointers, postsource, viewangle, midangle,
 * finetangent[]; see src/wl_draw.c's WOLF_COLHOT). 2 KiB-aligned so the whole
 * <2 KiB block never straddles more page boundaries than it has to, and
 * pulled out of the generic COMMON-symbol .bss blob it would otherwise be
 * scattered across (see bench/README.md's DRAM-data-page-penalty entry). */
SECTIONS
{
  .wolf_col_hot ALIGN(2048) :
  {
    *(.wolf_col_hot)
  }
} INSERT BEFORE .bss;

ASSERT(__end <= (__stack - 0x1800),
       "PC-FX RAM overflow: less than 6 KiB remains below the stack")
