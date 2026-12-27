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

/* HOT CODE LAYOUT (2026-10, c9). Replaces the three clusters this file used
 * to define (.wolf_cast_hot, .wolf_open_hot, .wolf_draw_hot -- see git
 * history for their reasoning, which this generalises).
 *
 * The V810's instruction cache is 1 KB, direct-mapped: 128 lines of 8 bytes
 * (two 4-byte subblocks), line = (address >> 3) & 127, tag = address >> 10.
 * Two pieces of code whose addresses are equal modulo 1 KB evict each other.
 * The renderer's per-column and per-post code is about 4.9 KB (the ray cast:
 * WallRefresh, the Hit/Start handlers, the door handlers; the post pass:
 * OpenPosts, CalcHeight; the wall drawer: DrawPosts, ScalePost_BuildTab and
 * its store variant, ScalePost_Blast, ScalePost_ClearOld), so it cannot all
 * be resident; what matters is WHICH bytes share a line with which. The old
 * clusters fixed that by hand. The cast cluster alone was twice the cache,
 * and pcfxemu (Sauce's V810 cycle/icache model) still charged c8 ~34,000
 * misses a frame while turning in place.
 *
 * Now every one of those routines is in a section of its own,
 * .wolf_hot.<name> (WOLF_HOTFN in src/wl_draw.c, .section lines in the two
 * .S files), and all of them go into ONE output section below, each at an
 * explicit offset from its 1 KB-aligned start. The offsets were chosen by a
 * search over layouts scored with a trace-driven simulation of the cache
 * above (same model as pcfxemu's V810_RDCACHE), replaying real instruction
 * traces of the game: 100 game frames of turning in place and 100 of the
 * door/guard scene. Checked against pcfxemu itself: turning, c8 32.3M misses
 * over the bench window, this layout ~17M. The gaps between routines are the
 * point -- they put each routine on the cache lines it shares least with the
 * code that runs between its calls.
 *
 * Changing any of these routines changes the sizes, so re-check the layout:
 *  - if a routine grows into the next one's offset, the link fails with
 *    "cannot move location counter backwards" (nothing silent);
 *  - performance is only as good as the layout fits the code. The tools
 *    that produced it (trace capture, simulator, search, and the script that
 *    writes the block below) ship with the c9 source drop, under tools/.
 *    Without them, any order still works: delete the ". = ..." offsets and
 *    the routines pack in order, costing a few percent.
 *
 * RAM: the section starts where the old clusters did (the first 1 KB
 * boundary after .text, 0x31400 in c9) and the budget ASSERT keeps it ending
 * well before the old .wolf_draw_hot did, so .rodata/.data still end ~250
 * bytes short of .wolf_col_hot's 2 KB alignment step. Past that step the end
 * of RAM moves up 2 KB and the game no longer reaches gameplay (heap).
 *
 * c11: most of these routines are now assembly (platform/*.S), and the
 * sections are: WallRefreshCast, WallRefreshQ0..Q3 and WallRefreshRare (the
 * ray cast; WallRefresh is its C wrapper), HitWall (both plain-wall hit
 * entries), HitVertDoor and HitHorizDoor (C), OpenPostsLoop, DrawPosts (C
 * wrapper) and DrawPostsLoop, ScalePost_BuildTab, _BuildTabStore, _Blast
 * and _ClearOld, and PresentPoll (pcfx_present_poll's every-call half: the
 * column loops call it every eighth column). The layout below was searched
 * the same way, with tools/layout/opt3.py, which takes the sections and
 * their sizes from the link map. The ASSERT after the .wolf_col_hot block
 * stops the link if .rodata/.data push that block past its 2 KB step. */
