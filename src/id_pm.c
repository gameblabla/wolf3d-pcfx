// ID_PM.C

#include "wl_def.h"
#include "wolf_vswap_layout.h"

/* PC-FX: there is no filesystem, so VSWAP.WL6 can't be opened/streamed the
 * way the DOS/SDL original did. Wall (0..PMSpriteStart-1) and sprite
 * (PMSpriteStart..) pixel pages instead arrive per-level, already extracted
 * byte-for-byte from the real VSWAP chunks, inside the CD map-pack that
 * id_ca.c's CA_CacheMap loads for the current level (platform/pcfx_mappack.h).
 * That loader registers each lump it decodes here via PM_SetWallPage/
 * PM_SetSpritePage (keyed by the SAME page numbering the original VSWAP.WL6
 * used -- baked at asset-build time into wolf_vswap_layout.h, see
 * tools/wolf_assets.py's build_vswap_layout_header). PM_GetPage then just
 * looks the page up in these small tables instead of indexing into a
 * flat file-backed page array. */

word ChunksInFile;
word PMSpriteStart;
word PMSoundStart;

bool PMSoundInfoPagePadded = false;

/* No longer populated on PC-FX (no flat VSWAP page file to describe) -- kept
 * only so other translation units that still declare/extern these (id_pm.h)
 * link cleanly; always NULL/empty. */
word *pageLengths;
byte *PMPageData;
byte **PMPages;

/* Not static: src/id_pm.h exposes PM_GetWallPage() as an inline over this so
 * the renderer's per-post lookup is a plain indexed load instead of a call
 * into PM_GetPage's Quit()-guarded dispatch. Pages are resident for the whole
 * level (loaded by PM_LoadLevelPages), so the pointer is stable -- there is no
 * demand paging behind this array. */
byte *g_pm_wallPage[WOLF_VSWAP_NUM_WALLS];
#define s_wallPage g_pm_wallPage
static byte *s_spritePage[WOLF_VSWAP_NUM_SPRITES];


/*
==================
=
= PM_Startup
=
==================
*/

void PM_Startup (void)
{
    ChunksInFile  = WOLF_VSWAP_CHUNKS_IN_FILE;
    PMSpriteStart = WOLF_VSWAP_SPRITE_START;
    PMSoundStart  = (word)(WOLF_VSWAP_SPRITE_START + WOLF_VSWAP_NUM_SPRITES);

    memset (s_wallPage,0,sizeof(s_wallPage));
    memset (s_spritePage,0,sizeof(s_spritePage));
}


/*
==================
=
= PM_Shutdown
=
==================
*/

void PM_Shutdown (void)
{
    memset (s_wallPage,0,sizeof(s_wallPage));
    memset (s_spritePage,0,sizeof(s_spritePage));
}


/*
==================
=
= PM_BeginLevelPages
=
= Called by CA_CacheMap before it registers the new level's wall/sprite
= pages -- drops any pointers left over from the previous level (they point
= into per-level arenas that are about to be overwritten/reused anyway).
=
==================
*/

void PM_BeginLevelPages (void)
{
    memset (s_wallPage,0,sizeof(s_wallPage));
    memset (s_spritePage,0,sizeof(s_spritePage));
}

void PM_SetWallPage (unsigned page, byte *data)
{
    if (page < WOLF_VSWAP_NUM_WALLS)
        s_wallPage[page] = data;
}

void PM_SetSpritePage (unsigned spriteIndex, byte *data)
{
    if (spriteIndex < WOLF_VSWAP_NUM_SPRITES)
        s_spritePage[spriteIndex] = data;
}


/*
==================
=
= PM_GetPageSize
=
= PC-FX: wall pages are always a fixed TEXTURESIZE*TEXTURESIZE chunky block;
= sprite pages are variable-length compshape_t blobs whose exact length isn't
= tracked once resident (only used by the Tab debug-key page browser, which
= this size feeds a scroll step for -- an approximation is harmless there).
=
==================
*/

uint32_t PM_GetPageSize (int page)
{
    if (page < 0 || page >= ChunksInFile)
        Quit ("PM_GetPageSize: Invalid page request: %i",page);

    return PMPageSize;
}


/*
==================
=
= PM_GetPage
=
= Returns the address of the page
=
==================
*/

byte *PM_GetPage (int page)
{
    unsigned spriteIndex;

    if (page < 0 || page >= ChunksInFile)
        Quit ("PM_GetPage: Invalid page request: %i",page);

    if ((unsigned)page < PMSpriteStart)
    {
        byte *p = s_wallPage[page];
        if (!p)
            Quit ("PM_GetPage: wall page %i not loaded for the current level",page);
        return p;
    }

    spriteIndex = (unsigned)page - PMSpriteStart;
    if (spriteIndex >= WOLF_VSWAP_NUM_SPRITES || !s_spritePage[spriteIndex])
        Quit ("PM_GetPage: sprite page %i not loaded for the current level",page);

    return s_spritePage[spriteIndex];
}


/*
==================
=
= PM_GetPageEnd
=
= Unused on PC-FX: pages come from per-level CD packs (variable arenas), not
= one flat page file with a single trailing address.
=
==================
*/

byte *PM_GetPageEnd (void)
{
    return NULL;
}
