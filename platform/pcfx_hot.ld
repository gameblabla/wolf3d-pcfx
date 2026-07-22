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