/* BEGIN HOT CODE LAYOUT (generated) */
SECTIONS
{
  .wolf_hot ALIGN(1024) :
  {
    __wolf_hot_start = .;
    *(.wolf_cold_hd.*)                   /* cold save helper filling the 0x28 gap */
    . = __wolf_hot_start + 0x0028;  *(.wolf_hot.WallRefreshCast)
    . = __wolf_hot_start + 0x0208;  *(.wolf_hot.WallRefresh)
    . = __wolf_hot_start + 0x02B0;  *(.wolf_hot.PresentPoll)
    . = __wolf_hot_start + 0x037C;  *(.wolf_hot.ScalePost_BuildTabStore)
    . = __wolf_hot_start + 0x0478;  *(.wolf_hot.OpenPostsLoop)
    . = __wolf_hot_start + 0x0600;  *(.wolf_hot.DrawPosts)
    . = __wolf_hot_start + 0x0690;  *(.wolf_hot.HitWall)
    . = __wolf_hot_start + 0x07E0;  *(.wolf_hot.WallRefreshQ2)
    . = __wolf_hot_start + 0x08A0;  *(.wolf_hot.ScalePost_Blast)
    . = __wolf_hot_start + 0x0900;  *(.wolf_hot.ScalePost_ClearOld)
    . = __wolf_hot_start + 0x09D4;  *(.wolf_hot.WallRefreshQ3)
    . = __wolf_hot_start + 0x0A8C;  *(.wolf_hot.HitVertDoor)
    . = __wolf_hot_start + 0x0BE8;  *(.wolf_hot.ScalePost_BuildTab)
    . = __wolf_hot_start + 0x0D0C;  *(.wolf_cold.*)  /* never runs in play */
    . = __wolf_hot_start + 0x0D94;  *(.wolf_hot.DrawPostsLoop)
    . = __wolf_hot_start + 0x0FE4;  *(.wolf_hot.WallRefreshQ1)
    . = __wolf_hot_start + 0x10B4;  *(.wolf_hot.WallRefreshRare)
    . = __wolf_hot_start + 0x11D4;  *(.wolf_hot.WallRefreshQ0)
    *(.wolf_cold_q0.*)                   /* cold save helpers filling the 0x110 gap */
    . = __wolf_hot_start + 0x13A0;  *(.wolf_hot.HitHorizDoor)
    *(.wolf_hot.*)                       /* anything not placed above */
    __wolf_hot_end = .;
  }
} INSERT AFTER .text;

ASSERT(__wolf_hot_end - __wolf_hot_start <= 0x1580,
       "hot code layout overflowed its budget (would move .rodata/.data) -- see HOT CODE LAYOUT")
/* END HOT CODE LAYOUT */

/* .wolf_cold.* (c10): code that never runs during play, taken out of the
 * middle of .text so that the code linked after it doesn't move (see CODE
 * PLACEMENT in src/wl_inter.c). The layout block above puts it in one of the
 * gaps between the hot routines (the COLD line; mkhotld.py's COLD=address).
 * The gaps are there so that hot routines don't share cache lines with each
 * other, and code that never runs takes no cache lines, so this costs
 * nothing, not even .text's headroom below 0x31400. If a regenerated layout
 * leaves out COLD, the block below catches those sections instead, just after
 * .text (INSERT AFTER .text puts blocks written later in this file nearer
 * .text). With COLD placed, it is empty and drops out of the link.
 *
 * The check after it: if .text (plus this block, when used) passes 0x31400,
 * .wolf_hot moves up 1 KB and the end of RAM with it, and the game no longer
 * reaches gameplay (see RAM above). That used to happen silently. */
SECTIONS
{
  .wolf_cold ALIGN(4) :
  {
    *(.wolf_cold.*)
  }
} INSERT AFTER .text;

ASSERT(ADDR(.wolf_hot) <= 0x31400,
       ".text crossed 0x31400: .wolf_hot moved up 1 KB, RAM would run out -- see .wolf_cold in pcfx_hot.ld")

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

/* c11: the step above, made a link error instead of a game that runs out of
 * RAM before gameplay. 0x4B000 is where the block sits in c9-c11. */
ASSERT(ADDR(.wolf_col_hot) <= 0x4B000,
       ".wolf_col_hot moved up 2 KB: the end of RAM moves with it and the game runs out of heap -- see RAM under HOT CODE LAYOUT")

ASSERT(__end <= (__stack - 0x1800),
       "PC-FX RAM overflow: less than 6 KiB remains below the stack")
